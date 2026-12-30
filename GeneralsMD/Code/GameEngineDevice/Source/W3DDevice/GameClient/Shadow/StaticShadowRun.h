/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

namespace rts {

// One ordered prefix of the current static vertex buffer's task list.
// The native palette assigns a single transform to each vertex in a batch.
// Slots can be sparse and visited in either direction, but cannot overlap.
template<class Draw, unsigned int Capacity>
class StaticShadowRun
{
public:
	StaticShadowRun() : count(0), indices(0), totalIndices(0) {}

	bool append(const void *indexBuffer, const Draw &draw, unsigned int vertexCapacity,
		unsigned int indexCapacity)
	{
		// Match the bounds accepted by the native shadow command. Even slots
		// larger than the normal static buffer sizes must fit those limits.
		if (count == Capacity || !indexBuffer || (count && indexBuffer != indices) ||
			!draw.transform || !draw.vertexCount || !draw.indexCount || draw.indexCount % 3 ||
			draw.vertexStart >= vertexCapacity || draw.vertexCount > vertexCapacity - draw.vertexStart ||
			draw.indexStart >= indexCapacity || draw.indexCount > indexCapacity - draw.indexStart ||
			draw.vertexStart >= 16384U || draw.vertexCount > 16384U - draw.vertexStart ||
			draw.indexStart >= 49152U || draw.indexCount > 49152U - draw.indexStart ||
			draw.indexCount > 49152U - totalIndices)
			return false;
		for (unsigned int i = 0; i < count; ++i)
			if (draw.vertexStart < draws[i].vertexStart + draws[i].vertexCount &&
				draws[i].vertexStart < draw.vertexStart + draw.vertexCount)
				return false;
		indices = indexBuffer;
		totalIndices += draw.indexCount;
		draws[count++] = draw;
		return true;
	}

	Draw draws[Capacity];
	unsigned int count;

private:
	const void *indices;
	unsigned int totalIndices;
};

} // namespace rts
