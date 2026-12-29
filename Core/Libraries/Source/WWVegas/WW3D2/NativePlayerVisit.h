/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <xmmintrin.h>
#include "Lib/NativePerformance.h"

namespace rts { namespace render {

inline bool PlayerVisitEnabled()
{
	static const bool enabled = performance::IsOne(performance::Option("RTS_VISIT_STREAM"));
	return enabled;
}

inline bool PlayerHintReuseEnabled()
{
	if (!performance::UseNativeDefaults()) return false;
	static const bool requested = performance::IsOne(performance::Option("RTS_SCENE_HINT_REUSE"));
	return requested && PlayerVisitEnabled();
}

inline bool PlayerPoseHintsEnabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (!performance::UseNativeDefaults()) return false;
	static const bool requested = performance::IsOne(std::getenv("RTS_POSE_HINT"));
	return requested && PlayerVisitEnabled();
#else
	return false;
#endif
}

// The renderer follows three unrelated allocations before even reaching a
// player's meshes. Remember just their integer addresses for the x64 CPU's
// non-faulting PREFETCHT0 instruction. These predictions can be arbitrarily
// stale, including after a map change. Never dereference them, call methods
// through them, or use a match to omit a live query.
struct PlayerVisitPrefetch
{
	void operator()(std::uintptr_t line) const
	{
		_mm_prefetch(reinterpret_cast<const char *>(line), _MM_HINT_T0);
	}
};

class PlayerVisitTable
{
	using Address = std::uintptr_t;
	struct Entry
	{
		Address key, drawable, object, partition;
		Address leaves[4];
	};
	static_assert(sizeof(Entry) == 64, "One cache line per player object");
	static constexpr unsigned Capacity = 4096;
	Entry records[Capacity] = {};

	// Keep the hot bucket-sort record one line wide. Only a rendering
	// thread with the pose option needs the extra integer predictions.
	struct PoseLines { Address state, children, tree, root; };
	struct Release { void operator()(void *p) const noexcept { (std::free)(p); } };
	std::unique_ptr<PoseLines[], Release> poses{PlayerPoseHintsEnabled() ?
		static_cast<PoseLines *>((std::calloc)(Capacity, sizeof(PoseLines))) : nullptr};

	// Large units regularly visit more than four leaves. The optional
	// second line also remembers the actual user data address, which can
	// be several lines away from the start of the drawable.
	struct Tail { Address info, leaves[7]; };
	static_assert(sizeof(Tail) == 64, "One additional line per slot");
	std::unique_ptr<Tail[], Release> tails;

	Entry &slot(Address key)
	{
		const unsigned hash = static_cast<unsigned>(key >> 4) * 2654435761u;
		return records[hash >> 20];
	}

public:
	explicit PlayerVisitTable(bool extended = false) :
		tails(extended ? static_cast<Tail *>((std::calloc)(Capacity, sizeof(Tail))) : nullptr)
	{}

	// Warm the bucket-sort pointer chain without consulting future objects.
	template<class Hint>
	bool gather(const void *actor, Hint hint)
	{
		const Address key = reinterpret_cast<Address>(actor);
		hint(key);
		hint(key + 192);
		const Entry &e = slot(key);
		if (!key || e.key != key) return false;
		hint(e.drawable);
		hint(e.object);
		if (tails) {
			const Address info = tails[&e - records].info;
			if (info) hint(info);
		}
		return true;
	}

	void remember(const void *actor, const void *drawable, const void *object, const void *partition,
		const void *info = nullptr)
	{
		const Address key = reinterpret_cast<Address>(actor);
		Entry &e = slot(key);
		if (e.key != key) {
			e.key = key;
			e.leaves[0] = 0;
			if (poses) poses[&e - records].state = 0;
		}
		e.drawable = reinterpret_cast<Address>(drawable);
		e.object = reinterpret_cast<Address>(object);
		e.partition = reinterpret_cast<Address>(partition);
		if (tails) tails[&e - records].info = reinterpret_cast<Address>(info);
	}

	template<class Hint>
	unsigned prepare(const void *actor, Hint hint)
	{
		const Address key = reinterpret_cast<Address>(actor);
		const Entry &e = slot(key);
		if (!key || e.key != key) return 0;
		hint(key + 64);
		hint(key + 128);
		hint(e.drawable);
		hint(e.object);
		if (e.partition) hint(e.partition + 96);
		if (poses) {
			const auto &p = poses[&e - records];
			if (p.state) {
				hint(p.state);
				hint(p.children);
				hint(p.children + 63);
				hint(p.tree);
				hint(p.tree + 64);
				hint(p.root);
				hint(p.root + 47);
			}
		}
		unsigned used = 0;
		const auto sweep = [&](const auto &leaves) {
			for (Address leaf : leaves) {
				if (!leaf) break;
				// Sweep the embedded transform, bounds and model pointer.
				hint(leaf);
				hint(leaf + 64);
				hint(leaf + 128);
				hint(leaf + 192);
				++used;
			}
		};
		sweep(e.leaves);
		if (tails) {
			const Tail &tail = tails[&e - records];
			if (tail.info) hint(tail.info);
			if (used == 4) sweep(tail.leaves);
		}
		return used;
	}

	// A render callback may enter another scene, evict our slot or replace
	// children. The outer visit resumes at its original insertion position
	// only when its record is still present.
	class Capture
	{
		inline static thread_local Capture *active = nullptr;
		Capture *previous;
		Entry *target;
		PoseLines *lines;
		Tail *tail;
		Address key;
		Address *next;
		unsigned remaining = 4;
		unsigned hinted;
	public:
		Capture(PlayerVisitTable &table, const void *actor, unsigned prepared = 0) :
			previous(active), target(&table.slot(reinterpret_cast<Address>(actor))),
			lines(table.poses ? &table.poses[target - table.records] : nullptr),
			tail(table.tails ? &table.tails[target - table.records] : nullptr),
			key(reinterpret_cast<Address>(actor)), next(target->leaves), hinted(prepared)
		{
			active = this;
			if (target->key == key) {
				target->leaves[0] = 0;
				if (lines) lines->state = 0;
			}
		}
		Capture(const Capture &) = delete;
		Capture &operator=(const Capture &) = delete;
		~Capture() { active = previous; }

		// A prediction can only suppress redundant CPU hints, never a
		// hierarchy query. Nested actors and displaced slots start cold.
		static unsigned priorHints(const void *actor)
		{
			const Capture *visit = active;
			return visit && visit->key == reinterpret_cast<Address>(actor) &&
				visit->target->key == visit->key ? visit->hinted : 0;
		}

		// The animation update may have replaced the tree. Record only the
		// current top-level actor, after its callbacks. The next visit uses
		// these addresses as CPU hints and never follows a saved pointer.
		template<class Tree>
		static void pose(const void *actor, const void *state, const void *children, const Tree *tree)
		{
			Capture *visit = active;
			if (!visit || !visit->lines || visit->key != reinterpret_cast<Address>(actor) ||
				visit->target->key != visit->key || !tree || tree->Num_Pivots() <= 0) return;
			*visit->lines = {reinterpret_cast<Address>(state), reinterpret_cast<Address>(children),
				reinterpret_cast<Address>(tree), reinterpret_cast<Address>(&tree->Get_Transform(0))};
		}

		static void leaf(const void *bits)
		{
			Capture *visit = active;
			if (!visit || !visit->remaining || visit->target->key != visit->key) return;
			*visit->next++ = reinterpret_cast<Address>(bits);
			// Only a full prefix exposes the tail. Terminate it immediately
			// so shrinking to exactly four leaves drops every old prediction.
			if (!--visit->remaining && visit->tail) {
				visit->next = visit->tail->leaves;
				visit->remaining = 7;
				visit->tail = nullptr;
			}
			if (visit->remaining) *visit->next = 0;
		}
	};
};

} }
