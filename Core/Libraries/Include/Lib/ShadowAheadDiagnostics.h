/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <cstdint>
#include <cstring>

namespace rts {

// Producer-only exposure measurement. An address is a prediction key, never
// dereferenced or used to authorize rendering. Each candidate uses the first
// changed rigid pose observed before a player flush, just as an immutable
// worker request would. Only an actual classification trains a later hint.
class ShadowAheadProbe
{
	using Id = unsigned long long;
	struct Slot
	{
		std::uintptr_t key = 0;
		Id learned = 0, captured = 0;
		unsigned group, table, faces, controls;
		unsigned char previous[48], world[48], box[24], light[12], floor[4];
	};
	Slot slots[8192]{};
	Id display = 0, previousFrame = 0;
	unsigned group = 0, count = 0, sample = 0;
	long long starts[64]{};
	bool pending = false;

	Slot &Find(std::uintptr_t key)
	{
		return slots[(static_cast<unsigned>(key >> 4) * 2654435761u) >> 19];
	}

public:
	struct Row
	{
		Id displays = 0, candidates = 0, full = 0, groups = 0, classified = 0;
		Id captured = 0, geometry = 0, exact = 0, timed = 0, lead = 0, samples = 0, ticks = 0;
	};
	Row rows[2];
	Row *row = nullptr;
	bool collecting = false;
	inline static thread_local ShadowAheadProbe *active = nullptr;

	void Begin(unsigned frame)
	{
		row = &rows[display && frame == previousFrame];
		++display;
		++row->displays;
		previousFrame = frame;
		group = count = 0;
		collecting = pending = false;
	}

	template<class Matrix, class Box>
	void Capture(const Matrix &world, const Box &box, unsigned controls)
	{
		static_assert(sizeof(Matrix) == 48 && sizeof(Box) == 24);
		const auto key = reinterpret_cast<std::uintptr_t>(&world);
		auto &slot = Find(key);
		if (slot.key != key || display - slot.learned > 8 ||
			slot.captured == display || slot.controls != controls ||
			!std::memcmp(slot.previous, &world, sizeof(world))) return;
		if (group >= 64 || count == 1024) { ++row->full; return; }
		++count;
		++row->candidates;
		slot.captured = display;
		slot.group = group;
		std::memcpy(slot.world, &world, sizeof(world));
		std::memcpy(slot.box, &box, sizeof(box));
		pending = true;
	}

	template<class Clock>
	void Flush(const Clock &clock)
	{
		if (!pending) return;
		starts[group++] = clock();
		++row->groups;
		pending = false;
	}

	// Sample the interval from inverse through classification, including
	// intervening owner work. This measures an upper bound, not a speedup.
	bool Sample()
	{
		// Vary the selected leaf across repeating 16-slot caster layouts.
		// This probe has no connection to either game random stream.
		sample = 1664525u * sample + 1013904223u;
		return (sample >> 28) == 0;
	}

	template<class Matrix, class Box, class Vector, class Clock>
	void Classified(const Matrix &world, const Box &box, const Vector &light, float floor,
		unsigned table, unsigned faces, unsigned controls, long long begin, const Clock &clock)
	{
		static_assert(sizeof(Matrix) == 48 && sizeof(Box) == 24 && sizeof(Vector) == 12);
		const long long end = begin > 0 ? clock() : 0;
		++row->classified;
		const auto key = reinterpret_cast<std::uintptr_t>(&world);
		auto &slot = Find(key);
		if (slot.key == key && slot.captured == display && slot.group < group)
		{
			++row->captured;
			if (!std::memcmp(slot.world, &world, sizeof(world)) &&
				!std::memcmp(slot.box, &box, sizeof(box)))
			{
				++row->geometry;
				if (table && slot.table == table && slot.faces == faces && slot.controls == controls &&
					!std::memcmp(slot.light, &light, sizeof(light)) && !std::memcmp(slot.floor, &floor, sizeof(floor)))
				{
					++row->exact;
					if (begin > 0 && end >= begin)
					{
						++row->samples;
						row->ticks += end - begin;
						const auto start = starts[slot.group];
						if (start > 0 && begin >= start)
						{
							++row->timed;
							row->lead += begin - start;
						}
					}
				}
			}
		}
		slot.key = key;
		slot.learned = display;
		slot.captured = 0;
		slot.table = table;
		slot.faces = faces;
		slot.controls = controls;
		std::memcpy(slot.previous, &world, sizeof(world));
		std::memcpy(slot.light, &light, sizeof(light));
		std::memcpy(slot.floor, &floor, sizeof(floor));
	}
};

} // namespace rts
