#include "nativew3dbufferowner.h"
#include "Lib/NativePerformance.h"
#include "Lib/HeightMapDynamicLightKernel.h"
#include "Renderer/NativeBufferUpload.h"
#include "Renderer/RenderGameClientNative.h"
#if defined(_WIN64)
#include "ParticleSlots.h"
#endif

#include <cstring>
#include <cstdlib>
#include <limits.h>
#include <new>

namespace rts
{
namespace render
{
namespace
{
NativeW3DResources *g_nativeW3DBufferResources = 0;
unsigned int g_nativeW3DBufferBindingGeneration = 0;
bool g_nativeW3DBufferBindingExhausted = false;

bool IsSupportedUpdateMode(RenderBufferUpdateMode mode)
{
	return mode == RENDER_BUFFER_UPDATE_PRESERVE ||
		mode == RENDER_BUFFER_UPDATE_DISCARD ||
		mode == RENDER_BUFFER_UPDATE_NO_OVERWRITE;
}

}

RenderResult BindNativeW3DBufferResources(NativeW3DResources *resources)
{
	NativeGameRenderOwnerScope ownerScope;
	if (resources == 0 || !resources->IsOwnerThread() ||
		(g_nativeW3DBufferResources != 0 &&
		 g_nativeW3DBufferResources != resources))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (g_nativeW3DBufferResources == resources)
	{
		return RENDER_RESULT_OK;
	}
	if (g_nativeW3DBufferBindingExhausted ||
		g_nativeW3DBufferBindingGeneration == UINT_MAX)
	{
		g_nativeW3DBufferBindingExhausted = true;
		return RENDER_RESULT_FAILED;
	}
	++g_nativeW3DBufferBindingGeneration;
	g_nativeW3DBufferResources = resources;
	return RENDER_RESULT_OK;
}

RenderResult UnbindNativeW3DBufferResources(NativeW3DResources *resources)
{
	NativeGameRenderOwnerScope ownerScope;
	if (g_nativeW3DBufferResources == 0)
	{
		return RENDER_RESULT_OK;
	}
	if (resources == 0 || g_nativeW3DBufferResources != resources ||
		!resources->IsOwnerThread())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	g_nativeW3DBufferResources = 0;
	return RENDER_RESULT_OK;
}

void InvalidateNativeW3DBufferResources(NativeW3DResources *resources)
{
	NativeGameRenderOwnerScope ownerScope;
	if (resources != 0 && g_nativeW3DBufferResources == resources)
	{
		// Metadata only: the owner lifecycle gate has already quiesced every
		// native buffer operation before this exact publication is removed.
		g_nativeW3DBufferResources = 0;
	}
}

bool IsNativeW3DBufferOwnerThread()
{
#if defined(_WIN64)
	// A command or lifecycle pin on this thread already owns the same gate.
	// This check never pumps, calls a device or retains the binding. Re-read
	// the live resource owner even under a pin: a nested call can rebind it.
	if (ParticleSlotsEnabled() && IsNativeGameRenderOwnerPinnedByCurrentThread())
		return g_nativeW3DBufferResources && g_nativeW3DBufferResources->IsOwnerThread();
#endif
	NativeGameRenderOwnerScope ownerScope;
	return g_nativeW3DBufferResources != 0 &&
		g_nativeW3DBufferResources->IsOwnerThread();
}

NativeW3DBufferOwner::NativeW3DBufferOwner() :
	m_resources(0), m_bindingGeneration(0), m_descriptor(), m_handle(),
	m_cleanupTicket(0), m_deferredHandle(), m_deferredCleanupTicket(0),
	m_authoritative(0), m_authoritativeBytes(0), m_authoritativeWrittenEnd(0),
	m_staging(0), m_stagingCapacity(0), m_lockOffset(0), m_lockBytes(0),
	m_lockMode(RENDER_BUFFER_UPDATE_PRESERVE), m_locked(false),
	m_failedMutation(false)
{
}

NativeW3DBufferOwner::~NativeW3DBufferOwner()
{
	// Reset transfers foreign-thread destruction to the resource table's
	// allocation-free fallback ticket.  A failed transfer deliberately leaves
	// the ticket linked, keeping the table alive and making shutdown fail closed;
	// this destructor must never allocate or discard a live backend handle.
	(void)Reset();
	ReleaseStaging();
	ReleaseUploads();
	delete[] m_authoritative;
	m_authoritative = 0;
	m_authoritativeBytes = 0;
	m_authoritativeWrittenEnd = 0;
}

RenderResult NativeW3DBufferOwner::Create(
	const BufferDescriptor &descriptor)
{
	const RenderResult rigidBarrier = FlushGameRigidDraws();
	if (rigidBarrier != RENDER_RESULT_OK) return rigidBarrier;
	NativeGameRenderOwnerScope ownerScope;
	if (m_resources != 0 || m_handle.isValid() || m_locked ||
		descriptor.byteCount == 0 || descriptor.stride == 0 ||
		(descriptor.binding != RENDER_BUFFER_VERTEX &&
		 descriptor.binding != RENDER_BUFFER_INDEX) ||
		(descriptor.usage != RENDER_USAGE_DEFAULT &&
		 descriptor.usage != RENDER_USAGE_DYNAMIC) ||
		g_nativeW3DBufferResources == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}

	m_resources = g_nativeW3DBufferResources;
	m_bindingGeneration = g_nativeW3DBufferBindingGeneration;
	m_descriptor = descriptor;
	unsigned char *authoritative =
		new(std::nothrow) unsigned char[descriptor.byteCount];
	if (authoritative == 0)
	{
		m_resources = 0;
		m_bindingGeneration = 0;
		m_descriptor = BufferDescriptor();
		m_failedMutation = true;
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	memset(authoritative, 0, descriptor.byteCount);
	GpuHandle created;
	// Establish a deterministic backend image before any partial PRESERVE lock.
	// A dynamic D3D11 buffer created with null initial data has undefined bytes;
	// the owner shadow alone cannot make untouched GPU bytes recoverable.  Seed
	// the native allocation from the same zeroed authoritative image.
	const RenderResult result = m_resources->CreateBuffer(m_descriptor,
		authoritative, descriptor.byteCount, &created);
	if (result != RENDER_RESULT_OK || !created.isValid())
	{
		delete[] authoritative;
		m_resources = 0;
		m_bindingGeneration = 0;
		m_descriptor = BufferDescriptor();
		m_failedMutation = true;
		return result == RENDER_RESULT_OK ? RENDER_RESULT_FAILED : result;
	}
	NativeW3DBufferCleanupTicket *cleanupTicket = 0;
	const RenderResult ticketResult =
		m_resources->CreateBufferCleanupTicket(created, &cleanupTicket);
	if (ticketResult != RENDER_RESULT_OK || cleanupTicket == 0)
	{
		if (!m_resources->Destroy(created))
		{
			(void)m_resources->RetireBuffer(created);
		}
		delete[] authoritative;
		m_resources = 0;
		m_bindingGeneration = 0;
		m_descriptor = BufferDescriptor();
		m_failedMutation = true;
		return ticketResult == RENDER_RESULT_OK ? RENDER_RESULT_FAILED :
			ticketResult;
	}
	m_handle = created;
	m_cleanupTicket = cleanupTicket;
	m_authoritative = authoritative;
	m_authoritativeBytes = descriptor.byteCount;
	m_authoritativeWrittenEnd = 0;
	m_failedMutation = false;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DBufferOwner::Reset()
{
	// Both tickets originate from the same binding. A foreign destructor
	// must be able to transfer them while the render owner holds its pin.
	const bool onOwner = NativeW3DResources::IsCleanupOwnerThread(
		m_cleanupTicket != 0 ? m_cleanupTicket : m_deferredCleanupTicket);
	const RenderResult rigidBarrier = onOwner ? FlushGameRigidDraws() : RENDER_RESULT_OK;
	// A failed flush has relinquished its unsubmitted prefix and latched the
	// original draw failure. Cleanup must still reach ordered owner retirement
	// or the allocation-free ticket queue before a destructor drops this facade.
	ReleaseStaging();
	RenderResult result = RENDER_RESULT_OK;
	if (m_deferredCleanupTicket != 0)
	{
		const RenderResult releaseResult =
			NativeW3DResources::ReleaseBufferCleanupTicket(
				m_deferredCleanupTicket);
		if (releaseResult == RENDER_RESULT_OK)
		{
			m_deferredCleanupTicket = 0;
			m_deferredHandle = GpuHandle();
		}
		else
		{
			result = releaseResult;
		}
	}
	if (m_cleanupTicket != 0)
	{
		const RenderResult releaseResult =
			NativeW3DResources::ReleaseBufferCleanupTicket(m_cleanupTicket);
		if (releaseResult == RENDER_RESULT_OK)
		{
			m_cleanupTicket = 0;
			m_handle = GpuHandle();
		}
		else
		{
			result = releaseResult;
		}
	}
	if (result != RENDER_RESULT_OK)
	{
		// A closed operational queue keeps its intrusive ticket linked.  The
		// table reference prevents resource destruction until the owner can drain
		// or explicitly resolve that ticket.
		m_failedMutation = true;
		return rigidBarrier != RENDER_RESULT_OK ? rigidBarrier : result;
	}
	m_deferredHandle = GpuHandle();
	m_handle = GpuHandle();
	m_deferredCleanupTicket = 0;
	m_cleanupTicket = 0;
	m_resources = 0;
	m_bindingGeneration = 0;
	m_descriptor = BufferDescriptor();
	ReleaseUploads();
	delete[] m_authoritative;
	m_authoritative = 0;
	m_authoritativeBytes = 0;
	m_authoritativeWrittenEnd = 0;
	m_failedMutation = false;
	return rigidBarrier != RENDER_RESULT_OK ? rigidBarrier : result;
}

RenderResult NativeW3DBufferOwner::RecreateForDiscard()
{
	const RenderResult rigidBarrier = FlushGameRigidDraws();
	if (rigidBarrier != RENDER_RESULT_OK) return rigidBarrier;
	NativeW3DResources *resources = ActiveResources();
	if (resources == 0 || !m_handle.isValid() || m_cleanupTicket == 0 ||
		!resources->IsValid(m_handle))
	{
		return RENDER_RESULT_FAILED;
	}
	if (m_deferredHandle.isValid())
	{
		if (m_deferredCleanupTicket == 0)
		{
			return RENDER_RESULT_FAILED;
		}
		const RenderResult deferredResult =
			NativeW3DResources::ReleaseBufferCleanupTicket(
				m_deferredCleanupTicket);
		if (deferredResult != RENDER_RESULT_OK)
		{
			return deferredResult;
		}
		m_deferredCleanupTicket = 0;
		m_deferredHandle = GpuHandle();
	}
	const GpuHandle previous = m_handle;
	unsigned char *zeroData = new(std::nothrow) unsigned char[
		m_descriptor.byteCount];
	if (zeroData == 0)
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	memset(zeroData, 0, m_descriptor.byteCount);
	GpuHandle replacement;
	const RenderResult result = resources->CreateBuffer(m_descriptor, zeroData,
		m_descriptor.byteCount, &replacement);
	delete[] zeroData;
	if (result != RENDER_RESULT_OK || !replacement.isValid())
	{
		return result == RENDER_RESULT_OK ? RENDER_RESULT_FAILED : result;
	}
	NativeW3DBufferCleanupTicket *replacementTicket = 0;
	const RenderResult ticketResult = resources->CreateBufferCleanupTicket(
		replacement, &replacementTicket);
	if (ticketResult != RENDER_RESULT_OK || replacementTicket == 0)
	{
		if (!resources->Destroy(replacement))
		{
			(void)resources->RetireBuffer(replacement);
		}
		return ticketResult == RENDER_RESULT_OK ? RENDER_RESULT_FAILED :
			ticketResult;
	}
	const RenderResult previousResult =
		NativeW3DResources::ReleaseBufferCleanupTicket(m_cleanupTicket);
	if (previousResult != RENDER_RESULT_OK)
	{
		// Keep the replacement ticket owner-reachable when a closed queue or
		// generation mismatch prevents retiring the previous handle.  The next
		// DISCARD first releases this replacement before trying again.
		m_deferredHandle = replacement;
		m_deferredCleanupTicket = replacementTicket;
		return previousResult;
	}
	m_cleanupTicket = 0;
	m_handle = GpuHandle();
	m_handle = replacement;
	m_cleanupTicket = replacementTicket;
	if (m_authoritative != 0 && m_authoritativeBytes != 0)
	{
		m_activeUpload = nullptr;
		memset(m_authoritative, 0, m_authoritativeBytes);
		m_authoritativeWrittenEnd = 0;
	}
	m_failedMutation = false;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DBufferOwner::Lock(size_t destinationOffset,
	size_t byteCount, RenderBufferUpdateMode mode, void **data)
{
	return LockImpl(destinationOffset, byteCount, mode, data, false);
}

RenderResult NativeW3DBufferOwner::LockForFullOverwrite(size_t destinationOffset,
	size_t byteCount, RenderBufferUpdateMode mode, void **data)
{
	return LockImpl(destinationOffset, byteCount, mode, data, true);
}

RenderResult NativeW3DBufferOwner::LockVertexUpdate(NativeVertexUpdate &update, void **data)
{
	static const bool enabled = [] {
		const char *value = rts::performance::Option("RTS_BUFFER_DIRECT");
		return value && std::strcmp(value, "1") == 0;
	}();
	update.first = 0;
	return LockImpl(0, 0, RENDER_BUFFER_UPDATE_PRESERVE, data, false, enabled ? &update : nullptr);
}

RenderResult NativeW3DBufferOwner::LockImpl(size_t destinationOffset,
	size_t byteCount, RenderBufferUpdateMode mode, void **data, bool fullOverwrite,
	NativeVertexUpdate *update)
{
	if (data != 0) *data = 0;
	const RenderResult rigidBarrier = FlushGameRigidDraws();
	if (rigidBarrier != RENDER_RESULT_OK) return rigidBarrier;
	NativeGameRenderOwnerScope ownerScope;
	if (data == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	NativeW3DResources *resources = ActiveResources();
	ObserveAuthorityFailure(resources);
	if (resources == 0 || !m_handle.isValid() || m_locked ||
		!m_authoritative || m_authoritativeBytes != m_descriptor.byteCount ||
		m_authoritativeWrittenEnd > m_authoritativeBytes ||
		!resources->IsValid(m_handle) || !IsSupportedUpdateMode(mode) ||
		destinationOffset > m_descriptor.byteCount)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (byteCount == 0)
	{
		byteCount = m_descriptor.byteCount - destinationOffset;
	}
	if (byteCount == 0 || byteCount > m_descriptor.byteCount - destinationOffset ||
		(mode == RENDER_BUFFER_UPDATE_DISCARD && destinationOffset != 0) ||
		(m_descriptor.usage != RENDER_USAGE_DYNAMIC &&
		 mode != RENDER_BUFFER_UPDATE_PRESERVE))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}

	if (m_failedMutation)
	{
		if (mode != RENDER_BUFFER_UPDATE_DISCARD || destinationOffset != 0)
		{
			return RENDER_RESULT_FAILED;
		}
		const RenderResult recreateResult = RecreateForDiscard();
		if (recreateResult != RENDER_RESULT_OK)
		{
			return recreateResult;
		}
	}
	if (update)
	{
		if (!update->select || !update->stride || update->stride != m_descriptor.stride ||
			m_descriptor.binding != RENDER_BUFFER_VERTEX || byteCount % update->stride ||
			byteCount / update->stride > UINT_MAX)
			return RENDER_RESULT_INVALID_ARGUMENT;
		// Keep the write exclusive while resolving the post-barrier range.
		// A zero-length lock is not a published staging view. In particular,
		// a reentrant Unlock must not submit bytes from an earlier lock.
		NativeVertexSpan span(static_cast<unsigned>(byteCount / update->stride));
		m_locked = true;
		bool selected = false;
		try { selected = update->select(update->context, span); }
		catch (...) { selected = false; }
		if (!m_locked || m_lockBytes) return RENDER_RESULT_FAILED;
		m_locked = false;
		if (ActiveResources() != resources || !resources->IsValid(m_handle) ||
			m_failedMutation || resources->HasBufferAuthorityFailure(m_handle))
			return RENDER_RESULT_FAILED;
		if (!selected) return RENDER_RESULT_INVALID_ARGUMENT;
		// The full upload restores authority after a reset or pending failure.
		// Never wait for another publication to make this shortcut possible.
		if (m_authoritativeWrittenEnd == byteCount && m_stagingCapacity >= byteCount &&
			resources->HasStableVertexImage(m_handle, m_descriptor.usage))
		{
			// Even an empty pass still publishes one unchanged vertex. Keep
			// the update, its generation and its failure boundary in order.
			if (!span.end && !span.Include(0, 1)) return RENDER_RESULT_INVALID_ARGUMENT;
			if (span.first >= span.end || span.end > span.capacity) return RENDER_RESULT_INVALID_ARGUMENT;
			destinationOffset = static_cast<size_t>(span.first) * update->stride;
			byteCount = static_cast<size_t>(span.end - span.first) * update->stride;
			fullOverwrite = span.overwrite;
			update->first = span.first;
		}
	}
	if (byteCount > m_stagingCapacity)
	{
		// Streaming DX8 buffers take this path once per lock. Retain the largest
		// requested range so steady-state updates do not allocate/free a staging
		// array for every upload. byteCount has already been bounded by the
		// descriptor, and Reset/destruction release this owner-local capacity.
		unsigned char *staging = new(std::nothrow) unsigned char[byteCount];
		if (staging == 0)
		{
			return RENDER_RESULT_OUT_OF_MEMORY;
		}
		delete[] m_staging;
		m_staging = staging;
		m_stagingCapacity = byteCount;
	}
	if (mode == RENDER_BUFFER_UPDATE_DISCARD)
	{
		// Invalidate the entire private image only after lock admission. Leave
		// the old storage untouched: sequential uploads replace it directly.
		m_activeUpload = nullptr;
		m_authoritativeWrittenEnd = 0;
	}
	if (!fullOverwrite)
	{
		// Never copy beyond the current image, even for a lock straddling
		// the previous write and the logically zero suffix after DISCARD.
		size_t preserved = 0;
		if (destinationOffset < m_authoritativeWrittenEnd)
		{
			const size_t available = m_authoritativeWrittenEnd - destinationOffset;
			preserved = byteCount < available ? byteCount : available;
			memcpy(m_staging, AuthoritativeData() + destinationOffset, preserved);
		}
		if (preserved < byteCount)
			memset(m_staging + preserved, 0, byteCount - preserved);
	}
	m_lockOffset = destinationOffset;
	m_lockBytes = byteCount;
	m_lockMode = mode;
	m_narrowVertexUpdate = update && byteCount != m_authoritativeBytes;
	m_locked = true;
	*data = m_staging;
	return RENDER_RESULT_OK;
}

const unsigned char *NativeW3DBufferOwner::AuthoritativeData() const
{
	return m_activeUpload ? m_activeUpload->Data() : m_authoritative;
}

void NativeW3DBufferOwner::ReleaseUploads()
{
	m_activeUpload = nullptr;
	for (NativeBufferUpload *&page : m_uploads)
	{
		if (page) page->Release();
		page = nullptr;
	}
}

NativeBufferUpload *NativeW3DBufferOwner::PrepareUpload(NativeW3DResources *resources)
{
	const bool append = m_lockMode == RENDER_BUFFER_UPDATE_NO_OVERWRITE &&
		m_lockOffset == m_authoritativeWrittenEnd;
	if (append && m_activeUpload) return m_activeUpload;

	// A small DISCARD can precede the first substantial skin upload. Allow
	// that append to promote the existing private prefix once, never a gap.
	// PRESERVE can start a new image only if it covers every materialized
	// byte. The logical zero suffix is still represented by the cursor.
	constexpr size_t threshold = 16 * 1024;
	const bool vertex = m_descriptor.usage == RENDER_USAGE_DYNAMIC &&
		m_descriptor.binding == RENDER_BUFFER_VERTEX;
	const bool discard = m_lockMode == RENDER_BUFFER_UPDATE_DISCARD;
	const bool replace = m_lockMode == RENDER_BUFFER_UPDATE_PRESERVE &&
		!m_lockOffset && m_lockBytes >= m_authoritativeWrittenEnd;
	if (m_lockBytes < threshold || m_authoritativeBytes > NativeBufferUpload::MaxCapacity ||
		(!discard && !(vertex && (replace || (append && m_lockOffset <= threshold)))))
		return nullptr;
	bool extended = false;
	if (!resources->CanStreamBuffer(m_authoritativeBytes, &extended) ||
		(!discard && !extended)) return nullptr;

	// Burst uploads can exhaust three pages before a single packet retires.
	// Keep even the extended ring below half of the same global budget.
	size_t slots = BaseUploadSlots;
	if (vertex && extended)
	{
		const size_t limit = (NativeBufferUpload::Budget / 2) /
			(sizeof(NativeBufferUpload) + m_authoritativeBytes);
		slots = limit < UploadSlots ? limit : UploadSlots;
	}
	for (size_t i = 0; i < slots; ++i)
	{
		NativeBufferUpload *&page = m_uploads[i];
		// Until admission succeeds, the old image remains authoritative.
		if (page && page == m_activeUpload) continue;
		if (!page)
		{
			page = NativeBufferUpload::Create(m_authoritativeBytes);
			if (!page) return nullptr;
		}
		else if (!page->Restart()) continue;
		if (m_lockOffset && !page->Append(0, m_authoritative, m_lockOffset))
			return nullptr;
		return page;
	}
	return nullptr;
}

unsigned char *NativeW3DBufferOwner::TryBeginSkinPage(const void *staging, size_t offset, size_t bytes)
{
	NativeGameRenderOwnerScope ownerScope;
	NativeW3DResources *resources = ActiveResources();
	if (!resources || !m_locked || !bytes || m_skinUpload || m_failedMutation || m_narrowVertexUpdate ||
		!m_staging || staging != m_staging || offset != m_lockOffset || bytes != m_lockBytes ||
		m_descriptor.binding != RENDER_BUFFER_VERTEX || m_descriptor.usage != RENDER_USAGE_DYNAMIC ||
		(m_lockMode != RENDER_BUFFER_UPDATE_DISCARD && m_lockMode != RENDER_BUFFER_UPDATE_NO_OVERWRITE) ||
		offset != m_authoritativeWrittenEnd || !resources->IsValid(m_handle))
		return nullptr;

	// DISCARD has already retired the old image. A contiguous append can
	// only replace a logically zero suffix. Both use the existing bounded
	// page admission, including the busy-page and global-budget fallback.
	NativeBufferUpload *page = PrepareUpload(resources);
	unsigned char *destination = page ? page->ProducerTail(offset, bytes) : nullptr;
	if (destination) m_skinUpload = page;
	return destination;
}

RenderResult NativeW3DBufferOwner::Unlock()
{
	return UnlockImpl(false);
}

RenderResult NativeW3DBufferOwner::UnlockImpl(bool skinWriter)
{
	// A callback cannot publish a page while its trusted writer is active.
	if (skinWriter != (m_skinUpload != nullptr)) return RENDER_RESULT_INVALID_ARGUMENT;
	if (m_locked && !m_lockBytes) return RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult rigidBarrier = FlushGameRigidDraws();
	NativeGameRenderOwnerScope ownerScope;
	if (rigidBarrier != RENDER_RESULT_OK)
	{
		if (m_locked)
		{
			// DISCARD may already have invalidated the shadow. Consume the
			// lock without publishing and require failed-upload recovery.
			FinishLock();
			m_failedMutation = true;
		}
		return rigidBarrier;
	}
	if (!m_locked)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	NativeW3DResources *resources = ActiveResources();
	ObserveAuthorityFailure(resources);
	// A previous upload can lose authority while this lock is open,
	// including during the rigid barrier above. Consume the lock without
	// submitting its staging bytes. Only a fresh DISCARD may recover it.
	if (m_failedMutation || resources == 0 || m_staging == 0 ||
		!m_handle.isValid() || !resources->IsValid(m_handle))
	{
		FinishLock();
		m_failedMutation = true;
		return RENDER_RESULT_FAILED;
	}
	if (m_narrowVertexUpdate && !resources->HasStableVertexImage(m_handle, m_descriptor.usage))
	{
		// Recovery can invalidate a dynamic image at the unlock barrier.
		// Admission required both full staging capacity and a complete private
		// image. Reconstruct the original PRESERVE upload without allocation.
		const size_t end = m_lockOffset + m_lockBytes;
		if (m_lockOffset)
		{
			memmove(m_staging + m_lockOffset, m_staging, m_lockBytes);
			memcpy(m_staging, AuthoritativeData(), m_lockOffset);
		}
		if (end < m_authoritativeBytes)
			memcpy(m_staging + end, AuthoritativeData() + end, m_authoritativeBytes - end);
		m_lockOffset = 0;
		m_lockBytes = m_authoritativeBytes;
	}
	NativeBufferUpload *upload = m_skinUpload ? m_skinUpload : PrepareUpload(resources);
	const unsigned char *source = m_skinUpload ? m_skinUpload->Data() + m_lockOffset : m_staging;
	const RenderResult result = resources->UpdateBufferInternal(m_handle, source,
		m_lockBytes, m_lockOffset, m_lockMode, upload);
	const size_t end = m_lockOffset + m_lockBytes;
	if (result == RENDER_RESULT_OK && upload &&
		(upload->WrittenEnd() == end ||
		 ((upload == m_activeUpload || m_skinUpload) && upload->Append(m_lockOffset, source, m_lockBytes))))
	{
		// Either the queue retained the new bytes, or the queue took its
		// own copy and we published only the page's unexposed suffix.
		m_activeUpload = upload;
		m_authoritativeWrittenEnd = end;
	}
	else if (result == RENDER_RESULT_OK && m_authoritative != 0 &&
		m_authoritativeBytes == m_descriptor.byteCount)
	{
		// Overlaps and sparse writes detach first.
		// Never modify a page that a pending packet may still be reading.
		if (m_activeUpload)
		{
			memcpy(m_authoritative, m_activeUpload->Data(), m_authoritativeWrittenEnd);
			m_activeUpload = nullptr;
		}
		// A disjoint write makes the gap readable by a later PRESERVE lock.
		// Materialize only that gap, never the untouched suffix. Keep the
		// published image independent of any retained writable lock view.
		if (m_lockOffset > m_authoritativeWrittenEnd)
			memset(m_authoritative + m_authoritativeWrittenEnd, 0,
				m_lockOffset - m_authoritativeWrittenEnd);
		memcpy(m_authoritative + m_lockOffset, source, m_lockBytes);
		if (m_authoritativeWrittenEnd < end)
			m_authoritativeWrittenEnd = end;
	}
	FinishLock();
	m_failedMutation = result != RENDER_RESULT_OK;
	return result;
}

RenderResult NativeW3DBufferOwner::UpdateTerrainLight(const NativeTerrainLightUpdate &update,
	NativeTerrainLightReceipt &receipt)
{
	struct Undo { unsigned index, diffuse; };
	receipt = {};
	if (!update.vertices || !update.count || !update.rowVertices ||
		update.count % update.rowVertices || update.rowVertices > update.rowStride ||
		update.stride < sizeof(Undo) || update.diffuseOffset > update.stride - sizeof(unsigned))
		return RENDER_RESULT_INVALID_ARGUMENT;

	// Reserve the normal exclusive PRESERVE lock and its scratch capacity,
	// without initializing a second copy of the entire tile. No lock view
	// escapes. A nested Unlock cannot submit the scratch during either the
	// commit barrier or a synchronous backend callback.
	void *scratch = nullptr;
	RenderResult result = LockImpl(0, 0, RENDER_BUFFER_UPDATE_PRESERVE, &scratch, true);
	if (result != RENDER_RESULT_OK) return result;
	m_lockBytes = 0;
	result = FlushGameRigidDraws();
	NativeGameRenderOwnerScope ownerScope;
	if (!m_locked || m_lockBytes) return RENDER_RESULT_FAILED;
	NativeW3DResources *resources = ActiveResources();
	ObserveAuthorityFailure(resources);
	if (result != RENDER_RESULT_OK || m_failedMutation || !resources || !resources->IsValid(m_handle))
	{
		FinishLock();
		m_failedMutation = true;
		return result != RENDER_RESULT_OK ? result : RENDER_RESULT_FAILED;
	}
	const size_t capacity = m_authoritativeBytes / update.stride;
	const unsigned rows = update.count / update.rowVertices;
	if (m_descriptor.usage != RENDER_USAGE_DEFAULT || m_descriptor.binding != RENDER_BUFFER_VERTEX ||
		m_descriptor.stride != update.stride || m_authoritativeBytes % update.stride ||
		m_activeUpload || capacity > UINT_MAX || update.first >= capacity ||
		update.rowVertices > capacity - update.first ||
		rows - 1 > (capacity - update.first - update.rowVertices) / update.rowStride)
	{
		FinishLock();
		return RENDER_RESULT_INVALID_ARGUMENT;
	}

	// A queued frame can still fail independently. In that case a complete
	// publication is required even when every diffuse value is unchanged.
	receipt.stable = m_authoritativeWrittenEnd == m_authoritativeBytes &&
		resources->HasStableVertexImage(m_handle, RENDER_USAGE_DEFAULT);
	if (m_authoritativeWrittenEnd < m_authoritativeBytes)
		memset(m_authoritative + m_authoritativeWrittenEnd, 0, m_authoritativeBytes - m_authoritativeWrittenEnd);

	// DEFAULT images never share an upload page. Journal only changed colors
	// in the reserved staging area (at most one Undo per destination vertex).
	unsigned first = static_cast<unsigned>(capacity), end = 0;
	const auto *input = update.vertices;
	for (unsigned row = 0; row < rows; ++row)
	{
		const unsigned start = update.first + row * update.rowStride;
		for (unsigned i = 0; i < update.rowVertices; ++i, ++input)
		{
			if (!input->applyLighting) continue;
			const unsigned index = start + i;
			unsigned char *color = m_authoritative + size_t(index) * update.stride + update.diffuseOffset;
			Undo previous = {index, 0};
			memcpy(&previous.diffuse, color, sizeof(unsigned));
			if (previous.diffuse == input->diffuse) continue;
			memcpy(m_staging + receipt.changed * sizeof(Undo), &previous, sizeof(Undo));
			if (receipt.changed == 0) first = index;
			++receipt.changed;
			end = index + 1;
			memcpy(color, &input->diffuse, sizeof(unsigned));
		}
	}
	if (receipt.stable && !end)
	{
		// Match the existing terrain cache hit's complete draw-range check.
		GpuHandle validated;
		receipt.stable = resources->AcquireVertexBufferRangeForSubmission(m_handle, update.stride,
			0, 0, static_cast<unsigned>(capacity), &validated) == RENDER_RESULT_OK;
	}
	if (!receipt.stable)
	{
		first = 0;
		end = static_cast<unsigned>(capacity);
	}
	if (end)
	{
		const size_t offset = size_t(first) * update.stride;
		result = resources->UpdateBufferInternal(m_handle, m_authoritative + offset,
			size_t(end - first) * update.stride, offset, RENDER_BUFFER_UPDATE_PRESERVE, nullptr);
		if (!m_locked || m_lockBytes) return RENDER_RESULT_FAILED;
		if (result == RENDER_RESULT_OK)
		{
			m_authoritativeWrittenEnd = m_authoritativeBytes;
			receipt.submitted = end - first;
		}
		else
		{
			for (unsigned i = 0; i < receipt.changed; ++i)
			{
				Undo previous;
				memcpy(&previous, m_staging + i * sizeof(Undo), sizeof(Undo));
				if (previous.index >= capacity) continue;
				memcpy(m_authoritative + size_t(previous.index) * update.stride + update.diffuseOffset,
					&previous.diffuse, sizeof(unsigned));
			}
			m_failedMutation = true;
		}
	}
	FinishLock();
	return result;
}

bool NativeW3DBufferOwner::CanPreserveDefaultVertices(unsigned int stride, unsigned int count) const
{
	NativeGameRenderOwnerScope ownerScope;
	NativeW3DResources *resources = ActiveResources();
	return resources && !m_locked && !m_failedMutation &&
		m_descriptor.usage == RENDER_USAGE_DEFAULT && m_descriptor.binding == RENDER_BUFFER_VERTEX &&
		stride && stride == m_descriptor.stride && count && m_descriptor.byteCount % stride == 0 &&
		count == m_descriptor.byteCount / stride && m_authoritative &&
		m_authoritativeBytes == m_descriptor.byteCount && m_authoritativeWrittenEnd == m_authoritativeBytes &&
		resources->HasStableVertexImage(m_handle, RENDER_USAGE_DEFAULT);
}

RenderResult NativeW3DBufferOwner::AcquireVertexRange(unsigned int stride,
	unsigned int offset, unsigned int startVertex, unsigned int vertexCount,
	GpuHandle *validated) const
{
	NativeGameRenderOwnerScope ownerScope;
	if (validated == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*validated = GpuHandle();
	NativeW3DResources *resources = ActiveResources();
	ObserveAuthorityFailure(resources);
	if (resources == 0 || m_locked || m_failedMutation ||
		!m_handle.isValid() || !resources->IsValid(m_handle))
	{
		return RENDER_RESULT_FAILED;
	}
	if (m_descriptor.binding != RENDER_BUFFER_VERTEX ||
		stride != m_descriptor.stride)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	return resources->AcquireVertexBufferRangeForSubmission(m_handle, stride, offset,
		startVertex, vertexCount, validated);
}

RenderResult NativeW3DBufferOwner::AcquireVertexBinding(
	GpuHandle *validated) const
{
	return AcquireBinding(RENDER_BUFFER_VERTEX, validated);
}

RenderResult NativeW3DBufferOwner::AcquireBinding(unsigned int requiredBinding,
	GpuHandle *validated) const
{
	NativeGameRenderOwnerScope ownerScope;
	if (validated == 0)
		return RENDER_RESULT_INVALID_ARGUMENT;
	*validated = GpuHandle();
	NativeW3DBufferBinding binding;
	if (!QueryBinding(binding))
		return RENDER_RESULT_FAILED;

	// Latch a failed asynchronous mutation even during a lock. A successful
	// partial DISCARD has no whole-buffer authority and is still bindable.
	if (binding.authorityFailure)
		m_failedMutation = true;
	if (m_locked || m_failedMutation)
		return RENDER_RESULT_FAILED;
	if (m_descriptor.binding != requiredBinding)
		return RENDER_RESULT_INVALID_ARGUMENT;
	*validated = m_handle;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DBufferOwner::AcquireIndexRange(RenderFormat format,
	unsigned int offset, unsigned int startIndex, unsigned int indexCount,
	GpuHandle *validated) const
{
	NativeGameRenderOwnerScope ownerScope;
	if (validated == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*validated = GpuHandle();
	NativeW3DResources *resources = ActiveResources();
	ObserveAuthorityFailure(resources);
	if (resources == 0 || m_locked || m_failedMutation ||
		!m_handle.isValid() || !resources->IsValid(m_handle))
	{
		return RENDER_RESULT_FAILED;
	}
	const unsigned int indexStride = format == RENDER_FORMAT_R16_UINT ? 2U :
		(format == RENDER_FORMAT_R32_UINT ? 4U : 0U);
	if (m_descriptor.binding != RENDER_BUFFER_INDEX || indexStride == 0 ||
		m_descriptor.stride != indexStride)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	return resources->AcquireIndexBufferRangeForSubmission(m_handle, format, offset,
		startIndex, indexCount, validated);
}

RenderResult NativeW3DBufferOwner::AcquireIndexBinding(
	GpuHandle *validated) const
{
	return AcquireBinding(RENDER_BUFFER_INDEX, validated);
}

const unsigned char *NativeW3DBufferOwner::PeekDynamicPrefix(
	unsigned int stride, unsigned int count, GpuHandle *validated) const
{
	NativeGameRenderOwnerScope ownerScope;
	if (!validated) return nullptr;
	*validated = GpuHandle();
	if (!ActiveResources() || m_descriptor.usage != RENDER_USAGE_DYNAMIC ||
		!m_authoritative || !stride || stride != m_descriptor.stride ||
		!count || count > m_authoritativeWrittenEnd / stride)
		return nullptr;
	// WrittenEnd alone does not prove continuity or current backend authority.
	if (m_descriptor.binding == RENDER_BUFFER_VERTEX)
		return AcquireVertexRange(stride, 0, 0, count, validated) == RENDER_RESULT_OK ?
			AuthoritativeData() : nullptr;
	return stride == sizeof(unsigned short) &&
		AcquireIndexRange(RENDER_FORMAT_R16_UINT, 0, 0, count, validated) == RENDER_RESULT_OK ?
		AuthoritativeData() : nullptr;
}

bool NativeW3DBufferOwner::IsLocked() const
{
	return m_locked;
}

bool NativeW3DBufferOwner::HasFailedMutation() const
{
	NativeGameRenderOwnerScope ownerScope;
	NativeW3DBufferBinding binding;
	if (QueryBinding(binding) && binding.authorityFailure)
		m_failedMutation = true;
	return m_failedMutation;
}

bool NativeW3DBufferOwner::QueryBinding(NativeW3DBufferBinding &binding) const
{
	// The caller holds the owner gate. Check the exact publication here,
	// then establish affinity and admission together in the table lookup.
	if (!MatchesPublication()) return false;
	NativeW3DResources *table = m_resources;
	const unsigned int generation = m_bindingGeneration;
	const NativeW3DResources::BindingProbe result =
		table->QueryBufferBindingImpl(m_handle, m_failedMutation, binding);
	// A custom probe can unbind and publish even the very same table.
	// The table checked the live handle. Check the facade's identity too.
	return result == NativeW3DResources::BindingDirect ||
		(result == NativeW3DResources::BindingVirtual && table == m_resources &&
			generation == m_bindingGeneration && MatchesPublication());
}

void NativeW3DBufferOwner::ObserveAuthorityFailure(
	NativeW3DResources *resources) const
{
	if (!m_failedMutation && resources != 0 && m_handle.isValid() &&
		resources->HasBufferAuthorityFailure(m_handle))
	{
		m_failedMutation = true;
	}
}

bool NativeW3DBufferOwner::MatchesPublication() const
{
	return m_resources != 0 && m_resources == g_nativeW3DBufferResources &&
		m_bindingGeneration != 0 &&
		m_bindingGeneration == g_nativeW3DBufferBindingGeneration;
}

NativeW3DResources *NativeW3DBufferOwner::ActiveResources() const
{
	return MatchesPublication() && m_resources->IsOwnerThread() ? m_resources : 0;
}

void NativeW3DBufferOwner::FinishLock()
{
	m_skinUpload = nullptr;
	m_lockOffset = 0;
	m_lockBytes = 0;
	m_lockMode = RENDER_BUFFER_UPDATE_PRESERVE;
	m_narrowVertexUpdate = false;
	m_locked = false;
}

void NativeW3DBufferOwner::ReleaseStaging()
{
	FinishLock();
	delete[] m_staging;
	m_staging = 0;
	m_stagingCapacity = 0;
}

}
}
