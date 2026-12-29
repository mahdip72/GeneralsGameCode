/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#define RTS_HAS_MESH_TASK_PAGE 1

#include "Lib/NativePerformance.h"
#include "NativeCategoryPlan.h"
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <process.h>
#include <xmmintrin.h>

namespace rts::render {

inline bool MeshTaskPageEnabled()
{
#if defined(RTS_DEBUG) || defined(WWDEBUG)
	return false;
#else
	if (!performance::UseNativeDefaults()) return false;
	static const bool requested = performance::IsOne(performance::Option("RTS_MESH_TASK_PAGE"));
	return requested;
#endif
}

inline bool CategoryPlanEnabled()
{
	if (!MeshTaskPageEnabled()) return false;
	static const bool requested = performance::IsOne(std::getenv("RTS_CATEGORY_PLAN"));
	return requested;
}

inline bool RigidPageEnabled()
{
	if (!MeshTaskPageEnabled()) return false;
	static const bool requested = performance::IsOne(std::getenv("RTS_RIGID_PAGE")) &&
		performance::IsOne(performance::Option("RTS_DRAW_STREAM")) &&
		performance::IsOne(performance::Option("RTS_WORLD_STREAM")) &&
		performance::IsOne(performance::Option("RTS_OWNER_VIEW"));
	return requested;
}

inline bool RigidRunWriterEnabled()
{
	if (!MeshTaskPageEnabled()) return false;
	static const bool requested = performance::IsOne(performance::Option("RTS_RIGID_RUN_WRITER")) &&
		performance::IsOne(performance::Option("RTS_DRAW_STREAM")) &&
		performance::IsOne(performance::Option("RTS_WORLD_STREAM")) &&
		performance::IsOne(performance::Option("RTS_OWNER_VIEW"));
	return requested;
}

inline bool SkinSubmitEnabled()
{
	if (!MeshTaskPageEnabled()) return false;
	static const bool requested = performance::IsOne(std::getenv("RTS_SKIN_SUBMIT")) &&
		performance::IsOne(performance::Option("RTS_MESH_STATE_STREAM")) &&
		performance::IsOne(performance::Option("RTS_MESH_WRITER")) &&
		performance::IsOne(performance::Option("RTS_OWNER_STREAM")) &&
		performance::IsOne(performance::Option("RTS_OWNER_VIEW")) &&
		performance::IsOne(performance::Option("RTS_WORLD_STREAM"));
	return requested;
}

struct MeshTaskPageCounts
{
	unsigned long long pushed = 0, linked = 0, growths = 0, peak = 0;
	unsigned long long runs = 0, appended = 0, restored = 0, cleared = 0;
	unsigned long long direct = 0;
	unsigned long long writerRuns = 0, writerAppended = 0, writerDirect = 0;
	unsigned long long planReads = 0, planHits = 0;
	unsigned long long skinStarts = 0, skinContinued = 0, skinWritten = 0;
	unsigned long long skinSubmitted = 0, skinFlushed = 0, skinBypass = 0;

	static MeshTaskPageCounts *Current()
	{
		static const bool enabled = [] {
			const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
			return dir && *dir;
		}();
		if (!enabled) return nullptr;
		static thread_local MeshTaskPageCounts counts;
		return &counts;
	}

	~MeshTaskPageCounts()
	{
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!dir || !*dir) return;
		char path[1024];
		const int n = _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\mesh-task-page-%d.csv", dir, _getpid());
		if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
		if (FILE *out = std::fopen(path, "wx")) {
			std::fprintf(out, "pushed,linked,growths,peak,runs,appended,restored,cleared,"
				"skin_starts,skin_continued,skin_written,skin_submitted,skin_flushed,skin_bypass,direct_rigid,"
				"writer_runs,writer_appended,writer_direct,plan_reads,plan_hits\n"
				"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
				pushed, linked, growths, peak, runs, appended, restored, cleared,
				skinStarts, skinContinued, skinWritten, skinSubmitted, skinFlushed, skinBypass, direct,
				writerRuns, writerAppended, writerDirect, planReads, planHits);
			std::fclose(out);
		}
	}
};

// The category owns one stack. While rendering, [0,Count) is unvisited
// and [Capacity-Deferred,Capacity) holds earlier skin overflows, both read
// backwards. Callback prepends always go on the linked prefix. No callback
// can reallocate the stack or overwrite a pending element.
template<class Polygon, class Mesh, auto Resize = &std::realloc>
class MeshTaskPage
{
	struct Entry {
		Polygon *Renderer;
		Mesh *Leaf;
		Polygon *Peek_Polygon_Renderer() const { return Renderer; }
		Mesh *Peek_Mesh() const { return Leaf; }
	};
	struct Release {
		void operator()(Mesh *mesh) const { mesh->Release_Ref(); }
	};
	using Held = std::unique_ptr<Mesh, Release>;
	Entry *Entries = nullptr;
	std::unique_ptr<CategoryPlanSlot[]> Plan;
	unsigned short Count = 0, Capacity = 0, Deferred = 0;

	static unsigned AccountRun(unsigned retired)
	{
		if (auto *stats = MeshTaskPageCounts::Current()) {
			++stats->runs;
			stats->appended += retired;
		}
		return retired;
	}

	static void WarmLeaf(const Entry &task)
	{
		// The page holds the leaf. Touch only addresses here, not future
		// transform, light or range values which still require live reads.
		_mm_prefetch(reinterpret_cast<const char *>(task.Leaf), _MM_HINT_T0);
		task.Leaf->Prefetch_Native_Lighting();
		_mm_prefetch(reinterpret_cast<const char *>(task.Renderer), _MM_HINT_T0);
	}

	bool Grow()
	{
		if (Capacity == Limit) return false;
		const unsigned size = Capacity ? Capacity * 2u : 8u;
		void *block = Resize(Entries, size * sizeof(Entry));
		if (!block) return false;
		Entries = static_cast<Entry *>(block);
		Capacity = static_cast<unsigned short>(size);
		// Only allocate alongside page growth, never under a draw pin. A
		// cold or unavailable plan needs no changes to the live task stack.
		Plan.reset(CategoryPlanEnabled() ? new (std::nothrow) CategoryPlanSlot[size] : nullptr);
		if (auto *stats = MeshTaskPageCounts::Current()) ++stats->growths;
		return true;
	}

public:
	static constexpr unsigned Limit = 1024;
	MeshTaskPage() = default;
	MeshTaskPage(const MeshTaskPage &) = delete;
	MeshTaskPage &operator=(const MeshTaskPage &) = delete;
	~MeshTaskPage() { (std::free)(Entries); } // Category drains before destruction.

	bool Push(Polygon *renderer, Mesh *mesh)
	{
		if (Count == Capacity && !Grow()) return false;
		mesh->Add_Ref();
		Entries[Count++] = {renderer, mesh};
		if (auto *stats = MeshTaskPageCounts::Current()) {
			++stats->pushed;
			if (Count > stats->peak) stats->peak = Count;
		}
		return true;
	}

	bool Any() const { return Count || Deferred; }
	bool CanPushWithoutGrowth() const { return !Deferred && Count < Capacity; }
	Entry *Head() const { return Count ? Entries + Count - 1 : nullptr; }
	Entry *Next(Entry *task) const { return task == Entries ? nullptr : task - 1; }
	bool HasRoom() const { return true; } // Retirement never needs a free list.

	CategoryPlanSlot *PlanFor(const Entry *task) const
	{
		return Plan ? Plan.get() + (task - Entries) : nullptr;
	}

	bool StartRigidPage(bool writer = false) const
	{
		if (Count < 4 || (!writer && !RigidPageEnabled())) return false;
		// Render already warmed the first pair. Extend to a four-leaf lead.
		WarmLeaf(Entries[Count - 3]);
		WarmLeaf(Entries[Count - 4]);
		return true;
	}

	void WarmRigidPage(const Entry *current = nullptr) const
	{
		const unsigned left = current ? static_cast<unsigned>(current - Entries) + 1 : Count;
		if (left > 4) WarmLeaf(Entries[left - 5]);
		if (left <= 2) return;
		// Halfway to consumption, the embedded pointers should be hot.
		// Both getters are direct. Do not dereference either pointee or
		// keep a borrow across even a non-final release.
		auto *leaf = Entries[left - 3].Leaf;
		if (!leaf->Is_Attached_Plain_Mesh()) return;
		if (auto *parent = leaf->Get_Container())
			_mm_prefetch(reinterpret_cast<const char *>(parent), _MM_HINT_T0);
		if (auto *model = leaf->Peek_Model())
			_mm_prefetch(reinterpret_cast<const char *>(model), _MM_HINT_T0);
	}

	// A clear can move deferred entries over the active slot. Keep its
	// reference separately until draw, release, or an ordered restoration.
	Held Take(Entry *task, Entry *, Entry *)
	{
		--Count;
		return Held(task->Leaf);
	}
	void Restore(Held &active, Entry *task, Entry *&, Entry *)
	{
		Entries[Capacity - ++Deferred] = {task->Renderer, active.release()};
		if (auto *stats = MeshTaskPageCounts::Current()) ++stats->restored;
	}
	void Retire(Held &active, bool) { active.reset(); }

	// The writer uses a private reverse cursor. Only direct leaf reads,
	// pinned non-emitting appends and non-final releases can occur here.
	// Publish the unconsumed tail before the caller can service a miss.
	template<class Append>
	unsigned ConsumeRun(Append append)
	{
		const unsigned start = Count;
		struct Cursor {
			unsigned short &count;
			unsigned left;
			~Cursor() { count = static_cast<unsigned short>(left); }
		} cursor{Count, start};
		Entry *const first = Entries;
		while (cursor.left) {
			Entry *task = first + cursor.left - 1;
			if (!append(task)) break;
			--cursor.left;
			task->Leaf->Release_Ref();
		}
		return AccountRun(start - cursor.left);
	}

	// On decline, leave precisely the current task for the ordinary path.
	template<class Append>
	unsigned Consume(Append append)
	{
		const unsigned start = Count;
		while (Count) {
			Entry *task = Entries + Count - 1;
			if (!append(task)) break;
			--Count;
			task->Leaf->Release_Ref();
		}
		return AccountRun(start - Count);
	}

	void Merge()
	{
		if (!Deferred) return;
		std::memmove(Entries + Count, Entries + Capacity - Deferred, Deferred * sizeof(Entry));
		Count += Deferred;
		Deferred = 0;
	}
	void ClearOne()
	{
		if (auto *stats = MeshTaskPageCounts::Current()) ++stats->cleared;
		Entries[--Count].Leaf->Release_Ref();
	}
	template<class Visit>
	void VisitPending(Visit visit) const
	{
		for (unsigned i = 0; i < Deferred; ++i) visit(Entries[Capacity - 1 - i]);
		for (unsigned i = Count; i; --i) visit(Entries[i - 1]);
	}
};
}
#endif
