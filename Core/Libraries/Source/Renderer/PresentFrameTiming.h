#pragma once

// Owner-thread diagnostics for native Present calls and offscreen GPU completions.
// Each owner session exports one event type. Recording is bounded and performs no I/O.
#include "D3D11GpuFrameTiming.h"
#include "../../Include/Lib/PresentCadence.h"
#ifdef RTS_HAS_PRESENT_CADENCE
#include <algorithm>
#include <memory>
#endif
#include <wchar.h>

namespace rts { namespace render { namespace detail {

struct PresentTimingRecord
{
	uint64_t epoch, frame, ordinal, start, end, frequency;
	long result;
	unsigned int swapInterval, flags, width, height;
};
struct PresentTimingCounters
{
	PresentTimingCounters() { memset(this, 0, sizeof(*this)); }
	uint64_t calls, retained, dropped, succeeded, positive, failed, invalidClocks, ioFailures;
};
struct PresentTimingOwner
{
	PresentTimingOwner() : session(0), start(0), process(0), thread(0) {}
	uint64_t session, start;
	unsigned long process, thread;
};
struct PresentTimingClockDriver
{
	uint64_t clock()
	{ LARGE_INTEGER value; return QueryPerformanceCounter(&value) ? static_cast<uint64_t>(value.QuadPart) : 0; }
	uint64_t cpuFrequency()
	{ LARGE_INTEGER value; return QueryPerformanceFrequency(&value) && value.QuadPart > 0 ? static_cast<uint64_t>(value.QuadPart) : 0; }
};

template<class Driver> class PresentTimingCapture
{
public:
	enum { Capacity = 32768 };
	PresentTimingCapture() : m_records(0), m_epoch(0), m_frame(0) {}
	~PresentTimingCapture() { delete[] m_records; }
	bool enable(const Driver& driver, uint64_t session, unsigned long process, unsigned long thread)
	{
		if (enabled()) return false;
		m_records = new (std::nothrow) PresentTimingRecord[Capacity];
		if (m_records == 0) return false;
		m_driver = driver; m_owner.session = session; m_owner.process = process; m_owner.thread = thread;
		m_owner.start = m_driver.clock();
		return true;
	}
	bool enabled() const { return m_records != 0; }
	void attachDevice() { if (enabled()) { ++m_epoch; m_frame = 0; } }
	void beginFrame() { if (enabled()) ++m_frame; }
	uint64_t clock() { return enabled() ? m_driver.clock() : 0; }
	uint64_t cpuFrequency() { return enabled() ? m_driver.cpuFrequency() : 0; }
	void record(uint64_t start, uint64_t end, uint64_t frequency, long result,
		unsigned int swapInterval, unsigned int flags, unsigned int width, unsigned int height)
	{
		recordFrame(m_frame, start, end, frequency, result, swapInterval, flags, width, height);
	}
	void recordFrame(uint64_t frame, uint64_t start, uint64_t end, uint64_t frequency, long result,
		unsigned int swapInterval, unsigned int flags, unsigned int width, unsigned int height)
	{
		if (!enabled()) return;
		++m_counts.calls;
		if (result == 0) ++m_counts.succeeded;
		else if (result > 0) ++m_counts.positive;
		else ++m_counts.failed;
		if (start == 0 || end == 0 || end < start || frequency == 0) ++m_counts.invalidClocks;
		if (m_counts.retained == Capacity) { ++m_counts.dropped; return; }
		PresentTimingRecord& row = m_records[m_counts.retained++];
		row = { m_epoch, frame, m_counts.calls, start, end, frequency, result,
			swapInterval, flags, width, height };
	}
	const PresentTimingCounters& counters() const { return m_counts; }
	const PresentTimingOwner& owner() const { return m_owner; }
	const PresentTimingRecord& record(unsigned int index) const { return m_records[index]; }
	void noteIoFailure() { ++m_counts.ioFailures; }
	void reset()
	{
		delete[] m_records; m_records = 0; m_counts = PresentTimingCounters();
		m_owner = PresentTimingOwner(); m_epoch = m_frame = 0; m_driver = Driver();
	}
private:
	PresentTimingCapture(const PresentTimingCapture&);
	PresentTimingCapture& operator=(const PresentTimingCapture&);
	Driver m_driver;
	PresentTimingRecord *m_records;
	PresentTimingCounters m_counts;
	PresentTimingOwner m_owner;
	uint64_t m_epoch, m_frame;
};

// Shared production callsite clock path, also exercised with recording drivers.
// Off/off samples nothing; GPU-only retains its established call path; both
// enabled share exactly two clocks and one frequency for each actual Present.
template<class Gpu, class Present> uint64_t BeginPresentTiming(Gpu& gpu, Present& present)
{
	if (!present.enabled()) return gpu.cpuPresentStart();
	const uint64_t start = present.clock();
	gpu.cpuPresentStart(start);
	return start;
}
template<class Gpu, class Present> void EndPresentTiming(Gpu& gpu, Present& present,
	uint64_t start, long result, unsigned int swapInterval, unsigned int flags,
	unsigned int width, unsigned int height)
{
	if (!present.enabled()) { gpu.cpuPresentEnd(start, result); return; }
	const uint64_t stop = present.clock(), frequency = present.cpuFrequency();
	gpu.cpuPresentEnd(start, result, stop, frequency);
	present.record(start, stop, frequency, result, swapInterval, flags, width, height);
}

enum { PresentTimingCsvColumns = 18, OffscreenTimingCsvColumns = 16 };
inline const char *PresentTimingCsvHeader()
{
	return "row_type,owner_session,process_id,owner_thread_id,owner_start_qpc,device_epoch,backend_frame_ordinal,present_ordinal,present_start_qpc,present_end_qpc,cpu_qpc_frequency,present_hresult,swap_interval,present_flags,width,height,status,count\n";
}
inline const char *OffscreenTimingCsvHeader()
{
	return "row_type,owner_session,process_id,owner_thread_id,owner_start_qpc,device_epoch,backend_frame_ordinal,completion_ordinal,submit_qpc,completion_qpc,cpu_qpc_frequency,completion_hresult,width,height,status,count\n";
}
inline const char *PresentTimingResultName(long result)
{
	if (result == 0) return "s_ok";
	if (result == DXGI_STATUS_OCCLUDED) return "occluded";
	return result > 0 ? "positive" : "failed";
}

class PresentTimingOutput
{
public:
	PresentTimingOutput(const wchar_t *directory, const PresentTimingOwner& owner, bool offscreen = false) :
		m_directory(directory), m_owner(owner), m_offscreen(offscreen), m_file(0) { m_path[0] = m_pending[0] = 0; }
	~PresentTimingOutput() { close(); }
	bool open(const wchar_t *prefix = nullptr)
	{
		// Owner/session metadata supplies identity; CREATE_NEW resolves collisions.
		if (!prefix) prefix = m_offscreen ? L"offscreen-frame-timing" : L"present-frame-timing";
		for (unsigned int attempt = 0; attempt < 16; ++attempt)
		{
			if (_snwprintf_s(m_path, _countof(m_path), _TRUNCATE,
				L"%ls\\%ls-%lu-%lu-%llu-%llu-%u.csv", m_directory,
				prefix, m_owner.process, m_owner.thread, static_cast<unsigned long long>(m_owner.session),
				static_cast<unsigned long long>(m_owner.start), attempt) < 0 ||
				_snwprintf_s(m_pending, _countof(m_pending), _TRUNCATE, L"%ls.pending", m_path) < 0) return false;
			if (GetFileAttributesW(m_path) != INVALID_FILE_ATTRIBUTES) continue;
			HANDLE handle = CreateFileW(m_pending, GENERIC_WRITE, FILE_SHARE_READ, 0, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, 0);
			if (handle == INVALID_HANDLE_VALUE)
			{
				if (GetLastError() == ERROR_FILE_EXISTS || GetLastError() == ERROR_ALREADY_EXISTS) continue;
				return false;
			}
			const int descriptor = _open_osfhandle(reinterpret_cast<intptr_t>(handle), _O_WRONLY | _O_BINARY);
			if (descriptor < 0) { CloseHandle(handle); return false; }
			m_file = _fdopen(descriptor, "wb");
			if (m_file == 0) _close(descriptor);
			return m_file != 0;
		}
		return false;
	}
#ifdef RTS_HAS_PRESENT_CADENCE
	FILE *openCadence() { return open(L"cadence") ? m_file : nullptr; }
#endif
	bool header()
	{
		return fprintf(m_file, "%s", m_offscreen ? OffscreenTimingCsvHeader() : PresentTimingCsvHeader()) >= 0;
	}
	bool frame(const PresentTimingRecord& row)
	{
		if (m_offscreen)
		{
			const char *status = row.result == 0 ? "s_ok" : (row.result > 0 ? "positive" : "failed");
			return fprintf(m_file, "offscreen_complete,%llu,%lu,%lu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%ld,%u,%u,%s,\n",
				static_cast<unsigned long long>(m_owner.session), m_owner.process, m_owner.thread,
				static_cast<unsigned long long>(m_owner.start), static_cast<unsigned long long>(row.epoch),
				static_cast<unsigned long long>(row.frame), static_cast<unsigned long long>(row.ordinal),
				static_cast<unsigned long long>(row.start), static_cast<unsigned long long>(row.end),
				static_cast<unsigned long long>(row.frequency), row.result, row.width, row.height, status) >= 0;
		}
		return fprintf(m_file, "present,%llu,%lu,%lu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%ld,%u,%u,%u,%u,%s,\n",
			static_cast<unsigned long long>(m_owner.session), m_owner.process, m_owner.thread,
			static_cast<unsigned long long>(m_owner.start), static_cast<unsigned long long>(row.epoch),
			static_cast<unsigned long long>(row.frame), static_cast<unsigned long long>(row.ordinal),
			static_cast<unsigned long long>(row.start), static_cast<unsigned long long>(row.end),
			static_cast<unsigned long long>(row.frequency), row.result, row.swapInterval, row.flags,
			row.width, row.height, PresentTimingResultName(row.result)) >= 0;
	}
	bool summary(const char *name, uint64_t value)
	{
		if (fprintf(m_file, "summary,%llu,%lu,%lu,%llu", static_cast<unsigned long long>(m_owner.session),
			m_owner.process, m_owner.thread, static_cast<unsigned long long>(m_owner.start)) < 0) return false;
		const unsigned int columns = m_offscreen ? OffscreenTimingCsvColumns : PresentTimingCsvColumns;
		for (unsigned int column = 5; column < columns - 2; ++column)
			if (fputc(',', m_file) == EOF) return false;
		return fprintf(m_file, ",%s,%llu\n", name, static_cast<unsigned long long>(value)) >= 0;
	}
	bool healthy() const { return m_file != 0 && ferror(m_file) == 0; }
	bool flush() { return fflush(m_file) == 0 && ferror(m_file) == 0; }
	bool close() { FILE *file = m_file; m_file = 0; return file == 0 || fclose(file) == 0; }
	bool publish() { return MoveFileW(m_pending, m_path) != FALSE; }
private:
	const wchar_t *m_directory;
	PresentTimingOwner m_owner;
	bool m_offscreen;
	wchar_t m_path[MAX_PATH + 128], m_pending[MAX_PATH + 128];
	FILE *m_file;
};

template<class Driver, class Output> bool ExportPresentTimingCapture(PresentTimingCapture<Driver>& capture, Output& output)
{
	bool ok = output.open();
	if (ok) ok = output.header();
	for (unsigned int index = 0; ok && index < capture.counters().retained; ++index)
		ok = output.frame(capture.record(index));
	const PresentTimingCounters& counts = capture.counters();
	if (ok) ok = output.summary("capacity", PresentTimingCapture<Driver>::Capacity) &&
		output.summary("calls", counts.calls) && output.summary("retained", counts.retained) &&
		output.summary("dropped", counts.dropped) && output.summary("s_ok", counts.succeeded) &&
		output.summary("positive", counts.positive) && output.summary("failed", counts.failed) &&
		output.summary("invalid_clocks", counts.invalidClocks) && output.summary("io_failures", counts.ioFailures) &&
		output.summary("export_end", counts.retained);
	if (ok) ok = output.healthy();
	if (ok) ok = output.flush();
	const bool closed = output.close();
	ok = ok && closed;
	if (ok) ok = output.publish();
	if (!ok) capture.noteIoFailure();
	return ok;
}

#ifdef RTS_HAS_PRESENT_CADENCE
// This is an owner-side opportunity estimator, never a render clock.
// Intervals use unpaced ready times. A missed opportunity is discarded.
struct CadenceRow
{
	uint64_t sequence, token, tick, ready, period, requested, waitBegin, waitEnd;
	cadence::Gate gate;
	cadence::WaitResult wait;
	const char *reason;
	long finalResult;
	bool matched() const { return token && token == tick; }
};

class CadencePolicy
{
	cadence::Mode mode;
	uint64_t previousReady = 0, previousStart = 0, previousToken = 0, previousSequence = 0;
	uint64_t anchor = 0, followingGap = 0;
	cadence::Gate previousGate = cadence::NoFrame;
	unsigned intervals = 0, qualified = 0, cooldown = 0;

public:
	explicit CadencePolicy(cadence::Mode selected = cadence::Trial) : mode(selected) {}

	void reset(unsigned skip = 0)
	{
		*this = CadencePolicy(mode);
		cooldown = skip;
	}

	const char *plan(CadenceRow &row, uint64_t frequency, bool foreground, unsigned swapInterval)
	{
		row.period = row.requested = 0;
		if (swapInterval || !cadence::Eligible(row.gate) || !row.token || !row.sequence ||
			(!foreground && row.gate != cadence::Fixture)) {
			reset();
			return swapInterval ? "vsync" : !foreground ? "background" : "blocked";
		}
		if (!row.ready || frequency < 1000000 || frequency > 10000000000ull) {
			reset();
			return "clock";
		}
		if (cooldown) { --cooldown; return "cooldown"; }
		if (previousReady && (previousGate != row.gate || row.token != previousToken + 1 ||
			row.sequence != previousSequence + 1 || row.ready <= previousReady || row.ready <= previousStart ||
			row.ready - previousReady > frequency / 40 || row.ready - previousReady < frequency / 500))
			reset();

		const uint64_t priorStart = previousStart;
		previousToken = row.token;
		previousSequence = row.sequence;
		previousGate = row.gate;
		previousReady = row.ready;
		if (anchor) {
			if (!intervals) followingGap = row.ready - anchor;
			if (intervals < 7) ++intervals;
		}
		if (!row.matched()) return "no_tick";
		const uint64_t cycle = anchor ? row.ready - anchor : 0;
		const unsigned count = intervals;
		anchor = row.ready;
		intervals = 0;
		// One complete 30 Hz cycle, with multiple actual displayed frames.
		// Demand a repeatable deficit after the tick before delaying anything.
		if (count < 2 || count > 6 || cycle < frequency / 42 || cycle > frequency / 22) {
			qualified = 0;
			return "sample";
		}
		row.period = cycle / count;
		const uint64_t elapsed = row.ready - priorStart;
		if (mode == cadence::Paired) {
			// Moving this Present later lengthens the incoming interval and
			// shortens the next one. Compare these neighbors directly, since
			// a 30 Hz cycle can contain a different number of displays each time.
			if (elapsed >= frequency * 105 / 10000) {
				qualified = 0;
				return "late";
			}
			if (followingGap < frequency * 11 / 1000 || followingGap < elapsed + frequency * 45 / 10000) {
				qualified = 0;
				return "flat";
			}
		} else if (followingGap < row.period + frequency / 500) {
			qualified = 0;
			return "flat";
		}
		if (!qualified) { qualified = 1; return "confirm"; }
		if (mode != cadence::Paired && (elapsed >= row.period || row.period - elapsed < frequency * 15 / 10000))
			return "late";
		const uint64_t budget = mode == cadence::Paired ? frequency / 500 : frequency * 16 / 10000;
		if (row.ready > UINT64_MAX - budget) return "clock";
		row.requested = mode == cadence::Paired ? budget : (std::min)(row.period - elapsed, budget);
		return "candidate";
	}

	void finish(const CadenceRow &row, uint64_t frequency, uint64_t start, uint64_t end, long result)
	{
		// Windows can return WAIT_TIMEOUT before the high-resolution timer
		// signals. Keep its original CSV label. In paired mode a measured
		// wake inside the latency limit is usable without another wait.
		const bool boundedTimeout = mode == cadence::Paired && row.requested == frequency / 500 &&
			row.waitBegin >= row.ready && row.waitEnd > row.waitBegin && row.waitEnd <= start &&
			row.waitEnd - row.waitBegin >= frequency / 2000;
		const uint64_t limit = frequency * (mode == cadence::Paired ? 22 : 23) / 10000;
		if (result != S_OK || row.finalResult != S_OK || !start || start < row.ready || end < start ||
			end - start > frequency / 500 || start - row.ready > limit ||
			row.wait == cadence::Pressure || row.wait == cadence::Interrupted ||
			(row.wait == cadence::TimedOut && !boundedTimeout)) {
			reset(30);
			return;
		}
		previousStart = start;
	}
};

class PresentCadence
{
	using Capture = PresentTimingCapture<PresentTimingClockDriver>;
	const cadence::Mode mode;
	const uint64_t frequency;
	CadencePolicy policy;
	CadenceRow *records = nullptr;
	CadenceRow live{};
	unsigned count = 0;
public:
	PresentCadence(cadence::Mode selected, bool capture) :
		mode(selected), frequency(PresentTimingClockDriver().cpuFrequency()), policy(selected)
	{
		if (capture) records = new (std::nothrow) CadenceRow[Capture::Capacity];
	}
	~PresentCadence() { delete[] records; }
	PresentCadence(const PresentCadence &) = delete;
	PresentCadence &operator=(const PresentCadence &) = delete;
	void reset() { policy.reset(); }

	void ready(HWND window, unsigned swapInterval)
	{
		PresentTimingClockDriver driver;
		live = {};
		live.ready = driver.clock();
		const auto *owner = cadence::Owner::Current();
		if (owner) {
			live.token = owner->token.id;
			live.gate = owner->token.gate;
			live.sequence = owner->sequence;
		}
		live.tick = cadence::Tick().load(std::memory_order_acquire);
		const bool focused = window && GetForegroundWindow() == window && !IsIconic(window);
		// A background fixture also needs a working isolated timing capture.
		if (live.gate == cadence::Fixture && !records) live.gate = cadence::Other;
		live.reason = policy.plan(live, frequency, focused, swapInterval);
		if (!live.requested || !owner || !owner->wait) return;
		live.waitBegin = driver.clock();
		if (!live.waitBegin || live.waitBegin < live.ready) {
			live.wait = cadence::Expired;
			return;
		}
		live.wait = owner->wait(owner->queue, live.token, live.ready + live.requested, frequency, mode);
		live.waitEnd = driver.clock();
	}

	void completed(uint64_t start, long result, long finalResult)
	{
		live.finalResult = finalResult;
		const uint64_t end = PresentTimingClockDriver().clock();
		// With both timing collectors off, DXGI's start clock is zero.
		if (!start && !records) start = live.waitEnd ? live.waitEnd : live.ready;
		policy.finish(live, frequency, start, end, result);
		if (records && count < Capture::Capacity) records[count++] = live;
	}

	// Only during owner shutdown. Keep the original present CSV unchanged.
	void write(const wchar_t *directory, const Capture &capture) const
	{
		if (!records || count != capture.counters().retained) return;
		PresentTimingOutput output(directory, capture.owner());
		FILE *file = output.openCadence();
		if (!file) return;
		static const char *const gates[] = { "no_frame", "active", "fixture", "inactive", "capped",
			"paused", "other", "serial", "multiple" };
		static const char *const waits[] = { "none", "diagnostic", "held", "pressure", "interrupted",
			"expired", "no_timer", "timeout" };
		if (fprintf(file, "mode,device_epoch,present_ordinal,sequence,token,tick,matched,gate,reason,wait,"
			"frequency,ready_qpc,period_ticks,requested_ticks,wait_begin_qpc,wait_end_qpc,wait_ticks,"
			"present_start_qpc,present_end_qpc,present_hresult,final_hresult,success\n") < 0) return;
		for (unsigned i = 0; i < count; ++i) {
			const auto &r = records[i];
			const auto &p = capture.record(i);
			const uint64_t elapsed = (r.wait == cadence::Held || r.wait == cadence::Interrupted || r.wait == cadence::TimedOut) &&
				r.waitEnd >= r.waitBegin ? r.waitEnd - r.waitBegin : 0;
			if (fprintf(file, "%u,%llu,%llu,%llu,%llu,%llu,%d,%s,%s,%s,%llu,%llu,%llu,%llu,%llu,%llu,%llu,"
				"%llu,%llu,%ld,%ld,%d\n", static_cast<unsigned>(mode), p.epoch, p.ordinal, r.sequence,
				r.token, r.tick, r.matched(), gates[r.gate], r.reason, waits[r.wait], frequency, r.ready,
				r.period, r.requested, r.waitBegin, r.waitEnd, elapsed, p.start, p.end, p.result, r.finalResult,
				p.result == S_OK && r.finalResult == S_OK) < 0) return;
		}
		if (output.healthy() && output.flush() && output.close()) output.publish();
	}
};
#endif

class D3D11PresentFrameTiming
{
public:
	D3D11PresentFrameTiming() : m_configured(false), m_offscreen(false), m_session(0) { m_directory[0] = 0; }
	bool attachDevice(bool offscreen = false)
	{
		if (!m_configured)
		{
			m_configured = true;
			m_offscreen = offscreen;
			const DWORD length = GetEnvironmentVariableW(L"RTS_PRESENT_FRAME_TIMING_DIR", m_directory, MAX_PATH);
			if (length > 0 && length < MAX_PATH && validDirectory())
			{
				m_capture.enable(PresentTimingClockDriver(), ++m_session, GetCurrentProcessId(), GetCurrentThreadId());
			}
			else m_directory[0] = 0;
#ifdef RTS_HAS_PRESENT_CADENCE
			const auto mode = cadence::Selected();
			if (!offscreen && mode != cadence::Off && (enabled() || cadence::CanHold(mode)))
				m_cadence.reset(new (std::nothrow) PresentCadence(mode, enabled()));
#endif
		}
		if (offscreen != m_offscreen) return false;
#ifdef RTS_HAS_PRESENT_CADENCE
		if (m_cadence) m_cadence->reset();
#endif
		m_capture.attachDevice();
		return !offscreen || enabled();
	}
	bool enabled() const { return m_capture.enabled(); }
#ifdef RTS_HAS_PRESENT_CADENCE
	PresentCadence *pilot() const { return m_cadence.get(); }
#endif
	void beginFrame() { m_capture.beginFrame(); }
	uint64_t clock() { return m_capture.clock(); }
	uint64_t cpuFrequency() { return m_capture.cpuFrequency(); }
	void record(uint64_t start, uint64_t end, uint64_t frequency, long result,
		unsigned int swapInterval, unsigned int flags, unsigned int width, unsigned int height)
	{
		if (!m_offscreen) m_capture.record(start, end, frequency, result, swapInterval, flags, width, height);
	}
	void recordOffscreenCompletion(uint64_t frame, uint64_t submitted, uint64_t completed,
		uint64_t frequency, long result, unsigned int width, unsigned int height)
	{
		if (m_offscreen) m_capture.recordFrame(frame, submitted, completed, frequency, result, 0, 0, width, height);
	}
	bool writeOnShutdown()
	{
		if (enabled() && GetCurrentThreadId() != m_capture.owner().thread) return false;
		bool exported = !m_offscreen;
		if (enabled())
		{
			if (validDirectory())
			{
				PresentTimingOutput output(m_directory, m_capture.owner(), m_offscreen);
				exported = ExportPresentTimingCapture(m_capture, output);
#ifdef RTS_HAS_PRESENT_CADENCE
				if (m_cadence && exported) m_cadence->write(m_directory, m_capture);
#endif
			}
			else m_capture.noteIoFailure();
		}
#ifdef RTS_HAS_PRESENT_CADENCE
		m_cadence.reset();
#endif
		m_capture.reset(); m_configured = false; m_offscreen = false; m_directory[0] = 0;
		return exported;
	}
private:
	bool validDirectory()
	{
		if (!((m_directory[0] && m_directory[1] == L':' &&
			(m_directory[2] == L'\\' || m_directory[2] == L'/')) ||
			(m_directory[0] == L'\\' && m_directory[1] == L'\\'))) return false;
		wchar_t absolute[MAX_PATH];
		const DWORD length = GetFullPathNameW(m_directory, MAX_PATH, absolute, 0);
		if (length == 0 || length > MAX_PATH - 80) return false;
		const DWORD attributes = GetFileAttributesW(absolute);
		if (attributes == INVALID_FILE_ATTRIBUTES || !(attributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
		wcscpy_s(m_directory, MAX_PATH, absolute);
		return true;
	}
	bool m_configured, m_offscreen;
	uint64_t m_session;
	wchar_t m_directory[MAX_PATH];
	PresentTimingCapture<PresentTimingClockDriver> m_capture;
#ifdef RTS_HAS_PRESENT_CADENCE
	std::unique_ptr<PresentCadence> m_cadence;
#endif
};

} } }
