/*
** Command & Conquer Generals Zero Hour(tm)
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#include "GameLogic/LogicDefaultOptions.h"
#include <cstdio>
#include <cstdlib>

static void check(bool ok, const char *message)
{
    if (!ok) {
        std::fprintf(stderr, "Zero Hour logic defaults: %s\n", message);
        std::exit(1);
    }
}

int main()
{
    using namespace zh_logic_defaults;
    const char *name = "RTS_TEST_ZH_LOGIC_DEFAULT_SETTING";
    struct Case {
        const char *value;
        FeatureSetting setting;
        bool schedule;
        bool scheduleWithWake;
        bool cell;
    };
    const Case cases[] = {
        {0,    FEATURE_UNSET, true,  false, true},
        {"1",  FEATURE_ON,    true,  true,  true},
        {"0",  FEATURE_OFF,   false, false, false},
        {"",   FEATURE_OFF,   false, false, false},
        {"2",  FEATURE_OFF,   false, false, false},
        {"11", FEATURE_OFF,   false, false, false},
        {"1 ", FEATURE_OFF,   false, false, false},
        {"on", FEATURE_OFF,   false, false, false},
    };
    for (const Case &example : cases) {
        check(SetEnvironmentVariableA(name, example.value) != 0, "set environment value");
        // A previous error must not turn an explicit empty value into an unset value.
        SetLastError(ERROR_ENVVAR_NOT_FOUND);
        const FeatureSetting setting = readSetting(name);
        check(setting == example.setting, "read environment value");
        check(schedulePrefix(true, setting, false) == example.schedule, "schedule without wake");
        check(schedulePrefix(true, setting, true) == example.scheduleWithWake, "schedule with wake");
        check(!schedulePrefix(false, setting, false), "schedule owner veto");
        check(emptyCell(true, true, setting) == example.cell, "empty-cell setting");
        check(!emptyCell(false, true, setting), "empty-cell owner veto");
        check(!emptyCell(true, false, setting), "empty-cell stream veto");
    }
    check(SetEnvironmentVariableA(name, 0) != 0, "remove test environment value");
    return 0;
}
