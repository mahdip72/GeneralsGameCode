/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include "Renderer/SortedTriangleOrder.h"
#include "Renderer/ThreadedRenderDevice.h"
#include <span>

class NativeW3D2;

namespace rts::render
{
struct NativeDrawPacket;

// Producer-only synchronous views. The packet copies every referenced byte
// before admission, and contains only values, offsets and logical handles.
struct DeferredSortedSprites
{
	static constexpr unsigned MaxTriangles = 16383, MaxSources = 4096;
	static constexpr unsigned MaxBindings = 256, MaxStates = 64;
	static constexpr unsigned Stride = 44;
	struct Source
	{
		unsigned short indexBase, indexCount;
		// Bias is modulo 2^16. Each selected input plus its signed bias
		// was proved to land in [0, vertexCount) before truncation.
		unsigned short bias, binding;
	};
	struct Binding
	{
		const LegacyLogicalState *state;
		const GpuHandle *textures;
		unsigned mask, group; // Same group merges, first binding wins.
	};
	const NativeDrawPacket &declaration;
	std::span<const unsigned char> vertices;
	std::span<const triangle_order::CompactTriangle> triangles;
	std::span<const Source> sources;
	std::span<const unsigned short> indices;
	std::span<const Binding> bindings;
	unsigned mxcsr;
};

// One producer transaction, accessible only inside the native facade.
// Reserve the ordinary vertex upload and the inseparable index/draw pair
// together. Nothing can split, pump callbacks or wait between these steps.
class ThreadedDeferredSprites
{
	friend class NativeW3DRenderer;
	friend class NativeW3DResources;
	friend class ::NativeW3D2;
	friend class NativeW3DRecoveryTestAccess;
	explicit ThreadedDeferredSprites(const DeferredSortedSprites &data) : sprites(data) {}
	bool Prepare(IRenderDevice *device, IRenderContext *context);
	RenderResult Submit(IRenderDevice *device, GpuHandle index, size_t bytes);
	const DeferredSortedSprites &sprites;
	ThreadedIndexedDraw input;
	const LegacyLogicalState *states[DeferredSortedSprites::MaxStates];
	unsigned stateSlots[DeferredSortedSprites::MaxBindings];
	unsigned stateCount = 0;
	size_t payloadBytes = 0;
};
}
#endif
