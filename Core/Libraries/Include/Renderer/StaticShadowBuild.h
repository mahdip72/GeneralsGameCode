/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Renderer/ShadowSecondPassUploadReusePolicy.h"
#include <algorithm>

namespace rts {

class ShadowBuildEpoch
{
public:
	explicit ShadowBuildEpoch(const unsigned int &epoch) : live(epoch), started(epoch) {}
	bool IsCurrent() const { return live == started; }
private:
	const unsigned int &live;
	const unsigned int started;
};

template<class Volume>
bool NeedsShadowBuild(bool lightMoved, bool rotated, const Volume *volume)
{
	return lightMoved || rotated || (volume && volume->staticUploadPending);
}

// Device release destroys the native bytes, not the pool slot headers. Never
// infer validity from a zero light position (collinear directions compare equal).
// Private in-flight reservations and CPU-backed meshes have no attached slots.
template<class Manager, class VertexSlot, class IndexSlot, class Volume>
void RetireStaticShadow(Manager &manager, VertexSlot *&vertex, IndexSlot *&index, Volume *volume)
{
	if (!vertex && !index) return;
	VertexSlot *oldVertex = vertex;
	IndexSlot *oldIndex = index;
	vertex = 0;
	index = 0;
	if (volume)
	{
		volume->staticUploadPending = true;
		volume->setVisibleState(Volume::STATE_INVISIBLE);
		volume->SetNumActivePolygon(0);
		volume->SetNumActiveVertex(0);
	}
	if (oldIndex) manager.releaseSlot(oldIndex);
	if (oldVertex) manager.releaseSlot(oldVertex);
}

// The stream fallback owns space for one shape only. Release it before a
// changed silhouette can enter either the animated strip cache or its writer.
template<class Volume>
void ResetStaticSpill(Volume *volume, int dynamicFlag)
{
	if (volume && volume->streamedStatic)
	{
		volume->Release();
		volume->SetFlags(volume->GetFlags() & ~dynamicFlag);
		volume->streamedStatic = false;
	}
}

// The pool's CPU slots survive device release/reacquisition, but their
// buffers can change during either lock, unlock, or final Release_Ref.
// Reserve privately and return both slots only after all locks unwind.
template<class Manager, class VertexSlot, class IndexSlot>
struct StaticShadowReservation
{
	explicit StaticShadowReservation(Manager &owner) : manager(owner), vertex(0), index(0) {}
	~StaticShadowReservation()
	{
		if (index) manager.releaseSlot(index);
		if (vertex) manager.releaseSlot(vertex);
	}
	Manager &manager;
	VertexSlot *vertex;
	IndexSlot *index;
private:
	StaticShadowReservation(const StaticShadowReservation &);
	StaticShadowReservation &operator=(const StaticShadowReservation &);
};

template<class VertexLock, class IndexLock, class Manager, class VertexSlot,
	class IndexSlot, class Volume, class Writer>
bool BuildStaticShadow(const ShadowBuildEpoch &walk, Manager &manager,
	VertexSlot *&vertex, IndexSlot *&index, Volume &volume,
	int vertices, int polygons, Writer &writer)
{
	if (!walk.IsCurrent() || vertex || index || vertices <= 0 || polygons <= 0)
		return false;
	StaticShadowReservation<Manager, VertexSlot, IndexSlot> slots(manager);
	slots.vertex = manager.getSlot(Manager::VBM_FVF_XYZ, vertices);
	if (!walk.IsCurrent() || !slots.vertex || slots.vertex->m_size < vertices ||
		!slots.vertex->m_VB || !slots.vertex->m_VB->m_DX8VertexBuffer)
		return false;
	slots.index = manager.getSlot(3 * polygons);
	if (!walk.IsCurrent() || !slots.index || slots.index->m_size < 3 * polygons ||
		!slots.index->m_IB || !slots.index->m_IB->m_DX8IndexBuffer)
		return false;

	{
		VertexLock vb(slots.vertex->m_VB->m_DX8VertexBuffer, slots.vertex->m_start, vertices);
		if (!walk.IsCurrent() || !vb.Get_Vertex_Array()) return false;
		IndexLock ib(slots.index->m_IB->m_DX8IndexBuffer, slots.index->m_start, 3 * polygons);
		if (!walk.IsCurrent() || !ib.Get_Index_Array()) return false;
		if (!writer.Write(vb.Get_Vertex_Array(), ib.Get_Index_Array(), vertices, polygons))
			return false;
		// Preserve reverse unlock order. Both locks pin their original buffer
		// and must be consumed even if the first unlock fails or retires it.
		const bool indicesCommitted = ib.Commit();
		const bool verticesCommitted = vb.Commit();
		if (!indicesCommitted || !verticesCommitted) return false;
	}
	if (!walk.IsCurrent() || vertex || index) return false;
	vertex = slots.vertex;
	index = slots.index;
	slots.vertex = 0;
	slots.index = 0;
	volume.SetNumActivePolygon(polygons);
	volume.SetNumActiveVertex(vertices);
	return true;
}

// Preserve the native greedy edge order (including tie breaks), closed
// strips and winding. Both storage paths use this same ordered strip.
template<class Source>
struct StaticShadowStrip
{
	Source &source;
	short *edges;
	int entries;

	int OrderAndCountVertices()
	{
		int vertices = 2;
		short start = edges[0];
		for (int i = 0; i < entries; i += 2)
		{
			const short end = edges[i+1];
			int k = i + 2;
			for (; k < entries; k += 2)
			{
				if (edges[k] != end) continue;
				std::swap(edges[i+2], edges[k]);
				std::swap(edges[i+3], edges[k+1]);
				break;
			}
			if (k < entries || end != start) vertices += 2;
			if (k == entries && i + 2 < entries)
			{
				start = edges[i+2];
				vertices += 2;
			}
		}
		return vertices;
	}

	bool Write(void *vertices, unsigned short *indices, int nv, int np)
	{
		return Emit(static_cast<typename Source::Vertex *>(vertices), indices, nv, np);
	}

	template<class Vertex>
	bool Emit(Vertex *vertices, unsigned short *indices, int nv, int np)
	{
		if (np != entries || nv < 2) return false;
		int count = 0, first = 0, previous = 0;
		bool newStrip = true;
		short start = 0;
		for (int i = 0; i < entries; i += 2)
		{
			if (newStrip)
			{
				if (count > nv - 2) return false;
				first = previous = count;
				start = edges[i];
				source.WritePair(vertices + count, start);
				count += 2;
			}
			const short end = edges[i+1];
			newStrip = i + 2 == entries || edges[i+2] != end;
			int next = first;
			if (!newStrip || end != start)
			{
				if (count > nv - 2) return false;
				next = count;
				source.WritePair(vertices + count, end);
				count += 2;
			}
			indices[0] = static_cast<unsigned short>(previous);
			indices[1] = indices[4] = static_cast<unsigned short>(previous + 1);
			indices[2] = indices[3] = static_cast<unsigned short>(next);
			indices[5] = static_cast<unsigned short>(next + 1);
			indices += 6;
			previous = next;
		}
		return count == nv;
	}
};

struct StaticShadowLimits
{
	int slotVertices, slotIndices, streamVertices, streamIndices;
};

template<class VertexLock, class IndexLock, class Manager, class VertexSlot,
	class IndexSlot, class Volume, class Strip>
bool BuildShadowStrip(const ShadowBuildEpoch &walk, Manager &manager,
	VertexSlot *&vertex, IndexSlot *&index, Volume &volume, int dynamicFlag,
	const StaticShadowLimits &limits, Strip &strip)
{
	if (!walk.IsCurrent() || vertex || index || strip.entries < 0 || (strip.entries & 1))
		return false;
	// Each edge contributes two triangles. Shapes larger than both paths
	// retain the original empty result until the next projection change.
	const int polygons = strip.entries;
	if (!render::BeginShadowVolumeRebuild(volume, polygons)) return true;
	if (polygons > limits.slotIndices / 3 && polygons > limits.streamIndices / 3)
		return true;

	const int vertices = strip.OrderAndCountVertices();
	if (vertices <= limits.slotVertices && polygons <= limits.slotIndices / 3)
		return BuildStaticShadow<VertexLock, IndexLock>(walk, manager, vertex, index,
			volume, vertices, polygons, strip);
	if (vertices > limits.streamVertices || polygons > limits.streamIndices / 3)
		return true;

	// Only known oversized shapes use the stream. Lock, allocation and retirement
	// failures must remain pending, never publishing a partial shape.
	if (!volume.Create(vertices, polygons) || !walk.IsCurrent() ||
		!strip.Emit(volume.GetVertex(0), volume.GetMutableIndexData(), vertices, polygons) ||
		!walk.IsCurrent())
	{
		volume.Release();
		volume.staticUploadPending = true;
		return false;
	}
	volume.SetNumActivePolygon(polygons);
	volume.SetNumActiveVertex(vertices);
	volume.streamedStatic = true;
	volume.SetFlags(volume.GetFlags() | dynamicFlag);
	return true;
}

} // namespace rts
