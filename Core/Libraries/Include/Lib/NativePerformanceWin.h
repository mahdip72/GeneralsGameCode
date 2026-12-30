/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/NativePerformance.h"
#include <windows.h>

namespace rts { namespace performance {

// Keep native process options distinct from options read through the CRT.
// Runtime harnesses can change these between device lifetimes.
inline bool Enabled(const char *name)
{
	char value[2] = {};
	const DWORD length = GetEnvironmentVariableA(name, value, 2);
	if (length) return length == 1 && value[0] == '1';
	return GetLastError() == ERROR_ENVVAR_NOT_FOUND && UseNativeDefaults();
}

inline bool Enabled(const wchar_t *name)
{
	wchar_t value[2] = {};
	const DWORD length = GetEnvironmentVariableW(name, value, 2);
	if (length) return length == 1 && value[0] == L'1';
	return GetLastError() == ERROR_ENVVAR_NOT_FOUND && UseNativeDefaults();
}

} }
