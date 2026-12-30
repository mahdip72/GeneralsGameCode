/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/SkirmishCadence.h"

#ifdef RTS_HAS_SKIRMISH_CADENCE
namespace rts { namespace script_camera {

enum class WaypointStep { Display, Hold, Logic };

// Keep the shell's continuous path. A paced skirmish must publish arrivals
// and completion only on the client visit after a completed logic tick.
inline WaypointStep SelectWaypointStep(const skirmish_cadence::Session &session,
	bool tactical, bool frozen, bool halted, int multiplier)
{
	if (!session.active || !tactical || frozen || halted || multiplier != 1)
		return WaypointStep::Display;
	return session.step ? WaypointStep::Logic : WaypointStep::Hold;
}

} }
#endif
