#pragma once

enum ProjectedShadowQueueAttemptResult
{
	PROJECTED_SHADOW_QUEUE_RETRY_SERIAL = -1,
	PROJECTED_SHADOW_QUEUE_COMPLETED = 1
};

/* Only a completed parallel queue attempt owns the decal. Any failure must
 * fall through to the legacy serial path. */
inline bool ProjectedShadowQueueAttemptCompleted(int result)
{
	return result == PROJECTED_SHADOW_QUEUE_COMPLETED;
}

/* A terrain-volume attempt owns the render only for nonnegative results.
 * Zero is a valid handled no-op; negative values request the serial path. */
inline bool ProjectedShadowParallelAttemptHandled(int result)
{
	return result >= 0;
}

// Serial decals append to two independent rings. A pending run is always
// contiguous on both rings and ends before either ring discards or wraps.
struct ProjectedDecalUploadRange
{
	enum { VertexCapacity = 32768, IndexCapacity = 65535 };
	int firstVertex, vertexCount, firstIndex, indexCount;

	ProjectedDecalUploadRange() { clear(); }
	void clear() { firstVertex = vertexCount = firstIndex = indexCount = 0; }

	bool append(int vertex, int vertices, int index, int indices)
	{
		if (vertex < 0 || vertices <= 0 || vertex > VertexCapacity - vertices ||
			index < 0 || indices <= 0 || index > IndexCapacity - indices ||
			indices % 3 != 0)
			return false;
		if (vertexCount && (vertex != firstVertex + vertexCount ||
			index != firstIndex + indexCount))
			return false;
		if (!vertexCount)
		{
			firstVertex = vertex;
			firstIndex = index;
		}
		vertexCount += vertices;
		indexCount += indices;
		return true;
	}

	template <class Writer>
	bool publish(Writer &writer)
	{
		if (!vertexCount) return true;
		const ProjectedDecalUploadRange range = *this;
		clear();
		return writer.vertices(range.firstVertex, range.vertexCount) &&
			writer.indices(range.firstIndex, range.indexCount);
	}
};
