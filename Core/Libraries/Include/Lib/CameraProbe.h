/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/CameraEase.h"

#ifdef RTS_HAS_SKIRMISH_CADENCE
#include <vector>

namespace rts { namespace camera_probe {

// Measured on the game owner, immediately after submitting a visible frame.
// Join these ordinals to the final frame-integrity receipt for completion.
struct Sample
{
	unsigned long long ordinal;
	long long qpc;
	unsigned frame, turn;
	float yaw, delta, x, y, z;
	bool step;
};

inline float Difference(float to, float from)
{
	constexpr float pi = 3.14159265358979323846f;
	float d = to - from;
	if (d > pi) d -= 2 * pi;
	if (d < -pi) d += 2 * pi;
	return d;
}

struct Trace
{
	std::vector<Sample> samples;
	unsigned long long first = 0;
	unsigned turns = 0, completed = 0, turnDisplays = 0, steps = 0, repeats = 0, repeatMoves = 0;
	float previous = 0, target = 0, maxDelta = 0;
	bool active = false, failed = false, ease = false;

	void begin(unsigned long long submitted, float yaw, bool easing)
	{
		*this = Trace();
		samples.reserve(8192);
		first = submitted + 1;
		previous = yaw;
		ease = easing;
		active = true;
	}

	bool valid(unsigned measureFrames, unsigned long long submitted) const
	{
		return !failed && turns == measureFrames / 30 && turns == completed &&
			steps == measureFrames && first + samples.size() == submitted + 1 &&
			repeats && (ease ? repeatMoves > 0 : repeatMoves == 0);
	}

	// Start a 500 ms user turn on each new second of the measured interval.
	// Commands are issued by the runner after the preceding display and tick.
	float command(unsigned elapsedFrames, unsigned measureFrames, bool idle)
	{
		if (!active || elapsedFrames >= measureFrames || elapsedFrames < turns * 30) return 0;
		if (elapsedFrames != turns * 30 || !idle || completed != turns)
		{
			failed = true;
			return 0;
		}
		const float rotations = (turns++ % 2) ? -0.125f : 0.125f;
		target = previous + 6.28318530717958647692f * rotations;
		return rotations;
	}

	void observe(Sample sample, bool idle)
	{
		if (!active || failed) return;
		if (samples.size() >= 65536 || sample.ordinal != first + samples.size() ||
			!(sample.yaw >= -7 && sample.yaw <= 7) || sample.qpc <= 0 ||
			(!samples.empty() && (sample.qpc < samples.back().qpc ||
				sample.frame - samples.back().frame != unsigned(sample.step))))
		{
			failed = true;
			return;
		}
		sample.delta = Difference(sample.yaw, previous);
		previous = sample.yaw;
		if (sample.step) ++steps;
		sample.turn = 0;
		if (completed != turns)
		{
			sample.turn = turns;
			++turnDisplays;
			const float magnitude = sample.delta < 0 ? -sample.delta : sample.delta;
			if (magnitude > maxDelta) maxDelta = magnitude;
			if (!sample.step)
			{
				++repeats;
				if (magnitude > 0.000001f) ++repeatMoves;
			}
			if (idle)
			{
				const float error = Difference(sample.yaw, target);
				if (!(error >= -0.0001f && error <= 0.0001f)) failed = true;
				++completed;
			}
		}
		samples.push_back(sample);
	}
};

inline Trace &Current()
{
	static Trace probe;
	return probe;
}

} }
#endif
