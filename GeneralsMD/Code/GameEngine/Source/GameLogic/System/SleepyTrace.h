/*
** Command & Conquer Generals Zero Hour(tm)
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/ProducerCpuPhaseDiagnostics.h"
#include <typeinfo>

namespace zh_update {

// Select the loop specialization once per frame. The ordinary loop has
// neither per-module option checks nor clock reads.
struct UntracedSleepy
{
	template<class Module> void due(const Module &) {}
	void dispatch() {}
	void returned() {}
};

struct SleepyClock
{
	static __int64 read()
	{
		LARGE_INTEGER tick;
		return QueryPerformanceCounter(&tick) ? tick.QuadPart : -1;
	}
};

// Producer only. Adjacent boundaries share one sample, including across
// iterations. BeforeDispatch includes batch preparation and the disabled mask.
// Dispatch includes the prepared consumers and scalar fallback. AfterDispatch
// spans rescheduling, heap maintenance and the next due check.
template<class Clock = SleepyClock>
struct SleepyTrace
{
	enum Segment { Setup, BeforeDispatch, Dispatch, AfterDispatch, Disabled, Tail };
	struct Row
	{
		__int64 begin, end;
		unsigned frame, logicFrame, phase, object;
		Segment segment;
		const std::type_info *type;
	};
	enum { Capacity = 256 };
	static_assert((Capacity & (Capacity - 1)) == 0, "Sleepy trace uses a ring mask");
	Row rows[Capacity], current;
	unsigned long long total, invalidIntervals;
	__int64 frequency, threshold;
	DWORD owner;
	char directory[MAX_PATH];
	bool checked;

	bool active(const rts::producer_cpu::State *producer)
	{
		if (!producer) return false;
		if (!checked)
		{
			checked = true;
			char flag[2];
			if (GetEnvironmentVariableA("RTS_SLEEPY_TRACE", flag, sizeof(flag)) != 1 || flag[0] != '1')
				return false;
			// The session also accepts RTS_FRAME_TIMING_DIR alone. Require an
			// explicit producer directory and its already-validated selection.
			const DWORD n = GetEnvironmentVariableA(producer->hitchTrace ?
				"RTS_PRODUCER_HITCH_DIR" : "RTS_PRODUCER_CPU_PHASE_DIR", directory, sizeof(directory));
			if (!n || n >= sizeof(directory) || strcmp(directory, producer->directory) != 0)
				return false;
			owner = producer->owner;
			frequency = producer->frequency;
			threshold = frequency / 200; // Strictly over 5 ms, in QPC ticks.
			total = invalidIntervals = 0;
		}
		return frequency > 0 && owner == producer->owner && frequency == producer->frequency &&
			strcmp(directory, producer->directory) == 0;
	}

	void beginFrame(unsigned frame, unsigned logicFrame)
	{
		current = {Clock::read(), 0, frame, logicFrame, 0, 0, Setup, nullptr};
	}

	void advance(Segment next)
	{
		const __int64 end = Clock::read();
		if (current.begin < 0 || end < current.begin)
			++invalidIntervals;
		else if (end - current.begin > threshold)
		{
			current.end = end;
			// A disabled update never entered dispatch. Include its requeue.
			if (current.segment == BeforeDispatch && next != Dispatch)
				current.segment = Disabled;
			rows[total++ & (Capacity - 1)] = current;
		}
		current.begin = end;
		current.segment = next;
	}

	template<class Module> void due(const Module &module)
	{
		advance(BeforeDispatch);
		// Only process-lifetime RTTI and scalar values survive the callback.
		// Avoid lazy game name-key registration and defer formatting to export.
		current.type = &typeid(module);
		current.phase = static_cast<unsigned>(module.friend_getNextCallPhase());
		const auto *object = module.friend_getObject();
		current.object = object ? static_cast<unsigned>(object->getID()) : 0;
	}
	void dispatch() { advance(Dispatch); }
	void returned() { advance(AfterDispatch); }
	void endLoop()
	{
		advance(Tail);
		current.type = nullptr;
		current.phase = current.object = 0;
	}
	void endFrame() { advance(Setup); }

	bool write() const
	{
		static const char *const names[] = {
			"setup", "before_dispatch", "dispatch", "after_dispatch", "disabled", "tail"
		};
		char path[MAX_PATH + 96];
		_snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\sleepy-trace-%lu-%lu-%lu.csv",
			directory, GetCurrentProcessId(), owner, GetTickCount());
		FILE *file = _fsopen(path, "w+x", _SH_DENYWR);
		if (!file) return false;
		const unsigned long long first = total > Capacity ? total - Capacity : 0;
		bool ok = fprintf(file, "# schema=sleepy-trace.v1,qpc_frequency=%lld,owner_tid=%lu,threshold_exclusive=%lld\n"
			"sequence,frame,logic_frame,segment,begin_qpc,end_qpc,phase,object_id,module_type\n",
			frequency, owner, threshold) >= 0;
		for (unsigned long long i = first; i < total && ok; ++i)
		{
			const Row &row = rows[i & (Capacity - 1)];
			ok = fprintf(file, "%llu,%u,%u,%s,%lld,%lld,", i + 1, row.frame, row.logicFrame,
				names[row.segment], row.begin, row.end) >= 0;
			if (ok) ok = row.type ?
				fprintf(file, "%u,%u,\"%s\"\n", row.phase, row.object, row.type->name()) >= 0 :
				fprintf(file, ",,\n") >= 0;
		}
		if (ok) ok = fprintf(file, "# end,total=%llu,overwritten=%llu,invalid_intervals=%llu\n",
			total, first, invalidIntervals) >= 0;
		if (fflush(file) != 0 || ferror(file)) ok = false;
		if (fclose(file) != 0) ok = false;
		return ok;
	}

	void finish()
	{
		if (frequency > 0 && !write())
			OutputDebugStringA("sleepy-trace: teardown export failed.\n");
		frequency = 0;
		checked = false;
	}
};
}
