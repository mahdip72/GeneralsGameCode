/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

// Both producer and render owner use exactly the original pivot and tie
// rules. This value-only kernel owns no game objects or thread state.
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <type_traits>
#if defined(_M_X64) || defined(__x86_64__)
#include <bit>
#include <emmintrin.h>
#include <xmmintrin.h>
#endif

namespace rts::render::triangle_order
{
// Only for a verified, serial, single-chunk packed cohort. The source
// count and every original R16 index offset fit in 16 bits there.
struct CompactTriangle
{
	float depth;
	unsigned short submissionIndex, firstIndex;

	CompactTriangle() = default;
	CompactTriangle(size_t source, unsigned offset, float z)
		: depth(z), submissionIndex(static_cast<unsigned short>(source)),
		  firstIndex(static_cast<unsigned short>(offset)) {}
};

static_assert(sizeof(CompactTriangle) == 8 && std::is_trivially_copyable_v<CompactTriangle>);

#if defined(_M_X64) || defined(__x86_64__)
// Pull out four depths in scan order, never interpreting source tags as
// floats. Compare using the producer's actual FP mode, including DAZ.
template<bool Reverse>
inline __m128 FourDepths(const CompactTriangle *p)
{
	__m128 a, b;
	memcpy(&a, p, sizeof(a));
	memcpy(&b, p + 2, sizeof(b));
	if constexpr (Reverse)
		return _mm_shuffle_ps(b, a, _MM_SHUFFLE(0, 2, 0, 2));
	return _mm_shuffle_ps(a, b, _MM_SHUFFLE(2, 0, 2, 0));
}

template<bool Reverse>
inline unsigned BlockStops(const CompactTriangle *p, __m128 pivot)
{
	const auto stops = [pivot](const CompactTriangle *start)
	{
		const __m128 z = FourDepths<Reverse>(start);
		return _mm_castps_si128(Reverse ? _mm_cmple_ps(z, pivot) : _mm_cmpge_ps(z, pivot));
	};
	const __m128i lo = _mm_packs_epi32(stops(p + (Reverse ? 12 : 0)), stops(p + (Reverse ? 8 : 4)));
	const __m128i hi = _mm_packs_epi32(stops(p + (Reverse ? 4 : 8)), stops(p + (Reverse ? 0 : 12)));
	return static_cast<unsigned>(_mm_movemask_epi8(_mm_packs_epi16(lo, hi)));
}

// The two blocks never overlap. Each set bit is exactly where the scalar
// scan would stop (including equality). Pair the nearest stops first. An
// unconsumed mask remains valid because only consumed positions were swapped.
inline void ScanCompactBlocks(CompactTriangle *&left, CompactTriangle *&right, float depth)
{
	const __m128 pivot = _mm_set1_ps(depth);
	unsigned l = 0, r = 0;
	while (right - left >= 31)
	{
		if (!l) l = BlockStops<false>(left, pivot);
		if (!r) r = BlockStops<true>(right - 15, pivot);
		while (l && r)
		{
			std::swap(left[std::countr_zero(l)], right[-std::countr_zero(r)]);
			l &= l - 1;
			r &= r - 1;
		}
		if (!l) left += 16;
		if (!r) right -= 16;
	}
	if (l) left += std::countr_zero(l);
	if (r) right -= std::countr_zero(r);
}

// Finish 4..31 remaining records using two masks over the same interval.
// The last four lanes may overlap the previous load. ORing those identical
// bits avoids reading past either guard or rounding to a padded extent.
inline CompactTriangle *ScanCompactTail(CompactTriangle *left, CompactTriangle *right, float depth)
{
	const __m128 pivot = _mm_set1_ps(depth);
	const unsigned last = static_cast<unsigned>(right - left) - 3;
	unsigned l = 0, r = 0;
	for (unsigned i = 0; ; i = (std::min)(i + 4, last))
	{
		const __m128 z = FourDepths<false>(left + i);
		l |= static_cast<unsigned>(_mm_movemask_ps(_mm_cmpge_ps(z, pivot))) << i;
		r |= static_cast<unsigned>(_mm_movemask_ps(_mm_cmple_ps(z, pivot))) << i;
		if (i == last) break;
	}

	// Only consumed stops change. After each swap the previous left stop
	// holds a value <= pivot, so the descending scan must stop there even
	// if its original mask bit was clear. The same guard holds on entry.
	CompactTriangle *guard = left - 1;
	while (r)
	{
		const unsigned j = 31U - std::countl_zero(r);
		CompactTriangle *b = left + j;
		if (!l) return (std::max)(guard, b);
		CompactTriangle *a = left + std::countr_zero(l);
		if (a > b) return (std::max)(guard, b);
		// Equal stops at the same address cause a self-swap and one final
		// decrement. Every position since the left guard was < pivot.
		if (a == b) return b - 1;
		std::swap(*a, *b);
		guard = a;
		l &= l - 1;
		r ^= 1U << j;
	}
	return guard;
}
#endif

template<class Triangle>
void InsertionSort(Triangle *begin, Triangle *end)
{
	for (Triangle *iter = begin + 1; iter < end; ++iter)
	{
		Triangle value = iter[0];
		Triangle *insert = iter;
		while (insert != begin && insert[-1].depth > value.depth)
		{
			insert[0] = insert[-1];
			insert -= 1;
		}
		insert[0] = value;
	}
}

// The legacy partition determines the permutation of equal depths. Always
// choose and place exactly the same pivot before sorting either child.
template<bool CompactScan = false, class Triangle>
Triangle *PartitionTriangles(Triangle *begin, Triangle *end)
{
	Triangle *middle = begin + (end - begin) / 2;
	std::swap(middle[0], begin[1]);
	if (begin[1].depth > end[-1].depth)
		std::swap(begin[1], end[-1]);
	if (begin[0].depth > end[-1].depth)
		std::swap(begin[0], end[-1]);
	if (begin[1].depth > begin[0].depth)
		std::swap(begin[1], begin[0]);

	const float pivotDepth = begin[0].depth;
	Triangle *beginGuard = begin + 1;
	Triangle *endGuard = end - 1;
	Triangle *left = begin + 2;
	Triangle *right = end - 2;
#if defined(_M_X64) || defined(__x86_64__)
	if constexpr (std::is_same_v<Triangle, CompactTriangle>)
	{
		if (end - begin >= (CompactScan ? 35 : 64)) ScanCompactBlocks(left, right, pivotDepth);
		if constexpr (CompactScan)
		{
			// The interior excludes the pivot and both guards. Large block
			// scans reduce it below 32. Tiny residuals use the scalar scan.
			if (right - left >= 3)
			{
				right = ScanCompactTail(left, right, pivotDepth);
				std::swap(begin[0], right[0]);
				return right;
			}
		}
	}
#endif
	for (;;)
	{
		while (left < endGuard && left[0].depth < pivotDepth) ++left;
		while (right > beginGuard && right[0].depth > pivotDepth) --right;
		if (right < left)
			break;
		std::swap(left[0], right[0]);
		++left;
		--right;
	}
	std::swap(begin[0], right[0]);
	return right;
}

template<bool CompactScan = false, class Triangle>
void Sort(Triangle *begin, Triangle *end)
{
	// Process the smaller child first as before. Iterating the larger
	// keeps the stack logarithmic even with repeatedly skewed partitions.
	while (end - begin > 16)
	{
		Triangle *right = PartitionTriangles<CompactScan>(begin, end);
		if (right - begin > end - (right + 1))
		{
			Sort<CompactScan>(right + 1, end);
			end = right;
		}
		else
		{
			Sort<CompactScan>(begin, right);
			begin = right + 1;
		}
	}
	InsertionSort(begin, end);
}

}
