#ifndef RTS_RIGID_RANGE_PACKING_H
#define RTS_RIGID_RANGE_PACKING_H

#include "Renderer/RendererDevice.h"
#include <stdint.h>
#include <string.h>

namespace rts { namespace render {

struct RigidRangePackingSpan
{
	// Absolute half-open interval in the original VB, including any gaps
	// between the smallest and largest referenced vertices.
	size_t vertexByteBegin, vertexByteEnd;
	const unsigned char *indices;
	unsigned int vertexCount, indexCount, minimumIndex;
};

struct RigidRangePackingPlan
{
	const unsigned char *vertices;
	unsigned int rangeCount, vertexCount, indexCount;
	RigidRangePackingSpan spans[RENDER_RIGID_INSTANCE_MAX];
};

// Plan an ordered triangle list. The owner validates the source index bytes
// before planning and checks each complete VB interval for initialization
// before packing. Both source images must remain unchanged until packing ends.
// A valid draw that exceeds a stream budget can use the ordinary draw path.
// Keep validating subsequent ranges so a budget miss never hides bad input.
inline RenderResult PlanRigidRangePacking(const RenderRigidRange *ranges,
	unsigned int count, const void *vertices, size_t vertexBytes,
	unsigned int stride, unsigned int vertexOffset, const void *indices,
	size_t indexBytes, unsigned int indexOffset, unsigned int maxVertices,
	unsigned int maxIndices, RigidRangePackingPlan &plan)
{
	plan.rangeCount = plan.vertexCount = plan.indexCount = 0;
	plan.vertices = 0;
	if (!ranges || count < 2 || count > RENDER_RIGID_INSTANCE_MAX ||
		!vertices || !indices || !stride || vertexOffset >= vertexBytes ||
		indexOffset >= indexBytes || indexOffset % sizeof(uint16_t) ||
		vertexBytes > UINT_MAX || indexBytes > UINT_MAX)
		return RENDER_RESULT_INVALID_ARGUMENT;

	const size_t availableVertices = (vertexBytes - vertexOffset) / stride;
	const size_t availableIndices = (indexBytes - indexOffset) / sizeof(uint16_t);
	const unsigned char *source = static_cast<const unsigned char *>(indices) + indexOffset;
	bool fits = stride == 32 || stride == 36;
	// R16 can address 65536 vertices. The combined IB byte count must
	// also fit the native buffer descriptor, even with an unlimited budget.
	if (maxVertices > 65536U) maxVertices = 65536U;
	if (maxIndices > UINT_MAX / sizeof(uint16_t)) maxIndices = UINT_MAX / sizeof(uint16_t);
	unsigned int totalVertices = 0, totalIndices = 0;
	for (unsigned int i = 0; i < count; ++i)
	{
		const RenderRigidRange &range = ranges[i];
		// As in ComputeDeclaredVertexStart, startVertex applies only to
		// non-indexed draws. Neither hint constrains the actual R16 values.
		const int64_t base = range.baseVertex;
		const int64_t declared = base + range.minimumVertexIndex;
		if (!range.vertexCount || declared < 0 ||
			declared + range.vertexCount > static_cast<int64_t>(availableVertices) ||
			!range.indexCount || range.indexCount % 3 ||
			range.startIndex > availableIndices ||
			range.indexCount > availableIndices - range.startIndex)
			return RENDER_RESULT_INVALID_ARGUMENT;

		RigidRangePackingSpan &span = plan.spans[i];
		span.indices = source + static_cast<size_t>(range.startIndex) * sizeof(uint16_t);
		span.indexCount = range.indexCount;
		uint16_t low = UINT16_MAX, high = 0;
		for (unsigned int j = 0; j < range.indexCount; ++j)
		{
			uint16_t raw;
			memcpy(&raw, span.indices + j * sizeof(raw), sizeof(raw));
			if (raw < low) low = raw;
			if (raw > high) high = raw;
		}
		const int64_t first = base + low;
		const int64_t end = base + high + 1;
		if (first < 0 || end > static_cast<int64_t>(availableVertices))
			return RENDER_RESULT_INVALID_ARGUMENT;

		span.vertexByteBegin = vertexOffset + static_cast<size_t>(first) * stride;
		span.vertexByteEnd = vertexOffset + static_cast<size_t>(end) * stride;
		span.vertexCount = high - low + 1U;
		span.minimumIndex = low;
		if (span.vertexCount > maxVertices - totalVertices ||
			span.indexCount > maxIndices - totalIndices)
			fits = false;
		if (fits)
		{
			totalVertices += span.vertexCount;
			totalIndices += span.indexCount;
		}
	}
	if (!fits)
		return RENDER_RESULT_UNSUPPORTED;

	plan.vertices = static_cast<const unsigned char *>(vertices);
	plan.rangeCount = count;
	plan.vertexCount = totalVertices;
	plan.indexCount = totalIndices;
	return RENDER_RESULT_OK;
}

// Supply three disjoint writable streams sized for the successful plan:
// vertexCount * stride bytes, vertexCount bytes, indexCount R16 elements.
// Never read a destination (it may be write-combined mapped GPU memory).
inline void PackRigidRanges(const RigidRangePackingPlan &plan,
	void *verticesOut, void *paletteIdsOut, void *indicesOut)
{
	unsigned char *vertices = static_cast<unsigned char *>(verticesOut);
	unsigned char *ids = static_cast<unsigned char *>(paletteIdsOut);
	unsigned char *indices = static_cast<unsigned char *>(indicesOut);
	unsigned int firstVertex = 0;
	for (unsigned int i = 0; i < plan.rangeCount; ++i)
	{
		const RigidRangePackingSpan &span = plan.spans[i];
		const size_t bytes = span.vertexByteEnd - span.vertexByteBegin;
		// Overlapping source spans need distinct copies for distinct worlds.
		memcpy(vertices, plan.vertices + span.vertexByteBegin, bytes);
		memset(ids, static_cast<int>(i), span.vertexCount);
		const int bias = static_cast<int>(firstVertex) - static_cast<int>(span.minimumIndex);
		if (bias == 0)
			memcpy(indices, span.indices, span.indexCount * sizeof(uint16_t));
		else
		{
			for (unsigned int j = 0; j < span.indexCount; ++j)
			{
				uint16_t raw;
				memcpy(&raw, span.indices + j * sizeof(raw), sizeof(raw));
				const uint16_t rebased = static_cast<uint16_t>(raw + bias);
				memcpy(indices + j * sizeof(rebased), &rebased, sizeof(rebased));
			}
		}
		vertices += bytes;
		ids += span.vertexCount;
		indices += span.indexCount * sizeof(uint16_t);
		firstVertex += span.vertexCount;
	}
}

} }
#endif
