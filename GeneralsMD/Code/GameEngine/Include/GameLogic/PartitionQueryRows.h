/*
** Command & Conquer Generals Zero Hour(tm)
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <cstdint>

// Owner-only acceleration of the existing serial COI walk. Store a bounded
// prefix in linked-list order, never any mutable object state or query results.
// The two cell link mutators invalidate the row before modifying the list.
template<class Cell, class Link, class Module, unsigned Slots = 1021, unsigned Width = 16>
class PartitionQueryRows
{
	struct Entry {
		Link *link;
		Module *module;
	};
	struct Row {
		const Cell *cell;
		std::uint64_t revision;
		unsigned count;
		Link *tail;
		Entry entries[Width];
	};
	Row rows[Slots] = {};

	Row &slot(const Cell *cell)
	{
		// The default prime slot count is coprime to the cell stride.
		// Hash the address directly. A collision only evicts a prefix.
		return rows[reinterpret_cast<std::uintptr_t>(cell) % Slots];
	}

	Row *obtain(const Cell *cell, Link *first)
	{
		Row &row = slot(cell);
		if (row.cell != cell) {
			// Reserve one increment for invalidation. A saturated slot
			// simply falls back to the list, never reusing a revision.
			if (row.revision >= ~std::uint64_t(0) - 1)
				return nullptr;
			++row.revision;
			Link *link = first;
			unsigned count = 0;
			while (link && count < Width) {
				row.entries[count++] = {link, link->getModule()};
				link = link->getNextCoi();
			}
			row.count = count;
			row.tail = link;
			row.cell = cell;
		}
		return &row;
	}

	template<bool Stable, class Visit>
	static void walk(PartitionQueryRows *cache, Cell *source, const Visit &visit)
	{
		Link *link = source->getFirstCoiInCell();
		if (cache && link) {
			Row *row = cache->obtain(source, link);
			if (row) {
				const auto revision = row->revision;
				const unsigned count = row->count;
				link = row->tail;
				for (unsigned i = 0; i < count; ++i) {
					// Capture the current link before the callback. Even a
					// nested refill of this same cell can replace the entry.
					const Entry current = row->entries[i];
					visit(current.module);
					if (!Stable && row->revision != revision) {
						// Discard the entire cached suffix, including tail.
						link = current.link->getNextCoi();
						break;
					}
				}
			}
		}
		for (; link; link = link->getNextCoi())
			visit(link->getModule());
	}

public:
	// Only for non-reentrant collectors with space reserved for every
	// member. No filter, callback or allocation may change a link here.
	template<class Visit>
	void collectStable(Cell *source, const Visit &visit)
	{
		walk<true>(this, source, visit);
	}

	template<class Visit>
	static void visitLive(PartitionQueryRows *cache, Cell *source, const Visit &visit)
	{
		walk<false>(cache, source, visit);
	}

	void invalidate(const Cell *cell)
	{
		Row &row = slot(cell);
		if (row.cell == cell) {
			row.cell = nullptr;
			++row.revision;
		}
	}
};
