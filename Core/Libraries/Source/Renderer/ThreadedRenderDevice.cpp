#include "Renderer/ThreadedRenderDevice.h"
#include "Lib/JobSystem.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include "Lib/FrameTimingDiagnostics.h"
#include "RenderPipelineStallTrace.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cstddef>
#include <condition_variable>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <thread>
#include <type_traits>
#include <vector>

namespace rts
{
namespace render
{
ThreadedRenderOptions::ThreadedRenderOptions() : serial(false),
	maxFramesInFlight(3), maxPacketBytes(256 * 1024 * 1024 + 64 * 1024),
	maxPacketCommands(65536), resourceCapacity(65536) {}
ThreadedRenderFrameCompletion::ThreadedRenderFrameCompletion() : sequence(0),
	result(RENDER_RESULT_OK), resourceFailure(false), presented(false), operational(false) {}
ThreadedRenderMetrics::ThreadedRenderMetrics() : submittedFrames(0),
	completedFrames(0), failedFrames(0), producerOverlapFrames(0),
	backpressureWaits(0), producerWaitNanoseconds(0), ownerExecutionNanoseconds(0),
	rejectedPackets(0), pendingPackets(0), peakPendingPackets(0), peakPacketBytes(0) {}
namespace
{
void InitializeThreadedIndexedDrawDefaults(ThreadedIndexedDraw &draw)
{
	draw.vertexFormat = RENDER_VERTEX_POSITION3_COLOR;
	draw.useVertexFormat = false;
	draw.texturePresenceMask = 0;
	draw.vertexStride = 0;
	draw.vertexOffset = 0;
	draw.indexOffset = 0;
	draw.indexFormat = RENDER_FORMAT_R16_UINT;
	draw.topology = RENDER_PRIMITIVE_TRIANGLE_LIST;
	draw.bindIndexBuffer = true;
	draw.indexCount = 0;
	draw.startIndex = 0;
	draw.baseVertex = 0;
}
}

ThreadedIndexedDraw::ThreadedIndexedDraw()
{
	InitializeThreadedIndexedDrawDefaults(*this);
}

ThreadedIndexedDraw::ThreadedIndexedDraw(
	const LegacyLogicalState &initialState) : state(initialState)
{
	InitializeThreadedIndexedDrawDefaults(*this);
}

ThreadedIndexedInstancedDraw::ThreadedIndexedInstancedDraw() : instanceCount(0) {}
ThreadedIndexedInstancedDraw::ThreadedIndexedInstancedDraw(
	const LegacyLogicalState &initialState) : shared(initialState), instanceCount(0) {}

namespace
{
typedef detail::RenderPipelineStallTrace StallTrace;
typedef std::chrono::steady_clock Clock;
uint64_t Nanoseconds(Clock::duration duration)
{
	return static_cast<uint64_t>(std::chrono::duration_cast<
		std::chrono::nanoseconds>(duration).count());
}

void DispatchSentWindowMessages()
{
#ifdef _WIN32
	// DXGI may SendMessage to the window's producer while executing on the
	// render owner. Do not DispatchMessage/GetMessage here: posted game/input
	// events would re-enter the engine inside a render transaction. PeekMessage
	// services nonqueued sent messages even though no posted message is removed.
	MSG message;
	PeekMessageW(&message, 0, WM_NULL, WM_NULL, PM_NOREMOVE | PM_QS_SENDMESSAGE);
#endif
}

RenderResult FirstFailure(RenderResult first, RenderResult next)
{
	if (next == RENDER_RESULT_DEVICE_REMOVED) return next;
	return first == RENDER_RESULT_OK ? next : first;
}

bool HasValidInstancedRecordShape(const ThreadedIndexedInstancedDraw &draw)
{
	// Instanced records always carry a declaration and their own index binding.
	return draw.instanceCount >= 2 && draw.instanceCount <= RENDER_RIGID_INSTANCE_MAX &&
		draw.shared.bindIndexBuffer && !draw.shared.useVertexFormat;
}

bool IsKnownPrimitiveTopology(RenderPrimitiveTopology topology)
{
	switch (topology)
	{
	case RENDER_PRIMITIVE_TRIANGLE_LIST:
	case RENDER_PRIMITIVE_TRIANGLE_STRIP:
	case RENDER_PRIMITIVE_LINE_LIST:
	case RENDER_PRIMITIVE_LINE_STRIP:
		return true;
	default:
		return false;
	}
}

uint64_t PackHandle(GpuHandle handle)
{
	return (static_cast<uint64_t>(handle.index()) << 32) | handle.generation();
}

const char *ShortOperationName(const char *function)
{
	if (function == 0) return "unknown";
	const char *name = function;
	for (const char *cursor = function; *cursor != '\0'; ++cursor)
		if (cursor[0] == ':' && cursor[1] == ':') name = cursor + 2;
	return name;
}

void TraceProducerFailure(uint64_t sequence, RenderResult result,
	const char *operation, unsigned int sourceLine, bool recording, bool ended,
	uint64_t argument0, uint64_t argument1, uint64_t argument2,
	uint64_t argument3)
{
	// This runs only after a producer-side failure.  The normal Release path
	// performs no environment lookup, formatting, file open, or allocation.
	const char *path = std::getenv("RTS_RENDER_FAILURE_TRACE");
	if (path == 0 || path[0] == '\0') return;
	std::FILE *trace = std::fopen(path, "ab");
	if (trace != 0)
	{
		std::fprintf(trace,
			"renderer_failure source=producer frame=%llu op=%s line=%u result=%d recording=%u ended=%u arg0=%llu arg1=%llu arg2=%llu arg3=%llu\r\n",
			static_cast<unsigned long long>(sequence),
			ShortOperationName(operation), sourceLine,
			static_cast<int>(result), recording ? 1U : 0U, ended ? 1U : 0U,
			static_cast<unsigned long long>(argument0),
			static_cast<unsigned long long>(argument1),
			static_cast<unsigned long long>(argument2),
			static_cast<unsigned long long>(argument3));
		std::fclose(trace);
	}
}

template <typename Call> RenderResult BackendCall(Call call)
{
	try { return call(); }
	catch (const std::bad_alloc &) { return RENDER_RESULT_OUT_OF_MEMORY; }
	catch (...) { return RENDER_RESULT_FAILED; }
}

bool Multiply(size_t a, size_t b, size_t *value)
{
	if (a && b > (std::numeric_limits<size_t>::max)() / a) return false;
	*value = a * b;
	return true;
}

unsigned int PixelBytes(RenderFormat format)
{
	switch (format)
	{
	case RENDER_FORMAT_R8G8_SNORM: case RENDER_FORMAT_R16_UINT: return 2;
	case RENDER_FORMAT_R8G8B8A8_UNORM: case RENDER_FORMAT_B8G8R8A8_UNORM:
	case RENDER_FORMAT_D24_UNORM_S8_UINT: case RENDER_FORMAT_R32_UINT: return 4;
	default: return 0;
	}
}

bool SameTexture(const TextureDescriptor &a, const TextureDescriptor &b)
{
	return a.width == b.width && a.height == b.height && a.mipCount == b.mipCount &&
		a.arrayCount == b.arrayCount && a.dimension == b.dimension && a.format == b.format &&
		a.binding == b.binding && a.usage == b.usage;
}

enum Operation
{
	OP_BEGIN, OP_CREATE_BUFFER, OP_CREATE_TEXTURE, OP_REFRESH_TEXTURE,
	OP_DESTROY, OP_UPDATE_BUFFER, OP_CLEAR, OP_TARGETS, OP_VIEWPORT,
	OP_LEGACY_STATE, OP_LEGACY_LAYOUT, OP_VERTEX_BUFFER, OP_INDEX_BUFFER,
	OP_TEXTURE, OP_TOPOLOGY, OP_DRAW, OP_DRAW_INDEXED, OP_COPY_COLOR,
	OP_INDEXED_DRAW_RECORD, OP_DRAW_INDEXED_INSTANCED, OP_INDEXED_INSTANCED_DRAW_RECORD
};
const char *OwnerOperationName(Operation operation)
{
	switch (operation)
	{
	case OP_BEGIN: return "begin";
	case OP_CREATE_BUFFER: return "create-buffer";
	case OP_CREATE_TEXTURE: return "create-texture";
	case OP_REFRESH_TEXTURE: return "refresh-texture";
	case OP_DESTROY: return "destroy";
	case OP_UPDATE_BUFFER: return "update-buffer";
	case OP_CLEAR: return "clear";
	case OP_TARGETS: return "targets";
	case OP_VIEWPORT: return "viewport";
	case OP_LEGACY_STATE: return "state";
	case OP_LEGACY_LAYOUT: return "layout";
	case OP_VERTEX_BUFFER: return "vertex-buffer";
	case OP_INDEX_BUFFER: return "index-buffer";
	case OP_TEXTURE: return "texture";
	case OP_TOPOLOGY: return "topology";
	case OP_DRAW: return "draw";
	case OP_DRAW_INDEXED: return "draw-indexed";
	case OP_COPY_COLOR: return "copy-color";
	case OP_INDEXED_DRAW_RECORD: return "indexed-record";
	case OP_DRAW_INDEXED_INSTANCED: return "draw-indexed-instanced";
	case OP_INDEXED_INSTANCED_DRAW_RECORD: return "indexed-instanced-record";
	default: return "unknown";
	}
}
enum Control { CONTROL_NONE, CONTROL_FENCE, CONTROL_CAPTURE,
	CONTROL_RESIZE, CONTROL_RECOVER, CONTROL_DEBUG_COUNT, CONTROL_REPORT,
	CONTROL_ROLLBACK_RESOURCE, CONTROL_SET_SWAP_INTERVAL,
	CONTROL_GET_SWAP_INTERVAL, CONTROL_SET_GAMMA, CONTROL_GET_GAMMA,
	CONTROL_CONFIGURE_RESOURCE_FAULT, CONTROL_GET_RESOURCE_STATISTICS,
	CONTROL_RESOURCE_FENCE };

struct Command
{
	explicit Command(Operation value) : operation(value), handle(),
		payloadOffset(0), dataOffset(0), dataBytes(0), destinationOffset(0),
		signedValue(0)
	{
		std::memset(integers, 0, sizeof(integers));
		std::memset(floats, 0, sizeof(floats));
	}
	Operation operation;
	GpuHandle handle;
	size_t payloadOffset, dataOffset, dataBytes, destinationOffset;
	unsigned int integers[4];
	float floats[6];
	int signedValue;
};
struct TextureSpan { size_t offset, rowPitch, slicePitch; };
struct LayoutState { LegacyLogicalState state; LegacyVertexLayout layout; };

struct InitializedRange
{
	InitializedRange() : begin(0), end(0) {}
	InitializedRange(size_t requestedBegin, size_t requestedEnd) :
		begin(requestedBegin), end(requestedEnd) {}
	size_t begin, end;
};

struct InitializedRangeUpdate
{
	size_t first, last;
	InitializedRange range;
};

InitializedRangeUpdate PrepareInitializedRangeUpdate(
	std::vector<InitializedRange> &ranges, size_t offset, size_t bytes, bool discard)
{
	InitializedRangeUpdate update = { 0, ranges.size(),
		InitializedRange(offset, offset + bytes) };
	if (!discard)
	{
		// Contiguous streaming uploads usually extend the last initialized range.
		if (!ranges.empty() && ranges.back().begin <= offset && offset <= ranges.back().end)
		{
			update.first = ranges.size() - 1;
			update.range.begin = ranges.back().begin;
			update.range.end = (std::max)(update.range.end, ranges.back().end);
			return update;
		}
		while (update.first < ranges.size() && ranges[update.first].end < offset)
			++update.first;
		update.last = update.first;
		while (update.last < ranges.size() && ranges[update.last].begin <= update.range.end)
		{
			const InitializedRange &existing = ranges[update.last++];
			update.range.begin = (std::min)(update.range.begin, existing.begin);
			update.range.end = (std::max)(update.range.end, existing.end);
		}
	}
	// Reserve before issuing the backend upload. Merging or replacing a range
	// never needs more space, and a failed upload leaves no partial update.
	if (update.first == update.last && ranges.size() == ranges.capacity())
		ranges.reserve(ranges.size() + 1);
	return update;
}

void ApplyInitializedRangeUpdate(std::vector<InitializedRange> &ranges,
	const InitializedRangeUpdate &update)
{
	if (update.first == update.last)
	{
		ranges.insert(ranges.begin() + update.first, update.range);
		return;
	}
	ranges[update.first] = update.range;
	ranges.erase(ranges.begin() + update.first + 1, ranges.begin() + update.last);
}

bool IsInitializedRange(const std::vector<InitializedRange> &ranges,
	size_t offset, size_t bytes)
{
	if (!bytes || offset > size_t(-1) - bytes) return false;
	const size_t end = offset + bytes;
	for (size_t index = 0; index < ranges.size(); ++index)
	{
		if (ranges[index].begin <= offset && ranges[index].end >= end)
			return true;
		if (ranges[index].begin > offset) break;
	}
	return false;
}

struct Reply
{
	Reply() : done(false), result(RENDER_RESULT_OK), format(RENDER_FORMAT_UNKNOWN),
		rowPitch(0), count(0), width(0), height(0), interval(0),
		gamma(1.0f), brightness(0.0f), contrast(1.0f), calibrate(false),
		useLimit(true), recovered(false), faultPoint(RENDER_RESOURCE_FAULT_NONE),
		faultFailOnInvocation(0), faultResult(RENDER_RESULT_FAILED),
		statistics(), handle() {}
	bool done;
	RenderResult result;
	RenderFormat format;
	size_t rowPitch;
	unsigned int count, width, height, interval;
	float gamma, brightness, contrast;
	bool calibrate, useLimit, recovered;
	RenderResourceFaultPoint faultPoint;
	unsigned int faultFailOnInvocation;
	RenderResult faultResult;
	RenderResourceStatistics statistics;
	GpuHandle handle;
	std::vector<unsigned char> pixels;
};

// Both value records start with a complete state. Only this prefix is shared.
// The layout, bindings, draw arguments and any instancing data always travel
// with their own command, including alignment padding after the state.
static_assert(std::is_standard_layout<ThreadedIndexedDraw>::value &&
	std::is_standard_layout<ThreadedIndexedInstancedDraw>::value &&
	offsetof(ThreadedIndexedDraw, state) == 0 &&
	offsetof(ThreadedIndexedInstancedDraw, shared) == 0, "Draw state must be the prefix");
const size_t NoDrawState = (std::numeric_limits<size_t>::max)();
const size_t DrawWorldOffset = offsetof(LegacyLogicalState, constants) +
	offsetof(LegacyFixedFunctionConstants, world);
const size_t DrawWorldEnd = DrawWorldOffset + sizeof(RenderMatrix4);
static_assert(std::is_same<decltype(LegacyFixedFunctionConstants::world), RenderMatrix4>::value &&
	DrawWorldEnd <= sizeof(LegacyLogicalState), "Expected an inline draw transform");

struct Packet
{
	Packet() : traceId(0) { reset(); }
	void reset()
	{
		commands.clear(); bytes.clear(); sequence = 0; closeFrame = false;
		finalFrame = false; present = false; failure = RENDER_RESULT_OK;
		control = CONTROL_NONE; reply.reset();
		recentDrawState[0] = recentDrawState[1] = NoDrawState;
		recentShadowIdentity = 0;
	}
	// Producer only. Offsets survive vector growth and are cleared on recycling.
	// Two entries cover alternating sorted runs without hashing every draw.
	size_t recentDrawState[2];
	uint64_t recentShadowIdentity; // Producer proof for slot zero only.
	size_t findDrawState(const LegacyLogicalState &state, bool allowWorld,
		bool &writeWorld, uint64_t shadowIdentity) const
	{
		const unsigned char *source = reinterpret_cast<const unsigned char *>(&state);
		for (size_t offset : recentDrawState)
		{
			if (offset == NoDrawState) break;
			const unsigned char *candidate = bytes.data() + offset;
			// A moving object often changes only its world matrix. Compare all
			// remaining bytes, including the pipeline and the trailing mask.
			// Padding differences only lose an opportunity to share.
			const bool differentWorld = std::memcmp(candidate + DrawWorldOffset,
				&state.constants.world, sizeof(RenderMatrix4)) != 0;
			if (differentWorld && !allowWorld) continue;
			// Preserve the original world check and first matching slot. An
			// override never replaces the world stored at the shared offset.
			if (shadowIdentity && shadowIdentity == recentShadowIdentity &&
				offset == recentDrawState[0])
			{
				writeWorld = differentWorld;
				return offset;
			}
			if (std::memcmp(candidate, source, DrawWorldOffset) == 0 &&
				std::memcmp(candidate + DrawWorldEnd, source + DrawWorldEnd,
					sizeof(state) - DrawWorldEnd) == 0)
			{
				writeWorld = differentWorld;
				return offset;
			}
		}
		return NoDrawState;
	}
	std::vector<Command> commands;
	std::vector<unsigned char> bytes;
	uint64_t sequence;
	uint64_t traceId;
	bool closeFrame, finalFrame, present;
	RenderResult failure;
	Control control;
	std::shared_ptr<Reply> reply;
};

struct ProducerResource
{
	ProducerResource() : texture(false) {}
	bool texture;
	BufferDescriptor buffer;
	TextureDescriptor descriptor;
};
struct OwnerResource
{
	OwnerResource() : generation(0), backend(), texture(false), contentValid(false),
		recoverySourceValid(false), gpuAuthoritative(false), byteCount(0), writtenSequence(0) {}
	unsigned int generation;
	GpuHandle backend;
	bool texture;
	bool contentValid;
	// A successful CPU buffer create/update leaves a durable source that the
	// native backend can use to recreate the buffer.  This is independent of
	// whether the current native resource contents are still valid.
	bool recoverySourceValid;
	bool gpuAuthoritative;
	size_t byteCount;
	uint64_t writtenSequence;
	std::vector<InitializedRange> initializedBytes;
};

} // namespace

class ThreadedRenderDevice final : public IRenderDevice, public IRenderContext
{
public:
	ThreadedRenderDevice(ThreadedRenderBackendFactory factory, void *factoryContext,
		const ThreadedRenderOptions &options) : m_factory(factory),
		m_factoryContext(factoryContext), m_options(options),
		m_producer(std::this_thread::get_id()), m_waiting(false), m_initialized(false),
		m_started(false), m_stopping(false), m_operational(false), m_supportsRigidInstancing(false),
		m_ownerExecuting(false),
		m_initialResult(RENDER_RESULT_FAILED), m_infoResult(RENDER_RESULT_FAILED),
		m_textureFilterCapabilitiesResult(RENDER_RESULT_FAILED),
		m_current(0), m_queueRead(0), m_queueCount(0), m_pending(0),
		m_tracePacketId(0), m_producerPacketId(0),
		m_completionRead(0), m_completionCount(0), m_reservedCompletions(0),
		m_completionReadyCount(0),
		m_completedSequence(0), m_completedResult(RENDER_RESULT_OK),
		m_cachedTopology(RENDER_PRIMITIVE_TRIANGLE_LIST),
		m_cachedTopologyKnown(false),
		m_recording(false), m_ended(false), m_nextSequence(1), m_sequence(0),
		m_lastSequence(0), m_producerFailure(RENDER_RESULT_OK),
		m_failureStreakObserved(false),
		m_backend(0), m_context(0), m_ownerFrameOpen(false), m_ownerFrameActive(false), m_ownerDeviceRemoved(false),
		m_ownerResourceFailure(false), m_outsideResourceFailure(false), m_ownerSequence(0),
		m_ownerFailureTraceAttempted(false),
		m_ownerVertexBuffer(), m_ownerIndexBuffer(), m_ownerVertexStride(0),
		m_ownerVertexOffset(0), m_ownerIndexSize(0), m_ownerIndexOffset(0),
		m_ownerFrameResult(RENDER_RESULT_OK), m_outsideFailure(RENDER_RESULT_OK),
		m_drainFailure(RENDER_RESULT_OK), m_pendingResourceFailure(RENDER_RESULT_OK)
	{
		m_trace.setSerial(options.serial);
		m_handles.reset(new GpuHandleAllocator(options.resourceCapacity));
		if (m_handles->capacity() != options.resourceCapacity) throw std::bad_alloc();
		m_producerResources.resize(options.resourceCapacity);
		m_ownerResources.resize(options.resourceCapacity);
		m_packets.reserve(options.maxFramesInFlight);
		m_free.reserve(options.maxFramesInFlight);
		m_queue.resize(options.maxFramesInFlight);
		for (unsigned int i = 0; i < options.maxFramesInFlight; ++i)
		{
			m_packets.emplace_back(new Packet);
			m_free.push_back(m_packets.back().get());
		}
		invalidateProducerTextureCache();
	}
	~ThreadedRenderDevice() override { shutdown(); }
	RenderBackend backend() const override { return RENDER_BACKEND_D3D11; }
	bool isOperational() const override
	{
		return m_operational.load(std::memory_order_acquire);
	}
	bool supportsRigidInstancing() const override
	{ return m_supportsRigidInstancing.load(std::memory_order_acquire); }
	RenderResult initialize(const RenderDeviceParameters &parameters) override;
	void shutdown() override;
	IRenderContext *immediateContext() override { return producer() && m_initialized ? this : 0; }
	void PublishPendingDraws() override;
	ThreadedRenderDevice *threadedDevice() override { return this; }
	const ThreadedRenderDevice *threadedDevice() const override { return this; }
	RenderResult createBuffer(const BufferDescriptor &, const void *, size_t, GpuHandle *) override;
	RenderResult createTexture(const TextureDescriptor &, const TextureSubresourceData *,
		unsigned int, GpuHandle *) override;
	RenderResult updateBufferResource(GpuHandle, const void *, size_t, size_t,
		RenderBufferUpdateMode) override;
	RenderResult refreshTexture(GpuHandle, const TextureDescriptor &,
		const TextureSubresourceData *, unsigned int) override;
	RenderResult copyActiveColorTargetToTexture(GpuHandle) override;
	bool destroyResource(GpuHandle) override;
	RenderResult recoverDevice() override { return lifecycle(CONTROL_RECOVER, 0, 0); }
	RenderResult resize(unsigned int w, unsigned int h) override
	{
		bool recovered = false;
		return resizeWithRecovery(w, h, &recovered);
	}
	RenderResult resizeWithRecovery(unsigned int w, unsigned int h,
		bool *recovered) override;
	RenderResult present() override { return submitFrame(true); }
	RenderResult setSwapInterval(unsigned int interval) override;
	RenderResult getSwapInterval(unsigned int *interval) const override;
	RenderResult setGamma(float gamma, float brightness, float contrast,
		bool calibrate, bool useLimit = true) override;
	RenderResult getGamma(float *gamma, float *brightness, float *contrast,
		bool *calibrate, bool *useLimit) const override;
	RenderResult configureResourceFaultInjection(
		RenderResourceFaultPoint point, unsigned int failOnInvocation,
		RenderResult result) override;
	RenderResult getDebugResourceStatistics(
		RenderResourceStatistics *statistics) const override;
	RenderResult getBackBufferInfo(RenderBackBufferInfo *info) const override
	{
		if (!info) return RENDER_RESULT_INVALID_ARGUMENT;
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_infoResult == RENDER_RESULT_OK) *info = m_info;
		return m_infoResult;
	}
	RenderResult getTextureFilterCapabilities(
		RenderTextureFilterCapabilities *capabilities) const override
	{
		if (!capabilities) return RENDER_RESULT_INVALID_ARGUMENT;
		*capabilities = RenderTextureFilterCapabilities();
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_textureFilterCapabilitiesResult == RENDER_RESULT_OK)
			*capabilities = m_textureFilterCapabilities;
		return m_textureFilterCapabilitiesResult;
	}
	RenderResult captureBackBuffer(void *, size_t, size_t, RenderFormat *) override;
	RenderResult getDebugValidationErrorCount(unsigned int *) const override;
	RenderResult reportDebugLiveObjects() override { return lifecycle(CONTROL_REPORT, 0, 0); }
	RenderResult beginFrame() override;
	RenderResult endFrame() override;
	RenderResult updateBuffer(GpuHandle, const void *, size_t, size_t, RenderBufferUpdateMode) override;
	RenderResult clear(const RenderFloat4 &c, float d, unsigned int s) override
	{ return clearTargets(RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH | RENDER_CLEAR_STENCIL, c, d, s); }
	RenderResult clearTargets(unsigned int, const RenderFloat4 &, float, unsigned int) override;
	RenderResult setRenderTargets(const RenderTargetBinding &) override;
	RenderResult setRenderTargets(GpuHandle, GpuHandle) override;
	RenderResult setViewport(float, float, float, float, float, float) override;
	RenderResult setLegacyState(const LegacyLogicalState &, LegacyVertexFormat, unsigned int) override;
	RenderResult setLegacyStateForLayout(const LegacyLogicalState &, const LegacyVertexLayout &, unsigned int) override;
	RenderResult setVertexBuffer(GpuHandle, unsigned int, unsigned int) override;
	RenderResult setIndexBuffer(GpuHandle, RenderFormat, unsigned int) override;
	RenderResult setTexture(unsigned int, GpuHandle) override;
	RenderResult setPrimitiveTopology(RenderPrimitiveTopology) override;
	RenderResult draw(unsigned int, unsigned int) override;
	RenderResult drawIndexed(unsigned int, unsigned int, int) override;
	RenderResult drawIndexedInstanced(unsigned int, unsigned int, int,
		const RenderMatrix4 *, unsigned int) override;
	RenderResult submitFrame(bool);
	RenderResult cancelFrame(RenderResult);
	RenderResult drain();
	RenderResult fenceResourceMutation();
	RenderResult rollbackResource(GpuHandle);
	bool poll(ThreadedRenderFrameCompletion *);
	uint64_t lastSequence() const { return producer() ? m_lastSequence : 0; }
	uint64_t currentSequence() const
	{
		return producer() && m_recording ? m_sequence : 0;
	}
	bool metrics(ThreadedRenderMetrics *) const;
	RenderResult indexedDraw(const ThreadedIndexedDraw &);
	RenderResult indexedInstancedDraw(const ThreadedIndexedInstancedDraw &);

private:
	friend class ThreadedSortedDrawBatch;
	friend class ThreadedDrawWriter;
	RenderResult indexedDrawRecord(const ThreadedIndexedDraw &, Operation, const void *, size_t,
		const LegacyLogicalState &, ThreadedSortedDrawBatch * = 0);
	bool producer() const { return std::this_thread::get_id() == m_producer && !m_waiting; }
	bool usable() const { return producer() && m_initialized; }
	RenderResult fail(RenderResult result, const char *operation,
		unsigned int sourceLine, uint64_t argument0 = 0,
		uint64_t argument1 = 0, uint64_t argument2 = 0,
		uint64_t argument3 = 0)
	{
		// Synchronous producer validation/capacity failures outside a frame are
		// returned to the caller directly.  Only failures while a frame is being
		// recorded belong in that frame's packet; accepted asynchronous resource
		// commands still report owner-side failures from execute().
		if (producer()) invalidateProducerTopologyCache();
		if (producer() && m_recording)
		{
			const bool firstFailure = m_producerFailure == RENDER_RESULT_OK;
			m_producerFailure = FirstFailure(m_producerFailure, result);
			if (firstFailure && !m_failureStreakObserved)
			{
				m_failureStreakObserved = true;
				TraceProducerFailure(m_sequence, result, operation, sourceLine,
					m_recording, m_ended, argument0, argument1, argument2,
					argument3);
			}
		}
		return result;
	}
	bool valid(GpuHandle h, bool texture, bool nullable = false) const
	{
		return (!h.isValid() && nullable) || (m_handles->isLive(h) &&
			m_producerResources[h.index()].texture == texture);
	}
	template <typename Predicate> void wait(std::unique_lock<std::mutex> &lock, Predicate ready)
	{
		const Clock::time_point start = Clock::now();
		m_waiting = true;
		while (!ready())
		{
			lock.unlock();
			DispatchSentWindowMessages();
			lock.lock();
			if (!ready()) m_changed.wait_for(lock, std::chrono::milliseconds(1));
		}
		m_waiting = false;
		m_metrics.producerWaitNanoseconds += Nanoseconds(Clock::now() - start);
	}
	bool acquire();
	void takeFreePacket(); // Requires m_mutex and a free packet.
	bool reservePayload(size_t bytes, size_t commands = 1);
	size_t copyPayload(const void *data, size_t bytes);
	RenderResult append(Command command, const void *payload = 0, size_t bytes = 0,
		bool requireFrame = true);
	void invalidateProducerTextureCache()
	{
		m_cachedEmptyTextureTail = false;
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
			++stage)
			m_cachedTextureKnown[stage] = false;
	}
	void invalidateProducerTopologyCache() { m_cachedTopologyKnown = false; }
	RenderResult textureCommand(Operation, GpuHandle, const TextureDescriptor &,
		const TextureSubresourceData *, unsigned int);
	RenderResult bufferUpdateCommand(GpuHandle, const void *, size_t, size_t,
		RenderBufferUpdateMode, bool requireFrame);
	void enqueueCurrentPacket(); // Requires m_mutex and a current packet.
	RenderResult flush(Control, const std::shared_ptr<Reply> &, bool finalFrame, bool visible);
	RenderResult sync(Control, const std::shared_ptr<Reply> &);
	RenderResult lifecycle(Control, unsigned int, unsigned int);
	void run(RenderDeviceParameters);
	void execute(Packet &);
	RenderResult executeCommand(const Packet &, const Command &,
		const ThreadedIndexedInstancedDraw *decodedInstances = 0);
	void traceOwnerFailure(const Packet &, RenderResult, const char *,
		Operation, const Command *);
	GpuHandle resolve(GpuHandle handle) const;
	OwnerResource *ownerResource(GpuHandle handle);
	void writeTarget(GpuHandle handle, bool establishesContents);
	template <typename T> T read(const Packet &packet, size_t offset) const
	{
		static_assert(std::is_trivially_copyable<T>::value, "Packet payload must be a value type");
		T value;
		std::memcpy(&value, packet.bytes.data() + offset, sizeof(value));
		return value;
	}
	void publishMetadata(RenderResult, bool refreshInfo = false);
	RenderResult refreshRigidInstancingCapability();

	ThreadedRenderBackendFactory m_factory;
	void *m_factoryContext;
	ThreadedRenderOptions m_options;
	std::thread::id m_producer;
	bool m_waiting, m_initialized, m_started, m_stopping;
	std::atomic<bool> m_operational, m_supportsRigidInstancing;
	bool m_ownerExecuting;
	RenderResult m_initialResult, m_infoResult,
		m_textureFilterCapabilitiesResult;
	RenderBackBufferInfo m_info;
	RenderTextureFilterCapabilities m_textureFilterCapabilities;
	mutable std::mutex m_mutex;
	std::condition_variable m_changed;
	StallTrace m_trace;
	std::thread m_thread;
	std::vector<std::unique_ptr<Packet> > m_packets;
	std::vector<Packet *> m_free, m_queue;
	Packet *m_current;
	size_t m_queueRead, m_queueCount, m_pending;
	uint64_t m_tracePacketId, m_producerPacketId;
	enum { COMPLETION_CAPACITY = 64 };
	ThreadedRenderFrameCompletion m_completions[COMPLETION_CAPACITY];
	size_t m_completionRead, m_completionCount, m_reservedCompletions;
	// Readiness only: payload, admission and all count mutations still require
	// m_mutex. Serialize mirror stores with publication/pop to avoid lost records.
	std::atomic<unsigned int> m_completionReadyCount;
	uint64_t m_completedSequence;
	RenderResult m_completedResult;
	ThreadedRenderMetrics m_metrics;
	std::unique_ptr<GpuHandleAllocator> m_handles;
	std::vector<ProducerResource> m_producerResources;
	std::vector<OwnerResource> m_ownerResources;
	RenderTargetBinding m_targets;
	// Producer-only mirrors of ordered texture/topology command streams. A frame
	// or operation that can alter owner state makes the corresponding value unknown.
	GpuHandle m_cachedTextures[LEGACY_TEXTURE_STAGE_COUNT];
	bool m_cachedTextureKnown[LEGACY_TEXTURE_STAGE_COUNT];
	// True only after a complete record established default null handles
	// for every stage above the common two-texture case.
	static const unsigned int CommonTextureStages = 2;
	bool m_cachedEmptyTextureTail;
	RenderPrimitiveTopology m_cachedTopology;
	bool m_cachedTopologyKnown;
	bool m_recording, m_ended;
	uint64_t m_nextSequence, m_sequence, m_lastSequence;
	RenderResult m_producerFailure;
	bool m_failureStreakObserved;
	ThreadedIndexedDraw m_drawScratch; // Producer-only layout and bindings.
	// Everything below this line belongs exclusively to the render owner.
	IRenderDevice *m_backend;
	IRenderContext *m_context;
	bool m_ownerFrameOpen, m_ownerFrameActive, m_ownerDeviceRemoved;
	bool m_ownerResourceFailure, m_outsideResourceFailure;
	uint64_t m_ownerSequence;
	bool m_ownerFailureTraceAttempted;
	GpuHandle m_ownerColorTarget, m_ownerDepthTarget;
	GpuHandle m_ownerVertexBuffer, m_ownerIndexBuffer;
	unsigned int m_ownerVertexStride, m_ownerVertexOffset;
	unsigned int m_ownerIndexSize, m_ownerIndexOffset;
	// Only the FIFO consumer decodes packet bytes. Two live, aligned
	// objects retain the packet's two most recently used state prefixes.
	ThreadedIndexedInstancedDraw m_ownerDraws[2];
	size_t m_ownerDrawStateOffsets[2];
	bool m_ownerWorldOverridden[2];
	unsigned int m_ownerDrawMostRecent;
	RenderFrameOutcome m_ownerOutcome;
	RenderResult m_ownerFrameResult, m_outsideFailure, m_drainFailure;
	RenderResult m_pendingResourceFailure;
};

RenderResult ThreadedRenderDevice::initialize(const RenderDeviceParameters &parameters)
{
	if (!producer() || m_initialized || m_thread.joinable() || m_stopping) return RENDER_RESULT_INVALID_ARGUMENT;
	if (parameters.backend != RENDER_BACKEND_D3D11) return RENDER_RESULT_UNSUPPORTED;
	try { m_thread = std::thread(&ThreadedRenderDevice::run, this, parameters); }
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
	std::unique_lock<std::mutex> lock(m_mutex);
	wait(lock, [this] { return m_started; });
	m_initialized = m_initialResult == RENDER_RESULT_OK;
	return m_initialResult;
}

bool ThreadedRenderDevice::acquire()
{
	if (m_current) return true;
	std::unique_lock<std::mutex> lock(m_mutex);
	if (m_free.empty())
	{
		++m_metrics.backpressureWaits;
		m_trace.record(StallTrace::Producer, StallTrace::AcquireWaitBegin,
			m_recording ? m_sequence : 0, 0, static_cast<unsigned int>(m_queueCount),
			static_cast<unsigned int>(m_free.size()), static_cast<unsigned int>(m_pending));
		wait(lock, [this] { return !m_free.empty(); });
		m_trace.record(StallTrace::Producer, StallTrace::AcquireWaitEnd,
			m_recording ? m_sequence : 0, 0, static_cast<unsigned int>(m_queueCount),
			static_cast<unsigned int>(m_free.size()), static_cast<unsigned int>(m_pending));
	}
	takeFreePacket();
	return true;
}

void ThreadedRenderDevice::takeFreePacket()
{
	m_current = m_free.back();
	m_free.pop_back();
	++m_producerPacketId; // A recycled packet address does not imply the same bytes.
	m_current->sequence = m_recording ? m_sequence : 0;
	if (m_trace.enabled()) m_current->traceId = ++m_tracePacketId;
}

bool ThreadedRenderDevice::reservePayload(size_t bytes, size_t commands)
{
	acquire();
	if (bytes > m_options.maxPacketBytes || commands > m_options.maxPacketCommands)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		++m_metrics.rejectedPackets;
		return false;
	}
	if (bytes > m_options.maxPacketBytes - m_current->bytes.size() ||
		commands > m_options.maxPacketCommands - m_current->commands.size())
	{
		// Upload-heavy map loads can exceed one packet without exceeding the
		// bounded pool. Split only at command boundaries; the owner's logical
		// frame and failure latch survive these FIFO immutable segments.
		flush(CONTROL_NONE, std::shared_ptr<Reply>(), false, false);
		acquire();
	}
	try
	{
		const size_t dataRequired = m_current->bytes.size() + bytes;
		if (dataRequired > m_current->bytes.capacity())
			m_current->bytes.reserve((std::min)(m_options.maxPacketBytes,
				(std::max)(dataRequired, (std::max)(size_t(4096), m_current->bytes.capacity() * 2))));
		const size_t commandRequired = m_current->commands.size() + commands;
		if (commandRequired > m_current->commands.capacity())
			m_current->commands.reserve((std::min)(size_t(m_options.maxPacketCommands),
				(std::max)(commandRequired, (std::max)(size_t(64), m_current->commands.capacity() * 2))));
		return true;
	}
	catch (...) { return false; }
}

size_t ThreadedRenderDevice::copyPayload(const void *data, size_t bytes)
{
	const size_t offset = m_current->bytes.size();
	if (bytes)
	{
		const unsigned char *source = static_cast<const unsigned char *>(data);
		m_current->bytes.insert(m_current->bytes.end(), source, source + bytes);
	}
	return offset;
}

RenderResult ThreadedRenderDevice::append(Command command, const void *payload,
	size_t bytes, bool requireFrame)
{
	rts::frame_timing::Scope enqueueTiming(rts::frame_timing::RendererCommandEnqueue);
	if (!usable() || (requireFrame && (!m_recording || m_ended)))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			static_cast<uint64_t>(command.operation), bytes,
			requireFrame ? 1U : 0U, m_sequence);
	if (!reservePayload(bytes)) return fail(RENDER_RESULT_OUT_OF_MEMORY,
		__FUNCTION__, __LINE__, static_cast<uint64_t>(command.operation), bytes,
		m_options.maxPacketBytes, m_current == 0 ? 0U : m_current->bytes.size());
	command.payloadOffset = copyPayload(payload, bytes);
	m_current->commands.push_back(command);
	// The whitelist preserves producer texture knowledge (OP_TEXTURE updates its
	// stage) and primitive topology. Other state, resource, and lifecycle effects
	// fail closed.
	switch (command.operation)
	{
	case OP_TEXTURE:
	case OP_UPDATE_BUFFER:
	case OP_CLEAR:
	case OP_VIEWPORT:
	case OP_LEGACY_STATE:
	case OP_LEGACY_LAYOUT:
	case OP_VERTEX_BUFFER:
	case OP_INDEX_BUFFER:
	case OP_TOPOLOGY:
	case OP_DRAW:
	case OP_DRAW_INDEXED:
	case OP_INDEXED_DRAW_RECORD:
	case OP_DRAW_INDEXED_INSTANCED:
	case OP_INDEXED_INSTANCED_DRAW_RECORD:
		break;
	default:
		invalidateProducerTextureCache();
		invalidateProducerTopologyCache();
		break;
	}
	return RENDER_RESULT_OK;
}

RenderResult ThreadedRenderDevice::beginFrame()
{
	if (!usable() || m_recording) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, usable() ? 1U : 0U, m_recording ? 1U : 0U,
		m_sequence, m_lastSequence);
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_completionCount + m_reservedCompletions == COMPLETION_CAPACITY)
		{
			++m_metrics.rejectedPackets;
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		if (m_ownerExecuting) ++m_metrics.producerOverlapFrames;
		++m_reservedCompletions;
	}
	m_recording = true;
	m_ended = false;
	invalidateProducerTopologyCache();
	m_targets = RenderTargetBinding();
	m_sequence = m_nextSequence++;
	acquire();
	m_current->sequence = m_sequence;
	const RenderResult result = append(Command(OP_BEGIN));
	if (result != RENDER_RESULT_OK)
	{
		m_recording = false;
		// OP_BEGIN temporarily marks the producer as recording.  If its append
		// fails, no frame was accepted, so do not carry that abandoned attempt's
		// synchronous failure into a later beginFrame retry.
		m_producerFailure = RENDER_RESULT_OK;
		std::lock_guard<std::mutex> lock(m_mutex);
		--m_reservedCompletions;
	}
	return result;
}

RenderResult ThreadedRenderDevice::endFrame()
{
	if (!usable() || !m_recording || m_ended)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			usable() ? 1U : 0U, m_recording ? 1U : 0U, m_ended ? 1U : 0U,
			m_sequence);
	m_ended = true;
	invalidateProducerTopologyCache();
	acquire();
	m_current->closeFrame = true;
	if (m_producerFailure == RENDER_RESULT_OK)
		m_failureStreakObserved = false;
	return m_producerFailure;
}

void ThreadedRenderDevice::PublishPendingDraws()
{
	if (!usable() || m_options.serial || !m_recording || m_ended ||
		!m_current || m_current->commands.empty())
		return;

	std::unique_lock<std::mutex> lock(m_mutex, std::try_to_lock);
	if (!lock.owns_lock() || m_free.empty()) return;

	// Seal the recorded prefix and reserve its replacement under the same
	// lock so the producer can continue recording without waiting for a slot.
	m_current->failure = m_producerFailure;
	enqueueCurrentPacket();
	takeFreePacket();
}

void ThreadedRenderDevice::enqueueCurrentPacket()
{
	const Packet &packet = *m_current;
	m_metrics.peakPacketBytes = (std::max)(m_metrics.peakPacketBytes,
		packet.bytes.size() + packet.commands.size() * sizeof(Command));
	m_queue[(m_queueRead + m_queueCount) % m_queue.size()] = m_current;
	++m_queueCount;
	++m_pending;
	m_metrics.pendingPackets = static_cast<unsigned int>(m_pending);
	m_metrics.peakPendingPackets = (std::max)(m_metrics.peakPendingPackets,
		m_metrics.pendingPackets);
	if (packet.finalFrame)
	{
		++m_metrics.submittedFrames;
		m_lastSequence = m_sequence;
		m_recording = false;
		m_ended = false;
		m_producerFailure = RENDER_RESULT_OK;
	}
	m_current = 0;
	m_trace.record(StallTrace::Producer, StallTrace::Publish, packet.sequence,
		m_trace.enabled() ? packet.traceId : 0, static_cast<unsigned int>(m_queueCount),
		static_cast<unsigned int>(m_free.size()), static_cast<unsigned int>(m_pending),
		static_cast<unsigned int>(packet.control));
	m_changed.notify_all();
}

RenderResult ThreadedRenderDevice::flush(Control control,
	const std::shared_ptr<Reply> &reply, bool finalFrame, bool visible)
{
	if (control != CONTROL_NONE || finalFrame || visible)
	{
		invalidateProducerTextureCache();
		invalidateProducerTopologyCache();
	}
	acquire();
	m_current->control = control;
	m_current->reply = reply;
	m_current->finalFrame = finalFrame;
	m_current->present = visible;
	m_current->failure = m_producerFailure;
	m_current->sequence = m_recording ? m_sequence : 0;
	std::unique_lock<std::mutex> lock(m_mutex);
	const Packet &packet = *m_current;
	enqueueCurrentPacket();
	if (reply)
	{
		const uint64_t tracePacket = m_trace.enabled() ? packet.traceId : 0;
		const uint64_t traceSequence = packet.sequence;
		m_trace.record(StallTrace::Producer, StallTrace::ReplyWaitBegin, traceSequence, tracePacket,
			static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
			static_cast<unsigned int>(m_pending), static_cast<unsigned int>(control));
		wait(lock, [&reply] { return reply->done; });
		m_trace.record(StallTrace::Producer, StallTrace::ReplyWaitEnd, traceSequence, tracePacket,
			static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
			static_cast<unsigned int>(m_pending), static_cast<unsigned int>(control));
		return reply->result;
	}
	return RENDER_RESULT_OK;
}

RenderResult ThreadedRenderDevice::submitFrame(bool visible)
{
	if (!usable() || !m_recording || !m_ended) return RENDER_RESULT_INVALID_ARGUMENT;
	const uint64_t sequence = m_sequence;
	flush(CONTROL_NONE, std::shared_ptr<Reply>(), true, visible);
	if (!m_options.serial) return RENDER_RESULT_OK;
	// Serial reference/cancellation has no heap-allocated reply. In particular,
	// shutdown cannot lose an accepted frame when allocation is exhausted.
	std::unique_lock<std::mutex> lock(m_mutex);
	m_trace.record(StallTrace::Producer, StallTrace::SerialWaitBegin, sequence, 0,
		static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
		static_cast<unsigned int>(m_pending));
	wait(lock, [this, sequence] { return m_completedSequence >= sequence; });
	m_trace.record(StallTrace::Producer, StallTrace::SerialWaitEnd, sequence, 0,
		static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
		static_cast<unsigned int>(m_pending));
	return m_completedResult;
}

RenderResult ThreadedRenderDevice::cancelFrame(RenderResult reason)
{
	if (!usable() || !m_recording || reason == RENDER_RESULT_OK)
		return RENDER_RESULT_INVALID_ARGUMENT;
	fail(reason, __FUNCTION__, __LINE__, static_cast<uint64_t>(reason),
		m_sequence, m_ended ? 1U : 0U);
	if (!m_ended) endFrame();
	return submitFrame(false);
}

RenderResult ThreadedRenderDevice::sync(Control control, const std::shared_ptr<Reply> &reply)
{
	if (!usable()) return RENDER_RESULT_INVALID_ARGUMENT;
	return flush(control, reply, false, false);
}

RenderResult ThreadedRenderDevice::drain()
{
	if (!usable()) return RENDER_RESULT_INVALID_ARGUMENT;
	try { return sync(CONTROL_FENCE, std::make_shared<Reply>()); }
	catch (...) { return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__,
		__LINE__, m_sequence); }
}

RenderResult ThreadedRenderDevice::fenceResourceMutation()
{
	if (!usable()) return RENDER_RESULT_INVALID_ARGUMENT;
	try { return sync(CONTROL_RESOURCE_FENCE, std::make_shared<Reply>()); }
	catch (...) { return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__,
		__LINE__, m_sequence); }
}

RenderResult ThreadedRenderDevice::rollbackResource(GpuHandle handle)
{
	if (!usable() || !m_handles->isLive(handle))
		return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->handle = handle;
		const RenderResult result = sync(CONTROL_ROLLBACK_RESOURCE, reply);
		if (result != RENDER_RESULT_OK)
			return result;
		m_producerResources[handle.index()] = ProducerResource();
		return m_handles->release(handle) ? RENDER_RESULT_OK :
			RENDER_RESULT_FAILED;
	}
	catch (...)
	{
		return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__,
			PackHandle(handle));
	}
}

RenderResult ThreadedRenderDevice::lifecycle(Control control, unsigned int width, unsigned int height)
{
	if (!usable() || m_recording) return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->width = width; reply->height = height;
		return sync(control, reply);
	}
	catch (...) { return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__,
		__LINE__, static_cast<uint64_t>(control), width, height); }
}

RenderResult ThreadedRenderDevice::resizeWithRecovery(unsigned int width,
	unsigned int height, bool *recovered)
{
	if (recovered == 0 || !usable() || m_recording)
		return RENDER_RESULT_INVALID_ARGUMENT;
	*recovered = false;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->width = width;
		reply->height = height;
		const RenderResult result = sync(CONTROL_RESIZE, reply);
		*recovered = reply->recovered;
		return result;
	}
	catch (...)
	{
		return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__,
			width, height);
	}
}

RenderResult ThreadedRenderDevice::setSwapInterval(unsigned int interval)
{
	if (!usable() || m_recording || interval > RENDER_SWAP_INTERVAL_MAX)
		return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->interval = interval;
		return sync(CONTROL_SET_SWAP_INTERVAL, reply);
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

RenderResult ThreadedRenderDevice::getSwapInterval(unsigned int *interval) const
{
	if (!interval || !usable() || m_recording)
		return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		const RenderResult result = const_cast<ThreadedRenderDevice *>(this)->sync(
			CONTROL_GET_SWAP_INTERVAL, reply);
		if (result == RENDER_RESULT_OK)
			*interval = reply->interval;
		return result;
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

RenderResult ThreadedRenderDevice::setGamma(float gamma, float brightness,
	float contrast, bool calibrate, bool useLimit)
{
	if (!usable() || m_recording || gamma != gamma || brightness != brightness ||
		contrast != contrast)
		return RENDER_RESULT_INVALID_ARGUMENT;
	// Preserve the legacy Set_Gamma contract at the producer boundary so both
	// direct and threaded devices publish identical effective parameters.
	gamma = gamma < 0.6f ? 0.6f : (gamma > 6.0f ? 6.0f : gamma);
	brightness = brightness < -0.5f ? -0.5f :
		(brightness > 0.5f ? 0.5f : brightness);
	contrast = contrast < 0.5f ? 0.5f :
		(contrast > 2.0f ? 2.0f : contrast);
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->gamma = gamma;
		reply->brightness = brightness;
		reply->contrast = contrast;
		reply->calibrate = calibrate;
		reply->useLimit = useLimit;
		return sync(CONTROL_SET_GAMMA, reply);
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

RenderResult ThreadedRenderDevice::getGamma(float *gamma, float *brightness,
	float *contrast, bool *calibrate, bool *useLimit) const
{
	if (!gamma || !brightness || !contrast || !calibrate || !useLimit ||
		!usable() || m_recording)
		return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		const RenderResult result =
			const_cast<ThreadedRenderDevice *>(this)->sync(
				CONTROL_GET_GAMMA, reply);
		if (result == RENDER_RESULT_OK)
		{
			*gamma = reply->gamma;
			*brightness = reply->brightness;
			*contrast = reply->contrast;
			*calibrate = reply->calibrate;
			*useLimit = reply->useLimit;
		}
		return result;
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

RenderResult ThreadedRenderDevice::configureResourceFaultInjection(
	RenderResourceFaultPoint point, unsigned int failOnInvocation,
	RenderResult result)
{
	if (!usable() || m_recording)
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (point != RENDER_RESOURCE_FAULT_NONE &&
		(point < RENDER_RESOURCE_FAULT_TEXTURE_ALLOCATION ||
		 point > RENDER_RESOURCE_FAULT_TEXTURE_COPY_AFTER_ISSUE ||
		 failOnInvocation == 0 ||
		 (result != RENDER_RESULT_OUT_OF_MEMORY &&
		  result != RENDER_RESULT_DEVICE_REMOVED &&
		  result != RENDER_RESULT_FAILED)))
		return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->faultPoint = point;
		reply->faultFailOnInvocation = failOnInvocation;
		reply->faultResult = result;
		return sync(CONTROL_CONFIGURE_RESOURCE_FAULT, reply);
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

RenderResult ThreadedRenderDevice::getDebugResourceStatistics(
	RenderResourceStatistics *statistics) const
{
	if (!statistics || !usable())
		return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		const RenderResult result =
			const_cast<ThreadedRenderDevice *>(this)->sync(
				CONTROL_GET_RESOURCE_STATISTICS, reply);
		if (result == RENDER_RESULT_OK)
			*statistics = reply->statistics;
		return result;
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

void ThreadedRenderDevice::shutdown()
{
	// Destruction is a producer-owned operation. An off-producer caller is an
	// ownership violation; never detach a live thread retaining this object.
	if (std::this_thread::get_id() != m_producer || m_waiting) std::terminate();
	if (!m_thread.joinable()) return;
	if (m_initialized)
	{
		if (m_recording) cancelFrame(RENDER_RESULT_FAILED);
		else if (m_current && !m_current->commands.empty())
			flush(CONTROL_NONE, std::shared_ptr<Reply>(), false, false);
	}
	{
		std::unique_lock<std::mutex> lock(m_mutex);
		m_stopping = true;
		m_changed.notify_all();
		wait(lock, [this] { return !m_started; });
	}
	m_thread.join();
	m_trace.exportAfterJoin(m_thread);
	m_initialized = false;
	m_supportsRigidInstancing.store(false, std::memory_order_release);
}

bool ThreadedRenderDevice::poll(ThreadedRenderFrameCompletion *completion)
{
	if (!producer() || !completion) return false;
	// An empty poll may linearize before a concurrent owner's publication.
	// Nonempty readiness never permits reading completion payload without the lock.
	if (!m_completionReadyCount.load(std::memory_order_seq_cst)) return false;
	std::lock_guard<std::mutex> lock(m_mutex);
	if (!m_completionCount) return false;
	*completion = m_completions[m_completionRead];
	m_completionRead = (m_completionRead + 1) % COMPLETION_CAPACITY;
	--m_completionCount;
	m_completionReadyCount.store(static_cast<unsigned int>(m_completionCount),
		std::memory_order_seq_cst);
	return true;
}

bool ThreadedRenderDevice::metrics(ThreadedRenderMetrics *metrics) const
{
	if (!metrics) return false;
	std::lock_guard<std::mutex> lock(m_mutex);
	*metrics = m_metrics;
	return true;
}

RenderResult ThreadedRenderDevice::createBuffer(const BufferDescriptor &descriptor,
	const void *data, size_t bytes, GpuHandle *handle)
{
	if (!usable() || !handle) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, usable() ? 1U : 0U, handle ? 1U : 0U,
		descriptor.byteCount, static_cast<uint64_t>(descriptor.binding));
	*handle = GpuHandle();
	if (!descriptor.byteCount || descriptor.byteCount > UINT_MAX || !descriptor.binding ||
		(!data && bytes) || (data && bytes != descriptor.byteCount) ||
		(!data && descriptor.usage == RENDER_USAGE_IMMUTABLE) ||
		((descriptor.binding & RENDER_BUFFER_CONSTANT) && descriptor.byteCount % 16))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			descriptor.byteCount, static_cast<uint64_t>(descriptor.binding),
			bytes, static_cast<uint64_t>(descriptor.usage));
	if (bytes > m_options.maxPacketBytes || sizeof(descriptor) > m_options.maxPacketBytes - bytes ||
		!reservePayload(sizeof(descriptor) + bytes))
		return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__,
			descriptor.byteCount, bytes, m_options.maxPacketBytes,
			static_cast<uint64_t>(descriptor.binding));
	GpuHandle logical = m_handles->allocate();
	if (!logical.isValid()) return fail(RENDER_RESULT_OUT_OF_MEMORY,
		__FUNCTION__, __LINE__, m_handles->capacity(),
		static_cast<uint64_t>(descriptor.binding));
	Command command(OP_CREATE_BUFFER);
	command.handle = logical;
	command.payloadOffset = copyPayload(&descriptor, sizeof(descriptor));
	command.dataOffset = copyPayload(data, bytes);
	command.dataBytes = bytes;
	m_current->commands.push_back(command);
	m_producerResources[logical.index()].texture = false;
	m_producerResources[logical.index()].buffer = descriptor;
	*handle = logical;
	return RENDER_RESULT_OK;
}

RenderResult ThreadedRenderDevice::textureCommand(Operation operation, GpuHandle handle,
	const TextureDescriptor &descriptor, const TextureSubresourceData *data, unsigned int count)
{
	const unsigned int bpp = PixelBytes(descriptor.format);
	if (!usable() || !descriptor.width || !descriptor.height || !descriptor.mipCount ||
		descriptor.mipCount > 32 ||
		!descriptor.arrayCount || !bpp || !descriptor.binding ||
		descriptor.mipCount > UINT_MAX / descriptor.arrayCount ||
		(descriptor.dimension != RENDER_TEXTURE_2D && descriptor.dimension != RENDER_TEXTURE_CUBE) ||
		(descriptor.dimension == RENDER_TEXTURE_2D && descriptor.arrayCount != 1) ||
		(descriptor.dimension == RENDER_TEXTURE_CUBE && (descriptor.width != descriptor.height ||
			descriptor.arrayCount != 6 || (descriptor.binding & (RENDER_TEXTURE_RENDER_TARGET | RENDER_TEXTURE_DEPTH_STENCIL)))) ||
		(!data && count) || (data && count != descriptor.mipCount * descriptor.arrayCount) ||
		(!data && (descriptor.usage == RENDER_USAGE_IMMUTABLE || operation == OP_REFRESH_TEXTURE)))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			static_cast<uint64_t>(operation), count,
			(static_cast<uint64_t>(descriptor.width) << 32) | descriptor.height,
			static_cast<uint64_t>(descriptor.format));
	size_t spanBytes = 0;
	if (!Multiply(count, sizeof(TextureSpan), &spanBytes) ||
		spanBytes > m_options.maxPacketBytes - (std::min)(sizeof(descriptor), m_options.maxPacketBytes))
		return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__,
			static_cast<uint64_t>(operation), count, spanBytes,
			m_options.maxPacketBytes);
	size_t total = sizeof(descriptor) + spanBytes;
	for (unsigned int i = 0; i < count; ++i)
	{
		const unsigned int mip = i % descriptor.mipCount;
		const size_t width = (std::max)(1u, mip < 32 ? descriptor.width >> mip : 0u);
		const size_t height = (std::max)(1u, mip < 32 ? descriptor.height >> mip : 0u);
		size_t rowBytes = 0, minimum = 0;
		if (!data[i].data || !data[i].rowPitch || data[i].rowPitch > UINT_MAX ||
			data[i].slicePitch > UINT_MAX || !Multiply(width, bpp, &rowBytes) ||
			data[i].rowPitch < rowBytes || !Multiply(height, data[i].rowPitch, &minimum) ||
			(data[i].slicePitch && data[i].slicePitch < minimum))
			return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
				i, data[i].rowPitch, data[i].slicePitch,
				(static_cast<uint64_t>(width) << 32) | height);
		const size_t bytes = (std::max)(minimum, data[i].slicePitch);
		if (total > m_options.maxPacketBytes || bytes > m_options.maxPacketBytes - total)
			return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__,
				i, bytes, total, m_options.maxPacketBytes);
		total += bytes;
	}
	if (!reservePayload(total)) return fail(RENDER_RESULT_OUT_OF_MEMORY,
		__FUNCTION__, __LINE__, static_cast<uint64_t>(operation), total,
		m_options.maxPacketBytes, count);
	Command command(operation);
	command.handle = handle;
	command.payloadOffset = copyPayload(&descriptor, sizeof(descriptor));
	command.dataOffset = m_current->bytes.size();
	command.integers[0] = count;
	m_current->bytes.resize(m_current->bytes.size() + spanBytes);
	for (unsigned int i = 0; i < count; ++i)
	{
		const unsigned int mip = i % descriptor.mipCount;
		const size_t height = (std::max)(1u, mip < 32 ? descriptor.height >> mip : 0u);
		TextureSpan span;
		span.rowPitch = data[i].rowPitch;
		span.slicePitch = data[i].slicePitch;
		span.offset = copyPayload(data[i].data, (std::max)(span.slicePitch, span.rowPitch * height));
		std::memcpy(m_current->bytes.data() + command.dataOffset + i * sizeof(span), &span, sizeof(span));
	}
	m_current->commands.push_back(command);
	invalidateProducerTextureCache();
	return RENDER_RESULT_OK;
}

RenderResult ThreadedRenderDevice::createTexture(const TextureDescriptor &descriptor,
	const TextureSubresourceData *data, unsigned int count, GpuHandle *handle)
{
	if (!usable() || !handle) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, usable() ? 1U : 0U, handle ? 1U : 0U,
		count, (static_cast<uint64_t>(descriptor.width) << 32) | descriptor.height);
	*handle = GpuHandle();
	GpuHandle logical = m_handles->allocate();
	if (!logical.isValid()) return fail(RENDER_RESULT_OUT_OF_MEMORY,
		__FUNCTION__, __LINE__, m_handles->capacity(), count,
		(static_cast<uint64_t>(descriptor.width) << 32) | descriptor.height,
		static_cast<uint64_t>(descriptor.format));
	const RenderResult result = textureCommand(OP_CREATE_TEXTURE, logical, descriptor, data, count);
	if (result != RENDER_RESULT_OK) { m_handles->release(logical); return result; }
	m_producerResources[logical.index()].texture = true;
	m_producerResources[logical.index()].descriptor = descriptor;
	*handle = logical;
	return RENDER_RESULT_OK;
}

RenderResult ThreadedRenderDevice::refreshTexture(GpuHandle handle, const TextureDescriptor &descriptor,
	const TextureSubresourceData *data, unsigned int count)
{
	if (!usable() || !valid(handle, true)) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, PackHandle(handle), usable() ? 1U : 0U,
		m_targets.hasColor ? PackHandle(m_targets.color.resource) : 0U,
		m_targets.hasDepth ? PackHandle(m_targets.depth.resource) : 0U);
	const TextureDescriptor &existing = m_producerResources[handle.index()].descriptor;
	// This capability result must be synchronous: the bridge uses it to choose
	// recreation. It is not a failed frame, unlike a failed accepted upload.
	if (!SameTexture(existing, descriptor) || existing.usage == RENDER_USAGE_IMMUTABLE)
		return RENDER_RESULT_UNSUPPORTED;
	if ((m_targets.hasColor && !m_targets.useBackBufferColor && m_targets.color.resource == handle) ||
		(m_targets.hasDepth && !m_targets.useBackBufferDepth && m_targets.depth.resource == handle))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			PackHandle(handle), m_targets.hasColor ? PackHandle(m_targets.color.resource) : 0U,
			m_targets.hasDepth ? PackHandle(m_targets.depth.resource) : 0U,
			m_sequence);
	return textureCommand(OP_REFRESH_TEXTURE, handle, descriptor, data, count);
}

bool ThreadedRenderDevice::destroyResource(GpuHandle handle)
{
	if (!usable() || !m_handles->isLive(handle)) return false;
	Command command(OP_DESTROY); command.handle = handle;
	if (append(command, 0, 0, false) != RENDER_RESULT_OK) return false;
	if ((m_targets.hasColor && m_targets.color.resource == handle) ||
		(m_targets.hasDepth && m_targets.depth.resource == handle)) m_targets = RenderTargetBinding();
	return m_handles->release(handle);
}

RenderResult ThreadedRenderDevice::updateBuffer(GpuHandle handle, const void *data,
	size_t bytes, size_t offset, RenderBufferUpdateMode mode)
{
	return bufferUpdateCommand(handle, data, bytes, offset, mode, true);
}

RenderResult ThreadedRenderDevice::updateBufferResource(GpuHandle handle,
	const void *data, size_t bytes, size_t offset,
	RenderBufferUpdateMode mode)
{
	return bufferUpdateCommand(handle, data, bytes, offset, mode, false);
}

RenderResult ThreadedRenderDevice::bufferUpdateCommand(GpuHandle handle,
	const void *data, size_t bytes, size_t offset,
	RenderBufferUpdateMode mode, bool requireFrame)
{
	if (!usable() || !valid(handle, false) || !data || !bytes ||
		offset > m_producerResources[handle.index()].buffer.byteCount ||
		bytes > m_producerResources[handle.index()].buffer.byteCount - offset)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			PackHandle(handle), bytes, offset, static_cast<uint64_t>(mode));
	const BufferDescriptor &descriptor = m_producerResources[handle.index()].buffer;
	if (descriptor.usage == RENDER_USAGE_IMMUTABLE) return RENDER_RESULT_UNSUPPORTED;
	if (mode != RENDER_BUFFER_UPDATE_PRESERVE && mode != RENDER_BUFFER_UPDATE_DISCARD &&
		mode != RENDER_BUFFER_UPDATE_NO_OVERWRITE)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			static_cast<uint64_t>(mode), PackHandle(handle), bytes, offset);
	if (mode != RENDER_BUFFER_UPDATE_PRESERVE && (descriptor.usage != RENDER_USAGE_DYNAMIC ||
		(descriptor.binding != RENDER_BUFFER_VERTEX && descriptor.binding != RENDER_BUFFER_INDEX) ||
		(mode == RENDER_BUFFER_UPDATE_DISCARD && offset)))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			PackHandle(handle), static_cast<uint64_t>(mode), offset,
			static_cast<uint64_t>(descriptor.binding));
	Command command(OP_UPDATE_BUFFER); command.handle = handle;
	command.dataBytes = bytes; command.destinationOffset = offset; command.integers[0] = mode;
	return append(command, data, bytes, requireFrame);
}

RenderResult ThreadedRenderDevice::copyActiveColorTargetToTexture(GpuHandle handle)
{
	if (!usable() || !valid(handle, true)) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, PackHandle(handle), usable() ? 1U : 0U,
		m_sequence);
	Command command(OP_COPY_COLOR); command.handle = handle;
	return append(command);
}

RenderResult ThreadedRenderDevice::clearTargets(unsigned int flags, const RenderFloat4 &color,
	float depth, unsigned int stencil)
{
	Command command(OP_CLEAR); command.integers[0] = flags; command.integers[1] = stencil;
	command.floats[0] = color.x; command.floats[1] = color.y;
	command.floats[2] = color.z; command.floats[3] = color.w; command.floats[4] = depth;
	return append(command);
}

RenderResult ThreadedRenderDevice::setRenderTargets(const RenderTargetBinding &binding)
{
	if (!usable() || (binding.hasColor && !binding.useBackBufferColor && !valid(binding.color.resource, true)) ||
		(binding.hasDepth && !binding.useBackBufferDepth && !valid(binding.depth.resource, true)) ||
		(binding.hasColor && binding.useBackBufferColor) || (binding.hasDepth && binding.useBackBufferDepth))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			binding.hasColor ? PackHandle(binding.color.resource) : 0U,
			binding.hasDepth ? PackHandle(binding.depth.resource) : 0U,
			(static_cast<uint64_t>(binding.hasColor) << 3) |
			(static_cast<uint64_t>(binding.hasDepth) << 2) |
			(static_cast<uint64_t>(binding.useBackBufferColor) << 1) |
			static_cast<uint64_t>(binding.useBackBufferDepth), m_sequence);
	if ((binding.hasColor && (binding.color.mip || binding.color.arraySlice)) ||
		(binding.hasDepth && (binding.depth.mip || binding.depth.arraySlice))) return RENDER_RESULT_UNSUPPORTED;
	const RenderResult result = append(Command(OP_TARGETS), &binding, sizeof(binding));
	if (result == RENDER_RESULT_OK) m_targets = binding;
	return result;
}

RenderResult ThreadedRenderDevice::setRenderTargets(GpuHandle color, GpuHandle depth)
{
	RenderTargetBinding binding;
	if (!color.isValid() && !depth.isValid()) return setRenderTargets(binding);
	binding.useBackBufferColor = false; binding.useBackBufferDepth = false;
	binding.hasColor = color.isValid(); binding.hasDepth = depth.isValid();
	binding.color.resource = color; binding.depth.resource = depth;
	return setRenderTargets(binding);
}

RenderResult ThreadedRenderDevice::setViewport(float x, float y, float w, float h, float lo, float hi)
{
	Command command(OP_VIEWPORT);
	command.floats[0] = x; command.floats[1] = y; command.floats[2] = w;
	command.floats[3] = h; command.floats[4] = lo; command.floats[5] = hi;
	return append(command);
}

RenderResult ThreadedRenderDevice::setLegacyState(const LegacyLogicalState &state,
	LegacyVertexFormat format, unsigned int mask)
{
	Command command(OP_LEGACY_STATE); command.integers[0] = format; command.integers[1] = mask;
	return append(command, &state, sizeof(state));
}

RenderResult ThreadedRenderDevice::setLegacyStateForLayout(const LegacyLogicalState &state,
	const LegacyVertexLayout &layout, unsigned int mask)
{
	if (layout.elementCount > LegacyVertexLayout::MAX_ELEMENT_COUNT)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			layout.elementCount, LegacyVertexLayout::MAX_ELEMENT_COUNT, mask,
			m_sequence);
	LayoutState payload = { state, layout };
	Command command(OP_LEGACY_LAYOUT); command.integers[0] = mask;
	return append(command, &payload, sizeof(payload));
}

RenderResult ThreadedRenderDevice::setVertexBuffer(GpuHandle handle, unsigned int stride, unsigned int offset)
{
	if (!usable() || !valid(handle, false, true)) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, PackHandle(handle), stride, offset,
		usable() ? 1U : 0U);
	Command command(OP_VERTEX_BUFFER); command.handle = handle;
	command.integers[0] = stride; command.integers[1] = offset; return append(command);
}
RenderResult ThreadedRenderDevice::setIndexBuffer(GpuHandle handle, RenderFormat format, unsigned int offset)
{
	if (!usable() || !valid(handle, false, true)) return fail(RENDER_RESULT_INVALID_ARGUMENT,
		__FUNCTION__, __LINE__, PackHandle(handle), static_cast<uint64_t>(format),
		offset, usable() ? 1U : 0U);
	Command command(OP_INDEX_BUFFER); command.handle = handle;
	command.integers[0] = format; command.integers[1] = offset; return append(command);
}
RenderResult ThreadedRenderDevice::setTexture(unsigned int stage, GpuHandle handle)
{
	if (!usable() || !valid(handle, true, true) || stage >= LEGACY_TEXTURE_STAGE_COUNT)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			stage, PackHandle(handle), LEGACY_TEXTURE_STAGE_COUNT,
			usable() ? 1U : 0U);
	// Preserve the frame-state and handle checks even for a duplicate. A target
	// alias must still reach the owner so its exact rejection is not hidden.
	const bool aliasesTarget = handle.isValid() &&
		((m_targets.hasColor && !m_targets.useBackBufferColor &&
			m_targets.color.resource == handle) ||
		 (m_targets.hasDepth && !m_targets.useBackBufferDepth &&
			m_targets.depth.resource == handle));
	if (m_recording && !m_ended && !aliasesTarget &&
		m_producerFailure == RENDER_RESULT_OK &&
		m_cachedTextureKnown[stage] && m_cachedTextures[stage] == handle)
		return RENDER_RESULT_OK;
	Command command(OP_TEXTURE); command.handle = handle; command.integers[0] = stage;
	const RenderResult result = append(command);
	if (result == RENDER_RESULT_OK && !aliasesTarget)
	{
		m_cachedTextures[stage] = handle;
		m_cachedTextureKnown[stage] = true;
		if (stage >= CommonTextureStages) m_cachedEmptyTextureTail = false;
	}
	return result;
}
RenderResult ThreadedRenderDevice::setPrimitiveTopology(RenderPrimitiveTopology topology)
{
	if (!usable() || !m_recording || m_ended)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__,
			static_cast<uint64_t>(topology), m_recording ? 1U : 0U,
			m_ended ? 1U : 0U, m_sequence);
	const bool knownTopology = IsKnownPrimitiveTopology(topology);
	if (knownTopology && m_producerFailure == RENDER_RESULT_OK &&
		m_cachedTopologyKnown && m_cachedTopology == topology)
		return RENDER_RESULT_OK;

	Command command(OP_TOPOLOGY);
	command.integers[0] = topology;
	const RenderResult result = append(command);
	if (result == RENDER_RESULT_OK && knownTopology)
	{
		m_cachedTopology = topology;
		m_cachedTopologyKnown = true;
	}
	else if (!knownTopology || result != RENDER_RESULT_OK)
		invalidateProducerTopologyCache();
	return result;
}
RenderResult ThreadedRenderDevice::draw(unsigned int count, unsigned int first)
{
	Command command(OP_DRAW); command.integers[0] = count; command.integers[1] = first; return append(command);
}
RenderResult ThreadedRenderDevice::drawIndexed(unsigned int count, unsigned int first, int base)
{
	Command command(OP_DRAW_INDEXED); command.integers[0] = count; command.integers[1] = first;
	command.signedValue = base; return append(command);
}

RenderResult ThreadedRenderDevice::drawIndexedInstanced(unsigned int count,
	unsigned int first, int base, const RenderMatrix4 *worlds, unsigned int instanceCount)
{
	if (!usable() || !m_recording || m_ended || !worlds || instanceCount < 2 ||
		instanceCount > RENDER_RIGID_INSTANCE_MAX || !count)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	if (!supportsRigidInstancing()) return RENDER_RESULT_UNSUPPORTED;
	ThreadedIndexedInstancedDraw owned;
	owned.instanceCount = instanceCount;
	for (unsigned int i = 0; i < instanceCount; ++i) owned.worlds[i] = worlds[i];
	Command command(OP_DRAW_INDEXED_INSTANCED);
	command.integers[0] = count; command.integers[1] = first; command.signedValue = base;
	return append(command, &owned, sizeof(owned));
}

RenderResult ThreadedRenderDevice::indexedInstancedDraw(const ThreadedIndexedInstancedDraw &draw)
{
	if (!usable() || !m_recording || m_ended || !HasValidInstancedRecordShape(draw))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	if (!supportsRigidInstancing()) return RENDER_RESULT_UNSUPPORTED;
	return indexedDrawRecord(draw.shared, OP_INDEXED_INSTANCED_DRAW_RECORD, &draw, sizeof(draw), draw.shared.state);
}

RenderResult ThreadedRenderDevice::indexedDraw(const ThreadedIndexedDraw &draw)
{
	return indexedDrawRecord(draw, OP_INDEXED_DRAW_RECORD, &draw, sizeof(draw), draw.state);
}

ThreadedDrawWriter::ThreadedDrawWriter(IRenderDevice *queue)
	: device(queue->threadedDevice())
{
}

ThreadedIndexedDraw *ThreadedDrawWriter::Prepare() const
{
	if (!device || !device->usable()) return 0;
	const Packet *packet = device->m_current;
	// Reserving a new packet can pump window messages. Require room for
	// the entire uncompressed record without waiting or growing a vector
	// before borrowing an ordinary draw's mutable state.
	if (!packet || packet->commands.size() >= packet->commands.capacity() ||
		packet->commands.size() >= device->m_options.maxPacketCommands ||
		sizeof(ThreadedIndexedDraw) > packet->bytes.capacity() - packet->bytes.size() ||
		sizeof(ThreadedIndexedDraw) > device->m_options.maxPacketBytes - packet->bytes.size())
		return 0;
	return &device->m_drawScratch;
}

RenderResult ThreadedDrawWriter::Submit(const LegacyLogicalState &state) const
{
	const ThreadedIndexedDraw &draw = device->m_drawScratch;
	return device->indexedDrawRecord(draw, OP_INDEXED_DRAW_RECORD, &draw, sizeof(draw), state);
}

RenderResult ThreadedSortedDrawBatch::Submit(IRenderDevice *queue, const LegacyLogicalState &state)
{
	ThreadedRenderDevice *threaded = queue ? queue->threadedDevice() : 0;
	return threaded ? threaded->indexedDrawRecord(scratch, OP_INDEXED_DRAW_RECORD,
		&scratch, sizeof(scratch), state, this) : RENDER_RESULT_UNSUPPORTED;
}

RenderResult ThreadedRenderDevice::indexedDrawRecord(const ThreadedIndexedDraw &draw,
	Operation operation, const void *payload, size_t payloadBytes,
	const LegacyLogicalState &state, ThreadedSortedDrawBatch *batch)
{
	if (!usable() || !m_recording || m_ended ||
		!valid(draw.vertexBuffer, false) || !valid(draw.indexBuffer, false) ||
		!draw.vertexStride || !draw.indexCount ||
		draw.layout.stride != draw.vertexStride ||
		(draw.useVertexFormat &&
			(draw.vertexFormat != RENDER_VERTEX_POSITION3_COLOR ||
			 draw.vertexStride != 16 || draw.texturePresenceMask != 0)) ||
		draw.layout.elementCount > LegacyVertexLayout::MAX_ELEMENT_COUNT ||
		(draw.texturePresenceMask & ~((1U << LEGACY_TEXTURE_STAGE_COUNT) - 1U)) ||
		!IsKnownPrimitiveTopology(draw.topology))
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	const unsigned int indexSize = draw.indexFormat == RENDER_FORMAT_R16_UINT ? 2U :
		(draw.indexFormat == RENDER_FORMAT_R32_UINT ? 4U : 0U);
	const size_t indexBytes = m_producerResources[draw.indexBuffer.index()].buffer.byteCount;
	const size_t vertexBytes = m_producerResources[draw.vertexBuffer.index()].buffer.byteCount;
	if (!(m_producerResources[draw.vertexBuffer.index()].buffer.binding & RENDER_BUFFER_VERTEX) ||
		!(m_producerResources[draw.indexBuffer.index()].buffer.binding & RENDER_BUFFER_INDEX) ||
		!indexSize || draw.indexOffset % indexSize ||
		draw.indexOffset > indexBytes ||
		draw.startIndex > (indexBytes - draw.indexOffset) / indexSize ||
		draw.indexCount > (indexBytes - draw.indexOffset) / indexSize - draw.startIndex ||
		draw.vertexOffset > vertexBytes || draw.vertexStride > vertexBytes - draw.vertexOffset)
		return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	// Only skip stages proven to be exact default null handles in both
	// the admitted record and this draw. A clear mask by itself cannot
	// establish that, and nullable noncanonical handles must still compare
	// individually. All valid handles always go through live/alias checks.
	static_assert(LEGACY_TEXTURE_STAGE_COUNT > CommonTextureStages &&
		std::is_trivially_copyable<GpuHandle>::value, "Expected a value handle array");
	static const GpuHandle emptyTail[LEGACY_TEXTURE_STAGE_COUNT - CommonTextureStages] = {};
	const bool emptyTextureTail = !(draw.texturePresenceMask >> CommonTextureStages) &&
		std::memcmp(draw.textures + CommonTextureStages, emptyTail, sizeof(emptyTail)) == 0;
	const unsigned int stages = emptyTextureTail && m_cachedEmptyTextureTail &&
		m_producerFailure == RENDER_RESULT_OK ? CommonTextureStages : LEGACY_TEXTURE_STAGE_COUNT;
	unsigned int textureChanges = 0;
	for (unsigned int stage = 0; stage < stages; ++stage)
	{
		const GpuHandle texture = draw.textures[stage];
		if (!valid(texture, true, true) ||
			texture.isValid() != ((draw.texturePresenceMask & (1U << stage)) != 0))
			return fail(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, stage);
		const bool aliasesTarget = texture.isValid() &&
			((m_targets.hasColor && !m_targets.useBackBufferColor && m_targets.color.resource == texture) ||
			 (m_targets.hasDepth && !m_targets.useBackBufferDepth && m_targets.depth.resource == texture));
		if (aliasesTarget || m_producerFailure != RENDER_RESULT_OK ||
			!m_cachedTextureKnown[stage] || m_cachedTextures[stage] != texture)
			textureChanges |= 1U << stage;
	}
	const bool topologyChanged = m_producerFailure != RENDER_RESULT_OK ||
		!m_cachedTopologyKnown || m_cachedTopology != draw.topology;
	{
		rts::frame_timing::Scope enqueueTiming(rts::frame_timing::RendererCommandEnqueue);
		// A shared prefix must stay in this packet. If even the suffix would
		// split the packet, reserve a complete, independently usable record.
		const size_t tailBytes = payloadBytes - sizeof(state);
#ifdef _WIN64
		const uint64_t shadowIdentity = &draw == &m_drawScratch ?
			LegacyShadowSnapshot::NonWorldIdentity(state) : 0;
#else
		const uint64_t shadowIdentity = 0;
#endif
		size_t shared = NoDrawState;
		bool writeWorld = false;
		if (m_current && m_current->commands.size() < m_options.maxPacketCommands &&
			tailBytes <= m_options.maxPacketBytes - m_current->bytes.size())
		{
			// Only the synchronous sorted sink supplies immutable source identities.
			// A split or early publish always changes the producer packet ID.
			if (batch && batch->device == this && batch->packetId == m_producerPacketId)
			{
				for (unsigned int i = 0; i < 2; ++i)
					if (batch->sources[i] == &state &&
						(batch->offsets[i] == m_current->recentDrawState[0] ||
						 batch->offsets[i] == m_current->recentDrawState[1]))
					{
						shared = batch->offsets[i];
						break;
					}
			}
			// Sorted source identities must always name a complete original
			// state. An override belongs to this command alone, never the MRU.
			if (shared == NoDrawState)
			{
				const bool allowWorld = !batch && sizeof(RenderMatrix4) <=
					m_options.maxPacketBytes - m_current->bytes.size() - tailBytes;
				shared = m_current->findDrawState(state, allowWorld, writeWorld, shadowIdentity);
			}
		}
		const size_t skip = shared == NoDrawState ? 0 : sizeof(state);
		const size_t worldBytes = writeWorld ? sizeof(RenderMatrix4) : 0;
		if (!reservePayload(payloadBytes - skip + worldBytes))
			return fail(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__,
				static_cast<uint64_t>(operation), payloadBytes, m_options.maxPacketBytes,
				m_current == 0 ? 0U : m_current->bytes.size());
		// dataOffset points to the state, payloadOffset to this record's bytes.
		const size_t offset = m_current->bytes.size();
		if (writeWorld) copyPayload(&state.constants.world, worldBytes);
		if (!skip && &state != &draw.state)
		{
			// The scratch prefix is unused. Copy the referenced state directly
			// into owned packet storage exactly once on a miss.
			copyPayload(&state, sizeof(state));
			copyPayload(static_cast<const unsigned char *>(payload) + sizeof(state), tailBytes);
		}
		else
			copyPayload(static_cast<const unsigned char *>(payload) + skip, payloadBytes - skip);
		// reservePayload has already acquired space for this command. Build it
		// directly in its final slot, retaining all ordinary Command defaults.
		m_current->commands.emplace_back(operation);
		Command &command = m_current->commands.back();
		command.integers[0] = textureChanges;
		command.integers[1] = topologyChanged;
		command.dataBytes = worldBytes;
		command.payloadOffset = offset;
		command.dataOffset = shared == NoDrawState ? offset : shared;
		if (command.dataOffset != m_current->recentDrawState[0])
		{
			m_current->recentDrawState[1] = m_current->recentDrawState[0];
			m_current->recentDrawState[0] = command.dataOffset;
		}
		// Publish the proof only after this command owns its packet bytes.
		// Every other indexed draw clears it, even on an unchanged offset.
		m_current->recentShadowIdentity = shadowIdentity;
		if (batch)
		{
			if (batch->device != this || batch->packetId != m_producerPacketId)
			{
				batch->device = this;
				batch->packetId = m_producerPacketId;
				batch->sources[0] = batch->sources[1] = 0;
			}
			if (batch->sources[0] != &state)
			{
				batch->sources[1] = batch->sources[0];
				batch->offsets[1] = batch->offsets[0];
			}
			batch->sources[0] = &state;
			batch->offsets[0] = command.dataOffset;
		}
	}
	m_cachedEmptyTextureTail = emptyTextureTail;
	for (unsigned int stage = 0; stage < stages; ++stage)
	{
		m_cachedTextures[stage] = draw.textures[stage];
		m_cachedTextureKnown[stage] = true;
	}
	m_cachedTopology = draw.topology;
	m_cachedTopologyKnown = true;
	return RENDER_RESULT_OK;
}

RenderResult ThreadedRenderDevice::captureBackBuffer(void *destination, size_t bytes,
	size_t rowPitch, RenderFormat *format)
{
	if (!usable() || (m_recording && !m_ended) || !destination || !format)
		return RENDER_RESULT_INVALID_ARGUMENT;
	RenderBackBufferInfo info;
	RenderResult result = getBackBufferInfo(&info);
	if (result != RENDER_RESULT_OK) return result;
	size_t required = 0, rowBytes = 0;
	if (!Multiply(info.width, 4, &rowBytes) || rowPitch < rowBytes ||
		!Multiply(info.height, rowPitch, &required) || bytes < required)
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (required > m_options.maxPacketBytes) return RENDER_RESULT_OUT_OF_MEMORY;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		reply->pixels.resize(required); reply->rowPitch = rowPitch;
		result = sync(CONTROL_CAPTURE, reply);
		if (result == RENDER_RESULT_OK)
		{
			// The owner never retains or writes through a caller output pointer.
			std::memcpy(destination, reply->pixels.data(), required);
			*format = reply->format;
		}
		return result;
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

RenderResult ThreadedRenderDevice::getDebugValidationErrorCount(unsigned int *count) const
{
	if (!count || !usable()) return RENDER_RESULT_INVALID_ARGUMENT;
	try
	{
		std::shared_ptr<Reply> reply = std::make_shared<Reply>();
		const RenderResult result = const_cast<ThreadedRenderDevice *>(this)->sync(CONTROL_DEBUG_COUNT, reply);
		if (result == RENDER_RESULT_OK) *count = reply->count;
		return result;
	}
	catch (...) { return RENDER_RESULT_OUT_OF_MEMORY; }
}

GpuHandle ThreadedRenderDevice::resolve(GpuHandle handle) const
{
	if (!handle.isValid() || handle.index() >= m_ownerResources.size()) return GpuHandle();
	const OwnerResource &slot = m_ownerResources[handle.index()];
	return slot.generation == handle.generation() ? slot.backend : GpuHandle();
}

OwnerResource *ThreadedRenderDevice::ownerResource(GpuHandle handle)
{
	if (!handle.isValid() || handle.index() >= m_ownerResources.size()) return 0;
	OwnerResource &slot = m_ownerResources[handle.index()];
	return slot.generation == handle.generation() ? &slot : 0;
}

void ThreadedRenderDevice::writeTarget(GpuHandle handle, bool establishesContents)
{
	OwnerResource *slot = ownerResource(handle);
	if (!slot) return;
	slot->gpuAuthoritative = true;
	if (establishesContents) slot->contentValid = true;
	slot->writtenSequence = m_ownerSequence;
}

void ThreadedRenderDevice::traceOwnerFailure(const Packet &packet,
	RenderResult result, const char *stage, Operation parent, const Command *leaf)
{
	// Owner-only, one attempt per device session. Called only on a cold failure;
	// successful rendering does not inspect configuration, clocks or files.
	if (m_ownerFailureTraceAttempted) return;
	m_ownerFailureTraceAttempted = true;
	const char *path = std::getenv("RTS_RENDER_FAILURE_TRACE");
	if (path == 0 || path[0] == '\0') return;
	char output[4096], pending[4096], record[2048];
	const int outputLength = std::snprintf(output, sizeof(output), "%s.owner", path);
	const int pendingLength = std::snprintf(pending, sizeof(pending), "%s.owner.pending", path);
	if (outputLength < 0 || static_cast<size_t>(outputLength) >= sizeof(output) ||
		pendingLength < 0 || static_cast<size_t>(pendingLength) >= sizeof(pending)) return;
	unsigned long long qpc = 0;
#ifdef _WIN32
	LARGE_INTEGER timestamp;
	if (QueryPerformanceCounter(&timestamp)) qpc = static_cast<unsigned long long>(timestamp.QuadPart);
#endif
	const int length = std::snprintf(record, sizeof(record),
		"renderer_failure source=owner diagnostic=cold-optin-not-performance qpc=%llu packet=%llu frame=%llu parent=%s stage=%s result=%d prior=%d active=%u open=%u prior_resource_failure=%u handle_valid=%u handle_index=%u handle_generation=%u arg0=%u arg1=%u arg2=%u arg3=%u signed=%d bytes=%llu offset=%llu\nexport_status=complete\n",
		qpc, static_cast<unsigned long long>(packet.sequence),
		static_cast<unsigned long long>(m_ownerSequence), OwnerOperationName(parent), stage,
		static_cast<int>(result), static_cast<int>(m_ownerFrameActive ? m_ownerFrameResult : m_outsideFailure),
		m_ownerFrameActive ? 1U : 0U, m_ownerFrameOpen ? 1U : 0U,
		(m_ownerFrameActive ? m_ownerResourceFailure : m_outsideResourceFailure) ? 1U : 0U,
		leaf != 0 && leaf->handle.isValid() ? 1U : 0U,
		leaf == 0 ? 0U : leaf->handle.index(), leaf == 0 ? 0U : leaf->handle.generation(),
		leaf == 0 ? 0U : leaf->integers[0], leaf == 0 ? 0U : leaf->integers[1],
		leaf == 0 ? 0U : leaf->integers[2], leaf == 0 ? 0U : leaf->integers[3],
		leaf == 0 ? 0 : leaf->signedValue,
		static_cast<unsigned long long>(leaf == 0 ? 0 : leaf->dataBytes),
		static_cast<unsigned long long>(leaf == 0 ? 0 : leaf->destinationOffset));
	if (length < 0 || static_cast<size_t>(length) >= sizeof(record)) return;
	std::FILE *file = std::fopen(pending, "wb");
	if (file == 0) return;
	bool complete = std::fwrite(record, 1, static_cast<size_t>(length), file) == static_cast<size_t>(length);
	if (std::fflush(file) != 0) complete = false;
	if (std::fclose(file) != 0) complete = false;
	// A pending file is never evidence of a complete export, even if its footer
	// reached disk before a flush/close error. The sidecar has one owner writer.
	if (!complete) return;
#ifdef _WIN32
	(void)MoveFileExA(pending, output, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
	(void)std::rename(pending, output);
#endif
}

RenderResult ThreadedRenderDevice::executeCommand(const Packet &packet, const Command &command,
	const ThreadedIndexedInstancedDraw *decodedInstances)
{
	const GpuHandle handle = resolve(command.handle);
	const unsigned int *u = command.integers;
	const float *f = command.floats;
	if (!m_context && command.operation != OP_BEGIN)
		return RENDER_RESULT_FAILED;
	if (command.handle.isValid() && !handle.isValid() &&
		command.operation != OP_CREATE_BUFFER && command.operation != OP_CREATE_TEXTURE &&
		command.operation != OP_DESTROY) return RENDER_RESULT_INVALID_ARGUMENT;
	if (command.handle.isValid() && command.operation == OP_TEXTURE &&
		!m_ownerResources[command.handle.index()].contentValid) return RENDER_RESULT_FAILED;
	switch (command.operation)
	{
	case OP_INDEXED_DRAW_RECORD:
	case OP_INDEXED_INSTANCED_DRAW_RECORD:
	{
		const bool instanced = command.operation == OP_INDEXED_INSTANCED_DRAW_RECORD;
		static_assert(std::is_trivially_copyable<ThreadedIndexedInstancedDraw>::value &&
			std::is_trivially_copyable<ThreadedIndexedDraw>::value, "Draw packets own value snapshots");
		const size_t recordBytes = instanced ? sizeof(ThreadedIndexedInstancedDraw) : sizeof(ThreadedIndexedDraw);
		const bool shared = command.dataOffset != command.payloadOffset;
		const size_t skip = shared ? sizeof(LegacyLogicalState) : 0;
		const size_t worldBytes = command.dataBytes;
		if ((worldBytes && (!shared || worldBytes != sizeof(RenderMatrix4))) ||
			command.payloadOffset > packet.bytes.size() ||
			recordBytes - skip + worldBytes > packet.bytes.size() - command.payloadOffset ||
			command.dataOffset > command.payloadOffset || skip > command.payloadOffset - command.dataOffset)
			return RENDER_RESULT_INVALID_ARGUMENT;
		// Decode into live, aligned storage. Retain both packet-local state
		// prefixes so alternating records need not copy the same bytes again.
		// Intermediate commands may change backend state, so every record still
		// executes its state setter and all of its other ordered components.
		unsigned int slot = m_ownerDrawMostRecent;
		if (m_ownerDrawStateOffsets[slot] != command.dataOffset) slot ^= 1U;
		ThreadedIndexedInstancedDraw &ownerDraw = m_ownerDraws[slot];
		if (shared)
		{
			const unsigned char *original = packet.bytes.data() + command.dataOffset;
			if (m_ownerDrawStateOffsets[slot] != command.dataOffset)
				std::memcpy(&ownerDraw.shared.state, original, skip);
			else if (!worldBytes && m_ownerWorldOverridden[slot])
				std::memcpy(&ownerDraw.shared.state.constants.world,
					original + DrawWorldOffset, sizeof(RenderMatrix4));
			if (worldBytes)
				std::memcpy(&ownerDraw.shared.state.constants.world,
					packet.bytes.data() + command.payloadOffset, worldBytes);
		}
		m_ownerWorldOverridden[slot] = worldBytes != 0;
		void *destination = instanced ? static_cast<void *>(&ownerDraw) : static_cast<void *>(&ownerDraw.shared);
		std::memcpy(static_cast<unsigned char *>(destination) + skip,
			packet.bytes.data() + command.payloadOffset + worldBytes, recordBytes - skip);
		m_ownerDrawStateOffsets[slot] = command.dataOffset;
		m_ownerDrawMostRecent = slot;
		if (instanced && !HasValidInstancedRecordShape(ownerDraw))
			return RENDER_RESULT_INVALID_ARGUMENT;
		const ThreadedIndexedDraw &draw = ownerDraw.shared;
		RenderResult result = BackendCall([&] {
			if (instanced)
				return m_context->setLegacyStateForInstancedDraw(draw.state, draw.layout, draw.texturePresenceMask);
			return draw.useVertexFormat ?
				m_context->setLegacyState(draw.state, draw.vertexFormat, draw.texturePresenceMask) :
				m_context->setLegacyStateForLayout(draw.state, draw.layout, draw.texturePresenceMask);
		});
		if (result != RENDER_RESULT_OK)
		{
			traceOwnerFailure(packet, result, draw.useVertexFormat ? "state" : "layout", command.operation, &command);
			return result;
		}
		// Expand only on the owner, reusing the ordinary handle, initialized-byte
		// and target-write checks. Stop at the first failed component exactly as
		// the separate command stream does, including resource classification.
		auto component = [&](const Command &part) {
			const RenderResult value = BackendCall([&] {
				return executeCommand(packet, part, instanced ? &ownerDraw : 0);
			});
			if (value != RENDER_RESULT_OK && part.handle.isValid()) m_ownerResourceFailure = true;
			if (value != RENDER_RESULT_OK)
				traceOwnerFailure(packet, value, OwnerOperationName(part.operation), command.operation, &part);
			return value;
		};
		Command vertex(OP_VERTEX_BUFFER); vertex.handle = draw.vertexBuffer;
		vertex.integers[0] = draw.vertexStride; vertex.integers[1] = draw.vertexOffset;
		result = component(vertex);
		if (result != RENDER_RESULT_OK) return result;
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		{
			if (!(u[0] & (1U << stage))) continue;
			Command texture(OP_TEXTURE); texture.handle = draw.textures[stage]; texture.integers[0] = stage;
			result = component(texture);
			if (result != RENDER_RESULT_OK) return result;
		}
		if (u[1])
		{
			Command topology(OP_TOPOLOGY); topology.integers[0] = draw.topology;
			result = component(topology);
			if (result != RENDER_RESULT_OK) return result;
		}
		if (draw.bindIndexBuffer)
		{
			Command index(OP_INDEX_BUFFER); index.handle = draw.indexBuffer;
			index.integers[0] = draw.indexFormat; index.integers[1] = draw.indexOffset;
			result = component(index);
			if (result != RENDER_RESULT_OK) return result;
		}
		else if (m_ownerIndexBuffer != draw.indexBuffer ||
			m_ownerIndexOffset != draw.indexOffset ||
			m_ownerIndexSize != (draw.indexFormat == RENDER_FORMAT_R16_UINT ? 2U : 4U))
		{
			m_ownerResourceFailure = true;
			Command index(OP_INDEX_BUFFER); index.handle = draw.indexBuffer;
			index.integers[0] = draw.indexFormat; index.integers[1] = draw.indexOffset;
			traceOwnerFailure(packet, RENDER_RESULT_INVALID_ARGUMENT, "index-reuse-validation", command.operation, &index);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		Command indexed(instanced ? OP_DRAW_INDEXED_INSTANCED : OP_DRAW_INDEXED);
		indexed.payloadOffset = command.payloadOffset; indexed.integers[0] = draw.indexCount;
		indexed.integers[1] = draw.startIndex; indexed.signedValue = draw.baseVertex;
		return component(indexed);
	}
	case OP_BEGIN:
		m_ownerFrameResult = m_outsideFailure; m_outsideFailure = RENDER_RESULT_OK;
		m_ownerFrameResult = FirstFailure(m_ownerFrameResult, packet.failure);
		if (m_ownerDeviceRemoved) m_ownerFrameResult = RENDER_RESULT_DEVICE_REMOVED;
		m_ownerOutcome = RenderFrameOutcome();
		m_ownerOutcome.recordCommandFailure(m_ownerFrameResult);
		m_ownerFrameActive = true;
		m_ownerResourceFailure = m_outsideResourceFailure; m_outsideResourceFailure = false;
		m_ownerSequence = packet.sequence;
		m_ownerColorTarget = m_ownerDepthTarget = GpuHandle();
		m_ownerVertexBuffer = m_ownerIndexBuffer = GpuHandle();
		m_ownerVertexStride = m_ownerVertexOffset = 0;
		m_ownerIndexSize = m_ownerIndexOffset = 0;
		{
			const RenderResult result = m_ownerDeviceRemoved ? RENDER_RESULT_DEVICE_REMOVED :
				(m_context ? m_context->beginFrame() : RENDER_RESULT_FAILED);
			m_ownerFrameOpen = result == RENDER_RESULT_OK;
			return result;
		}
	case OP_CREATE_BUFFER:
	{
		OwnerResource &slot = m_ownerResources[command.handle.index()];
		if (slot.backend.isValid()) return RENDER_RESULT_FAILED;
		slot.generation = command.handle.generation(); slot.backend = GpuHandle();
		slot.texture = false; slot.contentValid = false;
		slot.recoverySourceValid = false; slot.gpuAuthoritative = false; slot.writtenSequence = 0;
		slot.initializedBytes.clear();
		const BufferDescriptor descriptor = read<BufferDescriptor>(packet, command.payloadOffset);
		slot.byteCount = descriptor.byteCount;
		const RenderResult result = m_backend->createBuffer(descriptor,
			command.dataBytes ? packet.bytes.data() + command.dataOffset : 0,
			command.dataBytes, &slot.backend);
		if (result == RENDER_RESULT_OK && slot.backend.isValid() &&
			command.dataBytes == descriptor.byteCount)
		{
			slot.initializedBytes.emplace_back(0, descriptor.byteCount);
		}
		slot.contentValid = result == RENDER_RESULT_OK && slot.backend.isValid() &&
			IsInitializedRange(slot.initializedBytes, 0, slot.byteCount);
		// Only immutable buffers have an explicit recreatable creation source.
		// Mutable buffers retain no persistent byte shadow and must republish.
		slot.recoverySourceValid = descriptor.usage == RENDER_USAGE_IMMUTABLE &&
			slot.contentValid;
		return result == RENDER_RESULT_OK && !slot.backend.isValid() ? RENDER_RESULT_FAILED : result;
	}
	case OP_CREATE_TEXTURE: case OP_REFRESH_TEXTURE:
	{
		// Texture2D/cube descriptors admit at most 32 mips x 6 faces. No per-
		// upload owner allocation (and hence no game allocator lock) is needed.
		TextureSubresourceData data[32 * 6];
		for (unsigned int i = 0; i < u[0]; ++i)
		{
			const TextureSpan span = read<TextureSpan>(packet, command.dataOffset + i * sizeof(TextureSpan));
			data[i].data = packet.bytes.data() + span.offset;
			data[i].rowPitch = span.rowPitch; data[i].slicePitch = span.slicePitch;
		}
		const TextureDescriptor descriptor = read<TextureDescriptor>(packet, command.payloadOffset);
		OwnerResource &slot = m_ownerResources[command.handle.index()];
		slot.initializedBytes.clear();
		if (command.operation == OP_REFRESH_TEXTURE)
		{
			slot.contentValid = false;
			const RenderResult result = m_backend->refreshTexture(handle, descriptor, data, u[0]);
			if (result == RENDER_RESULT_OK)
			{
				slot.contentValid = true; slot.gpuAuthoritative = false; slot.writtenSequence = 0;
			}
			return result;
		}
		if (slot.backend.isValid()) return RENDER_RESULT_FAILED;
		slot.generation = command.handle.generation(); slot.backend = GpuHandle();
		slot.texture = true; slot.contentValid = false;
		slot.recoverySourceValid = false; slot.gpuAuthoritative = false; slot.writtenSequence = 0;
		const RenderResult result = m_backend->createTexture(descriptor, u[0] ? data : 0, u[0], &slot.backend);
		slot.contentValid = result == RENDER_RESULT_OK && slot.backend.isValid();
		return result == RENDER_RESULT_OK && !slot.contentValid ? RENDER_RESULT_FAILED : result;
	}
	case OP_DESTROY:
		if (handle.isValid() && !m_backend->destroyResource(handle)) return RENDER_RESULT_FAILED;
		if (command.handle == m_ownerColorTarget || command.handle == m_ownerDepthTarget)
			m_ownerColorTarget = m_ownerDepthTarget = GpuHandle();
		if (m_ownerResources[command.handle.index()].generation == command.handle.generation())
		{
			m_ownerResources[command.handle.index()] = OwnerResource();
		}
		if (command.handle == m_ownerVertexBuffer)
		{
			m_ownerVertexBuffer = GpuHandle();
			m_ownerVertexStride = m_ownerVertexOffset = 0;
		}
		if (command.handle == m_ownerIndexBuffer)
		{
			m_ownerIndexBuffer = GpuHandle();
			m_ownerIndexSize = m_ownerIndexOffset = 0;
		}
		return RENDER_RESULT_OK;
	case OP_UPDATE_BUFFER:
	{
		OwnerResource &slot = m_ownerResources[command.handle.index()];
		const RenderBufferUpdateMode mode = static_cast<RenderBufferUpdateMode>(u[0]);
		InitializedRangeUpdate update;
		try
		{
			update = PrepareInitializedRangeUpdate(slot.initializedBytes,
				command.destinationOffset, command.dataBytes,
				mode == RENDER_BUFFER_UPDATE_DISCARD);
		}
		catch (...)
		{
			slot.initializedBytes.clear();
			slot.contentValid = false;
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		const RenderResult result = m_backend->updateBufferResource(handle,
			packet.bytes.data() + command.payloadOffset,
			command.dataBytes, command.destinationOffset, mode);
		if (result == RENDER_RESULT_OK)
		{
			ApplyInitializedRangeUpdate(slot.initializedBytes, update);
			slot.contentValid = IsInitializedRange(slot.initializedBytes, 0,
				slot.byteCount);
			slot.writtenSequence = m_ownerFrameActive ? m_ownerSequence : 0;
		}
		else
		{
			slot.initializedBytes.clear();
			slot.contentValid = false;
		}
		return result;
	}
	case OP_CLEAR:
	{
		if (u[0] & RENDER_CLEAR_COLOR) writeTarget(m_ownerColorTarget, false);
		if (u[0] & (RENDER_CLEAR_DEPTH | RENDER_CLEAR_STENCIL)) writeTarget(m_ownerDepthTarget, false);
		const RenderResult result = m_context->clearTargets(u[0], RenderFloat4(f[0], f[1], f[2], f[3]), f[4], u[1]);
		if (u[0] & RENDER_CLEAR_COLOR) writeTarget(m_ownerColorTarget, result == RENDER_RESULT_OK);
		if (u[0] & (RENDER_CLEAR_DEPTH | RENDER_CLEAR_STENCIL))
			writeTarget(m_ownerDepthTarget, result == RENDER_RESULT_OK && (u[0] & RENDER_CLEAR_DEPTH));
		return result;
	}
	case OP_TARGETS:
	{
		RenderTargetBinding binding = read<RenderTargetBinding>(packet, command.payloadOffset);
		const GpuHandle color = binding.hasColor ? binding.color.resource : GpuHandle();
		const GpuHandle depth = binding.hasDepth ? binding.depth.resource : GpuHandle();
		if (binding.hasColor && !binding.useBackBufferColor)
		{
			binding.color.resource = resolve(binding.color.resource);
			if (!binding.color.resource.isValid()) return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (binding.hasDepth && !binding.useBackBufferDepth)
		{
			binding.depth.resource = resolve(binding.depth.resource);
			if (!binding.depth.resource.isValid()) return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const RenderResult result = m_context->setRenderTargets(binding);
		if (result == RENDER_RESULT_OK)
		{
			m_ownerColorTarget = color; m_ownerDepthTarget = depth;
			// The native backend discards CPU recovery shadows as soon as a
			// texture is bound for output, even if no draw follows that binding.
			if (OwnerResource *slot = ownerResource(color)) slot->gpuAuthoritative = true;
			if (OwnerResource *slot = ownerResource(depth)) slot->gpuAuthoritative = true;
		}
		return result;
	}
	case OP_VIEWPORT: return m_context->setViewport(f[0], f[1], f[2], f[3], f[4], f[5]);
	case OP_LEGACY_STATE: return m_context->setLegacyState(read<LegacyLogicalState>(packet, command.payloadOffset),
		static_cast<LegacyVertexFormat>(u[0]), u[1]);
	case OP_LEGACY_LAYOUT:
	{
		const LayoutState state = read<LayoutState>(packet, command.payloadOffset);
		return m_context->setLegacyStateForLayout(state.state, state.layout, u[0]);
	}
	case OP_VERTEX_BUFFER:
	{
		if (command.handle.isValid() &&
			m_ownerResources[command.handle.index()].initializedBytes.empty())
			return RENDER_RESULT_FAILED;
		const RenderResult result = m_context->setVertexBuffer(handle, u[0], u[1]);
		if (result == RENDER_RESULT_OK)
		{
			m_ownerVertexBuffer = command.handle;
			m_ownerVertexStride = u[0]; m_ownerVertexOffset = u[1];
		}
		return result;
	}
	case OP_INDEX_BUFFER:
	{
		const unsigned int indexSize = u[0] == RENDER_FORMAT_R16_UINT ? 2U :
			(u[0] == RENDER_FORMAT_R32_UINT ? 4U : 0U);
		if ((command.handle.isValid() &&
			m_ownerResources[command.handle.index()].initializedBytes.empty()) ||
			(command.handle.isValid() && indexSize == 0))
			return RENDER_RESULT_FAILED;
		const RenderResult result = m_context->setIndexBuffer(handle,
			static_cast<RenderFormat>(u[0]), u[1]);
		if (result == RENDER_RESULT_OK)
		{
			m_ownerIndexBuffer = command.handle;
			m_ownerIndexSize = indexSize; m_ownerIndexOffset = u[1];
		}
		return result;
	}
	case OP_TEXTURE: return m_context->setTexture(u[0], handle);
	case OP_TOPOLOGY: return m_context->setPrimitiveTopology(static_cast<RenderPrimitiveTopology>(u[0]));
	case OP_DRAW:
	{
		OwnerResource *vertex = ownerResource(m_ownerVertexBuffer);
		const size_t first = u[1];
		const size_t count = u[0];
		if (m_ownerVertexBuffer.isValid() &&
			(!vertex || !m_ownerVertexStride || !count ||
			first > (size_t(-1) - m_ownerVertexOffset) / m_ownerVertexStride ||
			count > size_t(-1) / m_ownerVertexStride ||
			!IsInitializedRange(vertex->initializedBytes,
				static_cast<size_t>(m_ownerVertexOffset) + first * m_ownerVertexStride,
				count * m_ownerVertexStride)))
		{
			m_ownerResourceFailure = true;
			return RENDER_RESULT_FAILED;
		}
		writeTarget(m_ownerColorTarget, false); writeTarget(m_ownerDepthTarget, false);
		return m_context->draw(u[0], u[1]);
	}
	case OP_DRAW_INDEXED:
	case OP_DRAW_INDEXED_INSTANCED:
	{
		OwnerResource *indices = ownerResource(m_ownerIndexBuffer);
		OwnerResource *vertices = ownerResource(m_ownerVertexBuffer);
		const size_t first = u[1];
		const size_t count = u[0];
		if ((m_ownerVertexBuffer.isValid() &&
			(!vertices || vertices->initializedBytes.empty())) ||
			(m_ownerIndexBuffer.isValid() &&
			(!indices || !m_ownerIndexSize || !count ||
			first > (size_t(-1) - m_ownerIndexOffset) / m_ownerIndexSize ||
			count > size_t(-1) / m_ownerIndexSize ||
			!IsInitializedRange(indices->initializedBytes,
				static_cast<size_t>(m_ownerIndexOffset) + first * m_ownerIndexSize,
				count * m_ownerIndexSize))))
		{
			m_ownerResourceFailure = true;
			return RENDER_RESULT_FAILED;
		}
		// Exact indexed vertex bytes are validated by NativeW3DResources before
		// enqueue; the owner has no CPU index payload and therefore cannot derive
		// min/max indices without duplicating a byte shadow.
		if (command.operation == OP_DRAW_INDEXED_INSTANCED)
		{
			// Expanded records were bounds-checked and decoded above. Only
			// standalone calls store a guaranteed contiguous full record here.
			if (!decodedInstances)
			{
				if (command.payloadOffset > packet.bytes.size() ||
					sizeof(ThreadedIndexedInstancedDraw) > packet.bytes.size() - command.payloadOffset)
					return RENDER_RESULT_INVALID_ARGUMENT;
				std::memcpy(&m_ownerDraws[0], packet.bytes.data() + command.payloadOffset, sizeof(m_ownerDraws[0]));
				m_ownerDrawStateOffsets[0] = m_ownerDrawStateOffsets[1] = NoDrawState;
				decodedInstances = &m_ownerDraws[0];
			}
			const ThreadedIndexedInstancedDraw &owned = *decodedInstances;
			if (owned.instanceCount < 2 || owned.instanceCount > RENDER_RIGID_INSTANCE_MAX)
				return RENDER_RESULT_INVALID_ARGUMENT;
			writeTarget(m_ownerColorTarget, false); writeTarget(m_ownerDepthTarget, false);
			return m_context->drawIndexedInstanced(u[0], u[1], command.signedValue,
				owned.worlds, owned.instanceCount);
		}
		writeTarget(m_ownerColorTarget, false); writeTarget(m_ownerDepthTarget, false);
		return m_context->drawIndexed(u[0], u[1], command.signedValue);
	}
	case OP_COPY_COLOR:
	{
		OwnerResource &slot = m_ownerResources[command.handle.index()];
		slot.contentValid = false; slot.recoverySourceValid = false;
		slot.gpuAuthoritative = true; slot.writtenSequence = m_ownerSequence;
		const OwnerResource *source = ownerResource(m_ownerColorTarget);
		if (source && !source->contentValid) return RENDER_RESULT_FAILED;
		const RenderResult result = m_backend->copyActiveColorTargetToTexture(handle);
		if (result == RENDER_RESULT_OK) slot.contentValid = true;
		return result;
	}
	}
	return RENDER_RESULT_UNSUPPORTED;
}

RenderResult ThreadedRenderDevice::refreshRigidInstancingCapability()
{
	// Only the backend owner calls this, after initialization or replacement.
	// Clear first so an exception cannot retain the old device's capability.
	m_supportsRigidInstancing.store(false, std::memory_order_release);
	bool supported = false;
	const RenderResult result = BackendCall([&] {
		supported = m_backend->supportsRigidInstancing();
		return RENDER_RESULT_OK;
	});
	if (result == RENDER_RESULT_OK)
		m_supportsRigidInstancing.store(supported, std::memory_order_release);
	return result;
}

void ThreadedRenderDevice::publishMetadata(RenderResult result, bool refreshInfo)
{
	RenderBackBufferInfo info;
	RenderTextureFilterCapabilities textureFilterCapabilities;
	bool operational = false;
	if (result == RENDER_RESULT_DEVICE_REMOVED)
	{
		m_ownerDeviceRemoved = true;
		m_supportsRigidInstancing.store(false, std::memory_order_release);
	}
	try { operational = m_backend && m_backend->isOperational() && !m_ownerDeviceRemoved; }
	catch (...) {}
	const RenderResult infoResult = operational && refreshInfo ?
		BackendCall([&] { return m_backend->getBackBufferInfo(&info); }) : RENDER_RESULT_FAILED;
	if (infoResult == RENDER_RESULT_DEVICE_REMOVED) { m_ownerDeviceRemoved = true; operational = false; }
	const RenderResult textureFilterCapabilitiesResult = operational && refreshInfo ?
		BackendCall([&] { return m_backend->getTextureFilterCapabilities(
			&textureFilterCapabilities); }) : RENDER_RESULT_FAILED;
	if (textureFilterCapabilitiesResult == RENDER_RESULT_DEVICE_REMOVED)
	{
		m_ownerDeviceRemoved = true;
		operational = false;
	}
	if (m_ownerDeviceRemoved)
		m_supportsRigidInstancing.store(false, std::memory_order_release);
	std::lock_guard<std::mutex> lock(m_mutex);
	m_operational.store(operational, std::memory_order_release);
	if (refreshInfo || !operational)
	{
		m_infoResult = infoResult;
		if (infoResult == RENDER_RESULT_OK) m_info = info;
		m_textureFilterCapabilitiesResult = textureFilterCapabilitiesResult;
		if (textureFilterCapabilitiesResult == RENDER_RESULT_OK)
			m_textureFilterCapabilities = textureFilterCapabilities;
	}
}

void ThreadedRenderDevice::execute(Packet &packet)
{
	m_ownerDrawStateOffsets[0] = m_ownerDrawStateOffsets[1] = NoDrawState;
	m_ownerDrawMostRecent = 0;
	RenderResult packetResult = packet.failure;
	RenderResult resourceCommandResult = m_pendingResourceFailure;
	if (m_ownerFrameActive)
	{
		m_ownerFrameResult = FirstFailure(m_ownerFrameResult, packet.failure);
		m_ownerOutcome.recordCommandFailure(packet.failure);
	}
	for (const Command &command : packet.commands)
	{
		// Resource lifetime/update operations survive failed frames. State, draws,
		// and GPU copies do not: continuing them could publish corrupt pixels.
		const bool mandatory = command.operation <= OP_UPDATE_BUFFER;
		if (!mandatory && m_ownerFrameResult != RENDER_RESULT_OK)
		{
			if (command.operation == OP_COPY_COLOR)
			{
				resourceCommandResult = FirstFailure(resourceCommandResult,
					m_ownerFrameResult);
				OwnerResource *slot = ownerResource(command.handle);
				if (slot) { slot->contentValid = false; slot->writtenSequence = m_ownerSequence; }
				m_ownerResourceFailure = true;
			}
			continue;
		}
		RenderResult result = RENDER_RESULT_FAILED;
		try { result = executeCommand(packet, command); }
		catch (const std::bad_alloc &) { result = RENDER_RESULT_OUT_OF_MEMORY; }
		catch (...) { result = RENDER_RESULT_FAILED; }
		if (result != RENDER_RESULT_OK)
			traceOwnerFailure(packet, result, OwnerOperationName(command.operation), command.operation, &command);
		packetResult = FirstFailure(packetResult, result);
		if ((command.operation >= OP_CREATE_BUFFER &&
			command.operation <= OP_UPDATE_BUFFER) ||
			command.operation == OP_COPY_COLOR)
			resourceCommandResult = FirstFailure(resourceCommandResult, result);
		if (m_ownerFrameActive)
		{
			m_ownerFrameResult = FirstFailure(m_ownerFrameResult, result);
			m_ownerOutcome.recordCommandFailure(result);
		}
		else m_outsideFailure = FirstFailure(m_outsideFailure, result);
		if (result != RENDER_RESULT_OK && (command.handle.isValid() || command.operation == OP_TARGETS))
		{
			if (m_ownerFrameActive) m_ownerResourceFailure = true;
			else m_outsideResourceFailure = true;
		}
	}
	if (packet.closeFrame && m_ownerFrameOpen)
	{
		const RenderResult result = BackendCall([&] { return m_context->endFrame(); });
		if (result != RENDER_RESULT_OK)
			traceOwnerFailure(packet, result, "end-frame", OP_BEGIN, 0);
		m_ownerFrameOpen = false;
		m_ownerOutcome.recordEndFrame(result);
		m_ownerOutcome.markFrameEnded();
		m_ownerFrameResult = FirstFailure(m_ownerFrameResult, result);
		packetResult = FirstFailure(packetResult, result);
	}
	// Neither capacity splits nor early handoffs end the batch observed by
	// a resource fence. Explicit controls and frame submission end it.
	m_pendingResourceFailure = packet.control == CONTROL_NONE && !packet.finalFrame ?
		resourceCommandResult : RENDER_RESULT_OK;
	RenderResult frameResult = m_ownerFrameActive ? m_ownerFrameResult : packetResult;
	if (packet.control != CONTROL_NONE)
	{
		RenderResult result = RENDER_RESULT_OK;
		switch (packet.control)
		{
		case CONTROL_CAPTURE:
			result = frameResult != RENDER_RESULT_OK ? frameResult : BackendCall([&] { return m_backend->captureBackBuffer(
				packet.reply->pixels.data(), packet.reply->pixels.size(), packet.reply->rowPitch, &packet.reply->format); });
			if (packet.sequence) m_ownerOutcome.recordCapture(result);
			if (result == RENDER_RESULT_DEVICE_REMOVED)
			{
				m_ownerDeviceRemoved = true;
				m_ownerFrameResult = frameResult = RENDER_RESULT_DEVICE_REMOVED;
			}
			break;
		case CONTROL_RESIZE:
			result = BackendCall([&] { return m_backend->resizeWithRecovery(
				packet.reply->width, packet.reply->height,
				&packet.reply->recovered); });
			if (result == RENDER_RESULT_OK && packet.reply->width && packet.reply->height)
			{
				m_ownerDeviceRemoved = false;
				if (packet.reply->recovered)
				{
					for (OwnerResource &slot : m_ownerResources)
					{
						if (!slot.texture)
						{
							slot.contentValid = slot.recoverySourceValid &&
								IsInitializedRange(slot.initializedBytes, 0,
									slot.byteCount);
							if (!slot.contentValid)
								slot.initializedBytes.clear();
						}
						else if (slot.gpuAuthoritative)
							slot.contentValid = false;
					}
				}
			}
			m_context = m_backend->immediateContext();
			if (result == RENDER_RESULT_OK && packet.reply->recovered)
				result = m_context ? refreshRigidInstancingCapability() : RENDER_RESULT_FAILED;
			if (result != RENDER_RESULT_OK)
				m_supportsRigidInstancing.store(false, std::memory_order_release);
			break;
		case CONTROL_RECOVER:
			result = BackendCall([&] { return m_backend->recoverDevice(); });
			m_context = m_backend->immediateContext();
			if (result == RENDER_RESULT_OK && !m_context) result = RENDER_RESULT_FAILED;
			if (result == RENDER_RESULT_OK) result = refreshRigidInstancingCapability();
			else m_supportsRigidInstancing.store(false, std::memory_order_release);
			if (result == RENDER_RESULT_OK)
			{
				m_ownerDeviceRemoved = false;
				for (OwnerResource &slot : m_ownerResources)
				{
					if (!slot.texture)
					{
						slot.contentValid = slot.recoverySourceValid &&
							IsInitializedRange(slot.initializedBytes, 0,
								slot.byteCount);
						if (!slot.contentValid)
						{
							slot.initializedBytes.clear();
						}
					}
					else if (slot.gpuAuthoritative)
					{
						slot.contentValid = false;
					}
				}
				m_drainFailure = m_outsideFailure = m_ownerFrameResult = RENDER_RESULT_OK;
				m_outsideResourceFailure = false;
				m_ownerResourceFailure = false;
				frameResult = packetResult = RENDER_RESULT_OK;
			}
			break;
		case CONTROL_DEBUG_COUNT: result = BackendCall([&] { return m_backend->getDebugValidationErrorCount(&packet.reply->count); }); break;
		case CONTROL_REPORT: result = BackendCall([&] { return m_backend->reportDebugLiveObjects(); }); break;
		case CONTROL_SET_SWAP_INTERVAL:
			result = BackendCall([&] { return m_backend->setSwapInterval(packet.reply->interval); });
			break;
		case CONTROL_GET_SWAP_INTERVAL:
			result = BackendCall([&] { return m_backend->getSwapInterval(&packet.reply->interval); });
			break;
		case CONTROL_SET_GAMMA:
			result = BackendCall([&] { return m_backend->setGamma(
				packet.reply->gamma, packet.reply->brightness,
				packet.reply->contrast, packet.reply->calibrate,
				packet.reply->useLimit); });
			break;
		case CONTROL_GET_GAMMA:
			result = BackendCall([&] { return m_backend->getGamma(
				&packet.reply->gamma, &packet.reply->brightness,
				&packet.reply->contrast, &packet.reply->calibrate,
				&packet.reply->useLimit); });
			break;
		case CONTROL_CONFIGURE_RESOURCE_FAULT:
			result = BackendCall([&] { return m_backend->configureResourceFaultInjection(
				packet.reply->faultPoint, packet.reply->faultFailOnInvocation,
				packet.reply->faultResult); });
			break;
		case CONTROL_GET_RESOURCE_STATISTICS:
			result = BackendCall([&] { return m_backend->getDebugResourceStatistics(
				&packet.reply->statistics); });
			break;
		case CONTROL_ROLLBACK_RESOURCE:
		{
			const GpuHandle logical = packet.reply->handle;
			if (!logical.isValid() || logical.index() >= m_ownerResources.size())
			{
				result = RENDER_RESULT_INVALID_ARGUMENT;
				break;
			}
			OwnerResource &slot = m_ownerResources[logical.index()];
			if (slot.generation != logical.generation())
			{
				result = RENDER_RESULT_INVALID_ARGUMENT;
				break;
			}
			if (slot.backend.isValid() && !m_backend->destroyResource(slot.backend))
			{
				result = RENDER_RESULT_FAILED;
				break;
			}
			slot = OwnerResource();
			if (logical == m_ownerColorTarget || logical == m_ownerDepthTarget)
				m_ownerColorTarget = m_ownerDepthTarget = GpuHandle();
			if (logical == m_ownerVertexBuffer)
			{
				m_ownerVertexBuffer = GpuHandle();
				m_ownerVertexStride = m_ownerVertexOffset = 0;
			}
			if (logical == m_ownerIndexBuffer)
			{
				m_ownerIndexBuffer = GpuHandle();
				m_ownerIndexSize = m_ownerIndexOffset = 0;
			}
			result = RENDER_RESULT_OK;
			break;
		}
		case CONTROL_FENCE:
			// Resource-only packets have no frame-completion record. Keep their
			// failure observable across fences until Begin inherits it or recovery
			// repairs the device; otherwise a second lifecycle fence hides removal.
			result = FirstFailure(m_drainFailure, FirstFailure(frameResult, m_outsideFailure));
			m_drainFailure = RENDER_RESULT_OK;
			break;
		case CONTROL_RESOURCE_FENCE:
			// Report this batch's resource commands independently of the
			// aggregate frame and drain results.
			result = resourceCommandResult;
			break;
		default: break;
		}
		// Capture/debug failures are not failed rendering commands. Preserve the
		// established caller-owned retry policy, while publishing the sync error.
		packet.reply->result = result;
		if (packet.control == CONTROL_RESIZE || packet.control == CONTROL_RECOVER)
			frameResult = FirstFailure(frameResult, result);
	}
	bool presented = false;
	if (packet.finalFrame && packet.present && frameResult == RENDER_RESULT_OK)
	{
		frameResult = BackendCall([&] { return m_backend->present(); });
		if (frameResult != RENDER_RESULT_OK)
			traceOwnerFailure(packet, frameResult, "present", OP_BEGIN, 0);
		m_ownerOutcome.recordPresentation(frameResult);
		presented = frameResult == RENDER_RESULT_OK;
		if (presented) m_ownerOutcome.markPresented();
	}
	if (packet.finalFrame) frameResult = FirstFailure(frameResult, m_ownerOutcome.result());
	if (packet.finalFrame && frameResult != RENDER_RESULT_OK)
	{
		// Later CPU frames may already be queued with these handles. Invalidate
		// the failed producer's GPU results before executing any dependent frame,
		// independently of when the game owner polls completion/cache revisions.
		// A successful CPU upload is already fenced owner state and survives an
		// unrelated draw/end/present failure in the same frame.
		for (OwnerResource &slot : m_ownerResources)
		{
			if (slot.gpuAuthoritative &&
				slot.writtenSequence == packet.sequence)
			{
				slot.contentValid = false;
				slot.initializedBytes.clear();
				m_ownerResourceFailure = true;
			}
		}
	}
	if (packet.control != CONTROL_FENCE)
		m_drainFailure = FirstFailure(m_drainFailure, frameResult);
	publishMetadata(frameResult, packet.control == CONTROL_RESIZE || packet.control == CONTROL_RECOVER);
	std::lock_guard<std::mutex> lock(m_mutex);
	if (packet.finalFrame)
	{
		m_ownerOutcome.markSubmitted();
		m_ownerOutcome.setOperational(m_operational.load(std::memory_order_acquire));
		ThreadedRenderFrameCompletion &completion = m_completions[
			(m_completionRead + m_completionCount) % COMPLETION_CAPACITY];
		completion.sequence = packet.sequence; completion.result = frameResult;
		completion.outcome = m_ownerOutcome;
		completion.resourceFailure = m_ownerResourceFailure;
		completion.presented = presented;
		completion.operational = m_operational.load(std::memory_order_acquire);
		++m_completionCount; --m_reservedCompletions;
		m_completedSequence = packet.sequence; m_completedResult = frameResult;
		++m_metrics.completedFrames;
		if (frameResult != RENDER_RESULT_OK) ++m_metrics.failedFrames;
		m_ownerFrameActive = false;
		// Publish readiness only after the complete record and authoritative state.
		m_completionReadyCount.store(static_cast<unsigned int>(m_completionCount),
			std::memory_order_seq_cst);
	}
	if (packet.reply)
	{
		if (packet.control == CONTROL_NONE) packet.reply->result = frameResult;
		packet.reply->done = true;
	}
}

void ThreadedRenderDevice::run(RenderDeviceParameters parameters)
{
	m_trace.bindOwner();
	RenderResult initial = RENDER_RESULT_FAILED;
#if defined(_WIN64)
	const bool registered = m_options.serial ?
		rts::JobSystem::instance().registerCurrentThread(rts::JOB_OWNER_RENDER) :
		rts::JobSystem::instance().registerParallelRenderThread();
#else
	const bool registered = rts::JobSystem::instance().registerCurrentThread(rts::JOB_OWNER_RENDER);
#endif
	try
	{
		m_backend = registered ? m_factory(m_factoryContext) : 0;
		initial = m_backend ? (m_backend->backend() == RENDER_BACKEND_D3D11 ?
			m_backend->initialize(parameters) : RENDER_RESULT_UNSUPPORTED) :
			(registered ? RENDER_RESULT_OUT_OF_MEMORY : RENDER_RESULT_FAILED);
		if (initial == RENDER_RESULT_OK)
		{
			m_context = m_backend->immediateContext();
			if (!m_context) initial = RENDER_RESULT_FAILED;
			else initial = refreshRigidInstancingCapability();
		}
		publishMetadata(initial, true);
	}
	catch (...) { initial = RENDER_RESULT_FAILED; }
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_initialResult = initial; m_started = true;
		if (initial != RENDER_RESULT_OK)
		{
			m_operational.store(false, std::memory_order_release);
			m_supportsRigidInstancing.store(false, std::memory_order_release);
		}
		m_changed.notify_all();
	}
#if defined(_WIN64)
	rts::frame_timing::Capture ownerCapture(rts::frame_timing::Capture::RenderOwnerStream);
	ownerCapture.beginSession("render_owner");
	const bool ownerCaptureEnabled = ownerCapture.isEnabled();
	// Keep owner-side scopes off the game-thread capture even when owner
	// telemetry is disabled. One binding covers the loop, not each packet.
	rts::frame_timing::BindCapture ownerBinding(ownerCapture);
#endif
	for (;;)
	{
		Packet *packet = 0;
		{
			std::unique_lock<std::mutex> lock(m_mutex);
			m_trace.record(StallTrace::Owner, StallTrace::OwnerWaitBegin, 0, 0,
				static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
				static_cast<unsigned int>(m_pending));
			m_changed.wait(lock, [this] { return m_queueCount || m_stopping; });
			m_trace.record(StallTrace::Owner, StallTrace::OwnerWaitEnd, 0, 0,
				static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
				static_cast<unsigned int>(m_pending));
			if (!m_queueCount && m_stopping) break;
			packet = m_queue[m_queueRead];
			m_queueRead = (m_queueRead + 1) % m_queue.size(); --m_queueCount;
			m_ownerExecuting = true;
			m_trace.record(StallTrace::Owner, StallTrace::Dequeue, packet->sequence, packet->traceId,
				static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
				static_cast<unsigned int>(m_pending), static_cast<unsigned int>(packet->control));
		}
		const Clock::time_point start = Clock::now();
		m_trace.record(StallTrace::Owner, StallTrace::ExecuteBegin, packet->sequence, packet->traceId);
#if defined(_WIN64)
		if (ownerCaptureEnabled && packet->sequence != 0)
		{
			rts::frame_timing::ExecutionPacket timing(ownerCapture, packet->sequence);
			execute(*packet);
			m_trace.record(StallTrace::Owner, StallTrace::ExecuteEnd, packet->sequence, packet->traceId);
			m_trace.record(StallTrace::Owner, StallTrace::TelemetryBegin, packet->sequence, packet->traceId);
		}
		else
#endif
		{
			execute(*packet);
			m_trace.record(StallTrace::Owner, StallTrace::ExecuteEnd, packet->sequence, packet->traceId);
		}
#if defined(_WIN64)
		if (ownerCaptureEnabled && packet->sequence != 0)
			m_trace.record(StallTrace::Owner, StallTrace::TelemetryEnd, packet->sequence, packet->traceId);
#endif
		m_trace.record(StallTrace::Owner, StallTrace::PoolLockBegin, packet->sequence, packet->traceId);
		std::lock_guard<std::mutex> lock(m_mutex);
		m_trace.record(StallTrace::Owner, StallTrace::PoolLockEnd, packet->sequence, packet->traceId,
			static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
			static_cast<unsigned int>(m_pending));
		m_metrics.ownerExecutionNanoseconds += Nanoseconds(Clock::now() - start);
		const uint64_t traceSequence = packet->sequence, tracePacket = packet->traceId;
		m_trace.record(StallTrace::Owner, StallTrace::ResetBegin, traceSequence, tracePacket,
			static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
			static_cast<unsigned int>(m_pending));
		packet->reset();
		m_free.push_back(packet); --m_pending;
		m_ownerExecuting = false;
		m_metrics.pendingPackets = static_cast<unsigned int>(m_pending);
		m_trace.record(StallTrace::Owner, StallTrace::PoolReturn, traceSequence, tracePacket,
			static_cast<unsigned int>(m_queueCount), static_cast<unsigned int>(m_free.size()),
			static_cast<unsigned int>(m_pending));
		m_changed.notify_all();
	}
#if defined(_WIN64)
	ownerCapture.endSession();
#endif
	if (m_backend)
	{
		if (m_ownerFrameOpen && m_context) m_context->endFrame();
		m_backend->shutdown();
		delete m_backend;
		m_backend = 0; m_context = 0;
	}
	if (registered) rts::JobSystem::instance().unregisterCurrentThread(rts::JOB_OWNER_RENDER);
	std::lock_guard<std::mutex> lock(m_mutex);
	m_operational.store(false, std::memory_order_release); m_started = false;
	m_infoResult = RENDER_RESULT_FAILED;
	m_changed.notify_all();
}

static IRenderDevice *MakeD3D11(void *) { return CreateD3D11RenderDevice(); }

IRenderDevice *CreateThreadedRenderDevice(ThreadedRenderBackendFactory factory,
	void *context, const ThreadedRenderOptions &options)
{
	if (!factory || options.maxFramesInFlight < 2 || options.maxFramesInFlight > 3 ||
		!options.maxPacketBytes || !options.maxPacketCommands || !options.resourceCapacity)
		return 0;
	try { return new ThreadedRenderDevice(factory, context, options); }
	catch (...) { return 0; }
}
IRenderDevice *CreateThreadedD3D11RenderDevice(const ThreadedRenderOptions &options)
{ return CreateThreadedRenderDevice(MakeD3D11, 0, options); }
bool IsThreadedRenderDevice(const IRenderDevice *device)
{ return device && device->threadedDevice() != 0; }
RenderResult SubmitThreadedIndexedDraw(IRenderDevice *device, const ThreadedIndexedDraw &draw)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->indexedDraw(draw) : RENDER_RESULT_UNSUPPORTED;
}
RenderResult SubmitThreadedIndexedInstancedDraw(IRenderDevice *device,
	const ThreadedIndexedInstancedDraw &draw)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->indexedInstancedDraw(draw) : RENDER_RESULT_UNSUPPORTED;
}
RenderResult SubmitThreadedRenderFrame(IRenderDevice *device, bool presentFrame)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->submitFrame(presentFrame) : RENDER_RESULT_UNSUPPORTED;
}
uint64_t LastThreadedRenderFrameSequence(const IRenderDevice *device)
{
	const ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->lastSequence() : 0;
}
uint64_t CurrentThreadedRenderFrameSequence(const IRenderDevice *device)
{
	const ThreadedRenderDevice *threaded =
		device ? device->threadedDevice() : 0;
	return threaded ? threaded->currentSequence() : 0;
}
bool PollThreadedRenderCompletion(IRenderDevice *device, ThreadedRenderFrameCompletion *completion)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded && threaded->poll(completion);
}
RenderResult DrainThreadedRenderDevice(IRenderDevice *device)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->drain() : RENDER_RESULT_UNSUPPORTED;
}
RenderResult FenceThreadedRenderResourceMutation(IRenderDevice *device)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->fenceResourceMutation() :
		RENDER_RESULT_UNSUPPORTED;
}
RenderResult RollbackThreadedRenderResource(IRenderDevice *device,
	GpuHandle handle)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->rollbackResource(handle) :
		RENDER_RESULT_UNSUPPORTED;
}
bool GetThreadedRenderMetrics(const IRenderDevice *device, ThreadedRenderMetrics *metrics)
{
	const ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded && threaded->metrics(metrics);
}
RenderResult CancelThreadedRenderFrame(IRenderDevice *device, RenderResult reason)
{
	ThreadedRenderDevice *threaded = device ? device->threadedDevice() : 0;
	return threaded ? threaded->cancelFrame(reason) : RENDER_RESULT_UNSUPPORTED;
}
}
}
