#pragma once

// Development attribution only: CPU time belongs to the game-producer thread.
// Included in a few coarse-phase TUs, never in FrameTimingDiagnostics.h.
namespace rts { namespace producer_cpu {
enum Phase {
    ProducerFrame, LogicOwnerIntake, LogicMutableIsland, LogicSpatial,
    LogicOwnerTail, LogicVerificationPublication, Sorting, Particles,
    SceneFlush, SortingGeometryPack, SortingKernel, SortingSink,
    Audio, Client, ClientStep, Messages, MainWait, Radar,
    Network, LogicCrc, ProcessCommands, RecorderUpdate, RecorderQueuedFlush,
    RecorderSyncFlush, RecorderQueueFullWait, RecorderWriterDrain, RecorderStop,
    FixtureRunners, FrameTail,
    SleepyUpdates, PhysicsPrepare, HordePrepare, SpatialPrepare,
    AiPathfinding, AiPlanning, AiPlayers, BuildAssistantUpdate,
    PathZoneRebuild, PathDirectBatch, PathOrdinaryBatch,
    ModelFileLoad, TextureCacheMiss, TexturePrepareWait, PoolGrowth,
    SkirmishStructurePreload, ArtResolvePath, ArtOpen, ArchiveMemberRead,
    ShadowVolumes, ShadowDynamicFirst, ShadowStatic, ShadowDynamicSecond,
    SceneCustomized, SceneVisibility, SceneUpdate, SceneTerrain,
    SceneObjects, SceneDecals, ScenePrimaryOpaque, SceneOccluded,
    SceneOccludedPlayers, SceneTrees, SceneStaticLists, SceneTranslucent,
    SceneProjectedMeshDrain, TriangleOrder, SortDispatch, SortJoin, ScenePlayerMeshFlush,
    WorldPublish, HudDraw, DisplayEnd, RendererClose, RendererSubmit, ClientUiUpdate,
    ClientSweep, ClientViewUpdate, ParticleTick, ClientTerrainUpdate,
    AudioPhaseStart, AudioVirtualRead, AudioDecoderOpen, AudioFormatProbe, AudioLimitedProbe,
    AudioSampleFill, AudioVoiceSetup, AudioPcmRead, AudioPcmProof,
    ModelParse, TextureSource, TextureDecode, TextureCommit, TextureConvert, TexturePublish,
    ClientWaterTargets, ClientShadowTargets, ClientTextureUpdate, ClientResourceReset,
    ClientDisplayIteration, ClientRenderBegin, ClientCameraSetup, ClientScenePrepare,
    AudioPrime, AudioPrimeHit, PhaseCount
};
} }

#if defined(_WIN64)
#include <windows.h>
#include <stdio.h>
#include <share.h>
#include <string.h>

namespace rts { namespace producer_cpu {
// Detailed ME256 captures exceeded 145,000 rows before adding client
// phases. This ring lives in zero-initialized storage, touched only when armed.
enum { Capacity = 262144, AssetCapacity = 2048, ShadowCapacity = 4096 };
enum Flags {
    BeginQpcValid = 1, EndQpcValid = 2, BeginCpuValid = 4, EndCpuValid = 8,
    QpcOrdered = 16, CpuOrdered = 32
};
enum ExportStatus { Disabled, Active, ExportSucceeded, OpenFailed, WriteFailed,
    InvalidDirectory, FrequencyFailed, NestedSessionRejected };
struct Record {
    unsigned __int64 sequence;
    unsigned int frame, phase, flags;
    __int64 beginQpc, endQpc;
    unsigned __int64 user100ns, kernel100ns;
};
struct AssetName {
    unsigned __int64 sequence;
    char name[MAX_PATH];
    bool truncated;
};
// One row per shadow_volumes scope. Counters never occupy timing ring slots.
// A clean caster here is a root whose hierarchy was clean before the mesh walk.
// Unchanged means a visible nonempty dynamic volume bypassed reconstruction.
// It is an opportunity, not evidence of residency in a prior frame's buffers.
struct ShadowRecord {
    enum Counter {
        Epoch, Casters, EnabledCasters, Considered, Evaluated, ExistingDynamic, CleanDynamic,
        RebuildRequests, Classified, StripsRetained, StripsBuilt, StaticBuilt,
        VisibleStatic, VisibleDynamic, VisibleDynamicBytes, VisibleUnchanged, VisibleUnchangedBytes,
        FirstUploads, FirstBatches, FirstUploadedVolumes, FirstBytes, SecondUploads, SecondBytes,
        UploadFailures, SecondReuseHits, DrawBatches, BatchedVolumes,
        FirstFlushes, FirstFlushQpc, InvalidFlushQpc, CleanVisibleRebuilds,
        // Visible HLODs attempted, fully consumed and nonempty dynamic
        // volumes accepted (including partial caster prefixes).
        CasterRunAttempts, CasterRunComplete, CasterRunVolumes, CounterCount
    };
    unsigned __int64 sequence;
    unsigned int frame;
    unsigned __int64 values[CounterCount];

    void VisibleDynamicVolume(bool clean, bool unchanged, unsigned __int64 bytes) {
        if (!bytes) return;
        ++values[VisibleDynamic];
        values[VisibleDynamicBytes] += bytes;
        if (unchanged) {
            ++values[VisibleUnchanged];
            values[VisibleUnchangedBytes] += bytes;
        } else if (clean) {
            ++values[CleanVisibleRebuilds];
        }
    }

    void CommittedUpload(bool secondPass, unsigned int count, unsigned __int64 bytes) {
        if (secondPass) {
            ++values[SecondUploads];
            values[SecondBytes] += bytes;
        } else {
            ++values[FirstUploads];
            if (count > 1) ++values[FirstBatches];
            values[FirstUploadedVolumes] += count;
            values[FirstBytes] += bytes;
        }
    }
};
// Keep long intervals even when high-rate menu frames wrap the detail ring.
enum { SlowCapacity = 4096 };
struct State {
    Record records[Capacity];
    AssetName assets[AssetCapacity];
    unsigned __int64 assetCount;
    char directory[MAX_PATH];
    __int64 frequency;
    DWORD owner;
    unsigned int frame, count, next;
    unsigned __int64 sequence, overwrites, cpuQueryFailures, qpcQueryFailures;
    ExportStatus exportStatus;
    // Preserve existing record offsets for in-process sampling tools.
    ShadowRecord shadows[ShadowCapacity];
    unsigned __int64 shadowCount;
    bool sceneDetail;
    bool clientDetail;
    __int64 slowTicks;
    unsigned __int64 slowCount;
    Record slow[SlowCapacity];
    bool hitchTrace;
};
// Only Session accesses Storage. No constructor, allocation, or bulk zeroing.
// Scope reads just the TLS pointer, which is null on all unbound threads.
inline State& Storage() { static State state; return state; }
inline State*& Selected() { static thread_local State* state = NULL; return state; }
inline unsigned __int64 FileTimeValue(const FILETIME& value) {
    return (static_cast<unsigned __int64>(value.dwHighDateTime) << 32) |
        value.dwLowDateTime;
}
inline bool ReadCpu(State& state, unsigned __int64& user, unsigned __int64& kernel) {
    FILETIME create, exit, system, application;
    if (!GetThreadTimes(GetCurrentThread(), &create, &exit, &system, &application)) {
        ++state.cpuQueryFailures;
        return false;
    }
    user = FileTimeValue(application);
    kernel = FileTimeValue(system);
    return true;
}
inline bool ReadQpc(State& state, __int64& value) {
    LARGE_INTEGER qpc;
    if (!QueryPerformanceCounter(&qpc)) {
        ++state.qpcQueryFailures;
        return false;
    }
    value = qpc.QuadPart;
    return true;
}
inline const char* PhaseName(unsigned int phase) {
    static const char* const names[] = {
        "producer_frame", "logic_owner_intake", "logic_mutable_island",
        "logic_spatial", "logic_owner_tail", "logic_verification_publication",
        "sorting", "particles", "scene_flush", "sorting_geometry_pack",
        "sorting_kernel", "sorting_sink",
        "audio", "client", "client_step", "messages", "main_wait", "radar",
        "network", "logic_crc", "process_commands", "recorder_update", "recorder_queued_flush",
        "recorder_sync_flush", "recorder_queue_full_wait", "recorder_writer_drain", "recorder_stop",
        "fixture_runners", "frame_tail",
        "sleepy_updates", "physics_prepare", "horde_prepare", "spatial_prepare",
        "ai_pathfinding", "ai_planning", "ai_players", "build_assistant",
        "path_zone_rebuild", "path_direct_batch", "path_ordinary_batch",
        "model_file_load", "texture_cache_miss", "texture_prepare_wait", "pool_growth",
        "skirmish_structure_preload", "art_resolve_path", "art_open", "archive_member_read",
        "shadow_volumes", "shadow_dynamic_first", "shadow_static", "shadow_dynamic_second",
        "scene_customized", "scene_visibility", "scene_update",
        "scene_terrain", "scene_objects", "scene_decals",
        "scene_primary_opaque", "scene_occluded", "scene_occluded_players",
        "scene_trees", "scene_static_lists", "scene_translucent",
        "scene_projected_mesh_drain", "triangle_order", "sort_dispatch", "sort_join", "scene_player_mesh_flush",
        "world_publish", "hud_draw", "display_end", "renderer_close", "renderer_submit", "client_ui_update",
        "client_sweep", "client_view_update", "particle_tick", "client_terrain_update",
        "audio_phase_start", "audio_virtual_read", "audio_decoder_open", "audio_format_probe", "audio_limited_probe",
        "audio_sample_fill", "audio_voice_setup", "audio_pcm_read", "audio_pcm_proof",
        "model_parse", "texture_source", "texture_decode", "texture_commit",
        "texture_convert", "texture_publish",
        "client_water_targets", "client_shadow_targets", "client_texture_update", "client_resource_reset",
        "client_display_iteration", "client_render_begin", "client_camera_setup", "client_scene_prepare",
        "audio_prime", "audio_prime_hit"
    };
    static_assert(sizeof(names) / sizeof(names[0]) == PhaseCount,
        "Every producer CPU phase must retain its CSV name");
    return phase < PhaseCount ? names[phase] : "invalid";
}
inline ExportStatus ExportAssets(const State& state, DWORD tick) {
    if (!state.assetCount) return ExportSucceeded;
    char path[MAX_PATH + 96];
    _snprintf(path, sizeof(path), "%s\\producer-assets-%lu-%lu-%lu.csv",
        state.directory, GetCurrentProcessId(), state.owner, tick);
    path[sizeof(path) - 1] = '\0';
    FILE* file = _fsopen(path, "w+x", _SH_DENYWR);
    if (!file) return OpenFailed;
    const unsigned __int64 first = state.assetCount > AssetCapacity ? state.assetCount - AssetCapacity : 0;
    bool ok = fprintf(file, "sequence,truncated,asset\n") >= 0;
    for (unsigned __int64 i = first; i < state.assetCount && ok; ++i) {
        const AssetName& asset = state.assets[i % AssetCapacity];
        ok = fprintf(file, "%llu,%u,\"%s\"\n", asset.sequence, asset.truncated ? 1u : 0u, asset.name) >= 0;
    }
    if (ok) ok = fprintf(file, "# end,total=%llu,overwritten=%llu\n", state.assetCount, first) >= 0;
    if (fflush(file) != 0 || ferror(file)) ok = false;
    if (fclose(file) != 0) ok = false;
    return ok ? ExportSucceeded : WriteFailed;
}
inline ExportStatus ExportShadows(const State& state, DWORD tick) {
    if (!state.shadowCount) return ExportSucceeded;
    static const char* const names[] = {
        "epoch", "casters", "enabled_casters", "considered", "evaluated", "existing_dynamic", "clean_dynamic",
        "rebuild_requests", "classified", "strips_retained", "strips_built", "static_built",
        "visible_static", "visible_dynamic", "visible_dynamic_bytes", "visible_unchanged", "visible_unchanged_bytes",
        "first_uploads", "first_batches", "first_uploaded_volumes", "first_bytes", "second_uploads", "second_bytes",
        "upload_failures", "second_reuse_hits", "draw_batches", "batched_volumes",
        "first_flushes", "first_flush_qpc", "invalid_flush_qpc", "clean_visible_rebuilds",
        "caster_run_attempts", "caster_run_complete", "caster_run_volumes"
    };
    static_assert(sizeof(names) / sizeof(names[0]) == ShadowRecord::CounterCount,
        "Every producer shadow counter must retain its CSV name");
    char path[MAX_PATH + 96];
    _snprintf(path, sizeof(path), "%s\\producer-shadows-%lu-%lu-%lu.csv",
        state.directory, GetCurrentProcessId(), state.owner, tick);
    path[sizeof(path) - 1] = '\0';
    FILE* file = _fsopen(path, "w+x", _SH_DENYWR);
    if (!file) return OpenFailed;
    const unsigned __int64 first = state.shadowCount > ShadowCapacity ? state.shadowCount - ShadowCapacity : 0;
    bool ok = fprintf(file, "# schema=producer-shadows.v1,qpc_frequency=%lld,owner_tid=%lu,capacity=%u\n"
        "sequence,frame", state.frequency, state.owner, ShadowCapacity) >= 0;
    for (unsigned int c = 0; c < ShadowRecord::CounterCount && ok; ++c)
        ok = fprintf(file, ",%s", names[c]) >= 0;
    if (ok) ok = fputc('\n', file) != EOF;
    for (unsigned __int64 i = first; i < state.shadowCount && ok; ++i) {
        const ShadowRecord& row = state.shadows[i % ShadowCapacity];
        ok = fprintf(file, "%llu,%u", row.sequence, row.frame) >= 0;
        for (unsigned int c = 0; c < ShadowRecord::CounterCount && ok; ++c)
            ok = fprintf(file, ",%llu", row.values[c]) >= 0;
        if (ok) ok = fputc('\n', file) != EOF;
    }
    if (ok) ok = fprintf(file, "# end,total=%llu,overwritten=%llu\n", state.shadowCount, first) >= 0;
    if (fflush(file) != 0 || ferror(file)) ok = false;
    if (fclose(file) != 0) ok = false;
    return ok ? ExportSucceeded : WriteFailed;
}
inline ExportStatus ExportRecords(const State& state, DWORD tick, const char* schema,
        const Record* rows, unsigned capacity, unsigned __int64 total, unsigned count) {
    char path[MAX_PATH + 96];
    _snprintf(path, sizeof(path), "%s\\%s-%lu-%lu-%lu.csv",
        state.directory, schema, GetCurrentProcessId(), state.owner, tick);
    path[sizeof(path) - 1] = '\0';
    // Ordinary execute() unwind only. Exclusive creation never clobbers evidence.
    FILE* file = _fsopen(path, "w+x", _SH_DENYWR);
    if (file == NULL) return OpenFailed;
    bool ok = fprintf(file,
        "# schema=%s.v1,qpc_frequency=%lld,cpu_unit=100ns,owner_tid=%lu,capacity=%u\n"
        "# flags=begin_qpc:1|end_qpc:2|begin_cpu:4|end_cpu:8|qpc_ordered:16|cpu_ordered:32\n"
        "sequence,frame,phase,phase_name,begin_qpc,end_qpc,user_100ns,kernel_100ns,flags\n",
        schema, state.frequency, state.owner, capacity) >= 0;
    const unsigned int first = static_cast<unsigned int>((total - count) % capacity);
    for (unsigned int i = 0; i < count && ok; ++i) {
        const Record& row = rows[(first + i) % capacity];
        ok = fprintf(file, "%llu,%u,%u,%s,%lld,%lld,%llu,%llu,%u\n",
            row.sequence, row.frame, row.phase, PhaseName(row.phase), row.beginQpc,
            row.endQpc, row.user100ns, row.kernel100ns, row.flags) >= 0;
    }
    if (ok) ok = fprintf(file,
        "# end,total_completed=%llu,retained=%u,ring_overwrites=%llu,cpu_query_failures=%llu,qpc_query_failures=%llu\n",
        total, count, total - count, state.cpuQueryFailures,
        state.qpcQueryFailures) >= 0;
    if (fflush(file) != 0 || ferror(file)) ok = false;
    if (fclose(file) != 0) ok = false;
    return ok ? ExportSucceeded : WriteFailed;
}
inline ExportStatus Export(State& state) {
    const DWORD tick = GetTickCount();
    const ExportStatus mainRows = ExportRecords(state, tick, "producer-cpu-phases", state.records,
        Capacity, state.sequence, state.count);
    if (mainRows != ExportSucceeded) return state.exportStatus = mainRows;
    const ExportStatus assets = ExportAssets(state, tick);
    const ExportStatus shadows = ExportShadows(state, tick);
    const ExportStatus slow = state.slowCount == 0 ? ExportSucceeded :
        ExportRecords(state, tick, "producer-slow", state.slow, SlowCapacity, state.slowCount,
            state.slowCount > SlowCapacity ? static_cast<unsigned>(SlowCapacity) : static_cast<unsigned>(state.slowCount));
    return state.exportStatus = assets != ExportSucceeded ? assets : (shadows != ExportSucceeded ? shadows : slow);
}
class Session {
public:
    Session() : m_state(NULL), m_status(Disabled) {
        if (Selected() != NULL) { m_status = NestedSessionRejected; return; }
        char directory[MAX_PATH];
        // An independent ring-only capture avoids the histogram stream's
        // five-second CSV writes. Existing detailed sessions still opt in.
        DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR",
            directory, sizeof(directory));
        if (length == 0)
            length = GetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", directory, sizeof(directory));
        // Use a separate opt-in to leave the asset, traversal and draw
        // counters bound to full producer diagnostics dormant.
        const bool hitchTrace = length == 0;
        if (hitchTrace)
            length = GetEnvironmentVariableA("RTS_PRODUCER_HITCH_DIR", directory, sizeof(directory));
        if (length == 0) return;
        if (length >= sizeof(directory)) { m_status = InvalidDirectory; OutputDebugStringA("producer-cpu-phases: directory too long.\n"); return; }
        const DWORD attributes = GetFileAttributesA(directory);
        if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            m_status = InvalidDirectory; OutputDebugStringA("producer-cpu-phases: invalid opt-in directory.\n"); return;
        }
        LARGE_INTEGER frequency;
        if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0) {
            m_status = FrequencyFailed; OutputDebugStringA("producer-cpu-phases: QPC frequency unavailable.\n"); return;
        }
        State& state = Storage();
        for (DWORD i = 0; i <= length; ++i) state.directory[i] = directory[i];
        state.frequency = frequency.QuadPart;
        state.slowTicks = 1 + (state.frequency - 1) / 100; // At least 10 ms.
        state.slowCount = 0;
        state.owner = GetCurrentThreadId();
        state.frame = state.count = state.next = 0;
        state.assetCount = state.shadowCount = 0;
        state.sequence = state.overwrites = state.cpuQueryFailures = state.qpcQueryFailures = 0;
        // Dense battle attribution only. Extra per-scene rows can displace
        // whole frames from the fixed ring during long menu or hitch traces.
        char detail[2];
        state.sceneDetail = GetEnvironmentVariableA("RTS_PRODUCER_SCENE_DETAIL", detail, sizeof(detail)) == 1 &&
            detail[0] == '1';
        state.clientDetail = !hitchTrace && GetEnvironmentVariableA("RTS_CLIENT_DETAIL", detail, sizeof(detail)) == 1 &&
            detail[0] == '1';
        // Explicit timing-only attribution for sporadic hitches. Avoid
        // per-scope thread accounting, dense scene rows and shadow counters.
        state.hitchTrace = hitchTrace;
        state.exportStatus = Active;
        m_state = Selected() = &state;
        m_status = Active;
    }
    ~Session() { finish(); }
    ExportStatus status() const { return m_status; }
    void finish() {
        if (m_state == NULL || m_status != Active) return;
        // Unbind before exporting: no record callbacks or worker interaction.
        Selected() = NULL;
        m_status = Export(*m_state);
        if (m_status != ExportSucceeded)
            OutputDebugStringA("producer-cpu-phases: teardown export failed; inspect debugger and directory.\n");
    }
private:
    State* m_state;
    ExportStatus m_status;
    Session(const Session&);
    Session& operator=(const Session&);
};
inline void BeginFrame(unsigned int frame) {
    State* state = Selected();
    if (state != NULL) state->frame = frame;
}
inline bool HitchPhase(Phase phase) {
    return phase == ProducerFrame || phase == LogicMutableIsland || phase == SleepyUpdates ||
        phase == Client || phase == Audio || phase == SceneFlush || phase == MainWait ||
        phase == SceneTrees || phase == Particles || phase == ShadowDynamicFirst ||
        phase == AiPathfinding || (phase >= ClientSweep && phase <= ClientTerrainUpdate) ||
        (phase >= ModelFileLoad && phase <= ArchiveMemberRead) ||
        (phase >= AudioPhaseStart && phase <= AudioPcmProof) || phase == AudioPrime || phase == AudioPrimeHit ||
        (phase >= ModelParse && phase <= TexturePublish) ||
        (phase >= WorldPublish && phase <= ClientUiUpdate);
}
class Scope {
public:
    explicit Scope(Phase phase) : m_state(Selected()), m_user(0), m_kernel(0) {
        if (m_state == NULL) return;
        // Pre-scene detail is opt-in even for full scene and hitch captures.
        if (phase >= ClientWaterTargets && phase <= ClientScenePrepare && !m_state->clientDetail) {
            m_state = NULL;
            return;
        }
        // The six display phases sit between mesh flush and client sweep.
        // A client-only capture must admit them before the slow-row filter.
        if (m_state->hitchTrace ? !HitchPhase(phase) :
            (!m_state->sceneDetail && ((phase >= SceneCustomized && phase <= SceneProjectedMeshDrain) ||
                phase == ScenePlayerMeshFlush || (phase >= ClientSweep && phase <= ClientTerrainUpdate) ||
                (!m_state->clientDetail && phase >= WorldPublish && phase <= ClientUiUpdate)))) {
            m_state = NULL;
            return;
        }
        m_record.sequence = 0;
        m_record.frame = m_state->frame;
        m_record.phase = phase;
        m_record.flags = 0;
        m_record.beginQpc = m_record.endQpc = 0;
        m_record.user100ns = m_record.kernel100ns = 0;
        // QPC brackets CPU queries; overhead is inclusive and must be calibrated.
        if (ReadQpc(*m_state, m_record.beginQpc)) m_record.flags |= BeginQpcValid;
        if (!m_state->hitchTrace && ReadCpu(*m_state, m_user, m_kernel)) m_record.flags |= BeginCpuValid;
    }
    ~Scope() { finish(); }
    bool finish() {
        if (m_state == NULL) return false;
        State* state = m_state;
        m_state = NULL; // Explicit finish plus destructor never duplicates a row.
        if (Selected() != state) return false; // Session already ended: do not touch capture.
        unsigned __int64 user = 0, kernel = 0;
        if (!state->hitchTrace && ReadCpu(*state, user, kernel)) m_record.flags |= EndCpuValid;
        if (ReadQpc(*state, m_record.endQpc)) m_record.flags |= EndQpcValid;
        if ((m_record.flags & (BeginQpcValid | EndQpcValid)) == (BeginQpcValid | EndQpcValid) &&
            m_record.endQpc >= m_record.beginQpc) m_record.flags |= QpcOrdered;
        if ((m_record.flags & (BeginCpuValid | EndCpuValid)) == (BeginCpuValid | EndCpuValid) &&
            user >= m_user && kernel >= m_kernel) {
            m_record.flags |= CpuOrdered;
            m_record.user100ns = user - m_user;
            m_record.kernel100ns = kernel - m_kernel;
        }
        // Retain ordinary end-of-frame timings only for focused client
        // captures. Hitch traces and normal sessions reserve room for stalls.
        if (!state->clientDetail && m_record.phase >= WorldPublish && m_record.phase <= ClientUiUpdate &&
            (m_record.flags & QpcOrdered) && m_record.endQpc - m_record.beginQpc < state->slowTicks)
            return false;
        m_record.sequence = ++state->sequence;
        state->records[state->next] = m_record;
        state->next = (state->next + 1) % Capacity;
        if (state->count < Capacity) ++state->count;
        else ++state->overwrites;
        if ((m_record.flags & QpcOrdered) && m_record.endQpc - m_record.beginQpc >= state->slowTicks)
            state->slow[state->slowCount++ % SlowCapacity] = m_record;
        return true;
    }
private:
    State* m_state;
    Record m_record;
    unsigned __int64 m_user, m_kernel;
    Scope(const Scope&);
    Scope& operator=(const Scope&);
};
// The renderer owns the active pointer on the producer thread. Nested scopes
// restore the previous record and the outer completion gets its own sequence.
class ShadowScope {
public:
    explicit ShadowScope(ShadowRecord*& active) : m_scope(ShadowVolumes),
        m_state(Selected()), m_active(active), m_previous(active) {
        if (m_state && m_state->hitchTrace) m_state = NULL;
        if (!m_state) return;
        memset(&m_row, 0, sizeof(m_row));
        m_row.frame = m_state->frame;
        m_active = &m_row;
    }
    ~ShadowScope() {
        if (!m_state) return;
        m_active = m_previous;
        if (Selected() != m_state) return;
        if (!m_scope.finish()) return;
        m_row.sequence = m_state->sequence;
        m_state->shadows[m_state->shadowCount++ % ShadowCapacity] = m_row;
    }
private:
    Scope m_scope;
    State* m_state;
    ShadowRecord*& m_active;
    ShadowRecord* m_previous;
    ShadowRecord m_row;
};

// Wall ticks for the interleaved first-pass upload and draw flushes. Keep
// these off the phase ring and never query CPU time at batch frequency.
class ShadowFlushScope {
public:
    explicit ShadowFlushScope(ShadowRecord* row) : m_row(row), m_state(NULL), m_begin(0) {
        if (!row) return;
        ++row->values[ShadowRecord::FirstFlushes];
        m_state = Selected();
        if (!m_state || !ReadQpc(*m_state, m_begin)) {
            ++row->values[ShadowRecord::InvalidFlushQpc];
            m_row = NULL;
        }
    }
    ~ShadowFlushScope() {
        if (!m_row || Selected() != m_state) return;
        __int64 end;
        if (!ReadQpc(*m_state, end) || end < m_begin)
            ++m_row->values[ShadowRecord::InvalidFlushQpc];
        else
            m_row->values[ShadowRecord::FirstFlushQpc] += end - m_begin;
    }
private:
    ShadowRecord* m_row;
    State* m_state;
    __int64 m_begin;
    ShadowFlushScope(const ShadowFlushScope&);
    ShadowFlushScope& operator=(const ShadowFlushScope&);
};
// The caller keeps the filename alive for the synchronous operation. Copy
// slow load names at completion, never retain engine pointers in the ring.
class AssetScope {
public:
    AssetScope(Phase phase, const char* name) : m_scope(phase), m_state(Selected()), m_name(name) {}
    ~AssetScope() {
        if (!m_state || m_state != Selected()) return;
        if (!m_scope.finish()) return;
        const Record& row = m_state->records[(m_state->next + Capacity - 1) % Capacity];
        if (!(row.flags & QpcOrdered) || row.endQpc - row.beginQpc < (m_state->frequency + 3999) / 4000 ||
            !m_name || !*m_name) return;
        AssetName& asset = m_state->assets[m_state->assetCount++ % AssetCapacity];
        asset.sequence = row.sequence;
        unsigned int i = 0;
        for (; i + 1 < sizeof(asset.name) && m_name[i]; ++i) {
            const char c = m_name[i];
            asset.name[i] = c == '"' || c == '\r' || c == '\n' ? '_' : c;
        }
        asset.name[i] = '\0';
        asset.truncated = m_name[i] != '\0';
    }
private:
    Scope m_scope;
    State* m_state;
    const char* m_name;
};
} }
#else
namespace rts { namespace producer_cpu {
class Session { public: Session() {} void finish() {} };
class Scope { public: explicit Scope(Phase) {} bool finish() { return false; } };
inline void BeginFrame(unsigned int) {}
} }
#endif
