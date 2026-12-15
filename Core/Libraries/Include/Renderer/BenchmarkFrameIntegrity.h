#pragma once

#if defined(_WIN64)
#include <windows.h>
#include <stdio.h>
#include <atomic>
#include "../Lib/ValidationProfileRoot.h"

namespace rts { namespace render {

// Loading can submit a different number of frames on each launch. For a
// matched battle capture, the producer chooses the *next* visible submission
// before it enters the FIFO. The owner may still be drawing earlier frames.
struct BenchmarkLogicCapture
{
	BenchmarkLogicCapture() : target(0), ordinal(0) {}
	std::atomic<unsigned long long> target, ordinal;

	void select(unsigned int logicFrame, unsigned long long submitted)
	{
		if (logicFrame && target.load(std::memory_order_acquire) == logicFrame &&
			!ordinal.load(std::memory_order_relaxed))
			ordinal.store(submitted + 1, std::memory_order_release);
	}
	bool matches(unsigned long long frame) const
	{
		return frame != 0 && ordinal.load(std::memory_order_acquire) == frame;
	}
};

inline BenchmarkLogicCapture &BenchmarkCapture()
{
	static BenchmarkLogicCapture capture;
	return capture;
}

// One game thread submits all visible frames, one D3D owner completes them in
// FIFO order. Read the totals only after the owner has joined. Texture passes
// never enter the visible EndGameRender/FlipGameRenderer path.
struct BenchmarkFrameIntegrity
{
	BenchmarkFrameIntegrity() : active(false), expectDisplay(false), requested(0), submitted(0), failedBegins(0),
		terminal(0), successful(0) {}

	bool active;
	// Producer only. Suppression is permitted during loading and shutdown,
	// but every display pass in warmup and measurement needs an admission.
	bool expectDisplay;
	unsigned long long requested, submitted, failedBegins;
	unsigned long long terminal, successful;

	void admitted(bool ok)
	{
		++requested;
		if (ok) ++submitted;
	}
	void completed(bool ok)
	{
		++terminal;
		if (ok) ++successful;
	}
	void completedPresent(HRESULT presentResult, HRESULT finalResult)
	{
		completed(presentResult == S_OK && finalResult == S_OK);
	}
	bool valid() const
	{
		return requested != 0 && !failedBegins && requested == submitted &&
			submitted == terminal && terminal == successful;
	}
	bool publish(bool offscreen) const
	{
		char root[MAX_PATH];
		if (validation::ReadProcessLocalProfileRoot(root, sizeof(root)) !=
			validation::PROCESS_LOCAL_PROFILE_ROOT_VALID) return false;
		char path[MAX_PATH];
		if (_snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\RenderFrameIntegrity-%lu.csv",
			root, GetCurrentProcessId()) < 0) return false;
		FILE *file = fopen(path, "wx");
		if (!file) return false;
		const bool written = fprintf(file,
			"pid,mode,requested,submitted,failed_begins,terminal,successful\n"
			"%lu,%s,%llu,%llu,%llu,%llu,%llu\n", GetCurrentProcessId(),
			offscreen ? "offscreen" : "windowed", requested, submitted, failedBegins,
			terminal, successful) > 0;
		return fclose(file) == 0 && written && valid();
	}
};

// A hidden, throttled or otherwise suppressed display may return before
// calling Begin_Render. Only consult producer counters here. The owner can
// still be completing an earlier submission when this scope ends.
class BenchmarkDisplayAttempt
{
public:
	explicit BenchmarkDisplayAttempt(BenchmarkFrameIntegrity &frames) :
		m_frames(frames.active && frames.expectDisplay ? &frames : 0),
		m_requested(frames.requested), m_failures(frames.failedBegins) {}
	~BenchmarkDisplayAttempt()
	{
		if (m_frames && m_frames->requested == m_requested && m_frames->failedBegins == m_failures)
			++m_frames->failedBegins;
	}
	void dismiss() { m_frames = 0; }
	BenchmarkDisplayAttempt(const BenchmarkDisplayAttempt &) = delete;
	BenchmarkDisplayAttempt &operator=(const BenchmarkDisplayAttempt &) = delete;
private:
	BenchmarkFrameIntegrity *m_frames;
	unsigned long long m_requested, m_failures;
};

inline BenchmarkFrameIntegrity &BenchmarkFrames()
{
	static BenchmarkFrameIntegrity frames;
	return frames;
}

} }
#endif
