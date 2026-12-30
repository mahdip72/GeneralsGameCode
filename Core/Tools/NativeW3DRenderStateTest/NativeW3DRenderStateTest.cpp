#include "Renderer/NativeW3DRenderState.h"
#include "Renderer/NativeW3DRenderer.h"

#include <cstdio>
#include <cstdlib>
#include <windows.h>

namespace rts
{
namespace render
{
namespace
{
// Binding may inspect the dynamic type of the backend. Supply both interface
// subobjects, but fail if the cleanup paths actually invoke the backend.
class SentinelBackend final : public IRenderDevice, public IRenderContext
{
	[[noreturn]] static void UnexpectedCall()
	{
		std::fprintf(stderr, "FAIL: render state cleanup called the sentinel backend\n");
		std::exit(EXIT_FAILURE);
	}

public:
	RenderBackend backend() const override { UnexpectedCall(); }
	bool isOperational() const override { UnexpectedCall(); }
	bool supportsRigidRanges() const override { UnexpectedCall(); }
	bool supportsLitRigidRanges() const override { UnexpectedCall(); }
	bool supportsRigidInstancing() const override { UnexpectedCall(); }
	bool supportsShadowBatch() const override { UnexpectedCall(); }
	bool supportsImmutableShadowBatch() const override { UnexpectedCall(); }
	RenderResult initialize(const RenderDeviceParameters &) override { UnexpectedCall(); }
	void shutdown() override { UnexpectedCall(); }
	IRenderContext *immediateContext() override { UnexpectedCall(); }
	void PublishPendingDraws() override { UnexpectedCall(); }
	ThreadedRenderDevice *threadedDevice() override { UnexpectedCall(); }
	const ThreadedRenderDevice *threadedDevice() const override { UnexpectedCall(); }
	RenderResult createBuffer(const BufferDescriptor &, const void *, size_t,
		GpuHandle *) override { UnexpectedCall(); }
	RenderResult createTexture(const TextureDescriptor &, const TextureSubresourceData *,
		unsigned int, GpuHandle *) override { UnexpectedCall(); }
	RenderResult updateBufferResource(GpuHandle, const void *, size_t, size_t,
		RenderBufferUpdateMode) override { UnexpectedCall(); }
	RenderResult refreshTexture(GpuHandle, const TextureDescriptor &,
		const TextureSubresourceData *, unsigned int) override { UnexpectedCall(); }
	RenderResult copyActiveColorTargetToTexture(GpuHandle) override { UnexpectedCall(); }
	bool destroyResource(GpuHandle) override { UnexpectedCall(); }
	RenderResult recoverDevice() override { UnexpectedCall(); }
	RenderResult resize(unsigned int, unsigned int) override { UnexpectedCall(); }
	RenderResult resizeWithRecovery(unsigned int, unsigned int, bool *) override { UnexpectedCall(); }
	RenderResult present() override { UnexpectedCall(); }
	RenderResult setSwapInterval(unsigned int) override { UnexpectedCall(); }
	RenderResult getSwapInterval(unsigned int *) const override { UnexpectedCall(); }
	RenderResult setGamma(float, float, float, bool, bool) override { UnexpectedCall(); }
	RenderResult getGamma(float *, float *, float *, bool *, bool *) const override
		{ UnexpectedCall(); }
	RenderResult getBackBufferInfo(RenderBackBufferInfo *) const override { UnexpectedCall(); }
	RenderResult getTextureFilterCapabilities(RenderTextureFilterCapabilities *) const override
		{ UnexpectedCall(); }
	RenderResult captureBackBuffer(void *, size_t, size_t, RenderFormat *) override
		{ UnexpectedCall(); }
	RenderResult getDebugValidationErrorCount(unsigned int *) const override { UnexpectedCall(); }
	RenderResult configureResourceFaultInjection(RenderResourceFaultPoint, unsigned int,
		RenderResult) override { UnexpectedCall(); }
	RenderResult getDebugResourceStatistics(RenderResourceStatistics *) const override
		{ UnexpectedCall(); }
	RenderResult getDebugTextureBinding(GpuHandle, unsigned int, bool *) const override
		{ UnexpectedCall(); }
	RenderResult reportDebugLiveObjects() override { UnexpectedCall(); }

	RenderResult beginFrame() override { UnexpectedCall(); }
	RenderResult updateBuffer(GpuHandle, const void *, size_t, size_t,
		RenderBufferUpdateMode) override { UnexpectedCall(); }
	RenderResult clear(const RenderFloat4 &, float, unsigned int) override { UnexpectedCall(); }
	RenderResult clearTargets(unsigned int, const RenderFloat4 &, float, unsigned int) override
		{ UnexpectedCall(); }
	RenderResult setRenderTargets(const RenderTargetBinding &) override { UnexpectedCall(); }
	RenderResult setRenderTargets(GpuHandle, GpuHandle) override { UnexpectedCall(); }
	RenderResult setViewport(float, float, float, float, float, float) override { UnexpectedCall(); }
	RenderResult setLegacyState(const LegacyLogicalState &, LegacyVertexFormat, unsigned int) override
		{ UnexpectedCall(); }
	RenderResult setLegacyStateForLayout(const LegacyLogicalState &, const LegacyVertexLayout &,
		unsigned int) override { UnexpectedCall(); }
	RenderResult setLegacyStateForInstancedDraw(const LegacyLogicalState &, const LegacyVertexLayout &,
		unsigned int) override { UnexpectedCall(); }
	RenderResult setVertexBuffer(GpuHandle, unsigned int, unsigned int) override { UnexpectedCall(); }
	RenderResult setIndexBuffer(GpuHandle, RenderFormat, unsigned int) override { UnexpectedCall(); }
	RenderResult setTexture(unsigned int, GpuHandle) override { UnexpectedCall(); }
	RenderResult setPrimitiveTopology(RenderPrimitiveTopology) override { UnexpectedCall(); }
	RenderResult draw(unsigned int, unsigned int) override { UnexpectedCall(); }
	RenderResult drawIndexed(unsigned int, unsigned int, int) override { UnexpectedCall(); }
	RenderResult drawIndexedInstanced(unsigned int, unsigned int, int, const RenderMatrix4 *,
		unsigned int) override { UnexpectedCall(); }
	RenderResult drawRigidRanges(const RenderMatrix4 *, const RenderRigidRange *,
		unsigned int) override { UnexpectedCall(); }
	RenderResult drawLitRigidRanges(const RenderMatrix4 *, const RenderRigidRange *, unsigned int,
		const RenderRigidLightRun *, unsigned int) override { UnexpectedCall(); }
	RenderResult drawShadowBatch(const RenderShadowVolume *, unsigned int) override
		{ UnexpectedCall(); }
	RenderResult drawImmutableShadowBatch(const ImmutableShadowDraw *, unsigned int) override
		{ UnexpectedCall(); }
	RenderResult endFrame() override { UnexpectedCall(); }
};
}

class NativeW3DRecoveryTestAccess
{
public:
	static RenderResult AttachSentinelBackend(NativeW3DRenderState *state,
		SentinelBackend &backend)
	{
		return state->AttachBackend(&backend, &backend);
	}

	static RenderResult DrainFailedRecoveryCleanup(
		NativeW3DRenderState *state, unsigned int *drained)
	{
		return NativeW3DRenderer::DrainFailedRecoveryCleanup(state, drained);
	}

	static bool IsBackendDetached(const NativeW3DRenderState *state)
	{
		return state->Device() == 0 && state->Context() == 0;
	}
	static bool HasState(const NativeW3DRenderState *state, unsigned int generation,
		unsigned int backendEpoch, unsigned int bufferEpoch, bool attached)
	{
		return state->Generation() == generation && state->BackendEpoch() == backendEpoch &&
			state->BufferEpoch() == bufferEpoch && (state->Device() != 0) == attached &&
			(state->Context() != 0) == attached;
	}
	static bool IsOperational(const NativeW3DRenderState *state)
	{
		return state->IsOperational();
	}
	static RenderResult DetachSentinelBackend(NativeW3DRenderState *state)
	{
		return state->DetachBackend();
	}
};
}
}

namespace
{
int Check(bool condition, const char *message)
{
	if (condition)
	{
		return 0;
	}
	std::fprintf(stderr, "FAIL: %s\n", message);
	return 1;
}

struct ReleaseStats
{
	ReleaseStats() : commandCount(0), releaseCount(0) {}
	int commandCount;
	int releaseCount;
};

void RunCommand(void *context)
{
	++static_cast<ReleaseStats *>(context)->commandCount;
}

void ReleaseCommand(void *context)
{
	++static_cast<ReleaseStats *>(context)->releaseCount;
}

struct RecoveryCleanupStats
{
	RecoveryCleanupStats() : state(0), commandCount(0), releaseCount(0),
		observedDetached(false) {}
	rts::render::NativeW3DRenderState *state;
	int commandCount;
	int releaseCount;
	bool observedDetached;
};

void ObserveRecoveryCleanup(void *context)
{
	RecoveryCleanupStats *stats = static_cast<RecoveryCleanupStats *>(context);
	++stats->commandCount;
	stats->observedDetached =
		rts::render::NativeW3DRecoveryTestAccess::IsBackendDetached(stats->state);
}

void ReleaseRecoveryCleanup(void *context)
{
	++static_cast<RecoveryCleanupStats *>(context)->releaseCount;
}

struct WrongOwnerRequest
{
	rts::render::NativeW3DRenderState *state;
	rts::render::RenderResult drainResult;
	rts::render::NativeW3DOwnerToken *producerToken;
	rts::render::RenderResult enqueueResult;
	unsigned int drained;
	bool operational;
	bool isolated;
};

DWORD WINAPI DrainFromWrongOwner(void *parameter)
{
	WrongOwnerRequest *request = static_cast<WrongOwnerRequest *>(parameter);
	request->drained = 0;
	// A foreign producer can own an independent queue. Its affinity must
	// never grant access to this state or its generations.
	rts::render::NativeW3DOwnerQueue localQueue(1);
	request->isolated = localQueue.BindOwner() == rts::render::RENDER_RESULT_OK &&
		localQueue.IsOwnerAccepting() && !request->state->IsOwnerThread() &&
		rts::render::NativeW3DRecoveryTestAccess::HasState(request->state, 0, 0, 0, false) &&
		localQueue.Close() == rts::render::RENDER_RESULT_OK &&
		localQueue.IsOwnerThread() && !localQueue.IsOwnerAccepting() &&
		!request->state->IsOwnerThread();
	request->operational =
		rts::render::NativeW3DRecoveryTestAccess::IsOperational(request->state);
	request->drainResult = request->state->DrainCleanup(0, &request->drained);
	request->enqueueResult = request->state->EnqueueCleanup(RunCommand,
		request->producerToken);
	return 0;
}
}

int main()
{
	int result = 0;
	rts::render::SentinelBackend backend;
	rts::render::NativeW3DRenderState *state =
		rts::render::NativeW3DRenderState::Create(2);
	result |= Check(state != 0, "render state can be allocated");
	if (state == 0)
	{
		return result == 0 ? 1 : result;
	}
	result |= Check(state->BindOwner() == rts::render::RENDER_RESULT_OK &&
		state->IsOwnerThread() && state->IsAcceptingCleanup(),
		"render state binds one cleanup owner before accepting producer work");
	result |= Check(rts::render::NativeW3DRecoveryTestAccess::AttachSentinelBackend(state, backend) ==
		rts::render::RENDER_RESULT_OK &&
		rts::render::NativeW3DRecoveryTestAccess::IsOperational(state),
		"attached state admits its owner without calling the backend");

	ReleaseStats stats;
	rts::render::NativeW3DOwnerToken *token =
		rts::render::NativeW3DOwnerToken::Create(&stats, ReleaseCommand);
	result |= Check(token != 0, "cleanup payload receives an opaque lifetime token");
	if (token != 0)
	{
		result |= Check(state->EnqueueCleanup(RunCommand, token) ==
			rts::render::RENDER_RESULT_OK,
			"render state accepts cleanup while operational");
		token->Release();
	}

	ReleaseStats producerStats;
	rts::render::NativeW3DOwnerToken *producerToken =
		rts::render::NativeW3DOwnerToken::Create(&producerStats, ReleaseCommand);
	result |= Check(producerToken != 0, "foreign CPU producer receives a retained cleanup token");
	WrongOwnerRequest wrongOwner;
	wrongOwner.state = state;
	wrongOwner.drainResult = rts::render::RENDER_RESULT_OK;
	wrongOwner.drained = 0;
	wrongOwner.operational = true;
	wrongOwner.isolated = false;
	wrongOwner.producerToken = producerToken;
	wrongOwner.enqueueResult = rts::render::RENDER_RESULT_FAILED;
	HANDLE thread = CreateThread(0, 0, DrainFromWrongOwner, &wrongOwner, 0, 0);
	result |= Check(thread != 0, "wrong-owner cleanup request starts");
	if (thread != 0)
	{
		WaitForSingleObject(thread, INFINITE);
		CloseHandle(thread);
		result |= Check(wrongOwner.isolated &&
			rts::render::NativeW3DRecoveryTestAccess::HasState(state, 1, 2, 2, true),
			"foreign owner sees no backend or epochs and cannot disturb the original owner");
		result |= Check(wrongOwner.drainResult == rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			wrongOwner.drained == 0 && !wrongOwner.operational,
			"only the state owner may drain backend cleanup");
		result |= Check(wrongOwner.enqueueResult == rts::render::RENDER_RESULT_OK &&
			state->IsAcceptingCleanup() &&
			rts::render::NativeW3DRecoveryTestAccess::IsOperational(state) &&
			state->PendingCleanup() == 2 && producerStats.commandCount == 0 &&
			producerStats.releaseCount == 0,
			"joined foreign producer leaves retained cleanup pending while owner admission stays open");
	}
	if (producerToken != 0)
	{
		producerToken->Release();
		result |= Check(producerStats.releaseCount == 0,
			"accepted foreign cleanup retains its token after the producer reference is released");
	}

	unsigned int drained = 0;
	result |= Check(state->BeginShutdown() == rts::render::RENDER_RESULT_OK &&
		!state->IsAcceptingCleanup() &&
		!rts::render::NativeW3DRecoveryTestAccess::IsOperational(state) &&
		!rts::render::NativeW3DRecoveryTestAccess::IsBackendDetached(state) &&
		rts::render::NativeW3DRecoveryTestAccess::HasState(state, 1, 2, 2, true),
		"shutdown closes cleanup admission before backend destruction");
	result |= Check(state->DrainCleanup(0, &drained) == rts::render::RENDER_RESULT_OK &&
		drained == 2 && stats.commandCount == 1 && stats.releaseCount == 1 &&
		producerStats.commandCount == 1 && producerStats.releaseCount == 1,
		"owner drains accepted cleanup after shutdown admission closes");
	result |= Check(state->DrainCleanup(0, &drained) == rts::render::RENDER_RESULT_OK &&
		drained == 0 && producerStats.commandCount == 1 && producerStats.releaseCount == 1,
		"foreign cleanup executes and releases exactly once on the owner");
	rts::render::NativeW3DOwnerToken *lateToken =
		rts::render::NativeW3DOwnerToken::Create(&stats, ReleaseCommand);
	result |= Check(lateToken != 0, "late cleanup payload can be allocated");
	if (lateToken != 0)
	{
		result |= Check(state->EnqueueCleanup(RunCommand, lateToken) ==
			rts::render::RENDER_RESULT_INVALID_ARGUMENT,
			"a closed state rejects late cleanup without touching backend lifetime");
		lateToken->Release();
	}
	result |= Check(rts::render::NativeW3DRecoveryTestAccess::DetachSentinelBackend(state) ==
		rts::render::RENDER_RESULT_OK &&
		rts::render::NativeW3DRecoveryTestAccess::IsBackendDetached(state) &&
		!rts::render::NativeW3DRecoveryTestAccess::IsOperational(state) &&
		rts::render::NativeW3DRecoveryTestAccess::HasState(state, 2, 3, 3, false),
		"closed state detaches its backend after accepted cleanup has drained");
	state->Release();

	rts::render::NativeW3DRenderState *recoveryState =
		rts::render::NativeW3DRenderState::Create(2);
	result |= Check(recoveryState != 0,
		"failed-recovery fixture can allocate render state");
	if (recoveryState != 0)
	{
		result |= Check(recoveryState->BindOwner() ==
			rts::render::RENDER_RESULT_OK &&
			rts::render::NativeW3DRecoveryTestAccess::AttachSentinelBackend(
				recoveryState, backend) == rts::render::RENDER_RESULT_OK,
			"failed-recovery fixture attaches an opaque backend");
		RecoveryCleanupStats recoveryStats;
		recoveryStats.state = recoveryState;
		rts::render::NativeW3DOwnerToken *recoveryToken =
			rts::render::NativeW3DOwnerToken::Create(&recoveryStats,
				ReleaseRecoveryCleanup);
		result |= Check(recoveryToken != 0,
			"failed-recovery fixture allocates a cleanup token");
		if (recoveryToken != 0)
		{
			result |= Check(recoveryState->EnqueueCleanup(
				ObserveRecoveryCleanup, recoveryToken) ==
				rts::render::RENDER_RESULT_OK,
				"failed recovery accepts cleanup before admission closes");
			recoveryToken->Release();
		}
		unsigned int recoveryDrained = 0;
		result |= Check(
			rts::render::NativeW3DRecoveryTestAccess::DrainFailedRecoveryCleanup(
				recoveryState, &recoveryDrained) ==
				rts::render::RENDER_RESULT_OK &&
			recoveryDrained == 1 && recoveryStats.commandCount == 1 &&
			recoveryStats.releaseCount == 1 && recoveryStats.observedDetached &&
			rts::render::NativeW3DRecoveryTestAccess::IsBackendDetached(
				recoveryState) && !recoveryState->IsAcceptingCleanup(),
			"failed recovery detaches the backend before draining accepted cleanup");
		recoveryState->Release();
	}
	return result;
}
