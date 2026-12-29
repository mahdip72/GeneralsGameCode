/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/ParticleRenderKernel.h"

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#include <cstddef>
#include <type_traits>

// Stack-local to one camera traversal. No emitter or span survives a callback.
class ParticleEffectStream
{
	ParticleRenderBounds bounds;
	__m128 center, extent;

	__m128 outside(__m128 xyzs) const
	{
		const __m128 delta = _mm_and_ps(_mm_sub_ps(xyzs, center),
			_mm_castsi128_ps(_mm_set1_epi32(0x7fffffff)));
		const __m128 size = _mm_shuffle_ps(xyzs, xyzs, _MM_SHUFFLE(3,3,3,3));
		return _mm_cmpgt_ps(delta, _mm_add_ps(extent, size));
	}

	// The point group's four destination arrays remain authoritative even
	// when a texture callback makes the draw take the ordinary path.
	template<unsigned N, class Position, class Color>
	static void publish(const ParticleRenderInput *p, const __m128 (&v)[N],
		Position *positions, Real *sizes, Color *colors)
	{
		static_assert(std::is_standard_layout_v<Position> && sizeof(Position) == 12 &&
			offsetof(Position, X) == 0 && offsetof(Position, Y) == 4 && offsetof(Position, Z) == 8);
		static_assert(std::is_standard_layout_v<Color> && sizeof(Color) == 16 &&
			offsetof(Color, X) == 0 && offsetof(Color, Y) == 4 && offsetof(Color, Z) == 8 &&
			offsetof(Color, W) == 12);
		static_assert(std::is_standard_layout_v<ParticleRenderInput> && sizeof(Real) == 4 &&
			offsetof(ParticleRenderInput, x) == 0 && offsetof(ParticleRenderInput, y) == 4 &&
			offsetof(ParticleRenderInput, z) == 8 && offsetof(ParticleRenderInput, size) == 12 &&
			offsetof(ParticleRenderInput, red) == 16 && offsetof(ParticleRenderInput, green) == 20 &&
			offsetof(ParticleRenderInput, blue) == 24 && offsetof(ParticleRenderInput, alpha) == 28);
		if constexpr (N == 4)
		{
			// Reuse the visibility lanes. Four xyzs tuples become three
			// adjacent 16-byte position stores and one size store, without
			// writing a fourth coordinate over a neighboring point.
			const __m128 ab = _mm_unpackhi_ps(v[0], v[1]);
			const __m128 cd = _mm_unpackhi_ps(v[2], v[3]);
			_mm_storeu_ps(sizes, _mm_shuffle_ps(ab, cd, _MM_SHUFFLE(3,2,3,2)));
			const __m128i xyz = _mm_set_epi32(0, -1, -1, -1);
			const __m128i first = _mm_or_si128(_mm_and_si128(_mm_castps_si128(v[0]), xyz),
				_mm_slli_si128(_mm_castps_si128(v[1]), 12));
			const __m128 middle = _mm_shuffle_ps(v[1], v[2], _MM_SHUFFLE(1,0,2,1));
			const __m128i last = _mm_or_si128(_mm_srli_si128(_mm_and_si128(_mm_castps_si128(v[2]), xyz), 8),
				_mm_slli_si128(_mm_castps_si128(v[3]), 4));
			auto *out = reinterpret_cast<unsigned char *>(positions);
			std::memcpy(out, &first, 16);
			std::memcpy(out + 16, &middle, 16);
			std::memcpy(out + 32, &last, 16);
		}
		else
		{
			for (unsigned i = 0; i < N; ++i)
			{
				std::memcpy(reinterpret_cast<unsigned char *>(positions + i), v + i, sizeof(Position));
				sizes[i] = p[i].size;
			}
		}
		for (unsigned i = 0; i < N; ++i)
		{
			const auto *rgba = reinterpret_cast<const unsigned char *>(p + i) + offsetof(ParticleRenderInput, red);
			std::memcpy(reinterpret_cast<unsigned char *>(colors + i), rgba, sizeof(Color));
		}
	}

	template<unsigned N, bool packed, class Position, class Color>
	bool whole(const ParticleRenderInput *p, Position *positions, Real *sizes,
		Color *colors, unsigned char *angles, unsigned *personalities) const
	{
		// Compare the same x/y/z lanes as CompactParticleSpan. OR the
		// results, not the coordinates, to retain unordered and edge cases.
		__m128 xyzs[N];
		__m128 rejected = _mm_setzero_ps();
		for (unsigned i = 0; i < N; ++i)
		{
			std::memcpy(xyzs + i, p + i, sizeof(__m128));
			rejected = _mm_or_ps(rejected, outside(xyzs[i]));
		}
		if (_mm_movemask_ps(rejected) & 7) return false;

		// Only convert visible angles. Unused lanes are zero. Keep the
		// original multiply then divide, and the title's byte cast even for
		// negative rotations (saturating SIMD packs would change them).
		const __m128 source = _mm_set_ps(N > 3 ? p[3].angle : 0.0f, N > 2 ? p[2].angle : 0.0f,
			N > 1 ? p[1].angle : 0.0f, p[0].angle);
		// Fixed-orientation emitters can publish the entire angle block in
		// one store. Test bits, not floating point equality: denormals must
		// take the original path even when DAZ or FTZ is enabled.
		const __m128i magnitude = _mm_slli_epi32(_mm_castps_si128(source), 1);
		if (_mm_movemask_epi8(_mm_cmpeq_epi32(magnitude, _mm_setzero_si128())) == 0xffff)
			std::memset(angles, 0, N);
		else
		{
			float scaled[4];
			_mm_storeu_ps(scaled, _mm_div_ps(_mm_mul_ps(source, _mm_set1_ps(255.0f)),
				_mm_set1_ps(2.0f * PI)));
			for (unsigned i = 0; i < N; ++i)
				angles[i] = static_cast<unsigned char>(scaled[i]);
		}
		if constexpr (packed)
			publish<N>(p, xyzs, positions, sizes, colors);
		else
		{
			for (unsigned i = 0; i < N; ++i)
			{
				positions[i].Set(p[i].x, p[i].y, p[i].z);
				sizes[i] = p[i].size;
				colors[i].Set(p[i].red, p[i].green, p[i].blue, p[i].alpha);
			}
			if (personalities)
				for (unsigned i = 0; i < N; ++i) personalities[i] = p[i].personality;
		}
		return true;
	}

public:
	explicit ParticleEffectStream(const ParticleRenderBounds &box) :
		bounds(box), center(_mm_set_ps(0, box.centerZ, box.centerY, box.centerX)),
		extent(_mm_set_ps(0, box.extentZ, box.extentY, box.extentX)) {}

	template<class Position, class Color>
	int compact(const ParticleRenderInput *input, unsigned count, unsigned capacity,
		Position *positions, Real *sizes, Color *colors, unsigned char *angles,
		unsigned *personalities) const
	{
		return compactSpan<false>(input, count, capacity, positions, sizes, colors, angles, personalities);
	}

	template<class Position, class Color>
	int compactBillboards(const ParticleRenderInput *input, unsigned count, unsigned capacity,
		Position *positions, Real *sizes, Color *colors, unsigned char *angles) const
	{
		return compactSpan<true>(input, count, capacity, positions, sizes, colors, angles, nullptr);
	}

private:
	template<bool packed, class Position, class Color>
	int compactSpan(const ParticleRenderInput *input, unsigned count, unsigned capacity,
		Position *positions, Real *sizes, Color *colors, unsigned char *angles,
		unsigned *personalities) const
	{
		// Callbacks can change the FP controls, even within a single frame.
		if (!input || !count || count >= 256 || count > capacity ||
			(_mm_getcsr() & _MM_MASK_MASK) != _MM_MASK_MASK) return -1;

		unsigned i = 0;
		for (; count - i >= 4; i += 4)
		{
			if (!whole<4, packed>(input + i, positions + i, sizes + i, colors + i,
				angles + i, !packed && personalities ? personalities + i : nullptr)) break;
		}
		if (i == count) return static_cast<int>(i);
		const unsigned tail = count - i;
		unsigned *ids = !packed && personalities ? personalities + i : nullptr;
		if (tail == 1)
			return static_cast<int>(i) + (whole<1, packed>(input + i, positions + i, sizes + i,
				colors + i, angles + i, ids) ? 1 : 0);
		if ((tail == 3 && whole<3, packed>(input + i, positions + i, sizes + i, colors + i, angles + i, ids)) ||
			(tail == 2 && whole<2, packed>(input + i, positions + i, sizes + i, colors + i, angles + i, ids)))
			return static_cast<int>(count);
		// No writes in a rejected block. Preserve the leading prefix and
		// compact the rest in list order. The initial checks also cover this suffix.
		return static_cast<int>(i) + CompactParticleSpan(input + i, tail, bounds, capacity - i,
			positions + i, sizes + i, colors + i, angles + i, ids);
	}
};

#endif
