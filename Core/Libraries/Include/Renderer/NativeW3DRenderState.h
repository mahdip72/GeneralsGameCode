#ifndef RTS_RENDERER_NATIVEW3DRENDERSTATE_H
#define RTS_RENDERER_NATIVEW3DRENDERSTATE_H

#include "Renderer/NativeW3DOwnerQueue.h"
#ifdef _WIN64
#include "Renderer/ThreadedRenderDevice.h"
#endif

namespace rts
{
namespace render
{
class NativeW3DRenderer;
class NativeW3DResources;
class NativeW3DResourceHost;
class NativeW3DRecoveryTestAccess;
// This is the shared lifetime authority for the native facade and resource
// tables.  It deliberately owns no game object and exposes no backend COM
// pointer.  Producers may queue an opaque cleanup token only while the render
// owner accepts cleanup; shutdown closes admission before device teardown and
// drains already accepted work on the owner.  The renderer owns the final
// state reference until that drain completes, preventing cleanup packets from
// retaining their own containing queue.
class NativeW3DRenderState
{
public:
	static NativeW3DRenderState *Create(unsigned int cleanupCapacity = 256,
		unsigned int initialGeneration = 1);

	void AddRef();
	void Release();

	RenderResult BindOwner();
	RenderResult BeginShutdown();
	RenderResult EnqueueCleanup(NativeW3DOwnerCommand command,
		NativeW3DOwnerToken *token);
	RenderResult EnqueueFallbackCleanup(NativeW3DOwnerCommand command,
		void *context, NativeW3DOwnerContextRelease release,
		NativeW3DOwnerFallbackEntry *entry);
	RenderResult DrainCleanup(unsigned int maxCommands, unsigned int *drained);

	bool IsOwnerThread() const { return m_cleanup.IsOwnerThread(); }
	bool IsAcceptingCleanup() const;
	unsigned int PendingCleanup() const;
	unsigned int BoundResourceTables() const;

private:
	friend class NativeW3DRenderer;
	friend class NativeW3DResources;
	friend class NativeW3DResourceHost;
	friend class NativeW3DRecoveryTestAccess;

	NativeW3DRenderState(unsigned int cleanupCapacity,
		unsigned int initialGeneration);
	~NativeW3DRenderState();
	NativeW3DRenderState(const NativeW3DRenderState &);
	NativeW3DRenderState &operator=(const NativeW3DRenderState &);

	RenderResult AttachBackend(IRenderDevice *device, IRenderContext *context);
	RenderResult ReplaceContext(IRenderContext *context);
	RenderResult AdvanceBufferEpoch();
	RenderResult DetachBackend(bool allowBoundResourceTables = false);
	RenderResult RegisterResourceTable();
	void UnregisterResourceTable();
	void MarkBackendTerminal();
	bool IsBackendTerminal() const;
	bool IsOperational() const
	{
		return m_cleanup.IsOwnerAccepting() && m_device != 0 && m_context != 0;
	}
#ifdef _WIN64
	// Only after IsOperational(), within one callback-free lookup. Bind
	// supplies this exact acquire source only for the final threaded device
	// and its own producer context. Never retain it across a virtual call.
	const std::atomic<bool> *ThreadedOperationalFlag() const
	{
		return m_ownerView.operational;
	}
#endif
	bool IsBackendReady() const
	{
		if (!IsOperational()) return false;
#ifdef _WIN64
		if (m_ownerView.operational)
			return m_ownerView.operational->load(std::memory_order_acquire);
#endif
		return m_device->isOperational();
	}
	unsigned int Generation() const { return IsOwnerThread() ? m_generation : 0; }
	unsigned int BackendEpoch() const { return IsOwnerThread() ? m_backendEpoch : 0; }
	unsigned int BufferEpoch() const { return IsOwnerThread() ? m_bufferEpoch : 0; }
	// Non-null backend pointers prove current owner affinity, even while
	// draining after Close. They do not imply admission or device readiness.
	IRenderDevice *Device() const { return IsOwnerThread() ? m_device : 0; }
	IRenderContext *Context() const { return IsOwnerThread() ? m_context : 0; }

	volatile long m_references;
	NativeW3DOwnerQueue m_cleanup;
	IRenderDevice *m_device;
	IRenderContext *m_context;
#ifdef _WIN64
	ThreadedRenderOwnerView m_ownerView;
#endif
	unsigned int m_generation;
	unsigned int m_backendEpoch;
	unsigned int m_bufferEpoch;
	volatile long m_backendTerminal;
	volatile long m_boundResourceTables;
};
}
}

#endif
