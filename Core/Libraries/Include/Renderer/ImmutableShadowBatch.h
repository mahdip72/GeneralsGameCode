/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#ifndef RTS_RENDERER_IMMUTABLE_SHADOW_BATCH_H
#define RTS_RENDERER_IMMUTABLE_SHADOW_BATCH_H

#include "Renderer/RendererDevice.h"
#include "Renderer/ImmutableShadowGeometry.h"
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include <bit>
#endif

namespace rts { namespace render {

namespace shadow_lanes
{
// A draw always has exactly three complete rows. Keep this fixed-size
// check local to the draw so a rejection never touches a later descriptor.
template<bool Packed>
inline bool FiniteTransform(const float (&values)[12])
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	if (Packed)
	{
		const __m128i first = _mm_max_epu8(ExponentBytes(values), ExponentBytes(values + 4));
		return FiniteExponents(_mm_max_epu8(first, ExponentBytes(values + 8)));
	}
#endif
	return Finite<false>(values, 12);
}

// The sealed block already proved each local index and triangle count.
// Bound the concatenation as well, before retaining or submitting anything.
template<bool Packed>
inline bool ValidBatch(const ImmutableShadowDraw *draws, unsigned int count,
	unsigned int *outVertices, unsigned int *outIndices)
{
	if (!draws || !count || count > ImmutableShadowGeometry::MaxDraws)
		return false;
	unsigned int vertices = 0, indices = 0;
	for (unsigned int i = 0; i < count; ++i)
	{
		const ImmutableShadowGeometry *geometry = draws[i].geometry;
		if (!geometry) return false;
		// Each previous total and each sealed count fits in 16 bits.
		vertices += geometry->VertexCount();
		indices += geometry->IndexCount();
		if (vertices > ImmutableShadowGeometry::MaxVertices || indices > ImmutableShadowGeometry::MaxIndices ||
			!FiniteTransform<Packed>(draws[i].transform)) return false;
	}
	if (outVertices) *outVertices = vertices;
	if (outIndices) *outIndices = indices;
	return true;
}

} // namespace shadow_lanes

inline bool ValidImmutableShadowBatch(const ImmutableShadowDraw *draws, unsigned int count,
	unsigned int *outVertices = nullptr, unsigned int *outIndices = nullptr)
{
	return shadow_lanes::Enabled() ?
		shadow_lanes::ValidBatch<true>(draws, count, outVertices, outIndices) :
		shadow_lanes::ValidBatch<false>(draws, count, outVertices, outIndices);
}

// Match CopyMatrix(Matrix3D): WWMath column vectors to D3D row vectors.
inline RenderMatrix4 ImmutableShadowWorld(const ImmutableShadowDraw &draw)
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	// The packet only stores three rows. Supply the affine row explicitly
	// and transpose by shuffling bits, including signed zero. Construct the
	// complete value without first calling RenderMatrix4::setIdentity().
	static_assert(sizeof(draw.transform) == 3 * sizeof(__m128), "Three packed affine rows");
	__m128 x = _mm_loadu_ps(draw.transform);
	__m128 y = _mm_loadu_ps(draw.transform + 4);
	__m128 z = _mm_loadu_ps(draw.transform + 8);
	__m128 w = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
	_MM_TRANSPOSE4_PS(x, y, z, w);
	float values[16];
	_mm_storeu_ps(values, x);
	_mm_storeu_ps(values + 4, y);
	_mm_storeu_ps(values + 8, z);
	_mm_storeu_ps(values + 12, w);
	static_assert(sizeof(RenderMatrix4::values) == sizeof(values) && sizeof(RenderMatrix4) == sizeof(values),
		"The entire render matrix is sixteen packed floats");
	return std::bit_cast<RenderMatrix4>(values);
#else
	RenderMatrix4 world;
	for (unsigned int row = 0; row < 4; ++row)
	{
		for (unsigned int column = 0; column < 3; ++column)
			world.values[4 * row + column] = draw.transform[4 * column + row];
		world.values[4 * row + 3] = row == 3 ? 1.0f : 0.0f;
	}
	return world;
#endif
}

} }
#endif
