#include "XAudio2AudioDevice/XAudio2AudioService.h"
#include "XAudio2AudioDevice/XAudio2AudioServiceOwner.h"
#include "XAudio2AudioDevice/XAudio2MoviePcmSink.h"
#include "XAudio2AudioDevice/XAudio2OwnerWake.h"
#include "XAudio2AudioDevice/XAudio2PcmVoice.h"

#include "Lib/NativePerformance.h"
#include <cstring>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
struct XAudio2OwnerWakeTestAccess
{
	static void setPollDeadline(XAudio2OwnerWake &wake, std::chrono::steady_clock::time_point deadline)
	{
		wake.m_pollDeadline = deadline;
	}

	static bool parked(XAudio2OwnerWake &wake)
	{
		// Parking is published under this mutex. Acquiring it while the
		// latch still says Parking proves wait_until has released the lock.
		std::unique_lock<std::mutex> lock(wake.m_mutex, std::try_to_lock);
		return lock && wake.m_latch.load() == XAudio2OwnerWake::Latch::Parking;
	}

	static void releaseAfterFailure(XAudio2OwnerWake &wake)
	{
		// Do not depend on the signal or stop path under test for teardown.
		std::lock_guard<std::mutex> lock(wake.m_mutex);
		wake.m_latch.store(XAudio2OwnerWake::Latch::Posted);
		wake.m_changed.notify_one();
	}
};
#endif

namespace
{
int failures = 0;

void check(bool value, const char *message)
{
	if (!value) { ++failures; std::fprintf(stderr, "FAIL: %s\n", message); }
}

template<class Predicate>
bool waitUntil(Predicate predicate)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
	while (!predicate()) {
		if (std::chrono::steady_clock::now() >= deadline) return false;
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return true;
}

struct Latch
{
	std::atomic<bool> entered { false };
	std::atomic<bool> release { true };
	void wait() noexcept
	{
		entered.store(true, std::memory_order_release);
		while (!release.load(std::memory_order_acquire)) std::this_thread::yield();
	}
};

struct VoiceProbe
{
	std::mutex mutex;
	std::mutex callbackMutex;
	IXAudio2VoiceCallback *callback = nullptr;
	std::vector<void *> contexts;
	const BYTE *lastPayload = nullptr;
	std::vector<std::uint8_t> firstBytes;
	std::vector<float> gainsAtSubmit;
	std::vector<float> pitchesAtSubmit;
	float gain = 1;
	float pitch = 1;
	float maximumPitch = 2;
	HRESULT volumeResult = S_OK;
	int volumeCalls = 0;
	int starts = 0;
	int stops = 0;
	int matrices = 0;
	std::atomic<bool> destroyEntered { false };
	std::atomic<bool> destroyed { false };
	Latch submitLatch;
	Latch destroyLatch;
	Latch nextPoll;
	std::atomic<bool> completeDuringPoll { false };
	std::atomic<HRESULT> pollResult { S_OK };
	bool holdNextPoll = false; // Owner only.
	bool failSubmit = false;

	std::size_t submitted()
	{
		std::lock_guard<std::mutex> lock(mutex);
		return contexts.size();
	}

	void complete(std::size_t index, Latch *latch = nullptr)
	{
		std::lock_guard<std::mutex> callbackLock(callbackMutex);
		void *context = nullptr;
		{
			std::lock_guard<std::mutex> lock(mutex);
			if (index >= contexts.size()) return;
			context = contexts[index];
		}
		if (latch != nullptr) latch->wait();
		if (callback != nullptr) callback->OnBufferEnd(context);
	}
};

struct EngineProbe
{
	std::mutex mutex;
	std::thread::id owner;
	bool wrongThread = false;
	bool failOpen = false;
	bool failNextCreate = false;
	Latch createLatch;
	HRESULT pitchResult = S_OK;
	HRESULT volumeResult = S_OK;
	std::vector<std::shared_ptr<VoiceProbe>> voices;
	IXAudio2AudioEngineBackend::CriticalErrorCallback callback = nullptr;
	void *callbackContext = nullptr;
	std::atomic<int> closes { 0 };
	std::atomic<int> destructors { 0 };

	void call() noexcept
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (owner == std::thread::id()) owner = std::this_thread::get_id();
		wrongThread |= owner != std::this_thread::get_id();
	}

	std::shared_ptr<VoiceProbe> voice(std::size_t index)
	{
		std::lock_guard<std::mutex> lock(mutex);
		return voices.at(index);
	}

	void critical(HRESULT error)
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (callback != nullptr) callback(callbackContext, error);
	}
};

class FakeVoice final : public IXAudio2PcmVoiceBackend
{
public:
	FakeVoice(std::shared_ptr<EngineProbe> engine, std::shared_ptr<VoiceProbe> voice) :
		m_engine(std::move(engine)), m_voice(std::move(voice)) {}
	~FakeVoice() override { m_engine->call(); }
	HRESULT create(const WAVEFORMATEX &format, IXAudio2VoiceCallback *callback) noexcept override
	{
		return create(format, callback, 2);
	}
	HRESULT create(const WAVEFORMATEX &, IXAudio2VoiceCallback *callback, float maximum) noexcept override
	{
		m_engine->call();
		std::lock_guard<std::mutex> lock(m_voice->callbackMutex);
		m_voice->callback = callback;
		m_voice->maximumPitch = maximum;
		return S_OK;
	}
	HRESULT submit(const XAUDIO2_BUFFER &buffer) noexcept override
	{
		m_engine->call();
		m_voice->submitLatch.wait();
		std::lock_guard<std::mutex> lock(m_voice->mutex);
		m_voice->contexts.push_back(buffer.pContext);
		m_voice->lastPayload = buffer.pAudioData;
		m_voice->firstBytes.push_back(buffer.pAudioData[0]);
		m_voice->gainsAtSubmit.push_back(m_voice->gain);
		m_voice->pitchesAtSubmit.push_back(m_voice->pitch);
		return m_voice->failSubmit ? E_ACCESSDENIED : S_OK;
	}
	HRESULT start() noexcept override
	{
		m_engine->call();
		std::lock_guard<std::mutex> lock(m_voice->mutex);
		++m_voice->starts;
		return S_OK;
	}
	HRESULT stop() noexcept override
	{
		m_engine->call();
		std::lock_guard<std::mutex> lock(m_voice->mutex);
		++m_voice->stops;
		return S_OK;
	}
	HRESULT flush() noexcept override { m_engine->call(); return S_OK; }
	HRESULT getCriticalError() const noexcept override
	{
		m_engine->call();
		if (m_voice->completeDuringPoll.exchange(false)) {
			m_voice->complete(0);
			m_voice->holdNextPoll = true;
		} else if (m_voice->holdNextPoll) {
			m_voice->holdNextPoll = false;
			m_voice->nextPoll.wait();
		}
		return m_voice->pollResult.load();
	}
	HRESULT setVolume(float gain) noexcept override
	{
		m_engine->call();
		std::lock_guard<std::mutex> lock(m_voice->mutex);
		++m_voice->volumeCalls;
		if (FAILED(m_voice->volumeResult)) return m_voice->volumeResult;
		m_voice->gain = gain;
		return m_voice->volumeResult;
	}
	HRESULT setFrequencyRatio(float pitch) noexcept override
	{
		m_engine->call();
		std::lock_guard<std::mutex> lock(m_voice->mutex);
		if (FAILED(m_engine->pitchResult)) return m_engine->pitchResult;
		m_voice->pitch = pitch;
		return S_OK;
	}
	HRESULT setOutputMatrix(UINT32, UINT32, const float *) noexcept override
	{
		m_engine->call();
		std::lock_guard<std::mutex> lock(m_voice->mutex);
		++m_voice->matrices;
		return S_OK;
	}
	void destroy() noexcept override
	{
		m_engine->call();
		m_voice->destroyEntered.store(true, std::memory_order_release);
		m_voice->destroyLatch.wait();
		std::lock_guard<std::mutex> lock(m_voice->callbackMutex);
		m_voice->callback = nullptr;
		m_voice->destroyed.store(true, std::memory_order_release);
	}

private:
	std::shared_ptr<EngineProbe> m_engine;
	std::shared_ptr<VoiceProbe> m_voice;
};

class FakeEngine final : public IXAudio2AudioEngineBackend
{
public:
	explicit FakeEngine(std::shared_ptr<EngineProbe> probe) : m_probe(std::move(probe)) {}
	~FakeEngine() override { m_probe->call(); ++m_probe->destructors; }
	HRESULT open(CriticalErrorCallback callback, void *context) noexcept override
	{
		m_probe->call();
		std::lock_guard<std::mutex> lock(m_probe->mutex);
		m_probe->callback = callback;
		m_probe->callbackContext = context;
		return m_probe->failOpen ? E_ACCESSDENIED : S_OK;
	}
	HRESULT start() noexcept override { m_probe->call(); return S_OK; }
	HRESULT stop() noexcept override { m_probe->call(); return S_OK; }
	HRESULT close() noexcept override
	{
		m_probe->call();
		std::lock_guard<std::mutex> lock(m_probe->mutex);
		m_probe->callback = nullptr;
		++m_probe->closes;
		return S_OK;
	}
	HRESULT getOutputDetails(XAudio2OutputDetails &details) const noexcept override
	{
		m_probe->call();
		details.channelCount = 2;
		details.channelMask = SPEAKER_STEREO;
		return S_OK;
	}
	HRESULT createPcmVoice(std::unique_ptr<IXAudio2PcmVoiceBackend> &voice) noexcept override
	{
		m_probe->call();
		m_probe->createLatch.wait();
		auto probe = std::make_shared<VoiceProbe>();
		{
			std::lock_guard<std::mutex> lock(m_probe->mutex);
			if (m_probe->failNextCreate) {
				m_probe->failNextCreate = false;
				return E_ACCESSDENIED;
			}
			probe->volumeResult = m_probe->volumeResult;
		}
		voice = std::make_unique<FakeVoice>(m_probe, probe);
		std::lock_guard<std::mutex> lock(m_probe->mutex);
		m_probe->voices.push_back(std::move(probe));
		return S_OK;
	}
private:
	std::shared_ptr<EngineProbe> m_probe;
};

AudioPcmChunk pcm(std::uint64_t generation, std::uint64_t sequence, std::uint8_t marker = 23)
{
	AudioPcmChunk chunk;
	chunk.sampleRate = 48000;
	chunk.channels = 2;
	chunk.sourceChannels = 1;
	chunk.frameCount = 64;
	chunk.startSample = static_cast<std::int64_t>(sequence) * 64;
	chunk.generation = generation;
	chunk.sequence = sequence;
	chunk.data.assign(256, marker);
	return chunk;
}

std::unique_ptr<XAudio2AudioService> service(const std::shared_ptr<EngineProbe> &probe)
{
	return std::make_unique<XAudio2AudioService>(std::make_unique<FakeEngine>(probe),
		XAudio2AudioExecutionMode::SHARED_OWNER);
}

void testWakeBetweenScanAndWait(bool direct, bool burst = false, bool latch = false)
{
	using Reason = XAudio2OwnerWake::Reason;
	XAudio2OwnerWake wake(direct, burst, latch);
	check(wake.latchOnly() == (latch && !direct && !burst), "event and burst take precedence over latch only");
	check(wake.burstEnabled() == (burst && !direct), "event and burst wake modes remain exclusive");
	check((wake.event() != nullptr) == direct, "requested wake primitive is available");
	check(wake.nextPass(true) == Reason::Work, "a backlog bypasses the callback polling delay");

	// The owner has observed an empty queue. Finish posting before it starts
	// waiting, so a bare condition-variable notification would already be lost.
	std::thread producer([&]() {
		wake.signal();
		wake.signal();
	});
	producer.join();
	check(wake.nextPass(false) == Reason::Work, "a post between scan and wait starts another pass");
	check(wake.nextPass(false) == Reason::Poll, "coalesced wakes leave periodic polling enabled");
	wake.signal();
	wake.stop();
	check(wake.nextPass(true) == Reason::Stop && wake.nextPass(false) == Reason::Stop,
		"shutdown takes precedence over queued work and survives a late wait");
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
void testParkedWake(bool burst, bool stop)
{
	using Reason = XAudio2OwnerWake::Reason;
	using Clock = std::chrono::steady_clock;
	XAudio2OwnerWake wake(false, burst, true);
	std::atomic<bool> finished { false };
	Reason reason = Reason::Poll;
	bool beforePoll = false;
	std::thread consumer([&]() {
		// Keep the fallback poll beyond both three-second watchdogs. A
		// timeout can observe Posted and return Work even without a notify.
		const auto deadline = Clock::now() + std::chrono::seconds(10);
		XAudio2OwnerWakeTestAccess::setPollDeadline(wake, deadline);
		reason = wake.nextPass(false);
		beforePoll = Clock::now() < deadline;
		finished = true;
	});
	const bool parked = waitUntil([&]() { return XAudio2OwnerWakeTestAccess::parked(wake); });
	check(parked, "the consumer parks before the producer posts");
	if (parked) {
		if (stop) wake.stop();
		else check(wake.signal(), "a parked consumer requires a notification");
	}
	const bool notified = parked && waitUntil([&]() { return finished.load(); });
	if (!notified) XAudio2OwnerWakeTestAccess::releaseAfterFailure(wake);
	consumer.join();
	check(notified && beforePoll && reason == (stop ? Reason::Stop : Reason::Work),
		stop ? "stop wakes a parked consumer before polling" : "one signal wakes a parked consumer before polling");
}

void testLatchedWake(bool burst)
{
	using Reason = XAudio2OwnerWake::Reason;
	testParkedWake(burst, false);
	testParkedWake(burst, true);
	XAudio2OwnerWake wake(false, burst, true);
	const auto idle = wake.handoff();
	check(!idle.hit && bool(idle.pauses) == burst && idle.pauses <= XAudio2OwnerWake::MaxPauses
		&& wake.nextPass(false) == Reason::Poll, "an expired window returns to periodic polling");
	check(!wake.signal() && !wake.signal() && !wake.handoff().pauses
		&& wake.nextPass(false) == Reason::Work && wake.nextPass(false) == Reason::Poll,
		"queued work bypasses the handoff and consumes one coalesced post");

	// Each round has exactly one post. Vary its timing on both sides of
	// the parking transition without assuming how either thread is scheduled.
	constexpr unsigned rounds = 256;
	std::atomic<unsigned> request { 0 };
	std::thread producer([&]() {
		for (unsigned i = 1; i <= rounds; ++i) {
			while (request.load(std::memory_order_acquire) < i) std::this_thread::yield();
			if (!(i % 8)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
			else for (unsigned n = 0; n < i; ++n) YieldProcessor();
			wake.signal();
		}
	});
	for (unsigned i = 1; i <= rounds; ++i) {
		request.store(i, std::memory_order_release);
		const auto window = wake.handoff();
		check(window.pauses <= (burst ? XAudio2OwnerWake::MaxPauses : 0), "only burst may spend a handoff");
		if (!waitUntil([&]() { return wake.nextPass(false) == Reason::Work; })) {
			check(false, "one post is sufficient even across a racing wait or timeout");
			request.store(rounds, std::memory_order_release);
			break;
		}
	}
	producer.join();
	wake.stop();
	check(wake.nextPass(false) == Reason::Stop, "stop survives the last handoff");
}

void clearAudioOptions()
{
	for (const char *name : { "RTS_AUDIO_FAST_QUEUE", "RTS_AUDIO_UPDATE", "RTS_AUDIO_PACK",
		"RTS_AUDIO_POOL", "RTS_VOICE_FENCE", "RTS_SOUND_BATCH", "RTS_AUDIO_STREAM",
		"RTS_VOICE_STREAM", "RTS_VOICE_TRANSACTION", "RTS_VOICE_BURST", "RTS_VOICE_POLL",
		"RTS_VOICE_LATCH", "RTS_VOICE_START_TIMING", "RTS_PRODUCER_CPU_PHASE_DIR",
		"RTS_AUDIO_ADMISSION", "RTS_AUDIO_POSES" }) {
		if (GetEnvironmentVariableA(name, nullptr, 0))
			check(SetEnvironmentVariableA(name, nullptr) != FALSE, "clear inherited audio option");
	}
}

void testVoiceOptions(bool stream, bool transaction, bool groups)
{
	auto audio = service(std::make_shared<EngineProbe>());
	check(audio->open(), "option fixture opens");
	XAudio2AudioService::VoiceRetirements retirements(audio.get());
	XAudio2AudioService::SpatialUpdates updates(audio.get());
	check(bool(retirements) == groups && bool(updates) == groups, "batch and spatial defaults follow the title");
	const auto voice = audio->createVoice();
	check(voice.isValid() && audio->ownerMetrics().streamedVoiceReplies == (stream ? 1U : 0U),
		"ordinary lifecycle replies respect the voice stream setting");
	XAudio2PcmVoiceHandle sample;
	check(audio->tryStartSampleVoice(7, .75f, sample) == transaction && sample.isValid() == transaction
		&& audio->ownerMetrics().transactionRequests == (transaction ? 1U : 0U),
		"sample transaction selection is independent of ordinary reply reuse");
}

void testActivePoseAdmission()
{
	using Updates = XAudio2AudioService::SpatialUpdates;
	auto probe = std::make_shared<EngineProbe>();
	auto audio = service(probe);
	Updates updates(audio.get());
	if (!audio->open() || !updates.canGroup()) {
		check(false, "grouped pose service opens");
		return;
	}
	const auto first = audio->createVoice();
	const auto stale = audio->createVoice();
	check(audio->destroyVoice(stale), "recycle one member before admission");
	const auto second = audio->createVoice();
	{
		std::lock_guard<std::mutex> lock(probe->mutex);
		probe->volumeResult = E_NOTIMPL;
	}
	const auto unsupported = audio->createVoice();
	if (!first.isValid() || !second.isValid() || !unsupported.isValid()
		|| stale.index != second.index || stale == second) {
		check(false, "group fixture recycles one native voice generation");
		return;
	}
	Updates::ActivePose poses[] = {{first, {}, .25f}, {stale, {}, .75f}};
	check(!updates.tryPostGroup({}, poses, 2), "stale second generation rejects both pairs");
	poses[1].handle = first;
	check(!updates.tryPostGroup({}, poses, 2), "duplicate handle remains on the ordinary path");
	poses[1].handle = unsupported;
	check(!updates.tryPostGroup({}, poses, 2), "missing gain capability rejects the whole group");
	poses[1].handle = second;
	check(!updates.tryPostGroup({}, poses, Updates::MAX_GROUP + 1), "reject an oversized group before reading it");

	check(audio->resetVoice(second, 6) && audio->submit(second, pcm(6, 0)) == AudioPcmSubmitResult::ACCEPTED
		&& audio->serviceVoice(second) && audio->synchronize(), "second voice starts before active controls");
	auto a = probe->voice(0);
	auto b = probe->voice(2);
	a->submitLatch.release = false;
	check(audio->resetVoice(first, 5) && audio->submit(first, pcm(5, 0)) == AudioPcmSubmitResult::ACCEPTED
		&& audio->serviceVoice(first), "arm a voice to hold the service owner");
	if (!waitUntil([&]() { return a->submitLatch.entered.load(); })) {
		a->submitLatch.release = true;
		check(false, "backend entered before queue pressure");
		return;
	}
	constexpr auto capacity = XAudio2AudioServiceOwner::MAX_COMMANDS;
	for (std::size_t i = 0; i < capacity - 3; ++i)
		check(audio->serviceVoice(first), "fill all but three command slots");
	check(!updates.tryPostGroup({}, poses, 2) && !audio->ownerMetrics().streamedSpatialUpdates,
		"insufficient capacity leaves all command slots untouched");
	a->submitLatch.release = true;
	check(audio->synchronize(), "drain pressure before the wrap case");

	// Position the two pairs on opposite sides of the ring boundary.
	const auto used = audio->ownerMetrics().commands % capacity;
	for (std::size_t i = 0; i < (2 * capacity - 3 - used) % capacity; ++i)
		check(audio->serviceVoice(first), "advance the ring to the wrap point");
	check(audio->synchronize() && audio->ownerMetrics().commands % capacity == capacity - 2,
		"drain to exactly two remaining slots before wrap");
	{
		std::lock_guard<std::mutex> lock(a->mutex);
		a->volumeResult = E_ACCESSDENIED;
	}
	check(updates.tryPostGroup({}, poses, 2) && audio->synchronize() && audio->isVoiceFailed(first)
		&& audio->getVoiceLastError(first) == E_ACCESSDENIED && !audio->isVoiceFailed(second)
		&& !updates.tryPostGroup({}, poses, 2), "a real gain failure remains visible to later admissions");
	const auto totals = audio->ownerMetrics();
	check(totals.spatialGroups == 1 && totals.groupedSpatialUpdates == 2 && totals.streamedSpatialUpdates == 2
		&& !totals.streamedServiceRequests, "only complete groups are published, without SERVICE");
	std::lock_guard<std::mutex> lock(b->mutex);
	check(b->matrices == 1 && b->volumeCalls == 2 && b->gain == .75f,
		"later voice gets its own matrix and gain despite a failed predecessor");
}

void testSlotPolling(bool sparse)
{
	auto probe = std::make_shared<EngineProbe>();
	auto audio = service(probe);
	check(audio->open(), "slot polling service opens");
	const auto handle = audio->createVoice();
	check(handle.isValid() && audio->resetVoice(handle, 7) && audio->serviceVoice(handle)
		&& audio->synchronize() && audio->synchronize() && audio->isVoiceDrained(handle),
		"an empty armed voice completes its reset");
	if (!handle.isValid()) return;
	auto voice = probe->voice(0);
	const auto empty = audio->ownerMetrics();
	check((sparse ? empty.skippedFreeSlots >= XAudio2PcmVoice::SLOT_COUNT : empty.skippedFreeSlots == 0)
		&& empty.skippedFreeSlots <= empty.packedVoicePolls * XAudio2PcmVoice::SLOT_COUNT,
		"only opted-in packed polling omits the empty tail");

	for (unsigned i = 0; i < 3; ++i) {
		auto chunk = pcm(7, i);
		chunk.frameCount -= i;
		chunk.data.resize(chunk.frameCount * 4);
		check(audio->submit(handle, std::move(chunk)) == AudioPcmSubmitResult::ACCEPTED,
			"submissions expand the empty scan range");
	}
	std::size_t buffers = 0, bytes = 0;
	check(audio->serviceVoice(handle) && audio->synchronize() && voice->submitted() == 3,
		"all newly occupied slots reach the backend");
	voice->complete(1);
	voice->complete(0);
	check(audio->synchronize() && audio->synchronize()
		&& audio->getVoiceBufferedState(handle, buffers, bytes) && buffers == 1 && bytes == 248
		&& !audio->isVoiceDrained(handle), "a live high slot survives two lower holes");

	// Reset cannot flush a cancelled native slot before its own callback.
	auto next = pcm(8, 0);
	check(audio->resetVoice(handle, 8)
		&& audio->submitRetained(handle, next) == AudioPcmSubmitResult::ACCEPTED
		&& audio->serviceVoice(handle) && audio->synchronize() && voice->submitted() == 3
		&& audio->getVoiceBufferedState(handle, buffers, bytes) && buffers == 2 && bytes == 504,
		"the old tail and new pending slot remain charged together");
	voice->complete(2);
	check(audio->synchronize() && voice->submitted() == 4,
		"the tail callback releases the reset barrier");
	voice->complete(0); // Stale token for the reused low slot.
	voice->complete(3);
	check(audio->synchronize() && audio->synchronize() && audio->isVoiceDrained(handle)
		&& audio->getVoiceBufferedState(handle, buffers, bytes) && !buffers && !bytes,
		"the replacement empties the scan range again");
	XAudio2AudioCompletion completion;
	for (unsigned i : {1U, 0U, 2U, 3U})
		check(audio->tryPopCompletion(handle, completion) && completion.generation == (i == 3 ? 8U : 7U)
			&& completion.sequence == (i == 3 ? 0U : i), "completion order and generation survive reuse");
	check(!audio->tryPopCompletion(handle, completion), "old token cannot complete the replacement");
	voice->pollResult = E_ABORT;
	check(waitUntil([&]() { return audio->isVoiceFailed(handle); })
		&& audio->getVoiceLastError(handle) == E_ABORT, "empty voices still observe native errors");
}

void testIdleBurst()
{
	auto audio = service(std::make_shared<EngineProbe>());
	check(audio->open(), "idle handoff service opens");
	if (!audio->ownerMetrics().burstEnabled) return; // Restricted process affinity.

	// No producer posts between successful admission and the next idle polls.
	// The first miss must suppress four starts without suppressing callbacks.
	for (unsigned i = 0; i < 6; ++i) {
		XAudio2PcmVoiceHandle handle;
		if (!audio->tryStartSampleVoice(i + 1, 1.0f, handle) || !handle.isValid()) {
			check(false, "idle handoff requires a real voice");
			return;
		}
		const auto passes = audio->ownerMetrics().servicePasses;
		check(waitUntil([&]() { return audio->ownerMetrics().servicePasses >= passes + 3; }),
			"idle periodic callback scans continue after a burst");
		const auto metrics = audio->ownerMetrics();
		check(metrics.transactionAppends == i + 1 && metrics.burstWindows == (i < 5 ? 1U : 2U)
			&& !metrics.burstHits && metrics.burstPauses >= metrics.burstWindows,
			"one idle opportunity per successful start outside the miss cooldown");
		check(audio->destroyVoice(handle), "idle handoff preserves retirement");
	}

	// A fresh, healthy service has no cooldown but shares the worker.
	auto other = service(std::make_shared<EngineProbe>());
	XAudio2PcmVoiceHandle handle;
	check(other->open() && other->tryStartSampleVoice(1, 1.0f, handle) && handle.isValid(),
		"second service starts a real voice");
	const auto before = other->ownerMetrics();
	check(before.burstEnabled && before.transactionAppends == 1
		&& waitUntil([&]() { return other->ownerMetrics().servicePasses >= before.servicePasses + 3; })
		&& !other->ownerMetrics().burstWindows, "multiple services suppress the owner's handoff");
	check(other->destroyVoice(handle), "shared worker retires the second service's voice");
}

void testStartTiming()
{
	namespace fs = std::filesystem;
	const auto pid = std::to_string(GetCurrentProcessId());
	const auto directory = "voice-start-test-" + pid;
	if (!fs::create_directory(directory)) {
		check(false, "create a fresh diagnostics directory");
		return;
	}
	check(SetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", directory.c_str()) != FALSE
		&& SetEnvironmentVariableA("RTS_VOICE_START_TIMING", "1") != FALSE, "select sample startup timings");
	auto probe = std::make_shared<EngineProbe>();
	probe->createLatch.release = false;
	auto audio = service(probe);
	check(audio->open(), "timed service opens");
	XAudio2PcmVoiceHandle first, second;
	std::thread producer([&]() { audio->tryStartSampleVoice(1, 1, first); });
	check(waitUntil([&]() { return probe->createLatch.entered.load(); }), "first CREATE reaches backend");
	std::thread contender([&]() { audio->tryStartSampleVoice(2, 1, second); });
	check(waitUntil([&]() { return audio->ownerMetrics().transactionRequests == 2; }),
		"second CREATE is enqueued with a private reply");
	std::this_thread::sleep_for(std::chrono::milliseconds(4));
	probe->createLatch.release = true;
	producer.join();
	contender.join();
	check(first.isValid() && second.isValid() && audio->synchronize(), "timing preserves both real handles");
	check(fs::is_empty(directory), "no diagnostics are written during playback");
	audio.reset();

	const auto suffix = pid + "-0.csv";
	const auto path = fs::path(directory) / ("voice-start-" + suffix);
	std::ifstream input(path);
	std::string line;
	LARGE_INTEGER hz {};
	QueryPerformanceFrequency(&hz);
	check(std::getline(input, line) && line.find("qpc_frequency=" + std::to_string(hz.QuadPart)) != std::string::npos
		&& std::getline(input, line) && line.starts_with("request,producer_tid,owner_tid,"), "startup CSV clock and header");
	bool backend = false, queued = false;
	while (std::getline(input, line) && !line.starts_with("#")) {
		for (char &c : line) if (c == ',') c = ' ';
		std::istringstream row(line);
		unsigned request, producerId, ownerId, backlog;
		LONGLONG begin, post, pop, before, after, publish, resume;
		int parked, created, appended;
		if (!(row >> request >> producerId >> ownerId >> backlog >> begin >> post >> pop >> before
			>> after >> publish >> resume >> parked >> created >> appended)) {
			check(false, "complete sample timing row");
			continue;
		}
		check(producerId && ownerId && producerId != ownerId && created && !appended
			&& begin <= post && post <= pop && pop <= before && before <= after
			&& after <= publish && publish <= resume, "ordered cross-thread timestamps and real CREATE status");
		if (request == 1) backend = parked >= 0 && after - before >= hz.QuadPart / 1000;
		if (request == 2) queued = parked == -1 && pop - post >= hz.QuadPart / 1000;
	}
	check(backend && queued && line.starts_with("# end,slow=2,retained=2,dropped=0"),
		"blocked creation and queued private reply remain distinguishable");
	input.close();
	check(SetEnvironmentVariableA("RTS_VOICE_START_TIMING", nullptr) != FALSE
		&& SetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", nullptr) != FALSE, "restore diagnostics options");
	fs::remove(path);
	fs::remove(fs::path(directory) / ("voice-stream-" + suffix));
	fs::remove(directory);
}

void testSampleTransactions(bool burst, bool latch)
{
	auto probe = std::make_shared<EngineProbe>();
	probe->failNextCreate = true;
	auto audio = service(probe);
	check(audio->open(), "transaction service opens");
	XAudio2PcmVoiceHandle handle;
	check(!audio->tryStartSampleVoice(7, 0.0f, handle) && !handle.isValid(),
		"unsupported pitch leaves the complete original path available");
	check(audio->tryStartSampleVoice(7, 1.5f, handle) && !handle.isValid()
		&& audio->getLastError() == E_ACCESSDENIED, "failed creation never returns a speculative handle");
	check(audio->tryStartSampleVoice(7, 1.5f, handle) && handle.isValid(),
		"the next transaction waits for a real voice");
	if (!handle.isValid()) return;
	auto voice = probe->voice(0);
	auto stale = pcm(6, 0);
	auto valid = pcm(7, 0);
	check(audio->submitRetained(handle, stale) == AudioPcmSubmitResult::FAILED &&
		audio->submitRetained(handle, valid) == AudioPcmSubmitResult::ACCEPTED &&
		audio->serviceVoice(handle) && audio->synchronize(), "reset generation precedes all PCM");
	check(voice->submitted() == 1 && voice->maximumPitch == 1.5f
		&& voice->pitchesAtSubmit == std::vector<float>({1.5f}),
		"native frequency ratio is applied before the first submission");
	const auto metrics = audio->ownerMetrics();
	check(metrics.transactionRequests == 2 && metrics.transactionClaims == 2 && metrics.transactionAppends == 1
		&& metrics.transactionParks <= 2 && metrics.transactionExtensions <= 2
		&& metrics.transactionNanoseconds <= metrics.streamedVoiceNanoseconds,
		"only successful creation admits both controls into the active burst");
	DWORD_PTR affinity = 0, system = 0;
	unsigned processors = 0;
	if (GetProcessAffinityMask(GetCurrentProcess(), &affinity, &system)) {
		for (; affinity; affinity &= affinity - 1) ++processors;
	}
	check(metrics.burstEnabled == (burst && processors >= 4)
		&& metrics.latchOnly == (latch && !burst && processors >= 4)
		&& (metrics.burstPosts != 0) == (metrics.burstEnabled || metrics.latchOnly)
		&& (metrics.burstEnabled || (!metrics.burstWindows && !metrics.burstPauses && !metrics.burstNanoseconds))
		&& metrics.burstNotifications <= metrics.burstPosts
		&& metrics.burstWindows <= metrics.transactionAppends && metrics.burstHits <= metrics.burstWindows
		&& metrics.burstPauses <= metrics.burstWindows * XAudio2OwnerWake::MaxPauses,
		"only eligible launches use bounded handoffs after successful creation");
	check(audio->destroyVoice(handle) && voice->destroyed, "transaction voice retires on the same owner");

	auto failed = std::make_shared<EngineProbe>();
	failed->volumeResult = E_ABORT;
	auto failedAudio = service(failed);
	check(failedAudio->open() && failedAudio->tryStartSampleVoice(9, 0.75f, handle)
		&& !handle.isValid() && !failedAudio->ownerMetrics().transactionAppends
		&& failed->voice(0)->destroyed && failedAudio->getLastError() == E_ABORT,
		"failure during the native capability probe falls through to the original cleanup");

	// Isolate the failing starter. Otherwise multiple services would
	// suppress the handoff independently of the native control failure.
	failedAudio.reset();
	audio.reset();
	auto rejected = std::make_shared<EngineProbe>();
	rejected->pitchResult = E_ACCESSDENIED;
	auto pitchAudio = service(rejected);
	check(pitchAudio->open() && pitchAudio->tryStartSampleVoice(11, 0.75f, handle)
		&& handle.isValid() && pitchAudio->synchronize() && pitchAudio->isVoiceFailed(handle)
		&& pitchAudio->getVoiceLastError(handle) == E_ACCESSDENIED,
		"the native pitch error remains terminal after real creation and control admission");
	const auto failedStart = pitchAudio->ownerMetrics();
	check(pitchAudio->isOpen() && failedStart.burstEnabled == metrics.burstEnabled
		&& failedStart.transactionAppends == 1
		&& waitUntil([&]() { return pitchAudio->ownerMetrics().servicePasses >= failedStart.servicePasses + 3; })
		&& !pitchAudio->ownerMetrics().burstWindows, "voice-only failure cancels the armed handoff");
	auto blocked = pcm(11, 0);
	check(pitchAudio->submitRetained(handle, blocked) == AudioPcmSubmitResult::FAILED
		&& !pitchAudio->destroyVoice(handle) && rejected->voice(0)->destroyed,
		"a failed starter accepts no more PCM and still quiesces its callbacks");
}

void testTransactionQueueWrap()
{
	constexpr auto capacity = XAudio2AudioServiceOwner::MAX_COMMANDS;
	auto probe = std::make_shared<EngineProbe>();
	auto audio = service(probe);
	check(audio->open(), "ring service opens");
	const auto active = audio->createVoice();
	const auto retiring = audio->createVoice();
	if (!active.isValid() || !retiring.isValid()) {
		check(false, "ring fixture has two native voices");
		return;
	}
	auto old = probe->voice(1);
	old->destroyLatch.release = false;
	XAudio2AudioService::VoiceRetirements group(audio.get());
	// OPEN, two CREATEs, uncoalesced SERVICEs, STOP and DESTROY leave
	// exactly two slots before wrap. Hold DESTROY outside the queue lock.
	for (std::size_t used = 3; used < capacity - 4; ++used)
		check(audio->serviceVoice(active), "position the FIFO cursor");
	if (!group.tryRetire(retiring) || !waitUntil([&]() { return old->destroyEntered.load(); })) {
		old->destroyLatch.release = true;
		check(false, "retirement reaches native destroy");
		return;
	}
	check(audio->ownerMetrics().commands == capacity - 2, "destroy blocks at the planned queue slot");
	for (std::size_t i = 0; i < capacity; ++i)
		check(audio->serviceVoice(active), "fill the FIFO while destroy waits");
	bool handled = false;
	XAudio2PcmVoiceHandle next;
	std::thread starter([&]() { handled = audio->tryStartSampleVoice(17, 1.25f, next); });
	check(waitUntil([&]() { return audio->ownerMetrics().queueWaits == 1; })
		&& !audio->ownerMetrics().transactionRequests, "full FIFO delays CREATE admission");
	old->destroyLatch.release = true;
	starter.join();
	check(group.drain() && old->destroyed && handled && next.isValid()
		&& next.index == retiring.index && next != retiring && !audio->isVoiceOpen(retiring),
		"the new generation waits for native teardown before reusing its slot");
	if (!next.isValid()) return;

	// The backlog adds exactly one revolution. CREATE occupies capacity-2,
	// RESET capacity-1 and FREQUENCY slot zero, with no reused reply.
	check(audio->synchronize(), "wrapped startup controls complete");
	const auto metrics = audio->ownerMetrics();
	check(metrics.commands == 2 * capacity + 2 && metrics.peakQueuedCommands == capacity
		&& metrics.transactionRequests == 1 && metrics.transactionClaims == 1 && metrics.transactionAppends == 1,
		"exactly one RESET and pitch pair follows the backpressured CREATE");
	check(audio->submit(next, pcm(17, 0)) == AudioPcmSubmitResult::ACCEPTED
		&& audio->serviceVoice(next) && audio->synchronize(), "wrapped controls admit the correct PCM generation");
	auto voice = probe->voice(2);
	std::lock_guard<std::mutex> lock(voice->mutex);
	check(voice->pitchesAtSubmit == std::vector<float>({1.25f}), "wrapped pitch precedes the first buffer");
}

void testInterruptedTransaction(bool engineFailure)
{
	auto probe = std::make_shared<EngineProbe>();
	probe->createLatch.release = false;
	auto audio = service(probe);
	check(audio->open(), "overlap service opens");
	bool handled = false;
	XAudio2PcmVoiceHandle handle;
	std::thread starter([&]() { handled = audio->tryStartSampleVoice(7, .75f, handle); });
	if (!waitUntil([&]() { return probe->createLatch.entered.load(); })) {
		probe->createLatch.release = true;
		starter.join();
		check(false, "CREATE reaches the backend");
		return;
	}
	std::thread closer;
	if (engineFailure) {
		probe->critical(E_ABORT);
	} else {
		closer = std::thread([&]() { audio->shutdown(); });
		check(waitUntil([&]() { return audio->state() == XAudio2AudioServiceState::QUIESCING; }),
			"shutdown closes admission before CREATE completes");
	}
	probe->createLatch.release = true;
	starter.join();
	if (engineFailure) {
		check(audio->state() == XAudio2AudioServiceState::FAILED && audio->getLastError() == E_ABORT
			&& audio->processPendingFailure() && !audio->processPendingFailure(),
			"critical failure during native creation is published once before returning");
		audio->shutdown();
	} else {
		closer.join();
	}
	check(handled && !handle.isValid() && audio->state() == XAudio2AudioServiceState::CLOSED
		&& probe->closes == 1 && probe->voice(0)->destroyed,
		"shutdown owns the interrupted creation and leaves no live handle");
	check(audio->tryStartSampleVoice(8, .75f, handle) && !handle.isValid(),
		"closed service reports terminal rejection without retrying CREATE");
	const auto metrics = audio->ownerMetrics();
	check(metrics.transactionRequests == 1 && metrics.transactionClaims == 1 && !metrics.transactionAppends,
		"no startup controls cross the shutdown barrier");
	check(audio->open() && audio->tryStartSampleVoice(9, 1.25f, handle) && handle.isValid()
		&& audio->synchronize() && audio->ownerMetrics().transactionAppends == 1 && audio->destroyVoice(handle),
		"reopen starts with a usable reply slot and fresh command admission");
}

void testContendedSampleTransactions()
{
	// Restrict only this test process, when permitted. Four producers and
	// a worker must make progress even on one logical processor.
	DWORD_PTR previous = 0, system = 0;
	const bool pinned = GetProcessAffinityMask(GetCurrentProcess(), &previous, &system)
		&& previous && SetProcessAffinityMask(GetCurrentProcess(), previous & (~previous + 1));
	auto probe = std::make_shared<EngineProbe>();
	probe->createLatch.release = false;
	auto audio = service(probe);
	check(audio->open(), "contended transaction service opens");
	constexpr unsigned callers = 4;
	XAudio2PcmVoiceHandle handles[callers];
	std::thread threads[callers];
	std::atomic<unsigned> returned { 0 };
	for (unsigned i = 0; i != callers; ++i) {
		threads[i] = std::thread([&, i]() {
			if (audio->tryStartSampleVoice(i + 1, 0.75f, handles[i])) ++returned;
		});
		if (!i) check(waitUntil([&]() { return probe->createLatch.entered.load(); }),
			"first transaction owns the blocked backend");
	}
	check(waitUntil([&]() { return audio->ownerMetrics().transactionRequests == callers; })
		&& returned == 0, "no producer reports success before the actual backend returns");
	probe->createLatch.release = true;
	for (auto &thread : threads) thread.join();
	if (pinned) check(SetProcessAffinityMask(GetCurrentProcess(), previous) != FALSE, "restore test affinity");
	const auto metrics = audio->ownerMetrics();
	check(returned == callers && metrics.transactionClaims == 1 && !metrics.transactionAppends
		&& (!pinned || (!metrics.transactionExtensions && !metrics.burstEnabled && !metrics.burstWindows)),
		"a busy FIFO retains private replies and admits no owner-side control pair");
	for (unsigned i = 0; i != callers; ++i) {
		auto chunk = pcm(i + 1, 0);
		check(handles[i].isValid() && audio->submitRetained(handles[i], chunk) == AudioPcmSubmitResult::ACCEPTED
			&& audio->serviceVoice(handles[i]), "fallback restores the correct caller's generation");
	}
	check(audio->synchronize(), "concurrent transactions reach their native voices");
	for (unsigned i = 0; i != callers; ++i) {
		check(audio->destroyVoice(handles[i]), "each private voice is retired exactly once");
	}
}
#endif

#if defined(_WIN64)
// Take the snapshot after all callers have joined. Admitted replies may be
// counted before their wait has finished while a producer is still active.
void checkFenceCosts(const XAudio2AudioOwnerMetrics &metrics)
{
	auto waits = metrics.streamedVoiceReplies + metrics.retirementWaits;
	auto nanos = metrics.streamedVoiceNanoseconds + metrics.retirementWaitNanoseconds;
	for (const auto &cost : {metrics.openCost, metrics.shutdownCost, metrics.releaseCost,
			metrics.syncCost, metrics.privateCreateCost, metrics.privateDestroyCost}) {
		waits += cost.count;
		nanos += cost.nanoseconds;
	}
	check(waits == metrics.fenceWaits && nanos == metrics.fenceWaitNanoseconds
		&& metrics.replacementWaits <= metrics.retirementWaits
		&& metrics.replacementWaitNanoseconds <= metrics.retirementWaitNanoseconds,
		"completed fence costs reconcile without counting replacements or transactions twice");
}
#endif

void testVoiceFenceReplies(bool direct, bool shortReplies = false, bool stream = false)
{
	auto probe = std::make_shared<EngineProbe>();
	probe->failNextCreate = true;
	auto audio = service(probe);
	check(audio->open() && !audio->createVoice().isValid() && audio->getLastError() == E_ACCESSDENIED,
		"creation fence reports the original backend failure");
	const auto handle = audio->createVoice();
	auto voice = probe->voice(0);
	check(handle.isValid() && audio->resetVoice(handle, 7)
		&& audio->submit(handle, pcm(7, 0)) == AudioPcmSubmitResult::ACCEPTED
		&& audio->serviceVoice(handle) && audio->synchronize(), "retry owns a live callback");

	Latch held;
	held.release = false;
	std::thread callback([&]() { voice->complete(0, &held); });
	check(waitUntil([&]() { return held.entered.load(); }), "hold the final callback during teardown");
	const auto before = audio->ownerMetrics();
	std::atomic<bool> destroyed { false }, created { false };
	std::thread closer([&]() { destroyed = audio->destroyVoice(handle); });
	check(waitUntil([&]() { return voice->destroyEntered.load(); }), "destroy waits for callback quiescence");
	XAudio2PcmVoiceHandle next;
	std::thread opener([&]() { next = audio->createVoice(); created = true; });
	check(waitUntil([&]() { return audio->ownerMetrics().fenceWaits == before.fenceWaits + 2; })
		&& !created && !destroyed && audio->ownerMetrics().voiceEventWaits == (direct ? 3U : 0U),
		"overlapping create cannot steal a blocked destroy reply");
#if defined(_WIN64)
	check(audio->ownerMetrics().voiceReplyClaims == (shortReplies ? 3U : 0U),
		"only dequeued voice commands are eligible while the next create is blocked");
#else
	(void)shortReplies;
	(void)stream;
#endif
	held.release = true;
	callback.join();
	closer.join();
	opener.join();
	check(destroyed && voice->destroyed && next.isValid() && next.index == handle.index
		&& next != handle && !audio->isVoiceOpen(handle), "FIFO reuse follows actual native teardown");
	auto replacement = probe->voice(1);
	{
		std::lock_guard<std::mutex> lock(replacement->callbackMutex);
		if (replacement->callback) replacement->callback->OnVoiceError(nullptr, E_ABORT);
	}
	check(!audio->destroyVoice(next) && replacement->destroyed && audio->getLastError() == E_ABORT
		&& !audio->isVoiceOpen(next), "failed destruction still retires its generation");
	check(audio->createVoice().isValid(), "failed reply cannot leak through a reused wake");
#if defined(_WIN64)
	const auto metrics = audio->ownerMetrics();
	checkFenceCosts(metrics);
	check(metrics.openCost.count == 1 && metrics.syncCost.count == 1
		&& metrics.privateCreateCost.count == (stream ? 1U : 4U)
		&& metrics.privateDestroyCost.count == (stream ? 0U : 2U),
		"private replies include failed calls and the competing create");
	// Five lifecycle calls get the reusable slot. The create concurrent
	// with blocked teardown must use its original independent stack fence.
	check(metrics.streamedVoiceReplies == (stream ? 5U : 0U) &&
		metrics.streamedVoiceParks <= metrics.streamedVoiceReplies &&
		metrics.streamedVoiceNanoseconds <= metrics.fenceWaitNanoseconds,
		"single-waiter reply reuse preserves concurrency and timing accounting");
	check(metrics.voiceReplyClaims == (shortReplies ? 6U : 0U)
		&& metrics.shortVoiceReplies <= metrics.voiceReplyExtensions
		&& metrics.voiceReplyExtensions <= metrics.voiceReplyClaims,
		"short replies preserve one claim per lifecycle command including failures");
#endif
	audio.reset();
	check(probe->voice(2)->destroyed && probe->closes == 1 && !probe->wrongThread,
		"release drains the last voice on the registered owner");
}

#if defined(_WIN64)
void testVoiceRetirements()
{
	auto probe = std::make_shared<EngineProbe>();
	auto audio = service(probe);
	check(audio->open(), "retirement service opens");
	const auto first = audio->createVoice();
	const auto second = audio->createVoice();
	const auto third = audio->createVoice();
	auto voice = probe->voice(0);
	auto failed = probe->voice(1);
	auto last = probe->voice(2);
	check(audio->resetVoice(first, 7) && audio->submit(first, pcm(7, 0)) == AudioPcmSubmitResult::ACCEPTED
		&& audio->serviceVoice(first) && audio->synchronize(), "retirement owns a live PCM callback");

	Latch held;
	held.release = false;
	std::thread callback([&]() { voice->complete(0, &held); });
	check(waitUntil([&]() { return held.entered.load(); }), "hold PCM callback through grouped stop");
	XAudio2AudioService::VoiceRetirements group(audio.get());
	check(group.tryRetire(first) && waitUntil([&]() { return voice->destroyEntered.load(); }),
		"first destroy begins immediately without waiting for the group");
	std::size_t buffers = 0, bytes = 0;
	check(!group.tryRetire(first) && !audio->setVoiceVolume(first, .25f)
		&& audio->getVoiceBufferedState(first, buffers, bytes) && buffers == 1 && bytes == 256,
		"retiring handle rejects new controls but retains in-flight PCM");
	check(group.tryRetire(second) && group.tryRetire(third) && !failed->destroyEntered && !last->destroyEntered,
		"independent requests enter the FIFO behind a blocked callback");
	{
		std::lock_guard<std::mutex> lock(failed->callbackMutex);
		if (failed->callback) failed->callback->OnVoiceError(nullptr, E_ABORT);
	}
	std::atomic<bool> done { false };
	bool result = true;
	std::thread waiter([&]() { result = group.drain(); done = true; });
	check(waitUntil([&]() { return audio->ownerMetrics().retirementWaits == 1; })
		&& !done && !voice->destroyed, "one wait covers every callback barrier");
	held.release = true;
	callback.join();
	waiter.join();
	const auto metrics = audio->ownerMetrics();
	checkFenceCosts(metrics);
	check(metrics.retirementWaits == 1 && !metrics.replacementWaits,
		"one terminal wait covers the blocked callback");
	check(!result && voice->destroyed && failed->destroyed && last->destroyed
		&& audio->getLastError() == E_ABORT && metrics.retirementGroupFailures == 1
		&& metrics.retirementGroups == 1 && metrics.batchedRetirements == 3,
		"middle failure survives a successful tail without abandoning any generation");
	const auto next = audio->createVoice();
	check(next.isValid() && next.index == first.index && next != first && !group.tryRetire(first)
		&& group.tryRetire(next) && group.drain() && probe->voice(3)->destroyed,
		"reuse checks generations and starts a fresh reply after failure");
	const auto finalHandle = audio->createVoice();
	{
		XAudio2AudioService::VoiceRetirements scope(audio.get());
		check(scope.tryRetire(finalHandle), "scope accepts a final independent voice");
	}
	check(probe->voice(4)->destroyed && !audio->isVoiceOpen(finalHandle),
		"scope exit cannot strand a stack reply or a live voice");
	const auto teardown = audio->createVoice();
	check(group.tryRetire(teardown), "submit one last pair before releasing the service");
	audio.reset();
	check(group.drain() && probe->voice(5)->destroyed && !group.tryRetire(teardown)
		&& !probe->wrongThread && probe->closes == 1,
		"service release drains queued work and leaves the reply safe to consume");
}
#endif

void testCompletionDuringPoll(bool packed)
{
	auto probe = std::make_shared<EngineProbe>();
	auto audio = service(probe);
	check(audio->open(), "polling service opens");
	const auto handle = audio->createVoice();
	auto voice = probe->voice(0);
	check(audio->resetVoice(handle, 9) && audio->submit(handle, pcm(9, 0)) == AudioPcmSubmitResult::ACCEPTED
		&& audio->serviceVoice(handle) && audio->synchronize() && voice->submitted() == 1,
		"an armed voice reaches the backend before the probe");
	check((audio->ownerMetrics().packedVoicePolls != 0) == packed, "requested owner polling path runs");

	// Finish after this pass has reclaimed slots, then hold the next pass
	// before its publication. The first pass must deliver the callback and
	// played clock, but it must not have reclaimed the completed slot twice.
	voice->nextPoll.release = false;
	voice->completeDuringPoll = true;
	check(audio->serviceVoice(handle) && waitUntil([&]() { return voice->nextPoll.entered.load(); }),
		"an idle owner continues probing after the in-service callback");
	XAudio2AudioCompletion completion;
	std::size_t buffers = 0, bytes = 0;
	std::int64_t sample = -1;
	check(audio->tryPopCompletion(handle, completion) && completion.generation == 9
		&& completion.sequence == 0 && !audio->tryPopCompletion(handle, completion)
		&& audio->getVoicePlayedSample(handle, sample) && sample == 64,
		"the same service pass delivers the completion exactly once");
	check(audio->getVoiceBufferedState(handle, buffers, bytes) && buffers == 1 && bytes == 256
		&& !audio->isVoiceDrained(handle), "completed slot stays charged through its callback pass");
	voice->pollResult = E_ACCESSDENIED;
	voice->nextPoll.release = true;
	check(audio->synchronize() && audio->isVoiceFailed(handle)
		&& audio->getVoiceLastError(handle) == E_ACCESSDENIED
		&& audio->getVoiceBufferedState(handle, buffers, bytes) && buffers == 0 && bytes == 0
		&& !audio->isVoiceDrained(handle) && !audio->canVoiceAccept(handle, 0),
		"next service reclaims the slot and publishes the independent backend failure");
}

void testSparseVoicePolling()
{
	auto probe = std::make_shared<EngineProbe>();
	auto audio = service(probe);
	check(audio->open(), "sparse voice service opens");
	const auto first = audio->createVoice();
	const auto surviving = audio->createVoice();
	check(audio->destroyVoice(first), "destroy leaves an empty slot before a live voice");
	check(audio->resetVoice(surviving, 7)
		&& audio->submit(surviving, pcm(7, 0)) == AudioPcmSubmitResult::ACCEPTED,
		"surviving voice accepts its own generation");
	audio->serviceVoices();
	check(audio->synchronize() && probe->voice(1)->submitted() == 1,
		"bulk service reaches an armed voice past the empty slot");

	// No command or fence follows this callback. Only the owner's pump can
	// deliver the completion to the producer.
	probe->voice(1)->complete(0);
	XAudio2AudioCompletion completion;
	check(waitUntil([&]() { return audio->tryPopCompletion(completion); })
		&& completion.voice == surviving && completion.generation == 7,
		"idle polling delivers the correct voice and generation");
	const auto replacement = audio->createVoice();
	check(replacement.index == first.index && replacement != first && !audio->serviceVoice(first),
		"recycling an empty slot keeps stale service requests out");
	check(audio->resetVoice(replacement, 8)
		&& audio->submit(replacement, pcm(8, 0)) == AudioPcmSubmitResult::ACCEPTED
		&& audio->synchronize() && probe->voice(2)->submitted() == 0,
		"recycled slots do not inherit the previous bulk service request");
	auto voice = probe->voice(1);
	{
		std::lock_guard<std::mutex> lock(voice->callbackMutex);
		if (voice->callback) voice->callback->OnVoiceError(nullptr, E_ABORT);
	}
	check(waitUntil([&]() { return audio->isVoiceFailed(surviving)
			&& audio->getVoiceLastError(surviving) == E_ABORT; })
		&& !audio->isVoiceDrained(surviving) && !audio->canVoiceAccept(surviving, 0)
		&& !audio->isVoiceFailed(replacement),
		"idle polling publishes callback failure only on the affected voice");
}

void testProcessOwnerAndMovieRouting()
{
	auto gameProbe = std::make_shared<EngineProbe>();
	auto videoProbe = std::make_shared<EngineProbe>();
	{
		auto game = service(gameProbe);
		auto video = service(videoProbe);
		check(game->open() && video->open(), "two logical services open on the shared execution owner");
		const auto gameVoice = game->createVoice(3.5f);
		const auto videoVoice = video->createVoice();
		XAudio2MoviePcmSink movie(*game); // Intentionally shares a logical service with a game voice.
		check(movie.isReady(), "movie voice is ready on shared owner");
		game->resetVoice(gameVoice, 7);
		video->resetVoice(videoVoice, 9);
		movie.reset(11);
		check(movie.canAccept(2), "movie reset settles before the bounded first-frame decode loop");
		AudioPcmChunk owned = pcm(7, 0, 41);
		check(game->submit(gameVoice, std::move(owned)) == AudioPcmSubmitResult::ACCEPTED,
			"game PCM is moved into an owned command");
		owned.data.assign(256, 99);
		game->setVoiceVolume(gameVoice, .37f);
		game->setVoiceFrequencyRatio(gameVoice, 3.25f);
		XAudio2SpatializationPose listener, emitter;
		emitter.position[2] = 20;
		game->setVoiceSpatialization(gameVoice, listener, emitter);
		check(game->synchronize(), "pending PCM can be fenced without submitting it before controls");
		check(gameProbe->voice(0)->submitted() == 0, "native submission waits for explicit service boundary");
		check(video->submit(videoVoice, pcm(9, 0)) == AudioPcmSubmitResult::ACCEPTED
			&& movie.submit(pcm(11, 0)) == AudioPcmSubmitResult::ACCEPTED, "overlapping movie PCM is admitted");
		game->serviceVoice(gameVoice);
		video->serviceVoice(videoVoice);
		movie.setOutputGain(.6);
		movie.service();
		check(game->synchronize() && video->synchronize(), "both clients reach their native service fences");
		{
			const auto voice = gameProbe->voice(0);
			std::lock_guard<std::mutex> lock(voice->mutex);
			check(voice->firstBytes.size() == 1 && voice->firstBytes[0] == 41,
				"producer mutation does not alter moved PCM storage");
			check(voice->maximumPitch == 3.5f && voice->pitchesAtSubmit[0] == 3.25f,
				"authored pitch above two reaches source creation and first submission");
			check(voice->gainsAtSubmit[0] == .37f && voice->matrices == 1,
				"initial gain and spatial controls precede first submission");
		}
		std::thread callback([&]() {
			gameProbe->voice(0)->complete(0);
			gameProbe->voice(1)->complete(0);
			videoProbe->voice(0)->complete(0);
		});
		callback.join();
		game->synchronize();
		video->synchronize();
		movie.service(); // Must discard only its own PCM completion.
		XAudio2AudioCompletion completion;
		check(game->tryPopCompletion(completion) && completion.voice == gameVoice && completion.generation == 7,
			"movie servicing preserves the game's completion for game-owner publication");
		check(video->tryPopCompletion(completion) && completion.voice == videoVoice && completion.generation == 9,
			"another logical service retains its completion on the same execution thread");
		check(!game->tryPopCompletion(completion), "only the movie handle's completion is discarded");
		check(game->ownerMetrics().sharedOwner && !game->ownerMetrics().forcedSerial,
			"shared owner is not reported as a serial fallback");
		movie.close();
		game->shutdown();
		video->shutdown();
	}
	check(gameProbe->owner == videoProbe->owner && gameProbe->owner != std::this_thread::get_id(),
		"game and movie engines use one process-wide native thread distinct from game owner");
	check(!gameProbe->wrongThread && !videoProbe->wrongThread
		&& gameProbe->destructors == 1 && videoProbe->destructors == 1,
		"every backend operation and destructor remains on that owner");
}

void testOverlapAndBoundedPressure()
{
	auto probe = std::make_shared<EngineProbe>();
	auto audio = service(probe);
	check(audio->open(), "pressure service opens");
	const auto handle = audio->createVoice();
	audio->resetVoice(handle, 1);
	auto voice = probe->voice(0);
	voice->submitLatch.release = false;
	check(audio->submit(handle, pcm(1, 0)) == AudioPcmSubmitResult::ACCEPTED, "blocked native PCM is admitted");
	audio->serviceVoice(handle);
	check(waitUntil([&]() { return voice->submitLatch.entered.load(); }), "native owner reaches deliberately blocked backend");
	// These ordinary calls must finish while native submission is still blocked.
	check(audio->isVoiceOpen(handle) && audio->setVoiceVolume(handle, .4f),
		"cached status and asynchronous control overlap a blocked native submission");
	for (std::size_t index = 1; index < XAudio2AudioServiceOwner::MAX_COMMANDS; ++index) {
#if defined(_WIN64)
		if (index + 1 == XAudio2AudioServiceOwner::MAX_COMMANDS) {
			XAudio2AudioService::SpatialUpdates updates(audio.get());
			check(updates && !updates.tryPost(handle, {}, {}, .2f, false)
				&& !updates.tryPost(handle, {}, {}, .2f, true)
				&& audio->ownerMetrics().streamedSpatialUpdates == 0,
				"one free slot does not admit a partial pose, gain or service group");
			XAudio2AudioService::VoiceRetirements group(audio.get());
			check(group && !group.tryRetire(handle) && audio->ownerMetrics().batchedRetirements == 0,
				"one free slot does not admit half a retirement or invalidate the handle");
		}
#endif
		check(index % 2 ? audio->pauseVoice(handle) : audio->resumeVoice(handle), "mandatory control enters bounded queue");
	}
	std::atomic<bool> backpressureReturned { false };
	std::thread producer([&]() {
		audio->setVoiceVolume(handle, .25f);
		backpressureReturned.store(true, std::memory_order_release);
	});
	check(waitUntil([&]() { return audio->ownerMetrics().queueWaits != 0; }), "full control queue applies observable backpressure");
	check(!backpressureReturned.load(), "mandatory control is not silently discarded under queue pressure");
	bool fenced = false;
	std::thread blockedFence([&]() { fenced = audio->synchronize(); });
	check(waitUntil([&]() { return audio->ownerMetrics().queueWaits >= 2; }),
		"a fence and a control both wait for capacity in the same full ring");
	AudioPcmChunk rejected = pcm(1, 1);
	check(audio->submit(handle, std::move(rejected)) == AudioPcmSubmitResult::DROPPED && rejected.data.empty(),
		"bounded submission rejects and consumes input when its queue is full");
	AudioPcmChunk retained = pcm(1, 2, 91);
	const std::vector<std::uint8_t> retainedBytes = retained.data;
	check(audio->submitRetained(handle, retained) == AudioPcmSubmitResult::DROPPED
		&& retained.data == retainedBytes && retained.sequence == 2,
		"retryable bounded submission retains PCM and sequence when its queue is full");
	voice->submitLatch.release = true;
	producer.join();
	blockedFence.join();
	check(fenced && audio->synchronize(), "capacity wake and private fence wake both make progress");
	const auto metrics = audio->ownerMetrics();
	check(metrics.peakQueuedCommands == XAudio2AudioServiceOwner::MAX_COMMANDS
		&& metrics.queueWaitNanoseconds != 0 && metrics.rejectedSubmissions == 2,
		"queue saturation, wait cost and both rejection paths are measured");
	{
		std::lock_guard<std::mutex> lock(voice->mutex);
		check(voice->gain == .25f, "backpressured final gain is eventually applied in order");
	}
	voice->complete(0);
	// The alternating saturation controls end paused. Resume explicitly so
	// retained-submit checks exercise playback, not intentional pause behavior.
	check(audio->resumeVoice(handle) && audio->synchronize(), "pressure voice resumes before retained PCM retry");
	check(audio->submitRetained(handle, retained) == AudioPcmSubmitResult::ACCEPTED
		&& retained.data.empty(), "retained PCM is accepted after owner progress without re-decoding");
	audio->serviceVoice(handle);
	check(audio->synchronize(), "retained PCM reaches the native voice after retry");
	{
		std::lock_guard<std::mutex> lock(voice->mutex);
		check(voice->firstBytes.size() >= 2 && voice->firstBytes[1] == 91,
			"retry submits the original retained PCM bytes");
	}
	voice->complete(1);
	audio->synchronize();
	audio->discardCompletions();
	for (std::size_t index = 0; index < XAudio2PcmVoice::SLOT_COUNT; ++index)
		check(audio->submit(handle, pcm(1, index + 1)) == AudioPcmSubmitResult::ACCEPTED, "voice reserves one bounded PCM slot");
	check(!audio->canVoiceAccept(handle, 1)
		&& audio->submit(handle, pcm(1, 20)) == AudioPcmSubmitResult::DROPPED,
		"command-side reservations cannot overbook the native eight-slot voice");
	audio->shutdown();
	AudioPcmChunk terminal = pcm(1, 21);
	check(audio->submitRetained(handle, terminal) == AudioPcmSubmitResult::FAILED
		&& terminal.data.empty(), "terminal service failure consumes retained PCM and fails playback");
}

void testConcurrentFencesAndGainBarriers()
{
	auto probe = std::make_shared<EngineProbe>();
	auto audio = service(probe);
	check(audio->open(), "concurrent fence service opens");
	const auto handle = audio->createVoice();
	auto voice = probe->voice(0);
	voice->submitLatch.release = false;
	check(audio->resetVoice(handle, 1)
		&& audio->submit(handle, pcm(1, 0)) == AudioPcmSubmitResult::ACCEPTED
		&& audio->serviceVoice(handle)
		&& waitUntil([&]() { return voice->submitLatch.entered.load(); }),
		"the owner is held outside the mailbox while servicing the first buffer");
	const auto before = audio->ownerMetrics();
	check(audio->setVoiceVolume(handle, .25f) && audio->setVoiceVolume(handle, .5f)
		&& audio->submit(handle, pcm(1, 1)) == AudioPcmSubmitResult::ACCEPTED
		&& audio->setVoiceVolume(handle, .5f) && audio->serviceVoice(handle)
		&& audio->ownerMetrics().coalescedControls == before.coalescedControls + 1,
		"adjacent gains coalesce while identical gains separated by PCM remain distinct");

	std::atomic<unsigned int> passed { 0 }, returned { 0 };
	constexpr unsigned int callers = 4;
	std::thread waiters[callers];
	for (auto &waiter : waiters) {
		waiter = std::thread([&]() {
			if (audio->synchronize()) ++passed;
			++returned;
		});
	}
	check(waitUntil([&]() { return audio->ownerMetrics().fenceWaits == before.fenceWaits + callers; })
		&& returned.load() == 0, "no fence passes a stalled owner or another producer's reply");
	voice->submitLatch.release = true;
	for (auto &waiter : waiters) waiter.join();
	check(passed.load() == callers, "every concurrent stack reply is completed");
	{
		std::lock_guard<std::mutex> lock(voice->mutex);
		check(voice->volumeCalls == 3 && voice->gainsAtSubmit == std::vector<float>({1.0f, .5f}),
			"both post-PCM gains reach the backend and the second buffer starts at the authored gain");
		voice->volumeResult = E_ACCESSDENIED;
	}
	check(audio->setVoiceVolume(handle, .5f) && audio->synchronize()
		&& audio->isVoiceFailed(handle) && audio->getVoiceLastError(handle) == E_ACCESSDENIED,
		"an equal gain after a fence can still report a native device failure");
}

void testOptionalVolumeAndDestroyAdmission()
{
	auto optionalProbe = std::make_shared<EngineProbe>();
	optionalProbe->volumeResult = E_NOTIMPL;
	auto optional = service(optionalProbe);
	check(optional->open(), "optional-volume service opens");
	const auto optionalHandle = optional->createVoice();
	auto optionalVoice = optionalProbe->voice(0);
	{
		std::lock_guard<std::mutex> lock(optionalVoice->mutex);
		check(optionalHandle.isValid() && optionalVoice->volumeCalls == 1,
			"optional volume capability is probed once during voice creation");
	}
	check(!optional->setVoiceVolume(optionalHandle, .5f) && !optional->isVoiceFailed(optionalHandle),
		"unsupported native volume is rejected without failing the voice");
#if defined(_WIN64)
	XAudio2AudioService::SpatialUpdates optionalUpdates(optional.get());
	check(optionalUpdates && !optionalUpdates.tryPost(optionalHandle, {}, {}, .5f, true)
		&& optional->ownerMetrics().streamedSpatialUpdates == 0,
		"optional-volume miss returns the entire update to ordinary admission");
#endif
	{
		std::lock_guard<std::mutex> lock(optionalVoice->mutex);
		check(optionalVoice->volumeCalls == 1,
			"unsupported volume does not perform a synchronous native call per gain update");
	}
	optional->shutdown();

	auto failureProbe = std::make_shared<EngineProbe>();
	auto failure = service(failureProbe);
	check(failure->open(), "volume-failure service opens");
	const auto failureHandle = failure->createVoice();
	auto failureVoice = failureProbe->voice(0);
	{
		std::lock_guard<std::mutex> lock(failureVoice->mutex);
		failureVoice->volumeResult = E_ACCESSDENIED;
	}
	check(failure->setVoiceVolume(failureHandle, .5f),
		"supported volume remains admitted before asynchronous backend failure");
	check(failure->synchronize() && failure->isVoiceFailed(failureHandle)
		&& failure->getVoiceLastError(failureHandle) == E_ACCESSDENIED,
		"a real native volume failure remains terminal and observable");
	{
		std::lock_guard<std::mutex> lock(failureVoice->mutex);
		check(failureVoice->volumeCalls == 2,
			"real volume failure follows the one creation probe with one queued call");
	}
	failure->shutdown();

#if defined(_WIN64)
	auto streamProbe = std::make_shared<EngineProbe>();
	auto stream = service(streamProbe);
	check(stream->open(), "spatial stream service opens");
	const auto streamHandle = stream->createVoice();
	auto streamVoice = streamProbe->voice(0);
	{
		std::lock_guard<std::mutex> lock(streamVoice->mutex);
		streamVoice->volumeResult = E_ACCESSDENIED;
	}
	XAudio2AudioService::SpatialUpdates updates(stream.get());
	check(stream->resetVoice(streamHandle, 3)
		&& stream->submit(streamHandle, pcm(3, 0)) == AudioPcmSubmitResult::ACCEPTED
		&& updates.tryPost(streamHandle, {}, {}, .5f, true) && stream->synchronize()
		&& stream->isVoiceFailed(streamHandle) && stream->getVoiceLastError(streamHandle) == E_ACCESSDENIED
		&& streamVoice->submitted() == 0 && !updates.tryPost(streamHandle, {}, {}, .5f, false),
		"native gain failure is terminal before the following SERVICE can start PCM");
	stream->shutdown();
	checkFenceCosts(stream->ownerMetrics());
	check(stream->ownerMetrics().shutdownCost.count == 1, "explicit shutdown has a separate fence cost");
	check(!updates.tryPost(streamHandle, {}, {}, .5f, true), "closed service rejects stale spatial groups");
#endif

	auto destroyProbe = std::make_shared<EngineProbe>();
	auto destroy = service(destroyProbe);
	check(destroy->open(), "destroy-admission service opens");
	const auto destroyHandle = destroy->createVoice();
	auto destroyVoice = destroyProbe->voice(0);
	check(destroy->setVoiceVolume(destroyHandle, .6f),
		"control preceding destroy is admitted into the FIFO");
	destroyVoice->destroyLatch.release = false;
	std::atomic<bool> destroyResult { false };
	std::thread destroyer([&]() {
		destroyResult.store(destroy->destroyVoice(destroyHandle), std::memory_order_release);
	});
	check(waitUntil([&]() { return destroyVoice->destroyEntered.load(std::memory_order_acquire); }),
		"destroy admission reaches the deliberately gated native backend");
	AudioPcmChunk rejected = pcm(0, 0);
	check(destroy->submit(destroyHandle, std::move(rejected)) == AudioPcmSubmitResult::DROPPED
		&& rejected.data.empty(), "PCM after destroy admission is rejected and consumed");
	check(!destroy->setVoiceVolume(destroyHandle, .25f),
		"control after destroy admission is rejected without reaching the FIFO");
	check(!destroy->destroyVoice(destroyHandle),
		"a second destroy is rejected while the first destroy is pending");
	destroyVoice->destroyLatch.release = true;
	destroyer.join();
	check(destroyResult.load(std::memory_order_acquire) && destroyVoice->destroyed
		&& !destroy->isVoiceOpen(destroyHandle),
		"the admitted destroy completes and invalidates its handle");
	{
		std::lock_guard<std::mutex> lock(destroyVoice->mutex);
		check(destroyVoice->volumeCalls == 2 && destroyVoice->gain == .6f,
			"commands admitted before destroy retain FIFO order and execute");
	}
	destroy->shutdown();
}

void testHealthyVoiceEngineFailure()
{
	// No prior submission error may have latched the service failure hint.
	auto probe = std::make_shared<EngineProbe>();
	auto audio = service(probe);
	check(audio->open(), "engine failure fixture opens");
	const auto handle = audio->createVoice();
	check(handle.isValid() && audio->isVoiceOpen(handle) && !audio->isVoiceFailed(handle),
		"a healthy voice initially reports no failure");
	probe->critical(E_ABORT);
	audio->synchronize();
	check(audio->state() == XAudio2AudioServiceState::FAILED && audio->isVoiceFailed(handle)
		&& !audio->isVoiceFailed(XAudio2PcmVoiceHandle {}) && audio->processPendingFailure()
		&& !audio->processPendingFailure(), "engine failure reaches a healthy voice exactly once per service");
	audio->shutdown();
}

void testPauseGainGenerationsAndFailure()
{
	auto probe = std::make_shared<EngineProbe>();
	auto audio = service(probe);
	check(audio->open(), "controls service opens");
	const auto handle = audio->createVoice();
	auto voice = probe->voice(0);
	audio->resetVoice(handle, 3);
	audio->pauseVoice(handle);
	audio->submit(handle, pcm(3, 0));
	audio->setVoiceVolume(handle, 0);
	audio->serviceVoice(handle);
	audio->synchronize();
	check(voice->submitted() == 0, "pause before first PCM remains persistent across service passes");
	audio->resumeVoice(handle);
	audio->synchronize();
	check(voice->submitted() == 1, "resume admits the paused PCM");
	{
		std::lock_guard<std::mutex> lock(voice->mutex);
		check(voice->gainsAtSubmit[0] == 0, "mute reaches queued PCM before it starts");
	}
	check(audio->resetVoice(handle, 4), "new generation is admitted");
	check(audio->submit(handle, pcm(3, 1)) == AudioPcmSubmitResult::DROPPED,
		"old producer generation is rejected before native execution");
	check(audio->submit(handle, pcm(4, 0)) == AudioPcmSubmitResult::ACCEPTED,
		"new generation owns separate PCM while the old callback drains");
	audio->setVoiceVolume(handle, .5f);
	audio->serviceVoice(handle);
	voice->complete(0);
	audio->synchronize();
	check(voice->submitted() == 2, "new generation begins after cancelled callback quiescence");
	std::int64_t sample = -1;
	check(!audio->getVoicePlayedSample(handle, sample), "cancelled generation cannot publish the new playback clock");
	voice->complete(1);
	audio->synchronize();
	check(audio->getVoicePlayedSample(handle, sample) && sample == 64, "only current generation advances playback clock");
	check(audio->isVoiceDrained(handle), "callback reclamation drains a healthy voice");
	voice->submitLatch.entered = false;
	voice->submitLatch.release = false;
	check(audio->submit(handle, pcm(4, 1)) == AudioPcmSubmitResult::ACCEPTED
		&& audio->serviceVoice(handle) && waitUntil([&]() { return voice->submitLatch.entered.load(); }),
		"hold the owner during the next backend submission");
	check(audio->resetVoice(handle, 5) && !audio->getVoicePlayedSample(handle, sample)
		&& !audio->isVoiceDrained(handle) && !audio->canVoiceAccept(handle, 0),
		"posting a reset immediately masks the old clock even before the owner executes it");
	voice->submitLatch.release = true;
	std::size_t buffers = 0, bytes = 0;
	check(audio->synchronize() && !audio->getVoicePlayedSample(handle, sample)
		&& !audio->canVoiceAccept(handle, 0) && !audio->isVoiceDrained(handle)
		&& audio->getVoiceBufferedState(handle, buffers, bytes) && buffers == 1 && bytes == 256,
		"cancelled PCM stays charged until the old callback retires");
	voice->complete(2);
	check(audio->synchronize() && audio->isVoiceDrained(handle) && audio->canVoiceAccept(handle, 1)
		&& !audio->getVoicePlayedSample(handle, sample)
		&& audio->getVoiceBufferedState(handle, buffers, bytes) && buffers == 0 && bytes == 0,
		"reset completes without republishing stale samples or retaining PCM bytes");
	check(audio->destroyVoice(handle) && !audio->isVoiceOpen(handle), "destroy fence invalidates the old handle");
	const auto replacement = audio->createVoice();
	check(replacement.index == handle.index && replacement.generation != handle.generation
		&& !audio->setVoiceVolume(handle, 1), "reused voice slots reject stale handles");
	auto failingVoice = probe->voice(1);
	failingVoice->failSubmit = true;
	audio->resetVoice(replacement, 5);
	check(audio->submit(replacement, pcm(5, 0)) == AudioPcmSubmitResult::ACCEPTED, "asynchronous failure starts from accepted PCM");
	audio->serviceVoice(replacement);
	audio->synchronize();
	check(audio->isVoiceFailed(replacement) && audio->getVoiceLastError(replacement) == E_ACCESSDENIED,
		"native submission failure is published terminally instead of losing accepted PCM silently");
	probe->critical(E_ABORT);
	audio->synchronize();
	check(audio->state() == XAudio2AudioServiceState::FAILED && audio->processPendingFailure()
		&& !audio->processPendingFailure(), "engine failure is observed once by the game-side client");
	audio->shutdown();
	check(audio->open(), "fully quiesced failed service can reopen on the same owner");
	check(!audio->isVoiceOpen(replacement), "reopen never revives stale voice handles");
}

void testCallbackShutdownAndOpenFailure()
{
	auto probe = std::make_shared<EngineProbe>();
	auto audio = service(probe);
	check(audio->open(), "callback-shutdown service opens");
	const auto handle = audio->createVoice();
	audio->resetVoice(handle, 1);
	audio->submit(handle, pcm(1, 0));
	audio->serviceVoice(handle);
	audio->synchronize();
	auto voice = probe->voice(0);
	Latch callbackLatch;
	callbackLatch.release = false;
	std::thread callback([&]() { voice->complete(0, &callbackLatch); });
	check(waitUntil([&]() { return callbackLatch.entered.load(); }), "callback is in flight before teardown");
	std::atomic<bool> shutdownFinished { false };
	std::thread closer([&]() { audio->shutdown(); shutdownFinished = true; });
	check(waitUntil([&]() { return voice->destroyEntered.load(); }), "owner enters native callback-quiescing destroy");
	check(!shutdownFinished.load(), "shutdown fence waits for callback quiescence");
	callbackLatch.release = true;
	callback.join();
	closer.join();
	check(shutdownFinished && voice->destroyed && audio->state() == XAudio2AudioServiceState::CLOSED,
		"callback completes before owned memory and handles are released");
	voice->complete(0);
	XAudio2AudioCompletion completion;
	check(!audio->tryPopCompletion(completion), "quiesced callback cannot resurrect a closed completion");
	audio.reset();
	check(!probe->wrongThread && probe->destructors == 1, "failure-safe native destruction is on service owner");
	probe = std::make_shared<EngineProbe>();
	probe->failOpen = true;
	audio = service(probe);
	check(!audio->open() && audio->getLastError() == E_ACCESSDENIED
		&& audio->state() == XAudio2AudioServiceState::CLOSED, "open failure retains original error and closed state");
	check(probe->closes == 1, "partially open native backend is unwound once");
}

#if defined(_WIN64)
void testSharedSampleOwnership()
{
	auto probe = std::make_shared<EngineProbe>();
	auto audio = service(probe);
	check(audio->open(), "shared sample service opens");
	const auto handle = audio->createVoice();
	auto voice = probe->voice(0);
	check(audio->resetVoice(handle, 12), "shared sample generation is admitted");
	auto sample = pcm(12, 0, 93);
	sample.data.shrink_to_fit();
	sample.cached = AudioPcmChunk::Block(std::move(sample.data));
	const BYTE *source = sample.bytes();
	auto malformed = sample;
	malformed.data.push_back(1);
	check(audio->submitRetained(handle, malformed) == AudioPcmSubmitResult::FAILED
		&& !malformed.cached && malformed.data.empty(), "ambiguous PCM ownership is rejected and released");
	constexpr auto slots = XAudio2PcmVoice::SLOT_COUNT;
	for (std::size_t i = 0; i < slots; ++i) {
		auto part = sample;
		part.sequence = i;
		part.startSample = static_cast<std::int64_t>(i) * part.frameCount;
		check(audio->submitRetained(handle, part) == AudioPcmSubmitResult::ACCEPTED && !part.cached,
			"each accepted submission transfers one immutable reference");
	}
	sample.sequence = slots;
	sample.startSample = static_cast<std::int64_t>(slots) * sample.frameCount;
	check(audio->submitRetained(handle, sample) == AudioPcmSubmitResult::DROPPED
		&& sample.bytes() == source && sample.sequence == slots, "pressure retains the exact block for retry");
	std::size_t buffers = 0, bytes = 0;
	check(audio->serviceVoice(handle) && audio->synchronize()
		&& audio->getVoiceBufferedState(handle, buffers, bytes) && buffers == slots && bytes == slots * 256
		&& audio->ownerMetrics().peakBufferedBytes == slots * 256,
		"each logical buffer is fully charged even when all reference the same storage");
	voice->complete(0);
	check(audio->synchronize() && audio->submitRetained(handle, sample) == AudioPcmSubmitResult::ACCEPTED
		&& !sample.cached && audio->serviceVoice(handle) && audio->synchronize(),
		"reclaim allows a retry without a second decode");
	{
		std::lock_guard<std::mutex> lock(voice->mutex);
		check(voice->lastPayload == source && voice->firstBytes == std::vector<std::uint8_t>(slots + 1, 93),
			"the backend receives the original immutable storage");
	}
	check(audio->resetVoice(handle, 13) && audio->synchronize() && !audio->isVoiceDrained(handle),
		"reset retains outstanding blocks until their callbacks");
	for (std::size_t i = 1; i <= slots; ++i) voice->complete(i);
	check(audio->synchronize() && audio->isVoiceDrained(handle)
		&& audio->getVoiceBufferedState(handle, buffers, bytes) && !buffers && !bytes,
		"retired callbacks release all shared occupancy");
	XAudio2AudioCompletion completion;
	for (std::size_t i = 0; i <= slots; ++i)
		check(audio->tryPopCompletion(handle, completion) && completion.generation == 12
			&& completion.sequence == i && completion.endSample == static_cast<std::int64_t>(i + 1) * 64,
			"shared payloads retain distinct callback identities and ordering");
	check(!audio->tryPopCompletion(handle, completion) && audio->destroyVoice(handle),
		"the final shared playback releases exactly once");
}
#endif

void testPcmByteBudgetAndCompletionBackpressure()
{
	auto probe = std::make_shared<EngineProbe>();
	auto audio = service(probe);
	check(audio->open(), "byte-budget service opens");
	std::vector<XAudio2PcmVoiceHandle> handles;
	for (int index = 0; index < 22; ++index) {
		const auto handle = audio->createVoice();
		check(handle.isValid(), "budget voice is allocated on owner");
		audio->resetVoice(handle, 1);
		handles.push_back(handle);
	}
	std::size_t accepted = 0;
	for (const auto handle : handles) {
		for (std::size_t index = 0; index < XAudio2PcmVoice::SLOT_COUNT; ++index) {
			AudioPcmChunk chunk = pcm(1, index);
			chunk.frameCount = 48000;
			chunk.data.assign(48000 * 4, 17);
			if (audio->submit(handle, std::move(chunk)) == AudioPcmSubmitResult::ACCEPTED) ++accepted;
		}
	}
	check(accepted == XAudio2AudioServiceOwner::MAX_PCM_BYTES / (48000 * 4),
		"PCM byte budget includes both queued and native-owned pending chunks");
	check(audio->ownerMetrics().peakBufferedBytes <= XAudio2AudioServiceOwner::MAX_PCM_BYTES,
		"measured owned PCM never exceeds configured byte bound");
	check(audio->serviceVoice(handles.back()) && audio->synchronize() && !audio->canVoiceAccept(handles.back(), 1)
		&& audio->destroyVoice(handles.front()) && audio->canVoiceAccept(handles.back(), 1),
		"destroying a full voice releases native PCM bytes without resetting the other voices");
	audio->shutdown();
	check(audio->open(), "byte-budget teardown releases all pending chunks");
	const auto handle = audio->createVoice();
	auto voice = probe->voice(22);
	audio->resetVoice(handle, 2);
	for (std::size_t batch = 0; batch < 4; ++batch) {
		for (std::size_t index = 0; index < 8; ++index)
			check(audio->submit(handle, pcm(2, batch * 8 + index)) == AudioPcmSubmitResult::ACCEPTED,
				"bounded completion mailbox reserves capacity before producer advances");
		audio->setVoiceVolume(handle, 1.0f - static_cast<float>(batch) * .2f);
		audio->serviceVoice(handle);
		audio->synchronize();
		check(audio->canVoiceAccept(handle, 0) && !audio->canVoiceAccept(handle, 1)
			&& !audio->isVoiceDrained(handle), "a full healthy voice passes only the zero-slot probe");
		for (std::size_t index = 0; index < 8; ++index) voice->complete(batch * 8 + index);
		audio->synchronize();
	}
	check(!audio->canVoiceAccept(handle, 1)
		&& audio->submit(handle, pcm(2, 32)) == AudioPcmSubmitResult::DROPPED,
		"unconsumed completion mailbox backpressures future PCM without losing completions");
	XAudio2AudioCompletion completion;
	std::size_t completed = 0;
	while (audio->tryPopCompletion(handle, completion)) {
		check(completion.generation == 2 && completion.sequence == completed,
			"multi-buffer completion publication retains generation and sequence through gain changes");
		++completed;
	}
	check(completed == 32 && audio->canVoiceAccept(handle, 1),
		"game-owner completion consumption releases capacity for another music phase or loop");
	check(audio->submit(handle, pcm(2, 32)) == AudioPcmSubmitResult::ACCEPTED,
		"buffer completion is not treated as stream EOS and the same voice can continue");
	audio->serviceVoice(handle);
	audio->synchronize();
	{
		std::lock_guard<std::mutex> lock(voice->mutex);
		check(voice->gainsAtSubmit.size() == 33
			&& std::abs(voice->gainsAtSubmit[0] - 1.0f) < .0001f
			&& std::abs(voice->gainsAtSubmit[32] - .4f) < .0001f,
			"owner keeps authored fade gains across multiple completion/replenishment batches");
	}
}

void testExplicitReferenceAndServiceBound()
{
	auto probe = std::make_shared<EngineProbe>();
	XAudio2AudioService reference(std::make_unique<FakeEngine>(probe));
	check(reference.open() && reference.ownerMetrics().forcedSerial && !reference.ownerMetrics().sharedOwner,
		"injected serial reference is explicit in metrics");
	check(probe->owner == std::this_thread::get_id(), "reference lane retains deterministic caller execution");
#if defined(_WIN64)
	const auto handle = reference.createVoice();
	XAudio2AudioService::VoiceRetirements group(&reference);
	check(!group && !group.tryRetire(handle) && reference.stopVoice(handle) && reference.destroyVoice(handle),
		"serial reference retains synchronous teardown when grouping is requested");
#endif
	reference.shutdown();
	std::vector<std::unique_ptr<XAudio2AudioService>> services;
	for (std::size_t index = 0; index < XAudio2AudioServiceOwner::MAX_SERVICES; ++index) {
		auto current = service(std::make_shared<EngineProbe>());
		check(current->open(), "bounded logical service slot opens");
		services.push_back(std::move(current));
	}
	auto excessProbe = std::make_shared<EngineProbe>();
	auto excess = service(excessProbe);
	check(!excess->open() && excess->getLastError() == E_OUTOFMEMORY,
		"logical service saturation is explicit rather than creating another thread");
	check(!excess->ownerMetrics().sharedOwner && !excess->ownerMetrics().forcedSerial
		&& excessProbe->owner == std::thread::id() && excessProbe->closes.load() == 0,
		"failed owner admission is not reported as shared and makes no native calls");
}
}

void runOwnerCases()
{
	testSparseVoicePolling();
	testProcessOwnerAndMovieRouting();
	testOverlapAndBoundedPressure();
	testConcurrentFencesAndGainBarriers();
	testOptionalVolumeAndDestroyAdmission();
	testHealthyVoiceEngineFailure();
	testPauseGainGenerationsAndFailure();
	testCallbackShutdownAndOpenFailure();
#if defined(_WIN64)
	testSharedSampleOwnership();
#endif
	testPcmByteBudgetAndCompletionBackpressure();
	testExplicitReferenceAndServiceBound();
}

int main(int argc, char **argv)
{
	const bool burst = argc == 2 && !std::strcmp(argv[1], "--voice-burst");
	const bool latch = argc == 2 && !std::strcmp(argv[1], "--voice-latch");
	const bool poll = argc == 2 && !std::strcmp(argv[1], "--voice-poll");
	if (burst || latch || poll || (argc == 2 && !std::strcmp(argv[1], "--voice-stream"))) {
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		// Select the process-wide wake before the first service attaches.
		clearAudioOptions();
		if (poll) check(SetEnvironmentVariableA("RTS_VOICE_POLL", "1") != FALSE, "select sparse polls");
		if (burst || latch) {
			check(SetEnvironmentVariableA("RTS_VOICE_LATCH", "1") != FALSE, "select the latch pilot");
			if (burst) check(SetEnvironmentVariableA("RTS_VOICE_BURST", "1") != FALSE, "prefer burst over latch");
			testWakeBetweenScanAndWait(false, burst, true);
			testWakeBetweenScanAndWait(true, burst, true);
			testLatchedWake(burst);
		}
		check(_putenv_s("RTS_ZH_OPTIMIZATIONS", "") == 0, "clear inherited title option");
		rts::performance::SelectZeroHourDefaults();
		if (latch) testStartTiming();
		testVoiceOptions(true, true, true);
		testVoiceFenceReplies(false, false, true);
		testVoiceRetirements();
		runOwnerCases();
		testSampleTransactions(burst, latch);
		if (!burst && !poll && !latch) {
			check(SetEnvironmentVariableA("RTS_AUDIO_POSES", "1") != FALSE, "select pose grouping");
			testActivePoseAdmission();
			check(SetEnvironmentVariableA("RTS_AUDIO_POSES", nullptr) != FALSE, "restore pose grouping");
		}
		testSlotPolling(poll);
		if (poll) {
			testCompletionDuringPoll(true);
			check(SetEnvironmentVariableA("RTS_AUDIO_PACK", "0") != FALSE, "disable packed polls");
			testSlotPolling(false);
			check(SetEnvironmentVariableA("RTS_AUDIO_PACK", nullptr) != FALSE, "restore packed polls");
		}
		if (burst) testIdleBurst();
		testInterruptedTransaction(false);
		testInterruptedTransaction(true);
		testTransactionQueueWrap();
		testContendedSampleTransactions();
		check(SetEnvironmentVariableA("RTS_VOICE_STREAM", "0") != FALSE, "disable streamed replies");
		testVoiceOptions(false, true, true);
		check(SetEnvironmentVariableA("RTS_VOICE_STREAM", "1") &&
			SetEnvironmentVariableA("RTS_VOICE_TRANSACTION", "10"), "malformed transaction override");
		testVoiceOptions(true, false, true);
		check(SetEnvironmentVariableA("RTS_VOICE_TRANSACTION", "1") &&
			SetEnvironmentVariableA("RTS_AUDIO_FAST_QUEUE", "0"), "disable fast queue");
		testVoiceOptions(false, false, true);
		return failures ? 1 : 0;
#else
		return 77;
#endif
	}
	testWakeBetweenScanAndWait(false);
	testWakeBetweenScanAndWait(true);
	// The shared owner selects its wake at first attachment. Exercise event
	// replies and the ordinary fallback on the same process-wide worker.
	for (const char *mode : { "0", "1" }) {
		check(SetEnvironmentVariableA("RTS_AUDIO_FAST_QUEUE", mode) != FALSE, "select owner queue mode");
		for (const char *direct : { "1", "0" }) {
			check(SetEnvironmentVariableA("RTS_VOICE_FENCE", direct) != FALSE, "select voice reply mode");
#if defined(_WIN64)
			check(SetEnvironmentVariableA("RTS_AUDIO_POOL", "1") != FALSE, "enable bounded lifecycle replies");
			testVoiceFenceReplies(*direct == '1', *mode == '1' && *direct == '0');
			check(SetEnvironmentVariableA("RTS_AUDIO_POOL", "0") != FALSE, "restore ordinary replies");
#endif
			testVoiceFenceReplies(*direct == '1');
		}
		check(SetEnvironmentVariableA("RTS_VOICE_FENCE", mode) != FALSE, "select voice fence mode");
#if defined(_WIN64)
		check(SetEnvironmentVariableA("RTS_SOUND_BATCH", "1") != FALSE, "enable terminal effect grouping");
		check(SetEnvironmentVariableA("RTS_AUDIO_STREAM", "1") != FALSE, "enable grouped spatial controls");
#endif
		for (const char *update : { "0", "1" }) {
			check(SetEnvironmentVariableA("RTS_AUDIO_UPDATE", update) != FALSE, "select owner status mode");
			for (const char *pack : { "0", "1" }) {
				check(SetEnvironmentVariableA("RTS_AUDIO_PACK", pack) != FALSE, "select owner polling mode");
#if defined(_WIN64)
				testVoiceRetirements();
				testCompletionDuringPoll(*pack == '1');
#else
				testCompletionDuringPoll(false);
#endif
				runOwnerCases();
			}
		}
	}
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	// This process never selected native defaults. Even explicit voice
	// options require the native title, independent of fast queue selection.
	clearAudioOptions();
	testVoiceOptions(false, false, false);
	testVoiceFenceReplies(false);
	testHealthyVoiceEngineFailure();
	check(SetEnvironmentVariableA("RTS_AUDIO_FAST_QUEUE", "1") &&
		SetEnvironmentVariableA("RTS_VOICE_STREAM", "1") &&
		SetEnvironmentVariableA("RTS_VOICE_TRANSACTION", "1"), "force voice options in a tool");
	testVoiceOptions(false, false, false);
#endif
	if (failures != 0) { std::fprintf(stderr, "%d audio owner checks failed\n", failures); return 1; }
	std::puts("XAudio2 shared execution-owner checks passed");
	return 0;
}
