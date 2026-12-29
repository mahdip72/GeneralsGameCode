/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Renderer/ImmutableShadowGeometry.h"

namespace rts { namespace render {

// Owner-only addresses in one append-only D3D11 stream. No pointer to CPU
// storage outlives a draw. A DISCARD retires all addresses in one operation.
class ImmutableShadowPlan
{
	using Block = ImmutableShadowGeometry;
	enum { Buckets = 8192, Runs = 512 };
	struct Slice { unsigned epoch, id, first, seen; };
	struct Group
	{
		unsigned epoch, count, xyz, indices, palette;
		unsigned ids[Block::MaxDraws];
	};
	Slice slices[Buckets][2] = {};
	Group groups[Runs] = {};
	unsigned epoch = 1, visit = 0;

public:
	unsigned long long uploads = 0, positions = 0, complete = 0;
	unsigned long long requestedBytes = 0, reservedBytes = 0;
	enum { Bytes = 8 * 1024 * 1024 };
	enum Kind { Upload, Positions, Complete };
	struct Request
	{
		unsigned ids[Block::MaxDraws];
		unsigned bases[Block::MaxDraws];
		unsigned count, slot, xyz, indices, palette, span;
	};

	void Discard()
	{
		if (++epoch == 0)
		{
			std::memset(groups, 0, sizeof(groups));
			std::memset(slices, 0, sizeof(slices));
			epoch = 1;
		}
	}

	// Called only after ValidImmutableShadowBatch. The group hash is a hint:
	// even a hash hit must match every immutable block in primitive order.
	Kind Find(const ImmutableShadowDraw *draws, unsigned count, unsigned vertices,
		unsigned cursor, Request &request)
	{
		unsigned hash = 2166136261u;
		request.count = count;
		for (unsigned i = 0; i < count; ++i)
		{
			const unsigned id = draws[i].geometry->StreamIdentity();
			if (!id) { request.count = 0; return Upload; }
			request.ids[i] = id;
			hash = (hash ^ id) * 16777619u;
		}
		request.slot = (hash ^ (hash >> 16)) & (Runs - 1);
		if (!cursor) return Upload;
		const Group &group = groups[request.slot];
		if (group.epoch == epoch && group.count == count &&
			!std::memcmp(group.ids, request.ids, count * sizeof(unsigned)))
		{
			request.xyz = group.xyz;
			request.indices = group.indices;
			request.palette = group.palette;
			return Complete;
		}

		// Pass two reverses caster order, so the new palette can straddle
		// several earlier uploads. Rebase into the smallest enclosing XYZ
		// window. A duplicate slice would need two IDs at one vertex.
		if (!++visit) { Discard(); return Upload; }
		unsigned first = ~0u, end = 0;
		for (unsigned i = 0; i < count; ++i)
		{
			const unsigned id = request.ids[i];
			Slice *pair = slices[id & (Buckets - 1)];
			Slice &s = pair[0].id == id ? pair[0] : pair[1];
			if (s.epoch != epoch || s.id != id || s.seen == visit) return Upload;
			s.seen = visit;
			request.bases[i] = s.first;
			const unsigned next = s.first + draws[i].geometry->VertexCount();
			if (s.first < first) first = s.first;
			if (next > end) end = next;
		}
		request.span = end - first;
		if (request.span > 65536 || request.span > vertices * 5) return Upload;
		request.xyz = first * 12;
		for (unsigned i = 0; i < count; ++i) request.bases[i] -= first;
		return Positions;
	}

	// Publish only after stream and palette uploads succeeded. Complete
	// groups may contain duplicates because each had a distinct vertex copy.
	void Remember(const Request &request, const ImmutableShadowDraw *draws,
		unsigned xyz, unsigned indices, unsigned palette, bool uploadedPositions)
	{
		if (!request.count) return;
		Group &group = groups[request.slot];
		group.epoch = epoch;
		group.count = request.count;
		group.xyz = xyz;
		group.indices = indices;
		group.palette = palette;
		std::memcpy(group.ids, request.ids, request.count * sizeof(unsigned));
		if (!uploadedPositions) return;
		unsigned first = xyz / 12;
		for (unsigned i = 0; i < request.count; ++i)
		{
			const unsigned id = request.ids[i];
			Slice *pair = slices[id & (Buckets - 1)];
			if (pair[0].id != id) pair[1] = pair[0];
			pair[0] = {epoch, id, first, 0};
			first += draws[i].geometry->VertexCount();
		}
	}
};

} }
