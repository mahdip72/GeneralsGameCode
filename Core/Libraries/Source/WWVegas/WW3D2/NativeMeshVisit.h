/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/NativePerformance.h"
#include <cstdint>
#include <cstdio>
#include <process.h>

namespace rts { namespace render {

// Per-HLOD metadata for the existing ordered PoseVisits array. Never own
// or cache a pointer to a child, model, renderer or texture category here.
struct RigidLayout
{
	unsigned long long generation = 0;
	unsigned frame = 0; // diagnostic only
	unsigned short hidden = 0, count = 0;
};

inline bool MeshVisitEnabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (!performance::UseNativeDefaults()) return false;
	static const bool requested = performance::IsOne(performance::Option("RTS_MESH_VISIT"));
	return requested;
#else
	return false;
#endif
}

inline bool MaterialStreamEnabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (!performance::UseNativeDefaults()) return false;
	static const bool requested = performance::IsOne(performance::Option("RTS_MATERIAL_STREAM"));
	return requested;
#else
	return false;
#endif
}

inline bool CategoryRangesEnabled()
{
	if (!MaterialStreamEnabled()) return false;
	static const bool requested = performance::IsOne(std::getenv("RTS_CATEGORY_RANGES"));
	return requested;
}

inline unsigned CategoryRangeSlot(const void *polygon)
{
	return static_cast<unsigned>((reinterpret_cast<std::uintptr_t>(polygon) >> 6) & 7u);
}

inline bool MeshBoundsStreamEnabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (!performance::UseNativeDefaults()) return false;
	static const bool requested = performance::IsOne(performance::Option("RTS_BOUNDS_STREAM"));
	return requested;
#else
	return false;
#endif
}

struct MaterialStreamCounts
{
	unsigned long long leaves = 0, boxes = 0, registered = 0;
	unsigned long long candidates = 0, sameModel = 0, samePolygon = 0, rangeHits = 0;
	static MaterialStreamCounts *Current()
	{
		static const bool enabled = [] {
			const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
			return dir && *dir;
		}();
		if (!enabled) return nullptr;
		static thread_local MaterialStreamCounts counts;
		return &counts;
	}

	~MaterialStreamCounts()
	{
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!dir || !*dir) return;
		char path[1024];
		const int n = _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\material-stream-%d.csv", dir, _getpid());
		if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
		if (FILE *out = std::fopen(path, "wx")) {
			std::fprintf(out, "leaves,cached_boxes,registered,continuations,same_model,same_polygon,range_hits\n"
				"%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
				leaves, boxes, registered, candidates, sameModel, samePolygon, rangeHits);
			std::fclose(out);
		}
	}
};

struct CategoryStreamCounts
{
	unsigned long long runs = 0, appended = 0, worlds = 0, declined = 0, lightsOnly = 0;

	static CategoryStreamCounts *Current()
	{
		static const bool enabled = [] {
			const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
			return dir && *dir;
		}();
		if (!enabled) return nullptr;
		static thread_local CategoryStreamCounts counts;
		return &counts;
	}

	~CategoryStreamCounts()
	{
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!dir || !*dir) return;
		char path[1024];
		const int n = _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\category-stream-%d.csv", dir, _getpid());
		if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
		if (FILE *out = std::fopen(path, "wx")) {
			std::fprintf(out, "runs,appended,world_fallbacks,declined,lights_only\n%llu,%llu,%llu,%llu,%llu\n",
				runs, appended, worlds, declined, lightsOnly);
			std::fclose(out);
		}
	}
};

// Both passes run on the scene owner. Keep no mesh or lighting references.
struct MeshVisitCounts
{
	unsigned long long compact = 0, medium = 0, large = 0, fallback = 0;
	unsigned long long flat = 0, bindings = 0, skin = 0, published = 0, lightOnly = 0;

	static MeshVisitCounts *Current()
	{
		static const bool enabled = [] {
			const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
			return dir && *dir;
		}();
		if (!enabled) return nullptr;
		static thread_local MeshVisitCounts counts;
		return &counts;
	}

	~MeshVisitCounts()
	{
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!dir || !*dir) return;
		char path[1024];
		const int n = _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\mesh-visit-%d.csv", dir, _getpid());
		if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
		if (FILE *out = std::fopen(path, "wx")) {
			std::fprintf(out, "updates_0_6,updates_7_12,updates_13_16,no_view,flat_visits,flat_bindings,"
				"skin_attempts,skin_published,skin_lights_only\n%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
				compact, medium, large, fallback, flat, bindings, skin, published, lightOnly);
			std::fclose(out);
		}
	}
};

} }
