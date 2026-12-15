#ifndef RTS_RENDERER_NATIVEW3DRENDERER_H
#define RTS_RENDERER_NATIVEW3DRENDERER_H

#include "Renderer/RendererDevice.h"

#include <Utility/stdint_adapter.h>

class NativeW3D2;

namespace rts
{
namespace render
{
class NativeW3DResources;
class NativeW3DRenderState;
class NativeW3DRecoveryTestAccess;
class NativeLine3DRenderContext;
class ThreadedSortedDrawBatch;
struct ThreadedRenderFrameCompletion;
struct ThreadedRenderMetrics;
// Native facade inputs are intentionally logical and handle-based.  Game code
// never receives a backend COM pointer or a legacy-adapter header.
struct NativeW3DRendererDescriptor
{
	NativeW3DRendererDescriptor();

	unsigned int width;
	unsigned int height;
	unsigned int adapterIndex;
	bool enableDebugLayer;
	bool enableVsync;
	bool allowSoftwareFallback;
	unsigned int multisampleCount;
};

struct NativeDrawPacket
{
	NativeDrawPacket();

	GpuHandle vertexBuffer;
	GpuHandle indexBuffer;
	GpuHandle textures[LEGACY_TEXTURE_STAGE_COUNT];
	unsigned int vertexStride;
	unsigned int vertexOffset;
	unsigned int indexOffset;
	RenderFormat indexFormat;
	RenderVertexFormat vertexFormat;
	RenderVertexLayout vertexLayout;
	RenderPrimitiveTopology topology;
	unsigned int texturePresenceMask;
	unsigned int vertexCount;
	unsigned int startVertex;
	unsigned int indexCount;
	unsigned int startIndex;
	// For deferred legacy sorting, source indices may retain their original
	// absolute vertex range while vertexData is copied from that range.  This
	// neutral value carries the old minVertexIndex without coupling the packet
	// to a retired rendering API or a title buffer class. Immediate submissions
	// leave it zero.
	unsigned int minimumVertexIndex;
	int baseVertex;
	bool indexed;
};

// Only retain texture slots across a caller-defined sequence with no
// intervening out-of-band texture binds. Sorted submission creates one cache
// per batch, so frame, owner, and device lifecycle changes always start unknown.
class NativeW3DTextureBindingCache
{
public:
	NativeW3DTextureBindingCache()
	{
		Reset();
	}

	void Reset()
	{
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
			++stage)
		{
			m_isKnown[stage] = false;
			m_textures[stage] = GpuHandle();
		}
	}

	// The compact threaded record has admitted every slot as one transaction.
	void Acknowledge(const GpuHandle *textures)
	{
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		{
			m_textures[stage] = textures[stage];
			m_isKnown[stage] = true;
		}
	}

	template <class RenderContext>
	RenderResult Bind(RenderContext *context, const GpuHandle *textures)
	{
		if (context == 0 || textures == 0)
			return RENDER_RESULT_INVALID_ARGUMENT;

		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
			++stage)
		{
			if (!m_isKnown[stage] || m_textures[stage] != textures[stage])
			{
				const RenderResult result = context->setTexture(stage,
					textures[stage]);
				if (result != RENDER_RESULT_OK)
					return result;
				m_textures[stage] = textures[stage];
				m_isKnown[stage] = true;
			}
		}
		return RENDER_RESULT_OK;
	}

private:
	bool m_isKnown[LEGACY_TEXTURE_STAGE_COUNT];
	GpuHandle m_textures[LEGACY_TEXTURE_STAGE_COUNT];
};

// Sorted batches submit a single indexed scratch buffer and topology through
// one ordered context stream. Keep this cache local to that batch; other
// renderer calls can change input-assembly state between batches.
class NativeW3DSortedBatchBindingCache
{
public:
	NativeW3DSortedBatchBindingCache()
	{
		Reset();
	}

	void Reset()
	{
		m_topologyKnown = false;
		m_topology = RENDER_PRIMITIVE_TRIANGLE_LIST;
		m_indexBufferKnown = false;
		m_indexBuffer = GpuHandle();
		m_indexFormat = RENDER_FORMAT_UNKNOWN;
		m_indexOffset = 0;
	}

	bool IsIndexBufferKnown(GpuHandle buffer, RenderFormat format, unsigned int offset) const
	{
		return m_indexBufferKnown && m_indexBuffer == buffer &&
			m_indexFormat == format && m_indexOffset == offset;
	}
	void Acknowledge(RenderPrimitiveTopology topology, GpuHandle buffer,
		RenderFormat format, unsigned int offset)
	{
		m_topologyKnown = true; m_topology = topology;
		m_indexBufferKnown = true; m_indexBuffer = buffer;
		m_indexFormat = format; m_indexOffset = offset;
	}

	template <class RenderContext>
	RenderResult BindTopology(RenderContext *context,
		RenderPrimitiveTopology topology)
	{
		if (context == 0)
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (m_topologyKnown && m_topology == topology)
			return RENDER_RESULT_OK;

		const RenderResult result = context->setPrimitiveTopology(topology);
		if (result != RENDER_RESULT_OK)
			return result;
		m_topology = topology;
		m_topologyKnown = true;
		return RENDER_RESULT_OK;
	}

	template <class RenderContext>
	RenderResult BindIndexBuffer(RenderContext *context, GpuHandle buffer,
		RenderFormat format, unsigned int offset)
	{
		if (context == 0)
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (m_indexBufferKnown && m_indexBuffer == buffer &&
			m_indexFormat == format && m_indexOffset == offset)
		{
			return RENDER_RESULT_OK;
		}

		const RenderResult result = context->setIndexBuffer(buffer, format,
			offset);
		if (result != RENDER_RESULT_OK)
			return result;
		m_indexBuffer = buffer;
		m_indexFormat = format;
		m_indexOffset = offset;
		m_indexBufferKnown = true;
		return RENDER_RESULT_OK;
	}

private:
	bool m_topologyKnown;
	RenderPrimitiveTopology m_topology;
	bool m_indexBufferKnown;
	GpuHandle m_indexBuffer;
	RenderFormat m_indexFormat;
	unsigned int m_indexOffset;
};

class NativeW3DRenderer
{
public:
	// This facade is an owner-thread object in Stage 2. Every method and query
	// must run on the thread that successfully initialized it. Destruction may
	// arrive from a worker; owned backend shutdown is then transferred to the
	// owner cleanup queue, while borrowed state is only reference-released.
	NativeW3DRenderer();
	~NativeW3DRenderer();

	RenderResult Initialize(void *window,
		const NativeW3DRendererDescriptor &descriptor);
	// The facade and its immediate context are render-owner objects.  Shutdown,
	// recovery, resize, and submission reject calls from another thread rather
	// than releasing backend state from an arbitrary caller. In borrowed mode,
	// Shutdown releases only this facade's state reference; it never shuts down
	// or detaches the borrowed device/context.
	RenderResult Shutdown();
	RenderResult BeginFrame();
	RenderResult SetViewport(const RenderViewport &viewport);
	// Borrowed bridge frames are opened directly on the shared context.  These
	// owner-thread entry points use the same validation/state translation as
	// ordinary submissions without requiring this facade's private frame flag.
	RenderResult SetViewportExternal(const RenderViewport &viewport);
	// These owner-thread entry points are also valid while a borrowed bridge
	// frame is open.  They deliberately expose only neutral state and never
	// return the backend context to a caller.
	RenderResult SetRenderTargetsExternal(const RenderTargetBinding &binding);
	RenderResult ClearExternal(unsigned int clearFlags,
		const RenderFloat4 &color, float depth, unsigned int stencil);
	RenderResult CaptureBackBuffer(void *destination, size_t destinationBytes,
		size_t destinationRowPitch, RenderFormat *format);
	RenderResult GetTextureFilterCapabilities(
		RenderTextureFilterCapabilities *capabilities) const;
	RenderResult Submit(const NativeW3DResources &resources,
		const LegacyLogicalState &state,
		const NativeDrawPacket &packet);
	RenderResult SubmitExternal(const NativeW3DResources &resources,
		const LegacyLogicalState &state,
		const NativeDrawPacket &packet);
	// UNSUPPORTED is returned only before any context/queue side effect.
	// Once admitted, failure is terminal: never replay as ordinary draws.
	bool SupportsRigidInstancing() const;
	RenderResult SubmitInstanced(const NativeW3DResources &resources,
		const LegacyLogicalState &state, const NativeDrawPacket &packet,
		const RenderMatrix4 *worlds, unsigned int instanceCount);
	RenderResult SubmitInstancedExternal(const NativeW3DResources &resources,
		const LegacyLogicalState &state, const NativeDrawPacket &packet,
		const RenderMatrix4 *worlds, unsigned int instanceCount);
	RenderResult GetBackBufferInfo(RenderBackBufferInfo *info) const;
	RenderResult EndFrame(bool present);
	// Finalize an already-ended owner-thread frame.  Capture/readback must run
	// between EndFrame(false) and this operation because D3D11 rejects back-buffer
	// mapping while the immediate frame is open. Borrowed threaded devices use
	// this operation to submit the ended producer packet; immediate devices only
	// present when requested. EndFrame(false) intentionally leaves a borrowed
	// threaded packet in this ended state until this call.
	RenderResult FinalizeEndedFrame(bool present);
	// Present is retained as the compatibility spelling for a visible frame.
	RenderResult Present();
	RenderResult RecoverDevice();
	RenderResult Resize(unsigned int width, unsigned int height);
	RenderResult SetSwapInterval(unsigned int interval);
	RenderResult GetSwapInterval(unsigned int *interval) const;
	RenderResult SetGamma(float gamma, float brightness, float contrast,
		bool calibrate, bool useLimit);
	// These owner-thread probes keep the threaded backend lifecycle behind the
	// facade.  They publish no device/context pointer and are used by the
	// NativeW3D2 aggregate to service completion and recovery boundaries.
	bool HasBackendState() const;
	bool IsThreaded() const;
	bool IsBackendOperational() const;
	bool CanRecoverDevice() const;
	uint64_t LastThreadedSubmissionSequence() const;
	// Nonzero while the producer still owns a frame sequence, including an
	// ended-but-unsubmitted frame; zero is the resource-only state.
	uint64_t CurrentThreadedFrameSequence() const;
	bool PollThreadedCompletion(ThreadedRenderFrameCompletion *completion);
	RenderResult DrainThreaded();
	RenderResult CancelThreadedFrame(RenderResult reason);
	bool GetThreadedMetrics(ThreadedRenderMetrics *metrics) const;
	bool IsInitialized() const;
	bool IsFrameOpen() const;
	unsigned int PendingCleanup() const;

private:
	friend class NativeW3DResources;
	friend class NativeW3DRecoveryTestAccess;
	friend class NativeLine3DRenderContext;
	friend class ::NativeW3D2;
	NativeW3DRenderer(const NativeW3DRenderer &);
	NativeW3DRenderer &operator=(const NativeW3DRenderer &);

	NativeW3DRenderState *m_state;
	// Set only by the owning NativeW3D2 aggregate. Borrowed product recovery is
	// orchestrated by the bridge that owns the backend.
	NativeW3DResources *m_recoveryResources;
	bool m_frameOpen;
	// A render-owner service can submit through this facade while retaining the
	// void Render() ABI.  EndFrame reports the first such failure instead of
	// silently presenting a frame whose line draw was rejected.
	RenderResult m_frameFailure;
	bool m_ownsBackend;
	bool m_borrowedMode;

	bool IsOwnerThread() const;
	// A pinned aggregate may borrow this producer-owned device to poll
	// completions or publish pending commands. End the borrow before lifecycle or callbacks.
	IRenderDevice *BorrowThreadedCompletionDevice() const;
	bool HasRecoverableOwnedDevice() const;
	void RecordFrameFailure(RenderResult result);
	RenderResult SetViewportInternal(const RenderViewport &viewport,
		bool requireFacadeFrame);
	RenderResult SubmitInternal(const NativeW3DResources &resources,
		const LegacyLogicalState &state, const NativeDrawPacket &packet,
		bool requireFacadeFrame,
		NativeW3DTextureBindingCache *textureBindingCache,
		NativeW3DSortedBatchBindingCache *sortedBatchBindingCache,
		ThreadedSortedDrawBatch *sortedDraws = 0);
	RenderResult SubmitInstancedInternal(const NativeW3DResources &resources,
		const LegacyLogicalState &state, const NativeDrawPacket &packet,
		const RenderMatrix4 *worlds, unsigned int instanceCount,
		bool requireFacadeFrame);
	RenderResult AttachBorrowedState(NativeW3DRenderState *state);
	RenderResult DetachBorrowedState();
	// Destruction can be initiated by a worker, but the backend and its
	// ThreadedRenderDevice remain producer-owned. Transfer the final state
	// reference to the owner queue instead of calling Shutdown cross-thread.
	RenderResult DeferShutdownOnOwner();
	struct DeferredShutdown;
	static void CompleteDeferredShutdown(void *context);
	static void ReleaseDeferredShutdown(void *context);
	static RenderResult DrainFailedRecoveryCleanup(
		NativeW3DRenderState *state, unsigned int *drained);
};
}
}

#endif
