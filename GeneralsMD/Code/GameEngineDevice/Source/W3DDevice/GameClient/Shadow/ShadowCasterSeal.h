/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include <cstring>

namespace rts {

// Producer-only diagnostic. Never authorizes a draw. Index by the stable
// visit because the same block storage can be repacked in place.
// The two passes both consume a complete caster in descending mesh order.
template<unsigned Slots>
class ShadowCasterSealProbe
{
	using Id = unsigned long long;
public:
	struct Stats
	{
		Id displays = 0, dynamic = 0, attempts = 0, groups = 0, draws = 0;
		Id unavailable = 0, certified = 0, invalid = 0, cold = 0, changed = 0;
		Id exact = 0, exactDraws = 0, camera = 0, first = 0, both = 0, bothDraws = 0;
		Id multi = 0, split = 0, mismatch = 0;
		Id blockTicks = 0, exactTicks = 0, bothTicks = 0, probeTicks = 0;
	};
	Stats rows[2];
	Stats *row = nullptr;

	struct Leaf
	{
		unsigned visit, key, revision, identity, vertices, indices;
		float world[12];
	};

	void Begin(unsigned now, unsigned frame, bool sameCamera)
	{
		if (now <= epoch)
		{
			for (auto &entry : entries) entry.epoch = 0;
			for (auto &group : groups) group.epoch = 0;
		}
		sequence = 0;
		consecutive = now > 1 && epoch == now - 1;
		row = &rows[consecutive && previousFrame == frame];
		++row->displays;
		camera = consecutive && sameCamera;
		previousFrame = frame;
		epoch = now;
	}

	// Called after the normal walk has validated every binding and
	// committed this group. Only an exact pre-commit manifest hit proves
	// identical root, source, light, controls, visibility and world.
	void Observe(Id generation, bool certified, unsigned mask, unsigned count,
		const Leaf *leaves, unsigned size, float rootZ, float extrusion, Id ticks)
	{
		if (!generation) { ++row->unavailable; return; }
		if (!epoch || !leaves || !size || size > count || count > 16 || mask >> count)
		{
			++row->invalid;
			return;
		}
		unsigned remaining = mask;
		for (unsigned i = 0; i < size; ++i)
		{
			const auto &leaf = leaves[i];
			if (!Valid(leaf.visit) || !leaf.revision || !leaf.identity || !leaf.vertices ||
				!leaf.indices || leaf.indices % 3 || leaf.key >= count || !(remaining & (1u << leaf.key)) ||
				(i && leaf.key >= leaves[i - 1].key))
			{
				++row->invalid;
				return;
			}
			remaining ^= 1u << leaf.key;
		}
		if (remaining) { ++row->invalid; return; }

		const unsigned leader = leaves[0].visit;
		auto &group = groups[leader - Slots - 1];
		const float floor[] = {rootZ, extrusion};
		bool exact = false;
		if (certified)
		{
			++row->certified;
			if (!consecutive || group.epoch != epoch - 1 || group.second != size)
				++row->cold;
			else
			{
				exact = group.generation == generation && group.mask == mask && group.count == count &&
					group.size == size && !std::memcmp(group.floor, floor, sizeof(floor));
				for (unsigned i = 0; exact && i < size; ++i)
				{
					const auto &leaf = leaves[i];
					const auto &prior = entries[leaf.visit - Slots - 1];
					const auto &old = prior.leaf;
					exact = prior.epoch == epoch - 1 && prior.leader == leader && prior.offset == i &&
						old.key == leaf.key && old.identity == leaf.identity &&
						(old.revision == ~0u ? 1u : old.revision + 1u) == leaf.revision &&
						old.vertices == leaf.vertices && old.indices == leaf.indices &&
						!std::memcmp(old.world, leaf.world, sizeof(old.world));
				}
				if (!exact) ++row->changed;
			}
		}
		if (exact)
		{
			++row->exact;
			row->exactDraws += size;
			row->exactTicks += ticks;
			if (!camera) ++row->camera;
		}
		group = {generation, ticks, epoch, mask, count, size, {rootZ, extrusion}, 0, 0, 0, exact && camera};
		for (unsigned i = 0; i < size; ++i)
			entries[leaves[i].visit - Slots - 1] = {leaves[i], epoch, leader, i};
	}

	bool Published(unsigned now, unsigned visit) const
	{
		return now && now == epoch && Valid(visit) && entries[visit - Slots - 1].epoch == now;
	}

	// Only after successful admission in the same render, while the
	// packet inputs are still pinned. A split palette resumes at the
	// exact next entry. An intervening miss cannot complete the group.
	template<class Draw>
	void Admit(unsigned now, unsigned visit, const Draw &draw, bool second, bool paletteStart)
	{
		if (epoch != now) return;
		++sequence;
		if (!Published(now, visit)) return;
		const auto &entry = entries[visit - Slots - 1];
		auto &group = groups[entry.leader - Slots - 1];
		if (group.epoch != epoch) return;
		auto &next = second ? group.second : group.first;
		const auto &leaf = entry.leaf;
		static_assert(sizeof(draw.transform) == sizeof(leaf.world), "Exact world bytes");
		if ((second && group.first != group.size) || next != entry.offset || (next && sequence != group.last + 1) ||
			!draw.geometry || draw.geometry->StreamIdentity() != leaf.identity ||
			draw.geometry->VertexCount() != leaf.vertices || draw.geometry->IndexCount() != leaf.indices ||
			std::memcmp(draw.transform, leaf.world, sizeof(leaf.world)))
		{
			++row->mismatch;
			group.epoch = 0;
			return;
		}
		group.last = sequence;
		if (group.candidate && paletteStart && next) ++row->split;
		if (++next != group.size || !group.candidate) return;
		if (!second) { ++row->first; return; }
		++row->both;
		row->bothDraws += group.size;
		row->bothTicks += group.ticks;
		if (group.size > 1) ++row->multi;
	}

private:
	static bool Valid(unsigned visit) { return visit > Slots && visit <= 2 * Slots; }
	struct Entry { Leaf leaf; unsigned epoch, leader, offset; };
	struct Group
	{
		Id generation, ticks;
		unsigned epoch, mask, count, size;
		float floor[2];
		unsigned first, second, last;
		bool candidate;
	};
	Entry entries[Slots]{};
	Group groups[Slots]{};
	unsigned epoch = 0, previousFrame = 0, sequence = 0;
	bool consecutive = false, camera = false;
};

} // namespace rts
#endif
