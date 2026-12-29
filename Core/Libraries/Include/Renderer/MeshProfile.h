/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#define RTS_HAS_MESH_PROFILE 1

namespace rts::mesh_profile {

// Exclusive intervals within a single sampled producer flush. In particular,
// a capacity split interrupts its caller, so emission is never counted twice.
enum Phase { Other, Rigid, Setup, Continuation, Emission, Skin, Packing, Commit, Categories,
	OrdinaryWorld, MaterialOverride, OverrideDraw, Count };
struct Row;
inline thread_local Row *active = nullptr;

struct Row
{
	using Tick = long long;
	Tick (*clock)();
	Tick begin, last, ticks[Count];
	unsigned long long ordinal;
	unsigned frame, calls[Count];
	unsigned treadAttempts, treadPublished, treadLightsOnly, mappedOverrides, alphaOverrides;
	unsigned treadBases, treadResets, treadRestores;
	Phase current;
	bool valid;

	void Start(Tick (*read)(), unsigned long long index, unsigned logicFrame)
	{
		*this = {};
		ordinal = index;
		frame = logicFrame;
		clock = read;
		begin = last = read();
		valid = begin >= 0;
		active = this;
	}

	void Switch(Phase next)
	{
		const Tick now = clock();
		if (now < last) valid = false;
		if (valid) ticks[current] += now - last;
		last = now;
		current = next;
	}

	void Stop()
	{
		Switch(Other);
		active = nullptr;
	}
};

class Scope
{
	Row *row;
	Phase previous = Other;
public:
	explicit Scope(Phase phase, bool enabled = true) : row(enabled ? active : nullptr)
	{
		if (!row) return;
		previous = row->current;
		// Skins share the texture category implementation. Time their
		// entire category pass separately from rigid material setup.
		if (((phase == Setup || phase == Continuation || phase == OrdinaryWorld ||
				phase == MaterialOverride) && previous != Rigid) ||
			(phase == OverrideDraw && previous != MaterialOverride)) {
			row = nullptr;
			return;
		}
		++row->calls[phase];
		row->Switch(phase);
	}
	Row *Sampled() const { return row; }
	void Finish()
	{
		if (row) row->Switch(previous);
		row = nullptr;
	}
	~Scope() { Finish(); }
	Scope(const Scope &) = delete;
	Scope &operator=(const Scope &) = delete;
};

// Do not sample at a fixed stride. A battle often has eight player
// flushes in the same order on every render.
inline bool Sample(unsigned &seed)
{
	seed = seed * 1664525u + 1013904223u;
	return (seed >> 28) == 0;
}
}
#endif
