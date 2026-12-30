/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include <emmintrin.h>
namespace rts { namespace render { namespace matrix_lanes {

inline __m128i ExceptionalMatrixLanes(const float *p)
{
	// The common case is zero or a normal float. Test IEEE magnitudes as
	// integers, leaving the caller's floating point control word untouched.
	// Adding the smallest normal magnitude moves infinities and NaNs into
	// the signed negative range. Nonzero subnormals also compare below twice
	// the smallest normal. Replay either exceptional case in scalar order.
	const __m128i magnitude = _mm_set1_epi32(0x7fffffff);
	const __m128i minimum = _mm_set1_epi32(0x00800000);
	const __m128i twiceMinimum = _mm_set1_epi32(0x01000000);
	const __m128i bits = _mm_and_si128(_mm_castps_si128(_mm_loadu_ps(p)), magnitude);
	const __m128i rare = _mm_cmplt_epi32(_mm_add_epi32(bits, minimum), twiceMinimum);
	return _mm_andnot_si128(_mm_cmpeq_epi32(bits, _mm_setzero_si128()), rare);
}

inline bool NormalOrZeroMatrix(const float *p, unsigned int count)
{
	if (count != 12 && count != 16) return false;
	// The normal upload is exactly three rows. Never load the fourth
	// row from that buffer, even if the destination is unaligned.
	const __m128i lo = _mm_or_si128(ExceptionalMatrixLanes(p), ExceptionalMatrixLanes(p + 4));
	const __m128i hi = count == 16 ?
		_mm_or_si128(ExceptionalMatrixLanes(p + 8), ExceptionalMatrixLanes(p + 12)) :
		ExceptionalMatrixLanes(p + 8);
	return _mm_movemask_epi8(_mm_or_si128(lo, hi)) == 0;
}

 } } }
#endif
