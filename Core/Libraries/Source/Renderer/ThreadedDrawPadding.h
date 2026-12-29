/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Renderer/ThreadedRenderDevice.h"
#include <cstddef>
#include <cstring>
#include <type_traits>

namespace rts { namespace render { namespace detail {

// The queue compares the entire input prefix, including the padding after
// both bools. The same input may be assembled on the stack or in reused
// scratch storage depending on packet capacity. Normalize only those gaps
// after assigning the fields, including after a layout shrinks.
inline void ClearDrawInputPadding(ThreadedIndexedDraw &draw)
{
	static_assert(std::is_standard_layout<ThreadedIndexedDraw>::value &&
		std::is_standard_layout<LegacyVertexLayout>::value, "Expected a flat draw record");
	constexpr size_t afterTransform = offsetof(LegacyVertexLayout, preTransformed) +
		sizeof(LegacyVertexLayout::preTransformed);
	constexpr size_t afterFormat = offsetof(ThreadedIndexedDraw, useVertexFormat) +
		sizeof(ThreadedIndexedDraw::useVertexFormat);
	std::memset(reinterpret_cast<unsigned char *>(&draw.layout) + afterTransform, 0,
		offsetof(LegacyVertexLayout, elements) - afterTransform);
	std::memset(reinterpret_cast<unsigned char *>(&draw) + afterFormat, 0,
		offsetof(ThreadedIndexedDraw, texturePresenceMask) - afterFormat);
}

} } }
