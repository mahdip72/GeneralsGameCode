/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "SkirmishCadence.h"

#if defined(RTS_HAS_SKIRMISH_CADENCE) && (defined(_CPPRTTI) || defined(__cpp_rtti))
#define RTS_HAS_LOCAL_MOTION 1
namespace rts { namespace local_motion {

// One first-failure reason per rendered local vehicle. Keep the original
// stage counters too, so clean and rejected populations can be reconciled.
enum class Reject : unsigned
{
	Track, Owner, Shadow, Module, Hierarchy, Captured, Binding, Child, Skin,
	Decal, StaticSort, Facing, Hidden, Dirty, Animated, StaleLeaf, Origin,
	Frustum, Capacity, Entry, Segment, Distance, Clip, Count
};
inline constexpr const char *ReasonNames[] = {
	"track", "owner", "shadow", "module", "hierarchy", "captured", "binding", "child", "skin",
	"decal", "static_sort", "facing", "hidden", "dirty", "animated", "stale_leaf", "origin",
	"frustum", "capacity", "entry", "segment", "distance", "clip"
};
static_assert(sizeof(ReasonNames) / sizeof(*ReasonNames) == unsigned(Reject::Count));

// Owner observations only. No object pointers, visual offsets or clock
// changes enter simulation snapshots or saves.
struct Point
{
	float x, y, z;
	bool same(Point p) const { return x == p.x && y == p.y && z == p.z; }
	bool valid() const
	{
		return x > -1e6f && x < 1e6f && y > -1e6f && y < 1e6f && z > -1e6f && z < 1e6f;
	}
};

template<class Coord>
inline Point Position(const Coord &p) { return {p.x, p.y, p.z}; }

struct Track
{
	unsigned object, drawable, frame, observed, visible, entered;
	Point position, from, pending;
	bool seeded, changed, committed, rejected, segment;

	// Account even for a move away and back. The simulation's motion
	// generation advances on pure rotations as well.
	void change(Point before, Point after)
	{
		if (before.same(after)) return;
		if (changed || !position.same(before)) rejected = true;
		changed = true;
		pending = after;
		segment = false;
	}

	void commit(unsigned tick, Point start, Point end)
	{
		if (committed || frame != tick || !changed || !position.same(start) || !pending.same(end))
			rejected = true;
		committed = true;
	}

	void observe(unsigned id, unsigned draw, unsigned tick, unsigned visit, Point now)
	{
		const bool same = seeded && object == id && drawable == draw && observed + 1 == visit;
		if (same && frame == tick && position.same(now) && !changed)
		{
			observed = visit;
			return;
		}
		const bool consecutive = same && tick > frame && tick - frame == 1;
		segment = consecutive && committed && !rejected && pending.same(now);
		if (!consecutive) visible = 0;
		from = position;
		position = now;
		object = id;
		drawable = draw;
		frame = tick;
		observed = visit;
		seeded = true;
		changed = committed = rejected = false;
	}

	// Never pull an already displayed current pose backwards when a unit
	// becomes eligible partway through a tick.
	bool admit(unsigned visit, float phase, Point &offset)
	{
		if (!visible || visible + 1 != visit) entered = frame;
		visible = visit;
		if (frame == entered || !segment || !(phase >= 0 && phase < 1)) return false;
		const float dx = from.x - position.x, dy = from.y - position.y, dz = from.z - position.z;
		const float planar = dx * dx + dy * dy;
		// A short grounded step only, allowing ordinary terrain-following Z.
		if (!(planar > 0 && planar <= 16 && dz * dz <= 1 && from.valid() && position.valid()))
			return false;
		offset = {dx * (1 - phase), dy * (1 - phase), dz * (1 - phase)};
		return true;
	}
};

struct History
{
	Track slots[1024];
	unsigned frame, visit;
	int rate, observer;
	float phase;
	bool apply;

	Track &slot(unsigned id) { return slots[id % 1024]; }
	Track *find(unsigned id)
	{
		Track &t = slot(id);
		return t.seeded && t.object == id ? &t : nullptr;
	}

	void begin(unsigned tick, int hz, float residual, int player, bool advance, bool enable)
	{
		const float fraction = residual * hz;
		if (!visit || visit == ~0u || observer != player || hz != rate || tick < frame ||
			tick - frame != unsigned(advance) || (tick == frame && fraction < phase))
		{
			for (auto &t : slots) t = {};
			visit = 0;
		}
		++visit;
		frame = tick;
		phase = fraction;
		rate = hz;
		observer = player;
		apply = enable;
	}
};

// A worker never has a live history, even during owner-side integration.
inline thread_local History *live = nullptr;
inline void Reset()
{
	if (live) live->visit = 0;
	live = nullptr;
}

inline void Invalidate(unsigned id)
{
	if (live)
		if (auto *t = live->find(id)) t->seeded = false;
}

inline bool Enabled()
{
	static const bool enabled = performance::IsOne(std::getenv("RTS_LOCAL_MOTION"));
	return enabled && performance::UseNativeDefaults();
}

inline void BeginFrame(bool permitted, bool apply, unsigned frame, int rate,
	float residual, int observer, bool step)
{
	if (!permitted || rate < 15 || rate > 60 || observer < 0 ||
		!(residual >= 0 && residual < 1.0f / rate && residual * rate < 1))
	{
		Reset();
		return;
	}
	static History history = {};
	history.begin(frame, rate, residual, observer, step, apply);
	live = &history;
}

// Only the primary tactical view admits its camera for a world pass.
inline thread_local const void *primaryCamera = nullptr;
struct ViewScope
{
	const void *prior;
	explicit ViewScope(const void *camera) : prior(primaryCamera)
	{
		primaryCamera = prior ? nullptr : camera;
	}
	~ViewScope() { primaryCamera = prior; }
	ViewScope(const ViewScope &) = delete;
	ViewScope &operator=(const ViewScope &) = delete;
};

} }
#endif
