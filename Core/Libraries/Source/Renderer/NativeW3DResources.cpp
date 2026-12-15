#include "Renderer/NativeW3DResources.h"
#include "Renderer/NativeW3DRenderState.h"
#include "Lib/FrameTimingDiagnostics.h"
#include <Utility/interlocked_adapter.h>
#if defined(RTS_RENDERER_HAS_D3D11)
#include "Renderer/ThreadedRenderDevice.h"
#endif

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

#include <assert.h>
#include <limits.h>
#include <new>
#include <string.h>
#include <vector>

namespace rts
{
namespace render
{
namespace
{
class ResourceTableLock
{
public:
	ResourceTableLock() : m_initialized(false)
	{
#ifdef _WIN32
		InitializeCriticalSection(&m_lock);
		m_initialized = true;
#else
		m_initialized = pthread_mutex_init(&m_lock, 0) == 0;
#endif
	}

	~ResourceTableLock()
	{
		if (!m_initialized)
		{
			return;
		}
#ifdef _WIN32
		DeleteCriticalSection(&m_lock);
#else
		pthread_mutex_destroy(&m_lock);
#endif
	}

	bool IsInitialized() const { return m_initialized; }

	void Lock()
	{
#ifdef _WIN32
		EnterCriticalSection(&m_lock);
#else
		pthread_mutex_lock(&m_lock);
#endif
	}

	void Unlock()
	{
#ifdef _WIN32
		LeaveCriticalSection(&m_lock);
#else
		pthread_mutex_unlock(&m_lock);
#endif
	}

private:
	ResourceTableLock(const ResourceTableLock &);
	ResourceTableLock &operator=(const ResourceTableLock &);

#ifdef _WIN32
	CRITICAL_SECTION m_lock;
#else
	pthread_mutex_t m_lock;
#endif
	bool m_initialized;
};

class ScopedResourceTableLock
{
public:
	explicit ScopedResourceTableLock(ResourceTableLock &lock) : m_lock(lock)
	{
		m_lock.Lock();
	}

	~ScopedResourceTableLock() { m_lock.Unlock(); }

private:
	ScopedResourceTableLock(const ScopedResourceTableLock &);
	ScopedResourceTableLock &operator=(const ScopedResourceTableLock &);

	ResourceTableLock &m_lock;
};
}

NativeW3DBufferDescription::NativeW3DBufferDescription() :
	authority(NATIVE_W3D_CONTENT_INVALID), authorityEpoch(0)
{
}

NativeW3DTextureDescription::NativeW3DTextureDescription() :
	authority(NATIVE_W3D_CONTENT_INVALID), authorityEpoch(0)
{
}

NativeW3DGpuContentLease::NativeW3DGpuContentLease() :
	attachmentGeneration(0), backendEpoch(0), authorityEpoch(0)
{
}

bool NativeW3DGpuContentLease::isValid() const
{
	return resource.isValid() && attachmentGeneration != 0 &&
		backendEpoch != 0 && authorityEpoch != 0;
}

NativeW3DTextureHandle::NativeW3DTextureHandle() :
	attachmentGeneration(0)
{
}

bool NativeW3DTextureHandle::isValid() const
{
	return resource.isValid() && attachmentGeneration != 0;
}

NativeW3DSurfaceHandle::NativeW3DSurfaceHandle() :
	backendEpoch(0), mipLevel(0), arraySlice(0), width(0), height(0),
	format(RENDER_FORMAT_UNKNOWN)
{
}

bool NativeW3DSurfaceHandle::isValid() const
{
	return texture.isValid() && backendEpoch != 0 && width != 0 &&
		height != 0 && format != RENDER_FORMAT_UNKNOWN;
}

NativeW3DResourceHost::NativeW3DResourceHost(unsigned int cleanupCapacity) :
	m_cleanupCapacity(cleanupCapacity), m_state(0), m_boundDevice(0),
	m_nextAttachmentGeneration(1)
{
}

NativeW3DResourceHost::~NativeW3DResourceHost()
{
	if (m_state != 0 && m_state->IsOwnerThread())
	{
		const RenderResult result = Detach();
		assert(result == RENDER_RESULT_OK);
		if (result != RENDER_RESULT_OK)
		{
			return;
		}
	}
	if (m_state != 0)
	{
		m_state->Release();
		m_state = 0;
	}
}

RenderResult NativeW3DResourceHost::Attach(IRenderDevice *device,
	IRenderContext *context)
{
	if (m_state != 0 || device == 0 || context == 0 ||
		(m_boundDevice != 0 && m_boundDevice != device) ||
		!device->isOperational() || device->immediateContext() != context)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	NativeW3DRenderState *state =
		NativeW3DRenderState::Create(m_cleanupCapacity,
			m_nextAttachmentGeneration);
	if (state == 0)
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	RenderResult result = state->BindOwner();
	if (result == RENDER_RESULT_OK)
	{
		result = state->AttachBackend(device, context);
	}
	if (result != RENDER_RESULT_OK)
	{
		state->Release();
		return result;
	}
	m_state = state;
	m_boundDevice = device;
	++m_nextAttachmentGeneration;
	if (m_nextAttachmentGeneration == 0)
	{
		m_nextAttachmentGeneration = 1;
	}
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResourceHost::ReplaceContext(IRenderContext *context)
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	if (device == 0 || context == 0 || !device->isOperational() ||
		device->immediateContext() != context)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	return m_state->ReplaceContext(context);
}

RenderResult NativeW3DResourceHost::DrainCleanup(unsigned int maxCommands,
	unsigned int *drained)
{
	return m_state == 0 ? RENDER_RESULT_INVALID_ARGUMENT :
		m_state->DrainCleanup(maxCommands, drained);
}

RenderResult NativeW3DResourceHost::Detach()
{
	if (m_state == 0)
	{
		return RENDER_RESULT_OK;
	}
	if (!m_state->IsOwnerThread())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (m_state->BoundResourceTables() != 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	const RenderResult closeResult = m_state->BeginShutdown();
	if (closeResult != RENDER_RESULT_OK)
	{
		return closeResult;
	}
	unsigned int drained = 0;
	const RenderResult drainResult = m_state->DrainCleanup(0, &drained);
	if (drainResult != RENDER_RESULT_OK)
	{
		return drainResult;
	}
	const RenderResult detachResult = m_state->DetachBackend();
	if (detachResult != RENDER_RESULT_OK)
	{
		return detachResult;
	}
	m_state->Release();
	m_state = 0;
	return RENDER_RESULT_OK;
}

bool NativeW3DResourceHost::IsAttached() const
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	return m_state != 0 && m_state->IsOperational() && device != 0 &&
		device->isOperational();
}

unsigned int NativeW3DResourceHost::PendingCleanup() const
{
	return m_state == 0 ? 0 : m_state->PendingCleanup();
}

unsigned int NativeW3DResourceHost::BoundResourceTables() const
{
	return m_state == 0 ? 0 : m_state->BoundResourceTables();
}

NativeW3DRenderState *NativeW3DResourceHost::State() const
{
	return m_state;
}

struct InitializedByteRange
{
	InitializedByteRange() : begin(0), end(0) {}
	InitializedByteRange(size_t requestedBegin, size_t requestedEnd) :
		begin(requestedBegin), end(requestedEnd) {}
	size_t begin;
	size_t end;
};

struct PendingBufferPublication
{
	PendingBufferPublication() : sequence(0),
		authority(NATIVE_W3D_CONTENT_INVALID), backendEpoch(0),
		restoresAfterFailure(false) {}
	NativeW3DSubmissionSequence sequence;
	std::vector<InitializedByteRange> initializedBytes;
	NativeW3DContentAuthority authority;
	unsigned int backendEpoch;
	bool restoresAfterFailure;
};

struct PendingTexturePublication
{
	PendingTexturePublication() : sequence(0), backendEpoch(0) {}
	NativeW3DSubmissionSequence sequence;
	unsigned int backendEpoch;
};

struct NativeW3DResources::Slot
{
	Slot() : kind(0), authority(NATIVE_W3D_CONTENT_INVALID),
		authorityEpoch(0), backendEpoch(0), retired(false),
		authorityFailure(false), textureTicket(0),
		submissionAuthority(NATIVE_W3D_CONTENT_INVALID),
		submissionBackendEpoch(0) {}
	GpuHandle handle;
	unsigned int kind;
	BufferDescriptor buffer;
	TextureDescriptor texture;
	NativeW3DContentAuthority authority;
	unsigned int authorityEpoch;
	unsigned int backendEpoch;
	bool retired;
	// Set only when the registry has rejected or invalidated accepted content.
	// A successful range-authoritative DISCARD is not a failure and leaves this
	// clear even though its whole-buffer authority is intentionally invalid.
	bool authorityFailure;
	// Protected by cleanupLock. This keeps deferred Queue pin acquisition O(1)
	// after the existing exact-handle slot lookup, not a scan of every asset.
	NativeW3DTextureCleanupTicket *textureTicket;
	std::vector<InitializedByteRange> initializedBytes;
	// Confirmed bytes are published only after the matching threaded frame
	// completion. Submission bytes include accepted FIFO uploads so a draw in
	// the same or a dependent queued frame can reference them without fencing.
	std::vector<InitializedByteRange> submissionInitializedBytes;
	NativeW3DContentAuthority submissionAuthority;
	unsigned int submissionBackendEpoch;
	std::vector<PendingBufferPublication> pendingBufferPublications;
	// CPU-authoritative texture refreshes accepted inside a threaded frame are
	// already ordered before dependent draws by the command packet. Publish the
	// registry epoch only when that frame completes instead of fencing each upload.
	std::vector<PendingTexturePublication> pendingTexturePublications;
	// DEFAULT buffers retain an independent authoritative CPU-range map. It is
	// not discarded when an asynchronous GPU upload fails and is the source for
	// explicit recovery publication.
	std::vector<InitializedByteRange> recoveryInitializedBytes;
	std::vector<unsigned char> recoveryBytes;
};

// One preallocated, opaque cleanup path follows every owned texture from
// candidate creation through publication.  Its embedded fallback entry lets a
// foreign destructor transfer the last token to the render-owner queue without
// allocating or depending on the currently published bridge generation.
class NativeW3DTextureCleanupTicket
{
public:
	NativeW3DTextureCleanupTicket(void *table,
		NativeW3DTextureHandle handle, bool retireOnRelease, size_t slotIndex) :
		m_table(table), m_handle(handle), m_fallback(), m_next(0),
		m_references(1), m_retireOnRelease(retireOnRelease), m_slotIndex(slotIndex)
	{
	}

	void *m_table;
	NativeW3DTextureHandle m_handle;
	NativeW3DOwnerFallbackEntry m_fallback;
	NativeW3DTextureCleanupTicket *m_next;
	size_t m_references;
	bool m_retireOnRelease;
	size_t m_slotIndex;

private:
	NativeW3DTextureCleanupTicket(const NativeW3DTextureCleanupTicket &);
	NativeW3DTextureCleanupTicket &operator=(
		const NativeW3DTextureCleanupTicket &);
};

NativeW3DBufferCleanupTicket::NativeW3DBufferCleanupTicket() :
	m_table(0), m_handle(), m_fallback(), m_next(0), m_inUse(false)
{
}

bool NativeW3DBufferCleanupTicket::IsInUse() const
{
	return m_inUse;
}

namespace
{
// Owner-only candidates, in slot order. Retirement, recovery or slot reuse
// may leave a bit set. The slot's current kind and queue remain authoritative.
class PendingPublicationSlots
{
public:
	explicit PendingPublicationSlots(unsigned int capacity) :
		m_words((capacity - 1) / 32 + 1, 0U) {}

	void Mark(size_t slot) { m_words[slot / 32] |= 1U << (slot % 32); }
	void Clear(size_t slot) { m_words[slot / 32] &= ~(1U << (slot % 32)); }

	size_t Next(size_t start) const
	{
		while (start / 32 < m_words.size())
		{
			unsigned int bits = m_words[start / 32] >> (start % 32);
			if (bits != 0)
			{
				while ((bits & 1U) == 0)
				{
					++start;
					bits >>= 1;
				}
				return start;
			}
			start += 32 - start % 32;
		}
		return start;
	}

private:
	std::vector<unsigned int> m_words;
};
}

struct NativeW3DResources::Impl
{
	Impl(unsigned int capacity) : references(1), state(0), generation(0),
		stateGeneration(0),
		nextAuthorityEpoch(0), lastThreadedCompletionSequence(0),
		completionFence(0), completionOwner(0), slots(capacity),
		slotByHandleIndex(capacity, capacity),
		pendingBuffers(capacity), pendingTextures(capacity),
		bufferCleanupTicketPool(new (std::nothrow)
			NativeW3DBufferCleanupTicket[capacity]),
		bufferCleanupTicketCapacity(capacity), cleanupTickets(0),
		bufferCleanupTickets(0) {}
	volatile long references;
	mutable ResourceTableLock cleanupLock;
	NativeW3DRenderState *state;
	// Unlike a backend state's generation, this table-owned attachment epoch
	// never resets when the table moves to a fresh host or renderer.
	unsigned int generation;
	unsigned int stateGeneration;
	unsigned int nextAuthorityEpoch;
	NativeW3DSubmissionSequence lastThreadedCompletionSequence;
	ThreadedCompletionFence completionFence;
	void *completionOwner;
	std::vector<Slot> slots;
	std::vector<unsigned int> slotByHandleIndex;
	PendingPublicationSlots pendingBuffers;
	PendingPublicationSlots pendingTextures;

	// Keep scan timing and its stack frame off the ordinary lookup path.
#if defined(_WIN64) && defined(_MSC_VER)
	__declspec(noinline)
#endif
	const Slot *ScanForHandle(GpuHandle handle) const
	{
		rts::frame_timing::Scope lookupScanTiming(
			rts::frame_timing::RendererResourceLookupScan);
		for (size_t index = 0; index < slots.size(); ++index)
		{
			if (slots[index].handle == handle)
			{
				return &slots[index];
			}
		}
		return 0;
	}

	void InstallHandle(Slot &slot, GpuHandle handle)
	{
		// Write only at creation. Cleanup need not maintain this hint because
		// Find checks the full generation-bearing handle in the live slot.
		if (handle.index() < slotByHandleIndex.size())
		{
			unsigned int &hint = slotByHandleIndex[handle.index()];
			// A backend reporting duplicate live indices needs the original
			// direct/ordered lookup, including after either slot is recycled.
			if (hint < slots.size() && slots[hint].handle.index() == handle.index())
				hint = UINT_MAX;
			else if (hint != UINT_MAX)
				hint = static_cast<unsigned int>(&slot - &slots[0]);
		}
		slot.handle = handle;
	}

	// Buffer owners draw tickets from this fixed-size pool.  The pool is sized
	// with the resource slots, so a live buffer slot always has room for its
	// owner ticket without a destructor-time allocation.
	NativeW3DBufferCleanupTicket *bufferCleanupTicketPool;
	unsigned int bufferCleanupTicketCapacity;
	NativeW3DOwnerFallbackEntry fallbackCleanup;
	NativeW3DTextureCleanupTicket *cleanupTickets;
	NativeW3DBufferCleanupTicket *bufferCleanupTickets;

	// A live facade ticket retains this table even after the public registry
	// disappears. Pin its original state while synchronized with detach. Do
	// not nest the queue's owner query or the game owner gate under this lock.
	bool IsCleanupOwnerThread() const
	{
		NativeW3DRenderState *snapshot;
		{
			ScopedResourceTableLock lock(cleanupLock);
			snapshot = state;
			if (snapshot == 0)
				return false;
			snapshot->AddRef();
		}
		const bool owner = snapshot->IsOwnerThread();
		snapshot->Release();
		return owner;
	}

	~Impl()
	{
		// Each ticket owns one table reference, so the final table release can
		// occur only after every external candidate/publication token is gone.
		assert(cleanupTickets == 0 && bufferCleanupTickets == 0);
		delete[] bufferCleanupTicketPool;
	}
};

NativeW3DTextureRetention::NativeW3DTextureRetention() : m_ticket(0) {}

NativeW3DTextureRetention::NativeW3DTextureRetention(
	const NativeW3DTextureRetention &other) : m_ticket(other.m_ticket)
{
	if (m_ticket != 0 && !NativeW3DResources::AddTextureTicketReference(m_ticket))
		throw std::bad_alloc();
}

NativeW3DTextureRetention &NativeW3DTextureRetention::operator=(
	const NativeW3DTextureRetention &other)
{
	if (this != &other)
	{
		NativeW3DTextureRetention copy(other);
		NativeW3DTextureCleanupTicket *old = m_ticket;
		m_ticket = copy.m_ticket;
		copy.m_ticket = old;
	}
	return *this;
}

#if (defined(_MSC_VER) && _MSC_VER >= 1900) || __cplusplus >= 201103L
NativeW3DTextureRetention::NativeW3DTextureRetention(
	NativeW3DTextureRetention &&other) noexcept : m_ticket(other.m_ticket)
{
	other.m_ticket = 0;
}

NativeW3DTextureRetention &NativeW3DTextureRetention::operator=(
	NativeW3DTextureRetention &&other) noexcept
{
	// Transfer, rather than add, references while vector erase shifts the tail.
	// The moved-from object releases our old ticket when it is destroyed/moved.
	NativeW3DTextureCleanupTicket *old = m_ticket;
	m_ticket = other.m_ticket;
	other.m_ticket = old;
	return *this;
}
#endif

NativeW3DTextureRetention::~NativeW3DTextureRetention() { Reset(); }

void NativeW3DTextureRetention::Reset()
{
	if (m_ticket != 0 && NativeW3DResources::ReleaseTextureCleanupTicket(
		m_ticket) == RENDER_RESULT_OK)
		m_ticket = 0;
}

bool NativeW3DTextureRetention::IsValid() const { return m_ticket != 0; }

RenderResult NativeW3DResources::RetainTexture(GpuHandle resource,
	NativeW3DTextureRetention *retention)
{
	if (retention == 0 || !IsOwnerThread())
		return RENDER_RESULT_INVALID_ARGUMENT;
	NativeW3DTextureHandle handle;
	const RenderResult acquired = AcquireTexture(resource, &handle);
	if (acquired != RENDER_RESULT_OK)
		return acquired;
	NativeW3DTextureRetention candidate;
	const RenderResult retained = AcquireTextureCleanupTicket(handle, false,
		&candidate.m_ticket);
	if (retained == RENDER_RESULT_OK)
	{
		NativeW3DTextureCleanupTicket *old = retention->m_ticket;
		retention->m_ticket = candidate.m_ticket;
		candidate.m_ticket = old;
	}
	return retained;
}

namespace
{
const size_t MAX_NATIVE_TEXTURE_UPLOAD_BYTES = 256U * 1024U * 1024U;

void RecordInitializedByteRange(std::vector<InitializedByteRange> &ranges,
	size_t destinationOffset, size_t byteCount, RenderBufferUpdateMode mode)
{
	if (mode == RENDER_BUFFER_UPDATE_DISCARD)
	{
		ranges.clear();
	}
	const InitializedByteRange added(destinationOffset,
		destinationOffset + byteCount);
	std::vector<InitializedByteRange> merged;
	merged.reserve(ranges.size() + 1);
	InitializedByteRange combined = added;
	bool inserted = false;
	for (size_t index = 0; index < ranges.size(); ++index)
	{
		const InitializedByteRange &existing = ranges[index];
		if (existing.end < combined.begin)
		{
			merged.push_back(existing);
		}
		else if (combined.end < existing.begin)
		{
			if (!inserted)
			{
				merged.push_back(combined);
				inserted = true;
			}
			merged.push_back(existing);
		}
		else
		{
			if (existing.begin < combined.begin)
			{
				combined.begin = existing.begin;
			}
			if (existing.end > combined.end)
			{
				combined.end = existing.end;
			}
		}
	}
	if (!inserted)
	{
		merged.push_back(combined);
	}
	ranges.swap(merged);
}

bool ContainsInitializedByteRange(
	const std::vector<InitializedByteRange> &ranges, size_t offset,
	size_t byteCount)
{
	const size_t end = offset + byteCount;
	for (size_t index = 0; index < ranges.size(); ++index)
	{
		const InitializedByteRange &range = ranges[index];
		if (range.begin <= offset && range.end >= end)
		{
			return true;
		}
		if (range.begin > offset)
		{
			break;
		}
	}
	return false;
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

RenderResult WaitForMutation(IRenderDevice *device, RenderResult result)
{
	if (result != RENDER_RESULT_OK)
	{
		return result;
	}
	#if defined(RTS_RENDERER_HAS_D3D11)
	if (IsThreadedRenderDevice(device))
	{
		return FenceThreadedRenderResourceMutation(device);
	}
	#endif
	return result;
}

RenderResult DestroyResourceAndWait(IRenderDevice *device, GpuHandle handle)
{
	#if defined(RTS_RENDERER_HAS_D3D11)
	if (IsThreadedRenderDevice(device))
	{
		return RollbackThreadedRenderResource(device, handle);
	}
	#endif
	return device != 0 && device->destroyResource(handle) ?
		WaitForMutation(device, RENDER_RESULT_OK) : RENDER_RESULT_FAILED;
}

RenderResult RollbackCreatedResource(IRenderDevice *device, GpuHandle handle)
{
	return DestroyResourceAndWait(device, handle);
}
}

void NativeW3DResources::AddImplReference(Impl *impl)
{
	if (impl == 0)
	{
		return;
	}
#ifdef _WIN32
#if defined(_MSC_VER) && _MSC_VER < 1300
	InterlockedIncrement(const_cast<long *>(&impl->references));
#else
	InterlockedIncrement(&impl->references);
#endif
#else
	__sync_add_and_fetch(&impl->references, 1);
#endif
}

void NativeW3DResources::ReleaseImplReference(Impl *impl)
{
	if (impl == 0)
	{
		return;
	}
	long references = 0;
#ifdef _WIN32
#if defined(_MSC_VER) && _MSC_VER < 1300
	references = InterlockedDecrement(const_cast<long *>(&impl->references));
#else
	references = InterlockedDecrement(&impl->references);
#endif
#else
	references = __sync_sub_and_fetch(&impl->references, 1);
#endif
	if (references == 0)
	{
		delete impl;
	}
}

NativeW3DResources::NativeW3DResources(unsigned int capacity) : m_impl(0)
{
	if (capacity == 0)
	{
		return;
	}
	try
	{
		m_impl = new Impl(capacity);
		if (!m_impl->cleanupLock.IsInitialized() ||
			m_impl->bufferCleanupTicketPool == 0)
		{
			delete m_impl;
			m_impl = 0;
		}
	}
	catch (...)
	{
		m_impl = 0;
	}
}

NativeW3DResources::~NativeW3DResources()
{
	if (m_impl == 0)
	{
		return;
	}
	NativeW3DRenderState *state = 0;
	{
		ScopedResourceTableLock lock(m_impl->cleanupLock);
		state = m_impl->state;
	}
	if (state == 0)
	{
		Impl *releasedImpl = m_impl;
		m_impl = 0;
		ReleaseImplReference(releasedImpl);
		return;
	}
	bool released = false;
	if (state->IsOwnerThread())
	{
		released = Shutdown() == RENDER_RESULT_OK;
	}
	if (!released && m_impl->state != 0)
	{
		const RenderResult accepted =
			m_impl->state->EnqueueFallbackCleanup(
				DestroyDeferredResourceTable, m_impl,
				ReleaseDeferredResourceTable,
				&m_impl->fallbackCleanup);
		// The embedded fallback path allocates nothing and is bounded by the
		// registered table count. Enqueue is atomic with queue Close, so no slot
		// inspection is needed on this foreign thread.
		if (accepted == RENDER_RESULT_OK)
		{
			m_impl = 0;
			return;
		}
		if (state->IsBackendTerminal())
		{
			// Close and fallback enqueue are serialized by the queue. Recovery
			// publishes terminal backend ownership before Close, so a rejected
			// transfer can safely complete metadata-only cleanup here.
			bool terminallyReleased = false;
			{
				ScopedResourceTableLock lock(m_impl->cleanupLock);
				if (m_impl->state == state)
				{
					for (size_t index = 0;
						index < m_impl->slots.size(); ++index)
					{
						m_impl->slots[index] = Slot();
					}
					m_impl->state = 0;
					m_impl->stateGeneration = 0;
					m_impl->lastThreadedCompletionSequence = 0;
					terminallyReleased = true;
				}
			}
			if (terminallyReleased)
			{
				state->UnregisterResourceTable();
				state->Release();
				Impl *releasedImpl = m_impl;
				m_impl = 0;
				ReleaseImplReference(releasedImpl);
				return;
			}
		}
		// A non-terminal lifecycle misuse has closed the queue while native
		// allocations remain. Retain state intentionally and fail closed.
		m_impl = 0;
		return;
	}
	Impl *releasedImpl = m_impl;
	m_impl = 0;
	ReleaseImplReference(releasedImpl);
}

RenderResult NativeW3DResources::Bind(NativeW3DRenderer *renderer)
{
	if (renderer == 0 || renderer->m_state == 0 ||
		!renderer->IsInitialized() || !renderer->IsOwnerThread())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	return BindState(renderer->m_state);
}

RenderResult NativeW3DResources::BindHost(NativeW3DResourceHost *host)
{
	return host == 0 ? RENDER_RESULT_INVALID_ARGUMENT :
		BindState(host->State());
}

RenderResult NativeW3DResources::SetThreadedCompletionFence(
	ThreadedCompletionFence fence, void *owner)
{
	if (!IsOwnerThread() || (fence == 0 && owner != 0))
		return RENDER_RESULT_INVALID_ARGUMENT;
	m_impl->completionFence = fence;
	m_impl->completionOwner = owner;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::BindState(NativeW3DRenderState *state)
{
	if (m_impl == 0)
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	{
		ScopedResourceTableLock lock(m_impl->cleanupLock);
		if (m_impl->state != 0)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (m_impl->cleanupTickets != 0 ||
			m_impl->bufferCleanupTickets != 0 ||
			m_impl->generation == UINT_MAX)
		{
			// A prior attachment's externally held tokens must reach zero before
			// this table can publish a new backend identity. Epoch exhaustion is
			// likewise terminal so no stale typed token can become current again.
			return RENDER_RESULT_FAILED;
		}
	}
	IRenderDevice *device = state == 0 ? 0 : state->Device();
	if (state == 0 || !state->IsOperational() ||
		!state->IsOwnerThread() || device == 0 || !device->isOperational())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	const unsigned int stateGeneration = state->Generation();
	const unsigned int backendEpoch = state->BackendEpoch();
	if (stateGeneration == 0 || backendEpoch == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	const RenderResult registerResult = state->RegisterResourceTable();
	if (registerResult != RENDER_RESULT_OK)
	{
		return registerResult;
	}
	state->AddRef();
	{
		ScopedResourceTableLock lock(m_impl->cleanupLock);
		m_impl->state = state;
		++m_impl->generation;
		m_impl->stateGeneration = stateGeneration;
		m_impl->lastThreadedCompletionSequence = 0;
		m_impl->completionFence = 0;
		m_impl->completionOwner = 0;
	}
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::Shutdown()
{
	if (m_impl == 0)
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	if (m_impl->state == 0)
	{
		return RENDER_RESULT_OK;
	}
	if (!m_impl->state->IsOwnerThread())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	IRenderDevice *device = m_impl->state->Device();
	const bool canDestroy = m_impl->state->IsOperational() && device != 0 &&
		device->isOperational() &&
		m_impl->stateGeneration == m_impl->state->Generation();
	const bool terminallyDetached = device == 0 &&
		m_impl->stateGeneration != m_impl->state->Generation();
	const bool terminallyUnavailable = device != 0 &&
		!device->isOperational();
	bool hasCleanupTickets = false;
	{
		ScopedResourceTableLock lock(m_impl->cleanupLock);
		hasCleanupTickets = m_impl->cleanupTickets != 0 ||
			m_impl->bufferCleanupTickets != 0;
	}
	if (hasCleanupTickets && !terminallyDetached && !terminallyUnavailable)
	{
		// Operational tables keep exact backend ownership until every published
		// token is released. A terminal backend has already discarded its native
		// allocation table, so only the independently referenced tickets remain.
		return RENDER_RESULT_FAILED;
	}
	for (size_t index = 0; index < m_impl->slots.size(); ++index)
	{
		Slot &slot = m_impl->slots[index];
		if (slot.handle.isValid() && !canDestroy && !terminallyDetached &&
			!terminallyUnavailable)
		{
			return RENDER_RESULT_FAILED;
		}
		if (slot.handle.isValid() &&
			(terminallyDetached || terminallyUnavailable))
		{
			// A terminal detach or failed backend recovery has already destroyed
			// the native allocation table. Only fail-closed local metadata remains.
			slot = Slot();
			continue;
		}
		if (slot.handle.isValid())
		{
			const RenderResult destroyResult =
				DestroyResourceAndWait(device, slot.handle);
			if (destroyResult != RENDER_RESULT_OK)
			{
				return destroyResult;
			}
		}
		slot = Slot();
	}
	NativeW3DRenderState *releasedState = m_impl->state;
	{
		ScopedResourceTableLock lock(m_impl->cleanupLock);
		m_impl->state = 0;
		m_impl->stateGeneration = 0;
		m_impl->lastThreadedCompletionSequence = 0;
		m_impl->completionFence = 0;
		m_impl->completionOwner = 0;
	}
	releasedState->UnregisterResourceTable();
	releasedState->Release();
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::PublishThreadedCompletion(
	NativeW3DSubmissionSequence submissionSequence, bool resourceFailure)
{
	if (m_impl == 0)
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	if (m_impl->state == 0 || !m_impl->state->IsOwnerThread() ||
		submissionSequence == 0 ||
		submissionSequence <= m_impl->lastThreadedCompletionSequence)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	for (size_t slotIndex = m_impl->pendingBuffers.Next(0);
		slotIndex < m_impl->slots.size();
		slotIndex = m_impl->pendingBuffers.Next(slotIndex + 1))
	{
		Slot &slot = m_impl->slots[slotIndex];
		if (!slot.handle.isValid() || slot.kind != 1 || slot.retired ||
			slot.pendingBufferPublications.empty())
		{
			m_impl->pendingBuffers.Clear(slotIndex);
			continue;
		}
		size_t completedCount = 0;
		while (completedCount < slot.pendingBufferPublications.size() &&
			slot.pendingBufferPublications[completedCount].sequence <=
				submissionSequence)
		{
			++completedCount;
		}
		if (completedCount == 0)
		{
			continue;
		}
		if (resourceFailure)
		{
			// Completion does not expose a per-command failure handle. Invalidate
			// only slots that had accepted writes in the failed sequence window;
			// unrelated buffer authority and DEFAULT recovery sources survive. A
			// later DISCARD or full upload establishes its initialized bytes
			// independently, so keep it and every snapshot ordered after it.
			size_t recoveryIndex = completedCount;
			while (recoveryIndex < slot.pendingBufferPublications.size() &&
				!slot.pendingBufferPublications[recoveryIndex].restoresAfterFailure)
			{
				++recoveryIndex;
			}
			std::vector<PendingBufferPublication> remainingPublications;
			try
			{
				remainingPublications.assign(
					slot.pendingBufferPublications.begin() + recoveryIndex,
					slot.pendingBufferPublications.end());
			}
			catch (...)
			{
				InvalidateBufferAuthority(slot);
				return RENDER_RESULT_OUT_OF_MEMORY;
			}
			slot.initializedBytes.clear();
			slot.authority = NATIVE_W3D_CONTENT_INVALID;
			slot.backendEpoch = 0;
			slot.authorityFailure = true;
			slot.authorityEpoch = NextAuthorityEpoch();
			slot.pendingBufferPublications.swap(remainingPublications);
			if (slot.pendingBufferPublications.empty())
			{
				m_impl->pendingBuffers.Clear(slotIndex);
				slot.submissionInitializedBytes.clear();
				slot.submissionAuthority = NATIVE_W3D_CONTENT_INVALID;
				slot.submissionBackendEpoch = 0;
			}
			continue;
		}

		const PendingBufferPublication &published =
			slot.pendingBufferPublications[completedCount - 1];
		std::vector<InitializedByteRange> committedRanges;
		std::vector<PendingBufferPublication> remainingPublications;
		try
		{
			committedRanges = published.initializedBytes;
			remainingPublications.assign(
				slot.pendingBufferPublications.begin() + completedCount,
				slot.pendingBufferPublications.end());
		}
		catch (...)
		{
			slot.initializedBytes.clear();
			slot.submissionInitializedBytes.clear();
			slot.pendingBufferPublications.clear();
			slot.authority = NATIVE_W3D_CONTENT_INVALID;
			slot.submissionAuthority = NATIVE_W3D_CONTENT_INVALID;
			slot.backendEpoch = 0;
			slot.submissionBackendEpoch = 0;
			slot.authorityFailure = true;
			slot.authorityEpoch = NextAuthorityEpoch();
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		slot.initializedBytes.swap(committedRanges);
		slot.authority = published.authority;
		slot.backendEpoch = published.backendEpoch;
		slot.authorityEpoch = NextAuthorityEpoch();
		slot.authorityFailure = false;
		slot.pendingBufferPublications.swap(remainingPublications);
		if (slot.pendingBufferPublications.empty())
		{
			m_impl->pendingBuffers.Clear(slotIndex);
			// The submission view already contains the same final snapshot.
			slot.submissionAuthority = slot.authority;
			slot.submissionBackendEpoch = slot.backendEpoch;
		}
	}
	for (size_t textureSlotIndex = m_impl->pendingTextures.Next(0);
		textureSlotIndex < m_impl->slots.size();
		textureSlotIndex = m_impl->pendingTextures.Next(textureSlotIndex + 1))
	{
		Slot &slot = m_impl->slots[textureSlotIndex];
		if (!slot.handle.isValid() || slot.kind != 2 || slot.retired ||
			slot.pendingTexturePublications.empty())
		{
			m_impl->pendingTextures.Clear(textureSlotIndex);
			continue;
		}
		size_t completedCount = 0;
		while (completedCount < slot.pendingTexturePublications.size() &&
			slot.pendingTexturePublications[completedCount].sequence <=
				submissionSequence)
		{
			++completedCount;
		}
		if (completedCount == 0)
		{
			continue;
		}
		if (resourceFailure)
		{
			std::vector<PendingTexturePublication> remainingPublications;
			try
			{
				remainingPublications.assign(
					slot.pendingTexturePublications.begin() + completedCount,
					slot.pendingTexturePublications.end());
			}
			catch (...)
			{
				slot.pendingTexturePublications.clear();
				InvalidateTextureAuthority(slot);
				return RENDER_RESULT_OUT_OF_MEMORY;
			}
			slot.authority = NATIVE_W3D_CONTENT_INVALID;
			slot.authorityEpoch = NextAuthorityEpoch();
			slot.pendingTexturePublications.swap(remainingPublications);
			if (slot.pendingTexturePublications.empty())
				m_impl->pendingTextures.Clear(textureSlotIndex);
			continue;
		}

		const PendingTexturePublication &published =
			slot.pendingTexturePublications[completedCount - 1];
		std::vector<PendingTexturePublication> remainingPublications;
		try
		{
			remainingPublications.assign(
				slot.pendingTexturePublications.begin() + completedCount,
				slot.pendingTexturePublications.end());
		}
		catch (...)
		{
			slot.pendingTexturePublications.clear();
			InvalidateTextureAuthority(slot);
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		slot.authority = NATIVE_W3D_CONTENT_CPU;
		slot.backendEpoch = published.backendEpoch;
		slot.authorityEpoch = NextAuthorityEpoch();
		slot.pendingTexturePublications.swap(remainingPublications);
		if (slot.pendingTexturePublications.empty())
			m_impl->pendingTextures.Clear(textureSlotIndex);
	}
	m_impl->lastThreadedCompletionSequence = submissionSequence;
	if (resourceFailure)
	{
		InvalidateGpuAuthorities();
	}
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::CreateBuffer(
	const BufferDescriptor &descriptor, const void *initialData,
	size_t initialDataBytes, GpuHandle *handle)
{
	if (handle == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*handle = GpuHandle();
	if (m_impl == 0)
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	IRenderDevice *device = m_impl->state == 0 ? 0 : m_impl->state->Device();
	if (device == 0 || !device->isOperational() ||
		!m_impl->state->IsOperational() ||
		m_impl->stateGeneration != m_impl->state->Generation())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	Slot *available = 0;
	for (size_t index = 0; index < m_impl->slots.size(); ++index)
	{
		if (!m_impl->slots[index].handle.isValid())
		{
			available = &m_impl->slots[index];
			break;
		}
	}
	if (available == 0)
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	GpuHandle created;
	const RenderResult result = device->createBuffer(descriptor, initialData,
		initialDataBytes, &created);
	if (result != RENDER_RESULT_OK)
	{
		return result;
	}
	if (!created.isValid())
	{
		return RENDER_RESULT_FAILED;
	}
	Slot &slot = *available;
	std::vector<InitializedByteRange> initializedBytes;
	std::vector<InitializedByteRange> submissionInitializedBytes;
	std::vector<InitializedByteRange> recoveryInitializedBytes;
	std::vector<unsigned char> recoveryBytes;
	try
	{
		if (descriptor.usage == RENDER_USAGE_DEFAULT)
		{
			recoveryBytes.resize(descriptor.byteCount);
			if (initialData != 0 && initialDataBytes == descriptor.byteCount)
			{
				memcpy(&recoveryBytes[0], initialData, descriptor.byteCount);
			}
		}
		if (initialData != 0 && initialDataBytes == descriptor.byteCount)
		{
			initializedBytes.push_back(InitializedByteRange(0,
				descriptor.byteCount));
		}
		submissionInitializedBytes = initializedBytes;
		if (descriptor.usage == RENDER_USAGE_DEFAULT)
		{
			recoveryInitializedBytes = initializedBytes;
		}
	}
	catch (...)
	{
		if (RollbackCreatedResource(device, created) != RENDER_RESULT_OK)
		{
			m_impl->InstallHandle(slot, created);
			slot.kind = 1;
			slot.buffer = descriptor;
			slot.authority = NATIVE_W3D_CONTENT_INVALID;
			slot.authorityEpoch = NextAuthorityEpoch();
			slot.backendEpoch = m_impl->state->BufferEpoch();
			slot.submissionBackendEpoch = slot.backendEpoch;
		}
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	const RenderResult completionResult = CompleteBufferMutation(device, result, 0);
	if (completionResult != RENDER_RESULT_OK)
	{
		if (RollbackCreatedResource(device, created) == RENDER_RESULT_OK)
		{
			return completionResult;
		}
		// Rollback itself failed. Retain the unpublished handle so owner
		// shutdown still has a deterministic cleanup path after recovery.
		m_impl->InstallHandle(slot, created);
		slot.kind = 1;
		slot.buffer = descriptor;
		slot.authority = NATIVE_W3D_CONTENT_INVALID;
		slot.authorityEpoch = NextAuthorityEpoch();
		slot.backendEpoch = m_impl->state->BufferEpoch();
		slot.initializedBytes.swap(initializedBytes);
		slot.submissionInitializedBytes.swap(submissionInitializedBytes);
		slot.submissionAuthority = slot.authority;
		slot.submissionBackendEpoch = slot.backendEpoch;
		slot.recoveryInitializedBytes.swap(recoveryInitializedBytes);
		slot.recoveryBytes.swap(recoveryBytes);
		return completionResult;
	}
	m_impl->InstallHandle(slot, created);
	slot.kind = 1;
	slot.buffer = descriptor;
	slot.authority = initialData != 0 &&
		initialDataBytes == descriptor.byteCount ? NATIVE_W3D_CONTENT_CPU :
		NATIVE_W3D_CONTENT_INVALID;
	slot.authorityEpoch = NextAuthorityEpoch();
	slot.backendEpoch = m_impl->state->BufferEpoch();
	slot.initializedBytes.swap(initializedBytes);
	slot.submissionInitializedBytes.swap(submissionInitializedBytes);
	slot.submissionAuthority = slot.authority;
	slot.submissionBackendEpoch = slot.backendEpoch;
	slot.recoveryInitializedBytes.swap(recoveryInitializedBytes);
	slot.recoveryBytes.swap(recoveryBytes);
	*handle = created;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::CreateTexture(
	const TextureDescriptor &descriptor,
	const TextureSubresourceData *initialData, unsigned int initialDataCount,
	GpuHandle *handle)
{
	if (handle == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*handle = GpuHandle();
	if (m_impl == 0)
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	size_t uploadBytes = 0;
	const RenderResult validationResult = ValidateTextureUpload(descriptor,
		initialData, initialDataCount, false,
		MAX_NATIVE_TEXTURE_UPLOAD_BYTES, &uploadBytes);
	if (validationResult != RENDER_RESULT_OK)
	{
		return validationResult;
	}
	IRenderDevice *device = m_impl->state == 0 ? 0 : m_impl->state->Device();
	if (device == 0 || !device->isOperational() ||
		!m_impl->state->IsOperational() ||
		m_impl->stateGeneration != m_impl->state->Generation())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	Slot *available = 0;
	for (size_t index = 0; index < m_impl->slots.size(); ++index)
	{
		if (!m_impl->slots[index].handle.isValid())
		{
			available = &m_impl->slots[index];
			break;
		}
	}
	if (available == 0)
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	GpuHandle created;
	const RenderResult result = device->createTexture(descriptor, initialData,
		initialDataCount, &created);
	if (result != RENDER_RESULT_OK)
	{
		if (result == RENDER_RESULT_DEVICE_REMOVED)
		{
			InvalidateAllAuthorities();
		}
		return result;
	}
	if (!created.isValid())
	{
		return RENDER_RESULT_FAILED;
	}
	Slot &slot = *available;
	const RenderResult completionResult = CompleteMutation(device, result);
	if (completionResult != RENDER_RESULT_OK)
	{
		if (RollbackCreatedResource(device, created) == RENDER_RESULT_OK)
		{
			return completionResult;
		}
		m_impl->InstallHandle(slot, created);
		slot.kind = 2;
		slot.texture = descriptor;
		slot.authority = NATIVE_W3D_CONTENT_INVALID;
		slot.authorityEpoch = NextAuthorityEpoch();
		slot.backendEpoch = m_impl->state->BackendEpoch();
		return completionResult;
	}
	m_impl->InstallHandle(slot, created);
	slot.kind = 2;
	slot.texture = descriptor;
	slot.authority = initialData != 0 ? NATIVE_W3D_CONTENT_CPU :
		NATIVE_W3D_CONTENT_INVALID;
	slot.authorityEpoch = NextAuthorityEpoch();
	slot.backendEpoch = m_impl->state->BackendEpoch();
	*handle = created;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::CreateTexture(
	const TextureDescriptor &descriptor,
	const TextureSubresourceData *initialData, unsigned int initialDataCount,
	NativeW3DTextureHandle *handle)
{
	if (handle == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*handle = NativeW3DTextureHandle();
	GpuHandle resource;
	const RenderResult result = CreateTexture(descriptor, initialData,
		initialDataCount, &resource);
	if (result != RENDER_RESULT_OK)
	{
		return result;
	}
	const RenderResult acquisitionResult = AcquireTexture(resource, handle);
	if (acquisitionResult == RENDER_RESULT_OK)
	{
		return RENDER_RESULT_OK;
	}
	Destroy(resource);
	return acquisitionResult;
}

RenderResult NativeW3DResources::AcquireTexture(GpuHandle resource,
	NativeW3DTextureHandle *handle) const
{
	if (handle == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*handle = NativeW3DTextureHandle();
	const Slot *slot = Find(resource);
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	if (slot == 0 || slot->kind != 2 || slot->retired || device == 0 ||
		!device->isOperational() || !m_impl->state->IsOperational() ||
		m_impl->stateGeneration != m_impl->state->Generation())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	handle->resource = resource;
	handle->attachmentGeneration = m_impl->generation;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::AcquireTextureSurface(
	NativeW3DTextureHandle texture, unsigned int mipLevel,
	unsigned int arraySlice, NativeW3DSurfaceHandle *surface) const
{
	if (surface == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	const NativeW3DSurfaceHandle requested = *surface;
	*surface = NativeW3DSurfaceHandle();
	const Slot *slot = Find(texture.resource);
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	if (!texture.isValid() || slot == 0 || slot->kind != 2 || slot->retired ||
		device == 0 ||
		!device->isOperational() || !m_impl->state->IsOperational() ||
		texture.attachmentGeneration != m_impl->generation ||
		m_impl->stateGeneration != m_impl->state->Generation() ||
		mipLevel >= slot->texture.mipCount ||
		arraySlice >= slot->texture.arrayCount)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	const unsigned int backendEpoch = m_impl->state->BackendEpoch();
	const unsigned int mipWidth = slot->texture.width >> mipLevel;
	const unsigned int mipHeight = slot->texture.height >> mipLevel;
	const unsigned int width = mipWidth == 0 ? 1 : mipWidth;
	const unsigned int height = mipHeight == 0 ? 1 : mipHeight;
	if (requested.isValid() &&
		(requested.texture.resource != texture.resource ||
		 requested.texture.attachmentGeneration != texture.attachmentGeneration ||
		 requested.backendEpoch != backendEpoch ||
		 requested.mipLevel != mipLevel ||
		 requested.arraySlice != arraySlice || requested.width != width ||
		 requested.height != height || requested.format != slot->texture.format))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	surface->texture = texture;
	surface->backendEpoch = backendEpoch;
	surface->mipLevel = mipLevel;
	surface->arraySlice = arraySlice;
	surface->width = width;
	surface->height = height;
	surface->format = slot->texture.format;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::PublishRenderTargetWrite(
	NativeW3DSurfaceHandle surface, NativeW3DGpuContentLease *lease)
{
	if (lease == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*lease = NativeW3DGpuContentLease();
	if (!surface.isValid() || !IsValid(surface) || m_impl == 0 ||
		m_impl->state == 0 || !m_impl->state->IsOwnerThread())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	Slot *slot = Find(surface.texture.resource);
	IRenderDevice *device = m_impl->state->Device();
	if (slot == 0 || slot->kind != 2 || slot->retired || device == 0 ||
		!device->isOperational() ||
		(slot->texture.binding & (RENDER_TEXTURE_RENDER_TARGET |
			RENDER_TEXTURE_DEPTH_STENCIL)) == 0 ||
		m_impl->stateGeneration != m_impl->state->Generation())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}

	// setRenderTargets has accepted this exact logical resource before this
	// publication. The backend owns native output binding and recovery; this
	// table owns only the content epoch consumed by generation-safe callers.
	slot->authority = NATIVE_W3D_CONTENT_GPU_RENDER_TARGET;
	slot->authorityEpoch = NextAuthorityEpoch();
	slot->backendEpoch = m_impl->state->BackendEpoch();
	PopulateLease(*slot, lease);
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::UpdateBuffer(GpuHandle handle,
	const void *bytes, size_t byteCount, size_t destinationOffset,
	RenderBufferUpdateMode mode)
{
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	Slot *slot = Find(handle);
	if (device == 0 || slot == 0 || slot->kind != 1 || slot->retired || bytes == 0 ||
		byteCount == 0 || destinationOffset > slot->buffer.byteCount ||
		byteCount > slot->buffer.byteCount - destinationOffset ||
		m_impl->stateGeneration != m_impl->state->Generation())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	// These descriptor/mode rejections precede mutation in both backends.
	// A generic backend failure below must still revoke content authority.
	if (slot->buffer.usage == RENDER_USAGE_IMMUTABLE)
	{
		return RENDER_RESULT_UNSUPPORTED;
	}
	if (mode != RENDER_BUFFER_UPDATE_PRESERVE &&
		mode != RENDER_BUFFER_UPDATE_DISCARD &&
		mode != RENDER_BUFFER_UPDATE_NO_OVERWRITE)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (mode != RENDER_BUFFER_UPDATE_PRESERVE &&
		(slot->buffer.usage != RENDER_USAGE_DYNAMIC ||
		 (slot->buffer.binding != RENDER_BUFFER_VERTEX &&
		  slot->buffer.binding != RENDER_BUFFER_INDEX) ||
		 (mode == RENDER_BUFFER_UPDATE_DISCARD && destinationOffset != 0)))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	const unsigned int bufferEpoch = m_impl->state->BufferEpoch();
	NativeW3DSubmissionSequence submissionSequence = 0;
#if defined(RTS_RENDERER_HAS_D3D11)
	if (IsThreadedRenderDevice(device))
	{
		submissionSequence = static_cast<NativeW3DSubmissionSequence>(
			CurrentThreadedRenderFrameSequence(device));
	}
#endif
	const bool asynchronousPublication = submissionSequence != 0;
	if (!asynchronousPublication && !slot->pendingBufferPublications.empty())
	{
		// Terrain lighting can update before the next Begin_Render boundary.
		// Preserve the previous frame's exact completion before publishing this
		// synchronous write; a queued frame alone is not a failed mutation.
		if (m_impl->completionFence != 0)
		{
			const RenderResult fenced = m_impl->completionFence(
				m_impl->completionOwner);
			if (fenced != RENDER_RESULT_OK)
				return fenced;
			slot = Find(handle);
			if (slot == 0 || slot->authorityFailure)
				return RENDER_RESULT_FAILED;
		}
		if (!slot->pendingBufferPublications.empty())
		{
			// A missing or incomplete owner fence cannot establish ordering.
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
	}
	if (asynchronousPublication &&
		mode == RENDER_BUFFER_UPDATE_NO_OVERWRITE &&
		slot->buffer.usage == RENDER_USAGE_DYNAMIC &&
		slot->submissionBackendEpoch == bufferEpoch &&
		slot->submissionInitializedBytes.size() == 1 &&
		!slot->pendingBufferPublications.empty())
	{
		PendingBufferPublication &last =
			slot->pendingBufferPublications.back();
		const InitializedByteRange &submitted =
			slot->submissionInitializedBytes[0];
		if (last.sequence == submissionSequence &&
			last.backendEpoch == bufferEpoch &&
			last.initializedBytes.size() == 1 &&
			last.initializedBytes[0].begin == submitted.begin &&
			last.initializedBytes[0].end == submitted.end &&
			destinationOffset == submitted.end)
		{
			const size_t nextEnd = destinationOffset + byteCount;
			const NativeW3DContentAuthority nextAuthority =
				slot->submissionAuthority == NATIVE_W3D_CONTENT_CPU ?
				NATIVE_W3D_CONTENT_CPU : NATIVE_W3D_CONTENT_INVALID;
			const RenderResult accepted = device->updateBufferResource(
				handle, bytes, byteCount, destinationOffset, mode);
			if (accepted != RENDER_RESULT_OK)
				return accepted;
			slot->submissionInitializedBytes[0].end = nextEnd;
			last.initializedBytes[0].end = nextEnd;
			slot->submissionAuthority = nextAuthority;
			last.authority = nextAuthority;
			return RENDER_RESULT_OK;
		}
	}

	std::vector<InitializedByteRange> nextSubmissionRanges;
	std::vector<InitializedByteRange> nextCommittedRanges;
	std::vector<InitializedByteRange> nextRecoveryRanges;
	std::vector<PendingBufferPublication> nextPublications;
	NativeW3DContentAuthority nextAuthority = NATIVE_W3D_CONTENT_INVALID;
	bool restoresAfterFailure = false;
	try
	{
		if (mode != RENDER_BUFFER_UPDATE_DISCARD &&
			slot->submissionBackendEpoch == bufferEpoch)
		{
			nextSubmissionRanges = slot->submissionInitializedBytes;
		}
		RecordInitializedByteRange(nextSubmissionRanges, destinationOffset,
			byteCount, mode);
		const bool fullWrite = destinationOffset == 0 &&
			byteCount == slot->buffer.byteCount;
		const bool hadWholeBufferCpuAuthority =
			slot->submissionBackendEpoch == bufferEpoch &&
			slot->submissionAuthority == NATIVE_W3D_CONTENT_CPU;
		nextAuthority = fullWrite ||
			(mode != RENDER_BUFFER_UPDATE_DISCARD &&
				hadWholeBufferCpuAuthority) ? NATIVE_W3D_CONTENT_CPU :
			NATIVE_W3D_CONTENT_INVALID;
		if (slot->buffer.usage == RENDER_USAGE_DEFAULT)
		{
			if (slot->recoveryBytes.size() != slot->buffer.byteCount)
			{
				return RENDER_RESULT_FAILED;
			}
			nextRecoveryRanges = slot->recoveryInitializedBytes;
			RecordInitializedByteRange(nextRecoveryRanges, destinationOffset,
				byteCount, mode);
		}
		if (asynchronousPublication)
		{
			nextPublications = slot->pendingBufferPublications;
			if (!nextPublications.empty() &&
				nextPublications.back().sequence == submissionSequence)
			{
				restoresAfterFailure =
					nextPublications.back().restoresAfterFailure;
			}
			if (mode == RENDER_BUFFER_UPDATE_DISCARD)
			{
				restoresAfterFailure = true;
			}
			else if (fullWrite)
			{
				restoresAfterFailure = true;
			}
			PendingBufferPublication publication;
			publication.sequence = submissionSequence;
			publication.initializedBytes = nextSubmissionRanges;
			publication.authority = nextAuthority;
			publication.backendEpoch = bufferEpoch;
			publication.restoresAfterFailure = restoresAfterFailure;
			if (!nextPublications.empty() &&
				nextPublications.back().sequence == submissionSequence)
			{
				nextPublications.back() = publication;
			}
			else
			{
				nextPublications.push_back(publication);
			}
		}
		else
		{
			nextCommittedRanges = nextSubmissionRanges;
		}
	}
	catch (...)
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}

	const RenderResult accepted = device->updateBufferResource(handle, bytes,
		byteCount, destinationOffset, mode);
	if (accepted != RENDER_RESULT_OK)
	{
		if (!asynchronousPublication)
		{
			InvalidateBufferAuthority(*slot);
		}
		return accepted;
	}
	if (asynchronousPublication)
	{
		slot->submissionInitializedBytes.swap(nextSubmissionRanges);
		slot->submissionAuthority = nextAuthority;
		slot->submissionBackendEpoch = bufferEpoch;
		slot->pendingBufferPublications.swap(nextPublications);
		m_impl->pendingBuffers.Mark(static_cast<size_t>(slot - &m_impl->slots[0]));
		if (slot->buffer.usage == RENDER_USAGE_DEFAULT)
		{
			memcpy(&slot->recoveryBytes[destinationOffset], bytes, byteCount);
			slot->recoveryInitializedBytes.swap(nextRecoveryRanges);
		}
		return RENDER_RESULT_OK;
	}

	const RenderResult completed = CompleteBufferMutation(device, accepted, slot);
	if (completed != RENDER_RESULT_OK)
	{
		return completed;
	}
	slot->initializedBytes.swap(nextCommittedRanges);
	slot->submissionInitializedBytes.swap(nextSubmissionRanges);
	slot->authority = nextAuthority;
	slot->submissionAuthority = nextAuthority;
	slot->authorityEpoch = NextAuthorityEpoch();
	slot->authorityFailure = false;
	slot->backendEpoch = bufferEpoch;
	slot->submissionBackendEpoch = bufferEpoch;
	if (slot->buffer.usage == RENDER_USAGE_DEFAULT)
	{
		memcpy(&slot->recoveryBytes[destinationOffset], bytes, byteCount);
		slot->recoveryInitializedBytes.swap(nextRecoveryRanges);
	}
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::RepublishStaticBuffersAfterResize()
{
	return RepublishStaticBuffers(false);
}

RenderResult NativeW3DResources::RestoreStaticBuffersAfterRecovery()
{
	return RepublishStaticBuffers(true);
}

RenderResult NativeW3DResources::RepublishStaticBuffers(
	bool advanceBufferEpoch)
{
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	if (device == 0 || !device->isOperational() ||
		!m_impl->state->IsOperational() ||
		m_impl->stateGeneration != m_impl->state->Generation())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (advanceBufferEpoch)
	{
		const RenderResult epochResult = m_impl->state->AdvanceBufferEpoch();
		if (epochResult != RENDER_RESULT_OK)
		{
			return epochResult;
		}
	}
	const unsigned int bufferEpoch = m_impl->state->BufferEpoch();
	for (size_t slotIndex = 0; slotIndex < m_impl->slots.size(); ++slotIndex)
	{
		Slot &slot = m_impl->slots[slotIndex];
		if (!slot.handle.isValid() || slot.kind != 1 || slot.retired)
		{
			continue;
		}
		if (advanceBufferEpoch)
		{
			slot.pendingBufferPublications.clear();
		}
		if (slot.buffer.usage == RENDER_USAGE_IMMUTABLE)
		{
			if (!advanceBufferEpoch)
			{
				continue;
			}
			// The backend recreates immutable buffers from their full creation
			// image. Publish only that exact contract; immutable buffers cannot be
			// repaired through updateBufferResource.
			if (slot.buffer.byteCount == 0 ||
				!ContainsInitializedByteRange(slot.initializedBytes, 0,
					slot.buffer.byteCount))
			{
				InvalidateBufferAuthority(slot);
				return RENDER_RESULT_FAILED;
			}
			std::vector<InitializedByteRange> immutableSubmissionRanges;
			try
			{
				immutableSubmissionRanges = slot.initializedBytes;
			}
			catch (...)
			{
				InvalidateBufferAuthority(slot);
				return RENDER_RESULT_OUT_OF_MEMORY;
			}
			slot.backendEpoch = bufferEpoch;
			slot.submissionBackendEpoch = bufferEpoch;
			slot.submissionInitializedBytes.swap(immutableSubmissionRanges);
			slot.submissionAuthority = slot.authority;
			slot.authorityFailure = false;
			continue;
		}
		if (slot.buffer.usage != RENDER_USAGE_DEFAULT)
		{
			if (advanceBufferEpoch)
			{
				InvalidateBufferAuthority(slot);
			}
			continue;
		}
		if (slot.recoveryInitializedBytes.empty())
		{
			if (advanceBufferEpoch)
			{
				InvalidateBufferAuthority(slot);
			}
			continue;
		}
		if (slot.recoveryBytes.size() != slot.buffer.byteCount)
		{
			InvalidateBufferAuthority(slot);
			return RENDER_RESULT_FAILED;
		}
		std::vector<InitializedByteRange> restoredRanges;
		std::vector<InitializedByteRange> submissionRanges;
		try
		{
			restoredRanges = slot.recoveryInitializedBytes;
			submissionRanges = slot.recoveryInitializedBytes;
		}
		catch (...)
		{
			InvalidateBufferAuthority(slot);
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		for (size_t rangeIndex = 0;
			rangeIndex < slot.recoveryInitializedBytes.size(); ++rangeIndex)
		{
			const InitializedByteRange &range =
				slot.recoveryInitializedBytes[rangeIndex];
			if (range.begin >= range.end || range.end > slot.buffer.byteCount)
			{
				InvalidateBufferAuthority(slot);
				return RENDER_RESULT_FAILED;
			}
			const RenderResult result = CompleteBufferMutation(device,
				device->updateBufferResource(slot.handle,
					&slot.recoveryBytes[range.begin], range.end - range.begin,
					range.begin, RENDER_BUFFER_UPDATE_PRESERVE), &slot);
			if (result != RENDER_RESULT_OK)
			{
				return result;
			}
		}
		slot.initializedBytes.swap(restoredRanges);
		slot.submissionInitializedBytes.swap(submissionRanges);
		slot.authority = ContainsInitializedByteRange(slot.initializedBytes, 0,
			slot.buffer.byteCount) ? NATIVE_W3D_CONTENT_CPU :
			NATIVE_W3D_CONTENT_INVALID;
		slot.submissionAuthority = slot.authority;
		slot.backendEpoch = bufferEpoch;
		slot.submissionBackendEpoch = bufferEpoch;
		slot.authorityFailure = false;
	}
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::ValidateTextureRefresh(GpuHandle handle,
	const TextureDescriptor &descriptor,
	const TextureSubresourceData *subresources,
	unsigned int subresourceCount) const
{
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	const Slot *slot = Find(handle);
	if (device == 0 || !device->isOperational() || slot == 0 ||
		slot->kind != 2 || slot->retired ||
		m_impl->stateGeneration != m_impl->state->Generation())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (!EqualTextureDescriptors(slot->texture, descriptor) ||
		descriptor.usage == RENDER_USAGE_IMMUTABLE)
	{
		return RENDER_RESULT_UNSUPPORTED;
	}
	if ((descriptor.binding & RENDER_TEXTURE_DEPTH_STENCIL) != 0)
	{
		// D3D11 depth-stencil resources are not legal UpdateSubresource
		// destinations. Preserve the prior authority metadata and native state.
		return RENDER_RESULT_UNSUPPORTED;
	}
	size_t uploadBytes = 0;
	const RenderResult validationResult = ValidateTextureUpload(descriptor,
		subresources, subresourceCount, true,
		MAX_NATIVE_TEXTURE_UPLOAD_BYTES, &uploadBytes);
	if (validationResult != RENDER_RESULT_OK)
	{
		return validationResult;
	}
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::RefreshTexture(GpuHandle handle,
	const TextureDescriptor &descriptor,
	const TextureSubresourceData *subresources,
	unsigned int subresourceCount)
{
	const RenderResult validation = ValidateTextureRefresh(handle, descriptor,
		subresources, subresourceCount);
	if (validation != RENDER_RESULT_OK) return validation;
	IRenderDevice *device = m_impl->state->Device();
	Slot *slot = Find(handle);
	NativeW3DSubmissionSequence submissionSequence = 0;
#if defined(RTS_RENDERER_HAS_D3D11)
	// Render targets retain the synchronous path because a later GPU write in
	// the same frame can replace CPU authority before this refresh completes.
	if (IsThreadedRenderDevice(device) &&
		slot->authority == NATIVE_W3D_CONTENT_CPU &&
		(descriptor.binding & RENDER_TEXTURE_RENDER_TARGET) == 0)
	{
		submissionSequence = static_cast<NativeW3DSubmissionSequence>(
			CurrentThreadedRenderFrameSequence(device));
	}
#endif
	const bool asynchronousPublication = submissionSequence != 0;
	if (!asynchronousPublication && !slot->pendingTexturePublications.empty())
	{
		if (m_impl->completionFence != 0)
		{
			const RenderResult fenced = m_impl->completionFence(
				m_impl->completionOwner);
			if (fenced != RENDER_RESULT_OK)
				return fenced;
			slot = Find(handle);
			if (slot == 0)
				return RENDER_RESULT_FAILED;
		}
		if (!slot->pendingTexturePublications.empty())
			return RENDER_RESULT_INVALID_ARGUMENT;
	}
	std::vector<PendingTexturePublication> nextPublications;
	if (asynchronousPublication)
	{
		try
		{
			nextPublications = slot->pendingTexturePublications;
			PendingTexturePublication publication;
			publication.sequence = submissionSequence;
			publication.backendEpoch = m_impl->state->BackendEpoch();
			if (!nextPublications.empty() &&
				nextPublications.back().sequence == submissionSequence)
			{
				nextPublications.back() = publication;
			}
			else
			{
				nextPublications.push_back(publication);
			}
		}
		catch (...)
		{
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
	}
	const RenderResult accepted = device->refreshTexture(handle, descriptor,
		subresources, subresourceCount);
	if (asynchronousPublication && accepted == RENDER_RESULT_OK)
	{
		slot->pendingTexturePublications.swap(nextPublications);
		m_impl->pendingTextures.Mark(static_cast<size_t>(slot - &m_impl->slots[0]));
		return RENDER_RESULT_OK;
	}
	const RenderResult result = CompleteMutation(device, accepted);
	if (result == RENDER_RESULT_OK)
	{
		slot->authority = NATIVE_W3D_CONTENT_CPU;
		slot->authorityEpoch = NextAuthorityEpoch();
		slot->backendEpoch = m_impl->state->BackendEpoch();
	}
	return result;
}

RenderResult NativeW3DResources::RefreshTexture(
	NativeW3DTextureHandle handle, const TextureDescriptor &descriptor,
	const TextureSubresourceData *subresources,
	unsigned int subresourceCount)
{
	return IsValid(handle) ? RefreshTexture(handle.resource, descriptor,
		subresources, subresourceCount) : RENDER_RESULT_INVALID_ARGUMENT;
}

RenderResult NativeW3DResources::DescribeBuffer(GpuHandle handle,
	NativeW3DBufferDescription *description) const
{
	if (description == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*description = NativeW3DBufferDescription();
	const Slot *slot = Find(handle);
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	if (slot == 0 || slot->kind != 1 || device == 0 ||
		!device->isOperational() ||
		m_impl->stateGeneration != m_impl->state->Generation())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	description->descriptor = slot->buffer;
	description->authority = EffectiveAuthority(*slot);
	description->authorityEpoch = slot->authorityEpoch;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::DescribeTexture(GpuHandle handle,
	NativeW3DTextureDescription *description) const
{
	if (description == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*description = NativeW3DTextureDescription();
	const Slot *slot = Find(handle);
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	if (slot == 0 || slot->kind != 2 || slot->retired || device == 0 ||
		!device->isOperational() ||
		m_impl->stateGeneration != m_impl->state->Generation())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	description->descriptor = slot->texture;
	description->authority = EffectiveAuthority(*slot);
	description->authorityEpoch = slot->authorityEpoch;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::ValidateTextureCopy(GpuHandle handle) const
{
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	const Slot *slot = Find(handle);
	if (device == 0 || !device->isOperational() || slot == 0 ||
		slot->kind != 2 || slot->retired ||
		m_impl->stateGeneration != m_impl->state->Generation())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	// These descriptor exclusions are known before calling the backend or
	// admitting a threaded command. No mutation has occurred, so rejecting an
	// unsupported destination must not revoke unrelated content authorities.
	// Backend/fence failures below remain fail-closed, including failures after
	// a copy executed but rebinding its texture failed.
	if ((slot->texture.binding & RENDER_TEXTURE_SHADER_RESOURCE) == 0 ||
		slot->texture.mipCount != 1 || slot->texture.arrayCount != 1 ||
		slot->texture.usage == RENDER_USAGE_IMMUTABLE)
	{
		return RENDER_RESULT_UNSUPPORTED;
	}
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::CopyActiveColorTargetToTexture(
	GpuHandle handle, NativeW3DGpuContentLease *lease)
{
	if (lease == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*lease = NativeW3DGpuContentLease();
	const RenderResult validation = ValidateTextureCopy(handle);
	if (validation != RENDER_RESULT_OK) return validation;
	IRenderDevice *device = m_impl->state->Device();
	Slot *slot = Find(handle);
	const RenderResult result = CompleteMutation(device,
		device->copyActiveColorTargetToTexture(handle));
	if (result == RENDER_RESULT_OK)
	{
		// The copy executes after every earlier refresh packet drained above. It is
		// the final mutation for this texture, so an older frame completion must
		// not publish CPU authority over the newly issued GPU lease.
		slot->pendingTexturePublications.clear();
		slot->authority = NATIVE_W3D_CONTENT_GPU_RENDER_TARGET;
		slot->authorityEpoch = NextAuthorityEpoch();
		slot->backendEpoch = m_impl->state->BackendEpoch();
		PopulateLease(*slot, lease);
	}
	return result;
}

RenderResult NativeW3DResources::AcquireGpuContentLease(GpuHandle handle,
	NativeW3DGpuContentLease *lease) const
{
	if (lease == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	const NativeW3DGpuContentLease requested = *lease;
	*lease = NativeW3DGpuContentLease();
	const Slot *slot = Find(handle);
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	if (slot == 0 || slot->kind != 2 || slot->retired || device == 0 ||
		!device->isOperational() ||
		m_impl->stateGeneration != m_impl->state->Generation() ||
		EffectiveAuthority(*slot) != NATIVE_W3D_CONTENT_GPU_RENDER_TARGET)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (requested.isValid() &&
		(requested.resource != slot->handle ||
		requested.attachmentGeneration != m_impl->generation ||
		requested.backendEpoch != slot->backendEpoch ||
		requested.authorityEpoch != slot->authorityEpoch))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	PopulateLease(*slot, lease);
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::AcquireVertexBufferRange(
	GpuHandle resource, unsigned int stride, unsigned int offset,
	unsigned int startVertex, unsigned int vertexCount,
	GpuHandle *validated) const
{
	if (validated == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*validated = GpuHandle();
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	if (m_impl == 0 || m_impl->state == 0 ||
		!m_impl->state->IsOperational() ||
		device == 0 || !device->isOperational() ||
		m_impl->stateGeneration != m_impl->state->Generation() ||
		!IsVertexRangeValid(resource, stride, offset, startVertex, vertexCount))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*validated = resource;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::AcquireIndexBufferRange(
	GpuHandle resource, RenderFormat format, unsigned int offset,
	unsigned int startIndex, unsigned int indexCount,
	GpuHandle *validated) const
{
	if (validated == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*validated = GpuHandle();
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	if (m_impl == 0 || m_impl->state == 0 ||
		!m_impl->state->IsOperational() ||
		device == 0 || !device->isOperational() ||
		m_impl->stateGeneration != m_impl->state->Generation() ||
		!IsIndexRangeValid(resource, format, offset, startIndex, indexCount))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*validated = resource;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::AcquireVertexBufferRangeForSubmission(
	GpuHandle resource, unsigned int stride, unsigned int offset,
	unsigned int startVertex, unsigned int vertexCount,
	GpuHandle *validated) const
{
	if (validated == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*validated = GpuHandle();
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	if (m_impl == 0 || m_impl->state == 0 ||
		!m_impl->state->IsOperational() || device == 0 ||
		!device->isOperational() ||
		m_impl->stateGeneration != m_impl->state->Generation() ||
		!IsVertexRangeValidForSubmission(resource, stride, offset,
			startVertex, vertexCount))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*validated = resource;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::AcquireIndexBufferRangeForSubmission(
	GpuHandle resource, RenderFormat format, unsigned int offset,
	unsigned int startIndex, unsigned int indexCount,
	GpuHandle *validated) const
{
	if (validated == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*validated = GpuHandle();
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	if (m_impl == 0 || m_impl->state == 0 ||
		!m_impl->state->IsOperational() || device == 0 ||
		!device->isOperational() ||
		m_impl->stateGeneration != m_impl->state->Generation() ||
		!IsIndexRangeValidForSubmission(resource, format, offset,
			startIndex, indexCount))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*validated = resource;
	return RENDER_RESULT_OK;
}

bool NativeW3DResources::Destroy(GpuHandle handle)
{
	if (!IsOwnerThread())
	{
		return false;
	}
	Slot *slot = Find(handle);
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	if (slot == 0 || HasTextureCleanupTicket(m_impl, handle) ||
		HasBufferCleanupTicket(m_impl, handle) ||
		device == 0 || !device->isOperational() ||
		!m_impl->state->IsOperational() ||
		m_impl->stateGeneration != m_impl->state->Generation())
	{
		return false;
	}
	if (DestroyResourceAndWait(device, handle) != RENDER_RESULT_OK)
	{
		if (slot->kind == 1)
		{
			InvalidateBufferAuthority(*slot);
		}
		else
		{
			InvalidateTextureAuthority(*slot);
		}
		return false;
	}
	*slot = Slot();
	return true;
}

bool NativeW3DResources::DestroyTexture(NativeW3DTextureHandle handle)
{
	const Slot *slot = Find(handle.resource);
	return IsValid(handle) && slot != 0 && slot->kind == 2 ?
		Destroy(handle.resource) : false;
}

bool NativeW3DResources::RetireBuffer(GpuHandle handle)
{
	if (!IsOwnerThread() || HasBufferCleanupTicket(m_impl, handle))
	{
		return false;
	}
	return RetireBufferImpl(m_impl, handle);
}

bool NativeW3DResources::RetireTexture(NativeW3DTextureHandle handle)
{
	if (!IsOwnerThread() ||
		HasTextureCleanupTicket(m_impl, handle.resource))
	{
		return false;
	}
	return RetireTextureImpl(m_impl, handle);
}

bool NativeW3DResources::RetireTextureImpl(Impl *impl,
	NativeW3DTextureHandle handle)
{
	Slot *slot = 0;
	if (impl != 0)
	{
		for (size_t index = 0; index < impl->slots.size(); ++index)
		{
			if (impl->slots[index].handle == handle.resource)
			{
				slot = &impl->slots[index];
				break;
			}
		}
	}
	IRenderDevice *device = impl == 0 || impl->state == 0 ? 0 :
		impl->state->Device();
	if (!handle.isValid() || slot == 0 || slot->kind != 2 || slot->retired ||
		device == 0 || !device->isOperational() ||
		!impl->state->IsOperational() ||
		handle.attachmentGeneration != impl->generation ||
		impl->stateGeneration != impl->state->Generation())
	{
		return false;
	}
	if (DestroyResourceAndWait(device, handle.resource) == RENDER_RESULT_OK)
	{
		*slot = Slot();
		return true;
	}

	// Ownership has transferred to this registry even though the backend
	// refused the immediate release.  Hide the exact retired slot from all
	// consumers and let Shutdown retry physical destruction.
	slot->retired = true;
	slot->authority = NATIVE_W3D_CONTENT_INVALID;
	++impl->nextAuthorityEpoch;
	if (impl->nextAuthorityEpoch == 0)
	{
		++impl->nextAuthorityEpoch;
	}
	slot->authorityEpoch = impl->nextAuthorityEpoch;
	return true;
}

bool NativeW3DResources::RetireBufferImpl(Impl *impl, GpuHandle handle)
{
	Slot *slot = 0;
	if (impl != 0)
	{
		for (size_t index = 0; index < impl->slots.size(); ++index)
		{
			if (impl->slots[index].handle == handle)
			{
				slot = &impl->slots[index];
				break;
			}
		}
	}
	IRenderDevice *device = impl == 0 || impl->state == 0 ? 0 :
		impl->state->Device();
	if (!handle.isValid() || slot == 0 || slot->kind != 1 || slot->retired ||
		device == 0 || !device->isOperational() ||
		!impl->state->IsOperational() || impl->stateGeneration !=
		impl->state->Generation())
	{
		return false;
	}
	if (DestroyResourceAndWait(device, handle) == RENDER_RESULT_OK)
	{
		*slot = Slot();
		return true;
	}

	// The owner has transferred the exact slot to the registry even though the
	// backend refused this release.  Retiring it makes all typed acquisitions
	// fail closed while Shutdown retains the live handle for a later retry.
	// This helper is an instance method because it advances the table-owned
	// authority epoch, while this cleanup path only retains the implementation
	// pointer.  Keep the equivalent invalidation inline here so the fallback
	// callback remains static and can operate without a facade object.
	slot->authority = NATIVE_W3D_CONTENT_INVALID;
	slot->initializedBytes.clear();
	slot->submissionInitializedBytes.clear();
	slot->pendingBufferPublications.clear();
	slot->submissionAuthority = NATIVE_W3D_CONTENT_INVALID;
	slot->backendEpoch = 0;
	slot->submissionBackendEpoch = 0;
	if (slot->buffer.usage != RENDER_USAGE_DEFAULT)
	{
		slot->recoveryInitializedBytes.clear();
		slot->recoveryBytes.clear();
	}
	slot->authorityFailure = true;
	++impl->nextAuthorityEpoch;
	if (impl->nextAuthorityEpoch == 0)
	{
		++impl->nextAuthorityEpoch;
	}
	slot->authorityEpoch = impl->nextAuthorityEpoch;
	slot->retired = true;
	return true;
}

bool NativeW3DResources::HasTextureCleanupTicket(const Impl *impl,
	GpuHandle handle)
{
	if (impl == 0 || !handle.isValid())
	{
		return false;
	}
	ScopedResourceTableLock lock(impl->cleanupLock);
	for (const NativeW3DTextureCleanupTicket *ticket =
		impl->cleanupTickets; ticket != 0; ticket = ticket->m_next)
	{
		if (ticket->m_handle.resource == handle)
		{
			return true;
		}
	}
	return false;
}

bool NativeW3DResources::HasBufferCleanupTicket(const Impl *impl,
	GpuHandle handle)
{
	if (impl == 0 || !handle.isValid())
	{
		return false;
	}
	ScopedResourceTableLock lock(impl->cleanupLock);
	for (const NativeW3DBufferCleanupTicket *ticket =
		impl->bufferCleanupTickets; ticket != 0; ticket = ticket->m_next)
	{
		if (ticket->m_handle == handle)
		{
			return true;
		}
	}
	return false;
}

RenderResult NativeW3DResources::CreateTextureCleanupTicket(
	NativeW3DTextureHandle handle, NativeW3DTextureCleanupTicket **ticket)
{
	return AcquireTextureCleanupTicket(handle, true, ticket);
}

RenderResult NativeW3DResources::AcquireTextureCleanupTicket(
	NativeW3DTextureHandle handle, bool retireOnRelease,
	NativeW3DTextureCleanupTicket **ticket)
{
	if (ticket == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*ticket = 0;
	if (!IsOwnerThread() || !IsValid(handle))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	Slot *slot = Find(handle.resource);
	{
		ScopedResourceTableLock lock(m_impl->cleanupLock);
		NativeW3DTextureCleanupTicket *existing = slot->textureTicket;
		if (existing != 0)
		{
			// Zero references means cleanup has won; never resurrect it.
			if (existing->m_references == 0 || existing->m_references ==
				static_cast<size_t>(-1))
				return RENDER_RESULT_FAILED;
			++existing->m_references;
			existing->m_retireOnRelease |= retireOnRelease;
			*ticket = existing;
			return RENDER_RESULT_OK;
		}
	}
	NativeW3DTextureCleanupTicket *created =
		new (std::nothrow) NativeW3DTextureCleanupTicket(m_impl, handle,
			retireOnRelease, static_cast<size_t>(slot - &m_impl->slots[0]));
	if (created == 0)
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	AddImplReference(m_impl);
	{
		ScopedResourceTableLock lock(m_impl->cleanupLock);
		created->m_next = m_impl->cleanupTickets;
		m_impl->cleanupTickets = created;
		slot->textureTicket = created;
	}
	*ticket = created;
	return RENDER_RESULT_OK;
}

bool NativeW3DResources::IsCleanupOwnerThread(
	const NativeW3DTextureCleanupTicket *ticket)
{
	const Impl *impl = ticket == 0 ? 0 : static_cast<const Impl *>(ticket->m_table);
	return impl != 0 && impl->IsCleanupOwnerThread();
}

bool NativeW3DResources::IsCleanupOwnerThread(
	const NativeW3DBufferCleanupTicket *ticket)
{
	const Impl *impl = ticket == 0 ? 0 : static_cast<const Impl *>(ticket->m_table);
	return impl != 0 && impl->IsCleanupOwnerThread();
}

bool NativeW3DResources::AddTextureTicketReference(
	NativeW3DTextureCleanupTicket *ticket)
{
	Impl *impl = ticket == 0 ? 0 : static_cast<Impl *>(ticket->m_table);
	if (impl == 0)
		return false;
	ScopedResourceTableLock lock(impl->cleanupLock);
	if (ticket->m_references == 0 || ticket->m_references == static_cast<size_t>(-1))
		return false;
	++ticket->m_references;
	return true;
}

RenderResult NativeW3DResources::ReleaseTextureCleanupTicket(
	NativeW3DTextureCleanupTicket *ticket)
{
	Impl *impl = ticket == 0 ? 0 : static_cast<Impl *>(ticket->m_table);
	if (impl == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	NativeW3DRenderState *state = 0;
	bool retireOnRelease = false;
	{
		ScopedResourceTableLock lock(impl->cleanupLock);
		if (ticket->m_references == 0)
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (--ticket->m_references != 0)
			return RENDER_RESULT_OK;
		retireOnRelease = ticket->m_retireOnRelease;
		state = impl->state;
		if (state != 0)
		{
			state->AddRef();
		}
	}
	if (state == 0 || !retireOnRelease)
	{
		// The table fallback already destroyed every exact backend slot. Only
		// this externally held logical token remains.
		ForgetTextureCleanupTicket(impl, ticket);
		if (state != 0)
			state->Release();
		return RENDER_RESULT_OK;
	}
	if (state->IsOwnerThread() &&
		RetireTextureImpl(impl, ticket->m_handle))
	{
		ForgetTextureCleanupTicket(impl, ticket);
		state->Release();
		return RENDER_RESULT_OK;
	}
	RenderResult result = state->EnqueueFallbackCleanup(
		DestroyTransferredTexture, ticket, ReleaseTransferredTexture,
		&ticket->m_fallback);
	if (result != RENDER_RESULT_OK && !state->IsAcceptingCleanup())
	{
		// A closed state with a bound table is the failed-recovery terminal path.
		// Its native allocations are already gone, so do not strand the last
		// externally held logical ticket after the owner object disappears.
		ForgetTextureCleanupTicket(impl, ticket);
		result = RENDER_RESULT_OK;
	}
	else if (result != RENDER_RESULT_OK)
	{
		// Refused transfer: the caller still owns its original reference.
		ScopedResourceTableLock lock(impl->cleanupLock);
		ticket->m_references = 1;
	}
	state->Release();
	return result;
}

RenderResult NativeW3DResources::CreateBufferCleanupTicket(
	GpuHandle handle, NativeW3DBufferCleanupTicket **ticket)
{
	if (ticket == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*ticket = 0;
	if (!IsOwnerThread() || !IsValid(handle))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}

	NativeW3DBufferCleanupTicket *created = 0;
	{
		ScopedResourceTableLock lock(m_impl->cleanupLock);
		for (unsigned int index = 0;
			index < m_impl->bufferCleanupTicketCapacity; ++index)
		{
			NativeW3DBufferCleanupTicket &candidate =
				m_impl->bufferCleanupTicketPool[index];
			if (candidate.m_inUse)
			{
				continue;
			}
			candidate.m_table = m_impl;
			candidate.m_handle = handle;
			candidate.m_next = m_impl->bufferCleanupTickets;
			candidate.m_inUse = true;
			m_impl->bufferCleanupTickets = &candidate;
			created = &candidate;
			break;
		}
	}
	if (created == 0)
	{
		// The pool is sized to the resource-slot capacity.  Reaching this path
		// means another producer owns a direct slot without a ticket; fail the
		// owner creation before publishing an untracked handle.
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	AddImplReference(m_impl);
	*ticket = created;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DResources::ReleaseBufferCleanupTicket(
	NativeW3DBufferCleanupTicket *ticket)
{
	Impl *impl = ticket == 0 ? 0 : static_cast<Impl *>(ticket->m_table);
	if (impl == 0 || !ticket->m_inUse)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	NativeW3DRenderState *state = 0;
	{
		ScopedResourceTableLock lock(impl->cleanupLock);
		state = impl->state;
		if (state != 0)
		{
			state->AddRef();
		}
	}
	if (state == 0)
	{
		// A terminal table cleanup may already be queued ahead of this ticket.
		// Never recycle the pool node while that fallback still references it.
		if (!ticket->m_fallback.IsQueued())
		{
			ForgetBufferCleanupTicket(impl, ticket);
		}
		return RENDER_RESULT_OK;
	}
	if (ticket->m_fallback.IsQueued())
	{
		// The render owner already owns the queued fallback.  This call merely
		// detaches the dying facade from that owner-thread cleanup path.
		state->Release();
		return RENDER_RESULT_OK;
	}
	if (state->IsOwnerThread() && RetireBufferImpl(impl, ticket->m_handle))
	{
		ForgetBufferCleanupTicket(impl, ticket);
		state->Release();
		return RENDER_RESULT_OK;
	}
	RenderResult result = state->EnqueueFallbackCleanup(
		DestroyTransferredBuffer, ticket, ReleaseTransferredBuffer,
		&ticket->m_fallback);
	if (result != RENDER_RESULT_OK && state->IsBackendTerminal())
	{
		// A terminal backend has already discarded native allocations.  Clear
		// only this exact slot, then recycle the node; an operational closed
		// queue instead keeps the ticket linked so Shutdown remains blocked.
		{
			ScopedResourceTableLock lock(impl->cleanupLock);
			for (size_t index = 0; index < impl->slots.size(); ++index)
			{
				if (impl->slots[index].handle == ticket->m_handle)
				{
					impl->slots[index] = Slot();
					break;
				}
			}
		}
		ForgetBufferCleanupTicket(impl, ticket);
		result = RENDER_RESULT_OK;
	}
	state->Release();
	return result;
}

void NativeW3DResources::ForgetTextureCleanupTicket(
	Impl *impl, NativeW3DTextureCleanupTicket *ticket)
{
	if (ticket == 0 || impl == 0)
	{
		return;
	}
	bool forgotten = false;
	{
		ScopedResourceTableLock lock(impl->cleanupLock);
		NativeW3DTextureCleanupTicket **link = &impl->cleanupTickets;
		while (*link != 0 && *link != ticket)
		{
			link = &(*link)->m_next;
		}
		if (*link == ticket)
		{
			*link = ticket->m_next;
			if (ticket->m_slotIndex < impl->slots.size() &&
				impl->slots[ticket->m_slotIndex].textureTicket == ticket)
				impl->slots[ticket->m_slotIndex].textureTicket = 0;
			ticket->m_next = 0;
			ticket->m_table = 0;
			forgotten = true;
		}
	}
	if (forgotten)
	{
		delete ticket;
		ReleaseImplReference(impl);
	}
}

void NativeW3DResources::ForgetBufferCleanupTicket(
	Impl *impl, NativeW3DBufferCleanupTicket *ticket)
{
	if (ticket == 0 || impl == 0)
	{
		return;
	}
	bool forgotten = false;
	{
		ScopedResourceTableLock lock(impl->cleanupLock);
		NativeW3DBufferCleanupTicket **link = &impl->bufferCleanupTickets;
		while (*link != 0 && *link != ticket)
		{
			link = &(*link)->m_next;
		}
		if (*link == ticket)
		{
			*link = ticket->m_next;
			ticket->m_next = 0;
			ticket->m_table = 0;
			ticket->m_handle = GpuHandle();
			ticket->m_inUse = false;
			forgotten = true;
		}
	}
	if (forgotten)
	{
		ReleaseImplReference(impl);
	}
}

void NativeW3DResources::DestroyTransferredTexture(void *context)
{
	NativeW3DTextureCleanupTicket *ticket =
		static_cast<NativeW3DTextureCleanupTicket *>(context);
	Impl *impl = ticket == 0 ? 0 : static_cast<Impl *>(ticket->m_table);
	if (impl == 0)
	{
		throw 1;
	}
	NativeW3DRenderState *state = 0;
	unsigned int stateGeneration = 0;
	{
		ScopedResourceTableLock lock(impl->cleanupLock);
		state = impl->state;
		stateGeneration = impl->stateGeneration;
		if (state != 0)
		{
			state->AddRef();
		}
	}
	if (state == 0)
	{
		return;
	}
	IRenderDevice *device = state->Device();
	const bool terminallyDetached = device == 0 &&
		stateGeneration != state->Generation();
	const bool terminallyUnavailable = device != 0 &&
		!device->isOperational();
	if (terminallyDetached || terminallyUnavailable)
	{
		// Recovery has already discarded the backend allocation table. Clear only
		// the exact old typed slot; the queue's release callback unlinks its ticket.
		{
			ScopedResourceTableLock lock(impl->cleanupLock);
			if (ticket->m_handle.attachmentGeneration == impl->generation)
			{
				for (size_t index = 0; index < impl->slots.size(); ++index)
				{
					if (impl->slots[index].handle == ticket->m_handle.resource)
					{
						impl->slots[index] = Slot();
						break;
					}
				}
			}
		}
		state->Release();
		return;
	}
	const bool retired = RetireTextureImpl(impl, ticket->m_handle);
	state->Release();
	if (!retired)
	{
		throw 1;
	}
}

void NativeW3DResources::ReleaseTransferredTexture(void *context)
{
	NativeW3DTextureCleanupTicket *ticket =
		static_cast<NativeW3DTextureCleanupTicket *>(context);
	Impl *impl = ticket == 0 ? 0 : static_cast<Impl *>(ticket->m_table);
	if (impl != 0)
	{
		ForgetTextureCleanupTicket(impl, ticket);
	}
}

void NativeW3DResources::DestroyTransferredBuffer(void *context)
{
	NativeW3DBufferCleanupTicket *ticket =
		static_cast<NativeW3DBufferCleanupTicket *>(context);
	Impl *impl = ticket == 0 ? 0 : static_cast<Impl *>(ticket->m_table);
	if (impl == 0)
	{
		throw 1;
	}
	NativeW3DRenderState *state = 0;
	{
		ScopedResourceTableLock lock(impl->cleanupLock);
		state = impl->state;
		if (state != 0)
		{
			state->AddRef();
		}
	}
	if (state == 0)
	{
		return;
	}
	if (state->IsBackendTerminal())
	{
		{
			ScopedResourceTableLock lock(impl->cleanupLock);
			for (size_t index = 0; index < impl->slots.size(); ++index)
			{
				if (impl->slots[index].handle == ticket->m_handle)
				{
					impl->slots[index] = Slot();
					break;
				}
			}
		}
		state->Release();
		return;
	}
	const bool retired = RetireBufferImpl(impl, ticket->m_handle);
	state->Release();
	if (!retired)
	{
		throw 1;
	}
}

void NativeW3DResources::ReleaseTransferredBuffer(void *context)
{
	NativeW3DBufferCleanupTicket *ticket =
		static_cast<NativeW3DBufferCleanupTicket *>(context);
	Impl *impl = ticket == 0 ? 0 : static_cast<Impl *>(ticket->m_table);
	if (impl != 0)
	{
		ForgetBufferCleanupTicket(impl, ticket);
	}
}

bool NativeW3DResources::IsOwnerThread() const
{
	return m_impl != 0 && m_impl->state != 0 &&
		m_impl->state->IsOwnerThread();
}

bool NativeW3DResources::IsValid(GpuHandle handle) const
{
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	const Slot *slot = Find(handle);
	return m_impl != 0 && m_impl->state != 0 &&
		m_impl->state->IsOperational() && device != 0 &&
		device->isOperational() &&
		m_impl->stateGeneration == m_impl->state->Generation() &&
		slot != 0 && !slot->retired;
}

bool NativeW3DResources::QueryBufferBinding(GpuHandle handle,
	NativeW3DBufferBinding &binding) const
{
	binding = NativeW3DBufferBinding();
#if defined(_WIN64)
	// IsOperational checks the accepting owner and both attached pointers.
	// Find only reads the local table. No wait or callback precedes the
	// generation check, and the live backend probe still runs last.
	const NativeW3DRenderState *state = m_impl == 0 ? 0 : m_impl->state;
	if (state == 0 || !state->IsOperational())
		return false;
	const Slot *slot = Find(handle);
	if (slot == 0 || slot->kind != 1 || slot->retired ||
		m_impl->stateGeneration != state->m_generation ||
		!state->m_device->isOperational())
		return false;
#else
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	if (device == 0 || !m_impl->state->IsOperational())
		return false;
	const Slot *slot = Find(handle);
	if (slot == 0 || slot->kind != 1 || slot->retired ||
		m_impl->stateGeneration != m_impl->state->Generation() ||
		!device->isOperational())
		return false;
#endif

	// Owner acquisition and command execution can straddle completion
	// publication or recovery. Each boundary performs its own live lookup.
	binding.binding = slot->buffer.binding;
	binding.stride = slot->buffer.stride;
	binding.authorityFailure = slot->authorityFailure;
	return true;
}

bool NativeW3DResources::HasBufferAuthorityFailure(GpuHandle handle) const
{
	NativeW3DBufferBinding binding;
	return QueryBufferBinding(handle, binding) && binding.authorityFailure;
}

bool NativeW3DResources::IsValid(NativeW3DTextureHandle handle) const
{
	const Slot *slot = Find(handle.resource);
	return handle.isValid() && m_impl != 0 && m_impl->state != 0 &&
		handle.attachmentGeneration == m_impl->generation &&
		IsValid(handle.resource) && slot != 0 && slot->kind == 2;
}

bool NativeW3DResources::IsValid(NativeW3DSurfaceHandle handle) const
{
	if (!handle.isValid())
	{
		return false;
	}
	NativeW3DSurfaceHandle validated = handle;
	return AcquireTextureSurface(handle.texture, handle.mipLevel,
		handle.arraySlice, &validated) == RENDER_RESULT_OK;
}

NativeW3DResources::Slot *NativeW3DResources::Find(GpuHandle handle)
{
	return const_cast<Slot *>(
		static_cast<const NativeW3DResources *>(this)->Find(handle));
}

const NativeW3DResources::Slot *NativeW3DResources::Find(
	GpuHandle handle) const
{
	if (m_impl == 0 || !handle.isValid())
	{
		return 0;
	}
	const size_t handleIndex = handle.index();
	// Both tables have the same fixed size for the lifetime of Impl.
	const size_t capacity = m_impl->slotByHandleIndex.size();
	if (handleIndex < capacity)
	{
		const unsigned int hint = m_impl->slotByHandleIndex[handleIndex];
		if (hint < capacity && m_impl->slots[hint].handle == handle)
			return &m_impl->slots[hint];
		if (m_impl->slots[handleIndex].handle == handle)
			return &m_impl->slots[handleIndex];
	}
	return m_impl->ScanForHandle(handle);
}

NativeW3DContentAuthority NativeW3DResources::EffectiveAuthority(
	const Slot &slot) const
{
	if (slot.retired)
	{
		return NATIVE_W3D_CONTENT_INVALID;
	}
	if (slot.kind == 1 && (m_impl == 0 || m_impl->state == 0 ||
		slot.backendEpoch != m_impl->state->BufferEpoch()))
	{
		return NATIVE_W3D_CONTENT_INVALID;
	}
	if (slot.authority == NATIVE_W3D_CONTENT_GPU_RENDER_TARGET &&
		(m_impl == 0 || m_impl->state == 0 ||
		slot.backendEpoch != m_impl->state->BackendEpoch()))
	{
		return NATIVE_W3D_CONTENT_INVALID;
	}
	return slot.authority;
}

RenderResult NativeW3DResources::CompleteMutation(IRenderDevice *device,
	RenderResult result)
{
	result = WaitForMutation(device, result);
	if (result != RENDER_RESULT_OK)
	{
		InvalidateAllAuthorities();
	}
	return result;
}

RenderResult NativeW3DResources::CompleteBufferMutation(IRenderDevice *device,
	RenderResult result, Slot *affected)
{
	result = WaitForMutation(device, result);
	if (result != RENDER_RESULT_OK && affected != 0)
	{
		InvalidateBufferAuthority(*affected);
	}
	return result;
}

void NativeW3DResources::InvalidateBufferAuthority(Slot &slot)
{
	if (slot.kind != 1 || !slot.handle.isValid())
	{
		return;
	}
	slot.authority = NATIVE_W3D_CONTENT_INVALID;
	slot.initializedBytes.clear();
	slot.submissionInitializedBytes.clear();
	slot.pendingBufferPublications.clear();
	slot.submissionAuthority = NATIVE_W3D_CONTENT_INVALID;
	slot.backendEpoch = 0;
	slot.submissionBackendEpoch = 0;
	if (slot.buffer.usage != RENDER_USAGE_DEFAULT)
	{
		slot.recoveryInitializedBytes.clear();
		slot.recoveryBytes.clear();
	}
	slot.authorityFailure = true;
	slot.authorityEpoch = NextAuthorityEpoch();
}

void NativeW3DResources::InvalidateTextureAuthority(Slot &slot)
{
	if (slot.kind != 2 || !slot.handle.isValid())
	{
		return;
	}
	slot.pendingTexturePublications.clear();
	slot.authority = NATIVE_W3D_CONTENT_INVALID;
	slot.authorityEpoch = NextAuthorityEpoch();
}

void NativeW3DResources::InvalidateGpuAuthorities()
{
	if (m_impl == 0)
	{
		return;
	}
	for (size_t index = 0; index < m_impl->slots.size(); ++index)
	{
		Slot &slot = m_impl->slots[index];
		if (slot.handle.isValid() && slot.kind == 2 &&
			slot.authority == NATIVE_W3D_CONTENT_GPU_RENDER_TARGET)
		{
			slot.authority = NATIVE_W3D_CONTENT_INVALID;
			slot.authorityEpoch = NextAuthorityEpoch();
		}
	}
}

void NativeW3DResources::InvalidateAllAuthorities()
{
	if (m_impl == 0)
	{
		return;
	}
	bool invalidateBufferEpoch = false;
	for (size_t index = 0; index < m_impl->slots.size(); ++index)
	{
		Slot &slot = m_impl->slots[index];
		if (!slot.handle.isValid())
		{
			continue;
		}
		if (slot.kind == 1)
		{
			// Keep the CPU-owned recovery image and exact initialized ranges.
			// Advancing the buffer epoch below hides them until recovery has
			// synchronously republished every recoverable static range.
			slot.pendingBufferPublications.clear();
			slot.submissionInitializedBytes.clear();
			slot.submissionAuthority = NATIVE_W3D_CONTENT_INVALID;
			slot.submissionBackendEpoch = 0;
			if (slot.buffer.usage == RENDER_USAGE_DYNAMIC)
			{
				slot.initializedBytes.clear();
				slot.authority = NATIVE_W3D_CONTENT_INVALID;
				slot.authorityEpoch = NextAuthorityEpoch();
			}
			invalidateBufferEpoch = true;
		}
		else
		{
			InvalidateTextureAuthority(slot);
		}
	}
	if (invalidateBufferEpoch && m_impl->state != 0)
	{
		m_impl->state->AdvanceBufferEpoch();
	}
}

bool NativeW3DResources::IsBufferRangeInitialized(const Slot &slot,
	size_t offset, size_t byteCount) const
{
	if (slot.retired || m_impl == 0 || m_impl->state == 0 ||
		slot.backendEpoch != m_impl->state->BufferEpoch() ||
		byteCount == 0 || offset > slot.buffer.byteCount ||
		byteCount > slot.buffer.byteCount - offset)
	{
		return false;
	}
	return ContainsInitializedByteRange(slot.initializedBytes, offset,
		byteCount);
}

bool NativeW3DResources::IsBufferRangeInitializedForSubmission(
	const Slot &slot, size_t offset, size_t byteCount) const
{
	if (slot.retired || m_impl == 0 || m_impl->state == 0 ||
		slot.submissionBackendEpoch != m_impl->state->BufferEpoch() ||
		byteCount == 0 || offset > slot.buffer.byteCount ||
		byteCount > slot.buffer.byteCount - offset)
	{
		return false;
	}
	return ContainsInitializedByteRange(slot.submissionInitializedBytes,
		offset, byteCount);
}

unsigned int NativeW3DResources::NextAuthorityEpoch()
{
	++m_impl->nextAuthorityEpoch;
	if (m_impl->nextAuthorityEpoch == 0)
	{
		++m_impl->nextAuthorityEpoch;
	}
	return m_impl->nextAuthorityEpoch;
}

void NativeW3DResources::PopulateLease(const Slot &slot,
	NativeW3DGpuContentLease *lease) const
{
	lease->resource = slot.handle;
	lease->attachmentGeneration = m_impl->generation;
	lease->backendEpoch = slot.backendEpoch;
	lease->authorityEpoch = slot.authorityEpoch;
}

bool NativeW3DResources::IsVertexRangeValid(GpuHandle handle,
	unsigned int stride, unsigned int offset, unsigned int startVertex,
	unsigned int vertexCount) const
{
	const Slot *slot = Find(handle);
	if (slot == 0 || slot->kind != 1 ||
		(slot->buffer.binding & RENDER_BUFFER_VERTEX) == 0 || stride == 0 ||
		vertexCount == 0)
	{
		return false;
	}
	const size_t entries = static_cast<size_t>(startVertex) + vertexCount;
	if (slot->buffer.stride != stride || entries < startVertex ||
		entries > (static_cast<size_t>(-1) - offset) / stride)
	{
		return false;
	}
	const size_t rangeBegin = static_cast<size_t>(offset) +
		static_cast<size_t>(startVertex) * stride;
	const size_t rangeBytes = static_cast<size_t>(vertexCount) * stride;
	return
		static_cast<size_t>(offset) + entries * stride <= slot->buffer.byteCount &&
		IsBufferRangeInitialized(*slot, rangeBegin, rangeBytes);
}

bool NativeW3DResources::IsIndexRangeValid(GpuHandle handle,
	RenderFormat format, unsigned int offset, unsigned int startIndex,
	unsigned int indexCount) const
{
	const unsigned int indexSize = format == RENDER_FORMAT_R16_UINT ? 2U :
		(format == RENDER_FORMAT_R32_UINT ? 4U : 0U);
	const Slot *slot = Find(handle);
	if (slot == 0 || slot->kind != 1 ||
		(slot->buffer.binding & RENDER_BUFFER_INDEX) == 0 || indexSize == 0 ||
		indexCount == 0)
	{
		return false;
	}
	const size_t entries = static_cast<size_t>(startIndex) + indexCount;
	if (entries < startIndex ||
		entries > (static_cast<size_t>(-1) - offset) / indexSize)
	{
		return false;
	}
	const size_t rangeBegin = static_cast<size_t>(offset) +
		static_cast<size_t>(startIndex) * indexSize;
	const size_t rangeBytes = static_cast<size_t>(indexCount) * indexSize;
	return static_cast<size_t>(offset) + entries * indexSize <=
		slot->buffer.byteCount &&
		IsBufferRangeInitialized(*slot, rangeBegin, rangeBytes);
}

bool NativeW3DResources::IsVertexRangeValidForSubmission(GpuHandle handle,
	unsigned int stride, unsigned int offset, unsigned int startVertex,
	unsigned int vertexCount) const
{
	const Slot *slot = Find(handle);
	if (slot == 0 || slot->kind != 1 ||
		(slot->buffer.binding & RENDER_BUFFER_VERTEX) == 0 || stride == 0 ||
		vertexCount == 0)
	{
		return false;
	}
	const size_t entries = static_cast<size_t>(startVertex) + vertexCount;
	if (slot->buffer.stride != stride || entries < startVertex ||
		entries > (static_cast<size_t>(-1) - offset) / stride)
	{
		return false;
	}
	const size_t rangeBegin = static_cast<size_t>(offset) +
		static_cast<size_t>(startVertex) * stride;
	const size_t rangeBytes = static_cast<size_t>(vertexCount) * stride;
	return static_cast<size_t>(offset) + entries * stride <=
		slot->buffer.byteCount &&
		IsBufferRangeInitializedForSubmission(*slot, rangeBegin, rangeBytes);
}

bool NativeW3DResources::IsIndexRangeValidForSubmission(GpuHandle handle,
	RenderFormat format, unsigned int offset, unsigned int startIndex,
	unsigned int indexCount) const
{
	const unsigned int indexSize = format == RENDER_FORMAT_R16_UINT ? 2U :
		(format == RENDER_FORMAT_R32_UINT ? 4U : 0U);
	const Slot *slot = Find(handle);
	if (slot == 0 || slot->kind != 1 ||
		(slot->buffer.binding & RENDER_BUFFER_INDEX) == 0 || indexSize == 0 ||
		indexCount == 0)
	{
		return false;
	}
	const size_t entries = static_cast<size_t>(startIndex) + indexCount;
	if (entries < startIndex ||
		entries > (static_cast<size_t>(-1) - offset) / indexSize)
	{
		return false;
	}
	const size_t rangeBegin = static_cast<size_t>(offset) +
		static_cast<size_t>(startIndex) * indexSize;
	const size_t rangeBytes = static_cast<size_t>(indexCount) * indexSize;
	return static_cast<size_t>(offset) + entries * indexSize <=
		slot->buffer.byteCount &&
		IsBufferRangeInitializedForSubmission(*slot, rangeBegin, rangeBytes);
}

bool NativeW3DResources::IsTextureValidOrEmpty(GpuHandle handle) const
{
	if (!handle.isValid())
	{
		return true;
	}
	const Slot *slot = Find(handle);
	return slot != 0 && slot->kind == 2 && !slot->retired &&
		EffectiveAuthority(*slot) != NATIVE_W3D_CONTENT_INVALID;
}

void NativeW3DResources::DestroyDeferredResourceTable(void *context)
{
	Impl *impl = static_cast<Impl *>(context);
	NativeW3DRenderState *state = 0;
	if (impl != 0)
	{
		ScopedResourceTableLock lock(impl->cleanupLock);
		state = impl->state;
	}
	if (impl == 0)
	{
		throw 1;
	}
	if (state == 0)
	{
		return;
	}
	IRenderDevice *device = state->Device();
	const bool terminallyDetached = device == 0 &&
		impl->stateGeneration != state->Generation();
	const bool terminallyUnavailable = device != 0 &&
		!device->isOperational();
	if (!terminallyDetached && !terminallyUnavailable &&
		(device == 0 || impl->stateGeneration != state->Generation()))
	{
		throw 1;
	}
	for (size_t index = 0; index < impl->slots.size(); ++index)
	{
		Slot &slot = impl->slots[index];
		if (!slot.handle.isValid())
		{
			continue;
		}
		if (!terminallyDetached && !terminallyUnavailable &&
			DestroyResourceAndWait(device, slot.handle) != RENDER_RESULT_OK)
		{
			throw 1;
		}
		slot = Slot();
	}
	{
		ScopedResourceTableLock lock(impl->cleanupLock);
		if (impl->state != state)
		{
			throw 1;
		}
		impl->state = 0;
		impl->stateGeneration = 0;
	}
	state->UnregisterResourceTable();
	state->Release();
}

void NativeW3DResources::ReleaseDeferredResourceTable(void *context)
{
	ReleaseImplReference(static_cast<Impl *>(context));
}

bool NativeW3DResources::IsBoundTo(const NativeW3DRenderer *renderer) const
{
#if defined(_WIN64)
	const NativeW3DRenderState *state = m_impl == 0 ? 0 : m_impl->state;
	// Recheck the current table generation after the virtual device probe.
	return state != 0 && renderer != 0 && state == renderer->m_state &&
		state->IsOperational() && state->m_device->isOperational() &&
		m_impl->stateGeneration == m_impl->state->Generation();
#else
	IRenderDevice *device = m_impl == 0 || m_impl->state == 0 ? 0 :
		m_impl->state->Device();
	return m_impl != 0 && m_impl->state != 0 && renderer != 0 &&
		m_impl->state == renderer->m_state && m_impl->state->IsOperational() &&
		device != 0 && device->isOperational() &&
		m_impl->stateGeneration == m_impl->state->Generation();
#endif
}
}
}
