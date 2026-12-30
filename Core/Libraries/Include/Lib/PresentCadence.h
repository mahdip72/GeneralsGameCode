/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#define RTS_HAS_PRESENT_CADENCE 1
#include "NativePerformance.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <windows.h>

namespace rts { namespace cadence {

enum Mode { Off, Observe, Trial, Paired };
inline bool CanHold(Mode mode) { return mode == Trial || mode == Paired; }
inline Mode Selected()
{
	if (!performance::UseNativeDefaults()) return Off;
	const char *value = std::getenv("RTS_PRESENT_CADENCE");
	if (!value || !*value || value[1]) return Off;
	switch (*value) {
	case '1': return Observe;
	case '2': return Trial;
	case '3': return Paired;
	default: return Off;
	}
}

enum Gate { NoFrame, Active, Fixture, Inactive, Capped, Paused, Other, Serial, Multiple };
inline bool Eligible(Gate gate) { return gate == Active || gate == Fixture; }
struct Token { uint64_t id; Gate gate; };

// The producer submits its display before it knows whether logic will run.
// Only an actual, still-running tick can authorize a hold. No packet or
// gameplay pointer crosses back from the renderer.
inline std::atomic<uint64_t> &Tick()
{
	static std::atomic<uint64_t> tick(0);
	return tick;
}

// Only the trial owner and its submitted producer frame hold this event.
// The frame may outlive device shutdown. It never borrows the queue.
struct Retirement
{
	const HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	std::atomic<uint64_t> armed{0};
	Retirement() = default;
	Retirement(const Retirement &) = delete;
	~Retirement() { if (event) CloseHandle(event); }
	bool arm(uint64_t id)
	{
		if (!event || !ResetEvent(event)) return false;
		armed.store(id);
		// Paired seq_cst operations guarantee retirement either sees us
		// armed or this recheck sees its revoked tick.
		if (Tick().load() == id) return true;
		armed.store(0);
		return false;
	}
	void interrupt(uint64_t id)
	{
		if (id && armed.compare_exchange_strong(id, 0)) SetEvent(event);
	}
};

inline bool BudgetStillFits(uint64_t now, uint64_t deadline, uint64_t programmed)
{
	return now && now < deadline && programmed && programmed <= deadline - now;
}

struct HoldBudget
{
	uint64_t timer, required;
};

inline HoldBudget PlanHold(Mode mode, uint64_t remaining, uint64_t frequency)
{
	if (!CanHold(mode) || frequency < 1000000 || frequency > 10000000000ull ||
		remaining < frequency / 1000 || remaining > frequency / 500) return {};
	const uint64_t reserve = frequency / 20000; // 50 us for arming
	if (mode == Paired) {
		// Start the 2 ms watchdog promptly or skip this display. Arm the
		// private timer early to accommodate scheduler wake-up latency.
		// Keep the full post-arm budget check even with a shorter timer.
		if (remaining < frequency / 500 - reserve) return {};
		return {frequency * 12 / 10000, remaining - reserve};
	}
	return {remaining - reserve, remaining - reserve};
}

class ProducerFrame
{
	static ProducerFrame *&Current()
	{
		static thread_local ProducerFrame *current = nullptr;
		return current;
	}
	ProducerFrame *previous = nullptr;
	std::shared_ptr<Retirement> retirement;
	Token token{};
	unsigned submissions = 0;
	bool ticking = false;

	void retire()
	{
		if (!ticking) return;
		uint64_t expected = token.id;
		Tick().compare_exchange_strong(expected, 0);
		if (retirement) retirement->interrupt(token.id);
		ticking = false;
	}

public:
	explicit ProducerFrame(Gate gate)
	{
		if (gate == NoFrame) return;
		static std::atomic<uint64_t> next(0);
		token = {next.fetch_add(1, std::memory_order_relaxed) + 1, gate};
		previous = Current();
		if (previous) {
			previous->retire();
			previous->token.gate = token.gate = Multiple;
		}
		Current() = this;
	}
	~ProducerFrame()
	{
		if (token.gate == NoFrame) return;
		retire();
		Current() = previous;
	}
	ProducerFrame(const ProducerFrame &) = delete;
	ProducerFrame &operator=(const ProducerFrame &) = delete;

	static Token Submission(const std::shared_ptr<Retirement> &wake = {})
	{
		ProducerFrame *frame = Current();
		if (!frame) return {};
		if (++frame->submissions != 1) {
			frame->retire();
			frame->token.gate = Multiple;
		} else if (wake && Eligible(frame->token.gate)) frame->retirement = wake;
		return frame->token;
	}
	void beginTick(Gate live)
	{
		if (!token.id || submissions != 1 || !Eligible(live) || live != token.gate) return;
		Tick().store(token.id, std::memory_order_release);
		ticking = true;
	}
};

enum WaitResult { NoWait, Diagnostic, Held, Pressure, Interrupted, Expired, NoTimer, TimedOut };

// Stack-bound for the synchronous backend present call on the owner.
// The callback can only check slack or wait on that owner's queue.
struct Owner
{
	using Wait = WaitResult (*)(void *, uint64_t, uint64_t, uint64_t, Mode);
	const Token token;
	const uint64_t sequence;
	void *const queue;
	const Wait wait;
	static const Owner *&Current()
	{
		static thread_local const Owner *current = nullptr;
		return current;
	}
	const Owner *const previous;
	Owner(Token submitted, uint64_t seq, void *context, Wait fn) :
		token(submitted), sequence(seq), queue(context), wait(fn), previous(Current()) { Current() = this; }
	~Owner() { Current() = previous; }
	Owner(const Owner &) = delete;
	Owner &operator=(const Owner &) = delete;
};

} }
#endif
