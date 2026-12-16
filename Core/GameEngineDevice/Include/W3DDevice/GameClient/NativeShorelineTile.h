#pragma once

#include <emmintrin.h>
#include <stddef.h>

namespace rts
{
namespace render
{
// A single DX8 VB and DrawGameTriangles both carry a 16-bit vertex count.
// Retain only complete maps. Larger maps use the ordinary streaming path.
inline bool CanRetainNativeShoreline(int count)
{
	return count > 0 && count <= 65535 / 4;
}

// Four XYZNDUV2 vertices form exactly eleven SSE2 stores. The only nonzero
// lanes are XYZ and U1. Keep the original float bits, including signed zero.
// Neither the tile array nor the suballocated dynamic buffer requires alignment.
template<class Vertex, class Tile>
__forceinline void WriteNativeShorelineVertices(Vertex *vertices, const Tile &tile)
{
	static_assert(sizeof(Vertex) == 44 && offsetof(Vertex, x) == 0 &&
		offsetof(Vertex, y) == 4 && offsetof(Vertex, z) == 8 &&
		offsetof(Vertex, u1) == 28, "Shoreline packing requires XYZNDUV2");
	static_assert(sizeof(tile.verts) == 48, "Expected four XYZ positions");

	const __m128i xyz = _mm_set_epi32(0, -1, -1, -1);
	const __m128i xy = _mm_set_epi32(0, 0, -1, -1);
	const __m128i x = _mm_set_epi32(0, 0, 0, -1);
	const __m128i a = _mm_castps_si128(_mm_loadu_ps(tile.verts));
	const __m128i b = _mm_castps_si128(_mm_loadu_ps(tile.verts + 4));
	const __m128i c = _mm_castps_si128(_mm_loadu_ps(tile.verts + 8));
	const __m128i t0 = _mm_castps_si128(_mm_load_ss(&tile.t0));
	const __m128i t1 = _mm_castps_si128(_mm_load_ss(&tile.t1));
	const __m128i t2 = _mm_castps_si128(_mm_load_ss(&tile.t2));
	const __m128i t3 = _mm_castps_si128(_mm_load_ss(&tile.t3));

	// Each position block splits across two stores with complementary masks.
	__m128i *out = reinterpret_cast<__m128i *>(vertices);
	_mm_storeu_si128(out + 0, _mm_and_si128(a, xyz));      // x0 y0 z0  -
	_mm_storeu_si128(out + 1, _mm_slli_si128(t0, 12));     //  -  -  - u0
	_mm_storeu_si128(out + 2, _mm_andnot_si128(xyz, a));   //  -  -  - x1
	_mm_storeu_si128(out + 3, _mm_and_si128(b, xy));       // y1 z1  -  -
	_mm_storeu_si128(out + 4, _mm_slli_si128(t1, 8));      //  -  - u1  -
	_mm_storeu_si128(out + 5, _mm_andnot_si128(xy, b));    //  -  - x2 y2
	_mm_storeu_si128(out + 6, _mm_and_si128(c, x));        // z2  -  -  -
	_mm_storeu_si128(out + 7, _mm_slli_si128(t2, 4));      //  - u2  -  -
	_mm_storeu_si128(out + 8, _mm_andnot_si128(x, c));     //  - x3 y3 z3
	_mm_storeu_si128(out + 9, _mm_setzero_si128());
	_mm_storeu_si128(out + 10, t3);                        // u3  -  -  -
}

__forceinline void WriteNativeShorelineIndices(unsigned short *indices, int base, bool flipped)
{
	// 0,2,3,0,1,2 or 1,3,0,1,2,3 using the current terrain diagonal.
	const int first = base + static_cast<int>(flipped);
	indices[0] = static_cast<unsigned short>(first);
	indices[1] = static_cast<unsigned short>(first + 2);
	indices[2] = static_cast<unsigned short>(base + (flipped ? 0 : 3));
	indices[3] = static_cast<unsigned short>(first);
	indices[4] = static_cast<unsigned short>(first + 1);
	indices[5] = static_cast<unsigned short>(first + 2);
}

template<class Vertex, class Tile>
__forceinline void WriteNativeShorelineTile(Vertex *vertices, unsigned short *indices,
	const Tile &tile, int base, bool flipped)
{
	WriteNativeShorelineVertices(vertices, tile);
	WriteNativeShorelineIndices(indices, base, flipped);
}
}
}
