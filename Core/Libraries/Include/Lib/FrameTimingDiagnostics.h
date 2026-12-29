#pragma once

// Shared opt-in owner-thread diagnostics. Set RTS_FRAME_TIMING_DIR to an existing
// directory; no output or clock queries occur when the variable is absent.
// Render-owner sidecars require their own explicit RTS_RENDER_OWNER_TIMING_DIR
// opt-in. Keep it separate from strict one-CSV game/scaling receipt directories.
namespace rts { namespace frame_timing {

enum Phase
{
	FrameTotal, Radar, Audio, Client, Messages, Network, Logic, ClientStep, Wait,
	SimulationSnapshot, SimulationSerial, SimulationParallel, SimulationWait,
	SimulationReduce, SimulationShadowCompare, SimulationCommit,
	CollisionAdmission, CollisionLiveValidation, CollisionExistingFilter,
	CollisionCommitPrepare,
	RecorderUpdate, RecorderEncode, RecorderFlush,
	AudioVoiceCreate, AudioVoiceDestroy, AudioDecodeOpen, AudioDecodeRead,
	RendererPresent, RendererTextureCollect, RendererTexturePrune,
	WaterTrackTextureBind, WaterTrackModuleRender,
	RendererConstantPack, RendererConstantUpload, RendererBufferUpload,
	RendererDrawValidation, RendererDrawSubmit, RendererBufferShadow,
	RendererSceneLights, RendererProjectedShadows, RendererVolumeShadows,
	RendererSorting, RendererParticles, RendererSkinRender,
	RendererCommandEnqueue, RendererVolumePrepare, RendererVolumeSubmit,
	RendererProjectedTerrain, RendererProjectedDecal, RendererProjectedFlush,
	RendererParticlePrepare, RendererParticleSubmit,
	RendererProjectedSceneMeshDrain,
	RendererTextureOwnerDrain,
	RendererTextureCopyPublication,
	AudioAssetResolve, AudioVirtualRead, AudioFfmpegProbe, AudioStreamOpen,
	AudioSampleLookup, AudioSampleHit, AudioSampleMiss, AudioSampleFill,
	AudioSampleFallback,
	RendererVolumeParticle, RendererVolumeParticleTransform,
	RendererVolumeParticleUpdateArrays, RendererVolumeParticlePackSubmit,
	RendererVolumeStaticDraw, RendererVolumeDynamicDraw,
	RendererVolumeDynamicUpload, RendererVolumeDynamicCommands,
	ClientDrawableSweep, RendererWW3DSync, RendererW3DViewUpdate,
	RendererShroudSourceSync,
	RendererSceneCustomizedRender, RendererSceneFlush,
	RendererScenePrimaryOpaqueMeshFlush, RendererSceneOccludedFlush,
	RendererSceneStaticSortLists, RendererSceneTranslucentObjects,
	RendererRigidFVFRender, RendererDecalRender, RendererDelayedPassRender,
	RendererSkinDeformation, RendererSkinPacking, RendererSkinCommit,
	RendererSkinDrawCategories, RendererResourceLookupScan, RendererReadinessCheckSampled64,
	RendererNativeSubmitCommandSampled64, RendererNativeExecuteCommandSampled64,
	RendererNativeServiceThreadedCompletionsSampled64,
	RendererNativeCommandBodySampled64,
	RendererSortingNodeOrder, RendererSortingDescriptorScratch,
	RendererSortingKernel, RendererSortingOutputExpansion,
	RendererSortingTriangleSort, RendererSortingGeometryPack, RendererSortingSink,
	LogicOwnerIntake, LogicMutableIsland, LogicSpatial, LogicOwnerTail,
	LogicVerificationPublication,
	PhaseCount
};

} }

#if defined(_WIN64)
#include <windows.h>
#include <atomic>
#include <io.h>
#include <share.h>
#include <stdio.h>
#include <string.h>
#include <string>

namespace rts { namespace frame_timing {

struct FinalizedCapture
{
	FinalizedCapture() : nativeHandle(INVALID_HANDLE_VALUE), closed(false), writeSucceeded(false), truncated(false),
		complete(false), sessionCount(0), frameSamples(0), firstFrame(0), lastFrame(0) {}
	std::string path;
	HANDLE nativeHandle;
	bool closed, writeSucceeded, truncated, complete;
	unsigned int sessionCount;
	unsigned __int64 frameSamples;
	unsigned int firstFrame, lastFrame;
};

class Capture
{
public:
	enum Stream { GameStream, RenderOwnerStream };
	Capture(Stream stream = GameStream) : m_file(NULL), m_finalizedHandle(INVALID_HANDLE_VALUE), m_owner(0), m_frequency(0), m_active(false),
		m_frameStart(0), m_bucketStart(0), m_rows(0), m_session(0),
		m_frameBegin(0), m_frameEnd(0), m_logicFrames(0), m_mode("interactive"),
		m_writeSucceeded(true), m_truncated(false), m_incomplete(false),
		m_finalized(false), m_frameSamples(0), m_firstFrame(0), m_lastFrame(0),
		m_stream(stream), m_sequenceBegin(0), m_sequenceEnd(0), m_executionPackets(0)
	{
		memset(m_stats, 0, sizeof(m_stats));
		char directory[MAX_PATH];
		const DWORD length = GetEnvironmentVariableA(m_stream == RenderOwnerStream ?
			"RTS_RENDER_OWNER_TIMING_DIR" : "RTS_FRAME_TIMING_DIR", directory, sizeof(directory));
		if (length == 0 || length >= sizeof(directory))
			return;
		const DWORD attributes = GetFileAttributesA(directory);
		LARGE_INTEGER frequency;
		if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY) ||
			!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
			return;
		char path[MAX_PATH + 80];
		if (m_stream == RenderOwnerStream)
			_snprintf(path, sizeof(path), "%s\\render-owner-timing-%lu-%lu-%lu.csv", directory,
				GetCurrentProcessId(), GetCurrentThreadId(), GetTickCount());
		else
			_snprintf(path, sizeof(path), "%s\\frame-timing-%lu-%lu.csv", directory,
				GetCurrentProcessId(), GetTickCount());
		path[sizeof(path) - 1] = '\0';
		// Exclusive creation never replaces a previous capture.
		m_file = _fsopen(path, "w+x", _SH_DENYWR);
		if (!m_file)
			return;
		m_path = path;
		m_frequency = frequency.QuadPart;
		setvbuf(m_file, NULL, _IOFBF, 16384);
		fprintf(m_file, m_stream == RenderOwnerStream ?
			"session,mode,sequence_begin,sequence_end,executed_packets,wall_ms,phase,samples,total_ms,avg_ms,p95_upper_ms,p99_upper_ms,max_ms,over_33ms,over_100ms\n" :
			"session,mode,frame_begin,frame_end,logic_frames,wall_ms,phase,samples,total_ms,avg_ms,p95_upper_ms,p99_upper_ms,max_ms,over_33ms,over_100ms\n");
	}

	~Capture()
	{
		closeCapture();
		if (m_finalizedHandle != INVALID_HANDLE_VALUE)
			CloseHandle(m_finalizedHandle);
	}

	static Capture& instance()
	{
		static Capture capture;
		static const bool published = publishInstance(&capture);
		(void)published;
		return capture;
	}

	static bool isInstanceActive()
	{
		Capture *capture = instanceSlot().load(std::memory_order_acquire);
		return capture != NULL && capture->isActive();
	}

	void beginSession(const char* mode)
	{
		const DWORD current = GetCurrentThreadId();
		DWORD owner = m_owner.load(std::memory_order_acquire);
		bool claimed = false;
		if (owner != 0 && owner != current)
			return;
		if (owner == 0)
		{
			if (!m_owner.compare_exchange_strong(owner, current,
				std::memory_order_acq_rel, std::memory_order_acquire))
			{
				if (owner != current)
					return;
			}
			else
				claimed = true;
		}
		if (!m_file)
		{
			if (claimed)
				m_owner.store(0, std::memory_order_release);
			return;
		}
		flush();
		if (!m_file)
			return;
		sessionEverStarted().store(true, std::memory_order_release);
		++m_session;
		m_mode = m_stream == RenderOwnerStream ? "render_owner" :
			(mode != NULL && mode[0] == 'h' ? "headless" : "interactive");
	}

	void endSession()
	{
		if (m_owner.load(std::memory_order_acquire) != GetCurrentThreadId() || !m_file)
			return;
		if (m_active)
			m_incomplete = true;
		m_active = false;
		flush();
	}

	// Receipt publication uses this exact producer-owned path only after a
	// successful close. Ordinary sessions may still share a capture until then.
	FinalizedCapture finalize(bool retainNativeHandle = false)
	{
		if (m_owner.load(std::memory_order_acquire) != GetCurrentThreadId())
			return FinalizedCapture();
		closeCapture(retainNativeHandle);
		FinalizedCapture result;
		result.path = m_path;
		result.nativeHandle = m_finalizedHandle;
		m_finalizedHandle = INVALID_HANDLE_VALUE;
		result.closed = m_finalized && !m_path.empty() && m_writeSucceeded;
		result.writeSucceeded = m_writeSucceeded && !m_path.empty();
		result.truncated = m_truncated;
		result.complete = result.closed && !m_truncated && !m_incomplete &&
			m_frameSamples != 0;
		result.sessionCount = m_session;
		result.frameSamples = m_frameSamples;
		result.firstFrame = m_firstFrame;
		result.lastFrame = m_lastFrame;
		return result;
	}

	void beginFrame(unsigned int frame)
	{
		const DWORD owner = m_owner.load(std::memory_order_acquire);
		if (owner == 0 || owner != GetCurrentThreadId() || !m_file)
			return;
		if (m_active)
			m_incomplete = true;
		m_frameStart = clock();
		if (m_frameStart <= 0)
		{
			m_incomplete = true;
			return;
		}
		if (m_frameSamples == 0)
			m_firstFrame = frame;
		if (frame > m_lastFrame)
			m_lastFrame = frame;
		if (!m_bucketStart)
		{
			m_bucketStart = m_frameStart;
			m_frameBegin = frame;
		}
		m_frameEnd = frame;
		m_active = true;
	}

	void endFrame(unsigned int frame)
	{
		if (!isActive())
			return;
		const __int64 end = clock();
		if (end < m_frameStart)
			m_incomplete = true;
		add(FrameTotal, end - m_frameStart);
		++m_frameSamples;
		if (m_stream == RenderOwnerStream)
			++m_executionPackets;
		if (frame > m_lastFrame)
			m_lastFrame = frame;
		if (frame >= m_frameEnd)
		{
			m_logicFrames += frame - m_frameEnd;
			m_frameEnd = frame;
		}
		m_active = false;
		// Headless buckets are simulation-time based for early/late comparison.
		if ((m_mode[0] == 'h' && m_logicFrames >= 900) ||
			end - m_bucketStart >= m_frequency * 5)
			flush();
	}

	// Each immutable packet segment is measured independently. A producer frame
	// may have several segments with the same sequence; queue gaps are excluded.
	void beginExecutionPacket(unsigned __int64 sequence)
	{
		if (m_stream != RenderOwnerStream || sequence == 0)
			return;
		beginFrame(0);
		if (!isActive())
			return;
		if (m_executionPackets == 0)
			m_sequenceBegin = sequence;
		m_sequenceEnd = sequence;
	}

	void endExecutionPacket()
	{
		if (m_stream == RenderOwnerStream)
			endFrame(0);
	}

	bool isEnabled() const
	{
		const DWORD owner = m_owner.load(std::memory_order_acquire);
		return owner != 0 && owner == GetCurrentThreadId() && m_file != NULL;
	}

	bool isActive() const
	{
		const DWORD owner = m_owner.load(std::memory_order_acquire);
		if (owner == 0 || owner != GetCurrentThreadId())
			return false;
		return m_file != NULL && m_active;
	}

	static __int64 clock()
	{
		LARGE_INTEGER time;
		return QueryPerformanceCounter(&time) ? time.QuadPart : 0;
	}

	void add(Phase phase, __int64 ticks)
	{
		if (!isActive() || ticks < 0 || phase < 0 || phase >= PhaseCount)
			return;
		Stats& stats = m_stats[phase];
		const double milliseconds = static_cast<double>(ticks) * 1000.0 / m_frequency;
		++stats.count;
		stats.total += milliseconds;
		if (milliseconds > stats.maximum)
			stats.maximum = milliseconds;
		if (milliseconds > 1000.0 / 30.0)
			++stats.over33;
		if (milliseconds > 100.0)
			++stats.over100;
		unsigned int bucket = 0;
		while (bucket + 1 < BucketCount && milliseconds > bucketUpper(bucket))
			++bucket;
		++stats.histogram[bucket];
	}

private:
	friend class Scope;
	friend class SampledScope;
	// A frame requires a successful session on either stream. Once one starts,
	// always consult the live TLS binding and owner, even after it ends.
	static std::atomic<bool>& sessionEverStarted()
	{
		static std::atomic<bool> started(false);
		return started;
	}

	static std::atomic<Capture*>& instanceSlot()
	{
		static std::atomic<Capture*> capture(NULL);
		return capture;
	}

	static bool publishInstance(Capture *capture)
	{
		instanceSlot().store(capture, std::memory_order_release);
		return true;
	}

	void closeCapture(bool retainNativeHandle = false)
	{
		if (m_finalized)
			return;
		if (m_active)
			m_incomplete = true;
		m_active = false;
		flush();
		if (m_file)
		{
			if (fflush(m_file) != 0 || _commit(_fileno(m_file)) != 0)
				m_writeSucceeded = false;
			const intptr_t native = _get_osfhandle(_fileno(m_file));
			HANDLE transitional = INVALID_HANDLE_VALUE;
			if (retainNativeHandle && native != -1)
				transitional = ReOpenFile(reinterpret_cast<HANDLE>(native), GENERIC_READ,
					FILE_SHARE_READ | FILE_SHARE_WRITE,
					FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN);
			if (retainNativeHandle &&
				(transitional == INVALID_HANDLE_VALUE ||
					!SetHandleInformation(transitional, HANDLE_FLAG_INHERIT, 0)))
			{
				if (transitional != INVALID_HANDLE_VALUE) CloseHandle(transitional);
				transitional = INVALID_HANDLE_VALUE;
				m_writeSucceeded = false;
			}
			if (fclose(m_file) != 0)
				m_writeSucceeded = false;
			m_file = NULL;
			if (retainNativeHandle && transitional != INVALID_HANDLE_VALUE &&
				m_writeSucceeded)
			{
				m_finalizedHandle = ReOpenFile(transitional, GENERIC_READ,
					FILE_SHARE_READ,
					FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN);
				if (m_finalizedHandle == INVALID_HANDLE_VALUE ||
					!SetHandleInformation(m_finalizedHandle, HANDLE_FLAG_INHERIT, 0))
				{
					if (m_finalizedHandle != INVALID_HANDLE_VALUE) CloseHandle(m_finalizedHandle);
					m_finalizedHandle = INVALID_HANDLE_VALUE;
					m_writeSucceeded = false;
				}
			}
			if (transitional != INVALID_HANDLE_VALUE && !CloseHandle(transitional))
				m_writeSucceeded = false;
		}
		m_finalized = true;
	}

	enum { BucketCount = 17, MaxRows = 16384 };
	struct Stats
	{
		unsigned int count, over33, over100;
		double total, maximum;
		unsigned int histogram[BucketCount];
	};

	static double bucketUpper(unsigned int bucket)
	{
		static const double limits[BucketCount] =
			{0.1, 0.25, 0.5, 1, 2, 4, 8, 12, 16.667, 25, 33.334, 50, 100, 200, 500, 1000, 1.0e30};
		return limits[bucket];
	}

	static double percentileUpper(const Stats& stats, unsigned int percent)
	{
		const unsigned int rank = static_cast<unsigned int>(
			(static_cast<unsigned __int64>(stats.count) * percent + 99) / 100);
		unsigned int cumulative = 0;
		for (unsigned int i = 0; i < BucketCount; ++i)
		{
			cumulative += stats.histogram[i];
			if (cumulative >= rank)
				return bucketUpper(i) < stats.maximum ? bucketUpper(i) : stats.maximum;
		}
		return stats.maximum;
	}

	void flush()
	{
		if (!m_file || !m_bucketStart)
			return;
		static const char* names[PhaseCount] =
		{
			"frame", "radar", "audio", "client", "messages", "network", "logic", "client_step", "wait",
			"simulation_snapshot", "simulation_serial", "simulation_parallel", "simulation_wait",
			"simulation_reduce", "simulation_shadow_compare", "simulation_commit",
			"collision_admission", "collision_live_validation", "collision_existing_filter",
			"collision_commit_prepare",
			"recorder_update", "recorder_encode", "recorder_flush",
			"audio_voice_create", "audio_voice_destroy", "audio_decode_open", "audio_decode_read",
			"renderer_present", "renderer_texture_collect", "renderer_texture_prune",
			"water_track_texture_bind", "water_track_module_render",
			"renderer_constant_pack", "renderer_constant_upload", "renderer_buffer_upload",
			"renderer_draw_validation", "renderer_draw_submit", "renderer_buffer_shadow",
			"renderer_scene_lights", "renderer_projected_shadows", "renderer_volume_shadows",
			"renderer_sorting", "renderer_particles", "renderer_skin_render",
			"renderer_command_enqueue", "renderer_volume_prepare", "renderer_volume_submit",
			"renderer_projected_terrain", "renderer_projected_decal", "renderer_projected_flush",
			"renderer_particle_prepare", "renderer_particle_submit",
			"renderer_projected_scene_mesh_drain", "renderer_texture_owner_drain",
			"renderer_texture_copy_publication",
			"audio_asset_resolve", "audio_virtual_read", "audio_ffmpeg_probe", "audio_stream_open",
			"audio_sample_lookup", "audio_sample_hit", "audio_sample_miss", "audio_sample_fill",
			"audio_sample_uncached_fallback",
			"renderer_volume_particle", "renderer_volume_particle_transform",
			"renderer_volume_particle_update_arrays", "renderer_volume_particle_pack_submit",
			"renderer_volume_static_draw", "renderer_volume_dynamic_draw",
			"renderer_volume_dynamic_upload", "renderer_volume_dynamic_commands",
			"client_drawable_sweep", "renderer_ww3d_sync", "renderer_w3d_view_update",
			"renderer_shroud_source_sync", "renderer_scene_customized_render",
			"renderer_scene_flush",
			"renderer_scene_primary_opaque_mesh_flush", "renderer_scene_occluded_flush",
			"renderer_scene_static_sort_lists", "renderer_scene_translucent_objects",
			"renderer_rigid_fvf_render", "renderer_decal_render", "renderer_delayed_pass_render",
			"renderer_skin_deformation", "renderer_skin_packing", "renderer_skin_commit",
			"renderer_skin_draw_categories", "renderer_resource_lookup_scan", "renderer_readiness_check_sampled64",
			"renderer_native_submit_command_sampled64", "renderer_native_execute_command_sampled64",
			"renderer_native_service_threaded_completions_sampled64",
			"renderer_native_command_body_sampled64",
			"renderer_sorting_node_order", "renderer_sorting_descriptor_scratch",
			"renderer_sorting_kernel", "renderer_sorting_output_expansion",
			"renderer_sorting_triangle_sort", "renderer_sorting_geometry_pack", "renderer_sorting_sink",
			"logic_owner_intake", "logic_mutable_island", "logic_spatial", "logic_owner_tail",
			"logic_verification_publication"
		};
		static_assert(sizeof(names) / sizeof(names[0]) == PhaseCount,
			"Every diagnostic phase must retain its CSV name");
		const double wall = static_cast<double>(clock() - m_bucketStart) * 1000.0 / m_frequency;
		for (unsigned int i = 0; i < PhaseCount && m_rows < MaxRows; ++i)
		{
			const Stats& stats = m_stats[i];
			if (!stats.count)
				continue;
			if (m_stream == RenderOwnerStream)
				fprintf(m_file, "%u,%s,%llu,%llu,%llu,%.3f,%s,%u,%.3f,%.4f,%.4f,%.4f,%.4f,%u,%u\n",
					m_session, m_mode, m_sequenceBegin, m_sequenceEnd, m_executionPackets, wall,
					i == FrameTotal ? "execution_packet" : names[i], stats.count,
					stats.total, stats.total / stats.count, percentileUpper(stats, 95), percentileUpper(stats, 99),
					stats.maximum, stats.over33, stats.over100);
			else
				fprintf(m_file, "%u,%s,%u,%u,%u,%.3f,%s,%u,%.3f,%.4f,%.4f,%.4f,%.4f,%u,%u\n",
					m_session, m_mode, m_frameBegin, m_frameEnd, m_logicFrames, wall, names[i], stats.count,
					stats.total, stats.total / stats.count, percentileUpper(stats, 95), percentileUpper(stats, 99),
					stats.maximum, stats.over33, stats.over100);
			++m_rows;
		}
		const bool failed = ferror(m_file) != 0 || fflush(m_file) != 0;
		memset(m_stats, 0, sizeof(m_stats));
		m_bucketStart = 0;
		m_logicFrames = 0;
		m_executionPackets = 0;
		if (failed || m_rows >= MaxRows)
		{
			m_writeSucceeded = m_writeSucceeded && !failed;
			m_truncated = m_rows >= MaxRows;
			if (fclose(m_file) != 0)
				m_writeSucceeded = false;
			m_file = NULL;
			m_active = false;
		}
	}

	FILE* m_file;
	HANDLE m_finalizedHandle;
	std::atomic<DWORD> m_owner;
	__int64 m_frequency;
	bool m_active;
	__int64 m_frameStart, m_bucketStart;
	unsigned int m_rows, m_session, m_frameBegin, m_frameEnd, m_logicFrames;
	const char* m_mode;
	Stats m_stats[PhaseCount];
	std::string m_path;
	bool m_writeSucceeded, m_truncated, m_incomplete, m_finalized;
	unsigned __int64 m_frameSamples;
	unsigned int m_firstFrame, m_lastFrame;
	Stream m_stream;
	unsigned __int64 m_sequenceBegin, m_sequenceEnd, m_executionPackets;
	Capture(const Capture&);
	Capture& operator=(const Capture&);
};

inline Capture*& BoundCaptureSlot()
{
	static thread_local Capture *capture = NULL;
	return capture;
}

class BindCapture
{
public:
	explicit BindCapture(Capture& capture) : m_previous(BoundCaptureSlot())
	{ BoundCaptureSlot() = &capture; }
	~BindCapture() { BoundCaptureSlot() = m_previous; }
private:
	Capture *m_previous;
	BindCapture(const BindCapture&);
	BindCapture& operator=(const BindCapture&);
};

inline Capture& SelectedCapture()
{
	Capture *capture = BoundCaptureSlot();
	return capture ? *capture : Capture::instance();
}

class ExecutionPacket
{
public:
	ExecutionPacket(Capture& capture, unsigned __int64 sequence) : m_capture(capture), m_binding(capture)
	{ m_capture.beginExecutionPacket(sequence); }
	~ExecutionPacket() { m_capture.endExecutionPacket(); }
private:
	Capture& m_capture;
	BindCapture m_binding;
	ExecutionPacket(const ExecutionPacket&);
	ExecutionPacket& operator=(const ExecutionPacket&);
};

class Scope
{
public:
#if defined(_MSC_VER)
	__forceinline
#endif
	explicit Scope(Phase phase) : m_start(0)
	{
		// The hot path of an ordinary game has no timing session. Do not
		// construct a capture, select TLS or query the owner in that case.
		if (Capture::sessionEverStarted().load(std::memory_order_acquire))
			beginSelected(phase);
	}
	Scope(Capture& capture, Phase phase) : m_capture(&capture), m_phase(phase),
		m_start(capture.isActive() ? Capture::clock() : 0) {}
	~Scope() { finish(); }
	void finish()
	{
		if (m_start)
			finishActive();
	}
private:
#if defined(_MSC_VER)
	__declspec(noinline)
#endif
	void beginSelected(Phase phase)
	{
		Capture *capture = BoundCaptureSlot();
		if (!capture)
			capture = Capture::instanceSlot().load(std::memory_order_acquire);
		if (capture && capture->isActive())
		{
			// Only a nonzero start allows the destructor to use these fields.
			m_capture = capture;
			m_phase = phase;
			m_start = Capture::clock();
		}
	}
#if defined(_MSC_VER)
	__declspec(noinline)
#endif
	void finishActive()
	{
		const __int64 start = m_start;
		m_start = 0;
		if (m_capture->isActive())
			m_capture->add(m_phase, Capture::clock() - start);
	}
	Capture *m_capture;
	Phase m_phase;
	__int64 m_start;
	Scope(const Scope&);
	Scope& operator=(const Scope&);
};

class SampledScope
{
public:
#if defined(_MSC_VER)
	__forceinline
#endif
	explicit SampledScope(Phase phase) : m_start(0)
	{
		if (Capture::sessionEverStarted().load(std::memory_order_acquire))
			beginSample(phase);
	}
	~SampledScope() { finish(); }
	void finish()
	{
		if (m_start)
			finishSample();
	}
private:
#if defined(_MSC_VER)
	__declspec(noinline)
#endif
	void beginSample(Phase phase)
	{
		Capture *capture = selectedCapture();
		if (capture == NULL || !capture->isActive() || phase < 0 || phase >= PhaseCount)
			return;
		unsigned int& eligibleCalls = sampleCounts()[phase];
		const unsigned int sequence = eligibleCalls++;
		if ((sequence & 63U) == 0U)
		{
			// Only a nonzero start permits finishSample to read these members.
			m_capture = capture;
			m_phase = phase;
			m_start = Capture::clock();
		}
	}
#if defined(_MSC_VER)
	__declspec(noinline)
#endif
	void finishSample()
	{
		const __int64 start = m_start;
		m_start = 0;
		if (m_capture->isActive())
			m_capture->add(m_phase, Capture::clock() - start);
	}
	static Capture* selectedCapture()
	{
		Capture *capture = BoundCaptureSlot();
		return capture ? capture : Capture::instanceSlot().load(std::memory_order_acquire);
	}
	static unsigned int* sampleCounts()
	{
		static thread_local unsigned int counts[PhaseCount] = { 0 };
		return counts;
	}
	Capture *m_capture;
	Phase m_phase;
	__int64 m_start;
	SampledScope(const SampledScope&);
	SampledScope& operator=(const SampledScope&);
};

class Session
{
public:
	explicit Session(const char* mode) { Capture::instance().beginSession(mode); }
	~Session() { Capture::instance().endSession(); }
private:
	Session(const Session&);
	Session& operator=(const Session&);
};

inline void BeginFrame(unsigned int frame) { Capture::instance().beginFrame(frame); }
inline void EndFrame(unsigned int frame) { Capture::instance().endFrame(frame); }
inline bool IsActive() { return Capture::isInstanceActive(); }

} }
#else
namespace rts { namespace frame_timing {
class Scope { public: explicit Scope(Phase) {} void finish() {} };
class SampledScope { public: explicit SampledScope(Phase) {} void finish() {} };
class Session { public: explicit Session(const char*) {} };
inline void BeginFrame(unsigned int) {}
inline void EndFrame(unsigned int) {}
inline bool IsActive() { return false; }
} }
#endif
