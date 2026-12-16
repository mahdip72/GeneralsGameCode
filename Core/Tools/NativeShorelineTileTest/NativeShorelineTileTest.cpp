#if defined(_M_X64) && !defined(_M_ARM64EC)
#include "W3DDevice/GameClient/NativeShorelineTile.h"

#include <initializer_list>
#include <optional>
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
	int m_xy;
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

// Compile the actual sorted draw loop with observable native admissions.
// One row or column spans two batches, so a rejected second batch also
// exercises cleanup after a successful partial submission.
namespace shoreline
{
using Int = int;
using Bool = bool;
using UnsignedShort = unsigned short;
using VertexFormatXYZNDUV2 = Vertex;
using shoreLineTileInfo = Tile;
constexpr int DEFAULT_MAX_BATCH_SHORELINE_TILES = 512;
constexpr int tiles = DEFAULT_MAX_BATCH_SHORELINE_TILES + 1;
constexpr int WW3D_FORMAT_A8R8G8B8 = 1, GAME_RENDER_STATE_COLOR_WRITE_MASK = 2;
constexpr int GAME_COLOR_WRITE_ALPHA = 8, GAME_COLOR_WRITE_RED = 4;
constexpr int GAME_COLOR_WRITE_BLUE = 1, GAME_COLOR_WRITE_GREEN = 2;
constexpr int GAME_TEXTURE_STAGE_COORDINATE_INDEX = 0, GAME_TRANSFORM_WORLD = 0;
constexpr int GAME_BUFFER_TYPE_DYNAMIC_IMMEDIATE = 1, dynamic_fvf_type = 1;

enum Fault { None, RevokeOptional, VertexLock, IndexLock, VertexUpload, IndexUpload,
	PriorError, IndexBind, VertexBind, ReplaceAtIndex, ReplaceAtVertex };

struct Probe
{
	Fault fault;
	int batch, draws, vertexAccess, indexAccess, indexBinds, vertexBinds;
	int failure, mask, invalidations;
	unsigned revision;
	bool hit(Fault phase) const { return fault == phase && draws == batch; }
} probe;

struct ShaderClass
{
	enum { PASS_LEQUAL = 1 };
	static ShaderClass _PresetOpaque2DShader;
	void Set_Depth_Compare(int) {}
	static void Invalidate() { ++probe.invalidations; }
};
ShaderClass ShaderClass::_PresetOpaque2DShader;
struct VertexMaterialClass
{
	enum { PRELIT_DIFFUSE = 1 };
	static VertexMaterialClass *Get_Preset(int) { return nullptr; }
};
void REF_PTR_RELEASE(VertexMaterialClass *) {}
struct Matrix3D { explicit Matrix3D(bool) {} };
struct CameraClass {};
struct Settings { bool m_showSoftWaterEdge = true; int m_transparentWaterDepth = 1; };
Settings settings, *TheGlobalData = &settings, *TheWaterTransparency = &settings;

struct DynamicVBAccessClass
{
	DynamicVBAccessClass(int, int, int) { ++probe.vertexAccess; }
	struct WriteLockClass
	{
		explicit WriteLockClass(DynamicVBAccessClass *) {}
		Vertex *Get_Formatted_Vertex_Array()
		{
			static Vertex vertices[DEFAULT_MAX_BATCH_SHORELINE_TILES * 4];
			return probe.hit(VertexLock) ? nullptr : vertices;
		}
		bool Commit() { return !probe.hit(VertexUpload); }
	};
};

namespace rts::render
{
using ::rts::render::CanRetainNativeShoreline;
using ::rts::render::WriteNativeShorelineIndices;
using ::rts::render::WriteNativeShorelineTile;
struct GpuHandle {};
constexpr int RENDER_RESULT_FAILED = 1, nativeError = 2;
void RecordGameRenderFailure(int result)
{
	if (!probe.failure)
		probe.failure = result;
}
int GetGameBackBufferFormat() { return WW3D_FORMAT_A8R8G8B8; }
void SetGameShader(ShaderClass) {}
void SetGameMaterial(VertexMaterialClass *) {}
void SetGameTexture(int, int) {}
void SetGameTransform(int, Matrix3D) {}
void SetGameTextureStageState(int, int, int) {}
void SetGameRenderState(int, int mask) { probe.mask = mask; }
bool Bind(Fault failure, Fault replacement)
{
	if (probe.hit(replacement))
		++probe.revision;
	if (!probe.hit(failure))
		return true;
	RecordGameRenderFailure(nativeError);
	return false;
}
}

struct DynamicIBAccessClass
{
	DynamicIBAccessClass(int, int) { ++probe.indexAccess; }
	struct WriteLockClass
	{
		explicit WriteLockClass(DynamicIBAccessClass *) {}
		UnsignedShort *Get_Index_Array()
		{
			static UnsignedShort indices[DEFAULT_MAX_BATCH_SHORELINE_TILES * 6];
			return probe.hit(IndexLock) ? nullptr : indices;
		}
		bool Commit()
		{
			if (probe.hit(PriorError))
				rts::render::RecordGameRenderFailure(rts::render::nativeError);
			return !probe.hit(IndexUpload) && !probe.hit(PriorError);
		}
	};
};

struct Resident
{
	int Get_Vertex_Count() const { return tiles * 4; }
	bool Acquire_Native_Vertex_Buffer(size_t, int, int, int, rts::render::GpuHandle *)
	{
		return probe.fault != RevokeOptional;
	}
};

namespace rts::render
{
bool SetGameIndexBuffer(DynamicIBAccessClass &, int)
{
	++probe.indexBinds;
	return Bind(IndexBind, ReplaceAtIndex);
}
bool SetGameVertexBuffer(DynamicVBAccessClass &)
{
	++probe.vertexBinds;
	return Bind(VertexBind, ReplaceAtVertex);
}
bool SetGameVertexBufferChecked(Resident *)
{
	++probe.vertexBinds;
	return Bind(VertexBind, ReplaceAtVertex);
}
void DrawGameTriangles(int, int, int, int) { ++probe.draws; }
}

struct Map
{
	int edge;
	int getDrawOrgX() const { return 0; }
	int getDrawOrgY() const { return 0; }
	int getDrawWidth() const { return edge; }
	int getDrawHeight() const { return edge; }
	int getXExtent() const { return tiles + 2; }
	int getYExtent() const { return tiles + 2; }
	bool getQuickFlipState(int, int) const { return false; }
};
struct shoreLineTileSortInfo
{
	int numTiles = tiles, minTileCoordinate = 1, maxTileCoordinate = tiles, tileStartIndex = 0;
};
struct BaseHeightMapRenderObjClass
{
	int m_numVisibleShoreLineTiles = 0, m_numShoreLineTiles = tiles, m_destAlphaTexture = 0;
	int m_shoreLineTileSortMinCoordinate = 0, m_shoreLineTileSortMaxCoordinate = 0;
	bool m_shoreLineSortInfosXMajor = false;
	shoreLineTileSortInfo m_shoreLineSortInfos[1];
	shoreLineTileInfo m_shoreLineTilePositions[tiles] = {};
	Map map = {tiles + 2}, *m_map = &map, *m_shoreVertexMap = &map;
	Resident resident, *m_shoreVertices = nullptr;
	unsigned &m_shoreVertexRevision = probe.revision;
	void releaseShoreVertices() { ++m_shoreVertexRevision; m_shoreVertices = nullptr; }
	void renderShoreLinesSorted(CameraClass *);
};

#ifndef FALSE
constexpr bool FALSE = false;
#endif
#include "SortedShorelineConsumer.inc"

bool Check(bool xMajor, bool retained, bool visible, Fault fault, int batch)
{
	probe = {};
	probe.fault = fault;
	probe.batch = batch;
	BaseHeightMapRenderObjClass terrain;
	terrain.m_shoreLineSortInfosXMajor = xMajor;
	terrain.m_shoreVertices = retained ? &terrain.resident : nullptr;
	if (!visible)
		terrain.map.edge = 2; // major coordinate zero intersects, minor starts at one
	for (int i = 0; i < tiles; ++i)
		terrain.m_shoreLineTilePositions[i].m_xy = (i + 1) << (xMajor ? 16 : 0);
	terrain.renderShoreLinesSorted(nullptr);

	const bool failed = visible && fault != None && fault != RevokeOptional;
	const int draws = !visible ? 0 : (failed ? batch : 2);
	const int attempts = draws + (failed ? 1 : 0);
	const bool native = fault == PriorError || fault == IndexBind || fault == VertexBind;
	const int reason = !failed ? 0 :
		(native ? rts::render::nativeError : rts::render::RENDER_RESULT_FAILED);
	const int counted = !visible ? 0 : (failed ? batch * DEFAULT_MAX_BATCH_SHORELINE_TILES : tiles);
	const int vertexBinds = draws + (failed && (fault == VertexBind || fault == ReplaceAtVertex));
	const int indexBinds = vertexBinds + (failed && (fault == IndexBind || fault == ReplaceAtIndex));
	if (probe.failure != reason || probe.draws != draws || terrain.m_numVisibleShoreLineTiles != counted ||
		probe.indexBinds != indexBinds || probe.vertexBinds != vertexBinds ||
		probe.vertexAccess != (retained && fault != RevokeOptional ? 0 : attempts) ||
		probe.indexAccess != attempts || probe.mask != 7 || probe.invalidations != 1)
	{
		fprintf(stderr, "Shoreline admission mismatch x=%d retained=%d visible=%d fault=%d batch=%d\n",
			xMajor, retained, visible, static_cast<int>(fault), batch);
		return false;
	}
	return true;
}

bool CheckAdmissions()
{
	bool ok = true;
	for (bool x : {false, true})
		for (bool retained : {false, true})
		{
			if (!Check(x, retained, true, None, 0) || !Check(x, retained, false, IndexUpload, 0) ||
				(retained && !Check(x, true, true, RevokeOptional, 0)))
				ok = false;
			for (int batch = 0; batch < 2; ++batch)
				for (Fault fault : {VertexLock, IndexLock, VertexUpload, IndexUpload, PriorError,
					IndexBind, VertexBind, ReplaceAtIndex, ReplaceAtVertex})
					if (!(retained && (fault == VertexLock || fault == VertexUpload)) &&
						!Check(x, retained, true, fault, batch))
						ok = false;
		}
	return ok;
}
}

int main()
{
	if (!shoreline::CheckAdmissions())
		return 1;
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
