/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
#include "Renderer/ImmutableShadowBatch.h"
#include "Renderer/RigidInstancingPolicy.h"
#include <cmath>
#include <emmintrin.h>

namespace rts { namespace render { namespace detail {

inline bool DrawColumnsRequested()
{
	return performance::UseNativeDefaults() && performance::IsOne(std::getenv("RTS_DRAW_COLUMNS"));
}

inline bool DrawColumnsMasked()
{
	return (_mm_getcsr() & _MM_MASK_MASK) == _MM_MASK_MASK;
}

// Immutable shadow transforms already hold each column of the D3D world
// matrix in four consecutive floats. Keep all four rows in parallel until
// the final upload. The two camera factors live only for this owner call.
class ShadowPaletteProducts
{
	struct Columns
	{
		__m128 x, y, z, w;
	};
	struct Factor
	{
		__m128 coefficients[16];

		explicit Factor(const RenderMatrix4 &matrix)
		{
			for (unsigned int i = 0; i < 16; ++i)
				coefficients[i] = _mm_set1_ps(matrix.values[i]);
		}

		__forceinline __m128 column(const Columns &a, unsigned int i, __m128 initial) const
		{
			// Include the initial zero addition even for the affine column.
			__m128 v = _mm_add_ps(initial, _mm_mul_ps(a.x, coefficients[i]));
			v = _mm_add_ps(v, _mm_mul_ps(a.y, coefficients[4 + i]));
			v = _mm_add_ps(v, _mm_mul_ps(a.z, coefficients[8 + i]));
			return _mm_add_ps(v, _mm_mul_ps(a.w, coefficients[12 + i]));
		}

		__forceinline Columns multiply(const Columns &a, __m128 initial) const
		{
			return { column(a, 0, initial), column(a, 1, initial), column(a, 2, initial), column(a, 3, initial) };
		}
	};
	Factor view, projection;
	__m128 initial;

public:
	// The caller already validated every draw. Keep short batches on the
	// row kernel and preserve scalar exception order for unmasked traps.
	static bool Eligible(unsigned int count, const RenderMatrix4 &v, const RenderMatrix4 &p)
	{
		return count >= 6 && DrawColumnsMasked() &&
			shadow_lanes::Finite<true>(v.values, 16) && shadow_lanes::Finite<true>(p.values, 16);
	}

	ShadowPaletteProducts(const RenderMatrix4 &v, const RenderMatrix4 &p) : view(v), projection(p)
	{
		// MSVC can fold an intrinsic addition of a literal +0 even in
		// precise mode. Read it once for the entire batch so -0 survives
		// exactly when the ordered row product would preserve its sign.
		volatile float zero = 0.f;
		initial = _mm_set1_ps(zero);
	}

	// As on the row path, compare the full final world before doing its
	// arithmetic. The destination is scratch until all entries succeed.
	bool writeBatch(const ImmutableShadowDraw *draws, unsigned int count,
		const RenderMatrix4 &expected, float (*result)[16]) const
	{
		if (!draws || !result || !count || count > RENDER_SHADOW_VOLUME_MAX) return false;
		for (unsigned int i = 0; i + 1 < count; ++i) write(draws[i], result[i]);
		const RenderMatrix4 last = ImmutableShadowWorld(draws[count - 1]);
		if (std::memcmp(last.values, expected.values, sizeof(last.values))) return false;
		write(draws[count - 1], result[count - 1]);
		return true;
	}

private:
	void write(const ImmutableShadowDraw &draw, float (&result)[16]) const
	{
		const Columns world = { _mm_loadu_ps(draw.transform), _mm_loadu_ps(draw.transform + 4),
			_mm_loadu_ps(draw.transform + 8), _mm_set_ps(1.f, 0.f, 0.f, 0.f) };
		Columns wvp = projection.multiply(view.multiply(world, initial), initial);
		_MM_TRANSPOSE4_PS(wvp.x, wvp.y, wvp.z, wvp.w);
		_mm_storeu_ps(result, wvp.x);
		_mm_storeu_ps(result + 4, wvp.y);
		_mm_storeu_ps(result + 8, wvp.z);
		_mm_storeu_ps(result + 12, wvp.w);
	}
};

// Three lanes hold the actual cofactors. Duplicate the first lane in
// the fourth so padding neither consumes a matrix W nor raises a new
// exception. No matrix can escape the current owner call.
struct RigidNormalRows
{
	static __m128 yzx(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 0, 2, 1)); }
	static __m128 zxy(__m128 v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 1, 0, 2)); }
	static __m128 cross(__m128 a, __m128 b)
	{
		return _mm_sub_ps(_mm_mul_ps(yzx(a), zxy(b)), _mm_mul_ps(zxy(a), yzx(b)));
	}

	// Only used inside a masked, callback-free batch. The bound of 2^16
	// keeps cofactors <= 2^33, determinant magnitude below 2^51 and every
	// accepted inverse component below 2^54. Let the original builder decide
	// all larger and unordered cases, including NaN payloads.
	static bool build(const RenderMatrix4 &matrix, float (&out)[12])
	{
		const __m128 a = _mm_loadu_ps(matrix.values);
		const __m128 b = _mm_loadu_ps(matrix.values + 4);
		const __m128 c = _mm_loadu_ps(matrix.values + 8);
		const auto large = [](__m128 v) {
			return _mm_cmpgt_epi32(_mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff)),
				_mm_set1_epi32(0x47800000));
		};
		if (_mm_movemask_epi8(_mm_or_si128(large(a), _mm_or_si128(large(b), large(c)))))
			return BuildLegacyInverseTransposeNormalMatrix(matrix, out);

		const __m128 first = cross(b, c);
		const __m128 terms = _mm_mul_ps(first, _mm_shuffle_ps(a, a, _MM_SHUFFLE(0, 2, 1, 0)));
		const __m128 sum = _mm_add_ss(terms, yzx(terms));
		const float determinant = _mm_cvtss_f32(_mm_add_ss(sum, zxy(terms)));
		// The ordinary builder also evaluates the unused cofactors for
		// singular inputs. Preserve those floating-point status effects.
		if (std::fabs(determinant) <= 0.000001f)
			return BuildLegacyInverseTransposeNormalMatrix(matrix, out);
		const __m128 scale = _mm_set1_ps(1.0f / determinant);
		const __m128 xyz = _mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1));
		const auto write = [&](unsigned int offset, __m128 v) {
			_mm_storeu_ps(out + offset, _mm_and_ps(xyz, _mm_mul_ps(v, scale)));
		};
		write(0, first);
		write(4, cross(c, a));
		write(8, cross(a, b));
		return true;
	}

	static bool validWorld(const RenderMatrix4 &world, float (&normal)[12])
	{
		return rigid_instancing_detail::FiniteMatrix<16>(world.values) &&
			build(world, normal) && rigid_instancing_detail::FiniteMatrix<12>(normal);
	}
};

} } }
#endif
