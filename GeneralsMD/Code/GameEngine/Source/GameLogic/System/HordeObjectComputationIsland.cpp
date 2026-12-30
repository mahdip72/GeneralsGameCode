/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#include "PreRTS.h"

#if defined(_WIN64) && defined(_M_X64)
#include "GameLogic/HordeObjectComputationIsland.h"
#if defined(DIRECT_UPDATEMODULE_ACCESS)
#include "UpdateStream.h"
#define RTS_ZH_HORDE_STREAM
#endif
#endif
#include "Lib/HordeObjectComputationIslandAdapter.inl"
