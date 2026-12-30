/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#ifdef _MSC_VER
#pragma warning(push)
#endif
#include "Lib/ParticleRenderPage.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include "NativePointKeys.h"
#include <cstring>
#include <emmintrin.h>

namespace rts { namespace point {

// One bounded snapshot. A queued worker owns a share of this object and
// nothing in it points to the game, the active render page or the renderer.
struct AheadPage
{
	enum : unsigned { SourceCapacity = 16384, MaxRanges = 4096, MaxPoints = 8192,
		QuadBytes = 4 * 44, Block = 128, Miss = MaxPoints };
	struct Range { unsigned short first, count; };
	struct Offset { float X, Y, Z, W; };
	struct UV { float X, Y; };

	uint64_t epoch = 0, tables = 0;
	unsigned fp = 0, used = 0, ranges = 0;
	bool keysEnabled = false, built = false;
	float camera[16];
	Offset offsets[256][4];
	UV uv[4];
	Range index[SourceCapacity];
	ParticleRenderInput inputs[MaxPoints];
	unsigned char angles[MaxPoints];
	// A block may include neighboring emitters. Its flags conservatively
	// cover every subset, with no need to synthesize flags on GAME.
	unsigned sticky[MaxPoints / Block];
	unsigned char vertices[MaxPoints * QuadBytes];
	QuadKeys keys[MaxPoints];

	bool reusable(uint64_t tick, unsigned control, const float *view, uint64_t generation) const
	{
		return built && tick && epoch == tick && generation && tables == generation &&
			fp == control && !std::memcmp(camera, view, sizeof(camera));
	}

	// Called synchronously during queueParticleRender. Copy adjacent spans
	// together. Do not read any holes left by deaths or interrupted updates.
	template<class SourceRange>
	void capture(const ParticleRenderInput *data, const SourceRange *spans, unsigned count)
	{
		used = ranges = 0;
		built = false;
		std::memset(index, 0, sizeof(index));
		unsigned start = 0, pending = 0;
		const auto flush = [&] {
			if (pending) std::memcpy(inputs + used - pending, data + start,
				pending * sizeof(*data));
			pending = 0;
		};
		for (unsigned i = 0; i < count && ranges < MaxRanges; ++i)
		{
			const unsigned source = spans[i].first, n = spans[i].count;
			if (source >= SourceCapacity || !n || n >= 256 || n > SourceCapacity - source ||
				n > MaxPoints - used) continue;
			if (source != start + pending) flush();
			if (!pending) start = source;
			index[source] = {static_cast<unsigned short>(used), static_cast<unsigned short>(n)};
			pending += n;
			used += n;
			++ranges;
		}
		flush();
	}

	unsigned find(unsigned source, unsigned count) const
	{
		if (!built || !count || source >= SourceCapacity || index[source].count != count)
			return Miss;
		return index[source].first;
	}

	// Defined next to the actual CPU quad writer in pointgr.cpp.
	bool build(unsigned first, unsigned count);
};
// The release game memory pool can supply only pointer-aligned storage.
static_assert(alignof(AheadPage) <= alignof(void *), "Use unaligned copies for billboard images");
static_assert(sizeof(AheadPage) < 3 * 1024 * 1024, "bounded billboard worker storage");

struct AheadStats
{
	unsigned long long requests = 0, jobs = 0, reused = 0, ready = 0, ranges = 0, inputs = 0;
	unsigned long long probes = 0, hits = 0, quads = 0, views = 0, rejected = 0, keyed = 0, flags = 0;
};

// GAME only. The four arrays are private to W3DParticleSystemManager. A
// nested draw can write them only after queueParticleRender changes phase.
// Check the original array identities as well as the active group length.
struct Batch
{
	const AheadPage *page = nullptr;
	const ParticleRenderPage *live = nullptr;
	const uint64_t *current = nullptr;
	uint64_t phase = 0;
	const void *xyz = nullptr, *colors = nullptr, *sizes = nullptr;
	const unsigned char *angles = nullptr;
	AheadStats *stats = nullptr;
	unsigned first = AheadPage::Miss, count = 0;

	void start(unsigned begin, unsigned n)
	{
		first = begin;
		count = n;
	}
	void append(unsigned begin, unsigned n)
	{
		// An emitter that was removed, partially culled, reordered or
		// omitted from the page breaks the whole batch, never its order.
		if (begin == AheadPage::Miss || first + count != begin) first = AheadPage::Miss;
		count += n;
	}

	const void *packed() const { return page->vertices + first * AheadPage::QuadBytes; }
	const QuadKeys *depths() const { return page->keysEnabled ? page->keys + first : nullptr; }

	bool copy(void *out, unsigned points, const float *view, uint64_t generation,
		const void *pos, const void *rgba, const void *size, const unsigned char *orientation) const
	{
		if (stats) ++stats->probes;
		const unsigned csr = _mm_getcsr();
		if (!page || first >= page->used || !points || points != count || points > page->used - first ||
			*current != phase || live->epoch() != page->epoch || generation != page->tables ||
			page->fp != (csr & ~_MM_EXCEPT_MASK) ||
			pos != xyz || rgba != colors || size != sizes || orientation != angles ||
			std::memcmp(orientation, page->angles + first, count))
		{
			if (stats) ++stats->rejected;
			return false;
		}
		if (std::memcmp(view, page->camera, sizeof(page->camera)))
		{
			if (stats) ++stats->views;
			return false;
		}
		// If any arithmetic could set a new sticky bit, run the original
		// writer. Never clear owner flags or import flags from another quad.
		const unsigned last = (first + count - 1) / AheadPage::Block;
		for (unsigned block = first / AheadPage::Block; block <= last; ++block)
			if (page->sticky[block] & ~csr)
			{
				if (stats) ++stats->flags;
				return false;
			}
		std::memcpy(out, packed(), points * AheadPage::QuadBytes);
		if (stats)
		{
			++stats->hits;
			stats->quads += points;
			if (page->keysEnabled) ++stats->keyed;
		}
		return true;
	}
};

} }
#endif
