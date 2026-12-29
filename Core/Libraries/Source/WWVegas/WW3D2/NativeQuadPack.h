/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include <cstddef>
#include <cstring>
#include <type_traits>
#include "Renderer/NativeMatrixLanes.h"

class DynamicIBAccessClass;
class DynamicVBAccessClass;

namespace rts { namespace render {
bool CanPackSortedStreak(unsigned vertices, unsigned indices);
bool SetPackedEmitterBuffers(const DynamicIBAccessClass &indices, const DynamicVBAccessClass &vertices);
} }

namespace rts { namespace quad {

// Resolve every stage on the current material and pipeline, including
// disabled stages. These fields are adjacent on the x64 renderer. Compare
// the coordinate selector and four zero flags in one word, leaving the
// padding after projectedCoordinates entirely outside the read.
template<class Material, class Stage, size_t N, size_t Count>
inline bool MatchesBillboardStages(const Material &material,
	const Stage (&stages)[N], const unsigned (&uv)[Count])
{
	static_assert(Count <= N && std::is_standard_layout_v<Stage> &&
		std::is_same_v<decltype(Stage::textureCoordinateIndex), unsigned> &&
		sizeof(unsigned) == 4 && sizeof(bool) == 1 && sizeof(unsigned long long) == 8);
	constexpr size_t first = offsetof(Stage, textureCoordinateIndex);
	static_assert(offsetof(Stage, cameraSpacePosition) == first + 4 &&
		offsetof(Stage, cameraSpaceNormal) == first + 5 &&
		offsetof(Stage, cameraSpaceReflectionVector) == first + 6 &&
		offsetof(Stage, textureTransformEnable) == first + 7);
	unsigned long long mismatch = 0;
	for (unsigned i = 0; i < Count; ++i) {
		if (material.Peek_Mapper(i)) return false;
		const auto &stage = stages[i];
		unsigned long long coordinates;
		std::memcpy(&coordinates, reinterpret_cast<const unsigned char *>(&stage) + first, sizeof(coordinates));
		mismatch |= coordinates ^ uv[i];
		mismatch |= stage.textureTransformCount | static_cast<unsigned>(stage.projectedCoordinates);
	}
	return mismatch == 0;
}

inline bool NearestMode()
{
	return (_mm_getcsr() & (_MM_ROUND_MASK | _MM_MASK_MASK)) ==
		(_MM_ROUND_NEAREST | _MM_MASK_MASK);
}

template<class Color>
inline __m128i PackColorLanes(const Color &color)
{
	// Under round-to-nearest, truncating float(x*255) gives the same byte
	// as truncating double(x)*255. For 2^m <= k < 2^(m+1), k < 255, the
	// float just below k/255 is spaced by 2^(m-31). Its product falls
	// below k by (k*2^(7-m) mod 255) such units, at least 128. That's
	// >= half an ulp at k, with equality only at a power of two, where
	// the gap BELOW k is smaller. At 255 the predecessor gap is 255*2^-24.
	// Load exactly one live RGBA tuple. Vector4 need only be float-aligned.
	static_assert(std::is_standard_layout_v<Color> && sizeof(Color) == sizeof(__m128) &&
		offsetof(Color, X) == 0 && offsetof(Color, Y) == 4 &&
		offsetof(Color, Z) == 8 && offsetof(Color, W) == 12);
	__m128 rgba;
	std::memcpy(&rgba, &color, sizeof(rgba));
	const __m128 bgra = _mm_shuffle_ps(rgba, rgba, _MM_SHUFFLE(3, 0, 1, 2));
	const __m128 clamped = _mm_min_ps(_mm_max_ps(bgra, _mm_setzero_ps()), _mm_set1_ps(1.0f));
	const __m128i bytes = _mm_cvttps_epi32(_mm_mul_ps(clamped, _mm_set1_ps(255.0f)));
	const __m128i words = _mm_packs_epi32(bytes, _mm_setzero_si128());
	// The low dword is ARGB. Leave all other lanes zero so the direct
	// billboard writer can combine this value with normals and UVs.
	return _mm_packus_epi16(words, _mm_setzero_si128());
}

template<class Color>
inline unsigned int PackColor(const Color &color)
{
	return static_cast<unsigned int>(_mm_cvtsi128_si32(PackColorLanes(color)));
}

inline bool FiniteView(const float *values)
{
	// Subnormal comparisons can also raise floating point exceptions.
	// Let the original scalar checks see those in their original order.
	return rts::render::matrix_lanes::NormalOrZeroMatrix(values, 16);
}

// Only a fallback or a changed tracker needs the WWMath copy. Transpose
// the original GET_VIEW result without fetching a later camera.
template<class Matrix>
inline void UnpackView(const float *values, Matrix &out)
{
	for (unsigned row = 0; row < 4; ++row)
		for (unsigned col = 0; col < 4; ++col)
			out[row][col] = values[col * 4 + row];
}

template<class Output, class Source, class Color>
inline bool PackStreak(Output *out, const Source *vertices, unsigned count,
	const Color *colors, unsigned points)
{
	static_assert(sizeof(Output) == 44 && offsetof(Output, diffuse) == 24 &&
		offsetof(Output, u1) == 28 && offsetof(Output, v1) == 32 &&
		offsetof(Output, x) == 0 && offsetof(Output, z) == 8 &&
		offsetof(Source, x) == 0 && offsetof(Source, z) == 8 &&
		offsetof(Source, v1) == offsetof(Source, u1) + 4, "unexpected streak vertex format");
	if (!out || !vertices || !colors || !count || count > 258 || (count - 1) / 2 >= points ||
		!NearestMode())
		return false;
	// Only position, diffuse and UV0 belong to this writer. Retain normal
	// and UV1 exactly, even when the previous writer was a billboard.
	for (unsigned i = 0; i < count; i += 2)
	{
		const unsigned packed = PackColor(colors[i / 2]);
		const auto write = [&](unsigned j) {
			std::memcpy(&out[j].x, &vertices[j].x, 3 * sizeof(float));
			out[j].diffuse = packed;
			std::memcpy(&out[j].u1, &vertices[j].u1, 2 * sizeof(float));
		};
		write(i);
		if (i + 1 < count) write(i + 1);
	}
	return true;
}

} }
#endif