#pragma once

#if defined(_M_X64) && !defined(_M_ARM64EC)
#include <xmmintrin.h>
#endif

namespace rts { namespace render { namespace detail {

// Row-major D3D11 world, view and projection products. All three matrices
// occupy separate storage. The initial zero addition is observable with
// signed zero, so retain it along with all four original rounding steps.
inline void MultiplyMatricesScalar(const float *left, const float *right, float *product)
{
	for (unsigned int row = 0; row < 4; ++row)
		for (unsigned int column = 0; column < 4; ++column)
		{
			float value = 0.0f;
			for (unsigned int component = 0; component < 4; ++component)
				value += left[row * 4 + component] * right[component * 4 + column];
			product[row * 4 + column] = value;
		}
}

inline void MultiplyMatrices(const float *left, const float *right, float *product)
{
#if defined(_M_X64) && !defined(_M_ARM64EC)
	// Parallelize independent columns only. Keep the old exception order
	// for callers with floating-point traps enabled.
	if ((_mm_getcsr() & _MM_MASK_MASK) == _MM_MASK_MASK)
	{
		const __m128 x = _mm_loadu_ps(right);
		const __m128 y = _mm_loadu_ps(right + 4);
		const __m128 z = _mm_loadu_ps(right + 8);
		const __m128 w = _mm_loadu_ps(right + 12);
		for (unsigned int i = 0; i < 16; i += 4)
		{
			const __m128 a = _mm_loadu_ps(left + i);
			__m128 v = _mm_add_ps(_mm_setzero_ps(),
				_mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(0,0,0,0)), x));
			v = _mm_add_ps(v, _mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(1,1,1,1)), y));
			v = _mm_add_ps(v, _mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(2,2,2,2)), z));
			v = _mm_add_ps(v, _mm_mul_ps(_mm_shuffle_ps(a, a, _MM_SHUFFLE(3,3,3,3)), w));
			_mm_storeu_ps(product + i, v);
		}
		return;
	}
#endif
	MultiplyMatricesScalar(left, right, product);
}

} } }
