#pragma once

#include <windows.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

// One consumer services all logical audio queues. Its wait lock is always
// released before taking the service registry or a command mailbox lock.
class XAudio2OwnerWake
{
public:
	enum class Reason { Work, Poll, Stop };

	explicit XAudio2OwnerWake(bool direct = false, bool burst = false, bool latch = false) :
		m_event(direct ? CreateEventW(nullptr, FALSE, FALSE, nullptr) : nullptr),
		m_latched(!direct && (burst || latch)), m_burst(!direct && burst) {}
	~XAudio2OwnerWake() { if (m_event) CloseHandle(m_event); }

	// The process owner keeps this auto-reset event alive until its worker
	// has joined. A failed allocation leaves the original wake path active.
	HANDLE event() const noexcept { return m_event; }

	bool burstEnabled() const noexcept { return m_burst; }
	bool latchOnly() const noexcept { return m_latched && !m_burst; }

	// True when the producer needed the ordinary notification. In latched
	// mode an awake consumer always checks the latch before its next scan.
	bool signal() noexcept
	{
		if (m_event) {
			SetEvent(m_event);
			return true;
		}
		if (m_latched) {
			if (m_latch.exchange(Latch::Posted, std::memory_order_acq_rel) != Latch::Parking)
				return false;
			// Rendezvous with the consumer between its final latch check
			// and sleep. A late notification is harmless under the predicate.
			std::lock_guard<std::mutex> lock(m_mutex);
			m_changed.notify_one();
			return true;
		}
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_pending = true;
		}
		m_changed.notify_one();
		return true;
	}

	void stop() noexcept
	{
		if (m_event || m_latched) {
			m_stopped.store(true, std::memory_order_release);
			signal();
			return;
		}
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_stopped = true;
		}
		m_changed.notify_one();
	}

	static constexpr unsigned MaxPauses = 768;
	struct Handoff
	{
		unsigned pauses = 0;
		bool hit = false;
		unsigned long long nanoseconds = 0;
	};

	// Consumer only, after all callback pumps and outside every lock.
	// This is a hint. Only nextPass consumes the actual notification.
	Handoff handoff() noexcept
	{
		Handoff result;
		if (!m_burst || m_latch.load(std::memory_order_acquire) != Latch::Scanning) return result;
		const auto began = Clock::now();
		const auto limit = began + std::chrono::microseconds(24);
		m_pollDeadline = began + std::chrono::milliseconds(2);
		do {
			YieldProcessor();
			++result.pauses;
			if (m_latch.load(std::memory_order_acquire) == Latch::Posted) {
				result.hit = true;
				break;
			}
			if (!(result.pauses & 7) && Clock::now() >= limit) break;
		} while (result.pauses < MaxPauses);
		result.nanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - began).count();
		return result;
	}

	Reason nextPass(bool backlog) noexcept
	{
		if (m_event) {
			if (m_stopped.load(std::memory_order_acquire)) return Reason::Stop;
			// Also consume an outstanding wake on a backlog pass.
			const DWORD result = WaitForSingleObject(m_event, backlog ? 0 : 2);
			if (m_stopped.load(std::memory_order_acquire)) return Reason::Stop;
			return !backlog && result == WAIT_TIMEOUT ? Reason::Poll : Reason::Work;
		}
		if (m_latched) return nextLatchedPass(backlog);
		std::unique_lock<std::mutex> lock(m_mutex);
		// Keep a post made after a queue was scanned, even if the owner has
		// yet to start waiting. Native callbacks still need periodic polling.
		if (!backlog && !m_changed.wait_for(lock, std::chrono::milliseconds(2),
			[this]() { return m_pending || m_stopped; })) return Reason::Poll;
		m_pending = false;
		return m_stopped ? Reason::Stop : Reason::Work;
	}

private:
	friend struct XAudio2OwnerWakeTestAccess;
	using Clock = std::chrono::steady_clock;
	enum class Latch { Scanning, Posted, Parking };

	Reason nextLatchedPass(bool backlog) noexcept
	{
		if (m_stopped.load(std::memory_order_acquire)) return Reason::Stop;
		const auto deadline = m_pollDeadline;
		m_pollDeadline = {};
		bool work = m_latch.exchange(Latch::Scanning, std::memory_order_acq_rel) == Latch::Posted || backlog;
		if (!work) {
			std::unique_lock<std::mutex> lock(m_mutex);
			Latch expected = Latch::Scanning;
			if (m_latch.compare_exchange_strong(expected, Latch::Parking, std::memory_order_acq_rel)) {
				// The handoff comes out of the original poll interval.
				const auto until = deadline == Clock::time_point() ? Clock::now() + std::chrono::milliseconds(2) : deadline;
				m_changed.wait_until(lock, until, [this]() {
					return m_latch.load(std::memory_order_acquire) == Latch::Posted;
				});
			}
			// A post racing the timeout either wins this exchange or remains
			// posted across the scan which follows the timeout.
			work = m_latch.exchange(Latch::Scanning, std::memory_order_acq_rel) == Latch::Posted;
		}
		if (m_stopped.load(std::memory_order_acquire)) return Reason::Stop;
		return work ? Reason::Work : Reason::Poll;
	}

	std::mutex m_mutex;
	std::condition_variable m_changed;
	bool m_pending = false;
	std::atomic<bool> m_stopped { false };
	const HANDLE m_event;
	const bool m_latched;
	const bool m_burst;
	std::atomic<Latch> m_latch { Latch::Scanning };
	Clock::time_point m_pollDeadline {}; // Consumer only.
};
