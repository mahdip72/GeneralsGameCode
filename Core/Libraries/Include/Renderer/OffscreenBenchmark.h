#pragma once

// Explicit process-local opt-ins for the invisible rendered benchmarks.
#include <windows.h>
#if defined(_MSC_VER) && _MSC_VER < 1300
#include <Utility/interlocked_adapter.h>
#endif

namespace rts { namespace render {

enum { OffscreenBenchmarkWidth = 1920, OffscreenBenchmarkHeight = 1080 };

inline bool IsOffscreenBenchmarkFlagSet(const wchar_t *name)
{
	wchar_t value[2];
	return GetEnvironmentVariableW(name, value, 2) == 1 && value[0] == L'1';
}

inline bool IsOffscreenBenchmarkRequested()
{
	return IsOffscreenBenchmarkFlagSet(L"GGC_BENCHMARK_OFFSCREEN");
}

inline bool IsOffscreenBenchmarkCaptureRequested()
{
	return IsOffscreenBenchmarkRequested() && IsOffscreenBenchmarkFlagSet(L"GGC_BENCHMARK_OFFSCREEN_CAPTURE");
}

// The launcher has no game performance settings. Check the raw selector
// before a fixture request can fall through to interactive startup.
inline int OffscreenSkirmishFixture()
{
	wchar_t value[2];
	SetLastError(ERROR_SUCCESS);
	const DWORD length = GetEnvironmentVariableW(L"RTS_SKIRMISH_CADENCE", value, 2);
	if (!length && GetLastError() == ERROR_ENVVAR_NOT_FOUND) return 0;
	if (length != 1 || value[0] < L'0' || value[0] > L'3') return -1;
	return value[0] >= L'2' ? value[0] - L'0' : 0;
}

// Check selection before startup. A misspelled flag must not switch a hidden
// run to a window, a visual capture to timing, or a logic tick to an ordinal.
inline bool IsValidOffscreenBenchmarkFlag(const wchar_t *name)
{
	wchar_t value[2];
	SetLastError(ERROR_SUCCESS);
	const DWORD length = GetEnvironmentVariableW(name, value, 2);
	if (!length) return GetLastError() == ERROR_ENVVAR_NOT_FOUND;
	return length == 1 && (value[0] == L'0' || value[0] == L'1');
}

inline bool IsValidOffscreenBenchmarkSelection()
{
	const int fixture = OffscreenSkirmishFixture();
	if (fixture < 0 || (fixture && !IsOffscreenBenchmarkRequested())) return false;
	if (!IsValidOffscreenBenchmarkFlag(L"GGC_BENCHMARK_OFFSCREEN") ||
		!IsValidOffscreenBenchmarkFlag(L"GGC_BENCHMARK_OFFSCREEN_CAPTURE") ||
		!IsValidOffscreenBenchmarkFlag(L"GGC_BENCHMARK_OFFSCREEN_MIX") ||
		!IsValidOffscreenBenchmarkFlag(L"GGC_BENCHMARK_OFFSCREEN_CAPTURE_LOGIC")) return false;
	// Check the raw capture flag so a missing master cannot turn a capture into a visible run.
	const bool capture = IsOffscreenBenchmarkFlagSet(L"GGC_BENCHMARK_OFFSCREEN_CAPTURE");
	const bool mix = IsOffscreenBenchmarkFlagSet(L"GGC_BENCHMARK_OFFSCREEN_MIX");
	if ((capture || mix) && !IsOffscreenBenchmarkRequested()) return false;
	if (capture && mix) return false;
	if (!capture && IsOffscreenBenchmarkFlagSet(L"GGC_BENCHMARK_OFFSCREEN_CAPTURE_LOGIC")) return false;
	// Full ordinal and overflow validation stays in OffscreenBenchmarkCapture.
	SetLastError(ERROR_SUCCESS);
	const DWORD length = GetEnvironmentVariableW(L"GGC_BENCHMARK_OFFSCREEN_CAPTURE_FRAME", 0, 0);
	return capture ? length > 1 : !length && GetLastError() == ERROR_ENVVAR_NOT_FOUND;
}

// Shutdown can detect a render-owner failure after the game loop has finished.
inline volatile LONG &OffscreenBenchmarkFailureFlag()
{
	static volatile LONG failed = 0;
	return failed;
}

inline void MarkOffscreenBenchmarkFailed()
{
	InterlockedExchange(&OffscreenBenchmarkFailureFlag(), 1);
}

inline bool HasOffscreenBenchmarkFailed()
{
	return InterlockedCompareExchange(&OffscreenBenchmarkFailureFlag(), 0, 0) != 0;
}

} }
