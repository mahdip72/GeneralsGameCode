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

////////////////////////////////////////////////////////////////////////////////
//																																						//
//  (c) 2001-2003 Electronic Arts Inc.																				//
//																																						//
////////////////////////////////////////////////////////////////////////////////

// AIPathfind.cpp
// AI pathfinding system
// Author: Michael S. Booth, October 2001
#include "PreRTS.h"	// This must go first in EVERY cpp file in the GameEngine
#if defined(_WIN64)
#include "Lib/NativePerformanceWin.h"
#endif

#include "GameLogic/AIPathfind.h"
#ifdef RTS_HAVE_COMPACT_ROUTE
#include <new>
#endif

#include "Common/PerfTimer.h"
#include "Common/Player.h"
#include "Common/CRCDebug.h"
#include "Common/GlobalData.h"
#include "Common/LatchRestore.h"
#include "Common/ThingTemplate.h"
#include "Common/ThingFactory.h"
#include "Common/Recorder.h"
#include "Common/SkirmishAIReplayEpoch.h"

#include "GameClient/Line2D.h"

#include "GameLogic/AI.h"
#include "GameLogic/GameLogic.h"
#include "GameLogic/Locomotor.h"
#include "GameLogic/Module/ContainModule.h"
#include "GameLogic/Module/AIUpdate.h"
#include "GameLogic/Module/PhysicsUpdate.h"
#include "GameLogic/Object.h"
#include "GameLogic/PartitionManager.h"
#include "GameLogic/PathfindLineAdmissionCache.h"
#include "GameLogic/TerrainLogic.h"
#include "GameLogic/Weapon.h"
#include "GameNetwork/NetworkDefs.h"
#if RETAIL_COMPATIBLE_PATHFINDING
#include "GameClient/InGameUI.h"
#include "GameClient/GameText.h"
#include "Common/GameAudio.h"
#include "Common/MiscAudio.h"
#endif

#include "Common/UnitTimings.h" //Contains the DO_UNIT_TIMINGS define jba.

#define no_INTENSE_DEBUG

#define DEBUG_QPF

#ifdef INTENSE_DEBUG
#include "GameLogic/ScriptEngine.h"
#endif

#include "Common/Xfer.h"
#include "Common/XferCRC.h"
#include "Lib/BoundedFreeCounter.h"
#if defined(_WIN64) && RTS_ZEROHOUR
#include "Lib/ProducerCpuPhaseDiagnostics.h"
#endif

#if !defined(_MSC_VER) || _MSC_VER >= 1300
#include "GameNetwork/MultiplayerSimulationRuntimePolicy.h"
#include "Lib/DeterministicPathBatch.h"
#include "Lib/JobSystem.h"
#include "Lib/SimulationExecutionPolicy.h"
#if defined(_WIN64)
#include "Lib/KernelPerformanceDiagnostics.h"
#include "Lib/KernelPerformanceReference.h"
#if defined(_MSC_VER) && !defined(DEBUG_CRASHING)
#include <intrin.h>
#define PATHFIND_GROUND_SUMMARY
#if defined(_M_X64) && !defined(MEMORYPOOL_OVERRIDE_MALLOC)
#define PATHFIND_SIM_LANES
#include <stdio.h>
#include <string.h>
#include <climits>
#include <new>
#include <type_traits>
#endif
#endif
#endif
#include <algorithm>
#include <array>
#include <limits>
#include <vector>
#endif

//------------------------------------------------------------------------------ Performance Timers
#include "Common/PerfMetrics.h"

//-------------------------------------------------------------------------------------------------


#ifdef PATHFIND_SIM_LANES
namespace {
struct PathfindLaneCounts
{
	unsigned long long parents, diagonalCuts, prefixes, inserts, tails;
	unsigned long long lines, fullChecks, strips, overlapCells, fallbacks;
	unsigned long long streamSearches, streamPops, streamFallbacks;
	unsigned long long navParents, navInserts, navComplete;
	unsigned long long frontierCloses, frontierDirect, frontierDrains, frontierPrefetch, frontierQuads;
	unsigned long long journalCloses, journalReopens, journalDrains, journalMaterialized;
	unsigned long long directParents, directInserts, directTails;
	unsigned long long windowVisits, windowHeads, windowTies;
	unsigned long long stackAdvances, stackMismatches;
	unsigned long long headEligible, headAccepted;
	unsigned long long dryPops, dryHeadings;
	unsigned long long floorPops, floorInserts, floorBlocked, floorDenied;
	unsigned long long floorTerrain, floorPinched, floorCuts;
#if RTS_ZEROHOUR
	unsigned long long floorStopListed, floorListed;
#endif
	enum FloorStop { Empty, Goal, Edge, Layer, Logical, Ray, Pool, Stale, Uncertified, Footprint, StopCount };
	unsigned long long floorStops[StopCount];
	unsigned poolMisses;
};

// The bottom free record has slot zero. A push overwrites the slot at
// its new depth, and a pop leaves every lower slot intact. The prefetch
// pilot can start late (zero means unseen). Only a table seeded with the
// entire new pool and maintained on every release can advance the head.
template <unsigned Capacity>
struct PathfindFreeOrder
{
	enum { Ahead = 8 };
	unsigned slots[Capacity];
	bool recording;
	bool reading;
	bool stack;
	PathfindLaneCounts *counts;

	void reset(bool seed = false)
	{
		if (seed || recording)
			for (unsigned i = 0; i < Capacity; ++i) slots[i] = seed ? Capacity - i : 0;
		stack = recording = seed;
		reading = false;
		counts = nullptr;
	}

	void invalidate()
	{
		if (stack && counts) ++counts->stackMismatches;
		stack = false;
	}

	void remember(unsigned freeCount, unsigned index)
	{
		if (freeCount && freeCount <= Capacity && index < Capacity)
			slots[freeCount - 1] = index + 1;
		else
			invalidate();
	}

	// Called after the bounded decrement. Use the live link on the last
	// pop or on any inconsistency. Never resume a suspect table mid-pool.
	template<class Record>
	bool advance(unsigned remaining, Record *base, Record *&head)
	{
		if (!reading || !stack || !remaining)
			return false;
		if (remaining < Capacity) {
			const unsigned current = slots[remaining] - 1;
			const unsigned next = slots[remaining - 1] - 1;
			if (current < Capacity && next < Capacity && current != next && head == base + current) {
				head = base + next;
				if (counts) ++counts->stackAdvances;
				return true;
			}
		}
		invalidate();
		return false;
	}

	unsigned ahead(unsigned remaining) const
	{
		return remaining >= Ahead && remaining <= Capacity ? slots[remaining - Ahead] : 0;
	}
};

#if RTS_ZEROHOUR
struct PathfindHeadCounts
{
	unsigned batches, staged, committed, grouped, trimmed, keyStops;
};

// Diagnostic owner thread only. Count each non-origin callback once,
// including short searches before a line cache or summary is available.
// The final three counts describe subsets of the same callbacks.
struct PathfindRayCounts
{
	unsigned live, tunnel, terrain, zone, pinched, logical;
	unsigned movement, enemy, cachedBlock, ally, multiAlly, cliff;
	unsigned saturated, unchanged, inserted, repriced, reopened;
	unsigned pilot, proofReads, summaryHits;
};
static thread_local PathfindRayCounts *s_capturedRays;

// A requested path can still imply omitted prerequisites when running
// without native defaults. Never infer a prerequisite that was explicitly
// disabled (including empty or malformed values).
template<class Options, class Enabled, class Missing>
static void selectPathfindLanes(Options &o, Enabled enabled, Missing missing)
{
	const auto request = [&](const char *name, bool child) {
		return enabled(name) || (child && missing(name));
	};
	o.enabled = enabled("RTS_SIM_LANES");
	o.local = enabled("RTS_ROUTE_LOCAL");
	o.extend = request("RTS_ROUTE_EXTEND", o.local);
	o.route = request("RTS_ROUTE_PAGE", o.extend);
	o.frontier = request("RTS_FRONTIER_STREAM", o.route);
	o.nav = request("RTS_NAV_STREAM", o.frontier);
	o.stream = request("RTS_SEARCH_STREAM", o.nav);
	o.nav = o.stream && o.nav;
	o.frontier = o.nav && o.frontier;
	o.route = o.frontier && o.route;
	o.extend = o.route && o.extend;
	o.local = o.extend && o.local;
	// Only local searches that migrate to the native frontier can use the
	// earlier summary. A marked map still needs exact zone and terrain proof.
	o.earlySummary = o.local && enabled("RTS_ROUTE_EARLY_SUMMARY");
	o.routeMarked = o.local && enabled("RTS_ROUTE_MARKED") &&
		missing("RTS_ROUTE_ARCS") && missing("RTS_ROUTE_PROOF");
	// The independent terminal experiment still needs both explicit switches.
	o.routeTerminal = o.routeMarked && !missing("RTS_ROUTE_MARKED") &&
		!missing("RTS_ROUTE_TERMINAL") && enabled("RTS_ROUTE_TERMINAL");
}

// The cache derives omitted prerequisites only for eligible requests.
// Keep explicit, independent requests even if another branch is vetoed.
template<class Options, class OptIn, class Missing>
static void selectPathfindRayLanes(Options &o, OptIn optIn, Missing missing)
{
	o.rayStep = optIn("RTS_RAY_STEP");
	o.arcStop = o.local && optIn("RTS_ROUTE_ARC_STOP");
	const bool allowStop = o.local && (o.arcStop || missing("RTS_ROUTE_ARC_STOP"));
	o.suffix = allowStop && optIn("RTS_ROUTE_SUFFIX");
	const bool allowSuffix = allowStop && (o.suffix || missing("RTS_ROUTE_SUFFIX"));
	o.accel = allowSuffix && optIn("RTS_ROUTE_ACCEL") && (o.rayStep || missing("RTS_RAY_STEP"));
	o.cursor = o.accel && optIn("RTS_ROUTE_CURSOR");
	o.fast = allowSuffix && optIn("RTS_ROUTE_FAST");
}

// A competing route mode retains priority. Each dry specialization requires
// its parent, and only an absent setting may inherit the native default.
template<class Options, class OptIn, class Missing>
static void selectPathfindDryLanes(Options &o, bool nativeDefaults, OptIn optIn, Missing missing)
{
	const auto requested = [&](const char *name) {
		return optIn(name) || (nativeDefaults && missing(name));
	};
	o.routeDry = o.local && !o.routeHead && !o.routeHeads && !o.routeWindow && !o.routeInsert &&
		!o.routeProof && requested("RTS_ROUTE_DRY");
	o.routeFloor = o.routeDry && requested("RTS_ROUTE_FLOOR");
	o.routeSides = o.routeFloor && requested("RTS_ROUTE_SIDES");
	o.routeFront = o.routeSides && optIn("RTS_ROUTE_FRONT");
	o.routeFused = o.routeSides && optIn("RTS_ROUTE_FUSED");
	o.routeListed = o.routeSides && optIn("RTS_ROUTE_LISTED");
}
#endif

struct PathfindLaneOptions
{
	bool enabled;
	bool stream;
	bool nav;
	bool frontier;
	bool route;
	bool extend;
	bool local;
	bool wave;
	bool arcStop;
	bool suffix;
	bool accel;
	bool cursor;
	bool fast;
	bool routePhases;
	bool arcs;
	bool rayStep;
	bool routeInsert;
	bool routeStack;
	bool routeProof;
	bool routeMarked;
	bool routeTerminal;
	bool chord;
	bool routeWindow;
	bool routeHead;
	bool routeHeads;
	bool routeDry;
	bool routeFloor;
	bool routeSides;
	bool routeFront;
	bool routeFused;
	bool routeListed;
	bool routeStop;
	bool earlySummary;
	bool batchSummary;
	DWORD owner;
	char directory[MAX_PATH];
	PathfindLaneCounts counts;

	PathfindLaneOptions() : stream(false), nav(false), frontier(false), route(false), extend(false), local(false),
		wave(false), arcStop(false), suffix(false), accel(false), cursor(false), fast(false), routePhases(false),
		arcs(false), rayStep(false), routeInsert(false), routeStack(false), routeProof(false),
		routeMarked(false), routeTerminal(false), chord(false), routeWindow(false), routeHead(false), routeHeads(false),
		routeDry(false), routeFloor(false), routeSides(false), routeFront(false), routeFused(false), routeListed(false),
		routeStop(false), earlySummary(false), batchSummary(false), owner(0), counts()
	{
#if RTS_ZEROHOUR
		const auto missing = [](const char *name) {
			SetLastError(ERROR_SUCCESS);
			return GetEnvironmentVariableA(name, nullptr, 0) == 0 && GetLastError() == ERROR_ENVVAR_NOT_FOUND;
		};
		selectPathfindLanes(*this, [](const char *name) { return rts::performance::Enabled(name); }, missing);
		const auto optIn = [](const char *name) {
			char value[2];
			return GetEnvironmentVariableA(name, value, sizeof(value)) == 1 && value[0] == '1';
		};
		selectPathfindRayLanes(*this, optIn, missing);
		batchSummary = optIn("RTS_ROUTE_SUMMARY");
		char value[2];
		wave = local && GetEnvironmentVariableA("RTS_ROUTE_WAVE", value, sizeof(value)) == 1 && value[0] == '1';
		routePhases = local && GetEnvironmentVariableA("RTS_ROUTE_PHASES", value, sizeof(value)) == 1 && value[0] == '1';
		arcs = local && !wave && GetEnvironmentVariableA("RTS_ROUTE_ARCS", value, sizeof(value)) == 1 && value[0] == '1';
		routeInsert = local && GetEnvironmentVariableA("RTS_ROUTE_INSERT", value, sizeof(value)) == 1 && value[0] == '1';
		routeStack = local && GetEnvironmentVariableA("RTS_ROUTE_STACK", value, sizeof(value)) == 1 && value[0] == '1';
		chord = local && !wave && !arcs && GetEnvironmentVariableA("RTS_ROUTE_CHORD", value, sizeof(value)) == 1 && value[0] == '1';
		routeProof = local && GetEnvironmentVariableA("RTS_ROUTE_PROOF", value, sizeof(value)) == 1 && value[0] == '1';
		routeWindow = local && GetEnvironmentVariableA("RTS_ROUTE_WINDOW", value, sizeof(value)) == 1 && value[0] == '1';
		routeHead = local && GetEnvironmentVariableA("RTS_ROUTE_HEAD", value, sizeof(value)) == 1 && value[0] == '1';
		routeHeads = local && !routeHead && !routeWindow && !routeInsert && !routeProof &&
			GetEnvironmentVariableA("RTS_ROUTE_HEADS", value, sizeof(value)) == 1 && value[0] == '1';
		selectPathfindDryLanes(*this, rts::performance::UseNativeDefaults(), optIn, missing);
		routeStop = chord && routeProof && GetEnvironmentVariableA("RTS_ROUTE_STOP", value, sizeof(value)) == 1 && value[0] == '1';
#else
		char value[2];
		enabled = GetEnvironmentVariableA("RTS_SIM_LANES", value, sizeof(value)) == 1 && value[0] == '1';
#endif
		if (enabled || stream || nav || rayStep) {
			const DWORD n = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", directory, sizeof(directory));
			if (n && n < sizeof(directory))
				owner = GetCurrentThreadId();
		}
	}

	PathfindLaneCounts *counters()
	{
		return owner && owner == GetCurrentThreadId() ? &counts : nullptr;
	}

	~PathfindLaneOptions()
	{
		if (!owner)
			return;
		char path[MAX_PATH + 48];
		_snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\sim-lanes-%lu.csv", directory, GetCurrentProcessId());
		FILE *file = nullptr;
		if (fopen_s(&file, path, "wx") != 0)
			return;
		fprintf(file, "ground_parents,parents_with_diagonal_cuts,clear_prefixes,clear_inserts,generic_tails,"
			"armed_ground_lines,full_footprints,incoming_strips,reused_overlap_cells,live_fallbacks,"
			"stream_searches,stream_pops,stream_fallbacks,nav_parents,nav_inserts,nav_complete,"
			"frontier_closes,frontier_direct,frontier_drains,frontier_prefetch,frontier_quads,"
			"journal_closes,journal_reopens,journal_drains,journal_materialized,"
			"route_insert_parents,route_inserts,route_insert_tails,window_visits,window_heads,window_ties,"
			"stack_advances,stack_mismatches,route_head_eligible,route_head_accepted,dry_pops,dry_headings,"
			"floor_pops,floor_inserts,floor_blocked,floor_denied,floor_stop_empty,floor_stop_goal,floor_stop_edge,"
			"floor_stop_layer,floor_stop_logical,floor_stop_ray,floor_stop_pool,floor_stop_stale,floor_stop_uncertified,floor_stop_footprint,"
			"floor_terrain,floor_pinched,floor_cuts"
#if RTS_ZEROHOUR
			",floor_stop_listed,floor_listed"
#endif
			"\n"
			"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
			"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
			"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu"
#if RTS_ZEROHOUR
			",%llu,%llu"
#endif
			"\n",
			counts.parents, counts.diagonalCuts, counts.prefixes, counts.inserts, counts.tails,
			counts.lines, counts.fullChecks, counts.strips, counts.overlapCells, counts.fallbacks,
			counts.streamSearches, counts.streamPops, counts.streamFallbacks,
			counts.navParents, counts.navInserts, counts.navComplete,
			counts.frontierCloses, counts.frontierDirect, counts.frontierDrains, counts.frontierPrefetch, counts.frontierQuads,
			counts.journalCloses, counts.journalReopens, counts.journalDrains, counts.journalMaterialized,
			counts.directParents, counts.directInserts, counts.directTails,
			counts.windowVisits, counts.windowHeads, counts.windowTies, counts.stackAdvances, counts.stackMismatches,
			counts.headEligible, counts.headAccepted, counts.dryPops, counts.dryHeadings,
			counts.floorPops, counts.floorInserts, counts.floorBlocked, counts.floorDenied,
			counts.floorStops[PathfindLaneCounts::Empty], counts.floorStops[PathfindLaneCounts::Goal],
			counts.floorStops[PathfindLaneCounts::Edge], counts.floorStops[PathfindLaneCounts::Layer],
			counts.floorStops[PathfindLaneCounts::Logical], counts.floorStops[PathfindLaneCounts::Ray],
			counts.floorStops[PathfindLaneCounts::Pool], counts.floorStops[PathfindLaneCounts::Stale],
			counts.floorStops[PathfindLaneCounts::Uncertified], counts.floorStops[PathfindLaneCounts::Footprint],
			counts.floorTerrain, counts.floorPinched, counts.floorCuts
#if RTS_ZEROHOUR
			, counts.floorStopListed, counts.floorListed
#endif
			);
		fclose(file);
	}
};

static PathfindLaneOptions &pathfindLanes()
{
	static PathfindLaneOptions options;
	return options;
}

#if RTS_ZEROHOUR
// Owner-only, bounded and written once at shutdown. A queue request can
// perform multiple searches or none. Retain the raw clock for phase joins.
struct PathfindRouteLog
{
	struct Row {
		LARGE_INTEGER start, end, expansionEnd;
		unsigned frame, id, revision, freeBefore, freeAfter;
		int queued, charged, x, y, gx, gy, radius, layer, destination;
		unsigned surfaces, reached, pops, pages, parents, longest;
		unsigned summary, exactZones, allMarked, rayParents, rayTails;
		PathfindLineAdmissionCache::SpanCounts spans;
		PathfindRayCounts rays;
		unsigned poolOffset, poolMisses;
		PathfindHeadCounts heads;
		int freeAfterExpansion, goalGroundEntry;
		LARGE_INTEGER summaryEnd;
		unsigned samples, changedSamples, accelSamples;
		long long sampleTicks, clockTicks, changedTicks, accelTicks;
	};
	enum { Capacity = 16384 };
	Row rows[Capacity];
	unsigned used, dropped;

	~PathfindRouteLog()
	{
		char path[MAX_PATH + 48];
		_snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\route-page-%lu.csv",
			pathfindLanes().directory, GetCurrentProcessId());
		FILE *file = nullptr;
		if (fopen_s(&file, path, "wx") != 0)
			return;
		LARGE_INTEGER frequency;
		QueryPerformanceFrequency(&frequency);
		fprintf(file, "event,frame,object,revision,start_qpc,end_qpc,qpc_hz,x,y,gx,gy,radius,layer,"
			"destination,surfaces,reached,pops,pages,page_parents,longest,free_before,free_after,charged,dropped,"
			"summary,exact_zones,all_marked,ray_parents,ray_tails,span_hits,span_misses,pool_mod64,record_bytes,"
			"ray_octets,ray_octet_misses,wave_rays,wave_prefix_steps,wave_live_steps,"
			"wave_clear_footprints,wave_admitted_steps,wave_column_packets,"
			"arc_rays,arc_reused_steps,arc_learned_steps,arc_misses,"
			"arc_intervals,arc_extensions,arc_interval_steps,pool_misses,free_after_expansion,goal_ground_entry,"
			"ray_live,ray_tunnel,ray_terrain,ray_zone,ray_pinched,ray_logical,"
			"ray_movement,ray_enemy_fixed,ray_cached_block,ray_ally,ray_multi_ally,ray_cliff,"
			"ray_saturated,ray_unchanged,ray_inserted,ray_repriced,ray_reopened,"
			"ray_step_pilot,ray_proof_reads,ray_summary_hits,expansion_end_qpc,route_cost_seeds,route_heading_reads,chord_rays,chord_learned_steps,chord_reused_steps,"
			"stop_probes,stop_rays,stop_skipped_steps,stop_learned_steps,"
			"head_batches,heads_staged,heads_committed,heads_grouped,heads_trimmed,head_key_stops,"
			"arc_stop_probes,arc_stop_terrain,arc_stop_pinched,arc_stop_logical,arc_stop_blocked,arc_stop_ally,"
			"suffix_probes,suffix_learned_steps,suffix_reused_steps,"
			"accel_probes,accel_rays,accel_skipped_steps,accel_rekeys,accel_preserved,accel_inserts,"
			"edge_angle_rays,edge_angle_octets,edge_angle_misses,long_rays,long_octets,long_misses,"
			"summary_end_qpc,ray_samples,ray_sample_qpc,ray_clock_qpc,changed_samples,changed_qpc,accel_samples,accel_qpc,"
			"cursor_rays,cursor_steps,cursor_jumps\n");
		for (unsigned i = 0; i < used; ++i) {
			const Row &r = rows[i];
			fprintf(file, "%s,%u,%u,%u,%lld,%lld,%lld,%d,%d,%d,%d,%d,%d,%d,%u,%u,%u,%u,%u,%u,%u,%u,%d,%u,"
				"%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,"
				"%u,%u,%u,%u,%d,%d,"
				"%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%lld,%u,%u,%u,%u,%u,%u,%u,%u,%u,"
				"%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,"
				"%u,%u,%u,%u,%u,%u,%lld,%u,%lld,%lld,%u,%lld,%u,%lld,%u,%u,%u\n",
				r.queued ? "queue" : "search", r.frame, r.id, r.revision, r.start.QuadPart, r.end.QuadPart,
				frequency.QuadPart, r.x, r.y, r.gx, r.gy, r.radius, r.layer, r.destination, r.surfaces,
				r.reached, r.pops, r.pages, r.parents, r.longest, r.freeBefore, r.freeAfter, r.charged, dropped,
				r.summary, r.exactZones, r.allMarked, r.rayParents, r.rayTails,
				r.spans.hits, r.spans.misses, r.poolOffset, static_cast<unsigned>(sizeof(PathfindCellInfo)),
				r.spans.octets, r.spans.rejectedOctets, r.spans.waves, r.spans.prefixSteps,
				r.spans.liveSteps, r.spans.clearSteps, r.spans.admittedSteps, r.spans.columnPackets,
				r.spans.arcRays, r.spans.arcReused, r.spans.arcLearned, r.spans.arcMisses,
				r.spans.arcIntervals, r.spans.arcExtensions, r.spans.arcIntervalSteps,
				r.poolMisses, r.freeAfterExpansion, r.goalGroundEntry,
				r.rays.live, r.rays.tunnel, r.rays.terrain, r.rays.zone, r.rays.pinched, r.rays.logical,
				r.rays.movement, r.rays.enemy, r.rays.cachedBlock, r.rays.ally, r.rays.multiAlly, r.rays.cliff,
				r.rays.saturated, r.rays.unchanged, r.rays.inserted, r.rays.repriced, r.rays.reopened,
				r.rays.pilot, r.rays.proofReads, r.rays.summaryHits, r.expansionEnd.QuadPart,
				r.spans.costSeeds, r.spans.headingReads, r.spans.chordRays, r.spans.chordLearned, r.spans.chordReused,
				r.spans.stopProbes, r.spans.stopRays, r.spans.stopSkipped, r.spans.stopLearned,
				r.heads.batches, r.heads.staged, r.heads.committed, r.heads.grouped, r.heads.trimmed, r.heads.keyStops,
				r.spans.arcStopProbes, r.spans.arcStopTerrain, r.spans.arcStopPinched,
				r.spans.arcStopLogical, r.spans.arcStopBlocked, r.spans.arcStopAlly,
				r.spans.suffixProbes, r.spans.suffixLearned, r.spans.suffixReused,
				r.spans.accelProbes, r.spans.accelRays, r.spans.accelSkipped,
				r.spans.accelRekeys, r.spans.accelPreserved, r.spans.accelInserts,
				r.spans.edgeRays, r.spans.edgeOctets, r.spans.edgeMisses,
				r.spans.longRays, r.spans.longOctets, r.spans.longMisses,
				r.summaryEnd.QuadPart, r.samples, r.sampleTicks, r.clockTicks,
				r.changedSamples, r.changedTicks, r.accelSamples, r.accelTicks,
				r.spans.cursorRays, r.spans.cursorSteps, r.spans.cursorJumps);
		}
		fclose(file);
	}
};

// Timings are observational only. Sample the same marked page ordinals
// across variants without using the game RNG. Report back-to-back clock
// readings separately so the sample bias can be estimated offline.
struct PathfindRaySample
{
	PathfindRouteLog::Row *row;
	LARGE_INTEGER calibration, start;
	unsigned changes, hits;

	explicit PathfindRaySample(PathfindRouteLog::Row *current) : row(nullptr)
	{
		if (!current || !current->summaryEnd.QuadPart || (current->rayParents * 2654435769u) >> 26)
			return;
		row = current;
		changes = row->rays.inserted + row->rays.repriced + row->rays.reopened;
		hits = row->spans.accelRays;
		QueryPerformanceCounter(&calibration);
		QueryPerformanceCounter(&start);
	}
	~PathfindRaySample()
	{
		if (!row) return;
		LARGE_INTEGER end;
		QueryPerformanceCounter(&end);
		const long long elapsed = end.QuadPart - start.QuadPart;
		++row->samples;
		row->sampleTicks += elapsed;
		row->clockTicks += start.QuadPart - calibration.QuadPart;
		if (changes != row->rays.inserted + row->rays.repriced + row->rays.reopened) {
			++row->changedSamples;
			row->changedTicks += elapsed;
		} else if (hits != row->spans.accelRays) {
			++row->accelSamples;
			row->accelTicks += elapsed;
		}
	}
};

struct PathfindRouteEvent
{
	PathfindRouteLog::Row *row = nullptr;
	PathfindRayCounts *previousRays = nullptr;
	const int *cumulative;
	void begin(unsigned id, unsigned revision, const int &allocated, bool queued)
	{
		if ((!pathfindLanes().route && !pathfindLanes().rayStep) || !pathfindLanes().counters())
			return;
		static PathfindRouteLog log;
		if (log.used == PathfindRouteLog::Capacity) {
			++log.dropped;
			return;
		}
		row = &log.rows[log.used++];
		row->frame = TheGameLogic ? TheGameLogic->getFrame() : 0;
		row->id = id;
		row->revision = revision;
		row->queued = queued;
		if (!queued) {
			previousRays = s_capturedRays;
			s_capturedRays = &row->rays;
		}
		row->freeBefore = PathfindCellInfo::countFreeCellInfos();
		row->poolOffset = PathfindCellInfo::diagnosticPoolOffset();
		row->poolMisses = pathfindLanes().counts.poolMisses;
		row->freeAfterExpansion = row->goalGroundEntry = -1;
		cumulative = &allocated;
		row->charged = allocated;
		QueryPerformanceCounter(&row->start);
	}

	// Sample the pool before path construction or cleanup. Ground flags
	// describe the cached footprint and cannot establish reachability.
	// Queue rows and unavailable ground summaries keep the -1 sentinel.
	void afterExpansion(const PathfindLineAdmissionCache &cache)
	{
		// The remaining time includes list cleanup and, on success, path
		// construction. Queue rows keep their zero-initialized timestamp.
		QueryPerformanceCounter(&row->expansionEnd);
		row->freeAfterExpansion = static_cast<int>(PathfindCellInfo::countFreeCellInfos());
		if (row->destination == LAYER_GROUND) {
			if (const unsigned char *entry = cache.interior(row->gx, row->gy, row->radius))
				row->goalGroundEntry = *entry;
		}
	}

	~PathfindRouteEvent()
	{
		if (row) {
			QueryPerformanceCounter(&row->end);
			if (!row->queued) s_capturedRays = previousRays;
			row->freeAfter = PathfindCellInfo::countFreeCellInfos();
			row->poolMisses = pathfindLanes().counts.poolMisses - row->poolMisses;
			row->charged = *cumulative - row->charged;
		}
	}
};
#endif
}
#endif

#ifdef PATHFIND_GROUND_SUMMARY
static bool usePathRayBlocks()
{
	return rts::performance::Enabled("RTS_PATH_RAYS");
}

static bool usePathRaySpans()
{
	char value[2];
	return GetEnvironmentVariableA("RTS_PATH_SPANS", value, sizeof(value)) == 1 && value[0] == '1';
}

static bool useLogicPeaks()
{
#if defined(_M_X64)
	return rts::performance::Enabled("RTS_LOGIC_PEAKS");
#else
	return false;
#endif
}

static bool usePathBuckets()
{
	return rts::performance::Enabled("RTS_PATH_BUCKETS");
}

#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
static bool useCloseJournal()
{
	return rts::performance::UseNativeDefaults() && rts::performance::Enabled("RTS_CLOSE_JOURNAL");
}
#endif

static bool usePathLocality()
{
#if defined(_M_X64) && !defined(MEMORYPOOL_OVERRIDE_MALLOC)
	return rts::performance::Enabled("RTS_PATH_LOCALITY");
#else
	return false;
#endif
}
#endif

static inline Bool IS_IMPASSABLE(PathfindCell::CellType type) {
	// Return true if cell is impassable to ground units. jba. [8/18/2003]
	if (type==PathfindCell::CELL_IMPASSABLE) {
		return true;
	}
	if (type==PathfindCell::CELL_OBSTACLE) {
		return true;
	}
	if (type==PathfindCell::CELL_BRIDGE_IMPASSABLE) {
		return true;
	}
	return false;
}


struct TCheckMovementInfo
{
	// Input
	ICoord2D					cell;
	PathfindLayerEnum layer;
	Int								radius;
	Bool							centerInCell;
	Bool							considerTransient;
	LocomotorSurfaceTypeMask acceptableSurfaces;
	// Output
	Int								allyFixedCount;
	Bool							enemyFixed;
	Bool							allyMoving;
	Bool							allyGoal;
};

inline Int IABS(Int x) {	if (x>=0) return x; return -x;};

//-----------------------------------------------------------------------------------
static Int frameToShowObstacles;

constexpr const UnsignedInt ZONE_UPDATE_FREQUENCY = 300;
constexpr const UnsignedInt MAX_CELL_COUNT = 500;
constexpr const UnsignedInt MAX_ADJUSTMENT_CELL_COUNT = 400;
constexpr const UnsignedInt MAX_SAFE_PATH_CELL_COUNT = 2000;

constexpr const UnsignedInt PATHFIND_CELLS_PER_FRAME = 5000; // Number of cells we will search pathfinding per frame.
#if RTS_ZEROHOUR
constexpr const UnsignedInt CELL_INFOS_TO_ALLOCATE = PATHFIND_CELL_INFO_LEGACY_CAPACITY;
constexpr const UnsignedInt CURRENT_PATHFIND_CELL_INFO_CAPACITY = PATHFIND_CELL_INFO_CURRENT_CAPACITY;
#else
constexpr const UnsignedInt CELL_INFOS_TO_ALLOCATE = 30000;
constexpr const UnsignedInt CURRENT_PATHFIND_CELL_INFO_CAPACITY = 150000;
#endif

// Keep the original pool for legacy replay playback. Live Zero Hour games and
// recordings carrying the pathfinding-capacity epoch use the larger bounded pool
// to leave modern eight-player matches room for transient A* records.
static UnsignedInt s_cellInfosToAllocate = CELL_INFOS_TO_ALLOCATE;

#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
// Keep the allocation returned by the title allocator separate from the
// aligned view, including across resizes. A line holds one or two records.
// No static destructor may run after the game's allocator has shut down.
template<class Record>
struct PathfindRecordStorage
{
	enum { Line = 64 };

	static Record *construct(unsigned char *storage, unsigned count)
	{
		static_assert(std::is_trivially_default_constructible<Record>::value &&
			std::is_trivially_destructible<Record>::value, "Plain pathfind records required");
		const size_t offset = (Line - (reinterpret_cast<size_t>(storage) & (Line - 1))) & (Line - 1);
		return ::new (static_cast<void *>(storage + offset)) Record[count];
	}

	template<class Bytes>
	static Record *tryAligned(unsigned count, unsigned char *&owner, Bytes allocate)
	{
		// The title DMA takes a signed byte count. A future layout with
		// a different stride must stay on the ordinary typed array path.
		constexpr unsigned stride = sizeof(Record);
		if ((stride != Line && stride != Line / 2) || !count || count > (INT_MAX - (Line - 1)) / stride)
			return nullptr;
		unsigned char *raw = nullptr;
		try {
			raw = allocate(count * stride + (Line - 1));
		} catch (...) {
			return nullptr;
		}
		if (!raw)
			return nullptr;
		Record *records = construct(raw, count);
		owner = raw;
		return records;
	}

	static void release(Record *records, unsigned char *owner)
	{
		if (owner)
			delete[] owner;
		else
			delete[] records;
	}
};

static unsigned char *s_pathfindRecordOwner = nullptr;

// The pool is serial and global. Remember returns across searches, but
// issue prefetches only within a sustained native fixed search. Leave the
// zero-initialized table untouched unless the pilot is enabled.
static PathfindFreeOrder<PATHFIND_CELL_INFO_CURRENT_CAPACITY> s_frontierOrder;
struct PathfindFrontierScope
{
	bool active = false;
	void begin(PathfindLaneCounts *counts)
	{
		if (s_cellInfosToAllocate == PATHFIND_CELL_INFO_CURRENT_CAPACITY && !s_frontierOrder.reading) {
			active = s_frontierOrder.recording = s_frontierOrder.reading = true;
			s_frontierOrder.counts = counts;
		}
	}
	~PathfindFrontierScope()
	{
		if (active) {
			s_frontierOrder.reading = false;
			s_frontierOrder.counts = nullptr;
		}
	}
};
#endif

#if !defined(_MSC_VER) || _MSC_VER >= 1300
#if defined(_WIN64)
class PathPerformanceInterval
{
public:
	PathPerformanceInterval() : m_ledger(nullptr), m_interval() {}

	PathPerformanceInterval(rts::performance::KernelPerformanceBatch *batch,
		rts::performance::KernelPerformanceStage stage) :
		m_ledger(nullptr), m_interval()
	{
		begin(batch, stage);
	}

	~PathPerformanceInterval()
	{
		end();
	}

	void begin(rts::performance::KernelPerformanceBatch *batch,
		rts::performance::KernelPerformanceStage stage)
	{
		end();
		if (batch != nullptr && batch->valid())
		{
			m_ledger = &rts::performance::KernelPerformanceLedger::instance();
			m_interval = m_ledger->beginInterval(*batch, stage);
		}
	}

	bool end()
	{
		if (m_ledger == nullptr || !m_interval.valid())
			return false;
		const bool ended = m_ledger->endInterval(m_interval);
		m_interval = rts::performance::KernelPerformanceInterval();
		return ended;
	}

private:
	rts::performance::KernelPerformanceLedger *m_ledger;
	rts::performance::KernelPerformanceInterval m_interval;
	PathPerformanceInterval(const PathPerformanceInterval &);
	PathPerformanceInterval &operator=(const PathPerformanceInterval &);
};

static rts::JobMetricCounter s_pathPerformanceOrdinal = 0;

static rts::performance::KernelPerformanceBatch BeginPathPerformanceBatch(
	unsigned subtype, UnsignedInt frame)
{
	rts::performance::KernelPerformanceBatch token;
	if (s_pathPerformanceOrdinal ==
		~static_cast<rts::JobMetricCounter>(0))
		return token;
	++s_pathPerformanceOrdinal;
	return rts::performance::KernelPerformanceLedger::instance().beginBatch(
		rts::performance::KERNEL_PERFORMANCE_PATH, subtype, frame,
		s_pathPerformanceOrdinal);
}

static void FinishPathPerformanceBatch(
	rts::performance::KernelPerformanceBatch &batch,
	Bool admitted, Bool committed)
{
	if (!batch.valid())
		return;
	rts::performance::KernelPerformanceDisposition disposition =
		committed ? rts::performance::KERNEL_PERFORMANCE_COMMITTED :
		admitted ? rts::performance::KERNEL_PERFORMANCE_ABORTED_AFTER_ADMISSION :
		rts::performance::KERNEL_PERFORMANCE_NOT_ADMITTED;
	rts::performance::KernelPerformanceLedger::instance().endBatch(
		batch, disposition);
	batch = rts::performance::KernelPerformanceBatch();
}

static rts::performance::KernelPerformanceReferenceLedger *
GetPathPerformanceReferenceLedger()
{
	rts::performance::KernelPerformanceReferenceLedger &ledger =
		rts::performance::KernelPerformanceReferenceLedger::instance();
	return ledger.mode() == rts::performance::KERNEL_REFERENCE_DISABLED ?
		nullptr : &ledger;
}

static void FinishPathPerformanceReferenceBatch(
	rts::performance::KernelPerformanceReferenceLedger *ledger,
	rts::performance::KernelPerformanceReferenceBatch &batch,
	rts::performance::KernelPerformanceAttempt &attempt,
	Bool admitted, Bool committed, Bool fallbackEntered,
	Bool fallbackCompleted)
{
	const rts::performance::KernelPerformanceDisposition disposition =
		committed ? rts::performance::KERNEL_PERFORMANCE_COMMITTED :
		admitted ? rts::performance::KERNEL_PERFORMANCE_ABORTED_AFTER_ADMISSION :
			rts::performance::KERNEL_PERFORMANCE_NOT_ADMITTED;
	if (ledger != nullptr && (batch.valid() || attempt.valid()))
	{
		if (TheGameLogic != nullptr)
			TheGameLogic->finishPerformanceReceiptAttempt(attempt, batch,
				disposition, fallbackEntered != FALSE,
				fallbackCompleted != FALSE);
		else if (batch.valid())
			ledger->finishBatch(batch, committed != FALSE);
	}
	batch = rts::performance::KernelPerformanceReferenceBatch();
	attempt = rts::performance::KernelPerformanceAttempt();
}

class PathPerformanceReferenceOperationGuard
{
public:
	PathPerformanceReferenceOperationGuard(
		rts::DeterministicPathOwnerCompletion *completion,
		Bool *operationCompleted, Bool *operationCommitted,
		Bool *materializationBegan) :
		m_completion(completion),
		m_operationCompleted(operationCompleted),
		m_operationCommitted(operationCommitted),
		m_materializationBegan(materializationBegan) {}

	~PathPerformanceReferenceOperationGuard()
	{
		if (m_completion == nullptr || m_operationCompleted == nullptr ||
			m_operationCommitted == nullptr || m_materializationBegan == nullptr ||
			*m_operationCompleted)
			return;
		*m_operationCompleted = TRUE;
		m_completion->finishOperation(*m_operationCommitted != FALSE,
			*m_materializationBegan != FALSE);
	}

private:
	rts::DeterministicPathOwnerCompletion *m_completion;
	Bool *m_operationCompleted;
	Bool *m_operationCommitted;
	Bool *m_materializationBegan;
	PathPerformanceReferenceOperationGuard(
		const PathPerformanceReferenceOperationGuard &);
	PathPerformanceReferenceOperationGuard &operator=(
		const PathPerformanceReferenceOperationGuard &);
};
#endif

struct DirectPathQueueBatchEntry
{
	DirectPathQueueBatchEntry() : objectId(INVALID_ID), queueOrder(-1),
		batchIndex(0), radius(0), centerInCell(FALSE), isHuman(FALSE),
		consumed(FALSE)
#if defined(_WIN64)
		, performanceReferenceOperationCompleted(FALSE),
		performanceReferenceOperationCommitted(FALSE)
#endif
	{
		snapshot = {};
		rawFrom.zero();
		rawTo.zero();
	}

	ObjectID objectId;
	Int queueOrder;
	std::size_t batchIndex;
	Int radius;
	Bool centerInCell;
	Bool isHuman;
	Bool consumed;
	#if defined(_WIN64)
	Bool performanceReferenceOperationCompleted;
	Bool performanceReferenceOperationCommitted;
	#endif
	Coord3D rawFrom;
	Coord3D rawTo;
	std::vector<rts::DirectPathCellFact> callbackFacts;
	std::array<rts::DirectPathCellFact,
		rts::DETERMINISTIC_DIRECT_PATH_NEIGHBOR_COUNT> neighborFacts;
	rts::DirectPathSnapshot snapshot;
};

struct DirectPathQueueBatchContext
{
	DirectPathQueueBatchContext() : generation(0), ready(FALSE),
		multiWorkerExecution(FALSE), activeQueueOrder(-1),
		activeObjectId(INVALID_ID)
#if defined(_WIN64)
		, performanceAdmitted(FALSE),
		performanceReferenceLedger(nullptr),
		performanceReferenceAttempt()
#endif
	{}

	~DirectPathQueueBatchContext()
	{
#if defined(_WIN64)
		const Bool committed = performanceCompletion.committed() ? TRUE : FALSE;
		FinishPathPerformanceReferenceBatch(performanceReferenceLedger,
			performanceReferenceBatch, performanceReferenceAttempt,
			performanceAdmitted, committed,
			performanceCompletion.fallbackEntered() ? TRUE : FALSE,
			performanceCompletion.fallbackCompleted() ? TRUE : FALSE);
		FinishPathPerformanceBatch(performanceBatch, performanceAdmitted,
			committed);
#endif
	}

	std::vector<DirectPathQueueBatchEntry> entries;
	rts::DeterministicDirectPathBatch batch;
	UnsignedInt generation;
	Bool ready;
	Bool multiWorkerExecution;
	Int activeQueueOrder;
	ObjectID activeObjectId;
#if defined(_WIN64)
	rts::performance::KernelPerformanceBatch performanceBatch;
	Bool performanceAdmitted;
	rts::DeterministicPathOwnerCompletion performanceCompletion;
	rts::performance::KernelPerformanceReferenceLedger *performanceReferenceLedger;
	rts::performance::KernelPerformanceAttempt performanceReferenceAttempt;
	rts::performance::KernelPerformanceReferenceBatch performanceReferenceBatch;
#endif
};

struct OrdinaryPathQueueBatchEntry
{
	OrdinaryPathQueueBatchEntry() : objectId(INVALID_ID), queueOrder(-1),
		batchIndex(0), radius(0), centerInCell(FALSE), isHuman(FALSE),
		consumed(FALSE)
#if defined(_WIN64)
		, performanceReferenceOperationCompleted(FALSE),
		performanceReferenceOperationCommitted(FALSE)
#endif
		, ownerToken(0)
	{
		request = {};
		rawFrom.zero();
		rawTo.zero();
	}

	ObjectID objectId;
	Int queueOrder;
	std::size_t batchIndex;
	Int radius;
	Bool centerInCell;
	Bool isHuman;
	Bool consumed;
	#if defined(_WIN64)
	Bool performanceReferenceOperationCompleted;
	Bool performanceReferenceOperationCommitted;
	#endif
	std::uint64_t ownerToken;
	Coord3D rawFrom;
	Coord3D rawTo;
	rts::DeterministicPathRequest request;
};

struct OrdinaryPathQueueBatchContext
{
	OrdinaryPathQueueBatchContext() : generation(0), ready(FALSE),
		multiWorkerExecution(FALSE), activeQueueOrder(-1),
		activeObjectId(INVALID_ID), pendingShadowEntry(
			std::numeric_limits<std::size_t>::max())
#if defined(_WIN64)
		, performanceAdmitted(FALSE),
		performanceReferenceLedger(nullptr),
		performanceReferenceAttempt()
#endif
	{
		grid = {};
	}

	~OrdinaryPathQueueBatchContext()
	{
#if defined(_WIN64)
		const Bool committed = performanceCompletion.committed() ? TRUE : FALSE;
		FinishPathPerformanceReferenceBatch(performanceReferenceLedger,
			performanceReferenceBatch, performanceReferenceAttempt,
			performanceAdmitted, committed,
			performanceCompletion.fallbackEntered() ? TRUE : FALSE,
			performanceCompletion.fallbackCompleted() ? TRUE : FALSE);
		FinishPathPerformanceBatch(performanceBatch, performanceAdmitted,
			committed);
#endif
	}

	std::vector<rts::DeterministicPathCell> navigationCells;
	rts::ImmutableNavigationGrid grid;
	std::vector<OrdinaryPathQueueBatchEntry> entries;
	std::vector<rts::DeterministicOrdinaryPathBatchRequest> requests;
	rts::DeterministicOrdinaryPathBatch batch;
	UnsignedInt generation;
	Bool ready;
	Bool multiWorkerExecution;
	Int activeQueueOrder;
	ObjectID activeObjectId;
	std::size_t pendingShadowEntry;
#if defined(_WIN64)
	rts::performance::KernelPerformanceBatch performanceBatch;
	Bool performanceAdmitted;
	rts::DeterministicPathOwnerCompletion performanceCompletion;
	rts::performance::KernelPerformanceReferenceLedger *performanceReferenceLedger;
	rts::performance::KernelPerformanceAttempt performanceReferenceAttempt;
	rts::performance::KernelPerformanceReferenceBatch performanceReferenceBatch;
#endif
};

#if defined(_WIN64)
template <typename Context>
Bool BeginPathPerformanceLegacyFallback(Context *context)
{
	if (context == nullptr)
		return FALSE;
	for (std::size_t index = 0; index != context->entries.size(); ++index)
	{
		if (context->entries[index].queueOrder == context->activeQueueOrder &&
			context->entries[index].objectId == context->activeObjectId)
		{
			return context->performanceCompletion.beginLegacyFallback() ?
				TRUE : FALSE;
		}
	}
	return FALSE;
}

template <typename Context>
void CompletePathPerformanceLegacyFallback(Context *context, Bool entered)
{
	if (context != nullptr)
		context->performanceCompletion.completeLegacyFallback(entered != FALSE);
}
#endif

namespace
{
rts::DirectPathAuthorityPolicy BuildDirectPathAuthorityPolicy();
Bool ShouldUseDirectPathAuthority();
Bool ShouldPrepareOrdinaryPathWork();
Bool ShouldUseOrdinaryPathAuthority();
Bool ShouldUseCurrentNativeFixedPathfinding();
}
#endif

static UnsignedInt GetPathfindCellInfoCapacity()
{
#if RTS_ZEROHOUR
	// The AI subsystem is constructed before GameLogic/Recorder during engine
	// startup.  Keep that bootstrap allocation on the legacy pool; new-game or
	// replay metadata is available by the time Pathfinder::newMap() runs.
	if (TheGameLogic == nullptr || TheRecorder == nullptr)
		return CELL_INFOS_TO_ALLOCATE;
	return GetPathfindCellInfoCapacityForPolicy(
		true,
		TheGameLogic && TheGameLogic->isInReplayGame(),
		TheRecorder && TheRecorder->replayUsesPathfindQueueCapacity());
#else
	return CELL_INFOS_TO_ALLOCATE;
#endif
}

#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
// Diagnostics intentionally live outside Pathfinder's serialized state. They
// expose capacity pressure without changing replay CRCs, save data, or queue
// ordering in non-diagnostic builds.
static UnsignedInt s_pathfindQueueEnqueueCount = 0;
static UnsignedInt s_pathfindQueueDuplicateCount = 0;
static UnsignedInt s_pathfindQueueFullCount = 0;
static UnsignedInt s_pathfindQueueDequeueCount = 0;
static UnsignedInt s_pathfindQueueHighWater = 0;
static UnsignedInt s_pathfindMapDeferCount = 0;
static UnsignedInt s_pathfindZoneDeferCount = 0;
static UnsignedInt s_pathfindCellInfoInUse = 0;
static UnsignedInt s_pathfindCellInfoHighWater = 0;
static UnsignedInt s_pathfindCellInfoAllocationFailureCount = 0;
#endif

// Path-slice counters remain available in native release builds so installed
// lifecycle validation can prove real worker execution and owner authority.
// They remain process-local diagnostics outside Pathfinder's xfer/CRC state.
static UnsignedInt s_directPathEligibleCount = 0;
static UnsignedInt s_directPathSubmittedCount = 0;
static UnsignedInt s_directPathExecutedCount = 0;
static UnsignedInt s_directPathWorkerExecutedCount = 0;
static UnsignedInt s_directPathOwnerHelpedCount = 0;
static UnsignedInt s_directPathAuthoritativeCommitCount = 0;
static UnsignedInt s_directPathAuthoritativeMultiWorkerCommitCount = 0;
static UnsignedInt s_directPathStaleCount = 0;
static UnsignedInt s_directPathFailureCount = 0;
static UnsignedInt s_directPathSerialFallbackCount = 0;
static UnsignedInt s_directPathUnsupportedAuthorityCount = 0;
static UnsignedInt s_directPathShadowAuthorityCount = 0;
static UnsignedInt s_directPathStaleAuthorityCount = 0;
static UnsignedInt s_directPathMalformedAuthorityCount = 0;
static UnsignedInt s_directPathShadowOnlyCount = 0;
static UnsignedInt s_directPathTimeoutCount = 0;
static UnsignedInt s_directPathPeakActiveWorkers = 0;
static UnsignedInt s_directPathMinCallbackCount = 0;
static UnsignedInt s_directPathMaxCallbackCount = 0;
static UnsignedInt s_directPathResetEpoch = 0;
static UnsignedInt s_directPathLateDrainBaseline = 0;
static UnsignedInt s_ordinaryPathResetEpoch = 0;
static UnsignedInt s_ordinaryPathEligibleCount = 0;
static UnsignedInt s_ordinaryPathSubmittedRequestCount = 0;
static UnsignedInt s_ordinaryPathSubmittedRangeCount = 0;
static UnsignedInt s_ordinaryPathWorkerExecutedRequestCount = 0;
static UnsignedInt s_ordinaryPathWorkerExecutedRangeCount = 0;
static UnsignedInt s_ordinaryPathOwnerHelpedRangeCount = 0;
static UnsignedInt s_ordinaryPathFailedRangeCount = 0;
static UnsignedInt s_ordinaryPathPhysicalWorkerMask = 0;
static UnsignedInt s_ordinaryPathDistinctPhysicalWorkerCount = 0;
static Bool s_ordinaryPathPhysicalWorkerMaskComplete = TRUE;
static UnsignedInt s_ordinaryPathAuthoritativeCommitCount = 0;
static UnsignedInt s_ordinaryPathAuthoritativeMultiWorkerCommitCount = 0;
static UnsignedInt s_ordinaryPathStaleCount = 0;
static UnsignedInt s_ordinaryPathValidationFailureCount = 0;
static UnsignedInt s_ordinaryPathSerialFallbackCount = 0;
static UnsignedInt s_ordinaryPathShadowComparisonCount = 0;
static UnsignedInt s_ordinaryPathShadowMismatchCount = 0;
static UnsignedInt s_ordinaryPathTimeoutCount = 0;
static UnsignedInt s_ordinaryPathLateDrainBaseline = 0;
static UnsignedInt s_ordinaryPathPeakActiveWorkers = 0;
static UnsignedInt s_ordinaryPathMaximumBatchRequests = 0;
static UnsignedInt s_ordinaryPathMaximumRangeCount = 0;
static UnsignedInt s_ordinaryPathMaximumGrainSize = 0;

#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
static UnsignedInt s_pathfindStatsLastReportFrame = 0;

static Int GetPathfindQueueDepth(Int head, Int tail)
{
	Int depth = tail - head;
	if (depth < 0)
		depth += PATHFIND_QUEUE_LEN;
	return depth;
}

#endif

DirectPathRuntimeMetrics GetDirectPathRuntimeMetrics()
{
	DirectPathRuntimeMetrics metrics = { 0 };
	metrics.resetEpoch = s_directPathResetEpoch;
	metrics.eligibleRequests = s_directPathEligibleCount;
	metrics.submittedJobs = s_directPathSubmittedCount;
	metrics.executedJobs = s_directPathExecutedCount;
	metrics.workerExecutedJobs = s_directPathWorkerExecutedCount;
	metrics.ownerHelpedJobs = s_directPathOwnerHelpedCount;
	metrics.authoritativeCommits = s_directPathAuthoritativeCommitCount;
	metrics.authoritativeMultiWorkerCommits =
		s_directPathAuthoritativeMultiWorkerCommitCount;
	metrics.staleRejections = s_directPathStaleCount;
	metrics.validationFailures = s_directPathFailureCount;
	metrics.serialFallbacks = s_directPathSerialFallbackCount;
	metrics.unsupportedAuthoritativeCommits =
		s_directPathUnsupportedAuthorityCount;
	metrics.shadowAuthoritativeCommits = s_directPathShadowAuthorityCount;
	metrics.staleAuthoritativeCommits = s_directPathStaleAuthorityCount;
	metrics.malformedAuthoritativeCommits = s_directPathMalformedAuthorityCount;
	metrics.shadowOnlyExecutions = s_directPathShadowOnlyCount;
	metrics.timeoutCancellations = s_directPathTimeoutCount;
	#if !defined(_MSC_VER) || _MSC_VER >= 1300
	const UnsignedInt lateDrainCount =
		rts::GetDeterministicDirectPathLateDrainExecutionCount();
	metrics.lateDrainExecutions = lateDrainCount >= s_directPathLateDrainBaseline ?
		lateDrainCount - s_directPathLateDrainBaseline : lateDrainCount;
	#endif
	metrics.peakActiveWorkers = s_directPathPeakActiveWorkers;
	metrics.minimumCallbackCount = s_directPathMinCallbackCount;
	metrics.maximumCallbackCount = s_directPathMaxCallbackCount;
	return metrics;
}

void ResetDirectPathRuntimeMetrics()
{
	++s_directPathResetEpoch;
	if (s_directPathResetEpoch == 0)
		++s_directPathResetEpoch;
	#if !defined(_MSC_VER) || _MSC_VER >= 1300
	s_directPathLateDrainBaseline =
		rts::GetDeterministicDirectPathLateDrainExecutionCount();
	#else
	s_directPathLateDrainBaseline = 0;
	#endif
	s_directPathEligibleCount = 0;
	s_directPathSubmittedCount = 0;
	s_directPathExecutedCount = 0;
	s_directPathWorkerExecutedCount = 0;
	s_directPathOwnerHelpedCount = 0;
	s_directPathAuthoritativeCommitCount = 0;
	s_directPathAuthoritativeMultiWorkerCommitCount = 0;
	s_directPathStaleCount = 0;
	s_directPathFailureCount = 0;
	s_directPathSerialFallbackCount = 0;
	s_directPathUnsupportedAuthorityCount = 0;
	s_directPathShadowAuthorityCount = 0;
	s_directPathStaleAuthorityCount = 0;
	s_directPathMalformedAuthorityCount = 0;
	s_directPathShadowOnlyCount = 0;
	s_directPathTimeoutCount = 0;
	s_directPathPeakActiveWorkers = 0;
	s_directPathMinCallbackCount = 0;
	s_directPathMaxCallbackCount = 0;
}

OrdinaryPathRuntimeMetrics GetOrdinaryPathRuntimeMetrics()
{
	OrdinaryPathRuntimeMetrics metrics = { 0 };
	metrics.resetEpoch = s_ordinaryPathResetEpoch;
	metrics.eligibleRequests = s_ordinaryPathEligibleCount;
	metrics.submittedRequests = s_ordinaryPathSubmittedRequestCount;
	metrics.submittedRangeJobs = s_ordinaryPathSubmittedRangeCount;
	metrics.workerExecutedRequests = s_ordinaryPathWorkerExecutedRequestCount;
	metrics.workerExecutedRangeJobs = s_ordinaryPathWorkerExecutedRangeCount;
	metrics.ownerHelpedRangeJobs = s_ordinaryPathOwnerHelpedRangeCount;
	metrics.failedRangeJobs = s_ordinaryPathFailedRangeCount;
	metrics.physicalWorkerMask = s_ordinaryPathPhysicalWorkerMask;
	metrics.distinctPhysicalWorkers =
		s_ordinaryPathDistinctPhysicalWorkerCount;
	metrics.physicalWorkerMaskComplete =
		s_ordinaryPathPhysicalWorkerMaskComplete;
	metrics.authoritativeCommits = s_ordinaryPathAuthoritativeCommitCount;
	metrics.authoritativeMultiWorkerCommits =
		s_ordinaryPathAuthoritativeMultiWorkerCommitCount;
	metrics.staleRejections = s_ordinaryPathStaleCount;
	metrics.validationFailures = s_ordinaryPathValidationFailureCount;
	metrics.serialFallbacks = s_ordinaryPathSerialFallbackCount;
	metrics.shadowComparisons = s_ordinaryPathShadowComparisonCount;
	metrics.shadowMismatches = s_ordinaryPathShadowMismatchCount;
	metrics.timeoutCancellations = s_ordinaryPathTimeoutCount;
	#if !defined(_MSC_VER) || _MSC_VER >= 1300
	const UnsignedInt lateDrainCount =
		rts::GetDeterministicOrdinaryPathLateDrainExecutionCount();
	metrics.lateDrainExecutions = lateDrainCount >= s_ordinaryPathLateDrainBaseline ?
		lateDrainCount - s_ordinaryPathLateDrainBaseline : lateDrainCount;
	#endif
	metrics.peakActiveWorkers = s_ordinaryPathPeakActiveWorkers;
	metrics.maximumBatchRequests = s_ordinaryPathMaximumBatchRequests;
	metrics.maximumRangeCount = s_ordinaryPathMaximumRangeCount;
	metrics.maximumGrainSize = s_ordinaryPathMaximumGrainSize;
	return metrics;
}

void ResetOrdinaryPathRuntimeMetrics()
{
	++s_ordinaryPathResetEpoch;
	if (s_ordinaryPathResetEpoch == 0)
		++s_ordinaryPathResetEpoch;
	#if !defined(_MSC_VER) || _MSC_VER >= 1300
	s_ordinaryPathLateDrainBaseline =
		rts::GetDeterministicOrdinaryPathLateDrainExecutionCount();
	#else
	s_ordinaryPathLateDrainBaseline = 0;
	#endif
	s_ordinaryPathEligibleCount = 0;
	s_ordinaryPathSubmittedRequestCount = 0;
	s_ordinaryPathSubmittedRangeCount = 0;
	s_ordinaryPathWorkerExecutedRequestCount = 0;
	s_ordinaryPathWorkerExecutedRangeCount = 0;
	s_ordinaryPathOwnerHelpedRangeCount = 0;
	s_ordinaryPathFailedRangeCount = 0;
	s_ordinaryPathPhysicalWorkerMask = 0;
	s_ordinaryPathDistinctPhysicalWorkerCount = 0;
	s_ordinaryPathPhysicalWorkerMaskComplete = TRUE;
	s_ordinaryPathAuthoritativeCommitCount = 0;
	s_ordinaryPathAuthoritativeMultiWorkerCommitCount = 0;
	s_ordinaryPathStaleCount = 0;
	s_ordinaryPathValidationFailureCount = 0;
	s_ordinaryPathSerialFallbackCount = 0;
	s_ordinaryPathShadowComparisonCount = 0;
	s_ordinaryPathShadowMismatchCount = 0;
	s_ordinaryPathTimeoutCount = 0;
	s_ordinaryPathPeakActiveWorkers = 0;
	s_ordinaryPathMaximumBatchRequests = 0;
	s_ordinaryPathMaximumRangeCount = 0;
	s_ordinaryPathMaximumGrainSize = 0;
}

static UnsignedInt HashPathfindRequestObjectID(ObjectID id)
{
	UnsignedInt value = static_cast<UnsignedInt>(id);
	value ^= value >> 16;
	value *= 0x7feb352dU;
	value ^= value >> 15;
	return value & (PATHFIND_QUEUE_MEMBERSHIP_LEN - 1);
}

//-----------------------------------------------------------------------------------
PathNode::PathNode() :
	m_nextOpti(nullptr),
	m_next(nullptr),
	m_prev(nullptr),
	m_nextOptiDist2D(0),
	m_canOptimize(false),
	m_id(-1)
{
	m_nextOptiDirNorm2D.x = 0;
	m_nextOptiDirNorm2D.y = 0;
	m_pos.zero();
	m_layer = LAYER_INVALID;
}

//-----------------------------------------------------------------------------------
PathNode::~PathNode()
{
}

//-----------------------------------------------------------------------------------
void PathNode::setNextOptimized(PathNode *node)
{
	m_nextOpti = node;
	if (node)
	{
		m_nextOptiDirNorm2D.x = node->getPosition()->x - getPosition()->x;
		m_nextOptiDirNorm2D.y = node->getPosition()->y - getPosition()->y;
		m_nextOptiDist2D = m_nextOptiDirNorm2D.length();
		if (m_nextOptiDist2D == 0.0f)
		{
			//DEBUG_LOG(("Warning - Path Seg length == 0, adjusting. john a."));
			m_nextOptiDist2D = 0.01f;
		}
		m_nextOptiDirNorm2D.x /= m_nextOptiDist2D;
		m_nextOptiDirNorm2D.y /= m_nextOptiDist2D;
	}
	else
	{
		m_nextOptiDist2D = 0;
	}
}

//-----------------------------------------------------------------------------------
/// given a list, prepend this node, return new list
PathNode *PathNode::prependToList( PathNode *list )
{
	m_next = list;
	if (list)
		list->m_prev = this;
	m_prev = nullptr;
	return this;
}

//-----------------------------------------------------------------------------------
/// given a list, append this node, return new list.  slow implementation.
/// @todo optimize this
PathNode *PathNode::appendToList( PathNode *list )
{
	if (list == nullptr)
	{
		m_next = nullptr;
		m_prev = nullptr;
		return this;
	}

	PathNode *tail;
	for( tail = list; tail->m_next; tail = tail->m_next )
		;

	tail->m_next = this;
	m_prev = tail;
	m_next = nullptr;

	return list;
}

//-----------------------------------------------------------------------------------
/// given a node, append new node to this.
void PathNode::append( PathNode *newNode )
{
	newNode->m_next = this->m_next;
	newNode->m_prev = this;
	if (newNode->m_next) {
		newNode->m_next->m_prev = newNode;
	}
	this->m_next = newNode;

}

//-----------------------------------------------------------------------------------
/**
 * Compute direction vector to next node
 */
const Coord3D *PathNode::computeDirectionVector()
{
	static Coord3D dir;

	if (m_next == nullptr)
	{
		if (m_prev == nullptr)
		{
			// only one node on whole path - no direction
			dir.x = 0.0f;
			dir.y = 0.0f;
			dir.z = 0.0f;
		}
		else
		{
			// tail node - continue prior direction
			return m_prev->computeDirectionVector();
		}
	}
	else
	{
		dir.x = m_next->m_pos.x - m_pos.x;
		dir.y = m_next->m_pos.y - m_pos.y;
		dir.z = m_next->m_pos.z - m_pos.z;
	}

	return &dir;
}


//-----------------------------------------------------------------------------------
Path::Path():
m_path(nullptr),
m_pathTail(nullptr),
m_isOptimized(FALSE),
m_blockedByAlly(FALSE),
m_cpopRecentStart(nullptr),
m_cpopCountdown(MAX_CPOP),
m_cpopValid(FALSE)
{
	m_cpopIn.zero();
	m_cpopOut.distAlongPath=0;
	m_cpopOut.layer = LAYER_GROUND;
	m_cpopOut.posOnPath.zero();
}

Path::~Path()
{
	PathNode *node, *nextNode;

	// delete all of the path nodes
	for( node = m_path; node; node = nextNode )
	{
		nextNode = node->getNext();
		deleteInstance(node);
	}
}

// ------------------------------------------------------------------------------------------------
/** CRC */
// ------------------------------------------------------------------------------------------------
void Path::crc( Xfer *xfer )
{
}

// ------------------------------------------------------------------------------------------------
/** Xfer Method */
// ------------------------------------------------------------------------------------------------
void Path::xfer( Xfer *xfer )
{
  // version
  XferVersion currentVersion = 1;
  XferVersion version = currentVersion;
  xfer->xferVersion( &version, currentVersion );

	PathNode *node = m_path;
	Int count = 0;
	while (node) {
		count++;
		node = node->getNext();
	}
	xfer->xferInt(&count);

	if (xfer->getXferMode() == XFER_SAVE)	{
		node = m_pathTail;  // Write them out backwards.
		while (node) {
			node->m_id = count;
			xfer->xferInt(&count);
			Coord3D pos = *node->getPosition();
			xfer->xferCoord3D(&pos);
			PathfindLayerEnum layer = node->getLayer();
			xfer->xferUser(&layer, sizeof(layer));
			Bool canOpt = node->getCanOptimize();
			xfer->xferBool(&canOpt);
			Int id = -1;
			if (node->getNextOptimized()) {
				id = node->getNextOptimized()->m_id;
			}
			xfer->xferInt(&id);
			count--;
			node = node->getPrevious();
		}
		DEBUG_ASSERTCRASH(count==0, ("Wrong data count"));
	} else {
		m_cpopValid = FALSE;
		while (count) {
			Int nodeId;
			xfer->xferInt(&nodeId);
			DEBUG_ASSERTCRASH(nodeId==count, ("Bad data"));
			Coord3D pos;
			xfer->xferCoord3D(&pos);
			PathfindLayerEnum layer;
			xfer->xferUser(&layer, sizeof(layer));
			Bool canOpt;
			xfer->xferBool(&canOpt);
			Int optID = -1;
			xfer->xferInt(&optID);
			PathNode *node = newInstance(PathNode);
			node->m_id = nodeId;
			node->setPosition(&pos);
			node->setLayer(layer);
			node->setCanOptimize(canOpt);
			PathNode *optNode = nullptr;
			if (optID > 0) {
				optNode = m_path;
				while (optNode && optNode->m_id != optID) {
					optNode = optNode->getNext();
				}
				DEBUG_ASSERTCRASH (optNode && optNode->m_id == optID, ("Could not find optimized link."));
			}
			m_path = node->prependToList(m_path);
			if (m_pathTail == nullptr)
				m_pathTail = node;
			if (optNode) {
				node->setNextOptimized(optNode);
			}
			count--;
		}
	}

	xfer->xferBool(&m_isOptimized);
	Int obsolete1 = 0;
	xfer->xferInt(&obsolete1);
	UnsignedInt obsolete2;
	xfer->xferUnsignedInt(&obsolete2);
	xfer->xferBool(&m_blockedByAlly);


#if defined(RTS_DEBUG)
	if (TheGlobalData->m_debugAI == AI_DEBUG_PATHS)
	{
		extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);
 		RGBColor color;
		color.blue = 0;
		color.red = color.green = 1;
		Coord3D pos;
		addIcon(nullptr, 0, 0, color); // erase feedback.
		for( PathNode *node = getFirstNode(); node; node = node->getNext() )
		{

			// create objects to show path - they decay

			pos = *node->getPosition();
			addIcon(&pos, PATHFIND_CELL_SIZE_F*.25f, 200, color);
		}

		// show optimized path
		for( node = getFirstNode(); node; node = node->getNextOptimized() )
		{
			pos = *node->getPosition();
			addIcon(&pos, PATHFIND_CELL_SIZE_F*.8f, 200, color);
		}
		TheAI->pathfinder()->setDebugPath(this);
	}
#endif
}

// ------------------------------------------------------------------------------------------------
/** Load post process */
// ------------------------------------------------------------------------------------------------
void Path::loadPostProcess()
{
}

/**
 * Create a new node at the head of the path
 */
void Path::prependNode( const Coord3D *pos, PathfindLayerEnum layer )
{
	PathNode *node = newInstance(PathNode);

	node->setPosition( pos );
	node->setLayer(layer);

	m_path = node->prependToList( m_path );

	if (m_pathTail == nullptr)
		m_pathTail = node;

	m_isOptimized = false;

#ifdef CPOP_STARTS_FROM_PREV_SEG
	m_cpopRecentStart = nullptr;
#endif
}

/**
 * Create a new node at the tail of the path
 */
void Path::appendNode( const Coord3D *pos, PathfindLayerEnum layer )
{
	if (m_isOptimized && m_pathTail)
	{
		/* Check for duplicates. */
		if (pos->x == m_pathTail->getPosition()->x && pos->y == m_pathTail->getPosition()->y) {
			DEBUG_LOG(("Warning - Path Seg length == 0, ignoring. john a."));
			return;
		}
	}
	PathNode *node = newInstance(PathNode);

	node->setPosition( pos );
	node->setLayer(layer);

	if (m_path && m_pathTail && !m_pathTail->getNext())
		m_pathTail->append(node);
	else
		m_path = node->appendToList(m_path);

	if (m_isOptimized && m_pathTail)
	{
		m_pathTail->setNextOptimized(node);
	}

	m_pathTail = node;

#ifdef CPOP_STARTS_FROM_PREV_SEG
	m_cpopRecentStart = nullptr;
#endif
}
/**
 * Create a new node at the tail of the path
 */
void Path::updateLastNode( const Coord3D *pos )
{
	PathfindLayerEnum layer = TheTerrainLogic->getLayerForDestination(pos);
	if (m_pathTail) {
		m_pathTail->setPosition(pos);
		m_pathTail->setLayer(layer);
	}
	if (m_isOptimized && m_pathTail)
	{
		PathNode *node = m_path;
		while(node && node->getNextOptimized() != m_pathTail) {
			node = node->getNextOptimized();
		}
		if (node && node->getNextOptimized() == m_pathTail) {
			node->setNextOptimized(m_pathTail);
		}
	}
}

/**
 * Optimize the path by checking line of sight
 */
void Path::optimize( const Object *obj, LocomotorSurfaceTypeMask acceptableSurfaces, Bool blocked )
{
	PathNode *node, *anchor;

	// start with first node in the path
	anchor = getFirstNode();

	Bool firstNode = true;
	PathfindLayerEnum firstLayer = anchor->getLayer();

	// backwards.

	//
	// For each node in the path, check LOS from last node in path, working forward.
	// When a clear LOS is found, keep the resulting straight line segment.
	//
	while( anchor != getLastNode() )
	{
		// find the farthest node in the path that has a clear line-of-sight to this anchor
		Bool optimizedSegment = false;
		PathfindLayerEnum layer = anchor->getLayer();
		PathfindLayerEnum curLayer = anchor->getLayer();
		Int count = 0;
		const Int ALLOWED_STEPS = 3; // we can optimize 3 steps to or from a bridge.  Otherwise, we need to insert a point. jba.
		for (node = anchor->getNext(); node->getNext(); node=node->getNext()) {
			count++;
			if (curLayer==LAYER_GROUND) {
				if (node->getLayer() != curLayer) {
					layer = node->getLayer();
					curLayer = layer;
					if (count > ALLOWED_STEPS) break;
				}
			}	else {
				if (node->getNext()->getLayer() != curLayer) {
					if (count > ALLOWED_STEPS) break;
				}
			}
			curLayer = node->getLayer();
			if (node->getCanOptimize()==false) {
				break;
			}
		}
		if (firstNode) {
			layer = firstLayer;
			firstNode = false;
		}
		//PathfindLayerEnum curLayer = LAYER_GROUND;
		for( ; node != anchor; node = node->getPrevious() )
		{
			Bool isPassable = false;
			//CRCDEBUG_LOG(("Path::optimize() calling isLinePassable()"));
			if (TheAI->pathfinder()->isLinePassable( obj, acceptableSurfaces, layer, *anchor->getPosition(),
				*node->getPosition(), blocked, false))
			{
				isPassable = true;
			}
			PathfindCell* cell = TheAI->pathfinder()->getCell( layer, node->getPosition());
			if (cell && cell->getType()==PathfindCell::CELL_CLIFF && !cell->getPinched()) {
				isPassable = true;
			}
			// Horizontal, diagonal, and vertical steps are passable.
			if (!isPassable) {
				Int dx = node->getPosition()->x - anchor->getPosition()->x;
				Int dy = node->getPosition()->y - anchor->getPosition()->y;
				Bool mightBePassable = false;
				if (IABS(dx)==PATHFIND_CELL_SIZE && IABS(dy)==PATHFIND_CELL_SIZE) {
					isPassable = true;
				}
				PathNode *tmpNode;
				if (dx==0) {
					mightBePassable = true;
					for (tmpNode = node->getPrevious(); tmpNode && tmpNode != anchor; tmpNode = tmpNode->getPrevious()) {
						dx = tmpNode->getNext()->getPosition()->x - tmpNode->getPosition()->x;
						if (dx!=0) mightBePassable = false;
					}
				}
				if (dy==0) {
					mightBePassable = true;
					for (tmpNode = node->getPrevious(); tmpNode && tmpNode != anchor; tmpNode = tmpNode->getPrevious()) {
						dy = tmpNode->getNext()->getPosition()->y - tmpNode->getPosition()->y;
						if (dy!=0) mightBePassable = false;
					}
				}
				if (dx == dy) {
					mightBePassable = true;
					for (tmpNode = node->getPrevious(); tmpNode &&   tmpNode != anchor; tmpNode = tmpNode->getPrevious()) {
						dx = tmpNode->getNext()->getPosition()->x - tmpNode->getPosition()->x;
						dy = tmpNode->getNext()->getPosition()->y - tmpNode->getPosition()->y;
						if (dy!=dx) mightBePassable = false;
					}
				}
				if (dx == -dy) {
					mightBePassable = true;
					for (tmpNode = node->getPrevious(); tmpNode &&   tmpNode != anchor; tmpNode = tmpNode->getPrevious()) {
						dx = tmpNode->getNext()->getPosition()->x - tmpNode->getPosition()->x;
						dy = tmpNode->getNext()->getPosition()->y - tmpNode->getPosition()->y;
						if (dy!=-dx) mightBePassable = false;
					}
				}
				if (mightBePassable) {
					isPassable = true;
				}
			}
			if (isPassable)
			{
				// anchor can directly see this node, make it next in the optimized path
				anchor->setNextOptimized( node );
				anchor = node;
				optimizedSegment = true;
				break;
			}
		}

		if (optimizedSegment == false)
		{
			// for some reason, there is no clear LOS between the anchor node and the very next node
			anchor->setNextOptimized( anchor->getNext() );
			anchor = anchor->getNext();
		}
	}

	// the path has been optimized
	m_isOptimized = true;
}

/**
 * Optimize the path by checking line of sight
 */
void Path::optimizeGroundPath( Bool crusher, Int pathDiameter )
{
	PathNode *node, *anchor;

	// start with first node in the path
	anchor = getFirstNode();

	//
	// For each node in the path, check LOS from last node in path, working forward.
	// When a clear LOS is found, keep the resulting straight line segment.
	//
	while( anchor != getLastNode() )
	{
		// find the farthest node in the path that has a clear line-of-sight to this anchor
		Bool optimizedSegment = false;
		PathfindLayerEnum layer = anchor->getLayer();
		PathfindLayerEnum curLayer = anchor->getLayer();
		Int count = 0;
		const Int ALLOWED_STEPS = 3; // we can optimize 3 steps to or from a bridge.  Otherwise, we need to insert a point. jba.
		for (node = anchor->getNext(); node->getNext(); node=node->getNext()) {
			count++;
			if (curLayer==LAYER_GROUND) {
				if (node->getLayer() != curLayer) {
					layer = node->getLayer();
					curLayer = layer;
					if (count > ALLOWED_STEPS) break;
				}
			}	else {
				if (node->getNext()->getLayer() != curLayer) {
					if (count > ALLOWED_STEPS) break;
				}
			}
			curLayer = node->getLayer();
		}

		// find the farthest node in the path that has a clear line-of-sight to this anchor
		for( ; node != anchor; node = node->getPrevious() )
		{
			Bool isPassable = false;
			//CRCDEBUG_LOG(("Path::optimize() calling isLinePassable()"));
			if (TheAI->pathfinder()->isGroundPathPassable( crusher, *anchor->getPosition(), layer,
				*node->getPosition(), pathDiameter))
			{
				isPassable = true;
			}
			// Horizontal, diagonal, and vertical steps are passable.
			if (!isPassable) {
				Int dx = node->getPosition()->x - anchor->getPosition()->x;
				Int dy = node->getPosition()->y - anchor->getPosition()->y;
				Bool mightBePassable = false;
				PathNode *tmpNode;
				if (dx==0) {
					mightBePassable = true;
					for (tmpNode = node->getPrevious(); tmpNode && tmpNode != anchor; tmpNode = tmpNode->getPrevious()) {
						dx = tmpNode->getNext()->getPosition()->x - tmpNode->getPosition()->x;
						if (dx!=0) mightBePassable = false;
					}
				}
				if (dy==0) {
					mightBePassable = true;
					for (tmpNode = node->getPrevious(); tmpNode && tmpNode != anchor; tmpNode = tmpNode->getPrevious()) {
						dy = tmpNode->getNext()->getPosition()->y - tmpNode->getPosition()->y;
						if (dy!=0) mightBePassable = false;
					}
				}
				if (dx == dy) {
					mightBePassable = true;
					for (tmpNode = node->getPrevious(); tmpNode &&   tmpNode != anchor; tmpNode = tmpNode->getPrevious()) {
						dx = tmpNode->getNext()->getPosition()->x - tmpNode->getPosition()->x;
						dy = tmpNode->getNext()->getPosition()->y - tmpNode->getPosition()->y;
						if (dy!=dx) mightBePassable = false;
					}
				}
				if (dx == -dy) {
					mightBePassable = true;
					for (tmpNode = node->getPrevious(); tmpNode &&   tmpNode != anchor; tmpNode = tmpNode->getPrevious()) {
						dx = tmpNode->getNext()->getPosition()->x - tmpNode->getPosition()->x;
						dy = tmpNode->getNext()->getPosition()->y - tmpNode->getPosition()->y;
						if (dy!=-dx) mightBePassable = false;
					}
				}
				if (mightBePassable) {
					isPassable = true;
				}
			}
			if (isPassable)
			{
				// anchor can directly see this node, make it next in the optimized path
				anchor->setNextOptimized( node );
				anchor = node;
				optimizedSegment = true;
				break;
			}
		}

		if (optimizedSegment == false)
		{
			// for some reason, there is no clear LOS between the anchor node and the very next node
			anchor->setNextOptimized( anchor->getNext() );
			anchor = anchor->getNext();
		}
	}

	// Remove jig/jogs :) jba.
	for (anchor=getFirstNode(); anchor!=nullptr; anchor=anchor->getNextOptimized()) {
		node = anchor->getNextOptimized();
		if (node && node->getNextOptimized()) {
			Real dx = node->getPosition()->x - anchor->getPosition()->x;
			Real dy = node->getPosition()->y - anchor->getPosition()->y;
			// If the x & y offsets are less than 2 pathfind cells, kill it.
			if (dx*dx+dy*dy < sqr(PATHFIND_CELL_SIZE_F)*3.9f) {
				anchor->setNextOptimized(node->getNextOptimized());
			}
		}
	}

	// the path has been optimized
	m_isOptimized = true;
}

inline Bool isReallyClose(const Coord3D& a, const Coord3D& b)
{
	const Real CLOSE_ENOUGH = 0.1f;
	return
		fabs(a.x-b.x) <= CLOSE_ENOUGH &&
		fabs(a.y-b.y) <= CLOSE_ENOUGH &&
		fabs(a.z-b.z) <= CLOSE_ENOUGH;
}

/**
 * Given a location, return the closest position on the path.
 * If 'allowBacktrack' is true, the entire path is considered.
 * If it is false, the point computed cannot be prior to previously returned non-backtracking points on this path.
 * Because the path "knows" the direction of travel, it will "lead" the given position a bit
 * to ensure the path is followed in the intended direction.
 *
 * Note: The path cleanup does not take into account rolling terrain, so we can end up with
 * these situations:
 *
 *           B
 *        ######
 *      ##########
 *  A-##----------##---C
 * #######################
 *
 *
 * When an agent gets to B, he seems far off of the path, but it really not.
 * There are similar problems with valleys.
 *
 * Since agents track the closest path, if a high hill gets close to the underside of
 * a bridge, an agent may 'jump' to the higher path.  This must be avoided in maps.
 *
 * return along-path distance to the end will be returned as function result
 */
void Path::computePointOnPath(
	const Object* obj,
	const LocomotorSet& locomotorSet,
	const Coord3D& pos,
	ClosestPointOnPathInfo& out
)
{
	CRCDEBUG_LOG(("Path::computePointOnPath() for %s", DebugDescribeObject(obj).str()));

	out.layer = LAYER_GROUND;
	out.posOnPath.zero();
	out.distAlongPath = 0;

	if (m_path == nullptr)
	{
		m_cpopValid = false;
		return;
	}
	out.layer = m_path->getLayer();

	if (m_cpopValid && m_cpopCountdown>0 && isReallyClose(pos, m_cpopIn))
	{
		out = m_cpopOut;
		m_cpopCountdown--;
		CRCDEBUG_LOG(("Path::computePointOnPath() end because we're really close"));
		return;
	}
	m_cpopCountdown = MAX_CPOP;

	// default pathPos to end of the path
	out.posOnPath = *getLastNode()->getPosition();

	const PathNode* closeNode = nullptr;
	Coord2D toPos;
	Real closeDistSqr = 99999999.9f;
	Real totalPathLength = 0.0f;
	Real lengthAlongPathToPos = 0.0f;

	//
	// Find the closest segment of the path
	//
#ifdef CPOP_STARTS_FROM_PREV_SEG
	const PathNode* prevNode = m_cpopRecentStart;
	if (prevNode == nullptr)
		prevNode = m_path;
#else
	const PathNode* prevNode = m_path;
#endif
	Coord2D segmentDirNorm;
	Real segmentLength;

	// note that the seg dir and len returned by this is the dist & vec from 'prevNode' to 'node'
	for ( const PathNode* node = prevNode->getNextOptimized(&segmentDirNorm, &segmentLength);
				node != nullptr;
				node = node->getNextOptimized(&segmentDirNorm, &segmentLength) )
	{
		const Coord3D* prevNodePos = prevNode->getPosition();
		const Coord3D* nodePos = node->getPosition();

		// compute vector from start of segment to pos
		toPos.x = pos.x - prevNodePos->x;
		toPos.y = pos.y - prevNodePos->y;

		// compute distance projection of 'toPos' onto segment
		Real alongPathDist = segmentDirNorm.x * toPos.x + segmentDirNorm.y * toPos.y;

		Coord3D pointOnPath;
		if (alongPathDist < 0.0f)
		{
			// projected point is before start of segment, use starting point
			alongPathDist = 0.0f;
			pointOnPath = *prevNodePos;
		}
		else if (alongPathDist > segmentLength)
		{
			// projected point is beyond end of segment, use end point
			if (node->getNextOptimized() == nullptr)
			{
				alongPathDist = segmentLength;
				pointOnPath = *nodePos;
			}
			else
			{
				// beyond the end of this segment, skip this segment
				// if bend is sharp, start of next segment will grab this point
				// if bend is gradual, the point will project into the next segment
				totalPathLength += segmentLength;
				prevNode = node;
				continue;
			}
		}
		else
		{
			// projected point is on this segment, compute it
			pointOnPath.x = prevNodePos->x + alongPathDist * segmentDirNorm.x;
			pointOnPath.y = prevNodePos->y + alongPathDist * segmentDirNorm.y;
			pointOnPath.z = 0;
		}

		// compute distance to point on path, and track the closest we've found so far
		Coord2D offset;
		offset.x = pos.x - pointOnPath.x;
		offset.y = pos.y - pointOnPath.y;

		Real offsetDistSqr = offset.x*offset.x + offset.y*offset.y;
		if (offsetDistSqr < closeDistSqr)
		{
			closeDistSqr = offsetDistSqr;
			closeNode = prevNode;
			out.posOnPath = pointOnPath;

			lengthAlongPathToPos = totalPathLength + alongPathDist;
		}

		// add this segment's length to find total path length
		/// @todo Precompute this and store in path
		totalPathLength += segmentLength;
		prevNode = node;
		DUMPCOORD3D(&pointOnPath);
	}

#ifdef CPOP_STARTS_FROM_PREV_SEG
	m_cpopRecentStart = closeNode;
#endif

	//
	// Compute the goal movement position for this agent
	//
	if (closeNode && closeNode->getNextOptimized())
	{
		// note that the seg dir and len returned by this is the dist & vec from 'closeNode' to 'closeNext'
		const PathNode* closeNext = closeNode->getNextOptimized(&segmentDirNorm, &segmentLength);
		const Coord3D* nextNodePos = closeNext->getPosition();
		const Coord3D* closeNodePos = closeNode->getPosition();

		const PathNode* closePrev = closeNode->getPrevious();
		if (closePrev && closePrev->getLayer() > LAYER_GROUND)
		{
			out.layer = closeNode->getLayer();
		}
		if (closeNode->getLayer() > LAYER_GROUND)
		{
			out.layer = closeNode->getLayer();
		}

		if (closeNext->getLayer() > LAYER_GROUND)
		{
			out.layer = closeNext->getLayer();
		}

		// compute vector from start of segment to pos
		toPos.x = pos.x - closeNodePos->x;
		toPos.y = pos.y - closeNodePos->y;

		// compute distance projection of 'toPos' onto segment
		Real alongPathDist = segmentDirNorm.x * toPos.x + segmentDirNorm.y * toPos.y;

		// we know this is the closest segment, so don't allow farther back than the start node
		if (alongPathDist < 0.0f)
			alongPathDist = 0.0f;

		// compute distance of point from this path segment
		Real toDistSqr = sqr(toPos.x) + sqr(toPos.y);
		Real offsetDistSq = toDistSqr - sqr(alongPathDist);
		Real offsetDist = (offsetDistSq <= 0.0) ? 0.0 : sqrt(offsetDistSq);

		// If we are basically on the path, return the next path node as the movement goal.
		// However, the farther off the path we get, the movement goal becomes closer to our
		// projected position on the path.  If we are very far off the path, we will move
		// directly towards the nearest point on the path, and not the next path node.
		const Real maxPathError = 3.0f * PATHFIND_CELL_SIZE_F;
		const Real maxPathErrorInv = 1.0 / maxPathError;
		Real k = offsetDist * maxPathErrorInv;
		if (k > 1.0f)
			k = 1.0f;

		Bool gotPos = false;
		CRCDEBUG_LOG(("Path::computePointOnPath() calling isLinePassable() 1"));
		if (TheAI->pathfinder()->isLinePassable( obj, locomotorSet.getValidSurfaces(), out.layer, pos, *nextNodePos,
			false, true ))
		{
			out.posOnPath = *nextNodePos;
			gotPos = true;

			Bool tryAhead = alongPathDist > segmentLength * 0.5;
			if (closeNext->getCanOptimize() == false)
			{
				tryAhead = false; // don't go past no-opt nodes.
			}
			if (closeNode->getLayer() != closeNext->getLayer())
			{
				tryAhead = false; // don't go past layers.
			}
			if (obj->getLayer()!=LAYER_GROUND) {
				tryAhead = false;
			}
			Bool veryClose = false;
			if (segmentLength-alongPathDist<1.0f) {
				tryAhead = true;
				veryClose = true;
			}
			if (tryAhead)
			{
				// try next segment middle.
				const PathNode *next = closeNext->getNextOptimized();
				if (next)
				{
					Coord3D tryPos;
					tryPos.x = (nextNodePos->x + next->getPosition()->x) * 0.5;
					tryPos.y = (nextNodePos->y + next->getPosition()->y) * 0.5;
					tryPos.z = nextNodePos->z;
					CRCDEBUG_LOG(("Path::computePointOnPath() calling isLinePassable() 2"));
					if (veryClose || TheAI->pathfinder()->isLinePassable( obj, locomotorSet.getValidSurfaces(), closeNext->getLayer(), pos, tryPos, false, true ))
					{
						gotPos = true;
						out.posOnPath = tryPos;
					}
				}
			}
		}
		else if (k > 0.5f)
		{
			Real tryDist = alongPathDist + (0.5) * (segmentLength - alongPathDist);

			// projected point is on this segment, compute it
			out.posOnPath.x = closeNodePos->x + tryDist * segmentDirNorm.x;
			out.posOnPath.y = closeNodePos->y + tryDist * segmentDirNorm.y;
			out.posOnPath.z = closeNodePos->z;

			CRCDEBUG_LOG(("Path::computePointOnPath() calling isLinePassable() 3"));
			if (TheAI->pathfinder()->isLinePassable( obj, locomotorSet.getValidSurfaces(), out.layer, pos, out.posOnPath, false, true ))
			{
				k = 0.5f;
				gotPos = true;
			}
		}

		// if we are on the path (k == 0), then alongPathDist == segmentLength
		// if we are way off the path (k == 1), then alongPathDist is unchanged, and it projection of actual pos
		alongPathDist += (1.0f - k) * (segmentLength - alongPathDist);

		if (!gotPos)
		{
			if (alongPathDist > segmentLength)
			{
				alongPathDist = segmentLength;
				out.posOnPath = *nextNodePos;
			}
			else
			{
				// projected point is on this segment, compute it
				out.posOnPath.x = closeNodePos->x + alongPathDist * segmentDirNorm.x;
				out.posOnPath.y = closeNodePos->y + alongPathDist * segmentDirNorm.y;
				out.posOnPath.z = closeNodePos->z;
				Real dx = fabs(pos.x - out.posOnPath.x);
				Real dy = fabs(pos.y - out.posOnPath.y);
				if (dx<1 && dy<1 && closeNode->getNextOptimized() && closeNode->getNextOptimized()->getNextOptimized()) {
					out.posOnPath = *closeNode->getNextOptimized()->getNextOptimized()->getPosition();
				}
			}
		}
	}

	TheAI->pathfinder()->setDebugPathPosition( &out.posOnPath );

	out.distAlongPath = totalPathLength - lengthAlongPathToPos;

	Coord3D delta;
	delta.x = out.posOnPath.x - pos.x;
	delta.y = out.posOnPath.y - pos.y;
	delta.z = 0;
	Real lenDelta = delta.length();
	if (lenDelta > out.distAlongPath && out.distAlongPath > PATHFIND_CLOSE_ENOUGH)
	{
		out.distAlongPath = lenDelta;
	}

	m_cpopIn = pos;
	m_cpopOut = out;
	m_cpopValid = true;
	CRCDEBUG_LOG(("Path::computePointOnPath() end"));

}


/**
	Given a position, computes the distance to the goal.  Returns 0 if we are past the goal.
	Returns the goal position in goalPos.  This is intended for use with flying paths, that go
	directly to the goal and don't consider obstacles.  jba.
 */
Real Path::computeFlightDistToGoal( const Coord3D *pos, Coord3D& goalPos )
{
	if (m_path == nullptr)
	{
		goalPos.x = 0.0f;
		goalPos.y = 0.0f;
		goalPos.z = 0.0f;
		return 0.0f;
	}
	const PathNode *curNode = getFirstNode();
	if (m_cpopRecentStart) {
		curNode = m_cpopRecentStart;
	} else {
		m_cpopRecentStart = curNode;
	}
	const PathNode *nextNode = curNode->getNextOptimized();
	goalPos = *curNode->getPosition();
	Real distance = 0;
	Bool useNext = true;
	while (nextNode) {

		if (useNext) {
			goalPos = *nextNode->getPosition();
		}

		Coord3D startPos = *curNode->getPosition();
		Coord3D endPos = *nextNode->getPosition();

		Coord2D posToGoalVector;
		// posToGoalVector is pos to goalPos vector.
		posToGoalVector.x = endPos.x - pos->x;
		posToGoalVector.y = endPos.y - pos->y;

		// pathVector is the startPos to goal pos vector.
		Coord2D pathVector;
		pathVector.x = endPos.x - startPos.x;
		pathVector.y = endPos.y - startPos.y;

		// Normalize pathVector
		pathVector.normalize();

		// Dot product is the posToGoal vector projected onto the path vector.
		Real dotProduct = posToGoalVector.x*pathVector.x	+ posToGoalVector.y*pathVector.y;
		if (dotProduct>=0) {
			distance += dotProduct;
			useNext = false;
		}	else if (useNext) {
			m_cpopRecentStart = nextNode;
		}
		curNode = nextNode;
		nextNode = curNode->getNextOptimized();
	}
	return distance;

}
//-----------------------------------------------------------------------------------

#ifdef RTS_HAVE_COMPACT_ROUTE
static_assert(sizeof(PathfindCellInfo) == 32, "Expected two records per cache line");
static_assert(CELL_INFOS_TO_ALLOCATE <= PathfindRouteRecord::MaxCapacity &&
	CURRENT_PATHFIND_CELL_INFO_CAPACITY <= PathfindRouteRecord::MaxCapacity,
	"Pathfind cell pool exceeds compact link capacity");
PathfindRouteRecord::ObjectIDs *PathfindCellInfo::s_objectIDs = nullptr;
#endif
PathfindCellInfo *PathfindCellInfo::s_infoArray = nullptr;
PathfindCellInfo *PathfindCellInfo::s_firstFree = nullptr;
UnsignedInt PathfindCellInfo::s_freeCount = 0;

#if RETAIL_COMPATIBLE_PATHFINDING
// TheSuperHackers @info This variable is here so the code will run down the retail compatible path till a failure mode is hit
// The pathfinding will then switch over to the corrected pathfinding code for SH clients
Bool s_useFixedPathfinding = false;
Bool s_forceCleanCells = false;

void PathfindCellInfo::forceCleanPathFindCellInfos()
{
	for (UnsignedInt i = 0; i < s_cellInfosToAllocate; i++) {
		s_infoArray[i].m_nextOpen = nullptr;
		s_infoArray[i].setPreviousOpen(nullptr);
		s_infoArray[i].m_open = FALSE;
		s_infoArray[i].m_closed = FALSE;
	}
}

void Pathfinder::forceCleanCells()
{
	UnicodeString pathfinderFailoverMessage = TheGameText->FETCH_OR_SUBSTITUTE_FORMAT("GUI:PathfindingCrashPrevented", L"A pathfinding crash was prevented at frame %u, now switching to the crash fixed pathfinding.", TheGameLogic->getFrame());
	TheInGameUI->message(pathfinderFailoverMessage);

	printf("%ls\n", pathfinderFailoverMessage.str());

	TheAudio->addAudioEvent(&TheAudio->getMiscAudio()->m_allCheerSound);

	PathfindCellInfo::forceCleanPathFindCellInfos();
	m_openList.reset();
	m_closedList.reset();

	for (int j = 0; j <= m_extent.hi.y; ++j) {
		for (int i = 0; i <= m_extent.hi.x; ++i) {
#if RETAIL_COMPATIBLE_PATHFINDING_ALLOCATION
			// TheSuperHackers @bugfix Mauller/DrGoldFish 20/01/2026 when pathfinding resources cannot be allocated to a pathfindCell,
			// The function to remove an obstacle returns early and PathfindCells remain flagged as obstacles.
			// We need to make sure to reset pathfindCells with a set m_obstacleID and no m_info.
			// The use of PathfindCellInfo data for obstacle handling also exausted them resulting in pathfinding lockups.
			if (m_map[i][j].isObstructionInvalid()) {
				m_map[i][j].clearObstruction();
			}
#endif
			if (m_map[i][j].hasInfo()) {
				m_map[i][j].releaseInfo();
			}
		}
	}
}
#endif

/**
 * Allocates a pool of pathfind cell infos.
 */
void PathfindCellInfo::allocateCellInfos()
{
	const UnsignedInt desiredCapacity = GetPathfindCellInfoCapacity();
	PathfindCellInfo *oldInfoArray = s_infoArray;
	const UnsignedInt oldCapacity = s_cellInfosToAllocate;
	if (oldInfoArray != nullptr) {
		if (s_freeCount != oldCapacity) {
			DEBUG_CRASH(("Cannot replace pathfind cell pool while records are in use."));
			return;
		}
	}

	// Prepare the replacement before releasing the current pool.  The title
	// allocator reports OOM by throwing; preserve an existing pool when a
	// resize cannot be completed, while retaining the original startup failure
	// behavior if the first pool itself cannot be created.
	PathfindCellInfo *newInfoArray = nullptr;
#ifdef RTS_HAVE_COMPACT_ROUTE
	if (!desiredCapacity || desiredCapacity > PathfindRouteRecord::MaxCapacity) {
		DEBUG_CRASH(("Invalid compact pathfind cell pool capacity."));
		return;
	}
	ObjectIDs *newObjectIDs = nullptr;
#endif
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
	unsigned char *newOwner = nullptr;
	if (desiredCapacity == PATHFIND_CELL_INFO_CURRENT_CAPACITY && pathfindLanes().local) {
		newInfoArray = PathfindRecordStorage<PathfindCellInfo>::tryAligned(desiredCapacity, newOwner,
			[](unsigned bytes) { return MSGNEW("PathfindCellInfo") unsigned char[bytes]; });
	}
#endif
	try {
		if (!newInfoArray)
			newInfoArray = MSGNEW("PathfindCellInfo") PathfindCellInfo[desiredCapacity];
#ifdef RTS_HAVE_COMPACT_ROUTE
		if (!newInfoArray)
			throw std::bad_alloc();
		newObjectIDs = MSGNEW("PathfindCellInfoIDs") ObjectIDs[desiredCapacity];
		if (!newObjectIDs)
			throw std::bad_alloc();
		initializeFreeRecords(newInfoArray, desiredCapacity);
#else
		newInfoArray[desiredCapacity-1].m_pathParent = nullptr;
		newInfoArray[desiredCapacity-1].m_isFree = true;
		for (UnsignedInt i=0; i<desiredCapacity-1; i++) {
			newInfoArray[i].m_pathParent = &newInfoArray[i+1];
			newInfoArray[i].m_isFree = true;
		}
#endif
	} catch (...) {
#ifdef RTS_HAVE_COMPACT_ROUTE
		delete[] newObjectIDs;
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
		PathfindRecordStorage<PathfindCellInfo>::release(newInfoArray, newOwner);
#else
		delete[] newInfoArray;
#endif
#endif
		if (oldInfoArray != nullptr) {
			DEBUG_LOG(("Unable to resize pathfind cell pool; retaining the existing pool."));
			return;
		}
		throw;
	}

#ifdef RTS_HAVE_COMPACT_ROUTE
	ObjectIDs *oldObjectIDs = s_objectIDs;
	s_objectIDs = newObjectIDs;
#endif
	s_infoArray = newInfoArray;
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
	unsigned char *oldOwner = s_pathfindRecordOwner;
	s_pathfindRecordOwner = newOwner;
	s_frontierOrder.reset(desiredCapacity == PATHFIND_CELL_INFO_CURRENT_CAPACITY && pathfindLanes().routeStack);
#endif
	s_firstFree = newInfoArray;
	s_cellInfosToAllocate = desiredCapacity;
	s_freeCount = desiredCapacity;
#ifdef RTS_HAVE_COMPACT_ROUTE
	delete[] oldObjectIDs;
#endif
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
	PathfindRecordStorage<PathfindCellInfo>::release(oldInfoArray, oldOwner);
#else
	delete[] oldInfoArray;
#endif
#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
	s_pathfindCellInfoInUse = 0;
	s_pathfindCellInfoHighWater = 0;
	s_pathfindCellInfoAllocationFailureCount = 0;
#endif
}

/**
 * Releases a pool of pathfind cell infos.
 */
void PathfindCellInfo::releaseCellInfos()
{
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
	s_frontierOrder.reset();
#endif
	if (s_infoArray==nullptr) {
		DEBUG_ASSERTCRASH(s_freeCount == 0,
			("Missing pathfind cell pool has a nonzero free count."));
		s_freeCount = 0;
		return; // haven't allocated any yet.
	}
	UnsignedInt count=0;
	while (s_firstFree && count < s_cellInfosToAllocate) {
		count++;
		DEBUG_ASSERTCRASH(s_firstFree->m_isFree, ("Should be freed."));
		s_firstFree = s_firstFree->pathParent();
	}
	DEBUG_ASSERTCRASH(s_firstFree == nullptr &&
		count == s_cellInfosToAllocate && s_freeCount == s_cellInfosToAllocate,
		("Error - Allocated cellinfos or corrupt free count."));
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
	PathfindRecordStorage<PathfindCellInfo>::release(s_infoArray, s_pathfindRecordOwner);
	s_pathfindRecordOwner = nullptr;
#else
	delete[] s_infoArray;
#endif
#ifdef RTS_HAVE_COMPACT_ROUTE
	delete[] s_objectIDs;
	s_objectIDs = nullptr;
#endif
	s_infoArray = nullptr;
	s_firstFree = nullptr;
	s_freeCount = 0;
#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
	s_pathfindCellInfoInUse = 0;
#endif
}

UnsignedInt PathfindCellInfo::countFreeCellInfos()
{
	DEBUG_ASSERTCRASH(rts::IsBoundedFreeCountValid(s_cellInfosToAllocate,
		s_freeCount), ("Pathfind cell free count exceeds pool capacity."));
	return rts::IsBoundedFreeCountValid(s_cellInfosToAllocate, s_freeCount) ?
		s_freeCount : 0;
}

// Take the live free head with the same validation and accounting for
// every claim. Its old parent is the free link. Only after consuming it
// may the caller replace the record, before publishing it to any observer.
inline PathfindCellInfo *PathfindCellInfo::takeFreeCellInfo()
{
	PathfindCellInfo *info = s_firstFree;
	if (s_firstFree) {
		DEBUG_ASSERTCRASH(s_firstFree->m_isFree, ("Should be freed."));
		if (!rts::TryConsumeBoundedFreeCount(s_cellInfosToAllocate,
			s_freeCount))
		{
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
			s_frontierOrder.invalidate();
#endif
			DEBUG_CRASH(("Pathfind cell free count underflow or corruption."));
			return nullptr;
		}
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
		if (s_frontierOrder.reading) {
			const unsigned ordinal = s_frontierOrder.ahead(s_freeCount);
			if (ordinal && ordinal <= s_cellInfosToAllocate) {
				const char *future = reinterpret_cast<const char *>(s_infoArray + (ordinal - 1));
				_mm_prefetch(future, _MM_HINT_T0);
				_mm_prefetch(future + sizeof(*info) - 1, _MM_HINT_T0);
				if (s_frontierOrder.counts) ++s_frontierOrder.counts->frontierPrefetch;
			}
		}
		if (!s_frontierOrder.advance(s_freeCount, s_infoArray, s_firstFree))
#endif
		{
			s_firstFree = info->pathParent();
		}
#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
		++s_pathfindCellInfoInUse;
		if (s_pathfindCellInfoInUse > s_pathfindCellInfoHighWater)
			s_pathfindCellInfoHighWater = s_pathfindCellInfoInUse;
#endif
	} else
	{
		DEBUG_ASSERTCRASH(s_freeCount == 0,
			("Empty pathfind free list has a nonzero free count."));
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
		if (s_freeCount) s_frontierOrder.invalidate();
		if (auto *stats = pathfindLanes().counters())
			++stats->poolMisses;
#endif
#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
		++s_pathfindCellInfoAllocationFailureCount;
		if (s_pathfindCellInfoAllocationFailureCount == 1 ||
			(s_pathfindCellInfoAllocationFailureCount & 1023) == 0)
		{
			DEBUG_LOG(("PATHFIND_CELL_INFO_EXHAUSTED failures %u in_use %u",
				s_pathfindCellInfoAllocationFailureCount,
				s_pathfindCellInfoInUse));
		}
#endif
	}
	return info;
}

inline PathfindCellInfo *PathfindCellInfo::claimCellInfo(PathfindCell *cell, const ICoord2D &pos)
{
	PathfindCellInfo *info = takeFreeCellInfo();
	if (info) {
		info->m_isFree = false;  // Just allocated it.
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR)
		info->m_routeStep = 0;
#endif
		info->m_cell = cell;
		info->m_pos = pos;

#ifdef RTS_HAVE_COMPACT_ROUTE
		info->resetObjectIDs();
#else
		info->m_obstacleID = INVALID_ID;
		info->m_goalUnitID = INVALID_ID;
		info->m_posUnitID = INVALID_ID;
		info->m_goalAircraftID = INVALID_ID;
#endif
		info->m_obstacleIsFence = false;
		info->m_obstacleIsTransparent = false;
		info->m_blockedByAlly = false;
	}
	return info;
}

PathfindCellInfo *PathfindCellInfo::getACellInfo(PathfindCell *cell,const ICoord2D &pos)
{
	PathfindCellInfo *info = claimCellInfo(cell, pos);
	if (info) {
		info->m_nextOpen = nullptr;
		info->setPreviousOpen(nullptr);
		info->setPathParent(nullptr);
		info->m_costSoFar = 0;
		info->m_totalCost = 0;
		info->m_open = 0;
		info->m_closed = 0;
	}
	return info;
}

/**
 * Returns a pathfindcellinfo.
 */
void PathfindCellInfo::releaseACellInfo(PathfindCellInfo *theInfo)
{
	if (theInfo == nullptr || theInfo->m_isFree)
	{
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
		s_frontierOrder.invalidate();
#endif
		DEBUG_CRASH(("Attempted to release an invalid or already-free pathfind cell info."));
		return;
	}
	if (!rts::TryRestoreBoundedFreeCount(s_cellInfosToAllocate, s_freeCount))
	{
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
		s_frontierOrder.invalidate();
#endif
		DEBUG_CRASH(("Pathfind cell free count overflow or corruption."));
		return;
	}
	//@ todo -fix this assert on usa04.  jba.
	//DEBUG_ASSERTCRASH(theInfo->m_obstacleID==0, ("Shouldn't be obstacle."));
	theInfo->setPathParent(s_firstFree);
	s_firstFree = theInfo;
	s_firstFree->m_isFree = true;
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
	if (s_frontierOrder.recording)
		s_frontierOrder.remember(s_freeCount, static_cast<unsigned>(theInfo - s_infoArray));
#endif
#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
	if (s_pathfindCellInfoInUse > 0)
		--s_pathfindCellInfoInUse;
#endif
}

//-----------------------------------------------------------------------------------

Bool PathfindCellList::canReverseSort(PathfindCell& currentCell) const
{
	if (m_head && m_tail)
		return currentCell.getTotalCost() >= m_tail->getTotalCost() ||
			m_head->getTotalCostDifference(currentCell) > m_tail->getTotalCostDifference(currentCell);

	return false;
}

//-----------------------------------------------------------------------------------

/**
 * Constructor
 */
PathfindCell::PathfindCell() :m_info(nullptr)
{
	reset();
}

/**
 * Destructor
 */
PathfindCell::~PathfindCell()
{
	if (m_info) PathfindCellInfo::releaseACellInfo(m_info);
	m_info = nullptr;
	static Bool warn = true;
	if (warn) {
		warn = false;
		DEBUG_LOG( ("PathfindCell::~PathfindCell m_info Allocated."));
	}
}

/**
 * Reset the cell to default values
 */
void PathfindCell::reset()
{
	m_type = PathfindCell::CELL_CLEAR;
	m_flags = PathfindCell::NO_UNITS;
	m_zone = 0;
	m_aircraftGoal = false;
	m_pinched = false;
	if (m_info) {
		m_info->editObjectIDs().m_obstacleID = INVALID_ID;
		PathfindCellInfo::releaseACellInfo(m_info);
		m_info = nullptr;
	}
	m_obstacleID = INVALID_ID;
	m_blockedByAlly = false;
	m_obstacleIsFence = false;
	m_obstacleIsTransparent = false;

	m_connectsToLayer = LAYER_INVALID;
	m_layer = LAYER_GROUND;

}

/**
 * Reset the pathfinding values in the cell.
 */
Bool PathfindCell::startPathfind( PathfindCell *goalCell  )
{
	DEBUG_ASSERTCRASH(m_info, ("Has to have info."));
	m_info->m_nextOpen = nullptr;
	m_info->setPreviousOpen(nullptr);
	m_info->setPathParent(nullptr);
	m_info->m_costSoFar = 0;		// start node, no cost to get here
	m_info->m_totalCost = 0;
	if (goalCell) {
		m_info->m_totalCost = costToGoal( goalCell );
	}
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		m_info->m_open = TRUE;
	} else
#endif
	{
		m_info->m_open = FALSE;
	}
	m_info->m_closed = FALSE;
	return true;
}

/**
 * Set the blocked by ally flag on the pathfind cell info.
 */
inline Bool PathfindCell::isBlockedByAlly() const
{
#if RETAIL_COMPATIBLE_PATHFINDING_ALLOCATION
	if (s_useFixedPathfinding) {
		return m_blockedByAlly;
	}

	return m_info->m_blockedByAlly;
#else
	return m_blockedByAlly;
#endif
}

inline void PathfindCell::setBlockedByAlly(Bool blocked)
{
#if RETAIL_COMPATIBLE_PATHFINDING_ALLOCATION
	if (s_useFixedPathfinding) {
		m_blockedByAlly = (blocked != 0);
		return;
	}

	m_info->m_blockedByAlly = (blocked != 0);
#else
	m_blockedByAlly = (blocked != 0);
#endif
}

/**
 * Determine absolute total path cost difference between two cells.
 * Returns UINT_MAX if used with an uninitialised cell, so will be sorted as maximally dissimilar.
 */
inline UnsignedInt PathfindCell::getTotalCostDifference(PathfindCell& other) const
{
	if (m_info && other.m_info)
		return abs((Int)m_info->m_totalCost - (Int)other.m_info->m_totalCost);

	return UINT_MAX;
}

/**
 * Set the parent pointer.
 */
void PathfindCell::setParentCell( PathfindCell* parent  )
{
	DEBUG_ASSERTCRASH(m_info, ("Has to have info."));
	m_info->setPathParent(parent->m_info);
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR)
	m_info->m_routeStep = 0;
#endif
	Int dx = m_info->m_pos.x - parent->m_info->m_pos.x;
	Int dy = m_info->m_pos.y - parent->m_info->m_pos.y;
	if (dx<-1 || dx>1 || dy<-1 || dy>1) {
		DEBUG_CRASH(("Invalid parent index."));
	}
}

/**
 * Set the parent pointer.
 */
void PathfindCell::setParentCellHierarchical( PathfindCell* parent  )
{
	DEBUG_ASSERTCRASH(m_info, ("Has to have info."));
	m_info->setPathParent(parent->m_info);
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR)
	m_info->m_routeStep = 0;
#endif
}

/**
 * Reset the parent cell.
 */
void PathfindCell::clearParentCell(  )
{
	DEBUG_ASSERTCRASH(m_info, ("Has to have info."));
	m_info->setPathParent(nullptr);
}


/**
 * Allocates an info record for a cell.
 */
Bool PathfindCell::allocateInfo( const ICoord2D &pos )
{
	if (!m_info) {
		m_info = PathfindCellInfo::getACellInfo(this, pos);
		return (m_info != nullptr);
	}
	return true;
}

/**
 * Releases an info record for a cell.
 */
void PathfindCell::releaseInfo()
{
	// TheSuperHackers @bugfix Mauller/SkyAero 05/06/2025 Parent cell links need clearing to prevent dangling pointers on starting points that can link them to an invalid parent cell.
	// Parent cells are only cleared within Pathfinder::prependCells, so cells that do not make it onto the final path do not get their parent cell cleared.
	// Cells with a special flags also do not get their PathfindCellInfo cleared and therefore can leave a parent cell set on a starting cell.
#if RETAIL_COMPATIBLE_PATHFINDING
	if (s_useFixedPathfinding)
#endif
	{
		if (m_info) {
			m_info->setPathParent(nullptr);
		}
	}

	if (m_type == PathfindCell::CELL_OBSTACLE || m_flags != NO_UNITS || m_aircraftGoal) {
		return;
	}

	if (!m_info) {
		return;
	}

	DEBUG_ASSERTCRASH(m_info->previousOpen()==nullptr && m_info->m_nextOpen==nullptr, ("Shouldn't be linked."));
	DEBUG_ASSERTCRASH(m_info->m_open==0 && m_info->m_closed==0, ("Shouldn't be linked."));
	DEBUG_ASSERTCRASH(m_info->objectIDs().m_goalUnitID==INVALID_ID && m_info->objectIDs().m_posUnitID==INVALID_ID, ("Shouldn't be occupied."));
	DEBUG_ASSERTCRASH(m_info->objectIDs().m_goalAircraftID==INVALID_ID , ("Shouldn't be occupied by aircraft."));
	if (m_info->previousOpen() || m_info->m_nextOpen || m_info->m_open || m_info->m_closed) {
		// Bad release.  Skip for now, better leak than crash.  jba.
		return;
	}

	PathfindCellInfo::releaseACellInfo(m_info);
	m_info = nullptr;

}

/**
 * Sets the goal unit into the info record for a cell.
 */
void PathfindCell::setGoalUnit(ObjectID unitID, const ICoord2D &pos )
{
	if (unitID==INVALID_ID) {
		// removing goal.
		if (m_info) {
			m_info->editObjectIDs().m_goalUnitID = INVALID_ID;
			if (m_info->objectIDs().m_posUnitID == INVALID_ID) {
				// No units here.
				DEBUG_ASSERTCRASH(m_flags==UNIT_GOAL, ("Bad flags."));
				m_flags = NO_UNITS;
				releaseInfo();
			} else{
				m_flags = UNIT_PRESENT_MOVING;
			}
		}	else {
			DEBUG_ASSERTCRASH(m_flags == NO_UNITS, ("Bad flags."));
		}
	} else {
		// adding goal.
		if (!m_info) {
			DEBUG_ASSERTCRASH(m_flags == NO_UNITS, ("Bad flags."));
			allocateInfo(pos);
		}
		if (!m_info) {
			DEBUG_CRASH(("Ran out of pathfind cells - fatal error!!!!! jba."));
			return;
		}
		m_info->editObjectIDs().m_goalUnitID = unitID;
		if (unitID==m_info->objectIDs().m_posUnitID) {
			m_flags = UNIT_PRESENT_FIXED;
		} else if (m_info->objectIDs().m_posUnitID==INVALID_ID) {
			m_flags = UNIT_GOAL;
		}	else {
			m_flags = UNIT_GOAL_OTHER_MOVING;
		}
	}
}


/**
 * Sets the goal aircraft into the info record for a cell.
 */
void PathfindCell::setGoalAircraft(ObjectID unitID, const ICoord2D &pos )
{
	if (unitID==INVALID_ID) {
		// removing goal.
		if (m_info) {
			m_info->editObjectIDs().m_goalAircraftID = INVALID_ID;
			m_aircraftGoal = false;
			releaseInfo();
		}	else {
			DEBUG_ASSERTCRASH(m_aircraftGoal==false, ("Bad flags."));
		}
	} else {
		// adding goal.
		if (!m_info) {
			DEBUG_ASSERTCRASH(m_aircraftGoal==false, ("Bad flags."));
			allocateInfo(pos);
		}
		if (!m_info) {
			DEBUG_CRASH(("Ran out of pathfind cells - fatal error!!!!! jba."));
			return;
		}
		m_info->editObjectIDs().m_goalAircraftID = unitID;
		m_aircraftGoal = true;
	}
}


/**
 * Sets the position unit into the info record for a cell.
 */
void PathfindCell::setPosUnit(ObjectID unitID, const ICoord2D &pos )
{
	if (unitID==INVALID_ID) {
		// removing position.
		if (m_info) {
			m_info->editObjectIDs().m_posUnitID = INVALID_ID;
			if (m_info->objectIDs().m_goalUnitID == INVALID_ID) {
				// No units here.
				DEBUG_ASSERTCRASH(m_flags==UNIT_PRESENT_MOVING, ("Bad flags."));
				m_flags = NO_UNITS;
				releaseInfo();
			}	else {
				m_flags = UNIT_GOAL;
			}
		}	else {
			DEBUG_ASSERTCRASH(m_flags == NO_UNITS, ("Bad flags."));
		}
	} else {
		// adding goal.
		if (!m_info) {
			DEBUG_ASSERTCRASH(m_flags == NO_UNITS, ("Bad flags."));
			allocateInfo(pos);
		}
		if (!m_info) {
			DEBUG_CRASH(("Ran out of pathfind cells - fatal error!!!!! jba."));
			return;
		}
		if (m_info->objectIDs().m_goalUnitID!=INVALID_ID && (m_info->objectIDs().m_goalUnitID==m_info->objectIDs().m_posUnitID)) {
			// A unit is already occupying this cell.
			return;
		}
		m_info->editObjectIDs().m_posUnitID = unitID;
		if (unitID==m_info->objectIDs().m_goalUnitID) {
			m_flags = UNIT_PRESENT_FIXED;
		} else if (m_info->objectIDs().m_goalUnitID==INVALID_ID) {
			m_flags = UNIT_PRESENT_MOVING;
		}	else {
			m_flags = UNIT_GOAL_OTHER_MOVING;
		}
	}
}


/**
 * Return the relevant obstacle ID.
 */
inline ObjectID PathfindCell::getObstacleID() const
{
#if RETAIL_COMPATIBLE_PATHFINDING_ALLOCATION
	if (s_useFixedPathfinding) {
		return m_obstacleID;
	}

	return m_info ? m_info->objectIDs().m_obstacleID : INVALID_ID;
#else
	return m_obstacleID;
#endif
}


/**
 * Flag this cell as an obstacle, from the given one.
 * Return true if cell was flagged.
 */
Bool PathfindCell::setTypeAsObstacle( Object *obstacle, Bool isFence, const ICoord2D &pos )
{
	if (m_type!=PathfindCell::CELL_CLEAR && m_type != PathfindCell::CELL_IMPASSABLE) {
		return false;
	}

	Bool isRubble = false;
	if (obstacle->getBodyModule() && obstacle->getBodyModule()->getDamageState() == BODY_RUBBLE)
	{
		isRubble = true;
	}

	if (isRubble) {
		m_type = PathfindCell::CELL_RUBBLE;
		m_obstacleID = INVALID_ID;
		m_obstacleIsFence = false;
		m_obstacleIsTransparent = false;
#if RETAIL_COMPATIBLE_PATHFINDING_ALLOCATION
		if (s_useFixedPathfinding) {
			return true;
		}

		if (m_info) {
			m_info->editObjectIDs().m_obstacleID = INVALID_ID;
			releaseInfo();
		}
#endif
		return true;
	}

	m_type = PathfindCell::CELL_OBSTACLE;
	m_obstacleID = obstacle->getID();
	m_obstacleIsFence = isFence;
	m_obstacleIsTransparent = obstacle->isKindOf(KINDOF_CAN_SEE_THROUGH_STRUCTURE);
#if RETAIL_COMPATIBLE_PATHFINDING_ALLOCATION
	// TheSuperHackers @info In retail mode we need to track orphaned cells set as obstacles so we can cleanup and failover properly
	// So we always make sure to set and clear the local obstacle data on the PathfindCell regardless of retail compat or not
	if (s_useFixedPathfinding) {
		return true;
	}

	if (!m_info) {
		m_info = PathfindCellInfo::getACellInfo(this, pos);
		if (!m_info) {
			DEBUG_CRASH(("Not enough PathFindCellInfos in pool."));
			return false;
		}
	}
	m_info->editObjectIDs().m_obstacleID = obstacle->getID();
	m_info->m_obstacleIsFence = isFence;
	m_info->m_obstacleIsTransparent = obstacle->isKindOf(KINDOF_CAN_SEE_THROUGH_STRUCTURE);
#endif
	return true;
}

/**
 * Flag this cell as given type.
 */
void PathfindCell::setType( CellType type )
{
#if RETAIL_COMPATIBLE_PATHFINDING_ALLOCATION
	if (s_useFixedPathfinding) {
		if (m_obstacleID != INVALID_ID) {
			DEBUG_ASSERTCRASH(type == PathfindCell::CELL_OBSTACLE, ("Wrong type."));
			m_type = PathfindCell::CELL_OBSTACLE;
			return;
		}
	}

	if (m_info && (m_info->objectIDs().m_obstacleID != INVALID_ID)) {
		DEBUG_ASSERTCRASH(type==PathfindCell::CELL_OBSTACLE, ("Wrong type."));
		m_type = PathfindCell::CELL_OBSTACLE;
		return;
	}
#else
	if (m_obstacleID != INVALID_ID) {
		DEBUG_ASSERTCRASH(type == PathfindCell::CELL_OBSTACLE, ("Wrong type."));
		m_type = PathfindCell::CELL_OBSTACLE;
		return;
	}
#endif
	m_type = type;
}

/**
 * Unflag this cell as an obstacle, from the given one.
 * Return true if this cell was previously flagged as an obstacle by this object.
 */
Bool PathfindCell::removeObstacle( Object *obstacle )
{
	if (m_type == PathfindCell::CELL_RUBBLE) {
		m_type = PathfindCell::CELL_CLEAR;
	}
#if RETAIL_COMPATIBLE_PATHFINDING_ALLOCATION
	if (s_useFixedPathfinding) {
		if (m_obstacleID != obstacle->getID()) return false;
		m_type = PathfindCell::CELL_CLEAR;
		m_obstacleID = INVALID_ID;
		m_obstacleIsFence = false;
		m_obstacleIsTransparent = false;
		return true;
	}

	if (!m_info) return false;
	if (m_info->objectIDs().m_obstacleID != obstacle->getID()) return false;
	m_type = PathfindCell::CELL_CLEAR;
	m_info->editObjectIDs().m_obstacleID = INVALID_ID;
	releaseInfo();

#else
	if (m_obstacleID != obstacle->getID()) return false;
	m_type = PathfindCell::CELL_CLEAR;
#endif
	m_obstacleID = INVALID_ID;
	m_obstacleIsFence = false;
	m_obstacleIsTransparent = false;
	return true;
}

#if RETAIL_COMPATIBLE_PATHFINDING
// Retail compatible insertion sort
void PathfindCell::forwardInsertionSortRetailCompatible(PathfindCellList& list)
{
	DEBUG_ASSERTCRASH(m_info, ("Has to have info."));
	DEBUG_ASSERTCRASH(m_info->m_closed == FALSE && m_info->m_open == FALSE, ("Serious error - Invalid flags. jba"));

	// mark the newCell as being on the open list
	m_info->m_open = true;
	m_info->m_closed = false;

	if (list.m_head == nullptr)
	{
		list.m_head = this;
		m_info->setPreviousOpen(nullptr);
		m_info->m_nextOpen = nullptr;
		return;
	}

	// insertion sort
	PathfindCell* currentCell = list.m_head;
	PathfindCell* previousCell = nullptr;
	UnsignedInt cellCount = 0;
	while (currentCell && cellCount < PATHFIND_CELLS_PER_FRAME && currentCell->m_info->m_totalCost <= m_info->m_totalCost)
	{
		// Prevent a retail crash where a pathfindCell has an m_info with a dangling nextOpen pointer
		if (currentCell->m_info->m_nextOpen &&
			(!currentCell->m_info->m_nextOpen->m_cell ||
			 !currentCell->m_info->m_nextOpen->m_cell->m_info))
		{
			currentCell->m_info->m_nextOpen->m_cell = nullptr;
			currentCell->m_info->m_nextOpen = nullptr;
		}

		cellCount++;
		previousCell = currentCell;
		currentCell = currentCell->getNextOpen();
	}

	if (currentCell)
	{
		// insert just before "currentCell"
		if (currentCell->m_info->previousOpen())
			currentCell->m_info->previousOpen()->m_nextOpen = this->m_info;
		else
			list.m_head = this;

		m_info->setPreviousOpen(currentCell->m_info->previousOpen());
		currentCell->m_info->setPreviousOpen(this->m_info);

		m_info->m_nextOpen = currentCell->m_info;

	}
	else
	{
		// append after "previousCell" - we are at the end of the list
		previousCell->m_info->m_nextOpen = this->m_info;
		m_info->setPreviousOpen(previousCell->m_info);
		m_info->m_nextOpen = nullptr;
	}
}
#endif

// Forward insertion sort, returns early if the list is being initialized or we are prepending the list
void PathfindCell::forwardInsertionSort(PathfindCellList& list, PathfindCell *after)
{
	DEBUG_ASSERTCRASH(m_info, ("Has to have info."));
	DEBUG_ASSERTCRASH(m_info->m_closed == FALSE && m_info->m_open == FALSE, ("Serious error - Invalid flags. jba"));

	// mark the new cell as being on the open list
	m_info->m_open = true;
	m_info->m_closed = false;

	if (list.m_head == nullptr) {
		m_info->setPreviousOpen(nullptr);
		m_info->m_nextOpen = nullptr;
		list.m_head = this;
		list.m_tail = this;
		return;
	}

	// If the node needs inserting before the current list head
	if (m_info->m_totalCost < list.m_head->m_info->m_totalCost) {
		m_info->setPreviousOpen(nullptr);
		list.m_head->m_info->setPreviousOpen(this->m_info);
		m_info->m_nextOpen = list.m_head->m_info;
		list.m_head = this;
		return;
	}

	// Traverse the list to find correct position
	PathfindCell* current = after ? after : list.m_head;
	while (current->m_info->m_nextOpen && current->m_info->m_nextOpen->m_totalCost <= m_info->m_totalCost) {
		current = current->getNextOpen();
	}

	// Insert the new node in the correct position
	m_info->m_nextOpen = current->m_info->m_nextOpen;
	if (current->m_info->m_nextOpen != nullptr) {
		current->m_info->m_nextOpen->setPreviousOpen(this->m_info);
	}
	else {
		list.m_tail = this;
	}

	current->m_info->m_nextOpen = this->m_info;
	m_info->setPreviousOpen(current->m_info);
}

// Reverse insertion sort, returns early if the list is being initialized or we are appending the list
void PathfindCell::reverseInsertionSort(PathfindCellList& list)
{
	DEBUG_ASSERTCRASH(m_info, ("Has to have info."));
	DEBUG_ASSERTCRASH(m_info->m_closed == FALSE && m_info->m_open == FALSE, ("Serious error - Invalid flags. jba"));

	// mark the new cell as being on the open list
	m_info->m_open = true;
	m_info->m_closed = false;

	if (list.m_tail == nullptr) {
		m_info->setPreviousOpen(nullptr);
		m_info->m_nextOpen = nullptr;
		list.m_tail = this;
		list.m_head = this;
		return;
	}

	// If the node needs inserting after the current list tail
	if (m_info->m_totalCost >= list.m_tail->m_info->m_totalCost) {
		m_info->setPreviousOpen(list.m_tail->m_info);
		list.m_tail->m_info->m_nextOpen = this->m_info;
		m_info->m_nextOpen = nullptr;
		list.m_tail = this;
		return;
	}

	// Traverse the list to find correct position
	PathfindCell* current = list.m_tail;
	while (current->m_info->previousOpen() && current->m_info->previousOpen()->m_totalCost > m_info->m_totalCost) {
		current = current->getPrevOpen();
	}

	// Insert the new node in the correct position
	m_info->setPreviousOpen(current->m_info->previousOpen());
	if (current->m_info->previousOpen() != nullptr) {
		current->m_info->previousOpen()->m_nextOpen = this->m_info;
	}
	else {
		list.m_head = this;
	}

	current->m_info->setPreviousOpen(this->m_info);
	m_info->m_nextOpen = current->m_info;
}

#ifdef RTS_HAVE_PATH_BUCKETS
bool PathfindCell::beginOpenBuckets(PathfindCellList &list)
{
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding || s_forceCleanCells)
		return false;
#endif
	PathfindOpenDirectory &directory = list.m_directory;
	if (!list.m_head || !list.m_tail || !directory.enabled() || directory.m_buckets)
		return false;

	// Validate the complete fixed ordering and back-links before changing
	// any of them. A repeated node cannot have both required predecessors.
	PathfindCellInfo *first = list.m_head->m_info;
	if (!first || first->m_cell != list.m_head)
		return false;
	PathfindCellInfo *previous = nullptr;
	for (PathfindCellInfo *info = first; info; info = info->m_nextOpen) {
		if (info->previousOpen() != previous || !info->m_cell || info->m_cell->m_info != info ||
			!info->m_open || info->m_closed || info->m_isFree ||
			(previous && previous->m_totalCost > info->m_totalCost))
			return false;
		previous = info;
	}
	if (previous->m_cell != list.m_tail || !directory.activateBuckets())
		return false;

	// Split only between unequal keys. The ordinary search loop sees the
	// same live head. No callbacks or allocations during this conversion.
	for (PathfindCellInfo *info = first; info; ) {
		PathfindCellInfo *next = info->m_nextOpen;
		const unsigned key = info->m_totalCost;
		info->m_openBucketCost = key;
		PathfindOpenDirectory::Bucket &bucket = directory.m_buckets[key];
		if (!bucket.first) {
			directory.occupy(key);
			bucket.first = info;
			info->setPreviousOpen(nullptr);
		}
		if (!next || next->m_totalCost != key) {
			bucket.last = info;
			info->m_nextOpen = nullptr;
		}
		info = next;
	}
	list.m_tail = nullptr; // Tail and directory predecessors are restored on exit.
	return true;
}

void PathfindCell::finishOpenBuckets(PathfindCellList &list)
{
	PathfindOpenDirectory &directory = list.m_directory;
	if (!directory.m_buckets)
		return;

	// Stitch populated buckets in descending order using the live masks.
	// Restore the directory as well as links before any whole-list observer.
	PathfindCellInfo *next = nullptr;
	unsigned key = directory.findKey(PathfindOpenDirectory::noKey - 1);
	while (key != PathfindOpenDirectory::noKey) {
		PathfindOpenDirectory::Bucket &bucket = directory.m_buckets[key];
		directory.m_index->last[key] = bucket.last->m_cell;
		bucket.last->m_nextOpen = next;
		if (next)
			next->setPreviousOpen(bucket.last);
		else
			list.m_tail = bucket.last->m_cell;
		next = bucket.first;
		bucket.first = bucket.last = nullptr;
		key = key ? directory.findKey(key - 1) : PathfindOpenDirectory::noKey;
	}
	if (list.m_streamKey != PathfindCellList::StreamOff) {
		list.m_head = next ? next->m_cell : nullptr;
		list.m_streamKey = PathfindCellList::StreamOff;
	}
	directory.m_buckets = nullptr;
}
#endif

/// put self on "open" list in ascending cost order, return new list
void PathfindCell::putOnSortedOpenList(PathfindCellList &list)
{
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		forwardInsertionSortRetailCompatible(list);
		return;
	}
#endif

	DEBUG_ASSERTCRASH(m_info, ("Has to have info."));
#ifdef RTS_HAVE_PATH_BUCKETS
	if (list.m_directory.m_buckets) {
		if (list.appendBucket(m_info) && (!list.m_head || m_info->m_totalCost < list.m_head->m_info->m_openBucketCost))
			list.m_head = this;
		return;
	}
#endif
	if (!list.m_head)
		list.m_directory.begin();

	// The directory covers this entire fixed list, including layer changes,
	// rays, and searches without a ground-line cache. Keep the original
	// endpoint shortcuts and require a live upper-bound gap before jumping.
	const UnsignedShort cost = m_info->m_totalCost;
	PathfindCell *after = nullptr;
	if (list.m_tail && cost < list.m_tail->getTotalCost() && cost >= list.m_head->getTotalCost()) {
		PathfindCell *candidate = list.m_directory.predecessor(cost);
		PathfindCellInfo *info = candidate ? candidate->m_info : nullptr;
		if (candidate != this && info && info->m_cell == candidate && info->m_open && !info->m_closed &&
			info->m_totalCost <= cost && info->m_nextOpen && info->m_nextOpen->m_totalCost > cost)
			after = candidate;
	}
	if (!after && list.canReverseSort(*this))
		reverseInsertionSort(list);
	else
		forwardInsertionSort(list, after);
	list.m_directory.record(cost, this);
}

#if defined(RTS_TEST_PATH_BUCKETS) || (defined(_M_X64) && RTS_ZEROHOUR)
void PathfindCellList::retireCloseJournal(bool drained) const
{
	DEBUG_ASSERTCRASH(m_journalLive >= 0 && m_journalLive <= m_hintCount, ("Invalid close journal."));
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR)
	if (auto *stats = pathfindLanes().counters()) {
		stats->journalCloses += m_hintCount;
		stats->journalReopens += m_hintCount - m_journalLive;
		if (drained) {
			stats->journalDrains += m_journalLive;
			stats->frontierDrains += m_journalLive;
		} else {
			stats->journalMaterialized += m_journalLive;
		}
	}
#endif
	if (!drained && m_journalLive) {
		// Newest first. A reopened entry is either no longer closed or
		// has a later close already linked here (first or non-null prev).
		// There is no release or reuse of live records between pops.
		PathfindCellInfo *first = nullptr, *last = nullptr;
		int linked = 0;
		for (int i = m_hintCount; i > 0 && linked < m_journalLive; ) {
			const CloseHint &h = journalEntry(--i);
			PathfindCellInfo *info = h.info;
			if (h.cell->m_info != info || !info->m_closed || info == first || info->previousOpen())
				continue;
			info->setPreviousOpen(last);
			if (last)
				last->m_nextOpen = info;
			else
				first = info;
			last = info;
			++linked;
		}
		DEBUG_ASSERTCRASH(linked == m_journalLive, ("Missing close journal entry."));
		if (last) {
			last->m_nextOpen = m_head ? m_head->m_info : nullptr;
			if (last->m_nextOpen)
				last->m_nextOpen->setPreviousOpen(last);
			m_head = first->m_cell;
		}
	}
	m_journalLive = -1;
}
#endif

#if defined(RTS_TEST_PATH_BUCKETS) || (defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR)
// The search cannot release cell records between pops. A ray can reopen
// the last closed cell, so its info is reusable only while it is the live
// head. No path or cost information is cached across the expansion.
PathfindCell *PathfindCell::popFrontier(PathfindCellList &open, PathfindCellList &closed,
	PathfindCell *goal, PathfindCellInfo *&previous)
{
	PathfindCellInfo *info = open.takeStreamHead();
	PathfindCell *cell = info->m_cell;
	if (cell == goal) {
		info->m_nextOpen = nullptr;
		if (closed.m_journalLive >= 0)
			closed.retireCloseJournal(false);
		return cell;
	}
	if (closed.m_journalLive >= 0) {
		// takeStreamHead already cleared membership and the head had
		// no predecessor. Reopens need only clear the live closed flag.
		if (
#if RETAIL_COMPATIBLE_PATHFINDING
			s_useFixedPathfinding && !s_forceCleanCells &&
#endif
			static_cast<unsigned>(closed.m_hintCount) < PathfindCellList::HintCapacity) {
			info->m_nextOpen = nullptr;
			info->m_closed = true;
			closed.rememberClose(cell, info, PathfindCellInfo::s_firstFree);
			++closed.m_journalLive;
			return cell;
		}
		// Never let the hint ring wrap over an authoritative entry.
		closed.retireCloseJournal(false);
		previous = nullptr;
	}
	if (!previous || previous->m_cell != closed.m_head)
		previous = closed.m_head ? closed.m_head->m_info : nullptr;
	// The first item in a bucket has no predecessor. Only its successor
	// and membership change when moving it directly onto the closed list.
	info->m_closed = true;
	closed.rememberClose(cell, info, PathfindCellInfo::s_firstFree);
	info->m_nextOpen = previous;
	if (previous)
		previous->setPreviousOpen(info);
	closed.m_head = cell;
	previous = info;
	return cell;
}

// Only called for a fresh neighbor of a committed non-ray page head.
// There is no callback between fresh(), claiming the record and appending
// it. appendBucket writes both links and both membership flags, including
// when the pop just emptied the stream. Never allocate from a hint.
inline bool PathfindCell::openFreshOnFrontier(PathfindCellList &list, const ICoord2D &pos,
	PathfindCell *parent, unsigned cost, unsigned remaining, int &cellCount)
{
	DEBUG_ASSERTCRASH(!m_info && list.m_directory.m_buckets && list.m_streamKey != PathfindCellList::StreamOff,
		("Expected a fresh cell and an active search stream."));
	m_info = PathfindCellInfo::claimCellInfo(this, pos);
	if (!m_info)
		return false;
	++cellCount;
	setBlockedByAlly(false);
	m_info->m_costSoFar = static_cast<UnsignedShort>(cost);
	setParentCell(parent);
	m_info->m_totalCost = static_cast<UnsignedShort>(m_info->m_costSoFar + remaining);
	list.appendBucket(m_info);
	return true;
}

#ifdef RTS_HAVE_COMPACT_ROUTE
// A dry page has already certified a fresh ground neighbor and its step.
// No callback or rekey intervenes. Build the packed flags, parent, key,
// heading and predecessor together, without editing the old free link.
inline bool PathfindCell::openDryOnFrontier(PathfindCellList &list, const ICoord2D &pos,
	PathfindCell *parent, unsigned cost, unsigned remaining, int &cellCount, unsigned direction)
{
	DEBUG_ASSERTCRASH(!m_info && list.m_directory.m_buckets && list.m_streamKey != PathfindCellList::StreamOff &&
		direction < 8, ("Expected a fresh dry step and an active search stream."));
	PathfindCellInfo *info = PathfindCellInfo::takeFreeCellInfo();
	if (!info)
		return false;

	PathfindCellInfo *from = parent->m_info;
	const Int dx = pos.x - from->m_pos.x, dy = pos.y - from->m_pos.y;
	if (dx < -1 || dx > 1 || dy < -1 || dy > 1) {
		DEBUG_CRASH(("Invalid parent index."));
	}

	// Value initialization clears next, free, closed, obstacle and
	// ally flags and invalidates the lazy ID row without touching it.
	PathfindCellInfo fresh{};
	fresh.m_cell = this;
	fresh.m_pos = pos;
	fresh.m_costSoFar = static_cast<UnsignedShort>(cost);
	const UnsignedShort key = static_cast<UnsignedShort>(fresh.m_costSoFar + remaining);
	PathfindOpenDirectory::Bucket &bucket = list.m_directory.m_buckets[key];
	fresh.m_totalCost = key;
	fresh.setPreviousOpen(bucket.last);
	fresh.setPathParent(from);
	fresh.m_openBucketCost = key;
	fresh.m_routeStep = direction + 1;
	fresh.m_open = true;
	*info = fresh;
	m_info = info;
	++cellCount;
	setBlockedByAlly(false);
	list.linkBucket(bucket, key, info);
	return true;
}
#endif

bool PathfindCell::putOnFrontier(PathfindCellList &list)
{
	if (list.m_streamKey == PathfindCellList::StreamOff) {
		putOnSortedOpenList(list);
		return false;
	}
	list.appendBucket(m_info);
	return true;
}
#endif

/// remove self from "open" list
void PathfindCell::removeFromOpenList( PathfindCellList &list )
{
	DEBUG_ASSERTCRASH(m_info, ("Has to have info."));
	DEBUG_ASSERTCRASH(m_info->m_closed==FALSE && m_info->m_open==TRUE, ("Serious error - Invalid flags. jba"));
#ifdef RTS_HAVE_PATH_BUCKETS
	PathfindOpenDirectory &directory = list.m_directory;
	if (directory.m_buckets) {
		const unsigned key = m_info->m_openBucketCost;
		PathfindOpenDirectory::Bucket &bucket = directory.m_buckets[key];
		PathfindCellInfo *previous = m_info->previousOpen();
		PathfindCellInfo *next = m_info->m_nextOpen;
		if (previous)
			previous->m_nextOpen = next;
		else
			bucket.first = next;
		if (next)
			next->setPreviousOpen(previous);
		else
			bucket.last = previous;
		if (!bucket.first) {
			directory.vacate(key);
			// Ray relaxation can remove the head after overwriting its
			// total cost. The original bucket key is still authoritative.
			if (key == list.m_streamKey)
				list.advanceStream();
		}
		if (list.m_head == this) {
			if (next)
				list.m_head = next->m_cell;
			else
				list.m_head = directory.m_index->groups ?
					directory.m_buckets[directory.firstKey()].first->m_cell : nullptr;
		}
		m_info->m_open = false;
		m_info->setPreviousOpen(nullptr);
		m_info->m_nextOpen = nullptr;
		return;
	}
#endif
#if RETAIL_COMPATIBLE_PATHFINDING
	if (s_useFixedPathfinding)
#endif
	{
		PathfindCellInfo *previous = m_info->previousOpen();
		PathfindCellInfo *next = m_info->m_nextOpen;
		list.m_directory.remove(this, previous ? previous->m_cell : nullptr,
			previous ? previous->m_totalCost : 0, next ? next->m_totalCost : PathfindOpenDirectory::noKey);
	}
	if (m_info->m_nextOpen)
		m_info->m_nextOpen->setPreviousOpen(m_info->previousOpen());
	else {
		list.m_tail = getPrevOpen();
	}

	if (m_info->previousOpen())
		m_info->previousOpen()->m_nextOpen = m_info->m_nextOpen;
	else
		list.m_head = getNextOpen();

	m_info->m_open = false;
	m_info->m_nextOpen = nullptr;
	m_info->setPreviousOpen(nullptr);

}

/// remove all cells from "open" list
Int PathfindCell::releaseOpenList( PathfindCellList &list )
{
#ifdef RTS_HAVE_PATH_BUCKETS
	finishOpenBuckets(list);
#endif
	Int count = 0;
	while (list.m_head) {
		count++;
		DEBUG_ASSERTCRASH(list.m_head->m_info, ("Has to have info."));
		DEBUG_ASSERTCRASH(list.m_head->m_info->m_closed==FALSE && list.m_head->m_info->m_open==TRUE, ("Serious error - Invalid flags. jba"));
		PathfindCell *cur = list.m_head;
		PathfindCellInfo *curInfo = list.m_head->m_info;

#if RETAIL_COMPATIBLE_PATHFINDING
		// TheSuperHackers @info This is only here to catch a crash point in the retail compatible pathfinding
		// One crash mode is where a cell has no PathfindCellInfo, resulting in a nullptr access and a crash.
		// Therefore we signal that we need to clean the maps cells and the PathfindCellInfos
		if(!curInfo && !s_useFixedPathfinding) {
			s_useFixedPathfinding = true;
			s_forceCleanCells = true;
			return count;
		}
#endif

		if (curInfo->m_nextOpen) {
			list.m_head = curInfo->m_nextOpen->m_cell;
		} else {
			list.reset();
		}
		DEBUG_ASSERTCRASH(cur == curInfo->m_cell, ("Bad backpointer in PathfindCellInfo"));
		curInfo->m_nextOpen = nullptr;
		curInfo->setPreviousOpen(nullptr);
		curInfo->m_open = FALSE;
		cur->releaseInfo();
	}
	return count;
}

/// remove all cells from "closed" list
Int PathfindCell::releaseClosedList( PathfindCellList &list )
{
	Int count = 0;
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR)
	if (list.m_journalLive >= 0) {
#if RETAIL_COMPATIBLE_PATHFINDING
		if (!s_useFixedPathfinding || s_forceCleanCells) {
			list.retireCloseJournal(false);
		} else
#endif
		{
			// Release the newest live occurrence exactly once. releaseInfo
			// may keep the record on a flagged cell, so clear membership
			// before release. The physical prefix is drained normally below.
			for (int i = list.m_hintCount; i > 0 && count < list.m_journalLive; ) {
				const auto &h = list.journalEntry(--i);
				if (h.cell->m_info != h.info || !h.info->m_closed)
					continue;
				DEBUG_ASSERTCRASH(h.info->m_cell == h.cell && !h.info->m_open &&
					!h.info->m_nextOpen && !h.info->previousOpen(), ("Invalid journal owner."));
				h.info->m_closed = false;
				h.cell->releaseInfo();
				++count;
			}
			DEBUG_ASSERTCRASH(count == list.m_journalLive, ("Incomplete journal drain."));
			list.retireCloseJournal(true);
			list.endCloseHints();
			if (!list.m_head) {
				list.reset();
				return count;
			}
		}
	}
	if (list.m_hintCount > 0 && list.m_head &&
#if RETAIL_COMPATIBLE_PATHFINDING
		s_useFixedPathfinding && !s_forceCleanCells &&
#endif
		pathfindLanes().frontier) {
		// The owner drains without callbacks. releaseInfo only touches this
		// cell, its record and the free stack. Keep the live cursor locally
		// and publish the next head once, including on a scalar handoff.
		using Hint = PathfindCellList::CloseHint;
		const auto valid = [](const Hint &h) {
			return h.info && h.cell && h.info->m_cell == h.cell && h.cell->m_info == h.info &&
				h.info->m_closed && !h.info->m_open;
		};
		const auto release = [](const Hint &h) {
			h.info->m_nextOpen = nullptr;
			h.info->setPreviousOpen(nullptr);
			h.info->m_closed = false;
			h.cell->releaseInfo();
		};
		const auto warm = [&](int i) {
			const Hint &ahead = list.m_hints[i - PathfindCellList::LookAhead];
			list.prefetch(ahead.cell);
			list.prefetchInfo(ahead.info);
		};

		int quads = 0;
		PathfindCellInfo *cursor = list.m_head->m_info;
		while (cursor && list.m_hintCount > 0) {
			const int i = --list.m_hintCount;
			const Hint &a = list.m_hints[i];
			if (i >= PathfindCellList::LookAhead)
				warm(i);
			if (a.info != cursor)
				continue;
			if ((!count && a.cell != list.m_head) || !valid(a))
				break;

			// A ray reopen can leave a hole anywhere in these four hints.
			// Follow only verified live links. A miss consumes just a, so
			// the scalar walk still sees every remaining hint in order.
			if (i >= PathfindCellList::LookAhead + 3) {
				const Hint &b = list.m_hints[i - 1], &c = list.m_hints[i - 2], &d = list.m_hints[i - 3];
				if (a.info->m_nextOpen == b.info && valid(b) &&
					b.info->m_nextOpen == c.info && valid(c) &&
					c.info->m_nextOpen == d.info && valid(d) &&
					d.info != a.info && d.info != b.info && d.info != c.info) {
					// Along a single successor chain any repeated record in
					// the group would also repeat the last one.
					warm(i - 1);
					warm(i - 2);
					warm(i - 3);
					list.m_hintCount -= 3;
					cursor = d.info->m_nextOpen;
					release(a);
					release(b);
					release(c);
					release(d);
					count += 4;
					++quads;
					continue;
				}
			}
			cursor = a.info->m_nextOpen;
			release(a);
			++count;
		}
		if (count) {
			if (cursor)
				list.m_head = cursor->m_cell;
			else
				list.reset();
		}
		if (auto *stats = pathfindLanes().counters()) {
			stats->frontierDrains += count;
			stats->frontierQuads += quads;
		}
	}
#endif
	while (list.m_head) {
#ifdef RTS_HAVE_PATH_BUCKETS
		list.prefetchClosed();
#endif
		count++;
		DEBUG_ASSERTCRASH(list.m_head->m_info, ("Has to have info."));
		DEBUG_ASSERTCRASH(list.m_head->m_info->m_closed==TRUE && list.m_head->m_info->m_open==FALSE, ("Serious error - Invalid flags. jba"));
		PathfindCell *cur = list.m_head;
		PathfindCellInfo *curInfo = list.m_head->m_info;
#if RETAIL_COMPATIBLE_PATHFINDING
		// TheSuperHackers @info This is only here to catch a crash point in the retail compatible pathfinding
		// One crash mode is where a cell has no PathfindCellInfo, resulting in a nullptr access and a crash.
		// Therefore we signal that we need to clean the maps cells and the PathfindCellInfos
		if(!curInfo && !s_useFixedPathfinding) {
			s_useFixedPathfinding = true;
			s_forceCleanCells = true;
			return count;
		}
#endif

		if (curInfo->m_nextOpen) {
			list.m_head = curInfo->m_nextOpen->m_cell;
		} else {
			list.reset();
		}
		DEBUG_ASSERTCRASH(cur == curInfo->m_cell, ("Bad backpointer in PathfindCellInfo"));
		curInfo->m_nextOpen = nullptr;
		curInfo->setPreviousOpen(nullptr);
		curInfo->m_closed = FALSE;
		cur->releaseInfo();
	}
	return count;
}

/// put self on "closed" list, return new list
void PathfindCell::putOnClosedList( PathfindCellList &list )
{
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR)
	if (list.m_journalLive >= 0)
		list.retireCloseJournal(false);
#endif
	DEBUG_ASSERTCRASH(m_info, ("Has to have info."));
	DEBUG_ASSERTCRASH(m_info->m_closed==FALSE && m_info->m_open==FALSE, ("Serious error - Invalid flags. jba"));
	// only put on list if not already on it
	if (m_info->m_closed == FALSE)
	{
		m_info->m_closed = FALSE;
		m_info->m_closed = TRUE;
#ifdef RTS_HAVE_PATH_BUCKETS
		list.rememberClose(this, m_info, PathfindCellInfo::s_firstFree);
#endif

		m_info->setPreviousOpen(nullptr);
		m_info->m_nextOpen = list.m_head ? list.m_head->m_info : nullptr;
		if (list.m_head)
#if RETAIL_COMPATIBLE_PATHFINDING
		// TheSuperHackers @info This is only here to catch a crash point in the retail compatible pathfinding
		// This crash mode occurs due to the closed list head not having an m_info associated with it
		// A node cannot be put onto the closed list without an m_info under normal conditions
		{
			if (list.m_head->m_info)
			{
				list.m_head->m_info->setPreviousOpen(this->m_info);
			}
		}
#else
			list.m_head->m_info->setPreviousOpen(this->m_info);
#endif

		list.m_head = this;
	}

}

/// remove self from "closed" list
void PathfindCell::removeFromClosedList( PathfindCellList &list )
{
	DEBUG_ASSERTCRASH(m_info, ("Has to have info."));
	DEBUG_ASSERTCRASH(m_info->m_closed==TRUE && m_info->m_open==FALSE, ("Serious error - Invalid flags. jba"));
#if defined(RTS_TEST_PATH_BUCKETS) || (defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR)
	// A singleton in the linked prefix also has two null links, but
	// must be its head. Leave the journal entry in place as a hole.
	if (list.m_journalLive > 0 && !m_info->m_nextOpen && !m_info->previousOpen() && list.m_head != this) {
		--list.m_journalLive;
		m_info->m_closed = false;
		return;
	}
#endif
	if (m_info->m_nextOpen)
		m_info->m_nextOpen->setPreviousOpen(m_info->previousOpen());

	if (m_info->previousOpen())
		m_info->previousOpen()->m_nextOpen = m_info->m_nextOpen;
	else
		list.m_head = getNextOpen();

	m_info->m_closed = false;
	m_info->m_nextOpen = nullptr;
	m_info->setPreviousOpen(nullptr);

}

/**
 * Return true if the given object ID is registered as an obstacle in this cell
 */
inline Bool PathfindCell::isObstaclePresent(ObjectID objID) const
{
	if (objID != INVALID_ID && (getType() == PathfindCell::CELL_OBSTACLE))
	{
#if RETAIL_COMPATIBLE_PATHFINDING_ALLOCATION
		if (s_useFixedPathfinding) {
			return m_obstacleID == objID;
		}

		DEBUG_ASSERTCRASH(m_info, ("Should have info to be obstacle."));
		return (m_info && m_info->objectIDs().m_obstacleID == objID);
#else
		return m_obstacleID == objID;
#endif
	}

	return false;
}


/**
 * return true if the obstacle in the cell is KINDOF_CAN_SEE_THROUGHT_STRUCTURE
 */
inline Bool PathfindCell::isObstacleTransparent() const
{
#if RETAIL_COMPATIBLE_PATHFINDING_ALLOCATION
	if (s_useFixedPathfinding) {
		return m_obstacleIsTransparent;
	}

	return m_info ? m_info->m_obstacleIsTransparent : false;
#else
	return m_obstacleIsTransparent;
#endif
}

/**
 * return true if the given obstacle in the cell is a fence.
 */
inline Bool PathfindCell::isObstacleFence() const
{
#if RETAIL_COMPATIBLE_PATHFINDING_ALLOCATION
	if (s_useFixedPathfinding) {
		return m_obstacleIsFence;
	}

	return m_info ? m_info->m_obstacleIsFence : false;
#else
	return m_obstacleIsFence;
#endif
}


const Int COST_ORTHOGONAL = 10;
const Int COST_DIAGONAL = 14;
const Real COST_TO_DISTANCE_FACTOR = 1.0f/10.0f;
const Real COST_TO_DISTANCE_FACTOR_SQR = COST_TO_DISTANCE_FACTOR*COST_TO_DISTANCE_FACTOR;

UnsignedInt PathfindCell::costToGoal( PathfindCell *goal )
{
	DEBUG_ASSERTCRASH(m_info, ("Has to have info."));
	Int dx = m_info->m_pos.x - goal->getXIndex();
	Int dy = m_info->m_pos.y - goal->getYIndex();
#define NO_REAL_DIST
#ifdef REAL_DIST
	Int cost = COST_ORTHOGONAL*sqrt(dx*dx + dy*dy);
#else
	if (dx<0) dx = -dx;
	if (dy<0) dy = -dy;
	Int cost;
	if (dx>dy) {
		cost= COST_ORTHOGONAL*dx + (COST_ORTHOGONAL*dy)/2;
	}	else {
		cost= COST_ORTHOGONAL*dy + (COST_ORTHOGONAL*dx)/2;
	}

#endif


	return cost;
}

UnsignedInt PathfindCell::costToHierGoal( PathfindCell *goal )
{
	if( !m_info )
	{
		DEBUG_CRASH( ("Has to have info.") );
		return 100000; //...patch hack 1.01
	}
	Int dx = m_info->m_pos.x - goal->getXIndex();
	Int dy = m_info->m_pos.y - goal->getYIndex();
	Int cost = REAL_TO_INT_FLOOR(COST_ORTHOGONAL*sqrt(dx*dx + dy*dy) + 0.5f);
	return cost;
}

UnsignedInt PathfindCell::costSoFar( PathfindCell *parent )
{
	DEBUG_ASSERTCRASH(m_info, ("Has to have info."));
	// very first node in path - no turns, no cost
	if (parent == nullptr)
		return 0;

	// add in number of turns in path so far
	ICoord2D prevDir;
	Int cost;

	prevDir.x = parent->getXIndex() - m_info->m_pos.x;
	prevDir.y = parent->getYIndex() - m_info->m_pos.y;

	// diagonal moves cost a bit more than orthogonal ones
	if (prevDir.x == 0 || prevDir.y == 0)
		cost = parent->getCostSoFar() + COST_ORTHOGONAL;
	else
		cost = parent->getCostSoFar() + COST_DIAGONAL;
	if (getPinched()) {
		cost += 1*COST_DIAGONAL;
	}

#if 1
	// Increase cost of turns.
	Int numTurns = 0;
	PathfindCell *prevCell = parent->getParentCell();
	if (prevCell) {

#if RETAIL_COMPATIBLE_PATHFINDING
		// TheSuperHackers @info this is a possible crash point in the retail pathfinding, we just prevent the crash at this point
		// External code should catch the issue in another block and cleanup the pathfinding before switching to the fixed pathfinding.
		if (!prevCell->hasInfo())
		{
			return cost;
		}
#endif

		ICoord2D dir;
		dir.x = prevCell->getXIndex() - parent->getXIndex();
		dir.y = prevCell->getYIndex() - parent->getYIndex();

		// count number of direction changes
		if (dir.x != prevDir.x || dir.y != prevDir.y)
		{
			Int dot = dir.x * prevDir.x + dir.y * prevDir.y;
			if (dot > 0)
				numTurns=4;				// 45 degree turn
			else if (dot == 0)
				numTurns = 8;		// 90 degree turn
			else
				numTurns = 16;		// 135 degree turn
		}
	}

	return cost + numTurns;
#else
	return cost;
#endif

}


inline Bool typesMatch(const PathfindCell &targetCell, const PathfindCell &sourceCell) {
	PathfindCell::CellType targetType = targetCell.getType();
	PathfindCell::CellType srcType = sourceCell.getType();
	if (targetType == srcType) return true;

	return false;
}

inline Bool waterGround(const PathfindCell &targetCell, const PathfindCell &sourceCell) {
	PathfindCell::CellType targetType = targetCell.getType();
	PathfindCell::CellType srcType = sourceCell.getType();
	if ( (targetType==PathfindCell::CELL_CLEAR &&
		(srcType&PathfindCell::CELL_WATER ))) {
			return true;
	}
	if ( (srcType==PathfindCell::CELL_CLEAR &&
		(targetType&PathfindCell::CELL_WATER ))) {
			return true;
	}

	return false;
}

inline Bool groundRubble(const PathfindCell &targetCell, const PathfindCell &sourceCell) {
	PathfindCell::CellType targetType = targetCell.getType();
	PathfindCell::CellType srcType = sourceCell.getType();
	if ( (targetType==PathfindCell::CELL_CLEAR &&
		(srcType==PathfindCell::CELL_RUBBLE ))) {
			return true;
	}
	if ( (srcType==PathfindCell::CELL_CLEAR &&
		(targetType==PathfindCell::CELL_RUBBLE ))) {
			return true;
	}

	return false;
}

inline Bool terrain(const PathfindCell &targetCell, const PathfindCell &sourceCell) {
	Int targetType = targetCell.getType();
	Int srcType = sourceCell.getType();
	if (targetType == PathfindCell::CELL_OBSTACLE) targetType = PathfindCell::CELL_CLEAR;
	if (srcType == PathfindCell::CELL_OBSTACLE) srcType = PathfindCell::CELL_CLEAR;
	if (targetType==srcType) {
		return true;
	}
	return false;
}

inline Bool crusherGround(const PathfindCell &targetCell, const PathfindCell &sourceCell) {
	Int targetType = targetCell.getType();
	Int srcType = sourceCell.getType();
	if (targetType==PathfindCell::CELL_OBSTACLE) {
		if (targetCell.isObstacleFence()) {
			if (srcType == PathfindCell::CELL_CLEAR) {
				return true;
			}
		}
	}
	if (srcType==PathfindCell::CELL_OBSTACLE) {
		if (sourceCell.isObstacleFence()) {
			if (targetType == PathfindCell::CELL_CLEAR) {
				return true;
			}
		}
	}
	return false;
}

inline Bool groundCliff(const PathfindCell &targetCell, const PathfindCell &sourceCell) {
	PathfindCell::CellType targetType = targetCell.getType();
	PathfindCell::CellType srcType = sourceCell.getType();

	if ( (targetType==PathfindCell::CELL_CLIFF ) &&
			 (srcType==PathfindCell::CELL_CLEAR) ) {
			return true;
	}
	if ( (targetType==PathfindCell::CELL_CLEAR ) &&
			 (srcType==PathfindCell::CELL_CLIFF) ) {
			return true;
	}
	return false;
}

static void __fastcall resolveBlockZones(Int srcZone, Int targetZone, zoneStorageType *zoneEquivalency, Int sizeOfZE)
{
	Int i;
	// We have two zones being combined now. Keep the lower zone.
	DEBUG_ASSERTCRASH(srcZone!=0 && targetZone!=0,  ("Bad resolve zones	."));
	if (targetZone<srcZone) {
		for (i=0; i<sizeOfZE; i++) {
			if (zoneEquivalency[i] == srcZone) {
				zoneEquivalency[i] = targetZone;
			}
		}
	} else {
		for (i=0; i<sizeOfZE; i++) {
			if (zoneEquivalency[i] == targetZone) {
				zoneEquivalency[i] = srcZone;
			}
		}
	}
}

static void __fastcall resolveZones(Int srcZone, Int targetZone, zoneStorageType *zoneEquivalency, Int sizeOfZE)
{
	Int i;
	// We have two zones being combined now. Keep the lower zone.
	DEBUG_ASSERTCRASH(srcZone!=0 && targetZone!=0,  ("Bad resolve zones	."));
	DEBUG_ASSERTCRASH(srcZone<sizeOfZE && targetZone<sizeOfZE,  ("Bad resolve zones	."));
	srcZone = zoneEquivalency[srcZone];
	targetZone = zoneEquivalency[targetZone];
	DEBUG_ASSERTCRASH(srcZone<sizeOfZE && targetZone<sizeOfZE,  ("Bad resolve zones	."));
	zoneStorageType finalZone;
	if (targetZone<srcZone) {
		finalZone = zoneEquivalency[targetZone];
	} else {
		finalZone = zoneEquivalency[srcZone];
	}
	DEBUG_ASSERTCRASH(finalZone<sizeOfZE ,  ("Bad resolve zones	."));
	for (i=0; i<sizeOfZE; i++) {
		zoneStorageType ze = zoneEquivalency[i];
		if (ze == targetZone || ze == srcZone) {
			zoneEquivalency[i] = finalZone;
		}
	}
}

// Before flattening, every table starts at identity and only merges into
// the lower representative. Keep a decreasing parent chain instead of
// relabelling the whole table on every union. Cell writes still get the
// exact representative at the point of the write, including within a block.
static inline Int zoneRepresentative(zoneStorageType *zones, Int zone)
{
#if defined(_WIN64)
	while (zones[zone] != zone) {
		zones[zone] = zones[zones[zone]];
		zone = zones[zone];
	}
	return zone;
#else
	return zones[zone];
#endif
}

static inline void mergeZoneRoots(Int source, Int target, zoneStorageType *zones, Int count)
{
#if defined(_WIN64)
	DEBUG_ASSERTCRASH(source != 0 && target != 0 && source < count && target < count,
		("Invalid zone merge."));
	if (source < target)
		zones[target] = (zoneStorageType)source;
	else
		zones[source] = (zoneStorageType)target;
#else
	resolveZones(source, target, zones, count);
#endif
}

#if defined(_WIN64)
// The first flatten pass can produce noncanonical tables. From here on,
// resolveZones replaces entries by their current value, not by connectivity.
// Keep an inverse list for each value and move only the matching entries.
static inline void moveZoneEntries(zoneStorageType *zones, zoneStorageType *heads,
	Int *links, Int oldValue, zoneStorageType newValue)
{
	if (oldValue == newValue)
		return;
	const zoneStorageType end = (zoneStorageType)-1;
	Int index = heads[oldValue];
	heads[oldValue] = end;
	while (index != end) {
		const Int next = links[index];
		zones[index] = newValue;
		links[index] = heads[newValue];
		heads[newValue] = (zoneStorageType)index;
		index = next;
	}
}
#endif

static void flattenZones(zoneStorageType *zoneArray, zoneStorageType *zoneHierarchical,
	Int sizeOfZones, zoneStorageType *heads, Int *links, Int capacity)
{
	Int i;
	for (i=0; i<sizeOfZones; i++) {
		Int zone1 = zoneArray[i];
		Int zone2 = zoneHierarchical[zone1];
		zone1 = zoneArray[zone2];
		zone2 = zoneHierarchical[zone1];
		zoneArray[i] = zone2;
	}
#if defined(_WIN64)
	// The layer zones are added after the block-zone scratch was sized.
	// Keep the scalar pass available if they push us past that capacity.
	if (sizeOfZones <= capacity) {
		for (i=0; i<sizeOfZones; ++i)
			heads[i] = (zoneStorageType)-1;
		for (i=0; i<sizeOfZones; ++i) {
			links[i] = heads[zoneArray[i]];
			heads[zoneArray[i]] = (zoneStorageType)i;
		}
		for (i=0; i<sizeOfZones; ++i) {
			const Int zone1 = zoneArray[i];
			const Int zone2 = zoneHierarchical[i];
			if (zone1 == zone2)
				continue;
			// Preserve both lookups in resolveZones, including the last
			// lookup through the smaller value before either list moves.
			const Int source = zoneArray[zone1];
			const Int target = zoneArray[zone2];
			const zoneStorageType finalZone = zoneArray[source < target ? source : target];
			moveZoneEntries(zoneArray, heads, links, source, finalZone);
			moveZoneEntries(zoneArray, heads, links, target, finalZone);
		}
		return;
	}
#endif
	for (i=0; i<sizeOfZones; i++) {
		Int zone1 = zoneArray[i];
		Int zone2 = zoneHierarchical[i];
		if (zone1!=zone2) {
			resolveZones(zone1, zone2, zoneArray, sizeOfZones);
		}
	}
}

inline void applyZone(PathfindCell &targetCell, const PathfindCell &sourceCell, zoneStorageType *zoneEquivalency, Int sizeOfZE)
{
	DEBUG_ASSERTCRASH(sourceCell.getZone()!=0, ("Unset source zone."));
	Int srcZone = zoneRepresentative(zoneEquivalency, sourceCell.getZone());
	Int targetZone = zoneRepresentative(zoneEquivalency, targetCell.getZone());

	if (targetZone == 0) {
		targetCell.setZone(srcZone);
		return;
	}
	if (targetZone == srcZone) {
		return; // already match.
	}
	mergeZoneRoots(srcZone, targetZone, zoneEquivalency, sizeOfZE);

}

inline void applyBlockZone(PathfindCell &targetCell, const PathfindCell &sourceCell,
													 zoneStorageType *zoneEquivalency, Int firstZone, Int sizeOfZE)
{
	DEBUG_ASSERTCRASH(sourceCell.getZone()>=firstZone && sourceCell.getZone()<firstZone+sizeOfZE, ("Memory overrun - FATAL ERROR."));
	Int srcZone = zoneEquivalency[sourceCell.getZone()-firstZone];
	DEBUG_ASSERTCRASH(targetCell.getZone()>=firstZone && sourceCell.getZone()<firstZone+sizeOfZE, ("Memory overrun - FATAL ERROR."));
	Int targetZone = zoneEquivalency[targetCell.getZone()-firstZone];
	if (targetZone == srcZone) {
		return; // already match.
	}
	resolveBlockZones(srcZone, targetZone, zoneEquivalency, sizeOfZE);

}

//------------------------  ZoneBlock  -------------------------------
ZoneBlock::ZoneBlock() : m_firstZone(0),
m_numZones(0),
m_groundCliffZones(nullptr),
m_groundWaterZones(nullptr),
m_groundRubbleZones(nullptr),
m_crusherZones(nullptr),
m_zonesAllocated(0),
m_interactsWithBridge(FALSE)
{
	m_cellOrigin.x = 0;
	m_cellOrigin.y = 0;
	m_firstZone = 0;
	m_markedPassable = TRUE;
}

ZoneBlock::~ZoneBlock()
{
	freeZones();
}

void ZoneBlock::freeZones()
{
	delete [] m_groundCliffZones;
	m_groundCliffZones = nullptr;

	delete [] m_groundWaterZones;
	m_groundWaterZones = nullptr;

	delete [] m_groundRubbleZones;
	m_groundRubbleZones = nullptr;

	delete [] m_crusherZones;
	m_crusherZones = nullptr;
}

/* Allocate zone equivalency arrays large enough to hold required entries.  If the arrays are already
large enough, reuse.  Then calculate terrain equivalencies. */
void ZoneBlock::blockCalculateZones(PathfindCell **map, PathfindLayer layers[], const IRegion2D &bounds)
{
	Int i, j;
	m_cellOrigin = bounds.lo;
	UnsignedInt minZone = map[bounds.lo.x][bounds.lo.y].getZone();
	UnsignedInt maxZone = minZone;

	for( j=bounds.lo.y; j<=bounds.hi.y; j++ )	{
		for( i=bounds.lo.x; i<=bounds.hi.x; i++ )	{
			PathfindCell *cell = &map[i][j];
			zoneStorageType zone = cell->getZone();
			if (minZone>zone) minZone=zone;
			if (maxZone<zone) maxZone=zone;
		}
	}
	m_firstZone = minZone;
	m_numZones = 1 + maxZone - minZone;

	allocateZones();

	if (m_numZones==1) return; // all zones are equivalent.

	// Determine water/ground equivalent zones, and ground/cliff equivalent zones.
	for (i=0; i<m_zonesAllocated; i++) {
		m_groundCliffZones[i] = i+m_firstZone;
		m_groundWaterZones[i] = i+m_firstZone;
		m_groundRubbleZones[i] = i+m_firstZone;
		m_crusherZones[i] = i+m_firstZone;
	}

	for( j=bounds.lo.y; j<=bounds.hi.y; j++ )	{
		for( i=bounds.lo.x; i<=bounds.hi.x; i++ )	{
			if (i>bounds.lo.x && map[i][j].getZone()!=map[i-1][j].getZone()) {

				if (waterGround(map[i][j], map[i-1][j])) {
					applyBlockZone(map[i][j], map[i-1][j], m_groundWaterZones, m_firstZone, m_numZones);
				}
				if (groundRubble(map[i][j], map[i-1][j])) {
					applyBlockZone(map[i][j], map[i-1][j], m_groundRubbleZones, m_firstZone, m_numZones);
				}
				if (groundCliff(map[i][j], map[i-1][j])) {
					applyBlockZone(map[i][j], map[i-1][j], m_groundCliffZones, m_firstZone, m_numZones);
				}
				if (crusherGround(map[i][j], map[i-1][j])) {
					applyBlockZone(map[i][j], map[i-1][j], m_crusherZones, m_firstZone, m_numZones);
				}
			}
			if (j>bounds.lo.y && map[i][j].getZone()!=map[i][j-1].getZone()) {
				if (waterGround(map[i][j],map[i][j-1])) {
					applyBlockZone(map[i][j], map[i][j-1], m_groundWaterZones, m_firstZone, m_numZones);
				}
				if (groundRubble(map[i][j], map[i][j-1])) {
					applyBlockZone(map[i][j], map[i][j-1], m_groundRubbleZones, m_firstZone, m_numZones);
				}
				if (groundCliff(map[i][j],map[i][j-1])) {
					applyBlockZone(map[i][j], map[i][j-1], m_groundCliffZones, m_firstZone, m_numZones);
				}
				if (crusherGround(map[i][j], map[i][j-1])) {
					applyBlockZone(map[i][j], map[i][j-1], m_crusherZones, m_firstZone, m_numZones);
				}
			}
			DEBUG_ASSERTCRASH(map[i][j].getZone() != 0, ("Cleared the zone."));
		}
	}

}

//
// Return the zone at this location.
//
zoneStorageType ZoneBlock::getEffectiveZone( LocomotorSurfaceTypeMask acceptableSurfaces,
																					 Bool crusher, zoneStorageType zone) const
{
#if !(RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING)
	if (zone==PathfindZoneManager::UNINITIALIZED_ZONE) {
		return zone;
	}
#endif

	if (acceptableSurfaces&LOCOMOTORSURFACE_AIR) return 1; // air is all zone 1.

	if ( (acceptableSurfaces&LOCOMOTORSURFACE_GROUND) &&
			(acceptableSurfaces&LOCOMOTORSURFACE_WATER) &&
			(acceptableSurfaces&LOCOMOTORSURFACE_CLIFF)) {
		// Locomotors can go on ground, water & cliff, so all is zone 1.
		return 1;
	}
	if (m_numZones<2) {
		return m_firstZone; // if we only got 1 zone, it's all the same zone.
	}
	DEBUG_ASSERTCRASH(zone >=m_firstZone && zone < m_firstZone+m_numZones, ("Invalid range."));
	if (zone<m_firstZone || zone >= m_firstZone+m_numZones) {
		return m_firstZone;
	}
	zone -= m_firstZone;
	if (crusher) {
		zone = m_crusherZones[zone];
		DEBUG_ASSERTCRASH(zone >=m_firstZone && zone < m_firstZone+m_numZones, ("Invalid range."));
		zone -= m_firstZone;
	}

	if ( (acceptableSurfaces&LOCOMOTORSURFACE_GROUND) &&
			(acceptableSurfaces&LOCOMOTORSURFACE_CLIFF)) {
		// Locomotors can go on ground & cliff, so use the ground cliff combiner.
		zone = m_groundCliffZones[zone];
		DEBUG_ASSERTCRASH(zone >=m_firstZone && zone < m_firstZone+m_numZones, ("Invalid range."));
		return zone;
	}

	if ( (acceptableSurfaces&LOCOMOTORSURFACE_GROUND) &&
			(acceptableSurfaces&LOCOMOTORSURFACE_WATER)) {
		// Locomotors can go on ground & water, so use the ground water combiner.
		zone = m_groundWaterZones[zone];
		DEBUG_ASSERTCRASH(zone >=m_firstZone && zone < m_firstZone+m_numZones, ("Invalid range."));
		return zone;
	}

	if ( (acceptableSurfaces&LOCOMOTORSURFACE_GROUND) &&
			(acceptableSurfaces&LOCOMOTORSURFACE_RUBBLE)) {
		// Locomotors can go on ground & rubble, so use the ground rubble combiner.
		zone = m_groundRubbleZones[zone];
		return zone;
	}

	if ( (acceptableSurfaces&LOCOMOTORSURFACE_CLIFF) &&
			(acceptableSurfaces&LOCOMOTORSURFACE_WATER)) {
		// Locomotors can go on ground & cliff, so use the ground cliff combiner.
		DEBUG_CRASH(("Cliff water only locomotor sets not supported yet."));
	}

	return zone+m_firstZone;
}


/* Allocate zone equivalency arrays large enough to hold m_maxZone entries.  If the arrays are already
large enough, just return. */
void ZoneBlock::allocateZones()
{
	if (m_zonesAllocated>m_numZones && m_groundCliffZones!=nullptr) {
		return;
	}
	freeZones();

	if (m_numZones==1) {
		return; // we don't need any zone equivalency tables.
	}

	if (m_zonesAllocated == 0) {
		m_zonesAllocated = 4;
	}
	while (m_zonesAllocated <= m_numZones) {
		m_zonesAllocated *= 2;
	}
	// pool[]ify
	m_groundCliffZones = MSGNEW("PathfindZoneInfo") zoneStorageType [m_zonesAllocated];
	m_groundWaterZones = MSGNEW("PathfindZoneInfo") zoneStorageType[m_zonesAllocated];
	m_groundRubbleZones = MSGNEW("PathfindZoneInfo") zoneStorageType[m_zonesAllocated];
	m_crusherZones = MSGNEW("PathfindZoneInfo") zoneStorageType[m_zonesAllocated];
}


//------------------------  PathfindZoneManager  -------------------------------
PathfindZoneManager::PathfindZoneManager() : m_maxZone(0),
m_nextFrameToCalculateZones(0),
m_groundCliffZones(nullptr),
m_groundWaterZones(nullptr),
m_groundRubbleZones(nullptr),
m_terrainZones(nullptr),
m_crusherZones(nullptr),
m_hierarchicalZones(nullptr),
m_blockOfZoneBlocks(nullptr),
m_zoneBlocks(nullptr),
m_zonesAllocated(0)
{
	m_zoneBlockExtent.x = 0;
	m_zoneBlockExtent.y = 0;
}

PathfindZoneManager::~PathfindZoneManager()
{
	freeZones();
	freeBlocks();
}

void PathfindZoneManager::freeZones()
{
	delete [] m_groundCliffZones;
	m_groundCliffZones = nullptr;

	delete [] m_groundWaterZones;
	m_groundWaterZones = nullptr;

	delete [] m_groundRubbleZones;
	m_groundRubbleZones = nullptr;

	delete [] m_terrainZones;
	m_terrainZones = nullptr;

	delete [] m_crusherZones;
	m_crusherZones = nullptr;

	delete [] m_hierarchicalZones;
	m_hierarchicalZones = nullptr;

	m_zonesAllocated = 0;
}

void PathfindZoneManager::freeBlocks()
{
	delete [] m_blockOfZoneBlocks;
	m_blockOfZoneBlocks = nullptr;

	delete [] m_zoneBlocks;
	m_zoneBlocks = nullptr;

	m_zoneBlockExtent.x = 0;
	m_zoneBlockExtent.y = 0;
}

/* Allocate zone equivalency arrays large enough to hold m_maxZone entries.  If the arrays are already
large enough, just return. */
void PathfindZoneManager::allocateZones()
{
	if (m_zonesAllocated>m_maxZone && m_groundCliffZones!=nullptr) {
		return;
	}
	freeZones();

	if (m_zonesAllocated == 0) {
		m_zonesAllocated = INITIAL_ZONES;
	}
	while (m_zonesAllocated <= m_maxZone) {
		m_zonesAllocated *= 2;
	}
	DEBUG_LOG(("Allocating zone tables of size %d", m_zonesAllocated));
	// pool[]ify
	m_groundCliffZones = MSGNEW("PathfindZoneInfo") zoneStorageType[m_zonesAllocated];
	m_groundWaterZones = MSGNEW("PathfindZoneInfo") zoneStorageType[m_zonesAllocated];
	m_groundRubbleZones = MSGNEW("PathfindZoneInfo") zoneStorageType[m_zonesAllocated];
	m_terrainZones = MSGNEW("PathfindZoneInfo") zoneStorageType[m_zonesAllocated];
	m_crusherZones = MSGNEW("PathfindZoneInfo") zoneStorageType[m_zonesAllocated];
	m_hierarchicalZones = MSGNEW("PathfindZoneInfo") zoneStorageType[m_zonesAllocated];
}

/* Allocate zone blocks for hierarchical pathfinding.   */
void PathfindZoneManager::allocateBlocks(const IRegion2D &globalBounds)
{
	freeBlocks();

	m_zoneBlockExtent.x = (globalBounds.hi.x-globalBounds.lo.x+1+ZONE_BLOCK_SIZE-1)/ZONE_BLOCK_SIZE;
	m_zoneBlockExtent.y = (globalBounds.hi.y-globalBounds.lo.y+1+ZONE_BLOCK_SIZE-1)/ZONE_BLOCK_SIZE;

	m_blockOfZoneBlocks = MSGNEW("PathfindZoneBlocks") ZoneBlock[(m_zoneBlockExtent.x)*(m_zoneBlockExtent.y)];
	m_zoneBlocks = MSGNEW("PathfindZoneBlocks") ZoneBlockP[m_zoneBlockExtent.x];
	Int i;
	for (i=0; i<m_zoneBlockExtent.x; i++) {
		m_zoneBlocks[i] = &m_blockOfZoneBlocks[i*(m_zoneBlockExtent.y)];
	}
}

void PathfindZoneManager::reset()  ///< Called when the map is reset.
{
	freeZones();
	freeBlocks();
}


void PathfindZoneManager::markZonesDirty()  ///< Called when the zones need to be recalculated.
{
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
	m_nextFrameToCalculateZones = TheGameLogic->getFrame();
#else
	if (TheGameLogic->getFrame()<2) {
		m_nextFrameToCalculateZones = 2;
		return;
	}
	m_nextFrameToCalculateZones = MIN( m_nextFrameToCalculateZones, TheGameLogic->getFrame() + ZONE_UPDATE_FREQUENCY );
#endif
}

/**
 * Calculate zones.  A zone is an area of the same terrain - clear, water or cliff.
 * The utility of zones is that if current location and destination are in the same zone,
 * you can successfully pathfind.
 * If you are a multiple terrain vehicle, like amphibious transport, the lookup is a little more
 * complicated.
 */
void PathfindZoneManager::calculateZones( PathfindCell **map, PathfindLayer layers[], const IRegion2D &globalBounds )
{
#ifdef DEBUG_QPF
#if defined(DEBUG_LOGGING)
	__int64 startTime64;
	static double timeToUpdate = 0.0f;
	static double averageTimeToUpdate = 0.0f;
	static Int updateSamples = 0;
	__int64 endTime64,freq64;
	QueryPerformanceFrequency((LARGE_INTEGER *)&freq64);
	QueryPerformanceCounter((LARGE_INTEGER *)&startTime64);
#endif
#endif

	m_maxZone = 1;	// we start using zone 0 as a flag.
	const Int maxZones=24000;
	zoneStorageType zoneEquivalency[maxZones];
	Int i, j;
	for (i=0; i<maxZones; i++) {
		zoneEquivalency[i] = i;
	}
	for (i=0; i<=LAYER_LAST; i++) {
		layers[i].setZone(0);
	}

	Int xCount = (globalBounds.hi.x-globalBounds.lo.x+1+ZONE_BLOCK_SIZE-1)/ZONE_BLOCK_SIZE;
	Int yCount = (globalBounds.hi.y-globalBounds.lo.y+1+ZONE_BLOCK_SIZE-1)/ZONE_BLOCK_SIZE;

	Int xBlock, yBlock;
	for (xBlock = 0; xBlock<xCount; xBlock++) {
		for (yBlock=0; yBlock<yCount; yBlock++) {
			IRegion2D bounds;
			bounds.lo.x = globalBounds.lo.x + xBlock*ZONE_BLOCK_SIZE;
			bounds.lo.y = globalBounds.lo.y + yBlock*ZONE_BLOCK_SIZE;
			bounds.hi.x = bounds.lo.x + ZONE_BLOCK_SIZE - 1; // bounds are inclusive.
			bounds.hi.y = bounds.lo.y + ZONE_BLOCK_SIZE - 1; // bounds are inclusive.
			if (bounds.hi.x > globalBounds.hi.x) {
				bounds.hi.x = globalBounds.hi.x;
			}
			if (bounds.hi.y > globalBounds.hi.y) {
				bounds.hi.y = globalBounds.hi.y;
			}
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
			if (bounds.lo.x>bounds.hi.x || bounds.lo.y>bounds.hi.y) {
				DEBUG_CRASH(("Incorrect bounds calculation. Logic error, fix me. jba."));
				continue;
			}
#endif
			m_zoneBlocks[xBlock][yBlock].setInteractsWithBridge(false);
			for( j=bounds.lo.y; j<=bounds.hi.y; j++ )	{
				for( i=bounds.lo.x; i<=bounds.hi.x; i++ )	{
					PathfindCell *cell = &map[i][j];
					cell->setZone(0);

					if (i>bounds.lo.x) {
						if (map[i][j].getType() == map[i-1][j].getType()) {
							applyZone(map[i][j], map[i-1][j], zoneEquivalency, m_maxZone);
						}
					}
					if (j>bounds.lo.y) {
						if (map[i][j].getType() == map[i][j-1].getType()) {
							applyZone(map[i][j], map[i][j-1], zoneEquivalency, m_maxZone);
						}
					}
					if (cell->getZone()==0) {
						cell->setZone(m_maxZone);
						m_maxZone++;
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
						if (m_maxZone>= maxZones) {
							DEBUG_CRASH(("Ran out of pathfind zones.  SERIOUS ERROR! jba."));
							break;
						}
#endif
					}
					if (cell->getConnectLayer() > LAYER_GROUND) {
 						m_zoneBlocks[xBlock][yBlock].setInteractsWithBridge(true);
					}

				}
			}
 		}
	}

	Int totalZones = m_maxZone;

	// Collapse in ascending order: a non-root's lower parent has already
	// received its final dense zone number, even for a multilevel chain.
	m_maxZone = 1;
	Int collapsedZones[maxZones];
	collapsedZones[0] = 0;
	for (i=1; i<totalZones; i++) {
		Int zone = zoneEquivalency[i];
		if (zone == i) {
			collapsedZones[i] = m_maxZone;
			++m_maxZone;
		} else {
			collapsedZones[i] = collapsedZones[zone];
		}
	}

	// Now map the zones in the map back into the collapsed zones.
	for( j=globalBounds.lo.y; j<=globalBounds.hi.y; j++ ) {
		for( i=globalBounds.lo.x; i<=globalBounds.hi.x; i++ ) {
			PathfindCell &cell = map[i][j];
			cell.setZone(collapsedZones[cell.getZone()]);
		}
	}
	
	for (i=0; i<=LAYER_LAST; i++) {
		PathfindLayer &r_thisLayer = layers[i];

		Int zone = collapsedZones[r_thisLayer.getZone()];
		if (zone == 0) {
			zone = m_maxZone;
			m_maxZone++;
		}

		r_thisLayer.setZone( zone );
		r_thisLayer.applyZone();

		if (!r_thisLayer.isUnused() && !r_thisLayer.isDestroyed()) {
			ICoord2D ndx;
			r_thisLayer.getStartCellIndex(&ndx);
			setBridge(ndx.x, ndx.y, true);
			r_thisLayer.getEndCellIndex(&ndx);
			setBridge(ndx.x, ndx.y, true);
		}
	}

	allocateZones();

	for (xBlock=0; xBlock<xCount; xBlock++) {
		for (yBlock=0; yBlock<yCount; yBlock++) {
			IRegion2D bounds;
			bounds.lo.x = globalBounds.lo.x + xBlock*ZONE_BLOCK_SIZE;
			bounds.lo.y = globalBounds.lo.y + yBlock*ZONE_BLOCK_SIZE;
			bounds.hi.x = bounds.lo.x + ZONE_BLOCK_SIZE - 1; // bounds are inclusive.
			bounds.hi.y = bounds.lo.y + ZONE_BLOCK_SIZE - 1; // bounds are inclusive.

			if (bounds.hi.x > globalBounds.hi.x)
				bounds.hi.x = globalBounds.hi.x;

			if (bounds.hi.y > globalBounds.hi.y)
				bounds.hi.y = globalBounds.hi.y;
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
			if (bounds.lo.x>bounds.hi.x || bounds.lo.y>bounds.hi.y) {
				DEBUG_CRASH(("Incorrect bounds calculation. Logic error, fix me. jba."));
				continue;
			}
#endif
			m_zoneBlocks[xBlock][yBlock].blockCalculateZones(map, layers, bounds);
		}
	}

	// Determine water/ground equivalent zones, and ground/cliff equivalent zones.
	for (i=0; i<m_zonesAllocated; i++) {
		m_groundCliffZones[i] = i;
		m_groundWaterZones[i] = i;
		m_groundRubbleZones[i] = i;
		m_terrainZones[i] = i;
		m_crusherZones[i] = i;
		m_hierarchicalZones[i] = i;
	}

	for( j=globalBounds.lo.y; j<=globalBounds.hi.y; j++ ) {
		for( i=globalBounds.lo.x; i<=globalBounds.hi.x; i++ ) {
			PathfindCell &r_thisCell = map[i][j];

			if ( (r_thisCell.getConnectLayer() > LAYER_GROUND) &&
				(r_thisCell.getType() == PathfindCell::CELL_CLEAR) ) {
				PathfindLayer *layer = layers + r_thisCell.getConnectLayer();
#if defined(_WIN64)
				mergeZoneRoots(zoneRepresentative(m_hierarchicalZones, r_thisCell.getZone()),
					zoneRepresentative(m_hierarchicalZones, layer->getZone()), m_hierarchicalZones, m_maxZone);
#else
				resolveZones(r_thisCell.getZone(), layer->getZone(), m_hierarchicalZones, m_maxZone);
#endif
			}

			if ( i > globalBounds.lo.x && r_thisCell.getZone() != map[i-1][j].getZone() ) {
				const PathfindCell &r_leftCell = map[i-1][j];

#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
				if (r_thisCell.getType() == r_leftCell.getType()) {
					applyZone(r_thisCell, r_leftCell, m_hierarchicalZones, m_maxZone);
				}
				if (waterGround(r_thisCell, r_leftCell)) {
					applyZone(r_thisCell, r_leftCell, m_groundWaterZones, m_maxZone);
				}
				if (groundRubble(r_thisCell, r_leftCell)) {
					applyZone(r_thisCell, r_leftCell, m_groundRubbleZones, m_maxZone);
				}
				if (groundCliff(r_thisCell, r_leftCell)) {
					applyZone(r_thisCell, r_leftCell, m_groundCliffZones, m_maxZone);
				}
				if (terrain(r_thisCell, r_leftCell)) {
					applyZone(r_thisCell, r_leftCell, m_terrainZones, m_maxZone);
				}
				if (crusherGround(r_thisCell, r_leftCell)) {
					applyZone(r_thisCell, r_leftCell, m_crusherZones, m_maxZone);
				}
#else
				//if this is true, skip all the ones below
				if (r_thisCell.getType() == r_leftCell.getType())
					applyZone(r_thisCell, r_leftCell, m_hierarchicalZones, m_maxZone);
				else {
					Bool notTerrainOrCrusher = TRUE; // if this is false, skip the if-else-ladder below

					if (terrain(r_thisCell, r_leftCell)) {
						applyZone(r_thisCell, r_leftCell, m_terrainZones, m_maxZone);
						notTerrainOrCrusher = FALSE;
					}

					if (crusherGround(r_thisCell, r_leftCell)) {
						applyZone(r_thisCell, r_leftCell, m_crusherZones, m_maxZone);
						notTerrainOrCrusher = FALSE;
					}

					if ( notTerrainOrCrusher ) {
						if (waterGround(r_thisCell, r_leftCell))
							applyZone(r_thisCell, r_leftCell, m_groundWaterZones, m_maxZone);
						else if (groundRubble(r_thisCell, r_leftCell))
							applyZone(r_thisCell, r_leftCell, m_groundRubbleZones, m_maxZone);
						else if (groundCliff(r_thisCell, r_leftCell))
							applyZone(r_thisCell, r_leftCell, m_groundCliffZones, m_maxZone);
					}

				}
#endif

			}

			if (j>globalBounds.lo.y && r_thisCell.getZone()!=map[i][j-1].getZone()) {
				const PathfindCell &r_topCell = map[i][j-1];

#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
				if (r_thisCell.getType() == r_topCell.getType()) {
					applyZone(r_thisCell, r_topCell, m_hierarchicalZones, m_maxZone);
				}
				if (waterGround(r_thisCell, r_topCell)) {
					applyZone(r_thisCell, r_topCell, m_groundWaterZones, m_maxZone);
				}
				if (groundRubble(r_thisCell, r_topCell)) {
					applyZone(r_thisCell, r_topCell, m_groundRubbleZones, m_maxZone);
				}
				if (groundCliff(r_thisCell, r_topCell)) {
					applyZone(r_thisCell, r_topCell, m_groundCliffZones, m_maxZone);
				}
				if (terrain(r_thisCell, r_topCell)) {
					applyZone(r_thisCell, r_topCell, m_terrainZones, m_maxZone);
				}
				if (crusherGround(r_thisCell, r_topCell)) {
					applyZone(r_thisCell, r_topCell, m_crusherZones, m_maxZone);
				}
#else
				//if this is true, skip all the ones below
				if (r_thisCell.getType() == r_topCell.getType())
					applyZone(r_thisCell, r_topCell, m_hierarchicalZones, m_maxZone);
				else {
					Bool notTerrainOrCrusher = TRUE; // if this is false, skip the if-else-ladder below

					if (terrain(r_thisCell, r_topCell)) {
						applyZone(r_thisCell, r_topCell, m_terrainZones, m_maxZone);
						notTerrainOrCrusher = FALSE;
					}

					if (crusherGround(r_thisCell, r_topCell)) {
						applyZone(r_thisCell, r_topCell, m_crusherZones, m_maxZone);
						notTerrainOrCrusher = FALSE;
					}

					if (notTerrainOrCrusher) {
						if (waterGround(r_thisCell, r_topCell))
							applyZone(r_thisCell, r_topCell, m_groundWaterZones, m_maxZone);
						else if (groundRubble(r_thisCell, r_topCell))
							applyZone(r_thisCell, r_topCell, m_groundRubbleZones, m_maxZone);
						else if (groundCliff(r_thisCell, r_topCell))
							applyZone(r_thisCell, r_topCell, m_groundCliffZones, m_maxZone);
					}

				}
#endif

			}

		}
	}

	//FLATTEN HIERARCHICAL ZONES
	for (i=1; i<m_maxZone; i++) {
		Int zone = m_hierarchicalZones[i];
		m_hierarchicalZones[i] = m_hierarchicalZones[zone];
#if defined(_WIN64)
		// Every non-root points to a smaller zone. Its parent is already
		// materialized by this ascending pass, just as for the hierarchy.
		m_groundCliffZones[i] = m_groundCliffZones[m_groundCliffZones[i]];
		m_groundWaterZones[i] = m_groundWaterZones[m_groundWaterZones[i]];
		m_groundRubbleZones[i] = m_groundRubbleZones[m_groundRubbleZones[i]];
		m_terrainZones[i] = m_terrainZones[m_terrainZones[i]];
		m_crusherZones[i] = m_crusherZones[m_crusherZones[i]];
#endif
	}

	// The temporary block equivalence and collapse tables are no longer
	// live. Reuse them for inverse lists, without growing the owner stack.
	flattenZones(m_groundCliffZones, m_hierarchicalZones, m_maxZone, zoneEquivalency, collapsedZones, maxZones);
	flattenZones(m_groundWaterZones, m_hierarchicalZones, m_maxZone, zoneEquivalency, collapsedZones, maxZones);
	flattenZones(m_groundRubbleZones, m_hierarchicalZones, m_maxZone, zoneEquivalency, collapsedZones, maxZones);
	flattenZones(m_terrainZones, m_hierarchicalZones, m_maxZone, zoneEquivalency, collapsedZones, maxZones);
	flattenZones(m_crusherZones, m_hierarchicalZones, m_maxZone, zoneEquivalency, collapsedZones, maxZones);

#ifdef DEBUG_QPF
#if defined(DEBUG_LOGGING)
	QueryPerformanceCounter((LARGE_INTEGER *)&endTime64);
	timeToUpdate = ((double)(endTime64-startTime64) / (double)(freq64));

	if ( updateSamples < 400 ) {
		averageTimeToUpdate = ((averageTimeToUpdate * updateSamples) + timeToUpdate) / (updateSamples + 1.0f);
		updateSamples++;
		DEBUG_LOG(("computing...: %f", averageTimeToUpdate));
	}
	else if ( updateSamples == 400 ) {
		DEBUG_LOG((" =============DONE============= Average time to calculate zones: %f", averageTimeToUpdate));
		DEBUG_LOG(("                                           Percent of baseline : %f", averageTimeToUpdate/0.003335f));
		updateSamples = 777;
	}

#endif
#endif
#if defined(RTS_DEBUG)
	if (TheGlobalData->m_debugAI == AI_DEBUG_ZONES)
	{
		extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);
		RGBColor color;
		memset(&color, 0, sizeof(Color));
		addIcon(nullptr, 0, 0, color);
		for( j=0; j<globalBounds.hi.y; j++ )	{
			for( i=0; i<globalBounds.hi.x; i++ )	{
				Int zone = map[i][j].getZone();
				zone = m_hierarchicalZones[zone];

				color.blue = (zone%3) * 0.5f;
				zone = zone/3;
				color.green = (zone%3) * 0.5f;
				zone = zone/3;
				color.red = (zone%3) * 0.5;
				Coord3D pos;
				pos.x = ((Real)i + 0.5f) * PATHFIND_CELL_SIZE_F;
				pos.y = ((Real)j + 0.5f) * PATHFIND_CELL_SIZE_F;
				pos.z = TheTerrainLogic->getLayerHeight( pos.x, pos.y, map[i][j].getLayer() ) + 0.5f;
				addIcon(&pos, PATHFIND_CELL_SIZE_F*0.8f, 500, color);
			}
		}
	}
#endif
	m_nextFrameToCalculateZones = 0xffffffff;
}

/**
 * Update zones where a structure has been added or removed.
 * This can be done by just updating the equivalency arrays, without rezoning the map..
 */
void PathfindZoneManager::updateZonesForModify(PathfindCell **map, PathfindLayer layers[], const IRegion2D &structureBounds, const IRegion2D &globalBounds )
{

#ifdef DEBUG_QPF
#if defined(DEBUG_LOGGING)
	__int64 startTime64;
	double timeToUpdate=0.0f;
	__int64 endTime64,freq64;
	QueryPerformanceFrequency((LARGE_INTEGER *)&freq64);
	QueryPerformanceCounter((LARGE_INTEGER *)&startTime64);
#endif
#endif
	IRegion2D bounds = structureBounds;
	bounds.hi.x++;
	bounds.hi.y++;
	if (bounds.hi.x > globalBounds.hi.x) {
		bounds.hi.x = globalBounds.hi.x;
	}
	if (bounds.hi.y > globalBounds.hi.y) {
		bounds.hi.y = globalBounds.hi.y;
	}

	Int xBlock, yBlock;
	for (xBlock = 0; xBlock<m_zoneBlockExtent.x; xBlock++) {
		for (yBlock=0; yBlock<m_zoneBlockExtent.y; yBlock++) {
			IRegion2D blockBounds;
			blockBounds.lo.x = globalBounds.lo.x + xBlock*ZONE_BLOCK_SIZE;
			blockBounds.lo.y = globalBounds.lo.y + yBlock*ZONE_BLOCK_SIZE;
			blockBounds.hi.x = blockBounds.lo.x + ZONE_BLOCK_SIZE - 1; // blockBounds are inclusive.
			blockBounds.hi.y = blockBounds.lo.y + ZONE_BLOCK_SIZE - 1; // blockBounds are inclusive.
			if (blockBounds.hi.x > bounds.hi.x) {
				blockBounds.hi.x = bounds.hi.x;
			}
			if (blockBounds.hi.y > bounds.hi.y) {
				blockBounds.hi.y = bounds.hi.y;
			}
			if (blockBounds.lo.x < bounds.lo.x) {
				blockBounds.lo.x = bounds.lo.x;
			}
			if (blockBounds.lo.y < bounds.lo.y) {
				blockBounds.lo.y = bounds.lo.y;
			}
			if (blockBounds.lo.x>blockBounds.hi.x || blockBounds.lo.y>blockBounds.hi.y) {
				continue;
			}
			m_zoneBlocks[xBlock][yBlock].setInteractsWithBridge(false);
			Int i, j;
			for( j=blockBounds.lo.y; j<=blockBounds.hi.y; j++ )	{
				for( i=blockBounds.lo.x; i<=blockBounds.hi.x; i++ )	{
					PathfindCell *cell = &map[i][j];
					if (cell->getZone()!=UNINITIALIZED_ZONE) continue;

					if (i>blockBounds.lo.x) {
						if (map[i][j].getType() == map[i-1][j].getType()) {
							cell->setZone(map[i-1][j].getZone());
							if (cell->getZone()!=UNINITIALIZED_ZONE) continue;
						}
					}
					if (j>blockBounds.lo.y) {
						if (cell->getType() == map[i][j-1].getType()) {
							cell->setZone(map[i][j-1].getZone());
							if (cell->getZone()!=UNINITIALIZED_ZONE) continue;
						}
						if (i<blockBounds.hi.x) {
							if (typesMatch(*cell, map[i+1][j-1]) &&
									typesMatch(*cell, map[i+1][j])) {
								cell->setZone(map[i+1][j-1].getZone());
								if (cell->getZone()!=UNINITIALIZED_ZONE) continue;
							}
						}
					}
				}
			}
			for( j=blockBounds.hi.y; j>=blockBounds.lo.y; j-- )	{
				for( i=blockBounds.hi.x; i>=blockBounds.lo.x; i-- )	{
					PathfindCell *cell = &map[i][j];
					if (cell->getZone()!=UNINITIALIZED_ZONE) continue;
					if (i<blockBounds.hi.x) {
						if (map[i][j].getType() == map[i+1][j].getType()) {
							cell->setZone(map[i+1][j].getZone());
							if (cell->getZone()!=UNINITIALIZED_ZONE) continue;
						}
					}
					if (j<blockBounds.hi.y) {
						if (cell->getType() == map[i][j+1].getType()) {
							cell->setZone(map[i][j+1].getZone());
							if (cell->getZone()!=UNINITIALIZED_ZONE) continue;
						}
						if (i<blockBounds.hi.x) {
							if (typesMatch(*cell, map[i+1][j+1]) &&
									typesMatch(*cell, map[i+1][j])) {
								cell->setZone(map[i+1][j+1].getZone());
								if (cell->getZone()!=UNINITIALIZED_ZONE) continue;
							}
						}
					}
				}
			}
		}
	}
#ifdef DEBUG_QPF
#if defined(DEBUG_LOGGING)
	QueryPerformanceCounter((LARGE_INTEGER *)&endTime64);
	timeToUpdate = ((double)(endTime64-startTime64) / (double)(freq64));
#endif
#endif
#if defined(RTS_DEBUG)
	if (TheGlobalData->m_debugAI==AI_DEBUG_ZONES)
	{
		extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);
		RGBColor color;
		memset(&color, 0, sizeof(Color));
		addIcon(nullptr, 0, 0, color);
		Int i, j;
		for( j=0; j<globalBounds.hi.y; j++ )	{
			for( i=0; i<globalBounds.hi.x; i++ )	{
				Int zone = map[i][j].getZone();
				//zone = m_terrainZones[zone];
				zone = m_hierarchicalZones[zone];

				color.blue = (zone%3) * 0.5f;
				zone = zone/3;
				color.green = (zone%3) * 0.5f;
				zone = zone/3;
				color.red = (zone%3) * 0.5;
				Coord3D pos;
				pos.x = ((Real)i + 0.5f) * PATHFIND_CELL_SIZE_F;
				pos.y = ((Real)j + 0.5f) * PATHFIND_CELL_SIZE_F;
				pos.z = TheTerrainLogic->getLayerHeight( pos.x, pos.y, map[i][j].getLayer() ) + 0.5f;
				addIcon(&pos, PATHFIND_CELL_SIZE_F*0.8f, 200, color);
			}
		}
	}
#endif

}

//
// Clear the passable flags.
//
void PathfindZoneManager::clearPassableFlags()
{	Int blockX;
	Int blockY;
	for (blockX = 0; blockX<m_zoneBlockExtent.x; blockX++) {
		for (blockY = 0; blockY<m_zoneBlockExtent.y; blockY++) {
			m_zoneBlocks[blockX][blockY].setPassable(false);
		}
	}
}

//
// Set the passable flags.
//
void PathfindZoneManager::setAllPassable()
{	Int blockX;
	Int blockY;
	for (blockX = 0; blockX<m_zoneBlockExtent.x; blockX++) {
		for (blockY = 0; blockY<m_zoneBlockExtent.y; blockY++) {
			m_zoneBlocks[blockX][blockY].setPassable(true);
		}
	}
}

//
// Set the passable flag for the block at this location.
//
void PathfindZoneManager::setPassable(Int cellX, Int cellY, Bool passable)
{
	Int blockX = cellX/ZONE_BLOCK_SIZE;
	Int blockY = cellY/ZONE_BLOCK_SIZE;

	if (blockX<0 || blockX>=m_zoneBlockExtent.x) {
		DEBUG_CRASH(("Invalid block."));
		return;
	}
	if (blockY<0 || blockY>=m_zoneBlockExtent.y) {
		DEBUG_CRASH(("Invalid block."));
		return;
	}
	m_zoneBlocks[blockX][blockY].setPassable(passable);
}

//
// Get the passable flag for the block at this location.
//
Bool PathfindZoneManager::isPassable(Int cellX, Int cellY) const
{
	Int blockX = cellX/ZONE_BLOCK_SIZE;
	Int blockY = cellY/ZONE_BLOCK_SIZE;

	if (blockX<0 || blockX>=m_zoneBlockExtent.x) {
		DEBUG_CRASH(("Invalid block."));
		return false;
	}
	if (blockY<0 || blockY>=m_zoneBlockExtent.y) {
		DEBUG_CRASH(("Invalid block."));
		return false;
	}
	return m_zoneBlocks[blockX][blockY].isPassable();
}

//
// Get the passable flag for the block at this location.
//
Bool PathfindZoneManager::clipIsPassable(Int cellX, Int cellY) const
{
	Int blockX = cellX/ZONE_BLOCK_SIZE;
	Int blockY = cellY/ZONE_BLOCK_SIZE;

	if (blockX<0 || blockX>=m_zoneBlockExtent.x) {
		return false;
	}
	if (blockY<0 || blockY>=m_zoneBlockExtent.y) {
		return false;
	}
	return m_zoneBlocks[blockX][blockY].isPassable();
}

//
// Set the bridge flag for the block at this location.
//
void PathfindZoneManager::setBridge(Int cellX, Int cellY, Bool bridge)
{
	Int blockX = cellX/ZONE_BLOCK_SIZE;
	Int blockY = cellY/ZONE_BLOCK_SIZE;

	if (blockX<0 || blockX>=m_zoneBlockExtent.x) {
		// DEBUG_CRASH(("Invalid block."));  Bridges can be off the playable grid, so don't crash. jba.
		return;
	}
	if (blockY<0 || blockY>=m_zoneBlockExtent.y) {
		// DEBUG_CRASH(("Invalid block."));  Bridges can be off the playable grid, so don't crash. jba.
		return;
	}
	m_zoneBlocks[blockX][blockY].setInteractsWithBridge(bridge);
}


//
// Set the bridge flag for the block at this location.
//
Bool PathfindZoneManager::interactsWithBridge(Int cellX, Int cellY) const
{
	Int blockX = cellX/ZONE_BLOCK_SIZE;
	Int blockY = cellY/ZONE_BLOCK_SIZE;

	if (blockX<0 || blockX>=m_zoneBlockExtent.x) {
		DEBUG_CRASH(("Invalid block."));
		return false;
	}
	if (blockY<0 || blockY>=m_zoneBlockExtent.y) {
		DEBUG_CRASH(("Invalid block."));
		return false;
	}
	return m_zoneBlocks[blockX][blockY].getInteractsWithBridge();
}


//
// Return the zone at this location.
//
zoneStorageType PathfindZoneManager::getBlockZone(LocomotorSurfaceTypeMask acceptableSurfaces, Bool crusher,Int cellX, Int cellY, PathfindCell **map) const
{
	PathfindCell *cell = &(map[cellX][cellY]);
	Int blockX = cellX/ZONE_BLOCK_SIZE;
	Int blockY = cellY/ZONE_BLOCK_SIZE;

	if (blockX<0 || blockX>=m_zoneBlockExtent.x) {
		DEBUG_CRASH(("Invalid block."));
		return 0;
	}
	if (blockY<0 || blockY>=m_zoneBlockExtent.y) {
		DEBUG_CRASH(("Invalid block."));
		return 0;
	}
	zoneStorageType zone =  m_zoneBlocks[blockX][blockY].getEffectiveZone(acceptableSurfaces, crusher, cell->getZone());
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
	if (zone > m_maxZone) {
#else
	if (zone >= m_maxZone) {
#endif
		DEBUG_CRASH(("Invalid zone."));
		return UNINITIALIZED_ZONE;
	}
	return zone;
}

//
// Return the zone at this location.
//
zoneStorageType PathfindZoneManager::getEffectiveTerrainZone(zoneStorageType zone) const
{
	return m_hierarchicalZones[m_terrainZones[zone]];
}

//
// Return the zone at this location.
//
zoneStorageType PathfindZoneManager::getEffectiveZone( LocomotorSurfaceTypeMask acceptableSurfaces,
																										Bool crusher, zoneStorageType zone) const
{
	//DEBUG_ASSERTCRASH(zone, ("Zone not set"));
	if (zone>m_maxZone) {
		DEBUG_CRASH(("Invalid zone"));
		return (0);
	}
	if (zone>m_maxZone) {
		DEBUG_CRASH(("Invalid zone"));
		return (0);
	}
	if (acceptableSurfaces&LOCOMOTORSURFACE_AIR) return 1; // air is all zone 1.

	if ( (acceptableSurfaces&LOCOMOTORSURFACE_GROUND) &&
			(acceptableSurfaces&LOCOMOTORSURFACE_WATER) &&
			(acceptableSurfaces&LOCOMOTORSURFACE_CLIFF)) {
		// Locomotors can go on ground, water & cliff, so all is zone 1.
		return 1;
	}

	if (crusher) {
		zone = m_crusherZones[zone];
	}

	if ( (acceptableSurfaces&LOCOMOTORSURFACE_GROUND) &&
			(acceptableSurfaces&LOCOMOTORSURFACE_CLIFF)) {
		// Locomotors can go on ground & cliff, so use the ground cliff combiner.
		zone = m_groundCliffZones[zone];
		return zone;
	}

	if ( (acceptableSurfaces&LOCOMOTORSURFACE_GROUND) &&
			(acceptableSurfaces&LOCOMOTORSURFACE_WATER)) {
		// Locomotors can go on ground & water, so use the ground water combiner.
		zone = m_groundWaterZones[zone];
		return zone;
	}

	if ( (acceptableSurfaces&LOCOMOTORSURFACE_GROUND) &&
			(acceptableSurfaces&LOCOMOTORSURFACE_RUBBLE)) {
		// Locomotors can go on ground & rubble, so use the ground rubble combiner.
		zone = m_groundRubbleZones[zone];
		return zone;
	}

	if ( (acceptableSurfaces&LOCOMOTORSURFACE_CLIFF) &&
			(acceptableSurfaces&LOCOMOTORSURFACE_WATER)) {
		// Locomotors can go on ground & cliff, so use the ground cliff combiner.
		DEBUG_CRASH(("Cliff water only locomotor sets not supported yet."));
	}
	zone = m_hierarchicalZones[zone];

	return zone;
}
//-------------------- PathfindLayer ----------------------------------------
PathfindLayer::PathfindLayer() : m_blockOfMapCells(nullptr), m_layerCells(nullptr), m_bridge(nullptr),
m_destroyed(FALSE),
m_height(0),
m_width(0),
m_xOrigin(0),
m_yOrigin(0),
m_zone(0)
{
	m_startCell.x = -1;
	m_startCell.y = -1;
	m_endCell.x = -1;
	m_endCell.y = -1;
}

PathfindLayer::~PathfindLayer()
{
	reset();
}

/**
 * Returns true if the layer is available for use.
 */
void PathfindLayer::reset()
{
	m_bridge = nullptr;
	if (m_layerCells) {
		Int i, j;
		for (i=0; i<m_width; i++) {
			for (j=0; j<m_height; j++) {
				PathfindCell *cell = &m_layerCells[i][j];
				cell->reset();
			}
		}
		delete [] m_layerCells;
		m_layerCells = nullptr;
	}

	delete [] m_blockOfMapCells;
	m_blockOfMapCells = nullptr;

	m_width = 0;
	m_height = 0;
	m_xOrigin = 0;
	m_yOrigin = 0;
	m_startCell.x = -1;
	m_startCell.y = -1;
	m_endCell.x = -1;
	m_endCell.y = -1;
	m_layer = LAYER_GROUND;
}

/**
 * Returns true if the layer is available for use.
 */
Bool PathfindLayer::isUnused()
{
	// Special case - wall layer is built from not a bridge.  jba.
	if (m_layer == LAYER_WALL && m_width>0) return false;

	if (m_bridge==nullptr) return true;
	return false;
}



/**
 * Draws debug cell info.
 */
#if defined(RTS_DEBUG)
void PathfindLayer::doDebugIcons() {
	if (isUnused()) return;
	extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);
	// render AI debug information
	{
		Coord3D topLeftCorner;
		RGBColor color;
		color.red = color.green = color.blue = 0;
		Coord3D center;
		center.x = (m_xOrigin+m_width/2)*PATHFIND_CELL_SIZE_F;
		center.y = (m_yOrigin+m_height/2)*PATHFIND_CELL_SIZE_F;
		center.z = 0;
		Real bridgeHeight = TheTerrainLogic->getLayerHeight(center.x , center.y, m_layer);
		if (m_layer == LAYER_WALL) {
			bridgeHeight = TheAI->pathfinder()->getWallHeight();
		}
		static Int flash = 0;
		flash--;
		if (flash<1) flash = 20;
		if (flash < 10) return;
		Bool showCells = TheGlobalData->m_debugAI==AI_DEBUG_CELLS;
		// show the pathfind grid
		for( int j=0; j<m_height; j++ )
		{
			topLeftCorner.y = (Real)(j+m_yOrigin) * PATHFIND_CELL_SIZE_F;

			for( int i=0; i<m_width; i++ )
			{
				topLeftCorner.x = (Real)(i+m_xOrigin) * PATHFIND_CELL_SIZE_F;

				color.red = color.green = color.blue = 0;
				Bool empty = false;
				Real size = 0.4f;
				const PathfindCell *cell = &m_layerCells[i][j];
				if (cell)
				{
					if (cell->getConnectLayer()==LAYER_GROUND) {
							color.green = 1;
							color.blue = 1;
							empty = false;
					}	else if (cell->getType() == PathfindCell::CELL_IMPASSABLE) {
							color.red = color.green = color.blue = 1;
							size = 0.2f;
							empty = false;
					}	else if (cell->getType() == PathfindCell::CELL_BRIDGE_IMPASSABLE) {
							color.blue = color.red = 1;
							empty = false;
					}	else if (cell->getType() == PathfindCell::CELL_CLIFF) {
							color.red = 1;
							empty = false;
					}	else {
							size = 0.2f;
					}
				}
				if (showCells) {
					empty = true;
					color.red = color.green = color.blue = 0;
					if (empty && cell) {
						if (cell->getFlags()!=PathfindCell::NO_UNITS) {
							empty = false;
							if (cell->getFlags() == PathfindCell::UNIT_GOAL) {
								color.red = 1;
							}	else if (cell->getFlags() == PathfindCell::UNIT_PRESENT_FIXED) {
								color.green = color.blue = color.red = 1;
							}	else if (cell->getFlags() == PathfindCell::UNIT_PRESENT_MOVING) {
								color.green = 1;
							}	else {
								color.green = color.red = 1;
							}
						}
					}
				}
				if (!empty) {
					Coord3D loc;
					loc.x = topLeftCorner.x + PATHFIND_CELL_SIZE_F/2.0f;
					loc.y = topLeftCorner.y + PATHFIND_CELL_SIZE_F/2.0f;
					loc.z = bridgeHeight;
					addIcon(&loc, PATHFIND_CELL_SIZE_F*size, 99, color);
				}
			}
		}

	}
}
#endif

/**
 * Sets the bridge & layer number for a layer.
 */
Bool PathfindLayer::init(Bridge *theBridge, PathfindLayerEnum layer)
{
	if (m_bridge!=nullptr) return false;
	m_bridge = theBridge;
	m_layer = layer;
	m_destroyed = false;
	return true;
}

/**
 * Allocates the pathfind cells for the bridge layer.
 */
void PathfindLayer::allocateCells(const IRegion2D *extent)
{
	if (m_bridge == nullptr) return;
	Region2D bridgeBounds = *m_bridge->getBounds();
	Int maxX, maxY;
	m_xOrigin = REAL_TO_INT_FLOOR((bridgeBounds.lo.x-PATHFIND_CELL_SIZE/100)/PATHFIND_CELL_SIZE);
	m_yOrigin = REAL_TO_INT_FLOOR((bridgeBounds.lo.y-PATHFIND_CELL_SIZE/100)/PATHFIND_CELL_SIZE);
	m_width = 0;
	m_height = 0;
	maxX = REAL_TO_INT_CEIL((bridgeBounds.hi.x+PATHFIND_CELL_SIZE/100)/PATHFIND_CELL_SIZE);
	maxY = REAL_TO_INT_CEIL((bridgeBounds.hi.y+PATHFIND_CELL_SIZE/100)/PATHFIND_CELL_SIZE);
	// Pad with 1 extra;
	m_xOrigin--;
	m_yOrigin--;
	maxX++;
	maxY++;

	if (m_xOrigin < extent->lo.x) m_xOrigin = extent->lo.x;
	if (m_yOrigin < extent->lo.y) m_yOrigin = extent->lo.y;
	if (maxX > extent->hi.x) maxX = extent->hi.x;
	if (maxY > extent->hi.y) maxY = extent->hi.y;
	if (maxX <= m_xOrigin) return;
	if (maxY <= m_yOrigin) return;
	m_width = maxX - m_xOrigin;
	m_height = maxY - m_yOrigin;

	// Allocate cells.
	// pool[]ify
	m_blockOfMapCells = MSGNEW("PathfindMapCells") PathfindCell[m_width*m_height];
	m_layerCells = MSGNEW("PathfindMapCells") PathfindCellP[m_width];
	Int i;
	for (i=0; i<m_width; i++) {
		m_layerCells[i] = &m_blockOfMapCells[i*m_height];
	}
}

/**
 * Allocates the pathfind cells for the wall bridge layer.
 */
void PathfindLayer::allocateCellsForWallLayer(const IRegion2D *extent, ObjectID *wallPieces, Int numPieces)
{
	DEBUG_ASSERTCRASH(m_layer==LAYER_WALL, ("Wrong layer for wall."));
	if (m_layer != LAYER_WALL) return;
	Region2D bridgeBounds;

	Int i;
	Bool first = true;
	for (i=0; i<numPieces; i++) {
		Object *obj = TheGameLogic->findObjectByID(wallPieces[i]);
		Region2D objBounds;
		if (obj==nullptr) continue;
		obj->getGeometryInfo().get2DBounds(*obj->getPosition(), obj->getOrientation(), objBounds);
		if (first) {
			bridgeBounds = objBounds;
			first = false;
		} else {
			if (bridgeBounds.lo.x>objBounds.lo.x) bridgeBounds.lo.x = objBounds.lo.x;
			if (bridgeBounds.lo.y>objBounds.lo.y) bridgeBounds.lo.y = objBounds.lo.y;
			if (bridgeBounds.hi.x<objBounds.hi.x) bridgeBounds.hi.x = objBounds.hi.x;
			if (bridgeBounds.hi.y<objBounds.hi.y) bridgeBounds.hi.y = objBounds.hi.y;
		}
	}

	Int maxX, maxY;
	m_xOrigin = REAL_TO_INT_FLOOR((bridgeBounds.lo.x-PATHFIND_CELL_SIZE/100)/PATHFIND_CELL_SIZE);
	m_yOrigin = REAL_TO_INT_FLOOR((bridgeBounds.lo.y-PATHFIND_CELL_SIZE/100)/PATHFIND_CELL_SIZE);
	m_width = 0;
	m_height = 0;
	maxX = REAL_TO_INT_CEIL((bridgeBounds.hi.x+PATHFIND_CELL_SIZE/100)/PATHFIND_CELL_SIZE);
	maxY = REAL_TO_INT_CEIL((bridgeBounds.hi.y+PATHFIND_CELL_SIZE/100)/PATHFIND_CELL_SIZE);
	// Pad with 1 extra;
	m_xOrigin--;
	m_yOrigin--;
	maxX++;
	maxY++;

	if (m_xOrigin < extent->lo.x) m_xOrigin = extent->lo.x;
	if (m_yOrigin < extent->lo.y) m_yOrigin = extent->lo.y;
	if (maxX > extent->hi.x) maxX = extent->hi.x;
	if (maxY > extent->hi.y) maxY = extent->hi.y;
	if (maxX <= m_xOrigin) return;
	if (maxY <= m_yOrigin) return;
	m_width = maxX - m_xOrigin;
	m_height = maxY - m_yOrigin;

	// Allocate cells.
	m_blockOfMapCells = MSGNEW("PathfindMapCells") PathfindCell[m_width*m_height];
	m_layerCells = MSGNEW("PathfindMapCells") PathfindCellP[m_width];

	for (i=0; i<m_width; i++) {
		m_layerCells[i] = &m_blockOfMapCells[i*m_height];
	}
}

/**
 * Checks to see if a broken bridge connects 2 zones.
 */
Bool PathfindLayer::connectsZones(PathfindZoneManager *zm, const LocomotorSet& locoSet,
																	Int zone1, Int zone2)
{
	if (!m_destroyed) {
		return false;
	}
	Bool found1 = false;
	Bool found2 = false;
	Int i, j;
	for (i=0; i<m_width; i++) {
		for (j=0; j<m_height; j++) {
			PathfindCell *cell = &m_layerCells[i][j];
			if (cell->getConnectLayer()==LAYER_GROUND) {
					PathfindCell *groundCell = TheAI->pathfinder()->getCell(LAYER_GROUND, i+m_xOrigin, j+m_yOrigin);
					DEBUG_ASSERTCRASH(groundCell, ("Should have cell."));
					if (groundCell) {
						zoneStorageType zone = zm->getEffectiveZone(locoSet.getValidSurfaces(),
							true, groundCell->getZone());
						zone = zm->getEffectiveTerrainZone(zone);
						if (zone == zone1) found1 = true;
						if (zone == zone2) found2 = true;
					}
			}
		}
	}
	return found1 && found2;
}

/**
 * Classifies the pathfind cells for the bridge layer.
 */
void PathfindLayer::classifyCells()
{
	m_startCell.x = -1;
	m_startCell.y = -1;
	m_endCell.x = -1;
	m_endCell.y = -1;
	Int i, j;
	for (i=0; i<m_width; i++) {
		for (j=0; j<m_height; j++) {
			PathfindCell *cell = &m_layerCells[i][j];
			cell->setConnectLayer(LAYER_INVALID);
			cell->setLayer(m_layer);
			classifyLayerMapCell(i+m_xOrigin, j+m_yOrigin, cell, m_bridge);
		}
		BridgeInfo info;
		m_bridge->getBridgeInfo(&info);
		Coord3D bridgeDir = info.to;
		bridgeDir.x -= info.from.x;
		bridgeDir.y -= info.from.y;
		bridgeDir.z -= info.from.z;
		bridgeDir.normalize();
		bridgeDir.x *= PATHFIND_CELL_SIZE_F*0.7f;
		bridgeDir.y *= PATHFIND_CELL_SIZE_F*0.7f;

		m_startCell.x = REAL_TO_INT_FLOOR((info.from.x-bridgeDir.x) / PATHFIND_CELL_SIZE_F);
		m_startCell.y = REAL_TO_INT_FLOOR((info.from.y-bridgeDir.y) / PATHFIND_CELL_SIZE_F);
		m_endCell.x = REAL_TO_INT_FLOOR((info.to.x+bridgeDir.x) / PATHFIND_CELL_SIZE_F);
		m_endCell.y = REAL_TO_INT_FLOOR((info.to.y+bridgeDir.y) / PATHFIND_CELL_SIZE_F);
	}
	if (m_destroyed) {
		Int i, j;
		for (i=0; i<m_width; i++) {
			for (j=0; j<m_height; j++) {
				PathfindCell *cell = &m_layerCells[i][j];
				if (cell->getConnectLayer() == LAYER_GROUND) {
					PathfindCell *groundCell = TheAI->pathfinder()->getCell(LAYER_GROUND, i+m_xOrigin, j+m_yOrigin);
					DEBUG_ASSERTCRASH(groundCell, ("Should have cell."));
					if (groundCell) {
						DEBUG_ASSERTCRASH(groundCell->getConnectLayer()==m_layer, ("Should connect to this layer.jba."));
						groundCell->setConnectLayer(LAYER_INVALID); // disconnect it.
					}
				}
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
				cell->setType(PathfindCell::CELL_IMPASSABLE);
#else
				cell->setType(PathfindCell::CELL_BRIDGE_IMPASSABLE);
#endif
			}
		}
	}
}

/**
 * Classifies the pathfind cells for the wall bridge layer.
 */
void PathfindLayer::classifyWallCells(ObjectID *wallPieces, Int numPieces)
{
	DEBUG_ASSERTCRASH(m_layer==LAYER_WALL, ("Wrong layer for wall."));
	if (m_layer != LAYER_WALL) return;
	if (m_layerCells == nullptr) return;

	Int i, j;
	for (i=0; i<m_width; i++) {
		for (j=0; j<m_height; j++) {
			PathfindCell *cell = &m_layerCells[i][j];
			cell->setConnectLayer(LAYER_INVALID);
			cell->setLayer(m_layer);
			classifyWallMapCell(i+m_xOrigin, j+m_yOrigin, cell, wallPieces, numPieces);
			cell->setPinched(false);
		}
	}
	if (m_destroyed) {
		Int i, j;
		for (i=0; i<m_width; i++) {
			for (j=0; j<m_height; j++) {
				PathfindCell *cell = &m_layerCells[i][j];
				if (cell->getConnectLayer() == LAYER_GROUND) {
					PathfindCell *groundCell = TheAI->pathfinder()->getCell(LAYER_GROUND, i+m_xOrigin, j+m_yOrigin);
					DEBUG_ASSERTCRASH(groundCell, ("Should have cell."));
					if (groundCell) {
						DEBUG_ASSERTCRASH(groundCell->getConnectLayer()==m_layer, ("Should connect to this layer.jba."));
						groundCell->setConnectLayer(LAYER_INVALID); // disconnect it.
					}
				}
				cell->setType(PathfindCell::CELL_IMPASSABLE);
			}
		}
	}

	// Tighten up 1 cell.
	for (i=1; i<m_width-1; i++) {
		for (j=1; j<m_height-1; j++) {
			PathfindCell *cell = &m_layerCells[i][j];
			Int k, l;
			for (k=i-1; k<i+2; k++) {
				for (l=j-1; l<j+2; l++) {
					PathfindCell *adjacentCell = &m_layerCells[k][l];
					if (adjacentCell->getType() != PathfindCell::CELL_CLEAR) {
						cell->setPinched(true);
					}
				}
			}
		}
	}
	for (i=0; i<m_width; i++) {
		for (j=0; j<m_height; j++) {
			PathfindCell *cell = &m_layerCells[i][j];
			if (cell->getPinched() && cell->getType() == PathfindCell::CELL_CLEAR) {
				cell->setType(PathfindCell::CELL_CLIFF);
			}
			cell->setPinched(false);
		}
	}
}

/**
 * Relassifies the pathfind cells for the destroyed bridge layer.
 */
Bool PathfindLayer::setDestroyed(Bool destroyed)
{
	if (destroyed == m_destroyed) return false;

	m_destroyed = destroyed;
	classifyCells();

	return true;
}

/**
 * Copies m_zone into the zone for all the member cells.
 */
void PathfindLayer::applyZone()
{
	Int i, j;
	for (i=0; i<m_width; i++) {
		for (j=0; j<m_height; j++) {
			PathfindCell *cell = &m_layerCells[i][j];
			cell->setZone(m_zone);
		}
	}
}


/**
 * Return the bridge's object id.
 */
ObjectID PathfindLayer::getBridgeID()
{
	return m_bridge->peekBridgeInfo()->bridgeObjectID;
}

/**
 * Return the cell at the index location.
 */
PathfindCell *PathfindLayer::getCell(Int x, Int y)
{
	DEBUG_ASSERTCRASH(m_layerCells, ("no data in layer, why get cells?"));
	if (m_layerCells==nullptr) {
		return nullptr;
	}
	x -= m_xOrigin;
	y -= m_yOrigin;
	if (x<0 || x>=m_width) return nullptr;
	if (y<0 || y>=m_height) return nullptr;
	PathfindCell *cell = &m_layerCells[x][y];
	if (cell->getType() == PathfindCell::CELL_IMPASSABLE) {
		return nullptr; // Impassable cells are ignored.
	}
	return cell;
}


/**
 * Classify the given map cell as clear, or not, etc.
 */
void PathfindLayer::classifyLayerMapCell( Int i, Int j , PathfindCell *cell, Bridge *theBridge)
{
	Coord3D topLeftCorner, bottomRightCorner;

	topLeftCorner.y = (Real)j * PATHFIND_CELL_SIZE_F;
	bottomRightCorner.y = topLeftCorner.y + PATHFIND_CELL_SIZE_F;

	topLeftCorner.x = (Real)i * PATHFIND_CELL_SIZE_F;
	bottomRightCorner.x = topLeftCorner.x + PATHFIND_CELL_SIZE_F;


	Int bridgeCount = 0;
	Coord3D pt;
	if (theBridge->isPointOnBridge(&topLeftCorner) ) {
		bridgeCount++;
	}
	pt = topLeftCorner;
	pt.y = bottomRightCorner.y;
	if (theBridge->isPointOnBridge(&pt) ) {
		bridgeCount++;
	}
	if (theBridge->isPointOnBridge(&bottomRightCorner) ) {
		bridgeCount++;
	}
	pt = topLeftCorner;
	pt.x = bottomRightCorner.x;
	if (theBridge->isPointOnBridge(&pt) ) {
		bridgeCount++;
	}
	cell->reset();
	cell->setLayer(m_layer);
	cell->setType(PathfindCell::CELL_IMPASSABLE);
	if (bridgeCount == 4) {
		cell->setType(PathfindCell::CELL_CLEAR);
	} else {
		if (bridgeCount!=0) {
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
			cell->setType(PathfindCell::CELL_CLIFF); // it's off the bridge.
#else
			cell->setType(PathfindCell::CELL_BRIDGE_IMPASSABLE); // it's off the bridge.
#endif
		}

		// check against the end lines.

		Region2D cellBounds;
		cellBounds.lo.x = topLeftCorner.x;
		cellBounds.lo.y = topLeftCorner.y;
		cellBounds.hi.x = bottomRightCorner.x;
		cellBounds.hi.y = bottomRightCorner.y;

#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
		if (m_bridge->isCellOnEnd(&cellBounds)) {
			cell->setType(PathfindCell::CELL_CLEAR);
		}
		if (m_bridge->isCellOnSide(&cellBounds)) {
			cell->setType(PathfindCell::CELL_CLIFF);
		} else {
			if (m_bridge->isCellEntryPoint(&cellBounds)) {
				cell->setType(PathfindCell::CELL_CLEAR);
				cell->setConnectLayer(LAYER_GROUND);
				PathfindCell *groundCell = TheAI->pathfinder()->getCell(LAYER_GROUND, i, j );
				groundCell->setConnectLayer(cell->getLayer());
			}
		}
#else
		if (m_bridge->isCellOnSide(&cellBounds)) {
			cell->setType(PathfindCell::CELL_BRIDGE_IMPASSABLE);
		} else {
			if (m_bridge->isCellOnEnd(&cellBounds)) {
				cell->setType(PathfindCell::CELL_CLEAR);
			}
			if (m_bridge->isCellEntryPoint(&cellBounds)) {
				cell->setType(PathfindCell::CELL_CLEAR);
				cell->setConnectLayer(LAYER_GROUND);
				PathfindCell *groundCell = TheAI->pathfinder()->getCell(LAYER_GROUND, i, j );
				groundCell->setConnectLayer(cell->getLayer());
			}
		}
#endif
	}
	Coord3D center = topLeftCorner;
	center.x += PATHFIND_CELL_SIZE/2;
	center.y += PATHFIND_CELL_SIZE/2;
	if (cell->getType()!=PathfindCell::CELL_IMPASSABLE) {
		if (!(cell->getConnectLayer()==LAYER_GROUND) ) {
			// Check for bridge clearance.  If the ground isn't 1 pathfind cells below, mark impassable.
			Real groundHeight = TheTerrainLogic->getLayerHeight( center.x, center.y, LAYER_GROUND );
			Real bridgeHeight = theBridge->getBridgeHeight( &center, nullptr );
			if (groundHeight+LAYER_Z_CLOSE_ENOUGH_F > bridgeHeight) {
				PathfindCell *groundCell = TheAI->pathfinder()->getCell(LAYER_GROUND,i, j);
				if (!(groundCell->getType()==PathfindCell::CELL_OBSTACLE)) {
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
					groundCell->setType(PathfindCell::CELL_IMPASSABLE);
#else
					groundCell->setType(PathfindCell::CELL_BRIDGE_IMPASSABLE);
#endif
				}
			}
		}
	}
}


Bool PathfindLayer::isPointOnWall(ObjectID *wallPieces, Int numPieces, const Coord3D *pt)
{
	Int i;
	for (i=0; i<numPieces; i++) {
		Object *obj = TheGameLogic->findObjectByID(wallPieces[i]);
		if (obj==nullptr) continue;
		Real major = obj->getGeometryInfo().getMajorRadius();
		Real minor = (obj->getGeometryInfo().getGeomType() == GEOMETRY_SPHERE) ? obj->getGeometryInfo().getMajorRadius() : obj->getGeometryInfo().getMinorRadius();

		Real c = (Real)Cos(-obj->getOrientation());
		Real s = (Real)Sin(-obj->getOrientation());

		// convert to a delta relative to rect ctr
		Real ptx = pt->x - obj->getPosition()->x;
		Real pty = pt->y - obj->getPosition()->y;

		// inverse-rotate it to the right coord system
		Real ptx_new = (Real)fabs(ptx*c - pty*s);
		Real pty_new = (Real)fabs(ptx*s + pty*c);

		if (ptx_new <= major && pty_new <= minor)
		{
			return true;
		}
	}
	return false;
}


/**
 * Classify the given map cell as clear, or not, etc.
 */
void PathfindLayer::classifyWallMapCell( Int i, Int j , PathfindCell *cell, ObjectID *wallPieces, Int numPieces)
{
	Coord3D topLeftCorner, bottomRightCorner;

	topLeftCorner.y = (Real)j * PATHFIND_CELL_SIZE_F;
	bottomRightCorner.y = topLeftCorner.y + PATHFIND_CELL_SIZE_F;

	topLeftCorner.x = (Real)i * PATHFIND_CELL_SIZE_F;
	bottomRightCorner.x = topLeftCorner.x + PATHFIND_CELL_SIZE_F;


	Int bridgeCount = 0;
	Coord3D pt;
	if (isPointOnWall(wallPieces, numPieces, &topLeftCorner) ) {
		bridgeCount++;
	}
	pt = topLeftCorner;
	pt.y = bottomRightCorner.y;
	if (isPointOnWall(wallPieces, numPieces, &pt) ) {
		bridgeCount++;
	}
	if (isPointOnWall(wallPieces, numPieces, &bottomRightCorner) ) {
		bridgeCount++;
	}
	pt = topLeftCorner;
	pt.x = bottomRightCorner.x;
	if (isPointOnWall(wallPieces, numPieces, &pt) ) {
		bridgeCount++;
	}
	cell->reset();
	cell->setLayer(m_layer);
	cell->setType(PathfindCell::CELL_IMPASSABLE);
	if (bridgeCount == 4) {
		cell->setType(PathfindCell::CELL_CLEAR);
	} else {
		if (bridgeCount!=0) {
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
			cell->setType(PathfindCell::CELL_CLIFF); // it's off the bridge.
#else
			cell->setType(PathfindCell::CELL_BRIDGE_IMPASSABLE); // it's off the bridge.
#endif
		}

	}
}

//----------------------- Pathfinder ---------------------------------------

Int Pathfinder::findPathfindRequestMembership(ObjectID id) const
{
	UnsignedInt slot = HashPathfindRequestObjectID(id);
	for (UnsignedInt probe = 0; probe < PATHFIND_QUEUE_MEMBERSHIP_LEN; ++probe)
	{
		const PathfindRequestMembershipEntry &entry = m_pathfindRequestMembership[slot];
		if (entry.queueSlot == PATHFIND_QUEUE_MEMBERSHIP_EMPTY)
			return -1;
		if (entry.queueSlot >= 0 && entry.objectID == id)
			return static_cast<Int>(slot);
		slot = (slot + 1) & (PATHFIND_QUEUE_MEMBERSHIP_LEN - 1);
	}
	return -1;
}

Int Pathfinder::findPathfindRequestMembershipInsertSlot(ObjectID id) const
{
	UnsignedInt slot = HashPathfindRequestObjectID(id);
	for (UnsignedInt probe = 0; probe < PATHFIND_QUEUE_MEMBERSHIP_LEN; ++probe)
	{
		const PathfindRequestMembershipEntry &entry = m_pathfindRequestMembership[slot];
		if (entry.queueSlot == PATHFIND_QUEUE_MEMBERSHIP_EMPTY)
			return static_cast<Int>(slot);
		if (entry.objectID == id)
			return static_cast<Int>(slot);
		slot = (slot + 1) & (PATHFIND_QUEUE_MEMBERSHIP_LEN - 1);
	}
	return -1;
}

void Pathfinder::erasePathfindRequestMembership(ObjectID id, Int queueSlot)
{
	const Int membershipSlot = findPathfindRequestMembership(id);
	if (membershipSlot < 0)
		return;
	DEBUG_ASSERTCRASH(m_pathfindRequestMembership[membershipSlot].queueSlot == queueSlot,
		("Pathfind request membership points at the wrong FIFO slot."));
	// Close the linear-probing cluster instead of accumulating tombstones for
	// the lifetime of a long match.  The queue slot itself remains stable.
	m_pathfindRequestMembership[membershipSlot].objectID = INVALID_ID;
	m_pathfindRequestMembership[membershipSlot].queueSlot = PATHFIND_QUEUE_MEMBERSHIP_EMPTY;
	UnsignedInt slot = (static_cast<UnsignedInt>(membershipSlot) + 1) &
		(PATHFIND_QUEUE_MEMBERSHIP_LEN - 1);
	while (m_pathfindRequestMembership[slot].queueSlot != PATHFIND_QUEUE_MEMBERSHIP_EMPTY)
	{
		const PathfindRequestMembershipEntry entry = m_pathfindRequestMembership[slot];
		m_pathfindRequestMembership[slot].objectID = INVALID_ID;
		m_pathfindRequestMembership[slot].queueSlot = PATHFIND_QUEUE_MEMBERSHIP_EMPTY;
		if (entry.queueSlot >= 0)
		{
			const Int insertSlot = findPathfindRequestMembershipInsertSlot(entry.objectID);
			DEBUG_ASSERTCRASH(insertSlot >= 0,
				("Pathfind request membership cluster reinsertion failed."));
			if (insertSlot >= 0)
				m_pathfindRequestMembership[insertSlot] = entry;
		}
		slot = (slot + 1) & (PATHFIND_QUEUE_MEMBERSHIP_LEN - 1);
	}
}

void Pathfinder::resetPathfindRequestTracking()
{
	Int i;
	for (i = 0; i < PATHFIND_QUEUE_LEN; ++i)
		m_queuedPathfindRequests[i] = INVALID_ID;
	for (i = 0; i < PATHFIND_QUEUE_MEMBERSHIP_LEN; ++i)
	{
		m_pathfindRequestMembership[i].objectID = INVALID_ID;
		m_pathfindRequestMembership[i].queueSlot = PATHFIND_QUEUE_MEMBERSHIP_EMPTY;
	}
	m_queuePRHead = 0;
	m_queuePRTail = 0;
}

Pathfinder::Pathfinder() :
	m_map(nullptr),
	m_navigationRevision(1),
	m_directPathRequestToken(0),
	m_ordinaryPathRequestToken(0)
	#if !defined(_MSC_VER) || _MSC_VER >= 1300
	,m_directPathBatchContext(nullptr),
	m_ordinaryPathBatchContext(nullptr)
	#endif
{
	debugPath = nullptr;
	PathfindCellInfo::allocateCellInfos();
	reset();
}

Pathfinder::~Pathfinder()
{
	PathfindCellInfo::releaseCellInfos();
}

void Pathfinder::reset()
{
	#if !defined(_MSC_VER) || _MSC_VER >= 1300
	m_directPathBatchContext = nullptr;
	m_ordinaryPathBatchContext = nullptr;
	#endif
	markNavigationChanged();
	frameToShowObstacles = 0;
	#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
	s_pathfindQueueEnqueueCount = 0;
	s_pathfindQueueDuplicateCount = 0;
	s_pathfindQueueFullCount = 0;
	s_pathfindQueueDequeueCount = 0;
	s_pathfindQueueHighWater = 0;
	s_pathfindMapDeferCount = 0;
	s_pathfindZoneDeferCount = 0;
	s_pathfindStatsLastReportFrame = 0;
	s_pathfindCellInfoInUse = 0;
	s_pathfindCellInfoHighWater = 0;
	s_pathfindCellInfoAllocationFailureCount = 0;
	#endif
	ResetDirectPathRuntimeMetrics();
	ResetOrdinaryPathRuntimeMetrics();
	DEBUG_LOG(("Pathfind cell is %d bytes, PathfindCellInfo is %d bytes", sizeof(PathfindCell), sizeof(PathfindCellInfo)));

	delete [] m_blockOfMapCells;
	m_blockOfMapCells = nullptr;

	delete [] m_map;
	m_map = nullptr;

	Int i;
	for (i=0; i<=LAYER_LAST; i++) {
		m_layers[i].reset();
	}

	// reset the pathfind grid
	m_extent.lo.x=m_extent.lo.y=m_extent.hi.x=m_extent.hi.y=0;
	m_logicalExtent.lo.x=m_logicalExtent.lo.y=m_logicalExtent.hi.x=m_logicalExtent.hi.y=0;
	m_openList.reset();
	m_closedList.reset();

	m_ignoreObstacleID = INVALID_ID;
	m_isTunneling = false;

	m_moveAlliesDepth = 0;

	// pathfind grid cells have not been classified yet
	m_isMapReady = false;
	m_cumulativeCellsAllocated = 0;

	debugPathPos.x = 0.0f;
	debugPathPos.y = 0.0f;
	debugPathPos.z = 0.0f;

	deleteInstance(debugPath);
	debugPath = nullptr;

	m_frameToShowObstacles = 0;

	resetPathfindRequestTracking();
	m_directPathRequestToken = 0;
	m_ordinaryPathRequestToken = 0;

	m_numWallPieces = 0;
	for (i=0; i<MAX_WALL_PIECES; ++i)
	{
		m_wallPieces[i] = INVALID_ID;
	}

	if (TheAI && TheAI->getAiData()) {
		m_wallHeight = TheAI->getAiData()->m_wallHeight;
	}
	else
	{
		m_wallHeight = 0.0f;
	}
	m_zoneManager.reset();

#if RETAIL_COMPATIBLE_PATHFINDING
	s_useFixedPathfinding = false;
	s_forceCleanCells = false;
#endif

#if RTS_ZEROHOUR && RETAIL_COMPATIBLE_CRC
	m_classifyFenceZeroInit = false;
#endif
}

/**
 * Adds a piece of a wall.
 */
void Pathfinder::addWallPiece(Object *wallPiece)
{
	if (m_numWallPieces<MAX_WALL_PIECES-1) {
		markNavigationChanged();
		m_wallPieces[m_numWallPieces] = wallPiece->getID();
		m_numWallPieces++;
	}
}

/**
 * Removes a piece of a wall
 */
void Pathfinder::removeWallPiece(Object *wallPiece)
{

	// sanity
  if( wallPiece == nullptr )
		return;

	// find entry
	for( Int i = 0; i < m_numWallPieces; ++i )
	{

		// match by id
		if( m_wallPieces[ i ] == wallPiece->getID() )
		{
			markNavigationChanged();

			// put the last id in the wall piece array here
			m_wallPieces[ i ] = m_wallPieces[ m_numWallPieces - 1 ];

			// we now have one less entry
			m_numWallPieces--;

			// all done
			return;

		}

	}

}

/**
 * Checks if a point is on the wall.
 */
Bool Pathfinder::isPointOnWall(const Coord3D *pos)
{
	if (m_numWallPieces==0) return false;
	if (m_layers[LAYER_WALL].isUnused()) return false;
	PathfindLayerEnum layer = (PathfindLayerEnum)LAYER_WALL;
	PathfindCell *cell = getCell(layer, pos);
	// make sure the layer matches, since getCell can return ground layer cells if the pos is 'off' the bridge/wall
	if (cell && cell->getLayer() == layer) {
		if (cell->getType() == PathfindCell::CELL_CLEAR) {
			return true;
		}
	}
	return false;
}

/**
 * Adds a bridge & returns the layer.
 */
PathfindLayerEnum Pathfinder::addBridge(Bridge *theBridge)
{
	markNavigationChanged();
	Int layer = LAYER_GROUND+1;
	while (layer<=LAYER_WALL) {
		if (m_layers[layer].isUnused()) {
			if (m_layers[layer].init(theBridge, (PathfindLayerEnum)layer) ) {
				return (PathfindLayerEnum)layer;
			}
			DEBUG_LOG(("WARNING: Bridge failed to init in pathfinder"));
			return LAYER_GROUND; // failed to init, usually cause off of the map.  jba.
		}
		layer++;
	}
	DEBUG_CRASH(("Ran out of bridge layers."));
	return LAYER_GROUND;
}

/**
 * Updates an object's layer, making sure the object is actually on the bridge first.
 */
void Pathfinder::updateLayer(Object *obj, PathfindLayerEnum layer)
{
	if (layer != LAYER_GROUND) {
		if (!TheTerrainLogic->objectInteractsWithBridgeLayer(obj, layer)) {
			layer = LAYER_GROUND;
		}
	}
	if (obj->getLayer() != layer)
		markNavigationChanged();
	//DEBUG_LOG(("Object layer is %d", layer));
	obj->setLayer(layer);
}

/**
 * Classify the cells under the given object
 * If 'insert' is true, object is being added
 * If 'insert' is false, object is being removed
 */
void Pathfinder::classifyFence( Object *obj, Bool insert )
{
	markNavigationChanged();
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
	m_zoneManager.markZonesDirty();
#endif

	const Coord3D *pos = obj->getPosition();
  Real angle = obj->getOrientation();

 	Real halfsizeX = obj->getTemplate()->getFenceWidth()/2;
 	Real halfsizeY = PATHFIND_CELL_SIZE_F/10.0f;
 	Real fenceOffset = obj->getTemplate()->getFenceXOffset();

 	Real c = (Real)Cos(angle);
 	Real s = (Real)Sin(angle);

 	const Real STEP_SIZE = PATHFIND_CELL_SIZE_F * 0.5f;	// in theory, should be PATHFIND_CELL_SIZE_F exactly, but needs to be smaller to avoid aliasing problems
 	Real ydx = s * STEP_SIZE;
 	Real ydy = -c * STEP_SIZE;
 	Real xdx = c * STEP_SIZE;
 	Real xdy = s * STEP_SIZE;

 	Int numStepsX = REAL_TO_INT_CEIL(2.0f * halfsizeX / STEP_SIZE);
 	Int numStepsY = REAL_TO_INT_CEIL(2.0f * halfsizeY / STEP_SIZE);

 	Real tl_x = pos->x - fenceOffset*c - halfsizeY*s;
 	Real tl_y = pos->y + halfsizeY*c - fenceOffset*s;

#if !(RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING)
	IRegion2D cellBounds;
	cellBounds.lo.x = REAL_TO_INT_FLOOR((pos->x + 0.5f)/PATHFIND_CELL_SIZE_F);
	cellBounds.lo.y = REAL_TO_INT_FLOOR((pos->y + 0.5f)/PATHFIND_CELL_SIZE_F);
	// TheSuperHackers @fix Mauller 16/06/2025 Fixes uninitialized variables.
#if RETAIL_COMPATIBLE_CRC
	//CRCDEBUG_LOG(("Pathfinder::classifyFence - (%d,%d)", cellBounds.hi.x, cellBounds.hi.y));

	// For retail the values on the stack are often either 0 or larger than the map size.
	// We initialize them to reduce the likelihood of a mismatch.
	if (m_classifyFenceZeroInit)
	{
		cellBounds.hi.x = 0;
		cellBounds.hi.y = 0;
	}
	else
	{
		cellBounds.hi.x = 1000000;
		cellBounds.hi.y = 1000000;
	}
#else
	cellBounds.hi.x = REAL_TO_INT_CEIL((pos->x + 0.5f)/PATHFIND_CELL_SIZE_F);
	cellBounds.hi.y = REAL_TO_INT_CEIL((pos->y + 0.5f)/PATHFIND_CELL_SIZE_F);
#endif
	Bool didAnything = false;
#endif // !(RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING)

 	for (Int iy = 0; iy < numStepsY; ++iy, tl_x += ydx, tl_y += ydy)
 	{
 		Real x = tl_x;
 		Real y = tl_y;
 		for (Int ix = 0; ix < numStepsX; ++ix, x += xdx, y += xdy)
 		{
 			Int cx = REAL_TO_INT_FLOOR((x + 0.5f)/PATHFIND_CELL_SIZE_F);
 			Int cy = REAL_TO_INT_FLOOR((y + 0.5f)/PATHFIND_CELL_SIZE_F);
 			if (cx >= 0 && cy >= 0 && cx < m_extent.hi.x && cy < m_extent.hi.y)
 			{
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
 				if (insert) {
 					ICoord2D pos;
 					pos.x = cx;
 					pos.y = cy;
 					m_map[cx][cy].setTypeAsObstacle( obj, true, pos );
 				}
 				else
 					m_map[cx][cy].removeObstacle(obj);
#else
 				if (insert) {
 					ICoord2D pos;
 					pos.x = cx;
 					pos.y = cy;
					if (m_map[cx][cy].setTypeAsObstacle( obj, true, pos )) {
						didAnything = true;
 						m_map[cx][cy].setZone(PathfindZoneManager::UNINITIALIZED_ZONE);
					}
 				}
				else {
					if (m_map[cx][cy].removeObstacle(obj)) {
						didAnything = true;
 						m_map[cx][cy].setZone(PathfindZoneManager::UNINITIALIZED_ZONE);
					}
				}
				if (cellBounds.lo.x>cx) cellBounds.lo.x = cx;
 				if (cellBounds.lo.y>cy) cellBounds.lo.y = cy;
 				if (cellBounds.hi.x<cx) cellBounds.hi.x = cx;
 				if (cellBounds.hi.y<cy) cellBounds.hi.y = cy;
#endif
 			}
 		}
 	}
#if !(RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING)
	if (didAnything) {
		m_zoneManager.markZonesDirty();
		m_zoneManager.updateZonesForModify(m_map, m_layers, cellBounds, m_extent);
	}
#endif
}

/**
 * Classify the cells under the given object
 * If 'insert' is true, object is being added
 * If 'insert' is false, object is being removed
 */
void Pathfinder::classifyObjectFootprint( Object *obj, Bool insert )
{
	if (obj->isKindOf(KINDOF_MINE)) {
		return;  // don't pathfind around mines.
	}

	if (obj->isKindOf(KINDOF_PROJECTILE)) {
		return;  // don't care about projectiles.
	}

	if (obj->isKindOf(KINDOF_BRIDGE_TOWER)) {
		return;  // It is important to not abuse bridge towers.
	}

	if (obj->getTemplate()->getFenceWidth() > 0.0f)
	{
		if (!obj->isKindOf(KINDOF_DEFENSIVE_WALL))
		{
			classifyFence(obj, insert);
			return;
		}
	}

	if (!insert) {
		// Just in case, remove the object.  Remove checks that the object has been added before
		// removing, so it's safer to just remove it, as by the time some units "die", they've become
		// lifeless immobile husks of debris, but we still need to remove them.  jba.

#if !RTS_GENERALS
    if ( obj->isKindOf( KINDOF_BLAST_CRATER ) ) // since these footprints are permanent, never remove them
      return;
#endif

		removeUnitFromPathfindMap(obj);
		if (obj->isKindOf(KINDOF_WALK_ON_TOP_OF_WALL)) {
			if (!m_layers[LAYER_WALL].isUnused()) {
				Int i;
				ObjectID curID = obj->getID();
				for (i=0; i<m_numWallPieces; i++) {
					if (curID == m_wallPieces[i]) {
						m_wallPieces[i]=INVALID_ID;
					}
				}
				// Kill anybody on the wall.
				Object *obj;
				for (obj = TheGameLogic->getFirstObject(); obj; obj=obj->getNextObject()) {
					if (obj->getLayer() == LAYER_WALL) {
						if (m_layers[LAYER_WALL].isPointOnWall(&curID, 1, obj->getPosition()))
						{
							// The object fell off the wall.
							// Destroy it.
							DamageInfo extraDamageInfo;
							extraDamageInfo.in.m_damageType = DAMAGE_FALLING;
							extraDamageInfo.in.m_deathType = DEATH_SPLATTED;
							extraDamageInfo.in.m_sourceID = obj->getID();
							extraDamageInfo.in.m_amount = HUGE_DAMAGE_AMOUNT;
							obj->attemptDamage(&extraDamageInfo);
						}
					}
				}
				// recalc the wall.
				m_layers[LAYER_WALL].classifyWallCells(m_wallPieces, m_numWallPieces);
			}
		}
	}
	if (!obj->isKindOf(KINDOF_STRUCTURE)) {
		return;  // Only path around structures.
	}
	if (obj->isMobile()) {
		return; // mobile aren't obstacles.
	}
	/// For now, all small objects will not be obstacles
	if (obj->getGeometryInfo().getIsSmall()) {
		return;
	}

#if RTS_GENERALS
	if (obj->getHeightAboveTerrain() > PATHFIND_CELL_SIZE_F) {
		return; // Don't add bounds that are up in the air.
	}
#else
	if (obj->getHeightAboveTerrain() > PATHFIND_CELL_SIZE_F && ( ! obj->isKindOf( KINDOF_BLAST_CRATER ) ) )
  {
		return; // Don't add bounds that are up in the air.... unless a blast crater wants to do just that
	}
#endif
	internal_classifyObjectFootprint(obj, insert);
}

void Pathfinder::markNavigationChanged()
{
	++m_navigationRevision;
	if (m_navigationRevision == 0)
		m_navigationRevision = 1;
}

void Pathfinder::internal_classifyObjectFootprint( Object *obj, Bool insert )
{
	markNavigationChanged();
	const Coord3D *pos = obj->getPosition();

#if !(RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING)
	IRegion2D cellBounds;
	cellBounds.lo.x = REAL_TO_INT_FLOOR((pos->x + 0.5f)/PATHFIND_CELL_SIZE_F);
	cellBounds.lo.y = REAL_TO_INT_FLOOR((pos->y + 0.5f)/PATHFIND_CELL_SIZE_F);
	cellBounds.hi = cellBounds.lo;
#endif

	switch(obj->getGeometryInfo().getGeomType())
	{
		case GEOMETRY_BOX:
		{
			m_zoneManager.markZonesDirty();
			Real angle = obj->getOrientation();

			Real halfsizeX = obj->getGeometryInfo().getMajorRadius();
			Real halfsizeY = obj->getGeometryInfo().getMinorRadius();

			Real c = (Real)Cos(angle);
			Real s = (Real)Sin(angle);

			const Real STEP_SIZE = PATHFIND_CELL_SIZE_F * 0.5f;	// in theory, should be PATHFIND_CELL_SIZE_F exactly, but needs to be smaller to avoid aliasing problems
			Real ydx = s * STEP_SIZE;
			Real ydy = -c * STEP_SIZE;
			Real xdx = c * STEP_SIZE;
			Real xdy = s * STEP_SIZE;

			Int numStepsX = REAL_TO_INT_CEIL(2.0f * halfsizeX / STEP_SIZE);
			Int numStepsY = REAL_TO_INT_CEIL(2.0f * halfsizeY / STEP_SIZE);

			Real tl_x = pos->x - halfsizeX*c - halfsizeY*s;
			Real tl_y = pos->y + halfsizeY*c - halfsizeX*s;

			for (Int iy = 0; iy < numStepsY; ++iy, tl_x += ydx, tl_y += ydy)
			{
				Real x = tl_x;
				Real y = tl_y;
				for (Int ix = 0; ix < numStepsX; ++ix, x += xdx, y += xdy)
				{
					Int cx = REAL_TO_INT_FLOOR((x + 0.5f)/PATHFIND_CELL_SIZE_F);
					Int cy = REAL_TO_INT_FLOOR((y + 0.5f)/PATHFIND_CELL_SIZE_F);

#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
					if (cx >= 0 && cy >= 0 && cx < m_extent.hi.x && cy < m_extent.hi.y)
					{
						if (insert) {
							ICoord2D pos;
							pos.x = cx;
							pos.y = cy;
							m_map[cx][cy].setTypeAsObstacle( obj, false, pos );
						}
						else
							m_map[cx][cy].removeObstacle(obj);
					}
#else
					if (cx >= 0 && cy >= 0 && cx < m_extent.hi.x && cy < m_extent.hi.y)
					{
						if (insert) {
							ICoord2D pos;
							pos.x = cx;
							pos.y = cy;
							if (m_map[cx][cy].setTypeAsObstacle( obj, false, pos )) {
 								m_map[cx][cy].setZone(PathfindZoneManager::UNINITIALIZED_ZONE);
							}
						}
						else {
							if (m_map[cx][cy].removeObstacle(obj)) {
 								m_map[cx][cy].setZone(PathfindZoneManager::UNINITIALIZED_ZONE);
							}
						}
 						if (cellBounds.lo.x>cx) cellBounds.lo.x = cx;
 						if (cellBounds.lo.y>cy) cellBounds.lo.y = cy;
 						if (cellBounds.hi.x<cx) cellBounds.hi.x = cx;
 						if (cellBounds.hi.y<cy) cellBounds.hi.y = cy;
					}
#endif
				}
			}
		}
		break;

		case GEOMETRY_SPHERE:	// not quite right, but close enough
		case GEOMETRY_CYLINDER:
		{
			m_zoneManager.markZonesDirty();
			// fill in all cells that overlap as obstacle cells
			/// @todo This is a very inefficient circle-rasterizer
			ICoord2D topLeft, bottomRight;
			Coord2D center, delta;
			Real radius = obj->getGeometryInfo().getMajorRadius();
			Real r2, size;

			topLeft.x = REAL_TO_INT_FLOOR(0.5f + (pos->x - radius)/PATHFIND_CELL_SIZE_F)-1;
			topLeft.y = REAL_TO_INT_FLOOR(0.5f + (pos->y - radius)/PATHFIND_CELL_SIZE_F)-1;
			size = (radius/PATHFIND_CELL_SIZE_F);
			center.x = (pos->x/PATHFIND_CELL_SIZE_F);
			center.y = (pos->y/PATHFIND_CELL_SIZE_F);

			size += 0.4f;
			r2 = size*size;

			bottomRight.x = topLeft.x + 2*size + 2;
			bottomRight.y = topLeft.y + 2*size + 2;

			for( int j = topLeft.y; j < bottomRight.y; j++ )
			{
				for( int i = topLeft.x; i < bottomRight.x; i++ )
				{
					delta.x = i+0.5f - center.x;
					delta.y = j+0.5f - center.y;

					if (delta.x*delta.x + delta.y*delta.y <= r2)
					{
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
						if (i >= 0 && j >= 0 && i < m_extent.hi.x && j < m_extent.hi.y)
						{
							if (insert)	{
								ICoord2D pos;
								pos.x = i;
								pos.y = j;
								m_map[i][j].setTypeAsObstacle( obj, false, pos );
							}
							else
								m_map[i][j].removeObstacle( obj );
						}
#else
						if (i >= 0 && j >= 0 && i < m_extent.hi.x && j < m_extent.hi.y)
						{
							if (insert) {
								ICoord2D pos;
								pos.x = i;
								pos.y = j;
								if (m_map[i][j].setTypeAsObstacle( obj, false, pos )) {
 									m_map[i][j].setZone(PathfindZoneManager::UNINITIALIZED_ZONE);
								}
							}
							else {
								if (m_map[i][j].removeObstacle(obj)) {
 									m_map[i][j].setZone(PathfindZoneManager::UNINITIALIZED_ZONE);
								}
							}
 							if (cellBounds.lo.x>i) cellBounds.lo.x = i;
 							if (cellBounds.lo.y>j) cellBounds.lo.y = j;
 							if (cellBounds.hi.x<i) cellBounds.hi.x = i;
 							if (cellBounds.hi.y<j) cellBounds.hi.y = j;
						}
#endif
					}
				}
			}
		}
		break;
	}

#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
	Region2D bounds;
	obj->getGeometryInfo().get2DBounds(*obj->getPosition(), obj->getOrientation(), bounds);
	IRegion2D cellBounds;
	cellBounds.lo.x = REAL_TO_INT_FLOOR(bounds.lo.x/PATHFIND_CELL_SIZE_F)-1;
	cellBounds.lo.y = REAL_TO_INT_FLOOR(bounds.lo.y/PATHFIND_CELL_SIZE_F)-1;
	cellBounds.hi.x = REAL_TO_INT_CEIL(bounds.hi.x/PATHFIND_CELL_SIZE_F)+1;
	cellBounds.hi.y = REAL_TO_INT_CEIL(bounds.hi.y/PATHFIND_CELL_SIZE_F)+1;
#else
	m_zoneManager.updateZonesForModify(m_map, m_layers, cellBounds, m_extent);

	cellBounds.lo.x -= 2;
	cellBounds.lo.y -= 2;
	cellBounds.hi.x += 2;
	cellBounds.hi.y += 2;
#endif

	Int i, j;

	if (cellBounds.lo.x < m_extent.lo.x) {
		cellBounds.lo.x = m_extent.lo.x;
	}
	if (cellBounds.lo.y < m_extent.lo.y) {
		cellBounds.lo.y = m_extent.lo.y;
	}
	if (cellBounds.lo.y < m_extent.lo.y) {
		cellBounds.lo.y = m_extent.lo.y;
	}
	if (cellBounds.hi.x > m_extent.hi.x) {
		cellBounds.hi.x = m_extent.hi.x;
	}
	if (cellBounds.hi.y > m_extent.hi.y) {
		cellBounds.hi.y = m_extent.hi.y;
	}

	if (!insert) {
		for( j=cellBounds.lo.y; j<=cellBounds.hi.y; j++ )
		{
			for( i=cellBounds.lo.x; i<=cellBounds.hi.x; i++ )
			{
				if (m_map[i][j].getType()==PathfindCell::CELL_IMPASSABLE) {
					m_map[i][j].setType(PathfindCell::CELL_CLEAR);
				}
			}
		}
	}
	// Check for pinched cells, and close them off.

	for( j=cellBounds.lo.y; j<=cellBounds.hi.y; j++ )
	{
		for( i=cellBounds.lo.x; i<=cellBounds.hi.x; i++ )
		{
			m_map[i][j].setPinched(false);
			if (m_map[i][j].getType() == PathfindCell::CELL_CLEAR) {
				Int totalCount = 0;
				Int orthogonalCount = 0;
				Int k, l;
				for (k=i-1; k<i+2; k++) {
					if (k<m_extent.lo.x || k> m_extent.hi.x) continue;
					for (l=j-1; l<j+2; l++) {
						if (l<m_extent.lo.y || l> m_extent.hi.y) continue;
						if ((k==i) && (j==l)) continue;
						if (m_map[k][l].getType() == PathfindCell::CELL_CLEAR) {
							totalCount++;
							if ((k==i) || (l==j)) {
								orthogonalCount++;
							}
						}

					}
				}
				// If the total open cells are < 2 or total cells < 4, we are pinched.
				if (orthogonalCount<2 || totalCount<4) {
					m_map[i][j].setPinched(true);
				}
			}
		}
	}

#if RETAIL_COMPATIBLE_PATHFINDING
	for( j=cellBounds.lo.y; j<=cellBounds.hi.y; j++ )
	{
		for( i=cellBounds.lo.x; i<=cellBounds.hi.x; i++ )
		{
			if (m_map[i][j].getPinched() && (m_map[i][j].getType() == PathfindCell::CELL_CLEAR)) {
				m_map[i][j].setType(PathfindCell::CELL_IMPASSABLE);
				m_map[i][j].setPinched(false);
			}
		}
	}
#endif

	// Expand building bounds 1 cell.
	for( j=cellBounds.lo.y; j<=cellBounds.hi.y; j++ )
	{
		for( i=cellBounds.lo.x; i<=cellBounds.hi.x; i++ )
		{
			if (m_map[i][j].getType() == PathfindCell::CELL_CLEAR) {
				Bool objectAdjacent = false;
				Int k, l;
				for (k=i-1; k<i+2; k++) {
					if (k<m_extent.lo.x || k> m_extent.hi.x) continue;
					for (l=j-1; l<j+2; l++) {
						if (l<m_extent.lo.y || l> m_extent.hi.y) continue;
						if ((k==i) && (l==j)) continue;
						if ((k!=i) && (l!=j)) continue;
						if (m_map[k][l].getType() == PathfindCell::CELL_OBSTACLE) {
							objectAdjacent = true;
							break;
						}

					}
				}
				if (objectAdjacent) {
					m_map[i][j].setPinched(true);
				}
			}
		}
	}
}

/**
 * Classify the given map cell as WATER, CLIFF, etc.
 * Note that this does NOT classify cells as OBSTACLES.
 * OBSTACLE cells are classified only via objects.
 * @todo optimize this - lots of redundant computation
 */
void Pathfinder::classifyMapCell( Int i, Int j , PathfindCell *cell)
{
	Coord3D topLeftCorner, bottomRightCorner;


	Bool hasObstacle =  (cell->getType() == PathfindCell::CELL_OBSTACLE) ;

	topLeftCorner.y = (Real)j * PATHFIND_CELL_SIZE_F;
	bottomRightCorner.y = topLeftCorner.y + PATHFIND_CELL_SIZE_F;

	topLeftCorner.x = (Real)i * PATHFIND_CELL_SIZE_F;
	bottomRightCorner.x = topLeftCorner.x + PATHFIND_CELL_SIZE_F;

	cell->setPinched(false);

	PathfindCell::CellType type = PathfindCell::CELL_CLEAR;
	if (TheTerrainLogic->isCliffCell(topLeftCorner.x, topLeftCorner.y))
	{
		type = PathfindCell::CELL_CLIFF;
	}

	//
	// If any corners are underwater, this is a water cell
	//
	if (TheTerrainLogic->isUnderwater( topLeftCorner.x, topLeftCorner.y ) ) type = PathfindCell::CELL_WATER;
	if (TheTerrainLogic->isUnderwater( topLeftCorner.x, bottomRightCorner.y) ) type = PathfindCell::CELL_WATER;
	if (TheTerrainLogic->isUnderwater( bottomRightCorner.x, bottomRightCorner.y ) ) type = PathfindCell::CELL_WATER;
	if (TheTerrainLogic->isUnderwater( bottomRightCorner.x, topLeftCorner.y ) ) type = PathfindCell::CELL_WATER;

	if (hasObstacle) {
		type =  PathfindCell::CELL_OBSTACLE;
	}
	cell->setType( type );
	cell->releaseInfo();
}

/**
 * Set up for a new map.
 */
void Pathfinder::newMap()
{
	markNavigationChanged();
	#if RETAIL_COMPATIBLE_PATHFINDING
		#if !defined(_MSC_VER) || _MSC_VER >= 1300
	s_useFixedPathfinding = ShouldUseCurrentNativeFixedPathfinding();
		#else
	// VC6 and every legacy product lane retain the original retail behavior.
	s_useFixedPathfinding = false;
		#endif
	#endif
	const UnsignedInt desiredCellInfoCapacity = GetPathfindCellInfoCapacity();
	if ((desiredCellInfoCapacity != s_cellInfosToAllocate || !PathfindCellInfo::hasCellInfos()) &&
		m_map == nullptr && m_blockOfMapCells == nullptr)
		PathfindCellInfo::allocateCellInfos();
	else if (desiredCellInfoCapacity != s_cellInfosToAllocate || !PathfindCellInfo::hasCellInfos())
		DEBUG_CRASH(("Cannot resize pathfind cell pool while the map is active."));

	m_wallHeight = TheAI->getAiData()->m_wallHeight; // may be updated by map.ini.
	Region3D terrainExtent;
	TheTerrainLogic->getMaximumPathfindExtent( &terrainExtent );
	IRegion2D bounds;
	bounds.lo.x = REAL_TO_INT_FLOOR(terrainExtent.lo.x / PATHFIND_CELL_SIZE_F);
	bounds.hi.x = REAL_TO_INT_FLOOR(terrainExtent.hi.x / PATHFIND_CELL_SIZE_F);
	bounds.lo.y = REAL_TO_INT_FLOOR(terrainExtent.lo.y / PATHFIND_CELL_SIZE_F);
	bounds.hi.y = REAL_TO_INT_FLOOR(terrainExtent.hi.y / PATHFIND_CELL_SIZE_F);
	bounds.hi.x--;
	bounds.hi.y--;
	Bool dataAllocated = false;
	if (m_extent.hi.x==bounds.hi.x && m_extent.hi.y==bounds.hi.y) {
		if (m_blockOfMapCells != nullptr && m_map!=nullptr) {
			dataAllocated = true;
		}
	}
	// For map load from file, we have to call newMap twice to do sequencing issues.
	// so the second time through, dataAllocated==TRUE, so we skip the allocate.
	if (!dataAllocated) {
		m_extent = bounds;
		DEBUG_ASSERTCRASH(m_map == nullptr, ("Can't reallocate pathfind cells."));
 		m_zoneManager.allocateBlocks(m_extent);
		// Allocate cells.
		m_blockOfMapCells = MSGNEW("PathfindMapCells") PathfindCell[(bounds.hi.x+1)*(bounds.hi.y+1)];
		m_map = MSGNEW("PathfindMapCells") PathfindCellP[bounds.hi.x+1];
		Int i;
		for (i=0; i<=bounds.hi.x; i++) {
			m_map[i] = &m_blockOfMapCells[i*(bounds.hi.y+1)];
		}
		for (i=0; i<LAYER_LAST; i++) {
			if (!m_layers[i].isUnused()) {
				m_layers[i].allocateCells(&m_extent);
			}
		}
		if (m_numWallPieces>0) {
			m_layers[LAYER_WALL].init(nullptr, LAYER_WALL);
			m_layers[LAYER_WALL].allocateCellsForWallLayer(&m_extent, m_wallPieces, m_numWallPieces);
		}
	}
	classifyMap();
	// Add existing objects.
	Object *obj;
	for( obj = TheGameLogic->getFirstObject(); obj; obj = obj->getNextObject() )
	{
		classifyObjectFootprint(obj, true);
	}

	m_isMapReady = true;
}

/**
 * Classify all cells in grid as obstacles, etc.
 */
void Pathfinder::classifyMap()
{

	Int i, j;
	// for now, sample cell corners and classify cell accordingly
	for( j=m_extent.lo.y; j<=m_extent.hi.y; j++ )
	{
		for( i=m_extent.lo.x; i<=m_extent.hi.x; i++ )
		{
			classifyMapCell( i, j, &m_map[i][j]);
		}
	}
#if 1
	// Expand all cliff cells one step (mark pinched)
	for( j=m_extent.lo.y; j<=m_extent.hi.y; j++ )
	{
		for( i=m_extent.lo.x; i<=m_extent.hi.x; i++ )
		{
			if (m_map[i][j].getType() & PathfindCell::CELL_CLIFF) {
				Int k, l;
				for (k=i-1; k<i+2; k++) {
					if (k<m_extent.lo.x || k> m_extent.hi.x) continue;
					for (l=j-1; l<j+2; l++) {
						if (l<m_extent.lo.y || l> m_extent.hi.y) continue;
						if (m_map[k][l].getType() == PathfindCell::CELL_CLEAR) {
							m_map[k][l].setPinched(true);
						}

					}
				}
			}
		}
	}
	// Convert pinched to cliff.
	for( j=m_extent.lo.y; j<=m_extent.hi.y; j++ )
	{
		for( i=m_extent.lo.x; i<=m_extent.hi.x; i++ )
		{
			if (m_map[i][j].getPinched()) {
				if (m_map[i][j].getType()==PathfindCell::CELL_CLEAR) {
					m_map[i][j].setType(PathfindCell::CELL_CLIFF);
				}
			}
		}
	}
	// Add a border of pinched cells to cliffs.
	for( j=m_extent.lo.y; j<=m_extent.hi.y; j++ )
	{
		for( i=m_extent.lo.x; i<=m_extent.hi.x; i++ )
		{
			if (m_map[i][j].getType() & PathfindCell::CELL_CLIFF) {
				Int k, l;
				for (k=i-1; k<i+2; k++) {
					if (k<m_extent.lo.x || k> m_extent.hi.x) continue;
					for (l=j-1; l<j+2; l++) {
						if (l<m_extent.lo.y || l> m_extent.hi.y) continue;
						if (m_map[k][l].getType() == PathfindCell::CELL_CLEAR) {
							m_map[k][l].setPinched(true);
						}

					}
				}
			}
		}
	}
#endif
	for (i=0; i<LAYER_LAST; i++) {
		if (!m_layers[i].isUnused()) {
			m_layers[i].classifyCells();
		}
	}
	if (!m_layers[LAYER_WALL].isUnused()) {
		m_layers[LAYER_WALL].classifyWallCells(m_wallPieces, m_numWallPieces);
	}
	m_zoneManager.calculateZones(m_map, m_layers, m_extent);
}


/**
 * Force pathfind map recomputation.
 */
void Pathfinder::forceMapRecalculation()
{
	markNavigationChanged();
	classifyMap();
}

/**
 * Show all cells touched in the last search
 */
void Pathfinder::debugShowSearch(  Bool pathFound  )
{
	if (!TheGlobalData->m_debugAI) {
		return;
	}
#if defined(RTS_DEBUG)
	extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);

	// show all explored cells for debugging
	PathfindCell *s;
	RGBColor color;
	color.red = color.blue = color.green = 1;
	if (!pathFound) {
		addIcon(nullptr, 0, 0, color);	 // erase.
	}

	for( s = m_openList.getHead(); s; s=s->getNextOpen() )
	{
		// create objects to show path - they decay
		RGBColor color;
		color.red = color.green = 0;
		color.blue = 1;

		Coord3D pos;
		pos.x = ((Real)s->getXIndex() + 0.5f) * PATHFIND_CELL_SIZE_F;
		pos.y = ((Real)s->getYIndex() + 0.5f) * PATHFIND_CELL_SIZE_F;
		pos.z = TheTerrainLogic->getLayerHeight( pos.x, pos.y, s->getLayer() ) + 0.5f;
		addIcon(&pos, PATHFIND_CELL_SIZE_F*.6f, 200, color);
	}

	for( s = m_closedList.getHead(); s; s=s->getNextOpen() )
	{
		// create objects to show path - they decay
		RGBColor color;
		color.red = color.blue = 1;
		color.green = 0;
		if (!pathFound)	color.blue = 0;

		Int length=200;
		if (!pathFound)
			length *= 2;

		Coord3D pos;
		pos.x = ((Real)s->getXIndex() + 0.5f) * PATHFIND_CELL_SIZE_F;
		pos.y = ((Real)s->getYIndex() + 0.5f) * PATHFIND_CELL_SIZE_F;
		pos.z = TheTerrainLogic->getLayerHeight( pos.x, pos.y, s->getLayer()) + 0.5f;
		addIcon(&pos, PATHFIND_CELL_SIZE_F*.6f, length, color);
	}
#endif
}

Locomotor* Pathfinder::chooseBestLocomotorForPosition(PathfindLayerEnum layer, LocomotorSet* locomotorSet, const Coord3D* pos )
{
	Int x = REAL_TO_INT_FLOOR(pos->x/PATHFIND_CELL_SIZE);
	Int y = REAL_TO_INT_FLOOR(pos->y/PATHFIND_CELL_SIZE);
	PathfindCell* cell = getCell(layer, x, y );
	// off the map? call it CELL_CLEAR...
	PathfindCell::CellType celltype = cell ? cell->getType() : PathfindCell::CELL_CLEAR;

	LocomotorSurfaceTypeMask acceptableSurfaces = validLocomotorSurfacesForCellType(celltype);
	return locomotorSet->findLocomotor(acceptableSurfaces);
}

/*static*/ LocomotorSurfaceTypeMask Pathfinder::validLocomotorSurfacesForCellType(PathfindCell::CellType t)
{
	switch (t)
	{
		case PathfindCell::CELL_CLEAR:
			return LOCOMOTORSURFACE_GROUND | LOCOMOTORSURFACE_AIR;

		case PathfindCell::CELL_WATER:
			return LOCOMOTORSURFACE_WATER | LOCOMOTORSURFACE_AIR;

		case PathfindCell::CELL_CLIFF:
			return LOCOMOTORSURFACE_CLIFF | LOCOMOTORSURFACE_AIR;

		case PathfindCell::CELL_RUBBLE:
			return LOCOMOTORSURFACE_RUBBLE | LOCOMOTORSURFACE_AIR;

		case PathfindCell::CELL_OBSTACLE:
		case PathfindCell::CELL_BRIDGE_IMPASSABLE:
		case PathfindCell::CELL_IMPASSABLE:
			return LOCOMOTORSURFACE_AIR;

		default:
			return NO_SURFACES;
	}
}

//
// Return true if we can move onto this position
//
Bool Pathfinder::validMovementTerrain( PathfindLayerEnum layer, const Locomotor* locomotor, const Coord3D *pos)
{
	Int x = REAL_TO_INT_FLOOR(pos->x/PATHFIND_CELL_SIZE);
	Int y = REAL_TO_INT_FLOOR(pos->y/PATHFIND_CELL_SIZE);

	PathfindCell *toCell = nullptr;
	toCell = getCell( layer, x, y );

	if (toCell == nullptr)
		return false;
	// Only do terrain, not obstacle cells.  jba.
	if (toCell->getType()==PathfindCell::CELL_OBSTACLE) return true;
	if (toCell->getType()==PathfindCell::CELL_IMPASSABLE) return true;
	if (toCell->getLayer()!=LAYER_GROUND && toCell->getLayer() == PathfindCell::CELL_CLEAR) {
		return true;
	}
	// check validity of destination cell
	LocomotorSurfaceTypeMask acceptableSurfaces = validLocomotorSurfacesForCellType(toCell->getType());
	if ((locomotor->getLegalSurfaces() & acceptableSurfaces) == 0)
		return false;
	return true;
}

//
// Releases the cells on the open & closed lists.
//
void Pathfinder::cleanOpenAndClosedLists() {
	Int count = 0;
	if (!m_openList.empty()) {
		count += PathfindCell::releaseOpenList(m_openList);
		m_openList.reset();
	}

#if RETAIL_COMPATIBLE_PATHFINDING
	// TheSuperHackers @info this is here as the map cells are contained within the pathfinder and cannot be cleaned externally.
	// If the crash mode within PathfindCell::releaseOpenList is hit, it will set s_forceCleanCells to allow the system to cleanly recover.
	if (s_forceCleanCells) {
		forceCleanCells();
		// TheSuperHackers @info cells on the closed list are forcefully cleaned up by this point
		s_forceCleanCells = false;
	}
#endif

	if (!m_closedList.empty()) {
		count += PathfindCell::releaseClosedList(m_closedList);
		m_closedList.reset();
	}
#ifdef RTS_HAVE_PATH_BUCKETS
	else {
		// Even a completely reopened list must forget this search.
		m_closedList.endCloseHints();
	}
#endif

#if RETAIL_COMPATIBLE_PATHFINDING
	// TheSuperHackers @info this is here and performs the same function as the above block, but for when the crash occurs within the closed list.
	// If the crash mode within PathfindCell::releaseClosedList is hit, it will set s_forceCleanCells to allow the system to cleanly recover.
	if (s_forceCleanCells) {
		forceCleanCells();
		s_forceCleanCells = false;
	}
#endif

	m_cumulativeCellsAllocated += count;
}


//
// Return true if we can move onto this position
//
Bool Pathfinder::validMovementPosition( Bool isCrusher, LocomotorSurfaceTypeMask acceptableSurfaces,
																			 PathfindCell *toCell, PathfindCell *fromCell )
{
	if (toCell == nullptr)
		return false;

	// check if the destination cell is classified as an obstacle,
	// and we happen to be ignoring it
	if (toCell->isObstaclePresent( m_ignoreObstacleID ))
		return true;

	if (isCrusher && toCell->isObstacleFence()) {
		return true;
	}

	// check validity of destination cell
	LocomotorSurfaceTypeMask cellSurfaces = validLocomotorSurfacesForCellType(toCell->getType());
	if ((cellSurfaces & acceptableSurfaces) == 0)
		return false;

	return true;
}

/**
 * Checks to see if obj can occupy the pathfind cell at x,y.
 * Returns false if there is another unit's goal already there.
 * Assumes your locomotor already said you can go there.
 */
Bool Pathfinder::checkDestination(const Object *obj, Int cellX, Int cellY, PathfindLayerEnum layer, Int iRadius, Bool centerInCell)
{
	// If obj==nullptr, means we are checking for any ground units present.  jba.
	Int numCellsAbove = iRadius;
	if (centerInCell) numCellsAbove++;
	Bool checkForAircraft = false;
	Int i, j;
	ObjectID ignoreId = INVALID_ID;
	ObjectID objID = INVALID_ID;
	if (obj && obj->getAIUpdateInterface()) {
		ignoreId =  obj->getAIUpdateInterface()->getIgnoredObstacleID();
		checkForAircraft = obj->getAI()->isAircraftThatAdjustsDestination();
		objID = obj->getID();
	}
	for (i=cellX-iRadius; i<cellX+numCellsAbove; i++) {
		for (j=cellY-iRadius; j<cellY+numCellsAbove; j++) {
			PathfindCell	*cell = getCell(layer, i, j);
			if (!cell) {
				return false; // off the map, so can't place here.
			}

			if (checkForAircraft) {
				if (!cell->isAircraftGoal()) {
					continue;
				}
				if (cell->getGoalAircraft() == objID) {
					continue;
				}
				return false;
			}

			if (cell->getType()==PathfindCell::CELL_OBSTACLE) {
				if (cell->isObstaclePresent( ignoreId ))
					continue;
				return false;
			}

#if !(RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING)
			if (IS_IMPASSABLE(cell->getType())) {
				return false;
			}
#endif

			if (cell->getFlags() == PathfindCell::NO_UNITS) {
				continue;  // Nobody is here, so it's ok.
			}

			ObjectID goalUnitID = cell->getGoalUnit();
			if (goalUnitID == objID) {
				continue; // we got it.
			}

			if (goalUnitID == ignoreId) {
				continue; // we are ignoring it.
			}

			if (goalUnitID == INVALID_ID) {
				continue;
			}

			if (!obj) {
				return false;
			}
			Object *unit = TheGameLogic->findObjectByID(goalUnitID);
			if (!unit) {
				continue;
			}

			// order matters: we want to know if I consider it to be an ally, not vice versa
			if (obj->getRelationship(unit) == ALLIES) {
				return false; 	// Don't usurp your allies goals.  jba.
			}
			if (cell->getFlags()==PathfindCell::UNIT_PRESENT_FIXED) {
				Bool canCrush = obj->canCrushOrSquish(unit, TEST_CRUSH_OR_SQUISH);
				if (!canCrush) {
					return false; // Don't move to an occupied cell.
				}
			}
		}
	}
	return true;
}

/**
 * Checks to see if obj can move through the pathfind cell at x,y.
 * Returns false if there are other units already there.
 * Assumes your locomotor already said you can go there.
 */
Bool Pathfinder::checkForMovement(const Object *obj, TCheckMovementInfo &info, Bool needMovingAlly)
{
	info.allyFixedCount = 0;
	info.allyMoving = false;
	info.allyGoal = false;
	info.enemyFixed = false;

	const Int		maxAlly = 5;
	ObjectID		allies[maxAlly];
	Int					numAlly = 0;

	if (!obj) {
		return true; // not object can move there.
	}

	Int numCellsAbove = info.radius;
	if (info.centerInCell) numCellsAbove++;
	Int i = info.cell.x - info.radius, j;
#ifdef PATHFIND_GROUND_SUMMARY
	// Check the entire ground rectangle once. Keep the original per-cell
	// lookup at an edge (including its partial outputs) or on any other layer.
	const bool interior = info.layer == LAYER_GROUND &&
		info.cell.x - info.radius >= m_extent.lo.x && info.cell.x + numCellsAbove - 1 <= m_extent.hi.x &&
		info.cell.y - info.radius >= m_extent.lo.y && info.cell.y + numCellsAbove - 1 <= m_extent.hi.y;
	if (interior && info.radius >= 1 && info.radius <= 2) {
		// getRadiusAndCenter caps ordinary multi-cell movers at 5x5.
		typedef PathfindLineAdmissionCache Cache;
		const Int y = info.cell.y - info.radius;
		const bool ignoreMoving = !info.considerTransient && !needMovingAlly;
		bool goal = false;
		PathfindCell *const *rows = m_map + i;
		switch (info.radius + numCellsAbove) {
			case 2: i += Cache::simpleGroundRows<2>(rows, y, ignoreMoving, goal); break;
			case 3: i += Cache::simpleGroundRows<3>(rows, y, ignoreMoving, goal); break;
			case 4: i += Cache::simpleGroundRows<4>(rows, y, ignoreMoving, goal); break;
			case 5: i += Cache::simpleGroundRows<5>(rows, y, ignoreMoving, goal); break;
		}
		info.allyGoal = goal;
		if (i == info.cell.x + numCellsAbove)
			return true;
	}
#endif
	ObjectID ignoreId = INVALID_ID;
	if (obj->getAIUpdateInterface()) {
		ignoreId =  obj->getAIUpdateInterface()->getIgnoredObstacleID();
	}

#ifdef PATHFIND_GROUND_SUMMARY
	// A vehicle can occupy many consecutive cells of this footprint.
	// Only reuse a completed read within this call and for the same flags.
	ObjectID lastUnit = ignoreId;
	PathfindCell::CellFlags lastFlags = PathfindCell::NO_UNITS;
#endif
	for (; i<info.cell.x+numCellsAbove; i++) {
#ifdef PATHFIND_GROUND_SUMMARY
		PathfindCell *row = interior ? m_map[i] : nullptr;
#endif
		for (j=info.cell.y-info.radius; j<info.cell.y+numCellsAbove; j++) {
#ifdef PATHFIND_GROUND_SUMMARY
			PathfindCell *cell = row ? &row[j] : getCell(info.layer, i, j);
#else
			PathfindCell *cell = getCell(info.layer, i, j);
#endif
			if (!cell) {
				return false; // off the map, so can't move here.
			}

			PathfindCell::CellFlags flags = cell->getFlags();
			if ((flags == PathfindCell::UNIT_GOAL) || (flags == PathfindCell::UNIT_GOAL_OTHER_MOVING)) {
				info.allyGoal = true;
			} else if (flags == PathfindCell::NO_UNITS) {
				continue;  // Nobody is here, so it's ok.
			}

#ifdef PATHFIND_GROUND_SUMMARY
			// Goal-only cells have no occupancy effect. A transient occupant
			// with considerTransient off can only set allyMoving. Ray checks
			// discard that field, but the shared ground cache always needs it.
			if (flags == PathfindCell::UNIT_GOAL ||
				(flags != PathfindCell::UNIT_PRESENT_FIXED && !info.considerTransient &&
				 (!needMovingAlly || info.allyMoving)))
				continue;
#endif
			ObjectID posUnit = cell->getPosUnit();
			if (posUnit == obj->getID()) {
				continue; // we got it.
			}

			if (posUnit == ignoreId) {
				continue; // we are ignoring this one.
			}
#ifdef PATHFIND_GROUND_SUMMARY
			// Once the five tracked ally slots fill, the original loop counts
			// each occurrence of any further ally, even repeat cells.
			if (posUnit == lastUnit && flags == lastFlags && numAlly < maxAlly)
				continue;
			lastUnit = posUnit;
			lastFlags = flags;
#endif

			Bool check = false;
			Object *unit = nullptr;
			if (flags == PathfindCell::UNIT_PRESENT_MOVING || flags == PathfindCell::UNIT_GOAL_OTHER_MOVING) {
				unit = TheGameLogic->findObjectByID(posUnit);
				// order matters: we want to know if I consider it to be an ally, not vice versa
				if (unit && obj->getRelationship(unit) == ALLIES) {
					info.allyMoving = true;
				}
				if (info.considerTransient) {
					check = true;
				}
			}
			if (flags == PathfindCell::UNIT_PRESENT_FIXED) {
				check = true;
				unit = TheGameLogic->findObjectByID(posUnit);
			}
			if (check && unit!=nullptr) {
				if (obj->getAIUpdateInterface() && obj->getAIUpdateInterface()->getIgnoredObstacleID()==unit->getID()) {
					// Don't check if it's the ignored obstacle.
					check = false;
				}
			}
			if (!check || !unit) {
				continue;
			}

#ifdef INFANTRY_MOVES_THROUGH_INFANTRY
			if (obj->isKindOf(KINDOF_INFANTRY) && unit->isKindOf(KINDOF_INFANTRY)) {
				// Infantry can run through infantry.
				continue; //
			}
#endif
			// See if it is an ally.
			// order matters: we want to know if I consider it to be an ally, not vice versa
			if (obj->getRelationship(unit) == ALLIES) {
				if (!unit->getAIUpdateInterface()) {
					return false; // can't path through not-idle units.
				}
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
				if (!unit->getAIUpdateInterface()->isIdle()) {
					return false; // can't path through not-idle units.
				}
#endif
				Bool found = false;
				Int k;
				for (k=0; k<numAlly; k++) {
					if (allies[k] == unit->getID()) {
						found = true;
					}
				}
				if (!found) {
					info.allyFixedCount++;
					if (numAlly < maxAlly) {
						allies[numAlly] = unit->getID();
						numAlly++;
					}
				}
			} else {
				Bool canCrush = obj->canCrushOrSquish( unit, TEST_CRUSH_OR_SQUISH );
				if (!canCrush) {
					info.enemyFixed = true;
				}
			}
		}
	}
	return true;
}

#ifdef PATHFIND_GROUND_SUMMARY
// Entries belong to one synchronous search with a fixed mover, footprint,
// ground layer and considerTransient=false. Callers reject a failed check
// or enemyFixed before consuming any of the other output fields.
inline Bool Pathfinder::checkGroundFootprint(const Object *obj, TCheckMovementInfo &info,
	unsigned char &entry, Bool needMovingAlly)
{
	typedef PathfindLineAdmissionCache Cache;
	if ((entry & Cache::CheckFootprint) && !(entry & Cache::Checked)) {
		if (!checkForMovement(obj, info, needMovingAlly) || info.enemyFixed) {
			entry |= Cache::Checked | Cache::Blocked;
			return false;
		}
		// Preserve the exact count, including Generals' per-ally cost.
		// A distant neighbor does not need the moving-ally penalty. Do
		// not publish its partial result if allocation later fails.
		if (needMovingAlly && info.allyFixedCount <= 1) {
			entry |= Cache::Checked;
			if (info.allyFixedCount) entry |= Cache::FixedAlly;
			if (info.allyMoving) entry |= Cache::MovingAlly;
			if (info.allyGoal) entry |= Cache::AllyGoal;
		}
		return true;
	}
	if (entry & Cache::Blocked)
		return false;
	info.enemyFixed = false;
	info.allyFixedCount = (entry & Cache::FixedAlly) != 0;
	info.allyMoving = (entry & Cache::MovingAlly) != 0;
	info.allyGoal = (entry & Cache::AllyGoal) != 0;
	return true;
}
#endif

/**
 * Adjusts a coordinate to the center of it's cell.
 */
// Snaps the current position to it's grid location.
void Pathfinder::snapPosition(Object *obj, Coord3D *pos)
{
	Int iRadius;
	Bool center;
	getRadiusAndCenter(obj, iRadius, center);
	ICoord2D cell;
	Coord3D adjustDest = *pos;
	if (!center) {
		adjustDest.x += PATHFIND_CELL_SIZE_F/2;
		adjustDest.y += PATHFIND_CELL_SIZE_F/2;
	}
	worldToCell( &adjustDest, &cell );
	adjustCoordToCell(cell.x, cell.y,  center, *pos, LAYER_GROUND);
}

/**
 * Adjusts a goal position to the center of it's cell.
 */
// Snaps the current position to it's grid location.
void Pathfinder::snapClosestGoalPosition(Object *obj, Coord3D *pos)
{
	Int iRadius;
	Bool center;
	getRadiusAndCenter(obj, iRadius, center);
	ICoord2D cell;
	Coord3D adjustDest = *pos;
	if (!center) {
		adjustDest.x += PATHFIND_CELL_SIZE_F/2;
		adjustDest.y += PATHFIND_CELL_SIZE_F/2;
	}
	PathfindLayerEnum layer = TheTerrainLogic->getLayerForDestination(pos);
	worldToCell( &adjustDest, &cell );
	adjustCoordToCell(cell.x, cell.y,  center, *pos, LAYER_GROUND);
	if (checkDestination(obj, cell.x, cell.y , layer, iRadius, center)) {
		return;
	}

	// Try adjusting by 1.
	Int i,j;
	for (i = cell.x - 1; i < cell.x + 2; i++) {
		for (j = cell.y - 1; j < cell.y + 2; j++) {
			if (checkDestination(obj, i, j, layer, iRadius, center)) {
				adjustCoordToCell(i, j, center, *pos, layer);
				return;
			}
		}
	}

	if (iRadius > 0)
		return;

	// Try to find an unoccupied cell.
	for (i = cell.x - 1; i < cell.x + 2; i++) {
		for (j = cell.y - 1; j < cell.y + 2; j++) {
			PathfindCell* newCell = getCell(layer, i, j);
			if (!newCell)
				continue;

			if (newCell->getGoalUnit() == INVALID_ID || newCell->getGoalUnit() == obj->getID()) {
				adjustCoordToCell(i, j, center, *pos, layer);
				return;
			}
		}
	}

	for (i = cell.x - 1; i < cell.x + 2; i++) {
		for (j = cell.y - 1; j < cell.y + 2; j++) {
			PathfindCell* newCell = getCell(layer, i, j);
			if (!newCell)
				continue;

			if (newCell->getFlags()!=PathfindCell::UNIT_PRESENT_FIXED) {
				adjustCoordToCell(i, j, center, *pos, layer);
				return;
			}
		}
	}
}

/**
 * Returns coordinates of goal.
 *
 */
Bool Pathfinder::goalPosition(Object *obj, Coord3D *pos)
{
	Int iRadius;
	Bool center;
	AIUpdateInterface *ai = obj->getAIUpdateInterface();
	if (!ai) return false; // only consider ai objects.
	getRadiusAndCenter(obj, iRadius, center);
	ICoord2D cell = *ai->getPathfindGoalCell();
	pos->zero();
	if (cell.x<0 || cell.y<0) return false;
	adjustCoordToCell(cell.x, cell.y,  center, *pos, LAYER_GROUND);
	return true;
}


Bool Pathfinder::checkForAdjust(Object *obj, const LocomotorSet& locomotorSet, Bool isHuman,
																Int cellX, Int cellY, PathfindLayerEnum layer,
																Int iRadius, Bool center, Coord3D *dest, const Coord3D *groupDest)
{
	Coord3D adjustDest;
	PathfindCell *cellP = getCell(layer, cellX, cellY);
	if (cellP==nullptr) return false;
	if (cellP && cellP->getType() == PathfindCell::CELL_CLIFF) {
		return false;  // no final destinations on cliffs.
	}
	if (isHuman) {
		// check if new cell is in logical map.	(computer can move off logical map)
		if (cellX < m_logicalExtent.lo.x ||
				cellY < m_logicalExtent.lo.y ||
				cellX > m_logicalExtent.hi.x ||
				cellY > m_logicalExtent.hi.y) return false;
	}
	if (checkDestination(obj, cellX, cellY, layer, iRadius, center)) {
		adjustCoordToCell(cellX, cellY,  center, adjustDest, cellP->getLayer());
		Bool adjustedPathExists;
		if (obj->isKindOf(KINDOF_AIRCRAFT)) {
			adjustedPathExists = true;
		}	else {
			Bool pathExists = clientSafeQuickDoesPathExist( locomotorSet, obj->getPosition(), dest);
			if (!pathExists && clientSafeQuickDoesPathExist( locomotorSet, dest, &adjustDest)) {
				adjustedPathExists = true;
			} else {
				adjustedPathExists = clientSafeQuickDoesPathExist( locomotorSet, obj->getPosition(), &adjustDest);
			}
		}
		if ( adjustedPathExists	) {
			if (groupDest) {
				tightenPath(obj, locomotorSet, &adjustDest, groupDest);
				// Check to see if it is a long way to get to the adjusted destination.
				Int cost = checkPathCost(obj, locomotorSet, groupDest, &adjustDest);
				Int dx = IABS(groupDest->x-adjustDest.x);
				Int dy = IABS(groupDest->y-adjustDest.y);
				if (1.4f*(dx+dy)<cost) {
					return false;
				}
			}
			*dest = adjustDest;
			return true;
		}
	}
	return false;
}

Bool Pathfinder::checkForLanding(Int cellX, Int cellY, PathfindLayerEnum layer,
																Int iRadius, Bool center, Coord3D *dest)
{
	Coord3D adjustDest;
	PathfindCell *cellP = getCell(layer, cellX, cellY);
	if (cellP==nullptr) return false;
	switch (cellP->getType())
	{
		case PathfindCell::CELL_CLIFF:
		case PathfindCell::CELL_WATER:
		case PathfindCell::CELL_IMPASSABLE:
			return false;  // no final destinations on cliffs, water, etc.
	}
	if (checkDestination(nullptr, cellX, cellY, layer, iRadius, center)) {
		adjustCoordToCell(cellX, cellY,  center, adjustDest, cellP->getLayer());
		*dest = adjustDest;
		return true;
	}
	return false;
}

/**
 * Find an unoccupied spot for a unit to land at.
 * Returns false if there are no spots available within a reasonable radius.
 */
Bool Pathfinder::adjustToLandingDestination(Object *obj, Coord3D *dest)
{
	Int iRadius;
	Bool center;
	getRadiusAndCenter(obj, iRadius, center);
	ICoord2D cell;
	Coord3D adjustDest = *dest;

	Region3D extent;
	TheTerrainLogic->getMaximumPathfindExtent(&extent);
	// If the object is off the map & the goal is off the map, it is a scripted setup, so just
	// go to the dest.
	if (!extent.isInRegionNoZ(*dest)) {
		if (!extent.isInRegionNoZ(*obj->getPosition())) {
			return true;
		}
	}

	if (!center) {
		adjustDest.x += PATHFIND_CELL_SIZE_F/2;
		adjustDest.y += PATHFIND_CELL_SIZE_F/2;
	}
	worldToCell( &adjustDest, &cell );

	Int limit = MAX_ADJUSTMENT_CELL_COUNT;
	Int i, j;
	i = cell.x;
	j = cell.y;
	PathfindLayerEnum layer = TheTerrainLogic->getLayerForDestination(dest);
	if (checkForLanding(i,j, layer, iRadius, center, dest)) {
		return true;
	}

	Int delta=1;
	Int count;
	while (limit>0) {
		for (count = delta; count>0; count--) {
			i++;
			limit--;
			if (checkForLanding(i,j, layer, iRadius, center, dest)) {
				return true;
			}
		}
		for (count = delta; count>0; count--) {
			j++;
			limit--;
			if (checkForLanding(i,j, layer, iRadius, center, dest)) {
				return true;
			}
		}
		delta++;
		for (count = delta; count>0; count--) {
			i--;
			limit--;
			if (checkForLanding(i,j, layer, iRadius, center, dest)) {
				return true;
			}
		}
		for (count = delta; count>0; count--) {
			j--;
			limit--;
			if (checkForLanding(i,j, layer, iRadius, center, dest)) {
				return true;
			}
		}
		delta++;
	}
	return false;
}


/**
 * Find an unoccupied spot for a unit to move to.
 * Returns false if there are no spots available within a reasonable radius.
 */
Bool Pathfinder::adjustDestination(Object *obj, const LocomotorSet& locomotorSet, Coord3D *dest, const Coord3D *groupDest)
{
	if( obj->isKindOf(KINDOF_PROJECTILE) )
	{
		return true; // missiles can go wherever they want to. jba.
	}

	Bool isHuman = true;
	if (obj && obj->getControllingPlayer() && (obj->getControllingPlayer()->getPlayerType()==PLAYER_COMPUTER)) {
		isHuman = false; // computer gets to cheat.
	}
	Int iRadius;
	Bool center;
	getRadiusAndCenter(obj, iRadius, center);
	ICoord2D cell;
	Coord3D cellDest = *dest;
	if (!center) {
		cellDest.x += PATHFIND_CELL_SIZE_F/2;
		cellDest.y += PATHFIND_CELL_SIZE_F/2;
	}
	worldToCell( &cellDest, &cell );
	PathfindLayerEnum layer = TheTerrainLogic->getLayerForDestination(dest);
	if (groupDest) {
		layer = TheTerrainLogic->getLayerForDestination(groupDest);
	}

	Int i = cell.x;
	Int j = cell.y;
	// Check the center cell
#if RETAIL_COMPATIBLE_PATHFINDING
	if (checkForAdjust(obj, locomotorSet, isHuman, i, j, layer, iRadius, center, dest, groupDest)) {
		return true;
	}
#else
	Coord3D adjustDest = *dest;
	if (checkForAdjust(obj, locomotorSet, isHuman, i, j, layer, iRadius, center, &adjustDest, groupDest)) {
		// TheSuperHackers @bugfix stephanmeesters 15/06/2026 Destination adjustment always snaps to the nearest grid cell
		// even when no adjustment is necessary because there are no obstructions. For single units this adjustment
		// can be skipped in order to provide more accurate movement, which is especially noticeable for chinooks.
		const Bool singleUnit = obj && obj->getGroup() && obj->getGroup()->getCount() == 1;
		const Bool useExactDestination = isHuman && singleUnit;
		if (!useExactDestination) {
			*dest = adjustDest;
		}
		return true;
	}
#endif

	// TheSuperHackers @info Expanding counter-clockwise spiral search around center cell C. Each full lap walks right->up->left->down.
	// After every pair of directions (right+up, then left+down) length of the segment grows by 1.
	//
	//    <------  12
	//    4  3  2  11
	//    5  C  1  10
	//    6  7  8  9
	//
	Int limit = MAX_ADJUSTMENT_CELL_COUNT;
	Int segmentLength = 1;
	const ICoord2D directions[4] = { {1, 0}, {0, 1}, {-1, 0}, {0, -1} };
	while (limit>0) {
		for (Int dir = 0; dir < 4; dir++) {
			for (Int count = segmentLength; count>0; count--) {
				i+=directions[dir].x;
				j+=directions[dir].y;
				limit--;
				if (checkForAdjust(obj, locomotorSet, isHuman, i, j, layer, iRadius, center, dest, groupDest)) {
					return true;
				}
			}
			if (dir & 1) {
				segmentLength++;
			}
		}
	}

	if (groupDest) {
		// Didn't work, so just do simple adjust.
		return(adjustDestination(obj, locomotorSet, dest, nullptr));
	}
	return false;
}

Bool Pathfinder::checkForTarget(const Object *obj, 	Int cellX, Int cellY, const Weapon *weapon,
																const Object *victim, const Coord3D *victimPos,
																Int iRadius, Bool center,Coord3D *dest)
{
	Coord3D adjustDest;
	if (checkDestination(obj, cellX, cellY, LAYER_GROUND, iRadius, center)) {
		adjustCoordToCell(cellX, cellY,  center, adjustDest, LAYER_GROUND);
		if (weapon->isGoalPosWithinAttackRange( obj, &adjustDest, victim, victimPos ))	{
			*dest = adjustDest;
			return true;
		}
	}
	return false;
}

/**
 * Find an unoccupied spot for a unit to move to that can fire at victim.
 * Returns false if there are no spots available within a reasonable radius.
 */
Bool Pathfinder::adjustTargetDestination(const Object *obj, const Object *target, const Coord3D *targetPos,
																				 const Weapon *weapon, Coord3D *dest)
{
	Int iRadius;
	Bool center;
	getRadiusAndCenter(obj, iRadius, center);
	ICoord2D cell;
	Coord3D adjustDest = *dest;
	if (!center) {
		adjustDest.x += PATHFIND_CELL_SIZE_F/2;
		adjustDest.y += PATHFIND_CELL_SIZE_F/2;
	}
	if (worldToCell( &adjustDest, &cell )) {
		return false; // outside of bounds.
	}

	Int limit = MAX_ADJUSTMENT_CELL_COUNT;
	Int i, j;
	i = cell.x;
	j = cell.y;
	if (checkForTarget(obj, i,j, weapon, target, targetPos, iRadius, center, dest)) {
		return true;
	}

	Int delta=1;
	Int count;
	while (limit>0) {
		for (count = delta; count>0; count--) {
			i++;
			limit--;
			if (checkForTarget(obj, i,j, weapon, target, targetPos, iRadius, center, dest)) {
				return true;
			}
		}
		for (count = delta; count>0; count--) {
			j++;
			limit--;
			if (checkForTarget(obj, i,j, weapon, target, targetPos, iRadius, center, dest)) {
				return true;
			}
		}
		delta++;
		for (count = delta; count>0; count--) {
			i--;
			limit--;
			if (checkForTarget(obj, i,j, weapon, target, targetPos, iRadius, center, dest)) {
				return true;
			}
		}
		for (count = delta; count>0; count--) {
			j--;
			limit--;
			if (checkForTarget(obj, i,j, weapon, target, targetPos, iRadius, center, dest)) {
				return true;
			}
		}
		delta++;
	}
	return false;
}

Bool Pathfinder::checkForPossible(Bool isCrusher, Int fromZone,  Bool center, const LocomotorSet& locomotorSet,
																	Int cellX, Int cellY, PathfindLayerEnum layer, Coord3D *dest, Bool startingInObstacle)
{
	PathfindCell *goalCell = getCell(layer, cellX, cellY);
	if (!goalCell) return false;
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
	if (goalCell->getType() == PathfindCell::CELL_OBSTACLE) return false;
#else
	if (IS_IMPASSABLE(goalCell->getType())) return false;
#endif
	Int zone2 =  m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), isCrusher, goalCell->getZone());
	if (startingInObstacle) {
		zone2 = m_zoneManager.getEffectiveTerrainZone(zone2);
	}
	if (fromZone==zone2) {
		adjustCoordToCell(cellX, cellY,  center, *dest, layer);
		return true;
	}
	return false;
}

/**
 * Find a pathable spot near the destination.
 * Returns false if there are no spots available within a reasonable radius.
 */
Bool Pathfinder::adjustToPossibleDestination(Object *obj, const LocomotorSet& locomotorSet,
																						 Coord3D *dest)
{
	Int radius;
	Bool center;
	getRadiusAndCenter(obj, radius, center);
	ICoord2D goalCellNdx;
	Coord3D adjustDest = *dest;
	if (!center) {
		adjustDest.x += PATHFIND_CELL_SIZE_F/2;
		adjustDest.y += PATHFIND_CELL_SIZE_F/2;
	}
	if (worldToCell( &adjustDest, &goalCellNdx )) {
		return false; // outside of bounds.
	}

	// determine goal cell
	PathfindCell *goalCell;
	PathfindLayerEnum destinationLayer = TheTerrainLogic->getLayerForDestination(dest);

	goalCell = getCell(destinationLayer, goalCellNdx.x, goalCellNdx.y);


	Coord3D from = *obj->getPosition();

	// determine start cell
	ICoord2D startCellNdx;
	worldToCell(&from, &startCellNdx);
	PathfindLayerEnum layer = LAYER_GROUND;
	if (obj) {
		layer = obj->getLayer();
	}
	PathfindCell *parentCell = getClippedCell( layer, &from );
	if (parentCell == nullptr) {
		return false;
	}

	Int zone1, zone2;
	Bool isCrusher = obj ? obj->getCrusherLevel() > 0 : false;
	zone1 = m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), isCrusher, parentCell->getZone());
	Bool isObstacle = false;
	if (parentCell->getType() == PathfindCell::CELL_OBSTACLE)	{
		isObstacle = true;
	}
	if (isObstacle) {
		zone1 = m_zoneManager.getEffectiveTerrainZone(zone1);
		zone1 = m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), isCrusher, zone1);
	}

	zone2 =  m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), isCrusher, goalCell->getZone());

	if (zone1 == zone2) {
		if (checkDestination(obj, goalCellNdx.x, goalCellNdx.y, destinationLayer, radius, center)) {
			return true;
		}
	}

	Int limit = MAX_ADJUSTMENT_CELL_COUNT;
	Int i, j;
	i = goalCellNdx.x;
	j = goalCellNdx.y;

	Int delta=1;
	Int count;
	while (limit>0) {
		for (count = delta; count>0; count--) {
			i++;
			limit--;
			if (checkForPossible(isCrusher, zone1, center, locomotorSet, i,j, destinationLayer, dest, isObstacle)) {
				if (checkDestination(obj, i, j, destinationLayer, radius, center)) {
					return true;
				}
			}
		}
		for (count = delta; count>0; count--) {
			j++;
			limit--;
			if (checkForPossible(isCrusher, zone1, center, locomotorSet, i,j, destinationLayer, dest, isObstacle)) {
				if (checkDestination(obj, i, j, destinationLayer, radius, center)) {
					return true;
				}
			}
		}
		delta++;
		for (count = delta; count>0; count--) {
			i--;
			limit--;
			if (checkForPossible(isCrusher, zone1, center, locomotorSet, i,j, destinationLayer, dest, isObstacle)) {
				if (checkDestination(obj, i, j, destinationLayer, radius, center)) {
					return true;
				}
			}
		}
		for (count = delta; count>0; count--) {
			j--;
			limit--;
			if (checkForPossible(isCrusher, zone1, center, locomotorSet, i,j, destinationLayer, dest, isObstacle)) {
				if (checkDestination(obj, i, j, destinationLayer, radius, center)) {
					return true;
				}
			}
		}
		delta++;
	}
	return false;
}


/**
 * Queues an object to do a pathfind.
 * It will call the object's ai update->doPathfind() during processPathfindQueue().
 */
Bool Pathfinder::queueForPath(ObjectID id)
{
#ifdef DEBUG_LOGGING
	{
		Object *tmpObj = TheGameLogic->findObjectByID(id);
		if (tmpObj) {
			AIUpdateInterface *tmpAI = tmpObj->getAIUpdateInterface();
			if (tmpAI) {
				const Coord3D* pos = tmpAI->friend_getRequestedDestination();
				DEBUG_ASSERTLOG(pos->x != 0.0 && pos->y != 0.0, ("Queueing pathfind to (0, 0), usually a bug. (Unit Name: '%s', Type: '%s')", tmpObj->getName().str(), tmpObj->getTemplate()->getName().str()));
			}
		}
	}
#endif

	/* Check & see if we are already queued. */
	Int membershipSlot = findPathfindRequestMembership(id);
	if (membershipSlot >= 0)
	{
		const Int queueSlot = m_pathfindRequestMembership[membershipSlot].queueSlot;
		if (queueSlot >= 0 && queueSlot < PATHFIND_QUEUE_LEN &&
			m_queuedPathfindRequests[queueSlot] == id)
		{
#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
			++s_pathfindQueueDuplicateCount;
#endif
			return true;
		}
		DEBUG_CRASH(("Stale pathfind request membership entry."));
		erasePathfindRequestMembership(id, queueSlot);
	}

	// Tail is the first available slot.
	Int nextSlot = m_queuePRTail+1;
	if (nextSlot >= PATHFIND_QUEUE_LEN) {
		nextSlot = 0;
	}
	if (nextSlot==m_queuePRHead) {
#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
		++s_pathfindQueueFullCount;
		if (s_pathfindQueueFullCount == 1 || (s_pathfindQueueFullCount & 255) == 0)
		{
			DEBUG_LOG(("PATHFIND_QUEUE_FULL frame %u id %d depth %d full_count %u",
				TheGameLogic ? TheGameLogic->getFrame() : 0u,
				id,
				GetPathfindQueueDepth(m_queuePRHead, m_queuePRTail),
				s_pathfindQueueFullCount));
		}
#endif
		DEBUG_CRASH(("Ran out of pathfind queue slots."));
		return false;
	}
	membershipSlot = findPathfindRequestMembershipInsertSlot(id);
	if (membershipSlot < 0)
	{
		DEBUG_CRASH(("Ran out of pathfind request membership slots."));
		return false;
	}
	PathfindRequestMembershipEntry &membership = m_pathfindRequestMembership[membershipSlot];
	membership.objectID = id;
	membership.queueSlot = m_queuePRTail;
	m_queuedPathfindRequests[m_queuePRTail] = id;
	m_queuePRTail = nextSlot;
#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
	++s_pathfindQueueEnqueueCount;
	const UnsignedInt depth = static_cast<UnsignedInt>(GetPathfindQueueDepth(m_queuePRHead, m_queuePRTail));
	if (depth > s_pathfindQueueHighWater)
		s_pathfindQueueHighWater = depth;
#endif
	return true;
}

#if defined(RTS_DEBUG)
void Pathfinder::doDebugIcons() {
	const Int FRAMES_TO_SHOW_OBSTACLES = 100;
	extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);
	// render AI debug information
	if (TheGlobalData->m_debugAI!=AI_DEBUG_CELLS && TheGlobalData->m_debugAI!=AI_DEBUG_TERRAIN) {
		return;
	}

		RGBColor color;
		color.red = color.green = color.blue = 0;
		addIcon(nullptr, 0, 0, color);	 // clear.
		Coord3D topLeftCorner;
		Bool showCells = TheGlobalData->m_debugAI==AI_DEBUG_CELLS;
		Int i;
		for (i=0; i<=LAYER_LAST; i++) {
			m_layers[i].doDebugIcons();
		}
		if (!showCells)	{
			frameToShowObstacles = TheGameLogic->getFrame()+FRAMES_TO_SHOW_OBSTACLES;
			//return;
		}
		// show the pathfind grid
		for( int j=0; j<getExtent()->y; j++ )
		{
			topLeftCorner.y = (Real)j * PATHFIND_CELL_SIZE_F;

			for( int i=0; i<getExtent()->x; i++ )
			{
				topLeftCorner.x = (Real)i * PATHFIND_CELL_SIZE_F;

				color.red = color.green = color.blue = 0;
				Bool empty = true;

				const PathfindCell *cell = TheAI->pathfinder()->getCell( LAYER_GROUND, i, j );
				if (cell)
				{
					switch (cell->getType())
					{
						case PathfindCell::CELL_CLIFF:
							color.red = 1;
							empty = false;
							break;
						case PathfindCell::CELL_BRIDGE_IMPASSABLE:
							color.blue = color.red = 1;
							empty = false;
							break;
						case PathfindCell::CELL_IMPASSABLE:
							color.green = 1;
							empty = false;
							break;

						case PathfindCell::CELL_WATER:
							color.blue = 1;
							empty = false;
							break;

						case PathfindCell::CELL_RUBBLE:
							color.red = 1;
							color.green = 0.5;
							empty = false;
							break;

						case PathfindCell::CELL_OBSTACLE:
							color.red = color.green = 1;
							empty = false;
							break;
						default:
							if (cell->getPinched()) {
								color.blue = color.green = 0.7f;
								empty = false;
							}
							break;
					}
				}
				if (showCells) {
					empty = true;
					color.red = color.green = color.blue = 0;
					if (empty && cell) {
						if (cell->getFlags()!=PathfindCell::NO_UNITS) {
							empty = false;
							if (cell->getFlags() == PathfindCell::UNIT_GOAL) {
								color.red = 1;
							}	else if (cell->getFlags() == PathfindCell::UNIT_PRESENT_FIXED) {
								color.green = color.blue = color.red = 1;
							}	else if (cell->getFlags() == PathfindCell::UNIT_PRESENT_MOVING) {
								color.green = 1;
							}	else {
								color.green = color.red = 1;
							}
						}
						if (cell->isAircraftGoal()) {
							empty = false;
							color.red = 0;
							color.green = color.blue = 1;
						}
					}
				}
				if (!empty) {
					Coord3D loc;
					loc.x = topLeftCorner.x + PATHFIND_CELL_SIZE_F/2.0f;
					loc.y = topLeftCorner.y + PATHFIND_CELL_SIZE_F/2.0f;
					loc.z = TheTerrainLogic->getGroundHeight(loc.x , loc.y);
					addIcon(&loc, PATHFIND_CELL_SIZE_F*0.8f, FRAMES_TO_SHOW_OBSTACLES-1, color);
				}
			}

	}
}
#endif


//-------------------------------------------------------------------------------------------------
/**
 * Create an aircraft path.  Just jogs around tall buildings marked with KINDOF_AIRCRAFT_PATH_AROUND.
 */
Path *Pathfinder::getAircraftPath( const Object *obj, const Coord3D *to )
{
	// for now, quick path objects don't pathfind, generally airborne units
	// build a trivial one-node path containing destination, then avoid buildings.
	Path *thePath = newInstance(Path);
	const AIUpdateInterface *ai = obj->getAI();
	ObjectID avoidObject = INVALID_ID;
	if (ai) {
		avoidObject = ai->getBuildingToNotPathAround();
	}

	// If it is an aircraft that circles (like raptors & migs) we need to adjust the destination
	// to one that doesn't clip buildings.
	Bool checkClips = false;
	if (ai && ai->getCurLocomotor()) {
		if (ai->getCurLocomotor()->getAppearance() == LOCO_WINGS) {
			checkClips = true;
		}
	}

	Real radius = 100;
	Coord3D adjDest = *to;
	if (checkClips) {
		circleClipsTallBuilding(obj->getPosition(), to, radius, avoidObject, &adjDest);
	}
	thePath->prependNode(&adjDest, LAYER_GROUND);
	Coord3D pos = *obj->getPosition();
	pos.z = to->z;
	thePath->prependNode( &pos, LAYER_GROUND );
	Int limit = 20;
	PathNode *curNode = thePath->getFirstNode();
	while (curNode && curNode->getNext()) {
		Coord3D newPos1, newPos2, newPos3;
		if (segmentIntersectsTallBuilding(curNode, curNode->getNext(), avoidObject, &newPos1, &newPos2, &newPos3)) {
			PathNode *newNode3 = newInstance(PathNode);
			newNode3->setPosition( &newPos3 );
			newNode3->setLayer(LAYER_GROUND);
			curNode->append(newNode3);
			PathNode *newNode2 = newInstance(PathNode);
			newNode2->setPosition( &newPos2 );
			newNode2->setLayer(LAYER_GROUND);
			curNode->append(newNode2);
			PathNode *newNode1 = newInstance(PathNode);
			newNode1->setPosition( &newPos1 );
			newNode1->setLayer(LAYER_GROUND);
			curNode->append(newNode1);
			curNode = newNode2;
		}
		curNode = curNode->getNext();
		limit--;
		if (limit<0) break;
	}

	curNode = thePath->getFirstNode();
	while (curNode && curNode->getNext()) {
		curNode->setNextOptimized(curNode->getNext());
		curNode = curNode->getNext();
	}
	thePath->markOptimized();
	if (TheGlobalData->m_debugAI==AI_DEBUG_PATHS) {
		TheAI->pathfinder()->setDebugPath(thePath);
	}

	return thePath;
}

/**
 * Process some path requests in the pathfind queue.
 */
//DECLARE_PERF_TIMER(processPathfindQueue)
void Pathfinder::processPathfindQueue()
{
	//USE_PERF_TIMER(processPathfindQueue)
	if (!m_isMapReady) {
	#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
		++s_pathfindMapDeferCount;
	#endif
		return;
	}
#ifdef DEBUG_QPF
#ifdef DEBUG_LOGGING
	Int startTimeMS = ::GetTickCount();
	__int64 startTime64;
	double timeToUpdate=0.0f;
	__int64 endTime64,freq64;
	QueryPerformanceFrequency((LARGE_INTEGER *)&freq64);
	QueryPerformanceCounter((LARGE_INTEGER *)&startTime64);
#endif
#endif

	if (m_zoneManager.needToCalculateZones()) {
#if defined(_WIN64) && RTS_ZEROHOUR
		rts::producer_cpu::Scope zones(rts::producer_cpu::PathZoneRebuild);
#endif
		m_zoneManager.calculateZones(m_map, m_layers, m_extent);
	#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
		++s_pathfindZoneDeferCount;
	#endif
		return;
	}

	// Get the current logical extent.
	Region3D terrainExtent;
	TheTerrainLogic->getExtent( &terrainExtent );
	IRegion2D bounds;
	bounds.lo.x = REAL_TO_INT_FLOOR(terrainExtent.lo.x / PATHFIND_CELL_SIZE_F);
	bounds.hi.x = REAL_TO_INT_FLOOR(terrainExtent.hi.x / PATHFIND_CELL_SIZE_F);
	bounds.lo.y = REAL_TO_INT_FLOOR(terrainExtent.lo.y / PATHFIND_CELL_SIZE_F);
	bounds.hi.y = REAL_TO_INT_FLOOR(terrainExtent.hi.y / PATHFIND_CELL_SIZE_F);
	bounds.hi.x--;
	bounds.hi.y--;
	m_logicalExtent = bounds;

	m_cumulativeCellsAllocated = 0;	// Number of pathfind cells examined.
	Int pathsFound = 0;
	Int queueOrder = 0;
#if !defined(_MSC_VER) || _MSC_VER >= 1300
	DirectPathQueueBatchContext directPathBatchContext;
	OrdinaryPathQueueBatchContext ordinaryPathBatchContext;
	m_directPathBatchContext = nullptr;
	m_ordinaryPathBatchContext = nullptr;
	if (rts::UseParallelSimulation() && ShouldUseDirectPathAuthority())
	{
		rts::JobSystem &jobs = rts::JobSystem::instance();
		if (jobs.isRunning() && jobs.isCurrentThread(rts::JOB_OWNER_GAME) &&
			jobs.workerCount() > 1)
		{
			directPathBatchContext.generation = m_navigationRevision;
			Bool storageReady = TRUE;
			try
			{
				directPathBatchContext.entries.reserve(
					rts::DETERMINISTIC_DIRECT_PATH_MAX_BATCH_REQUESTS);
			}
			catch (...)
			{
				storageReady = FALSE;
			}
			Int scanSlot = m_queuePRHead;
			Int scanOrder = 0;
			while (storageReady && scanSlot != m_queuePRTail &&
				scanOrder < rts::DETERMINISTIC_DIRECT_PATH_MAX_BATCH_REQUESTS)
			{
				const ObjectID requestID = m_queuedPathfindRequests[scanSlot];
				Object *obj = TheGameLogic->findObjectByID(requestID);
				AIUpdateInterface *ai = obj ? obj->getAIUpdateInterface() : nullptr;
				if (ai && ai->isOrdinaryFinalPathRequestForBatch())
				{
					try
					{
						directPathBatchContext.entries.emplace_back();
					}
					catch (...)
					{
						storageReady = FALSE;
						break;
					}
					DirectPathQueueBatchEntry &entry =
						directPathBatchContext.entries.back();
					if (!captureDirectPathBatchEntry(obj, ai, obj->getPosition(),
						ai->getRequestedPathDestinationForBatch(), scanOrder, entry))
					{
						directPathBatchContext.entries.pop_back();
					}
				}
				scanSlot = scanSlot + 1;
				if (scanSlot >= PATHFIND_QUEUE_LEN)
					scanSlot = 0;
				++scanOrder;
			}

			if (!directPathBatchContext.entries.empty())
			{
				m_directPathBatchContext = &directPathBatchContext;
				const std::size_t requestCount =
					directPathBatchContext.entries.size();
				if (requestCount >= 2 &&
					m_navigationRevision == directPathBatchContext.generation)
				{
					std::array<rts::DirectPathSnapshot,
						rts::DETERMINISTIC_DIRECT_PATH_MAX_BATCH_REQUESTS> snapshots;
					for (std::size_t i = 0; i < requestCount; ++i)
					{
						DirectPathQueueBatchEntry &entry =
							directPathBatchContext.entries[i];
						entry.batchIndex = i;
						entry.snapshot.callbacks = entry.callbackFacts.data();
						entry.snapshot.startNeighbors = entry.neighborFacts.data();
						snapshots[i] = entry.snapshot;
					}
					#if defined(_WIN64)
					directPathBatchContext.performanceBatch =
						BeginPathPerformanceBatch(1,
							TheGameLogic ? TheGameLogic->getFrame() : 0u);
					directPathBatchContext.performanceReferenceLedger =
						GetPathPerformanceReferenceLedger();
					if (directPathBatchContext.performanceReferenceLedger != nullptr &&
						directPathBatchContext.performanceReferenceLedger->traceRequested() &&
						TheGameLogic != nullptr)
					directPathBatchContext.performanceReferenceAttempt =
							TheGameLogic->beginPerformanceReceiptAttempt(
								rts::performance::KERNEL_PERFORMANCE_PATH, 1);
					directPathBatchContext.performanceCompletion.reset(requestCount);
					#endif
					#if defined(_WIN64) && RTS_ZEROHOUR
					rts::producer_cpu::Scope directBatch(rts::producer_cpu::PathDirectBatch);
					#endif
					const Bool completed = directPathBatchContext.batch.executeSynchronously(
						jobs, snapshots.data(), requestCount, 50
						#if defined(_WIN64)
						, &directPathBatchContext.performanceBatch
						, directPathBatchContext.performanceReferenceLedger
						, &directPathBatchContext.performanceReferenceBatch
						, directPathBatchContext.performanceReferenceAttempt
						#endif
						) ? TRUE : FALSE;
					#if defined(_WIN64) && RTS_ZEROHOUR
					directBatch.finish();
					#endif
					const rts::DeterministicDirectPathBatchExecutionSnapshot execution =
						directPathBatchContext.batch.executionSnapshot();
					#if defined(_WIN64)
					directPathBatchContext.performanceAdmitted =
						execution.referenceAdmissionAccepted ||
						execution.submittedJobCount != 0 ? TRUE : FALSE;
					#endif
					s_directPathSubmittedCount += static_cast<UnsignedInt>(
						execution.submittedJobCount);
					s_directPathWorkerExecutedCount += static_cast<UnsignedInt>(
						execution.workerExecutedJobCount);
					s_directPathOwnerHelpedCount += static_cast<UnsignedInt>(
						execution.ownerExecutedJobCount);
					s_directPathExecutedCount += static_cast<UnsignedInt>(
						execution.workerExecutedJobCount +
						execution.ownerExecutedJobCount);
					if (execution.peakActiveWorkers > s_directPathPeakActiveWorkers)
						s_directPathPeakActiveWorkers = execution.peakActiveWorkers;
					directPathBatchContext.multiWorkerExecution =
						rts::IsDeterministicDirectPathConcurrentMultiWorkerBatch(
							execution) ? TRUE : FALSE;
					if (execution.timedOut)
						++s_directPathTimeoutCount;
					if (completed && execution.completed &&
						m_navigationRevision == directPathBatchContext.generation)
					{
						directPathBatchContext.ready = TRUE;
					}
					else if (completed && execution.completed)
					{
						s_directPathStaleCount += static_cast<UnsignedInt>(requestCount);
					}
					else if (execution.submittedJobCount != 0 && !execution.timedOut)
					{
						s_directPathFailureCount += static_cast<UnsignedInt>(requestCount);
					}
				}
			}
		}
	}
	if (ShouldPrepareOrdinaryPathWork())
	{
		rts::JobSystem &jobs = rts::JobSystem::instance();
		if (jobs.isRunning() && jobs.isCurrentThread(rts::JOB_OWNER_GAME) &&
			jobs.workerCount() > 0)
		{
			// First capture only request-local owner facts.  The full immutable
			// grid is expensive and is published only when this exact FIFO scan
			// finds enough admissible work for the selected execution mode.
			ordinaryPathBatchContext.generation = m_navigationRevision;
			Bool storageReady = TRUE;
			Int scanSlot = m_queuePRHead;
			Int scanOrder = 0;
			while (storageReady && scanSlot != m_queuePRTail)
			{
				const ObjectID requestID = m_queuedPathfindRequests[scanSlot];
				Object *obj = TheGameLogic->findObjectByID(requestID);
				AIUpdateInterface *ai = obj ? obj->getAIUpdateInterface() : nullptr;
				if (ai && ai->isOrdinaryFinalPathRequestForBatch())
				{
					try
					{
						ordinaryPathBatchContext.entries.emplace_back();
					}
					catch (...)
					{
						storageReady = FALSE;
						break;
					}
					OrdinaryPathQueueBatchEntry &entry =
						ordinaryPathBatchContext.entries.back();
					if (!captureOrdinaryPathBatchEntry(obj, ai, obj->getPosition(),
						ai->getRequestedPathDestinationForBatch(), scanOrder, entry,
						ordinaryPathBatchContext))
					{
						ordinaryPathBatchContext.entries.pop_back();
					}
				}
				scanSlot = scanSlot + 1;
				if (scanSlot >= PATHFIND_QUEUE_LEN)
					scanSlot = 0;
				++scanOrder;
			}

			const std::size_t requestCount =
				ordinaryPathBatchContext.entries.size();
			const Bool shadowMode = rts::UseSimulationShadowOracle() ? TRUE : FALSE;
			const Bool authorityMode = ShouldUseOrdinaryPathAuthority();
			const Bool enoughEligibleRequests =
				rts::ShouldCaptureOrdinaryNavigationSnapshot(requestCount,
					shadowMode != FALSE, authorityMode != FALSE,
					jobs.workerCount()) ? TRUE : FALSE;
			const Bool executeBatch = storageReady && enoughEligibleRequests &&
				m_navigationRevision == ordinaryPathBatchContext.generation &&
				captureOrdinaryNavigationSnapshot(ordinaryPathBatchContext);
			if (executeBatch)
			{
				try
				{
					ordinaryPathBatchContext.requests.resize(requestCount);
				}
				catch (...)
				{
					storageReady = FALSE;
				}
			}
			if (executeBatch && storageReady)
			{
				for (std::size_t i = 0; i < requestCount; ++i)
				{
					OrdinaryPathQueueBatchEntry &entry =
						ordinaryPathBatchContext.entries[i];
					entry.batchIndex = i;
					ordinaryPathBatchContext.requests[i].search = entry.request;
					ordinaryPathBatchContext.requests[i].ownerToken = entry.ownerToken;
				}
				#if defined(_WIN64)
				ordinaryPathBatchContext.performanceBatch =
					BeginPathPerformanceBatch(0,
						TheGameLogic ? TheGameLogic->getFrame() : 0u);
				ordinaryPathBatchContext.performanceReferenceLedger =
					GetPathPerformanceReferenceLedger();
				if (ordinaryPathBatchContext.performanceReferenceLedger != nullptr &&
					ordinaryPathBatchContext.performanceReferenceLedger->traceRequested() &&
					TheGameLogic != nullptr)
				ordinaryPathBatchContext.performanceReferenceAttempt =
						TheGameLogic->beginPerformanceReceiptAttempt(
							rts::performance::KERNEL_PERFORMANCE_PATH, 0);
				ordinaryPathBatchContext.performanceCompletion.reset(requestCount);
				#endif
				m_ordinaryPathBatchContext = &ordinaryPathBatchContext;
				#if defined(_WIN64) && RTS_ZEROHOUR
				rts::producer_cpu::Scope ordinaryBatch(rts::producer_cpu::PathOrdinaryBatch);
				#endif
				const Bool completed = ordinaryPathBatchContext.batch.executeSynchronously(
					jobs, ordinaryPathBatchContext.grid,
					ordinaryPathBatchContext.requests.data(), requestCount, 100
					#if defined(_WIN64)
					, &ordinaryPathBatchContext.performanceBatch
					, ordinaryPathBatchContext.performanceReferenceLedger
					, &ordinaryPathBatchContext.performanceReferenceBatch
					, nullptr
					, ordinaryPathBatchContext.performanceReferenceAttempt
					#endif
					) ?
					TRUE : FALSE;
				#if defined(_WIN64) && RTS_ZEROHOUR
				ordinaryBatch.finish();
				#endif
				const rts::DeterministicOrdinaryPathBatchExecutionSnapshot execution =
					ordinaryPathBatchContext.batch.executionSnapshot();
				#if defined(_WIN64)
				ordinaryPathBatchContext.performanceAdmitted =
					execution.referenceAdmissionAccepted ||
					execution.submittedRangeJobCount != 0 ? TRUE : FALSE;
				#endif
				if (execution.submittedRangeJobCount != 0)
					s_ordinaryPathSubmittedRequestCount +=
						static_cast<UnsignedInt>(requestCount);
				s_ordinaryPathSubmittedRangeCount += static_cast<UnsignedInt>(
					execution.submittedRangeJobCount);
				s_ordinaryPathWorkerExecutedRangeCount += static_cast<UnsignedInt>(
					execution.workerExecutedRangeJobCount);
				s_ordinaryPathOwnerHelpedRangeCount += static_cast<UnsignedInt>(
					execution.ownerExecutedRangeJobCount);
				s_ordinaryPathFailedRangeCount += static_cast<UnsignedInt>(
					execution.failedRangeJobCount);
				s_ordinaryPathPhysicalWorkerMask |= static_cast<UnsignedInt>(
					execution.physicalWorkerMask & 0xffffffffU);
				if (execution.distinctPhysicalWorkerCount >
					s_ordinaryPathDistinctPhysicalWorkerCount)
				{
					s_ordinaryPathDistinctPhysicalWorkerCount =
						execution.distinctPhysicalWorkerCount;
				}
				if (!execution.physicalWorkerMaskComplete ||
					(execution.physicalWorkerMask >> 32) != 0)
				{
					s_ordinaryPathPhysicalWorkerMaskComplete = FALSE;
				}
				for (std::size_t i = 0; i < requestCount; ++i)
				{
					if (ordinaryPathBatchContext.batch.requestExecutionSnapshot(i).state ==
						rts::DIRECT_PATH_EXECUTION_WORKER)
					{
						++s_ordinaryPathWorkerExecutedRequestCount;
					}
				}
				if (execution.peakActiveWorkers > s_ordinaryPathPeakActiveWorkers)
					s_ordinaryPathPeakActiveWorkers = execution.peakActiveWorkers;
				if (requestCount >
					static_cast<std::size_t>(s_ordinaryPathMaximumBatchRequests))
					s_ordinaryPathMaximumBatchRequests =
						static_cast<UnsignedInt>(requestCount);
				if (execution.rangeCount > s_ordinaryPathMaximumRangeCount)
					s_ordinaryPathMaximumRangeCount = execution.rangeCount;
				if (execution.grainSize > s_ordinaryPathMaximumGrainSize)
					s_ordinaryPathMaximumGrainSize = execution.grainSize;
				ordinaryPathBatchContext.multiWorkerExecution =
					rts::IsDeterministicOrdinaryPathConcurrentMultiWorkerBatch(
						execution) ? TRUE : FALSE;
				if (execution.timedOut)
					++s_ordinaryPathTimeoutCount;
				if (completed && execution.completed &&
					m_navigationRevision == ordinaryPathBatchContext.generation)
				{
					ordinaryPathBatchContext.ready = TRUE;
				}
				else if (completed && execution.completed)
				{
					s_ordinaryPathStaleCount +=
						static_cast<UnsignedInt>(requestCount);
				}
				else if (execution.submittedRangeJobCount != 0 &&
					!execution.timedOut)
				{
					s_ordinaryPathValidationFailureCount +=
						static_cast<UnsignedInt>(requestCount);
				}
				#if defined(_WIN64)
				if (!ordinaryPathBatchContext.ready)
					ordinaryPathBatchContext.performanceCompletion.expectLegacyFallback();
				#endif
			}
		}
	}
#endif
	while (m_cumulativeCellsAllocated < PATHFIND_CELLS_PER_FRAME &&
		m_queuePRTail!=m_queuePRHead) {
		const ObjectID requestID = m_queuedPathfindRequests[m_queuePRHead];
		erasePathfindRequestMembership(requestID, m_queuePRHead);
		Object *obj = TheGameLogic->findObjectByID(requestID);
		m_queuedPathfindRequests[m_queuePRHead] = INVALID_ID;
		if (obj) {
			AIUpdateInterface *ai = obj->getAIUpdateInterface();
			if (ai) {
			#if !defined(_MSC_VER) || _MSC_VER >= 1300
				if (m_directPathBatchContext)
				{
					m_directPathBatchContext->activeQueueOrder = queueOrder;
					m_directPathBatchContext->activeObjectId = requestID;
				}
				if (m_ordinaryPathBatchContext)
				{
					m_ordinaryPathBatchContext->activeQueueOrder = queueOrder;
					m_ordinaryPathBatchContext->activeObjectId = requestID;
					m_ordinaryPathBatchContext->pendingShadowEntry =
						std::numeric_limits<std::size_t>::max();
				}
			#endif
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
				PathfindRouteEvent request;
				request.begin(requestID, m_navigationRevision, m_cumulativeCellsAllocated, true);
#endif
				ai->doPathfind(this);
				pathsFound++;
			}
		}
#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
	++s_pathfindQueueDequeueCount;
#endif
		m_queuePRHead = m_queuePRHead+1;
		if (m_queuePRHead >= PATHFIND_QUEUE_LEN) {
			m_queuePRHead = 0;
		}
		++queueOrder;
	}
#if !defined(_MSC_VER) || _MSC_VER >= 1300
	m_directPathBatchContext = nullptr;
	m_ordinaryPathBatchContext = nullptr;
#endif
	if (pathsFound > 0) {
		PROFILER_PLOT("PathfindCells", (double)m_cumulativeCellsAllocated);
		PROFILER_PLOT("PathfindPaths", (double)pathsFound);
	}
#if (defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)) && defined(DEBUG_LOGGING)
	const UnsignedInt currentFrame = TheGameLogic->getFrame();
	if (s_pathfindStatsLastReportFrame == 0 || currentFrame >= s_pathfindStatsLastReportFrame + 300)
	{
		DEBUG_LOG(("PATHFIND_STATS frame %u queue_depth %d queue_high_water %u enqueues %u duplicates %u full %u dequeues %u map_defers %u zone_defers %u cell_info_capacity %u cell_info_in_use %u cell_info_high_water %u cell_info_alloc_failures %u cells_cumulative %d paths_found_this_frame %d direct_eligible %u direct_submitted %u direct_executed %u direct_worker_executed %u direct_owner_helped %u direct_authoritative_commits %u direct_authoritative_multiworker_commits %u direct_stale_rejections %u direct_failures %u direct_serial_fallbacks %u direct_unsupported_authority %u direct_shadow_authority %u direct_stale_acceptance %u direct_malformed_acceptance %u direct_shadow_only %u direct_peak_active_workers %u direct_callback_range %u-%u",
			currentFrame,
			GetPathfindQueueDepth(m_queuePRHead, m_queuePRTail),
			s_pathfindQueueHighWater,
			s_pathfindQueueEnqueueCount,
			s_pathfindQueueDuplicateCount,
			s_pathfindQueueFullCount,
			s_pathfindQueueDequeueCount,
			s_pathfindMapDeferCount,
			s_pathfindZoneDeferCount,
			s_cellInfosToAllocate,
			s_pathfindCellInfoInUse,
			s_pathfindCellInfoHighWater,
			s_pathfindCellInfoAllocationFailureCount,
			m_cumulativeCellsAllocated,
			pathsFound,
			s_directPathEligibleCount,
			s_directPathSubmittedCount,
			s_directPathExecutedCount,
			s_directPathWorkerExecutedCount,
			s_directPathOwnerHelpedCount,
			s_directPathAuthoritativeCommitCount,
			s_directPathAuthoritativeMultiWorkerCommitCount,
			s_directPathStaleCount,
			s_directPathFailureCount,
			s_directPathSerialFallbackCount,
			s_directPathUnsupportedAuthorityCount,
			s_directPathShadowAuthorityCount,
			s_directPathStaleAuthorityCount,
			s_directPathMalformedAuthorityCount,
			s_directPathShadowOnlyCount,
			s_directPathPeakActiveWorkers,
			s_directPathMinCallbackCount,
			s_directPathMaxCallbackCount));
		s_pathfindStatsLastReportFrame = currentFrame;
	}
#endif
#ifdef DEBUG_QPF
	if (pathsFound>0) {
#ifdef DEBUG_LOGGING
		QueryPerformanceCounter((LARGE_INTEGER *)&endTime64);
		timeToUpdate = ((double)(endTime64-startTime64) / (double)(freq64));
		if (timeToUpdate>0.01f)
		{
			DEBUG_LOG(("%d Pathfind queue: %d paths, %d cells --", TheGameLogic->getFrame(), pathsFound, m_cumulativeCellsAllocated));
			DEBUG_LOG(("time %f (%f)", timeToUpdate, (::GetTickCount()-startTimeMS)/1000.0f));
		}
#endif
	}	
#endif
#if defined(RTS_DEBUG)
	doDebugIcons();
#endif

}


void Pathfinder::checkChangeLayers(PathfindCell *parentCell)
{
	if (parentCell->getConnectLayer() == LAYER_INVALID)
		return;

	ICoord2D newCellCoord = { parentCell->getXIndex(), parentCell->getYIndex() };
	PathfindCell *newCell = getCell(parentCell->getConnectLayer(), newCellCoord.x, newCellCoord.y );

	if (!newCell) {
		DEBUG_CRASH(("Couldn't find cell."));
		return;
	}

	// already on one of the lists
	if (newCell->hasInfo() && (newCell->getOpen() || newCell->getClosed())) {
		return;
	}

	if (!newCell->allocateInfo(newCellCoord)) {
		// Out of cells for pathing...
		return;
	}
	// compute cost of path thus far
	// keep track of path we're building - point back to cell we moved here from
	newCell->setParentCell(parentCell) ;
	// store cost of this path
	newCell->setCostSoFar(parentCell->getCostSoFar()); // same as parent cost
	newCell->setTotalCost(parentCell->getTotalCost());
	// insert newCell in open list such that open list is sorted, smallest total path cost first
	newCell->putOnSortedOpenList( m_openList );
}

bool Pathfinder::checkCellOutsideExtents(ICoord2D& cell) {
	return 	cell.x < m_logicalExtent.lo.x ||
					cell.x > m_logicalExtent.hi.x ||
					cell.y < m_logicalExtent.lo.y ||
					cell.y > m_logicalExtent.hi.y;
}


template <class Visit>
static Int walkPathfindLine(Pathfinder *pathfinder, const ICoord2D &start, const ICoord2D &end,
	PathfindLayerEnum layer, Visit visit, void *userData);

#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR && !defined(REAL_DIST)
#ifndef RTS_HAVE_COMPACT_ROUTE
static_assert(sizeof(PathfindCellInfo) == 64, "Route metadata must fit the existing record");
#endif
struct PathfindRoutePage
{
	// Warm independent bucket heads before the minimum advances. A tie
	// needs just the next FIFO link of the already accessed head. Never
	// retain addresses or assume that a key will still win after a ray,
	// a layer change or a 16-bit cost wrap.
	struct Window
	{
		enum { Width = 6, Empty = 65536 };
		unsigned previous = Empty, through = 0;
		unsigned visits = 0, heads = 0, ties = 0;

		void reset() { previous = Empty; }

		template<class Bucket, class Hint>
		void visit(unsigned key, unsigned long long costs, const Bucket *block, Hint hint)
		{
			++visits;
			// These bounds suppress duplicate hints only. A new or
			// repriced minimum always uses the ordinary live pop.
			const unsigned last = previous;
			previous = key;
			if (key == last || (key > last && key < through))
				return;
			through = key;
			// The minimum is the lowest occupied bit in its word.
			costs &= costs - 1;
			for (int i = 0; i < Width && costs; ++i) {
				unsigned long bit;
				_BitScanForward64(&bit, costs);
				hint(block[bit].first);
				through = (key & ~63u) + bit;
				++heads;
				costs &= costs - 1;
			}
		}
	};

	// Dispatch once per page so the default pop has no window state or
	// per-head switch. The active variant adds hints only after a real pop.
	template<class Open, class Head, class Peek, class Pop, class... Args>
	static unsigned dispatch(bool enabled, bool indexed, PathfindLaneCounts *stats, PathfindCell **map,
		Open &open, Head head, Peek peek, Pop pop, Args &&... args)
	{
		const auto expand = [&](auto commit) {
			if (indexed)
				return run<true>(map, open, peek, commit, args...);
			return run(map, open, head, commit, args...);
		};
		if (!enabled)
			return expand(pop);
		Window window;
		const unsigned consumed = expand([&]() {
			pop();
			open.prefetchRouteWindow(window);
		});
		if (stats) {
			stats->windowVisits += window.visits;
			stats->windowHeads += window.heads;
			stats->windowTies += window.ties;
		}
		return consumed;
	}

	static const ICoord2D &step(unsigned i)
	{
		static const ICoord2D delta[] = {
			{ 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 },
			{ 1, 1 }, { -1, 1 }, { -1, -1 }, { 1, -1 }
		};
		return delta[i];
	}

	static bool fresh(unsigned char entry, const PathfindCell *cell)
	{
		return !(entry & ~PathfindLineAdmissionCache::MayTakeRayStep) &&
			!cell->hasInfo() && cell->getType() == PathfindCell::CELL_CLEAR && !cell->getPinched();
	}

	// On x64 the first byte of each column occupies the low bits. Parents
	// normally have a margin of radius+1 >= 2, so even y+2 is in bounds.
	// The fourth byte is ignored. Keep the one-cell margin safe too.
	struct Ring
	{
		unsigned east, west, middle;

		template<unsigned Bytes>
		static Ring read(const unsigned char *at, int stride)
		{
			static_assert((Bytes == 3 || Bytes == 4) && sizeof(unsigned) == 4, "Expected a 3- or 4-byte column");
			Ring ring = {};
			memcpy(&ring.east, at + stride - 1, Bytes);
			memcpy(&ring.west, at - stride - 1, Bytes);
			memcpy(&ring.middle, at - 1, Bytes);
			return ring;
		}

		bool mayRay() const
		{
			const unsigned flag = PathfindLineAdmissionCache::MayTakeRayStep;
			return ((east | west) & (flag << 8)) || (middle & (flag | (flag << 16)));
		}

		// When every side is listed and none can start a ray, both
		// approaches to every diagonal are already cut. Ignore all
		// footprint flags and the fourth byte of padded column reads.
		bool settledSides() const
		{
			return (((east & west) >> 8) & middle & (middle >> 16) &
				PathfindLineAdmissionCache::Listed) != 0;
		}

		bool unlistedDiagonal() const
		{
			const unsigned listed = PathfindLineAdmissionCache::Listed;
			return (east & west & (listed | (listed << 16))) != (listed | (listed << 16));
		}

		unsigned unlisted() const
		{
			static_assert(PathfindLineAdmissionCache::Listed == 1, "Expected the low membership bit");
			// Place E,W,C in the bottom three bits of each byte. C is
			// absent from the middle byte. The multiply gathers the
			// groups at bit offsets 16,8,0 into offsets 16,19,21.
			const unsigned bits = (east & 0x10101u) | ((west & 0x10101u) << 1) |
				((middle & 0x10001u) << 2);
			return 255u ^ (((bits * ((1u << 21) | (1u << 11) | 1u)) >> 16) & 255u);
		}
	};

	struct Selection
	{
		unsigned order;
		unsigned char mask, pending;
	};

	// The table encodes the original diagonal cut and the exact increasing
	// direction order. A nibble has a nonzero high bit even for direction 0.
	struct Selections
	{
		Selection plans[256];
		constexpr Selections() : plans{}
		{
			// Packed order is NE, NW, N, E, W, SE, SW, S.
			const unsigned directions[] = { 4, 5, 1, 0, 2, 7, 6, 3 };
			for (unsigned key = 0; key < 256; ++key) {
				unsigned mask = 0, order = 0;
				for (unsigned j = 0; j < 8; ++j)
					mask |= ((key >> j) & 1u) << directions[j];
				const unsigned sides = mask & 15u;
				const unsigned pending = mask & (sides | ((sides | (sides >> 1) | (sides << 3)) << 4));
				for (int i = 7; i >= 0; --i)
					if (pending & (1u << i)) order = (order << 4) | (8u + i);
				plans[key].order = order;
				plans[key].mask = static_cast<unsigned char>(mask);
				plans[key].pending = static_cast<unsigned char>(pending);
			}
		}
	};

	static const Selection &select(const Ring &ring)
	{
		static constexpr Selections choices{};
		return choices.plans[ring.unlisted()];
	}

	// Step indices 0..3 are cardinal, 4..7 diagonal. In eighths of a
	// revolution, a turn of 1 has positive dot product, 2 is orthogonal,
	// and 3 or 4 has negative dot product. No zero-length layer step is
	// ever recorded. The ordinary integer cost remains live for all others.
	struct StepCosts
	{
		unsigned char price[8][8];
		constexpr StepCosts() : price{}
		{
			const unsigned angle[] = { 0, 2, 4, 6, 1, 3, 5, 7 };
			const unsigned turn[] = { 0, 4, 8, 16, 16, 16, 8, 4 };
			for (unsigned in = 0; in < 8; ++in)
				for (unsigned out = 0; out < 8; ++out)
					price[in][out] = static_cast<unsigned char>((out < 4 ? COST_ORTHOGONAL : COST_DIAGONAL)
						+ turn[(angle[out] + 8 - angle[in]) & 7u]);
		}
	};

	struct Candidate
	{
		PathfindCell *cell;
		unsigned char *entry;
		ICoord2D pos;
	};

	struct Price { unsigned cost, remaining; };

	// Same integer arithmetic as costSoFar and costToGoal. A layer
	// transition has a zero vector but still turns.
	static Price priceStep(unsigned cost, bool turn, int inX, int inY, int dx, int dy,
		unsigned char entry, const ICoord2D &pos, int goalX, int goalY)
	{
		if (turn && (inX != dx || inY != dy)) {
			const int dot = inX * dx + inY * dy;
			cost += dot > 0 ? 4 : dot == 0 ? 8 : 16;
		}
		if (!(entry & PathfindLineAdmissionCache::MayTakeRayStep))
			cost += 100 * COST_ORTHOGONAL;
		const int gx = abs(pos.x - goalX), gy = abs(pos.y - goalY);
		const int remaining = COST_ORTHOGONAL * (gx > gy ? gx : gy) +
			(COST_ORTHOGONAL * (gx > gy ? gy : gx)) / 2;
		return { cost, static_cast<unsigned>(remaining) };
	}

	// A prepared expansion is certified before the pop. Prefix modes
	// stop before the first uncertain direction. An allocation failure
	// ends the parent immediately in every mode.
	struct DryPrice {
		unsigned base;
		int gx, gy;
		const unsigned char *floor;
		unsigned blocked, denied;
		PathfindLaneCounts::FloorStop stop;
		unsigned terrain, pinched, cuts, openSides;
		bool listed;
		PathfindLaneCounts *profile;
	};

	static void rejectSide(unsigned &possible, unsigned direction)
	{
		if (direction < 4) {
			const unsigned sides = (possible & 15u) & ~(1u << direction);
			possible = sides | ((sides | (sides >> 1) | (sides << 3)) << 4);
		}
	}

	enum Insertion { Prefix, Prepared, RayPrefix, DirectPrefix, Staged, DryPrefix, FloorPrefix, SidesPrefix };
	// Select the claim implementation once per dry loop. All admission,
	// direction and fallback decisions remain upstream of either claim.
	template<bool fused, class Open>
	static bool openNeighbor(PathfindCell &cell, Open &open, const ICoord2D &pos, PathfindCell *parent,
		unsigned cost, unsigned remaining, int &count, unsigned direction)
	{
#ifdef RTS_HAVE_COMPACT_ROUTE
		if (fused)
			return cell.openDryOnFrontier(open, pos, parent, cost, remaining, count, direction);
#endif
		return cell.openFreshOnFrontier(open, pos, parent, cost, remaining, count);
	}

	template<Insertion mode, bool front = false, bool fused = false, class Open>
	static bool insert(PathfindCell **m_map, Open &m_openList, PathfindCell *parentCell,
		PathfindCell *goalCell, int x, int y, unsigned char *ground, int stride,
		unsigned &pending, int &cellCount, PathfindLaneCounts *stats, bool directBuckets,
		const Candidate *prepared, unsigned order = 0, PathfindLineAdmissionCache *proof = nullptr,
		unsigned incoming = 0, const Price *staged = nullptr, DryPrice *dry = nullptr)
	{
		if (stats) ++stats->navParents;
		static constexpr StepCosts costs{};
		const unsigned char *price = incoming ? costs.price[incoming - 1] : nullptr;
		const bool isFloor = mode == FloorPrefix || mode == SidesPrefix;
		const bool isDry = mode == DryPrefix || isFloor;
		const int goalX = isDry ? dry->gx : goalCell->getXIndex();
		const int goalY = isDry ? dry->gy : goalCell->getYIndex();
		const unsigned base = isDry ? dry->base : parentCell->getCostSoFar();
		// Keep the full side mask even across a partial fast prefix. A
		// later terrain rejection must still see earlier successful sides.
		unsigned possible = pending;
		bool learnedListed = false;
		static_assert(!(front || fused) || mode == SidesPrefix, "Expected the ground-only floor lane");
		if (front && price && !stats) {
			// A positive floor byte plus an empty live entry certifies
			// fresh unmarked ground, no pinch and no footprint check.
			// Charge the real turn and zone penalty before narrowing.
			do {
				const unsigned i = order & 7u;
				const ICoord2D &d = step(i);
				const int offset = d.x * stride + d.y;
				if (!dry->floor[offset] || ground[offset])
					break;
				const ICoord2D pos = { x + d.x, y + d.y };
				const Price quote = priceStep(base + price[i], false, 0, 0, d.x, d.y, 0, pos, goalX, goalY);
				m_openList.prefetchRouteTail(quote.cost + quote.remaining);
				PathfindCell &cell = m_map[pos.x][pos.y];
				if (!openNeighbor<fused>(cell, m_openList, pos, parentCell, quote.cost, quote.remaining, cellCount, i)) {
					++dry->denied;
					return true;
				}
				ground[offset] = PathfindLineAdmissionCache::Listed;
				if (!fused) cell.rememberRouteStep(i);
				pending &= pending - 1;
				order >>= 4;
			} while (pending);
			if (!pending) return true;
		}
		const PathfindCell *prev = incoming || mode == Staged ? nullptr : parentCell->getParentCell();
		const bool turn = prev && prev->hasInfo();
		const int inX = turn ? x - prev->getXIndex() : 0;
		const int inY = turn ? y - prev->getYIndex() : 0;
		// Only a movement denial can invalidate the original diagonal
		// cut. Keep the original direction order even after such a denial.
		do {
			// A stale predecessor could gain info from an allocation.
			// Keep all its cost reads live on the ordinary route.
			if (mode != Prepared && prev && !turn) {
				if (isFloor) dry->stop = PathfindLaneCounts::Stale;
				break;
			}
			PathfindCell *cell;
			unsigned char *entry;
			ICoord2D pos;
			unsigned pinch = 0;
			const unsigned direction = order & 7u;
			order >>= 4;
			if (mode == Prepared || mode == Staged) {
				cell = prepared->cell;
				entry = prepared->entry;
				pos = prepared->pos;
				++prepared;
			} else {
				unsigned long i = direction;
				if (mode == Prefix)
					_BitScanForward(&i, pending);
				const int dx = step(i).x, dy = step(i).y;
				entry = ground + dx * stride + dy;
				pos.x = x + dx;
				pos.y = y + dy;
				if (isFloor) {
					// The low bit of pending matches the next nibble in order.
					// A rejected side can only remove a later diagonal.
					typedef PathfindLineAdmissionCache Cache;
					if (mode == SidesPrefix && !(possible & (1u << direction))) {
						// After a live hit the ordinary suffix would still learn
						// membership before checking the diagonal approaches.
						if (learnedListed && !dry->floor[dx * stride + dy]) {
							const PathfindCell &target = m_map[pos.x][pos.y];
							if (target.hasInfo() && (target.getOpen() || target.getClosed()))
								*entry |= Cache::Listed;
						}
						++dry->cuts;
						pending &= pending - 1;
						continue;
					}
					if (!dry->floor[dx * stride + dy]) {
						if (mode == SidesPrefix) {
							const PathfindCell &target = m_map[pos.x][pos.y];
							// A pre-summary insertion or a revoked floor byte can
							// leave a live list member with a cold membership hint.
							// Like the scalar suffix, skip it before movement and
							// footprint checks, without opening a diagonal approach.
							if (target.hasInfo()) {
								if ((dry->listed || dry->profile) && !(*entry & Cache::MayTakeRayStep) &&
									target.getLayer() == LAYER_GROUND && (target.getOpen() || target.getClosed())) {
									if (dry->listed) {
										*entry |= Cache::Listed;
										learnedListed = true;
										rejectSide(possible, direction);
										if (dry->profile) ++dry->profile->floorListed;
										pending &= pending - 1;
										continue;
									}
									++dry->profile->floorStopListed;
								}
							} else if (target.getLayer() == LAYER_GROUND) {
								// Obstacles and fences retain the ignore, dozer and crusher paths.
								const auto type = target.getType();
								if (type == PathfindCell::CELL_CLEAR && target.getPinched())
									pinch = COST_DIAGONAL + COST_ORTHOGONAL;
								else if (type != PathfindCell::CELL_CLEAR && type != PathfindCell::CELL_OBSTACLE &&
									!target.isObstacleFence()) {
									rejectSide(possible, direction);
									++dry->terrain;
									pending &= pending - 1;
									continue;
								}
							}
						}
						if (!pinch) {
							dry->stop = PathfindLaneCounts::Uncertified;
							break;
						}
					}
					if (*entry & ~Cache::MayTakeRayStep) {
						// Movement succeeded before the cached footprint denial.
						// Keep this side open for both diagonals, without claiming
						// a record, setting Listed or repeating a callback.
						const unsigned denial = Cache::CheckFootprint | Cache::Checked | Cache::Blocked;
						if ((*entry & denial) != denial) {
							dry->stop = PathfindLaneCounts::Footprint;
							break;
						}
						++dry->blocked;
						pending &= pending - 1;
						continue;
					}
				}
				cell = &m_map[pos.x][pos.y];
				if (!isFloor && !fresh(*entry, cell))
					break;
			}

			// The low four bits run before every diagonal.
			const Price quote = mode == Staged ? staged[direction] :
				priceStep(base + (price ? price[direction] : ((pending & 15u) ? COST_ORTHOGONAL : COST_DIAGONAL)),
					turn, inX, inY, pos.x - x, pos.y - y, *entry, pos, goalX, goalY);
			// costSoFar charges a diagonal for a pinch. The ordinary
			// neighbor loop then adds another orthogonal before narrowing.
			const unsigned cost = quote.cost + pinch, remaining = quote.remaining;
			if (mode != Prefix && mode != Staged)
				m_openList.prefetchRouteTail(cost + remaining);
			// A committed marked ray has already finished changing the
			// frontier. fresh() just proved there is no owning record.
			const bool accelInsert = mode == RayPrefix && directBuckets && proof && proof->accel();
			if (mode == DirectPrefix || isDry || accelInsert) {
				if (!openNeighbor<fused>(*cell, m_openList, pos, parentCell, cost, remaining, cellCount, direction)) {
					if (isFloor) ++dry->denied;
					return true;
				}
				if (mode == SidesPrefix && pinch) ++dry->pinched;
				if (accelInsert) proof->observeAccelInsert();
				if (stats) {
					++stats->frontierDirect;
					if (!accelInsert) ++stats->directInserts;
				}
			} else {
				if (!cell->allocateInfo(pos))
					return true;
				++cellCount;
				cell->setBlockedByAlly(false);
				cell->setCostSoFar(cost);
				cell->setParentCell(parentCell);
				cell->setTotalCost(cell->getCostSoFar() + remaining);
				if (directBuckets) {
					const bool direct = cell->putOnFrontier(m_openList);
					if (stats && direct) ++stats->frontierDirect;
				} else {
					cell->putOnSortedOpenList(m_openList);
				}
			}
			*entry |= PathfindLineAdmissionCache::Listed;
			if (isDry || (mode != Prefix && proof)) {
				// The parent and these distinct neighbors retain their owning
				// records until cleanup. Any later reparent clears the step,
				// including a ray rekey before the next page reads the head.
				if (!fused) cell->rememberRouteStep(direction);
				if (!isDry && proof->allMarked())
					proof->seedFreshCost(pos.x, pos.y, cell->getCostSoFar());
			}
			if (stats) {
				++stats->navInserts;
				++stats->inserts;
			}
			pending &= pending - 1;
		} while (pending);
		if (!pending) {
			if (stats) ++stats->navComplete;
			return true;
		}
		if (mode == SidesPrefix) dry->openSides = possible & ~pending & 15u;
		return false;
	}

	// Most heads outside marked zones cannot take even one ray step.
	// Commit those individually, with no candidate array, lookahead or
	// proof table. Only a fresh in-bounds move can certify its direction.
	// Both linked records survive until cleanup and a reparent clears it.
	template<bool useFloor, bool useSides = false, bool front = false, bool fused = false, class Open, class Pop, class Bounds>
	static unsigned dryLoop(PathfindCell **map, Open &open, Pop pop, PathfindCell *goal,
		const Bounds &extent, const Bounds &logical, bool human, int margin,
		PathfindLineAdmissionCache &cache, int &count, PathfindLaneCounts *stats, unsigned &resume,
		bool listed = false)
	{
		if (!cache.ground() || !cache.exactZones() || cache.allMarked() || cache.routeProofs() ||
			margin < 2 || extent.hi.x > 65535 || extent.hi.y > 65535)
			return 0;
		const int stride = cache.stride(), before = count;
		typedef PathfindLaneCounts Counts;
		DryPrice price = { 0, goal->getXIndex(), goal->getYIndex(), nullptr, 0, 0, Counts::Empty, 0, 0, 0, 0,
			useSides && listed && cache.blockRays(), stats };
		unsigned consumed = 0, cuts = 0, prefixes = 0, headings = 0, complete = 0;
		unsigned incoming = 0;
		int x = 0, y = 0;
		while (PathfindCell *parent = open.peekDryHead(x, y, price.base, incoming)) {
			if (parent == goal) { price.stop = Counts::Goal; break; }
			if (x < extent.lo.x + margin || y < extent.lo.y + margin ||
				x + margin > extent.hi.x || y + margin > extent.hi.y) {
				price.stop = Counts::Edge;
				break;
			}
			if (&map[x][y] != parent || parent->getConnectLayer() != LAYER_INVALID ||
				parent->getLayer() != LAYER_GROUND) {
				price.stop = Counts::Layer;
				break;
			}
			if (human && (x <= logical.lo.x || y <= logical.lo.y || x >= logical.hi.x || y >= logical.hi.y)) {
				price.stop = Counts::Logical;
				break;
			}
			unsigned char *ground = cache.ground() + x * stride + y;
			const Ring ring = Ring::read<4>(ground, stride);
			if (ring.mayRay()) { price.stop = Counts::Ray; break; }
			if (front && ring.settledSides()) {
				// No diagonal has an open approach. This is still a real
				// FIFO pop, including the close journal and handoff state.
				pop();
				++consumed;
				cuts += ring.unlistedDiagonal();
				continue;
			}
			const Selection &plan = select(ring);
			unsigned pending = plan.pending;
			// Keep the ordinary preflight at the pool boundary. Neither a
			// failed claim nor an uncertain neighbor can replay this pop.
			if (pending && PathfindCellInfo::countFreeCellInfos() < 8) {
				price.stop = Counts::Pool;
				break;
			}
			pop();
			++consumed;
			cuts += pending != plan.mask;
			if (!pending)
				continue;
			++prefixes;
			headings += incoming != 0;
			if (useFloor) price.floor = cache.floorMap() + x * stride + y;
			if (!insert<useSides ? SidesPrefix : useFloor ? FloorPrefix : DryPrefix, front, fused>(map, open, parent, goal, x, y, ground, stride, pending,
				count, nullptr, true, nullptr, plan.order, nullptr, incoming, nullptr, &price)) {
				// A cached footprint denial leaves the side open. A terrain
				// denial does not. Neither publishes a Listed bit.
				const unsigned sides = useSides ? price.openSides : ((plan.pending ^ pending) & 15u);
				resume = useFloor ? pending | (sides << 8) : plan.pending;
				break;
			}
			complete += !pending;
		}
		// No callbacks or generic suffix ran in this loop. Every allocation
		// charged here is exactly one successful fresh frontier insertion.
		if (stats) {
			const unsigned inserted = count - before;
			if (useFloor) {
				stats->floorPops += consumed;
				stats->floorInserts += inserted;
				stats->floorBlocked += price.blocked;
				stats->floorDenied += price.denied;
				stats->floorTerrain += price.terrain;
				stats->floorPinched += price.pinched;
				stats->floorCuts += price.cuts;
				++stats->floorStops[price.stop];
			}
			stats->dryPops += consumed;
			stats->dryHeadings += headings;
			stats->streamPops += consumed;
			stats->frontierCloses += consumed;
			stats->parents += consumed;
			stats->diagonalCuts += cuts;
			stats->prefixes += prefixes;
			stats->navParents += prefixes;
			stats->directParents += prefixes;
			stats->navComplete += complete;
			stats->directTails += resume != 0;
			stats->frontierDirect += inserted;
			stats->directInserts += inserted;
			stats->navInserts += inserted;
			stats->inserts += inserted;
		}
		return consumed;
	}

	template<class Open, class Pop, class Bounds>
	static unsigned runDry(PathfindCell **map, Open &open, Pop pop, PathfindCell *goal,
		const Bounds &extent, const Bounds &logical, bool human, int margin,
		PathfindLineAdmissionCache &cache, int &count, PathfindLaneCounts *stats, unsigned &resume,
		bool sides = false, bool front = false, bool fused = false, bool listed = false)
	{
#ifdef RTS_HAVE_COMPACT_ROUTE
		if (fused && sides && cache.floorMap()) {
			if (front)
				return dryLoop<true, true, true, true>(map, open, pop, goal, extent, logical, human, margin, cache, count, stats, resume, listed);
			return dryLoop<true, true, false, true>(map, open, pop, goal, extent, logical, human, margin, cache, count, stats, resume, listed);
		}
#endif
		if (front && sides && cache.floorMap())
			return dryLoop<true, true, true>(map, open, pop, goal, extent, logical, human, margin, cache, count, stats, resume, listed);
		if (sides && cache.floorMap())
			return dryLoop<true, true>(map, open, pop, goal, extent, logical, human, margin, cache, count, stats, resume, listed);
		if (cache.floorMap())
			return dryLoop<true>(map, open, pop, goal, extent, logical, human, margin, cache, count, stats, resume);
		return dryLoop<false>(map, open, pop, goal, extent, logical, human, margin, cache, count, stats, resume);
	}

	struct Head
	{
		const PathfindCellInfo *info;
		PathfindCell *parent;
		const PathfindCell *previous;
		unsigned key;
		int x, y;
		unsigned char *ground;
		Selection plan;
		Price prices[8];
	};

	// Read ahead only on the ordinary Prepared path. No record is reserved
	// and no hint, admission, proof or list is published during preparation.
	template<class Open, class Pop, class Bounds>
	static unsigned runHeads(PathfindCell **map, Open &open, Pop pop, PathfindCell *goal,
		const Bounds &extent, const Bounds &logical, bool human, int margin,
		PathfindLineAdmissionCache &cache, int &count, PathfindLaneCounts *stats, PathfindHeadCounts *trace)
	{
		if (!cache.ground() || !cache.exactZones() || cache.allMarked() || cache.routeProofs() || margin < 2)
			return 0;
		enum { Width = 4 };
		const int stride = cache.stride(), gx = goal->getXIndex(), gy = goal->getYIndex();
		unsigned consumed = 0;
		while (PathfindCellInfo::countFreeCellInfos() >= 8 * Width) {
			Head heads[Width];
			const unsigned n = open.gatherRouteHeads(heads, Width);
			unsigned staged = 0;
			for (; staged < n; ) {
				Head &h = heads[staged];
				const int x = h.x, y = h.y;
				if (h.parent == goal || x < extent.lo.x + margin || y < extent.lo.y + margin ||
					x + margin > extent.hi.x || y + margin > extent.hi.y ||
					&map[x][y] != h.parent || h.parent->getConnectLayer() != LAYER_INVALID ||
					h.parent->getLayer() != LAYER_GROUND || (human && (x <= logical.lo.x ||
						y <= logical.lo.y || x >= logical.hi.x || y >= logical.hi.y)))
					break;
				h.ground = cache.ground() + x * stride + y;
				const Ring ring = Ring::read<4>(h.ground, stride);
				if (ring.mayRay())
					break;
				h.plan = select(ring);
				if (!h.plan.pending) {
					++staged;
					continue;
				}
				if (!open.readRoutePredecessor(h))
					break;
				const int inX = h.previous ? x - h.previous->getXIndex() : 0;
				const int inY = h.previous ? y - h.previous->getYIndex() : 0;
				const unsigned base = h.parent->getCostSoFar();
				bool last = false;
				for (unsigned bits = h.plan.order; bits; bits >>= 4) {
					const unsigned i = bits & 7u;
					const int dx = step(i).x, dy = step(i).y;
					const ICoord2D pos = { x + dx, y + dy };
					Price &p = h.prices[i];
					p = priceStep(base + (i < 4 ? COST_ORTHOGONAL : COST_DIAGONAL),
						h.previous != nullptr, inX, inY, dx, dy, h.ground[dx * stride + dy], pos, gx, gy);
					// A marked diagonal or a wrapped key could win immediately.
					// Only stage another bucket if every possible append is
					// beyond the entire current cost word.
					const unsigned key = static_cast<unsigned short>(p.cost + p.remaining);
					open.prefetchRouteTail(key);
					if (key <= (h.key | 63u)) last = true;
				}
				++staged;
				if (last) {
					if (trace) ++trace->keyStops;
					break;
				}
			}
			if (!staged)
				break;
			if (trace) {
				++trace->batches;
				trace->staged += staged;
			}
			for (unsigned j = 0; j < staged; ++j) {
				const Head &h = heads[j];
				if (!open.matchesRouteHead(h))
					return consumed;
				// Earlier successful inserts only add Listed. The diagonal
				// cut is monotone, so a live plan can only lose directions.
				// Re-read the ring before accepting any overlapping siblings.
				const Selection &live = j ? select(Ring::read<4>(h.ground, stride)) : h.plan;
				unsigned pending = live.pending;
				if ((pending & ~h.plan.pending) ||
					(j && pending && h.parent->getParentCell() != h.previous))
					return consumed;
				Candidate prepared[8];
				Candidate *out = prepared;
				for (unsigned bits = live.order; bits; bits >>= 4) {
					const unsigned i = bits & 7u;
					const int dx = step(i).x, dy = step(i).y;
					const ICoord2D pos = { h.x + dx, h.y + dy };
					unsigned char *entry = h.ground + dx * stride + dy;
					PathfindCell *cell = &map[pos.x][pos.y];
					if (!fresh(*entry, cell))
						return consumed;
					*out++ = { cell, entry, pos };
				}
				pop();
				++consumed;
				if (trace) {
					++trace->committed;
					if (j) trace->grouped += j == 1 ? 2 : 1;
					if (pending != h.plan.pending) ++trace->trimmed;
				}
				if (stats) {
					++stats->streamPops;
					++stats->frontierCloses;
					++stats->parents;
					if (pending != live.mask) ++stats->diagonalCuts;
					if (pending) ++stats->prefixes;
				}
				if (pending) {
					insert<Staged>(map, open, h.parent, goal, h.x, h.y, h.ground, stride,
						pending, count, stats, true, prepared, live.order, nullptr, 0, h.prices);
					if (pending) return consumed; // A failed claim already ended this parent.
				}
			}
		}
		return consumed;
	}

	// Consume a contiguous run of certified heads. Inspect only the current
	// head. A newly inserted cheaper key can immediately win the next pop.
	template<bool indexed = false, class Bounds, class Open, class Head, class Pop, class Ray, class Tail>
	static unsigned run(PathfindCell **map, Open &open, Head head, Pop pop,
		PathfindCell *goal, const Bounds &extent, const Bounds &logical, bool human,
		int margin, PathfindLineAdmissionCache &cache, int &count, PathfindLaneCounts *stats,
		bool extend, Ray ray, Tail tail, unsigned *rayPending = nullptr, bool direct = false)
	{
		const int stride = cache.stride();
		const bool allMarked = rayPending && cache.allMarked();
		PathfindLineAdmissionCache *proof = cache.routeProofs() ? &cache : nullptr;
		unsigned consumed = 0;
		int x = 0, y = 0;
		while (PathfindCell *parent = head(x, y)) {
			// checkChangeLayers returns immediately for LAYER_INVALID.
			if (parent == goal || parent->getConnectLayer() != LAYER_INVALID ||
				parent->getLayer() != LAYER_GROUND)
				break;
			if (!indexed) {
				x = parent->getXIndex();
				y = parent->getYIndex();
			}
			if (x < extent.lo.x + margin || y < extent.lo.y + margin ||
				x + margin > extent.hi.x || y + margin > extent.hi.y ||
				&map[x][y] != parent || (human && (x <= logical.lo.x || y <= logical.lo.y ||
					x >= logical.hi.x || y >= logical.hi.y)))
				break;
			unsigned char *ground = cache.ground() + x * stride + y;
			// prepareGround sets MayTakeRayStep on every marked cell.
			// Membership and footprint updates only OR in other flags.
			Ring ring = {};
			if (!allMarked)
				ring = margin >= 2 ? Ring::read<4>(ground, stride) : Ring::read<3>(ground, stride);
			const bool liveRay = allMarked || ring.mayRay();
			if (indexed && !liveRay) {
				if (stats) ++stats->headEligible;
				if (ring.settledSides()) {
					// Use the same journal and prefetch path. A new minimum
					// or an empty queue is observed afresh on the next peek.
					pop();
					++consumed;
					if (stats) {
						++stats->headAccepted;
						++stats->streamPops;
						++stats->frontierCloses;
						++stats->parents;
						if (ring.unlistedDiagonal()) ++stats->diagonalCuts;
					}
					continue;
				}
			}
			if (liveRay) {
				if (!extend)
					break;
				// A ray may decrease a key, reopen the previous close, or
				// insert an entirely new minimum. Close first, then run it
				// exactly once before inspecting any neighbor or parent link.
				pop();
				ray(parent);
				ring = margin >= 2 ? Ring::read<4>(ground, stride) : Ring::read<3>(ground, stride);
			}
			const Selection &selection = select(ring);
			unsigned pending = selection.pending;
			const unsigned incoming = proof && pending ? parent->getRouteStep() : 0;
			if (incoming) proof->observeRouteHeading();
			// A live ray has already committed this pop. Otherwise !mayRay
			// is the same four unmarked sides as rejectsFirstStep, and the
			// caller has validated the ground goal. No callback or layer
			// change can intervene. Direct mode can therefore commit before
			// checking the neighbors too. Keep preflight near exhaustion.
			const bool streamPrefix = (liveRay || direct) && rayPending && pending &&
				PathfindCellInfo::countFreeCellInfos() >= 8;
			Candidate prepared[8];
			bool clear = true;
			if (pending && !streamPrefix) {
				const PathfindCell *prev = incoming ? nullptr : parent->getParentCell();
				clear = !prev || prev->hasInfo();
				// Closing preserves the parent's info. No ray, layer insertion
				// or callback can now interleave with these distinct neighbors.
				Candidate *out = prepared;
				for (unsigned bits = selection.order; clear && bits; bits >>= 4) {
					const unsigned i = bits & 7u;
					const int dx = step(i).x, dy = step(i).y;
					const ICoord2D pos = { x + dx, y + dy };
					unsigned char *entry = ground + dx * stride + dy;
					PathfindCell *cell = &map[pos.x][pos.y];
					clear = fresh(*entry, cell);
					if (clear)
						*out++ = { cell, entry, pos };
				}
			}

			if (!liveRay) {
				if (!clear)
					break;
				pop();
			}
			++consumed;
			if (stats) {
				++stats->streamPops;
				++stats->frontierCloses;
			}
			if (!clear) {
				// Only the ray has executed. Resume with every direction
				// pending in the ordinary loop, then recheck the outer guards.
				count += tail(parent, true);
				break;
			}
			if (stats) {
				++stats->parents;
				if (pending != selection.mask) ++stats->diagonalCuts;
			}
			if (pending) {
				if (stats) ++stats->prefixes;
				if (streamPrefix) {
					if (!liveRay && stats) ++stats->directParents;
					const bool complete = liveRay ?
						insert<RayPrefix>(map, open, parent, goal, x, y, ground, stride,
							pending, count, stats, true, nullptr, selection.order, proof, incoming) :
						insert<DirectPrefix>(map, open, parent, goal, x, y, ground, stride,
							pending, count, stats, true, nullptr, selection.order, proof, incoming);
					if (!complete) {
						// Only successful inserts set Listed. The original mask
						// lets the tail recover their exact orthogonal side flags.
						if (!liveRay && stats) ++stats->directTails;
						*rayPending = selection.pending;
						count += tail(parent, liveRay);
						break;
					}
				} else {
					insert<Prepared>(map, open, parent, goal, x, y, ground, stride,
						pending, count, stats, true, prepared, selection.order, proof, incoming);
				}
			}
		}
		return consumed;
	}
};
#endif // route page

struct ExamineCellsStruct
{
	Pathfinder					*thePathfinder;
	const LocomotorSet	*theLoco;
	Bool								centerInCell;
	Bool								isHuman;
	Bool								isCrusher;
	Int									radius;
	const Object				*obj;
	PathfindCell				*goalCell;
	PathfindLineAdmissionCache *lineAdmissions;
	PathfindLineAdmissionCache *invalidateLineCosts;
};

/*static*/ Int Pathfinder::examineCellsCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData)
{
	ExamineCellsStruct* d = (ExamineCellsStruct*)userData;
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
	PathfindRayCounts *const rayCounts = s_capturedRays;
#define PATHFIND_COUNT_RAY(field) do { if (rayCounts) ++rayCounts->field; } while (false)
#else
#define PATHFIND_COUNT_RAY(field) ((void)0)
#endif
	if (d->thePathfinder->m_isTunneling) {
		if (from && to) {
			PATHFIND_COUNT_RAY(live);
			PATHFIND_COUNT_RAY(tunnel);
		}
		return 1;
	}
	if (from && to) {
		PATHFIND_COUNT_RAY(live);
		unsigned short *admission = nullptr;
		bool needsAdmission;
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
		const bool rayStep = d->lineAdmissions && d->lineAdmissions->raySteps();
		if (rayStep) {
			// The walker owns this cache entry. A positive admission cannot
			// be rewritten by the callback. On a rekey relax() invalidates
			// once, before the next edge or proof can see the changed cost.
			unsigned short seen;
			admission = d->lineAdmissions->beginRayAdmission(to_x, to_y, seen);
			needsAdmission = !seen;
			PATHFIND_COUNT_RAY(pilot);
			if (seen > 1) PATHFIND_COUNT_RAY(proofReads);
			// A positive cost certifies an already admitted, listed
			// target. Only a strict improvement can reach this branch
			// through the ground walker. Keep the live owner and list
			// checks here so all other cases take the ordinary path.
			if (seen > 1 && d->lineAdmissions->accel() && !d->invalidateLineCosts &&
				to->hasInfo() && to->getCostSoFar() == seen && (to->getClosed() || to->getOpen())) {
				const unsigned price = from->getCostSoFar() + COST_ORTHOGONAL / 2;
				if (price < seen) {
					d->lineAdmissions->observeAccelRekey();
					to->setBlockedByAlly(false);
					const unsigned remaining = to->costToGoal(d->goalCell);
					to->setCostSoFar(price);
					to->setParentCell(from);
					to->setTotalCost(to->getCostSoFar() + remaining);
					if (to->getClosed()) {
						PATHFIND_COUNT_RAY(reopened);
						to->removeFromClosedList(d->thePathfinder->m_closedList);
					} else {
						PATHFIND_COUNT_RAY(repriced);
						to->removeFromOpenList(d->thePathfinder->m_openList);
					}
					to->putOnFrontier(d->thePathfinder->m_openList);
					// relax() publishes the new price and rechecks the
					// incident arc proofs before continuing this line.
					return 0;
				}
			}
		} else
#elif defined(PATHFIND_GROUND_SUMMARY)
		const bool rayStep = false;
#endif
		{
			admission = d->lineAdmissions ? &d->lineAdmissions->get(to_x, to_y) : nullptr;
			needsAdmission = !admission || !*admission;
		}
#if defined(PATHFIND_GROUND_SUMMARY) && defined(_M_X64) && RTS_ZEROHOUR
		// All blocks on this ground map were marked passable. The
		// snapshot uses the very same block lookup as isPassable().
		const bool wave = d->lineAdmissions && d->lineAdmissions->wave();
		if (wave) d->lineAdmissions->observeWaveStep(!needsAdmission);
#else
		const bool wave = false;
#endif
		if (needsAdmission) {
			if (!d->thePathfinder->validMovementPosition( d->isCrusher, d->theLoco->getValidSurfaces(), to, from )) {
				PATHFIND_COUNT_RAY(terrain);
				return 1;
			}
			if (!wave &&
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
				!(rayStep && d->lineAdmissions->allMarked()) &&
#endif
				to->getLayer() == LAYER_GROUND) {
				const bool passable =
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
					rayStep ? d->lineAdmissions->rayZoneMarked(to_x, to_y) :
#endif
					d->thePathfinder->m_zoneManager.isPassable(to_x, to_y);
				if (!passable) {
					PATHFIND_COUNT_RAY(zone);
					return 1;
				}
			}
			if (to->getPinched()) {
				PATHFIND_COUNT_RAY(pinched);
				return 1;
			}
			if (d->isHuman && (to_x < d->thePathfinder->m_logicalExtent.lo.x ||
				to_y < d->thePathfinder->m_logicalExtent.lo.y ||
				to_x > d->thePathfinder->m_logicalExtent.hi.x ||
				to_y > d->thePathfinder->m_logicalExtent.hi.y)) {
				PATHFIND_COUNT_RAY(logical);
				return 1;
			}
			const PathfindLayerEnum layer = from->getLayer();
#ifdef PATHFIND_GROUND_SUMMARY
			unsigned char *entry = d->lineAdmissions && layer == LAYER_GROUND ?
				d->lineAdmissions->interior(to_x, to_y, d->radius) : nullptr;
			// A clear entry excludes fixed occupants. The ray ignores goals
			// and moving units. Terrain and logical checks already passed.
			if ((wave || rayStep) && entry && !(*entry & ~(PathfindLineAdmissionCache::Listed |
				PathfindLineAdmissionCache::MayTakeRayStep))) {
				if (wave) d->lineAdmissions->observeClearFootprint();
				if (rayStep) PATHFIND_COUNT_RAY(summaryHits);
			} else if (rayStep && entry && (*entry & PathfindLineAdmissionCache::Checked)) {
				// These are the only checked-footprint outputs read by a ray.
				// Counts above one never publish Checked. The ordinary path
				// still computes their exact count and all occupancy effects.
				PATHFIND_COUNT_RAY(summaryHits);
				if (*entry & PathfindLineAdmissionCache::Blocked) {
					PATHFIND_COUNT_RAY(cachedBlock);
					return 1;
				}
				if (*entry & PathfindLineAdmissionCache::FixedAlly) {
					PATHFIND_COUNT_RAY(ally);
					return 1;
				}
			} else
#endif
			{
				TCheckMovementInfo info;
				info.cell.x = to_x;
				info.cell.y = to_y;
				info.layer = layer;
				info.centerInCell = d->centerInCell;
				info.radius = d->radius;
				info.considerTransient = false;
				info.acceptableSurfaces = d->theLoco->getValidSurfaces();
#ifdef PATHFIND_GROUND_SUMMARY
				if (entry) {
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
					const bool cached = (*entry & PathfindLineAdmissionCache::Blocked) != 0;
#endif
					if (!d->thePathfinder->checkGroundFootprint(d->obj, info, *entry)) {
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
						// Cached rejection has no initialized movement outputs.
						if (cached) PATHFIND_COUNT_RAY(cachedBlock);
						else if (info.enemyFixed) PATHFIND_COUNT_RAY(enemy);
						else PATHFIND_COUNT_RAY(movement);
#endif
						return 1;
					}
				} else
#endif
				if (!d->thePathfinder->checkForMovement(d->obj, info, false) || info.enemyFixed) {
					if (info.enemyFixed) PATHFIND_COUNT_RAY(enemy);
					else PATHFIND_COUNT_RAY(movement);
					return 1;
				}

				if (info.allyFixedCount) {
					if (info.allyFixedCount > 1) PATHFIND_COUNT_RAY(multiAlly);
					else PATHFIND_COUNT_RAY(ally);
					return 1;
				}
			}
		}

		UnsignedInt newCostSoFar = from->getCostSoFar() + 0.5f*COST_ORTHOGONAL;
		if (needsAdmission) {
			if (to->getType() == PathfindCell::CELL_CLIFF) {
				PATHFIND_COUNT_RAY(cliff);
				return 1;
			}
			// Keep the original positive admission even if allocation fails.
			if (admission)
				*admission = 1;
		}

		ICoord2D newCellCoord;
		newCellCoord.x = to_x;
		newCellCoord.y = to_y;

		if (!to->allocateInfo(newCellCoord)) {
			PATHFIND_COUNT_RAY(saturated);
			return 1;
		}
		to->setBlockedByAlly(false);

		// check if this neighbor cell is already on the open (waiting to be tried)
		// or closed (already tried) lists
		if ( to->hasInfo() && (to->getOpen() || to->getClosed()) )
		{
			// already on one of the lists - if existing costSoFar is less,
			// the new cell is on a longer path, so skip it
			if (to->getCostSoFar() <= newCostSoFar) {
				PATHFIND_COUNT_RAY(unchanged);
				return 0;
			}
		}

#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
		if (rayCounts) {
			if (to->getClosed()) ++rayCounts->reopened;
			else if (to->getOpen()) ++rayCounts->repriced;
			else ++rayCounts->inserted;
		}
#endif
		Int costRemaining = to->costToGoal( d->goalCell );
		to->setCostSoFar(newCostSoFar);
		// keep track of path we're building - point back to cell we moved here from
		to->setParentCell(from) ;
		to->setTotalCost(to->getCostSoFar() + costRemaining) ;

		// if to was on closed list, remove it from the list
		if (to->getClosed())
			to->removeFromClosedList( d->thePathfinder->m_closedList );

		// if the to was already on the open list, remove it so it can be re-inserted in order
		if (to->getOpen())
			to->removeFromOpenList( d->thePathfinder->m_openList );

		// insert to in open list such that open list is sorted, smallest total path cost first
		to->putOnSortedOpenList(d->thePathfinder->m_openList);
		// Non-ground rays can lower a ground cost through getCell fallback.
		if (d->invalidateLineCosts)
			d->invalidateLineCosts->invalidateCost(to_x, to_y);
	}

#undef PATHFIND_COUNT_RAY
	return 0;	// keep going
}


Int Pathfinder::examineNeighboringCells(PathfindCell *parentCell, PathfindCell *goalCell, const LocomotorSet& locomotorSet,
																		 Bool isHuman, Bool centerInCell, Int radius, const ICoord2D &startCellNdx,
																	 const Object *obj, Int attackDistance, Bool skipDirectLine, PathfindLineAdmissionCache *lineAdmissions,
																	 PathfindGroundWindow *neighbors
#if defined(_M_X64) && RTS_ZEROHOUR
																	 , unsigned rayPending
#endif
																	 )
{
		Bool canPathThroughUnits = false;
		if (obj && obj->getAIUpdateInterface()) {
			canPathThroughUnits = obj->getAIUpdateInterface()->canPathThroughUnits();
		}
		Bool isCrusher = obj ? obj->getCrusherLevel() > 0 : false;
#ifdef PATHFIND_GROUND_SUMMARY
		unsigned char *ground = nullptr;
		int stride = 0;
		const bool summarized = lineAdmissions && lineAdmissions->ground();
		if ((summarized || neighbors) &&
#if RETAIL_COMPATIBLE_PATHFINDING
			s_useFixedPathfinding && !s_forceCleanCells &&
#endif
			!m_isTunneling && parentCell->getLayer() == LAYER_GROUND) {
			const int x = parentCell->getXIndex(), y = parentCell->getYIndex();
			// Keep a full step plus the complete footprint inside the map.
			const int margin = radius + 1;
			if (x >= m_extent.lo.x + margin && x + margin <= m_extent.hi.x &&
				y >= m_extent.lo.y + margin && y + margin <= m_extent.hi.y && &m_map[x][y] == parentCell) {
				if (!summarized) {
					stride = PathfindGroundWindow::Width;
					const bool cold = neighbors->warmingUp();
					ground = neighbors->center(x, y);
					if (cold && ground && !ShouldUseCurrentNativeFixedPathfinding()) {
						neighbors->disable();
						ground = nullptr;
					}
				} else {
					stride = lineAdmissions->stride();
					ground = lineAdmissions->ground() + x * stride + y;
					// The callbacks before zone rejection are read-only. A cold
					// unmarked ground admission cannot turn positive in this search.
					if (goalCell && PathfindLineAdmissionCache::rejectsFirstStep(ground, stride) &&
						getCell(LAYER_GROUND, goalCell->getXIndex(), goalCell->getYIndex()))
						skipDirectLine = true;
				}
			}
		}
#endif
		if (!skipDirectLine && attackDistance==NO_ATTACK && !m_isTunneling && !locomotorSet.isDownhillOnly() && goalCell) {
			ExamineCellsStruct info;
			info.thePathfinder = this;
			info.theLoco = &locomotorSet;
			info.centerInCell = centerInCell;
			info.radius = radius;
			info.obj = obj;
			info.isHuman = isHuman;
			info.isCrusher = isCrusher;
			info.goalCell = goalCell;
			const PathfindLayerEnum layer = parentCell->getLayer();
			info.lineAdmissions = layer == LAYER_GROUND ? lineAdmissions : nullptr;
			ICoord2D start, end;
			start.x = parentCell->getXIndex();
			start.y = parentCell->getYIndex();
			end.x = goalCell->getXIndex();
			end.y = goalCell->getYIndex();
			if (info.lineAdmissions &&
#ifdef PATHFIND_GROUND_SUMMARY
				info.lineAdmissions->coversRay(start.x, start.y, end.x, end.y) &&
#endif
#if RETAIL_COMPATIBLE_PATHFINDING
				s_useFixedPathfinding && !s_forceCleanCells &&
#endif
				getCell(layer, start.x, start.y) == parentCell) {
				info.invalidateLineCosts = nullptr;
				PathfindGroundLineVisit<Pathfinder, PathfindCell, CellAlongLineProc> visit(
					*info.lineAdmissions, examineCellsCallback, parentCell->getCostSoFar(), COST_ORTHOGONAL / 2);
	#if defined(_WIN64)
			// Ground getCell resolves to &m_map[x][y] throughout the rectangle.
			// The start was checked above. Keep the generic walk for invalid goals.
			if (getCell(layer, end.x, end.y))
				visit.walkGround(this, m_map, layer, start.x, start.y, end.x, end.y, &info);
			else
#endif
				walkPathfindLine(this, start, end, layer, visit, &info);
			} else {
				// A fallback ray can change a cached ground cost but must check every admission.
				info.lineAdmissions = nullptr;
				info.invalidateLineCosts = lineAdmissions;
				iterateCellsAlongLine(start, end, layer, examineCellsCallback, &info);
			}
		}

		Int cellCount = 0;
		// expand search to neighboring orthogonal cells
		static ICoord2D delta[] =
		{
			{ 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 },
			{ 1, 1 }, { -1, 1 }, { -1, -1 }, { 1, -1 }
		};
		const Int numNeighbors = 8;
		const Int firstDiagonal = 4;
		ICoord2D newCellCoord;
		PathfindCell *newCell;
		const Int adjacent[5] = {0, 1, 2, 3, 0};
		Bool neighborFlags[8] = { 0 };

		UnsignedInt newCostSoFar = 0;

#ifdef PATHFIND_GROUND_SUMMARY
		// Take the snapshot after the ray. Misses, including pre-activation
		// and layer insertions, always reach the live membership check.
		unsigned pending = ground ? PathfindLineAdmissionCache::pendingNeighbors(ground, stride) : 0;
		const bool simpleGround = ground && summarized && lineAdmissions->exactZones() &&
			attackDistance == NO_ATTACK && !locomotorSet.isDownhillOnly();
		const auto insertClear = [&](PathfindCell *cell, const ICoord2D &position,
			unsigned char *entry, Bool notZonePassable) -> bool {
			if (!cell->hasInfo()) {
				if (!cell->allocateInfo(position))
					return false;
				++cellCount;
			}
			UnsignedInt cost = cell->costSoFar(parentCell);
			cell->setBlockedByAlly(false);
			const Int remaining = goalCell ? cell->costToGoal(goalCell) : 0;
			if (notZonePassable)
				cost += 100*COST_ORTHOGONAL;
			cell->setCostSoFar(cost);
			cell->setParentCell(parentCell);
			// Read back the stored 16-bit value before adding the heuristic.
			cell->setTotalCost(cell->getCostSoFar() + remaining);
			cell->putOnSortedOpenList(m_openList);
			*entry |= PathfindLineAdmissionCache::Listed;
			return true;
		};

#ifdef PATHFIND_SIM_LANES
		// The ray is complete. A listed orthogonal is skipped before its
		// side flag is set, so a diagonal between two listed sides cannot
		// possibly move. Omitting it may leave a positive membership hint
		// cold, never stale: a cold entry always checks the live lists.
		if (ground && (pathfindLanes().enabled || (pathfindLanes().nav && simpleGround))) {
			PathfindLaneCounts *stats = pathfindLanes().counters();
#if RTS_ZEROHOUR
			const unsigned resume = rayPending;
#else
			const unsigned resume = 0;
#endif
			if (resume) {
				// The page took its mask after any ray and already applied
				// the diagonal cut. Restore sides from successful inserts
				// or explicit terrain-valid flags above the direction mask.
				const unsigned openSides = (resume & ~pending) | (resume >> 8);
				for (int side = 0; side < firstDiagonal; ++side)
					neighborFlags[side] = (openSides & (1u << side)) != 0;
				pending &= resume;
			} else {
				const unsigned sides = pending & 15u;
				const unsigned possible = sides | ((sides | (sides >> 1) | (sides << 3)) << 4);
				if (stats) {
					++stats->parents;
					if (pending & ~possible) ++stats->diagonalCuts;
				}
				pending &= possible;
			}
			if (!pending)
				return cellCount;

			const int x = parentCell->getXIndex(), y = parentCell->getYIndex();
			if (simpleGround && (!isHuman || (x > m_logicalExtent.lo.x && x < m_logicalExtent.hi.x &&
				y > m_logicalExtent.lo.y && y < m_logicalExtent.hi.y))) {

				if (stats && !resume) ++stats->prefixes;
#if RTS_ZEROHOUR && !defined(REAL_DIST)
				// A fresh clear cell takes its coordinates from allocateInfo.
				// Keep the direction and goal in registers across the prefix
				// instead of chasing the same parent links for every sibling.
				// This runs after the ray, which can change costs and parents.
				// validMovementPosition always accepts CELL_CLEAR on these
				// surfaces. Its obstacle and crusher exceptions only grant
				// additional access and remain in the ordinary fallback.
				if (!resume && pathfindLanes().nav && goalCell &&
					(locomotorSet.getValidSurfaces() & validLocomotorSurfacesForCellType(PathfindCell::CELL_CLEAR))) {
					const unsigned initial = pending;
					if (PathfindRoutePage::insert<PathfindRoutePage::Prefix>(m_map, m_openList, parentCell, goalCell,
						x, y, ground, stride, pending, cellCount, stats, pathfindLanes().frontier, nullptr))
						return cellCount;
					// The first uncertain direction is still pending. Neither
					// the ray nor an accepted insert may be repeated.
					for (int side = 0; side < firstDiagonal; ++side)
						neighborFlags[side] = ((initial ^ pending) & (1u << side)) != 0;
				}
#endif
				// Consume only the clear prefix, retaining both the current
				// bit and all successful side flags on a generic handoff.
				while (pending) {
					unsigned long direction;
					_BitScanForward(&direction, pending);
					const int i = static_cast<int>(direction);
					unsigned char *entry = ground + delta[i].x * stride + delta[i].y;
					if (*entry & ~PathfindLineAdmissionCache::MayTakeRayStep)
						break;
					newCellCoord.x = x + delta[i].x;
					newCellCoord.y = y + delta[i].y;
					newCell = &m_map[newCellCoord.x][newCellCoord.y];
					if (newCell->hasInfo() && (newCell->getOpen() || newCell->getClosed())) {
						if (lineAdmissions->blockRays())
							*entry |= PathfindLineAdmissionCache::Listed;
					} else if (i < firstDiagonal || neighborFlags[adjacent[i-4]] || neighborFlags[adjacent[i-3]]) {
						if (newCell->getType() != PathfindCell::CELL_CLEAR || newCell->getPinched())
							break;
						if (validMovementPosition(isCrusher, locomotorSet.getValidSurfaces(), newCell, parentCell)) {
							neighborFlags[i] = true;
							if (!insertClear(newCell, newCellCoord, entry,
								!(*entry & PathfindLineAdmissionCache::MayTakeRayStep)))
								return cellCount;
							if (stats) ++stats->inserts;
						}
					}
					pending &= pending - 1;
				}
				if (!pending)
					return cellCount;
				if (stats) ++stats->tails;
			}
		}
#endif
#endif
		for( int i=0; i<numNeighbors; i++ )
		{
#ifdef PATHFIND_GROUND_SUMMARY
			unsigned char *entry = nullptr;
			if (ground) {
				unsigned long direction;
				if (!_BitScanForward(&direction, pending))
					break;
				i = static_cast<int>(direction);
				pending &= pending - 1;
				entry = ground + delta[i].x * stride + delta[i].y;
			}
#endif
			neighborFlags[i] = false;
			// determine neighbor cell to try
			newCellCoord.x = parentCell->getXIndex() + delta[i].x;
			newCellCoord.y = parentCell->getYIndex() + delta[i].y;

			// get the neighboring cell
#ifdef PATHFIND_GROUND_SUMMARY
			if (entry)
				newCell = &m_map[newCellCoord.x][newCellCoord.y];
			else
#endif
			newCell = getCell(parentCell->getLayer(), newCellCoord.x, newCellCoord.y );

			// check if cell is on the map
			if (!newCell)
				continue;

			Bool notZonePassable = false;
#ifdef PATHFIND_GROUND_SUMMARY
			if (simpleGround)
				notZonePassable = !(*entry & PathfindLineAdmissionCache::MayTakeRayStep);
			else if (entry && !(*entry & PathfindLineAdmissionCache::MayTakeRayStep))
				notZonePassable = true;
			else
#endif
			if ((newCell->getLayer()==LAYER_GROUND) && !m_zoneManager.isPassable(newCellCoord.x, newCellCoord.y)) {
				notZonePassable = true;
			}

			// check if new cell is in logical map.	(computer can move off logical map)
			if (isHuman && checkCellOutsideExtents(newCellCoord))
				continue;

			// check if this neighbor cell is already on the open (waiting to be tried)
			// or closed (already tried) lists
			if ( newCell->hasInfo() && (newCell->getOpen() || newCell->getClosed()) ) {
#ifdef PATHFIND_GROUND_SUMMARY
				// This also learns about cells listed by earlier rays or a
				// layer transition before the window was active.
				if (entry && (!summarized || lineAdmissions->blockRays()))
					*entry |= PathfindLineAdmissionCache::Listed;
#endif
				continue;
			}

			if (i>=firstDiagonal) {
				// make sure one of the adjacent sides is open.
				if (!neighborFlags[adjacent[i-4]] && !neighborFlags[adjacent[i-3]]) {
					continue;
				}
			}

			// do the gravity check here
			if ( locomotorSet.isDownhillOnly() )
			{
				Coord3D fromPos;
				fromPos.x = parentCell->getXIndex() * PATHFIND_CELL_SIZE_F ;
				fromPos.y = parentCell->getYIndex() * PATHFIND_CELL_SIZE_F ;
				fromPos.z = TheTerrainLogic->getGroundHeight(fromPos.x , fromPos.y);

				Coord3D toPos;
				toPos.x = newCellCoord.x * PATHFIND_CELL_SIZE_F ;
				toPos.y = newCellCoord.y * PATHFIND_CELL_SIZE_F ;
				toPos.z = TheTerrainLogic->getGroundHeight(toPos.x , toPos.y);

				if ( fromPos.z < toPos.z )
					continue;
			}

			Bool movementValid = validMovementPosition(isCrusher, locomotorSet.getValidSurfaces(), newCell, parentCell);
			Bool dozerHack = false;
			if (!movementValid && obj->isKindOf(KINDOF_DOZER) && newCell->getType() == PathfindCell::CELL_OBSTACLE) {
				Object* obstacle = TheGameLogic->findObjectByID(newCell->getObstacleID());
				if (obstacle && !(obj->getRelationship(obstacle) == ENEMIES)) {
					movementValid = true;
					dozerHack = true;
				}
			}

			if (!movementValid && !m_isTunneling) {
				continue;
			}

			if (!dozerHack)
				neighborFlags[i] = true;

#ifdef PATHFIND_GROUND_SUMMARY
			// The ray, membership, adjacent-side and movement checks above
			// stay live. In this interior, non-tunneling search a clear
			// footprint has no relevant ally, goal or blocker effects. Clear
			// terrain excludes the dozer, cliff, pinch and obstacle penalties.
			if (simpleGround && !(*entry & ~PathfindLineAdmissionCache::MayTakeRayStep) &&
				newCell->getType() == PathfindCell::CELL_CLEAR && !newCell->getPinched())
			{
				if (!insertClear(newCell, newCellCoord, entry, notZonePassable))
					return cellCount;
				continue;
			}
#endif

			TCheckMovementInfo info;
			info.cell = newCellCoord;
			info.layer = parentCell->getLayer();
			info.centerInCell = centerInCell;
			info.radius = radius;
			info.considerTransient = false;
			info.acceptableSurfaces = locomotorSet.getValidSurfaces();
			Int dx = newCellCoord.x-startCellNdx.x;
			Int dy = newCellCoord.y-startCellNdx.y;
			if (dx<0) dx = -dx;
			if (dy<0) dy = -dy;
			const Bool nearStart = dx < PathfindLineAdmissionCache::MovingPenaltyRange &&
				dy < PathfindLineAdmissionCache::MovingPenaltyRange;
			if (dx>1+radius) info.considerTransient = false;
			if (dy>1+radius) info.considerTransient = false;
#ifdef PATHFIND_GROUND_SUMMARY
			if (entry) {
				if (!checkGroundFootprint(obj, info, *entry, summarized || nearStart))
					continue;
			} else
#endif
			if (!checkForMovement(obj, info, nearStart) || info.enemyFixed) {
				if (!m_isTunneling) {
					continue;
				}
				movementValid = false;
			}

			if (movementValid && !newCell->getPinched()) {
				//Note to self - only turn off tunneling after check for movement.jba.
				m_isTunneling = false;
			}

			if (!newCell->hasInfo()) {
				if (!newCell->allocateInfo(newCellCoord)) {
					// Out of cells for pathing...
 					return cellCount;
				}
				cellCount++;
			}

			newCostSoFar = newCell->costSoFar( parentCell );
			if (info.allyMoving && nearStart) {
				newCostSoFar += 3*COST_DIAGONAL;
			}

			if (newCell->getType() == PathfindCell::CELL_CLIFF && !newCell->getPinched() ) {
				Coord3D fromPos;
				fromPos.x = parentCell->getXIndex() * PATHFIND_CELL_SIZE_F ;
				fromPos.y = parentCell->getYIndex() * PATHFIND_CELL_SIZE_F ;
				fromPos.z = TheTerrainLogic->getGroundHeight(fromPos.x , fromPos.y);

				Coord3D toPos;
				toPos.x = newCellCoord.x * PATHFIND_CELL_SIZE_F ;
				toPos.y = newCellCoord.y * PATHFIND_CELL_SIZE_F ;
				toPos.z = TheTerrainLogic->getGroundHeight(toPos.x , toPos.y);

				if ( fabs(fromPos.z - toPos.z)<PATHFIND_CELL_SIZE_F) {
					newCostSoFar += 7*COST_DIAGONAL;
				}
			} else if (newCell->getPinched()) {
				newCostSoFar += COST_ORTHOGONAL;
			}

			newCell->setBlockedByAlly(false);
			if (info.allyFixedCount>0) {
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
				newCostSoFar += 3*COST_DIAGONAL*info.allyFixedCount;
#else
				newCostSoFar += 3*COST_DIAGONAL;
#endif
				if (!canPathThroughUnits)
					newCell->setBlockedByAlly(true);
			}

			Int costRemaining = 0;
			if (goalCell) {
				if (attackDistance == NO_ATTACK)  {
					costRemaining = newCell->costToGoal( goalCell );
				}	else {
					dx = newCellCoord.x - goalCell->getXIndex();
					dy = newCellCoord.y - goalCell->getYIndex();
					costRemaining = COST_ORTHOGONAL*sqrt(dx*dx + dy*dy);
					costRemaining -= attackDistance/2;
					if (costRemaining<0)
						costRemaining=0;
					if (info.allyGoal) {
						if (obj->isKindOf(KINDOF_VEHICLE)) {
							newCostSoFar += 3*COST_ORTHOGONAL;
						}	else {
							// Infantry can pass through infantry.
							newCostSoFar += COST_ORTHOGONAL;
						}
					}
				}
			}

			if (notZonePassable) {
				newCostSoFar += 100*COST_ORTHOGONAL;
			}

			if (newCell->getType()==PathfindCell::CELL_OBSTACLE) {
				newCostSoFar += 100*COST_ORTHOGONAL;
			}

			if (m_isTunneling) {
				if (!validMovementPosition( isCrusher, locomotorSet.getValidSurfaces(), newCell, parentCell )) {
					newCostSoFar += 10*COST_ORTHOGONAL;
				}
			}

			newCell->setCostSoFar(newCostSoFar);
			// keep track of path we're building - point back to cell we moved here from
			newCell->setParentCell(parentCell) ;
			if (m_isTunneling) {
				costRemaining = 0; // find the closest valid cell.
			}
			newCell->setTotalCost(newCell->getCostSoFar() + costRemaining) ;

			// if newCell was on closed list, remove it from the list
			if (newCell->getClosed())
				newCell->removeFromClosedList( m_closedList );

			// if the newCell was already on the open list, remove it so it can be re-inserted in order
			if (newCell->getOpen())
				newCell->removeFromOpenList( m_openList );

			// insert newCell in open list such that open list is sorted, smallest total path cost first
			newCell->putOnSortedOpenList(m_openList);
#ifdef PATHFIND_GROUND_SUMMARY
			// Non-goal pops close before expansion. Any ray unlink is
			// immediately followed by reinsertion, so a positive stays live.
			if (entry)
				*entry |= PathfindLineAdmissionCache::Listed;
			else if (summarized)
				lineAdmissions->revokeFloor(newCellCoord.x, newCellCoord.y);
#endif
		}
	return cellCount;
}

#if !defined(_MSC_VER) || _MSC_VER >= 1300
namespace
{
Bool ShouldUseCurrentNativeFixedPathfinding()
{
	// Pathfinder::reset runs during AI bootstrap before GameLogic/Recorder are
	// available.  newMap calls this after compatibility metadata is installed.
	// Fail closed if that lifecycle contract is not satisfied.
	if (!TheGameLogic || !TheRecorder)
		return FALSE;
	rts::FixedPathfindingSemanticsPolicy policy = {};
#if defined(_WIN64)
	policy.nativeRuntime = true;
#endif
#if RTS_ZEROHOUR
	policy.zeroHourTitle = true;
#endif
	policy.networkGame = TheNetwork != nullptr;
	policy.multiplayerGame = TheGameLogic->isInMultiplayerGame();
	policy.recordingGame = TheRecorder->hasOpenRecordingFile();
	policy.replayGame = TheGameLogic->isInReplayGame();
#if RTS_ZEROHOUR
	policy.replayUsesCurrentPathEpoch =
		TheRecorder->replayUsesPathfindQueueCapacity();
#else
	policy.replayUsesCurrentPathEpoch =
		TheRecorder->replayUsesCurrentGeneralsPathfindingEpoch();
	policy.runtimeUsesCurrentGeneralsEpoch =
		IsGeneralsAICanonicalRuntimeEpoch();
#endif
	return rts::IsFixedPathfindingSemanticsAllowed(policy) ? TRUE : FALSE;
}

rts::DirectPathAuthorityPolicy BuildDirectPathAuthorityPolicy()
{
	rts::DirectPathAuthorityPolicy policy = {};
	policy.parallelExecutionMode = rts::UseParallelSimulation();
	policy.shadowExecutionMode = rts::UseSimulationShadowOracle();
#if RTS_ZEROHOUR
	policy.zeroHourTitle = true;
#endif
	policy.networkGame = TheNetwork != nullptr;
	policy.multiplayerGame = TheGameLogic &&
		TheGameLogic->isInMultiplayerGame();
	policy.multiplayerPolicyEnabled = policy.networkGame &&
		rts::ShouldPrepareLiveSimulationKernelOffThread(
			rts::MULTIPLAYER_SIMULATION_KERNEL_PATH);
	policy.recordingGame = TheRecorder &&
		TheRecorder->hasOpenRecordingFile();
	policy.replayGame = TheGameLogic && TheGameLogic->isInReplayGame();
#if RTS_ZEROHOUR
	policy.replayUsesCurrentPathEpoch = TheRecorder &&
		TheRecorder->replayUsesPathfindQueueCapacity();
#else
	policy.replayUsesCurrentPathEpoch = TheRecorder &&
		TheRecorder->replayUsesCurrentGeneralsPathfindingEpoch();
	policy.runtimeUsesCurrentGeneralsEpoch =
		IsGeneralsAICanonicalRuntimeEpoch();
#endif
	return policy;
}

Bool ShouldUseDirectPathAuthority()
{
	return rts::IsDirectPathAuthorityAllowed(
		BuildDirectPathAuthorityPolicy()) ? TRUE : FALSE;
}

Bool ShouldPrepareOrdinaryPathWork()
{
	// Ordinary A* has its own installed physical-worker/owner-commit evidence;
	// the compact direct counters cannot proxy it.  Multiplayer and replay still
	// have no ordinary-path proven bit, so fixed semantics and worker preparation
	// both fail closed there. Shadow remains serial-authoritative.
	const Bool replayGame = TheGameLogic && TheGameLogic->isInReplayGame();
	if (!ShouldUseCurrentNativeFixedPathfinding() || replayGame)
		return FALSE;
	return (rts::UseParallelSimulation() && ShouldUseDirectPathAuthority()) ||
		rts::UseSimulationShadowOracle();
}

Bool ShouldUseOrdinaryPathAuthority()
{
	return rts::IsOrdinaryPathAuthorityAllowed(
		BuildDirectPathAuthorityPolicy(),
		ShouldUseCurrentNativeFixedPathfinding() != FALSE) ? TRUE : FALSE;
}
}

Bool Pathfinder::captureOrdinaryNavigationSnapshot(
	OrdinaryPathQueueBatchContext &context)
{
	if (!m_isMapReady || m_extent.hi.x < m_extent.lo.x ||
		m_extent.hi.y < m_extent.lo.y || !m_openList.empty() ||
		!m_closedList.empty())
	{
		return FALSE;
	}
	#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding)
		return FALSE;
	#endif
	const std::uint64_t width = static_cast<std::uint64_t>(
		static_cast<std::int64_t>(m_extent.hi.x) - m_extent.lo.x + 1);
	const std::uint64_t height = static_cast<std::uint64_t>(
		static_cast<std::int64_t>(m_extent.hi.y) - m_extent.lo.y + 1);
	if (width == 0 || height == 0 ||
		width > std::numeric_limits<std::uint32_t>::max() ||
		height > std::numeric_limits<std::uint32_t>::max() ||
		width > std::numeric_limits<std::size_t>::max() / height)
	{
		return FALSE;
	}
	const std::size_t cellCount = static_cast<std::size_t>(width * height);
	if (cellCount > std::numeric_limits<std::uint32_t>::max())
		return FALSE;
	const UnsignedInt generation = m_navigationRevision;
	if (context.generation != 0 && context.generation != generation)
		return FALSE;
	try
	{
		context.navigationCells.resize(cellCount);
	}
	catch (...)
	{
		return FALSE;
	}

	std::size_t output = 0;
	for (Int y = m_extent.lo.y; y <= m_extent.hi.y; ++y)
	{
		for (Int x = m_extent.lo.x; x <= m_extent.hi.x; ++x)
		{
			PathfindCell *cell = getCell(LAYER_GROUND, x, y);
			if (!cell)
				return FALSE;
			rts::DeterministicPathCell &snapshotCell =
				context.navigationCells[output++];
			snapshotCell = {};
			snapshotCell.traversalMask = static_cast<std::uint32_t>(
				validLocomotorSurfacesForCellType(cell->getType()));
			snapshotCell.obstacleObjectId = static_cast<std::uint32_t>(
				cell->getObstacleID());
			snapshotCell.positionObjectId = static_cast<std::uint32_t>(
				cell->getPosUnit());
			snapshotCell.goalObjectId = static_cast<std::uint32_t>(
				cell->getGoalUnit());
			snapshotCell.blockZone = static_cast<std::uint16_t>(
				m_zoneManager.getBlockZone(LOCOMOTORSURFACE_GROUND, FALSE,
					x, y, m_map));
			snapshotCell.globalZone = static_cast<std::uint16_t>(
				m_zoneManager.getEffectiveZone(LOCOMOTORSURFACE_GROUND, FALSE,
					snapshotCell.blockZone));
			snapshotCell.zone = static_cast<std::uint16_t>(cell->getZone());
			snapshotCell.type = static_cast<std::uint8_t>(cell->getType());
			snapshotCell.flags = static_cast<std::uint8_t>(cell->getFlags());
			snapshotCell.layer = static_cast<std::uint8_t>(cell->getLayer());
			snapshotCell.connectsToLayer = static_cast<std::uint8_t>(
				cell->getConnectLayer());
			snapshotCell.pinched = cell->getPinched() ? 1 : 0;
			// Per-request hierarchy passability is rebuilt by the worker from the
			// immutable block/global-zone facts and is validated owner-side after
			// the unchanged legacy hierarchy preflight.
			snapshotCell.blockPassable = 1;
		if (x >= m_logicalExtent.lo.x && x <= m_logicalExtent.hi.x &&
			y >= m_logicalExtent.lo.y && y <= m_logicalExtent.hi.y)
		{
			snapshotCell.navigationFlags |=
				rts::DETERMINISTIC_PATH_INSIDE_LOGICAL_EXTENT;
		}
			if (cell->hasInfo())
			{
				snapshotCell.navigationFlags |=
					rts::DETERMINISTIC_PATH_HAS_CELL_INFO;
				if (cell->getOpen() || cell->getClosed())
					snapshotCell.navigationFlags |=
						rts::DETERMINISTIC_PATH_METADATA_DIRTY;
			}
			if (cell->isBlockedByAlly())
				snapshotCell.navigationFlags |=
					rts::DETERMINISTIC_PATH_BLOCKED_BY_ALLY;
			if (m_zoneManager.interactsWithBridge(x, y))
				snapshotCell.navigationFlags |=
					rts::DETERMINISTIC_PATH_BLOCK_INTERACTS_WITH_BRIDGE;
		}
	}
	if (m_navigationRevision != generation || output != cellCount)
		return FALSE;
	context.generation = generation;
	context.grid = {};
	context.grid.cells = context.navigationCells.data();
	context.grid.width = static_cast<std::uint32_t>(width);
	context.grid.height = static_cast<std::uint32_t>(height);
	context.grid.originX = m_extent.lo.x;
	context.grid.originY = m_extent.lo.y;
	context.grid.snapshotGeneration = generation;
	return TRUE;
}

Bool Pathfinder::captureOrdinaryPathBatchEntry(Object *obj,
	AIUpdateInterface *ai, const Coord3D *from, const Coord3D *rawTo,
	Int queueOrder, OrdinaryPathQueueBatchEntry &entry,
	const OrdinaryPathQueueBatchContext &context)
{
	if (!obj || !ai || !from || !rawTo || !m_isMapReady ||
		context.generation == 0 || context.generation != m_navigationRevision ||
		m_extent.hi.x < m_extent.lo.x || m_extent.hi.y < m_extent.lo.y ||
		obj->getLayer() != LAYER_GROUND || obj->getCrusherLevel() > 0 ||
		obj->isKindOf(KINDOF_DOZER) || obj->isKindOf(KINDOF_HARVESTER) ||
		ai->getLocomotorSet().getValidSurfaces() != LOCOMOTORSURFACE_GROUND ||
		ai->getLocomotorSet().isDownhillOnly() || ai->isBlockedAndStuck() ||
		ai->canPathThroughUnits() ||
		(ai->getCurLocomotor() && ai->getCurLocomotor()->isUltraAccurate()) ||
		m_ignoreObstacleID != INVALID_ID ||
		(rawTo->x == 0.0f && rawTo->y == 0.0f) ||
		!m_openList.empty() || !m_closedList.empty() ||
		(TheGlobalData && TheGlobalData->m_debugAI == AI_DEBUG_PATHS))
	{
		return FALSE;
	}
	#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding)
		return FALSE;
	#endif
	const LocomotorSet &locomotorSet = ai->getLocomotorSet();
	const Bool isHuman = !obj->getControllingPlayer() ||
		obj->getControllingPlayer()->getPlayerType() != PLAYER_COMPUTER;
	Int radius = 0;
	Bool centerInCell = TRUE;
	getRadiusAndCenter(obj, radius, centerInCell);
	if (radius < 0 || radius > 255)
		return FALSE;

	Coord3D adjustedTo = *rawTo;
	Coord3D clippedFrom = *from;
	clip(&clippedFrom, &adjustedTo);
	const Bool rawStartValid = validMovementPosition(FALSE, LAYER_GROUND,
		locomotorSet, from);
	if (!rts::IsDirectPathRawStartEligible(from->x, from->y, from->z,
		clippedFrom.x, clippedFrom.y, clippedFrom.z, rawStartValid))
	{
		return FALSE;
	}
	if (!centerInCell)
	{
		adjustedTo.x += PATHFIND_CELL_SIZE_F / 2;
		adjustedTo.y += PATHFIND_CELL_SIZE_F / 2;
	}
	if (TheTerrainLogic->getLayerForDestination(&adjustedTo) != LAYER_GROUND)
		return FALSE;
	ICoord2D startIndex;
	ICoord2D goalIndex;
	if (worldToCell(&clippedFrom, &startIndex) ||
		worldToCell(&adjustedTo, &goalIndex))
	{
		return FALSE;
	}
	PathfindCell *startCell = getClippedCell(LAYER_GROUND, &clippedFrom);
	PathfindCell *goalCell = getCell(LAYER_GROUND, goalIndex.x, goalIndex.y);
	// Grid identity exists even when this cell has never needed A-star info.
	// Preserve the warm-info consistency check without allocating search state.
	if (!startCell || !goalCell ||
		startCell != getCell(LAYER_GROUND, startIndex.x, startIndex.y) ||
		(startCell->hasInfo() && (startCell->getXIndex() != startIndex.x ||
			startCell->getYIndex() != startIndex.y)) ||
		startCell->getType() != PathfindCell::CELL_CLEAR ||
		goalCell->getType() != PathfindCell::CELL_CLEAR ||
		startCell->getZone() == PathfindZoneManager::UNINITIALIZED_ZONE ||
		startCell->getZone() != goalCell->getZone() ||
		startCell->getPinched() || goalCell->getPinched() ||
		startCell->getConnectLayer() != LAYER_INVALID ||
		goalCell->getConnectLayer() != LAYER_INVALID ||
		(startCell->hasInfo() && (startCell->getOpen() || startCell->getClosed())) ||
		(goalCell->hasInfo() && (goalCell->getOpen() || goalCell->getClosed())) ||
		!checkDestination(obj, goalIndex.x, goalIndex.y, LAYER_GROUND,
			radius, centerInCell) ||
		!validMovementPosition(FALSE, LAYER_GROUND, locomotorSet, &adjustedTo))
	{
		return FALSE;
	}
	if (m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), FALSE,
		startCell->getZone()) !=
		m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), FALSE,
			goalCell->getZone()))
	{
		return FALSE;
	}

	++m_ordinaryPathRequestToken;
	if (m_ordinaryPathRequestToken == 0)
		++m_ordinaryPathRequestToken;
	entry.objectId = obj->getID();
	entry.queueOrder = queueOrder;
	entry.radius = radius;
	entry.centerInCell = centerInCell;
	entry.isHuman = isHuman;
	entry.rawFrom = *from;
	entry.rawTo = *rawTo;
	entry.ownerToken =
		(static_cast<std::uint64_t>(context.generation) << 32) |
		m_ordinaryPathRequestToken;
	entry.request = {};
	entry.request.expectedSnapshotGeneration = context.generation;
	entry.request.objectId = static_cast<std::uint32_t>(obj->getID());
	entry.request.startX = startIndex.x;
	entry.request.startY = startIndex.y;
	entry.request.goalX = goalIndex.x;
	entry.request.goalY = goalIndex.y;
	entry.request.traversalMask = LOCOMOTORSURFACE_GROUND;
	const std::uint64_t width = static_cast<std::uint64_t>(
		static_cast<std::int64_t>(m_extent.hi.x) - m_extent.lo.x + 1);
	const std::uint64_t height = static_cast<std::uint64_t>(
		static_cast<std::int64_t>(m_extent.hi.y) - m_extent.lo.y + 1);
	const std::uint64_t cellCount = width >
		std::numeric_limits<std::uint64_t>::max() / height ?
		std::numeric_limits<std::uint64_t>::max() : width * height;
	const std::uint64_t expansionBudget = cellCount >
		std::numeric_limits<std::uint64_t>::max() / 8U ?
		std::numeric_limits<std::uint64_t>::max() : cellCount * 8U;
	entry.request.maximumExpandedNodes = expansionBudget >
		std::numeric_limits<std::uint32_t>::max() ?
		std::numeric_limits<std::uint32_t>::max() :
		static_cast<std::uint32_t>(expansionBudget);
	entry.request.availableCellInfoCount =
		PathfindCellInfo::countFreeCellInfos();
	entry.request.requiredZone = static_cast<std::uint16_t>(startCell->getZone());
	entry.request.footprintRadius = static_cast<std::uint8_t>(radius);
	entry.request.centerInCell = centerInCell ? 1 : 0;
	entry.request.allowDiagonal = 1;
	entry.request.allowBlockedStart = 0;
	entry.request.expectedLayer = rts::DETERMINISTIC_PATH_LAYER_GROUND;
	entry.request.requireLegacyDirectLine = 0;
	entry.request.requireObstructedSearch = 1;
	entry.request.isHuman = isHuman ? 1 : 0;
	#if RTS_GENERALS
	entry.request.hierarchyMode =
		rts::DETERMINISTIC_PATH_HIERARCHY_GENERALS;
	#else
	entry.request.hierarchyMode =
		rts::DETERMINISTIC_PATH_HIERARCHY_ZERO_HOUR;
	#endif
	entry.request.hierarchyBlockSize = PathfindZoneManager::ZONE_BLOCK_SIZE;
	++s_ordinaryPathEligibleCount;
	return TRUE;
}

void Pathfinder::captureDirectPathCellFact(Object *obj,
	const LocomotorSet& locomotorSet, Int requiredZone, Int radius,
	Bool centerInCell, Bool isHuman, Bool useCurrentHierarchyPassability,
	Int x, Int y, rts::DirectPathCellFact &fact)
{
	fact = {};
	fact.x = x;
	fact.y = y;
	PathfindCell *center = getCell(LAYER_GROUND, x, y);
	if (!center)
		return;
	fact.zone = static_cast<std::uint16_t>(center->getZone());
	fact.hasPathfindInfo = center->hasInfo() ? 1 : 0;
	Bool clearGround = TRUE;
	Bool hierarchyPassable = TRUE;
	Bool insideLogical = TRUE;
	Bool footprintClear = TRUE;
	Bool noForeignOccupancy = TRUE;
	Bool noLayerConnection = TRUE;
	Bool notPinched = TRUE;
	const Int upper = centerInCell ? radius + 1 : radius;
	for (Int cellX = x - radius; cellX < x + upper; ++cellX)
	{
		for (Int cellY = y - radius; cellY < y + upper; ++cellY)
		{
			PathfindCell *cell = getCell(LAYER_GROUND, cellX, cellY);
			if (!cell)
			{
				clearGround = hierarchyPassable = insideLogical = FALSE;
				footprintClear = noForeignOccupancy = FALSE;
				noLayerConnection = notPinched = FALSE;
				continue;
			}
			clearGround = clearGround &&
				cell->getType() == PathfindCell::CELL_CLEAR &&
				cell->getLayer() == LAYER_GROUND;
			if (useCurrentHierarchyPassability)
				hierarchyPassable = hierarchyPassable &&
					m_zoneManager.isPassable(cellX, cellY);
			insideLogical = insideLogical && (!isHuman ||
				(cellX >= m_logicalExtent.lo.x && cellX <= m_logicalExtent.hi.x &&
				 cellY >= m_logicalExtent.lo.y && cellY <= m_logicalExtent.hi.y));
			footprintClear = footprintClear && cell->getZone() == requiredZone &&
				(validLocomotorSurfacesForCellType(cell->getType()) &
					locomotorSet.getValidSurfaces()) != 0;
			const ObjectID obstacle = cell->getObstacleID();
			const ObjectID position = cell->getPosUnit();
			const ObjectID goal = cell->getGoalUnit();
			noForeignOccupancy = noForeignOccupancy &&
				(obstacle == INVALID_ID || obstacle == obj->getID()) &&
				(position == INVALID_ID || position == obj->getID()) &&
				(goal == INVALID_ID || goal == obj->getID()) &&
				(cell->getFlags() == PathfindCell::NO_UNITS ||
				 position == obj->getID() || goal == obj->getID());
			noLayerConnection = noLayerConnection &&
				cell->getConnectLayer() == LAYER_INVALID;
			notPinched = notPinched && !cell->getPinched();
		}
	}
	if (clearGround) fact.flags |= rts::DIRECT_PATH_FACT_CLEAR_GROUND;
	if (hierarchyPassable) fact.flags |= rts::DIRECT_PATH_FACT_HIERARCHY_PASSABLE;
	if (insideLogical) fact.flags |= rts::DIRECT_PATH_FACT_INSIDE_LOGICAL_EXTENT;
	if (footprintClear) fact.flags |= rts::DIRECT_PATH_FACT_FOOTPRINT_CLEAR;
	if (noForeignOccupancy) fact.flags |= rts::DIRECT_PATH_FACT_NO_FOREIGN_OCCUPANCY;
	if (noLayerConnection) fact.flags |= rts::DIRECT_PATH_FACT_NO_LAYER_CONNECTION;
	if (notPinched) fact.flags |= rts::DIRECT_PATH_FACT_NOT_PINCHED;
	if (!center->hasInfo() || (!center->getOpen() && !center->getClosed()))
		fact.flags |= rts::DIRECT_PATH_FACT_METADATA_CLEAN;
}

Bool Pathfinder::captureDirectPathBatchEntry(Object *obj,
	AIUpdateInterface *ai, const Coord3D *from, const Coord3D *rawTo,
	Int queueOrder, DirectPathQueueBatchEntry &entry)
{
	if (!obj || !ai || !from || !rawTo || !m_isMapReady ||
		obj->getLayer() != LAYER_GROUND || obj->getCrusherLevel() > 0 ||
		obj->isKindOf(KINDOF_DOZER) || obj->isKindOf(KINDOF_HARVESTER) ||
		ai->getLocomotorSet().getValidSurfaces() != LOCOMOTORSURFACE_GROUND ||
		ai->getLocomotorSet().isDownhillOnly() || ai->isBlockedAndStuck() ||
		ai->canPathThroughUnits() ||
		(ai->getCurLocomotor() && ai->getCurLocomotor()->isUltraAccurate()) ||
		m_ignoreObstacleID != INVALID_ID ||
		(rawTo->x == 0.0f && rawTo->y == 0.0f) ||
		!m_openList.empty() || !m_closedList.empty())
	{
		return FALSE;
	}
	const LocomotorSet &locomotorSet = ai->getLocomotorSet();
	const Bool isHuman = !obj->getControllingPlayer() ||
		obj->getControllingPlayer()->getPlayerType() != PLAYER_COMPUTER;

	Int radius = 0;
	Bool centerInCell = TRUE;
	getRadiusAndCenter(obj, radius, centerInCell);
	if (radius < 0 || radius > 255)
		return FALSE;
	Coord3D adjustedTo = *rawTo;
	Coord3D clippedFrom = *from;
	clip(&clippedFrom, &adjustedTo);
	const Bool rawStartValid = validMovementPosition(FALSE, LAYER_GROUND,
		locomotorSet, from);
	if (!rts::IsDirectPathRawStartEligible(from->x, from->y, from->z,
		clippedFrom.x, clippedFrom.y, clippedFrom.z, rawStartValid))
	{
		return FALSE;
	}
	if (!centerInCell)
	{
		adjustedTo.x += PATHFIND_CELL_SIZE_F / 2;
		adjustedTo.y += PATHFIND_CELL_SIZE_F / 2;
	}
	if (TheTerrainLogic->getLayerForDestination(&adjustedTo) != LAYER_GROUND)
		return FALSE;
	ICoord2D startIndex;
	ICoord2D goalIndex;
	if (worldToCell(&clippedFrom, &startIndex) ||
		worldToCell(&adjustedTo, &goalIndex))
	{
		return FALSE;
	}
	PathfindCell *startCell = getClippedCell(LAYER_GROUND, &clippedFrom);
	PathfindCell *goalCell = getCell(LAYER_GROUND, goalIndex.x, goalIndex.y);
	// Cold cells have valid grid identity but no optional A-star coordinates.
	if (!startCell || !goalCell ||
		startCell != getCell(LAYER_GROUND, startIndex.x, startIndex.y) ||
		(startCell->hasInfo() && (startCell->getXIndex() != startIndex.x ||
			startCell->getYIndex() != startIndex.y)) ||
		startCell->getType() != PathfindCell::CELL_CLEAR ||
		goalCell->getType() != PathfindCell::CELL_CLEAR ||
		startCell->getZone() == PathfindZoneManager::UNINITIALIZED_ZONE ||
		startCell->getZone() != goalCell->getZone() ||
		startCell->getPinched() || goalCell->getPinched() ||
		startCell->getConnectLayer() != LAYER_INVALID ||
		goalCell->getConnectLayer() != LAYER_INVALID ||
		!checkDestination(obj, goalIndex.x, goalIndex.y, LAYER_GROUND,
			radius, centerInCell) ||
		!validMovementPosition(FALSE, LAYER_GROUND, locomotorSet, &adjustedTo))
	{
		return FALSE;
	}
	const zoneStorageType requiredZone = startCell->getZone();
	if (m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), FALSE,
		startCell->getZone()) !=
		m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), FALSE,
			goalCell->getZone()))
	{
		return FALSE;
	}
	const UnsignedInt generation = m_navigationRevision;

	std::vector<rts::DeterministicPathPoint> callbackPoints;
	std::vector<rts::DirectPathCellFact> callbackFacts;
	try
	{
		callbackPoints.resize(rts::DETERMINISTIC_DIRECT_PATH_MAX_CALLBACKS);
	}
	catch (...)
	{
		return FALSE;
	}
	std::size_t callbackCount = 0;
	if (!rts::BuildLegacySupercoverCallbacks(startIndex.x, startIndex.y,
		goalIndex.x, goalIndex.y, callbackPoints.data(), callbackPoints.size(),
		callbackCount) || callbackCount == 0 ||
		callbackCount > rts::DETERMINISTIC_DIRECT_PATH_MAX_CALLBACKS)
	{
		return FALSE;
	}
	callbackPoints.resize(callbackCount);
	try
	{
		callbackFacts.resize(callbackCount);
	}
	catch (...)
	{
		return FALSE;
	}

	for (std::size_t i = 0; i < callbackCount; ++i)
		captureDirectPathCellFact(obj, locomotorSet, requiredZone, radius,
			centerInCell, isHuman, FALSE, callbackPoints[i].x,
			callbackPoints[i].y, callbackFacts[i]);
	static const Int neighborX[rts::DETERMINISTIC_DIRECT_PATH_NEIGHBOR_COUNT] =
		{1, 0, -1, 0, 1, -1, -1, 1};
	static const Int neighborY[rts::DETERMINISTIC_DIRECT_PATH_NEIGHBOR_COUNT] =
		{0, 1, 0, -1, 1, 1, -1, -1};
	rts::DirectPathCellFact neighborFacts[rts::DETERMINISTIC_DIRECT_PATH_NEIGHBOR_COUNT];
	for (Int i = 0; i < rts::DETERMINISTIC_DIRECT_PATH_NEIGHBOR_COUNT; ++i)
		captureDirectPathCellFact(obj, locomotorSet, requiredZone, radius,
			centerInCell, isHuman, FALSE, startIndex.x + neighborX[i],
			startIndex.y + neighborY[i], neighborFacts[i]);

	// Fact capture is read-only on the game owner.  A generation change here
	// rejects future owner-thread reentrancy before a job or any legacy metadata
	// mutation exists; worker threads never read this live counter.
	if (m_navigationRevision != generation)
		return FALSE;
	++m_directPathRequestToken;
	if (m_directPathRequestToken == 0)
		++m_directPathRequestToken;
	const UnsignedInt requestToken = m_directPathRequestToken;
	entry.objectId = obj->getID();
	entry.queueOrder = queueOrder;
	entry.radius = radius;
	entry.centerInCell = centerInCell;
	entry.isHuman = isHuman;
	entry.rawFrom = *from;
	entry.rawTo = *rawTo;
	entry.callbackFacts.swap(callbackFacts);
	for (Int i = 0; i < rts::DETERMINISTIC_DIRECT_PATH_NEIGHBOR_COUNT; ++i)
		entry.neighborFacts[i] = neighborFacts[i];
	entry.snapshot = {};
	entry.snapshot.callbacks = entry.callbackFacts.data();
	entry.snapshot.callbackCount = entry.callbackFacts.size();
	entry.snapshot.startNeighbors = entry.neighborFacts.data();
	entry.snapshot.startNeighborCount =
		rts::DETERMINISTIC_DIRECT_PATH_NEIGHBOR_COUNT;
	entry.snapshot.topologyOccupancyGeneration = generation;
	entry.snapshot.requestToken = requestToken;
	entry.snapshot.objectId = static_cast<std::uint32_t>(obj->getID());
	entry.snapshot.availableCellInfoCount =
		PathfindCellInfo::countFreeCellInfos();
	entry.snapshot.startX = startIndex.x;
	entry.snapshot.startY = startIndex.y;
	entry.snapshot.goalX = goalIndex.x;
	entry.snapshot.goalY = goalIndex.y;
	entry.snapshot.requiredZone = static_cast<std::uint16_t>(requiredZone);
	entry.snapshot.expectedLayer = rts::DETERMINISTIC_PATH_LAYER_GROUND;

	++s_directPathEligibleCount;
	if (s_directPathMinCallbackCount == 0 || callbackCount < s_directPathMinCallbackCount)
		s_directPathMinCallbackCount = static_cast<UnsignedInt>(callbackCount);
	if (callbackCount > s_directPathMaxCallbackCount)
		s_directPathMaxCallbackCount = static_cast<UnsignedInt>(callbackCount);
	return TRUE;
}

Path *Pathfinder::tryDirectPathBatchResult(Object *obj,
	const LocomotorSet& locomotorSet, const Coord3D *from,
	const Coord3D *rawTo, Bool isHuman, Bool &materializationBegan)
{
	materializationBegan = FALSE;
	DirectPathQueueBatchContext *context = m_directPathBatchContext;
	if (!context || !obj || !from || !rawTo ||
		context->activeObjectId != obj->getID())
	{
		return nullptr;
	}
	DirectPathQueueBatchEntry *entry = nullptr;
	for (std::size_t i = 0; i < context->entries.size(); ++i)
	{
		DirectPathQueueBatchEntry &candidate = context->entries[i];
		if (!candidate.consumed &&
			candidate.queueOrder == context->activeQueueOrder &&
			candidate.objectId == obj->getID())
		{
			entry = &candidate;
			break;
		}
	}
	if (!entry)
		return nullptr;
	entry->consumed = TRUE;
	#if defined(_WIN64)
	context->performanceCompletion.beginOperation();
	PathPerformanceReferenceOperationGuard referenceOperation(
		&context->performanceCompletion,
		&entry->performanceReferenceOperationCompleted,
		&entry->performanceReferenceOperationCommitted,
		&materializationBegan);
	PathPerformanceInterval validate(&context->performanceBatch,
		rts::performance::KERNEL_PERFORMANCE_VALIDATE);
	PathPerformanceInterval commit;
	#endif
	if (!context->ready || !rts::UseParallelSimulation() ||
		!ShouldUseDirectPathAuthority() ||
		from->x != entry->rawFrom.x || from->y != entry->rawFrom.y ||
		from->z != entry->rawFrom.z || rawTo->x != entry->rawTo.x ||
		rawTo->y != entry->rawTo.y || rawTo->z != entry->rawTo.z ||
		isHuman != entry->isHuman)
	{
		return nullptr;
	}

	Int radius = 0;
	Bool centerInCell = TRUE;
	getRadiusAndCenter(obj, radius, centerInCell);
	if (radius != entry->radius || centerInCell != entry->centerInCell)
		return nullptr;
	Coord3D adjustedTo = *rawTo;
	Coord3D clippedFrom = *from;
	clip(&clippedFrom, &adjustedTo);
	const Bool rawStartValid = validMovementPosition(FALSE, LAYER_GROUND,
		locomotorSet, from);
	if (!rts::IsDirectPathRawStartEligible(from->x, from->y, from->z,
		clippedFrom.x, clippedFrom.y, clippedFrom.z, rawStartValid))
	{
		return nullptr;
	}
	if (!centerInCell)
	{
		adjustedTo.x += PATHFIND_CELL_SIZE_F / 2;
		adjustedTo.y += PATHFIND_CELL_SIZE_F / 2;
	}
	ICoord2D startIndex;
	ICoord2D goalIndex;
	if (worldToCell(&clippedFrom, &startIndex) ||
		worldToCell(&adjustedTo, &goalIndex) ||
		startIndex.x != entry->snapshot.startX ||
		startIndex.y != entry->snapshot.startY ||
		goalIndex.x != entry->snapshot.goalX ||
		goalIndex.y != entry->snapshot.goalY)
	{
		return nullptr;
	}
	PathfindCell *startCell = getClippedCell(LAYER_GROUND, &clippedFrom);
	PathfindCell *goalCell = getCell(LAYER_GROUND, goalIndex.x, goalIndex.y);
	if (!startCell || !goalCell || !m_openList.empty() || !m_closedList.empty())
		return nullptr;

	const auto sameFact = [](const rts::DirectPathCellFact &left,
		const rts::DirectPathCellFact &right)
	{
		return left.x == right.x && left.y == right.y &&
			left.zone == right.zone && left.flags == right.flags &&
			left.hasPathfindInfo == right.hasPathfindInfo;
	};
	for (std::size_t i = 0; i < entry->callbackFacts.size(); ++i)
	{
		rts::DirectPathCellFact current;
		captureDirectPathCellFact(obj, locomotorSet,
			entry->snapshot.requiredZone, radius, centerInCell, isHuman, TRUE,
			entry->callbackFacts[i].x, entry->callbackFacts[i].y, current);
		if (!sameFact(current, entry->callbackFacts[i]))
		{
			++s_directPathStaleCount;
			return nullptr;
		}
	}
	for (std::size_t i = 0; i < entry->neighborFacts.size(); ++i)
	{
		rts::DirectPathCellFact current;
		captureDirectPathCellFact(obj, locomotorSet,
			entry->snapshot.requiredZone, radius, centerInCell, isHuman, TRUE,
			entry->neighborFacts[i].x, entry->neighborFacts[i].y, current);
		if (!sameFact(current, entry->neighborFacts[i]))
		{
			++s_directPathStaleCount;
			return nullptr;
		}
	}
	const rts::DeterministicDirectPathExecutionSnapshot execution =
		context->batch.requestExecutionSnapshot(entry->batchIndex);
	if (!execution.submitted || !execution.succeeded ||
		execution.state != rts::DIRECT_PATH_EXECUTION_WORKER)
	{
		return nullptr;
	}
	const rts::DirectPathSearchResult &result =
		context->batch.result(entry->batchIndex);
	const rts::DirectPathSnapshot &snapshot = entry->snapshot;
	const Bool resultCurrent = rts::IsDirectPathResultCurrent(result,
		snapshot.topologyOccupancyGeneration, snapshot.requestToken,
		static_cast<std::uint32_t>(obj->getID()));
	if (!resultCurrent)
	{
		if (result.topologyOccupancyGeneration !=
			snapshot.topologyOccupancyGeneration ||
			result.requestToken != snapshot.requestToken ||
			result.objectId != static_cast<std::uint32_t>(obj->getID()))
		{
			++s_directPathStaleCount;
		}
		else if (!rts::IsDirectPathAdvisoryFallbackStatus(result.status))
		{
			++s_directPathFailureCount;
		}
		return nullptr;
	}
	const Bool materializationPlanValid =
		rts::IsDirectPathMaterializationPlanValid(snapshot, result,
			PathfindCellInfo::countFreeCellInfos());
	if (!materializationPlanValid)
	{
		++s_directPathFailureCount;
		return nullptr;
	}
	const std::vector<rts::DirectPathCellFact> &callbackFacts =
		entry->callbackFacts;

	// Every serial-fallback condition ends above.  From this point onward the
	// request owns any legacy metadata/list/debug mutation and must terminate
	// here even if a defensive release check catches an internal inconsistency.
	materializationBegan = TRUE;
	#if defined(_WIN64)
	validate.end();
	commit.begin(&context->performanceBatch,
		rts::performance::KERNEL_PERFORMANCE_COMMIT);
	#endif
	ICoord2D cellPosition = goalIndex;
	Bool allocationSucceeded = goalCell->allocateInfo(cellPosition);
	DEBUG_ASSERTCRASH(allocationSucceeded,
		("Validated direct path could not allocate goal metadata."));
	if (startCell != goalCell)
	{
		cellPosition = startIndex;
		allocationSucceeded = allocationSucceeded && startCell->allocateInfo(cellPosition);
		DEBUG_ASSERTCRASH(allocationSucceeded,
			("Validated direct path could not allocate start metadata."));
	}
	if (!allocationSucceeded)
	{
		goalCell->releaseInfo();
		++s_directPathFailureCount;
		return nullptr;
	}
	m_isTunneling = false;
	startCell->startPathfind(goalCell);
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding)
		m_openList.reset(startCell);
	else
#endif
	{
		m_openList.reset();
		startCell->putOnSortedOpenList(m_openList);
	}
	m_closedList.reset();
	PathfindCell *parentCell = m_openList.getHead();
	parentCell->removeFromOpenList(m_openList);
	if (parentCell != goalCell)
	{
		parentCell->putOnClosedList(m_closedList);
		PathfindCell *fromCell = startCell;
		for (std::size_t i = 1; i < callbackFacts.size(); ++i)
		{
			const rts::DirectPathCellFact &fact = callbackFacts[i];
			PathfindCell *toCell = getCell(LAYER_GROUND, fact.x, fact.y);
			ICoord2D callbackPosition = {fact.x, fact.y};
			const Bool callbackAllocated = toCell && toCell->allocateInfo(callbackPosition);
			DEBUG_ASSERTCRASH(callbackAllocated,
				("Validated direct path callback allocation failed."));
			if (!callbackAllocated)
			{
				cleanOpenAndClosedLists();
				goalCell->releaseInfo();
				++s_directPathFailureCount;
				return nullptr;
			}
			toCell->setBlockedByAlly(false);
			const UnsignedInt newCostSoFar = fromCell->getCostSoFar() +
				0.5f * COST_ORTHOGONAL;
			if (!(toCell->getOpen() || toCell->getClosed()) ||
				toCell->getCostSoFar() > newCostSoFar)
			{
				toCell->setCostSoFar(newCostSoFar);
				toCell->setParentCell(fromCell);
				toCell->setTotalCost(toCell->getCostSoFar() +
					toCell->costToGoal(goalCell));
				if (toCell->getClosed()) toCell->removeFromClosedList(m_closedList);
				if (toCell->getOpen()) toCell->removeFromOpenList(m_openList);
				toCell->putOnSortedOpenList(m_openList);
			}
			fromCell = toCell;
		}
		const Int neighborAllocations = examineNeighboringCells(startCell, goalCell,
			locomotorSet, isHuman, centerInCell, radius, startIndex, obj,
			NO_ATTACK, TRUE);
		const Bool neighborAccountingMatches =
			static_cast<std::size_t>(neighborAllocations) ==
			result.startNeighborAllocationCount;
		DEBUG_ASSERTCRASH(neighborAccountingMatches,
			("Direct path start-ring allocation accounting changed."));
		if (!neighborAccountingMatches)
		{
			cleanOpenAndClosedLists();
			goalCell->releaseInfo();
			++s_directPathFailureCount;
			return nullptr;
		}
		parentCell = m_openList.getHead();
		DEBUG_ASSERTCRASH(parentCell == goalCell,
			("Direct path materialization did not preserve the legacy goal pop."));
		if (parentCell != goalCell)
		{
			cleanOpenAndClosedLists();
			goalCell->releaseInfo();
			++s_directPathFailureCount;
			return nullptr;
		}
		parentCell->removeFromOpenList(m_openList);
	}

	if (TheGlobalData->m_debugAI == AI_DEBUG_PATHS)
		debugShowSearch(true);
	Path *path = buildActualPath(obj, locomotorSet.getValidSurfaces(), from,
		goalCell, centerInCell, false);
	const Int cumulativeBeforeCleanup = m_cumulativeCellsAllocated;
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding)
	{
		parentCell->releaseInfo();
		cleanOpenAndClosedLists();
	}
	else
#endif
	{
		cleanOpenAndClosedLists();
		parentCell->releaseInfo();
	}
	const Bool cumulativeAccountingMatches =
		static_cast<std::size_t>(m_cumulativeCellsAllocated -
			cumulativeBeforeCleanup) == result.cumulativeCellCount;
	DEBUG_ASSERTCRASH(cumulativeAccountingMatches,
		("Direct path cumulative-cell accounting changed."));
	if (path)
	{
		const Bool unsupportedAuthority = !rts::UseParallelSimulation() ||
			!ShouldUseDirectPathAuthority();
		const Bool shadowAuthority = rts::UseSimulationShadowOracle();
		const Bool staleAuthority = !resultCurrent;
		const Bool malformedAuthority = !materializationPlanValid ||
			!cumulativeAccountingMatches;
		if (unsupportedAuthority) ++s_directPathUnsupportedAuthorityCount;
		if (shadowAuthority) ++s_directPathShadowAuthorityCount;
		if (staleAuthority) ++s_directPathStaleAuthorityCount;
		if (malformedAuthority) ++s_directPathMalformedAuthorityCount;
		if (!unsupportedAuthority && !shadowAuthority && !staleAuthority &&
			!malformedAuthority)
		{
			#if defined(_WIN64)
			entry->performanceReferenceOperationCommitted = TRUE;
			#endif
			++s_directPathAuthoritativeCommitCount;
			if (context->multiWorkerExecution)
				++s_directPathAuthoritativeMultiWorkerCommitCount;
		}
	}
	else
		++s_directPathFailureCount;
	return path;
}

Path *Pathfinder::tryOrdinaryPathBatchResult(Object *obj,
	const LocomotorSet& locomotorSet, const Coord3D *from,
	const Coord3D *rawTo, Bool isHuman, Bool hierarchyUnrestricted,
	Bool &materializationBegan)
{
	materializationBegan = FALSE;
	OrdinaryPathQueueBatchContext *context = m_ordinaryPathBatchContext;
	if (!context || !obj || !from || !rawTo || !context->ready ||
		context->activeObjectId != obj->getID())
	{
		return nullptr;
	}
	OrdinaryPathQueueBatchEntry *entry = nullptr;
	std::size_t entryIndex = 0;
	for (; entryIndex < context->entries.size(); ++entryIndex)
	{
		OrdinaryPathQueueBatchEntry &candidate = context->entries[entryIndex];
		if (!candidate.consumed &&
			candidate.queueOrder == context->activeQueueOrder &&
			candidate.objectId == obj->getID())
		{
			entry = &candidate;
			break;
		}
	}
	if (!entry)
		return nullptr;
	entry->consumed = TRUE;
	#if defined(_WIN64)
	context->performanceCompletion.beginOperation();
	PathPerformanceReferenceOperationGuard referenceOperation(
		&context->performanceCompletion,
		&entry->performanceReferenceOperationCompleted,
		&entry->performanceReferenceOperationCommitted,
		&materializationBegan);
	PathPerformanceInterval validate(&context->performanceBatch,
		rts::performance::KERNEL_PERFORMANCE_VALIDATE);
	PathPerformanceInterval commit;
	#endif
	if (from->x != entry->rawFrom.x || from->y != entry->rawFrom.y ||
		from->z != entry->rawFrom.z || rawTo->x != entry->rawTo.x ||
		rawTo->y != entry->rawTo.y || rawTo->z != entry->rawTo.z ||
		isHuman != entry->isHuman ||
		m_navigationRevision != context->generation ||
		!m_openList.empty() || !m_closedList.empty())
	{
		++s_ordinaryPathStaleCount;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}

	Int radius = 0;
	Bool centerInCell = TRUE;
	getRadiusAndCenter(obj, radius, centerInCell);
	if (radius != entry->radius || centerInCell != entry->centerInCell)
	{
		++s_ordinaryPathStaleCount;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}
	Coord3D adjustedTo = *rawTo;
	Coord3D clippedFrom = *from;
	clip(&clippedFrom, &adjustedTo);
	const Bool rawStartValid = validMovementPosition(FALSE, LAYER_GROUND,
		locomotorSet, from);
	if (!rts::IsDirectPathRawStartEligible(from->x, from->y, from->z,
		clippedFrom.x, clippedFrom.y, clippedFrom.z, rawStartValid))
	{
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}
	if (!centerInCell)
	{
		adjustedTo.x += PATHFIND_CELL_SIZE_F / 2;
		adjustedTo.y += PATHFIND_CELL_SIZE_F / 2;
	}
	ICoord2D startIndex;
	ICoord2D goalIndex;
	if (worldToCell(&clippedFrom, &startIndex) ||
		worldToCell(&adjustedTo, &goalIndex) ||
		startIndex.x != entry->request.startX ||
		startIndex.y != entry->request.startY ||
		goalIndex.x != entry->request.goalX ||
		goalIndex.y != entry->request.goalY)
	{
		++s_ordinaryPathStaleCount;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}
	PathfindCell *startCell = getClippedCell(LAYER_GROUND, &clippedFrom);
	PathfindCell *goalCell = getCell(LAYER_GROUND, goalIndex.x, goalIndex.y);
	if (!startCell || !goalCell || startCell->getPinched() ||
		goalCell->getPinched() || startCell->getConnectLayer() != LAYER_INVALID ||
		goalCell->getConnectLayer() != LAYER_INVALID ||
		static_cast<std::uint16_t>(startCell->getZone()) !=
			entry->request.requiredZone ||
		static_cast<std::uint16_t>(goalCell->getZone()) !=
			entry->request.requiredZone ||
		!checkDestination(obj, goalIndex.x, goalIndex.y, LAYER_GROUND,
			radius, centerInCell) ||
		!validMovementPosition(FALSE, LAYER_GROUND, locomotorSet, &adjustedTo))
	{
		++s_ordinaryPathStaleCount;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}

	const rts::DeterministicDirectPathExecutionSnapshot execution =
		context->batch.requestExecutionSnapshot(entry->batchIndex);
	const rts::DeterministicOrdinaryPathBatchResult result =
		context->batch.result(entry->batchIndex);
	if (!execution.submitted || !execution.succeeded ||
		execution.state != rts::DIRECT_PATH_EXECUTION_WORKER ||
		result.snapshotGeneration != context->generation ||
		result.objectId != static_cast<std::uint32_t>(obj->getID()) ||
		result.ownerToken != entry->ownerToken)
	{
		++s_ordinaryPathValidationFailureCount;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}
	if (result.status != rts::DETERMINISTIC_PATH_FOUND)
	{
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}
	const std::size_t cellCount = context->navigationCells.size();
	const std::size_t hierarchyBlockSize =
		entry->request.hierarchyBlockSize;
	const std::size_t hierarchyBlockWidth = hierarchyBlockSize == 0 ? 0 :
		(static_cast<std::size_t>(context->grid.width) +
			hierarchyBlockSize - 1) / hierarchyBlockSize;
	const std::size_t hierarchyBlockHeight = hierarchyBlockSize == 0 ? 0 :
		(static_cast<std::size_t>(context->grid.height) +
			hierarchyBlockSize - 1) / hierarchyBlockSize;
	const std::size_t hierarchyBlockCount =
		hierarchyBlockWidth != 0 && hierarchyBlockHeight <=
			std::numeric_limits<std::size_t>::max() / hierarchyBlockWidth ?
			hierarchyBlockWidth * hierarchyBlockHeight : 0;
	if (cellCount == 0 || result.points == nullptr || result.pointCount == 0 ||
		result.pointCount > cellCount || result.allocationCount > cellCount ||
		result.cleanupCount > cellCount ||
		result.cleanupCount > static_cast<std::size_t>(
			std::numeric_limits<Int>::max()) ||
		result.cleanupCount !=
			static_cast<std::size_t>(result.cumulativeCellCount) ||
		result.cleanupCount == std::numeric_limits<std::size_t>::max() ||
		static_cast<std::size_t>(result.discoveredNodeCount) !=
			result.cleanupCount + 1 ||
		(result.allocationCount != 0 && result.allocationOrder == nullptr) ||
		(result.cleanupCount != 0 && result.cleanupOrder == nullptr) ||
		(result.passableBlockCount != 0 &&
			result.passableBlockIndices == nullptr) ||
		result.passableBlockCount > hierarchyBlockCount ||
		(result.hierarchyAllPassable && result.passableBlockCount != 0) ||
		(!result.hierarchyAllPassable && result.passableBlockCount == 0) ||
		result.hierarchyAllPassable != (hierarchyUnrestricted != FALSE) ||
		hierarchyBlockCount == 0 ||
		result.materializationPlanHash == 0 ||
		rts::ComputeDeterministicOrdinaryPathPlanHash(result.points,
			result.pointCount, result.allocationOrder, result.allocationCount,
			result.cleanupOrder, result.cleanupCount,
			result.passableBlockIndices, result.passableBlockCount,
			result.hierarchyAllPassable,
			result.snapshotGeneration, result.objectId, result.ownerToken) !=
			result.materializationPlanHash)
	{
		++s_ordinaryPathValidationFailureCount;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}
	std::vector<unsigned char> expectedPassable;
	try
	{
		expectedPassable.assign(hierarchyBlockCount,
			result.hierarchyAllPassable ? 1 : 0);
	}
	catch (...)
	{
		++s_ordinaryPathValidationFailureCount;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}
	if (!result.hierarchyAllPassable)
	{
		for (std::size_t i = 0; i < result.passableBlockCount; ++i)
		{
			const std::uint32_t block = result.passableBlockIndices[i];
			if (block >= hierarchyBlockCount || expectedPassable[block] != 0)
			{
				++s_ordinaryPathValidationFailureCount;
				++s_ordinaryPathSerialFallbackCount;
				return nullptr;
			}
			expectedPassable[block] = 1;
		}
	}
	for (std::size_t blockY = 0; blockY < hierarchyBlockHeight; ++blockY)
	{
		for (std::size_t blockX = 0; blockX < hierarchyBlockWidth; ++blockX)
		{
			const Int x = context->grid.originX + static_cast<Int>(
				blockX * hierarchyBlockSize);
			const Int y = context->grid.originY + static_cast<Int>(
				blockY * hierarchyBlockSize);
			const Bool livePassable = m_zoneManager.clipIsPassable(x, y);
			if ((livePassable ? 1 : 0) != expectedPassable[
				blockY * hierarchyBlockWidth + blockX])
			{
				++s_ordinaryPathStaleCount;
				++s_ordinaryPathSerialFallbackCount;
				return nullptr;
			}
		}
	}
	if (rts::UseSimulationShadowOracle())
	{
		context->pendingShadowEntry = entryIndex;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}
	if (!ShouldUseOrdinaryPathAuthority())
	{
		++s_ordinaryPathValidationFailureCount;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}

	if (result.allocationCount > static_cast<std::size_t>(
			PathfindCellInfo::countFreeCellInfos()))
	{
		++s_ordinaryPathValidationFailureCount;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}

	std::vector<unsigned char> discovered;
	std::vector<unsigned char> allocations;
	std::vector<PathfindCell *> pathCells;
	std::vector<PathfindCell *> cleanupCells;
	std::vector<PathfindCell *> allocationCells;
	try
	{
		discovered.assign(cellCount, 0);
		allocations.assign(cellCount, 0);
		pathCells.reserve(result.pointCount);
		cleanupCells.reserve(result.cleanupCount);
		allocationCells.reserve(result.allocationCount);
	}
	catch (...)
	{
		++s_ordinaryPathValidationFailureCount;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}
	const auto indexToCoordinates = [&](std::uint32_t index, Int &x, Int &y)
	{
		if (index >= cellCount)
			return FALSE;
		x = context->grid.originX +
			static_cast<Int>(index % context->grid.width);
		y = context->grid.originY +
			static_cast<Int>(index / context->grid.width);
		return TRUE;
	};
	const auto pointToIndex = [&](const rts::DeterministicPathPoint &point,
		std::uint32_t &index)
	{
		if (point.x < context->grid.originX || point.y < context->grid.originY)
			return FALSE;
		const std::uint64_t localX = static_cast<std::uint64_t>(
			static_cast<std::int64_t>(point.x) - context->grid.originX);
		const std::uint64_t localY = static_cast<std::uint64_t>(
			static_cast<std::int64_t>(point.y) - context->grid.originY);
		if (localX >= context->grid.width || localY >= context->grid.height)
			return FALSE;
		index = static_cast<std::uint32_t>(localY * context->grid.width + localX);
		return TRUE;
	};
	std::uint32_t goalCellIndex = 0;
	rts::DeterministicPathPoint goalPoint = {};
	goalPoint.x = goalIndex.x;
	goalPoint.y = goalIndex.y;
	if (!pointToIndex(goalPoint, goalCellIndex))
	{
		++s_ordinaryPathValidationFailureCount;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}
	discovered[goalCellIndex] = 1;
	for (std::size_t i = 0; i < result.cleanupCount; ++i)
	{
		const std::uint32_t index = result.cleanupOrder[i];
		Int x = 0;
		Int y = 0;
		if (!indexToCoordinates(index, x, y) || index == goalCellIndex ||
			discovered[index] != 0)
		{
			++s_ordinaryPathValidationFailureCount;
			++s_ordinaryPathSerialFallbackCount;
			return nullptr;
		}
		PathfindCell *cell = getCell(LAYER_GROUND, x, y);
		if (!cell)
		{
			++s_ordinaryPathValidationFailureCount;
			++s_ordinaryPathSerialFallbackCount;
			return nullptr;
		}
		discovered[index] = 1;
		cleanupCells.push_back(cell);
	}

	std::uint32_t previousPathIndex = 0;
	for (std::size_t i = 0; i < result.pointCount; ++i)
	{
		const rts::DeterministicPathPoint &point = result.points[i];
		std::uint32_t index = 0;
		if (point.layer != rts::DETERMINISTIC_PATH_LAYER_GROUND ||
			!pointToIndex(point, index) || discovered[index] == 0)
		{
			++s_ordinaryPathValidationFailureCount;
			++s_ordinaryPathSerialFallbackCount;
			return nullptr;
		}
		if (i == 0 && (point.x != startIndex.x || point.y != startIndex.y))
		{
			++s_ordinaryPathValidationFailureCount;
			++s_ordinaryPathSerialFallbackCount;
			return nullptr;
		}
		if (i + 1 == result.pointCount && index != goalCellIndex)
		{
			++s_ordinaryPathValidationFailureCount;
			++s_ordinaryPathSerialFallbackCount;
			return nullptr;
		}
		if (i != 0)
		{
			const Int dx = IABS(static_cast<Int>(index % context->grid.width) -
				static_cast<Int>(previousPathIndex % context->grid.width));
			const Int dy = IABS(static_cast<Int>(index / context->grid.width) -
				static_cast<Int>(previousPathIndex / context->grid.width));
			if ((dx == 0 && dy == 0) || dx > 1 || dy > 1)
			{
				++s_ordinaryPathValidationFailureCount;
				++s_ordinaryPathSerialFallbackCount;
				return nullptr;
			}
		}
		PathfindCell *cell = getCell(LAYER_GROUND, point.x, point.y);
		if (!cell)
		{
			++s_ordinaryPathValidationFailureCount;
			++s_ordinaryPathSerialFallbackCount;
			return nullptr;
		}
		pathCells.push_back(cell);
		previousPathIndex = index;
	}

	std::size_t expectedAllocationCount = 0;
	for (std::size_t i = 0; i < cellCount; ++i)
	{
		if (discovered[i] == 0)
			continue;
		Int x = 0;
		Int y = 0;
		if (!indexToCoordinates(static_cast<std::uint32_t>(i), x, y))
			continue;
		PathfindCell *cell = getCell(LAYER_GROUND, x, y);
		const rts::DeterministicPathCell &snapshotCell =
			context->navigationCells[i];
		const Bool expectedHasInfo = (snapshotCell.navigationFlags &
			rts::DETERMINISTIC_PATH_HAS_CELL_INFO) != 0;
		const Bool insideLogical = x >= m_logicalExtent.lo.x &&
			x <= m_logicalExtent.hi.x && y >= m_logicalExtent.lo.y &&
			y <= m_logicalExtent.hi.y;
		const zoneStorageType liveBlockZone = m_zoneManager.getBlockZone(
			LOCOMOTORSURFACE_GROUND, FALSE, x, y, m_map);
		const zoneStorageType liveGlobalZone = m_zoneManager.getEffectiveZone(
			LOCOMOTORSURFACE_GROUND, FALSE, liveBlockZone);
		const Bool liveBridgeInteraction =
			m_zoneManager.interactsWithBridge(x, y);
		if (!cell || cell->hasInfo() != expectedHasInfo ||
			static_cast<std::uint32_t>(validLocomotorSurfacesForCellType(
				cell->getType())) != snapshotCell.traversalMask ||
			static_cast<std::uint32_t>(cell->getObstacleID()) !=
				snapshotCell.obstacleObjectId ||
			static_cast<std::uint32_t>(cell->getPosUnit()) !=
				snapshotCell.positionObjectId ||
			static_cast<std::uint32_t>(cell->getGoalUnit()) !=
				snapshotCell.goalObjectId ||
			static_cast<std::uint16_t>(liveBlockZone) != snapshotCell.blockZone ||
			static_cast<std::uint16_t>(liveGlobalZone) != snapshotCell.globalZone ||
			static_cast<std::uint16_t>(cell->getZone()) != snapshotCell.zone ||
			static_cast<std::uint8_t>(cell->getType()) != snapshotCell.type ||
			static_cast<std::uint8_t>(cell->getFlags()) != snapshotCell.flags ||
			static_cast<std::uint8_t>(cell->getLayer()) != snapshotCell.layer ||
			static_cast<std::uint8_t>(cell->getConnectLayer()) !=
				snapshotCell.connectsToLayer ||
			(cell->getPinched() ? 1 : 0) != snapshotCell.pinched ||
			(cell->isBlockedByAlly() ? 1 : 0) !=
				((snapshotCell.navigationFlags &
					rts::DETERMINISTIC_PATH_BLOCKED_BY_ALLY) ? 1 : 0) ||
			(cell->hasInfo() && (cell->getOpen() || cell->getClosed()) ? 1 : 0) !=
				((snapshotCell.navigationFlags &
					rts::DETERMINISTIC_PATH_METADATA_DIRTY) ? 1 : 0) ||
			(insideLogical ? 1 : 0) != ((snapshotCell.navigationFlags &
				rts::DETERMINISTIC_PATH_INSIDE_LOGICAL_EXTENT) ? 1 : 0) ||
			(liveBridgeInteraction ? 1 : 0) !=
				((snapshotCell.navigationFlags &
					rts::DETERMINISTIC_PATH_BLOCK_INTERACTS_WITH_BRIDGE) ? 1 : 0))
		{
			++s_ordinaryPathStaleCount;
			++s_ordinaryPathSerialFallbackCount;
			return nullptr;
		}
		if (!expectedHasInfo)
			++expectedAllocationCount;
	}
	if (expectedAllocationCount != result.allocationCount)
	{
		++s_ordinaryPathValidationFailureCount;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}
	for (std::size_t i = 0; i < result.allocationCount; ++i)
	{
		const std::uint32_t index = result.allocationOrder[i];
		Int x = 0;
		Int y = 0;
		if (!indexToCoordinates(index, x, y) || discovered[index] == 0 ||
			allocations[index] != 0 ||
			(context->navigationCells[index].navigationFlags &
				rts::DETERMINISTIC_PATH_HAS_CELL_INFO) != 0)
		{
			++s_ordinaryPathValidationFailureCount;
			++s_ordinaryPathSerialFallbackCount;
			return nullptr;
		}
		allocations[index] = 1;
		PathfindCell *allocationCell = getCell(LAYER_GROUND, x, y);
		if (!allocationCell)
		{
			++s_ordinaryPathValidationFailureCount;
			++s_ordinaryPathSerialFallbackCount;
			return nullptr;
		}
		allocationCells.push_back(allocationCell);
	}
	std::size_t expectedPrefix = 0;
	if (allocations[goalCellIndex] != 0)
	{
		if (result.allocationOrder[expectedPrefix++] != goalCellIndex)
		{
			++s_ordinaryPathValidationFailureCount;
			++s_ordinaryPathSerialFallbackCount;
			return nullptr;
		}
	}
	std::uint32_t startCellIndex = 0;
	if (!pointToIndex(result.points[0], startCellIndex))
	{
		++s_ordinaryPathValidationFailureCount;
		++s_ordinaryPathSerialFallbackCount;
		return nullptr;
	}
	if (startCellIndex != goalCellIndex && allocations[startCellIndex] != 0)
	{
		if (expectedPrefix >= result.allocationCount ||
			result.allocationOrder[expectedPrefix++] != startCellIndex)
		{
			++s_ordinaryPathValidationFailureCount;
			++s_ordinaryPathSerialFallbackCount;
			return nullptr;
		}
	}
	// No fallback is allowed beyond this line. Every allocation, chain and
	// cleanup-order proof above is immutable against the owner generation.
	materializationBegan = TRUE;
	#if defined(_WIN64)
	validate.end();
	commit.begin(&context->performanceBatch,
		rts::performance::KERNEL_PERFORMANCE_COMMIT);
	#endif
	std::size_t allocatedCount = 0;
	for (; allocatedCount < allocationCells.size(); ++allocatedCount)
	{
		const std::uint32_t index = result.allocationOrder[allocatedCount];
		ICoord2D position;
		position.x = context->grid.originX +
			static_cast<Int>(index % context->grid.width);
		position.y = context->grid.originY +
			static_cast<Int>(index / context->grid.width);
		if (!allocationCells[allocatedCount]->allocateInfo(position))
			break;
	}
	if (allocatedCount != allocationCells.size())
	{
		while (allocatedCount != 0)
			allocationCells[--allocatedCount]->releaseInfo();
		++s_ordinaryPathValidationFailureCount;
		return nullptr;
	}
	m_isTunneling = false;
	pathCells.front()->startPathfind(pathCells.back());
	for (std::size_t i = 1; i < pathCells.size(); ++i)
	{
		pathCells[i]->setBlockedByAlly(false);
		pathCells[i]->setParentCell(pathCells[i - 1]);
	}
	Path *path = buildActualPath(obj, locomotorSet.getValidSurfaces(), from,
		pathCells.back(), centerInCell, false);
	for (std::size_t i = 0; i < cleanupCells.size(); ++i)
		cleanupCells[i]->releaseInfo();
	pathCells.back()->releaseInfo();
	m_cumulativeCellsAllocated += static_cast<Int>(result.cleanupCount);
	if (path)
	{
		#if defined(_WIN64)
		entry->performanceReferenceOperationCommitted = TRUE;
		#endif
		++s_ordinaryPathAuthoritativeCommitCount;
		if (context->multiWorkerExecution)
			++s_ordinaryPathAuthoritativeMultiWorkerCommitCount;
	}
	else
	{
		++s_ordinaryPathValidationFailureCount;
	}
	return path;
}

void Pathfinder::completeOrdinaryPathShadowComparison(Object *obj,
	PathfindCell *serialGoalCell)
{
	OrdinaryPathQueueBatchContext *context = m_ordinaryPathBatchContext;
	if (!context || context->pendingShadowEntry ==
		std::numeric_limits<std::size_t>::max() ||
		context->pendingShadowEntry >= context->entries.size())
	{
		return;
	}
	const std::size_t entryIndex = context->pendingShadowEntry;
	context->pendingShadowEntry = std::numeric_limits<std::size_t>::max();
	const OrdinaryPathQueueBatchEntry &entry = context->entries[entryIndex];
	if (!obj || entry.objectId != obj->getID())
		return;
	const rts::DeterministicOrdinaryPathBatchResult result =
		context->batch.result(entry.batchIndex);
	if (result.status != rts::DETERMINISTIC_PATH_FOUND ||
		result.points == nullptr || result.pointCount == 0)
	{
		return;
	}
	++s_ordinaryPathShadowComparisonCount;
	if (!serialGoalCell)
	{
		++s_ordinaryPathShadowMismatchCount;
		return;
	}
	std::vector<PathfindCell *> reversePath;
	try
	{
		reversePath.reserve(result.pointCount);
		for (PathfindCell *cell = serialGoalCell; cell;
			cell = cell->getParentCell())
		{
			if (reversePath.size() >= result.pointCount)
			{
				++s_ordinaryPathShadowMismatchCount;
				return;
			}
			reversePath.push_back(cell);
		}
	}
	catch (...)
	{
		++s_ordinaryPathShadowMismatchCount;
		return;
	}
	if (reversePath.size() != result.pointCount)
	{
		++s_ordinaryPathShadowMismatchCount;
		return;
	}
	for (std::size_t i = 0; i < result.pointCount; ++i)
	{
		PathfindCell *cell = reversePath[result.pointCount - 1 - i];
		if (result.points[i].x != cell->getXIndex() ||
			result.points[i].y != cell->getYIndex() ||
			result.points[i].layer !=
				static_cast<std::uint8_t>(cell->getLayer()))
		{
			++s_ordinaryPathShadowMismatchCount;
			return;
		}
	}
}
#endif


/**
 * Find a short, valid path between given locations.
 * Uses A* algorithm.
 */
Path *Pathfinder::findPath( Object *obj, const LocomotorSet& locomotorSet, const Coord3D *from,
											 const Coord3D *rawTo, Bool allowDirectPathOffload)
{
	if (!clientSafeQuickDoesPathExist(locomotorSet, from, rawTo)) {
		return nullptr;
	}
	Bool isHuman = true;
	if (obj && obj->getControllingPlayer() && (obj->getControllingPlayer()->getPlayerType()==PLAYER_COMPUTER)) {
		isHuman = false; // computer gets to cheat.
	}

	m_zoneManager.clearPassableFlags();
	Path *hPat = findHierarchicalPath(isHuman, locomotorSet, from, rawTo, false);
	Bool hierarchyUnrestricted = FALSE;
	if (hPat) {
		deleteInstance(hPat);
	}	else {
		m_zoneManager.setAllPassable();
		hierarchyUnrestricted = TRUE;
	}

#if !defined(_MSC_VER) || _MSC_VER >= 1300
	if (allowDirectPathOffload)
	{
		Bool directMaterializationBegan = FALSE;
		Path *directPath = tryDirectPathBatchResult(obj, locomotorSet, from, rawTo,
			isHuman, directMaterializationBegan);
		if (directPath || directMaterializationBegan)
			return directPath;
		Bool ordinaryMaterializationBegan = FALSE;
		Path *ordinaryPath = tryOrdinaryPathBatchResult(obj, locomotorSet,
			from, rawTo, isHuman, hierarchyUnrestricted,
			ordinaryMaterializationBegan);
		if (ordinaryPath || ordinaryMaterializationBegan)
			return ordinaryPath;
		++s_directPathSerialFallbackCount;
	}
#else
	(void)allowDirectPathOffload;
	(void)hierarchyUnrestricted;
#endif

	#if defined(_WIN64) && (!defined(_MSC_VER) || _MSC_VER >= 1300)
	const Bool directLegacyFallback =
		BeginPathPerformanceLegacyFallback(m_directPathBatchContext);
	const Bool ordinaryLegacyFallback =
		BeginPathPerformanceLegacyFallback(m_ordinaryPathBatchContext);
	#endif
	Path *pat = internalFindPath(obj, locomotorSet, from, rawTo);
	#if defined(_WIN64) && (!defined(_MSC_VER) || _MSC_VER >= 1300)
	CompletePathPerformanceLegacyFallback(m_directPathBatchContext,
		directLegacyFallback);
	CompletePathPerformanceLegacyFallback(m_ordinaryPathBatchContext,
		ordinaryLegacyFallback);
	#endif
	#if !defined(_MSC_VER) || _MSC_VER >= 1300
	if (pat == nullptr)
		completeOrdinaryPathShadowComparison(obj, nullptr);
	#endif
	if (pat!=nullptr) {
		return pat;
	}

	return nullptr;
}
/**
 * Find a short, valid path between given locations.
 * Uses A* algorithm.
 */
Path *Pathfinder::internalFindPath( Object *obj, const LocomotorSet& locomotorSet, const Coord3D *from,
													 const Coord3D *rawTo)
{
	//CRCDEBUG_LOG(("Pathfinder::findPath()"));
#ifdef INTENSE_DEBUG
	DEBUG_LOG(("internal find path..."));
#endif

#ifdef DEBUG_LOGGING
	Int startTimeMS = ::GetTickCount();
#endif
	Bool centerInCell = true;
	Int radius = 0;
	if (obj) {
		getRadiusAndCenter(obj, radius, centerInCell);
	}

	Bool isHuman = true;
	if (obj && obj->getControllingPlayer() && (obj->getControllingPlayer()->getPlayerType()==PLAYER_COMPUTER)) {
		isHuman = false; // computer gets to cheat.
	}

	if (rawTo->x == 0.0f && rawTo->y == 0.0f) {
		DEBUG_LOG(("Attempting pathfind to 0,0, generally a bug."));
		return nullptr;
	}
	DEBUG_ASSERTCRASH(m_openList.empty() && m_closedList.empty(), ("Dangling lists."));
	if (m_isMapReady == false) {
		return nullptr;
	}

	Coord3D adjustTo = *rawTo;
	Coord3D *to = &adjustTo;
	Coord3D clipFrom = *from;
	clip(&clipFrom, &adjustTo);

	if (!centerInCell) {
		adjustTo.x += PATHFIND_CELL_SIZE_F/2;
		adjustTo.y += PATHFIND_CELL_SIZE_F/2;
	}

	m_isTunneling = false;

	PathfindLayerEnum destinationLayer = TheTerrainLogic->getLayerForDestination(to);
	// determine goal cell
	PathfindCell *goalCell = getCell( destinationLayer, to );
	if (goalCell == nullptr) {
		return nullptr;
	}

	ICoord2D cell;
	worldToCell( to, &cell );

	if (!checkDestination(obj, cell.x, cell.y, destinationLayer, radius, centerInCell)) {
		return nullptr;
	}
	// determine start cell
	ICoord2D startCellNdx;
	worldToCell(&clipFrom, &startCellNdx);
	PathfindLayerEnum layer = LAYER_GROUND;
	if (obj) {
		layer = obj->getLayer();
	}
	PathfindCell *parentCell = getClippedCell( layer,&clipFrom );
	if (parentCell == nullptr) {
		return nullptr;
	}

	ICoord2D pos2d;
	worldToCell(to, &pos2d);
	if (!goalCell->allocateInfo(pos2d)) {
		return nullptr;
	}
	if (parentCell!=goalCell) {
		worldToCell(&clipFrom, &pos2d);
		if (!parentCell->allocateInfo(pos2d)) {
			goalCell->releaseInfo();
			return nullptr;
		}
	}
	//
	// Determine if this pathfind is "tunneling" or not.
	// A tunneling pathfind starts from within an obstacle, and is allowed
	// to ignore obstacle cells until it reaches a cell that is no longer
	// classified as an obstacle.  At that point, the pathfind behaves normally.
	//
	m_isTunneling = parentCell->getType() == PathfindCell::CELL_OBSTACLE;

	Int zone1, zone2;
	Bool isCrusher = obj ? obj->getCrusherLevel() > 0 : false;
	zone1 = m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), isCrusher, parentCell->getZone());
	zone2 =  m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), isCrusher, goalCell->getZone());

	if ( (layer==LAYER_WALL && zone1 == 0) || (destinationLayer==LAYER_WALL && zone2 == 0) ) {
#if RETAIL_COMPATIBLE_PATHFINDING
		if (s_useFixedPathfinding)
#endif
		{
			goalCell->releaseInfo();
			parentCell->releaseInfo();
		}
		return nullptr;
	}

	if (goalCell->isObstaclePresent(m_ignoreObstacleID) || m_isTunneling) {
		// Use terrain zones instead of building zones, since we are moving into or out of a building.
		zone2 = m_zoneManager.getEffectiveTerrainZone(zone2);
		zone2 =  m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), isCrusher, zone2);
		zone1 = m_zoneManager.getEffectiveTerrainZone(zone1);
		zone1 = m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), isCrusher, zone1);
	}

	//DEBUG_LOG(("Zones %d to %d", zone1, zone2));

	if ( zone1 != zone2) {
		//DEBUG_LOG(("Intense Debug Info - Pathfind Zone screen failed-cannot reach desired location."));
		goalCell->releaseInfo();
		parentCell->releaseInfo();
		return nullptr;
	}

	// sanity check - if destination is invalid, can't path there
	if (!validMovementPosition( isCrusher, destinationLayer, locomotorSet, to ))	{
		m_isTunneling = false;
		goalCell->releaseInfo();
		parentCell->releaseInfo();
		return nullptr;
	}

	// sanity check - if source is invalid, we have to cheat
	if (!validMovementPosition( isCrusher, layer, locomotorSet, from ))	{
		// somehow we got to an impassable location.
		m_isTunneling = true;
	}

	parentCell->startPathfind(goalCell);

	// initialize "open" list to contain start cell
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		m_openList.reset(parentCell);
	}
	else
#endif
	{
		m_openList.reset();
		parentCell->putOnSortedOpenList(m_openList);
	}

	// "closed" list is initially empty
	m_closedList.reset();

	Int cellCount = 0;
	PathfindGroundWindow neighbors;
#ifdef PATHFIND_GROUND_SUMMARY
	unsigned int beforeBuckets = 2049;
#endif
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
	bool stream = false;
	bool warmNav = false;
	bool frontier = false;
	bool route = false;
	bool extend = false;
	PathfindCellInfo *previousClose = nullptr;
	PathfindFrontierScope frontierScope;
	PathfindLaneCounts *streamCounts = nullptr;
	PathfindRouteEvent search;
	search.begin(obj ? obj->getID() : INVALID_ID, m_navigationRevision, m_cumulativeCellsAllocated, false);
	if (search.row) {
		search.row->x = startCellNdx.x;
		search.row->y = startCellNdx.y;
		search.row->gx = cell.x;
		search.row->gy = cell.y;
		search.row->radius = radius;
		search.row->layer = layer;
		search.row->destination = destinationLayer;
		search.row->surfaces = locomotorSet.getValidSurfaces();
	}
#endif
	PathfindLineAdmissionCache lineAdmissions;
	Int remainingBeforeCaching = 0;
	const Int expansionsBeforeCaching = 512;
#ifdef PATHFIND_GROUND_SUMMARY
	// Defer the map scan to long searches. Recheck the session policy
	// before activation since retail recovery can switch the live lists.
	const Int summaryDelay = 8192;
	Int remainingBeforeSummary = summaryDelay;
#endif
#if !defined(MEMORYPOOL_OVERRIDE_MALLOC) && (!defined(_MSC_VER) || _MSC_VER >= 1300)
	// Single-cell movers have the same stable ground admission inputs.
	// Restrict the additional cases to native fixed-path searches.
	bool cacheFootprint = radius > 0;
#ifdef PATHFIND_GROUND_SUMMARY
	if (!radius && centerInCell && ShouldUseCurrentNativeFixedPathfinding())
		cacheFootprint = true;
#endif
	if (
#if RETAIL_COMPATIBLE_PATHFINDING
		s_useFixedPathfinding && !s_forceCleanCells &&
#endif
		obj && cacheFootprint && !locomotorSet.isDownhillOnly() &&
		m_extent.lo.x >= 0 && m_extent.lo.y >= 0)
	{
		remainingBeforeCaching = expansionsBeforeCaching;
	}
#endif

	//
	// Continue search until "open" list is empty, or
	// until goal is found.
	//
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
	if (search.row) lineAdmissions.observeSpans(&search.row->spans);
#endif
	while( !m_openList.empty() )
	{
#ifdef PATHFIND_GROUND_SUMMARY
		if (beforeBuckets && --beforeBuckets == 0) {
			static const bool enabled = usePathBuckets();
			if (enabled && ShouldUseCurrentNativeFixedPathfinding()) {
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
				const bool migrated = PathfindCell::beginOpenBuckets(m_openList);
				if (pathfindLanes().stream || pathfindLanes().nav) {
					stream = migrated && m_openList.beginSearchStream();
					warmNav = stream && pathfindLanes().nav;
					frontier = stream && pathfindLanes().frontier;
					route = frontier && pathfindLanes().route;
					extend = route && pathfindLanes().extend;
					// This one-time migration precedes the 4096th eligible ground
					// expansion. Keep all progress, even if layers or tunneling
					// delayed the cache. Activation counts the cache-opening pop.
					if (route && pathfindLanes().earlySummary) {
						const Int delay = 4096 - expansionsBeforeCaching + 1;
						remainingBeforeSummary -= summaryDelay - delay;
					}
					streamCounts = pathfindLanes().counters();
					if (frontier)
						frontierScope.begin(streamCounts);
					if (streamCounts) {
						if (stream) ++streamCounts->streamSearches;
						else ++streamCounts->streamFallbacks;
					}
				}
#else
				PathfindCell::beginOpenBuckets(m_openList);
#endif
			}
			static const bool locality = usePathLocality();
			if (locality &&
#if RETAIL_COMPATIBLE_PATHFINDING
				s_useFixedPathfinding && !s_forceCleanCells &&
#endif
				ShouldUseCurrentNativeFixedPathfinding()) {
				m_closedList.beginCloseHints();
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
				static const bool journal = useCloseJournal();
				if (frontier && journal)
					m_closedList.beginCloseJournal();
#endif
			}
		}
#endif
		// take head cell off of open list - it has lowest estimated total path cost
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
		if (search.row) ++search.row->pops;
		if (stream) {
			parentCell = frontier ?
				PathfindCell::popFrontier(m_openList, m_closedList, goalCell, previousClose) :
				m_openList.popStreamHead();
			if (streamCounts) ++streamCounts->streamPops;
		} else
#endif
		{
			parentCell = m_openList.getHead();
			parentCell->removeFromOpenList(m_openList);
		}

		if (parentCell == goalCell)
		{
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
			if (search.row) {
				search.row->reached = 1;
				search.afterExpansion(lineAdmissions);
			}
#endif
#ifdef PATHFIND_GROUND_SUMMARY
			PathfindCell::finishOpenBuckets(m_openList);
#endif
			// success - found a path to the goal
			Bool show = TheGlobalData->m_debugAI==AI_DEBUG_PATHS;
#ifdef INTENSE_DEBUG
			DEBUG_LOG(("internal find path SUCCESS..."));
			Int count = 0;
			if (cellCount>1000 && obj) {
				show = true;
				DEBUG_LOG(("cells %d obj %s %x from (%f,%f) to(%f, %f)", count, obj->getTemplate()->getName().str(), obj, from->x, from->y, to->x, to->y));
#ifdef STATE_MACHINE_DEBUG
				if( obj->getAIUpdateInterface() )
				{
					DEBUG_LOG(("State %s",  obj->getAIUpdateInterface()->getCurrentStateName().str()));
				}
#endif
				TheScriptEngine->AppendDebugMessage("Big path", false);
			}
#endif
			if (show)
				debugShowSearch(true);

			m_isTunneling = false;
			#if !defined(_MSC_VER) || _MSC_VER >= 1300
			completeOrdinaryPathShadowComparison(obj, goalCell);
			#endif
			// construct and return path
			Path *path =  buildActualPath( obj, locomotorSet.getValidSurfaces(), from, goalCell, centerInCell, false );
#if RETAIL_COMPATIBLE_PATHFINDING
			if (!s_useFixedPathfinding)
			{
				parentCell->releaseInfo();
				cleanOpenAndClosedLists();
			}
			else
#endif
			{
				cleanOpenAndClosedLists();
				parentCell->releaseInfo();
			}
			return path;
		}

		// put parent cell onto closed list - its evaluation is finished
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
		if (frontier) {
			if (streamCounts) ++streamCounts->frontierCloses;
		} else
#endif
			parentCell->putOnClosedList( m_closedList );

#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
		if (warmNav)
			m_openList.prefetchNavHead();
#endif
		// Check to see if we can change layers in this cell.
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
		// A transition can claim only this coordinate. It need not be
		// visible in the ordinary ground membership summary.
		lineAdmissions.beforeLayerChange(parentCell, LAYER_INVALID);
#endif
		checkChangeLayers(parentCell);

		if (remainingBeforeCaching > 0 && parentCell->getLayer() == LAYER_GROUND && !m_isTunneling)
		{
			--remainingBeforeCaching;
#ifdef PATHFIND_GROUND_SUMMARY
			if (remainingBeforeCaching == expansionsBeforeCaching - 4 && goalCell &&
				ShouldUseCurrentNativeFixedPathfinding())
			{
				lineAdmissions.activateWindow(parentCell->getXIndex(), parentCell->getYIndex(),
					goalCell->getXIndex(), goalCell->getYIndex());
			}
#endif
			if (remainingBeforeCaching == 0) {
#ifdef PATHFIND_GROUND_SUMMARY
				// Entries only suppress redundant checks. Starting cold is
				// safe, including when the larger allocation fails.
				lineAdmissions.retireWindow();
#endif
				lineAdmissions.activate(m_extent.hi.x, m_extent.hi.y);
#ifdef PATHFIND_GROUND_SUMMARY
				static const bool blockRays = usePathRayBlocks();
				static const bool spanRays = usePathRaySpans();
				lineAdmissions.setBlockRays((blockRays || spanRays) && lineAdmissions.isActive() &&
					ShouldUseCurrentNativeFixedPathfinding());
				if (spanRays)
					lineAdmissions.requestSpans();
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
				else if (pathfindLanes().local) {
					lineAdmissions.requestOctets(pathfindLanes().wave, pathfindLanes().arcs);
					if (pathfindLanes().chord) lineAdmissions.requestChords(pathfindLanes().routeStop);
				}
#endif
#endif
			}
		}
#ifdef PATHFIND_GROUND_SUMMARY
		if (!remainingBeforeCaching && remainingBeforeSummary > 0 && lineAdmissions.isActive() &&
			parentCell->getLayer() == LAYER_GROUND && !m_isTunneling &&
			--remainingBeforeSummary == 0 && m_extent.lo.x == 0 && m_extent.lo.y == 0 &&
			ShouldUseCurrentNativeFixedPathfinding())
		{
#ifdef PATHFIND_SIM_LANES
			// Clear-prefix inserts require the same exact zone penalty proof.
			static const bool peaks = useLogicPeaks() || pathfindLanes().enabled || pathfindLanes().nav;
#else
			static const bool peaks = useLogicPeaks();
#endif
			ICoord2D summaryStart = { -1, -1 };
			bool routeProof = false, routeMarked = false, routeTerminal = false;
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
			if (route) {
				summaryStart = startCellNdx;
				if (pathfindLanes().routeFloor) lineAdmissions.requestFloor();
				routeProof = pathfindLanes().routeProof;
				routeMarked = pathfindLanes().routeMarked;
				routeTerminal = pathfindLanes().routeTerminal;
			}
			if (pathfindLanes().batchSummary)
				lineAdmissions.prepareGround<true>(m_map, m_zoneManager,
					LAYER_GROUND, radius, centerInCell != FALSE, peaks, summaryStart.x, summaryStart.y, routeProof, routeMarked, routeTerminal);
			else
#endif
				lineAdmissions.prepareGround(m_map, m_zoneManager,
					LAYER_GROUND, radius, centerInCell != FALSE, peaks, summaryStart.x, summaryStart.y, routeProof, routeMarked, routeTerminal);
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
			if (pathfindLanes().fast)
				lineAdmissions.requestFast(pathfindLanes().accel);
			else if (pathfindLanes().accel)
				lineAdmissions.requestAccel();
			else if (pathfindLanes().suffix)
				lineAdmissions.requestSuffix();
			else if (pathfindLanes().arcStop)
				lineAdmissions.requestArcStops();
			if (pathfindLanes().cursor)
				lineAdmissions.requestCursor();
			if (pathfindLanes().rayStep)
				lineAdmissions.enableRaySteps();
#endif
		}
#endif
		// The serial search leaves terrain, occupancy and movement inputs stable.
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
		if (search.row && !search.row->summary && lineAdmissions.ground()) {
			search.row->summary = 1;
			search.row->exactZones = lineAdmissions.exactZones();
			search.row->allMarked = lineAdmissions.allMarked();
			if (search.row->allMarked && pathfindLanes().routePhases)
				QueryPerformanceCounter(&search.row->summaryEnd);
		}
#endif
		// Exact listed costs skip only ground steps with no route or list update.
		cellCount += examineNeighboringCells(parentCell, goalCell, locomotorSet, isHuman, centerInCell, radius,
			startCellNdx, obj, NO_ATTACK, FALSE, lineAdmissions.isActive() ? &lineAdmissions : nullptr, &neighbors);
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR && !defined(REAL_DIST)
		// The summary starts after all warm-up countdowns have expired.
		// At each handoff the next head is still on the live open list.
		if (route && lineAdmissions.ground() && lineAdmissions.exactZones() &&
#if RETAIL_COMPATIBLE_PATHFINDING
			s_useFixedPathfinding && !s_forceCleanCells &&
#endif
			!m_isTunneling && !locomotorSet.isDownhillOnly() &&
			(locomotorSet.getValidSurfaces() & validLocomotorSurfacesForCellType(PathfindCell::CELL_CLEAR)) &&
			getCell(LAYER_GROUND, goalCell->getXIndex(), goalCell->getYIndex())) {
			unsigned rayPending = 0;
			const auto pop = [&]() {
				parentCell = PathfindCell::popFrontier(m_openList, m_closedList, goalCell, previousClose);
				m_openList.prefetchRouteHead(m_map, lineAdmissions.ground(), m_extent.hi.x, lineAdmissions.stride());
			};
			unsigned consumed = 0;
			const PathfindLaneOptions &lanes = pathfindLanes();
			if (lanes.routeDry) {
				consumed = PathfindRoutePage::runDry(m_map, m_openList, pop, goalCell, m_extent, m_logicalExtent,
					isHuman, radius + 1, lineAdmissions, cellCount, streamCounts, rayPending,
					lanes.routeSides && locomotorSet.getValidSurfaces() == LOCOMOTORSURFACE_GROUND, lanes.routeFront, lanes.routeFused,
					lanes.routeListed);
			}
			if (lanes.routeHeads)
				consumed = PathfindRoutePage::runHeads(m_map, m_openList, pop, goalCell, m_extent, m_logicalExtent,
					isHuman, radius + 1, lineAdmissions, cellCount, streamCounts, search.row ? &search.row->heads : nullptr);
			if (rayPending) {
				cellCount += examineNeighboringCells(parentCell, goalCell, locomotorSet, isHuman, centerInCell, radius,
					startCellNdx, obj, NO_ATTACK, TRUE, &lineAdmissions, &neighbors, rayPending);
			} else consumed += PathfindRoutePage::dispatch(pathfindLanes().routeWindow &&
				!lineAdmissions.allMarked(), pathfindLanes().routeHead && !lineAdmissions.allMarked(),
				streamCounts, m_map, m_openList,
				[&](int &, int &) { return m_openList.getHead(); },
				[&](int &x, int &y) { return m_openList.peekRouteHead(x, y); },
				pop, goalCell, m_extent, m_logicalExtent, isHuman, radius + 1, lineAdmissions, cellCount, streamCounts,
				extend, [&](PathfindCell *parent) {
					if (search.row) ++search.row->rayParents;
					PathfindRaySample sample(search.row);
					// prepareGround requires the full map. Both endpoints are
					// in bounds and getCell resolves to the ground array here.
					const Bool rayCrusher = obj ? obj->getCrusherLevel() > 0 : false;
					PathfindGroundLineVisit<Pathfinder, PathfindCell, CellAlongLineProc> visit(
						lineAdmissions, examineCellsCallback, parent->getCostSoFar(), COST_ORTHOGONAL / 2);
					if (lineAdmissions.accel() && !lineAdmissions.cursorEnabled() &&
						visit.stopsOnAccel(m_map, parent->getXIndex(), parent->getYIndex(),
							goalCell->getXIndex(), goalCell->getYIndex(), radius))
						return;
					if (lineAdmissions.routeStops() && visit.stopsAtPinch(m_map, parent->getXIndex(),
						parent->getYIndex(), goalCell->getXIndex(), goalCell->getYIndex()))
						return;
					ExamineCellsStruct info = { this, &locomotorSet, centerInCell, isHuman,
						rayCrusher, radius, obj, goalCell, &lineAdmissions, nullptr };
					const auto rejectArc = [&](PathfindCell *from, PathfindCell *to, int tx, int ty) {
						// Same rejection order as examineCellsCallback on a verified
						// all-marked ground map. An unexamined footprint still needs
						// its live scan, including any cache publication or denial.
						typedef PathfindLineAdmissionCache Cache;
						if (!validMovementPosition(rayCrusher, locomotorSet.getValidSurfaces(), to, from))
							return Cache::ArcTerrain;
						if (to->getPinched()) return Cache::ArcPinched;
						if (isHuman && (tx < m_logicalExtent.lo.x || ty < m_logicalExtent.lo.y ||
							tx > m_logicalExtent.hi.x || ty > m_logicalExtent.hi.y))
							return Cache::ArcLogical;
						const unsigned char *flag = lineAdmissions.interior(tx, ty, radius);
						if (flag && (*flag & Cache::Checked)) {
							if (*flag & Cache::Blocked) return Cache::ArcBlocked;
							if (*flag & Cache::FixedAlly) return Cache::ArcAlly;
						}
						return Cache::ArcContinue;
					};
					if (lineAdmissions.cursorEnabled() && visit.tryCursor(this, m_map, LAYER_GROUND,
						parent->getXIndex(), parent->getYIndex(), goalCell->getXIndex(), goalCell->getYIndex(),
						&info, rejectArc))
						return;
					visit.walkGround(this, m_map, LAYER_GROUND, parent->getXIndex(), parent->getYIndex(),
						goalCell->getXIndex(), goalCell->getYIndex(), &info, [&](int tx, int ty) {
							// Only a cold ground target can reach these rejections.
							// Earlier terrain, zone and logical checks are read-only.
							// Reuse only completed footprints, never a pending scan.
							if (m_map[tx][ty].getPinched()) return true;
							const unsigned char *flag = lineAdmissions.interior(tx, ty, radius);
							return flag && (*flag & PathfindLineAdmissionCache::Checked) &&
								(*flag & (PathfindLineAdmissionCache::Blocked | PathfindLineAdmissionCache::FixedAlly));
						}, rejectArc);
				}, [&](PathfindCell *parent, bool ranRay) {
					if (ranRay && search.row) ++search.row->rayTails;
					return examineNeighboringCells(parent, goalCell, locomotorSet, isHuman, centerInCell, radius,
						startCellNdx, obj, NO_ATTACK, TRUE, &lineAdmissions, &neighbors, rayPending);
				}, pathfindLanes().local ? &rayPending : nullptr, pathfindLanes().routeInsert);
			if (search.row && consumed) {
				search.row->pops += consumed;
				++search.row->pages;
				search.row->parents += consumed;
				if (consumed > search.row->longest) search.row->longest = consumed;
			}
		}
#endif
	}

#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
	if (search.row) search.afterExpansion(lineAdmissions);
#endif
#ifdef PATHFIND_GROUND_SUMMARY
	// An empty frontier can be refilled during a pop. End bucket mode
	// only on search exit, even when cleanup sees an already empty list.
	PathfindCell::finishOpenBuckets(m_openList);
#endif
	// failure - goal cannot be reached
#if defined(RTS_DEBUG)
#ifdef INTENSE_DEBUG
	DEBUG_LOG(("internal find path FAILURE..."));
#endif
	if (TheGlobalData->m_debugAI == AI_DEBUG_PATHS)
	{
		extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);
 		RGBColor color;
		color.blue = 0;
		color.red = color.green = 1;
		addIcon(nullptr, 0, 0, color);
		debugShowSearch(false);
		Coord3D pos;
		pos = *from;
		pos.z = TheTerrainLogic->getGroundHeight( pos.x, pos.y ) + 0.5f;
		addIcon(&pos, 3*PATHFIND_CELL_SIZE_F, 600, color);
		pos = *to;
		pos.z = TheTerrainLogic->getGroundHeight( pos.x, pos.y ) + 0.5f;
		addIcon(&pos, 3*PATHFIND_CELL_SIZE_F, 600, color);
		Real dx, dy;
		dx = from->x - to->x;
		dy = from->y - to->y;

		Int count = sqrt(dx*dx+dy*dy)/(PATHFIND_CELL_SIZE_F/2);
		if (count<2) count = 2;
		Int i;
		color.green = 0;
		for (i=1; i<count; i++) {
			pos.x = from->x + (to->x-from->x)*i/count;
			pos.y = from->y + (to->y-from->y)*i/count;
			pos.z = TheTerrainLogic->getGroundHeight( pos.x, pos.y ) + 0.5f;
			addIcon(&pos, PATHFIND_CELL_SIZE_F/2, 60, color);

		}
	}

	if (obj) {
#ifdef DUMP_PERF_STATS
		TheGameLogic->incrementOverallFailedPathfinds();
#endif
#ifdef STATE_MACHINE_DEBUG
		if( obj->getAIUpdateInterface() )
		{
			DEBUG_LOG(("state %s", obj->getAIUpdateInterface()->getCurrentStateName().str()));
		}
#endif
	}
#endif

#ifdef DEBUG_LOGGING
	if (obj)
	{
		Bool valid;
		valid = validMovementPosition( isCrusher, obj->getLayer(), locomotorSet, to ) ;

		DEBUG_LOG(("%d Pathfind failed from (%f,%f) to (%f,%f), OV %d --", TheGameLogic->getFrame(), from->x, from->y, to->x, to->y, valid));
		DEBUG_LOG(("Unit '%s', time %f, cells %d", obj->getTemplate()->getName().str(), (::GetTickCount()-startTimeMS)/1000.0f,cellCount));
	}
#endif

	m_isTunneling = false;
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding)
	{
		goalCell->releaseInfo();
		cleanOpenAndClosedLists();
	}
	else
#endif
	{
		cleanOpenAndClosedLists();
		parentCell->releaseInfo();
		goalCell->releaseInfo();
	}
	return nullptr;
}

#undef PATHFIND_GROUND_SUMMARY

/**
 * Checks to see if there is enough path width at this cell for ground
 * movement.  Returns the width available.
 */
Int Pathfinder::clearCellForDiameter(Bool crusher, Int cellX, Int cellY, PathfindLayerEnum layer, Int pathDiameter)
{
	Int radius = pathDiameter/2;
	Int numCellsAbove = radius;
	if (radius==0) numCellsAbove++;
	Int i, j;
	Bool clear = true;
	Bool cutCorners = false;
	if (radius>1) {
		cutCorners = true;
		// We remove the outside corner cells from the check.
	}
	for (i=cellX-radius; i<cellX+numCellsAbove; i++) {
		Bool xMinOrMax = (i==cellX-radius) || (i==cellX+numCellsAbove-1);
		for (j=cellY-radius; j<cellY+numCellsAbove; j++) {
			Bool yMinOrMax = (j==cellY-radius) || (j==cellY+numCellsAbove-1);
			if (xMinOrMax && yMinOrMax && cutCorners) {
				continue; // this is an outside corner cell, and we are cutting corners. jba. :)
			}
			PathfindCell	*cell = getCell(layer, i, j);
			if (cell) {
				if (cell->getType() != PathfindCell::CELL_CLEAR) {
					if (cell->getType() == PathfindCell::CELL_OBSTACLE) {
						if (cell->isObstacleFence()) {
							if (!crusher) {
								clear = false;
							}
						} else {
							clear = false;
						}
					} else {
						clear = false;
					}
				}
				if (cell->getFlags() == PathfindCell::UNIT_PRESENT_FIXED && pathDiameter>=2) {
					Object *obj = TheGameLogic->findObjectByID(cell->getPosUnit());
					if (obj) {
						if (crusher) {
							if (obj->getCrushableLevel()>1) {
								clear = false;
							}
						} else {
							if (obj->getCrushableLevel()>0) {
								clear = false;
							}
						}
					}
				}
			} else {
				return false; // off the map.
			}
			if (!clear) break;
		}
	}
	if (clear) {
		if (radius==0) return 1;
		return 2*radius;
	}
	if (pathDiameter < 2) return 0;
	return clearCellForDiameter(crusher, cellX, cellY, layer, pathDiameter-2);
}

/**
 * Work backwards from goal cell to construct final path.
 */
Path *Pathfinder::buildGroundPath(Bool isCrusher, const Coord3D *fromPos, PathfindCell *goalCell, Bool center, Int pathDiameter )
{
	DEBUG_ASSERTCRASH( goalCell, ("Pathfinder::buildActualPath: goalCell == nullptr") );

	Path *path = newInstance(Path);

	prependCells(path, fromPos, goalCell, center);

	// cleanup the path by checking line of sight
	path->optimizeGroundPath( isCrusher, pathDiameter );


#if defined(RTS_DEBUG)
	if (TheGlobalData->m_debugAI==AI_DEBUG_GROUND_PATHS)
	{
		extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);
 		RGBColor color;
		color.blue = 0;
		color.red = color.green = 1;
		Coord3D pos;
		PathNode *node = path->getFirstNode();
		for( ; node; node = node->getNext() )
		{

			// create objects to show path - they decay

			pos = *node->getPosition();
			color.red = color.green = 1;
			if (node->getLayer() != LAYER_GROUND) {
				color.red = 0;
			}
			addIcon(&pos, PATHFIND_CELL_SIZE_F*.25f, 200, color);
		}

		// show optimized path
		for( node = path->getFirstNode(); node; node = node->getNextOptimized() )
		{
			pos = *node->getPosition();
			addIcon(&pos, PATHFIND_CELL_SIZE_F*.8f, 200, color);
		}
		setDebugPath(path);
	}
#endif
	return path;
}

/**
 * Work backwards from goal cell to construct final path.
 */
Path *Pathfinder::buildHierarchicalPath( const Coord3D *fromPos, PathfindCell *goalCell )
{
	DEBUG_ASSERTCRASH( goalCell, ("Pathfinder::buildHierarchicalPath: goalCell == nullptr") );

	Path *path = newInstance(Path);

	prependCells(path, fromPos, goalCell, true);

#if !(RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING)
	// Expand the hierarchical path around the starting point. jba [8/24/2003]
	// This allows the unit to get around friendly units that may be near it.
	Coord3D pos = *path->getFirstNode()->getPosition();
	Coord3D minPos = pos;
	minPos.x -= PathfindZoneManager::ZONE_BLOCK_SIZE*PATHFIND_CELL_SIZE_F;
	minPos.y -= PathfindZoneManager::ZONE_BLOCK_SIZE*PATHFIND_CELL_SIZE_F;
	Coord3D maxPos = pos;
	maxPos.x += PathfindZoneManager::ZONE_BLOCK_SIZE*PATHFIND_CELL_SIZE_F;
	maxPos.y += PathfindZoneManager::ZONE_BLOCK_SIZE*PATHFIND_CELL_SIZE_F;
	ICoord2D cellNdxMin, cellNdxMax;
	worldToCell(&minPos, &cellNdxMin);
	worldToCell(&maxPos, &cellNdxMax);
	Int i, j;
	for (i=cellNdxMin.x; i<=cellNdxMax.x; i++) {
		for (j=cellNdxMin.y; j<=cellNdxMax.y; j++) {
			m_zoneManager.setPassable(i, j, true);
		}
	}
#endif

#if defined(RTS_DEBUG)
	if (TheGlobalData->m_debugAI==AI_DEBUG_PATHS)
	{
		extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);
 		RGBColor color;
		color.blue = 0;
		color.red = color.green = 1;
		Coord3D pos;
		Int i;
		for (i=0; i<3; i++)
		for( PathNode *node = path->getFirstNode(); node; node = node->getNext() )
		{

			// create objects to show path - they decay

			pos = *node->getPosition();
			color.red = 1;
			color.green = 0.4f;
			if (node->getLayer() != LAYER_GROUND) {
				color.red = 0;
			}
			addIcon(&pos, PATHFIND_CELL_SIZE_F, 200, color);
		}
		setDebugPath(path);
	}
#endif
	return path;
}


struct MADStruct
{
	Pathfinder					*thePathfinder;
	Object							*obj;
	ObjectID						ignoreID;
};

/*static*/ Int Pathfinder::moveAlliesDestinationCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData)
{
	MADStruct* d = (MADStruct*)userData;
	if (to) {
		if (to->getPosUnit()==INVALID_ID) {
			return 0;
		}
		if (to->getPosUnit()==d->obj->getID()) {
			return 0;	// It's us.
		}
		if (to->getPosUnit()==d->ignoreID) {
			return 0;	 // It's the one we are ignoring.
		}
		Object *otherObj = TheGameLogic->findObjectByID(to->getPosUnit());
		if (otherObj==nullptr) return 0;
		if (d->obj->getRelationship(otherObj)!=ALLIES) {
			return 0;  // Only move allies.
		}
		if (otherObj && otherObj->getAI() && !otherObj->getAI()->isMoving()) {
#if !(RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING)
			//Kris: Patch 1.01 November 3, 2003
			//Black Lotus exploit fix -- moving while hacking.
			if( otherObj->testStatus( OBJECT_STATUS_IS_USING_ABILITY ) || otherObj->getAI()->isBusy() )
			{
				return 0; // Packing or unpacking objects for example
			}
#endif
			//DEBUG_LOG(("Moving ally"));
			otherObj->getAI()->aiMoveAwayFromUnit(d->obj, CMD_FROM_AI);
		}
	}

	return 0;	// keep going
}

void Pathfinder::moveAlliesAwayFromDestination(Object *obj,const Coord3D& destination)
{
	MADStruct info;
	info.obj = obj;
	info.ignoreID = obj->getAI()->getIgnoredObstacleID();
	info.thePathfinder = this;
	PathfindLayerEnum layer = obj->getLayer();
	if (layer==LAYER_GROUND) {
		layer = TheTerrainLogic->getLayerForDestination(&destination);
	}
	iterateCellsAlongLine(*obj->getPosition(), destination, layer, moveAlliesDestinationCallback, &info);

}


struct GroundCellsStruct
{
	Pathfinder					*thePathfinder;
	Bool								centerInCell;
	Int									pathDiameter;
	PathfindCell				*goalCell;
	Bool								crusher;
};

/*static*/ Int Pathfinder::groundCellsCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData)
{
	GroundCellsStruct* d = (GroundCellsStruct*)userData;
	if (from && to) {
			if (to->hasInfo()) {
				if (to->getOpen() || to->getClosed())
				{
					// already on one of the lists
					return 1; // abort.
				}
			}
			// See how wide the cell is.
			Int clearDiameter = d->thePathfinder->clearCellForDiameter(d->crusher, to_x, to_y, to->getLayer(), d->pathDiameter);
			if (clearDiameter != d->pathDiameter) {
				return 1;
			}
			ICoord2D newCellCoord;
			newCellCoord.x = to_x;
			newCellCoord.y = to_y;
			if (!to->allocateInfo(newCellCoord)) {
				// Out of cells for pathing...
 				return 1;
			}

			UnsignedInt newCostSoFar = from->getCostSoFar() + 0.5f*COST_ORTHOGONAL;
			to->setBlockedByAlly(false);

			Int costRemaining = 0;
			costRemaining = to->costToGoal( d->goalCell );
			to->setCostSoFar(newCostSoFar);
			// keep track of path we're building - point back to cell we moved here from
			to->setParentCell(from) ;
			to->setTotalCost(to->getCostSoFar() + costRemaining) ;

			// insert to in open list such that open list is sorted, smallest total path cost first
			to->putOnSortedOpenList( d->thePathfinder->m_openList );
	}

	return 0;	// keep going
}

/**
 * Find a short, valid path between given locations.
 * Uses A* algorithm.
 */
Path *Pathfinder::findGroundPath( const Coord3D *from,
													 const Coord3D *rawTo, Int pathDiameter, Bool crusher)
{
	//CRCDEBUG_LOG(("Pathfinder::findGroundPath()"));
#ifdef DEBUG_LOGGING
	Int startTimeMS = ::GetTickCount();
#endif
#ifdef INTENSE_DEBUG
	DEBUG_LOG(("Find ground path..."));
#endif
	Bool centerInCell = false;

	m_zoneManager.clearPassableFlags();
	Bool isHuman = true;

	Path *hPat = internal_findHierarchicalPath(isHuman, LOCOMOTORSURFACE_GROUND, from, rawTo, false, false);
	if (hPat) {
		deleteInstance(hPat);
	}	else {
		m_zoneManager.setAllPassable();
	}

	if (rawTo->x == 0.0f && rawTo->y == 0.0f) {
		DEBUG_LOG(("Attempting pathfind to 0,0, generally a bug."));
		return nullptr;
	}
	DEBUG_ASSERTCRASH(m_openList.empty() && m_closedList.empty(), ("Dangling lists."));
	if (m_isMapReady == false) {
		return nullptr;
	}

	Coord3D adjustTo = *rawTo;
	Coord3D *to = &adjustTo;
	Coord3D clipFrom = *from;
	clip(&clipFrom, &adjustTo);

	m_isTunneling = false;

	PathfindLayerEnum destinationLayer = TheTerrainLogic->getLayerForDestination(to);

	ICoord2D cell;
	worldToCell( to, &cell );

	if (pathDiameter!=clearCellForDiameter(crusher, cell.x, cell.y, destinationLayer, pathDiameter)) {
		Int offset=1;
		ICoord2D newCell;
		const Int MAX_OFFSET = 8;
		while (offset<MAX_OFFSET) {
			newCell = cell;
			cell.x += offset;
			if (clearCellForDiameter(crusher, cell.x, cell.y, destinationLayer, pathDiameter)==pathDiameter) break;
			cell.y += offset;
			if (clearCellForDiameter(crusher, cell.x, cell.y, destinationLayer, pathDiameter)==pathDiameter) break;
			cell.x -= offset;
			if (clearCellForDiameter(crusher, cell.x, cell.y, destinationLayer, pathDiameter)==pathDiameter) break;
			cell.x -= offset;
			if (clearCellForDiameter(crusher, cell.x, cell.y, destinationLayer, pathDiameter)==pathDiameter) break;
			cell.y -= offset;
			if (clearCellForDiameter(crusher, cell.x, cell.y, destinationLayer, pathDiameter)==pathDiameter) break;
			cell.y -= offset;
			if (clearCellForDiameter(crusher, cell.x, cell.y, destinationLayer, pathDiameter)==pathDiameter) break;
			cell.x += offset;
			if (clearCellForDiameter(crusher, cell.x, cell.y, destinationLayer, pathDiameter)==pathDiameter) break;
			cell.x += offset;
			if (clearCellForDiameter(crusher, cell.x, cell.y, destinationLayer, pathDiameter)==pathDiameter) break;
			offset++;
			cell = newCell;
		}
		if (offset >= MAX_OFFSET) {
			return nullptr;
		}
	}

	// determine goal cell
	PathfindCell *goalCell = getCell( destinationLayer, cell.x, cell.y );
	if (goalCell == nullptr) {
		return nullptr;
	}
	if (!goalCell->allocateInfo(cell)) {
		return nullptr;
	}

	// determine start cell
	ICoord2D startCellNdx;
	PathfindLayerEnum layer = TheTerrainLogic->getLayerForDestination(from);
	PathfindCell *parentCell = getClippedCell( layer,&clipFrom );
	if (parentCell == nullptr) {
#if RETAIL_COMPATIBLE_PATHFINDING
		if (s_useFixedPathfinding)
#endif
		{
			goalCell->releaseInfo();
		}
		return nullptr;
	}
	if (parentCell!=goalCell) {
		worldToCell(&clipFrom, &startCellNdx);
		if (!parentCell->allocateInfo(startCellNdx)) {
			goalCell->releaseInfo();
			return nullptr;
		}
	}


	Int zone1, zone2;
	// m_isCrusher = false;
	zone1 = m_zoneManager.getEffectiveZone(LOCOMOTORSURFACE_GROUND, false, parentCell->getZone());
	zone2 =  m_zoneManager.getEffectiveZone(LOCOMOTORSURFACE_GROUND, false, goalCell->getZone());

	//DEBUG_LOG(("Zones %d to %d", zone1, zone2));

	if ( zone1 != zone2) {
		goalCell->releaseInfo();
		parentCell->releaseInfo();
		return nullptr;
	}
	parentCell->startPathfind(goalCell);

	// initialize "open" list to contain start cell
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		m_openList.reset(parentCell);
	}
	else
#endif
	{
		m_openList.reset();
		parentCell->putOnSortedOpenList(m_openList);
	}

	// "closed" list is initially empty
	m_closedList.reset();

	// TheSuperHackers @fix helmutbuhler This was originally uninitialized and in the loop below.
#if RETAIL_COMPATIBLE_CRC
	UnsignedInt newCostSoFar = 0;
#endif

	//
	// Continue search until "open" list is empty, or
	// until goal is found.
	//
	Int cellCount = 0;
	while( !m_openList.empty() )
	{
		// take head cell off of open list - it has lowest estimated total path cost
		parentCell = m_openList.getHead();
		parentCell->removeFromOpenList(m_openList);

		if (parentCell == goalCell)
		{
			// success - found a path to the goal
#ifdef INTENSE_DEBUG
	DEBUG_LOG((" time %d msec %d cells", (::GetTickCount()-startTimeMS), cellCount));
	DEBUG_LOG((" SUCCESS"));
#endif
#if defined(RTS_DEBUG)
			Bool show = TheGlobalData->m_debugAI==AI_DEBUG_GROUND_PATHS;
			if (show)
				debugShowSearch(true);
#endif
			m_isTunneling = false;
			// construct and return path
			Path *path =  buildGroundPath(crusher, from, goalCell, centerInCell, pathDiameter );
#if RETAIL_COMPATIBLE_PATHFINDING
			if (!s_useFixedPathfinding)
			{
				parentCell->releaseInfo();
				cleanOpenAndClosedLists();
			}
			else
#endif
			{
				cleanOpenAndClosedLists();
				parentCell->releaseInfo();
			}
			return path;
		}

		// put parent cell onto closed list - its evaluation is finished
		parentCell->putOnClosedList( m_closedList );

		// Check to see if we can change layers in this cell.
		checkChangeLayers(parentCell);

		GroundCellsStruct info;
		info.thePathfinder = this;
		info.centerInCell = centerInCell;
		info.pathDiameter = pathDiameter;
		info.goalCell = goalCell;
		info.crusher = crusher;
		ICoord2D start, end;
		start.x = parentCell->getXIndex();
		start.y = parentCell->getYIndex();
		end.x = goalCell->getXIndex();
		end.y = goalCell->getYIndex();
		iterateCellsAlongLine(start, end, parentCell->getLayer(), groundCellsCallback, &info);

		// expand search to neighboring orthogonal cells
		static ICoord2D delta[] =
		{
			{ 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 },
			{ 1, 1 }, { -1, 1 }, { -1, -1 }, { 1, -1 }
		};
		const Int numNeighbors = 8;
		const Int firstDiagonal = 4;
		ICoord2D newCellCoord;
		PathfindCell *newCell;
		const Int adjacent[5] = {0, 1, 2, 3, 0};
		Bool neighborFlags[8] = { 0 };

		// TheSuperHackers @fix Mauller 23/05/2025 Fixes uninitialized variable.
#if RETAIL_COMPATIBLE_CRC
		// newCostSoFar defined in outer block.
#else
		UnsignedInt newCostSoFar = 0;
#endif

		for( int i=0; i<numNeighbors; i++ )
		{
			neighborFlags[i] = false;
			// determine neighbor cell to try
			newCellCoord.x = parentCell->getXIndex() + delta[i].x;
			newCellCoord.y = parentCell->getYIndex() + delta[i].y;

			// get the neighboring cell
			newCell = getCell(parentCell->getLayer(), newCellCoord.x, newCellCoord.y );

			// check if cell is on the map
			if (newCell == nullptr)
				continue;

			if ((newCell->getLayer()==LAYER_GROUND) && !m_zoneManager.isPassable(newCellCoord.x, newCellCoord.y)) {
				// check if we are within 3.
				Bool passable = false;
				if (m_zoneManager.clipIsPassable(newCellCoord.x+3, newCellCoord.y+3)) passable = true;
				if (m_zoneManager.clipIsPassable(newCellCoord.x-3, newCellCoord.y+3)) passable = true;
				if (m_zoneManager.clipIsPassable(newCellCoord.x+3, newCellCoord.y-3)) passable = true;
				if (m_zoneManager.clipIsPassable(newCellCoord.x-3, newCellCoord.y-3)) passable = true;
				if (!passable) continue;
			}

			// check if this neighbor cell is already on the open (waiting to be tried)
			// or closed (already tried) lists
			Bool onList = false;
			if (newCell->hasInfo()) {
				if (newCell->getOpen() || newCell->getClosed())
				{
					// already on one of the lists
					onList = true;
				}
			}
			Int clearDiameter = 0;
			if (newCell!=goalCell) {

				if (i>=firstDiagonal) {
					// make sure one of the adjacent sides is open.
					if (!neighborFlags[adjacent[i-4]] && !neighborFlags[adjacent[i-3]]) {
						continue;
					}
				}

				// See how wide the cell is.
				clearDiameter = clearCellForDiameter(crusher, newCellCoord.x, newCellCoord.y, newCell->getLayer(), pathDiameter);
				if (newCell->getType() != PathfindCell::CELL_CLEAR) {
					continue;
				}
				if (newCell->getPinched()) {
					continue;
				}
				neighborFlags[i] = true;

				if (!newCell->allocateInfo(newCellCoord)) {
					// Out of cells for pathing...
 					continue;
				}
				cellCount++;

#if RETAIL_COMPATIBLE_CRC
				// TheSuperHackers @fix helmutbuhler 11/06/2025 The indentation was wrong on retail here.
				newCostSoFar = newCell->costSoFar( parentCell );
				if (clearDiameter<pathDiameter) {
					int delta = pathDiameter-clearDiameter;
					newCostSoFar += 0.6f*(delta*COST_ORTHOGONAL);
				}
				newCell->setBlockedByAlly(false);
			}
#else
			}
			newCostSoFar = newCell->costSoFar( parentCell );
			if (clearDiameter<pathDiameter) {
				int delta = pathDiameter-clearDiameter;
				newCostSoFar += 0.6f*(delta*COST_ORTHOGONAL);
			}
			newCell->setBlockedByAlly(false);
#endif
			Int costRemaining = 0;
			costRemaining = newCell->costToGoal( goalCell );

			// check if this neighbor cell is already on the open (waiting to be tried)
			// or closed (already tried) lists
			if (onList)
			{
				// already on one of the lists - if existing costSoFar is less,
				// the new cell is on a longer path, so skip it
				if (newCell->getCostSoFar() <= newCostSoFar)
					continue;
			}
			newCell->setCostSoFar(newCostSoFar);
			// keep track of path we're building - point back to cell we moved here from
			newCell->setParentCell(parentCell) ;
			newCell->setTotalCost(newCell->getCostSoFar() + costRemaining) ;

			// if newCell was on closed list, remove it from the list
			if (newCell->getClosed())
				newCell->removeFromClosedList( m_closedList );

			// if the newCell was already on the open list, remove it so it can be re-inserted in order
			if (newCell->getOpen())
				newCell->removeFromOpenList( m_openList );

			// insert newCell in open list such that open list is sorted, smallest total path cost first
			newCell->putOnSortedOpenList( m_openList );
		}
	}
	// failure - goal cannot be reached
#ifdef INTENSE_DEBUG
	DEBUG_LOG((" FAILURE"));
#endif
#if defined(RTS_DEBUG)
	if (TheGlobalData->m_debugAI)
	{
		extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);
 		RGBColor color;
		color.blue = 0;
		color.red = color.green = 1;
		addIcon(nullptr, 0, 0, color);
		debugShowSearch(false);
		Coord3D pos;
		pos = *from;
		pos.z = TheTerrainLogic->getGroundHeight( pos.x, pos.y ) + 0.5f;
		addIcon(&pos, 3*PATHFIND_CELL_SIZE_F, 600, color);
		pos = *to;
		pos.z = TheTerrainLogic->getGroundHeight( pos.x, pos.y ) + 0.5f;
		addIcon(&pos, 3*PATHFIND_CELL_SIZE_F, 600, color);
		Real dx, dy;
		dx = from->x - to->x;
		dy = from->y - to->y;

		Int count = sqrt(dx*dx+dy*dy)/(PATHFIND_CELL_SIZE_F/2);
		if (count<2) count = 2;
		Int i;
		color.green = 0;
		for (i=1; i<count; i++) {
			pos.x = from->x + (to->x-from->x)*i/count;
			pos.y = from->y + (to->y-from->y)*i/count;
			pos.z = TheTerrainLogic->getGroundHeight( pos.x, pos.y ) + 0.5f;
			addIcon(&pos, PATHFIND_CELL_SIZE_F/2, 60, color);

		}
	}
#endif

	DEBUG_LOG(("%d FindGroundPath failed from (%f,%f) to (%f,%f) --", TheGameLogic->getFrame(), from->x, from->y, to->x, to->y));
	DEBUG_LOG(("time %f", (::GetTickCount()-startTimeMS)/1000.0f));

#ifdef DUMP_PERF_STATS
	TheGameLogic->incrementOverallFailedPathfinds();
#endif
	m_isTunneling = false;
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding)
	{
		goalCell->releaseInfo();
		cleanOpenAndClosedLists();
	}
	else
#endif
	{
		cleanOpenAndClosedLists();
		parentCell->releaseInfo();
		goalCell->releaseInfo();
	}
	return nullptr;
}

/**
 * Find a short, valid path between given locations.
 * Uses A* algorithm.
 */
void Pathfinder::processHierarchicalCell( const ICoord2D &scanCell, const ICoord2D &delta, PathfindCell *parentCell,
																				 PathfindCell *goalCell, zoneStorageType parentZone,
																				 zoneStorageType *examinedZones, Int &numExZones,
																				 Bool crusher, Int &cellCount)
{
	if (scanCell.x<m_extent.lo.x || scanCell.x>m_extent.hi.x ||
		scanCell.y<m_extent.lo.y || scanCell.y>m_extent.hi.y) {
		return;
	}
#if !(RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING)
	if (parentZone == PathfindZoneManager::UNINITIALIZED_ZONE) {
		return;
	}
#endif
	if (parentZone == m_zoneManager.getBlockZone(LOCOMOTORSURFACE_GROUND,
		crusher, scanCell.x, scanCell.y, m_map)) {
		PathfindCell *newCell = getCell(LAYER_GROUND, scanCell.x, scanCell.y);
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
		if (newCell->hasInfo() && (newCell->getOpen() || newCell->getClosed())) return; // already looked at this one.
#else
		if( !newCell->hasInfo() )
		{
 			return;
		}

		if( newCell->getOpen() || newCell->getClosed() )
			return; // already looked at this one.
#endif

		ICoord2D adjacentCell = scanCell;
		//DEBUG_ASSERTCRASH(parentZone==newCell->getZone(), ("Different zones?"));
		if (parentZone!=newCell->getZone()) return;
		adjacentCell.x += delta.x;
		adjacentCell.y += delta.y;
		if (adjacentCell.x<m_extent.lo.x || adjacentCell.x>m_extent.hi.x ||
			adjacentCell.y<m_extent.lo.y || adjacentCell.y>m_extent.hi.y) {
			return;
		}
		PathfindCell *adjNewCell = getCell(LAYER_GROUND, adjacentCell.x, adjacentCell.y);
		if (adjNewCell->hasInfo() && (adjNewCell->getOpen() || adjNewCell->getClosed())) return; // already looked at this one.
		zoneStorageType parentGlobalZone = m_zoneManager.getEffectiveZone(LOCOMOTORSURFACE_GROUND, crusher, parentZone);

		/// @todo - somehow out of bounds or bogus newZone.
		zoneStorageType newZone = m_zoneManager.getBlockZone(LOCOMOTORSURFACE_GROUND,
							crusher, adjacentCell.x, adjacentCell.y, m_map);
		zoneStorageType newGlobalZone = m_zoneManager.getEffectiveZone(LOCOMOTORSURFACE_GROUND, crusher, newZone);
		if (newGlobalZone != parentGlobalZone) {
			return; // can't step over. jba.
		}
		Int j;
		Bool found=false;
		for (j=0; j<numExZones; j++) {
			if (examinedZones[j] == newZone) {
				found = true;
				break;
			}
		}
		if (found) {
			return;
		}

		const Bool newCellNeedsInfo = !newCell->hasInfo();
		if (!newCell->allocateInfo(scanCell)) {
			// Pool exhaustion is a bounded-search miss, not a reason to
			// dereference the absent record or leave a partial list entry.
			return;
		}
		if (!adjNewCell->allocateInfo(adjacentCell)) {
			if (newCellNeedsInfo)
				newCell->releaseInfo();
			return;
		}
#if RETAIL_COMPATIBLE_PATHFINDING
		if (!s_useFixedPathfinding)
		{
			if (!newCell->getClosed() && !newCell->getOpen()) {
				newCell->putOnClosedList(m_closedList);
			}
		}
		else
#endif
		{
			if (newCell->hasInfo() && !newCell->getClosed() && !newCell->getOpen()) {
				newCell->putOnClosedList(m_closedList);
			}
		}

		if( adjNewCell->hasInfo() )
		{

			cellCount++;
			Int curCost = adjNewCell->costToHierGoal(parentCell);
			Int remCost = adjNewCell->costToHierGoal(goalCell);
			if (adjNewCell->getPinched() || newCell->getPinched()) {
				curCost += 2*COST_ORTHOGONAL;
			}	else {
				examinedZones[numExZones] = newZone;
				numExZones++;
			}

			adjNewCell->setCostSoFar(parentCell->getCostSoFar() + curCost);
			adjNewCell->setTotalCost(adjNewCell->getCostSoFar()+remCost);
			adjNewCell->setParentCellHierarchical(parentCell);
			// insert newCell in open list such that open list is sorted, smallest total path cost first
			adjNewCell->putOnSortedOpenList( m_openList );
		}

	}
}


/**
 * Find a short, valid path between given locations.
 * Uses A* algorithm.
 */
Path *Pathfinder::findHierarchicalPath( Bool isHuman, const LocomotorSet& locomotorSet, const Coord3D *from,
													 const Coord3D *to, Bool crusher)
{
	return internal_findHierarchicalPath(isHuman, locomotorSet.getValidSurfaces(), from, to, crusher, FALSE);
}


/**
 * Find a short, valid path between given locations.
 * Uses A* algorithm.
 */
Path *Pathfinder::findClosestHierarchicalPath( Bool isHuman, const LocomotorSet& locomotorSet, const Coord3D *from,
													 const Coord3D *to, Bool crusher)
{
	return internal_findHierarchicalPath(isHuman, locomotorSet.getValidSurfaces(), from, to, crusher, TRUE);
}



/**
 * Find a short, valid path between given locations.
 * Uses A* algorithm.
 */
Path *Pathfinder::internal_findHierarchicalPath( Bool isHuman, const LocomotorSurfaceTypeMask locomotorSurface, const Coord3D *from,
													 const Coord3D *rawTo, Bool crusher, Bool closestOK)
{
	//CRCDEBUG_LOG(("Pathfinder::findGroundPath()"));
#ifdef DEBUG_LOGGING
	Int startTimeMS = ::GetTickCount();
#endif

	if (rawTo->x == 0.0f && rawTo->y == 0.0f) {
		DEBUG_LOG(("Attempting pathfind to 0,0, generally a bug."));
		return nullptr;
	}
	DEBUG_ASSERTCRASH(m_openList.empty() && m_closedList.empty(), ("Dangling lists."));
	if (m_isMapReady == false) {
		return nullptr;
	}

	Coord3D adjustTo = *rawTo;
	Coord3D *to = &adjustTo;
	Coord3D clipFrom = *from;
	clip(&clipFrom, &adjustTo);

	m_isTunneling = false;

	PathfindLayerEnum destinationLayer = TheTerrainLogic->getLayerForDestination(to);

	ICoord2D cell;
	worldToCell( to, &cell );

	// determine goal cell
	PathfindCell *goalCell = getCell( destinationLayer, cell.x, cell.y );
	if (!goalCell) {
		return nullptr;
	}

	if (!goalCell->allocateInfo(cell)) {
		return nullptr;
	}

	// determine start cell
	ICoord2D startCellNdx;
	PathfindLayerEnum layer = TheTerrainLogic->getLayerForDestination(from);
	PathfindCell *parentCell = getClippedCell( layer,&clipFrom );
	if (!parentCell) {
		goalCell->releaseInfo();
		return nullptr;
	}

	if (parentCell!=goalCell) {
		worldToCell(&clipFrom, &startCellNdx);
		if (!parentCell->allocateInfo(startCellNdx)) {
			goalCell->releaseInfo();
			return nullptr;
		}
	}

	Int zone1, zone2;
	// m_isCrusher = false;
	zone1 = m_zoneManager.getEffectiveZone(locomotorSurface, false, parentCell->getZone());
	zone2 =  m_zoneManager.getEffectiveZone(locomotorSurface, false, goalCell->getZone());

	if ( zone1 != zone2) {
		goalCell->releaseInfo();
		parentCell->releaseInfo();
		return nullptr;
	}

	parentCell->startPathfind(goalCell);

	// "closed" list is initially empty
	m_closedList.reset();

	Int cellCount = 0;

	zoneStorageType goalBlockZone;
	ICoord2D goalBlockNdx;
	if (goalCell->getLayer()==LAYER_GROUND) {
		goalBlockZone = m_zoneManager.getBlockZone(locomotorSurface,
			crusher, goalCell->getXIndex(), goalCell->getYIndex(), m_map);

		goalBlockNdx.x = goalCell->getXIndex()/PathfindZoneManager::ZONE_BLOCK_SIZE;
		goalBlockNdx.y = goalCell->getYIndex()/PathfindZoneManager::ZONE_BLOCK_SIZE;
	}	else {
		goalBlockZone = goalCell->getZone();
		goalBlockNdx.x = -1;
		goalBlockNdx.y = -1;
	}

	// initialize "open" list to contain start cell
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		m_openList.reset(parentCell);
	}
	else
#endif
	{
		m_openList.reset();
		parentCell->putOnSortedOpenList(m_openList);
	}

	if (parentCell->getLayer()!=LAYER_GROUND) {
		PathfindLayerEnum layer = parentCell->getLayer();
		// We're starting on a bridge, so link to land at the bridge end points.
		ICoord2D ndx;
		ICoord2D toNdx;
		m_layers[layer].getStartCellIndex(&ndx);
		m_layers[layer].getEndCellIndex(&toNdx);
 		PathfindCell *cell = getCell(LAYER_GROUND, toNdx.x, toNdx.y);
		PathfindCell *startCell = getCell(LAYER_GROUND, ndx.x, ndx.y);
		if (cell && startCell) {
			// Close parent cell;
			parentCell->removeFromOpenList(m_openList);
			parentCell->putOnClosedList(m_closedList);
			if (!startCell->allocateInfo(ndx)) {
				// TheSuperHackers @info We need to forcefully cleanup dangling pathfinding cells if this failure condition is hit in retail
				// Retail clients will crash beyond this point, but we attempt to recover by performing a full cleanup then enabling the fixed pathfinding codepath
#if RETAIL_COMPATIBLE_PATHFINDING
				if (!s_useFixedPathfinding) {
					s_useFixedPathfinding = true;
					forceCleanCells();
				}
				else
#endif
				{
					cleanOpenAndClosedLists();
					goalCell->releaseInfo();
				}
				return nullptr;
			}
			startCell->setParentCellHierarchical(parentCell);
			cellCount++;
			Int curCost = startCell->costToHierGoal(parentCell);
			Int remCost = startCell->costToHierGoal(goalCell);
			startCell->setCostSoFar(curCost);
			startCell->setTotalCost(remCost);
			startCell->setParentCellHierarchical(parentCell);
			// insert newCell in open list such that open list is sorted, smallest total path cost first
			startCell->putOnSortedOpenList( m_openList );

			cellCount++;
			if(!cell->allocateInfo(toNdx)) {
				// TheSuperHackers @info We need to forcefully cleanup dangling pathfinding cells if this failure condition is hit in retail
				// Retail clients will crash beyond this point, but we attempt to recover by performing a full cleanup then enabling the fixed pathfinding codepath
#if RETAIL_COMPATIBLE_PATHFINDING
				if (!s_useFixedPathfinding) {
					s_useFixedPathfinding = true;
					forceCleanCells();
				}
				else
#endif
				{
					cleanOpenAndClosedLists();
					goalCell->releaseInfo();
				}
				return nullptr;
			}
			curCost = cell->costToHierGoal(parentCell);
			remCost = cell->costToHierGoal(goalCell);
			cell->setCostSoFar(curCost);
			cell->setTotalCost(remCost);
			cell->setParentCellHierarchical(parentCell);
			// insert newCell in open list such that open list is sorted, smallest total path cost first
			cell->putOnSortedOpenList( m_openList );
		}
	}

	PathfindCell *closestCell = nullptr;
	Real closestDistSqr = sqr(HUGE_DIST);

	//
	// Continue search until "open" list is empty, or
	// until goal is found.
	//
	while( !m_openList.empty() )
	{
		// take head cell off of open list - it has lowest estimated total path cost
		parentCell = m_openList.getHead();
		parentCell->removeFromOpenList(m_openList);

		zoneStorageType parentZone;
		if (parentCell->getLayer()==LAYER_GROUND) {
			parentZone = m_zoneManager.getBlockZone(locomotorSurface,
				crusher, parentCell->getXIndex(), parentCell->getYIndex(), m_map);
		}	else {
			parentZone = parentCell->getZone();
		}

		Bool reachedGoal = false;

		Int blockX = parentCell->getXIndex()/PathfindZoneManager::ZONE_BLOCK_SIZE;
		Int blockY = parentCell->getYIndex()/PathfindZoneManager::ZONE_BLOCK_SIZE;
		if (parentZone == goalBlockZone) {
			if (goalBlockNdx.x == -1 || (blockX==goalBlockNdx.x && blockY == goalBlockNdx.y)) {
				reachedGoal = true;
			} else {
				DEBUG_LOG(("Hmm, got match before correct cell."));
			}
		}

		ICoord2D zoneBlockExtent;
		m_zoneManager.getExtent(zoneBlockExtent);

		if (!reachedGoal && m_zoneManager.interactsWithBridge(parentCell->getXIndex(), parentCell->getYIndex())) {
			Int i;
			for (i=0; i<=LAYER_LAST; i++) {
				if (m_layers[i].isUnused() || m_layers[i].isDestroyed()) {
					continue;
				}
				ICoord2D ndx;
				ICoord2D toNdx;
				m_layers[i].getStartCellIndex(&ndx);
				m_layers[i].getEndCellIndex(&toNdx);
				if (ndx.x/PathfindZoneManager::ZONE_BLOCK_SIZE != blockX ||
						ndx.y/PathfindZoneManager::ZONE_BLOCK_SIZE != blockY) {
					m_layers[i].getStartCellIndex(&toNdx);
					m_layers[i].getEndCellIndex(&ndx);
				}
				if (ndx.x<0 || ndx.y<0) continue;
				if (toNdx.x<0 || toNdx.y<0) continue;
				if (ndx.x/PathfindZoneManager::ZONE_BLOCK_SIZE == blockX &&
						ndx.y/PathfindZoneManager::ZONE_BLOCK_SIZE == blockY) {
					// Bridge connects to this block.
					Int bridgeZone = m_zoneManager.getBlockZone(locomotorSurface, crusher, ndx.x, ndx.y, m_map);
					if (bridgeZone != parentZone) {
						continue;
					}
					// We have a winner.
					if (m_layers[i].getZone() == goalBlockZone) {
						reachedGoal = true;
						break;
					}
 					PathfindCell *cell = getCell(LAYER_GROUND, toNdx.x, toNdx.y);
					if (!cell)
						continue;

					if (cell->hasInfo() && (cell->getClosed() || cell->getOpen()))
						continue;

					PathfindCell *startCell = getCell(LAYER_GROUND, ndx.x, ndx.y);
					if (!startCell)
						continue;

					if (startCell != parentCell) {
						if(!startCell->allocateInfo(ndx)) {
							// TheSuperHackers @info We need to forcefully cleanup dangling pathfinding cells if this failure condition is hit in retail
							// Retail clients will crash beyond this point, but we attempt to recover by performing a full cleanup then enabling the fixed pathfinding codepath
#if RETAIL_COMPATIBLE_PATHFINDING
							if (!s_useFixedPathfinding) {
								s_useFixedPathfinding = true;
								forceCleanCells();
							}
							else
#endif
							{
								cleanOpenAndClosedLists();
								goalCell->releaseInfo();
							}
							return nullptr;
						}
						startCell->setParentCellHierarchical(parentCell);
						if (!startCell->getClosed() && !startCell->getOpen()) {
							startCell->putOnClosedList(m_closedList);
						}
					}
					if(!cell->allocateInfo(toNdx)) {
						// TheSuperHackers @info We need to forcefully cleanup dangling pathfinding cells if this failure condition is hit in retail
						// Retail clients will crash beyond this point, but we attempt to recover by performing a full cleanup then enabling the fixed pathfinding codepath
#if RETAIL_COMPATIBLE_PATHFINDING
						if (!s_useFixedPathfinding) {
							s_useFixedPathfinding = true;
							forceCleanCells();
						}
						else
#endif
						{
							cleanOpenAndClosedLists();
							goalCell->releaseInfo();
						}
						return nullptr;
					}
					cell->setParentCellHierarchical(startCell);

					cellCount++;
					Int curCost = cell->costToHierGoal(startCell);
					Int remCost = cell->costToHierGoal(goalCell);

					cell->setCostSoFar(startCell->getCostSoFar() + curCost);
					cell->setTotalCost(cell->getCostSoFar()+remCost);
					cell->setParentCellHierarchical(startCell);
					// insert newCell in open list such that open list is sorted, smallest total path cost first
					cell->putOnSortedOpenList( m_openList );

				}
			}
		}

		if (reachedGoal)
		{
			if (parentCell != goalCell) {
				goalCell->setParentCellHierarchical(parentCell);
			}
			// success - found a path to the goal

			m_isTunneling = false;
			// construct and return path
			Path *path =  buildHierarchicalPath( from, goalCell );
#if defined(RTS_DEBUG)
			Bool show = TheGlobalData->m_debugAI==AI_DEBUG_PATHS;
			show |= (TheGlobalData->m_debugAI==AI_DEBUG_GROUND_PATHS);
			if (show)	{
				debugShowSearch(true);
			}
#endif
#if RETAIL_COMPATIBLE_PATHFINDING
			if (!s_useFixedPathfinding)
			{
				if (goalCell->hasInfo() && !goalCell->getClosed() && !goalCell->getOpen()) {
					goalCell->releaseInfo();
				}
				parentCell->releaseInfo();
				cleanOpenAndClosedLists();
			}
			else
#endif
			{
				cleanOpenAndClosedLists();
				parentCell->releaseInfo();
				goalCell->releaseInfo();
			}
			return path;
		}

#if defined(RTS_DEBUG)
#if 0
		Bool show = TheGlobalData->m_debugAI==AI_DEBUG_PATHS;
		show |= (TheGlobalData->m_debugAI==AI_DEBUG_GROUND_PATHS);
		if (show)	{
			extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);
 			RGBColor color;
			color.blue = 1;
			color.red = 1;
			color.green = 0;
			Coord3D pos;
			pos.x = ((blockX+0.5f)*PathfindZoneManager::ZONE_BLOCK_SIZE)*PATHFIND_CELL_SIZE_F ;
			pos.y = ((blockY+0.5f)*PathfindZoneManager::ZONE_BLOCK_SIZE)*PATHFIND_CELL_SIZE_F ;
			pos.z = TheTerrainLogic->getGroundHeight( pos.x, pos.y ) + 0.5f;
			addIcon(&pos, 5*PATHFIND_CELL_SIZE_F, 300, color);
		}
#endif
#endif
		Real dx = IABS(goalCell->getXIndex()-parentCell->getXIndex());
		Real dy = IABS(goalCell->getYIndex()-parentCell->getYIndex());
		Real distSqr = dx*dx+dy*dy;
		if (distSqr < closestDistSqr) {
			closestCell = parentCell;
			closestDistSqr = distSqr;
		}

		// put parent cell onto closed list - its evaluation is finished
		parentCell->putOnClosedList( m_closedList );

		Int i;
		zoneStorageType examinedZones[PathfindZoneManager::ZONE_BLOCK_SIZE];
		Int numExZones = 0;
		// Left side.
		if (blockX>0) {
			for (i=1; i<=PathfindZoneManager::ZONE_BLOCK_SIZE; i++) {
			ICoord2D scanCell;
				scanCell.x = blockX*PathfindZoneManager::ZONE_BLOCK_SIZE;
				scanCell.y = (blockY*PathfindZoneManager::ZONE_BLOCK_SIZE);
				scanCell.y += PathfindZoneManager::ZONE_BLOCK_SIZE/2;
				Int offset = i>>1;
				if (i&1) offset = -offset;
				scanCell.y += offset;
				ICoord2D delta;
				delta.x = -1; // left side moves -1.
				delta.y = 0;

				PathfindCell *cell = getCell(LAYER_GROUND, scanCell.x, scanCell.y);
				if (!cell)
					continue;

				if ( cell->hasInfo() && (cell->getClosed() || cell->getOpen()) ) {
					if (parentZone == m_zoneManager.getBlockZone(locomotorSurface, crusher, scanCell.x, scanCell.y, m_map))
						break;
				}

				if (isHuman && checkCellOutsideExtents(scanCell))
					continue;

				processHierarchicalCell(scanCell, delta, parentCell,
					goalCell, parentZone, examinedZones, numExZones, crusher, cellCount);
			}
		}
		// Right side.
		if (blockX<zoneBlockExtent.x-1) {
			numExZones = 0;
			for (i=1; i<=PathfindZoneManager::ZONE_BLOCK_SIZE; i++) {
			ICoord2D scanCell;
				scanCell.x = blockX*PathfindZoneManager::ZONE_BLOCK_SIZE;
				scanCell.x += PathfindZoneManager::ZONE_BLOCK_SIZE-1;
				scanCell.y = (blockY*PathfindZoneManager::ZONE_BLOCK_SIZE);
				scanCell.y += PathfindZoneManager::ZONE_BLOCK_SIZE/2;
				Int offset = i>>1;
				if (i&1) offset = -offset;
				scanCell.y += offset;
				ICoord2D delta;
				delta.x = 1; // right side moves +1.
				delta.y = 0;

				PathfindCell *cell = getCell(LAYER_GROUND, scanCell.x, scanCell.y);
				if (!cell)
					continue;

				if ( cell->hasInfo() && (cell->getClosed() || cell->getOpen()) ) {
					if (parentZone == m_zoneManager.getBlockZone(locomotorSurface, crusher, scanCell.x, scanCell.y, m_map))
						break;
				}

				if (isHuman && checkCellOutsideExtents(scanCell))
					continue;

				processHierarchicalCell(scanCell, delta, parentCell,
					goalCell, parentZone, examinedZones, numExZones, crusher, cellCount);
			}
		}
		// Top side.
		if (blockY>0) {
			numExZones = 0;
			for (i=1; i<=PathfindZoneManager::ZONE_BLOCK_SIZE; i++) {
			ICoord2D scanCell;
				scanCell.y = blockY*PathfindZoneManager::ZONE_BLOCK_SIZE;
				scanCell.x = (blockX*PathfindZoneManager::ZONE_BLOCK_SIZE);
				scanCell.x += PathfindZoneManager::ZONE_BLOCK_SIZE/2;
				Int offset = i>>1;
				if (i&1) offset = -offset;
				scanCell.x += offset;
				ICoord2D delta;
				delta.x = 0;
				delta.y = -1;	// Top side moves -1.

				PathfindCell *cell = getCell(LAYER_GROUND, scanCell.x, scanCell.y);
				if (!cell)
					continue;

				if ( cell->hasInfo() && (cell->getClosed() || cell->getOpen()) ) {
					if (parentZone == m_zoneManager.getBlockZone(locomotorSurface, crusher, scanCell.x, scanCell.y, m_map))
						break;
				}

				if (isHuman && checkCellOutsideExtents(scanCell))
					continue;

				processHierarchicalCell(scanCell, delta, parentCell,
					goalCell, parentZone, examinedZones, numExZones, crusher, cellCount);
			}
		}
		// Bottom side.
		if (blockY<zoneBlockExtent.y-1) {
			numExZones = 0;
			for (i=1; i<=PathfindZoneManager::ZONE_BLOCK_SIZE; i++) {
			ICoord2D scanCell;
				scanCell.y = blockY*PathfindZoneManager::ZONE_BLOCK_SIZE;
				scanCell.y += PathfindZoneManager::ZONE_BLOCK_SIZE-1;
				scanCell.x = (blockX*PathfindZoneManager::ZONE_BLOCK_SIZE);
				scanCell.x += PathfindZoneManager::ZONE_BLOCK_SIZE/2;
				Int offset = i>>1;
				if (i&1) offset = -offset;
				scanCell.x += offset;
				ICoord2D delta;
				delta.x = 0;
				delta.y = 1; // Top side moves +1.

				PathfindCell *cell = getCell(LAYER_GROUND, scanCell.x, scanCell.y);
				if (!cell)
					continue;

				if ( cell->hasInfo() && (cell->getClosed() || cell->getOpen()) ) {
					if (parentZone == m_zoneManager.getBlockZone(locomotorSurface, crusher, scanCell.x, scanCell.y, m_map))
						break;
				}

				if (isHuman && checkCellOutsideExtents(scanCell))
					continue;

				processHierarchicalCell(scanCell, delta, parentCell,
					goalCell, parentZone, examinedZones, numExZones, crusher, cellCount);
			}
		}
	}

	if (closestOK && closestCell) {
		m_isTunneling = false;
		// construct and return path
		Path *path =  buildHierarchicalPath( from, closestCell );

#if RETAIL_COMPATIBLE_PATHFINDING
		if (!s_useFixedPathfinding)
		{
			if (goalCell->hasInfo() && !goalCell->getClosed() && !goalCell->getOpen()) {
				goalCell->releaseInfo();
			}
			cleanOpenAndClosedLists();
		}
		else
#endif
		{
			cleanOpenAndClosedLists();
			parentCell->releaseInfo();
			goalCell->releaseInfo();
		}
		return path;
	}

	// failure - goal cannot be reached
#if defined(RTS_DEBUG)
	if (TheGlobalData->m_debugAI)
	{
		extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);
 		RGBColor color;
		color.blue = 0;
		color.red = color.green = 1;
		addIcon(nullptr, 0, 0, color);
		debugShowSearch(false);
		Coord3D pos;
		pos = *from;
		pos.z = TheTerrainLogic->getGroundHeight( pos.x, pos.y ) + 0.5f;
		addIcon(&pos, 3*PATHFIND_CELL_SIZE_F, 600, color);
		pos = *to;
		pos.z = TheTerrainLogic->getGroundHeight( pos.x, pos.y ) + 0.5f;
		addIcon(&pos, 3*PATHFIND_CELL_SIZE_F, 600, color);
		Real dx, dy;
		dx = from->x - to->x;
		dy = from->y - to->y;

		Int count = sqrt(dx*dx+dy*dy)/(PATHFIND_CELL_SIZE_F/2);
		if (count<2) count = 2;
		Int i;
		color.green = 0;
		for (i=1; i<count; i++) {
			pos.x = from->x + (to->x-from->x)*i/count;
			pos.y = from->y + (to->y-from->y)*i/count;
			pos.z = TheTerrainLogic->getGroundHeight( pos.x, pos.y ) + 0.5f;
			addIcon(&pos, PATHFIND_CELL_SIZE_F/2, 60, color);

		}
	}
#endif

	DEBUG_LOG(("%d FindHierarchicalPath failed from (%f,%f) to (%f,%f) --", TheGameLogic->getFrame(), from->x, from->y, to->x, to->y));
	DEBUG_LOG(("time %f", (::GetTickCount()-startTimeMS)/1000.0f));

#ifdef DUMP_PERF_STATS
	TheGameLogic->incrementOverallFailedPathfinds();
#endif
	m_isTunneling = false;
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding)
	{
		goalCell->releaseInfo();
		cleanOpenAndClosedLists();
	}
	else
#endif
	{
		cleanOpenAndClosedLists();
		parentCell->releaseInfo();
		goalCell->releaseInfo();
	}

	return nullptr;
}


/**
 * Does any broken bridge join from and to?
 * True means that if bridge BridgeID is repaired, there is a land path from to to..
 */
Bool Pathfinder::findBrokenBridge(const LocomotorSet& locoSet,
																	const Coord3D *from, const Coord3D *to, ObjectID *bridgeID)
{
	// See if terrain or building is blocking the destination.
	PathfindLayerEnum destinationLayer = TheTerrainLogic->getLayerForDestination(to);
	PathfindLayerEnum fromLayer = TheTerrainLogic->getLayerForDestination(from);

	Int zone1, zone2;
	*bridgeID = INVALID_ID;

	PathfindCell *parentCell = getClippedCell(fromLayer, from);
	PathfindCell *goalCell = getClippedCell(destinationLayer, to);
	zone1 = m_zoneManager.getEffectiveZone(locoSet.getValidSurfaces(), false, parentCell->getZone());
	zone2 =  m_zoneManager.getEffectiveZone(locoSet.getValidSurfaces(), false, goalCell->getZone());
	zone1 = m_zoneManager.getEffectiveTerrainZone(zone1);
	zone2 = m_zoneManager.getEffectiveTerrainZone(zone2);
	zone1 = m_zoneManager.getEffectiveZone(locoSet.getValidSurfaces(), false, zone1);
	zone2 =  m_zoneManager.getEffectiveZone(locoSet.getValidSurfaces(), false, zone2);

	// If the terrain is connected using this locomotor set, we can path somehow.
	if (zone1 == zone2) {
		// There is not terrain blocking the from & to.
		return false;
	}

	// Check broken bridges.
	Int i;
	for (i=0; i<=LAYER_LAST; i++) {
		if (m_layers[i].isDestroyed()) {
			if (m_layers[i].connectsZones(&m_zoneManager, locoSet, zone1, zone2)) {
				*bridgeID = m_layers[i].getBridgeID();
				return true;
			}
		}
	}
	return false;
}

/**
 * Does any path exist from 'from' to 'to' given the locomotor set
 * This is the quick check, only looks at whether the terrain is possible or
 * impossible to path over.  Doesn't take other units into account.
 * False means it is impossible to path.
 * True means it is possible given the terrain, but there may be units in the way.
 */
Bool Pathfinder::clientSafeQuickDoesPathExist( const LocomotorSet& locomotorSet,
																const Coord3D *from,
																const Coord3D *to )
{
	// See if terrain or building is blocking the destination.
	PathfindLayerEnum destinationLayer = TheTerrainLogic->getLayerForDestination(to);
	if (!validMovementPosition(false, destinationLayer, locomotorSet, to)) {
		return false;
	}
	PathfindLayerEnum fromLayer = TheTerrainLogic->getLayerForDestination(from);
	Int zone1, zone2;

	PathfindCell *parentCell = getClippedCell(fromLayer, from);
	PathfindCell *goalCell = getClippedCell(destinationLayer, to);
	if (goalCell->getType()==PathfindCell::CELL_CLIFF) {
		return false; // No goals on cliffs.
	}
	Bool doingTerrainZone = false;
	zone1 = m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), false, parentCell->getZone());

	if (parentCell->getType() == PathfindCell::CELL_OBSTACLE) {
		doingTerrainZone = true;
#if !(RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING)
		if (zone1 == PathfindZoneManager::UNINITIALIZED_ZONE) {
			// We are in a building that just got placed, and zones haven't been updated yet. [8/8/2003]
			// It is better to return a false positive than a false negative. jba.
			return true;
		}
#endif
	}
	zone2 =  m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), false, goalCell->getZone());
	if (goalCell->getType() == PathfindCell::CELL_OBSTACLE) {
		doingTerrainZone = true;
	}
	if (doingTerrainZone) {
		zone1 = parentCell->getZone();
		zone1 = m_zoneManager.getEffectiveTerrainZone(zone1);
		zone1 = m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), false, zone1);
		zone1 = m_zoneManager.getEffectiveTerrainZone(zone1);
		zone2 = goalCell->getZone();
		zone2 = m_zoneManager.getEffectiveTerrainZone(zone2);
		zone2 = m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), false, zone2);
		zone2 = m_zoneManager.getEffectiveTerrainZone(zone2);
	}
	// If the terrain is connected using this locomotor set, we can path somehow.
	if (zone1 == zone2) {
		// There is not terrain blocking the from & to.
		return true;
	}
	return FALSE;  // no path exists

}

/**
 * Does any path exist from 'from' to 'to' given the locomotor set
 * This is the quick check, only looks at whether the terrain is possible or
 * impossible to path over.  Doesn't take other units into account.
 * False means it is impossible to path.
 * True means it is possible given the terrain, but there may be units in the way.
 */
Bool Pathfinder::clientSafeQuickDoesPathExistForUI( const LocomotorSet& locomotorSet,
																const Coord3D *from,
																const Coord3D *to )
{
	// See if terrain or building is blocking the destination.
	PathfindLayerEnum destinationLayer = TheTerrainLogic->getLayerForDestination(to);
	PathfindLayerEnum fromLayer = TheTerrainLogic->getLayerForDestination(from);
	Int zone1, zone2;

	PathfindCell *parentCell = getClippedCell(fromLayer, from);
	PathfindCell *goalCell = getClippedCell(destinationLayer, to);
	if (goalCell->getType()==PathfindCell::CELL_CLIFF) {
		return false; // No goals on cliffs.
	}

	zone1 = m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), false, parentCell->getZone());
	zone2 =  m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), false, goalCell->getZone());

	if (zone1 == PathfindZoneManager::UNINITIALIZED_ZONE ||
			zone2 == PathfindZoneManager::UNINITIALIZED_ZONE) {
		// We are in a building that just got placed, and zones haven't been updated yet. [8/8/2003]
		// It is better to return a false positive than a false negative. jba.
		return true;
	}
	/* Do the effective terrain zone.  This feedback is for the ui, so we won't take structures into account,
		because if they are visible it will be obvious, and if they are stealthed they should be invisible to the
		pathing as well. jba. */
	zone1 = parentCell->getZone();
	zone1 = m_zoneManager.getEffectiveTerrainZone(zone1);
	zone1 = m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), false, zone1);
	zone1 = m_zoneManager.getEffectiveTerrainZone(zone1);
	zone2 = goalCell->getZone();
	zone2 = m_zoneManager.getEffectiveTerrainZone(zone2);
	zone2 = m_zoneManager.getEffectiveZone(locomotorSet.getValidSurfaces(), false, zone2);
	zone2 = m_zoneManager.getEffectiveTerrainZone(zone2);

	if (zone1 == PathfindZoneManager::UNINITIALIZED_ZONE) {
		// We are in a building that just got placed, and zones haven't been updated yet. [8/8/2003]
		// It is better to return a false positive than a false negative. jba.
		return true;
	}
	// If the terrain is connected using this locomotor set, we can path somehow.
	if (zone1 == zone2) {
		// There is not terrain blocking the from & to.
		return true;
	}
	return FALSE;  // no path exists

}

/**
 * Does any path exist from 'from' to 'to' given the locomotor set
 * This is the careful check, looks at whether the terrain, buindings and units are possible or
 * impossible to path over.  Takes other units into account.
 * False means it is impossible to path.
 * True means it is possible to path.
 */
Bool Pathfinder::slowDoesPathExist( Object *obj,
																const Coord3D *from,
																const Coord3D *to,
																ObjectID ignoreObject)
{
	AIUpdateInterface *ai = obj->getAI();
	if (ai==nullptr) {
		return false;
	}
	const LocomotorSet &locoSet = ai->getLocomotorSet();
	m_ignoreObstacleID = ignoreObject;
	Path *path = findPath(obj, locoSet, from, to, FALSE);
	m_ignoreObstacleID = INVALID_ID;
	Bool found = (path!=nullptr);

	deleteInstance(path);
	path = nullptr;

	return found;
}

void Pathfinder::clip( Coord3D *from, Coord3D *to )
{
	ICoord2D fromCell, toCell;
	ICoord2D clipFromCell, clipToCell;
	fromCell.x = REAL_TO_INT_FLOOR(from->x/PATHFIND_CELL_SIZE);
	fromCell.y = REAL_TO_INT_FLOOR(from->y/PATHFIND_CELL_SIZE);
	toCell.x = REAL_TO_INT_FLOOR(to->x/PATHFIND_CELL_SIZE);
	toCell.y = REAL_TO_INT_FLOOR(to->y/PATHFIND_CELL_SIZE);
	if (ClipLine2D(&fromCell, &toCell, &clipFromCell, &clipToCell,&m_extent)) {
		if (fromCell.x!=clipFromCell.x || fromCell.y != clipFromCell.y) {
			from->x = clipFromCell.x*PATHFIND_CELL_SIZE_F + 0.05f;
			from->y = clipFromCell.y*PATHFIND_CELL_SIZE_F + 0.05f;
		}
		if (toCell.x!=clipToCell.x || toCell.y != clipToCell.y) {
			to->x = clipToCell.x*PATHFIND_CELL_SIZE_F + 0.05f;
			to->y = clipToCell.y*PATHFIND_CELL_SIZE_F + 0.05f;
		}
	}

}

struct TightenPathStruct
{
	Object *obj;
	const LocomotorSet *locomotorSet;
	PathfindLayerEnum layer;
	Int		radius;
	Bool	center;
	Bool	foundNewDest;
	Coord3D orgDestPos;
	Coord3D newDestPos;
};


/*static*/ Int Pathfinder::tightenPathCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData)
{
	TightenPathStruct* d = (TightenPathStruct*)userData;
	if (from == nullptr || to==nullptr) return 0; // failure
	if (d->layer != to->getLayer()) {
		return 0; // failure
	}

#if RETAIL_COMPATIBLE_CRC
	// TheSuperHackers @bugfix Caball009 27/02/2026 This was originally uninitialized.
	// The uninitialized values that retail uses here are usually close to zero as long as foundNewDest == false, otherwise it uses the new values of newDestPos.
	// newDestPos is zero initialized by the caller, so there is no need to check foundNewDest here.
	Coord3D pos = d->newDestPos;
#else
	Coord3D pos = d->orgDestPos;
#endif

	if (!TheAI->pathfinder()->checkForAdjust(d->obj, *d->locomotorSet, true, to_x, to_y, to->getLayer(), d->radius, d->center, &pos, nullptr))
	{
		return 0; // failure
	}
	d->foundNewDest = true;
	d->newDestPos = pos;

	return 0; // success but continue
}

/* Returns the cost, which is in the same units as coord3d distance. */
void Pathfinder::tightenPath(Object *obj, const LocomotorSet& locomotorSet, Coord3D *from,
		const Coord3D *to)
{
	TightenPathStruct info;

	getRadiusAndCenter(obj, info.radius, info.center);
	info.layer = TheTerrainLogic->getLayerForDestination(from);
	info.obj = obj;
	info.locomotorSet = &locomotorSet;
	info.foundNewDest = false;
	info.orgDestPos = *to;
#if RETAIL_COMPATIBLE_CRC
	info.newDestPos.zero();
#endif
	iterateCellsAlongLine(*from, *to, info.layer, tightenPathCallback, &info);
	if (info.foundNewDest) {
		*from = info.newDestPos;
	}
}


/* Returns the cost, which is in the same units as coord3d distance. */
Int Pathfinder::checkPathCost(Object *obj, const LocomotorSet& locomotorSet, const Coord3D *from,
		const Coord3D *rawTo)
{
	//CRCDEBUG_LOG(("Pathfinder::checkPathCost()"));
	if (m_isMapReady == false) return 0;
	enum {MAX_COST = 0x7fff0000};
	if (!obj) return MAX_COST;

	Int cellCount = 0;

	Coord3D adjustTo = *rawTo;
	Coord3D *to = &adjustTo;
	DEBUG_ASSERTCRASH(m_openList.empty() && m_closedList.empty(), ("Dangling lists."));
	// create unique "mark" values for open and closed cells for this pathfind invocation

	Bool isCrusher = obj ? obj->getCrusherLevel() > 0 : false;

	PathfindLayerEnum goalLayer = TheTerrainLogic->getLayerForDestination(to);
	// determine goal cell
	PathfindCell *goalCell = getClippedCell( goalLayer,  to );
	if (goalCell == nullptr)
		return MAX_COST;


	Bool center;
	Int radius;
	getRadiusAndCenter(obj, radius, center);

	// determine start cell
	ICoord2D startCellNdx;
	worldToCell(from, &startCellNdx);
	PathfindLayerEnum fromLayer = TheTerrainLogic->getLayerForDestination(from);
	PathfindCell *parentCell = getCell( fromLayer, from );
	if (parentCell == nullptr)
		return MAX_COST;
	ICoord2D pos2d;
	worldToCell(to, &pos2d);
	if (!goalCell->allocateInfo(pos2d)) {
		return MAX_COST;
	}

	if (parentCell!=goalCell) {
		if (!parentCell->allocateInfo(startCellNdx)) {
			goalCell->releaseInfo();
			return MAX_COST;
		}
	}

	if (validMovementPosition( isCrusher, locomotorSet.getValidSurfaces(), parentCell ) == false) {
		parentCell->releaseInfo();
		goalCell->releaseInfo();
		return MAX_COST;
	}

	parentCell->startPathfind(goalCell);

	// initialize "open" list to contain start cell
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		m_openList.reset(parentCell);
	}
	else
#endif
	{
		m_openList.reset();
		parentCell->putOnSortedOpenList(m_openList);
	}

	// "closed" list is initially empty
	m_closedList.reset();

	//
	// Continue search until "open" list is empty, or
	// until goal is found.
	//
	while( !m_openList.empty() )
	{
		// take head cell off of open list - it has lowest estimated total path cost
		parentCell = m_openList.getHead();
		parentCell->removeFromOpenList(m_openList);

		// put parent cell onto closed list - its evaluation is finished - Retail compatible behaviour
#if RETAIL_COMPATIBLE_PATHFINDING
		if (!s_useFixedPathfinding) {
			parentCell->putOnClosedList( m_closedList );
		}
#endif

		if (parentCell==goalCell) {
			Int cost = parentCell->getTotalCost();
			m_isTunneling = false;
			cleanOpenAndClosedLists();
#if RETAIL_COMPATIBLE_PATHFINDING
			if (s_useFixedPathfinding)
#endif
			{
				parentCell->releaseInfo();
			}
			return cost;
		}

		// put parent cell onto closed list - its evaluation is finished - Fixed behaviour
#if RETAIL_COMPATIBLE_PATHFINDING
		if (s_useFixedPathfinding)
#endif
		{
			parentCell->putOnClosedList( m_closedList );
		}

		if (cellCount > MAX_CELL_COUNT) {
			continue;
		}
		// Check to see if we can change layers in this cell.
		checkChangeLayers(parentCell);

		// expand search to neighboring orthogonal cells
		static ICoord2D delta[] =
		{
			{ 1, 0 }, { 0, 1 }, { -1, 0 }, { 0, -1 },
			{ 1, 1 }, { -1, 1 }, { -1, -1 }, { 1, -1 }
		};
		const Int numNeighbors = 8;
		const Int firstDiagonal = 4;
		ICoord2D newCellCoord;
		PathfindCell *newCell;
		const Int adjacent[5] = {0, 1, 2, 3, 0};
		Bool neighborFlags[8] = { 0 };

		UnsignedInt newCostSoFar = 0;

		for( int i=0; i<numNeighbors; i++ )
		{
			neighborFlags[i] = false;
			// determine neighbor cell to try
			newCellCoord.x = parentCell->getXIndex() + delta[i].x;
			newCellCoord.y = parentCell->getYIndex() + delta[i].y;

			// get the neighboring cell
			newCell = getCell(parentCell->getLayer(), newCellCoord.x, newCellCoord.y );

			// check if cell is on the map
			if (newCell == nullptr)
				continue;

			// check if this neighbor cell is already on the open (waiting to be tried)
			// or closed (already tried) lists
			Bool onList = false;
			if (newCell->hasInfo()) {
				if (newCell->getOpen() || newCell->getClosed())
				{
					// already on one of the lists
					onList = true;
				}
			}
			if (i>=firstDiagonal) {
				// make sure one of the adjacent sides is open.
				if (!neighborFlags[adjacent[i-4]] && !neighborFlags[adjacent[i-3]]) {
					continue;
				}
			}

			if (!validMovementPosition( isCrusher, locomotorSet.getValidSurfaces(), newCell, parentCell )) {
				continue;
			}

			neighborFlags[i] = true;

			if (!newCell->allocateInfo(newCellCoord)) {
				// Out of cells for pathing...
#if RETAIL_COMPATIBLE_PATHFINDING
				if (s_useFixedPathfinding)
#endif
				{
					cleanOpenAndClosedLists();
					parentCell->releaseInfo();
					goalCell->releaseInfo();
				}
 				return cellCount;
			}
			cellCount++;

			newCostSoFar = newCell->costSoFar( parentCell );
			newCell->setBlockedByAlly(false);

			// check if this neighbor cell is already on the open (waiting to be tried)
			// or closed (already tried) lists
			if (onList)
			{
				// already on one of the lists - if existing costSoFar is less,
				// the new cell is on a longer path, so skip it
				if (newCell->getCostSoFar() <= newCostSoFar)
					continue;
			}

			// keep track of path we're building - point back to cell we moved here from
			newCell->setParentCell(parentCell) ;

			// store cost of this path
			newCell->setCostSoFar(newCostSoFar);

			Int costRemaining = 0;
			if (goalCell) {
				costRemaining = newCell->costToGoal( goalCell );
			}

			newCell->setTotalCost(newCell->getCostSoFar() + costRemaining) ;

			// if newCell was on closed list, remove it from the list
			if (newCell->getClosed())
				newCell->removeFromClosedList( m_closedList );

			// if the newCell was already on the open list, remove it so it can be re-inserted in order
			if (newCell->getOpen())
				newCell->removeFromOpenList( m_openList );

#if RETAIL_COMPATIBLE_PATHFINDING
			// TheSuperHacker @info This is here to catch a retail pathfinding crash point and to recover from it
			// A cell has gotten onto the open list without pathfinding info due to a danling m_open pointer on the previous listed cell so we need to force a cleanup
			if (!s_useFixedPathfinding && m_openList.getHead() && !m_openList.getHead()->hasInfo()) {
				s_useFixedPathfinding = true;
				forceCleanCells();
				return MAX_COST;
			}
#endif

			// insert newCell in open list such that open list is sorted, smallest total path cost first
			newCell->putOnSortedOpenList( m_openList );
		}
	}

	m_isTunneling = false;
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		if (goalCell->hasInfo() && !goalCell->getClosed() && !goalCell->getOpen()) {
			goalCell->releaseInfo();
		}
		cleanOpenAndClosedLists();
	}
	else
#endif
	{
		cleanOpenAndClosedLists();
		parentCell->releaseInfo();
		goalCell->releaseInfo();
	}
	return MAX_COST;
}


/**
 * Find a short, valid path between the FROM location and a location NEAR the to location.
 * Uses A* algorithm.
 */
Path *Pathfinder::findClosestPath( Object *obj, const LocomotorSet& locomotorSet, const Coord3D *from,
																	Coord3D *rawTo, Bool blocked, Real pathCostMultiplier, Bool moveAllies)
{
	//CRCDEBUG_LOG(("Pathfinder::findClosestPath()"));
#ifdef DEBUG_LOGGING
	Int startTimeMS = ::GetTickCount();
#endif
	Bool isHuman = true;
	if (obj && obj->getControllingPlayer() && (obj->getControllingPlayer()->getPlayerType()==PLAYER_COMPUTER)) {
		isHuman = false; // computer gets to cheat.
	}

	if (locomotorSet.getValidSurfaces() == 0) {
		DEBUG_CRASH(("Attempting to path immobile unit."));
		return nullptr;
	}

	if (m_isMapReady == false) return nullptr;

	m_isTunneling = false;

	if (!obj) return nullptr;

	Bool canPathThroughUnits = false;
	if (obj && obj->getAIUpdateInterface()) {
		canPathThroughUnits = obj->getAIUpdateInterface()->canPathThroughUnits();
	}
	Bool centerInCell;
	Int radius;
	getRadiusAndCenter(obj, radius, centerInCell);

	Coord3D adjustTo = *rawTo;
	Coord3D *to = &adjustTo;
	if (!centerInCell) {
		adjustTo.x += PATHFIND_CELL_SIZE_F/2;
		adjustTo.y += PATHFIND_CELL_SIZE_F/2;
	}
	DEBUG_ASSERTCRASH(m_openList.empty() && m_closedList.empty(), ("Dangling lists."));
	// create unique "mark" values for open and closed cells for this pathfind invocation

	Bool isCrusher = obj ? obj->getCrusherLevel() > 0 : false;


	Coord3D clipFrom = *from;
	clip(&clipFrom, &adjustTo);

	PathfindLayerEnum destinationLayer = TheTerrainLogic->getLayerForDestination(to);
	// determine goal cell
	PathfindCell *goalCell = getClippedCell( destinationLayer,  to );
	if (goalCell == nullptr)
		return nullptr;

	if (goalCell->getZone()==0 && destinationLayer==LAYER_WALL) {
		return nullptr;
	}

	Bool goalOnObstacle = false;
	if (m_ignoreObstacleID != INVALID_ID) {
		// Check for object on structure.
		// srj sez: check for obstacle on AIRFIELD... only want to do this for things
		// that are "parked" on the airfield, but not for things hovering over an obstacle
		// (eg, a chinook over a supply dock).
		Object *goalObj = TheGameLogic->findObjectByID(m_ignoreObstacleID);
		if (goalObj) {
			PathfindCell *ignoreCell = getClippedCell(goalObj->getLayer(), goalObj->getPosition());
			if ( (goalCell->getObstacleID()==ignoreCell->getObstacleID()) && (goalCell->getObstacleID() != INVALID_ID) ) {
				Object* newObstacle = TheGameLogic->findObjectByID(goalCell->getObstacleID());
				if (newObstacle != nullptr && newObstacle->isKindOf(KINDOF_FS_AIRFIELD))
				{
					m_ignoreObstacleID = goalCell->getObstacleID();
					goalOnObstacle = true;
				}
				else
				{
					if (m_ignoreObstacleID == goalCell->getObstacleID()) {
						goalOnObstacle = true;
					}
				}
			}
		}
	}

	// determine start cell
	ICoord2D startCellNdx;
	worldToCell(from, &startCellNdx);
 	PathfindCell *parentCell = getClippedCell( obj->getLayer(), &clipFrom );
	if (parentCell == nullptr)
		return nullptr;

	if (validMovementPosition( isCrusher, locomotorSet.getValidSurfaces(), parentCell ) == false) {
		m_isTunneling = true; // We can't move from our current location.  So relax the constraints.
	}
	TCheckMovementInfo info;
	info.cell = startCellNdx;
	info.layer = obj->getLayer();
	info.centerInCell = centerInCell;
	info.radius = radius;
	info.considerTransient = blocked;
	info.acceptableSurfaces = locomotorSet.getValidSurfaces();
	if (!checkForMovement(obj, info) || info.enemyFixed) {
		m_isTunneling = true; // We can't move from our current location.  So relax the constraints.
	}

	Bool gotHierarchicalPath = false;
	if (m_isTunneling) {
		m_zoneManager.setAllPassable(); // can't optimize.
	}	else {
		m_zoneManager.clearPassableFlags();
		Path *hPat = findClosestHierarchicalPath(isHuman, locomotorSet, from, rawTo, false);
		if (hPat) {
			deleteInstance(hPat);
			gotHierarchicalPath = true;
		}	else {
			m_zoneManager.setAllPassable();
		}
	}
	const Bool startedStuck = m_isTunneling;

	ICoord2D pos2d;
	worldToCell(to, &pos2d);
	if (!goalCell->allocateInfo(pos2d)) {
		return nullptr;
	}
	if (parentCell!=goalCell) {
		worldToCell(&clipFrom, &pos2d);
		if (!parentCell->allocateInfo(pos2d)) {
#if RETAIL_COMPATIBLE_PATHFINDING
			if (s_useFixedPathfinding)
#endif
			{
				goalCell->releaseInfo();
			}
			return nullptr;
		}
	}
	parentCell->startPathfind(goalCell);

	PathfindCell *closesetCell = nullptr;
	Real closestDistanceSqr = FLT_MAX;
	Real closestDistScreenSqr = FLT_MAX;

	// initialize "open" list to contain start cell
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		m_openList.reset(parentCell);
	}
	else
#endif
	{
		m_openList.reset();
		parentCell->putOnSortedOpenList(m_openList);
	}

	// "closed" list is initially empty
	m_closedList.reset();
	Int count = 0;
	//
	// Continue search until "open" list is empty, or
	// until goal is found.
	//
	Bool foundGoal = false;
	PathfindGroundWindow neighbors;
	while( !m_openList.empty() )
	{
		Real dx;
		Real dy;
		Real distSqr;
		// take head cell off of open list - it has lowest estimated total path cost
		parentCell = m_openList.getHead();
		parentCell->removeFromOpenList(m_openList);

		if (parentCell == goalCell)
		{
			// success - found a path to the goal
			if (!goalOnObstacle) {
				// See if the goal is a valid destination.  If not, accept closest cell.
				if (closesetCell!=nullptr && !canPathThroughUnits && !checkDestination(obj, parentCell->getXIndex(), parentCell->getYIndex(), parentCell->getLayer(), radius, centerInCell)) {
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
					break;
#else
					foundGoal = true;
					// Continue processing the open list to find a possibly closer cell. jba. [8/25/2003]
					continue;
#endif
				}
			}

			Bool show = TheGlobalData->m_debugAI;
#ifdef INTENSE_DEBUG
			Int count = 0;
			PathfindCell *cur;
			for (cur = m_closedList.getHead(); cur; cur=cur->getNextOpen()) {
				count++;
			}
			if (count>1000) {
				show = true;
				DEBUG_LOG(("FCP - cells %d obj %s %x", count, obj->getTemplate()->getName().str(), obj));
#ifdef STATE_MACHINE_DEBUG
				if( obj->getAIUpdateInterface() )
				{
					DEBUG_LOG(("State %s",  obj->getAIUpdateInterface()->getCurrentStateName().str()));
				}
#endif
				TheScriptEngine->AppendDebugMessage("Big path FCP", false);
			}
#endif
			if (show)
				debugShowSearch(true);
			m_isTunneling = false;
			// construct and return path
			Path *path = buildActualPath( obj, locomotorSet.getValidSurfaces(), from, goalCell, centerInCell, blocked);
#if RETAIL_COMPATIBLE_PATHFINDING
			if (!s_useFixedPathfinding) {
				parentCell->releaseInfo();
				goalCell->releaseInfo();
				cleanOpenAndClosedLists();
			}
			else
#endif
			{
				cleanOpenAndClosedLists();
				parentCell->releaseInfo();
				goalCell->releaseInfo();
			}

			return path;
		}
		// put parent cell onto closed list - its evaluation is finished
		parentCell->putOnClosedList( m_closedList );
		if (!m_isTunneling && checkDestination(obj, parentCell->getXIndex(), parentCell->getYIndex(), parentCell->getLayer(), radius, centerInCell)) {
			if (!startedStuck || validMovementPosition( isCrusher, locomotorSet.getValidSurfaces(), parentCell )) {
				dx = IABS(goalCell->getXIndex()-parentCell->getXIndex());
				dy = IABS(goalCell->getYIndex()-parentCell->getYIndex());
				distSqr = dx*dx+dy*dy;
				if (distSqr<closestDistScreenSqr) {
					closestDistScreenSqr = distSqr;
				}
				distSqr += (parentCell->getCostSoFar()*(parentCell->getCostSoFar()*COST_TO_DISTANCE_FACTOR_SQR))*pathCostMultiplier;
				if (distSqr < closestDistanceSqr) {
					closesetCell = parentCell;
					closestDistanceSqr = distSqr;
				}
			}
		}

		dx = IABS(goalCell->getXIndex()-parentCell->getXIndex());
		dy = IABS(goalCell->getYIndex()-parentCell->getYIndex());
		distSqr = dx*dx+dy*dy;
		// If we are 2x farther than the closest location already found, don't continue.
		if (distSqr > closestDistScreenSqr*4) {
			Bool skip = false;
			if (!gotHierarchicalPath) {
				skip = true;
			}
			if (count>2000) {
				skip = true;
			}
			if (closestDistScreenSqr < 10*10*PATHFIND_CELL_SIZE_F) {
				skip = true;
			}
			if (skip) {
				continue;
			}
		}
		// If we haven't already found the goal cell, continue examining. [8/25/2003]
		if (!foundGoal) {
			// Check to see if we can change layers in this cell.
			checkChangeLayers(parentCell);
			count += examineNeighboringCells(parentCell, goalCell, locomotorSet, isHuman, centerInCell, radius,
				startCellNdx, obj, NO_ATTACK, FALSE, nullptr, &neighbors);
		}
	}

	if (closesetCell) {
		// success - found a path to near the goal

		Bool show = TheGlobalData->m_debugAI;

#ifdef INTENSE_DEBUG
		if (count>5000) {
			show = true;
			DEBUG_LOG(("FCP CC cells %d obj %s %x", count, obj->getTemplate()->getName().str(), obj));
#ifdef STATE_MACHINE_DEBUG
			if( obj->getAIUpdateInterface() )
			{
				DEBUG_LOG(("State %s",  obj->getAIUpdateInterface()->getCurrentStateName().str()));
			}
#endif

			DEBUG_LOG(("%d Pathfind(findClosestPath) chugged from (%f,%f) to (%f,%f) --", TheGameLogic->getFrame(), from->x, from->y, to->x, to->y));
			DEBUG_LOG(("Unit '%s', time %f", obj->getTemplate()->getName().str(), (::GetTickCount()-startTimeMS)/1000.0f));
#ifdef INTENSE_DEBUG
			TheScriptEngine->AppendDebugMessage("Big path FCP CC", false);
#endif
		}
#endif
		if (show)
			debugShowSearch(true);

		m_isTunneling = false;
		rawTo->x = closesetCell->getXIndex()*PATHFIND_CELL_SIZE_F + PATHFIND_CELL_SIZE_F/2.0f;
		rawTo->y = closesetCell->getYIndex()*PATHFIND_CELL_SIZE_F + PATHFIND_CELL_SIZE_F/2.0f;
		// construct and return path
		Path *path = buildActualPath( obj, locomotorSet.getValidSurfaces(), from, closesetCell, centerInCell, blocked );
#if RETAIL_COMPATIBLE_PATHFINDING
		if (!s_useFixedPathfinding) {
			goalCell->releaseInfo();
			cleanOpenAndClosedLists();
		}
		else
#endif
		{
			cleanOpenAndClosedLists();
			parentCell->releaseInfo();
			goalCell->releaseInfo();
		}
		return path;
	}

	// failure - goal cannot be reached
#ifdef DEBUG_LOGGING
	Bool valid;
	valid = validMovementPosition( isCrusher, obj->getLayer(), locomotorSet, to ) ;

	DEBUG_LOG(("Pathfind(findClosestPath) failed from (%f,%f) to (%f,%f), original valid %d --", TheGameLogic->getFrame(), from->x, from->y, to->x, to->y, valid));
	DEBUG_LOG(("Unit '%s', time %f", obj->getTemplate()->getName().str(), (::GetTickCount()-startTimeMS)/1000.0f));
#endif
#if defined(RTS_DEBUG)
	if (TheGlobalData->m_debugAI)
		debugShowSearch(false);
#endif
#ifdef DUMP_PERF_STATS
	TheGameLogic->incrementOverallFailedPathfinds();
#endif
	m_isTunneling = false;
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		goalCell->releaseInfo();
		cleanOpenAndClosedLists();
	}
	else
#endif
	{
		cleanOpenAndClosedLists();
		parentCell->releaseInfo();
		goalCell->releaseInfo();
	}
	return nullptr;
}


void Pathfinder::adjustCoordToCell(Int cellX, Int cellY, Bool centerInCell, Coord3D &pos, PathfindLayerEnum layer)
{
	if (centerInCell) {
		pos.x = ((Real)cellX + 0.5f) * PATHFIND_CELL_SIZE_F;
		pos.y = ((Real)cellY + 0.5f) * PATHFIND_CELL_SIZE_F;
	} else {
		pos.x = ((Real)cellX+0.05) * PATHFIND_CELL_SIZE_F;
		pos.y = ((Real)cellY+0.05) * PATHFIND_CELL_SIZE_F;
	}
	pos.z = TheTerrainLogic->getLayerHeight( pos.x, pos.y, layer );
}


/**
 * Work backwards from goal cell to construct final path.
 */
Path *Pathfinder::buildActualPath( const Object *obj, LocomotorSurfaceTypeMask acceptableSurfaces, const Coord3D *fromPos,
																	PathfindCell *goalCell, Bool center, Bool blocked )
{
	DEBUG_ASSERTCRASH( goalCell, ("Pathfinder::buildActualPath: goalCell == nullptr") );

	Path *path = newInstance(Path);

	if (goalCell->getPinched() && goalCell->getParentCell() && !goalCell->getParentCell()->getPinched()) {
		goalCell = goalCell->getParentCell();
	}

	prependCells(path, fromPos, goalCell, center);

	// cleanup the path by checking line of sight
	path->optimize(obj, acceptableSurfaces, blocked);

#if defined(RTS_DEBUG)
	if (TheGlobalData->m_debugAI==AI_DEBUG_PATHS)
	{
		extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);
 		RGBColor color;
		color.blue = 0;
		color.red = color.green = 1;
		Coord3D pos;
		PathNode *node = path->getFirstNode();
		for( ; node; node = node->getNext() )
		{

			// create objects to show path - they decay

			pos = *node->getPosition();
			color.red = color.green = 1;
			if (node->getLayer() != LAYER_GROUND) {
				color.red = 0;
			}
			addIcon(&pos, PATHFIND_CELL_SIZE_F*.25f, 200, color);
		}

		// show optimized path
		for( node = path->getFirstNode(); node; node = node->getNextOptimized() )
		{
			pos = *node->getPosition();
			addIcon(&pos, PATHFIND_CELL_SIZE_F*.8f, 200, color);
		}
		setDebugPath(path);
	}
#endif
	return path;
}

/**
 * Work backwards from goal cell to construct final path.
 */
void Pathfinder::prependCells( Path *path, const Coord3D *fromPos,
																	PathfindCell *goalCell, Bool center )
{
	// traverse path cells in REVERSE order, creating path in desired order
	// skip the LAST node, as that will be in the same cell as the unit itself - so use the unit's position
	Coord3D pos;
	PathfindCell *cell, *prevCell = nullptr;
	Bool goalCellNull = (goalCell->getParentCell()==nullptr);
	for( cell = goalCell; cell->getParentCell(); cell = cell->getParentCell() )
	{
		m_zoneManager.setPassable(cell->getXIndex(), cell->getYIndex(), true);
		adjustCoordToCell(cell->getXIndex(), cell->getYIndex(), center, pos, cell->getLayer());
		if (prevCell && cell->getXIndex()==prevCell->getXIndex() && cell->getYIndex()==prevCell->getYIndex()) {
			// transitioning layers.
			PathfindLayerEnum layer = cell->getLayer();
			if (layer==LAYER_GROUND) {
				layer = prevCell->getLayer();
			}
			DEBUG_ASSERTCRASH(layer!=LAYER_GROUND, ("Should have at 1 non-ground layer. jba"));
			path->getFirstNode()->setLayer(layer);
			continue;
		}

		Bool canOptimize = true;
		if (cell->getType() == PathfindCell::CELL_CLIFF) {
			if (prevCell && prevCell->getType() != PathfindCell::CELL_CLIFF) {
				if (path->getFirstNode()) {
					path->getFirstNode()->setCanOptimize(false);
				}
			}
		}	else {
			if (prevCell && prevCell->getType() == PathfindCell::CELL_CLIFF) {
				canOptimize = false;
			}
		}

		path->prependNode( &pos, cell->getLayer() );
		path->getFirstNode()->setCanOptimize(canOptimize);
		if (cell->isBlockedByAlly()) {
			path->setBlockedByAlly(true);
		}
		if (prevCell) {
			prevCell->clearParentCell();
		}
		prevCell = cell;
	}

#if RETAIL_COMPATIBLE_PATHFINDING
	// TheSuperHackers @info This pathway is here for retail compatibility, it is to catch when a starting cell has a dangling parent that contains no pathing information
	// Beyond this point a retail client will crash due to a null pointer access within cell->getXIndex()
	// To recover from this we set the cell to the previous cell, which should be the actual starting cell then set to use the fixed pathing and perform a forced cleanup
	if (!s_useFixedPathfinding) {
		if (!cell->hasInfo()) {
			cell = prevCell;

			m_zoneManager.setPassable(cell->getXIndex(), cell->getYIndex(), true);
			if (goalCellNull) {
				// Very short path.
				adjustCoordToCell(cell->getXIndex(), cell->getYIndex(), center, pos, cell->getLayer());
				path->prependNode( &pos, cell->getLayer() );
			}
			// put actual start position as first node on the path, so it begins right at the unit's feet
			if (fromPos->x != path->getFirstNode()->getPosition()->x || fromPos->y != path->getFirstNode()->getPosition()->y) {
				path->prependNode( fromPos, cell->getLayer() );
			}

			s_useFixedPathfinding = true;
			forceCleanCells();
			return;
		}
	}
#endif

	m_zoneManager.setPassable(cell->getXIndex(), cell->getYIndex(), true);
	if (goalCellNull) {
		// Very short path.
		adjustCoordToCell(cell->getXIndex(), cell->getYIndex(), center, pos, cell->getLayer());
		path->prependNode( &pos, cell->getLayer() );
	}
	// put actual start position as first node on the path, so it begins right at the unit's feet
	if (fromPos->x != path->getFirstNode()->getPosition()->x || fromPos->y != path->getFirstNode()->getPosition()->y) {
		path->prependNode( fromPos, cell->getLayer() );
	}

}

void Pathfinder::setDebugPath(Path *newDebugpath)
{
	if (TheGlobalData->m_debugAI)
	{
		// copy the path for debugging
		deleteInstance(debugPath);
		debugPath = newInstance(Path);

		for( PathNode *copyNode = newDebugpath->getFirstNode(); copyNode; copyNode = copyNode->getNextOptimized() )
			debugPath->appendNode( copyNode->getPosition(), copyNode->getLayer() );
	}

}

/**
 * Given two world-space points, call callback for each cell.
 * Uses Bresenham line algorithm from www.gamedev.net.
 */
Int Pathfinder::iterateCellsAlongLine( const Coord3D& startWorld, const Coord3D& endWorld,
																			PathfindLayerEnum layer, CellAlongLineProc proc, void* userData )
{
	ICoord2D start, end;
	worldToCell( &startWorld, &start );
	worldToCell( &endWorld, &end );
	return iterateCellsAlongLine(start, end, layer, proc, userData);
}
/**
 * Given two world-space points, call callback for each cell.
 * Uses Bresenham line algorithm from www.gamedev.net.
 */
Int Pathfinder::iterateCellsAlongLine( const ICoord2D &start, const ICoord2D &end,
																			PathfindLayerEnum layer, CellAlongLineProc proc, void* userData )
{
	return walkPathfindLine(this, start, end, layer, proc, userData);
}

template <class Visit>
static Int walkPathfindLine(Pathfinder *pathfinder, const ICoord2D &start, const ICoord2D &end,
	PathfindLayerEnum layer, Visit visit, void *userData)
{
	Int delta_x = abs(end.x - start.x);			// The difference between the x's
	Int delta_y = abs(end.y - start.y);			// The difference between the y's
	Int x = start.x;												// Start x off at the first pixel
	Int y = start.y;												// Start y off at the first pixel

	Int xinc1, xinc2;
	if (end.x >= start.x)								// The x-values are increasing
	{
		xinc1 = 1;
		xinc2 = 1;
	}
	else																// The x-values are decreasing
	{
		xinc1 = -1;
		xinc2 = -1;
	}

	Int yinc1, yinc2;
	if (end.y >= start.y)               // The y-values are increasing
	{
		yinc1 = 1;
		yinc2 = 1;
	}
	else																// The y-values are decreasing
	{
		yinc1 = -1;
		yinc2 = -1;
	}

	Bool checkY = true;
	Int den, num, numadd, numpixels;
	if (delta_x >= delta_y)							// There is at least one x-value for every y-value
	{
		xinc1 = 0;												// Don't change the x when numerator >= denominator
		yinc2 = 0;												// Don't change the y for every iteration
		den = delta_x;
		num = delta_x / 2;
		numadd = delta_y;
		numpixels = delta_x;							// There are more x-values than y-values
	}
	else																// There is at least one y-value for every x-value
	{
		checkY = false;
		xinc2 = 0;												// Don't change the x for every iteration
		yinc1 = 0;												// Don't change the y when numerator >= denominator
		den = delta_y;
		num = delta_y / 2;
		numadd = delta_x;
		numpixels = delta_y;							// There are more y-values than x-values
	}

	PathfindCell* from = nullptr;
	for (Int curpixel = 0; curpixel <= numpixels; curpixel++)
	{
		PathfindCell* to = pathfinder->getCell( layer, x, y );
		if (to==nullptr) return 0;

		Int ret = visit(pathfinder, from, to, x, y, userData);
		if (ret != 0)
			return ret;

		num += numadd;										// Increase the numerator by the top of the fraction
		if (num >= den)										// Check if numerator >= denominator
		{
			num -= den;											// Calculate the new numerator value
			x += xinc1;											// Change the x as appropriate
			y += yinc1;											// Change the y as appropriate
			from = to;
			to = pathfinder->getCell( layer, x, y );
			if (to==nullptr) return 0;
			Int ret = visit(pathfinder, from, to, x, y, userData);
			if (ret != 0)
				return ret;
		}
		x += xinc2;												// Change the x as appropriate
		y += yinc2;												// Change the y as appropriate

		from = to;
	}

	return 0;
}

//-----------------------------------------------------------------------------

static ObjectID getSlaverID(const Object* o)
{
	for (BehaviorModule** update = o->getBehaviorModules(); *update; ++update)
	{
		SlavedUpdateInterface* sdu = (*update)->getSlavedUpdateInterface();
		if (sdu != nullptr)
		{
			return sdu->getSlaverID();
		}
	}

	return INVALID_ID;
}

static ObjectID getContainerID(const Object* o)
{
	const Object* container = o ? o->getContainedBy() : nullptr;
	return container ? container->getID() : INVALID_ID;
}

struct segmentIntersectsStruct
{
	Object *theTallBuilding;
	ObjectID ignoreBuilding;
};

/*static*/ Int Pathfinder::segmentIntersectsBuildingCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData)
{
	segmentIntersectsStruct* d = (segmentIntersectsStruct*)userData;

	if (to != nullptr && (to->getType() == PathfindCell::CELL_OBSTACLE))
	{
		Object *obj = TheGameLogic->findObjectByID(to->getObstacleID());
		if (obj && obj->isKindOf(KINDOF_AIRCRAFT_PATH_AROUND)) {
			if (obj->getID() == d->ignoreBuilding) {
				return 0;
			}
			d->theTallBuilding = obj;
			return 1;
		}
	}

	return 0;	// keep going
}



struct ViewBlockedStruct
{
	const Object *obj;
	const Object *objOther;
};


/*static*/ Int Pathfinder::lineBlockedByObstacleCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData)
{
	const ViewBlockedStruct* d = (const ViewBlockedStruct*)userData;

	if (to != nullptr && (to->getType() == PathfindCell::CELL_OBSTACLE))
	{

		// we never block our own view!
		if (to->isObstaclePresent(d->obj->getID()))
			return 0;

		// nor does the object we're trying to see!
		if (to->isObstaclePresent(d->objOther->getID()))
			return 0;

		// if the obstacle is our container, ignore it as an obstacle.
		if (to->isObstaclePresent(getContainerID(d->obj)))
			return 0;

		// @todo: if the obstacle is objOther's container, AND it's a "visible" container, ignore it.

		// if the obstacle is the item to which we are slaved, ignore it as an obstacle.
		if (to->isObstaclePresent(getSlaverID(d->obj)))
			return 0;

		// if the obstacle is the item to which objOther is slaved, ignore it as an obstacle.
		if (to->isObstaclePresent(getSlaverID(d->objOther)))
			return 0;

		// if the obstacle is transparent, ignore it, since this callback is only used for line-of-sight. (srj)
		if (to->isObstacleTransparent())
			return 0;

		return 1;	// bail early
	}

	return 0;	// keep going
}

struct ViewAttackBlockedStruct
{
	const Object *obj;
	const Object *victim;
	const PathfindCell *victimCell;
	Int		skipCount;
};

/*static*/ Int Pathfinder::attackBlockedByObstacleCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData)
{
	ViewAttackBlockedStruct* d = (ViewAttackBlockedStruct*)userData;

	if (d->skipCount>0) {
		d->skipCount--;
		return 0;
	}
	if (to != nullptr && (to->getType() == PathfindCell::CELL_OBSTACLE))
	{
		// we never block our own view!
		if (to->isObstaclePresent(d->obj->getID()))
			return 0;

		if (d->victim) {
			// nor does the object we're trying to attack!
			if (to->isObstaclePresent(d->victim->getID()))
				return 0;
			// if the obstacle is the item to which objOther is slaved, ignore it as an obstacle.
			if (to->isObstaclePresent(getSlaverID(d->victim)))
				return 0;
		}

		// if the obstacle is our container, ignore it as an obstacle.
		if (to->isObstaclePresent(getContainerID(d->obj)))
			return 0;

		// @todo: if the obstacle is objOther's container, AND it's a "visible" container, ignore it.

		// if the obstacle is the item to which we are slaved, ignore it as an obstacle.
		if (to->isObstaclePresent(getSlaverID(d->obj)))
			return 0;

		if (to->isObstacleTransparent())
			return 0;
		//Kris: Added the check for victimCell because in China01 -- after the intro, NW of your
		//base is a cream colored building that lies in a negative coord. When you order units to
		//force attack it, it crashes.
		if( d->victimCell && to->isObstaclePresent( d->victimCell->getObstacleID() ) )
		{
			// Victim is inside the bounds of another object.  We don't let this block us,
			// as usually it is on the edge and it looks like we should be able to shoot it. jba.
			return 0;
		}
		return 1;	// bail early
	}

	return 0;	// keep going
}

//-----------------------------------------------------------------------------
Bool Pathfinder::isViewBlockedByObstacle(const Object* obj, const Object* objOther)
{
	ViewBlockedStruct info;
	info.obj = obj;
	info.objOther = objOther;
	if (objOther && objOther->isSignificantlyAboveTerrain()) {
		return false; // We don't check los to flying objects.  jba.
	}
#if 1
	return isAttackViewBlockedByObstacle(obj, *obj->getPosition(), objOther, *objOther->getPosition());
#else
	PathfindLayerEnum layer = objOther->getLayer();
	if (layer==LAYER_GROUND) {
		layer = obj->getLayer();
	}
	Int ret = iterateCellsAlongLine(*obj->getPosition(), *objOther->getPosition(),
		layer, lineBlockedByObstacleCallback, &info);
	return ret != 0;
#endif
}


//-----------------------------------------------------------------------------
Bool Pathfinder::isAttackViewBlockedByObstacle(const Object* attacker, const Coord3D& attackerPos, const Object* victim, const Coord3D& victimPos)
{
	//CRCDEBUG_LOG(("Pathfinder::isAttackViewBlockedByObstacle() - attackerPos is (%g,%g,%g) (%X,%X,%X)",
	//	attackerPos.x, attackerPos.y, attackerPos.z,
	//	AS_INT(attackerPos.x),AS_INT(attackerPos.y),AS_INT(attackerPos.z)));
	//CRCDEBUG_LOG(("Pathfinder::isAttackViewBlockedByObstacle() - victimPos is (%g,%g,%g) (%X,%X,%X)",
	//	victimPos.x, victimPos.y, victimPos.z,
	//	AS_INT(victimPos.x),AS_INT(victimPos.y),AS_INT(victimPos.z)));
	// Global switch to turn this off in case it doesn't work.
	if (!TheAI->getAiData()->m_attackUsesLineOfSight)
	{
		//CRCDEBUG_LOG(("Pathfinder::isAttackViewBlockedByObstacle() 1"));
		return false;
	}

	// If the attacker doesn't need line of sight, isn't blocked.
	if (!attacker->isKindOf(KINDOF_ATTACK_NEEDS_LINE_OF_SIGHT))
	{
		//CRCDEBUG_LOG(("Pathfinder::isAttackViewBlockedByObstacle() 2"));
		return false;
	}

// srj sez: this is a good start at taking terrain into account for attacks, but findAttackPath needs to be smartened also
#define LOS_TERRAIN
#ifdef LOS_TERRAIN
	const Weapon* w = attacker->getCurrentWeapon();
	if (attacker->isKindOf(KINDOF_IMMOBILE)) {
		// Don't take terrain blockage into account, since we can't move around it. jba.
		w = nullptr;
	}
	if (w)
	{
		Bool viewBlocked;
		if (victim)
			viewBlocked = !w->isClearGoalFiringLineOfSightTerrain(attacker, attackerPos, victim);
		else
			viewBlocked = !w->isClearGoalFiringLineOfSightTerrain(attacker, attackerPos, victimPos);

		if (viewBlocked)
		{
			//CRCDEBUG_LOG(("Pathfinder::isAttackViewBlockedByObstacle() 3"));
			return true;
		}
	}
#endif

	ViewAttackBlockedStruct info;
	info.obj = attacker;
	info.victim = victim;
	PathfindLayerEnum layer = LAYER_GROUND;
	if (victim) {
		layer = victim->getLayer();
	}
	info.victimCell = getCell(layer, &victimPos);

	info.skipCount = 0;
	if (attacker->getLayer() != LAYER_GROUND)
	{
		info.skipCount = 3;	/// srj -- someone wanna tell me what this magic number means?
												/// jba - Yes, it means that if someone is on a bridge, or rooftop, they can see
												///      3 pathfind cells out of whatever they are standing on.
												/// srj -- awesome! thank you very much :-)
		if (layer==LAYER_GROUND) {
			layer = attacker->getLayer();
		}
	}

	Int ret = iterateCellsAlongLine(attackerPos, victimPos, layer, attackBlockedByObstacleCallback, &info);
	//CRCDEBUG_LOG(("Pathfinder::isAttackViewBlockedByObstacle() 4"));
	return ret != 0;
}

static void computeNormalRadialOffset(const Coord3D& from,	Coord3D& insert, const Coord3D& to,
																			Object *obj, Real radius)
{
	Real crossProduct;
	Real dx = to.x - from.x;
	Real dy = to.y -from.y;
	Coord3D objPos = *obj->getPosition();


	Real objDx = objPos.x - from.x;
	Real objDy = objPos.y - from.y;

	crossProduct = dx*objDy - dy*objDx;

	Coord3D fromToNormal;
	fromToNormal.z = 0;
	if (crossProduct>0) {
		fromToNormal.x = dy;
		fromToNormal.y = -dx;
	}	else {
		fromToNormal.x = -dy;
		fromToNormal.y = dx;
	}
	fromToNormal.normalize();
	Real length = radius;
	insert = *obj->getPosition();
	insert.x += fromToNormal.x*length;
	insert.y += fromToNormal.y*length;

}

//-----------------------------------------------------------------------------
Bool Pathfinder::segmentIntersectsTallBuilding(const PathNode *curNode,
										PathNode *nextNode,  ObjectID ignoreBuilding, Coord3D *insertPos1,  Coord3D *insertPos2,  Coord3D *insertPos3 )
{
	segmentIntersectsStruct info;
	info.theTallBuilding = nullptr;
	info.ignoreBuilding = ignoreBuilding;

	Coord3D fromPos = *curNode->getPosition();
	Coord3D toPos = *nextNode->getPosition();

	Int i;
	for (i=0; i<2; i++) {
		Int ret = iterateCellsAlongLine(fromPos, toPos, LAYER_GROUND, segmentIntersectsBuildingCallback, &info);
		if (ret!=0 && info.theTallBuilding) {
			// see if toPos is inside the radius of the tall building.
			Coord3D bldgPos = *info.theTallBuilding->getPosition();
			Coord2D delta;
			Real radius = info.theTallBuilding->getGeometryInfo().getBoundingCircleRadius() + 2*PATHFIND_CELL_SIZE_F;
			delta.x = toPos.x - bldgPos.x;
			delta.y = toPos.y - bldgPos.y;
			if (delta.length() <= radius*0.98) {
				if (delta.length() < 0.1) {
					delta.x = 1;
				}
				delta.normalize();
				delta.x *= radius;
				delta.y *= radius;
				toPos.x = bldgPos.x+delta.x;
				toPos.y = bldgPos.y+delta.y;
				nextNode->setPosition(&toPos);
				continue;
			}
			delta.x = fromPos.x - bldgPos.x;
			delta.y = fromPos.y - bldgPos.y;
			if (delta.length() <= radius*0.98) {
				if (delta.length() < 0.1) {
					delta.x = 1;
				}
				delta.normalize();
				delta.x *= radius;
				delta.y *= radius;
				fromPos.x = bldgPos.x+delta.x;
				fromPos.y = bldgPos.y+delta.y;
			}


			computeNormalRadialOffset(fromPos, *insertPos2, toPos, info.theTallBuilding, radius);
			computeNormalRadialOffset(fromPos, *insertPos1, *insertPos2, info.theTallBuilding, radius);
			computeNormalRadialOffset(*insertPos2, *insertPos3, toPos, info.theTallBuilding, radius);

			return true;
		}
	}

	return false;
}

//-----------------------------------------------------------------------------
Bool Pathfinder::circleClipsTallBuilding(	const Coord3D *from, const Coord3D *to, Real circleRadius, ObjectID ignoreBuilding, Coord3D *adjustTo)
{
	PartitionFilterAcceptByKindOf filterKindof(MAKE_KINDOF_MASK(KINDOF_AIRCRAFT_PATH_AROUND), KINDOFMASK_NONE);
	PartitionFilter *filters[] = { &filterKindof, nullptr };
	Object* tallBuilding = ThePartitionManager->getClosestObject(to, circleRadius, FROM_BOUNDINGSPHERE_2D, filters);
	if (tallBuilding) {
		Real radius = tallBuilding->getGeometryInfo().getBoundingCircleRadius() + 2*PATHFIND_CELL_SIZE_F;
		computeNormalRadialOffset(*from, *adjustTo, *to, tallBuilding, circleRadius+radius);
		Object* otherTallBuilding = ThePartitionManager->getClosestObject(adjustTo, circleRadius, FROM_BOUNDINGSPHERE_2D, filters);
		if (otherTallBuilding && otherTallBuilding!=tallBuilding) {
			radius = otherTallBuilding->getGeometryInfo().getBoundingCircleRadius() + 2*PATHFIND_CELL_SIZE_F;
			Coord3D tmpTo = *adjustTo;
			computeNormalRadialOffset(*from, *adjustTo, tmpTo, otherTallBuilding, circleRadius+radius);
		}
		return true;
	}
	return false;
}

//-----------------------------------------------------------------------------

#ifdef PATHFIND_SIM_LANES
// Local to one synchronous linePassableCallback walk. With transient
// checks disabled, only fixed occupants can block the mover. A certified
// step performs no object lookups, and the remaining terrain checks are
// reads. Forget the proof *before* any ordinary live movement check.
struct PathfindLineSweep
{
	PathfindLaneCounts *stats;
	int width, lastX, lastY;
	bool known;

	template <int Width>
	bool clear(PathfindCell *const *rows, int x, int y) const
	{
		// The production walker visits the minor step separately, so
		// consecutive calls differ by one cell on exactly one axis.
		if (known) {
			if (x != lastX) {
				const PathfindCell *row = rows[x > lastX ? x + Width - 1 : x] + y;
				for (int j = 0; j < Width; ++j)
					if (row[j].getFlags() == PathfindCell::UNIT_PRESENT_FIXED)
						return false;
			} else {
				const int edge = y > lastY ? y + Width - 1 : y;
				for (int i = 0; i < Width; ++i)
					if (rows[x + i][edge].getFlags() == PathfindCell::UNIT_PRESENT_FIXED)
						return false;
			}
			return true;
		}
		for (int i = 0; i < Width; ++i)
			for (int j = 0; j < Width; ++j)
				if (rows[x + i][y + j].getFlags() == PathfindCell::UNIT_PRESENT_FIXED)
					return false;
		return true;
	}

	bool accepts(PathfindCell *const *rows, PathfindLayerEnum layer, int x, int y)
	{
		bool ok = false;
		if (layer == LAYER_GROUND) {
			switch (width) {
				case 1: ok = rows[x][y].getFlags() != PathfindCell::UNIT_PRESENT_FIXED; break;
				case 2: ok = clear<2>(rows, x, y); break;
				case 3: ok = clear<3>(rows, x, y); break;
				case 4: ok = clear<4>(rows, x, y); break;
				case 5: ok = clear<5>(rows, x, y); break;
			}
		}
		if (stats) {
			if (!ok) ++stats->fallbacks;
			else if (known && width > 1) {
				++stats->strips;
				stats->overlapCells += width * (width - 1);
			} else ++stats->fullChecks;
		}
		known = ok;
		lastX = x;
		lastY = y;
		return ok;
	}
};
#endif

struct LinePassableStruct
{
#ifdef PATHFIND_SIM_LANES
	mutable PathfindLineSweep sweep;
#endif
	const Object *obj;
	LocomotorSurfaceTypeMask acceptableSurfaces;
	Int radius;
	Bool centerInCell;
	Bool blocked;
	Bool allowPinched;
};

/*static*/ Int Pathfinder::linePassableCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData)
{
	const LinePassableStruct* d = (const LinePassableStruct*)userData;

	Bool isCrusher = d->obj ? d->obj->getCrusherLevel() > 0 : false;
#ifdef PATHFIND_SIM_LANES
	if (!d->sweep.width || !d->sweep.accepts(pathfinder->m_map, to->getLayer(),
		to_x - d->radius, to_y - d->radius))
#endif
	{
		TCheckMovementInfo info;
		info.cell.x = to_x;
		info.cell.y = to_y;
		info.layer = to->getLayer();
		info.centerInCell = d->centerInCell;
		info.radius = d->radius;
		info.considerTransient = d->blocked;
		info.acceptableSurfaces = d->acceptableSurfaces;
		if (!pathfinder->checkForMovement(d->obj, info, false))
		{
			return 1;	// bail out
		}

		if (info.allyFixedCount || info.enemyFixed)
		{
			return 1;	// bail out
		}
	}

	if (!d->allowPinched && to->getPinched()) {
		return 1; // bail out.
	}

	if (from && to->getLayer() != LAYER_GROUND && from->getLayer() == to->getLayer()) {
		if (to->getType() == PathfindCell::CELL_CLEAR) {
			return 0;
		}
	}

	if (pathfinder->validMovementPosition( isCrusher, d->acceptableSurfaces, to, from ) == false)
	{
		return 1;	// bail out
	}

	return 0;	// keep going
}

//-----------------------------------------------------------------------------

struct GroundPathPassableStruct
{
	Int		diameter;
	Bool	crusher;
#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
	bool sweep, known;
	int lastX, lastY;

	static bool clear(const PathfindCell &cell)
	{
		return cell.getType() == PathfindCell::CELL_CLEAR &&
			cell.getFlags() != PathfindCell::UNIT_PRESENT_FIXED;
	}

	// Ground group paths ask if the original diameter fits. Prove only
	// a complete success. A fence, unit or blocked tile needs the original
	// checks, including its crusher rules and smaller diameter retries.
	template<int Width>
	bool fits(PathfindCell *const *rows, int x, int y) const
	{
		if (!known) {
			for (int i = 0; i < Width; ++i) {
				const int cut = i == 0 || i == Width - 1;
				for (int j = cut; j < Width - cut; ++j)
					if (!clear(rows[x + i][y + j]))
						return false;
			}
			return true;
		}

		// walkPathfindLine delivers each minor step separately. A move
		// adds a short outer edge and BOTH clipped corners of the old
		// footprint immediately behind it. All other cells overlap.
		if (x != lastX) {
			const int edge = x > lastX ? x + Width - 1 : x;
			const int inner = x > lastX ? edge - 1 : edge + 1;
			for (int j = 1; j < Width - 1; ++j)
				if (!clear(rows[edge][y + j])) return false;
			return clear(rows[inner][y]) && clear(rows[inner][y + Width - 1]);
		}
		const int edge = y > lastY ? y + Width - 1 : y;
		const int inner = y > lastY ? edge - 1 : edge + 1;
		for (int i = 1; i < Width - 1; ++i)
			if (!clear(rows[x + i][edge])) return false;
		return clear(rows[x][inner]) && clear(rows[x + Width - 1][inner]);
	}

	bool accepts(PathfindCell *const *rows, PathfindLayerEnum layer, int x, int y)
	{
		x -= diameter / 2;
		y -= diameter / 2;
		known = layer == LAYER_GROUND && (diameter == 6 ? fits<6>(rows, x, y) : fits<4>(rows, x, y));
		lastX = x;
		lastY = y;
		return known;
	}
#endif
};

/*static*/ Int Pathfinder::groundPathPassableCallback(Pathfinder* pathfinder, PathfindCell* from, PathfindCell* to, Int to_x, Int to_y, void* userData)
{
	GroundPathPassableStruct* d = (GroundPathPassableStruct*)userData;

#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
	// Drop the overlap proof before every ordinary check. The next
	// footprint then needs a full proof even if this callback succeeds.
	if (d->sweep && d->accepts(pathfinder->m_map, to->getLayer(), to_x, to_y))
		return 0;
#endif
	Int curDiameter = pathfinder->clearCellForDiameter(d->crusher, to_x, to_y, to->getLayer(), d->diameter);
	if (curDiameter==d->diameter) return 0;	//  good to go.
	if (from && to->getLayer() != LAYER_GROUND && from->getLayer() == to->getLayer()) {
		return 0;
	}

	return 1;	// failed.
}

//-----------------------------------------------------------------------------

/**
 * Given two world-space points, check the line of sight between them for any impassible cells.
 * Uses Bresenham line algorithm from www.gamedev.net.
 */
Bool Pathfinder::isLinePassable( const Object *obj, LocomotorSurfaceTypeMask acceptableSurfaces,
																PathfindLayerEnum layer, const Coord3D& startWorld,
																const Coord3D& endWorld, Bool blocked,
																Bool allowPinched)
{
	LinePassableStruct info;
	//CRCDEBUG_LOG(("Pathfinder::isLinePassable(): %d %d %d ", m_ignoreObstacleID, m_isMapReady, m_isTunneling));

	info.obj = obj;
	info.acceptableSurfaces = acceptableSurfaces;
	getRadiusAndCenter(obj, info.radius, info.centerInCell);
	info.blocked = blocked;
	info.allowPinched = allowPinched;

#ifdef PATHFIND_SIM_LANES
	info.sweep.width = 0;
	if (obj && !blocked && layer == LAYER_GROUND && info.radius >= 0 && info.radius <= 2 &&
#if RETAIL_COMPATIBLE_PATHFINDING
		s_useFixedPathfinding && !s_forceCleanCells &&
#endif
		pathfindLanes().enabled && ShouldUseCurrentNativeFixedPathfinding()) {
		ICoord2D start, end;
		worldToCell(&startWorld, &start);
		worldToCell(&endWorld, &end);
		// The original walker can visit one extra minor step after the
		// endpoint, even on a zero-length line. Reserve that margin too.
		const int margin = info.radius + 1;
		if (start.x >= m_extent.lo.x + margin && start.x + margin <= m_extent.hi.x &&
			start.y >= m_extent.lo.y + margin && start.y + margin <= m_extent.hi.y &&
			end.x >= m_extent.lo.x + margin && end.x + margin <= m_extent.hi.x &&
			end.y >= m_extent.lo.y + margin && end.y + margin <= m_extent.hi.y) {
			info.sweep.width = 2 * info.radius + (info.centerInCell ? 1 : 0);
			info.sweep.known = false;
			info.sweep.stats = pathfindLanes().counters();
			if (info.sweep.stats) ++info.sweep.stats->lines;
		}
		return iterateCellsAlongLine(start, end, layer, linePassableCallback, &info) == 0;
	}
#endif
	Int ret = iterateCellsAlongLine(startWorld, endWorld, layer, linePassableCallback, (void*)&info);
	return ret == 0;
}

//-----------------------------------------------------------------------------

/**
 * Given two world-space points, check the line of sight between them for any impassible cells.
 * Uses Bresenham line algorithm from www.gamedev.net.
 */
Bool Pathfinder::isGroundPathPassable( Bool isCrusher, const Coord3D& startWorld, PathfindLayerEnum startLayer,
		const Coord3D& endWorld, Int pathDiameter)
{
	GroundPathPassableStruct info;

	info.diameter = pathDiameter;
	info.crusher = isCrusher;

#if defined(PATHFIND_SIM_LANES) && RTS_ZEROHOUR
	info.sweep = false;
	if (startLayer == LAYER_GROUND && (pathDiameter == 4 || pathDiameter == 6) &&
#if RETAIL_COMPATIBLE_PATHFINDING
		s_useFixedPathfinding && !s_forceCleanCells &&
#endif
		pathfindLanes().enabled && ShouldUseCurrentNativeFixedPathfinding()) {
		ICoord2D start, end;
		worldToCell(&startWorld, &start);
		worldToCell(&endWorld, &end);
		// Reserve the possible step beyond the endpoint on the minor
		// axis (also visited for a zero-length path).
		const int margin = pathDiameter / 2 + 1;
		info.sweep = start.x >= m_extent.lo.x + margin && start.x + margin <= m_extent.hi.x &&
			start.y >= m_extent.lo.y + margin && start.y + margin <= m_extent.hi.y &&
			end.x >= m_extent.lo.x + margin && end.x + margin <= m_extent.hi.x &&
			end.y >= m_extent.lo.y + margin && end.y + margin <= m_extent.hi.y;
		info.known = false;
		return iterateCellsAlongLine(start, end, startLayer, groundPathPassableCallback, &info) == 0;
	}
#endif
	Int ret = iterateCellsAlongLine(startWorld, endWorld, startLayer, groundPathPassableCallback, (void*)&info);
	return ret == 0;
}

/**
 * Classify the cells under the bridge
 * If 'repaired' is true, bridge is repaired
 * If 'repaired' is false, bridge has been damaged to be impassable
 */
void Pathfinder::changeBridgeState( PathfindLayerEnum layer, Bool repaired)
{
	markNavigationChanged();
	if (m_layers[layer].isUnused()) return;
	if (m_layers[layer].setDestroyed(!repaired)) {
		m_zoneManager.markZonesDirty();
	}
}

void Pathfinder::getRadiusAndCenter(const Object *obj, Int &iRadius, Bool &center)
{
	enum {MAX_RADIUS = 2};
	if (!obj)
	{
		center = true;
		iRadius = 0;
		return;
	}
	Real diameter = 2*obj->getGeometryInfo().getBoundingCircleRadius();
	if (diameter>PATHFIND_CELL_SIZE_F && diameter<2.0f*PATHFIND_CELL_SIZE_F) {
		diameter = 2.0f*PATHFIND_CELL_SIZE_F;
	}
	iRadius = REAL_TO_INT_FLOOR(diameter/PATHFIND_CELL_SIZE_F+0.3f);
	center = false;
	if (iRadius==0) iRadius++;
	if (iRadius&1)
	{
		center = true;
	}
	iRadius /= 2;
	if (iRadius > MAX_RADIUS)
	{
		iRadius = MAX_RADIUS;
		center = true;
	}
}

/**
 * Updates the goal cell for an ai unit.
 */
void Pathfinder::updateGoal( Object *obj, const Coord3D *newGoalPos, PathfindLayerEnum layer)
{
	if (obj->isKindOf(KINDOF_IMMOBILE)) {
		// Only consider mobile.
		return;
	}

	AIUpdateInterface *ai = obj->getAIUpdateInterface();
	if (!ai) return; // only consider ai objects.
	if (!ai->isDoingGroundMovement()) {
#if RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING
		Bool isUnmannedHelicopter = false;
#else
		// exception:sniped choppers are on ground
		Bool isUnmannedHelicopter = ( obj->isKindOf( KINDOF_PRODUCED_AT_HELIPAD ) && obj->isDisabledByType( DISABLED_UNMANNED  ) ) ;
#endif
		if (!isUnmannedHelicopter) {
			updateAircraftGoal(obj, newGoalPos);
			return;
		}
	}

	PathfindLayerEnum originalLayer = obj->getDestinationLayer();

	Bool layerChanged = originalLayer != layer;

	Bool doGround=false;
	Bool doLayer=false;
	if (layer==LAYER_GROUND) {
		doGround = true;
	} else {
		doLayer = true;
		if (TheTerrainLogic->objectInteractsWithBridgeEnd(obj, layer)) {
			doGround = true;
		}
	}

	ICoord2D goalCell = *ai->getPathfindGoalCell();

	Bool centerInCell;
	Int radius;
	ICoord2D newCell;
	getRadiusAndCenter(obj, radius, centerInCell);
	Int numCellsAbove = radius;
	if (centerInCell) numCellsAbove++;
	if (centerInCell) {
		newCell.x = REAL_TO_INT_FLOOR(newGoalPos->x/PATHFIND_CELL_SIZE_F);
		newCell.y = REAL_TO_INT_FLOOR(newGoalPos->y/PATHFIND_CELL_SIZE_F);
	} else {
		newCell.x = REAL_TO_INT_FLOOR(0.5f+newGoalPos->x/PATHFIND_CELL_SIZE_F);
		newCell.y = REAL_TO_INT_FLOOR(0.5f+newGoalPos->y/PATHFIND_CELL_SIZE_F);
	}
	if (!layerChanged && newCell.x==goalCell.x && newCell.y == goalCell.y) {
		return;
	}
	markNavigationChanged();
	removeGoal(obj);

	obj->setDestinationLayer(layer);
	ai->setPathfindGoalCell(newCell);
	Int i,j;
	ICoord2D cellNdx;

	Bool warn = true;
	for (i=newCell.x-radius; i<newCell.x+numCellsAbove; i++) {
		for (j=newCell.y-radius; j<newCell.y+numCellsAbove; j++) {
			PathfindCell	*cell;
			if (doLayer) {
				cell = getCell(layer, i, j);
				if (cell) {
					if (warn && cell->getGoalUnit()!=INVALID_ID && cell->getGoalUnit() != obj->getID()) {
						warn = false;
						//Units got stuck close to each other.  jba
					}
					cellNdx.x = i;
					cellNdx.y = j;
					cell->setGoalUnit(obj->getID(), cellNdx);
				}
			}
			if (doGround) {
				cell = getCell(LAYER_GROUND, i, j);
				if (cell) {
					if (warn && cell->getGoalUnit()!=INVALID_ID && cell->getGoalUnit() != obj->getID()) {
						warn = false;
						//Units got stuck close to each other.  jba
					}
					cellNdx.x = i;
					cellNdx.y = j;
					cell->setGoalUnit(obj->getID(), cellNdx);
				}
			}
		}
	}

}

/**
 * Updates the goal cell for an ai unit.
 */
void Pathfinder::updateAircraftGoal( Object *obj, const Coord3D *newGoalPos)
{
	if (obj->isKindOf(KINDOF_IMMOBILE)) {
		// Only consider mobile.
		return;
	}
	removeGoal(obj);
	AIUpdateInterface *ai = obj->getAIUpdateInterface();
	if (!ai) return; // only consider ai objects.
	if (ai->isDoingGroundMovement()) {
		return;  // shouldn't really happen, but just in case.
	}

	// For now, we are only doing HOVER, and WINGS.
	if (!ai->isAircraftThatAdjustsDestination()) return;

	ICoord2D goalCell = *ai->getPathfindGoalCell();

	Bool centerInCell;
	Int radius;
	ICoord2D newCell;
	getRadiusAndCenter(obj, radius, centerInCell);
	Int numCellsAbove = radius;
	if (centerInCell) numCellsAbove++;
	if (centerInCell) {
		newCell.x = REAL_TO_INT_FLOOR(newGoalPos->x/PATHFIND_CELL_SIZE_F);
		newCell.y = REAL_TO_INT_FLOOR(newGoalPos->y/PATHFIND_CELL_SIZE_F);
	} else {
		newCell.x = REAL_TO_INT_FLOOR(0.5f+newGoalPos->x/PATHFIND_CELL_SIZE_F);
		newCell.y = REAL_TO_INT_FLOOR(0.5f+newGoalPos->y/PATHFIND_CELL_SIZE_F);
	}
	if (newCell.x==goalCell.x && newCell.y == goalCell.y) {
		return;
	}

	markNavigationChanged();
	ai->setPathfindGoalCell(newCell);
	Int i,j;
	ICoord2D cellNdx;

	for (i=newCell.x-radius; i<newCell.x+numCellsAbove; i++) {
		for (j=newCell.y-radius; j<newCell.y+numCellsAbove; j++) {
			PathfindCell	*cell;
			cell = getCell(LAYER_GROUND, i, j);
			if (cell) {
				cellNdx.x = i;
				cellNdx.y = j;
				cell->setGoalAircraft(obj->getID(), cellNdx);
			}
		}
	}

}

/**
 * Removes the goal cell for an ai unit.
 * Used for a unit that is going to be moving several times, like following a waypoint path,
 * or intentionally collides with other units (like a car bomb). jba
 */
void Pathfinder::removeGoal( Object *obj)
{
	if (obj->isKindOf(KINDOF_IMMOBILE)) {
		// Only consider mobile.
		return;
	}
	AIUpdateInterface *ai = obj->getAIUpdateInterface();
	if (!ai) return; // only consider ai objects.
	ICoord2D goalCell = *ai->getPathfindGoalCell();

	Bool centerInCell;
	Int radius;
	ICoord2D newCell;
	getRadiusAndCenter(obj, radius, centerInCell);
	if (radius==0) {
		radius++;
	}
	Int numCellsAbove = radius;
	if (centerInCell) numCellsAbove++;
	newCell.x = newCell.y = -1;
	if (newCell.x==goalCell.x && newCell.y == goalCell.y) {
		return;
	}
	markNavigationChanged();
	ICoord2D cellNdx;
	ai->setPathfindGoalCell(newCell);
	Int i,j;
	if (goalCell.x>=0 && goalCell.y>=0) {
		for (i=goalCell.x-radius; i<goalCell.x+numCellsAbove; i++) {
			for (j=goalCell.y-radius; j<goalCell.y+numCellsAbove; j++) {
				PathfindCell	*cell = getCell(LAYER_GROUND, i, j);
				if (cell) {
					if (cell->getGoalUnit()==obj->getID()) {
						cellNdx.x = i;
						cellNdx.y = j;
						cell->setGoalUnit(INVALID_ID, cellNdx);
					}
					if (cell->getGoalAircraft()==obj->getID()) {
						cellNdx.x = i;
						cellNdx.y = j;
						cell->setGoalAircraft(INVALID_ID, cellNdx);
					}
				}
				if (obj->getDestinationLayer()!=LAYER_GROUND) {
					cell = getCell( obj->getDestinationLayer(), i, j);
					if (cell) {
						if (cell->getGoalUnit()==obj->getID()) {
							cellNdx.x = i;
							cellNdx.y = j;
							cell->setGoalUnit(INVALID_ID, cellNdx);
						}
					}
				}
			}
		}
	}
}

/**
 * Updates the position cell for an ai unit.
 */
void Pathfinder::updatePos( Object *obj, const Coord3D *newPos)
{
	if (obj->isKindOf(KINDOF_IMMOBILE))
	{
		// Only consider mobile.
		return;
	}
	if (!m_isMapReady)
		return;

	AIUpdateInterface *ai = obj->getAIUpdateInterface();
	if (!ai)
		return; // only consider ai objects.

	ICoord2D curCell = *ai->getCurPathfindCell();
	if (!ai->isDoingGroundMovement())
	{
		if (curCell.x>=0 && curCell.y>=0)
		{
			removePos(obj);
		}
		return;
	}

	Bool centerInCell;
	Int radius;
	ICoord2D newCell;
	getRadiusAndCenter(obj, radius, centerInCell);
	Int numCellsAbove = radius;
	if (centerInCell)
		numCellsAbove++;
	if (centerInCell)
	{
		newCell.x = REAL_TO_INT_FLOOR(newPos->x/PATHFIND_CELL_SIZE_F);
		newCell.y = REAL_TO_INT_FLOOR(newPos->y/PATHFIND_CELL_SIZE_F);
	}
	else
	{
		newCell.x = REAL_TO_INT_FLOOR(0.5f+newPos->x/PATHFIND_CELL_SIZE_F);
		newCell.y = REAL_TO_INT_FLOOR(0.5f+newPos->y/PATHFIND_CELL_SIZE_F);
	}
	if (newCell.x==curCell.x && newCell.y == curCell.y)
	{
		return;
	}
	markNavigationChanged();

	PathfindLayerEnum layer = obj->getLayer();
	Bool doGround=false;
	Bool doLayer=false;
	if (layer==LAYER_GROUND) {
		doGround = true;	// just have to do ground
	} else {
		doLayer = true; // have to do the layer
		if (TheTerrainLogic->objectInteractsWithBridgeEnd(obj, layer)) {
			doGround = true; // In this case, have to both layer & ground, as they overlap here.
		}
	}

	ai->setCurPathfindCell(newCell);
	Int i,j;
	ICoord2D cellNdx;
	//DEBUG_LOG(("Updating unit pos at cell %d, %d", newCell.x, newCell.y));
	if (curCell.x>=0 && curCell.y>=0) {
		for (i=curCell.x-radius; i<curCell.x+numCellsAbove; i++) {
			for (j=curCell.y-radius; j<curCell.y+numCellsAbove; j++) {
				cellNdx.x = i;
				cellNdx.y = j;
				PathfindCell	*cell = getCell(layer, i, j);
				if (cell) {
					if (cell->getPosUnit()==obj->getID()) {
						cell->setPosUnit(INVALID_ID, cellNdx);
					}
				}
				if (layer!=LAYER_GROUND) {
					// Remove from the ground, if present.
					cell = getCell(LAYER_GROUND, i, j);
					if (cell) {
						if (cell->getPosUnit()==obj->getID()) {
							cell->setPosUnit(INVALID_ID, cellNdx);
						}
					}
				}
			}
		}
	}
	for (i=newCell.x-radius; i<newCell.x+numCellsAbove; i++) {
		for (j=newCell.y-radius; j<newCell.y+numCellsAbove; j++) {
			PathfindCell	*cell;
			cellNdx.x = i;
			cellNdx.y = j;
			if (doLayer) {
				cell = getCell(layer, i, j);
				if (cell) {
					cell->setPosUnit(obj->getID(), cellNdx);
				}
			}
			if (doGround) {
				cell = getCell(LAYER_GROUND, i, j);
				if (cell) {
					cell->setPosUnit(obj->getID(), cellNdx);
				}
			}
		}
	}
}

/**
 * Removes the position cell flags for an ai unit.
 */
void Pathfinder::removePos( Object *obj)
{
	if (obj->isKindOf(KINDOF_IMMOBILE)) {
		// Only consider mobile.
		return;
	}
	if (!m_isMapReady) return;
	AIUpdateInterface *ai = obj->getAIUpdateInterface();
	if (!ai) return; // only consider ai objects.
	ICoord2D curCell = *ai->getCurPathfindCell();
	if (curCell.x == -1 && curCell.y == -1) return;
	markNavigationChanged();
	Bool centerInCell;
	Int radius;
	getRadiusAndCenter(obj, radius, centerInCell);
	Int numCellsAbove = radius;
	if (centerInCell) numCellsAbove++;
	PathfindLayerEnum layer = obj->getLayer();

	ICoord2D newCell;
	newCell.x = newCell.y = -1;
	ai->setCurPathfindCell(newCell);

	Int i,j;
	ICoord2D cellNdx;
	//DEBUG_LOG(("Updating unit pos at cell %d, %d", newCell.x, newCell.y));
	if (curCell.x>=0 && curCell.y>=0) {
		for (i=curCell.x-radius; i<curCell.x+numCellsAbove; i++) {
			for (j=curCell.y-radius; j<curCell.y+numCellsAbove; j++) {
				cellNdx.x = i;
				cellNdx.y = j;
				PathfindCell	*cell = getCell(layer, i, j);
				if (cell) {
					if (cell->getPosUnit()==obj->getID()) {
						cell->setPosUnit(INVALID_ID, cellNdx);
					}
				}
				if (layer!=LAYER_GROUND) {
					// Remove from the ground, if present.
					cell = getCell(LAYER_GROUND, i, j);
					if (cell) {
						if (cell->getPosUnit()==obj->getID()) {
							cell->setPosUnit(INVALID_ID, cellNdx);
						}
					}
				}
			}
		}
	}
}

/**
 * Removes a mobile unit from the pathfind grid.
 */
void Pathfinder::removeUnitFromPathfindMap(  Object *obj )
{
	removePos(obj);
	removeGoal(obj);
}

Bool Pathfinder::moveAllies(Object *obj, Path *path)
{

#ifdef DO_UNIT_TIMINGS
#pragma MESSAGE("*** WARNING *** DOING DO_UNIT_TIMINGS!!!!")
extern Bool g_UT_startTiming;
if (g_UT_startTiming) return false;
#endif
	if (!obj->isKindOf(KINDOF_DOZER) && !obj->isKindOf(KINDOF_HARVESTER)) {
		// Harvesters & dozers want a clear path.
		if (!path->getBlockedByAlly()) {
			return FALSE; // Only move units if it is required.
		}
	}
	LatchRestore<Int> recursiveDepth(m_moveAlliesDepth, m_moveAlliesDepth+1);
	if (m_moveAlliesDepth > 2) {
		return false;
	}

	Bool centerInCell;
	Int radius;
	getRadiusAndCenter(obj, radius, centerInCell);
	Int numCellsAbove = radius;
	if (centerInCell) numCellsAbove++;
	PathNode *node;
	ObjectID ignoreId = INVALID_ID;
	if (obj->getAIUpdateInterface()) {
		ignoreId = obj->getAIUpdateInterface()->getIgnoredObstacleID();
	}
	for( node = path->getLastNode(); node && node != path->getFirstNode(); node = node->getPrevious() )	{
		ICoord2D curCell;
		worldToCell(node->getPosition(), &curCell);
		Int i, j;
		for (i=curCell.x-radius; i<curCell.x+numCellsAbove; i++) {
			for (j=curCell.y-radius; j<curCell.y+numCellsAbove; j++) {
				PathfindCell	*cell = getCell(node->getLayer(), i, j);
				if (!cell) {
					continue; // Cell is not on the pathfinding grid
				}

				ObjectID unitId = cell->getPosUnit();
				if (unitId==INVALID_ID) {
					continue;
				}

				if (unitId==obj->getID()) {
					continue;	// It's us.
				}

				if (unitId==ignoreId) {
					continue;	 // It's the one we are ignoring.
				}

				Object *otherObj = TheGameLogic->findObjectByID(unitId);
				if (!otherObj) {
					continue;
				}

				if (obj->getRelationship(otherObj)!=ALLIES) {
					continue;  // Only move allies.
				}

				if (obj->isKindOf(KINDOF_INFANTRY) && otherObj->isKindOf(KINDOF_INFANTRY)) {
					continue;  // infantry can walk through other infantry, so just let them.
				}
				if (obj->isKindOf(KINDOF_INFANTRY) && !otherObj->isKindOf(KINDOF_INFANTRY)) {
					// If this is a general clear operation, don't let infantry push vehicles.
					if (!path->getBlockedByAlly()) {
						continue;
					}
				}

				if (!otherObj->getAI() || otherObj->getAI()->isMoving()) {
					continue;
				}

#if !(RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING)
				if (otherObj->getAI()->isAttacking()) {
					continue; // Don't move units that are attacking. [8/14/2003]
				}

				//Kris: Patch 1.01 November 3, 2003
				//Black Lotus exploit fix -- moving while hacking.
				if( otherObj->testStatus( OBJECT_STATUS_IS_USING_ABILITY ) || otherObj->getAI()->isBusy() ) {
					continue; // Packing or unpacking objects for example
				}
#endif

				//DEBUG_LOG(("Moving ally"));
				otherObj->getAI()->aiMoveAwayFromUnit(obj, CMD_FROM_AI);
			}
		}
	}
	return true;
}


/**
 * Moves an allied unit out of the path of another unit.
 * Uses A* algorithm.
 */
Path *Pathfinder::getMoveAwayFromPath(Object* obj, Object *otherObj,
											Path *pathToAvoid, Object *otherObj2, Path *pathToAvoid2)
{
	if (!m_isMapReady)
		return nullptr; // Should always be ok.

#ifdef DEBUG_LOGGING
	Int startTimeMS = ::GetTickCount();
#endif
	Bool isHuman = true;
	if (obj && obj->getControllingPlayer() && (obj->getControllingPlayer()->getPlayerType()==PLAYER_COMPUTER)) {
		isHuman = false; // computer gets to cheat.
	}
	Bool otherCenter;
	Int otherRadius;
	getRadiusAndCenter(otherObj, otherRadius, otherCenter);

	Bool isCrusher = obj ? obj->getCrusherLevel() > 0 : false;

	m_zoneManager.setAllPassable();

	Bool centerInCell;
	Int radius;
	getRadiusAndCenter(obj, radius, centerInCell);

	DEBUG_ASSERTCRASH(m_openList.empty() && m_closedList.empty(), ("Dangling lists."));

	// determine start cell
	ICoord2D startCellNdx;
	Coord3D startPos = *obj->getPosition();
	if (!centerInCell) {
		startPos.x += PATHFIND_CELL_SIZE_F*0.5f;
		startPos.y += PATHFIND_CELL_SIZE_F*0.5f;
	}
	worldToCell(&startPos, &startCellNdx);
	PathfindCell *parentCell = getClippedCell( obj->getLayer(), obj->getPosition() );
	if (!parentCell)
		return nullptr;

	if (!obj->getAIUpdateInterface()) // shouldn't happen, but can't move it without an ai.
		return nullptr; 

	const LocomotorSet& locomotorSet = obj->getAIUpdateInterface()->getLocomotorSet();

	m_isTunneling = false;
	if (validMovementPosition( isCrusher, locomotorSet.getValidSurfaces(), parentCell ) == false) {
		m_isTunneling = true; // We can't move from our current location.  So relax the constraints.
	}

	TCheckMovementInfo info;
	info.cell = startCellNdx;
	info.layer = obj->getLayer();
	info.centerInCell = centerInCell;
	info.radius = radius;
	info.considerTransient = false;
	info.acceptableSurfaces = locomotorSet.getValidSurfaces();
	if (!checkForMovement(obj, info) || info.enemyFixed) {
		m_isTunneling = true; // We can't move from our current location.  So relax the constraints.
	}

	if (!parentCell->allocateInfo(startCellNdx)) {
		return nullptr;
	}
	parentCell->startPathfind(nullptr);

	// initialize "open" list to contain start cell
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		m_openList.reset(parentCell);
	}
	else
#endif
	{
		m_openList.reset();
		parentCell->putOnSortedOpenList(m_openList);
	}

	// "closed" list is initially empty
	m_closedList.reset();

	//
	// Continue search until "open" list is empty, or
	// until goal is found.
	//

	Real boxHalfWidth = radius*PATHFIND_CELL_SIZE_F - (PATHFIND_CELL_SIZE_F/4.0f);
	if (centerInCell) boxHalfWidth+=PATHFIND_CELL_SIZE_F/2;
	boxHalfWidth += otherRadius*PATHFIND_CELL_SIZE_F;
	if (otherCenter) boxHalfWidth+=PATHFIND_CELL_SIZE_F/2;

	while( !m_openList.empty() )
	{
		// take head cell off of open list - it has lowest estimated total path cost
		parentCell = m_openList.getHead();
		parentCell->removeFromOpenList(m_openList);

		Region2D bounds;
		Coord3D cellCenter;
		adjustCoordToCell(parentCell->getXIndex(), parentCell->getYIndex(), centerInCell, cellCenter, parentCell->getLayer());
		bounds.lo.x = cellCenter.x-boxHalfWidth;
		bounds.lo.y = cellCenter.y-boxHalfWidth;
		bounds.hi.x = cellCenter.x+boxHalfWidth;
		bounds.hi.y = cellCenter.y+boxHalfWidth;
		PathNode *node;
		Bool overlap = false;

		for( node = pathToAvoid->getFirstNode(); node && node->getNextOptimized(); node = node->getNextOptimized() )	{
			Coord2D start, end;
			start.x = node->getPosition()->x;
			start.y = node->getPosition()->y;
			end.x = node->getNextOptimized()->getPosition()->x;
			end.y = node->getNextOptimized()->getPosition()->y;
			if (LineInRegion(&start, &end, &bounds)) {
				overlap = true;
				break;
			}
		}

		if (!overlap && pathToAvoid2) {
			for( node = pathToAvoid2->getFirstNode(); node && node->getNextOptimized(); node = node->getNextOptimized() )	{
				Coord2D start, end;
				start.x = node->getPosition()->x;
				start.y = node->getPosition()->y;
				end.x = node->getNextOptimized()->getPosition()->x;
				end.y = node->getNextOptimized()->getPosition()->y;
				if (LineInRegion(&start, &end, &bounds)) {
					overlap = true;
					break;
				}
			}
		}
		if (!overlap) {
			if (startCellNdx.x == parentCell->getXIndex() && startCellNdx.y == parentCell->getYIndex()) {
				// we didn't move. Always move at least 1 cell. jba.
				overlap = true;
			}
		}
		///@todo - Adjust cost intersecting path - closer to front is more expensive. jba.
		if (!overlap && checkDestination(obj, parentCell->getXIndex(), parentCell->getYIndex(),
				parentCell->getLayer(), radius, centerInCell)) {
			// success - found a path to the goal
			if (false && TheGlobalData->m_debugAI)
				debugShowSearch(true);
			m_isTunneling = false;
			// construct and return path
			Path *newPath = buildActualPath( obj, locomotorSet.getValidSurfaces(), obj->getPosition(), parentCell, centerInCell, false);
#if RETAIL_COMPATIBLE_PATHFINDING
			if (!s_useFixedPathfinding) {
				parentCell->releaseInfo();
				cleanOpenAndClosedLists();
			}
			else
#endif
			{
				cleanOpenAndClosedLists();
				parentCell->releaseInfo();
			}
			return newPath;
		}
		// put parent cell onto closed list - its evaluation is finished
		parentCell->putOnClosedList( m_closedList );

		// Check to see if we can change layers in this cell.
		checkChangeLayers(parentCell);

		examineNeighboringCells(parentCell, nullptr, locomotorSet, isHuman, centerInCell, radius, startCellNdx, obj, NO_ATTACK);

	}

#if defined(RTS_DEBUG)
	debugShowSearch(true);
#endif

	DEBUG_LOG(("%d getMoveAwayFromPath pathfind failed --", TheGameLogic->getFrame()));
	DEBUG_LOG(("Unit '%s', time %f", obj->getTemplate()->getName().str(), (::GetTickCount()-startTimeMS)/1000.0f));

	m_isTunneling = false;
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		cleanOpenAndClosedLists();
	}
	else
#endif
	{
		cleanOpenAndClosedLists();
		parentCell->releaseInfo();
	}
	return nullptr;
}


/** Patch to the exiting path from the current position, either because we became blocked,
  or because we had to move off the path to avoid other units. */
Path *Pathfinder::patchPath( const Object *obj, const LocomotorSet& locomotorSet,
		Path *originalPath, Bool blocked )
{
	//CRCDEBUG_LOG(("Pathfinder::patchPath()"));
#ifdef DEBUG_LOGGING
	Int startTimeMS = ::GetTickCount();
#endif
	if (originalPath==nullptr) return nullptr;
	Bool centerInCell;
	Int radius;
	getRadiusAndCenter(obj, radius, centerInCell);
	Bool isHuman = true;
	if (obj && obj->getControllingPlayer() && (obj->getControllingPlayer()->getPlayerType()==PLAYER_COMPUTER)) {
		isHuman = false; // computer gets to cheat.
	}

	m_zoneManager.setAllPassable();

	DEBUG_ASSERTCRASH(m_openList.empty() && m_closedList.empty(), ("Dangling lists."));

	enum {CELL_LIMIT = 2000}; // max cells to examine.
	Int cellCount = 0;

	Coord3D currentPosition = *obj->getPosition();

	// determine start cell
	ICoord2D startCellNdx;
	Coord3D startPos = *obj->getPosition();
	if (!centerInCell) {
		startPos.x += PATHFIND_CELL_SIZE_F*0.5f;
		startPos.y += PATHFIND_CELL_SIZE_F*0.5f;
	}
	worldToCell(&startPos, &startCellNdx);
	//worldToCell(obj->getPosition(), &startCellNdx);
	PathfindCell *parentCell = getClippedCell( obj->getLayer(), &currentPosition);
	if (parentCell == nullptr)
		return nullptr;
	if (!obj->getAIUpdateInterface()) {
		return nullptr; // shouldn't happen, but can't move it without an ai.
	}

	m_isTunneling = false;

	if (!parentCell->allocateInfo(startCellNdx)) {
		return nullptr;
	}
	parentCell->startPathfind( nullptr);

	// initialize "open" list to contain start cell
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		m_openList.reset(parentCell);
	}
	else
#endif
	{
		m_openList.reset();
		parentCell->putOnSortedOpenList(m_openList);
	}

	// "closed" list is initially empty
	m_closedList.reset();

	//
	// Continue search until "open" list is empty, or
	// until goal is found.
	//

#if defined(RTS_DEBUG)
	extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);
	if (TheGlobalData->m_debugAI)
	{
		RGBColor color;
		color.setFromInt(0);
		addIcon(nullptr, 0,0,color);
	}
#endif

	PathNode *startNode;
	Coord3D goalPos = *originalPath->getLastNode()->getPosition();
	Real goalDeltaSqr = sqr(goalPos.x-currentPosition.x) + sqr(goalPos.y - currentPosition.y);
	for( startNode = originalPath->getLastNode(); startNode != originalPath->getFirstNode(); startNode = startNode->getPrevious() )	{
		ICoord2D cellCoord;
		worldToCell(startNode->getPosition(), &cellCoord);
		TCheckMovementInfo info;
		info.cell = cellCoord;
		info.layer = startNode->getLayer();
		info.centerInCell = centerInCell;
		info.radius = radius;
		info.considerTransient = blocked;
		info.acceptableSurfaces = locomotorSet.getValidSurfaces();
#if defined(RTS_DEBUG)
		if (TheGlobalData->m_debugAI) {
			RGBColor color;
			color.setFromInt(0);
			color.green = 1;
			addIcon(startNode->getPosition(), PATHFIND_CELL_SIZE_F*0.5f, 100, color);
		}
#endif
		Int dx = cellCoord.x-startCellNdx.x;
		Int dy = cellCoord.y-startCellNdx.y;
		if (dx<-2 || dx>2) info.considerTransient = false;
		if (dy<-2 || dy>2) info.considerTransient = false;
		if (!checkForMovement(obj, info, false)) {
			break;
		}
		if (info.allyFixedCount || info.enemyFixed) {
			break;	// Don't patch through cells that are occupied.
		}
		Real curSqr = sqr(startNode->getPosition()->x-currentPosition.x) + sqr(startNode->getPosition()->y - currentPosition.y);
		if (curSqr < goalDeltaSqr) {
			goalPos = *startNode->getPosition();
			goalDeltaSqr = curSqr;
		}

	}
	if (startNode == originalPath->getLastNode()) {
#if RETAIL_COMPATIBLE_PATHFINDING
		if (!s_useFixedPathfinding) {
			cleanOpenAndClosedLists();
		}
		else
#endif
		{
			parentCell->releaseInfo();
		}
		return nullptr; // no open nodes.
	}
	PathfindCell *candidateGoal;
	candidateGoal = getCell(LAYER_GROUND, &goalPos); // just using for cost estimates.
	ICoord2D goalCellNdx;
	if (!candidateGoal || worldToCell(&goalPos, &goalCellNdx)) {
#if RETAIL_COMPATIBLE_PATHFINDING
		if (!s_useFixedPathfinding) {
			cleanOpenAndClosedLists();
		}
		else
#endif
		{
			parentCell->releaseInfo();
		}
		return nullptr;
	}
	if (!candidateGoal->allocateInfo(goalCellNdx)) {
#if RETAIL_COMPATIBLE_PATHFINDING
		if (!s_useFixedPathfinding) {
			cleanOpenAndClosedLists();
		}
		else
#endif
		{
			parentCell->releaseInfo();
		}
		return nullptr;
	}

	PathfindGroundWindow neighbors;
	while( !m_openList.empty() )
	{
		// take head cell off of open list - it has lowest estimated total path cost
		parentCell = m_openList.getHead();
		parentCell->removeFromOpenList(m_openList);

		Coord3D cellCenter;
		adjustCoordToCell(parentCell->getXIndex(), parentCell->getYIndex(), centerInCell, cellCenter, parentCell->getLayer());
		PathNode *matchNode;
		Bool found = false;
		for( matchNode = originalPath->getLastNode(); matchNode != startNode; matchNode = matchNode->getPrevious() )	{
			if (cellCenter.x == matchNode->getPosition()->x && cellCenter.y == matchNode->getPosition()->y)	{
				found = true;
				break;
			}
		}
		if (found ) {
			// success - found a path to the goal
			if ( TheGlobalData->m_debugAI)
				debugShowSearch(true);
			m_isTunneling = false;
			// construct and return path
			Path *path = newInstance(Path);
			PathNode *node;
			for( node = originalPath->getLastNode(); node != matchNode; node = node->getPrevious() )	{
				path->prependNode(node->getPosition(), node->getLayer());
			}
			prependCells(path, obj->getPosition(), parentCell, centerInCell);

			// cleanup the path by checking line of sight
			path->optimize(obj, locomotorSet.getValidSurfaces(), blocked);
#if RETAIL_COMPATIBLE_PATHFINDING
			if (!s_useFixedPathfinding) {
				parentCell->releaseInfo();
				cleanOpenAndClosedLists();
				candidateGoal->releaseInfo();
			}
			else
#endif
			{
				cleanOpenAndClosedLists();
				parentCell->releaseInfo();
				candidateGoal->releaseInfo();
			}

			return path;
		}
		// put parent cell onto closed list - its evaluation is finished
		parentCell->putOnClosedList( m_closedList );

		if (cellCount < CELL_LIMIT) {
			// Check to see if we can change layers in this cell.
			checkChangeLayers(parentCell);
			cellCount += examineNeighboringCells(parentCell, nullptr, locomotorSet, isHuman, centerInCell, radius, startCellNdx, obj, NO_ATTACK, FALSE, nullptr, &neighbors);
		}
	}

	DEBUG_LOG(("%d patchPath Pathfind failed --", TheGameLogic->getFrame()));
	DEBUG_LOG(("Unit '%s', time %f", obj->getTemplate()->getName().str(), (::GetTickCount()-startTimeMS)/1000.0f));

#if defined(RTS_DEBUG)
	if (TheGlobalData->m_debugAI) {
		debugShowSearch(true);
	}
#endif
	m_isTunneling = false;
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		if (!candidateGoal->getOpen() && !candidateGoal->getClosed())
		{
			// Not on one of the lists 
			candidateGoal->releaseInfo();
		}
		cleanOpenAndClosedLists();
	}
	else
#endif
	{
		cleanOpenAndClosedLists();
		parentCell->releaseInfo();
		candidateGoal->releaseInfo();
	}
	return nullptr;
}


/** Find a short, valid path to a location that obj can attack victim from.  */
Path *Pathfinder::findAttackPath( const Object *obj, const LocomotorSet& locomotorSet, const Coord3D *from,
		const Object *victim, const Coord3D* victimPos, const Weapon *weapon )
{
	if (!m_isMapReady)
		return nullptr; // Should always be ok.

	Bool isCrusher = obj ? obj->getCrusherLevel() > 0 : false;
	Int radius;
	Bool centerInCell;
	getRadiusAndCenter(obj, radius, centerInCell);

	// Quick check:  See if moving couple of cells towards the victim will work.
	{
		Coord3D curPos = *obj->getPosition();
		Coord3D goalPos = victim?*victim->getPosition():*victimPos;
		Coord3D delta;
		delta.set(goalPos.x-curPos.x, goalPos.y-curPos.y, 0);
		delta.normalize();
		delta.x *= PATHFIND_CELL_SIZE_F;
		delta.y *= PATHFIND_CELL_SIZE_F;
		Int i;
		for (i=1; i<10; i++) {
			Coord3D testPos = curPos;
			testPos.x += delta.x*i*0.5f;
			testPos.y += delta.y*i*0.5f;

			ICoord2D cellNdx;
			worldToCell(&testPos, &cellNdx);
			PathfindCell *aCell = getCell(obj->getLayer(), cellNdx.x, cellNdx.y);
			if (!aCell)
				break;

			if (!validMovementPosition(isCrusher, locomotorSet.getValidSurfaces(), aCell))
				break;

			if (!checkDestination(obj, cellNdx.x, cellNdx.y, obj->getLayer(), radius, centerInCell))
				break;

			if (!weapon->isGoalPosWithinAttackRange(obj, &testPos, victim, victimPos))
				continue;

			if (isAttackViewBlockedByObstacle(obj, testPos, victim, *victimPos))
				continue;

			// return path.
			Path *path = newInstance(Path);
			path->prependNode( &testPos, obj->getLayer() );
			path->prependNode( &curPos, obj->getLayer() );
			path->getFirstNode()->setNextOptimized(path->getFirstNode()->getNext());
			if (TheGlobalData->m_debugAI==AI_DEBUG_PATHS) {
				setDebugPath(path);
			}
			return path;
		}
	}

	const Int ATTACK_CELL_LIMIT = 2500; // this is a rather expensive operation, so limit the search.

	Bool isHuman = true;
	if (obj && obj->getControllingPlayer() && (obj->getControllingPlayer()->getPlayerType()==PLAYER_COMPUTER)) {
		isHuman = false; // computer gets to cheat.
	}
	m_zoneManager.clearPassableFlags();
	Path *hPat = findClosestHierarchicalPath(isHuman, locomotorSet, from, victimPos, isCrusher);
	if (hPat) {
		deleteInstance(hPat);
	}	else {
		m_zoneManager.setAllPassable();
	}

	Int cellCount = 0;

	DEBUG_ASSERTCRASH(m_openList.empty() && m_closedList.empty(), ("Dangling lists."));

	Int attackDistance = weapon->getAttackDistance(obj, victim, victimPos);
	attackDistance += 3*PATHFIND_CELL_SIZE;

		// determine start cell
	ICoord2D startCellNdx;
	Coord3D objPos = *obj->getPosition();
	// since worldtocell truncates, add.
	if (centerInCell) {
		objPos.x += PATHFIND_CELL_SIZE_F/2.0f;
		objPos.y += PATHFIND_CELL_SIZE_F/2.0f;
	}

	if (!obj->getAIUpdateInterface()) // shouldn't happen, but can't move without an ai.
		return nullptr;

	worldToCell(&objPos, &startCellNdx);
	PathfindCell *parentCell = getClippedCell( obj->getLayer(), &objPos );
	if (!parentCell)
		return nullptr;

	if (!parentCell->allocateInfo(startCellNdx))
		return nullptr;

	const PathfindCell *startCell = parentCell;
	parentCell->startPathfind(nullptr);

	// determine start cell
	ICoord2D victimCellNdx;
	worldToCell(victim ? victim->getPosition() : victimPos, &victimCellNdx);

	// determine goal cell
	PathfindCell *goalCell = getCell( LAYER_GROUND, victimCellNdx.x, victimCellNdx.y );
	if (!goalCell) {
		parentCell->releaseInfo();
		return nullptr;
	}

	if (!goalCell->allocateInfo(victimCellNdx)) {
		parentCell->releaseInfo();
		return nullptr;
	}

	// initialize "open" list to contain start cell
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		m_openList.reset(parentCell);
	}
	else
#endif
	{
		m_openList.reset();
		parentCell->putOnSortedOpenList(m_openList);
	}

	// "closed" list is initially empty
	m_closedList.reset();

	//
	// Continue search until "open" list is empty, or
	// until goal is found.
	//

	PathfindCell *closestCell = nullptr;
	Real closestDistanceSqr = FLT_MAX;
	Bool checkLOS = false;
	if (!victim) {
		checkLOS = true;
	}
	if (victim && !victim->isSignificantlyAboveTerrain()) {
		checkLOS = true;
	}

	PathfindGroundWindow neighbors;
	while( !m_openList.empty() )
	{
		// take head cell off of open list - it has lowest estimated total path cost
		parentCell = m_openList.getHead();
		parentCell->removeFromOpenList(m_openList);

		Coord3D cellCenter;
		adjustCoordToCell(parentCell->getXIndex(), parentCell->getYIndex(), centerInCell, cellCenter, parentCell->getLayer());

		///@todo - Adjust cost intersecting path - closer to front is more expensive. jba.
		if (weapon->isGoalPosWithinAttackRange(obj, &cellCenter, victim, victimPos) &&
			checkDestination(obj, parentCell->getXIndex(), parentCell->getYIndex(),
				parentCell->getLayer(), radius, centerInCell)) {
			// check line of sight.
			Bool viewBlocked = false;
			if (checkLOS)
			{
				viewBlocked = isAttackViewBlockedByObstacle(obj, cellCenter, victim, *victimPos);
			}
			if (startCell == parentCell) {
				// We never want to accept our starting cell.
				// If we could attack from there, we wouldn't be calling
				// FindAttackPath.  Usually happens cause the cell is valid for attack, but
				// a point near the cell center isn't, and that happens to be where the
				// attacker is standing, and it's too close to move to.
				viewBlocked = true;
			} else {
				// If through some unfortunate rounding, we end up moving near ourselves,
				// don't want it.
				Coord3D cellPos;
				adjustCoordToCell(parentCell->getXIndex(), parentCell->getYIndex(), centerInCell, cellPos, parentCell->getLayer());
				Real dx = (cellPos.x - objPos.x);
				Real dy = (cellPos.y - objPos.y);
				if (sqr(dx) + sqr(dy) < sqr(PATHFIND_CELL_SIZE_F*0.5f)) {
					viewBlocked = true;
				}
			}
			if (!viewBlocked)
			{
				// success - found a path to the goal
				Bool show = TheGlobalData->m_debugAI;
	#ifdef INTENSE_DEBUG
				Int count = 0;
				PathfindCell *cur;
				for (cur = m_closedList.getHead(); cur; cur=cur->getNextOpen()) {
					count++;
				}
				if (count>1000) {
					show = true;
					DEBUG_LOG(("FAP cells %d obj %s %x", count, obj->getTemplate()->getName().str(), obj));
	#ifdef STATE_MACHINE_DEBUG
					if( obj->getAIUpdateInterface() )
					{
						DEBUG_LOG(("State %s",  obj->getAIUpdateInterface()->getCurrentStateName().str()));
					}
	#endif
					TheScriptEngine->AppendDebugMessage("Big Attack path", false);
				}
	#endif
				if (show)
					debugShowSearch(true);

#if !(RTS_GENERALS && RETAIL_COMPATIBLE_PATHFINDING)
				// put parent cell onto closed list - its evaluation is finished
				parentCell->putOnClosedList( m_closedList );

				if (obj->isKindOf(KINDOF_VEHICLE)) {
					// Strip backwards.
					PathfindCell *lastBlocked = nullptr;
					PathfindCell *cur = parentCell;
					Bool useLargeRadius = false;
					Int cellLimit = 12; // Magic number, yes I know - jba.   It is about 4 * size of an average vehicle width (3 cells) [8/15/2003]
					while (cur) {
						cellLimit--;
						if (cellLimit<0) {
							break;
						}
						TCheckMovementInfo info;
						info.cell.x = cur->getXIndex();
						info.cell.y = cur->getYIndex();
						info.layer = cur->getLayer();
						if (useLargeRadius) {
							info.centerInCell = centerInCell;
							info.radius = radius;
						} else {
							info.centerInCell = true;
							info.radius = 0;
						}
						info.considerTransient = false;
						info.acceptableSurfaces = locomotorSet.getValidSurfaces();
						PathfindCell	*cell = getCell(info.layer,info.cell.x,info.cell.y);
						Bool unitIdle = false;
						if (cell) {
							ObjectID posUnit = cell->getPosUnit();
							Object *unit = TheGameLogic->findObjectByID(posUnit);
							if (unit && unit->getAI() && unit->getAI()->isIdle()) {
								unitIdle = true;
							}
						}
						Bool checkMovement = checkForMovement(obj, info, false);
						Bool blockedByEnemy = info.enemyFixed;
						Bool blockedByAllies = info.allyFixedCount || info.allyGoal;
						if (unitIdle) {
							// If the unit present is idle, it doesn't block allies. [8/18/2003]
							blockedByAllies = false;
						}


						if (!checkMovement || blockedByEnemy || blockedByAllies) {
							lastBlocked = cur;
							useLargeRadius = true;
						} else {
							useLargeRadius = false;
						}
						cur = cur->getParentCell();
					}
					if (lastBlocked) {
						parentCell = lastBlocked;
						if (lastBlocked->getParentCell()) {
							parentCell = lastBlocked->getParentCell();
						}
					}
				}
#endif
				// construct and return path
				Path *path = buildActualPath( obj, locomotorSet.getValidSurfaces(), obj->getPosition(), parentCell, centerInCell, false);
#if RETAIL_COMPATIBLE_PATHFINDING
				if (!s_useFixedPathfinding) {
					if (goalCell->hasInfo() && !goalCell->getClosed() && !goalCell->getOpen()) {
						goalCell->releaseInfo();
					}
					cleanOpenAndClosedLists();
				}
				else
#endif
				{
					cleanOpenAndClosedLists();
					parentCell->releaseInfo();
					goalCell->releaseInfo();
				}
				return path;
			}
		}
		if (checkDestination(obj, parentCell->getXIndex(), parentCell->getYIndex(), parentCell->getLayer(), radius, centerInCell)) {
			if (validMovementPosition( isCrusher, locomotorSet.getValidSurfaces(), parentCell )) {
				Real dx = IABS(victimCellNdx.x-parentCell->getXIndex());
				Real dy = IABS(victimCellNdx.y-parentCell->getYIndex());
				Real distSqr = dx*dx+dy*dy;
				if (distSqr < closestDistanceSqr) {
					closestCell = parentCell;
					closestDistanceSqr = distSqr;
				}
			}
		}

		// put parent cell onto closed list - its evaluation is finished
		parentCell->putOnClosedList( m_closedList );

		if (cellCount < ATTACK_CELL_LIMIT) {
				// Check to see if we can change layers in this cell.
			checkChangeLayers(parentCell);
			cellCount += examineNeighboringCells(parentCell, goalCell, locomotorSet, isHuman, centerInCell,
				radius, startCellNdx, obj, attackDistance, FALSE, nullptr, &neighbors);
		}

	}

#ifdef INTENSE_DEBUG
	DEBUG_LOG(("obj %s %x", obj->getTemplate()->getName().str(), obj));
#ifdef STATE_MACHINE_DEBUG
	if( obj->getAIUpdateInterface() )
	{
		DEBUG_LOG(("State %s",  obj->getAIUpdateInterface()->getCurrentStateName().str()));
	}
#endif
	debugShowSearch(true);
	TheScriptEngine->AppendDebugMessage("Overflowed attack path", false);
#endif
#if 0
	if (closestCell) {
		// construct and return path
		Path *path = buildActualPath( obj, locomotorSet, obj->getPosition(), closestCell, centerInCell, false);
		cleanOpenAndClosedLists();
		return path;
	}
#if defined(RTS_DEBUG)
	DEBUG_LOG(("%d (%d cells) Attack Pathfind failed from (%f,%f) to (%f,%f) --", TheGameLogic->getFrame(), cellCount, from->x, from->y, victim->getPosition()->x, victim->getPosition()->y));
	DEBUG_LOG(("Unit '%s', attacking '%s' time %f", obj->getTemplate()->getName().str(),  victim->getTemplate()->getName().str(), (::GetTickCount()-startTimeMS)/1000.0f));
#endif
#endif
#ifdef DUMP_PERF_STATS
	TheGameLogic->incrementOverallFailedPathfinds();
#endif
	m_isTunneling = false;
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		if (goalCell->hasInfo() && !goalCell->getClosed() && !goalCell->getOpen()) {
			goalCell->releaseInfo();
		}
		cleanOpenAndClosedLists();
	}
	else
#endif
	{
		cleanOpenAndClosedLists();
		parentCell->releaseInfo();
		goalCell->releaseInfo();
	}
	return nullptr;
}

/** Find a short, valid path to a location that is safe from the repulsors.  */
Path *Pathfinder::findSafePath( const Object *obj, const LocomotorSet& locomotorSet,
		const Coord3D *from, const Coord3D* repulsorPos1, const Coord3D* repulsorPos2, Real repulsorRadius)
{
	//CRCDEBUG_LOG(("Pathfinder::findSafePath()"));
	if (m_isMapReady == false) return nullptr; // Should always be ok.
#if defined(RTS_DEBUG)
//	Int startTimeMS = ::GetTickCount();
#endif

	const Int MAX_CELLS = MAX_SAFE_PATH_CELL_COUNT; // this is a rather expensive operation, so limit the search.

	Bool centerInCell;
	Int radius;
	getRadiusAndCenter(obj, radius, centerInCell);
	Real repulsorDistSqr = repulsorRadius*repulsorRadius;
	Int cellCount = 0;
	Bool isHuman = true;
	if (obj && obj->getControllingPlayer() && (obj->getControllingPlayer()->getPlayerType()==PLAYER_COMPUTER)) {
		isHuman = false; // computer gets to cheat.
	}

	DEBUG_ASSERTCRASH(m_openList.empty() && m_closedList.empty(), ("Dangling lists."));
	// create unique "mark" values for open and closed cells for this pathfind invocation

	m_zoneManager.setAllPassable();
	// determine start cell
	ICoord2D startCellNdx;
	worldToCell(obj->getPosition(), &startCellNdx);
	PathfindCell *parentCell = getClippedCell( obj->getLayer(), obj->getPosition() );
	if (parentCell == nullptr)
		return nullptr;
	if (!obj->getAIUpdateInterface()) {
		return nullptr; // shouldn't happen, but can't move it without an ai.
	}
	if (!parentCell->allocateInfo(startCellNdx)) {
		return nullptr;
	}
	parentCell->startPathfind( nullptr);

	// initialize "open" list to contain start cell
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		m_openList.reset(parentCell);
	}
	else
#endif
	{
		m_openList.reset();
		parentCell->putOnSortedOpenList(m_openList);
	}

	// "closed" list is initially empty
	m_closedList.reset();

	//
	// Continue search until "open" list is empty, or
	// until goal is found.
	//

	Real farthestDistanceSqr = 0;

	while( !m_openList.empty() )
	{
		// take head cell off of open list - it has lowest estimated total path cost
		parentCell = m_openList.getHead();
		parentCell->removeFromOpenList(m_openList);

		Coord3D cellCenter;
		adjustCoordToCell(parentCell->getXIndex(), parentCell->getYIndex(), centerInCell, cellCenter, parentCell->getLayer());

		///@todo - Adjust cost intersecting path - closer to front is more expensive. jba.
		Real dx = cellCenter.x-repulsorPos1->x;
		Real dy = cellCenter.y-repulsorPos1->y;
		Bool ok = false;
		Real distSqr = dx*dx+dy*dy;
		dx = cellCenter.x-repulsorPos2->x;
		dy = cellCenter.y-repulsorPos2->y;
		Real distSqr2 = dx*dx+dy*dy;
		if (distSqr2<distSqr) {
			distSqr = distSqr2;
		}
		if (distSqr>repulsorDistSqr) {
			ok = true;
		}
		if (m_openList.empty() && cellCount>0) {
			ok = true; // exhausted the search space, just take the last cell.
		}
		if (distSqr > farthestDistanceSqr) {
			farthestDistanceSqr = distSqr;
			if (cellCount > MAX_CELLS) {
#ifdef INTENSE_DEBUG
				DEBUG_LOG(("Took intermediate path, dist %f, goal dist %f", sqrt(farthestDistanceSqr), repulsorRadius));
#endif
				ok = true; // Already a big search, just take this one.
			}
		}
		if ( ok &&
			checkDestination(obj, parentCell->getXIndex(), parentCell->getYIndex(),
				parentCell->getLayer(), radius, centerInCell)) {
			// success - found a path to the goal
			Bool show = TheGlobalData->m_debugAI;
#ifdef INTENSE_DEBUG
			Int count = 0;
			PathfindCell *cur;
			for (cur = m_closedList.getHead(); cur; cur=cur->getNextOpen()) {
				count++;
			}
			if (count>2000) {
				show = true;
				DEBUG_LOG(("cells %d obj %s %x", count, obj->getTemplate()->getName().str(), obj));
#ifdef STATE_MACHINE_DEBUG
				if( obj->getAIUpdateInterface() )
				{
					DEBUG_LOG(("State %s",  obj->getAIUpdateInterface()->getCurrentStateName().str()));
				}
#endif
				TheScriptEngine->AppendDebugMessage("Big Safe path", false);
			}
#endif
			if (show)
				debugShowSearch(true);
#if defined(RTS_DEBUG)
			//DEBUG_LOG(("Attack path took %d cells, %f sec", cellCount, (::GetTickCount()-startTimeMS)/1000.0f));
#endif
			// construct and return path
			Path *path = buildActualPath( obj, locomotorSet.getValidSurfaces(), obj->getPosition(), parentCell, centerInCell, false);
#if RETAIL_COMPATIBLE_PATHFINDING
			if (!s_useFixedPathfinding) {
				parentCell->releaseInfo();
				cleanOpenAndClosedLists();
			}
			else
#endif
			{
				cleanOpenAndClosedLists();
				parentCell->releaseInfo();
			}
			return path;
		}

		// put parent cell onto closed list - its evaluation is finished
		parentCell->putOnClosedList( m_closedList );

		// Check to see if we can change layers in this cell.
		checkChangeLayers(parentCell);

		cellCount += examineNeighboringCells(parentCell, nullptr, locomotorSet, isHuman, centerInCell, radius, startCellNdx, obj, NO_ATTACK);

	}

#ifdef INTENSE_DEBUG
	DEBUG_LOG(("obj %s %x count %d", obj->getTemplate()->getName().str(), obj, cellCount));
#ifdef STATE_MACHINE_DEBUG
	if( obj->getAIUpdateInterface() )
	{
		DEBUG_LOG(("State %s",  obj->getAIUpdateInterface()->getCurrentStateName().str()));
	}
#endif
	TheScriptEngine->AppendDebugMessage("Overflowed Safe path", false);
#endif
#if 0
#if defined(RTS_DEBUG)
	DEBUG_LOG(("%d (%d cells) Attack Pathfind failed from (%f,%f) to (%f,%f) --", TheGameLogic->getFrame(), cellCount, from->x, from->y, victim->getPosition()->x, victim->getPosition()->y));
	DEBUG_LOG(("Unit '%s', attacking '%s' time %f", obj->getTemplate()->getName().str(),  victim->getTemplate()->getName().str(), (::GetTickCount()-startTimeMS)/1000.0f));
#endif
#endif
#ifdef DUMP_PERF_STATS
	TheGameLogic->incrementOverallFailedPathfinds();
#endif
	m_isTunneling = false;
#if RETAIL_COMPATIBLE_PATHFINDING
	if (!s_useFixedPathfinding) {
		cleanOpenAndClosedLists();
	}
	else
#endif
	{
		cleanOpenAndClosedLists();
		parentCell->releaseInfo();
	}
	return nullptr;
}

//-----------------------------------------------------------------------------
void Pathfinder::crc( Xfer *xfer )
{
	CRCDEBUG_LOG(("Pathfinder::crc() on frame %d", TheGameLogic->getFrame()));
	CRCDEBUG_LOG(("beginning CRC: %8.8X", ((XferCRC *)xfer)->getCRC()));

	xfer->xferUser( &m_extent, sizeof(IRegion2D) );
	CRCDEBUG_LOG(("m_extent: %8.8X", ((XferCRC *)xfer)->getCRC()));

	xfer->xferBool( &m_isMapReady );
	CRCDEBUG_LOG(("m_isMapReady: %8.8X", ((XferCRC *)xfer)->getCRC()));
	xfer->xferBool( &m_isTunneling );
	CRCDEBUG_LOG(("m_isTunneling: %8.8X", ((XferCRC *)xfer)->getCRC()));

	Int obsolete1 = 0;
	xfer->xferInt( &obsolete1 );

	xfer->xferUser(&m_ignoreObstacleID, sizeof(ObjectID));
	CRCDEBUG_LOG(("m_ignoreObstacleID: %8.8X", ((XferCRC *)xfer)->getCRC()));

	xfer->xferUser(m_queuedPathfindRequests, sizeof(ObjectID)*PATHFIND_QUEUE_LEN);
	CRCDEBUG_LOG(("m_queuedPathfindRequests: %8.8X", ((XferCRC *)xfer)->getCRC()));
	xfer->xferInt(&m_queuePRHead);
	CRCDEBUG_LOG(("m_queuePRHead: %8.8X", ((XferCRC *)xfer)->getCRC()));
	xfer->xferInt(&m_queuePRTail);
	CRCDEBUG_LOG(("m_queuePRTail: %8.8X", ((XferCRC *)xfer)->getCRC()));

	xfer->xferInt(&m_numWallPieces);
	CRCDEBUG_LOG(("m_numWallPieces: %8.8X", ((XferCRC *)xfer)->getCRC()));

#if RETAIL_COMPATIBLE_CRC
	// TheSuperHackers @fix The original code effectively accessed m_numWallPieces 128 times,
	// because it used &m_wallPieces[MAX_WALL_PIECES] which is out-of-bounds and points to m_numWallPieces.
	static_assert(sizeof(Int) == sizeof(ObjectID), "Type sizes must be equal for correct xfer");

	for (Int i = 0; i < MAX_WALL_PIECES; ++i)
	{
		xfer->xferInt(&m_numWallPieces);
	}
#else
	xfer->xferUser(m_wallPieces, sizeof(m_wallPieces));
#endif

	CRCDEBUG_LOG(("m_wallPieces: %8.8X", ((XferCRC *)xfer)->getCRC()));

	xfer->xferReal(&m_wallHeight);
	CRCDEBUG_LOG(("m_wallHeight: %8.8X", ((XferCRC *)xfer)->getCRC()));
	xfer->xferInt(&m_cumulativeCellsAllocated);
	CRCDEBUG_LOG(("m_cumulativeCellsAllocated: %8.8X", ((XferCRC *)xfer)->getCRC()));

}

//-----------------------------------------------------------------------------
void Pathfinder::xfer( Xfer *xfer )
{

	// version
	XferVersion currentVersion = 1;
	XferVersion version = currentVersion;
	xfer->xferVersion( &version, currentVersion );

}

//-----------------------------------------------------------------------------
void Pathfinder::loadPostProcess()
{

}
