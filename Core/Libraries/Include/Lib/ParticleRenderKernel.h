#pragma once

#include "Lib/BaseTypeCore.h"

/* Owner-captured values only. Neither a particle nor a renderer is borrowed. */
struct ParticleRenderInput
{
	Real x, y, z, size;
	Real red, green, blue, alpha, angle;
	unsigned personality;
};

struct ParticleRenderOutput
{
	unsigned visible;
	unsigned angle;
};

struct ParticleRenderBounds
{
	Real centerX, centerY, centerZ;
	Real extentX, extentY, extentZ;
};

enum { PARTICLE_RENDER_MAX_COUNT = 65536 };

/* No compaction here: the owner publishes visible results in source order and
 * applies the legacy per-system cap only after the joined preparation. */
bool PrepareParticleRenderRange(const ParticleRenderInput *input,
	ParticleRenderOutput *output, unsigned count,
	const ParticleRenderBounds &bounds, unsigned begin, unsigned end);

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#include <emmintrin.h>
#include <cstring>

// Owner-only small emitters. The tick capture is immutable while we fill
// the whole span, and the camera and destination belong to this draw.
// Return -1 without writing if an emitter could straddle a batch boundary.
template<class Position, class Color>
inline int CompactParticleSpan(const ParticleRenderInput *input, unsigned count,
	const ParticleRenderBounds &bounds, unsigned capacity, Position *positions,
	Real *sizes, Color *colors, unsigned char *angles, unsigned *personalities)
{
	if (!input || !count || count >= 256 || count > capacity ||
		(_mm_getcsr() & _MM_MASK_MASK) != _MM_MASK_MASK) return -1;

	const __m128 center = _mm_set_ps(0, bounds.centerZ, bounds.centerY, bounds.centerX);
	const __m128 extent = _mm_set_ps(0, bounds.extentZ, bounds.extentY, bounds.extentX);
	int visible = 0;
	for (unsigned i = 0; i < count; ++i)
	{
		// The fourth input is size. Only xyz participate in the test.
		// Strict greater-than keeps boundary and unordered results visible.
		const ParticleRenderInput &p = input[i];
		__m128 point;
		std::memcpy(&point, &p, sizeof(point));
		const __m128 distance = _mm_and_ps(_mm_castsi128_ps(_mm_set1_epi32(0x7fffffff)),
			_mm_sub_ps(point, center));
		const __m128 radius = _mm_shuffle_ps(point, point, _MM_SHUFFLE(3,3,3,3));
		if (_mm_movemask_ps(_mm_cmpgt_ps(distance, _mm_add_ps(extent, radius))) & 7) continue;
		if (personalities) personalities[visible] = p.personality;
		positions[visible].Set(p.x, p.y, p.z);
		sizes[visible] = p.size;
		colors[visible].Set(p.red, p.green, p.blue, p.alpha);
		angles[visible] = static_cast<unsigned char>(p.angle * 255.0f / (2.0f * PI));
		++visible;
	}
	return visible;
}
#endif
