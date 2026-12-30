/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

namespace rts::render {

// Diagnostics only. Keep no pointers to live geometry, cache slots or uploads.
// A candidate batch would have to drain at exactly the same boundaries.
struct SkinSpanProbe
{
	using Tick = long long;
	static constexpr unsigned Limit = 128;
	enum Kind { Below1K, From1K, From2K, From4K, From8K, From16K, From32K,
		Indirect, Deferred, OtherWriter, Custom, Growth, Reuse, Inputs, Cold, Replay, Kinds };
	struct Counts {
		unsigned long long spans, meshes, vertices, writer, split;
		unsigned maxMeshes, maxVertices;
		void Add(const Counts &r)
		{
			spans += r.spans;
			meshes += r.meshes;
			vertices += r.vertices;
			writer += r.writer;
			split += r.split;
			if (maxMeshes < r.maxMeshes) maxMeshes = r.maxMeshes;
			if (maxVertices < r.maxVertices) maxVertices = r.maxVertices;
		}
	};
	Counts rows[Kinds];
	struct Prefix { unsigned vertices; Tick ticks; } prefix[Limit];
	unsigned size, accounted;
	bool valid;
	Tick (*clock)();

	void Reset(Tick (*read)())
	{
		for (auto &row : rows) row = {};
		size = accounted = 0;
		valid = true;
		clock = read;
	}

	void Drain()
	{
		if (!size) return;
		const auto total = prefix[size - 1];
		unsigned bin = 0;
		while (bin < From32K && total.vertices >= (1024u << bin)) ++bin;
		auto &row = rows[bin];
		++row.spans;
		row.vertices += total.vertices;
		row.meshes += size;
		row.writer += total.ticks;
		if (row.maxMeshes < size) row.maxMeshes = size;
		if (row.maxVertices < total.vertices) row.maxVertices = total.vertices;
		// Split by vertices, without knowing any future mesh's runtime.
		// The shorter measured lane is the budget for *all* overheads
		// (dispatch, cache transfers, fence). A singleton has no budget.
		if (size > 1) {
			unsigned i = 0;
			while (i + 2 < size && prefix[i].vertices + prefix[i + 1].vertices < total.vertices) ++i;
			const auto a = prefix[i].ticks, b = total.ticks - a;
			row.split += a < b ? a : b;
		}
		size = 0;
	}

	void Block(Kind why, unsigned vertices)
	{
		Drain();
		++rows[why].meshes;
		rows[why].vertices += vertices;
		accounted += vertices;
	}

	void Append(unsigned vertices, Tick ticks)
	{
		const auto last = size ? prefix[size - 1] : Prefix{};
		prefix[size++] = {last.vertices + vertices, last.ticks + ticks};
		accounted += vertices;
		if (size == Limit) Drain();
	}

	// A mesh starts blocked. Only the successful, already-warm pivot
	// kernel can admit it. A rejected mesh always splits consecutive runs.
	struct Mesh {
		SkinSpanProbe *page;
		unsigned count;
		void Reject(Kind why)
		{
			page->Block(why, count);
			page = nullptr;
		}
		void BeforeInsert() { Reject(Cold); }
		template<class Writer>
		bool Write(Writer writer)
		{
			const auto begin = page->clock();
			const bool ok = writer();
			const auto end = page->clock();
			if (begin < 0 || end < begin) page->valid = false;
			if (!ok) Reject(Replay);
			else {
				page->Append(count, page->valid ? end - begin : 0);
				page = nullptr;
			}
			return ok;
		}
	};
};

}
