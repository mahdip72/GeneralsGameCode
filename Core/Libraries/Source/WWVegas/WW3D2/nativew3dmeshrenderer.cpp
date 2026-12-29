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

/***********************************************************************************************
 ***              C O N F I D E N T I A L  ---  W E S T W O O D  S T U D I O S               ***
 ***********************************************************************************************
 *                                                                                             *
 *                 Project Name : ww3d                                                         *
 *                                                                                             *
 *                     nativew3dmeshrenderer.cpp                        $*
 *                                                                                             *
 *              Original Author:: Greg Hjelstrom                                               *
 *                                                                                             *
 *                       Author : Kenny Mitchell                                               *
 *                                                                                             *
 *                     $Modtime:: 06/27/02 1:27p                                              $*
 *                                                                                             *
 *                    $Revision:: 111                                                         $*
 *                                                                                             *
 * 06/27/02 KM Changes to max texture stage caps																*
 *---------------------------------------------------------------------------------------------*
 * Functions:                                                                                  *
 * - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - - */

//#define ENABLE_CATEGORY_LOG
//#define ENABLE_STRIPING

#include <memory>
#ifdef _WIN64
#include <optional>
#include <cstdlib>
#include <type_traits>
#include <utility>
#include <vector>
#endif
#include "Utility/CppMacros.h"
#include "Lib/NativePerformance.h"
#include "Lib/FrameTimingDiagnostics.h"
#include "Renderer/MeshProfile.h"
#ifdef RTS_HAS_MESH_PROFILE
#include "Lib/ProducerCpuPhaseDiagnostics.h"
#include "NativeMeshSchedule.h"
#include <cstdio>
#endif
#include "dx8renderer.h"
#include "dx8polygonrenderer.h"
#include "dx8vertexbuffer.h"
#include "dx8indexbuffer.h"
#include "NativeW3DMeshCapacity.h"
#include "dx8fvf.h"
#include "dx8rendererdebugger.h"
#include "Renderer/RenderGameClient.h"
#include "WWDebug/wwdebug.h"
#include "WWDebug/wwprofile.h"
#include "WWDebug/wwmemlog.h"
#include "statistics.h"
#include "mesh.h"
#include "meshmdl.h"
#include "texture.h"
#include "WWMath/vp.h"
#include "decalmsh.h"
#include "matpass.h"
#include "camera.h"
#include "stripoptimizer.h"
#include "meshgeometry.h"
#include "mapper.h"
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include "htree.h"
#include "NativeMeshVisit.h"
#include "NativeSkinReuse.h"
#include "NativeSkinPacking.h"
#ifdef RTS_HAS_MESH_TASK_PAGE
#include "NativeSkinLinks.h"
#endif
#include "NativeSkinBatch.h"
#if defined(RTS_HAS_SKIN_STREAM)
#include "NativeSkinStream.h"
#if (defined(_CPPRTTI) || defined(__cpp_rtti)) && !defined(_M_ARM64EC)
#define RTS_SKIN_AHEAD_IMPL
#include "NativeSkinAhead.h"
#if defined(RTS_HAS_MESH_PROFILE) && defined(RTS_HAS_MESH_TASK_PAGE) && defined(RTS_HAS_POSE_WIDE)
#define RTS_HAS_SKIN_SPANS 1
#include "NativeSkinSpans.h"
#endif
#include "hlod.h"
#include <typeinfo>
#endif
#endif
static rts::render::NativeSkinReuse<> skinReuse;
static_assert(sizeof(VertexFormatXYZNDUV2) == rts::render::NativeSkinReuse<>::PackedSize,
	"Skin reuse requires the original XYZNDUV2 packing");
#endif

#ifdef RTS_HAS_MESH_PROFILE
namespace rts::mesh_profile {
namespace {
// No per-scope producer ring records or in-frame I/O. Join by QPC containment
// in scene_player_mesh_flush and producer_frame, since logic frame IDs repeat.
struct Capture
{
	static constexpr unsigned capacity = 4096;
	Row rows[capacity];
	unsigned long long flushes = 0, samples = 0;
	unsigned seed = 1;
	bool inside = false;
	long long frequency;
	char path[MAX_PATH + 96];

	explicit Capture(const producer_cpu::State &state) : frequency(state.frequency)
	{
		std::snprintf(path, sizeof(path), "%s\\mesh-profile-%lu-%lu.csv",
			state.directory, GetCurrentProcessId(), state.owner);
	}

	~Capture()
	{
		if (!samples) return;
		FILE *file = std::fopen(path, "wx");
		if (!file) {
			OutputDebugStringA("Mesh profile export could not create its CSV.\n");
			return;
		}
		std::fprintf(file, "ordinal,frame,begin_qpc,end_qpc,qpc_frequency,valid,"
			"other_qpc,rigid_other_qpc,rigid_setup_qpc,rigid_continuation_qpc,batch_emit_qpc,"
			"skin_other_qpc,skin_pack_qpc,skin_commit_qpc,skin_categories_qpc,"
			"ordinary_world_qpc,material_override_qpc,override_draw_qpc,"
			"rigid_categories,continuations,emissions,skin_pages,total_flushes,overwritten,"
			"ordinary_worlds,tread_attempts,tread_published,tread_lights_only,"
			"material_overrides,mapped_overrides,alpha_overrides,override_draws,"
			"tread_bases,tread_resets,tread_restores\n");
		const auto first = samples > capacity ? samples - capacity : 0;
		for (auto i = first; i < samples; ++i) {
			const Row &r = rows[i % capacity];
			std::fprintf(file, "%llu,%u,%lld,%lld,%lld,%u", r.ordinal, r.frame, r.begin,
				r.last, frequency, unsigned(r.valid));
			for (auto ticks : r.ticks) std::fprintf(file, ",%lld", ticks);
			std::fprintf(file, ",%u,%u,%u,%u,%llu,%llu", r.calls[Setup], r.calls[Continuation],
				r.calls[Emission], r.calls[Packing], flushes, first);
			std::fprintf(file, ",%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u\n", r.calls[OrdinaryWorld],
				r.treadAttempts, r.treadPublished, r.treadLightsOnly, r.calls[MaterialOverride],
				r.mappedOverrides, r.alphaOverrides, r.calls[OverrideDraw],
				r.treadBases, r.treadResets, r.treadRestores);
		}
		const bool failed = std::ferror(file) != 0;
		if (std::fclose(file) || failed)
			OutputDebugStringA("Mesh profile export failed.\n");
	}
};

#if defined(RTS_HAS_SKIN_STREAM)
#define RTS_HAS_SKIN_PAGE_PROFILE 1
// Time the actual streamed writer before attempting a hypothetical deferred
// capture. One row per sampled locked page, exported after the game loop.
struct SkinPage
{
	using Probe = render::SkinSnapshotProbe;
	struct SampleRow {
		unsigned long long ordinal;
		unsigned frame, vertices, streamed, fresh, mode, model, pose, eligible, hits, bones, failures;
		bool direct, valid;
		long long begin, end, streamTicks, eligibleTicks, captureTicks, replayTicks;
		render::SkinEligibilitySample admission;
	};
	struct Trace {
		static constexpr unsigned capacity = 4096;
		SampleRow rows[capacity];
		Probe probe;
		unsigned long long pages = 0, samples = 0;
		unsigned seed = 7919;
		bool inside = false;
		long long frequency;
		char path[MAX_PATH + 96];
		const bool eligibility;
		Trace(const producer_cpu::State &state, bool gpu) : frequency(state.frequency), eligibility(gpu)
		{
			std::snprintf(path, sizeof(path), "%s\\skin-%s-%lu-%lu.csv",
				state.directory, gpu ? "eligibility" : "profile", GetCurrentProcessId(), state.owner);
		}
		~Trace()
		{
			if (!samples) return;
			FILE *file = std::fopen(path, "wx");
			if (!file) { OutputDebugStringA("Skin profile CSV could not be created.\n"); return; }
			std::fprintf(file, "ordinal,frame,begin_qpc,end_qpc,qpc_frequency,valid,direct,vertices,"
				"stream_vertices,fresh_vertices,mode_reject_vertices,model_reject_vertices,pose_reject_vertices,"
				"eligible_vertices,static_hit_vertices,copied_bones,parity_failures,stream_qpc,eligible_stream_qpc,"
				"capture_qpc,replay_qpc,total_pages,overwritten");
			if (eligibility) std::fprintf(file,
				",sorted,deferred_or_untracked,split,procedural,extra_pass,special_state,stream_meshes,capture_attempts,"
				"rounding_reject_vertices,source_insertions,inserted_vertices,evictions,ready_meshes,hit_meshes,"
				"plain_ready_vertices,whole_page_candidate,palette_bytes,hit_capture_qpc,miss_capture_qpc,"
				"hit_writer_qpc,empty_pair_qpc,reuse_restored_vertices,reuse_capture_vertices");
			std::fputc('\n', file);
			const auto first = samples > capacity ? samples - capacity : 0;
			for (auto i = first; i < samples; ++i) {
				const auto &r = rows[i % capacity];
				std::fprintf(file, "%llu,%u,%lld,%lld,%lld,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,"
					"%lld,%lld,%lld,%lld,%llu,%llu", r.ordinal, r.frame, r.begin, r.end, frequency,
					unsigned(r.valid), unsigned(r.direct), r.vertices, r.streamed, r.fresh, r.mode, r.model,
					r.pose, r.eligible, r.hits, r.bones, r.failures, r.streamTicks, r.eligibleTicks,
					r.captureTicks, r.replayTicks, pages, first);
				if (eligibility) {
					const auto &a = r.admission;
					std::fprintf(file, ",%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%lld,%lld,%lld,%lld,%u,%u",
						unsigned(a.sorted), unsigned(a.deferred), unsigned(a.split), unsigned(a.procedural),
						unsigned(a.extraPass), unsigned(a.specialState), a.streamedMeshes, a.attempts,
						a.rounded, a.insertions, a.insertedVertices, a.evictions, a.readyMeshes, a.hitMeshes,
						a.plainVertices, unsigned(a.WholePage(r.vertices, r.direct, r.valid, r.failures)),
						r.bones * 48u, a.hitCapture, a.missCapture, a.hitWriter, a.emptyPair, a.restored, a.reuseCapture);
				}
				std::fputc('\n', file);
			}
			const bool failed = std::ferror(file) != 0;
			if (std::fclose(file) || failed) OutputDebugStringA("Skin profile CSV write failed.\n");
		}
		SampleRow *active = nullptr;
	};

	Trace *trace = nullptr;
	SampleRow *row = nullptr;
	static long long Clock()
	{
		LARGE_INTEGER now;
		return QueryPerformanceCounter(&now) ? now.QuadPart : -1;
	}

	explicit SkinPage(bool direct)
	{
		static const bool enabled = performance::IsOne(std::getenv("RTS_SKIN_PROFILE"));
#ifdef RTS_HAS_SKIN_SPANS
		static const bool gpu = performance::IsOne(std::getenv("RTS_SKIN_ELIGIBILITY"));
#else
		constexpr bool gpu = false;
#endif
		if (!enabled && !gpu) return;
		const auto *state = producer_cpu::Selected();
		if (!state || state->hitchTrace) return;
		static Trace data(*state, gpu);
		if (data.inside) {
			if (data.active) data.active->valid = false;
			return;
		}
		trace = &data;
		trace->inside = true;
		++data.pages;
		if (!Sample(data.seed)) return;
		row = data.active = &data.rows[data.samples++ % Trace::capacity];
		*row = {};
		row->ordinal = data.pages;
		row->frame = state->frame;
		row->direct = direct;
		data.probe.Reset();
		row->begin = Clock();
		row->valid = row->begin >= 0;
		if (gpu) {
			const auto end = Clock();
			if (end < row->begin) row->valid = false;
			else row->admission.emptyPair = end - row->begin;
		}
	}

	~SkinPage()
	{
		if (!trace) return;
		if (row) {
			row->end = Clock();
			if (!row->vertices || row->end < row->begin || row->streamed > row->vertices) row->valid = false;
		}
		trace->active = nullptr;
		trace->inside = false;
	}

	__declspec(noinline) void Observe(MeshClass *leaf, const HTreeClass &tree, const render::SkinInputs &inputs, int count,
		const VertexFormatXYZNDUV2 *verts, unsigned before, long long start, bool fresh)
	{
		const unsigned after = _mm_getcsr();
		const auto packed = Clock();
		auto &r = *row;
		if (start < r.begin || packed < start) r.valid = false;
		r.streamed += count;
		r.streamTicks += packed - start;
		if (trace->eligibility) ++r.admission.streamedMeshes;
		if (!fresh || !r.direct) return;
		r.fresh += count;
		auto &probe = trace->probe;
		const auto status = probe.Prepare(tree, inputs, count, before, trace->eligibility);
		const auto captured = Clock();
		if (captured < packed) r.valid = false;
		r.captureTicks += captured - packed;
#ifdef RTS_HAS_SKIN_SPANS
		if (trace->eligibility) {
			// Never call a custom getter or perform FP comparisons on untrusted
			// bits. These checks are outside both measured intervals.
			const auto plain = [&] {
				if (status != Probe::Ready || !leaf->Is_Attached_Plain_Mesh()) return false;
				auto *parent = leaf->Get_Container();
				auto *model = leaf->Peek_Model();
				return parent && typeid(*parent) == typeid(HLodClass) && !parent->Get_Container() &&
					model && model->Get_Flag(MeshModelClass::SKIN) && !model->Get_Flag(MeshGeometryClass::SORT) &&
					!model->Get_Flag(MeshModelClass::ORIENTED) && !model->Get_Flag(MeshModelClass::ALIGNED) &&
					std::bit_cast<unsigned>(leaf->Get_ObjectScale()) == 0x3f800000u &&
					std::bit_cast<unsigned>(leaf->Get_Alpha_Override()) == 0x3f800000u &&
					!leaf->MeshClass::Get_User_Data();
			};
			r.admission.Record(probe, status, count, captured - packed, packed - start, plain());
			if (status == Probe::Rounding) return;
		}
#else
		(void)leaf;
#endif
		if (status == Probe::Mode) { r.mode += count; return; }
		if (status == Probe::Model) { r.model += count; return; }
		if (status == Probe::Pose) { r.pose += count; return; }
		r.eligible += count;
		if (probe.hit) r.hits += count;
		r.bones += probe.bones;
		r.eligibleTicks += packed - start;
		const auto replayStart = trace->eligibility ? Clock() : captured;
		_mm_setcsr(before);
		const bool ok = probe.Replay();
		const auto replayed = _mm_getcsr();
		_mm_setcsr(after);
		const auto done = Clock();
		if (replayStart < captured || done < replayStart) r.valid = false;
		r.replayTicks += done - replayStart;
		if (!ok || before != after || replayed != after || memcmp(verts, probe.output, count * sizeof(*verts)))
			++r.failures;
	}
};
#endif

#ifdef RTS_HAS_SKIN_SPANS
// The producer samples entire locked pages, including the obstacles between
// runnable ranges. Never retain an unfinished, nested or failed page.
struct SkinSpanPage
{
	using Probe = render::SkinSpanProbe;
	struct Trace {
		Probe pending;
		Probe::Counts rows[Probe::Kinds]{};
		unsigned long long pages = 0, samples = 0, invalid = 0, clockTicks = 0;
		unsigned seed = 11717;
		bool inside = false;
		long long frequency;
		char path[MAX_PATH + 96];
		explicit Trace(const producer_cpu::State &state) : frequency(state.frequency)
		{
			std::snprintf(path, sizeof(path), "%s\\skin-spans-%lu-%lu.csv",
				state.directory, GetCurrentProcessId(), state.owner);
		}
		~Trace()
		{
			if (!pages) return;
			FILE *file = std::fopen(path, "wx");
			if (!file) { OutputDebugStringA("Skin span CSV could not be created.\n"); return; }
			std::fprintf(file, "kind,spans,meshes,vertices,max_meshes,max_vertices,writer_qpc,"
				"two_lane_budget_qpc,qpc_frequency,total_pages,sampled_pages,invalid_pages,empty_pair_qpc\n");
			const char *names[] = {"under_1024", "1024", "2048", "4096", "8192", "16384", "32768",
				"indirect", "deferred", "other_writer", "custom", "scratch_growth", "reuse",
				"inputs", "group_insert", "nan_replay"};
			static_assert(sizeof(names) / sizeof(*names) == Probe::Kinds);
			for (unsigned i = 0; i < Probe::Kinds; ++i) {
				const auto &r = rows[i];
				std::fprintf(file, "%s,%llu,%llu,%llu,%u,%u,%llu,%llu,%lld,%llu,%llu,%llu,%llu\n",
					names[i], r.spans, r.meshes, r.vertices, r.maxMeshes, r.maxVertices,
					r.writer, r.split, frequency, pages, samples, invalid, clockTicks);
			}
			const bool failed = std::ferror(file) != 0;
			if (std::fclose(file) || failed) OutputDebugStringA("Skin span CSV write failed.\n");
		}
	};

	Trace *trace = nullptr;
	Probe *sample = nullptr;
	Probe::Mesh mesh{};
	Probe::Kind blocked = Probe::Kinds;
	long long overhead = 0;
	bool committed = false;

	SkinSpanPage(bool direct, bool fresh, bool other, const render::NativeSkinStream *stream)
	{
		static const bool enabled = performance::IsOne(std::getenv("RTS_SKIN_SPANS"));
		if (!enabled) return;
		const auto *state = producer_cpu::Selected();
		if (!state || state->hitchTrace) return;
		static Trace data(*state);
		if (data.inside) {
			data.pending.valid = false;
			return;
		}
		trace = &data;
		data.inside = true;
		++data.pages;
		if (!Sample(data.seed)) return;
		sample = &data.pending;
		sample->Reset(SkinPage::Clock);
		other = other || !stream || !stream->HasGroups() ||
			stream->HasPalette() || stream->HasRuns() || stream->HasBands();
		blocked = !direct ? Probe::Indirect : !fresh ? Probe::Deferred : other ? Probe::OtherWriter : Probe::Kinds;
		const auto start = sample->clock();
		const auto stop = sample->clock();
		if (start < 0 || stop < start) sample->valid = false;
		else overhead = stop - start;
	}

	void Begin(MeshClass *leaf, int count, bool room)
	{
		mesh = {sample, unsigned(count)};
		if (blocked != Probe::Kinds) return mesh.Reject(blocked);
		if (!room) return mesh.Reject(Probe::Growth);
		// Check before the virtual tree getter. Only an exact, top-level
		// HLOD has a known read-only implementation throughout the run.
		auto *parent = leaf->Get_Container();
		if (!leaf->Is_Attached_Plain_Mesh() || !parent || typeid(*parent) != typeid(HLodClass) ||
			parent->Get_Container()) mesh.Reject(Probe::Custom);
	}

	~SkinSpanPage()
	{
		if (!trace) return;
		if (sample) {
			++trace->samples;
			if (!committed || !sample->valid) ++trace->invalid;
			else {
				sample->Drain();
				for (unsigned i = 0; i < Probe::Kinds; ++i) trace->rows[i].Add(sample->rows[i]);
				trace->clockTicks += overhead;
			}
		}
		trace->inside = false;
	}
};
#endif

struct Flush
{
	Capture *owner = nullptr;
	Flush()
	{
		auto *state = producer_cpu::Selected();
		if (!state || state->hitchTrace) return;
		static const bool enabled = performance::IsOne(std::getenv("RTS_MESH_PROFILE"));
		if (!enabled) return;
		static Capture capture(*state);
		// Never sample nested work independently, even if the outer flush
		// was skipped. A sampled outer bracket is marked unusable.
		if (capture.inside) {
			if (active) active->valid = false;
			return;
		}
		owner = &capture;
		capture.inside = true;
		++capture.flushes;
		if (!Sample(capture.seed)) return;
		auto &row = capture.rows[capture.samples++ % Capture::capacity];
		row.Start([]() -> Row::Tick {
			LARGE_INTEGER now;
			return QueryPerformanceCounter(&now) ? now.QuadPart : -1;
		}, capture.flushes, state->frame);
	}
	~Flush()
	{
		if (!owner) return;
		if (active) active->Stop();
		owner->inside = false;
	}
};
}
}
#endif

/*
** Global Instance of the DX8MeshRender
*/
DX8MeshRendererClass TheDX8MeshRenderer;
bool DX8TextureCategoryClass::m_gForceMultiply = false; // Forces opaque materials to use the multiply blend - pseudo transparent effect.  jba.
// ----------------------------------------------------------------------------

static DynamicVectorClass<Vector3>				_TempVertexBuffer;
static DynamicVectorClass<Vector3>				_TempNormalBuffer;

static MultiListClass<MeshModelClass>			_RegisteredMeshList;
static TextureCategoryList							texture_category_delete_list;
static FVFCategoryList								fvf_category_container_delete_list;

// N-patch support is queried from the active renderer owner.  This keeps the
// serialized mesh path independent of any graphics SDK declaration.
static bool Supports_NPatch_Geometry()
{
	return rts::render::GameRendererSupportsNPatches();
}

static bool Is_Usable_Static_Vertex_Buffer(VertexBufferClass *buffer)
{
	return buffer != nullptr &&
		(buffer->Type() != BUFFER_TYPE_DX8 ||
		 static_cast<DX8VertexBufferClass *>(buffer)->Is_Valid());
}

static bool Is_Usable_Static_Index_Buffer(IndexBufferClass *buffer)
{
	return buffer != nullptr &&
		(buffer->Type() != BUFFER_TYPE_DX8 ||
		 static_cast<DX8IndexBufferClass *>(buffer)->Is_Valid());
}

static bool Compute_Static_Mesh_Index_Count(MeshModelClass *mmc,
	unsigned int *indexCount)
{
	if (mmc == nullptr || indexCount == nullptr)
	{
		return false;
	}
	const GapFillerClass *gapFiller = mmc->Get_Gap_Filler();
	const unsigned int gapPolygonCount = gapFiller == nullptr ? 0U :
		gapFiller->Get_Polygon_Count();
	return rts::render::ComputeStaticMeshIndexCount(
		mmc->Get_Polygon_Count(), gapPolygonCount, mmc->Get_Pass_Count(),
		indexCount);
}

// helper data structure
class PolyRemover : public MultiListObjectClass
{
public:
	DX8TextureCategoryClass *	src;
	DX8TextureCategoryClass *	dest;
	DX8PolygonRendererClass *  pr;
};

typedef MultiListClass<PolyRemover>			PolyRemoverList;
typedef MultiListIterator<PolyRemover>		PolyRemoverListIterator;

#define VERTEX_BUFFER_OVERFLOW	0xffff		//'Generals' flag to signal when a mesh didn't fit in streaming vertex buffer.

/**
** PolyRenderTaskClass
** This is a record of a polyrendere that needs to be rendered
** for this frame.  Since MeshClass instances can share meshmodels
** (and therefore their dx8 polygon renderers) this record contains
** a pointer to the polygon renderer and the MeshClass instance that
** it is being rendered for.
*/
class PolyRenderTaskClass : public AutoPoolClass<PolyRenderTaskClass, 256>
{
public:
	PolyRenderTaskClass(DX8PolygonRendererClass * p_renderer,MeshClass * p_mesh) :
		NextVisible(nullptr)
	{
		Bind(p_renderer, p_mesh);
	}

	void Bind(DX8PolygonRendererClass *renderer, MeshClass *mesh)
	{
		WWASSERT(renderer && mesh);
		Renderer = renderer;
		Mesh = mesh;
		Mesh->Add_Ref();
	}

	MeshClass *Detach()
	{
		MeshClass *mesh = Mesh;
		Mesh = nullptr;
		Renderer = nullptr;
		return mesh;
	}

	~PolyRenderTaskClass()
	{
		if (Mesh) Mesh->Release_Ref();
	}

	DX8PolygonRendererClass *	Peek_Polygon_Renderer()							{ return Renderer; }
	MeshClass *						Peek_Mesh()											{ return Mesh; }

	PolyRenderTaskClass *		Get_Next_Visible()									{ return NextVisible; }
	void								Set_Next_Visible(PolyRenderTaskClass * prtc)		{ NextVisible = prtc; }

protected:

	DX8PolygonRendererClass *	Renderer;
	MeshClass *						Mesh;
	PolyRenderTaskClass *		NextVisible;

};

DEFINE_AUTO_POOL(PolyRenderTaskClass, 256);

/**
** MatPassTaskClass
** This is the record of a material pass that needs to be rendered on
** a particular mesh.  These are linked into the FVF container which
** contains the mesh model.  They are also pooled to remove memory
** allocation overhead.
*/
class MatPassTaskClass : public AutoPoolClass<MatPassTaskClass, 256>
{
public:
	MatPassTaskClass(MaterialPassClass * pass,MeshClass * mesh) :
		MaterialPass(pass),
		Mesh(mesh),
		NextVisible(nullptr)
	{
		WWASSERT(MaterialPass != nullptr);
		WWASSERT(Mesh != nullptr);
		MaterialPass->Add_Ref();
		Mesh->Add_Ref();
	}

	~MatPassTaskClass()
	{
		MaterialPass->Release_Ref();
		Mesh->Release_Ref();
	}

	MaterialPassClass *	Peek_Material_Pass()							{ return MaterialPass; }
	MeshClass *				Peek_Mesh()										{ return Mesh; }

	MatPassTaskClass *	Get_Next_Visible()								{ return NextVisible; }
	void						Set_Next_Visible(MatPassTaskClass * mpr)		{ NextVisible = mpr; }

private:

	MaterialPassClass *	MaterialPass;
	MeshClass *				Mesh;
	MatPassTaskClass *	NextVisible;
};

DEFINE_AUTO_POOL(MatPassTaskClass, 256);

#ifdef RTS_HAS_MESH_TASK_PAGE
// Callback-only records. Keep the old parent and model alive so pointer
// equality cannot accept a different allocation. A polygon is only an
// identity hint until found in the live model registration.
struct DeferredSkinBatch
{
	using Parent = decltype(std::declval<MeshClass &>().Get_Container());
	struct Binding {
		MeshClass *mesh;
		Parent parent;
		MeshModelClass *model;
		const HTreeClass *tree;
		std::vector<unsigned short> links;
		bool admitted = false;
		bool joinedAsDeferred = false;
	};
	struct Task {
		const void *key;
		MeshClass *mesh;
		DX8PolygonRendererClass *polygon;
		DX8TextureCategoryClass *category;
		unsigned long long registration;
	};
	std::vector<Binding> skins;
	std::vector<Task> tasks;
	DX8SkinFVFCategoryContainer *owner = nullptr;

	~DeferredSkinBatch()
	{
		for (auto &b : skins) {
			b.mesh->Release_Ref();
			if (b.model) b.model->Release_Ref();
			if (b.parent) b.parent->Release_Ref();
		}
	}

	Binding *Find(MeshClass *mesh)
	{
		for (auto &b : skins) if (b.mesh == mesh) return &b;
		return nullptr;
	}
	void Capture(MeshClass *mesh)
	{
		if (Find(mesh)) return;
		auto *parent = mesh->Get_Container();
		auto *model = mesh->Peek_Model();
		skins.push_back({mesh, parent, model, nullptr, {}});
		mesh->Add_Ref();
		if (model) model->Add_Ref();
		if (parent) parent->Add_Ref();
		if (!parent || !model) return;
		const auto *tree = parent->Get_HTree();
		const auto *links = DX8SkinFVFCategoryContainer::Skin_Links(model);
		// Get_HTree is virtual. Find the record again after possible reentry.
		auto *b = Find(mesh);
		if (!tree || !links || !b) return;
		b->tree = tree;
		b->links.assign(links, links + model->Get_Vertex_Count());
	}
	bool Matches(const Binding &b) const
	{
		if (!b.tree || b.links.empty() || b.mesh->Get_Container() != b.parent ||
			b.mesh->Peek_Model() != b.model || b.parent->Get_HTree() != b.tree ||
			b.mesh->Get_Container() != b.parent || b.mesh->Peek_Model() != b.model ||
			!b.model->Get_Flag(MeshModelClass::SKIN) ||
			b.model->Get_Vertex_Count() != static_cast<int>(b.links.size()) ||
			!owner->Registered_Skin(b.model, nullptr, nullptr)) return false;
		const auto *links = DX8SkinFVFCategoryContainer::Skin_Links(b.model);
		if (!links || memcmp(links, b.links.data(), b.links.size() * sizeof(*links))) return false;
		if (!rts::render::ValidSkinLinks(links, static_cast<int>(b.links.size()), b.tree->Num_Pivots()))
			return false;
		for (const auto &t : tasks) {
			if (t.mesh != b.mesh || !t.category) continue;
			if (!owner->Registered_Skin(b.model, t.polygon, t.category) || !t.registration ||
				t.registration != t.category->skinRegistration) return false;
		}
		return true;
	}
	bool Accepts(const void *key, MeshClass *mesh, const void *polygon, DX8TextureCategoryClass *category)
	{
		for (const auto &t : tasks) {
			if (t.key != key) continue;
			auto *b = Find(mesh);
			if (t.mesh != mesh || !b || !b->admitted || t.category != category || t.polygon != polygon)
				return false;
			if (!Matches(*b)) b->admitted = false;
			return b->admitted;
		}
		return true; // Ordinary fresh task.
	}
};

// Calls made while the current VB is being filled, drawn or cancelled
// belong to the next flush. Keep membership on a separate list so even
// a previously invisible category cannot draw against this page.
struct PendingSkinSubmission
{
	TextureCategoryList categories[DX8FVFCategoryContainer::MAX_PASSES];
	MatPassTaskClass *first = nullptr, *last = nullptr;
	DeferredSkinBatch *previous = nullptr;
	std::unique_ptr<DeferredSkinBatch> next;
	DeferredSkinBatch &Next()
	{
		if (!next) next = std::make_unique<DeferredSkinBatch>();
		return *next;
	}
	bool closing = false;
};
#endif


// ----------------------------------------------------------------------------


inline static bool Equal_Material(const VertexMaterialClass* mat1,const VertexMaterialClass* mat2)
{
	int crc0 = mat1 ? mat1->Get_CRC() : 0;
	int crc1 = mat2 ? mat2->Get_CRC() : 0;
	if (crc0 != crc1) {
		return false;
	}
	if (mat1 == nullptr || mat2 == nullptr) {
		return mat1 == mat2;
	}
	// Native x64 CRCs deliberately describe mapper configuration rather than
	// hashing pointer bytes. Render batching still has to preserve the retail
	// identity rule: two independent mapper instances can carry different
	// animation phase and per-object matrices even when their configuration
	// CRCs match.
	for (int stage = 0; stage < MeshBuilderClass::MAX_STAGES; ++stage) {
		if (mat1->Peek_Mapper(stage) != mat2->Peek_Mapper(stage)) {
			return false;
		}
	}
	return true;
}


DX8TextureCategoryClass::DX8TextureCategoryClass(
	DX8FVFCategoryContainer* container_,
	TextureClass** texs,
	ShaderClass shd,
	VertexMaterialClass* mat,
	int pass_)
	:
	pass(pass_),
	shader(shd),
	render_task_head(nullptr),
	material(mat),
	container(container_)
{
	WWASSERT(pass>=0);
	WWASSERT(pass<DX8FVFCategoryContainer::MAX_PASSES);

	for (int a=0;a<MeshMatDescClass::MAX_TEX_STAGES;++a)
	{
		textures[a]=nullptr;
		REF_PTR_SET(textures[a],texs[a]);
	}

	if (material) material->Add_Ref();
}

DX8TextureCategoryClass::~DX8TextureCategoryClass()
{
#ifdef RTS_HAS_MESH_TASK_PAGE
	while (nextSkinTasks) {
		auto *task = nextSkinTasks;
		nextSkinTasks = task->Get_Next_Visible();
		delete task;
	}
	// Growth failure and callback submissions can leave linked-only work.
	if (taskPage.Any() || (render_task_head && rts::performance::UseNativeDefaults()))
		Clear_Render_List();
#endif
	// Unregistering the mesh where polygon renderers are connected to kills all polygon renderers
	while (DX8PolygonRendererClass* p_renderer=PolygonRendererList.Get_Head()) {
		TheDX8MeshRenderer.Unregister_Mesh_Type(p_renderer->Get_Mesh_Model_Class());
	}
	for (int a=0;a<MeshMatDescClass::MAX_TEX_STAGES;++a)
	{
		REF_PTR_RELEASE(textures[a]);
	}

	REF_PTR_RELEASE(material);

	DEBUG_ASSERTCRASH(render_task_head == nullptr, ("~DX8TextureCategoryClass: Leaking render tasks"));
#ifdef _WIN64
	Clear_Idle_Tasks();
#endif
}

#ifdef _WIN64
// Long categories spill a 32-node cache every frame. Both returning a node
// to AutoPool and fetching it again acquire the shared pool lock. Grow only
// to observed demand, keeping at most 512 empty nodes (12 KiB on x64).
unsigned int DX8TextureCategoryClass::Rigid_Task_Limit()
{
	static const unsigned int limit = [] {
		const char *value = rts::performance::Option("RTS_RIGID_STREAM");
		return value && value[0] == '1' && !value[1] ? 512u : 32u;
	}();
	return limit;
}

// Cache only empty nodes on the category owner. Every visible task still
// acquires its own mesh reference and releases it at the original unlink.
void DX8TextureCategoryClass::Retire_Rigid_Task(PolyRenderTaskClass *task)
{
	if (idleRigidCount == idleRigidLimit)
	{
		delete task;
		return;
	}
	MeshClass *mesh = task->Detach();
	task->Set_Next_Visible(idleRigidTasks);
	idleRigidTasks = task;
	++idleRigidCount;
	// Reentrant release can reuse the node. Do not touch it afterwards.
	mesh->Release_Ref();
}

void DX8TextureCategoryClass::Clear_Idle_Tasks()
{
	while (idleRigidTasks)
	{
		PolyRenderTaskClass *task = idleRigidTasks;
		idleRigidTasks = task->Get_Next_Visible();
		delete task;
	}
	idleRigidCount = 0;
}
#endif

void DX8TextureCategoryClass::Add_Render_Task(DX8PolygonRendererClass * p_renderer,MeshClass * p_mesh)
{
#ifdef RTS_HAS_MESH_TASK_PAGE
	if (auto *pending = container->pendingSkins) {
		if (pending->closing) return;
		std::unique_ptr<PolyRenderTaskClass> task(new PolyRenderTaskClass(p_renderer, p_mesh));
		pending->Next().tasks.push_back({task.get(), p_mesh, p_renderer, this, skinRegistration});
		pending->categories[pass].Add(this);
		task->Set_Next_Visible(nextSkinTasks);
		nextSkinTasks = task.release();
		return;
	}
	// All linked nodes precede all page entries, even if allocation fails
	// midway or a material or release callback prepends during traversal.
	if (rts::render::MeshTaskPageEnabled()) {
		if (!render_task_head && !renderingList && !clearingList && taskPage.Push(p_renderer, p_mesh)) {
			++renderListEpoch;
			container->Add_Visible_Texture_Category(this, pass, idleRigidLimit > 32);
			return;
		}
		if (auto *stats = rts::render::MeshTaskPageCounts::Current()) ++stats->linked;
	}
#endif
	PolyRenderTaskClass *new_prt;
#ifdef _WIN64
	if (idleRigidTasks)
	{
		new_prt = idleRigidTasks;
		idleRigidTasks = new_prt->Get_Next_Visible();
		--idleRigidCount;
		new_prt->Bind(p_renderer, p_mesh);
	}
	else
#endif
		new_prt = new PolyRenderTaskClass(p_renderer,p_mesh);
	new_prt->Set_Next_Visible(render_task_head);
	render_task_head = new_prt;
	++renderListEpoch;

#ifdef _WIN64
	container->Add_Visible_Texture_Category(this, pass, idleRigidLimit > 32);
#else
	container->Add_Visible_Texture_Category(this,pass);
#endif
}

void DX8TextureCategoryClass::Add_Polygon_Renderer(DX8PolygonRendererClass* p_renderer,DX8PolygonRendererClass* add_after_this)
{
	WWASSERT(p_renderer!=nullptr);
	WWASSERT(!PolygonRendererList.Contains(p_renderer));

	if (add_after_this != nullptr) {
		bool res = PolygonRendererList.Add_After(p_renderer,add_after_this,false);
		WWASSERT(res);
	} else {
		PolygonRendererList.Add(p_renderer);
	}

	p_renderer->Set_Texture_Category(this);
}

void DX8TextureCategoryClass::Remove_Polygon_Renderer(DX8PolygonRendererClass* p_renderer)
{
#ifdef RTS_HAS_MESH_TASK_PAGE
	if (skinRegistration) ++skinRegistration;
#endif
	PolygonRendererList.Remove(p_renderer);
	p_renderer->Set_Texture_Category(nullptr);
	if (PolygonRendererList.Peek_Head() == nullptr) {
		container->Remove_Texture_Category(this);
		texture_category_delete_list.Add_Tail(this);
	}
}


void DX8FVFCategoryContainer::Remove_Texture_Category(DX8TextureCategoryClass* tex_category)
{
	unsigned pass=0;
	for (;pass<passes;++pass) {
		texture_category_list[pass].Remove(tex_category);
	}
	for (pass=0; pass<passes; pass++) {
		// If any of the texture category lists has anything in it, no need to delete this container
		if (texture_category_list[pass].Peek_Head() != nullptr) return;
	}
	fvf_category_container_delete_list.Add_Tail(this);
}

void DX8FVFCategoryContainer::Add_Visible_Material_Pass(MaterialPassClass * pass,MeshClass * mesh)
{
#ifdef RTS_HAS_MESH_TASK_PAGE
	if (pendingSkins) {
		if (pendingSkins->closing) return;
		std::unique_ptr<MatPassTaskClass> owned(new MatPassTaskClass(pass, mesh));
		pendingSkins->Next().tasks.push_back({owned.get(), mesh, nullptr, nullptr, 0});
		auto *task = owned.release();
		if (pendingSkins->last) pendingSkins->last->Set_Next_Visible(task);
		else pendingSkins->first = task;
		pendingSkins->last = task;
		return;
	}
#endif
	MatPassTaskClass * new_mpr = new MatPassTaskClass(pass,mesh);

	if (visible_matpass_head == nullptr) {
		WWASSERT(visible_matpass_tail == nullptr);
		visible_matpass_head = new_mpr;
	} else {
		WWASSERT(visible_matpass_tail != nullptr);
		visible_matpass_tail->Set_Next_Visible(new_mpr);
	}

	visible_matpass_tail = new_mpr;
	AnythingToRender=true;
}

void DX8FVFCategoryContainer::Render_Procedural_Material_Passes()
{
	// additional passes
	MatPassTaskClass * mpr = visible_matpass_head;
	MatPassTaskClass * last_mpr = nullptr;
	bool renderTasksRemaining=false;

	while (mpr != nullptr) {
		SNAPSHOT_SAY(("Render_Procedural_Material_Pass"));

		MeshClass * mesh = mpr->Peek_Mesh();

		bool valid = true;
#ifdef RTS_HAS_MESH_TASK_PAGE
		if (pendingSkins && pendingSkins->previous)
			valid = pendingSkins->previous->Accepts(mpr, mesh, nullptr, nullptr);
#endif
		if (valid && mesh->Get_Base_Vertex_Offset() == VERTEX_BUFFER_OVERFLOW)	//check if this mesh is valid
		{	//skip this mesh so it gets rendered later after vertices are filled in.
	        last_mpr = mpr;
			mpr = mpr->Get_Next_Visible();
			renderTasksRemaining = true;
			continue;
		}

		if (valid) mesh->Render_Material_Pass(mpr->Peek_Material_Pass(),index_buffer);
		MatPassTaskClass * next_mpr = mpr->Get_Next_Visible();

		// remove from list, then delete
		if (last_mpr == nullptr) {
			visible_matpass_head = next_mpr;
		} else {
	       last_mpr->Set_Next_Visible(next_mpr);
	    }

		delete mpr;
		mpr = next_mpr;
	}

	visible_matpass_tail = renderTasksRemaining ? last_mpr : nullptr;
}

void DX8RigidFVFCategoryContainer::Add_Delayed_Visible_Material_Pass(MaterialPassClass * pass, MeshClass * mesh)
{
	MatPassTaskClass * new_mpr = new MatPassTaskClass(pass,mesh);

	if (delayed_matpass_head == nullptr) {
		WWASSERT(delayed_matpass_tail == nullptr);
		delayed_matpass_head = new_mpr;
	} else {
		WWASSERT(delayed_matpass_tail != nullptr);
		delayed_matpass_tail->Set_Next_Visible(new_mpr);
	}

	delayed_matpass_tail = new_mpr;
	AnyDelayedPassesToRender=true;
}

void DX8RigidFVFCategoryContainer::Render_Delayed_Procedural_Material_Passes()
{
	if (!Any_Delayed_Passes_To_Render()) return;
	AnyDelayedPassesToRender=false;

	rts::render::SetGameVertexBuffer(vertex_buffer);
	rts::render::SetGameIndexBuffer(index_buffer, 0);

	SNAPSHOT_SAY(("DX8RigidFVFCategoryContainer::Render_Delayed_Procedural_Material_Passes()"));

	// additional passes
	MatPassTaskClass * mpr = delayed_matpass_head;
	while (mpr != nullptr) {

		mpr->Peek_Mesh()->Render_Material_Pass(mpr->Peek_Material_Pass(),index_buffer);
		MatPassTaskClass * next_mpr = mpr->Get_Next_Visible();

		delete mpr;
		mpr = next_mpr;
	}

	delayed_matpass_head = delayed_matpass_tail = nullptr;
}


void DX8TextureCategoryClass::Log(bool only_visible)
{
#ifdef ENABLE_CATEGORY_LOG
	StringClass work(255,true);
	work.Format("	DX8TextureCategoryClass");

	StringClass work2(255,true);
	for (int stage=0;stage<MeshMatDescClass::MAX_TEX_STAGES;++stage) {
		work2.Format("\n	texture[%d]: %x (%s)", stage, textures[stage], textures[stage] ? textures[stage]->Get_Name() : "-");
		work+=work2;
	}
	work2.Format("\n	material: %x (%s)\n	shader: %x", material, material ? material->Get_Name() : "-", shader);
	work+=work2;
	WWDEBUG_SAY((work));

	work.Format("	%8s %8s %6s %6s %6s %5s %s",
		"idx_cnt",
		"poly_cnt",
		"i_offs",
		"min_vi",
		"vi_rng",
		"ident",
		"name");
	WWDEBUG_SAY((work));

	DX8PolygonRendererListIterator it(&PolygonRendererList);
	while (!it.Is_Done()) {

		DX8PolygonRendererClass* p_renderer = it.Peek_Obj();

		PolyRenderTaskClass * prtc=render_task_head;
		while (prtc) {
			if (prtc->Peek_Polygon_Renderer()==p_renderer) break;
			prtc = prtc->Get_Next_Visible();
		}

		bool visible = prtc != nullptr;
#ifdef RTS_HAS_MESH_TASK_PAGE
		if (!visible) taskPage.VisitPending([&](const auto &task) {
			if (task.Peek_Polygon_Renderer() == p_renderer) visible = true;
		});
#endif
		if (visible) {
			WWDEBUG_SAY(("+"));
			p_renderer->Log();
		} else {
			if (!only_visible) {
				WWDEBUG_SAY(("-"));
				p_renderer->Log();
			}
		}
		it.Next();
	}
#endif
}

// ----------------------------------------------------------------------------

DX8FVFCategoryContainer::DX8FVFCategoryContainer(unsigned FVF_,bool sorting_)
	:
	FVF(FVF_),
	sorting(sorting_),
	visible_matpass_head(nullptr),
	visible_matpass_tail(nullptr),
	index_buffer(nullptr),
	used_indices(0),
	passes(MAX_PASSES),
	uv_coordinate_channels(0),
	AnythingToRender(false),
	AnyDelayedPassesToRender(false)
{
	if ((FVF&DX8_FVF_TEX1)==DX8_FVF_TEX1) uv_coordinate_channels=1;
	if ((FVF&DX8_FVF_TEX2)==DX8_FVF_TEX2) uv_coordinate_channels=2;
	if ((FVF&DX8_FVF_TEX3)==DX8_FVF_TEX3) uv_coordinate_channels=3;
	if ((FVF&DX8_FVF_TEX4)==DX8_FVF_TEX4) uv_coordinate_channels=4;
	if ((FVF&DX8_FVF_TEX5)==DX8_FVF_TEX5) uv_coordinate_channels=5;
	if ((FVF&DX8_FVF_TEX6)==DX8_FVF_TEX6) uv_coordinate_channels=6;
	if ((FVF&DX8_FVF_TEX7)==DX8_FVF_TEX7) uv_coordinate_channels=7;
	if ((FVF&DX8_FVF_TEX8)==DX8_FVF_TEX8) uv_coordinate_channels=8;
}

// ----------------------------------------------------------------------------

DX8FVFCategoryContainer::~DX8FVFCategoryContainer()
{
	REF_PTR_RELEASE(index_buffer);

	for (unsigned p=0;p<passes;++p) {
		while (DX8TextureCategoryClass * tex = texture_category_list[p].Remove_Head()) {
			delete tex;
		}
	}
}

// ----------------------------------------------------------------------------

DX8TextureCategoryClass* DX8FVFCategoryContainer::Find_Matching_Texture_Category(
	TextureClass* texture,
	unsigned pass,
	unsigned stage,
	DX8TextureCategoryClass* ref_category)
{
	// Find texture category which matches ref_category's properties but has 'texture' on given pass and stage.
	DX8TextureCategoryClass* dest_tex_category=nullptr;
	TextureCategoryListIterator dest_it(&texture_category_list[pass]);
	while (!dest_it.Is_Done()) {
		if (dest_it.Peek_Obj()->Peek_Texture(stage)==texture) {
			// Compare all stage's textures
			dest_tex_category=dest_it.Peek_Obj();
			bool all_textures_same = true;
			for (unsigned int s = 0; s < MeshMatDescClass::MAX_TEX_STAGES; s++) {
				if (stage!=s) {
					all_textures_same = all_textures_same && (dest_tex_category->Peek_Texture(s) == ref_category->Peek_Texture(s));
				}
			}
			if (all_textures_same &&
				Equal_Material(dest_tex_category->Peek_Material(),ref_category->Peek_Material()) &&
				dest_tex_category->Get_Shader()==ref_category->Get_Shader()) {
				return dest_tex_category;
			}
		}
		dest_it.Next();
	}
	return nullptr;
}

DX8TextureCategoryClass* DX8FVFCategoryContainer::Find_Matching_Texture_Category(
		VertexMaterialClass* vmat,
		unsigned pass,
		DX8TextureCategoryClass* ref_category)
{
	// Find texture category which matches ref_category's properties but has 'vmat' on given pass
	DX8TextureCategoryClass* dest_tex_category=nullptr;
	TextureCategoryListIterator dest_it(&texture_category_list[pass]);
	while (!dest_it.Is_Done()) {
		if (Equal_Material(dest_it.Peek_Obj()->Peek_Material(),vmat)) {
			// Compare all stage's textures
			dest_tex_category=dest_it.Peek_Obj();
			bool all_textures_same = true;
			for (unsigned int s = 0; s < MeshMatDescClass::MAX_TEX_STAGES; s++)
				all_textures_same = all_textures_same && (dest_tex_category->Peek_Texture(s) == ref_category->Peek_Texture(s));
			if (all_textures_same &&
				dest_tex_category->Get_Shader()==ref_category->Get_Shader()) {
				return dest_tex_category;
			}
		}
		dest_it.Next();
	}
	return nullptr;
}

void DX8FVFCategoryContainer::Change_Polygon_Renderer_Texture(
	DX8PolygonRendererList& polygon_renderer_list,
	TextureClass* texture,
	TextureClass* new_texture,
	unsigned pass,
	unsigned stage)
{
	WWASSERT(pass<passes);

	PolyRemoverList prl;

	bool foundtexture=false;

	if (texture==new_texture) return;

	// Find source texture category, then find all polygon renderers who belong to that category
	// and move them to destination category.
	TextureCategoryListIterator src_it(&texture_category_list[pass]);
	while (!src_it.Is_Done()) {
		DX8TextureCategoryClass* src_tex_category=src_it.Peek_Obj();
		if (src_tex_category->Peek_Texture(stage)==texture) {
			foundtexture=true;
			DX8PolygonRendererListIterator poly_it(&polygon_renderer_list);
			while (!poly_it.Is_Done()) {
				// If source texture category contains polygon renderer, move to destination category
				DX8PolygonRendererClass* polygon_renderer=poly_it.Peek_Obj();
				DX8TextureCategoryClass *prc=polygon_renderer->Get_Texture_Category();

				if (prc==src_tex_category) {
					DX8TextureCategoryClass* dest_tex_category=Find_Matching_Texture_Category(new_texture,pass,stage,src_tex_category);

					if (!dest_tex_category) {
						TextureClass * tmp_textures[MeshMatDescClass::MAX_TEX_STAGES];
						for (int s=0;s<MeshMatDescClass::MAX_TEX_STAGES;++s) {
							tmp_textures[s]=src_tex_category->Peek_Texture(s);
						}
						tmp_textures[stage]=new_texture;

						DX8TextureCategoryClass * new_tex_category=W3DNEW DX8TextureCategoryClass(
							this,
							tmp_textures,
							src_tex_category->Get_Shader(),
							const_cast<VertexMaterialClass*>(src_tex_category->Peek_Material()),
							pass);

						/*
						** Add the texture category object into the list, immediately after any existing
						** texture category object which uses the same texture.  This will result in
						** the list always having matching texture categories next to each other.
						*/
						bool found_similar_category = false;
						TextureCategoryListIterator tex_it(&texture_category_list[pass]);
						while (!tex_it.Is_Done()) {
							// Categorize according to first stage's texture for now
							if (tex_it.Peek_Obj()->Peek_Texture(0) == tmp_textures[0]) {
								texture_category_list[pass].Add_After(new_tex_category,tex_it.Peek_Obj());
								found_similar_category = true;
								break;
							}
							tex_it.Next();
						}

						if (!found_similar_category) {
							texture_category_list[pass].Add_Tail(new_tex_category);
						}
						dest_tex_category=new_tex_category;
					}
					PolyRemover *rem=W3DNEW PolyRemover;
					rem->src=src_tex_category;
					rem->dest=dest_tex_category;
					rem->pr=polygon_renderer;
					prl.Add(rem);
				}
				poly_it.Next();
			}
		}
		else
			// quit loop if we've got a texture change
			if (foundtexture) break;
		src_it.Next();
	}

	PolyRemoverListIterator prli(&prl);

	while (!prli.Is_Done())
	{
		PolyRemover *rem=prli.Peek_Obj();
		rem->src->Remove_Polygon_Renderer(rem->pr);
		rem->dest->Add_Polygon_Renderer(rem->pr);
		prli.Remove_Current_Object();
		delete rem;
	}
}

void DX8FVFCategoryContainer::Change_Polygon_Renderer_Material(
		DX8PolygonRendererList& polygon_renderer_list,
		VertexMaterialClass* vmat,
		VertexMaterialClass* new_vmat,
		unsigned pass)
{
	WWASSERT(pass<passes);

	PolyRemoverList prl;

	bool foundtexture=false;

	if (vmat==new_vmat) return;

	// Find source texture category, then find all polygon renderers who belong to that category
	// and move them to destination category.
	TextureCategoryListIterator src_it(&texture_category_list[pass]);
	while (!src_it.Is_Done()) {
		DX8TextureCategoryClass* src_tex_category=src_it.Peek_Obj();
		if (src_tex_category->Peek_Material()==vmat) {
			DX8PolygonRendererListIterator poly_it(&polygon_renderer_list);
			while (!poly_it.Is_Done()) {
				// If source texture category contains polygon renderer, move to destination category
				DX8PolygonRendererClass* polygon_renderer=poly_it.Peek_Obj();
				DX8TextureCategoryClass *prc=polygon_renderer->Get_Texture_Category();
				if (prc==src_tex_category) {
					foundtexture=true;
					DX8TextureCategoryClass* dest_tex_category=Find_Matching_Texture_Category(new_vmat,pass,src_tex_category);

					if (!dest_tex_category) {
						TextureClass * tmp_textures[MeshMatDescClass::MAX_TEX_STAGES];
						for (int s=0;s<MeshMatDescClass::MAX_TEX_STAGES;++s) {
							tmp_textures[s]=src_tex_category->Peek_Texture(s);
						}

						DX8TextureCategoryClass * new_tex_category=W3DNEW DX8TextureCategoryClass(
							this,
							tmp_textures,
							src_tex_category->Get_Shader(),
							const_cast<VertexMaterialClass*>(new_vmat),
							pass);

						/*
						** Add the texture category object into the list, immediately after any existing
						** texture category object which uses the same texture.  This will result in
						** the list always having matching texture categories next to each other.
						*/
						bool found_similar_category = false;
						TextureCategoryListIterator tex_it(&texture_category_list[pass]);
						while (!tex_it.Is_Done()) {
							// Categorize according to first stage's texture for now
							if (tex_it.Peek_Obj()->Peek_Texture(0) == tmp_textures[0]) {
								texture_category_list[pass].Add_After(new_tex_category,tex_it.Peek_Obj());
								found_similar_category = true;
								break;
							}
							tex_it.Next();
						}

						if (!found_similar_category) {
							texture_category_list[pass].Add_Tail(new_tex_category);
						}
						dest_tex_category=new_tex_category;
					}
					PolyRemover *rem=W3DNEW PolyRemover;
					rem->src=src_tex_category;
					rem->dest=dest_tex_category;
					rem->pr=polygon_renderer;
					prl.Add(rem);
				}
				poly_it.Next();
			}
		}
		else
			if (foundtexture) break;
		src_it.Next();
	}

	PolyRemoverListIterator prli(&prl);

	while (!prli.Is_Done())
	{
		PolyRemover *rem=prli.Peek_Obj();
		rem->src->Remove_Polygon_Renderer(rem->pr);
		rem->dest->Add_Polygon_Renderer(rem->pr);
		prli.Remove_Current_Object();
		delete rem;
	}
}

// ----------------------------------------------------------------------------

unsigned DX8FVFCategoryContainer::Define_FVF(MeshModelClass* mmc,bool enable_lighting)
{
	if ((!!mmc->Get_Flag(MeshGeometryClass::SORT)) && WW3D::Is_Sorting_Enabled()) {
		return dynamic_fvf_type;
	}

	unsigned fvf=DX8_FVF_XYZ;

	int tex_coord_count=mmc->Get_UV_Array_Count();

	if (mmc->Get_Color_Array(0,false)) {
		fvf|=DX8_FVF_DIFFUSE;
	}
	if (mmc->Get_Color_Array(1,false)) {
		fvf|=DX8_FVF_SPECULAR;
	}

	switch (tex_coord_count) {
	default:
	case 0:
		break;
	case 1: fvf|=DX8_FVF_TEX1; break;
	case 2: fvf|=DX8_FVF_TEX2; break;
	case 3: fvf|=DX8_FVF_TEX3; break;
	case 4: fvf|=DX8_FVF_TEX4; break;
	case 5: fvf|=DX8_FVF_TEX5; break;
	case 6: fvf|=DX8_FVF_TEX6; break;
	case 7: fvf|=DX8_FVF_TEX7; break;
	case 8: fvf|=DX8_FVF_TEX8; break;
	}

	if (!mmc->Needs_Vertex_Normals()) {  //enable_lighting || mmc->Get_Flag(MeshModelClass::PRELIT_MASK)) {
		return fvf;
	}

	fvf|=DX8_FVF_NORMAL;	// Realtime-lit
	return fvf;
}

// ----------------------------------------------------------------------------

DX8RigidFVFCategoryContainer::DX8RigidFVFCategoryContainer(unsigned FVF,bool sorting_)
	:
	DX8FVFCategoryContainer(FVF,sorting_),
	vertex_buffer(nullptr),
	used_vertices(0),
	delayed_matpass_head(nullptr),
	delayed_matpass_tail(nullptr)
{
}

// ----------------------------------------------------------------------------

DX8RigidFVFCategoryContainer::~DX8RigidFVFCategoryContainer()
{
	REF_PTR_RELEASE(vertex_buffer);
}

// ----------------------------------------------------------------------------

void DX8RigidFVFCategoryContainer::Log(bool only_visible)
{
#ifdef ENABLE_CATEGORY_LOG
	StringClass work(255,true);
	work.Format("DX8RigidFVFCategoryContainer --------------");
	WWDEBUG_SAY((work));
	if (vertex_buffer) {
		StringClass fvfname(255,true);
		vertex_buffer->FVF_Info().Get_FVF_Name(fvfname);
		work.Format("VB size (used/total): %d/%d FVF: %s",used_vertices,vertex_buffer->Get_Vertex_Count(),fvfname);
		WWDEBUG_SAY((work));
	}
	else {
		WWDEBUG_SAY(("EMPTY VB"));
	}
	if (index_buffer) {
		work.Format("IB size (used/total): %d/%d",used_indices,index_buffer->Get_Index_Count());
		WWDEBUG_SAY((work));
	}
	else {
		WWDEBUG_SAY(("EMPTY IB"));
	}

	for (unsigned p=0;p<passes;++p) {
		WWDEBUG_SAY(("Pass: %d",p));

		TextureCategoryListIterator it(&texture_category_list[p]);
		while (!it.Is_Done()) {
			it.Peek_Obj()->Log(only_visible);
			it.Next();
		}
	}
#endif
}

// ----------------------------------------------------------------------------
//
// Generic render function for rigid meshes
//
// ----------------------------------------------------------------------------

void DX8RigidFVFCategoryContainer::Render()
{
	if (!Anything_To_Render() || renderingCategories) return;
	renderingCategories = true;
	struct EndRender { bool &busy; ~EndRender() { busy = false; } } end{renderingCategories};
	AnythingToRender=false;

	rts::render::SetGameVertexBuffer(vertex_buffer);
	rts::render::SetGameIndexBuffer(index_buffer, 0);

	SNAPSHOT_SAY(("DX8RigidFVFCategoryContainer::Render()"));
	for (unsigned p=0;p<passes;++p) {
		SNAPSHOT_SAY(("Pass: %d",p));
		while (DX8TextureCategoryClass * tex = visible_texture_category_list[p].Remove_Head()) {
			tex->Render();
			if (AnythingToRender) {
				// A callback submitted more work. Visit the current list once,
				// in order. Further prepends remain registered for the next
				// flush, even when a callback keeps requeuing its own category.
				TextureCategoryListIterator pending(&visible_texture_category_list[p]);
				while (!pending.Is_Done()) {
					auto *category = pending.Peek_Obj();
					pending.Remove_Current_Object();
					if (category->Anything_To_Render()) category->Render();
				}
				break;
			}
		}
	}

	Render_Procedural_Material_Passes();
}

// ----------------------------------------------------------------------------

bool DX8RigidFVFCategoryContainer::Check_If_Mesh_Fits(MeshModelClass* mmc)
{
	unsigned int required_indices = 0;
	if (!Compute_Static_Mesh_Index_Count(mmc, &required_indices))
		return false;
	if (!vertex_buffer) return true;	// No VB created - mesh will fit as a new vb will be created when inserting
	unsigned required_vertices=mmc->Get_Vertex_Count();
	unsigned available_vertices=vertex_buffer->Get_Vertex_Count()-used_vertices;
	if (!index_buffer) return required_vertices<=available_vertices;
	if (used_indices > index_buffer->Get_Index_Count()) return false;
	unsigned available_indices=index_buffer->Get_Index_Count()-used_indices;
	if (
		required_vertices<=available_vertices &&
		(required_indices)<=available_indices) {
		return true;
	}
	return false;
}

// ----------------------------------------------------------------------------

class Vertex_Split_Table
{
	MeshModelClass* mmc;
	bool npatch_enable;
	unsigned polygon_count;
	TriIndex* polygon_array;

	bool allocated_polygon_array;

public:
	Vertex_Split_Table(MeshModelClass* mmc_)
		:
		mmc(mmc_),
		npatch_enable(false),
		allocated_polygon_array(false)
	{
		if (Supports_NPatch_Geometry() && mmc->Needs_Vertex_Normals()) {
			if (mmc->Get_Flag(MeshGeometryClass::ALLOW_NPATCHES)) {
				npatch_enable=true;
			}
		}

		const GapFillerClass* gap_filler=mmc->Get_Gap_Filler();
		polygon_count=mmc->Get_Polygon_Count();
		if (gap_filler) polygon_count+=gap_filler->Get_Polygon_Count();
//		if (mmc->Get_Gap_Filler_Polygon_Count()) {
			allocated_polygon_array=true;
			polygon_array=W3DNEWARRAY TriIndex[polygon_count];
			memcpy(
				polygon_array,
				mmc->Get_Polygon_Array(),
				mmc->Get_Polygon_Count()*sizeof(TriIndex));
			if (gap_filler) {
				memcpy(
					polygon_array+mmc->Get_Polygon_Count(),
					gap_filler->Get_Polygon_Array(),
					gap_filler->Get_Polygon_Count()*sizeof(TriIndex));
			}
//		}
//		else {
//			polygon_array=const_cast<TriIndex*>(mmc->Get_Polygon_Array());
//		}

	}

	~Vertex_Split_Table()
	{
		if (allocated_polygon_array) {
			delete[] polygon_array;
		}
	}

	const Vector3* Get_Vertex_Array() const
	{
		return mmc->Get_Vertex_Array();
	}

	const Vector3* Get_Vertex_Normal_Array() const
	{
		return mmc->Get_Vertex_Normal_Array();
	}

	const unsigned* Get_Color_Array(unsigned index) const
	{
		return mmc->Get_Color_Array(index,false);
	}

	const Vector2* Get_UV_Array(unsigned uv_array_index) const
	{
		return mmc->Get_UV_Array_By_Index(uv_array_index);
	}

	unsigned Get_Vertex_Count() const
	{
		return mmc->Get_Vertex_Count();
	}

	unsigned Get_Polygon_Count() const
	{
		return polygon_count;
	}

	unsigned Get_Pass_Count() const
	{
		return mmc->Get_Pass_Count();
	}

	TextureClass* Peek_Texture(unsigned idx,unsigned pass,unsigned stage)
	{
		if (mmc->Has_Texture_Array(pass,stage)) {
			if (idx>=unsigned(mmc->Get_Polygon_Count())) {
				WWASSERT(mmc->Get_Gap_Filler());
				return mmc->Get_Gap_Filler()->Get_Texture_Array(pass,stage)[idx-mmc->Get_Polygon_Count()];
			}
			return mmc->Peek_Texture(idx,pass,stage);
		}
		return mmc->Peek_Single_Texture(pass,stage);
	}

	VertexMaterialClass* Peek_Material(unsigned idx,unsigned pass)
	{
		if (mmc->Has_Material_Array(pass)) {
			if (idx>=unsigned(mmc->Get_Polygon_Count())) {
				WWASSERT(mmc->Get_Gap_Filler());
				return mmc->Get_Gap_Filler()->Get_Material_Array(pass)[idx-mmc->Get_Polygon_Count()];
			}
			return mmc->Peek_Material(mmc->Get_Polygon_Array()[idx][0],pass);
		}
		return mmc->Peek_Single_Material(pass);
	}

	ShaderClass Peek_Shader(unsigned idx,unsigned pass)
	{
		if (mmc->Has_Shader_Array(pass)) {
			ShaderClass shader;

			if (idx>=unsigned(mmc->Get_Polygon_Count())) {
				WWASSERT(mmc->Get_Gap_Filler());
				shader=mmc->Get_Gap_Filler()->Get_Shader_Array(pass)[idx-mmc->Get_Polygon_Count()];
			}
			else shader=mmc->Get_Shader(idx,pass);

			if (npatch_enable) {
				shader.Set_NPatch_Enable(ShaderClass::NPATCH_ENABLE);
			}

			return shader;
		}
		if (!npatch_enable) return mmc->Get_Single_Shader(pass);
		ShaderClass shader=mmc->Get_Single_Shader(pass);
		shader.Set_NPatch_Enable(ShaderClass::NPATCH_ENABLE);
		return shader;

	}

	MeshModelClass* Get_Mesh_Model_Class()
	{
		return mmc;
	}

	unsigned short* Get_Polygon_Array(unsigned pass)
	{
		return (unsigned short*)polygon_array;
	}
};

// ----------------------------------------------------------------------------

void DX8RigidFVFCategoryContainer::Add_Mesh(MeshModelClass* mmc_)
{
	unsigned int required_indices = 0;
	if (!Compute_Static_Mesh_Index_Count(mmc_, &required_indices))
	{
		WWDEBUG_SAY(("Rejecting rigid mesh with an unrepresentable static index count"));
		return;
	}
	WWASSERT(Check_If_Mesh_Fits(mmc_));

	Vertex_Split_Table split_table(mmc_);
	int needed_vertices=split_table.Get_Vertex_Count();
	bool created_vertex_buffer=false;

	/*
	** This FVFCategoryContainer doesn't have a vertex buffer yet so allocate one big
	** enough to contain this mesh.
	*/
	if (!vertex_buffer) {
		created_vertex_buffer=true;
		int vb_size=4000;
		if (vb_size<needed_vertices) vb_size=needed_vertices;
		if (sorting) {
			vertex_buffer=NEW_REF(SortingVertexBufferClass,(vb_size));
			WWASSERT(vertex_buffer->FVF_Info().Get_FVF()==FVF);	// Only one sorting FVF type!
		}
		else {
			vertex_buffer=NEW_REF(DX8VertexBufferClass,(
				FVF,
				vb_size,
				(Supports_NPatch_Geometry() && WW3D::Get_NPatches_Level()>1) ? DX8VertexBufferClass::USAGE_NPATCHES : DX8VertexBufferClass::USAGE_DEFAULT));
		}
	}
	if (!Is_Usable_Static_Vertex_Buffer(vertex_buffer)) {
		if (created_vertex_buffer) REF_PTR_RELEASE(vertex_buffer);
		return;
	}

	/*
	** Append this mesh's vertices to the vertex buffer.
	*/

	VertexBufferClass::AppendLockClass l(vertex_buffer,used_vertices,split_table.Get_Vertex_Count());
	const FVFInfoClass fi=vertex_buffer->FVF_Info();
	unsigned char *vb=(unsigned char*) l.Get_Vertex_Array();
	if (!l.Is_Locked() || vb == nullptr) {
		if (created_vertex_buffer) REF_PTR_RELEASE(vertex_buffer);
		return;
	}
	unsigned int i;
	const Vector3 *locs=split_table.Get_Vertex_Array();
	const Vector3 *norms=split_table.Get_Vertex_Normal_Array();
	const unsigned *diffuse=split_table.Get_Color_Array(0);
	const unsigned *specular=split_table.Get_Color_Array(1);
	for (i=0; i<split_table.Get_Vertex_Count(); i++)
	{
		*(Vector3*)(vb+fi.Get_Location_Offset())=locs[i];

		if ((FVF&DX8_FVF_NORMAL)==DX8_FVF_NORMAL && norms) {
			*(Vector3*)(vb+fi.Get_Normal_Offset())=norms[i];
		}

		if ((FVF&DX8_FVF_DIFFUSE)==DX8_FVF_DIFFUSE) {
			if (diffuse) {
				*(unsigned int*)(vb+fi.Get_Diffuse_Offset())=diffuse[i];
			} else {
				*(unsigned int*)(vb+fi.Get_Diffuse_Offset()) = 0xFFFFFFFF;
			}
		}

		if ((FVF&DX8_FVF_SPECULAR)==DX8_FVF_SPECULAR) {
			if (specular) {
				*(unsigned int*)(vb+fi.Get_Specular_Offset())=specular[i];
			} else {
				*(unsigned int*)(vb+fi.Get_Specular_Offset()) = 0xFFFFFFFF;
			}
		}

		vb+=fi.Get_FVF_Size();
	}


	/*
	** Append the UV coordinates to the vertex buffer
	*/
	int uvcount = 0;
	if ((FVF&DX8_FVF_TEX1) == DX8_FVF_TEX1) {
		uvcount = 1;
	}
	if ((FVF&DX8_FVF_TEX2) == DX8_FVF_TEX2) {
		uvcount = 2;
	}
	if ((FVF&DX8_FVF_TEX3) == DX8_FVF_TEX3) {
		uvcount = 3;
	}
	if ((FVF&DX8_FVF_TEX4) == DX8_FVF_TEX4) {
		uvcount = 4;
	}
	if ((FVF&DX8_FVF_TEX5) == DX8_FVF_TEX5) {
		uvcount = 5;
	}
	if ((FVF&DX8_FVF_TEX6) == DX8_FVF_TEX6) {
		uvcount = 6;
	}
	if ((FVF&DX8_FVF_TEX7) == DX8_FVF_TEX7) {
		uvcount = 7;
	}
	if ((FVF&DX8_FVF_TEX8) == DX8_FVF_TEX8) {
		uvcount = 8;
	}

	for (int j=0; j<uvcount; j++) {
		unsigned char *vb=(unsigned char*) l.Get_Vertex_Array();
		const Vector2*uvs=split_table.Get_UV_Array(j);
		if (uvs) {
			for (i=0; i<split_table.Get_Vertex_Count(); i++)
			{
				*(Vector2*)(vb+fi.Get_Tex_Offset(j))=uvs[i];
				vb+=fi.Get_FVF_Size();
			}
		}
	}

	if (!l.Commit()) {
		if (created_vertex_buffer) REF_PTR_RELEASE(vertex_buffer);
		return;
	}

	if (!Generate_Texture_Categories(split_table,used_vertices)) {
		return;
	}

	used_vertices+=needed_vertices;//vertex_count;
}

bool DX8FVFCategoryContainer::Insert_To_Texture_Category(
	Vertex_Split_Table& split_table,
	TextureClass** texs,
	VertexMaterialClass* mat,
	ShaderClass shader,
	int pass,
	unsigned vertex_offset)
{
	/*
	** Try to find a DX8TextureCategoryClass in this FVF container which matches the
	** given textures(one per stage), material and shader combination.
	*/
	bool fit_in_existing_category = false;
	TextureCategoryListIterator it(&texture_category_list[pass]);
	while (!it.Is_Done()) {
		DX8TextureCategoryClass * tex_category=it.Peek_Obj();
		// Compare all stage's textures
		bool all_textures_same = true;
		for (unsigned int stage = 0; stage < MeshMatDescClass::MAX_TEX_STAGES; stage++) {
			all_textures_same = all_textures_same && (tex_category->Peek_Texture(stage) == texs[stage]);
		}
		if (all_textures_same && Equal_Material(tex_category->Peek_Material(),mat) && tex_category->Get_Shader()==shader) {
			const unsigned added_indices=tex_category->Add_Mesh(
				split_table,vertex_offset,used_indices,index_buffer,pass);
			if (added_indices == 0) {
				return false;
			}
			used_indices+=added_indices;
			fit_in_existing_category = true;
			break;
		}
		it.Next();
	}

	if (!fit_in_existing_category) {

		DX8TextureCategoryClass * new_tex_category=W3DNEW DX8TextureCategoryClass(this,texs,shader,mat,pass);
		if (new_tex_category == nullptr) {
			return false;
		}
		const unsigned added_indices=new_tex_category->Add_Mesh(
			split_table,vertex_offset,used_indices,index_buffer,pass);
		if (added_indices == 0) {
			delete new_tex_category;
			return false;
		}
		used_indices+=added_indices;

		/*
		** Add the texture category object into the list, immediately after any existing
		** texture category object which uses the same texture.  This will result in
		** the list always having matching texture categories next to each other.
		*/
		bool found_similar_category = false;
		TextureCategoryListIterator it(&texture_category_list[pass]);
		while (!it.Is_Done()) {
			// Categorize according to first stage's texture for now
			if (it.Peek_Obj()->Peek_Texture(0) == texs[0]) {
				texture_category_list[pass].Add_After(new_tex_category,it.Peek_Obj());
				found_similar_category = true;
				break;
			}
			it.Next();
		}

		if (!found_similar_category) {
			texture_category_list[pass].Add_Tail(new_tex_category);
		}
	}
	return true;
}

const unsigned MAX_ADDED_TYPE_COUNT=64;
struct Textures_Material_And_Shader_Booking_Struct
{
	TextureClass* added_textures[MeshMatDescClass::MAX_TEX_STAGES][MAX_ADDED_TYPE_COUNT];
	VertexMaterialClass* added_materials[MAX_ADDED_TYPE_COUNT];
	ShaderClass added_shaders[MAX_ADDED_TYPE_COUNT];
	unsigned added_type_count;

	Textures_Material_And_Shader_Booking_Struct() : added_type_count(0) {}

	bool Add_Textures_Material_And_Shader(TextureClass** texs, VertexMaterialClass* mat, ShaderClass shd)
	{
		for (unsigned a=0;a<added_type_count;++a) {
			// Compare textures
			bool all_textures_same = true;
			for (unsigned int stage = 0; stage < MeshMatDescClass::MAX_TEX_STAGES; stage++) {
				all_textures_same = all_textures_same && (texs[stage] == added_textures[stage][a]);
			}
			if (all_textures_same && Equal_Material(mat,added_materials[a]) && shd==added_shaders[a]) {
				return false;
			}
		}
		WWASSERT(added_type_count<MAX_ADDED_TYPE_COUNT);
		for (unsigned int stage = 0; stage < MeshMatDescClass::MAX_TEX_STAGES; stage++) {
			added_textures[stage][added_type_count]=texs[stage];
		}
		added_materials[added_type_count]=mat;
		added_shaders[added_type_count]=shd;
		added_type_count++;
		return true;
	}
};

bool DX8FVFCategoryContainer::Generate_Texture_Categories(Vertex_Split_Table& split_table,unsigned vertex_offset)
{
	const unsigned int splitPolygonCount = split_table.Get_Polygon_Count();
	const int meshPassCount =
		split_table.Get_Mesh_Model_Class()->Get_Pass_Count();
	unsigned int index_count = 0;
	if (meshPassCount < 0 ||
		!rts::render::ComputeStaticPolygonIndexCount(splitPolygonCount,
			static_cast<unsigned int>(meshPassCount), &index_count))
	{
		return false;
	}
	const int polygon_count = static_cast<int>(splitPolygonCount);

	/*
	** If we don't have an index buffer yet, allocate one.  Make it hold at least 12000 entries,
	** more if the mesh requires it.
	*/
	bool created_index_buffer=false;
	if (!index_buffer) {
		created_index_buffer=true;
		int ib_size=12000;
		if (static_cast<unsigned int>(ib_size)<index_count)
			ib_size=static_cast<int>(index_count);
		if (sorting) {
			index_buffer=NEW_REF(SortingIndexBufferClass,(ib_size));
		}
		else {
			index_buffer=NEW_REF(DX8IndexBufferClass,(
				ib_size,
				(Supports_NPatch_Geometry() && WW3D::Get_NPatches_Level()>1) ? DX8IndexBufferClass::USAGE_NPATCHES : DX8IndexBufferClass::USAGE_DEFAULT));
		}
	}
	if (!Is_Usable_Static_Index_Buffer(index_buffer)) {
		if (created_index_buffer || used_indices == 0) {
			REF_PTR_RELEASE(index_buffer);
		}
		return false;
	}

	for (unsigned pass=0;pass<split_table.Get_Pass_Count();++pass) {
		Textures_Material_And_Shader_Booking_Struct textures_material_and_shader_booking;

		unsigned old_used_indices=used_indices;

		for (int i=0;i<polygon_count;++i) {
			TextureClass* textures[MeshMatDescClass::MAX_TEX_STAGES];
			// disabled this assert as MAX_TEXTURE_STAGES is now 8, but legacy MeshMat::MAX_TEX_STAGES is still 2
	//		WWASSERT(MAX_TEXTURE_STAGES==MeshMatDescClass::MAX_TEX_STAGES);
			for (int stage=0;stage<MeshMatDescClass::MAX_TEX_STAGES;stage++)
			{
				textures[stage]=split_table.Peek_Texture(i,pass,stage);
			}
			VertexMaterialClass* mat=split_table.Peek_Material(i,pass);
			ShaderClass shader=split_table.Peek_Shader(i,pass);
			if (!textures_material_and_shader_booking.Add_Textures_Material_And_Shader(textures,mat,shader)) continue;

			if (!Insert_To_Texture_Category(split_table,textures,mat,shader,
				pass,vertex_offset)) {
				return false;
			}
		}

		int new_inds=used_indices-old_used_indices;
		WWASSERT(new_inds<=polygon_count*3);
	}
	return true;
}

// ----------------------------------------------------------------------------

DX8SkinFVFCategoryContainer::DX8SkinFVFCategoryContainer(bool sorting)
	:
	DX8FVFCategoryContainer(DX8_FVF_XYZNUV1,sorting),
	VisibleVertexCount(0),
	VisibleSkinHead(nullptr),
	VisibleSkinTail(nullptr)
{
}

// ----------------------------------------------------------------------------

DX8SkinFVFCategoryContainer::~DX8SkinFVFCategoryContainer()
{
#ifdef RTS_HAS_MESH_TASK_PAGE
	if (rts::performance::UseNativeDefaults()) Cancel_Skin_Submission();
#endif
}

// ----------------------------------------------------------------------------

void DX8SkinFVFCategoryContainer::Log(bool only_visible)
{
#ifdef ENABLE_CATEGORY_LOG
	StringClass work(255,true);
	work.Format("DX8SkinFVFCategoryContainer --------------");
	WWDEBUG_SAY((work));

	if (index_buffer) {
		work.Format("IB size (used/total): %d/%d",used_indices,index_buffer->Get_Index_Count());
		WWDEBUG_SAY((work));
	}
	else {
		WWDEBUG_SAY(("EMPTY IB"));
	}

	for (unsigned pass=0;pass<passes;++pass) {
		TextureCategoryListIterator it(&texture_category_list[pass]);
		while (!it.Is_Done()) {
			it.Peek_Obj()->Log(only_visible);
			it.Next();
		}
	}
#endif
}

// ----------------------------------------------------------------------------

void DX8SkinFVFCategoryContainer::Render()
{
#ifdef RTS_HAS_MESH_TASK_PAGE
	if (pendingSkins) return;
#endif
	rts::frame_timing::Scope skinTiming(rts::frame_timing::RendererSkinRender);
	SNAPSHOT_SAY(("DX8SkinFVFCategoryContainer::Render()"));
	if (!Anything_To_Render()) {
		SNAPSHOT_SAY(("Nothing to render"));
		return;
	}
	AnythingToRender=false;

#ifdef RTS_HAS_MESH_TASK_PAGE
	std::optional<PendingSkinSubmission> pending;
	if (rts::performance::UseNativeDefaults()) pendingSkins = &pending.emplace();
	struct Finish {
		DX8SkinFVFCategoryContainer *owner;
		~Finish() { if (owner->pendingSkins) owner->Finish_Skin_Submission(); }
	} finish{this};
	if (pendingSkins && deferredSkins) {
		pendingSkins->previous = deferredSkins;
		// Only now may an old callback submission join the current chain.
		// Failures never change somebody else's intrusive link or offset.
		for (auto it = deferredSkins->skins.rbegin(); it != deferredSkins->skins.rend(); ++it) {
			auto *mesh = it->mesh;
			if (!deferredSkins->Matches(*it)) continue;
			if (mesh->Peek_Next_Visible_Skin() || mesh == VisibleSkinTail) {
				for (auto *live = VisibleSkinHead; live; live = live->Peek_Next_Visible_Skin())
					if (live == mesh) { it->admitted = true; break; }
				continue;
			}
			mesh->Add_Ref();
			if (VisibleSkinTail) VisibleSkinTail->Set_Next_Visible_Skin(mesh);
			else VisibleSkinHead = mesh;
			VisibleSkinTail = mesh;
			VisibleVertexCount += static_cast<unsigned>(it->links.size());
			it->joinedAsDeferred = it->admitted = true;
		}
	}
	if (pendingSkins && !VisibleVertexCount) return;
#endif
	rts::render::SetGameVertexBuffer(static_cast<const VertexBufferClass *>(nullptr));	// Free up the reference to the current vertex buffer
														// (in case it is the dynamic, which may have to be resized)

	//'Generals' customization to allow more than 65535 vertices
	unsigned int maxVertexCount=VisibleVertexCount;
	if (maxVertexCount > 65535)
	{	//clamp vertex count to maximum size that can be indexed by 16-bit index
		maxVertexCount = 65535;
	}

	DynamicVBAccessClass vb(
		sorting ? BUFFER_TYPE_DYNAMIC_SORTING : BUFFER_TYPE_DYNAMIC_DX8,
		dynamic_fvf_type,
		maxVertexCount);
	SNAPSHOT_SAY(("DynamicVBAccess - %s - %d vertices",sorting ? "sorting" : "non-sorting",VisibleVertexCount));

	unsigned int renderedVertexCount=0;
	bool dynamic_buffer_failed = !vb.Is_Valid();

	MeshClass * mesh = VisibleSkinHead;
	MeshClass * remainingMesh = VisibleSkinHead;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	// Only an offset-zero dynamic lock selects DISCARD. NO_OVERWRITE may
	// retain earlier bytes in an unused suffix, so keep its seeded lock.
	const bool overwriteDiscard = !sorting && !dynamic_buffer_failed &&
		vb.Get_Vertex_Buffer_Offset() == 0 && vb.Get_Vertex_Count() == maxVertexCount &&
		vb.Get_Vertex_Stride() == sizeof(VertexFormatXYZNDUV2);
	static const bool batchSkins = [] {
		const char *value = rts::performance::Option("RTS_NATIVE_SKIN_BATCH");
		return value && value[0] == '1' && !value[1];
	}();
	static const bool directSkins = [] {
		const char *value = rts::performance::Option("RTS_SKIN_POSE");
		return value && value[0] == '1' && !value[1];
	}();
#endif
	while (!dynamic_buffer_failed && renderedVertexCount < VisibleVertexCount)
	{	mesh = remainingMesh;
#ifdef RTS_HAS_MESH_TASK_PAGE
		const unsigned beforePage = renderedVertexCount;
#endif
		{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
			DynamicVBAccessClass::WriteLockClass l(&vb, overwriteDiscard);
#else
			DynamicVBAccessClass::WriteLockClass l(&vb);
#endif
			VertexFormatXYZNDUV2 * dest_verts = l.Get_Formatted_Vertex_Array();
			if (!l.Is_Locked() || dest_verts == nullptr) {
				dynamic_buffer_failed = true;
				break;
			}
#ifdef RTS_HAS_MESH_PROFILE
			// One interval per locked page, including validation, deformation,
			// packing and batch completion, never one timer per mesh or vertex.
			rts::mesh_profile::Scope packTiming(rts::mesh_profile::Packing);
#endif
			unsigned vertex_offset=0;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
			// The direct destination is private to this scope. All jobs finish
			// and the logical zero tail is restored before Commit, even on unwind.
			// The owner declines overlaps, gaps and unavailable upload pages.
			auto *direct = directSkins && !sorting && vb.Get_Vertex_Count() == maxVertexCount ?
				l.Try_Begin_Skin_Page() : nullptr;
			if (direct) dest_verts = direct;
			rts::render::SkinDiscardTail tail(dest_verts, (overwriteDiscard || direct) ? maxVertexCount : 0,
				vertex_offset);
			const unsigned left = VisibleVertexCount - renderedVertexCount;
			rts::render::NativeSkinBatch batch(batchSkins && !sorting &&
				vb.Get_Vertex_Count() == maxVertexCount && vb.Get_Vertex_Stride() == sizeof(*dest_verts),
				dest_verts, left < maxVertexCount ? left : maxVertexCount);
#if defined(RTS_HAS_SKIN_STREAM)
			auto *stream = !sorting && vb.Get_Vertex_Count() == maxVertexCount &&
				vb.Get_Vertex_Stride() == sizeof(*dest_verts) ? rts::render::NativeSkinStream::Current() : nullptr;
			if (stream) stream->BeginPage();
#ifdef RTS_HAS_SKIN_PAGE_PROFILE
			rts::mesh_profile::SkinPage profile(direct != nullptr);
#ifdef RTS_HAS_SKIN_SPANS
			if (profile.row && profile.trace->eligibility) {
				auto &a = profile.row->admission;
				a.sorted = sorting;
				a.deferred = !pendingSkins || pendingSkins->previous;
				a.split = VisibleVertexCount > maxVertexCount;
				a.procedural = visible_matpass_head != nullptr;
				for (unsigned pass = 1; pass < passes; ++pass)
					if (!visible_texture_category_list[pass].Is_Empty()) a.extraPass = true;
				a.specialState = DX8TextureCategoryClass::m_gForceMultiply ||
					DX8RendererDebugger::Is_Enabled() || WW3D::Is_Snapshot_Activated();
			}
#endif
#endif
#if defined(RTS_SKIN_AHEAD_IMPL)
			auto *ahead = !sorting && vb.Get_Vertex_Count() == maxVertexCount &&
				vb.Get_Vertex_Stride() == sizeof(*dest_verts) ? rts::render::NativeSkinAhead::Current() : nullptr;
#ifdef RTS_HAS_SKIN_SPANS
			using Span = rts::render::SkinSpanProbe;
			rts::mesh_profile::SkinSpanPage spans(direct != nullptr, pendingSkins && !pendingSkins->previous,
				ahead || profile.row, stream);
#endif
#endif
#endif
#endif
			remainingMesh = nullptr;

			while (mesh != nullptr) {

				MeshModelClass * mmc = mesh->Peek_Model();
#ifdef RTS_HAS_MESH_TASK_PAGE
				const HTreeClass *checkedTree = nullptr;
				if (pendingSkins && pendingSkins->previous) {
					auto *b = pendingSkins->previous->Find(mesh);
					if (b && (b->joinedAsDeferred || b->admitted)) {
						if (b->admitted && !pendingSkins->previous->Matches(*b))
							b->admitted = false;
						if (b->admitted) {
							checkedTree = b->tree;
						} else if (b->joinedAsDeferred) {
							// An earlier page may have rejected this binding during
							// draw. Retire only this span, once, as it leaves the list.
							if (!remainingMesh) VisibleVertexCount -= static_cast<unsigned>(b->links.size());
							mesh = mesh->Peek_Next_Visible_Skin();
							continue;
						}
						// A shared fresh span still uses its live binding below.
					}
				}
				// Fresh and retained submissions both need a live hierarchy.
				if (pendingSkins && (!mmc || !mesh->Get_Container() || !mmc->Get_Flag(MeshModelClass::SKIN))) {
					dynamic_buffer_failed = true;
					break;
				}
#endif
				int mesh_vertex_count=mmc->Get_Vertex_Count();
#ifdef RTS_HAS_MESH_TASK_PAGE
				if (pendingSkins && (mesh_vertex_count <= 0 || unsigned(mesh_vertex_count) >
						VisibleVertexCount - renderedVertexCount)) {
					dynamic_buffer_failed = true;
					break;
				}
#endif
				//'Generals' mod to deal with cases where not all meshes fit in VB.
				if (vertex_offset+mesh_vertex_count > maxVertexCount || remainingMesh)
				{	//flag mesh so we know it didn't fit in the vertex buffer
					mesh->Set_Base_Vertex_Offset(VERTEX_BUFFER_OVERFLOW);
					if (remainingMesh == nullptr)
						remainingMesh = mesh;	//start of meshes that didn't fit in buffer
					mesh = mesh->Peek_Next_Visible_Skin();	//skip rendering this mesh
					continue;
				}
#if defined(RTS_HAS_SKIN_STREAM)
				const unsigned short *checkedStreamLinks = nullptr;
#ifdef RTS_HAS_SKIN_SPANS
				if (spans.sample) spans.Begin(mesh, mesh_vertex_count, _TempVertexBuffer.Length() >= mesh_vertex_count &&
					_TempNormalBuffer.Length() >= mesh_vertex_count);
#endif
#endif
#ifdef RTS_HAS_MESH_TASK_PAGE
				if (pendingSkins && !checkedTree) {
					auto *parent = mesh->Get_Container();
					checkedTree = parent->Get_HTree();
					if (!checkedTree || mesh->Get_Container() != parent || mesh->Peek_Model() != mmc ||
						mmc->Get_Vertex_Count() != mesh_vertex_count) {
						dynamic_buffer_failed = true;
						break;
					}
					const auto *links = Skin_Links(mmc);
					if (!rts::render::ValidSkinLinks(links, mesh_vertex_count, checkedTree->Num_Pivots())) {
						dynamic_buffer_failed = true;
						break;
					}
#if defined(RTS_HAS_SKIN_STREAM)
					// For an exact mesh Get_Num_Polys is just a model read.
					// Keep the second scan for deferred work, custom getters
					// and any scratch growth that can call the allocator.
					if (!pendingSkins->previous && mesh->Is_Attached_Plain_Mesh() &&
						_TempVertexBuffer.Length() >= mesh_vertex_count && _TempNormalBuffer.Length() >= mesh_vertex_count)
						checkedStreamLinks = links;
#if defined(RTS_SKIN_AHEAD_IMPL)
					// Only a fresh retained chain may be inspected ahead. This
					// changes no admission checks or reads on the actual visit.
					if (checkedStreamLinks && stream && stream->HasWindow())
						stream->WarmFollowing<HLodClass>(mesh, VisibleSkinTail);
#endif
#endif
				}
#endif


		// If this assert hits, a skinned mesh has probably been added to the scene more than once.
		// Example: A skinned mesh was added to the scene then it was attached to a bone without being removed from the scene.
		WWASSERT((vertex_offset+mesh_vertex_count)<=VisibleVertexCount);
			DX8_RECORD_SKIN_RENDER(mesh->Get_Num_Polys(),mesh_vertex_count);

				if (_TempVertexBuffer.Length() < mesh_vertex_count) _TempVertexBuffer.Resize(mesh_vertex_count);
				if (_TempNormalBuffer.Length() < mesh_vertex_count) _TempNormalBuffer.Resize(mesh_vertex_count);

				Vector3* loc=&(_TempVertexBuffer[0]);
				Vector3* norm=&(_TempNormalBuffer[0]);
				const Vector2* uv0=mmc->Get_UV_Array_By_Index(0);
				const Vector2* uv1=mmc->Get_UV_Array_By_Index(1);
				const unsigned* diffuse=mmc->Get_Color_Array(0,false);

				VertexFormatXYZNDUV2* verts=dest_verts+vertex_offset;

				bool packed = false;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
				using SkinCache = rts::render::NativeSkinReuse<>;
				SkinCache::Decision reuse = SkinCache::Bypass;
				rts::render::SkinInputs inputs = {nullptr, nullptr, nullptr, uv0, uv1, diffuse};
				unsigned long long pose = 0;
#endif
				{
					rts::frame_timing::Scope skinDeformationTiming(rts::frame_timing::RendererSkinDeformation);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
					// Keep the parallel deformation path and its ownership unchanged.
					if (mesh_vertex_count > 0 && mesh_vertex_count < 1024) {
						const HTreeClass *tree =
#ifdef RTS_HAS_MESH_TASK_PAGE
							checkedTree ? checkedTree :
#endif
							mesh->Get_Container()->Get_HTree();
						pose = tree ? tree->Skin_Pose_Id() : 0;
						if (tree && mmc->Peek_Skin_Inputs(inputs.Positions, inputs.Normals, inputs.Links)) {
							reuse = skinReuse.Probe(mesh, pose, mesh_vertex_count, inputs, verts);
#if defined(RTS_HAS_SKIN_STREAM)
							if (stream) stream->Observe(reuse);
#ifdef RTS_HAS_SKIN_PAGE_PROFILE
							if (profile.row && profile.trace->eligibility) {
								if (reuse == SkinCache::Restored) profile.row->admission.restored += mesh_vertex_count;
								if (reuse == SkinCache::Capture) profile.row->admission.reuseCapture += mesh_vertex_count;
							}
#endif
#ifdef RTS_HAS_SKIN_SPANS
							if (spans.mesh.page) {
								if (reuse != SkinCache::Bypass) spans.mesh.Reject(Span::Reuse);
								else if (!pose || !checkedStreamLinks || checkedStreamLinks != inputs.Links)
									spans.mesh.Reject(Span::Inputs);
							}
#endif
#endif
							// Fused writing is measured wholly in the deformation
							// scope. Only the separate staging path needs packing.
							// Cache captures must be complete before Store. Only a
							// bypass has no further consumer until this page commits.
							packed = reuse == SkinCache::Restored ||
								(batchSkins && reuse == SkinCache::Bypass &&
									batch.Queue(*tree, inputs, mesh_vertex_count, vertex_offset)) ||
#if defined(RTS_SKIN_AHEAD_IMPL)
								(ahead && ahead->Copy(*tree, pose, inputs, mesh_vertex_count, verts)) ||
#endif
#if defined(RTS_HAS_SKIN_STREAM)
								(stream && [&] {
#ifdef RTS_HAS_SKIN_SPANS
									if (spans.mesh.page)
										return stream->TryPackLive(*tree, inputs, mesh_vertex_count, verts,
											checkedStreamLinks, &spans.mesh);
#endif
#ifdef RTS_HAS_SKIN_PAGE_PROFILE
									if (profile.row) {
										const auto before = _mm_getcsr();
										const auto start = profile.Clock();
										if (!stream->TryPackLive(*tree, inputs, mesh_vertex_count, verts,
											checkedStreamLinks)) return false;
										profile.Observe(mesh, *tree, inputs, mesh_vertex_count, verts, before, start,
											reuse == SkinCache::Bypass && checkedStreamLinks &&
											(!profile.trace->eligibility || checkedStreamLinks == inputs.Links));
										return true;
									}
#endif
									return stream->TryPackLive(*tree, inputs, mesh_vertex_count, verts, checkedStreamLinks);
								}()) ||
#endif
								rts::render::TryPackSerialSkin(*tree, inputs, mesh_vertex_count, verts);
						}
					}
#endif
#ifdef RTS_HAS_SKIN_SPANS
					// A configured batch can decline small pages. Count the actual
					// writer selected for this mesh, including queue acceptance.
					if (spans.mesh.page) spans.mesh.Reject(packed ? Span::OtherWriter : Span::Inputs);
#endif
					if (!packed) {
#ifdef RTS_HAS_MESH_TASK_PAGE
						if (checkedTree) mmc->get_deformed_vertices(loc, norm, checkedTree);
						else
#endif
						mesh->Get_Deformed_Vertices(loc,norm);
					}
				}

				if (!packed) {
					rts::frame_timing::Scope skinPackingTiming(rts::frame_timing::RendererSkinPacking);
					for (int v=0;v<mesh_vertex_count;++v) {
						verts[v].x=(*loc)[0];
						verts[v].y=(*loc)[1];
						verts[v].z=(*loc)[2];
						verts[v].nx=(*norm)[0];
						verts[v].ny=(*norm)[1];
						verts[v].nz=(*norm)[2];
						if (diffuse) {
							verts[v].diffuse=*diffuse++;
						}
						else {
							verts[v].diffuse=0;
						}
						if (uv0) {
							verts[v].u1=(*uv0)[0];
							verts[v].v1=(*uv0)[1];
							uv0++;
						}
						else {
							verts[v].u1=0.0f;
							verts[v].v1=0.0f;
						}
						if (uv1) {
							verts[v].u2=(*uv1)[0];
							verts[v].v2=(*uv1)[1];
							uv1++;
						}
						else {
							verts[v].u2=0.0f;
							verts[v].v2=0.0f;
						}

						loc++;
						norm++;
					}
				}
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
				if (reuse == SkinCache::Capture) {
					rts::frame_timing::Scope cachePackingTiming(rts::frame_timing::RendererSkinPacking);
					skinReuse.Store(mesh, pose, mesh_vertex_count, inputs, verts);
				}
#endif
				mesh->Set_Base_Vertex_Offset(vertex_offset);
				vertex_offset+=mesh_vertex_count;
				renderedVertexCount += mesh_vertex_count;

				mesh = mesh->Peek_Next_Visible_Skin();
			}
#ifdef RTS_HAS_MESH_TASK_PAGE
			if (dynamic_buffer_failed) break;
#endif
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
			if (batchSkins) {
				rts::frame_timing::Scope batchTiming(rts::frame_timing::RendererSkinDeformation);
				batch.Finish();
			}
#endif
			{
#ifdef RTS_HAS_MESH_PROFILE
				packTiming.Finish();
				rts::mesh_profile::Scope commitTiming(rts::mesh_profile::Commit);
#endif
				rts::frame_timing::Scope skinCommitTiming(rts::frame_timing::RendererSkinCommit);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
				tail.Finish();
#endif
				if (!l.Commit()) {
					dynamic_buffer_failed = true;
					break;
				}
#ifdef RTS_HAS_SKIN_PAGE_PROFILE
				if (profile.row) profile.row->vertices = vertex_offset;
#ifdef RTS_HAS_SKIN_SPANS
				if (spans.sample) spans.committed = spans.sample->accounted == vertex_offset && vertex_offset;
#endif
#endif
			}
		}

#ifdef RTS_HAS_MESH_TASK_PAGE
		if (pendingSkins) {
			// A single oversized mesh or a changed count cannot advance
			// this VB. Never replay earlier ranges against a reused page.
			if (renderedVertexCount == beforePage) {
				dynamic_buffer_failed = true;
				break;
			}
			Release_Skins_Until(remainingMesh);
		}
#endif
		SNAPSHOT_SAY(("Set vb: %x ib: %x",&vb.FVF_Info(),index_buffer));

		if (!rts::render::SetGameVertexBuffer(vb)) {
			dynamic_buffer_failed = true;
			break;
		}
		rts::render::SetGameIndexBuffer(index_buffer, 0);

		//Flush the meshes which fit in the vertex buffer, applying all texture variations
		{
#ifdef RTS_HAS_MESH_PROFILE
			rts::mesh_profile::Scope categoryTiming(rts::mesh_profile::Categories);
#endif
			rts::frame_timing::Scope skinDrawCategoriesTiming(rts::frame_timing::RendererSkinDrawCategories);
			for (unsigned pass=0;pass<passes;++pass) {
				SNAPSHOT_SAY(("Pass: %d",pass));

				TextureCategoryListIterator it(&visible_texture_category_list[pass]);
				while (!it.Is_Done()) {
					it.Peek_Obj()->Render();
					it.Next();
				}
			}

			Render_Procedural_Material_Passes();
		}
	}

#ifdef RTS_HAS_MESH_TASK_PAGE
	if (pendingSkins) return; // Finish drains failed work and publishes callback submissions.
#endif
	//remove all the rendered data from queues
	for (unsigned pass=0;pass<passes;++pass) {
		while (DX8TextureCategoryClass * tex = visible_texture_category_list[pass].Remove_Head()) {
		}
	}

	WWASSERT(dynamic_buffer_failed || renderedVertexCount==VisibleVertexCount);

	clearVisibleSkinList();
}

bool DX8SkinFVFCategoryContainer::Check_If_Mesh_Fits(MeshModelClass* mmc)
{
	unsigned int required_indices = 0;
	if (!Compute_Static_Mesh_Index_Count(mmc, &required_indices))
		return false;
	if (!index_buffer) return true;	// No IB created - mesh will fit as a new ib will be created when inserting
	if (used_indices <= index_buffer->Get_Index_Count() &&
		required_indices <= index_buffer->Get_Index_Count()-used_indices) {
		return true;
	}
	return false;
}

#ifdef RTS_HAS_MESH_TASK_PAGE
bool DX8SkinFVFCategoryContainer::Registered_Skin(MeshModelClass *model, const void *polygon, const void *category) const
{
	auto *first = model->PolygonRendererList.Peek_Head();
	if (!first || !first->Get_Texture_Category() || first->Get_Texture_Category()->Get_Container() != this)
		return false;
	if (!polygon) return true;
	DX8PolygonRendererListIterator live(&model->PolygonRendererList);
	while (!live.Is_Done()) {
		auto *renderer = live.Peek_Obj();
		if (renderer == polygon)
			return renderer->Get_Texture_Category() == category && renderer->Get_Mesh_Model_Class() == model;
		live.Next();
	}
	return false;
}

const unsigned short *DX8SkinFVFCategoryContainer::Skin_Links(MeshModelClass *model)
{
	const int count = model->Get_Vertex_Count();
	if (count <= 0 || count > 65535 || !model->VertexBoneLink || model->VertexBoneLink->Get_Count() < count)
		return nullptr;
	return model->VertexBoneLink->Get_Array();
}

void DX8SkinFVFCategoryContainer::Release_Skins_Until(MeshClass *remaining)
{
	// The intrusive queue owns one reference until the current range
	// is prepared. Unlink before any draw can drop the last task ref.
	while (VisibleSkinHead != remaining) {
		MeshClass *mesh = VisibleSkinHead;
		VisibleSkinHead = mesh->Peek_Next_Visible_Skin();
		if (!VisibleSkinHead) VisibleSkinTail = nullptr;
		mesh->Set_Next_Visible_Skin(nullptr);
		mesh->Release_Ref();
	}
}

void DX8SkinFVFCategoryContainer::Finish_Skin_Submission()
{
	// A failed allocation, lock, commit or bind invalidates every undrawn
	// range. Retire both kinds of tasks before making new work visible.
	Release_Skins_Until(nullptr);
	VisibleVertexCount = 0;
	for (unsigned pass = 0; pass < passes; ++pass) {
		while (auto *category = visible_texture_category_list[pass].Remove_Head())
			if (category->Anything_To_Render()) category->Clear_Render_List();
	}
	while (visible_matpass_head) {
		auto *task = visible_matpass_head;
		visible_matpass_head = task->Get_Next_Visible();
		delete task;
	}

	auto &next = *pendingSkins;
	next.previous = nullptr;
	delete deferredSkins;
	deferredSkins = nullptr;
	visible_matpass_head = next.first;
	visible_matpass_tail = next.last;
	AnythingToRender = next.first != nullptr;
	for (unsigned pass = 0; pass < passes; ++pass) {
		while (auto *category = next.categories[pass].Remove_Head()) {
			// Both category order and polygon order are already LIFO.
			category->render_task_head = category->nextSkinTasks;
			category->nextSkinTasks = nullptr;
			++category->renderListEpoch;
			visible_texture_category_list[pass].Add_Tail(category);
			AnythingToRender = true;
		}
	}
	deferredSkins = next.next.release();
	if (deferredSkins) deferredSkins->owner = this;
	pendingSkins = nullptr;
}

void DX8SkinFVFCategoryContainer::Cancel_Skin_Submission()
{
	PendingSkinSubmission cancel;
	cancel.closing = true;
	pendingSkins = &cancel;
	Finish_Skin_Submission();
}
#endif

void DX8SkinFVFCategoryContainer::clearVisibleSkinList()
{
	while (VisibleSkinHead != nullptr)
	{
		MeshClass* next = VisibleSkinHead->Peek_Next_Visible_Skin();
		VisibleSkinHead->Set_Next_Visible_Skin(nullptr);
		VisibleSkinHead = next;
	}
	VisibleSkinHead = nullptr;
	VisibleSkinTail = nullptr;
	VisibleVertexCount = 0;
}

void DX8SkinFVFCategoryContainer::Add_Visible_Skin(MeshClass * mesh)
{
#ifdef RTS_HAS_MESH_TASK_PAGE
	if (pendingSkins) {
		if (pendingSkins->closing) return;
		// A callback can submit the very same mesh that still belongs to
		// the active chain. Wait for validation at the next flush.
		pendingSkins->Next().Capture(mesh);
		return;
	}
#endif
	if (mesh->Peek_Next_Visible_Skin() != nullptr || mesh == VisibleSkinTail)
	{
		DEBUG_CRASH(("Mesh %s is already a visible skin, and we tried to add it again... please notify Mark W or Steven J immediately!",mesh->Get_Name()));
		return;
	}
	if (VisibleSkinHead == nullptr)
		VisibleSkinTail = mesh;
#ifdef RTS_HAS_MESH_TASK_PAGE
	if (rts::performance::UseNativeDefaults()) mesh->Add_Ref();
#endif
	mesh->Set_Next_Visible_Skin(VisibleSkinHead);
	VisibleSkinHead = mesh;
	VisibleVertexCount += mesh->Peek_Model()->Get_Vertex_Count();
#if defined(RTS_SKIN_AHEAD_IMPL)
	// Snapshot only published exact meshes. No validation, lazy generation
	// or virtual calls here: the live consumer still runs all of them.
	auto *ahead = !sorting ? rts::render::NativeSkinAhead::Current() : nullptr;
	if (!ahead || !mesh->Is_Attached_Plain_Mesh()) return;
	auto *parent = mesh->Get_Container();
	if (!parent || typeid(*parent) != typeid(HLodClass)) return;
	const auto *tree = static_cast<HLodClass *>(parent)->Animatable3DObjClass::Get_HTree();
	const auto pose = tree ? tree->Skin_Pose_Id() : 0;
	if (!pose) return;
	auto *model = mesh->Peek_Model();
	rts::render::SkinInputs inputs = {};
	if (!model->Peek_Skin_Inputs(inputs.Positions, inputs.Normals, inputs.Links)) return;
	inputs.UV0 = model->Get_UV_Array_By_Index(0);
	inputs.UV1 = model->Get_UV_Array_By_Index(1);
	inputs.Diffuse = model->Get_Color_Array(0, false);
	ahead->Gather(*tree, pose, inputs, model->Get_Vertex_Count());
#endif
}


// ----------------------------------------------------------------------------

void DX8SkinFVFCategoryContainer::Reset()
{
#ifdef RTS_HAS_MESH_TASK_PAGE
	if (rts::performance::UseNativeDefaults()) Cancel_Skin_Submission();
	else
#endif
	clearVisibleSkinList();

	for (unsigned pass=0;pass<passes;++pass) {
		while (DX8TextureCategoryClass* texture_category=texture_category_list[pass].Peek_Head()) {
			delete texture_category;
		}
	}

	REF_PTR_RELEASE(index_buffer);
	used_indices=0;
}

// ----------------------------------------------------------------------------

void DX8SkinFVFCategoryContainer::Add_Mesh(MeshModelClass* mmc)
{
	unsigned int required_indices = 0;
	if (!Compute_Static_Mesh_Index_Count(mmc, &required_indices))
	{
		return;
	}
	Vertex_Split_Table split_table(mmc);

	Generate_Texture_Categories(split_table,0);
}

// ----------------------------------------------------------------------------

unsigned DX8TextureCategoryClass::Add_Mesh(
	Vertex_Split_Table& split_table,
	unsigned vertex_offset,
	unsigned index_offset,
	IndexBufferClass* index_buffer,
	unsigned pass)
{
	if (!Is_Usable_Static_Index_Buffer(index_buffer)) {
		return 0;
	}
	int poly_count=split_table.Get_Polygon_Count();

	unsigned index_count=0;

	/*
	** Count the polygons in the given mesh in the given pass which match this texture category
	*/
	unsigned polygons=0;

	for (int i=0;i<poly_count;++i) {
		bool all_textures_same = true;
		for (unsigned int stage = 0; stage < MeshMatDescClass::MAX_TEX_STAGES; stage++) {
			all_textures_same = all_textures_same && (split_table.Peek_Texture(i, pass, stage) == textures[stage]);
		}
		VertexMaterialClass* mat=split_table.Peek_Material(i,pass);
		ShaderClass shd=split_table.Peek_Shader(i,pass);

		if (all_textures_same && Equal_Material(mat,material) && shd==shader) {
			polygons++;
		}
	}

	/*
	** Add the indices for the polygons that match into this renderer's dx8 index table.
	*/
	if (polygons) {

		index_count=polygons*3;
#ifndef ENABLE_STRIPING
		bool stripify=false;
#else
		bool stripify=true;
		if (index_buffer->Type()==BUFFER_TYPE_SORTING || index_buffer->Type()==BUFFER_TYPE_DYNAMIC_SORTING) {
			stripify=false;
		}
#endif // ;
		const TriIndex* src_indices=(const TriIndex*)split_table.Get_Polygon_Array(pass);//mmc->Get_Polygon_Array();

		if (stripify) {
			int* triangles=W3DNEWARRAY int[index_count];
			if (triangles == nullptr) {
				return 0;
			}
			int triangle_index_count=0;
			for (int i=0;i<poly_count;++i) {
				bool all_textures_same = true;
				for (unsigned int stage = 0; stage < MeshMatDescClass::MAX_TEX_STAGES; stage++) {
					all_textures_same = all_textures_same && (split_table.Peek_Texture(i, pass, stage) == textures[stage]);
				}
				VertexMaterialClass* mat=split_table.Peek_Material(i,pass);
				ShaderClass shd=split_table.Peek_Shader(i,pass);

				if (all_textures_same && Equal_Material(mat,material) && shd==shader) {
					triangles[triangle_index_count++]=src_indices[i][0]+vertex_offset;
					triangles[triangle_index_count++]=src_indices[i][1]+vertex_offset;
					triangles[triangle_index_count++]=src_indices[i][2]+vertex_offset;
				}
			}

			int* strips=StripOptimizerClass::Stripify(triangles, triangle_index_count/3);
			delete[] triangles;
			if (strips == nullptr) {
				return 0;
			}
			int* strip=StripOptimizerClass::Combine_Strips(strips+1,strips[0]);
			delete[] strips;
			if (strip == nullptr) {
				return 0;
			}

			if (index_count<unsigned(strip[0])) {
				stripify=false;
			}
			else {
				index_count=strip[0];
				unsigned short vmin=0xffff;
				unsigned short vmax=0;

				{
					IndexBufferClass::AppendLockClass l(index_buffer,index_offset,index_count);
					unsigned short* dst_indices=l.Get_Index_Array();
					if (!l.Is_Locked() || dst_indices == nullptr) {
						delete[] strip;
						return 0;
					}

					/*
					** Iterate over the polys for this pass, adding each one that matches this texture+material+shader
					*/
					for (unsigned i=0;i<index_count;++i) {
						unsigned short idx;

						idx=(unsigned short)(strip[i+1]);
						vmin=MIN(vmin,idx);
						vmax=MAX(vmax,idx);
						*dst_indices++=idx;
					}

					if (!l.Commit()) {
						delete[] strip;
						return 0;
					}
				}
				DX8PolygonRendererClass* p_renderer=W3DNEW DX8PolygonRendererClass(
					index_count,
					split_table.Get_Mesh_Model_Class(),
					this,
					vertex_offset,
					index_offset,
					true,
					pass);
				if (p_renderer == nullptr) {
					delete[] strip;
					return 0;
				}
				p_renderer->Set_Vertex_Index_Range(vmin,vmax-vmin+1);
				PolygonRendererList.Add_Tail(p_renderer);
			}
			delete[] strip;
		}

		// Need to check stripify again as it may be changed to false by the previous statement
		if (!stripify ) {
			IndexBufferClass::AppendLockClass l(index_buffer,index_offset,index_count);
			unsigned short* dst_indices=l.Get_Index_Array();
			if (!l.Is_Locked() || dst_indices == nullptr) {
				return 0;
			}

			unsigned short vmin=0xffff;
			unsigned short vmax=0;

			/*
			** Iterate over the polys for this pass, adding each one that matches this texture+material+shader
			*/
			for (int i=0;i<poly_count;++i) {
				bool all_textures_same = true;
				for (unsigned int stage = 0; stage < MeshMatDescClass::MAX_TEX_STAGES; stage++) {
					all_textures_same = all_textures_same && (split_table.Peek_Texture(i, pass, stage) == textures[stage]);
				}
				VertexMaterialClass* mat=split_table.Peek_Material(i,pass);
				ShaderClass shd=split_table.Peek_Shader(i,pass);

				if (all_textures_same && Equal_Material(mat,material) && shd==shader) {
					unsigned short idx;

					idx=(unsigned short)(src_indices[i][0]+vertex_offset);
					vmin=MIN(vmin,idx);
					vmax=MAX(vmax,idx);
					*dst_indices++=idx;
//					WWDEBUG_SAY(("%d, ",idx));

					idx=(unsigned short)(src_indices[i][1]+vertex_offset);
					vmin=MIN(vmin,idx);
					vmax=MAX(vmax,idx);
					*dst_indices++=idx;
//					WWDEBUG_SAY(("%d, ",idx));

					idx=(unsigned short)(src_indices[i][2]+vertex_offset);
					vmin=MIN(vmin,idx);
					vmax=MAX(vmax,idx);
					*dst_indices++=idx;
//					WWDEBUG_SAY(("%d",idx));
				}
			}

			WWASSERT((vmax-vmin)<split_table.Get_Mesh_Model_Class()->Get_Vertex_Count());

			WWASSERT(index_count<=unsigned(split_table.Get_Polygon_Count()*3));
			if (!l.Commit()) {
				return 0;
			}
			DX8PolygonRendererClass* p_renderer=W3DNEW DX8PolygonRendererClass(
				index_count,
				split_table.Get_Mesh_Model_Class(),
				this,
				vertex_offset,
				index_offset,
				false,
				pass);
			if (p_renderer == nullptr) {
				return 0;
			}
			p_renderer->Set_Vertex_Index_Range(vmin,vmax-vmin+1);
			PolygonRendererList.Add_Tail(p_renderer);
		}
	}

	return index_count;
}

// ----------------------------------------------------------------------------

void DX8TextureCategoryClass::Render()
{
	// A nested render must not replay this draw or replace its material.
	if (renderingList || clearingList) return;
	renderingList = true;
	struct EndRender { bool &busy; ~EndRender() { busy = false; } } end{renderingList};
#if defined(RTS_HAS_MESH_PROFILE) && defined(RTS_HAS_MESH_TASK_PAGE)
	rts::mesh_schedule::Category schedule;
#endif
#ifdef RTS_HAS_MESH_PROFILE
	rts::mesh_profile::Scope setupTiming(rts::mesh_profile::Setup);
#endif
	// A category/pass is an encounter-order boundary, before its material or
	// mapper callbacks can mutate the logical state used by a saved prefix.
	if (rts::render::FlushGameRigidDraws() != rts::render::RENDER_RESULT_OK)
	{
		Clear_Render_List();
		return;
	}
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	const bool directLeaves = rts::render::MeshTemplatesEnabled();
	const bool meshLanes = rts::render::MeshLanesEnabled();
	const bool meshStream = rts::render::MeshStreamEnabled();
	const bool meshVisit = rts::render::MeshVisitEnabled();
#if !defined(_M_ARM64EC) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
#ifdef RTS_HAS_TREAD_MATERIAL
	static const bool treadStream = rts::render::GameMapperStream::TreadStreamEnabled();
	static const bool treadMaterial = treadStream || rts::performance::IsOne(std::getenv("RTS_TREAD_MATERIAL"));
	std::optional<rts::render::LegacyVertexMaterialState> treadBase;
#else
	constexpr bool treadStream = false;
#endif
	static const bool treadWorld = rts::performance::IsOne(std::getenv("RTS_TREAD_WORLD")) ||
		(treadStream && rts::performance::IsOne(rts::performance::Option("RTS_TREAD_WORLD")));
#endif
	const bool rigidLanes = rts::render::RigidLanesEnabled();
	const bool categoryStream = rigidLanes && directLeaves && rts::render::CategoryStreamEnabled();
	const bool materialStream = categoryStream && rts::render::MaterialStreamEnabled();
	const bool categoryRanges = materialStream && rts::render::CategoryRangesEnabled();
	std::optional<rts::render::GameRigidMeshScope> rigidRun;
	// Cover the first task (including singletons) during category setup.
	// Material callbacks can change the list, so fetch its head again below.
	if (render_task_head)
		render_task_head->Peek_Mesh()->Prefetch_Native_Lighting();
#ifdef RTS_HAS_MESH_TASK_PAGE
	else if (auto *first = taskPage.Head())
		first->Peek_Mesh()->Prefetch_Native_Lighting();
#endif
#endif
	#ifdef WWDEBUG
	if (!WW3D::Expose_Prelit()) {
	#endif

		for (unsigned i=0;i<MeshMatDescClass::MAX_TEX_STAGES;++i)
		{
			SNAPSHOT_SAY(("Set_Texture(%d,%s)",i,Peek_Texture(i) ? Peek_Texture(i)->Get_Texture_Name().str() : "null"));
			rts::render::SetGameTexture(i,Peek_Texture(i));
		}

	#ifdef WWDEBUG
	}
	#endif

	SNAPSHOT_SAY(("Set_Material(%s)",Peek_Material() ? Peek_Material()->Get_Name() : "null"));
	VertexMaterialClass *vmaterial=(VertexMaterialClass *)Peek_Material();	//ugly cast from const but we'll restore it after changes so okay. -MW
	rts::render::SetGameMaterial(vmaterial);

	SNAPSHOT_SAY(("Set_Shader(%x)",Get_Shader().Get_Bits()));
	ShaderClass theShader = Get_Shader();

	//Setup an alpha blend version of this shader just in case it's needed. -MW
	ShaderClass theAlphaShader = theShader;
	theAlphaShader.Set_Src_Blend_Func(ShaderClass::SRCBLEND_SRC_ALPHA);
	theAlphaShader.Set_Dst_Blend_Func(ShaderClass::DSTBLEND_ONE_MINUS_SRC_ALPHA);
	//if we want to allow other translucent polygons behind this mesh, we need to disable z-write but
	//this will cause sorting errors on this mesh.
	//theAlphaShader.Set_Depth_Mask(ShaderClass::DEPTH_WRITE_DISABLE);

	rts::render::SetGameShader(theShader);

	if (m_gForceMultiply && theShader.Get_Dst_Blend_Func() == ShaderClass::DSTBLEND_ZERO) {
		theShader.Set_Dst_Blend_Func(ShaderClass::DSTBLEND_SRC_COLOR);
		theShader.Set_Src_Blend_Func(ShaderClass::SRCBLEND_ZERO);
		rts::render::SetGameShader(theShader);
		//VertexMaterialClass *material = VertexMaterialClass::Get_Preset(VertexMaterialClass::PRELIT_DIFFUSE);
		//rts::render::SetGameMaterial(material);
		//REF_PTR_RELEASE(material);
		rts::render::ApplyGameRenderStateChanges();
		rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_SOURCE_BLEND, rts::render::RENDER_BLEND_DESTINATION_COLOR);
	}


#ifdef RTS_HAS_MESH_PROFILE
	setupTiming.Finish();
#endif
	listCleared = false;
	const unsigned int listEpoch = renderListEpoch;
#if defined(RTS_HAS_MESH_PROFILE) && defined(RTS_HAS_MESH_TASK_PAGE)
	if (schedule.probe) {
		auto &sample = *schedule.probe->row;
		if (container && container->pendingSkins) ++sample.skins;
		if (render_task_head) ++sample.linked;
	}
#endif

	// Light/world commands and mesh release can change user data. Always
	// read it at the original call site, including both override queries.
	const auto userData = [&](MeshClass *mesh) {
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		if (directLeaves && mesh->Is_Attached_Plain_Mesh())
			return mesh->MeshClass::Get_User_Data();
#endif
		return mesh->Get_User_Data();
	};
	const auto rigidModel = [](MeshModelClass *model) {
		return model->Get_Pass_Count() == 1 &&
			!model->Get_Flag(MeshModelClass::SKIN) &&
			!model->Get_Flag(MeshModelClass::ALIGNED) &&
			!model->Get_Flag(MeshModelClass::ORIENTED) &&
			!model->Get_Flag(MeshGeometryClass::SORT);
	};
	const auto plainOverrides = [&](MeshClass *mesh) {
		return mesh->Get_ObjectScale() == 1.0f && mesh->Get_Alpha_Override() == 1.0f &&
			userData(mesh) == nullptr;
	};

	// Both queues use the same live material, state and callback path. The
	// linked prefix also handles the entire category when paging is off.
	struct Links {
		DX8TextureCategoryClass &Owner;
		using Task = PolyRenderTaskClass;
		using Held = std::unique_ptr<Task>;
		Task *Head() const { return Owner.render_task_head; }
		Task *Next(Task *task) const { return task->Get_Next_Visible(); }
		Held Take(Task *task, Task *last, Task *next)
		{
			if (last) last->Set_Next_Visible(next);
			else Owner.render_task_head = next;
			return Held(task);
		}
		void Restore(Held &active, Task *, Task *&last, Task *next)
		{
			if (!last && Head() != next) {
				last = Head();
				while (Next(last) != next) last = Next(last);
			}
			if (last) last->Set_Next_Visible(active.release());
			else Owner.render_task_head = active.release();
		}
#ifdef _WIN64
		bool HasRoom() const { return Owner.idleRigidCount < Owner.idleRigidLimit; }
		void Retire(Held &active, bool recycle)
		{
			if (recycle) Owner.Retire_Rigid_Task(active.release());
			else active.reset();
		}
#endif
	} links{*this};
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	bool skippedSkin = false;
#endif
	const auto renderQueue = [&](auto &queue) {
	auto *prt = queue.Head();
	decltype(prt) last_prt = nullptr;
#ifdef RTS_HAS_MESH_TASK_PAGE
	std::optional<rts::render::GameRigidMeshScope> skinRun;
	const bool skinSubmit = !std::is_same_v<decltype(queue), Links &> && container &&
		container->pendingSkins && meshVisit && directLeaves && meshStream && rts::render::SkinSubmitEnabled();
#endif
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	if (directLeaves && prt && queue.Next(prt))
		queue.Next(prt)->Peek_Mesh()->Prefetch_Native_Lighting();
#endif
	while (prt) {
		bool lightsApplied = false;
#ifdef RTS_HAS_MESH_TASK_PAGE
		bool skinFlushed = false;
#endif
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		using LaneResult = rts::render::GameRigidMeshScope::LaneResult;
		std::optional<LaneResult> resume;
		// Only keepRun below can bring a pin to this point. The preceding
		// append and non-final release made no calls out, so the category,
		// material and shader checks still hold. Do not cross a skin page.
		if (categoryStream && rigidRun && !skippedSkin && queue.HasRoom() &&
			!m_gForceMultiply && pass == 0 && !WW3D::Is_Snapshot_Activated()) {
#ifdef RTS_HAS_MESH_PROFILE
			rts::mesh_profile::Scope continuationTiming(rts::mesh_profile::Continuation);
#endif
			// Only reuse within this uninterrupted continuation. Even the
			// first leaf is checked afresh, since the previous task could
			// have called virtual getters before joining the rigid lane.
			MeshModelClass *lastModel = nullptr;
			// A vehicle can alternate several polygons in this category.
			// Remember only the rigid-model and non-strip range checks, for
			// exactly this uninterrupted run. A decline ends the run before
			// any service, virtual call or potentially final release.
			struct RangeSlot {
				MeshModelClass *model;
				DX8PolygonRendererClass *polygon;
				decltype(std::declval<DX8PolygonRendererClass &>().Get_Rigid_Range()) range;
			};
			RangeSlot ranges[8];
			unsigned occupied = 0;
			rts::render::GameRigidMeshScope::CategoryRun run;
			run.category = this;
#ifdef RTS_HAS_MESH_TASK_PAGE
			// A first continuation can establish the view. At least one
			// subsequent task is needed to write through it.
			const bool writer = !std::is_same_v<decltype(queue), Links &> &&
				queue.Next(prt) && rts::render::RigidRunWriterEnabled();
			if constexpr (!std::is_same_v<decltype(queue), Links &>)
				run.page = queue.StartRigidPage(writer) || writer;
#endif
			auto *materialStats = materialStream ? rts::render::MaterialStreamCounts::Current() : nullptr;
#ifdef RTS_HAS_MESH_TASK_PAGE
			auto *planStats = materialStats ? rts::render::MeshTaskPageCounts::Current() : nullptr;
#endif
			const auto append = [&](auto *task, [[maybe_unused]] auto writeRun) {
					MeshClass *leaf = task->Peek_Mesh();
					if (!rts::render::MeshLaneHierarchyReady(leaf) || leaf->Num_Refs() <= 1) return false;
					auto *model = leaf->Peek_Model();
					const bool sameModel = materialStream && model == lastModel;
					DX8PolygonRendererClass *polygon = task->Peek_Polygon_Renderer();
					const bool samePolygon = materialStream && polygon == run.geometry;
					const unsigned slot = rts::render::CategoryRangeSlot(polygon);
					const bool hit = categoryRanges && !samePolygon && (occupied & (1u << slot)) &&
						ranges[slot].polygon == polygon && ranges[slot].model == model;
					if ((!sameModel && !hit && !rigidModel(model)) || leaf->Get_ObjectScale() != 1.0f ||
						leaf->Get_Alpha_Override() != 1.0f || leaf->MeshClass::Get_User_Data()) return false;
					const unsigned base = leaf->Get_Base_Vertex_Offset();
					if (base == VERTEX_BUFFER_OVERFLOW || static_cast<int>(base) < 0) return false;
					// Only index fields survive a prior visit. The live model,
					// overrides and base were checked above, even on a plan hit.
					if (!samePolygon) {
						decltype(polygon->Get_Rigid_Range()) range;
						if (hit) range = ranges[slot].range;
						else {
#ifdef RTS_HAS_MESH_TASK_PAGE
							rts::render::CategoryPlanSlot *plan = nullptr;
							if constexpr (!std::is_same_v<decltype(queue), Links &>)
								if (materialStream) plan = queue.PlanFor(task);
							if (plan) {
								bool reused;
								if (!plan->Resolve(*polygon, range, reused)) return false;
								if (planStats) {
									++planStats->planReads;
									planStats->planHits += reused;
								}
							} else
#endif
							{
								if (polygon->Is_Strip()) return false;
								range = polygon->Get_Rigid_Range();
							}
						}
						if (categoryRanges && !hit) {
							ranges[slot] = {model, polygon, range};
							occupied |= 1u << slot;
						}
						run.geometry = polygon;
						run.startIndex = range.startIndex;
						run.triangles = range.triangles;
						run.minVertex = range.minVertex;
						run.vertices = range.vertices;
					}
#ifdef RTS_HAS_MESH_TASK_PAGE
					if (run.page) {
						if constexpr (!std::is_same_v<decltype(queue), Links &>) {
							if constexpr (decltype(writeRun)::value) queue.WarmRigidPage(task);
							else queue.WarmRigidPage();
						}
					} else
#endif
					if (auto *next = queue.Next(task))
						if (auto *ahead = queue.Next(next))
							ahead->Peek_Mesh()->Prefetch_Native_Lighting();
					auto *lights = leaf->Get_Lighting_Environment();
					bool identity;
					// MeshLaneHierarchyReady proved the clean, plain-parent case.
					// All reads since then are direct and cannot dirty the parent.
					const Matrix3D &world = leaf->Get_Transform_No_Validity_Check(identity);
					Matrix3D unit;
					if (identity) unit.Make_Identity();
					run.baseVertex = base;
					if (materialStats) {
						++materialStats->candidates;
						if (sameModel) ++materialStats->sameModel;
						if (samePolygon) ++materialStats->samePolygon;
						if (hit) ++materialStats->rangeHits;
					}
					LaneResult result;
#ifdef RTS_HAS_MESH_TASK_PAGE
					if constexpr (decltype(writeRun)::value)
						result = rigidRun->TryRunDraw(lights, identity ? unit : world, lightsApplied, run);
					else
#endif
						result = rigidRun->TryCategoryDraw(lights, identity ? unit : world, lightsApplied, run);
					if (result == LaneResult::Appended) {
						if (materialStream) lastModel = model;
						lightsApplied = false;
						return true;
					}
					resume = result;
					return false;
				};
			const auto consume = [&] {
				const auto ordinary = [&](auto *task) { return append(task, std::false_type{}); };
				if constexpr (std::is_same_v<decltype(queue), Links &>)
					return rts::render::ConsumeCategoryRun(render_task_head,
						idleRigidTasks, idleRigidCount, idleRigidLimit, ordinary);
				else {
#ifdef RTS_HAS_MESH_TASK_PAGE
					if (writer)
						return queue.ConsumeRun([&](auto *task) { return append(task, std::true_type{}); });
#endif
					return queue.Consume(ordinary);
				}
			};
#if defined(RTS_HAS_MESH_PROFILE) && defined(RTS_HAS_MESH_TASK_PAGE)
			const auto measure = schedule.probe && !std::is_same_v<decltype(queue), Links &>;
			const auto begin = measure ? schedule.probe->clock() : 0;
#endif
			const unsigned retired = consume();
#if defined(RTS_HAS_MESH_PROFILE) && defined(RTS_HAS_MESH_TASK_PAGE)
			if constexpr (!std::is_same_v<decltype(queue), Links &>) {
				if (measure) schedule.Run(begin, prt, retired, queue.Head() != nullptr,
					resume.has_value(), resume == LaneResult::World);
			}
#endif
#ifdef RTS_HAS_MESH_TASK_PAGE
			if (run.page) {
				const unsigned direct = run.FinishPage(*rigidRun);
				if (auto *stats = rts::render::MeshTaskPageCounts::Current()) {
					stats->direct += direct;
					if (writer) {
						++stats->writerRuns;
						stats->writerAppended += retired;
						stats->writerDirect += direct;
					}
				}
			}
#endif
			if (auto *stats = rts::render::CategoryStreamCounts::Current()) {
				++stats->runs;
				stats->appended += retired;
				if (resume == LaneResult::World) ++stats->worlds;
				else if (resume == LaneResult::Declined) {
					++stats->declined;
					if (lightsApplied) ++stats->lightsOnly;
				}
			}
			prt = queue.Head();
			if (!prt) {
				rigidRun.reset();
				break;
			}
		}
#endif

		// Only pending work belongs to the queue. Keep this task's mesh
		// reference alive through virtual getters, device service and draw.
		auto *next_prt = queue.Next(prt);
		auto active = queue.Take(prt, last_prt, next_prt);

		/*
		** Dig out the parameters for this render task
		*/
		DX8PolygonRendererClass * renderer = prt->Peek_Polygon_Renderer();
		MeshClass * mesh = prt->Peek_Mesh();
		const auto currentTask = [&] {
#ifdef RTS_HAS_MESH_TASK_PAGE
			if (container->pendingSkins && container->pendingSkins->previous)
				return container->pendingSkins->previous->Accepts(prt, mesh, renderer, this);
#endif
			return true;
		};
		if (!currentTask()) {
#ifdef RTS_HAS_MESH_TASK_PAGE
			skinRun.reset();
#endif
			active.reset();
			if (renderListEpoch != listEpoch) break;
			prt = next_prt;
			continue;
		}
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		// The tasks hold strong mesh references. Warm only embedded storage
		// and do not carry a future task across any callback. Prime the first
		// pair after material setup, then look two tasks ahead on long runs.
		if (!resume && next_prt && renderListEpoch == listEpoch) {
			auto *next = next_prt;
			if (directLeaves) next = queue.Next(next);
			if (next) next->Peek_Mesh()->Prefetch_Native_Lighting();
		}
		// Never carry a pin into a virtual user-data query or a snapshot.
		if (rigidRun && (!mesh->Is_Attached_Plain_Mesh() || WW3D::Is_Snapshot_Activated()))
			rigidRun.reset();
#endif
#ifdef RTS_HAS_MESH_TASK_PAGE
		// Only the page owns a detachable slot. Take it before a draw can
		// service completions, clear the list or prepend another task.
		if (skinSubmit) {
			using Result = rts::render::GameRigidMeshScope::SkinResult;
			const auto trySkin = [&] {
				// If a nested submission throws, release the pin before the
				// detached task's destructor can call back into the owner.
				struct ReleasePin {
					std::optional<rts::render::GameRigidMeshScope> &run;
					bool keep = false;
					~ReleasePin() { if (!keep) run.reset(); }
				} release{skinRun};
				if (rigidRun || resume || skippedSkin || pass || m_gForceMultiply ||
					!container->pendingSkins || container->pendingSkins->closing || container->pendingSkins->previous ||
					WW3D::Is_Snapshot_Activated() || DX8RendererDebugger::Is_Enabled() ||
					!rts::render::MeshLaneHierarchyReady(mesh) || mesh->Num_Refs() <= 1)
					return Result::Bypass;
				auto *model = mesh->Peek_Model();
				const unsigned base = mesh->Get_Base_Vertex_Offset();
				if (!model || !model->Get_Flag(MeshModelClass::SKIN) ||
					model->Get_Flag(MeshModelClass::ALIGNED) || model->Get_Flag(MeshModelClass::ORIENTED) ||
					model->Get_Flag(MeshGeometryClass::SORT) || base == VERTEX_BUFFER_OVERFLOW ||
					static_cast<int>(base) < 0) return Result::Bypass;
				// Probe overrides before the barrier without raising any FP
				// exceptions on values the ordinary path has yet to inspect.
				const auto unit = [](float value) {
					unsigned bits;
					std::memcpy(&bits, &value, sizeof(bits));
					return bits == 0x3f800000U;
				};
				if (!unit(mesh->Get_ObjectScale()) || !unit(mesh->Get_Alpha_Override()) ||
					mesh->MeshClass::Get_User_Data()) return Result::Bypass;

				auto *stats = rts::render::MeshTaskPageCounts::Current();
				if (stats) ++(skinRun ? stats->skinContinued : stats->skinStarts);
				if (!skinRun) skinRun.emplace();
				auto result = skinRun->PrepareSkin(mesh->Get_Lighting_Environment(), lightsApplied);
				if (result == Result::World) {
					// Only now read the polygon. A declined barrier or poll could
					// still replace the model before the ordinary draw.
					if (renderer->Is_Strip()) {
						skinRun.reset();
						renderer->Render(base);
						result = Result::Submitted;
					} else {
						const auto range = renderer->Get_Rigid_Range();
						result = skinRun->SubmitSkin(base, range.startIndex, range.triangles,
							range.minVertex, range.vertices);
					}
				}
				if (stats) {
					if (result == Result::Written) ++stats->skinWritten;
					else if (result == Result::Submitted) ++stats->skinSubmitted;
					else if (result == Result::Flushed) ++stats->skinFlushed;
					else ++stats->skinBypass;
				}
				if (result != Result::Bypass) {
					if (auto *visits = rts::render::MeshVisitCounts::Current()) {
						++visits->skin;
						if (result != Result::Flushed) ++visits->published;
						else if (lightsApplied) ++visits->lightOnly;
					}
				}
				release.keep = result == Result::Written && next_prt;
				return result;
			};
			const auto result = trySkin();
			if (result == Result::Submitted || result == Result::Written) {
				// Submitted may have serviced callbacks. Re-read the live scale
				// and retire only the separately held reference after a clear.
				if (mesh->Get_ObjectScale() != 1.0f) {
					skinRun.reset();
					rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_NORMALIZE_NORMALS, 0);
				}
				queue.Retire(active, true);
				if (renderListEpoch != listEpoch) break;
				prt = next_prt;
				continue;
			}
			skinFlushed = result == Result::Flushed;
		}
#endif
		// The first native lane accepts only ordinary rigid, single-pass opaque
		// material with no mapper or title override. Final eligibility is checked
		// again against the complete resolved draw/state, after existing setup.
		const bool rigidTask = !m_gForceMultiply && pass == 0 && rigidModel(mesh->Peek_Model()) &&
			plainOverrides(mesh) && vmaterial != nullptr &&
			vmaterial->Peek_Mapper(0) == nullptr &&
			vmaterial->Peek_Mapper(1) == nullptr &&
			theShader.Get_Alpha_Test() == ShaderClass::ALPHATEST_DISABLE &&
			theShader.Get_Src_Blend_Func() == ShaderClass::SRCBLEND_ONE &&
			theShader.Get_Dst_Blend_Func() == ShaderClass::DSTBLEND_ZERO &&
			!DX8RendererDebugger::Is_Enabled()
			#ifdef WWDEBUG
			&& !WW3D::Expose_Prelit()
			#endif
			;
		bool failed = false;
		if (!rigidTask || mesh->Get_Base_Vertex_Offset() == VERTEX_BUFFER_OVERFLOW)
		{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
			rigidRun.reset();
#endif
#ifdef RTS_HAS_MESH_TASK_PAGE
			if (!skinFlushed)
#endif
				failed = rts::render::FlushGameRigidDraws() != rts::render::RENDER_RESULT_OK;
		}

		if (failed || mesh->Get_Base_Vertex_Offset() == VERTEX_BUFFER_OVERFLOW)
		{
			// Restore the original slot for a later skin page or an ordered
			// failure drain. A clear invalidated both saved neighbors.
			if (!listCleared) queue.Restore(active, prt, last_prt, next_prt);
			if (failed) {
				Clear_Render_List();
				return false;
			}
			if (renderListEpoch != listEpoch) break;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
			skippedSkin = true;
#endif
			last_prt = prt;
			prt = next_prt;
			continue;
		}
		if (!currentTask()) {
			active.reset();
			if (renderListEpoch != listEpoch) break;
			prt = next_prt;
			continue;
		}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		// A diagnostic callback can change live properties too. Keep the
		// original log calls and property reads throughout a snapshot.
		const bool laneCandidate = (rigidLanes || meshLanes) && rigidTask && !WW3D::Is_Snapshot_Activated();
		// An emptied task has no geometry or lighting state. A concrete
		// skinned leaf may reuse that storage, never the rigid draw path.
		const bool recycleTask = rigidTask || (meshStream && mesh->Is_Attached_Plain_Mesh() &&
			mesh->Peek_Model() && mesh->Peek_Model()->Get_Flag(MeshModelClass::SKIN));
#elif defined(_WIN64)
		const bool recycleTask = rigidTask;
#endif
		SNAPSHOT_SAY(("mesh = %s",mesh->Get_Name()));

		#ifdef WWDEBUG
		// Debug rendering: if it exists, expose prelighting on this mesh by disabling all base textures.
		if (WW3D::Expose_Prelit()) {
			switch (mesh->Peek_Model()->Get_Flag (MeshGeometryClass::PRELIT_MASK)) {

				unsigned i;

				case MeshGeometryClass::PRELIT_VERTEX:

					// Disable texturing on all stages and passes.
					for (i = 0; i < MeshMatDescClass::MAX_TEX_STAGES; i++)
					{
						rts::render::SetGameTexture(i, nullptr);
					}
					break;

				case MeshGeometryClass::PRELIT_LIGHTMAP_MULTI_PASS:

					// Disable texturing on all but the last pass.
					if (pass == mesh->Peek_Model()->Get_Pass_Count() - 1) {
						for (i = 0; i < MeshMatDescClass::MAX_TEX_STAGES; i++)
						{
							rts::render::SetGameTexture(i, Peek_Texture (i));
						}
					} else {
						for (i = 0; i < rts::render::LEGACY_TEXTURE_STAGE_COUNT; i++) {
							rts::render::SetGameTexture(i, nullptr);
						}
					}
					break;

				case MeshGeometryClass::PRELIT_LIGHTMAP_MULTI_TEXTURE:

					// Disable texturing on all but the zeroth stage of each pass.
					rts::render::SetGameTexture(0, Peek_Texture (0));
					for (i = 1; i < MeshMatDescClass::MAX_TEX_STAGES; i++)
					{
						rts::render::SetGameTexture(i, nullptr);
					}
					break;

				default:
					for (i = 0; i < MeshMatDescClass::MAX_TEX_STAGES; i++)
					{
						rts::render::SetGameTexture(i, Peek_Texture (i));
					}
					break;
			}
		}
		#endif

		/*
		** If the user is not installing LightEnvironmentClasses, we leave the lighting render
		** states untouched.  This way they can set a couple global lights that affect the entire scene.
		*/
		auto *lenv = mesh->Get_Lighting_Environment();
#ifdef _WIN64
		std::optional<rts::render::GameRigidMeshScope> rigidMesh;
#endif
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		// An ordinary rigid leaf on a clean root has no transform callback.
		// A successful lane has not called out between the live task checks,
		// lighting, and world publication. Draw can still service completions.
		bool laneDrawn = false;
		bool keepRun = false;
		if (resume) {
			// The prefix is published and this task unlinked. Only now may
			// drawing service completions, clear the queue or prepend work.
			// Declined may already have published lights. Never retry either.
			laneDrawn = *resume == LaneResult::World;
			if (laneDrawn) renderer->Render_Rigid(*rigidRun, mesh->Get_Base_Vertex_Offset(), this);
			else rigidRun.reset();
		} else if (laneCandidate && !renderer->Is_Strip() &&
			static_cast<int>(mesh->Get_Base_Vertex_Offset()) >= 0 &&
			rts::render::MeshLaneHierarchyReady(mesh)) {
			bool identity;
			const Matrix3D &current = mesh->Get_Transform_No_Validity_Check(identity);
			Matrix3D unit;
			if (identity) unit.Make_Identity();
			if (rigidLanes) {
				using Result = rts::render::GameRigidMeshScope::LaneResult;
				if (!rigidRun) rigidRun.emplace();
				const auto range = renderer->Get_Rigid_Range();
				const unsigned int base = mesh->Get_Base_Vertex_Offset();
				const auto result = rigidRun->TryLaneDraw(lenv, identity ? unit : current,
					lightsApplied, renderer, this, base, range.startIndex, range.triangles,
					range.minVertex, range.vertices);
				if (result == Result::World)
					renderer->Render_Rigid(*rigidRun, base, this);
				laneDrawn = result != Result::Declined;
				if (!laneDrawn) rigidRun.reset();
#ifndef RTS_DEBUG
				// Emission, completion service, debug reference accounting and
				// final release can call out. Only a cached, non-final retire
				// on the callback-free append path can share the pin.
				keepRun = result == Result::Appended && queue.HasRoom() &&
					mesh->Num_Refs() > 1 && next_prt;
#endif
			} else if (!rigidMesh.emplace().TryLane(lenv, identity ? unit : current, lightsApplied))
				rigidMesh.reset();
		} else rigidRun.reset();
		if (laneDrawn || rigidMesh) {
			if (rigidMesh) renderer->Render_Rigid(*rigidMesh, mesh->Get_Base_Vertex_Offset(), this);
			if (mesh->Get_ObjectScale() != 1.0f)
			{
				keepRun = false;
				rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_NORMALIZE_NORMALS, 0);
			}
			if (!keepRun) rigidRun.reset();
		} else
#endif
		{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
		// Skin vertices are already in world space. Recheck the live leaf
		// after the non-rigid flush, where completions can replace its model.
		// Only skip Get_Transform when its validation cannot call out.
#ifdef RTS_HAS_MESH_PROFILE
		rts::mesh_profile::Scope worldTiming(rts::mesh_profile::OrdinaryWorld, !rigidTask);
#endif
		bool worldPublished = false;
		if (meshVisit &&
#ifdef RTS_HAS_MESH_TASK_PAGE
			!skinFlushed &&
#endif
			!rigidTask && !m_gForceMultiply && mesh->Peek_Model() &&
			mesh->Peek_Model()->Get_Flag(MeshModelClass::SKIN) &&
			!mesh->Peek_Model()->Get_Flag(MeshModelClass::ALIGNED) &&
			!mesh->Peek_Model()->Get_Flag(MeshModelClass::ORIENTED) &&
			!mesh->Peek_Model()->Get_Flag(MeshGeometryClass::SORT) &&
			mesh->Get_ObjectScale() == 1.0f && !DX8RendererDebugger::Is_Enabled() &&
			!WW3D::Is_Snapshot_Activated() &&
			#ifdef WWDEBUG
			!WW3D::Expose_Prelit() &&
			#endif
			rts::render::MeshLaneHierarchyReady(mesh)) {
			Matrix3D unit;
			unit.Make_Identity();
			// Release this pin before material callbacks or the ordinary draw.
			// A declined world can still have published the light environment.
			worldPublished = rts::render::GameRigidMeshScope().TryLane(lenv, unit, lightsApplied);
			if (auto *stats = rts::render::MeshVisitCounts::Current()) {
				++stats->skin;
				if (worldPublished) ++stats->published;
				else if (lightsApplied) ++stats->lightOnly;
			}
		}
#if !defined(_M_ARM64EC) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
		// A tread's UV override rules out a rigid batch, but its world and
		// lights can still use the ordinary clean-leaf proof. Do not query
		// user data early or carry the pin into mapper or draw callbacks.
		else if (treadWorld && meshVisit && !rigidTask && !lightsApplied &&
#ifdef RTS_HAS_MESH_TASK_PAGE
			!skinFlushed && !container->pendingSkins &&
#endif
			!m_gForceMultiply && pass == 0 && !DX8RendererDebugger::Is_Enabled() &&
			!WW3D::Is_Snapshot_Activated() && rts::render::MeshLaneHierarchyReady(mesh) &&
			mesh->Peek_Model() && rigidModel(mesh->Peek_Model())) {
			// The scalar path reads scale only after publishing lights and
			// world. Probe its bits without raising floating point exceptions.
			const float scale = mesh->Get_ObjectScale();
			unsigned bits;
			std::memcpy(&bits, &scale, sizeof(bits));
			if (bits == 0x3f800000U) {
				bool identity;
				const Matrix3D &current = mesh->Get_Transform_No_Validity_Check(identity);
				Matrix3D unit;
				if (identity) unit.Make_Identity();
				worldPublished = rts::render::GameRigidMeshScope().TryLane(
					lenv, identity ? unit : current, lightsApplied);
#ifdef RTS_HAS_MESH_PROFILE
				if (auto *row = worldTiming.Sampled()) {
					++row->treadAttempts;
					if (worldPublished) ++row->treadPublished;
					else if (lightsApplied) ++row->treadLightsOnly;
				}
#endif
			}
		}
#endif
		if (!worldPublished)
#endif
		{
		if (lenv != nullptr) {
			SNAPSHOT_SAY(("LightEnvironment, lights: %d",lenv->Get_Light_Count()));
			if (!lightsApplied) rts::render::SetGameLightEnvironment(lenv);
		}
		else {
			SNAPSHOT_SAY(("No light environment"));
		}

		/*
		** Support for ALIGNED and ORIENTED camera modes
		*/
		bool identity;
		const Matrix3D* world_transform = &mesh->Get_Transform(identity);
		Matrix3D tmp_world;

		if (mesh->Peek_Model()->Get_Flag(MeshModelClass::ALIGNED)) {
			SNAPSHOT_SAY(("Camera mode ALIGNED"));

			Vector3 mesh_position;
			Vector3 camera_z_vector;

			TheDX8MeshRenderer.Peek_Camera()->Get_Transform().Get_Z_Vector(&camera_z_vector);
			mesh->Get_Transform().Get_Translation(&mesh_position);

			tmp_world.Obj_Look_At(mesh_position,mesh_position + camera_z_vector,0.0f);
			world_transform = &tmp_world;

		} else if (mesh->Peek_Model()->Get_Flag(MeshModelClass::ORIENTED)) {
			SNAPSHOT_SAY(("Camera mode ORIENTED"));

			Vector3 mesh_position;
			Vector3 camera_position;

			TheDX8MeshRenderer.Peek_Camera()->Get_Transform().Get_Translation(&camera_position);
			mesh->Get_Transform().Get_Translation(&mesh_position);

			tmp_world.Obj_Look_At(mesh_position,camera_position,0.0f);
			world_transform = &tmp_world;

		} else if (mesh->Peek_Model()->Get_Flag(MeshModelClass::SKIN)) {
			SNAPSHOT_SAY(("Set world identity (for skin)"));

			tmp_world.Make_Identity();
			world_transform = &tmp_world;
			identity=true;
		}


		if (identity) {
			SNAPSHOT_SAY(("Set_World_Identity"));
			tmp_world.Make_Identity();
			world_transform = &tmp_world;
		}
		else {
			SNAPSHOT_SAY(("Set_World_Transform"));
		}
#ifdef _WIN64
		// Resolve lights and validate the hierarchy before pinning. No task
		// pointer or render object is retained by the scope.
		if (rigidTask && !renderer->Is_Strip())
			rigidMesh.emplace(*world_transform);
		else
#endif
			rts::render::SetGameTransform(rts::render::GAME_TRANSFORM_WORLD, *world_transform);
		}
#ifdef RTS_HAS_MESH_PROFILE
		worldTiming.Finish();
#endif

		if (mesh->Get_ObjectScale() != 1.0f)
			rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_NORMALIZE_NORMALS, 1);

		/*
		** Render mesh using either sorting or immediate pipeline
		*/
		//(gth) this if statement's contents are not tabbed to avoid perforce merge problems...
		if (currentTask() && (!DX8RendererDebugger::Is_Enabled() || !mesh->Is_Disabled_By_Debugger())) {

		if ((!!mesh->Peek_Model()->Get_Flag(MeshGeometryClass::SORT)) && WW3D::Is_Sorting_Enabled()) {
			const auto &sphere = mesh->Get_Bounding_Sphere();
			if (currentTask()) renderer->Render_Sorted(mesh->Get_Base_Vertex_Offset(),sphere);
		} else {
			//non-transparent mesh that will be rendered immediately.  Okay to adjust the shader/material
			//if necessary
			if (mesh->Get_Alpha_Override() != 1.0 || (userData(mesh) && *(int *)userData(mesh) == RenderObjClass::USER_DATA_MATERIAL_OVERRIDE))
			{	//mesh has material override of some kind
#ifdef RTS_HAS_MESH_PROFILE
				rts::mesh_profile::Scope overrideTiming(rts::mesh_profile::MaterialOverride);
#endif
				//adjust the opacity of this model
				float oldOpacity=vmaterial->Get_Opacity();
				Vector3 oldDiffuse;
				Vector2 oldUVOffset;
				unsigned int oldUVOffsetSyncTime;
				vmaterial->Get_Diffuse(&oldDiffuse);
				LinearOffsetTextureMapperClass *oldMapper=(LinearOffsetTextureMapperClass *)vmaterial->Peek_Mapper();
				if ( mesh->Get_User_Data() && *(int *)mesh->Get_User_Data() == RenderObjClass::USER_DATA_MATERIAL_OVERRIDE && oldMapper && oldMapper->Mapper_ID() == TextureMapperClass::MAPPER_ID_LINEAR_OFFSET)
				{	RenderObjClass::Material_Override *matOverride=(RenderObjClass::Material_Override *)mesh->Get_User_Data();
					oldUVOffsetSyncTime = oldMapper->Get_LastUsedSyncTime();
					oldMapper->Set_LastUsedSyncTime(WW3D::Get_Sync_Time());	//make sure zero time passes for the mapper.
					oldMapper->Get_Current_UV_Offset(oldUVOffset);
					oldMapper->Set_Current_UV_Offset(matOverride->customUVOffset);
#ifdef RTS_HAS_MESH_PROFILE
					if (auto *row = overrideTiming.Sampled()) ++row->mappedOverrides;
#endif
				}
				else
					oldMapper=nullptr;

#ifdef RTS_HAS_TREAD_MATERIAL
				bool tread = false;
#endif
				if (mesh->Get_Alpha_Override() != 1.0)
				{
#ifdef RTS_HAS_MESH_PROFILE
					if (auto *row = overrideTiming.Sampled()) ++row->alphaOverrides;
#endif
					if (mesh->Is_Additive())
					{	//additvie blended mesh can't switch to alpha or we will get a black outline.
						//so adjust diffuse color instead.
						vmaterial->Set_Diffuse(mesh->Get_Alpha_Override(),mesh->Get_Alpha_Override(),mesh->Get_Alpha_Override());
						theAlphaShader = theShader;	//keep using additive blending.
					}
					vmaterial->Set_Opacity(mesh->Get_Alpha_Override());
					rts::render::SetGameMaterial(vmaterial);
					rts::render::SetGameShader(theAlphaShader);
					rts::render::ApplyGameRenderStateChanges();
					rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_ALPHA_REFERENCE, static_cast<unsigned int>(static_cast<float>(0x60) * mesh->Get_Alpha_Override()));

					if (currentTask()) {
#ifdef RTS_HAS_MESH_PROFILE
						rts::mesh_profile::Scope drawTiming(rts::mesh_profile::OverrideDraw);
#endif
						renderer->Render(mesh->Get_Base_Vertex_Offset());
					}

					rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_ALPHA_REFERENCE, 0x60);
					vmaterial->Set_Opacity(oldOpacity);	//restore previous value
					vmaterial->Set_Diffuse(oldDiffuse.X,oldDiffuse.Y,oldDiffuse.Z);
					rts::render::SetGameShader(theShader);	//restore previous value
				}
				else
				{
#ifdef RTS_HAS_TREAD_MATERIAL
					// Keep the original user-data reads and UV/sync patch above.
					// A plain attached mesh has no virtual additive callback.
					if (treadMaterial && oldMapper && !m_gForceMultiply && pass == 0 &&
						mesh->Is_Attached_Plain_Mesh() && !mesh->MeshClass::Is_Additive() &&
						mesh->Get_ObjectScale() == 1.0f && mesh->Peek_Model() && rigidModel(mesh->Peek_Model()) &&
						theShader.Get_Alpha_Test() == ShaderClass::ALPHATEST_DISABLE &&
						theShader.Get_Src_Blend_Func() == ShaderClass::SRCBLEND_ONE &&
						theShader.Get_Dst_Blend_Func() == ShaderClass::DSTBLEND_ZERO &&
						!DX8RendererDebugger::Is_Enabled() && !WW3D::Is_Snapshot_Activated())
					{
						if (!treadBase) treadBase.emplace();
						tread = rts::render::SetGameTreadMaterial(vmaterial, *treadBase);
						if (auto *row = overrideTiming.Sampled(); row && tread) ++row->treadBases;
					}
					else
#endif
						rts::render::SetGameMaterial(vmaterial);
					if (currentTask()) {
#ifdef RTS_HAS_MESH_PROFILE
						rts::mesh_profile::Scope drawTiming(rts::mesh_profile::OverrideDraw);
#endif
						renderer->Render(mesh->Get_Base_Vertex_Offset());
					}
				}

				if (oldMapper)	//did we override the uv offset?
				{	oldMapper->Set_LastUsedSyncTime(oldUVOffsetSyncTime);
					oldMapper->Set_Current_UV_Offset(oldUVOffset);
				}
#ifdef RTS_HAS_TREAD_MATERIAL
				if (tread)
				{
					// The draw may have cleared the list. Do not inspect the mesh
					// again. Each publication samples its own live material state.
					const bool reset = rts::render::SetGameTreadMaterial(nullptr, *treadBase);
					const bool restored = rts::render::SetGameTreadMaterial(vmaterial, *treadBase);
					if (auto *row = overrideTiming.Sampled()) {
						row->treadResets += reset;
						row->treadRestores += restored;
					}
				}
				else
#endif
				{
					rts::render::SetGameMaterial(nullptr);	//force a reset of vertex material since we secretly changed opacity
					rts::render::SetGameMaterial(vmaterial);	//restore previous material.
				}
			}
		else
		{
			// Scope only the original ordinary callback, never repeat callbacks
			// or inspect a future task to find a matching geometry.
#ifdef _WIN64
			// Read the draw range after the world command has serviced any
			// pending completions. Leave exceptional offsets on the old path.
			if (rigidMesh && static_cast<int>(mesh->Get_Base_Vertex_Offset()) >= 0)
				renderer->Render_Rigid(*rigidMesh, mesh->Get_Base_Vertex_Offset(), this);
			else
#endif
			{
				rts::render::GameRigidDrawHintScope rigidScope(rigidTask, renderer, this);
				if (currentTask()) renderer->Render(mesh->Get_Base_Vertex_Offset());
			}
		}
		}

		if (mesh->Get_ObjectScale() != 1.0f)
			rts::render::SetGameRenderState(
				rts::render::GAME_RENDER_STATE_NORMALIZE_NORMALS, 0);
        }
		}

#ifdef _WIN64
		rigidMesh.reset(); // Release before task destruction can run callbacks.
		queue.Retire(active, recycleTask);
#else
		active.reset();
#endif
		// A callback can prepend work, clear the tail or reuse the node.
		if (renderListEpoch != listEpoch) break;
		prt = next_prt;
	}
	WWASSERT(renderListEpoch != listEpoch || last_prt || !queue.Head());
	return true;
	};
	if (render_task_head && !renderQueue(links)) return;
#ifdef RTS_HAS_MESH_TASK_PAGE
	if (renderListEpoch == listEpoch && taskPage.Any()) {
		// Rejoin any skipped skin prefix before a final service callback
		// or exceptional exit. A nested clear has already merged and drained.
		struct MergePage {
			decltype(DX8TextureCategoryClass::taskPage) &Page;
			~MergePage() { Page.Merge(); }
		} merge{taskPage};
		if (!renderQueue(taskPage)) return;
	}
#endif

	if (rts::render::FlushGameRigidDraws() != rts::render::RENDER_RESULT_OK)
	{
		Clear_Render_List();
		return;
	}
#if defined(RTS_HAS_MESH_PROFILE) && defined(RTS_HAS_MESH_TASK_PAGE)
	if (schedule.probe) schedule.finished = renderListEpoch == listEpoch && !listCleared;
#endif
}

void DX8TextureCategoryClass::Clear_Render_List()
{
	if (clearingList) return; // The outer drain already owns all remaining nodes.
	clearingList = true;
	struct EndClear { bool &busy; ~EndClear() { busy = false; } } end{clearingList};
	listCleared = true;
	++renderListEpoch;
#ifdef RTS_HAS_MESH_TASK_PAGE
	taskPage.Merge();
#endif
	while (Anything_To_Render())
	{
#ifdef RTS_HAS_MESH_TASK_PAGE
		if (!render_task_head) {
			taskPage.ClearOne();
			continue;
		}
#endif
		PolyRenderTaskClass* task = render_task_head;
		render_task_head = task->Get_Next_Visible();
		delete task;
	}
}


DX8MeshRendererClass::DX8MeshRendererClass()
	:
	camera(nullptr),
	enable_lighting(true),
	texture_category_container_list_skin(nullptr),
	visible_decal_meshes(nullptr)
{
}

DX8MeshRendererClass::~DX8MeshRendererClass()
{
	Shutdown();
}

void DX8MeshRendererClass::Init()
{
	// DMS - Only allocate one if we have not already (leak fix)
	if(!texture_category_container_list_skin)
		texture_category_container_list_skin = W3DNEW FVFCategoryList;
}

void DX8MeshRendererClass::Shutdown()
{
	camera = nullptr;
	visible_decal_meshes = nullptr;
	Invalidate(true);
	Clear_Pending_Delete_Lists();
	_TempVertexBuffer.Clear();	//free memory
	_TempNormalBuffer.Clear();
}

// ----------------------------------------------------------------------------

void DX8MeshRendererClass::Clear_Pending_Delete_Lists()
{
	while (DX8TextureCategoryClass* category=texture_category_delete_list.Remove_Head()) {
		delete category;
	}
	while (DX8FVFCategoryContainer* container=fvf_category_container_delete_list.Remove_Head()) {
		delete container;
	}
}

// ----------------------------------------------------------------------------

static void Add_Rigid_Mesh_To_Container(FVFCategoryList* container_list,unsigned fvf,MeshModelClass* mmc)
{
	WWASSERT(container_list);
	DX8FVFCategoryContainer * container = nullptr;
	bool sorting=((!!mmc->Get_Flag(MeshModelClass::SORT)) && WW3D::Is_Sorting_Enabled() && (mmc->Get_Sort_Level() == SORT_LEVEL_NONE));

	FVFCategoryListIterator it(container_list);
	while (!it.Is_Done()) {
		container = it.Peek_Obj();
		if (sorting==container->Is_Sorting() && container->Check_If_Mesh_Fits(mmc)) {
			container->Add_Mesh(mmc);
			return;
		}
		it.Next();
	}

	container=W3DNEW DX8RigidFVFCategoryContainer(fvf,sorting);
	container_list->Add_Tail(container);
	container->Add_Mesh(mmc);
}

// ----------------------------------------------------------------------------

void DX8MeshRendererClass::Unregister_Mesh_Type(MeshModelClass* mmc)
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	mmc->PolygonTemplate.Invalidate();
#endif
	while (DX8PolygonRendererClass* n=mmc->PolygonRendererList.Remove_Head()) {
		delete n;
	}
	_RegisteredMeshList.Remove(mmc);

	// Also remove the gap filler!
	if (mmc->GapFiller) {
		GapFillerClass* gf=mmc->GapFiller;
		mmc->GapFiller=nullptr;
		delete gf;
	}

}


void DX8MeshRendererClass::Register_Mesh_Type(MeshModelClass* mmc)
{
	unsigned int required_indices = 0;
	if (!Compute_Static_Mesh_Index_Count(mmc, &required_indices))
	{
		WWDEBUG_SAY(("Register_Mesh_Type rejected a mesh with an unrepresentable static index count"));
		return;
	}
	WWMEMLOG(MEM_GEOMETRY);
#ifdef ENABLE_CATEGORY_LOG
	WWDEBUG_SAY(("Registering mesh: %s (%d polys, %d verts + %d gap polygons)",mmc->Get_Name(),mmc->Get_Polygon_Count(),mmc->Get_Vertex_Count(),mmc->Get_Gap_Filler_Polygon_Count()));
#endif
	bool skin=(mmc->Get_Flag(MeshModelClass::SKIN) && mmc->VertexBoneLink);
	bool sorting=((!!mmc->Get_Flag(MeshModelClass::SORT)) && WW3D::Is_Sorting_Enabled() && (mmc->Get_Sort_Level() == SORT_LEVEL_NONE));

	if (skin) {

		/*
		** This mesh is a skin.  Add it to a DX8SkinFVFCategoryContainer.
		*/
		WWASSERT(texture_category_container_list_skin);

		FVFCategoryListIterator it(texture_category_container_list_skin);
		while (!it.Is_Done()) {
			DX8FVFCategoryContainer * container = it.Peek_Obj();
			if (sorting==container->Is_Sorting() && container->Check_If_Mesh_Fits(mmc)) {
				container->Add_Mesh(mmc);
				return;
			}
			it.Next();
		}

		DX8FVFCategoryContainer * new_container=W3DNEW DX8SkinFVFCategoryContainer(sorting);
		texture_category_container_list_skin->Add_Tail(new_container);
		new_container->Add_Mesh(mmc);

	} else {

		/*
		** We should never try to add the same mesh model to the system twice.
		*/
		WWASSERT_PRINT(_RegisteredMeshList.Contains(mmc) == false,("Mesh name: %s",mmc->Get_Name()));

		/*
		** If the previous step didn't add the mesh, then we have to actually process this mesh
		*/
		if (!_RegisteredMeshList.Contains(mmc)) {

			unsigned fvf=DX8FVFCategoryContainer::Define_FVF(mmc,enable_lighting);

			/*
			** Search for an existing FVF Category Container that matches this mesh
			*/
			int i=0;
			for (;i<texture_category_container_lists_rigid.Count();++i) {
				FVFCategoryList * list=texture_category_container_lists_rigid[i];
				WWASSERT(list);
				DX8FVFCategoryContainer * container=list->Peek_Head();
				if (container && container->Get_FVF()!=fvf) continue;

				Add_Rigid_Mesh_To_Container(list,fvf,mmc);
				break;
			}

			if (i==texture_category_container_lists_rigid.Count()) {

				/*
				** We couldn't find an existing FVF category container so we have to add one.  Future
				** meshes that use this FVF will also be able to use this container.
				*/
				FVFCategoryList * new_fvf_category = W3DNEW FVFCategoryList();
				texture_category_container_lists_rigid.Add(new_fvf_category);
				Add_Rigid_Mesh_To_Container(new_fvf_category,fvf,mmc);
			}

			/*
			** Done processing the mesh, add its polygon renderers to the global registered mesh list
			*/
			if (mmc->PolygonRendererList.Is_Empty() == false) {
				_RegisteredMeshList.Add_Tail(mmc);
			}
			else {
				WWDEBUG_SAY(("Error: Register_Mesh_Type failed! file: %s line: %d",__FILE__,__LINE__));
			}
		}
	}
}

static unsigned statistics_requested=0;

void DX8MeshRendererClass::Request_Log_Statistics()
{
	statistics_requested=WW3D::Get_Frame_Count();
}


// ---------------------------------------------------------------------------
//
// Render all meshes that are added to visible lists
//
// ---------------------------------------------------------------------------

static void Render_FVF_Category_Container_List(FVFCategoryList& list)
{
	FVFCategoryListIterator it(&list);
	while (!it.Is_Done()) {
		it.Peek_Obj()->Render();
		it.Next();
	}
}

static void Render_FVF_Category_Container_List_Delayed_Passes(FVFCategoryList& list)
{
	FVFCategoryListIterator it(&list);
	while (!it.Is_Done()) {
		it.Peek_Obj()->Render_Delayed_Procedural_Material_Passes();
		it.Next();
	}
}

void DX8MeshRendererClass::Flush()
{
	int i;

	WWPROFILE("DX8MeshRenderer::Flush");
	if (!camera) return;
#ifdef RTS_HAS_MESH_PROFILE
	rts::mesh_profile::Flush meshTiming;
#endif
	Log_Statistics_String(true);
#if defined(RTS_SKIN_AHEAD_IMPL)
	// The rigid pass remains on the owner. A late skin job keeps its
	// private page until retirement and never holds up this flush.
	rts::render::NativeSkinAhead::Flush skinAhead(rts::render::NativeSkinAhead::Current());
#endif

	/*
	** Render the FVF categories.  Note that it is critical that skins be
	** rendered *after* the rigid meshes.  This is caused by the fact that an object may
	** have its base passes disabled and a translucent procedural material pass rendered
	** instead.  In this case, technically we have to delay rendering of the material pass but
	** for skins we just render these passes as we go because we can assume that the
	** bulk of the meshes have already been drawn (there would be extra overhead involved
	** in solving this for skins)
	*/
	{
#ifdef RTS_HAS_MESH_PROFILE
		rts::mesh_profile::Scope rigidTiming(rts::mesh_profile::Rigid);
#endif
		rts::frame_timing::Scope rigidFVFRenderTiming(rts::frame_timing::RendererRigidFVFRender);
		for (i=0;i<texture_category_container_lists_rigid.Count();++i) {
			Render_FVF_Category_Container_List(*texture_category_container_lists_rigid[i]);
		}
	}

	{
#ifdef RTS_HAS_MESH_PROFILE
		rts::mesh_profile::Scope skinTiming(rts::mesh_profile::Skin);
#endif
		Render_FVF_Category_Container_List(*texture_category_container_list_skin);
	}

	{
		rts::frame_timing::Scope decalRenderTiming(rts::frame_timing::RendererDecalRender);
		Render_Decal_Meshes();
	}

	/*
	** Render the translucent procedural material passes that were applied to meshes that
	** had their base passes disabled.
	*/
	{
		rts::frame_timing::Scope delayedPassRenderTiming(rts::frame_timing::RendererDelayedPassRender);
		for (i=0;i<texture_category_container_lists_rigid.Count();++i) {
			Render_FVF_Category_Container_List_Delayed_Passes(*texture_category_container_lists_rigid[i]);
		}
	}

	rts::render::SetGameVertexBuffer(static_cast<const VertexBufferClass *>(nullptr));
	rts::render::SetGameIndexBuffer(static_cast<const IndexBufferClass *>(nullptr), 0);
}


void DX8MeshRendererClass::Add_To_Render_List(DecalMeshClass * decalmesh)
{
	WWASSERT(decalmesh != nullptr);
	decalmesh->Set_Next_Visible(visible_decal_meshes);
	visible_decal_meshes = decalmesh;
}

void DX8MeshRendererClass::Render_Decal_Meshes()
{
	DecalMeshClass * decal_mesh = visible_decal_meshes;
	if (!decal_mesh) return;

	rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_Z_BIAS, 8);

	while (decal_mesh != nullptr) {
		decal_mesh->Render();
		decal_mesh = decal_mesh->Peek_Next_Visible();
	}
	visible_decal_meshes = nullptr;

	rts::render::SetGameRenderState(rts::render::GAME_RENDER_STATE_Z_BIAS, 0);
}

// ----------------------------------------------------------------------------

static void Log_Container_List(FVFCategoryList& container_list,bool only_visible)
{
	FVFCategoryListIterator it(&container_list);
	while (!it.Is_Done()) {
		it.Peek_Obj()->Log(only_visible);
		it.Next();
	}
}

void DX8MeshRendererClass::Log_Statistics_String(bool only_visible)
{
	if (statistics_requested!=WW3D::Get_Frame_Count()) return;

	for (int i=0;i<texture_category_container_lists_rigid.Count();++i) {
		Log_Container_List(*texture_category_container_lists_rigid[i],only_visible);
	}
	Log_Container_List(*texture_category_container_list_skin,only_visible);

}

static void Invalidate_FVF_Category_Container_List(FVFCategoryList& list)
{
	while (DX8FVFCategoryContainer* fvf_category=list.Remove_Head()) {
		delete fvf_category;
	}
}

void DX8MeshRendererClass::Invalidate( bool shutdown)
{
	WWMEMLOG(MEM_RENDERER);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	skinReuse.Clear();
#endif
	_RegisteredMeshList.Reset_List();

	for (int i=0;i<texture_category_container_lists_rigid.Count();++i) {
		Invalidate_FVF_Category_Container_List(*texture_category_container_lists_rigid[i]);
		delete texture_category_container_lists_rigid[i];
	}
	if (texture_category_container_list_skin) {
		Invalidate_FVF_Category_Container_List(*texture_category_container_list_skin);
		delete texture_category_container_list_skin;
		texture_category_container_list_skin=nullptr;
	}

	if (!shutdown)
		texture_category_container_list_skin = W3DNEW FVFCategoryList;

	texture_category_container_lists_rigid.Delete_All();
}
