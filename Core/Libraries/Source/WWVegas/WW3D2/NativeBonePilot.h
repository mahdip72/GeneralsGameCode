/*
** Command & Conquer Generals Zero Hour(tm)
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/NativePerformance.h"
#include <atomic>
#include <cstdio>
#include <cstring>
#include <process.h>

namespace rts::animation::bone_pilot {

enum class Hints { Original, Active, None };
struct Options
{
	Hints hints = Hints::Original;
	bool stable = false;
	bool trace = false;
};

inline Options Parse(const char *hint, const char *stable, const char *trace)
{
	const Hints mode = performance::IsOne(hint) ? Hints::Active :
		hint && hint[0] == '2' && !hint[1] ? Hints::None : Hints::Original;
	return {mode, performance::IsOne(stable), performance::IsOne(trace)};
}

inline const Options &Current()
{
	static constexpr Options original{};
	if (!performance::UseNativeDefaults()) return original;
	// Default to active hints and equal-store filtering. Tracing stays opt-in.
	static const Options selected = Parse(performance::Option("RTS_BONES_HINT"),
		performance::Option("RTS_BONES_STABLE"), std::getenv("RTS_BONES_TRACE"));
	return selected;
}

enum Action { Hint, Capture, Control };
struct Counts
{
	unsigned long long visits[3]{}, skipped[3]{};
	~Counts()
	{
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!dir || !*dir) return;
		static std::atomic<unsigned> ordinal{0};
		char path[1024];
		const int n = std::snprintf(path, sizeof(path), "%s\\bone-visits-%d-%u.csv", dir, _getpid(), ++ordinal);
		if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
		if (FILE *file = std::fopen(path, "wx")) {
			std::fprintf(file, "hint_candidates,hints_filtered,captures,capture_stores_skipped,controls,control_stores_skipped\n"
				"%llu,%llu,%llu,%llu,%llu,%llu\n", visits[Hint], skipped[Hint],
				visits[Capture], skipped[Capture], visits[Control], skipped[Control]);
			std::fclose(file);
		}
	}
};

inline bool Keep(Action action, bool keep, const Options &options)
{
	if (options.trace) {
		static thread_local Counts counts;
		++counts.visits[action];
		if (!keep) ++counts.skipped[action];
	}
	return keep;
}

// Called only for a state with at least one validated table. The original
// hint visits the first turret and the muzzle cache, never a second turret.
template<class State>
inline bool ShouldHint(const State &state, const Options &options)
{
	bool hint = options.hints == Hints::Original;
	if (options.hints == Hints::Active) {
		if (state.m_validStuff & State::TURRETS_VALID) {
			const auto &first = state.m_turrets[0];
			hint = first.m_turretAngleBone || first.m_turretPitchBone;
		}
		if (!hint && (state.m_validStuff & State::BARRELS_VALID)) {
			for (bool active : state.m_hasRecoilBonesOrMuzzleFlashes)
				if (active) { hint = true; break; }
		}
	}
	return Keep(Hint, hint, options);
}

// Preserve the original pose invalidation before a changed store. Only
// equal stores can disappear. The caller still invalidates its hierarchy.
template<class Pose>
inline bool ShouldStore(Action action, bool changed, Pose &pose, int bone, const Options &options)
{
	if (changed) pose.ControlChanged(bone);
	return Keep(action, changed || !options.stable, options);
}

template<class Pivot, class Matrix>
inline bool ControlChanged(const Pivot &pivot, const Matrix &matrix, bool world)
{
	return pivot.WorldSpaceTranslation != world ||
		std::memcmp(&pivot.CapTransform, &matrix, sizeof(matrix)) != 0;
}
}
