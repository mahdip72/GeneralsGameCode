#ifndef RTS_RENDERER_THREADEDRENDERDEVICE_H
#define RTS_RENDERER_THREADEDRENDERDEVICE_H

#include "Renderer/RendererDevice.h"
#include <Utility/stdint_adapter.h>
#if defined(_WIN64)
#include <atomic>
#endif

namespace rts
{
namespace render
{
// This interface is native-only. The unwrapped device remains the legacy
// reference. Serial packet mode retains owner affinity, skips early publication,
// and waits for each submitted frame to complete.
struct ThreadedRenderOptions
{
	ThreadedRenderOptions();
	bool serial;
	bool deferSprites; // RTS_SORTED_DEFER, x64 parallel queue only.
	bool sortedCohorts; // RTS_SORTED_COHORT is sampled when options are created.
	bool fastState; // RTS_QUEUE_FAST_STATE is sampled when options are created.
	bool uploadStream; // RTS_UPLOAD_STREAM is sampled when options are created.
	bool streamPages; // Additional dynamic vertex paths with RTS_STREAM_PAGES=1 and uploadStream.
	bool drawPages; // Direct rigid range admission with RTS_DRAW_PAGES=1.
	bool meshPackets; // RTS_MESH_PACKETS is sampled when options are created.
	bool packetAppend; // Direct layout snapshots and state probes via RTS_PACKET_APPEND=1.
	bool packetCopy; // Independent upload copy trial via RTS_PACKET_COPY=1.
	bool shadowPacket; // Validated immutable shadow pairs via RTS_SHADOW_PACKET=1.
	bool shadowLayout; // Packet-local world patches for those pairs via RTS_SHADOW_LAYOUT=1.
	bool ownerView; // Bind the native facade to live queue fields via RTS_OWNER_VIEW=1.
	unsigned int maxFramesInFlight; // 2 or 3 packet slots, including the producer's packet.
	size_t maxPacketBytes; // Owned payload bound; allocated lazily and reused.
	unsigned int maxPacketCommands; // Separate fixed-size command-storage bound.
	unsigned int resourceCapacity;
};

struct ThreadedRenderFrameCompletion
{
	ThreadedRenderFrameCompletion();
	uint64_t sequence;
	RenderResult result;
	// A display rejection already returned by the facade. It counts as a
	// failed frame but result and outcome report the accepted work separately.
	RenderResult displayRejection;
	RenderFrameOutcome outcome;
	// An accepted resource upload or dependency failed. The producer must
	// invalidate its optimistic resource/revision caches before retrying.
	bool resourceFailure;
	// The owner completed every accepted command and the facade alone
	// rejected the final output. A synchronous consumer can acknowledge this
	// after publishing resource invalidation for the matching sequence.
	bool rejectedOutputOnly;
	bool presented;
	bool operational;
};

struct ThreadedRenderMetrics
{
	ThreadedRenderMetrics();
	uint64_t submittedFrames;
	uint64_t completedFrames;
	uint64_t failedFrames;
	uint64_t producerOverlapFrames; // Begin calls while the owner is executing.
	uint64_t backpressureWaits;
	uint64_t producerWaitNanoseconds;
	uint64_t ownerExecutionNanoseconds;
	uint64_t rejectedPackets;
	uint64_t sortedCohorts; // Owner execution counts, including failed attempts.
	uint64_t sortedCohortDraws;
	uint64_t deferredSpriteUploads, deferredSpriteTriangles, deferredSpriteDraws; // Owner attempts.
	uint64_t deferredSpritePackOrdinary, deferredSpritePackIdentical, deferredSpritePackBlend;
	uint64_t deferredSpriteDirectRuns;
	uint64_t spriteTargetCalls, spriteViewportCalls; // All context switches with deferred tracing.
	unsigned int pendingPackets;
	unsigned int peakPendingPackets;
	size_t peakPacketBytes;
	// Producer admissions in submitted packets, independent of owner success.
	uint64_t meshDraws, meshBindingHits, meshInputReuses, meshWorldPatches, meshLightPatches;
	uint64_t meshBytesAvoided; // Producer writes only. Logical packet sizes do not change.
	uint64_t directLayoutWrites, chunkedUploadBytes; // Producer admissions, not execution counts.
	uint64_t directShadowBatches, shadowLayoutPatches;
	uint64_t dynamicVertexBytes, pagedVertexBytes, pagedPreserveBytes; // Submitted packet bytes.
	uint64_t directRangeCommands, directRangeDraws;
	uint64_t packetLaneWrites, packetLaneProbes; // Resident continuations and shortened state probes.
};

// The callback is invoked on the dedicated owner, as are initialize, shutdown,
// every backend call, and delete. The context must survive initialize(). No
// backend or native resource pointer is exposed to the producer.
typedef IRenderDevice *(*ThreadedRenderBackendFactory)(void *context);
IRenderDevice *CreateThreadedRenderDevice(ThreadedRenderBackendFactory factory,
	void *context, const ThreadedRenderOptions &options = ThreadedRenderOptions());
IRenderDevice *CreateThreadedD3D11RenderDevice(
	const ThreadedRenderOptions &options = ThreadedRenderOptions());
bool IsThreadedRenderDevice(const IRenderDevice *device);

#if defined(_WIN64)
// Private to the attached render state. Only its accepting owner may read
// these addresses. No readiness value or publication result survives a probe.
class ThreadedRenderOwnerView
{
	friend class NativeW3DRenderState;
	friend class NativeW3DRenderer;
	friend class NativeW3DRecoveryTestAccess;
	void Bind(IRenderDevice *device, IRenderContext *context);
	const bool *waiting = nullptr;
	const std::atomic<unsigned int> *completions = nullptr;
	const std::atomic<bool> *operational = nullptr;
	const std::atomic<bool> *rigid = nullptr;
	bool drawPages = false;
	bool instanceWriter = false;
};
static_assert(sizeof(ThreadedRenderOwnerView) == 4 * sizeof(void *) + alignof(ThreadedRenderOwnerView),
	"Owner-view flag must fit its existing padding");
#endif

// Private streaming seam for NativeW3DResources. The producer holds a
// reference until submission returns. Only an appended slice advances
// WrittenEnd, and every retained packet holds an independent reference.
class NativeBufferUpload;
bool CanStartThreadedBufferUpload(IRenderDevice *device, size_t capacity, bool *streamPages = nullptr);
RenderResult SubmitThreadedBufferUpload(IRenderDevice *device, GpuHandle handle,
	const void *bytes, size_t byteCount, size_t destinationOffset,
	RenderBufferUpdateMode mode, NativeBufferUpload *upload);

// Native-only value record. The wrapper owns a copy before returning. Exact
// indexed vertex ranges remain the NativeW3DResources caller's responsibility.
struct ThreadedIndexedDraw
{
	ThreadedIndexedDraw();
	explicit ThreadedIndexedDraw(const LegacyLogicalState &initialState);
	LegacyLogicalState state;
	LegacyVertexLayout layout;
	LegacyVertexFormat vertexFormat;
	bool useVertexFormat; // Only the untextured 16-byte position/color declaration.
	unsigned int texturePresenceMask;
	GpuHandle vertexBuffer, indexBuffer;
	unsigned int vertexStride, indexOffset;
	RenderFormat indexFormat;
	RenderPrimitiveTopology topology;
	// Sorted and scalar records can share the complete input declaration and buffer
	// bindings above. Per-draw offsets, ranges and textures stay independent.
	unsigned int vertexOffset;
	bool bindIndexBuffer; // False only for an acknowledged local sorted batch.
	unsigned int indexCount, startIndex;
	int baseVertex;
	GpuHandle textures[LEGACY_TEXTURE_STAGE_COUNT];
};
RenderResult SubmitThreadedIndexedDraw(IRenderDevice *device,
	const ThreadedIndexedDraw &draw);

// Only the native facade can fill these bindings. It must submit immediately
// without yielding or calling the application between Prepare and Submit.
class ThreadedDrawWriter
{
	friend class NativeW3DRenderer;
	explicit ThreadedDrawWriter(ThreadedRenderDevice *queue);
	ThreadedIndexedDraw *Prepare();
	// Only pass retained after comparing the entire input declaration and
	// leaving it untouched. Offsets, counts and textures remain independent.
	RenderResult Submit(const LegacyLogicalState &state, bool retained = false) const;
	bool canRetain = false;
#if defined(_WIN64)
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	// An uninterrupted native submission can lend the shared bindings and
	// caller-owned worlds until SubmitInstances has copied them to the packet.
	ThreadedIndexedDraw *PrepareInstances(IRenderDevice *source, IRenderContext *context,
		unsigned int count) const;
	RenderResult SubmitInstances(const LegacyLogicalState &state, const RenderMatrix4 *worlds,
		unsigned int count) const;
#endif
	ThreadedIndexedDraw *PrepareRanges(IRenderDevice *source, IRenderContext *context,
		unsigned int count, unsigned int runCount) const;
	RenderResult SubmitRanges(const LegacyLogicalState &state, const RenderMatrix4 *worlds,
		const RenderRigidRange *ranges, unsigned int count,
		const RenderRigidLightRun *runs, unsigned int runCount) const;
	// The facade has validated these immutable draws. Only UNSUPPORTED leaves
	// both commands to normal dispatch, including any intervening packet split.
	RenderResult TryAppendValidatedShadow(IRenderDevice *source, IRenderContext *context,
		const LegacyLogicalState &state, const LegacyVertexLayout &layout,
		const GpuHandle *textures, const ImmutableShadowDraw *draws, unsigned int count) const;
#endif
	ThreadedRenderDevice *const device;
};

// Producer scratch for one synchronous NativeSortedDraw array. The caller
// guarantees that all referenced states stay immutable until the batch ends.
// Source addresses never enter a command, a packet or the render owner.
class ThreadedSortedDrawBatch
{
public:
	ThreadedSortedDrawBatch() : packetId(0), sourceCount(0), next(0) {}
	ThreadedSortedDrawBatch(const ThreadedSortedDrawBatch &) = delete;
	ThreadedSortedDrawBatch &operator=(const ThreadedSortedDrawBatch &) = delete;

private:
	friend class NativeW3DRenderer;
	friend class ThreadedRenderDevice;
	struct Run
	{
		const LegacyLogicalState *state;
		const GpuHandle *textures;
		unsigned int vertexOffset, startIndex, indexCount, texturePresenceMask;
	};
	// Append an immutable cohort or ordinary records without growing or
	// splitting the packet. No view is borrowed across a producer callback.
	bool TrySubmitCohort(ThreadedRenderDevice *queue, const Run *runs,
		unsigned int count, bool compactPositionColor);
	RenderResult SubmitRuns(ThreadedRenderDevice *queue, const Run *runs,
		unsigned int count, bool compactPositionColor, unsigned int &accepted);
	RenderResult Submit(ThreadedRenderDevice *queue, const LegacyLogicalState &state);
	ThreadedIndexedDraw scratch; // Only the layout/bindings suffix is used.
	uint64_t packetId;
	// The owner only caches two decoded objects, but immutable originals
	// remain addressable for the lifetime of the producer's current packet.
	enum { SourceCapacity = 8 };
	unsigned int sourceCount, next;
	const LegacyLogicalState *sources[SourceCapacity];
	size_t offsets[SourceCapacity];
};

// One complete owned batch. No caller matrices, game objects or materials are
// retained after admission; resource handles keep the existing FIFO lifetime.
struct ThreadedIndexedInstancedDraw
{
	ThreadedIndexedInstancedDraw();
	explicit ThreadedIndexedInstancedDraw(const LegacyLogicalState &initialState);
	ThreadedIndexedDraw shared;
	RenderMatrix4 worlds[RENDER_RIGID_INSTANCE_MAX];
	unsigned int instanceCount;
};
RenderResult SubmitThreadedIndexedInstancedDraw(IRenderDevice *device,
	const ThreadedIndexedInstancedDraw &draw);

// The first packet supplies every common binding. Each ordered range
// names its own indexed geometry, even when ranges repeat or overlap.
struct ThreadedRigidRangeDraw
{
	explicit ThreadedRigidRangeDraw(const LegacyLogicalState &state)
		: shared(state), count(0) {}
	ThreadedIndexedDraw shared;
	RenderMatrix4 worlds[RENDER_RIGID_INSTANCE_MAX];
	RenderRigidRange ranges[RENDER_RIGID_INSTANCE_MAX];
	unsigned int count;
};
RenderResult SubmitThreadedRigidRangeDraw(IRenderDevice *device,
	const ThreadedRigidRangeDraw &draw);
// The caller keeps both views stable until return. The queue owns just the
// active ranges, worlds and lighting changes, in their original order.
RenderResult SubmitThreadedLitRigidRangeDraw(IRenderDevice *device,
	const ThreadedRigidRangeDraw &draw, const RenderRigidLightRun *runs, unsigned int runCount);

// Same resources and final logical state as the last ordinary volume.
// The owner consumes the descriptors in order, including reverse page walks.
struct ThreadedShadowDraw
{
	explicit ThreadedShadowDraw(const LegacyLogicalState &state)
		: shared(state), volumes(), count(0) {}
	ThreadedIndexedDraw shared;
	RenderShadowVolume volumes[RENDER_SHADOW_VOLUME_MAX];
	unsigned int count;
};
RenderResult SubmitThreadedShadowDraw(IRenderDevice *device, const ThreadedShadowDraw &draw);

// endFrame records teardown and present submits a visible frame. Non-visible
// render-to-texture frames MUST be sealed explicitly with presentFrame=false.
// A successful enqueue is NOT execution success. Poll every accepted frame's
// completion on the producer and publish cache/capture outcomes there. The
// bounded completion mailbox rejects admission if the consumer stops polling.
RenderResult SubmitThreadedRenderFrame(IRenderDevice *device, bool presentFrame);
// A rejected display command may leave already-accepted work valid,
// including a target selected for a copy. An explicit texture pass must
// produce a complete output even if its target was unbound before close.
// Direct renderer calls have no pass metadata and use the active binding.
enum class FrameOutputPolicy { Display, TexturePass, InspectBinding };
RenderResult SubmitFailedThreadedRenderFrame(IRenderDevice *device, RenderResult failure,
	FrameOutputPolicy policy = FrameOutputPolicy::TexturePass);
uint64_t LastThreadedRenderFrameSequence(const IRenderDevice *device);
// Returns the producer's currently open frame sequence, or zero when resource
// commands are being recorded outside a frame. A nonzero sequence lets a
// resource registry defer publication to the matching completion without a
// per-upload render-owner fence.
uint64_t CurrentThreadedRenderFrameSequence(const IRenderDevice *device);
// The producer may admit one command on an empty observation. This does
// not imply that all submitted frames have finished or that the GPU is idle.
bool ThreadedCompletionQueueEmpty(IRenderDevice *device);
bool PollThreadedRenderCompletion(IRenderDevice *device,
	ThreadedRenderFrameCompletion *completion);

// A CPU owner fence: previously submitted commands have executed, not a GPU
// idle fence. Readback supplies its own GPU synchronization. Drain also flushes
// pending resource commands, but never implicitly presents an open frame.
RenderResult DrainThreadedRenderDevice(IRenderDevice *device);
// Complete resource commands recorded since the last explicit control or
// frame submission and report their execution result across packet splits.
// Earlier frame failures remain available through Drain.
RenderResult FenceThreadedRenderResourceMutation(IRenderDevice *device);
// Roll back one unpublished logical resource transaction. The render owner
// destroys any native allocation first; only then is the producer handle
// released for reuse. This reports the rollback itself, independently of an
// earlier aggregate resource failure retained by Drain.
RenderResult RollbackThreadedRenderResource(IRenderDevice *device,
	GpuHandle handle);
bool GetThreadedRenderMetrics(const IRenderDevice *device,
	ThreadedRenderMetrics *metrics);

// Cancel the current recording. Published prefixes remain in the FIFO. Pending
// lifecycle/resource commands are retained, pending draws and presentation are
// suppressed, and a failed completion is published.
RenderResult CancelThreadedRenderFrame(IRenderDevice *device,
	RenderResult reason = RENDER_RESULT_FAILED);
}
}

#endif
