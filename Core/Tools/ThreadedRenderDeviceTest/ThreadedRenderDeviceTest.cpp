#include "Renderer/ThreadedRenderDevice.h"
#if defined(RTS_RENDERER_HAS_D3D11)
#include "Renderer/NativeW3DRenderer.h"
#include "Renderer/NativeW3DResources.h"
#include "Renderer/NativeW3DRenderState.h"
namespace rts { namespace render {
// Reuse the established test-only friend, without exposing device injection in
// the production facade. Sorted product submission calls this same method.
class NativeW3DRecoveryTestAccess
{
public:
	static RenderResult Attach(NativeW3DRenderer &renderer, IRenderDevice *device)
	{
		NativeW3DRenderState *state = NativeW3DRenderState::Create();
		if (!state) return RENDER_RESULT_OUT_OF_MEMORY;
		RenderResult result = state->BindOwner();
		if (result == RENDER_RESULT_OK) result = state->AttachBackend(device, device->immediateContext());
		if (result == RENDER_RESULT_OK) result = renderer.AttachBorrowedState(state);
		state->Release();
		return result;
	}
	static RenderResult SortedSubmit(NativeW3DRenderer &renderer,
		const NativeW3DResources &resources, const LegacyLogicalState &state,
		const NativeDrawPacket &packet, NativeW3DTextureBindingCache &textures,
		NativeW3DSortedBatchBindingCache &bindings, ThreadedSortedDrawBatch *batch = 0)
	{
		return renderer.SubmitInternal(resources, state, packet, true, &textures, &bindings, batch);
	}
};
} }
#endif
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
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace rts::render;
namespace
{
#define CHECK(condition) do { if (!(condition)) { \
	std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
	throw std::runtime_error(#condition); } } while (false)

enum Event
{
	CREATED, INITIALIZED, CONTEXT, BEGIN, BUFFER, TEXTURE, REFRESH, COPY,
	DESTROY_RESOURCE, UPDATE, CLEAR, TARGETS, VIEWPORT, STATE, LAYOUT,
	VERTEX, INDEX, BIND_TEXTURE, TOPOLOGY, DRAW, DRAW_INDEXED, END, PRESENT,
	CAPTURE, INFO, FILTER_CAPS, RESIZE, RECOVER, DEBUG_COUNT, REPORT, SWAP_SET, SWAP_GET,
	GAMMA_SET, GAMMA_GET, FAULT_CONFIG, RESOURCE_STATS, SHUTDOWN, DELETED,
	INSTANCING_CAPS, DRAW_INDEXED_INSTANCED
};

struct IndexedExecution
{
	IndexedExecution() : stride(0), vertexOffset(0), indexOffset(0), count(0), first(0),
		format(RENDER_FORMAT_UNKNOWN), base(0) {}
	LegacyLogicalState state;
	LegacyVertexLayout layout;
	GpuHandle vertex, index;
	unsigned int stride, vertexOffset, indexOffset, count, first;
	RenderFormat format;
	int base;
};
struct TextureBindingExecution { unsigned int stage; GpuHandle texture; };

struct Fixture
{
	Fixture() : busyDraw(false), busyEntered(false), busyRelease(false),
		failEvent(-1), failEventOccurrence(1), failEventSeen(0),
		returnedFailureEvent(-1), returnedFailureSeen(0), returnedFailureOccurrence(2),
		gateEvent(-1), watchedEvent(-1), gateEntered(false), gateReleased(false), gateTimedOut(false),
		wrongThread(false), rigidInstancing(true), instancingCapabilityCalls(0),
		recoverResult(RENDER_RESULT_OK), resizeResult(RENDER_RESULT_OK), resizeReplacesDevice(false),
		failCreate(false), failDraw(false), failEnd(false),
		failPresent(false), failCapture(false), failInitialize(false), failUpdate(false),
		failTopology(false),
		createFailureResult(RENDER_RESULT_OUT_OF_MEMORY), updateFailureResult(RENDER_RESULT_DEVICE_REMOVED),
		factoryCalls(0), draws(0), presents(0), infos(0),
		textureFilterCapabilityCalls(0), reportedMaxAnisotropy(16),
		destroys(0), failEndFrames(0),
		stateValue(0), layoutStride(0), layoutOffset(0), window(0), proxy(0),
		swapIntervalSetCalls(0), swapIntervalGetCalls(0),
		gammaSetCalls(0), gammaGetCalls(0), faultConfigCalls(0),
		resourceStatisticsCalls(0), lastFaultPoint(RENDER_RESOURCE_FAULT_NONE),
		lastFaultInvocation(0), lastFaultResult(RENDER_RESULT_FAILED),
		sentMessages(0), postedMessages(0), reentrantRejected(true)
	{ events.reserve(4096); }
	std::mutex mutex;
	std::condition_variable changed;
	std::thread::id owner;
	// CPU-only benchmark context, inactive in ordinary contract tests.
	bool busyDraw;
	int failEvent;
	unsigned int failEventOccurrence, failEventSeen;
	int returnedFailureEvent;
	unsigned int returnedFailureSeen, returnedFailureOccurrence;
	IndexedExecution currentIndexed;
	std::vector<IndexedExecution> indexedExecutions;
	std::vector<LegacyLogicalState> submittedLayoutStates;
	std::vector<LegacyVertexLayout> submittedLayouts;
	std::vector<unsigned int> submittedLayoutMasks;
	std::vector<bool> submittedLayoutInstanced;
	std::vector<TextureBindingExecution> textureBindings;
	std::atomic<bool> busyEntered, busyRelease;
	int gateEvent, watchedEvent;
	bool gateEntered, gateReleased, gateTimedOut, wrongThread;
	bool rigidInstancing;
	unsigned int instancingCapabilityCalls;
	RenderResult recoverResult, resizeResult;
	bool resizeReplacesDevice;
	std::vector<std::vector<RenderMatrix4> > instancedWorlds;
	std::vector<IndexedExecution> instancedExecutions;
	bool failCreate, failDraw, failEnd, failPresent, failCapture, failInitialize,
		failUpdate, failTopology;
	RenderResult createFailureResult, updateFailureResult;
	unsigned int factoryCalls, draws, presents, infos, textureFilterCapabilityCalls;
	unsigned int reportedMaxAnisotropy, destroys;
	unsigned int failEndFrames;
	float stateValue;
	unsigned int layoutStride, layoutOffset;
	LegacyLogicalState layoutState;
	LegacyVertexLayout layoutValue;
	unsigned int swapIntervalSetCalls, swapIntervalGetCalls;
	unsigned int gammaSetCalls, gammaGetCalls;
	unsigned int faultConfigCalls, resourceStatisticsCalls;
	RenderResourceFaultPoint lastFaultPoint;
	unsigned int lastFaultInvocation;
	RenderResult lastFaultResult;
	RenderTargetBinding targets;
	void *window;
	IRenderDevice *proxy;
	unsigned int sentMessages, postedMessages;
	bool reentrantRejected;
	std::vector<int> events;
	std::vector<unsigned char> bufferBytes, updateBytes, textureBytes, refreshBytes;
	std::vector<RenderPrimitiveTopology> topologies;
	std::vector<GpuHandle> createdHandles, destroyedHandles;

	void event(int event)
	{
		std::unique_lock<std::mutex> lock(mutex);
		wrongThread = wrongThread || owner != std::this_thread::get_id();
		events.push_back(event);
		if (event == watchedEvent) changed.notify_all();
		if (event == failEvent && ++failEventSeen == failEventOccurrence)
			throw std::runtime_error("injected indexed-record component failure");
		if (event == gateEvent && !gateEntered)
		{
			gateEntered = true; changed.notify_all();
			if (!changed.wait_for(lock, std::chrono::seconds(5), [this] { return gateReleased; }))
			{
				gateTimedOut = true;
				CHECK(false);
			}
		}
	}
	RenderResult returnedFailure(int event)
	{
		return event == returnedFailureEvent && ++returnedFailureSeen == returnedFailureOccurrence ?
			RENDER_RESULT_UNSUPPORTED : RENDER_RESULT_OK;
	}
	void waitForGate()
	{
		std::unique_lock<std::mutex> lock(mutex);
		CHECK(changed.wait_for(lock, std::chrono::seconds(5), [this] { return gateEntered; }));
	}
	void release()
	{
		std::lock_guard<std::mutex> lock(mutex);
		gateReleased = true; changed.notify_all();
	}
	void checkGateStillHeld()
	{
		std::lock_guard<std::mutex> lock(mutex);
		CHECK(gateEntered && !gateReleased && !gateTimedOut);
	}
	void waitForEvent(int event, unsigned int count)
	{
		std::unique_lock<std::mutex> lock(mutex);
		watchedEvent = event;
		const bool observed = changed.wait_for(lock, std::chrono::seconds(5), [this, event, count] {
			return static_cast<unsigned int>(std::count(events.begin(), events.end(), event)) >= count;
		});
		watchedEvent = -1;
		CHECK(observed);
	}
	void sendWindowMessage()
	{
#ifdef _WIN32
		if (window) SendMessageW(static_cast<HWND>(window), WM_APP + 1, 0, 0);
#endif
	}
};

struct ReleaseGate
{
	explicit ReleaseGate(Fixture &fixture) : state(fixture) {}
	~ReleaseGate() { state.release(); }
	Fixture &state;
};

class FakeBackend final : public IRenderDevice, public IRenderContext
{
public:
	explicit FakeBackend(Fixture &fixture) : f(fixture), handles(64), operational(false), open(false),
		gammaValue(1.0f), brightnessValue(0.0f), contrastValue(1.0f),
		calibrateValue(false), useLimitValue(true),
		faultPointValue(RENDER_RESOURCE_FAULT_NONE),
		faultFailOnInvocationValue(0), faultResultValue(RENDER_RESULT_FAILED),
		statisticsValue()
	{
		f.owner = std::this_thread::get_id();
		++f.factoryCalls; f.event(CREATED);
		info.width = info.height = 4; info.format = RENDER_FORMAT_B8G8R8A8_UNORM;
		statisticsValue.liveHandles = 11;
		statisticsValue.bufferCount = 3;
		statisticsValue.textureCount = 5;
		statisticsValue.nativeResourceCount = 7;
		statisticsValue.shaderResourceViewCount = 9;
		statisticsValue.renderTargetViewCount = 13;
		statisticsValue.depthStencilViewCount = 15;
		statisticsValue.recoveryShadowBytes = 17;
	}
	~FakeBackend() override { f.event(DELETED); ++f.destroys; }
	RenderBackend backend() const override { return RENDER_BACKEND_D3D11; }
	bool isOperational() const override { return operational; }
	bool supportsRigidInstancing() const override
	{ f.event(INSTANCING_CAPS); ++f.instancingCapabilityCalls; return f.rigidInstancing; }
	RenderResult initialize(const RenderDeviceParameters &parameters) override
	{ f.event(INITIALIZED); f.sendWindowMessage(); swapInterval = parameters.enableVsync ? 1 : 0; operational = !f.failInitialize; return operational ? RENDER_RESULT_OK : RENDER_RESULT_FAILED; }
	void shutdown() override { f.event(SHUTDOWN); f.sendWindowMessage(); operational = false; }
	IRenderContext *immediateContext() override { f.event(CONTEXT); return this; }
	RenderResult createBuffer(const BufferDescriptor &, const void *data, size_t bytes, GpuHandle *out) override
	{
		f.event(BUFFER);
		if (f.failCreate) return f.createFailureResult;
		f.bufferBytes.clear();
		if (bytes) f.bufferBytes.assign(static_cast<const unsigned char *>(data), static_cast<const unsigned char *>(data) + bytes);
		*out = handles.allocate(); f.createdHandles.push_back(*out); return RENDER_RESULT_OK;
	}
	void copyTexture(const TextureDescriptor &descriptor, const TextureSubresourceData *data,
		unsigned int count, std::vector<unsigned char> &output)
	{
		output.clear();
		for (unsigned int i = 0; i < count; ++i)
		{
			const unsigned int mip = i % descriptor.mipCount;
			const size_t height = (std::max)(1u, descriptor.height >> mip);
			const size_t bytes = (std::max)(data[i].slicePitch, data[i].rowPitch * height);
			const unsigned char *begin = static_cast<const unsigned char *>(data[i].data);
			output.insert(output.end(), begin, begin + bytes);
		}
	}
	RenderResult createTexture(const TextureDescriptor &descriptor, const TextureSubresourceData *data,
		unsigned int count, GpuHandle *out) override
	{
		f.event(TEXTURE); copyTexture(descriptor, data, count, f.textureBytes);
		*out = handles.allocate(); f.createdHandles.push_back(*out); return RENDER_RESULT_OK;
	}
	RenderResult refreshTexture(GpuHandle handle, const TextureDescriptor &descriptor,
		const TextureSubresourceData *data, unsigned int count) override
	{
		f.event(REFRESH); CHECK(handles.isLive(handle));
		copyTexture(descriptor, data, count, f.refreshBytes); return RENDER_RESULT_OK;
	}
	RenderResult copyActiveColorTargetToTexture(GpuHandle handle) override
	{ f.event(COPY); CHECK(open && handles.isLive(handle)); return RENDER_RESULT_OK; }
	bool destroyResource(GpuHandle handle) override
	{ f.event(DESTROY_RESOURCE); f.destroyedHandles.push_back(handle); return handles.release(handle); }
	RenderResult recoverDevice() override
	{ f.event(RECOVER); operational = f.recoverResult == RENDER_RESULT_OK; return f.recoverResult; }
	RenderResult resize(unsigned int width, unsigned int height) override
	{
		f.event(RESIZE); f.sendWindowMessage(); CHECK(!open);
		if (width && height) { info.width = width; info.height = height; }
		return RENDER_RESULT_OK;
	}
	RenderResult resizeWithRecovery(unsigned int width, unsigned int height, bool *recovered) override
	{
		CHECK(recovered != 0); *recovered = false;
		const RenderResult result = resize(width, height);
		if (f.resizeResult != RENDER_RESULT_OK) return f.resizeResult;
		*recovered = f.resizeReplacesDevice;
		if (*recovered) operational = true;
		return result;
	}
	RenderResult present() override
	{
		f.event(PRESENT); f.sendWindowMessage(); CHECK(!open);
		if (f.failPresent) return RENDER_RESULT_DEVICE_REMOVED;
		++f.presents; return RENDER_RESULT_OK;
	}
	RenderResult getBackBufferInfo(RenderBackBufferInfo *output) const override
	{ f.event(INFO); ++f.infos; *output = info; return RENDER_RESULT_OK; }
	RenderResult getTextureFilterCapabilities(
		RenderTextureFilterCapabilities *output) const override
	{
		f.event(FILTER_CAPS);
		CHECK(!open && output != 0);
		++f.textureFilterCapabilityCalls;
		output->supportsPoint = true;
		output->supportsLinear = true;
		output->supportsAnisotropic = true;
		output->maxAnisotropy = f.reportedMaxAnisotropy;
		return RENDER_RESULT_OK;
	}
	RenderResult setSwapInterval(unsigned int interval) override
	{
		f.event(SWAP_SET);
		CHECK(!open && interval <= RENDER_SWAP_INTERVAL_MAX);
		++f.swapIntervalSetCalls;
		swapInterval = interval;
		return RENDER_RESULT_OK;
	}
	RenderResult getSwapInterval(unsigned int *interval) const override
	{
		f.event(SWAP_GET);
		CHECK(!open && interval != 0);
		++f.swapIntervalGetCalls;
		*interval = swapInterval;
		return RENDER_RESULT_OK;
	}
	RenderResult setGamma(float gamma, float brightness, float contrast,
		bool calibrate, bool useLimit) override
	{
		f.event(GAMMA_SET);
		CHECK(!open && gamma >= 0.6f && gamma <= 6.0f &&
			brightness >= -0.5f && brightness <= 0.5f &&
			contrast >= 0.5f && contrast <= 2.0f);
		++f.gammaSetCalls;
		gammaValue = gamma; brightnessValue = brightness;
		contrastValue = contrast; calibrateValue = calibrate;
		useLimitValue = useLimit;
		return RENDER_RESULT_OK;
	}
	RenderResult getGamma(float *gamma, float *brightness, float *contrast,
		bool *calibrate, bool *useLimit) const override
	{
		f.event(GAMMA_GET);
		CHECK(!open && gamma != 0 && brightness != 0 && contrast != 0 &&
			calibrate != 0 && useLimit != 0);
		++f.gammaGetCalls;
		*gamma = gammaValue; *brightness = brightnessValue;
		*contrast = contrastValue; *calibrate = calibrateValue;
		*useLimit = useLimitValue;
		return RENDER_RESULT_OK;
	}
	RenderResult configureResourceFaultInjection(
		RenderResourceFaultPoint point, unsigned int failOnInvocation,
		RenderResult result) override
	{
		f.event(FAULT_CONFIG);
		CHECK(!open);
		++f.faultConfigCalls;
		f.lastFaultPoint = point;
		f.lastFaultInvocation = failOnInvocation;
		f.lastFaultResult = result;
		faultPointValue = point;
		faultFailOnInvocationValue = failOnInvocation;
		faultResultValue = result;
		return RENDER_RESULT_OK;
	}
	RenderResult getDebugResourceStatistics(
		RenderResourceStatistics *statistics) const override
	{
		f.event(RESOURCE_STATS);
		CHECK(statistics != 0);
		++f.resourceStatisticsCalls;
		*statistics = statisticsValue;
		return RENDER_RESULT_OK;
	}
	RenderResult captureBackBuffer(void *destination, size_t bytes, size_t rowPitch, RenderFormat *format) override
	{
		f.event(CAPTURE); CHECK(!open && bytes >= rowPitch * info.height);
		if (f.failCapture) return RENDER_RESULT_FAILED;
		std::memset(destination, 77, bytes); *format = info.format; return RENDER_RESULT_OK;
	}
	RenderResult getDebugValidationErrorCount(unsigned int *count) const override
	{ f.event(DEBUG_COUNT); *count = 7; return RENDER_RESULT_OK; }
	RenderResult reportDebugLiveObjects() override { f.event(REPORT); return RENDER_RESULT_OK; }
	RenderResult beginFrame() override { f.event(BEGIN); CHECK(!open); open = true; return RENDER_RESULT_OK; }
	RenderResult updateBuffer(GpuHandle handle, const void *data, size_t bytes, size_t, RenderBufferUpdateMode) override
	{
		f.event(UPDATE); CHECK(open && handles.isLive(handle));
		if (f.failUpdate) return f.updateFailureResult;
		f.updateBytes.assign(static_cast<const unsigned char *>(data), static_cast<const unsigned char *>(data) + bytes);
		return RENDER_RESULT_OK;
	}
	RenderResult clear(const RenderFloat4 &color, float depth, unsigned int stencil) override
	{ return clearTargets(7, color, depth, stencil); }
	RenderResult clearTargets(unsigned int, const RenderFloat4 &, float, unsigned int) override
	{ f.event(CLEAR); CHECK(open); return RENDER_RESULT_OK; }
	RenderResult setRenderTargets(const RenderTargetBinding &binding) override
	{
		f.event(TARGETS); CHECK(open);
		CHECK(!(binding.hasColor && binding.useBackBufferColor));
		CHECK(!(binding.hasDepth && binding.useBackBufferDepth));
		if (binding.hasColor) CHECK(handles.isLive(binding.color.resource));
		if (binding.hasDepth) CHECK(handles.isLive(binding.depth.resource));
		f.targets = binding; return RENDER_RESULT_OK;
	}
	RenderResult setRenderTargets(GpuHandle, GpuHandle) override { throw std::runtime_error("untranslated target overload"); }
	RenderResult setViewport(float, float, float, float, float, float) override
	{ f.event(VIEWPORT); CHECK(open); return RENDER_RESULT_OK; }
	RenderResult setLegacyState(const LegacyLogicalState &state, LegacyVertexFormat, unsigned int) override
	{ f.event(STATE); f.stateValue = state.constants.world.values[0]; return RENDER_RESULT_OK; }
	RenderResult setLegacyStateForLayout(const LegacyLogicalState &state, const LegacyVertexLayout &layout, unsigned int mask) override
	{
		f.event(LAYOUT); f.stateValue = state.constants.world.values[0];
		f.layoutState = state; f.layoutValue = layout;
		f.submittedLayoutStates.push_back(state); f.submittedLayouts.push_back(layout);
		f.submittedLayoutMasks.push_back(mask);
		f.submittedLayoutInstanced.push_back(false);
		f.layoutStride = layout.stride; f.layoutOffset = layout.elements[0].byteOffset; return RENDER_RESULT_OK;
	}
	RenderResult setLegacyStateForInstancedDraw(const LegacyLogicalState &state,
		const LegacyVertexLayout &layout, unsigned int mask) override
	{
		const RenderResult result = setLegacyStateForLayout(state, layout, mask);
		f.submittedLayoutInstanced.back() = true;
		return result;
	}
	RenderResult setVertexBuffer(GpuHandle handle, unsigned int stride, unsigned int offset) override
	{ f.event(VERTEX); CHECK(!handle.isValid() || handles.isLive(handle));
		f.currentIndexed.vertex = handle; f.currentIndexed.stride = stride; f.currentIndexed.vertexOffset = offset;
		return f.returnedFailure(VERTEX); }
	RenderResult setIndexBuffer(GpuHandle handle, RenderFormat format, unsigned int offset) override
	{ f.event(INDEX); CHECK(!handle.isValid() || handles.isLive(handle));
		f.currentIndexed.index = handle; f.currentIndexed.format = format; f.currentIndexed.indexOffset = offset;
		return RENDER_RESULT_OK; }
	RenderResult setTexture(unsigned int stage, GpuHandle handle) override
	{ f.event(BIND_TEXTURE); CHECK(!handle.isValid() || handles.isLive(handle));
		f.textureBindings.push_back({stage, handle}); return RENDER_RESULT_OK; }
	RenderResult setPrimitiveTopology(RenderPrimitiveTopology topology) override
	{
		f.event(TOPOLOGY);
		f.topologies.push_back(topology);
		switch (topology)
		{
		case RENDER_PRIMITIVE_TRIANGLE_LIST:
		case RENDER_PRIMITIVE_TRIANGLE_STRIP:
		case RENDER_PRIMITIVE_LINE_LIST:
		case RENDER_PRIMITIVE_LINE_STRIP:
			return f.failTopology ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
		default:
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
	}
	RenderResult draw(unsigned int, unsigned int) override
	{
		rts::frame_timing::Scope timing(rts::frame_timing::RendererDrawSubmit);
		f.event(DRAW); CHECK(open); ++f.draws;
		if (f.busyDraw)
		{
			f.busyEntered.store(true);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			while (!f.busyRelease.load()) CHECK(std::chrono::steady_clock::now() < deadline);
		}
		return f.failDraw ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
	}
	RenderResult drawIndexed(unsigned int count, unsigned int first, int base) override
	{ f.event(DRAW_INDEXED); CHECK(open);
		f.currentIndexed.state = f.layoutState; f.currentIndexed.layout = f.layoutValue;
		f.currentIndexed.count = count; f.currentIndexed.first = first; f.currentIndexed.base = base;
		f.indexedExecutions.push_back(f.currentIndexed);
		return f.returnedFailure(DRAW_INDEXED); }
	RenderResult drawIndexedInstanced(unsigned int count, unsigned int first,
		int base, const RenderMatrix4 *worlds, unsigned int instanceCount) override
	{
		f.event(DRAW_INDEXED_INSTANCED); CHECK(open && worlds && instanceCount);
		f.currentIndexed.state = f.layoutState; f.currentIndexed.layout = f.layoutValue;
		f.currentIndexed.count = count; f.currentIndexed.first = first; f.currentIndexed.base = base;
		f.instancedExecutions.push_back(f.currentIndexed);
		f.instancedWorlds.emplace_back(worlds, worlds + instanceCount);
		return f.returnedFailure(DRAW_INDEXED_INSTANCED);
	}
	RenderResult endFrame() override
	{
		f.event(END); CHECK(open); open = false;
		if (f.failEndFrames) { --f.failEndFrames; return RENDER_RESULT_FAILED; }
		return f.failEnd ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
	}
private:
	Fixture &f;
	GpuHandleAllocator handles;
	bool operational, open;
	unsigned int swapInterval;
	float gammaValue, brightnessValue, contrastValue;
	bool calibrateValue, useLimitValue;
	RenderResourceFaultPoint faultPointValue;
	unsigned int faultFailOnInvocationValue;
	RenderResult faultResultValue;
	RenderResourceStatistics statisticsValue;
	RenderBackBufferInfo info;
};

IRenderDevice *Factory(void *state) { return new FakeBackend(*static_cast<Fixture *>(state)); }
std::unique_ptr<IRenderDevice> Device(Fixture &fixture, const ThreadedRenderOptions &options = ThreadedRenderOptions())
{
	std::unique_ptr<IRenderDevice> device(CreateThreadedRenderDevice(Factory, &fixture, options));
	CHECK(device.get() != 0 && IsThreadedRenderDevice(device.get()));
	RenderDeviceParameters parameters; parameters.backend = RENDER_BACKEND_D3D11;
	CHECK(device->initialize(parameters) == RENDER_RESULT_OK);
	return device;
}
ThreadedRenderFrameCompletion CompleteAt(const char *source, unsigned int line,
	IRenderDevice *device, RenderResult expected = RENDER_RESULT_OK)
{
	const RenderResult actual = DrainThreadedRenderDevice(device);
	if (actual != expected)
	{
		ThreadedRenderFrameCompletion failedCompletion;
		const bool completed = PollThreadedRenderCompletion(device, &failedCompletion);
		std::fprintf(stderr,
			"DRAIN_DIAGNOSTIC caller=%s:%u expected=%d actual=%d last_sequence=%llu current_sequence=%llu completion_available=%u completion_sequence=%llu completion_result=%d resource_failure=%u presented=%u operational=%u\n",
			source, line, static_cast<int>(expected), static_cast<int>(actual),
			static_cast<unsigned long long>(LastThreadedRenderFrameSequence(device)),
			static_cast<unsigned long long>(CurrentThreadedRenderFrameSequence(device)),
			completed ? 1U : 0U,
			static_cast<unsigned long long>(failedCompletion.sequence),
			static_cast<int>(failedCompletion.result),
			failedCompletion.resourceFailure ? 1U : 0U,
			failedCompletion.presented ? 1U : 0U,
			failedCompletion.operational ? 1U : 0U);
	}
	CHECK(actual == expected);
	ThreadedRenderFrameCompletion completion;
	CHECK(PollThreadedRenderCompletion(device, &completion));
	CHECK(completion.result == expected);
	CHECK(!PollThreadedRenderCompletion(device, &completion));
	return completion;
}
#define Complete(...) CompleteAt(__FILE__, __LINE__, __VA_ARGS__)
void EmptyFrame(IRenderDevice *device, bool visible = true)
{
	IRenderContext *context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device, visible) == RENDER_RESULT_OK);
}

#if defined(_WIN64)
typedef rts::render::detail::RenderPipelineStallTrace PipelineTrace;

struct PipelineTraceEnvironment
{
	PipelineTraceEnvironment()
	{
		for (unsigned int i = 0; i < 4; ++i)
		{
			wchar_t value[MAX_PATH];
			const DWORD length = GetEnvironmentVariableW(names[i], value, MAX_PATH);
			CHECK(length < MAX_PATH);
			previous[i] = length ? value : L"";
			CHECK(SetEnvironmentVariableW(names[i], nullptr));
		}
	}
	~PipelineTraceEnvironment()
	{
		for (unsigned int i = 0; i < 4; ++i)
			SetEnvironmentVariableW(names[i], previous[i].empty() ? nullptr : previous[i].c_str());
	}
	const wchar_t *names[4] = { L"RTS_RENDER_PIPELINE_TRACE_DIR", L"RTS_FRAME_TIMING_DIR",
		L"RTS_RENDER_OWNER_TIMING_DIR", L"RTS_GPU_FRAME_TIMING_DIR" };
	std::wstring previous[4];
};

std::wstring PipelineTestDirectory(const wchar_t *suffix)
{
	wchar_t relative[128], absolute[MAX_PATH], temporary[MAX_PATH];
	const DWORD temporaryLength = GetTempPathW(MAX_PATH, temporary);
	CHECK(temporaryLength && temporaryLength < MAX_PATH);
	CHECK(swprintf_s(relative, L"ThreadedPipelineTrace-%lu-%llu-%ls",
		GetCurrentProcessId(), GetTickCount64(), suffix) >= 0);
	const std::wstring ownedLeaf = std::wstring(temporary) + relative;
	const DWORD length = GetFullPathNameW(ownedLeaf.c_str(), MAX_PATH, absolute, nullptr);
	CHECK(length && length < MAX_PATH && CreateDirectoryW(absolute, nullptr));
	return absolute;
}

std::vector<std::wstring> PipelineOutputs(const std::wstring &directory)
{
	std::vector<std::wstring> outputs;
	WIN32_FIND_DATAW entry;
	HANDLE search = FindFirstFileW((directory + L"\\pipeline-stall-*").c_str(), &entry);
	if (search != INVALID_HANDLE_VALUE)
	{
		do { CHECK(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY); outputs.push_back(directory + L"\\" + entry.cFileName); }
		while (FindNextFileW(search, &entry));
		CHECK(GetLastError() == ERROR_NO_MORE_FILES); FindClose(search);
	}
	return outputs;
}

struct PipelineRow
{
	std::string stream, event;
	unsigned long long ordinal, sequence, packet;
	long long tick;
	unsigned int thread, queued, free, pending, detail;
};

std::vector<PipelineRow> ReadPipelineRows(const std::wstring &directory)
{
	FILE *file = _wfopen((directory + L"\\events.csv").c_str(), L"rt"); CHECK(file);
	char line[512]; CHECK(fgets(line, sizeof(line), file));
	CHECK(strcmp(line, "stream,ordinal,event,qpc,thread_id,sequence,packet_id,queue_count,free_count,pending_count,detail\n") == 0);
	std::vector<PipelineRow> rows;
	while (fgets(line, sizeof(line), file))
	{
		PipelineRow row; char stream[16], event[32];
		CHECK(sscanf(line, "%15[^,],%llu,%31[^,],%lld,%u,%llu,%llu,%u,%u,%u,%u",
			stream, &row.ordinal, event, &row.tick, &row.thread, &row.sequence, &row.packet,
			&row.queued, &row.free, &row.pending, &row.detail) == 11);
		row.stream = stream; row.event = event; rows.push_back(row);
	}
	CHECK(ferror(file) == 0 && fclose(file) == 0);
	return rows;
}

// A reader can briefly hold a freshly closed CSV without FILE_SHARE_DELETE.
// Retry only a sharing violation. A leaked handle still fails the test.
bool DeleteTraceFile(const wchar_t *path)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
	while (!DeleteFileW(path))
	{
		const DWORD error = GetLastError();
		if (error != ERROR_SHARING_VIOLATION || std::chrono::steady_clock::now() >= deadline)
		{
			fprintf(stderr, "Cannot delete trace file %ls (Win32 error %lu)\n", path, error);
			return false;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	return true;
}

void RemovePipelineOutput(const std::wstring &directory)
{
	CHECK(DeleteTraceFile((directory + L"\\events.csv").c_str()));
	CHECK(DeleteTraceFile((directory + L"\\summary.csv").c_str()));
	CHECK(RemoveDirectoryW(directory.c_str()));
}

void PipelineTraceOffCapOwnershipAndExport()
{
	PipelineTraceEnvironment environment;
	std::thread absentOwner;
	PipelineTrace off;
	CHECK(!off.enabled() && off.status() == PipelineTrace::Off);
	off.record(PipelineTrace::Producer, PipelineTrace::Publish, 1, 1);
	CHECK(off.count(PipelineTrace::Producer) == 0 && !off.exportAfterJoin(absentOwner));
	CHECK(SetEnvironmentVariableW(environment.names[0], L"relative-directory"));
	PipelineTrace relative; CHECK(!relative.enabled() && relative.status() == PipelineTrace::InvalidConfiguration);
	const std::wstring directory = PipelineTestDirectory(L"ring");
	CHECK(SetEnvironmentVariableW(environment.names[0], directory.c_str()));
	CHECK(SetEnvironmentVariableW(environment.names[1], directory.c_str()));
	PipelineTrace collision; CHECK(!collision.enabled());
	auto rejectOverlap = [&](const std::wstring &traceDirectory, const std::wstring &timingDirectory)
	{
		CHECK(SetEnvironmentVariableW(environment.names[0], traceDirectory.c_str()));
		CHECK(SetEnvironmentVariableW(environment.names[1], timingDirectory.c_str()));
		PipelineTrace rejected;
		CHECK(!rejected.enabled() && rejected.status() == PipelineTrace::InvalidConfiguration &&
			!rejected.exportAfterJoin(absentOwner) && rejected.outputDirectory()[0] == L'\0');
	};
	if (directory.size() > 3 && directory[1] == L':' && directory[2] == L'\\')
	{
		const std::wstring driveRoot = directory.substr(0, 3);
		rejectOverlap(driveRoot, directory);
		rejectOverlap(directory, driveRoot);
	}
	const std::wstring nested = directory + L"\\nested", sibling = directory + L"\\nested-extra";
	CHECK(CreateDirectoryW(nested.c_str(), nullptr) && CreateDirectoryW(sibling.c_str(), nullptr));
	rejectOverlap(directory, nested);
	rejectOverlap(nested, directory);
	{
		CHECK(SetEnvironmentVariableW(environment.names[0], nested.c_str()));
		CHECK(SetEnvironmentVariableW(environment.names[1], sibling.c_str()));
		PipelineTrace siblings; CHECK(siblings.enabled() && siblings.status() == PipelineTrace::Configured);
		CHECK(PipelineOutputs(nested).empty() && PipelineOutputs(sibling).empty());
	}
	CHECK(RemoveDirectoryW(nested.c_str()) && RemoveDirectoryW(sibling.c_str()));
	CHECK(SetEnvironmentVariableW(environment.names[0], directory.c_str()));
	CHECK(SetEnvironmentVariableW(environment.names[1], nullptr));
	PipelineTrace trace; CHECK(trace.enabled());
	for (unsigned int i = 0; i < PipelineTrace::Capacity + 17U; ++i)
		trace.record(PipelineTrace::Producer, PipelineTrace::Publish, 0, i + 1, 1, 2, 1);
	CHECK(trace.count(PipelineTrace::Producer) == PipelineTrace::Capacity &&
		trace.overwritten(PipelineTrace::Producer) == 17);
	std::atomic<bool> ready(false), release(false);
	std::thread owner([&]
	{
		trace.bindOwner();
		trace.record(PipelineTrace::Owner, PipelineTrace::ExecuteBegin, 0, 9);
		trace.record(PipelineTrace::Producer, PipelineTrace::Publish, 9, 9); // Rejected, never touches the producer ring.
		ready.store(true);
		while (!release.load()) std::this_thread::yield();
		trace.record(PipelineTrace::Owner, PipelineTrace::ExecuteEnd, 0, 9);
	});
	while (!ready.load()) std::this_thread::yield();
	CHECK(!trace.exportAfterJoin(owner) && PipelineOutputs(directory).empty());
	release.store(true); owner.join();
	trace.record(PipelineTrace::Owner, PipelineTrace::PoolReturn, 0, 9); // Wrong owner after join.
	CHECK(trace.rejectedThread(PipelineTrace::Producer) == 1 && trace.rejectedThread(PipelineTrace::Owner) == 1);
	CHECK(trace.exportAfterJoin(owner) && trace.status() == PipelineTrace::ExportSucceeded);
	CHECK(!trace.exportAfterJoin(owner)); // Never overwrites/reexports a finished capture.
	const auto rows = ReadPipelineRows(trace.outputDirectory());
	CHECK(rows.size() == PipelineTrace::Capacity + 2U && rows.front().ordinal == 18 &&
		rows[PipelineTrace::Capacity - 1].ordinal == PipelineTrace::Capacity + 17U);
	for (size_t i = 1; i < PipelineTrace::Capacity; ++i)
		CHECK(rows[i].tick >= rows[i - 1].tick && rows[i].thread == GetCurrentThreadId());
	CHECK(rows.back().tick >= rows[rows.size() - 2].tick && rows.back().thread != GetCurrentThreadId());
	FILE *summary = _wfopen((std::wstring(trace.outputDirectory()) + L"\\summary.csv").c_str(), L"rt"); CHECK(summary);
	char summaryLine[512]; CHECK(fgets(summaryLine, sizeof(summaryLine), summary));
	CHECK(strcmp(summaryLine, "stream,capacity,retained,overwritten,rejected_thread,clock_failures,qpc_frequency,thread_id,serial_policy\n") == 0);
	for (unsigned int stream = 0; stream < 2; ++stream)
	{
		char name[16]; unsigned int capacity = 0, retained = 0, rejected = 0, failures = 0, thread = 0, serial = 0;
		unsigned long long overwritten = 0; long long frequency = 0;
		CHECK(fgets(summaryLine, sizeof(summaryLine), summary));
		CHECK(sscanf(summaryLine, "%15[^,],%u,%u,%llu,%u,%u,%lld,%u,%u", name, &capacity,
			&retained, &overwritten, &rejected, &failures, &frequency, &thread, &serial) == 9);
		CHECK(strcmp(name, stream == 0 ? "producer" : "owner") == 0 && capacity == PipelineTrace::Capacity &&
			retained == (stream == 0 ? PipelineTrace::Capacity : 2U) && overwritten == (stream == 0 ? 17U : 0U) &&
			rejected == 1 && failures == 0 && frequency > 0 && thread != 0 && serial == 0);
	}
	CHECK(!fgets(summaryLine, sizeof(summaryLine), summary) && fclose(summary) == 0);
	RemovePipelineOutput(trace.outputDirectory()); CHECK(RemoveDirectoryW(directory.c_str()));
	const std::wstring missing = PipelineTestDirectory(L"removed");
	CHECK(SetEnvironmentVariableW(environment.names[0], missing.c_str()));
	PipelineTrace failed; CHECK(failed.enabled());
	CHECK(RemoveDirectoryW(missing.c_str()));
	CHECK(!failed.exportAfterJoin(absentOwner) && failed.status() == PipelineTrace::ExportFailed);
	CHECK(GetFileAttributesW(missing.c_str()) == INVALID_FILE_ATTRIBUTES); // Export does not recreate parents.
}

struct PipelineExportFailureIO : PipelineTrace::ExportFileIO
{
	enum Failure { AfterCreate, EventsOpen, EventsWrite, EventsFlush, EventsClose,
		SummaryOpen, SummaryWrite, SummaryFlush, SummaryClose, Publish, None };
	explicit PipelineExportFailureIO(Failure failure) : failure(failure) {}
	bool created() noexcept { return failure != AfterCreate; }
	FILE *open(const wchar_t *path) noexcept
	{
		++opens;
		if ((opens == 1 && failure == EventsOpen) || (opens == 2 && failure == SummaryOpen)) return nullptr;
		return ExportFileIO::open(path);
	}
	bool written(bool ok) noexcept
	{
		++writes;
		return ok && !((writes == 1 && failure == EventsWrite) || (writes == 2 && failure == SummaryWrite));
	}
	bool flush(FILE *file) noexcept
	{
		++flushes;
		const bool ok = ExportFileIO::flush(file);
		return ok && !((flushes == 1 && failure == EventsFlush) || (flushes == 2 && failure == SummaryFlush));
	}
	bool close(FILE *file) noexcept
	{
		++closes;
		const bool ok = ExportFileIO::close(file); // Actually close even when simulating a close error.
		return ok && !((closes == 1 && failure == EventsClose) || (closes == 2 && failure == SummaryClose));
	}
	bool publish(const wchar_t *pending, const wchar_t *final) noexcept
	{
		++publishes;
		if (failure == Publish)
		{
			// Race a preexisting destination against the actual no-overwrite publication.
			CHECK(CreateDirectoryW(final, nullptr));
			const bool ok = ExportFileIO::publish(pending, final);
			CHECK(!ok && GetFileAttributesW(final) != INVALID_FILE_ATTRIBUTES);
			CHECK(RemoveDirectoryW(final));
			return ok;
		}
		return ExportFileIO::publish(pending, final);
	}
	Failure failure;
	unsigned int opens = 0, writes = 0, flushes = 0, closes = 0, publishes = 0;
};

void PipelineTraceStagesFailedExports()
{
	PipelineTraceEnvironment environment;
	std::thread absentOwner;
	for (unsigned int failure = PipelineExportFailureIO::AfterCreate; failure <= PipelineExportFailureIO::None; ++failure)
	{
		wchar_t suffix[32]; CHECK(swprintf_s(suffix, L"export-%u", failure) >= 0);
		const std::wstring directory = PipelineTestDirectory(suffix);
		CHECK(SetEnvironmentVariableW(environment.names[0], directory.c_str()));
		PipelineTrace trace; CHECK(trace.enabled());
		trace.record(PipelineTrace::Producer, PipelineTrace::Publish, 0, 7, 1, 2, 1);
		PipelineExportFailureIO io(static_cast<PipelineExportFailureIO::Failure>(failure));
		const bool success = failure == PipelineExportFailureIO::None;
		CHECK(trace.exportAfterJoin(absentOwner, io) == success);
		CHECK(trace.status() == (success ? PipelineTrace::ExportSucceeded : PipelineTrace::ExportFailed));
		CHECK(!trace.exportAfterJoin(absentOwner, io));
		const std::wstring output = trace.outputDirectory();
		CHECK(output.size() > 8 && (output.substr(output.size() - 8) == L".pending") == !success);
		const auto outputs = PipelineOutputs(directory);
		CHECK(outputs.size() == 1 && outputs[0] == output);
		CHECK(GetFileAttributesW(output.c_str()) & FILE_ATTRIBUTE_DIRECTORY);
		if (!success)
			CHECK(GetFileAttributesW(output.substr(0, output.size() - 8).c_str()) == INVALID_FILE_ATTRIBUTES);
		CHECK(io.closes == io.flushes && io.closes == io.writes);
		CHECK(io.publishes == (failure >= PipelineExportFailureIO::Publish ? 1U : 0U));
		if (success)
		{
			CHECK(io.opens == 2 && io.closes == 2);
			const auto rows = ReadPipelineRows(output);
			CHECK(rows.size() == 1 && rows[0].sequence == 0 && rows[0].packet == 7 && rows[0].queued == 1);
			RemovePipelineOutput(output);
		}
		else
		{
			// Only the two exact owned artifact names may exist in a failed staging directory.
			for (const wchar_t *name : { L"events.csv", L"summary.csv" })
			{
				const std::wstring path = output + L"\\" + name;
				if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) CHECK(DeleteTraceFile(path.c_str()));
			}
			CHECK(RemoveDirectoryW(output.c_str()));
		}
		CHECK(RemoveDirectoryW(directory.c_str()));
	}
}

void PipelineTraceFollowsProductionWaitsAndShutdown()
{
	PipelineTraceEnvironment environment;
	LARGE_INTEGER frequency; CHECK(QueryPerformanceFrequency(&frequency));
	for (unsigned int mode = 0; mode < 4; ++mode)
	{
		const bool enabled = mode != 0, serial = mode >= 2, exportFailure = mode == 3;
		const std::wstring parent = PipelineTestDirectory(serial ? L"serial" : enabled ? L"enabled" : L"off");
		const std::wstring directory = parent + L"\\trace", timing = parent + L"\\timing";
		CHECK(CreateDirectoryW(directory.c_str(), nullptr) && CreateDirectoryW(timing.c_str(), nullptr));
		CHECK(SetEnvironmentVariableW(environment.names[0], enabled ? directory.c_str() : nullptr));
		CHECK(SetEnvironmentVariableW(environment.names[2], timing.c_str()));
		Fixture fixture;
		ThreadedRenderOptions options; options.maxFramesInFlight = 2; options.maxPacketCommands = 2; options.serial = serial;
		auto device = Device(fixture, options);
		BufferDescriptor descriptor; descriptor.byteCount = 4; descriptor.usage = RENDER_USAGE_DEFAULT;
		unsigned int bytes = 7; GpuHandle buffer;
		CHECK(device->createBuffer(descriptor, &bytes, sizeof(bytes), &buffer) == RENDER_RESULT_OK);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK); // Sequence-zero resource packet.
		if (serial)
		{
			EmptyFrame(device.get()); CHECK(Complete(device.get()).presented);
		}
		else
		{
			ReleaseGate release(fixture); fixture.gateEvent = BEGIN;
			EmptyFrame(device.get()); fixture.waitForGate(); EmptyFrame(device.get());
			std::thread unblock([&]
			{
				ThreadedRenderMetrics metrics;
				const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
				do { CHECK(GetThreadedRenderMetrics(device.get(), &metrics)); std::this_thread::yield(); }
				while (!metrics.backpressureWaits && std::chrono::steady_clock::now() < deadline);
				std::this_thread::sleep_for(std::chrono::milliseconds(10)); fixture.release();
			});
			const RenderResult begun = device->immediateContext()->beginFrame(); unblock.join();
			CHECK(begun == RENDER_RESULT_OK && CancelThreadedRenderFrame(device.get()) == RENDER_RESULT_OK);
			CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_FAILED);
		}
		CHECK(PipelineOutputs(directory).empty()); // No trace file/directory creation during any render/wait.
		if (exportFailure) CHECK(RemoveDirectoryW(directory.c_str()));
		device->shutdown(); CHECK(!fixture.wrongThread && fixture.presents == (serial ? 1U : 2U));
		const auto outputs = PipelineOutputs(directory);
		CHECK(outputs.size() == (enabled && !exportFailure ? 1U : 0U));
		if (enabled && !exportFailure)
		{
			const auto rows = ReadPipelineRows(outputs[0]);
			bool zero = false, reply = false, telemetry = false, returned = false, waited = false;
			long long waitBegin = 0; uint64_t telemetryPacket = 0;
			for (const auto &row : rows)
			{
				CHECK(row.tick > 0);
				CHECK((row.stream == "producer") == (row.thread == GetCurrentThreadId()));
				if (row.event == "dequeue") { zero |= row.sequence == 0 && row.packet != 0; CHECK(row.pending <= 2); }
				if (row.event == "reply_wait_begin") reply = true;
				if (row.event == "acquire_wait_begin") { waitBegin = row.tick; CHECK(row.free == 0); }
				if (row.event == "acquire_wait_end") { CHECK(waitBegin && row.tick - waitBegin >= frequency.QuadPart / 200); waited = true; }
				if (row.event == "serial_wait_end") waited = true;
				if (row.event == "telemetry_begin") telemetryPacket = row.packet;
				if (row.event == "telemetry_end") { CHECK(row.packet == telemetryPacket); telemetry = true; }
				if (row.event == "pool_return") { CHECK(row.free > 0 && row.pending <= 2); returned = true; }
			}
			CHECK(zero && reply && telemetry && returned && waited);
			RemovePipelineOutput(outputs[0]);
		}
		// Existing owner timing remains in its own namespace and retains its CSV schema.
		WIN32_FIND_DATAW entry;
		HANDLE search = FindFirstFileW((timing + L"\\render-owner-timing-*.csv").c_str(), &entry);
		CHECK(search != INVALID_HANDLE_VALUE);
		const std::wstring timingFile = timing + L"\\" + entry.cFileName;
		CHECK(!FindNextFileW(search, &entry)); FindClose(search);
		FILE *ownerFile = _wfopen(timingFile.c_str(), L"rt"); CHECK(ownerFile);
		char header[512]; CHECK(fgets(header, sizeof(header), ownerFile));
		CHECK(strcmp(header, "session,mode,sequence_begin,sequence_end,executed_packets,wall_ms,phase,samples,total_ms,avg_ms,p95_upper_ms,p99_upper_ms,max_ms,over_33ms,over_100ms\n") == 0);
		CHECK(fclose(ownerFile) == 0);
		CHECK(DeleteTraceFile(timingFile.c_str()));
		CHECK(RemoveDirectoryW(timing.c_str()) && (exportFailure || RemoveDirectoryW(directory.c_str())) && RemoveDirectoryW(parent.c_str()));
	}
}

void ShadowSnapshotLifetimeAndInvalidation()
{
	ResetTrackedLegacyState();
	CHECK(!LegacyShadowSnapshot().TryAcquire());
	SeedTrackedLegacyPipelineState();
	unsigned long long identity = 0;
	auto refresh = [&]() {
		LegacyShadowSnapshot lease;
		const LegacyLogicalState *state = lease.TryAcquire();
		CHECK(state);
		const auto next = LegacyShadowSnapshot::NonWorldIdentity(*state);
		CHECK(next && next != identity);
		identity = next;
		return *state;
	};
	CHECK(refresh().texturePresenceMask == 0);
	RenderMatrix4 world;
	world.setIdentity();
	world.values[12] = 19.0f;
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
	TrackLegacyVertexProgram(RENDER_LEGACY_VERTEX_FIXED_FUNCTION);
	CHECK(!TrackLegacyTexturePresence(LEGACY_TEXTURE_STAGE_COUNT, true));
	CHECK(!TryTrackNativeShaderBits(~0U, true));
	{
		LegacyShadowSnapshot outer;
		const LegacyLogicalState *held = outer.TryAcquire();
		CHECK(held && LegacyShadowSnapshot::NonWorldIdentity(*held) == identity);
		CHECK(held->constants.world.values[12] == 19.0f);
		const LegacyLogicalState copy = *held;
		CHECK(!LegacyShadowSnapshot::NonWorldIdentity(copy));

		world.values[12] = 37.0f;
		CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
		CHECK(TrackLegacyTexturePresence(2, true));
		CHECK(!LegacyShadowSnapshot().TryAcquire());
		bool valid = false;
		const LegacyLogicalState nested = CaptureTrackedLegacyLogicalState(valid);
		CHECK(valid && nested.constants.world.values[12] == 37.0f && nested.texturePresenceMask == 4);
		CHECK(held->constants.world.values[12] == 19.0f && held->texturePresenceMask == 0);
		MarkLegacyStatePublicationFailure();
		CHECK(LegacyShadowSnapshot::NonWorldIdentity(*held) == identity);
		ResetTrackedLegacyState();
		SeedTrackedLegacyPipelineState();
		CHECK(!LegacyShadowSnapshot().TryAcquire());
		CHECK(held->constants.world.values[12] == 19.0f);
		CHECK(LegacyShadowSnapshot::NonWorldIdentity(*held) == identity);
	}
	MarkLegacyStatePublicationFailure();
	CHECK(!LegacyShadowSnapshot().TryAcquire());
	ResetLegacyStatePublicationFailure();
	CHECK(refresh().constants.world.values[12] == 0.0f);

	// Reacquire after each edit so one dirty field cannot conceal a missed invalidation.
	CHECK(TrackLegacyTexturePresence(1, true));
	CHECK(refresh().texturePresenceMask == 2);
	LegacyTextureStageState stage;
	stage.textureCoordinateIndex = 3;
	CHECK(TrackLegacyTextureStage(1, stage));
	CHECK(refresh().pipeline.textureStages[1].textureCoordinateIndex == 3);
	LegacyLightState light;
	light.enabled = true;
	CHECK(TrackLegacyLight(3, light));
	CHECK(refresh().constants.lights[3].enabled);
	const float values[] = { 2, 3, 4, 5 };
	CHECK(TrackLegacyClipPlane(1, values));
	CHECK(refresh().constants.clipPlanes[1].w == 5);
	CHECK(TrackLegacyVertexShaderConstants(2, values, 1));
	CHECK(refresh().constants.vertexShaderConstants[2].z == 4);
	CHECK(TrackLegacyPixelShaderConstants(3, values, 1));
	CHECK(refresh().constants.pixelShaderConstants[3].y == 3);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, world.values));
	CHECK(refresh().constants.view.values[12] == 37.0f);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_PROJECTION, world.values));
	CHECK(refresh().constants.projection.values[12] == 37.0f);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_TEXTURE1, world.values));
	CHECK(refresh().constants.textureTransforms[1].values[12] == 37.0f);
	LegacyMaterialState material;
	material.specularPower = 7;
	TrackLegacyMaterial(material);
	CHECK(refresh().constants.material.specularPower == 7);
	LegacyVertexMaterialState vertexMaterial;
	vertexMaterial.lightingEnable = true;
	TrackValidatedLegacyVertexMaterial(vertexMaterial);
	CHECK(refresh().pipeline.lightingEnable);
	LegacyFogConstants fog;
	fog.enabled = true;
	TrackLegacyFog(fog);
	CHECK(refresh().constants.fog.enabled);
	TrackLegacyGlobalAmbient(RenderFloat4(1, 2, 3, 4));
	CHECK(refresh().constants.globalAmbient.z == 3);
	TrackLegacyPixelProgram(RENDER_LEGACY_PIXEL_WATER_FLAT);
	CHECK(refresh().pipeline.pixelProgram == RENDER_LEGACY_PIXEL_WATER_FLAT);
	TrackLegacyVertexProgram(RENDER_LEGACY_VERTEX_TREES);
	CHECK(refresh().pipeline.vertexProgram == RENDER_LEGACY_VERTEX_TREES);
	TrackLegacyCullState(false, true);
	CHECK(refresh().pipeline.rasterizer.cullMode == RENDER_CULL_NONE);
	TrackNativeFrontFaceIfValid(false);
	CHECK(!refresh().pipeline.rasterizer.frontCounterClockwise);
	TrackLegacyShaderBits(1);
	CHECK(refresh().pipeline.shaderBits == 1);
	CHECK(TryTrackNativeShaderBits(2, true));
	CHECK(refresh().pipeline.shaderBits == 2);
	LegacyPipelineState pipeline;
	pipeline.depthStencil.stencilPass = RENDER_STENCIL_INCREMENT;
	TrackLegacyPipelineState(pipeline);
	CHECK(refresh().pipeline.depthStencil.stencilPass == RENDER_STENCIL_INCREMENT);
	TrackLegacyShaderBits(~0U);
	CHECK(!LegacyShadowSnapshot().TryAcquire());
	TrackLegacyVertexProgram(RENDER_LEGACY_VERTEX_FIXED_FUNCTION);
	CHECK(refresh().pipeline.depthStencil.stencilPass == RENDER_STENCIL_INCREMENT);
	SeedTrackedLegacyPipelineState();
	CHECK(refresh().pipeline.depthStencil.stencilPass == RENDER_STENCIL_KEEP);
	ResetTrackedLegacyState();
}

void RenderOwnerDiagnosticsFollowActualPacketExecution()
{
	CHECK(SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", NULL));
	char relative[96], absolute[MAX_PATH];
	_snprintf(relative, sizeof(relative), "ThreadedRenderTiming-%lu-%lu", GetCurrentProcessId(), GetTickCount());
	const DWORD length = GetFullPathNameA(relative, sizeof(absolute), absolute, NULL);
	CHECK(length && length < sizeof(absolute) && CreateDirectoryA(absolute, NULL));
	for (unsigned int enabled = 0; enabled != 2; ++enabled)
	{
		const std::string directory = std::string(absolute) + (enabled ? "\\enabled" : "\\disabled");
		CHECK(CreateDirectoryA(directory.c_str(), NULL));
		CHECK(SetEnvironmentVariableA("RTS_RENDER_OWNER_TIMING_DIR", enabled ? directory.c_str() : NULL));
		Fixture fixture;
		ThreadedRenderOptions options; options.maxPacketCommands = 2;
		auto device = Device(fixture, options);
		IRenderContext *context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		for (unsigned int draw = 0; draw != 6; ++draw)
			CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
		CHECK(Complete(device.get()).presented);
		fixture.failDraw = true;
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		for (unsigned int draw = 0; draw != 3; ++draw)
			CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(Complete(device.get(), RENDER_RESULT_FAILED).outcome.hasCommandFailure());
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(CancelThreadedRenderFrame(device.get(), RENDER_RESULT_FAILED) == RENDER_RESULT_OK);
		CHECK(Complete(device.get(), RENDER_RESULT_FAILED).outcome.hasCommandFailure());
		ThreadedRenderMetrics metrics;
		CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && metrics.completedFrames == 3);
		device->shutdown();
		CHECK(!fixture.wrongThread && fixture.draws == 7);
		WIN32_FIND_DATAA entry;
		HANDLE search = FindFirstFileA((directory + "\\frame-timing-*.csv").c_str(), &entry);
		CHECK(search == INVALID_HANDLE_VALUE); // Main receipt namespace remains untouched.
		search = FindFirstFileA((directory + "\\render-owner-timing-*.csv").c_str(), &entry);
		if (!enabled)
			CHECK(search == INVALID_HANDLE_VALUE);
		else
		{
			CHECK(search != INVALID_HANDLE_VALUE);
			const std::string path = directory + "\\" + entry.cFileName;
			CHECK(!FindNextFileA(search, &entry)); FindClose(search);
			FILE *file = fopen(path.c_str(), "rb"); CHECK(file != NULL);
			char line[1024]; CHECK(fgets(line, sizeof(line), file));
			CHECK(strstr(line, "session,mode,sequence_begin,sequence_end,executed_packets,") == line);
			unsigned int rows = 0;
			while (fgets(line, sizeof(line), file))
			{
				unsigned int session = 0, samples = 0;
				unsigned __int64 first = 0, last = 0, packets = 0;
				char mode[32], phase[32]; double wall = 0;
				CHECK(sscanf(line, "%u,%31[^,],%llu,%llu,%llu,%lf,%31[^,],%u",
					&session, mode, &first, &last, &packets, &wall, phase, &samples) == 8);
				CHECK(strcmp(mode, "render_owner") == 0 && first == 1 && last == 3 && packets > metrics.completedFrames);
				if (strcmp(phase, "execution_packet") == 0) CHECK(samples == packets);
				else CHECK(strcmp(phase, "renderer_draw_submit") == 0 && samples == fixture.draws);
				++rows;
			}
			CHECK(rows == 2); fclose(file); CHECK(DeleteFileA(path.c_str()));
		}
		CHECK(RemoveDirectoryA(directory.c_str()));
	}
	CHECK(SetEnvironmentVariableA("RTS_RENDER_OWNER_TIMING_DIR", NULL));
	CHECK(RemoveDirectoryA(absolute));
}
#endif

void ProducerTextureBindingCachePreservesOrderedInvalidation()
{
	Fixture f;
	auto device = Device(f);
	TextureDescriptor descriptor;
	descriptor.width = descriptor.height = 1;
	descriptor.format = RENDER_FORMAT_B8G8R8A8_UNORM;
	descriptor.usage = RENDER_USAGE_DEFAULT;
	descriptor.binding = RENDER_TEXTURE_SHADER_RESOURCE |
		RENDER_TEXTURE_RENDER_TARGET;
	unsigned int pixel = 0xffffffffU;
	TextureSubresourceData data;
	data.data = &pixel; data.rowPitch = data.slicePitch = sizeof(pixel);
	GpuHandle first, second;
	CHECK(device->createTexture(descriptor, &data, 1, &first) == RENDER_RESULT_OK);
	CHECK(device->createTexture(descriptor, &data, 1, &second) == RENDER_RESULT_OK);
	IRenderContext *context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, first) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, first) == RENDER_RESULT_OK);
	CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, first) == RENDER_RESULT_OK);
	CHECK(context->setTexture(1, second) == RENDER_RESULT_OK);
	CHECK(context->setTexture(1, second) == RENDER_RESULT_OK);
	CHECK(context->setRenderTargets(first, GpuHandle()) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, first) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, first) == RENDER_RESULT_OK);
	CHECK(context->setRenderTargets(GpuHandle(), GpuHandle()) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, first) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, first) == RENDER_RESULT_OK);
	CHECK(device->copyActiveColorTargetToTexture(second) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, first) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, first) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
	CHECK(Complete(device.get()).presented);
	CHECK(std::count(f.events.begin(), f.events.end(), BIND_TEXTURE) == 6);

	CHECK(context->setTexture(0, first) == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, first) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, first) == RENDER_RESULT_OK);
	CHECK(device->refreshTexture(first, descriptor, &data, 1) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, first) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, first) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
	CHECK(Complete(device.get()).presented);
	CHECK(std::count(f.events.begin(), f.events.end(), BIND_TEXTURE) == 8);
	CHECK(device->destroyResource(second));
	CHECK(context->setTexture(1, second) == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
}

void ProducerTopologyCachePreservesAdmissionAndFailure()
{
	// RenderPrimitiveTopology has no fixed underlying type and values 0..3.
	// An out-of-range enum cannot be passed portably through this public API;
	// invalid raw encodings are verified by production owner-switch source review.
	for (unsigned int serial = 0; serial != 2; ++serial)
	{
		Fixture f;
		ThreadedRenderOptions options;
		options.serial = serial != 0;
		options.maxPacketCommands = 2;
		auto device = Device(f, options);
		IRenderContext *context = device->immediateContext();

		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST) ==
			RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST) ==
			RENDER_RESULT_OK);
		CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST) ==
			RENDER_RESULT_OK);

		RenderResult offOwner = RENDER_RESULT_OK;
		std::thread rejectedProducer([&]
		{
			offOwner = context->setPrimitiveTopology(
				RENDER_PRIMITIVE_TRIANGLE_LIST);
		});
		rejectedProducer.join();
		CHECK(offOwner == RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST) ==
			RENDER_RESULT_OK);

		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_LIST) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_LIST) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented);
		CHECK(f.topologies.size() == 4 &&
			f.topologies[0] == RENDER_PRIMITIVE_TRIANGLE_LIST &&
			f.topologies[1] == RENDER_PRIMITIVE_TRIANGLE_STRIP &&
			f.topologies[2] == RENDER_PRIMITIVE_LINE_LIST &&
			f.topologies[3] == RENDER_PRIMITIVE_LINE_STRIP);

		// A new logical frame must enqueue its first topology even when it
		// matches the last value from the preceding frame.
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented);
		CHECK(f.topologies.size() == 5 &&
			f.topologies[4] == RENDER_PRIMITIVE_LINE_STRIP);

		// A control fence breaks producer knowledge even though the owner keeps
		// the same frame and topology open across the control.
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->setRenderTargets(GpuHandle(), GpuHandle()) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented);
		CHECK(f.topologies.size() == 8 &&
			f.topologies[5] == RENDER_PRIMITIVE_LINE_STRIP &&
			f.topologies[6] == RENDER_PRIMITIVE_LINE_STRIP &&
			f.topologies[7] == RENDER_PRIMITIVE_LINE_STRIP);

		// An ended-frame call cannot use the last producer value as a hit. Its
		// synchronous rejection remains attached to the submitted frame.
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_LIST) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_LIST) ==
			RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_LIST) ==
			RENDER_RESULT_INVALID_ARGUMENT);
		const RenderResult endedSubmit = SubmitThreadedRenderFrame(
			device.get(), false);
		CHECK(endedSubmit == (options.serial ? RENDER_RESULT_INVALID_ARGUMENT :
			RENDER_RESULT_OK));
		CHECK(Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT).result ==
			RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(f.topologies.size() == 8);

		// An out-of-frame attempt also rejects; the next frame starts clean.
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_LIST) ==
			RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_LIST) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_LIST) ==
			RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented);
		CHECK(f.topologies.size() == 9 &&
			f.topologies[8] == RENDER_PRIMITIVE_LINE_LIST);

		// A backend-side failure remains observable after a repeated setter, and
		// a later frame can submit and complete the same topology successfully.
		f.failTopology = true;
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		const RenderResult failedSubmit = SubmitThreadedRenderFrame(
			device.get(), false);
		CHECK(failedSubmit == (options.serial ? RENDER_RESULT_FAILED :
			RENDER_RESULT_OK));
		CHECK(Complete(device.get(), RENDER_RESULT_FAILED).result ==
			RENDER_RESULT_FAILED);
		CHECK(f.topologies.size() == 10 &&
			f.topologies[9] == RENDER_PRIMITIVE_LINE_STRIP);

		f.failTopology = false;
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_STRIP) ==
			RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented);
		CHECK(f.topologies.size() == 11 &&
			f.topologies[10] == RENDER_PRIMITIVE_LINE_STRIP);
	}
}

ThreadedIndexedDraw IndexedRecord(IRenderDevice *device, RenderUsage usage = RENDER_USAGE_IMMUTABLE,
	RenderUsage indexUsage = RENDER_USAGE_IMMUTABLE)
{
	ThreadedIndexedDraw draw;
	const float vertices[12] = {};
	const unsigned short indices[3] = {0, 1, 2};
	BufferDescriptor vertex; vertex.byteCount = sizeof(vertices); vertex.binding = RENDER_BUFFER_VERTEX;
	vertex.usage = usage;
	BufferDescriptor index; index.byteCount = sizeof(indices); index.binding = RENDER_BUFFER_INDEX;
	index.usage = indexUsage;
	CHECK(device->createBuffer(vertex, vertices, sizeof(vertices), &draw.vertexBuffer) == RENDER_RESULT_OK);
	CHECK(device->createBuffer(index, indices, sizeof(indices), &draw.indexBuffer) == RENDER_RESULT_OK);
	draw.vertexStride = 16; draw.layout.stride = 16; draw.layout.elementCount = 2;
	draw.layout.elements[0].byteOffset = 0; draw.layout.elements[1].byteOffset = 12;
	draw.indexCount = 3;
	draw.state.constants.world.values[0] = 23.0f;
	return draw;
}

ThreadedIndexedInstancedDraw InstancedRecord(IRenderDevice *device,
	RenderUsage usage = RENDER_USAGE_IMMUTABLE)
{
	ThreadedIndexedInstancedDraw draw;
	// Instanced DISCARD coverage explicitly needs both buffers mutable.
	draw.shared = IndexedRecord(device, usage, usage);
	draw.instanceCount = 2;
	draw.worlds[0].values[0] = 31.0f;
	draw.worlds[1].values[0] = 47.0f;
	return draw;
}

void InstancedAndOrdinaryStateRoute()
{
	for (unsigned int serial = 0; serial != 2; ++serial)
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		auto device = Device(f, options); auto draw = InstancedRecord(device.get());
		draw.shared.layout.elements[1].semantic = RENDER_VERTEX_SEMANTIC_DIFFUSE;
		draw.shared.layout.elements[1].format = RENDER_VERTEX_DATA_COLOR_BGRA8;
		TextureDescriptor texture; texture.width = texture.height = 1;
		texture.format = RENDER_FORMAT_R8G8B8A8_UNORM;
		unsigned int pixel = 0xffffffffU; TextureSubresourceData data;
		data.data = &pixel; data.rowPitch = data.slicePitch = sizeof(pixel);
		CHECK(device->createTexture(texture, &data, 1, &draw.shared.textures[0]) == RENDER_RESULT_OK);
		draw.shared.texturePresenceMask = 1;
		const ThreadedIndexedDraw expected = draw.shared;
		ThreadedIndexedDraw ordinary = expected;
		CHECK(device->createTexture(texture, &data, 1, &ordinary.textures[0]) == RENDER_RESULT_OK);
		// Force real bindings on the second draw instead of proving an empty
		// cached binding sequence. Both records still use the same layout/mask.
		ordinary.topology = RENDER_PRIMITIVE_LINE_STRIP;
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		f.events.clear(); auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), ordinary) == RENDER_RESULT_OK);
		// The record owns its state/layout/mask even if the caller changes them.
		draw.shared.state.constants.world.values[0] = -91;
		draw.shared.layout.elements[0].byteOffset = 9;
		draw.shared.texturePresenceMask = 0;
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented && !f.wrongThread);
		CHECK(f.submittedLayoutInstanced == std::vector<bool>({true, false}));
		CHECK(f.submittedLayouts.size() == 2 && f.submittedLayoutStates.size() == 2 &&
			f.submittedLayoutMasks == std::vector<unsigned int>({1, 1}));
		for (unsigned int n = 0; n != 2; ++n)
		{
			const auto &actual = f.submittedLayouts[n];
			CHECK(actual.stride == expected.layout.stride &&
				actual.elementCount == expected.layout.elementCount &&
				actual.preTransformed == expected.layout.preTransformed);
			for (unsigned int i = 0; i != actual.elementCount; ++i)
				CHECK(actual.elements[i].semantic == expected.layout.elements[i].semantic &&
					actual.elements[i].semanticIndex == expected.layout.elements[i].semanticIndex &&
					actual.elements[i].format == expected.layout.elements[i].format &&
					actual.elements[i].byteOffset == expected.layout.elements[i].byteOffset);
			CHECK(f.submittedLayoutStates[n].constants.world.values[0] ==
				expected.state.constants.world.values[0]);
		}
		// Segment at each draw boundary, not at LAYOUT: an early binding before
		// the second setter must remain in that second draw's slice and fail.
		std::vector<int> segment;
		unsigned int completed = 0;
		for (const int event : f.events)
		{
			if (event != LAYOUT && event != VERTEX && event != BIND_TEXTURE &&
				event != TOPOLOGY && event != INDEX && event != DRAW_INDEXED &&
				event != DRAW_INDEXED_INSTANCED) continue;
			// Several adjacent texture stages form one required binding group.
			if (event != BIND_TEXTURE || segment.empty() || segment.back() != BIND_TEXTURE)
				segment.push_back(event);
			if (event != DRAW_INDEXED && event != DRAW_INDEXED_INSTANCED) continue;
			CHECK(completed < 2);
			const int expectedDraw = completed == 0 ? DRAW_INDEXED_INSTANCED : DRAW_INDEXED;
			CHECK(segment == std::vector<int>({LAYOUT, VERTEX, BIND_TEXTURE,
				TOPOLOGY, INDEX, expectedDraw}));
			segment.clear(); ++completed;
		}
		CHECK(completed == 2 && segment.empty());
		CHECK(f.instancedExecutions.size() == 1 && f.indexedExecutions.size() == 1);
	}
}

void OwnedInstancedDrawPoisonAndFifo()
{
	for (unsigned int serial = 0; serial != 2; ++serial)
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		options.maxPacketBytes = sizeof(ThreadedIndexedInstancedDraw);
		options.maxPacketCommands = 1;
		auto device = Device(f, options); auto draw = InstancedRecord(device.get(), RENDER_USAGE_DYNAMIC);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		CHECK(device->supportsRigidInstancing() && device->supportsRigidInstancing());
		CHECK(f.instancingCapabilityCalls == 1 && !f.wrongThread);
		const auto shared = draw.shared;
		f.events.clear(); auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), draw) == RENDER_RESULT_OK);
		const float bytes[12] = {};
		CHECK(context->updateBuffer(shared.vertexBuffer, bytes, sizeof(bytes), 0) == RENDER_RESULT_OK);
		draw.worlds[0].values[0] = 61.0f;
		CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), shared) == RENDER_RESULT_OK);
		CHECK(device->destroyResource(shared.vertexBuffer));
		CHECK(device->destroyResource(shared.indexBuffer));
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented && !f.wrongThread);
		CHECK(f.instancedExecutions.size() == 2 && f.indexedExecutions.size() == 1);
		CHECK(f.instancedWorlds[0][0].values[0] == 31.0f && f.instancedWorlds[1][0].values[0] == 61.0f);
		const auto first = std::find(f.events.begin(), f.events.end(), DRAW_INDEXED_INSTANCED);
		const auto update = std::find(f.events.begin(), f.events.end(), UPDATE);
		const auto second = std::find(first + 1, f.events.end(), DRAW_INDEXED_INSTANCED);
		const auto ordinary = std::find(f.events.begin(), f.events.end(), DRAW_INDEXED);
		const auto destroy = std::find(f.events.begin(), f.events.end(), DESTROY_RESOURCE);
		CHECK(first < update && update < second && second < ordinary && ordinary < destroy);
	}
	// Delay owner execution until all caller storage has been overwritten.
	Fixture f; auto device = Device(f); auto draw = InstancedRecord(device.get());
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	ReleaseGate release(f); f.gateEvent = BEGIN; f.events.clear();
	auto context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), draw) == RENDER_RESULT_OK);
	// The raw context seam owns its matrix payload too.
	CHECK(context->drawIndexedInstanced(3, 0, 0, draw.worlds, draw.instanceCount) == RENDER_RESULT_OK);
	draw.shared.state.constants.world.values[0] = 99.0f;
	draw.shared.layout.stride = 99; draw.instanceCount = 0;
	for (unsigned int i = 0; i < RENDER_RIGID_INSTANCE_MAX; ++i) draw.worlds[i].values[0] = 99.0f;
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	f.waitForGate(); f.release();
	CHECK(!Complete(device.get()).presented && !f.wrongThread);
	CHECK(f.instancedExecutions.size() == 2 && f.indexedExecutions.empty());
	CHECK(f.instancedExecutions[0].state.constants.world.values[0] == 23.0f);
	CHECK(f.instancedExecutions[0].layout.stride == 16);
	for (unsigned int i = 0; i != 2; ++i)
		CHECK(f.instancedWorlds[i].size() == 2 && f.instancedWorlds[i][0].values[0] == 31.0f &&
			f.instancedWorlds[i][1].values[0] == 47.0f);
}

void InstancingCapabilityReplacementBoundaries()
{
	Fixture f; auto device = Device(f);
	CHECK(device->supportsRigidInstancing() && f.instancingCapabilityCalls == 1);
	f.rigidInstancing = false;
	CHECK(device->recoverDevice() == RENDER_RESULT_OK);
	CHECK(!device->supportsRigidInstancing() && f.instancingCapabilityCalls == 2);
	// Ordinary resize preserves the current generation and performs no query.
	bool recovered = true;
	f.rigidInstancing = true;
	CHECK(device->resizeWithRecovery(8, 8, &recovered) == RENDER_RESULT_OK && !recovered);
	CHECK(!device->supportsRigidInstancing() && f.instancingCapabilityCalls == 2);
	f.resizeReplacesDevice = true;
	CHECK(device->resizeWithRecovery(8, 8, &recovered) == RENDER_RESULT_OK && recovered);
	CHECK(device->supportsRigidInstancing() && f.instancingCapabilityCalls == 3);
	f.rigidInstancing = false;
	CHECK(device->resizeWithRecovery(8, 8, &recovered) == RENDER_RESULT_OK && recovered);
	CHECK(!device->supportsRigidInstancing() && f.instancingCapabilityCalls == 4);
	f.rigidInstancing = true;
	CHECK(device->recoverDevice() == RENDER_RESULT_OK);
	CHECK(device->supportsRigidInstancing() && f.instancingCapabilityCalls == 5);
	f.recoverResult = RENDER_RESULT_FAILED;
	CHECK(device->recoverDevice() == RENDER_RESULT_FAILED);
	CHECK(!device->supportsRigidInstancing() && f.instancingCapabilityCalls == 5);
	f.recoverResult = RENDER_RESULT_OK;
	CHECK(device->recoverDevice() == RENDER_RESULT_OK);
	CHECK(device->supportsRigidInstancing() && f.instancingCapabilityCalls == 6);
	f.resizeResult = RENDER_RESULT_DEVICE_REMOVED;
	CHECK(device->resizeWithRecovery(8, 8, &recovered) == RENDER_RESULT_DEVICE_REMOVED);
	CHECK(!device->supportsRigidInstancing() && f.instancingCapabilityCalls == 6);
	f.resizeResult = RENDER_RESULT_OK;
	CHECK(device->recoverDevice() == RENDER_RESULT_OK);
	CHECK(device->supportsRigidInstancing() && f.instancingCapabilityCalls == 7);
	// Asynchronous device removal also disables capture before recovery.
	f.failPresent = true;
	EmptyFrame(device.get());
	CHECK(!Complete(device.get(), RENDER_RESULT_DEVICE_REMOVED).operational);
	CHECK(!device->supportsRigidInstancing() && f.instancingCapabilityCalls == 7);
	f.failPresent = false; f.rigidInstancing = false;
	CHECK(device->recoverDevice() == RENDER_RESULT_OK);
	CHECK(!device->supportsRigidInstancing() && f.instancingCapabilityCalls == 8 && !f.wrongThread);
}

void OwnedInstancedDrawComponentFailures()
{
	const int components[] = { LAYOUT, VERTEX, BIND_TEXTURE, TOPOLOGY, INDEX, DRAW_INDEXED_INSTANCED };
	for (unsigned int serial = 0; serial != 2; ++serial)
	for (unsigned int component = 0; component < sizeof(components) / sizeof(components[0]); ++component)
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		options.maxPacketCommands = 1;
		auto device = Device(f, options); auto draw = InstancedRecord(device.get());
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		f.failEvent = components[component]; f.events.clear();
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(device->destroyResource(draw.shared.vertexBuffer));
		CHECK(device->destroyResource(draw.shared.indexBuffer));
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == (options.serial ? RENDER_RESULT_FAILED : RENDER_RESULT_OK));
		const auto completion = Complete(device.get(), RENDER_RESULT_FAILED);
		CHECK(completion.outcome.hasCommandFailure() && !completion.presented && !f.wrongThread);
		CHECK(completion.resourceFailure == (components[component] == VERTEX || components[component] == INDEX));
		CHECK(std::count(f.events.begin(), f.events.end(), DRAW_INDEXED) == 0);
		CHECK(std::count(f.events.begin(), f.events.end(), DRAW_INDEXED_INSTANCED) == (components[component] == DRAW_INDEXED_INSTANCED ? 1 : 0));
		CHECK(std::count(f.events.begin(), f.events.end(), DESTROY_RESOURCE) == 2);
		CHECK(std::count(f.events.begin(), f.events.end(), END) == 1);
		CHECK(std::count(f.events.begin(), f.events.end(), PRESENT) == 0);
	}
}

void OwnedInstancedSingletonRejectedBeforeAdmission()
{
	for (unsigned int direct = 0; direct != 2; ++direct)
	{
		Fixture f; auto device = Device(f); auto draw = InstancedRecord(device.get());
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		draw.instanceCount = 1;
		ThreadedRenderMetrics before, rejected, canceled;
		CHECK(GetThreadedRenderMetrics(device.get(), &before));
		const uint64_t lastSequence = LastThreadedRenderFrameSequence(device.get());
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		const RenderResult result = direct ?
			context->drawIndexedInstanced(3, 0, 0, draw.worlds, draw.instanceCount) :
			SubmitThreadedIndexedInstancedDraw(device.get(), draw);
		CHECK(result == RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(GetThreadedRenderMetrics(device.get(), &rejected));
		CHECK(rejected.submittedFrames == before.submittedFrames &&
			rejected.completedFrames == before.completedFrames && rejected.failedFrames == before.failedFrames);
		CHECK(LastThreadedRenderFrameSequence(device.get()) == lastSequence);
		ThreadedRenderFrameCompletion completion;
		CHECK(!PollThreadedRenderCompletion(device.get(), &completion));
		CHECK(f.instancedExecutions.empty() && f.indexedExecutions.empty());
		// Invalid arguments keep the existing recording failure latch. Only this
		// explicit cancellation emits a completion, never a failed admitted draw.
		CHECK(CancelThreadedRenderFrame(device.get(), RENDER_RESULT_INVALID_ARGUMENT) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT).presented);
		CHECK(GetThreadedRenderMetrics(device.get(), &canceled));
		CHECK(canceled.submittedFrames == before.submittedFrames + 1 &&
			canceled.completedFrames == before.completedFrames + 1 && canceled.failedFrames == before.failedFrames + 1);
		CHECK(f.instancedExecutions.empty() && f.indexedExecutions.empty());
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw.shared) == RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented);
		CHECK(f.instancedExecutions.empty() && f.indexedExecutions.size() == 1 && !f.wrongThread);
	}
}

void OwnedInstancedDrawAdmissionAndFailure()
{
	Fixture f; auto device = Device(f); auto draw = InstancedRecord(device.get(), RENDER_USAGE_DYNAMIC);
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedInstancedDraw(0, draw) == RENDER_RESULT_UNSUPPORTED);
	auto context = device->immediateContext();
	for (unsigned int bad = 0; bad < 8; ++bad)
	{
		auto invalid = draw;
		if (bad == 0) invalid.instanceCount = 0;
		if (bad == 1) invalid.instanceCount = RENDER_RIGID_INSTANCE_MAX + 1;
		if (bad == 2) invalid.shared.vertexBuffer = GpuHandle(draw.shared.vertexBuffer.index(), draw.shared.vertexBuffer.generation() + 1);
		if (bad == 3) invalid.shared.indexCount = 4;
		if (bad == 4) invalid.shared.bindIndexBuffer = false;
		if (bad == 5) invalid.shared.layout.stride = 20;
		if (bad == 6) invalid.shared.texturePresenceMask = 1;
		// The untextured 16-byte position/color shortcut is ordinary-only.
		if (bad == 7) invalid.shared.useVertexFormat = true;
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), invalid) == RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(CancelThreadedRenderFrame(device.get(), RENDER_RESULT_INVALID_ARGUMENT) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT).presented);
	}
	CHECK(std::count(f.events.begin(), f.events.end(), STATE) == 0 && f.submittedLayouts.empty());
	CHECK(f.instancedExecutions.empty() && f.indexedExecutions.empty());
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	RenderResult other = RENDER_RESULT_OK;
	std::thread wrongProducer([&] { other = SubmitThreadedIndexedInstancedDraw(device.get(), draw); });
	wrongProducer.join(); CHECK(other == RENDER_RESULT_INVALID_ARGUMENT);
	draw.instanceCount = RENDER_RIGID_INSTANCE_MAX;
	CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), draw) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	CHECK(!Complete(device.get()).presented);
	CHECK(f.submittedLayoutInstanced.size() == 1 && f.submittedLayoutInstanced.front());
	CHECK(f.instancedWorlds.size() == 1 && f.instancedWorlds.front().size() == RENDER_RIGID_INSTANCE_MAX);
	// Failure of an accepted instanced call suppresses subsequent draws; there
	// is no ordinary replay, even when the backend reports unsupported.
	f.events.clear(); f.returnedFailureEvent = DRAW_INDEXED_INSTANCED;
	f.returnedFailureOccurrence = 1;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), draw) == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), draw) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
	const auto failure = Complete(device.get(), RENDER_RESULT_UNSUPPORTED);
	CHECK(failure.outcome.hasCommandFailure() && !failure.presented && !failure.resourceFailure);
	CHECK(std::count(f.events.begin(), f.events.end(), DRAW_INDEXED_INSTANCED) == 1);
	CHECK(std::count(f.events.begin(), f.events.end(), DRAW_INDEXED) == 0);
	// Resource uploads accepted before the batch retain failure classification;
	// no draw is replayed after their failure.
	f.returnedFailureEvent = -1; f.failUpdate = true; f.updateFailureResult = RENDER_RESULT_FAILED;
	f.events.clear(); const float failedBytes[12] = {};
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(draw.shared.vertexBuffer, failedBytes, sizeof(failedBytes), 0) == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), draw) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	CHECK(Complete(device.get(), RENDER_RESULT_FAILED).resourceFailure);
	CHECK(std::count(f.events.begin(), f.events.end(), DRAW_INDEXED_INSTANCED) == 0);
	CHECK(std::count(f.events.begin(), f.events.end(), DRAW_INDEXED) == 0);
	f.failUpdate = false;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(draw.shared.vertexBuffer, failedBytes, sizeof(failedBytes), 0) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	CHECK(!Complete(device.get()).presented);
	// A partial DISCARD leaves the requested index range unavailable on owner.
	f.events.clear();
	const unsigned short index = 0;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(draw.shared.indexBuffer, &index, sizeof(index), 0, RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), draw) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	CHECK(Complete(device.get(), RENDER_RESULT_FAILED).resourceFailure);
	CHECK(std::count(f.events.begin(), f.events.end(), DRAW_INDEXED_INSTANCED) == 0);
	CHECK(std::count(f.events.begin(), f.events.end(), DRAW_INDEXED) == 0);
	device.reset();
	Fixture unsupported; unsupported.rigidInstancing = false;
	auto uninstanced = Device(unsupported); auto unsupportedDraw = InstancedRecord(uninstanced.get());
	CHECK(DrainThreadedRenderDevice(uninstanced.get()) == RENDER_RESULT_OK);
	CHECK(!uninstanced->supportsRigidInstancing() && unsupported.instancingCapabilityCalls == 1);
	CHECK(uninstanced->immediateContext()->beginFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedInstancedDraw(uninstanced.get(), unsupportedDraw) == RENDER_RESULT_UNSUPPORTED);
	CHECK(SubmitThreadedIndexedDraw(uninstanced.get(), unsupportedDraw.shared) == RENDER_RESULT_OK);
	CHECK(uninstanced->immediateContext()->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(uninstanced.get(), false) == RENDER_RESULT_OK);
	CHECK(!Complete(uninstanced.get()).presented && unsupported.instancedExecutions.empty());
	CHECK(unsupported.indexedExecutions.size() == 1);
	// The render-owner role permits one live threaded device at a time.
	uninstanced.reset();
	CHECK(unsupported.destroys == 1);
	Fixture packetBudgetFixture; ThreadedRenderOptions options;
	options.maxPacketBytes = sizeof(ThreadedIndexedInstancedDraw) - 1;
	auto limited = Device(packetBudgetFixture, options); auto oversized = InstancedRecord(limited.get());
	CHECK(DrainThreadedRenderDevice(limited.get()) == RENDER_RESULT_OK);
	CHECK(limited->immediateContext()->beginFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedInstancedDraw(limited.get(), oversized) == RENDER_RESULT_OUT_OF_MEMORY);
	CHECK(CancelThreadedRenderFrame(limited.get(), RENDER_RESULT_OUT_OF_MEMORY) == RENDER_RESULT_OK);
	CHECK(!Complete(limited.get(), RENDER_RESULT_OUT_OF_MEMORY).presented);
}

// One empty frame records only BEGIN. Measure the internal command cost
// without exposing private packet types to this test.
size_t EmptyPacketBytes(IRenderDevice *device)
{
	EmptyFrame(device, false);
	CHECK(!Complete(device).presented);
	ThreadedRenderMetrics metrics;
	CHECK(GetThreadedRenderMetrics(device, &metrics) && metrics.peakPacketBytes > 0);
	return metrics.peakPacketBytes;
}

void PacketLocalIndexedState()
{
	for (unsigned int serial = 0; serial != 2; ++serial)
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		auto device = Device(f, options);
		const size_t commandBytes = EmptyPacketBytes(device.get());
		auto batch = InstancedRecord(device.get());
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		// A/B/A use the same caller storage and world. Change the last field
		// to require an exact match, then modify only the unshared suffix.
		auto &draw = batch.shared;
		draw.state.texturePresenceMask = 0;
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		draw.state.texturePresenceMask = 1;
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		draw.state.texturePresenceMask = 0;
		draw.layout.elements[1].byteOffset = 8;
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), batch) == RENDER_RESULT_OK);
		batch.worlds[0].values[0] = 67.0f;
		CHECK(context->drawIndexedInstanced(3, 0, 0, batch.worlds, batch.instanceCount) == RENDER_RESULT_OK);
		LegacyLogicalState other; other.constants.world.values[0] = 91.0f;
		CHECK(context->setLegacyState(other, RENDER_VERTEX_POSITION3_COLOR, 0) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		// End the packet on a shared instanced suffix. There is no full
		// record left here for the expanded draw to decode a second time.
		batch.worlds[0].values[0] = 83.0f;
		CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), batch) == RENDER_RESULT_OK);
		draw.state.constants.world.values[0] = batch.worlds[0].values[0] = 99.0f;
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented && !f.wrongThread);
		CHECK(f.submittedLayoutInstanced == std::vector<bool>({false, false, false, true, false, true}));
		CHECK(f.submittedLayoutStates.size() == 6 && f.indexedExecutions.size() == 4);
		for (size_t i = 0; i != 6; ++i)
		{
			CHECK(f.submittedLayoutStates[i].texturePresenceMask == (i == 1 ? 1U : 0U));
			CHECK(f.submittedLayoutStates[i].constants.world.values[0] == 23.0f);
			CHECK(f.submittedLayouts[i].elements[1].byteOffset == (i < 2 ? 12U : 8U));
		}
		CHECK(f.instancedWorlds.size() == 3 && f.instancedWorlds[0][0].values[0] == 31.0f &&
			f.instancedWorlds[1][0].values[0] == 67.0f && f.instancedWorlds[2][0].values[0] == 83.0f);
		// Four ordinary records, three instanced records and one explicit
		// state, with four shared prefixes. No automatic publication here.
		ThreadedRenderMetrics metrics;
		CHECK(GetThreadedRenderMetrics(device.get(), &metrics));
		CHECK(metrics.peakPacketBytes == 9 * commandBytes + 4 * sizeof(ThreadedIndexedDraw) +
			3 * sizeof(ThreadedIndexedInstancedDraw) - 3 * sizeof(LegacyLogicalState));

		// Reusing bytes must not hide a failure on a repeated state setter.
		f.events.clear(); f.failEvent = LAYOUT; f.failEventOccurrence = 2;
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == (options.serial ? RENDER_RESULT_FAILED : RENDER_RESULT_OK));
		const auto completion = Complete(device.get(), RENDER_RESULT_FAILED);
		CHECK(completion.outcome.hasCommandFailure() && !completion.resourceFailure && !completion.presented);
		CHECK(std::count(f.events.begin(), f.events.end(), LAYOUT) == 2);
		CHECK(std::count(f.events.begin(), f.events.end(), DRAW_INDEXED) == 1);
		CHECK(std::count(f.events.begin(), f.events.end(), PRESENT) == 0);
	}
	// Exercise each boundary separately, including a forced split when the
	// state would otherwise match and an exact-fit packet after recycling.
	for (unsigned int byCommands = 0; byCommands != 2; ++byCommands)
	{
		const size_t pairBytes = 2 * sizeof(ThreadedIndexedDraw) - sizeof(LegacyLogicalState);
		ThreadedRenderOptions options;
		if (byCommands) options.maxPacketCommands = 2;
		else options.maxPacketBytes = pairBytes;
		Fixture f; auto device = Device(f, options);
		const size_t commandBytes = EmptyPacketBytes(device.get());
		auto draw = IndexedRecord(device.get());
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		for (int i = 0; i != 6; ++i)
		{
			draw.state.constants.world.values[0] = i < 3 ? 23.0f : 41.0f;
			CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		}
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented && !f.wrongThread);
		CHECK(f.submittedLayoutStates.size() == 6);
		for (size_t i = 0; i != 6; ++i)
			CHECK(f.submittedLayoutStates[i].constants.world.values[0] == (i < 3 ? 23.0f : 41.0f));
		ThreadedRenderMetrics metrics;
		CHECK(GetThreadedRenderMetrics(device.get(), &metrics));
		CHECK(metrics.peakPacketBytes == pairBytes + (byCommands ? 2 : 3) * commandBytes && !metrics.rejectedPackets);
	}
}

void PacketLocalWorldOverrides()
{
	for (unsigned int serial = 0; serial != 2; ++serial)
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		auto device = Device(f, options);
		const size_t commandBytes = EmptyPacketBytes(device.get());
		auto batch = InstancedRecord(device.get());
		auto &draw = batch.shared;
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		// Alternate two different pipelines, each with a transient override.
		// Exact repeats must restore both original worlds, even after a hit.
		const float world[] = { 1, 2, 3, 4, 1, 6, 2, 1 };
		const unsigned int material[] = { 0, 1, 0, 1, 0, 0, 1, 0 };
		for (unsigned int i = 0; i != 8; ++i)
		{
			draw.state.pipeline.textureFactor = material[i];
			draw.state.constants.world.values[15] = world[i];
			if (i == 5)
				CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), batch) == RENDER_RESULT_OK);
			else
				CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		}
		// A late difference must defeat sharing even with a new transform.
		draw.state.texturePresenceMask = 1;
		draw.state.constants.world.values[15] = 9;
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		draw.state.constants.world.values[15] = 99;
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented && !f.wrongThread);
		CHECK(f.submittedLayoutStates.size() == 9 && f.indexedExecutions.size() == 8);
		for (unsigned int i = 0; i != 8; ++i)
		{
			CHECK(f.submittedLayoutStates[i].constants.world.values[15] == world[i]);
			CHECK(f.submittedLayoutStates[i].pipeline.textureFactor == material[i]);
			CHECK(!f.submittedLayoutStates[i].texturePresenceMask);
		}
		CHECK(f.instancedWorlds.size() == 1 && f.instancedWorlds[0][1].values[0] == 47);
		CHECK(f.submittedLayoutStates[8].texturePresenceMask == 1 &&
			f.submittedLayoutStates[8].constants.world.values[15] == 9);
		ThreadedRenderMetrics metrics;
		CHECK(GetThreadedRenderMetrics(device.get(), &metrics));
		CHECK(metrics.peakPacketBytes == 10 * commandBytes + 8 * sizeof(ThreadedIndexedDraw) +
			sizeof(ThreadedIndexedInstancedDraw) - 6 * sizeof(LegacyLogicalState) + 3 * sizeof(RenderMatrix4));

		f.events.clear(); f.failEvent = LAYOUT; f.failEventOccurrence = 2;
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		draw.state.constants.world.values[0] = -17;
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == (options.serial ? RENDER_RESULT_FAILED : RENDER_RESULT_OK));
		const auto completion = Complete(device.get(), RENDER_RESULT_FAILED);
		CHECK(completion.outcome.hasCommandFailure() && !completion.resourceFailure && !completion.presented);
		CHECK(std::count(f.events.begin(), f.events.end(), DRAW_INDEXED) == 1);
	}
	for (unsigned int shortBy = 0; shortBy != 2; ++shortBy)
	{
		// If the matrix would cross a packet boundary, admit a fresh full
		// record instead of carrying a reference into a recycled packet.
		ThreadedRenderOptions options;
		const size_t pair = 2 * sizeof(ThreadedIndexedDraw) - sizeof(LegacyLogicalState) + sizeof(RenderMatrix4);
		options.maxPacketBytes = pair - shortBy;
		Fixture f; auto device = Device(f, options);
		const size_t commandBytes = EmptyPacketBytes(device.get());
		auto draw = IndexedRecord(device.get());
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		for (unsigned int i = 0; i != 8; ++i)
		{
			draw.state.constants.world.values[0] = float(i);
			CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		}
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented && !f.wrongThread);
		CHECK(f.submittedLayoutStates.size() == 8);
		for (unsigned int i = 0; i != 8; ++i)
			CHECK(f.submittedLayoutStates[i].constants.world.values[0] == float(i));
		ThreadedRenderMetrics metrics;
		CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && !metrics.rejectedPackets);
		CHECK(metrics.peakPacketBytes == (shortBy ? sizeof(ThreadedIndexedDraw) + 2 * commandBytes :
			pair + 3 * commandBytes));
	}
}

void CompactIndexedDrawSuccessAndBoundaries()
{
	for (unsigned int serial = 0; serial != 2; ++serial)
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		options.maxPacketBytes = sizeof(ThreadedIndexedDraw); options.maxPacketCommands = 1;
		auto device = Device(f, options); auto draw = IndexedRecord(device.get());
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_INVALID_ARGUMENT);
		f.events.clear();
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		// A second record must split at both bounds without splitting a draw.
		draw.bindIndexBuffer = false;
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
		CHECK(Complete(device.get()).presented && !f.wrongThread);
		std::vector<int> expected = { BEGIN, LAYOUT, VERTEX };
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage) expected.push_back(BIND_TEXTURE);
		expected.insert(expected.end(), { TOPOLOGY, INDEX, DRAW_INDEXED, LAYOUT, VERTEX, DRAW_INDEXED, END, PRESENT });
		CHECK(f.events == expected);
		CHECK(f.stateValue == 23.0f && f.layoutStride == 16 && f.layoutOffset == 0);
		// Controls invalidate the producer's texture and topology knowledge.
		f.events.clear(); draw.bindIndexBuffer = true;
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented);
		CHECK(std::count(f.events.begin(), f.events.end(), BIND_TEXTURE) == 2 * LEGACY_TEXTURE_STAGE_COUNT);
		CHECK(std::count(f.events.begin(), f.events.end(), TOPOLOGY) == 2);
	}
	// Hold the owner at begin so mutation after admission cannot race execution.
	Fixture f; auto device = Device(f); auto draw = IndexedRecord(device.get());
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	ReleaseGate release(f); f.gateEvent = BEGIN;
	auto context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
	draw.state.constants.world.values[0] = 99.0f; draw.layout.stride = 99;
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	f.waitForGate(); f.release();
	CHECK(!Complete(device.get()).presented && f.stateValue == 23.0f && f.layoutStride == 16);
}

void CompactIndexedDrawComponentFailuresAndRecovery()
{
	for (unsigned int serial = 0; serial != 2; ++serial)
	for (unsigned int failure = 0; failure < 6 + LEGACY_TEXTURE_STAGE_COUNT; ++failure)
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		options.maxPacketCommands = 1;
		auto device = Device(f, options); auto draw = IndexedRecord(device.get());
		TextureDescriptor texture; texture.width = texture.height = 1;
		texture.format = RENDER_FORMAT_R8G8B8A8_UNORM;
		unsigned int pixel = 0; TextureSubresourceData data;
		data.data = &pixel; data.rowPitch = data.slicePitch = sizeof(pixel);
		GpuHandle tex;
		CHECK(device->createTexture(texture, &data, 1, &tex) == RENDER_RESULT_OK);
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		{ draw.textures[stage] = tex; draw.texturePresenceMask |= 1U << stage; }
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		std::vector<int> components = { STATE, LAYOUT, VERTEX };
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage) components.push_back(BIND_TEXTURE);
		components.insert(components.end(), { TOPOLOGY, INDEX, DRAW_INDEXED });
		const int failed = components[failure];
		draw.useVertexFormat = failed == STATE;
		if (draw.useVertexFormat)
		{
			draw.texturePresenceMask = 0;
			for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
				draw.textures[stage] = GpuHandle();
		}
		f.failEvent = failed;
		if (failed == BIND_TEXTURE) f.failEventOccurrence = failure - 2;
		f.events.clear(); auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == (options.serial ? RENDER_RESULT_FAILED : RENDER_RESULT_OK));
		const auto completion = Complete(device.get(), RENDER_RESULT_FAILED);
		CHECK(completion.outcome.hasCommandFailure() && !completion.presented && !f.wrongThread);
		CHECK(completion.resourceFailure == (failed == VERTEX || failed == INDEX || failed == BIND_TEXTURE));
		std::vector<int> expected = { BEGIN, draw.useVertexFormat ? STATE : LAYOUT };
		if (failed != STATE && failed != LAYOUT)
		{
			expected.push_back(VERTEX);
			if (failed != VERTEX)
			{
				for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
				{ expected.push_back(BIND_TEXTURE); if (failed == BIND_TEXTURE && stage + 1 == f.failEventOccurrence) break; }
				if (failed != BIND_TEXTURE)
				{ expected.push_back(TOPOLOGY); if (failed != TOPOLOGY) { expected.push_back(INDEX); if (failed != INDEX) expected.push_back(DRAW_INDEXED); } }
			}
		}
		expected.push_back(END);
		CHECK(f.events == expected);
		f.failEvent = -1; f.events.clear();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
		CHECK(Complete(device.get()).presented);
		CHECK(std::count(f.events.begin(), f.events.end(), DRAW_INDEXED) == 1);
	}
}

void CompactIndexedDrawTextureTail()
{
	const unsigned int last = LEGACY_TEXTURE_STAGE_COUNT - 1;
	for (unsigned int serial = 0; serial != 2; ++serial)
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		options.maxPacketCommands = 2;
		auto device = Device(f, options);
		auto batch = InstancedRecord(device.get());
		auto &draw = batch.shared;
		TextureDescriptor texture; texture.width = texture.height = 1;
		texture.format = RENDER_FORMAT_R8G8B8A8_UNORM;
		unsigned int pixel = 0; TextureSubresourceData data;
		data.data = &pixel; data.rowPitch = data.slicePitch = sizeof(pixel);
		GpuHandle tex;
		CHECK(device->createTexture(texture, &data, 1, &tex) == RENDER_RESULT_OK);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), batch) == RENDER_RESULT_OK);
		CHECK(context->setTexture(last, tex) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		draw.textures[last] = tex;
		draw.texturePresenceMask = 1U << last;
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		draw.textures[last] = GpuHandle();
		draw.texturePresenceMask = 0;
		CHECK(SubmitThreadedIndexedInstancedDraw(device.get(), batch) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented && !f.wrongThread);
		CHECK(f.textureBindings.size() == LEGACY_TEXTURE_STAGE_COUNT + 4);
		for (size_t i = 0; i < f.textureBindings.size(); ++i)
		{
			const bool bound = i == LEGACY_TEXTURE_STAGE_COUNT || i == LEGACY_TEXTURE_STAGE_COUNT + 2;
			CHECK(f.textureBindings[i].stage == (i < last ? i : last));
			CHECK(f.textureBindings[i].texture.isValid() == bound);
		}
		// Warm the null tail, then prove a stale high handle, an undeclared
		// live handle and a mask without a handle still reject independently.
		for (unsigned int bad = 0; bad != 3; ++bad)
		{
			CHECK(context->beginFrame() == RENDER_RESULT_OK);
			CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
			auto invalid = draw;
			if (bad == 0) invalid.textures[last] = GpuHandle(tex.index(), tex.generation() + 1);
			if (bad == 1) invalid.textures[last] = tex;
			if (bad != 1) invalid.texturePresenceMask = 1U << last;
			CHECK(SubmitThreadedIndexedDraw(device.get(), invalid) == RENDER_RESULT_INVALID_ARGUMENT);
			CHECK(CancelThreadedRenderFrame(device.get(), RENDER_RESULT_INVALID_ARGUMENT) ==
				(options.serial ? RENDER_RESULT_INVALID_ARGUMENT : RENDER_RESULT_OK));
			CHECK(!Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT).presented);
		}
	}
}

void CompactIndexedDrawAdmissionAndResourceFailure()
{
	Fixture f; auto device = Device(f); auto draw = IndexedRecord(device.get(), RENDER_USAGE_DYNAMIC);
	TextureDescriptor maskDescriptor; maskDescriptor.width = maskDescriptor.height = 1;
	maskDescriptor.format = RENDER_FORMAT_R8G8B8A8_UNORM;
	unsigned int maskPixel = 0; TextureSubresourceData maskData;
	maskData.data = &maskPixel; maskData.rowPitch = maskData.slicePitch = sizeof(maskPixel);
	GpuHandle maskTexture;
	CHECK(device->createTexture(maskDescriptor, &maskData, 1, &maskTexture) == RENDER_RESULT_OK);
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedDraw(0, draw) == RENDER_RESULT_UNSUPPORTED);
	auto context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	RenderResult other = RENDER_RESULT_OK;
	std::thread wrongProducer([&] { other = SubmitThreadedIndexedDraw(device.get(), draw); });
	wrongProducer.join(); CHECK(other == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	CHECK(!Complete(device.get()).presented);
	for (unsigned int bad = 0; bad < 10; ++bad)
	{
		auto invalid = draw;
		if (bad == 0) invalid.vertexBuffer = GpuHandle(draw.vertexBuffer.index(), draw.vertexBuffer.generation() + 1);
		if (bad == 1) invalid.indexBuffer = GpuHandle();
		if (bad == 2) invalid.indexCount = 4;
		if (bad == 3) invalid.texturePresenceMask = 1;
		if (bad == 4) invalid.vertexOffset = 48;
		if (bad == 6) invalid.layout.stride = invalid.vertexStride + 4;
		if (bad == 7) { invalid.useVertexFormat = true; invalid.vertexStride = invalid.layout.stride = 12; }
		if (bad == 8) { invalid.useVertexFormat = true; invalid.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1; }
		if (bad == 9) { invalid.useVertexFormat = true; invalid.texturePresenceMask = 1; invalid.textures[0] = maskTexture; }
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		if (bad == 5) CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), invalid) == RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(CancelThreadedRenderFrame(device.get(), RENDER_RESULT_INVALID_ARGUMENT) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT).presented);
	}
	// An accepted upload can fail after admission; the record must report the
	// unavailable dependency and suppress every component of the draw.
	f.failUpdate = true; f.updateFailureResult = RENDER_RESULT_FAILED;
	const float bytes[12] = {};
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(draw.vertexBuffer, bytes, sizeof(bytes), 0) == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	CHECK(Complete(device.get(), RENDER_RESULT_FAILED).resourceFailure);
	f.failUpdate = false;
	CHECK(device->recoverDevice() == RENDER_RESULT_OK);
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(draw.vertexBuffer, bytes, sizeof(bytes), 0) == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
	CHECK(Complete(device.get()).presented);

	// A compact record is indivisible. Reject it if the configured owned-byte
	// budget cannot fit it, even though all its resources fit separate packets.
	device.reset();
	Fixture smallFixture; ThreadedRenderOptions options;
	options.maxPacketBytes = sizeof(ThreadedIndexedDraw) - 1;
	auto limited = Device(smallFixture, options); auto tooLarge = IndexedRecord(limited.get());
	CHECK(DrainThreadedRenderDevice(limited.get()) == RENDER_RESULT_OK);
	CHECK(limited->immediateContext()->beginFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedDraw(limited.get(), tooLarge) == RENDER_RESULT_OUT_OF_MEMORY);
	CHECK(CancelThreadedRenderFrame(limited.get(), RENDER_RESULT_OUT_OF_MEMORY) == RENDER_RESULT_OK);
	CHECK(!Complete(limited.get(), RENDER_RESULT_OUT_OF_MEMORY).presented);
}

#if defined(RTS_RENDERER_HAS_D3D11)
void CheckNativeSortedMapping(const LegacyLogicalState &actual, const LegacyLogicalState &expected,
	const LegacyVertexLayout &layout, const NativeDrawPacket &packet)
{
	CHECK(actual.pipeline.shaderBits == expected.pipeline.shaderBits);
	CHECK(actual.pipeline.depthStencil.stencilReference == expected.pipeline.depthStencil.stencilReference);
	CHECK(actual.pipeline.textureFactor == expected.pipeline.textureFactor);
	CHECK(actual.constants.world.values[12] == expected.constants.world.values[12]);
	CHECK(actual.constants.view.values[13] == expected.constants.view.values[13]);
	CHECK(actual.constants.projection.values[14] == expected.constants.projection.values[14]);
	CHECK(actual.constants.vertexShaderConstants[7].x == expected.constants.vertexShaderConstants[7].x);
	CHECK(actual.constants.pixelShaderConstants[3].w == expected.constants.pixelShaderConstants[3].w);
	CHECK(actual.texturePresenceMask == expected.texturePresenceMask);
	CHECK(layout.stride == packet.vertexLayout.stride && layout.elementCount == packet.vertexLayout.elementCount);
	CHECK(layout.preTransformed == packet.vertexLayout.preTransformed);
	for (unsigned int element = 0; element < layout.elementCount; ++element)
	{
		CHECK(layout.elements[element].semantic == packet.vertexLayout.elements[element].semantic);
		CHECK(layout.elements[element].semanticIndex == packet.vertexLayout.elements[element].semanticIndex);
		CHECK(layout.elements[element].format == packet.vertexLayout.elements[element].format);
		CHECK(layout.elements[element].byteOffset == packet.vertexLayout.elements[element].byteOffset);
	}
}

#ifdef _WIN64
void NativeShadowSnapshotDecoding()
{
	enum class Prefix { Skip, Publish, FailDraw, Cancel };
	for (unsigned int capacity : { 6U, 32U })
	for (unsigned int serial = 0; serial != 2; ++serial)
	for (unsigned int shadow = 0; shadow != 2; ++shadow)
	for (Prefix prefix : { Prefix::Skip, Prefix::Publish, Prefix::FailDraw, Prefix::Cancel })
	{
		const bool publish = prefix != Prefix::Skip;
		if (publish && (capacity != 6 || serial || !shadow)) continue;
		const bool failDraw = prefix == Prefix::FailDraw;
		const bool cancel = prefix == Prefix::Cancel;
		const bool failed = failDraw || cancel;
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		options.maxPacketCommands = capacity;
		auto device = Device(f, options);
		const size_t commandBytes = EmptyPacketBytes(device.get());
		NativeW3DRenderer renderer;
		CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device.get()) == RENDER_RESULT_OK);
		NativeW3DResources resources;
		CHECK(resources.Bind(&renderer) == RENDER_RESULT_OK);
		NativeDrawPacket packet;
		static const unsigned char vertices[32768] = {};
		const unsigned short indices[] = { 0, 1, 2, 2, 1, 0 };
		BufferDescriptor vb; vb.byteCount = sizeof(vertices); vb.stride = 16;
		vb.binding = RENDER_BUFFER_VERTEX; vb.usage = RENDER_USAGE_DEFAULT;
		BufferDescriptor ib; ib.byteCount = sizeof(indices); ib.binding = RENDER_BUFFER_INDEX;
		CHECK(resources.CreateBuffer(vb, vertices, sizeof(vertices), &packet.vertexBuffer) == RENDER_RESULT_OK);
		CHECK(resources.CreateBuffer(ib, indices, sizeof(indices), &packet.indexBuffer) == RENDER_RESULT_OK);
		packet.indexed = true; packet.indexCount = packet.vertexCount = 3;
		packet.vertexStride = packet.vertexLayout.stride = 16;
		packet.vertexLayout.elementCount = 1;
		packet.vertexLayout.elements[0].semantic = RENDER_VERTEX_SEMANTIC_POSITION;
		packet.vertexLayout.elements[0].format = RENDER_VERTEX_DATA_FLOAT3;

		ResetTrackedLegacyState();
		LegacyPipelineState pipeline;
		pipeline.depthStencil.stencilReference = 3;
		TrackLegacyPipelineState(pipeline);
		ReleaseGate release(f);
		f.events.clear();
		if (publish) f.gateEvent = BEGIN;
		if (failDraw)
		{
			f.returnedFailureEvent = DRAW_INDEXED;
			f.returnedFailureOccurrence = 7;
		}
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		const auto sequence = CurrentThreadedRenderFrameSequence(device.get());
		// Two in-frame uploads grow this packet before ThreadedDrawWriter
		// checks for room for each full uncompressed scratch record.
		auto context = device->immediateContext();
		const size_t extra = 256;
		CHECK(context->updateBuffer(packet.vertexBuffer, vertices, sizeof(vertices), 0) == RENDER_RESULT_OK);
		CHECK(context->updateBuffer(packet.vertexBuffer, vertices, extra, 0) == RENDER_RESULT_OK);
		const float worlds[] = { 0.0f, -0.0f, 0.0f, 7, 9, 11, -0.0f, 13 };
		unsigned long long previous = 0;
		for (unsigned int i = 0; i != 8; ++i)
		{
			if (publish && i == 7)
			{
				// With BEGIN blocked in packet one, publish draws 4-7 in packet two.
				// Reuse the snapshot for draw 8 before the owner decodes draw 7.
				f.waitForGate();
				device->PublishPendingDraws();
				f.checkGateStillHeld();
				ThreadedRenderMetrics pending;
				CHECK(GetThreadedRenderMetrics(device.get(), &pending) && pending.pendingPackets == 2);
			}
			RenderMatrix4 world; world.values[12] = worlds[i];
			CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
			if (i == 4)
			{
				pipeline.depthStencil.stencilReference = 17;
				TrackLegacyPipelineState(pipeline);
			}
			TrackLegacyVertexProgram(RENDER_LEGACY_VERTEX_FIXED_FUNCTION);
			packet.startIndex = (i & 1U) * 3;
			if (!shadow || i == 5)
			{
				LegacyLogicalState owned;
				CHECK(GetTrackedLegacyLogicalState(&owned));
				// Displace the most recent shadow state without changing the tracker.
				if (i == 5) owned.pipeline.depthStencil.stencilReference = 31;
				CHECK(renderer.Submit(resources, owned, packet) == RENDER_RESULT_OK);
				continue;
			}
			LegacyShadowSnapshot lease;
			const LegacyLogicalState *state = lease.TryAcquire();
			CHECK(state);
			const auto identity = LegacyShadowSnapshot::NonWorldIdentity(*state);
			CHECK(identity && ((i == 0 || i == 4) ? identity != previous : identity == previous));
			previous = identity;
			CHECK(renderer.Submit(resources, *state, packet) == RENDER_RESULT_OK);
		}
		ResetTrackedLegacyState();
		if (publish)
		{
			f.release();
			f.waitForEvent(DRAW_INDEXED, 7);
			ThreadedRenderFrameCompletion premature;
			CHECK(!PollThreadedRenderCompletion(device.get(), &premature));
		}
		if (cancel)
			CHECK(renderer.CancelThreadedFrame(RENDER_RESULT_FAILED) == RENDER_RESULT_OK);
		else
			CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
		const auto completion = Complete(device.get(), cancel ? RENDER_RESULT_FAILED :
			failDraw ? RENDER_RESULT_UNSUPPORTED : RENDER_RESULT_OK);
		CHECK(completion.sequence == sequence && completion.presented == !failed);
		CHECK(completion.outcome.hasCommandFailure() == failed && !completion.resourceFailure && !f.wrongThread);
		CHECK(std::count(f.events.begin(), f.events.end(), END) == 1 && f.presents == (failed ? 0U : 1U));
		CHECK(resources.PublishThreadedCompletion(completion.sequence, false) == RENDER_RESULT_OK);
		const unsigned int executed = failed ? 7U : 8U;
		CHECK(f.indexedExecutions.size() == executed && f.submittedLayoutStates.size() == executed);
		for (unsigned int i = 0; i != executed; ++i)
		{
			const auto &draw = f.indexedExecutions[i];
			CHECK(std::memcmp(&draw.state.constants.world.values[12], &worlds[i], sizeof(float)) == 0);
			CHECK(draw.state.pipeline.depthStencil.stencilReference == (i < 4 ? 3U : i == 5 ? 31U : 17U));
			CHECK(draw.first == (i & 1U) * 3 && draw.count == 3 && draw.layout.elementCount == 1);
		}
		// Six commands split after A/B/A. The upload packet stays the largest.
		const size_t uploads = sizeof(vertices) + extra;
		const size_t draws = capacity == 6 ? 3 : 8;
		const size_t shared = capacity == 6 ? 2 : 5;
		const size_t overrides = capacity == 6 ? 1 : 4;
		ThreadedRenderMetrics metrics;
		CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && !metrics.rejectedPackets);
		CHECK(metrics.peakPacketBytes == uploads + (3 + draws) * commandBytes +
			draws * sizeof(ThreadedIndexedDraw) - shared * sizeof(LegacyLogicalState) +
			overrides * sizeof(RenderMatrix4));
		if (failed)
		{
			// Retry the suppressed draw with changed world and pipeline state.
			f.returnedFailureEvent = -1;
			CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
			const auto retrySequence = CurrentThreadedRenderFrameSequence(device.get());
			pipeline.depthStencil.stencilReference = 43;
			TrackLegacyPipelineState(pipeline);
			TrackLegacyVertexProgram(RENDER_LEGACY_VERTEX_FIXED_FUNCTION);
			RenderMatrix4 world; world.values[12] = 23;
			CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
			{
				LegacyShadowSnapshot lease;
				const LegacyLogicalState *state = lease.TryAcquire();
				CHECK(state && renderer.Submit(resources, *state, packet) == RENDER_RESULT_OK);
			}
			ResetTrackedLegacyState();
			CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
			const auto retry = Complete(device.get());
			CHECK(retry.sequence == retrySequence && retry.sequence > sequence && retry.presented);
			CHECK(!retry.outcome.hasCommandFailure() && !retry.resourceFailure && !f.wrongThread);
			CHECK(resources.PublishThreadedCompletion(retry.sequence, false) == RENDER_RESULT_OK);
			CHECK(std::count(f.events.begin(), f.events.end(), END) == 2 && f.presents == 1);
			CHECK(f.indexedExecutions.size() == executed + 1 && f.submittedLayoutStates.size() == executed + 1);
			const auto &draw = f.indexedExecutions.back();
			CHECK(draw.state.constants.world.values[12] == 23 && draw.state.pipeline.depthStencil.stencilReference == 43);
			CHECK(draw.first == 3 && draw.count == 3 && draw.layout.elementCount == 1);
		}
		CHECK(resources.Shutdown() == RENDER_RESULT_OK);
		CHECK(renderer.Shutdown() == RENDER_RESULT_OK);
	}
}
#endif

void NativeSortedCompactIntegrationAndPartialFailure()
{
	for (unsigned int capacity : { 2U, 7U })
	for (unsigned int serial = 0; serial < 2; ++serial)
	for (unsigned int resourceFailure = 0; resourceFailure < 2; ++resourceFailure)
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		options.maxPacketCommands = capacity;
		auto device = Device(f, options);
		NativeW3DRenderer renderer;
		CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device.get()) == RENDER_RESULT_OK);
		NativeW3DResources resources;
		CHECK(resources.Bind(&renderer) == RENDER_RESULT_OK);
		NativeDrawPacket first;
		unsigned char vertexBytes[16 + 7 * 24] = {};
		unsigned short indexBytes[10] = {9, 9, 2, 3, 4, 3, 4, 5, 9, 9};
		BufferDescriptor vertex; vertex.byteCount = sizeof(vertexBytes); vertex.stride = 24;
		vertex.binding = RENDER_BUFFER_VERTEX; vertex.usage = RENDER_USAGE_IMMUTABLE;
		BufferDescriptor index; index.byteCount = sizeof(indexBytes); index.binding = RENDER_BUFFER_INDEX;
		CHECK(resources.CreateBuffer(vertex, vertexBytes, sizeof(vertexBytes), &first.vertexBuffer) == RENDER_RESULT_OK);
		CHECK(resources.CreateBuffer(index, indexBytes, sizeof(indexBytes), &first.indexBuffer) == RENDER_RESULT_OK);
		TextureDescriptor texture; texture.width = texture.height = 1; texture.format = RENDER_FORMAT_R8G8B8A8_UNORM;
		unsigned int pixel = 0xffffffff; TextureSubresourceData texData;
		texData.data = &pixel; texData.rowPitch = texData.slicePitch = sizeof(pixel);
		CHECK(resources.CreateTexture(texture, &texData, 1, &first.textures[0]) == RENDER_RESULT_OK);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		CHECK(f.createdHandles.size() == 3);
		first.indexed = true; first.vertexStride = 24; first.vertexOffset = 16;
		first.indexFormat = RENDER_FORMAT_R16_UINT; first.indexOffset = 2;
		first.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
		first.vertexLayout.stride = 24; first.vertexLayout.elementCount = 3;
		first.vertexLayout.elements[0].semantic = RENDER_VERTEX_SEMANTIC_POSITION;
		first.vertexLayout.elements[0].format = RENDER_VERTEX_DATA_FLOAT3;
		first.vertexLayout.elements[0].byteOffset = 0;
		first.vertexLayout.elements[1].semantic = RENDER_VERTEX_SEMANTIC_DIFFUSE;
		first.vertexLayout.elements[1].format = RENDER_VERTEX_DATA_COLOR_BGRA8;
		first.vertexLayout.elements[1].byteOffset = 12;
		first.vertexLayout.elements[2].semantic = RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE;
		first.vertexLayout.elements[2].semanticIndex = 2;
		first.vertexLayout.elements[2].format = RENDER_VERTEX_DATA_FLOAT2;
		first.vertexLayout.elements[2].byteOffset = 16;
		first.topology = RENDER_PRIMITIVE_LINE_STRIP; first.texturePresenceMask = 1;
		first.vertexCount = 3; first.minimumVertexIndex = 2; first.baseVertex = -1;
		first.startVertex = 99; first.indexCount = 3; first.startIndex = 1;
		NativeDrawPacket second = first;
		second.minimumVertexIndex = 3; second.baseVertex = 1; second.startIndex = 4;
		LegacyLogicalState firstState;
		firstState.pipeline.shaderBits = 0x12345678;
		firstState.pipeline.depthStencil.stencilReference = 17;
		firstState.pipeline.textureFactor = 0xabcdef01;
		firstState.constants.world.values[12] = 11;
		firstState.constants.view.values[13] = 13;
		firstState.constants.projection.values[14] = 19;
		firstState.constants.vertexShaderConstants[7].x = 23;
		firstState.constants.pixelShaderConstants[3].w = 29;
		firstState.texturePresenceMask = 1;
		LegacyLogicalState secondState = firstState;
		secondState.pipeline.shaderBits = 0x87654321;
		secondState.constants.world.values[12] = 31;
		secondState.constants.pixelShaderConstants[3].w = 37;
		f.events.clear(); f.returnedFailureEvent = resourceFailure ? VERTEX : DRAW_INDEXED;
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		NativeW3DTextureBindingCache textures; NativeW3DSortedBatchBindingCache bindings;
		CHECK(NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources, firstState, first, textures, bindings) == RENDER_RESULT_OK);
		CHECK(bindings.IsIndexBufferKnown(first.indexBuffer, first.indexFormat, first.indexOffset));
		CHECK(NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources, secondState, second, textures, bindings) == RENDER_RESULT_OK);
		// A later admitted draw must be suppressed after the second returned error.
		CHECK(NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources, firstState, first, textures, bindings) == RENDER_RESULT_OK);
		CHECK(renderer.EndFrame(true) == (serial ? RENDER_RESULT_UNSUPPORTED : RENDER_RESULT_OK));
		const auto completion = Complete(device.get(), RENDER_RESULT_UNSUPPORTED);
		CHECK(completion.outcome.hasCommandFailure() && !completion.presented);
		CHECK(completion.resourceFailure == (resourceFailure != 0) && !f.wrongThread);
		CHECK(resources.PublishThreadedCompletion(completion.sequence, completion.resourceFailure) == RENDER_RESULT_OK);
		std::vector<int> expected = { BEGIN, LAYOUT, VERTEX };
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage) expected.push_back(BIND_TEXTURE);
		expected.insert(expected.end(), { TOPOLOGY, INDEX, DRAW_INDEXED, LAYOUT, VERTEX });
		if (!resourceFailure) expected.push_back(DRAW_INDEXED);
		expected.push_back(END);
		CHECK(f.events == expected);
		CHECK(f.submittedLayoutStates.size() == 2 && f.submittedLayouts.size() == 2);
		CheckNativeSortedMapping(f.submittedLayoutStates[0], firstState, f.submittedLayouts[0], first);
		CheckNativeSortedMapping(f.submittedLayoutStates[1], secondState, f.submittedLayouts[1], second);
		CHECK(f.submittedLayoutMasks.size() == 2 && f.submittedLayoutMasks[0] == 1 && f.submittedLayoutMasks[1] == 1);
		CHECK(f.indexedExecutions.size() == (resourceFailure ? 1U : 2U));
		for (unsigned int draw = 0; draw < f.indexedExecutions.size(); ++draw)
		{
			const auto &execution = f.indexedExecutions[draw]; const auto &source = draw ? second : first;
			CHECK(execution.vertex == f.createdHandles[0] && execution.index == f.createdHandles[1]);
			CHECK(execution.stride == source.vertexStride && execution.vertexOffset == source.vertexOffset);
			CHECK(execution.format == source.indexFormat && execution.indexOffset == source.indexOffset);
			CHECK(execution.count == source.indexCount && execution.first == source.startIndex && execution.base == source.baseVertex);
		}
		CHECK(f.topologies.size() == 1 && f.topologies[0] == first.topology);
		CHECK(f.textureBindings.size() == LEGACY_TEXTURE_STAGE_COUNT);
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		{
			CHECK(f.textureBindings[stage].stage == stage);
			CHECK(f.textureBindings[stage].texture == (stage == 0 ? f.createdHandles[2] : GpuHandle()));
		}
		f.returnedFailureEvent = -1;
		CHECK(device->recoverDevice() == RENDER_RESULT_OK);
		f.events.clear(); f.indexedExecutions.clear(); f.submittedLayouts.clear(); f.submittedLayoutStates.clear();
		textures.Reset(); bindings.Reset();
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		CHECK(NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources, firstState, first, textures, bindings) == RENDER_RESULT_OK);
		CHECK(NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources, secondState, second, textures, bindings) == RENDER_RESULT_OK);
		CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
		const auto recovered = Complete(device.get()); CHECK(recovered.presented && !recovered.resourceFailure);
		CHECK(resources.PublishThreadedCompletion(recovered.sequence, false) == RENDER_RESULT_OK);
		CHECK(f.indexedExecutions.size() == 2 && std::count(f.events.begin(), f.events.end(), INDEX) == 1);

		// Alternate two immutable snapshots through repeated packet splits and
		// slot recycling. Reuse their addresses with different bytes in the
		// next batch while the previous commands can still be in this packet.
		f.indexedExecutions.clear(); f.submittedLayouts.clear(); f.submittedLayoutStates.clear();
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		const LegacyLogicalState original = firstState;
		for (unsigned int pass = 0; pass < 2; ++pass)
		{
			ThreadedSortedDrawBatch batch;
			textures.Reset(); bindings.Reset();
			firstState.constants.world.values[12] = pass ? 73.0f : original.constants.world.values[12];
			for (unsigned int i = 0; i < 31; ++i)
			{
				const bool alternate = (i & 1U) != 0;
				const auto &state = alternate ? secondState : firstState;
				const auto &packet = alternate ? second : first;
				if (i == 4)
				{
					// A repeated state must not bypass live packet validation.
					NativeDrawPacket bad = packet;
					bad.texturePresenceMask = 0;
					CHECK(NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources, state, bad,
						textures, bindings, &batch) == RENDER_RESULT_INVALID_ARGUMENT);
				}
				CHECK(NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources, state, packet,
					textures, bindings, &batch) == RENDER_RESULT_OK);
				if (i == 12) device->PublishPendingDraws();
			}
		}
		CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
		const auto repeated = Complete(device.get());
		CHECK(repeated.presented && !repeated.resourceFailure && !f.wrongThread);
		CHECK(resources.PublishThreadedCompletion(repeated.sequence, false) == RENDER_RESULT_OK);
		CHECK(f.indexedExecutions.size() == 62 && f.submittedLayoutStates.size() == 62 &&
			f.submittedLayouts.size() == 62);
		for (unsigned int i = 0; i < 62; ++i)
		{
			const bool alternate = ((i % 31) & 1U) != 0;
			const auto &packet = alternate ? second : first;
			const auto &state = alternate ? secondState : (i < 31 ? original : firstState);
			CheckNativeSortedMapping(f.submittedLayoutStates[i], state, f.submittedLayouts[i], packet);
			CHECK(f.indexedExecutions[i].first == packet.startIndex &&
				f.indexedExecutions[i].base == packet.baseVertex);
		}
		// Ordinary callers can rewrite one state object between draws. Exercise
		// full copies, world-only changes, shrinking layouts and packet splits.
		f.indexedExecutions.clear(); f.submittedLayouts.clear(); f.submittedLayoutStates.clear();
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		NativeDrawPacket shorter = second;
		shorter.vertexLayout.elementCount = 2;
		LegacyLogicalState changing = original;
		for (unsigned int i = 0; i < 32; ++i)
		{
			changing.constants.world.values[12] = static_cast<float>(i);
			changing.pipeline.shaderBits = i / 4;
			CHECK(renderer.Submit(resources, changing, (i & 1U) ? shorter : first) == RENDER_RESULT_OK);
			changing.constants.world.values[12] = -1;
			changing.pipeline.shaderBits = 0xffffffffU;
			if (i == 15) device->PublishPendingDraws();
		}
		CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
		const auto ordinary = Complete(device.get());
		CHECK(ordinary.presented && !ordinary.resourceFailure && !f.wrongThread);
		CHECK(resources.PublishThreadedCompletion(ordinary.sequence, false) == RENDER_RESULT_OK);
		CHECK(f.indexedExecutions.size() == 32 && f.submittedLayoutStates.size() == 32 &&
			f.submittedLayouts.size() == 32);
		for (unsigned int i = 0; i < 32; ++i)
		{
			const auto &packet = (i & 1U) ? shorter : first;
			LegacyLogicalState expectedState = original;
			expectedState.constants.world.values[12] = static_cast<float>(i);
			expectedState.pipeline.shaderBits = i / 4;
			CheckNativeSortedMapping(f.submittedLayoutStates[i], expectedState, f.submittedLayouts[i], packet);
			if (i & 1U)
				CHECK(f.submittedLayouts[i].elements[2].semanticIndex == LegacyVertexLayout().elements[2].semanticIndex);
			CHECK(f.indexedExecutions[i].first == packet.startIndex &&
				f.indexedExecutions[i].base == packet.baseVertex);
		}
		CHECK(resources.Shutdown() == RENDER_RESULT_OK);
		CHECK(renderer.Shutdown() == RENDER_RESULT_OK);
	}
}
#endif

void SwapIntervalOwnerTransport()
{
	Fixture f;
	std::unique_ptr<IRenderDevice> device = Device(f);
	unsigned int interval = 0xffffffffU;
	CHECK(device->getSwapInterval(&interval) == RENDER_RESULT_OK && interval == 1);
	CHECK(device->setSwapInterval(0) == RENDER_RESULT_OK);
	CHECK(device->getSwapInterval(&interval) == RENDER_RESULT_OK && interval == 0);
	CHECK(device->setSwapInterval(3) == RENDER_RESULT_OK);
	CHECK(device->getSwapInterval(&interval) == RENDER_RESULT_OK && interval == 3);
	CHECK(device->setSwapInterval(4) == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(device->getSwapInterval(0) == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(f.swapIntervalSetCalls == 2 && f.swapIntervalGetCalls == 3);

	IRenderContext *context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(device->setSwapInterval(2) == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(device->getSwapInterval(&interval) == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	CHECK(!Complete(device.get()).presented);
	CHECK(device->setSwapInterval(2) == RENDER_RESULT_OK);
	CHECK(device->getSwapInterval(&interval) == RENDER_RESULT_OK && interval == 2);

	RenderResult offOwnerSet = RENDER_RESULT_OK;
	RenderResult offOwnerGet = RENDER_RESULT_OK;
	std::thread offOwner([&]
	{
		offOwnerSet = device->setSwapInterval(1);
		offOwnerGet = device->getSwapInterval(&interval);
	});
	offOwner.join();
	CHECK(offOwnerSet == RENDER_RESULT_INVALID_ARGUMENT &&
		offOwnerGet == RENDER_RESULT_INVALID_ARGUMENT && interval == 2);
	CHECK(f.swapIntervalSetCalls == 3 && f.swapIntervalGetCalls == 4);
}

void GammaOwnerTransport()
{
	Fixture f;
	std::unique_ptr<IRenderDevice> device = Device(f);
	float gamma = 0.0f, brightness = 0.0f, contrast = 0.0f;
	bool calibrate = true, useLimit = false;
	CHECK(device->getGamma(&gamma, &brightness, &contrast, &calibrate,
		&useLimit) == RENDER_RESULT_OK && gamma == 1.0f &&
		brightness == 0.0f && contrast == 1.0f && !calibrate && useLimit);
	CHECK(device->setGamma(2.0f, 0.125f, 1.5f, true, false) == RENDER_RESULT_OK);
	CHECK(device->getGamma(&gamma, &brightness, &contrast, &calibrate,
		&useLimit) == RENDER_RESULT_OK && gamma == 2.0f &&
		brightness == 0.125f && contrast == 1.5f && calibrate && !useLimit);
	CHECK(f.gammaSetCalls == 1 && f.gammaGetCalls == 2);

	IRenderContext *context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(device->setGamma(1.5f, 0.0f, 1.0f, false, true) ==
		RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(device->getGamma(&gamma, &brightness, &contrast, &calibrate,
		&useLimit) == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	CHECK(!Complete(device.get()).presented);
	CHECK(device->setGamma(1.5f, 0.0f, 1.0f, false, true) == RENDER_RESULT_OK);

	RenderResult offOwnerSet = RENDER_RESULT_OK;
	RenderResult offOwnerGet = RENDER_RESULT_OK;
	std::thread offOwner([&]
	{
		offOwnerSet = device->setGamma(1.0f, 0.0f, 1.0f, false, true);
		offOwnerGet = device->getGamma(&gamma, &brightness, &contrast,
			&calibrate, &useLimit);
	});
	offOwner.join();
	CHECK(offOwnerSet == RENDER_RESULT_INVALID_ARGUMENT &&
		offOwnerGet == RENDER_RESULT_INVALID_ARGUMENT &&
		f.gammaSetCalls == 2 && f.gammaGetCalls == 2);
}

void TextureFilterCapabilitiesArePublishedFromOwner()
{
	Fixture f;
	std::unique_ptr<IRenderDevice> device = Device(f);
	CHECK(f.textureFilterCapabilityCalls == 1);

	RenderTextureFilterCapabilities capabilities;
	CHECK(device->getTextureFilterCapabilities(&capabilities) == RENDER_RESULT_OK);
	CHECK(capabilities.supportsPoint && capabilities.supportsLinear &&
		capabilities.supportsAnisotropic && capabilities.maxAnisotropy == 16);
	CHECK(device->getTextureFilterCapabilities(0) == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(f.textureFilterCapabilityCalls == 1);

	CHECK(device->resize(8, 6) == RENDER_RESULT_OK);
	CHECK(f.textureFilterCapabilityCalls == 2);
	CHECK(device->getTextureFilterCapabilities(&capabilities) == RENDER_RESULT_OK &&
		capabilities.maxAnisotropy == 16);

	f.reportedMaxAnisotropy = 8;
	CHECK(device->recoverDevice() == RENDER_RESULT_OK);
	CHECK(f.textureFilterCapabilityCalls == 3);
	CHECK(device->getTextureFilterCapabilities(&capabilities) == RENDER_RESULT_OK &&
		capabilities.maxAnisotropy == 8);
	CHECK(f.textureFilterCapabilityCalls == 3 && !f.wrongThread);
}

void DebugResourceOwnerTransport()
{
	Fixture f;
	std::unique_ptr<IRenderDevice> device = Device(f);
	RenderResourceStatistics statistics;
	CHECK(device->getDebugResourceStatistics(&statistics) ==
		RENDER_RESULT_OK && statistics.liveHandles == 11 &&
		statistics.bufferCount == 3 && statistics.textureCount == 5 &&
		statistics.nativeResourceCount == 7 &&
		statistics.shaderResourceViewCount == 9 &&
		statistics.renderTargetViewCount == 13 &&
		statistics.depthStencilViewCount == 15 &&
		statistics.recoveryShadowBytes == 17);
	CHECK(f.resourceStatisticsCalls == 1);
	CHECK(device->getDebugResourceStatistics(0) ==
		RENDER_RESULT_INVALID_ARGUMENT && f.resourceStatisticsCalls == 1);

	// Match the direct backend's validation: NONE clears a pending fault even
	// with unused invocation/result values, while every real point requires a
	// positive invocation and an injected failure result.
	CHECK(device->configureResourceFaultInjection(
		RENDER_RESOURCE_FAULT_TEXTURE_ALLOCATION, 0,
		RENDER_RESULT_FAILED) == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(device->configureResourceFaultInjection(
		RENDER_RESOURCE_FAULT_TEXTURE_ALLOCATION, 1,
		RENDER_RESULT_OK) == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(f.faultConfigCalls == 0);
	CHECK(device->configureResourceFaultInjection(
		RENDER_RESOURCE_FAULT_NONE, 0, RENDER_RESULT_OK) ==
		RENDER_RESULT_OK);
	CHECK(device->configureResourceFaultInjection(
		RENDER_RESOURCE_FAULT_TEXTURE_ALLOCATION, 2,
		RENDER_RESULT_FAILED) == RENDER_RESULT_OK &&
		f.faultConfigCalls == 2);

	IRenderContext *context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	// Statistics are read-only owner controls and the direct D3D11 backend
	// permits them while a frame is open; sync must therefore fence the accepted
	// packet without touching a producer-owned backend pointer.
	CHECK(device->getDebugResourceStatistics(&statistics) ==
		RENDER_RESULT_OK && statistics.liveHandles == 11 &&
		f.resourceStatisticsCalls == 2);
	CHECK(device->configureResourceFaultInjection(
		RENDER_RESOURCE_FAULT_NONE, 0, RENDER_RESULT_OK) ==
		RENDER_RESULT_INVALID_ARGUMENT && f.faultConfigCalls == 2);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	CHECK(!Complete(device.get()).presented);
	CHECK(device->configureResourceFaultInjection(
		RENDER_RESOURCE_FAULT_NONE, 0, RENDER_RESULT_OK) ==
		RENDER_RESULT_OK && f.faultConfigCalls == 3);

	RenderResourceStatistics offOwnerStatistics;
	RenderResult offOwnerFault = RENDER_RESULT_OK;
	RenderResult offOwnerStatisticsResult = RENDER_RESULT_OK;
	std::thread offOwner([&]
	{
		offOwnerFault = device->configureResourceFaultInjection(
			RENDER_RESOURCE_FAULT_NONE, 0, RENDER_RESULT_OK);
		offOwnerStatisticsResult = device->getDebugResourceStatistics(
			&offOwnerStatistics);
	});
	offOwner.join();
	CHECK(offOwnerFault == RENDER_RESULT_INVALID_ARGUMENT &&
		offOwnerStatisticsResult == RENDER_RESULT_INVALID_ARGUMENT &&
		f.faultConfigCalls == 3 && f.resourceStatisticsCalls == 2);
	CHECK(device->configureResourceFaultInjection(
		RENDER_RESOURCE_FAULT_TEXTURE_REFRESH_AFTER_UNBIND, 1,
		RENDER_RESULT_FAILED) == RENDER_RESULT_OK &&
		f.faultConfigCalls == 4 &&
		f.lastFaultPoint == RENDER_RESOURCE_FAULT_TEXTURE_REFRESH_AFTER_UNBIND &&
		f.lastFaultInvocation == 1 &&
		f.lastFaultResult == RENDER_RESULT_FAILED);
	CHECK(device->configureResourceFaultInjection(
		RENDER_RESOURCE_FAULT_RESIZE_TARGETS_RECOVERY_FAILURE, 1,
		RENDER_RESULT_FAILED) == RENDER_RESULT_OK &&
		f.faultConfigCalls == 5 &&
		f.lastFaultPoint == RENDER_RESOURCE_FAULT_RESIZE_TARGETS_RECOVERY_FAILURE &&
		f.lastFaultInvocation == 1 &&
		f.lastFaultResult == RENDER_RESULT_FAILED);
	CHECK(device->configureResourceFaultInjection(
		static_cast<RenderResourceFaultPoint>(
			RENDER_RESOURCE_FAULT_TEXTURE_COPY_AFTER_ISSUE + 1), 1,
		RENDER_RESULT_FAILED) == RENDER_RESULT_INVALID_ARGUMENT &&
		f.faultConfigCalls == 5);
}

void OwnershipAndDeepCopy()
{
	Fixture f;
	auto device = Device(f);
	ReleaseGate release(f);
	f.gateEvent = BEGIN;
	IRenderContext *context = device->immediateContext();
	RenderResult offOwner = RENDER_RESULT_OK;
	std::thread rejectedProducer([&] { offOwner = context->beginFrame(); });
	rejectedProducer.join();
	CHECK(offOwner == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	unsigned char bytes[16]; std::memset(bytes, 11, sizeof(bytes));
	BufferDescriptor buffer; buffer.byteCount = sizeof(bytes); buffer.usage = RENDER_USAGE_DYNAMIC;
	GpuHandle vertex, index, texture;
	CHECK(device->createBuffer(buffer, bytes, sizeof(bytes), &vertex) == RENDER_RESULT_OK);
	buffer.binding = RENDER_BUFFER_INDEX;
	CHECK(device->createBuffer(buffer, bytes, sizeof(bytes), &index) == RENDER_RESULT_OK);
	std::memset(bytes, 22, sizeof(bytes));
	CHECK(context->updateBuffer(vertex, bytes, sizeof(bytes), 0, RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
	unsigned char top[16], mip[4]; std::memset(top, 33, sizeof(top)); std::memset(mip, 44, sizeof(mip));
	TextureDescriptor descriptor; descriptor.width = descriptor.height = 2; descriptor.mipCount = 2;
	descriptor.format = RENDER_FORMAT_B8G8R8A8_UNORM; descriptor.usage = RENDER_USAGE_DEFAULT;
	TextureSubresourceData subresources[2];
	subresources[0].data = top; subresources[0].rowPitch = 8; subresources[0].slicePitch = 16;
	subresources[1].data = mip; subresources[1].rowPitch = 4; subresources[1].slicePitch = 4;
	CHECK(device->createTexture(descriptor, subresources, 2, &texture) == RENDER_RESULT_OK);
	std::memset(top, 55, sizeof(top)); std::memset(mip, 66, sizeof(mip));
	CHECK(device->refreshTexture(texture, descriptor, subresources, 2) == RENDER_RESULT_OK);
	CHECK(context->clear(RenderFloat4(1, 2, 3, 4), 1, 0) == RENDER_RESULT_OK);
	CHECK(context->clearTargets(RENDER_CLEAR_COLOR, RenderFloat4(), 1, 0) == RENDER_RESULT_OK);
	CHECK(context->setRenderTargets(texture, GpuHandle()) == RENDER_RESULT_OK);
	CHECK(context->setViewport(0, 0, 4, 4, 0, 1) == RENDER_RESULT_OK);
	LegacyLogicalState state; state.constants.world.values[0] = 9;
	CHECK(context->setLegacyState(state, RENDER_VERTEX_POSITION3_COLOR, 0) == RENDER_RESULT_OK);
	LegacyVertexLayout layout; layout.stride = 24; layout.elementCount = 1; layout.elements[0].byteOffset = 12;
	const unsigned int lastStage = LEGACY_TEXTURE_STAGE_COUNT - 1;
	const unsigned int lastVertexConstant = LEGACY_VERTEX_CONSTANT_COUNT - 1;
	const unsigned int lastPixelConstant = LEGACY_PIXEL_CONSTANT_COUNT - 1;
	state.pipeline.textureStages[lastStage].projectedCoordinates = true;
	state.pipeline.textureStages[lastStage].bumpEnvironmentLuminanceOffset = 17;
	state.constants.textureTransforms[lastStage].values[15] = 23;
	state.constants.vertexShaderConstants[lastVertexConstant] = RenderFloat4(29, 31, 37, 41);
	state.constants.pixelShaderConstants[lastPixelConstant] = RenderFloat4(43, 47, 53, 59);
	const LegacyLogicalState expectedLayoutState = state;
	CHECK(context->setLegacyStateForLayout(state, layout, 0) == RENDER_RESULT_OK);
	CHECK(context->setVertexBuffer(vertex, sizeof(unsigned int), 0) == RENDER_RESULT_OK);
	CHECK(context->setIndexBuffer(index, RENDER_FORMAT_R16_UINT, 0) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, texture) == RENDER_RESULT_OK);
	CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST) == RENDER_RESULT_OK);
	CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
	CHECK(context->drawIndexed(3, 0, -1) == RENDER_RESULT_OK);
	CHECK(context->setRenderTargets(GpuHandle(), GpuHandle()) == RENDER_RESULT_OK);
	CHECK(device->copyActiveColorTargetToTexture(texture) == RENDER_RESULT_OK);
	CHECK(context->setRenderTargets(texture, GpuHandle()) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	f.waitForGate();
	std::memset(bytes, 99, sizeof(bytes)); std::memset(top, 99, sizeof(top)); std::memset(mip, 99, sizeof(mip));
	std::memset(subresources, 0, sizeof(subresources));
	state.constants.world.values[0] = 99; layout.stride = 99; layout.elements[0].byteOffset = 99;
	state.pipeline.textureStages[lastStage].projectedCoordinates = false;
	state.pipeline.textureStages[lastStage].bumpEnvironmentLuminanceOffset = 99;
	state.constants.textureTransforms[lastStage].values[15] = 99;
	state.constants.vertexShaderConstants[lastVertexConstant] = RenderFloat4(99, 99, 99, 99);
	state.constants.pixelShaderConstants[lastPixelConstant] = RenderFloat4(99, 99, 99, 99);
	f.release();
	const ThreadedRenderFrameCompletion completion = Complete(device.get());
	CHECK(completion.presented && completion.outcome.wasPresented() && completion.outcome.frameEnded());
	CHECK(f.owner != std::this_thread::get_id() && !f.wrongThread);
	CHECK(f.bufferBytes == std::vector<unsigned char>(16, 11));
	CHECK(f.updateBytes == std::vector<unsigned char>(16, 22));
	CHECK(f.textureBytes.size() == 20 && f.textureBytes.front() == 33 && f.textureBytes.back() == 44);
	CHECK(f.refreshBytes.size() == 20 && f.refreshBytes.front() == 55 && f.refreshBytes.back() == 66);
	CHECK(f.stateValue == 9 && f.layoutStride == 24 && f.layoutOffset == 12);
	CHECK(f.layoutValue.elementCount == 1 &&
		f.layoutState.pipeline.textureStages[lastStage].projectedCoordinates &&
		f.layoutState.pipeline.textureStages[lastStage].bumpEnvironmentLuminanceOffset == 17 &&
		f.layoutState.constants.textureTransforms[lastStage].values[15] == 23);
	CHECK(std::memcmp(&f.layoutState.constants.vertexShaderConstants[lastVertexConstant],
		&expectedLayoutState.constants.vertexShaderConstants[lastVertexConstant], sizeof(RenderFloat4)) == 0);
	CHECK(std::memcmp(&f.layoutState.constants.pixelShaderConstants[lastPixelConstant],
		&expectedLayoutState.constants.pixelShaderConstants[lastPixelConstant], sizeof(RenderFloat4)) == 0);
	CHECK(f.targets.hasColor && !f.targets.useBackBufferColor && !f.targets.hasDepth && !f.targets.useBackBufferDepth);
	unsigned int count = 0;
	CHECK(device->getDebugValidationErrorCount(&count) == RENDER_RESULT_OK && count == 7);
	CHECK(device->reportDebugLiveObjects() == RENDER_RESULT_OK);
	const unsigned int infoCalls = f.infos;
	RenderBackBufferInfo info;
	for (unsigned int i = 0; i < 20; ++i)
		CHECK(device->isOperational() && device->getBackBufferInfo(&info) == RENDER_RESULT_OK);
	CHECK(f.infos == infoCalls);
	device.reset();
	CHECK(!f.wrongThread && f.destroys == 1 && f.events.back() == DELETED);
}

void SynchronousProducerRejectionsDoNotPoisonNextFrame()
{
	{
		Fixture f;
		auto device = Device(f);
		BufferDescriptor invalid;
		GpuHandle rejected;
		CHECK(device->createBuffer(invalid, 0, 0, &rejected) ==
			RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(!rejected.isValid());

		BufferDescriptor descriptor;
		descriptor.byteCount = 4; descriptor.usage = RENDER_USAGE_DEFAULT;
		unsigned int value = 0x12345678;
		GpuHandle valid;
		CHECK(device->createBuffer(descriptor, &value, sizeof(value), &valid) ==
			RENDER_RESULT_OK);
		EmptyFrame(device.get());
		CHECK(Complete(device.get()).presented);
	}
	{
		Fixture f;
		ThreadedRenderOptions options; options.resourceCapacity = 1;
		auto device = Device(f, options);
		BufferDescriptor descriptor;
		descriptor.byteCount = 4; descriptor.usage = RENDER_USAGE_DEFAULT;
		unsigned int value = 0x12345678;
		GpuHandle first, rejected, retry;
		CHECK(device->createBuffer(descriptor, &value, sizeof(value), &first) ==
			RENDER_RESULT_OK);
		CHECK(device->createBuffer(descriptor, &value, sizeof(value), &rejected) ==
			RENDER_RESULT_OUT_OF_MEMORY);
		CHECK(!rejected.isValid());
		CHECK(device->destroyResource(first));
		CHECK(device->createBuffer(descriptor, &value, sizeof(value), &retry) ==
			RENDER_RESULT_OK);
		EmptyFrame(device.get());
		CHECK(Complete(device.get()).presented);
	}
}

void GenerationsAndResourceFailure()
{
	Fixture f;
	ThreadedRenderOptions options; options.resourceCapacity = 1;
	auto device = Device(f, options);
	BufferDescriptor descriptor; descriptor.byteCount = 4; descriptor.usage = RENDER_USAGE_DEFAULT;
	unsigned int value = 0x12345678;
	GpuHandle first, second;
	CHECK(device->createBuffer(descriptor, &value, sizeof(value), &first) == RENDER_RESULT_OK);
	CHECK(device->destroyResource(first));
	CHECK(device->createBuffer(descriptor, &value, sizeof(value), &second) == RENDER_RESULT_OK);
	CHECK(first.index() == second.index() && first.generation() != second.generation());
	CHECK(!device->destroyResource(first));
	EmptyFrame(device.get(), false);
	CHECK(!Complete(device.get()).presented);
	CHECK(f.createdHandles.size() == 2 && f.destroyedHandles.size() == 1);
	CHECK(f.createdHandles[0] == f.destroyedHandles[0]);
	CHECK(device->immediateContext()->beginFrame() == RENDER_RESULT_OK);
	CHECK(device->immediateContext()->setVertexBuffer(first, 4, 0) == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(device->immediateContext()->endFrame() == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT).outcome.hasCommandFailure());
	CHECK(device->destroyResource(second));
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	f.failCreate = true;
	CHECK(device->createBuffer(descriptor, &value, sizeof(value), &first) == RENDER_RESULT_OK);
	EmptyFrame(device.get());
	const ThreadedRenderFrameCompletion failed = Complete(device.get(), RENDER_RESULT_OUT_OF_MEMORY);
	CHECK(failed.outcome.hasCommandFailure() && failed.resourceFailure);
	CHECK(f.presents == 0);
}

void ProducerFailureTraceIsOptInAndRateLimited()
{
#ifdef _WIN32
	struct TraceEnvironment
	{
		TraceEnvironment() : hadPrevious(std::getenv("RTS_RENDER_FAILURE_TRACE") != 0),
			enabled(false)
		{
			path[0] = '\0';
			const char *previous = std::getenv("RTS_RENDER_FAILURE_TRACE");
			if (previous != 0) previousPath = previous;
		}
		~TraceEnvironment()
		{
			if (enabled)
				_putenv_s("RTS_RENDER_FAILURE_TRACE",
					hadPrevious ? previousPath.c_str() : "");
			if (path[0] != '\0') DeleteFileA(path);
		}
		bool configure()
		{
			char directory[MAX_PATH];
			const DWORD length = GetCurrentDirectoryA(MAX_PATH, directory);
			if (length == 0 || length >= MAX_PATH ||
				GetTempFileNameA(directory, "rft", 0, path) == 0)
				return false;
			enabled = _putenv_s("RTS_RENDER_FAILURE_TRACE", path) == 0;
			return enabled;
		}
		bool hadPrevious;
		bool enabled;
		char path[MAX_PATH];
		std::string previousPath;
	} trace;
	CHECK(trace.configure());

	Fixture f;
	auto device = Device(f);
	IRenderContext *context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setTexture(LEGACY_TEXTURE_STAGE_COUNT, GpuHandle()) ==
		RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(context->setTexture(LEGACY_TEXTURE_STAGE_COUNT + 1, GpuHandle()) ==
		RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(context->endFrame() == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(!Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT).presented);

	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setTexture(LEGACY_TEXTURE_STAGE_COUNT, GpuHandle()) ==
		RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(context->endFrame() == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(!Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT).presented);

	EmptyFrame(device.get());
	CHECK(Complete(device.get()).presented);

	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setTexture(LEGACY_TEXTURE_STAGE_COUNT, GpuHandle()) ==
		RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(context->endFrame() == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(!Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT).presented);

	std::ifstream traceFile(trace.path, std::ios::binary);
	const std::string contents((std::istreambuf_iterator<char>(traceFile)),
		std::istreambuf_iterator<char>());
	const std::string marker("renderer_failure source=producer");
	std::size_t markerCount = 0, offset = 0;
	while ((offset = contents.find(marker, offset)) != std::string::npos)
	{
		++markerCount;
		offset += marker.size();
	}
	CHECK(markerCount == 2);
	CHECK(contents.find("op=setTexture") != std::string::npos);
	CHECK(contents.find("arg0=8") != std::string::npos);
	CHECK(contents.find("arg2=8") != std::string::npos);
	CHECK(contents.find("arg3=1") != std::string::npos);
	CHECK(contents.find("frame=1") != std::string::npos);
	CHECK(contents.find("frame=4") != std::string::npos);
#endif
}

void OwnerFailureTraceCapturesActualOrigin()
{
#ifdef _WIN32
	struct TraceEnvironment
	{
		TraceEnvironment() : previous(std::getenv("RTS_RENDER_FAILURE_TRACE") == 0 ? "" :
			std::getenv("RTS_RENDER_FAILURE_TRACE"))
		{
			char directory[MAX_PATH], path[MAX_PATH];
			const DWORD length = GetTempPathA(MAX_PATH, directory);
			CHECK(length != 0 && length < MAX_PATH);
			CHECK(GetTempFileNameA(directory, "rof", 0, path) != 0);
			base = path; output = base + ".owner"; pending = output + ".pending";
			CHECK(_putenv_s("RTS_RENDER_FAILURE_TRACE", base.c_str()) == 0);
		}
		~TraceEnvironment()
		{
			_putenv_s("RTS_RENDER_FAILURE_TRACE", previous.c_str());
			DeleteFileA(base.c_str()); DeleteFileA(output.c_str()); DeleteFileA(pending.c_str());
		}
		std::string read() const
		{
			std::ifstream file(output, std::ios::binary);
			return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
		}
		std::string previous, base, output, pending;
	};
	for (unsigned int serial = 0; serial != 2; ++serial)
	for (unsigned int mode = 0; mode != 11; ++mode)
	{
		TraceEnvironment trace;
		if (mode == 0) CHECK(_putenv_s("RTS_RENDER_FAILURE_TRACE", "") == 0);
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		auto device = Device(f, options);
		const char *stage = "draw";
		RenderResult expected = RENDER_RESULT_FAILED;
		if (mode == 10)
		{
			f.failCreate = true; f.createFailureResult = RENDER_RESULT_FAILED;
			BufferDescriptor descriptor; descriptor.byteCount = 12; descriptor.stride = 4;
			descriptor.binding = RENDER_BUFFER_VERTEX; descriptor.usage = RENDER_USAGE_DYNAMIC;
			GpuHandle handle;
			CHECK(device->createBuffer(descriptor, 0, 0, &handle) == RENDER_RESULT_OK);
			CHECK(DrainThreadedRenderDevice(device.get()) == expected);
			stage = "create-buffer";
		}
		else if (mode == 8 || mode == 9)
		{
			f.failEnd = mode == 8; f.failPresent = mode == 9;
			stage = mode == 8 ? "end-frame" : "present";
			if (mode == 9) expected = RENDER_RESULT_DEVICE_REMOVED;
			auto context = device->immediateContext();
			CHECK(context->beginFrame() == RENDER_RESULT_OK);
			CHECK(context->endFrame() == RENDER_RESULT_OK);
			CHECK(SubmitThreadedRenderFrame(device.get(), true) == (options.serial ? expected : RENDER_RESULT_OK));
			CHECK(!Complete(device.get(), expected).presented);
		}
		else if (mode == 0)
		{
			f.failDraw = true;
			auto context = device->immediateContext();
			CHECK(context->beginFrame() == RENDER_RESULT_OK);
			CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
			CHECK(context->endFrame() == RENDER_RESULT_OK);
			CHECK(SubmitThreadedRenderFrame(device.get(), true) == (options.serial ? expected : RENDER_RESULT_OK));
			CHECK(!Complete(device.get(), expected).presented);
		}
		else
		{
			auto draw = IndexedRecord(device.get());
			CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
			const int failures[] = { STATE, LAYOUT, VERTEX, BIND_TEXTURE, TOPOLOGY, INDEX, DRAW_INDEXED };
			const char *stages[] = { "state", "layout", "vertex-buffer", "texture", "topology", "index-buffer", "draw-indexed" };
			// Modes 1..7 exercise exceptions at real owner compact substeps.
			f.failEvent = failures[mode - 1]; stage = stages[mode - 1];
			draw.useVertexFormat = mode == 1;
			auto context = device->immediateContext();
			CHECK(context->beginFrame() == RENDER_RESULT_OK);
			CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
			CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
			CHECK(context->endFrame() == RENDER_RESULT_OK);
			CHECK(SubmitThreadedRenderFrame(device.get(), true) == (options.serial ? expected : RENDER_RESULT_OK));
			CHECK(!Complete(device.get(), expected).presented);
		}
		const std::string contents = trace.read();
		if (mode == 0) CHECK(contents.empty());
		else
		{
			CHECK(contents.find("source=owner") != std::string::npos);
			CHECK(contents.find(std::string("stage=") + stage + " ") != std::string::npos);
			CHECK(contents.find("export_status=complete\n") != std::string::npos);
			CHECK(contents.find("source=owner", contents.find("source=owner") + 1) == std::string::npos);
			CHECK(GetFileAttributesA(trace.pending.c_str()) == INVALID_FILE_ATTRIBUTES);
			if (mode >= 1 && mode <= 7)
			{
				// A later failure in a different frame must retain the first origin.
				f.failEvent = -1; f.failEnd = true;
				auto context = device->immediateContext();
				CHECK(context->beginFrame() == RENDER_RESULT_OK);
				CHECK(context->endFrame() == RENDER_RESULT_OK);
				CHECK(SubmitThreadedRenderFrame(device.get(), true) == (options.serial ? expected : RENDER_RESULT_OK));
				CHECK(!Complete(device.get(), expected).presented);
				CHECK(trace.read() == contents);
			}
		}
	}
#endif
}

void FailurePublicationAndRecovery()
{
	Fixture f;
	auto device = Device(f);
	IRenderContext *context = device->immediateContext();
	f.failDraw = true;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
	CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	ThreadedRenderFrameCompletion completion = Complete(device.get(), RENDER_RESULT_FAILED);
	CHECK(completion.outcome.hasCommandFailure() && !completion.presented && f.draws == 1);
	f.failDraw = false; EmptyFrame(device.get()); CHECK(Complete(device.get()).presented);
	f.failEnd = true; EmptyFrame(device.get());
	completion = Complete(device.get(), RENDER_RESULT_FAILED);
	CHECK(!completion.outcome.hasCommandFailure() && completion.outcome.endFrameResult() == RENDER_RESULT_FAILED);
	CHECK(!completion.presented);
	f.failEnd = false; f.failPresent = true; EmptyFrame(device.get());
	completion = Complete(device.get(), RENDER_RESULT_DEVICE_REMOVED);
	CHECK(completion.outcome.hasDeviceRemoval() && completion.outcome.presentationResult() == RENDER_RESULT_DEVICE_REMOVED);
	CHECK(!completion.operational && !device->isOperational());
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	CHECK(!device->isOperational()); // A benign fence must not hide device loss.
	f.failPresent = false;
	CHECK(device->recoverDevice() == RENDER_RESULT_OK && device->isOperational());
	EmptyFrame(device.get()); CHECK(Complete(device.get()).presented);
}

void FragmentedBufferDiscardReplacesRanges()
{
	Fixture f;
	auto device = Device(f);
	IRenderContext *context = device->immediateContext();
	unsigned int words[4] = { 11, 13, 17, 19 };
	BufferDescriptor descriptor;
	descriptor.byteCount = sizeof(words);
	descriptor.stride = sizeof(words[0]);
	descriptor.usage = RENDER_USAGE_DYNAMIC;
	descriptor.binding = RENDER_BUFFER_VERTEX;
	GpuHandle buffer;
	CHECK(device->createBuffer(descriptor, 0, 0, &buffer) == RENDER_RESULT_OK);
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(buffer, words, sizeof(words[0]), 0,
		RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(buffer, words + 3, sizeof(words[3]), 3 * sizeof(words[0]),
		RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK);
	CHECK(context->setVertexBuffer(buffer, sizeof(words[0]), 0) == RENDER_RESULT_OK);
	CHECK(context->draw(1, 0) == RENDER_RESULT_OK);
	CHECK(context->draw(1, 3) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get()).presented && f.draws == 2);
	// DISCARD replaces two separated initialized ranges with only its prefix.
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(buffer, words, sizeof(words[0]), 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
	CHECK(context->setVertexBuffer(buffer, sizeof(words[0]), 0) == RENDER_RESULT_OK);
	CHECK(context->draw(1, 0) == RENDER_RESULT_OK);
	CHECK(context->draw(1, 3) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get(), RENDER_RESULT_FAILED).resourceFailure && f.draws == 3);
	// A subsequent PRESERVE adds its range without reviving the old tail or hole.
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(buffer, words + 2, sizeof(words[2]), 2 * sizeof(words[0]),
		RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK);
	CHECK(context->setVertexBuffer(buffer, sizeof(words[0]), 0) == RENDER_RESULT_OK);
	CHECK(context->draw(1, 0) == RENDER_RESULT_OK);
	CHECK(context->draw(1, 2) == RENDER_RESULT_OK);
	CHECK(context->draw(1, 1) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get(), RENDER_RESULT_FAILED).resourceFailure && f.draws == 5);
	// A write that touches both intervals must merge them, but leave the old tail invalid.
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(buffer, words + 1, sizeof(words[1]), sizeof(words[0]),
		RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK);
	CHECK(context->setVertexBuffer(buffer, sizeof(words[0]), 0) == RENDER_RESULT_OK);
	CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
	CHECK(context->draw(1, 3) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get(), RENDER_RESULT_FAILED).resourceFailure && f.draws == 6);
	CHECK(device->destroyResource(buffer));
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
}

void BufferUpdateFailureRecoveryRestoresBinding()
{
	Fixture f;
	auto device = Device(f);
	IRenderContext *context = device->immediateContext();
	BufferDescriptor descriptor;
	descriptor.byteCount = 16;
	descriptor.usage = RENDER_USAGE_DYNAMIC;
	descriptor.binding = RENDER_BUFFER_VERTEX;
	unsigned char bytes[16]; std::memset(bytes, 31, sizeof(bytes));
	GpuHandle buffer;
	CHECK(device->createBuffer(descriptor, bytes, sizeof(bytes), &buffer) == RENDER_RESULT_OK);
	f.failUpdate = true; f.updateFailureResult = RENDER_RESULT_DEVICE_REMOVED;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(buffer, bytes, sizeof(bytes), 0, RENDER_BUFFER_UPDATE_DISCARD) ==
		RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	const ThreadedRenderFrameCompletion failed = Complete(device.get(), RENDER_RESULT_DEVICE_REMOVED);
	// A failed native buffer update invalidates current contents.
	CHECK(failed.resourceFailure && !device->isOperational());
	const std::size_t updates = static_cast<std::size_t>(std::count(f.events.begin(), f.events.end(), UPDATE));
	// Explicit recovery recreates the device after a failed buffer map/update.
	CHECK(device->recoverDevice() == RENDER_RESULT_OK && device->isOperational());
	f.failUpdate = false;
	// Aggregate mutation failure cleared initialized-range authority. Republish
	// bytes before the resource can be bound again after recovery.
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(buffer, bytes, sizeof(bytes), 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
	CHECK(context->setVertexBuffer(buffer, 16, 0) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	const ThreadedRenderFrameCompletion recovered = Complete(device.get());
	// The recovered buffer binds only after a replacement upload republishes it.
	CHECK(recovered.result == RENDER_RESULT_OK && recovered.presented
		&& static_cast<std::size_t>(std::count(f.events.begin(), f.events.end(), UPDATE)) == updates + 1);
}

void ThrowBeforeBufferUploadPreservesInitializedRanges()
{
	Fixture f;
	auto device = Device(f);
	IRenderContext *context = device->immediateContext();
	unsigned int words[4] = { 11, 13, 17, 19 };
	BufferDescriptor descriptor;
	descriptor.byteCount = sizeof(words);
	descriptor.stride = sizeof(words[0]);
	descriptor.usage = RENDER_USAGE_DYNAMIC;
	descriptor.binding = RENDER_BUFFER_VERTEX;
	GpuHandle buffer;
	CHECK(device->createBuffer(descriptor, words, sizeof(words), &buffer) == RENDER_RESULT_OK);

	// FakeBackend throws at the UPDATE event, before the discard writes any bytes.
	f.failEvent = UPDATE;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(buffer, words, sizeof(words[0]), 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get(), RENDER_RESULT_FAILED).resourceFailure && device->isOperational());

	f.failEvent = -1;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setVertexBuffer(buffer, sizeof(words[0]), 0) == RENDER_RESULT_OK);
	CHECK(context->draw(1, 3) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get()).presented && f.draws == 1);
	CHECK(device->destroyResource(buffer));
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
}

void BufferMutationFailureIsIsolated()
{
	Fixture f;
	auto device = Device(f);
	IRenderContext *context = device->immediateContext();
	BufferDescriptor failedDescriptor;
	failedDescriptor.byteCount = 16;
	failedDescriptor.stride = 16;
	failedDescriptor.usage = RENDER_USAGE_DYNAMIC;
	failedDescriptor.binding = RENDER_BUFFER_VERTEX;
	BufferDescriptor stableDescriptor = failedDescriptor;
	stableDescriptor.usage = RENDER_USAGE_DEFAULT;
	unsigned char failedBytes[16]; std::memset(failedBytes, 31, sizeof(failedBytes));
	unsigned char stableBytes[16]; std::memset(stableBytes, 47, sizeof(stableBytes));
	GpuHandle failedBuffer, stableBuffer;
	CHECK(device->createBuffer(failedDescriptor, failedBytes,
		sizeof(failedBytes), &failedBuffer) == RENDER_RESULT_OK);
	CHECK(device->createBuffer(stableDescriptor, stableBytes,
		sizeof(stableBytes), &stableBuffer) == RENDER_RESULT_OK);
	f.failUpdate = true;
	f.updateFailureResult = RENDER_RESULT_FAILED;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(failedBuffer, failedBytes,
		sizeof(failedBytes), 0, RENDER_BUFFER_UPDATE_DISCARD) ==
		RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	const ThreadedRenderFrameCompletion failed = Complete(device.get(),
		RENDER_RESULT_FAILED);
	CHECK(failed.resourceFailure && device->isOperational());
	f.failUpdate = false;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setVertexBuffer(stableBuffer, 16, 0) == RENDER_RESULT_OK);
	CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST) ==
		RENDER_RESULT_OK);
	CHECK(context->draw(1, 0) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get()).presented);
	CHECK(device->destroyResource(failedBuffer));
	CHECK(device->destroyResource(stableBuffer));
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
}

void SuccessfulCpuUploadSurvivesUnrelatedFrameFailure()
{
	Fixture f;
	auto device = Device(f);
	IRenderContext *context = device->immediateContext();
	BufferDescriptor descriptor;
	descriptor.byteCount = 16;
	descriptor.stride = 16;
	descriptor.usage = RENDER_USAGE_DYNAMIC;
	descriptor.binding = RENDER_BUFFER_VERTEX;
	unsigned char bytes[16]; std::memset(bytes, 61, sizeof(bytes));
	GpuHandle buffer;
	CHECK(device->createBuffer(descriptor, bytes, sizeof(bytes), &buffer) ==
		RENDER_RESULT_OK);
	f.failDraw = true;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(buffer, bytes, sizeof(bytes), 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
	// This deliberately failing draw does not consume the uploaded buffer.
	CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	const ThreadedRenderFrameCompletion failed = Complete(device.get(),
		RENDER_RESULT_FAILED);
	CHECK(failed.outcome.hasCommandFailure() && !failed.presented &&
		!failed.resourceFailure);
	f.failDraw = false;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setVertexBuffer(buffer, descriptor.stride, 0) ==
		RENDER_RESULT_OK);
	CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST) ==
		RENDER_RESULT_OK);
	CHECK(context->draw(1, 0) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get()).presented);
	CHECK(device->destroyResource(buffer));
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
}

void ResourcePreambleRemovalRemainsObservable()
{
	Fixture f;
	auto device = Device(f);
	f.failCreate = true; f.createFailureResult = RENDER_RESULT_DEVICE_REMOVED;
	BufferDescriptor descriptor; descriptor.byteCount = 4; descriptor.usage = RENDER_USAGE_DEFAULT;
	unsigned int bytes = 17; GpuHandle handle;
	CHECK(device->createBuffer(descriptor, &bytes, sizeof(bytes), &handle) == RENDER_RESULT_OK);
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_DEVICE_REMOVED);
	CHECK(!device->isOperational());
	ThreadedRenderFrameCompletion completion;
	CHECK(!PollThreadedRenderCompletion(device.get(), &completion));
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_DEVICE_REMOVED);
	CHECK(device->recoverDevice() == RENDER_RESULT_OK && device->isOperational());
	f.failCreate = false;
	CHECK(device->destroyResource(handle));
	EmptyFrame(device.get());
	CHECK(Complete(device.get()).presented);
}

void RecoveryClearsPreambleResourceFailure()
{
	Fixture f;
	auto device = Device(f);
	f.failCreate = true; f.createFailureResult = RENDER_RESULT_DEVICE_REMOVED;
	BufferDescriptor descriptor; descriptor.byteCount = 4; descriptor.usage = RENDER_USAGE_DEFAULT;
	unsigned int bytes = 17; GpuHandle handle;
	CHECK(device->createBuffer(descriptor, &bytes, sizeof(bytes), &handle) == RENDER_RESULT_OK);
	// Explicit recovery can follow a failed resource preamble without a prior drain.
	CHECK(device->recoverDevice() == RENDER_RESULT_OK && device->isOperational());
	f.failCreate = false;
	EmptyFrame(device.get());
	const ThreadedRenderFrameCompletion completion = Complete(device.get());
	// Successful recovery consumes the failed preamble resource latch; a later
	// successful frame must not invalidate newly republished resources.
	CHECK(completion.result == RENDER_RESULT_OK && completion.presented &&
		!completion.resourceFailure);
	CHECK(device->destroyResource(handle));
	// Reclaim the failed preamble handle after its resource failure is observed.
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
}

void CaptureResizeAndNonVisibleOrdering()
{
	Fixture f;
	auto device = Device(f);
	IRenderContext *context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->clear(RenderFloat4(), 1, 0) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	unsigned char pixels[64]; std::memset(pixels, 0, sizeof(pixels));
	RenderFormat format = RENDER_FORMAT_UNKNOWN;
	CHECK(device->captureBackBuffer(pixels, sizeof(pixels), 16, &format) == RENDER_RESULT_OK);
	CHECK(pixels[0] == 77 && pixels[63] == 77 && format == RENDER_FORMAT_B8G8R8A8_UNORM);
	CHECK(f.presents == 0);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get()).presented);
	const auto end = std::find(f.events.begin(), f.events.end(), END);
	const auto capture = std::find(f.events.begin(), f.events.end(), CAPTURE);
	const auto present = std::find(f.events.begin(), f.events.end(), PRESENT);
	CHECK(end < capture && capture < present);
	CHECK(device->resize(8, 6) == RENDER_RESULT_OK);
	RenderBackBufferInfo info;
	CHECK(device->getBackBufferInfo(&info) == RENDER_RESULT_OK && info.width == 8 && info.height == 6);
	CHECK(device->resize(0, 0) == RENDER_RESULT_OK);
	CHECK(device->getBackBufferInfo(&info) == RENDER_RESULT_OK && info.width == 8 && info.height == 6);
	CHECK(device->resize(4, 4) == RENDER_RESULT_OK);
	f.failCapture = true;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	std::memset(pixels, 19, sizeof(pixels)); format = RENDER_FORMAT_UNKNOWN;
	CHECK(device->captureBackBuffer(pixels, sizeof(pixels), 16, &format) == RENDER_RESULT_FAILED);
	CHECK(pixels[0] == 19 && format == RENDER_FORMAT_UNKNOWN);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	const ThreadedRenderFrameCompletion completion = Complete(device.get(), RENDER_RESULT_FAILED);
	CHECK(!completion.presented && completion.outcome.captureResult() == RENDER_RESULT_FAILED);
}

void OpenFrameReportIsRejectedBeforeExecution()
{
	Fixture f;
	auto device = Device(f);
	IRenderContext *context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	const std::size_t reports = static_cast<std::size_t>(std::count(f.events.begin(), f.events.end(), REPORT));
	// Debug live-object reports are rejected while a frame is open.
	CHECK(device->reportDebugLiveObjects() == RENDER_RESULT_INVALID_ARGUMENT);
	// A rejected open-frame report does not execute on the render owner.
	CHECK(static_cast<std::size_t>(std::count(f.events.begin(), f.events.end(), REPORT)) == reports);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get()).presented);
}

void FailedGpuCopyDependencies()
{
	Fixture f;
	auto device = Device(f);
	ReleaseGate release(f); f.gateEvent = BEGIN; f.failEndFrames = 1;
	TextureDescriptor descriptor; descriptor.width = descriptor.height = 4;
	descriptor.format = RENDER_FORMAT_B8G8R8A8_UNORM; descriptor.usage = RENDER_USAGE_DEFAULT;
	descriptor.binding = RENDER_TEXTURE_SHADER_RESOURCE | RENDER_TEXTURE_RENDER_TARGET;
	GpuHandle texture;
	CHECK(device->createTexture(descriptor, 0, 0, &texture) == RENDER_RESULT_OK);
	IRenderContext *context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(device->copyActiveColorTargetToTexture(texture) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK); f.waitForGate();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, texture) == RENDER_RESULT_OK);
	CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	f.release();
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_FAILED);
	ThreadedRenderFrameCompletion first, dependent;
	CHECK(PollThreadedRenderCompletion(device.get(), &first));
	CHECK(PollThreadedRenderCompletion(device.get(), &dependent));
	CHECK(first.outcome.endFrameResult() == RENDER_RESULT_FAILED && first.resourceFailure);
	CHECK(dependent.outcome.hasCommandFailure() && dependent.resourceFailure && !dependent.presented);
	CHECK(std::find(f.events.begin(), f.events.end(), BIND_TEXTURE) == f.events.end());
	CHECK(f.presents == 0);
	unsigned char pixels[64]; std::memset(pixels, 42, sizeof(pixels));
	TextureSubresourceData data; data.data = pixels; data.rowPitch = 16; data.slicePitch = sizeof(pixels);
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(device->refreshTexture(texture, descriptor, &data, 1) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, texture) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get()).presented); // complete upload clears poisoned provenance
	f.failDraw = true;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
	CHECK(device->copyActiveColorTargetToTexture(texture) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, texture) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_FAILED);
	CHECK(PollThreadedRenderCompletion(device.get(), &first));
	CHECK(PollThreadedRenderCompletion(device.get(), &dependent));
	CHECK(first.resourceFailure && dependent.resourceFailure && !dependent.presented);
	f.failDraw = false;
	// A full clear, unlike an arbitrary partial draw, also establishes valid
	// contents for a failed render-to-texture output.
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setRenderTargets(texture, GpuHandle()) == RENDER_RESULT_OK);
	CHECK(context->clearTargets(RENDER_CLEAR_COLOR, RenderFloat4(), 1, 0) == RENDER_RESULT_OK);
	CHECK(context->setRenderTargets(GpuHandle(), GpuHandle()) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, texture) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get()).presented);
}

void PublishedDrawsExecuteInFifoBeforeFrameSubmission()
{
	for (unsigned int failPublishedDraw = 0; failPublishedDraw != 2; ++failPublishedDraw)
	{
		Fixture f;
		ThreadedRenderOptions options;
		options.maxFramesInFlight = 3;
		options.maxPacketCommands = 2;
		auto device = Device(f, options);
		unsigned char bytes[16]; std::memset(bytes, 23, sizeof(bytes));
		BufferDescriptor descriptor;
		descriptor.byteCount = sizeof(bytes); descriptor.usage = RENDER_USAGE_DYNAMIC;
		GpuHandle buffer;
		CHECK(device->createBuffer(descriptor, bytes, sizeof(bytes), &buffer) == RENDER_RESULT_OK);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		f.events.clear();
		if (failPublishedDraw)
		{
			f.returnedFailureEvent = DRAW_INDEXED;
			f.returnedFailureOccurrence = 1;
		}
		ReleaseGate release(f);
		f.gateEvent = DRAW;
		auto context = device->immediateContext();
		device->PublishPendingDraws(); // No active frame is harmless.
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		const uint64_t sequence = CurrentThreadedRenderFrameSequence(device.get());
		CHECK(sequence != 0);
		CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
		// Filling the first packet makes the existing bounded-packet path send it.
		// The owner then waits inside its draw while this second packet is recorded.
		CHECK(context->updateBuffer(buffer, bytes, sizeof(bytes), 0,
			RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
		CHECK(context->drawIndexed(3, 0, 0) == RENDER_RESULT_OK);
		f.waitForGate();
		ThreadedRenderMetrics before, after;
		CHECK(GetThreadedRenderMetrics(device.get(), &before) && before.pendingPackets == 1);
		device->PublishPendingDraws();
		// A blocking publication can return only after the fixture times out;
		// report that as a failure, and release the owner on every exit path.
		f.checkGateStillHeld();
		CHECK(GetThreadedRenderMetrics(device.get(), &after) && after.pendingPackets == 2);
		std::memset(bytes, 99, sizeof(bytes));
		CHECK(context->draw(3, 1) == RENDER_RESULT_OK);
		f.release();
		// The published prefix must execute while the producer is still preparing
		// this frame, before endFrame, submit, or a producer-side drain.
		f.waitForEvent(DRAW_INDEXED, 1);
		CHECK(f.updateBytes == std::vector<unsigned char>(sizeof(bytes), 23));
		CHECK(CurrentThreadedRenderFrameSequence(device.get()) == sequence);
		ThreadedRenderFrameCompletion premature;
		CHECK(!PollThreadedRenderCompletion(device.get(), &premature));
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
		const RenderResult expected = failPublishedDraw ? RENDER_RESULT_UNSUPPORTED : RENDER_RESULT_OK;
		const ThreadedRenderFrameCompletion completion = Complete(device.get(), expected);
		CHECK(completion.sequence == sequence && completion.presented == !failPublishedDraw);
		CHECK(completion.outcome.hasCommandFailure() == (failPublishedDraw != 0));
		std::vector<int> expectedEvents = { BEGIN, DRAW, CONTEXT, UPDATE, DRAW_INDEXED };
		if (!failPublishedDraw) expectedEvents.push_back(DRAW);
		expectedEvents.push_back(END);
		if (!failPublishedDraw) expectedEvents.push_back(PRESENT);
		CHECK(f.events == expectedEvents && !f.wrongThread);
	}
}

void PublishedResourceFailureReachesItsFence()
{
	Fixture f;
	ThreadedRenderOptions options;
	options.maxFramesInFlight = 3;
	options.maxPacketCommands = 2;
	auto device = Device(f, options);
	unsigned char bytes[16] = {};
	BufferDescriptor descriptor;
	descriptor.byteCount = sizeof(bytes); descriptor.usage = RENDER_USAGE_DYNAMIC;
	GpuHandle buffer;
	CHECK(device->createBuffer(descriptor, bytes, sizeof(bytes), &buffer) == RENDER_RESULT_OK);
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	f.events.clear();
	f.failUpdate = true; f.updateFailureResult = RENDER_RESULT_FAILED;
	ReleaseGate release(f);
	f.gateEvent = DRAW;
	auto context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(buffer, bytes, sizeof(bytes), 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
	f.waitForGate();
	device->PublishPendingDraws();
	f.checkGateStillHeld();
	ThreadedRenderMetrics metrics;
	CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && metrics.pendingPackets == 2);
	f.release();
	// Three commands exceed the fresh packet's two-command capacity, forcing
	// an ordinary segment between the early resource packet and the fence.
	// Their execution is suppressed by the failed update, but admission still
	// succeeds on the producer and preserves the packet order.
	for (unsigned int i = 0; i != 3; ++i)
		CHECK(context->draw(3, i + 1) == RENDER_RESULT_OK);
	CHECK(FenceThreadedRenderResourceMutation(device.get()) == RENDER_RESULT_FAILED);
	// The failed resource result belongs to the first fence only. A later
	// successful update must be independently observable even in this failed frame.
	f.failUpdate = false;
	CHECK(context->updateBuffer(buffer, bytes, sizeof(bytes), 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
	CHECK(FenceThreadedRenderResourceMutation(device.get()) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
	const ThreadedRenderFrameCompletion completion = Complete(device.get(), RENDER_RESULT_FAILED);
	CHECK(completion.resourceFailure && completion.outcome.hasCommandFailure() && !completion.presented);
	CHECK(f.events == std::vector<int>({ BEGIN, DRAW, CONTEXT, UPDATE,
		CONTEXT, UPDATE, END }) && !f.wrongThread);
}

void PublicationDoesNotBlockWhenSerialOrSaturated()
{
	for (unsigned int serial = 0; serial != 2; ++serial)
	{
		Fixture f;
		ThreadedRenderOptions options;
		options.serial = serial != 0;
		options.maxFramesInFlight = serial ? 3 : 2;
		options.maxPacketCommands = 2;
		auto device = Device(f, options);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		f.events.clear();
		ReleaseGate release(f);
		f.gateEvent = DRAW;
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
		CHECK(context->draw(3, 1) == RENDER_RESULT_OK);
		f.waitForGate();
		ThreadedRenderMetrics before, after;
		CHECK(GetThreadedRenderMetrics(device.get(), &before) && before.pendingPackets == 1);
		device->PublishPendingDraws();
		f.checkGateStillHeld();
		CHECK(GetThreadedRenderMetrics(device.get(), &after));
		CHECK(after.pendingPackets == before.pendingPackets);
		f.release();
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
		CHECK(Complete(device.get()).presented);
		CHECK(f.events == std::vector<int>({ BEGIN, DRAW, DRAW, END, PRESENT }));
		CHECK(!f.wrongThread);
	}
}

void OverlapAndBoundedBackpressure()
{
	Fixture f;
	ThreadedRenderOptions options; options.maxFramesInFlight = 2;
	auto device = Device(f, options);
	ReleaseGate release(f); f.gateEvent = BEGIN;
	EmptyFrame(device.get()); f.waitForGate();
	// The owner is blocked inside frame N, but N+1 can be completely recorded
	// and submitted. A per-draw/end/present RPC would deadlock this assertion.
	EmptyFrame(device.get());
	ThreadedRenderMetrics metrics;
	CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && metrics.submittedFrames == 2);
	CHECK(metrics.completedFrames == 0 && metrics.pendingPackets == 2 && metrics.producerOverlapFrames >= 1);
	std::thread unblock([&]
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		ThreadedRenderMetrics snapshot;
		while (std::chrono::steady_clock::now() < deadline)
		{
			GetThreadedRenderMetrics(device.get(), &snapshot);
			if (snapshot.backpressureWaits) break;
			std::this_thread::yield();
		}
		f.release();
	});
	const RenderResult beginResult = device->immediateContext()->beginFrame();
	unblock.join();
	CHECK(beginResult == RENDER_RESULT_OK);
	CHECK(CancelThreadedRenderFrame(device.get()) == RENDER_RESULT_OK);
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_FAILED);
	ThreadedRenderFrameCompletion completion;
	uint64_t sequence = 0; unsigned int completed = 0;
	while (PollThreadedRenderCompletion(device.get(), &completion))
	{
		CHECK(completion.sequence > sequence); sequence = completion.sequence; ++completed;
	}
	CHECK(completed == 3);
	CHECK(GetThreadedRenderMetrics(device.get(), &metrics));
	CHECK(metrics.backpressureWaits >= 1 && metrics.peakPendingPackets <= 2 && metrics.producerWaitNanoseconds > 0);
}

void PacketSegmentationAndBudgetFailure()
{
	Fixture f;
	ThreadedRenderOptions options; options.maxPacketBytes = 128; options.maxPacketCommands = 2;
	auto device = Device(f, options);
	BufferDescriptor descriptor; descriptor.byteCount = 64; descriptor.usage = RENDER_USAGE_DEFAULT;
	unsigned char bytes[64]; std::memset(bytes, 17, sizeof(bytes));
	GpuHandle handles[3];
	for (unsigned int i = 0; i < 3; ++i)
		CHECK(device->createBuffer(descriptor, bytes, sizeof(bytes), &handles[i]) == RENDER_RESULT_OK);
	IRenderContext *context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	for (unsigned int i = 0; i < 9; ++i) CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK);
	CHECK(Complete(device.get()).presented && f.draws == 9);
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	LegacyLogicalState state;
	CHECK(context->setLegacyState(state, RENDER_VERTEX_POSITION3_COLOR, 0) == RENDER_RESULT_OUT_OF_MEMORY);
	CHECK(CancelThreadedRenderFrame(device.get(), RENDER_RESULT_OUT_OF_MEMORY) == RENDER_RESULT_OK);
	CHECK(Complete(device.get(), RENDER_RESULT_OUT_OF_MEMORY).outcome.hasCommandFailure());
	for (unsigned int i = 0; i < 3; ++i) CHECK(device->destroyResource(handles[i]));
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	CHECK(f.destroyedHandles.size() == 3);
}

void CompletionAdmissionAndShutdown()
{
	Fixture f;
	auto device = Device(f);
	for (unsigned int i = 0; i < 64; ++i) EmptyFrame(device.get());
	CHECK(device->immediateContext()->beginFrame() == RENDER_RESULT_OUT_OF_MEMORY);
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	ThreadedRenderFrameCompletion completion; unsigned int count = 0;
	while (PollThreadedRenderCompletion(device.get(), &completion))
	{
		CHECK(completion.sequence == ++count && completion.result == RENDER_RESULT_OK);
	}
	CHECK(count == 64);
	CHECK(device->immediateContext()->beginFrame() == RENDER_RESULT_OK);
	CHECK(device->immediateContext()->draw(3, 0) == RENDER_RESULT_OK);
	device->shutdown(); // recording cancellation has a reserved completion slot
	CHECK(PollThreadedRenderCompletion(device.get(), &completion));
	CHECK(completion.result == RENDER_RESULT_FAILED && !completion.presented);
	CHECK(f.destroys == 1 && !f.wrongThread);
	device->shutdown();
	CHECK(f.destroys == 1);
}

void EmptyCompletionPollingPreservesOutputAndAuthority()
{
	Fixture f;
	auto device = Device(f);
	ThreadedRenderFrameCompletion completion;
	completion.sequence = 987; completion.result = RENDER_RESULT_UNSUPPORTED;
	completion.resourceFailure = completion.presented = completion.operational = true;
	CHECK(!PollThreadedRenderCompletion(device.get(), 0));
	CHECK(!PollThreadedRenderCompletion(0, &completion));
	CHECK(!PollThreadedRenderCompletion(device.get(), &completion));
	CHECK(completion.sequence == 987 && completion.result == RENDER_RESULT_UNSUPPORTED &&
		completion.resourceFailure && completion.presented && completion.operational);
	ReleaseGate release(f); f.gateEvent = BEGIN;
	EmptyFrame(device.get()); f.waitForGate();
	// A reserved/pending frame is not a completed record.
	for (unsigned int i = 0; i < 128; ++i)
		CHECK(!PollThreadedRenderCompletion(device.get(), &completion));
	CHECK(completion.sequence == 987 && completion.result == RENDER_RESULT_UNSUPPORTED);
	f.release(); CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	bool offOwnerResult = true;
	std::thread offOwner([&] { offOwnerResult = PollThreadedRenderCompletion(device.get(), &completion); });
	offOwner.join();
	CHECK(!offOwnerResult && completion.sequence == 987);
	CHECK(!PollThreadedRenderCompletion(device.get(), 0));
	CHECK(PollThreadedRenderCompletion(device.get(), &completion));
	CHECK(completion.sequence == 1 && completion.result == RENDER_RESULT_OK &&
		completion.presented && completion.operational && !completion.resourceFailure);
	CHECK(!PollThreadedRenderCompletion(device.get(), &completion) && completion.sequence == 1);
}

void CompletionMailboxWrapAndRecoveryRetention()
{
	Fixture f;
	auto device = Device(f);
	ThreadedRenderFrameCompletion completion;
	uint64_t expected = 0;
	for (unsigned int round = 0; round < 4; ++round)
	{
		for (unsigned int i = 0; i < 64; ++i) EmptyFrame(device.get(), (i & 1) == 0);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		CHECK(device->immediateContext()->beginFrame() == RENDER_RESULT_OUT_OF_MEMORY);
		for (unsigned int i = 0; i < 32; ++i)
		{
			CHECK(PollThreadedRenderCompletion(device.get(), &completion));
			CHECK(completion.sequence == ++expected && completion.presented == ((i & 1) == 0));
		}
		// Refill before draining the remaining records, crossing the ring boundary.
		for (unsigned int i = 0; i < 32; ++i) EmptyFrame(device.get(), (i & 1) == 0);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		CHECK(device->immediateContext()->beginFrame() == RENDER_RESULT_OUT_OF_MEMORY);
		for (unsigned int i = 0; i < 64; ++i)
		{
			CHECK(PollThreadedRenderCompletion(device.get(), &completion));
			CHECK(completion.sequence == ++expected && completion.presented == ((i & 1) == 0));
		}
		CHECK(!PollThreadedRenderCompletion(device.get(), &completion));
	}
	f.failPresent = true; EmptyFrame(device.get());
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_DEVICE_REMOVED);
	f.failPresent = false;
	CHECK(device->recoverDevice() == RENDER_RESULT_OK && device->isOperational());
	// Recovery cannot erase the old asynchronous failure record.
	CHECK(PollThreadedRenderCompletion(device.get(), &completion));
	CHECK(completion.sequence == ++expected && completion.result == RENDER_RESULT_DEVICE_REMOVED &&
		completion.outcome.hasDeviceRemoval() && !completion.operational && !completion.presented);
	EmptyFrame(device.get()); device->shutdown();
	CHECK(PollThreadedRenderCompletion(device.get(), &completion));
	CHECK(completion.sequence == ++expected && completion.result == RENDER_RESULT_OK && completion.presented);
	CHECK(!PollThreadedRenderCompletion(device.get(), &completion));
}

void ConcurrentCompletionPollingPreservesFifo()
{
	Fixture f;
	auto device = Device(f);
	ThreadedRenderFrameCompletion completion;
	uint64_t popped = 0;
	for (unsigned int i = 0; i < 512; ++i)
	{
		EmptyFrame(device.get());
		// Race actual owner publication, without assuming a particular interleaving.
		while (PollThreadedRenderCompletion(device.get(), &completion))
			CHECK(completion.sequence == ++popped && completion.result == RENDER_RESULT_OK);
		if ((i & 15) == 15)
		{
			CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
			while (PollThreadedRenderCompletion(device.get(), &completion))
				CHECK(completion.sequence == ++popped && completion.result == RENDER_RESULT_OK);
			CHECK(popped == i + 1);
		}
	}
	CHECK(popped == 512 && !PollThreadedRenderCompletion(device.get(), &completion));
}

void BenchmarkCompletionPolling()
{
	const unsigned int calls = 2000000, warmup = 100000, rounds = 1000;
	std::atomic<unsigned int> ready(0);
	CHECK(ready.is_lock_free());
	std::printf("atomic_size=%zu atomic_lock_free=%d calls=%u warmup=%u nonempty_calls=%u\n",
		sizeof(ready), ready.is_lock_free(), calls, warmup, rounds * 64);
	Fixture f;
	auto device = Device(f);
	ThreadedRenderFrameCompletion completion;
	struct ReleaseBusyDraw
	{
		explicit ReleaseBusyDraw(Fixture &fixture) : state(fixture) {}
		~ReleaseBusyDraw() { state.busyRelease.store(true); }
		Fixture &state;
	} releaseBusy(f);
	for (unsigned int context = 0; context < 2; ++context)
	{
		if (context)
		{
			f.busyDraw = true;
			CHECK(device->immediateContext()->beginFrame() == RENDER_RESULT_OK);
			CHECK(device->immediateContext()->draw(3, 0) == RENDER_RESULT_OK);
			CHECK(device->immediateContext()->endFrame() == RENDER_RESULT_OK);
			CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			while (!f.busyEntered.load()) { CHECK(std::chrono::steady_clock::now() < deadline); std::this_thread::yield(); }
		}
		for (unsigned int i = 0; i < warmup; ++i) CHECK(!PollThreadedRenderCompletion(device.get(), &completion));
		const auto start = std::chrono::steady_clock::now();
		unsigned int hits = 0;
		for (unsigned int i = 0; i < calls; ++i) hits += PollThreadedRenderCompletion(device.get(), &completion);
		const auto elapsed = std::chrono::steady_clock::now() - start;
		f.busyRelease.store(true); // Release before any assertion can unwind the device.
		CHECK(hits == 0);
		std::printf("context=%s ns_per_call=%.6f hits=%u\n", context ? "owner_cpu_busy_draw" : "owner_idle",
			std::chrono::duration<double, std::nano>(elapsed).count() / calls, hits);
		if (context) { Complete(device.get()); f.busyDraw = false; }
		else f.busyRelease.store(false);
	}
	double nonemptyNanoseconds = 0;
	for (unsigned int round = 0; round < rounds; ++round)
	{
		for (unsigned int i = 0; i < 64; ++i) EmptyFrame(device.get(), false);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		const auto start = std::chrono::steady_clock::now();
		unsigned int hits = 0;
		for (unsigned int i = 0; i < 64; ++i) hits += PollThreadedRenderCompletion(device.get(), &completion);
		nonemptyNanoseconds += std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
		CHECK(hits == 64 && !PollThreadedRenderCompletion(device.get(), &completion));
	}
	std::printf("context=nonempty_64_batch ns_per_call=%.6f\n", nonemptyNanoseconds / (rounds * 64));
	// Timer + loop-floor receipt; not subtracted from API timings.
	volatile unsigned int sink = 0;
	const auto start = std::chrono::steady_clock::now();
	for (unsigned int i = 0; i < calls; ++i) sink = sink + (i & 1);
	std::printf("context=volatile_loop_floor ns_per_call=%.6f sink=%u\n",
		std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / calls, sink);
}

struct OperationalStateObserver
{
	OperationalStateObserver(IRenderDevice *device, bool expected) :
		started(false), stop(false), matched(false), reader([this, device, expected]
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
			while (!stop.load(std::memory_order_acquire))
			{
				const bool operational = device->isOperational();
				started.store(true, std::memory_order_release);
				if (operational == expected)
				{
					matched.store(true, std::memory_order_release);
					return;
				}
				if (std::chrono::steady_clock::now() >= deadline) return;
				std::this_thread::yield();
			}
		}) {}
	~OperationalStateObserver()
	{
		stop.store(true, std::memory_order_release);
		if (reader.joinable()) reader.join();
	}
	void waitForFirstQuery()
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (!started.load(std::memory_order_acquire))
		{
			CHECK(std::chrono::steady_clock::now() < deadline);
			std::this_thread::yield();
		}
	}
	void wait()
	{
		reader.join();
		CHECK(matched.load(std::memory_order_acquire));
	}
	std::atomic<bool> started, stop, matched;
	std::thread reader;
};

void ConcurrentOperationalPublicationAndLifecycle()
{
	Fixture f;
	auto device = Device(f);
	CHECK(device->isOperational());
	{
		ReleaseGate release(f);
		f.gateEvent = PRESENT; f.failPresent = true;
		EmptyFrame(device.get()); f.waitForGate();
		// This gate holds backend execution, not the queue mutex. A concurrent
		// reader observes the last owner publication until the failed Present ends.
		OperationalStateObserver active(device.get(), true);
		active.wait();
		OperationalStateObserver removed(device.get(), false);
		removed.waitForFirstQuery();
		f.release();
		removed.wait(); // Observe asynchronous removal before draining completion.
		const ThreadedRenderFrameCompletion completion =
			Complete(device.get(), RENDER_RESULT_DEVICE_REMOVED);
		CHECK(!completion.operational && !completion.outcome.isOperational());
	}
	f.failPresent = false;
	OperationalStateObserver recovered(device.get(), true);
	recovered.waitForFirstQuery();
	CHECK(device->recoverDevice() == RENDER_RESULT_OK);
	recovered.wait();
	EmptyFrame(device.get());
	CHECK(Complete(device.get()).operational);
	OperationalStateObserver stopped(device.get(), false);
	stopped.waitForFirstQuery();
	device->shutdown();
	stopped.wait();
	CHECK(!device->isOperational());
}

void ShutdownWithQueuedFrames()
{
	Fixture f;
	ThreadedRenderOptions options; options.maxFramesInFlight = 2;
	auto device = Device(f, options);
	ReleaseGate release(f); f.gateEvent = BEGIN;
	EmptyFrame(device.get()); f.waitForGate(); EmptyFrame(device.get());
	ThreadedRenderMetrics metrics;
	CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && metrics.pendingPackets == 2);
	std::thread unblock([&] { f.release(); });
	device->shutdown(); unblock.join();
	ThreadedRenderFrameCompletion completion;
	CHECK(PollThreadedRenderCompletion(device.get(), &completion) && completion.sequence == 1 && completion.presented);
	CHECK(PollThreadedRenderCompletion(device.get(), &completion) && completion.sequence == 2 && completion.presented);
	CHECK(!PollThreadedRenderCompletion(device.get(), &completion));
	CHECK(f.destroys == 1 && !f.wrongThread && f.events.back() == DELETED);
}

void SerialAndInitializationFailure()
{
	Fixture f;
	ThreadedRenderOptions options; options.serial = true;
	auto device = Device(f, options);
	EmptyFrame(device.get());
	ThreadedRenderFrameCompletion completion;
	CHECK(PollThreadedRenderCompletion(device.get(), &completion) && completion.presented);
	CHECK(f.owner != std::this_thread::get_id());
	Fixture rejected;
	std::unique_ptr<IRenderDevice> second(CreateThreadedRenderDevice(Factory, &rejected));
	RenderDeviceParameters parameters; parameters.backend = RENDER_BACKEND_D3D11;
	CHECK(!second->isOperational());
	CHECK(second->initialize(parameters) == RENDER_RESULT_FAILED); // one render owner
	CHECK(!second->isOperational());
	second.reset(); CHECK(rejected.factoryCalls == 0);
	device.reset();
	Fixture failed; failed.failInitialize = true;
	std::unique_ptr<IRenderDevice> bad(CreateThreadedRenderDevice(Factory, &failed));
	CHECK(!bad->isOperational());
	CHECK(bad->initialize(parameters) == RENDER_RESULT_FAILED);
	CHECK(!bad->isOperational());
	bad->shutdown(); CHECK(!bad->isOperational());
	bad.reset(); CHECK(failed.destroys == 1 && !failed.wrongThread);
}

#ifdef _WIN32
LRESULT CALLBACK ContractWindowProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
	Fixture *fixture = reinterpret_cast<Fixture *>(GetWindowLongPtrW(window, GWLP_USERDATA));
	if (fixture && message == WM_APP + 1)
	{
		++fixture->sentMessages;
		fixture->reentrantRejected = fixture->reentrantRejected &&
			fixture->proxy->resize(1, 1) == RENDER_RESULT_INVALID_ARGUMENT;
		return 0;
	}
	if (fixture && message == WM_APP + 2) { ++fixture->postedMessages; return 0; }
	return DefWindowProcW(window, message, wparam, lparam);
}

void SentMessageOnlyLifecycleWaits()
{
	Fixture f;
	const wchar_t *name = L"ThreadedRenderOwnerContractWindow";
	WNDCLASSW windowClass = {};
	windowClass.lpfnWndProc = ContractWindowProcedure;
	windowClass.hInstance = GetModuleHandleW(0);
	windowClass.lpszClassName = name;
	CHECK(RegisterClassW(&windowClass));
	HWND window = CreateWindowExW(0, name, L"", 0, 0, 0, 4, 4, HWND_MESSAGE, 0, windowClass.hInstance, 0);
	CHECK(window != 0);
	SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&f));
	f.window = window;
	ThreadedRenderOptions options; options.serial = true;
	std::unique_ptr<IRenderDevice> device(CreateThreadedRenderDevice(Factory, &f, options));
	CHECK(device.get() != 0); f.proxy = device.get();
	CHECK(PostMessageW(window, WM_APP + 2, 0, 0));
	RenderDeviceParameters parameters; parameters.backend = RENDER_BACKEND_D3D11;
	CHECK(device->initialize(parameters) == RENDER_RESULT_OK);
	EmptyFrame(device.get());
	CHECK(device->resize(8, 8) == RENDER_RESULT_OK);
	device->shutdown();
	CHECK(f.sentMessages == 4 && f.postedMessages == 0 && f.reentrantRejected);
	MSG message;
	CHECK(PeekMessageW(&message, window, WM_APP + 2, WM_APP + 2, PM_REMOVE));
	DispatchMessageW(&message);
	CHECK(f.postedMessages == 1);
	device.reset();
	CHECK(DestroyWindow(window));
	CHECK(UnregisterClassW(name, windowClass.hInstance));
}
#endif
}

int main(int argc, char **argv)
{
	try
	{
		CHECK(rts::JobSystem::instance().registerCurrentThread(rts::JOB_OWNER_GAME));
		{
			Fixture f;
			FakeBackend direct(f);
			ThreadedRenderFrameCompletion completion;
			CHECK(!IsThreadedRenderDevice(0) && !IsThreadedRenderDevice(&direct));
			CHECK(!PollThreadedRenderCompletion(0, &completion));
			CHECK(!PollThreadedRenderCompletion(&direct, &completion));
			CHECK(CurrentThreadedRenderFrameSequence(&direct) == 0);
			CHECK(LastThreadedRenderFrameSequence(0) == 0);
			CHECK(SubmitThreadedIndexedDraw(&direct, ThreadedIndexedDraw()) == RENDER_RESULT_UNSUPPORTED);
			CHECK(SubmitThreadedIndexedInstancedDraw(0, ThreadedIndexedInstancedDraw()) == RENDER_RESULT_UNSUPPORTED);
		}
#ifdef _WIN32
		if (argc == 2 && std::strcmp(argv[1], "--owner-failure-trace") == 0)
		{
			OwnerFailureTraceCapturesActualOrigin();
			CHECK(rts::JobSystem::instance().unregisterCurrentThread(rts::JOB_OWNER_GAME));
			std::puts("Owner failure-origin trace contracts passed");
			return 0;
		}
#endif
#if defined(_WIN64)
		if (argc == 2 && std::strcmp(argv[1], "--pipeline-stall-trace") == 0)
		{
			PipelineTraceOffCapOwnershipAndExport();
			PipelineTraceStagesFailedExports();
			PipelineTraceFollowsProductionWaitsAndShutdown();
			CHECK(rts::JobSystem::instance().unregisterCurrentThread(rts::JOB_OWNER_GAME));
			std::puts("Production pipeline stall trace contracts passed");
			return 0;
		}
#endif
		if (argc == 2 && std::strcmp(argv[1], "--benchmark-completion-poll") == 0)
		{
			BenchmarkCompletionPolling();
			CHECK(rts::JobSystem::instance().unregisterCurrentThread(rts::JOB_OWNER_GAME));
			return 0;
		}
#if defined(_WIN64)
		ShadowSnapshotLifetimeAndInvalidation();
		RenderOwnerDiagnosticsFollowActualPacketExecution();
#endif
		ProducerTextureBindingCachePreservesOrderedInvalidation();
		ProducerTopologyCachePreservesAdmissionAndFailure();
		InstancedAndOrdinaryStateRoute();
		OwnedInstancedDrawPoisonAndFifo();
		OwnedInstancedDrawAdmissionAndFailure();
		OwnedInstancedSingletonRejectedBeforeAdmission();
		OwnedInstancedDrawComponentFailures();
		InstancingCapabilityReplacementBoundaries();
		PacketLocalIndexedState();
		PacketLocalWorldOverrides();
		CompactIndexedDrawSuccessAndBoundaries();
		CompactIndexedDrawComponentFailuresAndRecovery();
		CompactIndexedDrawTextureTail();
		CompactIndexedDrawAdmissionAndResourceFailure();
#if defined(RTS_RENDERER_HAS_D3D11)
#ifdef _WIN64
		NativeShadowSnapshotDecoding();
#endif
		NativeSortedCompactIntegrationAndPartialFailure();
#endif
		SwapIntervalOwnerTransport();
		GammaOwnerTransport();
		TextureFilterCapabilitiesArePublishedFromOwner();
		DebugResourceOwnerTransport();
		OwnershipAndDeepCopy();
		SynchronousProducerRejectionsDoNotPoisonNextFrame();
		GenerationsAndResourceFailure();
		ProducerFailureTraceIsOptInAndRateLimited();
		OwnerFailureTraceCapturesActualOrigin();
		FailurePublicationAndRecovery();
		FragmentedBufferDiscardReplacesRanges();
		BufferUpdateFailureRecoveryRestoresBinding();
		ThrowBeforeBufferUploadPreservesInitializedRanges();
		BufferMutationFailureIsIsolated();
		SuccessfulCpuUploadSurvivesUnrelatedFrameFailure();
		ResourcePreambleRemovalRemainsObservable();
		RecoveryClearsPreambleResourceFailure();
		CaptureResizeAndNonVisibleOrdering();
		OpenFrameReportIsRejectedBeforeExecution();
		FailedGpuCopyDependencies();
		PublishedDrawsExecuteInFifoBeforeFrameSubmission();
		PublishedResourceFailureReachesItsFence();
		PublicationDoesNotBlockWhenSerialOrSaturated();
		OverlapAndBoundedBackpressure();
		PacketSegmentationAndBudgetFailure();
		CompletionAdmissionAndShutdown();
		EmptyCompletionPollingPreservesOutputAndAuthority();
		CompletionMailboxWrapAndRecoveryRetention();
		ConcurrentCompletionPollingPreservesFifo();
		ConcurrentOperationalPublicationAndLifecycle();
		ShutdownWithQueuedFrames();
		SerialAndInitializationFailure();
#ifdef _WIN32
		SentMessageOnlyLifecycleWaits();
#endif
		CHECK(rts::JobSystem::instance().unregisterCurrentThread(rts::JOB_OWNER_GAME));
		std::puts("Threaded render-owner contracts passed");
		return 0;
	}
	catch (const std::exception &error)
	{
		std::fprintf(stderr, "Threaded renderer contract failure: %s\n", error.what());
		return 1;
	}
}
