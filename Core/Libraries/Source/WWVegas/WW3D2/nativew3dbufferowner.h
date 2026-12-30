#ifndef RTS_WW3D2_NATIVEW3DBUFFEROWNER_H
#define RTS_WW3D2_NATIVEW3DBUFFEROWNER_H

#include "Renderer/NativeW3DResources.h"
#include "Renderer/NativeVertexUpdate.h"
#include "Renderer/NativeTerrainLightUpdate.h"

class DX8VertexBufferClass;

namespace rts
{
namespace render
{

// The native x64 compatibility classes borrow the product's one resource
// registry. The bridge owns that registry and must unbind it before backend
// shutdown. No backend object or COM interface crosses this boundary.
RenderResult BindNativeW3DBufferResources(NativeW3DResources *resources);
RenderResult UnbindNativeW3DBufferResources(NativeW3DResources *resources);
// Clears only the exact publication metadata.  This is used by an aggregate
// destructor while the shared game-owner lifecycle gate is held; it performs
// no backend work and is safe before the resource facade member is destroyed.
void InvalidateNativeW3DBufferResources(NativeW3DResources *resources);
// All buffer facade calls are render-owner operations.  This query is used by
// the compatibility-shaped lock wrappers before they touch either a native
// resource or a sorting allocation.
bool IsNativeW3DBufferOwnerThread();

class NativeW3DBufferOwner
{
public:
	NativeW3DBufferOwner();
	~NativeW3DBufferOwner();

	RenderResult Create(const BufferDescriptor &descriptor);
	RenderResult Reset();
	RenderResult Lock(size_t destinationOffset, size_t byteCount,
		RenderBufferUpdateMode mode, void **data);
	// The caller must overwrite every byte in the admitted span before Unlock.
	// Only staging prefill is omitted; DISCARD authority invalidation remains.
	RenderResult LockForFullOverwrite(size_t destinationOffset, size_t byteCount,
		RenderBufferUpdateMode mode, void **data);
	RenderResult LockVertexUpdate(NativeVertexUpdate &update, void **data);
	RenderResult UpdateTerrainLight(const NativeTerrainLightUpdate &update,
		NativeTerrainLightReceipt &receipt);
	RenderResult Unlock();
	// Whether a partial PRESERVE can replace an otherwise complete upload.
	bool CanPreserveDefaultVertices(unsigned int stride, unsigned int count) const;
	RenderResult AcquireVertexRange(unsigned int stride, unsigned int offset,
		unsigned int startVertex, unsigned int vertexCount,
		GpuHandle *validated) const;
	// Binding admission validates only owner identity, live generation, and
	// buffer kind. Exact initialized-byte proof remains at draw-range
	// acquisition/submission, because legacy callers bind larger capacities than
	// the prefix they draw (for example shadow decal batches).
	RenderResult AcquireVertexBinding(GpuHandle *validated) const;
	RenderResult AcquireIndexRange(RenderFormat format, unsigned int offset,
		unsigned int startIndex, unsigned int indexCount,
		GpuHandle *validated) const;
	RenderResult AcquireIndexBinding(GpuHandle *validated) const;

	// Borrow on the producer only, until the next mutation, reset or release.
	// Validates the complete prefix for ordered submission, including holes.
	const unsigned char *PeekDynamicPrefix(unsigned int stride, unsigned int count,
		GpuHandle *validated) const;
	bool IsLocked() const;
	bool HasFailedMutation() const;

private:
	friend struct NativeW3DBufferOwnerTestAccess;
	friend class ::DX8VertexBufferClass;
	// Only the scoped skin writer may borrow the unexposed upload suffix.
	// A public lock must never return storage retained by a queued draw.
	unsigned char *TryBeginSkinPage(const void *staging, size_t offset, size_t bytes);
	RenderResult UnlockImpl(bool skinWriter);
	NativeW3DBufferOwner(const NativeW3DBufferOwner &);
	NativeW3DBufferOwner &operator=(const NativeW3DBufferOwner &);

	RenderResult RecreateForDiscard();
	RenderResult LockImpl(size_t destinationOffset, size_t byteCount,
		RenderBufferUpdateMode mode, void **data, bool fullOverwrite,
		NativeVertexUpdate *update = nullptr);
	RenderResult AcquireBinding(unsigned int requiredBinding, GpuHandle *validated) const;
	bool QueryBinding(NativeW3DBufferBinding &binding) const;
	bool MatchesPublication() const;
	NativeW3DResources *ActiveResources() const;
	void ObserveAuthorityFailure(NativeW3DResources *resources) const;
	void FinishLock();
	void ReleaseStaging();
	void ReleaseUploads();
	NativeBufferUpload *PrepareUpload(NativeW3DResources *resources);
	const unsigned char *AuthoritativeData() const;

	NativeW3DResources *m_resources;
	unsigned int m_bindingGeneration;
	BufferDescriptor m_descriptor;
	GpuHandle m_handle;
	NativeW3DBufferCleanupTicket *m_cleanupTicket;
	// A replacement must remain owner-reachable when the old backend handle
	// refuses destruction.  It is retried before the next discard recreation.
	GpuHandle m_deferredHandle;
	NativeW3DBufferCleanupTicket *m_deferredCleanupTicket;
	// A private byte image keeps PRESERVE/NO_OVERWRITE staging deterministic
	// even when the backend only exposes a write mapping. It is deliberately
	// owner-local: no renderer resource or API object crosses this boundary.
	// Idle pages may restart only after the last packet has been recycled.
	static constexpr size_t BaseUploadSlots = 3;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	static constexpr size_t UploadSlots = 6;
#else
	static constexpr size_t UploadSlots = BaseUploadSlots;
#endif
	NativeBufferUpload *m_uploads[UploadSlots] = {};
	NativeBufferUpload *m_activeUpload = nullptr;
	NativeBufferUpload *m_skinUpload = nullptr; // borrowed from m_uploads until FinishLock
	unsigned char *m_authoritative;
	size_t m_authoritativeBytes;
	// Bytes from here to the end of the private image are logically zero.
	// Only read the materialized prefix. Holes inside it are physically zero
	// but still require independent initialized-range proof for submission.
	size_t m_authoritativeWrittenEnd;
	unsigned char *m_staging;
	size_t m_stagingCapacity;
	size_t m_lockOffset;
	size_t m_lockBytes;
	RenderBufferUpdateMode m_lockMode;
	bool m_locked;
	mutable bool m_failedMutation;
	bool m_narrowVertexUpdate = false;
};

}
}

#endif
