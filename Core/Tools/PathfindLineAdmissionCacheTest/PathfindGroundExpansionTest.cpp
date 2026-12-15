#include <cstdlib>
#include <intrin.h>
#include <math.h>
#include <stdio.h>
#include <stddef.h>

// Keep the instrumented cache and the engine doubles private to this test.
namespace {
static int attempts, failOn;
static void *testCalloc(size_t count, size_t size)
{
	return ++attempts == failOn ? NULL : std::calloc(count, size);
}
#include "GroundTestCache.h"
typedef PathfindLineAdmissionCache Cache;

#undef RETAIL_COMPATIBLE_PATHFINDING
#define RETAIL_COMPATIBLE_PATHFINDING 1
#undef MEMORYPOOL_OVERRIDE_MALLOC
#undef PATHFIND_GROUND_SUMMARY
#define CHECK(expr) do { if (!(expr)) { \
	fprintf(stderr, "Ground expansion (RTS_GENERALS=%d) line %d: %s\n", RTS_GENERALS, __LINE__, #expr); return false; } } while (0)

typedef bool Bool;
typedef int Int;
typedef unsigned UnsignedInt;
typedef int ObjectID;
typedef int PathfindLayerEnum;
enum { INVALID_ID, SELF, IGNORED, ALLY, ENEMY, SECOND_ALLY, BUSY_ALLY, ALLIES, ENEMIES, TEST_CRUSH_OR_SQUISH,
	KINDOF_DOZER, KINDOF_VEHICLE, NO_ATTACK, LAYER_GROUND = 0, LAYER_LAST = 1, FALSE = 0,
	PATHFIND_CELL_SIZE_F = 10, COST_ORTHOGONAL = 10, COST_DIAGONAL = 14 };
struct ICoord2D { int x, y; };
struct Coord3D { double x, y, z; };
struct Object {
	int id;
	int getID() const { return id; }
	const Object *getAIUpdateInterface() const { return this; }
	int getIgnoredObstacleID() const { return IGNORED; }
	bool isKindOf(int) const { return false; }
	bool canPathThroughUnits() const { return false; }
	int getCrusherLevel() const { return 0; }
	bool canCrushOrSquish(Object *, int) const { return false; }
	bool isIdle() const { return id != BUSY_ALLY; }
	int getRelationship(Object *unit) const { return unit->id == ENEMY ? ENEMIES : ALLIES; }
};
struct World {
	Object *findObjectByID(int id) {
		static Object unit;
		unit.id = id;
		return &unit;
	}
	double getGroundHeight(double, double) const { return 0; }
	bool isDownhillOnly() const { return false; }
	int getValidSurfaces() const { return 0; }
	enum { ZONE_BLOCK_SIZE = 10 };
	bool unmarked;
	bool isPassable(int x, int y) const { return !unmarked || x >= 10 || y >= 10; }
	bool clipIsPassable(int x, int y) const { return isPassable(x, y); }
};
typedef World LocomotorSet;
static World world, *TheGameLogic = &world, *TheTerrainLogic = &world;

// Observe the exact sequence supplied to the sorter, including equal costs.
struct Trace {
	int count, id[32];
	void add(int event) {
		if (count >= 32) std::abort();
		id[count++] = event;
	}
};
struct PathfindCell {
#include "CellFlags.inc"
	enum { CELL_CLIFF = 1, CELL_OBSTACLE, CELL_IMPASSABLE };
	int x, y, layer, owner, parent, type;
	unsigned short cost, total;
	CellFlags flags;
	bool allocated, open, closed, invalid, blocked, fail;
	int getXIndex() const { return x; }
	int getYIndex() const { return y; }
	int getLayer() const { return layer; }
	int getType() const { return type; }
	int getObstacleID() const { return 0; }
	int getPosUnit() const { return owner; }
	CellFlags getFlags() const { return flags; }
	bool hasInfo() const { return allocated || open || closed; }
	bool getOpen() const { return open; }
	bool getClosed() const { return closed; }
	bool getPinched() const { return false; }
	bool allocateInfo(ICoord2D) { return hasInfo() || (allocated = !fail); }
	int costSoFar(PathfindCell *p) const { return p->cost + (p->x != x && p->y != y ? 14 : 10); }
	int getCostSoFar() const { return cost; }
	int costToGoal(PathfindCell *) const { return 0; }
	void setCostSoFar(int c) { cost = static_cast<unsigned short>(c); }
	void setTotalCost(int c) { total = static_cast<unsigned short>(c); }
	void setBlockedByAlly(bool b) { blocked = b; }
	int id() const { return layer * 10000 + x * 100 + y + 1; }
	void setParentCell(PathfindCell *p) { parent = p->id(); }
	void removeFromClosedList(Trace &list) { list.add(-id()); closed = false; }
	void removeFromOpenList(Trace &list) { list.add(-id()); open = false; }
	void putOnSortedOpenList(Trace &list) { list.add(id()); open = true; }
};
struct PathfindLayer {
	int m_xOrigin, m_yOrigin, m_width, m_height;
	PathfindCell (*m_layerCells)[2];
	PathfindCell *getCell(int x, int y) {
#define DEBUG_ASSERTCRASH(condition, message) do { if (!(condition)) std::abort(); } while (0)
#include "Layer.inc"
#undef DEBUG_ASSERTCRASH
	}
};
struct TCheckMovementInfo {
	ICoord2D cell;
	int layer, radius, acceptableSurfaces, allyFixedCount;
	bool centerInCell, considerTransient, allyMoving, allyGoal, enemyFixed;
};

enum { NX = 12, NY = 14, X = 5, Y = 6 };
struct Pathfinder {
	PathfindCell grid[NX][NY], *m_map[NX], *parentCell, *goalCell;
	PathfindLayer m_layers[LAYER_LAST + 1];
	PathfindCell elevated[2];
	struct { ICoord2D lo, hi; } m_extent, m_logicalExtent;
	World locomotorSet, m_zoneManager;
	Trace m_openList, m_closedList;
	ICoord2D startCellNdx;
	int radius, attackDistance, reads;
	bool centerInCell, isHuman, m_isTunneling, skipDirectLine;
	bool s_useFixedPathfinding, s_forceCleanCells, legacy;
	const Object *obj;

	void bind(int x, int y, int dx, int dy) {
		static const Object actor = { SELF };
		obj = &actor;
		attackDistance = NO_ATTACK;
		m_layers[LAYER_LAST].m_layerCells = &elevated;
		parentCell = elevated[0].layer ? &elevated[0] : &grid[x][y];
		goalCell = skipDirectLine ? NULL : &grid[x + dx][y + dy];
		m_extent.hi.x = NX - 1; m_extent.hi.y = NY - 1;
		reads = m_openList.count = m_closedList.count = 0;
		for (int i = 0; i < NX; ++i) {
			m_map[i] = grid[i];
			for (int j = 0; j < NY; ++j) {
				grid[i][j].x = i;
				grid[i][j].y = j;
			}
		}
	}
	bool ShouldUseCurrentNativeFixedPathfinding() const { return !legacy; }
	bool checkCellOutsideExtents(ICoord2D &cell) {
#include "Clip.inc"
	}
	bool validMovementPosition(bool, int, PathfindCell *cell, PathfindCell *) const {
		return !cell->invalid;
	}
	PathfindCell *getCell(int layer, int x, int y) {
		++reads;
#include "Lookup.inc"
	}
	Bool checkForMovement(const Object *, TCheckMovementInfo &);
	typedef Int (*CellAlongLineProc)(Pathfinder *, PathfindCell *, PathfindCell *, int, int, void *);
	static Int examineCellsCallback(Pathfinder *, PathfindCell *, PathfindCell *, int, int, void *);
	Int iterateCellsAlongLine(const ICoord2D &, const ICoord2D &, int, CellAlongLineProc, void *);
	int plain(Cache *lineAdmissions);
	int fast(Cache *lineAdmissions);
	bool activation(int failedAllocation);
};
#include "PathfindLineWalk.inc"
#include "Movement.inc"
#include "RayCallback.inc"
Int Pathfinder::iterateCellsAlongLine(const ICoord2D &a, const ICoord2D &b, int layer, CellAlongLineProc proc, void *data)
{
	return walkPathfindLine(this, a, b, layer, proc, data);
}
int Pathfinder::plain(Cache *lineAdmissions)
{
#include "Neighbors.inc"
}
#define PATHFIND_GROUND_SUMMARY
int Pathfinder::fast(Cache *lineAdmissions)
{
#include "Neighbors.inc"
}

static bool sameTrace(const Trace &a, const Trace &b)
{
	CHECK(a.count == b.count);
	for (int i = 0; i < a.count; ++i)
		CHECK(a.id[i] == b.id[i]);
	return true;
}

static bool sameCell(const PathfindCell &a, const PathfindCell &b)
{
	CHECK(a.hasInfo() == b.hasInfo());
	CHECK(a.open == b.open && a.closed == b.closed && a.parent == b.parent);
	CHECK(a.cost == b.cost && a.total == b.total && a.blocked == b.blocked);
	return true;
}

static bool compare(Pathfinder &f, Cache *cache, bool eligible, int x = X, int y = Y, int dx = 0, int dy = 0)
{
	Pathfinder ref = f;
	ref.bind(x, y, dx, dy);
	f.bind(x, y, dx, dy);
	ref.parentCell->closed = f.parentCell->closed = true;
	if (f.goalCell)
		ref.goalCell->allocated = f.goalCell->allocated = true;
	Cache plain;
	unsigned char before[NX * NY] = {};
	bool listed[NX][NY] = {};
	if (cache) {
		plain.activate(NX - 1, NY - 1);
		CHECK(plain.isActive());
		for (int i = 0; i < NX; ++i)
		for (int j = 0; j < NY; ++j) {
			plain.get(i, j) = cache->get(i, j);
			listed[i][j] = f.grid[i][j].open || f.grid[i][j].closed;
			if (cache->ground())
				before[i * NY + j] = cache->ground()[i * NY + j];
		}
	}
	CHECK(ref.plain(cache ? &plain : NULL) == f.fast(cache));
	CHECK(ref.m_isTunneling == f.m_isTunneling);
	CHECK(sameTrace(ref.m_openList, f.m_openList) && sameTrace(ref.m_closedList, f.m_closedList));
	if (!eligible)
		CHECK(f.reads == ref.reads);
	for (int i = 0; i < 2; ++i)
		CHECK(sameCell(ref.elevated[i], f.elevated[i]));
	bool occupied = false;
	for (int i = 0; i < NX; ++i)
	for (int j = 0; j < NY; ++j) {
		const PathfindCell &a = ref.grid[i][j], &b = f.grid[i][j];
		CHECK(sameCell(a, b));
		occupied |= a.flags != PathfindCell::NO_UNITS;
		if (!cache) continue;
		CHECK(plain.get(i, j) == cache->get(i, j));
		if (cache->ground()) {
			unsigned expected = before[i * NY + j];
			// Only successful neighbor insertions publish Listed. In these
			// fixtures a successful ray caches a cost of at least two.
			if (eligible && a.open && !listed[i][j] && plain.get(i, j) < 2)
				expected |= Cache::Listed;
			CHECK(cache->ground()[i * NY + j] == expected);
		}
	}
	if (eligible && !occupied)
		CHECK(f.reads < ref.reads);
	return true;
}

static bool prepare(Pathfinder &f, Cache &cache)
{
	f.bind(X, Y, 0, 0);
	f.m_logicalExtent = f.m_extent;
	cache.activate(NX - 1, NY - 1);
	cache.prepareGround(f.m_map, f.m_zoneManager, LAYER_GROUND, f.radius, f.centerInCell);
	return cache.ground() && cache.stride() == NY;
}

static const ICoord2D steps[] = {
	{1,0}, {0,1}, {-1,0}, {0,-1}, {1,1}, {-1,1}, {-1,-1}, {1,-1}
};

static bool directions()
{
	// All 3^8 combinations of absent, listed before activation and
	// listed since activation. Vary rejected sides and the zone penalty.
	for (int mask = 0; mask < 6561; ++mask) {
		Pathfinder f = {};
		f.s_useFixedPathfinding = f.skipDirectLine = true;
		f.radius = 1;
		f.m_zoneManager.unmarked = mask % 2 != 0;
		Cache cache;
		CHECK(prepare(f, cache));
		int states = mask;
		for (int d = 0; d < 8; ++d, states /= 3) {
			const int x = X + steps[d].x, y = Y + steps[d].y;
			PathfindCell &c = f.grid[x][y];
			c.open = states % 3 && (d & 1);
			c.closed = states % 3 && !c.open;
			c.invalid = mask && mask % 11 == d;
			if (states % 3 == 2)
				cache.ground()[x * NY + y] |= Cache::Listed;
		}
		CHECK(compare(f, &cache, true));
		CHECK(f.reads == 0);
		if (!mask) {
			CHECK(f.m_openList.count == 8);
			for (int d = 0; d < 8; ++d) {
				const PathfindCell &c = f.grid[X + steps[d].x][Y + steps[d].y];
				CHECK(f.m_openList.id[d] == c.id() && c.total == (d < 4 ? 10 : 14));
			}
		}
	}
	return true;
}

static bool footprints()
{
	const PathfindCell::CellFlags flags[] = { PathfindCell::UNIT_GOAL, PathfindCell::UNIT_PRESENT_MOVING,
		PathfindCell::UNIT_PRESENT_FIXED, PathfindCell::UNIT_GOAL_OTHER_MOVING };
	for (int width = 2; width <= 5; ++width) {
		for (int x = 0; x < NX; ++x)
		for (int y = 0; y < NY; ++y) {
			Pathfinder f = {};
			f.s_useFixedPathfinding = f.skipDirectLine = true;
			f.radius = width / 2;
			f.centerInCell = width % 2 != 0;
			Cache cache;
			CHECK(prepare(f, cache));
			const int margin = f.radius + 1;
			CHECK(compare(f, &cache, x >= margin && x + margin < NX && y >= margin && y + margin < NY, x, y));
		}
		for (int k = 0; k < 4; ++k)
		for (int owner = SELF; owner <= ENEMY; ++owner) {
			Pathfinder f = {};
			f.s_useFixedPathfinding = f.skipDirectLine = true;
			f.radius = width / 2;
			f.centerInCell = width % 2 != 0;
			f.grid[X + 1][Y].flags = flags[k];
			f.grid[X + 1][Y].owner = owner;
			Cache cache;
			CHECK(prepare(f, cache));
			CHECK(compare(f, &cache, true) && f.reads > 0);
		}
	}
	return true;
}

static bool alliedBlockers()
{
	for (int busy = 0; busy < 2; ++busy) {
		Pathfinder f = {};
		f.s_useFixedPathfinding = f.skipDirectLine = true;
		f.radius = 1;
		PathfindCell &a = f.grid[X + 1][Y], &b = f.grid[X + 1][Y - 1];
		a.flags = b.flags = PathfindCell::UNIT_PRESENT_FIXED;
		a.owner = ALLY;
		b.owner = busy ? BUSY_ALLY : SECOND_ALLY;
		Cache cache;
		CHECK(prepare(f, cache) && compare(f, &cache, true));
		// Generals rejects busy allies and charges each distinct idle ally.
		// Base 10 plus 3 * 14 once in Zero Hour and twice in Generals.
		if (RTS_GENERALS && busy)
			CHECK(!a.open && !a.hasInfo());
		else
			CHECK(a.open && a.blocked && a.cost == (RTS_GENERALS ? 94 : 52));
	}
	return true;
}

static bool logicalEdges()
{
	for (int human = 0; human < 2; ++human)
	for (int d = 0; d < 4; ++d) {
		Pathfinder f = {};
		f.isHuman = human != 0;
		f.s_useFixedPathfinding = true;
		f.radius = 1;
		Cache cache;
		CHECK(prepare(f, cache));
		const int dx = steps[d].x, dy = steps[d].y;
		if (dx > 0) f.m_logicalExtent.hi.x = X;
		if (dy > 0) f.m_logicalExtent.hi.y = Y;
		if (dx < 0) f.m_logicalExtent.lo.x = X;
		if (dy < 0) f.m_logicalExtent.lo.y = Y;
		// Ray and neighbor expansion both try to cross the same logical edge.
		CHECK(compare(f, &cache, true, X, Y, dx, dy));
		CHECK(f.m_openList.count == (human ? 5 : 8));
		CHECK(f.goalCell->open == !human);
		CHECK(cache.get(X + dx, Y + dy) == (human ? 0 : 5));
	}
	return true;
}

static bool layerFallback()
{
	// A bridge ray can return to ground beyond the bridge or at an impassable tile.
	for (int mode = 0; mode < 3; ++mode) {
		Pathfinder f = {};
		f.s_useFixedPathfinding = true;
		f.radius = 1;
		PathfindLayer &bridge = f.m_layers[LAYER_LAST];
		bridge.m_width = 1;
		bridge.m_height = mode == 1 ? 1 : 2;
		bridge.m_xOrigin = X;
		bridge.m_yOrigin = Y;
		PathfindCell &start = f.elevated[0], &next = f.elevated[1], &ground = f.grid[X][Y + 1];
		start.layer = next.layer = LAYER_LAST;
		start.x = next.x = X;
		start.y = Y;
		next.y = Y + 1;
		if (mode == 2) next.type = PathfindCell::CELL_IMPASSABLE;
		start.cost = 7;
		ground.open = true;
		Cache cache;
		cache.activate(NX - 1, NY - 1);
		CHECK(cache.isActive());
		cache.get(X, Y + 1) = ground.cost = 99;
		CHECK(prepare(f, cache));
		cache.ground()[X * NY + Y + 1] |= Cache::Listed;
		CHECK(compare(f, &cache, false, X, Y, 0, 1));
		const PathfindCell &hit = mode ? ground : next;
		CHECK(hit.open && hit.cost == 12 && hit.parent == start.id());
		CHECK(ground.cost == (mode ? 12 : 99) && next.open == (mode == 0));
		CHECK(cache.get(X, Y + 1) == 1);
	}
	return true;
}

static bool reopenAfterExpansion()
{
	// Keep one summary through insertion, closing, a cheaper bridge ray and
	// the next adjacent expansion. A listed cell may change cost and list.
	Pathfinder f = {};
	f.skipDirectLine = f.s_useFixedPathfinding = true;
	f.radius = 1;
	f.grid[X][Y].cost = 80;
	Cache cache;
	CHECK(prepare(f, cache));
	CHECK(compare(f, &cache, true));
	PathfindCell &cell = f.grid[X][Y + 1];
	CHECK(cell.open && cell.cost == 90);
	CHECK(cache.ground()[X * NY + Y + 1] & Cache::Listed);
	cell.removeFromOpenList(f.m_openList);
	cell.closed = true;
	cache.get(X, Y + 1) = cell.cost;

	// The one-cell bridge ends before the goal so the next step hits ground.
	f.skipDirectLine = false;
	PathfindLayer &bridge = f.m_layers[LAYER_LAST];
	bridge.m_width = bridge.m_height = 1;
	bridge.m_xOrigin = X;
	bridge.m_yOrigin = Y;
	PathfindCell &start = f.elevated[0];
	start.layer = LAYER_LAST;
	start.x = X;
	start.y = Y;
	start.cost = 7;
	CHECK(compare(f, &cache, false, X, Y, 0, 1));
	CHECK(cell.open && !cell.closed && cell.cost == 12 && cell.parent == start.id());
	CHECK(f.m_closedList.count == 1 && f.m_closedList.id[0] == -cell.id());
	CHECK(cache.get(X, Y + 1) == 1);
	CHECK(cache.ground()[X * NY + Y + 1] & Cache::Listed);

	f.skipDirectLine = true;
	const int bridgeId = start.id();
	start.layer = LAYER_GROUND;
	f.grid[X + 1][Y].removeFromOpenList(f.m_openList);
	CHECK(compare(f, &cache, true, X + 1, Y));
	CHECK(cell.open && cell.cost == 12 && cell.parent == bridgeId);
	return true;
}

static bool rays()
{
	// Cold marked/unmarked, admission before activation, non-ground
	// first step and failed first allocation. Includes the y+1 tail.
	for (int mode = 0; mode < 7; ++mode)
	for (int dx = -2; dx <= 2; ++dx)
	for (int dy = -2; dy <= 2; ++dy) {
		Pathfinder f = {};
		f.s_useFixedPathfinding = true;
		f.radius = 1;
		f.m_zoneManager.unmarked = mode >= 1 && mode <= 3;
		Cache cache;
		cache.activate(NX - 1, NY - 1);
		CHECK(cache.isActive());
		PathfindCell &first = f.grid[X][Y + 1];
		if (mode == 2) cache.get(X, Y + 1) = 1;
		if (mode == 3) first.layer = 1;
		if (mode == 4) first.fail = true;
		if (mode >= 5) {
			// Reopen an expensive listed cell. Its positive summary bit
			// must survive the unlink and immediate reinsertion.
			first.open = mode == 5;
			first.closed = !first.open;
			cache.get(X, Y + 1) = first.cost = 99;
		}
		CHECK(prepare(f, cache));
		if (mode >= 5)
			cache.ground()[X * NY + Y + 1] |= Cache::Listed;
		CHECK(compare(f, &cache, true, X, Y, dx, dy));
		if (mode == 1)
			CHECK(f.reads == 1 && first.cost == 1010);
		if (!dx && !dy) {
			if (mode == 4) CHECK(!first.open && cache.get(X, Y + 1) == 1);
			else if (mode != 1) CHECK(first.cost == 5 && first.open);
		}
	}
	return true;
}

bool Pathfinder::activation(int failedAllocation)
{
	bind(X, Y, 0, 0);
	attempts = 0;
	failOn = failedAllocation;
#include "CacheSetup.inc"
	const bool enabled = s_useFixedPathfinding && !s_forceCleanCells && radius > 0;
	const bool summary = enabled && !legacy && !m_extent.lo.x && !m_extent.lo.y && radius <= 2;
	CHECK((remainingBeforeCaching > 0) == enabled && remainingBeforeSummary > 0);
	const int first = remainingBeforeCaching;
	const int second = first + remainingBeforeSummary - 1;
	for (int step = 1; step <= second + 2; ++step) {
		// Both gates count only ground expansions outside tunnels.
		for (int phase = 0; phase < 3; ++phase) {
			m_isTunneling = phase == 0;
			parentCell->layer = phase == 1 ? 1 : LAYER_GROUND;
#include "CacheStep.inc"
			const int done = step - (phase < 2 ? 1 : 0);
			const bool active = enabled && done >= first && failOn != 1;
			CHECK(lineAdmissions.isActive() == active);
			CHECK((lineAdmissions.ground() != NULL) == (summary && done >= second && !failOn));
		}
	}
	CHECK(attempts == (!enabled ? 0 : summary && failOn != 1 ? 2 : 1));
	failOn = 0;
	return compare(*this, lineAdmissions.isActive() ? &lineAdmissions : NULL, summary && !failedAllocation);
}

static bool fallback()
{
	for (int mode = 0; mode < 9; ++mode) {
		Pathfinder f = {};
		f.skipDirectLine = true;
		f.s_useFixedPathfinding = mode != 1;
		f.s_forceCleanCells = mode == 2;
		f.legacy = mode == 3;
		f.radius = mode == 4 ? 0 : mode == 5 ? 3 : 1;
		f.m_extent.lo.x = mode == 6;
		f.m_extent.lo.y = mode == 7;
		CHECK(f.activation(mode == 8 ? 2 : 0));
	}
	Pathfinder failed = {};
	failed.skipDirectLine = failed.s_useFixedPathfinding = true;
	failed.radius = 1;
	CHECK(failed.activation(1));

	// Even a prepared summary must remain idle if expansion changes mode.
	for (int mode = 0; mode < 4; ++mode) {
		Pathfinder f = {};
		f.skipDirectLine = true;
		f.s_useFixedPathfinding = mode != 0;
		f.s_forceCleanCells = mode == 1;
		f.m_isTunneling = mode == 2;
		f.grid[X][Y].layer = mode == 3;
		f.radius = 1;
		Cache cache;
		CHECK(prepare(f, cache));
		CHECK(compare(f, &cache, false));
	}
	for (int d = 0; d < 8; ++d) {
		Pathfinder f = {};
		f.skipDirectLine = f.s_useFixedPathfinding = true;
		f.radius = 1;
		Cache cache;
		CHECK(prepare(f, cache));
		PathfindCell &cell = f.grid[X + steps[d].x][Y + steps[d].y];
		cell.fail = true;
		CHECK(compare(f, &cache, true) && f.m_openList.count == d && !cell.open);
		cell.fail = false;
		CHECK(compare(f, &cache, true));
		// Both sides of a failed diagonal were already listed on retry.
		CHECK(cell.open == (d < 4));
	}
	return true;
}
} // namespace

#if RTS_GENERALS
bool testGeneralsExpansion()
#else
bool testZeroHourExpansion()
#endif
{
	return directions() && footprints() && alliedBlockers() && logicalEdges() &&
		rays() && layerFallback() && reopenAfterExpansion() && fallback();
}
