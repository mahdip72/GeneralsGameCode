/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#include "Utility/CppMacros.h"
#include "NativePoseData.h"
#include "pivot.h"
#include "WWMath/wwmath.h"
#include <bit>
#include <string.h>
#include <immintrin.h>

namespace rts::animation {
namespace {

// Adjacent packed groups occupy independent halves. Their original
// endpoint layout, linear masks and scalar tail need no repacking.
__forceinline __m256 Join(__m128 low, __m128 high)
{
	return _mm256_insertf128_ps(_mm256_castps128_ps256(low), high, 1);
}

__forceinline bool Sines(__m256 angles, __m256 &sine)
{
	const auto one = _mm256_set1_ps(1.0f);
	constexpr float scale = float(SIN_TABLE_SIZE) / (2.0f * WWMATH_PI);
	const auto index = _mm256_mul_ps(angles, _mm256_set1_ps(scale));
	const auto valid = _mm256_and_ps(_mm256_cmp_ps(index, _mm256_setzero_ps(), _CMP_GE_OQ),
		_mm256_cmp_ps(index, _mm256_set1_ps(float(SIN_TABLE_SIZE - 1)), _CMP_LT_OQ));
	if (_mm256_movemask_ps(valid) != 255) return false;
	const auto integer = _mm256_cvttps_epi32(index);
	const auto fraction = _mm256_sub_ps(index, _mm256_cvtepi32_ps(integer));
	// A table access consumes exactly two adjacent floats. Join matching
	// pairs of the low and high group before separating the endpoints.
	int offsets[8];
	memcpy(offsets, &integer, sizeof(offsets));
	const auto load = [&](int lane) {
		return _mm_loadl_epi64(reinterpret_cast<const __m128i *>(_FastSinTable + offsets[lane]));
	};
	const auto pair = [&](int i) {
		return Join(_mm_castsi128_ps(_mm_unpacklo_epi64(load(i), load(i + 1))),
			_mm_castsi128_ps(_mm_unpacklo_epi64(load(i + 4), load(i + 5))));
	};
	const auto lo = pair(0), hi = pair(2);
	const auto left = _mm256_shuffle_ps(lo, hi, _MM_SHUFFLE(2,0,2,0));
	const auto right = _mm256_shuffle_ps(lo, hi, _MM_SHUFFLE(3,1,3,1));
	sine = _mm256_add_ps(_mm256_mul_ps(_mm256_sub_ps(one, fraction), left),
		_mm256_mul_ps(fraction, right));
	return true;
}

template<int Row>
__forceinline void StoreRows(RawPoseSample *out, __m256 x, __m256 y, __m256 z)
{
	const auto xy0 = _mm256_unpacklo_ps(x, y), xy1 = _mm256_unpackhi_ps(x, y);
	const auto zw0 = _mm256_unpacklo_ps(z, _mm256_setzero_ps());
	const auto zw1 = _mm256_unpackhi_ps(z, _mm256_setzero_ps());
	const auto store = [&](int i, __m256 rows) {
		_mm_storeu_ps(&out[i].Rotation[Row].X, _mm256_castps256_ps128(rows));
		_mm_storeu_ps(&out[i + 4].Rotation[Row].X, _mm256_extractf128_ps(rows, 1));
	};
	store(0, _mm256_shuffle_ps(xy0, zw0, _MM_SHUFFLE(1,0,1,0)));
	store(1, _mm256_shuffle_ps(xy0, zw0, _MM_SHUFFLE(3,2,3,2)));
	store(2, _mm256_shuffle_ps(xy1, zw1, _MM_SHUFFLE(1,0,1,0)));
	store(3, _mm256_shuffle_ps(xy1, zw1, _MM_SHUFFLE(3,2,3,2)));
}

__forceinline bool SampleEight(const PackedRotationInterval &lo, const PackedRotationInterval &hi,
	__m256 t, RawPoseSample *out)
{
	const auto mask = Join(lo.Linear, hi.Linear);
	const int linear = _mm256_movemask_ps(mask);
	__m256 alpha, beta;
	if (linear == 255) {
		alpha = t;
		beta = _mm256_sub_ps(_mm256_set1_ps(1.0f), t);
	} else {
		// A fully linear group has no initialized Theta/Inverse. Use the
		// active half twice, so even discarded arithmetic repeats real work.
		const auto &a = (linear & 15) == 15 ? hi : lo;
		const auto &b = (linear & 240) == 240 ? lo : hi;
		const auto theta = Join(a.Theta, b.Theta);
		const auto inverse = Join(a.Inverse, b.Inverse);
		const auto scaled = _mm256_mul_ps(t, theta);
		if (!Sines(_mm256_sub_ps(theta, scaled), beta) || !Sines(scaled, alpha)) return false;
		alpha = _mm256_mul_ps(alpha, inverse);
		beta = _mm256_mul_ps(beta, inverse);
		if (linear) {
			alpha = _mm256_blendv_ps(alpha, t, mask);
			beta = _mm256_blendv_ps(beta, _mm256_sub_ps(_mm256_set1_ps(1.0f), t), mask);
		}
	}
	alpha = _mm256_xor_ps(alpha, Join(lo.Flip, hi.Flip));
	const auto column = [&](int i) {
		return _mm256_add_ps(_mm256_mul_ps(beta, Join(lo.A[i], hi.A[i])),
			_mm256_mul_ps(alpha, Join(lo.B[i], hi.B[i])));
	};
	const auto x = column(0), y = column(1), z = column(2), w = column(3);
	const auto unusual = [](__m256 v) {
		const auto bits = _mm256_and_si256(_mm256_castps_si256(v), _mm256_set1_epi32(0x7fffffff));
		return _mm256_cmpgt_epi32(bits, _mm256_set1_epi32(0x40800000));
	};
	const auto bad = _mm256_or_si256(_mm256_or_si256(unusual(x), unusual(y)),
		_mm256_or_si256(unusual(z), unusual(w)));
	if (!_mm256_testz_si256(bad, bad)) return false;

	// Same checked range and ordinary MXCSR as BuildPoseColumns<true>.
	const auto diagonal = [](__m256 sum) {
		return _mm256_sub_ps(_mm256_set1_ps(1.0f), _mm256_add_ps(sum, sum));
	};
	const auto two = _mm256_set1_ps(2.0f);
	const auto xx = _mm256_mul_ps(x, x), yy = _mm256_mul_ps(y, y), zz = _mm256_mul_ps(z, z);
	const auto xy = _mm256_mul_ps(x, y), zx = _mm256_mul_ps(z, x), yz = _mm256_mul_ps(y, z);
	const auto xw = _mm256_mul_ps(x, w), yw = _mm256_mul_ps(y, w), zw = _mm256_mul_ps(z, w);
	StoreRows<0>(out, diagonal(_mm256_add_ps(yy, zz)), _mm256_mul_ps(two, _mm256_sub_ps(xy, zw)),
		_mm256_mul_ps(two, _mm256_add_ps(zx, yw)));
	StoreRows<1>(out, _mm256_mul_ps(two, _mm256_add_ps(xy, zw)), diagonal(_mm256_add_ps(zz, xx)),
		_mm256_mul_ps(two, _mm256_sub_ps(yz, xw)));
	StoreRows<2>(out, _mm256_mul_ps(two, _mm256_sub_ps(zx, yw)), _mm256_mul_ps(two, _mm256_add_ps(yz, xw)),
		diagonal(_mm256_add_ps(yy, xx)));
	return true;
}

// For world application each half contains one complete XYZW matrix
// row. The third row repeats itself, including its exact FP operations.
__forceinline __m256 Repeat(__m128 row)
{
	return Join(row, row);
}

template<int Lane>
__forceinline __m256 Broadcast(__m256 rows)
{
	return _mm256_permute_ps(rows, _MM_SHUFFLE(Lane, Lane, Lane, Lane));
}

__forceinline __m256 Product(__m256 left, const Matrix3D &right)
{
	const auto x = _mm256_mul_ps(Broadcast<0>(left), Repeat(_mm_loadu_ps(&right[0].X)));
	const auto y = _mm256_mul_ps(Broadcast<1>(left), Repeat(_mm_loadu_ps(&right[1].X)));
	const auto z = _mm256_mul_ps(Broadcast<2>(left), Repeat(_mm_loadu_ps(&right[2].X)));
	return _mm256_add_ps(_mm256_add_ps(x, y), z);
}

__forceinline __m256 WorldRows(__m256 parent, const Matrix3D &base,
	const Matrix3D &rotation, __m256 translation)
{
	const auto row = Product(parent, base);
	const auto terms = _mm256_mul_ps(row, translation);
	const auto xy = _mm256_add_ps(Broadcast<0>(terms), Broadcast<1>(terms));
	const auto xyz = _mm256_add_ps(xy, Broadcast<2>(terms));
	const auto offset = _mm256_add_ps(Broadcast<3>(row), Broadcast<3>(parent));
	const auto position = _mm256_add_ps(offset, xyz);
	const auto rotated = Product(row, rotation);
	// Only the W column gets this final add. All other lanes in the
	// position calculation duplicated W, not a discarded XYZ sum.
	return _mm256_blend_ps(rotated, _mm256_add_ps(position, Broadcast<3>(rotated)), 0x88);
}

__forceinline __m256i Exceptional(__m256 rows)
{
	const auto exponent = _mm256_set1_epi32(0x7f800000);
	return _mm256_cmpeq_epi32(_mm256_and_si256(_mm256_castps_si256(rows), exponent), exponent);
}

}

__declspec(noinline) bool SamplePoseWideAVX2(const PackedRotationInterval *groups, int blocks,
	float ratio, RawPoseSample *out)
{
	const unsigned saved = _mm_getcsr();
	const auto bits = std::bit_cast<unsigned>(ratio);
	bool ok = (saved & ~_MM_EXCEPT_MASK) == _MM_MASK_MASK && blocks > 0 && blocks <= 7 &&
		bits >= 0x00800000u && bits < 0x3f800000u;
	for (int i = 0; ok && i < blocks; ++i)
		ok = SampleEight(groups[i * 2], groups[i * 2 + 1], _mm256_set1_ps(ratio), out + i * 8);
	// No slot is published on failure. Restore even the sticky flags so a
	// rejected pair cannot affect the original sampler's exception history.
	if (!ok) _mm_setcsr(saved);
	_mm256_zeroupper();
	return ok;
}

// The caller verified standard masked MXCSR and a dense, nonempty
// interval. Stop before any controlled bone. Live parent reads and child
// writes stay in the original order, even for an unusual topology.
__declspec(noinline) int ApplyPoseWorldAVX2(PivotClass *pivots, int sampled,
	const RawPoseSample *samples, float scale)
{
	const auto scales = _mm_setr_ps(scale, scale, scale, 1.0f);
	int i = 1;
	for (; i < sampled; ++i) {
		auto &p = pivots[i];
		if (p.Is_Captured() || !p.Parent) break;
		const auto &parent = p.Parent->Transform;
		const auto &s = samples[i];
		const auto &v = s.Translation;
		const auto t = Repeat(_mm_mul_ps(_mm_setr_ps(v.X, v.Y, v.Z, 1.0f), scales));
		const auto ab = Join(_mm_loadu_ps(&parent[0].X), _mm_loadu_ps(&parent[1].X));
		const auto c = Repeat(_mm_loadu_ps(&parent[2].X));
		const auto first = WorldRows(ab, p.BaseTransform, s.Rotation, t);
		const auto last = WorldRows(c, p.BaseTransform, s.Rotation, t);
		// A nonfinite output must take the original NaN payload path.
		// No writes yet for this bone. Repeating the same masked arithmetic
		// in the owner loop can only raise the same sticky flags.
		const auto bad = _mm256_or_si256(Exceptional(first), Exceptional(last));
		if (!_mm256_testz_si256(bad, bad)) break;
		_mm_storeu_ps(&p.Transform[0].X, _mm256_castps256_ps128(first));
		_mm_storeu_ps(&p.Transform[1].X, _mm256_extractf128_ps(first, 1));
		_mm_storeu_ps(&p.Transform[2].X, _mm256_castps256_ps128(last));
		p.IsVisible = s.Visible;
	}
	_mm256_zeroupper();
	return i;
}

}
