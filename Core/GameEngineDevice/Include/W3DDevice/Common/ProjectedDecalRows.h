/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#define RTS_HAS_PROJECTED_DECAL_ROWS 1
#include "W3DDevice/Common/ProjectedDecalTerrain.h"
#include "W3DDevice/Common/ProjectedShadowQueuePolicy.h"
#include "WWMath/vector3.h"
#include <emmintrin.h>
#include <stddef.h>
#include <string.h>
#include <typeinfo>

namespace rts { namespace decal {

// Only these exact root types have side-effect-free transform validation
// and user-data reads. A child may trigger a dirty ancestor's virtual update.
template<class Mesh, class HLod, class Object>
inline bool PlainRoot(const Object *object)
{
	if (!object) return true;
#if defined(_CPPRTTI) || defined(__cpp_rtti)
	return !object->Get_Container() &&
		(typeid(*object) == typeid(Mesh) || typeid(*object) == typeid(HLod));
#else
	return false;
#endif
}

// Two adjacent XYZ / packed diffuse / UV vertices, with no spare bytes
// written across the end of the pair. Preserve every diffuse bit.
inline void StorePair(void *destination, __m128 xy, __m128 zd, __m128 uv)
{
	unsigned char *bytes = static_cast<unsigned char *>(destination);
	const __m128 a = _mm_movelh_ps(xy, zd);
	const __m128 b = _mm_shuffle_ps(uv, xy, _MM_SHUFFLE(3, 2, 1, 0));
	const __m128 c = _mm_movehl_ps(uv, zd);
	memcpy(bytes, &a, 16);
	memcpy(bytes + 16, &b, 16);
	memcpy(bytes + 32, &c, 16);
}

// Keep the scalar dot product's operation order, including the Z term
// (the signed zero from an axis need not be positive).
inline __m128 Project(const Vector3 &axis, __m128 dx, __m128 dy, __m128 dz, Real offset)
{
	const __m128 xy = _mm_add_ps(_mm_mul_ps(_mm_set1_ps(axis.X), dx),
		_mm_mul_ps(_mm_set1_ps(axis.Y), dy));
	return _mm_add_ps(_mm_add_ps(xy, _mm_mul_ps(_mm_set1_ps(axis.Z), dz)),
		_mm_set1_ps(offset));
}

// The owner calls this only for ground decals in CPU staging. Validate
// and reserve both independent rings before the first write. No calls to
// a terrain service, game object or buffer owner inside the write loop.
template<class Map, class Vertex>
inline bool Append(Map &map, int left, int top, int width, int height, int border,
	Real scale, Real heightScale, Real bias, const Vector3 &origin,
	const Vector3 &uAxis, const Vector3 &vAxis, Real uOffset, Real vOffset,
	unsigned diffuse, int base, int vertexCursor, int indexCursor,
	ProjectedDecalUploadRange &range, Vertex *vertices, UnsignedShort *indices)
{
	typedef char PackedVertex[sizeof(Vertex) == 24 && offsetof(Vertex, x) == 0 &&
		offsetof(Vertex, y) == 4 && offsetof(Vertex, z) == 8 &&
		offsetof(Vertex, diffuse) == 12 && offsetof(Vertex, u) == 16 &&
		offsetof(Vertex, v) == 20 ? 1 : -1];
	(void)sizeof(PackedVertex);
	if (width < 2 || width > 104 || height < 2 || height > 104 || border < 0 ||
		base < 0 || base > ProjectedDecalUploadRange::VertexCapacity - width * height)
		return false;
	// Leave both cursors untouched on rejection, including a bad terrain
	// view. Do not even borrow map storage when the owner needs to flush.
	ProjectedDecalUploadRange pending = range;
	ProjectedDecalTerrain terrain;
	if (!pending.append(vertexCursor, width * height, indexCursor,
			(width - 1) * (height - 1) * 6) ||
		(_mm_getcsr() & _MM_MASK_MASK) != _MM_MASK_MASK ||
		!map.getProjectedDecalTerrain(left, top, width, height, terrain))
		return false;
	vertices += range.vertexCount;
	indices += range.indexCount;

	const __m128 color = _mm_castsi128_ps(_mm_set1_epi32(static_cast<int>(diffuse)));
	const short stride = static_cast<short>(width);
	const short diagonal = static_cast<short>(width + 1);
	const __m128i winding[2] = {
		_mm_setr_epi16(0, diagonal, stride, 0, 1, diagonal, 0, 0),
		_mm_setr_epi16(1, stride, 0, 1, diagonal, stride, 0, 0)
	};
	for (int row = 0; row < height; ++row)
	{
		const UnsignedByte *samples = terrain.heights + row * terrain.heightStride;
		const Real y = static_cast<Real>(top + row - border) * scale;
		if (width < 4)
		{
			for (int column = 0; column < width; ++column)
			{
				const Vector3 p(static_cast<Real>(left + column - border) * scale,
					y, static_cast<Real>(samples[column]) * heightScale + bias);
				vertices[column].x = p.X;
				vertices[column].y = p.Y;
				vertices[column].z = p.Z;
				vertices[column].diffuse = diffuse;
				vertices[column].u = Vector3::Dot_Product(uAxis, p - origin) + uOffset;
				vertices[column].v = Vector3::Dot_Product(vAxis, p - origin) + vOffset;
			}
		}
		else
		{
			const __m128 ys = _mm_set1_ps(y);
			const __m128 dy = _mm_sub_ps(ys, _mm_set1_ps(origin.Y));
			// An overlapping final group keeps all four reads and stores
			// in this row even when it ends at the last vertex of the map.
			for (int column = 0; ; column += 4)
			{
				if (column > width - 4) column = width - 4;
				const int first = left + column - border;
				const __m128 xs = _mm_mul_ps(_mm_cvtepi32_ps(_mm_setr_epi32(
					first, first + 1, first + 2, first + 3)), _mm_set1_ps(scale));
				int packed;
				memcpy(&packed, samples + column, 4);
				const __m128i zero = _mm_setzero_si128();
				const __m128i words = _mm_unpacklo_epi8(_mm_cvtsi32_si128(packed), zero);
				const __m128 heights = _mm_cvtepi32_ps(_mm_unpacklo_epi16(words, zero));
				const __m128 zs = _mm_add_ps(_mm_mul_ps(heights,
					_mm_set1_ps(heightScale)), _mm_set1_ps(bias));
				const __m128 dx = _mm_sub_ps(xs, _mm_set1_ps(origin.X));
				const __m128 dz = _mm_sub_ps(zs, _mm_set1_ps(origin.Z));
				const __m128 u = Project(uAxis, dx, dy, dz, uOffset);
				const __m128 v = Project(vAxis, dx, dy, dz, vOffset);
				StorePair(vertices + column, _mm_unpacklo_ps(xs, ys),
					_mm_unpacklo_ps(zs, color), _mm_unpacklo_ps(u, v));
				StorePair(vertices + column + 2, _mm_unpackhi_ps(xs, ys),
					_mm_unpackhi_ps(zs, color), _mm_unpackhi_ps(u, v));
				if (column == width - 4) break;
			}
		}
		vertices += width;
		if (row == height - 1) break;
		const UnsignedByte *bits = terrain.flips + row * terrain.flipStride;
		__m128i index = _mm_set1_epi16(static_cast<short>(base + row * width));
		for (int cell = 0; cell < width - 1; ++cell)
		{
			const int bit = terrain.firstBit + cell;
			const int flipped = (bits[bit >> 3] >> (bit & 7)) & 1;
			const __m128i six = _mm_add_epi16(index, winding[flipped]);
			memcpy(indices, &six, 6 * sizeof(UnsignedShort));
			indices += 6;
			index = _mm_add_epi16(index, _mm_set1_epi16(1));
		}
	}
	range = pending;
	return true;
}

} }
#endif
