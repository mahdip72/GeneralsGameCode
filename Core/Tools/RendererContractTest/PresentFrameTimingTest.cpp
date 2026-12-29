// Recording-driver proof of the production Present clock/capture path, not FPS.
#include "../../Libraries/Source/Renderer/PresentFrameTiming.h"
#include "../../Libraries/Source/Renderer/OffscreenBenchmarkCapture.h"
#include "../../Libraries/Include/Renderer/BenchmarkFrameIntegrity.h"
#include "../../Libraries/Include/Lib/BenchmarkAudio.h"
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
#ifdef RTS_HAS_PRESENT_CADENCE
namespace cd = rts::cadence;
int CadenceAuthorization()
{
	int result = Check(!cd::ProducerFrame::Submission().id && !cd::Tick().load(), "outside a producer update");
	result |= Check(cd::BudgetStillFits(8500, 10000, 1500) &&
		!cd::BudgetStillFits(8501, 10000, 1500) && !cd::BudgetStillFits(10001, 10000, 1) &&
		!cd::BudgetStillFits(0, 10000, 1500), "preemption after computing a relative delay cannot extend its deadline");
	const auto paired = cd::PlanHold(cd::Paired, 2000, 1000000);
	result |= Check(paired.timer == 1200 && paired.required == 1950 &&
		cd::BudgetStillFits(8050, 10000, paired.required) && !cd::BudgetStillFits(8051, 10000, paired.required),
		"an early timer target cannot relax the post-arm deadline check");
	result |= Check(!cd::PlanHold(cd::Paired, 1949, 1000000).timer &&
		!cd::PlanHold(cd::Paired, 2001, 1000000).timer && !cd::PlanHold(cd::Paired, 2000, 0).timer &&
		cd::PlanHold(cd::Paired, 19500, 10000000).timer == 12000 &&
		cd::PlanHold(cd::Trial, 1600, 1000000).timer == 1550 &&
		!cd::PlanHold(cd::Observe, 1600, 1000000).timer && !cd::PlanHold(cd::Off, 1600, 1000000).timer,
		"paired admission requires fresh slack and a valid clock, with other modes unchanged");
	{
		cd::ProducerFrame frame(cd::Active);
		const auto first = cd::ProducerFrame::Submission();
		result |= Check(first.id && !cd::Tick().load(), "submitting a display does not predict a tick");
		frame.beginTick(cd::Paused);
		result |= Check(!cd::Tick().load(), "gate rechecked after messages");
		frame.beginTick(cd::Active);
		result |= Check(cd::Tick().load() == first.id, "only the live logic step authorizes its display");
		const auto second = cd::ProducerFrame::Submission();
		frame.beginTick(cd::Active);
		result |= Check(!cd::Tick().load() && second.gate == cd::Multiple, "multiple displays revoke the proof");
	}
	{
		cd::ProducerFrame parent(cd::Fixture);
		cd::ProducerFrame::Submission();
		parent.beginTick(cd::Fixture);
		{
			cd::ProducerFrame nested(cd::Fixture);
			result |= Check(cd::ProducerFrame::Submission().gate == cd::Multiple && !cd::Tick().load(),
				"nested update immediately revokes its parent");
		}
		parent.beginTick(cd::Fixture);
		result |= Check(!cd::Tick().load(), "unwinding cannot reauthorize a nested update");
	}
	{
		cd::ProducerFrame frame(cd::Inactive);
		cd::ProducerFrame::Submission();
		frame.beginTick(cd::Inactive);
		result |= Check(!cd::Tick().load(), "ordinary background updates never authorize a hold");
	}
	return result;
}

int CadenceRetirement()
{
	auto signal = std::make_shared<cd::Retirement>();
	const HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	if (!ready || !signal->event) {
		if (ready) CloseHandle(ready);
		return Check(false, "trial cancellation fixture initialized");
	}
	int result = 0;
	std::thread waiter;
	DWORD status = WAIT_FAILED;
	uint64_t id = 0;
	{
		cd::ProducerFrame frame(cd::Active);
		id = cd::ProducerFrame::Submission(signal).id;
		frame.beginTick(cd::Active);
		waiter = std::thread([&] {
			if (!signal->arm(id)) return;
			SetEvent(ready);
			// No packet acquisition, shutdown or timer can wake this wait.
			status = WaitForSingleObject(signal->event, 5000);
		});
		result |= Check(WaitForSingleObject(ready, 5000) == WAIT_OBJECT_0, "owner armed before retirement");
		signal->interrupt(id + 1);
		result |= Check(signal->armed.load() == id, "a different token cannot cancel this owner");
	}
	waiter.join();
	CloseHandle(ready);
	result |= Check(status == WAIT_OBJECT_0 && !signal->armed.load() && !cd::Tick().load(),
		"retiring the producer frame wakes a live owner without further queue work");
	result |= Check(!signal->arm(id), "retirement before arming cannot lose the cancellation");
	const std::weak_ptr<cd::Retirement> lifetime = signal;
	{
		cd::ProducerFrame frame(cd::Active);
		id = cd::ProducerFrame::Submission(signal).id;
		frame.beginTick(cd::Active);
		result |= Check(signal->arm(id), "event reusable after cancellation");
		signal.reset();
		result |= Check(!lifetime.expired(), "frame safely outlives final queue reference");
	}
	return result | Check(lifetime.expired(), "event released when both owners finish");
}

int CadenceOpportunities()
{
	const uint64_t hz = 1000000;
	const uint64_t offsets[] = {0, 15000, 23000, 31000, 46000, 54000, 62000};
	const auto sample = [&](unsigned index, cd::Gate gate, bool flat) {
		CadenceRow r{};
		r.token = r.sequence = index + 1;
		r.tick = (index % 3 == 0) ? r.token : 0;
		r.ready = hz + (flat ? 10000 * index : offsets[index]);
		r.gate = gate;
		return r;
	};
	int result = 0;
	const auto prime = [&](cd::Gate gate, bool flat, cd::Mode mode = cd::Trial) {
		CadencePolicy policy(mode);
		for (unsigned i = 0; i < 6; ++i) {
			auto row = sample(i, gate, flat);
			row.reason = policy.plan(row, hz, gate == cd::Active, 0);
			result |= Check(!row.requested, "one complete cycle is insufficient");
			if (i == 3) result |= Check(!strcmp(row.reason, flat ? "flat" : "confirm"), "cycle qualification");
			policy.finish(row, hz, row.ready, row.ready + 20, S_OK);
		}
		return policy;
	};
	const auto baseline = prime(cd::Active, false);
	auto policy = baseline;
	auto row = sample(6, cd::Active, false);
	row.reason = policy.plan(row, hz, true, 0);
	result |= Check(!strcmp(row.reason, "candidate") && row.period == 10333 && row.requested == 1600,
		"repeatable 15/8/8 ms cycle permits only bounded pre-tick slack");
	auto fixture = sample(6, cd::Fixture, false);
	prime(cd::Fixture, false).plan(fixture, hz, false, 0);
	result |= Check(fixture.requested == 1600, "isolated battle fixture can sample in background");
	auto flat = sample(6, cd::Active, true);
	prime(cd::Active, true).plan(flat, hz, true, 0);
	result |= Check(!flat.requested, "stable cadence has no opportunity");
	prime(cd::Active, true, cd::Paired).plan(flat, hz, true, 0);
	result |= Check(!flat.requested, "paired mode also leaves even intervals alone");

	for (const auto gate : {cd::Active, cd::Fixture}) {
		const bool foreground = gate == cd::Active;
		auto paired = prime(gate, false, cd::Paired);
		auto shortFrame = sample(6, gate, false);
		paired.plan(shortFrame, hz, foreground, 0);
		result |= Check(shortFrame.requested == 2000, "paired policy has a two millisecond deadline");
		shortFrame.wait = cd::TimedOut;
		shortFrame.waitBegin = shortFrame.ready + 2;
		shortFrame.waitEnd = shortFrame.ready + 1870;
		for (unsigned scenario = 0; scenario < 7; ++scenario) {
			auto test = paired;
			auto attempt = shortFrame;
			if (scenario == 1) attempt.waitEnd = attempt.ready + 2201;
			if (scenario == 2) attempt.wait = cd::Interrupted;
			if (scenario == 3) attempt.wait = cd::Pressure;
			if (scenario == 4) attempt.finalResult = E_FAIL;
			if (scenario == 5) attempt.waitBegin = 0;
			if (scenario == 6) attempt.waitEnd = attempt.waitBegin + 499;
			test.finish(attempt, hz, attempt.waitEnd, attempt.waitEnd + 10, S_OK);
			auto next = sample(1, gate, false);
			next.ready += 62000;
			next.token = next.sequence = 8;
			const char *reason = test.plan(next, hz, foreground, 0);
			result |= Check(!next.requested && !strcmp(reason, scenario ? "cooldown" : "no_tick"),
				"only a timely measured watchdog return can preserve pacing evidence");
			if (scenario) continue;
			test.finish(next, hz, next.ready, next.ready + 10, S_OK);
			for (unsigned i = 2; i <= 3; ++i) {
				next = sample(i, gate, false);
				next.ready += 62000;
				next.token += 6;
				next.sequence = next.token;
				if (next.tick) next.tick = next.token;
				test.plan(next, hz, foreground, 0);
				test.finish(next, hz, next.ready, next.ready + 10, S_OK);
			}
			result |= Check(next.requested == 2000, "the next confirmed cycle is eligible without accumulated delay");
		}
		auto other = sample(6, foreground ? cd::Fixture : cd::Active, false);
		auto changed = prime(gate, false, cd::Paired);
		result |= Check(!strcmp(changed.plan(other, hz, !foreground, 0), "sample") && !other.requested,
			"background fixture evidence and interactive evidence stay separate");
	}

	// Four intervals this cycle instead of three. A 10 ms incoming gap
	// has room to move against a repeatable 15 ms following gap.
	auto varied = prime(cd::Active, false, cd::Paired);
	auto extra = sample(6, cd::Active, false);
	extra.tick = 0;
	varied.plan(extra, hz, true, 0);
	varied.finish(extra, hz, extra.ready, extra.ready + 10, S_OK);
	auto tick = extra;
	tick.token = tick.tick = tick.sequence = 8;
	tick.ready += 10000;
	auto late = tick;
	late.ready += 500;
	auto checkLate = varied;
	result |= Check(!strcmp(checkLate.plan(late, hz, true, 0), "late") && !late.requested,
		"paired mode never delays an already late frame");
	varied.plan(tick, hz, true, 0);
	result |= Check(tick.period == 10250 && tick.requested == 2000, "neighbor gaps survive a changing display count");

	for (unsigned scenario = 0; scenario < 12; ++scenario) {
		auto check = baseline;
		auto r = sample(6, cd::Active, false);
		switch (scenario) {
		case 0: --r.tick; break;
		case 1: ++r.sequence; break;
		case 2: ++r.token; ++r.tick; break;
		case 3: r.gate = cd::Capped; break;
		case 4: r.gate = cd::Paused; break;
		case 5: r.gate = cd::Serial; break;
		case 6: r.gate = cd::Fixture; break;
		case 7: r.ready += 3000; break;
		case 8: r.ready -= 8000; break;
		}
		check.plan(r, scenario == 9 ? 0 : hz, scenario != 10, scenario == 11 ? 1 : 0);
		result |= Check(!r.requested, "no hold on stale tick, gap, gate, late, clock, background or vsync");
	}
	for (unsigned scenario = 0; scenario < 7; ++scenario) {
		auto check = policy;
		auto r = row;
		const auto start = r.ready + (scenario == 0 ? 2400 : 1600);
		const auto end = start + (scenario == 1 ? 2200 : 10);
		if (scenario == 2) r.wait = cd::Interrupted;
		if (scenario == 3) r.wait = cd::Pressure;
		if (scenario == 4) r.finalResult = E_FAIL;
		if (scenario == 6) r.wait = cd::TimedOut;
		check.finish(r, hz, start, end, scenario == 5 ? DXGI_STATUS_OCCLUDED : S_OK);
		for (unsigned i = 0; i <= 30; ++i) {
			auto next = sample(6, cd::Active, false);
			const char *reason = check.plan(next, hz, true, 0);
			result |= Check(!next.requested && !strcmp(reason, i < 30 ? "cooldown" : "sample"),
				"late wake, blocked present, interruption or failure require cooldown and fresh evidence");
		}
	}
	return result;
}
#endif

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
	const wchar_t *mix = L"GGC_BENCHMARK_OFFSCREEN_MIX";
	Environment mixEnvironment(mix);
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
		result |= Check(SetEnvironmentVariableW(mix, L"1") && !IsValidOffscreenBenchmarkSelection() &&
			SetEnvironmentVariableW(mix, 0), "silent mixing cannot activate a visible run");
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
	for (const wchar_t *value : invalid)
		result |= Check(SetEnvironmentVariableW(mix, value) && !IsValidOffscreenBenchmarkSelection(),
			"a malformed audio opt-in cannot select a dummy-audio run");
	result |= Check(SetEnvironmentVariableW(mix, L"1") && IsValidOffscreenBenchmarkSelection() &&
		SetEnvironmentVariableW(capture, L"1") && SetEnvironmentVariableW(frame, L"42") &&
		!IsValidOffscreenBenchmarkSelection() && SetEnvironmentVariableW(mix, L"0") &&
		IsValidOffscreenBenchmarkSelection() && SetEnvironmentVariableW(capture, 0) &&
		SetEnvironmentVariableW(frame, 0), "the mix lane is exclusive to offscreen timing");
#if defined(_WIN64)
	{
		struct Master {
			float gain = 1.0f;
			bool reject = false, ignore = false;
			HRESULT SetVolume(float volume, unsigned set)
			{
				if (reject || set != 0) return E_FAIL;
				if (!ignore) gain = volume;
				return S_OK;
			}
			void GetVolume(float *volume) { *volume = gain; }
		} master;
		rts::benchmark_audio::Session session;
		session.enabled = true;
		result |= Check(session.mute(master) && master.gain == 0.0f && !session.valid(),
			"a muted master alone does not prove source playback");
		session.started = 1;
		session.submitted = 1;
		result |= Check(!session.valid(), "all masters must close");
		session.finish(master);
		session.bufferStarted();
		result |= Check(!session.valid(), "warmup playback alone cannot validate the audio interval");
		session.measure(true);
		session.bufferStarted();
		result |= Check(!session.valid(), "an incomplete audio interval cannot pass");
		session.measure(false);
		session.bufferStarted();
		result |= Check(session.valid() && session.played == 1, "only measured playback callbacks count");
		master.gain = 1.0f;
		master.ignore = true;
		result |= Check(!session.mute(master) && !session.valid(), "unchanged gain latches a failure");
		master.ignore = false;
		result |= Check(session.mute(master), "reopening silences the replacement master");
		session.finish(master);
		result |= Check(!session.valid(), "a failed mute survives reopening");
		rts::benchmark_audio::Session second;
		second.enabled = true;
		master.reject = true;
		result |= Check(!second.mute(master) && second.failed && second.opened == 0,
			"a rejected mute cannot admit a source even if the old gain was zero");
	}
#endif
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
#ifdef RTS_HAS_PRESENT_CADENCE
	result |= Check(!capture.pilot(), "offscreen excludes cadence even with the trial enabled");
#endif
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
#ifdef RTS_HAS_PRESENT_CADENCE
int CadenceCsv(const wchar_t *directory)
{
	D3D11PresentFrameTiming capture;
	if (!capture.attachDevice() || !capture.enabled() || !capture.pilot())
		return Check(false, "diagnostic mode attached to native timing session");
	for (unsigned i = 1; i <= 2; ++i) {
		cd::ProducerFrame frame(cd::Fixture);
		const auto token = cd::ProducerFrame::Submission();
		frame.beginTick(cd::Fixture);
		cd::Owner owner(token, i, nullptr, nullptr);
		capture.beginFrame();
		capture.pilot()->ready(nullptr, 0);
		Gpu gpu;
		const auto start = BeginPresentTiming(gpu, capture);
		EndPresentTiming(gpu, capture, start, S_OK, 0, 0, 1920, 1080);
		capture.pilot()->completed(start, S_OK, i == 1 ? S_OK : E_FAIL);
	}
	int result = Check(!cd::Tick().load() && !cd::Owner::Current(), "producer and owner scopes retired");
	result |= Check(capture.writeOnShutdown() && !capture.pilot(), "owner closes pilot after export");
	wchar_t path[MAX_PATH + 128];
	WIN32_FIND_DATAW found;
	_snwprintf_s(path, _countof(path), _TRUNCATE, L"%ls\\present-frame-timing-*.csv", directory);
	const HANDLE normal = FindFirstFileW(path, &found);
	if (normal != INVALID_HANDLE_VALUE) {
		FindClose(normal);
		_snwprintf_s(path, _countof(path), _TRUNCATE, L"%ls\\%ls", directory, found.cFileName);
		result |= Check(DeleteFileW(path) != FALSE, "original Present report retained and cleaned separately");
	} else result |= Check(false, "ordinary Present export survives cadence diagnostics");
	_snwprintf_s(path, _countof(path), _TRUNCATE, L"%ls\\cadence-*.csv", directory);
	const HANDLE files = FindFirstFileW(path, &found);
	if (files == INVALID_HANDLE_VALUE) return result | Check(false, "cadence report published separately");
	FindClose(files);
	_snwprintf_s(path, _countof(path), _TRUNCATE, L"%ls\\%ls", directory, found.cFileName);
	FILE *file = nullptr;
	if (!_wfopen_s(&file, path, L"rb") && file) {
		char line[1024];
		result |= Check(fgets(line, sizeof(line), file) && strstr(line, "present_hresult,final_hresult,success\n"),
			"separate report includes raw and resolved outcomes");
		result |= Check(fgets(line, sizeof(line), file) && !strncmp(line, "1,1,1,1,", 8) &&
			strstr(line, ",1,fixture,sample,none,") && strstr(line, ",0,0,1\n"), "ordinal, tick and success matched");
		result |= Check(fgets(line, sizeof(line), file) && !strncmp(line, "1,1,2,2,", 8) &&
			strstr(line, ",0,-2147467259,0\n"), "final failure cannot hide behind successful Present");
		result |= Check(!fgets(line, sizeof(line), file) && !ferror(file), "exactly one row per Present");
		fclose(file);
	} else result |= Check(false, "cadence report readable");
	return result | Check(DeleteFileW(path) != FALSE, "owned cadence report removed");
}
#endif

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
#ifdef RTS_HAS_PRESENT_CADENCE
	const char *option = "RTS_PRESENT_CADENCE";
	const char *prior = std::getenv(option);
	const std::string saved = prior ? prior : "";
	const bool native = rts::performance::UseNativeDefaults();
	rts::performance::UseNativeDefaults() = true;
	{
		Environment noCapture(L"RTS_PRESENT_FRAME_TIMING_DIR");
		result |= Check(!_putenv_s(option, "1"), "select observation without capture");
		D3D11PresentFrameTiming observe;
		result |= Check(observe.attachDevice() && !observe.pilot(), "observation alone requires capture");
		result |= Check(!_putenv_s(option, "3"), "activate paired policy");
		D3D11PresentFrameTiming interactive;
		result |= Check(interactive.attachDevice() && !interactive.enabled() && interactive.pilot(),
			"interactive pacing can run without recording diagnostics");
		result |= Check(interactive.writeOnShutdown() && !interactive.pilot(), "interactive policy released");
		D3D11PresentFrameTiming hidden;
		result |= Check(!hidden.attachDevice(true) && !hidden.pilot(), "paired policy excluded offscreen");
	}
	result |= Check(!_putenv_s(option, "2"), "activate trial for offscreen exclusion");
#endif
	result |= OffscreenConfigurationAndCsv(absolute);
#ifdef RTS_HAS_PRESENT_CADENCE
	result |= Check(!_putenv_s(option, "1"), "activate owner diagnostics");
	result |= CadenceCsv(absolute);
	result |= Check(!_putenv_s(option, saved.c_str()), "restore cadence setting");
	rts::performance::UseNativeDefaults() = native;
#endif
	result |= OffscreenImage(absolute);
	result |= Check(RemoveDirectoryW(absolute) != FALSE, "owned empty test leaf removed");
	return result;
}
}
int main()
{
	int result = ClockModesAndOutcomes(); result |= IndependentQueryCoverage();
#ifdef RTS_HAS_PRESENT_CADENCE
	result |= CadenceAuthorization(); result |= CadenceRetirement(); result |= CadenceOpportunities();
#endif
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
