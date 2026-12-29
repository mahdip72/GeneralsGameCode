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

////////////////////////////////////////////////////////////////////////////////
//																																						//
//  (c) 2001-2003 Electronic Arts Inc.																				//
//																																						//
////////////////////////////////////////////////////////////////////////////////

//----------------------------------------------------------------------------
//
//                       Westwood Studios Pacific.
//
//                       Confidential Information
//                Copyright (C) 2001 - All Rights Reserved
//
//----------------------------------------------------------------------------
//
// Project:   Generals
//
// Module:    Game Engine Common
//
// File name: ArchiveFileSystem.cpp
//
// Created:   11/26/01 TR
//
//----------------------------------------------------------------------------

//----------------------------------------------------------------------------
//         Includes
//----------------------------------------------------------------------------

#include "PreRTS.h"
#if defined(_WIN64)
#include "Lib/NativePerformanceWin.h"
#endif
#include "Common/ArchiveFile.h"
#include "Common/ArchiveFileSystem.h"
#include "Common/AsciiString.h"
#include "Common/PerfTimer.h"
#if defined(_WIN64) && RTS_ZEROHOUR
#include "Common/ArtArchiveReadAhead.h"
#include "Common/ArchiveReadTrace.h"
#include "Common/GlobalData.h"
#include <new>
#include <stdio.h>
#include <windows.h>

namespace
{
	const Int kControlBarPro2160Width = 3840;
	const Int kControlBarPro2160Height = 2160;
}
#endif


//----------------------------------------------------------------------------
//         Externals
//----------------------------------------------------------------------------



//----------------------------------------------------------------------------
//         Defines
//----------------------------------------------------------------------------



//----------------------------------------------------------------------------
//         Private Types
//----------------------------------------------------------------------------

#if defined(_WIN64) && RTS_ZEROHOUR
// One startup pass on independent handles. The worker sees only copied
// absolute paths, block priorities and a stop event. It never touches the pooled
// File objects, the archive seek cursors, the renderer or the asset cache.
namespace {
struct ArtReadContext
{
	char paths[rts::art_read_ahead::PackCount][MAX_PATH] = {};
	unsigned completed[rts::art_read_ahead::PackCount] = {};
	rts::art_read_ahead::ReadPlan plans[rts::art_read_ahead::PackCount];
	rts::art_read_ahead::SpanMap spanMaps[rts::art_read_ahead::PackCount];
	rts::art_read_ahead::ResidualArt residual[rts::art_read_ahead::Effects];
	unsigned byPass[rts::art_read_ahead::PassCount] = {};
	bool sharedStart = false;
	bool ambientFirst = false;
	bool openersFirst = false;
	bool requestBurst = false;
	bool requestSpans = false;
	bool residualSpans = false;
	bool actionSpans = false;
	bool reactionSpans = false;
	bool ambienceSpans = false;
	bool extendSpans = false;
	bool shellSpans = false;
	bool coverSounds = false;
	bool forceCombatSpans = false;
	bool adaptSpans = false;
	bool artStart = false;
	bool earlySound = false;
	bool soundStart = false;
	bool traceProgress = false;
	// finish() may have to return before a cancelled disk read drains.
	// These are the only mutable counters available to the caller then.
	// Publish the completed request count and byte count as a single pair.
	alignas(8) LONG64 published[rts::art_read_ahead::PackCount] = {};
	alignas(8) LONG64 eligible[rts::art_read_ahead::PackCount] = {};
	alignas(8) LONG64 residualEligible[rts::art_read_ahead::Effects] = {};
	LONG scratchCapacity = 0;
	unsigned planned = 0;
	unsigned soundPlanned = 0;
	unsigned failures = 0;
	bool expired = false;
	LONG references = 1;
	HANDLE cancel = nullptr;
	HANDLE thread = nullptr;
	ULONGLONG startTime = 0;
	ULONGLONG memoryBefore = 0, memoryAfter = 0;
	LARGE_INTEGER planning = {}, begin = {}, end = {};

	// The last reference can outlive engine shutdown. No pool, CRT objects
	// or game cleanup callbacks are involved in releasing the context.
	void release()
	{
		if (InterlockedDecrement(&references) != 0) return;
		if (cancel) CloseHandle(cancel);
		VirtualFree(this, 0, MEM_RELEASE);
	}

	static ULONGLONG availableMemory()
	{
		MEMORYSTATUSEX memory = {};
		memory.dwLength = sizeof(memory);
		return GlobalMemoryStatusEx(&memory) ? memory.ullAvailPhys : 0;
	}

	void start(const ArchiveFileMap &mounted, const std::set<const ArchiveFile *> &roots)
	{
		using namespace rts::art_read_ahead;
		startTime = GetTickCount64();
		QueryPerformanceCounter(&planning);
		bool any = false;
		char flag[2] = {};
		const bool prioritize = GetEnvironmentVariableA("RTS_ZH_ART_PRIORITY", flag, sizeof(flag)) != 1 || flag[0] != '0';
		artStart = prioritize && rts::performance::Enabled("RTS_ART_START");
		const bool sounds = warmSoundPacks(
			rts::performance::Enabled("RTS_SOUND_READ_AHEAD"),
			TheGlobalData->m_audioOn && (TheGlobalData->m_soundsOn || TheGlobalData->m_sounds3DOn),
			availableMemory());
		const bool soundPriority = sounds && prioritize &&
			rts::performance::Enabled("RTS_SOUND_PRIORITY");
		earlySound = soundPriority &&
			rts::performance::Enabled("RTS_SOUND_EARLY");
		soundStart = earlySound &&
			rts::performance::Enabled("RTS_SOUND_START");
		sharedStart = soundStart && artStart &&
			rts::performance::Enabled("RTS_ARCHIVE_START");
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		// A present override (even "0", empty or malformed) opts out of
		// automatic selection. Evaluate every switch before combining them.
		bool configured = false;
		const auto requested = [this, &configured](const char *name) {
			char value[2] = {};
			const DWORD length = GetEnvironmentVariableA(name, value, sizeof(value));
			if (length || GetEnvironmentVariableA(name, nullptr, 0) != 0) configured = true;
			return useSharedOption(sharedStart, rts::performance::UseNativeDefaults(), length == 1 ? value : nullptr);
		};
		ambientFirst = requested("RTS_AMBIENT_FIRST");
		openersFirst = requested("RTS_ARCHIVE_OPENERS");
		requestBurst = requested("RTS_ARCHIVE_BURST");
		const bool sparse = requested("RTS_ARCHIVE_SPANS");
		const bool action = requested("RTS_ARCHIVE_ACTION");
		const bool extend = requested("RTS_ARCHIVE_LOAD");
		const bool shell = requested("RTS_ARCHIVE_SHELL");
		const bool combat = requested("RTS_ARCHIVE_COMBAT");
		const bool adapt = requested("RTS_ARCHIVE_ADAPT");
		const bool cover = requested("RTS_ARCHIVE_COVER");
		// The game data loaded after startup can re-enable the shell map.
		// Honor a direct launch even when it leaves the stock map selected.
		const bool directLaunch = TheGlobalData->m_commandLineData.hasRenderedBattleDiagnosticRequest() ||
			TheGlobalData->m_initialFile.isNotEmpty() || TheGlobalData->m_loadSaveGame.isNotEmpty() ||
			!TheGlobalData->m_simulateReplays.empty();
		const bool modified = TheGlobalData->m_modBIG.isNotEmpty() || TheGlobalData->m_modDir.isNotEmpty();
		const bool menu = stockShell(TheGlobalData->m_shellMapOn, modified,
			TheGlobalData->m_shellMapName.str(), directLaunch);
		StockPacks packs;
		if (sharedStart && !configured && !modified)
			for (const auto &entry : mounted)
				packs.visit(identify(entry.first.str(), true, TheGlobalData->m_musicOn, true),
					entry.second && roots.count(entry.second) != 0);
		const bool automatic = preferStockSpans(sharedStart, rts::performance::UseNativeDefaults(),
			modified, TheGlobalData->m_shellMapOn && !menu && !directLaunch, configured,
			packs.complete(TheGlobalData->m_musicOn));
		// Resolving the tail switch must not disable automatic span selection.
		residualSpans = useResidualArt(automatic, menu,
			rts::performance::Enabled("RTS_ARCHIVE_RESIDUAL"));
		// This opt-in only reorders automatic action reads. It must not
		// count as an explicit loader override or inherit native defaults.
		const DWORD reactions = GetEnvironmentVariableA("RTS_ARCHIVE_REACTIONS", flag, sizeof(flag));
		reactionSpans = useReactionOrder(automatic, menu, reactions == 1 ? flag : nullptr);
		// An explicit reaction plan owns the prefix when both are enabled.
		const DWORD ambience = GetEnvironmentVariableA("RTS_ARCHIVE_AMBIENCE", flag, sizeof(flag));
		ambienceSpans = useAmbienceOrder(automatic, menu, reactionSpans, ambience == 1 ? flag : nullptr);
		requestSpans = sparse || automatic;
		actionSpans = requestSpans && (action || automatic);
		extendSpans = requestSpans && (extend || automatic);
		shellSpans = requestSpans && (shell || automatic) && menu;
		coverSounds = requestSpans && (cover || automatic);
		forceCombatSpans = requestSpans && combat;
		adaptSpans = requestSpans && adapt;
#endif
		traceProgress = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", nullptr, 0) != 0 ||
			GetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", nullptr, 0) != 0 ||
			GetEnvironmentVariableA("RTS_PRODUCER_HITCH_DIR", nullptr, 0) != 0;
		for (const auto &entry : mounted)
		{
			if (!entry.second) continue;
			const char *path = entry.first.str();
			const Pack pack = identify(path, sounds, sharedStart && TheGlobalData->m_musicOn, sharedStart);
			if (pack == PackCount || *paths[pack]) continue;
			char absolute[MAX_PATH];
			const DWORD count = GetFullPathNameA(path, MAX_PATH, absolute, nullptr);
			if (count < 3 || count >= MAX_PATH || absolute[1] != ':' || absolute[2] != '\\')
				continue;
			if (requestSpans) plans[pack].spans = &spanMaps[pack];
			if (residualSpans && pack < Effects)
			{
				residual[pack].pack = pack;
				plans[pack].residual = &residual[pack];
			}
			plans[pack].coverSounds = coverSounds;
			plans[pack].prioritizeReactions = reactionSpans && pack == Effects;
			plans[pack].prioritizeAmbience = ambienceSpans && pack == Effects;
			if (shellSpans) plans[pack].shellPack = pack;
			if (pack == TreeTextures)
			{
				entry.second->planTreeReads(plans[pack]);
				if (!plans[pack].treeBudget()) continue;
			}
			else if (pack == OpeningTracks)
			{
				// Only immutable locations cross to the reader. The real audio
				// open still resolves overrides and starts playback on schedule.
				for (const char *name : { "data\\audio\\tracks\\chi_01.mp3",
					"data\\audio\\tracks\\gla_01.mp3", "data\\audio\\tracks\\usa_01.mp3" })
				{
					AsciiString archive;
					UnsignedInt offset = 0, size = 0;
					if (entry.second->getReadLocation(name, archive, offset, size))
						plans[pack].hintOpeningTrack(offset, size);
				}
				if (!plans[pack].openingCharge()) continue;
			}
			memcpy(paths[pack], absolute, count + 1);
			if (prioritize && pack < Effects)
			{
				entry.second->planArtReads(plans[pack], artStart);
				if (artStart) plans[pack].limitArtStart();
			}
			if (soundPriority && pack >= Effects && pack < OpeningTracks)
				entry.second->planSoundReads(plans[pack], earlySound, soundStart);
			if (sharedStart && pack < OpeningTracks) plans[pack].shareOpening(pack);
			any = true;
		}
		if (!any) return;
		cancel = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		if (!cancel) return;
		InterlockedIncrement(&references);
		thread = CreateThread(nullptr, 0, run, this, 0, nullptr);
		if (!thread) release();
	}

	bool done()
	{
		if (WaitForSingleObject(cancel, 0) != WAIT_TIMEOUT) return true;
		expired = GetTickCount64() - startTime >= rts::art_read_ahead::MaxMilliseconds;
		return expired;
	}

	DWORD readBlock(HANDLE file, void *scratch, DWORD offset, DWORD bytes)
	{
		OVERLAPPED op = {};
		op.Offset = offset;
		DWORD count = 0;
		if (ReadFile(file, scratch, bytes, nullptr, &op))
			return GetOverlappedResult(file, &op, &count, FALSE) ? count : 0;
		if (GetLastError() != ERROR_IO_PENDING) return 0;
		// One outstanding operation per private file, so the file handle
		// itself signals completion. A stop concurrent with ReadFile is
		// observed here even if it arrived before the operation was queued.
		const HANDLE events[] = {cancel, file};
		const DWORD wait = WaitForMultipleObjects(2, events, FALSE,
			rts::art_read_ahead::remainingMilliseconds(GetTickCount64() - startTime));
		if (wait != WAIT_OBJECT_0 + 1)
		{
			if (wait == WAIT_TIMEOUT) expired = true;
			CancelIoEx(file, &op);
		}
		// The worker alone drains cancellation before releasing or reusing
		// its stack OVERLAPPED and scratch buffer, even after owner timeout.
		return GetOverlappedResult(file, &op, &count, TRUE) ? count : 0;
	}

	static DWORD WINAPI run(void *context)
	{
		using namespace rts::art_read_ahead;
		auto &work = *static_cast<ArtReadContext *>(context);
		QueryPerformanceCounter(&work.begin);
		work.memoryBefore = availableMemory();
		void *scratch = nullptr;
		if ((work.requestBurst || work.requestSpans) && canBurst(work.memoryBefore))
			scratch = VirtualAlloc(nullptr, BurstBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
		const bool burst = scratch != nullptr;
		// With smaller scratch, ordinary visits use single chunks and
		// selected spans split at the same limit without changing coverage.
		if (!scratch) scratch = VirtualAlloc(nullptr, ChunkBytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
		if (work.traceProgress && scratch)
			InterlockedExchange(&work.scratchCapacity, burst ? BurstBytes : ChunkBytes);
		// A small, timed portion of the first map's assets is needed by the
		// first battle. Do not put those reads behind unrelated disk traffic.
		// Keep a single outstanding request and drop to background priority
		// even mid-pack. The original cancellation and join limits still apply.
		bool background = !work.sharedStart;
		if (scratch && (!background || SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN)))
		{
			HANDLE files[PackCount] = {};
			const bool traceSpans = work.requestSpans && rts::archive_trace::enabled();
			rts::archive_trace::Identity identities[PackCount] = {};
			unsigned lengths[PackCount] = {};
			// Charge each pack once, regardless of its visit count.
			unsigned spanRuns = 0;
			const bool combined = work.shellSpans && work.coverSounds;
			for (unsigned n = 0; n < PackCount && !work.done(); ++n)
			{
				const unsigned i = work.requestSpans ? SpanOrder[n] : n;
				char *path = work.paths[i];
				if (!*path) continue;
				const char root[] = {path[0], ':', '\\', 0};
				if (!localPath(path, GetDriveTypeA(root), GetFileAttributesA) ||
					availableMemory() < 2ULL * (i < Effects ? MaxBytes : WithSound) || work.done())
					continue;
				// Use the ordinary file cache. FILE_FLAG_SEQUENTIAL_SCAN can
				// evict pages behind the reader before the game needs them.
				HANDLE file = CreateFileA(path, GENERIC_READ,
					FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
					nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
				if (file == INVALID_HANDLE_VALUE)
				{
					++work.failures;
					continue;
				}
				BY_HANDLE_FILE_INFORMATION info;
				LARGE_INTEGER size;
				if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, &info) ||
					!localAttributes(info.dwFileAttributes) || !GetFileSizeEx(file, &size) ||
					!canRead(size.QuadPart, 0))
				{
					++work.failures;
					CloseHandle(file);
					continue;
				}
				const bool art = i < Effects || i == TreeTextures;
				unsigned charge = i >= OpeningTracks ?
					work.plans[i].openingCharge() : static_cast<unsigned>(size.QuadPart);
				SpanEstimate estimate;
				if (work.requestSpans)
				{
					estimate = work.plans[i].estimateSpans(static_cast<unsigned>(size.QuadPart), burst);
					if (!estimate.fits(work.planned, spanRuns, combined))
					{
						CloseHandle(file);
						continue;
					}
					charge = estimate.bytes;
				}
				if (!canRead(charge, art ? work.planned - work.soundPlanned : work.soundPlanned,
					art ? MaxBytes : MaxSoundBytes))
				{
					if (i < OpeningTracks) ++work.failures;
					CloseHandle(file);
					continue;
				}
				files[i] = file;
				if (traceSpans) identities[i] = rts::archive_trace::identity(info);
				lengths[i] = static_cast<unsigned>(size.QuadPart);
				work.planned += charge;
				if (!art) work.soundPlanned += charge;
				if (work.requestSpans)
				{
					spanRuns += estimate.runs;
					if (work.traceProgress)
						InterlockedExchange64(&work.eligible[i], (static_cast<LONG64>(estimate.requests) << 32) | charge);
				}
			}
			unsigned requests[PackCount] = {};
			unsigned initialBytes = 0;
			unsigned residualLeft = MaxResidualBytes;
			SpanMap tailPages;
			ReadPlan tail;
			tail.spans = &tailPages;
			const unsigned first = work.sharedStart ? Initial : work.artStart ? ArtStart : work.soundStart ? SoundStart : Combat;
			for (unsigned p = first; p < PassCount && !work.done(); ++p)
			{
				if (work.requestSpans && p != Initial) break; // No later full-pack sweep.
				if (p == SoundStart && !work.soundStart) continue;
				const bool prioritizeAmbient = p == General && work.ambientFirst &&
					((files[Effects] && work.plans[Effects].hasGeneral(lengths[Effects])) ||
					 (files[ExpansionEffects] && work.plans[ExpansionEffects].hasGeneral(lengths[ExpansionEffects])));
				const Pass pass = static_cast<Pass>(p);
				const unsigned packs = !work.requestSpans ? visitCount(pass, burst) :
					work.reactionSpans ? ReactionSpanVisitCount :
					work.actionSpans || work.shellSpans ? ActionSpanVisitCount : SpanVisitCount;
				const SpanVisit *spanVisits = work.shellSpans ? ShellSpanVisits : SpanVisits;
				const unsigned visits = packs + (work.residualSpans ? ResidualPackCount : 0);
				for (unsigned n = 0; n < visits && !work.done(); ++n)
				{
					if (!work.shellSpans && n == SpanOpenerCount &&
						(work.actionSpans || work.forceCombatSpans || work.adaptSpans))
						spanVisits = selectSpanVisits(work.forceCombatSpans, work.adaptSpans,
							GetTickCount64() - work.startTime, work.completed[TreeTextures] +
							work.completed[OpeningTracks], work.planned, work.actionSpans, work.reactionSpans);
					const SpanVisit span = n >= packs ? SpanVisit{static_cast<unsigned>(ResidualOrder[n - packs])} :
						work.requestSpans ? spanVisits[n] : SpanVisit{PackCount};
					const PackVisit visit = work.requestSpans ? PackVisit{span.pack, Initial, Initial} :
						visitAt(pass, n, work.earlySound, prioritizeAmbient, burst, work.openersFirst);
					const unsigned i = visit.pack;
					if (i >= PackCount) continue;
					const HANDLE file = files[i];
					if (!file || work.completed[i] == lengths[i]) continue;
					// Preserve the separate memory budgets in every pass.
					const unsigned budget = (i < Effects ? MaxBytes : WithSound) + (burst ? BurstBytes : 0);
					if (availableMemory() < 2ULL * budget)
					{
						SetEvent(work.cancel);
						break;
					}
					// Wait until every ordinary visit has run. Only still-open,
					// admitted packs can contribute, under the original deadline.
					const ReadPlan *plan = &work.plans[i];
					if (n >= packs)
					{
						const SpanEstimate extra = tail.prepareResidual(*plan, lengths[i], burst,
							work.planned, spanRuns, residualLeft);
						if (!extra.bytes) continue;
						work.planned += extra.bytes;
						spanRuns += extra.runs;
						residualLeft -= extra.bytes;
						if (work.traceProgress)
							InterlockedExchange64(&work.residualEligible[i],
								(static_cast<LONG64>(extra.requests) << 32) | extra.bytes);
						plan = &tail;
					}
					const unsigned before = work.completed[i];
					const bool ok = plan->readRange(visit.first, visit.last, burst, lengths[i], work.completed[i],
						[&work]() { return work.done(); },
						[&work, file, scratch, i, p, burst, combined, &background, &initialBytes, &requests, traceSpans, &identities]
						(unsigned offset, unsigned bytes) -> DWORD {
							const unsigned priorityCharge = (burst || work.requestSpans) ? bytes : 1;
							if (!background && (p != Initial ||
								!spanInitialBudget(GetTickCount64() - work.startTime, initialBytes, priorityCharge,
									work.planned, work.extendSpans, combined)))
							{
								if (!SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN))
								{
									SetEvent(work.cancel);
									return 0;
								}
								background = true;
							}
							const LONGLONG requestBegin = traceSpans ? rts::archive_trace::beginSpan() : 0;
							const DWORD read = work.readBlock(file, scratch, offset, bytes);
							if (traceSpans)
								rts::archive_trace::record(requestBegin, static_cast<int>(offset), static_cast<int>(bytes),
									static_cast<int>(read), i, identities[i]);
							if (!background) initialBytes += read;
							if (work.traceProgress && read == bytes)
							{
								const LONG64 progress = (static_cast<LONG64>(++requests[i]) << 32) |
									(work.completed[i] + read);
								InterlockedExchange64(&work.published[i], progress);
							}
							return read;
						}, span.part);
					work.byPass[visit.first] += work.completed[i] - before;
					if (!ok)
					{
						if (!work.done()) ++work.failures;
						CloseHandle(file);
						files[i] = nullptr;
					}
				}
			}
			for (HANDLE file : files)
				if (file) CloseHandle(file);
			if (background) SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
		}
		else ++work.failures;
		if (scratch) VirtualFree(scratch, 0, MEM_RELEASE);
		work.memoryAfter = availableMemory();
		QueryPerformanceCounter(&work.end);
		work.release();
		return 0;
	}

	void finish()
	{
		if (!thread) return;
		LARGE_INTEGER cutoff = {}, joined = {};
		QueryPerformanceCounter(&cutoff);
		const bool finished = rts::art_read_ahead::stopAndJoin(cancel, thread);
		CloseHandle(thread);
		if (requestSpans && rts::archive_trace::enabled())
			InterlockedExchange(&rts::archive_trace::storage().joinStatus, finished ? 1 : -1);
		if (!traceProgress) return;
		QueryPerformanceCounter(&joined);

		char dir[MAX_PATH];
		DWORD length = GetEnvironmentVariableA("RTS_PRODUCER_CPU_PHASE_DIR", dir, sizeof(dir));
		if (!length) length = GetEnvironmentVariableA("RTS_FRAME_TIMING_DIR", dir, sizeof(dir));
		if (!length) length = GetEnvironmentVariableA("RTS_PRODUCER_HITCH_DIR", dir, sizeof(dir));
		if (!length || length >= sizeof(dir)) return;
		char path[MAX_PATH];
		// On timeout never inspect worker-owned state. Report each last
		// published block separately from a completed read-ahead receipt.
		if (!finished || requestBurst || requestSpans)
		{
			const int size = _snprintf(path, sizeof(path), "%s\\archive-%s-%lu-%llu.csv",
				dir, !finished ? "progress" : (requestSpans ? "spans" : "burst"), GetCurrentProcessId(), startTime);
			if (size < 0 || size >= static_cast<int>(sizeof(path))) return;
			if (FILE *file = fopen(path, "wx"))
			{
				const LONG scratch = InterlockedCompareExchange(&scratchCapacity, 0, 0);
				fprintf(file, "planning_qpc,cutoff_qpc,return_qpc,pack,published_bytes,published_requests,scratch_bytes%s%s%s\n",
					requestSpans ? ",eligible_bytes,eligible_requests,shell_plan,action_plan,extended_load,cover_sounds" : "",
					residualSpans ? ",residual_eligible_bytes,residual_eligible_requests" : "",
					requestSpans ? ",reaction_plan,ambience_plan" : "");
				for (unsigned i = 0; i < rts::art_read_ahead::PackCount; ++i)
				{
					const LONG64 progress = InterlockedCompareExchange64(&published[i], 0, 0);
					fprintf(file, "%lld,%lld,%lld,%u,%u,%u,%ld", planning.QuadPart, cutoff.QuadPart, joined.QuadPart, i,
						static_cast<unsigned>(progress), static_cast<unsigned>(progress >> 32), scratch);
					if (requestSpans)
					{
						const LONG64 extra = residualSpans && i < rts::art_read_ahead::Effects ?
							InterlockedCompareExchange64(&residualEligible[i], 0, 0) : 0;
						const LONG64 admitted = InterlockedCompareExchange64(&eligible[i], 0, 0) + extra;
						fprintf(file, ",%u,%u,%d,%d,%d,%d", static_cast<unsigned>(admitted),
							static_cast<unsigned>(admitted >> 32), shellSpans, actionSpans && !shellSpans, extendSpans, coverSounds);
						if (residualSpans)
							fprintf(file, ",%u,%u", static_cast<unsigned>(extra), static_cast<unsigned>(extra >> 32));
						fprintf(file, ",%d,%d", reactionSpans, ambienceSpans);
					}
					fputc('\n', file);
				}
				fclose(file);
			}
			if (!finished) return;
		}
		const int written = _snprintf(path, sizeof(path), "%s\\art-read-ahead-%lu-%llu.csv",
			dir, GetCurrentProcessId(), startTime);
		if (written < 0 || written >= static_cast<int>(sizeof(path))) return;
		if (FILE *file = fopen(path, "wx"))
		{
			using namespace rts::art_read_ahead;
			const unsigned sounds = completed[Effects] + completed[ExpansionEffects] +
				completed[Voices] + completed[ExpansionVoices] + completed[OpeningTracks];
			fprintf(file, "begin_qpc,end_qpc,cutoff_qpc,joined_qpc,expired,failures,planned_bytes,"
				"completed_bytes,w3d_bytes,textures_bytes,w3dzh_bytes,textureszh_bytes,"
				"available_bytes_before,available_bytes_after,combat_bytes,general_bytes,remaining_bytes,planning_qpc,sound_planned_bytes,sound_bytes,opening_track_bytes,tree_tile_bytes\n"
				"%lld,%lld,%lld,%lld,%d,%u,%u,%u,%u,%u,%u,%u,%llu,%llu,%u,%u,%u,%lld,%u,%u,%u,%u\n",
				begin.QuadPart, end.QuadPart, cutoff.QuadPart, joined.QuadPart, expired, failures, planned,
				completed[Models] + completed[Textures] + completed[ExpansionModels] + completed[ExpansionTextures] + completed[TreeTextures] + sounds,
				completed[Models], completed[Textures], completed[ExpansionModels], completed[ExpansionTextures],
				memoryBefore, memoryAfter, byPass[Initial] + byPass[ArtStart] + byPass[SoundStart] + byPass[Combat], byPass[General], byPass[Remaining],
				planning.QuadPart, soundPlanned, sounds, completed[OpeningTracks], completed[TreeTextures]);
			fclose(file);
		}
	}
};
}

struct ArchiveFileSystem::ArtReadAhead
{
	ArtReadContext *context = nullptr;

	void start(const ArchiveFileMap &mounted, const std::set<const ArchiveFile *> &roots)
	{
		void *storage = VirtualAlloc(nullptr, sizeof(ArtReadContext), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
		if (!storage) return;
		context = ::new (storage) ArtReadContext;
		context->start(mounted, roots);
	}

	~ArtReadAhead()
	{
		if (!context) return;
		context->finish();
		context->release();
	}
};

void ArchiveFileSystem::finishArtReadAhead()
{
	m_artReadAhead.reset();
}
#endif


//----------------------------------------------------------------------------
//         Private Data
//----------------------------------------------------------------------------



//----------------------------------------------------------------------------
//         Public Data
//----------------------------------------------------------------------------

ArchiveFileSystem *TheArchiveFileSystem = nullptr;


//----------------------------------------------------------------------------
//         Private Prototypes
//----------------------------------------------------------------------------



//----------------------------------------------------------------------------
//         Private Functions
//----------------------------------------------------------------------------



//----------------------------------------------------------------------------
//         Public Functions
//----------------------------------------------------------------------------

//------------------------------------------------------
// ArchivedFileInfo
//------------------------------------------------------
ArchiveFileSystem::ArchiveFileSystem()
{
}

ArchiveFileSystem::~ArchiveFileSystem()
{
#if defined(_WIN64) && RTS_ZEROHOUR
	finishArtReadAhead();
	rts::archive_trace::finish();
#endif
	ArchiveFileMap::iterator iter = m_archiveFileMap.begin();
	while (iter != m_archiveFileMap.end()) {
		ArchiveFile *file = iter->second;
		delete file;
		iter++;
	}
}

void ArchiveFileSystem::loadIntoDirectoryTree(ArchiveFile *archiveFile, Bool overwrite)
{
#if defined(_WIN64) && RTS_ZEROHOUR
	const AsciiString archiveName = archiveFile->getName();
	if (!isArchiveEligibleForResolution(archiveName, 0, 0))
		m_2160Archives.insert(archiveFile);
	if (archiveName.find('\\') == nullptr && archiveName.find('/') == nullptr)
		m_zeroHourRootArchives.insert(archiveFile);
#endif

	FilenameList filenameList;

	archiveFile->getFileListInDirectory("", "", "*", filenameList, TRUE);

	FilenameListIter it = filenameList.begin();

	while (it != filenameList.end())
	{
		ArchivedDirectoryInfo *dirInfo = &m_rootDirectory;

		AsciiString path;
		AsciiString token;
		AsciiString tokenizer = *it;
		tokenizer.toLower();
		Bool infoInPath = tokenizer.nextToken(&token, "\\/");

		while (infoInPath && (!token.find('.') || tokenizer.find('.')))
		{
			path.concat(token);
			path.concat('\\');

			ArchivedDirectoryInfoMap::iterator tempiter = dirInfo->m_directories.find(token);
			if (tempiter == dirInfo->m_directories.end())
			{
				dirInfo = &(dirInfo->m_directories[token]);
				dirInfo->m_path = path;
				dirInfo->m_directoryName = token;
			}
			else
			{
				dirInfo = &tempiter->second;
			}

			infoInPath = tokenizer.nextToken(&token, "\\/");
		}

		ArchivedFileLocationMap::iterator fileIt;
		if (overwrite)
		{
			// When overwriting, try place the new value at the beginning of the key list.
			fileIt = dirInfo->m_files.find(token);
		}
		else
		{
			// Append to the end of the key list.
			fileIt = dirInfo->m_files.end();
		}

		dirInfo->m_files.insert(fileIt, std::make_pair(token, archiveFile));

#if defined(DEBUG_LOGGING) && ENABLE_FILESYSTEM_LOGGING
		{
			const stl::const_range<ArchivedFileLocationMap> range = stl::get_range(dirInfo->m_files, token, 0);
			if (range.distance() >= 2)
			{
				ArchivedFileLocationMap::const_iterator rangeIt0;
				ArchivedFileLocationMap::const_iterator rangeIt1;

				if (overwrite)
				{
					rangeIt0 = range.begin;
					rangeIt1 = std::next(rangeIt0);

					DEBUG_LOG(("ArchiveFileSystem::loadIntoDirectoryTree - adding file %s, archived in %s, overwriting same file in %s",
						it->str(),
						rangeIt0->second->getName().str(),
						rangeIt1->second->getName().str()
					));
				}
				else
				{
					rangeIt1 = std::prev(range.end);
					rangeIt0 = std::prev(rangeIt1);

					DEBUG_LOG(("ArchiveFileSystem::loadIntoDirectoryTree - adding file %s, archived in %s, overwritten by same file in %s",
						it->str(),
						rangeIt1->second->getName().str(),
						rangeIt0->second->getName().str()
					));
				}
			}
			else
			{
				DEBUG_LOG(("ArchiveFileSystem::loadIntoDirectoryTree - adding file %s, archived in %s", it->str(), archiveFile->getName().str()));
			}
		}
#endif

		it++;
	}
}

void ArchiveFileSystem::loadMods()
{
	if (TheGlobalData->m_modBIG.isNotEmpty())
	{
		ArchiveFile *archiveFile = openArchiveFile(TheGlobalData->m_modBIG.str());

		if (archiveFile != nullptr) {
			DEBUG_LOG(("ArchiveFileSystem::loadMods - loading %s into the directory tree.", TheGlobalData->m_modBIG.str()));
			loadIntoDirectoryTree(archiveFile, TRUE);
			m_archiveFileMap[TheGlobalData->m_modBIG] = archiveFile;
			DEBUG_LOG(("ArchiveFileSystem::loadMods - %s inserted into the archive file map.", TheGlobalData->m_modBIG.str()));
		}
		else
		{
			DEBUG_LOG(("ArchiveFileSystem::loadMods - could not openArchiveFile(%s)", TheGlobalData->m_modBIG.str()));
		}
	}

	if (TheGlobalData->m_modDir.isNotEmpty())
	{
		MAYBE_UNUSED Bool ret = loadBigFilesFromDirectory(TheGlobalData->m_modDir, "*.big", TRUE);
		(void)ret;
		DEBUG_ASSERTLOG(ret, ("loadBigFilesFromDirectory(%s) returned FALSE!", TheGlobalData->m_modDir.str()));
	}
#if defined(_WIN64) && RTS_ZEROHOUR
	// Command-line mode and the final set of startup archives are known now.
	char setting[2] = {};
	if (!TheGlobalData->m_headless && !m_artReadAhead &&
		!(GetEnvironmentVariableA("RTS_ZH_ART_READ_AHEAD", setting, sizeof(setting)) == 1 && setting[0] == '0') &&
		rts::art_read_ahead::canStart(ArtReadContext::availableMemory()))
	{
		m_artReadAhead.reset(new (std::nothrow) ArtReadAhead);
		if (m_artReadAhead) m_artReadAhead->start(m_archiveFileMap, m_zeroHourRootArchives);
	}
#endif
}

Bool ArchiveFileSystem::doesFileExist(const Char *filename, FileInstance instance) const
{
#if defined(_WIN64) && RTS_ZEROHOUR
	return getArchiveFile(filename, instance) != nullptr;
#else
	ArchivedDirectoryInfoResult result = const_cast<ArchiveFileSystem*>(this)->getArchivedDirectoryInfo(filename);

	if (!result.valid())
		return false;

	stl::const_range<ArchivedFileLocationMap> range = stl::get_range(result.dirInfo->m_files, result.lastToken, instance);

	return range.valid();
#endif
}

ArchivedDirectoryInfo* ArchiveFileSystem::friend_getArchivedDirectoryInfo(const Char* directory)
{
	ArchivedDirectoryInfoResult result = getArchivedDirectoryInfo(directory);

	return result.dirInfo;
}

ArchiveFileSystem::ArchivedDirectoryInfoResult ArchiveFileSystem::getArchivedDirectoryInfo(const Char* directory)
{
	ArchivedDirectoryInfoResult result;
	ArchivedDirectoryInfo* dirInfo = &m_rootDirectory;

	AsciiString token;
	AsciiString tokenizer = directory;
	tokenizer.toLower();
	Bool infoInPath = tokenizer.nextToken(&token, "\\/");

	while (infoInPath && (!token.find('.') || tokenizer.find('.')))
	{
		ArchivedDirectoryInfoMap::iterator tempiter = dirInfo->m_directories.find(token);
		if (tempiter != dirInfo->m_directories.end())
		{
			dirInfo = &tempiter->second;
			infoInPath = tokenizer.nextToken(&token, "\\/");
		}
		else
		{
			// the directory doesn't exist
			result.dirInfo = nullptr;
			result.lastToken = AsciiString::TheEmptyString;
			return result;
		}
	}

	result.dirInfo = dirInfo;
	result.lastToken = token;
	return result;
}

File * ArchiveFileSystem::openFile(const Char *filename, Int access, FileInstance instance)
{
	ArchiveFile* archive = getArchiveFile(filename, instance);

	if (archive == nullptr)
		return nullptr;

	return archive->openFile(filename, access);
}

Bool ArchiveFileSystem::getFileInfo(const AsciiString& filename, FileInfo *fileInfo, FileInstance instance) const
{
	if (fileInfo == nullptr) {
		return FALSE;
	}

	if (filename.isEmpty()) {
		return FALSE;
	}

	ArchiveFile* archive = getArchiveFile(filename, instance);

	if (archive == nullptr)
		return FALSE;

	return archive->getFileInfo(filename, fileInfo);
}

ArchiveFile* ArchiveFileSystem::getArchiveFile(const AsciiString& filename, FileInstance instance) const
{
	ArchivedDirectoryInfoResult result = const_cast<ArchiveFileSystem*>(this)->getArchivedDirectoryInfo(filename.str());

	if (!result.valid())
		return nullptr;

#if defined(_WIN64) && RTS_ZEROHOUR
	stl::const_range<ArchivedFileLocationMap> range =
		stl::get_range(result.dirInfo->m_files, result.lastToken);
#else
	stl::const_range<ArchivedFileLocationMap> range =
		stl::get_range(result.dirInfo->m_files, result.lastToken, instance);
#endif

	if (!range.valid())
		return nullptr;

#if defined(_WIN64) && RTS_ZEROHOUR
	const Int width = TheGlobalData ? TheGlobalData->m_xResolution : 0;
	const Int height = TheGlobalData ? TheGlobalData->m_yResolution : 0;
	// All archive instances retain their legacy ordering at UHD. At lower
	// resolutions, most files have no 2160p override; keep that hot path O(1).
	if (width >= kControlBarPro2160Width && height >= kControlBarPro2160Height)
	{
		const stl::const_range<ArchivedFileLocationMap> original =
			stl::get_range(result.dirInfo->m_files, result.lastToken, instance);
		return original.valid() ? original.get()->second : nullptr;
	}
	if (instance == 0 && m_2160Archives.find(range.begin->second) == m_2160Archives.end())
		return range.begin->second;

	Bool hasRootAlternative = FALSE;
	for (ArchivedFileLocationMap::const_iterator it = range.begin; it != range.end; ++it)
	{
		if (m_2160Archives.find(it->second) != m_2160Archives.end())
			continue;
		// Root archives belong to this title. The paired Generals install may
		// contain an older localized file with the same path; it is not a
		// replacement for a Zero Hour-specific 2160p localization.
		if (m_zeroHourRootArchives.find(it->second) != m_zeroHourRootArchives.end())
		{
			hasRootAlternative = TRUE;
			break;
		}
	}
	if (!hasRootAlternative)
	{
		const stl::const_range<ArchivedFileLocationMap> original =
			stl::get_range(result.dirInfo->m_files, result.lastToken, instance);
		return original.valid() ? original.get()->second : nullptr;
	}
	for (ArchivedFileLocationMap::const_iterator it = range.begin; it != range.end; ++it)
	{
		if (m_2160Archives.find(it->second) != m_2160Archives.end())
			continue;
		if (instance == 0)
			return it->second;
		--instance;
	}
	return nullptr;
#else
	return range.get()->second;
#endif
}

#if defined(_WIN64) && RTS_ZEROHOUR
Bool ArchiveFileSystem::isArchiveEligibleForResolution(
	const AsciiString& archiveName, Int width, Int height)
{
	const Char *basename = archiveName.str();
	for (const Char *p = basename; *p != 0; ++p)
	{
		if (*p == '\\' || *p == '/')
			basename = p + 1;
	}
	if (_stricmp(basename, "340_ControlBarPro-Fix2160ZH.big") == 0 ||
		_stricmp(basename, "340_ControlBarPro2160ZH.big") == 0)
		return width >= kControlBarPro2160Width && height >= kControlBarPro2160Height;
	return TRUE;
}
#endif

void ArchiveFileSystem::getFileListInDirectory(const AsciiString& currentDirectory, const AsciiString& originalDirectory, const AsciiString& searchName, FilenameList &filenameList, Bool searchSubdirectories) const
{
	ArchiveFileMap::const_iterator it = m_archiveFileMap.begin();
	while (it != m_archiveFileMap.end()) {
		it->second->getFileListInDirectory(currentDirectory, originalDirectory, searchName, filenameList, searchSubdirectories);
		it++;
	}
}
