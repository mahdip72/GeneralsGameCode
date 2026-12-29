#ifndef RTS_RENDERER_THREADEDDRAWBYTES_H
#define RTS_RENDERER_THREADEDDRAWBYTES_H

#include <cstddef>
#include <cstring>
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
#include <emmintrin.h>
#endif

namespace rts::render::packet_detail
{
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
// SSE2 is baseline on x64. Uploads can leave either operand unaligned.
// Compare the full representation, including signed zero and padding.
__forceinline __m128i EqualLanes(const unsigned char *a, const unsigned char *b)
{
	return _mm_cmpeq_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i *>(a)),
		_mm_loadu_si128(reinterpret_cast<const __m128i *>(b)));
}

__forceinline __m128i EqualBlock(const unsigned char *a, const unsigned char *b)
{
	const auto low = _mm_and_si128(EqualLanes(a, b), EqualLanes(a + 16, b + 16));
	const auto high = _mm_and_si128(EqualLanes(a + 32, b + 32), EqualLanes(a + 48, b + 48));
	return _mm_and_si128(low, high);
}

template<std::size_t Blocks>
__forceinline bool EqualGroup(const unsigned char *a, const unsigned char *b)
{
	static_assert(Blocks >= 1 && Blocks <= 4);
	auto match = EqualBlock(a, b);
	if constexpr (Blocks >= 2)
		match = _mm_and_si128(match, EqualBlock(a + 64, b + 64));
	if constexpr (Blocks == 3)
		match = _mm_and_si128(match, EqualBlock(a + 128, b + 128));
	if constexpr (Blocks == 4)
	{
		const auto high = _mm_and_si128(EqualBlock(a + 128, b + 128), EqualBlock(a + 192, b + 192));
		match = _mm_and_si128(match, high);
	}
	return _mm_movemask_epi8(match) == 0xffff;
}
#endif

template<std::size_t Bytes>
inline bool SameDrawBytes(const unsigned char *a, const unsigned char *b)
{
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
	static_assert(Bytes >= 64, "Expected at least one complete draw block");
	// Reject a different header immediately. For long matching spans,
	// reduce sixteen vectors before extracting a scalar mask and branching.
	if (!EqualGroup<1>(a, b)) return false;
	constexpr std::size_t groups = (Bytes - 64) / 256;
	if constexpr (groups != 0)
		for (std::size_t i = 0; i < groups; ++i)
			if (!EqualGroup<4>(a + 64 + i * 256, b + 64 + i * 256)) return false;
	// Round only the remainder up to a block. End-align the group so it
	// overlaps at most 63 bytes and never crosses either span boundary.
	constexpr std::size_t tail = ((Bytes - 64) % 256 + 63) / 64;
	if constexpr (tail != 0)
		return EqualGroup<tail>(a + (Bytes - tail * 64), b + (Bytes - tail * 64));
	return true;
#else
	return std::memcmp(a, b, Bytes) == 0;
#endif
}
}
#endif
