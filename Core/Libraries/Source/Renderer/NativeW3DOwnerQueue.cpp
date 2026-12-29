#include "Renderer/NativeW3DOwnerQueue.h"
#include "Lib/NativePerformance.h"
#include <Utility/interlocked_adapter.h>

#ifdef _WIN32
#include <windows.h>
#include <cstdlib>
#else
#include <pthread.h>
#endif

#include <new>

namespace rts
{
namespace render
{
namespace
{
#ifdef _WIN32
typedef unsigned long QueueThreadId;

QueueThreadId CurrentQueueThreadId()
{
	return static_cast<QueueThreadId>(GetCurrentThreadId());
}

bool SameQueueThread(QueueThreadId left, QueueThreadId right)
{
	return left == right;
}
#else
typedef pthread_t QueueThreadId;

QueueThreadId CurrentQueueThreadId()
{
	return pthread_self();
}

bool SameQueueThread(QueueThreadId left, QueueThreadId right)
{
	return pthread_equal(left, right) != 0;
}
#endif

class QueueLock
{
public:
	QueueLock() : m_initialized(false)
	{
#ifdef _WIN32
		InitializeCriticalSection(&m_lock);
		m_initialized = true;
#else
		m_initialized = pthread_mutex_init(&m_lock, 0) == 0;
#endif
	}

	~QueueLock()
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

	bool IsInitialized() const
	{
		return m_initialized;
	}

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
	QueueLock(const QueueLock &);
	QueueLock &operator=(const QueueLock &);

#ifdef _WIN32
	CRITICAL_SECTION m_lock;
#else
	pthread_mutex_t m_lock;
#endif
	bool m_initialized;
};

class ScopedQueueLock
{
public:
	explicit ScopedQueueLock(QueueLock &lock) : m_lock(lock)
	{
		m_lock.Lock();
	}

	~ScopedQueueLock()
	{
		m_lock.Unlock();
	}

private:
	ScopedQueueLock(const ScopedQueueLock &);
	ScopedQueueLock &operator=(const ScopedQueueLock &);

	QueueLock &m_lock;
};

#ifdef _WIN32
long IncrementTokenReference(volatile long *references)
{
#if defined(_MSC_VER) && _MSC_VER < 1300
	return InterlockedIncrement(const_cast<long *>(references));
#else
	return InterlockedIncrement(references);
#endif
}

long DecrementTokenReference(volatile long *references)
{
#if defined(_MSC_VER) && _MSC_VER < 1300
	return InterlockedDecrement(const_cast<long *>(references));
#else
	return InterlockedDecrement(references);
#endif
}
#else
long IncrementTokenReference(volatile long *references)
{
	return __sync_add_and_fetch(references, 1);
}

long DecrementTokenReference(volatile long *references)
{
	return __sync_sub_and_fetch(references, 1);
}
#endif
}

NativeW3DOwnerFallbackEntry::NativeW3DOwnerFallbackEntry() :
	m_command(0), m_release(0), m_context(0), m_next(0), m_queued(false)
{
}

NativeW3DOwnerFallbackEntry::~NativeW3DOwnerFallbackEntry()
{
}

bool NativeW3DOwnerFallbackEntry::IsQueued() const
{
	return m_queued;
}

struct NativeW3DOwnerToken::Impl
{
	Impl(void *requestedContext, NativeW3DOwnerContextRelease requestedRelease) :
		references(1), context(requestedContext), release(requestedRelease)
	{
	}

	volatile long references;
	void *context;
	NativeW3DOwnerContextRelease release;
};

NativeW3DOwnerToken::NativeW3DOwnerToken() : m_impl(0)
{
}

NativeW3DOwnerToken::~NativeW3DOwnerToken()
{
	delete m_impl;
	m_impl = 0;
}

NativeW3DOwnerToken *NativeW3DOwnerToken::Create(void *context,
	NativeW3DOwnerContextRelease release)
{
	NativeW3DOwnerToken *token =
		new (std::nothrow) NativeW3DOwnerToken();
	if (token == 0)
	{
		return 0;
	}
	token->m_impl = new (std::nothrow) Impl(context, release);
	if (token->m_impl == 0)
	{
		delete token;
		return 0;
	}
	return token;
}

void NativeW3DOwnerToken::AddRef()
{
	if (m_impl != 0)
	{
		IncrementTokenReference(&m_impl->references);
	}
}

void NativeW3DOwnerToken::Release()
{
	if (m_impl == 0 ||
		DecrementTokenReference(&m_impl->references) != 0)
	{
		return;
	}

	NativeW3DOwnerContextRelease release = m_impl->release;
	void *context = m_impl->context;
	delete this;
	if (release != 0)
	{
		try
		{
			release(context);
		}
		catch (...)
		{
			// Release callbacks are cleanup notifications.  They must not let a
			// queue drain or a token destructor propagate an exception.
		}
	}
}

void *NativeW3DOwnerToken::Context() const
{
	return m_impl == 0 ? 0 : m_impl->context;
}

struct NativeW3DOwnerQueue::Impl
{
	struct Entry
	{
		NativeW3DOwnerCommand command;
		NativeW3DOwnerToken *token;
	};

	Impl(unsigned int requestedCapacity) :
		entries(0),
		capacity(requestedCapacity),
		head(0),
		tail(0),
		count(0),
		fallbackHead(0),
		fallbackTail(0),
		fallbackCount(0),
		ownerBound(false),
		accepting(true),
		owner()
	{
		if (capacity != 0)
		{
			entries = new (std::nothrow) Entry[capacity];
			if (entries == 0)
			{
				capacity = 0;
			}
		}
	}

	~Impl()
	{
		delete[] entries;
	}

	Entry *entries;
	unsigned int capacity;
	unsigned int head;
	unsigned int tail;
	unsigned int count;
	NativeW3DOwnerFallbackEntry *fallbackHead;
	NativeW3DOwnerFallbackEntry *fallbackTail;
	unsigned int fallbackCount;
	bool ownerBound;
	bool accepting;
	QueueThreadId owner;
	QueueLock lock;
};

NativeW3DOwnerQueue::NativeW3DOwnerQueue(unsigned int capacity) :
	m_impl(new (std::nothrow) Impl(capacity))
{
}

NativeW3DOwnerQueue::~NativeW3DOwnerQueue()
{
	if (m_impl == 0)
	{
		return;
	}
	if (m_impl->lock.IsInitialized())
	{
		// Release queue-owned token references outside the lock.  A release
		// callback is caller code and may re-enter unrelated queue state.
		while (true)
		{
			NativeW3DOwnerToken *token = 0;
			{
				ScopedQueueLock lock(m_impl->lock);
				if (m_impl->count == 0)
				{
					break;
				}
				token = m_impl->entries[m_impl->head].token;
				m_impl->entries[m_impl->head].command = 0;
				m_impl->entries[m_impl->head].token = 0;
				m_impl->head = (m_impl->head + 1) % m_impl->capacity;
				--m_impl->count;
			}
			if (token != 0)
			{
				token->Release();
			}
		}
	}
	delete m_impl;
	m_impl = 0;
}

RenderResult NativeW3DOwnerQueue::BindOwner()
{
	if (m_impl == 0 || m_impl->capacity == 0 || !m_impl->lock.IsInitialized())
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}

	const QueueThreadId currentThread = CurrentQueueThreadId();
	ScopedQueueLock lock(m_impl->lock);
	if (!m_impl->ownerBound)
	{
		m_impl->owner = currentThread;
		m_impl->ownerBound = true;
#ifdef _WIN64
		m_ownerQueryState.store(OwnerQueryBound | OwnerQueryAccepting |
			currentThread, std::memory_order_release);
#endif
		return RENDER_RESULT_OK;
	}
	return SameQueueThread(m_impl->owner, currentThread) ?
		RENDER_RESULT_OK : RENDER_RESULT_INVALID_ARGUMENT;
}

RenderResult NativeW3DOwnerQueue::Enqueue(NativeW3DOwnerCommand command,
	NativeW3DOwnerToken *token)
{
	if (command == 0 || token == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (m_impl == 0 || m_impl->capacity == 0 || !m_impl->lock.IsInitialized())
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}

	ScopedQueueLock lock(m_impl->lock);
	if (!m_impl->ownerBound || !m_impl->accepting)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (m_impl->count == m_impl->capacity)
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}

	m_impl->entries[m_impl->tail].command = command;
	token->AddRef();
	m_impl->entries[m_impl->tail].token = token;
	m_impl->tail = (m_impl->tail + 1) % m_impl->capacity;
	++m_impl->count;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DOwnerQueue::EnqueueFallback(
	NativeW3DOwnerCommand command, void *context,
	NativeW3DOwnerContextRelease release,
	NativeW3DOwnerFallbackEntry *entry)
{
	if (command == 0 || context == 0 || entry == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (m_impl == 0 || !m_impl->lock.IsInitialized())
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}

	ScopedQueueLock lock(m_impl->lock);
	if (!m_impl->ownerBound || !m_impl->accepting || entry->m_queued)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	entry->m_command = command;
	entry->m_release = release;
	entry->m_context = context;
	entry->m_next = 0;
	entry->m_queued = true;
	if (m_impl->fallbackTail != 0)
	{
		m_impl->fallbackTail->m_next = entry;
	}
	else
	{
		m_impl->fallbackHead = entry;
	}
	m_impl->fallbackTail = entry;
	++m_impl->fallbackCount;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DOwnerQueue::Close()
{
	if (m_impl == 0 || !m_impl->lock.IsInitialized())
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	const QueueThreadId currentThread = CurrentQueueThreadId();
	ScopedQueueLock lock(m_impl->lock);
	if (!m_impl->ownerBound || !SameQueueThread(m_impl->owner, currentThread))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	m_impl->accepting = false;
#ifdef _WIN64
	m_ownerQueryState.store(OwnerQueryBound | currentThread,
		std::memory_order_release);
#endif
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DOwnerQueue::Drain(unsigned int maxCommands,
	unsigned int *drained)
{
	if (drained == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	*drained = 0;
	if (m_impl == 0 || !m_impl->lock.IsInitialized())
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}

	const QueueThreadId currentThread = CurrentQueueThreadId();
	unsigned int normalBudget = 0;
	unsigned int fallbackBudget = 0;
	{
		ScopedQueueLock lock(m_impl->lock);
		if (!m_impl->ownerBound ||
			!SameQueueThread(m_impl->owner, currentThread))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		normalBudget = m_impl->count;
		if (maxCommands != 0 && maxCommands < normalBudget)
		{
			normalBudget = maxCommands;
		}
		const unsigned int remaining = maxCommands == 0 ?
			m_impl->fallbackCount : maxCommands - normalBudget;
		fallbackBudget = m_impl->fallbackCount;
		if (maxCommands != 0 && remaining < fallbackBudget)
		{
			fallbackBudget = remaining;
		}
	}

	RenderResult result = RENDER_RESULT_OK;
	unsigned int normalDrained = 0;
	while (normalDrained < normalBudget)
	{
		NativeW3DOwnerCommand command = 0;
		NativeW3DOwnerToken *token = 0;
		{
			ScopedQueueLock lock(m_impl->lock);
			if (m_impl->count == 0)
			{
				break;
			}
			command = m_impl->entries[m_impl->head].command;
			token = m_impl->entries[m_impl->head].token;
			m_impl->entries[m_impl->head].command = 0;
			m_impl->entries[m_impl->head].token = 0;
			m_impl->head = (m_impl->head + 1) % m_impl->capacity;
			--m_impl->count;
		}

		try
		{
			command(token->Context());
		}
		catch (...)
		{
			result = RENDER_RESULT_FAILED;
		}
		token->Release();
		++normalDrained;
		++*drained;
	}

	unsigned int fallbackDrained = 0;
	while (fallbackDrained < fallbackBudget)
	{
		NativeW3DOwnerFallbackEntry *entry = 0;
		{
			ScopedQueueLock lock(m_impl->lock);
			entry = m_impl->fallbackHead;
		}
		if (entry == 0)
		{
			break;
		}

		try
		{
			entry->m_command(entry->m_context);
		}
		catch (...)
		{
			// Unlike ordinary packets, this entry owns the last path to live
			// backend handles.  Retain it for a later owner retry.
			result = RENDER_RESULT_FAILED;
			break;
		}

		NativeW3DOwnerContextRelease release = entry->m_release;
		void *context = entry->m_context;
		{
			ScopedQueueLock lock(m_impl->lock);
			if (m_impl->fallbackHead != entry)
			{
				result = RENDER_RESULT_FAILED;
				break;
			}
			m_impl->fallbackHead = entry->m_next;
			if (m_impl->fallbackHead == 0)
			{
				m_impl->fallbackTail = 0;
			}
			--m_impl->fallbackCount;
			entry->m_command = 0;
			entry->m_release = 0;
			entry->m_context = 0;
			entry->m_next = 0;
			entry->m_queued = false;
		}
		if (release != 0)
		{
			try
			{
				release(context);
			}
			catch (...)
			{
				result = RENDER_RESULT_FAILED;
			}
		}
		++fallbackDrained;
		++*drained;
	}
	return result;
}

#ifdef _WIN64
bool NativeW3DOwnerQueue::ReadInlineReadySetting()
{
	return rts::performance::IsOne(rts::performance::Option("RTS_READY_INLINE"));
}

#if defined(_MSC_VER)
__declspec(noinline)
#endif
bool NativeW3DOwnerQueue::ResolveOwner(OwnerQueryState &cached,
	OwnerQueryState current, bool accepting) const
{
	OwnerQueryState key = cached;
	if (key == UnknownThread)
	{
		key = OwnerQueryBound | OwnerQueryAccepting | CurrentQueueThreadId();
		if (InlineReadyEnabled()) cached = key;
		// Preserve the original observation after first-use option setup,
		// including in the uncached configuration.
		current = m_ownerQueryState.load(std::memory_order_acquire);
	}
	// Close retires admission, but the owner can still drain the queue.
	return (accepting ? current : current | OwnerQueryAccepting) == key;
}
#else
bool NativeW3DOwnerQueue::IsOwnerThread() const
{
	if (m_impl == 0 || !m_impl->lock.IsInitialized())
	{
		return false;
	}
	const QueueThreadId currentThread = CurrentQueueThreadId();
	ScopedQueueLock lock(m_impl->lock);
	return m_impl->ownerBound && SameQueueThread(m_impl->owner, currentThread);
}

bool NativeW3DOwnerQueue::IsOwnerAccepting() const
{
	if (m_impl == 0 || !m_impl->lock.IsInitialized())
	{
		return false;
	}
	const QueueThreadId currentThread = CurrentQueueThreadId();
	ScopedQueueLock lock(m_impl->lock);
	return m_impl->ownerBound && SameQueueThread(m_impl->owner, currentThread) &&
		m_impl->accepting;
}
#endif

bool NativeW3DOwnerQueue::IsBound() const
{
	if (m_impl == 0 || !m_impl->lock.IsInitialized())
	{
		return false;
	}
	ScopedQueueLock lock(m_impl->lock);
	return m_impl->ownerBound;
}

bool NativeW3DOwnerQueue::IsAccepting() const
{
	if (m_impl == 0 || !m_impl->lock.IsInitialized())
	{
		return false;
	}
	ScopedQueueLock lock(m_impl->lock);
	return m_impl->ownerBound && m_impl->accepting;
}

unsigned int NativeW3DOwnerQueue::Capacity() const
{
	return m_impl == 0 ? 0 : m_impl->capacity;
}

unsigned int NativeW3DOwnerQueue::Size() const
{
	if (m_impl == 0 || !m_impl->lock.IsInitialized())
	{
		return 0;
	}
	ScopedQueueLock lock(m_impl->lock);
	return m_impl->count + m_impl->fallbackCount;
}
}
}
