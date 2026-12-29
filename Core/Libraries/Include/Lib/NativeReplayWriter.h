#pragma once

#if defined(_WIN64)
#include "Lib/ProducerCpuPhaseDiagnostics.h"
#include <windows.h>
#include <process.h>
#include <climits>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <exception>
#include <mutex>

namespace rts {
namespace replay {

// The stream belongs to the recording thread. Between start and finish only
// the writer accesses it. Use locking CRT operations, including the stream
// error indicator in case another CRT client called fflush(nullptr).
struct ReplayStream
{
	FILE *file;
	std::size_t write(const void *bytes, std::size_t count) const noexcept
	{
		return std::fwrite(bytes, 1, count, file);
	}
	bool flush() const noexcept { return std::fflush(file) == 0; }
	bool failed() const noexcept { return std::ferror(file) != 0; }
};

// Bound payload bytes separately from flush boundaries. Most ticks use
// only a small fraction of one maximum-size command.
constexpr std::size_t kRecordingSlots = 1024;
constexpr std::size_t kRecordingBytes = 512U * 1024U;

// One producer assembles complete encoded records. One consumer owns the
// current slot until both its write and any requested flush have completed.
// Only fixed-size storage is used after startup, including on queue pressure.
template<class Sink, std::size_t SlotBytes, std::size_t Capacity,
	std::size_t ByteCapacity = SlotBytes * Capacity>
class ReplayWriteQueue
{
	static_assert(Capacity > 0 && SlotBytes > 0 && SlotBytes <= INT_MAX, "invalid replay queue limits");
	static_assert(ByteCapacity >= SlotBytes && ByteCapacity <= INT_MAX, "invalid replay byte limit");
	struct Slot
	{
		std::size_t used;
		bool flush;
	};

public:
	explicit ReplayWriteQueue(Sink sink) : m_sink(sink) {}
	~ReplayWriteQueue() { finish(); }
	ReplayWriteQueue(const ReplayWriteQueue &) = delete;
	ReplayWriteQueue &operator=(const ReplayWriteQueue &) = delete;

	// Failure before admission allows the original synchronous writer to
	// continue at the same cursor. Never retry a partially written record.
	bool start(int position, int payloadBase) noexcept
	{
		if (m_thread || m_closing || payloadBase < 0 || position < payloadBase)
			return false;
		m_position = position;
		m_thread = reinterpret_cast<HANDLE>(_beginthreadex(nullptr, 0, consume, this, 0, nullptr));
		return m_thread != nullptr;
	}

	int position() const noexcept { return m_position; }

	bool append(const void *data, std::size_t bytes) noexcept
	{
		if (!m_thread || !data || !bytes || bytes > SlotBytes ||
			bytes > static_cast<std::size_t>(INT_MAX - m_position))
			return false;
		if (bytes > SlotBytes - m_used && !publish(false)) return false;
		std::memcpy(m_buffer + m_used, data, bytes);
		m_used += bytes;
		m_position += static_cast<int>(bytes);
		return true;
	}

	bool flushTick() noexcept { return m_thread && publish(true); }

	bool finish() noexcept
	{
		if (!m_thread) return !m_failed;
		if (m_used) publish(true);
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_closing = true;
		}
		m_changed.notify_one();
		// Returning a borrowed stream without a successful join would let
		// the owner seek or close it while the writer still holds the slot.
		if (WaitForSingleObject(m_thread, INFINITE) != WAIT_OBJECT_0) std::terminate();
		CloseHandle(m_thread);
		m_thread = nullptr;
		return !m_failed;
	}

#if defined(RTS_REPLAY_WRITER_TEST)
	bool waitingForSpace()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		return m_waiting;
	}
#endif

private:
	bool publish(bool flush) noexcept
	{
		std::unique_lock<std::mutex> lock(m_mutex);
		const auto space = [this] {
			return m_count < Capacity && m_used <= ByteCapacity - m_queued;
		};
		if (!m_failed && !space()) {
			// The producer is the only waiter when a nonempty queue fills.
			rts::producer_cpu::Scope pressure(rts::producer_cpu::RecorderQueueFullWait);
			m_waiting = true;
			m_changed.wait(lock, [&] { return m_failed || space(); });
			m_waiting = false;
		}
		if (m_failed) return false;
		Slot &slot = m_slots[(m_head + m_count) % Capacity];
		const std::size_t tail = (m_begin + m_queued) % ByteCapacity;
		const std::size_t first = m_used < ByteCapacity - tail ? m_used : ByteCapacity - tail;
		std::memcpy(m_bytes + tail, m_buffer, first);
		if (m_used > first) std::memcpy(m_bytes, m_buffer + first, m_used - first);
		m_queued += m_used;
		slot.used = m_used;
		slot.flush = flush;
		m_used = 0;
		const bool wake = m_count++ == 0;
		lock.unlock();
		if (wake) m_changed.notify_one();
		return true;
	}

	static unsigned __stdcall consume(void *context) noexcept
	{
		static_cast<ReplayWriteQueue *>(context)->run();
		return 0;
	}

	void run() noexcept
	{
		for (;;) {
			std::unique_lock<std::mutex> lock(m_mutex);
			m_changed.wait(lock, [this] { return m_closing || m_count != 0; });
			if (!m_count) return;
			const Slot &slot = m_slots[m_head];
			lock.unlock();
			// Keep both spans charged until the original write and flush retire.
			// A wrapping slot still makes exactly one call into the sink.
			const unsigned char *source = m_bytes + m_begin;
			if (slot.used > ByteCapacity - m_begin) {
				const auto first = ByteCapacity - m_begin;
				std::memcpy(m_joined, source, first);
				std::memcpy(m_joined + first, m_bytes, slot.used - first);
				source = m_joined;
			}
			const bool ok = (!slot.used || m_sink.write(source, slot.used) == slot.used)
				&& (!slot.flush || m_sink.flush()) && !m_sink.failed();
			lock.lock();
			const bool wake = m_waiting;
			m_begin = (m_begin + slot.used) % ByteCapacity;
			m_queued -= slot.used;
			--m_count;
			m_head = (m_head + 1) % Capacity;
			if (!ok) m_failed = true;
			lock.unlock();
			if (wake || !ok) m_changed.notify_one();
			if (!ok) return;
		}
	}

	Sink m_sink;
	HANDLE m_thread = nullptr;
	unsigned char m_buffer[SlotBytes];
	std::size_t m_used = 0;
	int m_position = 0;
	std::mutex m_mutex;
	std::condition_variable m_changed;
	Slot m_slots[Capacity];
	unsigned char m_bytes[ByteCapacity];
	unsigned char m_joined[SlotBytes];
	std::size_t m_begin = 0;
	std::size_t m_queued = 0;
	bool m_waiting = false;
	std::size_t m_head = 0;
	std::size_t m_count = 0;
	bool m_closing = false;
	bool m_failed = false;
};

template<class Sink, std::size_t SlotBytes>
using RecordingQueue = ReplayWriteQueue<Sink, SlotBytes, kRecordingSlots, kRecordingBytes>;

} // namespace replay
} // namespace rts
#endif
