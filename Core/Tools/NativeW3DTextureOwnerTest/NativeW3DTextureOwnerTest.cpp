#include "Utility/CppMacros.h"
#include "nativew3dtextureowner.h"
#include "nativew3d2.h"
#include "Renderer/NativeW3DRenderer.h"
#include "Renderer/NativeW3DRenderState.h"
#include "Renderer/RenderGameClientNative.h"
#include "nativew3dsorting.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

namespace rts
{
namespace render
{
class NativeW3DRecoveryTestAccess
{
public:
#ifdef _WIN64
	static unsigned long long ParticleAppends(const NativeW3D2 &owner)
	{
		return owner.m_nativeSortingRenderer.ParticleAppends();
	}
#endif
	static RenderResult AttachOwnedBackend(NativeW3DRenderer *renderer,
		IRenderDevice *device)
	{
		if (renderer == 0 || device == 0 || renderer->m_state != 0)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		NativeW3DRenderState *state = NativeW3DRenderState::Create(8);
		if (state == 0)
		{
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		RenderResult result = state->BindOwner();
		if (result == RENDER_RESULT_OK)
		{
			result = state->AttachBackend(device, device->immediateContext());
		}
		if (result != RENDER_RESULT_OK)
		{
			state->Release();
			return result;
		}
		renderer->m_state = state;
		renderer->m_frameOpen = false;
		renderer->m_ownsBackend = true;
		renderer->m_borrowedMode = false;
		return RENDER_RESULT_OK;
	}

	static NativeW3DRenderState *RetainState(NativeW3DRenderer *renderer)
	{
		NativeW3DRenderState *state = renderer == 0 ? 0 : renderer->m_state;
		if (state != 0)
		{
			state->AddRef();
		}
		return state;
	}
};
}
}

namespace
{
using namespace rts::render;

int Check(bool condition, const char *message)
{
	if (!condition)
	{
		std::fprintf(stderr, "FAILED: %s\n", message);
		return 1;
	}
	return 0;
}

bool EqualTextureDescriptors(const TextureDescriptor &left,
	const TextureDescriptor &right)
{
	return left.width == right.width && left.height == right.height &&
		left.mipCount == right.mipCount &&
		left.arrayCount == right.arrayCount &&
		left.dimension == right.dimension && left.format == right.format &&
		left.binding == right.binding && left.usage == right.usage;
}

class FakeRenderContext : public IRenderContext
{
public:
	RenderResult beginFrame() override { return RENDER_RESULT_OK; }
	RenderResult updateBuffer(GpuHandle, const void *, size_t, size_t,
		RenderBufferUpdateMode) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult clear(const RenderFloat4 &, float, unsigned int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult clearTargets(unsigned int, const RenderFloat4 &, float,
		unsigned int) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setRenderTargets(const RenderTargetBinding &) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setRenderTargets(GpuHandle, GpuHandle) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setViewport(float, float, float, float, float, float) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setLegacyState(const LegacyLogicalState &,
		LegacyVertexFormat, unsigned int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setLegacyStateForLayout(const LegacyLogicalState &,
		const LegacyVertexLayout &, unsigned int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setVertexBuffer(GpuHandle, unsigned int, unsigned int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setIndexBuffer(GpuHandle, RenderFormat, unsigned int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setTexture(unsigned int, GpuHandle) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult setPrimitiveTopology(RenderPrimitiveTopology) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult draw(unsigned int, unsigned int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult drawIndexed(unsigned int, unsigned int, int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult endFrame() override { return RENDER_RESULT_OK; }
};

class FakeRenderDevice : public IRenderDevice
{
public:
	struct Texture
	{
		Texture() : live(false), handle(), descriptor() {}
		bool live;
		GpuHandle handle;
		TextureDescriptor descriptor;
	};

	FakeRenderDevice() : m_allocator(64), m_operational(true),
		m_failCreate(false), m_failRefresh(false), m_failDestroy(false),
		m_failRecovery(false), m_createCount(0), m_refreshCount(0), m_copyCount(0),
		m_destroyCount(0), m_recoveryCount(0), m_textures(64)
	{
	}

	RenderBackend backend() const override { return RENDER_BACKEND_D3D11; }
	bool isOperational() const override { return m_operational; }
	RenderResult initialize(const RenderDeviceParameters &) override
		{ return RENDER_RESULT_INVALID_ARGUMENT; }
	void shutdown() override { m_operational = false; }
	IRenderContext *immediateContext() override { return &m_context; }
	RenderResult createBuffer(const BufferDescriptor &, const void *, size_t,
		GpuHandle *) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult createTexture(const TextureDescriptor &descriptor,
		const TextureSubresourceData *, unsigned int, GpuHandle *texture) override
	{
		if (texture == 0)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		*texture = GpuHandle();
		if (m_failCreate)
		{
			return RENDER_RESULT_FAILED;
		}
		if (!m_operational)
		{
			return RENDER_RESULT_DEVICE_REMOVED;
		}
		const GpuHandle created = m_allocator.allocate();
		if (!created.isValid() || created.index() >= m_textures.size())
		{
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		Texture &slot = m_textures[created.index()];
		slot.live = true;
		slot.handle = created;
		slot.descriptor = descriptor;
		*texture = created;
		++m_createCount;
		return RENDER_RESULT_OK;
	}
	RenderResult refreshTexture(GpuHandle texture,
		const TextureDescriptor &descriptor, const TextureSubresourceData *,
		unsigned int) override
	{
		++m_refreshCount;
		if (m_failRefresh)
		{
			return RENDER_RESULT_FAILED;
		}
		Texture *slot = Find(texture);
		if (slot == 0 || !EqualTextureDescriptors(slot->descriptor, descriptor))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		return RENDER_RESULT_OK;
	}
	RenderResult copyActiveColorTargetToTexture(GpuHandle texture) override
	{
		++m_copyCount;
		if (Find(texture) == 0)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		return RENDER_RESULT_OK;
	}
	bool destroyResource(GpuHandle resource) override
	{
		if (m_failDestroy)
		{
			return false;
		}
		Texture *slot = Find(resource);
		if (slot == 0 || !m_allocator.release(resource))
		{
			return false;
		}
		slot->live = false;
		++m_destroyCount;
		return true;
	}
	RenderResult recoverDevice() override
	{
		if (m_failRecovery)
		{
			m_operational = false;
			return RENDER_RESULT_DEVICE_REMOVED;
		}
		m_operational = true;
		++m_recoveryCount;
		return RENDER_RESULT_OK;
	}
	RenderResult resize(unsigned int, unsigned int) override
		{ return RENDER_RESULT_OK; }
	RenderResult present() override { return RENDER_RESULT_OK; }
	RenderResult getBackBufferInfo(RenderBackBufferInfo *) const override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult captureBackBuffer(void *, size_t, size_t,
		RenderFormat *) override { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult getDebugValidationErrorCount(unsigned int *count) const override
	{
		if (count == 0)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		*count = 0;
		return RENDER_RESULT_OK;
	}
	RenderResult reportDebugLiveObjects() override { return RENDER_RESULT_OK; }

	void FailCreate(bool fail) { m_failCreate = fail; }
	void FailRefresh(bool fail) { m_failRefresh = fail; }
	void FailDestroy(bool fail) { m_failDestroy = fail; }
	void FailRecovery(bool fail) { m_failRecovery = fail; }
	unsigned int CreateCount() const { return m_createCount; }
	unsigned int RefreshCount() const { return m_refreshCount; }
	unsigned int CopyCount() const { return m_copyCount; }
	unsigned int DestroyCount() const { return m_destroyCount; }
	unsigned int RecoveryCount() const { return m_recoveryCount; }
	unsigned int LiveCount() const { return m_allocator.liveCount(); }

private:
	Texture *Find(GpuHandle handle)
	{
		if (!handle.isValid() || handle.index() >= m_textures.size())
		{
			return 0;
		}
		Texture &slot = m_textures[handle.index()];
		return slot.live && slot.handle == handle ? &slot : 0;
	}

	GpuHandleAllocator m_allocator;
	FakeRenderContext m_context;
	bool m_operational;
	bool m_failCreate;
	bool m_failRefresh;
	bool m_failDestroy;
	bool m_failRecovery;
	unsigned int m_createCount;
	unsigned int m_refreshCount;
	unsigned int m_copyCount;
	unsigned int m_destroyCount;
	unsigned int m_recoveryCount;
	std::vector<Texture> m_textures;
};

TextureDescriptor MakeCpuDescriptor()
{
	TextureDescriptor descriptor;
	descriptor.width = 4;
	descriptor.height = 4;
	descriptor.mipCount = 2;
	descriptor.arrayCount = 1;
	descriptor.dimension = RENDER_TEXTURE_2D;
	descriptor.format = RENDER_FORMAT_R8G8B8A8_UNORM;
	descriptor.binding = RENDER_TEXTURE_SHADER_RESOURCE;
	descriptor.usage = RENDER_USAGE_DEFAULT;
	return descriptor;
}

TextureDescriptor MakeGpuDescriptor()
{
	TextureDescriptor descriptor;
	descriptor.width = 4;
	descriptor.height = 4;
	descriptor.mipCount = 1;
	descriptor.arrayCount = 1;
	descriptor.dimension = RENDER_TEXTURE_2D;
	descriptor.format = RENDER_FORMAT_R8G8B8A8_UNORM;
	descriptor.binding = RENDER_TEXTURE_SHADER_RESOURCE |
		RENDER_TEXTURE_RENDER_TARGET;
	descriptor.usage = RENDER_USAGE_DEFAULT;
	return descriptor;
}

void MakeCpuData(unsigned char *topBytes, unsigned char *lowerBytes,
	TextureSubresourceData *data)
{
	data[0].data = topBytes;
	data[0].rowPitch = 16;
	data[0].slicePitch = 64;
	data[1].data = lowerBytes;
	data[1].rowPitch = 8;
	data[1].slicePitch = 16;
}

bool HasNoLiveResources(const RenderResourceStatistics &statistics)
{
	return statistics.liveHandles == 0 && statistics.bufferCount == 0 &&
		statistics.textureCount == 0 && statistics.nativeResourceCount == 0 &&
		statistics.shaderResourceViewCount == 0 &&
		statistics.renderTargetViewCount == 0 &&
		statistics.depthStencilViewCount == 0 &&
		statistics.recoveryShadowBytes == 0;
}
}

int TestNeutralTextureOwnership()
{
	using namespace rts::render;
	int result = 0;
	unsigned char topBytes[64] = { 0 };
	unsigned char lowerBytes[16] = { 0 };
	TextureSubresourceData cpuData[2];
	MakeCpuData(topBytes, lowerBytes, cpuData);
	const TextureDescriptor cpuDescriptor = MakeCpuDescriptor();
	const TextureDescriptor gpuDescriptor = MakeGpuDescriptor();

	NativeW3DTextureOwner unboundOwner;
	NativeW3DTextureCandidate unboundCandidate;
	result |= Check(unboundOwner.CreateCandidate(cpuDescriptor, cpuData, 2,
		&unboundCandidate) == RENDER_RESULT_INVALID_ARGUMENT &&
		!unboundCandidate.IsValid(),
		"candidate creation fails closed before registry binding");
	result |= Check(BindNativeW3DTextureResources(0) ==
		RENDER_RESULT_INVALID_ARGUMENT,
		"the texture boundary rejects a null resource registry");

	FakeRenderDevice device;
	NativeW3DResourceHost host(32);
	NativeW3DResources resources(64);
	NativeW3DResources differentResources(2);
	result |= Check(host.Attach(&device, device.immediateContext()) ==
		RENDER_RESULT_OK && resources.BindHost(&host) == RENDER_RESULT_OK &&
		BindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK &&
		BindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK &&
		BindNativeW3DTextureResources(&differentResources) ==
			RENDER_RESULT_INVALID_ARGUMENT,
		"binding is idempotent only for the exact active registry");

	const unsigned int abandonedDestroys = device.DestroyCount();
	{
		NativeW3DTextureCandidate abandoned;
		result |= Check(unboundOwner.CreateCandidate(cpuDescriptor, cpuData, 2,
			&abandoned) == RENDER_RESULT_OK && abandoned.IsValid() &&
			resources.IsValid(abandoned.Handle()) &&
			!resources.DestroyTexture(abandoned.Handle()) &&
			!resources.Destroy(abandoned.Handle().resource) &&
			!resources.RetireTexture(abandoned.Handle()) &&
			abandoned.IsValid() && resources.IsValid(abandoned.Handle()),
			"raw destruction cannot bypass an owned candidate cleanup token");
	}
	result |= Check(device.DestroyCount() == abandonedDestroys + 1 &&
		device.LiveCount() == 0,
		"an abandoned owned candidate destroys its resource exactly once");

	const unsigned int rawPublishedDestroys = device.DestroyCount();
	NativeW3DTextureHandle rawPublishedHandle;
	{
		NativeW3DTextureOwner rawPublishedOwner;
		NativeW3DTextureCandidate rawPublishedCandidate;
		result |= Check(rawPublishedOwner.CreateCandidate(cpuDescriptor, cpuData,
			2, &rawPublishedCandidate) == RENDER_RESULT_OK &&
			rawPublishedOwner.PublishCandidate(&rawPublishedCandidate, 0) ==
				RENDER_RESULT_OK &&
			rawPublishedOwner.AcquireForSampling(&rawPublishedHandle) ==
				RENDER_RESULT_OK &&
			!resources.DestroyTexture(rawPublishedHandle) &&
			!resources.Destroy(rawPublishedHandle.resource) &&
			!resources.RetireTexture(rawPublishedHandle) &&
			rawPublishedOwner.PublicationGeneration() == 1 &&
			resources.IsValid(rawPublishedHandle),
			"raw destruction cannot bypass a published cleanup token");
	}
	result |= Check(device.DestroyCount() == rawPublishedDestroys + 1 &&
		!resources.IsValid(rawPublishedHandle) && device.LiveCount() == 0,
		"the published token remains intact for its owner destructor and later shutdown");

	NativeW3DTextureOwner owner;
	NativeW3DTextureCandidate first;
	result |= Check(owner.CreateCandidate(cpuDescriptor, cpuData, 2, &first) ==
		RENDER_RESULT_OK && first.IsValid() &&
		owner.PublishCandidate(&first, 0) == RENDER_RESULT_OK &&
		!first.IsValid() && owner.PublicationGeneration() == 1,
		"the first candidate is atomically consumed at publication generation one");
	NativeW3DTextureHandle firstHandle;
	result |= Check(owner.AcquireForSampling(&firstHandle) == RENDER_RESULT_OK &&
		firstHandle.isValid(),
		"CPU-authoritative content acquires its exact typed sampling handle");
	const unsigned int steadyStateCreates = device.CreateCount();
	const unsigned int steadyStateDestroys = device.DestroyCount();
	const unsigned int steadyStateRefreshes = device.RefreshCount();
	std::fill(&topBytes[0], &topBytes[sizeof(topBytes)],
		static_cast<unsigned char>(0x2a));
	std::fill(&lowerBytes[0], &lowerBytes[sizeof(lowerBytes)],
		static_cast<unsigned char>(0x35));
	NativeW3DTextureHandle refreshedHandle;
	result |= Check(owner.RefreshCpuContent(cpuDescriptor, cpuData, 2) ==
		RENDER_RESULT_OK &&
		owner.AcquireForSampling(&refreshedHandle) == RENDER_RESULT_OK &&
		refreshedHandle.resource == firstHandle.resource &&
		refreshedHandle.attachmentGeneration ==
			firstHandle.attachmentGeneration &&
		device.CreateCount() == steadyStateCreates &&
		device.DestroyCount() == steadyStateDestroys &&
		device.RefreshCount() == steadyStateRefreshes + 1,
		"steady-state CPU refresh updates the existing native resource in place");
	std::fill(&topBytes[0], &topBytes[sizeof(topBytes)],
		static_cast<unsigned char>(0x4c));
	result |= Check(owner.RefreshCpuContent(cpuDescriptor, cpuData, 2) ==
		RENDER_RESULT_OK && device.CreateCount() == steadyStateCreates &&
		device.DestroyCount() == steadyStateDestroys &&
		device.RefreshCount() == steadyStateRefreshes + 2,
		"repeated CPU refresh does not allocate or retire a native resource");
	const unsigned int generationBeforeRawPublicationDestroy =
		owner.PublicationGeneration();
	result |= Check(!resources.DestroyTexture(firstHandle) &&
		!resources.Destroy(firstHandle.resource) &&
		!resources.RetireTexture(firstHandle) &&
		resources.IsValid(firstHandle) &&
		owner.PublicationGeneration() ==
			generationBeforeRawPublicationDestroy,
		"raw destruction cannot orphan a published owner cleanup token");

	const unsigned int foreignThreadDestroys = device.DestroyCount();
	{
		NativeW3DTextureCandidate foreignReplacement;
		NativeW3DTextureCandidate foreignCreated;
		NativeW3DTextureCandidate foreignBorrowed;
		result |= Check(owner.CreateCandidate(cpuDescriptor, cpuData, 2,
			&foreignReplacement) == RENDER_RESULT_OK,
			"the foreign-thread fixture prepares one owner-thread candidate");
		const NativeW3DTextureHandle foreignReplacementHandle =
			foreignReplacement.Handle();
		RenderResult foreignCreateResult = RENDER_RESULT_OK;
		RenderResult foreignBorrowResult = RENDER_RESULT_OK;
		RenderResult foreignPublishResult = RENDER_RESULT_OK;
		RenderResult foreignResetResult = RENDER_RESULT_OK;
		RenderResult foreignUnbindResult = RENDER_RESULT_OK;
		bool foreignRetireResult = true;
		bool foreignDestroyResult = true;
		std::thread foreignThread([&]() {
			foreignCreateResult = owner.CreateCandidate(cpuDescriptor, cpuData,
				2, &foreignCreated);
			foreignBorrowResult = owner.BorrowCandidate(firstHandle,
				cpuDescriptor, &foreignBorrowed);
			foreignRetireResult = resources.RetireTexture(firstHandle);
			foreignDestroyResult = resources.DestroyTexture(firstHandle);
			foreignPublishResult = owner.PublishCandidate(&foreignReplacement,
				owner.PublicationGeneration());
			foreignResetResult = owner.Reset();
			foreignUnbindResult =
				UnbindNativeW3DTextureResources(&resources);
		});
		foreignThread.join();

		NativeW3DTextureDescription firstDescription;
		NativeW3DTextureHandle stillPublished = firstHandle;
		result |= Check(foreignCreateResult == RENDER_RESULT_INVALID_ARGUMENT &&
			foreignBorrowResult == RENDER_RESULT_INVALID_ARGUMENT &&
			foreignPublishResult == RENDER_RESULT_INVALID_ARGUMENT &&
			foreignResetResult == RENDER_RESULT_INVALID_ARGUMENT &&
			foreignUnbindResult == RENDER_RESULT_INVALID_ARGUMENT &&
			!foreignRetireResult && !foreignDestroyResult &&
			!foreignCreated.IsValid() && !foreignBorrowed.IsValid() &&
			foreignReplacement.IsValid() &&
			resources.IsValid(foreignReplacementHandle) &&
			owner.PublicationGeneration() == 1 &&
			owner.AcquireForSampling(&stillPublished) == RENDER_RESULT_OK &&
			stillPublished.resource == firstHandle.resource &&
			resources.DescribeTexture(firstHandle.resource,
				&firstDescription) == RENDER_RESULT_OK &&
			firstDescription.authority == NATIVE_W3D_CONTENT_CPU &&
			device.DestroyCount() == foreignThreadDestroys,
			"foreign mutations preserve candidate, publication, authority, and slots");
	}
	result |= Check(device.DestroyCount() == foreignThreadDestroys + 1 &&
		device.LiveCount() == 1,
		"the retained foreign publication candidate abandons once on the owner");

	NativeW3DTextureCandidate *foreignAbandoned =
		new NativeW3DTextureCandidate();
	result |= Check(owner.CreateCandidate(cpuDescriptor, cpuData, 2,
		foreignAbandoned) == RENDER_RESULT_OK,
		"the foreign-abandon fixture creates an owned candidate on the owner");
	const NativeW3DTextureHandle foreignAbandonedHandle =
		foreignAbandoned->Handle();
	const unsigned int beforeForeignAbandon = device.DestroyCount();
	std::thread foreignDestructor([&]() { delete foreignAbandoned; });
	foreignDestructor.join();
	unsigned int foreignAbandonDrained = 0;
	result |= Check(device.DestroyCount() == beforeForeignAbandon &&
		resources.IsValid(foreignAbandonedHandle) &&
		host.PendingCleanup() == 1 &&
		resources.Shutdown() == RENDER_RESULT_FAILED &&
		resources.IsValid(foreignAbandonedHandle) &&
		host.DrainCleanup(0, &foreignAbandonDrained) == RENDER_RESULT_OK &&
		foreignAbandonDrained == 1 && host.PendingCleanup() == 0 &&
		!resources.IsValid(foreignAbandonedHandle) &&
		device.DestroyCount() == beforeForeignAbandon + 1,
		"a foreign candidate destructor transfers its sole token and blocks premature teardown");

	NativeW3DTextureOwner *foreignOwnedOwner = new NativeW3DTextureOwner();
	NativeW3DTextureCandidate foreignOwnedPublication;
	result |= Check(foreignOwnedOwner->CreateCandidate(cpuDescriptor, cpuData,
		2, &foreignOwnedPublication) == RENDER_RESULT_OK &&
		foreignOwnedOwner->PublishCandidate(&foreignOwnedPublication, 0) ==
			RENDER_RESULT_OK &&
		foreignOwnedOwner->PublicationGeneration() == 1,
		"the foreign owner-destructor fixture publishes one owned token");
	NativeW3DTextureHandle foreignOwnedHandle;
	result |= Check(foreignOwnedOwner->AcquireForSampling(
		&foreignOwnedHandle) == RENDER_RESULT_OK,
		"the foreign owner-destructor fixture exposes its live publication");
	const unsigned int beforeForeignOwner = device.DestroyCount();
	std::thread foreignOwnerDestructor([&]() { delete foreignOwnedOwner; });
	foreignOwnerDestructor.join();
	unsigned int foreignOwnerDrained = 0;
	result |= Check(device.DestroyCount() == beforeForeignOwner &&
		resources.IsValid(foreignOwnedHandle) && host.PendingCleanup() == 1 &&
		host.DrainCleanup(0, &foreignOwnerDrained) == RENDER_RESULT_OK &&
		foreignOwnerDrained == 1 && host.PendingCleanup() == 0 &&
		!resources.IsValid(foreignOwnedHandle) &&
		device.DestroyCount() == beforeForeignOwner + 1,
		"a foreign owner destructor transfers its owned publication exactly once");

	NativeW3DSurfaceHandle topSurface;
	NativeW3DSurfaceHandle lowerSurface;
	result |= Check(owner.AcquireSurface(0, 0, &topSurface) ==
		RENDER_RESULT_OK && topSurface.isValid() && topSurface.width == 4 &&
		topSurface.height == 4 &&
		owner.AcquireSurface(1, 0, &lowerSurface) == RENDER_RESULT_OK &&
		lowerSurface.isValid() && lowerSurface.width == 2 &&
		lowerSurface.height == 2,
		"surface acquisition returns typed tokens with exact mip dimensions");
	NativeW3DSurfaceHandle invalidSurface = topSurface;
	result |= Check(owner.AcquireSurface(2, 0, &invalidSurface) ==
		RENDER_RESULT_INVALID_ARGUMENT && !invalidSurface.isValid(),
		"out-of-range surface acquisition clears its output token");

	device.FailCreate(true);
	NativeW3DTextureCandidate failedCreate;
	result |= Check(owner.CreateCandidate(cpuDescriptor, cpuData, 2,
		&failedCreate) == RENDER_RESULT_FAILED && !failedCreate.IsValid(),
		"backend creation failure never produces a candidate token");
	NativeW3DTextureHandle preserved = firstHandle;
	result |= Check(owner.AcquireForSampling(&preserved) == RENDER_RESULT_OK &&
		preserved.resource == firstHandle.resource &&
		owner.PublicationGeneration() == 1,
		"candidate creation failure preserves the old valid image and generation");
	device.FailCreate(false);

	const unsigned int staleCandidateDestroys = device.DestroyCount();
	{
		NativeW3DTextureCandidate stalePublication;
		result |= Check(owner.CreateCandidate(cpuDescriptor, cpuData, 2,
			&stalePublication) == RENDER_RESULT_OK &&
			owner.PublishCandidate(&stalePublication, 0) ==
				RENDER_RESULT_FAILED && stalePublication.IsValid(),
			"a stale expected publication generation cannot replace the image");
		preserved = firstHandle;
		result |= Check(owner.AcquireForSampling(&preserved) ==
			RENDER_RESULT_OK && preserved.resource == firstHandle.resource,
			"stale publication failure leaves the previous sampling token current");
	}
	result |= Check(device.DestroyCount() == staleCandidateDestroys + 1,
		"a rejected owned publication remains an exactly-once candidate token");

	NativeW3DTextureCandidate gpuCandidate;
	result |= Check(owner.CreateCandidate(gpuDescriptor, 0, 0,
		&gpuCandidate) == RENDER_RESULT_OK && gpuCandidate.IsValid() &&
		owner.PublishCandidate(&gpuCandidate, owner.PublicationGeneration()) ==
			RENDER_RESULT_FAILED && gpuCandidate.IsValid(),
		"an uninitialized texture candidate cannot displace valid content");
	NativeW3DGpuContentLease creationLease;
	result |= Check(resources.CopyActiveColorTargetToTexture(
		gpuCandidate.Handle().resource, &creationLease) == RENDER_RESULT_OK &&
		creationLease.isValid() &&
		owner.PublishCandidate(&gpuCandidate, owner.PublicationGeneration()) ==
			RENDER_RESULT_OK && !gpuCandidate.IsValid() &&
		owner.PublicationGeneration() == 2 &&
		!resources.IsValid(firstHandle),
		"GPU-authoritative content publishes only after the old owned image is released");

	NativeW3DTextureHandle gpuHandle;
	result |= Check(owner.AcquireForSampling(&gpuHandle) ==
		RENDER_RESULT_FAILED && !gpuHandle.isValid(),
		"GPU content cannot be sampled without an exact lease token");
	NativeW3DGpuContentLease gpuLease;
	result |= Check(owner.AcquireForSampling(&gpuHandle, &gpuLease) ==
		RENDER_RESULT_OK && gpuHandle.isValid() && gpuLease.isValid() &&
		gpuLease.resource == gpuHandle.resource,
		"GPU sampling acquires the exact current authority lease");
	const NativeW3DGpuContentLease staleLease = gpuLease;
	NativeW3DGpuContentLease nextLease = staleLease;
	result |= Check(owner.CopyActiveColorTarget(&nextLease) ==
		RENDER_RESULT_INVALID_ARGUMENT && !nextLease.isValid(),
		"typed copy rejects a missing pinned game owner and clears its lease");
	result |= Check(resources.CopyActiveColorTargetToTexture(
		gpuHandle.resource, &nextLease) == RENDER_RESULT_OK && nextLease.isValid() &&
		nextLease.authorityEpoch != staleLease.authorityEpoch,
		"a later resource-registry GPU write advances the authority epoch");
	gpuLease = staleLease;
	NativeW3DTextureHandle staleGpuHandle = gpuHandle;
	result |= Check(owner.AcquireForSampling(&staleGpuHandle, &gpuLease) ==
		RENDER_RESULT_INVALID_ARGUMENT && !staleGpuHandle.isValid() &&
		!gpuLease.isValid(),
		"a stale GPU lease and its sampling output fail closed together");

	TextureSubresourceData gpuCpuData;
	gpuCpuData.data = topBytes;
	gpuCpuData.rowPitch = 16;
	gpuCpuData.slicePitch = 64;
	result |= Check(owner.RefreshCpuContent(gpuDescriptor,
		&gpuCpuData, 1) == RENDER_RESULT_OK,
		"the authority fixture can publish a complete CPU refresh");
	gpuLease = nextLease;
	staleGpuHandle = gpuHandle;
	result |= Check(owner.AcquireForSampling(&staleGpuHandle, &gpuLease) ==
		RENDER_RESULT_FAILED && !staleGpuHandle.isValid() &&
		!gpuLease.isValid(),
		"CPU authority rejects a caller's stale GPU-content claim");
	staleGpuHandle = NativeW3DTextureHandle();
	result |= Check(owner.AcquireForSampling(&staleGpuHandle) ==
		RENDER_RESULT_OK && staleGpuHandle.resource == gpuHandle.resource,
		"a complete CPU refresh restores lease-free sampling authority");

	NativeW3DSurfaceHandle beforeRecovery;
	NativeW3DGpuContentLease beforeRecoveryLease;
	result |= Check(owner.AcquireOutputSurface(0, 0, &beforeRecovery) ==
		RENDER_RESULT_OK && beforeRecovery.isValid() &&
		owner.PublishOutputWrite(beforeRecovery, &beforeRecoveryLease) ==
			RENDER_RESULT_OK && beforeRecoveryLease.isValid() &&
		owner.AcquireForSampling(&staleGpuHandle, &beforeRecoveryLease) ==
			RENDER_RESULT_OK &&
		device.recoverDevice() == RENDER_RESULT_OK &&
		host.ReplaceContext(device.immediateContext()) == RENDER_RESULT_OK &&
		device.RecoveryCount() == 1,
		"accepted output publication produces a lease before context replacement");
	staleGpuHandle = gpuHandle;
	result |= Check(owner.AcquireForSampling(&staleGpuHandle,
			&beforeRecoveryLease) != RENDER_RESULT_OK &&
		!staleGpuHandle.isValid() && !beforeRecoveryLease.isValid(),
		"backend recovery expires GPU output authority and its sampling lease");
	NativeW3DSurfaceHandle afterRecovery = beforeRecovery;
	result |= Check(owner.AcquireOutputSurface(0, 0, &afterRecovery) ==
		RENDER_RESULT_INVALID_ARGUMENT && !afterRecovery.isValid(),
		"a cached output surface token expires across the backend recovery epoch");
	NativeW3DGpuContentLease regeneratedLease;
	result |= Check(owner.AcquireOutputSurface(0, 0, &afterRecovery) ==
		RENDER_RESULT_OK && afterRecovery.isValid() &&
		afterRecovery.backendEpoch != beforeRecovery.backendEpoch &&
		owner.PublishOutputWrite(afterRecovery, &regeneratedLease) ==
			RENDER_RESULT_OK && regeneratedLease.isValid() &&
		regeneratedLease.backendEpoch != staleLease.backendEpoch,
		"a recovered output reacquires its typed surface and publishes regenerated GPU authority");
	staleGpuHandle = gpuHandle;
	result |= Check(owner.AcquireForSampling(&staleGpuHandle,
			&regeneratedLease) == RENDER_RESULT_OK &&
		staleGpuHandle.resource == gpuHandle.resource,
		"regenerated output is sampleable only with its new exact lease");
#if defined(_WIN64)
	result |= Check(!owner.HasStableCpuContent(),
		"GPU-rendered content cannot satisfy an identical CPU image test");
#endif

	const unsigned int failureRetryCreates = device.CreateCount();
	const unsigned int failureRetryDestroys = device.DestroyCount();
	device.FailRefresh(true);
	result |= Check(owner.RefreshCpuContent(gpuDescriptor,
		&gpuCpuData, 1) == RENDER_RESULT_FAILED &&
		resources.IsValid(gpuHandle) &&
		device.CreateCount() == failureRetryCreates &&
		device.DestroyCount() == failureRetryDestroys,
		"a mutation fault leaves the typed resource live while invalidating content");
#if defined(_WIN64)
	result |= Check(!owner.HasStableCpuContent(),
		"a live handle with invalidated pixels must still be refreshed");
#endif
	NativeW3DTextureHandle authorityRejected = gpuHandle;
	const RenderResult authorityResult =
		owner.AcquireForSampling(&authorityRejected);
	result |= Check(authorityResult != RENDER_RESULT_OK &&
		!authorityRejected.isValid(),
		"sampling validates DescribeTexture authority instead of only IsValid");
	device.FailRefresh(false);
	result |= Check(owner.RefreshCpuContent(gpuDescriptor,
		&gpuCpuData, 1) == RENDER_RESULT_OK &&
		owner.AcquireForSampling(&authorityRejected) == RENDER_RESULT_OK &&
		authorityRejected.resource == gpuHandle.resource &&
		device.CreateCount() == failureRetryCreates &&
		device.DestroyCount() == failureRetryDestroys,
		"a complete in-place retry restores CPU sampling without replacing the resource");
#if defined(_WIN64)
	result |= Check(owner.HasStableCpuContent(),
		"a completed owner retry reestablishes stable CPU authority");
#endif

	const unsigned int resetDestroys = device.DestroyCount();
	const unsigned int generationBeforeReset = owner.PublicationGeneration();
	result |= Check(owner.Reset() == RENDER_RESULT_OK &&
		device.DestroyCount() == resetDestroys + 1 &&
		owner.PublicationGeneration() == generationBeforeReset + 1 &&
		owner.Reset() == RENDER_RESULT_OK &&
		device.DestroyCount() == resetDestroys + 1,
		"owner reset destroys an owned texture exactly once and invalidates publication");

	NativeW3DTextureHandle sharedMissing;
	result |= Check(resources.CreateTexture(cpuDescriptor, cpuData, 2,
		&sharedMissing) == RENDER_RESULT_OK && sharedMissing.isValid(),
		"the missing-texture fixture creates one shared CPU-authoritative image");
	const unsigned int sharedDestroys = device.DestroyCount();
	{
		NativeW3DTextureCandidate borrowedAbandoned;
		TextureDescriptor wrongDescriptor = cpuDescriptor;
		wrongDescriptor.width = 8;
		result |= Check(owner.BorrowCandidate(sharedMissing, wrongDescriptor,
			&borrowedAbandoned) == RENDER_RESULT_FAILED &&
			!borrowedAbandoned.IsValid() &&
			owner.BorrowCandidate(sharedMissing, cpuDescriptor,
				&borrowedAbandoned) == RENDER_RESULT_OK &&
			borrowedAbandoned.IsValid(),
			"borrowed candidates require the shared handle's exact descriptor");
	}
	result |= Check(device.DestroyCount() == sharedDestroys &&
		resources.IsValid(sharedMissing),
		"abandoning a borrowed missing texture never destroys shared ownership");

	NativeW3DTextureCandidate *foreignBorrowedCandidate =
		new NativeW3DTextureCandidate();
	result |= Check(owner.BorrowCandidate(sharedMissing, cpuDescriptor,
		foreignBorrowedCandidate) == RENDER_RESULT_OK &&
		foreignBorrowedCandidate->IsValid(),
		"the foreign borrowed-candidate fixture holds a non-owning token");
	std::thread foreignBorrowedCandidateDestructor(
		[&]() { delete foreignBorrowedCandidate; });
	foreignBorrowedCandidateDestructor.join();
	result |= Check(device.DestroyCount() == sharedDestroys &&
		host.PendingCleanup() == 0 && resources.IsValid(sharedMissing),
		"a foreign borrowed-candidate destructor never queues or destroys cleanup");

	NativeW3DTextureOwner *foreignBorrowedOwner =
		new NativeW3DTextureOwner();
	NativeW3DTextureCandidate foreignBorrowedPublication;
	result |= Check(foreignBorrowedOwner->BorrowCandidate(sharedMissing,
		cpuDescriptor, &foreignBorrowedPublication) == RENDER_RESULT_OK &&
		foreignBorrowedOwner->PublishCandidate(&foreignBorrowedPublication, 0) ==
			RENDER_RESULT_OK &&
		foreignBorrowedOwner->PublicationGeneration() == 1,
		"the foreign borrowed-owner fixture publishes without cleanup ownership");
	RenderResult foreignBorrowedReset = RENDER_RESULT_OK;
	std::thread foreignBorrowedOwnerDestructor([&]() {
		foreignBorrowedReset = foreignBorrowedOwner->Reset();
		delete foreignBorrowedOwner;
	});
	foreignBorrowedOwnerDestructor.join();
	result |= Check(foreignBorrowedReset == RENDER_RESULT_INVALID_ARGUMENT &&
		device.DestroyCount() == sharedDestroys && host.PendingCleanup() == 0 &&
		resources.IsValid(sharedMissing),
		"foreign borrowed reset fails closed and its destructor never destroys shared data");

	NativeW3DTextureCandidate borrowedMissing;
	result |= Check(owner.BorrowCandidate(sharedMissing, cpuDescriptor,
		&borrowedMissing) == RENDER_RESULT_OK &&
		owner.PublishCandidate(&borrowedMissing,
			owner.PublicationGeneration()) == RENDER_RESULT_OK &&
		owner.Reset() == RENDER_RESULT_OK &&
		device.DestroyCount() == sharedDestroys &&
		resources.IsValid(sharedMissing),
		"resetting a published borrowed missing texture never destroys it");

	NativeW3DTextureCandidate borrowedAgain;
	NativeW3DTextureCandidate ownedReplacement;
	result |= Check(owner.BorrowCandidate(sharedMissing, cpuDescriptor,
		&borrowedAgain) == RENDER_RESULT_OK &&
		owner.PublishCandidate(&borrowedAgain,
			owner.PublicationGeneration()) == RENDER_RESULT_OK &&
		owner.CreateCandidate(cpuDescriptor, cpuData, 2, &ownedReplacement) ==
			RENDER_RESULT_OK &&
		owner.PublishCandidate(&ownedReplacement,
			owner.PublicationGeneration()) == RENDER_RESULT_OK &&
		resources.IsValid(sharedMissing) &&
		device.DestroyCount() == sharedDestroys,
		"replacing a borrowed missing image does not destroy its shared handle");
	result |= Check(owner.Reset() == RENDER_RESULT_OK &&
		device.DestroyCount() == sharedDestroys + 1 &&
		resources.IsValid(sharedMissing),
		"only the owned replacement is destroyed; the shared handle remains borrowed");

	// Explicit reset is bound-generation strict, but destructors retain the
	// original registry identity so unbinding or rebinding cannot consume the
	// last owned cleanup token.
	const unsigned int beforeStaleLifecycle = device.DestroyCount();
	NativeW3DTextureHandle staleOwnedPublicationHandle;
	NativeW3DTextureHandle unboundCandidateHandle;
	NativeW3DTextureHandle reboundCandidateHandle;
	{
		NativeW3DTextureOwner staleOwnedOwner;
		NativeW3DTextureCandidate staleOwnedPublication;
		NativeW3DTextureOwner staleBorrowedOwner;
		NativeW3DTextureCandidate staleBorrowedPublication;
		result |= Check(staleOwnedOwner.CreateCandidate(cpuDescriptor, cpuData,
			2, &staleOwnedPublication) == RENDER_RESULT_OK &&
			staleOwnedOwner.PublishCandidate(&staleOwnedPublication, 0) ==
				RENDER_RESULT_OK &&
			staleOwnedOwner.AcquireForSampling(
				&staleOwnedPublicationHandle) == RENDER_RESULT_OK &&
			staleBorrowedOwner.BorrowCandidate(sharedMissing, cpuDescriptor,
				&staleBorrowedPublication) == RENDER_RESULT_OK &&
			staleBorrowedOwner.PublishCandidate(&staleBorrowedPublication, 0) ==
				RENDER_RESULT_OK,
			"owned and borrowed reset fixtures publish before boundary unbind");

		NativeW3DTextureCandidate *unboundOwned =
			new NativeW3DTextureCandidate();
		NativeW3DTextureCandidate *unboundBorrowed =
			new NativeW3DTextureCandidate();
		NativeW3DTextureCandidate *reboundOwned =
			new NativeW3DTextureCandidate();
		NativeW3DTextureCandidate *reboundBorrowed =
			new NativeW3DTextureCandidate();
		result |= Check(staleOwnedOwner.CreateCandidate(cpuDescriptor, cpuData,
			2, unboundOwned) == RENDER_RESULT_OK &&
			staleOwnedOwner.BorrowCandidate(sharedMissing, cpuDescriptor,
				unboundBorrowed) == RENDER_RESULT_OK &&
			staleOwnedOwner.CreateCandidate(cpuDescriptor, cpuData, 2,
				reboundOwned) == RENDER_RESULT_OK &&
			staleOwnedOwner.BorrowCandidate(sharedMissing, cpuDescriptor,
				reboundBorrowed) == RENDER_RESULT_OK,
			"owned and borrowed candidates retain exact pre-unbind identities");
		unboundCandidateHandle = unboundOwned->Handle();
		reboundCandidateHandle = reboundOwned->Handle();

		result |= Check(UnbindNativeW3DTextureResources(&differentResources) ==
				RENDER_RESULT_INVALID_ARGUMENT &&
			UnbindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK,
			"only the exact registry can remove the current texture binding");
		const unsigned int ownedGeneration =
			staleOwnedOwner.PublicationGeneration();
		const unsigned int borrowedGeneration =
			staleBorrowedOwner.PublicationGeneration();
		result |= Check(staleOwnedOwner.Reset() == RENDER_RESULT_FAILED &&
			staleBorrowedOwner.Reset() == RENDER_RESULT_FAILED &&
			staleOwnedOwner.PublicationGeneration() == ownedGeneration &&
			staleBorrowedOwner.PublicationGeneration() == borrowedGeneration &&
			resources.IsValid(staleOwnedPublicationHandle) &&
			resources.IsValid(sharedMissing),
			"unbound reset preserves owned and borrowed publications and generations");

		const unsigned int beforeUnboundDestructors = device.DestroyCount();
		delete unboundOwned;
		delete unboundBorrowed;
		result |= Check(device.DestroyCount() == beforeUnboundDestructors + 1 &&
			!resources.IsValid(unboundCandidateHandle) &&
			resources.IsValid(sharedMissing) && host.PendingCleanup() == 0,
			"unbound destructors retire owned tokens and ignore borrowed tokens");

		result |= Check(BindNativeW3DTextureResources(&resources) ==
				RENDER_RESULT_OK &&
			staleOwnedOwner.Reset() == RENDER_RESULT_FAILED &&
			staleBorrowedOwner.Reset() == RENDER_RESULT_FAILED &&
			staleOwnedOwner.PublicationGeneration() == ownedGeneration &&
			staleBorrowedOwner.PublicationGeneration() == borrowedGeneration,
			"rebind-stale reset remains fail-closed without consuming either publication");
		const unsigned int beforeReboundDestructors = device.DestroyCount();
		delete reboundOwned;
		delete reboundBorrowed;
		result |= Check(device.DestroyCount() == beforeReboundDestructors + 1 &&
			!resources.IsValid(reboundCandidateHandle) &&
			resources.IsValid(staleOwnedPublicationHandle) &&
			resources.IsValid(sharedMissing) && host.PendingCleanup() == 0,
			"rebind-stale candidate destructors use original cleanup ownership");

		NativeW3DTextureCandidate currentBindingCandidate;
		result |= Check(staleOwnedOwner.CreateCandidate(cpuDescriptor, cpuData,
			2, &currentBindingCandidate) == RENDER_RESULT_OK &&
			staleOwnedOwner.PublishCandidate(&currentBindingCandidate,
				ownedGeneration) == RENDER_RESULT_FAILED &&
			currentBindingCandidate.IsValid(),
			"a current candidate cannot publish through a stale owner token");
	}
	result |= Check(device.DestroyCount() == beforeStaleLifecycle + 4 &&
		!resources.IsValid(staleOwnedPublicationHandle) &&
		resources.IsValid(sharedMissing) && host.PendingCleanup() == 0,
		"stale owner destruction retires owned publication and never destroys borrowed data");
	result |= Check(resources.DestroyTexture(sharedMissing) &&
		device.LiveCount() == 0,
		"the explicit shared owner alone destroys the borrowed missing texture");
	result |= Check(UnbindNativeW3DTextureResources(&resources) ==
		RENDER_RESULT_OK && resources.Shutdown() == RENDER_RESULT_OK &&
		device.LiveCount() == 0 && host.Detach() == RENDER_RESULT_OK,
		"registry shutdown follows complete ticket retirement before host detach");
	device.shutdown();

	// Verify the required successful teardown order independently of the
	// stale/unbound lifecycle stress above.
	FakeRenderDevice orderedDevice;
	NativeW3DResourceHost orderedHost(8);
	NativeW3DResources orderedResources(8);
	result |= Check(orderedHost.Attach(&orderedDevice,
		orderedDevice.immediateContext()) == RENDER_RESULT_OK &&
		orderedResources.BindHost(&orderedHost) == RENDER_RESULT_OK &&
		BindNativeW3DTextureResources(&orderedResources) == RENDER_RESULT_OK,
		"the ordered teardown fixture binds a fresh registry generation");
	{
		NativeW3DTextureOwner orderedOwner;
		NativeW3DTextureCandidate orderedCandidate;
		result |= Check(orderedOwner.CreateCandidate(cpuDescriptor, cpuData, 2,
			&orderedCandidate) == RENDER_RESULT_OK &&
			orderedOwner.PublishCandidate(&orderedCandidate, 0) ==
				RENDER_RESULT_OK && orderedOwner.Reset() == RENDER_RESULT_OK &&
			orderedDevice.LiveCount() == 0,
			"the product owner resets its texture before registry teardown");
	}
	result |= Check(UnbindNativeW3DTextureResources(&orderedResources) ==
		RENDER_RESULT_OK && orderedResources.Shutdown() == RENDER_RESULT_OK &&
		orderedHost.Detach() == RENDER_RESULT_OK &&
		orderedDevice.LiveCount() == 0,
		"teardown orders owner reset, boundary unbind, registry shutdown, and host detach");
	orderedDevice.shutdown();

	return result;
}

int TestNativeD3D11RetirementFault()
{
	using namespace rts::render;
	int result = 0;
	IRenderDevice *device = CreateD3D11RenderDevice();
	result |= Check(device != 0,
		"the real destruction-fault fixture allocates a D3D11 backend");
	if (device == 0)
	{
		return result;
	}

	RenderDeviceParameters parameters;
	parameters.backend = RENDER_BACKEND_D3D11;
	parameters.width = 8;
	parameters.height = 8;
	parameters.window = 0;
	parameters.enableDebugLayer = false;
	parameters.allowSoftwareFallback = true;
	result |= Check(device->initialize(parameters) == RENDER_RESULT_OK,
		"the real destruction-fault fixture initializes headlessly");
	if (!device->isOperational())
	{
		delete device;
		return result;
	}

	unsigned char topBytes[64] = { 0 };
	unsigned char lowerBytes[16] = { 0 };
	TextureSubresourceData cpuData[2];
	MakeCpuData(topBytes, lowerBytes, cpuData);
	const TextureDescriptor descriptor = MakeCpuDescriptor();
	NativeW3DResourceHost host(8);
	NativeW3DResources resources(8);
	result |= Check(host.Attach(device, device->immediateContext()) ==
		RENDER_RESULT_OK && resources.BindHost(&host) == RENDER_RESULT_OK &&
		BindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK,
		"the real destruction-fault fixture binds the native registry");

	NativeW3DTextureOwner owner;
	NativeW3DTextureCandidate firstCandidate;
	result |= Check(owner.CreateCandidate(descriptor, cpuData, 2,
		&firstCandidate) == RENDER_RESULT_OK &&
		owner.PublishCandidate(&firstCandidate, 0) == RENDER_RESULT_OK,
		"the real destruction-fault fixture publishes its original image");
	NativeW3DTextureHandle firstHandle;
	result |= Check(owner.AcquireForSampling(&firstHandle) == RENDER_RESULT_OK,
		"the original real D3D11 image is CPU-authoritative");

	NativeW3DTextureCandidate replacement;
	result |= Check(owner.CreateCandidate(descriptor, cpuData, 2,
		&replacement) == RENDER_RESULT_OK,
		"a real D3D11 replacement is ready before retirement");
	const NativeW3DTextureHandle replacementHandle = replacement.Handle();
	const unsigned int generationBefore = owner.PublicationGeneration();
	result |= Check(device->configureResourceFaultInjection(
		RENDER_RESOURCE_FAULT_TEXTURE_DESTRUCTION, 1,
		RENDER_RESULT_FAILED) == RENDER_RESULT_OK &&
		owner.PublishCandidate(&replacement, generationBefore) ==
			RENDER_RESULT_OK && !replacement.IsValid() &&
		owner.PublicationGeneration() == generationBefore + 1,
		"a real backend destroy fault defers retirement and still publishes");

	NativeW3DTextureHandle current;
	NativeW3DTextureDescription retiredDescription;
	result |= Check(owner.AcquireForSampling(&current) == RENDER_RESULT_OK &&
		current.resource == replacementHandle.resource &&
		resources.DescribeTexture(current.resource, &retiredDescription) ==
			RENDER_RESULT_OK &&
		retiredDescription.authority == NATIVE_W3D_CONTENT_CPU &&
		!resources.IsValid(firstHandle) &&
		resources.DescribeTexture(firstHandle.resource, &retiredDescription) ==
			RENDER_RESULT_INVALID_ARGUMENT,
		"retirement hides only the old slot and preserves new content authority");

	RenderResourceStatistics deferredStatistics;
	result |= Check(device->getDebugResourceStatistics(&deferredStatistics) ==
		RENDER_RESULT_OK && deferredStatistics.liveHandles == 2 &&
		deferredStatistics.textureCount == 2,
		"the real backend retains the faulted old allocation for shutdown retry");

	NativeW3DTextureCandidate *foreignFaultedCandidate =
		new NativeW3DTextureCandidate();
	result |= Check(owner.CreateCandidate(descriptor, cpuData, 2,
		foreignFaultedCandidate) == RENDER_RESULT_OK,
		"the real foreign-destructor fault fixture owns one unpublished texture");
	const NativeW3DTextureHandle foreignFaultedHandle =
		foreignFaultedCandidate->Handle();
	const unsigned int generationBeforeForeignFault =
		owner.PublicationGeneration();
	result |= Check(device->configureResourceFaultInjection(
		RENDER_RESOURCE_FAULT_TEXTURE_DESTRUCTION, 1,
		RENDER_RESULT_FAILED) == RENDER_RESULT_OK,
		"the real backend arms a foreign-destructor destruction refusal");
	std::thread foreignFaultedDestructor(
		[&]() { delete foreignFaultedCandidate; });
	foreignFaultedDestructor.join();
	unsigned int foreignFaultDrained = 0;
	RenderResourceStatistics transferredStatistics;
	result |= Check(host.PendingCleanup() == 1 &&
		resources.IsValid(foreignFaultedHandle) &&
		owner.PublicationGeneration() == generationBeforeForeignFault &&
		host.DrainCleanup(0, &foreignFaultDrained) == RENDER_RESULT_OK &&
		foreignFaultDrained == 1 && host.PendingCleanup() == 0 &&
		!resources.IsValid(foreignFaultedHandle) &&
		owner.PublicationGeneration() == generationBeforeForeignFault &&
		device->getDebugResourceStatistics(&transferredStatistics) ==
			RENDER_RESULT_OK && transferredStatistics.liveHandles == 3 &&
		transferredStatistics.textureCount == 3,
		"foreign destruction transfers the token before registry retirement absorbs a real fault");

	const RenderResult resetResult = owner.Reset();
	const RenderResult unbindResult =
		UnbindNativeW3DTextureResources(&resources);
	const RenderResult shutdownResult = resources.Shutdown();
	RenderResourceStatistics finalStatistics;
	const RenderResult statisticsResult =
		device->getDebugResourceStatistics(&finalStatistics);
	const RenderResult detachResult = host.Detach();
	result |= Check(resetResult == RENDER_RESULT_OK &&
		unbindResult == RENDER_RESULT_OK &&
		shutdownResult == RENDER_RESULT_OK &&
		statisticsResult == RENDER_RESULT_OK &&
		HasNoLiveResources(finalStatistics) &&
		detachResult == RENDER_RESULT_OK,
		"shutdown retries the retired allocation and leaves no real D3D11 resource");

	device->shutdown();
	delete device;
	return result;
}

int TestLateRegistryTicketLifetime()
{
	using namespace rts::render;
	int result = 0;
	unsigned char topBytes[64] = { 0 };
	unsigned char lowerBytes[16] = { 0 };
	TextureSubresourceData cpuData[2];
	MakeCpuData(topBytes, lowerBytes, cpuData);
	const TextureDescriptor descriptor = MakeCpuDescriptor();

	FakeRenderDevice candidateDevice;
	NativeW3DResourceHost candidateHost(8);
	NativeW3DTextureOwner candidateFactory;
	NativeW3DTextureCandidate *lateCandidate =
		new NativeW3DTextureCandidate();
	result |= Check(candidateHost.Attach(&candidateDevice,
		candidateDevice.immediateContext()) == RENDER_RESULT_OK,
		"the late-candidate fixture attaches a stable resource host");
	NativeW3DTextureHandle lateCandidateHandle;
	{
		NativeW3DResources *resources = new NativeW3DResources(8);
		result |= Check(resources->BindHost(&candidateHost) == RENDER_RESULT_OK &&
			BindNativeW3DTextureResources(resources) == RENDER_RESULT_OK &&
			candidateFactory.CreateCandidate(descriptor, cpuData, 2,
				lateCandidate) == RENDER_RESULT_OK,
			"an owned candidate retains stable table identity beyond the facade scope");
		lateCandidateHandle = lateCandidate->Handle();
		result |= Check(UnbindNativeW3DTextureResources(resources) ==
				RENDER_RESULT_OK &&
			resources->Shutdown() == RENDER_RESULT_FAILED,
			"an external candidate token blocks explicit registry shutdown");
		delete resources;
	}
	result |= Check(lateCandidateHandle.isValid() &&
		candidateDevice.LiveCount() == 1 &&
		candidateHost.BoundResourceTables() == 1 &&
		candidateHost.PendingCleanup() == 1,
		"registry scope exit transfers its table without deleting the candidate token");
	candidateDevice.FailDestroy(true);
	delete lateCandidate;
	candidateDevice.FailDestroy(false);
	result |= Check(candidateDevice.LiveCount() == 1 &&
		candidateDevice.DestroyCount() == 0 &&
		candidateHost.PendingCleanup() == 1,
		"late current-thread teardown transfers a destroy fault to table retirement");
	unsigned int candidateDrained = 0;
	result |= Check(candidateHost.DrainCleanup(0, &candidateDrained) ==
			RENDER_RESULT_OK && candidateDrained == 1 &&
		candidateHost.PendingCleanup() == 0 &&
		candidateHost.BoundResourceTables() == 0 &&
		candidateDevice.DestroyCount() == 1 &&
		candidateDevice.LiveCount() == 0 &&
		candidateHost.Detach() == RENDER_RESULT_OK,
		"table fallback retries the fault and releases its final reference exactly once");
	candidateDevice.shutdown();

	FakeRenderDevice ownerDevice;
	NativeW3DResourceHost ownerHost(8);
	NativeW3DTextureOwner *lateOwners[2] = {
		new NativeW3DTextureOwner(), new NativeW3DTextureOwner()
	};
	result |= Check(ownerHost.Attach(&ownerDevice,
		ownerDevice.immediateContext()) == RENDER_RESULT_OK,
		"the late-owner fixture attaches a stable resource host");
	{
		NativeW3DResources *resources = new NativeW3DResources(8);
		NativeW3DTextureCandidate publications[2];
		result |= Check(resources->BindHost(&ownerHost) == RENDER_RESULT_OK &&
			BindNativeW3DTextureResources(resources) == RENDER_RESULT_OK &&
			lateOwners[0]->CreateCandidate(descriptor, cpuData, 2,
				&publications[0]) == RENDER_RESULT_OK &&
			lateOwners[0]->PublishCandidate(&publications[0], 0) ==
				RENDER_RESULT_OK &&
			lateOwners[1]->CreateCandidate(descriptor, cpuData, 2,
				&publications[1]) == RENDER_RESULT_OK &&
			lateOwners[1]->PublishCandidate(&publications[1], 0) ==
				RENDER_RESULT_OK &&
			lateOwners[0]->PublicationGeneration() == 1 &&
			lateOwners[1]->PublicationGeneration() == 1 &&
			UnbindNativeW3DTextureResources(resources) == RENDER_RESULT_OK &&
			resources->Shutdown() == RENDER_RESULT_FAILED,
			"published external tickets block shutdown without losing generation");
		delete resources;
	}
	result |= Check(ownerDevice.LiveCount() == 2 &&
		ownerHost.BoundResourceTables() == 1 &&
		ownerHost.PendingCleanup() == 1,
		"registry scope exit leaves the table fallback and both owner tickets valid");
	std::atomic<unsigned int> lateReady(0);
	std::atomic<bool> releaseLateOwners(false);
	std::thread lateForeignOwnerDestructors[2] = {
		std::thread([&]() {
			lateReady.fetch_add(1, std::memory_order_release);
			while (!releaseLateOwners.load(std::memory_order_acquire))
			{
				std::this_thread::yield();
			}
			delete lateOwners[0];
		}),
		std::thread([&]() {
			lateReady.fetch_add(1, std::memory_order_release);
			while (!releaseLateOwners.load(std::memory_order_acquire))
			{
				std::this_thread::yield();
			}
			delete lateOwners[1];
		})
	};
	while (lateReady.load(std::memory_order_acquire) != 2)
	{
		std::this_thread::yield();
	}
	releaseLateOwners.store(true, std::memory_order_release);
	unsigned int ownerTableDrained = 0;
	result |= Check(ownerHost.DrainCleanup(0, &ownerTableDrained) ==
		RENDER_RESULT_OK,
		"table fallback may drain while both foreign owner destructors release");
	lateForeignOwnerDestructors[0].join();
	lateForeignOwnerDestructors[1].join();
	while (ownerHost.PendingCleanup() != 0)
	{
		unsigned int additionallyDrained = 0;
		const RenderResult drainResult = ownerHost.DrainCleanup(0,
			&additionallyDrained);
		result |= Check(drainResult == RENDER_RESULT_OK &&
			additionallyDrained != 0,
			"owner drains cleanup accepted concurrently with table retirement");
		if (drainResult != RENDER_RESULT_OK || additionallyDrained == 0)
		{
			break;
		}
		ownerTableDrained += additionallyDrained;
	}
	result |= Check(ownerTableDrained >= 1 && ownerTableDrained <= 3 &&
		ownerHost.PendingCleanup() == 0 &&
		ownerHost.BoundResourceTables() == 0 &&
		ownerDevice.DestroyCount() == 2 && ownerDevice.LiveCount() == 0,
		"table retirement and concurrent ticket release destroy each exact resource once");
	result |= Check(ownerHost.PendingCleanup() == 0 &&
		ownerHost.BoundResourceTables() == 0 && ownerDevice.DestroyCount() == 2 &&
		ownerDevice.LiveCount() == 0 &&
		ownerHost.Detach() == RENDER_RESULT_OK,
		"concurrent late teardown releases both tickets without a dangling facade");
	ownerDevice.shutdown();

	return result;
}

int TestQueuedCleanupRecoveryFailure()
{
	using namespace rts::render;
	int result = 0;
	unsigned char topBytes[64] = { 0 };
	unsigned char lowerBytes[16] = { 0 };
	TextureSubresourceData cpuData[2];
	MakeCpuData(topBytes, lowerBytes, cpuData);
	const TextureDescriptor descriptor = MakeCpuDescriptor();

	NativeW3DRenderer renderer;
	FakeRenderDevice *device = new FakeRenderDevice();
	const RenderResult attachResult =
		NativeW3DRecoveryTestAccess::AttachOwnedBackend(&renderer, device);
	result |= Check(attachResult == RENDER_RESULT_OK,
		"failed-recovery fixture attaches an owned backend");
	if (attachResult != RENDER_RESULT_OK)
	{
		delete device;
		return result;
	}
	NativeW3DRenderState *retainedState =
		NativeW3DRecoveryTestAccess::RetainState(&renderer);
	NativeW3DResources resources(8);
	NativeW3DTextureOwner *queuedOwner = new NativeW3DTextureOwner();
	NativeW3DTextureCandidate publication;
	result |= Check(retainedState != 0 &&
		resources.Bind(&renderer) == RENDER_RESULT_OK &&
		BindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK &&
		queuedOwner->CreateCandidate(descriptor, cpuData, 2, &publication) ==
			RENDER_RESULT_OK &&
		queuedOwner->PublishCandidate(&publication, 0) == RENDER_RESULT_OK &&
		retainedState->BoundResourceTables() == 1,
		"prequeued recovery fixture publishes one externally owned texture");
	result |= Check(UnbindNativeW3DTextureResources(&resources) ==
		RENDER_RESULT_OK,
		"prequeued recovery fixture unpublishes the product registry");
	std::thread queuedForeignDestructor([&]() { delete queuedOwner; });
	queuedForeignDestructor.join();
	result |= Check(renderer.PendingCleanup() == 1,
		"foreign texture destruction is queued before recovery fails");

	device->FailRecovery(true);
	result |= Check(renderer.RecoverDevice() == RENDER_RESULT_DEVICE_REMOVED &&
		!renderer.IsInitialized() && retainedState->BoundResourceTables() == 1 &&
		!retainedState->IsAcceptingCleanup() &&
		retainedState->PendingCleanup() == 0,
		"failed recovery drains preaccepted texture cleanup after terminal detach");
	result |= Check(resources.Shutdown() == RENDER_RESULT_OK &&
		retainedState->BoundResourceTables() == 0,
		"terminal table shutdown releases state after prequeued ticket cleanup");
	retainedState->Release();

	NativeW3DRenderer tableRenderer;
	FakeRenderDevice *tableDevice = new FakeRenderDevice();
	const RenderResult tableAttach =
		NativeW3DRecoveryTestAccess::AttachOwnedBackend(&tableRenderer,
			tableDevice);
	result |= Check(tableAttach == RENDER_RESULT_OK,
		"prequeued table fixture attaches an owned backend");
	if (tableAttach != RENDER_RESULT_OK)
	{
		delete tableDevice;
		return result;
	}
	NativeW3DRenderState *retainedTableState =
		NativeW3DRecoveryTestAccess::RetainState(&tableRenderer);
	NativeW3DResources *queuedTable = new NativeW3DResources(8);
	GpuHandle queuedTableTexture;
	result |= Check(retainedTableState != 0 &&
		queuedTable->Bind(&tableRenderer) == RENDER_RESULT_OK &&
		queuedTable->CreateTexture(descriptor, cpuData, 2,
			&queuedTableTexture) == RENDER_RESULT_OK,
		"prequeued table fixture creates one backend allocation");
	std::thread queuedTableDestructor([&]() { delete queuedTable; });
	queuedTableDestructor.join();
	result |= Check(tableRenderer.PendingCleanup() == 1 &&
		retainedTableState->BoundResourceTables() == 1,
		"foreign table destruction is queued before recovery fails");
	tableDevice->FailRecovery(true);
	result |= Check(tableRenderer.RecoverDevice() == RENDER_RESULT_DEVICE_REMOVED &&
		!tableRenderer.IsInitialized() &&
		retainedTableState->PendingCleanup() == 0 &&
		retainedTableState->BoundResourceTables() == 0,
		"failed recovery logically completes a preaccepted terminal table callback");
	retainedTableState->Release();

	NativeW3DRenderer combinedRenderer;
	FakeRenderDevice *combinedDevice = new FakeRenderDevice();
	const RenderResult combinedAttach =
		NativeW3DRecoveryTestAccess::AttachOwnedBackend(&combinedRenderer,
			combinedDevice);
	result |= Check(combinedAttach == RENDER_RESULT_OK,
		"combined terminal queue fixture attaches an owned backend");
	if (combinedAttach != RENDER_RESULT_OK)
	{
		delete combinedDevice;
		return result;
	}
	NativeW3DRenderState *retainedCombinedState =
		NativeW3DRecoveryTestAccess::RetainState(&combinedRenderer);
	NativeW3DResources *combinedResources = new NativeW3DResources(8);
	NativeW3DTextureOwner *combinedOwner = new NativeW3DTextureOwner();
	NativeW3DTextureCandidate combinedPublication;
	result |= Check(retainedCombinedState != 0 &&
		combinedResources->Bind(&combinedRenderer) == RENDER_RESULT_OK &&
		BindNativeW3DTextureResources(combinedResources) == RENDER_RESULT_OK &&
		combinedOwner->CreateCandidate(descriptor, cpuData, 2,
			&combinedPublication) == RENDER_RESULT_OK &&
		combinedOwner->PublishCandidate(&combinedPublication, 0) ==
			RENDER_RESULT_OK &&
		UnbindNativeW3DTextureResources(combinedResources) == RENDER_RESULT_OK,
		"combined terminal queue fixture publishes one externally owned texture");
	std::thread combinedTableDestructor([&]() { delete combinedResources; });
	combinedTableDestructor.join();
	std::thread combinedTicketDestructor([&]() { delete combinedOwner; });
	combinedTicketDestructor.join();
	result |= Check(retainedCombinedState->PendingCleanup() == 2 &&
		retainedCombinedState->BoundResourceTables() == 1,
		"table-first terminal fixture queues its exact ticket behind the table");
	combinedDevice->FailRecovery(true);
	result |= Check(combinedRenderer.RecoverDevice() ==
			RENDER_RESULT_DEVICE_REMOVED && !combinedRenderer.IsInitialized() &&
		retainedCombinedState->PendingCleanup() == 0 &&
		retainedCombinedState->BoundResourceTables() == 0,
		"failed recovery drains table-first teardown then releases its final ticket");
	retainedCombinedState->Release();
	return result;
}

int TestFailedRecoveryTicketLifetime()
{
	using namespace rts::render;
	int result = 0;
	unsigned char topBytes[64] = { 0 };
	unsigned char lowerBytes[16] = { 0 };
	TextureSubresourceData cpuData[2];
	MakeCpuData(topBytes, lowerBytes, cpuData);
	const TextureDescriptor descriptor = MakeCpuDescriptor();

	NativeW3DRenderer renderer;
	FakeRenderDevice *device = new FakeRenderDevice();
	const RenderResult attachResult =
		NativeW3DRecoveryTestAccess::AttachOwnedBackend(&renderer, device);
	result |= Check(attachResult == RENDER_RESULT_OK,
		"failed-recovery fixture attaches an owned backend");
	if (attachResult != RENDER_RESULT_OK)
	{
		delete device;
		return result;
	}
	NativeW3DRenderState *retainedState =
		NativeW3DRecoveryTestAccess::RetainState(&renderer);
	NativeW3DResources resources(8);
	NativeW3DTextureOwner *lateOwner = new NativeW3DTextureOwner();
	NativeW3DTextureCandidate publication;
	NativeW3DTextureHandle staleTexture;
	NativeW3DSurfaceHandle staleSurface;
	result |= Check(retainedState != 0 &&
		resources.Bind(&renderer) == RENDER_RESULT_OK &&
		BindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK &&
		lateOwner->CreateCandidate(descriptor, cpuData, 2, &publication) ==
			RENDER_RESULT_OK &&
		lateOwner->PublishCandidate(&publication, 0) == RENDER_RESULT_OK &&
		lateOwner->AcquireForSampling(&staleTexture) == RENDER_RESULT_OK &&
		lateOwner->AcquireSurface(0, 0, &staleSurface) == RENDER_RESULT_OK &&
		retainedState->BoundResourceTables() == 1,
		"an external owner preserves typed texture and surface tokens across failure");

	device->FailRecovery(true);
	result |= Check(renderer.RecoverDevice() == RENDER_RESULT_DEVICE_REMOVED &&
		!renderer.IsInitialized() && retainedState->BoundResourceTables() == 1 &&
		!retainedState->IsAcceptingCleanup(),
		"failed recovery closes and detaches the backend with the table still referenced");
	result |= Check(UnbindNativeW3DTextureResources(&resources) ==
			RENDER_RESULT_OK &&
		resources.Shutdown() == RENDER_RESULT_OK &&
		retainedState->BoundResourceTables() == 0,
		"terminal table shutdown clears backend-dead slots despite a live logical ticket");
	retainedState->Release();

	NativeW3DRenderer replacementRenderer;
	FakeRenderDevice *replacementDevice = new FakeRenderDevice();
	const RenderResult replacementAttach =
		NativeW3DRecoveryTestAccess::AttachOwnedBackend(&replacementRenderer,
			replacementDevice);
	result |= Check(replacementAttach == RENDER_RESULT_OK,
		"cross-host ABA fixture attaches a fresh backend with reset native generations");
	if (replacementAttach != RENDER_RESULT_OK)
	{
		delete replacementDevice;
		std::thread failedAttachDestructor([&]() { delete lateOwner; });
		failedAttachDestructor.join();
		return result;
	}
	result |= Check(resources.Bind(&replacementRenderer) == RENDER_RESULT_FAILED,
		"table rebind rejects every surviving ticket from its terminal attachment");
	std::thread lateForeignDestructor([&]() { delete lateOwner; });
	lateForeignDestructor.join();
	result |= Check(resources.Bind(&replacementRenderer) == RENDER_RESULT_OK &&
		BindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK,
		"table rebind succeeds only after the last old logical ticket is gone");

	NativeW3DTextureOwner reboundOwner;
	NativeW3DTextureCandidate reboundPublication;
	NativeW3DTextureHandle reboundTexture;
	NativeW3DSurfaceHandle reboundSurface;
	result |= Check(reboundOwner.CreateCandidate(descriptor, cpuData, 2,
			&reboundPublication) == RENDER_RESULT_OK &&
		reboundOwner.PublishCandidate(&reboundPublication, 0) == RENDER_RESULT_OK &&
		reboundOwner.AcquireForSampling(&reboundTexture) == RENDER_RESULT_OK &&
		reboundOwner.AcquireSurface(0, 0, &reboundSurface) == RENDER_RESULT_OK &&
		reboundTexture.resource.index() == staleTexture.resource.index() &&
		!resources.IsValid(staleTexture) && !resources.IsValid(staleSurface) &&
		replacementDevice->LiveCount() == 1,
		"fresh host reuses the native slot and rejects original stale tokens");
	// Raw GPU generations are process-wide, so model a backend that reused the
	// exact raw handle to exercise the independent typed attachment epoch.
	staleTexture.resource = reboundTexture.resource;
	staleSurface.texture.resource = reboundTexture.resource;
	result |= Check(staleTexture.resource == reboundTexture.resource &&
		reboundTexture.attachmentGeneration != staleTexture.attachmentGeneration &&
		!resources.IsValid(staleTexture) && !resources.IsValid(staleSurface) &&
		resources.IsValid(reboundTexture) && resources.IsValid(reboundSurface) &&
		replacementDevice->LiveCount() == 1,
		"fresh-host same-slot reuse rejects stale typed texture and surface tokens");
	result |= Check(reboundOwner.Reset() == RENDER_RESULT_OK &&
		UnbindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK &&
		resources.Shutdown() == RENDER_RESULT_OK &&
		replacementDevice->LiveCount() == 0 &&
		replacementRenderer.Shutdown() == RENDER_RESULT_OK,
		"cross-host ABA fixture releases only the fresh exact resource");
	return result;
}

int TestForeignFacadeTerminalRecoveryCleanup()
{
	using namespace rts::render;
	int result = 0;
	unsigned char topBytes[64] = { 0 };
	unsigned char lowerBytes[16] = { 0 };
	TextureSubresourceData cpuData[2];
	MakeCpuData(topBytes, lowerBytes, cpuData);
	const TextureDescriptor descriptor = MakeCpuDescriptor();

	NativeW3DRenderer renderer;
	FakeRenderDevice *device = new FakeRenderDevice();
	const RenderResult attachResult =
		NativeW3DRecoveryTestAccess::AttachOwnedBackend(&renderer, device);
	result |= Check(attachResult == RENDER_RESULT_OK,
		"foreign terminal-facade fixture attaches an owned backend");
	if (attachResult != RENDER_RESULT_OK)
	{
		delete device;
		return result;
	}
	NativeW3DRenderState *retainedState =
		NativeW3DRecoveryTestAccess::RetainState(&renderer);
	NativeW3DResources *resources = new NativeW3DResources(8);
	NativeW3DTextureOwner *owner = new NativeW3DTextureOwner();
	NativeW3DTextureCandidate publication;
	result |= Check(retainedState != 0 &&
		resources->Bind(&renderer) == RENDER_RESULT_OK &&
		BindNativeW3DTextureResources(resources) == RENDER_RESULT_OK &&
		owner->CreateCandidate(descriptor, cpuData, 2, &publication) ==
			RENDER_RESULT_OK &&
		owner->PublishCandidate(&publication, 0) == RENDER_RESULT_OK &&
		UnbindNativeW3DTextureResources(resources) == RENDER_RESULT_OK &&
		retainedState->BoundResourceTables() == 1 &&
		retainedState->PendingCleanup() == 0,
		"foreign terminal-facade fixture retains one table and one exact ticket");

	device->FailRecovery(true);
	result |= Check(renderer.RecoverDevice() == RENDER_RESULT_DEVICE_REMOVED &&
		!renderer.IsInitialized() && !retainedState->IsAcceptingCleanup() &&
		retainedState->BoundResourceTables() == 1 &&
		retainedState->PendingCleanup() == 0,
		"failed recovery closes and detaches before foreign facade destruction");

	std::thread foreignTableDestructor([&]() { delete resources; });
	foreignTableDestructor.join();
	result |= Check(retainedState->BoundResourceTables() == 0 &&
		retainedState->PendingCleanup() == 0,
		"foreign terminal facade destruction unregisters the backend-dead table");

	std::thread foreignTicketDestructor([&]() { delete owner; });
	foreignTicketDestructor.join();
	result |= Check(retainedState->BoundResourceTables() == 0 &&
		retainedState->PendingCleanup() == 0,
		"the final detached ticket releases the retained table implementation");
	retainedState->Release();
	return result;
}

int TestDeferredTextureRetentionCpu()
{
	using namespace rts::render;
	int result = 0;
	class CountingDevice : public FakeRenderDevice
	{
	public:
		bool isOperational() const override
		{
			if (onProbe)
			{
				std::function<void()> callback;
				callback.swap(onProbe);
				callback();
			}
			return ++probes != failProbe && FakeRenderDevice::isOperational();
		}
		mutable std::function<void()> onProbe;
		mutable std::atomic<unsigned int> probes{0};
		unsigned int failProbe = 0;
		std::function<void()> onDestroy;
		bool destroyResource(GpuHandle handle) override
		{
			std::function<void()> callback;
			callback.swap(onDestroy);
			if (callback) callback();
			return FakeRenderDevice::destroyResource(handle);
		}
	} device;
	NativeW3DResourceHost host(32);
	NativeW3DResources resources(64);
	result |= Check(host.Attach(&device, device.immediateContext()) == RENDER_RESULT_OK &&
		resources.BindHost(&host) == RENDER_RESULT_OK &&
		BindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK,
		"retention fixture binds the actual resource/texture-owner seam");
	unsigned char top[64] = {}, lower[16] = {};
	TextureSubresourceData data[2];
	MakeCpuData(top, lower, data);
	const TextureDescriptor descriptor = MakeCpuDescriptor();
	NativeW3DTextureOwner owner;
	NativeW3DTextureCandidate candidate;
	result |= Check(owner.CreateCandidate(descriptor, data, 2, &candidate) == RENDER_RESULT_OK &&
		owner.PublishCandidate(&candidate, 0) == RENDER_RESULT_OK,
		"retention fixture publishes one actual owner ticket");
	NativeW3DTextureHandle original;
	result |= Check(owner.AcquireForSampling(&original) == RENDER_RESULT_OK,
		"published owner exposes its checked sampling identity");
	for (unsigned int probe = 1; probe <= 2; ++probe)
	{
		NativeW3DTextureHandle requested = original;
		device.failProbe = device.probes.load() + probe;
		const RenderResult expectedResult = probe == 1 ?
			RENDER_RESULT_INVALID_ARGUMENT : RENDER_RESULT_FAILED;
		result |= Check(owner.AcquireForSampling(&requested) == expectedResult &&
			!requested.isValid(), "sampling preserves both backend failure boundaries");
		device.failProbe = 0;
	}
	NativeW3DGpuContentLease staleLease;
	staleLease.resource = original.resource;
	staleLease.attachmentGeneration = original.attachmentGeneration;
	staleLease.authorityEpoch = staleLease.backendEpoch = 1;
	NativeW3DTextureHandle retry = original;
	result |= Check(owner.AcquireForSampling(&retry, &staleLease) == RENDER_RESULT_FAILED &&
		!retry.isValid() && !staleLease.isValid() &&
		owner.AcquireForSampling(&retry, &staleLease) == RENDER_RESULT_OK &&
		retry.resource == original.resource && !staleLease.isValid(),
		"CPU sampling rejects a stale GPU lease and reacquires the exact original texture");
	const unsigned int before = device.DestroyCount();
	NativeW3DTextureRetention retained;
	result |= Check(resources.RetainTexture(original.resource, &retained) == RENDER_RESULT_OK,
		"deferred consumer retains the exact existing ticket");
	NativeW3DTextureRetention second(retained);
	NativeW3DTextureRetention third;
	third = second;
	third = third;
	NativeW3DTextureRetention moved(std::move(third));
	third = std::move(moved);
	result |= Check(third.IsValid() && !moved.IsValid(),
		"move construction/assignment transfers the exact ticket without a new reference");
	result |= Check(owner.Reset() == RENDER_RESULT_OK && resources.IsValid(original) &&
		device.DestroyCount() == before && !resources.Destroy(original.resource),
		"last title owner release cannot retire a deferred consumer's allocation");
	result |= Check(resources.Shutdown() == RENDER_RESULT_FAILED && resources.IsValid(original),
		"ordinary registry shutdown refuses a live deferred ticket");
	RenderResult wrongThread = RENDER_RESULT_OK;
	std::thread wrongRetention([&]() {
		NativeW3DTextureRetention local;
		wrongThread = resources.RetainTexture(original.resource, &local);
	});
	wrongRetention.join();
	result |= Check(wrongThread == RENDER_RESULT_INVALID_ARGUMENT && resources.IsValid(original),
		"foreign acquisition cannot change deferred ownership");
	retained.Reset(); third.Reset();
	std::thread lastRelease([&]() { second.Reset(); });
	lastRelease.join();
	result |= Check(host.PendingCleanup() == 1 && device.DestroyCount() == before,
		"last foreign retention transfers exactly one preallocated cleanup");
	unsigned int drained = 0;
	result |= Check(host.DrainCleanup(0, &drained) == RENDER_RESULT_OK && drained == 1 &&
		!resources.IsValid(original) && device.DestroyCount() == before + 1,
		"owner cleanup retires the exact resource once after the final retention");
	result |= Check(resources.RetainTexture(original.resource, &retained) != RENDER_RESULT_OK,
		"retention cannot resurrect a retired generation");

	// A zero-reference queued cleanup is also non-retainable BEFORE its slot dies.
	std::unique_ptr<NativeW3DTextureOwner> retiring(new NativeW3DTextureOwner());
	NativeW3DTextureCandidate retiringCandidate;
	result |= Check(retiring->CreateCandidate(descriptor, data, 2, &retiringCandidate) == RENDER_RESULT_OK &&
		retiring->PublishCandidate(&retiringCandidate, 0) == RENDER_RESULT_OK,
		"retiring-state fixture creates an actual ticket");
	NativeW3DTextureHandle retiringHandle;
	result |= Check(retiring->AcquireForSampling(&retiringHandle) == RENDER_RESULT_OK,
		"retiring fixture captures its checked identity before owner release");
	const unsigned int retiringDestroys = device.DestroyCount();
	const unsigned int retiringGeneration = retiring->PublicationGeneration();
	RenderResult foreignReset = RENDER_RESULT_OK;
	std::thread resetRefusal([&]() { foreignReset = retiring->Reset(); });
	resetRefusal.join();
	result |= Check(foreignReset == RENDER_RESULT_INVALID_ARGUMENT &&
		retiring->PublicationGeneration() == retiringGeneration && resources.IsValid(retiringHandle) &&
		host.PendingCleanup() == 0 && device.DestroyCount() == retiringDestroys,
		"foreign explicit Reset refuses mutation before the independent destructor transfer");
	std::thread transfer([&]() { retiring.reset(); });
	transfer.join();
	result |= Check(host.PendingCleanup() == 1 && device.DestroyCount() == retiringDestroys,
		"foreign original owner destructor transfers cleanup without backend destruction");
	result |= Check(resources.IsValid(retiringHandle) &&
		resources.RetainTexture(retiringHandle.resource, &retained) == RENDER_RESULT_FAILED,
		"zero-reference accepted cleanup cannot be resurrected while structurally live");
	result |= Check(host.DrainCleanup(0, &drained) == RENDER_RESULT_OK && drained == 1 &&
		host.PendingCleanup() == 0 && !resources.IsValid(retiringHandle) &&
		device.DestroyCount() == retiringDestroys + 1,
		"retiring-state cleanup drains normally");

	// Raw handles keep their original explicit-destruction policy, not ownership.
	NativeW3DTextureHandle raw;
	result |= Check(resources.CreateTexture(descriptor, data, 2, &raw) == RENDER_RESULT_OK &&
		resources.RetainTexture(raw.resource, &retained) == RENDER_RESULT_OK,
		"raw registry textures acquire non-retiring retention");
	result |= Check(!resources.DestroyTexture(raw) && !resources.RetireTexture(raw),
		"explicit raw destruction/refusal cannot bypass deferred ownership");
	retained.Reset();
	result |= Check(resources.IsValid(raw) && resources.DestroyTexture(raw),
		"last raw retention release does not destroy its caller-owned resource");
	NativeW3DTextureOwner transferOwner;
	NativeW3DTextureCandidate transferCandidate;
	result |= Check(transferOwner.CreateCandidate(descriptor, data, 2,
		&transferCandidate) == RENDER_RESULT_OK,
		"owning candidate exists before public publication");
	raw = transferCandidate.Handle();
	result |= Check(resources.RetainTexture(raw.resource, &retained) == RENDER_RESULT_OK,
		"deferred retention precedes the candidate-to-owner transfer");
	const unsigned int beforeUpgrade = device.DestroyCount();
	result |= Check(transferOwner.PublishCandidate(&transferCandidate, 0) == RENDER_RESULT_OK &&
		transferOwner.Reset() == RENDER_RESULT_OK &&
		resources.IsValid(raw) && device.DestroyCount() == beforeUpgrade,
		"owning publication shares one exact control; owner release waits for pin");
	retained.Reset();
	result |= Check(!resources.IsValid(raw) && device.DestroyCount() == beforeUpgrade + 1,
		"transferred control retires once at its final retention");

	// Actual sorter storage, not a stand-in container, owns pins through failure,
	// acknowledged nodes, appended tails and Clear.
	class PrefixSink : public NativeSortedGeometrySink
	{
	public:
		bool fail = true;
		RenderResult SubmitNativeSortedBatch(const NativeSortedDraw *, unsigned int count,
			const void *, size_t, const void *, size_t, unsigned int *accepted) override
		{
			*accepted = fail ? 1U : count;
			return fail ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
		}
	} sink;
	NativeW3DTextureOwner queued;
	NativeW3DTextureCandidate queuedCandidate;
	result |= Check(queued.CreateCandidate(descriptor, data, 2, &queuedCandidate) == RENDER_RESULT_OK &&
		queued.PublishCandidate(&queuedCandidate, 0) == RENDER_RESULT_OK,
		"queued ownership fixture publishes a fresh texture");
	NativeW3DTextureHandle queuedHandle;
	result |= Check(queued.AcquireForSampling(&queuedHandle) == RENDER_RESULT_OK,
		"queue fixture captures its checked sampled identity");
	NativeSortingRenderer sorter;
	struct Vertex { float x, y, z; unsigned int color; } vertices[3] = {};
	const unsigned short indices[] = {0, 1, 2};
	NativeDrawPacket packet;
	packet.vertexStride = sizeof(Vertex); packet.vertexCount = 3; packet.indexCount = 3;
	packet.vertexLayout.stride = sizeof(Vertex);
	packet.indexed = true; packet.texturePresenceMask = 1; packet.textures[0] = queuedHandle.resource;
	LegacyLogicalState state; state.texturePresenceMask = 1;
	{
		NativeSortedPass pass; pass.captured = true; pass.identity = 1;
		pass.viewport = RenderViewport(0, 0, 4, 4, 0, 1);
		result |= Check(resources.RetainTexture(queuedHandle.resource, &pass.textures[0]) == RENDER_RESULT_OK,
			"actual queue context owns its sampled resource");
		state.pipeline.shaderBits = 99;
		result |= Check(sorter.Queue(state, packet, vertices, sizeof(vertices), indices,
			sizeof(indices), 0, &pass, true) == RENDER_RESULT_OK,
			"inactive MAIN prefix owns its sampled ticket independently of the active interval");
		pass.target.useBackBufferColor = false;
		pass.target.hasColor = true;
		pass.target.color.resource = queuedHandle.resource;
		state.pipeline.shaderBits = 1;
		result |= Check(sorter.Queue(state, packet, vertices, sizeof(vertices), indices,
			sizeof(indices), 0, &pass) == RENDER_RESULT_OK, "actual first queued node owns its context");
		state.pipeline.shaderBits = 2;
		result |= Check(sorter.Queue(state, packet, vertices, sizeof(vertices), indices,
			sizeof(indices), 0, &pass) == RENDER_RESULT_OK, "actual second queued node owns its context");
	}
	result |= Check(queued.Reset() == RENDER_RESULT_OK && sorter.Flush(sink) == RENDER_RESULT_FAILED &&
		resources.IsValid(queuedHandle), "partial accepted-prefix failure keeps the texture live");
	{
		NativeSortedPass tail; tail.captured = true; tail.identity = 2;
		result |= Check(resources.RetainTexture(queuedHandle.resource, &tail.textures[0]) == RENDER_RESULT_OK &&
			sorter.Queue(state, packet, vertices, sizeof(vertices), indices, sizeof(indices), 0,
				&tail) == RENDER_RESULT_OK, "later tail acquires its own exact retention");
	}
	sink.fail = false;
	result |= Check(sorter.Flush(sink, true) == RENDER_RESULT_OK && !sorter.Empty() &&
		resources.IsValid(queuedHandle), "middle cohort erasure retains both inactive-prefix and tail tickets");
	sorter.ActivateMatchingPass(RenderTargetBinding(), 3);
	result |= Check(sorter.Flush(sink, true) == RENDER_RESULT_OK && !sorter.Empty() &&
		resources.IsValid(queuedHandle), "activated prefix erasure retains the independently owned tail ticket");
	sorter.Clear();
	result |= Check(!resources.IsValid(queuedHandle), "Clear releases the final tail retention once");

	// Differential against one independently admitted node per span. Compare
	// source bytes, tie order, binding changes and partial acknowledgements.
	class SpriteSink : public NativeSortedGeometrySink
	{
	public:
		std::vector<unsigned char> trace;
		size_t totalVertexBytes = 0, totalIndexBytes = 0;
		float lastViewportX = -1;
		bool fail = true;
		void append(const void *data, size_t bytes)
		{
			const unsigned char *first = static_cast<const unsigned char *>(data);
			trace.insert(trace.end(), first, first + bytes);
		}
		RenderResult SubmitNativeSortedPassBatch(const NativeSortedPass &pass,
			const NativeSortedDraw *draws, unsigned int count, const void *vb,
			size_t vbBytes, const void *ib, size_t ibBytes, unsigned int *accepted) override
		{
			append(&pass.identity, sizeof(pass.identity));
			lastViewportX = pass.viewport.x;
			append(&pass.viewport.x, sizeof(pass.viewport.x));
			return SubmitNativeSortedBatch(draws, count, vb, vbBytes, ib, ibBytes, accepted);
		}
		RenderResult SubmitNativeSortedBatch(const NativeSortedDraw *draws, unsigned int count,
			const void *vb, size_t vbBytes, const void *ib, size_t ibBytes,
			unsigned int *accepted) override
		{
			totalVertexBytes += vbBytes;
			totalIndexBytes += ibBytes;
			append(&count, sizeof(count));
			append(vb, vbBytes);
			append(ib, ibBytes);
			for (unsigned int i = 0; i < count; ++i)
			{
				const NativeDrawPacket &p = draws[i].packet;
				append(&draws[i].state.pipeline.shaderBits, sizeof(unsigned int));
				append(&draws[i].state.constants.world.values, sizeof(draws[i].state.constants.world.values));
				append(p.textures, sizeof(p.textures));
				append(&p.texturePresenceMask, sizeof(p.texturePresenceMask));
				append(p.vertexLayout.elements, sizeof(p.vertexLayout.elements));
				append(&p.vertexOffset, sizeof(p.vertexOffset));
				append(&p.vertexCount, sizeof(p.vertexCount));
				append(&p.startIndex, sizeof(p.startIndex));
				append(&p.indexCount, sizeof(p.indexCount));
			}
			*accepted = fail ? 1U : count;
			return fail ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
		}
	} expected, actual;

	NativeW3DTextureOwner owners[2];
	NativeW3DTextureHandle handles[2];
	for (int i = 0; i < 2; ++i)
	{
		NativeW3DTextureCandidate next;
		result |= Check(owners[i].CreateCandidate(descriptor, data, 2, &next) == RENDER_RESULT_OK &&
			owners[i].PublishCandidate(&next, 0) == RENDER_RESULT_OK &&
			owners[i].AcquireForSampling(&handles[i]) == RENDER_RESULT_OK,
			"sprite binding has an independently owned texture");
	}
	NativeSortingRenderer reference;
	NativeSortedPass back;
	back.captured = true;
	back.identity = 11;
	back.viewport = RenderViewport(0, 0, 4, 4, 0, 1);
	{
		NativeSortingRenderer probeQueue;
		SpriteSink probeSink;
		probeSink.fail = false;
		packet.textures[0] = handles[0].resource;
		GameBoundingSphere sphere(1, 2, 3, 4);
		const auto queueSphere = [&](const unsigned short *input)
		{
			return probeQueue.QueueBackBufferSprites(resources, back.identity, back.target,
				back.viewport, state, packet, vertices, sizeof(vertices), input,
				sizeof(indices), &sphere);
		};
		sphere.radius = -1;
		result |= Check(queueSphere(indices) == RENDER_RESULT_INVALID_ARGUMENT && probeQueue.Empty(),
			"first sprite validates the supplied sorting sphere");
		sphere.radius = 1;
		result |= Check(queueSphere(indices) == RENDER_RESULT_OK, "first sphere retains the texture");
		sphere.radius = -1;
		result |= Check(queueSphere(indices) == RENDER_RESULT_INVALID_ARGUMENT,
			"shared texture never bypasses sorting sphere validation");
		sphere.radius = 1;
		const unsigned short bad[] = {0, 1, 3};
		result |= Check(queueSphere(bad) == RENDER_RESULT_OK &&
			probeQueue.Flush(probeSink) == RENDER_RESULT_INVALID_ARGUMENT && probeSink.trace.empty(),
			"shared indexed page validates the last R16 index before publishing");
		probeQueue.Clear();
		result |= Check(queueSphere(indices) == RENDER_RESULT_OK, "probe guard has an initial binding");
		bool replaced = false;
		device.onProbe = [&]()
		{
			probeQueue.Clear();
			back.viewport.x = 2;
			NativeSortedPass replacement;
			replacement.captured = true;
			replacement.identity = 88;
			replacement.viewport = back.viewport;
			replaced = probeQueue.Queue(state, packet, vertices, sizeof(vertices),
				indices, sizeof(indices), nullptr, &replacement) == RENDER_RESULT_OK;
		};
		result |= Check(queueSphere(indices) == RENDER_RESULT_OK && replaced &&
			probeQueue.Flush(probeSink, true) == RENDER_RESULT_OK && !probeQueue.Empty() &&
			probeSink.lastViewportX == 2 &&
			probeQueue.Flush(probeSink, true) == RENDER_RESULT_OK && probeQueue.Empty() &&
			probeSink.lastViewportX == 0,
			"replacement during a live probe preserves each pass's entry viewport");
		device.onProbe = {};
		back.viewport.x = 0;
	}
	{
		// One 512-quad range per page. Switch to a noncanonical R16
		// triangle on every second draw, then exceed the page budget.
		// Both kinds must survive late fallback and a partial sink failure.
		NativeSortingRenderer mixed, separate;
		SpriteSink observed, oracle;
		NativeDrawPacket large = packet;
		large.vertexStride = large.vertexLayout.stride = 44;
		large.vertexCount = 512 * 4;
		std::vector<float> payload(large.vertexCount * 11, 0.0f);
		std::vector<unsigned short> quads;
		const unsigned short pattern[] = {0, 1, 2, 2, 3, 0};
		for (unsigned short j = 0; j < large.vertexCount; j += 4)
			for (unsigned short offset : pattern)
				quads.push_back(static_cast<unsigned short>(j + offset));
		const GameBoundingSphere sphere(0, 0, 4, 1);
		const size_t vertexBytes = payload.size() * sizeof(float);
		for (unsigned int i = 0; i < 35; ++i)
		{
			const GameBoundingSphere *bounds = i % 2 ? &sphere : nullptr;
			large.indexCount = bounds ? 3U : static_cast<unsigned int>(quads.size());
			state.pipeline.shaderBits = i;
			payload.front() = static_cast<float>(i);
			payload.back() = static_cast<float>(i + 1);
			const size_t indexBytes = large.indexCount * sizeof(unsigned short);
			result |= Check(mixed.QueueBackBufferSprites(resources, back.identity,
				back.target, back.viewport, state, large, payload.data(), vertexBytes,
				quads.data(), indexBytes, bounds) == RENDER_RESULT_OK &&
				separate.Queue(state, large, payload.data(), vertexBytes, quads.data(),
					indexBytes, bounds, &back) == RENDER_RESULT_OK, "mixed page source admitted");
		}
		result |= Check(mixed.Flush(observed) == RENDER_RESULT_FAILED &&
			separate.Flush(oracle) == RENDER_RESULT_FAILED && observed.trace == oracle.trace,
			"cross-page binding reuse preserves accepted prefix, vertices and indices");
		observed.fail = oracle.fail = false;
		result |= Check(mixed.Flush(observed) == RENDER_RESULT_OK && mixed.Empty() &&
			separate.Flush(oracle) == RENDER_RESULT_OK && separate.Empty() &&
			observed.trace == oracle.trace, "mixed indexed and quad retries preserve all source ranges");
	}
	const auto appendSprite = [&](unsigned int i)
	{
		// Alternate odd/even list lengths, with a narrowing source range and
		// one-byte-unaligned indices. Stack inputs expire before each flush.
		Vertex source[4] = {};
		source[0].color = i;
		source[1].z = static_cast<float>((i % 5) / 2);
		source[3].color = ~i;
		NativeDrawPacket current = packet;
		current.minimumVertexIndex = i % 17 == 0 ? 2U : 0U;
		current.vertexCount = i % 3 == 0 ? 4U : 3U;
		current.indexCount = current.vertexCount == 4U ? 6U : 3U;
		current.vertexLayout.elements[15].semanticIndex = i % 19 == 0 ? i : 0U;
		unsigned short raw[] = {0, 1, 2, 2, 3, 0};
		for (auto &value : raw)
			value = static_cast<unsigned short>(value + current.minimumVertexIndex);
		unsigned char selected[sizeof(raw) + 1];
		std::memcpy(selected + 1, raw, sizeof(raw));
		const size_t bytes = current.indexCount * sizeof(unsigned short);
		const GameBoundingSphere sphere(0, 0, static_cast<float>(i % 7) - 3, i % 5 ? 1.0f : 0.0f);
		const GameBoundingSphere *bounds = i % 4 ? &sphere : nullptr;
		packet.textures[0] = handles[i % 2].resource;
		current.textures[0] = packet.textures[0];
		state.pipeline.shaderBits = 7 + (i % 3);
		state.constants.world.values[14] = static_cast<float>(i % 3);
		result |= Check(reference.Queue(state, current, source, sizeof(source),
			selected + 1, bytes, bounds, &back) == RENDER_RESULT_OK,
			"independent reference captures each original source");
		const unsigned int beforeProbes = device.probes;
		result |= Check(sorter.QueueBackBufferSprites(resources, back.identity, back.target,
			back.viewport, state, current, source, sizeof(source), selected + 1,
			bytes, bounds) == RENDER_RESULT_OK, "ordered sprite source accepted");
		return device.probes.load() - beforeProbes;
	};
	const unsigned int firstProbes = appendSprite(0);
	appendSprite(1);
	result |= Check(appendSprite(2) < firstProbes,
		"A/B/A shares validated pins despite alternating shader bits");
	packet.textures[1] = handles[1].resource; // bound even while absent in the presence mask
	result |= Check(appendSprite(4) >= firstProbes,
		"a change on a disabled but bound stage requires a new retention");
	for (unsigned int i = 5; i < 129; ++i)
		appendSprite(i);
	packet.textures[1] = GpuHandle(handles[1].resource.index(), handles[1].resource.generation() + 1);
	result |= Check(sorter.QueueBackBufferSprites(resources, back.identity, back.target,
		back.viewport, state, packet, vertices, sizeof(vertices), indices, sizeof(indices)) ==
		RENDER_RESULT_INVALID_ARGUMENT, "stale secondary binding fails without adding a source");
	packet.textures[1] = handles[1].resource;
	result |= Check(reference.Flush(expected) == RENDER_RESULT_FAILED &&
		sorter.Flush(actual) == RENDER_RESULT_FAILED && expected.trace == actual.trace,
		"equal depth geometry, bindings and order match through a partial failure");
	result |= Check(appendSprite(130) >= firstProbes, "a sealed retry prefix cannot lend pins");
	appendSprite(132);
	back.viewport.x = 1;
	result |= Check(appendSprite(134) >= firstProbes, "a viewport transition needs its own pins");
	++back.identity;
	result |= Check(appendSprite(136) >= firstProbes, "a new pass needs its own pins");
	appendSprite(138);
	result |= Check(owners[0].Reset() == RENDER_RESULT_OK && owners[1].Reset() == RENDER_RESULT_OK,
		"only admitted sprite intervals retain the sampled textures");
	expected.fail = actual.fail = false;
	for (int interval = 0; interval < 4; ++interval)
	{
		result |= Check(resources.IsValid(handles[0]) && resources.IsValid(handles[1]) &&
			reference.Flush(expected, true) == RENDER_RESULT_OK &&
			sorter.Flush(actual, true) == RENDER_RESULT_OK && expected.trace == actual.trace,
			"retry and independent tails preserve source order and texture lifetime");
	}
	result |= Check(sorter.Empty() && reference.Empty() &&
		!resources.IsValid(handles[0]) && !resources.IsValid(handles[1]),
		"last sprite interval releases all bindings");
	// Final pin retirement calls destroyResource synchronously. Reenter from
	// that backend boundary, after all sink callbacks have finished.
	enum Retirement { ClearAll, FlushAll, FlushMiddle, ReplaceMiddle, Shutdown };
	for (const Retirement mode : { ClearAll, FlushAll, FlushMiddle, ReplaceMiddle, Shutdown })
	{
		const bool middle = mode == FlushMiddle || mode == ReplaceMiddle;
		NativeW3DTextureOwner finalOwner;
		NativeW3DTextureCandidate next;
		NativeW3DTextureHandle handle;
		result |= Check(finalOwner.CreateCandidate(descriptor, data, 2, &next) == RENDER_RESULT_OK &&
			finalOwner.PublishCandidate(&next, 0) == RENDER_RESULT_OK &&
			finalOwner.AcquireForSampling(&handle) == RENDER_RESULT_OK,
			"final-pin callback fixture publishes a texture");
		auto instance = std::make_unique<NativeSortingRenderer>();
		NativeSortingRenderer &queue = *instance;
		NativeDrawPacket plain = packet;
		plain.texturePresenceMask = 0;
		plain.textures[0] = plain.textures[1] = GpuHandle();
		LegacyLogicalState plainState;
		const auto appendPlain = [&](unsigned int id, bool waiting = false)
		{
			NativeSortedPass pass;
			pass.captured = true;
			pass.identity = id;
			pass.viewport = back.viewport;
			plainState.pipeline.shaderBits = id;
			return queue.Queue(plainState, plain, vertices, sizeof(vertices), indices,
				sizeof(indices), nullptr, &pass, waiting);
		};
		if (middle)
			result |= Check(appendPlain(90, true) == RENDER_RESULT_OK, "waiting prefix admitted");
		packet.textures[0] = handle.resource;
		packet.textures[1] = GpuHandle();
		for (unsigned int i = 0; i < 2; ++i)
		{
			state.pipeline.shaderBits = 10 + i;
			result |= Check(queue.QueueBackBufferSprites(resources, 42, back.target,
				back.viewport, state, packet, vertices, sizeof(vertices), indices,
				sizeof(indices)) == RENDER_RESULT_OK, "two sources share the final pin");
		}
		if (middle)
			result |= Check(appendPlain(91) == RENDER_RESULT_OK, "ready tail admitted");
		result |= Check(finalOwner.Reset() == RENDER_RESULT_OK && resources.IsValid(handle),
			"the queued cohort alone owns the texture");
		const unsigned int prior = device.DestroyCount();
		bool called = false;
		device.onDestroy = [&]()
		{
			called = true;
			result |= Check(queue.Empty() == !middle, "only surviving work is visible during retirement");
			if (mode == Shutdown)
			{
				result |= Check(appendPlain(99) == RENDER_RESULT_INVALID_ARGUMENT,
					"a dying sorter refuses admission during backend cleanup");
				return;
			}
			if (mode == ReplaceMiddle)
				queue.Clear();
			// Force reallocation and reuse of the old cohort's indices.
			for (unsigned int i = 0; i < 32; ++i)
				result |= Check(appendPlain(100 + i) == RENDER_RESULT_OK, "cleanup callback admits new work");
		};
		class OrderSink : public NativeSortedGeometrySink
		{
		public:
			std::vector<unsigned int> seen;
			RenderResult SubmitNativeSortedBatch(const NativeSortedDraw *draws, unsigned int count,
				const void *, size_t, const void *, size_t, unsigned int *accepted) override
			{
				for (unsigned int i = 0; i < count; ++i) seen.push_back(draws[i].state.pipeline.shaderBits);
				*accepted = count;
				return RENDER_RESULT_OK;
			}
		} order;
		if (mode == ClearAll)
			queue.Clear();
		else if (mode == Shutdown)
			instance.reset();
		else
			result |= Check(queue.Flush(order, mode != ReplaceMiddle) == RENDER_RESULT_OK,
				"retirement completes without submitting a replacement queue");
		device.onDestroy = {};
		result |= Check(called && device.DestroyCount() == prior + 1 && !resources.IsValid(handle),
			"the final pin destroys the exact allocation once");
		if (mode == Shutdown) continue;
		result |= Check(!queue.Empty() && order.seen.size() == (mode == ClearAll ? 0U : 2U),
			"callback admissions survive the initiating operation");
		queue.ActivateMatchingPass(back.target, 90);
		result |= Check(queue.Flush(order) == RENDER_RESULT_OK && queue.Empty(), "the remaining queue drains");
		std::vector<unsigned int> expectedOrder;
		if (mode != ClearAll) expectedOrder = { 10, 11 };
		if (mode == FlushMiddle) expectedOrder.insert(expectedOrder.end(), { 90, 91 });
		for (unsigned int i = 0; i < 32; ++i) expectedOrder.push_back(100 + i);
		result |= Check(order.seen == expectedOrder, "no acknowledged or discarded draw replays after reentry");
	}
	result |= Check(UnbindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK &&
		resources.Shutdown() == RENDER_RESULT_OK && host.Detach() == RENDER_RESULT_OK,
		"retention fixture releases all actual tokens before shutdown");
	// Exercise the real CPU command bindings. Arm a backend callback only
	// after draw validation, then inspect the packed bytes at the sink.
	class CpuOwner : public NativeW3D2
	{
	public:
		std::function<void()> arm;
		unsigned int callbacks = 0;
		SpriteSink *trace = nullptr;
		std::vector<unsigned char> vb;
		std::vector<unsigned short> ib;
		RenderResult QueueGameSortedTriangles(const LegacyLogicalState &logical,
			const NativeDrawPacket &source, const void *vertices, size_t vertexBytes,
			const void *indices, size_t indexBytes, const GameBoundingSphere *bounds) override
		{
			++callbacks;
			std::function<void()> callback;
			callback.swap(arm);
			if (callback) callback();
			return NativeW3D2::QueueGameSortedTriangles(logical, source, vertices, vertexBytes,
				indices, indexBytes, bounds);
		}
		RenderResult SubmitNativeSortedPassRuns(const NativeSortedPass &pass, const NativeSortedBatch &batch,
			const void *vertices, size_t vertexBytes, const void *indices, size_t indexBytes,
			unsigned int *accepted) override
		{
			if (trace)
				return trace->SubmitNativeSortedPassRuns(pass, batch, vertices, vertexBytes,
					indices, indexBytes, accepted);
			const auto *v = static_cast<const unsigned char *>(vertices);
			const auto *i = static_cast<const unsigned short *>(indices);
			vb.assign(v, v + vertexBytes);
			ib.assign(i, i + indexBytes / sizeof(unsigned short));
			*accepted = batch.drawCount;
			return RENDER_RESULT_OK;
		}
	} cpu;
	if (cpu.AttachBackend(&device, device.immediateContext()) != RENDER_RESULT_OK)
		return result | Check(false, "CPU binding fixture attaches the native owner");
	NativeW3DTextureHandle texture;
	result |= Check(cpu.Resources().CreateTexture(descriptor, data, 2, &texture) == RENDER_RESULT_OK &&
		cpu.SetGameViewport(RenderViewport(0, 0, 4, 4, 0, 1)) == RENDER_RESULT_OK &&
		cpu.Renderer().BeginFrame() == RENDER_RESULT_OK, "CPU binding fixture opens a frame");
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	const float initialVertices[] = {1, 0, 0, 2, 0, 0, 3, 0, 0};
	const float nextVertices[18] = {4, 0, 0, 5, 0, 0, 6, 0, 0};
	const unsigned short reversed[] = {2, 1, 0, 2, 0, 1};
	const auto bindCpu = [&](const float *v, const unsigned short *i, unsigned int count)
	{
		GameRenderCommand bind = {};
		bind.type = GAME_RENDER_COMMAND_SET_VERTEX_BUFFER;
		bind.value0 = GAME_VERTEX_XYZ;
		bind.value1 = 3 * sizeof(float);
		bind.value3 = count;
		bind.input = v;
		bind.inputBytes = count * bind.value1;
		if (cpu.ExecuteGameRenderCommand(bind) != RENDER_RESULT_OK) return false;
		bind = {};
		bind.type = GAME_RENDER_COMMAND_SET_INDEX_BUFFER;
		bind.value0 = RENDER_FORMAT_R16_UINT;
		bind.value2 = count;
		bind.input = i;
		bind.inputBytes = count * sizeof(unsigned short);
		return cpu.ExecuteGameRenderCommand(bind) == RENDER_RESULT_OK;
	};
	for (bool shared : {false, true})
	{
		GameRenderCommand draw = {};
		draw.type = GAME_RENDER_COMMAND_SET_TEXTURE;
		if (shared)
			draw.resource0 = {texture.resource.index(), texture.resource.generation()};
		result |= Check(cpu.ExecuteGameRenderCommand(draw) == RENDER_RESULT_OK &&
			bindCpu(initialVertices, indices, 3), "CPU binding fixture captures an initial pair");
		const GameBoundingSphere sphere(0, 0, 0, 1);
		draw = {};
		draw.type = GAME_RENDER_COMMAND_DRAW_SORTED_TRIANGLES;
		draw.value1 = 1;
		draw.value3 = 3;
		draw.boundingSphere = &sphere;
		if (shared)
			result |= Check(cpu.ExecuteGameRenderCommand(draw) == RENDER_RESULT_OK, "prime sprite pins");
		bool rebound = false;
		const auto replace = [&]() { rebound = bindCpu(nextVertices, reversed, shared ? 6U : 3U); };
		cpu.arm = [&]()
		{
			// Ordinary path rebinds in the owner check. For a shared pass
			// defer until the following live retained-texture probe.
			if (shared) device.onProbe = [&]() { device.onProbe = replace; };
			else device.onProbe = replace;
		};
		result |= Check(cpu.ExecuteGameRenderCommand(draw) == RENDER_RESULT_OK && rebound &&
			cpu.FlushGameSortedTriangles() == RENDER_RESULT_OK &&
			cpu.vb.size() == sizeof(initialVertices) * (shared ? 2U : 1U) &&
			!std::memcmp(cpu.vb.data(), initialVertices, sizeof(initialVertices)) &&
			(!shared || !std::memcmp(cpu.vb.data() + sizeof(initialVertices), initialVertices, sizeof(initialVertices))) &&
			cpu.ib == (shared ? std::vector<unsigned short>{0, 1, 2, 3, 4, 5} :
				std::vector<unsigned short>{0, 1, 2}),
			"reentrant same-size or growing binds preserve the admitted CPU draw");
		device.onProbe = {};
		result |= Check(cpu.ExecuteGameRenderCommand(draw) == RENDER_RESULT_OK &&
			cpu.FlushGameSortedTriangles() == RENDER_RESULT_OK &&
			cpu.vb.size() == sizeof(initialVertices) && !std::memcmp(cpu.vb.data(), nextVertices, sizeof(initialVertices)) &&
			cpu.ib == std::vector<unsigned short>{2, 1, 0}, "the next CPU draw sees both replacements");
	}
#ifdef _WIN64
	// The identity transforms let the ordinary UP command serve as an
	// independent oracle for the snapshot command, including virtual calls.
	result |= Check(cpu.SetGameWorldMatrix(RenderMatrix4()) == RENDER_RESULT_OK &&
		cpu.SetGameViewMatrix(RenderMatrix4()) == RENDER_RESULT_OK, "seed identity particle camera");
	struct ParticleVertex
	{
		float x, y, z;
		unsigned int tail[8];
	};
	static_assert(sizeof(ParticleVertex) == 44);
	const auto emit = [&](bool snapshot, unsigned int tag, unsigned int quads,
		bool mutate = false)
	{
		std::vector<ParticleVertex> points(quads * 4);
		std::vector<unsigned short> corners(quads * 6);
		for (unsigned int q = 0; q < quads; ++q)
		{
			const unsigned short first = static_cast<unsigned short>(q * 4);
			for (unsigned int k = 0; k < 4; ++k)
				points[first + k] = {float(tag), float(first + k), float((tag + q) % 11), {tag, q, k}};
			auto *out = corners.data() + q * 6;
			out[0] = out[5] = first;
			out[1] = first + 1;
			out[2] = out[3] = first + 2;
			out[4] = first + 3;
		}
		bool changed = false;
		if (mutate)
		{
			cpu.arm = [&]() {
				device.onProbe = [&]() {
					std::swap(corners[0], corners[1]);
					changed = true;
				};
			};
		}
		const GameSortedIndexedTrianglesUPData up = {points.data(), points.size() * sizeof(ParticleVertex),
			corners.data(), corners.size() * sizeof(unsigned short), RenderMatrix4()};
		const auto submitted = cpu.DrawGameSortedIndexedUP(2 * quads, 4 * quads, sizeof(ParticleVertex),
			GAME_VERTEX_XYZNDUV2, up, snapshot);
		cpu.arm = {};
		device.onProbe = {};
		return submitted == RENDER_RESULT_OK && changed == mutate;
	};
	enum ParticleCase { Growth, Reentry, ModifiedIndices };
	for (ParticleCase scenario : {Growth, Reentry, ModifiedIndices})
	{
		SpriteSink observed, referenceTrace;
		observed.fail = referenceTrace.fail = false;
		unsigned int expectedProbes = 0;
		for (bool snapshot : {true, false})
		{
			const auto before = NativeW3DRecoveryTestAccess::ParticleAppends(cpu);
			const auto probes = device.probes.load();
			cpu.callbacks = 0;
			cpu.trace = snapshot ? &observed : &referenceTrace;
			// A cold texture is often bound by an unleased source first.
			bool ok = emit(snapshot && scenario != Growth, 0, 1);
			unsigned int total = 1;
			if (scenario == Growth)
			{
				// Exercise queue reallocations, page boundaries and the largest
				// canonical prefix. UP input storage dies before every flush.
				for (unsigned int i = 1; i <= 170; ++i)
				{
					if (i == 20 || i == 90)
					{
						// Even an unused stage must change the retained binding.
						GameRenderCommand extra = {};
						extra.type = GAME_RENDER_COMMAND_SET_TEXTURE;
						extra.value0 = 1;
						if (i == 20)
							extra.resource0 = {texture.resource.index(), texture.resource.generation()};
						ok &= cpu.ExecuteGameRenderCommand(extra) == RENDER_RESULT_OK;
					}
					const unsigned int count = i == 100 ? 512 : 1 + i % 7;
					total += count;
					ok &= emit(snapshot, i, count);
				}
			}
			else if (scenario == Reentry)
			{
				bool nested = false;
				cpu.arm = [&]() {
					device.onProbe = [&]() {
						device.onProbe = [&]() { nested = emit(snapshot, 3, 2); };
					};
				};
				ok &= emit(snapshot, 2, 1) && nested;
				total += 3;
			}
			else
			{
				ok &= emit(snapshot, 4, 1, true);
				++total;
			}
			const auto appended = NativeW3DRecoveryTestAccess::ParticleAppends(cpu) - before;
			result |= Check(snapshot && scenario == Growth ? appended > 100 : appended == 0,
				"warm particle admission requires live exclusive state, queue revision and canonical indices");
			const auto flushed = cpu.FlushGameSortedTriangles();
			result |= Check(ok && flushed == RENDER_RESULT_OK &&
				cpu.trace->totalVertexBytes == total * 4 * sizeof(ParticleVertex) &&
				cpu.trace->totalIndexBytes == total * 6 * sizeof(unsigned short) &&
				cpu.callbacks == (scenario == Growth ? 171U : scenario == Reentry ? 3U : 2U),
				"particle admission keeps every source, virtual callback and triangle");
			cpu.trace = nullptr;
			if (snapshot)
				expectedProbes = device.probes.load() - probes;
			else
				result |= Check(observed.trace == referenceTrace.trace &&
					expectedProbes == device.probes.load() - probes,
					"ordinary UP and leased particles preserve order, packed bytes, bindings and backend probes");
		}
	}
#endif
	GameRenderCommand unbind = {};
	unbind.type = GAME_RENDER_COMMAND_SET_TEXTURE;
	result |= Check(cpu.ExecuteGameRenderCommand(unbind) == RENDER_RESULT_OK &&
		cpu.Renderer().EndFrame(false) == RENDER_RESULT_OK &&
		cpu.Renderer().FinalizeEndedFrame(false) == RENDER_RESULT_OK &&
		cpu.Resources().Destroy(texture.resource) && cpu.Shutdown() == RENDER_RESULT_OK,
		"CPU binding fixture releases the borrowed backend");
	return result;
}

int TestRigidFailureDestructorRetirement()
{
	using namespace rts::render;
	class StickyFailureOwner : public IGameRenderClientNativeOwner
	{
	public:
		explicit StickyFailureOwner(NativeW3DResources &resources) :
			table(resources), sticky(false), failure(RENDER_RESULT_FAILED), liveAtBarrier(0),
			leaseOutput(0), clearedOutputsAtBarrier(0), sourceQueries(0) {}
		bool IsInitialized() const override { return true; }
		bool IsOperational() const override { return true; }
		GameRenderTargetKind ActiveRenderTargetKind() const override
			{ return GAME_RENDER_TARGET_BACK_BUFFER; }
		RenderResult FlushGameRigidDraws() override
		{
			if (!sticky) return RENDER_RESULT_OK;
			if (table.IsValid(watched)) ++liveAtBarrier;
			if (leaseOutput != 0 && !leaseOutput->isValid()) ++clearedOutputsAtBarrier;
			return failure;
		}
		RenderResult GetGameActiveColorTargetInfo(RenderBackBufferInfo *info, GpuHandle *source) const override
		{
			++sourceQueries;
			if (info == 0 || source == 0) return RENDER_RESULT_INVALID_ARGUMENT;
			*info = RenderBackBufferInfo();
			info->width = info->height = 4;
			info->format = RENDER_FORMAT_R8G8B8A8_UNORM; info->multisampleCount = 1;
			*source = GpuHandle(); // Back buffer is distinct from the watched texture.
			return RENDER_RESULT_OK;
		}
		NativeW3DResources &table;
		GpuHandle watched;
		bool sticky;
		RenderResult failure;
		unsigned int liveAtBarrier;
		NativeW3DGpuContentLease *leaseOutput;
		unsigned int clearedOutputsAtBarrier;
		mutable unsigned int sourceQueries;
	};
	int result = 0;
	for (unsigned int mode = 0; mode < 3; ++mode)
	{
		FakeRenderDevice device;
		NativeW3DResourceHost host(8);
		NativeW3DResources resources(16);
		result |= Check(host.Attach(&device, device.immediateContext()) == RENDER_RESULT_OK &&
			resources.BindHost(&host) == RENDER_RESULT_OK &&
			BindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK,
			"sticky rigid failure texture fixture binds a real cleanup table");
		StickyFailureOwner gameOwner(resources);
		IGameRenderClientNativeOwner *previous = GetGameRenderClientNativeOwner();
		SetGameRenderClientNativeOwner(&gameOwner);
		unsigned char top[64] = {}, lower[16] = {};
		TextureSubresourceData data[2];
		MakeCpuData(top, lower, data);
		const unsigned int destroyedBefore = device.DestroyCount();
		{
			NativeW3DTextureOwner owner;
			NativeW3DTextureCandidate candidate;
			// Published cases must pass destination preflight to reach the sticky barrier.
			TextureDescriptor copyDescriptor = MakeCpuDescriptor(); copyDescriptor.mipCount = 1;
			result |= Check(owner.CreateCandidate(copyDescriptor, data, 1,
				&candidate) == RENDER_RESULT_OK, "sticky fixture creates a real owned candidate");
			gameOwner.watched = candidate.Handle().resource;
			if (mode != 0)
				result |= Check(owner.PublishCandidate(&candidate, 0) == RENDER_RESULT_OK,
					"sticky fixture transfers the actual ticket to a publication");
			gameOwner.sticky = true;
			NativeW3DGpuContentLease staleLease;
			staleLease.resource = gameOwner.watched;
			staleLease.attachmentGeneration = 1;
			staleLease.backendEpoch = 1;
			staleLease.authorityEpoch = 1;
			result |= Check(staleLease.isValid(), "sticky lease-output fixture starts with a nonempty prior token");
			NativeW3DGpuContentLease outputLease = staleLease;
			gameOwner.leaseOutput = &outputLease;
			result |= Check(owner.PublishOutputWrite(NativeW3DSurfaceHandle(), &outputLease) ==
				RENDER_RESULT_FAILED && !outputLease.isValid(),
				"failed rigid barrier clears the publication output lease before returning");
			result |= Check(gameOwner.clearedOutputsAtBarrier == 1 && gameOwner.sourceQueries == 0,
				"output publication reaches the sticky barrier with a cleared lease before any source query");
			NativeW3DTextureDescription before, after;
			result |= Check(resources.DescribeTexture(gameOwner.watched, &before) == RENDER_RESULT_OK,
				"sticky copy fixture snapshots watched allocation authority");
			outputLease = staleLease;
			const unsigned int barriersBefore = gameOwner.liveAtBarrier;
			const unsigned int copiesBefore = device.CopyCount(), refreshesBefore = device.RefreshCount();
			const RenderResult copyResult = owner.CopyActiveColorTarget(&outputLease);
			result |= Check(copyResult == RENDER_RESULT_FAILED && !outputLease.isValid() &&
				resources.IsValid(gameOwner.watched) && device.DestroyCount() == destroyedBefore &&
				device.CopyCount() == copiesBefore && device.RefreshCount() == refreshesBefore &&
				resources.DescribeTexture(gameOwner.watched, &after) == RENDER_RESULT_OK &&
				after.authority == before.authority && after.authorityEpoch == before.authorityEpoch &&
				gameOwner.failure == RENDER_RESULT_FAILED,
				"rejected copy clears its lease without backend mutation or authority/retirement change");
			if (mode == 0)
				result |= Check(gameOwner.liveAtBarrier == barriersBefore &&
					gameOwner.clearedOutputsAtBarrier == 1 && gameOwner.sourceQueries == 0,
					"unpublished texture rejects before source query or sticky barrier without draining");
			else
				result |= Check(gameOwner.liveAtBarrier == barriersBefore + 1 &&
					gameOwner.clearedOutputsAtBarrier == 2 && gameOwner.sourceQueries == 1,
					"published valid copy preflights its source then reaches sticky barrier with cleared lease");
			gameOwner.leaseOutput = 0;
			if (mode == 2) device.FailDestroy(true);
		} // Candidate and published owner destruct while the barrier stays failed.
		result |= Check(gameOwner.liveAtBarrier != 0 &&
			gameOwner.failure == RENDER_RESULT_FAILED &&
			!resources.IsValid(gameOwner.watched),
			"failed rigid barrier precedes mandatory retirement and retains its original failure");
		result |= Check(device.DestroyCount() == destroyedBefore + (mode == 2 ? 0U : 1U),
			"candidate/publication destructors retire once or transfer the failed exact slot");
		SetGameRenderClientNativeOwner(previous);
		result |= Check(UnbindNativeW3DTextureResources(&resources) == RENDER_RESULT_OK,
			"sticky failure fixture unbinds publication without a stranded candidate");
		if (mode == 2)
		{
			result |= Check(resources.Shutdown() == RENDER_RESULT_FAILED && device.LiveCount() == 1,
				"rejected backend destruction remains reachable as a table-owned retired slot");
			device.FailDestroy(false);
		}
		result |= Check(resources.Shutdown() == RENDER_RESULT_OK && device.LiveCount() == 0 &&
			device.DestroyCount() == destroyedBefore + 1 &&
			resources.BindHost(&host) == RENDER_RESULT_OK && resources.Shutdown() == RENDER_RESULT_OK &&
			host.Detach() == RENDER_RESULT_OK,
			"sticky failure destructors leave no orphan ticket blocking shutdown or rebind");
	}
	return result;
}

int main(int argc, char **argv)
{
#ifdef _WIN64
	// Exercise both ordinary pages and the contiguous arena across the two
	// existing test invocations, before the first sorted command is admitted.
	if (_putenv_s("RTS_PARTICLE_ADMISSION", "1") != 0 ||
		(argc == 2 && std::strcmp(argv[1], "--deferred-texture-retention-cpu") == 0 &&
			!std::getenv("RTS_SORTED_PACK") && _putenv_s("RTS_SORTED_PACK", "1") != 0))
		return 1;
#endif
	if (argc == 2 && std::strcmp(argv[1], "--rigid-failure-retirement-cpu") == 0)
		return TestRigidFailureDestructorRetirement();
	if (argc == 2 && std::strcmp(argv[1], "--deferred-texture-retention-cpu") == 0)
		return TestDeferredTextureRetentionCpu();
	return TestNeutralTextureOwnership() |
		TestRigidFailureDestructorRetirement() |
		TestDeferredTextureRetentionCpu() |
		TestNativeD3D11RetirementFault() |
		TestLateRegistryTicketLifetime() |
		TestQueuedCleanupRecoveryFailure() |
		TestFailedRecoveryTicketLifetime() |
		TestForeignFacadeTerminalRecoveryCleanup();
}
