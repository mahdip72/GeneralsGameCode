/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/WarningCadence.h"
#include <cassert>

// A timing model for the two UI effects; this does not instantiate the game UI.
static void TestWarningCadence()
{
    using rts::warning_cadence::ShouldAdvance;
    assert(ShouldAdvance(false, false));
    assert(ShouldAdvance(false, true));
    assert(!ShouldAdvance(true, false));
    assert(ShouldAdvance(true, true));

#ifdef RTS_HAS_SKIRMISH_CADENCE
    using rts::skirmish_cadence::Current;
    using rts::skirmish_cadence::Session;
    const Session saved = Current();
    const int renderRates[] = {60, 100, 120, 144, 240};

    for (int rate = 15; rate <= 60; ++rate)
    {
        for (unsigned r = 0; r < sizeof(renderRates) / sizeof(renderRates[0]); ++r)
        {
            const int fps = renderRates[r];
            Session &session = Current();
            session = Session();
            session.fixture = true;
            int steps = 0;
            int remaining = 150;
            int flips = 0;
            bool glowOn = true;
            bool enabled = false; // triggerRadarAttackGlow disables the window.
            int alpha = 255;
            const int draws = (151 * fps + rate - 1) / rate;
            for (int draw = 1; draw <= draws; ++draw)
            {
                const bool advanced = draw * rate / fps != (draw - 1) * rate / fps;
                session.client(true, advanced);
                assert(ShouldAdvance() == advanced);
                if (ShouldAdvance())
                {
                    ++steps;
                    if (glowOn)
                    {
                        if (--remaining <= 0)
                        {
                            glowOn = false;
                            enabled = true;
                        }
                        else if (remaining % 15 == 0)
                        {
                            enabled = !enabled;
                            ++flips;
                        }
                    }
                    // Begin with an aged message so each logic step fades it.
                    const int amount = static_cast<int>((100 + steps) * 0.01f);
                    alpha = alpha < amount ? 0 : alpha - amount;
                }

                const int expectedSteps = draw * rate / fps;
                const int expectedFlips = expectedSteps / 15 < 9 ? expectedSteps / 15 : 9;
                assert(steps == expectedSteps);
                assert(remaining == (steps < 150 ? 150 - steps : 0));
                assert(flips == expectedFlips);
                assert(glowOn == (steps < 150));
                assert(enabled == (steps >= 150 || (expectedFlips % 2) != 0));
                assert(alpha == 255 - steps - (steps > 99 ? steps - 99 : 0));
            }
            assert(steps == 151 && remaining == 0 && flips == 9 && alpha == 52);
        }
    }

    Session &session = Current();
    session = Session();
    session.fixture = true;
    session.client(true, false);
    int retriggered = 150;
    if (ShouldAdvance()) --retriggered;
    assert(retriggered == 150); // A new trigger on a repeated presentation is retained.
    session.client(true, true);
    if (ShouldAdvance()) --retriggered;
    assert(retriggered == 149);
    session.client(true, false);
    if (ShouldAdvance()) --retriggered;
    assert(retriggered == 149);

    // Ineligible/paused local sessions and the separate shell mode retain stock behavior.
    session.client(false, false);
    assert(ShouldAdvance());
    session = Session();
    session.menuActive = true;
    session.step = false;
    assert(ShouldAdvance());
    Current() = saved;
#else
    assert(ShouldAdvance()); // Legacy platforms have no opt-in skirmish cadence.
#endif
}
