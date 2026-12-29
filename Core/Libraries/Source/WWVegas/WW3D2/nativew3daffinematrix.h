/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
**
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#pragma once

#include "Renderer/LegacyRenderState.h"
#include "WWMath/matrix3d.h"
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include <xmmintrin.h>
#endif

namespace rts { namespace render {

inline void CopyNativeAffineValues(const Matrix3D &source, float (&values)[16])
{
	// WWMath uses column vectors; renderer constants use D3D row vectors.
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	static_assert(sizeof(Vector4) == 4 * sizeof(float), "packed WWMath row");
	__m128 a = _mm_loadu_ps(&source[0].X);
	__m128 b = _mm_loadu_ps(&source[1].X);
	__m128 c = _mm_loadu_ps(&source[2].X);
	__m128 d = _mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f);
	_MM_TRANSPOSE4_PS(a, b, c, d);
	_mm_storeu_ps(values, a);
	_mm_storeu_ps(values + 4, b);
	_mm_storeu_ps(values + 8, c);
	_mm_storeu_ps(values + 12, d);
#else
	for (unsigned int row = 0; row < 3; ++row)
	{
		for (unsigned int column = 0; column < 4; ++column)
			values[column * 4 + row] = source[row][column];
	}
	values[3] = 0.0f;
	values[7] = 0.0f;
	values[11] = 0.0f;
	values[15] = 1.0f;
#endif
}

inline void CopyNativeAffine(const Matrix3D &source, RenderMatrix4 *destination)
{
	CopyNativeAffineValues(source, destination->values);
}

} }
