// Recording-driver proof of the production Present clock/capture path, not FPS.
#include "../../Libraries/Source/Renderer/PresentFrameTiming.h"
#include "../../Libraries/Source/Renderer/OffscreenBenchmarkCapture.h"
#include "../../Libraries/Include/Renderer/BenchmarkFrameIntegrity.h"
#include <vector>
#include <string>
#include <thread>

namespace
{
using namespace rts::render::detail;
int Check(bool condition, const char *message)
{
	if (!condition) fprintf(stderr, "FAIL: %s\n", message);
	return condition ? 0 : 1;
}
struct RecordingQuery { explicit RecordingQuery(bool disjoint) : disjoint(disjoint), value(0) {} bool disjoint; uint64_t value; };
struct State
{
	State() : clocks(0), frequencies(0), creates(0), releases(0), reads(0), tick(100), stamp(100),
		ready(false), failCreate(false) {}
	~State() { for (size_t index = 0; index < queries.size(); ++index) delete queries[index]; }
	unsigned int clocks, frequencies, creates, releases, reads;
	uint64_t tick, stamp;
	bool ready, failCreate;
	std::vector<RecordingQuery *> queries;
};
struct Driver
{
	typedef RecordingQuery Query;
	Driver(State *state = 0) : state(state) {}
	uint64_t clock() { ++state->clocks; return state->tick += 50; }
	uint64_t cpuFrequency() { ++state->frequencies; return 1000; }
	uint32_t ownerTick() { return 123; }
	bool create(bool disjoint, Query **query)
	{
		++state->creates;
		if (state->failCreate) { *query = 0; return false; }
		*query = new Query(disjoint); state->queries.push_back(*query); return true;
	}
	void release(Query *) { ++state->releases; }
	void begin(Query *) {}
	void end(Query *query) { query->value = state->stamp; state->stamp += 100; }
	GpuTimingRead readDisjoint(Query *, uint64_t& frequency, bool& disjoint)
	{ ++state->reads; frequency = 1000; disjoint = false; return state->ready ? GpuTimingReady : GpuTimingNotReady; }
	GpuTimingRead readTimestamp(Query *query, uint64_t& value)
	{ ++state->reads; value = query->value; return state->ready ? GpuTimingReady : GpuTimingNotReady; }
	GpuTimingDeviceInfo deviceInfo() { GpuTimingDeviceInfo info; info.identityValid = true; return info; }
	State *state;
};
typedef GpuTimingCapture<Driver> Gpu;
typedef PresentTimingCapture<Driver> Present;
void ActualPresent(Gpu& gpu, Present& present, long result = 0)
{
	GpuTimingFrameInfo info;
	gpu.beforeResolve(info); gpu.afterResolve(); gpu.beforePresent();
	const uint64_t start = BeginPresentTiming(gpu, present);
	EndPresentTiming(gpu, present, start, result, 0, 0, 1920, 1080);
}
int ClockModesAndOutcomes()
{
	int result = 0;
	for (unsigned int mode = 0; mode < 4; ++mode)
	{
		State state; Gpu gpu; Present present;
		if (mode & 1) { gpu.enable(); gpu.attach(Driver(&state)); }
		if (mode & 2) { present.enable(Driver(&state), 7, 11, 13); present.attachDevice(); }
		const unsigned int clocks = state.clocks, frequencies = state.frequencies;
		gpu.begin(GpuTimingFrameInfo()); present.beginFrame(); ActualPresent(gpu, present);
		result |= Check(state.clocks - clocks == (mode ? 2U : 0U) &&
			state.frequencies - frequencies == (mode ? 1U : 0U), "off/GPU/Present/both preserve exact clock call budgets");
		result |= Check(present.counters().calls == ((mode & 2) ? 1U : 0U), "only opted-in actual calls create Present events");
		if (mode & 2)
		{
			const PresentTimingRecord& row = present.record(0);
			result |= Check(row.epoch == 1 && row.frame == 1 && row.ordinal == 1 && row.result == 0 &&
				row.end - row.start == 50 && row.frequency == 1000 && row.width == 1920 && row.height == 1080 &&
				present.owner().session == 7 && present.owner().process == 11 && present.owner().thread == 13,
				"event retains precise clocks, native result, frame and owner metadata");
			if (mode & 1)
				result |= Check(gpu.record(0).presentStartQpc == row.start && gpu.record(0).presentEndQpc == row.end &&
					gpu.record(0).cpuQpcFrequency == row.frequency && gpu.record(0).cpuPresentMs == 50.0,
					"combined captures use identical existing clock values");
		}
		if (mode == 0) result |= Check(state.creates == 0 && gpu.recordCount() == 0 && !present.enabled(),
			"off/off allocates no records/queries and performs no clock calls");
	}
	State state; Gpu gpu; Present present; gpu.enable(); gpu.attach(Driver(&state));
	present.enable(Driver(&state), 1, 2, 3); present.attachDevice();
	gpu.begin(GpuTimingFrameInfo());
	present.beginFrame(); ActualPresent(gpu, present, S_OK); gpu.failPresentation(DXGI_ERROR_DEVICE_REMOVED);
	result |= Check(gpu.record(0).presentResult == DXGI_ERROR_DEVICE_REMOVED && present.record(0).result == S_OK,
		"post-call device failure cannot rewrite raw native Present result");
#if defined(_WIN64)
	rts::render::BenchmarkFrameIntegrity removed;
	removed.admitted(true);
	removed.completedPresent(present.record(0).result, gpu.record(0).presentResult);
	result |= Check(removed.terminal == 1 && removed.successful == 0 && !removed.valid(),
		"device removal after S_OK terminates the frame without qualifying the benchmark");
#endif
	present.beginFrame(); ActualPresent(gpu, present, DXGI_STATUS_OCCLUDED);
	present.beginFrame(); ActualPresent(gpu, present, -1);
	result |= Check(present.record(0).result == 0 && present.record(1).result == DXGI_STATUS_OCCLUDED &&
		present.record(2).result == -1 && present.counters().succeeded == 1 && present.counters().positive == 1 &&
		present.counters().failed == 1 && strcmp(PresentTimingResultName(DXGI_STATUS_OCCLUDED), "occluded") == 0,
		"raw S_OK, occluded and failed native calls remain independent outcomes");
	present.attachDevice(); present.beginFrame(); ActualPresent(gpu, present);
	result |= Check(present.record(3).epoch == 2 && present.record(3).frame == 1 && present.record(3).ordinal == 4,
		"device recreation resets frame ordinal, not owner-session Present ordinal");
	present.reset();
	result |= Check(!present.enabled() && present.counters().calls == 0 && present.owner().session == 0,
		"normal reset clears records, counters and previous owner metadata");
	present.enable(Driver(&state), 2, 2, 3); present.attachDevice(); present.beginFrame(); ActualPresent(gpu, present);
	return result | Check(present.record(0).epoch == 1 && present.record(0).ordinal == 1 && present.owner().session == 2,
		"next owner session starts clean");
}
int IndependentQueryCoverage()
{
	int result = 0;
	State state; Gpu gpu; Present present;
	gpu.enable(); gpu.attach(Driver(&state)); present.enable(Driver(&state), 1, 2, 3); present.attachDevice();
	for (unsigned int index = 0; index < Gpu::SlotCount; ++index)
	{
		gpu.begin(GpuTimingFrameInfo()); present.beginFrame();
		gpu.cancel(GpuTimingUnpresented);
	}
	result |= Check(present.counters().calls == 0 && gpu.counters().pending == Gpu::SlotCount,
		"pending unpresented query intervals never become Present events");
	gpu.begin(GpuTimingFrameInfo()); present.beginFrame();
	const unsigned int clocks = state.clocks, frequencies = state.frequencies;
	ActualPresent(gpu, present);
	result |= Check(gpu.counters().skippedFull == 1 && gpu.recordCount() == Gpu::SlotCount &&
		present.counters().calls == 1 && present.record(0).frame == Gpu::SlotCount + 1 &&
		state.clocks - clocks == 2 && state.frequencies - frequencies == 1,
		"native Present after query-slot skip is independently retained with two clocks");
	State failed; failed.failCreate = true; Gpu unavailable; Present independent;
	unavailable.enable(); unavailable.attach(Driver(&failed)); independent.enable(Driver(&failed), 1, 2, 3);
	independent.attachDevice(); unavailable.begin(GpuTimingFrameInfo()); independent.beginFrame();
	ActualPresent(unavailable, independent);
	result |= Check(unavailable.counters().allocationFailures == 1 && unavailable.counters().skippedUnavailable == 1 &&
		independent.counters().calls == 1 && independent.record(0).frequency == 1000,
		"query allocation failure cannot disable independent Present clocks");
	State ready; ready.ready = true; Gpu capped; Present afterCap;
	capped.enable(); capped.attach(Driver(&ready));
	for (unsigned int index = 0; index < Gpu::RecordCapacity; ++index)
	{ capped.begin(GpuTimingFrameInfo()); ActualPresent(capped, afterCap); }
	afterCap.enable(Driver(&ready), 1, 2, 3); afterCap.attachDevice();
	capped.begin(GpuTimingFrameInfo()); afterCap.beginFrame(); ActualPresent(capped, afterCap);
	return result | Check(capped.counters().skippedCap == 1 && afterCap.counters().calls == 1 &&
		afterCap.record(0).end > afterCap.record(0).start, "GPU record cap does not cap Present events");
}
struct Output
{
	enum Failure { None, Open, Header, Frame, Summary, Stream, Flush, Close, Publish };
	explicit Output(Failure failure) : failure(failure), closes(0), publishes(0), frames(0), footer(false) {}
	bool open() { return failure != Open; }
	bool header() { return failure != Header; }
	bool frame(const PresentTimingRecord&) { ++frames; return failure != Frame; }
	bool summary(const char *name, uint64_t) { if (strcmp(name, "export_end") == 0) footer = true; return failure != Summary; }
	bool healthy() { return failure != Stream; }
	bool flush() { return failure != Flush; }
	bool close() { ++closes; return failure != Close; }
	bool publish() { ++publishes; return failure != Publish; }
	Failure failure;
	unsigned int closes, publishes, frames;
	bool footer;
};
int BoundsAndExport()
{
	State state; Present present; present.enable(Driver(&state), 1, 2, 3); present.attachDevice();
	for (unsigned int index = 0; index < Present::Capacity + 3; ++index)
	{ present.beginFrame(); present.record(100, 100, 1000, 0, 0, 0, 1920, 1080); }
	int result = Check(present.counters().retained == Present::Capacity && present.counters().dropped == 3 &&
		present.counters().calls == Present::Capacity + 3 && present.counters().succeeded == Present::Capacity + 3 &&
		present.record(Present::Capacity - 1).ordinal == Present::Capacity && present.counters().invalidClocks == 0,
		"bounded prefix never overwrites, total counters continue and equal positive ticks are valid");
	present.record(0, 50, 1000, 0, 0, 0, 1, 1); present.record(100, 0, 1000, 0, 0, 0, 1, 1);
	present.record(100, 50, 1000, 0, 0, 0, 1, 1); present.record(100, 150, 0, 0, 0, 0, 1, 1);
	result |= Check(present.counters().invalidClocks == 4, "invalid clocks remain counted even after event capacity");
	unsigned int columns = 1;
	for (const char *cursor = PresentTimingCsvHeader(); *cursor; ++cursor) if (*cursor == ',') ++columns;
	result |= Check(columns == 18 && columns == PresentTimingCsvColumns &&
		strstr(PresentTimingCsvHeader(), ",status,count\n") != 0, "production Present schema has exact columns and final count");
	for (unsigned int failure = Output::None; failure <= Output::Publish; ++failure)
	{
		State sample; Present capture; capture.enable(Driver(&sample), 1, 2, 3); capture.attachDevice();
		capture.record(100, 150, 1000, 0, 0, 0, 1920, 1080);
		Output output(static_cast<Output::Failure>(failure));
		result |= Check(ExportPresentTimingCapture(capture, output) == (failure == Output::None) && output.closes == 1 &&
			capture.counters().ioFailures == (failure == Output::None ? 0U : 1U), "production exporter checks every stage without rendering failure");
		result |= Check(output.publishes == (failure == Output::None || failure == Output::Publish ? 1U : 0U),
			"publication follows successful body, flush and close only");
	}
	return result;
}

class Environment
{
public:
	explicit Environment(const wchar_t *variable) : name(variable)
	{
		const DWORD count = GetEnvironmentVariableW(name, 0, 0);
		if (count)
		{
			std::vector<wchar_t> value(count);
			GetEnvironmentVariableW(name, &value[0], count);
			saved = &value[0];
		}
		SetEnvironmentVariableW(name, 0);
	}
	~Environment() { SetEnvironmentVariableW(name, saved.empty() ? 0 : saved.c_str()); }
	const wchar_t *name;
	std::wstring saved;
};
int OffscreenReadbackWait()
{
	ULONGLONG now = 7;
	int attempts = 0;
	auto clock = [&] { return now; };
	auto advance = [&] { ++now; };
	const HRESULT busy = DXGI_ERROR_WAS_STILL_DRAWING;
	HRESULT hr = MapOffscreenReadback([&] { return ++attempts < 3 ? busy : S_OK; }, clock, advance, 5);
	int result = Check(hr == S_OK && now == 9 && attempts == 3, "busy readback recovers before deadline");
	attempts = 0;
	hr = MapOffscreenReadback([&] { ++attempts; return DXGI_ERROR_DEVICE_REMOVED; }, clock, advance, 5);
	result |= Check(hr == DXGI_ERROR_DEVICE_REMOVED && now == 9 && attempts == 1,
		"readback preserves permanent failure without a retry");
	attempts = 0;
	hr = MapOffscreenReadback([&] { ++attempts; return busy; }, clock, advance, 5);
	return result | Check(hr == HRESULT_FROM_WIN32(WAIT_TIMEOUT) && now == 14 && attempts == 5,
		"busy readback stops at deadline");
}

int StrictOffscreenOptIn()
{
	const wchar_t *name = L"GGC_BENCHMARK_OFFSCREEN";
	const wchar_t *capture = L"GGC_BENCHMARK_OFFSCREEN_CAPTURE";
	const wchar_t *logic = L"GGC_BENCHMARK_OFFSCREEN_CAPTURE_LOGIC";
	const wchar_t *frame = L"GGC_BENCHMARK_OFFSCREEN_CAPTURE_FRAME";
	using rts::render::IsValidOffscreenBenchmarkSelection;
	int result = 0;
	const wchar_t *disabled[] = { nullptr, L"0" };
	for (const wchar_t *mode : disabled)
	{
		Environment environment(name), captureEnvironment(capture), logicEnvironment(logic), frameEnvironment(frame);
		result |= Check((!mode || SetEnvironmentVariableW(name, mode)) &&
			!rts::render::IsOffscreenBenchmarkRequested() && IsValidOffscreenBenchmarkSelection(),
			"ordinary startup accepts a missing or disabled master flag");
		result |= Check(SetEnvironmentVariableW(capture, L"1") &&
			!rts::render::IsOffscreenBenchmarkCaptureRequested() && !IsValidOffscreenBenchmarkSelection(),
			"capture alone cannot activate offscreen mode or start a visible run");
		result |= Check(SetEnvironmentVariableW(frame, L"425") && !IsValidOffscreenBenchmarkSelection(),
			"capture with a selected frame still requires offscreen mode");
		result |= Check(SetEnvironmentVariableW(capture, 0) && !IsValidOffscreenBenchmarkSelection() &&
			SetEnvironmentVariableW(frame, L"") && !IsValidOffscreenBenchmarkSelection(),
			"any capture frame requires offscreen mode");
		result |= Check(SetEnvironmentVariableW(frame, 0) && SetEnvironmentVariableW(logic, L"1") &&
			!IsValidOffscreenBenchmarkSelection(), "logic capture alone cannot start a visible run");
		result |= Check(SetEnvironmentVariableW(logic, L"01") && !IsValidOffscreenBenchmarkSelection(),
			"invalid logic capture cannot start a visible run");
		result |= Check(SetEnvironmentVariableW(logic, L"0") && IsValidOffscreenBenchmarkSelection(),
			"disabled logic capture permits ordinary startup");
		result |= Check(SetEnvironmentVariableW(capture, L"01") && !IsValidOffscreenBenchmarkSelection(),
			"invalid capture cannot start a visible run");
		result |= Check(SetEnvironmentVariableW(capture, L"0") && IsValidOffscreenBenchmarkSelection() &&
			SetEnvironmentVariableW(logic, 0) && IsValidOffscreenBenchmarkSelection(),
			"explicitly disabled capture flags permit ordinary startup");
	}
	Environment environment(name), captureEnvironment(capture), logicEnvironment(logic), frameEnvironment(frame);
	const wchar_t *invalid[] = { L"", L"true", L"01", L"1 ", L" 1", L"11" };
	for (const wchar_t *value : invalid)
	{
		result |= Check(SetEnvironmentVariableW(name, value) && !rts::render::IsOffscreenBenchmarkRequested(),
			"offscreen requires the exact value 1");
		result |= Check(!IsValidOffscreenBenchmarkSelection(), "an invalid mode must fail before opening a window");
	}
	result |= Check(SetEnvironmentVariableW(name, L"1") && rts::render::IsOffscreenBenchmarkRequested() &&
		IsValidOffscreenBenchmarkSelection(), "offscreen timing needs only the master flag");
	result |= Check(SetEnvironmentVariableW(logic, L"1") && !IsValidOffscreenBenchmarkSelection() &&
		SetEnvironmentVariableW(logic, 0), "logic capture requires an enabled capture");
	result |= Check(SetEnvironmentVariableW(capture, L"1") &&
		rts::render::IsOffscreenBenchmarkCaptureRequested(), "two exact opt-ins enable the diagnostic capture lane");
	result |= Check(!IsValidOffscreenBenchmarkSelection(), "capture requires a selected frame");
	result |= Check(SetEnvironmentVariableW(frame, L"425") && IsValidOffscreenBenchmarkSelection() &&
		SetEnvironmentVariableW(logic, L"1") && IsValidOffscreenBenchmarkSelection(),
		"explicit ordinal and logic captures are valid selections");
	result |= Check(SetEnvironmentVariableW(logic, L"1 ") && !IsValidOffscreenBenchmarkSelection(),
		"malformed logic capture cannot silently select an ordinal");
	result |= Check(SetEnvironmentVariableW(logic, 0) && SetEnvironmentVariableW(capture, L"0") &&
		!IsValidOffscreenBenchmarkSelection(), "orphan capture frame is invalid");
	result |= Check(SetEnvironmentVariableW(frame, 0) && IsValidOffscreenBenchmarkSelection() &&
		SetEnvironmentVariableW(capture, L"01") && !IsValidOffscreenBenchmarkSelection(),
		"malformed capture cannot silently select a timing run");
	return result | Check(SetEnvironmentVariableW(capture, L"0") && IsValidOffscreenBenchmarkSelection() &&
		rts::render::IsOffscreenBenchmarkRequested() && !rts::render::IsOffscreenBenchmarkCaptureRequested(),
		"regular offscreen measurement requires no capture opt-in");
}
int OffscreenImage(const wchar_t *directory)
{
	const wchar_t *name = L"GGC_BENCHMARK_OFFSCREEN_CAPTURE_FRAME";
	const wchar_t *logicName = L"GGC_BENCHMARK_OFFSCREEN_CAPTURE_LOGIC";
	Environment environment(name), logicEnvironment(logicName);
	OffscreenBenchmarkCapture image;
	int result = Check(!image.configure(), "offscreen diagnostic requires an explicit selected frame");
	const wchar_t *invalid[] = { L"0", L"-1", L"1.0", L"1 ", L" 1", L"18446744073709551616" };
	for (const wchar_t *value : invalid)
	{
		result |= Check(SetEnvironmentVariableW(name, value) && !image.configure(),
			"capture ordinal must be a positive unsigned integer without overflow");
	}
	if (!SetEnvironmentVariableW(name, L"73") || !image.configure() || image.frameOrdinal() != 73)
		return result | Check(false, "capture selects the exact requested frame ordinal");
	result |= Check(!image.matches(72) && image.matches(73), "ordinary capture selects an absolute submission");
#if defined(_WIN64)
	OffscreenBenchmarkCapture logic;
	result |= Check(SetEnvironmentVariableW(logicName, L"1") && logic.configure(),
		"battle capture accepts a simulation tick");
	rts::render::BenchmarkCapture().select(0, 72);
	rts::render::BenchmarkCapture().select(72, 845);
	result |= Check(!logic.matches(73) && !logic.matches(846), "ignore loading and earlier ticks");
	rts::render::BenchmarkCapture().select(73, 846);
	rts::render::BenchmarkCapture().select(73, 847);
	result |= Check(logic.matches(847) && !logic.matches(848), "capture first visible frame on selected tick");
	result |= Check(SetEnvironmentVariableW(name, L"4294967296") && !logic.configure(),
		"reject a logic tick beyond the game clock");
#endif
	const unsigned int width = rts::render::OffscreenBenchmarkWidth;
	const unsigned int height = rts::render::OffscreenBenchmarkHeight;
	std::vector<unsigned char> pixels(width * height * 4);
	pixels.front() = 27;
	pixels.back() = 81;
	if (!image.write(&pixels[0], width, height))
		return result | Check(false, "successfully publish diagnostic BMP");

	wchar_t path[MAX_PATH];
	_snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%ls\\offscreen-frame-%lu-73.bmp", directory, GetCurrentProcessId());
	result |= Check(!image.write(&pixels[0], width, height), "diagnostic image publication never replaces evidence");
	FILE *file = _wfopen(path, L"rb");
	if (file)
	{
		BITMAPFILEHEADER header = {};
		BITMAPINFOHEADER info = {};
		result |= Check(fread(&header, sizeof(header), 1, file) == 1 && fread(&info, sizeof(info), 1, file) == 1 &&
			header.bfType == 0x4D42 && header.bfOffBits == sizeof(header) + sizeof(info) &&
			header.bfSize == header.bfOffBits + pixels.size() && info.biWidth == static_cast<LONG>(width) &&
			info.biHeight == -static_cast<LONG>(height) && info.biBitCount == 32 && info.biSizeImage == pixels.size(),
			"diagnostic BMP retains 1920x1080 BGRA storage and top-down row order");
		result |= Check(fgetc(file) == pixels.front() && fseek(file, -1, SEEK_END) == 0 &&
			fgetc(file) == pixels.back() && fgetc(file) == EOF && !ferror(file),
			"diagnostic BMP stores the first and final pixel bytes");
		fclose(file);
	}
	else result |= Check(false, "diagnostic image is readable");
	return result | Check(DeleteFileW(path) != FALSE, "exact task-owned diagnostic BMP removed");
}
int OffscreenConfigurationAndCsv(const wchar_t *directory)
{
	D3D11PresentFrameTiming capture;
	int result = Check(capture.attachDevice(true) && capture.enabled(), "offscreen requires capture on device attachment");
	result |= Check(!capture.attachDevice(), "an offscreen owner cannot switch to native Present within a session");
	const uint64_t submitted = capture.clock(), frequency = capture.cpuFrequency();
	capture.record(submitted, submitted, frequency, 0, 1, 2, 1920, 1080);
	capture.recordOffscreenCompletion(1, submitted, capture.clock(), frequency, 0, 1920, 1080);
	capture.recordOffscreenCompletion(2, submitted, capture.clock(), frequency, E_FAIL, 1920, 1080);
	result |= Check(capture.writeOnShutdown(), "owner publishes offscreen completion CSV at shutdown");

	wchar_t pattern[MAX_PATH];
	_snwprintf_s(pattern, MAX_PATH, _TRUNCATE, L"%ls\\present-frame-timing-*.csv*", directory);
	WIN32_FIND_DATAW found;
	HANDLE files = FindFirstFileW(pattern, &found);
	result |= Check(files == INVALID_HANDLE_VALUE, "offscreen session publishes no Present rows or native Present CSV");
	if (files != INVALID_HANDLE_VALUE) FindClose(files);
	_snwprintf_s(pattern, MAX_PATH, _TRUNCATE, L"%ls\\offscreen-frame-timing-*.csv*", directory);
	files = FindFirstFileW(pattern, &found);
	if (files == INVALID_HANDLE_VALUE) return result | Check(false, "offscreen session publishes an independent capture");
	wchar_t path[MAX_PATH];
	_snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%ls\\%ls", directory, found.cFileName);
	result |= Check(wcsstr(found.cFileName, L".pending") == 0 && !FindNextFileW(files, &found),
		"one complete offscreen report is published");
	FindClose(files);

	FILE *file = _wfopen(path, L"rb");
	if (file)
	{
		char line[1000];
		result |= Check(fgets(line, sizeof(line), file) && strcmp(line, OffscreenTimingCsvHeader()) == 0,
			"offscreen schema identifies submission and completion clocks");
		unsigned int events = 0, summaries = 0;
		bool success = false, failure = false, footer = false;
		while (fgets(line, sizeof(line), file))
		{
			unsigned int fields = 1;
			for (const char *p = line; *p; ++p) if (*p == ',') ++fields;
			result |= Check(fields == OffscreenTimingCsvColumns, "offscreen rows have the published field count");
			if (strncmp(line, "offscreen_complete,", 19) == 0)
			{
				++events;
				unsigned long long epoch, frame, ordinal, start, end, rate;
				unsigned int width, height;
				long hr;
				const int parsed = sscanf(line, "offscreen_complete,%*llu,%*lu,%*lu,%*llu,%llu,%llu,%llu,%llu,%llu,%llu,%ld,%u,%u",
					&epoch, &frame, &ordinal, &start, &end, &rate, &hr, &width, &height);
				result |= Check(parsed == 9 && epoch == 1 && frame == events && ordinal == events &&
					start == submitted && end >= start && rate == frequency && width == 1920 && height == 1080 &&
					hr == (events == 1 ? S_OK : E_FAIL), "delayed completion retains the original frame and result");
			}
			else if (strncmp(line, "summary,", 8) == 0)
			{
				++summaries;
				success |= strstr(line, ",s_ok,1\n") != 0;
				failure |= strstr(line, ",failed,1\n") != 0;
				footer |= strstr(line, ",export_end,2\n") != 0;
			}
		}
		result |= Check(events == 2 && summaries == 10 && success && failure && footer && !ferror(file),
			"offscreen summary retains the success, failure, and complete publication counts");
		fclose(file);
	}
	else result |= Check(false, "offscreen report is readable");
	return result | Check(DeleteFileW(path) != FALSE, "exact task-owned offscreen file removed");
}
int NativeConfigurationAndCsv()
{
	Environment environment(L"RTS_PRESENT_FRAME_TIMING_DIR");
	D3D11PresentFrameTiming off; off.attachDevice(); off.beginFrame(); off.writeOnShutdown();
	int result = Check(!off.enabled(), "production wrapper is off with no opt-in");
	D3D11PresentFrameTiming offscreen;
	result |= Check(!offscreen.attachDevice(true) && !offscreen.writeOnShutdown(),
		"offscreen fails configuration without an output directory");
	SetEnvironmentVariableW(L"RTS_PRESENT_FRAME_TIMING_DIR", L"relative-present-directory");
	D3D11PresentFrameTiming relative; relative.attachDevice();
	result |= Check(!relative.enabled(), "production configuration rejects relative directories");
	wchar_t temp[MAX_PATH], leaf[MAX_PATH], absolute[MAX_PATH];
	const DWORD length = GetTempPathW(MAX_PATH, temp);
	if (!length || length >= MAX_PATH || _snwprintf_s(leaf, MAX_PATH, _TRUNCATE,
		L"%lspresent-frame-timing-test-%lu-%llu", temp, GetCurrentProcessId(), static_cast<unsigned long long>(GetTickCount64())) < 0)
		return result | Check(false, "bounded task-temp leaf resolved");
	const DWORD absoluteLength = GetFullPathNameW(leaf, MAX_PATH, absolute, 0);
	if (!absoluteLength || absoluteLength >= MAX_PATH || !CreateDirectoryW(absolute, 0))
		return result | Check(false, "unique task-temp directory created");
	SetEnvironmentVariableW(L"RTS_PRESENT_FRAME_TIMING_DIR", absolute);
	D3D11PresentFrameTiming capture;
	// Reuse the production wrapper, not manually assigned recording-driver IDs.
	for (unsigned long long expectedSession = 1; expectedSession <= 2; ++expectedSession)
	{
	capture.attachDevice(); capture.beginFrame();
	Gpu gpu;
	const uint64_t start = BeginPresentTiming(gpu, capture);
	EndPresentTiming(gpu, capture, start, 0, 0, 0, 1920, 1080);
	wchar_t pattern[MAX_PATH]; _snwprintf_s(pattern, MAX_PATH, _TRUNCATE, L"%ls\\present-frame-timing-*.csv*", absolute);
	WIN32_FIND_DATAW found;
	HANDLE files = FindFirstFileW(pattern, &found);
	result |= Check(files == INVALID_HANDLE_VALUE, "native recording performs no hot file I/O");
	if (files != INVALID_HANDLE_VALUE) FindClose(files);
	std::thread foreign([&capture] { capture.writeOnShutdown(); }); foreign.join();
	result |= Check(capture.enabled(), "foreign shutdown cannot export or discard owner records");
	capture.writeOnShutdown(); capture.writeOnShutdown();
	files = FindFirstFileW(pattern, &found);
	result |= Check(files != INVALID_HANDLE_VALUE, "owner shutdown exports once");
	unsigned int fileCount = 0;
	if (files != INVALID_HANDLE_VALUE)
	{
		do
		{
			++fileCount;
			result |= Check(wcsstr(found.cFileName, L".pending") == 0, "only successfully published CSV qualifies");
			wchar_t path[MAX_PATH]; _snwprintf_s(path, MAX_PATH, _TRUNCATE, L"%ls\\%ls", absolute, found.cFileName);
			FILE *file = _wfopen(path, L"rb");
			if (file)
			{
				char line[2048]; result |= Check(fgets(line, sizeof(line), file) && strcmp(line, PresentTimingCsvHeader()) == 0,
					"physical published CSV preserves exact header");
				unsigned int presents = 0, summaries = 0;
				while (fgets(line, sizeof(line), file))
				{
					unsigned int fields = 1; for (const char *p = line; *p; ++p) if (*p == ',') ++fields;
					result |= Check(fields == PresentTimingCsvColumns, "physical frame and summary rows preserve field count");
					if (strncmp(line, "present,", 8) == 0)
					{
						++presents;
						unsigned long long session, ownerStart, epoch, frame, ordinal, callStart, callEnd, frequency;
						unsigned long process, thread; long nativeResult;
						const int parsed = sscanf(line, "present,%llu,%lu,%lu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%ld",
							&session, &process, &thread, &ownerStart, &epoch, &frame, &ordinal, &callStart, &callEnd, &frequency, &nativeResult);
						result |= Check(parsed == 11 && session == expectedSession && process == GetCurrentProcessId() && thread == GetCurrentThreadId() &&
							ownerStart > 0 && epoch == 1 && frame == 1 && ordinal == 1 && callStart > 0 && callEnd >= callStart &&
							frequency > 0 && nativeResult == 0, "wrapper reinitialize advances session and resets frame/Present ordinals");
					}
					if (strncmp(line, "summary,", 8) == 0) ++summaries;
				}
				result |= Check(presents == 1 && summaries == 10 && !ferror(file), "one native event and complete summaries exported");
				fclose(file);
			}
			else result |= Check(false, "published file readable");
			result |= Check(DeleteFileW(path) != FALSE, "exact task-owned test output removed");
		} while (FindNextFileW(files, &found));
		FindClose(files);
	}
	result |= Check(fileCount == 1 && !capture.enabled(), "repeat shutdown creates no duplicate export");
	}
	result |= OffscreenConfigurationAndCsv(absolute);
	result |= OffscreenImage(absolute);
	result |= Check(RemoveDirectoryW(absolute) != FALSE, "owned empty test leaf removed");
	return result;
}
}
int main()
{
	int result = ClockModesAndOutcomes(); result |= IndependentQueryCoverage();
#if defined(_WIN64)
	using rts::render::BenchmarkDisplayAttempt;
	rts::render::BenchmarkFrameIntegrity observed;
	observed.active = true;
	{ BenchmarkDisplayAttempt loading(observed); }
	observed.expectDisplay = true;
	{
		BenchmarkDisplayAttempt entry(observed);
		entry.dismiss();
		BenchmarkDisplayAttempt pass(observed);
		observed.admitted(true);
	}
	observed.completed(true);
	result |= Check(observed.valid(), "loading excluded and measured display accounted once");
	{ BenchmarkDisplayAttempt suppressed(observed); }
	result |= Check(!observed.valid() && observed.failedBegins == 1,
		"early return or suppressed pass fails a measured stream");
	{
		BenchmarkDisplayAttempt failedBegin(observed);
		++observed.failedBegins;
	}
	{
		BenchmarkDisplayAttempt rejected(observed);
		observed.admitted(false);
	}
	observed.expectDisplay = false;
	{ BenchmarkDisplayAttempt tail(observed); }
	observed.expectDisplay = true;
	observed.active = false;
	{ BenchmarkDisplayAttempt ordinaryGame(observed); }
	result |= Check(observed.failedBegins == 2 && observed.requested == 2 && observed.submitted == 1,
		"no duplicate failure on rejected frames, excluded tail or ordinary gameplay");
	rts::render::BenchmarkFrameIntegrity frames;
	result |= Check(!frames.valid(), "empty frame stream rejected");
	frames.admitted(true);
	result |= Check(!frames.valid(), "missing terminal frame rejected");
	frames.completedPresent(S_OK, S_OK);
	result |= Check(frames.valid(), "matched terminal frame accepted");
	++frames.failedBegins;
	result |= Check(!frames.valid(), "failed display begin rejected");
	--frames.failedBegins;
	frames.admitted(true);
	frames.completedPresent(E_FAIL, E_FAIL);
	result |= Check(!frames.valid(), "failed presentation rejected");
	frames = rts::render::BenchmarkFrameIntegrity();
	frames.admitted(true);
	frames.completedPresent(DXGI_STATUS_OCCLUDED, S_OK);
	result |= Check(frames.terminal == 1 && frames.successful == 0 && !frames.valid(),
		"an occluded Present cannot qualify on a healthy device");
	frames = rts::render::BenchmarkFrameIntegrity();
	frames.admitted(false);
	frames.completed(true);
	result |= Check(!frames.valid(), "producer failure cannot be concealed by completion");
#endif
	result |= BoundsAndExport(); result |= NativeConfigurationAndCsv(); result |= StrictOffscreenOptIn();
	result |= OffscreenReadbackWait();
	result |= Check(!rts::render::HasOffscreenBenchmarkFailed(), "offscreen failure latch starts clear");
	std::thread owner(rts::render::MarkOffscreenBenchmarkFailed);
	owner.join();
	result |= Check(rts::render::HasOffscreenBenchmarkFailed(), "game thread observes renderer-owner shutdown failure");
	if (!result) puts("Native Present and offscreen GPU completion capture contracts passed (recording driver)");
	return result;
}
