/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#define RTS_HAS_NATIVE_POINT_KEYS 1
#include "Lib/NativePerformance.h"
#include <cstring>
#include <emmintrin.h>
#include <xmmintrin.h>

namespace rts::point
{
#if defined(RTS_NATIVE_SORTING_TESTS)
inline bool testKeys = false;
inline unsigned testReused = 0, testLayouts = 0;
#endif

inline bool UseKeys()
{
#if defined(RTS_NATIVE_SORTING_TESTS)
	return testKeys;
#else
	static const bool enabled = performance::UseNativeDefaults() &&
		performance::IsOne(std::getenv("RTS_POINT_AHEAD")) &&
		performance::IsOne(std::getenv("RTS_POINT_KEYS"));
	return enabled;
#endif
}

constexpr unsigned VertexBytes = 44;
struct QuadKeys
{
	float left, right;
	unsigned controls;
};

// Restrict each magnitude to [2^-60, 2^60] or either signed zero.
// A nonzero sum is then at least 2^-83 (the smallest
// participating float quantum), and even the largest sum fits easily.
// Only the inexact status flag can be raised by these two triangles.
inline bool ReadDepth(const unsigned char *vertex, float &z) noexcept
{
	unsigned bits;
	std::memcpy(&bits, vertex + 2 * sizeof(float), sizeof(bits));
	std::memcpy(&z, &bits, sizeof(z));
	bits &= 0x7fffffffU;
	return !bits || (bits >= 0x21800000U && bits <= 0x5d800000U);
}

// Called on the worker under its snapshot's FP controls, after packing
// the final vertex images. Never derive the triangle key from the center.
inline void BuildKeys(const void *packed, unsigned quadCount, QuadKeys *keys) noexcept
{
	const unsigned mode = _mm_getcsr() & ~_MM_EXCEPT_MASK;
	const auto *v = static_cast<const unsigned char *>(packed);
	for (unsigned i = 0; i < quadCount; ++i, v += VertexBytes * 4)
	{
		float a, b, c, e;
		if ((mode & (_MM_MASK_MASK | _MM_ROUND_MASK)) != _MM_MASK_MASK ||
			!ReadDepth(v, a) || !ReadDepth(v + VertexBytes, b) ||
			!ReadDepth(v + 2 * VertexBytes, c) || !ReadDepth(v + 3 * VertexBytes, e))
		{
			keys[i] = {0.f, 0.f, ~0U};
			continue;
		}
		const auto ac = _mm_setr_ps(a, c, a, c);
		const auto be = _mm_setr_ps(b, e, b, e);
		const auto ca = _mm_setr_ps(c, a, c, a);
		const auto z = _mm_div_ps(_mm_add_ps(_mm_add_ps(ac, be), ca), _mm_set1_ps(3.0f));
		keys[i] = {_mm_cvtss_f32(z), _mm_cvtss_f32(_mm_shuffle_ps(z, z, 0x55)), mode};
	}
}

// Synchronous GAME-thread witness for one ordinary sorted submission.
// Nested submissions can install their own scope. Only a byte match at
// the actual capture point can transfer the optional keys to the sorter.
class KeyScope
{
	inline static thread_local const KeyScope *current = nullptr;
	const KeyScope *previous;
	const void *committed, *packed;
	const QuadKeys *keys;
	unsigned count, controls;

public:
	KeyScope(const void *live, const void *images, unsigned quads, const QuadKeys *depths,
		unsigned mxcsr) noexcept :
		previous(current), committed(live), packed(images), keys(depths), count(quads),
		controls(mxcsr & ~_MM_EXCEPT_MASK)
	{
		current = this;
	}
	KeyScope(const KeyScope &) = delete;
	KeyScope &operator=(const KeyScope &) = delete;
	~KeyScope() { current = previous; }

	// Capture always writes the authoritative live bytes to a distinct
	// queue reservation. A key miss never causes a second copy or retry.
	static bool Capture(const void *live, void *captured, unsigned quads, QuadKeys *out) noexcept
	{
		constexpr unsigned stride = 4 * VertexBytes;
		static_assert(stride % sizeof(__m128i) == 0);
		const auto *scope = current;
		if (!out || !scope || scope->committed != live || scope->count != quads ||
			!scope->keys || !scope->packed || scope->controls > 0xffffU ||
			(scope->controls & (_MM_MASK_MASK | _MM_ROUND_MASK)) != _MM_MASK_MASK)
		{
			std::memcpy(captured, live, quads * stride);
			return false;
		}
		// Compare in registers during the one required geometry copy. The
		// 176-byte quads and both input addresses may be only float aligned.
		auto *dst = static_cast<unsigned char *>(captured);
		const auto *src = static_cast<const unsigned char *>(live);
		const auto *expected = static_cast<const unsigned char *>(scope->packed);
		auto changed = _mm_setzero_si128();
		unsigned mismatch = 0;
		for (unsigned i = 0; i < quads; ++i)
		{
			for (unsigned j = 0; j < stride; j += sizeof(__m128i))
			{
				__m128i actual, image;
				std::memcpy(&actual, src + j, sizeof(actual));
				std::memcpy(&image, expected + j, sizeof(image));
				std::memcpy(dst + j, &actual, sizeof(actual));
				changed = _mm_or_si128(changed, _mm_xor_si128(actual, image));
			}
			src += stride;
			expected += stride;
			dst += stride;
			const auto key = scope->keys[i];
			mismatch |= key.controls ^ scope->controls;
			out[i] = key;
		}
		return !mismatch && _mm_movemask_epi8(_mm_cmpeq_epi8(changed, _mm_setzero_si128())) == 0xffff;
	}
};
}
#endif
