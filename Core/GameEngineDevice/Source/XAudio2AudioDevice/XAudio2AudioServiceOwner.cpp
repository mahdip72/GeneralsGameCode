#include "XAudio2AudioDevice/XAudio2AudioServiceOwner.h"
#include "XAudio2AudioDevice/XAudio2OwnerWake.h"
#include "XAudio2AudioDevice/XAudio2PcmVoice.h"
#if defined(_WIN64)
#include "Lib/FrameTimingDiagnostics.h"
#endif

#include <objbase.h>
#include "Lib/NativePerformanceWin.h"

#if defined(RTS_XAUDIO2_HAS_JOB_OWNERSHIP)
#include "Lib/JobSystem.h"
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <limits>
#include <thread>

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#define RTS_XAUDIO_VOICE_STREAM_IMPL
#include <cstdio>
#include <new>
#endif

namespace
{
using Clock = std::chrono::steady_clock;
constexpr std::size_t COMPLETIONS_PER_VOICE = 32;
constexpr std::size_t MAX_CHUNK_BYTES = 48000 * 4;
constexpr std::size_t COMMANDS_PER_PASS = 64;

bool enabled(const char *name) noexcept
{
	char value[2] = {};
	return GetEnvironmentVariableA(name, value, sizeof(value)) == 1 && value[0] == '1';
}

enum class Operation
{
	OPEN, SHUTDOWN, RELEASE, CREATE, DESTROY, RESET, SUBMIT,
	VOLUME, FREQUENCY, SPATIAL, PAUSE, RESUME, STOP, SERVICE, SERVICE_ALL, FENCE
};

#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
LONGLONG startTick() noexcept
{
	LARGE_INTEGER tick {};
	QueryPerformanceCounter(&tick);
	return tick.QuadPart;
}

// The producer owns the stack record until enqueue. The worker writes its
// stamps between pop and the reply release. Only the producer reads the
// completed record, after acquiring that reply, including the private path.
struct StartTiming
{
	std::uint64_t request;
	DWORD producer, owner;
	std::size_t backlog;
	LONGLONG begin, queued, dequeued, createBegin, createEnd, published, resumed;
	int parked; // -1 uses a private reply lacking the Parked transition.
	bool created, appended;
};

struct StartTimings
{
	static std::unique_ptr<StartTimings> create() noexcept
	{
		if (!enabled("RTS_VOICE_START_TIMING")) return {};
		char directory[MAX_PATH];
		const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", directory, MAX_PATH);
		LARGE_INTEGER hz;
		if (!length || length >= MAX_PATH || !QueryPerformanceFrequency(&hz) || hz.QuadPart <= 0) return {};
		std::unique_ptr<StartTimings> result(new (std::nothrow) StartTimings);
		if (result) result->frequency = hz.QuadPart;
		return result;
	}

	void record(StartTiming &timing, bool created, bool appended) noexcept
	{
		timing.resumed = startTick();
		if (timing.resumed - timing.begin < (frequency + 999) / 1000) return;
		timing.created = created;
		timing.appended = appended;
		// Contending producers reserve distinct slots. No reader until
		// service teardown after the producers have returned.
		const auto slot = slow.fetch_add(1, std::memory_order_relaxed);
		if (slot < rows.size()) rows[slot] = timing;
	}

	void write(const char *directory, unsigned sequence) const noexcept
	{
		char path[MAX_PATH];
		const int length = std::snprintf(path, sizeof(path), "%s\\voice-start-%lu-%u.csv",
			directory, GetCurrentProcessId(), sequence);
		if (length <= 0 || length >= static_cast<int>(sizeof(path))) return;
		auto *out = std::fopen(path, "wx");
		if (!out) return;
		const auto total = slow.load(std::memory_order_relaxed);
		const auto retained = (std::min)(total, rows.size());
		std::fprintf(out, "# schema=voice-start.v1,qpc_frequency=%lld,threshold_us=1000,capacity=%zu\n"
			"request,producer_tid,owner_tid,backlog,begin_qpc,queued_qpc,dequeued_qpc,create_begin_qpc,"
			"create_end_qpc,published_qpc,resumed_qpc,parked,created,appended\n", frequency, rows.size());
		for (std::size_t i = 0; i < retained; ++i) {
			const auto &row = rows[i];
			std::fprintf(out, "%llu,%lu,%lu,%zu,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%d,%d,%d\n",
				row.request, row.producer, row.owner, row.backlog, row.begin, row.queued, row.dequeued,
				row.createBegin, row.createEnd, row.published, row.resumed, row.parked, row.created, row.appended);
		}
		std::fprintf(out, "# end,slow=%zu,retained=%zu,dropped=%zu\n", total, retained, total - retained);
		std::fclose(out);
	}

	LONGLONG frequency;
	std::array<StartTiming, 256> rows;
	std::atomic<std::size_t> slow { 0 };
};
#endif

struct SampleStart
{
	std::uint64_t generation;
	float pitch;
	bool appended = false;
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
	StartTiming *timing = nullptr;
#endif
};

#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
bool hasHandoffCapacity() noexcept
{
	DWORD_PTR mask = 0, system = 0;
	if (!GetProcessAffinityMask(GetCurrentProcess(), &mask, &system)) return false;
	// Leave scheduling headroom for the game, renderer and mixer. An
	// unknown affinity or a narrow CPU set keeps the ordinary pause only.
	for (unsigned i = 0; i != 3 && mask; ++i) mask &= mask - 1;
	return mask != 0;
}
#endif

bool useLatchedWake(const char *option) noexcept
{
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
	// The wake primitive is process-wide and selected at first attachment.
	return rts::performance::UseNativeDefaults() && enabled(option)
		&& rts::performance::Enabled("RTS_AUDIO_FAST_QUEUE")
		&& rts::performance::Enabled("RTS_VOICE_TRANSACTION")
		&& !enabled("RTS_AUDIO_POOL") && !enabled("RTS_VOICE_FENCE") && hasHandoffCapacity();
#else
	(void)option;
	return false;
#endif
}

struct Reply
{
	std::atomic<bool> ready { false };
#if defined(_WIN64)
	std::atomic<bool> claimed { false };
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
	bool streamlined = false;
	SampleStart *start = nullptr;
	StartTiming *timing() const noexcept { return start ? start->timing : nullptr; }
#endif
#endif
	HANDLE wake = nullptr;
	HANDLE done = nullptr;
	bool result = false;
	XAudio2PcmVoiceHandle handle;
};

struct Command
{
	Operation operation = Operation::FENCE;
	XAudio2PcmVoiceHandle handle;
	std::uint64_t generation = 0;
	float value = 0;
	XAudio2SpatializationPose listener;
	XAudio2SpatializationPose emitter;
	AudioPcmChunk pcm;
	Reply *reply = nullptr; // A lifecycle fence retains its stack reply until ready.
#if defined(_WIN64)
	XAudio2AudioService::VoiceRetirements *retirements = nullptr;
#endif
};

struct VoiceStatus
{
	// Fields used together on the owner's steady poll stay ahead of the
	// producer counters and the larger, much colder completion mailbox.
	XAudio2PcmVoiceHandle handle;
	bool open = false;
	bool failed = false;
	bool forcedFailure = false;
	bool volumeSupported = true;
	bool destroyPending = false;
	bool drained = true;
	bool accepting = true;
	bool armed = false;
	bool checkCompletionSpace = false; // Owner-only hint. Consumers can only free slots.
	HRESULT error = S_OK;
	std::int64_t sample = -1;
	std::size_t nativeBuffers = 0;
	std::size_t nativeBytes = 0;
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
	std::size_t slotEnd = XAudio2PcmVoice::SLOT_COUNT; // Owner-only upper bound, per generation.
#endif
	std::uint64_t requestedGeneration = 0;
	float maxFrequencyRatio = 2.0f;
	std::size_t queuedBuffers = 0;
	std::size_t queuedBytes = 0;
	std::size_t executingBuffers = 0;
	std::size_t executingBytes = 0;
	std::size_t pendingResets = 0;
	std::array<XAudio2AudioCompletion, COMPLETIONS_PER_VOICE> completions;
	std::size_t completionRead = 0;
	std::size_t completionCount = 0;

	std::size_t buffers() const noexcept { return nativeBuffers + queuedBuffers + executingBuffers; }
	std::size_t bytes() const noexcept { return nativeBytes + queuedBytes + executingBytes; }
};

bool isPoseFinite(const XAudio2SpatializationPose &pose) noexcept
{
	for (float value : pose.position) if (!std::isfinite(value)) return false;
	for (float value : pose.front) if (!std::isfinite(value)) return false;
	for (float value : pose.top) if (!std::isfinite(value)) return false;
	return true;
}

bool validChunk(const AudioPcmChunk &chunk) noexcept
{
	return chunk.sampleRate == 48000 && chunk.channels == 2
		&& chunk.format == AudioPcmFormat::SIGNED_16_INTERLEAVED_LITTLE_ENDIAN
		&& chunk.frameCount != 0 && chunk.frameCount <= 48000 && chunk.startSample >= 0
		&& chunk.startSample <= (std::numeric_limits<std::int64_t>::max)() - chunk.frameCount
		&& chunk.byteSize() == static_cast<std::size_t>(chunk.frameCount) * 4;
}

bool isCoalescible(Operation operation) noexcept
{
	return operation == Operation::VOLUME || operation == Operation::SPATIAL
		|| operation == Operation::FREQUENCY || operation == Operation::SERVICE_ALL;
}

class ProcessAudioOwner
{
public:
	static ProcessAudioOwner &instance()
	{
#if defined(RTS_XAUDIO2_HAS_JOB_OWNERSHIP)
		// Construct the registry first so it outlives this owner's exit join.
		(void)rts::JobSystem::instance();
#endif
		static ProcessAudioOwner owner;
		return owner;
	}
	~ProcessAudioOwner();
	bool attach(const std::shared_ptr<XAudio2AudioOwnerState> &state) noexcept;
	void detach(const std::shared_ptr<XAudio2AudioOwnerState> &state) noexcept;
	bool wake() noexcept { return m_wake.signal(); }
	HANDLE wakeEvent() const noexcept { return m_wake.event(); }

private:
	void run() noexcept;
	std::mutex m_registryMutex;
	XAudio2OwnerWake m_wake { enabled("RTS_VOICE_FENCE"), useLatchedWake("RTS_VOICE_BURST"),
		useLatchedWake("RTS_VOICE_LATCH") };
	std::array<std::shared_ptr<XAudio2AudioOwnerState>, XAudio2AudioServiceOwner::MAX_SERVICES> m_services;
	std::thread m_thread;
};
}

// Only the service owner accesses native/pendingBackend. The short mailbox
// mutex protects fixed POD status and moved commands, never a native call.
struct XAudio2AudioOwnerState
{
	explicit XAudio2AudioOwnerState(std::unique_ptr<IXAudio2AudioEngineBackend> backend) :
		pendingBackend(std::move(backend)) {}
	~XAudio2AudioOwnerState() { if (voiceEvent) CloseHandle(voiceEvent); }

	std::mutex mutex;
	std::condition_variable progress;
	const bool fastQueue = rts::performance::Enabled("RTS_AUDIO_FAST_QUEUE");
	const bool fastUpdate = rts::performance::Enabled("RTS_AUDIO_UPDATE");
#if defined(_WIN64)
	const bool packAudio = rts::performance::Enabled("RTS_AUDIO_PACK");
#else
	static constexpr bool packAudio = false;
#endif
	HANDLE voiceEvent = enabled("RTS_VOICE_FENCE") ? CreateEventW(nullptr, FALSE, FALSE, nullptr) : nullptr;
#if defined(_WIN64)
	// XAudio2 already pools same-format allocations. Keep actual native
	// create/destroy and the owner's callback barrier for each generation.
	const bool shortVoiceReplies = fastQueue && !voiceEvent && enabled("RTS_AUDIO_POOL");
	const bool batchSounds = rts::performance::Enabled("RTS_SOUND_BATCH");
	const bool streamSounds = rts::performance::Enabled("RTS_AUDIO_STREAM");
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
	// The reusable reply and startup transaction require native title
	// selection even if a tool inherits explicit per-feature overrides.
	const bool streamVoices = fastQueue && !voiceEvent && !shortVoiceReplies &&
		rts::performance::UseNativeDefaults() && rts::performance::Enabled("RTS_VOICE_STREAM");
	const bool transactions = fastQueue && !voiceEvent && !shortVoiceReplies &&
		rts::performance::UseNativeDefaults() && rts::performance::Enabled("RTS_VOICE_TRANSACTION");
	const bool extendReply = transactions && hasHandoffCapacity();
	const std::unique_ptr<StartTimings> startTimings = transactions ? StartTimings::create() : nullptr;
	const bool sparsePoll = packAudio && rts::performance::UseNativeDefaults() && enabled("RTS_VOICE_POLL");
	const bool groupPoses = fastQueue && streamSounds && rts::performance::UseNativeDefaults()
		&& enabled("RTS_AUDIO_POSES") && rts::performance::Enabled("RTS_AUDIO_ADMISSION");
	// Exclusive to the producer that owns voiceSignal through its release to Idle.
	unsigned transactionCooldown = 0;
	// Only the process worker arms or spends this post-pump opportunity.
	bool followup = false;
	unsigned handoffCooldown = 0;
	std::atomic<std::uint64_t> transactionNanos { 0 }, transactionParks { 0 }, transactionExtensions { 0 };
	// One waiter at a time borrows the service-owned signal. Only the
	// producer that reserved the slot can release it for the next fence.
	enum class Signal : unsigned int { Idle, Pending, Parked, Ready };
	std::atomic<Signal> voiceSignal { Signal::Idle };
	std::atomic<std::uint64_t> streamNanos { 0 }, streamParks { 0 };
	// Monotone for this service lifetime, even through shutdown/reopen.
	std::atomic<bool> possibleFailure { false };
#endif
#endif
	bool eventClaimed = false; // Protected by mutex, like queue admission.
	std::array<Command, XAudio2AudioServiceOwner::MAX_COMMANDS> commands;
	std::array<VoiceStatus, XAudio2AudioServiceOwner::MAX_VOICES> voices;
	std::size_t read = 0;
	std::size_t count = 0;
	std::size_t queuedPcmBytes = 0;
	std::size_t executingPcmBytes = 0;
	std::size_t nativePcmBytes = 0;
	std::size_t voiceEnd = 0; // One past the highest occupied slot, including any holes below it.
	bool registered = false;
	bool admission = false;
	bool failureObserved = false;
	XAudio2AudioServiceState publishedState = XAudio2AudioServiceState::CLOSED;
	HRESULT error = S_OK;
	HRESULT startupError = S_OK;
	HRESULT commandError = S_OK;
	XAudio2AudioOwnerMetrics metrics;
	std::unique_ptr<IXAudio2AudioEngineBackend> pendingBackend;
	std::unique_ptr<XAudio2AudioService> native;

	VoiceStatus *find(XAudio2PcmVoiceHandle handle) noexcept
	{
		return handle.isValid() && handle.index < voices.size()
			&& voices[handle.index].handle == handle ? &voices[handle.index] : nullptr;
	}

	std::size_t bytes() const noexcept
	{
		// Cancelled commands may outlive their old voice record in the FIFO.
		// Account for their storage globally until the owner consumes them.
		std::size_t total = queuedPcmBytes + executingPcmBytes;
		if (fastQueue) return total + nativePcmBytes;
		for (const VoiceStatus &voice : voices) total += voice.nativeBytes;
		return total;
	}

	std::size_t scanEnd() const noexcept { return fastQueue ? voiceEnd : voices.size(); }

	void clearVoice(VoiceStatus &voice) noexcept
	{
		if (fastQueue) nativePcmBytes -= voice.nativeBytes;
		voice = {};
		if (fastQueue) {
			while (voiceEnd && !voices[voiceEnd - 1].handle.isValid()) --voiceEnd;
		}
	}

	bool available(const VoiceStatus &voice, std::size_t submissions) const noexcept
	{
		return admission && !voice.failed && !voice.destroyPending && voice.open
			&& submissions <= XAudio2PcmVoice::SLOT_COUNT - (std::min)(XAudio2PcmVoice::SLOT_COUNT, voice.buffers())
			&& submissions <= COMPLETIONS_PER_VOICE - (std::min)(COMPLETIONS_PER_VOICE,
				voice.completionCount + voice.buffers());
	}

	void publishSlot(bool wakeAfterUnlock = false) noexcept
	{
		++count;
		metrics.peakQueuedCommands = (std::max)(metrics.peakQueuedCommands, count);
		// An existing backlog already guarantees another pass.
		if (count == 1 && !wakeAfterUnlock) {
			const bool notified = ProcessAudioOwner::instance().wake();
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
			if (metrics.burstEnabled || metrics.latchOnly) {
				++metrics.burstPosts;
				if (notified) ++metrics.burstNotifications;
			}
#else
			(void)notified;
#endif
		}
	}

	void insert(Command &&command) noexcept
	{
		const bool wakeAfterUnlock = command.reply && command.reply->wake;
		commands[(read + count) % commands.size()] = std::move(command);
		publishSlot(wakeAfterUnlock);
	}

	bool acceptsControl(const VoiceStatus &voice) const noexcept
	{
		return voice.open && !voice.destroyPending && admission && !voice.failed;
	}

	// Under the mailbox lock, after handle/capability validation. Repeated
	// gains across PCM still need a real backend call (it can fail). Write
	// just the scalar fields in the empty ring slot cleared by pop().
	bool insertVolume(const VoiceStatus &voice, float gain) noexcept
	{
		if (!registered || !acceptsControl(voice)) return false;
		if (count) {
			Command &tail = commands[(read + count - 1) % commands.size()];
			if (!tail.reply && tail.operation == Operation::VOLUME && tail.handle == voice.handle) {
				tail.value = gain;
				++metrics.coalescedControls;
				return true;
			}
		}
		Command &slot = commands[(read + count) % commands.size()];
		slot.operation = Operation::VOLUME;
		slot.handle = voice.handle;
		slot.value = gain;
		publishSlot();
		return true;
	}

	void reserveReset(VoiceStatus &voice, std::uint64_t generation) noexcept
	{
		voice.requestedGeneration = generation;
		++voice.pendingResets;
		// pendingResets hides the old clock immediately. In combined
		// mode only the owner writes sample, before retiring this reset.
		if (!fastUpdate) voice.sample = -1;
	}

	bool post(Command &&command) noexcept
	{
		std::unique_lock<std::mutex> lock(mutex);
		if (!registered) return false;
		if (count == commands.size()) {
			const auto began = Clock::now();
			++metrics.queueWaits;
			progress.wait(lock, [this]() { return count < commands.size() || !registered; });
			metrics.queueWaitNanoseconds += std::chrono::duration_cast<std::chrono::nanoseconds>(
				Clock::now() - began).count();
			if (!registered) return false;
		}
		const bool voiceOperation = command.handle.isValid();
		VoiceStatus *voice = voiceOperation ? find(command.handle) : nullptr;
		if (voiceOperation && (!voice || (command.operation == Operation::DESTROY
			? !voice->open || voice->destroyPending : !acceptsControl(*voice)))) return false;
		if (command.operation == Operation::CREATE && !admission) return false;
		if (command.operation == Operation::VOLUME && (voice == nullptr || !voice->volumeSupported)) return false;
		if (command.operation == Operation::SHUTDOWN || command.operation == Operation::RELEASE) {
			admission = false;
		}
		if (command.operation == Operation::RESET) reserveReset(*voice, command.generation);
		if (command.operation == Operation::DESTROY) voice->destroyPending = true;
		// Coalesce only adjacent replaceable controls. Never cross PCM, reset,
		// pause, service or lifetime barriers; the newest value retains FIFO order.
		if (count != 0 && command.reply == nullptr && isCoalescible(command.operation)) {
			Command &tail = commands[(read + count - 1) % commands.size()];
			if (tail.reply == nullptr && tail.operation == command.operation && tail.handle == command.handle) {
				tail = std::move(command);
				++metrics.coalescedControls;
				return true;
			}
		}
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
		// Admission is serialized. A second concurrent caller retains its
		// private stack reply, including while an earlier result is unread.
		if (command.reply && command.reply->start) ++metrics.transactionRequests;
		if (command.reply && (streamVoices || command.reply->start) &&
			(command.operation == Operation::CREATE || command.operation == Operation::DESTROY) &&
			voiceSignal.load(std::memory_order_acquire) == Signal::Idle) {
			voiceSignal.store(Signal::Pending, std::memory_order_relaxed);
			command.reply->streamlined = true;
			++metrics.streamedVoiceReplies;
		}
		if (command.reply && command.reply->timing()) {
			auto &timing = *command.reply->timing();
			timing.request = metrics.transactionRequests;
			timing.backlog = count;
			timing.parked = command.reply->streamlined ? 0 : -1;
			timing.queued = startTick();
		}
#endif
		// One reusable event for the common single-producer case. Concurrent
		// callers keep their private replies and never compete for this wake.
		if (command.reply && voiceEvent && !eventClaimed
			&& (command.operation == Operation::CREATE || command.operation == Operation::DESTROY)) {
			if (HANDLE wake = ProcessAudioOwner::instance().wakeEvent()) {
				eventClaimed = true;
				command.reply->done = voiceEvent;
				if (!count) command.reply->wake = wake;
				++metrics.voiceEventWaits;
			}
		}
		if (command.reply && (fastQueue || command.reply->done)) ++metrics.fenceWaits;
		insert(std::move(command));
		return true;
	}

	bool fence(Command &&command, XAudio2PcmVoiceHandle *handle = nullptr, SampleStart *start = nullptr) noexcept
	{
		Reply reply;
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
		reply.start = start;
#else
		(void)start;
#endif
#if defined(_WIN64)
		const auto kind = command.operation;
#endif
		command.reply = &reply;
		if (!post(std::move(command))) return false;
		std::unique_lock<std::mutex> lock(mutex, std::defer_lock);
		if (!fastQueue && !reply.done) lock.lock();
		const auto began = Clock::now();
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
		if (reply.streamlined) {
			// Match the ordinary pause bound. The owner can finish before
			// the park transition; the failed CAS then acquires its result.
			for (unsigned int i = 0; i < 256 && voiceSignal.load(std::memory_order_acquire) != Signal::Ready; ++i)
				YieldProcessor();
			// Extend only an already claimed sample startup. Never wait
			// actively for the owner to wake, drain a backlog or join a
			// callback. A miss suppresses the next four extensions.
			bool extended = false;
			if (start && extendReply) {
				if (transactionCooldown) {
					--transactionCooldown;
				} else if (reply.claimed.load(std::memory_order_acquire)
					&& voiceSignal.load(std::memory_order_acquire) != Signal::Ready) {
					const auto deadline = began + std::chrono::microseconds(40);
					for (unsigned i = 0; i < 2048 && voiceSignal.load(std::memory_order_acquire) != Signal::Ready; ++i) {
						if (!(i & 15) && Clock::now() >= deadline) break;
						extended = true;
						YieldProcessor();
					}
					if (extended) transactionExtensions.fetch_add(1, std::memory_order_relaxed);
				}
			}
			Signal expected = Signal::Pending;
			if (voiceSignal.load(std::memory_order_acquire) != Signal::Ready &&
				voiceSignal.compare_exchange_strong(expected, Signal::Parked, std::memory_order_acq_rel)) {
				voiceSignal.wait(Signal::Parked, std::memory_order_acquire);
				streamParks.fetch_add(1, std::memory_order_relaxed);
				if (start) {
					if (start->timing) start->timing->parked = 1;
					transactionParks.fetch_add(1, std::memory_order_relaxed);
					if (extended) transactionCooldown = 4;
				}
			}
			// No rendezvous on the mailbox: the owner no longer refers
			// to this stack reply, even if notify_one is still returning.
			if (handle) *handle = reply.handle;
			voiceSignal.store(Signal::Idle, std::memory_order_release);
			const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - began).count();
			streamNanos.fetch_add(elapsed, std::memory_order_relaxed);
			if (start) transactionNanos.fetch_add(elapsed, std::memory_order_relaxed);
			return reply.result;
		}
#endif
		if (reply.done) {
			// Publish the wake after dropping the queue lock. Consume even an
			// early reply before reusing the auto-reset event. A timeout only
			// changes the wait primitive; it can never retire a live stack reply.
			const DWORD result = reply.wake
				? SignalObjectAndWait(reply.wake, reply.done, 1000, FALSE)
				: WaitForSingleObject(reply.done, 1000);
			if (result != WAIT_OBJECT_0) ProcessAudioOwner::instance().wake();
			reply.ready.wait(false, std::memory_order_acquire);
			lock.lock();
			if (result != WAIT_OBJECT_0) {
				CloseHandle(voiceEvent);
				voiceEvent = nullptr;
			}
			eventClaimed = false;
		} else if (fastQueue) {
			// Only the owner completing this exact command can release us.
			// Short handoffs avoid an OS sleep. Never spin on a stalled driver.
			for (unsigned int i = 0; i < 256 && !reply.ready.load(std::memory_order_acquire); ++i)
				YieldProcessor();
#if defined(_WIN64)
			// Only extend the producer's existing pause if the owner has
			// dequeued this lifecycle command. Count the initial pause toward
			// the same deadline. A slow driver or callback still parks us.
			bool extended = false, shortReply = false;
			if (shortVoiceReplies && reply.claimed.load(std::memory_order_acquire)
				&& !reply.ready.load(std::memory_order_acquire)) {
				const auto deadline = began + std::chrono::microseconds(20);
				for (unsigned int i = 0; i < 1024 && Clock::now() < deadline; ++i) {
					extended = true;
					YieldProcessor();
					if (reply.ready.load(std::memory_order_acquire)) {
						shortReply = true;
						break;
					}
				}
			}
#endif
			reply.ready.wait(false, std::memory_order_acquire);
			// The owner notifies under this mutex. Always rendezvous before the
			// stack reply dies, even if the atomic became ready before wait().
			lock.lock();
#if defined(_WIN64)
			if (extended) ++metrics.voiceReplyExtensions;
			if (shortReply) ++metrics.shortVoiceReplies;
#endif
		} else {
			++metrics.fenceWaits;
			progress.wait(lock, [&reply]() { return reply.ready.load(std::memory_order_relaxed); });
		}
		const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - began).count();
		metrics.fenceWaitNanoseconds += elapsed;
#if defined(_WIN64)
		// Streamlined voice replies returned above. Attribute the remaining
		// waits under the existing lock, using the same clock sample.
		switch (kind) {
		case Operation::OPEN: metrics.openCost.add(elapsed); break;
		case Operation::SHUTDOWN: metrics.shutdownCost.add(elapsed); break;
		case Operation::RELEASE: metrics.releaseCost.add(elapsed); break;
		case Operation::FENCE: metrics.syncCost.add(elapsed); break;
		case Operation::CREATE: metrics.privateCreateCost.add(elapsed); break;
		case Operation::DESTROY: metrics.privateDestroyCost.add(elapsed); break;
		default: break;
		}
#endif
		if (handle != nullptr) *handle = reply.handle;
		return reply.result;
	}

	bool pop(Command &command) noexcept
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (count == 0) return false;
		command = std::move(commands[read]);
		commands[read] = {};
		read = (read + 1) % commands.size();
		--count;
		++metrics.commands;
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
		if (command.reply && command.reply->timing()) {
			auto &timing = *command.reply->timing();
			timing.dequeued = startTick();
			timing.owner = GetCurrentThreadId();
		}
		if (command.reply && command.reply->streamlined && command.reply->start) {
			command.reply->claimed.store(true, std::memory_order_release);
			++metrics.transactionClaims;
		}
#endif
#if defined(_WIN64)
		if (shortVoiceReplies && command.reply &&
			(command.operation == Operation::CREATE || command.operation == Operation::DESTROY)) {
			command.reply->claimed.store(true, std::memory_order_release);
			++metrics.voiceReplyClaims;
		}
#endif
		if (command.operation == Operation::SUBMIT) {
			const auto payloadBytes = command.pcm.byteSize();
			queuedPcmBytes -= payloadBytes;
			executingPcmBytes += payloadBytes;
			if (VoiceStatus *voice = find(command.handle)) {
				--voice->queuedBuffers;
				voice->queuedBytes -= payloadBytes;
				++voice->executingBuffers;
				voice->executingBytes += payloadBytes;
				voice->armed = false;
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
				// Only SUBMIT can occupy a free slot on this private native
				// voice. Invalidate before execution even if submission fails.
				if (sparsePoll) voice->slotEnd = XAudio2PcmVoice::SLOT_COUNT;
#endif
			}
		}
		// Capacity waiters sleep only on a full ring. Fence waiters have
		// private replies and no longer compete for every intermediate pop.
		if (!fastQueue || count + 1 == commands.size()) progress.notify_all();
		return true;
	}

	void publishVoice(XAudio2PcmVoiceHandle handle, bool finishSubmission = false,
		std::size_t submittedBytes = 0) noexcept
	{
		if (native == nullptr) return;
		const auto status = native->readOwnerVoice(handle, fastUpdate, packAudio);
		publishVoiceStatus(handle, status, finishSubmission, submittedBytes);
	}

	void publishVoiceStatus(XAudio2PcmVoiceHandle handle, const XAudio2AudioService::VoiceSnapshot &status,
		bool finishSubmission = false, std::size_t submittedBytes = 0, const VoiceStatus *polled = nullptr) noexcept
	{
		if (fastUpdate && !finishSubmission) {
			// Compare only fields written exclusively by this owner. Producers
			// can post resets, submit PCM and consume completions concurrently.
			// A finishing submission always needs the locked accounting below.
			// The pump just acquired the handle from this same owner-only slot.
			const VoiceStatus *voice = polled ? polled : find(handle);
			if (voice && !voice->forcedFailure && voice->open == status.open
				&& voice->failed == status.failed && voice->drained == status.drained
				&& voice->accepting == status.accepting && voice->error == status.error
				&& voice->nativeBuffers == status.buffers && voice->nativeBytes == status.bytes
				&& voice->sample == status.sample) return;
		}
		std::lock_guard<std::mutex> lock(mutex);
		if (finishSubmission) executingPcmBytes -= submittedBytes;
		if (VoiceStatus *voice = find(handle)) {
			voice->open = status.open;
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
			if (status.failed || voice->forcedFailure) possibleFailure.store(true, std::memory_order_release);
#endif
			voice->failed = status.failed || voice->forcedFailure;
			voice->drained = status.drained;
			voice->accepting = status.accepting;
			if (!voice->forcedFailure) voice->error = status.error;
			voice->nativeBuffers = status.buffers;
			if (fastQueue) nativePcmBytes = nativePcmBytes - voice->nativeBytes + status.bytes;
			voice->nativeBytes = status.bytes;
			voice->sample = voice->pendingResets == 0 ? status.sample : -1;
			if (finishSubmission) {
				--voice->executingBuffers;
				voice->executingBytes -= submittedBytes;
			}
		}
	}

	void publishState() noexcept
	{
		if (native == nullptr) return;
		const auto state = native->state();
		const HRESULT lastError = native->getLastError();
		const HRESULT observed = FAILED(commandError) && SUCCEEDED(lastError) ? commandError : lastError;
		// Once registered, only this thread writes the state and error.
		// Always take the lock for transitions that also close admission.
		if (packAudio && state == XAudio2AudioServiceState::RUNNING
			&& publishedState == state && error == observed) return;
		std::lock_guard<std::mutex> lock(mutex);
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
		if (state == XAudio2AudioServiceState::FAILED) possibleFailure.store(true, std::memory_order_release);
		if (state != XAudio2AudioServiceState::RUNNING) followup = false;
#endif
		publishedState = state;
		error = observed;
		if (state != XAudio2AudioServiceState::RUNNING) admission = false;
	}

	void failVoice(XAudio2PcmVoiceHandle handle) noexcept
	{
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
		// A failed reset or pitch can leave the service RUNNING. Cancel
		// the worker's handoff even when publishState sees no transition.
		followup = false;
#endif
		const HRESULT voiceError = native->getVoiceLastError(handle);
		// Accepted work that subsequently fails is terminal and observable; it
		// is never relabeled DROPPED after its producer has advanced the stream.
		native->stopVoice(handle);
		std::lock_guard<std::mutex> lock(mutex);
		if (VoiceStatus *voice = find(handle)) {
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
			possibleFailure.store(true, std::memory_order_release);
#endif
			voice->forcedFailure = voice->failed = true;
			voice->error = FAILED(voiceError) ? voiceError : E_FAIL;
			voice->armed = false;
		}
	}

	void pump() noexcept
	{
		if (native == nullptr) return;
		native->processPendingFailure();
		std::size_t packed = 0;
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
		std::size_t skipped = 0;
#endif
		for (std::size_t index = 0; index < scanEnd(); ++index) {
			// Only the owner writes these three fields, between pumps. Producers
			// queue lifetime changes and never replace a slot or arm it directly.
			// Keep the mailbox lock for shared completion/status data below.
			const XAudio2PcmVoiceHandle handle = voices[index].handle;
			if (!handle.isValid()) continue;
			if (voices[index].armed && !voices[index].forcedFailure) {
				// The sole producer sets checkCompletionSpace when the mailbox
				// fills. Consumers can only free slots. Never bypass backpressure.
				if (packAudio && !voices[index].checkCompletionSpace) {
					XAudio2AudioService::VoiceSnapshot status;
					std::size_t *end = nullptr;
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
					if (sparsePoll) end = &voices[index].slotEnd;
					const auto scanned = end ? *end : XAudio2PcmVoice::SLOT_COUNT;
#endif
					if (native->serviceOwnerVoice(handle, status, end)) {
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
						skipped += XAudio2PcmVoice::SLOT_COUNT - scanned;
#endif
						publishVoiceStatus(handle, status, false, 0, end ? &voices[index] : nullptr);
						++packed;
						continue;
					}
				} else {
					native->serviceVoice(handle);
				}
			}
			// The source callback FIFO has exactly one consumer: this owner.
			// Each logical service AND each voice gets a separate bounded mailbox.
			for (;;) {
				if (!fastQueue || voices[index].checkCompletionSpace) {
					std::lock_guard<std::mutex> lock(mutex);
					if (voices[index].completionCount == COMPLETIONS_PER_VOICE) break;
					voices[index].checkCompletionSpace = false;
				}
				XAudio2AudioCompletion completion;
				if (!native->tryPopCompletion(handle, completion)) break;
				std::lock_guard<std::mutex> lock(mutex);
				VoiceStatus &voice = voices[index];
				voice.completions[(voice.completionRead + voice.completionCount)
					% COMPLETIONS_PER_VOICE] = completion;
				++voice.completionCount;
				voice.checkCompletionSpace = voice.completionCount == COMPLETIONS_PER_VOICE;
			}
			publishVoice(handle);
		}
		publishState();
		std::lock_guard<std::mutex> lock(mutex);
		metrics.packedVoicePolls += packed;
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
		metrics.skippedFreeSlots += skipped;
#endif
		++metrics.servicePasses;
	}

#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
	void appendSampleControls(XAudio2PcmVoiceHandle handle, SampleStart &start) noexcept
	{
		// CREATE has completed, including the optional gain probe and
		// failure publication. Admit both ordinary controls under the same
		// lock as post(). A competing producer or shutdown wins the race.
		std::lock_guard<std::mutex> lock(mutex);
		VoiceStatus *voice = find(handle);
		if (!registered || count || !voice || !acceptsControl(*voice)
			|| start.pitch > voice->maxFrequencyRatio) return;

		// The owner is consuming this very queue. Keep normal pop, native
		// execution, failure checks and the per-pass cap, without waking
		// ourselves. Even on the final command, run() observes the backlog.
		static_assert(XAudio2AudioServiceOwner::MAX_COMMANDS >= 2);
		reserveReset(*voice, start.generation);
		Command &reset = commands[read];
		reset.operation = Operation::RESET;
		reset.handle = handle;
		reset.generation = start.generation;
		publishSlot(true);
		Command &pitch = commands[(read + 1) % commands.size()];
		pitch.operation = Operation::FREQUENCY;
		pitch.handle = handle;
		pitch.value = start.pitch;
		publishSlot(true);
		start.appended = true;
		++metrics.transactionAppends;
		if (metrics.burstEnabled) {
			if (handoffCooldown) --handoffCooldown;
			else followup = true;
		}
	}

	void awaitFollowup(XAudio2OwnerWake &wake) noexcept
	{
		const auto window = wake.handoff();
		if (!window.pauses) return; // Pending work already guarantees a pass.
		followup = false;
		if (!window.hit) handoffCooldown = 4;
		std::lock_guard<std::mutex> lock(mutex);
		++metrics.burstWindows;
		if (window.hit) ++metrics.burstHits;
		metrics.burstPauses += window.pauses;
		metrics.burstNanoseconds += window.nanoseconds;
	}
#endif

	void execute(Command &command) noexcept
	{
		bool result = false;
		XAudio2PcmVoiceHandle created;
		const std::size_t submittedBytes = command.pcm.byteSize();
		switch (command.operation) {
		case Operation::OPEN:
			{
				std::lock_guard<std::mutex> lock(mutex);
				publishedState = XAudio2AudioServiceState::OPENING;
				commandError = S_OK;
			}
			try {
				if (FAILED(startupError)) {
					std::lock_guard<std::mutex> lock(mutex);
					error = startupError;
					publishedState = XAudio2AudioServiceState::CLOSED;
					break;
				}
				if (native == nullptr) native = std::make_unique<XAudio2AudioService>(
					std::move(pendingBackend), XAudio2AudioExecutionMode::SERIAL_REFERENCE);
				result = native->open();
			} catch (...) {
				std::lock_guard<std::mutex> lock(mutex);
				error = E_OUTOFMEMORY;
				commandError = E_OUTOFMEMORY;
				publishedState = XAudio2AudioServiceState::CLOSED;
			}
			{
				std::lock_guard<std::mutex> lock(mutex);
				admission = result;
				failureObserved = false;
			}
			break;
		case Operation::SHUTDOWN:
		case Operation::RELEASE:
			if (native != nullptr) native->shutdown();
			publishState();
			{
				std::lock_guard<std::mutex> lock(mutex);
				for (VoiceStatus &voice : voices) voice = {};
				nativePcmBytes = voiceEnd = 0;
				publishedState = XAudio2AudioServiceState::CLOSED;
				admission = false;
			}
			if (command.operation == Operation::RELEASE) {
				native.reset();
				pendingBackend.reset();
			}
			result = true;
			break;
		case Operation::CREATE:
			{
				bool capacity = false;
				{
					std::lock_guard<std::mutex> lock(mutex);
					if (fastQueue && voiceEnd < voices.size()) {
						capacity = true;
					} else {
						for (const VoiceStatus &voice : voices) capacity |= !voice.handle.isValid();
					}
				}
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
				auto *timing = command.reply ? command.reply->timing() : nullptr;
				if (timing) timing->createBegin = startTick();
#endif
				if (native != nullptr && capacity) created = native->createVoice(command.value);
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
				if (timing) timing->createEnd = startTick();
#endif
				if (!capacity) commandError = E_OUTOFMEMORY;
				if (created.isValid()) {
					std::lock_guard<std::mutex> lock(mutex);
					VoiceStatus &voice = voices[created.index];
					clearVoice(voice);
					voice.handle = created;
					if (fastQueue) voiceEnd = (std::max)(voiceEnd, std::size_t(created.index) + 1);
					voice.maxFrequencyRatio = command.value;
				}
				result = created.isValid();
				if (created.isValid()) {
					// Volume is an optional backend control. Probe exactly once while
					// the CREATE fence owns the native voice so later gain updates can
					// be admitted without a synchronous native capability call.
					const bool volumeResult = native->setVoiceVolume(created, 1.0f);
					const bool volumeSupported = volumeResult || native->isVoiceFailed(created);
					std::lock_guard<std::mutex> lock(mutex);
					if (VoiceStatus *voice = find(created)) voice->volumeSupported = volumeSupported;
				}
				publishVoice(created);
			}
			break;
		case Operation::DESTROY:
			result = native->destroyVoice(command.handle);
			{
				std::lock_guard<std::mutex> lock(mutex);
				if (VoiceStatus *voice = find(command.handle)) clearVoice(*voice);
			}
			break;
		case Operation::RESET:
			result = native->resetVoice(command.handle, command.generation);
			{
				std::lock_guard<std::mutex> lock(mutex);
				if (VoiceStatus *voice = find(command.handle)) {
					if (fastUpdate) voice->sample = -1;
					--voice->pendingResets;
				}
			}
			break;
		case Operation::SUBMIT:
			result = native->submit(command.handle, std::move(command.pcm)) == AudioPcmSubmitResult::ACCEPTED;
			break;
		case Operation::VOLUME: result = native->setVoiceVolume(command.handle, command.value); break;
		case Operation::FREQUENCY: result = native->setVoiceFrequencyRatio(command.handle, command.value); break;
		case Operation::SPATIAL: result = native->setVoiceSpatialization(command.handle, command.listener, command.emitter); break;
		case Operation::PAUSE: result = native->pauseVoice(command.handle); break;
		case Operation::RESUME: result = native->resumeVoice(command.handle); break;
		case Operation::STOP:
#if defined(_WIN64)
			if (command.retirements) {
				// Earlier retirements had not yet published status at enqueue.
				// Respect their failure barrier before issuing another STOP.
				// destroyPending here belongs to this pair, not a competitor.
				std::lock_guard<std::mutex> lock(mutex);
				VoiceStatus *voice = find(command.handle);
				if (!voice || !voice->open || voice->failed || publishedState != XAudio2AudioServiceState::RUNNING) {
					command.retirements->m_success = false;
					return; // The paired DESTROY still owns the acknowledgement.
				}
			}
#endif
			result = native->stopVoice(command.handle);
			break;
		case Operation::SERVICE:
		case Operation::SERVICE_ALL:
			{
				std::lock_guard<std::mutex> lock(mutex);
				if (fastQueue && command.operation == Operation::SERVICE) {
					if (VoiceStatus *voice = find(command.handle)) voice->armed = true;
				} else {
					for (std::size_t index = 0; index < scanEnd(); ++index) {
						VoiceStatus &voice = voices[index];
						if (command.operation == Operation::SERVICE_ALL || voice.handle == command.handle)
							voice.armed = true;
					}
				}
				result = true;
			}
			break;
		case Operation::FENCE:
			pump();
			result = native != nullptr && native->isOpen();
			break;
		}
		if (command.handle.isValid() && command.operation != Operation::DESTROY) {
			// XAudio2PcmVoice reports E_NOTIMPL as a healthy optional-control
			// miss. CREATE caches that result and rejects future VOLUME commands,
			// but keep this guard for any already-admitted command crossing the
			// capability publication boundary.
			const bool optionalVolumeMiss = command.operation == Operation::VOLUME
				&& !result && !native->isVoiceFailed(command.handle);
			if (!result && !optionalVolumeMiss) failVoice(command.handle);
			publishVoice(command.handle, command.operation == Operation::SUBMIT, submittedBytes);
		}
		publishState();
#if defined(_WIN64)
		if (command.operation == Operation::DESTROY && command.retirements) {
			// Native close has quiesced callbacks, reclaimed the PCM slots and
			// published the real result. Only then release this stack reply.
			std::lock_guard<std::mutex> lock(mutex);
			if (!result) command.retirements->m_success = false;
			if (--command.retirements->m_pending == 0) progress.notify_all();
		}
#endif
		if (command.reply != nullptr) {
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
			if (command.reply->streamlined) {
				if (command.reply->start && created.isValid())
					appendSampleControls(created, *command.reply->start);
				command.reply->result = result;
				command.reply->handle = created;
				if (auto *timing = command.reply->timing()) timing->published = startTick();
				// Last access to the reply precedes release. The worker's
				// shared_ptr keeps the signal alive through notification.
				if (voiceSignal.exchange(Signal::Ready, std::memory_order_release) == Signal::Parked)
					voiceSignal.notify_one();
				return;
			}
#endif
			std::lock_guard<std::mutex> lock(mutex);
			command.reply->result = result;
			command.reply->handle = created;
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
			if (auto *timing = command.reply->timing()) timing->published = startTick();
#endif
			command.reply->ready.store(true, std::memory_order_release);
			if (command.reply->done) SetEvent(command.reply->done);
			if (fastQueue || command.reply->done) command.reply->ready.notify_one();
			else progress.notify_all();
		}
	}
};

namespace
{
ProcessAudioOwner::~ProcessAudioOwner()
{
	m_wake.stop();
	if (m_thread.joinable()) m_thread.join();
}

bool ProcessAudioOwner::attach(const std::shared_ptr<XAudio2AudioOwnerState> &state) noexcept
{
	std::lock_guard<std::mutex> lock(m_registryMutex);
	for (auto &entry : m_services) {
		if (entry != nullptr) continue;
		try {
			if (!m_thread.joinable()) m_thread = std::thread([this]() { run(); });
		} catch (...) { return false; }
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
		state->metrics.burstEnabled = m_wake.burstEnabled() && state->extendReply;
		state->metrics.latchOnly = m_wake.latchOnly();
#endif
		entry = state;
		wake();
		return true;
	}
	return false;
}

void ProcessAudioOwner::detach(const std::shared_ptr<XAudio2AudioOwnerState> &state) noexcept
{
	std::lock_guard<std::mutex> lock(m_registryMutex);
	for (auto &entry : m_services) if (entry == state) entry.reset();
}

void ProcessAudioOwner::run() noexcept
{
	const HRESULT apartmentResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	HRESULT startupError = FAILED(apartmentResult) ? apartmentResult : S_OK;
#if defined(RTS_XAUDIO2_HAS_JOB_OWNERSHIP)
	const bool registeredOwner = rts::JobSystem::instance().registerCurrentThread(rts::JOB_OWNER_AUDIO);
	if (!registeredOwner && SUCCEEDED(startupError)) startupError = E_UNEXPECTED;
#endif
	bool pending = true;
	while (m_wake.nextPass(pending) != XAudio2OwnerWake::Reason::Stop) {
		std::array<std::shared_ptr<XAudio2AudioOwnerState>, XAudio2AudioServiceOwner::MAX_SERVICES> services;
		{
			std::lock_guard<std::mutex> lock(m_registryMutex);
			services = m_services;
		}
		pending = false;
		for (const auto &service : services) {
			if (service == nullptr) continue;
			service->startupError = startupError;
			Command command;
			for (std::size_t index = 0; index < COMMANDS_PER_PASS && service->pop(command); ++index) {
				service->execute(command);
				command = {};
			}
			service->pump();
			{
				std::lock_guard<std::mutex> lock(service->mutex);
				pending |= service->count != 0;
			}
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
			// Keep every normal pump, the per-service cap and FIFO order.
			// Never wait before another service (including movie audio).
			if (service->followup) {
				if (std::count_if(services.begin(), services.end(), [](const auto &s) {
					return s != nullptr;
				}) != 1) service->followup = false;
				else if (!pending) service->awaitFollowup(m_wake);
			}
#endif
		}
	}
#if defined(RTS_XAUDIO2_HAS_JOB_OWNERSHIP)
	if (registeredOwner) rts::JobSystem::instance().unregisterCurrentThread(rts::JOB_OWNER_AUDIO);
#endif
	if (SUCCEEDED(apartmentResult)) CoUninitialize();
}

Command operation(Operation operation, XAudio2PcmVoiceHandle handle = {}, float value = 0) noexcept
{
	Command command;
	command.operation = operation;
	command.handle = handle;
	command.value = value;
	return command;
}

bool popCompletion(VoiceStatus &voice, XAudio2AudioCompletion &completion) noexcept
{
	if (voice.completionCount == 0) return false;
	completion = voice.completions[voice.completionRead];
	voice.completionRead = (voice.completionRead + 1) % COMPLETIONS_PER_VOICE;
	--voice.completionCount;
	return true;
}
}

#if defined(_WIN64)
bool XAudio2AudioService::tryStartSampleVoice(std::uint64_t generation, float pitch,
	XAudio2PcmVoiceHandle &handle) noexcept
{
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
	if (!m_executionOwner || !m_executionOwner->m_state->transactions || !std::isfinite(pitch)
		|| pitch < XAUDIO2_MIN_FREQ_RATIO || pitch > XAUDIO2_MAX_FREQ_RATIO) return false;
	SampleStart start { generation, pitch };
	StartTiming timing;
	auto *timings = m_executionOwner->m_state->startTimings.get();
	if (timings) {
		timing = {};
		timing.begin = startTick();
		timing.producer = GetCurrentThreadId();
		start.timing = &timing;
	}
	handle = {};
	{
		rts::frame_timing::Scope createScope(rts::frame_timing::AudioVoiceCreate);
		m_executionOwner->m_state->fence(operation(Operation::CREATE, {}, (std::max)(1.0f, pitch)),
			&handle, &start);
		if (timings && timing.queued) timings->record(timing, handle.isValid(), start.appended);
	}
	// A competing fence, a busy queue or a failed status check did not
	// post either control. Never retry CREATE or skip the original cleanup.
	if (handle.isValid() && !start.appended &&
		(!resetVoice(handle, generation) || !setVoiceFrequencyRatio(handle, pitch))) {
		destroyVoice(handle);
		handle = {};
	}
	return true;
#else
	(void)generation; (void)pitch; (void)handle;
	return false;
#endif
}

XAudio2AudioService::SpatialUpdates::SpatialUpdates(XAudio2AudioService *service) noexcept
{
	if (service && service->m_executionOwner && service->m_executionOwner->m_state->streamSounds)
		m_state = service->m_executionOwner->m_state;
}

bool XAudio2AudioService::SpatialUpdates::tryPost(XAudio2PcmVoiceHandle handle,
	const XAudio2SpatializationPose &listener, const XAudio2SpatializationPose &emitter,
	float gain, bool service) noexcept
{
	if (!m_state || !handle.isValid() || !isPoseFinite(listener) || !isPoseFinite(emitter)
		|| !std::isfinite(gain) || gain < 0 || gain > XAUDIO2_MAX_VOLUME_LEVEL) return false;
	std::lock_guard<std::mutex> lock(m_state->mutex);
	if (!canAppendLocked(handle, service ? 3u : 2u)) return false;
	appendLocked(handle, listener, emitter, gain, service);
	return true;
}

bool XAudio2AudioService::SpatialUpdates::canGroup() const noexcept
{
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
	return m_state && m_state->groupPoses;
#else
	return false;
#endif
}

bool XAudio2AudioService::SpatialUpdates::tryPostGroup(const XAudio2SpatializationPose &listener,
	const ActivePose *poses, std::size_t count) noexcept
{
	if (!canGroup() || !poses || count < 2 || count > MAX_GROUP || !isPoseFinite(listener)) return false;
	for (std::size_t i = 0; i < count; ++i) {
		const auto &pose = poses[i];
		if (!pose.handle.isValid() || !isPoseFinite(pose.emitter)
			|| !std::isfinite(pose.gain) || pose.gain < 0 || pose.gain > XAUDIO2_MAX_VOLUME_LEVEL) return false;
		for (std::size_t j = 0; j < i; ++j)
			if (poses[j].handle == pose.handle) return false;
	}

	std::lock_guard<std::mutex> lock(m_state->mutex);
	// Validate all generations before writing any slot. Only the first
	// pair can touch a prior pose, since each pair ends in VOLUME.
	if (!canAppendLocked(poses[0].handle, count * 2)) return false;
	for (std::size_t i = 1; i < count; ++i) {
		const VoiceStatus *voice = m_state->find(poses[i].handle);
		if (!voice || !voice->volumeSupported || !m_state->acceptsControl(*voice)) return false;
	}
	for (std::size_t i = 0; i < count; ++i)
		appendLocked(poses[i].handle, listener, poses[i].emitter, poses[i].gain, false);
	++m_state->metrics.spatialGroups;
	m_state->metrics.groupedSpatialUpdates += count;
	return true;
}

bool XAudio2AudioService::SpatialUpdates::canAppendLocked(XAudio2PcmVoiceHandle handle,
	std::size_t slots) const noexcept
{
	const VoiceStatus *voice = m_state->find(handle);
	if (!m_state->registered || !voice || !voice->volumeSupported || !m_state->acceptsControl(*voice)
		|| m_state->commands.size() - m_state->count < slots) return false;

	// A normal post can coalesce an adjacent pose. Leave that case, as well
	// as capacity waits and optional-volume misses, to the ordinary path.
	auto &ring = m_state->commands;
	const std::size_t first = (m_state->read + m_state->count) % ring.size();
	if (m_state->count) {
		const Command &tail = ring[(first + ring.size() - 1) % ring.size()];
		if (tail.operation == Operation::SPATIAL && tail.handle == handle) return false;
	}
	return true;
}

void XAudio2AudioService::SpatialUpdates::appendLocked(XAudio2PcmVoiceHandle handle,
	const XAudio2SpatializationPose &listener, const XAudio2SpatializationPose &emitter,
	float gain, bool service) noexcept
{
	auto &ring = m_state->commands;
	const std::size_t first = (m_state->read + m_state->count) % ring.size();
	// pop() clears each slot before reuse. One lock covers validation and
	// publication, so the owner observes the entire ordered group at once.
	Command &pose = ring[first];
	pose.operation = Operation::SPATIAL;
	pose.handle = handle;
	pose.listener = listener;
	pose.emitter = emitter;
	m_state->publishSlot();
	Command &volume = ring[(first + 1) % ring.size()];
	volume.operation = Operation::VOLUME;
	volume.handle = handle;
	volume.value = gain;
	m_state->publishSlot();
	++m_state->metrics.streamedSpatialUpdates;
	if (service) {
		Command &start = ring[(first + 2) % ring.size()];
		start.operation = Operation::SERVICE;
		start.handle = handle;
		m_state->publishSlot();
		++m_state->metrics.streamedServiceRequests;
	}
}

XAudio2AudioService::VoiceRetirements::VoiceRetirements(XAudio2AudioService *service, Scope scope) noexcept :
	m_scope(scope)
{
	if (!service || !service->m_executionOwner) return;
	const auto &state = service->m_executionOwner->m_state;
	if (scope == Scope::Replacement ? state->streamSounds : state->batchSounds)
		m_state = state;
}

bool XAudio2AudioService::VoiceRetirements::tryRetire(XAudio2PcmVoiceHandle handle) noexcept
{
	if (!m_state) return false;
	std::lock_guard<std::mutex> lock(m_state->mutex);
	VoiceStatus *voice = m_state->find(handle);
	if (!m_state->registered || !voice || !m_state->acceptsControl(*voice)
		|| m_state->commands.size() - m_state->count < 2) return false;

	// Reserve both FIFO slots and retire the producer handle atomically.
	// Neither command can be coalesced or displaced by a later control.
	Command stop = operation(Operation::STOP, handle);
	Command destroy = operation(Operation::DESTROY, handle);
	if (m_pending) stop.retirements = this;
	destroy.retirements = this;
	voice->destroyPending = true;
	m_submitted = true;
	++m_pending;
	++m_state->metrics.batchedRetirements;
	if (m_scope == Scope::Replacement) ++m_state->metrics.streamedReplacements;
	m_state->insert(std::move(stop));
	m_state->insert(std::move(destroy));
	return true;
}

bool XAudio2AudioService::VoiceRetirements::drain() noexcept
{
	if (!m_submitted) return true;
	rts::frame_timing::Scope timing(rts::frame_timing::AudioVoiceDestroy);
	std::unique_lock<std::mutex> lock(m_state->mutex);
	auto &metrics = m_state->metrics;
	++metrics.retirementGroups;
	if (m_pending) {
		++metrics.retirementWaits;
		if (m_scope == Scope::Replacement) ++metrics.replacementWaits;
		++metrics.fenceWaits;
		const auto began = Clock::now();
		m_state->progress.wait(lock, [this]() { return m_pending == 0; });
		const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - began).count();
		metrics.fenceWaitNanoseconds += elapsed;
		metrics.retirementWaitNanoseconds += elapsed;
		if (m_scope == Scope::Replacement) metrics.replacementWaitNanoseconds += elapsed;
	}
	const bool success = m_success;
	if (!success) ++metrics.retirementGroupFailures;
	m_success = true;
	m_submitted = false;
	return success;
}
#endif

XAudio2AudioServiceOwner::XAudio2AudioServiceOwner(std::unique_ptr<IXAudio2AudioEngineBackend> backend) :
	m_state(std::make_shared<XAudio2AudioOwnerState>(std::move(backend)))
{
	const bool registered = ProcessAudioOwner::instance().attach(m_state);
	std::lock_guard<std::mutex> lock(m_state->mutex);
	m_state->registered = registered;
	// A failed registry admission never joined the shared owner. Keep the
	// metric truthful so callers can distinguish that terminal state from a
	// live process-wide native owner without implying a serial fallback.
	m_state->metrics.sharedOwner = registered;
	if (!registered) m_state->error = E_OUTOFMEMORY;
}

XAudio2AudioServiceOwner::~XAudio2AudioServiceOwner()
{
	m_state->fence(operation(Operation::RELEASE));
	ProcessAudioOwner::instance().detach(m_state);
	{
		std::lock_guard<std::mutex> lock(m_state->mutex);
		m_state->registered = false;
	}
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
	// Lifetime diagnostics only. Do not open files while holding the mailbox.
	char directory[MAX_PATH];
	const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", directory, MAX_PATH);
	if (length && length < MAX_PATH && rts::performance::UseNativeDefaults()) {
		static std::atomic<unsigned> sequence { 0 };
		const auto index = sequence.fetch_add(1, std::memory_order_relaxed);
		if (m_state->startTimings) m_state->startTimings->write(directory, index);
		const auto totals = metrics();
		char path[MAX_PATH];
		const int size = std::snprintf(path, sizeof(path), "%s\\voice-stream-%lu-%u.csv",
			directory, GetCurrentProcessId(), index);
		if (size > 0 && size < static_cast<int>(sizeof(path))) {
			if (auto *out = std::fopen(path, "wx")) {
				std::fprintf(out, "enabled,commands,fences,fence_ns,streamed,parks,stream_ns,queue_waits,queue_ns,retire_waits,"
					"transaction_enabled,can_extend,eligible,claimed,appended,extensions,transaction_parks,transaction_ns,"
					"burst_enabled,burst_posts,burst_notifications,burst_windows,burst_hits,burst_pauses,burst_ns,passes,"
					"poll_enabled,packed_polls,skipped_free_slots,open_count,open_ns,shutdown_count,shutdown_ns,"
					"release_count,release_ns,sync_count,sync_ns,private_create_count,private_create_ns,"
					"private_destroy_count,private_destroy_ns,retire_ns,replacement_waits,replacement_ns,"
					"poses_enabled,spatial_updates,spatial_starts,spatial_groups,grouped_spatial_updates,latch_only\n"
					"%d,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%d,%d,%llu,%llu,%llu,%llu,%llu,%llu,"
					"%d,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%d,%llu,%llu,"
					"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
					"%d,%llu,%llu,%llu,%llu,%d\n",
					m_state->streamVoices ? 1 : 0, totals.commands, totals.fenceWaits,
					totals.fenceWaitNanoseconds, totals.streamedVoiceReplies, totals.streamedVoiceParks,
					totals.streamedVoiceNanoseconds, totals.queueWaits, totals.queueWaitNanoseconds,
					totals.retirementWaits, m_state->transactions ? 1 : 0, m_state->extendReply ? 1 : 0,
					totals.transactionRequests, totals.transactionClaims, totals.transactionAppends,
					totals.transactionExtensions, totals.transactionParks, totals.transactionNanoseconds,
					totals.burstEnabled ? 1 : 0, totals.burstPosts, totals.burstNotifications, totals.burstWindows,
					totals.burstHits, totals.burstPauses, totals.burstNanoseconds, totals.servicePasses,
					m_state->sparsePoll ? 1 : 0, totals.packedVoicePolls, totals.skippedFreeSlots,
					totals.openCost.count, totals.openCost.nanoseconds, totals.shutdownCost.count, totals.shutdownCost.nanoseconds,
					totals.releaseCost.count, totals.releaseCost.nanoseconds, totals.syncCost.count, totals.syncCost.nanoseconds,
					totals.privateCreateCost.count, totals.privateCreateCost.nanoseconds,
					totals.privateDestroyCost.count, totals.privateDestroyCost.nanoseconds,
					totals.retirementWaitNanoseconds, totals.replacementWaits, totals.replacementWaitNanoseconds,
					m_state->groupPoses ? 1 : 0, totals.streamedSpatialUpdates, totals.streamedServiceRequests,
					totals.spatialGroups, totals.groupedSpatialUpdates, totals.latchOnly ? 1 : 0);
				std::fclose(out);
			}
		}
	}
#endif
}

bool XAudio2AudioServiceOwner::open() noexcept { return m_state->fence(operation(Operation::OPEN)); }
void XAudio2AudioServiceOwner::shutdown() noexcept { m_state->fence(operation(Operation::SHUTDOWN)); }
bool XAudio2AudioServiceOwner::synchronize() noexcept { return m_state->fence(operation(Operation::FENCE)); }

XAudio2AudioServiceState XAudio2AudioServiceOwner::state() const noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	if (m_state->publishedState == XAudio2AudioServiceState::RUNNING && !m_state->admission)
		return XAudio2AudioServiceState::QUIESCING;
	return m_state->publishedState;
}

HRESULT XAudio2AudioServiceOwner::getLastError() const noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	return m_state->error;
}

XAudio2AudioOwnerMetrics XAudio2AudioServiceOwner::metrics() const noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	auto result = m_state->metrics;
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
	result.streamedVoiceNanoseconds = m_state->streamNanos.load(std::memory_order_relaxed);
	result.streamedVoiceParks = m_state->streamParks.load(std::memory_order_relaxed);
	result.transactionExtensions = m_state->transactionExtensions.load(std::memory_order_relaxed);
	result.transactionParks = m_state->transactionParks.load(std::memory_order_relaxed);
	result.transactionNanoseconds = m_state->transactionNanos.load(std::memory_order_relaxed);
	result.fenceWaitNanoseconds += result.streamedVoiceNanoseconds;
#endif
	return result;
}

bool XAudio2AudioServiceOwner::processPendingFailure() noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	if (m_state->publishedState != XAudio2AudioServiceState::FAILED || m_state->failureObserved) return false;
	m_state->failureObserved = true;
	return true;
}

XAudio2PcmVoiceHandle XAudio2AudioServiceOwner::createVoice(float maxFrequencyRatio) noexcept
{
	XAudio2PcmVoiceHandle handle;
	if (!std::isfinite(maxFrequencyRatio) || maxFrequencyRatio < 1 || maxFrequencyRatio > XAUDIO2_MAX_FREQ_RATIO)
		return handle;
	m_state->fence(operation(Operation::CREATE, {}, maxFrequencyRatio), &handle);
	return handle;
}

bool XAudio2AudioServiceOwner::destroyVoice(XAudio2PcmVoiceHandle handle) noexcept
{
	return handle.isValid() && m_state->fence(operation(Operation::DESTROY, handle));
}

AudioPcmSubmitResult XAudio2AudioServiceOwner::submit(XAudio2PcmVoiceHandle handle, AudioPcmChunk &&chunk) noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	VoiceStatus *voice = m_state->find(handle);
	const bool failed = voice != nullptr && (voice->failed
		|| m_state->publishedState == XAudio2AudioServiceState::FAILED);
	if (failed || voice == nullptr || voice->destroyPending || !validChunk(chunk)
		|| chunk.generation != voice->requestedGeneration
		|| !m_state->available(*voice, 1) || m_state->count == m_state->commands.size()
		|| chunk.byteSize() > MAX_PCM_BYTES - (std::min)(MAX_PCM_BYTES, m_state->bytes())) {
		chunk = {};
		++m_state->metrics.rejectedSubmissions;
		return failed ? AudioPcmSubmitResult::FAILED : AudioPcmSubmitResult::DROPPED;
	}
	Command command = operation(Operation::SUBMIT, handle);
	command.pcm = std::move(chunk);
	++voice->queuedBuffers;
	voice->queuedBytes += command.pcm.byteSize();
	m_state->queuedPcmBytes += command.pcm.byteSize();
	m_state->metrics.peakBufferedBytes = (std::max)(m_state->metrics.peakBufferedBytes, m_state->bytes());
	m_state->insert(std::move(command));
	return AudioPcmSubmitResult::ACCEPTED;
}

AudioPcmSubmitResult XAudio2AudioServiceOwner::submitRetained(
	XAudio2PcmVoiceHandle handle, AudioPcmChunk &chunk) noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	VoiceStatus *voice = m_state->find(handle);
	const bool failed = voice != nullptr && (voice->failed
		|| m_state->publishedState == XAudio2AudioServiceState::FAILED);
	if (failed || voice == nullptr || !m_state->admission || !voice->open
		|| voice->destroyPending || !validChunk(chunk)
		|| chunk.generation != voice->requestedGeneration) {
		// A retry is only valid for bounded admission pressure. Stale handles,
		// generations, malformed chunks and closed/failed owners are terminal.
		chunk = {};
		++m_state->metrics.rejectedSubmissions;
		return AudioPcmSubmitResult::FAILED;
	}
	if (!m_state->available(*voice, 1) || m_state->count == m_state->commands.size()
		|| chunk.byteSize() > MAX_PCM_BYTES - (std::min)(MAX_PCM_BYTES, m_state->bytes())) {
		// Keep the producer-owned chunk and its sequence metadata intact. The
		// manager will retry on a later owner pass after queue/slot progress.
		++m_state->metrics.rejectedSubmissions;
		return AudioPcmSubmitResult::DROPPED;
	}
	Command command = operation(Operation::SUBMIT, handle);
	command.pcm = std::move(chunk);
	++voice->queuedBuffers;
	voice->queuedBytes += command.pcm.byteSize();
	m_state->queuedPcmBytes += command.pcm.byteSize();
	m_state->metrics.peakBufferedBytes = (std::max)(m_state->metrics.peakBufferedBytes, m_state->bytes());
	m_state->insert(std::move(command));
	return AudioPcmSubmitResult::ACCEPTED;
}

bool XAudio2AudioServiceOwner::canVoiceAccept(XAudio2PcmVoiceHandle handle, std::size_t submissions) const noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	const VoiceStatus *voice = m_state->find(handle);
	return voice != nullptr && !voice->destroyPending && voice->pendingResets == 0 && voice->accepting
		&& m_state->available(*voice, submissions)
		&& submissions <= m_state->commands.size() - m_state->count
		&& submissions <= (MAX_PCM_BYTES - (std::min)(MAX_PCM_BYTES, m_state->bytes())) / MAX_CHUNK_BYTES;
}

bool XAudio2AudioServiceOwner::resetVoice(XAudio2PcmVoiceHandle handle, std::uint64_t generation) noexcept
{
	Command command = operation(Operation::RESET, handle);
	command.generation = generation;
	return handle.isValid() && m_state->post(std::move(command));
}

bool XAudio2AudioServiceOwner::serviceVoice(XAudio2PcmVoiceHandle handle) noexcept
{
	return handle.isValid() && m_state->post(operation(Operation::SERVICE, handle));
}

void XAudio2AudioServiceOwner::serviceVoices() noexcept { m_state->post(operation(Operation::SERVICE_ALL)); }

bool XAudio2AudioServiceOwner::setVoiceVolume(XAudio2PcmVoiceHandle handle, float volume) noexcept
{
	if (!handle.isValid() || !std::isfinite(volume) || volume < 0 || volume > XAUDIO2_MAX_VOLUME_LEVEL)
		return false;
	{
		std::lock_guard<std::mutex> lock(m_state->mutex);
		const VoiceStatus *voice = m_state->find(handle);
		if (voice == nullptr || !voice->volumeSupported) return false;
		// Preserve the ordinary wait and revalidation path under pressure,
		// even when a full ring happens to end in a coalescible control.
		if (m_state->fastQueue && m_state->count < m_state->commands.size())
			return m_state->insertVolume(*voice, volume);
	}
	return m_state->post(operation(Operation::VOLUME, handle, volume));
}

bool XAudio2AudioServiceOwner::setVoiceFrequencyRatio(XAudio2PcmVoiceHandle handle, float ratio) noexcept
{
	{
		std::lock_guard<std::mutex> lock(m_state->mutex);
		const VoiceStatus *voice = m_state->find(handle);
		if (voice == nullptr || !std::isfinite(ratio) || ratio < XAUDIO2_MIN_FREQ_RATIO
			|| ratio > voice->maxFrequencyRatio) return false;
	}
	return m_state->post(operation(Operation::FREQUENCY, handle, ratio));
}

bool XAudio2AudioServiceOwner::setVoiceSpatialization(XAudio2PcmVoiceHandle handle,
	const XAudio2SpatializationPose &listener, const XAudio2SpatializationPose &emitter) noexcept
{
	if (!handle.isValid() || !isPoseFinite(listener) || !isPoseFinite(emitter)) return false;
	Command command = operation(Operation::SPATIAL, handle);
	command.listener = listener;
	command.emitter = emitter;
	return m_state->post(std::move(command));
}

bool XAudio2AudioServiceOwner::pauseVoice(XAudio2PcmVoiceHandle handle) noexcept
{
	return handle.isValid() && m_state->post(operation(Operation::PAUSE, handle));
}
bool XAudio2AudioServiceOwner::resumeVoice(XAudio2PcmVoiceHandle handle) noexcept
{
	return handle.isValid() && m_state->post(operation(Operation::RESUME, handle));
}
bool XAudio2AudioServiceOwner::stopVoice(XAudio2PcmVoiceHandle handle) noexcept
{
	return handle.isValid() && m_state->post(operation(Operation::STOP, handle));
}

bool XAudio2AudioServiceOwner::isVoiceOpen(XAudio2PcmVoiceHandle handle) const noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	const VoiceStatus *voice = m_state->find(handle);
	return voice != nullptr && voice->open;
}
bool XAudio2AudioServiceOwner::isVoiceFailed(XAudio2PcmVoiceHandle handle) const noexcept
{
#ifdef RTS_XAUDIO_VOICE_STREAM_IMPL
	// Invalid and stale handles also report false. After any failure,
	// always check the real handle generation and mailbox under the lock.
	if (m_state->streamVoices && !m_state->possibleFailure.load(std::memory_order_acquire)) return false;
#endif
	std::lock_guard<std::mutex> lock(m_state->mutex);
	const VoiceStatus *voice = m_state->find(handle);
	return voice != nullptr && (voice->failed || m_state->publishedState == XAudio2AudioServiceState::FAILED);
}
bool XAudio2AudioServiceOwner::isVoiceDrained(XAudio2PcmVoiceHandle handle) const noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	const VoiceStatus *voice = m_state->find(handle);
	return voice != nullptr && !voice->failed && voice->drained
		&& voice->buffers() == 0 && voice->pendingResets == 0;
}
HRESULT XAudio2AudioServiceOwner::getVoiceLastError(XAudio2PcmVoiceHandle handle) const noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	const VoiceStatus *voice = m_state->find(handle);
	return voice != nullptr ? voice->error : E_HANDLE;
}
bool XAudio2AudioServiceOwner::getVoicePlayedSample(XAudio2PcmVoiceHandle handle, std::int64_t &sample) const noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	const VoiceStatus *voice = m_state->find(handle);
	if (voice == nullptr || voice->pendingResets != 0 || voice->sample < 0) return false;
	sample = voice->sample;
	return true;
}
bool XAudio2AudioServiceOwner::getVoiceBufferedState(XAudio2PcmVoiceHandle handle,
	std::size_t &buffers, std::size_t &bytes) const noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	const VoiceStatus *voice = m_state->find(handle);
	buffers = voice != nullptr ? voice->buffers() : 0;
	bytes = voice != nullptr ? voice->bytes() : 0;
	return voice != nullptr;
}

bool XAudio2AudioServiceOwner::tryPopCompletion(XAudio2AudioCompletion &completion) noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	for (std::size_t index = 0; index < m_state->scanEnd(); ++index)
		if (popCompletion(m_state->voices[index], completion)) return true;
	return false;
}
bool XAudio2AudioServiceOwner::tryPopCompletion(XAudio2PcmVoiceHandle handle,
	XAudio2AudioCompletion &completion) noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	VoiceStatus *voice = m_state->find(handle);
	return voice != nullptr && popCompletion(*voice, completion);
}
void XAudio2AudioServiceOwner::discardCompletions() noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	for (VoiceStatus &voice : m_state->voices) voice.completionRead = voice.completionCount = 0;
}
void XAudio2AudioServiceOwner::discardCompletions(XAudio2PcmVoiceHandle handle) noexcept
{
	std::lock_guard<std::mutex> lock(m_state->mutex);
	if (VoiceStatus *voice = m_state->find(handle)) voice->completionRead = voice->completionCount = 0;
}
