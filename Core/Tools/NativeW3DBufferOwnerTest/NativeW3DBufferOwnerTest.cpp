#include "nativew3dbufferowner.h"
#include "Lib/HeightMapDynamicLightKernel.h"
#include "nativew3dbuffercompat.h"
#include "dx8indexbuffer.h"
#include "dx8vertexbuffer.h"
#include "WW3D2/NativeW3DMeshCapacity.h"
#include "Renderer/NativeW3DRenderer.h"
#include "Renderer/RenderGameClientNative.h"
#include "nativew3dline.h"
#if defined(_WIN64)
#include "WW3D2/ParticleSlots.h"
#include "WW3D2/NativeQuadPack.h"
#include "WWLib/hashtemplate.h"
#include <thread>
#endif
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
#include "Renderer/ThreadedRenderDevice.h"
#include <memory>
#include "Renderer/NativeBufferUpload.h"
#include "Lib/JobSystem.h"
#if defined(_M_X64) || defined(__x86_64__)
#include "WW3D2/NativeSkinPacking.h"
#endif
#endif

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits.h>
#include <new>
#include <vector>

namespace rts
{
namespace render
{
struct NativeW3DBufferOwnerTestAccess
{
	static size_t StagingCapacity(const NativeW3DBufferOwner &owner)
	{
		return owner.m_stagingCapacity;
	}
	static size_t WrittenEnd(const NativeW3DBufferOwner &owner)
	{
		return owner.m_authoritativeWrittenEnd;
	}
	static unsigned char *StagingData(NativeW3DBufferOwner &owner)
	{
		return owner.m_staging;
	}
	static const unsigned char *AuthoritativeData(const NativeW3DBufferOwner &owner)
	{
		return owner.AuthoritativeData();
	}
	static NativeBufferUpload *ActiveUpload(const NativeW3DBufferOwner &owner)
	{
		return owner.m_activeUpload;
	}
	static unsigned char *BeginSkin(NativeW3DBufferOwner &owner,
		const void *staging, size_t offset, size_t bytes)
	{
		return owner.TryBeginSkinPage(staging, offset, bytes);
	}
	static RenderResult FinishSkin(NativeW3DBufferOwner &owner)
	{
		return owner.UnlockImpl(true);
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

int RunStaticMeshIndexCountContract()
{
	using namespace rts::render;
	unsigned int requiredIndexCount = 1;
	int result = 0;
	result |= Check(ComputeStaticMeshIndexCount(21845, 0, 1,
		&requiredIndexCount) && requiredIndexCount == 65535U,
		"static mesh admission accepts exactly 65,535 indices");
	requiredIndexCount = 1;
	result |= Check(ComputeStaticMeshIndexCount(21844, 1, 1,
		&requiredIndexCount) && requiredIndexCount == 65535U,
		"static mesh admission includes gap polygons in the exact capacity boundary");
	requiredIndexCount = 1;
	result |= Check(!ComputeStaticMeshIndexCount(21846, 0, 1,
		&requiredIndexCount) && requiredIndexCount == 0,
		"static mesh admission rejects 65,538 indices before narrowing");
	requiredIndexCount = 1;
	result |= Check(ComputeStaticMeshIndexCount(10922, 0, 2,
		&requiredIndexCount) && requiredIndexCount == 65532U,
		"static mesh admission accepts a representable two-pass count");
	requiredIndexCount = 1;
	result |= Check(!ComputeStaticMeshIndexCount(10923, 0, 2,
		&requiredIndexCount) && requiredIndexCount == 0,
		"static mesh admission rejects 65,538 indices across two passes");
	requiredIndexCount = 1;
	result |= Check(!ComputeStaticMeshIndexCount(-1, 0, 1,
		&requiredIndexCount) && requiredIndexCount == 0,
		"static mesh admission rejects a negative model polygon count");
	requiredIndexCount = 1;
	result |= Check(!ComputeStaticMeshIndexCount(1, 0, -1,
		&requiredIndexCount) && requiredIndexCount == 0,
		"static mesh admission rejects a negative pass count");
	requiredIndexCount = 1;
	result |= Check(!ComputeStaticMeshIndexCount(1, UINT_MAX, 1,
		&requiredIndexCount) && requiredIndexCount == 0,
		"static mesh admission rejects polygon-count addition overflow");
	requiredIndexCount = 1;
	result |= Check(!ComputeStaticMeshIndexCount(INT_MAX, 1, 0,
		&requiredIndexCount) && requiredIndexCount == 0,
		"static mesh admission rejects a polygon total that cannot fit signed category counts");
	requiredIndexCount = 1;
	result |= Check(!ComputeStaticMeshIndexCount(INT_MAX, 0, INT_MAX,
		&requiredIndexCount) && requiredIndexCount == 0,
		"static mesh admission rejects multiplicative overflow by capacity");
	return result;
}

int RunNativeBufferPublicationContract()
{
	unsigned char byte = 0x5a;
	DX8VertexBufferClass *opaqueBuffer =
		reinterpret_cast<DX8VertexBufferClass *>(&byte);
	const unsigned int binding = RENDER_BUFFER_VERTEX;
	const RenderBufferUpdateMode mode = RENDER_BUFFER_UPDATE_NO_OVERWRITE;
	int result = 0;

	// NativeW3DBufferOwner::Unlock is authoritative for the upload.  This
	// compatibility notification must validate its old call shape without
	// allocating or dereferencing a native buffer.
	result |= Check(!Publish_Render_Buffer_Change(nullptr, binding, &byte,
		sizeof(byte), 0, mode, 7),
		"native publication rejects a null buffer");
	result |= Check(!Publish_Render_Buffer_Change(opaqueBuffer, binding,
		nullptr, sizeof(byte), 0, mode, 7),
		"native publication rejects null source data");
	result |= Check(!Publish_Render_Buffer_Change(opaqueBuffer, binding,
		&byte, 0, 0, mode, 7),
		"native publication rejects an empty source range");
	result |= Check(Publish_Render_Buffer_Change(opaqueBuffer, binding,
		&byte, sizeof(byte), 3, mode, 7),
		"native publication accepts a valid compatibility notification");
	return result;
}

class FakeRenderDevice;

class FakeRenderContext : public IRenderContext
{
public:
	explicit FakeRenderContext(FakeRenderDevice *device) :
		m_device(device), m_drawCount(0) {}

	RenderResult beginFrame() override { return RENDER_RESULT_OK; }
	RenderResult updateBuffer(GpuHandle buffer, const void *data,
		size_t byteCount, size_t destinationOffset,
		RenderBufferUpdateMode mode) override;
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
		{ ++m_drawCount; return RENDER_RESULT_UNSUPPORTED; }
	RenderResult drawIndexed(unsigned int, unsigned int, int) override
		{ ++m_drawCount; return RENDER_RESULT_UNSUPPORTED; }
	RenderResult endFrame() override { return RENDER_RESULT_OK; }
	unsigned int DrawCount() const { return m_drawCount; }

private:
	FakeRenderDevice *m_device;
	unsigned int m_drawCount;
};

class FakeRenderDevice : public IRenderDevice
{
public:
	struct Buffer
	{
		Buffer() : live(false), handle(), descriptor(), bytes() {}
		bool live;
		GpuHandle handle;
		BufferDescriptor descriptor;
		std::vector<unsigned char> bytes;
	};

	FakeRenderDevice() : m_allocator(16), m_context(this), m_operational(true),
		m_failCreate(false), m_failUpdate(false), m_failDestroy(false),
		m_failCreateAttempt(0),
		m_failUpdateAttempt(0), m_createAttemptCount(0), m_updateAttemptCount(0),
		m_createCount(0), m_destroyCount(0), m_updateCount(0), m_lastOffset(0),
		m_lastBytes(0), m_lastMode(RENDER_BUFFER_UPDATE_PRESERVE), m_buffers(16)
	{
	}

	RenderBackend backend() const override { return RENDER_BACKEND_D3D11; }
	bool isOperational() const override { return m_operational; }
	RenderResult initialize(const RenderDeviceParameters &) override
		{ return RENDER_RESULT_INVALID_ARGUMENT; }
	void shutdown() override { m_operational = false; }
	IRenderContext *immediateContext() override { return &m_context; }
	RenderResult createBuffer(const BufferDescriptor &descriptor,
		const void *initialData, size_t initialDataBytes, GpuHandle *buffer) override
	{
		if (buffer == nullptr)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		*buffer = GpuHandle();
		++m_createAttemptCount;
		if (m_failCreate || m_createAttemptCount == m_failCreateAttempt)
		{
			m_failCreateAttempt = 0;
			return RENDER_RESULT_FAILED;
		}
		if (!m_operational || descriptor.byteCount == 0 ||
			(initialDataBytes != 0 && (initialData == nullptr ||
			 initialDataBytes != descriptor.byteCount)))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		const GpuHandle created = m_allocator.allocate();
		if (!created.isValid() || created.index() >= m_buffers.size())
		{
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		Buffer &slot = m_buffers[created.index()];
		slot.live = true;
		slot.handle = created;
		slot.descriptor = descriptor;
		// Do not let a fake's zero-fill hide an owner that fails to establish the
		// initial image.  Real D3D11 dynamic buffers have undefined bytes when
		// created without initial data, so partial PRESERVE must be safe even
		// against a nonzero backend allocation.
		slot.bytes.assign(descriptor.byteCount, initialData == nullptr ? 0xA5 : 0);
		if (initialData != nullptr)
		{
			std::memcpy(slot.bytes.data(), initialData, initialDataBytes);
		}
		++m_createCount;
		*buffer = created;
		return RENDER_RESULT_OK;
	}
	RenderResult createTexture(const TextureDescriptor &,
		const TextureSubresourceData *, unsigned int, GpuHandle *) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult refreshTexture(GpuHandle, const TextureDescriptor &,
		const TextureSubresourceData *, unsigned int) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult copyActiveColorTargetToTexture(GpuHandle) override
		{ return RENDER_RESULT_UNSUPPORTED; }
	bool destroyResource(GpuHandle resource) override
	{
		if (m_failDestroy)
		{
			return false;
		}
		Buffer *slot = Find(resource);
		if (slot == nullptr || !m_allocator.release(resource))
		{
			return false;
		}
		slot->live = false;
		slot->bytes.clear();
		++m_destroyCount;
		return true;
	}
	RenderResult recoverDevice() override
	{
		m_operational = true;
		for (size_t index = 0; index < m_buffers.size(); ++index)
		{
			Buffer &slot = m_buffers[index];
			if (slot.live && !slot.bytes.empty())
			{
				std::memset(&slot.bytes[0], 0, slot.bytes.size());
			}
		}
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
		if (count == nullptr)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		*count = 0;
		return RENDER_RESULT_OK;
	}
	RenderResult reportDebugLiveObjects() override { return RENDER_RESULT_OK; }

	RenderResult Update(GpuHandle handle, const void *data, size_t byteCount,
		size_t destinationOffset, RenderBufferUpdateMode mode)
	{
		++m_updateAttemptCount;
		if (m_failUpdate || m_updateAttemptCount == m_failUpdateAttempt)
		{
			m_failUpdateAttempt = 0;
			return RENDER_RESULT_FAILED;
		}
		Buffer *slot = Find(handle);
		if (slot == nullptr || data == nullptr || byteCount == 0 ||
			destinationOffset > slot->bytes.size() ||
			byteCount > slot->bytes.size() - destinationOffset ||
			(mode == RENDER_BUFFER_UPDATE_DISCARD && destinationOffset != 0))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		std::memcpy(slot->bytes.data() + destinationOffset, data, byteCount);
		++m_updateCount;
		m_lastOffset = destinationOffset;
		m_lastBytes = byteCount;
		m_lastMode = mode;
		return RENDER_RESULT_OK;
	}

	void FailCreate(bool fail) { m_failCreate = fail; }
	void FailUpdate(bool fail) { m_failUpdate = fail; }
	void FailDestroy(bool fail) { m_failDestroy = fail; }
	void FailCreateOnAttempt(unsigned int attempt)
		{ m_failCreateAttempt = attempt; }
	void FailUpdateOnAttempt(unsigned int attempt)
		{ m_failUpdateAttempt = attempt; }
	unsigned int CreateAttemptCount() const { return m_createAttemptCount; }
	unsigned int UpdateAttemptCount() const { return m_updateAttemptCount; }
	unsigned int CreateCount() const { return m_createCount; }
	unsigned int DestroyCount() const { return m_destroyCount; }
	unsigned int UpdateCount() const { return m_updateCount; }
	unsigned int DrawCount() const { return m_context.DrawCount(); }
	size_t LastOffset() const { return m_lastOffset; }
	size_t LastBytes() const { return m_lastBytes; }
	RenderBufferUpdateMode LastMode() const { return m_lastMode; }
	unsigned int LiveCount() const { return m_allocator.liveCount(); }
	bool BufferEquals(GpuHandle handle, const void *bytes,
		size_t byteCount) const
	{
		const Buffer *slot = Find(handle);
		return slot != nullptr && bytes != nullptr &&
			slot->bytes.size() == byteCount &&
			std::memcmp(&slot->bytes[0], bytes, byteCount) == 0;
	}

private:
	Buffer *Find(GpuHandle handle)
	{
		if (!handle.isValid() || handle.index() >= m_buffers.size())
		{
			return nullptr;
		}
		Buffer &slot = m_buffers[handle.index()];
		return slot.live && slot.handle == handle ? &slot : nullptr;
	}
	const Buffer *Find(GpuHandle handle) const
	{
		if (!handle.isValid() || handle.index() >= m_buffers.size())
		{
			return nullptr;
		}
		const Buffer &slot = m_buffers[handle.index()];
		return slot.live && slot.handle == handle ? &slot : nullptr;
	}

	GpuHandleAllocator m_allocator;
	FakeRenderContext m_context;
	bool m_operational;
	bool m_failCreate;
	bool m_failUpdate;
	bool m_failDestroy;
	unsigned int m_failCreateAttempt;
	unsigned int m_failUpdateAttempt;
	unsigned int m_createAttemptCount;
	unsigned int m_updateAttemptCount;
	unsigned int m_createCount;
	unsigned int m_destroyCount;
	unsigned int m_updateCount;
	size_t m_lastOffset;
	size_t m_lastBytes;
	RenderBufferUpdateMode m_lastMode;
	std::vector<Buffer> m_buffers;
};

RenderResult FakeRenderContext::updateBuffer(GpuHandle buffer,
	const void *data, size_t byteCount, size_t destinationOffset,
	RenderBufferUpdateMode mode)
{
	return m_device->Update(buffer, data, byteCount, destinationOffset, mode);
}

void Fill(void *data, size_t byteCount, unsigned char value)
{
	std::memset(data, value, byteCount);
}

#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
struct StreamReceipt
{
	std::vector<std::vector<unsigned char>> writes;
	std::vector<const void *> addresses;
	bool fail = false;
};

class StreamBackend : public FakeRenderDevice
{
public:
	explicit StreamBackend(StreamReceipt &receipt) : m_receipt(receipt) {}
	RenderResult initialize(const RenderDeviceParameters &) override { return RENDER_RESULT_OK; }
	RenderResult updateBufferResource(GpuHandle handle, const void *source,
		size_t count, size_t offset, RenderBufferUpdateMode mode) override
	{
		const unsigned char *bytes = static_cast<const unsigned char *>(source);
		m_receipt.addresses.push_back(source);
		m_receipt.writes.emplace_back(bytes, bytes + count);
		if (m_receipt.fail) return RENDER_RESULT_FAILED;
		return Update(handle, source, count, offset, mode);
	}
private:
	StreamReceipt &m_receipt;
};

int RunUploadStreamCase(bool enabled, int pageTrial = -1, bool serial = false)
{
	StreamReceipt receipt;
	ThreadedRenderOptions options;
	options.uploadStream = enabled;
	options.streamPages = pageTrial == 1;
	options.serial = serial;
	if (pageTrial >= 0)
	{
		options.packetCopy = serial;
		options.packetAppend = serial;
	}
	options.resourceCapacity = 16;
	options.maxPacketBytes = 256 * 1024;
	std::unique_ptr<IRenderDevice> queue(CreateThreadedRenderDevice([](void *context) -> IRenderDevice * {
		return new StreamBackend(*static_cast<StreamReceipt *>(context));
	}, &receipt, options));
	IRenderDevice *device = queue.get();
	RenderDeviceParameters parameters;
	parameters.backend = RENDER_BACKEND_D3D11;
	if (!device || device->initialize(parameters) != RENDER_RESULT_OK)
	{
		return Check(false, "stream fixture starts the real threaded queue");
	}
	IRenderContext *context = device->immediateContext();
	NativeW3DResourceHost host(8);
	NativeW3DResources resources(16);
	NativeW3DBufferOwner owner;
	constexpr size_t block = 16 * 1024;
	BufferDescriptor descriptor;
	descriptor.byteCount = 3 * block;
	descriptor.stride = 4;
	descriptor.binding = RENDER_BUFFER_VERTEX;
	descriptor.usage = RENDER_USAGE_DYNAMIC;
	int result = Check(context && host.Attach(device, context) == RENDER_RESULT_OK &&
		resources.BindHost(&host) == RENDER_RESULT_OK &&
		BindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK &&
		owner.Create(descriptor) == RENDER_RESULT_OK, "stream owner initialized");
	auto writeRange = [&](size_t offset, size_t bytes, RenderBufferUpdateMode mode, unsigned char value) {
		void *out = nullptr;
		if (owner.LockForFullOverwrite(offset, bytes, mode, &out) != RENDER_RESULT_OK || !out)
			return false;
		Fill(out, bytes, value);
		const RenderResult accepted = owner.Unlock();
		Fill(out, bytes, 0xEE); // stale mutable view must not alias a queue or mirror
		return accepted == RENDER_RESULT_OK;
	};
	auto write = [&](size_t offset, RenderBufferUpdateMode mode, unsigned char value) {
		return writeRange(offset, block, mode, value);
	};
	auto finish = [&](RenderResult expected) {
		ThreadedRenderFrameCompletion completion;
		return context->endFrame() == RENDER_RESULT_OK &&
			SubmitThreadedRenderFrame(device, false) == RENDER_RESULT_OK &&
			DrainThreadedRenderDevice(device) == expected &&
			PollThreadedRenderCompletion(device, &completion) &&
			completion.result == expected && completion.resourceFailure == (expected != RENDER_RESULT_OK) &&
			resources.PublishThreadedCompletion(completion.sequence, completion.resourceFailure) == RENDER_RESULT_OK;
	};
	if (!result && pageTrial >= 0)
	{
		const bool pages = options.streamPages;
		GpuHandle handle;
		result |= Check(context->beginFrame() == RENDER_RESULT_OK &&
			writeRange(0, 16, RENDER_BUFFER_UPDATE_DISCARD, 21) &&
			!NativeW3DBufferOwnerTestAccess::ActiveUpload(owner) &&
			write(16, RENDER_BUFFER_UPDATE_NO_OVERWRITE, 22),
			"small discard followed by a substantial contiguous vertex append");
		const auto *first = NativeW3DBufferOwnerTestAccess::ActiveUpload(owner);
		const auto *prefix = owner.PeekDynamicPrefix(4, (block + 16) / 4, &handle);
		result |= Check(prefix && prefix[0] == 21 && prefix[15] == 21 &&
			prefix[16] == 22 && prefix[15 + block] == 22 &&
			(pages ? first && first->Data() == prefix && first->References() == 2 : !first),
			"promotion retains both the old prefix and a nonaliased appended range");

		void *view = nullptr;
		result |= Check(owner.Lock(0, 2 * block, RENDER_BUFFER_UPDATE_PRESERVE, &view) == RENDER_RESULT_OK &&
			view && static_cast<unsigned char *>(view)[0] == 21 &&
			static_cast<unsigned char *>(view)[block] == 22 &&
			static_cast<unsigned char *>(view)[block + 16] == 0,
			"replacement preserve seeds the exact image and logically zero suffix");
		if (view) Fill(view, 2 * block, 23);
		result |= Check(owner.Unlock() == RENDER_RESULT_OK, "covering preserve admitted");
		if (view) Fill(view, 2 * block, 0xEE);
		const auto *second = NativeW3DBufferOwnerTestAccess::ActiveUpload(owner);
		result |= Check(pages ? second && second != first && second->References() == 2 : !second,
			"covering preserve keeps the earlier pending image immutable");
		result |= Check(write(0, RENDER_BUFFER_UPDATE_PRESERVE, 24) &&
			!NativeW3DBufferOwnerTestAccess::ActiveUpload(owner), "short overlap still detaches");
		prefix = owner.PeekDynamicPrefix(4, 2 * block / 4, &handle);
		result |= Check(prefix && prefix[0] == 24 && prefix[block] == 23,
			"unmodified suffix survives stale-view writes and overlapping preserve");
		for (unsigned char value = 25; value <= 27; ++value)
			result |= Check(write(0, RENDER_BUFFER_UPDATE_DISCARD, value) &&
				NativeW3DBufferOwnerTestAccess::ActiveUpload(owner), "busy vertex ring advances");
		result |= Check(write(0, RENDER_BUFFER_UPDATE_DISCARD, 28) &&
			!NativeW3DBufferOwnerTestAccess::ActiveUpload(owner) &&
			NativeBufferUpload::BytesInUse() == (pages ? 5U : 3U) *
				(descriptor.byteCount + sizeof(NativeBufferUpload)) &&
			finish(RENDER_RESULT_OK) && receipt.writes.size() == 8,
			"the 256 KiB packet pin budget rejects a sixth 48 KiB page");
		for (unsigned i = 0; i < receipt.writes.size(); ++i)
			result |= Check(receipt.writes[i] == std::vector<unsigned char>(
				i == 0 ? 16 : (i == 2 ? 2 * block : block), static_cast<unsigned char>(21 + i)),
				"all admitted and copied bytes arrive in original order");
		ThreadedRenderMetrics metrics;
		result |= Check(GetThreadedRenderMetrics(device, &metrics) &&
			metrics.dynamicVertexBytes == 8 * block + 16 &&
			metrics.pagedVertexBytes == (pages ? 6U : 3U) * block &&
			metrics.pagedPreserveBytes == (pages ? 2 * block : 0),
			"page admission changes the measured copied fraction without changing logical bytes");

		// Cross a physical packet boundary without changing the logical
		// frame. Neither early retirement nor a page miss can reorder bytes.
		result |= Check(context->beginFrame() == RENDER_RESULT_OK, "split frame begins");
		for (unsigned char value = 29; value <= 46; ++value)
			result |= Check(write(0, RENDER_BUFFER_UPDATE_DISCARD, value), "split frame discard");
		result |= Check(finish(RENDER_RESULT_OK) && receipt.writes.size() == 26,
			"split frame completes once");
		for (unsigned i = 8; i < receipt.writes.size(); ++i)
			result |= Check(receipt.writes[i] == std::vector<unsigned char>(block,
				static_cast<unsigned char>(21 + i)), "no split packet sees another generation");
		if (!serial)
		{
			receipt.fail = true;
			result |= Check(context->beginFrame() == RENDER_RESULT_OK &&
				write(0, RENDER_BUFFER_UPDATE_PRESERVE, 47) &&
				owner.Lock(block, 4, RENDER_BUFFER_UPDATE_NO_OVERWRITE, &view) == RENDER_RESULT_OK &&
				finish(RENDER_RESULT_FAILED) && owner.Unlock() == RENDER_RESULT_FAILED &&
				owner.HasFailedMutation() && !owner.PeekDynamicPrefix(4, 1, &handle),
				"failed preserve revokes even a subsequent open lock");
			receipt.fail = false;
			result |= Check(context->beginFrame() == RENDER_RESULT_OK &&
				write(0, RENDER_BUFFER_UPDATE_DISCARD, 48) && finish(RENDER_RESULT_OK) &&
				receipt.writes.size() == 28 && receipt.writes.back() == std::vector<unsigned char>(block, 48),
				"discard recreates authority after failed preserve without replay");
		}
		// Two simultaneous page pins cost 48 + 144 KiB. Charging those
		// again on every alternation would force the fourth upload to copy.
		NativeW3DBufferOwner indices;
		BufferDescriptor ib = descriptor;
		ib.binding = RENDER_BUFFER_INDEX;
		ib.stride = 2;
		ib.byteCount = 9 * block;
		auto indexWrite = [&](size_t offset, unsigned char value) {
			void *data = nullptr;
			if (indices.LockForFullOverwrite(offset, block, offset ?
				RENDER_BUFFER_UPDATE_NO_OVERWRITE : RENDER_BUFFER_UPDATE_DISCARD,
				&data) != RENDER_RESULT_OK || !data) return false;
			Fill(data, block, value);
			const RenderResult accepted = indices.Unlock();
			Fill(data, block, 0xEE);
			return accepted == RENDER_RESULT_OK;
		};
		const size_t start = receipt.writes.size();
		result |= Check(indices.Create(ib) == RENDER_RESULT_OK &&
			context->beginFrame() == RENDER_RESULT_OK &&
			write(0, RENDER_BUFFER_UPDATE_DISCARD, 49) && indexWrite(0, 50) &&
			write(block, RENDER_BUFFER_UPDATE_NO_OVERWRITE, 51) && indexWrite(block, 52),
			"interleaved vertex and index streams are admitted in order");
		const auto *indexPage = NativeW3DBufferOwnerTestAccess::ActiveUpload(indices);
		result |= Check(indexPage && indexPage->References() == (pages ? 3U : 2U) &&
			indexPage->WrittenEnd() == 2 * block, "only live packet pins receive capacity credit");
		result |= Check(finish(RENDER_RESULT_OK) && receipt.writes.size() == start + 4 &&
			indices.Reset() == RENDER_RESULT_OK, "interleaved packet retires");
		for (size_t i = start; i < receipt.writes.size(); ++i)
			result |= Check(receipt.writes[i] == std::vector<unsigned char>(block,
				static_cast<unsigned char>(49 + i - start)), "interleaved payloads remain immutable");
	}
	else if (!result)
	{
		result |= Check(context->beginFrame() == RENDER_RESULT_OK &&
			write(0, RENDER_BUFFER_UPDATE_DISCARD, 1) &&
			write(block, RENDER_BUFFER_UPDATE_NO_OVERWRITE, 2), "stream exact contiguous writes");
		NativeBufferUpload *page = NativeW3DBufferOwnerTestAccess::ActiveUpload(owner);
		GpuHandle handle;
		const unsigned char *prefix = owner.PeekDynamicPrefix(4, 2 * block / 4, &handle);
		result |= Check(prefix && prefix[0] == 1 && prefix[block] == 2 &&
			(enabled ? page && page->References() == 3 && prefix == page->Data() : !page),
			"contiguous packet and prefix share only the immutable image when enabled");
		void *out = nullptr;
		result |= Check(owner.Lock(0, block, RENDER_BUFFER_UPDATE_PRESERVE, &out) == RENDER_RESULT_OK &&
			out && static_cast<unsigned char *>(out)[0] == 1, "preserve seeds from current page");
		if (out) Fill(out, block, 3);
		result |= Check(owner.Unlock() == RENDER_RESULT_OK &&
			!NativeW3DBufferOwnerTestAccess::ActiveUpload(owner), "overlap detaches before writing");
		const unsigned char *detached = owner.PeekDynamicPrefix(4, 2 * block / 4, &handle);
		result |= Check(detached && detached[0] == 3 && detached[block] == 2,
			"partial overlap preserves the unmodified suffix");
		for (unsigned char value = 4; value <= 6; ++value)
			result |= Check(write(0, RENDER_BUFFER_UPDATE_DISCARD, value),
				"repeated discards keep pending snapshots and fall back on pool exhaustion");
		result |= Check(!NativeW3DBufferOwnerTestAccess::ActiveUpload(owner) &&
			finish(RENDER_RESULT_OK) && receipt.writes.size() == 6,
			"all three busy pages fall back without a barrier");
		for (unsigned int j = 0; j < receipt.writes.size(); ++j)
			result |= Check(receipt.writes[j] == std::vector<unsigned char>(block, j + 1),
				"owner consumes exact independent byte values in order");
		if (enabled)
			result |= Check(page && page->References() == 1 && receipt.addresses.size() == 6 &&
				receipt.addresses[0] == page->Data() && receipt.addresses[1] == page->Data() + block,
				"backend reads retained slices directly and drain returns all packet references");

		receipt.fail = true;
		result |= Check(context->beginFrame() == RENDER_RESULT_OK &&
			write(0, RENDER_BUFFER_UPDATE_DISCARD, 7) &&
			owner.Lock(block, 4, RENDER_BUFFER_UPDATE_NO_OVERWRITE, &out) == RENDER_RESULT_OK &&
			finish(RENDER_RESULT_FAILED) && owner.Unlock() == RENDER_RESULT_FAILED &&
			owner.HasFailedMutation() && !owner.PeekDynamicPrefix(4, 1, &handle) &&
			receipt.writes.size() == 7, "late failure poisons open lock and removes prefix without replay");
		receipt.fail = false;
		result |= Check(context->beginFrame() == RENDER_RESULT_OK &&
			write(0, RENDER_BUFFER_UPDATE_DISCARD, 8) &&
			write(2 * block, RENDER_BUFFER_UPDATE_NO_OVERWRITE, 9) &&
			!owner.PeekDynamicPrefix(4, 3 * block / 4, &handle) &&
			!NativeW3DBufferOwnerTestAccess::ActiveUpload(owner) &&
			finish(RENDER_RESULT_OK), "recovery discard starts fresh and sparse fallback preserves holes");

		// Isolate the packet lifetime from the facade: drop the producer's
		// last reference before cancellation. Uploads must still execute.
		const size_t previousCharge = NativeBufferUpload::BytesInUse();
		NativeBufferUpload *orphan = NativeBufferUpload::Create(descriptor.byteCount);
		std::vector<unsigned char> source(block, 10);
		result |= Check(orphan && owner.AcquireVertexBinding(&handle) == RENDER_RESULT_OK &&
			context->beginFrame() == RENDER_RESULT_OK &&
			SubmitThreadedBufferUpload(device, handle, source.data(), block, 0,
				RENDER_BUFFER_UPDATE_DISCARD, orphan) == RENDER_RESULT_OK &&
			orphan->References() == (enabled ? 2U : 1U), "queue retains only enabled streams");
		if (orphan) orphan->Release();
		result |= Check(NativeBufferUpload::BytesInUse() == previousCharge +
			(enabled ? descriptor.byteCount + sizeof(NativeBufferUpload) : 0),
			"packet-only pages remain charged until the last reader retires");
		Fill(source.data(), block, 0xEE);
		ThreadedRenderFrameCompletion canceled;
		result |= Check(CancelThreadedRenderFrame(device, RENDER_RESULT_FAILED) == RENDER_RESULT_OK &&
			DrainThreadedRenderDevice(device) == RENDER_RESULT_FAILED &&
			PollThreadedRenderCompletion(device, &canceled) && canceled.result == RENDER_RESULT_FAILED &&
			!canceled.presented && NativeBufferUpload::BytesInUse() == previousCharge &&
			receipt.writes.size() == 10 &&
			receipt.writes.back() == std::vector<unsigned char>(block, 10),
			"canceled packet completes a mandatory upload after the producer releases its page");
	}
	result |= Check(owner.Reset() == RENDER_RESULT_OK && !NativeBufferUpload::BytesInUse(),
		"drain and reset release idle and orphaned upload pages");
	if (enabled && !result && pageTrial < 0)
	{
		// A large index image fits once in this packet's pin budget, but
		// several short logical writes fit without forcing a packet split.
		descriptor.binding = RENDER_BUFFER_INDEX;
		descriptor.stride = 2;
		descriptor.byteCount = 9 * block;
		result |= Check(owner.Create(descriptor) == RENDER_RESULT_OK, "create stream index owner");
		constexpr size_t pageCount = NativeBufferUpload::Budget / NativeBufferUpload::MaxCapacity;
		NativeBufferUpload *held[pageCount] = {};
		for (auto &page : held)
			page = NativeBufferUpload::Create(NativeBufferUpload::MaxCapacity - sizeof(NativeBufferUpload));
		NativeBufferUpload *excess = NativeBufferUpload::Create(1);
		result |= Check(!excess && NativeBufferUpload::BytesInUse() == NativeBufferUpload::Budget,
			"header and data both count against the shared budget");
		if (excess) excess->Release();
		result |= Check(context->beginFrame() == RENDER_RESULT_OK &&
			write(0, RENDER_BUFFER_UPDATE_DISCARD, 11) &&
			!NativeW3DBufferOwnerTestAccess::ActiveUpload(owner) &&
			finish(RENDER_RESULT_OK) && receipt.writes.size() == 11 &&
			receipt.writes.back() == std::vector<unsigned char>(block, 11),
			"budget exhaustion uses ordinary admission and exact bytes");
		for (auto *page : held) if (page) page->Release();

		result |= Check(!NativeBufferUpload::BytesInUse() &&
			context->beginFrame() == RENDER_RESULT_OK &&
			write(0, RENDER_BUFFER_UPDATE_DISCARD, 12), "retired pages restore admission");
		NativeBufferUpload *page = NativeW3DBufferOwnerTestAccess::ActiveUpload(owner);
		const size_t charge = NativeBufferUpload::BytesInUse();
		result |= Check(page && page->References() == 2 && !page->Restart() &&
			writeRange(block, 2, RENDER_BUFFER_UPDATE_NO_OVERWRITE, 13) &&
			NativeW3DBufferOwnerTestAccess::ActiveUpload(owner) == page &&
			page->References() == 2 && page->WrittenEnd() == block + 2 &&
			write(block + 2, RENDER_BUFFER_UPDATE_NO_OVERWRITE, 14) &&
			page->References() == 3, "a copied R16 append keeps the prefix and can resume streaming");
		GpuHandle validated;
		const unsigned char *prefix = owner.PeekDynamicPrefix(2, block + 1, &validated);
		result |= Check(prefix && page && prefix == page->Data() &&
			prefix[block - 1] == 12 && prefix[block] == 13 && prefix[block + 1] == 13 &&
			prefix[block + 2] == 14 && prefix[2 * block + 1] == 14,
			"index prefix covers all contiguous writes including the copied suffix");
		result |= Check(write(0, RENDER_BUFFER_UPDATE_DISCARD, 15) &&
			!NativeW3DBufferOwnerTestAccess::ActiveUpload(owner) &&
			NativeBufferUpload::BytesInUse() == charge &&
			finish(RENDER_RESULT_OK) && receipt.writes.size() == 15 &&
			receipt.writes[11] == std::vector<unsigned char>(block, 12) &&
			receipt.writes[12] == std::vector<unsigned char>(2, 13) &&
			receipt.writes[13] == std::vector<unsigned char>(block, 14) &&
			receipt.writes[14] == std::vector<unsigned char>(block, 15),
			"packet pin rejection avoids an idle allocation and preserves every queued slice");
		result |= Check(owner.Reset() == RENDER_RESULT_OK && !NativeBufferUpload::BytesInUse(),
			"index stream reset returns the entire page budget");
	}
#if defined(_M_X64) || defined(__x86_64__)
	if (!result)
	{
		using Access = NativeW3DBufferOwnerTestAccess;
		constexpr unsigned count = 512;
		constexpr size_t bytes = count * sizeof(VertexFormatXYZNDUV2);
		descriptor.binding = RENDER_BUFFER_VERTEX;
		descriptor.stride = sizeof(VertexFormatXYZNDUV2);
		descriptor.byteCount = 3 * bytes;
		struct Palette {
			Matrix3D bones[2];
			const Matrix3D &Get_Transform(int index) const { return bones[index]; }
		} tree;
		for (auto &bone : tree.bones) {
			bone[0].Set(1, 0, 0, -0.0f);
			bone[1].Set(0, 1, 0, 8);
			bone[2].Set(0, 0, 1, 0);
		}
		Vector3 positions[count], normals[count];
		unsigned short links[count] = {};
		Vector2 uv[count];
		unsigned colors[count];
		for (unsigned i = 0; i < count; ++i) {
			positions[i].Set(float(i), -0.0f, 0.25f);
			normals[i].Set(0, -1, 0);
			uv[i] = Vector2(0.125f, float(i));
			colors[i] = 0x803412FFu + i;
		}
		SkinInputs inputs = {positions, normals, links, uv, nullptr, nullptr};
		std::vector<VertexFormatXYZNDUV2> expected(2 * count);
		const size_t first = receipt.writes.size();
		const unsigned char *pages[2] = {};
		auto pack = [&](unsigned part, unsigned written) {
			const size_t offset = part * bytes;
			void *staging = nullptr;
			if ((part ? owner.Lock(offset, bytes, RENDER_BUFFER_UPDATE_NO_OVERWRITE, &staging) :
				owner.LockForFullOverwrite(0, bytes, RENDER_BUFFER_UPDATE_DISCARD, &staging)) !=
				RENDER_RESULT_OK || !staging) return false;
			if (Access::BeginSkin(owner, nullptr, offset, bytes) ||
				Access::BeginSkin(owner, staging, offset + 1, bytes) ||
				Access::BeginSkin(owner, staging, offset, bytes - 1)) return false;
			auto *page = Access::BeginSkin(owner, staging, offset, bytes);
			if ((page != nullptr) != enabled || page == staging ||
				Access::BeginSkin(owner, staging, offset, bytes) ||
				(page ? owner.Unlock() : Access::FinishSkin(owner)) != RENDER_RESULT_INVALID_ARGUMENT ||
				!owner.IsLocked()) return false;
			pages[part] = page;
			auto *out = static_cast<VertexFormatXYZNDUV2 *>(page ? static_cast<void *>(page) : staging);
			Fill(out, bytes, 0xCD);
			PackValidatedSkin(tree, inputs, written, expected.data() + part * count);
			{
				SkinDiscardTail tail(out, count, written);
				PackValidatedSkin(tree, inputs, written, out);
			}
			if ((page ? Access::FinishSkin(owner) : owner.Unlock()) != RENDER_RESULT_OK) return false;
			Fill(staging, bytes, 0xEE);
			return Access::WrittenEnd(owner) == offset + bytes &&
				!std::memcmp(Access::AuthoritativeData(owner), expected.data(), offset + bytes);
		};
		result |= Check(owner.Create(descriptor) == RENDER_RESULT_OK &&
			context->beginFrame() == RENDER_RESULT_OK && pack(0, count),
			"skin discard publishes only through the scoped writer or ordinary staging fallback");
		tree.bones[1][1].W = -12.25f;
		links[0] = 1;
		positions[1].X = 0.5f;
		uv[2].Y = -0.0f;
		inputs.Diffuse = colors;
		GpuHandle previous;
		result |= Check(!result && pack(1, count - 3) &&
			owner.PeekDynamicPrefix(descriptor.stride, 2 * count, &previous) &&
			finish(RENDER_RESULT_OK) && receipt.writes.size() == first + 2,
			"contiguous skin append preserves the earlier mesh and clears unused vertices");
		for (unsigned i = 0; i < 2 && !result; ++i)
			result |= Check(receipt.writes[first + i].size() == bytes &&
				!std::memcmp(receipt.writes[first + i].data(), expected.data() + i * count, bytes) &&
				(!enabled || receipt.addresses[first + i] == pages[i]),
				"backend reads the exact packed skin bytes directly when streaming");

		if (!result && enabled && !serial)
		{
			void *view = nullptr;
			receipt.fail = true;
			result |= Check(context->beginFrame() == RENDER_RESULT_OK &&
				writeRange(0, bytes, RENDER_BUFFER_UPDATE_DISCARD, 16) &&
				owner.Lock(bytes, bytes, RENDER_BUFFER_UPDATE_NO_OVERWRITE, &view) == RENDER_RESULT_OK &&
				Access::BeginSkin(owner, view, bytes, bytes) && finish(RENDER_RESULT_FAILED) &&
				Access::FinishSkin(owner) == RENDER_RESULT_FAILED && owner.HasFailedMutation() &&
				receipt.writes.size() == first + 3, "late upload failure revokes an open page without replay");
			receipt.fail = false;
			GpuHandle next;
			result |= Check(!result && context->beginFrame() == RENDER_RESULT_OK && pack(0, count) &&
				owner.PeekDynamicPrefix(descriptor.stride, count, &next) && next != previous &&
				!resources.IsValid(previous) && finish(RENDER_RESULT_OK),
				"recovery discard publishes a fresh skin generation");
		}
		auto staged = [&](size_t offset, RenderBufferUpdateMode mode) {
			void *view = nullptr;
			return owner.Lock(offset, bytes / 2, mode, &view) == RENDER_RESULT_OK && view &&
				!Access::BeginSkin(owner, view, offset, bytes / 2) &&
				(offset || !std::memcmp(view, expected.data(), bytes / 2)) &&
				owner.Unlock() == RENDER_RESULT_OK;
		};
		result |= Check(!result && context->beginFrame() == RENDER_RESULT_OK &&
			staged(0, RENDER_BUFFER_UPDATE_NO_OVERWRITE) &&
			staged(0, RENDER_BUFFER_UPDATE_PRESERVE) &&
			staged(5 * bytes / 2, RENDER_BUFFER_UPDATE_NO_OVERWRITE) &&
			finish(RENDER_RESULT_OK), "overlap, preserve and sparse writes keep seeded staging");
		result |= Check(owner.Reset() == RENDER_RESULT_OK && !NativeBufferUpload::BytesInUse(),
			"skin locks retain no upload pages after reset");
	}
#endif
	if (!result && !serial)
	{
		descriptor.usage = RENDER_USAGE_DEFAULT;
		descriptor.binding = RENDER_BUFFER_VERTEX;
		descriptor.stride = sizeof(VertexFormatXYZDUV2);
		descriptor.byteCount = 4 * descriptor.stride;
		HeightMapDynamicLightVertex input = {};
		input.applyLighting = 1;
		input.diffuse = 0x30303030;
		NativeTerrainLightUpdate patch = {&input, 1, 2, 4, 1, descriptor.stride,
			offsetof(VertexFormatXYZDUV2, diffuse)};
		NativeTerrainLightReceipt transfer;
		const size_t first = receipt.writes.size();
		result |= Check(owner.Create(descriptor) == RENDER_RESULT_OK &&
			context->beginFrame() == RENDER_RESULT_OK &&
			writeRange(0, descriptor.byteCount, RENDER_BUFFER_UPDATE_PRESERVE, 0x30) &&
			owner.UpdateTerrainLight(patch, transfer) == RENDER_RESULT_OK &&
			!transfer.stable && transfer.changed == 0 && transfer.submitted == 4,
			"an unchanged tile with pending writes still publishes a complete image");
		input.diffuse = 0xa1b2c3d4;
		result |= Check(!result && owner.UpdateTerrainLight(patch, transfer) == RENDER_RESULT_OK &&
			!transfer.stable && transfer.submitted == 4 && finish(RENDER_RESULT_OK) &&
			receipt.writes.size() == first + 3 &&
			receipt.writes[first + 1] == std::vector<unsigned char>(descriptor.byteCount, 0x30) &&
			receipt.writes.back().size() == descriptor.byteCount &&
			!std::memcmp(receipt.writes.back().data(), NativeW3DBufferOwnerTestAccess::AuthoritativeData(owner),
				descriptor.byteCount), "later tile edits never modify queued images");
		result |= Check(owner.Reset() == RENDER_RESULT_OK, "retire the streamed tile");
	}
	result |= Check(UnbindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK &&
		resources.Shutdown() == RENDER_RESULT_OK && host.Detach() == RENDER_RESULT_OK,
		"stream owner retires its pages and backend handle");
	return result;
}

int RunUploadStreamContract()
{
	if (!rts::JobSystem::instance().registerCurrentThread(rts::JOB_OWNER_GAME))
		return Check(false, "register stream test producer");
	int result = RunUploadStreamCase(false);
	result |= RunUploadStreamCase(true);
#if defined(_M_X64) || defined(__x86_64__)
	for (bool serial : {false, true})
	{
		result |= RunUploadStreamCase(true, 0, serial);
		result |= RunUploadStreamCase(true, 1, serial);
	}
#endif
	result |= Check(rts::JobSystem::instance().unregisterCurrentThread(rts::JOB_OWNER_GAME),
		"unregister stream test producer");
	return result;
}
#endif

int RunNativeLine3DDestroyFailureContract()
{
	using namespace rts::render;
	FakeRenderDevice device;
	NativeW3DResourceHost host(8);
	NativeW3DResources resources(8);
	NativeW3DRenderer renderer;
	int result = Check(host.Attach(&device, device.immediateContext()) ==
		RENDER_RESULT_OK && resources.BindHost(&host) == RENDER_RESULT_OK,
		"Line3D failure fixture binds its owner resource table");
	NativeLine3DRenderContext context(&renderer, &resources);
	NativeLine3DBufferSet *buffers =
		new (std::nothrow) NativeLine3DBufferSet;
	result |= Check(buffers != 0,
		"Line3D failure fixture allocates its buffer sidecar");
	if (buffers == 0)
	{
		result |= Check(resources.Shutdown() == RENDER_RESULT_OK &&
			host.Detach() == RENDER_RESULT_OK,
			"Line3D failure fixture unwinds after sidecar allocation failure");
		return result;
	}
	buffers->lineOwned = true;
	unsigned char vertexBytes[sizeof(NativeLine3DVertex) *
		NATIVE_LINE3D_VERTEX_COUNT] = {};
	unsigned char indexBytes[sizeof(unsigned short) *
		NATIVE_LINE3D_INDEX_COUNT] = {};
	BufferDescriptor vertexDescriptor;
	vertexDescriptor.byteCount = sizeof(vertexBytes);
	vertexDescriptor.stride = sizeof(NativeLine3DVertex);
	vertexDescriptor.binding = RENDER_BUFFER_VERTEX;
	vertexDescriptor.usage = RENDER_USAGE_DEFAULT;
	BufferDescriptor indexDescriptor;
	indexDescriptor.byteCount = sizeof(indexBytes);
	indexDescriptor.stride = sizeof(unsigned short);
	indexDescriptor.binding = RENDER_BUFFER_INDEX;
	indexDescriptor.usage = RENDER_USAGE_DEFAULT;
	const RenderResult createResult = resources.CreateBuffer(vertexDescriptor,
		vertexBytes, sizeof(vertexBytes), &buffers->vertexBuffer);
	const RenderResult indexResult = createResult == RENDER_RESULT_OK ?
		resources.CreateBuffer(indexDescriptor, indexBytes, sizeof(indexBytes),
			&buffers->indexBuffer) : RENDER_RESULT_FAILED;
	result |= Check(createResult == RENDER_RESULT_OK &&
		indexResult == RENDER_RESULT_OK,
		"Line3D failure fixture creates both native buffer handles");
	if (createResult != RENDER_RESULT_OK || indexResult != RENDER_RESULT_OK)
	{
		device.FailDestroy(false);
		if (buffers->vertexBuffer.isValid())
		{
			(void)resources.Destroy(buffers->vertexBuffer);
		}
		if (buffers->indexBuffer.isValid())
		{
			(void)resources.Destroy(buffers->indexBuffer);
		}
		delete buffers;
		result |= Check(resources.Shutdown() == RENDER_RESULT_OK &&
			host.Detach() == RENDER_RESULT_OK && device.LiveCount() == 0,
			"Line3D failure fixture unwinds partial buffer creation");
		return result;
	}
	const GpuHandle vertexHandle = buffers->vertexBuffer;
	const GpuHandle indexHandle = buffers->indexBuffer;
	NativeLine3DGeometry geometry = {};
	LegacyLogicalState state;
	result |= Check(context.SubmitLine3D(geometry, state, buffers) ==
		RENDER_RESULT_INVALID_ARGUMENT && context.PendingLine3DCount() == 1,
		"Line3D failure fixture registers its sidecar before draw rejection");
	if (context.PendingLine3DCount() == 1)
	{
		device.FailDestroy(true);
		context.DrainLine3D();
		result |= Check(context.PendingLine3DCount() == 1 &&
			buffers->vertexBuffer == vertexHandle &&
			buffers->indexBuffer == indexHandle &&
			resources.IsValid(vertexHandle) && resources.IsValid(indexHandle) &&
			device.LiveCount() == 2,
			"failed Line3D destruction retains exact handles for owner retry");
		device.FailDestroy(false);
		context.DrainLine3D();
		result |= Check(context.PendingLine3DCount() == 0 &&
			!resources.IsValid(vertexHandle) && !resources.IsValid(indexHandle) &&
			device.LiveCount() == 0,
			"Line3D owner retry drains retained handles after backend recovery");
		// The successful owner drain deletes line-owned sidecars once both handles
		// have been released.
		buffers = 0;
	}
	else
	{
		device.FailDestroy(false);
		if (buffers->vertexBuffer.isValid())
		{
			(void)resources.Destroy(buffers->vertexBuffer);
		}
		if (buffers->indexBuffer.isValid())
		{
			(void)resources.Destroy(buffers->indexBuffer);
		}
		delete buffers;
		buffers = 0;
	}
	result |= Check(resources.Shutdown() == RENDER_RESULT_OK &&
		host.Detach() == RENDER_RESULT_OK && device.LiveCount() == 0,
		"Line3D failure fixture shuts down after retry completion");
	return result;
}

int RunDynamicFullOverwriteContract(FakeRenderDevice &device)
{
	int result = 0;
	DynamicVBAccessClass::_Deinit();
	GpuHandle first;
	for (unsigned int i = 0; i < 2; ++i)
	{
		DynamicVBAccessClass vb(BUFFER_TYPE_DYNAMIC_DX8, dynamic_fvf_type, 3);
		const size_t bytes = 3 * vb.Get_Vertex_Stride();
		DynamicVBAccessClass::WriteLockClass lock(&vb, true);
		void *vertices = lock.Get_Formatted_Vertex_Array();
		GpuHandle handle;
		result |= Check(bytes && vertices && lock.Is_Locked() &&
			!vb.Acquire_Native_Vertex_Buffer(&handle) && !handle.isValid(),
			"dynamic full overwrite hides uncommitted bytes");
		if (!vertices || !bytes) break;
		if (i)
		{
			// Equal-sized appends reuse the first lock's initialized allocation.
			// Normal prefill here would replace that pattern with zeroes.
			const std::vector<unsigned char> prior(bytes, 0x54);
			result |= Check(std::memcmp(vertices, prior.data(), bytes) == 0,
				"dynamic full overwrite skips prefill on the append path");
		}
		Fill(vertices, bytes, i ? 0x79 : 0x54);
		result |= Check(lock.Commit() && !lock.Is_Locked() &&
			!lock.Get_Formatted_Vertex_Array() && !lock.Commit() &&
			device.LastOffset() == i * bytes && device.LastBytes() == bytes &&
			device.LastMode() == (i ? RENDER_BUFFER_UPDATE_NO_OVERWRITE :
				RENDER_BUFFER_UPDATE_DISCARD) && vb.Acquire_Native_Vertex_Buffer(&handle),
			"dynamic full overwrite commits the exact discard or append reservation once");
		if (!i) first = handle;
		else
		{
			result |= Check(handle == first, "append shares the original dynamic pool");
			DynamicVBAccessClass::WriteLockClass seeded(&vb);
			void *view = seeded.Get_Formatted_Vertex_Array();
			const std::vector<unsigned char> expected(bytes, 0x79);
			result |= Check(view && std::memcmp(view, expected.data(), bytes) == 0 &&
				seeded.Commit(), "ordinary dynamic lock reloads the exact overwritten range");
		}
	}
	DynamicVBAccessClass::_Reset(true);
	{
		DynamicVBAccessClass vb(BUFFER_TYPE_DYNAMIC_DX8, dynamic_fvf_type, 3);
		DynamicVBAccessClass::WriteLockClass lock(&vb, true);
		void *vertices = lock.Get_Formatted_Vertex_Array();
		if (vertices) Fill(vertices, 3 * vb.Get_Vertex_Stride(), 0x93);
		device.FailUpdate(true);
		const bool committed = lock.Commit();
		device.FailUpdate(false);
		GpuHandle rejected;
		result |= Check(vertices && !committed && !lock.Is_Locked() &&
			!lock.Get_Formatted_Vertex_Array() && !vb.Is_Valid() &&
			!vb.Acquire_Native_Vertex_Buffer(&rejected) && !rejected.isValid(),
			"failed full overwrite consumes the view and revokes the prior image");
	}
	DynamicVBAccessClass::_Deinit();
	return result;
}

int RunDynamicBufferResetContract(FakeRenderDevice &device)
{
	int result = 0;
	const unsigned int initialLive = device.LiveCount();
	for (unsigned int failures = 1; failures <= 3; ++failures)
	{
		const bool failVertex = (failures & 1U) != 0;
		const bool failIndex = (failures & 2U) != 0;
		const unsigned int retired = unsigned(failVertex) + unsigned(failIndex);
		{
			DynamicVBAccessClass vb(BUFFER_TYPE_DYNAMIC_DX8, dynamic_fvf_type, 3);
			DynamicIBAccessClass ib(BUFFER_TYPE_DYNAMIC_DX8, 3);
			DynamicVBAccessClass::WriteLockClass vertices(&vb);
			DynamicIBAccessClass::WriteLockClass indices(&ib);
			result |= Check(vertices.Is_Locked() && indices.Is_Locked(),
				"reset fixture locks both streams");
			device.FailUpdate(failVertex);
			const bool wroteVertices = vertices.Commit();
			device.FailUpdate(failIndex);
			const bool wroteIndices = indices.Commit();
			device.FailUpdate(false);
			result |= Check(wroteVertices == !failVertex && wroteIndices == !failIndex &&
				vb.Is_Valid() == !failVertex && ib.Is_Valid() == !failIndex &&
				Reset_Native_W3D_Buffer_Allocators(true) == RENDER_RESULT_INVALID_ARGUMENT,
				"reset never invalidates a live reservation");
		}
		const unsigned int created = device.CreateCount();
		result |= Check(Reset_Native_W3D_Buffer_Allocators(false) == RENDER_RESULT_FAILED &&
			device.LiveCount() == initialLive + 2 &&
			Reset_Native_W3D_Buffer_Allocators(true) == RENDER_RESULT_FAILED &&
			device.LiveCount() == initialLive + 2 - retired &&
			Reset_Native_W3D_Buffer_Allocators(true) == RENDER_RESULT_OK,
			"only a frame boundary retires failed streams and still reports the failure");
		{
			DynamicVBAccessClass vb(BUFFER_TYPE_DYNAMIC_DX8, dynamic_fvf_type, 3);
			DynamicIBAccessClass ib(BUFFER_TYPE_DYNAMIC_DX8, 3);
			DynamicVBAccessClass::WriteLockClass vertices(&vb);
			DynamicIBAccessClass::WriteLockClass indices(&ib);
			GpuHandle vertex, index;
			result |= Check(device.CreateCount() == created + retired &&
				vertices.Commit() && indices.Commit() && vb.Get_Vertex_Buffer_Offset() == 0 &&
				ib.Get_Index_Buffer_Offset() == 0 && vb.Acquire_Native_Vertex_Buffer(&vertex) &&
				ib.Acquire_Native_Index_Buffer(&index),
				"only failed streams are replaced and both ranges are usable from offset zero");
		}
		DynamicIBAccessClass::_Deinit();
		DynamicVBAccessClass::_Deinit();
		result |= Check(device.LiveCount() == initialLive, "reset fixture releases both streams");
	}
	return result;
}

int RunDynamicBufferPoolWrapContract(FakeRenderDevice &device)
{
	using namespace rts::render;
	int result = 0;
	const unsigned short maxCount = static_cast<unsigned short>(65535U);

	DynamicVBAccessClass::_Deinit();
	result |= Check(!DynamicVBAccessClass::Can_Append_Sorted_Vertices(4),
		"the first sorted emitter must establish the buffer");
	{
		DynamicVBAccessClass seed(BUFFER_TYPE_DYNAMIC_SORTING,
			dynamic_fvf_type, 4096);
		result |= Check(seed.Is_Valid() &&
			!DynamicVBAccessClass::Can_Append_Sorted_Vertices(4),
			"no merge while a sorted reservation is active");
		const FVFInfoClass &layout = seed.FVF_Info();
		result |= Check(layout.Get_FVF_Size() == sizeof(VertexFormatXYZNDUV2) &&
			layout.Get_Location_Offset() == offsetof(VertexFormatXYZNDUV2, x) &&
			layout.Get_Normal_Offset() == offsetof(VertexFormatXYZNDUV2, nx) &&
			layout.Get_Diffuse_Offset() == offsetof(VertexFormatXYZNDUV2, diffuse) &&
			layout.Get_Tex_Offset(0) == offsetof(VertexFormatXYZNDUV2, u1) &&
			layout.Get_Tex_Offset(1) == offsetof(VertexFormatXYZNDUV2, u2),
			"native particle vertices match every sorted stream attribute");
		const VertexFormatXYZNDUV2 particle =
			{ 0.0f, -89.25f, 0.125f, 0.0f, 0.0f, 1.0f, 0x7643ff00U, 1.0f, 0.0f, 0.0f, 0.0f };
		{
			DynamicVBAccessClass::WriteLockClass lock(&seed);
			VertexFormatXYZNDUV2 *vertices = lock.Get_Formatted_Vertex_Array();
			result |= Check(vertices != nullptr, "sorted emitter gives a writable range");
			if (vertices) {
				vertices[0] = particle;
				vertices[4095] = particle;
			}
			result |= Check(lock.Commit() && !lock.Commit(),
				"explicit commit consumes the sorted emitter lock exactly once");
		}
		const VertexFormatXYZNDUV2 *stored =
			static_cast<const VertexFormatXYZNDUV2 *>(seed.Get_Sorted_Vertex_Data());
		result |= Check(stored && !std::memcmp(stored, &particle, sizeof(particle)) &&
			!std::memcmp(stored + 4095, &particle, sizeof(particle)),
			"committed particle bytes survive lock destruction at both ends of the range");
	}
	result |= Check(DynamicVBAccessClass::Can_Append_Sorted_Vertices(904) &&
		!DynamicVBAccessClass::Can_Append_Sorted_Vertices(908) &&
		!DynamicVBAccessClass::Can_Append_Sorted_Vertices(0),
		"exact fit can merge, growth retains the emitter boundary");
	{
		DynamicVBAccessClass grow(BUFFER_TYPE_DYNAMIC_SORTING, dynamic_fvf_type, 908);
		result |= Check(grow.Is_Valid() && grow.Get_Vertex_Buffer_Offset() == 0,
			"a separate allocation restarts the offset on growth");
	}
	DynamicVBAccessClass::_Reset(false);
	{
		DynamicVBAccessClass fill(BUFFER_TYPE_DYNAMIC_SORTING, dynamic_fvf_type,
			static_cast<unsigned short>(maxCount - 4));
		result |= Check(fill.Is_Valid(), "fill sorted pool to the last four vertices");
	}
	{
		DynamicVBAccessClass rejected(BUFFER_TYPE_DYNAMIC_SORTING, dynamic_fvf_type, 8);
		result |= Check(!rejected.Is_Valid(), "independent overflow rejects the large emitter");
	}
	{
		DynamicVBAccessClass last(BUFFER_TYPE_DYNAMIC_SORTING, dynamic_fvf_type, 4);
		result |= Check(last.Is_Valid(), "a later smaller emitter still fits after overflow");
	}
	DynamicVBAccessClass::_Reset(false);
	{
		DynamicVBAccessClass fill(BUFFER_TYPE_DYNAMIC_SORTING, dynamic_fvf_type,
			static_cast<unsigned short>(maxCount - 4));
		result |= Check(fill.Is_Valid(), "refill existing pool without growth");
	}
	result |= Check(DynamicVBAccessClass::Can_Append_Sorted_Vertices(4) &&
		!DynamicVBAccessClass::Can_Append_Sorted_Vertices(8) &&
		!DynamicVBAccessClass::Can_Append_Sorted_Vertices(~0U),
		"a merged overflow must preserve the first fitting emitter");
	DynamicVBAccessClass::_Deinit();
	{
		DynamicVBAccessClass seed(BUFFER_TYPE_DYNAMIC_DX8,
			dynamic_fvf_type, 1);
		result |= Check(seed.Is_Valid(),
			"dynamic vertex wrap fixture creates its initial pool allocation");
	}
	{
		DynamicVBAccessClass maximum(BUFFER_TYPE_DYNAMIC_DX8,
			dynamic_fvf_type, maxCount);
		const bool maximumAllocationValid = maximum.Is_Valid() &&
			maximum.Get_Vertex_Count() == maxCount &&
			maximum.Get_Vertex_Buffer_Offset() == 0;
		result |= Check(maximumAllocationValid,
			"maximum vertex allocation grows and wraps to offset zero");
		if (maximumAllocationValid)
		{
			const size_t byteCount = static_cast<size_t>(maxCount) *
				maximum.FVF_Info().Get_FVF_Size();
			const std::vector<unsigned char> expectedBytes(byteCount, 0x5a);
			DynamicVBAccessClass::WriteLockClass lock(&maximum);
			VertexFormatXYZNDUV2 *vertices = lock.Get_Formatted_Vertex_Array();
			result |= Check(lock.Is_Locked() && vertices != nullptr,
				"maximum vertex allocation exposes its full write range");
			if (vertices != nullptr)
				std::memset(vertices, 0x5a, byteCount);
			const bool published = lock.Commit();
			result |= Check(published && device.LastOffset() == 0 &&
				device.LastBytes() == byteCount &&
				device.LastMode() == RENDER_BUFFER_UPDATE_DISCARD,
				"maximum vertex wrap publishes the exact range with zero-offset discard");
			GpuHandle handle;
			const bool acquired = maximum.Acquire_Native_Vertex_Buffer(&handle);
			result |= Check(acquired && device.BufferEquals(handle,
				expectedBytes.data(), expectedBytes.size()),
				"maximum vertex wrap initializes exactly the requested vertex range");
		}
	}
	DynamicVBAccessClass::_Deinit();
	{
		DynamicVBAccessClass seed(BUFFER_TYPE_DYNAMIC_DX8,
			dynamic_fvf_type, 1);
		result |= Check(seed.Is_Valid(),
			"oversized vertex rejection fixture creates a nonzero pool offset");
	}
	const unsigned int vertexCreateCount = device.CreateCount();
	const unsigned int oversizedVertexCount = 65536U;
	const unsigned short narrowedVertexCount =
		static_cast<unsigned short>(oversizedVertexCount);
	result |= Check(narrowedVertexCount == 0,
		"the 16-bit vertex API cannot represent a count above 65535");
	{
		DynamicVBAccessClass rejected(BUFFER_TYPE_DYNAMIC_DX8,
			dynamic_fvf_type, narrowedVertexCount);
		result |= Check(!rejected.Is_Valid() &&
			device.CreateCount() == vertexCreateCount,
			"a narrowed oversized vertex count is rejected without buffer creation");
	}
	{
		DynamicVBAccessClass afterRejected(BUFFER_TYPE_DYNAMIC_DX8,
			dynamic_fvf_type, 1);
		const bool afterRejectedValid = afterRejected.Is_Valid();
		const unsigned int stride = afterRejectedValid ?
			afterRejected.FVF_Info().Get_FVF_Size() : 0U;
		result |= Check(afterRejectedValid && stride != 0 &&
			afterRejected.Get_Vertex_Buffer_Offset() == stride,
			"rejected vertex count leaves the pool cursor at one FVF stride");
	}
	DynamicVBAccessClass::_Deinit();

	DynamicIBAccessClass::_Deinit();
	{
		DynamicIBAccessClass seed(BUFFER_TYPE_DYNAMIC_DX8, 1);
		result |= Check(seed.Is_Valid(),
			"dynamic index wrap fixture creates its initial pool allocation");
	}
	{
		DynamicIBAccessClass maximum(BUFFER_TYPE_DYNAMIC_DX8, maxCount);
		const size_t byteCount = static_cast<size_t>(maxCount) *
			sizeof(unsigned short);
		const std::vector<unsigned char> expectedBytes(byteCount, 0x5a);
		result |= Check(maximum.Is_Valid() &&
			maximum.Get_Index_Count() == maxCount &&
			maximum.Get_Index_Buffer_Offset() == 0,
			"maximum index allocation grows and wraps to offset zero");
		DynamicIBAccessClass::WriteLockClass lock(&maximum);
		unsigned short *indices = lock.Get_Index_Array();
		result |= Check(lock.Is_Locked() && indices != nullptr,
			"maximum index allocation exposes its full write range");
		if (indices != nullptr)
			std::memset(indices, 0x5a, byteCount);
		const bool published = lock.Commit();
		result |= Check(published && device.LastOffset() == 0 &&
			device.LastBytes() == byteCount &&
			device.LastMode() == RENDER_BUFFER_UPDATE_DISCARD,
			"maximum index wrap publishes the exact range with zero-offset discard");
		GpuHandle handle;
		const bool acquired = maximum.Acquire_Native_Index_Buffer(&handle);
		result |= Check(acquired && device.BufferEquals(handle,
			expectedBytes.data(), expectedBytes.size()),
			"maximum index wrap initializes exactly the requested index range");
	}
	DynamicIBAccessClass::_Deinit();
	{
		DynamicIBAccessClass seed(BUFFER_TYPE_DYNAMIC_DX8, 1);
		result |= Check(seed.Is_Valid(),
			"oversized index rejection fixture creates a nonzero pool offset");
	}
	const unsigned int indexCreateCount = device.CreateCount();
	const unsigned int oversizedIndexCount = 65536U;
	const unsigned short narrowedIndexCount =
		static_cast<unsigned short>(oversizedIndexCount);
	result |= Check(narrowedIndexCount == 0,
		"the 16-bit index API cannot represent a count above 65535");
	{
		DynamicIBAccessClass rejected(BUFFER_TYPE_DYNAMIC_DX8,
			narrowedIndexCount);
		result |= Check(!rejected.Is_Valid() &&
			device.CreateCount() == indexCreateCount,
			"a narrowed oversized index count is rejected without buffer creation");
	}
	{
		DynamicIBAccessClass afterRejected(BUFFER_TYPE_DYNAMIC_DX8, 1);
		result |= Check(afterRejected.Is_Valid() &&
			afterRejected.Get_Index_Buffer_Offset() == sizeof(unsigned short),
			"rejected index count leaves the nonzero pool offset unchanged");
	}
	DynamicIBAccessClass::_Deinit();
	return result;
}

int RunLostAuthorityWhileLocked(FakeRenderDevice &device, NativeW3DResources &resources)
{
	int result = 0;
	const unsigned int initialLive = device.LiveCount();
	// A failed publication sets the same authorityFailure bit as a failed
	// synchronous update. Use the latter to control its timing exactly.
	auto revoke = [&](GpuHandle handle) {
		const unsigned int word = 0;
		device.FailUpdate(true);
		const RenderResult failure = resources.UpdateBuffer(handle, &word, sizeof(word), 0);
		device.FailUpdate(false);
		result |= Check(failure == RENDER_RESULT_FAILED && resources.IsValid(handle),
			"invalidate content without retiring the locked allocation");
	};
	for (unsigned int implicit = 0; implicit < 2; ++implicit)
	{
		// Start each reservation at zero to exercise DISCARD recovery.
		DynamicVBAccessClass::_Reset(true);
		DynamicIBAccessClass::_Reset(true);
		DynamicVBAccessClass vb(BUFFER_TYPE_DYNAMIC_DX8, dynamic_fvf_type, 3);
		DynamicIBAccessClass ib(BUFFER_TYPE_DYNAMIC_DX8, 3);
		GpuHandle vertex, index;
		{
			DynamicVBAccessClass::WriteLockClass v(&vb);
			DynamicIBAccessClass::WriteLockClass i(&ib);
			result |= Check(v.Commit() && i.Commit() && vb.Acquire_Native_Vertex_Buffer(&vertex) &&
				ib.Acquire_Native_Index_Buffer(&index), "seed both dynamic reservations");
		}
		unsigned int attempts;
		{
			DynamicVBAccessClass::WriteLockClass v(&vb);
			DynamicIBAccessClass::WriteLockClass i(&ib);
			result |= Check(v.Is_Locked() && i.Is_Locked(), "lock both streams before revocation");
			revoke(vertex);
			revoke(index);
			attempts = device.UpdateAttemptCount();
			if (!implicit)
			{
				result |= Check(!v.Commit() && !i.Commit() && !v.Is_Locked() && !i.Is_Locked() &&
					!v.Get_Formatted_Vertex_Array() && !i.Get_Index_Array() && !v.Commit() && !i.Commit(),
					"failed commits consume both views exactly once");
			}
		}
		result |= Check(device.UpdateAttemptCount() == attempts && !vb.Is_Valid() && !ib.Is_Valid(),
			"neither explicit nor destructor commit uploads revoked staging");
		{
			DynamicVBAccessClass::WriteLockClass v(&vb);
			DynamicIBAccessClass::WriteLockClass i(&ib);
			GpuHandle recoveredV, recoveredI;
			result |= Check(v.Commit() && i.Commit() && vb.Acquire_Native_Vertex_Buffer(&recoveredV) &&
				ib.Acquire_Native_Index_Buffer(&recoveredI) && recoveredV != vertex && recoveredI != index,
				"both cancelled locks allow a fresh discard on the same reservation");
		}
	}
	DynamicVBAccessClass::_Deinit();
	DynamicIBAccessClass::_Deinit();
	// The overwrite path must also fail when no intervening validity
	// query has yet latched the resource table's failure in the owner.
	NativeW3DBufferOwner owner;
	BufferDescriptor desc;
	desc.binding = RENDER_BUFFER_VERTEX;
	desc.usage = RENDER_USAGE_DYNAMIC;
	desc.byteCount = 16;
	desc.stride = 4;
	GpuHandle original;
	void *bytes = nullptr;
	result |= Check(owner.Create(desc) == RENDER_RESULT_OK &&
		owner.AcquireVertexBinding(&original) == RENDER_RESULT_OK &&
		owner.LockForFullOverwrite(4, 4, RENDER_BUFFER_UPDATE_NO_OVERWRITE, &bytes) == RENDER_RESULT_OK &&
		bytes, "open an unseeded append before revocation");
	if (bytes) Fill(bytes, 4, 0x67);
	revoke(original);
	const unsigned int attempts = device.UpdateAttemptCount();
	result |= Check(owner.Unlock() == RENDER_RESULT_FAILED && !owner.IsLocked() &&
		owner.HasFailedMutation() && device.UpdateAttemptCount() == attempts &&
		NativeW3DBufferOwnerTestAccess::WrittenEnd(owner) == 0 &&
		owner.Lock(0, 0, RENDER_BUFFER_UPDATE_PRESERVE, &bytes) == RENDER_RESULT_FAILED &&
		!bytes && owner.Reset() == RENDER_RESULT_OK,
		"lost authority cancels an overwrite without staging publication or preserve retry");
	result |= Check(device.LiveCount() == initialLive, "cancelled streams retain no backend allocation");
	return result;
}

int RunFullOverwriteLockContract(FakeRenderDevice &device,
	NativeW3DResources &resources)
{
	int result = 0;
	const unsigned int liveBefore = device.LiveCount();
	for (unsigned int binding = RENDER_BUFFER_VERTEX;
		binding <= RENDER_BUFFER_INDEX; ++binding)
	{
		BufferDescriptor descriptor;
		descriptor.byteCount = 16;
		descriptor.stride = binding == RENDER_BUFFER_VERTEX ? 4 : 2;
		descriptor.binding = binding;
		descriptor.usage = RENDER_USAGE_DYNAMIC;
		NativeW3DBufferOwner owner;
		void *bytes = nullptr;
		unsigned char zero[16] = {};
		result |= Check(owner.Create(descriptor) == RENDER_RESULT_OK &&
			NativeW3DBufferOwnerTestAccess::WrittenEnd(owner) == 0 &&
			owner.LockForFullOverwrite(0, 4, RENDER_BUFFER_UPDATE_DISCARD,
				&bytes) == RENDER_RESULT_OK && bytes != nullptr &&
			std::memcmp(NativeW3DBufferOwnerTestAccess::AuthoritativeData(owner),
				zero, sizeof(zero)) == 0,
			"full-overwrite first discard admits its exact vertex/index prefix");
		Fill(bytes, 4, 0x09);
		GpuHandle handle;
		NativeW3DBufferDescription description;
		result |= Check(owner.Unlock() == RENDER_RESULT_OK &&
			(binding == RENDER_BUFFER_VERTEX ?
				owner.AcquireVertexRange(4, 0, 0, 1, &handle) :
				owner.AcquireIndexRange(RENDER_FORMAT_R16_UINT, 0, 0, 2, &handle)) ==
				RENDER_RESULT_OK &&
			resources.DescribeBuffer(handle, &description) == RENDER_RESULT_OK &&
			description.authority == NATIVE_W3D_CONTENT_INVALID,
			"full-overwrite partial discard retains exact-range-only authority");
		GpuHandle observed;
		const unsigned int prefix = 4 / descriptor.stride;
		const unsigned char *data = owner.PeekDynamicPrefix(descriptor.stride, prefix, &observed);
		result |= Check(data && observed == handle && data[0] == 0x09 && data[3] == 0x09 &&
			!owner.PeekDynamicPrefix(descriptor.stride, prefix + 1, &observed) && !observed.isValid() &&
			!owner.PeekDynamicPrefix(1, prefix, &observed) &&
			!owner.PeekDynamicPrefix(descriptor.stride, 0, &observed) &&
			!owner.PeekDynamicPrefix(descriptor.stride, prefix, nullptr),
			"resident prefix requires exact stride and initialized submission range");
		GpuHandle rejected(1, 1);
		result |= Check((binding == RENDER_BUFFER_VERTEX ?
			owner.AcquireVertexRange(4, 0, 1, 1, &rejected) :
			owner.AcquireIndexRange(RENDER_FORMAT_R16_UINT, 0, 2, 1, &rejected)) ==
				RENDER_RESULT_INVALID_ARGUMENT && !rejected.isValid(),
			"full-overwrite first discard cannot authorize untouched bytes");

		// Write a disjoint range, then a lower one. A later discard must
		// invalidate both, even if the last write is shorter.
		result |= Check(owner.Lock(8, 4, RENDER_BUFFER_UPDATE_NO_OVERWRITE,
			&bytes) == RENDER_RESULT_OK && bytes && std::memcmp(bytes, zero, 4) == 0 &&
			NativeW3DBufferOwnerTestAccess::WrittenEnd(owner) == 4,
			"append into a known zero suffix clears reused staging");
		result |= Check(!owner.PeekDynamicPrefix(descriptor.stride, prefix, &observed) &&
			!observed.isValid(), "a locked buffer cannot supply a resident prefix");
		if (bytes) Fill(bytes, 4, 0xA3);
		result |= Check(owner.Unlock() == RENDER_RESULT_OK &&
			NativeW3DBufferOwnerTestAccess::WrittenEnd(owner) == 12,
			"a disjoint append extends the written prefix bound");
		result |= Check(!owner.PeekDynamicPrefix(descriptor.stride, 3 * prefix, &observed) &&
			!observed.isValid() && owner.PeekDynamicPrefix(descriptor.stride, prefix, &observed) &&
			observed == handle, "written end cannot promote a hole to a resident prefix");
		result |= Check(owner.Lock(0, 4, RENDER_BUFFER_UPDATE_PRESERVE,
			&bytes) == RENDER_RESULT_OK && bytes &&
			static_cast<unsigned char *>(bytes)[0] == 0x09,
			"a lower preserve reloads its exact authoritative range");
		if (bytes) Fill(bytes, 4, 0x46);
		result |= Check(owner.Unlock() == RENDER_RESULT_OK &&
			NativeW3DBufferOwnerTestAccess::WrittenEnd(owner) == 12,
			"a shorter write cannot lower the written prefix bound");
		result |= Check(owner.Lock(0, 4, RENDER_BUFFER_UPDATE_DISCARD,
			&bytes) == RENDER_RESULT_OK && bytes && std::memcmp(bytes, zero, 4) == 0 &&
			NativeW3DBufferOwnerTestAccess::WrittenEnd(owner) == 0 &&
			NativeW3DBufferOwnerTestAccess::AuthoritativeData(owner)[0] == 0x46 &&
			NativeW3DBufferOwnerTestAccess::AuthoritativeData(owner)[8] == 0xA3,
			"partial discard invalidates both writes without clearing old storage");
		if (bytes) Fill(bytes, 4, 0x31);
		result |= Check(owner.Unlock() == RENDER_RESULT_OK &&
			NativeW3DBufferOwnerTestAccess::WrittenEnd(owner) == 4,
			"discard publication starts a fresh prefix bound");
		unsigned char fresh[16] = {};
		std::memset(fresh, 0x31, 4);
		result |= Check(owner.Lock(2, 8, RENDER_BUFFER_UPDATE_NO_OVERWRITE, &bytes) ==
			RENDER_RESULT_OK && bytes && std::memcmp(bytes, fresh + 2, 8) == 0,
			"nonzero offset copies just the preserved overlap before zeroing");
		result |= Check(owner.Unlock() == RENDER_RESULT_OK,
			"partial overlap publishes its exact byte interval");
		result |= Check(owner.Lock(0, 0, RENDER_BUFFER_UPDATE_PRESERVE, &bytes) ==
			RENDER_RESULT_OK && bytes && std::memcmp(bytes, fresh, sizeof(fresh)) == 0,
			"preserve across the discard boundary zeroes the old suffix on demand");
		result |= Check(owner.Unlock() == RENDER_RESULT_OK &&
			device.BufferEquals(handle, fresh, sizeof(fresh)),
			"whole-buffer update after discard cannot revive old bytes");

		result |= Check(owner.LockForFullOverwrite(0, 0,
			RENDER_BUFFER_UPDATE_PRESERVE, &bytes) == RENDER_RESULT_OK,
			"zero-count full-overwrite lock spans the remaining buffer");
		Fill(bytes, 16, 0x11);
		unsigned char expected[16];
		std::memset(expected, 0x11, sizeof(expected));
		result |= Check(owner.Unlock() == RENDER_RESULT_OK &&
			device.LastBytes() == sizeof(expected) &&
			device.BufferEquals(handle, expected, sizeof(expected)) &&
			resources.DescribeBuffer(handle, &description) == RENDER_RESULT_OK &&
			description.authority == NATIVE_W3D_CONTENT_CPU,
			"full-overwrite publishes every final byte and restores full CPU authority");
		result |= Check(owner.Lock(4, 4, RENDER_BUFFER_UPDATE_NO_OVERWRITE,
			&bytes) == RENDER_RESULT_OK && bytes != nullptr &&
			std::memcmp(bytes, expected + 4, 4) == 0,
			"default no-overwrite still prefills from authoritative bytes");
		Fill(bytes, 4, 0x22);
		std::memset(expected + 4, 0x22, 4);
		result |= Check(owner.Unlock() == RENDER_RESULT_OK,
			"default seeded lock publishes before opt-in staging reuse");

		unsigned char poison[16];
		std::memset(poison, 0xB7, sizeof(poison));
		unsigned char *staging = NativeW3DBufferOwnerTestAccess::StagingData(owner);
		if (staging == nullptr ||
			NativeW3DBufferOwnerTestAccess::StagingCapacity(owner) != sizeof(poison))
		{
			result |= Check(false, "full-overwrite fixture requires retained staging");
			(void)owner.Reset();
			continue;
		}
		Fill(staging, sizeof(poison), 0xB7);
		result |= Check(owner.LockForFullOverwrite(8, 4,
			RENDER_BUFFER_UPDATE_NO_OVERWRITE, &bytes) == RENDER_RESULT_OK &&
			bytes == staging && std::memcmp(staging, poison, sizeof(poison)) == 0 &&
			std::memcmp(NativeW3DBufferOwnerTestAccess::AuthoritativeData(owner),
				expected, sizeof(expected)) == 0,
			"opt-in full-overwrite skips prefill without mutating authoritative storage");
		void *nested = reinterpret_cast<void *>(1);
		result |= Check(owner.LockForFullOverwrite(0, 4,
			RENDER_BUFFER_UPDATE_PRESERVE, &nested) == RENDER_RESULT_INVALID_ARGUMENT &&
			nested == nullptr && owner.IsLocked(),
			"full-overwrite nested lock rejects without changing the active span");
		Fill(bytes, 4, 0x33);
		std::memset(expected + 8, 0x33, 4);
		result |= Check(std::memcmp(staging + 4, poison + 4, 12) == 0 &&
			owner.Unlock() == RENDER_RESULT_OK && device.LastOffset() == 8 &&
			device.LastBytes() == 4 &&
			device.LastMode() == RENDER_BUFFER_UPDATE_NO_OVERWRITE &&
			device.BufferEquals(handle, expected, sizeof(expected)) &&
			std::memcmp(NativeW3DBufferOwnerTestAccess::AuthoritativeData(owner),
				expected, sizeof(expected)) == 0,
			"full-overwrite exposes/publishes only its span and preserves outside storage");
		result |= Check(owner.Lock(8, 4, RENDER_BUFFER_UPDATE_PRESERVE,
			&bytes) == RENDER_RESULT_OK && bytes != nullptr &&
			std::memcmp(bytes, expected + 8, 4) == 0,
			"default preserve remains seeded after full-overwrite publication");
		Fill(bytes, 4, 0x33);
		result |= Check(owner.Unlock() == RENDER_RESULT_OK,
			"default preserve retains its original unlock path");

		void *rejectedBytes = reinterpret_cast<void *>(1);
		result |= Check(owner.LockForFullOverwrite(17, 1,
			RENDER_BUFFER_UPDATE_NO_OVERWRITE, &rejectedBytes) ==
				RENDER_RESULT_INVALID_ARGUMENT && rejectedBytes == nullptr &&
			owner.LockForFullOverwrite(15, 2, RENDER_BUFFER_UPDATE_NO_OVERWRITE,
				&rejectedBytes) == RENDER_RESULT_INVALID_ARGUMENT &&
			owner.LockForFullOverwrite(static_cast<size_t>(-1), 1,
				RENDER_BUFFER_UPDATE_NO_OVERWRITE, &rejectedBytes) ==
				RENDER_RESULT_INVALID_ARGUMENT &&
			owner.LockForFullOverwrite(16, 0, RENDER_BUFFER_UPDATE_PRESERVE,
				&rejectedBytes) == RENDER_RESULT_INVALID_ARGUMENT &&
			owner.LockForFullOverwrite(4, 4, RENDER_BUFFER_UPDATE_DISCARD,
				&rejectedBytes) == RENDER_RESULT_INVALID_ARGUMENT &&
			owner.LockForFullOverwrite(0, 4, static_cast<RenderBufferUpdateMode>(3),
				&rejectedBytes) == RENDER_RESULT_INVALID_ARGUMENT &&
			owner.LockForFullOverwrite(0, 4, RENDER_BUFFER_UPDATE_PRESERVE,
				nullptr) == RENDER_RESULT_INVALID_ARGUMENT &&
			!owner.IsLocked() && std::memcmp(
				NativeW3DBufferOwnerTestAccess::AuthoritativeData(owner),
				expected, sizeof(expected)) == 0,
			"full-overwrite preserves null/mode/range/overflow/discard admission");
		Fill(staging, sizeof(poison), 0xB7);
		result |= Check(owner.LockForFullOverwrite(0, 4,
			RENDER_BUFFER_UPDATE_DISCARD, &bytes) == RENDER_RESULT_OK &&
			std::memcmp(staging, poison, sizeof(poison)) == 0 &&
			NativeW3DBufferOwnerTestAccess::WrittenEnd(owner) == 0 &&
			std::memcmp(NativeW3DBufferOwnerTestAccess::AuthoritativeData(owner),
				expected, sizeof(expected)) == 0,
			"full-overwrite discard invalidates without clearing staging or private image");
		Fill(bytes, 4, 0x44);
		result |= Check(owner.Unlock() == RENDER_RESULT_OK &&
			(binding == RENDER_BUFFER_VERTEX ?
				owner.AcquireVertexRange(4, 0, 1, 1, &rejected) :
				owner.AcquireIndexRange(RENDER_FORMAT_R16_UINT, 0, 2, 1, &rejected)) ==
				RENDER_RESULT_INVALID_ARGUMENT && !rejected.isValid(),
			"full-overwrite repeated discard revokes the previously initialized tail");
		result |= Check(owner.Lock(8, 4, RENDER_BUFFER_UPDATE_NO_OVERWRITE,
			&bytes) == RENDER_RESULT_OK && bytes != nullptr &&
			std::memcmp(bytes, zero, 4) == 0,
			"default tail prefill observes full-overwrite discard authority clearing");
		Fill(bytes, 4, 0xA6);
		result |= Check(owner.Unlock() == RENDER_RESULT_OK &&
			!owner.PeekDynamicPrefix(descriptor.stride, 3 * prefix, &observed) &&
			!observed.isValid(),
			"materializing a gap does not grant submission authority");
		// Poison the retained lock allocation. Neither it nor the old physical
		// tail may leak into a later lock crossing the newly materialized gap.
		Fill(staging, sizeof(poison), 0xB7);
		std::memset(fresh, 0x44, 4);
		std::memset(fresh + 8, 0xA6, 4);
		result |= Check(owner.Lock(0, 12, RENDER_BUFFER_UPDATE_PRESERVE, &bytes) ==
			RENDER_RESULT_OK && bytes && std::memcmp(bytes, fresh, 12) == 0,
			"disjoint write after discard keeps the intervening hole logically zero");
		result |= Check(owner.Unlock() == RENDER_RESULT_OK,
			"explicitly filling a gap restores contiguous authority");
		data = owner.PeekDynamicPrefix(descriptor.stride, 3 * prefix, &observed);
		result |= Check(data && data != staging && observed == handle &&
			std::memcmp(data, fresh, 12) == 0 &&
			!owner.PeekDynamicPrefix(descriptor.stride, 4 * prefix, &observed),
			"only the explicitly filled prefix becomes readable after closing a gap");

		device.FailUpdate(true);
		result |= Check(owner.LockForFullOverwrite(12, 4,
			RENDER_BUFFER_UPDATE_NO_OVERWRITE, &bytes) == RENDER_RESULT_OK,
			"full-overwrite obtains a bounded failure-injection span");
		Fill(bytes, 4, 0x55);
		result |= Check(owner.Unlock() == RENDER_RESULT_FAILED &&
			owner.HasFailedMutation() && !owner.IsLocked() &&
			NativeW3DBufferOwnerTestAccess::WrittenEnd(owner) == 12 &&
			(binding == RENDER_BUFFER_VERTEX ? owner.AcquireVertexBinding(&rejected) :
				owner.AcquireIndexBinding(&rejected)) == RENDER_RESULT_FAILED &&
			!rejected.isValid() &&
			owner.LockForFullOverwrite(12, 4, RENDER_BUFFER_UPDATE_NO_OVERWRITE,
				&rejectedBytes) == RENDER_RESULT_FAILED && rejectedBytes == nullptr &&
			owner.LockForFullOverwrite(0, 16, RENDER_BUFFER_UPDATE_PRESERVE,
				&rejectedBytes) == RENDER_RESULT_FAILED && rejectedBytes == nullptr,
			"full-overwrite publication failure revokes binding and forbids stale retry");
		result |= Check(!owner.PeekDynamicPrefix(descriptor.stride, prefix, &observed) &&
			!observed.isValid(), "failed mutation revokes the earlier resident prefix");
		device.FailUpdate(false);
		device.FailCreate(true);
		result |= Check(owner.LockForFullOverwrite(0, 16,
			RENDER_BUFFER_UPDATE_DISCARD, &rejectedBytes) == RENDER_RESULT_FAILED &&
			rejectedBytes == nullptr && resources.IsValid(handle),
			"full-overwrite failed recreation retains the retryable old generation");
		device.FailCreate(false);
		result |= Check(owner.LockForFullOverwrite(0, 0,
			RENDER_BUFFER_UPDATE_DISCARD, &bytes) == RENDER_RESULT_OK &&
			std::memcmp(NativeW3DBufferOwnerTestAccess::AuthoritativeData(owner),
				zero, sizeof(zero)) == 0,
			"full-overwrite retry recreates through offset-zero discard with clean authority");
		Fill(bytes, 16, 0x66);
		std::memset(expected, 0x66, sizeof(expected));
		GpuHandle recovered;
		result |= Check(owner.Unlock() == RENDER_RESULT_OK &&
			(binding == RENDER_BUFFER_VERTEX ? owner.AcquireVertexBinding(&recovered) :
				owner.AcquireIndexBinding(&recovered)) == RENDER_RESULT_OK &&
			recovered != handle && !resources.IsValid(handle) &&
			device.BufferEquals(recovered, expected, sizeof(expected)) &&
			resources.DescribeBuffer(recovered, &description) == RENDER_RESULT_OK &&
			description.authority == NATIVE_W3D_CONTENT_CPU &&
			!owner.HasFailedMutation() && owner.Reset() == RENDER_RESULT_OK &&
			NativeW3DBufferOwnerTestAccess::WrittenEnd(owner) == 0 &&
			NativeW3DBufferOwnerTestAccess::StagingCapacity(owner) == 0,
			"full-overwrite recovery publishes all bytes on a new generation and reset frees staging");
	}
	result |= Check(device.LiveCount() == liveBefore,
		"full-overwrite vertex/index fixtures retain no backend allocation");
	return result;
}

}

int RunRigidFailureDestructorRetirement()
{
	using namespace rts::render;
	class StickyFailureOwner : public IGameRenderClientNativeOwner
	{
	public:
		explicit StickyFailureOwner(NativeW3DResources &resources) :
			table(resources), sticky(false), failure(RENDER_RESULT_FAILED), liveAtBarrier(0),
			lockOutput(0), clearedOutputsAtBarrier(0) {}
		bool IsInitialized() const override { return true; }
		bool IsOperational() const override { return true; }
		GameRenderTargetKind ActiveRenderTargetKind() const override
			{ return GAME_RENDER_TARGET_BACK_BUFFER; }
		RenderResult FlushGameRigidDraws() override
		{
			if (!sticky) return RENDER_RESULT_OK;
			if (table.IsValid(watched)) ++liveAtBarrier;
			if (lockOutput != 0 && *lockOutput == 0) ++clearedOutputsAtBarrier;
			return failure;
		}
		NativeW3DResources &table;
		GpuHandle watched;
		bool sticky;
		RenderResult failure;
		unsigned int liveAtBarrier;
		void **lockOutput;
		unsigned int clearedOutputsAtBarrier;
	};
	int result = 0;
	for (unsigned int mode = 0; mode < 3; ++mode)
	{
		FakeRenderDevice device;
		NativeW3DResourceHost host(8);
		NativeW3DResources resources(16);
		result |= Check(host.Attach(&device, device.immediateContext()) == RENDER_RESULT_OK &&
			resources.BindHost(&host) == RENDER_RESULT_OK &&
			BindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK,
			"sticky buffer fixture binds a real ticket table");
		StickyFailureOwner gameOwner(resources);
		IGameRenderClientNativeOwner *previous = GetGameRenderClientNativeOwner();
		SetGameRenderClientNativeOwner(&gameOwner);
		BufferDescriptor descriptor;
		descriptor.byteCount = 36;
		descriptor.stride = 12;
		descriptor.binding = RENDER_BUFFER_VERTEX;
		descriptor.usage = RENDER_USAGE_DEFAULT;
		const unsigned int destroyedBefore = device.DestroyCount();
		{
			NativeW3DBufferOwner buffer;
			result |= Check(buffer.Create(descriptor) == RENDER_RESULT_OK &&
				buffer.AcquireVertexBinding(&gameOwner.watched) == RENDER_RESULT_OK,
				"sticky buffer fixture creates an actual cleanup ticket and captures its identity");
			gameOwner.sticky = true;
			const unsigned int updatesBefore = device.UpdateCount();
			void *outputData = reinterpret_cast<void *>(1);
			gameOwner.lockOutput = &outputData;
			result |= Check(buffer.Lock(0, 36, RENDER_BUFFER_UPDATE_PRESERVE, &outputData) ==
				RENDER_RESULT_FAILED && outputData == 0,
				"failed rigid flush clears an ordinary lock's previous output pointer");
			outputData = reinterpret_cast<void *>(1);
			result |= Check(buffer.LockForFullOverwrite(0, 36, RENDER_BUFFER_UPDATE_PRESERVE,
				&outputData) == RENDER_RESULT_FAILED && outputData == 0 &&
				gameOwner.clearedOutputsAtBarrier == 2 && !buffer.IsLocked() &&
				device.UpdateCount() == updatesBefore && resources.IsValid(gameOwner.watched) &&
				gameOwner.failure == RENDER_RESULT_FAILED,
				"both lock outputs clear before the failed barrier without acquiring or updating storage");
			gameOwner.lockOutput = 0;
			if (mode == 1)
				result |= Check(buffer.Reset() == RENDER_RESULT_FAILED &&
					!resources.IsValid(gameOwner.watched),
					"explicit Reset preserves the original draw error after mandatory cleanup");
			if (mode == 2) device.FailDestroy(true);
		}
		result |= Check(gameOwner.liveAtBarrier != 0 &&
			gameOwner.failure == RENDER_RESULT_FAILED && !resources.IsValid(gameOwner.watched) &&
			device.DestroyCount() == destroyedBefore + (mode == 2 ? 0U : 1U),
			"sticky failure buffer destructor releases exactly once without clearing its draw error");
		SetGameRenderClientNativeOwner(previous);
		result |= Check(UnbindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK,
			"sticky buffer fixture unbinds its exact publication");
		if (mode == 2)
		{
			result |= Check(resources.Shutdown() == RENDER_RESULT_FAILED && device.LiveCount() == 1,
				"failed physical buffer retirement remains owned and reachable for shutdown retry");
			device.FailDestroy(false);
		}
		result |= Check(resources.Shutdown() == RENDER_RESULT_OK && device.LiveCount() == 0 &&
			device.DestroyCount() == destroyedBefore + 1 &&
			resources.BindHost(&host) == RENDER_RESULT_OK && resources.Shutdown() == RENDER_RESULT_OK &&
			host.Detach() == RENDER_RESULT_OK,
			"buffer destructor leaves no orphan ticket blocking shutdown or replacement binding");
	}
	return result;
}

static int RunTerrainLightContract(FakeRenderDevice &device)
{
	using namespace rts::render;
	using Vertex = VertexFormatXYZDUV2;
	Vertex expected[12];
	std::memset(expected, 0x52, sizeof(expected));
	HeightMapDynamicLightVertex input[6] = {};
	for (unsigned i = 0; i < 6; ++i) input[i].diffuse = 0xff294300 + i;
	input[1].applyLighting = input[3].applyLighting = 1;
	expected[2].diffuse = input[1].diffuse;
	expected[7].diffuse = input[3].diffuse;
	NativeTerrainLightUpdate patch = {input, 6, 1, 6, 3, sizeof(Vertex), offsetof(Vertex, diffuse)};
	NativeTerrainLightReceipt transfer;
	auto *tile = NEW_REF(DX8VertexBufferClass,(DX8_FVF_XYZDUV2, 12));
	GpuHandle handle;
	void *view = nullptr;
	int result = Check(tile && tile->Lock_Buffer(0, 0, 0, &view) && view, "lock terrain baseline");
	if (!result)
	{
		Fill(view, sizeof(expected), 0x52);
		result |= Check(tile->Unlock_Buffer() && tile->Acquire_Native_Vertex_Buffer(&handle),
			"initialize complete terrain image");
		Fill(view, sizeof(expected), 0xEE);
		const unsigned generation = tile->Get_Generation();
		result |= Check(tile->Update_Terrain_Light(patch, transfer) && transfer.stable &&
			transfer.submitted == 6 && transfer.changed == 2 && generation != tile->Get_Generation() &&
			device.LastOffset() == 2 * sizeof(Vertex) && device.LastBytes() == 6 * sizeof(Vertex) &&
			device.BufferEquals(handle, expected, sizeof(expected)),
			"only the first through last changed vertex transfer, preserving gaps and masked colors");
		const unsigned after = tile->Get_Generation(), writes = device.UpdateAttemptCount();
		result |= Check(tile->Update_Terrain_Light(patch, transfer) && transfer.stable &&
			!transfer.submitted && !transfer.changed && device.UpdateAttemptCount() == writes &&
			after == tile->Get_Generation(), "stable unchanged tile keeps its generation and skips the backend");
		patch.rowStride = UINT_MAX;
		result |= Check(!tile->Update_Terrain_Light(patch, transfer) && device.UpdateAttemptCount() == writes &&
			after == tile->Get_Generation(), "an overflowing final row cannot reach the backend");
		patch.rowStride = 6;
	}
	if (tile) tile->Release_Ref();

	NativeW3DBufferOwner owner;
	BufferDescriptor descriptor;
	descriptor.usage = RENDER_USAGE_DEFAULT;
	descriptor.binding = RENDER_BUFFER_VERTEX;
	descriptor.byteCount = sizeof(expected);
	descriptor.stride = sizeof(Vertex);
	result |= Check(owner.Create(descriptor) == RENDER_RESULT_OK &&
		owner.UpdateTerrainLight(patch, transfer) == RENDER_RESULT_OK && !transfer.stable &&
		transfer.submitted == 12, "unmaterialized suffix requires the complete zero-seeded image");
	if (!result)
	{
		const auto *bytes = NativeW3DBufferOwnerTestAccess::AuthoritativeData(owner);
		std::memcpy(expected, bytes, sizeof(expected));
		input[1].diffuse ^= 0xff;
		input[3].diffuse ^= 0xaa;
		device.FailUpdate(true);
		result |= Check(owner.UpdateTerrainLight(patch, transfer) == RENDER_RESULT_FAILED &&
			!owner.IsLocked() && owner.HasFailedMutation() && !transfer.submitted &&
			!std::memcmp(bytes, expected, sizeof(expected)),
			"rejected update restores every edited byte and latches failure");
		device.FailUpdate(false);
	}
	result |= Check(owner.Reset() == RENDER_RESULT_OK, "release the terrain test owner");
	return result;
}

static int RunVertexUpdateContract(bool enabled)
{
	using namespace rts::render;
	FakeRenderDevice device;
	NativeW3DResourceHost host(8);
	NativeW3DResources resources(16);
	int result = Check(host.Attach(&device, device.immediateContext()) == RENDER_RESULT_OK &&
		resources.BindHost(&host) == RENDER_RESULT_OK &&
		BindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK,
		"vertex update fixture binds a fresh resource table");
	constexpr unsigned stride = 3 * sizeof(float);
	for (bool dynamic : {false, true})
	{
		auto *buffer = NEW_REF(DX8VertexBufferClass,(DX8_FVF_XYZ, 8,
			dynamic ? DX8VertexBufferClass::USAGE_DYNAMIC : DX8VertexBufferClass::USAGE_DEFAULT));
		unsigned char expected[8 * stride];
		std::memset(expected, 0x52, sizeof(expected));
		GpuHandle handle;
		unsigned first = UINT_MAX;
		{
			DX8VertexBufferClass::WriteLockClass initial(buffer);
			void *view = initial.Get_Vertex_Array();
			if (view) std::memcpy(view, expected, sizeof(expected));
			result |= Check(view && initial.Commit() &&
				buffer->Acquire_Native_Vertex_Buffer(stride, 0, 0, 8, &handle),
				"complete initial upload enables a later bounded update");
			if (view) std::memset(view, 0xEF, sizeof(expected));
		}
		const unsigned oldGeneration = buffer->Get_Generation();
		const unsigned before = device.UpdateCount();
		bool selected = false;
		{
			DX8VertexBufferClass::WriteLockClass edit(buffer, stride, first, [&](NativeVertexSpan &span) {
				void *nested = nullptr;
				selected = true;
				result |= Check(!buffer->Lock_Buffer(0, 0, 0, &nested) && !nested &&
					!buffer->Unlock_Buffer(), "selection rejects reentrant lock and unlock");
				return dynamic ? span.AppendPairs(2) : span.Include(5, 1) && span.Include(2, 1);
			});
			auto *view = static_cast<unsigned char *>(edit.Get_Vertex_Array());
			result |= Check(view && selected == enabled && first == (enabled && !dynamic ? 2 : 0),
				"only enabled updates resolve the affected vertex interval");
			if (view && dynamic)
			{
				std::memset(view, 0x37, 4 * stride);
				std::memset(expected, 0x37, 4 * stride);
			}
			else if (view && first <= 2)
			{
				view[(2 - first) * stride] = expected[2 * stride] = 0x28;
				view[(5 - first) * stride] = expected[5 * stride] = 0x58;
			}
			result |= Check(edit.Commit() && device.UpdateCount() == before + 1 &&
				device.LastMode() == RENDER_BUFFER_UPDATE_PRESERVE &&
				device.LastOffset() == first * stride && device.LastBytes() == (enabled ? 4 : 8) * stride &&
				device.BufferEquals(handle, expected, sizeof(expected)) &&
				buffer->Get_Generation() != oldGeneration,
				"one upload preserves untouched fields, interior gaps and the stale tail");
		}
		if (enabled)
		{
			DX8VertexBufferClass::WriteLockClass rejected(buffer, stride, first,
				[dynamic](NativeVertexSpan &span) {
					return dynamic ? span.AppendPairs(UINT_MAX) : span.Include(7, 2);
				});
			result |= Check(!rejected.Is_Locked() && !rejected.Commit() && device.UpdateCount() == before + 1,
				"invalid spans fail before publication");
		}
		{
			DX8VertexBufferClass::WriteLockClass empty(buffer, stride, first,
				[](NativeVertexSpan &) { return true; });
			result |= Check(empty.Commit() && device.LastBytes() == (enabled ? stride : sizeof(expected)) &&
				device.BufferEquals(handle, expected, sizeof(expected)),
				"empty passes retain an ordered publication without changing bytes");
		}
		{
			DX8VertexBufferClass::WriteLockClass held(buffer, stride, first,
				[](NativeVertexSpan &span) { return span.Include(3, 1); });
			result |= Check(held.Is_Locked() && device.recoverDevice() == RENDER_RESULT_OK &&
				host.ReplaceContext(device.immediateContext()) == RENDER_RESULT_OK &&
				resources.RestoreStaticBuffersAfterRecovery() == RENDER_RESULT_OK,
				"recover while a range is staged");
			if (dynamic)
				result |= Check(!held.Commit() && !buffer->Is_Valid(),
					"lost dynamic authority rejects staged publication");
			else
				result |= Check(held.Commit() && device.BufferEquals(handle, expected, sizeof(expected)),
					"static recovery restores the full image including previous edits");
		}
		if (dynamic)
		{
			DX8VertexBufferClass::WriteLockClass retry(buffer, NATIVE_BUFFER_LOCK_DISCARD);
			if (retry.Is_Locked()) std::memcpy(retry.Get_Vertex_Array(), expected, sizeof(expected));
			result |= Check(retry.Commit() && buffer->Is_Valid(), "fresh discard recovers dynamic storage");
		}
		{
			DX8VertexBufferClass::WriteLockClass failed(buffer, stride, first,
				[](NativeVertexSpan &span) { return span.Include(2, 1); });
			device.FailUpdate(true);
			result |= Check(failed.Is_Locked() && !failed.Commit() && !buffer->Is_Valid(),
				"failed range publication poisons the owner");
			device.FailUpdate(false);
		}
		buffer->Release_Ref();
	}
	result |= Check(UnbindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK &&
		resources.Shutdown() == RENDER_RESULT_OK && host.Detach() == RENDER_RESULT_OK &&
		device.LiveCount() == 0, "vertex update locks release every pin");
	return result;
}

#if defined(_WIN64)
// Exercise the actual fallback after a nested warm probe misses. Try reset
// both before and after destroying each rejected generic access.
static int CheckNestedVertexReservations(unsigned short type)
{
	using namespace rts::render;
	int result = 0;
	const unsigned short counts[] = {0, 4, 65535};
	for (unsigned short count : counts)
	{
		{
			DynamicVBAccessClass nested(type, dynamic_fvf_type, count);
			DynamicVBAccessClass::WriteLockClass lock(&nested);
			result |= Check(!nested.Is_Valid() && !nested.Get_Sorted_Vertex_Data() &&
				!lock.Is_Locked() && !lock.Get_Formatted_Vertex_Array() && !lock.Commit() &&
				Reset_Native_W3D_Buffer_Allocators(false) == RENDER_RESULT_INVALID_ARGUMENT,
				"nested generic vertex request cannot acquire or reset an occupied pool");
		}
		result |= Check(Reset_Native_W3D_Buffer_Allocators(true) == RENDER_RESULT_INVALID_ARGUMENT,
			"rejected vertex destruction leaves the outer reservation busy");
	}
	return result;
}

static int RunNestedBufferContract()
{
	using namespace rts::render;
	int result = 0;
	DynamicVBAccessClass::_Deinit();
	DynamicIBAccessClass::_Deinit();
#if defined(_M_X64) || defined(__x86_64__)
	result |= Check(!CanPackSortedStreak(4, 6), "cold pair cannot lend a write pin");
#endif
	const unsigned short types[] = {BUFFER_TYPE_DYNAMIC_SORTING, BUFFER_TYPE_DYNAMIC_DX8};
	for (unsigned short type : types)
	{
		{
			DynamicVBAccessClass outer(type, dynamic_fvf_type, 8);
			DynamicVBAccessClass::WriteLockClass lock(&outer);
			auto *vertices = lock.Get_Formatted_Vertex_Array();
			if (vertices) Fill(vertices, 8 * sizeof(*vertices), 0x2b);
			result |= CheckNestedVertexReservations(type);
			result |= Check(vertices && *reinterpret_cast<unsigned char *>(vertices) == 0x2b &&
				lock.Commit() && outer.Is_Valid(), "outer vertex writer survives nested probes");
			result |= CheckNestedVertexReservations(type);
		}
		{
			DynamicVBAccessClass next(type, dynamic_fvf_type, 4);
			result |= Check(next.Is_Valid() &&
				next.Get_Vertex_Buffer_Offset() == 8 * sizeof(VertexFormatXYZNDUV2),
				"only the outer vertex writer advances the cursor");
		}
		{
			DynamicIBAccessClass outer(type, 6);
			DynamicIBAccessClass::WriteLockClass lock(&outer);
			auto *indices = lock.Get_Index_Array();
			if (indices) Fill(indices, 6 * sizeof(*indices), 0x13);
			const unsigned short counts[] = {0, 6, 65535};
			for (unsigned short count : counts)
			{
				{
					DynamicIBAccessClass nested(type, count);
					DynamicIBAccessClass::WriteLockClass rejected(&nested);
					result |= Check(!nested.Is_Valid() && !nested.Get_Sorted_Index_Data() &&
						!rejected.Is_Locked() && !rejected.Get_Index_Array() && !rejected.Commit() &&
						Reset_Native_W3D_Buffer_Allocators(false) == RENDER_RESULT_INVALID_ARGUMENT,
						"nested index request cannot acquire or reset an occupied pool");
				}
				result |= Check(Reset_Native_W3D_Buffer_Allocators(true) == RENDER_RESULT_INVALID_ARGUMENT,
					"rejected index destruction leaves the outer reservation busy");
			}
			result |= Check(indices && indices[5] == 0x1313 && lock.Commit() && outer.Is_Valid(),
				"outer index writer survives nested probes");
		}
		{
			DynamicIBAccessClass next(type, 3);
			result |= Check(next.Is_Valid() && next.Get_Index_Buffer_Offset() == 6 * sizeof(unsigned short),
				"only the outer index writer advances the cursor");
		}
	}
#if defined(_M_X64) || defined(__x86_64__)
	// The sorted writer has consumed 8+4 vertices and 6+3 indices in
	// independent 5000-entry pools. Either growth must keep ordinary scopes.
	result |= Check(CanPackSortedStreak(4988, 4991) &&
		!CanPackSortedStreak(4989, 6) && !CanPackSortedStreak(4, 4992) &&
		!CanPackSortedStreak(4, 0) && !CanPackSortedStreak(0, 6),
		"warm streak pair checks both live remaining capacities");
	{
		DynamicIBAccessClass held(BUFFER_TYPE_DYNAMIC_SORTING, 3);
		result |= Check(held.Is_Valid() && !CanPackSortedStreak(4, 6), "busy index excludes paired writes");
	}
	{
		DynamicVBAccessClass held(BUFFER_TYPE_DYNAMIC_SORTING, dynamic_fvf_type, 4);
		result |= Check(held.Is_Valid() && !CanPackSortedStreak(4, 6), "busy vertex excludes paired writes");
	}
	result |= Check(CanPackSortedStreak(4, 6), "failed probes never claim either stream");
#endif
	DynamicVBAccessClass::_Deinit();
	DynamicIBAccessClass::_Deinit();
	return result;
}

static int RunBillboardStreamContract(rts::render::NativeW3DResources &resources)
{
	using namespace rts::render;
	using Stream = DynamicVBAccessClass::BillboardStream;
	int result = 0;
	DynamicVBAccessClass::_Deinit();
	result |= Check(!Stream(4).Data(), "cold billboard stream defers pool creation");
	const VertexFormatXYZNDUV2 *base = nullptr;
	const FVFInfoClass *format = nullptr;
	{
		DynamicVBAccessClass vb(BUFFER_TYPE_DYNAMIC_SORTING, dynamic_fvf_type, 3);
		DynamicVBAccessClass::WriteLockClass lock(&vb);
		auto *vertices = lock.Get_Formatted_Vertex_Array();
		if (vertices) Fill(vertices, 3 * sizeof(*vertices), 0x25);
		result |= Check(vertices && lock.Commit() && !Stream(4).Data(),
			"billboard cannot overlap an active generic writer");
		base = static_cast<const VertexFormatXYZNDUV2 *>(vb.Get_Sorted_Vertex_Data());
		format = &vb.FVF_Info();
	}
	if (!base) return result | Check(false, "ordinary sorted pool initialized");
	bool rejected = false;
	std::thread foreign([&] { rejected = !Stream(4).Data(); });
	foreign.join();
	result |= Check(rejected && !Stream(0).Data() && !Stream(5).Data() &&
		!Stream(65536).Data() && !Stream(65532).Data(),
		"reject foreign, empty, non-quad, overflow and growth before moving the cursor");
	NativeGameRenderOwnerScope pin;
	format->Set_FVF_Size(1);
	result |= Check(!Stream(4).Data(), "reject nonstandard sorted stride");
	format->Set_FVF_Size(sizeof(VertexFormatXYZNDUV2));
	{
		Stream draw(16);
		auto *vertices = draw.Data();
		result |= Check(vertices == base + 3 && !draw.Committed_Data(),
			"borrow exactly the next range, hiding bytes until commit");
		if (vertices) Fill(vertices, 16 * sizeof(*vertices), 0x37);
		draw.Commit();
		result |= Check(!draw.Data() && draw.Committed_Data() == base + 3 &&
			!Stream(4).Data() &&
			Reset_Native_W3D_Buffer_Allocators(true) == RENDER_RESULT_INVALID_ARGUMENT,
			"committed billboard blocks allocation and reset until submission");
		result |= CheckNestedVertexReservations(BUFFER_TYPE_DYNAMIC_SORTING);
		result |= Check(!Stream(4).Data() && draw.Committed_Data() == base + 3 &&
			*reinterpret_cast<const unsigned char *>(base + 3) == 0x37,
			"failed generic fallback preserves committed bytes and excludes another warm draw");
		format->Set_FVF(DX8_FVF_XYZ);
		result |= Check(!draw.Committed_Data(), "recheck shared FVF after readiness callbacks");
		format->Set_FVF(dynamic_fvf_type);
		result |= Check(UnbindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK &&
			!draw.Committed_Data(), "lost owner invalidates committed access even under pin");
		result |= Check(BindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK &&
			draw.Committed_Data() == base + 3, "revalidate live owner");
	}
	{
		DynamicVBAccessClass vb(BUFFER_TYPE_DYNAMIC_SORTING, dynamic_fvf_type, 1);
		result |= Check(vb.Get_Sorted_Vertex_Data() == base + 19 &&
			*reinterpret_cast<const unsigned char *>(base + 2) == 0x25 &&
			*reinterpret_cast<const unsigned char *>(base + 18) == 0x37,
			"ordinary writer sees the exact next offset with prior bytes intact");
	}
	{
		Stream draw(4);
		result |= Check(draw.Data() == base + 20, "ordered generic and billboard reservations");
		if (draw.Data()) Fill(draw.Data(), 4 * sizeof(*base), 0x5b);
		draw.Commit();
		DynamicVBAccessClass::_Reset(false);
		result |= Check(draw.Committed_Data() == base + 20, "cursor reset preserves submitted range");
	}
	{
		DynamicVBAccessClass vb(BUFFER_TYPE_DYNAMIC_SORTING, dynamic_fvf_type, 1);
		result |= Check(vb.Get_Sorted_Vertex_Data() == base + 4,
			"advance from the live cursor after a submission reset");
	}
	DynamicVBAccessClass::_Deinit();
	return result;
}

static int RunParticleTextureLookupContract()
{
	using namespace rts::render;
	HashTemplateClass<StringClass, int *> table;
	int result = 0;
	int first, second;
	const auto check = [&](const char *name) {
		StringClass owned(name, true);
		_strlwr(owned.Peek_Buffer());
		const size_t length = std::strlen(name);
		int mismatch = Check(FindParticleTexture(table, name, length) == table.Get(owned),
			"borrowed texture lookup must resolve the live WW string key");
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		mismatch |= Check(FindPointTexture(table, name, length) == (length >= 8 ? table.Get(owned) : nullptr),
			"predicted bucket must never override live texture order");
		mismatch |= Check(FindPointTexture<true>(table, name, length) == (length >= 8 ? table.Get(owned) : nullptr),
			"C-locale SIMD lookup must use the live bucket and full key");
#endif
		return mismatch;
	};
	char name[] = "A-SmOkE.TgA";
	result |= check(name);
	table.Insert("a-smoke.tga", &first);
	table.Insert("b-smoke.tga", &second); // Same four bytes before the extension.
	result |= check(name);
	name[0] = 'B';
	result |= check(name);
	name[0] = 'A';
	table.Insert("a-smoke.tga", &second);
	result |= check(name);
	table.Remove("a-smoke.tga");
	result |= check(name);
	table.Set_Value("a-smoke.tga", &second);
	result |= check(name);
	// Exercise both hash forms, unaligned offsets and several table resizes.
	char key[65] = {};
	for (unsigned int i = 1; i <= 63; ++i)
	{
		key[i - 1] = 'a';
		table.Insert(key, &first);
		key[i - 1] = 'A';
		result |= check(key);
		key[i - 1] = 'a';
	}
	result |= check(name);
	key[63] = 'z';
	table.Insert(key, &first);
	result |= Check(!FindParticleTexture(table, key, 64) &&
		!FindParticleTexture(table, nullptr, 0) && !FindParticleTexture(table, "", 0),
		"long and empty names fall back to the ordinary asset manager");
	const char nonAscii[] = "x\xc3\xa9.tga";
	table.Insert(nonAscii, &second);
	result |= Check(!FindParticleTexture(table, nonAscii, sizeof(nonAscii) - 1),
		"multibyte filenames keep the original string conversion");
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	result |= Check(!FindPointTexture(table, nonAscii, sizeof(nonAscii) - 1) &&
		!FindPointTexture(table, key, 64) && !FindPointTexture(table, nullptr, 0),
		"point stream rejects multibyte, oversized and absent names");
	for (int i = 0; i < 63; ++i)
	{
		char high[64];
		std::memset(high, 'x', 63);
		high[i] = static_cast<char>(0xe9);
		high[63] = 0;
		table.Insert(high, &first);
		result |= Check(!FindPointTexture(table, high, 63), "high bit at any byte forces fallback");
		result |= Check(!FindPointTexture<true>(table, high, 63), "batch rejects non-ASCII in every lane");
	}
#if defined(_CPPRTTI) || defined(__cpp_rtti)
	struct ProbeTexture {
		int refs = 0;
		void Add_Ref() { ++refs; }
	} a, b;
	struct ProbeManager {
		HashTemplateClass<StringClass, ProbeTexture *> textures;
		auto &Texture_Hash() { return textures; }
		virtual ProbeTexture *Get_Texture(const char *) { return nullptr; }
	};
	struct Derived final : ProbeManager {
		ProbeTexture *Get_Texture(const char *) override { return nullptr; }
	} derived;
	ProbeManager manager;
	manager.textures.Insert("zhc-smoke.tga", &a);
	derived.textures.Insert("zhc-smoke.tga", &b);
	result |= Check(TryPointTexture(&manager, "ZHC-SmOkE.TgA") == &a && a.refs == 1 &&
		!TryPointTexture(&manager, "unknown.tga") && !TryPointTexture(&manager, nullptr) &&
		!TryPointTexture(static_cast<ProbeManager *>(&derived), "ZHC-SmOkE.TgA") && b.refs == 0,
		"only an exact title hit returns a single owned reference");
	manager.textures.Set_Value("zhc-smoke.tga", &b);
	result |= Check(TryPointTexture(&manager, "ZHC-SmOkE.TgA") == &b && a.refs == 1 && b.refs == 1,
		"replacement texture must be acquired instead of a stale reference");
	unsigned long long folded = 0;
	result |= Check(PeekBatchPointTexture(&manager, "ZHC-SmOkE.TgA", nullptr) == &b &&
		!PeekBatchPointTexture(static_cast<ProbeManager *>(&derived), "ZHC-SmOkE.TgA", nullptr) &&
		!PeekBatchPointTexture(&manager, "unknown.tga", nullptr) && b.refs == 1,
		"borrowed particle probe observes the current binding without a temporary reference");
	result |= Check(TryBatchPointTexture(&manager, "ZHC-SmOkE.TgA", &folded) == &b &&
		!TryBatchPointTexture(static_cast<ProbeManager *>(&derived), "ZHC-SmOkE.TgA", &folded) &&
		!TryBatchPointTexture(&manager, "unknown.tga", &folded) && b.refs == 2,
		"only a batch hit takes a lookup reference");
	manager.textures.Set_Value("zhc-smoke.tga", &a);
	result |= Check(PeekBatchPointTexture(&manager, "ZHC-SmOkE.TgA", nullptr) == &a &&
		a.refs == 1 && b.refs == 2, "borrowed probe must observe the replacement before reference transfer");
	result |= Check(TryBatchPointTexture(&manager, "ZHC-SmOkE.TgA", nullptr) == &a && a.refs == 2,
		"batch lookup observes replacement with counters disabled");
#if defined(_MSC_VER) && defined(_M_X64)
	result |= Check(folded == 1, "count the C-locale batch hit only");
	// Exercise a locale change on a dedicated thread with private CRT state.
	std::thread localized([&] {
		if (_configthreadlocale(_ENABLE_PER_THREAD_LOCALE) != -1 && setlocale(LC_CTYPE, "en-US"))
			result |= Check(TryBatchPointTexture(&manager, "ZHC-SmOkE.TgA", &folded) == &a &&
				folded == 1 && a.refs == 3, "a locale change must restore the ordinary CRT lookup");
	});
	localized.join();
#endif
#endif
#endif
	table.Remove_All();
	result |= check(name);
	table.Insert("a-smoke.tga", &first);
	result |= check(name);
	return result;
}
#endif

int main(int argc, char **argv)
{
	if (argc == 3 && std::strcmp(argv[1], "--vertex-update") == 0)
		return RunVertexUpdateContract(std::strcmp(argv[2], "1") == 0);
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
	if (argc == 2 && std::strcmp(argv[1], "--upload-stream") == 0)
		return RunUploadStreamContract();
#endif
	if (argc == 2 && std::strcmp(argv[1], "--rigid-failure-retirement-cpu") == 0)
		return RunRigidFailureDestructorRetirement();
	using namespace rts::render;
	int result = 0;
	const bool baselineSafeAppendMode = argc == 2 &&
		std::strcmp(argv[1], "--baseline-safe-append") == 0;
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
	if (argc == 1) result |= RunUploadStreamContract();
#endif
	result |= RunStaticMeshIndexCountContract();
	result |= RunNativeBufferPublicationContract();
#if defined(_WIN64)
	result |= RunParticleTextureLookupContract();
#endif

	BufferDescriptor staticDescriptor;
	staticDescriptor.byteCount = 16;
	staticDescriptor.stride = 4;
	staticDescriptor.binding = RENDER_BUFFER_VERTEX;
	staticDescriptor.usage = RENDER_USAGE_DEFAULT;
	NativeW3DBufferOwner unbound;
	result |= Check(unbound.Create(staticDescriptor) ==
		RENDER_RESULT_INVALID_ARGUMENT,
		"an unbound native buffer owner fails closed");
	void *unboundFullWrite = reinterpret_cast<void *>(1);
	result |= Check(unbound.LockForFullOverwrite(0, 16,
		RENDER_BUFFER_UPDATE_PRESERVE, &unboundFullWrite) ==
			RENDER_RESULT_INVALID_ARGUMENT && unboundFullWrite == nullptr,
		"an unbound full-overwrite lock rejects and clears its output");
	DX8IndexBufferClass *unboundIndex = NEW_REF(DX8IndexBufferClass,(3));
	DX8VertexBufferClass *unboundVertex = NEW_REF(DX8VertexBufferClass,(
		DX8_FVF_XYZ, 3));
	result |= Check(unboundIndex != nullptr && unboundVertex != nullptr &&
		!unboundIndex->Is_Valid() && !unboundVertex->Is_Valid() &&
		!unboundIndex->Lock_Buffer(0, 0, 0, nullptr) &&
		!unboundVertex->Lock_Buffer(0, 0, 0, nullptr),
		"native compatibility-shaped buffers fail closed without a resource table");
	{
		IndexBufferClass::WriteLockClass indexLock(unboundIndex);
		VertexBufferClass::WriteLockClass vertexLock(unboundVertex);
		result |= Check(!indexLock.Is_Locked() &&
			indexLock.Get_Index_Array() == nullptr && !indexLock.Commit() &&
			!vertexLock.Is_Locked() &&
			vertexLock.Get_Vertex_Array() == nullptr && !vertexLock.Commit(),
			"legacy lock wrappers expose an unavailable native allocation");
	}
	unboundIndex->Release_Ref();
	unboundVertex->Release_Ref();
	{
		DynamicIBAccessClass dynamicIndex(BUFFER_TYPE_DYNAMIC_DX8, 3);
		DynamicVBAccessClass dynamicVertex(BUFFER_TYPE_DYNAMIC_DX8,
			dynamic_fvf_type, 3);
		DynamicIBAccessClass::WriteLockClass indexLock(&dynamicIndex);
		DynamicVBAccessClass::WriteLockClass vertexLock(&dynamicVertex);
		result |= Check(!dynamicIndex.Is_Valid() && !dynamicVertex.Is_Valid() &&
			!indexLock.Is_Locked() && indexLock.Get_Index_Array() == nullptr &&
			!indexLock.Commit() && !vertexLock.Is_Locked() &&
			vertexLock.Get_Formatted_Vertex_Array() == nullptr &&
			!vertexLock.Commit(),
			"dynamic write wrappers fail closed without a native resource table");
	}
	DynamicIBAccessClass::_Deinit();
	DynamicVBAccessClass::_Deinit();

#if defined(_WIN64)
	{
		struct BindingDevice final : FakeRenderDevice
		{
			mutable unsigned probes = 0;
			mutable bool pinned = true;
			mutable NativeW3DResources *cycle = nullptr;
			mutable NativeW3DBufferOwner *reset = nullptr;
			mutable bool changed = false;
			bool reject = false;
			bool isOperational() const override
			{
				++probes;
				if (!IsNativeGameRenderOwnerPinnedByCurrentThread()) pinned = false;
				if (auto *table = cycle)
				{
					cycle = nullptr;
					changed = UnbindNativeW3DBufferResources(table) == RENDER_RESULT_OK &&
						BindNativeW3DBufferResources(table) == RENDER_RESULT_OK;
				}
				if (auto *owner = reset)
				{
					reset = nullptr;
					changed = owner->Reset() == RENDER_RESULT_OK;
				}
				return !reject && FakeRenderDevice::isOperational();
			}
		} backend;
		NativeW3DResourceHost bindingHost(8);
		NativeW3DResources table(8);
		NativeW3DBufferOwner vertex;
		result |= Check(bindingHost.Attach(&backend, backend.immediateContext()) == RENDER_RESULT_OK &&
			table.BindHost(&bindingHost) == RENDER_RESULT_OK &&
			BindNativeW3DBufferResources(&table) == RENDER_RESULT_OK &&
			vertex.Create(staticDescriptor) == RENDER_RESULT_OK, "create the binding probe fixture");
		backend.probes = 0;
		backend.pinned = true;
		GpuHandle live;
		result |= Check(!vertex.HasFailedMutation() && vertex.AcquireVertexBinding(&live) == RENDER_RESULT_OK &&
			live.isValid() && backend.probes == 2 && backend.pinned,
			"authority and binding each probe the current device under an owner pin");
		bool rejected = false;
		std::thread outsider([&] {
			NativeGameRenderOwnerScope pin;
			GpuHandle handle = live;
			rejected = !vertex.HasFailedMutation() &&
				vertex.AcquireVertexBinding(&handle) == RENDER_RESULT_FAILED && !handle.isValid();
		});
		outsider.join();
		result |= Check(rejected && backend.probes == 2, "foreign pins cannot probe owner-only slots");
		backend.reject = true;
		result |= Check(vertex.AcquireVertexBinding(&live) == RENDER_RESULT_FAILED && !live.isValid() &&
			!vertex.HasFailedMutation() && backend.probes == 4, "device loss does not latch a mutation");
		backend.reject = false;
		result |= Check(vertex.AcquireVertexBinding(&live) == RENDER_RESULT_OK && backend.probes == 5,
			"the original buffer is usable after device recovery");
		backend.cycle = &table;
		result |= Check(vertex.AcquireVertexBinding(&live) == RENDER_RESULT_FAILED && !live.isValid() &&
			backend.changed && !backend.cycle && !vertex.HasFailedMutation() && backend.probes == 6,
			"same-table republication inside the probe invalidates the in-progress binding");
		result |= Check(vertex.Reset() == RENDER_RESULT_OK && backend.LiveCount() == 0,
			"a stale binding can still release its exact cleanup ticket");
		result |= Check(vertex.Create(staticDescriptor) == RENDER_RESULT_OK &&
			vertex.AcquireVertexBinding(&live) == RENDER_RESULT_OK, "prime the replacement buffer");
		backend.changed = false;
		backend.reset = &vertex;
		result |= Check(vertex.AcquireVertexBinding(&live) == RENDER_RESULT_FAILED && !live.isValid() &&
			backend.changed && !backend.reset && !vertex.HasFailedMutation() && backend.LiveCount() == 0,
			"a successful virtual probe cannot resurrect a reset buffer owner");
		result |= Check(UnbindNativeW3DBufferResources(&table) == RENDER_RESULT_OK &&
			table.Shutdown() == RENDER_RESULT_OK && bindingHost.Detach() == RENDER_RESULT_OK,
			"release the binding probe fixture");
	}
#endif
	FakeRenderDevice device;
	NativeW3DResourceHost host(8);
	NativeW3DResources resources(16);
	NativeW3DResources differentResources(2);
	result |= Check(host.Attach(&device, device.immediateContext()) ==
		RENDER_RESULT_OK && resources.BindHost(&host) == RENDER_RESULT_OK &&
		BindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK &&
		BindNativeW3DBufferResources(&differentResources) ==
			RENDER_RESULT_INVALID_ARGUMENT,
		"the native buffer boundary borrows exactly one resource registry");
#if defined(_WIN64)
	{
		NativeGameRenderOwnerScope pin;
		result |= Check(IsNativeW3DBufferOwnerThread() &&
			UnbindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK &&
			!IsNativeW3DBufferOwnerThread() &&
			BindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK &&
			IsNativeW3DBufferOwnerThread(),
			"a command pin protects lifetime but never caches the buffer owner");
	}
	bool foreignOwner = true;
	std::thread foreign([&] {
		NativeGameRenderOwnerScope pin;
		foreignOwner = IsNativeW3DBufferOwnerThread();
	});
	foreign.join();
	result |= RunBillboardStreamContract(resources);
	result |= Check(!foreignOwner && IsNativeW3DBufferOwnerThread(),
		"holding the command pin never grants buffer access on another thread");
#endif
	result |= RunFullOverwriteLockContract(device, resources);
	result |= RunTerrainLightContract(device);
	result |= RunLostAuthorityWhileLocked(device, resources);
	SortingIndexBufferClass *sortingAppendBuffer =
		NEW_REF(SortingIndexBufferClass,(static_cast<unsigned short>(65535U)));
	result |= Check(sortingAppendBuffer != nullptr &&
		sortingAppendBuffer->Get_Index_Count() == 65535U,
		"sorting append bounds fixture creates the maximum-size index buffer");
	if (sortingAppendBuffer != nullptr)
	{
		bool fullRangeAccepted = false;
		{
			IndexBufferClass::AppendLockClass fullRange(
				sortingAppendBuffer, 0, 65535U);
			fullRangeAccepted = fullRange.Is_Locked() &&
				fullRange.Get_Index_Array() != nullptr;
		}
		result |= Check(fullRangeAccepted &&
			sortingAppendBuffer->Get_Initialized_Index_Count() == 65535U,
			"sorting append accepts and commits the exact index-buffer boundary");
		bool pastEndRejected = false;
		{
			IndexBufferClass::AppendLockClass pastEnd(
				sortingAppendBuffer, 65535U, 1);
			pastEndRejected = !pastEnd.Is_Locked() &&
				pastEnd.Get_Index_Array() == nullptr;
		}
		result |= Check(pastEndRejected,
			"sorting append rejects a range past the buffer without exposing a pointer");
		bool crossingEndRejected = false;
		{
			// The pointer itself is valid, but the requested range crosses the end.
			// Do not dereference it: this also safely exposes the old Release behavior.
			IndexBufferClass::AppendLockClass crossingEnd(
				sortingAppendBuffer, 65534U, 2);
			crossingEndRejected = !crossingEnd.Is_Locked() &&
				crossingEnd.Get_Index_Array() == nullptr;
		}
		result |= Check(crossingEndRejected,
			"sorting append rejects a range ending after the buffer without exposing a pointer");
		if (!baselineSafeAppendMode)
		{
			bool wrappedStartRejected = false;
			{
				IndexBufferClass::AppendLockClass wrappedStart(
					sortingAppendBuffer, UINT_MAX, 1);
				wrappedStartRejected = !wrappedStart.Is_Locked() &&
					wrappedStart.Get_Index_Array() == nullptr;
			}
			result |= Check(wrappedStartRejected,
				"sorting append rejects an overflowing start before forming a pointer");
		}
		sortingAppendBuffer->Release_Ref();
	}
	device.FailCreate(true);
	DX8IndexBufferClass *failedIndex = NEW_REF(DX8IndexBufferClass,(3));
	DX8VertexBufferClass *failedVertex = NEW_REF(DX8VertexBufferClass,(
		DX8_FVF_XYZ, 3));
	result |= Check(failedIndex != nullptr && failedVertex != nullptr &&
		!failedIndex->Is_Valid() && !failedVertex->Is_Valid() &&
		!failedIndex->Lock_Buffer(0, 0, 0, nullptr) &&
		!failedVertex->Lock_Buffer(0, 0, 0, nullptr),
		"device allocation failure leaves native buffers unavailable");
	failedIndex->Release_Ref();
	failedVertex->Release_Ref();
	{
		DynamicIBAccessClass failedDynamicIndex(BUFFER_TYPE_DYNAMIC_DX8, 3);
		DynamicVBAccessClass failedDynamicVertex(BUFFER_TYPE_DYNAMIC_DX8,
			dynamic_fvf_type, 3);
		result |= Check(!failedDynamicIndex.Is_Valid() &&
			!failedDynamicVertex.Is_Valid(),
			"failed dynamic creation is rejected by both native buffer boundaries");
		result |= Check(Reset_Native_W3D_Buffer_Allocators(true) == RENDER_RESULT_OK,
			"failed creation returns both pools before the invalid accesses die");
		result |= Check(device.DrawCount() == 0,
			"a failed-create dynamic draw stops before backend submission");
	}
	DynamicIBAccessClass::_Deinit();
	DynamicVBAccessClass::_Deinit();
	device.FailCreate(false);
	{
		DynamicIBAccessClass failedUpdateIndex(BUFFER_TYPE_DYNAMIC_DX8, 3);
		DynamicVBAccessClass failedUpdateVertex(BUFFER_TYPE_DYNAMIC_DX8,
			dynamic_fvf_type, 3);
		DynamicIBAccessClass::WriteLockClass indexLock(&failedUpdateIndex);
		DynamicVBAccessClass::WriteLockClass vertexLock(&failedUpdateVertex);
		unsigned short *dynamicIndices = indexLock.Get_Index_Array();
		VertexFormatXYZNDUV2 *dynamicVertices =
			vertexLock.Get_Formatted_Vertex_Array();
		result |= Check(indexLock.Is_Locked() && dynamicIndices != nullptr &&
			vertexLock.Is_Locked() && dynamicVertices != nullptr,
			"dynamic failure fixture locks both allocated write ranges");
		if (dynamicIndices != nullptr && dynamicVertices != nullptr)
		{
			dynamicIndices[0] = 0;
			dynamicIndices[1] = 1;
			dynamicIndices[2] = 2;
			std::memset(dynamicVertices, 0,
				3 * failedUpdateVertex.FVF_Info().Get_FVF_Size());
		}
		device.FailUpdate(true);
		const bool indexPublished = indexLock.Commit();
		const bool vertexPublished = vertexLock.Commit();
		result |= Check(!indexPublished && !vertexPublished &&
			!failedUpdateIndex.Is_Valid() && !failedUpdateVertex.Is_Valid(),
			"failed dynamic publication invalidates both native buffers");
		result |= Check(device.DrawCount() == 0,
			"a failed-publication dynamic draw stops before backend submission");
		device.FailUpdate(false);
		DynamicIBAccessClass::WriteLockClass retryIndexLock(&failedUpdateIndex);
		DynamicVBAccessClass::WriteLockClass retryVertexLock(&failedUpdateVertex);
		unsigned short *retryIndices = retryIndexLock.Get_Index_Array();
		VertexFormatXYZNDUV2 *retryVertices =
			retryVertexLock.Get_Formatted_Vertex_Array();
		result |= Check(retryIndexLock.Is_Locked() && retryIndices != nullptr &&
			retryVertexLock.Is_Locked() && retryVertices != nullptr &&
			failedUpdateIndex.Is_Valid() && failedUpdateVertex.Is_Valid(),
			"failed dynamic publication can re-enter through a zero-offset discard");
		if (retryIndices != nullptr && retryVertices != nullptr)
		{
			retryIndices[0] = 2;
			retryIndices[1] = 1;
			retryIndices[2] = 0;
			std::memset(retryVertices, 0,
				3 * failedUpdateVertex.FVF_Info().Get_FVF_Size());
		}
		result |= Check(retryIndexLock.Commit() && retryVertexLock.Commit() &&
			failedUpdateIndex.Is_Valid() && failedUpdateVertex.Is_Valid(),
			"discard recovery clears the failed-mutation state after publication");
	}
	DynamicIBAccessClass::_Deinit();
	DynamicVBAccessClass::_Deinit();
#if defined(_WIN64)
	result |= RunNestedBufferContract();
#endif
	result |= RunDynamicFullOverwriteContract(device);
	result |= RunDynamicBufferResetContract(device);
	result |= RunDynamicBufferPoolWrapContract(device);
	DX8IndexBufferClass *nativeIndex = NEW_REF(DX8IndexBufferClass,(3));
	DX8VertexBufferClass *nativeVertex = NEW_REF(DX8VertexBufferClass,(
		DX8_FVF_XYZ, 3));
	result |= Check(nativeIndex != nullptr && nativeVertex != nullptr &&
		nativeIndex->Is_Valid() && nativeVertex->Is_Valid(),
		"successful native buffer construction publishes valid owners");
	unsigned char indexBytes[3 * sizeof(unsigned short)] = {};
	unsigned char vertexBytes[3 * 3 * sizeof(float)] = {};
	void *lockedIndexBytes = nullptr;
	void *lockedVertexBytes = nullptr;
	result |= Check(nativeIndex->Lock_Buffer(0, sizeof(indexBytes), 0,
		&lockedIndexBytes) && lockedIndexBytes != nullptr &&
		nativeVertex->Lock_Buffer(0, sizeof(vertexBytes), 0,
		&lockedVertexBytes) && lockedVertexBytes != nullptr,
		"native compatibility-shaped locks expose owner storage");
	if (lockedIndexBytes != nullptr)
	{
		std::memcpy(lockedIndexBytes, indexBytes, sizeof(indexBytes));
	}
	if (lockedVertexBytes != nullptr)
	{
		std::memcpy(lockedVertexBytes, vertexBytes, sizeof(vertexBytes));
	}
	result |= Check(nativeIndex->Unlock_Buffer() &&
		nativeVertex->Unlock_Buffer(),
		"native compatibility-shaped unlocks publish through the owner");
	lockedIndexBytes = reinterpret_cast<void *>(1);
	lockedVertexBytes = reinterpret_cast<void *>(1);
	result |= Check(!nativeIndex->Lock_Buffer_For_Full_Overwrite(0,
		sizeof(indexBytes), NATIVE_BUFFER_LOCK_READ_ONLY, &lockedIndexBytes) &&
		lockedIndexBytes == nullptr &&
		!nativeVertex->Lock_Buffer_For_Full_Overwrite(0, sizeof(vertexBytes),
			NATIVE_BUFFER_LOCK_DISCARD | NATIVE_BUFFER_LOCK_NO_OVERWRITE,
			&lockedVertexBytes) && lockedVertexBytes == nullptr,
		"full-overwrite native wrappers keep existing legal-flag decoding");
	result |= Check(Lock_W3D_Buffer_For_Full_Overwrite(nativeIndex, 0,
		sizeof(indexBytes), 0, &lockedIndexBytes) && lockedIndexBytes != nullptr &&
		Lock_W3D_Buffer_For_Full_Overwrite(nativeVertex, 0, sizeof(vertexBytes),
			0, &lockedVertexBytes) && lockedVertexBytes != nullptr,
		"full-overwrite native compatibility dispatch admits complete vertex/index fills");
	Fill(lockedIndexBytes, sizeof(indexBytes), 0);
	Fill(lockedVertexBytes, sizeof(vertexBytes), 0);
	result |= Check(nativeIndex->Unlock_Buffer() && nativeVertex->Unlock_Buffer(),
		"full-overwrite native wrappers retain original unlock publication");
	{
		const unsigned stride = 3 * sizeof(float);
		const unsigned generation = nativeVertex->Get_Generation();
		result |= Check(nativeVertex->Can_Preserve_Default_Vertices(stride, 3) &&
			!nativeVertex->Can_Preserve_Default_Vertices(stride, 2) &&
			!nativeVertex->Can_Preserve_Default_Vertices(4, 9),
			"only the exact active vertex image permits range-limited writes");
		DX8VertexBufferClass::AppendLockClass tileLock(nativeVertex, 1, 1);
		void *tile = tileLock.Get_Vertex_Array();
		result |= Check(tile != nullptr && !nativeVertex->Can_Preserve_Default_Vertices(stride, 3),
			"range admission rejects a second writer");
		if (tile) Fill(tile, stride, 0x42);
		GpuHandle handle;
		std::memset(vertexBytes + stride, 0x42, stride);
		result |= Check(tileLock.Commit() && nativeVertex->Get_Generation() != generation &&
			device.LastOffset() == stride && device.LastBytes() == stride &&
			device.LastMode() == RENDER_BUFFER_UPDATE_PRESERVE &&
			nativeVertex->Can_Preserve_Default_Vertices(stride, 3) &&
			nativeVertex->Acquire_Native_Vertex_Buffer(stride, 0, 0, 3, &handle) &&
			device.BufferEquals(handle, vertexBytes, sizeof(vertexBytes)),
			"one interior range lock preserves its neighbors and full vertex authority");
	}
	nativeIndex->Release_Ref();
	nativeVertex->Release_Ref();
	result |= Check(device.LiveCount() == 0,
		"native buffer fixture releases every successful native allocation");

	NativeW3DBufferOwner staticBuffer;
	result |= Check(staticBuffer.Create(staticDescriptor) == RENDER_RESULT_OK,
		"static vertex buffer creation publishes a neutral handle");
	void *bytes = nullptr;
	result |= Check(staticBuffer.Lock(0, 0, RENDER_BUFFER_UPDATE_PRESERVE,
		&bytes) == RENDER_RESULT_OK && bytes != nullptr &&
		staticBuffer.IsLocked(),
		"a zero-sized full lock spans the remaining static buffer");
	GpuHandle lockedBinding;
	result |= Check(staticBuffer.AcquireVertexBinding(&lockedBinding) ==
		RENDER_RESULT_FAILED && !lockedBinding.isValid(),
		"binding admission rejects a buffer while its write lock is held");
	void *nested = reinterpret_cast<void *>(1);
	result |= Check(staticBuffer.Lock(0, 4, RENDER_BUFFER_UPDATE_PRESERVE,
		&nested) == RENDER_RESULT_INVALID_ARGUMENT && nested == nullptr,
		"overlapping native locks are rejected and clear their output");
	Fill(bytes, 16, 0x11);
	result |= Check(staticBuffer.Unlock() == RENDER_RESULT_OK &&
		!staticBuffer.IsLocked() && device.LastOffset() == 0 &&
		device.LastBytes() == 16 &&
		device.LastMode() == RENDER_BUFFER_UPDATE_PRESERVE,
		"static unlock publishes the exact full preserve update");
	GpuHandle staticHandle;
	GpuHandle rejectedHandle(1, 1);
	NativeW3DBufferDescription description;
	result |= Check(staticBuffer.AcquireVertexRange(4, 0, 0, 4,
		&staticHandle) == RENDER_RESULT_OK &&
		staticHandle.isValid() &&
		resources.DescribeBuffer(staticHandle, &description) == RENDER_RESULT_OK &&
		description.authority == NATIVE_W3D_CONTENT_CPU,
		"a successful full update acquires its exact CPU-authoritative range");
	unsigned int staticAuthorityEpoch = description.authorityEpoch;
	unsigned char staticBytes[16];
	std::memset(staticBytes, 0x11, sizeof(staticBytes));
	result |= Check(staticBuffer.Lock(4, 4, RENDER_BUFFER_UPDATE_PRESERVE,
		&bytes) == RENDER_RESULT_OK && bytes != nullptr &&
		std::memcmp(bytes, staticBytes + 4, 4) == 0,
		"static partial preserve staging starts from the authoritative image");
	Fill(bytes, 4, 0x22);
	staticBytes[4] = 0x22;
	staticBytes[5] = 0x22;
	staticBytes[6] = 0x22;
	staticBytes[7] = 0x22;
	result |= Check(staticBuffer.Unlock() == RENDER_RESULT_OK &&
		device.BufferEquals(staticHandle, staticBytes, sizeof(staticBytes)),
		"static partial preserve publishes only the requested vertex bytes");
	result |= Check(resources.DescribeBuffer(staticHandle, &description) ==
		RENDER_RESULT_OK && description.authority == NATIVE_W3D_CONTENT_CPU,
		"static partial preserve retains whole-buffer CPU authority");
	staticAuthorityEpoch = description.authorityEpoch;
	result |= Check(device.resize(800, 600) == RENDER_RESULT_OK &&
		host.ReplaceContext(device.immediateContext()) == RENDER_RESULT_OK &&
		resources.RepublishStaticBuffersAfterResize() == RENDER_RESULT_OK &&
		device.BufferEquals(staticHandle, staticBytes, sizeof(staticBytes)) &&
		resources.DescribeBuffer(staticHandle, &description) == RENDER_RESULT_OK &&
		description.authority == NATIVE_W3D_CONTENT_CPU &&
		description.authorityEpoch == staticAuthorityEpoch &&
		staticBuffer.AcquireVertexRange(4, 0, 0, 4, &rejectedHandle) ==
			RENDER_RESULT_OK && rejectedHandle == staticHandle,
		"ordinary resize preserves the static geometry epoch and exact draw range");
	result |= Check(staticBuffer.AcquireVertexRange(4, 0, 0, 0,
		&rejectedHandle) == RENDER_RESULT_INVALID_ARGUMENT &&
		!rejectedHandle.isValid() &&
		staticBuffer.AcquireVertexRange(8, 0, 0, 2,
			&rejectedHandle) == RENDER_RESULT_INVALID_ARGUMENT &&
			!rejectedHandle.isValid() &&
		staticBuffer.AcquireIndexBinding(&rejectedHandle) ==
			RENDER_RESULT_INVALID_ARGUMENT && !rejectedHandle.isValid() &&
		staticBuffer.AcquireIndexRange(RENDER_FORMAT_R16_UINT, 0, 0, 1,
			&rejectedHandle) == RENDER_RESULT_INVALID_ARGUMENT &&
		!rejectedHandle.isValid(),
		"typed acquisition rejects empty, mismatched-stride, and wrong-binding ranges");
	result |= Check(staticBuffer.Lock(0, 16, RENDER_BUFFER_UPDATE_DISCARD,
		&bytes) == RENDER_RESULT_INVALID_ARGUMENT && bytes == nullptr &&
		staticBuffer.Lock(0, 16, RENDER_BUFFER_UPDATE_NO_OVERWRITE,
			&bytes) == RENDER_RESULT_INVALID_ARGUMENT && bytes == nullptr,
		"static buffers reject dynamic discard and no-overwrite modes");
	result |= Check(staticBuffer.LockForFullOverwrite(0, 16,
		RENDER_BUFFER_UPDATE_DISCARD, &bytes) == RENDER_RESULT_INVALID_ARGUMENT &&
		bytes == nullptr && staticBuffer.LockForFullOverwrite(0, 16,
			RENDER_BUFFER_UPDATE_NO_OVERWRITE, &bytes) ==
			RENDER_RESULT_INVALID_ARGUMENT && bytes == nullptr,
		"full-overwrite static locks retain dynamic-mode rejection");

	BufferDescriptor dynamicDescriptor = staticDescriptor;
	dynamicDescriptor.binding = RENDER_BUFFER_INDEX;
	dynamicDescriptor.stride = 2;
	dynamicDescriptor.usage = RENDER_USAGE_DYNAMIC;
	NativeW3DBufferOwner dynamicBuffer;
	result |= Check(dynamicBuffer.Create(dynamicDescriptor) == RENDER_RESULT_OK,
		"dynamic index buffer creation publishes a neutral handle");
	result |= Check(dynamicBuffer.Lock(0, 8, RENDER_BUFFER_UPDATE_DISCARD,
		&bytes) == RENDER_RESULT_OK && bytes != nullptr &&
		NativeW3DBufferOwnerTestAccess::StagingCapacity(dynamicBuffer) == 8,
		"dynamic buffer accepts a discard-at-zero range");
	void *dynamicStaging = bytes;
	GpuHandle lockedDynamicBinding;
	result |= Check(dynamicBuffer.AcquireIndexBinding(&lockedDynamicBinding) ==
		RENDER_RESULT_FAILED && !lockedDynamicBinding.isValid(),
		"index binding admission rejects a dynamic buffer while locked");
	Fill(bytes, 8, 0x22);
	result |= Check(dynamicBuffer.Unlock() == RENDER_RESULT_OK &&
		device.LastOffset() == 0 && device.LastBytes() == 8 &&
		device.LastMode() == RENDER_BUFFER_UPDATE_DISCARD,
		"discard publishes its exact initialized prefix");
	result |= Check(NativeW3DBufferOwnerTestAccess::StagingCapacity(
		dynamicBuffer) == 8,
		"dynamic staging capacity remains available after unlock");
	GpuHandle dynamicHandle;
	unsigned char dynamicBytes[16];
	std::memset(dynamicBytes, 0, sizeof(dynamicBytes));
	std::memset(dynamicBytes, 0x22, 8);
	result |= Check(dynamicBuffer.AcquireIndexRange(RENDER_FORMAT_R16_UINT,
		0, 0, 4, &dynamicHandle) == RENDER_RESULT_OK &&
		resources.DescribeBuffer(dynamicHandle, &description) == RENDER_RESULT_OK &&
		description.authority == NATIVE_W3D_CONTENT_INVALID,
		"partial discard acquires only its initialized index prefix");
	GpuHandle dynamicBindingHandle;
	result |= Check(dynamicBuffer.AcquireIndexBinding(&dynamicBindingHandle) ==
		RENDER_RESULT_OK && dynamicBindingHandle == dynamicHandle,
		"partial discard still exposes a valid index binding handle");
	result |= Check(dynamicBuffer.AcquireIndexRange(RENDER_FORMAT_R16_UINT,
		0, 4, 1, &rejectedHandle) == RENDER_RESULT_INVALID_ARGUMENT &&
		!rejectedHandle.isValid() &&
		dynamicBuffer.AcquireIndexRange(RENDER_FORMAT_R32_UINT,
			0, 0, 2, &rejectedHandle) == RENDER_RESULT_INVALID_ARGUMENT &&
		!rejectedHandle.isValid(),
		"index acquisition clears adjacent unwritten and wrong-format ranges");
	result |= Check(dynamicBuffer.Lock(8, 8,
		RENDER_BUFFER_UPDATE_NO_OVERWRITE, &bytes) == RENDER_RESULT_OK &&
		bytes == dynamicStaging &&
		std::memcmp(bytes, dynamicBytes + 8, 8) == 0 &&
		NativeW3DBufferOwnerTestAccess::StagingCapacity(dynamicBuffer) == 8,
		"dynamic no-overwrite reuses staging and seeds the exact authoritative range");
	Fill(bytes, 8, 0x33);
	std::memset(dynamicBytes + 8, 0x33, 8);
	result |= Check(dynamicBuffer.Unlock() == RENDER_RESULT_OK &&
		device.LastOffset() == 8 && device.LastBytes() == 8 &&
		device.LastMode() == RENDER_BUFFER_UPDATE_NO_OVERWRITE &&
		resources.DescribeBuffer(dynamicHandle, &description) == RENDER_RESULT_OK &&
		description.authority == NATIVE_W3D_CONTENT_INVALID,
		"disjoint no-overwrite remains range-authoritative, not whole-buffer authoritative");
	result |= Check(dynamicBuffer.Lock(4, 4,
		RENDER_BUFFER_UPDATE_PRESERVE, &bytes) == RENDER_RESULT_OK &&
		bytes != nullptr && std::memcmp(bytes, dynamicBytes + 4, 4) == 0,
		"index partial preserve staging starts from the authoritative image");
	Fill(bytes, 4, 0x44);
	std::memset(dynamicBytes + 4, 0x44, 4);
	result |= Check(dynamicBuffer.Unlock() == RENDER_RESULT_OK &&
		device.BufferEquals(dynamicHandle, dynamicBytes, sizeof(dynamicBytes)),
		"index partial preserve publishes only the requested index bytes");
	result |= Check(dynamicBuffer.AcquireIndexRange(RENDER_FORMAT_R16_UINT,
		0, 0, 8, &rejectedHandle) == RENDER_RESULT_OK &&
		rejectedHandle == dynamicHandle,
		"adjacent discard and no-overwrite writes acquire as one exact draw range");
	result |= Check(dynamicBuffer.Lock(4, 4, RENDER_BUFFER_UPDATE_DISCARD,
		&bytes) == RENDER_RESULT_INVALID_ARGUMENT && bytes == nullptr,
		"discard with a nonzero destination fails closed");

	BufferDescriptor dynamicVertexDescriptor = staticDescriptor;
	dynamicVertexDescriptor.usage = RENDER_USAGE_DYNAMIC;
	NativeW3DBufferOwner partialVertex;
	result |= Check(partialVertex.Create(dynamicVertexDescriptor) ==
		RENDER_RESULT_OK && partialVertex.Lock(0, 4,
		RENDER_BUFFER_UPDATE_DISCARD, &bytes) == RENDER_RESULT_OK,
		"partial dynamic vertex binding accepts a discard prefix");
	if (bytes != nullptr)
		Fill(bytes, 4, 0x66);
	GpuHandle partialVertexHandle;
	GpuHandle partialVertexBinding;
	result |= Check(partialVertex.Unlock() == RENDER_RESULT_OK &&
		partialVertex.AcquireVertexBinding(&partialVertexBinding) ==
			RENDER_RESULT_OK &&
		partialVertex.AcquireVertexRange(4, 0, 0, 1,
			&partialVertexHandle) == RENDER_RESULT_OK &&
		partialVertexBinding == partialVertexHandle &&
		partialVertex.AcquireVertexRange(4, 0, 0, 2,
			&rejectedHandle) == RENDER_RESULT_INVALID_ARGUMENT &&
		!rejectedHandle.isValid(),
		"vertex binding accepts partial capacity while exact draw range rejects its untouched tail");

	device.FailUpdate(true);
	result |= Check(dynamicBuffer.Lock(8, 4,
		RENDER_BUFFER_UPDATE_NO_OVERWRITE, &bytes) == RENDER_RESULT_OK,
		"failure fixture obtains one bounded transient range");
	Fill(bytes, 4, 0x44);
	rejectedHandle = GpuHandle(1, 1);
	result |= Check(dynamicBuffer.Unlock() == RENDER_RESULT_FAILED &&
		dynamicBuffer.HasFailedMutation() &&
		NativeW3DBufferOwnerTestAccess::StagingCapacity(dynamicBuffer) == 8 &&
		dynamicBuffer.AcquireIndexBinding(&rejectedHandle) ==
			RENDER_RESULT_FAILED && !rejectedHandle.isValid() &&
		dynamicBuffer.AcquireIndexRange(RENDER_FORMAT_R16_UINT, 0, 0, 1,
			&rejectedHandle) == RENDER_RESULT_FAILED &&
		!rejectedHandle.isValid(),
		"failed publication suppresses exact range acquisition and clears staging");
	rejectedHandle = GpuHandle(1, 1);
	result |= Check(staticBuffer.AcquireVertexRange(4, 0, 0, 4,
		&rejectedHandle) == RENDER_RESULT_OK &&
		rejectedHandle == staticHandle,
		"one buffer mutation failure preserves unrelated static authority");
	result |= Check(dynamicBuffer.Lock(8, 4,
		RENDER_BUFFER_UPDATE_NO_OVERWRITE, &bytes) == RENDER_RESULT_FAILED &&
		bytes == nullptr,
		"a failed publication cannot be retried through the stale range in the same frame");
	result |= Check(dynamicBuffer.Lock(0, 16,
		RENDER_BUFFER_UPDATE_PRESERVE, &bytes) == RENDER_RESULT_FAILED &&
		bytes == nullptr,
		"a failed owner cannot expose stale bytes through preserve");
	device.FailUpdate(false);
	const unsigned int destroysBeforeRecovery = device.DestroyCount();
	device.FailCreate(true);
	result |= Check(dynamicBuffer.Lock(0, 16, RENDER_BUFFER_UPDATE_DISCARD,
		&bytes) == RENDER_RESULT_FAILED && bytes == nullptr &&
		NativeW3DBufferOwnerTestAccess::StagingCapacity(dynamicBuffer) == 8 &&
		device.DestroyCount() == destroysBeforeRecovery &&
		resources.IsValid(dynamicHandle),
		"failed discard recreation retains the retryable previous generation");
	device.FailCreate(false);
	result |= Check(dynamicBuffer.Lock(0, 16, RENDER_BUFFER_UPDATE_DISCARD,
		&bytes) == RENDER_RESULT_OK &&
		NativeW3DBufferOwnerTestAccess::StagingCapacity(dynamicBuffer) == 16,
		"discard recreation retries after a transient allocation failure");
	Fill(bytes, 16, 0x55);
	GpuHandle recoveredHandle;
	result |= Check(dynamicBuffer.Unlock() == RENDER_RESULT_OK &&
		dynamicBuffer.AcquireIndexRange(RENDER_FORMAT_R16_UINT, 0, 0, 8,
			&recoveredHandle) == RENDER_RESULT_OK &&
		recoveredHandle != dynamicHandle &&
		device.DestroyCount() == destroysBeforeRecovery + 1 &&
		!resources.IsValid(dynamicHandle),
		"successful recovery publishes a replacement before retiring the stale generation");

	// Mirror the shadow append-cursor contract around a real failed Unlock:
	// discard both streams after either upload fails, suppress the failed draw,
	// and let the next frame rebuild from offset zero.
	NativeW3DBufferOwner frameRecoveryBuffer;
	BufferDescriptor frameRecoveryDescriptor = dynamicVertexDescriptor;
	frameRecoveryDescriptor.byteCount = 16;
	result |= Check(frameRecoveryBuffer.Create(frameRecoveryDescriptor) ==
		RENDER_RESULT_OK, "shadow recovery fixture creates a dynamic vertex stream");
	NativeW3DBufferOwner frameRecoveryIndexBuffer;
	BufferDescriptor frameRecoveryIndexDescriptor = dynamicDescriptor;
	frameRecoveryIndexDescriptor.byteCount = 24;
	result |= Check(frameRecoveryIndexBuffer.Create(
		frameRecoveryIndexDescriptor) == RENDER_RESULT_OK,
		"shadow recovery fixture creates a dynamic index stream");
	int shadowVertexCursor = 1;
	int shadowIndexCursor = 6;
	int shadowVertexStart = 1;
	int shadowIndexStart = 6;
	void *frameRecoveryBytes = nullptr;
	device.FailUpdate(true);
	const unsigned int drawsBeforeFailedShadowUpload = device.DrawCount();
	result |= Check(frameRecoveryBuffer.Lock(shadowVertexCursor * 4, 4,
		RENDER_BUFFER_UPDATE_NO_OVERWRITE, &frameRecoveryBytes) ==
		RENDER_RESULT_OK && frameRecoveryBytes != nullptr,
		"shadow recovery fixture appends one no-overwrite range");
	if (frameRecoveryBytes != nullptr)
	{
		Fill(frameRecoveryBytes, 4, 0x4d);
	}
	const bool failedShadowUnlock =
		frameRecoveryBuffer.Unlock() == RENDER_RESULT_FAILED;
	Invalidate_Native_W3D_Stream_Cursors(shadowVertexCursor,
		shadowIndexCursor, shadowVertexStart, shadowIndexStart);
	GpuHandle failedShadowHandle;
	result |= Check(failedShadowUnlock &&
		frameRecoveryBuffer.HasFailedMutation() &&
		frameRecoveryBuffer.AcquireVertexRange(4, 0, 0, 1,
			&failedShadowHandle) == RENDER_RESULT_FAILED &&
		!failedShadowHandle.isValid() &&
		device.DrawCount() == drawsBeforeFailedShadowUpload &&
		shadowVertexCursor == NATIVE_W3D_STREAM_DISCARD_CURSOR &&
		shadowIndexCursor == NATIVE_W3D_STREAM_DISCARD_CURSOR &&
		shadowVertexStart == 0 && shadowIndexStart == 0 &&
		Native_W3D_Stream_Needs_Discard(shadowVertexCursor, 4, 2) &&
		Native_W3D_Stream_Needs_Discard(shadowIndexCursor, 12, 3),
		"failed UpdateBuffer at Unlock suppresses drawing and invalidates both cursors");
	device.FailUpdate(false);
	if (Native_W3D_Stream_Needs_Discard(shadowVertexCursor, 4, 2))
	{
		result |= Check(frameRecoveryBuffer.Lock(0, 16,
			RENDER_BUFFER_UPDATE_DISCARD, &frameRecoveryBytes) ==
			RENDER_RESULT_OK && frameRecoveryBytes != nullptr,
			"next shadow frame retries the poisoned owner with an offset-zero discard");
		if (frameRecoveryBytes != nullptr)
		{
			Fill(frameRecoveryBytes, 16, 0x62);
		}
		const RenderResult recoveredShadowUnlock = frameRecoveryBuffer.Unlock();
		void *frameRecoveryIndices = nullptr;
		const bool indexNeedsDiscard = Native_W3D_Stream_Needs_Discard(
			shadowIndexCursor, 12, 3);
		bool recoveredIndexLock = false;
		RenderResult recoveredIndexUnlock = RENDER_RESULT_FAILED;
		if (indexNeedsDiscard)
		{
			recoveredIndexLock = frameRecoveryIndexBuffer.Lock(0, 6,
				RENDER_BUFFER_UPDATE_DISCARD, &frameRecoveryIndices) ==
				RENDER_RESULT_OK && frameRecoveryIndices != nullptr;
			if (recoveredIndexLock)
			{
				Fill(frameRecoveryIndices, 6, 0x73);
				recoveredIndexUnlock = frameRecoveryIndexBuffer.Unlock();
			}
		}
		shadowVertexCursor = 2;
		shadowIndexCursor = 3;
		shadowVertexStart = shadowVertexCursor;
		shadowIndexStart = shadowIndexCursor;
		GpuHandle frameRecoveryHandle;
		GpuHandle frameRecoveryIndexHandle;
		unsigned char recoveredShadowImage[16];
		std::memset(recoveredShadowImage, 0, sizeof(recoveredShadowImage));
		std::memset(recoveredShadowImage, 0x62, sizeof(recoveredShadowImage));
		result |= Check(recoveredShadowUnlock == RENDER_RESULT_OK &&
			!frameRecoveryBuffer.HasFailedMutation() &&
			device.LastOffset() == 0 && device.LastMode() ==
				RENDER_BUFFER_UPDATE_DISCARD &&
			frameRecoveryBuffer.AcquireVertexRange(4, 0, 0, 4,
				&frameRecoveryHandle) == RENDER_RESULT_OK &&
			frameRecoveryIndexBuffer.AcquireIndexRange(RENDER_FORMAT_R16_UINT,
				0, 0, 3, &frameRecoveryIndexHandle) == RENDER_RESULT_OK &&
			device.BufferEquals(frameRecoveryHandle,
				recoveredShadowImage, sizeof(recoveredShadowImage)) &&
			indexNeedsDiscard && recoveredIndexLock &&
			recoveredIndexUnlock == RENDER_RESULT_OK &&
			!frameRecoveryIndexBuffer.HasFailedMutation() &&
			!Native_W3D_Stream_Needs_Discard(shadowVertexCursor, 4, 2) &&
			!Native_W3D_Stream_Needs_Discard(shadowIndexCursor, 12, 3),
			"discard recovery republishes a complete first range for the next draw");
	}

	// A replacement allocation is already live when destruction of the old
	// handle refuses the transaction.  Retire only the exact old registry slot;
	// keep its native allocation for Shutdown while publishing the replacement.
	NativeW3DBufferOwner deferredDestroyBuffer;
	result |= Check(deferredDestroyBuffer.Create(dynamicDescriptor) ==
		RENDER_RESULT_OK, "discard cleanup fixture creates its owner");
	void *deferredBytes = nullptr;
	result |= Check(deferredDestroyBuffer.Lock(4, 4,
		RENDER_BUFFER_UPDATE_NO_OVERWRITE, &deferredBytes) ==
		RENDER_RESULT_OK && deferredBytes != nullptr,
		"discard cleanup fixture accepts an initial mutation");
	if (deferredBytes != nullptr)
	{
		Fill(deferredBytes, 4, 0x19);
	}
	GpuHandle deferredOldHandle;
	result |= Check(deferredDestroyBuffer.Unlock() == RENDER_RESULT_OK &&
		deferredDestroyBuffer.AcquireIndexRange(RENDER_FORMAT_R16_UINT, 0, 2, 2,
			&deferredOldHandle) == RENDER_RESULT_OK,
		"discard cleanup fixture publishes its initial mutation and binding");
	device.FailUpdate(true);
	result |= Check(deferredDestroyBuffer.Lock(4, 4,
		RENDER_BUFFER_UPDATE_NO_OVERWRITE, &deferredBytes) ==
		RENDER_RESULT_OK && deferredBytes != nullptr,
		"discard cleanup fixture obtains a failure-injection range");
	if (deferredBytes != nullptr)
	{
		Fill(deferredBytes, 4, 0x29);
	}
	result |= Check(deferredDestroyBuffer.Unlock() == RENDER_RESULT_FAILED &&
		deferredDestroyBuffer.HasFailedMutation(),
		"discard cleanup fixture enters failed-mutation state");
	device.FailUpdate(false);
	const unsigned int deferredCreatesBeforeRecovery = device.CreateCount();
	const unsigned int deferredDestroysBeforeRecovery = device.DestroyCount();
	const unsigned int deferredLiveBeforeRecovery = device.LiveCount();
	device.FailDestroy(true);
	deferredBytes = nullptr;
	result |= Check(deferredDestroyBuffer.Lock(0, 16,
		RENDER_BUFFER_UPDATE_DISCARD, &deferredBytes) ==
		RENDER_RESULT_OK && deferredBytes != nullptr &&
		device.LiveCount() == deferredLiveBeforeRecovery + 1 &&
		device.CreateCount() == deferredCreatesBeforeRecovery + 1 &&
		!resources.IsValid(deferredOldHandle),
		"old-handle destruction failure retires only the old slot");
	if (deferredBytes != nullptr)
	{
		Fill(deferredBytes, 16, 0x39);
	}
	GpuHandle deferredReplacementHandle;
	result |= Check(deferredDestroyBuffer.Unlock() == RENDER_RESULT_OK &&
		!deferredDestroyBuffer.HasFailedMutation() &&
		device.CreateCount() == deferredCreatesBeforeRecovery + 1 &&
		device.DestroyCount() == deferredDestroysBeforeRecovery &&
		deferredDestroyBuffer.AcquireIndexRange(RENDER_FORMAT_R16_UINT, 0, 0, 8,
			&deferredReplacementHandle) == RENDER_RESULT_OK &&
		deferredReplacementHandle != deferredOldHandle,
		"replacement publication leaves the retired allocation hidden");
	device.FailDestroy(false);
	result |= Check(deferredDestroyBuffer.Reset() == RENDER_RESULT_OK &&
		device.LiveCount() == deferredLiveBeforeRecovery &&
		device.DestroyCount() == deferredDestroysBeforeRecovery + 1 &&
		!resources.IsValid(deferredOldHandle) &&
		!resources.IsValid(deferredReplacementHandle),
		"discard cleanup fixture releases the replacement and retains the old slot for shutdown");

	rejectedHandle = GpuHandle(1, 1);
	result |= Check(device.recoverDevice() == RENDER_RESULT_OK &&
		!device.BufferEquals(staticHandle, staticBytes, sizeof(staticBytes)) &&
		host.ReplaceContext(device.immediateContext()) == RENDER_RESULT_OK &&
		resources.RestoreStaticBuffersAfterRecovery() == RENDER_RESULT_OK &&
		device.BufferEquals(staticHandle, staticBytes, sizeof(staticBytes)) &&
		resources.DescribeBuffer(staticHandle, &description) == RENDER_RESULT_OK &&
		description.authority == NATIVE_W3D_CONTENT_CPU &&
		description.authorityEpoch == staticAuthorityEpoch &&
		staticBuffer.AcquireVertexRange(4, 0, 0, 4, &rejectedHandle) ==
			RENDER_RESULT_OK && rejectedHandle == staticHandle,
		"forced recovery republishes persistent static geometry before acquisition");
	result |= Check(staticBuffer.CanPreserveDefaultVertices(4, 4),
		"restored terrain image admits a partial preserve");
	device.FailUpdate(true);
	rejectedHandle = GpuHandle(1, 1);
	result |= Check(device.recoverDevice() == RENDER_RESULT_OK &&
		host.ReplaceContext(device.immediateContext()) == RENDER_RESULT_OK &&
		resources.RestoreStaticBuffersAfterRecovery() == RENDER_RESULT_FAILED &&
		staticBuffer.AcquireVertexRange(4, 0, 0, 4, &rejectedHandle) ==
			RENDER_RESULT_FAILED && !rejectedHandle.isValid(),
		"failed static recovery clears the draw handle instead of exposing stale geometry");
	result |= Check(!staticBuffer.CanPreserveDefaultVertices(4, 4),
		"failed recovery rejects a partial preserve");
	device.FailUpdate(false);

	device.FailCreate(true);
	NativeW3DBufferOwner failedCreate;
	result |= Check(failedCreate.Create(dynamicDescriptor) ==
		RENDER_RESULT_FAILED && failedCreate.HasFailedMutation(),
		"backend creation failure is retained as a closed owner state");
	device.FailCreate(false);

	result |= Check(staticBuffer.Reset() == RENDER_RESULT_OK &&
		dynamicBuffer.Reset() == RENDER_RESULT_OK &&
		NativeW3DBufferOwnerTestAccess::StagingCapacity(dynamicBuffer) == 0 &&
		partialVertex.Reset() == RENDER_RESULT_OK &&
		failedCreate.Reset() == RENDER_RESULT_OK &&
		!resources.IsValid(staticHandle) &&
		!resources.IsValid(recoveredHandle),
		"owner reset invalidates every exported handle generation");
	const unsigned int retainedRetiredLiveCount = device.LiveCount();

	const unsigned int pointGroupTriIndices = 3U * (2048U / 3U);
	const unsigned int pointGroupQuadIndices = 6U * (2048U / 4U);
	BufferDescriptor pointGroupTrisDescriptor = dynamicDescriptor;
	pointGroupTrisDescriptor.usage = RENDER_USAGE_DEFAULT;
	pointGroupTrisDescriptor.byteCount =
		pointGroupTriIndices * sizeof(unsigned short);
	BufferDescriptor pointGroupQuadsDescriptor = pointGroupTrisDescriptor;
	pointGroupQuadsDescriptor.byteCount =
		pointGroupQuadIndices * sizeof(unsigned short);
	NativeW3DBufferOwner pointGroupTris;
	NativeW3DBufferOwner pointGroupQuads;
	result |= Check(pointGroupTris.Create(pointGroupTrisDescriptor) ==
		RENDER_RESULT_OK &&
		pointGroupQuads.Create(pointGroupQuadsDescriptor) == RENDER_RESULT_OK &&
		pointGroupTris.Lock(0, 0, RENDER_BUFFER_UPDATE_PRESERVE, &bytes) ==
			RENDER_RESULT_OK,
		"PointGroup-shaped startup creates both static index owners");
	Fill(bytes, pointGroupTrisDescriptor.byteCount, 0x77);
	result |= Check(pointGroupTris.Unlock() == RENDER_RESULT_OK &&
		pointGroupQuads.Lock(0, 0, RENDER_BUFFER_UPDATE_PRESERVE, &bytes) ==
			RENDER_RESULT_OK,
		"PointGroup-shaped startup publishes the full triangle index range");
	Fill(bytes, pointGroupQuadsDescriptor.byteCount, 0x88);
	GpuHandle pointGroupTrisHandle;
	GpuHandle pointGroupQuadsHandle;
	result |= Check(pointGroupQuads.Unlock() == RENDER_RESULT_OK &&
		pointGroupTris.AcquireIndexRange(RENDER_FORMAT_R16_UINT, 0, 0,
			pointGroupTriIndices, &pointGroupTrisHandle) == RENDER_RESULT_OK &&
		pointGroupQuads.AcquireIndexRange(RENDER_FORMAT_R16_UINT, 0, 0,
			pointGroupQuadIndices, &pointGroupQuadsHandle) == RENDER_RESULT_OK &&
		device.LiveCount() == retainedRetiredLiveCount + 2,
		"PointGroup-shaped startup exposes both exact initialized draw ranges");
	result |= Check(pointGroupQuads.Reset() == RENDER_RESULT_OK &&
		pointGroupTris.Reset() == RENDER_RESULT_OK &&
		device.LiveCount() == retainedRetiredLiveCount,
		"PointGroup-shaped owner deinitialization releases both live handles");

	NativeW3DBufferOwner partialPointGroupTris;
	NativeW3DBufferOwner partialPointGroupQuads;
	result |= Check(partialPointGroupTris.Create(pointGroupTrisDescriptor) ==
		RENDER_RESULT_OK, "partial PointGroup startup creates its first owner");
	device.FailCreate(true);
	result |= Check(partialPointGroupQuads.Create(pointGroupQuadsDescriptor) ==
		RENDER_RESULT_FAILED && partialPointGroupQuads.HasFailedMutation(),
		"injected second PointGroup owner creation fails closed");
	device.FailCreate(false);
	result |= Check(partialPointGroupQuads.Reset() == RENDER_RESULT_OK,
		"partial PointGroup startup resets the failed second owner");
	result |= Check(partialPointGroupTris.Reset() == RENDER_RESULT_OK,
		"partial PointGroup startup resets the first owner");
	result |= Check(device.LiveCount() == retainedRetiredLiveCount,
		"partial PointGroup startup unwind leaves only the retired recovery handle");

	NativeW3DBufferOwner staleBindingBuffer;
	result |= Check(staleBindingBuffer.Create(staticDescriptor) ==
		RENDER_RESULT_OK &&
		staleBindingBuffer.Lock(0, 16, RENDER_BUFFER_UPDATE_PRESERVE,
			&bytes) == RENDER_RESULT_OK,
		"a lifecycle fixture publishes one initialized native buffer");
	Fill(bytes, 16, 0x66);
	GpuHandle staleBindingHandle;
	result |= Check(staleBindingBuffer.Unlock() == RENDER_RESULT_OK &&
		staleBindingBuffer.AcquireVertexRange(4, 0, 0, 4,
			&staleBindingHandle) == RENDER_RESULT_OK,
		"the lifecycle fixture exposes its current binding generation");
	result |= Check(frameRecoveryIndexBuffer.Reset() == RENDER_RESULT_OK &&
		frameRecoveryBuffer.Reset() == RENDER_RESULT_OK &&
		UnbindNativeW3DBufferResources(&differentResources) ==
		RENDER_RESULT_INVALID_ARGUMENT &&
		UnbindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK &&
		BindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK &&
		staleBindingBuffer.AcquireVertexRange(4, 0, 0, 4,
			&rejectedHandle) == RENDER_RESULT_FAILED &&
		!rejectedHandle.isValid() &&
		staleBindingBuffer.LockForFullOverwrite(0, 16,
			RENDER_BUFFER_UPDATE_PRESERVE, &bytes) == RENDER_RESULT_INVALID_ARGUMENT &&
		bytes == nullptr && staleBindingBuffer.Reset() == RENDER_RESULT_OK &&
		!resources.IsValid(staleBindingHandle) &&
		UnbindNativeW3DBufferResources(&resources) == RENDER_RESULT_OK,
		"only the borrowed registry can unbind the native buffer boundary");
	NativeW3DBufferOwner afterUnbind;
	result |= Check(afterUnbind.Create(staticDescriptor) ==
		RENDER_RESULT_INVALID_ARGUMENT,
		"new native owners fail closed after registry unbind");
	result |= Check(resources.Shutdown() == RENDER_RESULT_OK &&
		host.Detach() == RENDER_RESULT_OK && device.LiveCount() == 0,
		"registry shutdown leaves no native buffer resource alive");
	result |= RunNativeLine3DDestroyFailureContract();
	result |= RunRigidFailureDestructorRetirement();

	return result;
}
