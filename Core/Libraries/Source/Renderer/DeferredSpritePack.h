/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

namespace rts { namespace render { namespace detail { struct DeferredSpritePack; } } }

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && \
	(defined(_CPPRTTI) || defined(__cpp_rtti))
#define RTS_HAS_DEFERRED_SPRITE_PACK 1
#include "Renderer/DeferredSortedSprites.h"
#include <cstddef>
#include <cstring>

namespace rts { namespace render { namespace detail {

// The packet's source and index slices need not be aligned. Read only
// the selected records, never constructing typed views into byte storage.
// The caller owns one output slot and three R16 indices per triangle.
inline bool DecodeSpriteIndices(std::span<const triangle_order::CompactTriangle> triangles,
	std::span<const unsigned char> sources, std::span<const unsigned char> original,
	size_t vertices, unsigned short *order, unsigned short *indices)
{
	using Batch = DeferredSortedSprites;
	using Source = Batch::Source;
	const size_t count = sources.size() / sizeof(Source);
	if (!count || count > Batch::MaxSources || sources.size() != count * sizeof(Source) ||
		triangles.empty() || triangles.size() > Batch::MaxTriangles || !vertices || vertices > 65536U ||
		original.size() != triangles.size() * 3 * sizeof(unsigned short)) return false;
	for (const auto &triangle : triangles)
	{
		if (triangle.submissionIndex >= count) return false;
		Source source;
		std::memcpy(&source, sources.data() + triangle.submissionIndex * sizeof(source), sizeof(source));
		if (triangle.firstIndex + 3U > source.indexCount ||
			static_cast<unsigned>(source.indexBase) + source.indexCount > triangles.size() * 3) return false;
		const unsigned first = source.indexBase + triangle.firstIndex;
		unsigned short corners[3];
		std::memcpy(corners, original.data() + first * sizeof(unsigned short), sizeof(corners));
		*order++ = source.binding;
		indices[0] = static_cast<unsigned short>(source.bias + corners[0]);
		indices[1] = static_cast<unsigned short>(source.bias + corners[1]);
		indices[2] = static_cast<unsigned short>(source.bias + corners[2]);
		if (indices[0] >= vertices || indices[1] >= vertices || indices[2] >= vertices) return false;
		indices += 3;
	}
	return true;
}

// A matching tag certifies every handle after stage zero, including
// generation and disabled stages. A collision only loses a fast comparison.
struct SpriteTextureTails
{
	static_assert(DeferredSortedSprites::MaxBindings <= 256 && LEGACY_TEXTURE_STAGE_COUNT > 1);
	unsigned char tags[DeferredSortedSprites::MaxBindings];

	template<class Binding>
	void Prepare(const Binding *bindings, unsigned count)
	{
		unsigned short representatives[16] = {};
		for (unsigned i = 0; i < count; ++i)
		{
			const auto *handles = bindings[i].handles;
			auto &saved = representatives[handles[1].index() % 16];
			if (saved && !std::memcmp(handles + 1, bindings[saved - 1].handles + 1,
				(LEGACY_TEXTURE_STAGE_COUNT - 1) * sizeof(GpuHandle)))
				tags[i] = static_cast<unsigned char>(saved - 1);
			else
			{
				tags[i] = static_cast<unsigned char>(i);
				saved = static_cast<unsigned short>(i + 1);
			}
		}
	}

	template<class Binding>
	unsigned Changes(const Binding *bindings, unsigned previous, unsigned next) const
	{
		const auto *before = bindings[previous].handles;
		const auto *after = bindings[next].handles;
		unsigned changes = before[0] != after[0];
		if (tags[previous] != tags[next])
			for (unsigned i = 1; i < LEGACY_TEXTURE_STAGE_COUNT; ++i)
				if (before[i] != after[i]) changes |= 1U << i;
		return changes;
	}
};

// A packet contains immutable logical states and one shared vertex declaration.
// A binding's texture handles and presence mask are separate and remain live.
// These relations authorize no binding by themselves.
struct SpriteStateRelations
{
	static constexpr unsigned Capacity = DeferredSortedSprites::MaxStates;
	enum Change : unsigned char { Unknown, Full, Identical, Blend };
	Change pairs[Capacity][Capacity] = {};

	static Change Compare(const LegacyLogicalState &a, const LegacyLogicalState &b)
	{
		if (!std::memcmp(&a, &b, sizeof(a))) return Identical;
		const auto &before = a.pipeline;
		const auto &after = b.pipeline;
		const unsigned delta = before.shaderBits ^ after.shaderBits;
		// Same exclusions as canReuseOrdinaryBlendInputs. Retain even
		// padding, disabled constants and the logical texture mask.
		if (!delta || (delta & ~0xc0e0U) || !before.blend.blendEnable || !after.blend.blendEnable ||
			before.blend.colorWriteMask != after.blend.colorWriteMask ||
			after.vertexProgram != RENDER_LEGACY_VERTEX_FIXED_FUNCTION ||
			after.pixelProgram != RENDER_LEGACY_PIXEL_FIXED_FUNCTION)
			return Full;
		static_assert(offsetof(LegacyLogicalState, pipeline) == 0 &&
			offsetof(LegacyPipelineState, shaderBits) == 0);
		constexpr size_t header = sizeof(before.shaderBits);
		constexpr size_t blend = offsetof(LegacyPipelineState, blend);
		constexpr size_t tail = blend + sizeof(before.blend);
		const auto *left = reinterpret_cast<const unsigned char *>(&a);
		const auto *right = reinterpret_cast<const unsigned char *>(&b);
		return !std::memcmp(left + header, right + header, blend - header) &&
			!std::memcmp(left + tail, right + tail, sizeof(a) - tail) ? Blend : Full;
	}

	Change Lookup(unsigned from, unsigned to, const LegacyLogicalState &a, const LegacyLogicalState &b)
	{
		if (from == to) return Identical;
		auto &change = pairs[from][to];
		if (change == Unknown) change = pairs[to][from] = Compare(a, b);
		return change;
	}
};

struct SpritePackCounters
{
	unsigned long long ordinary = 0, identical = 0, blend = 0;
};

// Owner stack only, from one deferred command's decode to its last draw.
// No retained COM object, packet address, or cross-command state identity.
struct DeferredSpritePack
{
	static constexpr unsigned None = SpriteStateRelations::Capacity;
	SpriteStateRelations relations;
	unsigned previous = None;
	unsigned blendSlots[None] = {}; // 1-based indices into the live D3D cache
	IRenderContext *context = nullptr;
	SpritePackCounters *counters = nullptr;

	static bool MatchControls(unsigned published, unsigned current)
	{
		return (published & 0x1f80U) == 0x1f80U && (current & ~0x3fU) == published;
	}
	void BeginOrdinary(bool mayEvict)
	{
		previous = None;
		if (mayEvict) std::memset(blendSlots, 0, sizeof(blendSlots));
	}

	bool Attach(IRenderDevice *device, IRenderContext *immediate);
	RenderResult Publish(const ThreadedIndexedDraw &draw, unsigned slot);
};

} } }
#endif
