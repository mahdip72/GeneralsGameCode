/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2025 Electronic Arts Inc.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/
#include "PreRTS.h"

#include "Common/FramePacer.h"
#include "Lib/SkirmishCadence.h"
#include "Lib/AnimatedMenuBenchmarkOptions.h"
#include "Common/SkirmishAITestRunner.h"

#include "GameClient/View.h"

#include "GameLogic/GameLogic.h"
#include "GameLogic/ScriptEngine.h"

#include "GameNetwork/NetworkDefs.h"
#include "GameNetwork/NetworkInterface.h"


FramePacer* TheFramePacer = nullptr;

FramePacer::FramePacer()
{
	// Set the time slice size to 1 ms.
	timeBeginPeriod(1);

	m_maxFPS = BaseFps;
	m_logicTimeScaleFPS = LOGICFRAMES_PER_SECOND;
	m_updateTime = 1.0f / (Real)BaseFps; // initialized to something to avoid division by zero on first use
	m_enableFpsLimit = FALSE;
	m_enableLogicTimeScale = FALSE;
	m_isTimeFrozen = FALSE;
	m_isGameHalted = FALSE;
}

FramePacer::~FramePacer()
{
	// Restore the previous time slice for Windows.
	timeEndPeriod(1);
}

void FramePacer::update()
{
	// TheSuperHackers @bugfix xezon 05/08/2025 Re-implements the frame rate limiter
	// with higher resolution counters to cap the frame rate more accurately to the desired limit.
	const UnsignedInt maxFps = getActualFramesPerSecondLimit();// allowFpsLimit ? getFramesPerSecondLimit() : RenderFpsPreset::UncappedFpsValue;
	m_updateTime = m_frameRateLimit.wait(maxFps);
#if RTS_ZEROHOUR && defined(RTS_HAS_SKIRMISH_CADENCE)
	auto &session = rts::skirmish_cadence::Current();
	if (session.started && session.active)
		session.sampleInterval(m_updateTime, !TheNetwork && m_enableLogicTimeScale ?
			getActualLogicTimeScaleFps() : 0);
#endif
}

void FramePacer::reset()
{
#if RTS_ZEROHOUR && defined(RTS_HAS_SKIRMISH_CADENCE)
	rts::skirmish_cadence::Current().clearInterval();
#endif
	m_frameRateLimit.reset();
	m_updateTime = 1.0f / (Real)getActualFramesPerSecondLimit();
}

void FramePacer::setFramesPerSecondLimit( Int fps )
{
	DEBUG_LOG(("FramePacer::setFramesPerSecondLimit() - setting max fps to %d (TheGlobalData->m_useFpsLimit == %d)", fps, TheGlobalData->m_useFpsLimit));
#if RTS_ZEROHOUR && defined(RTS_HAS_SKIRMISH_CADENCE)
	rts::skirmish_cadence::Current().onRenderLimitSet();
#endif
	m_maxFPS = fps;
}

Int FramePacer::getFramesPerSecondLimit()  const
{
	return m_maxFPS;
}

void FramePacer::enableFramesPerSecondLimit( Bool enable )
{
	m_enableFpsLimit = enable;
}

Bool FramePacer::isFramesPerSecondLimitEnabled() const
{
	return m_enableFpsLimit;
}

Bool FramePacer::isActualFramesPerSecondLimitEnabled() const
{
	if (rts::animated_menu::ProcessOptions().active)
		return FALSE;
	// The automated live-AI gate must never inherit a startup, map, script,
	// or profile frame limit.  Its armed state is narrower and more durable
	// than the mutable preference flag used by ordinary gameplay.
	if (ShouldBypassFramePacingForSkirmishAITest(IsSkirmishAITestRunnerArmed()))
		return FALSE;

	Bool allowFpsLimit = true;

	if (TheTacticalView != nullptr)
	{
		allowFpsLimit &= TheTacticalView->getTimeMultiplier()<=1 && !TheScriptEngine->isTimeFast();
	}

	if (TheGameLogic != nullptr)
	{
#if defined(_ALLOW_DEBUG_CHEATS_IN_RELEASE)
		allowFpsLimit &= !(!TheGameLogic->isGamePaused() && TheGlobalData->m_TiVOFastMode);
#else	//always allow this cheat key if we're in a replay game.
		allowFpsLimit &= !(!TheGameLogic->isGamePaused() && TheGlobalData->m_TiVOFastMode && TheGameLogic->isInReplayGame());
#endif
	}

	allowFpsLimit &= TheGlobalData->m_useFpsLimit;
	allowFpsLimit &= isFramesPerSecondLimitEnabled();

	return allowFpsLimit;
}

Int FramePacer::getActualFramesPerSecondLimit() const
{
	if (!isActualFramesPerSecondLimitEnabled()) return RenderFpsPreset::UncappedFpsValue;
#if RTS_ZEROHOUR && defined(RTS_HAS_SKIRMISH_CADENCE)
	return rts::skirmish_cadence::DisplayLimit(getFramesPerSecondLimit(), RenderFpsPreset::UncappedFpsValue);
#else
	return getFramesPerSecondLimit();
#endif
}

Real FramePacer::getUpdateTime()  const
{
	return m_updateTime;
}

Real FramePacer::getUpdateFps()  const
{
	return 1.0f / m_updateTime;
}

Real FramePacer::getBaseOverUpdateFpsRatio(Real minUpdateFps)
{
	// Update fps is floored to default 5 fps, 200 ms.
	// Useful to prevent insane ratios on frame spikes/stalls.
	return (Real)BaseFps / std::max(getUpdateFps(), minUpdateFps);
}

void FramePacer::setTimeFrozen(Bool frozen)
{
#if RTS_ZEROHOUR && defined(RTS_HAS_SKIRMISH_CADENCE)
	if (frozen) rts::skirmish_cadence::Current().clearInterval();
#endif
	m_isTimeFrozen = frozen;
}

void FramePacer::setGameHalted(Bool halted)
{
#if RTS_ZEROHOUR && defined(RTS_HAS_SKIRMISH_CADENCE)
	if (halted) rts::skirmish_cadence::Current().clearInterval();
#endif
	m_isGameHalted = halted;
}

Bool FramePacer::isTimeFrozen() const
{
	return m_isTimeFrozen;
}

Bool FramePacer::isGameHalted() const
{
	return m_isGameHalted;
}

void FramePacer::setLogicTimeScaleFps( Int fps )
{
#if RTS_ZEROHOUR && defined(RTS_HAS_SKIRMISH_CADENCE)
	if (fps != m_logicTimeScaleFPS) rts::skirmish_cadence::Current().clearInterval();
#endif
	m_logicTimeScaleFPS = fps;
}

Int FramePacer::getLogicTimeScaleFps() const
{
	return m_logicTimeScaleFPS;
}

void FramePacer::enableLogicTimeScale( Bool enable )
{
#if RTS_ZEROHOUR && defined(RTS_HAS_SKIRMISH_CADENCE)
	if (!enable) rts::skirmish_cadence::Current().clearInterval();
#endif
	m_enableLogicTimeScale = enable;
}

Bool FramePacer::isLogicTimeScaleEnabled() const
{
	return m_enableLogicTimeScale;
}

Int FramePacer::getActualLogicTimeScaleFps(LogicTimeQueryFlags flags) const
{
	if (m_isTimeFrozen && (flags & IgnoreFrozenTime) == 0)
	{
		return 0;
	}

	if (m_isGameHalted && (flags & IgnoreHaltedGame) == 0)
	{
		return 0;
	}

	if (TheNetwork != nullptr)
	{
		return TheNetwork->getFrameRate();
	}

	if (isLogicTimeScaleEnabled())
	{
#if RTS_ZEROHOUR && defined(RTS_HAS_SKIRMISH_CADENCE)
		// Script-controlled displays use the original one-tick-per-update
		// clock, after the ordinary pause, freeze and network decisions.
		if (rts::skirmish_cadence::Current().useScriptClock(TheTacticalView))
			return RenderFpsPreset::UncappedFpsValue;
#endif
		return getLogicTimeScaleFps();
	}

#if RTS_ZEROHOUR && defined(RTS_HAS_SKIRMISH_CADENCE)
	// Override the effective clock only. A shell reset must never leave a
	// manually enabled time scale behind for the next game.
	if (rts::skirmish_cadence::Current().useMenuRate())
		return LOGICFRAMES_PER_SECOND;
#endif

	// Returns uncapped value to align with the render update as per the original game behavior.
	return RenderFpsPreset::UncappedFpsValue;
}

Real FramePacer::getActualLogicTimeScaleRatio(LogicTimeQueryFlags flags) const
{
	return (Real)getActualLogicTimeScaleFps(flags) / LOGICFRAMES_PER_SECONDS_REAL;
}

Real FramePacer::getActualLogicTimeScaleOverFpsRatio(LogicTimeQueryFlags flags) const
{
	const Int rate = getActualLogicTimeScaleFps(flags);
#if RTS_ZEROHOUR && defined(RTS_HAS_SKIRMISH_CADENCE)
	const auto &session = rts::skirmish_cadence::Current();
	if (session.hasInterval(rate) && !TheNetwork)
		return min(1.0f, session.intervalSeconds * rate);
#endif
	// TheSuperHackers @info Clamps ratio to min 1, because the logic
	// frame rate is currently capped by the render frame rate.
	return min(1.0f, (Real)rate / getUpdateFps());
}

Real FramePacer::getLogicTimeStepSeconds(LogicTimeQueryFlags flags) const
{
	return SECONDS_PER_LOGICFRAME_REAL * getActualLogicTimeScaleOverFpsRatio(flags);
}

Real FramePacer::getLogicTimeStepMilliseconds(LogicTimeQueryFlags flags) const
{
	return MSEC_PER_LOGICFRAME_REAL * getActualLogicTimeScaleOverFpsRatio(flags);
}
