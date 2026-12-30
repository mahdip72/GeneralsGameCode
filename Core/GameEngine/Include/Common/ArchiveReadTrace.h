/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

// Experimental native diagnostic only. Never used for resolution or serving bytes.
#if defined(_WIN64) && RTS_ZEROHOUR
#include "Common/ArtArchiveReadAhead.h"
#include <io.h>
#include <stdio.h>

namespace rts { namespace archive_trace {

inline bool enabled()
{
	static const bool active = [] {
		const DWORD previous = GetLastError();
		char value[2];
		const bool requested = GetEnvironmentVariableA("RTS_ARCHIVE_TRACE", value, sizeof(value)) == 1 && value[0] == '1' &&
			(GetEnvironmentVariableA("RTS_PRODUCER_HITCH_DIR", nullptr, 0) ||
			 GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", nullptr, 0) ||
			 GetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", nullptr, 0));
		SetLastError(previous);
		return requested;
	}();
	return active;
}

struct Identity
{
	DWORD volume;
	ULONGLONG index;
	bool known;
};

inline Identity identity(const BY_HANDLE_FILE_INFORMATION &info)
{
	return { info.dwVolumeSerialNumber, (static_cast<ULONGLONG>(info.nFileIndexHigh) << 32) |
		info.nFileIndexLow, true };
}

struct Row
{
	LONGLONG begin, end;
	Identity source;
	unsigned pack;
	int offset, bytes, actual;
	char archive[64], asset[96];
	bool truncated;
};

struct State
{
	struct Mount { const void *file; Identity source; };
	SRWLOCK lock;
	Mount mounts[256];
	Row members[8192], spans[512];
	unsigned memberCount, spanCount, unknownMounts;
	LONG spansStarted, joinStatus; // 0 no SPANS join, 1 completed, -1 timed out
	bool frozen;
};

// Zero-initialized process storage survives a late cancellation. No pooled
// object, borrowed string or file handle is accessed by the worker or exporter.
inline State &storage() { static State state = {}; return state; }

inline bool isArchive(const char *name)
{
	if (!name) return false;
	const char *suffix = strrchr(name, '.');
	return suffix && !_stricmp(suffix, ".big");
}

// Query the real mounted descriptor once, never reopen by name or move its
// cursor. A missing identity is unknown, not evidence of a matching archive.
inline void mount(const void *file, int descriptor)
{
	const DWORD previous = GetLastError();
	Identity id = {};
	if (descriptor >= 0)
	{
		const intptr_t handle = _get_osfhandle(descriptor);
		BY_HANDLE_FILE_INFORMATION info;
		if (handle != -1 && GetFileInformationByHandle(reinterpret_cast<HANDLE>(handle), &info))
			id = identity(info);
	}
	auto &s = storage();
	SetLastError(previous);
	AcquireSRWLockExclusive(&s.lock);
	for (auto &entry : s.mounts)
		if (!entry.file)
		{
			entry = {file, id};
			ReleaseSRWLockExclusive(&s.lock);
			return;
		}
	++s.unknownMounts;
	ReleaseSRWLockExclusive(&s.lock);
}

inline void unmount(const void *file)
{
	auto &s = storage();
	AcquireSRWLockExclusive(&s.lock);
	for (auto &entry : s.mounts)
		if (entry.file == file) entry = {};
	ReleaseSRWLockExclusive(&s.lock);
}

inline LONGLONG now()
{
	LARGE_INTEGER qpc;
	return QueryPerformanceCounter(&qpc) ? qpc.QuadPart : 0;
}

inline LONGLONG beginSpan()
{
	InterlockedIncrement(&storage().spansStarted);
	return now();
}

template<size_t N>
inline bool copyName(char (&text)[N], const char *name)
{
	size_t i = 0;
	for (; i + 1 < N && name[i]; ++i)
		text[i] = name[i] == '"' || name[i] == '\r' || name[i] == '\n' ? '?' : name[i];
	text[i] = 0;
	return name[i] != 0;
}

// Publish only after the timed operation. The lock never covers any I/O.
// An unfinished worker request cannot be mistaken for a completed span.
inline void record(LONGLONG begin, int offset, int bytes, int actual, unsigned pack,
	Identity id, const void *file = nullptr, const char *archive = "", const char *asset = "")
{
	const LONGLONG end = now();
	auto &s = storage();
	AcquireSRWLockExclusive(&s.lock);
	if (!s.frozen)
	{
		if (file)
			for (const auto &entry : s.mounts)
				if (entry.file == file) { id = entry.source; break; }
		auto &row = file ? s.members[s.memberCount++ % _countof(s.members)] :
			s.spans[s.spanCount++ % _countof(s.spans)];
		row.begin = begin;
		row.end = end;
		row.source = id;
		row.pack = pack;
		row.offset = offset;
		row.bytes = bytes;
		row.actual = actual;
		row.truncated = copyName(row.archive, archive);
		row.truncated = copyName(row.asset, asset) || row.truncated;
	}
	ReleaseSRWLockExclusive(&s.lock);
}

template<size_t N>
inline void writeRows(FILE *out, const char *kind, const Row (&rows)[N], unsigned count)
{
	for (unsigned i = count > N ? count - static_cast<unsigned>(N) : 0; i < count; ++i)
	{
		const auto &r = rows[i % N];
		fprintf(out, "%s,%u,%d,%lu,%llu,%d,%d,%d,%lld,%lld,%d,%d,\"%s\",\"%s\"\n", kind,
			r.pack, r.source.known, r.source.volume, r.source.index, r.offset, r.bytes, r.actual,
			r.begin, r.end, r.begin > 0 && r.end >= r.begin, r.truncated, r.archive, r.asset);
	}
}

// Normal archive subsystem teardown, after the measured frame loop. Once
// frozen, late worker completions cannot change rows while they are written.
inline void finish()
{
	if (!enabled()) return;
	auto &s = storage();
	AcquireSRWLockExclusive(&s.lock);
	const bool frozen = s.frozen;
	s.frozen = true;
	const unsigned unknown = s.unknownMounts;
	const LONG started = InterlockedCompareExchange(&s.spansStarted, 0, 0);
	const LONG joined = InterlockedCompareExchange(&s.joinStatus, 0, 0);
	ReleaseSRWLockExclusive(&s.lock);
	if (frozen) return;

	char dir[MAX_PATH], path[MAX_PATH];
	DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
	if (!length) length = GetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", dir, sizeof(dir));
	if (!length) length = GetEnvironmentVariableA("RTS_PRODUCER_HITCH_DIR", dir, sizeof(dir));
	if (!length || length >= sizeof(dir)) return OutputDebugStringA("archive-reads: invalid directory.\n");
	const int n = _snprintf(path, sizeof(path), "%s\\archive-reads-%lu-%llu.csv",
		dir, GetCurrentProcessId(), GetTickCount64());
	if (n < 0 || n >= static_cast<int>(sizeof(path))) return OutputDebugStringA("archive-reads: path too long.\n");
	FILE *out = fopen(path, "wx");
	if (!out) return OutputDebugStringA("archive-reads: open failed.\n");
	fprintf(out, "kind,pack,id_known,volume,file_index,offset,requested_bytes,actual_bytes,begin_qpc,end_qpc,qpc_valid,truncated,archive,asset\n");
	writeRows(out, "span", s.spans, s.spanCount);
	writeRows(out, "member", s.members, s.memberCount);
	LARGE_INTEGER frequency = {};
	QueryPerformanceFrequency(&frequency);
	fprintf(out, "# end,member_scope=producer_session,seek_failure=-2,qpc_frequency=%lld,span_join=%ld,span_started=%ld,span_total=%u,span_capacity=%zu,"
		"member_total=%u,member_capacity=%zu,mount_overflow=%u\n", frequency.QuadPart, joined,
		started, s.spanCount, _countof(s.spans), s.memberCount, _countof(s.members), unknown);
	const bool failed = fflush(out) != 0 || ferror(out) != 0;
	if (fclose(out) != 0 || failed) OutputDebugStringA("archive-reads: write failed.\n");
}

} }
#endif
