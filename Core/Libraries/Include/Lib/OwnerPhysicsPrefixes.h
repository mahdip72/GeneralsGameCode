/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/JobFloatingPointState.h"
#include "Lib/JobSystem.h"
#include "Lib/NativePerformance.h"
#include "Lib/PhysicsIntegrationKernel.h"

namespace rts { namespace owner_physics {

enum class DirectMode { Off, Local, Replay };

struct Options
{
	bool enabled;
	bool headless;
	bool direct;
	bool directReplay;

	static Options read(bool native, const char *pilot, const char *replay,
		const char *directPilot = nullptr, const char *replayPilot = nullptr)
	{
		const bool reuse = native && performance::IsOne(pilot);
		return { reuse, performance::IsOne(replay),
			native && !reuse && performance::IsOne(directPilot), performance::IsOne(replayPilot) };
	}

	bool allows(bool offlineSkirmish, bool isHeadless, bool parallel, bool shadow, bool observing) const
	{
		return enabled && offlineSkirmish && (!isHeadless || headless) &&
			parallel && !shadow && !observing;
	}

	// Playback needs independent permission even for a rendered replay.
	// A headless non-playback run never qualifies as a local skirmish.
	DirectMode selectDirect(bool offlineSkirmish, bool playback, bool isHeadless,
		bool parallel, bool shadow, bool observing) const
	{
		if (!direct || !offlineSkirmish || !parallel || shadow || observing)
			return DirectMode::Off;
		if (playback) return directReplay ? DirectMode::Replay : DirectMode::Off;
		return isHeadless ? DirectMode::Off : DirectMode::Local;
	}
};

// Only the batch owner can see this staging area. Publish readiness after
// the entire batch passes, never a prefix. An unsuccessful attempt leaves
// the ordinary scheduling path responsible for the whole batch.
inline bool prepare(const PhysicsIntegrationSnapshot *snapshots, unsigned count,
	PhysicsIntegrationOutput *outputs, unsigned workers)
{
	if (!snapshots || !outputs || count > PHYSICS_INTEGRATION_MAXIMUM_SNAPSHOTS ||
		JobSystem::chooseRangeCount(count, PHYSICS_INTEGRATION_DEFAULT_MINIMUM_GRAIN, workers) <= 1)
		return false;

	// Workers run this same kernel in the submitting thread's FP mode.
	// Restore its status flags too, even when a later item is invalid.
	const JobFloatingPointState state;
	JobFloatingPointScope restore(state);
	for (unsigned i = 0; i < count; ++i)
	{
		if (!ComputePhysicsIntegrationPrefix(snapshots[i], outputs[i]) ||
			!ValidatePhysicsIntegrationOutput(snapshots[i], outputs[i]))
			return false;
	}
	return true;
}

} }
