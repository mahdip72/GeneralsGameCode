/*
** Command & Conquer Generals(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <atomic>
#include <typeinfo>

namespace rts {

// The light pool can recycle a slot without touching scene membership. Keep
// the revision on the stored bit so expiry, friend writes and assignment
// cannot bypass it. Unrelated scenes may invalidate a proof, never grant one.
template<class Value, class Policy>
class SceneLightSwitch
{
	Value value{};
	inline static std::atomic<unsigned long long> revision{1};

public:
	SceneLightSwitch() = default;
	SceneLightSwitch(const SceneLightSwitch &) = default;
	operator Value() const { return value; }
	static unsigned long long current() { return revision.load(std::memory_order_relaxed); }

	SceneLightSwitch &operator=(Value next)
	{
		if (next == value) return *this;
		value = next;
		if (Policy::tracking())
		{
			// Zero permanently retires the compact view on overflow.
			auto old = current();
			while (old && !revision.compare_exchange_weak(old, old + 1, std::memory_order_relaxed)) {}
		}
		return *this;
	}
	SceneLightSwitch &operator=(const SceneLightSwitch &other) { return *this = other.value; }
};

// Owner-thread index into a scene's reference-owning dynamic light list.
// Only list order and concrete type are stable. Always read live bounds.
template<class Light, unsigned int Capacity = 256>
class SceneDynamicLights
{
	template<class Iterator, class List>
	bool prepare(List &list)
	{
		if (state == Dirty)
		{
			count = 0;
			state = Ordinary;
			Iterator it(&list);
			for (it.First(); !it.Is_Done(); it.Next())
			{
				auto *object = it.Peek_Obj();
				// Subclasses can override bounds or transform validation.
				// Decline the whole list before the first lighting callback.
				if (count == Capacity || !object || typeid(*object) != typeid(Light)) return false;
				lights[count++] = static_cast<Light *>(object);
			}
			state = Indexed;
		}
		return state == Indexed;
	}

public:
	struct Counts
	{
		unsigned long long visits = 0, rebuilds = 0, slots = 0, skipped = 0, empty = 0;
	};

	SceneDynamicLights() : count(0), state(Dirty) {}
	// Also stop an in-flight visit before the next borrowed pointer.
	void invalidate() { count = 0; state = Dirty; enabledRevision = 0; }

	// Intersects is a callback-free bounds test on an exact, unparented
	// light. It can refresh lazy bounds, but must not contribute lighting.
	template<class Iterator, class List, class Intersects, class Visit>
	bool visit(List& list, const Intersects& intersects, const Visit& contribute)
	{
		if (!prepare<Iterator>(list)) return false;
		// Most objects miss most lights. Cull the prefix as we check its
		// parents so an empty result only traverses the index once.
		unsigned int i = 0;
		for (; i < count; ++i)
		{
			Light *light = lights[i];
			if (light->Get_Container()) return false;
			if (!light->isEnabled() || !intersects(*light)) continue;
			// Parenting can change without a list edit. A parent update can
			// call scene code, so admit the suffix before the first contribution.
			for (unsigned int j = i + 1; j < count; ++j)
				if (lights[j]->Get_Container()) return false;
			contribute(*light);
			++i;
			break;
		}
		for (; i < count; ++i)
		{
			Light *light = lights[i];
			if (light->isEnabled() && intersects(*light)) contribute(*light);
		}
		return true;
	}

	// Exact lights with a tracked enabled bit only. Keep the original slots
	// for the live suffix if a contribution changes another light.
	template<class Iterator, class List, class Intersects, class Visit>
	bool visitEnabled(List &list, const Intersects &intersects, const Visit &contribute, Counts *stats)
	{
		using Switch = typename Light::EnabledState;
		if (!prepare<Iterator>(list)) return false;
		const auto revision = Switch::current();
		if (!revision) return visit<Iterator>(list, intersects, contribute);
		if (revision != enabledRevision)
		{
			enabledCount = 0;
			for (unsigned i = 0; i < count; ++i)
				if (lights[i]->isEnabled()) enabled[enabledCount++] = i;
			enabledRevision = revision;
			if (stats) ++stats->rebuilds;
		}
		if (stats)
		{
			++stats->visits;
			stats->slots += count;
			stats->skipped += count - enabledCount;
			if (!enabledCount) ++stats->empty;
		}
		bool admitted = false;
		for (unsigned i = 0; i < enabledCount; ++i)
		{
			const unsigned slot = enabled[i];
			Light *light = lights[slot];
			if (!admitted && light->Get_Container()) return false;
			if (!intersects(*light)) continue;
			if (!admitted)
			{
				// Disabled lights do not read their parents even on the
				// ordinary list path. Admit all live parents before emitting.
				for (unsigned j = i + 1; j < enabledCount; ++j)
					if (lights[enabled[j]]->Get_Container()) return false;
				admitted = true;
			}
			contribute(*light);
			if (!enabledRevision) return true; // membership was invalidated
			if (Switch::current() != revision)
			{
				for (unsigned j = slot + 1; j < count; ++j)
				{
					Light *next = lights[j];
					if (next->isEnabled() && intersects(*next)) contribute(*next);
				}
				return true;
			}
		}
		return true;
	}

private:
	Light *lights[Capacity];
	unsigned int count;
	enum { Dirty, Indexed, Ordinary } state;
	unsigned long long enabledRevision = 0;
	unsigned enabledCount = 0;
	unsigned enabled[Capacity];
};

} // namespace rts
