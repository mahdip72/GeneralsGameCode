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

// W3DParticleSys.cpp
// W3D Particle System implementation
// Author: Michael S. Booth, November 2001

#include "Common/GlobalData.h"
#include "Lib/NativePerformance.h"
#include "Lib/FrameTimingDiagnostics.h"
#include "GameClient/Color.h"
#include "W3DDevice/GameClient/W3DParticleSys.h"
#include "W3DDevice/GameClient/W3DAssetManager.h"
#include "W3DDevice/GameClient/W3DDisplay.h"
#include "W3DDevice/GameClient/HeightMap.h"
#include "W3DDevice/GameClient/W3DSmudge.h"
#include "W3DDevice/GameClient/W3DSnow.h"
#include "W3DDevice/Common/EffectPrepare.h"
#include "Lib/PipelineExecutionPolicy.h"
#include "WW3D2/camera.h"

#if defined(_WIN64)
#include "WW3D2/ww3d.h"
#include "WW3D2/dx8vertexbuffer.h"
#include "WW3D2/vertmaterial.h"
#include "Renderer/RenderGameClient.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <process.h>
#include <typeinfo>
#include "Lib/NativePerformanceWin.h"

static bool particleOptionEnabled(const char *name)
{
	return rts::performance::IsOne(rts::performance::Option(name));
}
#endif


//------------------------------------------------------------------------------ Performance Timers
//#include "Common/PerfMetrics.h"
//#include "Common/PerfTimer.h"

//-------------------------------------------------------------------------------------------------


#if defined(_WIN64) && defined(RTS_ZEROHOUR) && defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#define RTS_STREAK_AHEAD_IMPL
#define RTS_EFFECT_STREAM_IMPL
#include "Lib/JobSystem.h"
#include "Lib/ParticleEffectStream.h"
#include <cstring>
#include "WW3D2/NativeStreakAhead.h"
#include "WW3D2/NativePointAhead.h"
#include "WW3D2/NativeParticleDispatch.h"
#include "WW3D2/NativeEffectHold.h"
#include "WW3D2/ParticleSlots.h"
#include <cfloat>
#include <memory>

static bool effectBatchEnabled()
{
	return rts::performance::UseNativeDefaults() && particleOptionEnabled("RTS_EFFECT_BATCH");
}

static bool pointShaderEnabled()
{
	return rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(std::getenv("RTS_POINT_SHADER"));
}

static bool compactEmittersEnabled()
{
	return rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(std::getenv("RTS_COMPACT_EMITTERS"));
}

static bool billboardRunEnabled()
{
	return rts::performance::UseNativeDefaults() &&
		particleOptionEnabled("RTS_BILLBOARD_RUN") &&
		particleOptionEnabled("RTS_COMPACT_EMITTERS");
}

static bool microQuadsEnabled()
{
	return rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(std::getenv("RTS_MICRO_QUADS"));
}

// This pilot uses the ordinary synchronous span and run writers. Leave
// competing point capture, compaction and dispatch experiments untouched.
static bool heldRunEnabled()
{
	return rts::performance::IsOne(std::getenv("RTS_EFFECT_HELD_RUN")) &&
		billboardRunEnabled() && particleOptionEnabled("RTS_QUAD_PACK") &&
		!microQuadsEnabled() && !rts::performance::IsOne(std::getenv("RTS_POINT_AHEAD")) &&
		!rts::performance::IsOne(std::getenv("RTS_PARTICLE_DISPATCH"));
}

static bool quadStreamEnabled()
{
	static const bool enabled = particleOptionEnabled("RTS_QUAD_STREAM") &&
		rts::render::IsEmitterBatchEnabled() && rts::UseParallelPipelines();
	return enabled;
}

static void reportEffectHold(const rts::point::EffectHold &hold)
{
	const char *directory = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
	if (!directory || !*directory) return;
	char path[1024];
	const auto &s = hold.totals;
	const int n = std::snprintf(path, sizeof(path), "%s\\particle-effect-%s-%d.csv",
		directory, hold.runsOnly ? "held-run" : "hold", _getpid());
	if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
	if (FILE *out = std::fopen(path, "wx"))
	{
		std::fprintf(out, "passes,page_changes,bounds_changes,spans,recorded,reused,compact_points,reused_points,"
			"draws,packed,replayed,packed_points,replayed_points,camera_changes,table_changes,stale,"
			"flag_misses,split,changed,checked_bytes,streak_points,reused_streak_points,stored_bytes,replayed_bytes\n"
			"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
			"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
			s.passes, s.pageChanges, s.boundsChanges, s.spans, s.recorded, s.reused, s.compactPoints, s.reusedPoints,
			s.draws, s.packed, s.replayed, s.packedPoints, s.replayedPoints, s.cameraChanges, s.tableChanges, s.stale,
			s.flags, s.split, s.changed, s.checkedBytes, s.streakPoints, s.reusedStreakPoints,
			s.compactPoints * 33 + s.packedPoints * rts::point::EffectHold::QuadBytes + s.streakPoints * 4,
			s.reusedPoints * 33 + s.replayedPoints * rts::point::EffectHold::QuadBytes + s.reusedStreakPoints * 4);
		std::fclose(out);
	}
}

struct W3DParticleSystemManager::PointAhead
{
	using Page = rts::point::AheadPage;
	struct Work final : rts::Job
	{
		std::shared_ptr<Page> page;
		explicit Work(const std::shared_ptr<Page> &target) : page(target) {}
		void execute(rts::JobContext &context) override
		{
			if (!context.isPhysicalWorkerExecution()) return;
			struct Control
			{
				unsigned saved = _mm_getcsr();
				~Control() { _mm_setcsr(saved); }
			} control;
			_mm_setcsr(page->fp);
			for (unsigned first = 0; first < page->used; first += Page::Block)
			{
				const unsigned remaining = page->used - first;
				if (context.isCancellationRequested() ||
					!page->build(first, remaining < Page::Block ? remaining : Page::Block)) return;
			}
			page->built = true;
		}
	};

	std::shared_ptr<Page> page = std::make_shared<Page>();
	rts::JobHandle handle;
	uint64_t phase = 1;
	bool admitted = false, queueing = false;
	rts::point::AheadStats counters;
	rts::point::AheadStats *stats = nullptr;

	PointAhead()
	{
		const char *directory = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (directory && *directory) stats = &counters;
	}

	void invalidate()
	{
		admitted = false;
		if (phase) ++phase;
	}

	void queue(const ParticleRenderPage &source)
	{
		invalidate();
		if (!phase || queueing || !source.epoch() || source.pointCount() < 32) return;
		if (stats) ++stats->requests;
		// A late job and a nested traversal both keep the page immutable.
		// Never join the worker or allocate a replacement page here.
		if ((handle.isValid() && !handle.isComplete()) || page.use_count() != 1) return;
		auto &system = rts::JobSystem::instance();
		if (!system.isRunning() || !system.isCurrentThread(rts::JOB_OWNER_GAME) ||
			!system.workerCount() || !rts::UseParallelPipelines()) return;

		const unsigned control = _mm_getcsr() & ~_MM_EXCEPT_MASK;
		rts::render::RenderMatrix4 view;
		if ((control & (_MM_ROUND_MASK | _MM_MASK_MASK)) != (_MM_ROUND_NEAREST | _MM_MASK_MASK) ||
			!rts::render::GetTrackedLegacyTransform(rts::render::LEGACY_TRANSFORM_VIEW, &view)) return;
		// Integer checks avoid raising even masked exceptions on GAME.
		const float maximum = 1.0e15f;
		unsigned limit;
		std::memcpy(&limit, &maximum, sizeof(limit));
		for (const float &value : view.values)
		{
			unsigned bits;
			std::memcpy(&bits, &value, sizeof(bits));
			if ((bits & 0x7fffffffU) > limit) return;
		}

		if (handle.isValid() && handle.succeeded() &&
			page->reusable(source.epoch(), control, view.values, PointGroupClass::Particle_Table_Generation()))
		{
			admitted = true;
			if (stats) ++stats->reused;
			return;
		}
		if (!PointGroupClass::Capture_Particle_Tables(*page)) return;
		source.copyPoints(*page);
		if (page->used < 128) return;
		page->epoch = source.epoch();
		page->fp = control;
		page->keysEnabled = rts::point::UseKeys();
		std::memcpy(page->camera, view.values, sizeof(page->camera));

		const uint64_t ticket = phase;
		queueing = true;
		struct QueueGuard
		{
			bool &flag;
			~QueueGuard() { flag = false; }
		} guard{queueing};
		try
		{
			const rts::JobGroup group = system.createGroup();
			if (!group.isValid()) return;
			std::unique_ptr<Work> work(new Work(page));
			rts::JobSubmission item;
			item.job = work.get();
			if (!system.trySubmitBatch(&item, 1, group, &handle)) return;
			work.release();
			admitted = ticket == phase;
			if (stats)
			{
				++stats->jobs;
				stats->ranges += page->ranges;
				stats->inputs += page->used;
			}
		}
		catch (...) {} // Optional allocation or admission failed.
	}

	std::shared_ptr<const Page> take(const ParticleRenderPage &source)
	{
		const bool attempt = admitted;
		admitted = false;
		if (!attempt || !handle.succeeded() || !page->built || page->epoch != source.epoch()) return {};
		if (stats) ++stats->ready;
		return page;
	}

	~PointAhead()
	{
		const char *directory = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!stats || !directory || !*directory) return;
		char path[1024];
		const int n = std::snprintf(path, sizeof(path), "%s\\particle-point-ahead-%d.csv", directory, _getpid());
		if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
		if (FILE *out = std::fopen(path, "wx"))
		{
			std::fprintf(out, "requests,jobs,reused,ready,ranges,inputs,probes,hits,quads,view_misses,rejected,keyed,flag_misses\n"
				"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
				stats->requests, stats->jobs, stats->reused, stats->ready, stats->ranges, stats->inputs,
				stats->probes, stats->hits, stats->quads, stats->views, stats->rejected, stats->keyed, stats->flags);
			std::fclose(out);
		}
	}
};

struct W3DParticleSystemManager::StreakAhead
{
	using Page = rts::streak::AheadPage;

	struct Work final : rts::Job
	{
		std::shared_ptr<Page> page;
		explicit Work(const std::shared_ptr<Page> &target) : page(target) {}
		void execute(rts::JobContext &context) override
		{
			// Optional work must not turn an unrelated owner wait into geometry work.
			if (!context.isPhysicalWorkerExecution()) return;
			// Use the producer's controls for this job and restore the worker on exit.
			struct ScopedControl
			{
				unsigned saved = _mm_getcsr();
				~ScopedControl() { _mm_setcsr(saved); }
			} control;
			if ((control.saved & ~_MM_EXCEPT_MASK) != page->fp) _mm_setcsr(page->fp);
			for (unsigned i = 0; i < page->ranges; ++i)
			{
				if (context.isCancellationRequested()) return;
				page->build(i);
			}
			page->built = true;
		}
	};

	std::shared_ptr<Page> page = std::make_shared<Page>();
	rts::JobHandle handle;
	uint64_t phase = 0;
	bool submitted = false;
	unsigned long long requests = 0, jobs = 0, ready = 0, streaks = 0, inputs = 0, candidates = 0, hits = 0;

	void queue(const ParticleRenderPage &source)
	{
		submitted = false;
		++phase;
		if (source.streakCount() < 8 || !source.epoch()) return;
		++requests;
		// The worker releases its reference independently of manager lifetime.
		// An outer doParticles can also hold a reference across a nested render.
		if ((handle.isValid() && !handle.isComplete()) || page.use_count() != 1) return;
		rts::JobSystem &system = rts::JobSystem::instance();
		if (!rts::UseParallelPipelines() || !system.isRunning() ||
			!system.isCurrentThread(rts::JOB_OWNER_GAME) || !system.workerCount()) return;
		const unsigned fp = _mm_getcsr() & ~_MM_EXCEPT_MASK;
		rts::render::RenderMatrix4 view;
		if ((fp & _MM_MASK_MASK) != _MM_MASK_MASK ||
			!rts::render::GetTrackedLegacyTransform(rts::render::LEGACY_TRANSFORM_VIEW, &view))
			return;
		for (float value : view.values)
			if (!(value >= -FLT_MAX && value <= FLT_MAX)) return;
		static const bool lanes = particleOptionEnabled("RTS_PARTICLE_LANES");
		page->begin(source.epoch(), phase, fp, lanes && quadStreamEnabled());
		source.copyStreaks(*page);
		if (page->used < 96) return;
		for (unsigned row = 0; row < 4; ++row)
			for (unsigned col = 0; col < 4; ++col)
				page->camera[row * 4 + col] = view.values[col * 4 + row];
		page->selectMode(lanes && rts::render::IsEmitterBatchEnabled());
		try
		{
			const rts::JobGroup group = system.createGroup();
			if (!group.isValid()) return;
			std::unique_ptr<Work> work(new Work(page));
			rts::JobSubmission item;
			item.job = work.get();
			if (!system.trySubmitBatch(&item, 1, group, &handle)) return;
			work.release();
			submitted = true;
			++jobs;
			streaks += page->ranges;
			inputs += page->used;
		}
		catch (...) {} // Optional admission or allocation failed. Use original producer.
	}

	std::shared_ptr<const Page> take(const ParticleRenderPage &source)
	{
		const bool attempt = submitted;
		submitted = false;
		if (!attempt || !handle.succeeded() || !page->built ||
			page->epoch != source.epoch() || page->phase != phase)
			return {};
		++ready;
		return page;
	}

	~StreakAhead()
	{
		const char *directory = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!directory || !*directory) return;
		char path[1024];
		const int n = std::snprintf(path, sizeof(path), "%s\\particle-ahead-%d.csv", directory, _getpid());
		if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
		if (FILE *out = std::fopen(path, "wx"))
		{
			std::fprintf(out, "requests,jobs,ready,streaks,inputs,candidates,hits\n"
				"%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
				requests, jobs, ready, streaks, inputs, candidates, hits);
			std::fclose(out);
		}
	}
};
#endif

W3DParticleSystemManager::W3DParticleSystemManager()
{
	m_pointGroup = nullptr;
	m_streakLine = nullptr;
	m_posBuffer = nullptr;
	m_RGBABuffer = nullptr;
	m_sizeBuffer = nullptr;
	m_angleBuffer = nullptr;
	m_readyToRender = false;

	m_onScreenParticleCount = 0;

#if defined(_WIN64)
	m_renderPage.initialize(16384); // 640 KiB, shared by all small systems.
#ifdef RTS_STREAK_AHEAD_IMPL
	m_billboardCounters.profileFusion = rts::performance::IsOne(std::getenv("RTS_EFFECT_FUSION_PROFILE"));
	if (rts::performance::IsOne(std::getenv("RTS_POINT_AHEAD")) &&
		particleOptionEnabled("RTS_BILLBOARD_STREAM") &&
		particleOptionEnabled("RTS_PARTICLE_STREAM") &&
		rts::render::ParticleSlotsEnabled() && rts::render::IsEmitterBatchEnabled())
	{
		try { m_pointAhead = NEW PointAhead(); }
		catch (...) {}
		if (m_pointAhead) m_renderPage.enablePointIndex(PointAhead::Page::MaxRanges);
	}
	const bool hold = rts::performance::UseNativeDefaults() && rts::performance::IsOne(std::getenv("RTS_EFFECT_HOLD"));
	const bool heldRun = !hold && heldRunEnabled();
	if ((hold || heldRun) &&
		particleOptionEnabled("RTS_EFFECT_STREAM") && particleOptionEnabled("RTS_BILLBOARD_STREAM") &&
		particleOptionEnabled("RTS_PARTICLE_STREAM") && particleOptionEnabled("RTS_POINT_STREAM") &&
		rts::render::ParticleSlotsEnabled() && rts::render::IsEmitterBatchEnabled() && rts::UseParallelPipelines())
	{
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		try { m_effectHold = NEW rts::point::EffectHold(dir && *dir, heldRun); }
		catch (...) {} // Optional owner-only store. The ordinary render path needs no allocation.
	}
	if (particleOptionEnabled("RTS_EMITTER_AHEAD") &&
		rts::render::IsEmitterBatchEnabled() && rts::UseParallelPipelines())
	{
		try { m_streakAhead = NEW StreakAhead(); }
		catch (...) {}
		if (m_streakAhead) m_renderPage.enableStreakIndex(StreakAhead::Page::MaxRanges);
	}
#endif
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	m_effectPrep = rts::performance::Enabled("RTS_EFFECT_PREP");
#endif
#endif
	m_pointGroup = NEW PointGroupClass();
	//m_streakLine = nullptr;
	m_streakLine = NEW StreakLineClass();

	m_posBuffer = NEW_REF( ShareBufferClass<Vector3>, (MAX_POINTS_PER_GROUP, "W3DParticleSystemManager::m_posBuffer") );
	m_RGBABuffer = NEW_REF( ShareBufferClass<Vector4>, (MAX_POINTS_PER_GROUP, "W3DParticleSystemManager::m_RGBABuffer") );
	m_sizeBuffer = NEW_REF( ShareBufferClass<float>, (MAX_POINTS_PER_GROUP, "W3DParticleSystemManager::m_sizeBuffer") );
	m_angleBuffer = NEW_REF( ShareBufferClass<uint8>, (MAX_POINTS_PER_GROUP, "W3DParticleSystemManager::m_angleBuffer") );
}

W3DParticleSystemManager::~W3DParticleSystemManager()
{
#ifdef RTS_STREAK_AHEAD_IMPL
	delete m_pointAhead;
	delete m_streakAhead;
	if (m_effectHold && m_effectHold->stats) reportEffectHold(*m_effectHold);
	delete m_effectHold;
	m_effectHold = nullptr;
#endif
#if defined(_WIN64)
	// One opt-in coverage receipt, outside the measured submission path.
	const char *directory = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (m_streamSpans && directory && *directory)
	{
		char path[1024];
		const int n = std::snprintf(path, sizeof(path), "%s\\particle-effect-stream-%d.csv",
			directory, _getpid());
		if (n > 0 && static_cast<size_t>(n) < sizeof(path))
		{
			if (FILE *out = std::fopen(path, "wx"))
			{
				std::fprintf(out, "spans,inputs,all_visible,shared_names,folded_texture_names\n%llu,%llu,%llu,%llu,%llu\n",
					m_streamSpans, m_streamPoints, m_streamWhole, m_sharedNames, m_foldedTextureNames);
				std::fclose(out);
			}
		}
	}
	if (m_effectEmitters && directory && *directory)
	{
		char path[1024];
		const int length = std::snprintf(path, sizeof(path), "%s\\particle-effect-%d.csv",
			directory, _getpid());
		if (length > 0 && static_cast<size_t>(length) < sizeof(path))
		{
			if (FILE *output = std::fopen(path, "wx"))
			{
				std::fprintf(output, "emitters,inputs,compact_emitters,compact_inputs,compact_visible\n"
					"%llu,%llu,%llu,%llu,%llu\n", m_effectEmitters, m_effectInputs,
					m_compactEmitters, m_compactInputs, m_compactVisible);
				std::fclose(output);
			}
		}
	}
#endif
	if ((m_quadStreamCounters.arrays || m_quadStreamCounters.transforms ||
		m_quadStreamCounters.samplerHints || m_quadStreamCounters.spheres) && directory && *directory)
	{
		char path[1024];
		const int n = std::snprintf(path, sizeof(path), "%s\\particle-quad-stream-%d.csv",
			directory, _getpid());
		if (n > 0 && static_cast<size_t>(n) < sizeof(path))
		{
			if (FILE *out = std::fopen(path, "wx"))
			{
				const auto &stats = m_quadStreamCounters;
				std::fprintf(out, "warm_arrays,spheres,transforms,points,sampler_hints\n%llu,%llu,%llu,%llu,%llu\n",
					stats.arrays, stats.spheres, stats.transforms, stats.points, stats.samplerHints);
				std::fclose(out);
			}
		}
	}
	if ((m_rawViews || m_packedStreaks) && directory && *directory)
	{
		char path[1024];
		const int n = std::snprintf(path, sizeof(path), "%s\\particle-quad-pack-%d.csv",
			directory, _getpid());
		if (n > 0 && static_cast<size_t>(n) < sizeof(path))
		{
			if (FILE *out = std::fopen(path, "wx"))
			{
				std::fprintf(out, "raw_views,packed_streaks\n%llu,%llu\n", m_rawViews, m_packedStreaks);
				std::fclose(out);
			}
		}
	}
	if ((m_pointCounters.probes || m_pointCounters.groups) && directory && *directory)
	{
		char path[1024];
		const int n = std::snprintf(path, sizeof(path), "%s\\particle-point-stream-%d.csv",
			directory, _getpid());
		if (n > 0 && static_cast<size_t>(n) < sizeof(path))
		{
			if (FILE *out = std::fopen(path, "wx"))
			{
				std::fprintf(out, "texture_probes,texture_hits,groups,points,micro_spans,micro_groups,micro_points\n"
					"%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
					m_pointCounters.probes, m_pointCounters.hits, m_pointCounters.groups, m_pointCounters.points,
					m_pointCounters.microSpans, m_pointCounters.microGroups, m_pointCounters.microPoints);
				std::fclose(out);
			}
		}
	}
	if (m_billboardCounters.eligible && directory && *directory)
	{
		char path[1024];
		const int length = std::snprintf(path, sizeof(path), "%s\\particle-billboards-%d.csv",
			directory, _getpid());
		if (length > 0 && static_cast<size_t>(length) < sizeof(path))
		{
			if (FILE *output = std::fopen(path, "wx"))
			{
				LARGE_INTEGER frequency = {};
				QueryPerformanceFrequency(&frequency);
				std::fprintf(output, "eligible,reserved,submitted,quads,typed,shader_changes,shader_returns,pinned_shader_attempts,"
					"compact_bindings,compact_draws,compact_points,run_batch_probes,run_batches,run_batch_points,"
					"state_calls,state_samples,state_qpc,clock_qpc,qpc_frequency,direct_emitters,direct_appends,direct_binds\n"
					"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
					"%llu,%llu,%llu,%llu,%lld,%llu,%llu,%llu\n",
					m_billboardCounters.eligible, m_billboardCounters.reserved,
					m_billboardCounters.submitted, m_billboardCounters.quads, m_billboardCounters.typed,
					m_billboardCounters.shaderChanges, m_billboardCounters.shaderReturns,
					m_billboardCounters.pinnedShaderAttempts, m_billboardCounters.compactBindings,
					m_billboardCounters.compactDraws, m_billboardCounters.compactPoints,
					m_billboardCounters.runBatchProbes, m_billboardCounters.runBatches,
					m_billboardCounters.runBatchPoints, m_billboardCounters.stateCalls,
					m_billboardCounters.stateSamples, m_billboardCounters.stateTicks,
					m_billboardCounters.clockTicks, frequency.QuadPart,
					m_billboardCounters.directEmitters, m_billboardCounters.directAppends,
					m_billboardCounters.directBinds);
				std::fclose(output);
			}
		}
	}
	if (m_laneStreaks && directory && *directory)
	{
		char path[1024];
		const int length = std::snprintf(path, sizeof(path), "%s\\particle-lanes-%d.csv",
			directory, _getpid());
		if (length > 0 && static_cast<size_t>(length) < sizeof(path))
		{
			if (FILE *output = std::fopen(path, "wx"))
			{
				std::fprintf(output, "streaks,material_reused,streak_shader_reused,point_shader_reused\n"
					"%llu,%llu,%llu,%llu\n", m_laneStreaks, m_laneMaterials,
					m_laneStreakShaders, m_lanePointShaders);
				std::fclose(output);
			}
		}
	}
	if (m_particleFrames && directory && *directory)
	{
		char path[1024];
		const int length = std::snprintf(path, sizeof(path), "%s\\particle-resume-%d.csv",
			directory, _getpid());
		if (length > 0 && static_cast<size_t>(length) < sizeof(path))
		{
			if (FILE *output = std::fopen(path, "wx"))
			{
				std::fprintf(output, "frames,sorted_batches,after_streak,material_resume_attempts,"
					"stream_submissions_accepted\n%llu,%llu,%llu,%llu,%llu\n",
					m_particleFrames, m_sortedBatches, m_afterStreakBatches,
					m_materialResumeAttempts, m_streamSubmissionsAccepted);
				std::fclose(output);
			}
		}
	}
#endif
	delete m_pointGroup;

//	W3DDisplay::m_3DScene->Remove_Render_Object( m_streakLine );

	if (m_streakLine)
	{
		REF_PTR_RELEASE(m_streakLine);
	}

	REF_PTR_RELEASE(m_posBuffer);
	REF_PTR_RELEASE(m_RGBABuffer);
	REF_PTR_RELEASE(m_sizeBuffer);
	REF_PTR_RELEASE(m_angleBuffer);
}

void W3DParticleSystemManager::reset()
{
#if defined(_WIN64)
	// A reentrant lookup or draw must not repopulate bindings during teardown.
	++m_resetSerial;
#endif
#ifdef RTS_STREAK_AHEAD_IMPL
	if (m_pointAhead) m_pointAhead->invalidate();
	if (m_effectHold) m_effectHold->reset();
#endif
	// GameEngine resets every subsystem before destroying them in reverse
	// registration order. The display owns the graphics runtime, but the
	// particle manager is destroyed later and its reusable render helpers can
	// still retain the last particle textures. Drop those references while the
	// graphics runtime is alive so their eventual destructors never release a
	// stale graphics-runtime object after the renderer has been unloaded.
	if (m_pointGroup != nullptr)
		m_pointGroup->Set_Texture(nullptr);
	if (m_streakLine != nullptr)
		m_streakLine->Set_Texture(nullptr);
	m_readyToRender = false;

	ParticleSystemManager::reset();
}

/**
 * Hack because DoParticles is called from Flush(), which is called
 * multiple times per frame.  We only want to render once.
 * @todo Clean up the flag/Flush hack.
 */
void W3DParticleSystemManager::queueParticleRender()
{
	m_readyToRender = true;
#ifdef RTS_STREAK_AHEAD_IMPL
	if (m_effectHold) m_effectHold->interrupt();
	if (m_pointAhead) m_pointAhead->queue(m_renderPage);
	if (m_streakAhead) m_streakAhead->queue(m_renderPage);
#endif
}

/**
 * Nasty hack to render particles last. Called directly by WW3D::Flush()
 */
void DoParticles( RenderInfoClass &rinfo )
{
	if (TheParticleSystemManager)
		TheParticleSystemManager->doParticles(rinfo);
}

static const ShaderClass *getParticleShader(ParticleSystemInfo::ParticleShaderType type)
{
	switch (type)
	{
		case ParticleSystemInfo::ADDITIVE:
			return &ShaderClass::_PresetAdditiveSpriteShader;
		case ParticleSystemInfo::ALPHA:
			return &ShaderClass::_PresetAlphaSpriteShader;
		case ParticleSystemInfo::ALPHA_TEST:
			return &ShaderClass::_PresetATestSpriteShader;
		case ParticleSystemInfo::MULTIPLY:
			return &ShaderClass::_PresetMultiplicativeSpriteShader;
		default:
			return nullptr;
	}
}

struct ParticlePointArrays
{
	Vector3 *positions;
	float *sizes;
	Vector4 *colors;
	unsigned char *angles;
	int capacity;

#if defined(_WIN64)
	ParticlePointArrays tail(int offset) const
	{
		return { positions + offset, sizes + offset, colors + offset, angles + offset, capacity - offset };
	}

	void copyTo(const ParticlePointArrays &target, int count) const
	{
		if (positions == target.positions)
			return;
		// A flush can move the suffix down to the beginning of the same
		// buffer. Use forward copies since the ranges may overlap.
		std::copy(positions, positions + count, target.positions);
		std::copy(sizes, sizes + count, target.sizes);
		std::copy(colors, colors + count, target.colors);
		std::copy(angles, angles + count, target.angles);
	}

	// Called when the destination fills. An emitter always gets its own
	// full visible-point limit, even if the preceding batch was nearly full.
	bool finishSpan(const ParticlePointArrays &scratch, bool more)
	{
		if (!more || capacity == scratch.capacity)
			return true;
		copyTo(scratch, capacity);
		*this = scratch;
		return false;
	}
#endif
};

#if defined(_WIN64)
static bool canCombineParticleEmitters(TextureClass *texture)
{
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	// Only a regular file texture and the unmapped point material have no
	// per-emitter Apply side effects. Never reuse a published native handle.
	if (!texture || !texture->Is_Initialized() || texture->Is_Procedural() ||
		typeid(*texture) != typeid(TextureClass) ||
		!rts::render::IsNativeGameRendererActive() ||
		rts::render::HasLegacyStatePublicationFailure())
		return false;

	VertexMaterialClass *material =
		VertexMaterialClass::Get_Preset(VertexMaterialClass::PRELIT_DIFFUSE);
	if (!material)
		return false;
	bool unmapped = true;
	for (int stage = 0; stage < MeshBuilderClass::MAX_STAGES; ++stage)
	{
		if (material->Peek_Mapper(stage))
		{
			unmapped = false;
			break;
		}
	}
	material->Release_Ref();
	return unmapped;
#else
	(void)texture;
	return false;
#endif
}
#endif

void W3DParticleSystemManager::doParticles(RenderInfoClass &rinfo)
{
	rts::frame_timing::Scope particleTiming(rts::frame_timing::RendererParticles);

	if (m_readyToRender == false)
		return;

	// external mechanism must tell us when it's OK to render again...
	m_readyToRender = false;
#if defined(_WIN64)
	const auto renderSerial = m_resetSerial;
#endif

#ifdef RTS_STREAK_AHEAD_IMPL
	const auto packed = m_pointAhead ? m_pointAhead->take(m_renderPage) :
		std::shared_ptr<const PointAhead::Page>();
	const uint64_t pointPhase = packed ? m_pointAhead->phase : 0;
	const auto ahead = m_streakAhead ? m_streakAhead->take(m_renderPage) :
		std::shared_ptr<const StreakAhead::Page>();
#endif
	//reset each frame
	/// @todo lorenzen sez: this should be debug only:
	m_onScreenParticleCount = 0;

 	const FrustumClass & frustum = rinfo.Camera.Get_Frustum();
	AABoxClass bbox;

	//Get a bounding box around our visible universe.  Bounded by terrain and the sky
	//so much tighter fitting volume than what's actually visible.  This will cull
	//particles falling under the ground.

 	TheTerrainRenderObject->getMaximumVisibleBox(frustum, &bbox, TRUE);

	//@todo lorenzen sez: put these in registers for sure
	Real bcX = bbox.Center.X;
	Real bcY = bbox.Center.Y;
	Real bcZ = bbox.Center.Z;
	Real beX = bbox.Extent.X;
	Real beY = bbox.Extent.Y;
	Real beZ = bbox.Extent.Z;

	Vector3 *const batchPositions = m_posBuffer->Get_Array();
	Real *const batchSizes = m_sizeBuffer->Get_Array();
	Vector4 *const batchColors = m_RGBABuffer->Get_Array();
	uint8 *const batchAngles = m_angleBuffer->Get_Array();
	const ParticlePointArrays batch = { batchPositions, batchSizes, batchColors, batchAngles, MAX_POINTS_PER_GROUP };
#if defined(_WIN64)
	Vector3 stagedPositions[MAX_POINTS_PER_GROUP];
	Real stagedSizes[MAX_POINTS_PER_GROUP];
	Vector4 stagedColors[MAX_POINTS_PER_GROUP];
	uint8 stagedAngles[MAX_POINTS_PER_GROUP];
	const ParticlePointArrays scratch = { stagedPositions, stagedSizes, stagedColors, stagedAngles, MAX_POINTS_PER_GROUP };
	Int pendingPointCount = 0;
	const ShaderClass *pendingShader = nullptr;
	// A virtual texture lookup can remove the original emitter even when
	// its points remain in the pending prefix. Own the shared name.
	AsciiString pendingTextureName;
	Bool pendingBillboard = FALSE;

	// Native quads have no sorting sphere. Adjacent identical draws feed
	// the same ordered triangle stream to the depth sort, including ties.
	bool pendingSorted = false;
	static const bool stream = particleOptionEnabled("RTS_PARTICLE_STREAM");
	static const bool emitterBatch = rts::render::IsEmitterBatchEnabled();
	static const bool fastPath = emitterBatch || stream || particleOptionEnabled("RTS_PARTICLE_FAST_PATH");
	PointGroupClass::SortedBillboardRun sortedRun;
	sortedRun.stream = stream;
	sortedRun.emitterBatch = emitterBatch;
#if defined(RTS_ZEROHOUR) && defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	// The title selects defaults at startup. Each explicit option still wins.
	static const bool lanes = particleOptionEnabled("RTS_PARTICLE_LANES");
	ParticlePublicationLane lane;
	if (lanes && emitterBatch)
		sortedRun.lane = &lane;
	const auto collectStats = [] {
		static const bool enabled = [] {
			const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
			return dir && *dir;
		}();
		return enabled;
	};
	if (quadStreamEnabled())
	{
		lane.quadStream = true;
		if (collectStats()) lane.streamStats = &m_quadStreamCounters;
	}
	static const bool pointStream = particleOptionEnabled("RTS_POINT_STREAM") &&
		stream && emitterBatch && rts::render::ParticleSlotsEnabled() && rts::UseParallelPipelines();
	if (pointStream)
	{
		sortedRun.pointStream = true;
		if (collectStats()) sortedRun.pointCounters = &m_pointCounters;
	}
	static const bool direct = particleOptionEnabled("RTS_BILLBOARD_STREAM");
	if (direct && stream && emitterBatch && rts::render::ParticleSlotsEnabled() && rts::UseParallelPipelines())
	{
		sortedRun.directBillboards = true;
		if (collectStats()) sortedRun.billboardCounters = &m_billboardCounters;
	}
	rts::point::Batch pointBatch;
	if (packed && sortedRun.directBillboards)
	{
		pointBatch.page = packed.get();
		pointBatch.live = &m_renderPage;
		pointBatch.current = &m_pointAhead->phase;
		pointBatch.phase = pointPhase;
		pointBatch.xyz = batchPositions;
		pointBatch.colors = batchColors;
		pointBatch.sizes = batchSizes;
		pointBatch.angles = batchAngles;
		pointBatch.stats = m_pointAhead->stats;
		sortedRun.ahead = &pointBatch;
	}
	static const bool quadPack = particleOptionEnabled("RTS_QUAD_PACK");
	if (quadPack && stream && emitterBatch && rts::render::ParticleSlotsEnabled() && rts::UseParallelPipelines())
	{
		sortedRun.quadPack = lane.quadPack = true;
		static const bool pointShader = pointShaderEnabled();
		sortedRun.pointShader = pointShader && sortedRun.directBillboards && sortedRun.pointStream;
		if (collectStats())
		{
			sortedRun.rawViews = &m_rawViews;
			lane.packedStreaks = &m_packedStreaks;
		}
	}
#endif
	const auto renderSortedBatch = [&](Int count)
	{
		if (fastPath)
		{
			++m_sortedBatches;
			if (sortedRun.afterStreak) ++m_afterStreakBatches;
		}
		m_pointGroup->Render_Particle_Batch(rinfo, sortedRun, m_posBuffer, m_RGBABuffer,
			m_sizeBuffer, m_angleBuffer, count);
	};
	const auto flushPointBatch = [&]()
	{
		if (pendingSorted)
			renderSortedBatch(pendingPointCount);
		else
		{
			m_pointGroup->Set_Arrays(m_posBuffer, m_RGBABuffer, nullptr, m_sizeBuffer,
				m_angleBuffer, nullptr, pendingPointCount);
			m_pointGroup->Render(rinfo);
		}
		pendingPointCount = 0;
		pendingSorted = false;
	};
#endif

	unsigned int personalities[MAX_POINTS_PER_GROUP];
	ParticleRenderBatch &preparedParticles = m_preparedParticles;
	ParticleRenderBounds particleBounds;
	particleBounds.centerX = bcX;
	particleBounds.centerY = bcY;
	particleBounds.centerZ = bcZ;
	particleBounds.extentX = beX;
	particleBounds.extentY = beY;
	particleBounds.extentZ = beZ;

#if defined(_WIN64)
#ifdef RTS_EFFECT_STREAM_IMPL
	static const bool effectStream = particleOptionEnabled("RTS_EFFECT_STREAM") &&
		rts::UseParallelPipelines();
	const ParticleEffectStream streamView(particleBounds);
	rts::point::HeldBatch heldBatch;
	if (m_effectHold && !m_effectHold->runsOnly && effectStream &&
		sortedRun.directBillboards && sortedRun.pointStream &&
		heldBatch.begin(*m_effectHold, m_renderPage, particleBounds))
		sortedRun.held = &heldBatch;
	// Micro quads require the synchronous writer with no capture or cache.
	static const bool microQuads = microQuadsEnabled();
	sortedRun.microQuads = microQuads && effectStream && sortedRun.directBillboards &&
		sortedRun.pointStream && sortedRun.quadPack && !sortedRun.ahead && !sortedRun.held;
	static const bool compactEmitters = compactEmittersEnabled();
	sortedRun.compactEmitters = compactEmitters && effectStream && sortedRun.directBillboards &&
		sortedRun.pointStream && sortedRun.quadPack && !sortedRun.ahead && !sortedRun.held;
	// Extend the synchronous compact writer to completed sorted batches.
	// Shader publication keeps its own explicit opt-out and its live pin.
	static const bool billboardRun = billboardRunEnabled();
	if (billboardRun && effectStream && sortedRun.directBillboards &&
		sortedRun.pointStream && sortedRun.quadPack && !sortedRun.ahead && !sortedRun.held)
	{
		static const bool pinnedShader = particleOptionEnabled("RTS_POINT_SHADER");
		sortedRun.billboardRun = sortedRun.compactEmitters = true;
		sortedRun.pointShader = pinnedShader;
	}
	const bool streamStats = effectStream && collectStats();
	static const bool effectBatch = effectBatchEnabled() && effectStream && pointStream;
#if (defined(_CPPRTTI) || defined(__cpp_rtti)) && !defined(_DEBUG) && !defined(DEBUG_CRASHING) && !defined(WWDEBUG) && !defined(ENABLE_WWPROFILE)
	static const bool directDispatch = rts::performance::IsOne(std::getenv("RTS_PARTICLE_DISPATCH"));
	sortedRun.directDispatch = directDispatch && effectBatch && sortedRun.billboardRun && !sortedRun.microQuads;
#endif
	// Attach only after run selection so every shader, texture and batch
	// decision stays live. A failed begin leaves the original run intact.
	if (m_effectHold && m_effectHold->runsOnly && sortedRun.billboardRun &&
		!sortedRun.microQuads && !sortedRun.directDispatch &&
		heldBatch.begin(*m_effectHold, m_renderPage, particleBounds))
		sortedRun.held = &heldBatch;
	// The manager owns the four buffers until destruction. The group still
	// checks each of its bindings on every handoff, including after a reset.
	PointGroupClass::ParticleEmitter emitter = {nullptr, nullptr, m_posBuffer, m_RGBABuffer,
		m_sizeBuffer, m_angleBuffer, 0};
	const bool prepareSpans = effectStream || m_effectPrep;
	const bool countSpans = m_effectPrep && (!effectStream || streamStats);
#elif (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	const bool prepareSpans = m_effectPrep;
	const bool countSpans = m_effectPrep;
#endif
	const auto sameName = [&](const AsciiString &a, const AsciiString &b) -> bool
	{
#ifdef RTS_EFFECT_STREAM_IMPL
		// AsciiString may share storage. Both reads are live, and the
		// ordinary case-sensitive comparison handles separate spellings.
		if (effectStream)
		{
			const char *left = a.str(), *right = b.str();
			if (left != right) return std::strcmp(left, right) == 0;
			if (streamStats) ++m_sharedNames;
			return true;
		}
#endif
		return a == b;
	};
#endif

	m_fieldParticleCount = 0;

	const Bool drawSmudge = TheSmudgeManager && TheSmudgeManager->getHardwareSupport() && TheGlobalData->m_useHeatEffects;

	if (drawSmudge)
	{
		TheSmudgeManager->resetDraw();
	}

#if defined(_WIN64)
	for (ParticleSystemManager::VisitCursor it(*TheParticleSystemManager);
		ParticleSystem *sys = it.current(); it.advance())
	{
		if (renderSerial != m_resetSerial) return;
#if defined(_M_X64) || defined(__x86_64__)
		if (ParticleSystem *hint = it.hint(3)) hint->prefetchForVisit(false);
#endif
#else
	ParticleSystemManager::ParticleSystemList &particleSysList = TheParticleSystemManager->getAllParticleSystems();
	for( ParticleSystemManager::ParticleSystemListIt it = particleSysList.begin(); it != particleSysList.end(); ++it)
	{
		ParticleSystem *sys = (*it);
		if (!sys) {
			continue;
		}
#endif

		// only look at particle/point style systems
		if (sys->isUsingDrawables())
			continue;

		// Handle smudge type particles
		if (sys->isUsingSmudge())
		{
			if (!drawSmudge)
				continue;

			for (Particle *p = sys->getFirstParticle(); p; p = p->m_systemNext)
			{
				const Coord3D *pos = p->getPosition();
				Real psize = p->getSize();

				//Cull particle to edges of screen and terrain.
				if (WWMath::Fabs( pos->x - bcX ) > ( beX + psize ) )
					continue;

				if (WWMath::Fabs( pos->y - bcY ) > ( beY + psize ) )
					continue;

				if (WWMath::Fabs( pos->z - bcZ ) > ( beZ + psize ) )
					continue;

				if (Smudge *smudge = TheSmudgeManager->findSmudge(p))
				{
					// The particle is in view. Draw the smudge!
					smudge->m_draw = true;
				}
			}
			continue;
		}

		Int count = 0;
		const AsciiString &textureName = sys->getParticleTypeName();
		const ShaderClass *shader = getParticleShader(sys->getShaderType());
		const Bool billboard = sys->shouldBillboard();
		const Bool isStreak = sys->isUsingStreak();
		const Bool isVolume = sys->isUsingVolumeParticles();
		ParticlePointArrays points = batch;

#if defined(_WIN64)
		// Match the immediate draw predicate in PointGroupClass::Render.
		if (sortedRun.afterStreak && sys->m_particleType != ParticleSystemInfo::PARTICLE)
			sortedRun.afterStreak = false;
		const auto immediate = [&] {
			return m_pointGroup && !isStreak && !isVolume && shader &&
				(!billboard || shader->Get_Dst_Blend_Func() == ShaderClass::DSTBLEND_ZERO ||
				shader->Get_Alpha_Test() != ShaderClass::ALPHATEST_DISABLE || !WW3D::Is_Sorting_Enabled());
		};
		bool canBatch = immediate();

		// Only defer a sorted draw for a directly adjacent candidate. No
		// renderer calls or other particle types can intervene in this run.
		const auto hasMatchingNext = [&]()
		{
			if (!it.stillCurrent() || sys->m_particleType != ParticleSystemInfo::PARTICLE)
				return false;
			ParticleSystem *other = it.next();
			return other && other->m_particleType == ParticleSystemInfo::PARTICLE &&
				other->shouldBillboard() && other->getShaderType() == sys->getShaderType() &&
				sameName(other->getParticleTypeName(), textureName);
		};
		const bool stage = pendingPointCount != 0 &&
			(pendingSorted ? !canBatch && sys->m_particleType == ParticleSystemInfo::PARTICLE : canBatch) &&
			pendingShader == shader && pendingBillboard == billboard &&
			sameName(pendingTextureName, textureName);
		if (stage)
		{
			// Write into the unused tail. The pending draw still renders only
			// its original prefix until capacity and texture are revalidated.
			points = batch.tail(pendingPointCount);
		}
		else if (pendingPointCount != 0)
		{
			// Draw the pending points before admitting another texture or rendering
			// any incompatible emitter.
			rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererParticleSubmit);
			flushPointBatch();
			// No points have been captured yet. If the callback erased this
			// registration, let advance() visit its successor exactly once.
			if (renderSerial != m_resetSerial) return;
			if (!it.stillCurrent()) continue;
			canBatch = immediate();
		}
#endif
		const Coord3D *pos;
		const RGBColor *color;
		Real psize;



		// Capture on the owner. Workers never see a Particle or shared W3D array.
		rts::frame_timing::Scope preparationTiming(rts::frame_timing::RendererParticlePrepare);
		Bool prepared = FALSE;
		const unsigned particleCount = sys->getParticleCount();
		// Reacquire after any pending draw callback. Only the owner borrows
		// the compact tick values and only until compaction has finished.
		const ParticleRenderInput *tickInputs = nullptr;
#if defined(_WIN64)
		tickInputs = sys->renderInputs(m_renderPage);
#ifdef RTS_EFFECT_STREAM_IMPL
		// Warm the next contiguous records while submitting this group.
		// No subsequent emitter, texture or span is borrowed across a draw.
		if (effectStream && tickInputs)
			m_renderPage.prefetchFollowing(tickInputs, particleCount);
#endif
#ifdef RTS_STREAK_AHEAD_IMPL
		// Capture the ordinal while the emitter is live. Do not borrow the
		// span or system again after Get_Texture or any render callback.
		unsigned heldFirst = rts::point::EffectHold::Miss;
		const auto *streakSpan = ahead && isStreak && tickInputs && ahead->epoch == m_renderPage.epoch() ?
			ahead->find(m_renderPage.offsetOf(tickInputs), particleCount) : nullptr;
#endif
#endif
		if (particleCount >= 256 && rts::UseParallelPipelines() &&
			preparedParticles.initialize(particleCount))
		{
			unsigned captured = 0;
			Particle *particle = sys->getFirstParticle();
			for (; particle != nullptr && captured < particleCount;
				particle = particle->m_systemNext, ++captured)
			{
				ParticleRenderInput &input = preparedParticles.input()[captured];
				const Coord3D *position = particle->getPosition();
				const RGBColor *particleColor = particle->getColor();
				input.x = position->x;
				input.y = position->y;
				input.z = position->z;
				input.size = particle->getSize();
				input.red = particleColor->red;
				input.green = particleColor->green;
				input.blue = particleColor->blue;
				input.alpha = particle->getAlpha();
				input.angle = particle->getAngle();
				input.personality = particle->getPersonality();
			}
			prepared = captured == particleCount && particle == nullptr &&
				preparedParticles.run(particleBounds);
		}
		bool compacted = false;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		if (prepareSpans && particleCount)
		{
			if (countSpans)
			{
				++m_effectEmitters;
				m_effectInputs += particleCount;
			}
			// Read the current capture only after flushing pending draws. A
			// callback can invalidate it even if the count hasn't changed.
			if (!prepared && tickInputs)
			{
#ifdef RTS_EFFECT_STREAM_IMPL
				const bool micro = sortedRun.microQuads && billboard && !isStreak && !isVolume;
				const bool directSpan = sortedRun.directDispatch && billboard && !isStreak && !isVolume;
				const bool heldSpan = sortedRun.held &&
					(!sortedRun.billboardRun || (billboard && !canBatch && !isStreak && !isVolume));
#endif
				const int visible =
#ifdef RTS_EFFECT_STREAM_IMPL
					directSpan ? streamView.compactBillboards(tickInputs, particleCount, points.capacity,
						points.positions, points.sizes, points.colors, points.angles) :
					heldSpan ? heldBatch.compact(streamView, tickInputs, particleCount, points.capacity,
						points.positions, points.sizes, points.colors, points.angles, heldFirst,
						isStreak ? personalities : nullptr) :
					micro ? streamView.compactBillboards(tickInputs, particleCount, points.capacity,
						points.positions, points.sizes, points.colors, points.angles) :
					effectStream ? streamView.compact(tickInputs, particleCount, points.capacity,
						points.positions, points.sizes, points.colors, points.angles, isStreak ? personalities : nullptr) :
#endif
					CompactParticleSpan(tickInputs, particleCount, particleBounds, points.capacity,
						points.positions, points.sizes, points.colors, points.angles, isStreak ? personalities : nullptr);
				if (visible >= 0)
				{
					compacted = true;
					count = visible;
					if (countSpans)
					{
						++m_compactEmitters;
						m_compactInputs += particleCount;
						m_compactVisible += visible;
					}
#ifdef RTS_EFFECT_STREAM_IMPL
					if (streamStats)
					{
						++m_streamSpans;
						m_streamPoints += particleCount;
						if (micro) ++m_pointCounters.microSpans;
						if (static_cast<unsigned>(visible) == particleCount) ++m_streamWhole;
					}
#endif
				}
			}
		}
#endif
		if (!compacted && (prepared || tickInputs))
		{
			const ParticleRenderInput *inputs = prepared ? preparedParticles.input() : tickInputs;
			// Stable compaction keeps the first 512 visible particles, field counts,
			// streak personalities and draw order identical to the reference loop.
			for (unsigned index = 0; index < particleCount && count < MAX_POINTS_PER_GROUP; ++index)
			{
				const ParticleRenderInput &input = inputs[index];
				if (prepared)
				{
					if (!preparedParticles.output()[index].visible)
						continue;
				}
				else if (WWMath::Fabs(input.x - bcX) > (beX + input.size) ||
					WWMath::Fabs(input.y - bcY) > (beY + input.size) ||
					WWMath::Fabs(input.z - bcZ) > (beZ + input.size))
					continue;
				if (isStreak)
					personalities[count] = input.personality;
				points.positions[count].X = input.x;
				points.positions[count].Y = input.y;
				points.positions[count].Z = input.z;
				points.sizes[count] = input.size;
				points.colors[count].X = input.red;
				points.colors[count].Y = input.green;
				points.colors[count].Z = input.blue;
				points.colors[count].W = input.alpha;
				points.angles[count] = prepared ? static_cast<uint8>(preparedParticles.output()[index].angle) :
					static_cast<uint8>(input.angle * 255.0f / (2.0f * PI));
				++count;
#if defined(_WIN64)
				if (count == points.capacity && points.finishSpan(scratch, index + 1 < particleCount))
					break;
#endif
			}
		}

		// A missed, stale or incomplete capture always reads the live list.
		for (Particle *p = (prepared || tickInputs) ? nullptr : sys->getFirstParticle(); p; p = p->m_systemNext)
		{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
			if (p->m_systemNext)
				p->m_systemNext->prefetchForVisit();
#endif
			pos = p->getPosition();
			psize = p->getSize();

			//Cull particle to edges of screen and terrain.
			if (WWMath::Fabs(pos->x - bcX) > (beX + psize))
				continue;

			if (WWMath::Fabs(pos->y - bcY) > (beY + psize))
				continue;

			if (WWMath::Fabs(pos->z - bcZ) > (beZ + psize))
				continue;

			if (isStreak)
				personalities[count] = p->getPersonality();

			points.positions[count].X = pos->x;
			points.positions[count].Y = pos->y;
			points.positions[count].Z = pos->z;

			points.sizes[count] = psize;

			color = p->getColor();
			points.colors[count].X = color->red;
			points.colors[count].Y = color->green;
			points.colors[count].Z = color->blue;
			points.colors[count].W = p->getAlpha();

			points.angles[count] = (uint8)(p->getAngle() * 255.0f / (2.0f * PI));

#if defined(_WIN64)
			if (++count == points.capacity && points.finishSpan(scratch, p->m_systemNext != nullptr))
#else
			if (++count == MAX_POINTS_PER_GROUP)
#endif
				break;
		}

		if ( count == 0 )
		{
#if defined(_WIN64)
			if (pendingSorted)
			{
				preparationTiming.finish();
				rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererParticleSubmit);
				flushPointBatch();
			}
#endif
			continue;	//this system has no particles to render
		}

#ifdef RTS_STREAK_AHEAD_IMPL
		// Save a value ordinal before any pending draw or texture callback.
		// A complete live span fills the arrays in source order. Smaller
		// counts mean culling, which always keeps the original writer.
		const unsigned packedFirst = sortedRun.ahead && tickInputs && !prepared &&
			static_cast<unsigned>(count) == particleCount &&
			sys->m_particleType == ParticleSystemInfo::PARTICLE && billboard && !canBatch &&
			packed->epoch == m_renderPage.epoch() ?
			packed->find(m_renderPage.offsetOf(tickInputs), particleCount) : rts::point::AheadPage::Miss;
#endif

		// All accepted points came from this emitter, including on fallback.
		if (sys->m_isGroundAligned && sys->getPriority() == AREA_EFFECT)
			m_fieldParticleCount += count;
		preparationTiming.finish();
		rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererParticleSubmit);
#if defined(_WIN64)
		// Keep each emitter whole. In particular, a nearly full batch never
		// reduces the next emitter's independent 512-visible-point limit.
		// Growing the sorted VB restarts its offset. Preserve that boundary
		// and each independent allocation near the 16-bit vertex limit.
		const UnsignedInt capturedDepth = isVolume ? sys->getVolumeParticleDepth() : 0;
		const auto probePointTexture = [&](const AsciiString &name) -> TextureClass *
		{
#if defined(RTS_EFFECT_STREAM_IMPL) && (defined(_CPPRTTI) || defined(__cpp_rtti)) && !defined(WWDEBUG) && !defined(ENABLE_WWPROFILE)
			if (pointStream)
			{
				auto *hit = effectBatch ?
					rts::render::TryBatchPointTexture(W3DDisplay::m_assetManager, name.str(),
						streamStats ? &m_foldedTextureNames : nullptr) :
					rts::render::TryPointTexture(W3DDisplay::m_assetManager, name.str());
				if (sortedRun.pointCounters)
				{
					++sortedRun.pointCounters->probes;
					if (hit) ++sortedRun.pointCounters->hits;
				}
				if (hit) return hit;
			}
#else
			(void)name;
#endif
			return nullptr;
		};
		TextureClass *texture = nullptr;
		// Resolve the common native hit without building the virtual
		// lookup's closure. Admission and ref ownership remain per emitter.
		{
			const bool flushFirst = stage && (count > MAX_POINTS_PER_GROUP - pendingPointCount ||
				(pendingSorted && !DynamicVBAccessClass::Can_Append_Sorted_Vertices(
					4U * (pendingPointCount + count))));
#if defined(RTS_EFFECT_STREAM_IMPL) && (defined(_CPPRTTI) || defined(__cpp_rtti))
			// The complete synchronous span was written directly to the
			// current prefix or its unused tail. Keep every capacity boundary.
			const bool dispatchProbe = sortedRun.directDispatch && compacted && !flushFirst &&
				(!stage || pendingSorted) && !canBatch && !isStreak && !isVolume &&
				m_pointGroup && shader && billboard && sys->m_particleType == ParticleSystemInfo::PARTICLE;
			if (dispatchProbe)
			{
				texture = rts::render::PeekBatchPointTexture(W3DDisplay::m_assetManager, textureName.str(),
					streamStats ? &m_foldedTextureNames : nullptr);
				if (sortedRun.pointCounters)
				{
					++sortedRun.pointCounters->probes;
					if (texture) ++sortedRun.pointCounters->hits;
				}
				const auto result = rts::point::DispatchBillboard(*m_pointGroup, rinfo, sortedRun,
					emitter, texture, shader, count, stage, hasMatchingNext);
				if (result == rts::point::DispatchResult::Appended)
				{
					pendingPointCount += count;
					if (sortedRun.billboardCounters) ++sortedRun.billboardCounters->directAppends;
					if (pendingPointCount == MAX_POINTS_PER_GROUP || !hasMatchingNext())
					{
						flushPointBatch();
						if (renderSerial != m_resetSerial) return;
					}
					m_onScreenParticleCount += count;
					continue;
				}
				if (result == rts::point::DispatchResult::Submitted)
				{
					++m_sortedBatches;
					if (renderSerial != m_resetSerial) return;
					if (sortedRun.billboardCounters) ++sortedRun.billboardCounters->directEmitters;
					m_onScreenParticleCount += count;
					continue;
				}
			}
#endif
			const bool probed = sortedRun.microQuads && !flushFirst;
			if (probed) texture = probePointTexture(textureName);
			bool calledOut = false;
			if (!texture)
			{
				const auto lookup = [&](const AsciiString &name) -> TextureClass *
				{
#if defined(RTS_EFFECT_STREAM_IMPL) && (defined(_CPPRTTI) || defined(__cpp_rtti))
					if (!dispatchProbe)
#endif
					{
						if (!probed)
						{
							if (auto *hit = probePointTexture(name)) return hit;
						}
					}
					// Get_Texture is virtual. Keep even its argument alive if an
					// override deletes the source system before using the name.
					calledOut = true;
					const AsciiString retained(name);
					return W3DDisplay::m_assetManager->Get_Texture(retained.str());
				};
				if (flushFirst)
				{
					// Points are already captured. Keep their lookup even when the
					// preceding draw removes the emitter or reuses its address.
					const AsciiString captured(textureName);
					flushPointBatch();
					if (renderSerial != m_resetSerial) return;
					calledOut = true;
					texture = lookup(it.stillCurrent() ? textureName : captured);
				}
				else
					texture = lookup(textureName);
			}
			if (stage && pendingPointCount && renderSerial == m_resetSerial)
			{
				bool append = texture && texture == m_pointGroup->Peek_Texture() && texture->Is_Initialized();
				if (append && calledOut)
				{
					// Even a same-texture override can publish a different material
					// or consume VB space. Check capacity last, after owner readiness.
					append = canCombineParticleEmitters(texture) && renderSerial == m_resetSerial &&
						texture == m_pointGroup->Peek_Texture() && texture->Is_Initialized() &&
						m_pointGroup->Get_Shader().Get_Bits() == pendingShader->Get_Bits() &&
						m_pointGroup->Get_Billboard() == pendingBillboard &&
						(pendingSorted == !immediate()) &&
						(!pendingSorted || DynamicVBAccessClass::Can_Append_Sorted_Vertices(
							4U * (pendingPointCount + count)));
				}
				if (!append && renderSerial == m_resetSerial)
				{
					flushPointBatch();
					calledOut = true;
				}
			}
			if (renderSerial != m_resetSerial)
			{
				if (texture) texture->Release_Ref();
				texture = nullptr;
				return;
			}
			if (calledOut) canBatch = immediate();
		}
		if (stage)
		{
			points.copyTo(batch.tail(pendingPointCount), count);
			if (pendingPointCount != 0)
			{
				// The check above proved the batch still owns this exact texture.
				texture->Release_Ref();
#ifdef RTS_STREAK_AHEAD_IMPL
				if (pendingSorted && sortedRun.ahead) pointBatch.append(packedFirst, count);
				if (pendingSorted && sortedRun.held) heldBatch.append(heldFirst, count);
#endif
				pendingPointCount += count;
				if (pendingPointCount == MAX_POINTS_PER_GROUP || (pendingSorted && !hasMatchingNext())) {
					flushPointBatch();
					if (renderSerial != m_resetSerial) return;
				}
				m_onScreenParticleCount += count;
				continue;
			}
			// A flushed batch left this emitter at offset zero. Use
			// its own texture and the ordinary setup below.
		}

		const bool sortedBillboard = m_pointGroup && !isStreak && !isVolume &&
			billboard && shader && !canBatch && texture && texture->Is_Initialized();
#ifdef RTS_STREAK_AHEAD_IMPL
		if (sortedBillboard && sortedRun.ahead) pointBatch.start(packedFirst, count);
		if (sortedBillboard && sortedRun.held) heldBatch.start(heldFirst, count);
#endif
		// A different initialized texture can share the material and shader.
		// Its own Apply, current sampler check and resource admission are mandatory.
		if (!sortedBillboard)
		{
			sortedRun.ready = false;
			sortedRun.afterStreak = false;
		}
#else
		TextureClass *texture = W3DDisplay::m_assetManager->Get_Texture(textureName.str());
#endif
		if (m_streakLine && isStreak && count >= 2)
		{
			m_streakLine->Reset_Line();

			m_streakLine->Set_Texture( texture );
			if (texture) texture->Release_Ref(); // held by streakline
#if defined(_WIN64)
			if (renderSerial != m_resetSerial) return;
#endif
			if (shader)
				m_streakLine->Set_Shader(*shader);

			// Preserve the line's owned arrays before editing the shared color buffer.
#ifdef RTS_STREAK_AHEAD_IMPL
			if (lane.quadStream && m_streakLine->Try_Set_Particle_Points(count,
				batchPositions, batchSizes, batchColors, personalities))
			{
				if (lane.streamStats) ++lane.streamStats->arrays;
			}
			else
#endif
				m_streakLine->Set_LocsWidthsColors(count, m_posBuffer->Get_Array(),
					m_sizeBuffer->Get_Array(), m_RGBABuffer->Get_Array(), personalities);

			//WWASSERT( m_streakLine->Get_Num_Points() == count );

			// This is the happy place for this!
			batchColors[0].X = 0;//eliminates the scissor edge on the trailing edge of the streak
			batchColors[0].Y = 0;
			batchColors[0].Z = 0;
			batchColors[0].W = 0;


			//RENDER STREAK!
#ifdef RTS_STREAK_AHEAD_IMPL
			// All points must have survived the actual bounds test in order.
			if (streakSpan && static_cast<unsigned>(count) == streakSpan->count)
			{
				++m_streakAhead->candidates;
				const rts::streak::AheadCandidate candidate = { *ahead, *streakSpan, m_renderPage,
					m_streakAhead->phase, m_streakAhead->hits };
				m_streakLine->Render_Particle_Line(rinfo, sortedRun.lane, &candidate);
			}
			else
#endif
#if defined(_WIN64)
			if (sortedRun.lane)
				m_streakLine->Render_Particle_Line(rinfo, sortedRun.lane);
			else
#endif
				m_streakLine->Render( rinfo );
#if defined(_WIN64)
			// The streak also uses PRELIT_DIFFUSE. Only suggest a fresh
			// material check on the next sorted point batch. A failed streak
			// or a texture callback need not have left any matching state.
			sortedRun.afterStreak = fastPath;
#endif

		}
		else
		{

			WWASSERT( m_pointGroup );

			if ( m_pointGroup ) // this catches the particle and volumeparticle cases
			{
				// render all the systems' particles
#if defined(_WIN64)
#ifdef RTS_EFFECT_STREAM_IMPL
				// A possible adjacent merge always keeps its original deferral
				// and capacity checks. The descriptor lives for this call only.
				if (sortedBillboard && sortedRun.compactEmitters && sortedRun.ready &&
					!sortedRun.afterStreak && !hasMatchingNext() &&
					m_pointGroup->Try_Render_Particle_Emitter(rinfo, sortedRun,
						{texture, shader, m_posBuffer, m_RGBABuffer, m_sizeBuffer, m_angleBuffer, count}))
				{
					++m_sortedBatches;
					if (renderSerial != m_resetSerial) return;
					m_onScreenParticleCount += count;
					continue;
				}
#endif
				m_pointGroup->Set_Particle_Quads(texture, shader, billboard);
				// An empty name after a callback has no lookup reference.
				if (texture) texture->Release_Ref();
				if (renderSerial != m_resetSerial) return;
				// Immediate and sorted draws both skip a virtual Apply when combined.
				// Preserve each boundary for derived textures or mapped materials.
				const bool defer = count < MAX_POINTS_PER_GROUP &&
					(canBatch || (sortedBillboard && hasMatchingNext())) &&
					canCombineParticleEmitters(texture) && it.stillCurrent();
				if (renderSerial != m_resetSerial) return;
				if (defer)
				{
					pendingPointCount = count;
					pendingSorted = sortedBillboard;
					pendingShader = shader;
					// Identical storage already has an owning reference.
					if (pendingTextureName.str() != textureName.str())
						pendingTextureName = textureName;
					pendingBillboard = billboard;
					m_onScreenParticleCount += count;
					continue;
				}
				if (sortedBillboard)
				{
					renderSortedBatch(count);
					if (renderSerial != m_resetSerial) return;
					m_onScreenParticleCount += count;
					continue;
				}
#else
				m_pointGroup->Set_Texture( texture );
				texture->Release_Ref();//release reference since it's held by pointGroup
				m_pointGroup->Set_Flag( PointGroupClass::TRANSFORM, true );	// transform to screen space

				if (shader)
					m_pointGroup->Set_Shader(*shader);

				/// @todo Use both QUADS and TRIS for particles
				m_pointGroup->Set_Point_Mode( PointGroupClass::QUADS );
#endif
				m_pointGroup->Set_Arrays(m_posBuffer, m_RGBABuffer, nullptr, m_sizeBuffer,
					m_angleBuffer, nullptr, count);
#if !defined(_WIN64)
				m_pointGroup->Set_Billboard(billboard);

				/// @todo Support animated texture particles
				/// @todo lorenzen sez: unimplemented code wastes cpu cycles
				m_pointGroup->Set_Point_Frame( 0 );
#endif

#if defined(_WIN64)
				// Texture and array replacement can release the emitter. Use the
				// captured depth only for an already prepared, removed volume.
				const UnsignedInt volumeParticleDepth = isVolume && it.stillCurrent() ?
					sys->getVolumeParticleDepth() : capturedDepth;
#else
				const UnsignedInt volumeParticleDepth = sys->getVolumeParticleDepth();
#endif
				if (isVolume && volumeParticleDepth > DEFAULT_VOLUME_PARTICLE_DEPTH)
					m_pointGroup->RenderVolumeParticle(rinfo, volumeParticleDepth);
				else
					m_pointGroup->Render(rinfo);

			}
		}


#if defined(_WIN64)
		if (renderSerial != m_resetSerial) return;
#endif
		m_onScreenParticleCount += count;

	/*
		// draw the wind vector for this particle system on the screen
		UnsignedInt width = TheDisplay->getWidth();
		UnsignedInt height = TheDisplay->getHeight();
		Coord3D worldStart, worldEnd;
		ICoord2D pixelStart, pixelEnd;
		sys->getPosition( &worldStart );
		worldEnd.x = Cos( sys->getWindAngle() ) * 50.0f + worldStart.x;
		worldEnd.y = Sin( sys->getWindAngle() ) * 50.0f + worldStart.y;
		worldEnd.z = worldStart.z;
		TheTacticalView->worldToScreen( &worldStart, &pixelStart );
		TheTacticalView->worldToScreen( &worldEnd, &pixelEnd );
		Color colorStart = GameMakeColor( 255, 255, 255, 255 );
		Color colorEnd = GameMakeColor( 255, 128, 128, 255 );
		TheDisplay->drawLine( pixelStart.x, pixelStart.y, pixelEnd.x, pixelEnd.y, 1.0f, colorStart, colorEnd );
	*/


	}

#if defined(_WIN64)
	// A reset clears every registration, so there may be no next loop iteration.
	if (renderSerial != m_resetSerial) return;
	if (pendingPointCount != 0)
	{
		rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererParticleSubmit);
		flushPointBatch();
		if (renderSerial != m_resetSerial) return;
	}
	if (fastPath)
	{
		++m_particleFrames;
		m_materialResumeAttempts += sortedRun.resumeAttempts;
		m_streamSubmissionsAccepted += sortedRun.streamAccepted;
		if (sortedRun.lane)
		{
			m_laneStreaks += sortedRun.lane->streaks;
			m_laneMaterials += sortedRun.lane->materialHits;
			m_laneStreakShaders += sortedRun.lane->streakShaderHits;
			m_lanePointShaders += sortedRun.lane->pointShaderHits;
		}
	}
#endif

	TheParticleSystemManager->setOnScreenParticleCount(m_onScreenParticleCount);

	//Draw any particles belonging to weather effects
	if (TheSnowManager)
	{
		((W3DSnowManager *)TheSnowManager)->render(rinfo);
	}

	//Now process screen smudges which are particles that distort the background behind them.
	if(TheSmudgeManager)
	{
		((W3DSmudgeManager *)TheSmudgeManager)->render(rinfo);
	}
}
