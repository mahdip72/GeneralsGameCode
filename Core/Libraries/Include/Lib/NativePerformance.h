/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <cstdlib>

namespace rts { namespace performance {

// Set once by the native Zero Hour entry point, before creating game objects
// or starting threads. Libraries are also linked into Generals and tools.
// An explicit feature value always wins, including invalid or disabled values.
inline bool &UseNativeDefaults()
{
	static bool selected = false;
	return selected;
}

inline bool IsOne(const char *text)
{
	return text && text[0] == '1' && !text[1];
}

inline void SelectZeroHourDefaults()
{
	const char *setting = std::getenv("RTS_ZH_OPTIMIZATIONS");
	UseNativeDefaults() = !setting || IsOne(setting);
}

inline const char *Option(const char *name)
{
	const char *setting = std::getenv(name);
	return !setting && UseNativeDefaults() ? "1" : setting;
}

} }
