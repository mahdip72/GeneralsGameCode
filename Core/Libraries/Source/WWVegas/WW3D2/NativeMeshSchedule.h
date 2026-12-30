/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

namespace rts::mesh_schedule {

using Tick = long long;
using Id = unsigned long long;

// Only the pure continuation of an already admitted rigid draw is measured.
// No retained scene addresses, packet offsets, or inference about whether
// dynamic lighting, visibility, materials or worlds are reusable.
struct Row {
	Tick begin, end, emptyPair, prepareQpc, categoriesQpc, envelopeQpc, completeQpc, hitQpc, compareQpc;
	unsigned frame, repeat, flushes, categories, skins, linked, noRun, envelopes;
	unsigned attempts, blocked, world, declined, splitDraws, complete, draws;
	unsigned hits, hitDraws, cold, collisions, differentSize, differentRows, unavailable;
	bool valid;
};

struct Context {
	unsigned player, stencil, flush, category, run;
	bool Same(const Context &other) const
	{
		return player == other.player && stencil == other.stencil && flush == other.flush &&
			category == other.category && run == other.run;
	}
};

// Two banks prevent an early visit in this pass from satisfying a later
// lookup. The hash only selects storage. Count destructive displacement
// independently of lookup misses, including on the first pass of a tick.
template<unsigned Slots = 2048, unsigned Limit = 8192>
struct History {
	static_assert(Slots && !(Slots & (Slots - 1)));
	struct Part { Id revision; unsigned base; };
	struct Slot { Context key; unsigned first, count; };
	Slot slots[Slots];
	Part parts[Limit];
	unsigned used;

	void Reset() { for (auto &slot : slots) slot.count = 0; used = 0; }

	template<class Read>
	bool Observe(const History *previous, Row &row, Context key, unsigned count, Read read)
	{
		if (!count || count > Limit - used) {
			++row.unavailable;
			return false;
		}
		const unsigned hash = ((key.category * 16777619U ^ key.flush) * 16777619U ^ key.run) * 2654435761U;
		const unsigned index = (hash ^ (hash >> 16)) & (Slots - 1);
		const Slot *old = previous ? &previous->slots[index] : nullptr;
		if (old && (!old->count || !old->key.Same(key))) old = nullptr;
		bool same = old && old->count == count;
		for (unsigned i = 0; i < count; ++i) {
			const Part part = read(i);
			if (!part.revision) {
				++row.unavailable;
				return false;
			}
			parts[used + i] = part;
			if (same) {
				const auto &prior = previous->parts[old->first + i];
				same = part.revision == prior.revision && part.base == prior.base;
			}
		}
		auto &slot = slots[index];
		if (slot.count) ++row.collisions;
		slot = {key, used, count};
		used += count;
		if (!old) ++row.cold;
		else if (old->count != count) ++row.differentSize;
		else if (!same) ++row.differentRows;
		else { ++row.hits; row.hitDraws += count; }
		return same;
	}
};

struct Probe {
	inline static thread_local Probe *active = nullptr;
	History<> banks[2];
	History<> *current = nullptr, *previous = nullptr;
	Row *row = nullptr;
	Context key{};
	Tick (*clock)();
	bool inCategory = false;

	Tick Elapsed(Tick start, Tick end)
	{
		if (start >= 0 && end >= start) return end - start;
		row->valid = false;
		return 0;
	}

	void Begin(Row &sample, unsigned frame, bool repeat)
	{
		const auto start = clock();
		previous = repeat && row && row->valid && row->frame == frame ? current : nullptr;
		current = current == banks ? banks + 1 : banks;
		current->Reset();
		row = &sample;
		sample = {};
		sample.frame = frame;
		sample.repeat = repeat;
		sample.valid = true;
		sample.begin = clock();
		sample.emptyPair = Elapsed(sample.begin, clock());
		sample.prepareQpc = Elapsed(start, sample.begin);
	}

	void Finish()
	{
		row->end = clock();
		Elapsed(row->begin, row->end);
	}
};

struct Flush {
	Probe *saved;
	Flush(Probe *probe, unsigned player, unsigned stencil, bool translucent) : saved(Probe::active)
	{
		if (saved) saved->row->valid = false;
		Probe::active = saved || translucent ? nullptr : probe;
		if (probe) probe->key = {player, stencil, ++probe->row->flushes, 0, 0};
	}
	~Flush() { Probe::active = saved; }
};

struct Category {
	Probe *probe = Probe::active;
	Tick start = 0, overhead = 0;
	bool matched = false, finished = false;
	Category()
	{
		if (!probe) return;
		if (probe->inCategory) {
			probe->row->valid = false;
			probe = nullptr;
			return;
		}
		probe->inCategory = true;
		start = probe->clock();
		++probe->row->categories;
		++probe->key.category;
		probe->key.run = 0;
	}

	// Only a fully consumed tail has no extra declining task in its time.
	// Consume/ConsumeRun retired these exact entries with non-final releases
	// and no callouts. Inspect them now, before the first ordinary operation.
	template<class Entry>
	void Run(Tick begin, Entry *head, unsigned count, bool pending, bool resumed, bool world)
	{
		const Tick end = probe->clock();
		auto &r = *probe->row;
		const Tick cost = probe->Elapsed(begin, end);
		++probe->key.run;
		++r.attempts;
		if (pending || !count) {
			r.splitDraws += count;
			if (!resumed) ++r.blocked;
			else if (world) ++r.world;
			else ++r.declined;
		} else {
			++r.complete;
			r.draws += count;
			r.completeQpc += cost;
			if (probe->current->Observe(probe->previous, r, probe->key, count, [&](unsigned i) {
				auto &task = *(head - i);
				return History<>::Part{task.Peek_Polygon_Renderer()->Get_Category_Range_Revision(),
					static_cast<unsigned>(task.Peek_Mesh()->Get_Base_Vertex_Offset())};
			})) {
				r.hitQpc += cost;
				matched = true;
			}
		}
		const Tick compare = probe->Elapsed(end, probe->clock());
		r.compareQpc += compare;
		overhead += compare;
	}

	~Category()
	{
		if (!probe) return;
		auto &r = *probe->row;
		const Tick total = probe->Elapsed(start, probe->clock());
		if (!finished || total < overhead) r.valid = false;
		if (!probe->key.run) ++r.noRun;
		r.categoriesQpc += total - overhead;
		// This broader envelope includes setup and emission. Never add it
		// to hitQpc or treat it as time saved by skipping the continuation.
		if (matched) { ++r.envelopes; r.envelopeQpc += total - overhead; }
		probe->inCategory = false;
	}
};
}
