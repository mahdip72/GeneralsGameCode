/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <list>
#include <vector>

// Owner-thread traversal of a list with append-only registration. The list
// remains authoritative for ownership, lookup and serialization. Each system
// stores its own ordinal so equal IDs and immediate pool reuse are harmless.
template<class System>
class ParticleSystemVisits
{
	typedef std::list<System *> List;
	typedef typename List::const_iterator Link;
	static const unsigned Tail = ~0U;

public:
	class Cursor
	{
	public:
		explicit Cursor(ParticleSystemVisits &owner)
			: order(owner), previous(owner.active), link(owner.list.end()), slot(0), erased(false)
		{
			if (!previous) order.compact();
			order.active = this;
			seek();
		}
		~Cursor() { order.active = previous; }

		System *current()
		{
			// A pre-advanced update cursor can lose its successor in a callback.
			if (slot != Tail && !order.dense[slot]) seek();
			erased = false;
			return slot != Tail ? order.dense[slot] : link != order.list.end() ? *link : 0;
		}

		// Rendering borrows the current registration across a draw. Calling
		// current() here would consume a deletion and advance to a successor,
		// possibly even at the same pool address.
		bool stillCurrent() const
		{
			return slot != Tail ? order.dense[slot] != 0 : !erased && link != order.list.end();
		}

		// Update advances BEFORE the callback and captures end irrevocably.
		// Rendering and smudges advance AFTER it and see new tail insertions.
		void advance()
		{
			if (slot != Tail)
			{
				++slot;
				seek();
			}
			else if (!erased && link != order.list.end())
				++link;
			erased = false;
		}

		System *next() const
		{
			Link candidate = link;
			if (slot != Tail)
			{
				for (unsigned i = slot + 1; i < order.used; ++i)
					if (order.dense[i]) return order.dense[i];
				candidate = order.suffix;
			}
			else if (!erased && candidate != order.list.end())
				++candidate;
			return candidate != order.list.end() ? *candidate : 0;
		}

		// Hints never control visitation. A hole just drops the hint. A
		// list-only cursor keeps the old single-successor prefetch.
		System *hint(unsigned distance) const
		{
			if (slot == Tail) return next();
			return distance < order.used - slot ? order.dense[slot + distance] : 0;
		}

	private:
		friend class ParticleSystemVisits<System>;
		Cursor(const Cursor &);
		Cursor &operator=(const Cursor &);
		void seek()
		{
			while (slot < order.used && !order.dense[slot]) ++slot;
			if (slot == order.used)
			{
				slot = Tail;
				link = order.dense.empty() ? order.list.begin() : order.suffix;
			}
		}
		ParticleSystemVisits &order;
		Cursor *previous;
		Link link;
		unsigned slot;
		bool erased;
	};

	explicit ParticleSystemVisits(const List &source)
		: list(source), suffix(source.end()), active(0), used(0), holes(0) {}

	// Called once, before the first registration. Allocation failure is
	// equivalent to switching the optimization off.
	void initialize(unsigned capacity)
	{
		if (!capacity || capacity > 16384 || !dense.empty() || !list.empty() || active) return;
		try { dense.resize(capacity); }
		catch (...) {}
	}

	void appended(Link node)
	{
		if (used < dense.size())
		{
			(*node)->m_visitSlot = used;
			dense[used++] = *node;
			return;
		}
		// A post-advance walk may have lost the last list node while
		// inside a callback. Do not revive a previously captured end.
		for (Cursor *c = active; c; c = c->previous)
			if (c->erased && c->link == list.end()) c->link = node;
		if (dense.empty()) return;
		(*node)->m_visitSlot = Tail;
		if (suffix == list.end()) suffix = node;
	}

	void removing(Link node)
	{
		if (!dense.empty())
		{
			const unsigned slot = (*node)->m_visitSlot;
			if (slot != Tail)
			{
				dense[slot] = 0;
				++holes;
				return;
			}
			if (suffix == node) ++suffix;
		}
		// An overflow walk borrows a live list iterator. Move it before
		// erasure even when a nested walk is deleting an outer cursor's node.
		for (Cursor *c = active; c; c = c->previous)
			if (c->slot == Tail && c->link == node)
			{
				++c->link;
				c->erased = true;
			}
	}

private:
	ParticleSystemVisits(const ParticleSystemVisits &);
	ParticleSystemVisits &operator=(const ParticleSystemVisits &);

	void compact()
	{
		// Never rewrite positions while a callback can resume a walk.
		if (!holes || (used < dense.size() && holes < used / 4)) return;
		unsigned write = 0;
		for (unsigned i = 0; i < used; ++i)
			if (System *system = dense[i])
			{
				if (i != write)
				{
					system->m_visitSlot = write;
					dense[write] = system;
				}
				++write;
			}
		used = write;
		holes = 0;
		while (used < dense.size() && suffix != list.end())
		{
			System *system = *suffix++;
			system->m_visitSlot = used;
			dense[used++] = system;
		}
	}

	const List &list;
	std::vector<System *> dense;
	Link suffix;
	Cursor *active;
	unsigned used, holes;
};
