/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#define RTS_HAS_SKIRMISH_CADENCE 1
#include "NativePerformance.h"
#endif

namespace rts { namespace skirmish_cadence {
#ifdef RTS_HAS_SKIRMISH_CADENCE

// Game-thread only. Do not use this state from an asynchronous render owner.
// A fixture with a clock supplied by the runner may exercise visual stepping.
// ClockFixture goes through the ordinary new game message and pacer instead.
enum class Mode { Off, Local, VisualFixture, ClockFixture };

inline bool MenuSelected()
{
	return performance::UseNativeDefaults() && performance::IsOne(std::getenv("RTS_MENU_CADENCE"));
}

inline Mode Selected()
{
	if (!performance::UseNativeDefaults()) return Mode::Off;
	const char *v = std::getenv("RTS_SKIRMISH_CADENCE");
	if (!v || !v[0] || v[1]) return Mode::Off;
	switch (*v)
	{
		case '1': return Mode::Local;
		case '2': return Mode::VisualFixture;
		case '3': return Mode::ClockFixture;
		default: return Mode::Off;
	}
}

struct Session
{
	int requested = 0;
	int priorLogic = 0;
	bool priorLimit = false;
	bool started = false;
	bool fixture = false;
	bool active = false;
	bool step = true;
	bool resetClock = false;
	bool renderOverride = false;
	bool scriptLimit = false;
	bool manualLogic = false;
	bool clockFixture = false;
	bool menuRequested = false;
	bool menuActive = false;
	int backgroundRate = 0;

	int intervalRate = 0;
	float intervalSeconds = 0;
	float jitterCredit = 0;

	void clearInterval()
	{
		intervalRate = 0;
		intervalSeconds = jitterCredit = 0;
	}

	// Sample once at the end of the frame. The next client (including WW3D)
	// and logic update must read the same interval without spending it twice.
	void sampleInterval(float measured, int rate)
	{
		if (!started || !active || fixture || renderOverride || scriptLimit ||
			rate < 15 || rate > 60 || !(measured > 0))
		{
			clearInterval();
			return;
		}
		const float period = 1.0f / rate;
		if (rate != intervalRate)
			jitterCredit = 0;
		intervalRate = rate;
		// A hitch advances one tick and leaves no debt. Ordinary jitter may
		// borrow at most one tick of spare time from subsequent short frames.
		const float available = measured >= 2 * period ? period : measured + jitterCredit;
		intervalSeconds = available < period ? available : period;
		const float excess = available - intervalSeconds;
		jitterCredit = excess < period ? excess : period;
	}

	bool hasInterval(int rate) const { return intervalRate && rate == intervalRate; }

	float tickDelta(float measured, int rate) const
	{
		return hasInterval(rate) ? intervalSeconds : measured;
	}

	// Preserve the slider speed independently of later render cap changes.
	void request(int speed, bool eligible, bool limit)
	{
		if (started) return;
		*this = Session();
		if (eligible && speed >= 15 && speed <= 60)
		{
			requested = speed;
			priorLimit = limit;
		}
	}

	template<class Pacer>
	bool begin(Pacer &pacer, bool eligible)
	{
		if (!requested || started) return false;
		if (!eligible || renderOverride || pacer.isLogicTimeScaleEnabled() ||
			!pacer.isFramesPerSecondLimitEnabled() ||
			pacer.getFramesPerSecondLimit() != requested)
		{
			*this = Session();
			return false;
		}
		priorLogic = pacer.getLogicTimeScaleFps();
		pacer.setLogicTimeScaleFps(requested);
		pacer.enableLogicTimeScale(true);
		started = true;
		resetClock = true;
		return true;
	}

	void client(bool eligible, bool advanced, int unfocusedRate = 0)
	{
		const bool wasActive = active;
		active = (started || fixture) && eligible && !scriptLimit;
		step = !active || advanced;
		// Losing focus changes only the display budget. Preserve the pending
		// visual step, the previous pacer interval and the partial tick.
		backgroundRate = active && ownsLocalSpeed() ? unfocusedRate : 0;
		if (started && active != wasActive)
		{
			resetClock = true;
			clearInterval();
		}
	}

	// The shell borrows only the visual-step decision. It never owns the
	// skirmish speed, enables camera easing or rewrites a saved preference.
	template<class Pacer>
	void menuClient(const Pacer *pacer, int rate, bool eligible, bool advanced)
	{
		const bool wasActive = menuActive;
		menuActive = menuRequested && eligible && !renderOverride && !started && !fixture &&
			pacer && pacer->isFramesPerSecondLimitEnabled() && !pacer->isLogicTimeScaleEnabled() &&
			pacer->getFramesPerSecondLimit() == rate;
		step = !menuActive || advanced;
		if (menuActive != wasActive) resetClock = true;
	}

	bool useMenuRate() const { return menuActive && !renderOverride; }

	void onRenderLimitSet()
	{
		clearInterval();
		if (requested || menuRequested) renderOverride = true;
	}

	int renderLimit(int raw, int uncapped) const
	{
		if (useMenuRate()) return 120;
		if (!started || !active || renderOverride || requested != raw) return raw;
		// At or below the logic rate the engine ticks immediately, even on
		// entry with a short foreground interval. Keep the accumulator path.
		return backgroundRate ? backgroundRate + 1 : uncapped;
	}

	bool ownsLocalSpeed() const { return started && !clockFixture; }

	// A map FPS action sets both clocks in the original game. A player
	// changing the render cap alone still keeps the local slider speed.
	void onScriptLimit()
	{
		if (ownsLocalSpeed() && !manualLogic)
		{
			clearInterval();
			scriptLimit = true;
		}
	}

	// Camera paths can change the multiplier during the client update, after
	// eligibility was sampled. Read the live value for the following tick.
	// Keep the stored scale intact for pause, restart and world teardown.
	template<class View>
	bool useScriptClock(View *view) const
	{
		return ownsLocalSpeed() && !manualLogic &&
			(scriptLimit || (view && view->getTimeMultiplier() > 1));
	}

	int restartSpeed(int raw) const
	{
		return ownsLocalSpeed() ? requested : raw;
	}

	template<class Pacer>
	bool adjustLocalSpeed(Pacer &pacer, int delta)
	{
		if (!ownsLocalSpeed()) return false;
		clearInterval();
		manualLogic = true;
		scriptLimit = false;
		// A lower display cap or a paused display must never turn off the
		// simulation clock. Only change its finite skirmish slider value.
		const int rate = pacer.getLogicTimeScaleFps() + delta;
		pacer.setLogicTimeScaleFps(rate < 15 ? 15 : rate > 60 ? 60 : rate);
		if (backgroundRate) backgroundRate = pacer.getLogicTimeScaleFps();
		return true;
	}

	bool consumeReset()
	{
		const bool reset = resetClock;
		resetClock = false;
		return reset;
	}

	template<class Pacer, class Flag>
	bool finish(Pacer &pacer, Flag &limit)
	{
		const bool reset = started || menuActive;
		if (started)
		{
			pacer.setLogicTimeScaleFps(priorLogic);
			pacer.enableLogicTimeScale(false);
			limit = priorLimit;
		}
		*this = Session();
		return reset;
	}
};

inline Session &Current()
{
	static Session session;
	return session;
}

// Switches and hotkeys outside a local session are process preferences.
// Local controls and scripts expire when the match restores its clock.
inline bool &ExplicitSpeed()
{
	static bool explicitSpeed = false;
	return explicitSpeed;
}

inline void OnManualSpeed()
{
	if (!Current().ownsLocalSpeed()) ExplicitSpeed() = true;
	if (Current().started)
	{
		Current().onRenderLimitSet();
		Current().scriptLimit = false;
	}
}

inline bool Active() { return Current().active; }
inline bool VisualStepsActive() { return Active() || Current().menuActive; }
inline bool AdvanceVisualStep() { return Current().step; }
inline int DisplayLimit(int raw, int uncapped) { return Current().renderLimit(raw, uncapped); }

// Use the existing one-tick limit. A slow display never triggers an
// unbounded catch-up loop, nor do we discard a partial tick every draw.
inline bool TimeForTick(float &elapsed, float delta, int rate)
{
	const float period = 1.0f / rate;
	elapsed += delta < period ? delta : period;
	if (!(elapsed >= period)) return false;
	elapsed -= period;
	return true;
}

#else
inline bool Active() { return false; }
inline bool VisualStepsActive() { return false; }
inline bool AdvanceVisualStep() { return true; }
inline int DisplayLimit(int raw, int) { return raw; }
#endif
} }
