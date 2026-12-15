#if defined(_M_X64) && !defined(_M_ARM64EC)
#include "W3DDevice/GameClient/NativeShorelineTile.h"

#include <stdio.h>
#include <string.h>

namespace
{
// Standalone equivalents of the two PODs. Production also statically checks
// the real vertex offsets and tile position size in the same template.
struct Vertex
{
	float x, y, z, nx, ny, nz;
	unsigned diffuse;
	float u1, v1, u2, v2;
};

struct Tile
{
	int xy;
	float verts[12];
	float t0, t1, t2, t3;
};

bool CheckRetained()
{
	using namespace rts::render;
	if (CanRetainNativeShoreline(-1) || CanRetainNativeShoreline(0) ||
		!CanRetainNativeShoreline(1) || !CanRetainNativeShoreline(16383) ||
		CanRetainNativeShoreline(16384) || CanRetainNativeShoreline(0x7fffffff))
		return false;

	// Sparse selections cross two 512-tile boundaries in either orientation.
	// Flip every diagonal on a second pass without regenerating any vertices.
	static Vertex resident[16383 * 4];
	static Tile source[16383];
	for (int i = 0; i < 16383; ++i)
	{
		for (int j = 0; j < 12; ++j)
			source[i].verts[j] = float(i * 12 + j);
		source[i].t2 = -float(i);
		WriteNativeShorelineVertices(resident + i * 4, source[i]);
	}
	for (int axis = 0; axis < 2; ++axis)
		for (int pass = 0; pass < 2; ++pass)
			for (int ordinal = 0; ordinal < 1025; ++ordinal)
			{
				const int major = ordinal / 41;
				const int minor = ordinal % 41;
				const int x = axis ? major : minor;
				const int y = axis ? minor : major;
				const int record = ordinal == 1024 ? 16382 : major * 600 + minor * 7;
				const int local = 4 * (ordinal % 512);
				const bool flipped = ((x + 2 * y + pass) & 1) != 0;
				Vertex streamed[4];
				unsigned short dense[6], sparse[6];
				WriteNativeShorelineTile(streamed, dense, source[record], local, flipped);
				WriteNativeShorelineIndices(sparse, record * 4, flipped);
				for (int j = 0; j < 6; ++j)
					if (sparse[j] >= 16383 * 4 ||
						memcmp(&streamed[dense[j] - local], &resident[sparse[j]], sizeof(Vertex)))
						return false;
			}
	return true;
}

bool CheckTile(int offset, int base, bool flipped, unsigned &seed)
{
	// Vary both source and destination mod 16. Guard the whole output, since
	// only six indices and exactly 176 bytes of vertex data belong to a tile.
	alignas(16) Tile tiles[4];
	alignas(16) Vertex actual[9], expected[9];
	alignas(16) unsigned short indices[12], reference[12];
	Tile &tile = tiles[offset];
	unsigned bits[17];
	for (unsigned &word : bits)
	{
		seed = seed * 1664525u + 1013904223u;
		word = seed;
	}
	bits[1] = 0x80000000u;
	bits[7] = 1u;
	bits[15] = 0x7fc12345u;
	static_assert(sizeof(bits) == sizeof(tile));
	memcpy(&tile, bits, sizeof(bits));
	memset(actual, 0xa5, sizeof(actual));
	memset(expected, 0xa5, sizeof(expected));
	memset(indices, 0xa5, sizeof(indices));
	memset(reference, 0xa5, sizeof(reference));

	const float depths[] = {tile.t0, tile.t1, tile.t2, tile.t3};
	for (int i = 0; i < 4; ++i)
	{
		Vertex &v = expected[offset + 1 + i];
		v = {};
		v.x = tile.verts[3 * i];
		v.y = tile.verts[3 * i + 1];
		v.z = tile.verts[3 * i + 2];
		v.u1 = depths[i];
	}
	const int patterns[][6] = {{0, 2, 3, 0, 1, 2}, {1, 3, 0, 1, 2, 3}};
	for (int i = 0; i < 6; ++i)
		reference[offset + 1 + i] = static_cast<unsigned short>(base + patterns[flipped][i]);

	rts::render::WriteNativeShorelineTile(actual + offset + 1, indices + offset + 1,
		tile, base, flipped);
	return memcmp(actual, expected, sizeof(actual)) == 0 &&
		memcmp(indices, reference, sizeof(indices)) == 0;
}
}

int main()
{
	if (!CheckRetained())
	{
		fprintf(stderr, "Retained shoreline selection mismatch\n");
		return 1;
	}
	unsigned seed = 0x2b8a9735u;
	for (int offset = 0; offset < 4; ++offset)
		for (int base = 0; base < 512 * 4; base += 4)
			for (int flip = 0; flip < 2; ++flip)
				if (!CheckTile(offset, base, flip != 0, seed))
				{
					fprintf(stderr, "Shoreline mismatch for offset %d, base %d, flip %d\n",
						offset, base, flip);
					return 1;
				}
	return 0;
}
#else
int main() { return 77; }
#endif
