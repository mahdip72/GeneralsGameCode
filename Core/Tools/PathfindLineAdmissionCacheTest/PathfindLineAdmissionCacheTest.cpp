#include "GameLogic/PathfindLineAdmissionCache.h"

#include <limits.h>
#include <stdio.h>

static bool testCoordinatesAndSearchLifetime()
{
	PathfindLineAdmissionCache firstSearch;
	if (firstSearch.isActive())
		return false;
	firstSearch.activate(2, 4);
	if (!firstSearch.isActive())
		return false;
	for (int x = 0; x <= 2; ++x)
	{
		for (int y = 0; y <= 4; ++y)
		{
			if (firstSearch.get(x, y) != 0)
				return false;
			firstSearch.get(x, y) = 1;
		}
	}

	PathfindLineAdmissionCache nextSearch;
	nextSearch.activate(2, 4);
	if (!nextSearch.isActive())
		return false;
	nextSearch.get(1, 2) = 1;
	return firstSearch.get(2, 4) == 1 && nextSearch.get(2, 4) == 0 &&
		nextSearch.get(1, 2) == 1 && nextSearch.get(2, 1) == 0;
}

static bool testAllocationBounds()
{
	PathfindLineAdmissionCache cache;
	cache.activate(-1, 4);
	if (cache.isActive())
		return false;
	cache.activate(4, -1);
	if (cache.isActive())
		return false;
	cache.activate(INT_MAX, INT_MAX);
	if (cache.isActive())
		return false;
	cache.activate(1024, 1023);
	if (cache.isActive())
		return false;
	cache.activate(1023, 1023);
	if (!cache.isActive() || cache.get(1023, 1023) != 0)
		return false;
	cache.get(1023, 1023) = 1;
	cache.activate(0, 0);
	return cache.get(1023, 1023) == 1;
}


struct TestCell
{
	unsigned short cost;
	bool listed;
	bool ally;
	int parent;
	unsigned int getCostSoFar() const { return cost; }
};

struct TestSearch
{
	TestCell cells[8];
	int changes[32];
	int count;
	int calls;
	int reject;
	int noInfo;
};

static int relax(TestSearch *s, TestCell *from, TestCell *to, int x, int, void *)
{
	if (!from)
		return 0;
	++s->calls;
	if (x == s->reject || (!to->listed && x == s->noInfo))
		return 1;
	to->ally = false;
	const unsigned int proposal = from->getCostSoFar() + 5;
	if (to->listed && to->cost <= proposal)
		return 0;
	to->cost = static_cast<unsigned short>(proposal);
	to->listed = true;
	to->parent = static_cast<int>(from - s->cells);
	s->changes[s->count++] = x;
	return 0;
}

static bool compareRay(TestSearch &plain, TestSearch &fast, PathfindLineAdmissionCache &cache,
	const int *path, int length)
{
	typedef int (*Callback)(TestSearch *, TestCell *, TestCell *, int, int, void *);
	PathfindGroundLineVisit<TestSearch, TestCell, Callback> visit(cache, relax, fast.cells[path[0]].cost, 5);
	for (int i = 0; i < length; ++i) {
		const int x = path[i];
		const int old = relax(&plain, i ? &plain.cells[path[i-1]] : NULL, &plain.cells[x], x, 0, NULL);
		const int now = visit(&fast, i ? &fast.cells[path[i-1]] : NULL, &fast.cells[x], x, 0, NULL);
		if (old != now || plain.count != fast.count)
			return false;
		for (int k = 0; k < plain.count; ++k)
			if (plain.changes[k] != fast.changes[k])
				return false;
		for (int j = 0; j < 8; ++j) {
			const TestCell &a = plain.cells[j], &b = fast.cells[j];
			if (a.cost != b.cost || a.listed != b.listed || a.ally != b.ally || a.parent != b.parent)
				return false;
		}
		if (old)
			break;
	}
	return true;
}

static bool testListedCosts()
{
	PathfindLineAdmissionCache cache;
	cache.activate(7, 0);
	if (!cache.isActive())
		return false;
	TestSearch plain = {};
	plain.cells[0].listed = plain.cells[1].listed = plain.cells[7].listed = true;
	plain.cells[0].cost = 95;
	plain.cells[1].cost = 100;
	plain.cells[1].ally = true;
	plain.cells[7].cost = 55;
	plain.noInfo = 4;
	plain.reject = 5;
	TestSearch fast = plain;
	const int ray[] = {0, 1, 2, 3, 4, 5, 6};
	if (!compareRay(plain, fast, cache, ray, 7) || cache.get(1, 0) != 100 ||
		fast.cells[1].ally || cache.get(4, 0) > 1 || fast.cells[5].listed)
		return false;
	// An admission followed by allocation failure cannot certify a listed cell.
	cache.get(4, 0) = 1;
	plain.noInfo = fast.noInfo = -1;
	if (!compareRay(plain, fast, cache, ray, 7) || fast.calls != plain.calls - 3 ||
		cache.get(5, 0) != 0 || fast.cells[6].listed)
		return false;
	// A bridge fallback lowers cell 1. Failing to demote 100 would suppress
	// the improvement of cell 2 from 105 to 65 on the next ground ray.
	relax(&plain, &plain.cells[7], &plain.cells[1], 1, 0, NULL);
	relax(&fast, &fast.cells[7], &fast.cells[1], 1, 0, NULL);
	cache.invalidateCost(1, 0);
	cache.invalidateCost(6, 0);
	if (cache.get(1, 0) != 1 || cache.get(6, 0) != 0 ||
		!compareRay(plain, fast, cache, ray, 7) || fast.cells[2].cost != 65)
		return false;
	for (unsigned int i = 65530; i <= 65535; ++i) {
		PathfindLineAdmissionCache wrap;
		wrap.activate(7, 0);
		if (!wrap.isActive())
			return false;
		TestSearch a = {};
		a.cells[0].listed = true;
		a.cells[0].cost = static_cast<unsigned short>(i);
		TestSearch b = a;
		if (!compareRay(a, b, wrap, ray, 7) || !compareRay(a, b, wrap, ray, 7))
			return false;
	}
	return true;
}

#if defined(_WIN64)
struct RayGrid
{
	struct Cell
	{
		int id;
		unsigned short cost;
		unsigned int getCostSoFar() const { return cost; }
	};
	Cell storage[6][7];
	Cell *rows[6];
	int trace[16], calls, stopAt;

	Cell *getCell(int layer, int x, int y)
	{
		return layer == 0 && x >= 1 && x <= 5 && y >= 1 && y <= 6 ? &rows[x][y] : NULL;
	}

	void init(PathfindLineAdmissionCache &cache, int mode, int stop)
	{
		calls = 0;
		stopAt = stop;
		for (int x = 0; x < 6; ++x) {
			rows[x] = storage[x];
			for (int y = 0; y < 7; ++y) {
				Cell &c = rows[x][y];
				c.id = 7*x + y;
				c.cost = static_cast<unsigned short>(mode == 2 ? 65530 + c.id % 6 : 100 + c.id % 9);
				cache.get(x, y) = mode && c.id % 3 ? c.cost : c.id % 2;
				if (mode >= 3) {
					const bool miss = c.id == mode - 4;
					c.cost = static_cast<unsigned short>(miss ? 150 : 120 + c.id % 6);
					cache.get(x, y) = miss ? 0 : c.cost;
				}
			}
		}
	}
};

#if defined(TEST_PRODUCTION_LINE_WALK)
typedef RayGrid Pathfinder;
typedef RayGrid::Cell PathfindCell;
typedef int Int;
typedef bool Bool;
typedef int PathfindLayerEnum;
struct ICoord2D { int x, y; };
#include "PathfindLineWalk.inc"
#endif

static int rayCallback(RayGrid *grid, RayGrid::Cell *from, RayGrid::Cell *to, int x, int y, void *data)
{
	if (grid != data || !to || to != grid->getCell(0, x, y) || grid->calls >= 16)
		return -1;
	grid->trace[grid->calls++] = (from ? from->id : 0) * 64 + to->id;
	if (grid->calls == grid->stopAt)
		return 23;
	if (from && to->cost > from->getCostSoFar() + 5)
		to->cost = static_cast<unsigned short>(from->getCostSoFar() + 5);
	return 0;
}

typedef PathfindGroundLineVisit<RayGrid, RayGrid::Cell,
	int (*)(RayGrid *, RayGrid::Cell *, RayGrid::Cell *, int, int, void *)> RayVisit;

// Reference the original inclusive loop, including its two separate visits.
static int referenceRay(RayGrid &grid, RayVisit &visit, int x, int y, int ex, int ey)
{
	const int dx = abs(ex - x), dy = abs(ey - y);
	const int sx = ex >= x ? 1 : -1, sy = ey >= y ? 1 : -1;
	const int den = dx >= dy ? dx : dy;
	int num = den / 2;
	RayGrid::Cell *from = NULL;
	for (int pixel = 0; pixel <= den; ++pixel) {
		RayGrid::Cell *to = grid.getCell(0, x, y);
		if (!to)
			return 0;
		int result = visit(&grid, from, to, x, y, &grid);
		if (result)
			return result;
		num += dx >= dy ? dy : dx;
		if (num >= den) {
			num -= den;
			if (dx >= dy) y += sy; else x += sx;
			from = to;
			to = grid.getCell(0, x, y);
			if (!to)
				return 0;
			result = visit(&grid, from, to, x, y, &grid);
			if (result)
				return result;
		}
		if (dx >= dy) x += sx; else y += sy;
		from = to;
	}
	return 0;
}

static bool testGroundRays()
{
	PathfindLineAdmissionCache a, b;
	a.activate(5, 6);
	b.activate(5, 6);
	if (!a.isActive() || !b.isActive())
		return false;
	for (int start = 0; start < 30; ++start)
	for (int end = 0; end < 30; ++end)
	// Mode 3 is fully cached. Modes 4..45 omit one cache entry.
	for (int mode = 0; mode < 46; ++mode)
	for (int stop = 0; stop <= 11; ++stop) {
		RayGrid ref, fast;
		ref.init(a, mode, stop);
		fast.init(b, mode, stop);
		const int x = 1 + start / 6, y = 1 + start % 6;
		const int ex = 1 + end / 6, ey = 1 + end % 6;
		RayVisit plain(a, rayCallback, ref.rows[x][y].cost, 5);
		RayVisit quick(b, rayCallback, fast.rows[x][y].cost, 5);
		const int old = referenceRay(ref, plain, x, y, ex, ey);
		const int now = quick.walkGround(&fast, fast.rows, 0, x, y, ex, ey, &fast);
		if (old < 0 || now != old || ref.calls != fast.calls)
			return false;
		for (int i = 0; i < ref.calls; ++i)
			if (ref.trace[i] != fast.trace[i])
				return false;
		for (int j = 0; j < 6; ++j)
			for (int k = 0; k < 7; ++k)
				if (a.get(j, k) != b.get(j, k) || ref.rows[j][k].cost != fast.rows[j][k].cost)
					return false;
#if defined(TEST_PRODUCTION_LINE_WALK)
		// No skips on a cold ray. For a warm ray, callback counts differ by
		// design, so compare final costs without an artificial call-count abort.
		if (!mode || !stop) {
			RayGrid uncached;
			uncached.init(a, mode, stop);
			const ICoord2D first = { x, y }, last = { ex, ey };
			if (walkPathfindLine(&uncached, first, last, 0, rayCallback, &uncached) != now)
				return false;
			if (!mode) {
				if (uncached.calls != fast.calls)
					return false;
				for (int n = 0; n < fast.calls; ++n)
					if (uncached.trace[n] != fast.trace[n])
						return false;
			}
			for (int j = 0; j < 6; ++j)
				for (int k = 0; k < 7; ++k)
					if (uncached.rows[j][k].cost != fast.rows[j][k].cost)
						return false;
		}
#endif
	}
	return true;
}
#endif

#if defined(_WIN64)
struct GroundCell
{
	enum { NO_UNITS = 0 };
	int layer, flags;
	int getLayer() const { return layer; }
	int getFlags() const { return flags; }
};

struct GroundZones
{
	enum { ZONE_BLOCK_SIZE = 10 };
	bool clipIsPassable(int x, int y) const { return x / 10 == 1 && y / 10 == 1; }
};

static bool testGroundSummary()
{
	typedef PathfindLineAdmissionCache Cache;
	enum { width = 15, height = 17 };
	GroundCell cells[width][height];
	GroundCell *rows[width];
	GroundZones zones;
	for (int x = 0; x < width; ++x) {
		rows[x] = cells[x];
		for (int y = 0; y < height; ++y) {
			cells[x][y].layer = (x == 8 && y == 7) ? 15 : 1;
			cells[x][y].flags = 0;
		}
	}
	Cache inactive;
	inactive.prepareGround(rows, zones, 1, 1, false);
	if (inactive.ground())
		return false;

	// One occupied cell at every possible source. Compare the inverse
	// scatter against an independent forward footprint at every center.
	for (int radius = 1; radius <= 2; ++radius)
	for (int centered = 0; centered <= 1; ++centered)
	for (int ox = 0; ox < width; ++ox)
	for (int oy = 0; oy < height; ++oy) {
		Cache cache;
		cache.activate(width - 1, height - 1);
		if (!cache.isActive() || cache.ground())
			return false;
		cache.prepareGround(rows, zones, 1, 3, centered != 0);
		if (cache.ground())
			return false;
		cache.get(4, 5) = 1;
		cache.get(6, 7) = 65535;
		cells[ox][oy].flags = 1 + (ox + oy) % 5;
		cache.prepareGround(rows, zones, 1, radius, centered != 0);
		cells[ox][oy].flags = 0;
		if (!cache.ground())
			return false;
		for (int x = 0; x < width; ++x)
		for (int y = 0; y < height; ++y) {
			const bool occupied = ox >= x - radius && oy >= y - radius &&
				ox < x + radius + centered && oy < y + radius + centered;
			const bool mayStep = cells[x][y].layer != 1 || zones.clipIsPassable(x,y) ||
				(x == 4 && y == 5) || (x == 6 && y == 7);
			const int expected = (occupied ? Cache::CheckFootprint : 0) |
				(mayStep ? Cache::MayTakeRayStep : 0);
			if (cache.ground()[x * height + y] != expected)
				return false;
		}
	}

	const int dx[] = {1,0,-1,0,1,-1,-1,1}, dy[] = {0,1,0,-1,1,1,-1,-1};
	unsigned char square[25] = {0};
	unsigned char *center = square + 12;
	for (unsigned listed = 0; listed < 256; ++listed)
	for (unsigned may = 0; may < 256; ++may) {
		for (int i = 0; i < 8; ++i)
			center[dx[i] * 5 + dy[i]] = static_cast<unsigned char>(Cache::CheckFootprint |
				((listed >> i) & 1 ? Cache::Listed : 0) |
				((may >> i) & 1 ? Cache::MayTakeRayStep : 0));
		if (Cache::pendingNeighbors(center, 5) != (listed ^ 255u) ||
			Cache::rejectsFirstStep(center, 5) != ((may & 15u) == 0))
			return false;
	}
	return true;
}
#endif

#if defined(TEST_GROUND_EXPANSION)
bool testGeneralsExpansion();
bool testZeroHourExpansion();
#endif

int main()
{
#if defined(TEST_GROUND_EXPANSION)
	if (!testGeneralsExpansion() || !testZeroHourExpansion())
		return 1;
#endif
#if defined(_WIN64)
	if (!testGroundSummary())
	{
		fputs("Pathfinding ground summary failed.\n", stderr);
		return 1;
	}
#endif
#if defined(_WIN64)
	if (!testGroundRays())
	{
		fputs("Pathfinding ground ray traversal failed.\n", stderr);
		return 1;
	}
#endif
	if (!testListedCosts())
	{
		fputs("Pathfinding listed cost check failed.\n", stderr);
		return 1;
	}
	if (!testCoordinatesAndSearchLifetime())
	{
		fputs("Pathfinding admission cache coordinate or lifetime check failed.\n", stderr);
		return 1;
	}
	if (!testAllocationBounds())
	{
		fputs("Pathfinding admission cache allocation bounds check failed.\n", stderr);
		return 1;
	}
	return 0;
}
