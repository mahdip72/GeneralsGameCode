/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#if defined(_WIN64)
#include <vector>

class TextureClass;

// A procedural atlas is assembled before a texture exists. All levels are
// tightly packed BGRA8. No borrowed tiles survive a call to place().
class RenderTreeTextureAtlas
{
public:
	enum { TileWidth = 64, TileLevels = 7, MaxLevels = 12 };
	bool begin(unsigned width);
	bool place(unsigned x, unsigned y, const unsigned char *const (&source)[TileLevels]);
	bool finish();
	bool publish(TextureClass *destination) const;

private:
	std::vector<unsigned char> pixels;
	unsigned offset[MaxLevels] = {};
	unsigned edge = 0;
	unsigned count = 0;
	bool complete = false;
};
#endif
