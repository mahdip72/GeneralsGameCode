/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#include "Lib/SkirmishCadence.h"
#include "Lib/CameraEase.h"
#include "Lib/KeyRepeat.h"
#include "Lib/CameraProbe.h"
#include "Lib/LocalMotionProbe.h"
#include <cassert>
#include <initializer_list>
#include <limits>

#ifdef RTS_HAS_SKIRMISH_CADENCE
#include "DebrisCadenceTest.h"
#include "ScriptCameraCadenceTest.h"
#include "WarningCadenceTest.h"

namespace {
using namespace rts::skirmish_cadence;
constexpr int uncapped = 1000000;

struct Clock
{
	int raw = 30;
	int rate = 24;
	bool enabled = false;
	bool limit = true;
	int getLogicTimeScaleFps() const { return rate; }
	bool isLogicTimeScaleEnabled() const { return enabled; }
	bool isFramesPerSecondLimitEnabled() const { return limit; }
	int getFramesPerSecondLimit() const { return raw; }
	void setLogicTimeScaleFps(int value) { rate = value; }
	void enableLogicTimeScale(bool value) { enabled = value; }
};

#ifdef RTS_HAS_LOCAL_MOTION
void localMotion()
{
	namespace m = rts::local_motion;
	const m::Point origin = {}, end = {2, 0, 0.5f}, tiny = {0.001f, 0, 0};
	m::Point delta = {};
	auto seed = [&]() {
		m::Track t = {};
		t.observe(7, 9, 10, 1, origin);
		assert(!t.admit(1, 0, delta));
		return t;
	};
	auto t = seed();
	t.change(origin, end);
	t.commit(10, origin, end);
	t.change(end, end); // normal post-physics steering
	t.observe(7, 9, 11, 2, end);
	assert(t.admit(2, 0, delta) && delta.x == -2 && delta.z == -0.5f);
	t.observe(7, 9, 11, 3, end);
	assert(t.admit(3, 0.75f, delta) && delta.x == -0.5f && delta.z == -0.125f);
	assert(!t.admit(3, 0.75f, delta));
	for (int bad = 0; bad < 11; ++bad)
	{
		t = seed();
		const m::Point next = bad == 7 ? m::Point{5, 0, 0} :
			(bad == 8 ? m::Point{1, 0, 3} : end);
		if (bad == 0) { t.change(origin, tiny); t.change(tiny, origin); }
		t.change(origin, next);
		if (bad != 1) t.commit(bad == 2 ? 9 : 10, origin, next);
		if (bad == 3) { t.change(next, tiny); t.change(tiny, next); }
		if (bad == 4) t.commit(10, origin, next);
		t.observe(bad == 5 ? 1031 : 7, bad == 6 ? 10 : 9, bad == 9 ? 12 : 11,
			2, bad == 10 ? tiny : next);
		assert(!t.admit(2, 0.5f, delta));
	}
	t = seed();
	t.change(origin, end);
	t.commit(10, origin, end);
	t.observe(7, 9, 11, 2, end);
	// Missed the first display after a shroud or frustum transition.
	t.observe(7, 9, 11, 3, end);
	assert(!t.admit(3, 0.5f, delta));
	for (int rate : {15, 30, 41, 60})
	{
		m::BeginFrame(true, true, 5, rate, 0, 0, true);
		m::live->slot(7).observe(7, 9, 5, m::live->visit, origin);
		assert(!m::live->find(1031));
		m::BeginFrame(true, true, 5, rate, 0.5f / rate, 0, false);
		assert(m::live->find(7) && m::live->phase > 0.49f && m::live->phase < 0.51f);
		m::BeginFrame(true, true, 6, rate, 0, 1, true);
		assert(!m::live->find(7));
		m::live->slot(7).observe(7, 9, 6, m::live->visit, end);
		m::Invalidate(7);
		assert(!m::live->find(7));
		m::Reset();
		assert(!m::live);
	}
	m::BeginFrame(true, true, 0, 30, std::numeric_limits<float>::quiet_NaN(), 0, true);
	assert(!m::live);
	for (bool apply : {false, true})
	{
		m::Probe p;
		p.begin(11, apply);
		for (unsigned i = 0; i < 3; ++i)
		{
			p.scene();
			p.current.admitted = 1;
			p.current.visible = 2;
			p.current.reject(m::Reject::StaleLeaf);
			p.current.visiblePlaced = p.current.visibleRestored = apply ? 4 : 0;
			p.current.visibleMoved = apply ? 3 : 0;
			p.current.placed = p.current.restored = apply;
			p.current.sample.object = i == 2 ? 8 : 7;
			p.current.sample.screenX = apply ? 200.0f + i : 200.0f;
			p.submit(12 + i, 100 + i, 5, i == 0, i * 0.25f);
		}
		assert(p.complete(14) && !p.complete(15) && p.paired == 1 && p.moving == unsigned(apply));
		p.scene();
		p.submit(16, 104, 6, true, 0);
		assert(p.failed);
	}
	m::Probe p;
	p.begin(0, true);
	p.scene();
	p.current.visible = p.current.admitted = p.current.placed = 1;
	p.current.visiblePlaced = p.current.visibleRestored = 1;
	p.submit(1, 100, 5, true, 0);
	assert(p.failed); // unbalanced restore
	p.begin(0, true);
	p.scene();
	p.current.visible = p.current.admitted = p.current.placed = p.current.restored = 1;
	p.current.visiblePlaced = 2;
	p.current.visibleRestored = 1;
	p.submit(1, 100, 5, true, 0);
	assert(p.failed); // a root alone cannot prove the leaves were restored
	p.begin(0, false);
	p.scene();
	p.current.visible = 1;
	p.submit(1, 100, 5, true, 0);
	assert(p.failed); // every rejection needs one reason
}
#endif

void cameraProbe()
{
	using namespace rts::camera_probe;
	for (bool smooth : {false, true})
	{
		Trace p;
		float yaw = 3.05f, start = yaw, angle = 0;
		p.begin(19, yaw, smooth);
		for (unsigned tick = 0; tick < 450; ++tick)
		{
			const float turns = p.command(tick, 450, p.turns == p.completed);
			if (tick % 30 == 0)
			{
				assert(turns == (tick % 60 == 0 ? 0.125f : -0.125f));
				start = yaw;
				angle = turns * 6.283185307f;
			}
			else assert(!turns);
			for (unsigned i = 0; i < 3; ++i)
			{
				assert(!p.command(tick, 450, false));
				const bool done = tick % 30 >= 14;
				const float phase = (tick % 30 + 1 + (smooth ? i / 3.0f : 0)) / 15;
				yaw = Difference(start + (done ? 1 : phase) * angle, 0);
				p.observe({20 + tick * 3 + i, 1 + tick * 3 + i, tick, 0, yaw, 0, 1, 0, 0, i == 0}, done);
			}
		}
		assert(!p.command(450, 450, true));
		assert(!p.failed && p.turns == 15 && p.completed == 15 && p.steps == 450);
		assert(p.samples.size() == 1350 && p.repeats == 15 * 28);
		assert(p.repeatMoves == (smooth ? p.repeats : 0));
		assert(p.maxDelta > 0 && p.maxDelta < 0.06f);
		assert(p.valid(450, 1369) && !p.valid(450, 1370));
		p.ease = !smooth;
		assert(!p.valid(450, 1369));
		p.ease = smooth;
		p.repeats = 0;
		assert(!p.valid(450, 1369));
	}
	Trace p;
	p.begin(0, 0, false);
	p.observe({2, 1, 1, 0, 0, 0, 1, 0, 0, true}, true);
	assert(p.failed); // missing submission
	p.begin(0, 0, false);
	assert(p.command(0, 450, true) > 0);
	p.observe({1, 1, 1, 0, 0, 0, 1, 0, 0, true}, true);
	assert(p.failed); // interrupted before the target
	p.begin(0, 0, false);
	p.observe({1, 1, 1, 0, 0, 0, 1, 0, 0, true}, true);
	p.observe({2, 2, 1, 0, 0, 0, 1, 0, 0, true}, true);
	assert(p.failed); // same tick claimed twice
}

void cameraEase()
{
	using rts::camera_ease::Pilot;
	using rts::camera_ease::CommandScope;
	for (int rate : {15, 30, 41, 60})
		for (int fps : {60, 85, 144})
		{
			Pilot p;
			float residual = 0;
			int tick = 0;
			p.frame(true, residual, rate);
			p.command = true;
			p.start(-0.125f, 500, 100, 400);
			p.command = false;
			for (int i = 0; tick < 15; ++i)
			{
				assert(i < 200);
				p.frame(true, residual, rate);
				const float sample = p.progress(tick, 15);
				const float expected = float(i * rate) / (fps * 15);
				assert(sample >= 0 && sample <= 1);
				assert(sample >= expected - 0.00001f && sample <= expected + 0.00001f);
				assert(p.progress(tick, 15) == sample);
				if (TimeForTick(residual, 1.0f / fps, rate)) ++tick;
			}
			assert(p.progress(15, 15) == 1 && p.progress(0, 0) == 0);
		}

	for (float start : {0.0f, 0.5f, 0.94f})
	{
		Pilot p;
		float residual = start / 30;
		p.frame(true, residual, 30);
		p.command = true;
		p.start(0.125f, 500, 100, 400);
		float last = p.progress(0, 15);
		assert(last == 0);
		int tick = 0;
		for (int i = 1; tick < 15; ++i)
		{
			assert(i < 50);
			if (TimeForTick(residual, 1.0f / 85, 30)) ++tick;
			p.frame(true, residual, 30);
			const float sample = p.progress(tick, 15);
			const float expected = tick == 15 ? 1.0f : i * (30.0f / 85) / (15 - start);
			assert(sample > last && sample <= 1);
			assert(sample >= expected - 0.00001f && sample <= expected + 0.00001f);
			last = sample;
		}
		assert(last == 1);
	}

	auto &p = rts::camera_ease::Current();
	p.frame(true, 0.0125f, 40);
	p.start(0.125f, 500, 100, 400);
	assert(!p.rotating); // identical script action outside dispatch
	{
		CommandScope command;
		{ CommandScope nested; }
		assert(p.command);
		p.start(0.25f, 500, 100, 400);
		assert(!p.rotating);
		p.start(0.125f, 501, 100, 400);
		assert(!p.rotating);
		p.start(0.125f, 500, 100, 400);
		assert(p.rotating && p.progress(2, 10) == 2.0f / 9.5f);
	}
	assert(!p.command);
	p.frame(true, 0, 30);
	assert(!p.rotating);
	for (float invalid : {-1.0f, 1.0f / 30, std::numeric_limits<float>::quiet_NaN()})
	{
		p.frame(true, invalid, 30);
		assert(p.rate == 0 && p.phase == 0);
	}
	p.frame(false, 0, 30);
	assert(!p.rate && !p.rotating);
}

void run(int rate, int fps)
{
	Session s;
	Clock clock;
	clock.raw = rate;
	bool limit = true;
	s.request(rate, true, limit);
	assert(s.begin(clock, true));
	assert(clock.enabled && clock.rate == rate && clock.raw == rate);
	s.client(true, false);
	assert(s.consumeReset() && !s.consumeReset());
	assert(s.renderLimit(rate, uncapped) == uncapped);
	float elapsed = 0;
	int ticks = 0;
	int draws = 0;
	bool updated = false;
	for (int i = 1; i <= fps * 60; ++i)
	{
		s.client(true, updated);
		assert(!s.consumeReset());
		if (s.step) ++draws;
		assert(draws == ticks);
		updated = TimeForTick(elapsed, 1.0f / fps, rate);
		if (updated) ++ticks;
		assert(ticks >= i * rate / fps - 1 && ticks <= (i * rate + fps - 1) / fps);
	}
	assert(ticks >= 60 * rate - 1 && ticks <= 60 * rate);
	s.client(false, false);
	assert(!s.active && s.step && s.consumeReset() && s.renderLimit(rate, uncapped) == rate);
	s.client(false, false);
	assert(!s.consumeReset());
	s.client(true, false);
	assert(!s.step && s.consumeReset());
	s.renderOverride = true;
	assert(s.renderLimit(rate, uncapped) == rate);
	assert(s.finish(clock, limit) && !s.finish(clock, limit));
	assert(clock.rate == 24 && !clock.enabled && limit && !s.active && s.step);
}

void jitter(int rate, bool clockFixture)
{
	Clock clock;
	clock.raw = rate;
	Session s;
	s.request(rate, true, true);
	s.clockFixture = clockFixture;
	assert(s.begin(clock, true));
	s.client(true, false);
	assert(s.consumeReset());
	float elapsed = 0;
	int ticks = 0;
	// 1,000 displays in 14 seconds. At 60 Hz a per-frame clamp would
	// discard 2/3 second even though each pair has enough spare time.
	for (int i = 0; i < 1000; ++i)
	{
		const float measured = (i & 1) ? 0.010f : 0.018f;
		s.sampleInterval(measured, rate);
		s.client(true, false);
		assert(s.hasInterval(rate));
		const float first = s.tickDelta(measured, rate);
		assert(first > 0 && first <= 1.0f / rate);
		assert(first == s.tickDelta(measured, rate));
		if (TimeForTick(elapsed, s.tickDelta(measured, rate), rate)) ++ticks;
	}
	assert(ticks >= rate * 14 - 1 && ticks <= rate * 14);
}

void jitterResets()
{
	Clock clock;
	clock.raw = 32; // Binary-exact intervals for the boundary checks.
	const float period = 1.0f / clock.raw;
	const float shortFrame = period / 4;
	bool limit = true;
	Session s;
	auto start = [&]() {
		s.request(clock.raw, true, limit);
		assert(s.begin(clock, true));
		s.client(true, false);
		assert(s.consumeReset());
	};
	auto saveCredit = [&]() {
		s.sampleInterval(1.5f * period, 32);
		assert(s.tickDelta(1.5f * period, 32) == period && s.jitterCredit == period / 2);
	};
	start();
	saveCredit();
	s.sampleInterval(shortFrame, 32);
	assert(s.tickDelta(shortFrame, 32) == 3 * shortFrame && !s.jitterCredit);
	for (int i = 0; i < 10; ++i) s.sampleInterval(1.75f * period, 32);
	assert(s.jitterCredit == period);
	for (float hitch : {2 * period, 0.375f})
	{
		s.sampleInterval(hitch, 32);
		float elapsed = shortFrame;
		assert(TimeForTick(elapsed, s.tickDelta(hitch, 32), 32) && elapsed == shortFrame);
		s.sampleInterval(shortFrame, 32);
		assert(s.tickDelta(shortFrame, 32) == shortFrame);
		saveCredit();
	}
	s.client(false, false);
	assert(!s.hasInterval(32) && !s.jitterCredit);
	s.sampleInterval(1.5f * period, 32);
	s.client(true, false);
	assert(s.consumeReset() && !s.jitterCredit);
	saveCredit();
	s.clearInterval();
	assert(!s.hasInterval(32) && !s.jitterCredit);
	saveCredit();
	assert(s.tickDelta(shortFrame, uncapped) == shortFrame);
	s.sampleInterval(shortFrame, 41);
	assert(s.tickDelta(shortFrame, 41) == shortFrame);
	saveCredit();
	s.onScriptLimit();
	assert(!s.hasInterval(32) && !s.jitterCredit);
	assert(s.adjustLocalSpeed(clock, 1) && s.adjustLocalSpeed(clock, -1));
	saveCredit();
	assert(s.adjustLocalSpeed(clock, 1) && !s.hasInterval(32) && !s.jitterCredit);
	assert(s.adjustLocalSpeed(clock, -1));
	saveCredit();
	s.onRenderLimitSet();
	assert(!s.hasInterval(32) && !s.jitterCredit);
	s.sampleInterval(1.5f * period, 32);
	assert(!s.hasInterval(32));
	assert(s.finish(clock, limit));
	start();
	saveCredit();
	assert(s.finish(clock, limit));
	start();
	assert(!s.hasInterval(32) && !s.jitterCredit);
	assert(s.finish(clock, limit));
	s.fixture = true;
	s.client(true, true);
	s.sampleInterval(1.5f * period, 32);
	assert(s.active && !s.hasInterval(32) && !s.jitterCredit);
}

void guards()
{
	Clock clock;
	bool limit = false;
	Session s;
	for (int rate : {-1, 0, 1, 14, 61, 1000, uncapped})
	{
		clock.raw = rate;
		s.request(rate, true, limit);
		assert(!s.begin(clock, true) && !clock.enabled && !s.requested);
	}
	clock.raw = 30;
	s.request(30, false, limit);
	assert(!s.begin(clock, true));
	s.request(30, true, limit);
	assert(!s.begin(clock, false));
	s.request(41, true, limit);
	assert(!s.begin(clock, true));
	clock.enabled = true;
	s.request(30, true, limit);
	assert(!s.begin(clock, true) && clock.enabled && clock.rate == 24);
	clock.enabled = false;
	clock.limit = false;
	s.request(30, true, limit);
	assert(!s.begin(clock, true));
	clock.limit = true;
	s.request(30, true, limit);
	s.renderOverride = true;
	assert(!s.begin(clock, true));
	s.request(30, true, limit);
	assert(s.begin(clock, true));
	s.request(41, true, true);
	assert(s.requested == 30 && !s.begin(clock, true));
	limit = true;
	assert(s.finish(clock, limit) && !limit);
	s.fixture = true;
	s.client(true, true);
	assert(s.step && !s.consumeReset());
	s.client(true, false);
	assert(!s.step && !s.consumeReset());
	assert(!s.finish(clock, limit) && !clock.enabled && s.step && !s.fixture);
	float elapsed = 0.005f;
	assert(TimeForTick(elapsed, 0.375f, 41));
	assert(elapsed > 0.00499f && elapsed < 0.00501f);
	assert(!TimeForTick(elapsed, 0.001f, 41));
}

void localControls()
{
	Clock clock;
	Session s;
	bool limit = true;
	assert(!s.adjustLocalSpeed(clock, 5) && s.restartSpeed(144) == 144);
	clock.raw = 41;
	s.request(41, true, limit);
	assert(s.begin(clock, true));
	s.client(true, true);
	s.renderOverride = true;
	clock.raw = 30;
	assert(s.adjustLocalSpeed(clock, 5) && clock.rate == 46 && clock.enabled);
	assert(s.renderLimit(clock.raw, uncapped) == 30);
	s.client(false, false); // Pausing must not release ownership of the speed.
	clock.raw = 480;
	assert(s.restartSpeed(clock.raw) == 41 && s.restartSpeed(uncapped) == 41);
	for (int i = 0; i < 10; ++i) assert(s.adjustLocalSpeed(clock, -5));
	assert(clock.rate == 15 && clock.enabled);
	for (int i = 0; i < 10; ++i) assert(s.adjustLocalSpeed(clock, 5));
	assert(clock.rate == 60 && clock.enabled && clock.raw == 480);
	assert(s.finish(clock, limit) && s.restartSpeed(30) == 30);
	clock.raw = 30;
	s.request(30, true, limit);
	s.clockFixture = true;
	assert(s.begin(clock, true));
	assert(!s.adjustLocalSpeed(clock, 5) && clock.rate == 30);
}

void backgroundSkirmish()
{
	for (int initial : {15, 41, 60})
	{
		Clock clock;
		clock.raw = initial;
		Session s;
		bool limit = true;
		s.request(initial, true, limit);
		assert(s.begin(clock, true));
		s.client(true, false);
		assert(s.consumeReset());
		const int rate = initial == 15 ? 60 : initial == 60 ? 15 : 31;
		for (int i = 0; i < 9 && clock.rate != rate; ++i)
			assert(s.adjustLocalSpeed(clock, initial == 15 ? 5 : -5));
		assert(clock.rate == rate && clock.raw == initial);

		// The previous short foreground interval must not trigger an
		// immediate tick just because the next display will be throttled.
		const float quarter = 0.25f / rate;
		float phase = quarter;
		s.sampleInterval(quarter, rate);
		s.client(true, false, clock.rate);
		assert(s.active && !s.step && !s.consumeReset() && s.hasInterval(rate));
		const int cap = s.renderLimit(clock.raw, uncapped);
		assert(cap == rate + 1);
		assert(!TimeForTick(phase, s.tickDelta(quarter, rate), rate));

		bool updated = false;
		int ticks = 0, steps = 0;
		for (int i = 0; i < cap; ++i)
		{
			const float dt = 1.0f / cap;
			s.sampleInterval(dt, rate);
			s.client(true, updated, clock.rate);
			assert(!s.consumeReset() && s.step == updated);
			if (s.step) ++steps;
			updated = TimeForTick(phase, s.tickDelta(dt, rate), rate);
			if (updated) ++ticks;
		}
		assert(ticks == rate && steps + int(updated) == ticks);

		// A minimized window can return after a long sleep. Admit only
		// the usual single hitch tick without losing the half-tick phase.
		s.sampleInterval(120.0f, rate);
		s.client(true, updated);
		assert(!s.consumeReset() && s.step == updated && !s.jitterCredit);
		assert(s.renderLimit(clock.raw, uncapped) == uncapped);
		assert(TimeForTick(phase, s.tickDelta(120.0f, rate), rate));
		assert(phase > 1.99f * quarter && phase < 2.01f * quarter);
		s.sampleInterval(quarter, rate);
		s.client(true, true);
		assert(s.step && !TimeForTick(phase, s.tickDelta(quarter, rate), rate));

		// A queued hotkey can change speed after the client decision.
		s.client(true, false, clock.rate);
		assert(s.adjustLocalSpeed(clock, rate == 60 ? -5 : 5));
		assert(s.renderLimit(clock.raw, uncapped) == clock.rate + 1);
		s.client(false, false); // A true pause still resets the session phase.
		assert(!s.active && s.step && s.consumeReset() && !s.backgroundRate);
		s.client(true, false, clock.rate);
		assert(s.active && !s.step && s.consumeReset());
		assert(s.renderLimit(clock.raw, uncapped) == clock.rate + 1);
		s.onRenderLimitSet(); // An explicit cap wins even at the original slider speed.
		assert(s.renderLimit(clock.raw, uncapped) == clock.raw);
		assert(s.finish(clock, limit) && !s.backgroundRate);
	}
}

void scriptControls()
{
	struct Camera
	{
		int multiplier = 1;
		int getTimeMultiplier() const { return multiplier; }
	} view;
	Session &s = Current();
	Clock clock;
	bool limit = true;
	for (int rate = 15; rate <= 60; ++rate)
	{
		clock.raw = rate;
		s.request(rate, true, limit);
		assert(s.begin(clock, true));
		s.client(true, false);
		assert(s.consumeReset() && !s.step && !s.useScriptClock(&view));

		// A camera path can change the multiplier within the client update.
		view.multiplier = 3;
		assert(s.useScriptClock(&view));
		s.client(false, false);
		assert(s.step && s.consumeReset() && s.useScriptClock(&view));
		view.multiplier = 1;
		assert(!s.useScriptClock(&view));
		s.client(true, false);
		assert(s.consumeReset() && !s.step && clock.rate == rate);

		// A script can raise, lower or restore the cap, even to the same value.
		for (int cap : {60, 15, 30, rate})
		{
			s.onScriptLimit();
			s.onRenderLimitSet();
			clock.raw = cap;
			s.client(true, false);
			assert(s.useScriptClock(&view) && s.step && !s.active);
			assert(s.renderLimit(cap, uncapped) == cap && s.restartSpeed(cap) == rate);
			assert(clock.enabled && clock.rate == rate);
		}
		assert(s.consumeReset());
		OnManualSpeed();
		clock.raw = 120;
		s.client(true, false);
		assert(!s.useScriptClock(&view) && s.active && !s.step && s.consumeReset());
		assert(s.renderLimit(clock.raw, uncapped) == 120 && clock.rate == rate);
		s.onScriptLimit();
		assert(s.useScriptClock(&view));
		assert(s.adjustLocalSpeed(clock, rate == 60 ? -1 : 1));
		s.onScriptLimit();
		view.multiplier = 3;
		assert(!s.useScriptClock(&view) && clock.rate == (rate == 60 ? 59 : rate + 1));
		assert(s.finish(clock, limit) && limit && !clock.enabled && clock.rate == 24);
		assert(!s.useScriptClock(&view) && !ExplicitSpeed());
		view.multiplier = 1;
	}
	s.onScriptLimit();
	assert(!s.scriptLimit);
	clock.raw = 30;
	s.request(30, true, limit);
	s.clockFixture = true;
	assert(s.begin(clock, true));
	view.multiplier = 3;
	s.onScriptLimit();
	assert(!s.useScriptClock(&view) && !s.scriptLimit);
	assert(s.finish(clock, limit));
}

void animatedShell()
{
	Clock clock;
	bool limit = true;
	Session &s = Current();
	s.menuClient(&clock, 30, true, false);
	assert(!s.useMenuRate() && s.step);
	s.menuRequested = true;
	clock.raw = 41;
	s.menuClient(&clock, 30, true, false);
	assert(!s.useMenuRate() && s.renderLimit(41, uncapped) == 41);
	clock.raw = 30;
	clock.enabled = true;
	s.menuClient(&clock, 30, true, false);
	assert(!s.useMenuRate());
	clock.enabled = false;
	clock.limit = false;
	s.menuClient(&clock, 30, true, false);
	assert(!s.useMenuRate());
	clock.limit = true;
	float elapsed = 0;
	int ticks = 0, steps = 0;
	bool updated = true;
	for (int i = 0; i < 120; ++i)
	{
		s.menuClient(&clock, 30, true, updated);
		assert(s.useMenuRate() && !Active() && VisualStepsActive() && !s.ownsLocalSpeed());
		assert(AdvanceVisualStep() == updated);
		assert(s.consumeReset() == (i == 0));
		const int render = s.renderLimit(clock.raw, uncapped);
		assert(render == 120);
		if (s.step) ++steps;
		updated = TimeForTick(elapsed, 1.0f / render, 30);
		if (updated) ++ticks;
	}
	assert(ticks == 30 && steps == 30);
	s.menuClient(&clock, 30, false, false); // Pause, focus loss or hidden shell.
	assert(s.consumeReset() && !s.useMenuRate() && s.step && s.renderLimit(30, uncapped) == 30);
	s.menuClient(&clock, 30, true, false);
	assert(s.consumeReset() && s.useMenuRate() && !s.step);
	s.onRenderLimitSet(); // An explicit script cap wins even if it is also 30.
	assert(!s.useMenuRate() && s.renderLimit(30, uncapped) == 30);
	s.menuClient(&clock, 30, true, false);
	assert(!s.useMenuRate() && s.step);
	s.finish(clock, limit);
	assert(!s.menuRequested && !s.renderOverride);
	s.menuRequested = true;
	s.menuClient(&clock, 30, true, false);
	assert(s.finish(clock, limit) && s.step && !s.menuActive);
	assert(!clock.enabled && clock.rate == 24 && clock.raw == 30 && limit);
	clock.raw = 41;
	s.request(41, true, limit);
	assert(s.begin(clock, true) && clock.rate == 41 && s.ownsLocalSpeed());
	assert(s.finish(clock, limit) && !VisualStepsActive());
}

void keyRepeat()
{
	using Repeat = rts::input::KeyRepeat<333, 67>;
	for (const unsigned start : {0U, 12345U, 0xffffff00U, 0xfffffe90U})
	{
		assert(!Repeat::due(start + 332, start));
		assert(Repeat::due(start + 333, start));
		const unsigned repeat = Repeat::afterRepeat(start + 333);
		assert(!Repeat::due(start + 333, repeat));
		assert(!Repeat::due(start + 399, repeat));
		assert(Repeat::due(start + 400, repeat));

		for (unsigned fps : {60U, 100U, 120U, 144U, 200U, 240U, 480U})
		{
			unsigned pressed = start, last = start, count = 0;
			for (unsigned frame = 0; frame < fps * 2; ++frame)
			{
				const unsigned now = start + frame * 1000 / fps;
				if (!Repeat::due(now, pressed)) continue;
				const unsigned wait = count ? 67 : 333;
				assert(now - last >= wait && now - last < wait + (999 + fps) / fps);
				pressed = Repeat::afterRepeat(now);
				last = now;
				++count;
			}
			assert(count >= 20 && count <= 25);
		}
	}
}

void settings()
{
	using namespace rts::performance;
	UseNativeDefaults() = false;
	assert(!_putenv_s("RTS_MENU_CADENCE", "1") && !MenuSelected());
	assert(!_putenv_s("RTS_SKIRMISH_CADENCE", "1") && Selected() == Mode::Off);
	UseNativeDefaults() = true;
	assert(MenuSelected());
	for (const char *v : {"0", "2", "01", "true", ""})
		assert(!_putenv_s("RTS_MENU_CADENCE", v) && !MenuSelected());
	assert(Selected() == Mode::Local);
	assert(!_putenv_s("RTS_SKIRMISH_CADENCE", "2") && Selected() == Mode::VisualFixture);
	assert(!_putenv_s("RTS_SKIRMISH_CADENCE", "3") && Selected() == Mode::ClockFixture);
	for (const char *v : {"0", "10", "4", "true", ""})
		assert(!_putenv_s("RTS_SKIRMISH_CADENCE", v) && Selected() == Mode::Off);
	Clock clock;
	Current().request(30, true, true);
	assert(Current().begin(clock, true));
	Current().client(true, false);
	assert(Active() && !AdvanceVisualStep() && DisplayLimit(30, uncapped) == uncapped);
	OnManualSpeed();
	assert(!ExplicitSpeed() && DisplayLimit(30, uncapped) == 30);
	bool limit = true;
	assert(Current().finish(clock, limit) && !ExplicitSpeed());
	assert(!Active() && AdvanceVisualStep());
	OnManualSpeed();
	assert(ExplicitSpeed());
}
}
#endif

int main()
{
#ifdef RTS_HAS_LOCAL_MOTION
	localMotion();
#endif
#ifdef RTS_HAS_SKIRMISH_CADENCE
	cameraEase();
	cameraProbe();
	for (int fps : {100, 144, 200, 240})
		for (int rate : {15, 30, 41, 60})
			run(rate, fps);
	for (int rate : {15, 30, 41, 60})
		for (bool fixture : {false, true})
			jitter(rate, fixture);
	jitterResets();
	guards();
	localControls();
	backgroundSkirmish();
	scriptControls();
	TestDebrisCadence();
	TestScriptCameraCadence();
	TestWarningCadence();
	animatedShell();
	keyRepeat();
	settings();
#else
	assert(!rts::skirmish_cadence::Active() && rts::skirmish_cadence::AdvanceVisualStep());
#endif
}
