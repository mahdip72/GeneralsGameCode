/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/BaseTypeCore.h"

// A synchronous read of a complete vertex rectangle and the diagonals of
// its interior cells. No map storage survives an upload, callback or draw.
struct ProjectedDecalTerrain
{
	const UnsignedByte *heights, *flips;
	Int heightStride, flipStride, firstBit;

	bool select(Int x, Int y, Int width, Int height, const UnsignedByte *data,
		Int size, Int columns, Int rows, const UnsignedByte *states, Int pitch)
	{
		if (!data || !states || size <= 0 || width < 2 || height < 2 ||
			width > 104 || height > 104 || columns < width || rows < height ||
			x < 0 || x > columns - width || y < 0 || y > rows - height ||
			static_cast<unsigned long long>(columns) * rows != static_cast<unsigned>(size) ||
			pitch != 1 + ((columns - 1) >> 3))
			return false;
		heights = data + (y * columns + x);
		flips = states + (y * pitch + (x >> 3));
		heightStride = columns;
		flipStride = pitch;
		firstBit = x & 7;
		return true;
	}
};
