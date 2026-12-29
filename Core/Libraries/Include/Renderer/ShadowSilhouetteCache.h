/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <stddef.h>
#include <string.h>
#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#if !defined(_M_ARM64EC)
#include <emmintrin.h>
#endif
#endif

namespace rts {
namespace render {

// One cache per immutable mesh adjacency table, accessed on the game thread.
// The input is the complete set of face-side comparisons for this light.
// Edge lists are copied before either strip builder can reorder them in place.
class ShadowSilhouetteCache
{
public:
	enum { MaxFaces = 512, MaxIndices = 256, Slots = 4 };

	ShadowSilhouetteCache() : next(0)
	{
		for (unsigned int i = 0; i < Slots; ++i) entries[i].faces = 0;
	}

	int lookup(const unsigned char *visible, unsigned int faces, short *out,
		int capacity) const
	{
		if (!visible || !faces || faces > MaxFaces || !out) return -1;
		for (unsigned int i = 0; i < Slots; ++i)
		{
			const Entry &e = entries[i];
			if (e.faces == faces && e.count <= capacity &&
				memcmp(e.visible, visible, faces) == 0)
			{
				memcpy(out, e.edges, e.count * sizeof(short));
				return e.count;
			}
		}
		return -1;
	}

	void remember(const unsigned char *visible, unsigned int faces,
		const short *indices, int count)
	{
		if (!visible || !faces || faces > MaxFaces || !indices ||
			count < 0 || count > MaxIndices || count % 2 != 0)
			return;
		Entry &e = entries[next];
		e.faces = faces;
		e.count = count;
		memcpy(e.visible, visible, faces);
		memcpy(e.edges, indices, count * sizeof(short));
		next = (next + 1) % Slots;
	}

private:
	struct Entry
	{
		unsigned int faces;
		int count;
		unsigned char visible[MaxFaces];
		short edges[MaxIndices];
	};
	Entry entries[Slots];
	unsigned int next;
};

// Four independent faces. Keep the original subtraction and left-associated
// dot product. Precomputed plane constants change the answer at grazing angles.
struct ShadowFaceBlock
{
	float x[4], y[4], z[4], nx[4], ny[4], nz[4];

	template<class Vector>
	void Set(unsigned int lane, const Vector &vertex, const Vector &normal)
	{
		x[lane] = vertex.X;
		y[lane] = vertex.Y;
		z[lane] = vertex.Z;
		nx[lane] = normal.X;
		ny[lane] = normal.Y;
		nz[lane] = normal.Z;
	}

	template<class Vector>
	unsigned int Classify(const Vector &light) const
	{
#if defined(_M_X64) || defined(__x86_64__)
		const __m128 dx = _mm_sub_ps(_mm_loadu_ps(x), _mm_set1_ps(light.X));
		const __m128 dy = _mm_sub_ps(_mm_loadu_ps(y), _mm_set1_ps(light.Y));
		const __m128 dz = _mm_sub_ps(_mm_loadu_ps(z), _mm_set1_ps(light.Z));
		const __m128 xy = _mm_add_ps(_mm_mul_ps(dx, _mm_loadu_ps(nx)), _mm_mul_ps(dy, _mm_loadu_ps(ny)));
		const __m128 dot = _mm_add_ps(xy, _mm_mul_ps(dz, _mm_loadu_ps(nz)));
		return _mm_movemask_ps(_mm_cmplt_ps(dot, _mm_setzero_ps()));
#else
		unsigned int mask = 0;
		for (unsigned int i = 0; i < 4; ++i)
			if ((x[i] - light.X) * nx[i] + (y[i] - light.Y) * ny[i] + (z[i] - light.Z) * nz[i] < 0.0f)
				mask |= 1U << i;
		return mask;
#endif
	}
};

// A private dynamic volume already contains the result of sorting the
// silhouette into strips. Only its odd vertices depend on extrusion.
// A mask belongs to exactly one immutable adjacency table incarnation.
class ShadowStripMask
{
public:
	ShadowStripMask() : table(0), faces(0) {}
	void Invalidate() { table = 0; }
	bool Valid() const { return table != 0; }

	template<class Vector>
	void Classify(unsigned int id, const ShadowFaceBlock *blocks, unsigned int count, const Vector &light)
	{
		table = 0;
		if (!blocks || !id || !count || count > ShadowSilhouetteCache::MaxFaces) return;
		faces = count;
		for (unsigned int i = 0; i < count; i += 8)
		{
			const ShadowFaceBlock *pair = blocks + i / 4;
			unsigned int bits = pair[0].Classify(light);
			if (i + 4 < count) bits |= pair[1].Classify(light) << 4;
			if (count - i < 8) bits &= (1U << (count - i)) - 1;
			mask[i / 8] = static_cast<unsigned char>(bits);
		}
		table = id;
	}

	bool Expand(unsigned char *out, unsigned int count) const
	{
		if (!table || !out || faces != count) return false;
		for (unsigned int i = 0; i < count; ++i)
			out[i] = (mask[i / 8] >> (i % 8)) & 1;
		return true;
	}

	void Remember(const ShadowStripMask &source)
	{
		table = source.table;
		faces = source.faces;
		if (table) memcpy(mask, source.mask, (faces + 7) / 8);
	}

	template<class Volume, class Vector>
	bool Reproject(const ShadowStripMask &current, Volume &volume, int edgeIndices,
		const Vector &light, float distance, bool packed = false) const
	{
		const int vertices = volume.GetNumActiveVertex();
		if (!table || table != current.table || faces != current.faces ||
			edgeIndices <= 0 || (edgeIndices & 1) || edgeIndices != volume.GetNumActivePolygon() ||
			edgeIndices > volume.GetNumPolygon() || vertices <= 0 || (vertices & 1) ||
			vertices > volume.GetNumVertex() || memcmp(mask, current.mask, (faces + 7) / 8))
			return false;
		Vector *points = volume.GetVertex(0);
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		if (packed && sizeof(Vector) == 3 * sizeof(float) && offsetof(Vector, X) == 0 &&
			offsetof(Vector, Y) == sizeof(float) && offsetof(Vector, Z) == 2 * sizeof(float) &&
			(_mm_getcsr() & _MM_MASK_MASK) == _MM_MASK_MASK)
		{
			// Keep the scalar path for exceptional inputs where the operand
			// chosen for a NaN payload can depend on register allocation.
			const __m128 inputs = _mm_set_ps(distance, light.Z, light.Y, light.X);
			const __m128i exponent = _mm_set1_epi32(0x7f800000);
			const __m128i bits = _mm_and_si128(_mm_castps_si128(inputs), exponent);
			if (!_mm_movemask_epi8(_mm_cmpeq_epi32(bits, exponent)))
			{
				const __m128 sun = _mm_shuffle_ps(inputs, inputs, _MM_SHUFFLE(2, 2, 1, 0));
				const __m128 scale = _mm_set1_ps(distance);
				for (int i = 0; i < vertices; i += 2)
				{
					// The fourth lane is the old tip's X, within this pair.
					// Replace it before arithmetic to avoid spurious FP flags.
					__m128 input;
					memcpy(&input, points + i, sizeof(input));
					const __m128 base = _mm_shuffle_ps(input, input, _MM_SHUFFLE(2, 2, 1, 0));
					const __m128 tip = _mm_add_ps(_mm_mul_ps(_mm_sub_ps(base, sun), scale), base);
					memcpy(static_cast<void *>(points + i + 1), &tip, 2 * sizeof(float));
					_mm_store_ss(&points[i + 1].Z, _mm_movehl_ps(tip, tip));
				}
				return true;
			}
		}
#else
		(void)packed;
#endif
		for (int i = 0; i < vertices; i += 2)
		{
			Vector tip = points[i] - light;
			tip *= distance;
			tip += points[i];
			points[i + 1] = tip;
		}
		return true;
	}

private:
	unsigned int table, faces;
	unsigned char mask[(ShadowSilhouetteCache::MaxFaces + 7) / 8];
};

} }
