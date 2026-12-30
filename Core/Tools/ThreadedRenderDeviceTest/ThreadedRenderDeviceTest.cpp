#include "Renderer/ThreadedRenderDevice.h"
#include "Renderer/DeferredSortedSprites.h"
#if defined(_WIN64)
#include "Renderer/ImmutableShadowBatch.h"
#endif
#include <limits>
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
	static void RecordFrameFailure(NativeW3DRenderer &renderer, RenderResult failure)
	{
		renderer.RecordFrameFailure(failure);
	}
#if defined(_WIN64)
	static bool Ready(const NativeW3DRenderer &renderer, bool rigid = false)
	{
		return renderer.ReadyWithoutThreadedService(rigid);
	}
	static bool HasOwnerView(const NativeW3DRenderer &renderer)
	{
		return renderer.m_state && renderer.m_state->m_ownerView.operational;
	}
	static bool CommandOwner(const NativeW3DRenderer &renderer,
		const NativeW3DResources &resources, bool owns, bool shared, bool ready = true)
	{
		const ThreadedRenderOwnerView *view = nullptr;
		if (NativeW3DRenderer::CheckCommandOwner(resources, view) != owns) return false;
		if (!owns) return !view;
		if (renderer.SharesCommandOwner(view) != shared) return false;
		return !shared || NativeW3DRenderer::PollOwnerView(*view, false) == ready;
	}
	static bool HasDrawPages(const NativeW3DRenderer &renderer)
	{
		return renderer.m_state && renderer.m_state->m_ownerView.drawPages;
	}
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	static bool HasInstanceWriter(const NativeW3DRenderer &renderer)
	{
		return renderer.m_state && renderer.m_state->m_ownerView.instanceWriter;
	}
#endif
	static NativeW3DRenderState *State(NativeW3DRenderer &renderer) { return renderer.m_state; }
	static IRenderDevice *SwapSubmissionDevice(NativeW3DRenderer &renderer, IRenderDevice *replacement)
	{
		auto *old = renderer.m_state->m_device;
		renderer.m_state->m_device = replacement;
		return old;
	}
	static RenderResult Replace(NativeW3DRenderer &renderer, IRenderContext *context)
	{
		return renderer.m_state->ReplaceContext(context);
	}
#endif
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	static RenderResult Deferred(NativeW3DRenderer &renderer, NativeW3DResources &resources,
		const NativeW3DSortedUpload &upload, const DeferredSortedSprites &sprites, bool &accepted)
	{
		accepted = false;
		ThreadedDeferredSprites transaction(sprites);
		if (!renderer.PrepareDeferredSprites(resources, upload, transaction)) return RENDER_RESULT_OK;
		const auto result = renderer.SubmitPreparedSprites(resources, transaction);
		accepted = result == RENDER_RESULT_OK;
		return result;
	}
#endif
	static RenderResult SortedRuns(NativeW3DRenderer &renderer,
		const NativeW3DResources &resources, const NativeW3DSortedUpload &upload,
		const NativeW3DSortedRunView *runs, unsigned int count, NativeW3DTextureBindingCache &textures,
		NativeW3DSortedBatchBindingCache &bindings, ThreadedSortedDrawBatch &batch, unsigned int &accepted)
	{
		return renderer.TrySubmitSortedRuns(resources, upload, runs, count, textures, bindings, batch, accepted);
	}
	static RenderResult SortedSubmit(NativeW3DRenderer &renderer,
		const NativeW3DResources &resources, const LegacyLogicalState &state,
		const NativeDrawPacket &packet, NativeW3DTextureBindingCache &textures,
		NativeW3DSortedBatchBindingCache &bindings, ThreadedSortedDrawBatch *batch = 0,
		const NativeW3DSortedUpload *upload = 0)
	{
		return renderer.SubmitInternal(resources, state, packet, true, &textures, &bindings, batch, upload);
	}
};
} }
#endif
#include "Lib/JobSystem.h"
#include "Lib/NativePerformance.h"
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include "Lib/FrameTimingDiagnostics.h"
#include "Lib/PresentCadence.h"
#ifdef RTS_HAS_PRESENT_CADENCE
#include <functional>
#endif
#include "RenderPipelineStallTrace.h"
#include "ThreadedDrawBytes.h"
#include "ThreadedDrawPadding.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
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
	INSTANCING_CAPS, DRAW_INDEXED_INSTANCED, DRAW_SHADOW_BATCH, DRAW_RIGID_RANGES,
	DRAW_LIT_RIGID_RANGES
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
	// Hold a draw independently of the event gate.
	bool busyDraw;
	int failEvent;
	unsigned int failEventOccurrence, failEventSeen;
	int returnedFailureEvent;
	unsigned int returnedFailureSeen, returnedFailureOccurrence;
	IndexedExecution currentIndexed;
	std::vector<IndexedExecution> indexedExecutions;
	std::vector<LegacyLogicalState> submittedLayoutStates;
	bool captureLayoutBytes = false;
	std::vector<unsigned char> layoutBytes;
	std::vector<LegacyVertexLayout> submittedLayouts;
	std::vector<unsigned int> submittedLayoutMasks;
	std::vector<bool> submittedLayoutInstanced;
	std::vector<TextureBindingExecution> textureBindings;
	std::atomic<bool> busyEntered, busyRelease;
	int gateEvent, watchedEvent;
	bool gateEntered, gateReleased, gateTimedOut, wrongThread;
	bool rigidInstancing;
	unsigned int instancingCapabilityCalls;
	bool rigidRanges = true;
	unsigned int rigidRangeCapabilityCalls = 0;
	bool litRigidRanges = false;
	unsigned int litRangeCapabilityCalls = 0;
	std::vector<std::vector<RenderRigidLightRun>> submittedLights;
	std::vector<std::vector<RenderRigidRange>> submittedRanges;
	std::vector<std::vector<RenderMatrix4>> rangeWorlds;
	RenderResult recoverResult, resizeResult;
	bool resizeReplacesDevice;
	std::vector<std::vector<RenderMatrix4> > instancedWorlds;
	std::vector<IndexedExecution> instancedExecutions;
	std::vector<std::vector<RenderShadowVolume> > shadowBatches;
#if defined(_WIN64)
	bool immutableShadows = true;
	std::vector<float> immutablePositions, immutableTranslations;
#endif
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
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
	NativeW3DRenderer *waitingRenderer = nullptr;
	unsigned int waitingProbes = 0;
#endif
	unsigned int sentMessages, postedMessages;
	bool reentrantRejected;
#ifdef RTS_HAS_PRESENT_CADENCE
	std::function<void()> probePresent;
#endif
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
#if defined(_WIN64)
	ThreadedRenderDevice *forwardedQueue = nullptr;
	int *changeBaseOnQueueQuery = nullptr;
	ThreadedRenderDevice *threadedDevice() override
	{
		if (changeBaseOnQueueQuery) *changeBaseOnQueueQuery = 1000000;
		return forwardedQueue;
	}
#endif
	bool isOperational() const override { return operational; }
	bool supportsShadowBatch() const override { return true; }
#if defined(_WIN64)
	bool supportsImmutableShadowBatch() const override
	{ CHECK(f.owner == std::this_thread::get_id()); return f.immutableShadows; }
#endif
	bool supportsRigidRanges() const override
	{
		CHECK(f.owner == std::this_thread::get_id());
		++f.rigidRangeCapabilityCalls;
		return f.rigidRanges;
	}
	bool supportsLitRigidRanges() const override
	{
		CHECK(f.owner == std::this_thread::get_id());
		++f.litRangeCapabilityCalls;
		return f.litRigidRanges;
	}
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
#ifdef RTS_HAS_PRESENT_CADENCE
		if (f.probePresent) f.probePresent();
#endif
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
		const auto failure = f.returnedFailure(UPDATE);
		if (failure != RENDER_RESULT_OK) return failure;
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
		if (f.captureLayoutBytes)
		{
			const auto *bytes = reinterpret_cast<const unsigned char *>(&state);
			f.layoutBytes.insert(f.layoutBytes.end(), bytes, bytes + sizeof(state));
		}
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
		return f.returnedFailure(INDEX); }
	RenderResult setTexture(unsigned int stage, GpuHandle handle) override
	{ f.event(BIND_TEXTURE); CHECK(!handle.isValid() || handles.isLive(handle));
		f.textureBindings.push_back({stage, handle}); return f.returnedFailure(BIND_TEXTURE); }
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
#if defined(_WIN64)
	RenderResult drawImmutableShadowBatch(const ImmutableShadowDraw *draws, unsigned int count) override
	{
		f.event(DRAW_SHADOW_BATCH);
		CHECK(open && ValidImmutableShadowBatch(draws, count));
		for (unsigned int i = 0; i < count; ++i)
		{
			CHECK(draws[i].geometry->IndexData()[2] == 2);
			f.immutablePositions.push_back(draws[i].geometry->VertexData()[0]);
			f.immutableTranslations.push_back(draws[i].transform[3]);
		}
		return f.returnedFailure(DRAW_SHADOW_BATCH);
	}
#endif
	RenderResult drawShadowBatch(const RenderShadowVolume *volumes, unsigned int count) override
	{
		f.event(DRAW_SHADOW_BATCH);
		CHECK(open && volumes && count >= 2 && count <= RENDER_SHADOW_VOLUME_MAX);
		f.shadowBatches.emplace_back(volumes, volumes + count);
		return f.returnedFailure(DRAW_SHADOW_BATCH);
	}
	RenderResult drawRigidRanges(const RenderMatrix4 *worlds,
		const RenderRigidRange *ranges, unsigned int count) override
	{
		f.event(DRAW_RIGID_RANGES);
		CHECK(open && worlds && ranges && count >= 2 && count <= RENDER_RIGID_INSTANCE_MAX);
		f.submittedRanges.emplace_back(ranges, ranges + count);
		f.rangeWorlds.emplace_back(worlds, worlds + count);
		return f.returnedFailure(DRAW_RIGID_RANGES);
	}
	RenderResult drawLitRigidRanges(const RenderMatrix4 *worlds, const RenderRigidRange *ranges,
		unsigned int count, const RenderRigidLightRun *runs, unsigned int runCount) override
	{
		f.event(DRAW_LIT_RIGID_RANGES);
		CHECK(open && worlds && ranges && ValidRigidLightRuns(runs, runCount, count));
		f.submittedRanges.emplace_back(ranges, ranges + count);
		f.rangeWorlds.emplace_back(worlds, worlds + count);
		f.submittedLights.emplace_back(runs, runs + runCount);
		return f.returnedFailure(DRAW_LIT_RIGID_RANGES);
	}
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
	CHECK(!ThreadedCompletionQueueEmpty(device));
	CHECK(PollThreadedRenderCompletion(device, &completion));
	CHECK(completion.result == expected);
	CHECK(ThreadedCompletionQueueEmpty(device));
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

#ifdef RTS_HAS_PRESENT_CADENCE
namespace cd = rts::cadence;
void PresentCadenceTransport()
{
	const char *name = "RTS_PRESENT_CADENCE";
	const char *previous = std::getenv(name);
	const std::string saved = previous ? previous : "";
	const bool native = rts::performance::UseNativeDefaults();
	ThreadedRenderOptions options;
	options.serial = false;
	rts::performance::UseNativeDefaults() = false;
	CHECK(_putenv_s(name, "2") == 0 && cd::Selected() == cd::Off);
	CHECK(_putenv_s(name, "3") == 0 && cd::Selected() == cd::Off);
	rts::performance::UseNativeDefaults() = true;
	CHECK(_putenv_s(name, "") == 0 && cd::Selected() == cd::Off);
	CHECK(_putenv_s(name, "20") == 0 && cd::Selected() == cd::Off);
	CHECK(_putenv_s(name, "30") == 0 && cd::Selected() == cd::Off);
	CHECK(_putenv_s(name, "3") == 0 && cd::Selected() == cd::Paired);
	const wchar_t *offscreen = L"GGC_BENCHMARK_OFFSCREEN";
	wchar_t prior[MAX_PATH]{};
	const DWORD length = GetEnvironmentVariableW(offscreen, prior, MAX_PATH);
	CHECK(length < MAX_PATH);
	for (const char *option : {"0", "2", "3"}) {
		CHECK(SetEnvironmentVariableW(offscreen, option[0] == '0' ? L"0" : L"1"));
		CHECK(_putenv_s(name, option) == 0);
		Fixture f;
		f.probePresent = [] { CHECK(!cd::Owner::Current()); };
		auto device = Device(f, options);
		EmptyFrame(device.get());
		CHECK(Complete(device.get()).presented);
	}
	CHECK(SetEnvironmentVariableW(offscreen, L"0"));
	// Stop just inside the synchronous backend call, then let the producer
	// authorize the tick (or queue another frame) before probing the queue.
	enum Scenario { Observe, NoTick, Busy, Debt, Trial, Race, Removed, Serial };
	const auto exercise = [&](cd::Mode requested, Scenario scenario) {
		const char *setting = requested == cd::Paired ? "3" : "2";
		CHECK(_putenv_s(name, scenario == Observe ? "1" : setting) == 0);
		options.serial = scenario == Serial;
		Fixture f;
		f.failPresent = scenario == Removed;
		if (!options.serial) f.gateEvent = PRESENT;
		uint64_t sequence = 0, token = 0;
		bool starting = false, done = false;
		auto gate = cd::NoFrame;
		auto outcome = cd::NoWait;
		f.probePresent = [&] {
			const auto *owner = cd::Owner::Current();
			CHECK(owner && owner->wait);
			token = owner->token.id;
			gate = owner->token.gate;
			sequence = owner->sequence;
			LARGE_INTEGER frequency{}, now{};
			CHECK(QueryPerformanceFrequency(&frequency));
			const auto frequencyHz = static_cast<uint64_t>(frequency.QuadPart);
			if (scenario == Observe || scenario == Trial) {
				CHECK(owner->wait(owner->queue, token, 0, frequencyHz, requested) == cd::Expired);
				CHECK(owner->wait(owner->queue, token + 1, UINT64_MAX, frequencyHz, requested) == cd::Expired);
				// A policy from a different device session cannot authorize a hold.
				CHECK(QueryPerformanceCounter(&now));
				const auto other = requested == cd::Paired ? cd::Trial : cd::Paired;
				const auto deadline = static_cast<uint64_t>(now.QuadPart) + frequencyHz / 500;
				const auto mismatch = owner->wait(owner->queue, token, deadline, frequencyHz, other);
				CHECK(mismatch == cd::Diagnostic || mismatch == cd::Expired);
			}
			if (scenario == Race) {
				std::lock_guard<std::mutex> lock(f.mutex);
				starting = true;
				f.changed.notify_all();
			}
			for (unsigned i = 0; i < 4; ++i) {
				CHECK(QueryPerformanceCounter(&now));
				const auto deadline = static_cast<uint64_t>(now.QuadPart) +
					(requested == cd::Paired ? frequencyHz / 500 : frequencyHz * 16 / 10000);
				// Even a caller requesting trial cannot enable waits in observe mode.
				outcome = owner->wait(owner->queue, token, deadline, frequencyHz, requested);
				if (outcome != cd::Expired || scenario == NoTick) break;
			}
			std::lock_guard<std::mutex> lock(f.mutex);
			done = true;
			f.changed.notify_all();
		};
		auto device = Device(f, options);
		ReleaseGate release(f);
		if (scenario == Debt) {
			EmptyFrame(device.get(), false);
			CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
			CHECK(!ThreadedCompletionQueueEmpty(device.get()));
		}
		cd::ProducerFrame frame(cd::Active);
		EmptyFrame(device.get());
		if (scenario != Serial) {
			f.waitForGate();
			if (scenario != NoTick) frame.beginTick(cd::Active);
			if (scenario == Busy) EmptyFrame(device.get(), false);
			f.release();
			if (scenario == Race) {
				std::unique_lock<std::mutex> lock(f.mutex);
				CHECK(f.changed.wait_for(lock, std::chrono::seconds(5), [&] { return starting; }));
				lock.unlock();
				EmptyFrame(device.get(), false);
			}
		}
		{
			std::unique_lock<std::mutex> lock(f.mutex);
			CHECK(f.changed.wait_for(lock, std::chrono::seconds(5), [&] { return done; }));
		}
		CHECK(sequence == (scenario == Debt ? 2u : 1u) && !cd::Owner::Current());
		if (scenario == Serial) CHECK(!token && gate == cd::Serial);
		else CHECK(token && gate == cd::Active && (scenario == NoTick || token == cd::Tick().load()));
		if (scenario == Observe) CHECK(outcome == cd::Diagnostic);
		if (scenario == NoTick) CHECK(outcome == cd::Expired);
		if (scenario == Trial) CHECK(outcome == cd::Held || outcome == cd::NoTimer || outcome == cd::TimedOut);
		if (scenario == Busy || scenario == Debt || scenario == Serial) CHECK(outcome == cd::Pressure);
		// Demand may arrive before the timer arms, during the hold, or after
		// wake. Require exact FIFO results without assuming scheduler latency.
		if (scenario == Race) CHECK(outcome == cd::Pressure || outcome == cd::Interrupted ||
			outcome == cd::Held || outcome == cd::NoTimer || outcome == cd::TimedOut);
		if (scenario == Busy || scenario == Debt || scenario == Race) {
			CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
			ThreadedRenderFrameCompletion completion;
			CHECK(PollThreadedRenderCompletion(device.get(), &completion) && completion.sequence == 1 &&
				completion.presented == (scenario != Debt));
			CHECK(PollThreadedRenderCompletion(device.get(), &completion) && completion.sequence == 2 &&
				completion.presented == (scenario == Debt));
			CHECK(ThreadedCompletionQueueEmpty(device.get()));
		} else if (scenario == Removed) {
			const auto completion = Complete(device.get(), RENDER_RESULT_DEVICE_REMOVED);
			CHECK(completion.outcome.hasDeviceRemoval() &&
				completion.outcome.presentationResult() == RENDER_RESULT_DEVICE_REMOVED);
		} else CHECK(Complete(device.get()).presented);
		CHECK(f.presents == (scenario == Removed ? 0u : 1u) && !f.wrongThread);
	};
	for (auto requested : {cd::Trial, cd::Paired}) {
		for (auto scenario : {Observe, NoTick, Busy, Debt, Trial, Race, Removed, Serial})
			exercise(requested, scenario);
	}
	CHECK(!cd::Tick().load());
	CHECK(SetEnvironmentVariableW(offscreen, length ? prior : nullptr));
	rts::performance::UseNativeDefaults() = native;
	CHECK(_putenv_s(name, saved.c_str()) == 0);
}
#endif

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
	unsigned long long identity = 0, base = 0;
	auto refresh = [&](bool sameBase = false) {
		LegacyShadowSnapshot lease;
		const LegacyLogicalState *state = lease.TryAcquire();
		CHECK(state);
		const auto next = LegacyShadowSnapshot::NonWorldIdentity(*state);
		CHECK(next && next != identity);
		const auto proof = LegacyShadowSnapshot::Proof(*state);
		CHECK(proof.nonWorld == next && proof.base && (proof.base == base) == sameBase);
		base = proof.base;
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
		CHECK(LegacyShadowSnapshot::Proof(*held).base == base);
		CHECK(!LegacyShadowSnapshot::Proof(copy).base);

		world.values[12] = 37.0f;
		CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
		CHECK(TrackLegacyTexturePresence(2, true));
		CHECK(!LegacyShadowSnapshot().TryAcquire());
		bool valid = false;
		const LegacyLogicalState nested = CaptureTrackedLegacyLogicalState(valid);
		CHECK(valid && nested.constants.world.values[12] == 37.0f && nested.texturePresenceMask == 4);
		CHECK(held->constants.world.values[12] == 19.0f && held->texturePresenceMask == 0);
		CHECK(LegacyShadowSnapshot::Proof(*held).base == base);
		CHECK(!LegacyShadowSnapshot::Proof(nested).base);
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
	CHECK(refresh(true).constants.lights[3].enabled);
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
	CHECK(refresh(true).constants.material.specularPower == 7);
	LegacyVertexMaterialState vertexMaterial;
	vertexMaterial.lightingEnable = true;
	TrackValidatedLegacyVertexMaterial(vertexMaterial);
	CHECK(refresh().pipeline.lightingEnable);
	LegacyFogConstants fog;
	fog.enabled = true;
	TrackLegacyFog(fog);
	CHECK(refresh(true).constants.fog.enabled);
	TrackLegacyGlobalAmbient(RenderFloat4(1, 2, 3, 4));
	CHECK(refresh(true).constants.globalAmbient.z == 3);
	LegacyLightState lights[LEGACY_LIGHT_COUNT];
	lights[2].position.y = 6;
	TrackValidatedLegacyLightEnvironment(RenderFloat4(4, 3, 2, 1), lights);
	const auto environment = refresh(true);
	CHECK(environment.constants.lights[2].position.y == 6 && environment.constants.globalAmbient.x == 4);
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

#if defined(_WIN64)
const ImmutableShadowGeometry *ShadowTriangle(float x)
{
	const float points[9] = {x,0,0, 1,0,0, 0,1,0};
	const unsigned short indices[3] = {0,1,2};
	const ImmutableShadowGeometry *geometry = ImmutableShadowGeometry::Create(points, 3, indices, 3);
	CHECK(geometry);
	return geometry;
}

void ImmutableShadowPacketLifetime(bool pins = false)
{
	{
		Fixture f;
		auto device = Device(f);
		CHECK(device->supportsImmutableShadowBatch());
		f.immutableShadows = false; // Replacement may have only a smaller scratch stream.
		f.resizeReplacesDevice = true;
		bool recovered = false;
		CHECK(device->resizeWithRecovery(8, 8, &recovered) == RENDER_RESULT_OK && recovered);
		CHECK(!device->supportsImmutableShadowBatch());
		f.immutableShadows = true;
		CHECK(device->recoverDevice() == RENDER_RESULT_OK && device->supportsImmutableShadowBatch());
		f.recoverResult = RENDER_RESULT_FAILED;
		CHECK(device->recoverDevice() == RENDER_RESULT_FAILED && !device->supportsImmutableShadowBatch());
	}
	const ImmutableShadowGeometry *live = ShadowTriangle(7);
	for (unsigned int serial = 0; serial < 2; ++serial)
	{
		Fixture f;
		ThreadedRenderOptions options;
		options.serial = serial != 0;
		auto device = Device(f, options);
		IRenderContext *ctx = device->immediateContext();
		CHECK(device->supportsImmutableShadowBatch());
		const ImmutableShadowGeometry *retired = ShadowTriangle(-3);
		ImmutableShadowDraw draws[32] = {};
		CHECK(ctx->beginFrame() == RENDER_RESULT_OK);
		// Force payload arena growth with multiple outstanding batches.
		for (unsigned int run = 0; run < 3; ++run)
		{
			for (unsigned int j = 0; j < 32; ++j)
			{
				draws[j].geometry = j % 2 ? live : retired;
				draws[j].transform[3] = float(run * 32 + j);
			}
			CHECK(ctx->drawImmutableShadowBatch(draws, 32) == RENDER_RESULT_OK);
		}
		const unsigned expectedReferences = pins ? 2 : 49;
		CHECK(retired->ReferenceCount() == expectedReferences && live->ReferenceCount() == expectedReferences);
		retired->Release(); // Only the packet owns this geometry now.
		for (auto &draw : draws) draw = {};
		device->PublishPendingDraws();
		CHECK(ctx->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented && !f.wrongThread);
		CHECK(live->ReferenceCount() == 1 && f.immutablePositions.size() == 96);
		for (unsigned int j = 0; j < 96; ++j)
		{
			CHECK(f.immutablePositions[j] == (j % 2 ? 7.f : -3.f));
			CHECK(f.immutableTranslations[j] == float(j));
		}
		if (serial) continue;
		draws[0].geometry = live;
		CHECK(ctx->beginFrame() == RENDER_RESULT_OK);
		CHECK(ctx->drawImmutableShadowBatch(draws, 1) == RENDER_RESULT_OK);
		CHECK(CancelThreadedRenderFrame(device.get(), RENDER_RESULT_FAILED) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get(), RENDER_RESULT_FAILED).presented);
		CHECK(live->ReferenceCount() == 1);

		// A late failure must release even the skipped suffix, with no replay.
		f.returnedFailureEvent = DRAW_SHADOW_BATCH;
		f.returnedFailureOccurrence = 1;
		const size_t previous = f.immutablePositions.size();
		CHECK(ctx->beginFrame() == RENDER_RESULT_OK);
		CHECK(ctx->drawImmutableShadowBatch(draws, 1) == RENDER_RESULT_OK);
		CHECK(ctx->drawImmutableShadowBatch(draws, 1) == RENDER_RESULT_OK);
		CHECK(ctx->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get(), RENDER_RESULT_UNSUPPORTED).presented);
		CHECK(live->ReferenceCount() == 1 && f.immutablePositions.size() == previous + 1);
	}
	{
		std::vector<float> vertices(3 * ImmutableShadowGeometry::MaxVertices);
		std::vector<unsigned short> indices(ImmutableShadowGeometry::MaxIndices);
		const auto block = ImmutableShadowGeometry::Create(vertices.data(), ImmutableShadowGeometry::MaxVertices,
			indices.data(), ImmutableShadowGeometry::MaxIndices);
		CHECK(block);
		const ImmutableShadowDraw draws[2] = {{block, {}}, {live, {}}};
		unsigned int v = 0, i = 0;
		CHECK(ValidImmutableShadowBatch(draws, 1, &v, &i) &&
			v == ImmutableShadowGeometry::MaxVertices && i == ImmutableShadowGeometry::MaxIndices);
		CHECK(!ValidImmutableShadowBatch(draws, 2) && !ValidImmutableShadowBatch(draws, 33));
		CHECK(!ValidImmutableShadowBatch(nullptr, 1) && !ValidImmutableShadowBatch(draws, 0));
		block->Release();
	}
	for (int mode = 0; mode < 3; ++mode)
	{
		Fixture f;
		f.immutableShadows = mode != 0;
		ThreadedRenderOptions options;
		if (mode == 2) options.maxPacketBytes = sizeof(ImmutableShadowDraw) - 1;
		auto device = Device(f, options);
		IRenderContext *ctx = device->immediateContext();
		CHECK(ctx->beginFrame() == RENDER_RESULT_OK);
		ImmutableShadowDraw draw = {};
		draw.geometry = live;
		if (mode == 1) draw.transform[10] = std::numeric_limits<float>::infinity();
		const RenderResult expected = mode == 0 ? RENDER_RESULT_UNSUPPORTED :
			mode == 1 ? RENDER_RESULT_INVALID_ARGUMENT : RENDER_RESULT_OUT_OF_MEMORY;
		CHECK(ctx->drawImmutableShadowBatch(&draw, 1) == expected);
		CHECK(live->ReferenceCount() == 1);
		CHECK(CancelThreadedRenderFrame(device.get(), expected) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get(), expected).presented && f.immutablePositions.empty());
	}
	live->Release();
}

#if defined(RTS_RENDERER_HAS_D3D11)
void ImmutableShadowSubmission()
{
	Fixture f;
	auto device = Device(f);
	NativeW3DRenderer renderer;
	CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device.get()) == RENDER_RESULT_OK);
	NativeW3DResources resources;
	CHECK(resources.Bind(&renderer) == RENDER_RESULT_OK);
	const ImmutableShadowGeometry *geometry = ShadowTriangle(7);
	ImmutableShadowDraw draw = {geometry, {1,2,3,4, 5,6,7,8, 9,10,11,12}};
	const float expected[16] = {1,5,9,0, 2,6,10,0, 3,7,11,0, 4,8,12,1};
	LegacyLogicalState state;
	state.pipeline.depthStencil.stencilEnable = true;
	state.pipeline.depthStencil.depthWrite = false;
	state.pipeline.blend.colorWriteMask = 0;
	GpuHandle textures[LEGACY_TEXTURE_STAGE_COUNT];
	CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
	auto submit = [&] { return renderer.SubmitImmutableShadowVolumes(resources, state, textures, &draw, 1); };
	CHECK(submit() == RENDER_RESULT_INVALID_ARGUMENT); // final world does not match
	state.constants.world = ImmutableShadowWorld(draw);
	state.pipeline.alphaTestEnable = true;
	CHECK(submit() == RENDER_RESULT_UNSUPPORTED);
	state.pipeline.alphaTestEnable = false;
	CHECK(geometry->ReferenceCount() == 1);
	CHECK(submit() == RENDER_RESULT_OK);
	draw.transform[3] = 123.f;
	CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
	const auto done = Complete(device.get());
	CHECK(done.presented && !done.resourceFailure && !f.wrongThread);
	CHECK(resources.PublishThreadedCompletion(done.sequence, false) == RENDER_RESULT_OK);
	CHECK(f.submittedLayouts.size() == 1 && f.layoutValue.stride == 12 &&
		f.layoutValue.elementCount == 1 && !f.layoutValue.preTransformed &&
		f.layoutValue.elements[0].semantic == RENDER_VERTEX_SEMANTIC_POSITION &&
		f.layoutValue.elements[0].format == RENDER_VERTEX_DATA_FLOAT3);
	CHECK(std::memcmp(f.layoutState.constants.world.values, expected, sizeof(expected)) == 0);
	CHECK(f.topologies.size() == 1 && f.topologies[0] == RENDER_PRIMITIVE_TRIANGLE_LIST);
	CHECK(f.immutableTranslations.size() == 1 && f.immutableTranslations[0] == 4.f);
	CHECK(geometry->ReferenceCount() == 1);
	geometry->Release();
	CHECK(resources.Shutdown() == RENDER_RESULT_OK && renderer.Shutdown() == RENDER_RESULT_OK);
}

#if defined(_M_X64) || defined(__x86_64__)
void ImmutableShadowPacketPairs(bool pins = false)
{
	enum Case { Normal, Serial, ChangedTopology, CommandSplit, ByteSplit, Latched, Cancel, LayoutFailure, DrawFailure };
	for (Case scenario : { Normal, Serial, ChangedTopology, CommandSplit, ByteSplit, Latched, Cancel,
		LayoutFailure, DrawFailure })
	{
		std::vector<int> control;
		size_t controlBytes = 0;
		for (int mode : { 0, 1, 2 })
		{
			Fixture f;
			ThreadedRenderOptions options;
			const bool direct = mode != 0;
			options.shadowPacket = direct;
			options.shadowLayout = mode == 2;
			options.resourceCapacity = 64;
			options.packetAppend = options.serial = scenario == Serial;
			if (scenario == CommandSplit) options.maxPacketCommands = 1;
			if (scenario == ByteSplit) options.maxPacketBytes = sizeof(LegacyLogicalState) + sizeof(LegacyVertexLayout);
			// Fail on a world-only change after both arenas have grown.
			if (scenario == LayoutFailure) { f.failEvent = LAYOUT; f.failEventOccurrence = 10; }
			if (scenario == DrawFailure) { f.returnedFailureEvent = DRAW_SHADOW_BATCH; f.returnedFailureOccurrence = 10; }
			auto device = Device(f, options);
			NativeW3DRenderer renderer;
			CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device.get()) == RENDER_RESULT_OK);
			NativeW3DResources resources;
			CHECK(resources.Bind(&renderer) == RENDER_RESULT_OK);

			const unsigned int last = LEGACY_TEXTURE_STAGE_COUNT - 1;
			GpuHandle textures[LEGACY_TEXTURE_STAGE_COUNT];
			TextureDescriptor texture; texture.width = texture.height = 1; texture.format = RENDER_FORMAT_R8G8B8A8_UNORM;
			unsigned int pixel = 0xffffffff; TextureSubresourceData data;
			data.data = &pixel; data.rowPitch = data.slicePitch = sizeof(pixel);
			CHECK(resources.CreateTexture(texture, &data, 1, &textures[last]) == RENDER_RESULT_OK);
			CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
			LegacyLogicalState state;
			state.pipeline.depthStencil.stencilEnable = true;
			state.pipeline.depthStencil.depthWrite = false;
			state.pipeline.blend.colorWriteMask = 0;
			state.texturePresenceMask = 1U << last;
			const auto *geometry = ShadowTriangle(7);
			ImmutableShadowDraw draws[32] = {};
			CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
			if (scenario == Latched)
				CHECK(device->immediateContext()->setTexture(LEGACY_TEXTURE_STAGE_COUNT, GpuHandle()) ==
					RENDER_RESULT_INVALID_ARGUMENT);
			const auto submit = [&] { return renderer.SubmitImmutableShadowVolumes(resources, state, textures, draws, 32); };
			for (unsigned int run = 0; run < 12; ++run)
			{
				if (scenario == ChangedTopology)
					CHECK(device->immediateContext()->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_LIST) == RENDER_RESULT_OK);
				for (unsigned int i = 0; i < 32; ++i)
				{
					draws[i].geometry = geometry;
					draws[i].transform[3] = float(32 * run + i);
				}
				state.constants.world = ImmutableShadowWorld(draws[31]);
				state.constants.material.specularPower = float(run < 8 ? run : 8);
				if (run == 5)
				{
					draws[30].transform[11] = std::numeric_limits<float>::infinity();
					CHECK(submit() == RENDER_RESULT_INVALID_ARGUMENT);
					draws[30].transform[11] = 0;
					textures[last] = GpuHandle();
					CHECK(submit() == RENDER_RESULT_INVALID_ARGUMENT);
					state.texturePresenceMask = 0;
				}
				CHECK(submit() == RENDER_RESULT_OK);
			}
			if (scenario != CommandSplit && scenario != ByteSplit)
				CHECK(geometry->ReferenceCount() == (pins ? 2u : 1u + 12 * 32));
			for (auto &draw : draws) draw = {};
			if (scenario == Cancel) CHECK(renderer.CancelThreadedFrame(RENDER_RESULT_FAILED) == RENDER_RESULT_OK);
			else if (scenario == Latched) CHECK(renderer.EndFrame(true) == RENDER_RESULT_INVALID_ARGUMENT);
			else CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
			const RenderResult expected = scenario == Latched ? RENDER_RESULT_INVALID_ARGUMENT :
				scenario == DrawFailure ? RENDER_RESULT_UNSUPPORTED :
				(scenario == LayoutFailure || scenario == Cancel) ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
			const auto done = Complete(device.get(), expected);
			CHECK(done.presented == (expected == RENDER_RESULT_OK) && !done.resourceFailure && !f.wrongThread);
			CHECK(resources.PublishThreadedCompletion(done.sequence, false) == RENDER_RESULT_OK);
			CHECK(geometry->ReferenceCount() == 1);
			geometry->Release();

			const unsigned int executed = scenario == Cancel || scenario == Latched ? 0 : scenario == LayoutFailure ? 9 :
				scenario == DrawFailure ? 10 : 12;
			CHECK(f.immutableTranslations.size() == 32 * executed && f.submittedLayoutStates.size() == executed);
			for (unsigned int run = 0; run < executed; ++run)
			{
				CHECK(f.submittedLayoutStates[run].constants.world.values[12] == float(32 * run + 31));
				CHECK(f.submittedLayoutStates[run].constants.material.specularPower == float(run < 8 ? run : 8));
				CHECK(f.submittedLayoutMasks[run] == (run < 5 ? 1U << last : 0));
				for (unsigned int i = 0; i < 32; ++i)
					CHECK(f.immutableTranslations[32 * run + i] == float(32 * run + i));
			}
			ThreadedRenderMetrics metrics;
			CHECK(GetThreadedRenderMetrics(device.get(), &metrics));
			const bool hit = direct && scenario != Latched && scenario != ChangedTopology &&
				scenario != CommandSplit && scenario != ByteSplit;
			CHECK((metrics.directShadowBatches > 0) == hit);
			CHECK(metrics.shadowLayoutPatches == (hit && options.shadowLayout ? 3 : 0));
			CHECK(metrics.directShadowBatches <= 10); // First bindings and texture removal need real setters.
			CHECK(std::count(f.events.begin(), f.events.end(), VERTEX) == 0 &&
				std::count(f.events.begin(), f.events.end(), INDEX) == 0);
			if (!direct) { control = f.events; controlBytes = metrics.peakPacketBytes; }
			else CHECK(control == f.events && controlBytes == metrics.peakPacketBytes);
			CHECK(resources.Shutdown() == RENDER_RESULT_OK && renderer.Shutdown() == RENDER_RESULT_OK);
		}
	}
}

size_t ImmutableShadowLayoutSplits(bool patches)
{
	Fixture f;
	f.captureLayoutBytes = true;
	ThreadedRenderOptions options;
	options.shadowPacket = options.packetAppend = true;
	options.shadowLayout = patches;
	options.resourceCapacity = 16;
	options.maxFramesInFlight = 2;
	constexpr size_t layoutBytes = sizeof(LegacyLogicalState) + sizeof(LegacyVertexLayout);
	constexpr unsigned int pairs = 20;
	options.maxPacketBytes = pairs * (layoutBytes + sizeof(ImmutableShadowDraw)) + layoutBytes;
	auto device = Device(f, options);
	NativeW3DRenderer renderer;
	CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device.get()) == RENDER_RESULT_OK);
	NativeW3DResources resources;
	CHECK(resources.Bind(&renderer) == RENDER_RESULT_OK);
	const auto *geometry = ShadowTriangle(7);
	ImmutableShadowDraw draw = {geometry, {}};
	GpuHandle textures[LEGACY_TEXTURE_STAGE_COUNT];
	LegacyLogicalState state;
	state.pipeline.depthStencil.stencilEnable = true;
	state.pipeline.depthStencil.depthWrite = false;
	state.pipeline.blend.colorWriteMask = 0;
	std::vector<unsigned char> expected;
	auto remember = [&](const LegacyLogicalState &value) {
		const auto *bytes = reinterpret_cast<const unsigned char *>(&value);
		expected.insert(expected.end(), bytes, bytes + sizeof(value));
	};
	// Each group exactly fills one packet. Recycle the two slots within a
	// frame and again across frames, including an intervening ordinary layout.
	for (unsigned int frame = 0; frame < 2; ++frame)
	{
		if (frame) CHECK(device->recoverDevice() == RENDER_RESULT_OK && device->supportsImmutableShadowBatch());
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		for (unsigned int group = 0; group < 4; ++group)
		{
			for (unsigned int i = 0; i < pairs; ++i)
			{
				draw.transform[3] = float(frame * 1000 + group * 100 + i);
				draw.transform[7] = i % 2 ? -0.f : 0.f;
				state.constants.world = ImmutableShadowWorld(draw);
				if (i == 5) state.pipeline.textureFactor ^= 1;
				if (i == 7) state.constants.view.values[1] = group % 2 ? 0.f : -0.f;
				if (i == 10) state.constants.material.specularPower += 1.f;
				if (i == 12) state.constants.pixelShaderConstants[LEGACY_PIXEL_CONSTANT_COUNT - 1].w += 1.f;
				if (i == 14)
				{
					LegacyLogicalState other;
					other.constants.world.values[12] = -9.f;
					LegacyVertexLayout layout;
					layout.stride = 24;
					layout.elementCount = 2;
					layout.elements[1].byteOffset = 12;
					remember(other);
					CHECK(device->immediateContext()->setLegacyStateForLayout(other, layout, 3) == RENDER_RESULT_OK);
				}
				remember(state);
				CHECK(renderer.SubmitImmutableShadowVolumes(resources, state, textures, &draw, 1) == RENDER_RESULT_OK);
			}
		}
		state.constants.world.values[0] = 99.f;
		CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
		const auto done = Complete(device.get());
		CHECK(done.presented && !done.resourceFailure && !f.wrongThread);
		CHECK(resources.PublishThreadedCompletion(done.sequence, false) == RENDER_RESULT_OK);
		CHECK(geometry->ReferenceCount() == 1 && f.layoutBytes == expected);
	}
	CHECK(f.submittedLayouts.size() == 8 * (pairs + 1));
	for (size_t i = 0; i < f.submittedLayouts.size(); ++i)
	{
		const auto &layout = f.submittedLayouts[i];
		const bool other = i % (pairs + 1) == 14;
		CHECK(layout.stride == (other ? 24 : 12) && layout.elementCount == (other ? 2 : 1));
		CHECK(f.submittedLayoutMasks[i] == (other ? 3 : 0));
	}
	ThreadedRenderMetrics metrics;
	CHECK(GetThreadedRenderMetrics(device.get(), &metrics));
	CHECK((metrics.shadowLayoutPatches > 0) == patches && metrics.shadowLayoutPatches < metrics.directShadowBatches);
	geometry->Release();
	CHECK(resources.Shutdown() == RENDER_RESULT_OK && renderer.Shutdown() == RENDER_RESULT_OK);
	return metrics.peakPacketBytes; // Includes command storage as well as charged payload.
}
#endif
#endif
#endif

void ShadowBatchOrderAndOwnership()
{
	for (unsigned int serial = 0; serial < 2; ++serial)
	{
		Fixture f;
		ThreadedRenderOptions options;
		options.serial = serial != 0;
		auto device = Device(f, options);
		CHECK(device->supportsShadowBatch());
		LegacyLogicalState state;
		state.pipeline.depthStencil.stencilEnable = true;
		state.pipeline.depthStencil.depthWrite = false;
		state.pipeline.blend.colorWriteMask = 0;
		ThreadedShadowDraw draw(state);
		const unsigned int size = RENDER_SHADOW_VOLUME_MAX;
		const float vertices[9 * size] = {};
		unsigned short indices[3 * size];
		for (unsigned int i = 0; i < 3 * size; ++i) indices[i] = static_cast<unsigned short>(i % 3);
		BufferDescriptor vb, ib;
		vb.byteCount = sizeof(vertices); vb.binding = RENDER_BUFFER_VERTEX; vb.usage = RENDER_USAGE_IMMUTABLE;
		ib.byteCount = sizeof(indices); ib.binding = RENDER_BUFFER_INDEX; ib.usage = RENDER_USAGE_IMMUTABLE;
		CHECK(device->createBuffer(vb, vertices, sizeof(vertices), &draw.shared.vertexBuffer) == RENDER_RESULT_OK);
		CHECK(device->createBuffer(ib, indices, sizeof(indices), &draw.shared.indexBuffer) == RENDER_RESULT_OK);
		draw.shared.vertexStride = draw.shared.layout.stride = 12;
		draw.shared.layout.elementCount = 1;
		draw.shared.layout.elements[0].semantic = RENDER_VERTEX_SEMANTIC_POSITION;
		draw.shared.layout.elements[0].format = RENDER_VERTEX_DATA_FLOAT3;
		draw.shared.indexCount = 3;
		draw.count = size;
		for (unsigned int i = 0; i < size; ++i)
		{
			RenderShadowVolume &v = draw.volumes[i];
			v.vertexCount = v.indexCount = 3;
			v.vertexStart = v.indexStart = 3 * (size - 1 - i);
			v.world.values[12] = static_cast<float>(i);
		}
		draw.shared.state.constants.world = draw.volumes[size - 1].world;
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw.shared) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedShadowDraw(device.get(), draw) == RENDER_RESULT_OK);
		draw.volumes[size - 1].world.values[12] = draw.shared.state.constants.world.values[12] = -3.25f;
		CHECK(SubmitThreadedShadowDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw.shared) == RENDER_RESULT_OK);
		draw.volumes[0].world.values[12] = 777;
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented && !f.wrongThread);
		CHECK(f.shadowBatches.size() == 2 && f.indexedExecutions.size() == 2);
		for (unsigned int j = 0; j < 2; ++j)
		{
			CHECK(f.shadowBatches[j].size() == size);
			for (unsigned int i = 0; i < size; ++i)
			{
				const RenderShadowVolume &v = f.shadowBatches[j][i];
				CHECK(v.vertexStart == 3 * (size - 1 - i) && v.indexStart == v.vertexStart);
				CHECK(v.world.values[12] == (j && i == size - 1 ? -3.25f : static_cast<float>(i)));
			}
		}
		CHECK(f.indexedExecutions.back().state.constants.world.values[12] == -3.25f);
		if (!serial)
		{
			// An accepted backend failure suppresses subsequent work. Never
			// replay part of a stencil batch or issue the following draw.
			f.events.clear();
			f.returnedFailureEvent = DRAW_SHADOW_BATCH;
			f.returnedFailureOccurrence = 1;
			CHECK(context->beginFrame() == RENDER_RESULT_OK);
			CHECK(SubmitThreadedShadowDraw(device.get(), draw) == RENDER_RESULT_OK);
			CHECK(SubmitThreadedIndexedDraw(device.get(), draw.shared) == RENDER_RESULT_OK);
			CHECK(context->endFrame() == RENDER_RESULT_OK);
			CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
			CHECK(!Complete(device.get(), RENDER_RESULT_UNSUPPORTED).presented);
			CHECK(f.shadowBatches.size() == 3 && f.indexedExecutions.size() == 2);
		}
	}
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

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && defined(RTS_RENDERER_HAS_D3D11)
void AttachedOwnerReadiness()
{
	using Access = NativeW3DRecoveryTestAccess;
	for (bool enabled : {false, true})
	{
		Fixture f;
		ThreadedRenderOptions options;
		options.ownerView = enabled;
		options.drawPages = enabled;
		options.resourceCapacity = 64;
		auto device = Device(f, options);
		NativeW3DRenderer renderer;
		CHECK(Access::Attach(renderer, device.get()) == RENDER_RESULT_OK);
#if defined(_CPPRTTI) || defined(__cpp_rtti)
		const bool bound = enabled;
#else
		const bool bound = false;
#endif
		CHECK(Access::HasOwnerView(renderer) == bound);
		CHECK(Access::HasDrawPages(renderer) == bound);
		CHECK(renderer.IsInitialized() && renderer.IsBackendOperational() && Access::Ready(renderer, true));
		NativeW3DResources resources(8);
		CHECK(Access::CommandOwner(renderer, resources, false, false));
		CHECK(resources.Bind(&renderer) == RENDER_RESULT_OK);
		CHECK(Access::CommandOwner(renderer, resources, true, bound));
		GpuHandle textures[LEGACY_TEXTURE_STAGE_COUNT];
		NativeW3DTextureRetention pins[LEGACY_TEXTURE_STAGE_COUNT];
		CHECK(resources.MatchesRetainedTextures(textures, pins));

		// The view cannot confer authority on a second producer, or be
		// invalidated by a failed foreign close.
		bool rejected = false;
		std::thread foreign([&] {
			rejected = Access::CommandOwner(renderer, resources, false, false) &&
				!resources.MatchesRetainedTextures(textures, pins) &&
				!Access::Ready(renderer) && !renderer.IsInitialized() &&
				!renderer.IsBackendOperational() &&
				Access::State(renderer)->BeginShutdown() == RENDER_RESULT_INVALID_ARGUMENT;
		});
		foreign.join();
		CHECK(rejected && Access::HasOwnerView(renderer) == bound && Access::Ready(renderer));

		EmptyFrame(device.get());
		EmptyFrame(device.get());
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		ThreadedRenderFrameCompletion completion;
		for (unsigned int i = 1; i <= 2; ++i)
		{
			CHECK(!Access::Ready(renderer) && !Access::Ready(renderer, true) && renderer.IsInitialized());
			CHECK(Access::CommandOwner(renderer, resources, true, bound, false));
			CHECK(PollThreadedRenderCompletion(device.get(), &completion) && completion.sequence == i);
		}
		CHECK(Access::Ready(renderer, true));

		// Same wrapper, changed underlying backend and capability publication.
		f.rigidInstancing = false;
		CHECK(device->recoverDevice() == RENDER_RESULT_OK);
		CHECK(Access::Ready(renderer) && !Access::Ready(renderer, true) && !renderer.SupportsRigidInstancing());
		f.rigidInstancing = true;
		f.resizeReplacesDevice = true;
		bool replaced = false;
		CHECK(device->resizeWithRecovery(8, 8, &replaced) == RENDER_RESULT_OK && replaced);
		CHECK(Access::Ready(renderer, true) && renderer.SupportsRigidInstancing());
		f.recoverResult = RENDER_RESULT_FAILED;
		CHECK(device->recoverDevice() == RENDER_RESULT_FAILED);
		CHECK(!renderer.IsInitialized() && !renderer.IsBackendOperational() && !Access::Ready(renderer));
		CHECK(Access::CommandOwner(renderer, resources, true, bound, false));
		f.recoverResult = RENDER_RESULT_OK;
		CHECK(device->recoverDevice() == RENDER_RESULT_OK && Access::Ready(renderer, true));

		Fixture alternate;
		FakeBackend proxy(alternate);
		RenderDeviceParameters parameters; parameters.backend = RENDER_BACKEND_D3D11;
		CHECK(proxy.initialize(parameters) == RENDER_RESULT_OK);
		CHECK(Access::Replace(renderer, &proxy) == RENDER_RESULT_OK && !Access::HasOwnerView(renderer));
		CHECK(Access::CommandOwner(renderer, resources, true, false));
		CHECK(!Access::HasDrawPages(renderer));
		CHECK(Access::Replace(renderer, device->immediateContext()) == RENDER_RESULT_OK);
		CHECK(Access::CommandOwner(renderer, resources, true, bound));
		CHECK(Access::HasDrawPages(renderer) == bound);
		CHECK(Access::HasOwnerView(renderer) == bound && Access::Ready(renderer, true));
		CHECK(Access::Replace(renderer, nullptr) == RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(Access::HasOwnerView(renderer) == bound && Access::Ready(renderer, true));

		// Forwarding the real producer queue must never bypass proxy callbacks.
		NativeW3DRenderer forwarded;
		proxy.forwardedQueue = device->threadedDevice();
		CHECK(Access::Attach(forwarded, &proxy) == RENDER_RESULT_OK && !Access::HasOwnerView(forwarded));
		CHECK(Access::CommandOwner(forwarded, resources, true, false));
		CHECK(!Access::HasDrawPages(forwarded));
		alternate.rigidInstancing = false;
		CHECK(Access::Ready(forwarded) && !Access::Ready(forwarded, true));
		CHECK(alternate.instancingCapabilityCalls == 1);
		proxy.shutdown();
		CHECK(!forwarded.IsInitialized() && !Access::Ready(forwarded, true));
		CHECK(alternate.instancingCapabilityCalls == 1);
		CHECK(forwarded.Shutdown() == RENDER_RESULT_OK);
		CHECK(Access::State(renderer)->BeginShutdown() == RENDER_RESULT_OK);
		CHECK(Access::CommandOwner(renderer, resources, true, false));
		CHECK(!resources.MatchesRetainedTextures(textures, pins));
		CHECK(resources.Shutdown() == RENDER_RESULT_OK);
		CHECK(Access::CommandOwner(renderer, resources, false, false));
		CHECK(!Access::HasDrawPages(renderer));
		CHECK(!Access::HasOwnerView(renderer) && !Access::Ready(renderer) && !renderer.IsInitialized());
		device.reset();
		CHECK(!renderer.IsBackendOperational() && !Access::Ready(renderer, true));
		CHECK(renderer.Shutdown() == RENDER_RESULT_OK && !f.wrongThread);
	}
}

// Time isolated facade probes, excluding creation, handoff and GPU work.
// Alternate both orders so either mode can run after warm-up.
void BenchmarkOwnerView()
{
	using Access = NativeW3DRecoveryTestAccess;
	for (bool enabled : {false, true, true, false})
	{
		Fixture f;
		ThreadedRenderOptions options;
		options.ownerView = enabled;
		options.resourceCapacity = 64;
		auto device = Device(f, options);
		NativeW3DRenderer renderer;
		CHECK(Access::Attach(renderer, device.get()) == RENDER_RESULT_OK);
		const auto measure = [&](const char *label, auto probe) {
			constexpr unsigned int calls = 2000000;
			for (unsigned int i = 0; i < 100000; ++i) CHECK(probe());
			const auto start = std::chrono::steady_clock::now();
			unsigned int accepted = 0;
			for (unsigned int i = 0; i < calls; ++i) accepted += probe();
			const auto elapsed = std::chrono::steady_clock::now() - start;
			CHECK(accepted == calls);
			std::printf("owner_view=%d bound=%d probe=%s calls=%u ns_per_call=%.3f\n",
				enabled, Access::HasOwnerView(renderer), label, calls,
				std::chrono::duration<double, std::nano>(elapsed).count() / calls);
		};
		measure("empty", [&] { return Access::Ready(renderer); });
		measure("rigid", [&] { return Access::Ready(renderer, true); });
		measure("initialized", [&] { return renderer.IsInitialized(); });
		CHECK(renderer.Shutdown() == RENDER_RESULT_OK);
	}
}
#endif

void DrawCapabilitiesAfterResizeRetry()
{
	for (bool serial : {false, true})
	{
		Fixture f;
		f.litRigidRanges = true;
		ThreadedRenderOptions options;
		options.serial = serial;
		options.resourceCapacity = 64;
		auto device = Device(f, options);
		bool recovered = false;
		auto check = [&](bool available, unsigned int queries) {
			CHECK(device->supportsRigidInstancing() == available && f.instancingCapabilityCalls == queries);
			CHECK(device->supportsRigidRanges() == available && f.rigidRangeCapabilityCalls == queries);
			CHECK(device->supportsLitRigidRanges() == available && f.litRangeCapabilityCalls == queries);
			CHECK(device->supportsShadowBatch() == available);
#if defined(_WIN64)
			CHECK(device->supportsImmutableShadowBatch() == available);
#endif
		};
		check(true, 1);
		f.resizeResult = RENDER_RESULT_FAILED;
		CHECK(device->resizeWithRecovery(8, 8, &recovered) == RENDER_RESULT_FAILED && !recovered);
		CHECK(device->isOperational());
		check(false, 1);
		f.resizeResult = RENDER_RESULT_OK;
		// A minimized-window notification cannot reopen draw admission.
		CHECK(device->resizeWithRecovery(0, 0, &recovered) == RENDER_RESULT_OK && !recovered);
		check(false, 1);
		CHECK(device->resizeWithRecovery(16, 16, &recovered) == RENDER_RESULT_OK && !recovered);
		check(true, 2);
		CHECK(device->resizeWithRecovery(24, 24, &recovered) == RENDER_RESULT_OK && !recovered);
		check(true, 2);
		// Refreshing capabilities does not acknowledge the original failure.
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_FAILED);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK && !f.wrongThread);
	}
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

ThreadedRigidRangeDraw RangeRecord(IRenderDevice *device, RenderUsage usage = RENDER_USAGE_IMMUTABLE)
{
	LegacyLogicalState state;
	state.constants.world.values[0] = 21.0f;
	ThreadedRigidRangeDraw draw(state);
	const float vertices[28] = {};
	const unsigned short indices[] = {0, 0, 1, 2, 5, 6, 7};
	BufferDescriptor vb, ib;
	vb.byteCount = sizeof(vertices); vb.binding = RENDER_BUFFER_VERTEX; vb.usage = usage;
	ib.byteCount = sizeof(indices); ib.binding = RENDER_BUFFER_INDEX; ib.usage = usage;
	CHECK(device->createBuffer(vb, vertices, sizeof(vertices), &draw.shared.vertexBuffer) == RENDER_RESULT_OK);
	CHECK(device->createBuffer(ib, indices, sizeof(indices), &draw.shared.indexBuffer) == RENDER_RESULT_OK);
	draw.shared.vertexStride = draw.shared.layout.stride = 16;
	draw.shared.layout.elementCount = 2;
	draw.shared.layout.elements[1].byteOffset = 12;
	draw.shared.vertexOffset = 16;
	draw.shared.indexOffset = 2;
	draw.shared.indexCount = 3;
	draw.count = 2;
	for (unsigned int i = 0; i < RENDER_RIGID_INSTANCE_MAX; ++i)
	{
		draw.worlds[i] = state.constants.world;
		draw.worlds[i].values[0] += static_cast<float>(i);
		draw.ranges[i] = i % 2 ? RenderRigidRange{3, 0, 5, 3, 3, -2} :
			RenderRigidRange{3, 0, 0, 3, 0, 0};
	}
	return draw;
}

void RigidRangeOrderOwnershipAndBytes()
{
	for (unsigned int serial = 0; serial < 2; ++serial)
	for (unsigned int split = 0; split < 2; ++split)
	{
		Fixture f;
		ThreadedRenderOptions options; options.serial = serial != 0;
		if (split) options.maxPacketCommands = 1;
		auto device = Device(f, options);
		const size_t commandBytes = EmptyPacketBytes(device.get());
		auto draw = RangeRecord(device.get());
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRigidRangeDraw(device.get(), draw) == RENDER_RESULT_OK);
		draw.count = RENDER_RIGID_INSTANCE_MAX;
		draw.shared.state.constants.world.values[0] = draw.worlds[0].values[0] = 73.0f;
		CHECK(SubmitThreadedRigidRangeDraw(device.get(), draw) == RENDER_RESULT_OK);
		draw.shared.state.constants.world.values[0] = 21.0f;
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw.shared) == RENDER_RESULT_OK);
		for (unsigned int i = 0; i < draw.count; ++i)
		{
			draw.worlds[i].values[0] = -1.0f;
			draw.ranges[i].indexCount = 0;
		}
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented && !f.wrongThread);
		CHECK(f.submittedLayoutInstanced == std::vector<bool>({true, true, false}));
		CHECK(f.submittedLayoutStates[0].constants.world.values[0] == 21.0f &&
			f.submittedLayoutStates[1].constants.world.values[0] == 73.0f &&
			f.submittedLayoutStates[2].constants.world.values[0] == 21.0f);
		CHECK(f.currentIndexed.vertexOffset == 16 && f.currentIndexed.indexOffset == 2);
		CHECK(f.submittedRanges.size() == 2 && f.rangeWorlds.size() == 2);
		for (unsigned int batch = 0; batch < 2; ++batch)
		{
			const unsigned int count = batch ? RENDER_RIGID_INSTANCE_MAX : 2;
			CHECK(f.submittedRanges[batch].size() == count && f.rangeWorlds[batch].size() == count);
			for (unsigned int i = 0; i < count; ++i)
			{
				const auto &range = f.submittedRanges[batch][i];
				CHECK(range.startIndex == (i % 2) * 3 && range.indexCount == 3 &&
					range.baseVertex == (i % 2 ? -2 : 0) && range.minimumVertexIndex == (i % 2) * 5);
				CHECK(f.rangeWorlds[batch][i].values[0] == (batch && !i ? 73.0f : 21.0f + i));
			}
		}
		if (!split)
		{
			ThreadedRenderMetrics metrics;
			CHECK(GetThreadedRenderMetrics(device.get(), &metrics));
			CHECK(metrics.peakPacketBytes == 4 * commandBytes + 3 * sizeof(ThreadedIndexedDraw) +
				(2 + RENDER_RIGID_INSTANCE_MAX) * (sizeof(RenderMatrix4) + sizeof(RenderRigidRange)) -
				2 * sizeof(LegacyLogicalState) + sizeof(RenderMatrix4));
		}
	}
}

void RigidRangeAdmissionAndCapabilities()
{
	Fixture f;
	auto device = Device(f);
	auto draw = RangeRecord(device.get());
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	auto context = device->immediateContext();
	CHECK(SubmitThreadedRigidRangeDraw(nullptr, draw) == RENDER_RESULT_UNSUPPORTED);
	CHECK(SubmitThreadedRigidRangeDraw(device.get(), draw) == RENDER_RESULT_INVALID_ARGUMENT);
	for (unsigned int bad = 0; bad < 22; ++bad)
	{
		auto invalid = draw;
		auto &tail = invalid.ranges[1];
		switch (bad)
		{
		case 0: invalid.count = 1; break;
		case 1: invalid.count = RENDER_RIGID_INSTANCE_MAX + 1; break;
		case 2: invalid.shared.indexCount = 6; break;
		case 3: invalid.shared.startIndex = 3; break;
		case 4: invalid.shared.baseVertex = 1; break;
		case 5: invalid.shared.bindIndexBuffer = false; break;
		case 6: invalid.shared.useVertexFormat = true; break;
		case 7: invalid.shared.indexFormat = RENDER_FORMAT_R32_UINT; break;
		case 8: invalid.shared.indexOffset = 1; break;
		case 9: invalid.shared.topology = RENDER_PRIMITIVE_TRIANGLE_STRIP; break;
		case 10: tail.indexCount = 2; break;
		case 11: tail.startIndex = ~0U; break;
		case 12: tail.baseVertex = -6; break;
		case 13: tail.vertexCount = 4; break;
		case 14: tail.vertexCount = 0; break;
		case 15: tail.minimumVertexIndex = 65535; tail.baseVertex = -65535; break;
		case 16: invalid.shared.texturePresenceMask = 1; break;
		case 17: invalid.worlds[0].values[0] = 0; break;
		case 18: invalid.shared.vertexBuffer = GpuHandle(draw.shared.vertexBuffer.index(),
			draw.shared.vertexBuffer.generation() + 1); break;
		case 19: invalid.shared.indexBuffer = draw.shared.vertexBuffer; break;
		case 20: invalid.worlds[1].values[0] = 0; break;
		case 21: invalid.worlds[1].values[13] = std::numeric_limits<float>::infinity(); break;
		}
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRigidRangeDraw(device.get(), invalid) == RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(CancelThreadedRenderFrame(device.get(), RENDER_RESULT_INVALID_ARGUMENT) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT).presented);
	}
	CHECK(f.submittedLayouts.empty() && f.submittedRanges.empty());
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	RenderResult other = RENDER_RESULT_OK;
	std::thread wrongProducer([&] { other = SubmitThreadedRigidRangeDraw(device.get(), draw); });
	wrongProducer.join();
	CHECK(other == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	CHECK(!Complete(device.get()).presented && f.submittedRanges.empty());
	CHECK(device->supportsRigidRanges() && f.rigidRangeCapabilityCalls == 1);
	f.rigidRanges = false;
	bool recovered = false;
	CHECK(device->resizeWithRecovery(8, 8, &recovered) == RENDER_RESULT_OK && !recovered);
	CHECK(device->supportsRigidRanges() && f.rigidRangeCapabilityCalls == 1);
	f.resizeReplacesDevice = true;
	CHECK(device->resizeWithRecovery(8, 8, &recovered) == RENDER_RESULT_OK && recovered);
	CHECK(!device->supportsRigidRanges() && device->supportsRigidInstancing() && f.rigidRangeCapabilityCalls == 2);
	context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRigidRangeDraw(device.get(), draw) == RENDER_RESULT_UNSUPPORTED);
	CHECK(SubmitThreadedIndexedDraw(device.get(), draw.shared) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	CHECK(!Complete(device.get()).presented && f.indexedExecutions.size() == 1 && f.submittedRanges.empty());
	f.rigidRanges = true;
	CHECK(device->recoverDevice() == RENDER_RESULT_OK && device->supportsRigidRanges());
	f.recoverResult = RENDER_RESULT_FAILED;
	CHECK(device->recoverDevice() == RENDER_RESULT_FAILED && !device->supportsRigidRanges());
	f.recoverResult = RENDER_RESULT_OK;
	CHECK(device->recoverDevice() == RENDER_RESULT_OK && device->supportsRigidRanges());
	f.failPresent = true;
	EmptyFrame(device.get());
	CHECK(!Complete(device.get(), RENDER_RESULT_DEVICE_REMOVED).operational && !device->supportsRigidRanges());
	device.reset();

	Fixture limited;
	ThreadedRenderOptions options;
	options.maxPacketBytes = sizeof(ThreadedIndexedDraw) +
		2 * (sizeof(RenderMatrix4) + sizeof(RenderRigidRange)) - 1;
	auto limitedDevice = Device(limited, options);
	auto oversized = RangeRecord(limitedDevice.get());
	CHECK(DrainThreadedRenderDevice(limitedDevice.get()) == RENDER_RESULT_OK);
	CHECK(limitedDevice->immediateContext()->beginFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRigidRangeDraw(limitedDevice.get(), oversized) == RENDER_RESULT_OUT_OF_MEMORY);
	CHECK(CancelThreadedRenderFrame(limitedDevice.get(), RENDER_RESULT_OUT_OF_MEMORY) == RENDER_RESULT_OK);
	CHECK(!Complete(limitedDevice.get(), RENDER_RESULT_OUT_OF_MEMORY).presented && limited.submittedLayouts.empty());
}

std::vector<RenderRigidLightRun> RigidLightChanges(unsigned int count)
{
	std::vector<RenderRigidLightRun> runs(count);
	for (unsigned int i = 0; i < count; ++i)
	{
		runs[i].first = i + 1;
		runs[i].globalAmbient = RenderFloat4((i + 1) / 64.0f, 0, 0, 1);
		for (unsigned int j = 0; j < LEGACY_LIGHT_COUNT; ++j)
		{
			auto &light = runs[i].lights[j];
			light.enabled = (i + j) % 2 == 0;
			light.diffuse.y = (i + j) / 64.0f;
			light.phi = (j + 1) / 8.0f;
		}
	}
	return runs;
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && defined(RTS_RENDERER_HAS_D3D11)
void FacadeRigidDrawPages()
{
	for (bool serial : {false, true})
	for (bool split : {false, true})
	for (bool fail : {false, true})
	{
		if (fail && (serial || split)) continue;
		size_t referenceBytes = 0;
		std::vector<int> referenceEvents;
		for (bool enabled : {false, true})
		{
			Fixture f;
			f.litRigidRanges = true;
			if (fail)
			{
				f.returnedFailureEvent = DRAW_LIT_RIGID_RANGES;
				f.returnedFailureOccurrence = 1;
			}
			ThreadedRenderOptions options;
			options.serial = serial;
			options.resourceCapacity = 64;
			options.drawPages = enabled;
			options.ownerView = false; // The two optimizations are independent.
			if (split) options.maxPacketCommands = 1;
			auto device = Device(f, options);
			NativeW3DRenderer renderer;
			CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device.get()) == RENDER_RESULT_OK);
			NativeW3DResources resources;
			CHECK(resources.Bind(&renderer) == RENDER_RESULT_OK);
			NativeDrawPacket packet;
			packet.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
			packet.vertexStride = packet.vertexLayout.stride = 32;
			packet.vertexLayout.elementCount = 3;
			auto &elements = packet.vertexLayout.elements;
			elements[1].semantic = RENDER_VERTEX_SEMANTIC_NORMAL;
			elements[1].byteOffset = 12;
			elements[2].semantic = RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE;
			elements[2].format = RENDER_VERTEX_DATA_FLOAT2;
			elements[2].byteOffset = 24;
			packet.indexed = true;
			packet.vertexCount = packet.indexCount = 3;
			static const unsigned char vertices[32768] = {};
			const unsigned short indices[] = {0, 1, 2, 5, 6, 7};
			BufferDescriptor vb, ib;
			vb.binding = RENDER_BUFFER_VERTEX;
			vb.byteCount = sizeof(vertices);
			vb.stride = packet.vertexStride;
			vb.usage = RENDER_USAGE_DYNAMIC;
			ib.binding = RENDER_BUFFER_INDEX;
			ib.byteCount = sizeof(indices);
			ib.stride = 2;
			CHECK(resources.CreateBuffer(vb, vertices, sizeof(vertices), &packet.vertexBuffer) == RENDER_RESULT_OK);
			CHECK(resources.CreateBuffer(ib, indices, sizeof(indices), &packet.indexBuffer) == RENDER_RESULT_OK);
			LegacyLogicalState state;
			state.pipeline.lightingEnable = true;
			RenderMatrix4 worlds[4];
			RenderRigidRange ranges[] = {{3, 0, 0, 3, 0, 0}, {3, 0, 5, 3, 3, -2},
				{3, 0, 0, 3, 0, 0}, {3, 0, 5, 3, 3, -2}};
			auto lights = RigidLightChanges(2);
			auto write = [&] {
				return renderer.SubmitRigidRanges(resources, state, packet, worlds, ranges, 4);
			};
			auto lit = [&] {
				return renderer.SubmitLitRigidRanges(resources, state, packet, worlds, ranges, 4,
					lights.data(), 2);
			};
			CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
			// The first draw fits; a later range addresses an uninitialized tail.
			CHECK(resources.UpdateBuffer(packet.vertexBuffer, vertices, 96, 0,
				RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
			CHECK(write() == RENDER_RESULT_INVALID_ARGUMENT);
			// Two writes leave enough resident storage for all three records.
			CHECK(resources.UpdateBuffer(packet.vertexBuffer, vertices, sizeof(vertices), 0,
				RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
			CHECK(resources.UpdateBuffer(packet.vertexBuffer, vertices, 256, 0,
				RENDER_BUFFER_UPDATE_PRESERVE) == RENDER_RESULT_OK);
			ranges[3].startIndex = 4;
			CHECK(write() == RENDER_RESULT_INVALID_ARGUMENT);
			ranges[3].startIndex = 3;
			ranges[3].baseVertex = 1020;
			CHECK(write() == RENDER_RESULT_INVALID_ARGUMENT);
			ranges[3].baseVertex = -2;
			worlds[3].values[0] = std::numeric_limits<float>::quiet_NaN();
			CHECK(write() == RENDER_RESULT_INVALID_ARGUMENT);
			worlds[3].values[0] = 1;
			lights[1].first = 4;
			CHECK(lit() == RENDER_RESULT_INVALID_ARGUMENT);
			lights[1].first = 2;
			CHECK(write() == RENDER_RESULT_OK);
			state.constants.world.values[12] = worlds[0].values[12] = 7;
			CHECK(lit() == RENDER_RESULT_OK);
			state.constants.material.specularPower = 13;
			CHECK(write() == RENDER_RESULT_OK);
			for (auto &range : ranges) range.indexCount = 0;
			for (auto &world : worlds) world.values[12] = -1;
			for (auto &light : lights) light.first = 0;
			state.constants.material.specularPower = 27;
			CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
			const auto completion = Complete(device.get(), fail ? RENDER_RESULT_UNSUPPORTED : RENDER_RESULT_OK);
			CHECK(completion.presented == !fail && !completion.resourceFailure && !f.wrongThread);
			CHECK(resources.PublishThreadedCompletion(completion.sequence, false) == RENDER_RESULT_OK);
			const size_t expected = fail ? 2 : 3;
			CHECK(f.submittedRanges.size() == expected && f.rangeWorlds.size() == expected &&
				f.submittedLayoutStates.size() == expected && f.submittedLights.size() == 1);
			for (size_t i = 0; i < expected; ++i)
			{
				CHECK(f.submittedRanges[i].size() == 4 && f.submittedRanges[i][3].baseVertex == -2 &&
					f.submittedRanges[i][3].indexCount == 3);
				CHECK(f.rangeWorlds[i][0].values[12] == (i ? 7 : 0));
				CHECK(f.submittedLayoutStates[i].constants.world.values[12] == (i ? 7 : 0));
			}
			CHECK(f.submittedLights[0].size() == 2 && f.submittedLights[0][1].first == 2);
			if (!fail) CHECK(f.submittedLayoutStates[2].constants.material.specularPower == 13);
			ThreadedRenderMetrics metrics;
			CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && !metrics.rejectedPackets);
#if defined(_CPPRTTI) || defined(__cpp_rtti)
			const bool direct = enabled && !split;
#else
			const bool direct = false;
#endif
			CHECK(metrics.directRangeCommands == (direct ? 3U : 0U));
			CHECK(metrics.directRangeDraws == (direct ? 12U : 0U));
			if (enabled)
				CHECK(metrics.peakPacketBytes == referenceBytes && f.events == referenceEvents);
			else
			{
				referenceBytes = metrics.peakPacketBytes;
				referenceEvents = f.events;
			}
			CHECK(resources.Shutdown() == RENDER_RESULT_OK);
			CHECK(renderer.Shutdown() == RENDER_RESULT_OK);
		}
	}
}
#endif

void LitRigidRangeOrderOwnershipAndBytes()
{
	const size_t stride = sizeof(RenderMatrix4) + sizeof(RenderRigidRange);
	const size_t maximum = sizeof(ThreadedIndexedDraw) + RENDER_RIGID_INSTANCE_MAX * stride +
		(RENDER_RIGID_INSTANCE_MAX - 1) * sizeof(RenderRigidLightRun);
	for (bool serial : {false, true})
	for (unsigned int split = 0; split < 3; ++split)
	{
		Fixture f; f.litRigidRanges = true;
		ThreadedRenderOptions options; options.serial = serial;
		if (split == 1) options.maxPacketCommands = 1;
		if (split == 2) options.maxPacketBytes = maximum;
		auto device = Device(f, options);
		const size_t commandBytes = EmptyPacketBytes(device.get());
		auto draw = RangeRecord(device.get());
		draw.shared.state.pipeline.lightingEnable = true;
		draw.shared.state.constants.globalAmbient.x = 0.75f;
		auto &world = draw.shared.state.constants.world.values[0];
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		{
			auto runs = RigidLightChanges(RENDER_RIGID_INSTANCE_MAX - 1);
			draw.count = 5;
			runs[1].first = 4; // The first change covers three consecutive ranges.
			CHECK(SubmitThreadedLitRigidRangeDraw(device.get(), draw, runs.data(), 2) == RENDER_RESULT_OK);
			runs[1].first = 2;
			draw.count = RENDER_RIGID_INSTANCE_MAX;
			world = draw.worlds[0].values[0] = 73.0f;
			CHECK(SubmitThreadedLitRigidRangeDraw(device.get(), draw, runs.data(),
				RENDER_RIGID_INSTANCE_MAX - 1) == RENDER_RESULT_OK);
			for (auto &run : runs) run = RenderRigidLightRun();
		}
		// The first draw's original state remains reusable after the patch.
		draw.count = 2;
		world = draw.worlds[0].values[0] = 21.0f;
		CHECK(SubmitThreadedRigidRangeDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw.shared) == RENDER_RESULT_OK);
		draw.shared.state.constants.globalAmbient.x = 0;
		for (auto &range : draw.ranges) range.indexCount = 0;
		for (auto &matrix : draw.worlds) matrix.values[0] = -1;
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
		CHECK(Complete(device.get()).presented && !f.wrongThread);
		std::vector<int> draws;
		for (int event : f.events)
			if (event == DRAW_LIT_RIGID_RANGES || event == DRAW_RIGID_RANGES || event == DRAW_INDEXED)
				draws.push_back(event);
		CHECK(draws == std::vector<int>({DRAW_LIT_RIGID_RANGES, DRAW_LIT_RIGID_RANGES,
			DRAW_RIGID_RANGES, DRAW_INDEXED}));
		CHECK(f.submittedLayoutInstanced == std::vector<bool>({true, true, true, false}));
		CHECK(f.submittedLights.size() == 2 && f.rangeWorlds.size() == 3 && f.submittedRanges.size() == 3);
		for (unsigned int batch = 0; batch < 4; ++batch)
		{
			const auto &base = f.submittedLayoutStates[batch].constants;
			CHECK(base.globalAmbient.x == 0.75f && base.world.values[0] == (batch == 1 ? 73.0f : 21.0f));
			if (batch >= 2) continue;
			const unsigned int count = batch ? RENDER_RIGID_INSTANCE_MAX : 5;
			CHECK(f.rangeWorlds[batch].size() == count && f.submittedRanges[batch].size() == count);
			for (unsigned int i = 0; i < count; ++i)
			{
				CHECK(f.rangeWorlds[batch][i].values[0] == (i ? 21.0f + i : base.world.values[0]));
				CHECK(f.submittedRanges[batch][i].indexCount == 3 &&
					f.submittedRanges[batch][i].baseVertex == (i % 2 ? -2 : 0));
			}
			const auto &runs = f.submittedLights[batch];
			CHECK(runs.size() == (batch ? count - 1 : 2));
			for (unsigned int i = 0; i < runs.size(); ++i)
			{
				CHECK(runs[i].first == (!batch && i == 1 ? 4 : i + 1));
				CHECK(runs[i].globalAmbient.x == (i + 1) / 64.0f);
				for (unsigned int j = 0; j < LEGACY_LIGHT_COUNT; ++j)
				{
					const auto &light = runs[i].lights[j];
					CHECK(light.enabled == ((i + j) % 2 == 0) && light.diffuse.y == (i + j) / 64.0f &&
						light.phi == (j + 1) / 8.0f);
				}
			}
		}
		ThreadedRenderMetrics metrics;
		CHECK(GetThreadedRenderMetrics(device.get(), &metrics));
		// Four draws plus BEGIN. Without a split, the last three draws
		// share the original state and only the second draw patches world.
		const size_t packed = maximum + 5 * commandBytes + 7 * stride + 2 * sizeof(RenderRigidLightRun)
			+ 3 * (sizeof(ThreadedIndexedDraw) - sizeof(LegacyLogicalState)) + sizeof(RenderMatrix4);
		CHECK(metrics.peakPacketBytes == (split ? maximum + commandBytes : packed));
	}
}

void LitRigidRangeAdmissionAndCapabilities()
{
	Fixture f; f.litRigidRanges = true; f.rigidRanges = false;
	auto device = Device(f);
	CHECK(device->supportsLitRigidRanges() && !device->supportsRigidRanges() && f.litRangeCapabilityCalls == 1);
	auto draw = RangeRecord(device.get());
	draw.count = 4;
	const auto runs = RigidLightChanges(2);
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	auto context = device->immediateContext();
	CHECK(SubmitThreadedLitRigidRangeDraw(nullptr, draw, runs.data(), 2) == RENDER_RESULT_UNSUPPORTED);
	CHECK(SubmitThreadedLitRigidRangeDraw(device.get(), draw, runs.data(), 2) == RENDER_RESULT_INVALID_ARGUMENT);
	for (unsigned int bad = 0; bad < 11; ++bad)
	{
		auto changes = runs;
		unsigned int count = 2;
		auto invalid = draw;
		switch (bad)
		{
		case 0: break; // Null light array.
		case 1: count = 0; break;
		case 2: count = draw.count; break;
		case 3: count = ~0U; break;
		case 4: changes[0].first = 0; break;
		case 5: changes[1].first = draw.count; break;
		case 6: changes[1].first = 1; break;
		case 7: changes[0].first = 3; break;
		case 8: invalid.ranges[3].startIndex = ~0U; break;
		case 9: invalid.worlds[3].values[13] = std::numeric_limits<float>::infinity(); break;
		case 10: invalid.count = RENDER_RIGID_INSTANCE_MAX + 1; break;
		}
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedLitRigidRangeDraw(device.get(), invalid, bad ? changes.data() : nullptr,
			count) == RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(context->endFrame() == RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT).presented);
	}
	CHECK(f.submittedLayouts.empty() && f.submittedLights.empty());
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	RenderResult other = RENDER_RESULT_OK;
	std::thread wrongProducer([&] { other = SubmitThreadedLitRigidRangeDraw(device.get(), draw, runs.data(), 2); });
	wrongProducer.join();
	CHECK(other == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(SubmitThreadedRigidRangeDraw(device.get(), draw) == RENDER_RESULT_UNSUPPORTED);
	CHECK(SubmitThreadedLitRigidRangeDraw(device.get(), draw, runs.data(), 2) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	CHECK(!Complete(device.get()).presented && f.submittedLights.size() == 1);
	f.litRigidRanges = false; f.rigidRanges = true;
	bool recovered = false;
	CHECK(device->resizeWithRecovery(8, 8, &recovered) == RENDER_RESULT_OK && !recovered);
	CHECK(device->supportsLitRigidRanges() && f.litRangeCapabilityCalls == 1);
	f.resizeReplacesDevice = true;
	CHECK(device->resizeWithRecovery(8, 8, &recovered) == RENDER_RESULT_OK && recovered);
	CHECK(!device->supportsLitRigidRanges() && device->supportsRigidRanges() && f.litRangeCapabilityCalls == 2);
	context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedLitRigidRangeDraw(device.get(), draw, runs.data(), 2) == RENDER_RESULT_UNSUPPORTED);
	CHECK(SubmitThreadedRigidRangeDraw(device.get(), draw) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
	CHECK(Complete(device.get()).presented && f.submittedRanges.size() == 2 && f.submittedLights.size() == 1);
	f.litRigidRanges = true;
	CHECK(device->recoverDevice() == RENDER_RESULT_OK && device->supportsLitRigidRanges());
	f.recoverResult = RENDER_RESULT_FAILED;
	CHECK(device->recoverDevice() == RENDER_RESULT_FAILED && !device->supportsLitRigidRanges());
	f.recoverResult = RENDER_RESULT_OK;
	CHECK(device->recoverDevice() == RENDER_RESULT_OK && device->supportsLitRigidRanges());
	f.failPresent = true;
	EmptyFrame(device.get());
	CHECK(!Complete(device.get(), RENDER_RESULT_DEVICE_REMOVED).operational && !device->supportsLitRigidRanges());
	device.reset();

	Fixture limited; limited.litRigidRanges = true;
	ThreadedRenderOptions options;
	options.maxPacketBytes = sizeof(ThreadedIndexedDraw) +
		2 * (sizeof(RenderMatrix4) + sizeof(RenderRigidRange)) + sizeof(RenderRigidLightRun) - 1;
	auto limitedDevice = Device(limited, options);
	auto oversized = RangeRecord(limitedDevice.get());
	CHECK(DrainThreadedRenderDevice(limitedDevice.get()) == RENDER_RESULT_OK);
	CHECK(limitedDevice->immediateContext()->beginFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedLitRigidRangeDraw(limitedDevice.get(), oversized, runs.data(), 1) == RENDER_RESULT_OUT_OF_MEMORY);
	CHECK(CancelThreadedRenderFrame(limitedDevice.get(), RENDER_RESULT_OUT_OF_MEMORY) == RENDER_RESULT_OK);
	CHECK(!Complete(limitedDevice.get(), RENDER_RESULT_OUT_OF_MEMORY).presented && limited.submittedLayouts.empty());
	ThreadedRenderMetrics metrics;
	CHECK(GetThreadedRenderMetrics(limitedDevice.get(), &metrics) && metrics.rejectedPackets == 1);
}

void RigidRangeOwnerFailures()
{
	for (bool lit : {false, true})
	for (unsigned int serial = 0; serial < 2; ++serial)
	for (unsigned int failure = 0; failure < 5; ++failure)
	{
		Fixture f;
		f.litRigidRanges = lit;
		ThreadedRenderOptions options;
		options.serial = serial != 0;
		options.maxPacketCommands = 1;
		auto device = Device(f, options);
		auto draw = RangeRecord(device.get(), RENDER_USAGE_DYNAMIC);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		if (failure < 2)
		{
			// Both bindings remain live. Only the second range lacks bytes.
			const unsigned short indices[4] = {0, 0, 1, 2};
			const float vertices[16] = {};
			if (failure == 0)
				CHECK(context->updateBuffer(draw.shared.indexBuffer, indices, sizeof(indices), 0,
					RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
			else
				CHECK(context->updateBuffer(draw.shared.vertexBuffer, vertices, sizeof(vertices), 0,
					RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
		}
		else if (failure == 2) f.failEvent = INDEX;
		else if (failure == 3) f.failEvent = LAYOUT;
		else
		{
			f.returnedFailureEvent = lit ? DRAW_LIT_RIGID_RANGES : DRAW_RIGID_RANGES;
			f.returnedFailureOccurrence = 1;
		}
		const auto runs = RigidLightChanges(1);
		for (unsigned int i = 0; i < 2; ++i)
			CHECK((lit ? SubmitThreadedLitRigidRangeDraw(device.get(), draw, runs.data(), 1) :
				SubmitThreadedRigidRangeDraw(device.get(), draw)) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw.shared) == RENDER_RESULT_OK);
		CHECK(device->destroyResource(draw.shared.vertexBuffer));
		CHECK(device->destroyResource(draw.shared.indexBuffer));
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		const RenderResult expected = failure == 4 ? RENDER_RESULT_UNSUPPORTED : RENDER_RESULT_FAILED;
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == (options.serial ? expected : RENDER_RESULT_OK));
		const auto completion = Complete(device.get(), expected);
		CHECK(completion.outcome.hasCommandFailure() && !completion.presented && !f.wrongThread);
		CHECK(completion.resourceFailure == (failure <= 2));
		if (failure < 2) CHECK(f.submittedLayouts.empty());
		CHECK(f.submittedRanges.size() == (failure == 4 ? 1U : 0U));
		CHECK(f.submittedLights.size() == (lit && failure == 4 ? 1U : 0U));
		CHECK(f.instancedExecutions.empty() && f.indexedExecutions.empty());
		CHECK(std::count(f.events.begin(), f.events.end(), DESTROY_RESOURCE) == 2);
		CHECK(std::count(f.events.begin(), f.events.end(), END) == 1 && !f.presents);
	}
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

#if defined(_WIN64)
std::string ReadAndRemovePacketProfile(const std::wstring &directory, bool enabled)
{
	std::string rows;
	WIN32_FIND_DATAW entry;
	bool found = false;
	HANDLE search = FindFirstFileW((directory + L"\\*.csv").c_str(), &entry);
	CHECK(search != INVALID_HANDLE_VALUE);
	do
	{
		const std::wstring name = entry.cFileName, file = directory + L"\\" + name;
		if (name.find(L"packet-profile-") == 0)
		{
			CHECK(!found && enabled);
			found = true;
			std::FILE *input = _wfopen(file.c_str(), L"rt"); CHECK(input);
			char line[256];
			while (std::fgets(line, sizeof(line), input)) rows += line;
			CHECK(!std::ferror(input) && !std::fclose(input));
		}
		CHECK(DeleteTraceFile(file.c_str()));
	}
	while (FindNextFileW(search, &entry));
	CHECK(GetLastError() == ERROR_NO_MORE_FILES && FindClose(search));
	CHECK(found == enabled && RemoveDirectoryW(directory.c_str()));
	return rows;
}

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
void ShadowPacketPinCapacity()
{
	Fixture f;
	ThreadedRenderOptions options;
	options.resourceCapacity = 16;
	auto device = Device(f, options);
	auto *ctx = device->immediateContext();
	// Fill the 2048-entry table, including a repeated pass over the first
	// 1024 blocks after both arenas grow. Equal bytes are distinct pins.
	std::vector<ImmutableShadowDraw> draws(2048);
	for (auto &draw : draws) draw.geometry = ShadowTriangle(7);
	CHECK(ctx->beginFrame() == RENDER_RESULT_OK);
	for (unsigned start : {0u, 0u, 1024u})
		for (unsigned i = start; i < start + 1024; i += 32)
			CHECK(ctx->drawImmutableShadowBatch(draws.data() + i, 32) == RENDER_RESULT_OK);
	for (const auto &draw : draws) CHECK(draw.geometry->ReferenceCount() == 2);
	// Even hits take the original whole-batch path when no slots remain.
	CHECK(ctx->drawImmutableShadowBatch(draws.data(), 32) == RENDER_RESULT_OK);
	for (unsigned i = 0; i < 32; ++i) CHECK(draws[i].geometry->ReferenceCount() == 3);
	CHECK(ctx->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
	CHECK(!Complete(device.get()).presented && f.immutablePositions.size() == 3072 + 32);
	for (const auto &draw : draws) CHECK(draw.geometry->ReferenceCount() == 1);

	// Recycled storage must pin again. Shutdown owns the unfinished frame.
	CHECK(ctx->beginFrame() == RENDER_RESULT_OK);
	CHECK(ctx->drawImmutableShadowBatch(draws.data(), 32) == RENDER_RESULT_OK);
	CHECK(ctx->drawImmutableShadowBatch(draws.data(), 32) == RENDER_RESULT_OK);
	for (unsigned i = 0; i < 32; ++i) CHECK(draws[i].geometry->ReferenceCount() == 2);
	device.reset();
	for (const auto &draw : draws)
	{
		CHECK(draw.geometry->ReferenceCount() == 1);
		draw.geometry->Release();
	}
}

void ShadowPacketPinContract()
{
	const wchar_t *pins = L"RTS_SHADOW_PACKET_PINS", *profile = L"RTS_PACKET_PROFILE";
	const wchar_t *path = L"RTS_PRODUCER_CPU_PHASE_DIR";
	wchar_t oldPins[MAX_PATH] = {}, oldProfile[MAX_PATH] = {}, oldPath[MAX_PATH] = {};
	CHECK(GetEnvironmentVariableW(pins, oldPins, MAX_PATH) < MAX_PATH);
	CHECK(GetEnvironmentVariableW(profile, oldProfile, MAX_PATH) < MAX_PATH);
	CHECK(GetEnvironmentVariableW(path, oldPath, MAX_PATH) < MAX_PATH);
	const bool native = rts::performance::UseNativeDefaults();
	CHECK(SetEnvironmentVariableW(profile, L"1"));
	const wchar_t *settings[] = { L"1", nullptr, L"0", L"10", L"1" };
	for (unsigned mode = 0; mode < 5; ++mode)
	{
		const bool enabled = mode == 4;
		rts::performance::UseNativeDefaults() = mode != 0;
		CHECK(SetEnvironmentVariableW(pins, settings[mode]));
		const auto directory = PipelineTestDirectory(L"shadow-pins");
		CHECK(SetEnvironmentVariableW(path, directory.c_str()));
		Fixture f;
		ThreadedRenderOptions options;
		options.resourceCapacity = 16;
		options.maxPacketCommands = 4;
		auto device = Device(f, options);
		auto *ctx = device->immediateContext();
		ReleaseGate release(f);
		f.gateEvent = BEGIN;
		const auto *a = ShadowTriangle(5), *b = ShadowTriangle(5);
		ImmutableShadowDraw draws[32] = {};
		for (unsigned i = 0; i < 32; ++i) draws[i].geometry = i % 2 ? a : b;
		CHECK(ctx->beginFrame() == RENDER_RESULT_OK);
		for (unsigned pass = 0; pass < 3; ++pass)
		{
			if (pass == 1) CHECK(ctx->draw(3, 0) == RENDER_RESULT_OK);
			for (unsigned i = 0; i < 32; ++i) draws[i].transform[3] = float(pass * 32 + i);
			CHECK(ctx->drawImmutableShadowBatch(draws, 32) == RENDER_RESULT_OK);
			// Pass three forces publication. Hold the first packet on the
			// owner so both independent pins must exist simultaneously.
			if (pass == 2) f.waitForGate();
			const unsigned refs = enabled ? (pass == 2 ? 3 : 2) : 1 + 16 * (pass + 1);
			CHECK(a->ReferenceCount() == refs && b->ReferenceCount() == refs);
		}
		f.checkGateStillHeld();
		f.release();
		CHECK(ctx->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
		CHECK(!Complete(device.get()).presented && f.immutableTranslations.size() == 96);
		for (unsigned i = 0; i < 96; ++i) CHECK(f.immutableTranslations[i] == float(i));
		CHECK(a->ReferenceCount() == 1 && b->ReferenceCount() == 1);
		a->Release();
		b->Release();
		device.reset();
		const auto rows = ReadAndRemovePacketProfile(directory, true);
		CHECK((rows.find("shadow-pins,attempted,96,0,0,0\n") != std::string::npos) == enabled);
		CHECK((rows.find("shadow-pins,saved,92,0,0,0\n") != std::string::npos) == enabled);
	}
	CHECK(SetEnvironmentVariableW(profile, oldProfile[0] ? oldProfile : nullptr));
	CHECK(SetEnvironmentVariableW(path, oldPath[0] ? oldPath : nullptr));
	// Repeat the ordinary and fused-path failure, rejection, serial,
	// cancellation and owner-cleanup assertions with pin sharing active.
	ImmutableShadowPacketLifetime(true);
#if defined(RTS_RENDERER_HAS_D3D11)
	ImmutableShadowPacketPairs(true);
#endif
	ShadowPacketPinCapacity();
	CHECK(SetEnvironmentVariableW(pins, oldPins[0] ? oldPins : nullptr));
	rts::performance::UseNativeDefaults() = native;
}
#endif

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && defined(RTS_RENDERER_HAS_D3D11)
void FacadeInstanceWriter(bool defaults)
{
	CHECK(rts::performance::UseNativeDefaults() == defaults);
	const wchar_t *writer = L"RTS_INSTANCE_WRITER", *profile = L"RTS_PACKET_PROFILE";
	const wchar_t *path = L"RTS_PRODUCER_CPU_PHASE_DIR";
	wchar_t oldWriter[MAX_PATH] = {}, oldProfile[MAX_PATH] = {}, oldPath[MAX_PATH] = {};
	CHECK(GetEnvironmentVariableW(writer, oldWriter, MAX_PATH) < MAX_PATH);
	CHECK(GetEnvironmentVariableW(profile, oldProfile, MAX_PATH) < MAX_PATH);
	CHECK(GetEnvironmentVariableW(path, oldPath, MAX_PATH) < MAX_PATH);
	CHECK(SetEnvironmentVariableW(profile, L"1"));

	for (bool serial : {false, true})
	for (bool split : {false, true})
	for (bool fail : {false, true})
	{
		if (fail && (serial || split)) continue;
		size_t referenceBytes = 0;
		std::vector<int> referenceEvents;
		for (int mode : {0, 1, 2})
		{
			if (mode == 1 && (serial || split || fail)) continue;
			const bool enabled = mode == 2 || (mode == 0 && defaults);
			const auto directory = PipelineTestDirectory(L"instance-writer");
			CHECK(SetEnvironmentVariableW(path, directory.c_str()));
			CHECK(SetEnvironmentVariableW(writer, mode == 2 ? L"1" : mode == 1 ? L"10" : nullptr));
			Fixture f;
			f.captureLayoutBytes = true;
			if (fail)
			{
				f.returnedFailureEvent = DRAW_INDEXED_INSTANCED;
				f.returnedFailureOccurrence = 4;
			}
			ThreadedRenderOptions options;
			options.serial = serial;
			options.drawPages = false; // The homogeneous writer has its own gate.
			options.ownerView = false;
			if (split) options.maxPacketCommands = 1;
			auto device = Device(f, options);
			NativeW3DRenderer renderer;
			CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device.get()) == RENDER_RESULT_OK);
#if defined(_CPPRTTI) || defined(__cpp_rtti)
			CHECK(NativeW3DRecoveryTestAccess::HasInstanceWriter(renderer) == enabled);
			if (!mode && !serial && !split && !fail)
			{
				// Rebind the same queue after Win32-only changes that the CRT cannot see.
				const auto rebind = [&](const wchar_t *setting, bool expected) {
					CHECK(SetEnvironmentVariableW(writer, setting));
					SetLastError(ERROR_ENVVAR_NOT_FOUND);
					CHECK(NativeW3DRecoveryTestAccess::Replace(renderer, device->immediateContext()) == RENDER_RESULT_OK);
					CHECK(NativeW3DRecoveryTestAccess::HasInstanceWriter(renderer) == expected);
				};
				rebind(L"1", true);
				rebind(L"", false);
				rebind(L"0", false);
				rebind(nullptr, defaults);
			}
#else
			CHECK(!NativeW3DRecoveryTestAccess::HasInstanceWriter(renderer));
#endif
			NativeW3DResources resources;
			CHECK(resources.Bind(&renderer) == RENDER_RESULT_OK);
			NativeDrawPacket packets[2];
			static const unsigned char vertices[3 * 36] = {};
			const unsigned short indices[3] = {0, 1, 2};
			BufferDescriptor ib;
			ib.binding = RENDER_BUFFER_INDEX; ib.byteCount = sizeof(indices);
			ib.stride = 2; ib.usage = RENDER_USAGE_DEFAULT;
			GpuHandle index;
			CHECK(resources.CreateBuffer(ib, indices, sizeof(indices), &index) == RENDER_RESULT_OK);
			for (unsigned int kind = 0; kind < 2; ++kind)
			{
				auto &packet = packets[kind];
				packet.indexed = true; packet.vertexCount = packet.indexCount = 3;
				packet.indexBuffer = index;
				packet.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
				packet.vertexStride = packet.vertexLayout.stride = kind ? 32 : 36;
				packet.vertexLayout.elementCount = kind ? 3 : 4;
				const RenderVertexSemantic semantics[] = {RENDER_VERTEX_SEMANTIC_POSITION,
					RENDER_VERTEX_SEMANTIC_NORMAL, RENDER_VERTEX_SEMANTIC_DIFFUSE,
					RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE};
				const RenderVertexDataFormat formats[] = {RENDER_VERTEX_DATA_FLOAT3,
					RENDER_VERTEX_DATA_FLOAT3, RENDER_VERTEX_DATA_COLOR_BGRA8, RENDER_VERTEX_DATA_FLOAT2};
				const unsigned int offsets[] = {0, 12, 24, 28};
				for (unsigned int j = 0; j < packet.vertexLayout.elementCount; ++j)
				{
					const unsigned int source = kind && j == 2 ? 3 : j;
					packet.vertexLayout.elements[j].semantic = semantics[source];
					packet.vertexLayout.elements[j].format = formats[source];
					packet.vertexLayout.elements[j].byteOffset = kind && j == 2 ? 24 : offsets[source];
				}
				BufferDescriptor vb;
				vb.binding = RENDER_BUFFER_VERTEX; vb.stride = packet.vertexStride;
				vb.byteCount = 3 * packet.vertexStride; vb.usage = RENDER_USAGE_DEFAULT;
				CHECK(resources.CreateBuffer(vb, vertices, vb.byteCount, &packet.vertexBuffer) == RENDER_RESULT_OK);
			}
			CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
			f.events.clear();
			ReleaseGate release(f);
			if (!serial && !split) f.gateEvent = BEGIN;
			CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
			const unsigned int counts[] = {2, 32, 3, 2, 31, 4, 2, 8, 32, 32, 2, 32};
			std::vector<std::vector<RenderMatrix4>> expectedWorlds;
			std::vector<unsigned char> expectedStates;
			std::vector<bool> expectedRoutes;
			LegacyLogicalState state;
			RenderMatrix4 invalidWorlds[RENDER_RIGID_INSTANCE_MAX];
			CHECK(renderer.SubmitInstanced(resources, state, packets[0], nullptr, 2) == RENDER_RESULT_INVALID_ARGUMENT);
			CHECK(renderer.SubmitInstanced(resources, state, packets[0], invalidWorlds, 1) == RENDER_RESULT_INVALID_ARGUMENT);
			CHECK(renderer.SubmitInstanced(resources, state, packets[0], invalidWorlds,
				RENDER_RIGID_INSTANCE_MAX + 1) == RENDER_RESULT_INVALID_ARGUMENT);
			for (unsigned int i = 0; i < sizeof(counts) / sizeof(*counts); ++i)
			{
				RenderMatrix4 worlds[RENDER_RIGID_INSTANCE_MAX];
				for (unsigned int j = 0; j < counts[i]; ++j)
					worlds[j].values[12] = j ? float((i + 1) * 40 + j) : (i == 3 || i == 7 ? 7.f : 0.f);
				state.constants.world = worlds[0];
				state.constants.material.specularPower = i == 1 || i == 4 || i == 6 ? 13.f : 3.f;
				const auto *bytes = reinterpret_cast<const unsigned char *>(&state);
				expectedStates.insert(expectedStates.end(), bytes, bytes + sizeof(state));
				expectedRoutes.push_back(true);
				expectedWorlds.emplace_back(worlds, worlds + counts[i]);
				CHECK(renderer.SubmitInstanced(resources, state, packets[i % 2], worlds, counts[i]) == RENDER_RESULT_OK);
				for (auto &world : worlds) world.values[12] = -999.f;
				if (i == 4)
				{
					expectedStates.insert(expectedStates.end(), bytes, bytes + sizeof(state));
					expectedRoutes.push_back(false);
					CHECK(renderer.Submit(resources, state, packets[i % 2]) == RENDER_RESULT_OK);
				}
			}
			state.constants.world.values[12] = -999.f;
			CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
			if (!serial && !split) { f.waitForGate(); f.release(); }
			const auto completion = Complete(device.get(), fail ? RENDER_RESULT_UNSUPPORTED : RENDER_RESULT_OK);
			CHECK(completion.presented == !fail && !completion.resourceFailure && !f.wrongThread);
			CHECK(resources.PublishThreadedCompletion(completion.sequence, false) == RENDER_RESULT_OK);
			CHECK(f.instancedWorlds.size() == (fail ? 4U : expectedWorlds.size()) &&
				f.indexedExecutions.size() == (fail ? 0U : 1U));
			for (size_t i = 0; i < f.instancedWorlds.size(); ++i)
			{
				CHECK(f.instancedWorlds[i].size() == expectedWorlds[i].size());
				CHECK(!std::memcmp(f.instancedWorlds[i].data(), expectedWorlds[i].data(),
					expectedWorlds[i].size() * sizeof(RenderMatrix4)));
			}
			const auto checkLayout = [&](size_t slot, unsigned int kind) {
				const auto &actual = f.submittedLayouts[slot];
				const auto &expected = packets[kind].vertexLayout;
				CHECK(actual.stride == expected.stride && actual.elementCount == expected.elementCount &&
					actual.preTransformed == expected.preTransformed);
				for (unsigned int j = 0; j < expected.elementCount; ++j)
					CHECK(actual.elements[j].semantic == expected.elements[j].semantic &&
						actual.elements[j].semanticIndex == expected.elements[j].semanticIndex &&
						actual.elements[j].format == expected.elements[j].format &&
						actual.elements[j].byteOffset == expected.elements[j].byteOffset);
				const LegacyVertexLayout empty;
				for (unsigned int j = expected.elementCount; j < LegacyVertexLayout::MAX_ELEMENT_COUNT; ++j)
					CHECK(!std::memcmp(&actual.elements[j], &empty.elements[j], sizeof(actual.elements[j])));
			};
			size_t layout = 0;
			CHECK(f.submittedLayouts.size() == (fail ? 4U : expectedRoutes.size()));
			for (size_t i = 0; i < f.instancedWorlds.size(); ++i)
			{
				checkLayout(layout++, static_cast<unsigned int>(i % 2));
				if (i == 4) checkLayout(layout++, static_cast<unsigned int>(i % 2));
			}
			CHECK(layout == f.submittedLayouts.size());
			if (fail) expectedRoutes.resize(4);
			CHECK(f.submittedLayoutInstanced == expectedRoutes &&
				f.layoutBytes.size() == expectedRoutes.size() * sizeof(LegacyLogicalState) &&
				std::equal(f.layoutBytes.begin(), f.layoutBytes.end(), expectedStates.begin()));
			ThreadedRenderMetrics metrics;
			CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && !metrics.rejectedPackets);
			if (mode) CHECK(metrics.peakPacketBytes == referenceBytes && f.events == referenceEvents);
			else { referenceBytes = metrics.peakPacketBytes; referenceEvents = f.events; }
			if (enabled && !serial && !split && !fail)
			{
				// A forwarding proxy has an independent mutable query. The
				// optional writer must not invoke it or borrow the real queue.
				Fixture other;
				FakeBackend proxy(other);
				RenderDeviceParameters parameters; parameters.backend = RENDER_BACKEND_D3D11;
				CHECK(proxy.initialize(parameters) == RENDER_RESULT_OK);
				proxy.forwardedQueue = device->threadedDevice();
				NativeW3DRenderer forwarded;
				CHECK(NativeW3DRecoveryTestAccess::Attach(forwarded, &proxy) == RENDER_RESULT_OK);
				CHECK(!NativeW3DRecoveryTestAccess::HasInstanceWriter(forwarded));
				NativeW3DResources proxyResources;
				CHECK(proxyResources.Bind(&forwarded) == RENDER_RESULT_OK);
				NativeDrawPacket proxyPacket = packets[0];
				BufferDescriptor vb;
				vb.binding = RENDER_BUFFER_VERTEX; vb.stride = 36;
				vb.byteCount = sizeof(vertices); vb.usage = RENDER_USAGE_DEFAULT;
				CHECK(proxyResources.CreateBuffer(vb, vertices, sizeof(vertices), &proxyPacket.vertexBuffer) == RENDER_RESULT_OK);
				CHECK(proxyResources.CreateBuffer(ib, indices, sizeof(indices), &proxyPacket.indexBuffer) == RENDER_RESULT_OK);
				CHECK(forwarded.BeginFrame() == RENDER_RESULT_OK);
				int queried = 0;
				proxy.changeBaseOnQueueQuery = &queried;
				LegacyLogicalState proxyState;
				RenderMatrix4 worlds[2];
				CHECK(forwarded.SubmitInstanced(proxyResources, proxyState, proxyPacket, worlds, 2) == RENDER_RESULT_OK);
				CHECK(queried == 0 && other.instancedWorlds.size() == 1);
				proxy.changeBaseOnQueueQuery = nullptr;
				CHECK(forwarded.EndFrame(false) == RENDER_RESULT_OK);
				CHECK(proxyResources.Shutdown() == RENDER_RESULT_OK);
				CHECK(forwarded.Shutdown() == RENDER_RESULT_OK);
				proxy.shutdown();
			}
			CHECK(resources.Shutdown() == RENDER_RESULT_OK);
			CHECK(renderer.Shutdown() == RENDER_RESULT_OK);
			device->shutdown();
			const auto rows = ReadAndRemovePacketProfile(directory, true);
			const auto accepted = rows.find("instance-writer,accepted,");
			const auto declined = rows.find("instance-writer,declined,");
#if defined(_CPPRTTI) || defined(__cpp_rtti)
			CHECK((accepted != std::string::npos) == (enabled && !split));
			if (enabled && split) CHECK(declined != std::string::npos);
			if (enabled && !split)
			{
				CHECK(rows.find("instance-writer,two-worlds,") != std::string::npos);
				CHECK(rows.find("instance-writer,maximum-worlds,") != std::string::npos);
			}
#else
			CHECK(accepted == std::string::npos);
#endif
			if (accepted != std::string::npos)
			{
				unsigned long long calls, charged, copied, expansion;
				CHECK(std::sscanf(rows.c_str() + accepted, "instance-writer,accepted,%llu,%llu,%llu,%llu",
					&calls, &charged, &copied, &expansion) == 4);
				CHECK(calls && charged > copied && !expansion);
			}
		}
	}
	CHECK(SetEnvironmentVariableW(writer, oldWriter[0] ? oldWriter : nullptr));
	CHECK(SetEnvironmentVariableW(profile, oldProfile[0] ? oldProfile : nullptr));
	CHECK(SetEnvironmentVariableW(path, oldPath[0] ? oldPath : nullptr));
}
#endif

void PacketProfileContract()
{
	const wchar_t *setting = L"RTS_PACKET_PROFILE", *path = L"RTS_PRODUCER_CPU_PHASE_DIR";
	const wchar_t *factor = L"RTS_MESH_FACTOR";
	wchar_t oldFactor[MAX_PATH] = {};
	CHECK(GetEnvironmentVariableW(factor, oldFactor, MAX_PATH) < MAX_PATH);
	wchar_t oldSetting[MAX_PATH] = {}, oldPath[MAX_PATH] = {};
	CHECK(GetEnvironmentVariableW(setting, oldSetting, MAX_PATH) < MAX_PATH);
	CHECK(GetEnvironmentVariableW(path, oldPath, MAX_PATH) < MAX_PATH);
	std::vector<int> events;
	for (int mode : {0, 1, 2})
	{
		const auto directory = PipelineTestDirectory(L"packet-profile");
		const bool enabled = mode != 0, factored = mode == 2;
		CHECK(SetEnvironmentVariableW(factor, factored ? L"1" : L"10"));
		CHECK(SetEnvironmentVariableW(path, directory.c_str()));
		CHECK(SetEnvironmentVariableW(setting, enabled ? L"1" : L"10"));
		Fixture f;
		ThreadedRenderOptions options;
		options.meshPackets = options.packetAppend = true;
		options.packetCopy = false;
		auto device = Device(f, options);
		auto draw = IndexedRecord(device.get());
		BufferDescriptor vb; vb.byteCount = 32768; vb.binding = RENDER_BUFFER_VERTEX; vb.usage = RENDER_USAGE_DEFAULT;
		GpuHandle buffer;
		CHECK(device->createBuffer(vb, nullptr, 0, &buffer) == RENDER_RESULT_OK);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		auto context = device->immediateContext();
		static const unsigned char vertices[32768] = {};
		for (unsigned frame = 0; frame < 2; ++frame)
		{
			CHECK(context->beginFrame() == RENDER_RESULT_OK);
			CHECK(context->updateBuffer(buffer, vertices, sizeof(vertices), 0) == RENDER_RESULT_OK);
			CHECK(context->updateBuffer(buffer, vertices, 3, 0) == RENDER_RESULT_OK);
			for (unsigned index = 0; index < 2; ++index)
			{
				draw.state.constants.lights[3].theta = static_cast<float>(index);
				// Stage one is a patch. A changed stage seven must replace the anchor.
				draw.state.constants.textureTransforms[frame ? 7 : 1].values[3] = index ? 7.f : 0.f;
				CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
				CHECK(context->setLegacyStateForLayout(draw.state, draw.layout, 0) == RENDER_RESULT_OK);
			}
			CHECK(context->endFrame() == RENDER_RESULT_OK);
			CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
			CHECK(Complete(device.get()).presented && !f.wrongThread);
			CHECK(f.submittedLayoutStates.size() == (frame + 1) * 4);
			const auto &submitted = f.submittedLayoutStates[frame * 4 + 2].constants;
			CHECK(submitted.lights[3].theta == 1.f && submitted.textureTransforms[frame ? 7 : 1].values[3] == 7.f);
		}
		WIN32_FIND_DATAW entry;
		CHECK(FindFirstFileW((directory + L"\\packet-profile-*.csv").c_str(), &entry) == INVALID_HANDLE_VALUE);
		device->shutdown();
		if (enabled) CHECK(events == f.events);
		else events = f.events;
		const auto rows = ReadAndRemovePacketProfile(directory, enabled);
		if (enabled)
		{
			CHECK(rows.find("append,update-buffer,4,65542,65542,0\n") != std::string::npos);
			CHECK(rows.find(factored ? "indexed-full,indexed-record,3," :
				"indexed-full,indexed-record,4,") != std::string::npos);
			CHECK((rows.find("indexed-factored,indexed-record,1,") != std::string::npos) == factored);
			const size_t full = 2 * sizeof(LegacyLogicalState);
			const size_t patch = 2 * (sizeof(RenderMatrix4) + offsetof(LegacyFixedFunctionConstants, clipPlanes)
				- offsetof(LegacyFixedFunctionConstants, material));
			for (const char *stream : {"layout-state,", "mesh-state,"})
			{
				const std::string prefix = stream;
				if (factored && prefix == "mesh-state,") continue;
				CHECK(rows.find(prefix + "eligible,2," + std::to_string(full) + "," + std::to_string(patch) +
					"," + std::to_string(full - patch) + "\n") != std::string::npos);
				for (const char *item : {"first-in-packet", "changed-lighting", "changed-uv"})
					CHECK(rows.find(prefix + item + ",2,") != std::string::npos);
			}
		}
	}
	CHECK(SetEnvironmentVariableW(setting, oldSetting[0] ? oldSetting : nullptr));
	CHECK(SetEnvironmentVariableW(path, oldPath[0] ? oldPath : nullptr));
	// A standalone instanced command evicts both decoded owner slots, but
	// the producer can still share a factored state from its second slot.
	{
		Fixture f;
		f.captureLayoutBytes = true;
		ThreadedRenderOptions options;
		options.meshPackets = true;
		auto device = Device(f, options);
		auto batch = InstancedRecord(device.get());
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		auto &draw = batch.shared;
		std::vector<unsigned char> expected;
		auto submit = [&](bool instanced = false) {
			const auto *data = reinterpret_cast<const unsigned char *>(&draw.state);
			expected.insert(expected.end(), data, data + sizeof(draw.state));
			CHECK((instanced ? SubmitThreadedIndexedInstancedDraw(device.get(), batch) :
				SubmitThreadedIndexedDraw(device.get(), draw)) == RENDER_RESULT_OK);
		};
		submit();
		draw.state.constants.textureTransforms[0].values[1] = -0.f;
		draw.state.constants.material.specularPower = 17.f;
		draw.state.constants.globalAmbient.x = 9.f;
		submit();
		draw.state.constants.world.values[0] = 59.f;
		submit();
		draw.state.constants.world.values[0] = 23.f;
		draw.state.constants.material.specularPower = 31.f;
		submit();
		CHECK(context->drawIndexedInstanced(3, 0, 0, batch.worlds, batch.instanceCount) == RENDER_RESULT_OK);
		draw.state.constants.material.specularPower = 17.f;
		submit(true);
		submit();
		draw.state.constants.pixelShaderConstants[7].w = 11.f;
		submit();
		draw.state.constants.material.specularPower = 99.f;
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
		CHECK(Complete(device.get()).presented && !f.wrongThread);
		CHECK(f.layoutBytes == expected);
	}
	CHECK(SetEnvironmentVariableW(factor, oldFactor[0] ? oldFactor : nullptr));
}
#endif

void PacketAppendWrites()
{
	const size_t upper = 1536 * 1024;
	for (bool direct : {false, true})
	for (bool chunks : {false, true})
	{
		Fixture f; ThreadedRenderOptions options;
		options.packetAppend = direct; options.packetCopy = chunks;
		options.maxPacketCommands = 4;
		auto device = Device(f, options);
		BufferDescriptor descriptor; descriptor.byteCount = upper + 16;
		descriptor.usage = RENDER_USAGE_DEFAULT; descriptor.binding = RENDER_BUFFER_VERTEX;
		GpuHandle buffer;
		CHECK(device->createBuffer(descriptor, nullptr, 0, &buffer) == RENDER_RESULT_OK);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		auto context = device->immediateContext();
		std::vector<unsigned char> source(upper + 3, 7);
		// Grow to 64 KiB, leaving the first layout unaligned but fully
		// reserved. The next layout forces publication at the command limit.
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(context->updateBuffer(buffer, source.data(), 32768, 0) == RENDER_RESULT_OK);
		CHECK(context->updateBuffer(buffer, source.data(), 3, 0) == RENDER_RESULT_OK);
		LegacyLogicalState state; LegacyVertexLayout layout;
		layout.stride = 16; layout.elementCount = 1;
		for (unsigned int i = 0; i < 2; ++i)
		{
			state.constants.world.values[12] = static_cast<float>(i + 7);
			state.constants.pixelShaderConstants[LEGACY_PIXEL_CONSTANT_COUNT - 1].w = static_cast<float>(i + 11);
			layout.elements[0].byteOffset = i * 4;
			CHECK(context->setLegacyStateForLayout(state, layout, 1U << i) == RENDER_RESULT_OK);
		}
		state.constants.world.values[12] = 99; layout.elements[0].byteOffset = 99;
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
		CHECK(Complete(device.get()).presented && !f.wrongThread);
		CHECK(f.submittedLayoutStates.size() == 2 && f.submittedLayouts.size() == 2 &&
			f.submittedLayoutMasks.size() == 2);
		for (unsigned int i = 0; i < 2; ++i)
		{
			CHECK(f.submittedLayoutMasks[i] == (1U << i) && f.submittedLayouts[i].elements[0].byteOffset == i * 4);
			const auto &constants = f.submittedLayoutStates[i].constants;
			CHECK(constants.world.values[12] == static_cast<float>(i + 7));
			CHECK(constants.pixelShaderConstants[LEGACY_PIXEL_CONSTANT_COUNT - 1].w == static_cast<float>(i + 11));
		}
		ThreadedRenderMetrics metrics;
		CHECK(GetThreadedRenderMetrics(device.get(), &metrics));
		CHECK(metrics.directLayoutWrites == (direct ? 1U : 0U));
		uint64_t expected = 32768;
		const size_t sizes[] = {8191, 8192, 8193, 12319, upper - 1, upper};
		for (size_t count : sizes)
		{
			// Both endpoints are unaligned. Mutate the producer input before
			// submission and check all bytes, including the final partial block.
			for (size_t i = 0; i < count; ++i) source[3 + i] = static_cast<unsigned char>(i ^ (i >> 9));
			const std::vector<unsigned char> snapshot(source.data() + 3, source.data() + 3 + count);
			f.events.clear();
			CHECK(context->beginFrame() == RENDER_RESULT_OK);
			CHECK(context->updateBuffer(buffer, source.data(), 3, 0) == RENDER_RESULT_OK);
			CHECK(context->updateBuffer(buffer, source.data() + 3, count, 7) == RENDER_RESULT_OK);
			std::memset(source.data(), 0, source.size());
			CHECK(context->endFrame() == RENDER_RESULT_OK);
			CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
			CHECK(!Complete(device.get()).presented && f.updateBytes == snapshot);
			CHECK(std::count(f.events.begin(), f.events.end(), UPDATE) == 2);
			if (count >= 8192 && count < upper) expected += count;
			CHECK(GetThreadedRenderMetrics(device.get(), &metrics));
			CHECK(metrics.chunkedUploadBytes == (chunks ? expected : 0));
		}
		f.failEvent = LAYOUT;
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(context->updateBuffer(buffer, source.data(), 32768, 0) == RENDER_RESULT_OK);
		CHECK(context->updateBuffer(buffer, source.data(), 3, 0) == RENDER_RESULT_OK);
		layout.elements[0].byteOffset = 0;
		CHECK(context->setLegacyStateForLayout(state, layout, 0) == RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
		const auto layoutFailure = Complete(device.get(), RENDER_RESULT_FAILED);
		CHECK(!layoutFailure.resourceFailure && !layoutFailure.presented && layoutFailure.outcome.hasCommandFailure());
		f.failEvent = -1;
		f.failUpdate = true; f.updateFailureResult = RENDER_RESULT_FAILED;
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(context->updateBuffer(buffer, source.data(), 8193, 0) == RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
		const auto failure = Complete(device.get(), RENDER_RESULT_FAILED);
		CHECK(failure.resourceFailure && !failure.presented);
	}
}

template<size_t Bytes>
void ExactDrawSpan()
{
	alignas(16) unsigned char left[Bytes + 32], right[Bytes + 32];
	for (size_t skew = 1; skew <= 16; ++skew)
	{
		// Mismatching surrounding bytes expose a comparison that strays
		// into the adjacent world, draw header or preceding upload.
		std::memset(left, 0x1a, sizeof(left));
		std::memset(right, 0x5b, sizeof(right));
		unsigned char *a = left + skew;
		unsigned char *b = right + 17 - skew;
		for (size_t i = 0; i < Bytes; ++i)
			a[i] = b[i] = static_cast<unsigned char>(i * 29U + i / 256);
		CHECK(packet_detail::SameDrawBytes<Bytes>(a, b));
		for (size_t i = 0; i < Bytes; ++i)
		{
			b[i] ^= 0x80;
			CHECK(!packet_detail::SameDrawBytes<Bytes>(a, b));
			b[i] ^= 0x80;
		}
	}
}

void ExactDrawSpans()
{
	ExactDrawSpan<64>();
	ExactDrawSpan<65>();
	ExactDrawSpan<129>();
	ExactDrawSpan<193>();
	ExactDrawSpan<257>();
	ExactDrawSpan<312>();
	ExactDrawSpan<320>();
	ExactDrawSpan<321>();
	ExactDrawSpan<580>();
	constexpr size_t world = offsetof(LegacyLogicalState, constants) +
		offsetof(LegacyFixedFunctionConstants, world);
	ExactDrawSpan<world>();
	ExactDrawSpan<sizeof(LegacyLogicalState) - world - sizeof(RenderMatrix4)>();
}

void PacketLocalUnalignedDraws(bool meshPackets)
{
	for (unsigned int serial = 0; serial != 2; ++serial)
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		options.meshPackets = meshPackets;
		options.packetAppend = meshPackets;
		auto device = Device(f, options);
		const size_t commandBytes = EmptyPacketBytes(device.get());
		auto draw = IndexedRecord(device.get(), RENDER_USAGE_DEFAULT);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		auto context = device->immediateContext();
		// Place the first state at each possible SIMD alignment. Later full
		// states force growth while earlier offsets are still being reused.
		for (size_t bytes = 1; bytes <= 16; ++bytes)
		{
			f.submittedLayoutStates.clear();
			CHECK(context->beginFrame() == RENDER_RESULT_OK);
			unsigned char upload[16];
			std::memset(upload, 53, sizeof(upload));
			CHECK(context->updateBuffer(draw.vertexBuffer, upload, bytes, 0) == RENDER_RESULT_OK);
			std::memset(upload, 0, sizeof(upload));
			// Change one field at a time on either side of each boundary.
			// Every other draw must recover the same original packet state.
			const unsigned int cases[] = { 0, 1, 0, 2, 0, 3, 0, 4, 0, 5, 0, 6, 0, 7, 0 };
			for (unsigned int variant : cases)
			{
				auto &state = draw.state;
				state.pipeline.shaderBits = variant == 1 ? 1 : 0;
				state.pipeline.specularMaterialSource = variant == 2 ?
					RENDER_MATERIAL_SOURCE_COLOR1 : RENDER_MATERIAL_SOURCE_MATERIAL;
				const unsigned int world = variant == 3 ? 0x80000000U : 0U; // -0 vs +0
				static_assert(sizeof(world) == sizeof(float), "Expected 32-bit floats");
				std::memcpy(&state.constants.world.values[15], &world, sizeof(world));
				state.constants.view.values[0] = variant == 4 ? 2.0f : 1.0f;
				state.constants.lights[2].theta = variant == 5 ? 7.0f : 0.0f;
				state.texturePresenceMask = variant == 6 ? 0x01000000U : 0U;
				state.pipeline.textureStages[5].bumpEnvironmentLuminanceOffset = variant == 7 ? 9.0f : 0.0f;
				CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
			}
			draw.state.pipeline.shaderBits = 99;
			CHECK(context->endFrame() == RENDER_RESULT_OK);
			CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
			CHECK(!Complete(device.get()).presented && !f.wrongThread);
			CHECK(f.updateBytes == std::vector<unsigned char>(bytes, 53));
			const size_t count = sizeof(cases) / sizeof(cases[0]);
			CHECK(f.submittedLayoutStates.size() == count);
			for (size_t i = 0; i < count; ++i)
			{
				const auto &state = f.submittedLayoutStates[i];
				CHECK(state.pipeline.shaderBits == (cases[i] == 1 ? 1U : 0U));
				CHECK(state.pipeline.specularMaterialSource == (cases[i] == 2 ?
					RENDER_MATERIAL_SOURCE_COLOR1 : RENDER_MATERIAL_SOURCE_MATERIAL));
				const unsigned int world = cases[i] == 3 ? 0x80000000U : 0U;
				CHECK(std::memcmp(&state.constants.world.values[15], &world, sizeof(world)) == 0);
				CHECK(state.constants.view.values[0] == (cases[i] == 4 ? 2.0f : 1.0f));
				CHECK(state.constants.lights[2].theta == (cases[i] == 5 ? 7.0f : 0.0f));
				CHECK(state.texturePresenceMask == (cases[i] == 6 ? 0x01000000U : 0U));
				CHECK(state.pipeline.textureStages[5].bumpEnvironmentLuminanceOffset == (cases[i] == 7 ? 9.0f : 0.0f));
			}
			// Seven full prefixes, eight shared, one world override. Peak rises
			// by exactly the extra upload byte on each recycled frame.
			ThreadedRenderMetrics metrics;
			CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && !metrics.rejectedPackets);
			CHECK(metrics.peakPacketBytes == (count + 2) * commandBytes + bytes +
				count * sizeof(ThreadedIndexedDraw) - 8 * sizeof(LegacyLogicalState) + sizeof(RenderMatrix4));
		}
	}
}

void PacketLocalWorldOverrides(bool meshPackets)
{
	for (unsigned int serial = 0; serial != 2; ++serial)
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		options.meshPackets = meshPackets;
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
		options.meshPackets = meshPackets;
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
		CHECK(metrics.meshInputReuses == (meshPackets && !shortBy ? 4U : 0U));
	}
}

void PacketMeshInputs()
{
	const unsigned int last = LEGACY_TEXTURE_STAGE_COUNT - 1;
	for (bool serial : {false, true})
	{
		std::vector<int> events;
		size_t peak = 0;
		for (bool enabled : {false, true})
		{
			Fixture f; ThreadedRenderOptions options; options.serial = serial;
			options.meshPackets = enabled;
			auto device = Device(f, options);
			auto draw = IndexedRecord(device.get());
			TextureDescriptor texture; texture.width = texture.height = 1;
			texture.format = RENDER_FORMAT_R8G8B8A8_UNORM;
			texture.usage = RENDER_USAGE_DEFAULT;
			texture.binding = RENDER_TEXTURE_SHADER_RESOURCE | RENDER_TEXTURE_RENDER_TARGET;
			unsigned int pixel = 0; TextureSubresourceData data;
			data.data = &pixel; data.rowPitch = data.slicePitch = sizeof(pixel);
			GpuHandle textures[2];
			for (auto &handle : textures)
				CHECK(device->createTexture(texture, &data, 1, &handle) == RENDER_RESULT_OK);
			CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
			f.events.clear();
			auto context = device->immediateContext();
			draw.texturePresenceMask = 1U << last;
			// Force recycling. The altered declaration on draws 4-5 is
			// valid for adjacency, but cannot name the original header.
			const unsigned int frames = 5;
			for (unsigned int frame = 0; frame < frames; ++frame)
			{
				f.indexedExecutions.clear(); f.textureBindings.clear(); f.topologies.clear();
				CHECK(context->beginFrame() == RENDER_RESULT_OK);
				for (unsigned int i = 0; i != 7; ++i)
				{
					if (i == 5) CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_LIST) == RENDER_RESULT_OK);
					draw.textures[last] = textures[i >= 2 && i < 5 ? 1 : 0];
					draw.layout.elements[1].byteOffset = i == 3 || i == 4 ? 8 : 12;
					draw.state.constants.world.values[12] = static_cast<float>(frame * 7 + i);
					draw.vertexOffset = i & 1U ? 16 : 0;
					draw.baseVertex = i & 1U ? -1 : 0;
					CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
				}
				CHECK(context->endFrame() == RENDER_RESULT_OK);
				CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
				CHECK(Complete(device.get()).presented && !f.wrongThread);
				CHECK(f.indexedExecutions.size() == 7);
				for (unsigned int i = 0; i != 7; ++i)
				{
					const auto &record = f.indexedExecutions[i];
					CHECK(record.layout.elements[1].byteOffset == (i == 3 || i == 4 ? 8U : 12U));
					CHECK(record.state.constants.world.values[12] == static_cast<float>(frame * 7 + i));
					CHECK(record.vertexOffset == (i & 1U ? 16U : 0U) && record.base == (i & 1U ? -1 : 0));
				}
				const size_t size = f.textureBindings.size();
				CHECK(size >= 2 && f.textureBindings[size - 2].stage == last && f.textureBindings.back().stage == last);
				CHECK(f.textureBindings[size - 2].texture != f.textureBindings.back().texture);
				CHECK(f.topologies.size() >= 2 && f.topologies[f.topologies.size() - 2] == RENDER_PRIMITIVE_LINE_LIST &&
					f.topologies.back() == RENDER_PRIMITIVE_TRIANGLE_LIST);
			}
			ThreadedRenderMetrics metrics;
			CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && !metrics.rejectedPackets);
			if (!enabled)
			{
				events = f.events; peak = metrics.peakPacketBytes;
				CHECK(!metrics.meshDraws && !metrics.meshBytesAvoided);
				continue;
			}
			CHECK(f.events == events && metrics.peakPacketBytes == peak);
			CHECK(metrics.meshDraws == 7 * frames && metrics.meshBindingHits == 3 * frames);
			CHECK(metrics.meshInputReuses == 4 * frames && metrics.meshWorldPatches == 4 * frames);
			CHECK(metrics.meshBytesAvoided && !metrics.meshLightPatches);

			// The backend can unbind a texture that aliases the output.
			// Both identical draws must issue that texture setter.
			f.textureBindings.clear();
			CHECK(context->beginFrame() == RENDER_RESULT_OK);
			CHECK(context->setRenderTargets(textures[0], GpuHandle()) == RENDER_RESULT_OK);
			CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
			CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
			CHECK(context->setRenderTargets(GpuHandle(), GpuHandle()) == RENDER_RESULT_OK);
			CHECK(context->endFrame() == RENDER_RESULT_OK);
			CHECK(SubmitThreadedRenderFrame(device.get(), false) == RENDER_RESULT_OK);
			CHECK(!Complete(device.get()).presented);
			CHECK(f.textureBindings.size() == LEGACY_TEXTURE_STAGE_COUNT + 1);
			CHECK(f.textureBindings.back().stage == last);
			CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && metrics.meshBindingHits == 3 * frames);

			// The numerical handles in the source record did not change.
			// A destruction command in the same packet still retires the proof.
			CHECK(context->beginFrame() == RENDER_RESULT_OK);
			CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
			CHECK(device->destroyResource(textures[0]));
			CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_INVALID_ARGUMENT);
			CHECK(CancelThreadedRenderFrame(device.get(), RENDER_RESULT_INVALID_ARGUMENT) ==
				(serial ? RENDER_RESULT_INVALID_ARGUMENT : RENDER_RESULT_OK));
			CHECK(!Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT).presented);
		}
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

void OwnerDrawRangesDoNotWrap()
{
	Fixture f;
	auto device = Device(f);
	const auto draw = IndexedRecord(device.get());
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	auto context = device->immediateContext();
	// Narrow arithmetic would turn each out-of-range request into a
	// valid first element or one-element count in the initialized buffer.
	for (bool indexed : {false, true})
	for (bool largeCount : {false, true})
	{
		f.events.clear();
		const unsigned int wrap = indexed ? (1U << 31) : (1U << 28);
		const unsigned int count = largeCount ? wrap + 1U : 1U;
		const unsigned int first = largeCount ? 0U : wrap - 1U;
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(context->setVertexBuffer(draw.vertexBuffer, 16, 16) == RENDER_RESULT_OK);
		if (indexed)
		{
			CHECK(context->setIndexBuffer(draw.indexBuffer, RENDER_FORMAT_R16_UINT, 2) == RENDER_RESULT_OK);
			CHECK(context->drawIndexed(count, first, 0) == RENDER_RESULT_OK);
		}
		else CHECK(context->draw(count, first) == RENDER_RESULT_OK);
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
		const auto completion = Complete(device.get(), RENDER_RESULT_FAILED);
		CHECK(completion.resourceFailure && !completion.presented);
		CHECK(std::count(f.events.begin(), f.events.end(), indexed ? DRAW_INDEXED : DRAW) == 0);
	}
	// Both byte products fit in 64 bits. Their sum with the offset
	// wraps to one, which would look like an initialized end position.
	f.events.clear();
	const unsigned int largest = ~0U;
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setVertexBuffer(draw.vertexBuffer, largest, 2) == RENDER_RESULT_OK);
	CHECK(context->draw(2, largest) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
	const auto completion = Complete(device.get(), RENDER_RESULT_FAILED);
	CHECK(completion.resourceFailure && !completion.presented);
	CHECK(std::count(f.events.begin(), f.events.end(), DRAW) == 0);
}

void SparseIndexedBindingsFailInOrder()
{
	enum class Failure { Bind, Unbind, Index };
	const unsigned int last = LEGACY_TEXTURE_STAGE_COUNT - 1U;
	for (bool serial : {false, true})
	for (Failure failure : {Failure::Bind, Failure::Unbind, Failure::Index})
	{
		Fixture f;
		ThreadedRenderOptions options;
		options.serial = serial;
		options.meshPackets = true;
		auto device = Device(f, options);
		auto draw = IndexedRecord(device.get());
		TextureDescriptor descriptor;
		descriptor.width = descriptor.height = 1;
		descriptor.format = RENDER_FORMAT_R8G8B8A8_UNORM;
		unsigned int pixel = 0;
		TextureSubresourceData data;
		data.data = &pixel;
		data.rowPitch = data.slicePitch = sizeof(pixel);
		GpuHandle texture;
		CHECK(device->createTexture(descriptor, &data, 1, &texture) == RENDER_RESULT_OK);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		f.events.clear();
		// The first draw sets every stage. On the second draw only stages
		// 0, 2 and the last change. A failed null bind has no live resource.
		const bool unbind = failure == Failure::Unbind;
		const bool index = failure == Failure::Index;
		f.returnedFailureEvent = index ? INDEX : BIND_TEXTURE;
		f.returnedFailureOccurrence = index ? 2U : LEGACY_TEXTURE_STAGE_COUNT + 2U;
		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		draw.textures[2] = unbind ? texture : GpuHandle();
		draw.texturePresenceMask = unbind ? 4U : 0U;
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		draw.textures[0] = draw.textures[last] = texture;
		draw.textures[2] = unbind ? GpuHandle() : texture;
		draw.texturePresenceMask = 1U | (1U << last) | (unbind ? 0U : 4U);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
		CHECK(device->destroyResource(texture));
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) ==
			(serial ? RENDER_RESULT_UNSUPPORTED : RENDER_RESULT_OK));
		const auto completion = Complete(device.get(), RENDER_RESULT_UNSUPPORTED);
		CHECK(!completion.presented && completion.outcome.hasCommandFailure() && !f.wrongThread);
		CHECK(completion.resourceFailure == !unbind);
		std::vector<int> expected = { BEGIN, LAYOUT, VERTEX };
		expected.insert(expected.end(), LEGACY_TEXTURE_STAGE_COUNT, BIND_TEXTURE);
		expected.insert(expected.end(), { TOPOLOGY, INDEX, DRAW_INDEXED, LAYOUT, VERTEX, BIND_TEXTURE, BIND_TEXTURE });
		if (index) expected.insert(expected.end(), { BIND_TEXTURE, INDEX });
		expected.insert(expected.end(), { DESTROY_RESOURCE, END });
		CHECK(f.events == expected);
		CHECK(f.textureBindings.size() == LEGACY_TEXTURE_STAGE_COUNT + (index ? 3U : 2U));
		CHECK(f.textureBindings[LEGACY_TEXTURE_STAGE_COUNT].stage == 0);
		CHECK(f.textureBindings[LEGACY_TEXTURE_STAGE_COUNT + 1].stage == 2);
		CHECK(f.textureBindings[LEGACY_TEXTURE_STAGE_COUNT + 1].texture.isValid() == !unbind);
		if (index) CHECK(f.textureBindings.back().stage == last);

		f.returnedFailureEvent = -1;
		f.events.clear();
		draw.textures[0] = draw.textures[2] = draw.textures[last] = GpuHandle();
		draw.texturePresenceMask = 0;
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

void CompactIndexedDrawAdmissionAndResourceFailure(bool meshPackets)
{
	ThreadedRenderOptions options; options.meshPackets = meshPackets;
	Fixture f; auto device = Device(f, options); auto draw = IndexedRecord(device.get(), RENDER_USAGE_DYNAMIC);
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
	for (unsigned int bad = 0; bad < 14; ++bad)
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
		if (bad == 10) invalid.startIndex = ~0U;
		if (bad == 11) invalid.indexCount = 0;
		if (bad == 12) invalid.indexOffset = 1;
		if (bad == 13) invalid.indexBuffer = GpuHandle(draw.indexBuffer.index(), draw.indexBuffer.generation() + 1);
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedIndexedDraw(device.get(), draw) == RENDER_RESULT_OK);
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
	Fixture smallFixture;
	options.maxPacketBytes = sizeof(ThreadedIndexedDraw) - 1;
	auto limited = Device(smallFixture, options); auto tooLarge = IndexedRecord(limited.get());
	CHECK(DrainThreadedRenderDevice(limited.get()) == RENDER_RESULT_OK);
	CHECK(limited->immediateContext()->beginFrame() == RENDER_RESULT_OK);
	CHECK(SubmitThreadedIndexedDraw(limited.get(), tooLarge) == RENDER_RESULT_OUT_OF_MEMORY);
	CHECK(CancelThreadedRenderFrame(limited.get(), RENDER_RESULT_OUT_OF_MEMORY) == RENDER_RESULT_OK);
	CHECK(!Complete(limited.get(), RENDER_RESULT_OUT_OF_MEMORY).presented);
}

#if defined(RTS_RENDERER_HAS_D3D11)
void DisplayRejectionPreservesOwnerResult()
{
	for (bool serial : {false, true})
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial;
		auto device = Device(f, options);
		auto context = device->immediateContext();
		for (bool failDraw : {false, true})
		{
			f.failDraw = failDraw;
			CHECK(context->beginFrame() == RENDER_RESULT_OK);
			CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
			CHECK(context->endFrame() == RENDER_RESULT_OK);
			const auto backend = failDraw ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
			CHECK(SubmitFailedThreadedRenderFrame(device.get(), RENDER_RESULT_INVALID_ARGUMENT,
				FrameOutputPolicy::Display) ==
				(serial ? backend : RENDER_RESULT_OK));
			const auto completed = Complete(device.get(), backend);
			CHECK(completed.displayRejection == RENDER_RESULT_INVALID_ARGUMENT &&
				completed.outcome.commandResult() == backend && !completed.presented &&
				!completed.rejectedOutputOnly && !completed.resourceFailure);
		}
		f.failDraw = false;
		EmptyFrame(device.get());
		const auto retry = Complete(device.get());
		CHECK(retry.presented && retry.displayRejection == RENDER_RESULT_OK &&
			f.draws == 2 && !f.wrongThread);
		ThreadedRenderMetrics metrics;
		CHECK(GetThreadedRenderMetrics(device.get(), &metrics) &&
			metrics.completedFrames == 3 && metrics.failedFrames == 2);
	}
}

void FacadeFailureSealsPartialTarget()
{
	for (bool serial : {false, true})
	for (bool publish : {false, true})
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial;
		auto device = Device(f, options);
		auto context = device->immediateContext();
		NativeW3DRenderer renderer;
		CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device.get()) == RENDER_RESULT_OK);
		TextureDescriptor descriptor; descriptor.width = descriptor.height = 4;
		descriptor.format = RENDER_FORMAT_B8G8R8A8_UNORM; descriptor.usage = RENDER_USAGE_DEFAULT;
		descriptor.binding = RENDER_TEXTURE_SHADER_RESOURCE | RENDER_TEXTURE_RENDER_TARGET;
		GpuHandle target;
		CHECK(device->createTexture(descriptor, nullptr, 0, &target) == RENDER_RESULT_OK);
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		const auto sequence = renderer.CurrentThreadedFrameSequence();
		CHECK(context->setRenderTargets(target, GpuHandle()) == RENDER_RESULT_OK);
		CHECK(context->clearTargets(RENDER_CLEAR_COLOR, RenderFloat4(), 1, 0) == RENDER_RESULT_OK);
		if (publish)
		{
			// Force execution of the prefix independently of pool availability.
			CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
			CHECK(ThreadedCompletionQueueEmpty(device.get()));
		}
		NativeW3DRecoveryTestAccess::RecordFrameFailure(renderer, RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(renderer.EndFrame(!publish) == RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(!renderer.IsFrameOpen() && !renderer.CurrentThreadedFrameSequence());
		CHECK(renderer.LastThreadedSubmissionSequence() == sequence);
		const auto failed = Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(failed.sequence == sequence && failed.resourceFailure && !failed.presented);
		CHECK(failed.rejectedOutputOnly && failed.displayRejection == RENDER_RESULT_OK);
		CHECK(failed.outcome.commandResult() == RENDER_RESULT_INVALID_ARGUMENT && failed.outcome.frameEnded());
		CHECK(std::count(f.events.begin(), f.events.end(), CLEAR) == 1 &&
			std::count(f.events.begin(), f.events.end(), END) == 1 && !f.presents);

		// A dependent frame cannot sample the incomplete target. A new full
		// clear reestablishes valid contents without inheriting the latch.
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		CHECK(context->setTexture(0, target) == RENDER_RESULT_OK);
		CHECK(renderer.EndFrame(true) == (serial ? RENDER_RESULT_FAILED : RENDER_RESULT_OK));
		CHECK(Complete(device.get(), RENDER_RESULT_FAILED).resourceFailure && f.textureBindings.empty());
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		CHECK(context->setRenderTargets(target, GpuHandle()) == RENDER_RESULT_OK);
		CHECK(context->clearTargets(RENDER_CLEAR_COLOR, RenderFloat4(), 1, 0) == RENDER_RESULT_OK);
		CHECK(context->setRenderTargets(GpuHandle(), GpuHandle()) == RENDER_RESULT_OK);
		CHECK(context->setTexture(0, target) == RENDER_RESULT_OK);
		CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
		CHECK(Complete(device.get()).presented && f.textureBindings.size() == 1);

		// An earlier backend error in the same packet must still execute and
		// win on the owner. The synchronous facade reports its own rejection.
		f.failDraw = true;
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
		NativeW3DRecoveryTestAccess::RecordFrameFailure(renderer, RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(renderer.EndFrame(false) == RENDER_RESULT_INVALID_ARGUMENT);
		const auto earlier = Complete(device.get(), RENDER_RESULT_FAILED);
		CHECK(earlier.outcome.commandResult() == RENDER_RESULT_FAILED && !earlier.resourceFailure);
		CHECK(!earlier.rejectedOutputOnly);
		CHECK(f.draws == 1 && f.presents == 1 && !f.wrongThread);
		CHECK(device->destroyResource(target));
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		CHECK(renderer.Shutdown() == RENDER_RESULT_OK);
	}
}

void CheckNativeLayout(const LegacyVertexLayout &layout, const NativeDrawPacket &packet)
{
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
	CheckNativeLayout(layout, packet);
}

#ifdef _WIN64
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
void DrawInputPadding()
{
	// Poison only the two gaps in the compared prefix. Keep actual fields,
	// the entire state, inactive elements and neighboring range data intact.
	ThreadedIndexedDraw draw;
	draw.layout.stride = 32;
	draw.layout.elementCount = 2;
	draw.layout.preTransformed = true;
	draw.layout.elements[1].byteOffset = 12;
	draw.useVertexFormat = true;
	draw.texturePresenceMask = 0x55;
	draw.vertexOffset = 48;
	constexpr size_t transform = offsetof(ThreadedIndexedDraw, layout) +
		offsetof(LegacyVertexLayout, preTransformed) + sizeof(bool);
	constexpr size_t format = offsetof(ThreadedIndexedDraw, useVertexFormat) + sizeof(bool);
	static_assert(transform + 3 == offsetof(ThreadedIndexedDraw, layout) +
		offsetof(LegacyVertexLayout, elements) &&
		format + 3 == offsetof(ThreadedIndexedDraw, texturePresenceMask),
		"Update padding coverage if the native layout changes");
	unsigned char expected[sizeof(draw)];
	auto *bytes = reinterpret_cast<unsigned char *>(&draw);
	for (auto offset : {transform, format}) {
		std::memcpy(expected, bytes, sizeof(draw));
		std::memset(expected + transform, 0, 3);
		std::memset(expected + format, 0, 3);
		std::memset(bytes + offset, 0xa5, 3);
		detail::ClearDrawInputPadding(draw);
		CHECK(std::memcmp(expected, bytes, sizeof(draw)) == 0);
	}
}

void MixedFactoredMeshReferences(bool cohorts)
{
	// Isolate the profile so ordinary packet-lane draws cannot satisfy the
	// factored-record check. Only shutdown exports the producer counters.
	const auto directory = PipelineTestDirectory(L"mixed-mesh");
	const wchar_t *setting = L"RTS_PACKET_PROFILE", *path = L"RTS_PRODUCER_CPU_PHASE_DIR";
	wchar_t oldSetting[MAX_PATH] = {}, oldPath[MAX_PATH] = {};
	CHECK(GetEnvironmentVariableW(setting, oldSetting, MAX_PATH) < MAX_PATH);
	CHECK(GetEnvironmentVariableW(path, oldPath, MAX_PATH) < MAX_PATH);
	CHECK(SetEnvironmentVariableW(setting, L"1"));
	CHECK(SetEnvironmentVariableW(path, directory.c_str()));
	Fixture f;
	f.captureLayoutBytes = true;
	ThreadedRenderOptions options;
	options.meshPackets = options.fastState = true;
	options.sortedCohorts = cohorts;
	options.resourceCapacity = 16;
	options.maxFramesInFlight = 2;
	options.maxPacketCommands = 32;
	auto owner = Device(f, options);
	auto *device = owner.get();
	NativeW3DRenderer renderer;
	CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device) == RENDER_RESULT_OK);
	NativeW3DResources resources;
	CHECK(resources.Bind(&renderer) == RENDER_RESULT_OK);
	static const unsigned char buffer[32768] = {};
	const unsigned short indices[] = {0,1,2,2,1,0};
	BufferDescriptor vb, ib;
	vb.byteCount = sizeof(buffer); vb.stride = 32;
	vb.binding = RENDER_BUFFER_VERTEX; vb.usage = RENDER_USAGE_DEFAULT;
	ib.byteCount = sizeof(indices); ib.binding = RENDER_BUFFER_INDEX;
	GpuHandle vertex, index;
	CHECK(resources.CreateBuffer(vb, buffer, sizeof(buffer), &vertex) == RENDER_RESULT_OK);
	CHECK(resources.CreateBuffer(ib, indices, sizeof(indices), &index) == RENDER_RESULT_OK);
	CHECK(DrainThreadedRenderDevice(device) == RENDER_RESULT_OK && f.createdHandles.size() == 2);

	std::vector<unsigned char> expected;
	auto remember = [&](const LegacyLogicalState &state) {
		const auto *data = reinterpret_cast<const unsigned char *>(&state);
		expected.insert(expected.end(), data, data + sizeof(state));
	};
	CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
	auto context = device->immediateContext();
	// Leave space for the entire sorted span without a grow or early publish.
	for (unsigned i = 0; i < 4; ++i)
		CHECK(context->updateBuffer(vertex, buffer, sizeof(buffer), 0) == RENDER_RESULT_OK);
	CHECK(context->updateBuffer(vertex, buffer, 257, 0) == RENDER_RESULT_OK);
	NativeDrawPacket packet;
	packet.vertexBuffer = vertex; packet.indexBuffer = index;
	packet.indexed = true; packet.vertexCount = packet.indexCount = 3;
	packet.vertexStride = packet.vertexLayout.stride = 32;
	packet.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
	packet.vertexLayout.elementCount = 1;
	packet.vertexLayout.elements[0].semantic = RENDER_VERTEX_SEMANTIC_POSITION;
	packet.vertexLayout.elements[0].format = RENDER_VERTEX_DATA_FLOAT3;
	ResetTrackedLegacyState();
	TrackLegacyPipelineState(LegacyPipelineState());
	std::vector<LegacyLogicalState> states(9);
	LegacyMaterialState material;
	LegacyLightState lights[LEGACY_LIGHT_COUNT];
	RenderMatrix4 worlds[2];
	for (unsigned i = 0; i < 5; ++i)
	{
		// Evict both decoded slots before the first patch and the second
		// restoration. The first restoration exercises a still-hot slot.
		if (i == 1 || i == 4)
			CHECK(context->drawIndexedInstanced(3, 0, 0, worlds, 2) == RENDER_RESULT_OK);
		material.specularPower = i % 2 ? 29.f : 3.f;
		TrackLegacyMaterial(material);
		lights[3].theta = i % 2 ? 13.f : 5.f;
		TrackValidatedLegacyLightEnvironment(RenderFloat4(0, 0, 0, i % 2 ? -0.f : 1.f), lights);
		LegacyShadowSnapshot lease;
		const auto *state = lease.TryAcquire();
		CHECK(state);
		if (!i)
		{
			// The ordinary anchor differs only in its inline material. The
			// original shadow state becomes a new factored record.
			LegacyLogicalState anchor;
			std::memcpy(&anchor, state, sizeof(anchor));
			anchor.constants.material.specularPower = 41.f;
			remember(anchor);
			CHECK(renderer.Submit(resources, anchor, packet) == RENDER_RESULT_OK);
		}
		if (i == 4) std::memcpy(&states[0], state, sizeof(*state));
		remember(*state);
		CHECK(renderer.Submit(resources, *state, packet) == RENDER_RESULT_OK);
	}
	ResetTrackedLegacyState();

	// A third distinct source evicts slot zero on the owner. Return to it
	// just before the ninth source evicts it from the producer's eight-entry
	// table, so the next lookup must recover its tag from the second MRU.
	for (unsigned i = 1; i < states.size(); ++i)
		states[i].constants.pixelShaderConstants[7].w = static_cast<float>(i + 50);
	constexpr unsigned order[] = {0,1,2,0,3,4,5,6,7,0,8,0,2,3,0};
	constexpr unsigned count = sizeof(order) / sizeof(order[0]);
	const size_t sortedStart = expected.size() / sizeof(LegacyLogicalState);
	NativeW3DSortedRunView runs[count] = {};
	for (unsigned i = 0; i < count; ++i)
	{
		const auto &state = states[order[i]];
		remember(state);
		runs[i] = {&state, &packet, i * 32, 3, (i % 2) * 3, 3};
	}
	{
		NativeW3DTextureBindingCache textures;
		NativeW3DSortedBatchBindingCache bindings;
		ThreadedSortedDrawBatch batch;
		unsigned accepted = 0;
		const NativeW3DSortedUpload upload = {vertex, index};
		CHECK(NativeW3DRecoveryTestAccess::SortedRuns(renderer, resources, upload, runs,
			count, textures, bindings, batch, accepted) == RENDER_RESULT_OK && accepted == count);
	}
	// A stage-seven edit replaces the pre-sort anchor. Stage one is inline
	// and must now use the replacement, even after a cohort cleared the MRU.
	auto &next = states[0];
	auto submit = [&] {
		remember(next);
		CHECK(renderer.Submit(resources, next, packet) == RENDER_RESULT_OK);
	};
	next.constants.textureTransforms[7].values[3] = 37.f;
	submit();
	next.constants.textureTransforms[1].values[3] = -0.f;
	next.constants.material.specularPower = 61.f;
	submit();
	auto finish = [&] {
		CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
		const auto completion = Complete(device);
		CHECK(completion.presented && !completion.resourceFailure && !f.wrongThread);
		CHECK(resources.PublishThreadedCompletion(completion.sequence, false) == RENDER_RESULT_OK);
		CHECK(f.layoutBytes == expected);
		CHECK(f.indexedExecutions.size() * sizeof(LegacyLogicalState) == expected.size());
		CHECK(f.submittedLayoutMasks.size() == f.indexedExecutions.size());
		for (size_t i = 0; i < f.indexedExecutions.size(); ++i)
		{
			const auto &draw = f.indexedExecutions[i];
			const bool sorted = i >= sortedStart && i < sortedStart + count;
			CHECK(draw.vertex == f.createdHandles[0] && draw.index == f.createdHandles[1]);
			CHECK(draw.stride == packet.vertexStride && draw.format == packet.indexFormat);
			CHECK(draw.vertexOffset == (sorted ? runs[i - sortedStart].vertexOffset : packet.vertexOffset));
			CHECK(draw.first == (sorted ? runs[i - sortedStart].startIndex : packet.startIndex));
			CHECK(draw.count == 3 && !draw.base && !draw.indexOffset && !f.submittedLayoutMasks[i]);
			CheckNativeLayout(draw.layout, packet);
		}
	};
	for (auto &state : states) state.constants.material.specularPower = 999.f;
	finish();

	// Three packets in a two-slot pool force recycling. Start each at offset
	// zero with the same base but different inline edits. Reusing a stale
	// anchor would make the first draw reference itself on a recycled slot.
	CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
	for (unsigned segment = 0; segment < 3; ++segment)
	{
		next.constants.textureTransforms[0].values[3] = static_cast<float>(segment + 1);
		submit();
		next.constants.material.specularPower = static_cast<float>(segment + 2);
		submit();
		// Fill exactly to the command limit, counting the first OP_BEGIN.
		if (segment < 2)
			for (unsigned n = segment ? 2 : 3; n < options.maxPacketCommands; ++n)
				CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
	}
	next.constants.textureTransforms[7].values[3] = 999.f;
	finish();
	ThreadedRenderMetrics metrics;
	CHECK(GetThreadedRenderMetrics(device, &metrics));
	CHECK(metrics.meshDraws == 14 && metrics.meshLightPatches == 2 && !metrics.rejectedPackets);
	CHECK(metrics.sortedCohorts == (cohorts ? 1U : 0U));
	CHECK(metrics.sortedCohortDraws == (cohorts ? count : 0U));
	CHECK(resources.Shutdown() == RENDER_RESULT_OK);
	CHECK(renderer.Shutdown() == RENDER_RESULT_OK);
	device->shutdown();
	CHECK(SetEnvironmentVariableW(setting, oldSetting[0] ? oldSetting : nullptr));
	CHECK(SetEnvironmentVariableW(path, oldPath[0] ? oldPath : nullptr));
	const auto rows = ReadAndRemovePacketProfile(directory, true);
	// One original shadow, one after changing anchors and one per segment.
	CHECK(rows.find("indexed-factored,indexed-record,5,") != std::string::npos);
}

void NativePacketLane(bool enabled)
{
	DrawInputPadding();
	const wchar_t *factor = L"RTS_MESH_FACTOR";
	const wchar_t *proof = L"RTS_MESH_PROOF", *profile = L"RTS_PACKET_PROFILE", *path = L"RTS_PRODUCER_CPU_PHASE_DIR";
	wchar_t oldProof[MAX_PATH] = {}, oldProfile[MAX_PATH] = {}, oldPath[MAX_PATH] = {};
	CHECK(GetEnvironmentVariableW(proof, oldProof, MAX_PATH) < MAX_PATH);
	CHECK(GetEnvironmentVariableW(profile, oldProfile, MAX_PATH) < MAX_PATH);
	CHECK(GetEnvironmentVariableW(path, oldPath, MAX_PATH) < MAX_PATH);
	wchar_t oldFactor[MAX_PATH] = {};
	CHECK(GetEnvironmentVariableW(factor, oldFactor, MAX_PATH) < MAX_PATH);
	enum class Case { Ordinary, Split, OwnerFailure, Serial, NoMesh, NoFastState };
	for (Case test : {Case::Ordinary, Case::Split, Case::OwnerFailure, Case::Serial, Case::NoMesh, Case::NoFastState})
	{
		std::vector<int> events;
		ThreadedRenderMetrics reference;
		std::string factoredRows;
		for (unsigned mode : {0u, 1u, 2u})
		{
			const bool candidate = mode != 0;
			// The proof alone must not enable factoring. An invalid value
			// must give the exact factor-only baseline, including charges.
			CHECK(SetEnvironmentVariableW(proof, mode == 1 ? L"10" : L"1"));
			std::wstring directory;
			if (test == Case::Ordinary)
			{
				directory = PipelineTestDirectory(L"mesh-proof");
				CHECK(SetEnvironmentVariableW(profile, L"1"));
				CHECK(SetEnvironmentVariableW(path, directory.c_str()));
			}
			// Compare to ordinary admission with the same packet policy.
			// The reference always validates generations via the allocator.
			Fixture f;
			ThreadedRenderOptions options;
			options.meshPackets = test != Case::NoMesh;
			options.fastState = candidate && test != Case::NoFastState;
			options.serial = test == Case::Serial;
			options.packetAppend = test == Case::Split;
			options.sortedCohorts = false;
			options.maxPacketCommands = test == Case::Split ? 7 : 64;
			CHECK(SetEnvironmentVariableW(factor, candidate ? L"1" : L"0"));
			auto device = Device(f, options);
			NativeW3DRenderer renderer;
			CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device.get()) == RENDER_RESULT_OK);
			NativeW3DResources resources;
			CHECK(resources.Bind(&renderer) == RENDER_RESULT_OK);
			NativeDrawPacket packet;
			static const unsigned char vertices[32768] = {};
			const unsigned short indices[] = {0,1,2,2,1,0};
			BufferDescriptor vb; vb.byteCount = sizeof(vertices); vb.stride = 32;
			vb.binding = RENDER_BUFFER_VERTEX; vb.usage = RENDER_USAGE_DEFAULT;
			BufferDescriptor ib; ib.byteCount = sizeof(indices); ib.binding = RENDER_BUFFER_INDEX;
			CHECK(resources.CreateBuffer(vb, vertices, sizeof(vertices), &packet.vertexBuffer) == RENDER_RESULT_OK);
			CHECK(resources.CreateBuffer(ib, indices, sizeof(indices), &packet.indexBuffer) == RENDER_RESULT_OK);
			TextureDescriptor texture; texture.width = texture.height = 1; texture.format = RENDER_FORMAT_R8G8B8A8_UNORM;
			unsigned int pixel = 0xffffffff; TextureSubresourceData data;
			data.data = &pixel; data.rowPitch = data.slicePitch = sizeof(pixel);
			GpuHandle textures[2];
			for (auto &handle : textures)
				CHECK(resources.CreateTexture(texture, &data, 1, &handle) == RENDER_RESULT_OK);
			CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK && f.createdHandles.size() == 4);
			f.events.clear();
			f.captureLayoutBytes = true;
			const bool failed = test == Case::OwnerFailure;
			if (failed)
			{
				f.returnedFailureEvent = DRAW_INDEXED;
				f.returnedFailureOccurrence = 4;
			}
			CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
			auto context = device->immediateContext();
			// Grow the resident arena, then misalign its first declaration.
			CHECK(context->updateBuffer(packet.vertexBuffer, vertices, sizeof(vertices), 0) == RENDER_RESULT_OK);
			CHECK(context->updateBuffer(packet.vertexBuffer, vertices, 257, 0) == RENDER_RESULT_OK);
			packet.indexed = true; packet.vertexCount = 3;
			packet.vertexStride = packet.vertexLayout.stride = 32;
			packet.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
			packet.vertexLayout.elementCount = 2;
			packet.vertexLayout.elements[1].semantic = RENDER_VERTEX_SEMANTIC_NORMAL;
			packet.vertexLayout.elements[1].byteOffset = 12;
			ResetTrackedLegacyState();
			LegacyPipelineState pipeline;
			TrackLegacyPipelineState(pipeline);
			std::vector<NativeDrawPacket> expected;
			std::vector<unsigned char> bytes;
			constexpr unsigned last = LEGACY_TEXTURE_STAGE_COUNT - 1;
			for (unsigned i = 0; i < 29; ++i)
			{
				packet.vertexOffset = i * packet.vertexStride;
				packet.startIndex = (i & 1U) * 3;
				packet.indexCount = 6 - packet.startIndex;
				packet.baseVertex = i & 1U;
				RenderMatrix4 world;
				world.values[12] = i == 1 ? -0.0f : static_cast<float>(i);
				CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
				if (i == 2 || i == 3)
				{
					LegacyMaterialState material;
					LegacyLightState lights[LEGACY_LIGHT_COUNT];
					LegacyFogConstants fog;
					if (i == 2) { material.specularPower = 8; lights[3].theta = 17; fog.density = 0.5f; }
					TrackLegacyMaterial(material);
					TrackLegacyFog(fog);
					TrackValidatedLegacyLightEnvironment(RenderFloat4(0, 0, 0, i == 2 ? -0.0f : 0.0f), lights);
				}
				if (i == 4) packet.vertexLayout.elementCount = 1;
				if (i == 5) packet.vertexLayout.elements[1].byteOffset = 24; // Inactive.
				packet.topology = i == 6 ? RENDER_PRIMITIVE_TRIANGLE_STRIP : RENDER_PRIMITIVE_TRIANGLE_LIST;
				if (i == 8) packet.vertexLayout.elements[0].byteOffset = 4;
				if (i == 10 || i == 11)
				{
					packet.texturePresenceMask = 1U << last;
					packet.textures[last] = textures[i - 10];
					CHECK(TrackLegacyTexturePresence(last, true));
				}
				// The logical mask and input mask are independently serialized.
				if (i == 12 || i == 13) CHECK(TrackLegacyTexturePresence(0, i == 12));
				if (i == 14) { pipeline.textureFactor = 17; TrackLegacyPipelineState(pipeline); }
				if (i == 15)
				{
					const float values[4] = {1, 2, -0.0f, 3};
					CHECK(TrackLegacyPixelShaderConstants(3, values, 1));
				}
				if (i == 16) CHECK(context->setPrimitiveTopology(RENDER_PRIMITIVE_LINE_LIST) == RENDER_RESULT_OK);
				// Fresh material bytes force the two MRU slots to miss. UV0/1
				// are inline edits, while UV2 and UV7 require a new base.
				if (i >= 20)
				{
					LegacyMaterialState changed;
					changed.specularPower = static_cast<float>(i);
					if (i == 26)
					{
						ResetTrackedLegacyState();
						TrackLegacyPipelineState(pipeline);
						CHECK(TrackLegacyTexturePresence(last, true));
					}
					if (i == 21 || i == 23) TrackLegacyPipelineState(pipeline);
					if (i < 25)
					{
						const unsigned stages[] = {0, 1, 2, 0, 7};
						const auto slot = static_cast<LegacyTransformSlot>(LEGACY_TRANSFORM_TEXTURE0 + stages[i - 20]);
						CHECK(TrackLegacyTransform(slot, world.values));
					}
					TrackLegacyMaterial(changed);
				}
				LegacyMeshSnapshot lease;
				const auto *state = lease.TryAcquire();
				CHECK(state);
				LegacyLogicalState copy;
				if (i == 17)
				{
					// A copied address must never inherit the active lease's tag.
					std::memcpy(&copy, state, sizeof(copy));
					copy.constants.view.values[9] = 11;
					state = &copy;
				}
				if (i == 18)
				{
					NativeDrawPacket bad = packet;
					bad.textures[last] = GpuHandle(textures[1].index(), textures[1].generation() + 1);
					CHECK(renderer.Submit(resources, *state, bad) == RENDER_RESULT_INVALID_ARGUMENT);
					bad = packet; ++bad.indexCount;
					CHECK(renderer.Submit(resources, *state, bad) == RENDER_RESULT_INVALID_ARGUMENT);
				}
				expected.push_back(packet);
				const auto *raw = reinterpret_cast<const unsigned char *>(state);
				bytes.insert(bytes.end(), raw, raw + sizeof(*state));
				if (i == 3 && test == Case::Ordinary)
				{
					// Exercise a virtual queue lookup between range validation and
					// the fourth draw, after the preceding writer populated scratch.
					Fixture alternate;
					FakeBackend proxy(alternate);
					RenderDeviceParameters parameters; parameters.backend = RENDER_BACKEND_D3D11;
					CHECK(proxy.initialize(parameters) == RENDER_RESULT_OK);
					proxy.forwardedQueue = device->threadedDevice();
					proxy.changeBaseOnQueueQuery = &packet.baseVertex;
					using Access = NativeW3DRecoveryTestAccess;
					auto *old = Access::SwapSubmissionDevice(renderer, &proxy);
					const auto result = renderer.Submit(resources, *state, packet);
					CHECK(Access::SwapSubmissionDevice(renderer, old) == &proxy);
					CHECK(result == RENDER_RESULT_OK && packet.baseVertex == 1000000);
					proxy.shutdown();
				}
				else CHECK(renderer.Submit(resources, *state, packet) == RENDER_RESULT_OK);
			}
			ResetTrackedLegacyState();
			CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
			const auto done = Complete(device.get(), failed ? RENDER_RESULT_UNSUPPORTED : RENDER_RESULT_OK);
			CHECK(done.presented == !failed && !done.resourceFailure && !f.wrongThread);
			CHECK(resources.PublishThreadedCompletion(done.sequence, false) == RENDER_RESULT_OK);
			const size_t count = failed ? 4 : expected.size();
			bytes.resize(count * sizeof(LegacyLogicalState));
			CHECK(f.layoutBytes == bytes && f.indexedExecutions.size() == count && f.submittedLayoutMasks.size() == count);
			for (size_t i = 0; i < count; ++i)
			{
				const auto &draw = f.indexedExecutions[i];
				const auto &source = expected[i];
				CHECK(draw.vertex == f.createdHandles[0] && draw.index == f.createdHandles[1]);
				CHECK(draw.stride == source.vertexStride && draw.vertexOffset == source.vertexOffset);
				CHECK(draw.indexOffset == source.indexOffset && draw.format == source.indexFormat);
				CHECK(draw.base == source.baseVertex && draw.first == source.startIndex && draw.count == source.indexCount);
				CHECK(f.submittedLayoutMasks[i] == source.texturePresenceMask);
				CheckNativeLayout(draw.layout, source);
				if (i >= 4) CHECK(draw.layout.elements[1].semantic == RENDER_VERTEX_SEMANTIC_POSITION &&
					draw.layout.elements[1].byteOffset == 0);
			}
			if (!failed)
			{
				const auto n = f.textureBindings.size();
				CHECK(n >= 2 && f.textureBindings[n - 2].stage == last && f.textureBindings[n - 1].stage == last);
				CHECK(f.textureBindings[n - 2].texture == f.createdHandles[2] &&
					f.textureBindings[n - 1].texture == f.createdHandles[3]);
			}
			ThreadedRenderMetrics metrics;
			CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && !metrics.rejectedPackets);
			const bool lane = enabled && options.meshPackets && options.fastState;
			CHECK(lane ? metrics.packetLaneWrites >= 3 && metrics.packetLaneProbes >= 3 :
				!metrics.packetLaneWrites && !metrics.packetLaneProbes);
			if (!candidate)
			{
				reference = metrics;
				events = f.events;
			}
			else
			{
				CHECK(events == f.events && reference.peakPacketBytes == metrics.peakPacketBytes);
				CHECK(reference.meshDraws == metrics.meshDraws && reference.meshBindingHits == metrics.meshBindingHits &&
					reference.meshWorldPatches == metrics.meshWorldPatches && reference.meshLightPatches == metrics.meshLightPatches &&
					reference.meshInputReuses == metrics.meshInputReuses && reference.meshBytesAvoided == metrics.meshBytesAvoided);
			}
			CHECK(resources.Shutdown() == RENDER_RESULT_OK);
			CHECK(renderer.Shutdown() == RENDER_RESULT_OK);
			if (!directory.empty())
			{
				device->shutdown();
				CHECK(SetEnvironmentVariableW(profile, oldProfile[0] ? oldProfile : nullptr));
				CHECK(SetEnvironmentVariableW(path, oldPath[0] ? oldPath : nullptr));
				const auto rows = ReadAndRemovePacketProfile(directory, true);
				const auto proofStart = rows.find("mesh-proof,constants,");
				CHECK((proofStart != std::string::npos) == (mode == 2 && enabled));
				if (mode == 1) factoredRows = rows;
				if (mode == 2) CHECK(rows.substr(0, proofStart) == factoredRows);
			}
		}
	}
	CHECK(SetEnvironmentVariableW(proof, oldProof[0] ? oldProof : nullptr));
	CHECK(SetEnvironmentVariableW(factor, L"1"));
	for (bool cohorts : {false, true}) MixedFactoredMeshReferences(cohorts);
	CHECK(SetEnvironmentVariableW(factor, oldFactor[0] ? oldFactor : nullptr));
}
#endif

void NativeShadowSnapshotDecoding()
{
	enum class Prefix { Skip, Publish, FailDraw, Cancel };
	for (bool meshPackets : {false, true})
	for (bool fastState : {false, true})
	for (unsigned int capacity : { 6U, 32U })
	for (unsigned int serial = 0; serial != 2; ++serial)
	for (unsigned int shadow = 0; shadow != 3; ++shadow)
	for (Prefix prefix : { Prefix::Skip, Prefix::Publish, Prefix::FailDraw, Prefix::Cancel })
	{
		const bool publish = prefix != Prefix::Skip;
		if (publish && (capacity != 6 || serial || !shadow)) continue;
		const bool failDraw = prefix == Prefix::FailDraw;
		const bool cancel = prefix == Prefix::Cancel;
		const bool failed = failDraw || cancel;
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		options.fastState = fastState;
		options.meshPackets = meshPackets;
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
		const bool lighting = shadow == 2;
		const float worlds[] = { 0.0f, -0.0f, 0.0f, 7, 9, 11, -0.0f, 13 };
		LegacyMaterialState material;
		material.specularPower = 3;
		TrackLegacyMaterial(material);
		LegacyLightState lights[LEGACY_LIGHT_COUNT];
		lights[3].theta = 5;
		TrackValidatedLegacyLightEnvironment(RenderFloat4(0, 0, 0, 1), lights);
		LegacyFogConstants fog;
		fog.density = 0.25f;
		TrackLegacyFog(fog);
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
			// Override both ends of the object block, reuse it without
			// another copy, then restore the original with a different world.
			if (lighting && (i == 1 || i == 3))
			{
				material.specularPower = i == 1 ? 29.0f : 3.0f;
				TrackLegacyMaterial(material);
				lights[3].theta = i == 1 ? 13.0f : 5.0f;
				TrackValidatedLegacyLightEnvironment(RenderFloat4(0, 0, 0, i == 1 ? -0.0f : 1.0f), lights);
				fog.density = i == 1 ? 0.75f : 0.25f;
				TrackLegacyFog(fog);
			}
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
			const bool changed = i == 0 || i == 4 || (lighting && (i == 1 || i == 3));
			CHECK(identity && (changed ? identity != previous : identity == previous));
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
			const bool patched = lighting && (i == 1 || i == 2);
			CHECK(draw.state.constants.material.specularPower == (patched ? 29.0f : 3.0f));
			CHECK(draw.state.constants.lights[3].theta == (patched ? 13.0f : 5.0f));
			CHECK(draw.state.constants.fog.density == (patched ? 0.75f : 0.25f));
			const float ambient = patched ? -0.0f : 1.0f;
			CHECK(std::memcmp(&draw.state.constants.globalAmbient.w, &ambient, sizeof(float)) == 0);
			CHECK(draw.first == (i & 1U) * 3 && draw.count == 3 && draw.layout.elementCount == 1);
		}
		// Six commands split after A/B/A. The upload packet stays the largest.
		const size_t uploads = sizeof(vertices) + extra;
		const size_t draws = capacity == 6 ? 3 : 8;
		const size_t shared = capacity == 6 ? 2 : 5;
		const size_t overrides = capacity == 6 ? 1 : 4;
		const size_t patchBytes = offsetof(LegacyFixedFunctionConstants, clipPlanes) -
			offsetof(LegacyFixedFunctionConstants, material);
		ThreadedRenderMetrics metrics;
		CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && !metrics.rejectedPackets);
		CHECK(metrics.peakPacketBytes == uploads + (3 + draws) * commandBytes +
			draws * sizeof(ThreadedIndexedDraw) - shared * sizeof(LegacyLogicalState) +
			overrides * sizeof(RenderMatrix4) + (lighting ? patchBytes : 0));
		if (meshPackets)
		{
			CHECK(metrics.meshDraws == 8 && metrics.meshBindingHits >= 2 && metrics.meshInputReuses >= 2);
			CHECK(metrics.meshWorldPatches && metrics.meshBytesAvoided);
			CHECK(metrics.meshLightPatches == (lighting ? 2U : 0U));
		}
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

void NativeSortedInputRecords()
{
	for (unsigned int serial = 0; serial < 2; ++serial)
	{
		Fixture f; ThreadedRenderOptions options; options.serial = serial != 0;
		options.maxPacketCommands = 8;
		auto device = Device(f, options);
		const size_t commandBytes = EmptyPacketBytes(device.get());
		NativeW3DRenderer renderer;
		CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device.get()) == RENDER_RESULT_OK);
		NativeW3DResources resources;
		CHECK(resources.Bind(&renderer) == RENDER_RESULT_OK);
		NativeW3DSortedUpload upload;
		unsigned char vertices[12 * 24] = {};
		const unsigned short indices[] = {0,1,2,2,1,0};
		BufferDescriptor vb; vb.byteCount = sizeof(vertices); vb.stride = 24;
		vb.binding = RENDER_BUFFER_VERTEX; vb.usage = RENDER_USAGE_IMMUTABLE;
		BufferDescriptor ib; ib.byteCount = sizeof(indices); ib.binding = RENDER_BUFFER_INDEX;
		CHECK(resources.CreateBuffer(vb, vertices, sizeof(vertices), &upload.vertex) == RENDER_RESULT_OK);
		CHECK(resources.CreateBuffer(ib, indices, sizeof(indices), &upload.index) == RENDER_RESULT_OK);
		TextureDescriptor texture; texture.width = texture.height = 1; texture.format = RENDER_FORMAT_R8G8B8A8_UNORM;
		unsigned int pixel = 0xffffffff; TextureSubresourceData data;
		data.data = &pixel; data.rowPitch = data.slicePitch = sizeof(pixel);
		GpuHandle handles[2];
		for (auto &handle : handles)
			CHECK(resources.CreateTexture(texture, &data, 1, &handle) == RENDER_RESULT_OK);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK && f.createdHandles.size() == 4);

		LegacyLogicalState state; state.texturePresenceMask = 7;
		NativeDrawPacket packet;
		packet.indexed = true; packet.vertexStride = packet.vertexLayout.stride = 24;
		packet.vertexLayout.elementCount = 1;
		packet.vertexLayout.elements[0].semantic = RENDER_VERTEX_SEMANTIC_POSITION;
		packet.vertexLayout.elements[0].format = RENDER_VERTEX_DATA_FLOAT3;
		packet.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
		packet.vertexCount = 3; packet.textures[0] = packet.textures[1] = handles[0];
		NativeW3DTextureBindingCache textures; NativeW3DSortedBatchBindingCache bindings;
		ThreadedSortedDrawBatch batch;
		auto submit = [&](const NativeDrawPacket &draw) {
			return NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources, state,
				draw, textures, bindings, &batch, &upload);
		};
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		for (unsigned int i = 0; i != 8; ++i)
		{
			// Draws 2 and 4 replace the original inputs. Draws 3 and 5 must
			// restore them. Draw 7 forces a split with a fresh owned prefix.
			packet.vertexOffset = i * 24;
			packet.startIndex = (i & 1U) ? 3 : 0;
			packet.indexCount = 6 - packet.startIndex;
			packet.textures[2] = handles[i & 1U];
			packet.textures[3] = i == 2 ? handles[1] : GpuHandle();
			packet.texturePresenceMask = i == 2 ? 15 : 7;
			packet.topology = i == 4 ? RENDER_PRIMITIVE_LINE_LIST : RENDER_PRIMITIVE_TRIANGLE_LIST;
			if (i == 3)
			{
				NativeDrawPacket bad = packet;
				bad.textures[2] = GpuHandle(handles[1].index(), handles[1].generation() + 1);
				CHECK(submit(bad) == RENDER_RESULT_INVALID_ARGUMENT);
				bad = packet; bad.textures[3] = handles[0];
				CHECK(submit(bad) == RENDER_RESULT_INVALID_ARGUMENT);
				bad = packet; ++bad.indexCount;
				CHECK(submit(bad) == RENDER_RESULT_INVALID_ARGUMENT);
				bad = packet; bad.vertexOffset = sizeof(vertices) - 24;
				CHECK(submit(bad) == RENDER_RESULT_INVALID_ARGUMENT);
			}
			CHECK(submit(packet) == RENDER_RESULT_OK);
		}
		CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
		const auto done = Complete(device.get());
		CHECK(done.presented && !done.resourceFailure && !f.wrongThread);
		CHECK(resources.PublishThreadedCompletion(done.sequence, false) == RENDER_RESULT_OK);
		CHECK(f.indexedExecutions.size() == 8 && f.submittedLayoutMasks.size() == 8);
		for (unsigned int i = 0; i != 8; ++i)
		{
			const auto &draw = f.indexedExecutions[i];
			CHECK(draw.vertex == f.createdHandles[0] && draw.index == f.createdHandles[1]);
			CHECK(draw.vertexOffset == i * 24 && draw.first == ((i & 1U) ? 3U : 0U));
			CHECK(draw.count == 6 - draw.first && draw.base == 0 && draw.indexOffset == 0);
			CHECK(f.submittedLayoutMasks[i] == (i == 2 ? 15U : 7U));
		}
		unsigned int third = 0, fourth = 0;
		for (const auto &binding : f.textureBindings)
		{
			if (binding.stage == 2)
				CHECK(binding.texture == f.createdHandles[2 + (third++ & 1U)]);
			if (binding.stage == 3)
				CHECK(binding.texture == (fourth++ == 1 ? f.createdHandles[3] : GpuHandle()));
		}
		CHECK(third == 8 && fourth == 3);
		CHECK(f.topologies == std::vector<RenderPrimitiveTopology>({RENDER_PRIMITIVE_TRIANGLE_LIST,
			RENDER_PRIMITIVE_LINE_LIST, RENDER_PRIMITIVE_TRIANGLE_LIST}));
		const size_t compactBytes = offsetof(ThreadedIndexedDraw, textures) + 3 * sizeof(GpuHandle) -
			offsetof(ThreadedIndexedDraw, vertexOffset);
		ThreadedRenderMetrics metrics;
		CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && !metrics.rejectedPackets);
		CHECK(metrics.peakPacketBytes == 8 * commandBytes + sizeof(ThreadedIndexedDraw) +
			2 * (sizeof(ThreadedIndexedDraw) - sizeof(LegacyLogicalState)) + 4 * compactBytes);

		// Three originals outlive both decoded owner slots. Revisit each
		// after eviction, then force a split and reuse the same batch object.
		f.indexedExecutions.clear();
		textures.Reset(); bindings.Reset();
		LegacyLogicalState recurring[3] = {state, state, state};
		for (unsigned int i = 0; i < 3; ++i)
			recurring[i].constants.world.values[12] = static_cast<float>(13 + i);
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		for (unsigned int i = 0; i < 10; ++i)
		{
			packet.vertexOffset = i * 24;
			packet.startIndex = (i % 2) * 3;
			packet.indexCount = 3;
			CHECK(NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources, recurring[i % 3],
				packet, textures, bindings, &batch, &upload) == RENDER_RESULT_OK);
		}
		CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
		const auto replay = Complete(device.get());
		CHECK(replay.presented && !replay.resourceFailure && !f.wrongThread);
		CHECK(resources.PublishThreadedCompletion(replay.sequence, false) == RENDER_RESULT_OK);
		CHECK(f.indexedExecutions.size() == 10);
		for (unsigned int i = 0; i < f.indexedExecutions.size(); ++i)
		{
			const auto &draw = f.indexedExecutions[i];
			CHECK(draw.state.constants.world.values[12] == static_cast<float>(13 + i % 3));
			CHECK(draw.vertexOffset == i * 24 && draw.first == (i % 2) * 3 && draw.count == 3);
		}
		CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && !metrics.rejectedPackets);
		CHECK(metrics.peakPacketBytes == 8 * commandBytes + 3 * sizeof(ThreadedIndexedDraw) + 4 * compactBytes);
		CHECK(resources.Shutdown() == RENDER_RESULT_OK && renderer.Shutdown() == RENDER_RESULT_OK);
	}
}

void NativeSortedRunSpanParity()
{
	// Reference, enabled with a split boundary, and enabled with spare capacity.
	for (unsigned int mode = 0; mode < 3; ++mode)
	for (unsigned int serial = 0; serial < 2; ++serial)
	for (unsigned int resourceFailure = 0; resourceFailure < 2; ++resourceFailure)
	{
		Fixture f;
		ThreadedRenderOptions options;
		options.serial = serial != 0;
		options.sortedCohorts = mode != 0;
		options.fastState = mode == 2;
		const bool fullCohort = mode == 2;
		options.maxPacketCommands = fullCohort ? 128U : 32U;
		auto device = Device(f, options);
		NativeW3DRenderer renderer;
		CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device.get()) == RENDER_RESULT_OK);
		NativeW3DResources resources;
		CHECK(resources.Bind(&renderer) == RENDER_RESULT_OK);
		NativeW3DSortedUpload upload;
		// Leave ample byte capacity. Exercise both the command split
		// fallback and a full cohort surrounded by ordinary records.
		const std::vector<unsigned char> vertices(8192 * 24, 0);
		const unsigned short indices[] = {0, 1, 2, 2, 1, 0};
		BufferDescriptor vb, ib;
		vb.byteCount = vertices.size(); vb.stride = 24;
		vb.binding = RENDER_BUFFER_VERTEX; vb.usage = RENDER_USAGE_DYNAMIC;
		ib.byteCount = sizeof(indices); ib.stride = 2;
		ib.binding = RENDER_BUFFER_INDEX; ib.usage = RENDER_USAGE_DYNAMIC;
		CHECK(resources.CreateBuffer(vb, nullptr, 0, &upload.vertex) == RENDER_RESULT_OK);
		CHECK(resources.CreateBuffer(ib, nullptr, 0, &upload.index) == RENDER_RESULT_OK);
		TextureDescriptor texture;
		texture.width = texture.height = 1; texture.format = RENDER_FORMAT_R8G8B8A8_UNORM;
		texture.binding = RENDER_TEXTURE_SHADER_RESOURCE | RENDER_TEXTURE_RENDER_TARGET;
		texture.usage = RENDER_USAGE_DEFAULT;
		unsigned int pixel = 0xffffffffU;
		TextureSubresourceData data;
		data.data = &pixel; data.rowPitch = data.slicePitch = sizeof(pixel);
		GpuHandle handles[2];
		for (auto &handle : handles)
			CHECK(resources.CreateTexture(texture, &data, 1, &handle) == RENDER_RESULT_OK);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);

		std::vector<int> events;
		std::vector<TextureBindingExecution> textureTrace;
		for (unsigned int pass = 0; pass < 3; ++pass)
		{
			// First inject an owner error on a repeated source. After recovery
			// compare the ordinary path and the optimized span on this device.
			f.events.clear(); f.indexedExecutions.clear(); f.textureBindings.clear();
			f.submittedLayoutMasks.clear();
			f.returnedFailureEvent = pass ? -1 : (resourceFailure ? VERTEX : DRAW_INDEXED);
			f.returnedFailureOccurrence = 3;
			f.returnedFailureSeen = 0;
			CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
			CHECK(resources.UpdateBuffer(upload.vertex, vertices.data(), vertices.size(), 0,
				RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
			CHECK(resources.UpdateBuffer(upload.index, indices, sizeof(indices), 0,
				RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
			if (pass)
				CHECK(device->immediateContext()->setRenderTargets(handles[0], GpuHandle()) == RENDER_RESULT_OK);

			NativeDrawPacket source[2];
			for (unsigned int i = 0; i < 2; ++i)
			{
				NativeDrawPacket &p = source[i];
				p.indexed = true; p.vertexStride = p.vertexLayout.stride = 24;
				p.vertexLayout.elementCount = 1;
				p.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
				p.textures[0] = handles[i];
				p.texturePresenceMask = 1;
				if (resourceFailure && (i || !pass))
				{
					p.textures[4] = handles[1];
					p.texturePresenceMask |= 16;
				}
				p.baseVertex = -7; p.indexOffset = 4; // Transient bindings override both.
			}
			std::vector<LegacyLogicalState> states(10);
			for (unsigned int i = 0; i < states.size(); ++i)
			{
				states[i].texturePresenceMask = source[0].texturePresenceMask;
				states[i].constants.world.values[12] = float(100 + i);
				states[i].constants.pixelShaderConstants[3].w = float(200 + i);
			}
			const unsigned int count = pass ? 64U : 24U;
			// Evict the producer's eight slots, then rotate three returning
			// originals through the owner's two decoded slots.
			auto stateId = [](unsigned int i) {
				if (i < 5) return 0U;
				return i < 15 ? i - 5 : (i - 15) % 3;
			};
			NativeW3DSortedRunView runs[NativeW3DSortedRunView::Capacity] = {};
			for (unsigned int i = 0; i < count; ++i)
				runs[i] = {&states[stateId(i)], &source[(i / 2) % 2],
					(i % 8) * 24, 3, (i % 2) * 3, 3};
			NativeW3DTextureBindingCache textures;
			NativeW3DSortedBatchBindingCache bindings;
			ThreadedSortedDrawBatch batch;
			unsigned int accepted = ~0U;
			auto submit = [&](const NativeW3DSortedUpload &current, unsigned int size) {
				return NativeW3DRecoveryTestAccess::SortedRuns(renderer, resources, current, runs,
					size, textures, bindings, batch, accepted);
			};
			if (!pass)
			{
				NativeW3DSortedUpload stale = upload;
				stale.vertex = GpuHandle(upload.vertex.index(), upload.vertex.generation() + 1);
				CHECK(submit(stale, count) == RENDER_RESULT_OK && accepted == 0);
				CHECK(submit(upload, NativeW3DSortedRunView::Capacity + 1) == RENDER_RESULT_OK && !accepted);
				runs[1].vertexCount = ~0U;
				CHECK(submit(upload, count) == RENDER_RESULT_OK && !accepted);
				runs[1].vertexCount = 3;
				runs[1].startIndex = 6;
				CHECK(submit(upload, count) == RENDER_RESULT_OK && !accepted);
				runs[1].startIndex = 3;
				// Replacing both ends of the prefix does not authorize the hole.
				CHECK(resources.UpdateBuffer(upload.vertex, vertices.data(), 24, 0,
					RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
				CHECK(resources.UpdateBuffer(upload.vertex, vertices.data(), 12 * 24, 48,
					RENDER_BUFFER_UPDATE_NO_OVERWRITE) == RENDER_RESULT_OK);
				CHECK(submit(upload, count) == RENDER_RESULT_OK && !accepted);
				CHECK(resources.UpdateBuffer(upload.vertex, vertices.data(), vertices.size(), 0,
					RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
				CHECK(!bindings.IsIndexBufferKnown(upload.index, RENDER_FORMAT_R16_UINT, 0));
			}
			accepted = 0;
			if (pass == 2)
			{
				// A generation mismatch after two valid draws yields just their
				// prefix. Resume from the repaired source without replaying it.
				source[1].textures[0] = GpuHandle(handles[0].index(), handles[0].generation() + 1);
				CHECK(submit(upload, count) == RENDER_RESULT_OK && accepted == 2);
				source[1].textures[0] = handles[1];
				// Leave two scalar draws to verify the previous cohort's final
				// texture, index, and state-cache publication.
				const unsigned int remaining = count - accepted - (fullCohort ? 2U : 0U);
				unsigned int resumed = 0;
				CHECK(NativeW3DRecoveryTestAccess::SortedRuns(renderer, resources, upload, runs + accepted,
					remaining, textures, bindings, batch, resumed) == RENDER_RESULT_OK);
				CHECK(fullCohort ? resumed == remaining : resumed < remaining);
				accepted += resumed;
				CHECK(accepted > 3 && accepted < count);
			}
			else if (!pass)
				CHECK(submit(upload, count) == RENDER_RESULT_OK && accepted == count);
			if (accepted)
				CHECK(bindings.IsIndexBufferKnown(upload.index, RENDER_FORMAT_R16_UINT, 0));
			for (unsigned int i = accepted; i < count; ++i)
			{
				const auto &run = runs[i];
				NativeDrawPacket packet = *run.packet;
				packet.vertexOffset = run.vertexOffset; packet.vertexCount = run.vertexCount;
				packet.startIndex = run.startIndex; packet.indexCount = run.indexCount;
				CHECK(NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources, *run.state,
					packet, textures, bindings, &batch, &upload) == RENDER_RESULT_OK);
			}
			// All admissions are finished. Commands must own every borrowed value.
			for (auto &state : states) state.constants.world.values[12] = -1.0f;
			states.clear();
			source[0].textures[0] = source[1].textures[0] = GpuHandle();
			for (auto &run : runs) run = {};
			const RenderResult expected = pass ? RENDER_RESULT_OK : RENDER_RESULT_UNSUPPORTED;
			CHECK(renderer.EndFrame(true) == (serial ? expected : RENDER_RESULT_OK));
			const auto done = Complete(device.get(), expected);
			CHECK(done.presented == (pass != 0) && !f.wrongThread);
			CHECK(done.resourceFailure == (!pass && resourceFailure));
			ThreadedRenderMetrics metrics;
			CHECK(GetThreadedRenderMetrics(device.get(), &metrics) && !metrics.rejectedPackets);
			// The first cohort stops at its third attempted draw. After
			// recovery the scalar reference contributes no cohort commands.
			const bool completed = fullCohort && pass == 2;
			CHECK(metrics.sortedCohorts == (options.sortedCohorts ? 1U : 0U) + (completed ? 1U : 0U));
			CHECK(metrics.sortedCohortDraws == (options.sortedCohorts ? 3U : 0U) + (completed ? 60U : 0U));
			CHECK(resources.PublishThreadedCompletion(done.sequence, done.resourceFailure) == RENDER_RESULT_OK);
			if (!pass)
			{
				CHECK(done.outcome.hasCommandFailure());
				CHECK(f.indexedExecutions.size() == (resourceFailure ? 2U : 3U));
				CHECK(device->recoverDevice() == RENDER_RESULT_OK);
				continue;
			}
			CHECK(f.indexedExecutions.size() == count && f.submittedLayoutMasks.size() == count);
			for (unsigned int i = 0; i < count; ++i)
			{
				const auto &draw = f.indexedExecutions[i];
				const unsigned int id = stateId(i);
				CHECK(draw.state.constants.world.values[12] == float(100 + id));
				CHECK(draw.state.constants.pixelShaderConstants[3].w == float(200 + id));
				CHECK(draw.vertexOffset == (i % 8) * 24 && draw.first == (i % 2) * 3);
				CHECK(draw.count == 3 && !draw.base && !draw.indexOffset);
				CHECK(f.submittedLayoutMasks[i] == (resourceFailure && (i / 2) % 2 ? 17U : 1U));
			}
			// Stage zero aliases the target for both draws of each first
			// pair. The next pair changes texture just once.
			unsigned int stageZero = 0;
			for (const auto &binding : f.textureBindings)
				if (!binding.stage) ++stageZero;
			CHECK(stageZero == 3 * count / 4);
			if (pass == 1) { events = f.events; textureTrace = f.textureBindings; }
			else
			{
				CHECK(f.events == events && textureTrace.size() == f.textureBindings.size());
				for (size_t i = 0; i < textureTrace.size(); ++i)
					CHECK(textureTrace[i].stage == f.textureBindings[i].stage &&
						textureTrace[i].texture == f.textureBindings[i].texture);
			}
		}
		CHECK(resources.Shutdown() == RENDER_RESULT_OK && renderer.Shutdown() == RENDER_RESULT_OK);
	}
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
void NativeDeferredSpriteTransaction()
{
	using Batch = DeferredSortedSprites;
	constexpr unsigned count = 600;
	enum Case { Disabled, Serial, PacketLimit, Success, Cancel, VertexFailure, IndexFailure, DrawFailure };
	for (Case scenario : {Disabled, Serial, PacketLimit, Success, Cancel, VertexFailure, IndexFailure, DrawFailure})
	{
		Fixture f;
		ThreadedRenderOptions options;
		options.deferSprites = scenario != Disabled;
		options.serial = scenario == Serial;
		options.fastState = true;
		if (scenario == PacketLimit) options.maxPacketCommands = 6;
		auto device = Device(f, options);
		NativeW3DRenderer renderer;
		CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device.get()) == RENDER_RESULT_OK);
		NativeW3DResources resources;
		CHECK(resources.Bind(&renderer) == RENDER_RESULT_OK);
		NativeW3DSortedUpload upload;
		BufferDescriptor vb, ib;
		vb.binding = RENDER_BUFFER_VERTEX; vb.usage = RENDER_USAGE_DYNAMIC;
		vb.stride = Batch::Stride; vb.byteCount = 13 * vb.stride;
		ib.binding = RENDER_BUFFER_INDEX; ib.usage = RENDER_USAGE_DYNAMIC;
		ib.stride = 2; ib.byteCount = count * 6 + 2;
		CHECK(resources.CreateBuffer(vb, nullptr, 0, &upload.vertex) == RENDER_RESULT_OK);
		CHECK(resources.CreateBuffer(ib, nullptr, 0, &upload.index) == RENDER_RESULT_OK);
		TextureDescriptor texture;
		texture.width = texture.height = 1; texture.format = RENDER_FORMAT_R8G8B8A8_UNORM;
		texture.binding = RENDER_TEXTURE_SHADER_RESOURCE;
		texture.usage = RENDER_USAGE_DEFAULT;
		unsigned int pixel = 0xffffffffU;
		TextureSubresourceData data;
		data.data = &pixel; data.rowPitch = data.slicePitch = sizeof(pixel);
		GpuHandle handles[LEGACY_TEXTURE_STAGE_COUNT];
		CHECK(resources.CreateTexture(texture, &data, 1, &handles[4]) == RENDER_RESULT_OK);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);

		NativeDrawPacket packet;
		packet.vertexStride = packet.vertexLayout.stride = Batch::Stride;
		packet.vertexLayout.elementCount = 1;
		packet.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
		packet.indexed = true;
		LegacyLogicalState states[3];
		states[1].texturePresenceMask = 16;
		states[1].pipeline.shaderBits = 71;
		const unsigned referenceShader = states[0].pipeline.shaderBits;
		Batch::Binding bindings[] = {{&states[0], packet.textures, 0, 0},
			{&states[1], handles, 16, 1}, {&states[2], packet.textures, 0, 0}};
		Batch::Source sources[] = {{0, 600, 0, 0}, {600, 600, 8, 1}, {1200, 600, 8, 2}};
		std::vector<unsigned char> vertices(12 * Batch::Stride, 0x71);
		// The second source's selected input is [65532,65535]. Its bias
		// is (4 - 65532) modulo 65536. Original views are source-ordered.
		std::vector<unsigned short> original(count * 3);
		for (unsigned i = 0; i < original.size(); ++i)
			original[i] = static_cast<unsigned short>((i % 4) + (i / 600 == 1 ? 65532 : 0));

		struct Scalar { unsigned source, first; float depth; };
		std::vector<Scalar> order;
		std::vector<triangle_order::CompactTriangle> compact;
		for (unsigned i = 0; i < count; ++i)
		{
			const unsigned id = i * 43 % count, source = id / 200, first = (id % 200) * 3;
			const float z = i % 3 == 0 ? std::numeric_limits<float>::denorm_min() :
				(i % 5 == 0 ? -0.0f : static_cast<float>(id % 7));
			order.push_back({source, first, z});
			compact.emplace_back(source, first, z);
		}
		const unsigned saved = _mm_getcsr();
		const unsigned controls = (saved | _MM_MASK_MASK) ^ 0x6040U;
		_mm_setcsr(controls);
		triangle_order::Sort(order.data(), order.data() + count);
		_mm_setcsr(saved);
		std::vector<unsigned short> expected;
		struct Run { unsigned group, start, count; };
		std::vector<Run> runs;
		for (const auto &triangle : order)
		{
			const unsigned group = triangle.source == 1;
			if (runs.empty() || runs.back().group != group)
				runs.push_back({group, static_cast<unsigned>(expected.size()), 0});
			runs.back().count += 3;
			for (unsigned k = 0; k < 3; ++k)
				expected.push_back(static_cast<unsigned short>(4 * triangle.source + (triangle.first + k) % 4));
		}
		CHECK(runs.size() > 64);
		Batch sprites{packet, vertices, compact, sources, original, bindings, controls};
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		bool accepted = true;
		auto submit = [&](const NativeW3DSortedUpload &current) {
			CHECK(NativeW3DRecoveryTestAccess::Deferred(renderer, resources, current, sprites,
				accepted) == RENDER_RESULT_OK);
			return accepted;
		};
		auto stale = upload;
		stale.index = GpuHandle(upload.index.index(), upload.index.generation() + 1);
		CHECK(!submit(stale));
		const GpuHandle textureHandle = handles[4];
		handles[4] = GpuHandle(textureHandle.index(), textureHandle.generation() + 1);
		CHECK(!submit(upload));
		handles[4] = textureHandle;
		sources[1].indexBase++;
		CHECK(!submit(upload));
		sources[1].indexBase--;
		const bool admitted = scenario >= Success;
		CHECK(submit(upload) == admitted);
		// Poison all borrowed views before owner dispatch. No command should
		// retain caller addresses, including texture or source-state pointers.
		for (auto &s : states) s.pipeline.shaderBits = 999;
		handles[4] = GpuHandle();
		for (auto &source : sources) source = {};
		for (auto &binding : bindings) binding = {};
		std::fill(compact.begin(), compact.end(), triangle_order::CompactTriangle(0, 0, 0));
		std::fill(original.begin(), original.end(), 0);
		if (scenario == IndexFailure || scenario == VertexFailure)
		{
			f.returnedFailureEvent = UPDATE;
			f.returnedFailureOccurrence = scenario == IndexFailure ? 2 : 1;
		}
		if (scenario == DrawFailure)
		{
			f.returnedFailureEvent = DRAW_INDEXED;
			f.returnedFailureOccurrence = 3;
		}
		if (scenario == Success)
		{
			device->PublishPendingDraws();
			// A subsequent state command cannot inherit an inferred final
			// binding from an order that was unknown on the producer.
			CHECK(device->immediateContext()->setTexture(4, textureHandle) == RENDER_RESULT_OK);
		}
		if (scenario == Cancel)
			CHECK(renderer.CancelThreadedFrame(RENDER_RESULT_FAILED) == RENDER_RESULT_OK);
		else CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
		const auto completion = Complete(device.get(), scenario == Cancel ? RENDER_RESULT_FAILED :
			(scenario > Cancel ? RENDER_RESULT_UNSUPPORTED : RENDER_RESULT_OK));
		CHECK(!f.wrongThread && completion.presented == (scenario <= Success));
		CHECK(completion.resourceFailure == (scenario == VertexFailure || scenario == IndexFailure));
		CHECK(std::count(f.events.begin(), f.events.end(), UPDATE) == (admitted ? 2 : 0));
		CHECK(resources.PublishThreadedCompletion(completion.sequence, completion.resourceFailure) == RENDER_RESULT_OK);
		GpuHandle validated;
		CHECK((resources.AcquireIndexBufferRange(upload.index, RENDER_FORMAT_R16_UINT, 0, 0,
			count * 3, &validated) == RENDER_RESULT_OK) == (admitted && !completion.resourceFailure));
		CHECK(resources.AcquireIndexBufferRange(upload.index, RENDER_FORMAT_R16_UINT, 0, 0,
			count * 3 + 1, &validated) != RENDER_RESULT_OK);
		if (admitted && scenario != IndexFailure)
		{
			CHECK(f.updateBytes.size() == expected.size() * sizeof(unsigned short));
			CHECK(!std::memcmp(f.updateBytes.data(), expected.data(), f.updateBytes.size()));
		}
		const size_t drawn = scenario == Success ? runs.size() : (scenario == DrawFailure ? 3U : 0U);
		ThreadedRenderMetrics metrics;
		CHECK(renderer.GetThreadedMetrics(&metrics));
		CHECK(metrics.deferredSpriteUploads == (admitted ? 1U : 0U));
		CHECK(metrics.deferredSpriteTriangles == (admitted ? count : 0U));
		CHECK(metrics.deferredSpriteDraws == drawn && f.indexedExecutions.size() == drawn);
		for (size_t i = 0; i < drawn; ++i)
		{
			const auto &draw = f.indexedExecutions[i];
			CHECK(draw.first == runs[i].start && draw.count == runs[i].count);
			CHECK(!draw.vertexOffset && !draw.indexOffset && !draw.base && draw.stride == Batch::Stride);
			CHECK(draw.state.pipeline.shaderBits == (runs[i].group ? 71U : referenceShader));
			CHECK(f.submittedLayoutMasks[i] == (runs[i].group ? 16U : 0U));
		}
		if (scenario == Success)
		{
			CHECK(std::count(f.events.begin(), f.events.end(), INDEX) == 1);
			CHECK(std::count(f.events.begin(), f.events.end(), TOPOLOGY) == 1);
			CHECK(f.textureBindings.size() == LEGACY_TEXTURE_STAGE_COUNT + drawn);
			CHECK(f.textureBindings.back().stage == 4 && f.textureBindings.back().texture.isValid());
		}
		CHECK(resources.Shutdown() == RENDER_RESULT_OK && renderer.Shutdown() == RENDER_RESULT_OK);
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
		// The same state can change declarations and return to the packet's
		// original layout. Change both element count and live semantics.
		NativeDrawPacket shrunk = first, changed = second;
		shrunk.vertexLayout.elementCount = 2;
		changed.vertexLayout.elements[2].semanticIndex = 1;
		changed.vertexLayout.preTransformed = true;
		const auto packetFor = [&](unsigned int i) -> const NativeDrawPacket & {
			if (i % 6 == 2) return shrunk;
			if (i % 6 == 3) return changed;
			return (i & 1U) ? second : first;
		};
		for (unsigned int pass = 0; pass < 2; ++pass)
		{
			ThreadedSortedDrawBatch batch;
			textures.Reset(); bindings.Reset();
			firstState.constants.world.values[12] = pass ? 73.0f : original.constants.world.values[12];
			for (unsigned int i = 0; i < 31; ++i)
			{
				const bool alternate = (i & 1U) != 0;
				const auto &state = alternate ? secondState : firstState;
				const auto &packet = packetFor(i);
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
			const auto &packet = packetFor(i % 31);
			const auto &state = alternate ? secondState : (i < 31 ? original : firstState);
			CheckNativeSortedMapping(f.submittedLayoutStates[i], state, f.submittedLayouts[i], packet);
			CHECK(f.indexedExecutions[i].first == packet.startIndex &&
				f.indexedExecutions[i].base == packet.baseVertex);
		}
		// Exercise the sorted transient upload across a forced publication.
		// The source has no live handles and its original bases must be ignored.
		f.indexedExecutions.clear(); f.submittedLayouts.clear(); f.submittedLayoutStates.clear();
		textures.Reset(); bindings.Reset();
		CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
		const NativeW3DSortedUpload upload = {first.vertexBuffer, first.indexBuffer};
		ThreadedSortedDrawBatch transientBatch;
		for (unsigned int i = 0; i < 4; ++i)
		{
			NativeDrawPacket packet = packetFor(i);
			packet.vertexBuffer = packet.indexBuffer = GpuHandle();
			packet.vertexCount = 7;
			packet.startIndex = (i & 1U) ? 5 : 2;
			const auto &state = (i & 1U) ? secondState : firstState;
			if (i == 2)
			{
				NativeW3DSortedUpload stale = upload;
				stale.index = GpuHandle(upload.index.index(), upload.index.generation() + 1);
				CHECK(NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources, state, packet,
					textures, bindings, &transientBatch, &stale) == RENDER_RESULT_INVALID_ARGUMENT);
			}
			CHECK(NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources, state, packet,
				textures, bindings, &transientBatch, &upload) == RENDER_RESULT_OK);
			if (i == 1) device->PublishPendingDraws();
		}
		CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
		const auto transient = Complete(device.get());
		CHECK(transient.presented && !transient.resourceFailure && !f.wrongThread);
		CHECK(resources.PublishThreadedCompletion(transient.sequence, false) == RENDER_RESULT_OK);
		CHECK(f.indexedExecutions.size() == 4);
		for (unsigned int i = 0; i < f.indexedExecutions.size(); ++i)
		{
			const auto &draw = f.indexedExecutions[i];
			CHECK(draw.vertex == f.createdHandles[0] && draw.index == f.createdHandles[1]);
			CHECK(draw.vertexOffset == 16 && draw.indexOffset == 0 && draw.base == 0);
			CHECK(draw.count == 3 && draw.first == ((i & 1U) ? 5U : 2U));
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
		if (capacity == 7 && !serial && !resourceFailure)
		{
			// BEGIN and six draws fill one packet. Even if early publication
			// loses its try-lock, the seventh draw forces the same split.
			f.indexedExecutions.clear();
			ReleaseGate release(f);
			f.gateEvent = BEGIN;
			CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
			const LegacyLogicalState saved = firstState;
			textures.Reset(); bindings.Reset();
			{
				ThreadedSortedDrawBatch batch;
				for (unsigned int i = 0; i < 7; ++i)
				{
					if (i == 6) device->PublishPendingDraws();
					CHECK(NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources,
						firstState, i == 2 ? shorter : first, textures, bindings, &batch) == RENDER_RESULT_OK);
				}
			}
			f.waitForGate();
			CHECK(renderer.CancelThreadedFrame(RENDER_RESULT_FAILED) == RENDER_RESULT_OK);
			// The owner has not decoded the first compact payload yet. Reuse
			// the same producer addresses before it can read any draw state.
			firstState = secondState;
			firstState.constants.world.values[12] = 123;
			f.checkGateStillHeld();
			f.release();
			const auto cancelled = Complete(device.get(), RENDER_RESULT_FAILED);
			CHECK(!cancelled.presented && !cancelled.resourceFailure && cancelled.outcome.hasCommandFailure());
			CHECK(resources.PublishThreadedCompletion(cancelled.sequence, false) == RENDER_RESULT_OK);
			CHECK(f.indexedExecutions.size() == 6);
			for (unsigned int i = 0; i < f.indexedExecutions.size(); ++i)
			{
				const auto &draw = f.indexedExecutions[i];
				const auto &expectedPacket = i == 2 ? shorter : first;
				CheckNativeSortedMapping(draw.state, saved, draw.layout, expectedPacket);
				CHECK(draw.first == expectedPacket.startIndex && draw.base == expectedPacket.baseVertex);
			}

			// Recycled packet offsets must name the replacement state and layout.
			f.indexedExecutions.clear();
			textures.Reset(); bindings.Reset();
			CHECK(renderer.BeginFrame() == RENDER_RESULT_OK);
			{
				ThreadedSortedDrawBatch batch;
				for (unsigned int i = 0; i < 9; ++i)
					CHECK(NativeW3DRecoveryTestAccess::SortedSubmit(renderer, resources,
						firstState, shorter, textures, bindings, &batch) == RENDER_RESULT_OK);
			}
			CHECK(renderer.EndFrame(true) == RENDER_RESULT_OK);
			const auto replacement = Complete(device.get());
			CHECK(replacement.presented && !replacement.resourceFailure &&
				replacement.sequence > cancelled.sequence && !f.wrongThread);
			CHECK(resources.PublishThreadedCompletion(replacement.sequence, false) == RENDER_RESULT_OK);
			CHECK(f.indexedExecutions.size() == 9);
			for (const auto &draw : f.indexedExecutions)
			{
				CheckNativeSortedMapping(draw.state, firstState, draw.layout, shorter);
				CHECK(draw.first == shorter.startIndex && draw.base == shorter.baseVertex);
			}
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

void GenerationsAndResourceFailure(bool fastState)
{
	Fixture f;
	ThreadedRenderOptions options; options.resourceCapacity = 1;
	options.fastState = fastState;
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

	// The creation passed producer validation and failed on the owner.
	// A successful rollback revokes the sole descriptor immediately.
	f.failCreate = false;
	CHECK(RollbackThreadedRenderResource(device.get(), first) == RENDER_RESULT_OK);
	CHECK(RollbackThreadedRenderResource(device.get(), first) == RENDER_RESULT_INVALID_ARGUMENT);
	const auto rejected = [&](GpuHandle stale, bool texture) {
		IRenderContext *context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		CHECK((texture ? context->setTexture(0, stale) :
			context->setVertexBuffer(stale, 4, 0)) == RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(context->endFrame() == RENDER_RESULT_INVALID_ARGUMENT);
		CHECK(device->present() == RENDER_RESULT_OK);
		CHECK(Complete(device.get(), RENDER_RESULT_INVALID_ARGUMENT).outcome.hasCommandFailure());
	};
	rejected(first, false);

	// A rejected texture reserves and then releases its logical slot.
	// Recycle that same index across types, create and destroy boundaries.
	TextureDescriptor texture;
	texture.width = texture.height = 1;
	texture.format = RENDER_FORMAT_R8G8B8A8_UNORM;
	texture.usage = RENDER_USAGE_DEFAULT;
	GpuHandle tex;
	CHECK(device->createTexture(texture, nullptr, 1, &tex) == RENDER_RESULT_INVALID_ARGUMENT);
	CHECK(!tex.isValid());
	CHECK(device->createTexture(texture, nullptr, 0, &tex) == RENDER_RESULT_OK);
	CHECK(tex.index() == first.index() && tex.generation() != first.generation());
	CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
	rejected(first, true);
	rejected(tex, false);
	rejected(GpuHandle(tex.index() + 1, tex.generation()), true);
	auto *context = device->immediateContext();
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, tex) == RENDER_RESULT_OK);
	CHECK(context->setTexture(0, GpuHandle(tex.index(), 0)) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK && Complete(device.get()).presented);
	CHECK(device->destroyResource(tex));
	rejected(tex, true);
	CHECK(device->createBuffer(descriptor, &value, sizeof(value), &second) == RENDER_RESULT_OK);
	CHECK(second.index() == tex.index() && second.generation() != tex.generation());
	rejected(tex, false);
	CHECK(context->beginFrame() == RENDER_RESULT_OK);
	CHECK(context->setVertexBuffer(second, 4, 0) == RENDER_RESULT_OK);
	CHECK(context->endFrame() == RENDER_RESULT_OK);
	CHECK(device->present() == RENDER_RESULT_OK && Complete(device.get()).presented);
	CHECK(RollbackThreadedRenderResource(device.get(), second) == RENDER_RESULT_OK);
	rejected(second, false);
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
		std::string read(unsigned int serial, unsigned int mode) const
		{
			for (unsigned int retry = 0; ; ++retry)
			{
				HANDLE file = CreateFileA(output.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
					nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
				if (file != INVALID_HANDLE_VALUE)
				{
					char bytes[4096];
					DWORD count = 0;
					const BOOL ok = ReadFile(file, bytes, sizeof(bytes), &count, nullptr);
					CHECK(CloseHandle(file));
					CHECK(ok && count < sizeof(bytes));
					return std::string(bytes, count);
				}
				const DWORD error = GetLastError();
				if (error == ERROR_SHARING_VIOLATION && retry < 10)
				{
					Sleep(10);
					continue;
				}
				if (mode == 0 && error == ERROR_FILE_NOT_FOUND) return {};
				fprintf(stderr, "Owner trace %s serial=%u mode=%u read error=%lu pending=%lu\n",
					output.c_str(), serial, mode, error, GetFileAttributesA(pending.c_str()));
				CHECK(false);
			}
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
		const std::string contents = trace.read(serial, mode);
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
				CHECK(trace.read(serial, mode) == contents);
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
	CHECK(!ThreadedCompletionQueueEmpty(device.get()));
	CHECK(PollThreadedRenderCompletion(device.get(), &first));
	CHECK(!ThreadedCompletionQueueEmpty(device.get()));
	CHECK(PollThreadedRenderCompletion(device.get(), &dependent));
	CHECK(ThreadedCompletionQueueEmpty(device.get()));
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

void WorldPublicationContinuesThroughOverlay()
{
	for (bool failOverlay : {false, true})
	{
		Fixture f;
		ThreadedRenderOptions options;
		options.maxFramesInFlight = 3;
		options.maxPacketCommands = 3;
		auto device = Device(f, options);
		CHECK(DrainThreadedRenderDevice(device.get()) == RENDER_RESULT_OK);
		f.events.clear();
		ReleaseGate release(f);
		f.busyDraw = true;
		f.gateEvent = DRAW_INDEXED;
		if (failOverlay)
		{
			f.returnedFailureEvent = DRAW_INDEXED;
			f.returnedFailureOccurrence = 2;
		}

		auto context = device->immediateContext();
		CHECK(context->beginFrame() == RENDER_RESULT_OK);
		const uint64_t sequence = CurrentThreadedRenderFrameSequence(device.get());
		CHECK(context->setViewport(0, 0, 640, 480, 0, 1) == RENDER_RESULT_OK);
		CHECK(context->draw(3, 0) == RENDER_RESULT_OK);
		// Starting the world suffix sends the full first packet to the owner.
		LegacyLogicalState state;
		LegacyVertexLayout layout;
		state.constants.world.values[0] = 11;
		layout.stride = 24; layout.elementCount = 1; layout.elements[0].byteOffset = 0;
		CHECK(context->setLegacyStateForLayout(state, layout, 0) == RENDER_RESULT_OK);
		CHECK(context->drawIndexed(3, 3, 0) == RENDER_RESULT_OK);
		f.waitForEvent(DRAW, 1);
		device->PublishPendingDraws(); // before walking drawable icons
		f.busyRelease.store(true);
		// Hold the world suffix with a spare slot available. A second
		// publication before any 2D draw must leave that slot free.
		f.waitForGate();
		ThreadedRenderMetrics before, after;
		CHECK(GetThreadedRenderMetrics(device.get(), &before) && before.pendingPackets == 1);
		device->PublishPendingDraws();
		f.checkGateStillHeld();
		CHECK(GetThreadedRenderMetrics(device.get(), &after) && after.pendingPackets == 1);

		state.constants.world.values[0] = 22;
		layout.stride = 16;
		CHECK(context->setLegacyStateForLayout(state, layout, 0) == RENDER_RESULT_OK);
		CHECK(context->drawIndexed(6, 9, 0) == RENDER_RESULT_OK);
		device->PublishPendingDraws(); // original post-view publication
		state.constants.world.values[0] = 99;
		layout.stride = 99;
		CHECK(context->draw(3, 1) == RENDER_RESULT_OK);
		device->PublishPendingDraws(); // no spare slot
		f.checkGateStillHeld();
		CHECK(GetThreadedRenderMetrics(device.get(), &after) && after.pendingPackets == 2);
		CHECK(after.backpressureWaits == before.backpressureWaits && !after.submittedFrames);
		CHECK(CurrentThreadedRenderFrameSequence(device.get()) == sequence);
		f.release();
		CHECK(context->endFrame() == RENDER_RESULT_OK);
		CHECK(SubmitThreadedRenderFrame(device.get(), true) == RENDER_RESULT_OK);
		const auto completion = Complete(device.get(), failOverlay ? RENDER_RESULT_UNSUPPORTED : RENDER_RESULT_OK);
		CHECK(completion.sequence == sequence && completion.presented == !failOverlay);
		CHECK(completion.outcome.hasCommandFailure() == failOverlay);
		CHECK(f.indexedExecutions.size() == 2);
		const auto &world = f.indexedExecutions[0], &overlay = f.indexedExecutions[1];
		CHECK(world.first == 3 && world.layout.stride == 24 && world.state.constants.world.values[0] == 11);
		CHECK(overlay.first == 9 && overlay.layout.stride == 16 && overlay.state.constants.world.values[0] == 22);
		std::vector<int> expected = { BEGIN, VIEWPORT, DRAW, LAYOUT, DRAW_INDEXED, LAYOUT, DRAW_INDEXED };
		if (!failOverlay) expected.push_back(DRAW);
		expected.push_back(END);
		if (!failOverlay) expected.push_back(PRESENT);
		CHECK(f.events == expected && !f.wrongThread);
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
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
		if (fixture->waitingRenderer)
		{
			++fixture->waitingProbes;
			fixture->reentrantRejected = fixture->reentrantRejected &&
				fixture->waitingRenderer->IsInitialized() &&
				!NativeW3DRecoveryTestAccess::Ready(*fixture->waitingRenderer);
		}
#endif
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
	options.ownerView = true;
	std::unique_ptr<IRenderDevice> device(CreateThreadedRenderDevice(Factory, &f, options));
	CHECK(device.get() != 0); f.proxy = device.get();
	CHECK(PostMessageW(window, WM_APP + 2, 0, 0));
	RenderDeviceParameters parameters; parameters.backend = RENDER_BACKEND_D3D11;
	CHECK(device->initialize(parameters) == RENDER_RESULT_OK);
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
	NativeW3DRenderer renderer;
	CHECK(NativeW3DRecoveryTestAccess::Attach(renderer, device.get()) == RENDER_RESULT_OK);
	f.waitingRenderer = &renderer;
#endif
	EmptyFrame(device.get());
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
	CHECK(Complete(device.get()).presented && NativeW3DRecoveryTestAccess::Ready(renderer));
#endif
	CHECK(device->resize(8, 8) == RENDER_RESULT_OK);
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
	CHECK(f.waitingProbes == 2 && NativeW3DRecoveryTestAccess::Ready(renderer));
	f.waitingRenderer = nullptr;
	CHECK(renderer.Shutdown() == RENDER_RESULT_OK);
#endif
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
		if (argc == 3 && std::strcmp(argv[1], "--instance-writer") == 0)
		{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && defined(RTS_RENDERER_HAS_D3D11) && !defined(_M_ARM64EC)
			rts::performance::SelectZeroHourDefaults();
			FacadeInstanceWriter(std::strcmp(argv[2], "defaults") == 0);
			CHECK(rts::JobSystem::instance().unregisterCurrentThread(rts::JOB_OWNER_GAME));
			return 0;
#else
			CHECK(rts::JobSystem::instance().unregisterCurrentThread(rts::JOB_OWNER_GAME));
			return 77;
#endif
		}
		if (argc == 3 && std::strcmp(argv[1], "--packet-lane") == 0)
		{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && defined(RTS_RENDERER_HAS_D3D11) && !defined(_M_ARM64EC)
			const bool defaults = std::strcmp(argv[2], "defaults") == 0;
			const bool checkTitle = defaults || std::strcmp(argv[2], "opt_out") == 0;
			const bool enabled = defaults || std::strcmp(argv[2], "1") == 0;
			if (checkTitle) CHECK(!ThreadedRenderOptions().deferSprites);
			if (std::strcmp(argv[2], "no_title") != 0) rts::performance::SelectZeroHourDefaults();
			if (checkTitle) CHECK(ThreadedRenderOptions().deferSprites == defaults);
			NativePacketLane(enabled);
			if (enabled) NativeShadowSnapshotDecoding();
			CHECK(rts::JobSystem::instance().unregisterCurrentThread(rts::JOB_OWNER_GAME));
			std::puts("Native packet lane contracts passed");
			return 0;
#else
			CHECK(rts::JobSystem::instance().unregisterCurrentThread(rts::JOB_OWNER_GAME));
			return 77;
#endif
		}
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && defined(RTS_RENDERER_HAS_D3D11)
		if (argc == 2 && std::strcmp(argv[1], "--benchmark-owner-view") == 0)
		{
			BenchmarkOwnerView();
			CHECK(rts::JobSystem::instance().unregisterCurrentThread(rts::JOB_OWNER_GAME));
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
#if defined(_WIN64)
		ImmutableShadowPacketLifetime();
#if defined(RTS_RENDERER_HAS_D3D11)
		ImmutableShadowSubmission();
#if defined(_M_X64) || defined(__x86_64__)
		ImmutableShadowPacketPairs();
		CHECK(ImmutableShadowLayoutSplits(false) == ImmutableShadowLayoutSplits(true));
#endif
#endif
#endif
		ShadowBatchOrderAndOwnership();
		InstancedAndOrdinaryStateRoute();
		OwnedInstancedDrawPoisonAndFifo();
		OwnedInstancedDrawAdmissionAndFailure();
		OwnedInstancedSingletonRejectedBeforeAdmission();
		OwnedInstancedDrawComponentFailures();
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && defined(RTS_RENDERER_HAS_D3D11)
		AttachedOwnerReadiness();
		FacadeRigidDrawPages();
#endif
		DrawCapabilitiesAfterResizeRetry();
		InstancingCapabilityReplacementBoundaries();
		RigidRangeOrderOwnershipAndBytes();
		LitRigidRangeOrderOwnershipAndBytes();
		LitRigidRangeAdmissionAndCapabilities();
		RigidRangeAdmissionAndCapabilities();
		RigidRangeOwnerFailures();
		PacketLocalIndexedState();
#if defined(_WIN64)
		PacketProfileContract();
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && defined(RTS_RENDERER_HAS_D3D11)
		FacadeInstanceWriter(false);
#endif
#endif
		PacketAppendWrites();
		ExactDrawSpans();
		for (bool meshPackets : {false, true})
		{
			PacketLocalUnalignedDraws(meshPackets);
			PacketLocalWorldOverrides(meshPackets);
			CompactIndexedDrawAdmissionAndResourceFailure(meshPackets);
		}
		PacketMeshInputs();
		CompactIndexedDrawSuccessAndBoundaries();
		CompactIndexedDrawComponentFailuresAndRecovery();
		OwnerDrawRangesDoNotWrap();
		SparseIndexedBindingsFailInOrder();
		CompactIndexedDrawTextureTail();
#if defined(RTS_RENDERER_HAS_D3D11)
		DisplayRejectionPreservesOwnerResult();
		FacadeFailureSealsPartialTarget();
#ifdef _WIN64
		NativeShadowSnapshotDecoding();
#endif
		NativeSortedInputRecords();
		NativeSortedRunSpanParity();
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		NativeDeferredSpriteTransaction();
#endif
		NativeSortedCompactIntegrationAndPartialFailure();
#endif
		SwapIntervalOwnerTransport();
		GammaOwnerTransport();
		TextureFilterCapabilitiesArePublishedFromOwner();
		DebugResourceOwnerTransport();
		OwnershipAndDeepCopy();
		SynchronousProducerRejectionsDoNotPoisonNextFrame();
		GenerationsAndResourceFailure(false);
		GenerationsAndResourceFailure(true);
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
		WorldPublicationContinuesThroughOverlay();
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
#ifdef RTS_HAS_PRESENT_CADENCE
		PresentCadenceTransport();
#endif
#ifdef _WIN32
		SentMessageOnlyLifecycleWaits();
#endif
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		ShadowPacketPinContract();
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
