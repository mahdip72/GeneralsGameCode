/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>

#ifdef RTS_DEBUG
#undef RTS_DEBUG
#endif
#define CHECK(expr) do { if (!(expr)) { \
	std::fprintf(stderr, "zone test %s:%d failed: %s\n", __FILE__, __LINE__, #expr); \
	std::exit(1); } } while (false)
#define DEBUG_ASSERTCRASH(expr, message) CHECK(expr)
#define DEBUG_CRASH(message) CHECK(false)

using Int = int;
using UnsignedInt = unsigned;
using Bool = bool;
using zoneStorageType = unsigned short;
using Table = std::vector<zoneStorageType>;
constexpr bool TRUE = true, FALSE = false;
enum { LAYER_GROUND = 0, LAYER_LAST = 4 };
struct ICoord2D { Int x, y; };
struct IRegion2D { ICoord2D lo, hi; };

struct PathfindCell
{
	#include "ZoneCellTypes.inc"
	CellType type = CELL_CLEAR;
	Bool fence = false;
	Int layer = 0;
	zoneStorageType zone = 0;
	CellType getType() const { return type; }
	Bool isObstacleFence() const { return fence; }
	Int getConnectLayer() const { return layer; }
	zoneStorageType getZone() const { return zone; }
	void setZone(zoneStorageType value) { zone = value; }
};

struct PathfindLayer
{
	Int m_width = 3, m_height = 2;
	PathfindCell m_layerCells[3][2];
	zoneStorageType m_zone = 0;
	ICoord2D from{}, to{};
	Bool used = false, destroyed = false;
	void setZone(zoneStorageType value) { m_zone = value; }
	zoneStorageType getZone() const { return m_zone; }
	Bool isUnused() const { return !used; }
	Bool isDestroyed() const { return destroyed; }
	void getStartCellIndex(ICoord2D *p) { *p = from; }
	void getEndCellIndex(ICoord2D *p) { *p = to; }
	void applyZone()
	{
		#include "ZoneLayer.inc"
	}
};

#define TEST_ZONE_INDEX 0
namespace scalar {
#include "ZoneHelpers.inc"
}
#undef TEST_ZONE_INDEX
#define TEST_ZONE_INDEX 1
namespace indexed {
#include "ZoneHelpers.inc"
}
#undef TEST_ZONE_INDEX

// Use the production intra-block scan for both runs. The fixture owns only
// storage, the bridge endpoint inputs and the terrain flags.
struct ZoneBlock
{
	ICoord2D m_cellOrigin{};
	Int m_firstZone = 0, m_numZones = 0, m_zonesAllocated = 0;
	Bool bridge = false;
	std::array<Table, 4> tables;
	zoneStorageType *m_groundCliffZones, *m_groundWaterZones, *m_groundRubbleZones, *m_crusherZones;
	void setInteractsWithBridge(Bool value) { bridge = value; }
	void allocateZones()
	{
		m_zonesAllocated = m_numZones + 1;
		for (auto &t : tables) t.resize(m_zonesAllocated);
		m_groundCliffZones = tables[0].data();
		m_groundWaterZones = tables[1].data();
		m_groundRubbleZones = tables[2].data();
		m_crusherZones = tables[3].data();
	}
	void blockCalculateZones(PathfindCell **map, PathfindLayer layers[], const IRegion2D &bounds)
	{
		using namespace scalar;
		#include "ZoneBlockScan.inc"
	}
};

struct Terrain
{
	enum { ZONE_BLOCK_SIZE = 10 };
	ICoord2D m_zoneBlockExtent;
	std::vector<std::vector<ZoneBlock>> m_zoneBlocks;
	std::array<Table, 6> tables;
	zoneStorageType *m_groundCliffZones, *m_groundWaterZones, *m_groundRubbleZones;
	zoneStorageType *m_terrainZones, *m_crusherZones, *m_hierarchicalZones;
	zoneStorageType m_maxZone = 0, m_zonesAllocated = 0;
	UnsignedInt m_nextFrameToCalculateZones = 0;

	Terrain(Int width, Int height)
		: m_zoneBlockExtent{(width + 9) / 10, (height + 9) / 10},
		  m_zoneBlocks(m_zoneBlockExtent.x)
	{
		for (auto &column : m_zoneBlocks) column.resize(m_zoneBlockExtent.y);
	}
	void allocateZones()
	{
		m_zonesAllocated = 256;
		while (m_zonesAllocated <= m_maxZone) m_zonesAllocated *= 2;
		for (auto &t : tables) t.resize(m_zonesAllocated);
		m_groundCliffZones = tables[0].data();
		m_groundWaterZones = tables[1].data();
		m_groundRubbleZones = tables[2].data();
		m_terrainZones = tables[3].data();
		m_crusherZones = tables[4].data();
		m_hierarchicalZones = tables[5].data();
	}
	void setBridge(Int cellX, Int cellY, Bool bridge)
	{
		#include "ZoneBridge.inc"
	}
	void reference(PathfindCell **map, PathfindLayer layers[], const IRegion2D &globalBounds)
	{
		using namespace scalar;
		#define TEST_ZONE_INDEX 0
		#include "ZoneRebuild.inc"
		#undef TEST_ZONE_INDEX
	}
	void candidate(PathfindCell **map, PathfindLayer layers[], const IRegion2D &globalBounds)
	{
		using namespace indexed;
		#define TEST_ZONE_INDEX 1
		#include "ZoneRebuild.inc"
		#undef TEST_ZONE_INDEX
	}
};

static void compareMap(Int width, Int height, Int layout, std::mt19937 &random)
{
	Terrain ref(width, height), test(width, height);
	std::vector<PathfindCell> input(width * height);
	std::vector<PathfindCell *> map(width);
	for (int x=0; x<width; ++x) map[x] = input.data() + x * height;
	for (int x=0; x<width; ++x) for (int y=0; y<height; ++y) {
		auto &cell = map[x][y];
		if (layout == 1) cell.type = static_cast<PathfindCell::CellType>(random() % 7);
		if (layout == 2 && (x % 13 == 5 || y % 9 == 4))
			cell.type = static_cast<PathfindCell::CellType>(1 + random() % 6);
		if (layout == 3 && x > width/3 && x < 2*width/3) cell.type = PathfindCell::CELL_WATER;
		cell.fence = (random() & 1) != 0;
	}
	std::array<PathfindLayer, LAYER_LAST+1> layers{};
	for (int i=1; i<=3; ++i) {
		auto &layer = layers[i];
		layer.used = true;
		layer.destroyed = i == 3;
		layer.from = {0, i % height};
		layer.to = {width-1, (height-i%height-1)};
		if (!layer.destroyed) {
			for (ICoord2D p : {layer.from, layer.to}) {
				map[p.x][p.y].layer = i;
				map[p.x][p.y].type = PathfindCell::CELL_CLEAR;
			}
		}
	}
	auto copy = input;
	auto copyLayers = layers;
	IRegion2D bounds{{0,0}, {width-1, height-1}};
	ref.reference(map.data(), layers.data(), bounds);
	for (int x=0; x<width; ++x) map[x] = copy.data() + x * height;
	test.candidate(map.data(), copyLayers.data(), bounds);
	CHECK(ref.m_nextFrameToCalculateZones == test.m_nextFrameToCalculateZones);
	CHECK(ref.m_maxZone == test.m_maxZone && ref.tables == test.tables);
	for (size_t i=0; i<input.size(); ++i) CHECK(input[i].zone == copy[i].zone);
	for (size_t x=0; x<ref.m_zoneBlocks.size(); ++x) {
		for (size_t y=0; y<ref.m_zoneBlocks[x].size(); ++y) {
			const auto &l = ref.m_zoneBlocks[x][y], &r = test.m_zoneBlocks[x][y];
			CHECK(l.m_firstZone == r.m_firstZone && l.m_numZones == r.m_numZones);
			CHECK(l.bridge == r.bridge && l.tables == r.tables);
		}
	}
	for (int i=0; i<=LAYER_LAST; ++i) {
		CHECK(layers[i].m_zone == copyLayers[i].m_zone);
		for (int x=0; x<3; ++x) for (int y=0; y<2; ++y)
			CHECK(layers[i].m_layerCells[x][y].zone == copyLayers[i].m_layerCells[x][y].zone);
	}
	if (layout == 3) {
		CHECK(test.m_zoneBlocks[0][0].bridge);
		CHECK(test.m_hierarchicalZones[copyLayers[1].m_zone] == test.m_hierarchicalZones[map[0][1].zone]);
		CHECK(test.m_hierarchicalZones[map[0][1].zone] == test.m_hierarchicalZones[map[width-1][height-2].zone]);
	}
}

// The second flatten pass is deliberately tested with arbitrary chains,
// including cycles. A connectivity-only implementation fails this test.
static void compareChains(Int count, std::mt19937 &random)
{
	Table original(count), hierarchy(count), heads(count + 2, 0xbeef);
	std::vector<Int> links(count + 2, -2);
	for (int i=1; i<count; ++i) {
		original[i] = static_cast<zoneStorageType>(1 + random() % (count - 1));
		hierarchy[i] = static_cast<zoneStorageType>(1 + random() % (count - 1));
	}
	Table ref = original, test = original;
	scalar::flattenZones(ref.data(), hierarchy.data(), count, nullptr, nullptr, 0);
	indexed::flattenZones(test.data(), hierarchy.data(), count, heads.data()+1, links.data()+1, count);
	CHECK(test == ref);
	CHECK(heads.front() == 0xbeef && heads.back() == 0xbeef);
	CHECK(links.front() == -2 && links.back() == -2);
	test = original;
	indexed::flattenZones(test.data(), hierarchy.data(), count, nullptr, nullptr, count - 1);
	CHECK(test == ref);
}

int main()
{
	std::mt19937 random(637808953u);
	compareChains(1, random);
	compareChains(24000, random);
	for (int n=0; n<500; ++n) compareChains(2 + random()%193, random);
	compareMap(1, 1, 0, random);
	compareMap(418, 413, 0, random);
	compareMap(103, 87, 3, random);
	compareMap(197, 182, 2, random);
	for (int n=0; n<100; ++n)
		compareMap(2 + random()%52, 2 + random()%48, 1 + n%2, random);
	std::puts("Pathfind zone arrays, cells, blocks, layers and chain differentials passed");
	return 0;
}
