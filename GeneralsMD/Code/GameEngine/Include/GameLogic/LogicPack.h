/*
** Command & Conquer Generals Zero Hour(tm)
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/NativePerformanceWin.h"
#include <limits.h>
#include <stdio.h>
#include <intrin.h>
#include <xmmintrin.h>

namespace zh_logic {
struct Counts
{
	unsigned long long rectPairs, rectFallbacks, cornerHits, circles, circleFallbacks, duplicateRows;
};
struct Pack
{
	Counts *counts = nullptr;
};

// Simulation owner only.
inline Pack *pack()
{
	struct Options {
		Pack value;
		Counts counts = {};
		bool enabled;
		char directory[MAX_PATH];

		Options()
		{
			enabled = rts::performance::Enabled("RTS_LOGIC_PACK");
			if (enabled) {
				const DWORD n = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", directory, sizeof(directory));
				if (n && n < sizeof(directory))
					value.counts = &counts;
			}
		}
		~Options()
		{
			if (!value.counts)
				return;
			char path[MAX_PATH + 48];
			_snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\logic-pack-%lu.csv", directory, GetCurrentProcessId());
			FILE *file = nullptr;
			if (fopen_s(&file, path, "wx") != 0)
				return;
			fprintf(file, "rect_pairs,rect_fallbacks,corner_hits,circles,circle_fallbacks,duplicate_rows\n"
				"%llu,%llu,%llu,%llu,%llu,%llu\n", counts.rectPairs, counts.rectFallbacks, counts.cornerHits,
				counts.circles, counts.circleFallbacks, counts.duplicateRows);
			fclose(file);
		}
	};
	static Options options;
	return options.enabled ? &options.value : nullptr;
}
}
