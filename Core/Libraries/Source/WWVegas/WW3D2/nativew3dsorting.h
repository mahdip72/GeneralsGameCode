/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#ifndef RTS_WW3D2_NATIVEW3DSORTING_H
#define RTS_WW3D2_NATIVEW3DSORTING_H

#include "Renderer/NativeW3DRenderer.h"
#include "Renderer/NativeW3DResources.h"
#include "Renderer/RenderGameClient.h"

#include <stddef.h>

namespace rts
{
namespace render
{

// Output affinity and owning resource references for one deferred pass. A
// content lease is deliberately not substituted for these allocation pins.
struct NativeSortedPass
{
	NativeSortedPass() : captured(false), identity(0), target(), viewport(),
		textures(), color(), depth() {}
	bool captured;
	NativeW3DSubmissionSequence identity;
	RenderTargetBinding target;
	RenderViewport viewport;
	NativeW3DTextureRetention textures[LEGACY_TEXTURE_STAGE_COUNT];
	NativeW3DTextureRetention color;
	NativeW3DTextureRetention depth;
};

// A draw group is one contiguous run of triangles that originated from the
// same legacy sorting node.  The packet deliberately contains no temporary
// resource handles; the sink binds one shared transient vertex/index pair for
// the complete batch before submitting each state group.
struct NativeSortedDraw
{
	// The caller owns the immutable state for the entire synchronous sink
	// call. Queued backend commands must take their own copy before returning.
	explicit NativeSortedDraw(const LegacyLogicalState &sourceState) : state(sourceState) {}
	NativeSortedDraw(const LegacyLogicalState &sourceState, const NativeDrawPacket &sourcePacket)
		: state(sourceState), packet(sourcePacket) {}
	NativeSortedDraw(const LegacyLogicalState &&) = delete;
	NativeSortedDraw(const LegacyLogicalState &&, const NativeDrawPacket &) = delete;

	const LegacyLogicalState &state;
	NativeDrawPacket packet;
};

// Several sources may share a normalized packet across interleaved runs.
// Keep the packet outside the admission vector that callbacks
// can grow or clear. Run ranges remain immutable for prefix accounting.
struct NativeSortedRun
{
	unsigned int source;
	unsigned int vertexOffset, vertexCount;
	unsigned int startIndex, indexCount;
};

// The sorter lends exclusive scratch packets for this synchronous call.
// Resolve only one run at a time: the next one may reuse the same packet.
// Direct callers still submit fully independent, const draw arrays.
struct NativeSortedBatch
{
	NativeSortedBatch(const NativeSortedDraw *draws, unsigned int count)
		: sources(draws), sourceCount(count), runs(nullptr), drawCount(count), scratch(nullptr) {}
	NativeSortedBatch(NativeSortedDraw *packets, unsigned int count,
		const NativeSortedRun *ranges, unsigned int rangeCount)
		: sources(ranges ? packets : nullptr), sourceCount(count), runs(ranges),
		  drawCount(rangeCount), scratch(packets) {}

	bool HasStorage() const
	{
		return sources && sourceCount && sourceCount <= drawCount;
	}

	const NativeSortedDraw *Resolve(unsigned int index) const
	{
		if (!sources || index >= drawCount) return nullptr;
		if (!runs) return index < sourceCount ? &sources[index] : nullptr;
		const NativeSortedRun &run = runs[index];
		if (run.source >= sourceCount) return nullptr;
		NativeSortedDraw &draw = scratch[run.source];
		draw.packet.vertexOffset = run.vertexOffset;
		draw.packet.vertexCount = run.vertexCount;
		draw.packet.startIndex = run.startIndex;
		draw.packet.indexCount = run.indexCount;
		return &draw;
	}

	// No callback occurs within an accepted bulk submission. Only the last
	// range of each scratch packet is observable when we return to the sink.
	void ResolvePrefix(unsigned int first, unsigned int count) const
	{
		if (!runs || !sources || first > drawCount || count > drawCount - first) return;
		if (sourceCount > 64 || count <= sourceCount)
		{
			for (unsigned int i = first; i < first + count; ++i) (void)Resolve(i);
			return;
		}
		unsigned long long seen = 0;
		unsigned int remaining = sourceCount;
		for (unsigned int i = first + count; i != first; )
		{
			const unsigned int source = runs[--i].source;
			if (source >= sourceCount) continue;
			const auto bit = 1ull << source;
			if (seen & bit) continue;
			seen |= bit;
			(void)Resolve(i);
			if (!--remaining) break;
		}
	}

	const NativeSortedDraw *const sources;
	const unsigned int sourceCount;
	const NativeSortedRun *const runs;
	const unsigned int drawCount;
private:
	NativeSortedDraw *const scratch;
};

// NativeSortingRenderer owns the only deferred sorted-geometry queue.  The
// sink is intentionally narrower than NativeW3D2 so deterministic ordering
// can be tested without a device and so the sorter cannot call back through
// DrawGameSortedTriangles/FlushGameSortedTriangles.
class NativeSortedGeometrySink
{
public:
	virtual ~NativeSortedGeometrySink() {}
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	// All-or-none, including on restoration errors. A clean decline leaves
	// the original compact order available for synchronous fallback.
	virtual RenderResult TrySubmitNativeDeferredSprites(const NativeSortedPass &,
		const DeferredSortedSprites &, bool &accepted)
	{
		accepted = false;
		return RENDER_RESULT_OK;
	}
#endif
	// Compatibility sinks receive independent draw packets in the same order.
	virtual RenderResult SubmitNativeSortedPassRuns(const NativeSortedPass &pass,
		const NativeSortedBatch &batch, const void *vertexData, size_t vertexBytes,
		const void *indexData, size_t indexBytes, unsigned int *submittedDrawCount);
	// The owner may acknowledge only a contiguous prefix of draws.  A non-OK
	// result may therefore still carry a positive prefix count; the sorter
	// retires exactly that prefix and keeps every later draw for retry.
	virtual RenderResult SubmitNativeSortedBatch(
		const NativeSortedDraw *draws, unsigned int drawCount,
		const void *vertexData, size_t vertexBytes,
		const void *indexData, size_t indexBytes,
		unsigned int *submittedDrawCount) = 0;
	virtual RenderResult SubmitNativeSortedPassBatch(const NativeSortedPass &,
		const NativeSortedDraw *draws, unsigned int drawCount,
		const void *vertexData, size_t vertexBytes,
		const void *indexData, size_t indexBytes,
		unsigned int *submittedDrawCount)
	{
		return SubmitNativeSortedBatch(draws, drawCount, vertexData, vertexBytes,
			indexData, indexBytes, submittedDrawCount);
	}
};

class NativeSortingRenderer
{
public:
	NativeSortingRenderer();
	~NativeSortingRenderer();

	NativeSortingRenderer(const NativeSortingRenderer &) = delete;
	NativeSortingRenderer &operator=(const NativeSortingRenderer &) = delete;

	// The byte views are already narrowed to packet.minimumVertexIndex and
	// packet.startIndex by the caller: vertexData contains vertexCount records
	// beginning at the selected source vertex, and indexData contains
	// indexCount R16 entries beginning at the selected source index.  The
	// packet retains those logical source offsets for the sorting kernel.
	// Queue remains admitted after failure. Once a Flush acknowledges any
	// draw (including earlier successful chunks), its original submissions
	// form a sealed retry cohort. Later queued work is owned separately and
	// drains only after that cohort; it is not globally re-sorted ahead of an
	// already emitted prefix. A zero-acknowledgement failure leaves admission
	// in the same sortable cohort because no prefix has been emitted.
	RenderResult Queue(const LegacyLogicalState &state,
		const NativeDrawPacket &packet, const void *vertexData,
		size_t vertexBytes, const void *indexData, size_t indexBytes,
		const GameBoundingSphere *boundingSphere,
		const NativeSortedPass *pass = 0, bool awaitMatchingBegin = false);
	// Transfer the caller's existing pass pins on successful admission.
	RenderResult Queue(const LegacyLogicalState &state,
		const NativeDrawPacket &packet, const void *vertexData,
		size_t vertexBytes, const void *indexData, size_t indexBytes,
		const GameBoundingSphere *boundingSphere, NativeSortedPass &&pass,
		bool awaitMatchingBegin);
	// Open-frame, back-buffer geometry only. Each source keeps its own
	// range and ordering node, including any sorting sphere. Identical
	// bindings can share pins until the entire contiguous pass retires.
	RenderResult QueueBackBufferSprites(NativeW3DResources &resources,
		NativeW3DSubmissionSequence identity, RenderTargetBinding target,
		RenderViewport viewport, const LegacyLogicalState &state,
		const NativeDrawPacket &packet, const void *vertexData, size_t vertexBytes,
		const void *indexData, size_t indexBytes,
		const GameBoundingSphere *boundingSphere = nullptr);
	// Native no-frame admissions keep their captured bytes/state/viewport, but
	// cannot draw before a successful Begin for this exact output. Activation
	// commits only after target/viewport/clear admission succeeds. Generic Queue
	// callers remain immediately active. Inactive nodes are never rearranged.
	void ActivateMatchingPass(const RenderTargetBinding &target,
		NativeW3DSubmissionSequence identity);
	// Distinct contiguous captured passes are never co-sorted. The optional
	// single-cohort drain retries an older failed pass before a new clear without
	// prematurely drawing newly admitted tail work ahead of that clear.
	RenderResult Flush(NativeSortedGeometrySink &sink,
		bool firstCohortOnly = false);

	// Teardown is the one intentional discard point.  A failed Flush never
	// calls this method and therefore keeps every command available for retry.
	void Clear();
	bool Empty() const;

	// Kept public only as an incomplete type so the implementation can keep
	// all queue storage out of the product header.  Callers cannot construct or
	// inspect it; ownership remains with this class.
	struct Impl;

#if defined(RTS_NATIVE_SORTING_TESTS) && defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	void TestSeedSpriteStream();
	bool TestSpriteStream(const NativeSortedPass &pass, const LegacyLogicalState &state,
		const NativeDrawPacket &packet, const void *vertices, const void *indices, bool validPins);
	unsigned long long TestBorrowedStates() const;
#endif

private:
#ifdef _WIN64
	friend class ::NativeW3D2;
	friend class NativeW3DRecoveryTestAccess;
	unsigned long long ParticleAppends() const;
	unsigned long long ParticleStreams() const;
	void NoteDeferredScratchMiss(bool cold);
	// Only the admitted owner may borrow the header, and only during its
	// exclusive LegacyBillboardSnapshot. Queue storage never aliases it.
	bool CanPrepareParticlePacket(unsigned int vertices, const void *indices, size_t bytes) const;
	const NativeDrawPacket &PrepareParticlePacket(const NativeDrawPacket &declaration,
		const GpuHandle (&textures)[LEGACY_TEXTURE_STAGE_COUNT], unsigned int mask, unsigned int vertices);
#if defined(_M_X64) || defined(__x86_64__)
	// Only after CanPrepareParticlePacket and a successful camera lease.
	// No callback, packet mutation or allocation is permitted on this probe.
	// A non-null view belongs to this command's two empty rigid barriers.
	bool TryStreamParticle(const NativeW3DRenderer &renderer, const NativeW3DResources &resources,
		NativeW3DSubmissionSequence identity, const RenderTargetBinding &target,
		const RenderViewport &viewport, const LegacyLogicalState &state,
		const GpuHandle (&textures)[LEGACY_TEXTURE_STAGE_COUNT], unsigned int vertices,
		const void *vertexData, const ThreadedRenderOwnerView *continued);
#endif
#endif
	RenderResult QueueInternal(const LegacyLogicalState &state,
		const NativeDrawPacket &packet, const void *vertexData,
		size_t vertexBytes, const void *indexData, size_t indexBytes,
		const GameBoundingSphere *boundingSphere, const NativeSortedPass *pass,
		bool awaitMatchingBegin, NativeSortedPass *ownedPass, size_t sharedSource = 0);

	Impl *m_impl;
};

}
}

#endif
