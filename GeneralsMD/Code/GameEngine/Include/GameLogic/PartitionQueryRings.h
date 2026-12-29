/*
** Command & Conquer Generals Zero Hour(tm)
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <cstdint>
#include <cstddef>
#include <intrin.h>

// Owner-only hints for the outward search. A bit records a nonempty cell at
// the original radius-vector ordinal, never a module, filter or distance.
// Occupancy edits invalidate all rings. Changes within a nonempty cell need
// only the ordinary linked-row invalidation.
class PartitionQueryRings
{
	struct Entry
	{
		const void *manager;
		std::uint64_t generation, mask;
		int x, y, radius;
		unsigned count;
	};
	static constexpr unsigned Slots = 2048;
	Entry entries[Slots] = {};
	std::uint64_t generation = 1;

public:
	struct Counts
	{
		unsigned long long builds, hits, skipped, interruptions, repeatedContacts, reusedFootprints;
		unsigned long long packedPairs, packedDuplicates, packedSpills, packedSingles, packedRows;
	};
	Counts *counts = nullptr;

	void invalidate()
	{
		// A wrapped epoch permanently disables reuse.
		if (generation)
			++generation;
	}

	template<class Manager, class Offsets, class Visit>
	void visit(Manager *manager, int x, int y, int radius, const Offsets &offsets, const Visit &consume)
	{
		visitWithLookup(manager, x, y, radius, offsets, consume,
			[manager](int cx, int cy) { return manager->getCellAt(cx, cy); });
	}

	// A cached hit already knows which offsets are occupied. Only probe
	// unknown offsets, checking the generation after each live callback.
	template<class Manager, class Offsets, class Visit, class Lookup>
	void visitWithLookup(Manager *manager, int x, int y, int radius, const Offsets &offsets,
		const Visit &consume, const Lookup &lookup)
	{
		const std::uint64_t start = generation;
		std::size_t ordinal = 0;
		const auto length = offsets.size();
		if (start && length <= 64) {
			const unsigned index = static_cast<unsigned>(x) * 73u +
				static_cast<unsigned>(y) * 601u + static_cast<unsigned>(radius);
			Entry &entry = entries[index % Slots];
			if (entry.generation == start && entry.manager == manager &&
				entry.x == x && entry.y == y && entry.radius == radius && entry.count == length) {
				// A nested traversal may replace the slot without changing
				// occupancy. Retain the original mask across callbacks.
				std::uint64_t mask = entry.mask;
				if (counts) ++counts->hits;
				unsigned long bit;
				while (_BitScanForward64(&bit, mask)) {
					if (counts) counts->skipped += bit - ordinal;
					mask &= mask - 1;
					ordinal = bit + 1;
					const auto &offset = offsets[bit];
					if (auto *cell = manager->getCellAt(x + offset.x, y + offset.y))
						consume(cell);
					if (start != generation)
						break;
				}
				if (start == generation) {
					if (counts) counts->skipped += length - ordinal;
					return;
				}
			} else {
				std::uint64_t mask = 0;
				while (ordinal < length) {
					const auto &offset = offsets[ordinal++];
					auto *cell = lookup(x + offset.x, y + offset.y);
					if (!cell || !cell->getFirstCoiInCell())
						continue;
					mask |= std::uint64_t(1) << (ordinal - 1);
					consume(cell);
					if (start != generation)
						break;
				}
				if (start == generation) {
					entry = {manager, start, mask, x, y, radius, static_cast<unsigned>(length)};
					if (counts) ++counts->builds;
					return;
				}
			}
			if (counts) ++counts->interruptions;
		}

		// A filter changed occupancy, or the ring cannot be cached.
		// Continue at the exact next offset, including newly filled cells.
		for (; ordinal < length; ++ordinal) {
			const auto &offset = offsets[ordinal];
			if (auto *cell = lookup(x + offset.x, y + offset.y))
				consume(cell);
		}
	}
};
