/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#ifndef RTS_RENDERER_SHADOW_VOLUME_UPLOAD_BATCH_H
#define RTS_RENDERER_SHADOW_VOLUME_UPLOAD_BATCH_H

#include "Renderer/ShadowSecondPassUploadReusePolicy.h"

namespace rts
{
namespace render
{

// Entries are captured in mesh update order. The old task list prepends
// each mesh. Visit only the new suffix in reverse for the first pass, then
// the entire list in reverse for the second. Overflow rejects a whole walk
// before emission, so the caller can still traverse the original task list.
template<class Entry, unsigned int Capacity>
class ShadowVolumePassPlan
{
public:
	ShadowVolumePassPlan() : count(0), complete(false) {}

	void Begin(bool enabled)
	{
		count = 0;
		complete = enabled;
	}

	unsigned int Size() const { return count; }

	void Append(const Entry &entry)
	{
		if (complete && count < Capacity)
			entries[count++] = entry;
		else
			complete = false;
	}

	template<class Visitor>
	bool VisitReverse(unsigned int first, Visitor &visit) const
	{
		if (!complete || first > count)
			return false;
		for (unsigned int i = count; i > first; --i)
			if (!visit(entries[i - 1]))
				break; // Epoch retired. Never retry an already admitted prefix.
		return true;
	}

private:
	Entry entries[Capacity];
	unsigned int count;
	bool complete;
};

// Share uploads without changing stencil draw order. Each group must fit in
// both page tails selected for its first volume, even when VB and IB differ.
template <class Volume, class Submitter>
void SubmitShadowVolumeUploadBatch(const Volume *volumes, unsigned int count,
	unsigned int vertexCapacity, unsigned int indexCapacity, Submitter &submitter)
{
	// A draw can synchronously service device loss and release the stream
	// pages. Never retry or publish offsets from a retired render epoch.
	if (!submitter.IsCurrent())
		return;
	unsigned int first = 0;
	while (first < count)
	{
		ShadowStreamPageReservation vertices;
		ShadowStreamPageReservation indices;
		unsigned int end = first + 1;
		bool uploaded = false;

		if (end < count && submitter.Reserve(volumes[first], vertices, indices))
		{
			const unsigned int vertexSpace = vertexCapacity - vertices.start;
			const unsigned int indexSpace = indexCapacity - indices.start;
			while (end < count && volumes[end].vertexCount <= vertexSpace - vertices.appendCount &&
				volumes[end].indexCount <= indexSpace - indices.appendCount)
			{
				vertices.appendCount += volumes[end].vertexCount;
				indices.appendCount += volumes[end].indexCount;
				++end;
			}

			if (end > first + 1)
			{
				uploaded = submitter.Upload(volumes + first, end - first, vertices, indices);
				if (!submitter.IsCurrent())
					return;
				if (!uploaded)
					submitter.Invalidate();
			}
		}

		// Publish and draw ranges only after both buffer commits succeed.
		// On failure retry the same volumes through the ordinary path in order.
		unsigned int vertexStart = vertices.start;
		unsigned int indexStart = indices.start;
		for (; first < end; ++first)
		{
			if (uploaded)
			{
				submitter.DrawUploaded(first, vertexStart, indexStart);
				vertexStart += volumes[first].vertexCount;
				indexStart += volumes[first].indexCount;
			}
			else
			{
				submitter.DrawSingleton(first);
			}
			if (!submitter.IsCurrent())
				return;
		}
	}
}

} // namespace render
} // namespace rts

#endif // RTS_RENDERER_SHADOW_VOLUME_UPLOAD_BATCH_H
