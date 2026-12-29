/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/SkirmishCadence.h"

namespace rts { namespace warning_cadence {

// Outside an eligible local skirmish, preserve the legacy per-update behavior.
// In particular, the separate shell cadence does not change warning timing.
inline bool ShouldAdvance(bool active, bool advanced)
{
	return !active || advanced;
}

inline bool ShouldAdvance()
{
	return ShouldAdvance(skirmish_cadence::Active(), skirmish_cadence::AdvanceVisualStep());
}

} }
