/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <stddef.h>

namespace rts { namespace particles {

// Key zero is the starting value. A target must have a predecessor, and
// a fully populated track stops at the array end without a sentinel key.
template<class Key, size_t Count>
inline bool HasTarget(const Key (&keys)[Count], int target)
{
	return target > 0 && static_cast<size_t>(target) < Count && keys[target].frame != 0;
}

template<class Key, size_t Count, class Scalar>
inline void AlphaRate(const Key (&keys)[Count], int target, Scalar &rate)
{
	if (!HasTarget(keys, target)) {
		rate = 0.0f;
		return;
	}
	Scalar delta = keys[target].value - keys[target - 1].value;
	unsigned time = keys[target].frame - keys[target - 1].frame;
	rate = delta / time;
}

template<class Key, size_t Count, class Color>
inline bool ColorRate(const Key (&keys)[Count], int target, Color &rate)
{
	if (!HasTarget(keys, target)) {
		rate.red = 0.0f;
		rate.green = 0.0f;
		rate.blue = 0.0f;
		return false;
	}
	unsigned time = keys[target].frame - keys[target - 1].frame;
	float delta = keys[target].color.red - keys[target - 1].color.red;
	rate.red = delta / time;
	delta = keys[target].color.green - keys[target - 1].color.green;
	rate.green = delta / time;
	delta = keys[target].color.blue - keys[target - 1].color.blue;
	rate.blue = delta / time;
	return true;
}

// Reuse the final target check for visibility. The frame getter is virtual
// and may advance this track recursively, replace its keys or reload its
// timestamp. Keep references to the fields and no borrowed key across it.
template<class Key, size_t Count, class Color, class Frame, class ReadFrame>
inline bool AdvanceColorTrack(const Key (&keys)[Count], int &target,
	Color &color, Color &rate, const Frame &created, const ReadFrame &readFrame)
{
	color.red += rate.red;
	color.green += rate.green;
	color.blue += rate.blue;

	if (HasTarget(keys, target)) {
		const Frame now = readFrame();
		if (HasTarget(keys, target)) {
			if (now - created < keys[target].frame) return true;
			// Color scale is cumulative. Reaching a key changes only the rate.
			++target;
			return ColorRate(keys, target, rate);
		}
	}
	rate.red = 0.0f;
	rate.green = 0.0f;
	rate.blue = 0.0f;
	return false;
}

template<class Color>
inline bool InvisibleColor(bool active, const Color &color, bool multiply)
{
	if (active) return false;
	if (multiply) return color.red > 0.99f && color.green > 0.99f && color.blue > 0.99f;
	return color.red < 0.01f && color.green < 0.01f && color.blue < 0.01f;
}

template<class Key, size_t Count, class Color>
inline bool InvisibleColor(const Key (&keys)[Count], int target, const Color &color, bool multiply)
{
	return InvisibleColor(HasTarget(keys, target), color, multiply);
}

// Update can enter client code, including a nested particle update. Resolve
// the next link only after it returns. On death save that link before the
// destructor unlinks the particle and tears down any controlled system.
template<class Particle, class Writer, class Update, class Destroy>
inline void TickSurvivors(Particle *particle, Writer &writer, const Update &update, const Destroy &destroy)
{
	while (particle) {
		if (update(*particle)) {
			writer.append(*particle);
			particle = particle->m_systemNext;
		} else {
			Particle *dead = particle;
			particle = particle->m_systemNext;
			destroy(dead);
		}
	}
}

} }
