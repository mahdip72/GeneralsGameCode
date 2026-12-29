/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64)
class Radar;
class SurfaceClass;
class TextureClass;

namespace rts {

// The game thread walks one reveal circle, a map or ordered expirations.
// Most walks never change any visible cells. Borrow a surface only on the
// first write, and never carry a lock across another walk or a reader.
template<class Owner, class Surface, class Texture>
class RadarShroudWalk
{
public:
	enum class Origin { Expiration, Reveal, Map };
	using Commit = void (*)(Surface *, Texture *, unsigned, Origin);

	explicit RadarShroudWalk(Owner *radar, Origin source = Origin::Expiration) :
		owner(radar), origin(source)
	{
		if (current()) current()->finish();
		if (owner) current() = this;
	}

	~RadarShroudWalk() { finish(); }
	RadarShroudWalk(const RadarShroudWalk &) = delete;
	RadarShroudWalk &operator=(const RadarShroudWalk &) = delete;

	static RadarShroudWalk *active(Owner *radar)
	{
		RadarShroudWalk *walk = current();
		return walk && walk->owner == radar ? walk : nullptr;
	}

	static void flush(Owner *radar)
	{
		if (RadarShroudWalk *walk = active(radar)) walk->finish();
	}

	bool adopt(Surface *locked, Texture *texture, void *pixels, int stride,
		unsigned formatCode, unsigned bytes, Commit publish)
	{
		if (current() != this || surface || !locked || !texture || !pixels ||
			stride <= 0 || (bytes != 2 && bytes != 4) || !publish)
			return false;
		surface = locked;
		target = texture;
		bits = pixels;
		pitch = stride;
		format = formatCode;
		step = bytes;
		commit = publish;
		return true;
	}

	bool holding() const { return surface != nullptr; }
	bool owns(Texture *texture) const { return surface && texture == target; }
	unsigned pixelFormat() const { return format; }

	void write(int left, int top, int right, int bottom, unsigned color)
	{
		for (int y = top; y <= bottom; ++y)
			for (int x = left; x <= right; ++x)
				surface->Draw_Pixel(x, y, color, step, bits, pitch);
		++commands;
	}

private:
	static RadarShroudWalk *&current()
	{
		static thread_local RadarShroudWalk *walk = nullptr;
		return walk;
	}

	void finish()
	{
		if (current() != this) return;
		// Unlock can wait on the render owner and dispatch a window message.
		// Detach first so a nested draw cannot publish the same surface twice.
		current() = nullptr;
		if (commit) commit(surface, target, commands, origin);
	}

	Owner *const owner;
	const Origin origin;
	Surface *surface = nullptr;
	Texture *target = nullptr;
	Commit commit = nullptr;
	void *bits = nullptr;
	int pitch = 0;
	unsigned format = 0, step = 0, commands = 0;
};

using RadarShroudUpdate = RadarShroudWalk<Radar, SurfaceClass, TextureClass>;

}
#endif
