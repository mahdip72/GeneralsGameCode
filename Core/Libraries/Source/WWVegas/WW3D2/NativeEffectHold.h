/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <xmmintrin.h>
#include <emmintrin.h>
#include "Lib/ParticleRenderPage.h"

namespace rts { namespace point {

// GAME only. Each manager has its own render page and optional store. A
// successful read of the current emitter's live span is required on *every*
// visit. Offsets name immutable, disjoint reservations within that tick.
// Nothing here keeps a particle, scratch address or renderer resource alive.
struct EffectHold
{
	enum : unsigned { Sources = 16384, Capacity = 8192, QuadBytes = 4 * 44, Miss = Capacity };
	struct Counters
	{
		unsigned long long passes = 0, pageChanges = 0, boundsChanges = 0;
		unsigned long long spans = 0, recorded = 0, reused = 0, compactPoints = 0, reusedPoints = 0;
		unsigned long long streakPoints = 0, reusedStreakPoints = 0;
		unsigned long long draws = 0, packed = 0, replayed = 0, packedPoints = 0, replayedPoints = 0;
		unsigned long long cameraChanges = 0, tableChanges = 0, stale = 0, flags = 0;
		unsigned long long split = 0, changed = 0, checkedBytes = 0;
	};
	Counters totals;
	Counters *const stats;
	const bool runsOnly;
	explicit EffectHold(bool measure, bool runs = false) : stats(measure ? &totals : nullptr), runsOnly(runs) {}
	EffectHold(const EffectHold &) = delete;
	EffectHold &operator=(const EffectHold &) = delete;

	// Changing the traversal invalidates pending stack batches. Reset also
	// revokes completed work even if the caller has not begun a new tick.
	void interrupt() { if (phase) ++phase; }
	void reset() { interrupt(); epoch = 0; }

private:
	friend struct HeldBatch;
	struct Span
	{
		std::uint64_t version;
		unsigned short first;
		unsigned char count, sticky;
		bool streak;
	};
	struct Image
	{
		std::uint64_t version;
		unsigned short count;
		unsigned char sticky;
	};

	std::uint64_t phase = 1, epoch = 0, compactVersion = 1, imageVersion = 1, tables = 0;
	ParticleRenderBounds bounds;
	unsigned controls = 0, used = 0;
	float camera[16];
	Span spans[Sources] = {};
	Image images[Capacity] = {};

	// Store complete spans densely. A gap in the source page left by an
	// expired particle does not have to break an adjacent merged draw.
	float xyz[Capacity][3], rgba[Capacity][4], sizes[Capacity];
	unsigned personalities[Capacity];
	unsigned char angles[Capacity], vertices[Capacity * QuadBytes];

	// Compare the current inputs after the last possible callback. Check
	// signed zeros and NaN payloads without doing any floating point work.
	template<unsigned Fixed = 0>
	bool matches(unsigned first, unsigned count, const void *pos, const void *colors,
		const void *size, const void *orientation) const
	{
		const unsigned n = Fixed ? Fixed : count;
		return !std::memcmp(xyz + first, pos, n * sizeof(xyz[0])) &&
			!std::memcmp(rgba + first, colors, n * sizeof(rgba[0])) &&
			!std::memcmp(sizes + first, size, n * sizeof(sizes[0])) &&
			!std::memcmp(angles + first, orientation, n);
	}
};
static_assert(alignof(EffectHold) <= alignof(void *) && sizeof(EffectHold) < 2304 * 1024,
	"One bounded allocation compatible with the game's memory pool");

// One stack object per doParticles visit. No address of a live span or
// pending draw is retained across a callback. Serial exhaustion fails closed.
struct HeldBatch
{
	using Store = EffectHold;
	Store *store = nullptr;
	const ParticleRenderPage *live = nullptr;
	std::uint64_t phase = 0;
	unsigned first = Store::Miss, count = 0;

	bool begin(Store &cache, const ParticleRenderPage &source, const ParticleRenderBounds &bounds)
	{
		store = nullptr;
		first = Store::Miss;
		count = 0;
		cache.interrupt();
		const unsigned mode = _mm_getcsr() & ~_MM_EXCEPT_MASK;
		if (!cache.phase || !source.epoch() || !cache.compactVersion ||
			(mode & _MM_MASK_MASK) != _MM_MASK_MASK) return false;
		static_assert(sizeof(ParticleRenderBounds) == 6 * sizeof(float));
		const bool changedTick = cache.epoch != source.epoch();
		if (changedTick || cache.controls != mode ||
			std::memcmp(&cache.bounds, &bounds, sizeof(bounds)))
		{
			if (cache.stats)
			{
				if (changedTick) ++cache.stats->pageChanges;
				else ++cache.stats->boundsChanges;
			}
			cache.epoch = source.epoch();
			cache.controls = mode;
			std::memcpy(&cache.bounds, &bounds, sizeof(bounds));
			cache.used = 0;
			if (!++cache.compactVersion) return false;
			if (cache.imageVersion) ++cache.imageVersion;
		}
		store = &cache;
		live = &source;
		phase = cache.phase;
		if (cache.stats) ++cache.stats->passes;
		return true;
	}

	bool current(unsigned csr) const
	{
		return store && store->phase == phase && live->epoch() == store->epoch &&
			(csr & ~_MM_EXCEPT_MASK) == store->controls;
	}

	// The input must come straight from renderInputs(live) with no call
	// out. Only complete, all-visible spans can be joined for packing.
	template<class Stream, class Position, class Color>
	int compact(const Stream &stream, const ParticleRenderInput *input, unsigned n, unsigned capacity,
		Position *pos, float *sizes, Color *colors, unsigned char *orientation, unsigned &slot,
		unsigned *personalities = nullptr)
	{
		static_assert(std::is_standard_layout_v<Position> && sizeof(Position) == 12 &&
			offsetof(Position, X) == 0 && offsetof(Position, Y) == 4 && offsetof(Position, Z) == 8 &&
			std::is_standard_layout_v<Color> && sizeof(Color) == 16 && offsetof(Color, X) == 0 &&
			offsetof(Color, Y) == 4 && offsetof(Color, Z) == 8 && offsetof(Color, W) == 12);
		slot = Store::Miss;
		const auto ordinary = [&] {
			return stream.compact(input, n, capacity, pos, sizes, colors, orientation, personalities);
		};
		const unsigned csr = _mm_getcsr();
		if (!input || !n || n >= 256 || n > capacity || !current(csr)) return ordinary();
		const unsigned source = live->offsetOf(input);
		if (source >= Store::Sources || n > Store::Sources - source) return ordinary();
		auto &cache = *store;
		auto &entry = cache.spans[source];
		auto *stats = cache.stats;
		if (stats) ++stats->spans;
		if (entry.version == cache.compactVersion)
		{
			if (entry.count != n || entry.streak != (personalities != nullptr)) return ordinary();
			// The recorded final flags conservatively cover all the work.
			// Never clear flags, synthesize them or suppress a new exception.
			if (entry.sticky & ~csr)
			{
				if (stats) ++stats->flags;
				return ordinary();
			}
			slot = entry.first;
			for (unsigned i = 0; i < n; ++i)
			{
				const float *p = cache.xyz[slot + i], *c = cache.rgba[slot + i];
				pos[i].Set(p[0], p[1], p[2]);
				sizes[i] = cache.sizes[slot + i];
				colors[i].Set(c[0], c[1], c[2], c[3]);
				orientation[i] = cache.angles[slot + i];
			}
			if (personalities)
			{
				std::memcpy(personalities, cache.personalities + slot, n * sizeof(unsigned));
				if (stats) stats->reusedStreakPoints += n;
			}
			if (stats) { ++stats->reused; stats->reusedPoints += n; }
			return static_cast<int>(n);
		}
		const int visible = ordinary();
		if (visible != static_cast<int>(n) || n > Store::Capacity - cache.used) return visible;
		slot = cache.used;
		cache.used += n;
		// Most spans contain just a few points. Keep the copies fixed-size
		// without reading past the last three-float position.
		for (unsigned i = 0; i < n; ++i)
		{
			std::memcpy(cache.xyz[slot + i], pos + i, sizeof(Position));
			std::memcpy(cache.rgba[slot + i], colors + i, sizeof(Color));
			cache.sizes[slot + i] = sizes[i];
			cache.angles[slot + i] = orientation[i];
		}
		if (personalities)
		{
			std::memcpy(cache.personalities + slot, personalities, n * sizeof(unsigned));
			if (stats) stats->streakPoints += n;
		}
		entry = {cache.compactVersion, static_cast<unsigned short>(slot), static_cast<unsigned char>(n),
			static_cast<unsigned char>(_mm_getcsr() & _MM_EXCEPT_MASK), personalities != nullptr};
		if (stats) { ++stats->recorded; stats->compactPoints += n; }
		return visible;
	}

	void start(unsigned slot, unsigned n)
	{
		first = slot;
		count = n;
	}
	void append(unsigned slot, unsigned n)
	{
		if (slot >= Store::Miss || first + count != slot) first = Store::Miss;
		count += n;
	}

	// The caller has a live, typed reservation and calls this after Apply.
	// The ordinary writer is callback-free and writes exactly n whole quads.
	template<class Writer>
	void pack(void *out, unsigned n, const float *view, std::uint64_t generation,
		const void *pos, const void *colors, const void *sizes, const unsigned char *angles,
		const Writer &ordinary)
	{
		const unsigned csr = _mm_getcsr();
		if (!current(csr) || !generation || !store->imageVersion ||
			(csr & _MM_ROUND_MASK) != _MM_ROUND_NEAREST)
		{
			if (store && store->stats) ++store->stats->stale;
			return ordinary();
		}
		auto &cache = *store;
		auto *stats = cache.stats;
		if (stats) ++stats->draws;
		if (!n || n != count || n > 512 || first >= cache.used || n > cache.used - first)
		{
			if (stats) ++stats->split;
			return ordinary();
		}
		if (generation != cache.tables || std::memcmp(view, cache.camera, sizeof(cache.camera)))
		{
			if (stats)
			{
				if (generation != cache.tables) ++stats->tableChanges;
				else ++stats->cameraChanges;
			}
			cache.tables = generation;
			std::memcpy(cache.camera, view, sizeof(cache.camera));
			if (!++cache.imageVersion) return ordinary();
		}

		// Short draws dominate. Constant sizes avoid four variable-length
		// string library calls for the usual one to four points.
		bool exact;
		switch (n)
		{
		case 1: exact = cache.matches<1>(first, n, pos, colors, sizes, angles); break;
		case 2: exact = cache.matches<2>(first, n, pos, colors, sizes, angles); break;
		case 3: exact = cache.matches<3>(first, n, pos, colors, sizes, angles); break;
		case 4: exact = cache.matches<4>(first, n, pos, colors, sizes, angles); break;
		default: exact = cache.matches(first, n, pos, colors, sizes, angles); break;
		}
		if (stats) stats->checkedBytes += 33U * n;
		if (!exact)
		{
			if (stats) ++stats->changed;
			return ordinary();
		}

		auto &image = cache.images[first];
		auto *bytes = cache.vertices + first * Store::QuadBytes;
		if (image.version == cache.imageVersion && image.count == n)
		{
			if (image.sticky & ~csr)
			{
				if (stats) ++stats->flags;
				return ordinary();
			}
			std::memcpy(out, bytes, n * Store::QuadBytes);
			if (stats) { ++stats->replayed; stats->replayedPoints += n; }
			return;
		}
		ordinary();
		// Different group boundaries may overlap only for identical input
		// slots within this version. The writer treats each quad independently.
		std::memcpy(bytes, out, n * Store::QuadBytes);
		image = {cache.imageVersion, static_cast<unsigned short>(n),
			static_cast<unsigned char>(_mm_getcsr() & _MM_EXCEPT_MASK)};
		if (stats) { ++stats->packed; stats->packedPoints += n; }
	}
};

} }
#endif
