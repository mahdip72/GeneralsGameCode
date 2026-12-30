/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "WWMath/matrix3d.h"
#include <emmintrin.h>

namespace rts::animation {

// The ISA-specific leaf shares only these layouts. Keep the cache,
// baseline math and dispatch definitions out of the AVX2 object.
struct alignas(16) RawPoseSample
{
	Matrix3D Rotation;
	Vector3 Translation;
	bool Visible;
};
static_assert(sizeof(RawPoseSample) == 64);

struct alignas(16) RawFrameKey;
struct RawRotationArc;

struct PackedRotationInterval
{
	__m128 A[4], B[4], Theta, Inverse, Linear, Flip;

	inline bool Prepare(const RawFrameKey *a, const RawFrameKey *b, const RawRotationArc *arcs);
	template<bool KeepColumns = false>
	inline bool Sample(float ratio, RawPoseSample *out, __m128 *columns = nullptr) const;
};
static_assert(sizeof(PackedRotationInterval) == 192);

}
