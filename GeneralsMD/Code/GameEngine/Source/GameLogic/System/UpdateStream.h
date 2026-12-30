/*
** Command & Conquer Generals Zero Hour(tm)
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/NativePerformanceWin.h"
#include <stdio.h>

// Used only on the simulation owner. No snapshot, pointer or result from an
// update survives the callback.
namespace zh_update {
struct Counts
{
	unsigned long long hordeChecks, hordePrioritiesSkipped, prefetchedOwners;
	unsigned long long physicsDispatches, normalDispatches, directDispatches, physicsHints;
#if !defined(_M_ARM64EC)
	unsigned long long prefixAttempts, prefixReuses;
	unsigned long long ownerPhysicsBatches, ownerPhysicsPrepared, ownerPhysicsCommitted;
	unsigned long long localDirectTicks, localDirectUpdates, replayDirectTicks, replayDirectUpdates;
#endif
};

struct Stream
{
	Counts *counts = nullptr;
};

inline Stream *stream()
{
	struct Options
	{
		Counts counts = {};
		Stream value;
		bool enabled;
		char directory[MAX_PATH];

		Options()
		{
			enabled = rts::performance::Enabled("RTS_UPDATE_STREAM");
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
#if !defined(_M_ARM64EC)
			if (counts.localDirectTicks || counts.replayDirectTicks)
			{
				_snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\logic-direct-%lu.csv", directory, GetCurrentProcessId());
				FILE *direct = nullptr;
				if (fopen_s(&direct, path, "wx") == 0)
				{
					fprintf(direct, "local_ticks,local_physics_phase_updates,replay_ticks,replay_physics_phase_updates\n"
						"%llu,%llu,%llu,%llu\n", counts.localDirectTicks, counts.localDirectUpdates,
						counts.replayDirectTicks, counts.replayDirectUpdates);
					fclose(direct);
				}
			}
			if (counts.ownerPhysicsBatches)
			{
				_snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\logic-reuse-%lu.csv", directory, GetCurrentProcessId());
				FILE *physics = nullptr;
				if (fopen_s(&physics, path, "wx") == 0)
				{
					fprintf(physics, "owner_batches,prepared,committed\n%llu,%llu,%llu\n",
						counts.ownerPhysicsBatches, counts.ownerPhysicsPrepared, counts.ownerPhysicsCommitted);
					fclose(physics);
				}
			}
			if (counts.prefixAttempts)
			{
				_snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\schedule-prefix-%lu.csv", directory, GetCurrentProcessId());
				FILE *prefix = nullptr;
				if (fopen_s(&prefix, path, "wx") == 0)
				{
					fprintf(prefix, "root_sifts,reused_prefixes\n%llu,%llu\n",
						counts.prefixAttempts, counts.prefixReuses);
					fclose(prefix);
				}
			}
#endif
			_snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\update-stream-%lu.csv", directory, GetCurrentProcessId());
			FILE *file = nullptr;
			if (fopen_s(&file, path, "wx") != 0)
				return;
			fprintf(file, "horde_checks,horde_priorities_skipped,prefetched_owners,physics_dispatches,"
				"normal_dispatches,direct_dispatches,physics_hints\n%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
				counts.hordeChecks, counts.hordePrioritiesSkipped, counts.prefetchedOwners,
				counts.physicsDispatches, counts.normalDispatches, counts.directDispatches, counts.physicsHints);
			fclose(file);
		}
	};
	static Options options;
	return options.enabled ? &options.value : nullptr;
}

#if !defined(_M_ARM64EC)
inline void recordDirectPhysics(bool replay, unsigned completed)
{
	Stream *current = stream();
	if (!current || !current->counts) return;
	Counts &counts = *current->counts;
	if (replay)
	{
		++counts.replayDirectTicks;
		counts.replayDirectUpdates += completed;
	}
	else
	{
		++counts.localDirectTicks;
		counts.localDirectUpdates += completed;
	}
}

inline void recordOwnerPhysics(unsigned prepared, unsigned committed)
{
	Stream *current = stream();
	if (!current || !current->counts) return;
	++current->counts->ownerPhysicsBatches;
	current->counts->ownerPhysicsPrepared += prepared;
	current->counts->ownerPhysicsCommitted += committed;
}

inline void recordSchedulePrefix(bool reused)
{
	Stream *current = stream();
	if (!current || !current->counts) return;
	++current->counts->prefixAttempts;
	if (reused) ++current->counts->prefixReuses;
}
#endif
}
