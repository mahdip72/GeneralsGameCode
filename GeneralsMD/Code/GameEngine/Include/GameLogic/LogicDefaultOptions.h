/*
** Command & Conquer Generals Zero Hour(tm)
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <windows.h>

namespace zh_logic_defaults {

enum FeatureSetting { FEATURE_UNSET, FEATURE_OFF, FEATURE_ON };

// An explicitly empty or invalid value is a veto. Query the process
// environment directly so an empty value is distinct from an absent one.
inline FeatureSetting readSetting(const char *name)
{
    char value[2] = {};
    SetLastError(ERROR_SUCCESS);
    const DWORD length = GetEnvironmentVariableA(name, value, sizeof(value));
    if (!length && GetLastError() == ERROR_ENVVAR_NOT_FOUND)
        return FEATURE_UNSET;
    return length == 1 && value[0] == '1' ? FEATURE_ON : FEATURE_OFF;
}

inline bool schedulePrefix(bool ownerEnabled, FeatureSetting setting, bool wakePathEnabled)
{
    return ownerEnabled && (setting == FEATURE_ON ||
        (setting == FEATURE_UNSET && !wakePathEnabled));
}

inline bool emptyCell(bool ownerEnabled, bool spatialStreamEnabled, FeatureSetting setting)
{
    return ownerEnabled && spatialStreamEnabled && setting != FEATURE_OFF;
}

}
