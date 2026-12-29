/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#ifndef RTS_RENDERER_IMMUTABLE_SHADOW_GEOMETRY_H
#define RTS_RENDERER_IMMUTABLE_SHADOW_GEOMETRY_H

// A render packet can release the last reference on the device thread.
// Keep storage independent of both W3D's debug macros and the game allocator.
#pragma push_macro("malloc")
#pragma push_macro("free")
#pragma push_macro("new")
#undef malloc
#undef free
#undef new
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <new>
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include <emmintrin.h>
#include "Lib/NativePerformance.h"
#endif

namespace rts
{
class ImmutableShadowSnapshot;
namespace render
{

namespace shadow_lanes
{
inline bool Enabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	// A library caller can precede the title entry point. Never cache
	// the pre-startup choice as the native game's selection.
	if (rts::performance::UseNativeDefaults())
	{
		static const bool enabled = rts::performance::IsOne(rts::performance::Option("RTS_SHADOW_LANES"));
		return enabled;
	}
	static const bool requested = rts::performance::IsOne(std::getenv("RTS_SHADOW_LANES"));
	return requested;
#else
	return false;
#endif
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
// Shift each sign out and put the eight exponent bits in byte 3 of
// each dword. An unsigned byte maximum then preserves any exponent 255.
inline __m128i ExponentBytes(const void *values)
{
	__m128i bits;
	std::memcpy(&bits, values, sizeof(bits));
	return _mm_slli_epi32(bits, 1);
}

inline bool FiniteExponents(__m128i peak)
{
	// Ignore bytes 0..2 in every dword, even if all mantissa bits are set.
	return (_mm_movemask_epi8(_mm_cmpeq_epi8(peak, _mm_set1_epi8(-1))) & 0x8888) == 0;
}
#endif

// Test exponent bits, including signalling NaNs under fast floating point.
// A packed pass reads only complete groups. XYZ need not be 16-byte aligned.
template<bool Packed>
inline bool Finite(const void *values, unsigned int count)
{
	static_assert(sizeof(float) == sizeof(unsigned int), "32-bit shadow components");
	const auto *bytes = static_cast<const unsigned char *>(values);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	if (Packed)
	{
		__m128i peak = _mm_setzero_si128();
		while (count >= 4)
		{
			peak = _mm_max_epu8(peak, ExponentBytes(bytes));
			bytes += sizeof(peak);
			count -= 4;
		}
		if (!FiniteExponents(peak)) return false;
	}
#endif
	for (unsigned int i = 0; i < count; ++i)
	{
		unsigned int bits;
		std::memcpy(&bits, bytes + i * sizeof(float), sizeof(bits));
		if ((bits & 0x7f800000u) == 0x7f800000u) return false;
	}
	return true;
}

// Called only after validating the 1..16384 vertex limit. Saturation
// keeps the comparison unsigned, including invalid indices above 0x7fff.
template<bool Packed>
inline bool InRange(const unsigned short *indices, unsigned int count, unsigned int vertices)
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	if (Packed)
	{
		const __m128i last = _mm_set1_epi16(static_cast<short>(vertices - 1u));
		__m128i excess = _mm_setzero_si128();
		while (count >= 8)
		{
			__m128i elements;
			std::memcpy(&elements, indices, sizeof(elements));
			excess = _mm_or_si128(excess, _mm_subs_epu16(elements, last));
			indices += 8;
			count -= 8;
		}
		if (_mm_movemask_epi8(_mm_cmpeq_epi16(excess, _mm_setzero_si128())) != 0xffff) return false;
	}
#endif
	for (unsigned int i = 0; i < count; ++i)
		if (indices[i] >= vertices) return false;
	return true;
}
} // namespace shadow_lanes

// One sealed, object-space XYZ/R16 triangle list. Published blocks never
// borrow caster memory. The cache and each in-flight packet own references.
class ImmutableShadowGeometry final
{
public:
	enum { MaxVertices = 16384, MaxIndices = 49152, MaxDraws = 32 };

	// Returns one owned reference, or null before any queue admission.
	static const ImmutableShadowGeometry *Create(const void *xyz, unsigned int vertexCount,
		const unsigned short *indices, unsigned int indexCount)
	{
		if (!xyz || !indices || !vertexCount || vertexCount > MaxVertices ||
			!indexCount || indexCount > MaxIndices || indexCount % 3)
			return nullptr;
		if (shadow_lanes::Enabled())
		{
			if (!shadow_lanes::Finite<true>(xyz, vertexCount * 3u) ||
				!shadow_lanes::InRange<true>(indices, indexCount, vertexCount)) return nullptr;
		}
		else if (!shadow_lanes::Finite<false>(xyz, vertexCount * 3u) ||
			!shadow_lanes::InRange<false>(indices, indexCount, vertexCount)) return nullptr;

		const unsigned int bytes = StorageBytes(vertexCount, indexCount);
		if (!Reserve(bytes)) return nullptr;
		void *memory = std::malloc(bytes);
		if (!memory)
		{
			LiveBytes().fetch_sub(bytes, std::memory_order_relaxed);
			return nullptr;
		}

		auto *block = ::new (memory) ImmutableShadowGeometry(vertexCount, indexCount);
		auto *points = ::new (block + 1) float[3u * vertexCount];
		auto *elements = ::new (points + 3u * vertexCount) unsigned short[indexCount];
		std::memcpy(points, xyz, sizeof(float) * 3u * vertexCount);
		std::memcpy(elements, indices, sizeof(unsigned short) * indexCount);
		return block;
	}

	const float *VertexData() const { return reinterpret_cast<const float *>(this + 1); }
	const unsigned short *IndexData() const
	{ return reinterpret_cast<const unsigned short *>(VertexData() + 3u * vertices); }
	unsigned int VertexCount() const { return vertices; }
	unsigned int IndexCount() const { return indices; }
	void AddRef() const { references.fetch_add(1, std::memory_order_relaxed); }
	unsigned int ReferenceCount() const { return references.load(std::memory_order_relaxed); }

	// Optional GPU residency key. Only the identity is mutable, never the
	// geometry or its counts. No CPU pointer or reference survives in a
	// residency table. Zero permanently disables new keys on exhaustion.
	unsigned int StreamIdentity() const
	{
		unsigned int id = identity.load(std::memory_order_relaxed);
		if (id) return id;
		static std::atomic<unsigned int> next(1);
		unsigned int candidate = next.load(std::memory_order_relaxed);
		while (candidate && !next.compare_exchange_weak(candidate, candidate + 1, std::memory_order_relaxed)) {}
		if (!candidate) return 0;
		return identity.compare_exchange_strong(id, candidate, std::memory_order_relaxed) ? candidate : id;
	}

	void Release() const
	{
		if (references.fetch_sub(1, std::memory_order_acq_rel) != 1) return;
		const unsigned int bytes = StorageBytes(vertices, indices);
		auto *block = const_cast<ImmutableShadowGeometry *>(this);
		block->~ImmutableShadowGeometry();
		std::free(block);
		LiveBytes().fetch_sub(bytes, std::memory_order_relaxed);
	}

private:
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	friend class ::rts::ImmutableShadowSnapshot;

	// Consume the snapshot's last producer reference. The caller revokes
	// visits and promotes all synchronous borrowers before entering here.
	// Only the same terminal decrement that would ordinarily free the block
	// can transfer storage. A queued packet may still own the old bytes.
	static const ImmutableShadowGeometry *RetireAndPack(const ImmutableShadowGeometry *owned,
		const void *xyz, const unsigned short *indices, bool &shared)
	{
		shared = owned->references.fetch_sub(1, std::memory_order_acq_rel) != 1;
		if (shared) return nullptr; // Another thread may already have freed it.

		const unsigned int nv = owned->VertexCount(), ni = owned->IndexCount();
		const unsigned short *sealed = owned->IndexData();
		float *points = const_cast<float *>(owned->VertexData());
		auto *storage = const_cast<ImmutableShadowGeometry *>(owned);
		storage->~ImmutableShadowGeometry();

		// The XYZ and R16 arrays were constructed separately by Create.
		// Their lifetime and the exact budget charge span this header
		// replacement. A new header always starts with identity zero, even
		// when only one tip moved and vertex and index counts match.
		auto *fresh = ::new (storage) ImmutableShadowGeometry(nv, ni);
		if (!xyz || !indices || std::memcmp(indices, sealed, sizeof(unsigned short) * ni) ||
			!shadow_lanes::Finite<true>(xyz, 3u * nv))
		{
			fresh->Release();
			return nullptr;
		}
		// Identical indices already passed the unsigned range check for
		// this vertex count. Copy the live CPU projection verbatim so even
		// signed zero and the scalar operation order survive re-admission.
		std::memcpy(points, xyz, sizeof(float) * 3u * nv);
		return fresh;
	}
#endif

	ImmutableShadowGeometry(unsigned int vertexCount, unsigned int indexCount)
		: references(1), vertices(static_cast<unsigned short>(vertexCount)),
		  indices(static_cast<unsigned short>(indexCount)), identity(0) {}
	~ImmutableShadowGeometry() = default;

	static unsigned int StorageBytes(unsigned int v, unsigned int i)
	{
		return static_cast<unsigned int>(sizeof(ImmutableShadowGeometry) +
			3u * sizeof(float) * v + sizeof(unsigned short) * i);
	}
	static std::atomic<unsigned int> &LiveBytes()
	{
		static std::atomic<unsigned int> live(0);
		return live;
	}
	static bool Reserve(unsigned int bytes)
	{
		// Bound all cached and retired-but-still-queued blocks together.
		// Under pressure the producer can use the ordinary upload path.
		constexpr unsigned int budget = 64u * 1024u * 1024u;
		auto &live = LiveBytes();
		unsigned int used = live.load(std::memory_order_relaxed);
		while (used <= budget - bytes)
			if (live.compare_exchange_weak(used, used + bytes, std::memory_order_relaxed))
				return true;
		return false;
	}

	mutable std::atomic<unsigned int> references;
	// Both existing limits fit in R16. Preserve the original block charge.
	static_assert(MaxVertices <= 65535 && MaxIndices <= 65535, "16-bit shadow counts");
	const unsigned short vertices;
	const unsigned short indices;
	mutable std::atomic<unsigned int> identity;
};

static_assert(sizeof(ImmutableShadowGeometry) == 3 * sizeof(unsigned int), "Original shadow block overhead");

struct ImmutableShadowDraw
{
	const ImmutableShadowGeometry *geometry;
	float transform[12]; // Matrix3D, three rows of four floats
};

} // namespace render
} // namespace rts

#pragma pop_macro("new")
#pragma pop_macro("free")
#pragma pop_macro("malloc")
#endif
