/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
**
** Deferred triangle sorting for the native render-owner seam.  The queue
** retains copied source bytes until every accepted draw group is acknowledged
** by the owner, so an owner failure can be retried without duplicating work.
*/

#include "Utility/CppMacros.h"
#include "nativew3dsorting.h"

#include "Lib/SortingTriangleKernel.h"
#if defined(_WIN64) && !defined(NOMINMAX)
#define NOMINMAX
#endif
#include "Lib/FrameTimingDiagnostics.h"
#include "Lib/ProducerCpuPhaseDiagnostics.h"
#include "nativesorteddiagnostics.h"

namespace sorted_diag = rts::render::sorted_diagnostics;

#include <algorithm>
#include <limits>
#include <math.h>
#include <new>
#include <string.h>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{

using namespace rts::render;

const unsigned int MAX_SORTING_INDEX_COUNT = 65535U;
const unsigned int MAX_SORTING_VERTEX_COUNT = 65535U;
const unsigned int MAX_SORTING_VERTEX_CAPACITY = 65536U;
const unsigned int MAX_SORTING_TRIANGLES_PER_CHUNK =
	MAX_SORTING_INDEX_COUNT / 3U;
const unsigned int MAX_SORTING_TRIANGLES_PER_KERNEL_CALL = 65535U;
const unsigned long long MAX_RETAINED_FLUSH_WORKSPACE_BYTES =
	24ULL * 1024ULL * 1024ULL;

struct SortedGeometry
{
	std::vector<unsigned char> vertices;
	std::vector<unsigned short> indices;
};

struct SortedSubmission : SortedGeometry
{
#if defined(RTS_NATIVE_SORTING_TESTS)
	SortedSubmission() : state(), packet(), sphere(), hasSphere(false),
		awaitingBegin(false), insertionOrder(0) {}
#endif
	SortedSubmission(const LegacyLogicalState &sourceState,
		const NativeDrawPacket &sourcePacket, SortedGeometry &&geometry,
		const NativeSortedPass *borrowedPass) :
		SortedGeometry(std::move(geometry)), state(sourceState), packet(sourcePacket),
		sphere(), hasSphere(false), awaitingBegin(false), insertionOrder(0)
	{
		// A ticket copy can throw. Finish it inside vector emplacement so
		// failed admission never leaves a partially captured submission.
		if (borrowedPass != 0)
			pass = *borrowedPass;
	}

	LegacyLogicalState state;
	NativeDrawPacket packet;
	NativeSortedPass pass;
	GameBoundingSphere sphere;
	bool hasSphere;
	bool awaitingBegin;
	size_t insertionOrder;
};

static_assert(std::is_nothrow_move_constructible<SortedSubmission>::value &&
	std::is_nothrow_move_assignable<SortedSubmission>::value,
	"Acknowledged interval erasure must not allocate or add resource references");

#if defined(RTS_NATIVE_SORTING_TESTS)
unsigned int g_nativeSortingGeometryHits = 0;
size_t g_nativeSortingGeometryBytes = 0;
#endif

// Only empty geometry vectors survive retirement. Slots are indexed by
// queue position, never by a pointer into the movable submission vector.
class GeometryCache
{
	static constexpr size_t MaxSlots = 4096;
	// A full sorted particle batch contains 512 quads of 44-byte vertices.
	static constexpr size_t MaxVertexBytes = 512U * 4U * 44U;
	static constexpr size_t MaxIndexBytes = 64U * 1024U;
	static constexpr size_t MaxBytes = 4U * 1024U * 1024U;
	std::vector<SortedGeometry> slots;
	size_t bytes = 0;

	template <typename T>
	void Take(std::vector<T> &slot, std::vector<T> &out, size_t needed)
	{
		if (needed > slot.capacity() * sizeof(T))
			return;
		bytes -= slot.capacity() * sizeof(T);
		out.swap(slot);
#if defined(RTS_NATIVE_SORTING_TESTS)
		++g_nativeSortingGeometryHits;
#endif
	}

	template <typename T>
	void Return(std::vector<T> &slot, std::vector<T> &in, size_t limit) noexcept
	{
		// A shifted retry tail may now occupy an already cached position.
		if (in.capacity() > limit / sizeof(T) ||
			in.capacity() <= slot.capacity())
			return;
		const size_t growth = (in.capacity() - slot.capacity()) * sizeof(T);
		if (growth > MaxBytes - bytes)
			return;
		in.clear();
		in.swap(slot);
		bytes += growth;
	}

public:
	void Acquire(size_t index, size_t vertexBytes, size_t indexBytes,
		SortedGeometry &out)
	{
		if (index < MaxSlots && (vertexBytes <= MaxVertexBytes || indexBytes <= MaxIndexBytes))
		{
			if (index >= slots.size())
			{
				// Optional metadata grows only at admission. Allocation failure
				// simply leaves this capture on the uncached path.
				try { slots.resize(index + 1); }
				catch (const std::bad_alloc &) { return; }
			}
			Take(slots[index].vertices, out.vertices, vertexBytes);
			Take(slots[index].indices, out.indices, indexBytes);
		}
#if defined(RTS_NATIVE_SORTING_TESTS)
		g_nativeSortingGeometryBytes = bytes;
#endif
	}

	void Retire(std::vector<SortedSubmission> &submissions, size_t start,
		size_t count) noexcept
	{
		const size_t end = std::min(slots.size(), start + count);
		for (size_t i = start; i < end; ++i)
		{
			Return(slots[i].vertices, submissions[i].vertices, MaxVertexBytes);
			Return(slots[i].indices, submissions[i].indices, MaxIndexBytes);
		}
#if defined(RTS_NATIVE_SORTING_TESTS)
		g_nativeSortingGeometryBytes = bytes;
#endif
	}
};

// Queue may grow submissions while the sink is reading this pass. Move
// the pins onto the stack for the call and reacquire the slot by index on
// all exits, including exceptions. A reentrant Clear discards the cohort.
struct ActiveSortedPass
{
	ActiveSortedPass(std::vector<SortedSubmission> &queue, size_t first,
		ActiveSortedPass *&current) : submissions(queue), index(first),
		active(current), pass(std::move(queue[first].pass))
	{
		active = this;
	}
	~ActiveSortedPass()
	{
		active = nullptr;
		if (discarded.empty())
			submissions[index].pass = std::move(pass);
	}
	std::vector<SortedSubmission> &submissions;
	size_t index;
	ActiveSortedPass *&active;
	// A cleared batch still needs every source's texture pins until the
	// sink returns. Construct this vector before moving the first pass.
	std::vector<SortedSubmission> discarded;
	NativeSortedPass pass;
};

struct SortedNode
{
	SortedNode() : submissionIndex(0), centerDepth(0.0f), hasSphere(false),
		insertionOrder(0) {}

	size_t submissionIndex;
	float centerDepth;
	bool hasSphere;
	size_t insertionOrder;
	float worldView[16];
};

struct SortedTriangle
{
	SortedTriangle() : submissionIndex(0), i(0), j(0),
		k(0), depth(0.0f) {}

	size_t submissionIndex;
	unsigned short i;
	unsigned short j;
	unsigned short k;
	float depth;
};

struct DrawRun
{
	DrawRun() : firstSubmissionIndex(0), lastSubmissionIndex(0), firstTriangle(0),
		triangleCount(0), vertexOffset(0), vertexCount(0), chunkIndexed(false) {}

	size_t firstSubmissionIndex;
	size_t lastSubmissionIndex;
	size_t firstTriangle;
	size_t triangleCount;
	unsigned int vertexOffset;
	unsigned int vertexCount;
	bool chunkIndexed; // This run's indices address the complete packed chunk.
};

struct PackedSource
{
	PackedSource() : vertexOffset(std::numeric_limits<size_t>::max()), vertexBase(0),
		comparedSubmission(std::numeric_limits<size_t>::max()), sameBindings(false) {}

	size_t vertexOffset;
	unsigned int vertexBase;
	size_t comparedSubmission;
	size_t stateIndex = std::numeric_limits<size_t>::max();
	bool sameBindings;
};

struct FlushWorkspace
{
	std::vector<rts::SortingTriangleDescriptor> preparationDescriptors;
	std::vector<size_t> preparationNodes;
	std::vector<rts::SortingTriangleOutput> prepared;
	std::vector<SortedNode> nodes;
	std::vector<size_t> positiveNodes;
	std::vector<size_t> unsortedNodes;
	std::vector<size_t> nodeOrder;
	std::vector<SortedTriangle> triangles;
	std::vector<unsigned char> chunkVertices;
	std::vector<unsigned short> chunkIndices;
	std::vector<LegacyLogicalState> drawStates;
	std::vector<NativeSortedDraw> draws;
	std::vector<DrawRun> runs;
	std::vector<PackedSource> packedSources;
	std::vector<size_t> touchedSubmissionIndexes;

	void Clear()
	{
		preparationDescriptors.clear();
		preparationNodes.clear();
		prepared.clear();
		nodes.clear();
		positiveNodes.clear();
		unsortedNodes.clear();
		nodeOrder.clear();
		triangles.clear();
		chunkVertices.clear();
		chunkIndices.clear();
		draws.clear();
		drawStates.clear();
		runs.clear();
		packedSources.clear();
		touchedSubmissionIndexes.clear();
	}

	unsigned long long RetainedCapacityBytes() const
	{
		return VectorCapacityBytes(preparationDescriptors) +
			VectorCapacityBytes(preparationNodes) +
			VectorCapacityBytes(prepared) + VectorCapacityBytes(nodes) +
			VectorCapacityBytes(positiveNodes) +
			VectorCapacityBytes(unsortedNodes) +
			VectorCapacityBytes(nodeOrder) + VectorCapacityBytes(triangles) +
			VectorCapacityBytes(chunkVertices) +
			VectorCapacityBytes(chunkIndices) + VectorCapacityBytes(draws) +
			VectorCapacityBytes(drawStates) +
			VectorCapacityBytes(runs) + VectorCapacityBytes(packedSources) +
			VectorCapacityBytes(touchedSubmissionIndexes);
	}

	void TrimToRetainedCapacityBudget()
	{
		unsigned long long retainedBytes = RetainedCapacityBytes();
		if (retainedBytes <= MAX_RETAINED_FLUSH_WORKSPACE_BYTES)
			return;
		// Draw records and their immutable snapshots used to be one array.
		// Retire both halves together when a transient batch exceeds budget.
		retainedBytes -= VectorCapacityBytes(draws) + VectorCapacityBytes(drawStates);
		std::vector<NativeSortedDraw>().swap(draws);
		std::vector<LegacyLogicalState>().swap(drawStates);
		ReleaseCapacity(triangles, retainedBytes);
		ReleaseCapacity(prepared, retainedBytes);
		ReleaseCapacity(preparationDescriptors, retainedBytes);
		ReleaseCapacity(preparationNodes, retainedBytes);
		ReleaseCapacity(chunkVertices, retainedBytes);
		ReleaseCapacity(chunkIndices, retainedBytes);
		ReleaseCapacity(runs, retainedBytes);
		ReleaseCapacity(packedSources, retainedBytes);
		ReleaseCapacity(touchedSubmissionIndexes, retainedBytes);
		ReleaseCapacity(nodes, retainedBytes);
		ReleaseCapacity(positiveNodes, retainedBytes);
		ReleaseCapacity(unsortedNodes, retainedBytes);
		ReleaseCapacity(nodeOrder, retainedBytes);
	}

private:
	template <typename T>
	static unsigned long long VectorCapacityBytes(const std::vector<T> &value)
	{
		return static_cast<unsigned long long>(value.capacity()) * sizeof(T);
	}

	template <typename T>
	static void ReleaseCapacity(std::vector<T> &value,
		unsigned long long &retainedBytes)
	{
		if (retainedBytes <= MAX_RETAINED_FLUSH_WORKSPACE_BYTES)
			return;
		const unsigned long long capacityBytes = VectorCapacityBytes(value);
		if (capacityBytes == 0)
			return;
		std::vector<T> empty;
		value.swap(empty);
		retainedBytes -= capacityBytes;
	}
};

struct FlushScope
{
	explicit FlushScope(bool &activeFlag) : active(activeFlag)
	{
		active = true;
	}
	~FlushScope()
	{
		active = false;
	}
	bool &active;
};

#if defined(RTS_NATIVE_SORTING_TESTS)
unsigned int g_nativeSortingLastFlushScratchAllocationCount = 0;
unsigned int g_nativeSortingLastFlushPreparedGrowthCount = 0;
unsigned long long g_nativeSortingLastFlushWorkspaceCapacityBytes = 0;
unsigned long long g_nativeSortingLastRetryOrderBytes = 0;
unsigned long long g_nativeSortingLastOffsetInitializations = 0;
unsigned long long g_nativeSortingLastOffsetResets = 0;
bool g_nativeSortingFormerPreparationReference = false;
unsigned int g_nativeSortingLastParallelBatches = 0;
bool g_nativeSortingPrimeWorkspaceTrim = false;
unsigned long long g_nativeSortingPreTrimCapacityBytes = 0;
unsigned long long g_nativeSortingIndependentPreTrimCapacityBytes = 0;
unsigned long long g_nativeSortingPreTrimDescriptorBytes = 0;
unsigned long long g_nativeSortingPreTrimNodeMapBytes = 0;
unsigned long long g_nativeSortingPostTrimDescriptorBytes = 0;
unsigned long long g_nativeSortingPostTrimNodeMapBytes = 0;
bool g_nativeSortingFormerDrawReserveReference = false;
unsigned long long g_nativeSortingPreTrimDrawBytes = 0;
unsigned long long g_nativeSortingPostTrimDrawBytes = 0;

// An independent inventory makes omission of either new vector from product
// RetainedCapacityBytes observable, rather than trusting that same helper twice.
unsigned long long TestWorkspaceCapacityInventory(const FlushWorkspace &workspace)
{
	return static_cast<unsigned long long>(workspace.preparationDescriptors.capacity()) * sizeof(rts::SortingTriangleDescriptor) +
		static_cast<unsigned long long>(workspace.preparationNodes.capacity()) * sizeof(size_t) +
		static_cast<unsigned long long>(workspace.prepared.capacity()) * sizeof(rts::SortingTriangleOutput) +
		static_cast<unsigned long long>(workspace.nodes.capacity()) * sizeof(SortedNode) +
		static_cast<unsigned long long>(workspace.positiveNodes.capacity()) * sizeof(size_t) +
		static_cast<unsigned long long>(workspace.unsortedNodes.capacity()) * sizeof(size_t) +
		static_cast<unsigned long long>(workspace.nodeOrder.capacity()) * sizeof(size_t) +
		static_cast<unsigned long long>(workspace.triangles.capacity()) * sizeof(SortedTriangle) +
		static_cast<unsigned long long>(workspace.chunkVertices.capacity()) * sizeof(unsigned char) +
		static_cast<unsigned long long>(workspace.chunkIndices.capacity()) * sizeof(unsigned short) +
		static_cast<unsigned long long>(workspace.draws.capacity()) * sizeof(NativeSortedDraw) +
		static_cast<unsigned long long>(workspace.drawStates.capacity()) * sizeof(LegacyLogicalState) +
		static_cast<unsigned long long>(workspace.runs.capacity()) * sizeof(DrawRun) +
		static_cast<unsigned long long>(workspace.packedSources.capacity()) * sizeof(PackedSource) +
		static_cast<unsigned long long>(workspace.touchedSubmissionIndexes.capacity()) * sizeof(size_t);
}

#endif

class FlushWorkspaceScope
{
public:
	FlushWorkspaceScope(FlushWorkspace &workspace, std::vector<SortedTriangle> &retryOrder,
		const size_t &acknowledged)
		: workspace(workspace), retryOrder(retryOrder), acknowledged(acknowledged)
	{
		this->workspace.Clear();
		if (!retryOrder.empty())
			workspace.triangles.swap(retryOrder);
	}

	~FlushWorkspaceScope()
	{
		// Only a partially emitted cohort owns a live permutation between calls.
		// Transfer its allocation before trimming scratch, including on exceptions.
		// After a full acknowledgement with an error, only retirement is pending.
		if (acknowledged != 0 && acknowledged < workspace.triangles.size())
			retryOrder.swap(workspace.triangles);
#if defined(RTS_NATIVE_SORTING_TESTS)
		g_nativeSortingLastRetryOrderBytes = static_cast<unsigned long long>(
			retryOrder.capacity()) * sizeof(SortedTriangle);
		g_nativeSortingPreTrimCapacityBytes = workspace.RetainedCapacityBytes();
		g_nativeSortingPreTrimDrawBytes = static_cast<unsigned long long>(
			workspace.draws.capacity()) * sizeof(NativeSortedDraw) +
			static_cast<unsigned long long>(workspace.drawStates.capacity()) * sizeof(LegacyLogicalState);
		g_nativeSortingIndependentPreTrimCapacityBytes = TestWorkspaceCapacityInventory(workspace);
		g_nativeSortingPreTrimDescriptorBytes = static_cast<unsigned long long>(
			workspace.preparationDescriptors.capacity()) * sizeof(rts::SortingTriangleDescriptor);
		g_nativeSortingPreTrimNodeMapBytes = static_cast<unsigned long long>(
			workspace.preparationNodes.capacity()) * sizeof(size_t);
#endif
		workspace.Clear();
		workspace.TrimToRetainedCapacityBudget();
#if defined(RTS_NATIVE_SORTING_TESTS)
		g_nativeSortingLastFlushWorkspaceCapacityBytes =
			workspace.RetainedCapacityBytes();
		g_nativeSortingPostTrimDrawBytes = static_cast<unsigned long long>(
			workspace.draws.capacity()) * sizeof(NativeSortedDraw) +
			static_cast<unsigned long long>(workspace.drawStates.capacity()) * sizeof(LegacyLogicalState);
		g_nativeSortingPostTrimDescriptorBytes = static_cast<unsigned long long>(
			workspace.preparationDescriptors.capacity()) * sizeof(rts::SortingTriangleDescriptor);
		g_nativeSortingPostTrimNodeMapBytes = static_cast<unsigned long long>(
			workspace.preparationNodes.capacity()) * sizeof(size_t);
#endif
	}

private:
	FlushWorkspace &workspace;
	std::vector<SortedTriangle> &retryOrder;
	const size_t &acknowledged;
};

bool IsFiniteFloat(float value)
{
	return _finite(value) != 0;
}

bool IsByteCountValid(unsigned int count, unsigned int stride,
	size_t *required)
{
	if (required == 0 || stride == 0)
		return false;
	if (static_cast<size_t>(count) >
		std::numeric_limits<size_t>::max() / stride)
		return false;
	*required = static_cast<size_t>(count) * stride;
	return true;
}

bool ReadFloat(const std::vector<unsigned char> &bytes, size_t offset,
	float *value)
{
	if (value == 0 || offset > bytes.size() || bytes.size() - offset <
		sizeof(float))
		return false;
	memcpy(value, &bytes[offset], sizeof(*value));
	return true;
}

void MultiplySortingMatrices(const RenderMatrix4 &left,
	const RenderMatrix4 &right, float *result)
{
	for (unsigned int row = 0; row < 4; ++row)
	{
		for (unsigned int column = 0; column < 4; ++column)
		{
			result[row * 4 + column] =
				left.values[row * 4 + 0] * right.values[0 * 4 + column] +
				left.values[row * 4 + 1] * right.values[1 * 4 + column] +
				left.values[row * 4 + 2] * right.values[2 * 4 + column] +
				left.values[row * 4 + 3] * right.values[3 * 4 + column];
		}
	}
}

bool IsFiniteMatrix(const float *matrix)
{
	for (unsigned int index = 0; index < 16; ++index)
	{
		if (!IsFiniteFloat(matrix[index]))
			return false;
	}
	return true;
}

float TransformDepth(const float *matrix, float x, float y, float z)
{
	return x * matrix[0 * 4 + 2] + y * matrix[1 * 4 + 2] +
		z * matrix[2 * 4 + 2] + matrix[3 * 4 + 2];
}

bool ValidateSubmission(const NativeDrawPacket &packet,
	const void *vertexData, size_t vertexBytes, const void *indexData,
	size_t indexBytes, const GameBoundingSphere *sphere,
	size_t *requiredVertexBytes, size_t *requiredIndexBytes)
{
	if (!IsByteCountValid(packet.vertexCount, packet.vertexStride,
		requiredVertexBytes) ||
		!IsByteCountValid(packet.indexCount,
			static_cast<unsigned int>(sizeof(unsigned short)),
			requiredIndexBytes))
		return false;
	if (packet.vertexStride < sizeof(float) * 3 || packet.vertexCount == 0 ||
		packet.indexCount == 0 || (packet.indexCount % 3) != 0 ||
		packet.vertexCount > MAX_SORTING_VERTEX_COUNT ||
		packet.minimumVertexIndex > MAX_SORTING_VERTEX_COUNT ||
		packet.vertexCount > 65536U - packet.minimumVertexIndex ||
		!packet.indexed || packet.indexFormat != RENDER_FORMAT_R16_UINT ||
		packet.vertexLayout.stride != packet.vertexStride ||
		packet.vertexLayout.elementCount > RenderVertexLayout::MAX_ELEMENT_COUNT ||
		packet.topology != RENDER_PRIMITIVE_TRIANGLE_LIST ||
		vertexData == 0 || indexData == 0 || vertexBytes < *requiredVertexBytes ||
		indexBytes < *requiredIndexBytes)
		return false;
	if (sphere != 0 && (!IsFiniteFloat(sphere->centerX) ||
		!IsFiniteFloat(sphere->centerY) || !IsFiniteFloat(sphere->centerZ) ||
		!IsFiniteFloat(sphere->radius) || sphere->radius < 0.0f))
		return false;
	return true;
}

#if defined(RTS_NATIVE_SORTING_TESTS)
struct FormerRetirementSubmission : SortedSubmission
{
	std::vector<unsigned char> submittedTriangles;
};

bool HasPendingTriangles(const FormerRetirementSubmission &submission)
{
	for (size_t index = 0; index < submission.submittedTriangles.size(); ++index)
	{
		if (!submission.submittedTriangles[index])
			return true;
	}
	return false;
}

// Retained for the existing retirement-helper assertions. Product retirement
// now removes only a whole completed cohort so tie-sort input stays intact.
struct CompletedSubmissionPredicate
{
	bool operator()(const FormerRetirementSubmission &submission) const
	{
		return !HasPendingTriangles(submission);
	}
};

void RetireCompletedSubmissions(std::vector<FormerRetirementSubmission> &submissions)
{
	// remove_if preserves the relative order of pending submissions and moves
	// survivors only once; erasing the tail releases completed submissions.
	const std::vector<FormerRetirementSubmission>::iterator pendingEnd =
		std::remove_if(submissions.begin(), submissions.end(),
			CompletedSubmissionPredicate());
	submissions.erase(pendingEnd, submissions.end());
}
#endif

struct SortedNodeDepthDescending
{
	explicit SortedNodeDepthDescending(
		const std::vector<SortedNode> &sourceNodes) : nodes(&sourceNodes) {}

	bool operator()(size_t leftIndex, size_t rightIndex) const
	{
		return (*nodes)[leftIndex].centerDepth >
			(*nodes)[rightIndex].centerDepth;
	}

	const std::vector<SortedNode> *nodes;
};

bool ValidateSourceIndices(const SortedSubmission &submission)
{
	const unsigned int minimum = submission.packet.minimumVertexIndex;
	const unsigned int vertexCount = submission.packet.vertexCount;
	for (size_t index = 0; index < submission.indices.size(); ++index)
	{
		const unsigned int value = submission.indices[index];
		if (value < minimum || value >= minimum + vertexCount)
			return false;
	}
	return true;
}

#if defined(RTS_NATIVE_SORTING_TESTS)
// Independent oracle: former per-submission preparation from parent
// 0d0138f82c7d567eca57f86c1625f168e042e211. Do not route this through
// aggregate batching, its descriptors/node map, or pointer-derived identity.
RenderResult AppendFormerPreparedTriangles(const SortedSubmission &submission,
	size_t submissionIndex, const float *matrix,
	rts::SortingTriangleScratchLease &scratch,
	std::vector<rts::SortingTriangleOutput> &prepared,
	std::vector<SortedTriangle> &triangles)
{
	if (!ValidateSourceIndices(submission))
		return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "former-source-indices", submissionIndex, submission.indices.size(), submission.packet.minimumVertexIndex, submission.packet.vertexCount);

	const unsigned int triangleCount =
		submission.packet.indexCount / 3U;
	const unsigned int minimum = submission.packet.minimumVertexIndex;
	const unsigned int stride = submission.packet.vertexStride;
	const bool commonZ = matrix[0 * 4 + 2] == 0.0f &&
		matrix[1 * 4 + 2] == 0.0f && matrix[3 * 4 + 2] == 0.0f &&
		matrix[2 * 4 + 2] == 1.0f;

	rts::SortingTriangleOptions options;
	options.parallel = true;
	for (unsigned int batchStart = 0; batchStart < triangleCount; )
	{
		rts::frame_timing::Scope descriptorTiming(rts::frame_timing::RendererSortingDescriptorScratch);
		const unsigned int batchCount = std::min(
			MAX_SORTING_TRIANGLES_PER_KERNEL_CALL, triangleCount - batchStart);
		if (batchCount == 0)
			break;
		if (!scratch.prepare(1, batchCount, options.maximumScratchBytes))
			return sorted_diag::NoteFailure(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__, "allocation-failed");

		rts::SortingTriangleDescriptor descriptor;
		descriptor.vertices = submission.vertices.data();
		descriptor.vertexStrideBytes = stride;
		descriptor.indices = submission.indices.data() +
			static_cast<size_t>(batchStart) * 3;
		descriptor.minVertexIndex = static_cast<unsigned short>(minimum);
		descriptor.vertexCount = static_cast<unsigned short>(
			submission.packet.vertexCount);
		descriptor.polygonCount = static_cast<unsigned short>(batchCount);
		descriptor.vertexOffset = 0;
		descriptor.outputOffset = 0;
		descriptor.nodeIndex = 0;
		descriptor.zX = matrix[0 * 4 + 2];
		descriptor.zY = matrix[1 * 4 + 2];
		descriptor.zZ = matrix[2 * 4 + 2];
		descriptor.zTranslation = matrix[3 * 4 + 2];
		descriptor.commonZ = commonZ ? 1U : 0U;

		if (prepared.size() < batchCount)
		{
			const bool growsCapacity = prepared.capacity() < batchCount;
			prepared.resize(batchCount);
			if (growsCapacity)
				++g_nativeSortingLastFlushPreparedGrowthCount;
		}
		descriptorTiming.finish();
		rts::frame_timing::Scope kernelTiming(rts::frame_timing::RendererSortingKernel);
		rts::producer_cpu::Scope cpu_kernelTiming(rts::producer_cpu::SortingKernel);
		rts::SortingTriangleMetrics metrics;
		rts::SortingTriangleResult result = rts::PrepareSortingTriangles(
			&descriptor, 1, batchCount, prepared.data(), scratch.outputs(),
			options, &metrics);
		if (result == rts::SORTING_TRIANGLE_SERIAL_FALLBACK)
		{
			// The parallel call has fenced all accepted jobs before returning.
			// Reuse the same owner-thread scratch storage for the reference loop.
			options.parallel = false;
			result = rts::PrepareSortingTriangles(&descriptor, 1, batchCount,
				prepared.data(), scratch.outputs(), options, &metrics);
			options.parallel = true;
		}
		kernelTiming.finish();
		cpu_kernelTiming.finish();
		if (!rts::SortingTriangleCompleted(result))
			return sorted_diag::NoteFailure(result == rts::SORTING_TRIANGLE_INVALID_INPUT ?
				RENDER_RESULT_INVALID_ARGUMENT : RENDER_RESULT_FAILED, __FUNCTION__, __LINE__,
				"former-kernel-result", static_cast<uint64_t>(result), 1, batchCount,
				metrics.submittedJobs, metrics.completedJobs, metrics.workerThreadsUsed);
		rts::frame_timing::Scope expansionTiming(rts::frame_timing::RendererSortingOutputExpansion);

		for (unsigned int local = 0; local < batchCount; ++local)
		{
			const unsigned int sourceTriangle = batchStart + local;
			if (!IsFiniteFloat(prepared[local].z))
				return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "former-output-depth", submissionIndex, sourceTriangle, batchCount);
			SortedTriangle triangle;
			triangle.submissionIndex = submissionIndex;
			triangle.i = static_cast<unsigned short>(prepared[local].tri.i);
			triangle.j = static_cast<unsigned short>(prepared[local].tri.j);
			triangle.k = static_cast<unsigned short>(prepared[local].tri.k);
			triangle.depth = prepared[local].z;
			triangles.push_back(triangle);
		}
		batchStart += batchCount;
	}
	return RENDER_RESULT_OK;
}
#endif

// The descriptor and triangle ceilings bound each synchronous preparation call,
// independent of cohort size. Source bytes and transforms stay owner-owned and
// immutable until the kernel has fenced; output and scratch are separate arenas.
RenderResult AppendPreparedTriangleBatches(
	const std::vector<SortedSubmission> &submissions,
	FlushWorkspace &workspace, rts::SortingTriangleScratchLease &scratch)
{
	std::vector<rts::SortingTriangleDescriptor> &descriptors =
		workspace.preparationDescriptors;
	std::vector<size_t> &preparationNodes = workspace.preparationNodes;
	std::vector<rts::SortingTriangleOutput> &prepared = workspace.prepared;
	rts::SortingTriangleOptions options;
	options.parallel = true;
	unsigned int descriptorLimit = rts::SORTING_TRIANGLE_MAX_DESCRIPTORS;
	size_t order = 0;
	unsigned int sourceStart = 0;
	while (order < workspace.nodeOrder.size())
	{
		rts::frame_timing::Scope descriptorTiming(rts::frame_timing::RendererSortingDescriptorScratch);
		descriptors.clear();
		preparationNodes.clear();
		unsigned int batchCount = 0;
		while (order < workspace.nodeOrder.size() &&
			descriptors.size() < descriptorLimit &&
			batchCount < MAX_SORTING_TRIANGLES_PER_KERNEL_CALL)
		{
			const size_t nodeIndex = workspace.nodeOrder[order];
			const SortedNode &node = workspace.nodes[nodeIndex];
			const SortedSubmission &submission = submissions[node.submissionIndex];
			if (sourceStart == 0 && !ValidateSourceIndices(submission))
				return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "source-indices", node.submissionIndex, submission.indices.size(), submission.packet.minimumVertexIndex, submission.packet.vertexCount, submission.vertices.size(), sourceStart);
			const unsigned int triangleCount = submission.packet.indexCount / 3U;
			const unsigned int count = std::min(triangleCount - sourceStart,
				MAX_SORTING_TRIANGLES_PER_KERNEL_CALL - batchCount);
			rts::SortingTriangleDescriptor descriptor;
			descriptor.vertices = submission.vertices.data();
			descriptor.vertexStrideBytes = submission.packet.vertexStride;
			descriptor.indices = submission.indices.data() +
				static_cast<size_t>(sourceStart) * 3;
			descriptor.minVertexIndex = static_cast<unsigned short>(
				submission.packet.minimumVertexIndex);
			descriptor.vertexCount = static_cast<unsigned short>(
				submission.packet.vertexCount);
			descriptor.polygonCount = static_cast<unsigned short>(count);
			descriptor.vertexOffset = 0;
			descriptor.outputOffset = batchCount;
			// The kernel's output identity is ushort, so use the bounded batch
			// ordinal rather than the potentially unbounded cohort node index.
			descriptor.nodeIndex = static_cast<unsigned int>(descriptors.size());
			descriptor.zX = node.worldView[0 * 4 + 2];
			descriptor.zY = node.worldView[1 * 4 + 2];
			descriptor.zZ = node.worldView[2 * 4 + 2];
			descriptor.zTranslation = node.worldView[3 * 4 + 2];
			descriptor.commonZ = descriptor.zX == 0.0f && descriptor.zY == 0.0f &&
				descriptor.zTranslation == 0.0f && descriptor.zZ == 1.0f ? 1U : 0U;
			descriptors.push_back(descriptor);
			preparationNodes.push_back(nodeIndex);
			batchCount += count;
			sourceStart += count;
			if (sourceStart == triangleCount)
			{
				++order;
				sourceStart = 0;
			}
		}
		const unsigned int descriptorCount = static_cast<unsigned int>(descriptors.size());
		if (!scratch.prepare(descriptorCount, batchCount, options.maximumScratchBytes))
			return sorted_diag::NoteFailure(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__, "allocation-failed");
		if (prepared.size() < batchCount)
		{
			const bool growsCapacity = prepared.capacity() < batchCount;
			prepared.resize(batchCount);
#if defined(RTS_NATIVE_SORTING_TESTS)
			if (growsCapacity)
				++g_nativeSortingLastFlushPreparedGrowthCount;
#endif
		}
		rts::SortingTriangleMetrics metrics;
		descriptorTiming.finish();
		rts::frame_timing::Scope kernelTiming(rts::frame_timing::RendererSortingKernel);
		rts::producer_cpu::Scope cpu_kernelTiming(rts::producer_cpu::SortingKernel);
		rts::SortingTriangleResult result = rts::PrepareSortingTriangles(
			descriptors.data(), descriptorCount, batchCount, prepared.data(),
			scratch.outputs(), options, &metrics);
#if defined(RTS_NATIVE_SORTING_TESTS)
		if (result == rts::SORTING_TRIANGLE_PARALLEL)
			++g_nativeSortingLastParallelBatches;
#endif
		if (result == rts::SORTING_TRIANGLE_SERIAL_FALLBACK)
		{
			// All accepted worker jobs have drained before this result. Keep
			// descriptors/source/output alive and rerun the identical serial kernel.
			const bool parallel = options.parallel;
			options.parallel = false;
			result = rts::PrepareSortingTriangles(descriptors.data(), descriptorCount,
				batchCount, prepared.data(), scratch.outputs(), options, &metrics);
			options.parallel = parallel;
		}
		kernelTiming.finish();
		cpu_kernelTiming.finish();
		if (!rts::SortingTriangleCompleted(result))
			return sorted_diag::NoteFailure(result == rts::SORTING_TRIANGLE_INVALID_INPUT ?
				RENDER_RESULT_INVALID_ARGUMENT : RENDER_RESULT_FAILED, __FUNCTION__, __LINE__,
				"kernel-result", static_cast<uint64_t>(result), descriptorCount, batchCount,
				metrics.submittedJobs, metrics.completedJobs, metrics.workerThreadsUsed);
		rts::frame_timing::Scope expansionTiming(rts::frame_timing::RendererSortingOutputExpansion);
		for (unsigned int descriptorIndex = 0; descriptorIndex < descriptorCount;
			++descriptorIndex)
		{
			const rts::SortingTriangleDescriptor &descriptor = descriptors[descriptorIndex];
			const size_t submissionIndex = workspace.nodes[
				preparationNodes[descriptorIndex]].submissionIndex;
			for (unsigned int local = 0; local < descriptor.polygonCount; ++local)
			{
				const rts::SortingTriangleOutput &output = prepared[descriptor.outputOffset + local];
				if (!IsFiniteFloat(output.z))
				{
					const SortedSubmission &submission = submissions[submissionIndex];
					const unsigned int firstTriangle = static_cast<unsigned int>(
						(descriptor.indices - submission.indices.data()) / 3);
					// Latch exactly the existing origin first. Disabled/already-latched
					// traces perform no additional geometry reads or depth arithmetic.
					sorted_diag::Origin *origin = sorted_diag::ActiveOrigin();
					const bool alreadyPresent = origin != 0 && origin->present;
					const RenderResult failure = sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "output-depth", submissionIndex, descriptorIndex, local, descriptor.outputOffset, descriptor.polygonCount, firstTriangle);
					if (!alreadyPresent && origin != 0 && origin->present)
					{
						sorted_diag::DepthSnapshot &depth = origin->depth;
						memset(&depth, 0, sizeof(depth));
						depth.present = true;
						depth.stride = descriptor.vertexStrideBytes;
						depth.minimum = descriptor.minVertexIndex;
						depth.vertexCount = descriptor.vertexCount;
						depth.vertexFormat = static_cast<unsigned int>(submission.packet.vertexFormat);
						depth.vertexHandleIndex = submission.packet.vertexBuffer.index();
						depth.vertexHandleGeneration = submission.packet.vertexBuffer.generation();
						depth.indexHandleIndex = submission.packet.indexBuffer.index();
						depth.indexHandleGeneration = submission.packet.indexBuffer.generation();
						depth.shaderBits = submission.state.pipeline.shaderBits;
						depth.layoutCount = submission.packet.vertexLayout.elementCount;
						depth.preTransformed = submission.packet.vertexLayout.preTransformed ? 1U : 0U;
						for (unsigned int element = 0; element < depth.layoutCount &&
							element < RenderVertexLayout::MAX_ELEMENT_COUNT; ++element)
						{
							const RenderVertexElement &value = submission.packet.vertexLayout.elements[element];
							depth.layoutSemantic[element] = static_cast<unsigned int>(value.semantic);
							depth.layoutIndex[element] = value.semanticIndex;
							depth.layoutFormat[element] = static_cast<unsigned int>(value.format);
							depth.layoutOffset[element] = value.byteOffset;
						}
						depth.commonZ = descriptor.commonZ;
						memcpy(&depth.zBits[0], &descriptor.zX, sizeof(float));
						memcpy(&depth.zBits[1], &descriptor.zY, sizeof(float));
						memcpy(&depth.zBits[2], &descriptor.zZ, sizeof(float));
						memcpy(&depth.zBits[3], &descriptor.zTranslation, sizeof(float));
						depth.kernelResult = static_cast<unsigned int>(result);
						depth.batchCount = batchCount;
						depth.descriptorCount = descriptorCount;
						depth.submittedJobs = metrics.submittedJobs;
						depth.completedJobs = metrics.completedJobs;
						depth.workerThreadsUsed = metrics.workerThreadsUsed;
						depth.scratchOutputCount = scratch.outputCount();
						depth.scratchCapacityBytes = scratch.capacityBytes();
						depth.outputAddress = reinterpret_cast<size_t>(prepared.data());
						depth.outputCount = prepared.size();
						depth.scratchAddress = reinterpret_cast<size_t>(scratch.outputs());
						depth.descriptorAddress = reinterpret_cast<size_t>(descriptors.data());
						depth.outputSlot = static_cast<size_t>(descriptor.outputOffset) + local;
						if (depth.outputSlot < prepared.size() && depth.outputSlot < batchCount)
						{
							depth.bounds |= 16U;
							depth.outputIndices[0] = output.tri.i;
							depth.outputIndices[1] = output.tri.j;
							depth.outputIndices[2] = output.tri.k;
							depth.outputNode = output.idx;
							memcpy(&depth.outputZ, &output.z, sizeof(float));
						}
						const size_t triangle = static_cast<size_t>(firstTriangle) + local;
						if (triangle <= static_cast<size_t>(-1) / 3)
							sorted_diag::ReadDepthSource(depth, submission.vertices.data(),
								submission.vertices.size(), submission.indices.data(),
								submission.indices.size(), triangle * 3);
					}
					return failure;
				}
				SortedTriangle triangle;
				triangle.submissionIndex = submissionIndex;
				triangle.i = output.tri.i;
				triangle.j = output.tri.j;
				triangle.k = output.tri.k;
				triangle.depth = output.z;
				workspace.triangles.push_back(triangle);
			}
		}
	}
	return RENDER_RESULT_OK;
}

bool operator>(const SortedTriangle &left, const SortedTriangle &right)
{
	return left.depth > right.depth;
}

void InsertionSort(SortedTriangle *begin, SortedTriangle *end)
{
	for (SortedTriangle *iter = begin + 1; iter < end; ++iter)
	{
		SortedTriangle value = iter[0];
		SortedTriangle *insert = iter;
		while (insert != begin && insert[-1] > value)
		{
			insert[0] = insert[-1];
			insert -= 1;
		}
		insert[0] = value;
	}
}

void Sort(SortedTriangle *begin, SortedTriangle *end)
{
	const int difference = static_cast<int>(end - begin);
	if (difference <= 16)
	{
		InsertionSort(begin, end);
		return;
	}

	SortedTriangle *middle = begin + difference / 2;
	std::swap(middle[0], begin[1]);
	if (begin[1] > end[-1])
		std::swap(begin[1], end[-1]);
	if (begin[0] > end[-1])
		std::swap(begin[0], end[-1]);
	if (begin[1] > begin[0])
		std::swap(begin[1], begin[0]);

	const float pivotDepth = begin[0].depth;
	SortedTriangle *beginGuard = begin + 1;
	SortedTriangle *endGuard = end - 1;
	SortedTriangle *left = begin + 1;
	SortedTriangle *right = end - 1;
	for (;;)
	{
		do ++left; while (left < endGuard && left[0].depth < pivotDepth);
		do --right; while (right > beginGuard && right[0].depth > pivotDepth);
		if (right < left)
			break;
		std::swap(left[0], right[0]);
	}
	std::swap(begin[0], right[0]);

	if (right - begin > end - (right + 1))
	{
		Sort(right + 1, end);
		Sort(begin, right);
	}
	else
	{
		Sort(begin, right);
		Sort(right + 1, end);
	}
}

bool SameChunkGeometry(const NativeDrawPacket &left,
	const NativeDrawPacket &right)
{
	const RenderVertexLayout &a = left.vertexLayout;
	const RenderVertexLayout &b = right.vertexLayout;
	if (left.vertexStride != right.vertexStride ||
		left.vertexFormat != right.vertexFormat ||
		left.topology != right.topology ||
		left.indexFormat != right.indexFormat ||
		a.stride != b.stride || a.elementCount != b.elementCount ||
		a.preTransformed != b.preTransformed)
		return false;
	for (unsigned int index = 0; index < a.elementCount; ++index)
	{
		if (a.elements[index].semantic != b.elements[index].semantic ||
			a.elements[index].semanticIndex != b.elements[index].semanticIndex ||
			a.elements[index].format != b.elements[index].format ||
			a.elements[index].byteOffset != b.elements[index].byteOffset)
			return false;
	}
	return true;
}

bool SameFloatBits(const float &left, const float &right)
{
	return memcmp(&left, &right, sizeof(left)) == 0;
}

bool SameRenderFloat4(const RenderFloat4 &left, const RenderFloat4 &right)
{
	return SameFloatBits(left.x, right.x) &&
		SameFloatBits(left.y, right.y) &&
		SameFloatBits(left.z, right.z) &&
		SameFloatBits(left.w, right.w);
}

bool SameRenderMatrix4(const RenderMatrix4 &left, const RenderMatrix4 &right)
{
	return memcmp(left.values, right.values, sizeof(left.values)) == 0;
}

bool SameLegacyBlendState(const LegacyBlendState &left,
	const LegacyBlendState &right)
{
	return left.blendEnable == right.blendEnable &&
		left.sourceColor == right.sourceColor &&
		left.destinationColor == right.destinationColor &&
		left.colorOperation == right.colorOperation &&
		left.sourceAlpha == right.sourceAlpha &&
		left.destinationAlpha == right.destinationAlpha &&
		left.alphaOperation == right.alphaOperation &&
		left.colorWriteMask == right.colorWriteMask;
}

bool SameLegacyDepthStencilState(const LegacyDepthStencilState &left,
	const LegacyDepthStencilState &right)
{
	return left.depthEnable == right.depthEnable &&
		left.depthWrite == right.depthWrite &&
		left.depthFunction == right.depthFunction &&
		left.stencilEnable == right.stencilEnable &&
		left.stencilReadMask == right.stencilReadMask &&
		left.stencilWriteMask == right.stencilWriteMask &&
		left.stencilReference == right.stencilReference &&
		left.stencilFunction == right.stencilFunction &&
		left.stencilFail == right.stencilFail &&
		left.stencilDepthFail == right.stencilDepthFail &&
		left.stencilPass == right.stencilPass;
}

bool SameLegacyRasterizerState(const LegacyRasterizerState &left,
	const LegacyRasterizerState &right)
{
	return left.fillMode == right.fillMode &&
		left.cullMode == right.cullMode &&
		left.frontCounterClockwise == right.frontCounterClockwise &&
		left.scissorEnable == right.scissorEnable &&
		left.depthBias == right.depthBias &&
		SameFloatBits(left.slopeScaledDepthBias, right.slopeScaledDepthBias);
}

bool SameLegacySamplerState(const LegacySamplerState &left,
	const LegacySamplerState &right)
{
	return left.addressU == right.addressU &&
		left.addressV == right.addressV &&
		left.addressW == right.addressW &&
		left.minification == right.minification &&
		left.magnification == right.magnification &&
		left.mipmapping == right.mipmapping &&
		left.maximumAnisotropy == right.maximumAnisotropy &&
		left.maximumMipLevel == right.maximumMipLevel &&
		SameFloatBits(left.mipLodBias, right.mipLodBias) &&
		SameRenderFloat4(left.borderColor, right.borderColor);
}

bool SameLegacyTextureStageState(const LegacyTextureStageState &left,
	const LegacyTextureStageState &right)
{
	return left.colorOperation == right.colorOperation &&
		left.colorArgument0 == right.colorArgument0 &&
		left.colorArgument1 == right.colorArgument1 &&
		left.colorArgument2 == right.colorArgument2 &&
		left.alphaOperation == right.alphaOperation &&
		left.alphaArgument0 == right.alphaArgument0 &&
		left.alphaArgument1 == right.alphaArgument1 &&
		left.alphaArgument2 == right.alphaArgument2 &&
		left.colorArgument0Complement == right.colorArgument0Complement &&
		left.colorArgument0AlphaReplicate == right.colorArgument0AlphaReplicate &&
		left.colorArgument1Complement == right.colorArgument1Complement &&
		left.colorArgument1AlphaReplicate == right.colorArgument1AlphaReplicate &&
		left.colorArgument2Complement == right.colorArgument2Complement &&
		left.colorArgument2AlphaReplicate == right.colorArgument2AlphaReplicate &&
		left.alphaArgument0Complement == right.alphaArgument0Complement &&
		left.alphaArgument0AlphaReplicate == right.alphaArgument0AlphaReplicate &&
		left.alphaArgument1Complement == right.alphaArgument1Complement &&
		left.alphaArgument1AlphaReplicate == right.alphaArgument1AlphaReplicate &&
		left.alphaArgument2Complement == right.alphaArgument2Complement &&
		left.alphaArgument2AlphaReplicate == right.alphaArgument2AlphaReplicate &&
		left.resultArgument == right.resultArgument &&
		left.textureCoordinateIndex == right.textureCoordinateIndex &&
		left.cameraSpacePosition == right.cameraSpacePosition &&
		left.cameraSpaceNormal == right.cameraSpaceNormal &&
		left.cameraSpaceReflectionVector == right.cameraSpaceReflectionVector &&
		left.textureTransformEnable == right.textureTransformEnable &&
		left.projectedCoordinates == right.projectedCoordinates &&
		left.textureTransformCount == right.textureTransformCount &&
		SameFloatBits(left.bumpEnvironmentMatrix00,
			right.bumpEnvironmentMatrix00) &&
		SameFloatBits(left.bumpEnvironmentMatrix01,
			right.bumpEnvironmentMatrix01) &&
		SameFloatBits(left.bumpEnvironmentMatrix10,
			right.bumpEnvironmentMatrix10) &&
		SameFloatBits(left.bumpEnvironmentMatrix11,
			right.bumpEnvironmentMatrix11) &&
		SameFloatBits(left.bumpEnvironmentLuminanceScale,
			right.bumpEnvironmentLuminanceScale) &&
		SameFloatBits(left.bumpEnvironmentLuminanceOffset,
			right.bumpEnvironmentLuminanceOffset) &&
		SameLegacySamplerState(left.sampler, right.sampler);
}

bool SameLegacyPipelineState(const LegacyPipelineState &left,
	const LegacyPipelineState &right)
{
	if (left.shaderBits != right.shaderBits ||
		left.pixelProgram != right.pixelProgram ||
		left.vertexProgram != right.vertexProgram ||
		!SameLegacyBlendState(left.blend, right.blend) ||
		!SameLegacyDepthStencilState(left.depthStencil, right.depthStencil) ||
		!SameLegacyRasterizerState(left.rasterizer, right.rasterizer) ||
		left.fogMode != right.fogMode ||
		left.rangeFogEnable != right.rangeFogEnable ||
		left.secondaryGradientEnable != right.secondaryGradientEnable ||
		left.nPatchEnable != right.nPatchEnable ||
		left.lightingEnable != right.lightingEnable ||
		left.normalizeNormals != right.normalizeNormals ||
		left.alphaTestEnable != right.alphaTestEnable ||
		left.alphaFunction != right.alphaFunction ||
		left.alphaReference != right.alphaReference ||
		left.textureFactor != right.textureFactor ||
		left.clipPlaneEnableMask != right.clipPlaneEnableMask ||
		left.ambientMaterialSource != right.ambientMaterialSource ||
		left.diffuseMaterialSource != right.diffuseMaterialSource ||
		left.emissiveMaterialSource != right.emissiveMaterialSource ||
		left.specularMaterialSource != right.specularMaterialSource)
		return false;
	// A byte match proves equality, including the exact bits of every float.
	// A mismatch may be padding, so retain the full field comparison below.
	static_assert(std::is_trivially_copyable<LegacyTextureStageState>::value,
		"Texture stages are value snapshots");
	if (memcmp(left.textureStages, right.textureStages, sizeof(left.textureStages)) == 0)
		return true;
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		if (!SameLegacyTextureStageState(left.textureStages[stage],
			right.textureStages[stage]))
			return false;
	}
	return true;
}

bool SameLegacyMaterialState(const LegacyMaterialState &left,
	const LegacyMaterialState &right)
{
	return SameRenderFloat4(left.diffuse, right.diffuse) &&
		SameRenderFloat4(left.ambient, right.ambient) &&
		SameRenderFloat4(left.specular, right.specular) &&
		SameRenderFloat4(left.emissive, right.emissive) &&
		SameFloatBits(left.specularPower, right.specularPower);
}

bool SameLegacyLightState(const LegacyLightState &left,
	const LegacyLightState &right)
{
	return left.enabled == right.enabled && left.type == right.type &&
		SameRenderFloat4(left.diffuse, right.diffuse) &&
		SameRenderFloat4(left.specular, right.specular) &&
		SameRenderFloat4(left.ambient, right.ambient) &&
		SameRenderFloat4(left.position, right.position) &&
		SameRenderFloat4(left.direction, right.direction) &&
		SameFloatBits(left.range, right.range) &&
		SameFloatBits(left.falloff, right.falloff) &&
		SameFloatBits(left.attenuation0, right.attenuation0) &&
		SameFloatBits(left.attenuation1, right.attenuation1) &&
		SameFloatBits(left.attenuation2, right.attenuation2) &&
		SameFloatBits(left.theta, right.theta) &&
		SameFloatBits(left.phi, right.phi);
}

bool SameLegacyFogConstants(const LegacyFogConstants &left,
	const LegacyFogConstants &right)
{
	return left.enabled == right.enabled &&
		SameRenderFloat4(left.color, right.color) &&
		SameFloatBits(left.start, right.start) &&
		SameFloatBits(left.end, right.end) &&
		SameFloatBits(left.density, right.density);
}

bool SameLegacyFixedFunctionConstants(
	const LegacyFixedFunctionConstants &left,
	const LegacyFixedFunctionConstants &right)
{
	if (!SameRenderMatrix4(left.world, right.world) ||
		!SameRenderMatrix4(left.view, right.view) ||
		!SameRenderMatrix4(left.projection, right.projection) ||
		!SameLegacyMaterialState(left.material, right.material) ||
		!SameLegacyFogConstants(left.fog, right.fog) ||
		!SameRenderFloat4(left.globalAmbient, right.globalAmbient))
		return false;
	// Compare only dense float arrays. Preserve signed zero and NaN payloads
	// without incorporating structure padding into binding equality.
	static_assert(sizeof(RenderMatrix4) == 16 * sizeof(float), "Dense matrix required");
	static_assert(sizeof(RenderFloat4) == 4 * sizeof(float), "Dense float4 required");
	if (memcmp(left.textureTransforms, right.textureTransforms,
		sizeof(left.textureTransforms)) != 0)
		return false;
	for (unsigned int light = 0; light < LEGACY_LIGHT_COUNT; ++light)
	{
		if (!SameLegacyLightState(left.lights[light], right.lights[light]))
			return false;
	}
	return memcmp(left.clipPlanes, right.clipPlanes, sizeof(left.clipPlanes)) == 0 &&
		memcmp(left.vertexShaderConstants, right.vertexShaderConstants,
			sizeof(left.vertexShaderConstants)) == 0 &&
		memcmp(left.pixelShaderConstants, right.pixelShaderConstants,
			sizeof(left.pixelShaderConstants)) == 0;
}

bool SameLegacyLogicalState(const LegacyLogicalState &left,
	const LegacyLogicalState &right)
{
	return left.texturePresenceMask == right.texturePresenceMask &&
		SameLegacyPipelineState(left.pipeline, right.pipeline) &&
		SameLegacyFixedFunctionConstants(left.constants, right.constants);
}

bool SameSortedDrawBindings(const SortedSubmission &left,
	const SortedSubmission &right)
{
	if (left.packet.texturePresenceMask != right.packet.texturePresenceMask)
		return false;
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		if (left.packet.textures[stage] != right.packet.textures[stage])
			return false;
	}
	// Both sources passed SameChunkGeometry against the same chunk packet.
	return SameLegacyLogicalState(left.state, right.state);
}

// Queue and Clear may move or retire submissions during a sink callback.
// Store complete state snapshots in the flush workspace. A source can be
// split into many runs, each with its own packet but the same immutable state.
void MaterializeDraws(FlushWorkspace &workspace,
	const std::vector<SortedSubmission> &submissions, size_t cohortStart)
{
	std::vector<NativeSortedDraw> &draws = workspace.draws;
	std::vector<LegacyLogicalState> &states = workspace.drawStates;
	const std::vector<DrawRun> &runs = workspace.runs;
	draws.reserve(runs.size());
	// Each run selects one touched source, so neither bound can be exceeded.
	// Reserve before creating references to keep every address stable.
	states.reserve(std::min(runs.size(), workspace.touchedSubmissionIndexes.size()));
	const size_t missing = std::numeric_limits<size_t>::max();
	size_t recent[2] = { missing, missing };
	for (const DrawRun &run : runs)
	{
		const SortedSubmission &submission = submissions[run.firstSubmissionIndex];
		size_t &stateIndex = workspace.packedSources[run.firstSubmissionIndex - cohortStart].stateIndex;
		if (stateIndex == missing)
		{
			// Particle systems frequently alternate between the same two states
			// with different texture handles. A padding difference is only a miss.
			for (size_t candidate : recent)
			{
				if (candidate == missing)
					break;
				const LegacyLogicalState &other = states[candidate];
				if (submission.state.pipeline.shaderBits == other.pipeline.shaderBits &&
					!memcmp(&submission.state, &other, sizeof(other)))
				{
					stateIndex = candidate;
					break;
				}
			}
			if (stateIndex == missing)
			{
				stateIndex = states.size();
				states.push_back(submission.state);
			}
			if (recent[0] != stateIndex)
			{
				recent[1] = recent[0];
				recent[0] = stateIndex;
			}
		}
		draws.emplace_back(states[stateIndex], submission.packet);
		NativeDrawPacket &packet = draws.back().packet;
		packet.vertexBuffer = GpuHandle();
		packet.indexBuffer = GpuHandle();
		packet.vertexOffset = run.vertexOffset;
		packet.vertexCount = run.vertexCount;
		packet.indexOffset = 0;
		packet.startVertex = 0;
		packet.startIndex = static_cast<unsigned int>(run.firstTriangle * 3);
		packet.indexCount = static_cast<unsigned int>(run.triangleCount * 3);
		packet.minimumVertexIndex = 0;
		packet.baseVertex = 0;
		packet.indexed = true;
	}
}

RenderResult SubmitChunk(NativeSortedGeometrySink &sink,
	const std::vector<NativeSortedDraw> &draws,
	const std::vector<DrawRun> &runs,
	size_t chunkOffset, const NativeSortedPass &pass,
	size_t cohortStart, size_t cohortSize,
	size_t &acknowledgedCohortStart, size_t &acknowledgedCohortSize,
	size_t &acknowledgedTriangleCount,
	const std::vector<unsigned char> &vertices,
	const std::vector<unsigned short> &indices)
{
	if (draws.empty() || draws.size() != runs.size() || vertices.empty() ||
		indices.empty())
		return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "chunk-preflight", draws.size(), runs.size(), vertices.size(), indices.size() * sizeof(unsigned short), chunkOffset, cohortSize);
	unsigned int submittedDrawCount = 0;
	rts::frame_timing::Scope sinkTiming(rts::frame_timing::RendererSortingSink);
	rts::producer_cpu::Scope cpu_sinkTiming(rts::producer_cpu::SortingSink);
	const RenderResult result = sink.SubmitNativeSortedPassBatch(pass, draws.data(),
		static_cast<unsigned int>(draws.size()), vertices.data(),
		vertices.size(), indices.data(),
		indices.size() * sizeof(unsigned short), &submittedDrawCount);
	sinkTiming.finish();
	cpu_sinkTiming.finish();
	if (submittedDrawCount > draws.size())
		return sorted_diag::NoteFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__, "over-acknowledgement", draws.size(), submittedDrawCount, chunkOffset, cohortSize);
	// Each run is contiguous, so its endpoint acknowledges every preceding
	// triangle in this chunk and the already acknowledged prefix of the cohort.
	if (submittedDrawCount != 0)
	{
		const DrawRun &last = runs[submittedDrawCount - 1];
		acknowledgedTriangleCount = chunkOffset + last.firstTriangle + last.triangleCount;
		// Seal the original sortable cohort before admitting a retry tail.
		if (acknowledgedCohortSize == 0)
		{
			acknowledgedCohortStart = cohortStart;
			acknowledgedCohortSize = cohortSize;
		}
	}
	if (result != RENDER_RESULT_OK)
		return sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "sink-return", draws.size(), submittedDrawCount, vertices.size(), indices.size() * sizeof(unsigned short), chunkOffset, cohortSize);
	return submittedDrawCount == draws.size() ? RENDER_RESULT_OK :
		sorted_diag::NoteFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__, "incomplete-acknowledgement", draws.size(), submittedDrawCount, chunkOffset, cohortSize);
}

} // namespace

static bool SameSortedTarget(const rts::render::RenderTargetBinding &a,
	const rts::render::RenderTargetBinding &b)
{
	return a.useBackBufferColor == b.useBackBufferColor &&
		a.useBackBufferDepth == b.useBackBufferDepth &&
		a.hasColor == b.hasColor && a.hasDepth == b.hasDepth &&
		a.color.resource == b.color.resource && a.color.mip == b.color.mip &&
		a.color.arraySlice == b.color.arraySlice &&
		a.depth.resource == b.depth.resource && a.depth.mip == b.depth.mip &&
		a.depth.arraySlice == b.depth.arraySlice;
}

static bool SameSortedPass(const rts::render::NativeSortedPass &a,
	const rts::render::NativeSortedPass &b)
{
	if (!a.captured || !b.captured)
		return a.captured == b.captured;
	return a.identity == b.identity && SameSortedTarget(a.target, b.target) &&
		a.viewport.x == b.viewport.x && a.viewport.y == b.viewport.y &&
		a.viewport.width == b.viewport.width && a.viewport.height == b.viewport.height &&
		a.viewport.minimumDepth == b.viewport.minimumDepth &&
		a.viewport.maximumDepth == b.viewport.maximumDepth;
}

namespace rts
{
namespace render
{

struct NativeSortingRenderer::Impl
{
	std::vector<SortedSubmission> submissions;
	GeometryCache geometryCache;
	FlushWorkspace workspace;
	std::vector<SortedTriangle> retryOrder;
	size_t nextInsertionOrder;
	size_t acknowledgedCohortStart;
	size_t acknowledgedCohortSize;
	size_t acknowledgedTriangleCount;
	bool flushing;
	ActiveSortedPass *activePass = nullptr;

	Impl() : submissions(), workspace(), nextInsertionOrder(1),
		acknowledgedCohortStart(0), acknowledgedCohortSize(0),
		acknowledgedTriangleCount(0), flushing(false) {}
};

NativeSortingRenderer::NativeSortingRenderer() : m_impl(new Impl())
{
}

NativeSortingRenderer::~NativeSortingRenderer()
{
	delete m_impl;
	m_impl = 0;
}

RenderResult NativeSortingRenderer::Queue(const LegacyLogicalState &state,
	const NativeDrawPacket &packet, const void *vertexData,
	size_t vertexBytes, const void *indexData, size_t indexBytes,
	const GameBoundingSphere *boundingSphere, const NativeSortedPass *pass,
	bool awaitMatchingBegin)
{
	return QueueInternal(state, packet, vertexData, vertexBytes, indexData, indexBytes,
		boundingSphere, pass, awaitMatchingBegin, 0);
}

RenderResult NativeSortingRenderer::Queue(const LegacyLogicalState &state,
	const NativeDrawPacket &packet, const void *vertexData,
	size_t vertexBytes, const void *indexData, size_t indexBytes,
	const GameBoundingSphere *boundingSphere, NativeSortedPass &&pass,
	bool awaitMatchingBegin)
{
	return QueueInternal(state, packet, vertexData, vertexBytes, indexData, indexBytes,
		boundingSphere, &pass, awaitMatchingBegin, &pass);
}

RenderResult NativeSortingRenderer::QueueInternal(const LegacyLogicalState &state,
	const NativeDrawPacket &packet, const void *vertexData,
	size_t vertexBytes, const void *indexData, size_t indexBytes,
	const GameBoundingSphere *boundingSphere, const NativeSortedPass *pass,
	bool awaitMatchingBegin, NativeSortedPass *ownedPass)
{
	size_t requiredVertexBytes = 0;
	size_t requiredIndexBytes = 0;
	if (m_impl == 0 || (awaitMatchingBegin && (pass == 0 || !pass->captured)) ||
		!ValidateSubmission(packet, vertexData, vertexBytes,
		indexData, indexBytes, boundingSphere, &requiredVertexBytes,
		&requiredIndexBytes))
		return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "queue-preflight", packet.vertexCount, packet.indexCount, vertexBytes, indexBytes, packet.vertexStride);

	try
	{
		SortedGeometry geometry;
		m_impl->geometryCache.Acquire(m_impl->submissions.size(),
			requiredVertexBytes, requiredIndexBytes, geometry);
		const unsigned char *first = static_cast<const unsigned char *>(vertexData);
		geometry.vertices.assign(first, first + requiredVertexBytes);
		// The source index view need not be aligned for unsigned short.
		geometry.indices.resize(packet.indexCount);
		memcpy(geometry.indices.data(), indexData, requiredIndexBytes);
		m_impl->submissions.emplace_back(state, packet, std::move(geometry),
			ownedPass == 0 ? pass : nullptr);
		SortedSubmission &submission = m_impl->submissions.back();
		submission.awaitingBegin = awaitMatchingBegin;
		if (boundingSphere != 0)
		{
			submission.sphere = *boundingSphere;
			// A zero-radius sphere is the legacy unsorted-node representation.
			submission.hasSphere = boundingSphere->radius > 0.0f;
		}
		submission.insertionOrder = m_impl->nextInsertionOrder++;
		if (m_impl->nextInsertionOrder == 0)
			m_impl->nextInsertionOrder = 1;
		// Transfer resource tickets only after all fallible capture allocations.
		if (ownedPass != 0)
			submission.pass = std::move(*ownedPass);
	}
	catch (const std::bad_alloc &)
	{
		return sorted_diag::NoteFailure(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__, "allocation-failed");
	}
	catch (...)
	{
		return sorted_diag::NoteFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__, "local-failed");
	}
	return RENDER_RESULT_OK;
}

void NativeSortingRenderer::ActivateMatchingPass(const RenderTargetBinding &target,
	NativeW3DSubmissionSequence identity)
{
	if (m_impl == 0 || m_impl->flushing)
		return;
	for (size_t index = 0; index < m_impl->submissions.size(); ++index)
	{
		SortedSubmission &submission = m_impl->submissions[index];
		if (submission.awaitingBegin && SameSortedTarget(submission.pass.target, target))
		{
			submission.pass.identity = identity;
			submission.awaitingBegin = false;
		}
	}
}

RenderResult NativeSortingRenderer::Flush(NativeSortedGeometrySink &sink,
	bool firstCohortOnly)
{
	rts::frame_timing::Scope sortingTiming(rts::frame_timing::RendererSorting);
	rts::producer_cpu::Scope cpu_sortingTiming(rts::producer_cpu::Sorting);
#if defined(RTS_NATIVE_SORTING_TESTS)
	g_nativeSortingLastFlushScratchAllocationCount = 0;
	g_nativeSortingLastFlushPreparedGrowthCount = 0;
	g_nativeSortingLastOffsetInitializations = 0;
	g_nativeSortingLastOffsetResets = 0;
	g_nativeSortingLastParallelBatches = 0;
#endif
	if (m_impl == 0 || m_impl->submissions.empty())
		return RENDER_RESULT_OK;
	if (m_impl->flushing)
		return sorted_diag::NoteFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__, "local-failed");
	FlushScope flushScope(m_impl->flushing);
	FlushWorkspaceScope workspaceScope(m_impl->workspace, m_impl->retryOrder,
		m_impl->acknowledgedTriangleCount);

nextCohort:
	const bool retryingAcknowledgedCohort =
		m_impl->acknowledgedCohortSize != 0;
	size_t cohortStart = m_impl->acknowledgedCohortStart;
	size_t cohortSize = m_impl->acknowledgedCohortSize;
	if (!retryingAcknowledgedCohort)
	{
		cohortStart = 0;
		while (cohortStart < m_impl->submissions.size() &&
			m_impl->submissions[cohortStart].awaitingBegin)
			++cohortStart;
		if (cohortStart == m_impl->submissions.size())
			return RENDER_RESULT_OK;
		cohortSize = 1;
		while (cohortStart + cohortSize < m_impl->submissions.size() &&
			!m_impl->submissions[cohortStart + cohortSize].awaitingBegin && SameSortedPass(
			m_impl->submissions[cohortStart].pass,
			m_impl->submissions[cohortStart + cohortSize].pass))
			++cohortSize;
	}
	try
	{
#if defined(RTS_NATIVE_SORTING_TESTS)
		if (g_nativeSortingPrimeWorkspaceTrim)
		{
			g_nativeSortingPrimeWorkspaceTrim = false;
			// Capacity only: leave queued geometry and vector sizes untouched.
			// This bounded byte arena alone exceeds the retained budget, so the
			// actual release sequence must visit both new metadata vectors before
			// it can release chunkVertices and reach the budget. Consume the flag
			// inside the existing exception boundary, with the scope already alive.
			m_impl->workspace.chunkVertices.reserve(static_cast<size_t>(
				MAX_RETAINED_FLUSH_WORKSPACE_BYTES) + 1);
			m_impl->workspace.preparationDescriptors.reserve(rts::SORTING_TRIANGLE_MAX_DESCRIPTORS);
			m_impl->workspace.preparationNodes.reserve(rts::SORTING_TRIANGLE_MAX_DESCRIPTORS);
		}
#endif
		std::vector<SortedTriangle> &triangles = m_impl->workspace.triangles;
		// A prefix count identifies the remaining triangles only in the original
		// order. Recomputing depth under different FP controls can reorder them.
		if (!retryingAcknowledgedCohort)
		{
			// SortingTriangleScratchLease is synchronously fenced by each kernel
			// call, so one workspace safely serves every sorted node and Flush.
			rts::SortingTriangleScratchLease scratch;
			rts::frame_timing::Scope nodeTiming(rts::frame_timing::RendererSortingNodeOrder);
			std::vector<SortedNode> &nodes = m_impl->workspace.nodes;
			std::vector<size_t> &positiveNodes = m_impl->workspace.positiveNodes;
			std::vector<size_t> &unsortedNodes = m_impl->workspace.unsortedNodes;
			nodes.reserve(cohortSize);
			for (size_t index = cohortStart; index < cohortStart + cohortSize; ++index)
			{
				const SortedSubmission &submission = m_impl->submissions[index];
				SortedNode node;
				node.submissionIndex = index;
				node.hasSphere = submission.hasSphere;
				node.insertionOrder = submission.insertionOrder;
				MultiplySortingMatrices(submission.state.constants.world,
					submission.state.constants.view, node.worldView);
				if (!IsFiniteMatrix(node.worldView))
					return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "node-world-view", index, cohortStart, cohortSize, m_impl->submissions.size());
				node.centerDepth = submission.hasSphere ? TransformDepth(
					node.worldView,
					submission.sphere.centerX, submission.sphere.centerY,
					submission.sphere.centerZ) : 0.0f;
				if (!IsFiniteFloat(node.centerDepth))
					return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "node-center-depth", index, cohortStart, cohortSize, m_impl->submissions.size());
				nodes.push_back(node);
				if (node.hasSphere)
					positiveNodes.push_back(nodes.size() - 1);
				else
					unsortedNodes.push_back(nodes.size() - 1);
			}

			// Preserve submission order for equal depths, matching the old insertion
			// rule while avoiding repeated vector shifts for every sphere node.
			std::stable_sort(positiveNodes.begin(), positiveNodes.end(),
				SortedNodeDepthDescending(nodes));

			// Match the legacy splice: all unsorted nodes are inserted before the
			// first sorted node whose transformed center is at or behind zero.
			size_t splice = positiveNodes.size();
			for (size_t index = 0; index < positiveNodes.size(); ++index)
			{
				if (nodes[positiveNodes[index]].centerDepth <= 0.0f)
				{
					splice = index;
					break;
				}
			}
			std::vector<size_t> &nodeOrder = m_impl->workspace.nodeOrder;
			nodeOrder.reserve(nodes.size());
			nodeOrder.insert(nodeOrder.end(), positiveNodes.begin(),
				positiveNodes.begin() + splice);
			nodeOrder.insert(nodeOrder.end(), unsortedNodes.begin(),
				unsortedNodes.end());
			nodeOrder.insert(nodeOrder.end(), positiveNodes.begin() + splice,
				positiveNodes.end());

			nodeTiming.finish();
			RenderResult prepareResult;
#if defined(RTS_NATIVE_SORTING_TESTS)
			if (g_nativeSortingFormerPreparationReference)
			{
				// This reference dispatch is the former per-node loop. It never
				// enters AppendPreparedTriangleBatches or its new identity mapping.
				prepareResult = RENDER_RESULT_OK;
				for (size_t order = 0; order < nodeOrder.size(); ++order)
				{
					const SortedNode &node = nodes[nodeOrder[order]];
					const size_t submissionIndex = node.submissionIndex;
					const SortedSubmission &submission = m_impl->submissions[submissionIndex];
					prepareResult = AppendFormerPreparedTriangles(submission, submissionIndex,
						node.worldView, scratch, m_impl->workspace.prepared, triangles);
					if (prepareResult != RENDER_RESULT_OK)
						break;
				}
			}
			else
#endif
				prepareResult = AppendPreparedTriangleBatches(
					m_impl->submissions, m_impl->workspace, scratch);
#if defined(RTS_NATIVE_SORTING_TESTS)
			g_nativeSortingLastFlushScratchAllocationCount = scratch.allocationCount();
#endif
			if (prepareResult != RENDER_RESULT_OK)
				return sorted_diag::NoteFailure(prepareResult, __FUNCTION__, __LINE__, "preparation-return");
			rts::frame_timing::Scope triangleTiming(rts::frame_timing::RendererSortingTriangleSort);
			if (!triangles.empty())
				Sort(triangles.data(), triangles.data() + triangles.size());

			triangleTiming.finish();
		}
		rts::frame_timing::Scope packingSetupTiming(rts::frame_timing::RendererSortingGeometryPack);
		rts::producer_cpu::Scope cpu_packingSetupTiming(rts::producer_cpu::SortingGeometryPack);
		std::vector<PackedSource> &packedSources = m_impl->workspace.packedSources;
		std::vector<size_t> &touchedSubmissionIndexes =
			m_impl->workspace.touchedSubmissionIndexes;
		packedSources.resize(cohortSize);
	#if defined(RTS_NATIVE_SORTING_TESTS)
		g_nativeSortingLastOffsetInitializations += cohortSize;
	#endif
		packingSetupTiming.finish();
		cpu_packingSetupTiming.finish();
		for (size_t chunkOffset = m_impl->acknowledgedTriangleCount;
			chunkOffset < triangles.size(); )
		{
			rts::frame_timing::Scope packingTiming(rts::frame_timing::RendererSortingGeometryPack);
			rts::producer_cpu::Scope cpu_packingTiming(rts::producer_cpu::SortingGeometryPack);
			std::vector<unsigned char> &chunkVertices =
				m_impl->workspace.chunkVertices;
			std::vector<unsigned short> &chunkIndices =
				m_impl->workspace.chunkIndices;
			std::vector<NativeSortedDraw> &draws = m_impl->workspace.draws;
			std::vector<DrawRun> &runs = m_impl->workspace.runs;
			chunkVertices.clear();
			chunkIndices.clear();
			draws.clear();
			m_impl->workspace.drawStates.clear();
			// A coalesced draw may span several submissions, so chunk ownership
			// cannot be recovered from DrawRun alone. Reset each packed source once.
			for (size_t touched = 0;
				touched < touchedSubmissionIndexes.size(); ++touched)
			{
				PackedSource &previous = packedSources[touchedSubmissionIndexes[touched]];
				previous.vertexOffset = std::numeric_limits<size_t>::max();
				previous.stateIndex = std::numeric_limits<size_t>::max();
			#if defined(RTS_NATIVE_SORTING_TESTS)
				++g_nativeSortingLastOffsetResets;
			#endif
			}
			touchedSubmissionIndexes.clear();
			runs.clear();
			const NativeDrawPacket *chunkPacket = 0;
			unsigned int chunkVertexCount = 0;
			const size_t maximumChunkEnd = std::min(triangles.size(),
				chunkOffset + static_cast<size_t>(
					MAX_SORTING_TRIANGLES_PER_CHUNK));
			chunkIndices.reserve((maximumChunkEnd - chunkOffset) * 3);
#if defined(RTS_NATIVE_SORTING_TESTS)
			if (g_nativeSortingFormerDrawReserveReference)
			{
				draws.reserve(maximumChunkEnd - chunkOffset);
				m_impl->workspace.drawStates.reserve(maximumChunkEnd - chunkOffset);
			}
#endif
			runs.reserve(maximumChunkEnd - chunkOffset);

			size_t local = 0;
			for (; chunkOffset + local < maximumChunkEnd; ++local)
			{
				const SortedTriangle &triangle = triangles[chunkOffset + local];
				const size_t submissionIndex = triangle.submissionIndex;
				if (submissionIndex < cohortStart || submissionIndex - cohortStart >= packedSources.size())
					return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "cohort-identity", submissionIndex, cohortStart, packedSources.size(), chunkOffset, local);
				const SortedSubmission &submission = m_impl->submissions[submissionIndex];
				const size_t relativeIndex = submissionIndex - cohortStart;
				PackedSource &source = packedSources[relativeIndex];
				if (source.vertexOffset == std::numeric_limits<size_t>::max())
				{
					if (chunkPacket != 0 &&
						!SameChunkGeometry(*chunkPacket, submission.packet))
						break;
					if (chunkPacket == 0)
						chunkPacket = &submission.packet;

					const size_t stride = submission.packet.vertexStride;
					if (stride == 0 || chunkVertices.size() % stride != 0)
						return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "chunk-stride", stride, chunkVertices.size(), submissionIndex, chunkOffset, local);
					if (submission.packet.vertexCount >
						MAX_SORTING_VERTEX_CAPACITY - chunkVertexCount)
					{
						if (local == 0)
							return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "first-source-capacity", submission.packet.vertexCount, chunkVertexCount, MAX_SORTING_VERTEX_CAPACITY, submissionIndex, chunkOffset);
						break;
					}
					source.vertexOffset = chunkVertices.size();
					source.vertexBase = chunkVertexCount;
					chunkVertices.insert(chunkVertices.end(),
						submission.vertices.begin(), submission.vertices.end());
					chunkVertexCount += submission.packet.vertexCount;
					touchedSubmissionIndexes.push_back(relativeIndex);
				}

				const size_t vertexOffset = source.vertexOffset;
				const unsigned int vertexBase = source.vertexBase;
				if (vertexBase + triangle.i > MAX_SORTING_INDEX_COUNT ||
					vertexBase + triangle.j > MAX_SORTING_INDEX_COUNT ||
					vertexBase + triangle.k > MAX_SORTING_INDEX_COUNT)
					return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "chunk-index-bounds", vertexBase, triangle.i, triangle.j, triangle.k, submissionIndex, chunkOffset);
				if (vertexOffset > std::numeric_limits<unsigned int>::max())
					return sorted_diag::NoteFailure(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__, "allocation-failed");

				// Every preceding triangle started or extended the last run.
				const bool sameSourceRun = !runs.empty() &&
					runs.back().lastSubmissionIndex == submissionIndex;
				bool sameBindingsRun = false;
				if (!runs.empty() && !sameSourceRun)
				{
					// A run keeps the binding state of its first source. Cache the
					// last reference run tested for this source across interleaved
					// triangles and chunks.
					const size_t firstSubmission = runs.back().firstSubmissionIndex;
					if (source.comparedSubmission != firstSubmission)
					{
						source.sameBindings = firstSubmission == submissionIndex ||
							SameSortedDrawBindings(m_impl->submissions[firstSubmission], submission);
						source.comparedSubmission = firstSubmission;
					}
					sameBindingsRun = source.sameBindings;
				}
				if (sameSourceRun || sameBindingsRun)
				{
					DrawRun &run = runs.back();
					if (sameBindingsRun && !run.chunkIndexed)
					{
						// Until the first cross-source merge, every packed index
						// in this run is relative to the same vertex base.
						const PackedSource &firstSource =
							packedSources[run.firstSubmissionIndex - cohortStart];
						const size_t firstIndex = run.firstTriangle * 3;
						const size_t endIndex = firstIndex + run.triangleCount * 3;
						for (size_t index = firstIndex; index < endIndex; ++index)
							chunkIndices[index] = static_cast<unsigned short>(
								firstSource.vertexBase + chunkIndices[index]);

						run.vertexOffset = 0;
						run.vertexCount += firstSource.vertexBase;
						run.chunkIndexed = true;
					}

					if (run.chunkIndexed)
					{
						const size_t vertexEnd = vertexBase +
							submission.packet.vertexCount;
						if (vertexEnd > MAX_SORTING_VERTEX_CAPACITY ||
							vertexEnd > std::numeric_limits<unsigned int>::max())
							return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "merged-vertex-capacity", vertexEnd, MAX_SORTING_VERTEX_CAPACITY, submissionIndex, chunkOffset, local);
						chunkIndices.push_back(static_cast<unsigned short>(
							vertexBase + triangle.i));
						chunkIndices.push_back(static_cast<unsigned short>(
							vertexBase + triangle.j));
						chunkIndices.push_back(static_cast<unsigned short>(
							vertexBase + triangle.k));
						run.vertexCount = std::max(
							run.vertexCount,
							static_cast<unsigned int>(vertexEnd));
					}
					else
					{
						// Each draw binds this source's byte offset, so indices stay local.
						chunkIndices.push_back(triangle.i);
						chunkIndices.push_back(triangle.j);
						chunkIndices.push_back(triangle.k);
					}
					++run.triangleCount;
					run.lastSubmissionIndex = submissionIndex;
				}
				else
				{
					chunkIndices.push_back(triangle.i);
					chunkIndices.push_back(triangle.j);
					chunkIndices.push_back(triangle.k);
					runs.emplace_back();
					DrawRun &run = runs.back();
					run.firstSubmissionIndex = run.lastSubmissionIndex = submissionIndex;
					run.firstTriangle = local;
					run.triangleCount = 1;
					run.vertexOffset = static_cast<unsigned int>(vertexOffset);
					run.vertexCount = submission.packet.vertexCount;
				}
			}

			if (local == 0)
				return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "empty-chunk-progress", chunkOffset, triangles.size(), maximumChunkEnd, chunkVertices.size(), chunkIndices.size());
			MaterializeDraws(m_impl->workspace, m_impl->submissions, cohortStart);
			packingTiming.finish();
			cpu_packingTiming.finish();
			ActiveSortedPass activePass(m_impl->submissions, cohortStart,
				m_impl->activePass);
			const RenderResult result = SubmitChunk(sink, draws, runs, chunkOffset,
				activePass.pass, cohortStart, cohortSize,
				m_impl->acknowledgedCohortStart, m_impl->acknowledgedCohortSize,
				m_impl->acknowledgedTriangleCount, chunkVertices, chunkIndices);
			if (!activePass.discarded.empty())
			{
				// Acknowledgements from a discarded batch cannot apply to
				// submissions queued after the sink called Clear.
				m_impl->acknowledgedCohortStart = m_impl->acknowledgedCohortSize = 0;
				m_impl->acknowledgedTriangleCount = 0;
				return result;
			}
			if (result != RENDER_RESULT_OK)
				return sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "chunk-return");
			chunkOffset += local;
		}
	}
	catch (const std::bad_alloc &)
	{
		return sorted_diag::NoteFailure(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__, "allocation-failed");
	}
	catch (...)
	{
		return sorted_diag::NoteFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__, "local-failed");
	}

	// Reaching this point means every chunk was fully acknowledged. Failures
	// return above with their unacknowledged triangles retained for retry, so
	// scanning every acknowledgement byte again here is unnecessary.
	m_impl->geometryCache.Retire(m_impl->submissions, cohortStart, cohortSize);
	m_impl->submissions.erase(m_impl->submissions.begin() + cohortStart,
		m_impl->submissions.begin() + cohortStart + cohortSize);
	m_impl->acknowledgedCohortStart = m_impl->acknowledgedCohortSize = 0;
	m_impl->acknowledgedTriangleCount = 0;
	if (!m_impl->submissions.empty())
	{
		// Rare retry-only tail: preserve admission, but never interleave new
		// work with a prefix already emitted from the acknowledged cohort.
		m_impl->workspace.Clear();
		if (firstCohortOnly)
			return RENDER_RESULT_OK;
		goto nextCohort;
	}
	return RENDER_RESULT_OK;
}

void NativeSortingRenderer::Clear()
{
	if (m_impl != 0)
	{
		// During a sink callback the scope holds the order in workspace.
		// Resetting the prefix below prevents that discarded order escaping.
		if (!m_impl->retryOrder.empty())
			std::vector<SortedTriangle>().swap(m_impl->retryOrder);
		m_impl->geometryCache.Retire(m_impl->submissions, 0, m_impl->submissions.size());
		if (m_impl->activePass != nullptr && m_impl->activePass->discarded.empty())
			m_impl->activePass->discarded.swap(m_impl->submissions);
		else
			m_impl->submissions.clear();
		m_impl->acknowledgedCohortStart = m_impl->acknowledgedCohortSize = 0;
		m_impl->acknowledgedTriangleCount = 0;
	}
}

bool NativeSortingRenderer::Empty() const
{
	return m_impl == 0 || m_impl->submissions.empty();
}

}
}

#if defined(RTS_NATIVE_SORTING_TESTS)
void NativeSortingRendererTestResetGeometryHits()
{
	g_nativeSortingGeometryHits = 0;
}

unsigned int NativeSortingRendererTestGeometryHits()
{
	return g_nativeSortingGeometryHits;
}

unsigned long long NativeSortingRendererTestGeometryBytes()
{
	return g_nativeSortingGeometryBytes;
}

void NativeSortingRendererTestUseFormerDrawReserveReference(bool enabled)
{
	g_nativeSortingFormerDrawReserveReference = enabled;
}

unsigned long long NativeSortingRendererTestLastPreTrimDrawBytes()
{
	return g_nativeSortingPreTrimDrawBytes;
}

unsigned long long NativeSortingRendererTestLastPostTrimDrawBytes()
{
	return g_nativeSortingPostTrimDrawBytes;
}

void NativeSortingRendererTestPrimeWorkspaceTrimOnNextFlush()
{
	g_nativeSortingPrimeWorkspaceTrim = true;
}

unsigned long long NativeSortingRendererTestLastPreTrimCapacityBytes()
{
	return g_nativeSortingPreTrimCapacityBytes;
}

unsigned long long NativeSortingRendererTestLastIndependentPreTrimCapacityBytes()
{
	return g_nativeSortingIndependentPreTrimCapacityBytes;
}

unsigned long long NativeSortingRendererTestLastPreTrimDescriptorBytes()
{
	return g_nativeSortingPreTrimDescriptorBytes;
}

unsigned long long NativeSortingRendererTestLastPreTrimNodeMapBytes()
{
	return g_nativeSortingPreTrimNodeMapBytes;
}

unsigned long long NativeSortingRendererTestLastPostTrimDescriptorBytes()
{
	return g_nativeSortingPostTrimDescriptorBytes;
}

unsigned long long NativeSortingRendererTestLastPostTrimNodeMapBytes()
{
	return g_nativeSortingPostTrimNodeMapBytes;
}

void NativeSortingRendererTestUseFormerPreparationReference(bool enabled)
{
	g_nativeSortingFormerPreparationReference = enabled;
}

unsigned int NativeSortingRendererTestLastParallelBatches()
{
	return g_nativeSortingLastParallelBatches;
}

unsigned long long NativeSortingRendererTestLastOffsetInitializations()
{
	return g_nativeSortingLastOffsetInitializations;
}

unsigned long long NativeSortingRendererTestLastOffsetResets()
{
	return g_nativeSortingLastOffsetResets;
}

unsigned int NativeSortingRendererTestLastFlushScratchAllocationCount()
{
	return g_nativeSortingLastFlushScratchAllocationCount;
}

unsigned int NativeSortingRendererTestLastFlushPreparedGrowthCount()
{
	return g_nativeSortingLastFlushPreparedGrowthCount;
}

unsigned long long NativeSortingRendererTestLastRetryOrderBytes()
{
	return g_nativeSortingLastRetryOrderBytes;
}

unsigned long long NativeSortingRendererTestLastFlushWorkspaceCapacityBytes()
{
	return g_nativeSortingLastFlushWorkspaceCapacityBytes;
}

bool NativeSortingRendererTestRetireAllComplete()
{
	std::vector<FormerRetirementSubmission> submissions(3);
	for (size_t index = 0; index < submissions.size(); ++index)
		submissions[index].submittedTriangles.assign(3, 1);
	RetireCompletedSubmissions(submissions);
	return submissions.empty();
}

bool NativeSortingRendererTestRetireMixedPending()
{
	std::vector<FormerRetirementSubmission> submissions(5);
	for (size_t index = 0; index < submissions.size(); ++index)
	{
		submissions[index].insertionOrder = (index + 1) * 10;
		submissions[index].state.pipeline.shaderBits =
			static_cast<unsigned int>((index + 1) * 100);
		submissions[index].vertices.push_back(
			static_cast<unsigned char>(index + 1));
		submissions[index].indices.push_back(
			static_cast<unsigned short>(index + 11));
	}
	submissions[0].submittedTriangles.assign(2, 1);
	submissions[1].submittedTriangles.push_back(1);
	submissions[1].submittedTriangles.push_back(0);
	submissions[2].submittedTriangles.assign(1, 1);
	submissions[3].submittedTriangles.push_back(0);
	submissions[3].submittedTriangles.push_back(1);
	submissions[4].submittedTriangles.assign(2, 1);

	RetireCompletedSubmissions(submissions);
	if (submissions.size() != 2)
		return false;
	return submissions[0].insertionOrder == 20 &&
		submissions[0].state.pipeline.shaderBits == 200 &&
		submissions[0].submittedTriangles.size() == 2 &&
		submissions[0].submittedTriangles[0] == 1 &&
		submissions[0].submittedTriangles[1] == 0 &&
		submissions[0].vertices.size() == 1 &&
		submissions[0].vertices[0] == 2 &&
		submissions[0].indices.size() == 1 &&
		submissions[0].indices[0] == 12 &&
		submissions[1].insertionOrder == 40 &&
		submissions[1].state.pipeline.shaderBits == 400 &&
		submissions[1].submittedTriangles.size() == 2 &&
		submissions[1].submittedTriangles[0] == 0 &&
		submissions[1].submittedTriangles[1] == 1 &&
		submissions[1].vertices.size() == 1 &&
		submissions[1].vertices[0] == 4 &&
		submissions[1].indices.size() == 1 &&
		submissions[1].indices[0] == 14;
}
#endif
