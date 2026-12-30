/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <cstddef>
#include <cstring>
#if defined(_M_X64) && !defined(_M_ARM64EC)
#include <emmintrin.h>
#endif

namespace rts { namespace render { namespace detail {

// Source is a sealed CPU block. The caller has proved local indices and
// the enclosing R16 vertex span. Mapped output may be write-combined, so
// issue only forward stores, including the final partial vector.
inline void WriteRebasedR16(unsigned short *output, const unsigned short *source,
	unsigned count, unsigned base)
{
#if defined(_M_X64) && !defined(_M_ARM64EC)
	const __m128i offsets = _mm_set1_epi16(static_cast<short>(base));
	while (count >= 8)
	{
		__m128i local;
		std::memcpy(&local, source, sizeof(local));
		const __m128i rebased = _mm_add_epi16(local, offsets);
		std::memcpy(output, &rebased, sizeof(rebased));
		source += 8;
		output += 8;
		count -= 8;
	}
	if (count >= 4)
	{
		__m128i local = _mm_setzero_si128();
		std::memcpy(&local, source, 8);
		const __m128i rebased = _mm_add_epi16(local, offsets);
		std::memcpy(output, &rebased, 8);
		source += 4;
		output += 4;
		count -= 4;
	}
#endif
	for (unsigned i = 0; i < count; ++i)
		output[i] = static_cast<unsigned short>(source[i] + base);
}

// Nonempty, fully initialized range in a CPU byte mirror. Work in signed
// order after flipping the high bit so SSE2 min/max cover 0..65535 exactly.
inline void ReadR16Extrema(const unsigned char *source, unsigned count,
	unsigned &minimum, unsigned &maximum)
{
#if defined(_M_X64) && !defined(_M_ARM64EC)
	if (count >= 4)
	{
		const __m128i sign = _mm_set1_epi16(-32768);
		__m128i values;
		// Seed with the last vector and walk forward in full steps.
		// Rereading overlapping values preserves both extrema. For a
		// single quad (six indices) use two in-range half vectors.
		const unsigned char *last = source;
		if (count >= 8)
		{
			last += static_cast<std::size_t>(count - 8) * 2;
			std::memcpy(&values, last, sizeof(values));
		}
		else
		{
			std::memcpy(&values, source, 8);
			std::memcpy(reinterpret_cast<unsigned char *>(&values) + 8, source + (count - 4) * 2, 8);
		}
		__m128i low = _mm_xor_si128(values, sign), high = low;
		while (source < last)
		{
			std::memcpy(&values, source, sizeof(values));
			values = _mm_xor_si128(values, sign);
			low = _mm_min_epi16(low, values);
			high = _mm_max_epi16(high, values);
			source += sizeof(values);
		}
		low = _mm_min_epi16(low, _mm_srli_si128(low, 8));
		high = _mm_max_epi16(high, _mm_srli_si128(high, 8));
		low = _mm_min_epi16(low, _mm_srli_si128(low, 4));
		high = _mm_max_epi16(high, _mm_srli_si128(high, 4));
		low = _mm_min_epi16(low, _mm_srli_si128(low, 2));
		high = _mm_max_epi16(high, _mm_srli_si128(high, 2));
		minimum = _mm_extract_epi16(low, 0) ^ 0x8000u;
		maximum = _mm_extract_epi16(high, 0) ^ 0x8000u;
		return;
	}
#endif
	unsigned short first;
	std::memcpy(&first, source, sizeof(first));
	minimum = maximum = first;
	for (unsigned i = 1; i < count; ++i)
	{
		unsigned short value;
		std::memcpy(&value, source + static_cast<std::size_t>(i) * 2, sizeof(value));
		if (value < minimum) minimum = value;
		if (value > maximum) maximum = value;
	}
}

} } }
