#include "Renderer/NativeW3DOwnerQueue.h"

#include <cstdio>
#include <cstdlib>
#include <new>
#include <windows.h>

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

struct TokenStats
{
	TokenStats() : callbackCount(0), releaseCount(0) {}

	int callbackCount;
	int releaseCount;
};

void Increment(void *context)
{
	TokenStats *stats = static_cast<TokenStats *>(context);
	++stats->callbackCount;
}

void ReleaseStats(void *context)
{
	TokenStats *stats = static_cast<TokenStats *>(context);
	++stats->releaseCount;
}

void ThrowingCommand(void *context)
{
	TokenStats *stats = static_cast<TokenStats *>(context);
	++stats->callbackCount;
	throw 1;
}

void ThrowingRelease(void *context)
{
	TokenStats *stats = static_cast<TokenStats *>(context);
	++stats->releaseCount;
	throw 1;
}

struct WrongOwnerDrain
{
	rts::render::NativeW3DOwnerQueue *queue;
	rts::render::RenderResult bindResult;
	rts::render::RenderResult closeResult;
	rts::render::RenderResult result;
	unsigned int drained;
	bool ownerThread;
	bool ownerAccepting;
	bool independentQueue;
};

DWORD WINAPI DrainFromWrongOwner(void *parameter)
{
	WrongOwnerDrain *test = static_cast<WrongOwnerDrain *>(parameter);
	test->bindResult = test->queue->BindOwner();
	test->closeResult = test->queue->Close();
	test->ownerThread = test->queue->IsOwnerThread();
	test->ownerAccepting = test->queue->IsOwnerAccepting();
	// Alternate two queues on one warmed thread, including a local close.
	rts::render::NativeW3DOwnerQueue other(1);
	test->independentQueue = other.BindOwner() == rts::render::RENDER_RESULT_OK &&
		other.IsOwnerThread() && other.IsOwnerAccepting() &&
		!test->queue->IsOwnerThread() && !test->queue->IsOwnerAccepting() &&
		other.Close() == rts::render::RENDER_RESULT_OK &&
		other.IsOwnerThread() && !other.IsOwnerAccepting() &&
		!test->queue->IsOwnerThread() && !test->queue->IsOwnerAccepting();
	test->drained = 0;
	test->result = test->queue->Drain(0, &test->drained);
	return 0;
}
}

#if defined(_M_X64) && defined(NDEBUG)
#include "Lib/NativePerformanceWin.h"
#include "Renderer/ThreadedRenderDevice.h"
#include <cstring>
#include <initializer_list>

static int CheckTitleOptions()
{
	using namespace rts::performance;
	// This executable is not a title. Before opt-in it sees exactly the
	// ordinary tool/library settings, even in Release.
	if (UseNativeDefaults()) return 1;
	for (const char *name : {"RTS_ZH_OPTIMIZATIONS", "RTS_READY_INLINE",
		"RTS_UPLOAD_STREAM", "RTS_QUEUE_FAST_STATE", "RTS_OWNER_VIEW"})
		if (_putenv_s(name, "")) return 2;
	if (Option("RTS_READY_INLINE") || Enabled("RTS_READY_INLINE")) return 3;
	rts::render::ThreadedRenderOptions before;
	if (before.uploadStream || before.fastState || before.ownerView) return 4;
	for (const char *off : {"10", "0", "false"})
	{
		if (_putenv_s("RTS_ZH_OPTIMIZATIONS", off)) return 5;
		SelectZeroHourDefaults();
		if (UseNativeDefaults()) return 6;
	}
	if (_putenv_s("RTS_ZH_OPTIMIZATIONS", "")) return 7;
	SelectZeroHourDefaults();
	if (!UseNativeDefaults() || !IsOne(Option("RTS_READY_INLINE")) ||
		!Enabled(L"RTS_READY_INLINE") || !Enabled("RTS_READY_INLINE")) return 8;
	// The linked library must see the same selection. A feature's explicit
	// value still wins. No process option has been created by title startup.
	if (!rts::render::NativeW3DOwnerQueue::InlineReadyEnabled() ||
		std::getenv("RTS_READY_INLINE") || _putenv_s("RTS_QUEUE_FAST_STATE", "10") ||
		_putenv_s("RTS_OWNER_VIEW", "0")) return 9;
	rts::render::ThreadedRenderOptions chosen;
	if (!chosen.uploadStream || chosen.fastState || chosen.ownerView ||
		Enabled("RTS_OWNER_VIEW") || Enabled(L"RTS_QUEUE_FAST_STATE")) return 10;
	if (_putenv_s("RTS_UPLOAD_STREAM", "1") || _putenv_s("RTS_ZH_OPTIMIZATIONS", "0")) return 11;
	SelectZeroHourDefaults();
	rts::render::ThreadedRenderOptions explicitOptions;
	return !UseNativeDefaults() && explicitOptions.uploadStream && Enabled("RTS_UPLOAD_STREAM") &&
		!explicitOptions.ownerView ? 0 : 12;
}
#endif

int main(int argc, char **argv)
{
#if defined(_M_X64) && defined(NDEBUG)
	if (argc == 2 && !std::strcmp(argv[1], "--zero-hour-options")) return CheckTitleOptions();
#else
	(void)argc;
	(void)argv;
#endif
	int result = 0;
#ifdef _WIN64
	const char *flag = std::getenv("RTS_READY_INLINE");
	result |= Check(rts::render::NativeW3DOwnerQueue::InlineReadyEnabled() ==
		(flag && flag[0] == '1' && !flag[1]), "owner proof mode matches the requested process setting");
#endif
	rts::render::NativeW3DOwnerQueue unavailableQueue(0);
	result |= Check(unavailableQueue.BindOwner() ==
		rts::render::RENDER_RESULT_OUT_OF_MEMORY &&
		!unavailableQueue.IsOwnerThread() && !unavailableQueue.IsOwnerAccepting(),
		"failed owner bind leaves affinity and admission unset");
	rts::render::NativeW3DOwnerQueue queue(2);
	TokenStats stats;
	rts::render::NativeW3DOwnerToken *token =
		rts::render::NativeW3DOwnerToken::Create(&stats, ReleaseStats);
	result |= Check(token != 0,
		"owner token can be allocated");
	if (token == 0)
	{
		return result == 0 ? 1 : result;
	}

	result |= Check(queue.Capacity() == 2,
		"owner queue preserves its fixed capacity");
	result |= Check(!queue.IsBound() && !queue.IsOwnerThread(),
		"owner queue starts without an owner");
	result |= Check(!queue.IsOwnerAccepting(),
		"unbound queue has no owner admission");
	result |= Check(queue.Enqueue(Increment, 0) ==
		rts::render::RENDER_RESULT_INVALID_ARGUMENT,
		"owner queue rejects a missing opaque token");
	result |= Check(queue.Enqueue(Increment, token) ==
		rts::render::RENDER_RESULT_INVALID_ARGUMENT,
		"owner queue rejects producers before owner binding");
	result |= Check(queue.BindOwner() == rts::render::RENDER_RESULT_OK,
		"owner queue binds the current thread");
	result |= Check(queue.BindOwner() == rts::render::RENDER_RESULT_OK,
		"owner binding is idempotent on the owner thread");
	result |= Check(queue.IsBound() && queue.IsOwnerThread(),
		"owner queue reports its bound owner");
#ifdef _WIN64
	// Exercise both queries on the same warmed thread across queues. Binding
	// and closing a second queue must not grant or revoke the first one's work.
	rts::render::NativeW3DOwnerQueue peer(1);
	result |= Check(!peer.IsOwnerThread() && !peer.IsOwnerAccepting() &&
		queue.IsOwnerAccepting() && peer.BindOwner() == rts::render::RENDER_RESULT_OK &&
		peer.IsOwnerAccepting() && peer.IsOwnerThread() &&
		peer.Close() == rts::render::RENDER_RESULT_OK &&
		queue.IsOwnerAccepting() && !peer.IsOwnerAccepting() &&
		peer.IsOwnerThread() && queue.IsOwnerThread() && queue.IsOwnerAccepting(),
		"warmed owner queries recheck each live queue and its admission bit");
	// Alternating open, closed and never-bound queues at the exact same
	// address must not inherit a previous owner's successful comparison.
	using Queue = rts::render::NativeW3DOwnerQueue;
	alignas(Queue) unsigned char storage[sizeof(Queue)];
	for (unsigned int pass = 0; pass != 4; ++pass)
	{
		Queue *rebuilt = new (storage) Queue(1);
		result |= Check(!rebuilt->IsOwnerAccepting() && !rebuilt->IsOwnerThread() &&
			rebuilt->BindOwner() == rts::render::RENDER_RESULT_OK &&
			rebuilt->IsOwnerThread() && rebuilt->IsOwnerAccepting(),
			"a reconstructed queue starts with an independent owner word");
		if (pass & 1U)
			result |= Check(rebuilt->Close() == rts::render::RENDER_RESULT_OK &&
				!rebuilt->IsOwnerAccepting() && rebuilt->IsOwnerThread() &&
				rebuilt->IsOwnerThread() && !rebuilt->IsOwnerAccepting(),
				"repeated closed-owner queries retain only drain authority");
		rebuilt->~Queue();
	}
#endif

	result |= Check(queue.Enqueue(Increment, token) ==
		rts::render::RENDER_RESULT_OK,
		"owner queue accepts a command after binding");
	result |= Check(queue.Enqueue(Increment, token) ==
		rts::render::RENDER_RESULT_OK,
		"owner queue accepts commands up to capacity");
	result |= Check(queue.Enqueue(Increment, token) ==
		rts::render::RENDER_RESULT_OUT_OF_MEMORY,
		"owner queue rejects commands beyond capacity");
	result |= Check(queue.Size() == 2,
		"owner queue reports the number of pending commands");
	result |= Check(queue.IsOwnerAccepting(),
		"pending cleanup does not close owner admission");

	WrongOwnerDrain wrongOwner;
	wrongOwner.queue = &queue;
	wrongOwner.bindResult = rts::render::RENDER_RESULT_OK;
	wrongOwner.closeResult = rts::render::RENDER_RESULT_OK;
	wrongOwner.result = rts::render::RENDER_RESULT_OK;
	wrongOwner.drained = 0;
	wrongOwner.ownerThread = true;
	wrongOwner.ownerAccepting = true;
	HANDLE thread = CreateThread(0, 0, DrainFromWrongOwner, &wrongOwner, 0, 0);
	result |= Check(thread != 0,
		"wrong-owner test thread starts");
	if (thread != 0)
	{
		WaitForSingleObject(thread, INFINITE);
		CloseHandle(thread);
		result |= Check(wrongOwner.bindResult ==
			rts::render::RENDER_RESULT_INVALID_ARGUMENT,
			"wrong owner cannot replace the bound owner");
		result |= Check(wrongOwner.result ==
			rts::render::RENDER_RESULT_INVALID_ARGUMENT,
			"wrong owner cannot drain the queue");
		result |= Check(wrongOwner.drained == 0,
			"wrong-owner rejection leaves commands pending");
		result |= Check(!wrongOwner.ownerThread && !wrongOwner.ownerAccepting,
			"foreign thread has neither affinity nor admission with pending cleanup");
		result |= Check(wrongOwner.independentQueue && queue.IsOwnerAccepting(),
			"a thread's live admission is independent for each queue");
		result |= Check(wrongOwner.closeResult ==
			rts::render::RENDER_RESULT_INVALID_ARGUMENT && queue.IsOwnerAccepting(),
			"wrong-owner close preserves the true owner's admission");
	}

	unsigned int drained = 0;
	result |= Check(queue.Drain(1, &drained) == rts::render::RENDER_RESULT_OK &&
		drained == 1 && stats.callbackCount == 1 && stats.releaseCount == 0,
		"owner drains a bounded number of commands");
	result |= Check(queue.Size() == 1,
		"bounded drain leaves the remaining command queued");
	result |= Check(queue.Drain(0, &drained) == rts::render::RENDER_RESULT_OK &&
		drained == 1 && stats.callbackCount == 2 && stats.releaseCount == 0,
		"owner drains the remaining commands");
	result |= Check(queue.Size() == 0,
		"owner drain empties the queue");
	result |= Check(queue.Drain(0, &drained) == rts::render::RENDER_RESULT_OK &&
		drained == 0 && stats.callbackCount == 2,
		"repeated empty drains are deterministic and harmless");
	result |= Check(queue.Enqueue(Increment, token) ==
		rts::render::RENDER_RESULT_OK,
		"owner queue can be reused after a complete drain");
	result |= Check(queue.Drain(0, &drained) == rts::render::RENDER_RESULT_OK &&
		drained == 1 && stats.callbackCount == 3 && stats.releaseCount == 0,
		"reused owner queue drains a later command");
	result |= Check(queue.Enqueue(Increment, token) ==
		rts::render::RENDER_RESULT_OK,
		"owner queue retains a separate command for the close boundary");
	result |= Check(queue.Close() == rts::render::RENDER_RESULT_OK &&
		queue.IsOwnerThread() && !queue.IsOwnerAccepting() && queue.Size() == 1,
		"close preserves cleanup ownership and pending work while rejecting admission");
	result |= Check(queue.BindOwner() == rts::render::RENDER_RESULT_OK &&
		queue.IsOwnerThread() && !queue.IsOwnerAccepting(),
		"idempotent binding preserves the closed admission state");
	result |= Check(queue.Enqueue(Increment, token) ==
		rts::render::RENDER_RESULT_INVALID_ARGUMENT,
		"closed queue rejects new work without discarding accepted cleanup");
	result |= Check(queue.Drain(0, &drained) == rts::render::RENDER_RESULT_OK &&
		drained == 1 && stats.callbackCount == 4 && stats.releaseCount == 0,
		"closed owner queue drains its previously accepted command");

	// The caller may release its reference immediately after enqueue.  The
	// queue's reference keeps the opaque context alive until execution.
	token->Release();
	result |= Check(stats.releaseCount == 1,
		"final caller release runs the context release callback exactly once");

	TokenStats exceptionStats;
	{
		rts::render::NativeW3DOwnerQueue exceptionQueue(1);
		result |= Check(exceptionQueue.BindOwner() == rts::render::RENDER_RESULT_OK,
			"exception queue binds its owner");
		rts::render::NativeW3DOwnerToken *exceptionToken =
			rts::render::NativeW3DOwnerToken::Create(&exceptionStats,
				ReleaseStats);
		result |= Check(exceptionToken != 0,
			"exception command token can be allocated");
		if (exceptionToken != 0)
		{
			result |= Check(exceptionQueue.Enqueue(ThrowingCommand,
				exceptionToken) == rts::render::RENDER_RESULT_OK,
				"exception command can be queued");
			exceptionToken->Release();
			unsigned int exceptionDrained = 0;
			result |= Check(exceptionQueue.Drain(0, &exceptionDrained) ==
				rts::render::RENDER_RESULT_FAILED && exceptionDrained == 1 &&
				exceptionStats.callbackCount == 1 &&
				exceptionStats.releaseCount == 1,
				"callback exceptions still release the queue token");
		}
	}

	TokenStats discardedStats;
	{
		rts::render::NativeW3DOwnerQueue discardedQueue(1);
		result |= Check(discardedQueue.BindOwner() == rts::render::RENDER_RESULT_OK,
			"discard queue binds its owner");
		rts::render::NativeW3DOwnerToken *discardedToken =
			rts::render::NativeW3DOwnerToken::Create(&discardedStats,
				ReleaseStats);
		result |= Check(discardedToken != 0,
			"discard token can be allocated");
		if (discardedToken != 0)
		{
			result |= Check(discardedQueue.Enqueue(Increment,
				discardedToken) == rts::render::RENDER_RESULT_OK,
				"discard command can be queued");
			discardedToken->Release();
		}
	}
	result |= Check(discardedStats.callbackCount == 0 &&
		discardedStats.releaseCount == 1,
		"discarding pending entries releases but never executes their tokens");

	TokenStats explicitReferenceStats;
	rts::render::NativeW3DOwnerToken *explicitToken =
		rts::render::NativeW3DOwnerToken::Create(&explicitReferenceStats,
			ThrowingRelease);
	result |= Check(explicitToken != 0,
		"explicit reference token can be allocated");
	if (explicitToken != 0)
	{
		explicitToken->AddRef();
		explicitToken->Release();
		result |= Check(explicitReferenceStats.releaseCount == 0,
			"an additional token reference defers release");
		explicitToken->Release();
		result |= Check(explicitReferenceStats.releaseCount == 1,
			"last token reference invokes release even when it throws");
	}

	return result;
}
