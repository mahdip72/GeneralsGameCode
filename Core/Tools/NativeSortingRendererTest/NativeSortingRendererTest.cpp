/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "Utility/CppMacros.h"
#include "nativew3dsorting.h"
#include "NativePointKeys.h"
#include "Renderer/DeferredSortedSprites.h"
#include "../../Libraries/Source/Renderer/DeferredSpritePack.h"
#include "nativesorteddiagnostics.h"
#include "Lib/JobSystem.h"

#include <stdio.h>
#include <stddef.h>
#include <string.h>
#include <algorithm>
#include <functional>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>
#include <string>
#include <limits>
#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#endif

bool NativeSortingRendererTestCompactOrder(const float *depths, unsigned count);
void NativeSortingRendererTestSetCompact(int mode);
void NativeSortingRendererTestSetDefer(int mode);
void NativeSortingRendererTestSetStreakStream(bool enabled);
unsigned NativeSortingRendererTestBindingAliases();
void NativeSortingRendererTestSetIntern(bool enabled);
unsigned NativeSortingRendererTestCompactBlocks();
bool NativeSortingRendererTestCompactPair(const float *z);
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
void NativeSortingRendererTestSetQuadSubmit(bool enabled);
unsigned NativeSortingRendererTestFoldedNodes();
unsigned NativeSortingRendererTestExpandedNodes();
unsigned NativeSortingRendererTestCornerTriangles();
bool NativeSortingRendererTestCornerDepths(const float *z, unsigned quads);
bool NativeSortingRendererTestCornerOverlap(bool fromIndex);
#endif
void NativeSortingRendererTestSetDirect(int mode);
unsigned NativeSortingRendererTestCompactCohorts();
void NativeSortingRendererTestSetPack(int mode);
unsigned NativeSortingRendererTestPackedCohorts();
void NativeSortingRendererTestSetStream(int mode);
unsigned NativeSortingRendererTestStreamBatches();
unsigned NativeSortingRendererTestAlternateMatrixHits();
unsigned NativeSortingRendererTestStreamFallbacks();
void NativeSortingRendererTestSetCohort(int mode);
unsigned int NativeSortingRendererTestPartitionJobs();
void NativeSortingRendererTestResetStateCounts();
unsigned int NativeSortingRendererTestStateHits();
unsigned int NativeSortingRendererTestBillboardHits();
unsigned int NativeSortingRendererTestStateAllocations();
void NativeSortingRendererTestResetQuads(bool disable);
unsigned int NativeSortingRendererTestQuadCaptures();
unsigned int NativeSortingRendererTestQuadAllocations();
void NativeSortingRendererTestResetGeometryHits();
unsigned int NativeSortingRendererTestGeometryHits();
unsigned long long NativeSortingRendererTestGeometryBytes();
bool NativeSortingRendererTestRetireAllComplete();
bool NativeSortingRendererTestRetireMixedPending();
unsigned int NativeSortingRendererTestLastFlushScratchAllocationCount();
void NativeSortingRendererTestUseFormerPreparationReference(bool enabled);
unsigned int NativeSortingRendererTestLastParallelBatches();
unsigned int NativeSortingRendererTestLastSerialDepthBatches();
unsigned int NativeSortingRendererTestLastFlushPreparedGrowthCount();
unsigned long long NativeSortingRendererTestLastFlushWorkspaceCapacityBytes();
unsigned long long NativeSortingRendererTestLastRetryOrderBytes();
unsigned long long NativeSortingRendererTestLastOffsetInitializations();
unsigned long long NativeSortingRendererTestLastOffsetResets();
void NativeSortingRendererTestPrimeWorkspaceTrimOnNextFlush();
void NativeSortingRendererTestUseFormerDrawReserveReference(bool enabled);
unsigned long long NativeSortingRendererTestLastPreTrimDrawBytes();
unsigned long long NativeSortingRendererTestLastPostTrimDrawBytes();
unsigned long long NativeSortingRendererTestLastPreTrimCapacityBytes();
unsigned long long NativeSortingRendererTestLastIndependentPreTrimCapacityBytes();
unsigned long long NativeSortingRendererTestLastPreTrimDescriptorBytes();
unsigned long long NativeSortingRendererTestLastPreTrimNodeMapBytes();
unsigned long long NativeSortingRendererTestLastPostTrimDescriptorBytes();
unsigned long long NativeSortingRendererTestLastPostTrimNodeMapBytes();

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
namespace rts { namespace render {
class NativeW3DRecoveryTestAccess
{
public:
	// The CPU fixture supplies the earlier owning pass after the simulated
	// pin and revision checks. All image validation and capture are live.
	static RenderResult QueueStreak(NativeSortingRenderer &renderer, size_t owner,
		const LegacyLogicalState &state, const NativeDrawPacket &packet, const void *vertices,
		size_t vertexBytes, const void *indices, size_t indexBytes, const GameBoundingSphere &sphere)
	{
		return renderer.QueueInternal(state, packet, vertices, vertexBytes, indices, indexBytes,
			&sphere, nullptr, false, nullptr, owner);
	}
};
} }
#endif

namespace
{

using namespace rts::render;

unsigned int failures = 0;

#define CHECK(condition) do { if (!(condition)) { ++failures; \
	fprintf(stderr, "line %u: %s\n", static_cast<unsigned>(__LINE__), \
		#condition); } } while (0)

struct TestVertex
{
	float x;
	float y;
	float z;
	unsigned int color;
};

struct TestVertexWide
{
	float x;
	float y;
	float z;
	unsigned int color;
	float u;
	float v;
};

bool SameBatchGeometry(const NativeDrawPacket &left,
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

using CapturedCull = std::pair<RenderCullMode, bool>;

struct CapturedBatch
{
	CapturedBatch() : acceptedDrawCount(0) {}

	std::vector<unsigned int> states;
	std::vector<CapturedCull> culls;
	std::vector<unsigned int> indexCounts;
	std::vector<unsigned int> startIndices;
	std::vector<unsigned int> vertexOffsets;
	std::vector<unsigned int> vertexCounts;
	std::vector<unsigned int> vertexStrides;
	std::vector<unsigned short> indices;
	std::vector<unsigned char> vertices;
	unsigned int acceptedDrawCount;
};

struct CapturedDraw
{
	unsigned int state;
	CapturedCull cull;
	std::vector<unsigned short> indices;
	std::vector<unsigned char> referencedVertices;
};

class RecordingSink : public NativeSortedGeometrySink
{
public:
	RecordingSink() : calls(0), failCall(0), acceptedOnFailure(0),
		requireHomogeneous(false), batches() {}

	virtual RenderResult SubmitNativeSortedBatch(
		const NativeSortedDraw *draws, unsigned int drawCount,
		const void *vertexData, size_t vertexBytes,
		const void *indexData, size_t indexBytes,
		unsigned int *submittedDrawCount)
	{
		++calls;
		if (submittedDrawCount == 0 || draws == 0 || drawCount == 0 ||
			vertexData == 0 || vertexBytes == 0 || indexData == 0 ||
			indexBytes % sizeof(unsigned short) != 0)
			return RENDER_RESULT_INVALID_ARGUMENT;
		CapturedBatch batch;
		for (unsigned int index = 0; index < drawCount; ++index)
		{
			batch.states.push_back(draws[index].state.pipeline.shaderBits);
			const auto &raster = draws[index].state.pipeline.rasterizer;
			batch.culls.emplace_back(raster.cullMode, raster.frontCounterClockwise);
			batch.indexCounts.push_back(draws[index].packet.indexCount);
			batch.startIndices.push_back(draws[index].packet.startIndex);
			batch.vertexOffsets.push_back(draws[index].packet.vertexOffset);
			batch.vertexCounts.push_back(draws[index].packet.vertexCount);
			batch.vertexStrides.push_back(draws[index].packet.vertexStride);
		}
		const unsigned char *sourceVertices =
			static_cast<const unsigned char *>(vertexData);
		batch.vertices.assign(sourceVertices, sourceVertices + vertexBytes);
		const unsigned short *sourceIndices =
			static_cast<const unsigned short *>(indexData);
		batch.indices.assign(sourceIndices,
			sourceIndices + indexBytes / sizeof(unsigned short));
		if (requireHomogeneous)
		{
			for (unsigned int index = 1; index < drawCount; ++index)
			{
				if (!SameBatchGeometry(draws[0].packet, draws[index].packet))
				{
					batches.push_back(batch);
					*submittedDrawCount = 0;
					return RENDER_RESULT_INVALID_ARGUMENT;
				}
			}
		}
		const bool fail = failCall != 0 && calls == failCall;
		batch.acceptedDrawCount = fail && acceptedOnFailure < drawCount ?
			acceptedOnFailure : drawCount;
		batches.push_back(batch);
		*submittedDrawCount = batch.acceptedDrawCount;
		return fail ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
	}

	unsigned int calls;
	unsigned int failCall;
	unsigned int acceptedOnFailure;
	bool requireHomogeneous;
	std::vector<CapturedBatch> batches;
};

class PassRecordingSink : public RecordingSink
{
public:
	std::vector<NativeW3DSubmissionSequence> passIdentities;
	std::vector<GpuHandle> targets;
	std::vector<RenderViewport> viewports;
	RenderResult SubmitNativeSortedPassBatch(const NativeSortedPass &pass,
		const NativeSortedDraw *draws, unsigned int drawCount,
		const void *vertices, size_t vertexBytes, const void *indices,
		size_t indexBytes, unsigned int *accepted) override
	{
		passIdentities.push_back(pass.identity);
		targets.push_back(pass.target.color.resource);
		viewports.push_back(pass.viewport);
		return SubmitNativeSortedBatch(draws, drawCount, vertices, vertexBytes,
			indices, indexBytes, accepted);
	}
};

bool CaptureAcceptedDrawStream(const RecordingSink &sink,
	std::vector<CapturedDraw> &draws)
{
	draws.clear();
	for (size_t batchIndex = 0; batchIndex < sink.batches.size(); ++batchIndex)
	{
		const CapturedBatch &batch = sink.batches[batchIndex];
		if (batch.acceptedDrawCount > batch.states.size() ||
			batch.states.size() != batch.culls.size() ||
			batch.states.size() != batch.indexCounts.size() ||
			batch.states.size() != batch.startIndices.size() ||
			batch.states.size() != batch.vertexOffsets.size() ||
			batch.states.size() != batch.vertexCounts.size() ||
			batch.states.size() != batch.vertexStrides.size())
			return false;

		for (unsigned int drawIndex = 0;
			drawIndex < batch.acceptedDrawCount; ++drawIndex)
		{
			const unsigned int startIndex = batch.startIndices[drawIndex];
			const unsigned int indexCount = batch.indexCounts[drawIndex];
			const unsigned int vertexOffset = batch.vertexOffsets[drawIndex];
			const unsigned int vertexCount = batch.vertexCounts[drawIndex];
			const unsigned int stride = batch.vertexStrides[drawIndex];
			if (stride == 0 || vertexOffset > batch.vertices.size() ||
				vertexCount > (batch.vertices.size() - vertexOffset) / stride ||
				startIndex > batch.indices.size() ||
				indexCount > batch.indices.size() - startIndex)
				return false;

			CapturedDraw captured;
			captured.state = batch.states[drawIndex];
			captured.cull = batch.culls[drawIndex];
			for (unsigned int index = 0; index < indexCount; ++index)
			{
				const unsigned short vertexIndex =
					batch.indices[startIndex + index];
				if (vertexIndex >= vertexCount)
					return false;
				const size_t vertexByteOffset = static_cast<size_t>(vertexOffset) +
					static_cast<size_t>(vertexIndex) * stride;
				if (vertexByteOffset > batch.vertices.size() ||
					stride > batch.vertices.size() - vertexByteOffset)
					return false;
				captured.indices.push_back(vertexIndex);
				captured.referencedVertices.insert(
					captured.referencedVertices.end(),
					batch.vertices.begin() + vertexByteOffset,
					batch.vertices.begin() + vertexByteOffset + stride);
			}
			draws.push_back(captured);
		}
	}
	return true;
}

void TestCapturedDrawRejectsIndexOutsideDeclaredVertexRange()
{
	RecordingSink sink;
	CapturedBatch batch;
	batch.states.push_back(1);
	batch.culls.emplace_back(RENDER_CULL_NONE, false);
	batch.indexCounts.push_back(3);
	batch.startIndices.push_back(0);
	batch.vertexOffsets.push_back(0);
	batch.vertexCounts.push_back(2);
	batch.vertexStrides.push_back(sizeof(TestVertex));
	batch.indices.push_back(0);
	batch.indices.push_back(1);
	batch.indices.push_back(2);
	batch.vertices.resize(3 * sizeof(TestVertex));
	batch.acceptedDrawCount = 1;
	sink.batches.push_back(batch);

	std::vector<CapturedDraw> draws;
	CHECK(!CaptureAcceptedDrawStream(sink, draws));
}

bool SameAcceptedDrawStream(const std::vector<CapturedDraw> &left,
	const std::vector<CapturedDraw> &right)
{
	if (left.size() != right.size())
		return false;
	for (size_t index = 0; index < left.size(); ++index)
	{
		if (left[index].state != right[index].state || left[index].cull != right[index].cull ||
			left[index].referencedVertices != right[index].referencedVertices)
			return false;
	}
	return true;
}

// Different local index encodings are equivalent when they resolve to the
// same ordered corner bytes in the packed batch.
bool SameAcceptedTriangleVertexStream(const std::vector<CapturedDraw> &left,
	const std::vector<CapturedDraw> &right)
{
	if (left.size() != right.size())
		return false;
	for (size_t index = 0; index < left.size(); ++index)
	{
		if (left[index].referencedVertices != right[index].referencedVertices)
			return false;
	}
	return true;
}

bool SameCapturedBatchBytes(const CapturedBatch &left,
	const CapturedBatch &right)
{
	return left.states == right.states && left.culls == right.culls &&
		left.indexCounts == right.indexCounts &&
		left.startIndices == right.startIndices &&
		left.vertexOffsets == right.vertexOffsets &&
		left.vertexCounts == right.vertexCounts &&
		left.vertexStrides == right.vertexStrides &&
		left.indices == right.indices && left.vertices == right.vertices &&
		left.acceptedDrawCount == right.acceptedDrawCount;
}

NativeDrawPacket MakePacket(unsigned int vertexCount, unsigned int indexCount)
{
	NativeDrawPacket packet;
	packet.vertexStride = sizeof(TestVertex);
	packet.vertexOffset = 0;
	packet.indexOffset = 0;
	packet.indexFormat = RENDER_FORMAT_R16_UINT;
	packet.vertexFormat = RENDER_VERTEX_POSITION3_COLOR;
	packet.vertexLayout.stride = sizeof(TestVertex);
	packet.vertexLayout.elementCount = 2;
	packet.vertexLayout.preTransformed = false;
	packet.vertexLayout.elements[0].semantic = RENDER_VERTEX_SEMANTIC_POSITION;
	packet.vertexLayout.elements[0].semanticIndex = 0;
	packet.vertexLayout.elements[0].format = RENDER_VERTEX_DATA_FLOAT3;
	packet.vertexLayout.elements[0].byteOffset = 0;
	packet.vertexLayout.elements[1].semantic = RENDER_VERTEX_SEMANTIC_DIFFUSE;
	packet.vertexLayout.elements[1].semanticIndex = 0;
	packet.vertexLayout.elements[1].format = RENDER_VERTEX_DATA_COLOR_BGRA8;
	packet.vertexLayout.elements[1].byteOffset = sizeof(float) * 3;
	packet.topology = RENDER_PRIMITIVE_TRIANGLE_LIST;
	packet.texturePresenceMask = 0;
	packet.vertexCount = vertexCount;
	packet.startVertex = 0;
	packet.indexCount = indexCount;
	packet.startIndex = 0;
	packet.minimumVertexIndex = 0;
	packet.baseVertex = 0;
	packet.indexed = true;
	return packet;
}

void MakeVertices(std::vector<TestVertex> &vertices,
	const std::vector<float> &depths)
{
	vertices.resize(depths.size());
	for (size_t index = 0; index < vertices.size(); ++index)
	{
		vertices[index].x = 0.0f;
		vertices[index].y = 0.0f;
		vertices[index].z = depths[index];
		vertices[index].color = 0xffffffffU;
	}
}

void QueueOne(NativeSortingRenderer &renderer, unsigned int shaderBits,
	const std::vector<TestVertex> &vertices,
	const std::vector<unsigned short> &indices,
	const GameBoundingSphere *sphere)
{
	LegacyLogicalState state;
	state.pipeline.shaderBits = shaderBits;
	NativeDrawPacket packet = MakePacket(static_cast<unsigned int>(
		vertices.size()), static_cast<unsigned int>(indices.size()));
	CHECK(renderer.Queue(state, packet, vertices.data(),
		vertices.size() * sizeof(TestVertex), indices.data(),
		indices.size() * sizeof(unsigned short), sphere) == RENDER_RESULT_OK);
}

void QueueMixedSizeScratchReuseFixture(NativeSortingRenderer &renderer)
{
	const float depths[][5] = {
		{7.0f, 1.0f, 11.0f, 4.0f, 2.0f},
		{3.0f, 8.0f, 0.0f, 0.0f, 0.0f},
		{-1.0f, 0.0f, 0.0f, 0.0f, 0.0f}
	};
	const unsigned int triangleCounts[] = {5, 2, 1};
	const unsigned int shaderBits[] = {101, 202, 303};
	const unsigned int colorBases[] = {
		0x10000000U, 0x20000000U, 0x30000000U
	};
	for (unsigned int node = 0; node < 3; ++node)
	{
		std::vector<TestVertex> vertices(triangleCounts[node] * 3);
		std::vector<unsigned short> indices(triangleCounts[node] * 3);
		for (unsigned int triangle = 0;
			triangle < triangleCounts[node]; ++triangle)
		{
			for (unsigned int corner = 0; corner < 3; ++corner)
			{
				TestVertex &vertex = vertices[triangle * 3 + corner];
				vertex.x = static_cast<float>(corner);
				vertex.y = static_cast<float>(node);
				vertex.z = depths[node][triangle];
				vertex.color = colorBases[node] + triangle;
				indices[triangle * 3 + corner] = static_cast<unsigned short>(
					triangle * 3 + corner);
			}
		}
		QueueOne(renderer, shaderBits[node], vertices, indices, 0);
	}
}

void TestImmutableDrawStateLifetime()
{
	class StateSink : public RecordingSink
	{
	public:
		RenderResult SubmitNativeSortedBatch(const NativeSortedDraw *draws,
			unsigned int count, const void *vertices, size_t vertexBytes, const void *indices,
			size_t indexBytes, unsigned int *accepted) override
		{
			CHECK(count == 6);
			if (draws && count == 6)
			{
				// One captured source is interleaved with two others after sort.
				// The three recurring runs share state but retain different ranges.
				CHECK(&draws[1].state == &draws[3].state &&
					&draws[1].state == &draws[5].state &&
					&draws[2].state == &draws[4].state &&
					&draws[0].state != &draws[1].state &&
					&draws[1].state != &draws[2].state);
				CHECK(draws[1].packet.startIndex != draws[3].packet.startIndex &&
					draws[1].packet.indexCount != draws[5].packet.indexCount);
			}
			return RecordingSink::SubmitNativeSortedBatch(draws, count, vertices,
				vertexBytes, indices, indexBytes, accepted);
		}
	};
	NativeSortingRenderer renderer;
	StateSink sink;
	for (unsigned int round = 0; round < 2; ++round)
	{
		QueueMixedSizeScratchReuseFixture(renderer);
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
	}
	CHECK(sink.calls == 2);
}

void CheckMixedSizeScratchReuseStream(
	const std::vector<CapturedDraw> &draws)
{
	const unsigned int expectedStates[] = {303, 101, 202, 101, 202, 101};
	const unsigned int expectedTrianglesPerDraw[] = {1, 2, 1, 2, 1, 1};
	const unsigned int expectedColors[] = {
		0x30000000U, 0x10000001U, 0x10000004U, 0x20000000U,
		0x10000003U, 0x10000000U, 0x20000001U, 0x10000002U
	};
	const float expectedDepths[] = {-1.0f, 1.0f, 2.0f, 3.0f,
		4.0f, 7.0f, 8.0f, 11.0f};
	const size_t expectedDrawCount =
		sizeof(expectedStates) / sizeof(expectedStates[0]);
	CHECK(draws.size() == expectedDrawCount);
	if (draws.size() != expectedDrawCount)
		return;
	size_t triangleOffset = 0;
	for (size_t index = 0; index < draws.size(); ++index)
	{
		CHECK(draws[index].state == expectedStates[index]);
		const size_t triangleCount = expectedTrianglesPerDraw[index];
		CHECK(draws[index].indices.size() == triangleCount * 3);
		CHECK(draws[index].referencedVertices.size() ==
			triangleCount * 3 * sizeof(TestVertex));
		if (draws[index].referencedVertices.size() ==
			triangleCount * 3 * sizeof(TestVertex))
		{
			for (size_t triangle = 0; triangle < triangleCount; ++triangle)
			{
				TestVertex firstVertex;
				const size_t vertexOffset = triangle * 3 * sizeof(TestVertex);
				memcpy(&firstVertex,
					draws[index].referencedVertices.data() + vertexOffset,
					sizeof(firstVertex));
				CHECK(firstVertex.color == expectedColors[triangleOffset]);
				CHECK(firstVertex.z == expectedDepths[triangleOffset]);
				++triangleOffset;
			}
		}
	}
	CHECK(triangleOffset == sizeof(expectedColors) / sizeof(expectedColors[0]));
}

void QueueStableNodeOrderFixture(NativeSortingRenderer &renderer)
{
	std::vector<TestVertex> vertices;
	// Equal triangle depths keep the later small-range triangle sort stable, so
	// the recorded sequence exposes the node-ordering result directly.
	MakeVertices(vertices, std::vector<float>(3, 0.0f));
	const unsigned short sourceIndices[] = {0, 1, 2};
	const std::vector<unsigned short> indices(sourceIndices,
		sourceIndices + 3);
	GameBoundingSphere depthOne(0.0f, 0.0f, 1.0f, 1.0f);
	GameBoundingSphere depthThreeFirst(0.0f, 0.0f, 3.0f, 1.0f);
	GameBoundingSphere depthThreeSecond(0.0f, 0.0f, 3.0f, 1.0f);
	GameBoundingSphere positiveZero(0.0f, 0.0f, 0.0f, 1.0f);
	GameBoundingSphere negativeZero(0.0f, 0.0f, -0.0f, 1.0f);
	GameBoundingSphere negativeDepth(0.0f, 0.0f, -2.0f, 1.0f);

	QueueOne(renderer, 101, vertices, indices, &depthOne);
	QueueOne(renderer, 202, vertices, indices, &depthThreeFirst);
	QueueOne(renderer, 303, vertices, indices, &depthThreeSecond);
	QueueOne(renderer, 404, vertices, indices, 0);
	QueueOne(renderer, 505, vertices, indices, &positiveZero);
	QueueOne(renderer, 606, vertices, indices, &negativeZero);
	QueueOne(renderer, 707, vertices, indices, &negativeDepth);
}

void CheckStableNodeOrder(const std::vector<CapturedDraw> &draws)
{
	const unsigned int expected[] = {202, 303, 101, 404, 505, 606, 707};
	CHECK(draws.size() == sizeof(expected) / sizeof(expected[0]));
	if (draws.size() == sizeof(expected) / sizeof(expected[0]))
	{
		for (size_t index = 0; index < draws.size(); ++index)
			CHECK(draws[index].state == expected[index]);
	}
}

void TestNodeOrderingAndFlushBoundary()
{
	NativeSortingRenderer renderer;
	RecordingSink sink;
	std::vector<TestVertex> vertices;
	std::vector<unsigned short> indices(3);
	indices[0] = 0;
	indices[1] = 1;
	indices[2] = 2;
	MakeVertices(vertices, std::vector<float>(3, 0.0f));

	GameBoundingSphere front(0.0f, 0.0f, 2.0f, 1.0f);
	GameBoundingSphere behind(0.0f, 0.0f, -1.0f, 1.0f);
	QueueOne(renderer, 10, vertices, indices, &front);
	QueueOne(renderer, 20, vertices, indices, 0);
	QueueOne(renderer, 30, vertices, indices, &behind);
	CHECK(sink.calls == 0);
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.calls == 1);
	CHECK(sink.batches.size() == 1);
	if (sink.batches.size() == 1)
	{
		const CapturedBatch &batch = sink.batches[0];
		CHECK(batch.states.size() == 3);
		if (batch.states.size() == 3)
		{
			CHECK(batch.states[0] == 10);
			CHECK(batch.states[1] == 20);
			CHECK(batch.states[2] == 30);
			CHECK(batch.vertexOffsets.size() == 3);
			CHECK(batch.startIndices.size() == 3);
			CHECK(batch.indices.size() == 9);
			if (batch.vertexOffsets.size() == 3 &&
				batch.startIndices.size() == 3 && batch.indices.size() == 9)
			{
				for (unsigned int draw = 0; draw < 3; ++draw)
				{
					CHECK(batch.vertexOffsets[draw] == draw * 3 * sizeof(TestVertex));
					CHECK(batch.startIndices[draw] == draw * 3);
					for (unsigned int vertex = 0; vertex < 3; ++vertex)
						CHECK(batch.indices[batch.startIndices[draw] + vertex] == vertex);
				}
			}
		}
	}
	CHECK(renderer.Empty());
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.calls == 1);

	std::vector<TestVertex> nextVertices = vertices;
	for (size_t index = 0; index < nextVertices.size(); ++index)
		nextVertices[index].color = 0x12345678U +
			static_cast<unsigned int>(index);
	QueueOne(renderer, 40, nextVertices, indices, 0);
	CHECK(!renderer.Empty());
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(renderer.Empty());
	CHECK(sink.calls == 2);
	CHECK(sink.batches.size() == 2);
	if (sink.batches.size() == 2)
	{
		CHECK(sink.batches[1].states.size() == 1 &&
			sink.batches[1].states[0] == 40);
		CHECK(sink.batches[1].indices.size() == indices.size());
		if (sink.batches[1].indices.size() == indices.size())
			CHECK(memcmp(sink.batches[1].indices.data(), indices.data(),
				indices.size() * sizeof(unsigned short)) == 0);
		CHECK(sink.batches[1].vertices.size() ==
			nextVertices.size() * sizeof(TestVertex));
		if (sink.batches[1].vertices.size() ==
			nextVertices.size() * sizeof(TestVertex))
			CHECK(memcmp(sink.batches[1].vertices.data(), nextVertices.data(),
				nextVertices.size() * sizeof(TestVertex)) == 0);
	}
}

void TestStableNodeOrderingPreservesEqualDepthAndSplice()
{
	NativeSortingRenderer renderer;
	RecordingSink sink;
	QueueStableNodeOrderFixture(renderer);
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.calls == 1);
	std::vector<CapturedDraw> draws;
	CHECK(CaptureAcceptedDrawStream(sink, draws));
	CheckStableNodeOrder(draws);
	CHECK(renderer.Empty());
}

void TestPerTriangleDepthOrder()
{
	NativeSortingRenderer renderer;
	RecordingSink sink;
	std::vector<TestVertex> vertices;
	MakeVertices(vertices, std::vector<float>{3.0f, 3.0f, 3.0f,
		1.0f, 1.0f, 1.0f, 2.0f, 2.0f, 2.0f});
	std::vector<unsigned short> indices;
	indices.push_back(0);
	indices.push_back(1);
	indices.push_back(2);
	indices.push_back(3);
	indices.push_back(4);
	indices.push_back(5);
	indices.push_back(6);
	indices.push_back(7);
	indices.push_back(8);
	QueueOne(renderer, 77, vertices, indices, 0);
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.batches.size() == 1);
	if (sink.batches.size() == 1)
	{
		const CapturedBatch &batch = sink.batches[0];
		CHECK(batch.states.size() == 1 && batch.states[0] == 77);
		CHECK(batch.indices.size() == 9);
		if (batch.indices.size() == 9)
		{
			const unsigned short expected[] = {3, 4, 5, 6, 7, 8, 0, 1, 2};
			CHECK(memcmp(batch.indices.data(), expected,
				sizeof(expected)) == 0);
		}
	}
}

void TestMixedGeometryPreservesSortedOrder()
{
	NativeSortingRenderer renderer;
	RecordingSink sink;
	sink.requireHomogeneous = true;
	const unsigned short indices[] = {0, 1, 2};
	TestVertex narrow[3] = {};
	TestVertexWide wide[3] = {};
	for (unsigned int index = 0; index < 3; ++index)
	{
		narrow[index].z = 1.0f;
		wide[index].z = 2.0f;
	}
	LegacyLogicalState state;
	NativeDrawPacket narrowPacket = MakePacket(3, 3);
	state.pipeline.shaderBits = 10;
	CHECK(renderer.Queue(state, narrowPacket, narrow, sizeof(narrow),
		indices, sizeof(indices), 0) == RENDER_RESULT_OK);

	NativeDrawPacket widePacket = MakePacket(3, 3);
	widePacket.vertexStride = sizeof(TestVertexWide);
	widePacket.vertexLayout.stride = sizeof(TestVertexWide);
	widePacket.vertexLayout.elementCount = 3;
	widePacket.vertexLayout.elements[2].semantic =
		RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE;
	widePacket.vertexLayout.elements[2].semanticIndex = 0;
	widePacket.vertexLayout.elements[2].format = RENDER_VERTEX_DATA_FLOAT2;
	widePacket.vertexLayout.elements[2].byteOffset = sizeof(TestVertex);
	state.pipeline.shaderBits = 20;
	CHECK(renderer.Queue(state, widePacket, wide, sizeof(wide),
		indices, sizeof(indices), 0) == RENDER_RESULT_OK);

	for (unsigned int index = 0; index < 3; ++index)
		narrow[index].z = 3.0f;
	NativeDrawPacket alternateLayout = narrowPacket;
	alternateLayout.vertexLayout.elementCount = 1;
	state.pipeline.shaderBits = 30;
	CHECK(renderer.Queue(state, alternateLayout, narrow, sizeof(narrow),
		indices, sizeof(indices), 0) == RENDER_RESULT_OK);

	for (unsigned int index = 0; index < 3; ++index)
		narrow[index].z = 4.0f;
	NativeDrawPacket alternateFormat = narrowPacket;
	alternateFormat.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
	state.pipeline.shaderBits = 40;
	CHECK(renderer.Queue(state, alternateFormat, narrow, sizeof(narrow),
		indices, sizeof(indices), 0) == RENDER_RESULT_OK);

	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.calls == 4);
	CHECK(sink.batches.size() == 4);
	if (sink.batches.size() == 4)
	{
		const unsigned int expected[] = {10, 20, 30, 40};
		for (unsigned int index = 0; index < 4; ++index)
			CHECK(sink.batches[index].states.size() == 1 &&
				sink.batches[index].states[0] == expected[index]);
	}
	CHECK(renderer.Empty());
}

void TestSameSubmissionTrianglesBeforeIncompatibleSubmission()
{
	NativeSortingRenderer renderer;
	RecordingSink sink;
	sink.requireHomogeneous = true;
	std::vector<TestVertex> narrow;
	MakeVertices(narrow, std::vector<float>{1.0f, 1.0f, 1.0f,
		2.0f, 2.0f, 2.0f, 3.0f, 3.0f, 3.0f});
	TestVertexWide wide[3] = {};
	for (unsigned int index = 0; index < 3; ++index)
		wide[index].z = 4.0f;

	unsigned short narrowIndices[9];
	for (unsigned short index = 0; index < 9; ++index)
		narrowIndices[index] = index;
	const unsigned short wideIndices[] = {0, 1, 2};
	LegacyLogicalState state;
	state.pipeline.shaderBits = 101;
	NativeDrawPacket narrowPacket = MakePacket(9, 9);
	CHECK(renderer.Queue(state, narrowPacket, narrow.data(),
		narrow.size() * sizeof(TestVertex), narrowIndices,
		sizeof(narrowIndices), 0) == RENDER_RESULT_OK);

	state.pipeline.shaderBits = 202;
	NativeDrawPacket widePacket = MakePacket(3, 3);
	widePacket.vertexStride = sizeof(TestVertexWide);
	widePacket.vertexLayout.stride = sizeof(TestVertexWide);
	widePacket.vertexLayout.elementCount = 3;
	widePacket.vertexLayout.elements[2].semantic =
		RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE;
	widePacket.vertexLayout.elements[2].semanticIndex = 0;
	widePacket.vertexLayout.elements[2].format = RENDER_VERTEX_DATA_FLOAT2;
	widePacket.vertexLayout.elements[2].byteOffset = sizeof(TestVertex);
	CHECK(renderer.Queue(state, widePacket, wide,
		sizeof(wide), wideIndices,
		sizeof(wideIndices), 0) == RENDER_RESULT_OK);

	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.calls == 2);
	CHECK(sink.batches.size() == 2);
	if (sink.batches.size() == 2)
	{
		CHECK(sink.batches[0].states.size() == 1);
		CHECK(sink.batches[0].states[0] == 101);
		CHECK(sink.batches[0].indexCounts.size() == 1);
		CHECK(sink.batches[0].indexCounts[0] == 9);
		CHECK(sink.batches[1].states.size() == 1);
		CHECK(sink.batches[1].states[0] == 202);
		CHECK(sink.batches[1].indexCounts.size() == 1);
		CHECK(sink.batches[1].indexCounts[0] == 3);
	}

	std::vector<CapturedDraw> captured;
	CHECK(CaptureAcceptedDrawStream(sink, captured));
	CHECK(captured.size() == 2);
	if (captured.size() == 2)
	{
		const unsigned short expectedNarrowIndices[] =
			{0, 1, 2, 3, 4, 5, 6, 7, 8};
		const unsigned short expectedWideIndices[] = {0, 1, 2};
		CHECK(captured[0].state == 101);
		CHECK(captured[0].indices.size() == 9);
		if (captured[0].indices.size() == 9)
			CHECK(memcmp(captured[0].indices.data(), expectedNarrowIndices,
				sizeof(expectedNarrowIndices)) == 0);
		CHECK(captured[0].referencedVertices.size() ==
			narrow.size() * sizeof(TestVertex));
		if (captured[0].referencedVertices.size() ==
			narrow.size() * sizeof(TestVertex))
			CHECK(memcmp(captured[0].referencedVertices.data(), narrow.data(),
				narrow.size() * sizeof(TestVertex)) == 0);

		CHECK(captured[1].state == 202);
		CHECK(captured[1].indices.size() == 3);
		if (captured[1].indices.size() == 3)
			CHECK(memcmp(captured[1].indices.data(), expectedWideIndices,
				sizeof(expectedWideIndices)) == 0);
		CHECK(captured[1].referencedVertices.size() ==
			3 * sizeof(TestVertexWide));
		if (captured[1].referencedVertices.size() ==
			3 * sizeof(TestVertexWide))
			CHECK(memcmp(captured[1].referencedVertices.data(), wide,
				3 * sizeof(TestVertexWide)) == 0);
	}
	CHECK(renderer.Empty());
}

void TestFailureAfterFirstChunkRetainsOnlyPendingGeometry()
{
	NativeSortingRenderer renderer;
	RecordingSink sink;
	std::vector<TestVertex> vertices;
	MakeVertices(vertices, std::vector<float>{0.0f, 0.0f, 0.0f});
	const unsigned int triangleCount = 21846;
	std::vector<unsigned short> indices(triangleCount * 3, 0);
	for (unsigned int triangle = 0; triangle < triangleCount; ++triangle)
	{
		indices[triangle * 3] = 0;
		indices[triangle * 3 + 1] = 1;
		indices[triangle * 3 + 2] = 2;
	}
	QueueOne(renderer, 91, vertices, indices, 0);
	sink.failCall = 2;
	sink.acceptedOnFailure = 0;
	CHECK(renderer.Flush(sink) == RENDER_RESULT_FAILED);
	CHECK(sink.calls == 2);
	CHECK(!renderer.Empty());
	CHECK(sink.batches.size() == 2);
	if (sink.batches.size() == 2)
	{
		CHECK(sink.batches[0].indices.size() == 65535);
		CHECK(sink.batches[1].indices.size() == 3);
	}

	sink.failCall = 0;
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.calls == 3);
	CHECK(sink.batches.size() == 3);
	if (sink.batches.size() == 3)
		CHECK(sink.batches[2].indices.size() == 3);
	CHECK(renderer.Empty());
}

#if defined(_M_X64) || defined(__x86_64__)
void TestRetryKeepsOriginalOrderAcrossFloatingPointChanges()
{
	struct RestoreControl
	{
		unsigned original = _mm_getcsr();
		~RestoreControl() { _mm_setcsr(original); }
	} control;

	struct FailingSink : RecordingSink
	{
		RenderResult SubmitNativeSortedBatch(const NativeSortedDraw *, unsigned int,
			const void *, size_t, const void *, size_t, unsigned int *) override
		{
			throw std::bad_alloc();
		}
	} outOfMemory;

	// A has a normal z sum whose division by three produces a subnormal.
	// With flush-to-zero it ties B, so insertion order places A first.
	std::vector<TestVertex> a(3), b(3);
	a[0].z = std::numeric_limits<float>::min();
	const std::vector<unsigned short> indices = {0, 1, 2};
	NativeSortingRenderer retry, fresh;
	for (NativeSortingRenderer *renderer : {&retry, &fresh})
	{
		QueueOne(*renderer, 101, a, indices, 0);
		QueueOne(*renderer, 202, b, indices, 0);
	}
	RecordingSink sink, reference;
	sink.failCall = 1;
	sink.acceptedOnFailure = 1;
	_mm_setcsr(control.original | 0x1f80u | 0x8000u);
	CHECK(retry.Flush(sink) == RENDER_RESULT_FAILED && !retry.Empty());
	CHECK(sink.batches.size() == 1 && sink.batches[0].acceptedDrawCount == 1 &&
		sink.batches[0].states.size() == 2 && sink.batches[0].states[0] == 101);

	// Under gradual underflow a fresh sort puts B first. Retrying must
	// still submit B exactly once, even after another failed attempt.
	_mm_setcsr((control.original | 0x1f80u) & ~0x8040u);
	CHECK(fresh.Flush(reference) == RENDER_RESULT_OK);
	CHECK(reference.batches.size() == 1 && reference.batches[0].states.size() == 2 &&
		reference.batches[0].states[0] == 202);
	CHECK(retry.Flush(outOfMemory) == RENDER_RESULT_OUT_OF_MEMORY && !retry.Empty());
	CHECK(NativeSortingRendererTestLastRetryOrderBytes() > 0);
	CHECK(retry.Flush(sink) == RENDER_RESULT_OK && retry.Empty());
	CHECK(sink.batches.size() == 2 && sink.batches[1].acceptedDrawCount == 1 &&
		sink.batches[1].states.size() == 1 && sink.batches[1].states[0] == 202);
	CHECK(NativeSortingRendererTestLastRetryOrderBytes() == 0);
}
#endif

void TestPartialDrawFailureRetryMatchesOneShotOutput()
{
	const unsigned short indices[] = {0, 1, 2};
	TestVertex firstVertices[3] = {};
	TestVertex secondVertices[3] = {};
	for (unsigned int index = 0; index < 3; ++index)
	{
		firstVertices[index].x = static_cast<float>(index + 1);
		firstVertices[index].y = static_cast<float>(index + 4);
		firstVertices[index].z = 3.0f;
		firstVertices[index].color = 0x10203040U + index;
		secondVertices[index].x = static_cast<float>(index + 11);
		secondVertices[index].y = static_cast<float>(index + 14);
		secondVertices[index].z = 1.0f;
		secondVertices[index].color = 0x50607080U + index;
	}

	NativeSortingRenderer baselineRenderer;
	RecordingSink baselineSink;
	LegacyLogicalState firstState;
	firstState.pipeline.shaderBits = 101;
	NativeDrawPacket packet = MakePacket(3, 3);
	CHECK(baselineRenderer.Queue(firstState, packet, firstVertices,
		sizeof(firstVertices), indices, sizeof(indices), 0) == RENDER_RESULT_OK);
	LegacyLogicalState secondState;
	secondState.pipeline.shaderBits = 202;
	CHECK(baselineRenderer.Queue(secondState, packet, secondVertices,
		sizeof(secondVertices), indices, sizeof(indices), 0) == RENDER_RESULT_OK);
	CHECK(baselineRenderer.Flush(baselineSink) == RENDER_RESULT_OK);
	CHECK(baselineRenderer.Empty());
	CHECK(baselineSink.calls == 1);
	CHECK(baselineSink.batches.size() == 1);
	CHECK(baselineSink.batches.size() == 1 &&
		baselineSink.batches[0].acceptedDrawCount == 2);

	NativeSortingRenderer retryRenderer;
	RecordingSink retrySink;
	retrySink.failCall = 1;
	retrySink.acceptedOnFailure = 1;
	CHECK(retryRenderer.Queue(firstState, packet, firstVertices,
		sizeof(firstVertices), indices, sizeof(indices), 0) == RENDER_RESULT_OK);
	CHECK(retryRenderer.Queue(secondState, packet, secondVertices,
		sizeof(secondVertices), indices, sizeof(indices), 0) == RENDER_RESULT_OK);
	CHECK(retryRenderer.Flush(retrySink) == RENDER_RESULT_FAILED);
	CHECK(!retryRenderer.Empty());
	CHECK(retrySink.calls == 1);
	CHECK(retrySink.batches.size() == 1 &&
		retrySink.batches[0].acceptedDrawCount == 1);

	retrySink.failCall = 0;
	CHECK(retryRenderer.Flush(retrySink) == RENDER_RESULT_OK);
	CHECK(retryRenderer.Empty());
	CHECK(retrySink.calls == 2);
	CHECK(retrySink.batches.size() == 2);
	CHECK(retrySink.batches.size() == 2 &&
		retrySink.batches[1].acceptedDrawCount == 1);

	std::vector<CapturedDraw> baselineDraws;
	std::vector<CapturedDraw> retriedDraws;
	CHECK(CaptureAcceptedDrawStream(baselineSink, baselineDraws));
	CHECK(CaptureAcceptedDrawStream(retrySink, retriedDraws));
	CHECK(baselineDraws.size() == 2);
	CHECK(retriedDraws.size() == 2);
	CHECK(SameAcceptedDrawStream(baselineDraws, retriedDraws));
}

void TestFlushLocalScratchReuseMixedSizesAndRetry()
{
	NativeSortingRenderer baselineRenderer;
	RecordingSink baselineSink;
	QueueMixedSizeScratchReuseFixture(baselineRenderer);
	CHECK(baselineRenderer.Flush(baselineSink) == RENDER_RESULT_OK);
	CHECK(baselineRenderer.Empty());
	CHECK(NativeSortingRendererTestLastFlushScratchAllocationCount() == 1);
	CHECK(NativeSortingRendererTestLastFlushPreparedGrowthCount() == 1);
	std::vector<CapturedDraw> baselineDraws;
	CHECK(CaptureAcceptedDrawStream(baselineSink, baselineDraws));
	CheckMixedSizeScratchReuseStream(baselineDraws);

	NativeSortingRenderer retryRenderer;
	RecordingSink retrySink;
	retrySink.failCall = 1;
	retrySink.acceptedOnFailure = 3;
	QueueMixedSizeScratchReuseFixture(retryRenderer);
	CHECK(retryRenderer.Flush(retrySink) == RENDER_RESULT_FAILED);
	CHECK(!retryRenderer.Empty());
	const unsigned long long retainedAfterFailure =
		NativeSortingRendererTestLastFlushWorkspaceCapacityBytes();
	CHECK(retainedAfterFailure <= 24ULL * 1024ULL * 1024ULL);
	const unsigned long long pendingOrder = NativeSortingRendererTestLastRetryOrderBytes();
	CHECK(pendingOrder > 0);
	CHECK(NativeSortingRendererTestLastFlushScratchAllocationCount() == 1);
	CHECK(NativeSortingRendererTestLastFlushPreparedGrowthCount() == 1);

	retrySink.failCall = 0;
	CHECK(retryRenderer.Flush(retrySink) == RENDER_RESULT_OK);
	CHECK(retryRenderer.Empty());
	// Sorted storage returns to the warmed workspace without a second kernel run.
	CHECK(NativeSortingRendererTestLastFlushWorkspaceCapacityBytes() ==
		retainedAfterFailure + pendingOrder);
	CHECK(NativeSortingRendererTestLastRetryOrderBytes() == 0);
	CHECK(NativeSortingRendererTestLastFlushScratchAllocationCount() == 0);
	CHECK(NativeSortingRendererTestLastFlushPreparedGrowthCount() == 0);
	std::vector<CapturedDraw> retriedDraws;
	CHECK(CaptureAcceptedDrawStream(retrySink, retriedDraws));
	CheckMixedSizeScratchReuseStream(retriedDraws);
	CHECK(SameAcceptedDrawStream(baselineDraws, retriedDraws));
}

void TestFlushWorkspaceReusePreservesRepeatedBatchBytes()
{
	NativeSortingRenderer baselineRenderer;
	RecordingSink baselineSink;
	QueueMixedSizeScratchReuseFixture(baselineRenderer);
	CHECK(baselineRenderer.Flush(baselineSink) == RENDER_RESULT_OK);
	CHECK(baselineSink.batches.size() == 1);

	NativeSortingRenderer reuseRenderer;
	RecordingSink reuseSink;
	QueueMixedSizeScratchReuseFixture(reuseRenderer);
	CHECK(reuseRenderer.Flush(reuseSink) == RENDER_RESULT_OK);
	const unsigned long long warmCapacityBytes =
		NativeSortingRendererTestLastFlushWorkspaceCapacityBytes();
	CHECK(warmCapacityBytes > 0);
	CHECK(warmCapacityBytes <= 24ULL * 1024ULL * 1024ULL);
	QueueMixedSizeScratchReuseFixture(reuseRenderer);
	CHECK(reuseRenderer.Flush(reuseSink) == RENDER_RESULT_OK);
	CHECK(NativeSortingRendererTestLastFlushWorkspaceCapacityBytes() ==
		warmCapacityBytes);
	CHECK(reuseSink.batches.size() == 2);
	if (baselineSink.batches.size() == 1 && reuseSink.batches.size() == 2)
	{
		CHECK(SameCapturedBatchBytes(baselineSink.batches[0],
			reuseSink.batches[0]));
		CHECK(SameCapturedBatchBytes(baselineSink.batches[0],
			reuseSink.batches[1]));
	}
	CHECK(reuseRenderer.Empty());
}

void CheckPrimedWorkspaceActuallyTrimmed()
{
	const unsigned long long budget = 24ULL * 1024ULL * 1024ULL;
	CHECK(NativeSortingRendererTestLastPreTrimCapacityBytes() > budget);
	// This inventory sums all actual vector capacities independently of the
	// product accounting helper. Both new metadata allocations must be counted.
	CHECK(NativeSortingRendererTestLastPreTrimCapacityBytes() ==
		NativeSortingRendererTestLastIndependentPreTrimCapacityBytes());
	CHECK(NativeSortingRendererTestLastPreTrimDescriptorBytes() > 0);
	CHECK(NativeSortingRendererTestLastPreTrimNodeMapBytes() > 0);
	CHECK(NativeSortingRendererTestLastFlushWorkspaceCapacityBytes() <= budget);
	// The primed byte arena alone exceeds budget. Product trim must release
	// these earlier metadata capacities before the arena can satisfy the cap.
	CHECK(NativeSortingRendererTestLastPostTrimDescriptorBytes() == 0);
	CHECK(NativeSortingRendererTestLastPostTrimNodeMapBytes() == 0);
}

void TestActualWorkspaceTrimPreservesNormalAndPartialRetryBytes()
{
	NativeSortingRenderer referenceRenderer, primedRenderer;
	RecordingSink referenceSink, primedSink;
	QueueMixedSizeScratchReuseFixture(referenceRenderer);
	QueueMixedSizeScratchReuseFixture(primedRenderer);
	CHECK(referenceRenderer.Flush(referenceSink) == RENDER_RESULT_OK);
	NativeSortingRendererTestPrimeWorkspaceTrimOnNextFlush();
	CHECK(primedRenderer.Flush(primedSink) == RENDER_RESULT_OK);
	CHECK(referenceRenderer.Empty() && primedRenderer.Empty());
	CheckPrimedWorkspaceActuallyTrimmed();
	CHECK(referenceSink.batches.size() == 1 && primedSink.batches.size() == 1);
	if (referenceSink.batches.size() == 1 && primedSink.batches.size() == 1)
		CHECK(SameCapturedBatchBytes(referenceSink.batches[0], primedSink.batches[0]));

	NativeSortingRenderer referenceRetryRenderer, primedRetryRenderer;
	RecordingSink referenceRetrySink, primedRetrySink;
	QueueMixedSizeScratchReuseFixture(referenceRetryRenderer);
	QueueMixedSizeScratchReuseFixture(primedRetryRenderer);
	referenceRetrySink.failCall = primedRetrySink.failCall = 1;
	referenceRetrySink.acceptedOnFailure = primedRetrySink.acceptedOnFailure = 3;
	CHECK(referenceRetryRenderer.Flush(referenceRetrySink) == RENDER_RESULT_FAILED);
	NativeSortingRendererTestPrimeWorkspaceTrimOnNextFlush();
	CHECK(primedRetryRenderer.Flush(primedRetrySink) == RENDER_RESULT_FAILED);
	CHECK(!referenceRetryRenderer.Empty() && !primedRetryRenderer.Empty());
	CheckPrimedWorkspaceActuallyTrimmed();
	CHECK(primedRetrySink.batches.size() == 1 &&
		primedRetrySink.batches[0].acceptedDrawCount == 3);
	referenceRetrySink.failCall = primedRetrySink.failCall = 0;
	CHECK(referenceRetryRenderer.Flush(referenceRetrySink) == RENDER_RESULT_OK);
	NativeSortingRendererTestPrimeWorkspaceTrimOnNextFlush();
	CHECK(primedRetryRenderer.Flush(primedRetrySink) == RENDER_RESULT_OK);
	CHECK(referenceRetryRenderer.Empty() && primedRetryRenderer.Empty());
	CheckPrimedWorkspaceActuallyTrimmed();
	CHECK(referenceRetrySink.batches.size() == primedRetrySink.batches.size());
	for (size_t i = 0; i < referenceRetrySink.batches.size() &&
		i < primedRetrySink.batches.size(); ++i)
		CHECK(SameCapturedBatchBytes(referenceRetrySink.batches[i], primedRetrySink.batches[i]));
	std::vector<CapturedDraw> expected, actual;
	CHECK(CaptureAcceptedDrawStream(referenceSink, expected));
	CHECK(CaptureAcceptedDrawStream(primedRetrySink, actual));
	CheckMixedSizeScratchReuseStream(actual);
	CHECK(SameAcceptedDrawStream(expected, actual));
}

void TestStableNodeOrderingPartialAckRetryMatchesOneShotOutput()
{
	NativeSortingRenderer baselineRenderer;
	RecordingSink baselineSink;
	QueueStableNodeOrderFixture(baselineRenderer);
	CHECK(baselineRenderer.Flush(baselineSink) == RENDER_RESULT_OK);
	CHECK(baselineRenderer.Empty());
	CHECK(baselineSink.calls == 1);
	std::vector<CapturedDraw> baselineDraws;
	CHECK(CaptureAcceptedDrawStream(baselineSink, baselineDraws));
	CheckStableNodeOrder(baselineDraws);

	NativeSortingRenderer retryRenderer;
	RecordingSink retrySink;
	retrySink.failCall = 1;
	retrySink.acceptedOnFailure = 3;
	QueueStableNodeOrderFixture(retryRenderer);
	CHECK(retryRenderer.Flush(retrySink) == RENDER_RESULT_FAILED);
	CHECK(!retryRenderer.Empty());
	CHECK(retrySink.calls == 1);
	CHECK(retrySink.batches.size() == 1);
	if (retrySink.batches.size() == 1)
		CHECK(retrySink.batches[0].acceptedDrawCount == 3);

	retrySink.failCall = 0;
	CHECK(retryRenderer.Flush(retrySink) == RENDER_RESULT_OK);
	CHECK(retryRenderer.Empty());
	CHECK(retrySink.calls == 2);
	std::vector<CapturedDraw> retriedDraws;
	CHECK(CaptureAcceptedDrawStream(retrySink, retriedDraws));
	CheckStableNodeOrder(retriedDraws);
	CHECK(SameAcceptedDrawStream(baselineDraws, retriedDraws));
}

// Compare actual accepted triangles, independent of legal draw regrouping at
// a retry/chunk boundary. No reference sort or acknowledgement algorithm.
bool CaptureAcceptedTriangleStream(const RecordingSink &sink,
	std::vector<CapturedDraw> &triangles)
{
	std::vector<CapturedDraw> draws;
	if (!CaptureAcceptedDrawStream(sink, draws))
		return false;
	triangles.clear();
	for (size_t drawIndex = 0; drawIndex < draws.size(); ++drawIndex)
	{
		const CapturedDraw &draw = draws[drawIndex];
		if (draw.indices.empty() || draw.indices.size() % 3 != 0 ||
			draw.referencedVertices.size() % draw.indices.size() != 0)
			return false;
		const size_t stride = draw.referencedVertices.size() / draw.indices.size();
		for (size_t index = 0; index < draw.indices.size(); index += 3)
		{
			CapturedDraw triangle;
			triangle.state = draw.state;
			triangle.cull = draw.cull;
			triangle.indices.assign(draw.indices.begin() + index,
				draw.indices.begin() + index + 3);
			triangle.referencedVertices.assign(
				draw.referencedVertices.begin() + index * stride,
				draw.referencedVertices.begin() + (index + 3) * stride);
			triangles.push_back(triangle);
		}
	}
	return true;
}

void QueueTieCohort(NativeSortingRenderer &renderer, bool mixedLayouts,
	const NativeSortedPass *pass = 0, bool awaitBegin = false)
{
	// More than the insertion-sort threshold; each node has unique attributes,
	// and acknowledged nodes must remain in the legacy quicksort input.
	const unsigned short indices[] = {0, 1, 2};
	for (unsigned int node = 0; node < 24; ++node)
	{
		LegacyLogicalState state;
		state.pipeline.shaderBits = 1000 + node;
		TestVertexWide vertices[3] = {};
		for (unsigned int corner = 0; corner < 3; ++corner)
		{
			vertices[corner].x = static_cast<float>(node * 3 + corner);
			vertices[corner].z = 7.0f;
			vertices[corner].color = 0x10000000U + node * 3 + corner;
			vertices[corner].u = static_cast<float>(node);
		}
		NativeDrawPacket packet = MakePacket(3, 3);
		if (mixedLayouts && node % 2 != 0)
		{
			packet.vertexStride = sizeof(TestVertexWide);
			packet.vertexLayout.stride = sizeof(TestVertexWide);
			packet.vertexLayout.elementCount = 3;
			packet.vertexLayout.elements[2].semantic = RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE;
			packet.vertexLayout.elements[2].format = RENDER_VERTEX_DATA_FLOAT2;
			packet.vertexLayout.elements[2].byteOffset = sizeof(TestVertex);
			CHECK(renderer.Queue(state, packet, vertices, sizeof(vertices),
				indices, sizeof(indices), 0, pass, awaitBegin) == RENDER_RESULT_OK);
		}
		else
		{
			TestVertex narrow[3];
			for (unsigned int corner = 0; corner < 3; ++corner)
				memcpy(&narrow[corner], &vertices[corner], sizeof(TestVertex));
			CHECK(renderer.Queue(state, packet, narrow, sizeof(narrow),
				indices, sizeof(indices), 0, pass, awaitBegin) == RENDER_RESULT_OK);
		}
	}
}

void QueueLaterTriangle(NativeSortingRenderer &renderer)
{
	std::vector<TestVertex> vertices;
	MakeVertices(vertices, std::vector<float>{-99.0f, -99.0f, -99.0f});
	QueueOne(renderer, 9000, vertices, std::vector<unsigned short>{0, 1, 2}, 0);
}

void TestCanonicalTieRetryAndQueueExtension()
{
	const unsigned int prefixes[] = {0, 1, 5, 24};
	for (unsigned int scenario = 0; scenario < 4; ++scenario)
	{
		for (unsigned int extend = 0; extend < 2; ++extend)
		{
			NativeSortingRenderer reference;
			RecordingSink expectedSink;
			QueueTieCohort(reference, false);
			if (extend && prefixes[scenario] == 0)
				QueueLaterTriangle(reference); // No emitted prefix: same cohort.
			CHECK(reference.Flush(expectedSink) == RENDER_RESULT_OK);
			if (extend && prefixes[scenario] != 0)
			{
				QueueLaterTriangle(reference); // Separate post-prefix cohort.
				CHECK(reference.Flush(expectedSink) == RENDER_RESULT_OK);
			}

			NativeSortingRenderer retry;
			RecordingSink actualSink;
			QueueTieCohort(retry, false);
			actualSink.failCall = 1;
			actualSink.acceptedOnFailure = prefixes[scenario];
			CHECK(retry.Flush(actualSink) == RENDER_RESULT_FAILED);
			CHECK(!retry.Empty()); // Includes all-accepted-but-error.
			if (extend)
				QueueLaterTriangle(retry); // CHECK inside verifies admission.
			if (prefixes[scenario] == 1)
			{
				actualSink.failCall = actualSink.calls + 1;
				actualSink.acceptedOnFailure = 2;
				CHECK(retry.Flush(actualSink) == RENDER_RESULT_FAILED);
				CHECK(!retry.Empty());
			}
			actualSink.failCall = 0;
			const unsigned int beforeCompletion = actualSink.calls;
			CHECK(retry.Flush(actualSink) == RENDER_RESULT_OK);
			CHECK(retry.Empty());
			if (prefixes[scenario] == 24)
				CHECK(actualSink.calls == beforeCompletion + extend);
			std::vector<CapturedDraw> expected, actual;
			CHECK(CaptureAcceptedTriangleStream(expectedSink, expected));
			CHECK(CaptureAcceptedTriangleStream(actualSink, actual));
			CHECK(expected.size() == 24 + extend);
			CHECK(SameAcceptedDrawStream(expected, actual));
		}
	}
}

void TestMixedLayoutCohortAndClear()
{
	NativeSortingRenderer reference;
	RecordingSink expectedSink;
	expectedSink.requireHomogeneous = true;
	QueueTieCohort(reference, true);
	CHECK(reference.Flush(expectedSink) == RENDER_RESULT_OK);
	NativeSortingRenderer retry;
	RecordingSink actualSink;
	actualSink.requireHomogeneous = true;
	QueueTieCohort(retry, true);
	actualSink.failCall = 3; // Acknowledgements from earlier successful chunks.
	actualSink.acceptedOnFailure = 0;
	CHECK(retry.Flush(actualSink) == RENDER_RESULT_FAILED);
	actualSink.failCall = actualSink.calls + 1;
	CHECK(retry.Flush(actualSink) == RENDER_RESULT_FAILED); // Repeated zero ack.
	actualSink.failCall = 0;
	CHECK(retry.Flush(actualSink) == RENDER_RESULT_OK);
	std::vector<CapturedDraw> expected, actual;
	CHECK(CaptureAcceptedTriangleStream(expectedSink, expected));
	CHECK(CaptureAcceptedTriangleStream(actualSink, actual));
	CHECK(SameAcceptedDrawStream(expected, actual));
	CHECK(retry.Empty());

	QueueTieCohort(retry, false);
	actualSink.failCall = actualSink.calls + 1;
	actualSink.acceptedOnFailure = 1;
	CHECK(retry.Flush(actualSink) == RENDER_RESULT_FAILED);
	QueueLaterTriangle(retry);
	retry.Clear();
	CHECK(retry.Empty());
	RecordingSink afterClear;
	QueueLaterTriangle(retry);
	CHECK(retry.Flush(afterClear) == RENDER_RESULT_OK);
	CHECK(afterClear.calls == 1);
	CHECK(afterClear.batches.size() == 1 && afterClear.batches[0].states.size() == 1 &&
		afterClear.batches[0].states[0] == 9000);
	CHECK(retry.Empty());
}

void TestIndexChunkCohortQueueExtension()
{
	std::vector<TestVertex> vertices;
	MakeVertices(vertices, std::vector<float>{7.0f, 7.0f, 7.0f});
	std::vector<unsigned short> indices(21846 * 3);
	for (size_t index = 0; index < indices.size(); ++index)
		indices[index] = static_cast<unsigned short>(index % 3);
	NativeSortingRenderer reference;
	RecordingSink expectedSink;
	QueueOne(reference, 8000, vertices, indices, 0);
	CHECK(reference.Flush(expectedSink) == RENDER_RESULT_OK);
	CHECK(expectedSink.calls == 2);
	QueueLaterTriangle(reference);
	CHECK(reference.Flush(expectedSink) == RENDER_RESULT_OK);
	NativeSortingRenderer retry;
	RecordingSink actualSink;
	QueueOne(retry, 8000, vertices, indices, 0);
	actualSink.failCall = 2;
	CHECK(retry.Flush(actualSink) == RENDER_RESULT_FAILED);
	QueueLaterTriangle(retry);
	actualSink.failCall = 0;
	CHECK(retry.Flush(actualSink) == RENDER_RESULT_OK);
	CHECK(retry.Empty());
	std::vector<CapturedDraw> expected, actual;
	CHECK(CaptureAcceptedTriangleStream(expectedSink, expected));
	CHECK(CaptureAcceptedTriangleStream(actualSink, actual));
	CHECK(expected.size() == 21847);
	CHECK(SameAcceptedDrawStream(expected, actual));
}

}

void QueueCapturedPassTriangle(NativeSortingRenderer &renderer,
	const NativeSortedPass &pass, unsigned int bits, float depth, bool awaitBegin = false)
{
	std::vector<TestVertex> vertices;
	MakeVertices(vertices, std::vector<float>{depth, depth, depth});
	const unsigned short indices[] = {0, 1, 2};
	LegacyLogicalState state;
	state.pipeline.shaderBits = bits;
	CHECK(renderer.Queue(state, MakePacket(3, 3), vertices.data(),
		vertices.size() * sizeof(TestVertex), indices, sizeof(indices), 0,
		&pass, awaitBegin) == RENDER_RESULT_OK);
}

void TestDeferredOutputIntervalAndRetry()
{
	NativeSortedPass main;
	main.captured = true;
	main.identity = 1;
	main.viewport = RenderViewport(7, 9, 640, 480, .25f, .75f);
	NativeSortedPass reflected = main;
	reflected.identity = 2;
	reflected.target.useBackBufferColor = false;
	reflected.target.hasColor = true;
	reflected.target.color.resource = GpuHandle(17, 3);
	reflected.viewport = RenderViewport(3, 5, 256, 256, 0, 1);
	for (unsigned int accepted : {0U, 1U, 24U})
	{
		NativeSortingRenderer reference;
		PassRecordingSink expectedSink;
		QueueTieCohort(reference, false, &reflected);
		CHECK(reference.Flush(expectedSink) == RENDER_RESULT_OK);
		QueueCapturedPassTriangle(reference, reflected, 9000, -100);
		CHECK(reference.Flush(expectedSink) == RENDER_RESULT_OK);
		QueueCapturedPassTriangle(reference, main, 33, -200);
		CHECK(reference.Flush(expectedSink) == RENDER_RESULT_OK);
		NativeSortingRenderer renderer;
		PassRecordingSink sink;
		QueueCapturedPassTriangle(renderer, main, 33, -200, true);
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && sink.calls == 0 && !renderer.Empty());
		// Activation is full output equality, not two invalid color handles.
		RenderTargetBinding wrong = main.target;
		wrong.useBackBufferColor = false;
		wrong.hasColor = true;
		renderer.ActivateMatchingPass(wrong, 77);
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && sink.calls == 0);
		renderer.ActivateMatchingPass(reflected.target, 2);
		QueueTieCohort(renderer, false, &reflected);
		sink.failCall = 1;
		sink.acceptedOnFailure = accepted;
		CHECK(renderer.Flush(sink) == RENDER_RESULT_FAILED);
		QueueCapturedPassTriangle(renderer, reflected, 9000, -100, true);
		if (accepted == 1)
		{
			sink.failCall = sink.calls + 1;
			sink.acceptedOnFailure = 2;
			CHECK(renderer.Flush(sink) == RENDER_RESULT_FAILED);
		}
		sink.failCall = 0;
		const unsigned int calls = sink.calls;
		CHECK(renderer.Flush(sink, true) == RENDER_RESULT_OK && !renderer.Empty());
		if (accepted == 24) CHECK(sink.calls == calls); // No empty resubmission.
		CHECK(NativeSortingRendererTestLastOffsetInitializations() == 24);
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && !renderer.Empty());
		renderer.ActivateMatchingPass(reflected.target, 3);
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && !renderer.Empty());
		renderer.ActivateMatchingPass(main.target, 4);
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
		CHECK(sink.passIdentities.back() == 4 && sink.viewports.back().x == 7 &&
			sink.viewports.back().minimumDepth == .25f);
		std::vector<CapturedDraw> expected, actual;
		CHECK(CaptureAcceptedTriangleStream(expectedSink, expected));
		CHECK(CaptureAcceptedTriangleStream(sink, actual));
		CHECK(expected.size() == 26 && SameAcceptedDrawStream(expected, actual));
	}
	// Explicit teardown releases both inactive and active intervals.
	NativeSortingRenderer renderer;
	QueueCapturedPassTriangle(renderer, main, 1, 0, true);
	QueueCapturedPassTriangle(renderer, reflected, 2, 0);
	renderer.Clear();
	CHECK(renderer.Empty());
}

void TestCapturedPassFailureAndTail()
{
	for (unsigned int accepted = 0; accepted <= 2; ++accepted)
	{
		NativeSortedPass reflection;
		reflection.captured = true;
		reflection.identity = 19;
		reflection.target.useBackBufferColor = false;
		reflection.target.hasColor = true;
		reflection.target.color.resource = GpuHandle(17, 3);
		reflection.viewport = RenderViewport(3, 5, 256, 256, .125f, .875f);
		NativeSortedPass main;
		main.captured = true;
		main.identity = 20;
		main.viewport = RenderViewport(0, 0, 640, 480, 0, 1);
		NativeSortingRenderer renderer;
		QueueCapturedPassTriangle(renderer, reflection, 11, 1);
		QueueCapturedPassTriangle(renderer, reflection, 22, 2);
		PassRecordingSink sink;
		sink.failCall = 1;
		sink.acceptedOnFailure = accepted;
		CHECK(renderer.Flush(sink) == RENDER_RESULT_FAILED);
		QueueCapturedPassTriangle(renderer, main, 33, -100);
		CHECK(renderer.Flush(sink, true) == RENDER_RESULT_OK);
		CHECK(!renderer.Empty()); // New pass must wait for its own clear.
		for (size_t call = 0; call < sink.targets.size(); ++call)
		{
			CHECK(sink.passIdentities[call] == 19);
			CHECK(sink.targets[call] == reflection.target.color.resource);
			CHECK(sink.viewports[call].x == 3 && sink.viewports[call].y == 5 &&
				sink.viewports[call].width == 256 && sink.viewports[call].height == 256 &&
				sink.viewports[call].minimumDepth == .125f &&
				sink.viewports[call].maximumDepth == .875f);
		}
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
		CHECK(sink.passIdentities.back() == 20 && !sink.targets.back().isValid());
		std::vector<CapturedDraw> stream;
		CHECK(CaptureAcceptedTriangleStream(sink, stream));
		CHECK(stream.size() == 3);
		if (stream.size() == 3)
			CHECK(stream[0].state == 11 && stream[1].state == 22 && stream[2].state == 33);
	}
	// Equal target identity but changed viewport/clear identity is another pass.
	NativeSortingRenderer renderer;
	NativeSortedPass a;
	a.captured = true; a.identity = 5;
	a.viewport = RenderViewport(0, 0, 256, 256, 0, 1);
	NativeSortedPass b = a;
	b.viewport.width = 128;
	QueueCapturedPassTriangle(renderer, a, 44, 3);
	QueueCapturedPassTriangle(renderer, b, 55, -3);
	PassRecordingSink sink;
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.calls == 2 && sink.viewports[0].width == 256 && sink.viewports[1].width == 128);
}

void QueueArbitraryTriangle(NativeSortingRenderer &renderer,
	const LegacyLogicalState &state, const NativeDrawPacket &packet,
	float depth, unsigned int colorBase, const NativeSortedPass *pass = 0)
{
	TestVertex vertices[3] = {};
	for (unsigned int corner = 0; corner < 3; ++corner)
	{
		vertices[corner].x = static_cast<float>(colorBase + corner);
		vertices[corner].y = static_cast<float>(colorBase + corner + 3);
		vertices[corner].z = depth;
		vertices[corner].color = colorBase + corner;
	}
	const unsigned short indices[] = {0, 1, 2};
	CHECK(renderer.Queue(state, packet, vertices, sizeof(vertices), indices,
		sizeof(indices), 0, pass) == RENDER_RESULT_OK);
}

unsigned int RecordedDrawCount(const RecordingSink &sink)
{
	unsigned int count = 0;
	for (size_t batch = 0; batch < sink.batches.size(); ++batch)
		count += static_cast<unsigned int>(sink.batches[batch].states.size());
	return count;
}

void CheckKeyDifferenceKeepsSeparateDraws(
	const LegacyLogicalState &firstState, const NativeDrawPacket &firstPacket,
	const LegacyLogicalState &secondState, const NativeDrawPacket &secondPacket,
	const NativeSortedPass *firstPass = 0,
	const NativeSortedPass *secondPass = 0)
{
	NativeSortingRenderer renderer;
	QueueArbitraryTriangle(renderer, firstState, firstPacket, 8.0f,
		0x11000000U, firstPass);
	QueueArbitraryTriangle(renderer, secondState, secondPacket, 4.0f,
		0x22000000U, secondPass);
	PassRecordingSink sink;
	sink.requireHomogeneous = true;
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(renderer.Empty());
	CHECK(RecordedDrawCount(sink) == 2);
}

void PoisonLegacyLightStatePadding(LegacyLogicalState *state,
	unsigned char poison)
{
	const size_t paddingStart = offsetof(LegacyLightState, enabled) + sizeof(bool);
	const size_t paddingEnd = offsetof(LegacyLightState, type);
	if (paddingEnd > paddingStart)
	{
		unsigned char *lightBytes = reinterpret_cast<unsigned char *>(
			&state->constants.lights[0]);
		memset(lightBytes + paddingStart, poison, paddingEnd - paddingStart);
	}
}

void TestAdjacentSameStateSourcesCoalesceWithoutChangingTriangles()
{
	const unsigned int count = 257;
	const unsigned short indices[] = {0, 1, 2};
	LegacyLogicalState commonState;
	commonState.pipeline.shaderBits = 4242;
	const NativeDrawPacket packet = MakePacket(3, 3);

	NativeSortingRenderer reference;
	for (unsigned int source = 0; source < count; ++source)
	{
		LegacyLogicalState state = commonState;
		state.pipeline.shaderBits += source;
		TestVertex vertices[3] = {};
		for (unsigned int corner = 0; corner < 3; ++corner)
		{
			vertices[corner].x = static_cast<float>(source * 3 + corner);
			vertices[corner].y = static_cast<float>(source + corner);
			vertices[corner].z = static_cast<float>(count - source);
			vertices[corner].color = 0x10000000U + source * 3 + corner;
		}
		CHECK(reference.Queue(state, packet, vertices, sizeof(vertices), indices,
			sizeof(indices), 0) == RENDER_RESULT_OK);
	}
	RecordingSink referenceSink;
	CHECK(reference.Flush(referenceSink) == RENDER_RESULT_OK);
	CHECK(RecordedDrawCount(referenceSink) == count);

	NativeSortingRenderer coalesced;
	CHECK(offsetof(LegacyLightState, type) >
		offsetof(LegacyLightState, enabled) + sizeof(bool));
	unsigned char firstStateBytes[sizeof(LegacyLogicalState)];
	for (unsigned int source = 0; source < count; ++source)
	{
		TestVertex vertices[3] = {};
		for (unsigned int corner = 0; corner < 3; ++corner)
		{
			vertices[corner].x = static_cast<float>(source * 3 + corner);
			vertices[corner].y = static_cast<float>(source + corner);
			vertices[corner].z = static_cast<float>(count - source);
			vertices[corner].color = 0x10000000U + source * 3 + corner;
		}
		std::aligned_storage<sizeof(LegacyLogicalState)>::type stateStorage;
		const unsigned char poison = source % 2 == 0 ? 0xa5 : 0x5a;
		memset(&stateStorage, poison, sizeof(stateStorage));
		LegacyLogicalState *state = new (&stateStorage) LegacyLogicalState();
		state->pipeline.shaderBits = commonState.pipeline.shaderBits;
		PoisonLegacyLightStatePadding(state, poison);
		const size_t begin = offsetof(LegacyTextureStageState, projectedCoordinates) + sizeof(bool);
		const size_t end = offsetof(LegacyTextureStageState, textureTransformCount);
		if (begin < end)
		{
			unsigned char *bytes = reinterpret_cast<unsigned char *>(&state->pipeline.textureStages[0]);
			memset(bytes + begin, poison, end - begin);
		}
		if (source == 0)
			memcpy(firstStateBytes, state, sizeof(*state));
		else if (source == 1)
			CHECK(memcmp(firstStateBytes, state, sizeof(*state)) != 0);
		CHECK(coalesced.Queue(*state, packet, vertices, sizeof(vertices),
			indices, sizeof(indices), 0) == RENDER_RESULT_OK);
		state->~LegacyLogicalState();
	}
	RecordingSink coalescedSink;
	CHECK(coalesced.Flush(coalescedSink) == RENDER_RESULT_OK);
	CHECK(RecordedDrawCount(coalescedSink) == 1);
	CHECK(coalescedSink.batches.size() == 1);
	if (coalescedSink.batches.size() == 1)
	{
		const CapturedBatch &batch = coalescedSink.batches[0];
		CHECK(batch.indexCounts.size() == 1 && batch.indexCounts[0] == count * 3);
		CHECK(batch.vertexOffsets.size() == 1 && batch.vertexOffsets[0] == 0);
		CHECK(batch.vertexCounts.size() == 1 && batch.vertexCounts[0] == count * 3);
		CHECK(batch.indices.size() == count * 3);
		CHECK(batch.vertices.size() == count * 3 * sizeof(TestVertex));
	}
	std::vector<CapturedDraw> expected, actual;
	CHECK(CaptureAcceptedTriangleStream(referenceSink, expected));
	CHECK(CaptureAcceptedTriangleStream(coalescedSink, actual));
	CHECK(expected.size() == count && actual.size() == count);
	CHECK(SameAcceptedTriangleVertexStream(expected, actual));
}

#if defined(_WIN64)
void TestBillboardStateAlternation()
{
	NativeSortingRenderer renderer;
	const NativeDrawPacket packet = MakePacket(3, 3);
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	NativeSortingRendererTestResetStateCounts();
	const RenderMatrix4 camera;
	for (unsigned int i = 0; i < 64; ++i)
	{
		// Same shader key, alternating raster state. Interleave ordinary
		// stack values to exercise both proof slots and their ownership.
		TrackLegacyCullState((i & 1) != 0, false);
		LegacyLogicalState copy;
		{
			LegacyBillboardSnapshot lease;
			const LegacyLogicalState *held = lease.TryAcquire(camera);
			CHECK(held && LegacyBillboardSnapshot::Identity(*held));
			if (!held) return;
			QueueArbitraryTriangle(renderer, *held, packet, float(i), i);
			memcpy(&copy, held, sizeof(copy));
		}
		QueueArbitraryTriangle(renderer, copy, packet, float(i), i);
	}
	CHECK(NativeSortingRendererTestBillboardHits() == 62);
	CHECK(NativeSortingRendererTestStateHits() == 126);
	RenderCullMode finalMode = RENDER_CULL_NONE;
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	{
		LegacyBillboardSnapshot lease;
		const LegacyLogicalState *held = lease.TryAcquire(camera);
		CHECK(held != nullptr);
		if (!held) return;
		finalMode = held->pipeline.rasterizer.cullMode;
		QueueArbitraryTriangle(renderer, *held, packet, 70.f, 70);
	}
	CHECK(NativeSortingRendererTestBillboardHits() == 62);
	class CullSink : public RecordingSink
	{
	public:
		std::vector<RenderCullMode> modes;
		RenderResult SubmitNativeSortedBatch(const NativeSortedDraw *draws,
			unsigned int count, const void *vertices, size_t vertexBytes, const void *indices,
			size_t indexBytes, unsigned int *accepted) override
		{
			for (unsigned int i = 0; i < count; ++i)
				modes.push_back(draws[i].state.pipeline.rasterizer.cullMode);
			return RecordingSink::SubmitNativeSortedBatch(draws, count, vertices,
				vertexBytes, indices, indexBytes, accepted);
		}
	} sink;
	NativeSortingRendererTestSetStream(1);
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
#if defined(_M_X64) || defined(__x86_64__)
	CHECK(NativeSortingRendererTestAlternateMatrixHits() >= 62);
#endif
	NativeSortingRendererTestSetStream(-1);
	// Recover the originating triangle from its first vertex after sorting.
	// A matching cache-hit counter alone would not detect swapped snapshots.
	std::vector<CapturedDraw> draws;
	CHECK(CaptureAcceptedDrawStream(sink, draws));
	CHECK(draws.size() == sink.modes.size());
	unsigned int seen[64] = {}, final = 0;
	for (size_t i = 0; i < draws.size() && i < sink.modes.size(); ++i)
	{
		const auto &vertices = draws[i].referencedVertices;
		const size_t size = 3 * sizeof(TestVertex);
		CHECK(vertices.size() % size == 0);
		for (size_t j = 0; j + size <= vertices.size(); j += size)
		{
			TestVertex first;
			memcpy(&first, vertices.data() + j, sizeof(first));
			if (first.color == 70)
			{
				CHECK(sink.modes[i] == finalMode);
				++final;
			}
			else if (first.color < 64)
			{
				CHECK(sink.modes[i] == ((first.color & 1) ? RENDER_CULL_BACK : RENDER_CULL_NONE));
				++seen[first.color];
			}
			else CHECK(false);
		}
	}
	CHECK(final == 1);
	for (const auto count : seen) CHECK(count == 2);
	ResetTrackedLegacyState();
}
#endif

void TestSortedStateSnapshotsArePinnedAndReusable()
{
	NativeSortingRenderer renderer;
	LegacyLogicalState state;
	const NativeDrawPacket packet = MakePacket(3, 3);
	// Fill the entire ring and wrap it while every earlier source is live.
	// The second pass must reuse storage without overwriting any live value.
	for (unsigned int pass = 0; pass < 2; ++pass)
	{
		NativeSortingRendererTestResetStateCounts();
		for (unsigned int i = 0; i < 80; ++i)
		{
			state.pipeline.shaderBits = 100 * pass + i;
			QueueArbitraryTriangle(renderer, state, packet, static_cast<float>(i), 10 * i);
		}
		CHECK(NativeSortingRendererTestStateAllocations() == (pass ? 16U : 80U));
		CHECK(NativeSortingRendererTestStateHits() == 0);
		RecordingSink sink;
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
		CHECK(sink.batches.size() == 1 && sink.batches[0].states.size() == 80);
		if (sink.batches.size() == 1 && sink.batches[0].states.size() == 80)
			for (unsigned int i = 0; i < 80; ++i)
				CHECK(sink.batches[0].states[i] == 100 * pass + i);
	}

	// A recurring pair of states across many sources needs just two captures.
	// Change the caller's state after admission to check snapshot ownership.
	NativeSortingRendererTestResetStateCounts();
	for (unsigned int i = 0; i < 128; ++i)
	{
		state.pipeline.shaderBits = 50 + (i % 2);
		QueueArbitraryTriangle(renderer, state, packet, static_cast<float>(i), 10 * i);
	}
	state.pipeline.shaderBits = 99;
	CHECK(NativeSortingRendererTestStateAllocations() == 0);
	CHECK(NativeSortingRendererTestStateHits() == 126);
	RecordingSink sink;
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
	CHECK(sink.batches.size() == 1 && sink.batches[0].states.size() == 128);
	if (sink.batches.size() == 1 && sink.batches[0].states.size() == 128)
		for (unsigned int i = 0; i < 128; ++i)
			CHECK(sink.batches[0].states[i] == 50 + (i % 2));
}

void TestInterleavedChunkStatesPreserveBindingsOnRetry()
{
	// Exercise a nonzero cohort start, two alternating states, a generation
	// change, eviction by late constant differences, and re-entry after eviction.
	NativeSortingRenderer renderer;
	NativeSortedPass deferred;
	deferred.captured = true;
	deferred.identity = 1;
	deferred.viewport = RenderViewport(0, 0, 256, 256, 0, 1);
	QueueCapturedPassTriangle(renderer, deferred, 999, 0, true);

	LegacyLogicalState state;
	state.pipeline.shaderBits = 123;
	state.texturePresenceMask = 1;
	NativeDrawPacket packet = MakePacket(3, 3);
	packet.texturePresenceMask = 1;
	const float values[] = {1, 2, 1, 1, 1, 3, 4, 1, 1};
	for (unsigned int i = 0; i < sizeof(values) / sizeof(values[0]); ++i)
	{
		state.constants.pixelShaderConstants[LEGACY_PIXEL_CONSTANT_COUNT - 1].w = values[i];
		packet.textures[0] = GpuHandle(17, i < 4 ? 3 : 4);
		QueueArbitraryTriangle(renderer, state, packet, static_cast<float>(i), 10 * i);
	}

	struct BindingSink : RecordingSink
	{
		RenderResult SubmitNativeSortedBatch(const NativeSortedDraw *draws,
			unsigned int count, const void *vertices, size_t vertexBytes,
			const void *indices, size_t indexBytes, unsigned int *accepted) override
		{
			const float expected[] = {1, 2, 1, 1, 3, 4, 1};
			const unsigned int first = calls == 0 ? 0 : 3;
			CHECK(count == 7 - first);
			for (unsigned int i = 0; i < count && first + i < 7; ++i)
			{
				const unsigned int draw = first + i;
				CHECK(draws[i].state.constants.pixelShaderConstants[
					LEGACY_PIXEL_CONSTANT_COUNT - 1].w == expected[draw]);
				CHECK(draws[i].packet.textures[0] == GpuHandle(17, draw < 3 ? 3 : 4));
				CHECK(draws[i].packet.indexCount == (draw == 2 || draw == 6 ? 6U : 3U));
			}
			return RecordingSink::SubmitNativeSortedBatch(draws, count,
				vertices, vertexBytes, indices, indexBytes, accepted);
		}
	} sink;
	sink.failCall = 1;
	sink.acceptedOnFailure = 3;
	CHECK(renderer.Flush(sink) == RENDER_RESULT_FAILED);
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.calls == 2 && !renderer.Empty());
	renderer.Clear();
}

void TestAdjacentSameStateCoalescingKeyBoundaries()
{
	LegacyLogicalState state;
	state.pipeline.shaderBits = 90;
	NativeDrawPacket packet = MakePacket(3, 3);

	LegacyLogicalState shaderChange = state;
	shaderChange.pipeline.shaderBits++;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, shaderChange, packet);

	LegacyLogicalState blendChange = state;
	blendChange.pipeline.blend.blendEnable =
		!blendChange.pipeline.blend.blendEnable;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, blendChange, packet);
	LegacyLogicalState depthChange = state;
	depthChange.pipeline.depthStencil.depthWrite =
		!depthChange.pipeline.depthStencil.depthWrite;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, depthChange, packet);
	LegacyLogicalState textureStageChange = state;
	textureStageChange.pipeline.textureStages[0].colorOperation =
		RENDER_TEXTURE_OP_SELECT_ARGUMENT_1;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, textureStageChange,
		packet);

	LegacyLogicalState constantsChange = state;
	constantsChange.constants.world.values[14] = 2.0f;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, constantsChange, packet);
	LegacyLogicalState shaderConstantsChange = state;
	shaderConstantsChange.constants.pixelShaderConstants[0].x = 0.5f;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet,
		shaderConstantsChange, packet);
	LegacyLogicalState lightEnabledChange = state;
	lightEnabledChange.constants.lights[0].enabled = true;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, lightEnabledChange,
		packet);
	LegacyLogicalState lightTypeChange = state;
	lightTypeChange.constants.lights[0].type = RENDER_LIGHT_POINT;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, lightTypeChange,
		packet);
	LegacyLogicalState positiveZeroState = state;
	positiveZeroState.constants.world.values[1] = 0.0f;
	LegacyLogicalState negativeZeroState = positiveZeroState;
	negativeZeroState.constants.world.values[1] = -0.0f;
	CheckKeyDifferenceKeepsSeparateDraws(positiveZeroState, packet,
		negativeZeroState, packet);

	LegacyLogicalState lastSamplerChange = state;
	lastSamplerChange.pipeline.textureStages[LEGACY_TEXTURE_STAGE_COUNT - 1].sampler.borderColor.w = -0.0f;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, lastSamplerChange, packet);

	LegacyLogicalState stateTextureMaskChange = state;
	stateTextureMaskChange.texturePresenceMask = 1;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, stateTextureMaskChange,
		packet);

	LegacyLogicalState texturedState = state;
	texturedState.texturePresenceMask = 1;
	NativeDrawPacket firstTexture = packet;
	NativeDrawPacket secondTexture = packet;
	firstTexture.texturePresenceMask = secondTexture.texturePresenceMask = 1;
	firstTexture.textures[0] = GpuHandle(17, 3);
	secondTexture.textures[0] = GpuHandle(18, 3);
	CheckKeyDifferenceKeepsSeparateDraws(texturedState, firstTexture,
		texturedState, secondTexture);
	NativeDrawPacket textureGenerationChange = firstTexture;
	textureGenerationChange.textures[0] = GpuHandle(17, 4);
	CheckKeyDifferenceKeepsSeparateDraws(texturedState, firstTexture,
		texturedState, textureGenerationChange);
	LegacyLogicalState lastStageState = state;
	lastStageState.texturePresenceMask = 1U << (LEGACY_TEXTURE_STAGE_COUNT - 1);
	NativeDrawPacket firstLastStage = packet;
	NativeDrawPacket secondLastStage = packet;
	firstLastStage.texturePresenceMask = secondLastStage.texturePresenceMask =
		1U << (LEGACY_TEXTURE_STAGE_COUNT - 1);
	firstLastStage.textures[LEGACY_TEXTURE_STAGE_COUNT - 1] = GpuHandle(20, 4);
	secondLastStage.textures[LEGACY_TEXTURE_STAGE_COUNT - 1] = GpuHandle(21, 4);
	CheckKeyDifferenceKeepsSeparateDraws(lastStageState, firstLastStage,
		lastStageState, secondLastStage);

	NativeDrawPacket packetMaskChange = firstTexture;
	packetMaskChange.texturePresenceMask = 3;
	packetMaskChange.textures[1] = GpuHandle(19, 4);
	CheckKeyDifferenceKeepsSeparateDraws(texturedState, firstTexture,
		texturedState, packetMaskChange);

	NativeDrawPacket elementCountChange = packet;
	elementCountChange.vertexLayout.elementCount = 1;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state,
		elementCountChange);

	NativeDrawPacket elementOffsetChange = packet;
	elementOffsetChange.vertexLayout.elements[1].byteOffset = sizeof(float) * 2;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state,
		elementOffsetChange);
	NativeDrawPacket preTransformedChange = packet;
	preTransformedChange.vertexLayout.preTransformed = true;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state,
		preTransformedChange);
	NativeDrawPacket semanticChange = packet;
	semanticChange.vertexLayout.elements[1].semantic =
		RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, semanticChange);
	NativeDrawPacket semanticIndexChange = packet;
	semanticIndexChange.vertexLayout.elements[1].semanticIndex = 1;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state,
		semanticIndexChange);
	NativeDrawPacket elementFormatChange = packet;
	elementFormatChange.vertexLayout.elements[0].format =
		RENDER_VERTEX_DATA_FLOAT4;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state,
		elementFormatChange);

	NativeDrawPacket vertexFormatChange = packet;
	vertexFormatChange.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state,
		vertexFormatChange);

	NativeSortedPass pass;
	pass.captured = true;
	pass.identity = 5;
	pass.viewport = RenderViewport(0, 0, 640, 480, 0.0f, 1.0f);
	NativeSortedPass captureChange;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &captureChange);
	NativeSortedPass identityChange = pass;
	identityChange.identity++;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &identityChange);

	NativeSortedPass targetChange = pass;
	targetChange.target.useBackBufferColor =
		!targetChange.target.useBackBufferColor;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &targetChange);
	NativeSortedPass backBufferDepthChange = pass;
	backBufferDepthChange.target.useBackBufferDepth =
		!backBufferDepthChange.target.useBackBufferDepth;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &backBufferDepthChange);
	NativeSortedPass hasColorChange = pass;
	hasColorChange.target.hasColor = !hasColorChange.target.hasColor;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &hasColorChange);
	NativeSortedPass hasDepthChange = pass;
	hasDepthChange.target.hasDepth = !hasDepthChange.target.hasDepth;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &hasDepthChange);
	NativeSortedPass colorResourceChange = pass;
	colorResourceChange.target.color.resource = GpuHandle(22, 1);
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &colorResourceChange);
	NativeSortedPass colorGenerationChange = pass;
	colorGenerationChange.target.color.resource = GpuHandle(0, 1);
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &colorGenerationChange);
	NativeSortedPass colorMipChange = pass;
	colorMipChange.target.color.mip++;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &colorMipChange);
	NativeSortedPass colorSliceChange = pass;
	colorSliceChange.target.color.arraySlice++;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &colorSliceChange);
	NativeSortedPass depthResourceChange = pass;
	depthResourceChange.target.depth.resource = GpuHandle(23, 2);
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &depthResourceChange);
	NativeSortedPass depthMipChange = pass;
	depthMipChange.target.depth.mip++;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &depthMipChange);
	NativeSortedPass depthSliceChange = pass;
	depthSliceChange.target.depth.arraySlice++;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &depthSliceChange);
	NativeSortedPass viewportXChange = pass;
	viewportXChange.viewport.x++;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &viewportXChange);
	NativeSortedPass viewportYChange = pass;
	viewportYChange.viewport.y++;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &viewportYChange);
	NativeSortedPass viewportHeightChange = pass;
	viewportHeightChange.viewport.height++;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &viewportHeightChange);
	NativeSortedPass viewportMinimumDepthChange = pass;
	viewportMinimumDepthChange.viewport.minimumDepth = 0.25f;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &viewportMinimumDepthChange);
	NativeSortedPass viewportMaximumDepthChange = pass;
	viewportMaximumDepthChange.viewport.maximumDepth = 0.75f;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &viewportMaximumDepthChange);

	NativeSortedPass viewportChange = pass;
	viewportChange.viewport.width++;
	CheckKeyDifferenceKeepsSeparateDraws(state, packet, state, packet,
		&pass, &viewportChange);
}

void TestAdjacentSameStateStrideDifferenceDoesNotCoalesce()
{
	const unsigned short indices[] = {0, 1, 2};
	LegacyLogicalState state;
	state.pipeline.shaderBits = 123;
	TestVertex narrow[3] = {};
	TestVertexWide wide[3] = {};
	for (unsigned int corner = 0; corner < 3; ++corner)
	{
		narrow[corner].x = static_cast<float>(corner);
		narrow[corner].z = 8.0f;
		wide[corner].x = static_cast<float>(corner + 10);
		wide[corner].z = 4.0f;
	}
	NativeDrawPacket narrowPacket = MakePacket(3, 3);
	NativeDrawPacket widePacket = MakePacket(3, 3);
	widePacket.vertexStride = sizeof(TestVertexWide);
	widePacket.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
	widePacket.vertexLayout.stride = sizeof(TestVertexWide);
	widePacket.vertexLayout.elementCount = 3;
	widePacket.vertexLayout.elements[2].semantic =
		RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE;
	widePacket.vertexLayout.elements[2].format = RENDER_VERTEX_DATA_FLOAT2;
	widePacket.vertexLayout.elements[2].byteOffset = sizeof(TestVertex);

	NativeSortingRenderer renderer;
	CHECK(renderer.Queue(state, narrowPacket, narrow, sizeof(narrow), indices,
		sizeof(indices), 0) == RENDER_RESULT_OK);
	CHECK(renderer.Queue(state, widePacket, wide, sizeof(wide), indices,
		sizeof(indices), 0) == RENDER_RESULT_OK);
	RecordingSink sink;
	sink.requireHomogeneous = true;
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(renderer.Empty());
	CHECK(RecordedDrawCount(sink) == 2);
}

void TestUnsupportedGeometryStillFailsQueueValidation()
{
	LegacyLogicalState state;
	const NativeDrawPacket packet = MakePacket(3, 3);
	TestVertex vertices[3] = {};
	const unsigned short indices[] = {0, 1, 2};
	NativeSortingRenderer renderer;
	CHECK(renderer.Queue(state, packet, vertices, sizeof(vertices), indices,
		sizeof(indices), 0) == RENDER_RESULT_OK);
	NativeDrawPacket wrongIndexFormat = packet;
	wrongIndexFormat.indexFormat = RENDER_FORMAT_R32_UINT;
	CHECK(renderer.Queue(state, wrongIndexFormat, vertices, sizeof(vertices),
		indices, sizeof(indices), 0) == RENDER_RESULT_INVALID_ARGUMENT);
	NativeDrawPacket wrongTopology = packet;
	wrongTopology.topology = RENDER_PRIMITIVE_LINE_LIST;
	CHECK(renderer.Queue(state, wrongTopology, vertices, sizeof(vertices),
		indices, sizeof(indices), 0) == RENDER_RESULT_INVALID_ARGUMENT);
	RecordingSink sink;
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(RecordedDrawCount(sink) == 1);
}

void QueuePartialMergedDrawAcknowledgementCase(
	NativeSortingRenderer &renderer, const LegacyLogicalState &sharedState,
	const LegacyLogicalState &otherState, const NativeDrawPacket &packet,
	bool mergedRunFirst)
{
	if (mergedRunFirst)
	{
		// Queue the other state first, but sort the shared run ahead of it.
		QueueArbitraryTriangle(renderer, otherState, packet, 10.0f,
			0x33000000U);
		QueueArbitraryTriangle(renderer, sharedState, packet, 7.0f,
			0x22000000U);
		QueueArbitraryTriangle(renderer, sharedState, packet, 9.0f,
			0x11000000U);
		return;
	}

	// Preserve the previously observed standalone-first, merged-retry order.
	QueueArbitraryTriangle(renderer, sharedState, packet, 9.0f,
		0x11000000U);
	QueueArbitraryTriangle(renderer, sharedState, packet, 7.0f,
		0x22000000U);
	QueueArbitraryTriangle(renderer, otherState, packet, 5.0f,
		0x33000000U);
}

unsigned int AcceptedTriangleCount(const CapturedBatch &batch)
{
	size_t acceptedIndexCount = 0;
	for (unsigned int draw = 0; draw < batch.acceptedDrawCount &&
		draw < batch.indexCounts.size(); ++draw)
		acceptedIndexCount += batch.indexCounts[draw];
	return static_cast<unsigned int>(acceptedIndexCount / 3);
}

void CheckPartialMergedDrawAcknowledgementCase(bool mergedRunFirst)
{
	const NativeDrawPacket packet = MakePacket(3, 3);
	LegacyLogicalState sharedState;
	sharedState.pipeline.shaderBits = 700;
	LegacyLogicalState otherState = sharedState;
	otherState.pipeline.shaderBits = 800;
	const unsigned int firstState = mergedRunFirst ?
		sharedState.pipeline.shaderBits : otherState.pipeline.shaderBits;
	const unsigned int tailState = mergedRunFirst ?
		otherState.pipeline.shaderBits : sharedState.pipeline.shaderBits;
	const unsigned int firstIndexCount = mergedRunFirst ? 6 : 3;
	const unsigned int tailIndexCount = mergedRunFirst ? 3 : 6;
	const unsigned int firstAcceptedTriangles = mergedRunFirst ? 2 : 1;

	NativeSortingRenderer baseline;
	QueuePartialMergedDrawAcknowledgementCase(baseline, sharedState,
		otherState, packet, mergedRunFirst);
	RecordingSink baselineSink;
	CHECK(baseline.Flush(baselineSink) == RENDER_RESULT_OK);
	CHECK(baseline.Empty());
	CHECK(baselineSink.calls == 1 && baselineSink.batches.size() == 1);
	CHECK(RecordedDrawCount(baselineSink) == 2);
	if (baselineSink.batches.size() == 1)
	{
		const CapturedBatch &batch = baselineSink.batches[0];
		CHECK(batch.states.size() == 2 && batch.indexCounts.size() == 2);
		if (batch.states.size() == 2 && batch.indexCounts.size() == 2)
		{
			CHECK(batch.states[0] == firstState && batch.states[1] == tailState);
			CHECK(batch.indexCounts[0] == firstIndexCount &&
				batch.indexCounts[1] == tailIndexCount);
		}
		CHECK(batch.acceptedDrawCount == 2);
		CHECK(AcceptedTriangleCount(batch) == 3);
	}

	NativeSortingRenderer retry;
	QueuePartialMergedDrawAcknowledgementCase(retry, sharedState,
		otherState, packet, mergedRunFirst);
	RecordingSink retrySink;
	retrySink.failCall = 1;
	retrySink.acceptedOnFailure = 1;
	CHECK(retry.Flush(retrySink) == RENDER_RESULT_FAILED);
	CHECK(!retry.Empty());
	CHECK(retrySink.calls == 1 && retrySink.batches.size() == 1);
	if (retrySink.batches.size() == 1)
	{
		const CapturedBatch &batch = retrySink.batches[0];
		CHECK(batch.states.size() == 2 && batch.indexCounts.size() == 2);
		if (batch.states.size() == 2 && batch.indexCounts.size() == 2)
		{
			CHECK(batch.states[0] == firstState && batch.states[1] == tailState);
			CHECK(batch.indexCounts[0] == firstIndexCount &&
				batch.indexCounts[1] == tailIndexCount);
		}
		CHECK(batch.acceptedDrawCount == 1);
		CHECK(AcceptedTriangleCount(batch) == firstAcceptedTriangles);
	}

	retrySink.failCall = 0;
	CHECK(retry.Flush(retrySink) == RENDER_RESULT_OK);
	CHECK(retry.Empty());
	CHECK(retrySink.calls == 2 && retrySink.batches.size() == 2);
	if (retrySink.batches.size() == 2)
	{
		const CapturedBatch &batch = retrySink.batches[1];
		CHECK(batch.states.size() == 1 && batch.indexCounts.size() == 1);
		if (batch.states.size() == 1 && batch.indexCounts.size() == 1)
		{
			CHECK(batch.states[0] == tailState);
			CHECK(batch.indexCounts[0] == tailIndexCount);
		}
		CHECK(batch.acceptedDrawCount == 1);
		CHECK(AcceptedTriangleCount(batch) == tailIndexCount / 3);
	}

	std::vector<CapturedDraw> expected, actual;
	CHECK(CaptureAcceptedTriangleStream(baselineSink, expected));
	CHECK(CaptureAcceptedTriangleStream(retrySink, actual));
	CHECK(expected.size() == 3 && actual.size() == 3);
	CHECK(SameAcceptedDrawStream(expected, actual));
}

void TestPartialMergedDrawAcknowledgementAcrossSources()
{
	CheckPartialMergedDrawAcknowledgementCase(true);
	CheckPartialMergedDrawAcknowledgementCase(false);
}

void TestCoalescedRunsResetAcrossR16ChunksAndRetry()
{
	const unsigned int trianglesPerSource = 10923;
	const unsigned short triangleIndices[] = {0, 1, 2};
	const std::vector<unsigned short> indices(trianglesPerSource * 3,
		triangleIndices[0]);
	std::vector<unsigned short> sourceIndices = indices;
	for (size_t triangle = 0; triangle < trianglesPerSource; ++triangle)
	{
		sourceIndices[triangle * 3 + 1] = triangleIndices[1];
		sourceIndices[triangle * 3 + 2] = triangleIndices[2];
	}
	TestVertex firstVertices[3] = {};
	TestVertex secondVertices[3] = {};
	for (unsigned int corner = 0; corner < 3; ++corner)
	{
		firstVertices[corner].x = static_cast<float>(corner);
		firstVertices[corner].z = 8.0f;
		firstVertices[corner].color = 0x11000000U + corner;
		secondVertices[corner].x = static_cast<float>(corner + 10);
		secondVertices[corner].z = 7.0f;
		secondVertices[corner].color = 0x22000000U + corner;
	}
	const NativeDrawPacket packet = MakePacket(3,
		static_cast<unsigned int>(sourceIndices.size()));
	LegacyLogicalState state;
	state.pipeline.shaderBits = 99;

	NativeSortingRenderer baseline;
	CHECK(baseline.Queue(state, packet, firstVertices, sizeof(firstVertices),
		sourceIndices.data(), sourceIndices.size() * sizeof(unsigned short),
		0) == RENDER_RESULT_OK);
	CHECK(baseline.Queue(state, packet, secondVertices, sizeof(secondVertices),
		sourceIndices.data(), sourceIndices.size() * sizeof(unsigned short),
		0) == RENDER_RESULT_OK);
	RecordingSink baselineSink;
	CHECK(baseline.Flush(baselineSink) == RENDER_RESULT_OK);
	CHECK(baselineSink.calls == 2 && RecordedDrawCount(baselineSink) == 2);
	if (baselineSink.batches.size() == 2)
	{
		CHECK(baselineSink.batches[0].states.size() == 1);
		CHECK(baselineSink.batches[0].indexCounts[0] == 65535);
		CHECK(baselineSink.batches[0].vertexOffsets[0] == 0);
		CHECK(baselineSink.batches[0].vertexCounts[0] == 6);
		CHECK(baselineSink.batches[1].states.size() == 1);
		CHECK(baselineSink.batches[1].indexCounts[0] == 3);
	}

	NativeSortingRenderer retry;
	CHECK(retry.Queue(state, packet, firstVertices, sizeof(firstVertices),
		sourceIndices.data(), sourceIndices.size() * sizeof(unsigned short),
		0) == RENDER_RESULT_OK);
	CHECK(retry.Queue(state, packet, secondVertices, sizeof(secondVertices),
		sourceIndices.data(), sourceIndices.size() * sizeof(unsigned short),
		0) == RENDER_RESULT_OK);
	RecordingSink retrySink;
	retrySink.failCall = 2;
	retrySink.acceptedOnFailure = 0;
	CHECK(retry.Flush(retrySink) == RENDER_RESULT_FAILED);
	CHECK(!retry.Empty());
	CHECK(NativeSortingRendererTestLastOffsetResets() == 2);
	CHECK(retrySink.batches.size() == 2 &&
		retrySink.batches[0].acceptedDrawCount == 1 &&
		retrySink.batches[1].acceptedDrawCount == 0);

	retrySink.failCall = 0;
	CHECK(retry.Flush(retrySink) == RENDER_RESULT_OK);
	CHECK(retry.Empty());
	CHECK(retrySink.batches.size() == 3 &&
		retrySink.batches[2].states.size() == 1 &&
		retrySink.batches[2].indexCounts[0] == 3);
	std::vector<CapturedDraw> expected, actual;
	CHECK(CaptureAcceptedTriangleStream(baselineSink, expected));
	CHECK(CaptureAcceptedTriangleStream(retrySink, actual));
	CHECK(expected.size() == trianglesPerSource * 2);
	CHECK(expected.size() == actual.size());
	CHECK(SameAcceptedTriangleVertexStream(expected, actual));
}

void TestLinearOffsetWorkspaceAlternatingLayouts()
{
	NativeSortingRenderer renderer;
	const unsigned int count = 257;
	const unsigned short indices[] = {0, 1, 2};
	for (unsigned int node = 0; node < count; ++node)
	{
		TestVertex vertices[3] = {};
		for (unsigned int i = 0; i < 3; ++i) vertices[i].z = static_cast<float>(node);
		NativeDrawPacket packet = MakePacket(3, 3);
		if (node & 1U) packet.vertexLayout.elementCount = 1;
		LegacyLogicalState state;
		state.pipeline.shaderBits = node;
		CHECK(renderer.Queue(state, packet, vertices, sizeof(vertices), indices,
			sizeof(indices), 0) == RENDER_RESULT_OK);
	}
	RecordingSink sink;
	sink.requireHomogeneous = true;
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.calls == count);
	CHECK(NativeSortingRendererTestLastOffsetInitializations() == count);
	CHECK(NativeSortingRendererTestLastOffsetResets() == count - 1);
	CHECK(NativeSortingRendererTestLastFlushWorkspaceCapacityBytes() <= 24ULL * 1024ULL * 1024ULL);
	std::vector<CapturedDraw> stream;
	CHECK(CaptureAcceptedTriangleStream(sink, stream) && stream.size() == count);
	for (size_t i = 0; i < stream.size(); ++i) CHECK(stream[i].state == i);
}

// Capture every state value varied by this fixture as bytes without relying
// on padding in LegacyLogicalState. Batch geometry already captures exact
// packet offsets/counts, indices and all uploaded vertex bytes.
class PreparationContractSink : public PassRecordingSink
{
public:
	std::vector<std::vector<unsigned char> > stateBytes;
	RenderResult SubmitNativeSortedPassBatch(const NativeSortedPass &pass,
		const NativeSortedDraw *draws, unsigned int drawCount,
		const void *vertices, size_t vertexBytes, const void *indices,
		size_t indexBytes, unsigned int *accepted) override
	{
		std::vector<unsigned char> bytes;
		for (unsigned int i = 0; i < drawCount; ++i)
		{
			const LegacyLogicalState &state = draws[i].state;
			Append(bytes, &state.pipeline.shaderBits, sizeof(state.pipeline.shaderBits));
			Append(bytes, &state.pipeline.alphaReference, sizeof(state.pipeline.alphaReference));
			Append(bytes, &state.pipeline.alphaTestEnable, sizeof(state.pipeline.alphaTestEnable));
			Append(bytes, &state.pipeline.clipPlaneEnableMask, sizeof(state.pipeline.clipPlaneEnableMask));
			Append(bytes, &state.constants.clipPlanes[0], sizeof(state.constants.clipPlanes[0]));
			Append(bytes, &draws[i].packet.vertexFormat, sizeof(draws[i].packet.vertexFormat));
			const RenderVertexLayout &layout = draws[i].packet.vertexLayout;
			Append(bytes, &layout.elementCount, sizeof(layout.elementCount));
			for (unsigned int e = 0; e < layout.elementCount; ++e)
			{
				Append(bytes, &layout.elements[e].semantic, sizeof(layout.elements[e].semantic));
				Append(bytes, &layout.elements[e].semanticIndex, sizeof(layout.elements[e].semanticIndex));
				Append(bytes, &layout.elements[e].format, sizeof(layout.elements[e].format));
				Append(bytes, &layout.elements[e].byteOffset, sizeof(layout.elements[e].byteOffset));
			}
			Append(bytes, state.constants.world.values, sizeof(state.constants.world.values));
			Append(bytes, state.constants.view.values, sizeof(state.constants.view.values));
			Append(bytes, &state.constants.material.diffuse, sizeof(state.constants.material.diffuse));
			Append(bytes, &state.texturePresenceMask, sizeof(state.texturePresenceMask));
		}
		stateBytes.push_back(bytes);
		return PassRecordingSink::SubmitNativeSortedPassBatch(pass, draws, drawCount,
			vertices, vertexBytes, indices, indexBytes, accepted);
	}
private:
	static void Append(std::vector<unsigned char> &bytes, const void *value, size_t size)
	{
		const unsigned char *first = static_cast<const unsigned char *>(value);
		bytes.insert(bytes.end(), first, first + size);
	}
};

void QueuePreparationBatchFixture(NativeSortingRenderer &renderer,
	unsigned int sources, unsigned int trianglesPerSource, bool oversized)
{
	NativeSortedPass pass;
	pass.captured = true;
	pass.identity = 991;
	pass.viewport.width = 1920;
	pass.viewport.height = 1080;
	for (unsigned int node = 0; node < sources; ++node)
	{
		LegacyLogicalState state;
		state.pipeline.shaderBits = 5000 + node;
		state.pipeline.alphaReference = node % 255;
		state.pipeline.alphaTestEnable = node % 2 != 0;
		state.texturePresenceMask = node % 4;
		state.constants.material.diffuse.x = static_cast<float>(node % 7) / 8.0f;
		// Some common-Z descriptors, some full transforms. Repeated values
		// deliberately generate equal-depth ties across batch boundaries.
		if (node % 3 != 0)
		{
			state.constants.world.values[2] = 0.5f;
			state.constants.view.values[6] = -0.25f;
			state.constants.world.values[14] = static_cast<float>(node % 5);
		}
		TestVertexWide vertices[9] = {};
		for (unsigned int i = 0; i < 9; ++i)
		{
			vertices[i].x = static_cast<float>(i % 3);
			vertices[i].y = static_cast<float>((i / 3) % 2);
			vertices[i].z = static_cast<float>(node % 5);
			vertices[i].color = node * 16 + i;
			vertices[i].u = static_cast<float>(i) / 16.0f;
			vertices[i].v = static_cast<float>(node % 9) / 16.0f;
		}
		const unsigned int count = oversized && node == 1 ? 65536U : trianglesPerSource;
		std::vector<unsigned short> indices(count * 3);
		for (unsigned int i = 0; i < indices.size(); ++i)
			indices[i] = static_cast<unsigned short>(5 + i % 9);
		NativeDrawPacket packet = MakePacket(9, count * 3);
		packet.minimumVertexIndex = 5;
		std::vector<unsigned char> packed;
		if (node % 2 != 0)
		{
			packet.vertexStride = sizeof(TestVertexWide);
			packet.vertexLayout.stride = sizeof(TestVertexWide);
			packet.vertexLayout.elementCount = 3;
			packet.vertexLayout.elements[2].semantic = RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE;
			packet.vertexLayout.elements[2].semanticIndex = 0;
			packet.vertexLayout.elements[2].format = RENDER_VERTEX_DATA_FLOAT2;
			packet.vertexLayout.elements[2].byteOffset = sizeof(TestVertex);
		}
		for (unsigned int i = 0; i < 9; ++i)
		{
			const unsigned char *first = reinterpret_cast<const unsigned char *>(&vertices[i]);
			packed.insert(packed.end(), first, first + packet.vertexStride);
		}
		GameBoundingSphere sphere = {};
		sphere.centerZ = static_cast<float>(static_cast<int>(node % 7) - 3);
		sphere.radius = 1.0f;
		CHECK(renderer.Queue(state, packet, packed.data(), packed.size(),
			indices.data(), indices.size() * sizeof(unsigned short),
			node % 4 == 0 ? &sphere : 0, &pass) == RENDER_RESULT_OK);
	}
}

void CheckPreparationContractSinks(const PreparationContractSink &reference,
	const PreparationContractSink &batched)
{
	CHECK(reference.batches.size() == batched.batches.size());
	for (size_t i = 0; i < reference.batches.size() && i < batched.batches.size(); ++i)
		CHECK(SameCapturedBatchBytes(reference.batches[i], batched.batches[i]));
	CHECK(reference.stateBytes == batched.stateBytes);
	CHECK(reference.passIdentities == batched.passIdentities);
	CHECK(reference.targets == batched.targets);
	CHECK(reference.viewports.size() == batched.viewports.size());
	for (size_t i = 0; i < reference.viewports.size() && i < batched.viewports.size(); ++i)
	{
		CHECK(reference.viewports[i].width == batched.viewports[i].width);
		CHECK(reference.viewports[i].height == batched.viewports[i].height);
		CHECK(reference.viewports[i].x == batched.viewports[i].x);
		CHECK(reference.viewports[i].y == batched.viewports[i].y);
		CHECK(reference.viewports[i].minimumDepth == batched.viewports[i].minimumDepth);
		CHECK(reference.viewports[i].maximumDepth == batched.viewports[i].maximumDepth);
	}
}

void TestPackedRunBoundariesAndEveryRetryPrefix()
{
	auto queue = [](NativeSortingRenderer &renderer)
	{
		const NativeDrawPacket packet = MakePacket(3, 3);
		LegacyLogicalState state;
		state.pipeline.shaderBits = 7;
		QueueArbitraryTriangle(renderer, state, packet, 1, 100);

		// The first two triangles from this source need rebasing when a
		// second source joins their run. Its last triangle starts a local run.
		std::vector<TestVertex> vertices;
		MakeVertices(vertices, {2, 2, 2, 3, 3, 3, 6, 6, 6});
		QueueOne(renderer, 9, vertices, {0, 1, 2, 3, 4, 5, 6, 7, 8}, nullptr);
		state.pipeline.shaderBits = 9;
		QueueArbitraryTriangle(renderer, state, packet, 4, 400);
		state.pipeline.shaderBits = 11;
		QueueArbitraryTriangle(renderer, state, packet, 5, 500);

		// Split the chunk early and reuse a longer index buffer for one triangle.
		NativeDrawPacket other = packet;
		other.vertexLayout.elementCount = 1;
		QueueArbitraryTriangle(renderer, state, other, 7, 700);
	};
	NativeSortingRenderer reference;
	queue(reference);
	RecordingSink baseline;
	CHECK(reference.Flush(baseline) == RENDER_RESULT_OK && reference.Empty());
	CHECK(baseline.batches.size() == 2);
	if (baseline.batches.size() != 2)
		return;
	const CapturedBatch &first = baseline.batches[0];
	CHECK(first.states == std::vector<unsigned int>({7, 9, 11, 9}));
	CHECK(first.startIndices == std::vector<unsigned int>({0, 3, 12, 15}));
	CHECK(first.indexCounts == std::vector<unsigned int>({3, 9, 3, 3}));
	CHECK(first.vertexCounts == std::vector<unsigned int>({3, 15, 3, 9}));
	CHECK(first.vertexOffsets == std::vector<unsigned int>(
		{0, 0, 15 * sizeof(TestVertex), 3 * sizeof(TestVertex)}));
	CHECK(first.indices == std::vector<unsigned short>(
		{0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 13, 14, 0, 1, 2, 6, 7, 8}));
	CHECK(baseline.batches[1].indices == std::vector<unsigned short>({0, 1, 2}));
	std::vector<CapturedDraw> expected;
	CHECK(CaptureAcceptedTriangleStream(baseline, expected) && expected.size() == 7);
	for (unsigned int accepted = 0; accepted <= 4; ++accepted)
	{
		NativeSortingRenderer renderer;
		queue(renderer);
		RecordingSink sink;
		sink.failCall = 1;
		sink.acceptedOnFailure = accepted;
		CHECK(renderer.Flush(sink) == RENDER_RESULT_FAILED);
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
		std::vector<CapturedDraw> actual;
		CHECK(CaptureAcceptedTriangleStream(sink, actual));
		CHECK(SameAcceptedDrawStream(expected, actual));
	}
}

void TestCameraSpaceDepthPolicyAndCapturedIndices()
{
	// Check both dispatch policies and the first triangle after a 65535
	// polygon slice. Its offset in the original source cannot fit in R16.
	for (unsigned int count : {16383U, 16384U, 65536U})
	{
		NativeSortingRenderer reference, current;
		LegacyLogicalState state;
		std::vector<TestVertex> vertices;
		MakeVertices(vertices, {1, 1, 1, 2, 2, 2});
		NativeDrawPacket packet = MakePacket(6, count * 3);
		packet.minimumVertexIndex = 65530U;
		std::vector<unsigned short> indices;
		for (unsigned int i = 0; i < count; ++i)
		{
			const unsigned short first = i == count - 1 ? 65530 : 65533;
			indices.push_back(static_cast<unsigned short>(first + 2));
			indices.push_back(first);
			indices.push_back(static_cast<unsigned short>(first + 1));
		}
		for (NativeSortingRenderer *renderer : {&reference, &current})
			CHECK(renderer->Queue(state, packet, vertices.data(),
				vertices.size() * sizeof(TestVertex), indices.data(),
				indices.size() * sizeof(unsigned short), nullptr) == RENDER_RESULT_OK);
		// Repacking must read the immutable capture, never the caller's array.
		std::fill(indices.begin(), indices.end(), 0);
		PreparationContractSink formerSink, currentSink;
		NativeSortingRendererTestUseFormerPreparationReference(true);
		CHECK(reference.Flush(formerSink) == RENDER_RESULT_OK);
		NativeSortingRendererTestUseFormerPreparationReference(false);
		NativeSortingRendererTestSetStream(1);
		CHECK(current.Flush(currentSink) == RENDER_RESULT_OK);
#if defined(_M_X64) || defined(__x86_64__)
		CHECK(NativeSortingRendererTestStreamBatches() == (count == 16383U ? 1U : 0U));
#endif
		NativeSortingRendererTestSetStream(-1);
		CHECK(NativeSortingRendererTestLastParallelBatches() == (count >= 16384U ? 1U : 0U));
		CHECK(NativeSortingRendererTestLastSerialDepthBatches() == (count == 16384U ? 0U : 1U));
		CheckPreparationContractSinks(formerSink, currentSink);

		// Independently check winding, local rebasing and depth order. The
		// last source triangle must be drawn first, even across slice boundaries.
		std::vector<unsigned short> expected;
		expected.insert(expected.end(), {2, 0, 1});
		for (unsigned int i = 1; i < count; ++i)
			expected.insert(expected.end(), {5, 3, 4});
		std::vector<unsigned short> actual;
		for (const CapturedBatch &batch : currentSink.batches)
			actual.insert(actual.end(), batch.indices.begin(), batch.indices.end());
		CHECK(actual == expected);
	}
}

void TestCohortScratchPrefix()
{
	LegacyLogicalState state;
	const NativeDrawPacket packet = MakePacket(3, 3);
	for (unsigned int count : {1u, 3u, 63u, 64u, 65u})
	{
		NativeSortedRun runs[133];
		for (unsigned int i = 0; i < 133; ++i)
			runs[i] = {(i * 17 + 4) % count, i * 16, 3 + i, i * 3, i * 3 + 3};
		for (unsigned int accepted = 0; accepted <= 64; ++accepted)
		{
			std::vector<NativeSortedDraw> reference, compact;
			for (unsigned int i = 0; i < count; ++i)
			{
				reference.emplace_back(state, packet);
				compact.emplace_back(state, packet);
			}
			const NativeSortedBatch ordinary(reference.data(), count, runs, 133);
			const NativeSortedBatch cohort(compact.data(), count, runs, 133);
			for (unsigned int i = 0; i < 64 + accepted; ++i)
				(void)ordinary.Resolve(i);
			cohort.ResolvePrefix(0, 64);
			cohort.ResolvePrefix(64, accepted);
			for (unsigned int i = 0; i < count; ++i)
			{
				const NativeDrawPacket &a = reference[i].packet, &b = compact[i].packet;
				CHECK(a.vertexOffset == b.vertexOffset && a.vertexCount == b.vertexCount &&
					a.startIndex == b.startIndex && a.indexCount == b.indexCount);
			}
		}
	}
}

void TestCohortPartitionTies()
{
	// Every depth is identical, but triangle indices change. Re-sorting a
	// partially processed range after cancellation would change this stream.
	NativeSortingRenderer oracle;
	PreparationContractSink reference;
	NativeSortingRendererTestSetCohort(0);
	QueuePreparationBatchFixture(oracle, 1, 8192, false);
	CHECK(oracle.Flush(reference) == RENDER_RESULT_OK);
	for (int mode : {1, 2, 3})
	{
		NativeSortingRendererTestSetCohort(mode);
		NativeSortingRenderer renderer;
		PreparationContractSink candidate;
		QueuePreparationBatchFixture(renderer, 1, 8192, false);
		CHECK(renderer.Flush(candidate) == RENDER_RESULT_OK);
#if defined(_M_X64) || defined(__x86_64__)
		CHECK(NativeSortingRendererTestPartitionJobs() == 1);
#endif
		CheckPreparationContractSinks(reference, candidate);
	}
	NativeSortingRendererTestSetCohort(-1);
}

void TestBoundedPreparationBatchesMatchFormerPreparationStream()
{
	// The independent parent implementation bypasses new aggregate slicing,
	// descriptor mapping and sourceTriangle reconstruction. Compare its exact
	// captures at descriptor/polygon ceilings and an oversized single source.
	const unsigned int sources[] = {4350, 600, 3};
	const unsigned int counts[] = {1, 128, 3};
	for (unsigned int fixture = 0; fixture < 3; ++fixture)
	{
		PreparationContractSink reference, batched, referenceRetry, batchedRetry;
		NativeSortingRenderer referenceRenderer, batchRenderer, referenceRetryRenderer, batchRetryRenderer;
		QueuePreparationBatchFixture(referenceRenderer, sources[fixture], counts[fixture], fixture == 2);
		QueuePreparationBatchFixture(batchRenderer, sources[fixture], counts[fixture], fixture == 2);
		NativeSortingRendererTestSetCohort(0);
		NativeSortingRendererTestUseFormerPreparationReference(true);
		CHECK(referenceRenderer.Flush(reference) == RENDER_RESULT_OK);
		CHECK(referenceRenderer.Empty());
		NativeSortingRendererTestSetCohort(1);
		NativeSortingRendererTestUseFormerPreparationReference(false);
		CHECK(batchRenderer.Flush(batched) == RENDER_RESULT_OK);
		CHECK(batchRenderer.Empty());
		CHECK(NativeSortingRendererTestLastParallelBatches() > 0);
		CHECK(NativeSortingRendererTestLastFlushWorkspaceCapacityBytes() <= 24ULL * 1024ULL * 1024ULL);
		CheckPreparationContractSinks(reference, batched);
		QueuePreparationBatchFixture(referenceRetryRenderer, sources[fixture], counts[fixture], fixture == 2);
		QueuePreparationBatchFixture(batchRetryRenderer, sources[fixture], counts[fixture], fixture == 2);
		referenceRetry.failCall = batchedRetry.failCall = 1;
		referenceRetry.acceptedOnFailure = batchedRetry.acceptedOnFailure = 1;
		NativeSortingRendererTestSetCohort(0);
		NativeSortingRendererTestUseFormerPreparationReference(true);
		CHECK(referenceRetryRenderer.Flush(referenceRetry) == RENDER_RESULT_FAILED);
		NativeSortingRendererTestSetCohort(1);
		NativeSortingRendererTestUseFormerPreparationReference(false);
		CHECK(batchRetryRenderer.Flush(batchedRetry) == RENDER_RESULT_FAILED);
		CHECK(!referenceRetryRenderer.Empty() && !batchRetryRenderer.Empty());
		referenceRetry.failCall = batchedRetry.failCall = 0;
		NativeSortingRendererTestSetCohort(0);
		NativeSortingRendererTestUseFormerPreparationReference(true);
		CHECK(referenceRetryRenderer.Flush(referenceRetry) == RENDER_RESULT_OK);
		NativeSortingRendererTestSetCohort(1);
		NativeSortingRendererTestUseFormerPreparationReference(false);
		CHECK(batchRetryRenderer.Flush(batchedRetry) == RENDER_RESULT_OK);
		CHECK(referenceRetryRenderer.Empty() && batchRetryRenderer.Empty());
		CheckPreparationContractSinks(referenceRetry, batchedRetry);
		std::vector<CapturedDraw> expected, actual;
		CHECK(CaptureAcceptedTriangleStream(reference, expected));
		CHECK(CaptureAcceptedTriangleStream(batchedRetry, actual));
		CHECK(SameAcceptedDrawStream(expected, actual));
	}
	NativeSortingRendererTestSetCohort(-1);
}

namespace {
namespace sorted_diag = rts::render::sorted_diagnostics;
unsigned int originClockCalls = 0;
uint64_t TestOriginClock() { ++originClockCalls; return 123456; }
class FailureTraceEnvironment
{
public:
    FailureTraceEnvironment() : hadPrevious(getenv("RTS_RENDER_FAILURE_TRACE") != 0),
        previous(hadPrevious ? getenv("RTS_RENDER_FAILURE_TRACE") : "") {}
    ~FailureTraceEnvironment() { set(hadPrevious ? previous.c_str() : 0); }
    void set(const char *value)
    {
#if defined(_WIN32)
        CHECK(_putenv_s("RTS_RENDER_FAILURE_TRACE", value == 0 ? "" : value) == 0);
#else
        CHECK(value == 0 ? unsetenv("RTS_RENDER_FAILURE_TRACE") == 0 :
            setenv("RTS_RENDER_FAILURE_TRACE", value, 1) == 0);
#endif
    }
private:
    bool hadPrevious;
    std::string previous;
};

void TestNonfiniteDepthSnapshot()
{
    FailureTraceEnvironment environment;
    environment.set("metadata-only-no-file");
    const std::vector<unsigned short> indices = {0, 1, 2};
    for (unsigned int scenario = 0; scenario < 2; ++scenario)
    {
        std::vector<TestVertex> vertices;
        MakeVertices(vertices, std::vector<float>(3, scenario == 0 ? 2.0f :
            std::numeric_limits<float>::max()));
        if (scenario == 0) vertices[1].z = std::numeric_limits<float>::quiet_NaN();
        unsigned int expectedXYZ[9];
        for (unsigned int i = 0; i < 3; ++i)
            memcpy(expectedXYZ + i * 3, &vertices[i].x, sizeof(float) * 3);
        NativeSortingRenderer renderer;
        QueueOne(renderer, 41, vertices, indices, 0);
        // Queued immutable bytes must survive a caller changing its source.
        for (unsigned int i = 0; i < 3; ++i) vertices[i].z = 0.0f;
        RecordingSink unused;
        for (unsigned int retry = 0; retry < 2; ++retry)
        {
            sorted_diag::Scope scope(TestOriginClock);
            CHECK(renderer.Flush(unused) == RENDER_RESULT_INVALID_ARGUMENT);
            const sorted_diag::Origin &origin = scope.origin();
            CHECK(origin.present && strcmp(origin.reason, "output-depth") == 0);
            const sorted_diag::DepthSnapshot &depth = origin.depth;
            CHECK(depth.present && depth.bounds == 31U);
            if (!depth.present) continue;
            CHECK(depth.stride == sizeof(TestVertex) && depth.minimum == 0 && depth.vertexCount == 3);
            CHECK(depth.sourceIndices[0] == 0 && depth.sourceIndices[1] == 1 && depth.sourceIndices[2] == 2);
            CHECK(depth.outputIndices[0] == 0 && depth.outputIndices[1] == 1 && depth.outputIndices[2] == 2);
            CHECK(memcmp(depth.xyzBits, expectedXYZ, sizeof(expectedXYZ)) == 0);
            CHECK(depth.commonZ == 1 && depth.batchCount == 1 && depth.descriptorCount == 1);
            CHECK(depth.submittedJobs == 0 && depth.completedJobs == 0 && depth.workerThreadsUsed == 0);
            CHECK(depth.outputSlot == 0 && depth.firstIndex == 0 && depth.outputNode == 0);
            CHECK(depth.zBits[0] == 0 && depth.zBits[1] == 0 && depth.zBits[2] == 0x3f800000U && depth.zBits[3] == 0);
            // Offline scalar reconstruction is test-only. Production capture
            // never changes FP state or computes a second triangle depth.
            float z[3], actual;
            for (unsigned int i = 0; i < 3; ++i) memcpy(&z[i], &depth.xyzBits[i * 3 + 2], sizeof(float));
            memcpy(&actual, &depth.outputZ, sizeof(float));
            const float reference = (z[0] + z[1] + z[2]) / 3.0f;
            if (scenario == 0)
            {
                CHECK(actual != actual && reference != reference);
                CHECK(depth.outputZ == expectedXYZ[5]);
            }
            else
            {
                CHECK(actual == std::numeric_limits<float>::infinity() && actual == reference);
                CHECK(depth.outputZ == 0x7f800000U);
            }
            CHECK(unused.calls == 0 && !renderer.Empty());
            const unsigned int outputBits = depth.outputZ;
            CHECK(sorted_diag::NoteFailure(RENDER_RESULT_FAILED, "later", 9, "later") == RENDER_RESULT_FAILED);
            CHECK(origin.depth.outputZ == outputBits && strcmp(origin.reason, "output-depth") == 0);
        }
    }
    std::vector<TestVertex> vertices;
    MakeVertices(vertices, std::vector<float>(3, std::numeric_limits<float>::quiet_NaN()));
    NativeSortingRenderer disabled;
    QueueOne(disabled, 42, vertices, indices, 0);
    RecordingSink unused;
    environment.set(0);
    {
        sorted_diag::Scope scope(TestOriginClock);
        CHECK(disabled.Flush(unused) == RENDER_RESULT_INVALID_ARGUMENT);
        CHECK(!scope.origin().present && !scope.origin().depth.present);
    }
    environment.set("metadata-only-no-file");
    {
        sorted_diag::Scope scope(TestOriginClock);
        sorted_diag::NoteFailure(RENDER_RESULT_FAILED, "prior", 10, "prior");
        CHECK(disabled.Flush(unused) == RENDER_RESULT_INVALID_ARGUMENT);
        CHECK(strcmp(scope.origin().reason, "prior") == 0 && !scope.origin().depth.present);
        CHECK(unused.calls == 0 && !disabled.Empty());
    }
}

void TestDepthSnapshotMissingBounds()
{
    // The diagnostic reader must not read a second vertex beyond this receipt.
    const float vertex[] = {1.0f, 2.0f, 3.0f};
    const unsigned short indices[] = {0, 1, 2};
    sorted_diag::DepthSnapshot depth;
    memset(&depth, 0, sizeof(depth));
    depth.stride = sizeof(TestVertex); depth.vertexCount = 3;
    sorted_diag::ReadDepthSource(depth, reinterpret_cast<const unsigned char *>(vertex),
        sizeof(vertex), indices, 3, 0);
    CHECK(depth.bounds == 3U && depth.xyzBits[0] == 0x3f800000U);
    CHECK(depth.xyzBits[3] == 0 && depth.xyzBits[6] == 0);
    memset(&depth, 0, sizeof(depth));
    depth.stride = 8; depth.vertexCount = 3;
    sorted_diag::ReadDepthSource(depth, reinterpret_cast<const unsigned char *>(vertex),
        sizeof(vertex), indices, 3, 0);
    CHECK(depth.bounds == 1U && depth.xyzBits[0] == 0);
    memset(&depth, 0, sizeof(depth));
    depth.stride = sizeof(TestVertex); depth.vertexCount = 3;
    sorted_diag::ReadDepthSource(depth, 0, 0, 0, 3, 0);
    CHECK(depth.bounds == 0);
    sorted_diag::ReadDepthSource(depth, 0, 0, indices, 3, static_cast<size_t>(-1));
    CHECK(depth.bounds == 0);
}
void TestSortedFirstOrigin()
{
    using namespace rts::render;
    FailureTraceEnvironment environment;
    environment.set(0);
    originClockCalls = 0;
    CHECK(sorted_diag::ActiveOrigin() == 0);
    {
        sorted_diag::Scope disabled(TestOriginClock);
        CHECK(sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, "disabled", 1, "disabled") == RENDER_RESULT_INVALID_ARGUMENT);
        CHECK(disabled.origin().checked && !disabled.origin().present && originClockCalls == 0);
        environment.set("metadata-only-no-file");
        CHECK(sorted_diag::NoteFailure(RENDER_RESULT_FAILED, "disabled-again", 2, "disabled") == RENDER_RESULT_FAILED);
        CHECK(!disabled.origin().present && originClockCalls == 0);
    }
    CHECK(sorted_diag::ActiveOrigin() == 0);
    {
        sorted_diag::Scope outer(TestOriginClock);
        CHECK(sorted_diag::NoteFailure(RENDER_RESULT_OK, "success", 3, "success") == RENDER_RESULT_OK);
        CHECK(!outer.origin().checked && originClockCalls == 0);
        sorted_diag::Origin *active = sorted_diag::ActiveOrigin();
        {
            sorted_diag::Scope nested;
            CHECK(sorted_diag::ActiveOrigin() == active);
            CHECK(sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, "leaf", 4, "first", 7, 8) == RENDER_RESULT_INVALID_ARGUMENT);
        }
        CHECK(sorted_diag::ActiveOrigin() == active);
        CHECK(sorted_diag::NoteFailure(RENDER_RESULT_FAILED, "propagation", 5, "later") == RENDER_RESULT_FAILED);
        CHECK(outer.origin().result == RENDER_RESULT_INVALID_ARGUMENT && outer.origin().site == 4);
        CHECK(strcmp(outer.origin().caller, "leaf") == 0 && strcmp(outer.origin().reason, "first") == 0);
        CHECK(outer.origin().values[0] == 7 && outer.origin().values[1] == 8);
        CHECK(outer.origin().qpc == 123456 && originClockCalls == 1);
    }
    CHECK(sorted_diag::ActiveOrigin() == 0);

    std::vector<TestVertex> vertices;
    MakeVertices(vertices, std::vector<float>(3, 2.0f));
    const std::vector<unsigned short> indices = {0, 1, 2};
    NativeSortingRenderer oneShot, retry;
    QueueOne(oneShot, 11, vertices, indices, 0); QueueOne(oneShot, 12, vertices, indices, 0);
    QueueOne(retry, 11, vertices, indices, 0); QueueOne(retry, 12, vertices, indices, 0);
    RecordingSink expected, actual;
    CHECK(oneShot.Flush(expected) == RENDER_RESULT_OK);
    actual.failCall = 1; actual.acceptedOnFailure = 1;
    {
        sorted_diag::Scope failure;
        CHECK(retry.Flush(actual) == RENDER_RESULT_FAILED);
        CHECK(failure.origin().present && strcmp(failure.origin().reason, "sink-return") == 0);
        CHECK(failure.origin().values[0] == 2 && failure.origin().values[1] == 1);
        CHECK(!retry.Empty());
    }
    actual.failCall = 0;
    CHECK(retry.Flush(actual) == RENDER_RESULT_OK && retry.Empty());
    std::vector<CapturedDraw> expectedDraws, actualDraws;
    CHECK(CaptureAcceptedTriangleStream(expected, expectedDraws));
    CHECK(CaptureAcceptedTriangleStream(actual, actualDraws));
    CHECK(SameAcceptedDrawStream(expectedDraws, actualDraws));

    NativeSortingRenderer invalid;
    LegacyLogicalState state;
    state.constants.world.values[0] = std::numeric_limits<float>::infinity();
    NativeDrawPacket packet = MakePacket(3, 3);
    CHECK(invalid.Queue(state, packet, vertices.data(), vertices.size() * sizeof(TestVertex),
        indices.data(), indices.size() * sizeof(unsigned short), 0) == RENDER_RESULT_OK);
    RecordingSink unused;
    {
        sorted_diag::Scope failure;
        CHECK(invalid.Flush(unused) == RENDER_RESULT_INVALID_ARGUMENT);
        CHECK(failure.origin().present && strcmp(failure.origin().reason, "node-world-view") == 0);
        CHECK(failure.origin().values[1] == 0 && failure.origin().values[2] == 1);
        CHECK(unused.calls == 0 && !invalid.Empty());
    }
    CHECK(sorted_diag::ActiveOrigin() == 0);
}
} // namespace
void QueueCoalescedDrawReserveFixture(NativeSortingRenderer &renderer,
	unsigned int triangleCount)
{
	// Thousands of same-source triangles form one draw. A second small source
	// forms another draw so a positive partial-prefix failure can also be tested.
	const unsigned short corners[] = {0, 1, 2};
	for (unsigned int source = 0; source < 2; ++source)
	{
		const unsigned int count = source == 0 ? triangleCount : 1;
		std::vector<unsigned short> indices(count * 3);
		for (size_t i = 0; i < indices.size(); ++i)
			indices[i] = corners[i % 3];
		std::vector<TestVertex> vertices(3);
		for (unsigned int corner = 0; corner < 3; ++corner)
		{
			vertices[corner].x = static_cast<float>(corner);
			vertices[corner].y = static_cast<float>(source);
			vertices[corner].z = static_cast<float>(source);
			vertices[corner].color = 0xff000000U + source * 16 + corner;
		}
		QueueOne(renderer, 12000 + source, vertices, indices, 0);
	}
}

void TestRepeatedEmitterPacketsAndRetry()
{
	struct Sink : RecordingSink
	{
		RenderResult SubmitNativeSortedPassRuns(const NativeSortedPass &pass,
			const NativeSortedBatch &batch, const void *vertices, size_t vertexBytes,
			const void *indices, size_t indexBytes, unsigned int *accepted) override
		{
			const unsigned int first = calls ? 17U : 0U;
			// Three ordinary bindings, with two additional packets on each
			// one-off change (the change and return to the old binding).
			CHECK(batch.sourceCount == (first ? 7U : 9U) && batch.drawCount == 96 - first);
			for (unsigned int i = 0; i < batch.drawCount; ++i)
			{
				const NativeSortedDraw *draw = batch.Resolve(i);
				if (!draw) return RENDER_RESULT_INVALID_ARGUMENT;
				const unsigned int n = i + first;
				CHECK(draw->state.pipeline.shaderBits == 40 + n % 3);
				CHECK(draw->packet.textures[0] == GpuHandle(17, n == 31 ? 6 : 5));
				CHECK(draw->packet.textures[1] == GpuHandle(n == 62 ? 20 : 19, 1));
				CHECK(draw->packet.vertexLayout.elements[15].byteOffset == (n == 12 ? 8U : 0U));
				CHECK(draw->packet.startIndex == i * 3 && draw->packet.indexCount == 3);
				CHECK(draw->packet.vertexOffset == i * 3 * sizeof(TestVertex));
			}
			return NativeSortedGeometrySink::SubmitNativeSortedPassRuns(pass, batch,
				vertices, vertexBytes, indices, indexBytes, accepted);
		}
	} sink;
	NativeSortingRenderer renderer;
	NativeSortingRendererTestResetStateCounts();
	LegacyLogicalState state;
	state.texturePresenceMask = 3;
	NativeDrawPacket packet = MakePacket(3, 3);
	packet.texturePresenceMask = 3;
	for (unsigned int i = 0; i < 96; ++i)
	{
		state.pipeline.shaderBits = 40 + i % 3;
		packet.textures[0] = GpuHandle(17, i == 31 ? 6 : 5);
		packet.textures[1] = GpuHandle(i == 62 ? 20 : 19, 1);
		packet.vertexLayout.elements[15].byteOffset = i == 12 ? 8 : 0;
		QueueArbitraryTriangle(renderer, state, packet, static_cast<float>(i), 10 * i);
	}
	CHECK(NativeSortingRendererTestStateHits() == 93);
	sink.failCall = 1;
	sink.acceptedOnFailure = 17;
	CHECK(renderer.Flush(sink) == RENDER_RESULT_FAILED && !renderer.Empty());
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
	std::vector<CapturedDraw> stream;
	CHECK(CaptureAcceptedDrawStream(sink, stream) && stream.size() == 96);
	for (unsigned int i = 0; i < stream.size(); ++i)
	{
		TestVertex vertex;
		CHECK(stream[i].referencedVertices.size() == 3 * sizeof(vertex));
		if (stream[i].referencedVertices.size() < sizeof(vertex)) continue;
		memcpy(&vertex, stream[i].referencedVertices.data(), sizeof(vertex));
		CHECK(stream[i].state == 40 + i % 3 && vertex.color == 10 * i);
	}
}

void TestCompactInterleavedRunsAndPrefixRetry()
{
	class CompactSink : public RecordingSink
	{
	public:
		RenderResult SubmitNativeSortedPassRuns(const NativeSortedPass &pass,
			const NativeSortedBatch &batch, const void *vertices, size_t vertexBytes,
			const void *indices, size_t indexBytes, unsigned int *accepted) override
		{
			const unsigned int first = calls == 0 ? 0 : 17;
			CHECK(batch.sourceCount == 2 && batch.drawCount == 64 - first);
			CHECK(batch.runs && !batch.Resolve(batch.drawCount));
			if (!batch.runs || batch.sourceCount != 2)
				return RENDER_RESULT_INVALID_ARGUMENT;
			// Resolve backwards, then replay forwards through the compatibility
			// adapter. Neither access order may overwrite the immutable ranges.
			for (unsigned int end = batch.drawCount; end; --end)
			{
				const unsigned int i = end - 1;
				const NativeSortedDraw *draw = batch.Resolve(i);
				CHECK(draw == &batch.sources[i % 2]);
				if (!draw) return RENDER_RESULT_INVALID_ARGUMENT;
				CHECK(draw->state.pipeline.shaderBits == 170 + (first + i) % 2);
				CHECK(draw->packet.startIndex == i * 3 && draw->packet.indexCount == 3);
				CHECK(draw->packet.vertexOffset == (i % 2) * 96 * sizeof(TestVertex));
				CHECK(draw->packet.vertexCount == 96 && draw->packet.indexed);
				CHECK(draw->packet.minimumVertexIndex == 0 && draw->packet.baseVertex == 0);
			}
			return NativeSortedGeometrySink::SubmitNativeSortedPassRuns(pass, batch,
				vertices, vertexBytes, indices, indexBytes, accepted);
		}
	} sink;

	NativeSortingRenderer renderer;
	std::vector<TestVertex> vertices[2];
	std::vector<unsigned short> indices(96);
	for (unsigned int source = 0; source < 2; ++source)
	{
		vertices[source].resize(96);
		for (unsigned int i = 0; i < 96; ++i)
		{
			const unsigned int depth = 2 * (i / 3) + source;
			vertices[source][i] = {static_cast<float>(i), static_cast<float>(source),
				static_cast<float>(depth), 0xff000000U + depth};
			indices[i] = static_cast<unsigned short>(i);
		}
		QueueOne(renderer, 170 + source, vertices[source], indices, 0);
	}
	sink.failCall = 1;
	sink.acceptedOnFailure = 17;
	CHECK(renderer.Flush(sink) == RENDER_RESULT_FAILED && !renderer.Empty());
	const unsigned long long retained = NativeSortingRendererTestLastPostTrimDrawBytes();
	CHECK(retained >= 2 * sizeof(NativeSortedDraw) + 64 * sizeof(NativeSortedRun));
	CHECK(retained < 32 * sizeof(NativeSortedDraw));
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
	CHECK(sink.calls == 2);
	std::vector<CapturedDraw> stream;
	CHECK(CaptureAcceptedDrawStream(sink, stream));
	CHECK(stream.size() == 64);
	for (unsigned int i = 0; i < stream.size() && i < 64; ++i)
	{
		const unsigned int offset = (i / 2) * 3;
		CHECK(stream[i].state == 170 + i % 2);
		CHECK(stream[i].indices.size() == 3 &&
			memcmp(stream[i].indices.data(), &indices[offset], 3 * sizeof(unsigned short)) == 0);
		CHECK(stream[i].referencedVertices.size() == 3 * sizeof(TestVertex) &&
			memcmp(stream[i].referencedVertices.data(), &vertices[i % 2][offset],
				3 * sizeof(TestVertex)) == 0);
	}
}

void TestDrawReserveHintRetainsCoalescedCapacityAndExactRetryBytes()
{
	const unsigned long long budget = 24ULL * 1024ULL * 1024ULL;
	const unsigned int maximumChunkTriangles = 65535U / 3U;
	// The former upper-bound reserve budgets one packet and one complete
	// state for every triangle. Both vectors count toward the live budget.
	const size_t bytesPerDraw = sizeof(NativeSortedDraw) + sizeof(LegacyLogicalState);
	const unsigned long long threshold = budget / bytesPerDraw + 1;
	CHECK(threshold + 1 <= maximumChunkTriangles);
	if (threshold + 1 > maximumChunkTriangles)
		return;
	const unsigned int triangleCount = static_cast<unsigned int>(threshold);
	CHECK(static_cast<unsigned long long>(triangleCount + 1) *
		bytesPerDraw > budget);

	NativeSortingRenderer formerRenderer, hintRenderer;
	RecordingSink formerSink, hintSink;
	QueueCoalescedDrawReserveFixture(formerRenderer, triangleCount);
	QueueCoalescedDrawReserveFixture(hintRenderer, triangleCount);
	NativeSortingRendererTestUseFormerPreparationReference(true);
	NativeSortingRendererTestUseFormerDrawReserveReference(true);
	CHECK(formerRenderer.Flush(formerSink) == RENDER_RESULT_OK);
	NativeSortingRendererTestUseFormerDrawReserveReference(false);
	NativeSortingRendererTestUseFormerPreparationReference(false);
	CHECK(formerRenderer.Empty());
	CHECK(NativeSortingRendererTestLastPreTrimDrawBytes() > budget);
	CHECK(NativeSortingRendererTestLastPreTrimCapacityBytes() ==
		NativeSortingRendererTestLastIndependentPreTrimCapacityBytes());
	CHECK(NativeSortingRendererTestLastPostTrimDrawBytes() == 0);
	CHECK(formerSink.batches.size() == 1 && formerSink.batches[0].acceptedDrawCount == 2);

	CHECK(hintRenderer.Flush(hintSink) == RENDER_RESULT_OK);
	CHECK(hintRenderer.Empty());
	const unsigned long long warmDrawBytes = NativeSortingRendererTestLastPostTrimDrawBytes();
	const unsigned long long warmWorkspaceBytes = NativeSortingRendererTestLastFlushWorkspaceCapacityBytes();
	// The two current draws borrow pinned snapshots. The workspace retains
	// two packets and their ranges, without two complete logical states.
	CHECK(warmDrawBytes >= 2 * sizeof(NativeSortedDraw));
	CHECK(warmDrawBytes < 2 * bytesPerDraw);
	CHECK(NativeSortingRendererTestLastPreTrimDrawBytes() == warmDrawBytes);
	CHECK(NativeSortingRendererTestLastPreTrimCapacityBytes() ==
		NativeSortingRendererTestLastIndependentPreTrimCapacityBytes());
	CHECK(NativeSortingRendererTestLastPreTrimCapacityBytes() <= budget);
	CHECK(warmWorkspaceBytes <= budget);
	CHECK(hintSink.batches.size() == formerSink.batches.size());
	if (hintSink.batches.size() == 1 && formerSink.batches.size() == 1)
		CHECK(SameCapturedBatchBytes(formerSink.batches[0], hintSink.batches[0]));

	// A second identical Flush retains the warmed capacity and exact upload.
	QueueCoalescedDrawReserveFixture(hintRenderer, triangleCount);
	CHECK(hintRenderer.Flush(hintSink) == RENDER_RESULT_OK);
	CHECK(hintRenderer.Empty());
	CHECK(NativeSortingRendererTestLastPostTrimDrawBytes() == warmDrawBytes);
	CHECK(NativeSortingRendererTestLastPreTrimDrawBytes() == warmDrawBytes);
	CHECK(NativeSortingRendererTestLastFlushWorkspaceCapacityBytes() == warmWorkspaceBytes);
	CHECK(NativeSortingRendererTestLastFlushPreparedGrowthCount() == 0);
	CHECK(hintSink.batches.size() == 2);
	if (hintSink.batches.size() == 2 && formerSink.batches.size() == 1)
		CHECK(SameCapturedBatchBytes(formerSink.batches[0], hintSink.batches[1]));

	NativeSortingRenderer formerRetryRenderer, hintRetryRenderer;
	RecordingSink formerRetrySink, hintRetrySink;
	QueueCoalescedDrawReserveFixture(formerRetryRenderer, triangleCount);
	QueueCoalescedDrawReserveFixture(hintRetryRenderer, triangleCount);
	formerRetrySink.failCall = hintRetrySink.failCall = 1;
	formerRetrySink.acceptedOnFailure = hintRetrySink.acceptedOnFailure = 1;
	NativeSortingRendererTestUseFormerPreparationReference(true);
	NativeSortingRendererTestUseFormerDrawReserveReference(true);
	CHECK(formerRetryRenderer.Flush(formerRetrySink) == RENDER_RESULT_FAILED);
	NativeSortingRendererTestUseFormerDrawReserveReference(false);
	NativeSortingRendererTestUseFormerPreparationReference(false);
	CHECK(hintRetryRenderer.Flush(hintRetrySink) == RENDER_RESULT_FAILED);
	CHECK(!formerRetryRenderer.Empty() && !hintRetryRenderer.Empty());
	CHECK(NativeSortingRendererTestLastPreTrimCapacityBytes() <= budget);
	CHECK(NativeSortingRendererTestLastPostTrimDrawBytes() == warmDrawBytes);
	formerRetrySink.failCall = hintRetrySink.failCall = 0;
	NativeSortingRendererTestUseFormerPreparationReference(true);
	NativeSortingRendererTestUseFormerDrawReserveReference(true);
	CHECK(formerRetryRenderer.Flush(formerRetrySink) == RENDER_RESULT_OK);
	NativeSortingRendererTestUseFormerDrawReserveReference(false);
	NativeSortingRendererTestUseFormerPreparationReference(false);
	CHECK(hintRetryRenderer.Flush(hintRetrySink) == RENDER_RESULT_OK);
	CHECK(formerRetryRenderer.Empty() && hintRetryRenderer.Empty());
	CHECK(NativeSortingRendererTestLastPostTrimDrawBytes() == warmDrawBytes);
	CHECK(formerRetrySink.batches.size() == hintRetrySink.batches.size());
	for (size_t i = 0; i < formerRetrySink.batches.size() && i < hintRetrySink.batches.size(); ++i)
		CHECK(SameCapturedBatchBytes(formerRetrySink.batches[i], hintRetrySink.batches[i]));
	std::vector<CapturedDraw> expected, actual;
	CHECK(CaptureAcceptedDrawStream(formerSink, expected));
	CHECK(CaptureAcceptedDrawStream(hintRetrySink, actual));
	CHECK(SameAcceptedDrawStream(expected, actual));
}


void MakePoolFixture(std::vector<TestVertex> &vertices,
	std::vector<unsigned short> &indices, unsigned int count, float depth,
	unsigned int color)
{
	vertices.resize(count);
	indices.resize(count);
	for (unsigned int i = 0; i < count; ++i)
	{
		vertices[i].x = static_cast<float>(i);
		vertices[i].y = static_cast<float>(color & 255U);
		vertices[i].z = depth;
		vertices[i].color = color + i;
		indices[i] = static_cast<unsigned short>(i);
	}
}

void CheckSinglePoolBatch(const RecordingSink &sink, unsigned int state,
	const std::vector<TestVertex> &vertices,
	const std::vector<unsigned short> &indices)
{
	CHECK(sink.batches.size() == 1);
	if (sink.batches.size() != 1) return;
	const CapturedBatch &batch = sink.batches[0];
	CHECK(batch.states.size() == 1 && batch.states[0] == state);
	CHECK(batch.indices == indices);
	CHECK(batch.vertices.size() == vertices.size() * sizeof(TestVertex));
	if (batch.vertices.size() == vertices.size() * sizeof(TestVertex))
		CHECK(memcmp(batch.vertices.data(), vertices.data(), batch.vertices.size()) == 0);
}

struct BillboardVertex
{
	float x, y, z, normal[3];
	unsigned int color;
	float uv[4];
};
static_assert(sizeof(BillboardVertex) == 44);

NativeDrawPacket BillboardPacket(unsigned int quads)
{
	NativeDrawPacket packet = MakePacket(quads * 4, quads * 6);
	packet.vertexStride = packet.vertexLayout.stride = sizeof(BillboardVertex);
	packet.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
	packet.vertexLayout.elementCount = 5;
	auto &elements = packet.vertexLayout.elements;
	elements[1].semantic = RENDER_VERTEX_SEMANTIC_NORMAL;
	elements[1].format = RENDER_VERTEX_DATA_FLOAT3;
	elements[2].semantic = RENDER_VERTEX_SEMANTIC_DIFFUSE;
	elements[2].format = RENDER_VERTEX_DATA_COLOR_BGRA8;
	elements[2].byteOffset = 24;
	for (unsigned int i = 0; i < 2; ++i)
	{
		elements[i + 3].semantic = RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE;
		elements[i + 3].semanticIndex = i;
		elements[i + 3].format = RENDER_VERTEX_DATA_FLOAT2;
		elements[i + 3].byteOffset = 28 + i * 8;
	}
	return packet;
}

void QueueBillboards(NativeSortingRenderer &renderer, unsigned int id,
	unsigned int quads, bool changeLast = false, bool waitForBegin = false,
	bool transform = false)
{
	NativeDrawPacket packet = BillboardPacket(quads);
	LegacyLogicalState state;
	state.pipeline.shaderBits = 100 + id % 2;
	if (transform)
	{
		state.constants.world.values[10] = 0.95f;
		state.constants.view.values[14] = 0.25f;
	}
	NativeSortedPass pass;
	pass.captured = true;
	pass.identity = 78;
	pass.viewport = RenderViewport(0, 0, 1920, 1080, 0, 1);
	std::vector<BillboardVertex> vertices(packet.vertexCount);
	// Vary depth and payload even when the index view and state match.
	for (unsigned int i = 0; i < vertices.size(); ++i)
	{
		vertices[i].z = static_cast<float>((id + i / 4) % 23);
		vertices[i].color = (id << 16) | i;
		vertices[i].uv[2] = static_cast<float>(i);
	}
	const unsigned int corners[] = { 0, 1, 2, 2, 3, 0 };
	std::vector<unsigned char> bytes(1 + packet.indexCount * sizeof(unsigned short));
	for (unsigned int i = 0; i < packet.indexCount; ++i)
	{
		const unsigned short value = static_cast<unsigned short>(
			i / 6 * 4 + corners[i % 6] + (changeLast && i + 1 == packet.indexCount));
		memcpy(bytes.data() + 1 + i * sizeof(value), &value, sizeof(value));
	}
	CHECK(renderer.Queue(state, packet, vertices.data(), vertices.size() * sizeof(BillboardVertex),
		bytes.data() + 1, bytes.size() - 1, nullptr, &pass, waitForBegin) == RENDER_RESULT_OK);
	memset(vertices.data(), 0xff, vertices.size() * sizeof(BillboardVertex));
	memset(bytes.data(), 0xff, bytes.size());
}

void TestSortedStream()
{
#if defined(_M_X64) || defined(__x86_64__)
	struct RestoreControl
	{
		unsigned saved = _mm_getcsr();
		~RestoreControl() { _mm_setcsr(saved); }
	} control;
	// A captured canonical prefix does not imply equal Z. Force cancellation
	// in one corner order and leave a finite value in the other. Also include
	// a transformed source and an explicitly narrowed, noncanonical view.
	auto queue = [](NativeSortingRenderer &renderer, unsigned triangles, bool invalid)
	{
		LegacyLogicalState state;
		NativeDrawPacket packet = BillboardPacket(63);
		std::vector<BillboardVertex> vertices(packet.vertexCount);
		std::vector<unsigned short> indices(packet.indexCount);
		const unsigned corners[] = {0, 1, 2, 2, 3, 0};
		for (unsigned i = 0; i < vertices.size(); ++i)
		{
			const float depths[] = {1.0e10f, -1.0e10f, 3.0f, -1.0e10f};
			vertices[i].z = i % 4 == 2 ? static_cast<float>(i % 7) : depths[i % 4];
			vertices[i].color = i;
		}
		if (invalid) vertices.back().z = std::numeric_limits<float>::quiet_NaN();
		for (unsigned i = 0; i < indices.size(); ++i)
			indices[i] = static_cast<unsigned short>(i / 6 * 4 + corners[i % 6]);
		CHECK(renderer.Queue(state, packet, vertices.data(), vertices.size() * sizeof(BillboardVertex),
			indices.data(), indices.size() * sizeof(unsigned short), nullptr) == RENDER_RESULT_OK);

		const TestVertex extra[3] = {{1, 1, -1, 5}, {2, 3, 2, 6}, {3, 4, 2, 7}};
		const unsigned short narrowed[3] = {65534, 65535, 65533};
		packet = MakePacket(3, 3);
		packet.minimumVertexIndex = 65533;
		for (unsigned i = 126; i < triangles; ++i)
		{
			state.constants.world.values[2] = i % 2 ? 0.5f : 0;
			state.constants.world.values[14] = i % 2 ? -0.25f : 0;
			CHECK(renderer.Queue(state, packet, extra, sizeof(extra), narrowed, sizeof(narrowed),
				nullptr) == RENDER_RESULT_OK);
		}
	};
	NativeSortingRendererTestResetQuads(false);
	NativeSortingRendererTestSetCohort(0);
	for (unsigned mode : {_MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO})
	{
		_mm_setcsr(((control.saved | _MM_MASK_MASK) & ~_MM_ROUND_MASK) | mode);
		for (unsigned count : {127U, 128U, 129U, 256U})
		{
			NativeSortingRenderer ordinary, direct;
			PreparationContractSink reference, candidate;
			NativeSortingRendererTestSetStream(0);
			queue(ordinary, count, false);
			CHECK(ordinary.Flush(reference) == RENDER_RESULT_OK);
			NativeSortingRendererTestSetStream(1);
			queue(direct, count, false);
			CHECK(direct.Flush(candidate) == RENDER_RESULT_OK);
			CHECK(NativeSortingRendererTestStreamBatches() == (count >= 128 ? 1U : 0U));
			CHECK(NativeSortingRendererTestStreamFallbacks() == 0);
			if (count >= 128)
			{
				CHECK(NativeSortingRendererTestLastFlushScratchAllocationCount() == 0);
				CHECK(NativeSortingRendererTestLastFlushPreparedGrowthCount() == 0);
			}
			CheckPreparationContractSinks(reference, candidate);
		}
	}
	FailureTraceEnvironment env;
	env.set("metadata-only-no-file");
	NativeSortingRenderer invalid;
	RecordingSink unused;
	NativeSortingRendererTestSetStream(1);
	queue(invalid, 128, true);
	for (unsigned i = 0; i < 2; ++i)
	{
		sorted_diag::Scope scope(TestOriginClock);
		CHECK(invalid.Flush(unused) == RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(!unused.calls && !invalid.Empty());
		CHECK(NativeSortingRendererTestStreamFallbacks() == i + 1);
		const auto &origin = scope.origin();
		CHECK(origin.present && strcmp(origin.reason, "output-depth") == 0);
		CHECK(origin.depth.present && origin.depth.outputSlot == 125 &&
			origin.depth.outputNode == 0 && origin.depth.batchCount == 128);
	}
	NativeSortingRendererTestSetStream(-1);
	NativeSortingRendererTestSetCohort(-1);
#endif
}

void TestBillboardPageParityAndRetry()
{
	auto render = [](PreparationContractSink &sink, bool reference)
	{
		NativeSortingRendererTestResetQuads(reference);
		NativeSortingRendererTestSetStream(reference ? 0 : 1);
		NativeSortingRenderer renderer;
		for (unsigned int i = 0; i < 1300; ++i)
			QueueBillboards(renderer, i, 1 + i % 8);
		CHECK(NativeSortingRendererTestQuadCaptures() == (reference ? 0U : 1300U));
		CHECK(NativeSortingRendererTestQuadAllocations() == (reference ? 0U : 8U));
		// A legal alternative final index and an over-table view require copies.
		QueueBillboards(renderer, 1300, 2, true);
		QueueBillboards(renderer, 1301, 513);
		CHECK(NativeSortingRendererTestQuadCaptures() == (reference ? 0U : 1300U));
		sink.failCall = 1;
		sink.acceptedOnFailure = 2;
		CHECK(renderer.Flush(sink) == RENDER_RESULT_FAILED && !renderer.Empty());
		QueueBillboards(renderer, 1302, 512);
		CHECK(renderer.Flush(sink, true) == RENDER_RESULT_OK && !renderer.Empty());
		// Retiring the retry prefix must not recycle a page containing the tail.
		QueueBillboards(renderer, 1303, 512);
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
		CHECK(NativeSortingRendererTestQuadCaptures() == (reference ? 0U : 1302U));

		// A waiting prefix at offset zero stays live when a later pass drains.
		QueueBillboards(renderer, 1304, 512, false, true);
		QueueBillboards(renderer, 1305, 512);
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && !renderer.Empty());
		QueueBillboards(renderer, 1306, 512);
		renderer.ActivateMatchingPass(RenderTargetBinding(), 78);
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
	};
	PreparationContractSink reference, actual;
	render(reference, true);
	render(actual, false);
#if defined(_M_X64) || defined(__x86_64__)
	CHECK(NativeSortingRendererTestStreamBatches() >= 3);
#endif
	NativeSortingRendererTestSetStream(-1);
	CheckPreparationContractSinks(reference, actual);
}

void TestBillboardPageValidation()
{
	NativeSortingRendererTestResetQuads(false);
	NativeSortingRenderer renderer;
	LegacyLogicalState state;
	BillboardVertex vertices[4] = {};
	unsigned short indices[] = { 0, 1, 2, 2, 3, 0 };
	NativeDrawPacket packet = BillboardPacket(1);
	auto queue = [&](size_t bytes)
	{
		return renderer.Queue(state, packet, vertices, sizeof(vertices), indices, bytes, nullptr);
	};
	CHECK(queue(sizeof(indices) - 1) == RENDER_RESULT_INVALID_ARGUMENT);
	packet.indexCount = std::numeric_limits<unsigned int>::max();
	CHECK(queue(sizeof(indices)) == RENDER_RESULT_INVALID_ARGUMENT);
	packet = BillboardPacket(1);
	packet.minimumVertexIndex = 65533;
	CHECK(queue(sizeof(indices)) == RENDER_RESULT_INVALID_ARGUMENT && renderer.Empty());
	RecordingSink sink;
	for (unsigned int invalid = 0; invalid < 3; ++invalid)
	{
		packet = BillboardPacket(1);
		if (invalid == 0) packet.minimumVertexIndex = 1;
		if (invalid == 1) packet.vertexCount = 3;
		if (invalid == 2) indices[5] = 0x100;
		CHECK(queue(sizeof(indices)) == RENDER_RESULT_OK);
		indices[5] = 0;
		CHECK(renderer.Flush(sink) == RENDER_RESULT_INVALID_ARGUMENT && !renderer.Empty());
		renderer.Clear();
	}
	CHECK(sink.calls == 0 && NativeSortingRendererTestQuadCaptures() == 0);
	CHECK(queue(sizeof(indices)) == RENDER_RESULT_OK);
	indices[5] = 0xffff;
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
	CHECK(NativeSortingRendererTestQuadCaptures() == 1);
	// Same address, stale last word: the prior proof cannot authorize it.
	CHECK(queue(sizeof(indices)) == RENDER_RESULT_OK);
	CHECK(renderer.Flush(sink) == RENDER_RESULT_INVALID_ARGUMENT && !renderer.Empty());
	CHECK(NativeSortingRendererTestQuadCaptures() == 1);
}

void TestBillboardPageReentrantClear()
{
	struct ClearSink : RecordingSink
	{
		explicit ClearSink(NativeSortingRenderer &renderer) : owner(renderer) {}
		NativeSortingRenderer &owner;
		RenderResult SubmitNativeSortedBatch(const NativeSortedDraw *draws,
			unsigned int count, const void *vb, size_t vbBytes, const void *ib,
			size_t ibBytes, unsigned int *accepted) override
		{
			if (calls == 0)
			{
				owner.Clear();
				QueueBillboards(owner, 51, 512);
			}
			return RecordingSink::SubmitNativeSortedBatch(draws, count, vb, vbBytes,
				ib, ibBytes, accepted);
		}
	};
	NativeSortingRenderer renderer;
	ClearSink sink(renderer);
	NativeSortingRendererTestResetQuads(false);
	QueueBillboards(renderer, 50, 512);
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && !renderer.Empty());
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
	CHECK(NativeSortingRendererTestQuadCaptures() == 2);
	CHECK(NativeSortingRendererTestQuadAllocations() == 1);
	CHECK(sink.batches.size() == 2);
	for (size_t i = 0; i < sink.batches.size(); ++i)
	{
		const auto &bytes = sink.batches[i].vertices;
		CHECK(bytes.size() == 2048 * sizeof(BillboardVertex));
		if (bytes.size() < sizeof(BillboardVertex)) continue;
		BillboardVertex first;
		memcpy(&first, bytes.data(), sizeof(first));
		CHECK(first.color == (50U + i) << 16);
	}
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
void TestSpritePacketGeometry()
{
	using Batch = DeferredSortedSprites;
	using Triangle = triangle_order::CompactTriangle;
	// The second input uses a narrowed R16 view. The bias wraps back to
	// the first four vertices. Both packet slices start at an odd address.
	Batch::Source source[] = {{0, 6, 4, 7}, {6, 3, 4, 255}};
	const unsigned short original[] = {0, 1, 2, 2, 3, 0, 65532, 65533, 65535};
	Triangle triangles[] = {{0, 3, 0.f}, {1, 0, 0.f}, {0, 0, 1.f}};
	alignas(unsigned short) unsigned char packet[1 + sizeof(source) + sizeof(original)] = {};
	auto *sources = packet + 1;
	auto *indices = sources + sizeof(source);
	memcpy(sources, source, sizeof(source));
	memcpy(indices, original, sizeof(original));
	unsigned short order[3], rebased[9];
	const auto decode = [&](unsigned vertices, size_t sourceBytes, size_t indexBytes) {
		return rts::render::detail::DecodeSpriteIndices(triangles, {sources, sourceBytes},
			{indices, indexBytes}, vertices, order, rebased);
	};
	CHECK(decode(8, sizeof(source), sizeof(original)));
	const unsigned short expectedOrder[] = {7, 255, 7};
	const unsigned short expectedIndices[] = {6, 7, 4, 0, 1, 3, 4, 5, 6};
	CHECK(!memcmp(order, expectedOrder, sizeof(order)));
	CHECK(!memcmp(rebased, expectedIndices, sizeof(rebased)));
	CHECK(!decode(7, sizeof(source), sizeof(original)));
	CHECK(!decode(8, sizeof(source) - 1, sizeof(original)));
	CHECK(!decode(8, sizeof(source), sizeof(original) - 1));
	triangles[1].submissionIndex = 2;
	CHECK(!decode(8, sizeof(source), sizeof(original)));
	triangles[1].submissionIndex = 1;
	triangles[1].firstIndex = 65535;
	CHECK(!decode(8, sizeof(source), sizeof(original)));
	triangles[1].firstIndex = 0;
	source[1].indexBase = 65535;
	memcpy(sources, source, sizeof(source));
	CHECK(!decode(8, sizeof(source), sizeof(original)));
}

void TestSpriteTextureTails()
{
	constexpr unsigned count = DeferredSortedSprites::MaxBindings;
	struct Binding { GpuHandle handles[LEGACY_TEXTURE_STAGE_COUNT]; };
	Binding bindings[count];
	for (unsigned i = 0; i < count; ++i)
	{
		auto &textures = bindings[i].handles;
		textures[0] = GpuHandle(1, i % 5 + 1);
		// Include hash collisions, different generations, inactive handle
		// images and distinct final stages even at the maximum slot number.
		if (i % 7) textures[1] = GpuHandle(2 + 16 * (i / 32), 1 + i / 64);
		if (!(i % 11)) textures[2] = GpuHandle(i, 0);
		if (!(i % 3)) textures[LEGACY_TEXTURE_STAGE_COUNT - 1] = GpuHandle(17, i + 1);
	}
	rts::render::detail::SpriteTextureTails tails;
	tails.Prepare(bindings, count);
	for (unsigned i = 0; i < count; ++i)
		for (unsigned j = 0; j < count; ++j)
		{
			unsigned mask = 0;
			for (unsigned stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
				if (bindings[i].handles[stage] != bindings[j].handles[stage]) mask |= 1U << stage;
			CHECK(tails.Changes(bindings, i, j) == mask);
		}
}

void TestDeferredSpritePack()
{
	using Pack = rts::render::detail::DeferredSpritePack;
	using Relations = rts::render::detail::SpriteStateRelations;
	LegacyLogicalState alpha, additive;
	alpha.pipeline.blend.blendEnable = true;
	alpha.pipeline.blend.sourceColor = RENDER_BLEND_SOURCE_ALPHA;
	alpha.pipeline.blend.destinationColor = RENDER_BLEND_INVERSE_SOURCE_ALPHA;
	memcpy(&additive, &alpha, sizeof(alpha));
	CHECK(Relations::Compare(alpha, additive) == Relations::Identical);
	additive.pipeline.shaderBits ^= 0x20U;
	additive.pipeline.blend.destinationColor = RENDER_BLEND_ONE;
	CHECK(Relations::Compare(alpha, additive) == Relations::Blend);

	// Every other byte must remain exact, including late constants and
	// inactive stage data. A real blend change without a matching shader
	// delta also goes through ordinary state validation.
	auto reject = [&](auto mutate) {
		LegacyLogicalState different;
		memcpy(&different, &additive, sizeof(different));
		mutate(different);
		CHECK(Relations::Compare(alpha, different) == Relations::Full);
		CHECK(Relations::Compare(different, alpha) == Relations::Full);
	};
	reject([](auto &s) { s.pipeline.blend.blendEnable = false; });
	reject([](auto &s) { s.pipeline.blend.colorWriteMask ^= 8U; });
	reject([](auto &s) { s.pipeline.shaderBits ^= 0x20U; });
	reject([](auto &s) { s.pipeline.shaderBits ^= 1U; });
	reject([](auto &s) { s.pipeline.alphaReference ^= 1U; });
	reject([](auto &s) { s.texturePresenceMask ^= 0x80U; });
	reject([](auto &s) { s.constants.lights[LEGACY_LIGHT_COUNT - 1].range = 53.f; });
	reject([](auto &s) {
		auto &value = s.constants.pixelShaderConstants[LEGACY_PIXEL_CONSTANT_COUNT - 1].w;
		unsigned bits;
		memcpy(&bits, &value, sizeof(bits));
		bits ^= 0x80000000U;
		memcpy(&value, &bits, sizeof(bits));
	});

	Pack pack;
	const unsigned last = Relations::Capacity - 1;
	CHECK(pack.previous == Pack::None && pack.blendSlots[last] == 0);
	CHECK(pack.relations.Lookup(0, last, alpha, additive) == Relations::Blend);
	CHECK(pack.relations.Lookup(last, 0, additive, alpha) == Relations::Blend);
	CHECK(pack.relations.Lookup(last, last, additive, additive) == Relations::Identical);
	pack.previous = 0;
	pack.blendSlots[last] = 3;
	pack.BeginOrdinary(false);
	CHECK(pack.previous == Pack::None && pack.blendSlots[last] == 3);
	pack.previous = last;
	pack.BeginOrdinary(true);
	CHECK(pack.previous == Pack::None && !pack.blendSlots[last]);
	CHECK(pack.relations.Lookup(last, 0, additive, alpha) == Relations::Blend);
	CHECK(Pack::MatchControls(0x1f80U, 0x1fbfU));
	CHECK(!Pack::MatchControls(0x1f80U, 0x3f80U));
	CHECK(!Pack::MatchControls(0x1f80U, 0x9f80U));
	CHECK(!Pack::MatchControls(0x1f80U, 0x1fc0U));
	CHECK(!Pack::MatchControls(0, 0));

	// The next packet may reuse these same slot numbers with new images.
	Pack next;
	additive.pipeline.alphaReference ^= 1U;
	CHECK(next.relations.Lookup(last, 0, additive, alpha) == Relations::Full);
}
#endif

#if defined(RTS_HAS_NATIVE_POINT_KEYS)
void TestWarmCornerCapture()
{
	const unsigned saved = _mm_getcsr();
	NativeSortingRendererTestSetCompact(1);
	CHECK(NativeSortingRendererTestCornerOverlap(false));
	CHECK(NativeSortingRendererTestCornerOverlap(true));

	const float tiny = std::numeric_limits<float>::denorm_min();
	const float huge = (std::numeric_limits<float>::max)();
	for (unsigned round : {0U, 0x2000U, 0x4000U, 0x6000U})
		for (unsigned mode : {0U, 64U, 0x8000U, 0x8040U})
			for (unsigned quads : {1U, 2U, 3U, 4U})
			{
				_mm_setcsr(((saved | _MM_MASK_MASK) & ~(0xe040U | _MM_EXCEPT_MASK)) | round | mode);
				float z[] = {1e20f, -1e20f, 3.f, -3.f, -0.f, tiny, -tiny, 0.f,
					-0.f, -0.f, -0.f, -0.f, 3.f, -7.f, -0.25f, 9.f};
				CHECK(NativeSortingRendererTestCornerDepths(z, quads));
				z[4 * quads - 2] = z[4 * quads - 1] = huge;
				CHECK(NativeSortingRendererTestCornerDepths(z, quads));
				const unsigned signaling = 0x7f800001U;
				memcpy(z + 1, &signaling, sizeof(signaling));
				CHECK(NativeSortingRendererTestCornerDepths(z, quads));
			}

	// One owning sphere sorts behind the appended sources. The location
	// of a captured Z slice is independent of its final triangle ordinal.
	const auto render = [&](bool stream, PreparationContractSink &sink) {
		_mm_setcsr((saved | _MM_MASK_MASK) & ~_MM_ROUND_MASK);
		ResetTrackedLegacyState();
		SeedTrackedLegacyPipelineState();
		CHECK(TrackLegacyTexturePresence(0, true));
		NativeSortingRenderer renderer;
		NativeSortedPass pass;
		pass.captured = true;
		pass.identity = 57;
		pass.viewport = RenderViewport(0, 0, 1920, 1080, 0, 1);
		const RenderMatrix4 camera;
		GameBoundingSphere sphere = {};
		sphere.radius = 1.f;
		sphere.centerZ = -1.f;
		unsigned short indices[512 * 6];
		const unsigned corners[] = {0, 1, 2, 2, 3, 0};
		for (unsigned i = 0; i < 512 * 6; ++i)
			indices[i] = static_cast<unsigned short>(i / 6 * 4 + corners[i % 6]);
		bool seed = true;
		for (unsigned quads : {1U, 1U, 2U, 3U, 4U, 511U, 512U})
		{
			LegacyBillboardSnapshot lease;
			const auto *held = lease.TryAcquire(camera);
			CHECK(held != nullptr);
			if (!held) return;
			auto packet = BillboardPacket(quads);
			packet.textures[0] = GpuHandle(23, 4);
			packet.texturePresenceMask = 1;
			std::vector<unsigned char> bytes(1 + packet.vertexCount * sizeof(BillboardVertex));
			for (unsigned v = 0; v < packet.vertexCount; ++v)
			{
				BillboardVertex vertex = {};
				vertex.z = static_cast<float>((v + quads) % 11) - 5.f;
				vertex.color = (quads << 16) | v;
				vertex.uv[3] = -0.f;
				memcpy(bytes.data() + 1 + v * sizeof(vertex), &vertex, sizeof(vertex));
			}
			if (!stream || seed)
				CHECK(renderer.Queue(*held, packet, bytes.data() + 1, bytes.size() - 1, indices,
					packet.indexCount * sizeof(unsigned short), seed ? &sphere : nullptr, &pass) == RENDER_RESULT_OK);
			else
				CHECK(renderer.TestSpriteStream(pass, *held, packet, bytes.data() + 1, indices, true));
			if (stream && seed) renderer.TestSeedSpriteStream();
			seed = false;
			memset(bytes.data(), 0xff, bytes.size());
		}
		// The current controls, including the new rounding mode, take effect at Flush.
		_mm_setcsr(((saved | _MM_MASK_MASK) & ~(_MM_ROUND_MASK | _MM_EXCEPT_MASK)) | _MM_ROUND_DOWN);
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
	};
	PreparationContractSink ordinary, streamed;
	render(false, ordinary);
	CHECK(!NativeSortingRendererTestCornerTriangles());
	render(true, streamed);
	CHECK(NativeSortingRendererTestCornerTriangles() == 2U * (1 + 2 + 3 + 4 + 511 + 512));
	CheckPreparationContractSinks(ordinary, streamed);
	NativeSortingRendererTestSetCompact(0);
	ResetTrackedLegacyState();
	_mm_setcsr(saved);
}

void TestWarmCornerFailureOrder()
{
	const unsigned saved = _mm_getcsr();
	const unsigned mode = (saved | _MM_MASK_MASK) & ~(_MM_ROUND_MASK | _MM_EXCEPT_MASK);
	NativeSortingRendererTestSetCompact(1);
	NativeSortingRendererTestSetStream(1);
	FailureTraceEnvironment env;
	env.set("metadata-only-no-file");
	enum class Run { InvalidTail, Nearest, Upward, Retry };
	const auto run = [&](Run scenario, RecordingSink &sink) {
		_mm_setcsr(mode);
		ResetTrackedLegacyState();
		SeedTrackedLegacyPipelineState();
		CHECK(TrackLegacyTexturePresence(0, true));
		const RenderMatrix4 camera;
		NativeSortingRenderer renderer;
		NativeSortedPass pass;
		pass.captured = true;
		pass.identity = 450;
		pass.viewport = RenderViewport(0, 0, 1920, 1080, 0, 1);
		auto packet = BillboardPacket(1);
		packet.textures[0] = GpuHandle(17, 3);
		packet.texturePresenceMask = 1;
		const unsigned short indices[] = {0, 1, 2, 2, 3, 0};
		for (unsigned i = 0; i < 96; ++i)
		{
			TrackLegacyCullState((i & 1) != 0, false);
			LegacyBillboardSnapshot lease;
			const auto *held = lease.TryAcquire(camera);
			CHECK(held);
			if (!held) return;
			BillboardVertex v[4] = {};
			for (auto &corner : v)
			{
				corner.z = i < 2 ? 10.f - static_cast<float>(i) : 0.5f;
				corner.color = i;
			}
			if (i >= 2 && (i & 1))
			{
				// (2^24 + 1 - 2^24)/3 straddles the 0.5 depth above.
				v[0].z = 16777216.f;
				v[1].z = 1.f;
				v[2].z = -16777216.f;
			}
			if (scenario == Run::InvalidTail && i == 95)
				v[3].z = std::numeric_limits<float>::quiet_NaN();
			if (i < 2)
			{
				CHECK(renderer.Queue(*held, packet, v, sizeof(v), indices, sizeof(indices),
					nullptr, &pass) == RENDER_RESULT_OK);
				if (i == 1) renderer.TestSeedSpriteStream();
			}
			else CHECK(renderer.TestSpriteStream(pass, *held, packet, v, indices, true));
			memset(v, 0xff, sizeof(v));
		}
		if (scenario == Run::InvalidTail)
		{
			for (unsigned attempt = 0; attempt < 2; ++attempt)
			{
				sorted_diag::Scope scope(TestOriginClock);
				CHECK(renderer.Flush(sink) == RENDER_RESULT_INVALID_ARGUMENT);
				const auto &origin = scope.origin();
				CHECK(origin.present && !strcmp(origin.reason, "output-depth"));
				CHECK(origin.depth.present && origin.depth.outputSlot == 191 && origin.depth.batchCount == 192);
				CHECK(!sink.calls && !renderer.Empty() && !NativeSortingRendererTestCornerTriangles());
			}
			renderer.Clear();
			return;
		}
		if (scenario == Run::Retry)
		{
			sink.failCall = sink.acceptedOnFailure = 1;
			CHECK(renderer.Flush(sink) == RENDER_RESULT_FAILED && !renderer.Empty());
			CHECK(NativeSortingRendererTestLastRetryOrderBytes() != 0);
			sink.failCall = 0;
		}
		if (scenario != Run::Nearest) _mm_setcsr(mode | _MM_ROUND_UP);
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
	};

	RecordingSink invalid, nearest, upward, retry;
	run(Run::InvalidTail, invalid);
	run(Run::Nearest, nearest);
	run(Run::Upward, upward);
	run(Run::Retry, retry);
	_mm_setcsr(saved);
	std::vector<CapturedDraw> original, changed, resumed;
	CHECK(CaptureAcceptedTriangleStream(nearest, original) && original.size() == 192);
	CHECK(CaptureAcceptedTriangleStream(upward, changed) && changed.size() == 192);
	CHECK(CaptureAcceptedTriangleStream(retry, resumed));
	// Source colors encode the requested cull mode. Verify the baseline
	// independently so a consistently stale rasterizer cannot pass parity.
	for (const auto &triangle : original)
	{
		CHECK(triangle.referencedVertices.size() == 3 * sizeof(BillboardVertex));
		if (triangle.referencedVertices.size() != 3 * sizeof(BillboardVertex)) continue;
		BillboardVertex corner;
		memcpy(&corner, triangle.referencedVertices.data(), sizeof(corner));
		CHECK(triangle.cull == CapturedCull((corner.color & 1) ? RENDER_CULL_BACK : RENDER_CULL_NONE, false));
	}
	CHECK(!SameAcceptedTriangleVertexStream(original, changed));
	CHECK(SameAcceptedDrawStream(original, resumed));
	CHECK(NativeSortingRendererTestCornerTriangles() == 3 * 94U * 2);
	NativeSortingRendererTestSetStream(-1);
	NativeSortingRendererTestSetCompact(0);
	ResetTrackedLegacyState();
}

void TestSubmittedQuadOrder()
{
	const auto saved = _mm_getcsr();
	const unsigned mode = (saved | _MM_MASK_MASK) & ~(_MM_ROUND_MASK | _MM_EXCEPT_MASK);
	NativeSortingRendererTestSetCompact(1);
	const auto render = [&](bool fold, unsigned rows, unsigned controls, PreparationContractSink &sink) -> unsigned {
		_mm_setcsr(mode);
		NativeSortingRendererTestSetQuadSubmit(fold);
		ResetTrackedLegacyState();
		SeedTrackedLegacyPipelineState();
		CHECK(TrackLegacyTexturePresence(0, true));
		NativeSortingRenderer renderer;
		NativeSortedPass pass;
		pass.captured = true;
		pass.identity = 78;
		pass.viewport = RenderViewport(0, 0, 1920, 1080, 0, 1);
		const RenderMatrix4 camera;
		unsigned short indices[24];
		const unsigned corners[] = {0, 1, 2, 2, 3, 0};
		for (unsigned i = 0; i < 24; ++i)
			indices[i] = static_cast<unsigned short>(i / 6 * 4 + corners[i % 6]);

		// Equal positive sphere centers bracket two non-positive centers
		// in queue order. A single warm source and ordinary transformed,
		// noncanonical geometry interrupt the longer captured runs.
		const float centers[] = {4.f, -2.f, 0.f, 4.f};
		for (unsigned group = 0; group < 4; ++group)
		{
			if (group) QueueBillboards(renderer, 1000 + group, 1, true, false, true);
			TrackLegacyCullState((group & 1) != 0, false);
			LegacyBillboardSnapshot lease;
			const auto *held = lease.TryAcquire(camera);
			CHECK(held);
			if (!held) return 0U;
			GameBoundingSphere sphere = {};
			sphere.radius = 1.f;
			sphere.centerZ = centers[group];
			for (unsigned i = 0; i < (group == 1 ? 2U : rows); ++i)
			{
				auto packet = BillboardPacket(1 + i % 4);
				packet.textures[0] = GpuHandle(17, 3 + group);
				packet.texturePresenceMask = 1;
				BillboardVertex v[16] = {};
				for (unsigned j = 0; j < packet.vertexCount; ++j)
				{
					v[j].z = static_cast<float>((i + j) % 5);
					if (i == 1 && j == 0) v[j].z = -0.f;
					if (i == 1 && j == 1) v[j].z = std::numeric_limits<float>::denorm_min();
					v[j].color = (group << 16) | (i << 8) | j;
				}
				if (!i)
				{
					if (!group && rows == 25)
					{
						// A separately retired first pass leaves a hole at the start
						// of the vertex arena. Expand even with enough triangles.
						auto prefix = pass;
						--prefix.identity;
						CHECK(renderer.Queue(*held, packet, v, packet.vertexCount * sizeof(v[0]),
							indices, packet.indexCount * sizeof(indices[0]), nullptr, &prefix) == RENDER_RESULT_OK);
					}
					CHECK(renderer.Queue(*held, packet, v, packet.vertexCount * sizeof(v[0]),
						indices, packet.indexCount * sizeof(indices[0]), &sphere, &pass) == RENDER_RESULT_OK);
					renderer.TestSeedSpriteStream();
				}
				else CHECK(renderer.TestSpriteStream(pass, *held, packet, v, indices, true));
				memset(v, 0xff, sizeof(v));
			}
		}
		_mm_setcsr(controls);
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
		const auto omitted = fold && (controls & _MM_MASK_MASK) == _MM_MASK_MASK ? 3 * (rows - 2) : 0U;
		CHECK(NativeSortingRendererTestFoldedNodes() == omitted);
		CHECK(NativeSortingRendererTestExpandedNodes() == (rows == 24 ? 0U : omitted));
		return _mm_getcsr();
	};
	for (unsigned controls : {mode, mode | static_cast<unsigned>(_MM_ROUND_UP),
		mode | static_cast<unsigned>(_MM_ROUND_DOWN | _MM_EXCEPT_OVERFLOW | _MM_FLUSH_ZERO_ON),
		mode & ~static_cast<unsigned>(_MM_MASK_DIV_ZERO)})
		for (unsigned rows : {4U, 24U, 25U})
		{
			PreparationContractSink ordinary, folded;
			const unsigned status = render(false, rows, controls, ordinary);
			CHECK(render(true, rows, controls, folded) == status);
			CheckPreparationContractSinks(ordinary, folded);
		}
	NativeSortingRendererTestSetQuadSubmit(false);
	NativeSortingRendererTestSetCompact(0);
	ResetTrackedLegacyState();
	_mm_setcsr(saved);
}

void TestPointKeySlice()
{
	using namespace rts::point;
	const unsigned saved = _mm_getcsr();
	const unsigned mode = (saved | _MM_MASK_MASK) & ~(_MM_ROUND_MASK | _MM_EXCEPT_MASK);
	_mm_setcsr(mode);
	BillboardVertex packed[12] = {}, live[12], captured[12];
	for (unsigned i = 0; i < 4; ++i) packed[i].z = -0.0f;
	packed[4].z = 16777216.f;
	packed[5].z = 1.f;
	packed[6].z = -16777216.f;
	packed[7].z = -16.f;
	packed[8].z = (std::numeric_limits<float>::max)();
	memcpy(live, packed, sizeof(live));
	QuadKeys worker[3], copied[3];
	BuildKeys(packed, 3, worker);
	const float negativeZero = -0.0f;
	CHECK(!memcmp(&worker[0].left, &negativeZero, sizeof(float)));
	CHECK(!memcmp(&worker[0].right, &negativeZero, sizeof(float)));
	CHECK(worker[1].left == 0.f && worker[1].right == -16.f / 3.f);
	CHECK(worker[2].controls == ~0U);
	{
		KeyScope scope(live, packed, 2, worker, mode);
		CHECK(KeyScope::Capture(live, captured, 2, copied));
		CHECK(!memcmp(captured, live, 8 * sizeof(BillboardVertex)));
		CHECK(!memcmp(copied, worker, 2 * sizeof(QuadKeys)));
		CHECK(!KeyScope::Capture(live, captured, 1, copied));
		CHECK(!KeyScope::Capture(packed, captured, 2, copied));
		live[0].z = 0.f;
		CHECK(!KeyScope::Capture(live, captured, 2, copied));
		CHECK(!memcmp(captured, live, 8 * sizeof(BillboardVertex)));
		live[0].z = negativeZero;
		live[7].uv[3] = 1.f;
		CHECK(!KeyScope::Capture(live, captured, 2, copied));
		CHECK(!memcmp(captured, live, 8 * sizeof(BillboardVertex)));
		live[7].uv[3] = 0.f;
		{
			KeyScope inner(live, packed, 3, worker, mode);
			CHECK(!KeyScope::Capture(live, captured, 2, copied));
			CHECK(!KeyScope::Capture(live, captured, 3, copied));
		}
		CHECK(KeyScope::Capture(live, captured, 2, copied));
		KeyScope changed(live, packed, 2, worker, mode | _MM_ROUND_UP);
		CHECK(!KeyScope::Capture(live, captured, 2, copied));
	}
	CHECK(!KeyScope::Capture(live, captured, 2, copied));
	_mm_setcsr(mode | _MM_ROUND_DOWN);
	BuildKeys(packed, 1, worker);
	CHECK(worker[0].controls == ~0U);
	_mm_setcsr(saved);
}
#endif

void TestWarmSpriteStream()
{
	struct Sink : PreparationContractSink
	{
		NativeSortingRenderer *clear = nullptr;
		RenderResult SubmitNativeSortedPassBatch(const NativeSortedPass &pass, const NativeSortedDraw *draws,
			unsigned int count, const void *vertices, size_t vertexBytes, const void *indices,
			size_t indexBytes, unsigned int *accepted) override
		{
			if (clear)
			{
				auto *owner = clear;
				clear = nullptr;
				owner->Clear();
				for (unsigned i = 0; i < 4; ++i) QueueBillboards(*owner, i, 1);
			}
			return PreparationContractSink::SubmitNativeSortedPassBatch(pass, draws, count,
				vertices, vertexBytes, indices, indexBytes, accepted);
		}
	};
	auto render = [](Sink &sink, bool stream, bool clear, bool alternate = false, bool changeFP = false) {
		NativeSortingRenderer renderer;
		ResetTrackedLegacyState();
		SeedTrackedLegacyPipelineState();
		CHECK(TrackLegacyTexturePresence(0, true));
		const RenderMatrix4 camera;
		NativeSortedPass pass;
		pass.captured = true;
		pass.identity = 450;
		pass.viewport = RenderViewport(0, 0, 1920, 1080, 0, 1);
		auto packet = BillboardPacket(1);
		packet.textures[0] = GpuHandle(17, 3);
		packet.texturePresenceMask = 1;
		const unsigned short indices[] = {0, 1, 2, 2, 3, 0};
		BillboardVertex vertices[4] = {};
		for (unsigned i = 0; i < 96; ++i)
		{
			TrackLegacyCullState((i & 1) != 0, false);
			LegacyBillboardSnapshot lease;
			const auto *held = lease.TryAcquire(camera);
			CHECK(held && held->texturePresenceMask == 1);
			if (!held) return;
			for (auto &v : vertices)
			{
				v.z = static_cast<float>(i % 9);
				v.color = i;
			}
			if (alternate)
			{
				vertices[1].z += 1.f;
				vertices[3].z -= 0.5f;
			}
			if (!stream || i < 2)
			{
				CHECK(renderer.Queue(*held, packet, vertices, sizeof(vertices), indices,
					sizeof(indices), nullptr, &pass) == RENDER_RESULT_OK);
				if (stream && i == 1) renderer.TestSeedSpriteStream();
			}
			else
			{
				if (i == 2)
				{
					auto changed = pass;
					++changed.identity;
					CHECK(!renderer.TestSpriteStream(changed, *held, packet, vertices, indices, true));
					changed = pass;
					changed.viewport.x = 4;
					CHECK(!renderer.TestSpriteStream(changed, *held, packet, vertices, indices, true));
					changed = pass;
					changed.target.useBackBufferDepth = false;
					CHECK(!renderer.TestSpriteStream(changed, *held, packet, vertices, indices, true));
					auto stale = packet;
					stale.textures[0] = GpuHandle(17, 4);
					CHECK(!renderer.TestSpriteStream(pass, *held, stale, vertices, indices, true));
					stale = packet;
					stale.textures[LEGACY_TEXTURE_STAGE_COUNT - 1] = GpuHandle(8, 0);
					CHECK(!renderer.TestSpriteStream(pass, *held, stale, vertices, indices, true));
					CHECK(!renderer.TestSpriteStream(pass, *held, packet, vertices, indices, false));
					auto unleased = *held;
					CHECK(!renderer.TestSpriteStream(pass, unleased, packet, vertices, indices, true));
					const unsigned short different[] = {0, 1, 2, 2, 3, 1};
					CHECK(!renderer.TestSpriteStream(pass, *held, packet, vertices, different, true));
				}
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
				BillboardVertex worker[4];
				rts::point::QuadKeys depth;
				if (rts::point::UseKeys())
				{
					memcpy(worker, vertices, sizeof(vertices));
					// A late change to committed bytes must invalidate
					// the supplied keys without rejecting the live draw.
					if (i == 55) worker[3].z += 111.f;
					rts::point::BuildKeys(worker, 1, &depth);
					rts::point::KeyScope scope(vertices, worker, 1, &depth, _mm_getcsr());
					CHECK(renderer.TestSpriteStream(pass, *held, packet, vertices, indices, true));
					memset(&depth, 0xff, sizeof(depth));
					memset(worker, 0xff, sizeof(worker));
				}
				else
#endif
					CHECK(renderer.TestSpriteStream(pass, *held, packet, vertices, indices, true));
			}
			memset(vertices, 0xff, sizeof(vertices));
		}
		CHECK(renderer.TestBorrowedStates() == (stream ? 47U : 0U));
		if (changeFP) _mm_setcsr((_mm_getcsr() & ~_MM_ROUND_MASK) | _MM_ROUND_DOWN);
		if (clear) sink.clear = &renderer;
		else
		{
			sink.failCall = 1;
			sink.acceptedOnFailure = 1;
			CHECK(renderer.Flush(sink) == RENDER_RESULT_FAILED && !renderer.Empty());
			sink.failCall = 0;
			LegacyBillboardSnapshot lease;
			const auto *held = lease.TryAcquire(camera);
			CHECK(held && !renderer.TestSpriteStream(pass, *held, packet, vertices, indices, true));
		}
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
		if (clear) CHECK(!renderer.Empty() && renderer.Flush(sink) == RENDER_RESULT_OK);
		CHECK(renderer.Empty());
	};
	NativeSortingRendererTestSetCompact(1);
	for (bool clear : {false, true})
	{
		Sink reference, candidate;
		render(reference, false, clear);
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
		const unsigned previous = NativeSortingRendererTestCornerTriangles();
#endif
		render(candidate, true, clear);
		CheckPreparationContractSinks(reference, candidate);
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
		// Only the original warm cohort prepares depths. Acknowledged
		// retries and a reentrant Clear must not replay any part of it.
		CHECK(NativeSortingRendererTestCornerTriangles() - previous == 94U * 2);
		for (bool changeFP : {false, true})
		{
			const unsigned saved = _mm_getcsr();
			const auto mode = (saved | _MM_MASK_MASK | _MM_EXCEPT_INEXACT) & ~_MM_ROUND_MASK;
			Sink ordinary, keyed;
			_mm_setcsr(mode);
			render(ordinary, false, clear, true, changeFP);
			_mm_setcsr(mode);
			rts::point::testKeys = true;
			rts::point::testReused = rts::point::testLayouts = 0;
			render(keyed, true, clear, true, changeFP);
			rts::point::testKeys = false;
			_mm_setcsr(saved);
			CHECK(rts::point::testReused == (changeFP ? 0U : 93U * 2));
			CHECK(rts::point::testLayouts > 0);
			CheckPreparationContractSinks(ordinary, keyed);
		}
#endif
	}
	NativeSortingRendererTestSetCompact(0);
	ResetTrackedLegacyState();
}

#if !defined(_M_ARM64EC)
// Only the device is simulated. The resource table, allocation pins, owner
// lookup and revision check all run as they do for a custom backend.
struct StreakProbeDevice final : IRenderDevice, IRenderContext
{
	GpuHandleAllocator handles{1};
	mutable std::function<void()> onProbe;
	mutable unsigned probes = 0;
	bool isOperational() const override
	{
		++probes;
		if (auto probe = std::exchange(onProbe, nullptr)) probe();
		return true;
	}
	RenderBackend backend() const override { return RENDER_BACKEND_D3D11; }
	IRenderContext *immediateContext() override { return this; }
	RenderResult createTexture(const TextureDescriptor &, const TextureSubresourceData *,
		unsigned, GpuHandle *texture) override
	{
		*texture = handles.allocate();
		return texture->isValid() ? RENDER_RESULT_OK : RENDER_RESULT_OUT_OF_MEMORY;
	}
	bool destroyResource(GpuHandle resource) override { return handles.release(resource); }
	void shutdown() override {}
	RenderResult initialize(const RenderDeviceParameters &) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult createBuffer(const BufferDescriptor &, const void *, size_t, GpuHandle *) override
	{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult refreshTexture(GpuHandle, const TextureDescriptor &, const TextureSubresourceData *, unsigned) override
	{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult copyActiveColorTargetToTexture(GpuHandle) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult recoverDevice() override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult resize(unsigned, unsigned) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult present() override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult getBackBufferInfo(RenderBackBufferInfo *) const override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult captureBackBuffer(void *, size_t, size_t, RenderFormat *) override
	{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult getDebugValidationErrorCount(unsigned *) const override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult reportDebugLiveObjects() override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult beginFrame() override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult updateBuffer(GpuHandle, const void *, size_t, size_t, RenderBufferUpdateMode) override
	{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult clear(const RenderFloat4 &, float, unsigned) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult clearTargets(unsigned, const RenderFloat4 &, float, unsigned) override
	{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setRenderTargets(const RenderTargetBinding &) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setRenderTargets(GpuHandle, GpuHandle) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setViewport(float, float, float, float, float, float) override
	{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setLegacyState(const LegacyLogicalState &, LegacyVertexFormat, unsigned) override
	{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setLegacyStateForLayout(const LegacyLogicalState &, const LegacyVertexLayout &, unsigned) override
	{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setVertexBuffer(GpuHandle, unsigned, unsigned) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setIndexBuffer(GpuHandle, RenderFormat, unsigned) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setTexture(unsigned, GpuHandle) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setPrimitiveTopology(RenderPrimitiveTopology) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult draw(unsigned, unsigned) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult drawIndexed(unsigned, unsigned, int) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult endFrame() override { return RENDER_RESULT_UNSUPPORTED; }
};

void TestStreakProbeReentry()
{
	StreakProbeDevice device;
	NativeW3DResourceHost host(8);
	NativeW3DResources resources(1);
	CHECK(host.Attach(&device, device.immediateContext()) == RENDER_RESULT_OK);
	CHECK(resources.BindHost(&host) == RENDER_RESULT_OK);
	TextureDescriptor layout;
	layout.width = layout.height = layout.mipCount = layout.arrayCount = 1;
	layout.dimension = RENDER_TEXTURE_2D;
	layout.binding = RENDER_TEXTURE_SHADER_RESOURCE;
	layout.format = RENDER_FORMAT_B8G8R8A8_UNORM;
	layout.usage = RENDER_USAGE_IMMUTABLE;
	const unsigned value = 7;
	TextureSubresourceData pixel;
	pixel.data = &value;
	pixel.rowPitch = pixel.slicePitch = sizeof(value);

	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	CHECK(TrackLegacyTexturePresence(0, true));
	const RenderMatrix4 camera;
	LegacyBillboardSnapshot lease;
	const auto *held = lease.TryAcquire(camera);
	CHECK(held);
	if (!held) return;
	const RenderViewport viewport(0, 0, 1920, 1080, 0, 1);
	const GameBoundingSphere sphere(0.f, 0.f, 1.f, 1.f);
	const unsigned short strip[] = {0,1,2,2,1,3, 3,4,5,5,4,6, 7,8,9,9,10,11};
	BillboardVertex vertices[12] = {};
	for (bool replaceTexture : {false, true})
	{
		NativeSortingRendererTestSetDefer(1);
		NativeSortingRenderer renderer;
		auto packet = BillboardPacket(3);
		packet.texturePresenceMask = 1;
		CHECK(resources.CreateTexture(layout, &pixel, 1, &packet.textures[0]) == RENDER_RESULT_OK);
		auto queue = [&](const NativeDrawPacket &draw) {
			return renderer.QueueBackBufferSprites(resources, 78, RenderTargetBinding(), viewport,
				*held, draw, vertices, sizeof(vertices), strip, sizeof(strip), &sphere);
		};
		// Keep the reserved vector capacity, but establish the actual owner
		// through the resource table after discarding the synthetic seed.
		QueueBillboards(renderer, 0, 1);
		renderer.TestSeedSpriteStream();
		renderer.Clear();
		CHECK(queue(packet) == RENDER_RESULT_OK);
		auto replacement = packet;
		unsigned afterReplacement = 0;
		device.onProbe = [&] {
			renderer.Clear();
			if (replaceTexture)
			{
				CHECK(resources.Destroy(packet.textures[0]));
				CHECK(resources.CreateTexture(layout, &pixel, 1, &replacement.textures[0]) == RENDER_RESULT_OK);
				CHECK(replacement.textures[0].index() == packet.textures[0].index() &&
					replacement.textures[0].generation() != packet.textures[0].generation());
			}
			// Same queue index, lease, pass and declaration. Only the revision
			// proves that the outer call's successful probe refers to a dead row.
			CHECK(queue(replacement) == RENDER_RESULT_OK);
			afterReplacement = device.probes;
		};
		CHECK(queue(packet) == (replaceTexture ? RENDER_RESULT_INVALID_ARGUMENT : RENDER_RESULT_OK));
		CHECK(afterReplacement && !device.onProbe);
		if (!replaceTexture) CHECK(device.probes > afterReplacement); // Independent retention.
		device.onProbe = nullptr;
		CHECK(!resources.Destroy(replacement.textures[0]));
		// A still-valid texture must reacquire its own pin. A stale one must
		// add no row. Subsequent live probes can borrow the new owner again.
		const unsigned owners = replaceTexture ? 1U : 2U;
		for (unsigned i = owners; i < 96; ++i)
			CHECK(queue(replacement) == RENDER_RESULT_OK);
		struct ProbeSink : PassRecordingSink
		{
			GpuHandle expected;
			RenderResult TrySubmitNativeDeferredSprites(const NativeSortedPass &pass,
				const DeferredSortedSprites &sprites, bool &accepted) override
			{
				CHECK(pass.identity == 78 && pass.textures[0].IsValid());
				CHECK(sprites.sources.size() == 96 && sprites.bindings.size() == 1 &&
					sprites.bindings[0].textures[0] == expected);
				accepted = false;
				return RENDER_RESULT_OK;
			}
		} sink;
		sink.expected = replacement.textures[0];
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
		CHECK(NativeSortingRendererTestBindingAliases() == 96 - owners);
		CHECK(sink.batches.size() == 1 && sink.batches[0].indices.size() == 96 * 18);
		CHECK(resources.Destroy(replacement.textures[0]));
	}
	CHECK(resources.Shutdown() == RENDER_RESULT_OK && host.Detach() == RENDER_RESULT_OK);
}
#endif

void TestDeferredSpriteAdmission()
{
	struct Sink : PreparationContractSink
	{
		NativeSortingRenderer *clear = nullptr;
		unsigned attempts = 0;
		bool admit = true, fail = false, throwAfterAdmission = false;
		RenderResult TrySubmitNativeDeferredSprites(const NativeSortedPass &pass,
			const DeferredSortedSprites &sprites, bool &accepted) override
		{
			++attempts;
			accepted = admit;
			if (!admit) return fail ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
			if (clear)
			{
				clear->Clear();
				QueueBillboards(*clear, 91, 1);
			}
			CHECK(pass.identity == 78 && pass.captured);
			CHECK(((sprites.mxcsr ^ _mm_getcsr()) & 0xffc0U) == 0);
			// Reconstruct the scalar reference using only the borrowed view,
			// after any reentrant Clear. Compare every packed byte and run.
			struct Triangle { unsigned source, first; float depth; };
			std::vector<Triangle> order;
			for (auto t : sprites.triangles)
				order.push_back({t.submissionIndex, t.firstIndex, t.depth});
			triangle_order::Sort(order.data(), order.data() + order.size());
			std::vector<unsigned short> indices;
			std::vector<NativeSortedDraw> draws;
			unsigned group = ~0U;
			for (auto t : order)
			{
				const auto &source = sprites.sources[t.source];
				const auto &binding = sprites.bindings[source.binding];
				if (group != binding.group)
				{
					group = binding.group;
					draws.emplace_back(*binding.state, sprites.declaration);
					auto &packet = draws.back().packet;
					packet.texturePresenceMask = binding.mask;
					std::copy_n(binding.textures, LEGACY_TEXTURE_STAGE_COUNT, packet.textures);
					packet.vertexOffset = 0;
					packet.vertexCount = static_cast<unsigned>(sprites.vertices.size() / packet.vertexStride);
					packet.startIndex = static_cast<unsigned>(indices.size());
					packet.indexCount = 0;
				}
				draws.back().packet.indexCount += 3;
				for (unsigned i = 0; i < 3; ++i)
					indices.push_back(static_cast<unsigned short>(source.bias +
						sprites.indices[source.indexBase + t.first + i]));
			}
			unsigned submitted = 0;
			CHECK(SubmitNativeSortedPassBatch(pass, draws.data(), static_cast<unsigned>(draws.size()),
				sprites.vertices.data(), sprites.vertices.size(), indices.data(),
				indices.size() * sizeof(unsigned short), &submitted) == RENDER_RESULT_OK);
			CHECK(submitted == draws.size());
			if (throwAfterAdmission) throw RENDER_RESULT_FAILED;
			return fail ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
		}
	};
	auto queue = [](NativeSortingRenderer &renderer) {
		for (unsigned i = 0; i < 100; ++i)
			QueueBillboards(renderer, i, 1 + i % 12, i % 7 == 0, false, i % 5 == 0);
		NativeSortedPass pass;
		pass.captured = true;
		pass.identity = 78;
		pass.viewport = RenderViewport(0, 0, 1920, 1080, 0, 1);
		NativeDrawPacket packet = BillboardPacket(1);
		packet.minimumVertexIndex = 65532;
		const unsigned short narrowed[] = {65532, 65533, 65534, 65534, 65535, 65532};
		BillboardVertex vertices[4] = {};
		LegacyLogicalState state;
		state.pipeline.shaderBits = 100;
		GameBoundingSphere sphere = {};
		sphere.radius = 2;
		sphere.centerZ = 1;
		CHECK(renderer.Queue(state, packet, vertices, sizeof(vertices), narrowed, sizeof(narrowed),
			&sphere, &pass) == RENDER_RESULT_OK);
	};
	NativeSortingRendererTestSetCohort(0);
	NativeSortingRendererTestSetCompact(1);
	NativeSortingRendererTestSetDefer(0);
	NativeSortingRenderer reference;
	queue(reference);
	Sink expected;
	CHECK(reference.Flush(expected) == RENDER_RESULT_OK && reference.Empty());
	CHECK(!expected.attempts && expected.calls == 1);
	NativeSortingRendererTestSetDefer(1);
	for (unsigned mode = 0; mode < 6; ++mode)
	{
		NativeSortingRenderer renderer;
		Sink sink;
		queue(renderer);
		sink.admit = mode != 1 && mode != 2;
		sink.fail = mode == 2 || mode == 3 || mode == 5;
		sink.throwAfterAdmission = mode == 5;
		if (mode == 4) sink.clear = &renderer;
		CHECK(renderer.Flush(sink) == (sink.fail ? RENDER_RESULT_FAILED : RENDER_RESULT_OK));
		CHECK(sink.attempts == 1);
		if (sink.fail)
		{
			CHECK(!renderer.Empty() && !NativeSortingRendererTestLastRetryOrderBytes());
			sink.fail = false;
			sink.admit = true;
			CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
			CHECK(sink.attempts == (mode == 2 ? 2U : 1U));
		}
		CheckPreparationContractSinks(expected, sink);
		if (mode == 4)
		{
			CHECK(!renderer.Empty() && renderer.Flush(sink) == RENDER_RESULT_OK);
			CHECK(sink.attempts == 1 && sink.calls == 2);
		}
		CHECK(renderer.Empty());
	}

	// Reuse the packet only with its exact state. Half the continuations
	// alternate to a different cull mode. A generation change halfway
	// through the cohort replaces the anchor even though its slot is unchanged.
	auto warm = [](NativeSortingRenderer &renderer, bool stream, bool streak = false) {
		ResetTrackedLegacyState();
		SeedTrackedLegacyPipelineState();
		CHECK(TrackLegacyTexturePresence(0, true));
		const RenderMatrix4 camera;
		NativeSortedPass pass;
		pass.captured = true;
		pass.identity = 78;
		pass.viewport = RenderViewport(0, 0, 1920, 1080, 0, 1);
		auto packet = BillboardPacket(3);
		packet.texturePresenceMask = 1;
		const unsigned short indices[] = {0,1,2,2,3,0, 4,5,6,6,7,4, 8,9,10,10,11,8};
		for (unsigned i = 0; i < 96; ++i)
		{
			packet.textures[0] = GpuHandle(17, 3 + i / 48);
			TrackLegacyCullState((i & 1) != 0, false);
			LegacyBillboardSnapshot lease;
			const auto *held = lease.TryAcquire(camera);
			CHECK(held);
			if (!held) return;
			BillboardVertex vertices[12] = {};
			for (unsigned j = 0; j < 12; ++j)
			{
				vertices[j].z = static_cast<float>((i + j) % 7);
				vertices[j].color = i;
			}
			if (streak)
			{
				unsigned short strip[] = {0,1,2,2,1,3, 3,4,5,5,4,6, 7,8,9,9,10,11};
				GameBoundingSphere sphere(0.f, 0.f, static_cast<float>(i % 5) - 2.f, i % 3 ? 1.f : 0.f);
				if (!stream || i % 48 < 2)
				{
					CHECK(renderer.Queue(*held, packet, vertices, sizeof(vertices), strip, sizeof(strip),
						&sphere, &pass) == RENDER_RESULT_OK);
					if (stream && i % 48 == 1) renderer.TestSeedSpriteStream();
				}
				else
				{
					// The copied state has no lease even though every byte matches.
					const auto copy = *held;
					CHECK(NativeW3DRecoveryTestAccess::QueueStreak(renderer, i / 48 * 48 + 2,
						i == 5 ? copy : *held, packet, vertices, sizeof(vertices), strip,
						sizeof(strip), sphere) == RENDER_RESULT_OK);
				}
				memset(vertices, 0xff, sizeof(vertices));
				memset(strip, 0xff, sizeof(strip));
			}
			else if (!stream || i % 48 < 2)
			{
				CHECK(renderer.Queue(*held, packet, vertices, sizeof(vertices), indices, sizeof(indices),
					nullptr, &pass) == RENDER_RESULT_OK);
				if (stream && i % 48 == 1) renderer.TestSeedSpriteStream();
			}
			else CHECK(renderer.TestSpriteStream(pass, *held, packet, vertices, indices, true));
		}
		CHECK(renderer.TestBorrowedStates() == (stream && !streak ? 46U : 0U));
	};
	struct WarmSink : Sink
	{
		RenderResult TrySubmitNativeDeferredSprites(const NativeSortedPass &pass,
			const DeferredSortedSprites &sprites, bool &accepted) override
		{
			CHECK(sprites.sources.size() == 96 && sprites.bindings.size() == 4);
			for (unsigned i = 0; i < sprites.sources.size(); ++i)
			{
				const auto &binding = sprites.bindings[sprites.sources[i].binding];
				CHECK(binding.textures[0] == GpuHandle(17, 3 + i / 48));
				CHECK(binding.state->pipeline.rasterizer.cullMode == ((i & 1) ? RENDER_CULL_BACK : RENDER_CULL_NONE));
			}
			return Sink::TrySubmitNativeDeferredSprites(pass, sprites, accepted);
		}
	};
	NativeSortingRendererTestSetDefer(0);
	NativeSortingRenderer cold;
	warm(cold, false);
	Sink normal;
	CHECK(cold.Flush(normal) == RENDER_RESULT_OK && cold.Empty());
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
	NativeSortingRendererTestSetQuadSubmit(true);
#endif
	for (bool intern : {false, true})
		for (bool admit : {false, true})
		{
			NativeSortingRendererTestSetDefer(1);
			NativeSortingRendererTestSetIntern(intern);
			NativeSortingRenderer renderer;
			if (intern)
			{
				// Retiring this unrelated, non-arena prefix moves both owners
				// and all borrowed rows before the deferred pass is resolved.
				std::vector<TestVertex> prefix;
				MakeVertices(prefix, {1.f, 2.f, 3.f});
				QueueOne(renderer, 9000, prefix, {0, 1, 2}, nullptr);
			}
			warm(renderer, true);
			if (intern)
			{
				RecordingSink prefix;
				CHECK(renderer.Flush(prefix, true) == RENDER_RESULT_OK && !renderer.Empty());
				CHECK(prefix.calls == 1);
			}
			WarmSink sink;
			sink.admit = admit;
			CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
			CHECK(sink.attempts == 1 && NativeSortingRendererTestBindingAliases() == 46);
			CheckPreparationContractSinks(normal, sink);
		}
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
	// Two 46-row warm intervals per cohort, including after prefix retirement.
	CHECK(NativeSortingRendererTestFoldedNodes() == 4U * 2 * 45);
	CHECK(!NativeSortingRendererTestExpandedNodes());
	NativeSortingRendererTestSetQuadSubmit(false);
#endif
	NativeSortingRendererTestSetIntern(false);
#if !defined(_M_ARM64EC)
	NativeSortingRendererTestSetDefer(0);
	NativeSortingRenderer ordinaryStreaks;
	warm(ordinaryStreaks, false, true);
	Sink streakReference;
	CHECK(ordinaryStreaks.Flush(streakReference) == RENDER_RESULT_OK && ordinaryStreaks.Empty());
	NativeSortingRendererTestSetStreakStream(true);
	for (bool retry : {false, true})
	{
		NativeSortingRendererTestSetDefer(1);
		NativeSortingRenderer renderer;
		warm(renderer, true, true);
		WarmSink sink;
		sink.fail = retry;
		sink.admit = retry;
		CHECK(renderer.Flush(sink) == (retry ? RENDER_RESULT_FAILED : RENDER_RESULT_OK));
		CHECK(sink.attempts == 1 && NativeSortingRendererTestBindingAliases() == 45);
		if (retry)
		{
			sink.fail = false;
			CHECK(!renderer.Empty() && renderer.Flush(sink) == RENDER_RESULT_OK);
		}
		CHECK(renderer.Empty() && sink.attempts == 1);
		CheckPreparationContractSinks(streakReference, sink);
	}
	TestStreakProbeReentry();
	NativeSortingRendererTestSetStreakStream(false);
#endif
	ResetTrackedLegacyState();

	// Three states collide in the single shader slot and evict one another
	// from the recent pair. Even if the last shader slot remains a hit
	// after the 64 pooled states fill, 384 sources exceed 256 bindings.
	// Interning needs three byte images and six (image, generation) pairs.
	static constexpr unsigned sourceCount = 384;
	static constexpr unsigned patterns[] = {0U, 0x80000000U, 0x3f800000U};
	auto queueCollisions = [](NativeSortingRenderer &renderer, bool uniqueTextures) {
		NativeSortedPass pass;
		pass.captured = true;
		pass.identity = 78;
		pass.viewport = RenderViewport(0, 0, 1920, 1080, 0, 1);
		NativeDrawPacket packet = BillboardPacket(1);
		LegacyLogicalState state;
		state.pipeline.shaderBits = 100;
		packet.texturePresenceMask = state.texturePresenceMask = 1;
		const unsigned short indices[] = {0, 1, 2, 2, 3, 0};
		for (unsigned i = 0; i < sourceCount; ++i)
		{
			memcpy(&state.constants.pixelShaderConstants[LEGACY_PIXEL_CONSTANT_COUNT - 1].w,
				&patterns[i % 3], sizeof(unsigned));
			packet.textures[0] = GpuHandle(17, 1 + (uniqueTextures ? i : i % 2));
			BillboardVertex vertices[4] = {};
			for (auto &v : vertices)
			{
				v.z = static_cast<float>(i % 11);
				v.color = i;
			}
			CHECK(renderer.Queue(state, packet, vertices, sizeof(vertices), indices,
				sizeof(indices), nullptr, &pass) == RENDER_RESULT_OK);
		}
	};
	struct InternSink : Sink
	{
		RenderResult TrySubmitNativeDeferredSprites(const NativeSortedPass &pass,
			const DeferredSortedSprites &sprites, bool &accepted) override
		{
			CHECK(sprites.sources.size() == sourceCount && sprites.bindings.size() == 6);
			const LegacyLogicalState *images[3] = {};
			for (size_t i = 0; i < sprites.sources.size(); ++i)
			{
				const auto &binding = sprites.bindings[sprites.sources[i].binding];
				CHECK(binding.mask == 1 && binding.textures[0] == GpuHandle(17, 1 + unsigned(i % 2)));
				CHECK(binding.group == i % 6);
				CHECK(!memcmp(&binding.state->constants.pixelShaderConstants[LEGACY_PIXEL_CONSTANT_COUNT - 1].w,
					&patterns[i % 3], sizeof(unsigned)));
				if (i < 3) images[i] = binding.state;
				else CHECK(images[i % 3] == binding.state);
			}
			return Sink::TrySubmitNativeDeferredSprites(pass, sprites, accepted);
		}
	};
	NativeSortingRenderer original;
	queueCollisions(original, false);
	Sink ordinary;
	CHECK(original.Flush(ordinary) == RENDER_RESULT_OK && original.Empty() && !ordinary.attempts);
	NativeSortingRendererTestSetIntern(true);
	for (unsigned mode = 0; mode < 3; ++mode)
	{
		NativeSortingRenderer renderer;
		queueCollisions(renderer, false);
		InternSink sink;
		sink.admit = mode != 1;
		if (mode == 2) sink.clear = &renderer;
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && sink.attempts == 1);
		CheckPreparationContractSinks(ordinary, sink);
		CHECK(renderer.Empty() == (mode != 2));
	}
	NativeSortingRenderer distinct;
	queueCollisions(distinct, true);
	Sink overflow;
	CHECK(distinct.Flush(overflow) == RENDER_RESULT_OK && distinct.Empty());
	CHECK(!overflow.attempts && overflow.calls == 1);
	NativeSortingRendererTestSetIntern(false);
	NativeSortingRendererTestSetDefer(0);
	NativeSortingRendererTestSetCompact(0);
	NativeSortingRendererTestSetCohort(-1);
}
#endif

void TestCompactSorting()
{
#if defined(_M_X64) || defined(__x86_64__)
	struct RestoreControl
	{
		unsigned saved = _mm_getcsr();
		~RestoreControl() { _mm_setcsr(saved); }
	} control;

	// Compare input ordinal, original first index and exact depth bits.
	// Include uneven partitions and depth ties at both SIMD block edges.
	unsigned seed = 0x72fac923U;
	for (unsigned n : {1U, 16U, 17U, 18U, 19U, 20U, 33U, 34U, 35U, 36U, 63U, 64U, 65U, 79U, 80U, 95U, 96U,
		111U, 127U, 128U, 129U, 257U, 769U, 4096U, 8191U, 16383U})
	{
		std::vector<float> depths(n);
		for (unsigned shape = 0; shape < 8; ++shape)
		{
			for (unsigned i = 0; i < n; ++i)
			{
				seed = seed * 1664525U + 1013904223U;
				switch (shape)
				{
					case 0: depths[i] = (i & 1U) ? -0.0f : 0.0f; break;
					case 1: depths[i] = static_cast<float>(i / 2); break;
					case 2: depths[i] = static_cast<float>((n - i) / 4); break;
					case 3: depths[i] = static_cast<float>(seed >> 29); break;
					case 4: depths[i] = i % 16 == 15 ? 1.f : -1.f; break;
					case 5: depths[i] = static_cast<float>(seed >> 8); break;
					case 6: depths[i] = (seed & 256U) ? 0.f : std::numeric_limits<float>::denorm_min(); break;
					default: depths[i] = (i & 15U) ? -0.25f : static_cast<float>(seed % 23); break;
				}
			}
			for (unsigned daz : {0U, 64U})
			{
				_mm_setcsr(((control.saved | _MM_MASK_MASK) & ~64U) | daz);
				CHECK(NativeSortingRendererTestCompactOrder(depths.data(), n));
			}
		}
	}

	// Exercise every eight-position pattern of below/equal/above, including
	// a center stop, a crossed scan, and an exhausted mask after a swap.
	// The first, middle and last records force the same zero pivot.
	for (unsigned code = 0; code < 6561; ++code)
	{
		float depths[35] = {};
		const unsigned n = 17 + code % 19;
		unsigned digits = code;
		for (unsigned i = 0; i < 8; ++i, digits /= 3)
			depths[2 + i * (n - 4) / 7] = static_cast<float>(digits % 3) - 1.f;
		depths[1] = depths[n / 2];
		depths[n / 2] = -1.f;
		depths[n - 1] = 1.f;
		CHECK(NativeSortingRendererTestCompactOrder(depths, n));
	}
	const float tiny = std::numeric_limits<float>::denorm_min();
	const float huge = (std::numeric_limits<float>::max)();
	for (unsigned round : {0U, 0x2000U, 0x4000U, 0x6000U})
		for (unsigned mode : {0U, 64U, 0x8000U, 0x8040U})
		{
			_mm_setcsr(((control.saved | _MM_MASK_MASK) & ~0xe040U) | round | mode);
			float z[8] = {1e20f, -1e20f, 3.f, -3.f, -0.f, tiny, -tiny, 0.f};
			CHECK(NativeSortingRendererTestCompactPair(z));
			z[5] = z[6] = huge;
			CHECK(NativeSortingRendererTestCompactPair(z));
			z[7] = std::numeric_limits<float>::quiet_NaN();
			CHECK(NativeSortingRendererTestCompactPair(z));
		}

	NativeSortingRendererTestSetCohort(0);
	NativeSortingRendererTestSetStream(1);
	NativeSortingRendererTestSetPack(1);
	NativeSortingRendererTestResetQuads(false);
	for (bool retry : {false, true})
	{
		auto run = [&](bool direct, bool fast, PreparationContractSink &sink)
		{
			_mm_setcsr(control.saved | _MM_MASK_MASK);
			NativeSortingRendererTestSetDirect(direct ? 1 : 0);
			NativeSortingRendererTestSetCompact(fast ? 1 : 0);
			NativeSortingRenderer renderer;
			for (unsigned i = 0; i < 800; ++i)
				QueueBillboards(renderer, i, 1 + i % 10, i % 9 == 0, false, i % 5 == 0);
			if (retry)
			{
				sink.failCall = 1;
				sink.acceptedOnFailure = 4;
				CHECK(renderer.Flush(sink) == RENDER_RESULT_FAILED && !renderer.Empty());
				CHECK(NativeSortingRendererTestLastRetryOrderBytes() != 0);
				sink.failCall = 0;
				_mm_setcsr(_mm_getcsr() ^ _MM_FLUSH_ZERO_MASK);
				QueueBillboards(renderer, 800, 1);
			}
			CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
			CHECK(NativeSortingRendererTestCompactCohorts() == (direct || fast ? 1U : 0U));
			CHECK((NativeSortingRendererTestCompactBlocks() > 0) == fast);
			CHECK(NativeSortingRendererTestLastFlushWorkspaceCapacityBytes() <= 24ULL * 1024ULL * 1024ULL);
		};
		PreparationContractSink expected, actual, fast;
		run(false, false, expected);
		run(true, false, actual);
		run(false, true, fast);
		CheckPreparationContractSinks(expected, actual);
		CheckPreparationContractSinks(expected, fast);
	}
	FailureTraceEnvironment env;
	env.set("metadata-only-no-file");
	NativeSortingRendererTestSetDirect(1);
	NativeSortingRendererTestSetCompact(0);
	NativeSortingRenderer invalid;
	QueueBillboards(invalid, 1, 64);
	NativeSortedPass pass;
	pass.captured = true;
	pass.identity = 78;
	pass.viewport = RenderViewport(0, 0, 1920, 1080, 0, 1);
	BillboardVertex bad[4] = {};
	bad[3].z = std::numeric_limits<float>::quiet_NaN();
	const unsigned short ib[] = {0, 1, 2, 2, 3, 0};
	LegacyLogicalState state;
	CHECK(invalid.Queue(state, BillboardPacket(1), bad, sizeof(bad), ib, sizeof(ib), nullptr,
		&pass) == RENDER_RESULT_OK);
	RecordingSink unused;
	for (unsigned i = 0; i < 2; ++i)
	{
		sorted_diag::Scope scope(TestOriginClock);
		CHECK(invalid.Flush(unused) == RENDER_RESULT_INVALID_ARGUMENT);
		const auto &origin = scope.origin();
		CHECK(origin.present && strcmp(origin.reason, "output-depth") == 0);
		CHECK(origin.depth.present && origin.depth.outputSlot == 129 && origin.depth.batchCount == 130);
		CHECK(!NativeSortingRendererTestCompactCohorts() && !unused.calls && !invalid.Empty());
	}
	invalid.Clear();
	NativeSortingRendererTestSetCompact(1);
	QueueBillboards(invalid, 1, 64);
	BillboardVertex badPair[8] = {};
	badPair[7].z = std::numeric_limits<float>::quiet_NaN();
	const unsigned short pairIndices[] = {0, 1, 2, 2, 3, 0, 4, 5, 6, 6, 7, 4};
	CHECK(invalid.Queue(state, BillboardPacket(2), badPair, sizeof(badPair), pairIndices,
		sizeof(pairIndices), nullptr, &pass) == RENDER_RESULT_OK);
	for (unsigned i = 0; i < 2; ++i)
	{
		sorted_diag::Scope scope(TestOriginClock);
		CHECK(invalid.Flush(unused) == RENDER_RESULT_INVALID_ARGUMENT);
		const auto &origin = scope.origin();
		CHECK(origin.present && strcmp(origin.reason, "output-depth") == 0);
		CHECK(origin.depth.present && origin.depth.outputSlot == 131 && origin.depth.batchCount == 132);
		CHECK(!NativeSortingRendererTestCompactCohorts() && !unused.calls && !invalid.Empty());
		CHECK(NativeSortingRendererTestCompactBlocks() == (i + 1) * 32);
	}
	invalid.Clear();
	TestBillboardPageReentrantClear();
	CHECK(NativeSortingRendererTestCompactCohorts() == 1);
	NativeSortingRendererTestSetDirect(0);
	NativeSortingRendererTestSetCompact(0);
	NativeSortingRendererTestSetStream(-1);
	NativeSortingRendererTestSetCohort(-1);
	NativeSortingRendererTestSetPack(0);
#endif
}

void TestCapturedSpritePacking()
{
	// Every selected index view starts near the R16 ceiling. Vertex and
	// index byte spans have already been narrowed by the caller. Sorting
	// touches the last source first, with intervening equal-depth groups,
	// merged runs, clipping and intentionally repeated corner references.
	auto queue = [](NativeSortingRenderer &renderer, unsigned sources, unsigned count,
		unsigned vertices, bool splitLayout, bool badIndex)
	{
		NativeSortedPass pass;
		pass.captured = true;
		pass.identity = 85;
		pass.viewport = RenderViewport(3, 4, 100, 87, .125f, .75f);
		for (unsigned i = 0; i < sources; ++i)
		{
			LegacyLogicalState state;
			state.pipeline.shaderBits = 41 + i / 2;
			state.pipeline.clipPlaneEnableMask = 1;
			state.constants.clipPlanes[0].x = 1.0f;
			state.constants.clipPlanes[0].w = -0.5f;
			NativeDrawPacket packet = BillboardPacket(1);
			packet.vertexOffset = 44;
			packet.indexOffset = 4;
			packet.startIndex = 3;
			packet.minimumVertexIndex = 65536U - vertices;
			packet.indexCount = count * 3;
			packet.vertexCount = vertices;
			if (splitLayout && i == 1) --packet.vertexLayout.elementCount;
			std::vector<BillboardVertex> vb(vertices);
			for (unsigned v = 0; v < vertices; ++v)
			{
				vb[v].x = float(v % 2);
				vb[v].z = i == 2 ? -1.f : -float(i);
				vb[v].color = (i << 16) | v;
			}
			std::vector<unsigned short> ib(count * 3);
			const unsigned corners[] = {0, 1, vertices - 1, 1, 1, 2};
			for (unsigned j = 0; j < ib.size(); ++j)
				ib[j] = static_cast<unsigned short>(packet.minimumVertexIndex + corners[j % 6]);
			if (badIndex && i + 1 == sources) ib.back() = 0;
			GameBoundingSphere sphere = {};
			sphere.centerZ = float(i);
			sphere.radius = 1;
			CHECK(renderer.Queue(state, packet, vb.data(), vb.size() * sizeof(BillboardVertex),
				ib.data(), ib.size() * sizeof(unsigned short), i % 2 ? &sphere : nullptr, &pass)
				== RENDER_RESULT_OK);
			memset(vb.data(), 0xff, vb.size() * sizeof(BillboardVertex));
			std::fill(ib.begin(), ib.end(), 0);
		}
	};

	auto compare = [&](unsigned sources, unsigned count, unsigned vertices,
		bool splitLayout, bool direct, unsigned prefix)
	{
		PreparationContractSink reference, candidate;
		auto render = [&](PreparationContractSink &sink, bool enabled)
		{
			NativeSortingRenderer renderer;
			NativeSortingRendererTestSetPack(enabled ? 1 : 0);
			NativeSortingRendererTestSetDirect(enabled ? 1 : 0);
			queue(renderer, sources, count, vertices, splitLayout, false);
			if (prefix)
			{
				sink.failCall = 1;
				sink.acceptedOnFailure = prefix;
				CHECK(renderer.Flush(sink) == RENDER_RESULT_FAILED && !renderer.Empty());
				sink.failCall = 0;
			}
			CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
			CHECK(NativeSortingRendererTestPackedCohorts() == (enabled && direct ? 1U : 0U));
#if defined(_M_X64) || defined(__x86_64__)
			CHECK(NativeSortingRendererTestCompactCohorts() == (enabled && direct ? 1U : 0U));
#endif
			CHECK(NativeSortingRendererTestGeometryBytes() <= 4ULL * 1024ULL * 1024ULL);
		};
		render(reference, false);
		render(candidate, true);
		CHECK(reference.calls == candidate.calls && reference.passIdentities == candidate.passIdentities);
		CHECK(reference.batches.size() == candidate.batches.size());
		CHECK(reference.stateBytes == candidate.stateBytes);
		for (size_t i = 0; i < reference.batches.size() && i < candidate.batches.size(); ++i)
		{
			const CapturedBatch &a = reference.batches[i], &b = candidate.batches[i];
			CHECK(a.states == b.states && a.indexCounts == b.indexCounts && a.startIndices == b.startIndices);
			CHECK(a.acceptedDrawCount == b.acceptedDrawCount && a.vertices.size() == b.vertices.size());
			if (!direct || i) CHECK(SameCapturedBatchBytes(a, b));
			else
			{
				CHECK(a.vertices != b.vertices);
				for (unsigned offset : b.vertexOffsets) CHECK(offset == 0);
			}
		}
		std::vector<CapturedDraw> a, b;
		CHECK(CaptureAcceptedDrawStream(reference, a) && CaptureAcceptedDrawStream(candidate, b));
		CHECK(SameAcceptedDrawStream(a, b));
	};
	NativeSortingRendererTestResetQuads(false);
	for (unsigned prefix : {0U, 1U, 2U}) compare(8, 24, 4, false, true, prefix);
	compare(2, 64, 32768, false, true, 0);
	compare(2, 64, 32769, false, false, 0);
	compare(2, 10923, 4, false, false, 0);
	compare(2, 64, 4, true, false, 0);
	compare(2, 63, 4, false, false, 0);
	NativeSortingRendererTestSetPack(1);
	NativeSortingRenderer invalid;
	RecordingSink unused;
	queue(invalid, 8, 24, 4, false, true);
	CHECK(invalid.Flush(unused) == RENDER_RESULT_INVALID_ARGUMENT && !unused.calls);
	CHECK(!NativeSortingRendererTestPackedCohorts());
	invalid.Clear();

	// Clear and requeue inside the sink before it reads the borrowed bytes.
	TestBillboardPageReentrantClear();
	CHECK(NativeSortingRendererTestPackedCohorts() == 1);
#if defined(_M_X64) || defined(__x86_64__)
	CHECK(NativeSortingRendererTestCompactCohorts() == 1);
#endif
	NativeSortingRendererTestSetDirect(0);
	NativeSortingRendererTestSetPack(0);
}

void TestBillboardPageCeilingAndReuse()
{
	NativeSortingRendererTestResetQuads(false);
	NativeSortingRenderer renderer;
	// Each full source needs more than half a page. Spill one source into
	// ordinary owned vectors when the combined retention budget is exhausted.
	for (unsigned int i = 0; i < 33; ++i)
		QueueBillboards(renderer, i, 512);
	CHECK(NativeSortingRendererTestQuadCaptures() == 32);
	CHECK(NativeSortingRendererTestQuadAllocations() == 32);
	renderer.Clear();
	CHECK(NativeSortingRendererTestGeometryBytes() == 4ULL * 1024ULL * 1024ULL);
	QueueBillboards(renderer, 80, 512);
	RecordingSink sink;
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
	QueueBillboards(renderer, 81, 512);
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
	CHECK(NativeSortingRendererTestQuadCaptures() == 34);
	CHECK(NativeSortingRendererTestQuadAllocations() == 32);
}

void TestGeometryPoolReuseAndClear()
{
	std::vector<TestVertex> large, small;
	std::vector<unsigned short> largeIndices, smallIndices;
	MakePoolFixture(large, largeIndices, 12, 1.0f, 0x11220000U);
	MakePoolFixture(small, smallIndices, 3, 2.0f, 0x33440000U);
	const std::vector<TestVertex> expected = small;
	NativeSortingRenderer renderer;
	RecordingSink first, reused;
	QueueOne(renderer, 1, large, largeIndices, 0);
	CHECK(renderer.Flush(first) == RENDER_RESULT_OK && renderer.Empty());
	CHECK(NativeSortingRendererTestGeometryBytes() >=
		large.size() * sizeof(TestVertex) + largeIndices.size() * sizeof(unsigned short));
	NativeSortingRendererTestResetGeometryHits();
	QueueOne(renderer, 2, small, smallIndices, 0);
	CHECK(NativeSortingRendererTestGeometryHits() == 2);
	// Reused buffers must contain only the new snapshot, despite both a
	// smaller upload and mutation of the caller's source after Queue.
	memset(small.data(), 0, small.size() * sizeof(TestVertex));
	CHECK(renderer.Flush(reused) == RENDER_RESULT_OK && renderer.Empty());
	CheckSinglePoolBatch(reused, 2, expected, smallIndices);

	NativeSortingRenderer cleared;
	RecordingSink afterClear;
	QueueOne(cleared, 3, large, largeIndices, 0);
	cleared.Clear();
	CHECK(cleared.Empty());
	CHECK(NativeSortingRendererTestGeometryBytes() > 0);
	NativeSortingRendererTestResetGeometryHits();
	QueueOne(cleared, 4, expected, smallIndices, 0);
	CHECK(NativeSortingRendererTestGeometryHits() == 2);
	CHECK(cleared.Flush(afterClear) == RENDER_RESULT_OK && cleared.Empty());
	CheckSinglePoolBatch(afterClear, 4, expected, smallIndices);
}

void TestGeometryPoolPartialFailureAndRetry()
{
	std::vector<TestVertex> first, pending, tail;
	std::vector<unsigned short> firstIndices, pendingIndices, tailIndices;
	MakePoolFixture(first, firstIndices, 3, 1.0f, 0x11000000U);
	MakePoolFixture(pending, pendingIndices, 6, 2.0f, 0x22000000U);
	MakePoolFixture(tail, tailIndices, 6, 3.0f, 0x33000000U);
	NativeSortingRenderer reference;
	RecordingSink expectedSink;
	QueueOne(reference, 11, first, firstIndices, 0);
	QueueOne(reference, 22, pending, pendingIndices, 0);
	QueueOne(reference, 33, tail, tailIndices, 0);
	CHECK(reference.Flush(expectedSink) == RENDER_RESULT_OK);

	NativeSortingRenderer renderer;
	RecordingSink actualSink;
	QueueOne(renderer, 11, first, firstIndices, 0);
	QueueOne(renderer, 22, pending, pendingIndices, 0);
	actualSink.failCall = 1;
	actualSink.acceptedOnFailure = 1;
	CHECK(renderer.Flush(actualSink) == RENDER_RESULT_FAILED && !renderer.Empty());
	CHECK(NativeSortingRendererTestGeometryBytes() == 0);
	CHECK(actualSink.batches.size() == 1 && actualSink.batches[0].acceptedDrawCount == 1);
	NativeSortingRendererTestResetGeometryHits();
	QueueOne(renderer, 33, tail, tailIndices, 0);
	// The unacknowledged source is the only one large enough for this Queue.
	CHECK(NativeSortingRendererTestGeometryHits() == 0);
	memset(pending.data(), 0, pending.size() * sizeof(TestVertex));
	actualSink.failCall = 0;
	CHECK(renderer.Flush(actualSink) == RENDER_RESULT_OK && renderer.Empty());
	std::vector<CapturedDraw> expected, actual;
	CHECK(CaptureAcceptedTriangleStream(expectedSink, expected));
	CHECK(CaptureAcceptedTriangleStream(actualSink, actual));
	CHECK(expected.size() == 5 && SameAcceptedDrawStream(expected, actual));
	NativeSortingRendererTestResetGeometryHits();
	QueueOne(renderer, 44, tail, tailIndices, 0);
	CHECK(NativeSortingRendererTestGeometryHits() == 2);
	renderer.Clear();
}

void TestGeometryPoolOversizeAndBudget()
{
	const unsigned long long limit = 4ULL * 1024ULL * 1024ULL;
	const std::vector<unsigned short> triangle = {0, 1, 2};
	// Exercise the byte limit independently of the vertex layout.
	const size_t fullBatchBytes = 512U * 4U * 44U;
	const size_t vertexCount = fullBatchBytes / sizeof(TestVertex);
	CHECK(vertexCount * sizeof(TestVertex) == fullBatchBytes);
	std::vector<TestVertex> small(3), bigVertices(vertexCount + 1);
	std::vector<unsigned short> bigIndices(32769); // 65538 bytes, whole triangles
	for (size_t i = 0; i < bigIndices.size(); ++i)
		bigIndices[i] = static_cast<unsigned short>(i % 3);
	{
		NativeSortingRenderer renderer;
		std::vector<TestVertex> fullBatch(vertexCount);
		QueueOne(renderer, 1, fullBatch, triangle, 0);
		renderer.Clear();
		CHECK(NativeSortingRendererTestGeometryBytes() >= fullBatchBytes);
		NativeSortingRendererTestResetGeometryHits();
		QueueOne(renderer, 2, fullBatch, triangle, 0);
		CHECK(NativeSortingRendererTestGeometryHits() == 2);
		renderer.Clear();
	}
	{
		NativeSortingRenderer renderer;
		QueueOne(renderer, 1, bigVertices, triangle, 0);
		renderer.Clear();
		CHECK(NativeSortingRendererTestGeometryBytes() <= 64ULL * 1024ULL);
		NativeSortingRendererTestResetGeometryHits();
		QueueOne(renderer, 2, bigVertices, triangle, 0);
		CHECK(NativeSortingRendererTestGeometryHits() == 1); // only the IB
		renderer.Clear();
	}
	{
		NativeSortingRenderer renderer;
		QueueOne(renderer, 1, small, bigIndices, 0);
		renderer.Clear();
		CHECK(NativeSortingRendererTestGeometryBytes() <= 64ULL * 1024ULL);
		NativeSortingRendererTestResetGeometryHits();
		QueueOne(renderer, 2, small, bigIndices, 0);
		CHECK(NativeSortingRendererTestGeometryHits() == 1); // only the VB
		renderer.Clear();
	}
	{
		// More than 4 MiB of eligible, simultaneously live geometry. Clear
		// retires it all at once, exercising the aggregate cache ceiling.
		const unsigned int count = 160;
		std::vector<TestVertex> medium(2048);
		CHECK(static_cast<unsigned long long>(count) * medium.size() *
			sizeof(TestVertex) > limit);
		NativeSortingRenderer renderer;
		for (unsigned int i = 0; i < count; ++i)
			QueueOne(renderer, i, medium, triangle, 0);
		renderer.Clear();
		CHECK(renderer.Empty());
		CHECK(NativeSortingRendererTestGeometryBytes() > 0);
		CHECK(NativeSortingRendererTestGeometryBytes() <= limit);
		NativeSortingRendererTestResetGeometryHits();
		QueueOne(renderer, 999, medium, triangle, 0);
		CHECK(NativeSortingRendererTestGeometryHits() > 0);
		renderer.Clear();
		CHECK(NativeSortingRendererTestGeometryBytes() <= limit);
	}
}

class ReentrantGeometryPoolSink : public RecordingSink
{
public:
	explicit ReentrantGeometryPoolSink(NativeSortingRenderer &renderer, bool clearBeforeQueue = false)
		: owner(renderer), queued(false), clearFirst(clearBeforeQueue) {}
	RenderResult SubmitNativeSortedPassBatch(const NativeSortedPass &pass,
		const NativeSortedDraw *draws, unsigned int drawCount,
		const void *vertices, size_t vertexBytes, const void *indices,
		size_t indexBytes, unsigned int *accepted) override
	{
		if (!queued)
		{
			queued = true;
			CHECK(drawCount == 1 && draws != 0 && vertices != 0 && indices != 0);
			if (drawCount != 1 || draws == 0 || vertices == 0 || indices == 0)
				return RENDER_RESULT_INVALID_ARGUMENT;
			const NativeSortedPass savedPass = pass;
			const unsigned int savedState = draws[0].state.pipeline.shaderBits;
			const NativeDrawPacket savedPacket = draws[0].packet;
			const unsigned char *vb = static_cast<const unsigned char *>(vertices);
			const unsigned char *ib = static_cast<const unsigned char *>(indices);
			const std::vector<unsigned char> savedVertices(vb, vb + vertexBytes);
			const std::vector<unsigned char> savedIndices(ib, ib + indexBytes);
			// Exercise both vector growth and Clear while the sink still holds
			// the current draw, geometry, and pass references.
			if (clearFirst) owner.Clear();
			const unsigned int count = clearFirst ? 1U : 128U;
			for (unsigned int i = 0; i < count; ++i)
			{
				NativeSortedPass next = savedPass;
				next.identity = 10000 + i;
				next.viewport.x = static_cast<int>(i);
				QueueCapturedPassTriangle(owner, next, 50000 + i, 10.0f);
			}
			CHECK(pass.captured == savedPass.captured && pass.identity == savedPass.identity);
			CHECK(pass.target.color.resource == savedPass.target.color.resource);
			CHECK(pass.viewport.x == savedPass.viewport.x && pass.viewport.width == savedPass.viewport.width);
			CHECK(draws[0].state.pipeline.shaderBits == savedState);
			CHECK(draws[0].packet.vertexCount == savedPacket.vertexCount &&
				draws[0].packet.indexCount == savedPacket.indexCount &&
				draws[0].packet.vertexOffset == savedPacket.vertexOffset &&
				draws[0].packet.startIndex == savedPacket.startIndex);
			CHECK(memcmp(vertices, savedVertices.data(), vertexBytes) == 0);
			CHECK(memcmp(indices, savedIndices.data(), indexBytes) == 0);
		}
		passIds.push_back(pass.identity);
		return RecordingSink::SubmitNativeSortedBatch(draws, drawCount, vertices,
			vertexBytes, indices, indexBytes, accepted);
	}
	NativeSortingRenderer &owner;
	bool queued;
	bool clearFirst;
	std::vector<NativeW3DSubmissionSequence> passIds;
};

void TestGeometryPoolReentrantQueue()
{
	NativeSortingRenderer renderer;
	NativeSortedPass pass;
	pass.captured = true;
	pass.identity = 77;
	pass.target.useBackBufferColor = false;
	pass.target.hasColor = true;
	pass.target.color.resource = GpuHandle(17, 3);
	pass.viewport = RenderViewport(9, 5, 256, 256, .125f, .875f);
	QueueCapturedPassTriangle(renderer, pass, 42, 1.0f);
	ReentrantGeometryPoolSink sink(renderer);
	for (unsigned int attempt = 0; attempt < 3 && !renderer.Empty(); ++attempt)
		CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(renderer.Empty() && sink.queued);
	CHECK(sink.batches.size() == 129 && sink.passIds.size() == 129);
	for (size_t i = 0; i < sink.batches.size() && i < sink.passIds.size(); ++i)
	{
		const CapturedBatch &batch = sink.batches[i];
		CHECK(batch.states.size() == 1 && batch.acceptedDrawCount == 1);
		if (batch.states.size() == 1)
			CHECK(batch.states[0] == (i == 0 ? 42 : 50000 + i - 1));
		CHECK(sink.passIds[i] == (i == 0 ? 77 : 10000 + i - 1));
	}
}

void TestGeometryPoolReentrantClear()
{
	NativeSortingRenderer renderer;
	NativeSortedPass pass;
	pass.captured = true;
	pass.identity = 77;
	pass.target.useBackBufferColor = false;
	pass.target.hasColor = true;
	pass.target.color.resource = GpuHandle(17, 3);
	pass.viewport = RenderViewport(9, 5, 256, 256, .125f, .875f);
	QueueCapturedPassTriangle(renderer, pass, 42, 1.0f);
	ReentrantGeometryPoolSink sink(renderer, true);
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.queued && !renderer.Empty());
	CHECK(sink.batches.size() == 1 && sink.passIds.size() == 1);
	if (sink.batches.size() == 1 && sink.passIds.size() == 1)
	{
		CHECK(sink.passIds[0] == 77);
		CHECK(sink.batches[0].states.size() == 1 && sink.batches[0].states[0] == 42);
	}
	CHECK(renderer.Flush(sink) == RENDER_RESULT_OK && renderer.Empty());
	CHECK(sink.batches.size() == 2 && sink.passIds.size() == 2);
	if (sink.batches.size() == 2 && sink.passIds.size() == 2)
	{
		CHECK(sink.passIds[1] == 10000);
		CHECK(sink.batches[1].states.size() == 1 && sink.batches[1].states[0] == 50000);
	}
}


int main()
{
	// Keep this focused test within the project validation budget even when the
	// host exposes more logical processors.
	rts::JobSystem::setStartupWorkerCount(6);
	TestSortedStream();
	TestBillboardPageParityAndRetry();
	TestBillboardPageValidation();
	TestBillboardPageReentrantClear();
	TestBillboardPageCeilingAndReuse();
	TestCapturedSpritePacking();
	TestCompactSorting();
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	TestDeferredSpriteAdmission();
#if defined(RTS_HAS_DEFERRED_SPRITE_PACK)
	TestDeferredSpritePack();
	TestSpritePacketGeometry();
	TestSpriteTextureTails();
#endif
	TestWarmSpriteStream();
#if defined(RTS_HAS_NATIVE_POINT_KEYS)
	TestWarmCornerCapture();
	TestWarmCornerFailureOrder();
	TestSubmittedQuadOrder();
	NativeSortingRendererTestSetQuadSubmit(true);
	TestWarmSpriteStream();
	// Reentrant Clear and partial acknowledgement fold the raw streams
	// once each. Key pages are a different representation and must decline.
	CHECK(NativeSortingRendererTestFoldedNodes() == 2U * 93);
	CHECK(!NativeSortingRendererTestExpandedNodes());
	NativeSortingRendererTestSetQuadSubmit(true);
	TestWarmCornerFailureOrder();
	// Two declined bad tails expand. The accepted retry keeps its first order.
	CHECK(NativeSortingRendererTestFoldedNodes() == 5U * 93);
	CHECK(NativeSortingRendererTestExpandedNodes() == 2U * 93);
	NativeSortingRendererTestSetQuadSubmit(false);
	TestPointKeySlice();
#endif
#endif
	TestGeometryPoolReuseAndClear();
	TestGeometryPoolPartialFailureAndRetry();
	TestGeometryPoolOversizeAndBudget();
	TestGeometryPoolReentrantQueue();
	TestGeometryPoolReentrantClear();
	TestSortedFirstOrigin();
	TestNonfiniteDepthSnapshot();
	TestDepthSnapshotMissingBounds();
	TestImmutableDrawStateLifetime();
	TestCompactInterleavedRunsAndPrefixRetry();
	TestRepeatedEmitterPacketsAndRetry();
	TestDrawReserveHintRetainsCoalescedCapacityAndExactRetryBytes();
	TestBoundedPreparationBatchesMatchFormerPreparationStream();
	TestCohortPartitionTies();
	TestCohortScratchPrefix();
	TestCameraSpaceDepthPolicyAndCapturedIndices();
	TestPackedRunBoundariesAndEveryRetryPrefix();
	TestNodeOrderingAndFlushBoundary();
	TestStableNodeOrderingPreservesEqualDepthAndSplice();
	TestPerTriangleDepthOrder();
	TestMixedGeometryPreservesSortedOrder();
	TestSameSubmissionTrianglesBeforeIncompatibleSubmission();
	TestFailureAfterFirstChunkRetainsOnlyPendingGeometry();
	TestPartialDrawFailureRetryMatchesOneShotOutput();
#if defined(_M_X64) || defined(__x86_64__)
	TestRetryKeepsOriginalOrderAcrossFloatingPointChanges();
#endif
	TestFlushLocalScratchReuseMixedSizesAndRetry();
	TestFlushWorkspaceReusePreservesRepeatedBatchBytes();
	TestActualWorkspaceTrimPreservesNormalAndPartialRetryBytes();
	TestStableNodeOrderingPartialAckRetryMatchesOneShotOutput();
	TestCanonicalTieRetryAndQueueExtension();
	TestMixedLayoutCohortAndClear();
	TestIndexChunkCohortQueueExtension();
	TestCapturedPassFailureAndTail();
	TestDeferredOutputIntervalAndRetry();
	TestCapturedDrawRejectsIndexOutsideDeclaredVertexRange();
	TestAdjacentSameStateSourcesCoalesceWithoutChangingTriangles();
	TestAdjacentSameStateCoalescingKeyBoundaries();
	TestSortedStateSnapshotsArePinnedAndReusable();
#if defined(_WIN64)
	TestBillboardStateAlternation();
#endif
	TestInterleavedChunkStatesPreserveBindingsOnRetry();
	TestAdjacentSameStateStrideDifferenceDoesNotCoalesce();
	TestUnsupportedGeometryStillFailsQueueValidation();
	TestPartialMergedDrawAcknowledgementAcrossSources();
	TestCoalescedRunsResetAcrossR16ChunksAndRetry();
	TestLinearOffsetWorkspaceAlternatingLayouts();
	CHECK(NativeSortingRendererTestRetireAllComplete());
	CHECK(NativeSortingRendererTestRetireMixedPending());
	return failures == 0 ? 0 : 1;
}
