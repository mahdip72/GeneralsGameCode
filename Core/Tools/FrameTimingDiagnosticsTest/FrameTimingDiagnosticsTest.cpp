#include <windows.h>

namespace
{
unsigned int diagnosticClockCalls = 0;
unsigned int diagnosticThreadIdCalls = 0;
HANDLE releaseWriterAtClock = NULL;
LONGLONG diagnosticClockOffset = 0;
DWORD WINAPI CountDiagnosticThreadIdCalls()
{
	++diagnosticThreadIdCalls;
	return GetCurrentThreadId();
}
BOOL WINAPI CountDiagnosticClockCalls(LARGE_INTEGER *value)
{
	++diagnosticClockCalls;
	if (releaseWriterAtClock) SetEvent(releaseWriterAtClock);
	if (!QueryPerformanceCounter(value)) return FALSE;
	value->QuadPart += diagnosticClockOffset;
	return TRUE;
}
}

// Count the real header's clock calls without changing its production clock.
#define QueryPerformanceCounter CountDiagnosticClockCalls
#define GetCurrentThreadId CountDiagnosticThreadIdCalls
#include "Lib/FrameTimingDiagnostics.h"
#include "Lib/ProducerCpuPhaseDiagnostics.h"
#undef QueryPerformanceCounter
#undef GetCurrentThreadId
#include "Lib/NativeReplayWriter.h"

#include <string>
#if defined(_WIN64)
#include <thread>
#endif
#include <vector>

namespace
{
int failures = 0;

void check(bool condition, const char* message)
{
	if (!condition)
	{
		fprintf(stderr, "FAIL: %s\n", message);
		++failures;
	}
}

std::vector<std::string> files(const std::string& directory, const char* pattern = "\\frame-timing-*.csv")
{
	std::vector<std::string> result;
	WIN32_FIND_DATAA data;
	HANDLE search = FindFirstFileA((directory + pattern).c_str(), &data);
	if (search != INVALID_HANDLE_VALUE)
	{
		do { result.push_back(directory + "\\" + data.cFileName); }
		while (FindNextFileA(search, &data));
		FindClose(search);
	}
	return result;
}

#if defined(_WIN64)
void producerOnly(const std::string& directory, const std::string& preferredDir, const std::string& fallback)
{
	namespace cpu = rts::producer_cpu;
	const char* pattern = "\\producer-cpu-phases-*.csv";
	const char* shadowPattern = "\\producer-shadows-*.csv";
	cpu::ShadowRecord* active = nullptr;
	const cpu::Phase preScene[] = {
		cpu::ClientWaterTargets, cpu::ClientShadowTargets, cpu::ClientTextureUpdate, cpu::ClientResourceReset,
		cpu::ClientDisplayIteration, cpu::ClientRenderBegin, cpu::ClientCameraSetup, cpu::ClientScenePrepare
	};
	const char* const preSceneNames[] = {
		"client_water_targets", "client_shadow_targets", "client_texture_update", "client_resource_reset",
		"client_display_iteration", "client_render_begin", "client_camera_setup", "client_scene_prepare"
	};
	static_assert(cpu::AudioPhaseStart == 79 && cpu::ModelParse == 88 && cpu::TexturePublish == 93 &&
		cpu::ClientWaterTargets == 94 && cpu::ClientScenePrepare == 101 &&
		sizeof(preScene) / sizeof(preScene[0]) == sizeof(preSceneNames) / sizeof(preSceneNames[0]),
		"client detail appends to the producer CSV schema");
	const auto recordPreScene = [&]() {
		for (auto phase : preScene) {
			cpu::Scope scope(phase);
			scope.finish();
		}
	};
	SetEnvironmentVariableA("RTS_CLIENT_DETAIL", "10");
	SetEnvironmentVariableA("RTS_PRODUCER_HITCH_DIR", NULL);
	SetEnvironmentVariableA("RTS_PRODUCER_SCENE_DETAIL", "1");
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", NULL);
	SetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", NULL);
	const unsigned before = diagnosticClockCalls;
	{
		cpu::Session off;
		recordPreScene();
		cpu::Scope disabled(cpu::RecorderUpdate);
		cpu::Scope display(cpu::DisplayEnd);
		cpu::Scope scene(cpu::SceneCustomized);
		cpu::Scope visibility(cpu::SceneVisibility);
		cpu::Scope growth(cpu::PoolGrowth);
		cpu::AssetScope asset(cpu::ModelFileLoad, "disabled.w3d");
		cpu::ShadowScope shadow(active);
		cpu::ShadowFlushScope flush(active);
		check(active == nullptr, "no shadow counters without a producer session");
		check(off.status() == cpu::Disabled, "no implicit producer capture");
	}
	check(diagnosticClockCalls == before, "disabled producer scopes skip clock queries");
	SetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", directory.c_str());
	{
		cpu::Session session;
		check(session.status() == cpu::Active, "independent producer capture starts");
		cpu::BeginFrame(42);
		const unsigned beforeWorker = diagnosticClockCalls;
		recordPreScene();
		check(diagnosticClockCalls == beforeWorker && cpu::Selected() && !cpu::Selected()->count,
			"scene detail with invalid client opt-in skips all pre-scene clocks");
		std::thread unbound([] {
			cpu::AssetScope asset(cpu::TextureCacheMiss, "unbound.dds");
			cpu::ShadowRecord* workerRecord = nullptr;
			cpu::ShadowScope shadow(workerRecord);
			cpu::ShadowFlushScope flush(workerRecord);
			cpu::Scope growth(cpu::PoolGrowth);
		});
		unbound.join();
		check(diagnosticClockCalls == beforeWorker && cpu::Selected() && cpu::Selected()->count == 0,
			"worker asset and memory scopes never sample or publish to the producer");
		// Keep the in-flight slot occupied until the full-queue scope reads
		// its start clock. No sleeps or scheduling assumptions are needed.
		struct Sink {
			HANDLE gate;
			size_t write(const void*, size_t bytes) const
			{ return WaitForSingleObject(gate, 3000) == WAIT_OBJECT_0 ? bytes : 0; }
			bool flush() const { return true; }
			bool failed() const { return false; }
		};
		HANDLE gate = CreateEventA(NULL, TRUE, FALSE, NULL);
		check(gate != NULL, "create fake writer gate");
		if (gate) {
			rts::replay::ReplayWriteQueue<Sink, 8, 1> queue(Sink{gate});
			check(queue.start(0, 0) && queue.append("a", 1) && queue.flushTick(), "fill writer slot");
			releaseWriterAtClock = gate;
			check(queue.append("b", 1) && queue.flushTick(), "clock releases blocked writer");
			releaseWriterAtClock = NULL;
			check(queue.finish(), "drain both writes");
			CloseHandle(gate);
		}
		check(cpu::Selected() && cpu::Selected()->count == 1 &&
			cpu::Selected()->records[0].phase == cpu::RecorderQueueFullWait &&
			cpu::Selected()->records[0].frame == 42, "only saturated publish records a wait");
		{
			cpu::Scope parent(cpu::SleepyUpdates);
			char name[] = "miss,one.w3d";
			{
				cpu::AssetScope nested(cpu::ModelFileLoad, name);
				if (cpu::Selected()) diagnosticClockOffset = cpu::Selected()->frequency;
			}
			name[0] = 'x';
		}
		diagnosticClockOffset = 0;
		check(cpu::Selected() && cpu::Selected()->count == 3 &&
			cpu::Selected()->records[1].phase == cpu::ModelFileLoad &&
			cpu::Selected()->records[2].phase == cpu::SleepyUpdates &&
			cpu::Selected()->records[2].beginQpc <= cpu::Selected()->records[1].beginQpc &&
			cpu::Selected()->records[1].endQpc <= cpu::Selected()->records[2].endQpc,
			"nested load samples finish once inside the update interval");
		check(cpu::Selected() && cpu::Selected()->assetCount == 1 &&
			cpu::Selected()->assets[0].sequence == 2 &&
			std::string(cpu::Selected()->assets[0].name) == "miss,one.w3d", "asset names are copied into the ring");
		{
			cpu::ShadowScope shadow(active);
			check(active != nullptr, "producer capture enables shadow counters");
			cpu::Scope first(cpu::ShadowDynamicFirst);
			if (active) {
				active->values[cpu::ShadowRecord::Epoch] = 13;
				active->VisibleDynamicVolume(true, true, 48);
				active->VisibleDynamicVolume(true, false, 0);
				active->VisibleDynamicVolume(true, false, 96);
				active->CommittedUpload(false, 2, 144);
				active->CommittedUpload(false, 1, 48);
				active->CommittedUpload(true, 1, 96);
				cpu::ShadowFlushScope flush(active);
				diagnosticClockOffset = cpu::Selected()->frequency;
			}
			diagnosticClockOffset = 0;
			first.finish();
			cpu::Scope statics(cpu::ShadowStatic);
			statics.finish();
			cpu::Scope second(cpu::ShadowDynamicSecond);
		}
		const cpu::State* state = cpu::Selected();
		check(!active && state && state->shadowCount == 1 && state->count == 7 &&
			state->records[3].phase == cpu::ShadowDynamicFirst &&
			state->records[4].phase == cpu::ShadowStatic &&
			state->records[5].phase == cpu::ShadowDynamicSecond &&
			state->records[6].phase == cpu::ShadowVolumes &&
			state->shadows[0].sequence == state->records[6].sequence &&
			state->shadows[0].frame == 42, "shadow counters join the enclosing scope without per-batch timing rows");
		if (state) {
			const auto& v = state->shadows[0].values;
			using Row = cpu::ShadowRecord;
			check(v[Row::VisibleDynamic] == 2 && v[Row::VisibleDynamicBytes] == 144 &&
				v[Row::VisibleUnchanged] == 1 && v[Row::VisibleUnchangedBytes] == 48 &&
				v[Row::FirstUploads] == 2 && v[Row::FirstBatches] == 1 &&
				v[Row::FirstUploadedVolumes] == 3 && v[Row::FirstBytes] == 192 &&
				v[Row::SecondUploads] == 1 && v[Row::SecondBytes] == 96 &&
				v[Row::FirstFlushes] == 1 && v[Row::FirstFlushQpc] >= static_cast<unsigned __int64>(state->frequency) &&
				!v[Row::InvalidFlushQpc] && v[Row::CleanVisibleRebuilds] == 1,
				"shadow accounting distinguishes unchanged bytes, clean rebuilds, batches and second-pass uploads");
		}
		static_assert(cpu::SceneFlush == 8 && cpu::ShadowDynamicSecond == 51 &&
			cpu::SceneCustomized == 52 && cpu::TriangleOrder == 65 && cpu::ClientUiUpdate == 74 &&
			cpu::Capacity == 262144,
			"append-only producer phase IDs and dense scene capacity");
		const char* const sceneNames[] = {
			"scene_customized", "scene_visibility", "scene_update", "scene_terrain", "scene_objects",
			"scene_decals", "scene_primary_opaque", "scene_occluded", "scene_occluded_players",
			"scene_trees", "scene_static_lists", "scene_translucent", "scene_projected_mesh_drain",
			"triangle_order", "sort_dispatch", "sort_join", "scene_player_mesh_flush",
			"world_publish", "hud_draw", "display_end", "renderer_close", "renderer_submit", "client_ui_update",
			"client_sweep", "client_view_update", "particle_tick", "client_terrain_update"
		};
		for (unsigned i = 0; i < sizeof(sceneNames) / sizeof(sceneNames[0]); ++i)
			check(std::string(cpu::PhaseName(cpu::SceneCustomized + i)) == sceneNames[i],
				"scene phase has stable CSV name");
		{
			cpu::Scope scene(cpu::SceneCustomized);
			cpu::Scope objects(cpu::SceneObjects);
			objects.finish();
			scene.finish();
			cpu::Scope flush(cpu::SceneFlush);
			cpu::Scope opaque(cpu::ScenePrimaryOpaque);
			opaque.finish();
			cpu::Scope occluded(cpu::SceneOccluded);
			cpu::Scope players(cpu::SceneOccludedPlayers);
		}
		check(state && state->count == 13 && state->records[7].phase == cpu::SceneObjects &&
			state->records[8].phase == cpu::SceneCustomized && state->records[9].phase == cpu::ScenePrimaryOpaque &&
			state->records[10].phase == cpu::SceneOccludedPlayers && state->records[11].phase == cpu::SceneOccluded &&
			state->records[12].phase == cpu::SceneFlush &&
			state->records[8].endQpc <= state->records[12].beginQpc &&
			state->records[9].endQpc <= state->records[11].beginQpc &&
			state->records[11].beginQpc <= state->records[10].beginQpc &&
			state->records[10].endQpc <= state->records[11].endQpc,
			"scene setup precedes flush, opaque precedes occluded, and players nest once inside occluded");
		check(files(directory, shadowPattern).empty() &&
			files(directory, pattern).empty() && files(directory, "\\producer-assets-*.csv").empty(),
			"producer ring performs no mid-session export");
		{
			cpu::Scope players(cpu::SceneOccludedPlayers);
			cpu::Scope flush(cpu::ScenePlayerMeshFlush);
		}
		check(state && state->count == 15 && state->records[13].phase == cpu::ScenePlayerMeshFlush &&
			state->records[14].phase == cpu::SceneOccludedPlayers &&
			state->records[13].beginQpc >= state->records[14].beginQpc &&
			state->records[13].endQpc <= state->records[14].endQpc,
			"player mesh submissions stay within player traversal");
		if (state) {
			const auto ticks = state->slowTicks;
			cpu::Selected()->slowTicks = 0x7fffffffffffffffLL;
			{ cpu::Scope hud(cpu::HudDraw); }
			check(state->count == 15 && state->sequence == 15, "short display scopes leave no ring entry");
			cpu::Selected()->slowTicks = ticks;
			{
				cpu::Scope end(cpu::DisplayEnd);
				cpu::Scope submit(cpu::RendererSubmit);
				diagnosticClockOffset = state->frequency;
				submit.finish();
			}
			diagnosticClockOffset = 0;
			check(state->count == 17 && state->records[15].phase == cpu::RendererSubmit &&
				state->records[16].phase == cpu::DisplayEnd &&
				state->records[16].beginQpc <= state->records[15].beginQpc &&
				state->records[15].endQpc <= state->records[16].endQpc,
				"slow display and nested submission are retained exactly once");
		}
	}
	SetEnvironmentVariableA("RTS_PRODUCER_SCENE_DETAIL", NULL);
	const auto shadows = files(directory, shadowPattern);
	check(shadows.size() == 1, "shadow sidecar exported once on session teardown");
	for (const auto& path : shadows) {
		FILE* file = fopen(path.c_str(), "r");
		char line[1024];
		check(file && fgets(line, sizeof(line), file) &&
			std::string(line).find("# schema=producer-shadows.v1,") == 0 &&
			fgets(line, sizeof(line), file) && std::string(line).find("sequence,frame,epoch,") == 0 &&
			std::string(line).find("first_batches,first_uploaded_volumes,first_bytes,") != std::string::npos &&
			fgets(line, sizeof(line), file) && std::string(line).find("7,42,13,") == 0 &&
			std::string(line).find(",2,144,1,48,2,1,3,192,1,96,") != std::string::npos &&
			fgets(line, sizeof(line), file) && std::string(line) == "# end,total=1,overwritten=0\n",
			"shadow export has joined sequence, counts, bytes and completion marker");
		if (file) fclose(file);
		check(DeleteFileA(path.c_str()) != FALSE, "remove shadow capture");
	}
	const auto slow = files(directory, "\\producer-slow-*.csv");
	check(slow.size() == 1, "long scopes retained separately from rolling detail");
	for (const auto& path : slow) {
		FILE* file = fopen(path.c_str(), "r");
		char line[512];
		bool asset = false, parent = false, complete = false;
		while (file && fgets(line, sizeof(line), file)) {
			asset |= std::string(line).find("2,") == 0;
			parent |= std::string(line).find("3,") == 0;
			complete |= std::string(line).find(",ring_overwrites=0,") != std::string::npos;
		}
		if (file) fclose(file);
		check(asset && parent && complete, "slow scopes include nested join sequences and a complete footer");
		check(DeleteFileA(path.c_str()) != FALSE, "remove slow scope capture");
	}
	const auto assets = files(directory, "\\producer-assets-*.csv");
	check(assets.size() == 1, "slow asset export accompanies the producer CSV");
	for (const auto& path : assets) {
		FILE* file = fopen(path.c_str(), "r");
		char line[512];
		check(file && fgets(line, sizeof(line), file) && fgets(line, sizeof(line), file) &&
			std::string(line) == "2,0,\"miss,one.w3d\"\n", "asset name joins to the timing sequence");
		if (file) fclose(file);
		check(DeleteFileA(path.c_str()) != FALSE, "remove slow asset capture");
	}
	check(files(directory).empty(), "independent capture does not enable frame buckets");
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", fallback.c_str());
	SetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", preferredDir.c_str());
	{
		cpu::Session preferred;
		const unsigned beforeDetail = diagnosticClockCalls;
		{
			cpu::Scope scene(cpu::SceneCustomized);
			cpu::Scope drain(cpu::SceneProjectedMeshDrain);
			cpu::Scope playerMeshes(cpu::ScenePlayerMeshFlush);
			cpu::Scope submit(cpu::RendererSubmit);
			cpu::Scope update(cpu::ClientUiUpdate);
			cpu::Scope sweep(cpu::ClientSweep);
			cpu::Scope views(cpu::ClientViewUpdate);
			cpu::Scope tick(cpu::ParticleTick);
			cpu::Scope terrain(cpu::ClientTerrainUpdate);
			recordPreScene();
		}
		check(cpu::Selected() && !cpu::Selected()->count && diagnosticClockCalls == beforeDetail,
			"ordinary producer capture reserves no scene detail rows and samples no extra clocks");
		check(cpu::Selected() && preferredDir == cpu::Selected()->directory, "explicit directory wins");
	}
	SetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", NULL);
	SetEnvironmentVariableA("RTS_PRODUCER_HITCH_DIR", directory.c_str());
	{
		SetEnvironmentVariableA("RTS_CLIENT_DETAIL", "1");
		cpu::Session detailed;
		check(cpu::Selected() && !cpu::Selected()->hitchTrace && fallback == cpu::Selected()->directory,
			"detailed capture takes precedence over hitch trace");
		if (cpu::State* state = cpu::Selected()) {
			state->slowTicks = 0x7fffffffffffffffLL;
			check(!state->sceneDetail && state->clientDetail, "client opt-in is independent of scene rows");
			{ cpu::Scope hidden(cpu::ScenePlayerMeshFlush); }
			{ cpu::Scope hidden(cpu::ClientSweep); }
			cpu::Scope display(cpu::DisplayEnd);
			{ cpu::Scope hud(cpu::HudDraw); }
			display.finish();
			check(state->count == 2 && !state->slowCount && state->records[0].phase == cpu::HudDraw &&
				state->records[1].phase == cpu::DisplayEnd, "client detail retains nested ordinary timings");
			cpu::BeginFrame(183);
			recordPreScene();
			const unsigned phaseCount = sizeof(preScene) / sizeof(preScene[0]);
			check(state->count == 2 + phaseCount && !state->slowCount,
				"client-only sessions retain each short pre-scene timing exactly once");
			for (unsigned i = 0; i < phaseCount; ++i) {
				const auto& row = state->records[2 + i];
				check(row.frame == 183 && row.phase == 94 + i && (row.flags & cpu::QpcOrdered) &&
					std::string(cpu::PhaseName(row.phase)) == preSceneNames[i] &&
					row.beginQpc >= state->records[1 + i].endQpc,
					"pre-scene rows retain ordered boundaries, frame, stable IDs and CSV names");
			}
		}
	}
	// The export file is exclusive and sessions may end on the same tick.
	const auto detailedRows = files(fallback, pattern);
	check(detailedRows.size() == 1, "detailed capture exports one row set");
	for (const auto& path : detailedRows)
		check(DeleteFileA(path.c_str()) != FALSE, "remove detailed capture");
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", NULL);
	SetEnvironmentVariableA("RTS_PRODUCER_HITCH_DIR", fallback.c_str());
	SetEnvironmentVariableA("RTS_PRODUCER_SCENE_DETAIL", "1");
	{
		cpu::Session trace;
		check(cpu::Selected() && fallback == cpu::Selected()->directory, "dedicated hitch trace directory");
		cpu::State* state = cpu::Selected();
		if (state) {
			check(state->hitchTrace && !state->clientDetail, "hitch capture suppresses dense client timings");
			SetEnvironmentVariableA("RTS_CLIENT_DETAIL", NULL);
			cpu::BeginFrame(117);
			const auto clocks = diagnosticClockCalls;
			{
				recordPreScene();
				cpu::Scope hidden(cpu::SceneVisibility);
				cpu::ShadowScope shadow(active);
				check(!active, "hitch trace skips shadow counters");
			}
			check(diagnosticClockCalls == clocks && !state->count && !state->shadowCount,
				"hitch trace skips detailed scopes even with detail requested");
			state->slowTicks = 0x7fffffffffffffffLL;
			{
				cpu::Scope frame(cpu::ProducerFrame);
				cpu::AssetScope asset(cpu::ArchiveMemberRead, "late.dds");
				diagnosticClockOffset = state->frequency;
			}
			diagnosticClockOffset = 0;
			{ cpu::AssetScope ignored(cpu::SceneVisibility, "never.dds"); }
			const unsigned qpcOnly = cpu::BeginQpcValid | cpu::EndQpcValid | cpu::QpcOrdered;
			check(diagnosticClockCalls == clocks + 4 && state->count == 2 &&
				state->records[0].phase == cpu::ArchiveMemberRead && state->records[0].frame == 117 &&
				state->records[1].phase == cpu::ProducerFrame &&
				state->records[0].flags == qpcOnly && state->records[1].flags == qpcOnly &&
				state->assetCount == 1 && state->assets[0].sequence == 1 &&
				std::string(state->assets[0].name) == "late.dds",
				"hitch trace joins only recorded assets to QPC rows with no CPU flags");
			for (cpu::Phase id : {cpu::AiPathfinding, cpu::ClientSweep, cpu::ClientViewUpdate,
				cpu::ParticleTick, cpu::ClientTerrainUpdate, cpu::ModelParse,
				cpu::TextureSource, cpu::TextureDecode, cpu::TextureCommit,
				cpu::TextureConvert, cpu::TexturePublish}) {
				const auto previous = state->count;
				{ cpu::Scope sample(id); }
				check(state->count == previous + 1 && state->records[previous].phase == id &&
					state->records[previous].flags == qpcOnly,
					"retain client, search and asset intervals for timing-only correlation");
			}
		}
	}
	SetEnvironmentVariableA("RTS_PRODUCER_HITCH_DIR", NULL);
	SetEnvironmentVariableA("RTS_PRODUCER_SCENE_DETAIL", NULL);
	const auto hitch = files(fallback, "\\producer-assets-*.csv");
	check(hitch.size() == 1, "hitch trace exports one asset file");
	for (const auto& path : hitch) check(DeleteFileA(path.c_str()) != FALSE, "remove hitch asset capture");
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", NULL);
	for (const auto& dir : {directory, preferredDir, fallback}) {
		check(files(dir, "\\producer-slow-*.csv").empty(), "do not re-export long scopes from earlier sessions");
		const auto outputs = files(dir, pattern);
		check(outputs.size() == 1, "producer CSV exported once on teardown");
		check(files(dir, shadowPattern).empty(), "empty sessions never re-export earlier shadow records");
		for (const auto& file : outputs)
			check(DeleteFileA(file.c_str()) != FALSE, "remove producer capture");
	}
}
#endif

struct Row
{
	unsigned int session, first, last, frames, samples, over33, over100;
	char mode[32], phase[64];
	double wall, total, average, p95, p99, maximum;
};

std::vector<Row> rows(const std::string& directory)
{
	const std::vector<std::string> paths = files(directory);
	check(paths.size() == 1, "exactly one capture file");
	std::vector<Row> result;
	if (paths.size() != 1)
		return result;
	FILE* file = fopen(paths[0].c_str(), "rb");
	check(file != NULL, "capture is readable after flush");
	if (!file)
		return result;
	char line[1024];
	check(fgets(line, sizeof(line), file) != NULL, "CSV header is flushed");
	while (fgets(line, sizeof(line), file))
	{
		Row row = {};
		const int fields = sscanf(line,
			"%u,%31[^,],%u,%u,%u,%lf,%63[^,],%u,%lf,%lf,%lf,%lf,%lf,%u,%u",
			&row.session, row.mode, &row.first, &row.last, &row.frames, &row.wall, row.phase, &row.samples,
			&row.total, &row.average, &row.p95, &row.p99, &row.maximum, &row.over33, &row.over100);
		int columnCount = 1;
		for (const char *column = line; *column; ++column)
			if (*column == ',') ++columnCount;
		check(fields == 15 && columnCount == 15,
			"every ordinary CSV row retains exactly the documented fifteen fields");
		if (fields == 15 && columnCount == 15)
			result.push_back(row);
	}
	fclose(file);
	return result;
}

void removeCase(const std::string& directory)
{
	const std::vector<std::string> paths = files(directory);
	for (std::size_t i = 0; i < paths.size(); ++i)
		check(DeleteFileA(paths[i].c_str()) != FALSE, "remove only this test capture");
	check(RemoveDirectoryA(directory.c_str()) != FALSE, "remove empty test case directory");
}

void inactiveSingleton(const std::string& directory)
{
	// A valid opt-in directory alone must not let an unbound timing scope or
	// display gate construct the singleton before the game-owned session begins.
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", directory.c_str());
	const unsigned int before = diagnosticClockCalls;
	const unsigned int threadIdsBefore = diagnosticThreadIdCalls;
	{
		rts::frame_timing::SampledScope coldScope(
			rts::frame_timing::RendererReadinessCheckSampled64);
		coldScope.finish();
		rts::frame_timing::Scope regular(rts::frame_timing::RendererDrawSubmit);
		regular.finish();
		regular.finish();
	}
	check(diagnosticClockCalls == before,
		"cold unbound scopes do not query the performance counter");
	check(diagnosticThreadIdCalls == threadIdsBefore,
		"cold unbound scopes do not probe capture ownership");
	check(files(directory).empty(),
		"cold unbound scopes do not construct the capture or create a CSV");
	check(!rts::frame_timing::IsActive(), "uninitialized singleton remains inactive");
	check(diagnosticClockCalls == before, "inactive singleton gate does not query the clock");
	check(files(directory).empty(), "inactive singleton gate does not create a CSV file");
}

void disabled(const std::string& directory)
{
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", NULL);
	const unsigned int before = diagnosticClockCalls;
	{
		rts::frame_timing::Capture capture;
		capture.beginSession("headless");
		capture.beginFrame(0);
		const rts::frame_timing::Phase instrumentedPhases[] = {
			rts::frame_timing::RendererConstantPack,
			rts::frame_timing::RendererConstantUpload,
			rts::frame_timing::RendererBufferUpload,
			rts::frame_timing::RendererDrawValidation,
			rts::frame_timing::RendererDrawSubmit,
			rts::frame_timing::RendererBufferShadow,
			rts::frame_timing::RendererSceneLights,
			rts::frame_timing::RendererProjectedShadows,
			rts::frame_timing::RendererVolumeShadows,
			rts::frame_timing::RendererSorting,
			rts::frame_timing::RendererParticles,
			rts::frame_timing::RendererSkinRender,
			rts::frame_timing::RendererCommandEnqueue,
			rts::frame_timing::RendererVolumePrepare,
			rts::frame_timing::RendererVolumeSubmit,
			rts::frame_timing::RendererProjectedTerrain,
			rts::frame_timing::RendererProjectedDecal,
			rts::frame_timing::RendererProjectedFlush,
			rts::frame_timing::RendererParticlePrepare,
			rts::frame_timing::RendererParticleSubmit,
			rts::frame_timing::RendererProjectedSceneMeshDrain,
			rts::frame_timing::RendererTextureOwnerDrain,
			rts::frame_timing::RendererTextureCopyPublication,
			rts::frame_timing::ClientDrawableSweep,
			rts::frame_timing::RendererWW3DSync,
			rts::frame_timing::RendererW3DViewUpdate,
			rts::frame_timing::RendererShroudSourceSync,
			rts::frame_timing::RendererSceneCustomizedRender,
			rts::frame_timing::RendererSceneFlush
		};
		const rts::frame_timing::Phase audioPhases[] = {
			rts::frame_timing::AudioAssetResolve, rts::frame_timing::AudioVirtualRead,
			rts::frame_timing::AudioFfmpegProbe, rts::frame_timing::AudioStreamOpen,
			rts::frame_timing::AudioSampleLookup, rts::frame_timing::AudioSampleHit,
			rts::frame_timing::AudioSampleMiss, rts::frame_timing::AudioSampleFill,
			rts::frame_timing::AudioSampleFallback
		};
		const unsigned int threadCallsBeforeScopes = diagnosticThreadIdCalls;
		rts::frame_timing::BindCapture captureBinding(capture);
		for (std::size_t phase = 0; phase < sizeof(instrumentedPhases) / sizeof(instrumentedPhases[0]); ++phase)
		{
			rts::frame_timing::Scope timing(capture, instrumentedPhases[phase]);
			timing.finish();
			timing.finish();
			rts::frame_timing::Scope productionTiming(instrumentedPhases[phase]);
			productionTiming.finish();
			productionTiming.finish();
		}
		capture.add(rts::frame_timing::Logic, 100);
		for (std::size_t phase = 0; phase < sizeof(audioPhases) / sizeof(audioPhases[0]); ++phase)
		{
			rts::frame_timing::Scope timing(capture, audioPhases[phase]);
			timing.finish();
			timing.finish();
			// Exercise the production overload with the disabled capture selected,
			// without consuming the singleton used by later activation tests.
			rts::frame_timing::Scope productionTiming(audioPhases[phase]);
			productionTiming.finish();
			productionTiming.finish();
		}
		check(diagnosticThreadIdCalls == threadCallsBeforeScopes,
			"disabled hot-path scopes and add do not query thread identity");
		capture.endFrame(900);
		capture.endSession();
		check(!capture.isActive(), "disabled capture remains inactive");
		check(!capture.finalize().complete,
			"disabled capture cannot provide complete receipt evidence");
	}
	check(diagnosticClockCalls == before, "disabled renderer scopes and repeated finish make no clock queries");
	check(files(directory).empty(), "disabled capture creates no output");
}

void audioStages(const std::string& directory)
{
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", directory.c_str());
	{
		rts::frame_timing::Capture capture;
		capture.beginSession("headless");
		capture.beginFrame(0);
		const rts::frame_timing::Phase phases[] = {
			rts::frame_timing::AudioAssetResolve, rts::frame_timing::AudioVirtualRead,
			rts::frame_timing::AudioFfmpegProbe, rts::frame_timing::AudioStreamOpen,
			rts::frame_timing::AudioSampleLookup, rts::frame_timing::AudioSampleHit,
			rts::frame_timing::AudioSampleMiss, rts::frame_timing::AudioSampleFill,
			rts::frame_timing::AudioSampleFallback
		};
		for (std::size_t phase = 0; phase < sizeof(phases) / sizeof(phases[0]); ++phase)
		{
			rts::frame_timing::Scope timing(capture, phases[phase]);
			timing.finish();
			const unsigned int finishedAt = diagnosticClockCalls;
			timing.finish();
			check(diagnosticClockCalls == finishedAt, "audio timing finishes exactly once");
		}
		capture.endFrame(900);
		capture.endSession();
	}
	const std::vector<Row> data = rows(directory);
	const char *names[] = {
		"audio_asset_resolve", "audio_virtual_read", "audio_ffmpeg_probe", "audio_stream_open",
		"audio_sample_lookup", "audio_sample_hit", "audio_sample_miss", "audio_sample_fill",
		"audio_sample_uncached_fallback"
	};
	check(data.size() == 10, "frame plus all nine audio stages retain the CSV schema");
	if (data.size() == 10)
		for (std::size_t phase = 0; phase < sizeof(names) / sizeof(names[0]); ++phase)
			check(strcmp(data[phase + 1].phase, names[phase]) == 0 &&
				data[phase + 1].samples == 1, "audio stage name and invocation count");
}

void volumeParticleStages(const std::string& directory)
{
	const rts::frame_timing::Phase phases[] = {
		rts::frame_timing::RendererVolumeParticle,
		rts::frame_timing::RendererVolumeParticleTransform,
		rts::frame_timing::RendererVolumeParticleUpdateArrays,
		rts::frame_timing::RendererVolumeParticlePackSubmit
	};
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", NULL);
	const unsigned int disabledClockCalls = diagnosticClockCalls;
	{
		rts::frame_timing::Capture capture;
		capture.beginSession("headless");
		capture.beginFrame(0);
		rts::frame_timing::BindCapture captureBinding(capture);
		const unsigned int beforeScopes = diagnosticClockCalls;
		for (std::size_t phase = 0; phase < sizeof(phases) / sizeof(phases[0]); ++phase)
		{
			rts::frame_timing::Scope timing(phases[phase]);
			timing.finish();
			timing.finish();
		}
		check(diagnosticClockCalls == beforeScopes,
			"disabled production volume-particle scopes do not query the clock");
		capture.endFrame(900);
		capture.endSession();
	}
	check(diagnosticClockCalls == disabledClockCalls,
		"disabled volume-particle capture remains clock-free");
	check(files(directory).empty(), "disabled volume-particle scopes create no output");

	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", directory.c_str());
	{
		rts::frame_timing::Capture capture;
		capture.beginSession("headless");
		capture.beginFrame(0);
		rts::frame_timing::BindCapture captureBinding(capture);
		{
			rts::frame_timing::Scope timing(phases[0]);
			timing.finish();
			const unsigned int finishedAt = diagnosticClockCalls;
			timing.finish();
			check(diagnosticClockCalls == finishedAt,
				"volume-particle whole-call timing finishes exactly once");
		}
		for (int layer = 0; layer < 3; ++layer)
		{
			for (std::size_t phase = 1; phase < sizeof(phases) / sizeof(phases[0]); ++phase)
			{
				rts::frame_timing::Scope timing(phases[phase]);
				timing.finish();
				const unsigned int finishedAt = diagnosticClockCalls;
				timing.finish();
				check(diagnosticClockCalls == finishedAt,
					"volume-particle layer timing finishes exactly once");
			}
		}
		capture.endFrame(900);
		capture.endSession();
	}
	const std::vector<Row> data = rows(directory);
	const char *names[] = {
		"renderer_volume_particle", "renderer_volume_particle_transform",
		"renderer_volume_particle_update_arrays", "renderer_volume_particle_pack_submit"
	};
	const unsigned int samples[] = { 1, 3, 3, 3 };
	check(data.size() == 5, "frame plus four volume-particle phases retain the CSV schema");
	if (data.size() == 5)
		for (std::size_t phase = 0; phase < sizeof(names) / sizeof(names[0]); ++phase)
			check(strcmp(data[phase + 1].phase, names[phase]) == 0 &&
				data[phase + 1].samples == samples[phase],
				"volume-particle phase name and whole-call/layer counts");
}

void volumeShadowStages(const std::string& directory)
{
	const rts::frame_timing::Phase phases[] = {
		rts::frame_timing::RendererVolumeStaticDraw,
		rts::frame_timing::RendererVolumeDynamicDraw,
		rts::frame_timing::RendererVolumeDynamicUpload,
		rts::frame_timing::RendererVolumeDynamicCommands
	};
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", NULL);
	const unsigned int beforeDisabled = diagnosticClockCalls;
	{
		rts::frame_timing::Capture capture;
		rts::frame_timing::BindCapture binding(capture);
		capture.beginSession("headless");
		capture.beginFrame(0);
		for (std::size_t phase = 0; phase < sizeof(phases) / sizeof(phases[0]); ++phase)
		{
			rts::frame_timing::Scope timing(phases[phase]);
			timing.finish();
			timing.finish();
		}
		capture.endFrame(1);
		capture.endSession();
	}
	check(diagnosticClockCalls == beforeDisabled,
		"disabled production volume-shadow stages remain clock-free");
	check(files(directory).empty(), "disabled volume-shadow stages create no output");
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", directory.c_str());
	{
		rts::frame_timing::Capture capture;
		rts::frame_timing::BindCapture binding(capture);
		capture.beginSession("headless");
		capture.beginFrame(0);
		for (int pass = 0; pass < 2; ++pass)
		{
			rts::frame_timing::Scope timing(phases[0]);
			timing.finish();
			const unsigned int finishedAt = diagnosticClockCalls;
			timing.finish();
			check(diagnosticClockCalls == finishedAt, "static volume timing finishes once");
		}
		for (int attempt = 0; attempt < 3; ++attempt)
		{
			rts::frame_timing::Scope dynamicTiming(phases[1]);
			{
				rts::frame_timing::Scope uploadTiming(phases[2]);
				uploadTiming.finish();
				const unsigned int finishedAt = diagnosticClockCalls;
				uploadTiming.finish();
				check(diagnosticClockCalls == finishedAt, "dynamic upload timing finishes once");
			}
			// Model an admitted upload failure: no command phase follows.
			if (attempt < 2)
			{
				rts::frame_timing::Scope commandTiming(phases[3]);
				commandTiming.finish();
				const unsigned int finishedAt = diagnosticClockCalls;
				commandTiming.finish();
				check(diagnosticClockCalls == finishedAt, "dynamic command timing finishes once");
			}
			dynamicTiming.finish();
			const unsigned int finishedAt = diagnosticClockCalls;
			dynamicTiming.finish();
			check(diagnosticClockCalls == finishedAt, "dynamic volume timing finishes once");
		}
		capture.endFrame(900);
		capture.endSession();
	}
	const std::vector<Row> data = rows(directory);
	const char *names[] = { "renderer_volume_static_draw", "renderer_volume_dynamic_draw",
		"renderer_volume_dynamic_upload", "renderer_volume_dynamic_commands" };
	const unsigned int samples[] = { 2, 3, 3, 2 };
	check(data.size() == 5, "frame plus four volume-shadow stages retain the CSV schema");
	if (data.size() == 5)
		for (std::size_t phase = 0; phase < sizeof(names) / sizeof(names[0]); ++phase)
			check(strcmp(data[phase + 1].phase, names[phase]) == 0 &&
				data[phase + 1].samples == samples[phase],
				"volume-shadow stage name and admitted attempt counts");
}

void enabled(const std::string& directory, __int64 frequency)
{
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", directory.c_str());
	{
		rts::frame_timing::Capture capture;
		capture.beginSession("headless");
		capture.beginFrame(100);
		for (int i = 0; i < 19; ++i)
			capture.add(rts::frame_timing::Logic, frequency / 1000);
		capture.add(rts::frame_timing::Logic, frequency / 10);
		const rts::frame_timing::Phase simulationPhases[] = {
			rts::frame_timing::SimulationSnapshot,
			rts::frame_timing::SimulationSerial,
			rts::frame_timing::SimulationParallel,
			rts::frame_timing::SimulationWait,
			rts::frame_timing::SimulationReduce,
			rts::frame_timing::SimulationShadowCompare,
			rts::frame_timing::SimulationCommit,
			rts::frame_timing::CollisionAdmission,
			rts::frame_timing::CollisionLiveValidation,
			rts::frame_timing::CollisionExistingFilter,
			rts::frame_timing::CollisionCommitPrepare
		};
		for (std::size_t phase = 0; phase < sizeof(simulationPhases) / sizeof(simulationPhases[0]); ++phase)
			capture.add(simulationPhases[phase], frequency / 2000);
		capture.add(rts::frame_timing::WaterTrackTextureBind,
			frequency / 1000);
		for (int module = 0; module < 3; ++module)
			capture.add(rts::frame_timing::WaterTrackModuleRender,
				frequency / 2000);
		const rts::frame_timing::Phase instrumentedPhases[] = {
			rts::frame_timing::RendererConstantPack,
			rts::frame_timing::RendererConstantUpload,
			rts::frame_timing::RendererBufferUpload,
			rts::frame_timing::RendererDrawValidation,
			rts::frame_timing::RendererDrawSubmit,
			rts::frame_timing::RendererBufferShadow,
			rts::frame_timing::RendererSceneLights,
			rts::frame_timing::RendererProjectedShadows,
			rts::frame_timing::RendererVolumeShadows,
			rts::frame_timing::RendererSorting,
			rts::frame_timing::RendererParticles,
			rts::frame_timing::RendererSkinRender,
			rts::frame_timing::RendererCommandEnqueue,
			rts::frame_timing::RendererVolumePrepare,
			rts::frame_timing::RendererVolumeSubmit,
			rts::frame_timing::RendererProjectedTerrain,
			rts::frame_timing::RendererProjectedDecal,
			rts::frame_timing::RendererProjectedFlush,
			rts::frame_timing::RendererParticlePrepare,
			rts::frame_timing::RendererParticleSubmit,
			rts::frame_timing::RendererProjectedSceneMeshDrain,
			rts::frame_timing::RendererTextureOwnerDrain,
			rts::frame_timing::RendererTextureCopyPublication,
			rts::frame_timing::ClientDrawableSweep,
			rts::frame_timing::RendererWW3DSync,
			rts::frame_timing::RendererW3DViewUpdate,
			rts::frame_timing::RendererShroudSourceSync,
			rts::frame_timing::RendererSceneCustomizedRender,
			rts::frame_timing::RendererSceneFlush
		};
		for (std::size_t phase = 0; phase < sizeof(instrumentedPhases) / sizeof(instrumentedPhases[0]); ++phase)
		{
			unsigned int finishedAt = 0;
			{
				rts::frame_timing::Scope timing(capture, instrumentedPhases[phase]);
				timing.finish();
				finishedAt = diagnosticClockCalls;
				timing.finish();
				check(diagnosticClockCalls == finishedAt, "repeated finish does not query the clock");
			}
			check(diagnosticClockCalls == finishedAt, "destruction after finish does not query the clock");
		}
		capture.endFrame(1000); // Forces the headless periodic bucket without sleeping.
		std::vector<Row> data = rows(directory);
		check(data.size() == 44, "periodic flush writes existing phases and all twenty-nine renderer/client phases before session ends");
		if (data.size() == 44)
		{
			const Row& logic = data[1];
			check(strcmp(logic.phase, "logic") == 0 && logic.samples == 20, "logic sample count");
			check(logic.frames == 900 && logic.first == 100 && logic.last == 1000, "periodic frame range/count");
			check(logic.p95 > 0.0 && logic.p95 <= 1.1 && logic.p99 >= 99.0 && logic.p99 <= 100.1,
				"histogram percentile upper bounds retain the tail");
			check(logic.maximum >= 99.0 && logic.over33 == 1, "max and stall threshold counter");
			check(logic.total > 118.0 && logic.total < 120.0, "sample totals");
			const char *simulationNames[] = {
				"simulation_snapshot", "simulation_serial", "simulation_parallel", "simulation_wait",
				"simulation_reduce", "simulation_shadow_compare", "simulation_commit",
				"collision_admission", "collision_live_validation", "collision_existing_filter",
				"collision_commit_prepare"
			};
			for (std::size_t phase = 0; phase < sizeof(simulationNames) / sizeof(simulationNames[0]); ++phase)
			{
				check(strcmp(data[phase + 2].phase, simulationNames[phase]) == 0 &&
					data[phase + 2].samples == 1, "simulation phase name and sample count");
			}
			check(strcmp(data[13].phase, "water_track_texture_bind") == 0 &&
				data[13].samples == 1, "water track texture bind phase and sample count");
			check(strcmp(data[14].phase, "water_track_module_render") == 0 &&
				data[14].samples == 3, "water track module count and phase name");
			const char *instrumentedNames[] = {
				"renderer_constant_pack", "renderer_constant_upload", "renderer_buffer_upload",
				"renderer_draw_validation", "renderer_draw_submit", "renderer_buffer_shadow",
				"renderer_scene_lights", "renderer_projected_shadows", "renderer_volume_shadows",
				"renderer_sorting", "renderer_particles", "renderer_skin_render",
				"renderer_command_enqueue", "renderer_volume_prepare", "renderer_volume_submit",
				"renderer_projected_terrain", "renderer_projected_decal", "renderer_projected_flush",
				"renderer_particle_prepare", "renderer_particle_submit",
				"renderer_projected_scene_mesh_drain", "renderer_texture_owner_drain",
				"renderer_texture_copy_publication", "client_drawable_sweep",
				"renderer_ww3d_sync", "renderer_w3d_view_update", "renderer_shroud_source_sync",
				"renderer_scene_customized_render", "renderer_scene_flush"
			};
			for (std::size_t phase = 0; phase < sizeof(instrumentedNames) / sizeof(instrumentedNames[0]); ++phase)
				check(strcmp(data[phase + 15].phase, instrumentedNames[phase]) == 0 &&
					data[phase + 15].samples == 1, "instrumented phase names and finished scopes emit exactly one sample");
		}
		capture.beginFrame(1000);
		capture.endFrame(1005);
		capture.beginFrame(1005);
		capture.endFrame(0); // Game teardown can reset GameLogic before EndFrame.
		capture.endSession();
		data = rows(directory);
		check(data.size() == 45 && data.back().frames == 5 &&
			data.back().first == 1000 && data.back().last == 1005,
			"session end preserves the final pre-reset frame range");
		capture.beginSession("interactive");
		capture.beginFrame(0);
		capture.endFrame(1);
		// Destructor must retain this final partial bucket without endSession.
	}
	const std::vector<Row> data = rows(directory);
	check(data.size() == 46 && data.back().session == 2 && data.back().frames == 1 &&
		strcmp(data.back().mode, "interactive") == 0, "destructor/session reset retains only new frame counts");
}

void publishedSingletonGate(const std::string& directory)
{
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", directory.c_str());
	rts::frame_timing::Capture& capture = rts::frame_timing::Capture::instance();
	check(!rts::frame_timing::IsActive(), "published singleton is inactive before its frame");
	capture.beginSession("headless");
	capture.beginFrame(0);
	check(rts::frame_timing::IsActive(), "producer frame activates the published singleton gate");
	capture.add(rts::frame_timing::Logic, 100);
	capture.endFrame(900);
	check(!rts::frame_timing::IsActive(), "ending the producer frame clears the singleton gate");
	capture.endSession();
	const rts::frame_timing::FinalizedCapture final = capture.finalize();
	check(final.complete, "published singleton gate retains complete frame evidence");
	const std::vector<Row> data = rows(directory);
	check(data.size() == 2 && strcmp(data[0].phase, "frame") == 0 &&
		strcmp(data[1].phase, "logic") == 0,
		"published singleton retains only the ordinary frame and logic rows");
}

void bounded(const std::string& directory)
{
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", directory.c_str());
	{
		rts::frame_timing::Capture capture;
		capture.beginSession("headless");
		for (unsigned int i = 0; i < 16400; ++i)
		{
			capture.beginFrame(i * 900);
			capture.endFrame((i + 1) * 900);
		}
		check(!capture.isActive(), "row limit leaves capture inactive");
		const rts::frame_timing::FinalizedCapture final = capture.finalize();
		check(final.closed && final.truncated && !final.complete,
			"row-limited capture is closed but cannot qualify as complete evidence");
	}
	check(rows(directory).size() == 16384, "capture stops at the fixed row bound");
}

void finalized(const std::string& directory)
{
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", directory.c_str());
	rts::frame_timing::Capture capture;
	capture.beginSession("headless");
	capture.beginFrame(0);
	capture.endFrame(1);
	capture.beginFrame(1);
	capture.endFrame(2);
	capture.beginFrame(2);
	capture.endFrame(0);
	capture.endSession();
	const rts::frame_timing::FinalizedCapture final = capture.finalize();
	const std::vector<std::string> paths = files(directory);
	check(paths.size() == 1 && final.path == paths[0],
		"finalization identifies the exact producer-owned file");
	check(final.closed && final.writeSucceeded && !final.truncated && final.complete,
		"complete finalization proves successful file close");
	check(final.sessionCount == 1 && final.frameSamples == 3 &&
		final.firstFrame == 0 && final.lastFrame == 2,
		"finalization retains pre-reset frame coverage");
	HANDLE exclusive = CreateFileA(final.path.c_str(), GENERIC_READ | GENERIC_WRITE,
		0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
	check(exclusive != INVALID_HANDLE_VALUE,
		"receipt file is physically closed, not merely flushed");
	if (exclusive != INVALID_HANDLE_VALUE) CloseHandle(exclusive);
	capture.beginSession("headless");
	capture.beginFrame(100);
	capture.endFrame(101);
	const rts::frame_timing::FinalizedCapture again = capture.finalize();
	check(again.path == final.path && again.frameSamples == 3 && again.complete,
		"finalization is idempotent and prevents later session writes");
}

void incomplete(const std::string& directory)
{
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", directory.c_str());
	rts::frame_timing::Capture capture;
	capture.beginSession("headless");
	capture.beginFrame(0);
	capture.endFrame(1);
	capture.beginFrame(1);
	capture.endSession();
	const rts::frame_timing::FinalizedCapture final = capture.finalize();
	check(final.closed && final.writeSucceeded && !final.complete,
		"unfinished frame fails coverage despite a successful close");
}
}

int main()
{
	// CTest's working directory is the build tree, never the live game profile.
	char relative[80], absolute[MAX_PATH];
	_snprintf(relative, sizeof(relative), "FrameTimingDiagnosticsTest-%lu-%lu", GetCurrentProcessId(), GetTickCount());
	const DWORD pathLength = GetFullPathNameA(relative, sizeof(absolute), absolute, NULL);
	if (pathLength == 0 || pathLength >= sizeof(absolute))
		return 1;
	const std::string root = absolute;
	if (!CreateDirectoryA(root.c_str(), NULL))
		return 1; // Never reuse or remove a directory owned by another run.
	const std::string disabledDir = root + "\\disabled", enabledDir = root + "\\enabled", boundedDir = root + "\\bounded";
	const std::string finalizedDir = root + "\\finalized", incompleteDir = root + "\\incomplete";
	const std::string singletonDir = root + "\\singleton-gate";
	const std::string audioDir = root + "\\audio-stages";
	const std::string volumeParticleDir = root + "\\volume-particle-stages";
	const std::string volumeShadowDir = root + "\\volume-shadow-stages";
	check(CreateDirectoryA(disabledDir.c_str(), NULL) != FALSE, "create disabled case");
	check(CreateDirectoryA(enabledDir.c_str(), NULL) != FALSE, "create enabled case");
	check(CreateDirectoryA(boundedDir.c_str(), NULL) != FALSE, "create bounded case");
	check(CreateDirectoryA(finalizedDir.c_str(), NULL) != FALSE, "create finalized case");
	check(CreateDirectoryA(incompleteDir.c_str(), NULL) != FALSE, "create incomplete case");
	check(CreateDirectoryA(singletonDir.c_str(), NULL) != FALSE, "create singleton gate case");
	check(CreateDirectoryA(audioDir.c_str(), NULL) != FALSE, "create audio stages case");
	check(CreateDirectoryA(volumeParticleDir.c_str(), NULL) != FALSE, "create volume-particle stages case");
	check(CreateDirectoryA(volumeShadowDir.c_str(), NULL) != FALSE, "create volume-shadow stages case");
	LARGE_INTEGER frequency;
	if (!QueryPerformanceFrequency(&frequency) || frequency.QuadPart <= 0)
		return 1;
	inactiveSingleton(disabledDir);
	disabled(disabledDir);
	enabled(enabledDir, frequency.QuadPart);
	audioStages(audioDir);
	volumeParticleStages(volumeParticleDir);
	volumeShadowStages(volumeShadowDir);
	publishedSingletonGate(singletonDir);
	bounded(boundedDir);
	finalized(finalizedDir);
	incomplete(incompleteDir);
	SetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", NULL);
#if defined(_WIN64)
	producerOnly(root, disabledDir, enabledDir);
#endif
	removeCase(disabledDir);
	removeCase(enabledDir);
	removeCase(boundedDir);
	removeCase(finalizedDir);
	removeCase(incompleteDir);
	removeCase(singletonDir);
	removeCase(audioDir);
	removeCase(volumeParticleDir);
	removeCase(volumeShadowDir);
	check(RemoveDirectoryA(root.c_str()) != FALSE, "remove empty test root");
	return failures ? 1 : 0;
}
