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

// FILE: W3DScene.cpp /////////////////////////////////////////////////////////
//
// Scene manger for display using W3DDispaly.  A scene manager can customize
// the rendering process, culling, material passes ...
//
// Author: Colin Day, April 2001
//
///////////////////////////////////////////////////////////////////////////////

// SYSTEM INCLUDES ////////////////////////////////////////////////////////////
#include <stdlib.h>
#include "Lib/NativePerformance.h"
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#define RTS_ZH_PLAYER_VISIT
#include "Lib/ShadowAheadDiagnostics.h"
#include "Shadow/ShadowOverlapWindow.h"
#include "WW3D2/NativePlayerVisit.h"
#include "WW3D2/NativeMeshSchedule.h"
#include <cstdio>
#include <memory>
#include <new>
#include <process.h>
#endif

// USER INCLUDES //////////////////////////////////////////////////////////////
#include "Lib/BaseType.h"
#include "Lib/FrameTimingDiagnostics.h"
#include "Lib/ProducerCpuPhaseDiagnostics.h"
#include "Common/GameUtility.h"
#include "Common/GlobalData.h"
#include "Common/PerfTimer.h"
#include "Common/Player.h"
#include "Common/PlayerList.h"
#include "GameLogic/Object.h"
#include "GameLogic/GameLogic.h"
#include "GameClient/Drawable.h"
#include "GameClient/ParticleSys.h"
#include "GameClient/Color.h"
#include "GameClient/View.h"
#include "W3DDevice/GameClient/HeightMap.h"
#include "W3DDevice/GameClient/W3DScene.h"
#include "W3DDevice/GameClient/NativeLightPrefix.h"
#include "W3DDevice/GameClient/W3DDynamicLight.h"
#include "W3DDevice/GameClient/W3DShadow.h"
#include "W3DDevice/GameClient/W3DStatusCircle.h"
#include "W3DDevice/GameClient/W3DCustomScene.h"
#include "W3DDevice/GameClient/W3DShroud.h"
#include "Renderer/RenderGameClient.h"
#include "WW3D2/camera.h"
#include "WW3D2/light.h"
#include "WW3D2/matpass.h"
#include "WW3D2/shader.h"
#include "WW3D2/colorspace.h"
#if defined(RTS_ZH_PLAYER_VISIT) && (defined(_CPPRTTI) || defined(__cpp_rtti))
#define RTS_ZH_POSE_PAGE
#include "WW3D2/hlod.h"
#include "WW3D2/NativePosePage.h"
#include "LocalMotionScene.h"
#include <optional>
#include <typeinfo>
#endif

#include "WW3D2/shdlib.h"

///////////////////////////////////////////////////////////////////////////////
// DEFINITIONS ////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////
///@todo: Remove these globals since we no longer need W3D to call them for us.
extern void PrepareShadows();
extern void DoTrees(RenderInfoClass & rinfo);
extern void DoShadows(RenderInfoClass & rinfo, Bool stencilPass);
extern void DoParticles(RenderInfoClass & rinfo);

namespace
{

#if defined(RTS_ZH_PLAYER_VISIT)
// Sample whole logic ticks so every selected repeat has an immediate
// predecessor. Keep all file I/O outside the render loop.
struct SceneMeshSchedule : rts::mesh_schedule::Probe
{
	static constexpr unsigned capacity = 2048;
	rts::mesh_schedule::Row rows[capacity];
	unsigned long long passes = 0, samples = 0;
	unsigned lastFrame = 0;
	bool busy = false;
	long long frequency;
	char path[MAX_PATH + 96];

	static void *operator new(size_t bytes, const std::nothrow_t &) noexcept { return std::malloc(bytes); }
	static void operator delete(void *p) noexcept { std::free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }

	explicit SceneMeshSchedule(const rts::producer_cpu::State &state) : frequency(state.frequency)
	{
		std::snprintf(path, sizeof(path), "%s\\mesh-schedule-%lu-%lu.csv",
			state.directory, GetCurrentProcessId(), state.owner);
		clock = []() -> long long {
			LARGE_INTEGER now;
			return QueryPerformanceCounter(&now) ? now.QuadPart : -1;
		};
	}

	~SceneMeshSchedule()
	{
		if (!samples) return;
		FILE *file = std::fopen(path, "wx");
		if (!file) { OutputDebugStringA("Mesh schedule CSV could not be created.\n"); return; }
		std::fprintf(file, "ordinal,frame,repeat,valid,begin_qpc,end_qpc,qpc_frequency,empty_pair_qpc,prepare_qpc,"
			"categories_qpc,matched_category_envelope_qpc,complete_run_qpc,hit_run_qpc,comparison_qpc,"
			"flushes,categories,skin_categories,linked_categories,no_run_categories,matched_categories,"
			"attempts,blocked,world_only,declined,split_draws,complete_runs,complete_draws,"
			"hits,hit_draws,cold,collisions,size_miss,geometry_miss,unavailable,total_passes,overwritten\n");
		const auto first = samples > capacity ? samples - capacity : 0;
		for (auto i = first; i < samples; ++i) {
			const auto &r = rows[i % capacity];
			std::fprintf(file, "%llu,%u,%u,%u,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld,"
				"%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%llu,%llu\n",
				i, r.frame, r.repeat, unsigned(r.valid), r.begin, r.end, frequency, r.emptyPair, r.prepareQpc,
				r.categoriesQpc, r.envelopeQpc, r.completeQpc, r.hitQpc, r.compareQpc,
				r.flushes, r.categories, r.skins, r.linked, r.noRun, r.envelopes,
				r.attempts, r.blocked, r.world, r.declined, r.splitDraws, r.complete, r.draws,
				r.hits, r.hitDraws, r.cold, r.collisions, r.differentSize, r.differentRows, r.unavailable, passes, first);
		}
		const bool failed = std::ferror(file) != 0;
		if (std::fclose(file) || failed) OutputDebugStringA("Mesh schedule CSV write failed.\n");
	}
};

struct ScheduleWindow
{
	SceneMeshSchedule *probe = nullptr;
	static bool Enabled()
	{
		static const bool enabled = rts::performance::IsOne(std::getenv("RTS_MESH_SCHEDULE"));
		return enabled;
	}
	void Start()
	{
		auto *session = rts::producer_cpu::Selected();
		if (!session || session->hitchTrace || !rts::performance::UseNativeDefaults()) return;
		static thread_local std::unique_ptr<SceneMeshSchedule> trace(new(std::nothrow) SceneMeshSchedule(*session));
		if (!trace) return;
		if (trace->busy) { trace->row->valid = false; return; }
		const auto frame = session->frame;
		const bool repeat = trace->passes && trace->lastFrame == frame;
		++trace->passes;
		trace->lastFrame = frame;
		if (((frame + 1U) * 2654435761U) >> 29) return;
		probe = trace.get();
		probe->busy = true;
		probe->Begin(probe->rows[probe->samples++ % SceneMeshSchedule::capacity], frame, repeat);
	}
	~ScheduleWindow() { Finish(); }
	void Finish()
	{
		if (probe) {
			probe->Finish();
			probe->busy = false;
			probe = nullptr;
		}
	}
};

struct SceneShadowAhead : rts::ShadowAheadProbe
{
	rts::ShadowOverlapWindow::Counts overlap[2];
	static void *operator new(size_t bytes, const std::nothrow_t &) noexcept { return std::malloc(bytes); }
	static void operator delete(void *p) noexcept { std::free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }

	long long frequency = 0;
	~SceneShadowAhead()
	{
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!dir || !*dir || !rows[0].displays) return;
		char path[1024];
		const int n = std::snprintf(path, sizeof(path), "%s\\shadow-ahead-%d.csv", dir, _getpid());
		if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
		if (FILE *out = std::fopen(path, "wx")) {
			std::fprintf(out, "display,qpc_frequency,displays,candidates,over_budget,groups,projected_classifications,"
				"captured,geometry_matches,exact_matches,lead_samples,lead_qpc,work_samples,inverse_through_classify_qpc\n");
			for (int i = 0; i < 2; ++i) {
				const auto &r = rows[i];
				std::fprintf(out, "%s,%lld,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
					i ? "repeat" : "first", frequency, r.displays, r.candidates, r.full, r.groups,
					r.classified, r.captured, r.geometry, r.exact, r.timed, r.lead, r.samples, r.ticks);
			}
			std::fclose(out);
		}
		if (!overlap[0].groups && !overlap[1].groups) return;
		const int m = std::snprintf(path, sizeof(path), "%s\\shadow-overlap-%d.csv", dir, _getpid());
		if (m <= 0 || static_cast<size_t>(m) >= sizeof(path)) return;
		if (FILE *out = std::fopen(path, "wx")) {
			std::fprintf(out, "display,displays,candidates,groups,submitted,matched,late,projected,transformed,classified,"
				"box_checks,box_mismatches,light_checks,light_mismatches,mask_checks,mask_mismatches\n");
			for (int i = 0; i < 2; ++i) {
				const auto &r = overlap[i];
				std::fprintf(out, "%s,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
					i ? "repeat" : "first", rows[i].displays, r.candidates, r.groups, r.submitted,
					r.matched, r.late, r.projected, r.transformed, r.classified,
					r.boxes, r.badBoxes, r.lights, r.badLights, r.masks, r.badMasks);
			}
			std::fclose(out);
		}
	}
};

struct ShadowAheadWindow
{
	using Probe = rts::ShadowAheadProbe;
	inline static thread_local unsigned depth = 0;
	Probe *previous = Probe::active;
	rts::ShadowOverlapWindow overlap;
	explicit ShadowAheadWindow(bool primary) : overlap(primary && depth == 0)
	{
		Probe::active = nullptr;
		auto *session = rts::producer_cpu::Selected();
		if (++depth != 1 || !primary || !session || session->hitchTrace || !rts::performance::UseNativeDefaults()) return;
		static const bool enabled = rts::performance::IsOne(std::getenv("RTS_SHADOW_AHEAD"));
		if (!enabled) return;
		static thread_local std::unique_ptr<SceneShadowAhead> trace(new(std::nothrow) SceneShadowAhead);
		if (!trace) return;
		trace->frequency = session->frequency;
		trace->Begin(session->frame);
		Probe::active = trace.get();
		overlap.stats = &trace->overlap[trace->row == &trace->rows[1]];
	}
	~ShadowAheadWindow() { Probe::active = previous; --depth; }
};

struct ScenePlayerVisit
{
	// The TLS destructor may run after the game memory manager has stopped.
	static void *operator new(size_t bytes, const std::nothrow_t &) noexcept { return std::malloc(bytes); }
	static void operator delete(void *p) noexcept { std::free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }

	rts::render::PlayerVisitTable table{rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(std::getenv("RTS_VISIT_TAIL"))};
	const bool diagnostics = [] {
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		return dir && *dir;
	}();
	unsigned long long gathers = 0, matches = 0, objects = 0, leaves = 0;

	static ScenePlayerVisit *current()
	{
		if (!rts::render::PlayerVisitEnabled()) return nullptr;
		static thread_local std::unique_ptr<ScenePlayerVisit> stream(new(std::nothrow) ScenePlayerVisit);
		return stream.get();
	}

	~ScenePlayerVisit()
	{
		if (!diagnostics) return;
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!dir || !*dir) return;
		char path[1024];
		const int n = std::snprintf(path, sizeof(path), "%s\\player-visit-%d.csv", dir, _getpid());
		if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
		if (FILE *output = std::fopen(path, "wx")) {
			std::fprintf(output, "gather_hints,prior_matches,player_hints,mesh_hints\n%llu,%llu,%llu,%llu\n",
				gathers, matches, objects, leaves);
			std::fclose(output);
		}
	}
};
#endif

#if defined(RTS_ZH_LIGHT_PREFIX)
const bool useLightPrefix = rts::performance::IsOne(std::getenv("RTS_LIGHT_PREFIX"));

struct SceneLightPrefixes
{
	rts::render::SceneLightEnvironment::Prefix regular, infantry;
	unsigned long long hits = 0, evaluated = 0, declined = 0;

	~SceneLightPrefixes()
	{
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!dir || !*dir) return;
		char path[1024];
		const int n = std::snprintf(path, sizeof(path), "%s\\light-prefix-%d-%lu.csv",
			dir, _getpid(), GetCurrentThreadId());
		if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
		if (FILE *output = std::fopen(path, "wx")) {
			std::fprintf(output, "hits,evaluated,declined\n%llu,%llu,%llu\n", hits, evaluated, declined);
			std::fclose(output);
		}
	}
};

bool AddLightPrefix(rts::render::SceneLightEnvironment &environment, LightClass **lights, int count, bool infantry)
{
	static thread_local SceneLightPrefixes cache;
	using Result = rts::render::SceneLightEnvironment::Result;
	const Result result = environment.addPrefix(infantry ? cache.infantry : cache.regular, lights, count);
	if (result == Result::Declined) {
		++cache.declined;
		return false;
	}
	if (result == Result::Hit) ++cache.hits;
	else ++cache.evaluated;
	return true;
}
#endif

#if defined(_WIN64) && (defined(_CPPRTTI) || defined(__cpp_rtti))
const bool indexSceneLights = []() {
	char value[2];
	return GetEnvironmentVariableA("RTS_SCENE_LIGHT_INDEX", value, sizeof(value)) != 1 || value[0] != '0';
}();
#endif

#if defined(RTS_ZH_SCENE_REUSE)
struct SceneReuseCounts : rts::SceneDynamicLights<W3DDynamicLight>::Counts
{
	static SceneReuseCounts *current()
	{
		static const bool trace = [] {
			const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
			return dir && *dir;
		}();
		if (!trace) return nullptr;
		static thread_local SceneReuseCounts counts;
		return &counts;
	}

	~SceneReuseCounts()
	{
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!dir || !*dir || !visits) return;
		char path[1024];
		const int n = std::snprintf(path, sizeof(path), "%s\\scene-reuse-%d-%lu.csv",
			dir, _getpid(), GetCurrentThreadId());
		if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
		if (FILE *file = std::fopen(path, "wx")) {
			std::fprintf(file, "visits,rebuilds,total_slots,disabled_slots,empty_visits\n%llu,%llu,%llu,%llu,%llu\n",
				visits, rebuilds, slots, skipped, empty);
			std::fclose(file);
		}
	}
};
#endif

void PublishSceneFogState(SceneClass &scene)
{
	rts::render::LegacyFogConstants fog;
	fog.enabled = scene.Get_Fog_Enable();
	const Vector3 &color = scene.Get_Fog_Color();
	fog.color = rts::render::RenderFloat4(color.X, color.Y, color.Z, 1.0f);
	scene.Get_Fog_Range(&fog.start, &fog.end);
	fog.density = 1.0f;
	(void)rts::render::SetGameFogState(fog);
	rts::render::TrackLegacyFog(fog);
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_FOG_ENABLE, fog.enabled ? TRUE : FALSE);
	ShaderClass::Invalidate();
}

void PublishSceneAmbient(const Vector3 &ambient)
{
	rts::render::GameRenderColor color;
	color.red = ambient.X;
	color.green = ambient.Y;
	color.blue = ambient.Z;
	color.alpha = 0.0f;
	rts::render::SetGameAmbientColor(color);
	rts::render::TrackLegacyGlobalAmbient(
		rts::render::RenderFloat4(ambient.X, ambient.Y, ambient.Z, 0.0f));
}

}

// No texturing, no zbuffer reading/writing, primary gradient, no
// blending, no fogging - mostly for use in solid-colored opaque objects.
#define SC_PLAYER_COLOR ( SHADE_CNST(ShaderClass::PASS_ALWAYS, ShaderClass::DEPTH_WRITE_DISABLE, ShaderClass::COLOR_WRITE_ENABLE, \
	ShaderClass::SRCBLEND_ONE, ShaderClass::DSTBLEND_ZERO, ShaderClass::FOG_DISABLE, ShaderClass::GRADIENT_MODULATE, ShaderClass::SECONDARY_GRADIENT_DISABLE, \
	ShaderClass::TEXTURING_DISABLE, ShaderClass::ALPHATEST_DISABLE, ShaderClass::CULL_MODE_ENABLE, \
	ShaderClass::DETAILCOLOR_DISABLE, ShaderClass::DETAILALPHA_DISABLE) )
static ShaderClass PlayerColorShader(SC_PLAYER_COLOR);

//=============================================================================
// RTS3DScene::RTS3DScene
//=============================================================================
/** */
//=============================================================================
RTS3DScene::RTS3DScene()
{
	setName("RTS3DScene");
	m_drawTerrainOnly = false;
	m_numGlobalLights=0;
	Int i=0;
	for (; i<LightEnvironmentClass::MAX_LIGHTS; i++)
	{
		m_globalLight[i]=nullptr;
		m_infantryLight[i]=NEW_REF( LightClass, (LightClass::DIRECTIONAL) );
	}

	m_scratchLight = NEW_REF( LightClass, (LightClass::DIRECTIONAL) );
//	REF_PTR_SET(m_globalLight[lightIndex], pLight);

#if ENABLE_CONFIGURABLE_SHROUD
	if (TheGlobalData->m_shroudOn)
		m_shroudMaterialPass = NEW_REF(W3DShroudMaterialPassClass,());
	else
		m_shroudMaterialPass = nullptr;
#else
	m_shroudMaterialPass = NEW_REF(W3DShroudMaterialPassClass,());
#endif

	m_maskMaterialPass = NEW_REF(W3DMaskMaterialPassClass,());
	m_customPassMode = SCENE_PASS_DEFAULT;

	m_heatVisionMaterialPass = NEW_REF(MaterialPassClass,());
	m_heatVisionOnlyPass = NEW_REF(MaterialPassClass,());
	VertexMaterialClass *heatVisionMtl = NEW_REF(VertexMaterialClass,());
	heatVisionMtl->Set_Lighting(true);
	heatVisionMtl->Set_Ambient(0,0,0);
	heatVisionMtl->Set_Diffuse(0.02f,0.01f,0.00f);
	heatVisionMtl->Set_Emissive(0.5f,0.2f,0.0f);
	m_heatVisionMaterialPass->Set_Material(heatVisionMtl);
	ShaderClass heatVisionShader=ShaderClass::_PresetAdditiveSolidShader;
	heatVisionShader.Set_Depth_Compare(ShaderClass::PASS_EQUAL);
	m_heatVisionMaterialPass->Set_Shader(heatVisionShader);
	heatVisionMtl->Release_Ref();
	heatVisionShader.Set_Depth_Compare(ShaderClass::PASS_LEQUAL);
	heatVisionShader.Set_Depth_Mask(ShaderClass::DEPTH_WRITE_DISABLE);
	m_heatVisionOnlyPass->Set_Material(heatVisionMtl);
	m_heatVisionOnlyPass->Set_Shader(heatVisionShader);


//	VertexMaterialClass *frenzyMtl = NEW_REF(VertexMaterialClass,());
//	frenzyMtl->Set_Lighting(TRUE);
//	frenzyMtl->Set_Ambient(  0, 0, 0 );
//	frenzyMtl->Set_Diffuse(  1.0f, 0.0f, 0.0f );
//	frenzyMtl->Set_Emissive( 1.0f, 0.0f, 0.0f );
//	m_frenzyMaterialPass = NEW_REF(MaterialPassClass,());
//	m_frenzyMaterialPass->Set_Material(frenzyMtl);
//	frenzyMtl->Release_Ref();
//	ShaderClass frenzyShader=ShaderClass::_PresetMultiplicativeShader;
//	frenzyShader.Set_Depth_Compare(ShaderClass::PASS_EQUAL);
//	frenzyShader.Set_Depth_Mask(ShaderClass::DEPTH_WRITE_DISABLE);
//	m_frenzyMaterialPass->Set_Shader(frenzyShader);


	//Allocate memory to hold queue of visible render objects that need to be drawn last
	//because they are forced translucent.
	m_translucentObjectsCount = 0;
	if (TheGlobalData->m_maxVisibleTranslucentObjects > 0)
		m_translucentObjectsBuffer = NEW RenderObjClass* [TheGlobalData->m_maxVisibleTranslucentObjects];
	else
		m_translucentObjectsBuffer = nullptr;

	m_numPotentialOccluders=0;
	m_numPotentialOccludees=0;
	m_numNonOccluderOrOccludee=0;
	m_occludedObjectsCount=0;

	if (TheGlobalData->m_maxVisibleOccluderObjects > 0)
		m_potentialOccluders = NEW RenderObjClass* [TheGlobalData->m_maxVisibleOccluderObjects];
	else
		m_potentialOccluders = nullptr;

	if (TheGlobalData->m_maxVisibleOccludeeObjects > 0)
		m_potentialOccludees = NEW RenderObjClass* [TheGlobalData->m_maxVisibleOccludeeObjects];
	else
		m_potentialOccludees = nullptr;

	if (TheGlobalData->m_maxVisibleNonOccluderOrOccludeeObjects > 0)
		m_nonOccludersOrOccludees = NEW RenderObjClass* [TheGlobalData->m_maxVisibleNonOccluderOrOccludeeObjects];
	else
		m_nonOccludersOrOccludees = nullptr;

	//Modify the shader to make occlusion transparent
	ShaderClass shader = PlayerColorShader;
	shader.Set_Src_Blend_Func(ShaderClass::SRCBLEND_SRC_ALPHA);
	shader.Set_Dst_Blend_Func(ShaderClass::DSTBLEND_ONE_MINUS_SRC_ALPHA);

#ifdef USE_NON_STENCIL_OCCLUSION
	for (i=0; i<MAX_PLAYER_COUNT; i++)
	{
		m_occludedMaterialPass[i]=NEW_REF(MaterialPassClass,());
		VertexMaterialClass * vmtl = NEW_REF(VertexMaterialClass,());
		vmtl->Set_Lighting(true);
		vmtl->Set_Ambient(0,0,0);	//we're only using emissive so kill all other lights.
		vmtl->Set_Diffuse(0,0,0);
		m_occludedMaterialPass[i]->Set_Material(vmtl);
		m_occludedMaterialPass[i]->Set_Shader(shader);
		vmtl->Release_Ref();	//material pass is holding the pointer so release ref.
	}
#else
	for (i=0; i<MAX_PLAYER_COUNT; i++)
		m_occludedMaterialPass[i]=nullptr;
#endif

}

//=============================================================================
// RTS3DScene::~RTS3DScene
//=============================================================================
/** */
//=============================================================================
RTS3DScene::~RTS3DScene()
{
	Int i=0;
	for (; i<LightEnvironmentClass::MAX_LIGHTS; i++)
	{
		REF_PTR_RELEASE(m_globalLight[i]);
		REF_PTR_RELEASE(m_infantryLight[i]);
	}

	REF_PTR_RELEASE(m_scratchLight);

	REF_PTR_RELEASE(m_shroudMaterialPass);

	REF_PTR_RELEASE(m_maskMaterialPass);

	REF_PTR_RELEASE(m_heatVisionMaterialPass);

	REF_PTR_RELEASE(m_heatVisionOnlyPass);

	delete [] m_translucentObjectsBuffer;
	delete [] m_nonOccludersOrOccludees;
	delete [] m_potentialOccludees;
	delete [] m_potentialOccluders;

	for (i=0; i<MAX_PLAYER_COUNT; i++)
	{
		REF_PTR_RELEASE(m_occludedMaterialPass[i]);
	}
}


void	RTS3DScene::setGlobalLight(LightClass *pLight, Int lightIndex)
{
	if (m_numGlobalLights < (lightIndex+1))
		m_numGlobalLights=(lightIndex+1);
	REF_PTR_SET(m_globalLight[lightIndex], pLight);
}

/**Find all objects which need to be drawn in a special way because they are occluded by other
objects.
@todo:  Need some kind of scene subdivision or find way to use Partition manger to speed up the ray
intersection tests.  Maybe truncate the ray to terrain length before using it?
*/
void RTS3DScene::flagOccludedObjects(CameraClass * camera)
{
	Vector3 camPosition=camera->Get_Position();

	//Find which objects are actually occluded
	RenderObjClass **occludee=m_potentialOccludees;
	LineSegClass lineseg;
	CastResultStruct result;
	Bool hit=FALSE;
	Vector3 newEndPoint;
	result.ComputeContactPoint=false;
	RayCollisionTestClass raytest(lineseg,&result,COLL_TYPE_ALL,false,false);
	raytest.CollisionType=COLL_TYPE_ALL;

	m_occludedObjectsCount=0;

	for (Int i=0; i<m_numPotentialOccludees; i++,occludee++)
	{
		raytest.Ray.Set(camPosition,(*occludee)->Get_Position());

		RenderObjClass **occluder=m_potentialOccluders;

		//Check this object against all other possible blocking objects
		for (Int j=0; j<m_numPotentialOccluders; j++,occluder++)
		{
			// Do a quick ray-sphere test (Graphics Gems I,  p388)
			RenderObjClass *robj=*occluder;

			const SphereClass *sphere = &robj->Get_Bounding_Sphere();

			// make a vector from the ray origin to the sphere center
			Vector3 sphere_vector(sphere->Center - raytest.Ray.Get_P0());

			// get the dot product between the sphere_vector and the ray vector
			Real Alpha = Vector3::Dot_Product(sphere_vector, raytest.Ray.Get_Dir());

			Real Beta = sphere->Radius * sphere->Radius - (Vector3::Dot_Product(sphere_vector, sphere_vector) - Alpha * Alpha);

			if(Beta < 0.0f)
				continue;	//no intersection

			//Do a more accurate test against object geometry
			if (robj->Cast_Ray(raytest))
			{
				//Found an object closer than last closest object
				//Adjust our results and refine search
				raytest.CollidedRenderObj = robj;
				hit=TRUE;
				//reset the result space for next test
				result.StartBad = false;
				result.Fraction = 1.0f;
				break;
			}
		}
		if (hit)
		{
			//occludee was blocked by something so flag it for custom rendering
			DrawableInfo *drawInfo=(DrawableInfo *)(*occludee)->Get_User_Data();
			drawInfo->m_flags |= DrawableInfo::ERF_IS_OCCLUDED;
			m_potentialOccludees[m_occludedObjectsCount++] = *occludee;
		}
	}
}

//=============================================================================
// RTS3DScene::castRay
//=============================================================================
/** Does a ray intersection test against objects in our scene.
	By default, it only tests objects determined to be visible to the user.
	Setting testAll forces it to test all objects in the scene.
	CollisionType is used as a mask to ignore certain types of objects.
 */
//=============================================================================
Bool RTS3DScene::castRay(RayCollisionTestClass & raytest, Bool testAll, Int collisionType)
{
// this shouldn't be necessary here, and would be an undesirable performance hit.
// if you ever add or modify code here, it MIGHT become necessary... so do so with caution. (srj)
//#ifdef DIRTY_CONDITION_FLAGS
//	StDrawableDirtyStuffLocker lockDirtyStuff;
//#endif

	//temporary results for each object tested
	CastResultStruct result;
	RayCollisionTestClass tempRayTest(raytest.Ray,&result);
	Vector3 newEndPoint;
	Bool hit=FALSE;

	tempRayTest.CollisionType = COLL_TYPE_ALL;
	//check if a mesh is translucent before colliding with it. Skips headlights, etc.
	tempRayTest.CheckTranslucent = true;

	RefRenderObjListIterator it(&RenderList);

	// select the first object
	it.First();

	while (!it.Is_Done())
	{
		// get the render object
		RenderObjClass * robj = it.Peek_Obj();
		it.Next();

		// only intersect if it was visible or if we must test all
		if(robj->Get_Collision_Type() & collisionType && (testAll || robj->Is_Really_Visible()))
		{
			// Do a quick ray-sphere test (Graphics Gems I,  p388)
			const SphereClass *sphere = &robj->Get_Bounding_Sphere();

			// make a vector from the ray origin to the sphere center
			Vector3 sphere_vector(sphere->Center - tempRayTest.Ray.Get_P0());

			// get the dot product between the sphere_vector and the ray vector
			Real Alpha = Vector3::Dot_Product(sphere_vector, tempRayTest.Ray.Get_Dir());

			Real Beta = sphere->Radius * sphere->Radius - (Vector3::Dot_Product(sphere_vector, sphere_vector) - Alpha * Alpha);

			if(Beta < 0.0f)
				continue;	//no intersection

			//Do a more accurate test against object geometry
			if (robj->Cast_Ray(tempRayTest))
			{
				//Found an object closer than last closest object
				//Adjust our results and refine search
				raytest.CollidedRenderObj = robj;
				hit=TRUE;
				//Refine search by making ray shorter
				tempRayTest.Ray.Compute_Point(tempRayTest.Result->Fraction,&newEndPoint);
				tempRayTest.Ray.Set(raytest.Ray.Get_P0(),newEndPoint);
				//intersection point is at the end of shortened ray, so adjust fraction to 1.0
				tempRayTest.Result->Fraction=1.0f;
			}
		}
	}

	//Store results of ray intersection test including a clipped ray that ends on object.
	raytest.Ray=tempRayTest.Ray;
	return hit;
}

//=============================================================================
// RTS3DScene::Visibility_Check
//=============================================================================
/** Custom visibility check method for the RTS3DScene, we can put optimized
  * culling methods in here */
//=============================================================================
// Snapshot and publication stay on the scene owner. In-flight jobs only receive
// flat bounds/flags, and every job is fenced before touching RenderList again.
Bool RTS3DScene::prepareVisibility(CameraClass *camera)
{
	const rts::JobMetricCounter snapshotStart = rts::VisibilityClockNanoseconds();
	const Int count = RenderList.Count();
	const unsigned revision = RenderList.Membership_Revision();
	m_visibilityWorkspace.recordSceneReference(static_cast<unsigned>(count), false);
	if (count < rts::ParallelVisibilityWorkspace::MIN_PARALLEL_OBJECTS) return false;
	if (!m_visibilityWorkspace.reserve(static_cast<unsigned>(count)))
	{
		m_visibilityWorkspace.recordSceneReference(static_cast<unsigned>(count), true);
		return false;
	}

	rts::VisibilityFrame frame;
	frame.reflection = ShaderClass::Is_Backface_Culling_Inverted();
	frame.resetHiddenDrawableFlags = true;
	frame.translucentOcclusion = true;
	frame.behindBuildingMarkers = TheGlobalData->m_enableBehindBuildingMarkers &&
		TheGameLogic && TheGameLogic->getShowBehindBuildingMarkers();
	const PlaneClass *planes = camera->Get_Frustum_Planes();
	for (unsigned p = 0; p < 6; ++p)
	{
		frame.planes[p].x = planes[p].N.X;
		frame.planes[p].y = planes[p].N.Y;
		frame.planes[p].z = planes[p].N.Z;
		frame.planes[p].distance = planes[p].D;
	}
	Int currentFrame = TheGameLogic ? TheGameLogic->getFrame() : 0;
	if (currentFrame <= TheGlobalData->m_defaultOcclusionDelay)
		currentFrame = TheGlobalData->m_defaultOcclusionDelay + 1;

	RefRenderObjListIterator it(&RenderList);
	unsigned index = 0;
	for (it.First(); !it.Is_Done(); ++index)
	{
		if (index >= static_cast<unsigned>(count) || RenderList.Membership_Revision() != revision) return false;
		RenderObjClass *robj = it.Peek_Obj();
		it.Next();
		rts::VisibilityInput &input = m_visibilityWorkspace.inputs()[index];
		input.x = input.y = input.z = input.radius = 0.0f;
		input.flags = 0;
		if (robj->Is_Force_Visible())
		{
			input.flags = rts::VIS_INPUT_FORCE_VISIBLE;
			continue;
		}
		if (!frame.reflection && robj->Is_Hidden())
		{
			input.flags = rts::VIS_INPUT_HIDDEN;
			continue;
		}
		DrawableInfo *drawInfo = static_cast<DrawableInfo *>(robj->Get_User_Data());
		Drawable *draw = drawInfo ? drawInfo->m_drawable : nullptr;
		if (draw)
		{
			input.flags |= rts::VIS_INPUT_DRAWABLE;
			if (frame.reflection)
			{
				if (!draw->getDrawsInMirror()) continue;
				input.flags |= rts::VIS_INPUT_MIRROR;
			}
			else
			{
				if (draw->isDrawableEffectivelyHidden()) input.flags |= rts::VIS_INPUT_EFFECTIVELY_HIDDEN;
				if (draw->getFullyObscuredByShroud()) input.flags |= rts::VIS_INPUT_SHROUDED;
				if (draw->getEffectiveOpacity() != 1.0f) input.flags |= rts::VIS_INPUT_TRANSLUCENT;
				if (frame.behindBuildingMarkers)
				{
					if (draw->isKindOf(KINDOF_STRUCTURE)) input.flags |= rts::VIS_INPUT_STRUCTURE;
					if (draw->getObject() && (draw->isKindOf(KINDOF_SCORE) ||
						draw->isKindOf(KINDOF_SCORE_CREATE) || draw->isKindOf(KINDOF_SCORE_DESTROY) ||
						draw->isKindOf(KINDOF_MP_COUNT_FOR_VICTORY)) &&
						draw->getObject()->getSafeOcclusionFrame() <= currentFrame)
						input.flags |= rts::VIS_INPUT_OCCLUDEE;
				}
			}
		}
		const SphereClass &sphere = robj->Get_Bounding_Sphere();
		input.x = sphere.Center.X;
		input.y = sphere.Center.Y;
		input.z = sphere.Center.Z;
		input.radius = sphere.Radius;
	}
	if (index != static_cast<unsigned>(count) || RenderList.Membership_Revision() != revision) return false;
	const rts::JobMetricCounter snapshotTime = rts::VisibilityClockNanoseconds() - snapshotStart;
	if (!m_visibilityWorkspace.prepare(frame, static_cast<unsigned>(count))) return false;
	const rts::JobMetricCounter publicationStart = rts::VisibilityClockNanoseconds();

	m_numPotentialOccluders = m_numPotentialOccludees = 0;
	m_translucentObjectsCount = m_numNonOccluderOrOccludee = 0;
	rts::VisibilityListBudget remaining;
	remaining.translucent = TheGlobalData->m_maxVisibleTranslucentObjects > 0 ? TheGlobalData->m_maxVisibleTranslucentObjects : 0;
	remaining.occluders = TheGlobalData->m_maxVisibleOccluderObjects > 0 ? TheGlobalData->m_maxVisibleOccluderObjects : 0;
	remaining.occludees = TheGlobalData->m_maxVisibleOccludeeObjects > 0 ? TheGlobalData->m_maxVisibleOccludeeObjects : 0;
	remaining.others = TheGlobalData->m_maxVisibleNonOccluderOrOccludeeObjects > 0 ? TheGlobalData->m_maxVisibleNonOccluderOrOccludeeObjects : 0;

	index = 0;
	for (it.First(); !it.Is_Done(); ++index)
	{
		if (index >= static_cast<unsigned>(count) || RenderList.Membership_Revision() != revision) return false;
		RenderObjClass *robj = it.Peek_Obj();
		it.Next();
		const rts::VisibilityResult &result = m_visibilityWorkspace.results()[index];
		if ((result.flags & rts::VIS_RESULT_RESET_DRAW_FLAGS) != 0)
		{
			DrawableInfo *drawInfo = static_cast<DrawableInfo *>(robj->Get_User_Data());
			const rts::VisibilityPublication publication = rts::PlanVisibilityPublication(frame, result, remaining);
			drawInfo->m_flags = DrawableInfo::ERF_IS_NORMAL;
			if ((publication.drawFlags & rts::VIS_LIST_TRANSLUCENT) != 0) drawInfo->m_flags |= DrawableInfo::ERF_IS_TRANSLUCENT;
			if ((publication.drawFlags & rts::VIS_LIST_OCCLUDER) != 0) drawInfo->m_flags |= DrawableInfo::ERF_POTENTIAL_OCCLUDER;
			if ((publication.drawFlags & rts::VIS_LIST_OCCLUDEE) != 0) drawInfo->m_flags |= DrawableInfo::ERF_POTENTIAL_OCCLUDEE;
			if ((publication.drawFlags & rts::VIS_LIST_OTHER) != 0) drawInfo->m_flags |= DrawableInfo::ERF_IS_NON_OCCLUDER_OR_OCCLUDEE;
			if ((publication.lists & rts::VIS_LIST_TRANSLUCENT) != 0) m_translucentObjectsBuffer[m_translucentObjectsCount++] = robj;
			if ((publication.lists & rts::VIS_LIST_OCCLUDER) != 0) m_potentialOccluders[m_numPotentialOccluders++] = robj;
			if ((publication.lists & rts::VIS_LIST_OCCLUDEE) != 0) m_potentialOccludees[m_numPotentialOccludees++] = robj;
			if ((publication.lists & rts::VIS_LIST_OTHER) != 0) m_nonOccludersOrOccludees[m_numNonOccluderOrOccludee++] = robj;
		}
		robj->Set_Visible((result.flags & rts::VIS_RESULT_VISIBLE) != 0);
	}
	if (index != static_cast<unsigned>(count) || RenderList.Membership_Revision() != revision) return false;
	m_visibilityWorkspace.recordOwnerTimings(snapshotTime, rts::VisibilityClockNanoseconds() - publicationStart);
	return true;
}

void RTS3DScene::Visibility_Check(CameraClass * camera)
{
	rts::producer_cpu::Scope producerCpuSceneVisibility(rts::producer_cpu::SceneVisibility);
#ifdef DIRTY_CONDITION_FLAGS
	StDrawableDirtyStuffLocker lockDirtyStuff;
#endif

#if !defined(_MSC_VER) || _MSC_VER >= 1300
	if (!rts::IsParallelVisibilityEnabled())
		m_visibilityWorkspace.recordSceneReference(static_cast<unsigned>(RenderList.Count()), false);
	else if (prepareVisibility(camera))
	{
		Visibility_Checked = true;
		return;
	}
#endif

	RefRenderObjListIterator it(&RenderList);
	DrawableInfo *drawInfo = nullptr;
	Drawable	*draw = nullptr;
	RenderObjClass * robj;

	m_numPotentialOccluders=0;
	m_numPotentialOccludees=0;
	m_translucentObjectsCount=0;
	m_numNonOccluderOrOccludee=0;

	Int currentFrame = TheGameLogic ? TheGameLogic->getFrame() : 0;
	if (currentFrame <= TheGlobalData->m_defaultOcclusionDelay)
		currentFrame = TheGlobalData->m_defaultOcclusionDelay+1;	//make sure occlusion is enabled when game starts (frame 0).

	if (ShaderClass::Is_Backface_Culling_Inverted())
	{
		//we are rendering reflections
		///@todo: Have better flag to detect reflection pass

		// Loop over all top-level RenderObjects in this scene. If the bounding sphere is not in front
		// of all the frustum planes, it is invisible.
		for (it.First(); !it.Is_Done(); it.Next()) {

			robj = it.Peek_Obj();

			draw=nullptr;
			drawInfo = (DrawableInfo *)robj->Get_User_Data();
			if (drawInfo)
				draw=drawInfo->m_drawable;

			if( draw )
			{
				if (robj->Is_Force_Visible()) {
					robj->Set_Visible(true);
				} else {
					robj->Set_Visible(draw->getDrawsInMirror() && !camera->Cull_Sphere(robj->Get_Bounding_Sphere()));
				}
			}
			else
			{
				//perform normal culling on non-drawables
				if (robj->Is_Force_Visible()) {
					robj->Set_Visible(true);
				} else {
					robj->Set_Visible(!camera->Cull_Sphere(robj->Get_Bounding_Sphere()));
				}
			}
		}
	}
	else
	{

		// Loop over all top-level RenderObjects in this scene. If the bounding sphere is not in front
		// of all the frustum planes, it is invisible.
		for (it.First(); !it.Is_Done(); it.Next()) {

			robj = it.Peek_Obj();

			if (robj->Is_Force_Visible()) {
				robj->Set_Visible(true);
			} else if (robj->Is_Hidden()) {
				robj->Set_Visible(false);
			} else {

				bool isVisible=!camera->Cull_Sphere(robj->Get_Bounding_Sphere());

				if (isVisible)
				{
					//need to keep track of occluders and occludees for subsequent code.
					drawInfo = (DrawableInfo *)robj->Get_User_Data();
					if (drawInfo && (draw=drawInfo->m_drawable) != nullptr)
					{
						if (draw->isDrawableEffectivelyHidden() || draw->getFullyObscuredByShroud())
						{
							isVisible = FALSE;
						  robj->Set_Visible(isVisible);
            }
						//assume normal rendering.
						drawInfo->m_flags = DrawableInfo::ERF_IS_NORMAL;	//clear any rendering flags that may be in effect.

            if ( ! isVisible )
              continue;

						if (draw->getEffectiveOpacity() != 1.0f && m_translucentObjectsCount < TheGlobalData->m_maxVisibleTranslucentObjects)
						{
							drawInfo->m_flags |= DrawableInfo::ERF_IS_TRANSLUCENT;
							m_translucentObjectsBuffer[m_translucentObjectsCount++] = robj;
						}
						if (TheGlobalData->m_enableBehindBuildingMarkers && TheGameLogic && TheGameLogic->getShowBehindBuildingMarkers())
						{
							const Bool isTranslucent = (drawInfo->m_flags & DrawableInfo::ERF_IS_TRANSLUCENT) != 0;
							//visible drawable. Check if it's either an occluder or occludee
							if (draw->isKindOf(KINDOF_STRUCTURE) && m_numPotentialOccluders < TheGlobalData->m_maxVisibleOccluderObjects)
							{
								//object which could occlude other objects that need to be visible.
								//Make sure this object is not translucent so it's not rendered twice (from m_potentialOccluders and m_translucentObjectsBuffer)
								if (!isTranslucent)
									m_potentialOccluders[m_numPotentialOccluders++]=robj;
								drawInfo->m_flags |= DrawableInfo::ERF_POTENTIAL_OCCLUDER;
							}
							else if (draw->getObject() &&
									(draw->isKindOf(KINDOF_SCORE) || draw->isKindOf(KINDOF_SCORE_CREATE) || draw->isKindOf(KINDOF_SCORE_DESTROY) || draw->isKindOf(KINDOF_MP_COUNT_FOR_VICTORY)) &&
									(draw->getObject()->getSafeOcclusionFrame()) <= currentFrame && m_numPotentialOccludees < TheGlobalData->m_maxVisibleOccludeeObjects)
							{
								//object which could be occluded but still needs to be visible.
								//We process translucent units twice (also in m_translucentObjectsBuffer) because we need to see them when occluded.
								m_potentialOccludees[m_numPotentialOccludees++]=robj;
								drawInfo->m_flags |= DrawableInfo::ERF_POTENTIAL_OCCLUDEE;
							}
							else if (drawInfo->m_flags == DrawableInfo::ERF_IS_NORMAL && m_numNonOccluderOrOccludee < TheGlobalData->m_maxVisibleNonOccluderOrOccludeeObjects)
							{
								//regular object with no custom effects but still needs to be delayed to get the occlusion feature to work correctly.
								//Make sure this object is not translucent so it's not rendered twice (from m_nonOccludersOrOccludees and m_translucentObjectsBuffer)
								if (!isTranslucent)
									m_nonOccludersOrOccludees[m_numNonOccluderOrOccludee++]=robj;
								drawInfo->m_flags |= DrawableInfo::ERF_IS_NON_OCCLUDER_OR_OCCLUDEE;
							}
						}
					}
				}

				robj->Set_Visible(isVisible);
			}

			///@todo: We're not using LOD yet so I disabled this code. MW
			// Also, should check how multiple passes (reflections) get along
			// with the LOD manager - we're rendering double the load it thinks we are.
			// Prepare visible objects for LOD:
			//	if (robj->Is_Really_Visible()) {
			//			robj->Prepare_LOD(*camera);
			//		}
		}
	}

   Visibility_Checked = true;
}

//============================================================================
// RTS3DScene::renderSingleDrawable
//=============================================================================
/** Renders a single drawable entity. */
//=============================================================================
void RTS3DScene::renderSpecificDrawables(RenderInfoClass &rinfo, Int numDrawable, Drawable **theDrawables)
{
#ifdef DIRTY_CONDITION_FLAGS
	StDrawableDirtyStuffLocker lockDirtyStuff;
#endif
	const Int localPlayerIndex = rts::getObservedOrLocalPlayerIndex_Safe();
	RefRenderObjListIterator it(&UpdateList);
	// loop through all render objects in the list:
	for (it.First(&RenderList); !it.Is_Done();)
	{
		RenderObjClass *robj;
		// get the render object
		robj = it.Peek_Obj();

		it.Next();	//advance to next object in case this one gets deleted during renderOneObject().

		DrawableInfo *drawInfo = (DrawableInfo *)robj->Get_User_Data();
		Drawable *draw=nullptr;
		if (drawInfo)
			draw = drawInfo->m_drawable;
		if (!draw) continue;
		Bool match = false;
		for (Int i = 0; i<numDrawable; i++) {
			if (theDrawables[i] == draw) {
				match = true;
				break;
			}
		}
		if (match) {
			renderOneObject(rinfo, robj, localPlayerIndex);
		}
	}
}

//============================================================================
// RTS3DScene::renderOneObject
//=============================================================================
/** Renders a single drawable entity. */
//=============================================================================
void RTS3DScene::renderOneObject(RenderInfoClass &rinfo, RenderObjClass *robj, Int localPlayerIndex)
{
	Drawable *draw = nullptr;
	DrawableInfo *drawInfo = nullptr;
	Bool drawableHidden=FALSE;
	Object* obj = nullptr;
	ObjectShroudStatus ss=OBJECTSHROUD_INVALID;
	Bool doExtraMaterialPop=FALSE;
	Bool doExtraFlagsPop=FALSE;
	LightClass **sceneLights=m_globalLight;

	if (robj->Class_ID() == RenderObjClass::CLASSID_IMAGE3D	)
	{
		robj->Render(rinfo);	//notify decals system that this track is visible
		return;	//decals are not lit by this system yet so skip rest of lighting
	}

#if defined(RTS_ZH_LIGHT_PREFIX)
	rts::render::SceneLightEnvironment lightEnv;
#else
	LightEnvironmentClass lightEnv;
#endif
	SphereClass sph = robj->Get_Bounding_Sphere();
	drawInfo = (DrawableInfo *)robj->Get_User_Data();
	if (drawInfo)
	{
		draw = drawInfo->m_drawable;
		//If we have a drawInfo but not drawable, we must be dealing with
		//a ghost object which is always fogged.
		if (!draw)
			ss = OBJECTSHROUD_FOGGED;
	}

	// all this ambient business no longer handles the tinting and flashing stuff,
	// but it does still light the drawable explicitly, and can be fudged like this
	// infantry test does, here...
	// the tint has been delegated to the getTint() stuff, below... MLorenzen
	Vector3 ambient = Get_Ambient_Light();
	if (draw && (drawableHidden=draw->isDrawableEffectivelyHidden()) != TRUE)
	{
#ifdef NOT_IN_USE
		const Vector3* drawAmbient = draw->getAmbientLight();
		if (drawAmbient)
			ambient.Add(ambient, *drawAmbient, &ambient);
#endif
		obj = draw->getObject();
		if (obj) {
			ss = obj->getShroudedStatus(localPlayerIndex);
			// For objects like planes, that pop out of the shroud, fire, then head back,
			// we keep drawing them for 2 seconds after they return to the fogged area,
			// so the player can see them and missiles chasing them.  jba.
			if (ss == OBJECTSHROUD_CLEAR) {
				draw->setShroudClearFrame(TheGameLogic->getFrame());
			}	else if (ss >= OBJECTSHROUD_FOGGED && draw->getShroudClearFrame() != InvalidShroudClearFrame) {
				UnsignedInt limit = 2*LOGICFRAMES_PER_SECOND;
				if (obj->isEffectivelyDead()) {
					limit += 3*LOGICFRAMES_PER_SECOND;
				}
				if (TheGameLogic->getFrame() < limit + draw->getShroudClearFrame()) {
					// It's been less than 2 seconds since we could see them clear, so keep showing them.
					ss = OBJECTSHROUD_PARTIAL_CLEAR;
				}
			}
 			if (!robj->Peek_Scene())
 				return;	//this object was removed by the getShroudedStatus() call.
		}
		else
		{
			//drawable with no object so no way to know if it's shrouded.
			ss = OBJECTSHROUD_CLEAR;	//assume not shrouded/fogged.
			//Check to see if there is another unrelated object which controls the shroud status
			//(Hack for prison camps which contain enemy prisoner drawables)
			if (drawInfo->m_shroudStatusObjectID != INVALID_ID)
			{
				Object *shroudObject=TheGameLogic->findObjectByID(drawInfo->m_shroudStatusObjectID);
				if (shroudObject && shroudObject->getShroudedStatus(localPlayerIndex) >= OBJECTSHROUD_FOGGED)
					ss = OBJECTSHROUD_SHROUDED;	//we will assume that drawables without objects are 'particle' like and therefore don't need drawing if fogged/shrouded.
			}
		}

		if (draw->isKindOf(KINDOF_INFANTRY))
		{
			//ambient = m_infantryAmbient;  //has no effect - see comment on m_infantryAmbient
			sceneLights = m_infantryLight;
		}

		lightEnv.Reset(sph.Center, ambient);


		// HANDLE THE SPECIAL DRAWABLE-LEVEL COLORING SETTINGS FIRST

		const Vector3 *tintColor = nullptr;
		const Vector3 *selectionColor = nullptr;

		tintColor			 = draw->getTintColor();
		selectionColor = draw->getSelectionColor();

		if ( tintColor || selectionColor )
		{
			Vector3 sumTint, temp, restore;

			sumTint.Set(0,0,0);

			if (tintColor)
				Vector3::Add(sumTint, *tintColor, &sumTint);
			if (selectionColor)
				Vector3::Add(sumTint, *selectionColor, &sumTint);

			for (Int globalLightIndex = 0; globalLightIndex < m_numGlobalLights; globalLightIndex++)
			{
				sceneLights[globalLightIndex]->Get_Diffuse( &temp );
				restore = temp;

				Vector3::Add(temp, sumTint, &temp);

				sceneLights[globalLightIndex]->Set_Diffuse( temp );
				lightEnv.Add_Light(*sceneLights[globalLightIndex]);
				sceneLights[globalLightIndex]->Set_Diffuse( restore );

			}

			temp = lightEnv.Get_Equivalent_Ambient();
			Vector3::Add(sumTint, temp, &temp );

			lightEnv.Set_Output_Ambient( temp );

		}
		else // no funny coloring going on, so just add the lights normally
		{
#if defined(RTS_ZH_LIGHT_PREFIX)
			if (!useLightPrefix || !AddLightPrefix(lightEnv, sceneLights, m_numGlobalLights, sceneLights == m_infantryLight))
#endif
			{
				for (Int globalLightIndex = 0; globalLightIndex < m_numGlobalLights; globalLightIndex++)
					lightEnv.Add_Light(*sceneLights[globalLightIndex]);
			}
		}

		//Apply custom render pass for any drawables with heatvision enabled
		if (draw->getSecondMaterialPassOpacity() != 0 )
		{
			rinfo.materialPassEmissiveOverride = draw->getSecondMaterialPassOpacity();

      //if ( draw->testTintStatus( TINT_STATUS_FRENZY ) )
      //{
			//	rinfo.Push_Material_Pass(m_heatVisionMaterialPass);
      //}
			//else
      if (draw->getStealthLook() == STEALTHLOOK_VISIBLE_DETECTED )
			{
			  rinfo.materialPassEmissiveOverride = draw->getSecondMaterialPassOpacity();
				// THIS WILL EXPLICITLY SKIP THE FIRST PASS SO THAT HEATVISION ONLY WILL RENDER
				rinfo.Push_Override_Flags(RenderInfoClass::RINFO_OVERRIDE_ADDITIONAL_PASSES_ONLY);
				rinfo.Push_Material_Pass(m_heatVisionOnlyPass);
        doExtraFlagsPop = TRUE;
			}
			else
			{
				//THIS CALLS FOR THE HEATVISION TO RENDER
			  rinfo.materialPassEmissiveOverride = draw->getSecondMaterialPassOpacity();
				rinfo.Push_Material_Pass(m_heatVisionMaterialPass);
			}

			doExtraMaterialPop = TRUE;
		}
	}
	else
	{
		//either no drawable or it is hidden
		if (drawableHidden)
			return;	//don't bother with anything else

		//Render object without a drawable.  Must be either some fluff/debug object or a ghostObject.
		if (ss == OBJECTSHROUD_FOGGED)
		{
			//Must be ghost object because we don't fog normal things.  Fogged objects always have a predefined
			//lighting environment applied which emulates the look of fog.
			rinfo.light_environment = &m_foggedLightEnv;
			robj->Render(rinfo);
			rinfo.light_environment = nullptr;
			return;
		}
		else
		{
			lightEnv.Reset(sph.Center, ambient);
			for (Int globalLightIndex = 0; globalLightIndex < m_numGlobalLights; globalLightIndex++)
				lightEnv.Add_Light(*m_globalLight[globalLightIndex]);
		}
	}

	if (!drawableHidden)
	{
		//standard scene lights
		rts::frame_timing::Scope lightTiming(rts::frame_timing::RendererSceneLights);
		RefRenderObjListIterator it2(&LightList);
		for (it2.First(); !it2.Is_Done(); it2.Next())
		{
			LightClass *pLight = (LightClass*)it2.Peek_Obj();
			SphereClass lSph = pLight->Get_Bounding_Sphere();
			Bool cull = (pLight->Get_Type() == LightClass::POINT && !Spheres_Intersect(sph, lSph));
			if (!cull) {
				lightEnv.Add_Light(*pLight);
			}
		}

		if (draw && draw->getReceivesDynamicLights())
		{
#if defined(_WIN64) && (defined(_CPPRTTI) || defined(__cpp_rtti))
			const auto intersects = [&](W3DDynamicLight &light) {
				// The index admitted only exact W3DDynamicLight objects. Use
				// the inherited inline accessor, including lazy bounds refresh.
				const SphereClass &bounds = light.RenderObjClass::Get_Bounding_Sphere();
				return light.Get_Type() != LightClass::POINT || Spheres_Intersect(sph, bounds);
			};
			const auto contribute = [&](W3DDynamicLight &light) { lightEnv.Add_Light(light); };
			if (!indexSceneLights || !(
#if defined(RTS_ZH_SCENE_REUSE)
				W3DSceneLightTracking::tracking() ?
					m_dynamicLightOrder.visitEnabled<RefRenderObjListIterator>(
						m_dynamicLightList, intersects, contribute, SceneReuseCounts::current()) :
#endif
					m_dynamicLightOrder.visit<RefRenderObjListIterator>(m_dynamicLightList, intersects, contribute)))
#endif
			{
				RefRenderObjListIterator it(&m_dynamicLightList);
				for (it.First(); !it.Is_Done(); it.Next())
				{
					W3DDynamicLight *light = static_cast<W3DDynamicLight *>(it.Peek_Obj());
					if (!light->isEnabled()) continue;
					const SphereClass &bounds = light->Get_Bounding_Sphere();
					if (light->Get_Type() != LightClass::POINT || Spheres_Intersect(sph, bounds))
						lightEnv.Add_Light(*light);
				}
			}
		}

		lightEnv.Pre_Render_Update(rinfo.Camera.Get_Transform());
		lightTiming.finish();
		rinfo.light_environment = &lightEnv;

		if (drawInfo)
		{
#if ENABLE_CONFIGURABLE_SHROUD
			if (!TheGlobalData->m_shroudOn)
				ss = OBJECTSHROUD_CLEAR;
#endif

			if (m_customPassMode == SCENE_PASS_DEFAULT)
			{
				if (ss <= OBJECTSHROUD_CLEAR)
				{
#ifdef RTS_ZH_POSE_PAGE
					rts::local_motion::Scene::Watch watch(robj, ss == OBJECTSHROUD_CLEAR ? draw : nullptr,
						this, rinfo.Camera, localPlayerIndex);
#endif
					robj->Render(rinfo);
				}
				else
				{
					rinfo.Push_Material_Pass(m_shroudMaterialPass);
					robj->Render(rinfo);
					rinfo.Pop_Material_Pass();
				}
			}
			else if (m_maskMaterialPass)
			{
				rinfo.Push_Material_Pass(m_maskMaterialPass);
				rinfo.Push_Override_Flags(RenderInfoClass::RINFO_OVERRIDE_ADDITIONAL_PASSES_ONLY);
				robj->Render(rinfo);
				rinfo.Pop_Override_Flags();
				rinfo.Pop_Material_Pass();
			}
		}
		else
		{
			robj->Render(rinfo);
		}
	}

	rinfo.light_environment = nullptr;
	if (doExtraMaterialPop)	//check if there is an extra material on the stack from the added material effect.
		rinfo.Pop_Material_Pass();
	if (doExtraFlagsPop)
		rinfo.Pop_Override_Flags();	//flags used to disable base pass and only render custom heat vision pass.
}

//DECLARE_PERF_TIMER(translucentRender)

/**Draw everything that was submitted from this scene*/
void RTS3DScene::Flush(RenderInfoClass & rinfo)
{
#if defined(RTS_ZH_PLAYER_VISIT)
	ShadowAheadWindow shadowAhead(m_customPassMode == SCENE_PASS_DEFAULT && Get_Extra_Pass_Polygon_Mode() == EXTRA_PASS_DISABLE);
#endif
	rts::frame_timing::Scope sceneFlushTiming(rts::frame_timing::RendererSceneFlush);
	rts::producer_cpu::Scope producerCpuSceneFlush(rts::producer_cpu::SceneFlush);
	// TheSuperHackers @bugfix Now always prepares shadows to guarantee correct state before doing any
	// shadow draw calls. Originally just drawing shadows for trees would not properly prepare shadows.
	{
		PrepareShadows();
	}

	//don't draw shadows in this mode because they interfere with destination alpha or are invisible (wireframe)
	if (m_customPassMode == SCENE_PASS_DEFAULT && Get_Extra_Pass_Polygon_Mode() == EXTRA_PASS_DISABLE)
	{
		rts::producer_cpu::Scope producerCpuSceneDecals(rts::producer_cpu::SceneDecals);
		DoShadows(rinfo, false);	//draw all non-stencil shadows (decals) since they fall under other objects.
		producerCpuSceneDecals.finish();
		// Publish completed shadow draws while opaque meshes are processed.
		rts::render::PublishGamePendingDraws();
	}

	{
		rts::producer_cpu::Scope producerCpuScenePrimaryOpaque(rts::producer_cpu::ScenePrimaryOpaque);
		rts::frame_timing::Scope primaryOpaqueMeshFlushTiming(rts::frame_timing::RendererScenePrimaryOpaqueMeshFlush);
		rts::render::FlushGameRenderMeshes();	//draw all non-translucent objects.
	}

	// Publish completed opaque draws while occluded objects are processed.
	rts::render::PublishGamePendingDraws();

	//draw all non-translucent objects which were separated because they are hidden and need custom rendering.
	{
		rts::producer_cpu::Scope producerCpuSceneOccluded(rts::producer_cpu::SceneOccluded);
		rts::frame_timing::Scope occludedFlushTiming(rts::frame_timing::RendererSceneOccludedFlush);
#ifdef USE_NON_STENCIL_OCCLUSION
		flushOccludedObjects(rinfo);
#else
		if (rts::render::GameRendererSupportsStencil())
			flushOccludedObjectsIntoStencil(rinfo);
#endif
	}

	// (gth) CNC3 Flush the shader meshes
	SHD_FLUSH;

	// Draw the trees last so they alpha blend onto everything correctly.
	{
		rts::producer_cpu::Scope producerCpuSceneTrees(rts::producer_cpu::SceneTrees);
		DoTrees(rinfo);
	}

	//don't draw shadows in this mode because they interfere with destination alpha
	if (m_customPassMode == SCENE_PASS_DEFAULT && Get_Extra_Pass_Polygon_Mode() == EXTRA_PASS_DISABLE)
	{
		DoShadows(rinfo, true);	//draw all stencil shadows
		// Publish completed shadow draws while static sort lists are processed.
		rts::render::PublishGamePendingDraws();
	}

	{
		rts::producer_cpu::Scope producerCpuSceneStaticLists(rts::producer_cpu::SceneStaticLists);
		rts::frame_timing::Scope staticSortListsTiming(rts::frame_timing::RendererSceneStaticSortLists);
		WW3D::Render_And_Clear_Static_Sort_Lists(rinfo);	//draws things like water
	}

	if (m_customPassMode == SCENE_PASS_DEFAULT && Get_Extra_Pass_Polygon_Mode() == EXTRA_PASS_DISABLE)
	{
		rts::producer_cpu::Scope producerCpuSceneTranslucent(rts::producer_cpu::SceneTranslucent);
		rts::frame_timing::Scope translucentObjectsTiming(rts::frame_timing::RendererSceneTranslucentObjects);
		flushTranslucentObjects(rinfo);	//draw all translucent meshes which don't need per-polygon sorting.
	}

	{
		//USE_PERF_TIMER(translucentRender)

		//don't draw transparent in this mode because they interfere with destination alpha
		if (m_customPassMode == SCENE_PASS_DEFAULT && Get_Extra_Pass_Polygon_Mode() == EXTRA_PASS_DISABLE)
		{
			// Publish completed scene draws while particles are prepared.
			rts::render::PublishGamePendingDraws();
			rts::producer_cpu::Scope producerCpuParticles(rts::producer_cpu::Particles);
			DoParticles(rinfo);	//queue up particles for rendering.
		}

		(void)rts::render::FlushGameSortedTriangles();	//draw sorted translucent polygons like particles.
	}
#if defined(_WIN64) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	m_dynamicLightOrder.invalidate();
#endif
	rts::render::ClearGameRenderMeshPendingDeletes();
}

/**Generate a predefined light environment(s) that will be applied to many objects.  Useful for things like totally fogged
objects and most generic map objects that are not lit by dynamic lights.*/
void RTS3DScene::updateFixedLightEnvironments(RenderInfoClass & rinfo)
{
	//Figure out how dimly lit fogged objects should be compared to fully lit.
	Real foggedLightFrac = (Real)TheGlobalData->m_fogAlpha/(Real)TheGlobalData->m_clearAlpha;
	Real infantryLightScale;
	if( TheGlobalData->m_scriptOverrideInfantryLightScale != -1.0f )
		infantryLightScale = TheGlobalData->m_scriptOverrideInfantryLightScale;
	else
		infantryLightScale = TheGlobalData->m_infantryLightScale[TheGlobalData->m_timeOfDay];

	//Generate the default light environment
	m_defaultLightEnv.Reset(Vector3(0,0,0), Get_Ambient_Light());
	m_foggedLightEnv.Reset(Vector3(0,0,0), Get_Ambient_Light()*foggedLightFrac);

	Vector3 oldDiffuse, oldAmbient;
	for (Int globalLightIndex = 0; globalLightIndex < m_numGlobalLights; globalLightIndex++)
	{
		m_defaultLightEnv.Add_Light(*m_globalLight[globalLightIndex]);
		//copy default lighting for infantry so we can tweak it.
		*m_infantryLight[globalLightIndex]=*m_globalLight[globalLightIndex];
		m_infantryLight[globalLightIndex]->Set_Transform(m_globalLight[globalLightIndex]->Get_Transform());

		m_globalLight[globalLightIndex]->Get_Diffuse(&oldDiffuse);
		m_globalLight[globalLightIndex]->Get_Ambient(&oldAmbient);
    oldDiffuse *= infantryLightScale;
    oldAmbient *= infantryLightScale;
    static Vector3 id (1.0f, 1.0f, 1.0f);
    oldDiffuse.Cap_Absolute_To(id);
    oldAmbient.Cap_Absolute_To(id);
		m_infantryLight[globalLightIndex]->Set_Ambient(oldAmbient);//CLAMPED
		m_infantryLight[globalLightIndex]->Set_Diffuse(oldDiffuse);//CLAMPED

		//copy the normal light for fog so we can modify it
		m_scratchLight->Set_Transform(m_globalLight[globalLightIndex]->Get_Transform());
		//modify light with attenuated value to adjust for fog.
		m_globalLight[globalLightIndex]->Get_Diffuse(&oldDiffuse);
		m_scratchLight->Set_Diffuse(oldDiffuse*foggedLightFrac);
		m_globalLight[globalLightIndex]->Get_Ambient(&oldAmbient);
		m_scratchLight->Set_Ambient(oldAmbient*foggedLightFrac);
		m_foggedLightEnv.Add_Light(*m_scratchLight);
	}

	m_defaultLightEnv.Pre_Render_Update(rinfo.Camera.Get_Transform());
	m_foggedLightEnv.Pre_Render_Update(rinfo.Camera.Get_Transform());

	m_infantryAmbient = Get_Ambient_Light();// * infantryLightScale;	//for now don't adjust ambient so that we don't lose directional lighting.
}

/**Generate custom rendering passes for each potential player color.  This is currently only used
to render occluded objects using the color of the player*/
void RTS3DScene::updatePlayerColorPasses()
{
#ifdef USE_NON_STENCIL_OCCLUSION
	Vector3 hsv,rgb;

	if (TheGlobalData->m_enableBehindBuildingMarkers && TheGameLogic->getShowBehindBuildingMarkers())
	{
		Int numPlayers=ThePlayerList->getPlayerCount();

		for (Int i=0; i<numPlayers; i++)
		{	Player *player=ThePlayerList->getNthPlayer(i);
			Int playerIndex=player->getPlayerIndex();
			Real red,green,blue,alpha;
			GameGetColorComponentsReal(player->getPlayerColor(),&red,&green,&blue,&alpha);
			RGB_To_HSV(hsv,Vector3(red,green,blue));
			hsv.Z*=TheGlobalData->m_occludedLuminanceScale;
			HSV_To_RGB(rgb,hsv);
			VertexMaterialClass *vmat=m_occludedMaterialPass[playerIndex]->Peek_Material();
			vmat->Set_Emissive(rgb);
		}
	}
#endif
}

#define ZBias 0.0001f

//DECLARE_PERF_TIMER(NonTerrainRender)
void RTS3DScene::Render(RenderInfoClass & rinfo)
{
	//USE_PERF_TIMER(NonTerrainRender)
	rts::producer_cpu::Scope prepareTiming(rts::producer_cpu::ClientScenePrepare);
	PublishSceneFogState(*this);

	//Override the behind building selection if it's not available on current hardware (needs stencil).
	TheWritableGlobalData->m_enableBehindBuildingMarkers = TheWritableGlobalData->m_enableBehindBuildingMarkers && rts::render::GameRendererSupportsStencil();

	if (Get_Extra_Pass_Polygon_Mode() == EXTRA_PASS_DISABLE)
	{
		if (m_customPassMode == SCENE_PASS_DEFAULT)
		{
			//Regular rendering pass with no effects
			updatePlayerColorPasses();///@todo: this probably doesn't need to be done each frame.
			updateFixedLightEnvironments(rinfo);
#if defined(RTS_ZH_POSE_PAGE)
			std::optional<rts::animation::PosePageWindow> pose;
			if (rts::animation::PosePageEnabled()) pose.emplace();
			std::optional<rts::local_motion::Scene> motion;
			if (rts::local_motion::live && rts::local_motion::primaryCamera == &rinfo.Camera &&
				!m_drawTerrainOnly && !ShaderClass::Is_Backface_Culling_Inverted() &&
				TheGameLogic && TheGameLogic->getFrame() == rts::local_motion::live->frame &&
				!TheGameLogic->isGamePaused() && !TheGlobalData->m_loadScreenRender)
			{
				rts::local_motion::primaryCamera = nullptr;
				motion.emplace(rinfo.Camera);
			}
#endif
			prepareTiming.finish();
			Customized_Render(rinfo);
			Flush(rinfo);
		}
		else if (m_customPassMode == SCENE_PASS_ALPHA_MASK)
		{
			prepareTiming.finish();
			//a projected alpha texture which will later be used to determine where
			//wireframe should be visible.
			///@todo: Clearing to black may not be needed if the scene already did the clear.
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_COLOR_WRITE_MASK, rts::render::GAME_COLOR_WRITE_ALPHA);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_Z_BIAS, 0);
			//Since all objects will be rendered with same material, disable resetting until all are done.
			m_maskMaterialPass->setAllowUninstall(FALSE);

			Customized_Render(rinfo);	//render mask into alpha channel and fill z-buffer with depth values.
			Flush(rinfo);
			m_maskMaterialPass->setAllowUninstall(TRUE);
			m_maskMaterialPass->UnInstall_Materials();

			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_COLOR_WRITE_MASK, rts::render::GAME_COLOR_WRITE_RED|rts::render::GAME_COLOR_WRITE_GREEN|rts::render::GAME_COLOR_WRITE_BLUE);

			ShaderClass::Invalidate();
		}
	}
	else
	{
		prepareTiming.finish();
		Bool old_enable=WW3D::Is_Texturing_Enabled();
		if (Get_Extra_Pass_Polygon_Mode() == EXTRA_PASS_CLEAR_LINE)
		{
			//render scene with solid black color but have destination alpha store
			//a projected alpha texture which will later be used to determine where
			//wireframe should be visible.
			///@todo: Clearing to black may not be needed if the scene already did the clear.
			rts::render::GameRenderColor clearColor;
			clearColor.red = 0.0f;
			clearColor.green = 0.0f;
			clearColor.blue = 0.0f;
			clearColor.alpha = 1.0f;
			(void)rts::render::ClearGameRenderTargets(true, false, clearColor, 1.0f);	// Clear color but not z
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_COLOR_WRITE_MASK, rts::render::GAME_COLOR_WRITE_ALPHA);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_Z_BIAS, 0);

			//We're only filling the z-buffer so ignore normal textures and state changes to speed things up.
			m_customPassMode = SCENE_PASS_ALPHA_MASK;
			m_maskMaterialPass->setAllowUninstall(FALSE);

			Customized_Render(rinfo);	//render mask into alpha channel and fill z-buffer with depth values.
			Flush(rinfo);

			m_maskMaterialPass->setAllowUninstall(TRUE);
			m_maskMaterialPass->UnInstall_Materials();

			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_COLOR_WRITE_MASK, rts::render::GAME_COLOR_WRITE_RED|rts::render::GAME_COLOR_WRITE_GREEN|rts::render::GAME_COLOR_WRITE_BLUE);
			WW3D::Enable_Coloring(0xff008000);
			WW3D::Enable_Texturing(false);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_FILL_MODE, rts::render::GAME_RENDER_FILL_WIREFRAME);

			//Move maximum z-buffer value in a little to shift all z-values closer
			//and thus forcing line to appear on top of previous pass.
			Real nearZ,farZ;
			rinfo.Camera.Get_Zbuffer_Range(nearZ, farZ);
			rinfo.Camera.Set_Zbuffer_Range(nearZ, farZ-ZBias);
			rinfo.Camera.Apply();

			Customized_Render(rinfo);	//render wireframe where z-test passes
			Flush(rinfo);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_FILL_MODE, rts::render::GAME_RENDER_FILL_SOLID);

			rinfo.Camera.Set_Zbuffer_Range(nearZ, farZ);
			rinfo.Camera.Apply();

			WW3D::Enable_Texturing(old_enable);
			WW3D::Enable_Coloring(0);

			ShaderClass::Invalidate();
		}
		else
		{
			//old W3D custom rendering code.

			//Disable writes to color buffer to save memory bandwidth - we only need Z.
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_COLOR_WRITE_MASK, 0);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_Z_BIAS, 0);
			Customized_Render(rinfo);
			Flush(rinfo);
			//Re-enable writes to color buffer.
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_COLOR_WRITE_MASK, rts::render::GAME_COLOR_WRITE_RED|rts::render::GAME_COLOR_WRITE_GREEN|rts::render::GAME_COLOR_WRITE_BLUE);

			switch (Get_Extra_Pass_Polygon_Mode()) {
			case EXTRA_PASS_LINE:
				WW3D::Enable_Texturing(false);
				rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_FILL_MODE, rts::render::GAME_RENDER_FILL_WIREFRAME);
				rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_Z_BIAS, 7);
				Customized_Render(rinfo);
				break;
			case EXTRA_PASS_CLEAR_LINE:
				rts::render::GameRenderColor clearColor;
				clearColor.red = 0.0f;
				clearColor.green = 0.0f;
				clearColor.blue = 0.0f;
				clearColor.alpha = 0.0f;
				(void)rts::render::ClearGameRenderTargets(true, false, clearColor, 0.0f);	// Clear color but not z
				WW3D::Enable_Texturing(false);
				WW3D::Enable_Coloring(0xff008000);
				rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_FILL_MODE, rts::render::GAME_RENDER_FILL_WIREFRAME);
				rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_Z_BIAS, 7);
				Customized_Render(rinfo);
				break;
			}
			Flush(rinfo);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_FILL_MODE, rts::render::GAME_RENDER_FILL_SOLID);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_Z_BIAS, 0);
			WW3D::Enable_Texturing(old_enable);
			WW3D::Enable_Coloring(0);
			ShaderClass::Invalidate();
		}
	}
}

//=============================================================================
// RTS3DScene::Customized_Renderer
//=============================================================================
/** Custom render method for the RTS3DScene, custom render properties for our
  * particular game go here */
//=============================================================================
void RTS3DScene::Customized_Render( RenderInfoClass &rinfo )
{
	rts::frame_timing::Scope customizedRenderTiming(
		rts::frame_timing::RendererSceneCustomizedRender);
	rts::producer_cpu::Scope producerCpuSceneCustomized(rts::producer_cpu::SceneCustomized);
#ifdef DIRTY_CONDITION_FLAGS
	StDrawableDirtyStuffLocker lockDirtyStuff;
#endif

	RenderObjClass *terrainObject=nullptr,*robj;
#if defined(_WIN64) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	m_dynamicLightOrder.invalidate();
#endif
	m_translucentObjectsCount = 0;	//start of new frame so no translucent objects
	m_occludedObjectsCount = 0;

	const Int localPlayerIndex = rts::getObservedOrLocalPlayerIndex_Safe();

#define USE_LIGHT_ENV 1

   if (!Visibility_Checked) {
      // set the visibility bit in all render objects in all layers.
	   Visibility_Check(&rinfo.Camera);
#ifdef USE_NON_STENCIL_OCCLUSION
	   flagOccludedObjects(&rinfo.Camera);
#endif
   }
   Visibility_Checked = false;

#if defined(RTS_ZH_POSE_PAGE)
	if (auto *window = rts::animation::PosePageWindow::Pending) {
		if (m_numPotentialOccludees >= 64 && m_numPotentialOccluders && m_potentialOccludees)
			window->Start([&](auto &page, const auto &stream) {
				for (int i = 0; i < m_numPotentialOccludees; ++i) {
					auto *object = m_potentialOccludees[i];
					if (object && typeid(*object) == typeid(HLodClass))
						static_cast<HLodClass *>(object)->Seed_Pose_Page(page, stream);
				}
			});
	}
#endif

	rts::producer_cpu::Scope producerCpuSceneUpdate(rts::producer_cpu::SceneUpdate);
	RefRenderObjListIterator it(&UpdateList);
	// allow all objects in the update list to do their "every frame" processing
	for (it.First(); !it.Is_Done(); it.Next()) {
		RenderObjClass * robj = it.Peek_Obj();
		if (robj->Class_ID() == RenderObjClass::CLASSID_TILEMAP)
			terrainObject=robj;	//found terrain object, store for later.
		if (!ShaderClass::Is_Backface_Culling_Inverted()) {
			// If we are doing water mirror, we draw with backface culling inverted.  In this case,
			// we only want to call On_Frame_Update if we aren't drawing water, as otherwise
			// we get 2 frame updates per frame, and it screws up the particle emitters.
			it.Peek_Obj()->On_Frame_Update();
		}
	}
	producerCpuSceneUpdate.finish();

	//terrain needs to be rendered first
	if (terrainObject)	// Don't check visibility - terrain is always visible. jba.
	{
		rts::producer_cpu::Scope producerCpuSceneTerrain(rts::producer_cpu::SceneTerrain);
		robj=terrainObject;
		rinfo.light_environment = nullptr;		// Terrain is self lit.
		rinfo.Camera.Set_User_Data(this);	//pass the scene to terrain via user data.
		if (m_customPassMode == SCENE_PASS_DEFAULT && m_shroudMaterialPass)
		{
			rinfo.Push_Material_Pass(m_shroudMaterialPass);
			robj->Render(rinfo);
			rinfo.Pop_Material_Pass();
		}
		else if (m_customPassMode == SCENE_PASS_ALPHA_MASK && m_maskMaterialPass)
		{
			rinfo.Push_Material_Pass(m_maskMaterialPass);
			robj->Render(rinfo);
			rinfo.Pop_Material_Pass();
		}
		else
		robj->Render(rinfo);
	}

	if (m_drawTerrainOnly) {
		return;
	}
#ifdef EXTENDED_STATS
	if (rts::render::GetGameDebugRenderStats().disableObjects) {
		return;
	}
#endif

	// Publish completed terrain draws while the render list is processed.
	if (terrainObject)
		rts::render::PublishGamePendingDraws();

	// loop through all render objects in the list:
	rts::producer_cpu::Scope producerCpuSceneObjects(rts::producer_cpu::SceneObjects);
#ifdef RTS_ZH_POSE_PAGE
	rts::local_motion::Scene::take(rinfo.Camera);
#endif
	for (it.First(&RenderList); !it.Is_Done();)
	{
		// get the render object
		robj = it.Peek_Obj();
 		it.Next();	//advance to next object in case this one gets deleted during renderOneObject().

		if (robj->Class_ID() == RenderObjClass::CLASSID_TILEMAP)
			continue;	//we already rendered terrain

		if (robj->Is_Really_Visible()) {
			DrawableInfo *drawInfo = (DrawableInfo *)robj->Get_User_Data();
			Drawable *draw=nullptr;
			if (drawInfo)
				draw = drawInfo->m_drawable;
#ifdef USE_NON_STENCIL_OCCLUSION
			if (!(draw && drawInfo->m_flags & DrawableInfo::ERF_DELAYED_RENDER))	//model rendering is delayed for some reason until end of normal scene
#else
			if (!(draw && drawInfo->m_flags & (DrawableInfo::ERF_DELAYED_RENDER|DrawableInfo::ERF_POTENTIAL_OCCLUDER|DrawableInfo::ERF_IS_NON_OCCLUDER_OR_OCCLUDEE)))	//in this mode we delay almost all objects in order to do correct sorting with stencil.
#endif
				renderOneObject(rinfo, robj, localPlayerIndex);
		}
	}
	producerCpuSceneObjects.finish();

	//Tell shadow manager to render shadows at the end of this frame
	//Don't draw shadows if there is no terrain present.
	if (TheW3DShadowManager && terrainObject && !ShaderClass::Is_Backface_Culling_Inverted() &&
		Get_Extra_Pass_Polygon_Mode() == EXTRA_PASS_DISABLE)
	{
		TheW3DShadowManager->queueShadows(TRUE);
	}

	// only render particles once per frame
	if (terrainObject != nullptr && TheParticleSystemManager != nullptr &&
		Get_Extra_Pass_Polygon_Mode() == EXTRA_PASS_DISABLE)
	{
		TheParticleSystemManager->queueParticleRender();
	}
}

/**Convert a player index to a color index, we use this because color indices are
assigned in left-right binary flipped fashion so as not to occupy lower bits unless
necessary.  This is used because lower bits are free for use by stencil shadow
rendering*/
#define NUMBER_PLAYER_COLOR_BITS 4	//need 4 bits to encode 8 players because indices start at 1 (not 0).
Int playerIndexToColorIndex(Int playerIndex)
{
	Int tmp=playerIndex;
	Int result=0;
	Int flippedPosition;

	//Player index is stored in 4 bits
	for (Int i=0; i<NUMBER_PLAYER_COLOR_BITS; i++)
	{
		flippedPosition = NUMBER_PLAYER_COLOR_BITS-1-i;	//correct position of bit after it's flipped left/right

		if (flippedPosition > i)
		{
			//shifting left
			result |= (tmp & (1<<i))<<(flippedPosition-i);
		}
		else
		{
			//shifting right
			result |= (tmp & (1<<i))>>(i-flippedPosition);
		}
	}
	return result;
}

/**Utility function used to render a full screen quad with the specified color and
stencil mask*/
void renderStenciledPlayerColor( UnsignedInt color, UnsignedInt stencilRef, Bool clear=FALSE)
{
	struct _TRANSLITVERTEX {
	    Vector4 p;
		DWORD color;   // diffuse color
	} v[4];

	Int xpos, ypos, width, height;

	TheTacticalView->getOrigin(&xpos,&ypos);
	width=TheTacticalView->getWidth();
	height=TheTacticalView->getHeight();

    v[0].p.Set(xpos+width, ypos+height, 0.0f, 1.0f );
    v[1].p.Set(xpos+width, 0, 0.0f, 1.0f );
    v[2].p.Set(xpos, ypos+height, 0.0f, 1.0f );
    v[3].p.Set(xpos,  0, 0.0f, 1.0f );
    v[0].color = color;
    v[1].color = color;
    v[2].color = color;
    v[3].color = color;

	rts::render::SetGameShader(PlayerColorShader);
	VertexMaterialClass *vmat=VertexMaterialClass::Get_Preset(VertexMaterialClass::PRELIT_DIFFUSE);
	rts::render::SetGameMaterial(vmat);
	REF_PTR_RELEASE(vmat);
	rts::render::ApplyGameRenderStateChanges();	//force update all render states

	if (!rts::render::IsGameRendererInitialized() ||
		!rts::render::IsGameRenderTargetOperational())
		return;	//need an initialized, operational renderer to render anything.

	//draw polygons like this is very inefficient but for only 2 triangles, it's
	//not worth bothering with index/vertex buffers.
	rts::render::SetGameVertexShader(
		rts::render::GAME_VERTEX_XYZRHW | rts::render::GAME_VERTEX_DIFFUSE);

	// Set stencil states
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_ENABLE, TRUE);
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_DEPTH_ENABLE, TRUE);
	UnsignedInt oldColorWriteEnable =
		rts::render::GAME_COLOR_WRITE_RED |
		rts::render::GAME_COLOR_WRITE_GREEN |
		rts::render::GAME_COLOR_WRITE_BLUE |
		rts::render::GAME_COLOR_WRITE_ALPHA;
	Bool restoreColorWriteEnable = FALSE;
	if (clear)
	{
		//we want to clear the stencil buffer to some known value wherever a player index is stored
		Int occludedMask=TheW3DShadowManager->getStencilShadowMask();
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE, 0x80808080);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_READ_MASK, occludedMask);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_WRITE_MASK, 0xffffffff);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_FUNCTION,
			rts::render::RENDER_COMPARE_LESS);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_DEPTH_FAIL_OPERATION,
			rts::render::RENDER_STENCIL_REPLACE);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_PASS_OPERATION,
			rts::render::RENDER_STENCIL_REPLACE);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_FAIL_OPERATION,
			rts::render::RENDER_STENCIL_ZERO);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_DEPTH_FUNCTION,
			rts::render::RENDER_COMPARE_NEVER);

		//disable writes to color buffer while preserving the caller's mask.
		rts::render::LegacyLogicalState trackedState;
		if (rts::render::GetTrackedLegacyLogicalState(&trackedState))
		{
			oldColorWriteEnable = trackedState.pipeline.blend.colorWriteMask;
			restoreColorWriteEnable = TRUE;
		}
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_COLOR_WRITE_MASK, 0);
	}
	else
	{
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE, stencilRef);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_READ_MASK, 0xffffffff);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_WRITE_MASK, 0xffffffff);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_FUNCTION,
			rts::render::RENDER_COMPARE_EQUAL);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_DEPTH_FAIL_OPERATION,
			rts::render::RENDER_STENCIL_KEEP);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_PASS_OPERATION,
			rts::render::RENDER_STENCIL_KEEP);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_FAIL_OPERATION,
			rts::render::RENDER_STENCIL_KEEP);

		//Make occluded pixels transparent
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_ALPHA_BLEND_ENABLE, TRUE);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_SOURCE_BLEND,
			rts::render::RENDER_BLEND_SOURCE_ALPHA);
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_DESTINATION_BLEND,
			rts::render::RENDER_BLEND_INVERSE_SOURCE_ALPHA);
	}

	(void)rts::render::DrawGamePrimitiveUP(
		rts::render::GAME_PRIMITIVE_TRIANGLE_STRIP, 2, v,
		sizeof(_TRANSLITVERTEX),
		rts::render::GAME_VERTEX_XYZRHW | rts::render::GAME_VERTEX_DIFFUSE);

	// turn off the stencil buffer
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_ENABLE, FALSE);
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_ALPHA_BLEND_ENABLE, FALSE);	//restore shader state
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_SOURCE_BLEND,
		rts::render::RENDER_BLEND_ONE);
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_DESTINATION_BLEND,
		rts::render::RENDER_BLEND_ZERO);
	rts::render::SetGameRenderState(
		rts::render::GAME_RENDER_STATE_DEPTH_FUNCTION,
		rts::render::RENDER_COMPARE_ALWAYS);

	if (restoreColorWriteEnable)
		rts::render::SetGameRenderState(
			rts::render::GAME_RENDER_STATE_COLOR_WRITE_MASK,
		oldColorWriteEnable);

}

#define MAX_VISIBLE_OCCLUDED_PLAYER_OBJECTS	512 //maximum number of occluded objects permitted per player
void RTS3DScene::flushOccludedObjectsIntoStencil(RenderInfoClass & rinfo)
{
	RenderObjClass *robj;
	Drawable *draw;
	RenderObjClass *playerObjects[MAX_PLAYER_COUNT][MAX_VISIBLE_OCCLUDED_PLAYER_OBJECTS];
	RenderObjClass **lastPlayerObject[MAX_PLAYER_COUNT];
	Int playerColorIndex[MAX_PLAYER_COUNT];
	Int visiblePlayerColors[MAX_PLAYER_COUNT];	///<color assigned to each of the visible players
	Int numObjects;
	Vector3 hsv,rgb;

	Int usedPlayerColorIndex=1;
	Int numVisiblePlayerColors=0;

	//Clear pointers into temporary arrays where each player's objects will be stored.
	//We do this so that all objects are sorted by color which reduces the number of
	//state changes needed when drawing them.
	for (Int i=0; i<MAX_PLAYER_COUNT; i++)
	{
		lastPlayerObject[i]=&playerObjects[i][0];
		playerColorIndex[i]=-1;
	}

	//Assume no player colors are visible and all stencil bits are free for use by shadows.
	TheW3DShadowManager->setStencilShadowMask(0);

	const Int localPlayerIndex = rts::getObservedOrLocalPlayerIndex_Safe();

	if (m_numPotentialOccludees && m_numPotentialOccluders)
	{
		rts::producer_cpu::Scope producerCpuSceneOccludedPlayers(rts::producer_cpu::SceneOccludedPlayers);
#if defined(RTS_ZH_PLAYER_VISIT)
		ScheduleWindow schedule;
		if (ScheduleWindow::Enabled() && m_customPassMode == SCENE_PASS_DEFAULT &&
			Get_Extra_Pass_Polygon_Mode() == EXTRA_PASS_DISABLE) schedule.Start();
		ScenePlayerVisit *visits = ScenePlayerVisit::current();
		if (auto *probe = rts::ShadowAheadProbe::active) probe->collecting = true;
		if (auto *window = rts::ShadowOverlapWindow::active) rts::ShadowOverlapCapture::collecting = window->page;
		const rts::render::PlayerVisitPrefetch hint;
		const bool reuseHints = visits && rts::render::PlayerHintReuseEnabled();
		unsigned prepared = 0;
#endif
		const auto renderPlayerObject = [&](RenderObjClass *object) {
#if defined(RTS_ZH_PLAYER_VISIT)
			if (visits) {
				rts::render::PlayerVisitTable::Capture capture(visits->table, object, prepared);
				renderOneObject(rinfo, object, localPlayerIndex);
				return;
			}
#endif
			renderOneObject(rinfo, object, localPlayerIndex);
		};
		const auto flushPlayerMeshes = [&]([[maybe_unused]] int player, [[maybe_unused]] int stencil,
			[[maybe_unused]] bool translucent = false) {
#if defined(RTS_ZH_PLAYER_VISIT)
			if (auto *window = rts::ShadowOverlapWindow::active) window->Flush();
			if (auto *probe = rts::ShadowAheadProbe::active)
				probe->Flush([] { LARGE_INTEGER t; return QueryPerformanceCounter(&t) ? t.QuadPart : 0LL; });
#endif
			rts::producer_cpu::Scope scope(rts::producer_cpu::ScenePlayerMeshFlush);
#if defined(RTS_ZH_PLAYER_VISIT)
			if (schedule.probe) {
				rts::mesh_schedule::Flush measured(schedule.probe, player, stencil, translucent);
				rts::render::FlushGameRenderMeshes();
				return;
			}
#endif
			rts::render::FlushGameRenderMeshes();
		};
		//bucket sort all possibly occluded objects by player index/color.
		Int k=0;
		for (; k<m_numPotentialOccludees; k++)
		{
#if defined(RTS_ZH_PLAYER_VISIT)
			if (visits && m_numPotentialOccludees - k > 8) {
				const bool matched = visits->table.gather(m_potentialOccludees[k + 8], hint);
				if (visits->diagnostics) {
					++visits->gathers;
					visits->matches += matched;
				}
			}
#endif
			robj=m_potentialOccludees[k];

			DrawableInfo *info = static_cast<DrawableInfo *>(robj->Get_User_Data());
			draw = info->m_drawable;
			Object *object=draw->getObject();

			Int index=object->getControllingPlayer()->getPlayerIndex();

			if ((lastPlayerObject[index]-&playerObjects[index][0]) >= MAX_VISIBLE_OCCLUDED_PLAYER_OBJECTS)
			{
				DEBUG_CRASH(("Exceeded Maximum Number of potentially occluded models"));
				continue;
			}

			*lastPlayerObject[index] = robj;
#if defined(RTS_ZH_PLAYER_VISIT)
			if (visits) visits->table.remember(robj, draw, object, object->friend_getConstPartitionData(), info);
#endif
			lastPlayerObject[index]++;	//increment to next object
		}

		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_ENABLE, TRUE);
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_DEPTH_ENABLE, TRUE);
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_READ_MASK, 0xffffffff);
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_WRITE_MASK, 0xffffffff);
		//Always store player index into stencil unless it is occluded by another
		//player's potentially occluded objects.
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_FUNCTION, rts::render::RENDER_COMPARE_ALWAYS);
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_DEPTH_FAIL_OPERATION, rts::render::RENDER_STENCIL_KEEP);
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_FAIL_OPERATION, rts::render::RENDER_STENCIL_KEEP);
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_PASS_OPERATION, rts::render::RENDER_STENCIL_REPLACE);

#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
		static const bool publishPlayers = [] {
			const char *value = rts::performance::Option("RTS_PLAYER_PUBLISH");
			return value && value[0] == '1' && !value[1];
		}();
		unsigned completedGroups = 0;
#endif
		//Find out which player indices are actually used and remap them to
		//a color index.  Render all objects using the same color index at once.
		//We render potential occludees first because this allows them to z-sort correctly
		//when they are behind an occluder.
		for (k=0; k<MAX_PLAYER_COUNT; k++)
		{
			if ((numObjects=lastPlayerObject[k]-&playerObjects[k][0]) != 0)
			{
				//this player has some objects so draw them using his color index.
				if (playerColorIndex[k]==-1)	//color index not assigned yet?
				{
					//assign a new color index to this player
					playerColorIndex[k]=playerIndexToColorIndex(usedPlayerColorIndex++);
					//assign a color to this index by copying it from the controlling player
					//of all objects in this list.
					draw = ((DrawableInfo *)playerObjects[k][0]->Get_User_Data())->m_drawable;
					Object *object=draw->getObject();

					Int color=object->getControllingPlayer()->getPlayerColor();
					RGB_To_HSV(hsv,Vector3(((color>>16)&0xff)/255.0f,((color>>8)&0xff)/255.0f,(color &0xff)/255.0f));
					hsv.Z*=TheGlobalData->m_occludedLuminanceScale;
					HSV_To_RGB(rgb,hsv);
					visiblePlayerColors[numVisiblePlayerColors++]=rts::render::ConvertGameColorClamp(Vector4(rgb.X, rgb.Y, rgb.Z, 0.5f));
				}

				Int thisPlayerColorIndex=playerColorIndex[k];

				//Store this object's color index into bits 3-6 of stencil buffer
				rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE, thisPlayerColorIndex<<3);

				//Render all of this player's objects for which we care when they are occluded.
				RenderObjClass **renderList=&playerObjects[k][0];
#if defined(RTS_ZH_PLAYER_VISIT)
				// Carry only the predicted leaf count across the three-object
				// lookahead. Never reuse a previous player's hints.
				unsigned lookahead[3] = {};
#endif
				for (Int j=0; j<numObjects; j++)
				{
#if defined(RTS_ZH_PLAYER_VISIT)
					unsigned count = 0;
					if (visits && numObjects - j > 3) {
						count = visits->table.prepare(renderList[3], hint);
						if (visits->diagnostics) {
							++visits->objects;
							visits->leaves += count;
						}
					}
					if (reuseHints) {
						prepared = lookahead[j % 3];
						lookahead[j % 3] = count;
					}
#endif
					DrawableInfo *drawInfo=((DrawableInfo *)(*renderList)->Get_User_Data());
					if (drawInfo->m_flags & DrawableInfo::ERF_IS_TRANSLUCENT)
					{
						// TheSuperHackers @info This only draws the occlusion of translucent objects.
						flushPlayerMeshes(k, thisPlayerColorIndex);	//render all the submitted meshes using current stencil function
						SHD_FLUSH;
						//Disable writing to color buffer since translucent objects are rendered at end of frame.
						rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_FUNCTION, rts::render::RENDER_COMPARE_NEVER);	//never allow frame buffer writes.
						rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_FAIL_OPERATION, rts::render::RENDER_STENCIL_REPLACE);	//always replace existing stencil value
						renderPlayerObject(*renderList);
						flushPlayerMeshes(k, thisPlayerColorIndex, true);	//render all the submitted meshes using current stencil function
						SHD_FLUSH;
						rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_FAIL_OPERATION, rts::render::RENDER_STENCIL_KEEP);
						rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_FUNCTION, rts::render::RENDER_COMPARE_ALWAYS);
					}
					else
					{
						renderPlayerObject(*renderList);
					}
					renderList++;	//advance to next object
				}

				flushPlayerMeshes(k, thisPlayerColorIndex);	//render all the submitted meshes using current stencil function
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
				// Give the render owner a complete prefix while we prepare later
				// players. Do not split a translucent override. If no packet is
				// free the owner leaves this prefix in the producer's hands.
				++completedGroups;
				if (publishPlayers && (completedGroups == 1 || completedGroups == 5))
					rts::render::PublishGamePendingDraws();
#endif
			}
		}
#if defined(RTS_ZH_PLAYER_VISIT)
		if (auto *probe = rts::ShadowAheadProbe::active) probe->collecting = false;
		rts::ShadowOverlapCapture::collecting = nullptr;
		schedule.Finish();
#endif
		producerCpuSceneOccludedPlayers.finish();
		//Stencil buffer is now filled with color indices of potentially occluded objects.  We now draw
		//non-occluder or occludee objects such as small rocks, shrubs, etc. which we don't care about
		//but need to render here so that they don't interfere with building occlusion.
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_ENABLE, FALSE);	//these objects are not stored in stencil
		RenderObjClass **nonOccluderOrOccludeeList=m_nonOccludersOrOccludees;
		for (k=0; k<m_numNonOccluderOrOccludee; k++)
		{
			renderOneObject(rinfo, (*nonOccluderOrOccludeeList), localPlayerIndex);
			nonOccluderOrOccludeeList++;	//advance to next one
		}
		rts::render::FlushGameRenderMeshes();	//render all the submitted meshes using current stencil function

		//Stencil buffer is now filled with color indices of potentially occluded objects.  We now draw
		//occluder objects so they cover up and modify stencil MSB wherever they are in front of other objects.
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_ENABLE, TRUE);
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_DEPTH_ENABLE, TRUE);
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE, 0xffffffff);
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_READ_MASK, 0xffffffff);	//isolate lowest player color
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_WRITE_MASK, 0x80);	//only write to MSB
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_FUNCTION, rts::render::RENDER_COMPARE_ALWAYS);	//check if player colors stored in pixel
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_DEPTH_FAIL_OPERATION, rts::render::RENDER_STENCIL_KEEP);
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_FAIL_OPERATION, rts::render::RENDER_STENCIL_KEEP);
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_PASS_OPERATION, rts::render::RENDER_STENCIL_REPLACE);

		//Render all potential occluders on top of already rendered potential occludees.
		RenderObjClass **occluderList=m_potentialOccluders;
		for (k=0; k<m_numPotentialOccluders; k++)
		{
			renderOneObject(rinfo, (*occluderList), localPlayerIndex);
			occluderList++;	//advance to next one
		}

		rts::render::FlushGameRenderMeshes();	//render all the submitted meshes using current stencil function

		//We now have a stencil buffer where pixels that are occluded have a bit pattern of 1INDX000.
		//INDX contains the occluded player's color index.  We walk through all the player colors and
		//draw them wherever the stencil matches the color's index.
		Int usedPlayerColorBits=0;
		for (k=0; k<numVisiblePlayerColors; k++)
		{
			Int color=visiblePlayerColors[k];
			Int stencilRef=(playerIndexToColorIndex(k+1)<<3)|0x80;
			renderStenciledPlayerColor(color,stencilRef);
			usedPlayerColorBits |= stencilRef;	//keep track of all bits used for occlusion/player colors.
		}

		TheW3DShadowManager->setStencilShadowMask(usedPlayerColorBits);
		if (numVisiblePlayerColors >= 8 && TheGlobalData->m_useShadowVolumes)
		{
			//for cases where we have 8 or more visible players, we're only left with 3 bits to store
			//stencil shadows.  That's probably not enough since it will only allow 7 overlapping shadows.
			//So we clear the stencil buffer, leaving only the MSB set on any occluded player pixels so that
			//shadow code knows not to overwrite these pixels.
			renderStenciledPlayerColor(0,0, TRUE);
			TheW3DShadowManager->setStencilShadowMask(0x80808080);	//msb indicates occluded player pixels so ignore it when filling screen with shadow
		}

		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_ENABLE, FALSE);
	}
	else
	if (m_numNonOccluderOrOccludee || m_numPotentialOccluders || m_numPotentialOccludees)
	{
		//no occluded objects so don't need to render anything special.  Just draw the queued up
		//objects like normal because they were skipped in the main scene traversal.

		RenderObjClass **occludeeList=m_potentialOccludees;
		Int k=0;
		for (; k<m_numPotentialOccludees; k++)
		{
			// TheSuperHackers @bugfix xezon 18/10/2025 No longer draws translucent objects
			// as non-translucent ones here. They are drawn in another pass.
			DrawableInfo *drawInfo = static_cast<DrawableInfo *>((*occludeeList)->Get_User_Data());
			if ((drawInfo->m_flags & DrawableInfo::ERF_IS_TRANSLUCENT) == 0)
			{
				renderOneObject(rinfo, (*occludeeList), localPlayerIndex);
			}
			occludeeList++;	//advance to next one
		}

		RenderObjClass **occluderList=m_potentialOccluders;
		for (k=0; k<m_numPotentialOccluders; k++)
		{
			renderOneObject(rinfo, (*occluderList), localPlayerIndex);
			occluderList++;	//advance to next one
		}

		RenderObjClass **nonOccluderOrOccludeeList=m_nonOccludersOrOccludees;
		for (k=0; k<m_numNonOccluderOrOccludee; k++)
		{
			renderOneObject(rinfo, (*nonOccluderOrOccludeeList), localPlayerIndex);
			nonOccluderOrOccludeeList++;	//advance to next one
		}
		rts::render::FlushGameRenderMeshes();	//render all the submitted meshes using current stencil function
	}

	//Reset scene ambient because we sometimes mess around with it to make objects
	//glow, etc. when processing drawables.  This is a good place to do it because this
	//function gets called right after we flush regular render objects.
	PublishSceneAmbient(this->Get_Ambient_Light());
}

/*Version which does not require stencil buffer*/
void RTS3DScene::flushOccludedObjects(RenderInfoClass & rinfo)
{
	RenderObjClass *robj;
	Drawable *draw;

	TheW3DShadowManager->setStencilShadowMask(0);

	if (m_occludedObjectsCount)
	{
		const Int localPlayerIndex = rts::getObservedOrLocalPlayerIndex_Safe();

		if (rts::render::GameRendererSupportsStencil())	//just in case we have shadows, disable them over occluded pixels.
		{
			//Set all stencil pixels of potentially occluded objects to 128.
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_ENABLE, TRUE);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_DEPTH_ENABLE, TRUE);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE, 128);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_READ_MASK, 0xffffffff);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_WRITE_MASK, 0xffffffff);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_DEPTH_FAIL_OPERATION, rts::render::RENDER_STENCIL_KEEP);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_FAIL_OPERATION, rts::render::RENDER_STENCIL_KEEP);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_PASS_OPERATION, rts::render::RENDER_STENCIL_REPLACE);
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_FUNCTION, rts::render::RENDER_COMPARE_ALWAYS);
		}

		//First draw all the solid colored models
		///@todo: Optimize this so that the extra passes don't actually install the material since it's all the same.
		rinfo.Push_Override_Flags(RenderInfoClass::RINFO_OVERRIDE_ADDITIONAL_PASSES_ONLY);	//disable textures
		Int i=0;
		for (; i<m_occludedObjectsCount; i++)
		{
			robj=m_potentialOccludees[i];

			draw = ((DrawableInfo *)robj->Get_User_Data())->m_drawable;
			Object *object=draw->getObject();

			Int index=object->getControllingPlayer()->getPlayerIndex();

			rinfo.Push_Material_Pass(m_occludedMaterialPass[index]);
			robj->Render(rinfo);
			rinfo.Pop_Material_Pass();
		}
		rinfo.Pop_Override_Flags();
		rts::render::FlushGameRenderMeshes();

		//Now draw the normal models so they cover up the colored models on any pixels that

		//Now draw the normal models so they cover up the colored models on any pixels that
		//Normal models will clear stencil value from 128 back to 0 where the object pixels are
		//not occluded but will leave  128 in stencil where still occluded.
		if (rts::render::GameRendererSupportsStencil())
			rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE, 0);

		for (i=0; i<m_occludedObjectsCount; i++)
		{
			robj=m_potentialOccludees[i];
			renderOneObject(rinfo, robj, localPlayerIndex);//WW3D::Render(*robj,rinfo);
		}

		//Flush all the submitted translucent objects.
		rts::render::FlushGameRenderMeshes();
		m_occludedObjectsCount = 0;
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_STENCIL_ENABLE, FALSE);
		TheW3DShadowManager->setStencilShadowMask(0x80808080);	//upper MSB always contains flag indicating occluded player color.
	}

	//Reset scene ambient because we sometimes mess around with it to make objects
	//glow, etc. when processing drawables.  This is a good place to do it because this
	//function gets called right after we flush regular render objects.
	PublishSceneAmbient(this->Get_Ambient_Light());
}

void RTS3DScene::flushTranslucentObjects(RenderInfoClass & rinfo)
{
	RenderObjClass *robj;
	Drawable *draw;

	if (m_translucentObjectsCount)
	{
		const Int localPlayerIndex = rts::getObservedOrLocalPlayerIndex_Safe();

		for (Int i=0; i<m_translucentObjectsCount; i++)
		{
			robj=m_translucentObjectsBuffer[i];
			draw = ((DrawableInfo *)robj->Get_User_Data())->m_drawable;

			rinfo.alphaOverride = draw->getEffectiveOpacity();

			renderOneObject(rinfo, robj, localPlayerIndex);//WW3D::Render(*robj,rinfo);
		}

		//Flush all the submitted translucent objects.
		rts::render::FlushGameRenderMeshes();
		WW3D::Render_And_Clear_Static_Sort_Lists(rinfo);	//draws things like water
		rinfo.alphaOverride = 1.0f;	//disable forced alpha
		m_translucentObjectsCount = 0;
	}

	//Reset scene ambient because we sometimes mess around with it to make objects
	//glow, etc. when processing drawables.  This is a good place to do it because this
	//function gets called right after we flush regular render objects.
	PublishSceneAmbient(this->Get_Ambient_Light());
}

//=============================================================================
// RTS3DScene::addDynamicLight
//=============================================================================
/** Adds a dynamic light. */
//=============================================================================
void RTS3DScene::addDynamicLight(W3DDynamicLight * obj)
{
#if defined(_WIN64) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	m_dynamicLightOrder.invalidate();
#endif
	m_dynamicLightList.Add(obj);
	UpdateList.Add(obj);
}

//=============================================================================
// RTS3DScene::addDynamicLight
//=============================================================================
/** Adds a dynamic light. */
//=============================================================================
W3DDynamicLight * RTS3DScene::getADynamicLight()
{
	RefRenderObjListIterator dynaLightIt(&m_dynamicLightList);
	W3DDynamicLight *pLight;
	for (dynaLightIt.First(); !dynaLightIt.Is_Done(); dynaLightIt.Next())
	{
		pLight = (W3DDynamicLight*)dynaLightIt.Peek_Obj();
		if (!pLight->isEnabled()) {
			pLight->setEnabled(true);
			return(pLight);
		}
	}
	pLight = NEW_REF(W3DDynamicLight, ());
	addDynamicLight( pLight );
	pLight->Release_Ref();
	pLight->setEnabled(true);
	return(pLight);
}

//=============================================================================
// RTS3DScene::removeDynamicLight
//=============================================================================
/** Removes a dynamic light. */
//=============================================================================
void RTS3DScene::removeDynamicLight(W3DDynamicLight * obj)
{
#if defined(_WIN64) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	m_dynamicLightOrder.invalidate();
#endif
	m_dynamicLightList.Remove(obj);
}

//=============================================================================
// RTS3DScene::doRender
//=============================================================================
/** Render the scene */
//=============================================================================
void RTS3DScene::doRender( CameraClass * cam )
{
	m_camera = cam;
	DRAW();
	m_camera = nullptr;

}

//=============================================================================
// RTS3DScene::draw
//=============================================================================
/** Customized render for the 2d scene management */
//=============================================================================
void RTS3DScene::draw()
{
	if (m_camera == nullptr) {
		DEBUG_CRASH(("Null m_camera in RTS3DScene::draw"));
		return;
	}
	WW3D::Render( this, m_camera );
}


///////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////

//=============================================================================
// RTS2DScene::RTS2DScene
//=============================================================================
/** */
//=============================================================================
RTS2DScene::RTS2DScene()
{
	setName("RTS2DScene");
	m_status = NEW_REF( W3DStatusCircle, () );
	Add_Render_Object( m_status );
}

//=============================================================================
// RTS2DScene::~RTS2DScene
//=============================================================================
/** */
//=============================================================================
RTS2DScene::~RTS2DScene()
{
	this->Remove_Render_Object(m_status);
	REF_PTR_RELEASE(m_status);
}

//=============================================================================
// RTS2DScene::Custimized_Render
//=============================================================================
/** Customized render for the 2d scene management */
//=============================================================================
void RTS2DScene::Customized_Render( RenderInfoClass &rinfo )
{
	// call simple scene class renderer
	SimpleSceneClass::Customized_Render( rinfo );
}

//=============================================================================
// RTS2DScene::doRender
//=============================================================================
/** Render the scene */
//=============================================================================
void RTS2DScene::doRender( CameraClass * cam )
{
	m_camera = cam;
	DRAW();
	m_camera = nullptr;
}

//=============================================================================
// RTS2DScene::draw
//=============================================================================
/** Customized render for the 2d scene management */
//=============================================================================
void RTS2DScene::draw()
{
	if (m_camera == nullptr) {
		DEBUG_CRASH(("Null m_camera in RTS2DScene::draw"));
		return;
	}
	WW3D::Render( this, m_camera );
}



///////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////

//=============================================================================
// RTS3DInterfaceScene::RTS3DInterfaceScene
//=============================================================================
/** */
//=============================================================================
RTS3DInterfaceScene::RTS3DInterfaceScene()
{
}

//=============================================================================
// RTS3DInterfaceScene::~RTS3DInterfaceScene
//=============================================================================
/** */
//=============================================================================
RTS3DInterfaceScene::~RTS3DInterfaceScene()
{
}

//=============================================================================
// RTS3DInterfaceScene::Custimized_Render
//=============================================================================
/** Customized render for the 3d interface scene management */
//=============================================================================
void RTS3DInterfaceScene::Customized_Render( RenderInfoClass &rinfo )
{
	// call simple scene class renderer
	SimpleSceneClass::Customized_Render( rinfo );
}



/// The following is an :archive" of a partial attempt at detecting the mapshroud hack
/*
 *

void RTS3DScene::Visibility_Check(CameraClass * camera)
{
#ifdef DIRTY_CONDITION_FLAGS
	StDrawableDirtyStuffLocker lockDirtyStuff;
#endif

	RefRenderObjListIterator it(&RenderList);
	DrawableInfo *drawInfo = nullptr;
	Drawable	*draw = nullptr;
	RenderObjClass * robj;

	m_numPotentialOccluders=0;
	m_numPotentialOccludees=0;
	m_translucentObjectsCount=0;
	m_numNonOccluderOrOccludee=0;

	Int currentFrame=0;
	if (TheGameLogic) currentFrame = TheGameLogic->getFrame();
	if (currentFrame <= TheGlobalData->m_defaultOcclusionDelay)
		currentFrame = TheGlobalData->m_defaultOcclusionDelay+1;	//make sure occlusion is enabled when game starts (frame 0).


	if (ShaderClass::Is_Backface_Culling_Inverted())
	{	//we are rendering reflections
		///@todo: Have better flag to detect reflection pass

		// Loop over all top-level RenderObjects in this scene. If the bounding sphere is not in front
		// of all the frustum planes, it is invisible.
		for (it.First(); !it.Is_Done(); it.Next()) {

			robj = it.Peek_Obj();

			draw=nullptr;
			drawInfo = (DrawableInfo *)robj->Get_User_Data();
			if (drawInfo)
				draw=drawInfo->m_drawable;

			if( draw )
			{
				if (robj->Is_Force_Visible()) {
					robj->Set_Visible(true);
				} else {
					robj->Set_Visible(draw->getDrawsInMirror() && !camera->Cull_Sphere(robj->Get_Bounding_Sphere()));
				}
			}
			else
			{	//perform normal culling on non-drawables
				if (robj->Is_Force_Visible()) {
					robj->Set_Visible(true);
				} else {
					robj->Set_Visible(!camera->Cull_Sphere(robj->Get_Bounding_Sphere()));
				}
			}
		}
	}
	else
	{

		// Loop over all top-level RenderObjects in this scene. If the bounding sphere is not in front
		// of all the frustum planes, it is invisible.
		for (it.First(); !it.Is_Done(); it.Next()) {

			robj = it.Peek_Obj();

			if (robj->Is_Force_Visible()) {
				robj->Set_Visible(true);
			} else if (robj->Is_Hidden()) {
				robj->Set_Visible(false);
			} else {

				UnsignedByte isVisible = 0;


        //Cheater Foil
        isVisible |= (UnsignedByte)(camera->Cull_Sphere(robj->Get_Bounding_Sphere()) == FALSE);
        isVisible |= (UnsignedByte)(draw->isDrawableEffectivelyHidden());
        isVisible |= (draw->getFullyObscuredByShroudWithCheatSpy());
				robj->Set_VisibleWithCheatSpy(isVisible);
				if (robj->Is_VisibleWithCheatSpy())//this will clear for the bit set above

				{	//need to keep track of occluders and ocludees for subsequent code.
					drawInfo = (DrawableInfo *)robj->Get_User_Data();
					if (drawInfo && (draw=drawInfo->m_drawable) != nullptr)
					{

//            now handled above in the cheater foil <<<<<<<<<<<<
//						if (draw->isDrawableEffectivelyHidden() || draw->getFullyObscuredByShroud())
//						{	robj->Set_Visible(false);
//							continue;
//						}
						//assume normal rendering.
						drawInfo->m_flags = DrawableInfo::ERF_IS_NORMAL;	//clear any rendering flags that may be in effect.


						if (draw->getEffectiveOpacity() != 1.0f && m_translucentObjectsCount < TheGlobalData->m_maxVisibleTranslucentObjects)
						{	drawInfo->m_flags |= DrawableInfo::ERF_IS_TRANSLUCENT;	//object is translucent
							m_translucentObjectsBuffer[m_translucentObjectsCount++] = robj;
						}
						if (TheGlobalData->m_enableBehindBuildingMarkers && TheGameLogic->getShowBehindBuildingMarkers())
						{
							//visible drawable. Check if it's either an occluder or occludee
							if (draw->isKindOf(KINDOF_STRUCTURE) && m_numPotentialOccluders < TheGlobalData->m_maxVisibleOccluderObjects)
							{	//object which could occlude other objects that need to be visible.
								//Make sure this object is not translucent so it's not rendered twice (from m_potentialOccluders and m_translucentObjectsBuffer)
								if (drawInfo->m_flags ^ DrawableInfo::ERF_IS_TRANSLUCENT)
									m_potentialOccluders[m_numPotentialOccluders++]=robj;
								drawInfo->m_flags |= DrawableInfo::ERF_POTENTIAL_OCCLUDER;
							}
							else
							if (draw->getObject() &&
									(draw->isKindOf(KINDOF_SCORE) || draw->isKindOf(KINDOF_SCORE_CREATE) || draw->isKindOf(KINDOF_SCORE_DESTROY) || draw->isKindOf(KINDOF_MP_COUNT_FOR_VICTORY)) &&
									(draw->getObject()->getSafeOcclusionFrame()) <= currentFrame && m_numPotentialOccludees < TheGlobalData->m_maxVisibleOccludeeObjects)
							{	//object which could be occluded but still needs to be visible.
								//We process transucent units twice (also in m_translucentObjectsBuffer) because we need to see them when occluded.
								m_potentialOccludees[m_numPotentialOccludees++]=robj;
								drawInfo->m_flags |= DrawableInfo::ERF_POTENTIAL_OCCLUDEE;
							}
							else
							if (drawInfo->m_flags == DrawableInfo::ERF_IS_NORMAL && m_numNonOccluderOrOccludee < TheGlobalData->m_maxVisibleNonOccluderOrOccludeeObjects)
							{	//regular object with no custom effects but still needs to be delayed to get the occlusion feature to work correctly.
								//Make sure this object is not translucent so it's not rendered twice (from m_potentialOccluders and m_translucentObjectsBuffer)
								if (drawInfo->m_flags ^ DrawableInfo::ERF_IS_TRANSLUCENT)	//make sure not translucent
									m_nonOccludersOrOccludees[m_numNonOccluderOrOccludee++]=robj;
								drawInfo->m_flags |= DrawableInfo::ERF_IS_NON_OCCLUDER_OR_OCCLUDEE;
							}
						}


					}
				}

//				robj->Set_Visible(isVisible); //now handled above in the cheater foil
			}

			///@todo: We're not using LOD yet so I disabled this code. MW
			// Also, should check how multiple passes (reflections) get along
			// with the LOD manager - we're rendering double the load it thinks we are.
			// Prepare visible objects for LOD:
			//	if (robj->Is_Really_Visible()) {
			//			robj->Prepare_LOD(*camera);
			//		}
		}
	}

   Visibility_Checked = true;
}


 *
 */

