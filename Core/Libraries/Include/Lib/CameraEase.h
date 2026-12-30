/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/SkirmishCadence.h"

#ifdef RTS_HAS_SKIRMISH_CADENCE
namespace rts { namespace camera_ease {

// Game owner only. The tactical view has a single fixed-angle input rotation.
// Never retain a view, touch a simulation clock or advance a camera counter.
struct Pilot
{
	int rate = 0;
	float phase = 0;
	float startPhase = 0;
	bool rotating = false;
	bool command = false;

	void frame(bool enabled, float residual, int ticks)
	{
		if (!enabled || ticks < 15 || ticks > 60 ||
			!(residual >= 0 && residual < 1.0f / ticks))
			ticks = 0;
		if (!ticks || ticks != rate) rotating = false;
		rate = ticks;
		phase = ticks ? residual * ticks : 0;
	}

	void start(float turns, int milliseconds, float easeIn, float easeOut)
	{
		rotating = command && rate && (turns == 0.125f || turns == -0.125f) &&
			milliseconds == 500 && easeIn == 100 && easeOut == 400;
		startPhase = phase;
	}

	// The end angle is known. Sample inside the current interval, leaving
	// completion and the exact endpoint to rotateCameraOneFrame().
	float progress(int frameIndex, int count) const
	{
		if (!rotating || frameIndex < 0 || count <= 0) return 0;
		if (frameIndex >= count) return 1;
		// A command can arrive just before a tick. Start at the displayed
		// pose and ease over the time remaining to the original endpoint.
		const float elapsed = frameIndex + phase - startPhase;
		return elapsed > 0 && count > startPhase ? elapsed / (count - startPhase) : 0;
	}
};

inline Pilot &Current()
{
	static Pilot pilot;
	return pilot;
}

inline void BeginFrame(float residual, int rate)
{
	static const bool enabled = performance::IsOne(std::getenv("RTS_CAMERA_EASE"));
	const auto &session = skirmish_cadence::Current();
	Current().frame(enabled && performance::UseNativeDefaults() && session.active &&
		!session.renderOverride, residual, rate);
}

// Script actions can request exactly the same angles and timing. Only arm
// the input path during dispatch, or during an explicit diagnostic command.
struct CommandScope
{
	bool previous;
	CommandScope() : previous(Current().command) { Current().command = true; }
	~CommandScope() { Current().command = previous; }
	CommandScope(const CommandScope &) = delete;
	CommandScope &operator=(const CommandScope &) = delete;
};

} }
#endif
