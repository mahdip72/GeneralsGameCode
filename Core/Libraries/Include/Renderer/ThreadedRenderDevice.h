#ifndef RTS_RENDERER_THREADEDRENDERDEVICE_H
#define RTS_RENDERER_THREADEDRENDERDEVICE_H

#include "Renderer/RendererDevice.h"
#include <Utility/stdint_adapter.h>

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
	RenderFrameOutcome outcome;
	// An accepted resource upload or dependency failed. The producer must
	// invalidate its optimistic resource/revision caches before retrying.
	bool resourceFailure;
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
	unsigned int pendingPackets;
	unsigned int peakPendingPackets;
	size_t peakPacketBytes;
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
	unsigned int vertexStride, vertexOffset, indexOffset;
	RenderFormat indexFormat;
	GpuHandle textures[LEGACY_TEXTURE_STAGE_COUNT];
	RenderPrimitiveTopology topology;
	bool bindIndexBuffer; // False only for an acknowledged local sorted batch.
	unsigned int indexCount, startIndex;
	int baseVertex;
};
RenderResult SubmitThreadedIndexedDraw(IRenderDevice *device,
	const ThreadedIndexedDraw &draw);

// Only the native facade can fill these bindings. It must submit immediately
// without yielding or calling the application between Prepare and Submit.
class ThreadedDrawWriter
{
	friend class NativeW3DRenderer;
	explicit ThreadedDrawWriter(IRenderDevice *queue);
	ThreadedIndexedDraw *Prepare() const;
	RenderResult Submit(const LegacyLogicalState &state) const;
	ThreadedRenderDevice *const device;
};

// Producer scratch for one synchronous NativeSortedDraw array. The caller
// guarantees that all referenced states stay immutable until the batch ends.
// Source addresses never enter a command, a packet or the render owner.
class ThreadedSortedDrawBatch
{
public:
	ThreadedSortedDrawBatch() : device(0), packetId(0), sources(), offsets() {}
	ThreadedSortedDrawBatch(const ThreadedSortedDrawBatch &) = delete;
	ThreadedSortedDrawBatch &operator=(const ThreadedSortedDrawBatch &) = delete;

private:
	friend class NativeW3DRenderer;
	friend class ThreadedRenderDevice;
	RenderResult Submit(IRenderDevice *queue, const LegacyLogicalState &state);
	ThreadedIndexedDraw scratch; // Only the layout/bindings suffix is used.
	const ThreadedRenderDevice *device;
	uint64_t packetId;
	const LegacyLogicalState *sources[2];
	size_t offsets[2];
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

// endFrame records teardown and present submits a visible frame. Non-visible
// render-to-texture frames MUST be sealed explicitly with presentFrame=false.
// A successful enqueue is NOT execution success. Poll every accepted frame's
// completion on the producer and publish cache/capture outcomes there. The
// bounded completion mailbox rejects admission if the consumer stops polling.
RenderResult SubmitThreadedRenderFrame(IRenderDevice *device, bool presentFrame);
uint64_t LastThreadedRenderFrameSequence(const IRenderDevice *device);
// Returns the producer's currently open frame sequence, or zero when resource
// commands are being recorded outside a frame. A nonzero sequence lets a
// resource registry defer publication to the matching completion without a
// per-upload render-owner fence.
uint64_t CurrentThreadedRenderFrameSequence(const IRenderDevice *device);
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
