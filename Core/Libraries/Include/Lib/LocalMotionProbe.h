/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "LocalMotion.h"

#ifdef RTS_HAS_LOCAL_MOTION
#include <vector>

namespace rts { namespace local_motion {

// One bounded row per submitted display. Sample a continuous target in
// preference to a new one. A scene-visible root can still be occluded.
struct Sample
{
	unsigned object, drawable;
	Point authority, original, displayed;
	float originalX, originalY, screenX, screenY;
};

struct Display
{
	unsigned long long ordinal;
	long long qpc;
	unsigned frame;
	float phase;
	bool step, paired;
	unsigned visible, tracked, matched, independent, rigid, interior, admitted, placed, restored;
	unsigned rejected[unsigned(Reject::Count)];
	unsigned animated, sorted, visiblePlaced, visibleRestored, visibleMoved;
	void reject(Reject why) { ++rejected[unsigned(why)]; }
	Sample sample;
	float dx, dy;
};

struct Probe
{
	std::vector<Display> rows;
	Display current = {};
	unsigned long long first = 0;
	unsigned repeats = 0, paired = 0, moving = 0, steps = 0;
	bool active = false, failed = false, apply = false, sawScene = false;

	void begin(unsigned long long submitted, bool enabled)
	{
		*this = Probe();
		rows.reserve(65536);
		first = submitted + 1;
		active = true;
		apply = enabled;
	}

	void scene()
	{
		if (sawScene) failed = true;
		sawScene = true;
	}

	bool prefer(unsigned id, unsigned draw) const
	{
		return current.admitted == 1 || (!rows.empty() && rows.back().admitted &&
			rows.back().sample.object == id && rows.back().sample.drawable == draw);
	}

	void submit(unsigned long long ordinal, long long qpc, unsigned frame, bool step, float phase)
	{
		if (failed) return;
		unsigned accounted = current.admitted;
		for (unsigned count : current.rejected) accounted += count;
		if (accounted != current.visible || current.visibleRestored != current.visiblePlaced ||
			current.visiblePlaced < current.placed || current.visibleMoved > current.visiblePlaced ||
			(!apply && current.visiblePlaced) ||
			!sawScene || rows.size() >= 65536 || ordinal != first + rows.size() || qpc <= 0 ||
			!(phase >= 0 && phase < 1) || current.placed != (apply ? current.admitted : 0u) ||
			current.restored != current.placed)
		{
			failed = true;
			return;
		}
		current.ordinal = ordinal;
		current.qpc = qpc;
		current.frame = frame;
		current.step = step;
		current.phase = phase;
		if (step) ++steps;
		else ++repeats;
		if (!rows.empty())
		{
			const Display &prev = rows.back();
			if (prev.qpc > qpc || frame < prev.frame || frame - prev.frame != unsigned(step) ||
				(!step && phase < prev.phase))
				failed = true;
			const Sample &a = prev.sample, &b = current.sample;
			if (!step && prev.admitted && current.admitted && a.object == b.object && a.drawable == b.drawable &&
				a.authority.same(b.authority) && a.original.same(b.original) &&
				a.originalX == b.originalX && a.originalY == b.originalY)
			{
				current.paired = true;
				++paired;
				current.dx = b.screenX - a.screenX;
				current.dy = b.screenY - a.screenY;
				if (current.dx * current.dx + current.dy * current.dy > 0.0001f) ++moving;
			}
		}
		rows.push_back(current);
		current = {};
		sawScene = false;
	}

	bool complete(unsigned long long submitted) const
	{
		return !failed && !rows.empty() && first + rows.size() == submitted + 1 &&
			!sawScene && steps && repeats;
	}
};

inline Probe &Trace()
{
	static Probe probe;
	return probe;
}

} }
#endif
