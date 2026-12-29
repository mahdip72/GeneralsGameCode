/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/NativePerformance.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <process.h>

namespace rts { namespace animation {

// This proof belongs to the live hierarchy, not its animation source.
// The owner can publish it after verifying the complete LOD-0 list.
// No mesh address, controller, pivot or render state is retained.
class ShadowCasterEpoch
{
	using Id = unsigned long long;
	static constexpr Id Editing = 1ull << 63;
	// Ordinary ids and retained ids occupy disjoint ranges. A retained
	// root owns one range of poses. An odd pose is dirty and never escapes
	// Observe. The editing barrier remains independent of both fields.
	static constexpr Id Retained = 1ull << 62;
	static constexpr Id PoseMask = 0xffff;
	Id state = 0;

	// A different thread cannot inspect the scene under the original
	// owner's proof. Never transfer ownership, even if a thread ID recycles.
	static bool OnOwner()
	{
		static std::atomic_flag claimed = ATOMIC_FLAG_INIT;
		static thread_local const bool owner = !claimed.test_and_set(std::memory_order_relaxed);
		return owner;
	}

	// Shared across all template instantiations. Neither range wraps.
	static Id Issue(bool retain)
	{
		static Id next = 1;
		if (!retain) return next == Retained ? 0 : next++;
		static Id nextBinding = Retained;
		if (nextBinding == Editing) return 0;
		const Id id = nextBinding;
		nextBinding += PoseMask + 1;
		return id;
	}

public:
	static bool Enabled()
	{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && (defined(_CPPRTTI) || defined(__cpp_rtti))
		// Hierarchies can be constructed before the game selects its
		// defaults. A pre-startup query must not freeze the game policy.
		if (!rts::performance::UseNativeDefaults()) return false;
		static const bool enabled = rts::performance::IsOne(rts::performance::Option("RTS_CASTER_EPOCHS"));
		return enabled;
#else
		return false;
#endif
	}

	static bool RetainEnabled()
	{
		if (!Enabled()) return false;
		static const bool retain = rts::performance::IsOne(std::getenv("RTS_CASTER_RETAIN")) &&
			rts::performance::IsOne(rts::performance::Option("RTS_CASTER_LANE"));
		return retain;
	}

	// An equal binding proves the complete plain LOD-0 membership and
	// both hidden bits. Only the full token also proves the pose.
	static bool SameBinding(Id previous, Id current)
	{
		return (previous & Retained) && !((previous | current) & (Editing | 1ull)) &&
			!((previous ^ current) & ~PoseMask);
	}

	enum Change { Binding, External, Hidden, AnimationVisibility, World, Reasons };
	struct Counts
	{
		Id issued = 0, reused = 0, rejected = 0, changes[Reasons] = {};
		~Counts()
		{
			if (!issued && !rejected) return;
			const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
			if (!dir || !*dir) return;
			char path[1024];
			const int n = _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\caster-revisions-%d.csv", dir, _getpid());
			if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
			if (FILE *out = std::fopen(path, "wx")) {
				std::fprintf(out, "issued,reused,rejected,binding,external,hidden,animation_visibility,world\n"
					"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n", issued, reused, rejected,
					changes[Binding], changes[External], changes[Hidden], changes[AnimationVisibility], changes[World]);
				std::fclose(out);
			}
		}
	};

	static Counts *Counters()
	{
		static const bool trace = [] {
			const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
			return dir && *dir;
		}();
		if (!trace) return nullptr;
		static thread_local Counts counts;
		return &counts;
	}

	ShadowCasterEpoch() = default;
	ShadowCasterEpoch(const ShadowCasterEpoch &) = delete;
	ShadowCasterEpoch &operator=(const ShadowCasterEpoch &) = delete;

	bool CanObserve() const { return OnOwner() && !(state & Editing); }
	bool Published() const { return (state & ~Editing) != 0; }
	bool WorldPending() const { return (state & (Retained | 1ull)) == (Retained | 1ull); }
	void Invalidate(Change cause)
	{
		if (!Published()) return;
		if (cause == World && (state & Retained)) {
			if (WorldPending()) return;
			state |= 1ull;
		} else {
			// A later visibility or ownership edit must also revoke a
			// dirty binding, including inside a nested animation update.
			state &= Editing;
		}
		if (auto *stats = Counters()) ++stats->changes[cause];
	}
	void OnHiddenWrite(bool wasHidden, bool hidden)
	{
		if (wasHidden != hidden) Invalidate(Hidden);
	}

	// A callback can reenter during replacement, destruction or animation.
	// A nested edit cannot expose the partially published outer hierarchy.
	class Mutation
	{
		ShadowCasterEpoch *outer;
	public:
		Mutation(ShadowCasterEpoch &epoch, bool structural, bool enabled = true)
			: outer(!enabled || (epoch.state & Editing) ? nullptr : &epoch)
		{
			if (outer) outer->state |= Editing;
			if (enabled && structural) epoch.Invalidate(Binding);
		}
		~Mutation() { if (outer) outer->state &= ~Editing; }
		Mutation(const Mutation &) = delete;
		Mutation &operator=(const Mutation &) = delete;
	};

	// Resolve only live slots, with no virtual calls or validation hooks.
	// Exact ownership means every future write reaches this same epoch.
	template<class Owner, class List>
	Id Observe(const Owner *owner, const List &models, bool retain = RetainEnabled())
	{
		if (!CanObserve()) return 0;
		auto *stats = Counters();
		if (WorldPending()) {
			if ((state & PoseMask) != PoseMask) {
				if (stats) ++stats->issued;
				return ++state;
			}
			// Revalidate all bindings and allocate a fresh range on exhaustion.
			state = 0;
		}
		if (state) {
			if (stats) ++stats->reused;
			return state;
		}
		const int count = models.Count();
		if (count <= 0 || count > 16) {
			if (stats) ++stats->rejected;
			return 0;
		}
		for (int i = 0; i < count; ++i) {
			auto *mesh = models[i].Model;
			if (!mesh || !mesh->Is_Plain_Mesh_Of(owner)) {
				if (stats) ++stats->rejected;
				return 0;
			}
		}
		state = Issue(retain);
		if (stats && state) ++stats->issued;
		return state;
	}
};

} } // namespace rts::animation
