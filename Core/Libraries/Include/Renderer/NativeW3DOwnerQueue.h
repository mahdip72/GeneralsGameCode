#ifndef RTS_RENDERER_NATIVEW3DOWNERQUEUE_H
#define RTS_RENDERER_NATIVEW3DOWNERQUEUE_H

#include "Renderer/RendererDevice.h"

#ifdef _WIN64
#include <atomic>
#endif

namespace rts
{
namespace render
{
// Commands are deliberately represented by a C-style callback and context so
// the queue remains usable by the VS6/C++98 compatibility lane.  Callbacks
// execute on the thread that successfully bound the queue as its owner.
typedef void (*NativeW3DOwnerCommand)(void *context);
typedef void (*NativeW3DOwnerContextRelease)(void *context);

// A caller-owned, allocation-free queue entry for terminal cleanup that must
// not be lost when the bounded packet queue is full.  One entry may be queued
// at a time; it stays queued if its callback throws so the owner can retry it.
class NativeW3DOwnerFallbackEntry
{
public:
	NativeW3DOwnerFallbackEntry();
	~NativeW3DOwnerFallbackEntry();
	// This is a caller-lifetime query, not a concurrent queue observer. Keep
	// the entry alive and serialize this read with enqueue/drain. A successful
	// cleanup transfer may let its release callback destroy the entry; the
	// former caller must not poll or enqueue that entry again after transfer.
	bool IsQueued() const;

private:
	friend class NativeW3DOwnerQueue;
	NativeW3DOwnerFallbackEntry(const NativeW3DOwnerFallbackEntry &);
	NativeW3DOwnerFallbackEntry &operator=(
		const NativeW3DOwnerFallbackEntry &);

	NativeW3DOwnerCommand m_command;
	NativeW3DOwnerContextRelease m_release;
	void *m_context;
	NativeW3DOwnerFallbackEntry *m_next;
	bool m_queued;
};

// The queue never stores a caller-owned/game-owned pointer directly.  Wrap
// callback state in an opaque token and keep one reference for every accepted
// queue entry.  The token's context is visible only to the command while the
// queue owns that reference; the optional release callback runs once when the
// final reference is released.  The API intentionally uses AddRef/Release
// rather than C++11 smart pointers so the legacy C++98 lane can share it.
class NativeW3DOwnerToken
{
public:
	static NativeW3DOwnerToken *Create(void *context,
		NativeW3DOwnerContextRelease release = 0);

	void AddRef();
	void Release();

private:
	friend class NativeW3DOwnerQueue;

	NativeW3DOwnerToken();
	~NativeW3DOwnerToken();
	NativeW3DOwnerToken(const NativeW3DOwnerToken &);
	NativeW3DOwnerToken &operator=(const NativeW3DOwnerToken &);

	void *Context() const;

	struct Impl;
	Impl *m_impl;
};

class NativeW3DOwnerQueue
{
public:
	// A zero maxCommands value in Drain means "the commands present when the
	// drain began".  Commands enqueued by a callback are left for the next
	// drain, which prevents a re-entrant producer from starving the owner.
	explicit NativeW3DOwnerQueue(unsigned int capacity = 256);
	~NativeW3DOwnerQueue();

	// Binding is idempotent for the current thread and rejected for another
	// thread once an owner has been established.
	RenderResult BindOwner();

	// Enqueue is safe for producers on other threads, but requires an owner to
	// have been bound first.  The queue retains the opaque token until the
	// callback has run (or the pending entry is discarded).  Queue entries
	// therefore never contain a caller-owned/game-owned pointer.
	RenderResult Enqueue(NativeW3DOwnerCommand command,
		NativeW3DOwnerToken *token);
	// Terminal resource-table teardown uses an entry embedded in the table.
	// This path performs no allocation and is not limited by packet capacity;
	// its total size is bounded by the registered resource-table count.
	RenderResult EnqueueFallback(NativeW3DOwnerCommand command, void *context,
		NativeW3DOwnerContextRelease release,
		NativeW3DOwnerFallbackEntry *entry);

	// Closing is owner-only and atomic with respect to producers.  Accepted
	// entries stay drainable, while later producers are rejected before they
	// can retain a backend-lifetime token.
	RenderResult Close();

	// Only the bound owner may drain.  drained must be non-null and receives the
	// number of callbacks removed from the queue. Ordinary callback exceptions
	// are contained and removed; a failing terminal fallback remains queued and
	// is not counted so owner cleanup can retry without orphaning live handles.
	RenderResult Drain(unsigned int maxCommands, unsigned int *drained);

	// One authoritative owner/admission check. Pending cleanup remains drainable
	// independently of this result, including after the owner closes admission.
#ifdef _WIN64
	static bool InlineReadyEnabled()
	{
		static const bool enabled = ReadInlineReadySetting();
		return enabled;
	}
	bool IsOwnerThread() const
	{
		return MatchesOwner(false);
	}
	bool IsOwnerAccepting() const
	{
		return MatchesOwner(true);
	}
#else
	bool IsOwnerThread() const;
	bool IsOwnerAccepting() const;
#endif
	bool IsBound() const;
	bool IsAccepting() const;
	unsigned int Capacity() const;
	unsigned int Size() const;

private:
	NativeW3DOwnerQueue(const NativeW3DOwnerQueue &);
	NativeW3DOwnerQueue &operator=(const NativeW3DOwnerQueue &);

#ifdef _WIN64
	using OwnerQueryState = unsigned long long;
	static constexpr OwnerQueryState OwnerQueryAccepting = 1ULL << 32;
	static constexpr OwnerQueryState OwnerQueryBound = 1ULL << 33;
	// Distinct even from a zero-initialized, never-bound queue. Published
	// values contain only a DWORD thread id and the two flag bits.
	static constexpr OwnerQueryState UnknownThread = ~0ULL;

	static bool ReadInlineReadySetting();
	bool ResolveOwner(OwnerQueryState &cached, OwnerQueryState current, bool accepting) const;
#if defined(_MSC_VER) && defined(_M_X64) && !defined(_M_ARM64EC)
	__forceinline
#endif
	bool MatchesOwner(bool accepting) const
	{
		// The open owner is the common answer for both questions. Cache
		// only this thread's key. Always acquire this queue's live word.
		static thread_local OwnerQueryState cached = UnknownThread;
		const OwnerQueryState current = m_ownerQueryState.load(std::memory_order_acquire);
		return current == cached || ResolveOwner(cached, current, accepting);
	}
	// Keep the packed owner ID and admission flags next to the render state.
	// Zero rejects both queries, even when allocating or binding the queue
	// failed. Only BindOwner and Close publish under the queue lock.
	std::atomic<OwnerQueryState> m_ownerQueryState{0};
#endif

	struct Impl;
	Impl *m_impl;
};
}
}

#endif
