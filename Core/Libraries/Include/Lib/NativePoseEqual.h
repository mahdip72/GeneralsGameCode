/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/NativePerformance.h"
#include <emmintrin.h>

namespace rts::performance {

inline bool PoseEqualEnabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (!UseNativeDefaults()) return false;
	static const bool enabled = IsOne(Option("RTS_POSE_EQUAL"));
	return enabled;
#else
	return false;
#endif
}

// A root is three contiguous rows. Compare their representations, including
// the signs of zeros and all NaN payload bits, without raising FP exceptions.
inline bool EqualPose48SSE2(const void *left, const void *right)
{
	const auto *a = static_cast<const unsigned char *>(left);
	const auto *b = static_cast<const unsigned char *>(right);
	const auto row = [&](int offset) {
		return _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i *>(a + offset)),
			_mm_loadu_si128(reinterpret_cast<const __m128i *>(b + offset)));
	};
	return _mm_movemask_epi8(_mm_and_si128(_mm_and_si128(row(0), row(16)), row(32))) == 0xffff;
}

}
