/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/ScriptCameraCadence.h"
#include <cassert>
#include <initializer_list>

#ifdef RTS_HAS_SKIRMISH_CADENCE
static void TestScriptCameraCadence()
{
	using namespace rts::script_camera;
	using namespace rts::skirmish_cadence;
	Session session;
	assert(SelectWaypointStep(session, true, false, false, 1) == WaypointStep::Display);
	session.menuActive = true;
	session.step = false;
	assert(SelectWaypointStep(session, true, false, false, 1) == WaypointStep::Display);
	session.menuActive = false;
	session.started = true;
	for (bool advanced : {false, true})
	{
		session.client(true, advanced);
		assert(SelectWaypointStep(session, false, false, false, 1) == WaypointStep::Display);
		assert(SelectWaypointStep(session, true, true, false, 1) == WaypointStep::Display);
		assert(SelectWaypointStep(session, true, false, true, 1) == WaypointStep::Display);
		assert(SelectWaypointStep(session, true, false, false, 3) == WaypointStep::Display);
	}
	session.client(false, false);
	assert(SelectWaypointStep(session, true, false, false, 1) == WaypointStep::Display);

	// Start a move in logic. The client consumes the previous update before
	// the next logic check. With a partial tick at 30/100 the first script
	// check comes after only three 10 ms draws, too early for a 32 ms move
	// if its clock accumulates display times.
	for (int rate : {15, 30, 41, 60})
		for (int fps : {100, 144, 240})
		{
			float residual = 0.25f / rate;
			float elapsed = 0;
			bool updated = true;
			int checks = 0;
			for (int draw = 1; draw <= fps && checks < 4; ++draw)
			{
				session.client(true, updated);
				const auto step = SelectWaypointStep(session, true, false, false, 1);
				assert(step == (updated ? WaypointStep::Logic : WaypointStep::Hold));
				if (step == WaypointStep::Logic) elapsed += 1000.0f / 30;
				updated = TimeForTick(residual, 1.0f / fps, rate);
				if (!updated) continue;
				++checks;
				if (checks == 1 && rate == 30 && fps == 100) assert(draw == 3);
				assert(elapsed > 32.0f);
				// Stock can signal arrival at equality, then clears the
				// movement only on the following tick (strict greater-than).
				assert((elapsed == 100.0f) == (checks == 3));
				assert((elapsed > 100.0f) == (checks == 4));
			}
			assert(checks == 4);
		}
}
#endif
