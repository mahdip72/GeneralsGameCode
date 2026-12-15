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
