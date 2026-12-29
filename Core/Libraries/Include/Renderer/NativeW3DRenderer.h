#ifndef RTS_RENDERER_NATIVEW3DRENDERER_H
#define RTS_RENDERER_NATIVEW3DRENDERER_H

#include "Renderer/RendererDevice.h"
#if defined(RTS_RENDERER_HAS_D3D11)
#include "Renderer/NativeW3DRenderState.h"
#include "Renderer/ThreadedRenderDevice.h"
#endif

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
class ThreadedRenderOwnerView;
struct DeferredSortedSprites;
class ThreadedDeferredSprites;
struct ThreadedRenderFrameCompletion;
enum class FrameOutputPolicy;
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

#ifdef _WIN64
// Borrow only during one callback-free comparison or resident packet write.
// A context epoch alone cannot prove bindings across logical state setters.
struct NativeMeshBindings
{
	GpuHandle vertexBuffer;
	GpuHandle indexBuffer;
	const GpuHandle (&textures)[LEGACY_TEXTURE_STAGE_COUNT];
	unsigned int vertexStride;
	unsigned int vertexOffset;
	unsigned int indexOffset;
	RenderFormat indexFormat;
	RenderVertexFormat vertexFormat;
	const RenderVertexLayout &vertexLayout;
};
#endif

// Sorted draws reference the current transient uploads. Capture both handles
// before admission and normalize the source offsets without rewriting a packet.
struct NativeW3DSortedUpload
{
	GpuHandle vertex;
	GpuHandle index;
};

// Synchronous producer views. One span never crosses the sorter's next
// publication boundary. The range replaces the four scratch packet fields.
struct NativeW3DSortedRunView
{
	enum { Capacity = 64 };
	const LegacyLogicalState *state;
	const NativeDrawPacket *packet;
	unsigned int vertexOffset, vertexCount, startIndex, indexCount;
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
	bool SupportsRigidRanges() const;
	// Ordered indexed triangle lists with common bindings. The first range
	// and world must match the shared packet and logical state exactly.
	RenderResult SubmitRigidRanges(const NativeW3DResources &resources,
		const LegacyLogicalState &state, const NativeDrawPacket &packet,
		const RenderMatrix4 *worlds, const RenderRigidRange *ranges, unsigned int count);
	bool SupportsLitRigidRanges() const;
	// Range zero uses state. Later runs replace only ambient and the light
	// slots. The caller may release all three arrays when this call returns.
	RenderResult SubmitLitRigidRanges(const NativeW3DResources &resources,
		const LegacyLogicalState &state, const NativeDrawPacket &packet,
		const RenderMatrix4 *worlds, const RenderRigidRange *ranges, unsigned int count,
		const RenderRigidLightRun *runs, unsigned int runCount);
#if defined(_WIN64)
	RenderResult SubmitImmutableShadowVolumes(const NativeW3DResources &resources,
		const LegacyLogicalState &state, const GpuHandle *textures,
		const ImmutableShadowDraw *draws, unsigned int count);
#endif
	RenderResult SubmitShadowVolumes(const NativeW3DResources &resources,
		const LegacyLogicalState &state, const NativeDrawPacket &packet,
		const RenderShadowVolume *volumes, unsigned int count);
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
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
	// A miss precedes validation and submission. A handled draw, including
	// an error, must never be repeated through the ordinary packet path.
	bool TryWriteMesh(const NativeW3DResources &resources, const LegacyLogicalState &state,
		const NativeMeshBindings &bindings, const RenderRigidRange &range, RenderResult &result);
	// Return the same affinity result as resources.IsOwnerThread(). A
	// non-null view belongs to that table's currently open render state.
	// Verify the facade separately, after checking the pin. Consume before
	// any callback, flush or completion service.
	static bool CheckCommandOwner(const NativeW3DResources &resources,
		const ThreadedRenderOwnerView *&view);
	bool SharesCommandOwner(const ThreadedRenderOwnerView *view) const
	{
		return m_state && view == &m_state->m_ownerView;
	}
	// The native aggregate supplies the same timing scope as IsInitialized.
	// Read live affinity, acceptance and backend state on every request.
	bool OwnerBackendReady() const
	{
		return m_state && m_state->IsBackendReady();
	}
	// Only for one callback-free sequence. Queue admission and the backend
	// binding can change only on this owner thread. The four queue fields
	// below must still be read anew at every original command boundary.
	const ThreadedRenderOwnerView *BorrowMeshOwnerView() const
	{
		if (!m_state || !m_state->IsOperational() || !m_state->m_ownerView.operational)
			return nullptr;
		return &m_state->m_ownerView;
	}
	// Facade readiness and command admission make separate observations.
	// The caller has checked open ownership and the attached view.
	static bool OwnerViewOperational(const ThreadedRenderOwnerView &view)
	{
		return view.operational->load(std::memory_order_acquire);
	}
	static bool PollOwnerView(const ThreadedRenderOwnerView &view, bool requireRigid)
	{
		return !*view.waiting && !view.completions->load(std::memory_order_seq_cst) &&
			OwnerViewOperational(view) &&
			(!requireRigid || view.rigid->load(std::memory_order_acquire));
	}
#endif
	bool ReadyWithoutThreadedService(bool requireRigid = false) const
	{
#if defined(RTS_RENDERER_HAS_D3D11)
		// Prove current owner affinity and open admission before borrowing
		// anything. As in poll(), a wait or publication requires full service.
		if (!m_state || !m_state->IsOperational()) return false;
#ifdef _WIN64
		const auto &view = m_state->m_ownerView;
		if (view.operational) return PollOwnerView(view, requireRigid);
#endif
		return ThreadedCompletionQueueEmpty(m_state->m_device) && m_state->m_device->isOperational() &&
			(!requireRigid || m_state->m_device->supportsRigidInstancing());
#else
		(void)requireRigid;
		return false;
#endif
	}
	bool HasRecoverableOwnedDevice() const;
	void RecordFrameFailure(RenderResult result);
	RenderResult EndFrameInternal(bool present, FrameOutputPolicy policy);
	RenderResult SetViewportInternal(const RenderViewport &viewport,
		bool requireFacadeFrame);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	bool PrepareDeferredSprites(NativeW3DResources &resources,
		const NativeW3DSortedUpload &upload, ThreadedDeferredSprites &transaction);
	RenderResult SubmitPreparedSprites(NativeW3DResources &resources,
		ThreadedDeferredSprites &transaction);
#endif
	// A short successful prefix is an optimization miss. The caller resumes
	// ordinary submission at the first unaccepted run, including on zero.
	RenderResult TrySubmitSortedRuns(const NativeW3DResources &resources,
		const NativeW3DSortedUpload &upload, const NativeW3DSortedRunView *runs,
		unsigned int count, NativeW3DTextureBindingCache &textures,
		NativeW3DSortedBatchBindingCache &bindings, ThreadedSortedDrawBatch &batch,
		unsigned int &accepted);
	RenderResult SubmitInternal(const NativeW3DResources &resources,
		const LegacyLogicalState &state, const NativeDrawPacket &packet,
		bool requireFacadeFrame,
		NativeW3DTextureBindingCache *textureBindingCache,
		NativeW3DSortedBatchBindingCache *sortedBatchBindingCache,
		ThreadedSortedDrawBatch *sortedDraws = 0,
		const NativeW3DSortedUpload *sortedUpload = 0,
		const RenderShadowVolume *volumes = 0, unsigned int volumeCount = 0);
	RenderResult SubmitInstancedInternal(const NativeW3DResources &resources,
		const LegacyLogicalState &state, const NativeDrawPacket &packet,
		const RenderMatrix4 *worlds, unsigned int instanceCount,
		bool requireFacadeFrame, const RenderRigidRange *ranges = 0,
		const RenderRigidLightRun *runs = 0, unsigned int runCount = 0,
		unsigned int certifiedWorlds = 0);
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
