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

// FILE: W3DVolumetricShadow.cpp ///////////////////////////////////////////////////////////
//
// Real time shadow volume representations
//
// Author: Colin Day, January 2001
// Adapted for W3D: Mark Wilczynski October 2001
//
//
///////////////////////////////////////////////////////////////////////////////
///@todo: Must cap shadow volumes if we ever allow camera inside the volumes.
///@todo: Find better way to determine when shadow volumes need updating - lights move, objects move.

// SYSTEM INCLUDES ////////////////////////////////////////////////////////////
#include <algorithm>
#include <assert.h>
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
#include <stdint.h>
#include <xmmintrin.h>
#endif

// USER INCLUDES //////////////////////////////////////////////////////////////
#include "WWLib/always.h"
#include "GameClient/View.h"
#include "WW3D2/camera.h"
#include "WW3D2/light.h"
#include "WW3D2/nativew3dbuffercompat.h"
#include "WW3D2/dx8vertexbuffer.h"
#include "WW3D2/dx8indexbuffer.h"
#include "WW3D2/hlod.h"
#include "WW3D2/mesh.h"
#include "WW3D2/meshmdl.h"
#include "Lib/BaseType.h"
#include "Lib/FrameTimingDiagnostics.h"
#include "Lib/ShadowStreamReuseDiagnostics.h"
#include "Lib/ProducerCpuPhaseDiagnostics.h"
#if defined(_WIN64)
#include "Lib/NativePerformanceWin.h"
#endif
#include "W3DDevice/GameClient/HeightMap.h"
#include "Common/GlobalData.h"
#include "Common/DrawModule.h"
#include "W3DDevice/GameClient/W3DVolumetricShadow.h"
#include "W3DDevice/GameClient/W3DShadow.h"
#include "WW3D2/statistics.h"
#include "GameLogic/TerrainLogic.h"
#include "GameClient/Drawable.h"
#include "Renderer/RenderGameClient.h"
#include "Renderer/ShadowSecondPassUploadReusePolicy.h"
#include "ShadowPassWalk.h"
#if defined(_WIN64)
#include "Renderer/ShadowVolumeUploadBatch.h"
#include "Renderer/ShadowResidentUpload.h"
#include "ImmutableShadowRun.h"
#include "ShadowCasterRun.h"
#include "ShadowCasterStream.h"
#include "ShadowCasterSeal.h"
#include "ShadowPackStream.h"
#include "ShadowVolumeLanes.h"
#include "Lib/ShadowAheadDiagnostics.h"
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#include "ShadowOverlapWindow.h"
#endif
#include "StaticShadowRun.h"
#include "Renderer/ShadowSilhouetteCache.h"
#endif
#ifdef USE_WWSHADE
#include "wwshade/shdmesh.h"
#include "wwshade/shdsubmesh.h"
#endif


// Global Variables and Functions /////////////////////////////////////////////

W3DVolumetricShadowManager	*TheW3DVolumetricShadowManager=nullptr;
extern const FrustumClass *shadowCameraFrustum;	//defined in W3DShadow.

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
void rts::ShadowOverlapWindow::Work::execute(JobContext &context)
{
	if (!context.isPhysicalWorkerExecution()) return;
	const auto transform = [](const float (&values)[12], const Page::Point &sun, Page::Point &local) {
		float rows[12];
		std::memcpy(rows, values, sizeof(rows));
		const Matrix3D world(rows);
		const Matrix4x4 objectToWorld(world);
		Matrix4x4 worldToObject;
		float determinant;
		if (!Matrix4x4::Inverse(&worldToObject, &determinant, &objectToWorld) ||
			!std::isfinite(determinant)) return false;
		const Vector3 light(sun.X, sun.Y, sun.Z);
		Vector3 result;
		Matrix4x4::Transform_Vector(worldToObject, light, &result);
		local = {result.X, result.Y, result.Z};
		return std::isfinite(local.X) && std::isfinite(local.Y) && std::isfinite(local.Z);
	};
	page.Run(index, first, end, transform, [&] { return context.isCancellationRequested(); });
}
#endif

///////////////////////////////////////////////////////////////////////////////
// DEFINITIONS ////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////

// when the change in angle from the object to the light source
// (represented in degrees in the first number below)
// is large enough the shadow info will be reconstructed
const Real cosAngleToCare = cos ((0.2 * PI) / 180.0);	//0.2 degree difference
#define MAX_SILHOUETTE_EDGES	1024	//maximum number of shadov volume sides or edges in silhoutte
#define	SHADOW_EXTRUSION_BUFFER	0.1f		//amount to extend shadow volume beyond what's required to hit ground.
#define AIRBORNE_UNIT_GROUND_DELTA 2.0f
#define MAX_SHADOW_LENGTH_SCALE_FACTOR	1.0f //amount shadow can extend beyond the objects normal bounding sphere
#define MAX_SHADOW_LENGTH_EXTRA_AIRBORNE_SCALE_FACTOR 1.5f	//scales MAX_SHADOW_LENGTH_SCALE_FACTOR a little more for flying units
#define MAX_EXTRUSION_LENGTH (512.0f*MAP_XY_FACTOR)	//maximum length of a shadow extrusion - assumed as 512x512 cell map for now.
#define MAX_SHADOW_EXTRUSION_UNDER_OBJECT_BEFORE_CLAMP	5.0f		//maximum amount that shadow can reach below object base (z-position) before we clamp it's length to reduce artifacts.
#define SHADOW_SAMPLING_INTERVAL (MAP_XY_FACTOR * 2.0f)				//stepsize along ray used to find lowest point on terrain within shadow's reach.
#define OVERHANGING_OBJECT_CLAMP_ANGLE	(80.0f/180.0f*PI)				//for objects that are right on a cliff edge, clamp light angle to cast a nearly vertical shadow.

//#define SV_DEBUG
//#define SV_DEBUG_BOUNDS

struct SHADOW_STATIC_VOLUME_VERTEX	//vertex structure submitted to the renderer
{
		float x,y,z;
};
#define SHADOW_STATIC_VOLUME_FVF	rts::render::GAME_VERTEX_XYZ

#ifdef SV_DEBUG	//in debug mode, dynamic shadows are rendered with random diffuse color
	struct SHADOW_DYNAMIC_VOLUME_VERTEX	//vertex structure submitted to the renderer
	{
			float x,y,z;
			DWORD diffuse;
	};
	#define SHADOW_DYNAMIC_VOLUME_FVF	(rts::render::GAME_VERTEX_XYZ | rts::render::GAME_VERTEX_DIFFUSE)
#else
	typedef struct SHADOW_STATIC_VOLUME_VERTEX	SHADOW_DYNAMIC_VOLUME_VERTEX;
	#define SHADOW_DYNAMIC_VOLUME_FVF	rts::render::GAME_VERTEX_XYZ
#endif

DX8VertexBufferClass *shadowVertexBufferOwner=nullptr;
DX8IndexBufferClass *shadowIndexBufferOwner=nullptr;
DX8VertexBufferClass *shadowVertexPageBuffers[rts::render::ShadowStreamPageMaximumCount]={0,0,0,0};
DX8IndexBufferClass *shadowIndexPageBuffers[rts::render::ShadowStreamPageMaximumCount]={0,0,0,0};
rts::render::ShadowStreamPageState shadowVertexPageStates[rts::render::ShadowStreamPageMaximumCount];
rts::render::ShadowStreamPageState shadowIndexPageStates[rts::render::ShadowStreamPageMaximumCount];
unsigned int shadowStreamPageCount=1;
int shadowVertexActivePage=-1;
int shadowIndexActivePage=-1;
unsigned int shadowPageUseSequence=0;
int nShadowVertsInBuf=0;	//cursor mirror for the currently selected vertex page
int nShadowStartBatchVertex=0;
int nShadowIndicesInBuf=0;	//cursor mirror for the currently selected index page
int nShadowStartBatchIndex=0;
int SHADOW_VERTEX_SIZE=4096;
int SHADOW_INDEX_SIZE=8192;

static unsigned int shadowUploadRenderEpoch=0;
#if defined(_WIN64)
static bool shadowSecondPassFrozen=false;
#if !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
using ResidentShadows = rts::render::ShadowResidentUpload<NATIVE_BUFFER_LOCK_DISCARD, NATIVE_BUFFER_LOCK_NO_OVERWRITE>;
static ResidentShadows residentShadows;
static const bool retainShadowUploads = []()
{
	char value[2];
	return GetEnvironmentVariableA("RTS_SHADOW_PERSISTENT_UPLOADS", value, sizeof(value)) == 1 && value[0] == '1';
}();
#endif
#endif
static void AdvanceShadowDiscardGeneration(unsigned int *generation)
{
	rts::render::AdvanceShadowStreamPageGeneration(generation);
}

static void BeginShadowUploadReuseRender()
{
	AdvanceShadowDiscardGeneration(&shadowUploadRenderEpoch);
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
	if (retainShadowUploads)
	{
		if (shadowUploadRenderEpoch == 1)
		{
			residentShadows.Clear();
			for (unsigned int i = 0; i < shadowStreamPageCount; ++i)
			{
				rts::render::InvalidateShadowStreamPageState(&shadowVertexPageStates[i]);
				rts::render::InvalidateShadowStreamPageState(&shadowIndexPageStates[i]);
			}
		}
		else residentShadows.Begin();
	}
#endif
	shadowVertexActivePage=-1;
	shadowIndexActivePage=-1;
	shadowPageUseSequence=0;
#if defined(_WIN64)
	shadowSecondPassFrozen=false;
#endif
}

#if defined(_WIN64)
static bool ShadowReuseSwitch(const char *name)
{
	char value[2];
	return GetEnvironmentVariableA(name, value, sizeof(value)) != 1 || value[0] != '0';
}
static rts::render::ShadowStreamReuseRow *shadowReuseStats=0;
// Bound only during a producer capture. As with the active stream pages,
// only the game producer accesses this pointer.
typedef rts::producer_cpu::ShadowRecord ShadowCounts;
static ShadowCounts *shadowCounts = nullptr;
#if !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
static const bool shadowReuseEnabled=ShadowReuseSwitch("RTS_SHADOW_UPLOAD_REUSE");
static const bool shadowUploadBatchingEnabled=ShadowReuseSwitch("RTS_SHADOW_UPLOAD_BATCHING");
static const bool shadowCompactCommandsEnabled=ShadowReuseSwitch("RTS_SHADOW_COMPACT_COMMANDS");
static const bool shadowPreparedVolumes=ShadowReuseSwitch("RTS_SHADOW_PREPARED_VOLUMES");
static const bool shadowWideUploads=ShadowReuseSwitch("RTS_SHADOW_WIDE_UPLOAD");
static const bool shadowReuseRunEnabled=ShadowReuseSwitch("RTS_SHADOW_REUSE_RUNS");
static const bool shadowDrawBatchingEnabled=shadowCompactCommandsEnabled &&
	ShadowReuseSwitch("RTS_SHADOW_DRAW_BATCHING");
static const bool shadowStaticBatchingEnabled=shadowDrawBatchingEnabled &&
	ShadowReuseSwitch("RTS_SHADOW_STATIC_BATCHING");
// Construct on first use. WinMain chooses the title defaults after
// static initialization, before any device can submit shadow work.
#if !defined(CNC3) && !defined(ASSUME_NEAR_LIGHTSOURCE) && (defined(_M_X64) || defined(__x86_64__))
#define RTS_W3D_DEFER_SHADOW_BOUNDS
static constexpr int ShadowWarmSlots = 12;
#endif
#if defined(_M_X64) || defined(__x86_64__)
static const bool shadowPreparedSecond = ShadowReuseSwitch("RTS_SHADOW_PREPARED_SECOND");
#endif
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
static const bool shadowLazyBounds = ShadowReuseSwitch("RTS_SHADOW_LAZY_BOUNDS");
#endif

struct ShadowSubmissionOptions
{
	const bool lanes = rts::render::shadow_lanes::Enabled();
	const bool requested = rts::performance::Enabled("RTS_SHADOW_STREAM");
	const bool immutable = [] (bool stream)
	{
		char value[2];
		const DWORD configured = GetEnvironmentVariableA("RTS_SHADOW_IMMUTABLE_RUNS", value, sizeof(value));
		return MAX_SHADOW_LIGHTS == 1 && shadowDrawBatchingEnabled && shadowPreparedVolumes &&
			shadowReuseEnabled && shadowReuseRunEnabled && !retainShadowUploads &&
			(configured == 1 ? value[0] == '1' : !configured && stream);
	}(requested);
	const bool stream = requested && immutable;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	const bool prep = MAX_SHADOW_LIGHTS == 1 && rts::performance::Enabled("RTS_SHADOW_PREP");
	const bool casterState = rts::performance::Enabled("RTS_CASTER_STATE");
	const bool pairedAxes = casterState && rts::performance::IsOne(std::getenv("RTS_CAST_PAIRED_AXES"));
	const rts::ShadowCasterOptions casters{lanes, [](const char *name) { return rts::performance::Enabled(name); }};
	// ShadowScope can also run for ordinary frame timing sessions.
	const bool casterLaneCounters = casters.lane && [] {
		char directory[MAX_PATH];
		const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", directory, sizeof(directory));
		return length && length < sizeof(directory);
	}();
	const bool world = rts::performance::Enabled("RTS_SHADOW_WORLD");
	const bool gather = prep && world && casterState && casters.gather;
	const bool retain = casters.epochs && casters.lane && casters.casterStream &&
		rts::animation::ShadowCasterEpoch::RetainEnabled();
	const bool visit = MAX_SHADOW_LIGHTS == 1 && shadowPreparedVolumes && shadowDrawBatchingEnabled &&
		shadowUploadBatchingEnabled && rts::performance::Enabled("RTS_SHADOW_VISIT");
	const bool captureVisits = visit || (lanes && immutable);
	const bool casterRuns = MAX_SHADOW_LIGHTS == 1 && shadowLazyBounds && shadowPreparedVolumes &&
		shadowDrawBatchingEnabled && shadowUploadBatchingEnabled &&
		rts::performance::Enabled("RTS_SHADOW_CASTER_RUNS");
	const bool absent = casterRuns && casterState && world && casters.absent;
	const bool chain = casterRuns && casterState && !retain && casters.chain;
	const bool mixedTail = casterRuns && casterState && casters.volumeLanes && casters.lane &&
		casters.casterStream && !chain && rts::performance::IsOne(std::getenv("RTS_CAST_MIXED_TAIL"));
	const bool fused = casterRuns && casterState && stream && casters.groups && casters.casterStream &&
		casters.volumeLanes && casters.lane && !chain && !retain && !mixedTail && !casters.page &&
		!casters.replay && !casters.reverse && !casters.translation &&
		rts::performance::IsOne(std::getenv("RTS_CAST_FUSED")) &&
		!rts::performance::IsOne(std::getenv("RTS_CAST_DIRECT")) &&
		!rts::performance::IsOne(std::getenv("RTS_CASTER_SLICE")) &&
		!rts::performance::IsOne(std::getenv("RTS_CASTER_SLICE_VERIFY"));
	// The live walk has no retained world or manifest. Keep the storage
	// if a separately requested unallocated-volume pilot needs it.
	const bool packRows = casters.packStream && !chain && !fused;
	const bool direct = packRows && casters.epochs && casters.casterStream && !casters.page &&
		rts::performance::IsOne(std::getenv("RTS_CAST_DIRECT"));
	// Keep the alternatives independent. Verification publishes only the
	// ordinary first and second pass and checks the proposed data in place.
	const bool sliceVerify = rts::performance::IsOne(std::getenv("RTS_CASTER_SLICE_VERIFY"));
	const bool slice = casterRuns && casterState && stream && shadowPreparedSecond && packRows &&
		casters.epochs && casters.casterStream && casters.lane && !casters.page &&
		!casters.replay && !casters.reverse && !direct &&
		(sliceVerify || rts::performance::IsOne(std::getenv("RTS_CASTER_SLICE")));
	// Verification only. Never change the selected preparation or replay path.
	const bool seal = casterLaneCounters && casterRuns && casterState && stream && shadowPreparedSecond &&
		packRows && casters.epochs && casters.casterStream && casters.volumeLanes && !retain &&
		!casters.page && !casters.replay && !casters.reverse && !casters.translation && !direct &&
		!mixedTail && !slice && !gather && !pairedAxes && !absent && !casters.outside &&
		rts::performance::IsOne(std::getenv("RTS_CAST_SEAL"));
	const bool packStorage = packRows || absent || casters.outside;
#endif
};

static const ShadowSubmissionOptions &ShadowOptions()
{
	static const ShadowSubmissionOptions options;
	return options;
}

static rts::ShadowLaneStats firstLanes, secondLanes, staticLanes;

static void ReportShadowLanes()
{
	if (!ShadowOptions().lanes || !(firstLanes.runs || secondLanes.runs || staticLanes.runs)) return;
	char dir[MAX_PATH], path[MAX_PATH + 96];
	const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
	if (length && length < sizeof(dir))
	{
		const int n = _snprintf(path, sizeof(path), "%s\\shadow-lanes-%lu-%lu.csv",
			dir, GetCurrentProcessId(), GetTickCount());
		if (n > 0 && n < static_cast<int>(sizeof(path)))
			if (FILE *file = fopen(path, "wx"))
			{
				fprintf(file, "pass,runs,borrowed_draws,promoted_pins,task_visit_hits\n");
				auto row = [&](const char *pass, const rts::ShadowLaneStats &stats)
				{
					fprintf(file, "%s,%llu,%llu,%llu,%llu\n", pass, stats.runs, stats.draws,
						stats.promoted, stats.proven);
				};
				row("dynamic_first", firstLanes);
				row("dynamic_second", secondLanes);
				row("static", staticLanes);
				fclose(file);
			}
	}
	firstLanes = secondLanes = staticLanes = {};
}

#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
struct CasterSealCapture : rts::ShadowCasterSealProbe<rts::ImmutableShadowSnapshot::VisitCapacity>
{
	unsigned char frustum[sizeof(FrustumClass)];
	bool returning = false;
	unsigned short reverseVisits[rts::render::ImmutableShadowGeometry::MaxDraws];

	bool CurrentCamera() const
	{
		return shadowCameraFrustum && !std::memcmp(frustum, shadowCameraFrustum, sizeof(frustum));
	}

	void Start(unsigned now, unsigned frame)
	{
		Begin(now, frame, CurrentCamera());
		std::memcpy(frustum, shadowCameraFrustum, sizeof(frustum));
		returning = false;
		std::memset(reverseVisits, 0, sizeof(reverseVisits));
	}

	static long long Clock()
	{
		LARGE_INTEGER ticks;
		return QueryPerformanceCounter(&ticks) ? ticks.QuadPart : 0LL;
	}
};

// Same producer and lifetime as the prepared plan. No caster borrows or pins.
static CasterSealCapture sealCapture{};

static void ReportCasterSeals()
{
	if (!ShadowOptions().seal || !sealCapture.row) return;
	char dir[MAX_PATH], path[MAX_PATH + 96];
	const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
	if (!length || length >= sizeof(dir)) return;
	const int n = _snprintf(path, sizeof(path), "%s\\caster-seal-%lu-%lu.csv",
		dir, GetCurrentProcessId(), GetTickCount());
	if (n <= 0 || n >= static_cast<int>(sizeof(path))) return;
	if (FILE *file = fopen(path, "wx"))
	{
		LARGE_INTEGER frequency{};
		QueryPerformanceFrequency(&frequency);
		fprintf(file, "repeat,frequency,displays,dynamic_draws,manifest_attempts,groups,draws,"
			"no_generation,certified,invalid,cold,changed,exact_groups,exact_draws,camera_changed,"
			"first_groups,both_groups,both_draws,multi_groups,palette_splits,admission_mismatches,"
			"manifest_qpc,exact_qpc,both_qpc,probe_qpc\n");
		for (int i = 0; i < 2; ++i)
		{
			const auto &s = sealCapture.rows[i];
			fprintf(file, "%d,%lld,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
				"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
				i, frequency.QuadPart, s.displays, s.dynamic, s.attempts, s.groups, s.draws,
				s.unavailable, s.certified, s.invalid, s.cold, s.changed, s.exact, s.exactDraws,
				s.camera, s.first, s.both, s.bothDraws, s.multi, s.split, s.mismatch,
				s.blockTicks, s.exactTicks, s.bothTicks, s.probeTicks);
		}
		fclose(file);
	}
	for (auto &s : sealCapture.rows) s = {};
	sealCapture.row = nullptr;
}

struct CasterSliceStats
{
	unsigned long long seeds = 0, exact = 0, firstDraws = 0, firstChecks = 0, badFirst = 0;
	unsigned long long returns = 0, returnDraws = 0, secondChecks = 0, badSecond = 0, misses = 0;
};
static CasterSliceStats sliceStats;

static void ReportCasterSlices()
{
	if (!ShadowOptions().slice || !ShadowOptions().casterLaneCounters) return;
	char dir[MAX_PATH], path[MAX_PATH + 96];
	const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
	if (length && length < sizeof(dir))
	{
		const int n = _snprintf(path, sizeof(path), "%s\\caster-slices-%lu-%lu.csv",
			dir, GetCurrentProcessId(), GetTickCount());
		if (n > 0 && n < static_cast<int>(sizeof(path)))
			if (FILE *file = fopen(path, "wx"))
			{
				const auto &s = sliceStats;
				fprintf(file, "verify,seeds,exact_groups,first_draws,first_checks,first_mismatches,"
					"return_spans,return_draws,second_checks,second_mismatches,return_misses\n");
				fprintf(file, "%d,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
					ShadowOptions().sliceVerify ? 1 : 0, s.seeds, s.exact, s.firstDraws,
					s.firstChecks, s.badFirst, s.returns, s.returnDraws, s.secondChecks, s.badSecond, s.misses);
				fclose(file);
			}
	}
	sliceStats = {};
}

struct CasterGroupStats
{
	unsigned long long attempts = 0, groups = 0, draws = 0, partial = 0, declined = 0;
};
static CasterGroupStats groupStats;

static void ReportCasterGroups()
{
	if (!ShadowOptions().casters.groups || !groupStats.attempts) return;
	char dir[MAX_PATH], path[MAX_PATH + 96];
	const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
	if (length && length < sizeof(dir))
	{
		const int n = _snprintf(path, sizeof(path), "%s\\caster-groups-%lu-%lu.csv",
			dir, GetCurrentProcessId(), GetTickCount());
		if (n > 0 && n < static_cast<int>(sizeof(path)))
			if (FILE *file = fopen(path, "wx"))
			{
				fprintf(file, "attempts,complete_groups,group_draws,partial_leaves,declined_leaves\n");
				fprintf(file, "%llu,%llu,%llu,%llu,%llu\n", groupStats.attempts, groupStats.groups,
					groupStats.draws, groupStats.partial, groupStats.declined);
				fclose(file);
			}
	}
	groupStats = {};
}

struct VolumeStreamStats
{
	unsigned long long eligible = 0, skipped = 0, seeded = 0, advanced = 0;
};
static VolumeStreamStats streamStats;

static void ReportVolumeStream()
{
	if (!ShadowOptions().casters.volumeStream || !streamStats.eligible) return;
	char dir[MAX_PATH], path[MAX_PATH + 96];
	const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
	if (length && length < sizeof(dir))
	{
		const int n = _snprintf(path, sizeof(path), "%s\\volume-stream-%lu-%lu.csv",
			dir, GetCurrentProcessId(), GetTickCount());
		if (n > 0 && n < static_cast<int>(sizeof(path)))
			if (FILE *file = fopen(path, "wx"))
			{
				fprintf(file, "eligible_leaves,geometry_skips,stream_seeds,stream_advances\n");
				fprintf(file, "%llu,%llu,%llu,%llu\n", streamStats.eligible, streamStats.skipped,
					streamStats.seeded, streamStats.advanced);
				fclose(file);
			}
	}
	streamStats = {};
}

struct CasterEpochStats
{
	unsigned long long seeded = 0, probes = 0, unavailable = 0, cold = 0, changed = 0, same = 0;
	unsigned long long rejected = 0, retagged = 0, accepted = 0, draws = 0;
	unsigned long long retained = 0, worldOnly = 0, retainedDraws = 0;
	unsigned long long pageProbes = 0, pages = 0, pageDraws = 0, pageExact = 0, pageRestored = 0;
	unsigned long long replayRanges = 0, replayCurrent = 0, replayLookups = 0, replayDraws = 0, replayRevoked = 0;
	unsigned long long returnAttempts = 0, returnSpans = 0, returnDraws = 0;
	unsigned long long direct = 0, directDraws = 0, directExact = 0;
};
static CasterEpochStats casterEpochStats;

static void ReportCasterEpochs()
{
	if (!ShadowOptions().casters.epochs ||
		!(casterEpochStats.probes || casterEpochStats.seeded || casterEpochStats.replayLookups ||
		  casterEpochStats.returnAttempts)) return;
	char dir[MAX_PATH], path[MAX_PATH + 96];
	const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
	if (length && length < sizeof(dir))
	{
		const int n = _snprintf(path, sizeof(path), "%s\\caster-epochs-%lu-%lu.csv",
			dir, GetCurrentProcessId(), GetTickCount());
		if (n > 0 && n < static_cast<int>(sizeof(path)))
			if (FILE *file = fopen(path, "wx"))
			{
				const auto &s = casterEpochStats;
				fprintf(file, "seeded,probes,no_current,no_previous,changed,same,rejected,retagged,accepted_casters,accepted_draws,"
					"retained_casters,world_only,retained_draws,page_probes,pages,page_draws,page_exact,page_restored,"
					"replay_ranges,replay_current,replay_lookups,replay_draws,replay_revoked,return_attempts,return_spans,return_draws,"
					"direct_casters,direct_draws,direct_exact\n");
				fprintf(file, "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
					"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
					s.seeded, s.probes, s.unavailable, s.cold, s.changed, s.same, s.rejected, s.retagged, s.accepted, s.draws,
					s.retained, s.worldOnly, s.retainedDraws, s.pageProbes, s.pages, s.pageDraws, s.pageExact, s.pageRestored,
					s.replayRanges, s.replayCurrent, s.replayLookups, s.replayDraws, s.replayRevoked,
					s.returnAttempts, s.returnSpans, s.returnDraws, s.direct, s.directDraws, s.directExact);
				fclose(file);
			}
	}
	casterEpochStats = {};
}

struct CasterLaneStats
{
	unsigned long long probes = 0, projected = 0, rejected = 0;
	unsigned long long moving = 0, draws = 0, refreshed = 0;
	unsigned long long unbuilt = 0, cachedOutside = 0, projectedOutside = 0;
	unsigned long long cellProbes = 0, cellOutside = 0;
	unsigned long long absentRuns = 0, absentComplete = 0, absentExact = 0, absentSphere = 0, absentProjected = 0;
	unsigned long long chainAttempts = 0, chains = 0, chainDraws = 0, chainStatic = 0;
	unsigned long long mixed = 0, advanced = 0, seeded = 0;
	unsigned long long reverseAttempts = 0, reverseSpans = 0, reverseMulti = 0, reverseCaptured = 0;
	unsigned long long paired = 0, changed = 0, retried = 0, directRebuilds = 0;
	unsigned long long fusedAttempts = 0, fusedCasters = 0, fusedDraws = 0, fusedPartial = 0, fusedMisses = 0;
};
static CasterLaneStats casterLaneStats;

static void ReportCasterLane()
{
	if (!(casterLaneStats.probes || casterLaneStats.unbuilt || casterLaneStats.mixed ||
		casterLaneStats.absentRuns || casterLaneStats.chainAttempts || casterLaneStats.reverseAttempts ||
		casterLaneStats.paired || casterLaneStats.fusedAttempts)) return;
	char dir[MAX_PATH], path[MAX_PATH + 96];
	const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
	if (length && length < sizeof(dir))
	{
		const int n = _snprintf(path, sizeof(path), "%s\\caster-lane-%lu-%lu.csv",
			dir, GetCurrentProcessId(), GetTickCount());
		if (n > 0 && n < static_cast<int>(sizeof(path)))
			if (FILE *file = fopen(path, "wx"))
			{
				const auto &s = casterLaneStats;
				fprintf(file, "pose_walks,live_projections,projection_rejects,moving_casters,moving_draws,refreshed_rows,"
					"unbuilt,cached_outside,projected_outside,mixed_eligible,mixed_advances,mixed_seeds,"
					"cell_probes,cell_outside,absent_runs,absent_complete,absent_exact,absent_sphere,absent_projected,"
					"chain_attempts,chains,chain_draws,chain_static,"
					"reverse_attempts,reverse_spans,reverse_multi_spans,reverse_captured,"
					"paired_checks,paired_changed,paired_retry,paired_direct_rebuilds");
				if (s.fusedAttempts)
					fprintf(file, ",fused_attempts,fused_casters,fused_draws,fused_partial_draws,fused_count_misses");
				fputc('\n', file);
				fprintf(file, "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
					"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu",
					s.probes, s.projected, s.rejected, s.moving, s.draws, s.refreshed,
					s.unbuilt, s.cachedOutside, s.projectedOutside, s.mixed, s.advanced, s.seeded,
					s.cellProbes, s.cellOutside, s.absentRuns, s.absentComplete,
					s.absentExact, s.absentSphere, s.absentProjected,
					s.chainAttempts, s.chains, s.chainDraws, s.chainStatic,
					s.reverseAttempts, s.reverseSpans, s.reverseMulti, s.reverseCaptured,
					s.paired, s.changed, s.retried, s.directRebuilds);
				if (s.fusedAttempts)
					fprintf(file, ",%llu,%llu,%llu,%llu,%llu", s.fusedAttempts, s.fusedCasters,
						s.fusedDraws, s.fusedPartial, s.fusedMisses);
				fputc('\n', file);
				fclose(file);
			}
	}
	casterLaneStats = {};
}

struct CasterBlockStats
{
	unsigned long long attempts = 0, seeded = 0, current = 0, hits = 0, draws = 0;
	unsigned long long space = 0, binding = 0, pose = 0, owner = 0, declined = 0;
};
static CasterBlockStats blockStats;

static void ReportCasterBlocks()
{
	if (!ShadowOptions().casters.blocks || !blockStats.attempts) return;
	char dir[MAX_PATH], path[MAX_PATH + 96];
	const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
	if (length && length < sizeof(dir))
	{
		const int n = _snprintf(path, sizeof(path), "%s\\caster-blocks-%lu-%lu.csv",
			dir, GetCurrentProcessId(), GetTickCount());
		if (n > 0 && n < static_cast<int>(sizeof(path)))
			if (FILE *file = fopen(path, "wx"))
			{
				fprintf(file, "attempts,seeds,current,hit_casters,hit_draws,space_misses,binding_misses,pose_misses,owner_misses,declined\n");
				fprintf(file, "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
					blockStats.attempts, blockStats.seeded, blockStats.current, blockStats.hits, blockStats.draws,
					blockStats.space, blockStats.binding, blockStats.pose, blockStats.owner, blockStats.declined);
				fclose(file);
			}
	}
	blockStats = {};
}

struct PackedCasterStats
{
	unsigned long long candidates = 0, projections = 0, captured = 0, renewed = 0;
};
static PackedCasterStats packedCasterStats;

static void ReportPackedCasters()
{
	if (!ShadowOptions().casters.packStream || !packedCasterStats.candidates) return;
	char dir[MAX_PATH], path[MAX_PATH + 96];
	const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
	if (length && length < sizeof(dir))
	{
		const int n = _snprintf(path, sizeof(path), "%s\\shadow-pack-stream-%lu-%lu.csv",
			dir, GetCurrentProcessId(), GetTickCount());
		if (n > 0 && n < static_cast<int>(sizeof(path)))
			if (FILE *file = fopen(path, "wx"))
			{
				fprintf(file, "candidate_leaves,matched_projections,clean_publications,renewed_visits\n");
				fprintf(file, "%llu,%llu,%llu,%llu\n", packedCasterStats.candidates, packedCasterStats.projections,
					packedCasterStats.captured, packedCasterStats.renewed);
				fclose(file);
			}
	}
	packedCasterStats = {};
}

struct VolumePackStats
{
	unsigned long long attempts = 0, packed = 0, shared = 0, invalid = 0, missing = 0, retainedIndexBytes = 0;

	void Record(rts::ImmutableShadowSnapshot::PackResult result, int triangles)
	{
		using Result = rts::ImmutableShadowSnapshot::PackResult;
		++attempts;
		switch (result)
		{
			case Result::Packed:
				++packed;
				retainedIndexBytes += triangles * 3U * sizeof(UnsignedShort);
				break;
			case Result::Shared: ++shared; break;
			case Result::Invalid: ++invalid; break;
			case Result::Missing: ++missing; break;
		}
	}
};
static VolumePackStats packStats;

static void ReportVolumePack()
{
	if (!ShadowOptions().casters.volumePack || !packStats.attempts) return;
	char dir[MAX_PATH], path[MAX_PATH + 96];
	const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
	if (length && length < sizeof(dir))
	{
		const int n = _snprintf(path, sizeof(path), "%s\\volume-pack-%lu-%lu.csv",
			dir, GetCurrentProcessId(), GetTickCount());
		if (n > 0 && n < static_cast<int>(sizeof(path)))
			if (FILE *file = fopen(path, "wx"))
			{
				fprintf(file, "attempts,packed,shared,invalid,missing,retained_index_bytes\n");
				fprintf(file, "%llu,%llu,%llu,%llu,%llu,%llu\n", packStats.attempts, packStats.packed,
					packStats.shared, packStats.invalid, packStats.missing, packStats.retainedIndexBytes);
				fclose(file);
			}
	}
	packStats = {};
}

struct CasterStreamStats
{
	unsigned long long cleanCasters = 0, cleanDraws = 0, packed = 0, restored = 0;
	unsigned long long unbuilt = 0, matched = 0, rejected = 0;
};
static CasterStreamStats casterStats;
static rts::ShadowCasterSpheres<4096> casterSpheres;

static void ReportCasterStream()
{
	if (!ShadowOptions().casters.casterStream || !(casterStats.packed || casterStats.unbuilt)) return;
	char dir[MAX_PATH], path[MAX_PATH + 96];
	const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
	if (length && length < sizeof(dir))
	{
		const int n = _snprintf(path, sizeof(path), "%s\\caster-stream-%lu-%lu.csv",
			dir, GetCurrentProcessId(), GetTickCount());
		if (n > 0 && n < static_cast<int>(sizeof(path)))
			if (FILE *file = fopen(path, "wx"))
			{
				fprintf(file, "clean_casters,clean_draws,packed_draws,restored_draws,unbuilt,sphere_hits,sphere_rejects\n");
				fprintf(file, "%llu,%llu,%llu,%llu,%llu,%llu,%llu\n", casterStats.cleanCasters, casterStats.cleanDraws,
					casterStats.packed, casterStats.restored, casterStats.unbuilt, casterStats.matched, casterStats.rejected);
				fclose(file);
			}
	}
	casterStats = {};
}

struct VolumeLaneStats
{
	unsigned long long casters = 0, slowLeaves = 0, resumedLeaves = 0;
};
static VolumeLaneStats volumeStats;

static void ReportVolumeLanes()
{
	if (!ShadowOptions().casters.volumeLanes || !volumeStats.casters) return;
	char dir[MAX_PATH], path[MAX_PATH + 96];
	const DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
	if (length && length < sizeof(dir))
	{
		const int n = _snprintf(path, sizeof(path), "%s\\volume-lanes-%lu-%lu.csv",
			dir, GetCurrentProcessId(), GetTickCount());
		if (n > 0 && n < static_cast<int>(sizeof(path)))
			if (FILE *file = fopen(path, "wx"))
			{
				fprintf(file, "casters,slow_leaves,resumed_leaves\n");
				fprintf(file, "%llu,%llu,%llu\n", volumeStats.casters, volumeStats.slowLeaves,
					volumeStats.resumedLeaves);
				fclose(file);
			}
	}
	volumeStats = {};
}
#endif

#else
static const bool shadowReuseEnabled=false;
#endif
static const bool shadowSilhouetteCacheEnabled=ShadowReuseSwitch("RTS_SHADOW_SILHOUETTE_CACHE");
#if !defined(DO_TERRAIN_SHADOW_VOLUMES) && !defined(RECORD_SHADOW_STRIP_STATS)
static const bool shadowStripCacheEnabled=ShadowReuseSwitch("RTS_SHADOW_RETAIN_STRIPS");
static const bool shadowPackedStripTips = [] {
	char value[2];
	return GetEnvironmentVariableA("RTS_SHADOW_FACES", value, sizeof(value)) == 1 && value[0] == '1';
}();
#endif
static const bool shadowArenaEnabled=ShadowReuseSwitch("RTS_SHADOW_UPLOAD_ARENA");
static const bool shadowMultiPageEnabled=ShadowReuseSwitch("RTS_SHADOW_MULTIPAGE_ARENA");

static void InitializeShadowUploadReuseQuery(
	rts::render::ShadowSecondPassUploadReuseQuery *query,
	const void *task,
	const void *geometry,
	const Matrix3D *transform,
	unsigned int geometryRevision,
	unsigned int vertexCount,
	unsigned int indexCount,
	const rts::render::ShadowStreamPageState *vertexPage,
	const rts::render::ShadowStreamPageState *indexPage)
{
	query->task=task;
	query->geometry=geometry;
	for (unsigned int row=0; row<3; ++row)
		for (unsigned int column=0; column<4; ++column)
			query->transform[row*4+column]=(*transform)[row][column];
	query->geometryRevision=geometryRevision;
	query->secondPassFrozen=shadowSecondPassFrozen;
	query->vertexBuffer=vertexPage != 0 ? vertexPage->owner : 0;
	query->indexBuffer=indexPage != 0 ? indexPage->owner : 0;
	query->renderEpoch=shadowUploadRenderEpoch;
	query->vertexDiscardGeneration=vertexPage != 0 ? vertexPage->discardGeneration : 0;
	query->indexDiscardGeneration=indexPage != 0 ? indexPage->discardGeneration : 0;
	query->vertexCount=vertexCount;
	query->indexCount=indexCount;
	query->vertexCapacity=static_cast<unsigned int>(SHADOW_VERTEX_SIZE);
	query->indexCapacity=static_cast<unsigned int>(SHADOW_INDEX_SIZE);
	query->vertexCursor=vertexPage != 0 && vertexPage->usedThisEpoch &&
		vertexPage->renderEpoch==shadowUploadRenderEpoch ? vertexPage->cursor : 0;
	query->indexCursor=indexPage != 0 && indexPage->usedThisEpoch &&
		indexPage->renderEpoch==shadowUploadRenderEpoch ? indexPage->cursor : 0;
}

#endif

static unsigned int NextShadowPageUseSequence()
{
	++shadowPageUseSequence;
	if (shadowPageUseSequence == 0)
		++shadowPageUseSequence;
	return shadowPageUseSequence;
}

static int FindShadowVertexPage(const void *owner)
{
	if (owner == 0)
		return -1;
	for (unsigned int i=0; i<shadowStreamPageCount; ++i)
		if (shadowVertexPageStates[i].owner==owner && shadowVertexPageBuffers[i]==owner)
			return static_cast<int>(i);
	return -1;
}

static int FindShadowIndexPage(const void *owner)
{
	if (owner == 0)
		return -1;
	for (unsigned int i=0; i<shadowStreamPageCount; ++i)
		if (shadowIndexPageStates[i].owner==owner && shadowIndexPageBuffers[i]==owner)
			return static_cast<int>(i);
	return -1;
}

static bool ShadowStreamPagePoolReady()
{
	if (shadowStreamPageCount==0 ||
		shadowStreamPageCount>rts::render::ShadowStreamPageMaximumCount)
		return false;
	for (unsigned int i=0; i<shadowStreamPageCount; ++i)
		if (shadowVertexPageBuffers[i]==0 || shadowIndexPageBuffers[i]==0 ||
			shadowVertexPageStates[i].owner!=shadowVertexPageBuffers[i] ||
			shadowIndexPageStates[i].owner!=shadowIndexPageBuffers[i])
			return false;
	return true;
}

using ShadowPages = rts::ShadowStreamPages<DX8VertexBufferClass, DX8IndexBufferClass,
	rts::render::ShadowStreamPageMaximumCount>;

static void ReleaseShadowStreamPageBuffers()
{
	ShadowPages old;
	old.Exchange(shadowVertexPageBuffers, shadowIndexPageBuffers);
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
	if (retainShadowUploads) residentShadows.Clear();
#endif
	for (unsigned int i=0; i<rts::render::ShadowStreamPageMaximumCount; ++i)
	{
		rts::render::ReleaseShadowStreamPageState(&shadowIndexPageStates[i]);
		rts::render::ReleaseShadowStreamPageState(&shadowVertexPageStates[i]);
	}
	shadowStreamPageCount=0;
	shadowVertexActivePage=-1;
	shadowIndexActivePage=-1;
	shadowVertexBufferOwner=0;
	shadowIndexBufferOwner=0;
}

static void ResetVolumetricStreamAfterUploadFailure()
{
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
	if (retainShadowUploads) residentShadows.Clear();
#endif
#if defined(_WIN64)
	if (shadowReuseStats) ++shadowReuseStats->failures;
	if (shadowCounts) ++shadowCounts->values[ShadowCounts::UploadFailures];
#endif
	rts::render::Invalidate_Native_W3D_Stream_Cursors(nShadowVertsInBuf,
		nShadowIndicesInBuf, nShadowStartBatchVertex, nShadowStartBatchIndex);
	shadowVertexActivePage=-1;
	shadowIndexActivePage=-1;
	for (unsigned int i=0; i<rts::render::ShadowStreamPageMaximumCount; ++i)
	{
		rts::render::InvalidateShadowStreamPageState(&shadowVertexPageStates[i]);
		rts::render::InvalidateShadowStreamPageState(&shadowIndexPageStates[i]);
	}
}

//Rough bounding box around visible portion of the terrain
//useful for quick culling
static Real bcX;
static Real bcY;
static Real bcZ;
static Real beX;
static Real beY;
static Real beZ;

static DX8VertexBufferClass *lastActiveVertexBuffer=nullptr;

/** A simple structure to hold random geometry (vertices, polygons, etc.).  We'll use this
* to store shadow volumes. */
struct Geometry
{
#if defined(_WIN64)
	rts::render::ShadowStripMask stripMask;
	rts::ImmutableShadowSnapshot snapshot;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	void WarmForUpdate() const
	{
		_mm_prefetch(reinterpret_cast<const char *>(&snapshot), _MM_HINT_T0);
		_mm_prefetch(reinterpret_cast<const char *>(&m_flags), _MM_HINT_T0);
		_mm_prefetch(reinterpret_cast<const char *>(&m_visibleState), _MM_HINT_T0);
	}
#endif
#endif
	enum VisibleState {
		STATE_UNKNOWN = CollisionMath::BOTH,
		STATE_VISIBLE = CollisionMath::INSIDE,
		STATE_INVISIBLE = CollisionMath::OUTSIDE,
	};

	bool staticUploadPending;
	bool streamedStatic;
	Geometry() : staticUploadPending(false),streamedStatic(false),m_verts(nullptr),m_indices(nullptr),m_numPolygon(0),m_numVertex(0),
		m_numActivePolygon(0),m_numActiveVertex(0),m_flags(0) {}
	~Geometry() { Release();}

	Int Create( Int numVertices, Int numPolygons )
	{
#if defined(_WIN64)
		snapshot.Invalidate();
#endif
		if (numVertices)
			if((m_verts=NEW Vector3[numVertices]) == nullptr)
				return FALSE;
		if (numPolygons)
			if((m_indices=NEW UnsignedShort[numPolygons*3]) == nullptr)
				return FALSE;
		m_numPolygon=numPolygons;
		m_numVertex=numVertices;
		m_numActivePolygon=0;
		m_numActiveVertex=0;
		return TRUE;
	}
	void Release()
	{
		staticUploadPending = false;
		streamedStatic = false;
#if defined(_WIN64)
		stripMask.Invalidate();
		snapshot.Invalidate();
#endif
		delete [] m_verts;
		m_verts=nullptr;

		delete [] m_indices;
		m_indices=nullptr;

		m_numActivePolygon=m_numPolygon=0;
		m_numActiveVertex=m_numVertex=0;
	}
	Int GetFlags () { return m_flags;}
	void SetFlags(Int flags)
	{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		snapshot.RevokeVisit();
#endif
		m_flags = flags;
	}
	Int GetNumPolygon () { return m_numPolygon;}
	Int GetNumVertex ()	{ return m_numVertex;}
	Int GetNumActivePolygon () { return m_numActivePolygon;}
	Int GetNumActiveVertex ()	{ return m_numActiveVertex;}
	Int SetNumActivePolygon(Int numPolygons)
	{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		snapshot.RevokeVisit();
#endif
		return m_numActivePolygon = numPolygons;
	}
	Int SetNumActiveVertex(Int numVertices)
	{
#if defined(_WIN64)
		// Static slot retirement clears counts even if the CPU Geometry
		// survives. Drop its mirror before the slot can be reassigned.
		if (!numVertices) snapshot.Invalidate();
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		else snapshot.RevokeVisit();
#endif
#endif
		return m_numActiveVertex = numVertices;
	}
	UnsignedShort *GetMutableIndexData() { return m_indices; }
	const UnsignedShort *GetIndexData() const { return m_indices; }
	UnsignedShort *GetPolygonIndex (long dwPolyId, short *psIndexList) const
	{
		*psIndexList++ = m_indices[dwPolyId*3];
		*psIndexList++ = m_indices[dwPolyId*3+1];
		*psIndexList++ = m_indices[dwPolyId*3+2];
		return &m_indices[dwPolyId];
	}
	Int SetPolygonIndex (long dwPolyId, short *psIndexList)
	{
		m_indices[dwPolyId*3]=psIndexList[0];
		m_indices[dwPolyId*3+1]=psIndexList[1];
		m_indices[dwPolyId*3+2]=psIndexList[2];
		return 3;
	}
	Vector3 *GetVertex (int dwVertId)
	{
		return &m_verts[dwVertId];
	}
	const Vector3 *SetVertex (int dwVertId, const Vector3 *pvVertex)
	{
		m_verts[dwVertId]=*pvVertex;
		return 	pvVertex;
	}
	///Find a vertex within given range
	Int	FindVertexInRange (Int start, Int end, Vector3 *pvVertex)
	{
		for (Int i=start; i<end; i++)
		{
			if ((m_verts[i]-*pvVertex).Length2() == 0)
				return i;
		}
		return -1;
	}

	AABoxClass &getBoundingBox() {return m_boundingBox;}
	void	setBoundingBox(const AABoxClass &box)	{m_boundingBox=box;}
	void	setBoundingSphere(const SphereClass &sphere) {m_boundingSphere=sphere;}
	SphereClass &getBoundingSphere() {return m_boundingSphere;}
	void	setVisibleState(VisibleState state)
	{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		if (state != STATE_VISIBLE && ShadowOptions().casters.volumeStream) snapshot.RevokeStream();
#endif
		m_visibleState=state;
	}
	VisibleState	getVisibleState() {return m_visibleState;}

private:
	Vector3	*m_verts;
	UnsignedShort *m_indices;
	Int m_numPolygon;
	Int m_numVertex;
	Int m_numActivePolygon;	///<number of polygons filled with valid data
	Int m_numActiveVertex;		///<number of vertices filled with valid data
	Int	m_flags;				///<geometry attribute flags - static vs. dynamic, etc.
	AABoxClass m_boundingBox;	///<object space bounding box of shadow volume
	SphereClass m_boundingSphere;	///<object space bounding sphere of shadow volume
	VisibleState	m_visibleState;		///<flag if this geometry was visible in this frame.
};

// CONST //////////////////////////////////////////////////////////////////////
const Int MAX_POLYGON_NEIGHBORS = 3;  // we use nothing but triangles for
																			// geometry polygons so we have at
																			// most 3 neighbors
const Int NO_NEIGHBOR = -1;  // entry value for neighbor when there isn't one

const Byte POLY_VISIBLE	  = 0x01;  // polygon is visible from light
const Byte POLY_PROCESSED = 0x02;  // this poly has been processed

// STRUCT /////////////////////////////////////////////////////////////////////

// NeighborEdge ---------------------------------------------------------------
typedef struct _NeighborEdge
{

	Short neighborIndex;  // index of polygon who is our neighbor, if there is
												// not a neighbor it contains NO_NEIGHBOR
	Short neighborEdgeIndex[ 2 ];  // the two vertex indices that represent the
																 // shared edge

} NeighborEdge;

// PolygonNeighbor ------------------------------------------------------------
struct  PolyNeighbor
{

	Short myIndex;  // our polygon index so we know who we are
	Byte status;  // status flags used when processing neighbors
	NeighborEdge neighbor[ MAX_POLYGON_NEIGHBORS ];

};

/**This class holds original mesh specific data and geometry.  The meshes stored in this
class have been cleaned to remove replicated vertices and also cache mesh data needed for
faster silhouette computation.  A model can contain many meshes for which we need to store
separate data so they can move relative to each other.*/
#if defined(_WIN64)
struct SharedShadowSilhouettes : rts::render::ShadowSilhouetteCache
{
	SharedShadowSilhouettes() : blocks(nullptr), table(0) {}
	~SharedShadowSilhouettes() { delete [] blocks; }

	rts::render::ShadowFaceBlock *blocks;
	unsigned int table;
};
#endif

class W3DShadowGeometryMesh
{
	//for the sake of speed, give direct access to classes that need this data.
	friend class W3DShadowGeometry;
	friend class W3DVolumetricShadow;
	friend struct StaticShadowWriter;

public:
	W3DShadowGeometryMesh();
#ifdef DO_TERRAIN_SHADOW_VOLUMES
	virtual
#endif
	~W3DShadowGeometryMesh();

	/// @todo: Cache/Store face normals someplace so they are not recomputed when lights move.
	const Vector3& GetPolygonNormal(long dwPolyNormId) const
	{
		WWASSERT(m_polygonNormals);
		return m_polygonNormals[dwPolyNormId];
	}
	int GetNumPolygon () const {return m_numPolygons;}
	/// given loaded geometry this builds the polygon neighbor information
	void buildPolygonNeighbors();
	void buildPolygonNormals()
	{
		if (!m_polygonNormals)
		{	//need to allocate storage
			Vector3 *tempVec = NEW Vector3[m_numPolygons];
			for (int i=0; i<m_numPolygons; i++)
			{
				buildPolygonNormal(i,&tempVec[i]);
			}
			m_polygonNormals = tempVec;
		}
	}
protected:
	Vector3 *buildPolygonNormal (long dwPolyNormId, Vector3 *pvNorm) const
	{
		if (m_polygonNormals)
			return &(*pvNorm=m_polygonNormals[dwPolyNormId]);
		short indexList[3];
//		Vector3 vertexList[3];
		//get vertex indices for this polygon
		GetPolygonIndex(dwPolyNormId,indexList);
		//get the vertices
//		GetVertex(indexList[0],&vertexList[0]);
//		GetVertex(indexList[1],&vertexList[1]);
//		GetVertex(indexList[2],&vertexList[2]);
		const Vector3& v0=GetVertex(indexList[0]);
		const Vector3& v1=GetVertex(indexList[1]);
		const Vector3& v2=GetVertex(indexList[2]);

		//compute triangle normal by crossing 2 edges
		Vector3 edge1=v1-v0;
		Vector3 edge2=v1-v2;
#ifdef ALLOW_TEMPORARIES
		*pvNorm=Vector3::Cross_Product(edge2,edge1);
		pvNorm->Normalize();
#else
		Vector3::Normalized_Cross_Product(edge2,edge1, pvNorm);
#endif
		return pvNorm;
	}

	/// creating and deleting storage for the polygon neighbors
	Bool allocateNeighbors( Int numPolys );
	void deleteNeighbors();

	// geometry shadow data access
	PolyNeighbor *GetPolyNeighbor( Int polyIndex );
	int GetNumVertex ()	const {	return m_numVerts;}
	///Get indices to the 3 vertices of this face.
#ifdef DO_TERRAIN_SHADOW_VOLUMES
	virtual
#endif
	void GetPolygonIndex (long dwPolyId, short *psIndexList) const
	{	const TriIndex *polyi=&m_polygons[dwPolyId];
		*psIndexList++ = m_parentVerts[polyi->I];
		*psIndexList++ = m_parentVerts[polyi->J];
		*psIndexList++ = m_parentVerts[polyi->K];
	}
#ifdef DO_TERRAIN_SHADOW_VOLUMES
	virtual
#endif
	const Vector3& GetVertex (int dwVertId) const
	{
		return m_verts[dwVertId];
	}

	MeshClass *m_mesh;	///< W3D mesh for this geometry
	Int m_meshRobjIndex;	///<index of this mesh within hlod robj
	const Vector3	*m_verts;		///<array of vertices
	Vector3	*m_polygonNormals;	///<array of face normals
	Int m_numVerts;	 ///< number of actual vertices after duplicates are removed.
	Int m_numPolygons; ///<number of polygons in source geometry
	const TriIndex	*m_polygons;	///<array of 3 vertex indices per face
	UnsignedShort *m_parentVerts;	///<array of parent vertex indices for each vertex.
	/// the neighbor info indexed by polygon id
	PolyNeighbor *m_polyNeighbors;
#if defined(_WIN64)
	SharedShadowSilhouettes *m_silhouettes;

	// Only ordinary rigid model geometry has immutable positions and
	// normals. The table is retired along with its neighbor cache.
	bool hasShadowFaces() const
	{
		return m_silhouettes && m_meshRobjIndex >= 0 && m_mesh && m_polyNeighbors && m_polygonNormals &&
			m_numPolyNeighbors == m_numPolygons && m_numPolygons >= 8 &&
			m_numPolygons <= rts::render::ShadowSilhouetteCache::MaxFaces;
	}

	void classifyShadowFaces(rts::render::ShadowStripMask &mask, const Vector3 &light)
	{
		SharedShadowSilhouettes *cache = m_silhouettes;
		if (!hasShadowFaces()) return;
		if (!cache->blocks)
		{
			// A fresh id even when the allocator recycles the previous
			// address. On exhaustion, new meshes use the ordinary builder.
			static unsigned int nextTable = 1;
			if (!nextTable) return;
			const int groups = (m_numPolygons + 3) / 4;
			cache->blocks = NEW rts::render::ShadowFaceBlock[groups];
			if (!cache->blocks) return;
			for (int i = 0; i < groups * 4; ++i)
			{
				// Fill unused lanes with a valid face. Classify masks out the tail.
				const int face = i < m_numPolygons ? i : 0;
				Short poly[3];
				GetPolygonIndex(face, poly);
				cache->blocks[i / 4].Set(i % 4, GetVertex(poly[0]), GetPolygonNormal(face));
			}
			cache->table = nextTable++;
		}
		mask.Classify(cache->table, cache->blocks, m_numPolygons, light);
	}
#endif
	Int m_numPolyNeighbors;  // length of m_polyNeighbors and the number of polygons
							 // in our current geometry.
	W3DShadowGeometry *m_parentGeometry; // mesh hierarchy containing this mesh.

};

#ifdef DO_TERRAIN_SHADOW_VOLUMES

//Custom version of W3DShadowGeometryMesh for meshes stored as heightmap
class W3DShadowGeometryHeightmapMesh : public W3DShadowGeometryMesh
{

public:
	virtual int GetPolygonIndex (long dwPolyId, short *psIndexList) const;
	virtual Vector3 *GetVertex (int dwVertId, Vector3 *pvVertex);
	W3DShadowGeometryHeightmapMesh() : m_patchOriginX(0),m_patchOriginY(0) { }
	void setPatchOrigin(Int x, Int y) {m_patchOriginX=x; m_patchOriginY=y;}
	void getPatchOrigin(Int *x, Int *y) {*x=m_patchOriginX; *y=m_patchOriginY;}
	void setPatchSize(Int size)	{m_width=size; m_numPolygons=(size-1)*(size-1)*2;}
	Int getPatchSize()	{return m_width;}

	protected:

		Int m_heightmapPitch;	///<width of full heightmap of which this mesh is a sub-rectangle
		Int m_width;			///<patch width
		Int m_patchOriginX;		///<location of patch within parent heightmap
		Int m_patchOriginY;		///<location of patch within parent heightmap
};

int W3DShadowGeometryHeightmapMesh::GetPolygonIndex (long dwPolyId, short *psIndexList) const
{
	//Find top left vertex of cell containing polygon
	WorldHeightMap *map=nullptr;
	if (TheTerrainRenderObject)
		map=TheTerrainRenderObject->getMap();
	if (!map)
		return 0;

	Int row=dwPolyId/((m_width-1)<<1);
	Int column=(dwPolyId>>1)-row*((m_width-1));

#ifdef FLIP_TRIANGLES
	UnsignedByte alpha[4];
	float UA[4], VA[4];
	Bool flipForBlend;
	map->getAlphaUVData(column+m_patchOriginX, row+m_patchOriginY, UA, VA, alpha, &flipForBlend);
	if (flipForBlend)
	{
		if (dwPolyId &1)
		{	psIndexList[0]=row*m_width+column+1;
			psIndexList[1]=(row+1)*m_width+column+1;
			psIndexList[2]=(row+1)*m_width+column;
		}
		else
		{	psIndexList[0]=row*m_width+column;
			psIndexList[1]=row*m_width+column+1;
			psIndexList[2]=(row+1)*m_width+column;
		}
	}
	else
#endif
	{	if (dwPolyId &1)
		{	psIndexList[0]=row*m_width+column;
			psIndexList[1]=row*m_width+column+1;
			psIndexList[2]=(row+1)*m_width+column+1;
		}
		else
		{	psIndexList[0]=row*m_width+column;
			psIndexList[1]=(row+1)*m_width+column+1;
			psIndexList[2]=(row+1)*m_width+column;
		}
	}

	return 3;
}

Vector3 *W3DShadowGeometryHeightmapMesh::GetVertex (int dwVertId, Vector3 *pvVertex)
{
	WorldHeightMap *map=nullptr;

	if (TheTerrainRenderObject)
		map=TheTerrainRenderObject->getMap();

	if (!map)
		return nullptr;

	Int row=dwVertId/m_width;
	Int column=dwVertId-row*m_width;

	UnsignedByte *data=map->getDataPtr();
	pvVertex->X=(m_patchOriginX+column)*MAP_XY_FACTOR;
	pvVertex->Y=(m_patchOriginY+row)*MAP_XY_FACTOR;
	pvVertex->Z=(Real)data[(m_patchOriginX+column)+(m_patchOriginY+row)*map->getXExtent()]*MAP_HEIGHT_SCALE;

	return pvVertex;
}

Bool isPatchShadowed(W3DShadowGeometryHeightmapMesh	*hm_mesh)
{
	WorldHeightMap *map=nullptr;
	Short poly[ 3 ];
	Vector3 vertex;
	Vector3 normal,lightVector;
	Int firstVisible=0;
	Int testVisible;

	if (TheTerrainRenderObject)
		map=TheTerrainRenderObject->getMap();

	if (!map)
		return FALSE;

	hm_mesh->buildPolygonNormal( 0, &normal );

	// get the vertex indices at this polygon
	hm_mesh->GetPolygonIndex( 0, poly, 3 );

	//
	// find out "lightVector" to this polygon
	//
	// since our light source could be very close to the object and that
	// would change the shadow we are going to say that the light vector
	// is from the light position to one of the vertices in the polygon.
	// To be more correct we should use the center of the polygon but
	// this is a good approximation ... an ever broader approximation that
	// we could use would be the object center
	//
	hm_mesh->GetVertex( poly[ 0 ], &vertex );
	lightVector= vertex - LightPosWorld[0];

	//
	// dot the light vector with the normal of the polygon to see if the
	// poly is visible from this location
	//
	if( Vector3::Dot_Product( lightVector, normal ) < 0.0f )
		firstVisible=1;

	for (Int i=1; i<hm_mesh->GetNumPolygon(); i++)
	{
		hm_mesh->buildPolygonNormal( i, &normal );

		// get the vertex indices at this polygon
		hm_mesh->GetPolygonIndex( i, poly, 3 );

		//
		// find out "lightVector" to this polygon
		//
		// since our light source could be very close to the object and that
		// would change the shadow we are going to say that the light vector
		// is from the light position to one of the vertices in the polygon.
		// To be more correct we should use the center of the polygon but
		// this is a good approximation ... an ever broader approximation that
		// we could use would be the object center
		//
		hm_mesh->GetVertex( poly[ 0 ], &vertex );
		lightVector= vertex - LightPosWorld[0];

		//
		// dot the light vector with the normal of the polygon to see if the
		// poly is visible from this location
		//
		testVisible=0;
		if( Vector3::Dot_Product( lightVector, normal ) < 0.0f )
			testVisible=1;

//		if (testVisible ^ firstVisible)
//			return TRUE;	//found polys facing different directions to sun, will cast shadow
		if (!testVisible)
			return TRUE;	//some part of mesh not facing light, so it could cast a shadow
	}
	return FALSE;
}

#define SV_MAX_TERRAIN_MESHES	16

static W3DShadowGeometryHeightmapMesh terrainMeshes[SV_MAX_TERRAIN_MESHES];
static Int numTerrainMeshes=0;

void W3DVolumetricShadowManager::loadTerrainShadows()
{
	WorldHeightMap *map=nullptr;
	Int patchSize=3;

	if (TheTerrainRenderObject)
		map=TheTerrainRenderObject->getMap();

	if (!map)
		return;

	for (Int y=0; y<map->getYExtent(); y += patchSize-1)
	{
		for (Int x=0; x<map->getXExtent(); x += patchSize-1)
		{
			W3DShadowGeometryHeightmapMesh	*hm_mesh=&terrainMeshes[numTerrainMeshes];
			hm_mesh->setPatchOrigin(x,y);
			hm_mesh->setPatchSize(patchSize);

			if(isPatchShadowed(hm_mesh))
			{	//some polygons in this patch cast shadows, need to generate a mesh
//				hm_mesh->buildPolygonNeighbors();
				numTerrainMeshes++;
			}
		}
	}

/*	W3DShadowGeometryHeightmapMesh	hm_mesh;
	short indexList[3];
	Vector3 vertexList[3];
*/
/*	W3DShadow *shadow = NEW W3DShadow;
	// add to our shadow list through the shadow next links
	shadow->m_next = m_shadowList;
	m_shadowList = shadow;
*/
}

#endif //DO_TERRAIN_SHADOW_VOLUMES

/** This class will wrap any shadow casting geometry with additional
data needed for efficient shadow volume generation.  The W3DVolumetricShadowManager
will allocate these structures and hash them for quick re-use on other
models sharing the same geometry.*/
class W3DShadowGeometry : public RefCountClass, public	HashableClass
{

	public:

		W3DShadowGeometry() : m_meshCount(0), m_numTotalsVerts(0) { };
		virtual ~W3DShadowGeometry() override { };

		virtual	const char * Get_Key() override { return m_namebuf;	}

		Int init (RenderObjClass *robj);
		Int initFromHLOD (RenderObjClass *robj);	///<initialize the geometry from a W3D HLOD object.
		Int initFromMesh (RenderObjClass *robj);///<initialize the geometry from a W3D Mesh object.

		const char *		Get_Name() const	{ return m_namebuf;}
		void				Set_Name(const char *name)
		{
			strlcpy(m_namebuf,name,sizeof(m_namebuf));
		}
		Int					getMeshCount()	{ return m_meshCount;}
		W3DShadowGeometryMesh	*getMesh(Int index)	{ return &m_meshList[index];}

#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		// Shared geometry fixes its slot numbers at load. The live model
		// pointers, visibility, transforms and hierarchy never enter this map.
		void sealCasterModels()
		{
			if (!ShadowOptions().casterState) return;
			for (int i = 0; i < m_meshCount && i < MAX_SHADOW_CASTER_MESHES; ++i)
				m_casterModels[i] = m_meshList[i].m_meshRobjIndex;
		}

		Int casterModel(Int index, bool compact) const
		{
			if (compact && index < m_meshCount) return m_casterModels[index];
			return m_meshList[index].m_meshRobjIndex;
		}
#endif
		Int casterModel(Int index) const
		{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
			return casterModel(index, ShadowOptions().casterState);
#else
			return m_meshList[index].m_meshRobjIndex;
#endif
		}


		int GetNumTotalVertex ()	{	return m_numTotalsVerts;}	///<total number of vertices in all meshes of this geometry

	private:

		char m_namebuf[2*W3D_NAME_LEN];	///<name of model hierarchy

		W3DShadowGeometryMesh m_meshList[MAX_SHADOW_CASTER_MESHES]; ///<collection of meshes for this geometry.
		Int m_meshCount;							///<number of meshes in hierarchy
		Int m_numTotalsVerts;						///<number of verts in entire hierarchy
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		Int m_casterModels[MAX_SHADOW_CASTER_MESHES];
#endif
};

#define MAX_SHADOW_VOLUME_VERTS 16384

Int W3DShadowGeometry::initFromHLOD(RenderObjClass *robj)
{
	HLodClass *hlod=(HLodClass *)robj;
	//locations of parent vertices inside the vertex array after duplicate
	//vertices are removed.
	UnsignedShort vertParent[MAX_SHADOW_VOLUME_VERTS];

	Int i,j,k,newVertexCount;

	Int top = hlod->Get_LOD_Count()-1;
	W3DShadowGeometryMesh *geomMesh=&m_meshList[m_meshCount];

	m_numTotalsVerts=0;

	for (i = 0; i < hlod->Get_Lod_Model_Count(top); i++)
	{
		if (hlod->Peek_Lod_Model(top,i) && hlod->Peek_Lod_Model(top,i)->Class_ID() == RenderObjClass::CLASSID_MESH)
		{
			DEBUG_ASSERTCRASH(m_meshCount < MAX_SHADOW_CASTER_MESHES, ("Too many shadow sub-meshes"));

			geomMesh->m_mesh = (MeshClass *)hlod->Peek_Lod_Model(top,i);
			geomMesh->m_meshRobjIndex=i;

//			if (!geomMesh->m_mesh->Peek_Model()->Get_Flag(MeshGeometryClass::CAST_SHADOW))
//				continue; // CNC3 (gth) Only cast shadows from meshes with the shadow flag ENABLED!

			if ((geomMesh->m_mesh->Is_Alpha() || geomMesh->m_mesh->Is_Translucent()) && !geomMesh->m_mesh->Peek_Model()->Get_Flag(MeshGeometryClass::CAST_SHADOW))
				continue; //transparent meshes that don't have forced shadows will not cast volumetric shadows
			// CNC3 (gth) skin meshes should never cast a volumetric shadow
			if (geomMesh->m_mesh->Peek_Model()->Get_Flag(MeshGeometryClass::SKIN))
				continue;

			MeshModelClass *mm = geomMesh->m_mesh->Peek_Model();
			geomMesh->m_numVerts=mm->Get_Vertex_Count();
			geomMesh->m_verts=mm->Get_Vertex_Array();
			geomMesh->m_numPolygons=mm->Get_Polygon_Count();
			geomMesh->m_polygons=mm->Get_Polygon_Array();

			if (geomMesh->m_numVerts > MAX_SHADOW_VOLUME_VERTS)
				return FALSE;	//too many vertices to process

			//reset index of all vertices
			memset(vertParent,0xffffffff,sizeof(vertParent));
			newVertexCount=geomMesh->m_numVerts;
			//Find all duplicated vertices.
			for (j=0; j<geomMesh->m_numVerts; j++)
			{
				if (vertParent[j] != 0xffff)
					continue;	//this vertex has already been processed

				const Vector3 *v_curr=&geomMesh->m_verts[j];

				for (k=j+1; k<geomMesh->m_numVerts; k++)
				{
					Vector3 len(*v_curr - geomMesh->m_verts[k]);
					if (len.Length2() == 0)
					{	//found duplicate vertex
						vertParent[k]=j;
						newVertexCount--;	//decrease total vertices since duplicate found.
					}
				}
				vertParent[j]=j;	//first instance of new vertex
			}
			geomMesh->m_parentVerts = NEW UnsignedShort[geomMesh->m_numVerts];
			memcpy(geomMesh->m_parentVerts,vertParent,sizeof(UnsignedShort)*geomMesh->m_numVerts);
			geomMesh->m_numVerts=newVertexCount;	//adjust actual vertex count to ignore duplicates
			m_numTotalsVerts += newVertexCount;
			geomMesh->m_parentGeometry = this;

			// build our neighboring polygon information
//			geomMesh->buildPolygonNeighbors();

			geomMesh++;
			m_meshCount++;
		}


#ifdef USE_WWSHADE //(cnc3)(gth) Support for ShaderMeshes!
// I'm coding this as a completely independent block rather than re-factoring the code above
// because it will probably save us pain in future merges.
		if (hlod->Peek_Lod_Model(top,i) && hlod->Peek_Lod_Model(top,i)->Class_ID() == RenderObjClass::CLASSID_SHDMESH)
		{
			DEBUG_ASSERTCRASH(m_meshCount < MAX_SHADOW_CASTER_MESHES, ("Too many shadow sub-meshes"));

			ShdMeshClass * shd_mesh = (ShdMeshClass *)hlod->Peek_Lod_Model(top,i);

			for (int sub_mesh_index=0; sub_mesh_index < shd_mesh->Get_Sub_Mesh_Count(); sub_mesh_index++) {
				ShdSubMeshClass * sub_mesh = shd_mesh->Peek_Sub_Mesh(sub_mesh_index);

				if (!sub_mesh->Get_Flag(MeshGeometryClass::CAST_SHADOW))
					continue; // CNC3 (gth) Only cast shadows from meshes with the shadow flag ENABLED!

				//transparent meshes that don't have forced shadows will not cast volumetric shadows
				if (shd_mesh->Is_Translucent() && !sub_mesh->Get_Flag(MeshGeometryClass::CAST_SHADOW))
					continue;

				// skin meshes should never cast a volumetric shadow
				if (sub_mesh->Get_Flag(MeshGeometryClass::SKIN))
					continue;

				geomMesh->m_mesh = nullptr; //hope this doesn't cause problems!
				geomMesh->m_meshRobjIndex=i;

				// Count the polygons and vertices
				geomMesh->m_numVerts = sub_mesh->Get_Vertex_Count();
				geomMesh->m_numPolygons = sub_mesh->Get_Polygon_Count();

				geomMesh->m_verts=sub_mesh->Get_Vertex_Array();
				geomMesh->m_polygons=sub_mesh->Get_Polygon_Array();

				if (geomMesh->m_numVerts > MAX_SHADOW_VOLUME_VERTS)
					return FALSE;	//too many vertices to process

				//reset index of all vertices
				memset(vertParent,0xffffffff,sizeof(vertParent));
				newVertexCount=geomMesh->m_numVerts;
				//Find all duplicated vertices.
				for (j=0; j<geomMesh->m_numVerts; j++)
				{
					if (vertParent[j] != 0xffff)
						continue;	//this vertex has already been processed

					const Vector3 *v_curr=&geomMesh->m_verts[j];

					for (k=j+1; k<geomMesh->m_numVerts; k++)
					{
						Vector3 len(*v_curr - geomMesh->m_verts[k]);
						if (len.Length2() == 0)
						{	//found duplicate vertex
							vertParent[k]=j;
							newVertexCount--;	//decrease total vertices since duplicate found.
						}
					}
					vertParent[j]=j;	//first instance of new vertex
				}
				geomMesh->m_parentVerts = new UnsignedShort[geomMesh->m_numVerts];
				memcpy(geomMesh->m_parentVerts,vertParent,sizeof(UnsignedShort)*geomMesh->m_numVerts);
				geomMesh->m_numVerts=newVertexCount;	//adjust actual vertex count to ignore duplicates
				m_numTotalsVerts += newVertexCount;
				geomMesh->m_parentGeometry = this;

				// build our neighboring polygon information
//				geomMesh->buildPolygonNeighbors();

				geomMesh++;
				m_meshCount++;

			}
		}
#endif //(cnc3)(gth) Support for ShaderMeshes!

	}

//	for (i = 0; i < AdditionalModels.Count(); i++) {
//		res |= AdditionalModels[i].Model->Cast_Ray(raytest);
//	}

	return m_meshCount != 0;
}

Int W3DShadowGeometry::initFromMesh(RenderObjClass *robj)
{
	//locations of parent vertices inside the vertex array after duplicate
	//vertices are removed.
	UnsignedShort vertParent[MAX_SHADOW_VOLUME_VERTS];

	Int j,k,newVertexCount;
	W3DShadowGeometryMesh *geomMesh=&m_meshList[m_meshCount];

	assert (m_meshCount < MAX_SHADOW_CASTER_MESHES);

	geomMesh->m_mesh = (MeshClass *)robj;
	geomMesh->m_meshRobjIndex = -1;	//robj is the mesh so no index needed.
	if (((geomMesh->m_mesh->Is_Alpha() || geomMesh->m_mesh->Is_Translucent()) && !geomMesh->m_mesh->Peek_Model()->Get_Flag(MeshGeometryClass::CAST_SHADOW)))
		return FALSE; //transparent meshes that don't have forced shadows will not cast volumetric shadows

	MeshModelClass *mm = geomMesh->m_mesh->Peek_Model();
	geomMesh->m_numVerts=mm->Get_Vertex_Count();
	geomMesh->m_verts=mm->Get_Vertex_Array();
	geomMesh->m_numPolygons=mm->Get_Polygon_Count();
	geomMesh->m_polygons=mm->Get_Polygon_Array();

	if (geomMesh->m_numVerts > MAX_SHADOW_VOLUME_VERTS)
		return FALSE;	//too many vertices to process

	//reset index of all vertices
	memset(vertParent,0xffffffff,sizeof(vertParent));
	newVertexCount=geomMesh->m_numVerts;
	//Find all duplicated vertices.
	for (j=0; j<geomMesh->m_numVerts; j++)
	{
		if (vertParent[j] != 0xffff)
			continue;	//this vertex has already been processed

		const Vector3 *v_curr=&geomMesh->m_verts[j];

		for (k=j+1; k<geomMesh->m_numVerts; k++)
		{
			Vector3 len(*v_curr - geomMesh->m_verts[k]);
			if (len.Length2() == 0)
			{	//found duplicate vertex
				vertParent[k]=j;
				newVertexCount--;	//decrease total vertices since duplicate found.
			}
		}
		vertParent[j]=j;	//first instance of new vertex
	}

	geomMesh->m_parentVerts = NEW UnsignedShort[geomMesh->m_numVerts];
	memcpy(geomMesh->m_parentVerts,vertParent,sizeof(UnsignedShort)*geomMesh->m_numVerts);
	geomMesh->m_numVerts=newVertexCount;	//adjust actual vertex count to ignore duplicates
	geomMesh->m_parentGeometry = this;

	m_meshCount=1;
	m_numTotalsVerts=newVertexCount;

	// build our neighboring polygon information
//	geomMesh->buildPolygonNeighbors();

	return TRUE;
}

Int W3DShadowGeometry::init(RenderObjClass *robj)
{
	return TRUE;
}

///////////////////////////////////////////////////////////////////////////////
// MEMBER DEFINITIONS /////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////

// W3DShadowGeometry =============================================================
// ============================================================================
W3DShadowGeometryMesh::W3DShadowGeometryMesh()
{
	// init polygon neighbor information
	m_polyNeighbors = nullptr;
	m_numPolyNeighbors = 0;
	m_parentVerts = nullptr;
	m_polygonNormals = nullptr;
#if defined(_WIN64)
	m_silhouettes = nullptr;
#endif
}

// ~W3DShadowGeometry ============================================================
// ============================================================================
W3DShadowGeometryMesh::~W3DShadowGeometryMesh()
{
	// remove our neighbor list information allocated
	deleteNeighbors();

	delete [] m_parentVerts;
	delete [] m_polygonNormals;

}

// GetPolyNeighbor ============================================================
// Return the poly neighbor structure at the given index
// ============================================================================
PolyNeighbor *W3DShadowGeometryMesh::GetPolyNeighbor( Int polyIndex )
{
if (!m_polyNeighbors) {
	buildPolygonNeighbors();
}

	// sanity
	if( polyIndex < 0 || polyIndex >= m_numPolyNeighbors )
	{

//		DBGPRINTF(( "Invalid neighbor index '%d'\n", polyIndex ));
		assert( 0 );
		return nullptr;

	}

	return &m_polyNeighbors[ polyIndex ];

}

// buildPolygonNeighbors ======================================================
// Whenever we set a new geometry we want to build some information about
// the faces in the new geometry so that we can efficiently traverse across
// the surface to neighboring polygons
// ============================================================================
void W3DShadowGeometryMesh::buildPolygonNeighbors()
{
#if defined(_WIN64)
	delete m_silhouettes;
	m_silhouettes = nullptr;
#endif
	Int numPolys;
	Int i, j;
	// Jani: Make sure we have polygon normals BEFORE we need them...
	buildPolygonNormals();

	// how many polygons are in our geometry
	numPolys = GetNumPolygon();

	//
	// if there are no polygons for this geometry then we should have no
	// neighbor information
	//
	if( numPolys == 0 )
	{

		//
		// if our geometry has somehow deformed and we used to have polygon
		// neighbor information we should delete it before we bail
		//
		if( m_numPolyNeighbors != 0 )
			deleteNeighbors();

		return;  // nothing to see here people, move along

	}

	//
	// in the event that this geometry can deform on the fly or we are
	// building our neighbor information for the very first time ...
	// if our current geometry has a different number of polygons than
	// we had previously calculated we need to delete and reallocate a
	// new storage space for the neighbor information
	//
	if( numPolys != m_numPolyNeighbors )
	{

		// delete the old neighbor storage
		deleteNeighbors();

		// allocate a new pool for neighbor information
		if( allocateNeighbors( numPolys ) == FALSE )
			return;

	}

	//
	// initialize all polygon neighbor information to none and assign our
	// own reference to myIndex so we know who we are
	//
	for( i = 0; i < m_numPolyNeighbors; i++ )
	{

		// assign our own identification
		m_polyNeighbors[ i ].myIndex = i;

		// assign our neighbors to none
		for( j = 0; j < MAX_POLYGON_NEIGHBORS; j++ )
			m_polyNeighbors[ i ].neighbor[ j ].neighborIndex = NO_NEIGHBOR;

	}

	// assign polygon data for each of our polygons
	for( i = 0; i < m_numPolyNeighbors; i++ )
	{
		Short poly[ 3 ];  // vertex indices for this polygon
		Short otherPoly[ 3 ];  // vertex indices for other polygon

		// get the indices of the three triangle points for this polygon
		GetPolygonIndex( i, poly );
		const Vector3& vNorm=GetPolygonNormal(i);

		// find the neighbors of this polygon
		for( j = 0; j < m_numPolyNeighbors; j++ )
		{
			Int a, b;
			Int index1, index2;
			Int index1Pos[2]; //positions of shared edge vertices in triangle list. (0,1 or 2)
			Int diff1,diff2;

			// ignore our own polygon
			if( i == j )
				continue;

			// get the vertex index information for this other polygon
			GetPolygonIndex( j, otherPoly );

			//
			// if 2 of the 3 vertex indices are the same then these polygons
			// are neighbors
			//
			//Also check if winding order of vertices on edge is opposite.
			//If vertices are in same order as our polygon, then it's
			//not a valid edge because the neighbor is flipped.

			index1 = -1;
			index2 = -1;
			for( a = 0; a < 3; a++ )
				for( b = 0; b < 3; b++ )
					if( poly[ a ] == otherPoly[ b ] )
					{

						if( index1 == -1 )
						{	index1 = poly[ a ];  // record matching index1
							index1Pos[0]=a;
							index1Pos[1]=b;
						}
						else if( index2 == -1 )
						{	//Check direction of edge in each polygon.  If they are same direction skip it.
							diff1 = a-index1Pos[0];
							diff2 = b-index1Pos[1];
							if ( ((diff1&0x80000000)^((abs(diff1)&2)<<30)) != ((diff2&0x80000000)^((abs(diff2)&2)<<30)))
							{

								const Vector3& vOtherNorm=GetPolygonNormal(j);

								//Check if the 2 polygons face in exactly opposite directions - don't allow this type of neighbor.
								if (fabs(Vector3::Dot_Product(vOtherNorm,vNorm) + 1.0f) <= 0.01f)
									continue;

								index2 = poly[ a ];  // record matching index2
							}
							else
								continue;
						}
						else
						{//This is the same poly facing opposite direction.	//assert( 0 );  // should never match 3 vertices!
							index1=index2=-1;
							continue;
						}
					}
			if( index1 != -1 && index2 != -1  )
			{
				//
				// the polygon j is a neighbor of our polygon i, put the j
				// index into the first free neighbor slot for polygon i
				//
				for( a = 0; a < MAX_POLYGON_NEIGHBORS; a++ )
					if( m_polyNeighbors[ i ].neighbor[ a ].neighborIndex == NO_NEIGHBOR )
					{

						// record the neighbor index
						m_polyNeighbors[ i ].neighbor[ a ].neighborIndex = j;

						// record the sharded edge vertex indices
						m_polyNeighbors[ i ].neighbor[ a ].neighborEdgeIndex[ 0 ] = index1;
						m_polyNeighbors[ i ].neighbor[ a ].neighborEdgeIndex[ 1 ] = index2;

						break;  // exit for a

					}

				//
				// error condition, if our counter a is at the max number
				// of neighbors, which is 3 for a triangle mesh, we did something
				// wrong here because that would mean we found a 4th match!
				//
				if (a == MAX_POLYGON_NEIGHBORS)
				{
//					Vector3 pv[3];
//					char errorText[255];

//					GetVertex (poly[0], &pv[0]);
//					GetVertex (poly[1], &pv[1]);
//					GetVertex (poly[2], &pv[2]);

//					pv[0] = pv[0] + pv[1] + pv[2];
//					pv[0] /= 3.0f;	//find center of polygon

//					sprintf(errorText,"%s: Shadow Polygon with too many neighbors at %f,%f,%f",m_parentGeometry->Get_Name(),pv[0].X,pv[0].Y,pv[0].Z);
//					DEBUG_LOG(("****%s Shadow Polygon with too many neighbors at %f,%f,%f",m_parentGeometry->Get_Name(),pv[0].X,pv[0].Y,pv[0].Z));
//					DEBUG_ASSERTCRASH(a != MAX_POLYGON_NEIGHBORS,(errorText));
				}

			}

		}

	}

}

// allocateNeighbors ==========================================================
// Allocate storage for the polygon neighbors and record its size
// ============================================================================
Bool W3DShadowGeometryMesh::allocateNeighbors( Int numPolys )
{

	// assure we're not re-allocating without deleting
	assert( m_numPolyNeighbors == 0 );
	assert( m_polyNeighbors == nullptr );

	// allocate the list
	m_polyNeighbors = NEW PolyNeighbor[ numPolys ];
	if( m_polyNeighbors == nullptr )
	{

//		DBGPRINTF(( "Unable to allocate polygon neighbors\n" ));
		assert( 0 );
		return FALSE;

	}

	// list is now actually allocated
	m_numPolyNeighbors = numPolys;

	return TRUE;  // success!

}

// deleteNeighbors ============================================================
// Delete all polygon neighbor storage and information
// ============================================================================
void W3DShadowGeometryMesh::deleteNeighbors()
{
#if defined(_WIN64)
	delete m_silhouettes;
	m_silhouettes = nullptr;
#endif

	// delete list
	delete [] m_polyNeighbors;
	m_polyNeighbors = nullptr;
	m_numPolyNeighbors = 0;

	// sanity error checking
	assert( m_numPolyNeighbors == 0 );
	assert( m_polyNeighbors == nullptr );

}

//#include "Common/ThingTemplate.h"

// updateOptimalExtrusionPadding ==============================================
// Use raycasting to figure out a shadow extrusion length that guarantees that
// the highest point of the object is extruded long enough to hit some ground.
// This is a very slow operation so only do once for static non-moving objects.
// ============================================================================
void W3DVolumetricShadow::updateOptimalExtrusionPadding()
{
	if (m_robj)
	{
//		DrawableInfo *drawInfo=(DrawableInfo *)m_robj->Get_User_Data();
//		Drawable *draw = drawInfo->m_drawable;

//		if (strstr(draw->getTemplate()->getName().str(),"Right02") != 0)
//			draw = draw;	//debug code for China06 wacky bridge shadow

		// get the light
		Vector3 lightPosWorld=TheW3DShadowManager->getLightPosWorld(0);

		// check if object has a limit/clamp on shadow length and adjust light
		// position of necessary.
		if (m_shadowLengthScale)
		{	//Find light's distance from origin in xy plane
			Real lightXYDistance = sqrt(lightPosWorld.X*lightPosWorld.X + lightPosWorld.Y * lightPosWorld.Y);
			Real newZ=lightXYDistance*m_shadowLengthScale;

			if (newZ > lightPosWorld.Z)
			{	//clamped z component is higher than actual light position allows so adjust it.
				lightPosWorld.Z = newZ;
			}
		}

		// find maximum shadow length which will not cause any corners of the object's bounding box
		// to cast shadows that drop significantly below the object's base.  This will help avoid
		// artifacts when we have an object on a cliff/hill casting shadows onto the ground below.
		// We need this hack because the terrain does not cast shadows and looks weird when objects
		//	sitting on an incline cast shadows down below.
		Vector3 objPos=m_robj->Get_Position();
		Vector3 lastValidTerrainPoint = objPos;
		Real baseGroundHeight=objPos.Z;
		const AABoxClass &box=m_robj->Get_Bounding_Box();
		Vector3 lightRay,shadowRay;
		LineSegClass lineseg;
		CastResultStruct result;
		Vector3 Corners[4];

		RayCollisionTestClass raytest(lineseg,&result);

		//Get vertices of top of bounding box since they will generate the longest shadow
		Corners[0]=box.Center+box.Extent;	//top right corner
		Corners[1]=Corners[0];
		Corners[1].X -= 2.0f*box.Extent.X;		//top left corner
		Corners[2]=Corners[1];
		Corners[2].Y -= 2.0f*box.Extent.Y;		//bottom left corner
		Corners[3]=Corners[2];
		Corners[3].X += 2.0f*box.Extent.X;		//bottom right corner

		//find the corner that causes the longest shadow projection
		//and clamp light position to make sure it falls on even ground about
		//the same height as the object's base.
		for (Int i=0; i<4; i++)
		{
			//Cast ray from top volume corners onto ground plane
			lightRay = Corners[i] - lightPosWorld;	//vector light to corner
			lightRay.Normalize();

			raytest.Ray.Set(Corners[i],Corners[i]+lightRay*MAX_EXTRUSION_LENGTH);
			result.Reset();

			//find out where this ray intersects terrain.
			if (TheTerrainRenderObject->Cast_Ray(raytest) && !raytest.Result->StartBad)
			{	//Found intersection point where shadow has its maximum length.  Do a quick
				//search to see if terrain falls significantly below the height of the object
				//anywhere between the base and the intersection point.  If so, we either need
				//to extend shadow extrusion or make the light angle more vertical.

				shadowRay.Set(result.ContactPoint-Corners[i]);	//vector from object corner to terrain intersection.
				shadowRay.Z = 0;	//remove z-component since we'll be sampling along the xy plane.

				//walk along the shadow/light direction vector looking for large dips - indicating object
				//is on hill or cliff.
				Real len=shadowRay.Length();
				Int  numSteps=REAL_TO_INT_CEIL(len/SHADOW_SAMPLING_INTERVAL);
				Real stepSize = 1.0f/(Real)numSteps;
				Vector3 terrainPoint;

				Real t=stepSize;
				for (Int j=0; j<numSteps; j++)
				{
					terrainPoint = Corners[i] + shadowRay*t;
					terrainPoint.Z=0;	//ignore height

					Real terrainHeight=TheTerrainRenderObject->getHeightMapHeight(terrainPoint.X,terrainPoint.Y,nullptr);
					if (terrainHeight < (objPos.Z - MAX_SHADOW_EXTRUSION_UNDER_OBJECT_BEFORE_CLAMP))	//check if terrain dips more than 10 units under object.
					{
						if (j == 0)	//this is the initial point so object must be right on the edge of a cliff.
						{	baseGroundHeight = terrainHeight;	//force extrusion all the way down cliff.
							Real tanAngle=tan(OVERHANGING_OBJECT_CLAMP_ANGLE);	//clamp to about 89 degrees or close to vertical lightpos.
							setShadowLengthScale(tanAngle);	//update the clamp angle to shorted shadow enough so this corner on flat ground.
							break;
						}

						//Find ray from last valid terrain contact point to object box corner.
						Vector3 clampRay(Corners[i]-lastValidTerrainPoint);
						Real clampAngle=asin(clampRay.Z/clampRay.Length());
						if (clampAngle >= (PI/2.0f) || clampAngle <= 0)
							clampAngle = OVERHANGING_OBJECT_CLAMP_ANGLE;	//clamp to about 89 degrees or close to vertical lightpos.
						Real tanAngle=tan(clampAngle);
						if (tanAngle > m_shadowLengthScale)
							setShadowLengthScale(tanAngle);	//update the clamp angle to shorted shadow enough so this corner on flat ground.
						break;
					}

					if (terrainHeight < baseGroundHeight)
					{	baseGroundHeight = terrainHeight;	//point was below object but within safety margin so record it's position.
						lastValidTerrainPoint = terrainPoint;
						lastValidTerrainPoint.Z = baseGroundHeight;
					}

					t+=stepSize;
				}
			}
		}


		m_extraExtrusionPadding = objPos.Z - baseGroundHeight + SHADOW_EXTRUSION_BUFFER;

		DEBUG_ASSERTCRASH(m_extraExtrusionPadding <= (255.0f*MAP_HEIGHT_SCALE),("Warning: Volumetric Shadow UpdateOptimalExtrusionPadding too large"));
	}
}

// getRenderCost ============================================================
// Returns number of draw calls for this shadow.
// ============================================================================
#if defined(RTS_DEBUG)
void W3DVolumetricShadow::getRenderCost(RenderCost & rc) const
{
	Int drawCount = 0;

	if (m_geometry && m_isEnabled && !m_isInvisibleEnabled && TheGlobalData->m_useShadowVolumes)
	{
		Int i,j;

		HLodClass *hlod=(HLodClass *)m_robj;
		MeshClass *mesh;
		Int meshIndex;

		for( i = 0; i < MAX_SHADOW_LIGHTS; i++ )
		{
			for (j=0; j<m_geometry->getMeshCount(); j++)
			{
				meshIndex=m_geometry->getMesh(j)->m_meshRobjIndex;

				if (meshIndex >= 0)
					mesh = (MeshClass *)hlod->Peek_Lod_Model(0,meshIndex);
				else
					mesh = (MeshClass *)m_robj;

				if (mesh && mesh->Is_Not_Hidden_At_All())
						drawCount++;
			}
		}
	}

	rc.addShadowDrawCalls(drawCount*2);
}
#endif

/************************************ New Buffered Rendering Code ************************/
struct ShadowVolumeUpload
{
	Geometry *geometry;
	unsigned int vertexCount;
	unsigned int indexCount;
#if defined(_WIN64)
	const void *VertexData() const { return geometry->GetVertex(0); }
	const void *IndexData() const { return geometry->GetIndexData(); }
#endif
};

// A barrier can service device loss synchronously. Keep the original
// owners alive through lock/unlock but never publish to a retired epoch.
struct PinnedShadowPages
{
	DX8VertexBufferClass *vb;
	DX8IndexBufferClass *ib;
	PinnedShadowPages() : vb(shadowVertexBufferOwner), ib(shadowIndexBufferOwner)
	{
		vb->Add_Ref();
		ib->Add_Ref();
	}
	~PinnedShadowPages() { ib->Release_Ref(); vb->Release_Ref(); }
};

#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
static bool SubmitResidentShadows(const ShadowVolumeUpload *volumes, unsigned int count,
	const rts::render::ShadowStreamPageReservation &vertices,
	const rts::render::ShadowStreamPageReservation &indices, bool secondPass)
{
	PinnedShadowPages pins;
	const auto current = [&]()
	{
		return vertices.renderEpoch == shadowUploadRenderEpoch &&
			indices.renderEpoch == shadowUploadRenderEpoch &&
			vertices.pageIndex < shadowStreamPageCount && indices.pageIndex < shadowStreamPageCount &&
			pins.vb == shadowVertexPageBuffers[vertices.pageIndex] && pins.vb == shadowVertexBufferOwner &&
			pins.ib == shadowIndexPageBuffers[indices.pageIndex] && pins.ib == shadowIndexBufferOwner;
	};
	// A hit skips both locks, including their normal ordered draw barrier.
	if (!current() || rts::render::FlushGameRigidDraws() != rts::render::RENDER_RESULT_OK || !current())
		return false;
	const ResidentShadows::Stream<DX8VertexBufferClass> vb = { *pins.vb, shadowVertexPageStates,
		vertices, static_cast<unsigned int>(SHADOW_VERTEX_SIZE), sizeof(SHADOW_DYNAMIC_VOLUME_VERTEX) };
	const ResidentShadows::Stream<DX8IndexBufferClass> ib = { *pins.ib, shadowIndexPageStates,
		indices, static_cast<unsigned int>(SHADOW_INDEX_SIZE), sizeof(UnsignedShort) };
	ResidentShadows::Result result;
	if (!residentShadows.Submit(vb, ib, shadowStreamPageCount, volumes, count, secondPass, current, result))
		return false;
	if (result.reused) return true;
	if (shadowCounts) shadowCounts->CommittedUpload(secondPass, count, result.bytes);
	if (shadowReuseStats)
	{
		auto &s = *shadowReuseStats;
		++(secondPass ? s.secondUploads : s.firstUploads);
		(secondPass ? s.secondBytes : s.firstBytes) += result.bytes;
		if (result.vertexDiscard) ++(secondPass ? s.secondVertexDiscards : s.firstVertexDiscards);
		if (result.indexDiscard) ++(secondPass ? s.secondIndexDiscards : s.firstIndexDiscards);
	}
	return true;
}
#endif

static bool ReserveShadowVolumeUpload(const ShadowVolumeUpload &first,
	rts::render::ShadowStreamPageReservation &vertexReservation,
	rts::render::ShadowStreamPageReservation &indexReservation)
{
	const unsigned int sequence=NextShadowPageUseSequence();
	return rts::render::ReserveShadowStreamPageAppend(shadowVertexPageStates,
		shadowStreamPageCount,shadowVertexActivePage,shadowUploadRenderEpoch,
		static_cast<unsigned int>(SHADOW_VERTEX_SIZE),first.vertexCount,sequence,&vertexReservation) &&
		rts::render::ReserveShadowStreamPageAppend(shadowIndexPageStates,
			shadowStreamPageCount,shadowIndexActivePage,shadowUploadRenderEpoch,
			static_cast<unsigned int>(SHADOW_INDEX_SIZE),first.indexCount,sequence,&indexReservation);
}

static bool UploadShadowVolumes(const ShadowVolumeUpload *volumes, unsigned int count,
	const rts::render::ShadowStreamPageReservation &vertexReservation,
	const rts::render::ShadowStreamPageReservation &indexReservation, Bool secondPass)
{
	shadowVertexActivePage=static_cast<int>(vertexReservation.pageIndex);
	shadowIndexActivePage=static_cast<int>(indexReservation.pageIndex);
	shadowVertexBufferOwner=shadowVertexPageBuffers[shadowVertexActivePage];
	shadowIndexBufferOwner=shadowIndexPageBuffers[shadowIndexActivePage];
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
	if (retainShadowUploads)
		return SubmitResidentShadows(volumes, count, vertexReservation, indexReservation, secondPass != FALSE);
#endif

	// Ordinary uploads can service the same lock/unlock callbacks as
	// resident uploads. Do not follow a borrowed Geometry after retirement.
	PinnedShadowPages pins;
	const size_t vertexBytes=vertexReservation.appendCount*sizeof(SHADOW_DYNAMIC_VOLUME_VERTEX);
	const size_t indexBytes=indexReservation.appendCount*sizeof(UnsignedShort);
	SHADOW_DYNAMIC_VOLUME_VERTEX *vertices=0;
#if !defined(_WIN64)
	(void)secondPass;
#else
	if (shadowReuseStats && vertexReservation.discard)
	{
		if (secondPass) ++shadowReuseStats->secondVertexDiscards;
		else ++shadowReuseStats->firstVertexDiscards;
	}
#endif
	if (!rts::render::Lock_W3D_Buffer_For_Full_Overwrite(pins.vb,
		vertexReservation.start*sizeof(*vertices), vertexBytes,
		vertexReservation.discard ? NATIVE_BUFFER_LOCK_DISCARD : NATIVE_BUFFER_LOCK_NO_OVERWRITE,
		reinterpret_cast<void **>(&vertices)))
		return false;
	if (!vertices || vertexReservation.renderEpoch != shadowUploadRenderEpoch)
	{
		if (vertices) memset(vertices, 0, vertexBytes);
		pins.vb->Unlock_Buffer();
		return false;
	}

#ifdef SV_DEBUG
	srand(0x1345465);
#endif
	for (unsigned int i=0; i<count; ++i)
	{
		const ShadowVolumeUpload &volume=volumes[i];
#ifdef SV_DEBUG
		for (unsigned int v=0; v<volume.vertexCount; ++v)
		{
			(*((Vector3 *)vertices))=*volume.geometry->GetVertex(v);
			vertices->diffuse=(rand()%255) | ((rand()%255)<<8) | ((rand()%255)<<16);
			++vertices;
		}
#else
		memcpy(vertices,volume.geometry->GetVertex(0),volume.vertexCount*sizeof(*vertices));
		vertices+=volume.vertexCount;
#endif
	}
	if (!pins.vb->Unlock_Buffer() || vertexReservation.renderEpoch != shadowUploadRenderEpoch ||
		!rts::render::CommitShadowStreamPageAppend(shadowVertexPageStates,shadowStreamPageCount,
			static_cast<unsigned int>(SHADOW_VERTEX_SIZE),vertexReservation))
		return false;

	UnsignedShort *indices=0;
#if defined(_WIN64)
	if (shadowReuseStats && indexReservation.discard)
	{
		if (secondPass) ++shadowReuseStats->secondIndexDiscards;
		else ++shadowReuseStats->firstIndexDiscards;
	}
#endif
	if (!rts::render::Lock_W3D_Buffer_For_Full_Overwrite(pins.ib,
		indexReservation.start*sizeof(*indices), indexBytes,
		indexReservation.discard ? NATIVE_BUFFER_LOCK_DISCARD : NATIVE_BUFFER_LOCK_NO_OVERWRITE,
		reinterpret_cast<void **>(&indices)))
		return false;
	if (!indices || indexReservation.renderEpoch != shadowUploadRenderEpoch)
	{
		if (indices) memset(indices, 0, indexBytes);
		pins.ib->Unlock_Buffer();
		return false;
	}

	for (unsigned int index=0; index<count; ++index)
	{
		const ShadowVolumeUpload &volume=volumes[index];
		memcpy(indices,volume.geometry->GetIndexData(),volume.indexCount*sizeof(*indices));
		indices+=volume.indexCount;
	}
	if (!pins.ib->Unlock_Buffer() || indexReservation.renderEpoch != shadowUploadRenderEpoch ||
		!rts::render::CommitShadowStreamPageAppend(shadowIndexPageStates,shadowStreamPageCount,
			static_cast<unsigned int>(SHADOW_INDEX_SIZE),indexReservation))
		return false;

#if defined(_WIN64)
	if (shadowCounts) shadowCounts->CommittedUpload(secondPass != FALSE, count, vertexBytes + indexBytes);
	if (shadowReuseStats)
	{
		if (secondPass) { ++shadowReuseStats->secondUploads; shadowReuseStats->secondBytes+=vertexBytes+indexBytes; }
		else { ++shadowReuseStats->firstUploads; shadowReuseStats->firstBytes+=vertexBytes+indexBytes; }
	}
#endif
	return true;
}

#if defined(_WIN64)
inline rts::render::ShadowSecondPassUploadReuseRecord &W3DVolumetricShadowRenderTask::uploadStorage() const
{
	return m_parentShadow->m_uploads[m_lightIndex][m_meshIndex];
}
#endif

#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
static void RecordShadowVolumeUpload(W3DVolumetricShadowRenderTask *task,
	const ShadowVolumeUpload &volume, const Matrix3D &transform,
	unsigned int vertexStart, unsigned int indexStart)
{
	rts::render::ShadowSecondPassUploadReuseQuery query;
	InitializeShadowUploadReuseQuery(&query,task,volume.geometry,&transform,
		task->m_geometryRevision,volume.vertexCount,volume.indexCount,
		&shadowVertexPageStates[shadowVertexActivePage],&shadowIndexPageStates[shadowIndexActivePage]);
	rts::PublishShadowUpload(*task, query, vertexStart, indexStart);
}
#endif

static void DrawShadowVolume(const Matrix3D &transform, unsigned int vertexStart,
	unsigned int indexStart, unsigned int vertexCount, unsigned int polygonCount)
{
	rts::frame_timing::Scope dynamicCommandsTiming(rts::frame_timing::RendererVolumeDynamicCommands);
	const int vertexPage=shadowVertexActivePage;
	const int indexPage=shadowIndexActivePage;
	const unsigned int drawEpoch=shadowUploadRenderEpoch;
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
	if (shadowCompactCommandsEnabled && rts::render::TryDrawGameShadowVolume(
		shadowIndexBufferOwner, shadowVertexBufferOwner, transform,
		static_cast<unsigned short>(vertexStart), static_cast<unsigned short>(indexStart),
		static_cast<unsigned short>(polygonCount), static_cast<unsigned short>(vertexCount)))
	{
		if (drawEpoch != shadowUploadRenderEpoch)
			return;
		lastActiveVertexBuffer=shadowVertexBufferOwner;
		Debug_Statistics::Record_DX8_Polys_And_Vertices(polygonCount,vertexCount,
			ShaderClass::_PresetOpaqueShader);
	}
	else
#endif
	{
		if (drawEpoch != shadowUploadRenderEpoch) return;
		rts::render::SetGameIndexBuffer(shadowIndexBufferOwner,
			static_cast<unsigned short>(vertexStart));
		if (drawEpoch != shadowUploadRenderEpoch) return;
		rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_WORLD,transform);
		if (drawEpoch != shadowUploadRenderEpoch)
			return;
		lastActiveVertexBuffer=shadowVertexBufferOwner;
		rts::render::SetGameVertexBuffer(shadowVertexBufferOwner);
		if (drawEpoch != shadowUploadRenderEpoch) return;
		rts::render::SetGameVertexShader(SHADOW_DYNAMIC_VOLUME_FVF);
		if (drawEpoch != shadowUploadRenderEpoch) return;
		Debug_Statistics::Record_DX8_Polys_And_Vertices(polygonCount,vertexCount,
			ShaderClass::_PresetOpaqueShader);
		rts::render::DrawGameTriangles(static_cast<unsigned short>(indexStart),
			static_cast<unsigned short>(polygonCount),0,static_cast<unsigned short>(vertexCount));
	}

	// A recovery callback has already invalidated the projected-shadow cursors.
	if (drawEpoch != shadowUploadRenderEpoch)
		return;
	// Publish the selected pages' append tails for projected shadows.
	nShadowVertsInBuf=static_cast<int>(shadowVertexPageStates[vertexPage].cursor);
	nShadowIndicesInBuf=static_cast<int>(shadowIndexPageStates[indexPage].cursor);
	nShadowStartBatchVertex=nShadowVertsInBuf;
	nShadowStartBatchIndex=nShadowIndicesInBuf;
}

#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
// Draw batches never span an upload, a page switch or a stencil-state change.
// In particular, the second pass traverses the original task list, not a
// reversal of the first-pass uploads (each caster has its own list order).
struct ShadowVolumeDrawBatch
{
	Matrix3D transforms[rts::render::RENDER_SHADOW_VOLUME_MAX];
	rts::render::GameShadowDraw draws[rts::render::RENDER_SHADOW_VOLUME_MAX];
	unsigned int count;
	const unsigned int epoch;

	ShadowVolumeDrawBatch() : count(0), epoch(shadowUploadRenderEpoch) {}

	void Flush()
	{
		const unsigned int size = count;
		count = 0;
		if (!size || epoch != shadowUploadRenderEpoch) return;
		if (size > 1)
		{
			rts::frame_timing::Scope timing(rts::frame_timing::RendererVolumeDynamicCommands);
			if (rts::render::TryDrawGameShadowBatch(shadowIndexBufferOwner,
				shadowVertexBufferOwner, draws, size))
			{
				if (epoch != shadowUploadRenderEpoch) return;
				if (shadowCounts)
				{
					++shadowCounts->values[ShadowCounts::DrawBatches];
					shadowCounts->values[ShadowCounts::BatchedVolumes] += size;
				}
				lastActiveVertexBuffer = shadowVertexBufferOwner;
				for (unsigned int i = 0; i < size; ++i)
					Debug_Statistics::Record_DX8_Polys_And_Vertices(draws[i].indexCount / 3,
						draws[i].vertexCount, ShaderClass::_PresetOpaqueShader);
				nShadowStartBatchVertex = nShadowVertsInBuf =
					static_cast<int>(shadowVertexPageStates[shadowVertexActivePage].cursor);
				nShadowStartBatchIndex = nShadowIndicesInBuf =
					static_cast<int>(shadowIndexPageStates[shadowIndexActivePage].cursor);
				return;
			}
		}
		for (unsigned int i = 0; i < size && epoch == shadowUploadRenderEpoch; ++i)
			DrawShadowVolume(transforms[i], draws[i].vertexStart, draws[i].indexStart,
				draws[i].vertexCount, draws[i].indexCount / 3);
	}

	void Add(const Matrix3D &transform, unsigned int vertexStart,
		unsigned int indexStart, unsigned int vertexCount, unsigned int indexCount)
	{
		if (epoch != shadowUploadRenderEpoch) return;
		transforms[count] = transform;
		rts::render::GameShadowDraw &draw = draws[count];
		draw.transform = &transforms[count];
		draw.vertexStart = vertexStart;
		draw.vertexCount = vertexCount;
		draw.indexStart = indexStart;
		draw.indexCount = indexCount;
		if (++count == rts::render::RENDER_SHADOW_VOLUME_MAX) Flush();
	}
};

// Non-owning references into the scene, valid only during this synchronous
// shadow walk. Animation can update the matrix in place. Resolve the current
// transform at submission and keep the normal byte-exact upload proof.
struct PreparedShadowVolume
{
	W3DVolumetricShadowRenderTask *task;
	// A validating callback can replace these bindings without ending
	// the pass. Null both borrows before resolving the live task again.
	mutable MeshClass *mesh;
	mutable Geometry *geometry;
	unsigned int revision;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	// The second half of the visit word is only a hint. A later group
	// write may decline, or the owner can change before the second pass.
	static_assert(rts::ImmutableShadowSnapshot::LastVisit <= 65535, "Visit fits the prepared plan");
	mutable unsigned short visit = 0;
	// An exact caster slice deliberately has no mesh borrow. Replay
	// rechecks the live root and task; RenderVolume resolves any fallback.
	unsigned short replayCandidate = 0;
#endif
};

#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
struct ShadowSliceComparison
{
	static_assert(static_cast<unsigned>(rts::ShadowCasterSlice::PlanCapacity) ==
		rts::ImmutableShadowSnapshot::VisitCapacity, "Slice ordinals match the prepared plan");
	static_assert(static_cast<unsigned>(rts::ShadowCasterSlice::Capacity) ==
		rts::ShadowPackStream::Capacity, "Slice keys match the caster map");
	const rts::render::ImmutableShadowGeometry *expected;
	const Matrix3D &live;
	bool same = false;
	bool Append(const rts::render::ImmutableShadowGeometry *block, const float (&world)[12])
	{
		static_assert(sizeof(live) == sizeof(world), "Packed Matrix3D rows");
		same = block == expected && !std::memcmp(&live, world, sizeof(world));
		return true;
	}
};
#endif

// Same single producer and lifetime as the stream pages. No per-caster
// allocation and no large per-frame stack object.
static rts::ShadowCasterPlan<PreparedShadowVolume, rts::ImmutableShadowSnapshot::VisitCapacity> preparedShadowVolumes;

#if defined(_M_X64) || defined(__x86_64__)
static inline bool IsPlainShadowMesh(const RenderObjClass &leaf)
{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	// Set_Container establishes this exact-type proof and revokes it on
	// detach. Roots and unproven leaves still require the RTTI check.
	if (ShadowOptions().casterState && leaf.Is_Attached_Plain_Mesh()) return true;
#endif
	return rts::animation::IsPlainMesh<MeshClass>(leaf);
}
#endif

struct ShadowVolumeUploadBatch
{
	// An upload may feed several independent transform palettes. Draws
	// still split at each palette and at each vertex or index page tail.
	enum { MaximumTasks = 128, OriginalTasks = 32, PublishTasks = 2048 };

	struct Draw
	{
		W3DVolumetricShadowRenderTask *task;
		Matrix3D transform;
	};

	mutable ShadowVolumeDrawBatch pending;
	ShadowVolumeUpload volumes[MaximumTasks];
	Draw draws[MaximumTasks];
	unsigned int revisions[MaximumTasks];
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	using CasterPage = rts::ShadowCasterPage<PreparedShadowVolume, rts::ImmutableShadowSnapshot::VisitCapacity>;
	static_assert(static_cast<unsigned>(rts::ImmutableShadowSnapshot::LastVisit) < CasterPage::Marker,
		"Stream visits leave one bit for the plan ordinal");
	CasterPage page;
	unsigned short visits[MaximumTasks];
	unsigned int visitCount = 0;
	rts::render::ImmutableShadowDraw packed[MaximumTasks];
	unsigned int cleanPrefix = 0;
	unsigned int grouped = 0;
	unsigned int groupLimit = 0;
	rts::ShadowPackStream *pack = nullptr;
	bool InspectCaster(W3DVolumetricShadow &owner, HLodClass *root, const Vector3 &light,
		float extrusion, bool certified, unsigned long long ticks) const;
	void RememberRow(unsigned int index, rts::ShadowPackRow &row, const Matrix3D &transform,
		bool matched, bool renewed, bool streamed);
	bool WriteGrouped(unsigned int offset, W3DVolumetricShadowRenderTask &task, Geometry &geometry,
		const Matrix3D *transform, const rts::render::ImmutableShadowGeometry *expected,
		rts::ShadowPackRow *retained = nullptr);
	bool WritePage(unsigned int offset, W3DVolumetricShadowRenderTask &task, rts::ShadowPackRow &row);
#endif
	unsigned int count;

	const unsigned int renderEpoch;
	// Page diagnostics require actual page uploads and their discard proofs.
	const ShadowSubmissionOptions &settings = ShadowOptions();
	bool immutable = settings.immutable && !rts::render::ShadowStreamReuseDiagnostics::instance().enabled();

	ShadowVolumeUploadBatch() : count(0), renderEpoch(shadowUploadRenderEpoch) {}
	bool IsCurrent() const { return renderEpoch == shadowUploadRenderEpoch; }

	template<bool Clean>
	bool Capture(W3DVolumetricShadowRenderTask *task, Geometry *geometry,
		const Matrix3D &transform, const PreparedShadowVolume *prepared);
	bool Add(W3DVolumetricShadowRenderTask *task, Geometry *geometry,
		const Matrix3D &transform, const PreparedShadowVolume *prepared = nullptr)
	{
		return Capture<false>(task, geometry, transform, prepared);
	}
	struct Binding
	{
		const PreparedShadowVolume &draw;
		bool operator()(const W3DVolumetricShadow &owner, int slot, int light) const;
	};
	void DrawPrepared(const PreparedShadowVolume &draw, Bool secondPass);
	const rts::render::ImmutableShadowGeometry *Snapshot(unsigned int index) const;
	const Matrix3D &World(unsigned int index) const { return draws[index].transform; }
	bool SubmitRun(const rts::render::ImmutableShadowDraw *run, unsigned int size) const;
	void FlushImmutable(Bool secondPass);
	void Flush();
	bool Reserve(const ShadowVolumeUpload &volume,
		rts::render::ShadowStreamPageReservation &vertices,
		rts::render::ShadowStreamPageReservation &indices) const;
	bool Upload(const ShadowVolumeUpload *group, unsigned int groupCount,
		const rts::render::ShadowStreamPageReservation &vertices,
		const rts::render::ShadowStreamPageReservation &indices) const;
	void Invalidate() const { ResetVolumetricStreamAfterUploadFailure(); }
	void DrawUploaded(unsigned int drawIndex, unsigned int vertexStart, unsigned int indexStart) const;
	void DrawSingleton(unsigned int drawIndex) const;
};

#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
// Observe the actual committed suffix. The ordinary update has already
// performed terrain, airborne, camera, root visibility and light checks.
// No other caster, hierarchy update or renderer call may intervene here.
bool ShadowVolumeUploadBatch::InspectCaster(W3DVolumetricShadow &owner, HLodClass *root,
	const Vector3 &light, float extrusion, bool certified, unsigned long long ticks) const
{
	using Proof = rts::ImmutableShadowSnapshot;
	if (!IsCurrent() || !sealCapture.CurrentCamera() || !grouped || grouped > count ||
		grouped > rts::ShadowPackStream::Capacity || grouped > preparedShadowVolumes.Size() ||
		!pack || pack != owner.m_shadowPack ||
		!pack->manifest || !owner.m_geometry || owner.m_robj != root) return false;
	const auto &map = *pack->manifest;
	if (!map.generation) { ++sealCapture.row->unavailable; return true; }
	if (map.epoch != renderEpoch || map.draws != grouped || map.count != owner.m_geometry->getMeshCount() ||
		map.count < 1 || map.count > rts::ShadowPackStream::Capacity ||
		!map.SameHierarchy(root->Shadow_Caster_Generation()) || map.controls != pack->controls ||
		(map.controls & _MM_MASK_MASK) != _MM_MASK_MASK ||
		std::memcmp(map.light, &light, sizeof(map.light))) return false;

	CasterSealCapture::Leaf leaves[rts::ShadowPackStream::Capacity];
	unsigned size = 0;
	for (int k = map.count - 1; k >= 0; --k)
	{
		const int model = owner.m_geometry->casterModel(k, true);
		auto *object = model >= 0 ? root->Peek_Shadow_Model(model) : nullptr;
		const auto &task = owner.m_tasks[0][k];
		auto *volume = task.m_volume;
		if (model < 0 || !map.SameBinding(k, model, object, volume, task.m_vertexSlot, task.m_geometryRevision) ||
			(object && !object->Is_Plain_Mesh_Of(root)) ||
			map.Visible(k) != (object && object->RenderObjClass::Is_Not_Hidden_At_All())) return false;
		if (!map.Visible(k)) continue;
		const auto &row = pack->rows[k];
		const unsigned dest = count - grouped + size;
		if (size >= grouped || !object || task.m_parentShadow != &owner || task.m_meshIndex != k ||
			task.m_lightIndex || task.m_vertexSlot || task.m_indexSlot || !volume || volume->staticUploadPending ||
			!(volume->GetFlags() & W3DVolumetricShadow::SHADOW_DYNAMIC) ||
			volume->getVisibleState() != Geometry::STATE_VISIBLE ||
			!map.SameRow(row, task.m_geometryRevision, task.m_streamVisit) ||
			std::memcmp(&light, &task.m_lightHistory, sizeof(light)) ||
			std::memcmp(&object->Get_Transform_No_Validity_Check(), row.world, sizeof(row.world)) ||
			draws[dest].task != &task || volumes[dest].geometry != volume ||
			revisions[dest] != row.revision || visits[dest] != row.slot ||
			volumes[dest].vertexCount != row.vertices || volumes[dest].indexCount != row.indices ||
			std::memcmp(packed[dest].transform, row.world, sizeof(row.world))) return false;
		const auto *block = Proof::ReadTaskVisit(row.slot, &task, row.revision, renderEpoch);
		if (!block || Proof::ReadVisit(row.slot, &volume->snapshot) != block ||
			volume->snapshot.Peek(row.vertices, row.indices) != block ||
			volume->GetNumActiveVertex() != row.vertices || volume->GetNumActivePolygon() != row.indices / 3)
			return false;
		auto &leaf = leaves[size++];
		leaf = {row.slot, static_cast<unsigned>(k), row.revision,
			block->StreamIdentity(), row.vertices, row.indices, {}};
		std::memcpy(leaf.world, row.world, sizeof(leaf.world));
	}
	unsigned checked = 0;
	const auto check = [&](const PreparedShadowVolume &draw) {
		const unsigned dest = count - grouped + checked;
		if (checked >= grouped || draw.task != draws[dest].task || draw.geometry != volumes[dest].geometry ||
			!draw.mesh || !map.SameObject(leaves[checked].key, draw.mesh) ||
			draw.visit != visits[dest] || draw.revision != revisions[dest]) return false;
		++checked;
		return true;
	};
	if (size != grouped || !preparedShadowVolumes.VisitReverse(preparedShadowVolumes.Size() - grouped, check) ||
		checked != grouped) return false;
	sealCapture.Observe(map.generation, certified, map.visible, map.count, leaves, size,
		root->Get_Transform_No_Validity_Check()[2].W, extrusion, ticks);
	return true;
}

inline void ShadowVolumeUploadBatch::RememberRow(unsigned int index, rts::ShadowPackRow &row,
	const Matrix3D &transform, bool matched, bool renewed, bool streamed)
{
	if (renewed || (streamed && matched && row.slot == visits[index]))
	{
		// Same slot, pose, FP mode and sealed geometry. Only the
		// generations at the front of the row need to change.
		row.epoch = renderEpoch;
		row.revision = revisions[index];
	}
	else
		row.Remember(renderEpoch, revisions[index], pack->controls, transform, visits[index],
			volumes[index].vertexCount, volumes[index].indexCount, matched);
	if (shadowCounts)
	{
		++packedCasterStats.captured;
		if (renewed) ++packedCasterStats.renewed;
	}
}

// The reserved append immediately following this write owns this
// forward plan ordinal. Only expose it once the entire caster commits.
// The transform remains a value: subsequent callbacks may move the mesh.
inline bool ShadowVolumeUploadBatch::WritePage(unsigned int offset, W3DVolumetricShadowRenderTask &task,
	rts::ShadowPackRow &row)
{
	const unsigned int index = count + offset;
	assert(index < groupLimit && groupLimit <= MaximumTasks);
	if (!CasterPage::Encode(preparedShadowVolumes.Size(), row.vertices, row.indices,
		visits[index], revisions[index])) return false;
	static_assert(sizeof(row.world) == sizeof(packed[index].transform), "Packed Matrix3D rows");
	std::memcpy(packed[index].transform, row.world, sizeof(row.world));
	row.epoch = renderEpoch;
	row.revision = task.m_geometryRevision;
	return true;
}

// Only a complete clean group, within the current batch and plan. A live
// stable publication was originally sealed with the verified draw limits.
// Record the exact reverse destination, leaving the batch cursors unchanged
// until every owner has advanced. Flush still validates the proof and counts.
inline bool ShadowVolumeUploadBatch::WriteGrouped(unsigned int offset, W3DVolumetricShadowRenderTask &task,
	Geometry &geometry, const Matrix3D *transform, const rts::render::ImmutableShadowGeometry *expected,
	rts::ShadowPackRow *retained)
{
	const unsigned int index = count + offset;
	assert(index < groupLimit && groupLimit <= MaximumTasks);
	assert((transform != nullptr) != (retained != nullptr));
	if (rts::ImmutableShadowSnapshot::AdvanceStream(task.m_streamVisit, &geometry.snapshot,
		&task, task.m_geometryRevision, renderEpoch) != expected) return false;
	if (retained)
	{
		assert(task.m_volume == &geometry);
		rts::WriteActivatedShadow(*this, index, task, *retained);
		return true;
	}
	volumes[index].geometry = &geometry;
	draws[index].task = &task;
	revisions[index] = task.m_geometryRevision;
	visits[index] = task.m_streamVisit;
	static_assert(sizeof(*transform) == sizeof(packed[index].transform), "Packed Matrix3D rows");
	volumes[index].vertexCount = expected->VertexCount();
	volumes[index].indexCount = expected->IndexCount();
	std::memcpy(packed[index].transform, transform, sizeof(*transform));
	if (pack && task.m_meshIndex < rts::ShadowPackStream::Capacity)
		RememberRow(index, pack->rows[task.m_meshIndex], *transform, pack->Matched(task.m_meshIndex), false, true);
	return true;
}
#endif

template<bool Clean>
bool ShadowVolumeUploadBatch::Capture(W3DVolumetricShadowRenderTask *task,
	Geometry *geometry, const Matrix3D &transform, const PreparedShadowVolume *prepared)
{
	(void)prepared;
	if (geometry == 0)
		return false;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	// Stable visits follow their owner across draw-order changes. A
	// clean walk is callback-free. On mixed walks validate the live
	// slot again here, after the transform getter. Never borrow a
	// block from the earlier walk. Flush still checks block and counts.
	const bool available = settings.casters.volumeStream && immutable &&
		visitCount < rts::ImmutableShadowSnapshot::VisitCapacity;
	const bool mixed = !Clean && available && settings.casters.lane && IsCurrent() &&
		rts::LiveShadowStream(prepared, task, geometry, MAX_SHADOW_CASTER_MESHES,
			W3DVolumetricShadow::SHADOW_DYNAMIC, [&](const W3DVolumetricShadow &owner, unsigned int k) {
				return &owner.m_tasks[0][k] == task &&
					owner.m_tasks[0][k].m_volume == geometry && !owner.m_tasks[0][k].m_vertexSlot;
			});
	const bool profileMixed = mixed && shadowCounts && settings.casterLaneCounters;
	if (profileMixed) ++casterLaneStats.mixed;
	const bool requestStream = available && (Clean || mixed);
	const auto *streamBlock = requestStream && task->m_streamVisit ?
		rts::ImmutableShadowSnapshot::AdvanceStream(task->m_streamVisit, &geometry->snapshot,
			task, prepared->revision, renderEpoch) : nullptr;
	const bool stream = requestStream && (streamBlock || geometry->snapshot.StreamAvailable());
	rts::ShadowPackRow *row = nullptr;
	bool matched = false, renewed = false;
	if (Clean && pack && task->m_meshIndex < rts::ShadowPackStream::Capacity)
	{
		row = &pack->rows[task->m_meshIndex];
		matched = pack->Matched(task->m_meshIndex);
		if (!stream && matched && settings.lanes && row->slot == visitCount + 1 &&
			row->vertices <= SHADOW_VERTEX_SIZE && row->indices <= SHADOW_INDEX_SIZE)
			renewed = geometry->snapshot.RenewTaskVisit(row->slot, task, row->revision,
				prepared->revision, renderEpoch);
	}
	const Int vertexCount = streamBlock ? static_cast<Int>(streamBlock->VertexCount()) :
		renewed ? row->vertices : geometry->GetNumActiveVertex();
	const Int polygonCount = streamBlock ? static_cast<Int>(streamBlock->IndexCount() / 3) :
		renewed ? row->indices / 3 : geometry->GetNumActivePolygon();
#else
	const Int vertexCount=geometry->GetNumActiveVertex();
	const Int polygonCount=geometry->GetNumActivePolygon();
#endif
	if (vertexCount == 0 || polygonCount == 0)
		return true;
	if (vertexCount < 0 || polygonCount < 0 || vertexCount > SHADOW_VERTEX_SIZE ||
		polygonCount > SHADOW_INDEX_SIZE/3)
		return false;

	// Each update owns its caster geometry. Copy the transform while its
	// mesh is current and keep the per-task geometry until this pass ends.
	assert(count < MaximumTasks);
	volumes[count].geometry=geometry;
	volumes[count].vertexCount=static_cast<unsigned int>(vertexCount);
	volumes[count].indexCount=static_cast<unsigned int>(polygonCount)*3;
	draws[count].task=task;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	if (settings.casters.casterStream && immutable)
	{
		static_assert(sizeof(transform) == sizeof(packed[count].transform), "Packed Matrix3D rows");
		std::memcpy(packed[count].transform, &transform, sizeof(transform));
		if (Clean && shadowCounts) ++casterStats.cleanDraws;
	}
	else
#endif
		draws[count].transform=transform;
	if (immutable) revisions[count] = Clean ? prepared->revision : task->m_geometryRevision;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	if (settings.captureVisits && immutable)
	{
		visits[count] = 0;
		unsigned int stable = 0;
		if (stream)
		{
			if (streamBlock)
			{
				stable = task->m_streamVisit;
				if (shadowCounts)
				{
					if (!mixed) ++streamStats.advanced;
					else if (profileMixed) ++casterLaneStats.advanced;
				}
			}
			else
			{
				stable = geometry->snapshot.PublishStream(*geometry, volumes[count].vertexCount,
					volumes[count].indexCount, task, revisions[count], renderEpoch);
				task->m_streamVisit = static_cast<UnsignedShort>(stable);
				if (stable && shadowCounts)
				{
					if (!mixed) ++streamStats.seeded;
					else if (profileMixed) ++casterLaneStats.seeded;
				}
			}
		}
		// Transform validation can reenter. Only certify an unchanged
		// task still owning this exact dynamic volume. First allocation
		// and the sealed count checks remain at the ordinary flush.
		if (stable || renewed || (prepared && visitCount < rts::ImmutableShadowSnapshot::VisitCapacity &&
			(Clean || !settings.lanes || (task->m_lightIndex == 0 && task->m_meshIndex < MAX_SHADOW_CASTER_MESHES &&
				prepared->revision == revisions[count] && task->m_parentShadow &&
				task->m_parentShadow->m_tasks[0][task->m_meshIndex].m_volume == geometry)) &&
			(Clean || (geometry->GetFlags() & W3DVolumetricShadow::SHADOW_DYNAMIC)) &&
			geometry->snapshot.PublishVisit(visitCount + 1, *geometry,
				volumes[count].vertexCount, volumes[count].indexCount,
				settings.lanes ? task : nullptr, revisions[count], renderEpoch)))
		{
			++visitCount;
			prepared->visit = static_cast<unsigned short>(stable ? stable : visitCount);
			visits[count] = prepared->visit;
			if (row) RememberRow(count, *row, transform, matched, renewed, streamBlock != nullptr);
		}
	}
	// Warm the immutable allocation while the rest of the batch fills.
	if (!streamBlock && (settings.casterRuns || settings.captureVisits) && immutable)
	{
		if (const char *address = geometry->snapshot.PrefetchAddress())
			_mm_prefetch(address, _MM_HINT_T0);
	}
#endif
	++count;
	return true;
}

bool ShadowVolumeUploadBatch::Reserve(const ShadowVolumeUpload &volume,
	rts::render::ShadowStreamPageReservation &vertices,
	rts::render::ShadowStreamPageReservation &indices) const
{
	return rts::render::IsGameRendererInitialized() &&
		rts::render::IsGameRenderTargetOperational() && ShadowStreamPagePoolReady() &&
		ReserveShadowVolumeUpload(volume, vertices, indices);
}

bool ShadowVolumeUploadBatch::Upload(const ShadowVolumeUpload *group, unsigned int groupCount,
	const rts::render::ShadowStreamPageReservation &vertices,
	const rts::render::ShadowStreamPageReservation &indices) const
{
	rts::frame_timing::Scope dynamicUploadTiming(rts::frame_timing::RendererVolumeDynamicUpload);
	return UploadShadowVolumes(group, groupCount, vertices, indices, FALSE);
}

void ShadowVolumeUploadBatch::DrawUploaded(unsigned int drawIndex, unsigned int vertexStart,
	unsigned int indexStart) const
{
	// The shared upload is measured once, outside the per-draw scopes.
	rts::frame_timing::Scope dynamicDrawTiming(rts::frame_timing::RendererVolumeDynamicDraw);
	const ShadowVolumeUpload &volume = volumes[drawIndex];
	const Draw &draw = draws[drawIndex];
	if (shadowReuseStats)
	{
		++shadowReuseStats->firstTasks;
		shadowReuseStats->firstVertices += volume.vertexCount;
		shadowReuseStats->firstIndices += volume.indexCount;
	}
	RecordShadowVolumeUpload(draw.task, volume, draw.transform, vertexStart, indexStart);
	if (shadowDrawBatchingEnabled)
	{
		pending.Add(draw.transform, vertexStart, indexStart, volume.vertexCount, volume.indexCount);
		// The committed cursor is the end of this upload group, even if
		// the upload batch splits across two independently chosen pages.
		if (IsCurrent() && vertexStart + volume.vertexCount ==
			shadowVertexPageStates[shadowVertexActivePage].cursor)
			pending.Flush();
	}
	else
		DrawShadowVolume(draw.transform, vertexStart, indexStart, volume.vertexCount, volume.indexCount / 3);
}

void ShadowVolumeUploadBatch::DrawSingleton(unsigned int drawIndex) const
{
	const Draw &draw = draws[drawIndex];
	W3DVolumetricShadowRenderTask *task = draw.task;
	task->m_parentShadow->RenderDynamicMeshVolume(task, task->m_meshIndex,
		task->m_lightIndex, &draw.transform, FALSE);
}

const rts::render::ImmutableShadowGeometry *ShadowVolumeUploadBatch::Snapshot(unsigned int index) const
{
	static_assert(sizeof(Vector3) == sizeof(float) * 3, "Packed XYZ vertices");
	// Reacquire the sealed block at flush time, including after any
	// preceding palette callback. A page is a compact reference to the
	// ordinary plan, never a proof that a block survived a callback.
	const auto resolve = [&](const W3DVolumetricShadowRenderTask *task, Geometry *geometry,
		unsigned int revision, unsigned int visit, unsigned int nv, unsigned int ni)
		-> const rts::render::ImmutableShadowGeometry * {
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		if (settings.lanes && visit)
		{
			const auto *block = rts::ImmutableShadowSnapshot::ReadTaskVisit(visit, task, revision, renderEpoch);
			if (block && block->VertexCount() == nv && block->IndexCount() == ni)
			{
				++firstLanes.proven;
				return block;
			}
		}
#else
		(void)visit;
#endif
		if (task->m_geometryRevision != revision || task->m_lightIndex != 0) return nullptr;
		auto &snapshot = geometry->snapshot;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		if (settings.visit && visit)
			if (const auto *block = rts::ImmutableShadowSnapshot::MatchVisit(visit, &snapshot, nv, ni))
				return block;
#endif
		if (!(geometry->GetFlags() & W3DVolumetricShadow::SHADOW_DYNAMIC)) return nullptr;
		return snapshot.Get(*geometry, nv, ni);
	};
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	const unsigned int lane = settings.captureVisits ? visits[index] : 0;
	if (CasterPage::Tagged(lane))
	{
		const auto *entry = page.Read(lane, shadowUploadRenderEpoch);
		if (!entry) return nullptr;
		return resolve(entry->task, entry->geometry, entry->revision, entry->visit,
			CasterPage::Vertices(revisions[index]), CasterPage::Indices(revisions[index]));
	}
#else
	const unsigned int lane = 0;
#endif
	const auto &volume = volumes[index];
	return resolve(draws[index].task, volume.geometry, revisions[index], lane, volume.vertexCount, volume.indexCount);
}

bool ShadowVolumeUploadBatch::SubmitRun(const rts::render::ImmutableShadowDraw *run, unsigned int size) const
{
	rts::frame_timing::Scope timing(rts::frame_timing::RendererVolumeDynamicCommands);
	if (!rts::render::TryDrawGameImmutableShadowBatch(run, size))
	{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		if (settings.seal && shadowCounts && IsCurrent() && sealCapture.returning)
			std::memset(sealCapture.reverseVisits, 0, sizeof(sealCapture.reverseVisits));
#endif
		return false;
	}
	if (!IsCurrent()) return true;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	if (settings.seal && shadowCounts && groupLimit)
	{
		// SubmitPacked always supplies a subrange of packed for pass one.
		// Pass two may instead use the ordinary fallback, which has no
		// replay tags. Read only pinned packet data after the callback.
		const bool second = sealCapture.returning;
		const auto *slots = second ? sealCapture.reverseVisits : visits + (run - packed);
		const bool current = sealCapture.CurrentCamera();
		for (unsigned i = 0; i < size; ++i)
			sealCapture.Admit(renderEpoch, current ? slots[i] : 0, run[i], second, !i);
		if (second) std::memset(sealCapture.reverseVisits, 0, sizeof(sealCapture.reverseVisits));
	}
#endif
	// The device uses separate scratch and restores previous buffer bindings.
	// Do not publish any offsets, cursors or second-pass proofs into W3D pages.
	if (shadowCounts)
	{
		++shadowCounts->values[ShadowCounts::DrawBatches];
		shadowCounts->values[ShadowCounts::BatchedVolumes] += size;
	}
	for (unsigned int i = 0; i < size; ++i)
		Debug_Statistics::Record_DX8_Polys_And_Vertices(run[i].geometry->IndexCount() / 3,
			run[i].geometry->VertexCount(), ShaderClass::_PresetOpaqueShader);
	return true;
}

void ShadowVolumeUploadBatch::FlushImmutable(Bool secondPass)
{
	auto *lanes = settings.lanes ? (secondPass ? &secondLanes : &firstLanes) : nullptr;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	cleanPrefix = 0; // Submission can change the remainder of this caster.
	pack = nullptr;
	const bool direct = settings.casters.casterStream && immutable;
	const unsigned int first = direct ? rts::ImmutableShadowRun::SubmitPacked(*this, count, lanes, packed) :
		rts::ImmutableShadowRun::Submit(*this, count, lanes);
	if (direct && shadowCounts) casterStats.packed += first;
#else
	const unsigned int first = rts::ImmutableShadowRun::Submit(*this, count, lanes);
#endif
	if (first != count && IsCurrent())
	{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		if (direct)
		{
			// Recover only the untouched suffix. Neither a decline nor an
			// intervening callback may substitute a later mesh transform.
			for (unsigned int i = first; i < count; ++i)
			{
				if (settings.casters.page && CasterPage::Tagged(visits[i]))
				{
					if (!page.Restore(visits[i], revisions[i], draws[i], volumes[i], shadowUploadRenderEpoch))
					{
						// An unpublished ordinal can never be retried as a task.
						assert(false);
						count = 0;
						return;
					}
					if (shadowCounts) ++casterEpochStats.pageRestored;
				}
				draws[i].transform.Set(packed[i].transform);
			}
			if (shadowCounts) casterStats.restored += count - first;
		}
#endif
		// Admission declined. Disable the experiment for this render. In the
		// normal unsupported case let Flush use the original batched uploader.
		immutable = false;
		if (!secondPass && !first)
		{
			unsigned int i = 0;
			while (i < count && draws[i].task->m_geometryRevision == revisions[i]) ++i;
			if (i == count) return;
		}
		for (unsigned int i = first; i < count && IsCurrent(); ++i)
		{
			const Draw &draw = draws[i];
			auto *task = draw.task;
			if (task->m_geometryRevision == revisions[i])
				task->m_parentShadow->RenderDynamicMeshVolume(task, task->m_meshIndex,
					task->m_lightIndex, &draw.transform, secondPass);
			else
				task->m_parentShadow->RenderVolume(task, secondPass);
		}
	}
	count = 0;
}

void ShadowVolumeUploadBatch::Flush()
{
	rts::producer_cpu::ShadowFlushScope flushTiming(count ? shadowCounts : nullptr);
	if (immutable && count)
	{
		FlushImmutable(FALSE);
		if (!count) return;
	}
	rts::render::SubmitShadowVolumeUploadBatch(volumes, count, SHADOW_VERTEX_SIZE, SHADOW_INDEX_SIZE, *this);
	count = 0;
}
#endif

#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
#if defined(_M_X64) || defined(__x86_64__)
// The recorded payload stays on the task. Do not duplicate its 12 floats
// and all page metadata into another query for each member of a live run.
// This is the hit-only subset of ShadowSecondPassUploadReuseReason. The
// caller checks the epoch, freeze, active page owners and task revision.
static inline bool MatchesPreparedUpload(
	const rts::render::ShadowSecondPassUploadReuseRecord &record,
	const W3DVolumetricShadowRenderTask *task, Geometry *geometry, const Matrix3D &world,
	const rts::render::ShadowStreamPageState &vb, const rts::render::ShadowStreamPageState &ib)
{
	if (!record.valid || record.task != task || record.geometry != geometry ||
		record.geometryRevision != task->m_geometryRevision || record.renderEpoch != shadowUploadRenderEpoch ||
		record.vertexBuffer != vb.owner || record.indexBuffer != ib.owner ||
		!vb.usedThisEpoch || !ib.usedThisEpoch || vb.renderEpoch != record.renderEpoch ||
		ib.renderEpoch != record.renderEpoch || vb.discardGeneration != record.vertexDiscardGeneration ||
		ib.discardGeneration != record.indexDiscardGeneration ||
		vb.cursor > static_cast<unsigned int>(SHADOW_VERTEX_SIZE) ||
		ib.cursor > static_cast<unsigned int>(SHADOW_INDEX_SIZE) ||
		!record.vertexCount || !record.indexCount ||
		record.vertexStart >= vb.cursor || record.vertexCount > vb.cursor - record.vertexStart ||
		record.indexStart >= ib.cursor || record.indexCount > ib.cursor - record.indexStart ||
		record.vertexCount != static_cast<unsigned int>(geometry->GetNumActiveVertex()) ||
		record.indexCount != static_cast<unsigned int>(geometry->GetNumActivePolygon()) * 3U)
		return false;

	// Float equality, including signed zero and unordered comparisons, is
	// the policy used by the scalar proof. Always submit the current matrix.
	static_assert(sizeof(Vector4) == 4 * sizeof(float), "Packed transform rows");
	const __m128 x = _mm_cmpeq_ps(_mm_loadu_ps(&world[0].X), _mm_loadu_ps(record.transform));
	const __m128 y = _mm_cmpeq_ps(_mm_loadu_ps(&world[1].X), _mm_loadu_ps(record.transform + 4));
	const __m128 z = _mm_cmpeq_ps(_mm_loadu_ps(&world[2].X), _mm_loadu_ps(record.transform + 8));
	return _mm_movemask_ps(_mm_and_ps(_mm_and_ps(x, y), z)) == 15;
}
#endif

// The first draw of each second-pass group validates the renderer and page
// pool and selects a page pair. Until the next flush there are no uploads
// or renderer commands, so adjacent tasks can check those pages directly.
// Any miss follows the complete existing path, including page transitions.
static bool AppendResidentShadow(ShadowVolumeUploadBatch &batch,
	W3DVolumetricShadowRenderTask *task, Geometry *geometry, const Matrix3D &transform)
{
	if (!batch.pending.count || !batch.IsCurrent() || !shadowSecondPassFrozen ||
		!shadowReuseEnabled || !shadowReuseRunEnabled || !geometry ||
		static_cast<unsigned int>(shadowVertexActivePage) >= shadowStreamPageCount ||
		static_cast<unsigned int>(shadowIndexActivePage) >= shadowStreamPageCount)
		return false;
	const auto *upload = rts::FindShadowUpload(*task);
	if (!upload) return false;
	const auto &record = *upload;
	if (record.vertexBuffer != shadowVertexBufferOwner || record.indexBuffer != shadowIndexBufferOwner ||
		shadowVertexPageBuffers[shadowVertexActivePage] != shadowVertexBufferOwner ||
		shadowIndexPageBuffers[shadowIndexActivePage] != shadowIndexBufferOwner)
		return false;

	rts::render::ShadowStreamPageState &vb = shadowVertexPageStates[shadowVertexActivePage];
	rts::render::ShadowStreamPageState &ib = shadowIndexPageStates[shadowIndexActivePage];
#if defined(_M_X64) || defined(__x86_64__)
	if (shadowPreparedSecond)
	{
		const bool hit = MatchesPreparedUpload(record, task, geometry, transform, vb, ib);
#ifndef NDEBUG
		// Differential check against the complete policy, including misses.
		rts::render::ShadowSecondPassUploadReuseQuery reference;
		InitializeShadowUploadReuseQuery(&reference, task, geometry, &transform, task->m_geometryRevision,
			static_cast<unsigned int>(geometry->GetNumActiveVertex()),
			static_cast<unsigned int>(geometry->GetNumActivePolygon()) * 3U, &vb, &ib);
		assert(hit == rts::render::CanReuseShadowSecondPassUpload(record, reference));
#endif
		if (!hit) return false;
	}
	else
#endif
	{
		rts::render::ShadowSecondPassUploadReuseQuery query;
		InitializeShadowUploadReuseQuery(&query, task, geometry, &transform, task->m_geometryRevision,
			static_cast<unsigned int>(geometry->GetNumActiveVertex()),
			static_cast<unsigned int>(geometry->GetNumActivePolygon()) * 3U, &vb, &ib);
		if (!rts::render::CanReuseShadowSecondPassUpload(record, query)) return false;
	}

	rts::frame_timing::Scope timing(rts::frame_timing::RendererVolumeDynamicDraw);
	if (shadowCounts) ++shadowCounts->values[ShadowCounts::SecondReuseHits];
	if (shadowReuseStats)
	{
		++shadowReuseStats->secondTasks;
		++shadowReuseStats->eligible;
		++shadowReuseStats->hits;
		shadowReuseStats->reusedBytes += record.vertexCount * sizeof(SHADOW_DYNAMIC_VOLUME_VERTEX) +
			record.indexCount * sizeof(short);
	}
	const unsigned int sequence = NextShadowPageUseSequence();
	rts::render::MarkShadowStreamPageUsed(&vb, shadowUploadRenderEpoch, sequence);
	rts::render::MarkShadowStreamPageUsed(&ib, shadowUploadRenderEpoch, sequence);
	batch.pending.Add(transform, record.vertexStart, record.indexStart, record.vertexCount, record.indexCount);
	return true;
}

// Resolve only through live owner storage. Neither the cached mesh nor
// its geometry may be read until the corresponding binding is proven.
inline bool ShadowVolumeUploadBatch::Binding::operator()(const W3DVolumetricShadow &owner,
	int slot, int light) const
{
	if (!owner.m_geometry || !owner.m_robj || slot >= owner.m_geometry->getMeshCount() ||
		slot >= MAX_SHADOW_CASTER_MESHES || light >= MAX_SHADOW_LIGHTS ||
		&owner.m_tasks[light][slot] != draw.task ||
		owner.m_tasks[light][slot].m_volume != draw.geometry || owner.m_tasks[light][slot].m_vertexSlot)
		return false;
	const int model = owner.m_geometry->casterModel(slot);
	if (model < 0) return owner.m_robj == draw.mesh;
#if defined(_M_X64) || defined(__x86_64__)
	// A custom lookup belongs to RenderVolume, never a speculative check.
	if (rts::animation::IsPlainMesh<HLodClass>(*owner.m_robj))
		return static_cast<HLodClass *>(owner.m_robj)->Peek_Shadow_Model(model) == draw.mesh;
#endif
	return false;
}

void ShadowVolumeUploadBatch::DrawPrepared(const PreparedShadowVolume &draw, Bool secondPass)
{
	if (!IsCurrent() || !draw.task) return;
	W3DVolumetricShadowRenderTask *task = draw.task;
	const Binding bound{draw};
	if (rts::ShadowPassWalk::PreparedBound(*this, draw, bound) && !draw.geometry->staticUploadPending &&
		(draw.geometry->GetFlags() & W3DVolumetricShadow::SHADOW_DYNAMIC))
	{
		// Validate_Transform is a no-op for a root or a clean direct
		// child of a root. Nested and dirty hierarchies use full validation.
		RenderObjClass *parent = draw.mesh->Get_Container();
		if (parent && (parent->Get_Container() || parent->Are_Sub_Object_Transforms_Dirty()))
		{
			const auto status = rts::ShadowPassWalk::ValidatePrepared(*this, draw,
				[&](const W3DVolumetricShadow &owner, int slot, int light) {
					return bound(owner, slot, light) && !draw.geometry->staticUploadPending &&
						(draw.geometry->GetFlags() & W3DVolumetricShadow::SHADOW_DYNAMIC);
				});
			if (status == rts::ShadowPassWalk::Retired) return;
			if (status == rts::ShadowPassWalk::UseTaskList)
			{
				if (task->m_parentShadow) task->m_parentShadow->RenderVolume(task, secondPass, this);
				return;
			}
		}
		const Matrix3D &world = draw.mesh->Get_Transform_No_Validity_Check();
		if (!secondPass && Add(task, draw.geometry, world, &draw))
			return;
		if (secondPass)
		{
			if (immutable)
			{
				if (shadowSecondPassFrozen && Add(task, draw.geometry, world))
				{
					if (count == OriginalTasks) FlushImmutable(TRUE);
					return;
				}
				// Flush earlier draws before switching to the reference path.
				FlushImmutable(TRUE);
				immutable = false;
				if (IsCurrent()) task->m_parentShadow->RenderVolume(task, TRUE, this);
				return;
			}
			if (!AppendResidentShadow(*this, task, draw.geometry, world))
			{
				// The cold upload can flush pending draws and detach this
				// mesh. Never carry the borrowed transform across that call.
				const Matrix3D copy(world);
				task->m_parentShadow->RenderDynamicMeshVolume(task, task->m_meshIndex,
					task->m_lightIndex, &copy, TRUE, this);
			}
			return;
		}
	}
	if (task->m_parentShadow) task->m_parentShadow->RenderVolume(task, secondPass, this);
}
#endif

#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG) && (defined(_M_X64) || defined(__x86_64__))
// Submit only an adjacent prefix of this pass. Check slots and read
// transforms afresh, even when an immutable copy of the shape survived.
unsigned int W3DVolumetricShadow::TryRenderStaticRun(W3DBufferManager::W3DVertexBuffer *&vb,
	W3DVolumetricShadowRenderTask *&first, bool &streaming)
{
	rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererVolumeSubmit);
	const unsigned int epoch = shadowUploadRenderEpoch;
	if (!rts::render::IsGameRendererInitialized() ||
		!rts::render::IsGameRenderTargetOperational() || !ShadowStreamPagePoolReady())
		return 0;
	DX8VertexBufferClass *vertices = vb->m_DX8VertexBuffer;
	if (!vertices || !vertices->Is_Valid()) return 0;

	DX8IndexBufferClass *indices = nullptr;
	rts::StaticShadowRun<rts::render::GameShadowDraw, rts::render::RENDER_SHADOW_VOLUME_MAX> run;
	Matrix3D transforms[rts::render::RENDER_SHADOW_VOLUME_MAX];
	rts::ShadowStreamRun stream(streaming && ShadowOptions().lanes ? &staticLanes : nullptr);
	auto *page = vb;
	W3DVolumetricShadowRenderTask *cursor = first;
	while (cursor && (streaming ? stream.count : run.count) < rts::render::RENDER_SHADOW_VOLUME_MAX)
	{
		W3DVolumetricShadow *shadow = cursor->m_parentShadow;
		const Int meshIndex = cursor->m_meshIndex;
		if (!shadow || cursor->m_lightIndex != 0 || meshIndex >= MAX_SHADOW_CASTER_MESHES)
			break;
		Geometry *geometry = shadow->m_tasks[0][meshIndex].m_volume;
		const auto *vs = shadow->m_tasks[0][meshIndex].m_vertexSlot;
		const auto *is = shadow->m_tasks[0][meshIndex].m_indexSlot;
		if (!geometry || (geometry->GetFlags() & SHADOW_DYNAMIC) ||
			!vs || vs->m_VB != page || !is || !is->m_IB)
			break;
		DX8IndexBufferClass *ib = is->m_IB->m_DX8IndexBuffer;
		if (!ib || (!streaming && indices && indices != ib) || !ib->Is_Valid()) break;
		const Int nv = geometry->GetNumActiveVertex();
		const Int np = geometry->GetNumActivePolygon();
		if (nv <= 0 || np <= 0 || nv > vs->m_size || np > is->m_size / 3 ||
			vs->m_start < 0 || is->m_start < 0)
			break;

		// Never look ahead through a virtual callback or a hierarchy whose
		// validation could update an earlier sibling before it is submitted.
		RenderObjClass *mesh = shadow->m_robj;
		if (!mesh || !shadow->m_geometry) break;
		const Int model = shadow->m_geometry->casterModel(meshIndex);
		if (model >= 0)
		{
			if (!rts::animation::IsPlainMesh<HLodClass>(*mesh)) break;
			HLodClass *root = static_cast<HLodClass *>(mesh);
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
			if (ShadowOptions().casterState) mesh = root->Peek_Shadow_Model(model);
			else
#endif
				mesh = root->Peek_Lod_Model(0, model);
		}
		if (!mesh || !IsPlainShadowMesh(*mesh)) break;
		RenderObjClass *parent = mesh->Get_Container();
		if (parent && (parent != shadow->m_robj || parent->Get_Container() ||
			parent->Are_Sub_Object_Transforms_Dirty())) break;
		if (streaming)
		{
			// Slot identity is still authoritative. Never use a mirror to
			// bypass an invalid, incomplete or retired pool allocation.
			auto *buffer = page->m_DX8VertexBuffer;
			if (!buffer || !buffer->Is_Valid() || geometry->staticUploadPending ||
				vs->m_start > buffer->Get_Vertex_Count() - nv ||
				is->m_start > ib->Get_Index_Count() - np * 3)
				break;
			const auto *block = geometry->snapshot.Peek(nv, np * 3);
			rts::ShadowStreamCursor<W3DBufferManager::W3DVertexBuffer, W3DVolumetricShadowRenderTask>
				next = {page, cursor};
			if (!block || !next.Advance() ||
				!stream.Append(block, mesh->Get_Transform_No_Validity_Check()))
				break;
			page = next.buffer;
			cursor = next.task;
			continue;
		}
		transforms[run.count] = mesh->Get_Transform_No_Validity_Check();
		const rts::render::GameShadowDraw draw = { &transforms[run.count],
			static_cast<unsigned int>(vs->m_start), static_cast<unsigned int>(nv),
			static_cast<unsigned int>(is->m_start), static_cast<unsigned int>(np) * 3U };
		if (!run.append(ib, draw, vertices->Get_Vertex_Count(), ib->Get_Index_Count())) break;
		indices = ib;
		cursor = static_cast<W3DVolumetricShadowRenderTask *>(cursor->m_nextTask);
	}
	if (epoch != shadowUploadRenderEpoch) return 0;
	if (streaming)
	{
		if (!stream.count) return 0;
		rts::frame_timing::Scope staticDrawTiming(rts::frame_timing::RendererVolumeStaticDraw);
		if (!rts::render::TryDrawGameImmutableShadowBatch(stream.draws, stream.count))
		{
			streaming = false;
			return 0;
		}
		if (epoch == shadowUploadRenderEpoch)
		{
			vb = page;
			first = cursor;
			for (unsigned int i = 0; i < stream.count; ++i)
				Debug_Statistics::Record_DX8_Polys_And_Vertices(stream.draws[i].geometry->IndexCount() / 3,
					stream.draws[i].geometry->VertexCount(), ShaderClass::_PresetOpaqueShader);
		}
		return stream.count;
	}
	if (!run.count) return 0;

	rts::frame_timing::Scope staticDrawTiming(rts::frame_timing::RendererVolumeStaticDraw);
	const rts::render::GameShadowDraw &draw = run.draws[0];
	const bool submitted = run.count > 1 ?
		rts::render::TryDrawGameShadowBatch(indices, vertices, run.draws, run.count) :
		rts::render::TryDrawGameShadowVolume(indices, vertices, *draw.transform,
			static_cast<unsigned short>(draw.vertexStart), static_cast<unsigned short>(draw.indexStart),
			static_cast<unsigned short>(draw.indexCount / 3), static_cast<unsigned short>(draw.vertexCount));
	// False is a pre-submission rejection. Never replay a consumed command,
	// including one that encountered device recovery during submission.
	if (!submitted) return 0;
	if (epoch == shadowUploadRenderEpoch)
	{
		first = cursor;
		lastActiveVertexBuffer = vertices;
		for (unsigned int i = 0; i < run.count; ++i)
			Debug_Statistics::Record_DX8_Polys_And_Vertices(run.draws[i].indexCount / 3,
				run.draws[i].vertexCount, ShaderClass::_PresetOpaqueShader);
	}
	return run.count;
}
#endif

void W3DVolumetricShadow::RenderVolume(W3DVolumetricShadowRenderTask *task, Bool secondPass,
	ShadowVolumeUploadBatch *batch)
{
	rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererVolumeSubmit);
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
	// A replaced prepared task or a plan overflow resumes linked-list
	// submission. Never carry an immutable prefix across that boundary.
	if (batch && secondPass && batch->immutable)
	{
		batch->FlushImmutable(TRUE);
		batch->immutable = false;
		if (!batch->IsCurrent()) return;
	}
#endif
	if (task == 0)
		return;
	Int meshIndex=task->m_meshIndex;
	Int lightIndex=task->m_lightIndex;
	RenderObjClass *mesh = nullptr;
#if defined(_WIN64)
	// A prepared task can still exist after its geometry was removed.
	// Ordinary re-resolution must not consume a retired slot either.
	if (!m_geometry || !m_robj || meshIndex >= m_geometry->getMeshCount() ||
		meshIndex >= MAX_SHADOW_CASTER_MESHES || lightIndex >= MAX_SHADOW_LIGHTS ||
		!m_tasks[0][meshIndex].m_volume || !m_tasks[lightIndex][meshIndex].m_volume) return;
	const rts::ShadowPassWalk live(shadowUploadRenderEpoch);
	const auto revision = task->m_geometryRevision;
	const auto *slot = m_tasks[lightIndex][meshIndex].m_volume;
	const auto *source = m_geometry;
	auto *const root = m_robj;
#endif
	const Int model = m_geometry->getMesh(meshIndex)->m_meshRobjIndex;
#if defined(_WIN64)
#if defined(_M_X64) || defined(__x86_64__)
	const bool plain = model >= 0 && rts::animation::IsPlainMesh<HLodClass>(*root);
#endif
	const auto current = [&] {
		if (!live.IsCurrent() || task->m_geometryRevision != revision || m_geometry != source ||
			m_robj != root || m_tasks[lightIndex][meshIndex].m_volume != slot || !m_tasks[0][meshIndex].m_volume ||
			meshIndex >= m_geometry->getMeshCount() || m_geometry->getMesh(meshIndex)->m_meshRobjIndex != model)
			return false;
		if (model < 0) return root == mesh;
#if defined(_M_X64) || defined(__x86_64__)
		if (plain) return static_cast<HLodClass *>(root)->Peek_Shadow_Model(model) == mesh;
#endif
		// Custom hierarchies use their original virtual lookup below.
		return true;
	};
#endif
	mesh = model >= 0 ? static_cast<HLodClass *>(m_robj)->Peek_Lod_Model(0, model) : m_robj;
#if defined(_WIN64)
	if (!current()) return;
#endif
	if (!mesh) return;
#if defined(_WIN64)
	const rts::ShadowPassWalk::MeshPin<RenderObjClass *> pin(mesh);
	auto *const parent = mesh->Get_Container();
	const auto stillBound = [&] {
		return current() && pin.HasOtherReference() && mesh->Get_Container() == parent;
	};
#endif

#ifdef SV_DEBUG_BOUNDS
	const rts::ShadowPassWalk boundsWalk(shadowUploadRenderEpoch);
	const Matrix3D &boundsWorld = mesh->Get_Transform();
	if (!boundsWalk.IsCurrent()) return;
#if defined(_WIN64)
	if (!stillBound()) return;
#endif
	RenderMeshVolumeBounds(meshIndex, lightIndex, &boundsWorld);
	if (!boundsWalk.IsCurrent()) return;
#if defined(_WIN64)
	if (!stillBound()) return;
#endif
#endif
	const Bool dynamicVolume=(m_tasks[0][meshIndex].m_volume->GetFlags() & SHADOW_DYNAMIC) != 0;
	const Matrix3D &transform=mesh->Get_Transform();
#if defined(_WIN64)
	if (!stillBound()) return;
#endif
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
	if (batch && !secondPass)
	{
		if (dynamicVolume && batch->Add(task,m_tasks[lightIndex][meshIndex].m_volume,transform))
			return;
		batch->Flush();
		if (!stillBound()) return;
	}
	if (batch && secondPass && dynamicVolume &&
		AppendResidentShadow(*batch, task, m_tasks[lightIndex][meshIndex].m_volume, transform))
		return;
	if (batch && secondPass && !dynamicVolume)
	{
		batch->pending.Flush();
		if (!stillBound()) return;
	}
#else
	(void)batch;
#endif
	if (dynamicVolume)
		RenderDynamicMeshVolume(task,meshIndex,lightIndex,&transform,secondPass,batch);
	else
		RenderMeshVolume(meshIndex,lightIndex,&transform);
}

void W3DVolumetricShadow::RenderMeshVolume(Int meshIndex, Int lightIndex, const Matrix3D *meshXform)
{
	const rts::ShadowPassWalk walk(shadowUploadRenderEpoch);
	Geometry *geometry;
	Int numVerts, numPolys, numIndex;

	if (!rts::render::IsGameRendererInitialized() ||
		!rts::render::IsGameRenderTargetOperational() ||
		!ShadowStreamPagePoolReady())
		return;

	geometry = m_tasks[lightIndex][meshIndex].m_volume;

	//
	// if our count is out of sync with our geometry data something
	// is wrong here
	//
	assert( geometry );

	// get geometry requirements
	numVerts = geometry->GetNumActiveVertex();
	numPolys = geometry->GetNumActivePolygon();
	numIndex = numPolys * 3;

	// reject shadows with no data
	if( numVerts == 0 || numPolys == 0 )
		return;

	rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_WORLD, *meshXform);
	if (!walk.IsCurrent()) return;

	W3DBufferManager::W3DVertexBufferSlot *vbSlot=m_tasks[lightIndex][meshIndex].m_vertexSlot;
	if (!vbSlot || vbSlot->m_VB == nullptr ||
		vbSlot->m_VB->m_DX8VertexBuffer == nullptr ||
		!vbSlot->m_VB->m_DX8VertexBuffer->Is_Valid())
		return;
	lastActiveVertexBuffer = vbSlot->m_VB->m_DX8VertexBuffer;
	rts::render::SetGameVertexBuffer(vbSlot->m_VB->m_DX8VertexBuffer);
	if (!walk.IsCurrent()) return;
	rts::render::SetGameVertexShader(SHADOW_STATIC_VOLUME_FVF);
	if (!walk.IsCurrent()) return;

	DEBUG_ASSERTCRASH(vbSlot->m_size >= numVerts,("Overflowing Shadow Vertex Buffer Slot"));

	W3DBufferManager::W3DIndexBufferSlot *ibSlot=m_tasks[lightIndex][meshIndex].m_indexSlot;
	if (!ibSlot || ibSlot->m_IB == nullptr ||
		ibSlot->m_IB->m_DX8IndexBuffer == nullptr ||
		!ibSlot->m_IB->m_DX8IndexBuffer->Is_Valid())
		return;

	// Admitted submission only; earlier world/VB/FVF preparation is outside.
	rts::frame_timing::Scope staticDrawTiming(rts::frame_timing::RendererVolumeStaticDraw);

	DEBUG_ASSERTCRASH(ibSlot->m_size >= numIndex,("Overflowing Shadow Index Buffer Slot"));

	rts::render::SetGameIndexBuffer(ibSlot->m_IB->m_DX8IndexBuffer,
		static_cast<unsigned short>(vbSlot->m_start));
	if (!walk.IsCurrent()) return;
	Debug_Statistics::Record_DX8_Polys_And_Vertices(numPolys, numVerts,
		ShaderClass::_PresetOpaqueShader);
	rts::render::DrawGameTriangles(static_cast<unsigned short>(ibSlot->m_start),
		static_cast<unsigned short>(numPolys), 0,
		static_cast<unsigned short>(numVerts));

}

void W3DVolumetricShadow::RenderDynamicMeshVolume(W3DVolumetricShadowRenderTask *task, Int meshIndex, Int lightIndex, const Matrix3D *meshXform, Bool secondPass,
	ShadowVolumeUploadBatch *batch)
{
	(void)batch;
	Geometry *geometry;
	Int numVerts, numPolys, numIndex;

	if (!rts::render::IsGameRendererInitialized() ||
		!rts::render::IsGameRenderTargetOperational() ||
		!ShadowStreamPagePoolReady())
		return;


	geometry = m_tasks[lightIndex][meshIndex].m_volume;

	//
	// if our count is out of sync with our geometry data something
	// is wrong here
	//
	assert( geometry );

	// get geometry requirements
	numVerts = geometry->GetNumActiveVertex();
	numPolys = geometry->GetNumActivePolygon();
	numIndex = numPolys * 3;

	// reject shadows with no data
	if( numVerts == 0 || numPolys == 0 )
		return;

	rts::frame_timing::Scope dynamicDrawTiming(rts::frame_timing::RendererVolumeDynamicDraw);
	Bool reusedUpload=FALSE;
#if defined(_WIN64)
	int vertexPageIndex=-1;
	int indexPageIndex=-1;
	rts::render::ShadowSecondPassUploadReuseQuery reuseQuery;
	const rts::render::ShadowStreamPageState *reuseVertexPage=0;
	const rts::render::ShadowStreamPageState *reuseIndexPage=0;
	const auto *upload = secondPass && task ? rts::FindShadowUpload(*task) : nullptr;
	if (upload)
	{
		vertexPageIndex=FindShadowVertexPage(upload->vertexBuffer);
		indexPageIndex=FindShadowIndexPage(upload->indexBuffer);
		if (vertexPageIndex >= 0) reuseVertexPage=&shadowVertexPageStates[vertexPageIndex];
		if (indexPageIndex >= 0) reuseIndexPage=&shadowIndexPageStates[indexPageIndex];
	}
	InitializeShadowUploadReuseQuery(&reuseQuery, task, geometry, meshXform,
		task != 0 ? task->m_geometryRevision : 0,
		static_cast<unsigned int>(numVerts), static_cast<unsigned int>(numIndex),
		reuseVertexPage, reuseIndexPage);
	rts::render::ShadowUploadReuseMissReason reuseReason=rts::render::ShadowReuseMissingProof;
	if (upload)
		reuseReason=rts::render::ShadowSecondPassUploadReuseReason(*upload, reuseQuery);
#if !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
	if (shadowReuseEnabled && secondPass && task != 0)
		reusedUpload=reuseReason==rts::render::ShadowReuseHit;
#endif
	if (shadowCounts && reusedUpload) ++shadowCounts->values[ShadowCounts::SecondReuseHits];
	if (shadowReuseStats)
	{
		rts::render::ShadowStreamReuseRow &stats=*shadowReuseStats;
		if (!secondPass) { ++stats.firstTasks; stats.firstVertices+=numVerts; stats.firstIndices+=numIndex; }
		else
		{
			++stats.secondTasks;
			if (reuseReason==rts::render::ShadowReuseHit) ++stats.eligible;
			if (reusedUpload) { ++stats.hits; stats.reusedBytes+=numVerts*sizeof(SHADOW_DYNAMIC_VOLUME_VERTEX)+numIndex*sizeof(short); }
			else
			{
				++stats.misses;
				if (!shadowReuseEnabled) ++stats.missDisabled;
				else switch (reuseReason)
				{
				case rts::render::ShadowReuseGeometryChanged: ++stats.missGeometry; break;
				case rts::render::ShadowReuseTransformChanged: ++stats.missTransform; break;
				case rts::render::ShadowReuseVertexDiscarded: ++stats.missVertexGeneration; break;
				case rts::render::ShadowReuseIndexDiscarded: ++stats.missIndexGeneration; break;
				case rts::render::ShadowReuseRangeInvalid: ++stats.missRange; break;
				default: ++stats.missProof; break;
				}
			}
		}
		if (numVerts>SHADOW_VERTEX_SIZE || numIndex>SHADOW_INDEX_SIZE) ++stats.oversized;
	}
#endif
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
	if (batch && secondPass && (!reusedUpload || vertexPageIndex != shadowVertexActivePage ||
		indexPageIndex != shadowIndexActivePage))
	{
		const auto revision = task ? task->m_geometryRevision : 0;
		batch->pending.Flush();
		if (!batch->IsCurrent() || (task && task->m_geometryRevision != revision) ||
			m_tasks[lightIndex][meshIndex].m_volume != geometry) return;
	}
#endif
	unsigned int drawVertexStart=0;
	unsigned int drawIndexStart=0;
	if (reusedUpload)
	{
#if defined(_WIN64)
		drawVertexStart=upload->vertexStart;
		drawIndexStart=upload->indexStart;
		shadowVertexBufferOwner=shadowVertexPageBuffers[vertexPageIndex];
		shadowIndexBufferOwner=shadowIndexPageBuffers[indexPageIndex];
		shadowVertexActivePage=vertexPageIndex;
		shadowIndexActivePage=indexPageIndex;
		const unsigned int pageUseSequence=NextShadowPageUseSequence();
		rts::render::MarkShadowStreamPageUsed(&shadowVertexPageStates[vertexPageIndex],
			shadowUploadRenderEpoch,pageUseSequence);
		rts::render::MarkShadowStreamPageUsed(&shadowIndexPageStates[indexPageIndex],
			shadowUploadRenderEpoch,pageUseSequence);
#endif
	}
	else
	{
		rts::frame_timing::Scope dynamicUploadTiming(rts::frame_timing::RendererVolumeDynamicUpload);
		const ShadowVolumeUpload volume={ geometry, static_cast<unsigned int>(numVerts),
			static_cast<unsigned int>(numIndex) };
		rts::render::ShadowStreamPageReservation vertexReservation;
		rts::render::ShadowStreamPageReservation indexReservation;
		if (!ReserveShadowVolumeUpload(volume,vertexReservation,indexReservation) ||
			!UploadShadowVolumes(&volume,1,vertexReservation,indexReservation,secondPass))
		{
			if (vertexReservation.valid && vertexReservation.renderEpoch != shadowUploadRenderEpoch) return;
			ResetVolumetricStreamAfterUploadFailure();
			return;
		}
		// Releasing the last page pin can itself service a callback.
		if (vertexReservation.renderEpoch != shadowUploadRenderEpoch) return;
		dynamicUploadTiming.finish();
		drawVertexStart=vertexReservation.start;
		drawIndexStart=indexReservation.start;
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
		if (!secondPass && task != 0)
			RecordShadowVolumeUpload(task,volume,*meshXform,drawVertexStart,drawIndexStart);
#endif
	}
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
	if (batch && secondPass && reusedUpload)
	{
		batch->pending.Add(*meshXform, drawVertexStart, drawIndexStart, numVerts, numIndex);
		return;
	}
#endif
	DrawShadowVolume(*meshXform,drawVertexStart,drawIndexStart,numVerts,numPolys);
}

/** Debug function to draw bounding boxes around shadow volumes */
void W3DVolumetricShadow::RenderMeshVolumeBounds(Int meshIndex, Int lightIndex, const Matrix3D *meshXform)
{
	Geometry *geometry;
	Int numVerts, numPolys, numIndex;
	SHADOW_DYNAMIC_VOLUME_VERTEX* pvVertices;
	UnsignedShort *pvIndices;
	int vertexPageIndex, indexPageIndex;
	unsigned int pageUseSequence;
	rts::render::ShadowStreamPageReservation vertexReservation;
	rts::render::ShadowStreamPageReservation indexReservation;
	// Vertex Positions as a function of the box extents
	static Vector3						_BoxVerts[8] =
	{
		Vector3(  1.0f, 1.0f, 1.0f ),		// +z ring of 4 verts
		Vector3( -1.0f, 1.0f, 1.0f ),
		Vector3( -1.0f,-1.0f, 1.0f ),
		Vector3(  1.0f,-1.0f, 1.0f ),

		Vector3(  1.0f, 1.0f,-1.0f ),		// -z ring of 4 verts;
		Vector3( -1.0f, 1.0f,-1.0f ),
		Vector3( -1.0f,-1.0f,-1.0f ),
		Vector3(  1.0f,-1.0f,-1.0f ),
	};
	// Face Connectivity
	static Vector3i					_BoxFaces[12] =
	{
		Vector3i( 0,1,2 ),		// +z faces
		Vector3i( 0,2,3 ),
		Vector3i( 4,7,6 ),		// -z faces
		Vector3i( 4,6,5 ),
		Vector3i( 0,3,7 ),		// +x faces
		Vector3i( 0,7,4 ),
		Vector3i( 1,5,6 ),		// -x faces
		Vector3i( 1,6,2 ),
		Vector3i( 4,5,1 ),		// +y faces
		Vector3i( 4,1,0 ),
		Vector3i( 3,2,6 ),		// -y faces
		Vector3i( 3,6,7 )
	};

	static Vector3 verts[8];

	if (!rts::render::IsGameRendererInitialized() ||
		!rts::render::IsGameRenderTargetOperational() ||
		!rts::render::GameRendererSupportsStencil() ||
		!ShadowStreamPagePoolReady())
		return;	//need a live renderer with a stencil attachment.

	Vector3 meshPosition;
	meshXform->Get_Translation(&meshPosition);	//current mesh position

	geometry = m_tasks[lightIndex][meshIndex].m_volume;
	if (geometry == nullptr)
		return;
	AABoxClass &aab=geometry->getBoundingBox();

	// compute the vertex positions
	meshPosition += aab.Center;	//get world space position of bounding box

	for (int ivert=0; ivert<8; ivert++)
	{
		verts[ivert].X = meshPosition.X + _BoxVerts[ivert][0] * aab.Extent.X;
		verts[ivert].Y = meshPosition.Y + _BoxVerts[ivert][1] * aab.Extent.Y;
		verts[ivert].Z = meshPosition.Z + _BoxVerts[ivert][2] * aab.Extent.Z;
	}

	//
	// if our count is out of sync with our geometry data something
	// is wrong here
	//
	assert( geometry );

	// get geometry requirements
	numVerts = 8;
	numPolys = 12;
	numIndex = numPolys * 3;

	// reject shadows with no data
	if( numVerts == 0 || numPolys == 0 )
		return;

	pageUseSequence=NextShadowPageUseSequence();
	if (!rts::render::ReserveShadowStreamPageAppend(shadowVertexPageStates,
		shadowStreamPageCount,shadowVertexActivePage,shadowUploadRenderEpoch,
		static_cast<unsigned int>(SHADOW_VERTEX_SIZE),static_cast<unsigned int>(numVerts),
		pageUseSequence,&vertexReservation) ||
		!rts::render::ReserveShadowStreamPageAppend(shadowIndexPageStates,
			shadowStreamPageCount,shadowIndexActivePage,shadowUploadRenderEpoch,
			static_cast<unsigned int>(SHADOW_INDEX_SIZE),static_cast<unsigned int>(numIndex),
			pageUseSequence,&indexReservation))
	{
		ResetVolumetricStreamAfterUploadFailure();
		return;
	}
	vertexPageIndex=static_cast<int>(vertexReservation.pageIndex);
	indexPageIndex=static_cast<int>(indexReservation.pageIndex);
	shadowVertexActivePage=vertexPageIndex;
	shadowIndexActivePage=indexPageIndex;
	shadowVertexBufferOwner=shadowVertexPageBuffers[vertexPageIndex];
	shadowIndexBufferOwner=shadowIndexPageBuffers[indexPageIndex];
	nShadowVertsInBuf=vertexReservation.discard ? SHADOW_VERTEX_SIZE :
		static_cast<int>(shadowVertexPageStates[vertexPageIndex].cursor);
	nShadowIndicesInBuf=indexReservation.discard ? SHADOW_INDEX_SIZE :
		static_cast<int>(shadowIndexPageStates[indexPageIndex].cursor);
	nShadowStartBatchVertex=static_cast<int>(vertexReservation.start);
	nShadowStartBatchIndex=static_cast<int>(indexReservation.start);

	if (rts::render::Native_W3D_Stream_Needs_Discard(nShadowVertsInBuf,
		SHADOW_VERTEX_SIZE, numVerts))	//check if room for model verts
	{	//flush the buffer by drawing the contents and re-locking again
		if (!shadowVertexBufferOwner->Lock_Buffer(0,
			static_cast<size_t>(numVerts) * sizeof(SHADOW_DYNAMIC_VOLUME_VERTEX),
			NATIVE_BUFFER_LOCK_DISCARD, reinterpret_cast<void **>(&pvVertices)))
		{
			ResetVolumetricStreamAfterUploadFailure();
			return;
		}
		nShadowVertsInBuf=0;
		nShadowStartBatchVertex=0;
	}
	else
	{	if (!shadowVertexBufferOwner->Lock_Buffer(
			static_cast<size_t>(nShadowVertsInBuf) * sizeof(SHADOW_DYNAMIC_VOLUME_VERTEX),
			static_cast<size_t>(numVerts) * sizeof(SHADOW_DYNAMIC_VOLUME_VERTEX),
			NATIVE_BUFFER_LOCK_NO_OVERWRITE, reinterpret_cast<void **>(&pvVertices)))
		{
			ResetVolumetricStreamAfterUploadFailure();
			return;
		}
	}
	if (pvVertices == nullptr)
	{
		shadowVertexBufferOwner->Unlock_Buffer();
		ResetVolumetricStreamAfterUploadFailure();
		return;
	}
	srand(0x1345465);
	if(pvVertices)
	{	for (Int i=0; i<8; i++)
		{
			pvVertices->x=verts[i][0];
			pvVertices->y=verts[i][1];
			pvVertices->z=verts[i][2];
#ifdef SV_DEBUG
			pvVertices->diffuse=(rand()%255) | ((rand()%255)<<8) | ((rand()%255)<<16);
#endif
			pvVertices++;
		}
	}

	if (!shadowVertexBufferOwner->Unlock_Buffer())
	{
		ResetVolumetricStreamAfterUploadFailure();
		return;
	}
	if (!rts::render::CommitShadowStreamPageAppend(shadowVertexPageStates,
		shadowStreamPageCount,static_cast<unsigned int>(SHADOW_VERTEX_SIZE),vertexReservation))
	{
		ResetVolumetricStreamAfterUploadFailure();
		return;
	}
	nShadowVertsInBuf=static_cast<int>(shadowVertexPageStates[vertexPageIndex].cursor);
	nShadowStartBatchVertex=static_cast<int>(vertexReservation.start);

	if (rts::render::Native_W3D_Stream_Needs_Discard(nShadowIndicesInBuf,
		SHADOW_INDEX_SIZE, numIndex))	//check if room for model verts
	{	//flush the buffer by drawing the contents and re-locking again
		if (!shadowIndexBufferOwner->Lock_Buffer(0,
			static_cast<size_t>(numIndex) * sizeof(short),
			NATIVE_BUFFER_LOCK_DISCARD, reinterpret_cast<void **>(&pvIndices)))
		{
			ResetVolumetricStreamAfterUploadFailure();
			return;
		}
		nShadowIndicesInBuf=0;
		nShadowStartBatchIndex=0;
	}
	else
	{	if (!shadowIndexBufferOwner->Lock_Buffer(
			static_cast<size_t>(nShadowIndicesInBuf) * sizeof(short),
			static_cast<size_t>(numIndex) * sizeof(short),
			NATIVE_BUFFER_LOCK_NO_OVERWRITE, reinterpret_cast<void **>(&pvIndices)))
		{
			ResetVolumetricStreamAfterUploadFailure();
			return;
		}
	}
	if (pvIndices == nullptr)
	{
		shadowIndexBufferOwner->Unlock_Buffer();
		ResetVolumetricStreamAfterUploadFailure();
		return;
	}


	if(pvIndices)
	{
		for (Int i=0; i<numPolys; i++,pvIndices+=3)
		{
			pvIndices[0] = _BoxFaces[i][0];
			pvIndices[1] = _BoxFaces[i][1];
			pvIndices[2] = _BoxFaces[i][2];
		}
	}

	if (!shadowIndexBufferOwner->Unlock_Buffer())
	{
		ResetVolumetricStreamAfterUploadFailure();
		return;
	}
	if (!rts::render::CommitShadowStreamPageAppend(shadowIndexPageStates,
		shadowStreamPageCount,static_cast<unsigned int>(SHADOW_INDEX_SIZE),indexReservation))
	{
		ResetVolumetricStreamAfterUploadFailure();
		return;
	}
	nShadowIndicesInBuf=static_cast<int>(shadowIndexPageStates[indexPageIndex].cursor);
	nShadowStartBatchIndex=static_cast<int>(indexReservation.start);

	rts::render::SetGameIndexBuffer(shadowIndexBufferOwner,
		static_cast<unsigned short>(vertexReservation.start));

	// The box vertices are already in world space, so use the identity transform.
	Matrix4x4 mWorld(1);
	rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_WORLD, mWorld);
	lastActiveVertexBuffer = shadowVertexBufferOwner;
	rts::render::SetGameVertexBuffer(shadowVertexBufferOwner);
	rts::render::SetGameVertexShader(SHADOW_DYNAMIC_VOLUME_FVF);
	rts::render::DrawGameTriangles(static_cast<unsigned short>(indexReservation.start),
		static_cast<unsigned short>(numPolys), 0,
		static_cast<unsigned short>(numVerts));
	nShadowVertsInBuf=static_cast<int>(shadowVertexPageStates[vertexPageIndex].cursor);
	nShadowIndicesInBuf=static_cast<int>(shadowIndexPageStates[indexPageIndex].cursor);
	nShadowStartBatchVertex=nShadowVertsInBuf;
	nShadowStartBatchIndex=nShadowIndicesInBuf;
}

// Shadow =====================================================================
// Shadow default constructor
// ============================================================================
W3DVolumetricShadow::W3DVolumetricShadow()
{
	Int i,j;

	m_next = nullptr;
	m_geometry = nullptr;
	m_shadowLengthScale = 0.0f;
	m_extraExtrusionPadding = 0.0f;
	m_robj = nullptr;
	m_isEnabled = TRUE;
	m_isInvisibleEnabled = FALSE;

	for (j=0; j < MAX_SHADOW_CASTER_MESHES; j++)
	{	m_numSilhouetteIndices[j] = 0;
		m_maxSilhouetteEntries[j] = 0;
		m_silhouetteIndex[j] = nullptr;
		m_shadowVolumeCount[j] = 0;
	}

	for( i = 0; i < MAX_SHADOW_LIGHTS; i++ )
	{
		for (j=0; j < MAX_SHADOW_CASTER_MESHES; j++)
		{
			m_tasks[i][j].m_volume = nullptr;
			m_tasks[i][j].m_vertexSlot = nullptr;
			m_tasks[i][j].m_indexSlot = nullptr;
			m_tasks[i][j].m_parentShadow = this;
			m_tasks[i][j].m_meshIndex = (UnsignedByte)j;
			m_tasks[i][j].m_lightIndex = (UnsignedByte)i;
			m_objectXformHistory[ i ][j].Make_Identity();
			m_tasks[i][j].m_lightHistory = Vector3(0,0,0);
		}
	}

}

// ~W3DVolumetricShadow ====================================================================
// W3DVolumetricShadow destructor
// ============================================================================
W3DVolumetricShadow::~W3DVolumetricShadow()
{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	delete m_shadowPack;
#endif
	Int i,j;

	// we must free any silhouette data allocated
	for (j = 0; j < MAX_SHADOW_CASTER_MESHES; j++)
		deleteSilhouette(j);

	// free any shadow volume data
	for( i = 0; i < MAX_SHADOW_LIGHTS; i++ )
	{	for (j = 0; j < MAX_SHADOW_CASTER_MESHES; j++)
		{
			delete m_tasks[i][j].m_volume;
			if( m_tasks[i][j].m_vertexSlot)
				TheW3DBufferManager->releaseSlot(m_tasks[i][j].m_vertexSlot);
			if( m_tasks[i][j].m_indexSlot)
				TheW3DBufferManager->releaseSlot(m_tasks[i][j].m_indexSlot);
		}
	}

	if (m_geometry)
		REF_PTR_RELEASE(m_geometry);

	m_geometry=nullptr;
	m_robj=nullptr;

}

void W3DVolumetricShadow::SetGeometry( W3DShadowGeometry *geometry )
{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	// Allocation below may fail before installing a replacement pack.
	if (m_shadowPack && m_shadowPack->manifest) m_shadowPack->manifest->slice.Invalidate();
#endif

	Short numPrevVertices = 0;
	Short numNewVertices = 0;

	//
	// our geometry has changed, we need to allocate enough memory for the
	// silhouette data.  If silhouette data is present it must be reallocated
	// to accomoddate the new size if smaller
	//

	// if we had previous geometry how many vertices did it have

	for (Int i=0; i<MAX_SHADOW_CASTER_MESHES; i++)
	{
		if( m_geometry )
			numPrevVertices = m_geometry->getMesh(i)->GetNumVertex();

		// now many vertices does our new geometry have
		if( geometry )
			numNewVertices = geometry->getMesh(i)->GetNumVertex();

		//
		// TODO: Colin, may want to change this in the future
		// if our new geometry requires more memory allocate it, if it requires
		// less we'll leave it around for future switches in geometry
		//
		if( numNewVertices > numPrevVertices )
		{

			deleteSilhouette(i);
			if( allocateSilhouette(i, numNewVertices ) == FALSE )
				return;

		}
	}

	// assign the new geometry, possible over an old geometry
	m_geometry = geometry;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	// Only the small single-light casters that can enter the verified
	// prefix need rows. No allocation during the draw or on a miss.
	const auto &settings = ShadowOptions();
	delete m_shadowPack;
	m_shadowPack = nullptr;
	if (settings.packStorage && geometry && settings.casterRuns && settings.captureVisits &&
		settings.immutable && geometry->getMeshCount() > 0 &&
		geometry->getMeshCount() <= rts::ShadowPackStream::Capacity)
	{
		// The cache is optional. The game allocator may throw its own
		// error code instead of std::bad_alloc.
		try { m_shadowPack = NEW rts::ShadowPackStream; }
		catch (...) { m_shadowPack = nullptr; }
		if (m_shadowPack && settings.packRows && settings.casters.blocks && settings.casters.casterStream && settings.casterState)
		{
			try { m_shadowPack->manifest = NEW rts::ShadowCasterManifest; }
			catch (...) { m_shadowPack->manifest = nullptr; }
		}
		if (m_shadowPack && settings.absent)
		{
			try { m_shadowPack->absent = NEW rts::ShadowAbsentRange; }
			catch (...) { m_shadowPack->absent = nullptr; }
		}
	}
#endif
}

/**Called once per frame for each object, when necessary it will reconstruct
 the shadow volume for this shadow from the silhouette of the geometry
 and any light sources
*/
void W3DVolumetricShadow::Update(ShadowVolumeUploadBatch *batch)
{
	rts::frame_timing::Scope preparationTiming(rts::frame_timing::RendererVolumePrepare);
	static Int currentTime, lastTime, delay = 0;
	// OBJECT_PILE
	// static Vector3 originCompareVector(0,0,9999);
	static Vector3 originCompareVector(0,0,0);
	Vector3 pos;

	// sanity
	if( m_geometry == nullptr)
		return;

	//
	// for now we will just rebuild a shadow volume every so often, this
	// should be changed to be built only when the light angle sufficiently
	// changes or when the object rotation sufficiently changes
	//

//	currentTime = timeGetTime();
//	if( currentTime - lastTime >= delay )
	{
		pos=m_robj->Get_Position();
		if (pos == originCompareVector)
		{	//the transform on this object was never set so we can't make any determination
			//if it's visible or what the shadow looks like.
			return;
		}
		//Check if this is a "flying" unit.  Flying units are defined as anything that moves more than
		//AIRBORNE_UNIT_GROUND_DELTA world units above ground.  This will allow "jumping" units like rocket
		//buggies from being flagged as "flying".  We minimize the number of flying units because their shadow
		//volumes are extruded longer to reach the lowest point on the map.  Regular shadows only extend far
		//enough to reach the base of the model (presumes base is already touching the ground).
		Real groundHeight;
		if (TheTerrainLogic)
			groundHeight=TheTerrainLogic->getGroundHeight(pos.X,pos.Y);	//logic knows about bridges so use if available.
		else
			groundHeight=TheTerrainRenderObject->getHeightMapHeight(pos.X,pos.Y, nullptr);
   		if (fabs(pos.Z - groundHeight) >= AIRBORNE_UNIT_GROUND_DELTA)
   		{
 			Real extent = MAX_SHADOW_LENGTH_EXTRA_AIRBORNE_SCALE_FACTOR * m_robjExtent;
 			if (WWMath::Fabs(pos.X - bcX) > (beX + extent) ||
 				WWMath::Fabs(pos.Y - bcY) > (beY + extent) ||
 				WWMath::Fabs(pos.Z - bcZ) > (beZ + extent))
 				return;	//shadow can't be visible so no point in updating.

			//this unit is above ground, extend shadow volume to reach lowest point on the terrain plus extra bit to make
			//sure shadow goes under ground.
			updateVolumes(fabs(pos.Z - TheTerrainRenderObject->getMinHeight()) + SHADOW_EXTRUSION_BUFFER, batch);
   		}
   		else
 		{	//normal object that is not floating above ground so we don't need to extend the shadow lower than the object's
			//base since it should be sitting directly at ground level.

 			if (WWMath::Fabs(pos.X - bcX) > (beX + m_robjExtent) ||
 				WWMath::Fabs(pos.Y - bcY) > (beY + m_robjExtent) ||
 				WWMath::Fabs(pos.Z - bcZ) > (beZ + m_robjExtent))
 				return;	//shadow can't be visible so no point in updating.

				//check if this object has never had it's extrusion length updated.  Will only be true for
				//immobile objects because finding an optimal extrusion length is expensive.
				if (!m_extraExtrusionPadding)
					updateOptimalExtrusionPadding();

			updateVolumes(m_extraExtrusionPadding, batch);
 		}


	//	floorZ = 2.0f;	//lower slightly so shadows go under ground.


		// update delay time
		lastTime = currentTime;
	}

}

#if defined(_WIN64)
static inline void BeginMeshShadowUpdate(W3DVolumetricShadowRenderTask &task, Geometry *volume)
{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	// Invalidate the task proof even if this update will retain every
	// vertex and the projection will pass all unchanged-light tests.
	if (volume && ShadowOptions().lanes) volume->snapshot.RevokeTaskVisit(shadowUploadRenderEpoch);
#else
	(void)volume;
#endif
	// Pose/light/geometry mutations cannot authorize an earlier upload.
	AdvanceShadowDiscardGeneration(&task.m_geometryRevision);
	rts::InvalidateShadowUpload(task);
	shadowSecondPassFrozen = false;
}
#endif

#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
// This is exactly the OUTSIDE exit in updateMeshVolume for an empty
// task. With a clean, direct plain binding, bounds refresh and the
// ordinary task advance are the only observable work on that exit.
// Never cross an admission, hierarchy update or custom mesh callback.
#if defined(_MSC_VER)
__declspec(noinline)
#endif
static int VisitAbsentShadowRange(rts::ShadowAbsentRange &range, HLodClass *root,
	W3DShadowGeometry *source, W3DVolumetricShadowRenderTask (&tasks)[MAX_SHADOW_CASTER_MESHES],
	int first, const Vector3 &light, float zoffset, bool report)
{
	using Range = rts::ShadowAbsentRange;
	const int count = source->getMeshCount();
	const auto index = [&](int k) { return source->casterModel(k, true); };
	const auto warm = [](RenderObjClass *leaf) {
		static_assert(sizeof(RenderObjClass) > 128, "Plain mesh bounds hint");
		const auto *object = reinterpret_cast<const char *>(leaf);
		_mm_prefetch(object, _MM_HINT_T0);
		_mm_prefetch(object + 64, _MM_HINT_T0);
		_mm_prefetch(object + 128, _MM_HINT_T0);
		_mm_prefetch(object + sizeof(RenderObjClass) - 32, _MM_HINT_T0);
	};
	const auto outside = [](const Vector3 &center, float radius) {
		SphereClass sphere;
		sphere.Init(center, radius);
		return CollisionMath::Overlap_Test(*shadowCameraFrustum, sphere) == CollisionMath::OUTSIDE;
	};
	const auto advance = [&](int k, Range::Result result) {
		BeginMeshShadowUpdate(tasks[k], nullptr);
		if (!shadowCounts) return;
		++shadowCounts->values[ShadowCounts::Evaluated];
		++shadowCounts->values[ShadowCounts::RebuildRequests];
		++casterStats.unbuilt;
		if (result != Range::Projected)
		{
			++casterStats.matched;
			++casterStats.rejected;
		}
		if (report)
		{
			++casterLaneStats.unbuilt;
			if (result == Range::Projected) ++casterLaneStats.projectedOutside;
			else ++casterLaneStats.cachedOutside;
			if (result == Range::Exact) ++casterLaneStats.absentExact;
			else if (result == Range::Retested) ++casterLaneStats.absentSphere;
			else ++casterLaneStats.absentProjected;
		}
	};
	const int resume = range.Visit<RenderObjClass>(root, first, count, tasks, index, light,
		zoffset, shadowCameraFrustum->Planes, warm, outside, advance);
	if (shadowCounts && report)
	{
		++casterLaneStats.absentRuns;
		if (first == 0 && resume == count) ++casterLaneStats.absentComplete;
	}
	return resume;
}

// A conservative subset of updateMeshVolume's no-reconstruction branch.
// Matrix4x4(Matrix3D) copies the first three rows verbatim. Use the same
// signed axis tests (including scale) and the same vertical tolerance.
// A changed light or unordered comparison takes the complete path.
static inline bool UnchangedShadowProjection(const ShadowSubmissionOptions &settings, const Matrix3D &world,
	const Matrix4x4 &previous, const Vector3 &light, const Vector3 &previousLight, bool *changed = nullptr)
{
	if (settings.pairedAxes)
	{
		const auto result = rts::ClassifyShadowProjection(world, previous, light, previousLight,
			SHADOW_EXTRUSION_BUFFER, cosAngleToCare);
		if (changed) *changed = result == rts::ShadowProjection::Changed;
		if (shadowCounts && settings.casterLaneCounters)
		{
			++casterLaneStats.paired;
			if (result == rts::ShadowProjection::Changed) ++casterLaneStats.changed;
			if (result == rts::ShadowProjection::Retry) ++casterLaneStats.retried;
		}
		return result == rts::ShadowProjection::Unchanged;
	}
	return rts::UnchangedShadowProjection(world, previous, light, previousLight, SHADOW_EXTRUSION_BUFFER,
		cosAngleToCare, settings.casterState);
}
#endif

/** Update shadow volumes belonging to all meshes of this shadow caster.
*	Use zoffset to extend shadows below object's base by given amount.
*/
void W3DVolumetricShadow::updateVolumes(Real zoffset, ShadowVolumeUploadBatch *batch)
{
	const rts::ShadowPassWalk walk(shadowUploadRenderEpoch);
	(void)batch;
	Int i,j;

	HLodClass *hlod=(HLodClass *)m_robj;
	MeshClass *mesh;
	static AABoxClass aaBox;
	static SphereClass sphere;
	Int meshIndex;

	DEBUG_ASSERTCRASH(hlod != nullptr,("updateVolumes : hlod is null!"));

#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	const auto &settings = ShadowOptions();
	const bool plainLod = shadowLazyBounds && rts::animation::IsPlainMesh<HLodClass>(*m_robj);
	const bool plainRoot = plainLod || (shadowLazyBounds && rts::animation::IsPlainMesh<MeshClass>(*m_robj));
#endif
	Bool parentVis=m_robj->Is_Really_Visible();
#if defined(_WIN64)
	// Sample before a child's Get_Transform can clean the entire hierarchy.
	const bool cleanRoot = shadowCounts && !m_robj->Get_Container() && !m_robj->Are_Sub_Object_Transforms_Dirty();
	if (shadowCounts)
		shadowCounts->values[ShadowCounts::Considered] += m_geometry->getMeshCount() * MAX_SHADOW_LIGHTS;
#endif

	for( i = 0; i < MAX_SHADOW_LIGHTS; i++ )
	{
		// The sun and this caster's elevation limit are shared by its meshes.
		Vector3 lightPosWorld = TheW3DShadowManager->getLightPosWorld(i);
		if (m_shadowLengthScale)
		{
			Real lightXYDistance = sqrt(lightPosWorld.X*lightPosWorld.X + lightPosWorld.Y * lightPosWorld.Y);
			Real newZ = lightXYDistance * m_shadowLengthScale;
			if (newZ > lightPosWorld.Z)
				lightPosWorld.Z = newZ;
		}
		int firstMesh = 0;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		// Retain all per-caster terrain, airborne, light and visibility work.
		// The ordinary walk skips bounds and frustum tests for unchanged
		// dynamic leaves on a visible parent. Mixed walks keep every
		// intervening update in place and discard the gathered suffix.
		if (settings.casterRuns && batch && plainLod && parentVis)
		{
			const int count = m_geometry->getMeshCount();
			if (shadowCounts) ++shadowCounts->values[ShadowCounts::CasterRunAttempts];
			const auto index = [&](int k) { return m_geometry->casterModel(k, settings.casterState); };
			const bool liveGroup = (settings.chain || settings.fused) && batch->immutable && batch->groupLimit && batch->IsCurrent() &&
				count > 0 && count <= rts::ShadowPackStream::Capacity && (_mm_getcsr() & _MM_MASK_MASK) == _MM_MASK_MASK;
			auto *pack = settings.packRows && batch->immutable ? m_shadowPack : nullptr;
			const bool stream = settings.casters.volumeStream && batch->immutable;
			const bool translation = settings.casterState && settings.casters.translation;
			using Block = rts::render::ImmutableShadowGeometry;
			const Block *streamed = nullptr;
			using Group = rts::ShadowCasterGroup<MeshClass, Block>;
			Group group(batch->groupLimit && count > 0 && count <= Group::Limit);
			if (group.Active() && shadowCounts) ++groupStats.attempts;
			bool slow = false;
			rts::ShadowVolumeBindings<MAX_SHADOW_CASTER_MESHES, RenderObjClass> bindings;
			auto &leaves = bindings.leaves;
			const auto warm = [&](int k, RenderObjClass *leaf) {
				if (bindings.gathered) return;
				const char *object = reinterpret_cast<const char *>(leaf);
				_mm_prefetch(object, _MM_HINT_T0);
				_mm_prefetch(object + 64, _MM_HINT_T0);
				_mm_prefetch(object + sizeof(RenderObjClass) - 32, _MM_HINT_T0);
				if (settings.prep && k < ShadowWarmSlots)
				{
					// The certified pose path never calls warm. A live pose
					// walk may need the original projection even if a packed
					// world exists. History is on a different allocation page.
					if (settings.gather && pack && m_tasks[0][k].m_volume)
						_mm_prefetch(reinterpret_cast<const char *>(&m_objectXformHistory[0][k]), _MM_HINT_T0);
					if (stream)
						if (const char *hint = rts::ImmutableShadowSnapshot::VisitHint(m_tasks[0][k].m_streamVisit))
							_mm_prefetch(hint, _MM_HINT_T0);
					return;
				}
				_mm_prefetch(reinterpret_cast<const char *>(&m_tasks[0][k].m_geometryRevision), _MM_HINT_T0);
				if (!slow && pack && k < rts::ShadowPackStream::Capacity)
					_mm_prefetch(reinterpret_cast<const char *>(&pack->rows[k]), _MM_HINT_T0);
				else
					_mm_prefetch(reinterpret_cast<const char *>(&m_objectXformHistory[0][k]), _MM_HINT_T0);
				if (Geometry *volume = m_tasks[0][k].m_volume)
					_mm_prefetch(reinterpret_cast<const char *>(&volume->snapshot), _MM_HINT_T0);
			};
			if (pack) pack->Begin();
			// Valid only between ready and update for this one plain leaf.
			bool projectionChanged = false;
			const auto ready = [&](int k, MeshClass *leaf) {
				projectionChanged = false;
				const auto &task = m_tasks[0][k];
				Geometry *volume = task.m_volume;
				if (!volume || task.m_vertexSlot) return false;
				if (stream && shadowCounts) ++streamStats.eligible;
				// Only borrow within the current plain walk. A pending
				// group drains before any slow update or upload callback.
				streamed = stream && task.m_streamVisit ?
					rts::ImmutableShadowSnapshot::PreviousStream(task.m_streamVisit, &volume->snapshot,
						&task, task.m_geometryRevision, shadowUploadRenderEpoch) : nullptr;
				if (!streamed && (volume->staticUploadPending || !(volume->GetFlags() & SHADOW_DYNAMIC)))
					return false;
				const auto &world = leaf->Get_Transform_No_Validity_Check();
				if (!slow && pack)
				{
					if (shadowCounts) ++packedCasterStats.candidates;
					// Light invalidation can occur without a task update. Read
					// it every time, even for a bit-identical accepted world.
					const unsigned int stableSlot = translation && streamed ? task.m_streamVisit : 0;
					if (!(lightPosWorld != task.m_lightHistory) &&
						pack->MatchProjection(k, shadowUploadRenderEpoch, task.m_geometryRevision, world, stableSlot))
					{
						if (shadowCounts) ++packedCasterStats.projections;
						return true;
					}
				}
				return UnchangedShadowProjection(settings, world, m_objectXformHistory[0][k],
					lightPosWorld, task.m_lightHistory, &projectionChanged);
			};
			const auto queueDynamic = [&](int k, MeshClass *leaf, Geometry *volume,
				unsigned int visit = 0, bool replayCandidate = false) {
				auto &task = m_tasks[0][k];
				const bool link = preparedShadowVolumes.AppendAndNeedsLink(
					{&task, leaf, volume, task.m_geometryRevision, static_cast<unsigned short>(visit), replayCandidate});
				TheW3DVolumetricShadowManager->addDynamicShadowTask(&task, link);
			};
			const auto advance = [&](int k, const Block *priorBlock) {
				auto &task = m_tasks[0][k];
				Geometry *volume = task.m_volume;
				// A prior stable slot has no visit in the current render.
				// Its volume is still visible, dynamic and sealed. Skip the
				// redundant owner writes, but advance the task as usual.
				BeginMeshShadowUpdate(task, priorBlock ? nullptr : volume);
				if (!priorBlock) volume->setVisibleState(Geometry::STATE_VISIBLE);
				else if (shadowCounts) ++streamStats.skipped;
				if (shadowCounts)
				{
					++shadowCounts->values[ShadowCounts::Evaluated];
					++shadowCounts->values[ShadowCounts::ExistingDynamic];
					++shadowCounts->values[ShadowCounts::CleanDynamic];
					const Int nv = priorBlock ? static_cast<Int>(priorBlock->VertexCount()) : volume->GetNumActiveVertex();
					const Int np = priorBlock ? static_cast<Int>(priorBlock->IndexCount() / 3) : volume->GetNumActivePolygon();
					if (nv > 0 && np > 0)
					{
						if (slow) ++volumeStats.resumedLeaves;
						else ++shadowCounts->values[ShadowCounts::CasterRunVolumes];
						shadowCounts->VisibleDynamicVolume(true, true,
							nv * sizeof(SHADOW_DYNAMIC_VOLUME_VERTEX) + np * 3U * sizeof(UnsignedShort));
					}
				}
				return volume;
			};
			const auto ordinary = [&](int k, MeshClass *leaf, const Block *block) {
				queueDynamic(k, leaf, advance(k, block));
			};
			const auto drain = [&]() {
				if (shadowCounts) groupStats.partial += group.Size();
				group.Drain(ordinary);
			};
			const auto emit = [&](int k, MeshClass *leaf) {
				if (!group.Hold(k, leaf, streamed))
				{
					if (group.Active()) drain();
					ordinary(k, leaf, streamed);
				}
				streamed = nullptr;
			};
			auto *manifest = pack && group.Active() && count <= rts::ShadowPackStream::Capacity ?
				pack->manifest : nullptr;
			const bool measureSeal = settings.seal && shadowCounts && manifest;
			bool sealCertified = false;
			unsigned long long sealTicks = 0;
			const auto sealSlice = [&](unsigned int epoch, unsigned long long generation) {
				if (!settings.slice || !generation || !manifest->draws || !epoch) return;
				auto &slice = manifest->slice;
				const unsigned first = preparedShadowVolumes.Size() - manifest->draws;
				if (slice.Previous(epoch, generation, manifest->visible, manifest->draws))
				{
					// Only the base ordinal can move within a newly built plan.
					slice.first = first;
					slice.epoch = epoch;
				}
				else if (slice.Seed(manifest->visible, count, manifest->draws, epoch, generation, first) &&
					shadowCounts && settings.casterLaneCounters) ++sliceStats.seeds;
			};
			const auto tryBlock = [&]() {
				if (shadowCounts) ++blockStats.attempts;
				const unsigned int epoch = batch->renderEpoch;
				if (!manifest->Current(hlod, m_geometry, count, pack->controls, lightPosWorld, epoch) ||
					hlod->Get_Container() || hlod->Are_Sub_Object_Transforms_Dirty()) return false;
				if (shadowCounts) ++blockStats.current;
				const unsigned int size = manifest->draws;
				if (!size || batch->count + size > batch->groupLimit ||
					batch->visitCount + size > rts::ImmutableShadowSnapshot::VisitCapacity ||
					!preparedShadowVolumes.CanAppend(size))
				{
					if (shadowCounts) ++blockStats.space;
					return false;
				}

				// No callback or lazy hierarchy update is allowed from here
				// through publication. The token certifies only the root's
				// mesh bindings, ownership, hidden flags and exact poses.
				const auto generation = settings.casters.epochs ? hlod->Shadow_Caster_Generation() : 0ull;
				const bool certified = manifest->SameHierarchy(generation);
				// A world-only edit preserves bindings and hidden bits, never
				// the previous pose. Keep borrowing each actual live object.
				const bool retained = settings.retain &&
					rts::animation::ShadowCasterEpoch::SameBinding(manifest->generation, generation);
				const bool usePage = settings.casters.page && generation && batch->IsCurrent();
				const bool exactSlice = settings.slice && certified && batch->IsCurrent() &&
					manifest->slice.Previous(epoch, generation, manifest->visible, size);
				const bool useSlice = exactSlice && !settings.sliceVerify;
				const bool direct = useSlice || (settings.direct && batch->IsCurrent());
				const bool activate = usePage || direct;
				const bool bound = certified || retained || usePage;
				const bool replayCandidate = (settings.casters.replay || settings.slice) && generation;
				if (settings.casters.epochs && shadowCounts)
				{
					if (usePage) ++casterEpochStats.pageProbes;
					++casterEpochStats.probes;
					if (!generation) ++casterEpochStats.unavailable;
					else if (!manifest->generation) ++casterEpochStats.cold;
					else if (!certified) ++casterEpochStats.changed;
					else ++casterEpochStats.same;
				}
				const Block *blocks[rts::ShadowPackStream::Capacity];
				if (!bound)
				{
					for (int k = 0; k < count; ++k)
					{
						const int model = index(k);
						auto *object = model >= 0 ? hlod->Peek_Shadow_Model(model) : nullptr;
						const auto &task = m_tasks[0][k];
						auto *volume = task.m_volume;
						if (model < 0 || !manifest->SameBinding(k, model, object, volume,
							task.m_vertexSlot, task.m_geometryRevision))
						{
							if (shadowCounts) ++blockStats.binding;
							return false;
						}
						leaves[k] = object;
						if (object) warm(k, object);
					}
					// A later pose rejection can take the lane walk with
					// these live bindings. Never reuse a partial gather.
					bindings.gathered = count;
				}
				const auto owned = [&](int k, const W3DVolumetricShadowRenderTask &task, Geometry *volume) {
					// ActivateCaster checks the live owner table and dynamic
					// slot in the same walk, after this light comparison.
					if (activate)
					{
						if (!(lightPosWorld != task.m_lightHistory)) return true;
						if (shadowCounts) ++blockStats.owner;
						return false;
					}
					const Block *block = volume && !task.m_vertexSlot &&
						!(lightPosWorld != task.m_lightHistory) ?
						rts::ImmutableShadowSnapshot::PreviousStream(task.m_streamVisit, &volume->snapshot,
							&task, task.m_geometryRevision, epoch) : nullptr;
					if (!block)
					{
						if (shadowCounts) ++blockStats.owner;
						return false;
					}
					// This is an owned, current publication. The first flush
					// will still validate it again after intervening callbacks.
					if (settings.gather && certified)
						_mm_prefetch(reinterpret_cast<const char *>(block), _MM_HINT_T0);
					blocks[k] = block;
					return true;
				};
				const bool moving = !certified && settings.casters.lane;
				rts::ShadowCasterLane lane;
				const bool profileMoving = moving && shadowCounts && settings.casterLaneCounters;
				if (profileMoving) ++casterLaneStats.probes;
				const auto validatePose = [&](int k, bool shown) {
					const auto &task = m_tasks[0][k];
					auto *volume = task.m_volume;
					const auto &world = leaves[k]->Get_Transform_No_Validity_Check();
					const auto unchanged = [&]() {
						const bool ok = UnchangedShadowProjection(settings, world, m_objectXformHistory[0][k],
							lightPosWorld, task.m_lightHistory);
						if (profileMoving)
						{
							++casterLaneStats.projected;
							if (!ok) ++casterLaneStats.rejected;
						}
						return ok;
					};
					const bool valid = moving ?
						lane.Check(*manifest, k, shown, world, pack->rows[k], task.m_geometryRevision,
							task.m_streamVisit, unchanged, translation) :
						manifest->SamePose(k, shown, world, pack->rows[k], task.m_geometryRevision, task.m_streamVisit);
					if (!valid)
					{
						if (shadowCounts) ++blockStats.pose;
						return false;
					}
					if (!shown) return true;
					// A horizontal shift, like an exact pose, proves no light
					// history or stable geometry. Always verify both here.
					return owned(k, task, volume);
				};
				const auto validateBound = [&](int k) {
					const int model = index(k);
					const auto &task = m_tasks[0][k];
					auto *volume = task.m_volume;
					// Shadow geometry and LOD maps have separate owners.
					// Keep every shadow slot check, including inactive ones.
					if (model < 0 || !manifest->SameSlot(k, model, volume,
						task.m_vertexSlot, task.m_geometryRevision))
					{
						if (shadowCounts) ++blockStats.binding;
						return false;
					}
					const bool shown = manifest->Visible(k);
					if (certified && !shown) return true;
					if (useSlice)
					{
						// An exact LOD token proves the live child, both hidden
						// bits and all twelve world words. Defer mesh lookup to
						// ordinary fallback. The task, light, row and stable
						// snapshot still need independent live checks.
						leaves[k] = nullptr;
						return !task.m_indexSlot && manifest->SameRow(pack->rows[k],
							task.m_geometryRevision, task.m_streamVisit) && owned(k, task, volume);
					}
					// Replay borrows the live binding. Retained addresses
					// are only comparison keys.
					auto *object = hlod->Peek_Shadow_Model(model);
					if (exactSlice && settings.sliceVerify && shadowCounts && settings.casterLaneCounters)
					{
						const auto &row = pack->rows[k];
						++sliceStats.firstChecks;
						if (!object || !manifest->SameObject(k, object) || !object->Is_Plain_Mesh_Of(hlod) ||
							!object->RenderObjClass::Is_Not_Hidden_At_All() || task.m_indexSlot ||
							std::memcmp(&object->Get_Transform_No_Validity_Check(), row.world, sizeof(row.world)))
							++sliceStats.badFirst;
					}
					if ((!object && shown) || !manifest->SameObject(k, object))
					{
						if (shadowCounts) ++blockStats.binding;
						return false;
					}
					leaves[k] = object;
					// A new nonzero generation proves the live children are
					// plain direct meshes, but only a retained binding also
					// proves their previous visibility. Read both hidden bits
					// here before checking a changed pose against build history.
					if (!certified)
					{
						if (!object) return true;
						const bool liveShown = retained ? shown : object->RenderObjClass::Is_Not_Hidden_At_All();
						return validatePose(k, liveShown);
					}
					if (!manifest->SameRow(pack->rows[k], task.m_geometryRevision, task.m_streamVisit))
					{
						if (shadowCounts) ++blockStats.pose;
						return false;
					}
					return owned(k, task, volume);
				};
				const auto validate = [&](int k) {
					auto *object = leaves[k];
					if (!object) return !manifest->Visible(k);
					if (!IsPlainShadowMesh(*object) || object->Get_Container() != hlod)
					{
						if (shadowCounts) ++blockStats.binding;
						return false;
					}
					return validatePose(k, object->RenderObjClass::Is_Not_Hidden_At_All());
				};
				bool accepted = true;
				const auto publish = [&](int k, unsigned int offset) {
					auto &task = m_tasks[0][k];
					auto *volume = usePage ? task.m_volume : advance(k, blocks[k]);
					// All structural, owner, pose and lighting checks passed
					// before the first advance. Copy the live transform only.
					if (accepted && (lane.moving & (1u << k)))
						lane.Copy(pack->rows[k], leaves[k]->Get_Transform_No_Validity_Check());
					accepted = accepted && (usePage ? batch->WritePage(offset, task, pack->rows[k]) :
						batch->WriteGrouped(offset, task, *volume, nullptr, blocks[k], &pack->rows[k]));
					auto *leaf = static_cast<MeshClass *>(leaves[k]);
					const auto visit = accepted ? task.m_streamVisit : static_cast<UnsignedShort>(0);
					if (retained || usePage)
						preparedShadowVolumes.AppendReserved({&task, leaf, volume, task.m_geometryRevision, visit, replayCandidate},
							offset, [](W3DVolumetricShadowRenderTask *head, bool link) {
								TheW3DVolumetricShadowManager->addDynamicShadowTask(head, link);
							});
					else queueDynamic(k, leaf, volume, visit, replayCandidate);
				};
				// Direct publication preserves the normal grouped representation.
				// ActivateCaster already advanced every published stream slot in
				// this callback-free walk. No second AdvanceStream is needed.
				const auto publishDirect = [&](int k, unsigned int offset) {
					auto &task = m_tasks[0][k];
					auto &row = pack->rows[k];
					if (lane.moving & (1u << k))
						lane.Copy(row, leaves[k]->Get_Transform_No_Validity_Check());
					rts::WriteActivatedShadow(*batch, batch->count + offset, task, row);
					preparedShadowVolumes.AppendReserved({&task, static_cast<MeshClass *>(leaves[k]),
						task.m_volume, task.m_geometryRevision, task.m_streamVisit, replayCandidate},
						offset, [](W3DVolumetricShadowRenderTask *head, bool link) {
							TheW3DVolumetricShadowManager->addDynamicShadowTask(head, link);
						});
				};
				const auto activateGroup = [&](const auto &write) {
					bool slotRejected = false;
					const auto check = [&](int k) {
						// Uncertified groups still need the complete live gather,
						// plain mesh, container, hidden bits and pose checks.
						if (bound ? validateBound(k) : validate(k)) return true;
						slotRejected = true;
						return false;
					};
					const bool valid = rts::ImmutableShadowSnapshot::ActivateCaster<rts::ShadowPackStream::Capacity>(
						m_tasks[0], count, manifest->visible, size, epoch, check, advance, write);
					// Binding, pose and light misses are already charged above.
					if (!valid && !slotRejected && shadowCounts) ++blockStats.owner;
					return valid;
				};
				const bool valid = direct ? activateGroup(publishDirect) : usePage ? activateGroup(publish) :
					bound ? manifest->Visit(validateBound, publish) : manifest->Visit(validate, publish);
				if (!valid)
				{
					if (certified && shadowCounts) ++casterEpochStats.rejected;
					return false;
				}
				if (usePage && accepted)
					accepted = batch->page.Bind(preparedShadowVolumes, epoch);
				// On an unexpected publication decline, every task is still
				// queued exactly once. The ordinary manager captures it and
				// the speculative batch suffix has no committed cursor.
				pack->matches = lane.MatchedRows(manifest->visible, accepted);
				// Refresh hidden pose bytes for the next manifest, without
				// making these inactive rows eligible for pack reuse.
				if (accepted && lane.inactive)
					for (int k = 0; k < count; ++k)
						if (lane.inactive & (1u << k))
							lane.Copy(pack->rows[k], leaves[k]->Get_Transform_No_Validity_Check());
				// A new generation can describe identical geometry. Retag
				// only after a full live validation and successful commit.
				if (measureSeal) sealCertified = certified && accepted;
				manifest->Seal(accepted ? epoch : 0, generation);
				if (accepted && settings.slice)
				{
					sealSlice(epoch, generation);
					if (exactSlice && shadowCounts && settings.casterLaneCounters)
					{
						++sliceStats.exact;
						if (useSlice) sliceStats.firstDraws += size;
					}
				}
				if (direct && !useSlice && shadowCounts)
				{
					++casterEpochStats.direct;
					casterEpochStats.directDraws += size;
					if (certified) ++casterEpochStats.directExact;
				}
				if (generation && shadowCounts)
				{
					if (usePage && accepted)
					{
						++casterEpochStats.pages;
						casterEpochStats.pageDraws += size;
						if (certified) ++casterEpochStats.pageExact;
					}
					if (retained && accepted)
					{
						++casterEpochStats.retained;
						if (!certified) ++casterEpochStats.worldOnly;
						casterEpochStats.retainedDraws += size;
					}
					if (certified && accepted)
					{
						++casterEpochStats.accepted;
						casterEpochStats.draws += size;
					}
					else if (certified) ++casterEpochStats.rejected;
					else if (accepted && !lane.moving && !lane.inactive) ++casterEpochStats.retagged;
				}
				batch->grouped = accepted ? size : 0;
				batch->count += batch->grouped;
				batch->visitCount += batch->grouped;
				if (shadowCounts)
				{
					if (settings.casters.volumeLanes) ++volumeStats.casters;
					streamStats.eligible += size;
					packedCasterStats.candidates += size;
					unsigned int refreshed = 0;
					for (unsigned int mask = lane.moving; mask; mask &= mask - 1) ++refreshed;
					packedCasterStats.projections += size - refreshed;
					if (profileMoving && accepted && (lane.moving || lane.inactive))
					{
						++casterLaneStats.moving;
						casterLaneStats.draws += size;
						casterLaneStats.refreshed += refreshed;
					}
					if (accepted)
					{
						packedCasterStats.captured += size;
						++blockStats.hits;
						blockStats.draws += size;
						++groupStats.groups;
						groupStats.draws += size;
						casterStats.cleanDraws += size;
						streamStats.advanced += size;
					}
					else
					{
						++blockStats.declined;
						groupStats.declined += size;
					}
				}
				return true;
			};
			const auto enqueueStatic = [&](int k) {
				auto &task = m_tasks[0][k];
				BeginMeshShadowUpdate(task, task.m_volume);
				task.m_volume->setVisibleState(Geometry::STATE_UNKNOWN);
				task.m_volume->setVisibleState(Geometry::STATE_VISIBLE);
				auto *vb = task.m_vertexSlot->m_VB;
				task.m_nextTask = vb->m_renderTaskList;
				vb->m_renderTaskList = &task;
				if (shadowCounts)
				{
					++shadowCounts->values[ShadowCounts::Evaluated];
					++shadowCounts->values[ShadowCounts::VisibleStatic];
					if (liveGroup && settings.chain && settings.casterLaneCounters) ++casterLaneStats.chainStatic;
				}
			};
			// Do not maintain a second copy of the previous accepted world
			// on this route. Each current matrix is tested against the actual
			// construction history, then copied directly to the draw packet.
			const auto tryLiveGroup = [&]() {
				const bool profile = shadowCounts && settings.casterLaneCounters;
				const auto matches = [&](int k, RenderObjClass *object) {
					return UnchangedShadowProjection(settings, object->Get_Transform_No_Validity_Check(),
						m_objectXformHistory[0][k], lightPosWorld, m_tasks[0][k].m_lightHistory);
				};
				unsigned draws = 0;
				const auto reserve = [&](unsigned size) {
					draws = size;
					return batch->count + size <= batch->groupLimit &&
						batch->visitCount + size <= rts::ImmutableShadowSnapshot::VisitCapacity &&
						preparedShadowVolumes.CanAppend(size);
				};
				const auto packDraw = [&](int k, RenderObjClass *object, const Block *block, unsigned offset) {
					auto &task = m_tasks[0][k];
					const unsigned dest = batch->count + offset;
					// Same payload as WriteGrouped. The visit has already
					// advanced in the callback-free commit. Snapshot still
					// revalidates each task and both counts at admission.
					batch->volumes[dest].geometry = task.m_volume;
					batch->volumes[dest].vertexCount = block->VertexCount();
					batch->volumes[dest].indexCount = block->IndexCount();
					batch->draws[dest].task = &task;
					batch->revisions[dest] = task.m_geometryRevision;
					batch->visits[dest] = task.m_streamVisit;
					const auto &world = object->Get_Transform_No_Validity_Check();
					static_assert(sizeof(world) == sizeof(batch->packed[dest].transform), "Packed Matrix3D rows");
					std::memcpy(batch->packed[dest].transform, &world, sizeof(world));
				};
				if (settings.fused)
				{
					if (profile) ++casterLaneStats.fusedAttempts;
					const auto room = [&](unsigned expected, unsigned maximum) {
						return batch->count + expected <= batch->groupLimit &&
							batch->visitCount + expected <= rts::ImmutableShadowSnapshot::VisitCapacity &&
							preparedShadowVolumes.CanAppend(maximum);
					};
					const auto append = [&](int k, RenderObjClass *object, const Block *block, int offset) {
						// Publish the real head on every append, even if a later
						// sibling makes the predicted upload unusable.
						auto &task = m_tasks[0][k];
						queueDynamic(k, static_cast<MeshClass *>(object), task.m_volume, task.m_streamVisit);
						if (offset >= 0) packDraw(k, object, block, static_cast<unsigned>(offset));
					};
					const auto prefix = rts::ImmutableShadowSnapshot::FuseCaster<rts::ShadowPackStream::Capacity, RenderObjClass>(
						hlod, count, m_tasks[0], batch->renderEpoch, m_expectedShadowDraws, index, matches, room, advance, append);
					firstMesh = prefix.next;
					if (shadowCounts)
					{
						streamStats.eligible += prefix.draws;
						streamStats.advanced += prefix.draws;
						if (profile)
						{
							if (prefix.packed)
							{
								++casterLaneStats.fusedCasters;
								casterLaneStats.fusedDraws += prefix.draws;
							}
							else if (firstMesh == count && prefix.draws) ++casterLaneStats.fusedMisses;
							else casterLaneStats.fusedPartial += prefix.draws;
						}
					}
					if (!prefix.packed)
					{
						// No batch cursor was advanced. On a partial walk the
						// suffix may call back, so capture every queued draw
						// through the ordinary live binding check afterwards.
						if (firstMesh < count && prefix.draws)
						{
							slow = true;
							drain();
						}
						return firstMesh == count;
					}
					batch->grouped = prefix.draws;
					batch->count += prefix.draws;
					batch->visitCount += prefix.draws;
					if (shadowCounts)
					{
						++volumeStats.casters;
						casterStats.cleanDraws += prefix.draws;
						++groupStats.groups;
						groupStats.draws += prefix.draws;
					}
					return true;
				}
				if (profile) ++casterLaneStats.chainAttempts;
				const auto write = [&](int k, RenderObjClass *object, const Block *block, unsigned offset) {
					packDraw(k, object, block, offset);
					auto &task = m_tasks[0][k];
					preparedShadowVolumes.AppendReserved({&task, static_cast<MeshClass *>(object), task.m_volume,
						task.m_geometryRevision, task.m_streamVisit, false}, offset,
						[](W3DVolumetricShadowRenderTask *head, bool link) {
							TheW3DVolumetricShadowManager->addDynamicShadowTask(head, link);
						});
				};
				if (!rts::ImmutableShadowSnapshot::ActivateChain<rts::ShadowPackStream::Capacity, RenderObjClass>(
					hlod, count, m_tasks[0], batch->renderEpoch, SHADOW_DYNAMIC, bindings, index, warm,
					matches, reserve, enqueueStatic, advance, write)) return false;
				batch->grouped = draws;
				batch->count += draws;
				batch->visitCount += draws;
				if (shadowCounts)
				{
					++volumeStats.casters;
					streamStats.eligible += draws;
					streamStats.advanced += draws;
					casterStats.cleanDraws += draws;
					if (draws) ++groupStats.groups;
					groupStats.draws += draws;
					if (profile)
					{
						++casterLaneStats.chains;
						casterLaneStats.chainDraws += draws;
					}
				}
				return true;
			};
			const auto sealBegin = measureSeal ? CasterSealCapture::Clock() : 0;
			const bool completeGroup = (liveGroup && tryLiveGroup()) || (manifest && tryBlock());
			if (measureSeal)
			{
				++sealCapture.row->attempts;
				const auto end = CasterSealCapture::Clock();
				if (sealBegin > 0 && end >= sealBegin) sealTicks = end - sealBegin;
				sealCapture.row->blockTicks += sealTicks;
			}
			if (completeGroup)
				firstMesh = count;
			else if (settings.casters.volumeLanes && settings.casterState)
			{
				if (shadowCounts) ++volumeStats.casters;
				const bool mixed = settings.mixedTail && batch->immutable && batch->IsCurrent();
				const auto keepStatic = [&](int k, MeshClass *leaf) {
					const auto &task = m_tasks[0][k];
					if (!mixed || !task.m_vertexSlot || !task.m_indexSlot || !task.m_vertexSlot->m_VB ||
						!task.m_volume || task.m_volume->staticUploadPending ||
						(task.m_volume->GetFlags() & SHADOW_DYNAMIC) ||
						(_mm_getcsr() & _MM_MASK_MASK) != _MM_MASK_MASK ||
						!UnchangedShadowProjection(settings, leaf->Get_Transform_No_Validity_Check(),
							m_objectXformHistory[0][k], lightPosWorld, task.m_lightHistory)) return false;
					// Identical to the static no-rebuild exit on a visible,
					// clean parent. Commit preceding owners before refreshing
					// bounds. A mixed group must never seed a dynamic manifest.
					if (group.Active()) drain();
					(void)leaf->RenderObjClass::Get_Bounding_Box();
					enqueueStatic(k);
					return true;
				};
				const auto update = [&](int k, MeshClass *leaf) {
					streamed = nullptr;
					if (group.Active()) drain();
					auto &task = m_tasks[0][k];
					Geometry *prior = task.m_volume;
					const bool dynamic = prior && !task.m_vertexSlot && (prior->GetFlags() & SHADOW_DYNAMIC);
					if (settings.gather && dynamic)
					{
						// A failed projection check often enters the strip
						// builder. These fields are cold on the clean path.
						_mm_prefetch(reinterpret_cast<const char *>(&m_numSilhouetteIndices[k]), _MM_HINT_T0);
						_mm_prefetch(reinterpret_cast<const char *>(&prior->stripMask), _MM_HINT_T0);
						const auto *source = m_geometry->getMesh(k);
						_mm_prefetch(reinterpret_cast<const char *>(&source->m_polygonNormals), _MM_HINT_T0);
						_mm_prefetch(reinterpret_cast<const char *>(&source->m_silhouettes), _MM_HINT_T0);
					}
					slow = true;
					if (shadowCounts)
					{
						++volumeStats.slowLeaves;
						++shadowCounts->values[ShadowCounts::Evaluated];
						if (dynamic)
						{
							++shadowCounts->values[ShadowCounts::ExistingDynamic];
							++shadowCounts->values[ShadowCounts::CleanDynamic];
						}
					}
					// The ordinary walk tests a pending dynamic leaf for an
					// unchanged pose as well. Do not force a build in that case.
					if (dynamic && prior->staticUploadPending &&
						UnchangedShadowProjection(settings, leaf->Get_Transform_No_Validity_Check(),
							m_objectXformHistory[0][k], lightPosWorld, task.m_lightHistory))
					{
						BeginMeshShadowUpdate(task, prior);
						prior->setVisibleState(Geometry::STATE_UNKNOWN);
					}
					else if (projectionChanged && dynamic && !prior->staticUploadPending && m_robj == hlod &&
						(_mm_getcsr() & _MM_MASK_MASK) == _MM_MASK_MASK)
					{
						// VisitShadowVolumeLanes proved a plain direct leaf of a
						// clean top-level HLod. Draining only commits preceding
						// owners. Neither transform needs validation, but a lazy
						// bounds refresh must still update MeshBoundsRefreshed.
						const float floor = hlod->Get_Transform_No_Validity_Check()[2].W - zoffset;
						const auto &box = leaf->RenderObjClass::Get_Bounding_Box();
						BeginMeshShadowUpdate(task, prior);
						if (shadowCounts && settings.casterLaneCounters) ++casterLaneStats.directRebuilds;
						finishMeshVolume(k, 0, &leaf->Get_Transform_No_Validity_Check(), box,
							lightPosWorld, floor, false, true);
						if (!walk.IsCurrent()) return false;
					}
					else
					{
						updateMeshVolume(k, 0, &leaf->Get_Transform(), leaf->Get_Bounding_Box(),
							lightPosWorld, m_robj->Get_Position().Z - zoffset);
						if (!walk.IsCurrent()) return false;
					}
					// This lane requires a visible parent. Keep the explicit
					// frustum decision of every rebuild, including OUTSIDE.
					Geometry *volume = m_tasks[0][k].m_volume;
					if (!volume) return true;
					const bool unchanged = volume->getVisibleState() == Geometry::STATE_UNKNOWN;
					if (unchanged) volume->setVisibleState(Geometry::STATE_VISIBLE);
					if (volume->getVisibleState() != Geometry::STATE_VISIBLE) return true;
					if (auto *slot = m_tasks[0][k].m_vertexSlot)
					{
						if (shadowCounts) ++shadowCounts->values[ShadowCounts::VisibleStatic];
						task.m_nextTask = slot->m_VB->m_renderTaskList;
						slot->m_VB->m_renderTaskList = &task;
					}
					else if (volume->GetFlags() & SHADOW_DYNAMIC)
					{
						if (shadowCounts && volume->GetNumActiveVertex() > 0 && volume->GetNumActivePolygon() > 0)
							shadowCounts->VisibleDynamicVolume(dynamic, unchanged,
								volume->GetNumActiveVertex() * sizeof(SHADOW_DYNAMIC_VOLUME_VERTEX) +
								volume->GetNumActivePolygon() * 3U * sizeof(UnsignedShort));
						rts::InvalidateShadowUpload(task);
						queueDynamic(k, leaf, volume);
					}
					return true;
				};
				firstMesh = rts::VisitShadowVolumeLanes<MAX_SHADOW_CASTER_MESHES, RenderObjClass, MeshClass>(
					hlod, count, index, warm, IsPlainShadowMesh, ready, emit, keepStatic, update, bindings, firstMesh);
				if (firstMesh < 0) return;
				// These last dynamic entries were looked up live after the
				// final slow update. Do not borrow the old pack or authorize
				// any draw if the ordinary loop still has a suffix to visit.
				if (mixed && bindings.tail && m_robj == hlod && m_geometry &&
					firstMesh == count && count == m_geometry->getMeshCount())
					batch->cleanPrefix = bindings.tail;
			}
			else
			{
				firstMesh = rts::VisitShadowCasterPrefix<MAX_SHADOW_CASTER_MESHES, RenderObjClass, MeshClass>(
					hlod, count, index, warm, IsPlainShadowMesh, ready, emit, settings.casterState);
				bindings.gathered = 0;
			}
			if (!slow && firstMesh == count)
			{
				if (shadowCounts) ++shadowCounts->values[ShadowCounts::CasterRunComplete];
				// Every visible entry belongs to this caster, in order,
				// from an unchanged dynamic slot of a clean root.
				// No hierarchy or device callbacks occurred in this walk.
				if ((settings.casters.casterStream || pack || stream) && batch->immutable)
				{
					batch->cleanPrefix = count;
					batch->pack = pack;
					if (settings.casters.casterStream && shadowCounts) ++casterStats.cleanCasters;
				}
			}
			if (group.Size())
			{
				const unsigned int pending = group.Size();
				// A partial prefix can be followed by a callback on the
				// very next mesh. Drain before resuming that ordinary walk.
				const bool complete = !slow && firstMesh == count && batch->cleanPrefix &&
					preparedShadowVolumes.CanAppend(pending) &&
					batch->visitCount + pending <= rts::ImmutableShadowSnapshot::VisitCapacity;
				const auto write = [&](int k, MeshClass *leaf, const Block *block, unsigned int offset) {
					Geometry *volume = advance(k, block);
					auto &task = m_tasks[0][k];
					const bool ok = batch->WriteGrouped(offset, task, *volume,
						&leaf->Get_Transform_No_Validity_Check(), block);
					queueDynamic(k, leaf, volume, ok ? task.m_streamVisit : 0,
						(settings.casters.replay || settings.slice) && manifest);
					return ok;
				};
				const unsigned int room = batch->count < batch->groupLimit ? batch->groupLimit - batch->count : 0;
				batch->grouped = group.Finish(complete, room, ordinary, write);
				batch->count += batch->grouped;
				batch->visitCount += batch->grouped;
				if (manifest && batch->grouped)
				{
					// Only a completely accepted callback-free group may
					// seed the next render. Visible poses are already in
					// the exact rows. Capture the inactive slots as well.
					manifest->Begin(hlod, m_geometry, count, pack->controls, lightPosWorld);
					for (int k = 0; k < count; ++k)
					{
						const int model = index(k);
						auto *object = bindings.gathered == count ? leaves[k] : hlod->Peek_Shadow_Model(model);
						const auto &task = m_tasks[0][k];
						const bool shown = object && object->RenderObjClass::Is_Not_Hidden_At_All();
						const Matrix3D *pose = object && !shown ?
							&object->Get_Transform_No_Validity_Check() : nullptr;
						manifest->Record(k, model, object, task.m_volume, task.m_vertexSlot,
							task.m_geometryRevision, shown, pose, pack->rows[k]);
					}
					if (manifest->draws == batch->grouped)
					{
						const auto generation = settings.casters.epochs ? hlod->Shadow_Caster_Generation() : 0ull;
						manifest->Seal(batch->renderEpoch, generation);
						sealSlice(batch->renderEpoch, generation);
						if (shadowCounts)
						{
							++blockStats.seeded;
							if (generation) ++casterEpochStats.seeded;
						}
					}
				}
				if (shadowCounts)
				{
					if (batch->grouped) ++groupStats.groups;
					else groupStats.declined += pending;
					groupStats.draws += batch->grouped;
					casterStats.cleanDraws += batch->grouped;
					streamStats.advanced += batch->grouped;
				}
			}
			if (measureSeal && !slow && firstMesh == count && batch->grouped)
			{
				auto &stats = *sealCapture.row;
				++stats.groups;
				stats.draws += batch->grouped;
				const auto begin = CasterSealCapture::Clock();
				if (!batch->InspectCaster(*this, hlod, lightPosWorld, zoffset, sealCertified, sealTicks))
					++stats.invalid;
				const auto end = CasterSealCapture::Clock();
				if (begin > 0 && end >= begin) stats.probeTicks += end - begin;
			}
		}
		const bool tryAbsent = settings.absent && !parentVis && plainLod && batch && batch->immutable;
#endif
		for (j=firstMesh; j<m_geometry->getMeshCount(); j++)
		{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
			// Reacquire every live input after an ordinary slot. A dirty
			// hierarchy may have become clean, or a callback may have
			// replaced the source, pack or any binding in the suffix.
			if (tryAbsent && !m_tasks[i][j].m_volume && m_robj == hlod &&
				m_shadowPack && m_shadowPack->absent && shadowCameraFrustum &&
				(!j || rts::animation::IsPlainMesh<HLodClass>(*m_robj)))
			{
				j = VisitAbsentShadowRange(*m_shadowPack->absent, hlod, m_geometry, m_tasks[i],
					j, lightPosWorld, zoffset, settings.casterLaneCounters);
				if (j == m_geometry->getMeshCount()) break;
			}
#endif
			meshIndex=m_geometry->casterModel(j);

			if (meshIndex >= 0)
			{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
				if (settings.casterState && plainLod)
					mesh = static_cast<MeshClass *>(hlod->Peek_Shadow_Model(meshIndex));
				else
#endif
					mesh = (MeshClass *)hlod->Peek_Lod_Model(0,meshIndex);
			}
			else
				mesh = (MeshClass *)m_robj;

			if (mesh)
			{
				if (!mesh->Is_Not_Hidden_At_All())
					continue;

#if defined(_WIN64)
				bool cleanDynamic = false;
				if (shadowCounts)
				{
					++shadowCounts->values[ShadowCounts::Evaluated];
					Geometry *prior = m_tasks[i][j].m_volume;
					if (prior && (prior->GetFlags() & SHADOW_DYNAMIC) && !m_tasks[i][j].m_vertexSlot)
					{
						++shadowCounts->values[ShadowCounts::ExistingDynamic];
						cleanDynamic = cleanRoot && (mesh == m_robj || mesh->Get_Container() == m_robj);
						if (cleanDynamic) ++shadowCounts->values[ShadowCounts::CleanDynamic];
					}
				}
#endif
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
				// Bounds and floor height only feed extrusion. On an unchanged
				// plain leaf leave lazy mesh bounds untouched until requested.
				// Never bypass callbacks on dirty, nested or specialized models.
				Geometry *existing = m_tasks[i][j].m_volume;
				if (plainRoot && existing && !m_tasks[i][j].m_vertexSlot &&
					(existing->GetFlags() & SHADOW_DYNAMIC) && !m_robj->Get_Container() &&
					!m_robj->Are_Sub_Object_Transforms_Dirty() &&
					(mesh == m_robj || mesh->Get_Container() == m_robj) &&
					IsPlainShadowMesh(*mesh) &&
					UnchangedShadowProjection(settings, mesh->Get_Transform_No_Validity_Check(),
						m_objectXformHistory[i][j], lightPosWorld, m_tasks[i][j].m_lightHistory))
				{
					BeginMeshShadowUpdate(m_tasks[i][j], existing);
					existing->setVisibleState(Geometry::STATE_UNKNOWN);
				}
				else
#endif
				{
					// Extend the floor by zoffset to compensate for flying units.
					updateMeshVolume(j, i, &mesh->Get_Transform(), mesh->Get_Bounding_Box(), lightPosWorld,
						m_robj->Get_Position().Z - zoffset);
					// Static slot creation can synchronously reset the device. Do
					// not splice an old task into freshly cleared buffer lists.
					if (!walk.IsCurrent()) return;
				}
				//update visibility if not set yet
				if (m_tasks[i][j].m_volume)
				{
					const bool unchanged = m_tasks[i][j].m_volume->getVisibleState() == Geometry::STATE_UNKNOWN;
					if (unchanged)
					{	//Updating the mesh volume didn't update the visibility, must do it here.
						//First check against bounding sphere
						if (parentVis)
 						{ //parent is visible so most likely all sub_objects are also visible so probably all shadows also visible.
 						  //skip additional visibility tests
							m_tasks[i][j].m_volume->setVisibleState(Geometry::STATE_VISIBLE);
 						}
 						else
						{	sphere=m_tasks[i][j].m_volume->getBoundingSphere();
							sphere.Center += mesh->Get_Transform().Get_Translation();
							CollisionMath::OverlapType result=CollisionMath::Overlap_Test(*shadowCameraFrustum,sphere);
							if (result == CollisionMath::OVERLAPPED)
							{	//do a more accurate test against bounding box.
								aaBox=m_tasks[i][j].m_volume->getBoundingBox();
								aaBox.Translate(mesh->Get_Transform().Get_Translation());	//translate bounding box to world space.
								if (CollisionMath::Overlap_Test(*shadowCameraFrustum,aaBox) != CollisionMath::OUTSIDE)
									m_tasks[i][j].m_volume->setVisibleState(Geometry::STATE_VISIBLE);
								else
									m_tasks[i][j].m_volume->setVisibleState(Geometry::STATE_INVISIBLE);
							}
							else
								m_tasks[i][j].m_volume->setVisibleState((Geometry::VisibleState)result);
						}
					}
					if (m_tasks[i][j].m_volume->getVisibleState() ==	Geometry::STATE_VISIBLE)
					{	//shadow volume is visible.  Add it to list of rendertasks.
						W3DBufferManager::W3DVertexBufferSlot *vbSlot=m_tasks[i][j].m_vertexSlot;
						if (!vbSlot && !(m_tasks[i][j].m_volume->GetFlags() & SHADOW_DYNAMIC))
							continue; // Empty or over-capacity static silhouette.
#if defined(_WIN64)
						if (shadowCounts)
						{
							Geometry *volume = m_tasks[i][j].m_volume;
							if (vbSlot)
								++shadowCounts->values[ShadowCounts::VisibleStatic];
							else if ((volume->GetFlags() & SHADOW_DYNAMIC) && volume->GetNumActiveVertex() > 0 &&
								volume->GetNumActivePolygon() > 0)
								shadowCounts->VisibleDynamicVolume(cleanDynamic, unchanged,
									volume->GetNumActiveVertex() * sizeof(SHADOW_DYNAMIC_VOLUME_VERTEX) +
									volume->GetNumActivePolygon() * 3U * sizeof(UnsignedShort));
						}
#endif
						if (vbSlot)
						{	//add to static mesh volume list.
							W3DBufferManager::W3DRenderTask *oldTask=vbSlot->m_VB->m_renderTaskList;
							vbSlot->m_VB->m_renderTaskList=&m_tasks[i][j];
							vbSlot->m_VB->m_renderTaskList->m_nextTask=oldTask;
						}
						else
						{
							bool link = true;
#if defined(_WIN64)
							rts::InvalidateShadowUpload(m_tasks[i][j]);
#if !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
							if (batch && shadowPreparedVolumes && shadowDrawBatchingEnabled)
							{
								W3DVolumetricShadowRenderTask *task = &m_tasks[i][j];
								const PreparedShadowVolume draw = {task, mesh,
									(m_tasks[0][j].m_volume->GetFlags() & SHADOW_DYNAMIC) ?
										m_tasks[i][j].m_volume : 0, task->m_geometryRevision};
								link = preparedShadowVolumes.AppendAndNeedsLink(draw);
							}
#endif
#endif
							TheW3DVolumetricShadowManager->addDynamicShadowTask(&m_tasks[i][j], link);
						}
					}
				}
			}
		}
	}
}

/*floorZ is the assumed ground height below the model.  The code will try to extrude shadows just long enough to hit this point in order
to reduce fill rate usage.*/
void W3DVolumetricShadow::updateMeshVolume(Int meshIndex, Int lightIndex, const Matrix3D *meshXform, const AABoxClass &meshBox, const Vector3 &lightPosWorld, float floorZ )
{
#if defined(_WIN64)
	BeginMeshShadowUpdate(m_tasks[lightIndex][meshIndex],
		m_tasks[lightIndex][meshIndex].m_volume);
#endif
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	// The caller has evaluated the live floor, bounds and transform.
	// An unallocated slot must retry projection, but an outside
	// result needs no history or local bounds. Allocated volumes
	// still take the normal path, even when off screen.
	const auto &settings = ShadowOptions();
	const bool checkUnbuilt = settings.casters.casterStream && !m_tasks[lightIndex][meshIndex].m_volume &&
		settings.world && settings.casters.lane;
	if (checkUnbuilt)
	{
		// No volume exists, so an outside result cannot change local
		// bounds, visibility or history. The live task has already advanced.
		if (settings.casters.outside && m_shadowPack)
		{
			const auto reject = [](const PlaneClass &plane, const Vector3 &center, float radius) {
				SphereClass enclosing;
				enclosing.Init(center, radius);
				return CollisionMath::Overlap_Test(plane, enclosing) == CollisionMath::OUTSIDE;
			};
			const bool outside = m_shadowPack->outside.Reject(shadowUploadRenderEpoch,
				meshBox, lightPosWorld, floorZ, shadowCameraFrustum->Planes, reject);
			if (shadowCounts && settings.casterLaneCounters) ++casterLaneStats.cellProbes;
			if (outside)
			{
				if (shadowCounts)
				{
					if (settings.casterLaneCounters)
					{
						++casterLaneStats.unbuilt;
						++casterLaneStats.cellOutside;
					}
					++casterStats.unbuilt;
					++shadowCounts->values[ShadowCounts::RebuildRequests];
				}
				return;
			}
		}
		SphereClass sphere;
		bool matched;
		const auto project = [&](SphereClass &bounds) {
			AABoxClass box(meshBox);
			Real scale;
			if (!rts::ProjectShadowBounds(box, lightPosWorld, floorZ, scale)) return false;
			bounds.Init(box.Center, box.Extent.Length());
			return true;
		};
		const auto outside = [](const SphereClass &bounds) {
			return CollisionMath::Overlap_Test(*shadowCameraFrustum, bounds) == CollisionMath::OUTSIDE;
		};
		const auto *hint = &m_tasks[lightIndex][meshIndex];
		const bool rejected = settings.gather ?
			casterSpheres.RejectUnbuilt<true>(hint, meshBox, lightPosWorld, floorZ, sphere, matched, project, outside) :
			casterSpheres.RejectUnbuilt(hint, meshBox, lightPosWorld, floorZ, sphere, matched, project, outside);
		if (shadowCounts)
		{
			if (settings.casterLaneCounters)
			{
				++casterLaneStats.unbuilt;
				if (rejected && matched) ++casterLaneStats.cachedOutside;
				if (rejected && !matched) ++casterLaneStats.projectedOutside;
			}
			++casterStats.unbuilt;
			if (matched) ++casterStats.matched;
			if (rejected)
			{
				++shadowCounts->values[ShadowCounts::RebuildRequests];
				if (matched) ++casterStats.rejected;
			}
		}
		if (rejected) return;
	}
	// Static leaves must still execute every preceding transform and bounds
	// callback. Only avoid the full reconstruction setup when the original
	// signed axes, vertical tolerance and light prove it cannot rebuild.
	// STATE_UNKNOWN retains the normal parent and frustum checks below.
	if (settings.casterState)
	{
		Geometry *volume = m_tasks[lightIndex][meshIndex].m_volume;
		if (volume && !(volume->GetFlags() & SHADOW_DYNAMIC) && !volume->staticUploadPending &&
			UnchangedShadowProjection(settings, *meshXform, m_objectXformHistory[lightIndex][meshIndex],
				lightPosWorld, m_tasks[lightIndex][meshIndex].m_lightHistory))
		{
			volume->setVisibleState(Geometry::STATE_UNKNOWN);
			return;
		}
	}
	// Keep the inverse, corner and silhouette scratch out of the early
	// rejection path. Both paths above have already advanced this task
	// exactly once, after the ordinary transform/bounds callbacks.
	finishMeshVolume(meshIndex, lightIndex, meshXform, meshBox, lightPosWorld, floorZ, checkUnbuilt, false);
}

void W3DVolumetricShadow::finishMeshVolume(Int meshIndex, Int lightIndex,
	const Matrix3D *meshXform, const AABoxClass &meshBox, const Vector3 &lightPosWorld,
	float floorZ, bool checkUnbuilt, bool projectionChanged)
{
	const auto &settings = ShadowOptions();
#endif

	Vector3 lightPosObject;
	Matrix4x4 worldToObject;
	Vector3 objectCenter;
	Vector3 toLight;
	Vector3 toPrevLight;
	Vector3 prevPosToLight;
	Vector3 prevObjPosition;
	//Figuring out if mesh has rotated is cheaper (no normalization) than figuring out if light angle has changed.
	//So we divide the 2 tests.  Also, our light (sun) almost never moves so no second test needed at all.
	Bool isMeshRotating = false;	//flag if mesh has rotated since last update. Translation doesn't matter for infinite light source.
	Bool isLightMoving = false;	//flag if light has moved since last update.

	Matrix4x4 objectToWorld(*meshXform);
	Matrix4x4 *prevXForm=&m_objectXformHistory[ lightIndex ][meshIndex];

	//
	// build the shadow silhouette and construct shadow volume from
	// this light location.  The for loop wrapped around this is
	// theoretical code for future enhancements of multiple lights that
	// cast shadows
	//

#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	// A conclusive result from this same leaf needs no second set of
	// axis products or light comparisons. Retain all reconstruction work.
	if (projectionChanged)
	{
		meshXform->Get_Translation(&objectCenter);
		// Only dynamic leaves without a vertex slot reach this shortcut.
		// Only the combined rebuild predicate matters for them, even when
		// height alone changed. Static promotion still needs both flags.
		isMeshRotating = true;
	}
	else
	{
#endif
#ifdef CNC3 //(gth) numerical error requires that the axis vectors be normalized...

	//When dealing with infinite light sources, we can assume that the shadow doesn't
	//change much based on object position.  Only the orientation to light matters.
	Vector3 va = (Vector3 &)(*prevXForm)[0];
	Vector3 vb = (Vector3 &)objectToWorld[0];
	va.Normalize();
	vb.Normalize();
	// Opposite axes change the light-relative extrusion, even for symmetric meshes.
	Real cosAngle = Vector3::Dot_Product(va,vb);

	if (cosAngle >= cosAngleToCare)
	{

		va = (Vector3 &)(*prevXForm)[1];
		vb = (Vector3 &)objectToWorld[1];
		va.Normalize();
		vb.Normalize();
		cosAngle = Vector3::Dot_Product(va,vb);

		if (cosAngle >= cosAngleToCare)
		{
			va = (Vector3 &)(*prevXForm)[2];
			vb = (Vector3 &)objectToWorld[2];
			va.Normalize();
			vb.Normalize();
			cosAngle = Vector3::Dot_Product(va,vb);
			if (cosAngle < cosAngleToCare)
				isMeshRotating=true;
		}
		else
			isMeshRotating =true;
	}
	else
		isMeshRotating =true;


#else // CNC3 (old generals code)

#ifdef ASSUME_NEAR_LIGHTSOURCE
	if (memcmp(&objectToWorld,prevXForm,sizeof(objectToWorld)))
		isMeshRotating = true; //mesh transform has not changed since last update.
#else
	//When dealing with infinite light sources, we can assume that the shadow doesn't
	//change much based on object position.  Only the orientation to light matters.
	// Opposite axes change the light-relative extrusion, even for symmetric meshes.
	Real cosAngle = Vector3::Dot_Product((Vector3 &)(prevXForm->operator [](0)),(Vector3 &)(objectToWorld.operator [](0)));
	if (cosAngle >= cosAngleToCare)
	{	cosAngle = Vector3::Dot_Product((Vector3 &)(prevXForm->operator [](1)),(Vector3 &)(objectToWorld.operator [](1)));
		if (cosAngle >= cosAngleToCare)
		{
			cosAngle = Vector3::Dot_Product((Vector3 &)(prevXForm->operator [](2)),(Vector3 &)(objectToWorld.operator [](2)));
			if (cosAngle < cosAngleToCare)
				isMeshRotating=true;
		}
		else
			isMeshRotating =true;
	}
	else
		isMeshRotating =true;
#endif	//near light source
#endif // CNC3

	meshXform->Get_Translation(&objectCenter);

	if (lightPosWorld != m_tasks[lightIndex][meshIndex].m_lightHistory)
	{	//Light position has moved, see if enough to matter

		// compute vector from the light to the current object position
		toLight = objectCenter - lightPosWorld;
		toLight.Normalize();

		// compute vector from the previous light to the object position
		toPrevLight = objectCenter - m_tasks[lightIndex][meshIndex].m_lightHistory;
		toPrevLight.Normalize();

		Real cosAngle = fabs (Vector3::Dot_Product(toLight,toPrevLight));
		if (cosAngle < cosAngleToCare)	//less than 45 degree change
			isLightMoving =true;
	}
	else
	///@todo: Find a better way to deal with this - use maximum extrusion once!  Also avoid hit for units climbing hills.
	if (fabs(objectCenter.Z - prevXForm->operator [](2).W) > SHADOW_EXTRUSION_BUFFER)
		isLightMoving = true;	//treat model rising just like rotation since volume needs update for longer extrusion.

#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	}
#endif

	// A failed replacement has no slot even if the light returned to its
	// previous position while the caster was out of view.
	Geometry *priorVolume = m_tasks[lightIndex][meshIndex].m_volume;
	if (rts::NeedsShadowBuild(isLightMoving, isMeshRotating, priorVolume))
	{
#if defined(_WIN64)
		if (shadowCounts) ++shadowCounts->values[ShadowCounts::RebuildRequests];
#endif
		AABoxClass box(meshBox);
		SphereClass sphere;
		Real vectorScaleMax;
		Real det;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		// A rejected rebuild has no side effects only when the slot has
		// never been allocated. A live slot must refresh its local bounds,
		// visibility and history in the ordinary path. Keep the live camera
		// check even on exact hits, after BeginMeshShadowUpdate above.
		const bool unbuilt = !checkUnbuilt && settings.casters.casterStream && !priorVolume && settings.world;
		const auto *hint = &m_tasks[lightIndex][meshIndex];
		if (unbuilt)
		{
			if (shadowCounts) ++casterStats.unbuilt;
			if (casterSpheres.Find(hint, meshBox, lightPosWorld, floorZ, sphere))
			{
				if (shadowCounts) ++casterStats.matched;
				if (CollisionMath::Overlap_Test(*shadowCameraFrustum, sphere) == CollisionMath::OUTSIDE)
				{
					if (shadowCounts) ++casterStats.rejected;
					return;
				}
			}
		}
		// Culling uses world-space bounds only. Defer the object-space
		// light until there is a visible silhouette to update.
#if !defined(_M_ARM64EC) && !defined(DO_TERRAIN_SHADOW_VOLUMES) && !defined(RECORD_SHADOW_STRIP_STATS)
		auto *overlap = settings.world && shadowStripCacheEnabled ? rts::ShadowOverlapWindow::active : nullptr;
		const auto *prepared = overlap && priorVolume ?
			overlap->Lookup(*meshXform, meshBox, lightPosWorld, floorZ) : nullptr;
		// In verification mode only the original operations publish state.
		// Compare each result and its exact sticky flags at the use site.
		const bool verify = prepared && overlap->Verify();
		unsigned before = verify ? _mm_getcsr() : 0;
		if (prepared && !verify) {
			prepared->Project(box, vectorScaleMax);
			if (overlap->stats) ++overlap->stats->projected;
		}
		const bool projected = (prepared && !verify) || (settings.world && rts::ProjectShadowBounds(box, lightPosWorld, floorZ, vectorScaleMax));
		if (verify) {
			++overlap->stats->boxes;
			if (!projected || !prepared->SameProjection(box, vectorScaleMax, before)) ++overlap->stats->badBoxes;
		}
#else
		const bool projected = settings.world && rts::ProjectShadowBounds(box, lightPosWorld, floorZ, vectorScaleMax);
#endif
		if (!projected)
#endif
		{
			Matrix4x4::Inverse(&worldToObject, &det, &objectToWorld);
			Matrix4x4::Transform_Vector(worldToObject,lightPosWorld,&lightPosObject);

			Vector3 Corners[8];
			Vector3 lightRay;
			Real vectorScale,vectorScaleTemp;
			Real length;

			//Get vertices of top of bounding box
			Corners[0]=box.Center+box.Extent;	//top right corner
			Corners[1]=Corners[0];
			Corners[1].X -= 2.0f*box.Extent.X;		//top left corner
			Corners[2]=Corners[1];
			Corners[2].Y -= 2.0f*box.Extent.Y;		//bottom left corner
			Corners[3]=Corners[2];
			Corners[3].X += 2.0f*box.Extent.X;		//bottom right corner

			//Project top volume corners onto ground plane
			lightRay = Corners[0] - lightPosWorld;	//vector light to corner
			length= 1.0f/lightRay.Length();
			lightRay *= length;
			vectorScaleMax=vectorScale=(Real)fabs((Corners[0].Z-floorZ)/lightRay.Z);	//length of vector from top corner to ground.
			Corners[4]=Corners[0]+lightRay*vectorScale;
			vectorScaleMax *= length;

			lightRay = Corners[1] - lightPosWorld;	//vector light to corner
			length= 1.0f/lightRay.Length();
			lightRay *= length;
			vectorScaleTemp=(Real)fabs((Corners[1].Z-floorZ)/lightRay.Z);	//length of vector from top corner to ground.
			Corners[5]=Corners[1]+lightRay*vectorScaleTemp;
			vectorScaleTemp *= length;

			if (vectorScaleTemp > vectorScaleMax)
				vectorScaleMax=vectorScaleTemp;	//keep track of maximum required extrusion length.

			lightRay = Corners[2] - lightPosWorld;	//vector light to corner
			length= 1.0f/lightRay.Length();
			lightRay *= length;
			vectorScale=(Real)fabs((Corners[2].Z-floorZ)/lightRay.Z);	//length of vector from top corner to ground.
			Corners[6]=Corners[2]+lightRay*vectorScale;
			vectorScale *= length;

			if (vectorScale > vectorScaleMax)
				vectorScaleMax=vectorScale;	//keep track of maximum required extrusion length.

			lightRay = Corners[3] - lightPosWorld;	//vector light to corner
			length= 1.0f/lightRay.Length();
			lightRay *= length;
			vectorScaleTemp=(Real)fabs((Corners[3].Z-floorZ)/lightRay.Z);	//length of vector from top corner to ground.
			Corners[7]=Corners[3]+lightRay*vectorScaleTemp;
			vectorScaleTemp *= length;

			if (vectorScaleTemp > vectorScaleMax)
				vectorScaleMax=vectorScaleTemp;	//keep track of maximum required extrusion length.

			box.Init(Corners, 8);	//generate a new bounding box
		}
		sphere.Init(box.Center,box.Extent.Length());	//generate object space bounding sphere containing box.

		CollisionMath::OverlapType result=CollisionMath::Overlap_Test(*shadowCameraFrustum,sphere);
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		if (unbuilt && projected && result == CollisionMath::OUTSIDE)
			casterSpheres.Remember(hint, meshBox, lightPosWorld, floorZ, sphere);
#endif
		if (result == CollisionMath::OVERLAPPED)	//do a more accurate test
			result=CollisionMath::Overlap_Test(*shadowCameraFrustum, box);

		if (result != CollisionMath::OUTSIDE)
		{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
#if !defined(DO_TERRAIN_SHADOW_VOLUMES) && !defined(RECORD_SHADOW_STRIP_STATS)
			auto *ahead = projected && shadowCounts ? rts::ShadowAheadProbe::active : nullptr;
			const auto clockTicks = [] { LARGE_INTEGER t; return QueryPerformanceCounter(&t) ? t.QuadPart : 0LL; };
			const auto start = ahead && ahead->Sample() ? clockTicks() : 0LL;
#endif
			if (projected)
			{
#if !defined(_M_ARM64EC) && !defined(DO_TERRAIN_SHADOW_VOLUMES) && !defined(RECORD_SHADOW_STRIP_STATS)
				if (verify) before = _mm_getcsr();
				if (prepared && !verify && prepared->Transform(lightPosObject)) {
					if (overlap->stats) ++overlap->stats->transformed;
				} else
#endif
				{
					Matrix4x4::Inverse(&worldToObject, &det, &objectToWorld);
					Matrix4x4::Transform_Vector(worldToObject, lightPosWorld, &lightPosObject);
#if !defined(_M_ARM64EC) && !defined(DO_TERRAIN_SHADOW_VOLUMES) && !defined(RECORD_SHADOW_STRIP_STATS)
					if (verify) {
						++overlap->stats->lights;
						if (!prepared->SameLight(lightPosObject, before)) ++overlap->stats->badLights;
					}
#endif
				}
			}
#endif
			//
			// reset the silhouette data and build a new one from this light
			// source perspective
			//

			if (m_numSilhouetteIndices[meshIndex] != 0)
			{	//this silhouette was built before and is being updated.
				//this probably means it will change again in the future.
				//make future updates faster by pre-caching face normals.
				m_geometry->getMesh(meshIndex)->buildPolygonNormals();
			}
			rts::ResetStaticSpill(priorVolume, SHADOW_DYNAMIC);
			bool retainedStrip = false;
			const rts::render::ShadowStripMask *classified = nullptr;
#if defined(_WIN64) && !defined(DO_TERRAIN_SHADOW_VOLUMES) && !defined(RECORD_SHADOW_STRIP_STATS)
			rts::render::ShadowStripMask facing;
			Geometry *previous = m_tasks[lightIndex][meshIndex].m_volume;
			if (shadowStripCacheEnabled && previous && (previous->GetFlags() & SHADOW_DYNAMIC) &&
				!m_tasks[lightIndex][meshIndex].m_vertexSlot && MAX_SHADOW_LIGHTS == 1)
			{
				W3DShadowGeometryMesh *source = m_geometry->getMesh(meshIndex);
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS) && !defined(_M_ARM64EC)
				// The owner may have rebuilt its adjacency since capture.
				// Only the live table and current light can authorize a mask.
				const bool current = prepared && source->hasShadowFaces() && source->m_silhouettes->blocks &&
					prepared->table == source->m_silhouettes->table &&
					prepared->faces == static_cast<unsigned>(source->GetNumPolygon());
				if (verify && current) before = _mm_getcsr();
				if (current && !verify &&
					prepared->Classify(source->m_silhouettes->table, static_cast<unsigned>(source->GetNumPolygon()),
						lightPosObject, facing)) {
					if (overlap->stats) ++overlap->stats->classified;
				} else
#endif
				{
					source->classifyShadowFaces(facing, lightPosObject);
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS) && !defined(_M_ARM64EC)
					if (verify && current) {
						++overlap->stats->masks;
						if (!prepared->SameMask(facing, before)) ++overlap->stats->badMasks;
					}
#endif
				}
				if (facing.Valid())
				{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS) && !defined(_M_ARM64EC)
					if (overlap && projected)
						overlap->page->Remember(*meshXform, lightPosWorld, floorZ, source->m_silhouettes->table,
							source->m_silhouettes->blocks, static_cast<unsigned>(source->GetNumPolygon()));
#endif
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
					if (ahead)
						ahead->Classified(*meshXform, meshBox, lightPosWorld, floorZ,
							source->m_silhouettes->table, static_cast<unsigned>(source->GetNumPolygon()),
							_mm_getcsr() & ~_MM_EXCEPT_MASK, start, clockTicks);
#endif
					if (shadowCounts) ++shadowCounts->values[ShadowCounts::Classified];
					retainedStrip = previous->stripMask.Reproject(facing, *previous,
						m_numSilhouetteIndices[meshIndex], lightPosObject, vectorScaleMax, shadowPackedStripTips);
					if (retainedStrip)
					{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
						if (settings.casters.volumePack && settings.immutable)
						{
							const auto result = previous->snapshot.PackRetained(*previous);
							if (shadowCounts) packStats.Record(result, previous->GetNumActivePolygon());
						}
						else
#endif
							previous->snapshot.Invalidate();
					}
					classified = &facing;
				}
			}
#endif
			if (!retainedStrip)
			{
				resetSilhouette(meshIndex);
				buildSilhouette(meshIndex, &lightPosObject, classified);
			}

			//
			// in a multiple shadow situation we would be allocating a volume
			// for this current shadow light, not the 0 index volume all the time
			//
			if (!m_tasks[lightIndex][meshIndex].m_volume)
				allocateShadowVolume( lightIndex,meshIndex );
			if( m_tasks[lightIndex][meshIndex].m_vertexSlot )
			{	//Updating an existing vertex buffer shadow volume.  This means we're
				//probably dealing with an animated mesh.  Update flags to reflect this fact.
				if (isMeshRotating || isLightMoving)
				{
					if (isMeshRotating)
					{	//rotating meshes will most likely need updates each frame, so stop using static vertex buffers.
						m_tasks[lightIndex][meshIndex].m_volume->SetFlags(
							m_tasks[lightIndex][meshIndex].m_volume->GetFlags() | SHADOW_DYNAMIC);
					}
					//release memory used to store vertices/polygons
					resetShadowVolume( lightIndex,meshIndex );	//free vertex buffers since not used for dynamic.
					//Resize the shadow volume since we'll need room to store the vertices in memory instead of VB.
					allocateShadowVolume( lightIndex,meshIndex );
				}
			}

			//
			// construct the shadow volume at this light position in the
			// passed shadow volume geometry index
			//
			if (m_tasks[lightIndex][meshIndex].m_volume->GetFlags() & SHADOW_DYNAMIC)
			{
#if defined(_WIN64)
				if (shadowCounts)
					++shadowCounts->values[retainedStrip ? ShadowCounts::StripsRetained : ShadowCounts::StripsBuilt];
#endif
				if (!retainedStrip)
				{
					constructVolume( &lightPosObject, vectorScaleMax, lightIndex, meshIndex );
#if defined(_WIN64) && !defined(DO_TERRAIN_SHADOW_VOLUMES) && !defined(RECORD_SHADOW_STRIP_STATS)
					m_tasks[lightIndex][meshIndex].m_volume->stripMask.Remember(facing);
#endif
				}
			}
			else
			{
				Geometry *volume = m_tasks[lightIndex][meshIndex].m_volume;
				volume->staticUploadPending = true;
				volume->setVisibleState(Geometry::STATE_INVISIBLE);
				if (!constructVolumeVB(&lightPosObject, vectorScaleMax, lightIndex, meshIndex))
					return; // no task or history until both buffer writes are published
				volume->staticUploadPending = false;
#if defined(_WIN64)
				if (shadowCounts) ++shadowCounts->values[ShadowCounts::StaticBuilt];
#endif
			}

			//
			// store the current light position and orientation that
			// we constructed shadow info at
			//
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
			// Explicitly retire the prior assertion on a history write,
			// independent of epoch and task generation wraparound.
			if (settings.packRows && m_shadowPack) m_shadowPack->Invalidate(meshIndex);
#endif
			m_objectXformHistory[ lightIndex ][meshIndex] = objectToWorld;
			m_tasks[lightIndex][meshIndex].m_lightHistory = lightPosWorld;

			box.Translate(-objectCenter);	//translate box to object space.
			m_tasks[lightIndex][meshIndex].m_volume->setBoundingBox(box);
			sphere.Center -= objectCenter;
			m_tasks[lightIndex][meshIndex].m_volume->setBoundingSphere(sphere);
			m_tasks[lightIndex][meshIndex].m_volume->setVisibleState(Geometry::STATE_VISIBLE);	//this volume needs rendering.
		}
		else
		if (m_tasks[lightIndex][meshIndex].m_volume)
		{	//outside view frustum, shadow wasn't updated.
			box.Translate(-objectCenter);	//translate box to object space.
			m_tasks[lightIndex][meshIndex].m_volume->setBoundingBox(box);
			sphere.Center -= objectCenter;
			m_tasks[lightIndex][meshIndex].m_volume->setBoundingSphere(sphere);
			m_tasks[lightIndex][meshIndex].m_volume->setVisibleState(Geometry::STATE_INVISIBLE);
		}
	}
	else
	{	//not reconstructing volume, so don't know if visible or not.
		if (m_tasks[lightIndex][meshIndex].m_volume)
			m_tasks[lightIndex][meshIndex].m_volume->setVisibleState(Geometry::STATE_UNKNOWN);
	}
}

// addSilhouetteEdge ==========================================================
// It has been determined that the polygon neighbor in the "neighborIndex"
// of "visible" needs to be added to the silhouette.  We will add those two
// vertex indices to the silhouette in the order they were specified in
// "visible" to assure that the constructed edge is in counter clockwise order
// ============================================================================
void W3DVolumetricShadow::addSilhouetteEdge(Int meshIndex, PolyNeighbor *visible, PolyNeighbor *hidden )
{
	Int i;
	Int neighborIndex = 0;
	Short visibleIndexList[ 3 ];
	Short edgeStart, edgeEnd;

	W3DShadowGeometryMesh *geomMesh=m_geometry->getMesh(meshIndex);

	// sanity
	assert( visible && hidden );

	//
	// which index in the neighbor list of "visible" refers to the
	// polygon "hidden"
	//
	for( i = 0; i < MAX_POLYGON_NEIGHBORS; i++ )
	{

		if( visible->neighbor[ i ].neighborIndex == hidden->myIndex )
		{

			neighborIndex = i;
			break;  // exit for

		}

	}

	// get the three vertex indices of "visible"
	geomMesh->GetPolygonIndex( visible->myIndex, visibleIndexList );

	//
	// we know that 2 of the 3 vertex indices will be present in the edge.
	// will construct the edge as follows to ensure we have counter
	// clockwise order.  note that this assumes the vertices of the
	// polygons specified in the geometry are in counter clockwise order,
	// which they are
	//
	// 1) [ v1  Absent, v2 Present, v3 Present ] -> edge = (v2, v3)
	// 2) [ v1 Present, v2  Absent, v3 Present ] -> edge = (v3, v1)
	// 3) [ v1 Present, v2 Present, v3 Absent  ] -> edge = (v1, v2)
	//
	if( (visibleIndexList[ 0 ] !=
			 visible->neighbor[ neighborIndex ].neighborEdgeIndex[ 0 ]) &&
			(visibleIndexList[ 0 ] !=
			visible->neighbor[ neighborIndex ].neighborEdgeIndex[ 1 ]) )
	{

		// case 1 above
		edgeStart = visibleIndexList[ 1 ];
		edgeEnd = visibleIndexList[ 2 ];

	}
	else if( (visibleIndexList[ 1 ] !=
					 visible->neighbor[ neighborIndex ].neighborEdgeIndex[ 0 ]) &&
					 (visibleIndexList[ 1 ] !=
					 visible->neighbor[ neighborIndex ].neighborEdgeIndex[ 1 ]) )
	{

		// case 2 above
		edgeStart = visibleIndexList[ 2 ];
		edgeEnd = visibleIndexList[ 0 ];

	}
	else
	{

		// case 3 above
		edgeStart = visibleIndexList[ 0 ];
		edgeEnd = visibleIndexList[ 1 ];

	}

	// add to silhouette edge list
	addSilhouetteIndices(meshIndex, edgeStart, edgeEnd );

}

// addNeighborlessEdges =======================================================
// Given a polygon neighbor information, it has been determined that this
// polygon is visible and has edges which are not connected to other
// polygons, these edges need to be added to the silhouette.  The edge(s)
// must be added in such an order that we create silhouette edges in a
// counter clockwise order.
// ============================================================================
void W3DVolumetricShadow::addNeighborlessEdges(Int meshIndex, PolyNeighbor *us )
{
	Short vertexIndexList[ 3 ];
	Int i, j;
	Short edgeStart, edgeEnd;
	Bool addEdge;

	// sanity
	assert( us );

	W3DShadowGeometryMesh *geomMesh = m_geometry->getMesh(meshIndex);

	// get the vertex index list from the geometry
	geomMesh->GetPolygonIndex( us->myIndex, vertexIndexList );

	//
	// go through each edge, if these indices to NOT appear TOGETHER in
	// neighbor list then we must add it.
	//
	for( i = 0; i < 3; i++ )
	{

		// get the edge start and end vertex indices
		edgeStart = vertexIndexList[ i ];
		if( i == 2 )
			edgeEnd = vertexIndexList[ 0 ];  // wraps to begging of list
		else
			edgeEnd = vertexIndexList[ i + 1 ];

		// do these two vertices appear in a neighbor list of the poly?
		addEdge = TRUE;
		for( j = 0; j < MAX_POLYGON_NEIGHBORS; j++ )
		{

			if( us->neighbor[ j ].neighborIndex != NO_NEIGHBOR )
			{

				if( (us->neighbor[ j ].neighborEdgeIndex[ 0 ] == edgeStart &&
						 us->neighbor[ j ].neighborEdgeIndex[ 1 ] == edgeEnd) ||
						(us->neighbor[ j ].neighborEdgeIndex[ 1 ] == edgeStart &&
						 us->neighbor[ j ].neighborEdgeIndex[ 0 ] == edgeEnd) )
				{

					addEdge = FALSE;
					break;  // exit for j, no need to search on

				}

			}

		}

		// add the edge if no neighbors have that edge
		if( addEdge == TRUE )
		{

			addSilhouetteIndices(meshIndex, edgeStart, edgeEnd );

		}

	}

}

// addSilhouetteIndices =======================================================
// Add these two indices to the silhouette data
// ============================================================================
void W3DVolumetricShadow::addSilhouetteIndices(Int meshIndex, Short edgeStart, Short edgeEnd )
{

//	DBGPRINTF(( "addSilhouetteIndices: Adding (%d,%d), the storage before the add is = (%d/%d)\n",
//							edgeStart, edgeEnd, m_numSilhouetteIndices, m_maxSilhouetteEntries ));

	// add to silhouette edge list
	assert( m_numSilhouetteIndices[meshIndex] < m_maxSilhouetteEntries[meshIndex] );
	m_silhouetteIndex[meshIndex][ m_numSilhouetteIndices[meshIndex]++ ] = edgeStart;
	assert( m_numSilhouetteIndices[meshIndex] < m_maxSilhouetteEntries[meshIndex] );
	m_silhouetteIndex[meshIndex][ m_numSilhouetteIndices[meshIndex]++ ] = edgeEnd;

}

// buildSilhouette ============================================================
// Given a light position, and our polygon neighbor information this will
// build the silhouette of the object edges from the given light position
// ============================================================================
void W3DVolumetricShadow::buildSilhouette(Int meshIndex, Vector3 *lightPosObject, const rts::render::ShadowStripMask *classified)
{
	(void)classified;
	PolyNeighbor *polyNeighbor;  // the poly we're looking at right now
	Vector3 lightVector;  // vector from light to polygon
	Bool visibleNeighborless;
	Int numPolys;  // number of polys in our geometry
	W3DShadowGeometryMesh *geomMesh;
	Int i, j;
	Int meshEdgeStart=0; //index to first edge contributed by specific mesh

	//
	// go through each of our shadow geometry polygon info and find out
	// which polys are visible from this light source and which ones are not
	//

	geomMesh = m_geometry->getMesh(meshIndex);

	//record where this meshes indices will begin.
	meshEdgeStart=m_numSilhouetteIndices[meshIndex];

	numPolys = geomMesh->GetNumPolygon();
#if defined(_WIN64) && !defined(DO_TERRAIN_SHADOW_VOLUMES)
	// The neighbor walk depends only on immutable topology and which
	// faces are lit. Keep the original subtractions, dot products and
	// strict comparison, including grazing lights. Never reuse extrusion.
	using rts::render::ShadowSilhouetteCache;
	ShadowSilhouetteCache *cache = nullptr;
	unsigned char visible[ShadowSilhouetteCache::MaxFaces];
	if (shadowSilhouetteCacheEnabled && !meshEdgeStart && numPolys >= 8 &&
		numPolys <= ShadowSilhouetteCache::MaxFaces && geomMesh->m_polyNeighbors &&
		geomMesh->m_numPolyNeighbors == numPolys && geomMesh->m_polygonNormals &&
		m_maxSilhouetteEntries[meshIndex] > 0)
	{
		// A second visit justifies the cache. One-off static meshes never
		// allocate a cache, and uncommon meshes use the existing path.
		if (!geomMesh->m_silhouettes)
			geomMesh->m_silhouettes = NEW SharedShadowSilhouettes;
		cache = geomMesh->m_silhouettes;
	}
	if (cache)
	{
		if (!classified || !classified->Expand(visible, numPolys))
		{
			for (i = 0; i < numPolys; ++i)
			{
				Short poly[3];
				geomMesh->GetPolygonIndex(i, poly);
				lightVector = geomMesh->GetVertex(poly[0]) - *lightPosObject;
				visible[i] = Vector3::Dot_Product(lightVector, geomMesh->GetPolygonNormal(i)) < 0.0f ?
					POLY_VISIBLE : 0;
			}
		}
		const int count = cache->lookup(visible, numPolys, m_silhouetteIndex[meshIndex],
			m_maxSilhouetteEntries[meshIndex]);
		if (count >= 0)
		{
			m_numSilhouetteIndices[meshIndex] = static_cast<Short>(count);
			m_numIndicesPerMesh[meshIndex] = count;
			return;
		}
		for (i = 0; i < numPolys; ++i)
			geomMesh->m_polyNeighbors[i].status = visible[i];
	}
	else
#endif
	for( i = 0; i < numPolys; i++ )
	{
		Short poly[ 3 ];

		// get this polygon neighbor information
		polyNeighbor = geomMesh->GetPolyNeighbor( i );

		// take this opportunity to initialize our processing flags to zero
		polyNeighbor->status = 0;

		// get the normal for this polygon
		const Vector3& normal=geomMesh->GetPolygonNormal(i);

		// get the vertex indices at this polygon
		geomMesh->GetPolygonIndex( i, poly );

		//
		// find out "lightVector" to this polygon
		//
		// since our light source could be very close to the object and that
		// would change the shadow we are going to say that the light vector
		// is from the light position to one of the vertices in the polygon.
		// To be more correct we should use the center of the polygon but
		// this is a good approximation ... an ever broader approximation that
		// we could use would be the object center
		//
		const Vector3& vertex=geomMesh->GetVertex( poly[ 0 ] );
		lightVector= vertex - *lightPosObject;

		//
		// dot the light vector with the normal of the polygon to see if the
		// poly is visible from this location
		//
		if( Vector3::Dot_Product( lightVector, normal ) < 0.0f )
			BitSet( polyNeighbor->status, POLY_VISIBLE );

	}

	//
	// check all our polys using our poly neighbors, where one poly neighbor
	// is not the same visible status as a neighbor that represents a
	// silhouette edge
	//
	for( i = 0; i < numPolys; i++ )
	{
		PolyNeighbor *otherNeighbor;

		// get this poly neighbor ... this is "us"
		polyNeighbor = geomMesh->GetPolyNeighbor( i );

		// initialize ourselves to not be a visible edge
		visibleNeighborless = FALSE;

		// check our 3 potential neighbors
		for( j = 0; j < MAX_POLYGON_NEIGHBORS; j++ )
		{

			// initialize this neighbor to nuttin
			otherNeighbor = nullptr;

			// get our neighbor if present and cull them if processed
			if( polyNeighbor->neighbor[ j ].neighborIndex != NO_NEIGHBOR )
			{

				// get the jth polygon neighbor ... this is "them"
				otherNeighbor =
					geomMesh->GetPolyNeighbor(
						polyNeighbor->neighbor[ j ].neighborIndex );

				//
				// ignore neighbors that are marked as processed as those
				// ones have already detected edges if present
				//
				if( BitIsSet( otherNeighbor->status, POLY_PROCESSED ) )
					continue;  // for j

			}

			//
			// finally, if our own visible status is different from our
			// neighbor visible status then that defines an edge we must
			// add to the silhouette.  Also, a visible polygon that has
			// no neighbor automatically makes a silhouette edge.  Note that
			// if we have no neighbor we just record the fact that we have
			// real model end edges to add after this inner j loop;
			//
			if( BitIsSet( polyNeighbor->status, POLY_VISIBLE ) )
			{

				// check for no neighbor edges
				if( otherNeighbor == nullptr )
				{

					visibleNeighborless = TRUE;

				}
				else if( BitIsSet( otherNeighbor->status, POLY_VISIBLE ) == FALSE )
				{

					// "we" are visible and "they" are not
					addSilhouetteEdge(meshIndex, polyNeighbor, otherNeighbor );

				}

			}
			else if( otherNeighbor != nullptr &&
							 BitIsSet( otherNeighbor->status, POLY_VISIBLE ) )
			{

				// "they" are visible and "we" are not
				addSilhouetteEdge(meshIndex, otherNeighbor, polyNeighbor );

			}

		}

		//
		// if this polygon is visible, add any edges that are not
		// neighbors of adjacent polygons.
		//
		if( visibleNeighborless == TRUE )
		{

			addNeighborlessEdges(meshIndex, polyNeighbor );

		}

		//
		// this polyNeighbor is now considered "processed", any other
		// polygons that reference back to this one can ignore their
		// processing cause any edges were already detected
		//
		BitSet( polyNeighbor->status, POLY_PROCESSED );

	}

	//record number of edge indices contrinuted by this mesh
	m_numIndicesPerMesh[meshIndex]=m_numSilhouetteIndices[meshIndex]-meshEdgeStart;
#if defined(_WIN64) && !defined(DO_TERRAIN_SHADOW_VOLUMES)
	if (cache)
		cache->remember(visible, numPolys, m_silhouetteIndex[meshIndex], m_numIndicesPerMesh[meshIndex]);
#endif

}

// constructVolume ============================================================
// Given a fresh new geometry class called "shadowVolume" to hold the actual
// shadow volume data, this method will create the shadow volume polygons
// given the information in the current silhouette of this Shadow and the
// light source position.
//
// The light source should be in object space and the shadow volume polygon
// data is also constructed in object space.
//
// The polygon we will create for a given edge will be that edge extruded
// out in the direction away from the light source.  This conceptual 4 sided
// polygon is however broken up into two triangles for storage.
//
// This version is designed to construct the volume inside a system memory
// buffer - to be rendered via a dynamic vertex buffer.
//
// ============================================================================
void W3DVolumetricShadow::constructVolume( Vector3 *lightPosObject,Real shadowExtrudeDistance, Int volumeIndex, Int meshIndex )
{
	Geometry *shadowVolume;
	Vector3 extrude2;  // the polypoints extruded from edge and light
	Short indexList[ 3 ];
	Int i,k;
	Int vertexCount;
	Int polygonCount;
	Int indicesPerMesh;
	W3DShadowGeometryMesh *geomMesh;

	// sanity
	if( volumeIndex < 0 ||
			volumeIndex >= MAX_SHADOW_LIGHTS ||
			lightPosObject == nullptr )
	{

		assert( 0 );
		return;

	}

	// get the geometry struct we're storing the actual shadow volume data in
	shadowVolume = m_tasks[volumeIndex][meshIndex].m_volume;

	if( shadowVolume == nullptr )
	{

//		DBGPRINTF(( "No volume allocated at index '%d'\n", volumeIndex ));
		assert( 0 );
		return;

	}

	// step through each of the silhouette pairs
	vertexCount = 0;
	polygonCount = 0;

	indicesPerMesh=m_numIndicesPerMesh[meshIndex];
	// BeginShadowVolumeRebuild drops the snapshot when it clears the counts.
	if (!rts::render::BeginShadowVolumeRebuild(*shadowVolume, indicesPerMesh))
		return;	//nothing to draw

	geomMesh = m_geometry->getMesh(meshIndex);

#ifdef RECORD_SHADOW_STRIP_STATS
	Int numStrips=0;	//keeps track of number of strips generated.
	Int stripLength=1;	//keeps track of segments in strip (each being 2 triangles).
	Int maxStripLength=0;	//keeps track of longest strip generated.
#endif

	Short *silhouetteIndices=m_silhouetteIndex[meshIndex];

	//Initialize first strip info
	Short stripStartIndex=silhouetteIndices[ 0 ];
	Short stripStartVertex=0;

	//Insert the first vertex and extrusion into strip.
	// get edge point
	const Vector3& ev2=  // second edge of silhouette
		geomMesh->GetVertex( silhouetteIndices[ 0 ] );

	// take one edge point and extrude away from the light
	extrude2 = ev2 - *lightPosObject;
	extrude2 *= shadowExtrudeDistance;
	extrude2 += ev2;

	shadowVolume->SetVertex( vertexCount, &ev2 );
	shadowVolume->SetVertex( vertexCount + 1, &extrude2 );

	vertexCount=2;
	Int lastEdgeVertex2Index=0;
	Int lastExtrude2Index=1;

	for( i = 0; i < indicesPerMesh; i += 2 )
	{
		Short currentEdgeEnd=silhouetteIndices[i+1];

		//look for edge connected to this one and move it next to this edge
		//in index list.  Rendering edges back-to-back improves vertex cache usage.
		for (k=i+2; k<indicesPerMesh; k+=2)
			if (silhouetteIndices[k]==currentEdgeEnd)
			{	//swap the two edges
				std::swap(silhouetteIndices[i + 2], silhouetteIndices[k]);
				std::swap(silhouetteIndices[i + 3], silhouetteIndices[k + 1]);
				break;
			}

		if (k >= indicesPerMesh)
		{	//reached end of strip. Insert final edge.
			//Check if last edge wraps around to start.
			if (currentEdgeEnd == stripStartIndex)
			{	//add end of strip that wraps around to start (forming closed cylinder/shape)
				//
				// add the polygon consisting of the two edge vertices and the
				// first extruded point
				//
				indexList[ 0 ] = lastEdgeVertex2Index;  // lastedgeVertex2 index
				indexList[ 1 ] = lastExtrude2Index;  // lastextrude2 index
				indexList[ 2 ] = stripStartVertex;  // edgeVertex2 index
				shadowVolume->SetPolygonIndex( polygonCount, indexList );

				indexList[ 0 ] = stripStartVertex;  // edgeVertex2 index
				indexList[ 1 ] = lastExtrude2Index;  // extrude1 index
				indexList[ 2 ] = stripStartVertex+1;  // extrude2 index
				shadowVolume->SetPolygonIndex( polygonCount + 1, indexList );
			}
			else
			{	//add end of strip.  Finishes the last 2 polygons.
				const Vector3& ev=geomMesh->GetVertex(currentEdgeEnd);
				shadowVolume->SetVertex( vertexCount, &ev );

				//
				// add the polygon consisting of the two edge vertices and the
				// first extruded point
				//
				indexList[ 0 ] = lastEdgeVertex2Index;  // lastedgeVertex2 index
				indexList[ 1 ] = lastExtrude2Index;  // lastextrude2 index
				indexList[ 2 ] = vertexCount;  // edgeVertex2 index
				shadowVolume->SetPolygonIndex( polygonCount, indexList );

				// take the other edge point and extrude away from light
				extrude2 = ev - *lightPosObject;
				extrude2 *= shadowExtrudeDistance;
				extrude2 += ev;
				// add the one new vertex
				shadowVolume->SetVertex( vertexCount + 1, &extrude2 );

				indexList[ 0 ] = vertexCount;  // edgeVertex2 index
				indexList[ 1 ] = lastExtrude2Index;  // extrude1 index
				indexList[ 2 ] = vertexCount+1;  // extrude2 index
				shadowVolume->SetPolygonIndex( polygonCount + 1, indexList );

				lastEdgeVertex2Index=vertexCount;
				lastExtrude2Index=vertexCount+1;
				vertexCount += 2;
			}

			if ((i+2) >= indicesPerMesh)
			{	//finished with all silhouette edges
				polygonCount += 2;
#ifdef RECORD_SHADOW_STRIP_STATS
				numStrips++;
#endif
				break;	//reached end of all edges
			}

			//Start a new strip by adding first vertex and extrusion.
			const Vector3& ev=geomMesh->GetVertex( silhouetteIndices[ i+2 ] );
			// take one edge point and extrude away from the light
			extrude2 = ev - *lightPosObject;
			extrude2 *= shadowExtrudeDistance;
			extrude2 += ev;

			lastEdgeVertex2Index=vertexCount;
			lastExtrude2Index=vertexCount + 1;
			//record start of new strip info
			stripStartIndex=silhouetteIndices[ i+2 ];
			stripStartVertex=lastEdgeVertex2Index;

			shadowVolume->SetVertex( lastEdgeVertex2Index, &ev );
			shadowVolume->SetVertex( lastExtrude2Index, &extrude2 );
			vertexCount += 2;

			polygonCount += 2;
#ifdef RECORD_SHADOW_STRIP_STATS
			numStrips++;
			stripLength=1;
#endif
			continue;
		}
		else
		{	//continue existing strip by adding extra vertex and extrusion

			const Vector3& ev=geomMesh->GetVertex( currentEdgeEnd );
			shadowVolume->SetVertex( vertexCount, &ev );
			//
			// add the polygon consisting of the two edge vertices and the
			// first extruded point
			//
			indexList[ 0 ] = lastEdgeVertex2Index;  // lastedgeVertex2 index
			indexList[ 1 ] = lastExtrude2Index;  // lastextrude2 index
			indexList[ 2 ] = vertexCount;  // edgeVertex2 index
			shadowVolume->SetPolygonIndex( polygonCount, indexList );

			// take the other edge point and extrude away from light
			extrude2 = ev - *lightPosObject;
			extrude2 *= shadowExtrudeDistance;
			extrude2 += ev;

			// add the one new vertex
			shadowVolume->SetVertex( vertexCount + 1, &extrude2 );

			indexList[ 0 ] = vertexCount;  // edgeVertex2 index
			indexList[ 1 ] = lastExtrude2Index;  // extrude1 index
			indexList[ 2 ] = vertexCount+1;  // extrude2 index
			shadowVolume->SetPolygonIndex( polygonCount + 1, indexList );

			lastEdgeVertex2Index=vertexCount;
			lastExtrude2Index=vertexCount+1;

			vertexCount += 2;
			polygonCount += 2;
		}
#ifdef RECORD_SHADOW_STRIP_STATS
		//Continuing strip.
		stripLength++;
		maxStripLength=__max(maxStripLength,stripLength);
#endif
	}

	shadowVolume->SetNumActivePolygon(polygonCount);
	shadowVolume->SetNumActiveVertex(vertexCount);
}

// constructVolumeVB ==========================================================
// Given a fresh new geometry class called "shadowVolume" to hold the actual
// shadow volume data, this method will create the shadow volume polygons
// given the information in the current silhouette of this Shadow and the
// light source position.
//
// The light source should be in object space and the shadow volume polygon
// data is also constructed in object space.
//
// The polygon we will create for a given edge will be that edge extruded
// out in the direction away from the light source.  This conceptual 4 sided
// polygon is however broken up into two triangles for storage.
//
// This version is designed to construct the volume directly inside a vertex
// buffer so it's optimal for static geometry.  Since it's assumed to be called
// only once per model, we can use some more expensive computations to generate
// the volume.
//
// ============================================================================
static void SetShadowVertexPosition(VertexFormatXYZ &vertex, const Vector3 &position)
{
	vertex.x = position.X;
	vertex.y = position.Y;
	vertex.z = position.Z;
}

static void SetShadowVertexPosition(Vector3 &vertex, const Vector3 &position)
{
	vertex = position;
}

struct StaticShadowWriter
{
	typedef VertexFormatXYZ Vertex;
	W3DShadowGeometryMesh *geomMesh;
	Vector3 *lightPosObject;
	Real shadowExtrudeDistance;

	template<class Destination>
	void WritePair(Destination *pair, int sourceIndex)
	{
		const Vector3 &position = geomMesh->GetVertex(sourceIndex);
		Vector3 extruded = position - *lightPosObject;
		extruded *= shadowExtrudeDistance;
		extruded += position;
		SetShadowVertexPosition(pair[0], position);
		SetShadowVertexPosition(pair[1], extruded);
	}
};

bool W3DVolumetricShadow::constructVolumeVB( Vector3 *lightPosObject,Real shadowExtrudeDistance, Int volumeIndex, Int meshIndex )
{
	if (volumeIndex < 0 || volumeIndex >= MAX_SHADOW_LIGHTS || !lightPosObject ||
		!m_tasks[volumeIndex][meshIndex].m_volume)
	{
		assert(0);
		return false;
	}

	const rts::ShadowBuildEpoch build(shadowUploadRenderEpoch);
	const rts::StaticShadowLimits limits = { MAX_VB_SIZES * MIN_SLOT_SIZE, MAX_IB_SIZES * MIN_SLOT_SIZE,
		SHADOW_VERTEX_SIZE, SHADOW_INDEX_SIZE };
	StaticShadowWriter writer = { m_geometry->getMesh(meshIndex), lightPosObject, shadowExtrudeDistance };
	rts::StaticShadowStrip<StaticShadowWriter> strip = { writer, m_silhouetteIndex[meshIndex],
		m_numIndicesPerMesh[meshIndex] };
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG) && (defined(_M_X64) || defined(__x86_64__))
	if (ShadowOptions().stream && shadowStaticBatchingEnabled &&
		!rts::render::ShadowStreamReuseDiagnostics::instance().enabled())
	{
		auto &volume = *m_tasks[volumeIndex][meshIndex].m_volume;
		rts::StaticShadowCapture<StaticShadowWriter, 4096> capture(strip);
		const bool built = rts::BuildShadowStrip<VertexBufferClass::AppendLockClass, IndexBufferClass::AppendLockClass>(
			build, *TheW3DBufferManager, m_tasks[volumeIndex][meshIndex].m_vertexSlot,
			m_tasks[volumeIndex][meshIndex].m_indexSlot, volume, SHADOW_DYNAMIC, limits, capture);
		// A callback during lock destruction may have deleted the caster.
		if (!built || !build.IsCurrent()) return false;
		return capture.Finish(true, volume.snapshot);
	}
#endif
	return rts::BuildShadowStrip<VertexBufferClass::AppendLockClass, IndexBufferClass::AppendLockClass>(
		build, *TheW3DBufferManager, m_tasks[volumeIndex][meshIndex].m_vertexSlot,
		m_tasks[volumeIndex][meshIndex].m_indexSlot, *m_tasks[volumeIndex][meshIndex].m_volume,
		SHADOW_DYNAMIC, limits, strip);
}

// allocateShadowVolume =======================================================
// Allocate a space for us to construct the shadow volume in
// ============================================================================
Bool W3DVolumetricShadow::allocateShadowVolume( Int volumeIndex, Int meshIndex )
{
	Int numVertices, numPolygons;
	Geometry *shadowVolume;

	// sanity
	if( volumeIndex < 0 || volumeIndex >= MAX_SHADOW_LIGHTS )
	{

//		DBGPRINTF(( "Illegal allocate shadow volume index '%d'\n", volumeIndex ));
		assert( 0 );
		return FALSE;

	}

#if defined(_WIN64)
	BeginMeshShadowUpdate(m_tasks[volumeIndex][meshIndex],
		m_tasks[volumeIndex][meshIndex].m_volume);
#endif

	if ((shadowVolume = m_tasks[volumeIndex][meshIndex].m_volume) == nullptr)
	{
		// poolify
		shadowVolume = NEW Geometry;		// create the new geometry
		// we now have one more valid geometry volume
		m_shadowVolumeCount[meshIndex]++;
	}

	if( shadowVolume == nullptr )
	{

//		DBGPRINTF(( "Unable to allocate '%d' shadow volume\n", volumeIndex ));
		assert( 0 );
		// we now have one more valid geometry volume
		m_shadowVolumeCount[meshIndex]--;
		return FALSE;

	}

	// assign to list
	m_tasks[volumeIndex][meshIndex].m_volume = shadowVolume;

	//
	// polygons are determined from the edges extruded from the light.
	// since we have a list of disjoint edge pairs we will have a 4 sided
	// polygon for each edge pair, however we will be splitting the
	// 4 sided polys into 2 triangles so it just works out that num polys
	// is the number of silhouette indices
	//
	numPolygons = m_maxSilhouetteEntries[meshIndex];

	//
	// vertices are an extrusion of the edges, and since we have disjoint
	// pairs of edge indices we will have num indices * 2 actual vertex
	// points.  it may be a good future optimization to not duplicate
	// any vertices that appear twice here, but then again the cost over
	// optimizing this routine over the rendering and transformation
	// optimization may not be worth it
	//
	numVertices = m_maxSilhouetteEntries[meshIndex] * 2;

	//Only allocate space here for dynamic shadows.  Shadows for static/non-animated
	//models will be stored in vertex buffers which are allocated once exact size
	//is known.
	if (shadowVolume->GetFlags() & SHADOW_DYNAMIC)
	{
		//for dynamic shadow casters, we need to allocate the maximum amount of vertices that could ever be required.
//		if (m_tasks[volumeIndex][meshIndex].m_vertexSlot)
//			TheW3DBufferManager->releaseSlot(m_tasks[volumeIndex][meshIndex].m_vertexSlot);
//		m_tasks[volumeIndex][meshIndex].m_vertexSlot = TheW3DVertexBufferManager->getSlot(W3DVertexBufferManager::VBM_FVF_XYZ, numVertices);

		// allocate memory for the vertices and polygons
		if( shadowVolume->Create( numVertices, numPolygons ) == FALSE )
		{

	//		DBGPRINTF(( "Unable to create shadow volume\n" ));
			assert( 0 );
			delete shadowVolume;
			return FALSE;

		}
	}

	return TRUE;  // success

}

// resetShadowVolume ==========================================================
// Reset the contents of the shadow volume information.  Since we're using
// a geometry class it would be ideal if these structures had a reset
// option where their resources were released back to a pool rather than
// delete and allocate new storage space
// ============================================================================
void W3DVolumetricShadow::resetShadowVolume( Int volumeIndex, Int meshIndex )
{
	Geometry *geometry;

	// sanity
	if( volumeIndex < 0 || volumeIndex >= MAX_SHADOW_LIGHTS )
	{

//		DBGPRINTF(( "Illegal reset shadow volume index '%d'\n", volumeIndex ));
		assert( 0 );
		return;

	}

#if defined(_WIN64)
	BeginMeshShadowUpdate(m_tasks[volumeIndex][meshIndex],
		m_tasks[volumeIndex][meshIndex].m_volume);
#endif

	geometry = m_tasks[volumeIndex][meshIndex].m_volume;

	//Release buffers used to hold shadow volume geometry
	if (geometry)
	{	if (m_tasks[volumeIndex][meshIndex].m_vertexSlot)
		{	TheW3DBufferManager->releaseSlot(m_tasks[volumeIndex][meshIndex].m_vertexSlot);
			m_tasks[volumeIndex][meshIndex].m_vertexSlot=nullptr;
		}
		if (m_tasks[volumeIndex][meshIndex].m_indexSlot)
		{	TheW3DBufferManager->releaseSlot(m_tasks[volumeIndex][meshIndex].m_indexSlot);
			m_tasks[volumeIndex][meshIndex].m_indexSlot=nullptr;
		}
		geometry->Release();
	}

}

// allocateSilhouette =========================================================
// Allocate space for new silhouette storage, the number of vertices passed
// in is the total vertices in the model, a silhouette must be able to
// accommodate that as a series of disjoint edge pairs, otherwise known
// as numVertices * 2
// ============================================================================
Bool W3DVolumetricShadow::allocateSilhouette(Int meshIndex, Int numVertices )
{
	Int numEntries = numVertices * 5;	///@todo: HACK, HACK... Should be 2!

	// sanity
	assert( m_silhouetteIndex[meshIndex] == nullptr &&
					m_numSilhouetteIndices[meshIndex] == 0 &&
					numEntries > 0 );

	// allocate memory
	m_silhouetteIndex[meshIndex] = NEW short[ numEntries ];
	if( m_silhouetteIndex[meshIndex] == nullptr )
	{

//		DBGPRINTF(( "Unable to allocate silhouette storage '%d'\n", numEntries ));
		assert( 0 );
		return FALSE;

	}

	// set our list to empty just to be clean
	m_numSilhouetteIndices[meshIndex] = 0;

	// save the size of our silhouette list
	m_maxSilhouetteEntries[meshIndex] = numEntries;

	return TRUE;  // success

}

// deleteSilhouette ===========================================================
// Delete all silhouette data and memory allocated
// ============================================================================
void W3DVolumetricShadow::deleteSilhouette( Int meshIndex )
{

	delete [] m_silhouetteIndex[meshIndex];
	m_silhouetteIndex[meshIndex] = nullptr;
	m_numSilhouetteIndices[meshIndex] = 0;

}

// resetSilhouette ============================================================
// Resets the silhouette to empty, it does NOT free any of the memory
// allocated for silhouette data
// ============================================================================
void W3DVolumetricShadow::resetSilhouette( Int meshIndex )
{

	m_numSilhouetteIndices[meshIndex] = 0;

}

// renderStencilShadows =======================================================
// The stencil buffer now has our shadow information in it, take that
// info and draw a big transparent rectangle over the screen for the final
// shadow pass wherever there is data in the stencil buffer
// ============================================================================
void W3DVolumetricShadowManager::renderStencilShadows()
{
	if (!rts::render::IsGameRendererInitialized() ||
		!rts::render::IsGameRenderTargetOperational() ||
		!rts::render::GameRendererSupportsStencil())
		return;	//need a live renderer with a stencil attachment.

	struct _TRANSLITVERTEX {
	    Vector4 p;
		DWORD color;   // diffuse color
	} v[4];

	Int xpos, ypos, width, height;

	TheTacticalView->getOrigin(&xpos,&ypos);
	width=TheTacticalView->getWidth();
	height=TheTacticalView->getHeight();

    v[0].p = Vector4( xpos+width, ypos+height, 0.0f, 1.0f );
    v[1].p = Vector4( xpos+width, 0, 0.0f, 1.0f );
    v[2].p = Vector4(  xpos, ypos+height, 0.0f, 1.0f );
    v[3].p = Vector4(  xpos,  0, 0.0f, 1.0f );
    v[0].color = TheW3DShadowManager->getShadowColor();
    v[1].color = TheW3DShadowManager->getShadowColor();
    v[2].color = TheW3DShadowManager->getShadowColor();
    v[3].color = TheW3DShadowManager->getShadowColor();

	//draw polygons like this is very inefficient but for only 2 triangles, it's
	//not worth bothering with index/vertex buffers.
	rts::render::SetGameVertexShader(
		rts::render::GAME_VERTEX_XYZRHW | rts::render::GAME_VERTEX_DIFFUSE);

	// Use alpha blending to draw the transparent shadow.
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_ALPHA_BLEND_ENABLE, 1);
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_SOURCE_BLEND,
		rts::render::RENDER_BLEND_DESTINATION_COLOR);
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_DESTINATION_BLEND,
		rts::render::RENDER_BLEND_ZERO);


	// Set depth/stencil states.
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_DEPTH_ENABLE, 1);
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_DEPTH_FUNCTION,
		rts::render::RENDER_COMPARE_ALWAYS);

	// Only write where stencil val >= 1 (count indicates # of shadows that
	// overlap that pixel).
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_ENABLE, 1);
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_FUNCTION,
		rts::render::RENDER_COMPARE_LESS_EQUAL);
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_PASS_OPERATION,
		rts::render::RENDER_STENCIL_KEEP);
	// Upper stencil bits belong to player-color occlusion; only the lower
	// bits participate in this final shadow pass.
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_READ_MASK,
		~TheW3DShadowManager->getStencilShadowMask());
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE, 0x1);
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_SHADE_MODE,
		rts::render::IsNativeGameRendererActive() ?
			rts::render::GAME_RENDER_SHADE_GOURAUD :
			rts::render::GAME_RENDER_SHADE_FLAT);

	(void)rts::render::DrawGamePrimitiveUP(
		rts::render::GAME_PRIMITIVE_TRIANGLE_STRIP, 2, v,
		sizeof(_TRANSLITVERTEX),
		rts::render::GAME_VERTEX_XYZRHW | rts::render::GAME_VERTEX_DIFFUSE);

	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_SHADE_MODE,
		rts::render::GAME_RENDER_SHADE_GOURAUD);
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_ALPHA_BLEND_ENABLE, 0);
	// turn off the stencil buffer
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_ENABLE, 0);
	rts::render::ApplyGameRenderStateChanges();

}

static void ClearStaticShadowTasks()
{
	if (!TheW3DBufferManager) return;
	for (W3DBufferManager::W3DVertexBuffer *vb = TheW3DBufferManager->getNextVertexBuffer(
		nullptr, W3DBufferManager::VBM_FVF_XYZ); vb;
		vb = TheW3DBufferManager->getNextVertexBuffer(vb, W3DBufferManager::VBM_FVF_XYZ))
		vb->m_renderTaskList = nullptr;
}

void W3DVolumetricShadowManager::renderShadows( Bool forceStencilFill )
{
	rts::frame_timing::Scope shadowTiming(rts::frame_timing::RendererVolumeShadows);
#if defined(_WIN64)
	rts::producer_cpu::ShadowScope shadowCpu(shadowCounts);
#endif
	W3DVolumetricShadow *shadow;
	Int numRenderedShadows = 0;

 	AABoxClass bbox;

 	//Get a bounding box around our visible universe.  Bounded by terrain and the sky
 	//so much tighter fitting volume than what's actually visible.  This will cull
 	//particles falling under the ground.

 	TheTerrainRenderObject->getMaximumVisibleBox(*shadowCameraFrustum, &bbox, TRUE);

 	bcX = bbox.Center.X;
 	bcY = bbox.Center.Y;
 	bcZ = bbox.Center.Z;
 	beX = bbox.Extent.X;
 	beY = bbox.Extent.Y;
 	beZ = bbox.Extent.Z;

	if (m_shadowList && TheGlobalData->m_useShadowVolumes)
	{

		if (!rts::render::IsGameRendererInitialized() ||
			!rts::render::IsGameRenderTargetOperational() ||
			!rts::render::GameRendererSupportsStencil() ||
			!ShadowStreamPagePoolReady())
			return;	//need a live renderer with a stencil attachment.

		//Some drivers require a fresh dynamic VB each frame, so force a
		//discard by overflowing the dynamic-stream counters.
		// A nested render also supersedes any outstanding task cursors.
		if (m_activeTaskEpoch) retireActiveTasks();
		BeginShadowUploadReuseRender();
		const rts::ShadowTaskTraversal walk(shadowUploadRenderEpoch, m_activeTaskEpoch);
		// A failed DEFAULT buffer mutation cannot recover through another
		// PRESERVE lock. Every sibling slot shares the same native authority.
		// Recover only the static pool, before adding any tasks to this walk.
		if (TheW3DBufferManager && !TheW3DBufferManager->HasValidResources())
		{
			retireStaticSlots();
			TheW3DBufferManager->ReleaseResources();
			if (!walk.IsCurrent() || !TheW3DBufferManager->ReAcquireResources() || !walk.IsCurrent())
				return;
		}
#if defined(_WIN64)
		if (shadowCounts) shadowCounts->values[ShadowCounts::Epoch] = shadowUploadRenderEpoch;
		rts::render::ShadowStreamReuseDiagnosticsFrame shadowReuseCapture(shadowReuseStats,
			shadowUploadRenderEpoch, SHADOW_VERTEX_SIZE, SHADOW_INDEX_SIZE, shadowReuseEnabled);
#endif

		//Set the neutral renderer to the shadow-volume baseline.
		VertexMaterialClass *vmat=VertexMaterialClass::Get_Preset(VertexMaterialClass::PRELIT_DIFFUSE);
		rts::render::SetGameMaterial(vmat);
		REF_PTR_RELEASE(vmat);
		rts::render::SetGameShader(ShaderClass::_PresetOpaqueShader);
		rts::render::SetGameTexture(0, nullptr);
		rts::render::SetGameTexture(1, nullptr);
		rts::render::ApplyGameRenderStateChanges();

		// Turn off depth writes and fixed-function alpha/fog tests.
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_DEPTH_FUNCTION,
			rts::render::RENDER_COMPARE_LESS_EQUAL);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_DEPTH_ENABLE, 1);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_DEPTH_WRITE, 0);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_ALPHA_TEST_ENABLE, 0);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_FOG_ENABLE, 0);
		// Set the texture stages to the untextured, vertex-color path.
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_SHADE_MODE,
			rts::render::IsNativeGameRendererActive() ?
				rts::render::GAME_RENDER_SHADE_GOURAUD :
				rts::render::GAME_RENDER_SHADE_FLAT);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_LIGHTING, 0);
		rts::render::SetGameTextureStageState(0,
			rts::render::GAME_TEXTURE_STAGE_COLOR_ARGUMENT1,
			rts::render::GAME_TEXTURE_ARGUMENT_TEXTURE);
		rts::render::SetGameTextureStageState(0,
			rts::render::GAME_TEXTURE_STAGE_COLOR_ARGUMENT2,
			rts::render::GAME_TEXTURE_ARGUMENT_DIFFUSE);
		rts::render::SetGameTextureStageState(0,
			rts::render::GAME_TEXTURE_STAGE_COLOR_OPERATION,
			rts::render::RENDER_TEXTURE_OP_SELECT_ARGUMENT_2);
		rts::render::SetGameTextureStageState(0,
			rts::render::GAME_TEXTURE_STAGE_ALPHA_OPERATION,
			rts::render::RENDER_TEXTURE_OP_DISABLE);
		rts::render::SetGameTextureStageState(0,
			rts::render::GAME_TEXTURE_STAGE_COORDINATE_INDEX, 0);
		rts::render::SetGameTextureStageState(1,
			rts::render::GAME_TEXTURE_STAGE_COLOR_OPERATION,
			rts::render::RENDER_TEXTURE_OP_DISABLE);
		rts::render::SetGameTextureStageState(1,
			rts::render::GAME_TEXTURE_STAGE_ALPHA_OPERATION,
			rts::render::RENDER_TEXTURE_OP_DISABLE);
		rts::render::SetGameTextureStageState(1,
			rts::render::GAME_TEXTURE_STAGE_COORDINATE_INDEX, 1);
		rts::render::SetGameTexture(0, nullptr);
		rts::render::SetGameTexture(1, nullptr);

		// The neutral state contract handles color-write suppression explicitly.

		#ifdef SV_DEBUG
			rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_ALPHA_BLEND_ENABLE, 1);
			rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_STENCIL_ENABLE, 0);
			rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_SOURCE_BLEND,
				rts::render::RENDER_BLEND_ONE);
			rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_DESTINATION_BLEND,
				rts::render::RENDER_BLEND_ZERO);
			rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_DEPTH_FUNCTION,
				rts::render::RENDER_COMPARE_LESS_EQUAL);
		#else
			// Suppress color writes during the stencil-volume passes.
			rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_COLOR_WRITE_MASK, 0);
			rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_STENCIL_ENABLE, 1);
		#endif
		// Any pixels with stencil already set to 128 contain a potential occluder.
		if (TheW3DShadowManager->getStencilShadowMask() == 0x80808080)
			rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_STENCIL_FUNCTION,
				rts::render::RENDER_COMPARE_NOT_EQUAL);
		else
			rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_STENCIL_FUNCTION,
				rts::render::RENDER_COMPARE_GREATER_EQUAL);
		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE, 0x80808080);
		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_STENCIL_READ_MASK,
				TheW3DShadowManager->getStencilShadowMask());
		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_STENCIL_WRITE_MASK, 0xffffffff);
		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_STENCIL_DEPTH_FAIL_OPERATION,
				rts::render::RENDER_STENCIL_KEEP);
		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_STENCIL_FAIL_OPERATION,
				rts::render::RENDER_STENCIL_KEEP);
		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_STENCIL_PASS_OPERATION,
				rts::render::RENDER_STENCIL_INCREMENT);

		rts::render::SetGameVertexShader(SHADOW_DYNAMIC_VOLUME_FVF);

		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_CULL_MODE,
				rts::render::GAME_RENDER_CULL_CLOCKWISE);


		if (!walk.IsCurrent()) return;
		lastActiveVertexBuffer=nullptr;	//reset

		// The first dynamic pass interleaves caster updates and submission.
		rts::producer_cpu::Scope firstPassCpu(rts::producer_cpu::ShadowDynamicFirst);
		m_dynamicShadowVolumesToRender=nullptr;	//clear list of pending dynamic shadows
		W3DVolumetricShadowRenderTask *shadowDynamicTasksStart,*shadowDynamicTask;
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
		ShadowVolumeUploadBatch dynamicBatch;
#if defined(_M_X64) || defined(__x86_64__)
		const auto &settings = dynamicBatch.settings;
#endif
		const unsigned int uploadLimit = shadowWideUploads && shadowDrawBatchingEnabled ?
			ShadowVolumeUploadBatch::MaximumTasks : ShadowVolumeUploadBatch::OriginalTasks;
		unsigned int fullBatchTasks = 0;
		ShadowVolumeUploadBatch *batch=shadowUploadBatchingEnabled &&
			rts::render::IsNativeGameRendererActive() ? &dynamicBatch : 0;
		const bool usePlan = batch && shadowPreparedVolumes && shadowDrawBatchingEnabled;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		if (usePlan && settings.casters.groups && settings.casters.casterStream && batch->immutable)
			batch->groupLimit = uploadLimit;
		if (settings.seal && shadowCounts && batch && batch->groupLimit)
			sealCapture.Start(batch->renderEpoch, shadowCounts->frame);
		preparedShadowVolumes.Begin(usePlan, settings.visit);
#else
		preparedShadowVolumes.Begin(usePlan);
#endif
		const auto flushFull = [&]()
		{
			if (batch && batch->count == uploadLimit)
			{
				{
					rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererVolumeSubmit);
					if (!walk.FlushFirst(*batch)) return;
				}
				// Offer one prefix of a dense stencil pass while the producer
				// records the remaining volumes. Never wait for a free packet.
				fullBatchTasks += uploadLimit;
				if (fullBatchTasks == ShadowVolumeUploadBatch::PublishTasks
#if defined(_M_X64) || defined(__x86_64__)
					// Give the owner the first four wide batches while the
					// producer updates later casters. Publication never waits.
					|| (settings.stream && batch->immutable && fullBatchTasks == 512U)
#endif
					)
					rts::render::PublishGamePendingDraws();
			}
		};
		const auto submitFirst = [&](const PreparedShadowVolume &draw)
		{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
			// Only the immediate, entirely clean first-pass prefix can use
			// this proof. Never carry it across an admission or into replay.
			if (!batch->cleanPrefix || !batch->Capture<true>(draw.task, draw.geometry,
				draw.mesh->Get_Transform_No_Validity_Check(), &draw))
			{
				batch->cleanPrefix = 0;
				batch->pack = nullptr;
				batch->DrawPrepared(draw, FALSE);
			}
			else --batch->cleanPrefix;
#else
			batch->DrawPrepared(draw, FALSE);
#endif
			flushFull();
			++numRenderedShadows;
			return batch->IsCurrent();
		};
#else
		ShadowVolumeUploadBatch *batch=0;
#endif

		// step through each of our shadows and render
		for( shadow = m_shadowList; shadow; shadow = shadow->m_next )
		{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
			// Warm compact task rows two casters ahead. On the next step
			// follow only live, caster-owned slots. A callback can replace
			// geometry or retire the walk, so never carry a cursor across it.
			if ((settings.casterRuns || settings.prep) && batch && shadow->m_next)
			{
				auto *next = shadow->m_next;
				if (settings.prep)
				{
					auto *farther = next->m_next;
					if (farther)
					{
						static_assert(ShadowWarmSlots <= MAX_SHADOW_CASTER_MESHES, "Shadow hint bounds");
						_mm_prefetch(reinterpret_cast<const char *>(farther), _MM_HINT_T0);
						_mm_prefetch(reinterpret_cast<const char *>(&farther->m_next), _MM_HINT_T0);
						_mm_prefetch(reinterpret_cast<const char *>(&farther->m_robj), _MM_HINT_T0);
						for (int k = 0; k < ShadowWarmSlots; ++k)
							_mm_prefetch(reinterpret_cast<const char *>(&farther->m_tasks[0][k]), _MM_HINT_T0);
						_mm_prefetch(reinterpret_cast<const char *>(&farther->m_tasks[0][ShadowWarmSlots - 1].m_streamVisit), _MM_HINT_T0);
					}
					if (next->m_isEnabled && !next->m_isInvisibleEnabled && next->m_geometry)
					{
						_mm_prefetch(reinterpret_cast<const char *>(next->m_robj), _MM_HINT_T0);
						const bool stream = settings.casters.volumeStream && batch->immutable;
						const auto *pack = settings.packStorage ? next->m_shadowPack : nullptr;
						// The optional manifest pointer follows all sixteen rows,
						// beyond the prefix warmed for this caster.
						if (pack && settings.packRows) _mm_prefetch(reinterpret_cast<const char *>(&pack->manifest), _MM_HINT_T0);
						if (pack && settings.absent && !next->m_tasks[0][0].m_volume && pack->absent)
						{
							// Common inputs, camera and the first eight box keys.
							static_assert(sizeof(*pack->absent) >= 320, "Caster input hint bounds");
							const auto *range = reinterpret_cast<const char *>(pack->absent);
							for (int offset = 0; offset < 320; offset += 64)
								_mm_prefetch(range + offset, _MM_HINT_T0);
						}
						if (pack && settings.casters.outside && !next->m_tasks[0][0].m_volume)
						{
							// The region follows the manifest pointer and can straddle
							// the next line. Warm only the caster-owned bytes.
							const auto *cell = reinterpret_cast<const char *>(&pack->outside);
							_mm_prefetch(cell + sizeof(pack->outside) - 1, _MM_HINT_T0);
						}
						const auto warm = [&](int k, const W3DVolumetricShadowRenderTask &task)
						{
							static_assert(ShadowWarmSlots <= rts::ShadowPackStream::Capacity, "Packed hint bounds");
							if (pack && settings.packRows && (!settings.gather || (stream && task.m_streamVisit)))
								_mm_prefetch(reinterpret_cast<const char *>(&pack->rows[k]), _MM_HINT_T0);
							else _mm_prefetch(reinterpret_cast<const char *>(&next->m_objectXformHistory[0][k]), _MM_HINT_T0);
							const char *address = stream ? rts::ImmutableShadowSnapshot::VisitAddress(task.m_streamVisit) : nullptr;
							if (address) _mm_prefetch(address, _MM_HINT_T0);
							else task.m_volume->WarmForUpdate();
						};
						if (settings.gather)
							rts::WarmShadowCasterInputs<ShadowWarmSlots>(next->m_tasks[0],
								next->m_geometry->getMeshCount(), warm,
								[](const W3DVolumetricShadowRenderTask &task) { casterSpheres.Warm(&task); });
						else
							rts::WarmShadowCasterSlots<ShadowWarmSlots>(next->m_tasks[0], warm);
					}
				}
				else
				{
					_mm_prefetch(reinterpret_cast<const char *>(next), _MM_HINT_T0);
					_mm_prefetch(reinterpret_cast<const char *>(&next->m_robj), _MM_HINT_T0);
					_mm_prefetch(reinterpret_cast<const char *>(&next->m_tasks[0][0]), _MM_HINT_T0);
					_mm_prefetch(reinterpret_cast<const char *>(&next->m_tasks[0][0].m_streamVisit), _MM_HINT_T0);
				}
			}
#endif
#if defined(_WIN64)
			if (shadowCounts) ++shadowCounts->values[ShadowCounts::Casters];
#endif
			if (shadow->m_isEnabled && !shadow->m_isInvisibleEnabled)
			{
#if defined(_WIN64)
				if (shadowCounts) ++shadowCounts->values[ShadowCounts::EnabledCasters];
#endif
				//Record last added task
				shadowDynamicTasksStart=m_dynamicShadowVolumesToRender;
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
				const unsigned int first = preparedShadowVolumes.Size();
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
				dynamicBatch.cleanPrefix = 0;
				dynamicBatch.grouped = 0;
				dynamicBatch.pack = nullptr;
				// Warm the caster-owned proof before terrain and root work.
				// Never follow a saved mesh, or keep this borrow across Update.
				if (settings.prep && settings.packRows && batch && batch->groupLimit && shadow->m_shadowPack)
				{
					if (const auto *map = shadow->m_shadowPack->manifest)
					{
						_mm_prefetch(reinterpret_cast<const char *>(&map->epoch), _MM_HINT_T0);
						_mm_prefetch(reinterpret_cast<const char *>(&map->bindings[0]), _MM_HINT_T0);
					}
				}
#endif
#endif
				shadow->Update(batch);
				if (!walk.IsCurrent()) return;
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
				if (batch)
				{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
					if (batch->grouped)
					{
						// The group could only fill the batch on its last
						// draw. Keep the same flush and publication boundary.
						numRenderedShadows += static_cast<Int>(batch->grouped);
						flushFull();
						if (!walk.IsCurrent()) return;
						continue;
					}
#endif
					const rts::ShadowPassWalk::Result result = walk.Visit(preparedShadowVolumes, first, submitFirst);
					if (result == rts::ShadowPassWalk::Retired) return;
					if (result == rts::ShadowPassWalk::Visited) continue;
				}
#endif
				shadowDynamicTask=m_dynamicShadowVolumesToRender;
				while (shadowDynamicTask != shadowDynamicTasksStart)
				{
					shadow->RenderVolume(shadowDynamicTask,FALSE,batch);
					if (!walk.IsCurrent()) return;
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
					flushFull();
					if (!walk.IsCurrent()) return;
#endif
					//move to next dynamic task
					shadowDynamicTask=(W3DVolumetricShadowRenderTask *)shadowDynamicTask->m_nextTask;
					numRenderedShadows++;
				}
			}
		}

#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
		if (batch && batch->count != 0)
		{
			rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererVolumeSubmit);
			if (!walk.FlushFirst(*batch)) return;
		}
#endif

#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		if (settings.seal && shadowCounts && batch && batch->groupLimit)
		{
			sealCapture.row->dynamic += shadowCounts->values[ShadowCounts::VisibleDynamic];
			sealCapture.returning = true;
		}
#endif
		firstPassCpu.finish();
		rts::producer_cpu::Scope staticCpu(rts::producer_cpu::ShadowStatic);
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG) && (defined(_M_X64) || defined(__x86_64__))
		bool streamStatic = settings.stream && batch && batch->immutable;
#endif
		// Set vertex format to that used by static shadow volumes
		rts::render::SetGameVertexShader(SHADOW_STATIC_VOLUME_FVF);
		if (!walk.IsCurrent()) return;

		//Empty queue of static shadow volumes to render.
		W3DBufferManager::W3DVertexBuffer *nextVb;
		W3DVolumetricShadowRenderTask *nextTask;
		for (nextVb=TheW3DBufferManager->getNextVertexBuffer(nullptr,W3DBufferManager::VBM_FVF_XYZ);nextVb != nullptr; nextVb=TheW3DBufferManager->getNextVertexBuffer(nextVb,W3DBufferManager::VBM_FVF_XYZ))
		{
			nextTask=(W3DVolumetricShadowRenderTask *)nextVb->m_renderTaskList;
			while (nextTask)
			{
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG) && (defined(_M_X64) || defined(__x86_64__))
				if (batch && shadowStaticBatchingEnabled && batch->IsCurrent())
				{
					const unsigned int drawn = W3DVolumetricShadow::TryRenderStaticRun(nextVb, nextTask, streamStatic);
					if (!walk.IsCurrent()) return;
					if (drawn)
					{
						numRenderedShadows += drawn;
						continue;
					}
				}
#endif
				nextTask->m_parentShadow->RenderVolume(nextTask,FALSE);
				if (!walk.IsCurrent()) return;
				nextTask=(W3DVolumetricShadowRenderTask *)nextTask->m_nextTask;
				numRenderedShadows++;
			}
		}

		// Owner-thread geometry updates are complete until both global passes finish.
#if defined(_WIN64)
		shadowSecondPassFrozen=true;
#endif
		// change the stencil op to decrement
		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_STENCIL_PASS_OPERATION,
				rts::render::RENDER_STENCIL_DECREMENT_SATURATE);
		if (!walk.IsCurrent()) return;

		//
		// invert normals of shadow volumes so we can decrement in the
		// stencil buffer and render
		//

		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_CULL_MODE,
				rts::render::GAME_RENDER_CULL_COUNTER_CLOCKWISE);
		if (!walk.IsCurrent()) return;

		for (nextVb=TheW3DBufferManager->getNextVertexBuffer(nullptr,W3DBufferManager::VBM_FVF_XYZ);nextVb != nullptr; nextVb=TheW3DBufferManager->getNextVertexBuffer(nextVb,W3DBufferManager::VBM_FVF_XYZ))
		{
			nextTask=(W3DVolumetricShadowRenderTask *)nextVb->m_renderTaskList;
			while (nextTask)
			{
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG) && (defined(_M_X64) || defined(__x86_64__))
				if (batch && shadowStaticBatchingEnabled)
				{
					const unsigned int drawn = W3DVolumetricShadow::TryRenderStaticRun(nextVb, nextTask, streamStatic);
					if (!walk.IsCurrent()) return;
					if (drawn) continue;
				}
#endif
				nextTask->m_parentShadow->RenderVolume(nextTask,TRUE);
				if (!walk.IsCurrent()) return;
				nextTask=(W3DVolumetricShadowRenderTask *)nextTask->m_nextTask;
			}
		}

		staticCpu.finish();
		rts::producer_cpu::Scope secondPassCpu(rts::producer_cpu::ShadowDynamicSecond);
		rts::render::SetGameVertexShader(SHADOW_DYNAMIC_VOLUME_FVF);
		if (!walk.IsCurrent()) return;
		// Only proven first-pass ranges are eligible for deferred draws.
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
		if (!shadowDrawBatchingEnabled) batch = 0;
#if defined(_M_X64) || defined(__x86_64__)
		unsigned int remaining = preparedShadowVolumes.Size();
		const bool streamSecond = settings.stream && shadowPreparedSecond && batch && batch->immutable;
		rts::ShadowStreamReplay<PreparedShadowVolume> replay(streamSecond, settings.lanes ? &secondLanes : nullptr);
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		const bool replayWorlds = streamSecond && settings.casterRuns && settings.casterState && settings.casters.replay;
		const bool replaySlices = streamSecond && settings.slice && !settings.sliceVerify;
		const bool profileSlices = settings.slice && settings.casterLaneCounters && shadowCounts;
		const bool returnRanges = replayWorlds && settings.casters.returnRanges;
		const bool profileReplay = replayWorlds && settings.casterLaneCounters && shadowCounts;
		const bool liveReverse = streamSecond && settings.casterRuns && settings.casterState && settings.casters.reverse;
		const bool profileReverse = liveReverse && settings.casterLaneCounters && shadowCounts;
		using CasterReplay = rts::ShadowCasterReplay<rts::ImmutableShadowSnapshot>;
		CasterReplay casterReplay;
		const auto resolveReplay = [&](const W3DVolumetricShadow &owner) -> const rts::ShadowPackStream * {
			if (profileReplay) ++casterEpochStats.replayRanges;
			const auto *pack = owner.m_shadowPack;
			auto *source = owner.m_geometry;
			auto *root = owner.m_robj;
			const auto generation = [root]() {
				return rts::animation::IsPlainMesh<HLodClass>(*root) ?
					static_cast<HLodClass *>(root)->Shadow_Caster_Generation() : 0ull;
			};
			if (!pack || !source || !root ||
				!pack->Replayable(batch->renderEpoch, root, source, source->getMeshCount(), generation))
				return nullptr;
			if (profileReplay) ++casterEpochStats.replayCurrent;
			return pack;
		};
		const auto replayModel = [](const W3DVolumetricShadow &owner, unsigned int k,
			const W3DVolumetricShadowRenderTask *task) {
			static_assert(rts::ShadowPackStream::Capacity <= MAX_SHADOW_CASTER_MESHES, "Replay slot bounds");
			return &owner.m_tasks[0][k] == task ? owner.m_geometry->casterModel(k, true) : -1;
		};
		const auto captureSlice = [&](auto &run, const PreparedShadowVolume &last,
			unsigned int ordinal, unsigned int available) -> unsigned int {
			if (!batch->IsCurrent() || !last.task || !last.replayCandidate || !last.geometry) return 0;
			auto *owner = last.task->m_parentShadow;
			const auto *pack = owner ? resolveReplay(*owner) : nullptr;
			if (!pack || !pack->manifest->slice.Current(batch->renderEpoch, pack->manifest->generation))
				return 0;
			// Resolve again after every admission, even when the palette
			// split this caster. No retained child or block is dereferenced.
			return pack->manifest->slice.Capture<rts::ImmutableShadowSnapshot>(run, last,
				available, ordinal, batch->renderEpoch, owner->m_tasks[0], pack->rows);
		};
#endif
		const auto captureSecond = [&](const PreparedShadowVolume &draw, rts::ShadowStreamRun &run)
		{
			if (run.count == rts::render::ImmutableShadowGeometry::MaxDraws || !shadowSecondPassFrozen) return false;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
			if (replaySlices && draw.replayCandidate && !draw.mesh)
			{
				// Visit retries the first untouched entry after a flush.
				// remaining was decremented by submitSecond before either try.
				if (!captureSlice(run, draw, remaining, 1)) return false;
				++secondLanes.proven;
				if (profileSlices) ++sliceStats.returnDraws;
				return true;
			}
			if (replayWorlds && !returnRanges)
			{
				if (!batch->IsCurrent()) return false;
				if (profileReplay) ++casterEpochStats.replayLookups;
				// An exact root token proves the current LOD-0 binding and
				// world. The independently revocable task still owns the shape.
				const auto result = casterReplay.Capture(run, batch->renderEpoch, draw, resolveReplay, replayModel);
				if (result == CasterReplay::Appended || result == CasterReplay::Full)
				{
					++secondLanes.proven;
					if (profileReplay && result == CasterReplay::Appended) ++casterEpochStats.replayDraws;
					return result == CasterReplay::Appended;
				}
				if (profileReplay && result == CasterReplay::Revoked) ++casterEpochStats.replayRevoked;
			}
#endif
			if (!rts::ShadowPassWalk::PreparedBound(*batch, draw, ShadowVolumeUploadBatch::Binding{draw})) return false;
			const rts::render::ImmutableShadowGeometry *block = nullptr;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
			// Only an admitted first pass reaches replay. Its slot proves
			// the block counts too, until a task or shape change revokes it.
			if (settings.lanes && draw.visit)
			{
				block = rts::ImmutableShadowSnapshot::ReadTaskVisit(
					draw.visit, draw.task, draw.revision, shadowUploadRenderEpoch);
				if (block) ++secondLanes.proven;
			}
#endif
			if (!block)
			{
				if (draw.task->m_geometryRevision != draw.revision || draw.task->m_lightIndex)
					return false;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
				if (settings.visit && draw.visit)
					block = rts::ImmutableShadowSnapshot::ReadVisit(draw.visit, &draw.geometry->snapshot);
#endif
			}
			if (!block && !(draw.geometry->GetFlags() & W3DVolumetricShadow::SHADOW_DYNAMIC))
				return false;
			auto *parent = draw.mesh->Get_Container();
			if (parent && (parent->Get_Container() || parent->Are_Sub_Object_Transforms_Dirty()))
				return false;
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
			if (profileSlices && settings.sliceVerify && draw.replayCandidate && block)
			{
				ShadowSliceComparison comparison{block, draw.mesh->Get_Transform_No_Validity_Check()};
				if (captureSlice(comparison, draw, remaining, 1))
				{
					++sliceStats.secondChecks;
					if (!comparison.same) ++sliceStats.badSecond;
				}
				else ++sliceStats.misses;
			}
#endif
			if (block)
			{
				const bool appended = run.Append(block, draw.mesh->Get_Transform_No_Validity_Check());
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
				if (appended && settings.seal && shadowCounts && draw.visit &&
					sealCapture.Published(batch->renderEpoch, draw.visit))
				{
					// As in the ordinary replay, reacquire the live owner on
					// every retry. No tag survives a declined palette.
					const auto *owner = draw.task->m_parentShadow;
					const auto *pack = owner ? resolveReplay(*owner) : nullptr;
					const unsigned k = draw.task->m_meshIndex;
					if (pack && k < static_cast<unsigned>(pack->manifest->count) &&
						&owner->m_tasks[0][k] == draw.task && owner->m_isEnabled && !owner->m_isInvisibleEnabled &&
						owner->m_robj->RenderObjClass::Is_Really_Visible() && !draw.task->m_lightIndex &&
						!draw.task->m_vertexSlot && !draw.task->m_indexSlot &&
						draw.task->m_streamVisit == draw.visit && pack->manifest->Visible(k) &&
						pack->manifest->SameBinding(k, owner->m_geometry->casterModel(k, true),
							draw.mesh, draw.geometry, nullptr, draw.revision) &&
						pack->manifest->SameRow(pack->rows[k], draw.revision, draw.visit) &&
						!std::memcmp(pack->manifest->light, &draw.task->m_lightHistory, sizeof(pack->manifest->light)) &&
						rts::ImmutableShadowSnapshot::ReadVisit(draw.visit, &draw.geometry->snapshot) == block)
						sealCapture.reverseVisits[run.count - 1] = draw.visit;
				}
#endif
				return appended;
			}
			const int nv = draw.geometry->GetNumActiveVertex();
			const int np = draw.geometry->GetNumActivePolygon();
			if (!nv || !np) return true; // Same empty case as ShadowVolumeUploadBatch::Add.
			if (nv < 0 || np < 0 || nv > SHADOW_VERTEX_SIZE || np > SHADOW_INDEX_SIZE / 3 ||
				nv > draw.geometry->GetNumVertex() || np > draw.geometry->GetNumPolygon())
				return false;
			return run.Append(draw.geometry->snapshot.Peek(nv, np * 3),
				draw.mesh->Get_Transform_No_Validity_Check());
		};
		const auto warmSecond = [&](const PreparedShadowVolume &draw, unsigned int left)
		{
			// VisitReverse passes references to consecutive entries in the
			// fixed plan, high index first. Hint only, no speculative reads
			// of geometry contents, transforms, or hierarchy callbacks.
			constexpr unsigned int distance = 12;
			if (left > distance)
			{
				static_assert(sizeof(RenderObjClass) > 64 && sizeof(Geometry) > 96,
					"Shadow prefetch hints stay inside the objects");
				const PreparedShadowVolume &next = *(&draw - distance);
				const char *task = reinterpret_cast<const char *>(next.task);
				// Earlier callbacks can detach this mesh. Keep the prefetch
				// as an integer address hint until capture proves its slot.
				auto mesh = reinterpret_cast<uintptr_t>(next.mesh);
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
				if (replayWorlds && next.replayCandidate) mesh = 0;
				if ((settings.prep || settings.captureVisits) && streamSecond)
				{
					// Every replay now rechecks the live owner, even when
					// a stream visit already proves the sealed geometry.
					_mm_prefetch(reinterpret_cast<const char *>(&next.task->m_geometryRevision), _MM_HINT_T0);
					_mm_prefetch(reinterpret_cast<const char *>(&next.task->m_parentShadow), _MM_HINT_T0);
				}
				else
#endif
				{
					_mm_prefetch(task, _MM_HINT_T0);
					_mm_prefetch(task + sizeof(*next.task) - 1, _MM_HINT_T0);
				}
				if (mesh)
				{
					_mm_prefetch(reinterpret_cast<const char *>(mesh + 64), _MM_HINT_T0);
					_mm_prefetch(reinterpret_cast<const char *>(mesh + sizeof(RenderObjClass) - 32), _MM_HINT_T0);
				}
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
				if (settings.captureVisits && streamSecond && next.visit)
				{
					if (const char *address = rts::ImmutableShadowSnapshot::VisitHint(next.visit))
						_mm_prefetch(address, _MM_HINT_T0);
				}
				else
#endif
				// Geometry can be replaced before its turn. Hint the address
				// only, leaving all dereferences behind the revision check.
				if (next.geometry)
					_mm_prefetch(reinterpret_cast<const char *>(
						reinterpret_cast<uintptr_t>(next.geometry) + 96U), _MM_HINT_T0);
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
				// The outer hint warms geometry. Half a window later, check
				// the active slot before reading the live snapshot address.
				if (!settings.captureVisits && (settings.casterRuns || settings.prep) && streamSecond && shadowSecondPassFrozen)
				{
					const auto &nearDraw = *(&draw - distance / 2);
					if (rts::ShadowPassWalk::PreparedBound(*batch, nearDraw, ShadowVolumeUploadBatch::Binding{nearDraw}))
					{
						if (const char *address = nearDraw.geometry->snapshot.PrefetchAddress())
							_mm_prefetch(address, _MM_HINT_T0);
					}
				}
#endif
			}
		};
#endif
		const auto submitSecond = [&](const PreparedShadowVolume &draw)
		{
#if defined(_M_X64) || defined(__x86_64__)
			if (shadowPreparedSecond) warmSecond(draw, remaining--);
			if (streamSecond) return replay.Visit(draw, *batch, captureSecond);
#endif
			batch->DrawPrepared(draw, TRUE);
			return batch->IsCurrent();
		};
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		const auto captureRange = [&](rts::ShadowStreamRun &run, const PreparedShadowVolume &last, unsigned int left) {
			if (replaySlices)
			{
				const unsigned count = captureSlice(run, last, left - 1, left);
				if (profileSlices)
				{
					if (count) ++sliceStats.returns;
					else ++sliceStats.misses;
					sliceStats.returnDraws += count;
				}
				return;
			}
			if (liveReverse)
			{
				if (profileReverse) ++casterLaneStats.reverseAttempts;
				if (!last.visit || !last.task || !last.mesh || !last.geometry ||
					last.task->m_geometryRevision != last.revision) return;
				auto *owner = last.task->m_parentShadow;
				if (!owner || !owner->m_robj || !rts::animation::IsPlainMesh<HLodClass>(*owner->m_robj)) return;
				rts::CaptureLiveShadowReverse<rts::ImmutableShadowSnapshot>(run, batch->renderEpoch, last, left,
					static_cast<HLodClass *>(owner->m_robj), owner->m_geometry, owner->m_tasks[0], warmSecond);
				return;
			}
			CasterReplay::CaptureReverse(run, batch->renderEpoch, last, left, resolveReplay, replayModel);
		};
		const auto submitRange = [&](const PreparedShadowVolume &last, unsigned int left) -> unsigned int {
			if ((liveReverse || last.replayCandidate) && shadowSecondPassFrozen)
			{
				const unsigned int used = replay.CaptureReverse(last, left, *batch, captureRange);
				if (profileReverse && used)
				{
					// Captures are tentative until the existing palette admission.
					++casterLaneStats.reverseSpans;
					if (used > 1) ++casterLaneStats.reverseMulti;
					casterLaneStats.reverseCaptured += used;
				}
				if (profileReplay)
				{
					++casterEpochStats.returnAttempts;
					if (used) ++casterEpochStats.returnSpans;
					casterEpochStats.returnDraws += used;
				}
				if (used)
				{
					secondLanes.proven += used;
					return used;
				}
			}
			// Re-enter the ordinary cursor at the exact first untouched
			// entry. Its prefetch must stay within the remaining plan.
			remaining = left;
			return submitSecond(last) ? 1u : 0u;
		};
		const rts::ShadowPassWalk::Result result = (returnRanges || liveReverse || replaySlices) ?
			walk.VisitRanges(preparedShadowVolumes, submitRange) :
#else
		const rts::ShadowPassWalk::Result result =
#endif
			batch ? walk.Visit(preparedShadowVolumes, 0, submitSecond) : rts::ShadowPassWalk::UseTaskList;
		if (result == rts::ShadowPassWalk::Retired) return;
#if defined(_M_X64) || defined(__x86_64__)
		if (streamSecond && !replay.Flush(*batch)) return;
#endif
		if (result == rts::ShadowPassWalk::Visited) shadowDynamicTask = nullptr;
		else
#endif
			shadowDynamicTask = m_dynamicShadowVolumesToRender;
		while (shadowDynamicTask)
		{	//dynamic shadow columns don't need to wait in queue since they
			//all use the same vertex buffer.  Flush them ASAP.
			shadowDynamicTask->m_parentShadow->RenderVolume(shadowDynamicTask,TRUE,batch);
			if (!walk.IsCurrent()) return;
			shadowDynamicTask=(W3DVolumetricShadowRenderTask *)shadowDynamicTask->m_nextTask;
		}

#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
		if (batch && !walk.FlushSecond(*batch)) return;
#endif
		secondPassCpu.finish();
#if defined(_WIN64)
		shadowSecondPassFrozen=false;
#endif
		//Reset all render tasks for next frame.
		m_dynamicShadowVolumesToRender = nullptr;
		ClearStaticShadowTasks();
		walk.Finish();

		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_CULL_MODE,
				rts::render::GAME_RENDER_CULL_CLOCKWISE);


		// Re-enable the color target before drawing the final shadow quad.
		if (!walk.IsCurrent()) return;
		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_COLOR_WRITE_MASK,
				rts::render::GAME_COLOR_WRITE_RED |
				rts::render::GAME_COLOR_WRITE_GREEN |
				rts::render::GAME_COLOR_WRITE_BLUE |
				rts::render::GAME_COLOR_WRITE_ALPHA);

		//
		// render the big transparent square of shadows in the stencil buffer
		// to the screen
		//
///@todo: Put this check back in after water is fixed so it doesn't require shadow rendering to fix alpha.
//		if (numRenderedShadows)
		if (!walk.IsCurrent()) return;
		renderStencilShadows();
		if (!walk.IsCurrent()) return;

		// Return to the neutral fixed-function baseline after the final pass.
		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_SHADE_MODE,
				rts::render::GAME_RENDER_SHADE_GOURAUD);
		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_ALPHA_BLEND_ENABLE, 0);
		rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_LIGHTING, 0);

		rts::render::InvalidateGameRenderStateCache();
	}
	else
	if (forceStencilFill)
	{	//no shadows to render, but still need to fill stencil buffer
		//for other effects.

		//Set the neutral renderer to the stencil-fill baseline.
		VertexMaterialClass *vmat=VertexMaterialClass::Get_Preset(VertexMaterialClass::PRELIT_DIFFUSE);
		rts::render::SetGameMaterial(vmat);
		REF_PTR_RELEASE(vmat);
		rts::render::SetGameShader(ShaderClass::_PresetOpaqueShader);
		rts::render::SetGameTexture(0, nullptr);
		rts::render::ApplyGameRenderStateChanges();

		renderStencilShadows();

		rts::render::InvalidateGameRenderStateCache();
	}

}

/** This class will manage shadow geometry for each render object.  Shadow geometry may
be the same as render geometry but doesn't need to be.  This allows lower LOD versions of
the geometry to be used in shadow calculations.  Shadow geometry also keeps extended vertex
connectivity information that's not used during rendering.
*/
class W3DShadowGeometryManager
{
public:
	W3DShadowGeometryManager();
	~W3DShadowGeometryManager();

	int			 		Load_Geom(RenderObjClass *robj, const char *name);
	W3DShadowGeometry *		Get_Geom(const char * name);
	W3DShadowGeometry *		Peek_Geom(const char * name);
	Bool					Add_Geom(W3DShadowGeometry *new_anim);
	void			 		Free_All_Geoms();

	void					Register_Missing( const char * name );
	Bool					Is_Missing( const char * name );
	void					Reset_Missing();

private:

	HashTableClass	*	GeomPtrTable;
	HashTableClass	*	MissingGeomTable;

	friend	class		W3DShadowGeometryManagerIterator;
};

/*
** An Iterator to get to all loaded W3DShadowGeometries in a W3DShadowGeometryManager
*/
class W3DShadowGeometryManagerIterator : public HashTableIteratorClass {
public:
	W3DShadowGeometryManagerIterator( W3DShadowGeometryManager & manager ) : HashTableIteratorClass( *manager.GeomPtrTable ) {}
	W3DShadowGeometry * Get_Current_Geom();
};

/** Used to cause a rebuild of all shadow volumes*/
void W3DVolumetricShadowManager::invalidateCachedLightPositions()
{

	if (!m_shadowList)
		return;	//there are no shadows to render.

	W3DVolumetricShadow *shadow;
	Vector3 vec(0,0,0);

	// step through each of our shadows and update previous light position.
	for( shadow = m_shadowList; shadow; shadow = shadow->m_next )
	{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		// Light history can change without a task revision or hierarchy edit.
		if (shadow->m_shadowPack && shadow->m_shadowPack->manifest)
			shadow->m_shadowPack->manifest->slice.Invalidate();
#endif
		for(Int i = 0; i < MAX_SHADOW_LIGHTS; i++ )
		{
			for (Int meshIndex=0; meshIndex<MAX_SHADOW_CASTER_MESHES; meshIndex++)
			{
				shadow->setLightPosHistory(i,meshIndex,vec);
			}
		}
	}
}

// W3DVolumetricShadowManager =============================================================
// ============================================================================
W3DVolumetricShadowManager::W3DVolumetricShadowManager()
{

	m_activeTaskEpoch = 0;
	m_dynamicShadowVolumesToRender = nullptr;
	m_shadowList = nullptr;

	m_W3DShadowGeometryManager = NEW W3DShadowGeometryManager;

	TheW3DBufferManager = NEW W3DBufferManager;

}

// ~W3DVolumetricShadowManager ============================================================
// ============================================================================
W3DVolumetricShadowManager::~W3DVolumetricShadowManager()
{
#if defined(_WIN64) && !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
	ReportShadowLanes();
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
	ReportVolumeLanes();
	ReportCasterStream();
	ReportVolumePack();
	ReportPackedCasters();
	ReportVolumeStream();
	ReportCasterGroups();
	ReportCasterBlocks();
	ReportCasterEpochs();
	ReportCasterSeals();
	ReportCasterSlices();
	ReportCasterLane();
#endif
#endif
	ReleaseResources();
	delete m_W3DShadowGeometryManager;
	m_W3DShadowGeometryManager = nullptr;
	delete TheW3DBufferManager;
	TheW3DBufferManager=nullptr;

	//all shadows should be freed up at this point but check anyway
	assert(m_shadowList==nullptr);

}

/** Releases all render assets before a reset. */
void W3DVolumetricShadowManager::ReleaseResources()
{
	AdvanceShadowDiscardGeneration(&shadowUploadRenderEpoch);
	// The buffer manager retains its CPU-side slot and task headers across
	// release/reacquire. Break old intrusive lists before callbacks can run.
	m_dynamicShadowVolumesToRender = nullptr;
	retireStaticSlots();
	rts::render::Invalidate_Native_W3D_Stream_Cursors(nShadowVertsInBuf, nShadowIndicesInBuf, nShadowStartBatchVertex, nShadowStartBatchIndex);
#if defined(_WIN64)
	shadowSecondPassFrozen=false;
#endif
	const rts::ShadowBuildEpoch release(shadowUploadRenderEpoch);
	ReleaseShadowStreamPageBuffers();
	if (release.IsCurrent() && TheW3DBufferManager)
		TheW3DBufferManager->ReleaseResources();
}

void W3DVolumetricShadowManager::retireStaticSlots()
{
	lastActiveVertexBuffer=nullptr;
	ClearStaticShadowTasks();
	if (TheW3DBufferManager)
	{
		for (W3DVolumetricShadow *shadow = m_shadowList; shadow; shadow = shadow->m_next)
			for (Int i = 0; i < MAX_SHADOW_LIGHTS; ++i)
				for (Int j = 0; j < MAX_SHADOW_CASTER_MESHES; ++j)
					rts::RetireStaticShadow(*TheW3DBufferManager, shadow->m_tasks[i][j].m_vertexSlot,
						shadow->m_tasks[i][j].m_indexSlot, shadow->m_tasks[i][j].m_volume);
	}
}

/** (Re)allocates all render assets after a reset. */
Bool W3DVolumetricShadowManager::ReAcquireResources()
{
	unsigned int expected = shadowUploadRenderEpoch;
	AdvanceShadowDiscardGeneration(&expected);
	ReleaseResources();
	if (expected != shadowUploadRenderEpoch) return FALSE;

	if (!rts::render::IsGameRendererInitialized() ||
		!rts::render::IsGameRenderTargetOperational() || expected != shadowUploadRenderEpoch)
		return FALSE;

	SHADOW_VERTEX_SIZE=4096;
	SHADOW_INDEX_SIZE=8192;
	unsigned int pageCount=1;
#if defined(_WIN64)
	if (shadowArenaEnabled) { SHADOW_VERTEX_SIZE=16384; SHADOW_INDEX_SIZE=49152; }
#if !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
	// RTS_SHADOW_MULTIPAGE_ARENA=0 opts out to one page while retaining the
	// selected arena capacity; RTS_SHADOW_UPLOAD_ARENA=0 selects legacy sizes.
	if (shadowArenaEnabled && shadowMultiPageEnabled)
		pageCount=rts::render::ShadowStreamPageMaximumCount;
#endif
#endif
	// Creation failures retain the ordinary renderer resource-failure latch.
	// The fixed pool is allocated before rendering; do not retry at a smaller size.
	ShadowPages pages;
	if (!pages.Create(pageCount, shadowUploadRenderEpoch, expected,
		[]() { return NEW_REF(DX8IndexBufferClass,
			(static_cast<unsigned short>(SHADOW_INDEX_SIZE), DX8IndexBufferClass::USAGE_DYNAMIC)); },
		[]() { return NEW_REF(DX8VertexBufferClass,
			(SHADOW_DYNAMIC_VOLUME_FVF, static_cast<unsigned short>(SHADOW_VERTEX_SIZE), DX8VertexBufferClass::USAGE_DYNAMIC)); }))
		return FALSE;

	if (TheW3DBufferManager)
		if (!TheW3DBufferManager->ReAcquireResources())
		{
			// A nested device reset may have installed an entirely new pool.
			if (expected == shadowUploadRenderEpoch) ReleaseResources();
			return FALSE;
		}

	if (expected != shadowUploadRenderEpoch) return FALSE;
	pages.Exchange(shadowVertexPageBuffers, shadowIndexPageBuffers);
	for (unsigned int i=0; i<pageCount; ++i)
	{
		rts::render::InitializeShadowStreamPageState(&shadowIndexPageStates[i], shadowIndexPageBuffers[i]);
		rts::render::InitializeShadowStreamPageState(&shadowVertexPageStates[i], shadowVertexPageBuffers[i]);
	}
	shadowIndexBufferOwner=shadowIndexPageBuffers[0];
	shadowVertexBufferOwner=shadowVertexPageBuffers[0];
	shadowStreamPageCount=pageCount;
	return TRUE;
}

// Init =======================================================================
// User called initialization
// ============================================================================
Bool W3DVolumetricShadowManager::init()
{
	return TRUE;
}

// Reset ======================================================================
// Reset our list of shadows to empty
// ============================================================================
void W3DVolumetricShadowManager::reset()
{

	assert (m_shadowList == nullptr);
	m_W3DShadowGeometryManager->Free_All_Geoms();
	TheW3DBufferManager->freeAllBuffers();

}

// addShadow ==================================================================
// Add the shadows for this hierarchy to the shadow management for
// rendering.
// ============================================================================
W3DVolumetricShadow* W3DVolumetricShadowManager::addShadow(RenderObjClass *robj, Shadow::ShadowTypeInfo *shadowInfo, Drawable *draw)
{
	if (!rts::render::GameRendererSupportsStencil() || !robj ||
		!TheGlobalData->m_useShadowVolumes)
		return nullptr;	//right now we require a stencil buffer

	W3DShadowGeometry *sg=nullptr;
	if (!robj)
		return nullptr;	//must have a render object in order to read shadow geometry

	const char *name=robj->Get_Name();

	if (!name)
		return nullptr;

	sg=m_W3DShadowGeometryManager->Get_Geom(name);

	if (sg==nullptr)
	{	//did not find a cached copy of the shadow geometry, create a new one
		m_W3DShadowGeometryManager->Load_Geom(robj,name);
		//try loading again
		sg=m_W3DShadowGeometryManager->Get_Geom(name);
		if (sg==nullptr)
			return nullptr;	//could not create the shadow geometry
	}

	W3DVolumetricShadow *shadow = NEW W3DVolumetricShadow;	// poolify

	// sanity
	if( shadow == nullptr )
		return nullptr;

	shadow->setRenderObject(robj);
	shadow->SetGeometry(sg);
 	SphereClass sphere;
 	robj->Get_Obj_Space_Bounding_Sphere(sphere);
 	shadow->setRenderObjExtent(sphere.Radius*MAX_SHADOW_LENGTH_SCALE_FACTOR);

	Real sunElevationAngleTan = 0;
	if (shadowInfo->m_sizeX)
	{	//need to adjust sun elevation for this model in order to limit shadow length
		sunElevationAngleTan=tan(shadowInfo->m_sizeX/180.0f*PI);
	}
	shadow->setShadowLengthScale(sunElevationAngleTan);

	if (!draw || !draw->isKindOf(KINDOF_IMMOBILE))
		shadow->setOptimalExtrusionPadding(SHADOW_EXTRUSION_BUFFER);

	// add to our shadow list through the shadow next links
	shadow->m_next = m_shadowList;
	m_shadowList = shadow;
	return shadow;
}

void W3DVolumetricShadowManager::retireActiveTasks()
{
	if (!rts::ShadowTaskTraversal::Retire(shadowUploadRenderEpoch, m_activeTaskEpoch,
		m_dynamicShadowVolumesToRender, ClearStaticShadowTasks))
		return;
#if defined(_WIN64)
	shadowSecondPassFrozen = false;
#if !defined(SV_DEBUG_BOUNDS) && !defined(SV_DEBUG)
	preparedShadowVolumes.Begin(false);
#endif
#endif
}

/** removeShadow ===========================================================
 Removes the shadows for this hierarchy from the shadow manger.  No further
 shadows from this caster will be rendered.
 ===========================================================================
*/
void W3DVolumetricShadowManager::removeShadow(W3DVolumetricShadow *shadow)
{
	W3DVolumetricShadow *prev_shadow=nullptr;
	W3DVolumetricShadow *next_shadow=nullptr;

	//search for this shadow
	for( next_shadow = m_shadowList; next_shadow; prev_shadow=next_shadow, next_shadow = next_shadow->m_next )
	{
		if (next_shadow == shadow)
		{
			if (prev_shadow)
				prev_shadow->m_next=shadow->m_next;
			else
				m_shadowList=shadow->m_next;

			if (m_activeTaskEpoch) retireActiveTasks();
			delete shadow;
			break;
		}
	}
}

/** removeAllShadows ===========================================================
 Removes all shadows from the shadow manger.  No further
 shadows will be rendered.
 ===========================================================================
*/
void W3DVolumetricShadowManager::removeAllShadows()
{
	W3DVolumetricShadow *cur_shadow=nullptr;
	W3DVolumetricShadow *next_shadow=m_shadowList;
	if (next_shadow && m_activeTaskEpoch) retireActiveTasks();
	m_shadowList = nullptr;

	//search for this shadow
	for( cur_shadow = next_shadow; cur_shadow; cur_shadow = next_shadow )
	{
		next_shadow = cur_shadow->m_next;
		cur_shadow->m_next = nullptr;
		delete cur_shadow;
	}
}

W3DShadowGeometryManager::W3DShadowGeometryManager()
{
	// Create the hash tables
	GeomPtrTable = NEW HashTableClass( 2048 );
	MissingGeomTable = NEW HashTableClass( 2048 );
}

W3DShadowGeometryManager::~W3DShadowGeometryManager()
{
	Free_All_Geoms();

	delete GeomPtrTable;
	GeomPtrTable = nullptr;

	delete MissingGeomTable;
	MissingGeomTable = nullptr;
}

/** Release all loaded animations */
void W3DShadowGeometryManager::Free_All_Geoms()
{
	// Make an iterator, and release all ptrs
	W3DShadowGeometryManagerIterator it( *this );
	for( it.First(); !it.Is_Done(); it.Next() ) {
		W3DShadowGeometry *geom = it.Get_Current_Geom();
		geom->Release_Ref();
	}

	// Then clear the table
	GeomPtrTable->Reset();
}

/** Find animation in cache */
W3DShadowGeometry * W3DShadowGeometryManager::Peek_Geom(const char * name)
{
	return (W3DShadowGeometry*)GeomPtrTable->Find( name );
}

/** Get animation from cache and increment its reference count */
W3DShadowGeometry * W3DShadowGeometryManager::Get_Geom(const char * name)
{
	W3DShadowGeometry * geom = Peek_Geom( name );
	if ( geom != nullptr ) {
		geom->Add_Ref();
	}
	return geom;
}

/** Add animation to cache */
Bool W3DShadowGeometryManager::Add_Geom(W3DShadowGeometry *new_geom)
{
	WWASSERT (new_geom != nullptr);

	// Increment the refcount on the new animation and add it to our table.
	new_geom->Add_Ref ();
	GeomPtrTable->Add( new_geom );

	return true;
}

/*
** An entry for a table of anims not found, so we can quickly determine their loss
*/
class MissingGeomClass : public HashableClass {

public:
	MissingGeomClass( const char * name ) : Name( name ) {}
	virtual	~MissingGeomClass() override {}

	virtual	const char * Get_Key() override { return Name;	}

private:
	StringClass	Name;

};

/*
** Missing Geoms
**
** The idea here, allow the system to register which anims are determined to be missing
** so that if they are asked for again, we can quickly return nullptr, without searching the
** disk again.
*/
void	W3DShadowGeometryManager::Register_Missing( const char * name )
{
	MissingGeomTable->Add( NEW MissingGeomClass( name ) );
}

Bool	W3DShadowGeometryManager::Is_Missing( const char * name )
{
	return ( MissingGeomTable->Find( name ) != nullptr );
}

/** Create shadow geometry from a reference W3D RenderObject*/
int W3DShadowGeometryManager::Load_Geom(RenderObjClass *robj, const char *name)
{
	Bool res=FALSE;

	W3DShadowGeometry * newgeom = NEW W3DShadowGeometry;

	if (newgeom == nullptr) {
		goto Error;
	}

	SET_REF_OWNER( newgeom );

	newgeom->Set_Name(name);

	switch (robj->Class_ID())
	{
		case RenderObjClass::CLASSID_HLOD:
			res=newgeom->initFromHLOD(robj);
			break;
		case RenderObjClass::CLASSID_MESH:
			res=newgeom->initFromMesh(robj);
			break;
		default:
			break;	//unknown render object type
	};

	if (res != TRUE)
	{	// load failed!
		newgeom->Release_Ref();
		//DEBUG_LOG(("****Shadow Volume Creation Failed on %s",name));
		goto Error;
	} else if (Peek_Geom(newgeom->Get_Name()) != nullptr)
	{	// duplicate exists!
		newgeom->Release_Ref();	// Release the one we just loaded
		goto Error;
	} else
	{
#if defined(RTS_W3D_DEFER_SHADOW_BOUNDS)
		newgeom->sealCasterModels();
#endif
		Add_Geom( newgeom );
		newgeom->Release_Ref();
	}

	return 0;

Error:
	return 1;
}

/*
** Iterator converter from HashableClass to W3DShadowGeometry
*/
W3DShadowGeometry * W3DShadowGeometryManagerIterator::Get_Current_Geom()
{
	return (W3DShadowGeometry *)Get_Current();
}
