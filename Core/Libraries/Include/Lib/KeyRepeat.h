/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

namespace rts { namespace input {

// Input is polled once per display. Account for the initial delay only on
// the first repeat, then enforce the shorter interval even across clock wrap.
template<unsigned Delay, unsigned Interval>
struct KeyRepeat
{
	static_assert(Interval > 0 && Interval <= Delay, "invalid repeat interval");

	static bool due(unsigned now, unsigned pressed)
	{
		return now - pressed >= Delay;
	}

	static unsigned afterRepeat(unsigned now)
	{
		return now - (Delay - Interval);
	}
};

} }
