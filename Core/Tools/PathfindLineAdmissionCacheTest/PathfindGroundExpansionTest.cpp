#include <cstdlib>
#include <intrin.h>
#include <emmintrin.h>
#include <type_traits>
#include <climits>
#include <new>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stddef.h>
#include "../../Libraries/Include/Lib/BoundedFreeCounter.h"

// Keep the instrumented cache and the engine doubles private to this test.
namespace {
static int attempts, failOn;
static unsigned char *lastByteMap;
static void *testCalloc(size_t count, size_t size)
{
	void *storage = ++attempts == failOn ? NULL : std::calloc(count, size);
	if (size == 1) lastByteMap = static_cast<unsigned char *>(storage);
	return storage;
}
static void observeSpan(ptrdiff_t index, bool taken);
#define RTS_TEST_PATH_SPAN_RESULT(index, taken) observeSpan(index, taken)
#include "GroundTestCache.h"
#undef RTS_TEST_PATH_SPAN_RESULT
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
typedef int LocomotorSurfaceTypeMask;
#include "LaneCounts.inc"
struct TestLanes {
	bool enabled;
	bool stream;
	bool nav;
	bool frontier;
	bool route;
	bool extend;
	bool local;
	bool wave;
	bool arcStop;
	bool suffix;
	bool accel;
	bool cursor;
	bool fast;
	bool arcs;
	bool rayStep;
	bool routeProof;
	bool routeMarked;
	bool routeTerminal;
	bool chord;
	bool routeStop;
	bool routeHead, routeHeads, routeWindow, routeInsert;
	bool routeDry, routeFloor, routeSides, routeFront, routeFused, routeListed;
	bool earlySummary, batchSummary;
	PathfindLaneCounts counts;
	PathfindLaneCounts *counters() { return &counts; }
};
static TestLanes &pathfindLanes() {
	static TestLanes options = {};
	return options;
}
enum { INVALID_ID, SELF, IGNORED, ALLY, ENEMY, SECOND_ALLY, BUSY_ALLY, ALLIES, ENEMIES, TEST_CRUSH_OR_SQUISH,
	KINDOF_DOZER, KINDOF_VEHICLE, NO_ATTACK, LAYER_INVALID = -1, LAYER_GROUND = 0, LAYER_LAST = 1, FALSE = 0,
	PATHFIND_CELL_SIZE_F = 10, COST_ORTHOGONAL = 10, COST_DIAGONAL = 14 };
struct ICoord2D { int x, y; };
struct Coord3D { double x, y, z; };
static int ignoredObstacleReads;
static bool (*onCrushTest)();
struct Object {
	int id;
	int getID() const { return id; }
	const Object *getAIUpdateInterface() const { return this; }
	int getIgnoredObstacleID() const { ++ignoredObstacleReads; return IGNORED; }
	bool isKindOf(int) const { return false; }
	bool canPathThroughUnits() const { return false; }
	int getCrusherLevel() const { return 0; }
	int getCrushableLevel() const { return id == ENEMY ? 2 : 1; }
	bool canCrushOrSquish(Object *, int) const { return onCrushTest && onCrushTest(); }
	bool isIdle() const { return id != BUSY_ALLY; }
	int getRelationship(Object *unit) const { return unit->id == ENEMY ? ENEMIES : ALLIES; }
};
static int movementLookups;
static unsigned typeReads;
struct World {
	Object *findObjectByID(int id) {
		++movementLookups;
		static Object unit;
		unit.id = id;
		return &unit;
	}
	double getGroundHeight(double, double) const { return 0; }
	bool isDownhillOnly() const { return false; }
	bool clearSurface;
	int getValidSurfaces() const { return clearSurface ? 1 : 0; }
	enum { ZONE_BLOCK_SIZE = 10 };
	bool unmarked;
	bool isPassable(int x, int y) const { return !unmarked || x >= 10 || y >= 10; }
	bool clipIsPassable(int x, int y) const { return isPassable(x, y); }
};
typedef World LocomotorSet;
static World world, *TheGameLogic = &world, *TheTerrainLogic = &world;

// Observe the exact sequence supplied to the sorter, including equal costs.
struct Trace;
static Trace *routeHints, *routeAllocations;
static unsigned *trackedFree;
static unsigned fusedClaims;
struct Trace {
	int count, id[384];
	unsigned serial;
	unsigned windowCalls;
	// This trace only models insertions. Exercise the actual directory
	// adapter with published and stale cost words separately below.
	template<class Window> void prefetchRouteWindow(Window &window) {
		++windowCalls;
		window.reset();
	}
	void add(int event) {
		if (count >= 384) std::abort();
		id[count++] = event;
	}
	void prefetchRouteTail(unsigned key) {
		if (routeHints) routeHints->add(static_cast<unsigned short>(key));
	}
};
static bool useProductionCosts;
struct PathfindCell {
#include "CellFlags.inc"
	enum { CELL_CLEAR = 0, CELL_CLIFF = 1, CELL_OBSTACLE, CELL_IMPASSABLE };
	int x, y, layer, owner, parent, type, estimate;
	unsigned short cost, total;
	CellFlags flags;
	bool allocated, open, closed, invalid, blocked, fail, pinched, fence;
	bool isObstacleFence() const { return fence; }
	PathfindCell *previous;
	unsigned ticket;
	int getXIndex() const { return x; }
	int getYIndex() const { return y; }
	int getLayer() const { return layer; }
	int getConnectLayer() const { return layer == LAYER_LAST ? LAYER_GROUND : LAYER_INVALID; }
	int getType() const { ++typeReads; return type; }
	int getObstacleID() const { return 0; }
	int getPosUnit() const { return owner; }
	CellFlags getFlags() const { return flags; }
	bool hasInfo() const { return allocated || open || closed; }
	bool getOpen() const { return open; }
	bool getClosed() const { return closed; }
	bool getPinched() const { return pinched; }
	bool allocateInfo(ICoord2D pos) {
		if (routeAllocations) routeAllocations->add(pos.x * 100 + pos.y + 1);
		if (trackedFree && !hasInfo() && !fail) {
			if (!*trackedFree) return false;
			--*trackedFree;
		}
		return hasInfo() || (allocated = !fail);
	}
	PathfindCell *getParentCell() const { return previous; }
	// Compare the short path against the engine's complete cost calculation,
	// including turns after layer transitions and stored 16-bit overflow.
#define DEBUG_ASSERTCRASH(condition, message) do { if (!(condition)) std::abort(); } while (0)
	int costSoFar(PathfindCell *parent) const {
		if (!useProductionCosts)
			return parent->cost + (parent->x != x && parent->y != y ? 14 : 10);
		struct Info { ICoord2D m_pos; } info = {{x, y}}, *m_info = &info;
#include "StepCost.inc"
	}
	int getCostSoFar() const { return cost; }
	int getTotalCost() const { return total; }
	int costToGoal(PathfindCell *goal) const {
		if (!useProductionCosts)
			return estimate;
		struct Info { ICoord2D m_pos; } info = {{x, y}}, *m_info = &info;
#include "GoalCost.inc"
	}
#undef DEBUG_ASSERTCRASH
	void setCostSoFar(int c) { cost = static_cast<unsigned short>(c); }
	void setTotalCost(int c) { total = static_cast<unsigned short>(c); }
	void setBlockedByAlly(bool b) { blocked = b; }
	int id() const { return layer * 10000 + x * 100 + y + 1; }
	unsigned routeStep;
	unsigned getRouteStep() const { return previous ? routeStep : 0; }
	void rememberRouteStep(unsigned direction) { routeStep = direction + 1; }
	void setParentCell(PathfindCell *p) { parent = p->id(); previous = p; routeStep = 0; }
	void removeFromClosedList(Trace &list) { list.add(-id()); closed = false; }
	void removeFromOpenList(Trace &list) { list.add(-id()); open = false; }
	void putOnSortedOpenList(Trace &list) { list.add(id()); ticket = ++list.serial; open = true; }
	bool putOnFrontier(Trace &list) { putOnSortedOpenList(list); return true; }
	// This fixture observes the entry and handoff order. The open-list
	// fixture extracts the real fresh claim, append and release bodies.
	bool openFreshOnFrontier(Trace &list, ICoord2D pos, PathfindCell *p,
		unsigned price, unsigned remaining, int &count) {
		if (hasInfo()) std::abort();
		if (!allocateInfo(pos)) return false;
		++count;
		setBlockedByAlly(false);
		setCostSoFar(price);
		setParentCell(p);
		setTotalCost(cost + remaining);
		return putOnFrontier(list);
	}
	bool openDryOnFrontier(Trace &list, ICoord2D pos, PathfindCell *p,
		unsigned price, unsigned remaining, int &count, unsigned direction) {
		++fusedClaims;
		if (!openFreshOnFrontier(list, pos, p, price, remaining, count)) return false;
		rememberRouteStep(direction);
		return true;
	}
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

enum { NX = 12, NY = 14, X = 5, Y = 6, LongX = 128 };
static int accepted, refused;
static void observeSpan(ptrdiff_t index, bool taken)
{
	if (index == 32*NY+5) ++(taken ? accepted : refused);
}

struct Pathfinder {
	PathfindCell grid[NX][NY], *m_map[LongX], *parentCell, *goalCell;
	Trace *callbacks;
	Trace *lineTrace;
	bool injectBlocker;
	PathfindLayer m_layers[LAYER_LAST + 1];
	PathfindCell elevated[2];
	struct { ICoord2D lo, hi; } m_extent, m_logicalExtent;
	World locomotorSet, m_zoneManager;
	Trace m_openList, m_closedList;
	ICoord2D startCellNdx;
	int radius, attackDistance, reads, footprintCalls;
	bool centerInCell, isHuman, m_isTunneling, skipDirectLine;
	bool s_useFixedPathfinding, s_forceCleanCells, legacy, route;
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
	bool usePathRayBlocks() const { return true; }
	bool usePathRaySpans() const { return !pathfindLanes().local; }
	bool useLogicPeaks() const { return true; }
	bool checkCellOutsideExtents(ICoord2D &cell) {
#include "Clip.inc"
	}
	static int validLocomotorSurfacesForCellType(int type) { return type == PathfindCell::CELL_CLEAR ? 1 : 0; }
	bool validMovementPosition(bool, int, PathfindCell *cell, PathfindCell *) const {
		return !cell->invalid;
	}
	PathfindCell *getCell(int layer, int x, int y) {
		++reads;
#include "Lookup.inc"
	}
	void checkChangeLayers(PathfindCell *parentCell) {
#define DEBUG_CRASH(message) std::abort()
#include "LayerTransition.inc"
#undef DEBUG_CRASH
	}
	Bool scalarCheckForMovement(const Object *, TCheckMovementInfo &, Bool = true);
	Bool checkForMovement(const Object *, TCheckMovementInfo &, Bool = true);
	Bool checkGroundFootprint(const Object *, TCheckMovementInfo &, unsigned char &, Bool = true);
	Bool observedFootprint(const Object *o, TCheckMovementInfo &i, unsigned char &entry, Bool moving) {
		++footprintCalls;
		return checkGroundFootprint(o, i, entry, moving);
	}
	typedef Int (*CellAlongLineProc)(Pathfinder *, PathfindCell *, PathfindCell *, int, int, void *);
	static Int examineCellsCallback(Pathfinder *, PathfindCell *, PathfindCell *, int, int, void *);
	static Int callbackBody(Pathfinder *, PathfindCell *, PathfindCell *, int, int, void *);
	Int iterateCellsAlongLine(const ICoord2D &, const ICoord2D &, int, CellAlongLineProc, void *);
	static Int linePassableCallback(Pathfinder *, PathfindCell *, PathfindCell *, int, int, void *);
	static Int originalLineCallback(Pathfinder *, PathfindCell *, PathfindCell *, int, int, void *);
	Bool isLinePassable(const Object *, int, int, const Coord3D &, const Coord3D &, bool, bool);
	Bool originalLine(const Object *, int, int, const Coord3D &, const Coord3D &, bool, bool);
	static Int groundPathPassableCallback(Pathfinder *, PathfindCell *, PathfindCell *, int, int, void *);
	static Int originalGroundCallback(Pathfinder *, PathfindCell *, PathfindCell *, int, int, void *);
	Bool isGroundPathPassable(Bool, const Coord3D &, int, const Coord3D &, int);
	Bool originalGroundLine(Bool, const Coord3D &, int, const Coord3D &, int);
	Int clearCellForDiameter(Bool crusher, Int cellX, Int cellY, int layer, Int pathDiameter) {
#include "GroundDiameter.inc"
	}
	void getRadiusAndCenter(const Object *, int &r, bool &center) { r = radius; center = centerInCell; }
	void worldToCell(const Coord3D *p, ICoord2D *cell) {
		cell->x = static_cast<int>(p->x);
		cell->y = static_cast<int>(p->y);
	}
	Int iterateCellsAlongLine(const Coord3D &a, const Coord3D &b, int layer, CellAlongLineProc proc, void *data) {
		ICoord2D start, end;
		worldToCell(&a, &start);
		worldToCell(&b, &end);
		return iterateCellsAlongLine(start, end, layer, proc, data);
	}
	int plain(Cache *lineAdmissions);
	int fast(Cache *lineAdmissions, PathfindGroundWindow *neighbors = NULL, unsigned rayPending = 0);
#if RTS_ZEROHOUR
	void routeRay(PathfindCell *parent, Cache &lineAdmissions);
	enum RekeyCase { Ordinary, ReopenEast, RepriceEast, NoSuffix };
	bool longArcTail(bool earlyMarked, bool failArc, bool bridgeRekey = false, RekeyCase rekey = Ordinary, bool cursor = false);
#endif
	template<bool local = false> bool activation(int failedAllocation);
	void bindLong(PathfindCell cells[][NY]);
	template<bool octets, bool wave = false, int arcs = 0, int chord = 0> bool longSpans(int wrap, bool rayStep = false, bool marked = false);
};
#include "PathfindLineWalk.inc"
#define checkForMovement scalarCheckForMovement
#include "Movement.inc"
#undef checkForMovement
#define PATHFIND_GROUND_SUMMARY
#include "Movement.inc"
#define PATHFIND_SIM_LANES
#define examineCellsCallback callbackBody
#include "RayCallback.inc"
#undef examineCellsCallback
#undef PATHFIND_SIM_LANES
Int Pathfinder::examineCellsCallback(Pathfinder *p, PathfindCell *from, PathfindCell *to, int x, int y, void *data)
{
	if (p->callbacks) {
		p->callbacks->add(from ? from->id() : 0);
		p->callbacks->add(to->id());
	}
	if (p->injectBlocker && x == 17 && y == 4) {
		// The step-16 callback changes the cell at step 64, after the
		// proof for steps 33..64 has already been reused on earlier rays.
		p->injectBlocker = false;
		p->m_map[62][7].invalid = true;
		static_cast<ExamineCellsStruct *>(data)->lineAdmissions->get(62, 7) = 0;
	}
	return callbackBody(p, from, to, x, y, data);
}
#undef PATHFIND_GROUND_SUMMARY
Int Pathfinder::iterateCellsAlongLine(const ICoord2D &a, const ICoord2D &b, int layer, CellAlongLineProc proc, void *data)
{
	if (lineTrace) {
		const auto traced = [proc](Pathfinder *p, PathfindCell *from, PathfindCell *to, int x, int y, void *user) {
			p->lineTrace->add(from ? from->id() : 0);
			p->lineTrace->add(to->id());
			const int result = proc(p, from, to, x, y, user);
			p->lineTrace->add(result);
			return result;
		};
		return walkPathfindLine(this, a, b, layer, traced, data);
	}
	return walkPathfindLine(this, a, b, layer, proc, data);
}
int Pathfinder::plain(Cache *lineAdmissions)
{
#include "Neighbors.inc"
}
// Both walkers use the production callback and the same movement
// implementation. The first one has no sweep state or alternate admission.
#define LinePassableStruct OriginalLineData
#define linePassableCallback originalLineCallback
#define isLinePassable originalLine
#include "LineCheck.inc"
#include "Passable.inc"
#undef isLinePassable
#undef linePassableCallback
#undef LinePassableStruct
#define GroundPathPassableStruct OriginalGroundData
#define groundPathPassableCallback originalGroundCallback
#define isGroundPathPassable originalGroundLine
#include "GroundCallback.inc"
#include "GroundLine.inc"
#undef isGroundPathPassable
#undef groundPathPassableCallback
#undef GroundPathPassableStruct
#define PATHFIND_SIM_LANES
#include "GroundCallback.inc"
#include "GroundLine.inc"
#if RTS_ZEROHOUR
#include "RecordStorage.inc"
static unsigned routeFree = 8;
struct PathfindCellInfo {
	static unsigned countFreeCellInfos() { return routeFree; }
};
#define RTS_HAVE_COMPACT_ROUTE 1
#include "RoutePage.inc"
#undef RTS_HAVE_COMPACT_ROUTE
void Pathfinder::routeRay(PathfindCell *parent, Cache &lineAdmissions)
{
#include "RouteRay.inc"
}
#endif
#include "Sweep.inc"
#include "LineCheck.inc"
#include "Passable.inc"
#define PATHFIND_GROUND_SUMMARY
int Pathfinder::fast(Cache *lineAdmissions, PathfindGroundWindow *neighbors, unsigned rayPending)
{
#define checkGroundFootprint observedFootprint
#include "Neighbors.inc"
#undef checkGroundFootprint
}

static bool sameTrace(const Trace &a, const Trace &b)
{
	CHECK(a.count == b.count);
	for (int i = 0; i < a.count; ++i)
		CHECK(a.id[i] == b.id[i]);
	return true;
}

static bool compareLine(Pathfinder &f, int x, int y, bool armed, bool blocked = false,
	bool allowPinched = true, int layer = LAYER_GROUND)
{
	const Coord3D start = { X, Y, 0 }, end = { double(x), double(y), 0 };
	Trace a = {}, b = {};
	f.lineTrace = &a;
	movementLookups = 0;
	const bool expected = f.originalLine(f.obj, 0, layer, start, end, blocked, allowPinched);
	const int expectedLookups = movementLookups;
	movementLookups = 0;
	f.lineTrace = &b;
	const PathfindLaneCounts before = pathfindLanes().counts;
	CHECK(f.isLinePassable(f.obj, 0, layer, start, end, blocked, allowPinched) == expected);
	f.lineTrace = NULL;
	CHECK(sameTrace(a, b) && movementLookups == expectedLookups);
	const PathfindLaneCounts &now = pathfindLanes().counts;
	CHECK(now.lines == before.lines + (armed ? 1 : 0));
	const unsigned long long steps = now.fullChecks - before.fullChecks + now.strips - before.strips +
		now.fallbacks - before.fallbacks;
	CHECK(steps == (armed ? b.count / 3 : 0));
	return true;
}

static PathfindCell *entering, *overlap;
static bool changeOverlap()
{
	// Called from the live check on the second step, after the overlap
	// was scanned. Only the third step can notice the second blocker.
	entering->flags = PathfindCell::NO_UNITS;
	overlap->flags = PathfindCell::UNIT_PRESENT_FIXED;
	overlap->owner = ENEMY;
	onCrushTest = NULL;
	return true;
}

static bool sweptLines()
{
	Pathfinder f = {};
	f.bind(X, Y, 0, 0);
	f.s_useFixedPathfinding = true;
	f.radius = 1;
	f.centerInCell = true;
	CHECK(compareLine(f, X + 3, Y, false)); // opt-out
	pathfindLanes().enabled = true;
	CHECK(compareLine(f, X + 3, Y, true));
	CHECK(pathfindLanes().counts.strips == 3 && pathfindLanes().counts.fullChecks == 1);
	CHECK(pathfindLanes().counts.overlapCells == 18);
	for (int mode = 0; mode < 3; ++mode) {
		// Passing a live check does not certify its footprint. The first
		// step after leaving that cell must scan the whole rectangle.
		PathfindCell &cell = f.grid[X+2][Y];
		cell.flags = PathfindCell::UNIT_PRESENT_FIXED;
		cell.owner = mode == 0 ? SELF : IGNORED;
		if (mode == 2) f.grid[X+1][Y].layer = LAYER_LAST;
		const PathfindLaneCounts before = pathfindLanes().counts;
		CHECK(compareLine(f, X + 4, Y, true));
		CHECK(pathfindLanes().counts.fullChecks == before.fullChecks + 2);
		CHECK(pathfindLanes().counts.fallbacks == before.fallbacks + 3);
		f.grid[X+1][Y].layer = LAYER_GROUND;
		cell.flags = PathfindCell::NO_UNITS;
	}
	for (int width = 1; width <= 5; ++width) {
		f.radius = width / 2;
		f.centerInCell = (width & 1) != 0;
		// Every slope, sign, zero-length and overshooting final step in
		// this rectangle. Slide a fixed blocker through every map cell.
		for (int i = 0; i < NX; ++i)
		for (int j = 0; j < NY; ++j) {
			PathfindCell &cell = f.grid[i][j];
			cell.flags = (i + j) % 3 == 0 ? PathfindCell::UNIT_GOAL :
				(i + j) % 3 == 1 ? PathfindCell::UNIT_PRESENT_MOVING : PathfindCell::UNIT_GOAL_OTHER_MOVING;
			cell.owner = ALLY;
		}
		for (int x = 3; x <= 8; ++x)
		for (int y = 3; y <= 10; ++y) {
			CHECK(compareLine(f, x, y, true));
			for (int i = 0; i < NX; ++i)
			for (int j = 0; j < NY; ++j) {
				PathfindCell &cell = f.grid[i][j];
				const PathfindCell original = cell;
				cell.flags = PathfindCell::UNIT_PRESENT_FIXED;
				cell.owner = ENEMY;
				CHECK(compareLine(f, x, y, true));
				cell = original;
			}
		}
	}
	CHECK(pathfindLanes().counts.fallbacks > 0);
	CHECK(compareLine(f, 0, Y, false));
	CHECK(compareLine(f, NX - 1, Y, false));
	CHECK(compareLine(f, X, NY - 1, false));
	CHECK(compareLine(f, X, 0, false));
	CHECK(compareLine(f, X + 2, Y, false, true));
	CHECK(compareLine(f, X + 2, Y, false, false, true, LAYER_LAST));
	f.legacy = true;
	CHECK(compareLine(f, X + 2, Y, false));
	f.legacy = false;
	f.s_forceCleanCells = true;
	CHECK(compareLine(f, X + 2, Y, false));
	f.s_forceCleanCells = f.s_useFixedPathfinding = false;
	CHECK(compareLine(f, X + 2, Y, false));
	f.s_useFixedPathfinding = true;
	f.grid[X+1][Y].pinched = true;
	CHECK(compareLine(f, X + 2, Y, true, false, false));
	f.grid[X+1][Y].invalid = true;
	CHECK(compareLine(f, X + 2, Y, true));

	const Coord3D start = { X, Y, 0 }, end = { X + 3, Y, 0 };
	for (int fast = 0; fast <= 1; ++fast) {
		Pathfinder live = {};
		live.bind(X, Y, 0, 0);
		live.s_useFixedPathfinding = live.centerInCell = true;
		live.radius = 1;
		entering = &live.grid[X+2][Y];
		overlap = &live.grid[X+1][Y];
		entering->flags = PathfindCell::UNIT_PRESENT_FIXED;
		entering->owner = ENEMY;
		onCrushTest = changeOverlap;
		pathfindLanes().enabled = fast != 0;
		const PathfindLaneCounts before = pathfindLanes().counts;
		CHECK(!live.isLinePassable(live.obj, 0, LAYER_GROUND, start, end, false, true));
		CHECK(!onCrushTest && pathfindLanes().counts.fallbacks == before.fallbacks + 2 * fast);
		entering = overlap = NULL;
	}
	return true;
}

static bool groundSweeps()
{
	Pathfinder f = {};
	f.bind(X, Y, 0, 0);
	f.s_useFixedPathfinding = true;
	auto compare = [&](int dx, int dy, int diameter, bool crusher, int layer) -> bool {
		const Coord3D start = { X, Y, 0 }, end = { double(X + dx), double(Y + dy), 0 };
		Trace plain = {}, fast = {};
		f.lineTrace = &plain;
		movementLookups = 0;
		const bool expected = f.originalGroundLine(crusher, start, layer, end, diameter);
		const int lookups = movementLookups;
		f.lineTrace = &fast;
		movementLookups = 0;
		const bool actual = f.isGroundPathPassable(crusher, start, layer, end, diameter);
		f.lineTrace = NULL;
		CHECK(expected == actual && lookups == movementLookups && sameTrace(plain, fast));
		return true;
	};

	pathfindLanes().enabled = true;
	for (int diameter = 4; diameter <= 6; diameter += 2) {
		for (int dx = -1; dx <= 2; ++dx) {
			for (int dy = -2; dy <= 2; ++dy) {
				CHECK(compare(dx, dy, diameter, false, LAYER_GROUND));
				// A blocker at each position exercises both newly admitted
				// corners and the final extra minor step of the real walker.
				for (int x = 0; x < NX; ++x) for (int y = 0; y < NY; ++y) {
					PathfindCell &cell = f.grid[x][y];
					cell.type = PathfindCell::CELL_OBSTACLE;
					CHECK(compare(dx, dy, diameter, false, LAYER_GROUND));
					cell.fence = true;
					CHECK(compare(dx, dy, diameter, true, LAYER_GROUND));
					cell.type = PathfindCell::CELL_CLEAR;
					cell.fence = false;
					cell.flags = PathfindCell::UNIT_PRESENT_FIXED;
					cell.owner = ALLY;
					CHECK(compare(dx, dy, diameter, true, LAYER_GROUND));
					cell.owner = ENEMY;
					CHECK(compare(dx, dy, diameter, false, LAYER_GROUND));
					cell.flags = PathfindCell::NO_UNITS;
					cell.owner = INVALID_ID;
				}
			}
		}

		// Count the real lookup calls, including the walker. A negative
		// guard must actually take the old path on a fully clear map.
		f.reads = 0;
		typeReads = 0;
		const Coord3D start = { X, Y, 0 }, end = { X + 2, Y, 0 };
		CHECK(f.isGroundPathPassable(false, start, LAYER_GROUND, end, diameter));
#if RTS_ZEROHOUR
		CHECK(f.reads == 3 && typeReads == (diameter == 4 ? 20u : 44u));
#else
		CHECK(f.reads > 3 && typeReads == (diameter == 4 ? 36u : 96u));
#endif
		for (int guard = 0; guard < 4; ++guard) {
			f.reads = 0;
			f.s_forceCleanCells = guard == 0;
			f.legacy = guard == 1;
			f.s_useFixedPathfinding = guard != 2;
			pathfindLanes().enabled = guard != 3;
			CHECK(f.isGroundPathPassable(false, start, LAYER_GROUND, end, diameter));
			CHECK(f.reads > 3);
		}
		pathfindLanes().enabled = true;
		CHECK(compare(6, 0, diameter, false, LAYER_GROUND));
		// A narrow second footprint is legal between two elevated
		// centers. Removing the second elevated tile must change the answer.
		PathfindLayer &layer = f.m_layers[LAYER_LAST];
		layer.m_xOrigin = X;
		layer.m_yOrigin = Y;
		layer.m_width = 1;
		for (int i = 0; i < 2; ++i) {
			f.elevated[i].layer = LAYER_LAST;
			f.elevated[i].x = X;
			f.elevated[i].y = Y + i;
		}
		const Coord3D next = { X, Y + 1, 0 };
		f.grid[X][Y + diameter / 2].type = PathfindCell::CELL_OBSTACLE;
		for (int height = 2; height >= 1; --height) {
			layer.m_height = height;
			CHECK(compare(0, 1, diameter, true, LAYER_LAST));
			CHECK(f.isGroundPathPassable(true, start, LAYER_LAST, next, diameter) == (height == 2));
		}
		f.grid[X][Y + diameter / 2].type = PathfindCell::CELL_CLEAR;
		layer.m_width = layer.m_height = 0;
		f.elevated[0].layer = f.elevated[1].layer = LAYER_GROUND;
	}
	for (int diameter = 1; diameter <= 7; diameter += 2)
		CHECK(compare(1, 1, diameter, false, LAYER_GROUND));
	return true;
}

static bool sameCell(const PathfindCell &a, const PathfindCell &b)
{
	CHECK(a.hasInfo() == b.hasInfo());
	CHECK(a.open == b.open && a.closed == b.closed && a.parent == b.parent);
	CHECK(a.cost == b.cost && a.total == b.total && a.blocked == b.blocked);
	return true;
}

static bool compare(Pathfinder &f, Cache *cache, bool eligible, int x = X, int y = Y, int dx = 0, int dy = 0,
	PathfindGroundWindow *neighbors = NULL)
{
	Pathfinder ref = f;
	ref.bind(x, y, dx, dy);
	f.bind(x, y, dx, dy);
	Trace refCalls = {};
	if (f.callbacks) ref.callbacks = &refCalls;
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
	CHECK(ref.plain(cache ? &plain : NULL) == f.fast(cache, neighbors));
	if (f.callbacks) CHECK(sameTrace(refCalls, *f.callbacks));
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
			// The original summary learns only successful neighbor inserts.
			// The block variant also records completed rays and observed
			// live neighbors. Its fixtures visit all prelisted neighbors.
			if (eligible && a.open && !listed[i][j] && (cache->blockRays() || plain.get(i, j) < 2))
				expected |= Cache::Listed;
			if (eligible && cache->blockRays() && listed[i][j] && (i != x || j != y) &&
				abs(i - x) <= 1 && abs(j - y) <= 1)
				expected |= Cache::Listed;
			const unsigned originalBits = Cache::Listed | Cache::CheckFootprint | Cache::MayTakeRayStep;
			CHECK((cache->ground()[i * NY + j] & originalBits) == (expected & originalBits));
		}
	}
	if (eligible && !occupied)
		CHECK(f.reads < ref.reads);
	return true;
}

static bool prepare(Pathfinder &f, Cache &cache, bool peaks = false)
{
	f.bind(X, Y, 0, 0);
	f.m_logicalExtent = f.m_extent;
	cache.activate(NX - 1, NY - 1);
	cache.prepareGround(f.m_map, f.m_zoneManager, LAYER_GROUND, f.radius, f.centerInCell, peaks);
	return cache.ground() && cache.stride() == NY;
}

static const ICoord2D steps[] = {
	{1,0}, {0,1}, {-1,0}, {0,-1}, {1,1}, {-1,1}, {-1,-1}, {1,-1}
};

static bool directions()
{
	// All 3^8 combinations of absent, listed before activation and
	// listed since activation. Vary rejected sides and the zone penalty.
	for (int peaks = 0; peaks <= 1; ++peaks)
	for (int blocks = 0; blocks <= 1; ++blocks)
	for (int mask = 0; mask < 6561; ++mask) {
		Pathfinder f = {};
		f.s_useFixedPathfinding = f.skipDirectLine = true;
		f.radius = 1;
		f.m_zoneManager.unmarked = mask % 2 != 0;
		Cache cache;
		cache.setBlockRays(blocks != 0);
		CHECK(prepare(f, cache, peaks != 0));
		CHECK(cache.exactZones() == (peaks != 0));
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
			CHECK(f.footprintCalls == (peaks ? 0 : 8));
			for (int d = 0; d < 8; ++d) {
				const PathfindCell &c = f.grid[X + steps[d].x][Y + steps[d].y];
				CHECK(f.m_openList.id[d] == c.id() && c.total == (d < 4 ? 10 : 14));
			}
		}
	}
	return true;
}

static bool simpleGroundCosts()
{
	// An old ray entry on unmarked ground must veto the shortcut, whether
	// it belongs to a direct neighbor or to a distant cell.
	for (int prior = 0; prior < 3; ++prior)
	for (int fail = -1; fail < 8; ++fail) {
		Pathfinder f = {};
		f.s_useFixedPathfinding = f.m_zoneManager.unmarked = true;
		f.radius = 1;
		f.grid[X][Y].cost = 65530;
		for (int i = 0; i < 8; ++i) {
			PathfindCell &cell = f.grid[X + steps[i].x][Y + steps[i].y];
			cell.blocked = true;
			cell.estimate = 65532;
			cell.fail = i == fail;
		}
		Cache cache;
		cache.activate(NX - 1, NY - 1);
		CHECK(cache.isActive());
		if (prior == 1) cache.get(X + 1, Y + 1) = 1;
		if (prior == 2) cache.get(1, 1) = 65535;
		CHECK(prepare(f, cache, true));
		CHECK(cache.exactZones() == !prior);
		CHECK(compare(f, &cache, true, X, Y, 2, 0));
		CHECK(f.m_openList.count == (fail < 0 ? 8 : fail));
		CHECK(f.footprintCalls == (prior ? (fail < 0 ? 8 : fail + 1) : 0));
		if (fail != 0) {
			const PathfindCell &first = f.grid[X+1][Y];
			CHECK(first.open && !first.blocked && first.cost == 1004 && first.total == 1000);
		}
	}

	// Straddle a zone edge, retain an existing record and mix the
	// ordinary and empty-cell routes within a single expansion.
	Pathfinder f = {};
	f.s_useFixedPathfinding = f.skipDirectLine = f.m_zoneManager.unmarked = true;
	f.radius = 1;
	f.grid[10][Y].allocated = f.grid[10][Y].blocked = true;
	f.grid[8][Y].pinched = true;
	f.grid[9][Y + 1].type = PathfindCell::CELL_OBSTACLE;
	f.grid[9][Y - 1].type = PathfindCell::CELL_CLIFF;
	Cache cache;
	CHECK(prepare(f, cache, true));
	CHECK(compare(f, &cache, true, 9, Y));
	CHECK(f.footprintCalls == 3 && !f.grid[10][Y].blocked && f.grid[10][Y].cost == 10);
	CHECK(f.grid[8][Y].cost == 1020 && f.grid[9][Y + 1].cost == 2010);
	return true;
}

static bool laneExpansions()
{
	TestLanes &pilot = pathfindLanes();
	CHECK(pilot.enabled && !pilot.counts.parents);
	// Reuse the wrapped-cost, stale zone and every allocation-failure
	// case with the new prefix enabled.
	CHECK(simpleGroundCosts());
	CHECK(pilot.counts.inserts && pilot.counts.tails);
	for (int block = 0; block <= 1; ++block)
	for (int mask = 0; mask < 256; ++mask)
	for (int tail = 0; tail <= 8; ++tail) {
		Pathfinder f = {};
		f.s_useFixedPathfinding = f.skipDirectLine = true;
		f.radius = 1 + (mask & 1);
		f.centerInCell = mask % 3 == 0;
		f.m_zoneManager.unmarked = mask % 5 == 0;
		f.grid[X][Y].cost = 65530;
		Cache cache;
		cache.setBlockRays(block != 0);
		CHECK(prepare(f, cache, true));
		for (int i = 0; i < 8; ++i) {
			const int x = X + steps[i].x, y = Y + steps[i].y;
			PathfindCell &cell = f.grid[x][y];
			if (mask & (1 << i)) {
				cache.ground()[x * NY + y] |= Cache::Listed;
				cell.closed = true;
			} else if (!block && (mask + i) % 5 == 0) {
				cell.open = true; // live, missing from the summary
			}
			cell.invalid = (mask + i) % 11 == 0;
			cell.estimate = 65530;
			if (i == tail) {
				if (tail & 1) cell.pinched = true;
				else cell.type = PathfindCell::CELL_CLIFF;
			}
		}
		CHECK(compare(f, &cache, true));
	}
	CHECK(pilot.counts.diagonalCuts);
	{
		// The original marks a valid side before testing occupancy.
		// Its fixed enemy blocks that side but not the lower diagonal.
		Pathfinder f = {};
		f.s_useFixedPathfinding = f.skipDirectLine = true;
		f.radius = 1;
		f.grid[X+1][Y].flags = PathfindCell::UNIT_PRESENT_FIXED;
		f.grid[X+1][Y].owner = ENEMY;
		Cache cache;
		CHECK(prepare(f, cache, true));
		for (int i = 1; i < 4; ++i) {
			const int x = X + steps[i].x, y = Y + steps[i].y;
			f.grid[x][y].closed = true;
			cache.ground()[x * NY + y] |= Cache::Listed;
		}
		CHECK(compare(f, &cache, true));
		CHECK(!f.grid[X+1][Y].open && f.grid[X+1][Y-1].open && f.m_openList.count == 1);
	}
	for (int mode = 0; mode < 3; ++mode) {
		Pathfinder f = {};
		f.isHuman = f.s_useFixedPathfinding = true;
		f.radius = 1;
		f.grid[X+1][Y+1].flags = PathfindCell::UNIT_PRESENT_FIXED;
		f.grid[X+1][Y+1].owner = ENEMY;
		Cache cache;
		cache.setBlockRays(true);
		CHECK(prepare(f, cache, true));
		if (mode == 1) f.m_logicalExtent.hi.x = X;
		if (mode == 2) f.m_logicalExtent.lo.y = Y;
		const PathfindLaneCounts before = pilot.counts;
		CHECK(compare(f, &cache, true, X, Y, 2, 0));
		CHECK(pilot.counts.parents == before.parents + 1);
		if (mode) CHECK(pilot.counts.inserts == before.inserts && pilot.counts.tails == before.tails);
	}
	return true;
}

static bool navExpansions()
{
#if RTS_ZEROHOUR
	TestLanes &pilot = pathfindLanes();
	CHECK(!pilot.nav && !pilot.counts.navParents);
	const bool lanes = pilot.enabled;
	pilot.nav = useProductionCosts = true;
	// With a cold unmarked ray, each possible mask is independent of the
	// goal. Include missing parent info and the zero-step layer transition.
	for (int incoming = -1; incoming <= 9; ++incoming)
	for (int mask = 0; mask < 256; ++mask) {
		Pathfinder f = {};
		f.s_useFixedPathfinding = f.m_zoneManager.unmarked = true;
		f.radius = 1 + (mask & 1);
		f.grid[X][Y].cost = 65530;
		f.locomotorSet.clearSurface = true;
		pilot.enabled = (mask & 2) != 0;
		PathfindCell prev = {};
		if (incoming >= 0) {
			prev.x = X - (incoming < 8 ? steps[incoming].x : 0);
			prev.y = Y - (incoming < 8 ? steps[incoming].y : 0);
			prev.closed = incoming != 9;
			f.grid[X][Y].previous = &prev;
		}
		Cache cache;
		CHECK(prepare(f, cache, true));
		for (int i = 0; i < 8; ++i) {
			if (!(mask & (1 << i))) continue;
			const int x = X + steps[i].x, y = Y + steps[i].y;
			cache.ground()[x * NY + y] |= Cache::Listed;
			f.grid[x][y].closed = true;
		}
		const auto before = pilot.counts;
		CHECK(compare(f, &cache, true, X, Y, 3, -2));
		CHECK(pilot.counts.navInserts == before.navInserts + (incoming == 9 ? 0 : f.m_openList.count));
		CHECK(pilot.counts.navComplete == before.navComplete + (incoming != 9 && (mask & 15) != 15));
	}
	// Interrupt the prefix at each direction. In particular a failed
	// allocation must stop immediately, with no retry in the generic loop.
	for (int mode = 0; mode < 7; ++mode)
	for (int i = 0; i < 8; ++i) {
		Pathfinder f = {};
		f.s_useFixedPathfinding = true;
		f.m_zoneManager.unmarked = mode != 5;
		f.locomotorSet.clearSurface = mode != 6;
		f.radius = 1;
		f.grid[X][Y].cost = mode == 5 ? 65535 : 64520;
		PathfindCell &cell = f.grid[X + steps[i].x][Y + steps[i].y];
		cell.fail = mode == 0;
		cell.allocated = mode == 1;
		cell.invalid = mode == 2;
		if (cell.invalid) cell.type = PathfindCell::CELL_IMPASSABLE;
		cell.pinched = mode == 3;
		cell.open = mode == 4;
		Cache cache;
		cache.setBlockRays(mode == 5);
		CHECK(prepare(f, cache, true));
		const auto before = pilot.counts;
		CHECK(compare(f, &cache, true, X, Y, 3, 0));
		if (mode < 5)
			CHECK(pilot.counts.navInserts == before.navInserts + i);
		if (mode == 6) CHECK(pilot.counts.navParents == before.navParents);
		if (mode == 0) CHECK(f.m_openList.count == i);
	}
	CHECK(pilot.counts.navParents && pilot.counts.navComplete && pilot.counts.navInserts);
	pilot.nav = useProductionCosts = false;
	pilot.enabled = lanes;
#endif
	return true;
}

static bool freeOrder()
{
	PathfindFreeOrder<32> order = {};
	unsigned stack[32];
	order.recording = true;
	CHECK(!order.ahead(0) && !order.ahead(8) && !order.ahead(33));
	for (unsigned n = 0; n < 32; ++n) {
		stack[n] = (n * 13) % 32;
		order.remember(n + 1, stack[n]);
	}
	for (unsigned pass = 0; pass < 16; ++pass) {
		const unsigned base = pass % 10;
		for (unsigned n = 32; n > base; --n) {
			const unsigned left = n - 1;
			CHECK(order.ahead(left) == (left >= 8 ? stack[left - 8] + 1 : 0));
		}
		for (unsigned n = base; n < 32; ++n) {
			stack[n] = (n * 7 + pass) % 32;
			order.remember(n + 1, stack[n]);
		}
	}
	order.reset();
	CHECK(!order.recording && !order.reading && !order.counts);
	for (unsigned n = 0; n <= 32; ++n) CHECK(!order.ahead(n));
	return true;
}

static bool routeStack()
{
	struct Record { Record *next; } pool[32], *held[32];
	PathfindFreeOrder<32> order = {};
	PathfindLaneCounts stats = {};
	Record *head = pool;
	for (unsigned i = 0; i < 32; ++i)
		pool[i].next = i == 31 ? nullptr : pool + i + 1;

	order.reset(true);
	CHECK(order.recording && !order.reading && order.stack);
	order.counts = &stats;
	unsigned freeCount = 32, advances = 0;
	// Drain all or part of the pool, alternating linked and indexed
	// claims. Return the exact same records in a different order.
	for (unsigned pass = 0; pass < 32; ++pass) {
		unsigned used = 0;
		CHECK(!rts::TryRestoreBoundedFreeCount(32, freeCount));
		while (freeCount > pass) {
			CHECK(head && rts::TryConsumeBoundedFreeCount(32, freeCount));
			Record *claimed = head;
			if (!pass) CHECK(claimed == pool + used);
			order.reading = (pass + freeCount) % 3 != 2;
			const bool advanced = order.advance(freeCount, pool, head);
			CHECK(advanced == (order.reading && freeCount != 0));
			if (!advanced) head = claimed->next;
			else ++advances;
			CHECK(head == claimed->next);
			claimed->next = nullptr;
			held[used++] = claimed;
		}
		if (!pass) CHECK(!head && !rts::TryConsumeBoundedFreeCount(32, freeCount));
		order.reading = false;
		while (used) {
			const unsigned pick = (13 * freeCount + pass) % used;
			Record *released = held[pick];
			held[pick] = held[--used];
			CHECK(rts::TryRestoreBoundedFreeCount(32, freeCount));
			released->next = head;
			head = released;
			order.remember(freeCount, static_cast<unsigned>(released - pool));
		}
		Record *link = head;
		for (unsigned n = freeCount; n; --n) {
			CHECK(link && order.slots[n - 1] == static_cast<unsigned>(link - pool) + 1);
			link = link->next;
		}
		CHECK(!link);
	}
	CHECK(advances && stats.stackAdvances == advances && !stats.stackMismatches);

	// An unexpected head disables the indexed path even when the next
	// claim matches. A late prefetch hint cannot activate an unseeded pool.
	order.reading = true;
	Record *unexpected = head->next;
	CHECK(!order.advance(31, pool, unexpected) && unexpected == head->next);
	CHECK(!order.stack && stats.stackMismatches == 1);
	CHECK(!order.advance(31, pool, head));
	order.reset();
	CHECK(!order.stack && !order.reading && !order.recording && !order.counts);
	order.recording = order.reading = true;
	order.remember(32, 0);
	order.remember(31, 1);
	head = pool;
	CHECK(!order.advance(31, pool, head) && head == pool);
	order.reset(true);
	order.reading = true;
	CHECK(order.advance(31, pool, head) && head == pool + 1);
	order.slots[29] = 0;
	CHECK(!order.advance(30, pool, head) && head == pool + 1 && !order.stack);
	order.reset(true);
	order.reading = true;
	order.remember(33, 0);
	head = pool;
	CHECK(!order.advance(31, pool, head) && head == pool && !order.stack);
	return true;
}

// Use the live parent links and a stable (total, insertion order) minimum
// across expansions. OpenListInsertionTest exercises the corresponding
// intrusive lists, including reopen holes during the final drain.
static bool frontierExpansions()
{
#if RTS_ZEROHOUR
	TestLanes &pilot = pathfindLanes();
	for (int frontier = 0; frontier <= 1; ++frontier) {
		pilot.frontier = frontier != 0;
		pilot.nav = useProductionCosts = true;
		const auto before = pilot.counts;
		Pathfinder ref = {}, fast = {};
		Cache plain, cache;
		plain.activate(NX - 1, NY - 1);
		CHECK(plain.isActive());
		const auto initialize = [](Pathfinder &f) {
			f.radius = 1;
			f.s_useFixedPathfinding = f.locomotorSet.clearSurface = true;
			f.bind(X, Y, 3, 0);
			f.m_logicalExtent = f.m_extent;
			// Keep the goal blocked to force repeated expansions. The
			// first ray must rekey its first step and reopen its second.
			f.goalCell->allocated = f.goalCell->invalid = true;
			f.goalCell->type = PathfindCell::CELL_IMPASSABLE;
			PathfindCell &bridge = f.elevated[0];
			bridge.x = X;
			bridge.y = Y;
			bridge.layer = LAYER_LAST;
			bridge.closed = true;
			f.checkChangeLayers(&bridge);
			f.parentCell->removeFromOpenList(f.m_openList);
			f.parentCell->closed = true;
			auto &first = f.grid[X+1][Y], &second = f.grid[X+2][Y];
			first.cost = second.cost = 400;
			first.total = second.total = 500;
			first.putOnSortedOpenList(f.m_openList);
			second.closed = true;
			f.grid[X][Y-2].putOnSortedOpenList(f.m_openList);
			f.grid[X-2][Y].putOnSortedOpenList(f.m_openList);
		};
		initialize(ref);
		initialize(fast);
		CHECK(fast.parentCell->getParentCell() == &fast.elevated[0] && fast.parentCell->allocated);
		cache.activate(NX - 1, NY - 1);
		cache.prepareGround(fast.m_map, fast.m_zoneManager, LAYER_GROUND, fast.radius, false, true);
		CHECK(cache.ground() && cache.exactZones());
		const auto pop = [](Pathfinder &f) -> PathfindCell * {
			PathfindCell *head = NULL;
			for (auto &row : f.grid) for (auto &c : row)
				if (c.open && (!head || c.total < head->total ||
					(c.total == head->total && c.ticket < head->ticket)))
					head = &c;
			if (head) {
				head->open = false;
				head->closed = true;
			}
			return head;
		};
		for (unsigned n = 0; n < 24; ++n) {
			Trace a = {}, b = {};
			ref.callbacks = &a;
			fast.callbacks = &b;
			ref.m_openList.count = fast.m_openList.count = 0;
			ref.m_closedList.count = fast.m_closedList.count = 0;
			CHECK(ref.plain(&plain) == fast.fast(&cache));
			CHECK(sameTrace(a, b) && sameTrace(ref.m_openList, fast.m_openList));
			CHECK(sameTrace(ref.m_closedList, fast.m_closedList));
			if (!n) {
				CHECK(fast.m_openList.count && fast.m_openList.id[0] == -fast.grid[X+1][Y].id());
				CHECK(fast.m_closedList.count && fast.m_closedList.id[0] == -fast.grid[X+2][Y].id());
			}
			for (int x = 0; x < NX; ++x) for (int y = 0; y < NY; ++y) {
				const auto &r = ref.grid[x][y], &f = fast.grid[x][y];
				CHECK(sameCell(r, f) && r.ticket == f.ticket);
				CHECK((f.previous ? f.previous->id() : 0) == f.parent);
				CHECK(plain.get(x, y) == cache.get(x, y));
			}
			ref.parentCell = pop(ref);
			fast.parentCell = pop(fast);
			CHECK(ref.parentCell && fast.parentCell && ref.parentCell->id() == fast.parentCell->id());
			if (!n) CHECK(fast.parentCell == &fast.grid[X][Y-2]);
		}
		CHECK(pilot.counts.navInserts > before.navInserts);
		CHECK((pilot.counts.frontierDirect > before.frontierDirect) == pilot.frontier);
		pilot.nav = pilot.frontier = useProductionCosts = false;
	}
#endif
	return true;
}

static bool rayLaneOverrides()
{
#if RTS_ZEROHOUR
	const char *names[] = { "RTS_ROUTE_ARC_STOP", "RTS_ROUTE_SUFFIX", "RTS_RAY_STEP",
		"RTS_ROUTE_ACCEL", "RTS_ROUTE_FAST", "RTS_ROUTE_CURSOR" };
	const char *values[] = { nullptr, "1", "0", "", "11" };
	for (int local = 0; local <= 1; ++local)
	for (int pattern = 0; pattern < 15625; ++pattern) { // 5^6
		int setting[6], value = pattern;
		for (int i = 0; i < 6; ++i, value /= 5) setting[i] = value % 5;
		const auto read = [&](const char *name) {
			for (int i = 0; i < 6; ++i)
				if (!strcmp(name, names[i])) return values[setting[i]];
			std::abort();
		};
		TestLanes o = {};
		o.local = local != 0;
		selectPathfindRayLanes(o,
			[&](const char *name) { return read(name) && !strcmp(read(name), "1"); },
			[&](const char *name) { return !read(name); });
		// Each explicit veto removes only the requests downstream of it.
		CHECK(o.arcStop == (local && setting[0] == 1));
		CHECK(o.suffix == (local && setting[0] <= 1 && setting[1] == 1));
		CHECK(o.rayStep == (setting[2] == 1));
		CHECK(o.accel == (local && setting[0] <= 1 && setting[1] <= 1 && setting[2] <= 1 && setting[3] == 1));
		CHECK(o.fast == (local && setting[0] <= 1 && setting[1] <= 1 && setting[4] == 1));
		CHECK(o.cursor == (o.accel && setting[5] == 1));
	}
#endif
	return true;
}

static bool dryLaneDefaults()
{
#if RTS_ZEROHOUR
	const char *names[] = { "RTS_ROUTE_DRY", "RTS_ROUTE_FLOOR", "RTS_ROUTE_SIDES",
		"RTS_ROUTE_FRONT", "RTS_ROUTE_FUSED", "RTS_ROUTE_LISTED" };
	const char *values[] = { nullptr, "1", "0", "", "11" };
	for (int native = 0; native <= 1; ++native)
	for (int mode = 0; mode < 7; ++mode)
	for (int pattern = 0; pattern < 15625; ++pattern) { // 5^6
		int setting[6], value = pattern;
		for (int i = 0; i < 6; ++i, value /= 5) setting[i] = value % 5;
		const auto read = [&](const char *name) {
			for (int i = 0; i < 6; ++i)
				if (!strcmp(name, names[i])) return values[setting[i]];
			std::abort();
		};
		TestLanes o = {};
		o.local = mode != 1;
		o.routeHead = mode == 2;
		o.routeHeads = mode == 3;
		o.routeWindow = mode == 4;
		o.routeInsert = mode == 5;
		o.routeProof = mode == 6;
		selectPathfindDryLanes(o, native != 0,
			[&](const char *name) { return read(name) && !strcmp(read(name), "1"); },
			[&](const char *name) { return !read(name); });
		bool eligible = mode == 0;
		const bool selected[] = { o.routeDry, o.routeFloor, o.routeSides };
		for (int i = 0; i < 3; ++i) {
			eligible = eligible && (setting[i] == 1 || (!setting[i] && native));
			CHECK(selected[i] == eligible);
		}
		CHECK(o.routeFront == (eligible && setting[3] == 1));
		CHECK(o.routeFused == (eligible && setting[4] == 1));
		CHECK(o.routeListed == (eligible && setting[5] == 1));
	}
#endif
	return true;
}

static bool laneDefaults()
{
#if RTS_ZEROHOUR
	const char *names[] = { "RTS_SIM_LANES", "RTS_SEARCH_STREAM", "RTS_NAV_STREAM",
		"RTS_FRONTIER_STREAM", "RTS_ROUTE_PAGE", "RTS_ROUTE_EXTEND", "RTS_ROUTE_LOCAL",
		"RTS_ROUTE_MARKED", "RTS_ROUTE_ARCS", "RTS_ROUTE_PROOF", "RTS_ROUTE_TERMINAL",
		"RTS_ROUTE_EARLY_SUMMARY" };
	// 0 is explicit off/invalid, 1 is explicit on, 2 is omitted.
	for (int native = 0; native <= 1; ++native)
	for (int pattern = 0; pattern < 531441; ++pattern) { // 3^12
		int settings[12], value = pattern;
		for (int i = 0; i < 12; ++i, value /= 3) settings[i] = value % 3;
		const auto option = [&](const char *name) {
			for (int i = 0; i < 12; ++i)
				if (!strcmp(name, names[i])) return settings[i];
			std::abort();
		};
		TestLanes o = {};
		selectPathfindLanes(o,
			[&](const char *name) { return option(name) == 1 || (native && option(name) == 2); },
			[&](const char *name) { return option(name) == 2; });
		CHECK(o.enabled == (settings[0] == 1 || (native && settings[0] == 2)));
		// The chain ends at the first disabled prerequisite. Within the
		// remaining prefix the deepest request selects all its parents.
		int last = 0;
		for (int i = 1; i < 7 && settings[i]; ++i)
			if (native || settings[i] == 1) last = i;
		const bool flags[] = { o.stream, o.nav, o.frontier, o.route, o.extend, o.local };
		for (int i = 0; i < 6; ++i)
			CHECK(flags[i] == (i < last));
		CHECK(o.routeMarked == (last == 6 && (settings[7] == 1 || (native && settings[7] == 2)) &&
			settings[8] == 2 && settings[9] == 2));
		CHECK(o.routeTerminal == (o.routeMarked && settings[7] == 1 && settings[10] == 1));
		CHECK(o.earlySummary == (last == 6 && (settings[11] == 1 || (native && settings[11] == 2))));
	}
#endif
	return true;
}

#if RTS_ZEROHOUR
template<unsigned Stride>
static bool recordStorageWithStride()
{
	struct Record { Record *next; unsigned char bytes[Stride - sizeof(Record *)]; };
	typedef PathfindRecordStorage<Record> Storage;
	static_assert(sizeof(Record) == Stride, "Use the x64 production stride");
	// Exercise every starting alignment, including the observed +24.
	for (unsigned offset = 0; offset < 64; ++offset) {
		alignas(64) unsigned char raw[6 * 64] = {};
		unsigned char *owner = raw + offset;
		Record *records = Storage::construct(owner, 4);
		CHECK((reinterpret_cast<size_t>(records) & 63u) == 0);
		CHECK(reinterpret_cast<unsigned char *>(records) == raw + (offset ? 64 : 0));
		CHECK(reinterpret_cast<unsigned char *>(records + 4) <= owner + 4 * Stride + 63);
		for (int i = 0; i < 4; ++i)
			records[i].next = i == 3 ? nullptr : records + i + 1;
		Record *p = records;
		for (int i = 0; i < 4; ++i) {
			CHECK(p == records + i);
			p = p->next;
		}
		CHECK(!p);
	}
	unsigned char *firstOwner = nullptr, *nextOwner = nullptr;
	unsigned requested = 0;
	const auto allocate = [&](unsigned bytes) {
		requested = bytes;
		return new unsigned char[bytes];
	};
	CHECK(!Storage::tryAligned(0, firstOwner, allocate));
	CHECK(!Storage::tryAligned(UINT_MAX, firstOwner, allocate));
	CHECK(!requested && !firstOwner);
	Record *first = Storage::tryAligned(19, firstOwner, allocate);
	CHECK(first && firstOwner && requested == 19 * Stride + 63);
	first[18].next = first;
	// Failed replacements must leave the existing owner and array live.
	CHECK(!Storage::tryAligned(4, nextOwner, [](unsigned) -> unsigned char * { throw 3; }));
	CHECK(!Storage::tryAligned(4, nextOwner, [](unsigned) -> unsigned char * { return nullptr; }));
	CHECK(!nextOwner && first[18].next == first);
	Record *replacement = Storage::tryAligned(7, nextOwner, allocate);
	CHECK(replacement && nextOwner && nextOwner != firstOwner);
	Storage::release(first, firstOwner);
	replacement[6].next = replacement;
	CHECK(replacement[6].next == replacement);
	Storage::release(replacement, nextOwner);
	Storage::release(new Record[7], nullptr);
	Storage::release(nullptr, nullptr);
	return true;
}
#endif

static bool recordStorage()
{
#if RTS_ZEROHOUR
	return recordStorageWithStride<64>() && recordStorageWithStride<32>();
#else
	return true;
#endif
}

static bool routeSelections()
{
#if RTS_ZEROHOUR
	// Exercise the last valid byte of a one-cell margin and the padded
	// page read. Vary every other flag and leave the center unrelated.
	unsigned char tight[9], padded[12];
	unsigned char *a = tight + 4, *b = padded + 5;
	for (unsigned listed = 0; listed < 256; ++listed)
	for (unsigned ray = 0; ray < 256; ++ray) {
		*a = *b = static_cast<unsigned char>(listed + ray);
		padded[3] = 255;
		padded[7] = 127;
		padded[11] = 5;
		for (int i = 0; i < 8; ++i) {
			const unsigned flags = ((listed + 31u*ray + i) & 0xfau) |
				((listed >> i) & 1u) | (((ray >> i) & 1u) << 2);
			a[steps[i].x*3 + steps[i].y] = b[steps[i].x*4 + steps[i].y] =
				static_cast<unsigned char>(flags);
		}
		const auto small = PathfindRoutePage::Ring::read<3>(a, 3);
		const auto full = PathfindRoutePage::Ring::read<4>(b, 4);
		CHECK(small.mayRay() == !Cache::rejectsFirstStep(a, 3) && full.mayRay() == small.mayRay());
		CHECK(full.unlisted() == small.unlisted());
		const auto &plan = PathfindRoutePage::select(full);
		CHECK(plan.mask == Cache::pendingNeighbors(a, 3) && plan.mask == (255u ^ listed));
		unsigned sequence = plan.order, expected = 0;
		for (int i = 0; i < 8; ++i) {
			if (listed & (1u << i)) continue;
			if (i >= 4 && (listed & (1u << (i-4))) && (listed & (1u << ((i-3)&3))))
				continue;
			CHECK((sequence & 15u) == 8u + i);
			sequence >>= 4;
			expected |= 1u << i;
		}
		CHECK(!sequence && plan.pending == expected);
		CHECK(full.settledSides() == !expected && small.settledSides() == !expected);
		CHECK(full.unlistedDiagonal() == !!(plan.mask & 0xf0u));
		CHECK(small.unlistedDiagonal() == full.unlistedDiagonal());
	}
#endif
	return true;
}

// The first page ray stops at pinched E. The next ray from NW crosses
// N, NE and then E. Compare the real callback, cache and queue mutations
// with an ordinary page before and after reopens and invalidation.
static bool routeCostSeeds()
{
#if RTS_ZEROHOUR
	enum { Unchanged, Reopen, WrapZero, WrapOne, AdmissionOnly, Invalidate,
		NoBlocks, OtherLayer, Footprint, LowPool };
	for (int pilot = 0; pilot < 2; ++pilot)
	for (int mode = Unchanged; mode <= LowPool; ++mode) {
		Pathfinder ref = {}, fast = {};
		Cache plain, cache;
		Cache::SpanCounts observations = {};
		cache.observeSpans(&observations);
		routeFree = mode == LowPool ? 7 : 8;
		const bool certified = mode != OtherLayer;
		const bool seed = certified && mode != NoBlocks && mode != Footprint;
		const bool wrap = mode == WrapZero || mode == WrapOne;
		const auto expand = [&](Pathfinder &f, Cache &line, bool proof) -> bool {
			f.bind(X, Y, 4, 0);
			f.m_logicalExtent = f.m_extent;
			f.s_useFixedPathfinding = f.locomotorSet.clearSurface = f.centerInCell = true;
			f.radius = 1;
			f.parentCell->open = true;
			f.parentCell->cost = wrap ? 65526 + (mode == WrapOne) : 360;
			f.goalCell->allocated = true;
			auto &east = f.grid[X+1][Y];
			east.closed = east.pinched = true;
			if (mode == OtherLayer) f.grid[X+3][Y+3].layer = LAYER_LAST;
			line.activate(NX-1, NY-1);
			CHECK(line.isActive());
			line.setBlockRays(mode != NoBlocks);
			if (mode == AdmissionOnly) line.get(X, Y+1) = 1;
			line.prepareGround(f.m_map, f.m_zoneManager, LAYER_GROUND, 1, true, true, X, Y, proof);
			CHECK(line.ground() && line.exactZones() && line.allMarked());
			CHECK(line.routeProofs() == (proof && certified));
			if (pilot) line.enableRaySteps();
			line.ground()[(X+1)*NY + Y] |= Cache::Listed;
			if (mode == Footprint) line.ground()[X*NY + Y+1] |= Cache::CheckFootprint;
			unsigned pending = 0;
			int count = 0;
			const unsigned n = PathfindRoutePage::run(f.m_map, f.m_openList,
				[&](int &, int &) { return f.parentCell->open ? f.parentCell : nullptr; },
				[&]() { f.parentCell->open = false; f.parentCell->closed = true; },
				f.goalCell, f.m_extent, f.m_logicalExtent, false, 2, line, count, nullptr, true,
				[&](PathfindCell *parent) { f.routeRay(parent, line); },
				[&](PathfindCell *, bool ranRay) {
					if (!ranRay) std::abort();
					f.skipDirectLine = true;
					return f.fast(&line, nullptr, pending);
				}, &pending, true);
			CHECK(n == 1 && count == 7 && pending == (mode == Footprint ? 0xfeu : 0u));
			return true;
		};
		CHECK(expand(ref, plain, false) && expand(fast, cache, true));
		CHECK(observations.costSeeds == (!seed ? 0u : wrap ? 4u : mode == AdmissionOnly ? 6u : 7u));
		CHECK(!cache.get(X+1,Y) && !cache.get(X,Y));
		CHECK(cache.get(X,Y+1) == (mode == AdmissionOnly ? 1u : seed && !wrap ? 370u : 0u));
		CHECK(cache.get(X+1,Y+1) == (seed ? fast.grid[X+1][Y+1].cost : 0u));
		const auto visit = [&](Pathfinder &f, Cache &line, PathfindRayCounts &counts) {
			auto &nw = f.grid[X-1][Y+1];
			nw.open = false;
			nw.closed = true;
			auto &north = f.grid[X][Y+1];
			if (mode == Reopen) {
				nw.cost = 350;
				line.invalidateCost(X-1,Y+1);
				north.open = false;
				north.closed = true;
			} else if (mode == Invalidate) {
				line.invalidateCost(X,Y+1);
			}
			s_capturedRays = &counts;
			f.routeRay(&nw, line);
			s_capturedRays = nullptr;
		};
		PathfindRayCounts expected = {}, actual = {};
		visit(ref, plain, expected);
		visit(fast, cache, actual);
		CHECK(expected.pinched == 1 && actual.pinched == 1);
		if (mode == Reopen) {
			CHECK(actual.reopened == 1 && actual.repriced == 1 && actual.live == expected.live);
			CHECK(!fast.grid[X][Y+1].getRouteStep() && !fast.grid[X+1][Y+1].getRouteStep());
		} else {
			const bool coldNorth = wrap || mode == AdmissionOnly || mode == Invalidate;
			CHECK(expected.unchanged == 2 && actual.unchanged == (!seed ? 2u : coldNorth ? 1u : 0u));
		}
		CHECK(plain.get(X,Y+1) == cache.get(X,Y+1) && plain.get(X+1,Y+1) == cache.get(X+1,Y+1));
		CHECK(sameTrace(ref.m_openList, fast.m_openList) && sameTrace(ref.m_closedList, fast.m_closedList));
		for (int x = 0; x < NX; ++x) for (int y = 0; y < NY; ++y) {
			const auto &r = ref.grid[x][y], &f = fast.grid[x][y];
			CHECK(sameCell(r, f) && r.ticket == f.ticket && r.allocated == f.allocated);
			CHECK(plain.ground()[x*NY+y] == cache.ground()[x*NY+y]);
		}
	}
	routeFree = 8;
#endif
	return true;
}

#if RTS_ZEROHOUR
struct RouteWindowProbe
{
	struct PathfindCellInfo { PathfindCellInfo *m_nextOpen; Trace *trace; int id; };
	struct Bucket { PathfindCellInfo *first; };
	struct Index { unsigned long long costs[1024]; };
	struct PathfindOpenDirectory {
		enum { noKey = 65536 };
		const Index *m_index;
		const Bucket *m_buckets;
	} m_directory;
	unsigned m_streamKey;
	static void prefetch(const PathfindCellInfo *info) {
		if (!info) std::abort();
		info->trace->add(info->id);
	}
	template<class Window>
#include "RouteWindow.inc"
};

static bool routeWindowHints()
{
	using Window = PathfindRoutePage::Window;
	using Probe = RouteWindowProbe;
	static Probe::Bucket buckets[65536] = {};
	Probe::Index index;
	// Outside the published word assume all masks are stale and leave
	// adjacent bucket heads null. Compare against an ordered scalar scan.
	memset(&index, 255, sizeof(index));
	Trace hints = {};
	Probe::PathfindCellInfo records[65] = {};
	for (int i = 0; i <= 64; ++i) records[i] = { nullptr, &hints, i };
	const unsigned bases[] = { 0, 64, 4032, 4096, 65472 };
	for (unsigned base : bases)
	for (unsigned low = 0; low < 64; ++low)
	for (int step = 1; step <= 65; step += 8) {
		Window window;
		Probe queue = { { &index, buckets }, base + low };
		auto &word = index.costs[base >> 6];
		word = 0;
		for (unsigned i = low; i < 64; i += step) {
			word |= 1ull << i;
			buckets[base + i].first = &records[i];
		}
		records[low].m_nextOpen = &records[64];
		hints.count = 0;
		queue.prefetchRouteWindow(window);
		CHECK(window.visits == 1 && window.ties == 1 && hints.id[0] == 64);
		int count = 0;
		for (int bit = int(low) + step; bit < 64 && count < Window::Width; bit += step) {
			++count;
			CHECK(hints.id[count] == bit);
		}
		CHECK(hints.count == count + 1 && window.heads == unsigned(count));
		records[low].m_nextOpen = nullptr;
		queue.prefetchRouteWindow(window);
		CHECK(hints.count == count + 1);
		for (unsigned i = low; i < 64; i += step) buckets[base + i].first = nullptr;
	}
	// Advancing inside the warmed range suppresses duplicate hints. At
	// its last key, refill from the live mask. A reprice below that key
	// must begin another range, ignoring every vacated bucket.
	Window rolling;
	Probe active = { { &index, buckets }, 0 };
	hints.count = 0;
	for (int i = 0; i <= 8; ++i) buckets[i].first = &records[i];
	index.costs[0] = 0x1ff;
	active.prefetchRouteWindow(rolling);
	CHECK(hints.count == 6 && hints.id[5] == 6);
	active.m_streamKey = 1;
	index.costs[0] = 0x1fe;
	active.prefetchRouteWindow(rolling);
	CHECK(hints.count == 6);
	active.m_streamKey = 6;
	index.costs[0] = 0x1c0;
	active.prefetchRouteWindow(rolling);
	CHECK(hints.count == 8 && hints.id[6] == 7 && hints.id[7] == 8);
	active.m_streamKey = 4;
	index.costs[0] = 0xd0;
	active.prefetchRouteWindow(rolling);
	CHECK(hints.count == 10 && hints.id[8] == 6 && hints.id[9] == 7);
	for (int i = 0; i <= 8; ++i) buckets[i].first = nullptr;

	// A lower key replaces the minimum. Empty and disabled streams must
	// not read even the directory root, and a refill must start cold.
	Window window;
	Probe queue = { { &index, buckets }, 65535 };
	hints.count = 0;
	buckets[65535].first = &records[63];
	index.costs[1023] = 1ull << 63;
	queue.prefetchRouteWindow(window);
	queue.m_streamKey = 0;
	buckets[0].first = &records[0];
	buckets[63].first = &records[63];
	index.costs[0] = 1ull | (1ull << 63);
	for (unsigned key = 65536; key <= 65537; ++key) {
		queue.prefetchRouteWindow(window);
		Probe empty = { { nullptr, nullptr }, key };
		empty.prefetchRouteWindow(window);
	}
	CHECK(window.visits == 3 && hints.count == 2 && hints.id[0] == 63 && hints.id[1] == 63);
	return true;
}
#endif

static bool routeExpansions()
{
#if RTS_ZEROHOUR
	TestLanes &pilot = pathfindLanes();
	pilot.frontier = pilot.nav = useProductionCosts = true;
	CHECK(routeWindowHints());
	CHECK(routeCostSeeds());

	// At this zone corner only the NE diagonal is marked. No cardinal
	// can start a ray, but the diagonal must still get its own price.
	// Check every incoming turn (including a layer change), a wrapping
	// cost and each failed allocation in a completely validated ring.
	struct Corner {
		enum { ZONE_BLOCK_SIZE = 10 };
		bool clipIsPassable(int x, int y) const { return x >= 10 && y >= 10; }
	};
	for (int proof = 0; proof <= 1; ++proof)
	for (int direct = 0; direct <= 1; ++direct)
	for (int moving = 0; moving <= 1; ++moving)
	for (int incoming = -1; incoming <= 8; ++incoming)
	for (int fail = 0; fail <= 8; ++fail) {
		Pathfinder f = {};
		f.bind(9, 9, -5, -4);
		f.m_logicalExtent = f.m_extent;
		f.goalCell->allocated = true;
		f.parentCell->open = true;
		f.parentCell->cost = 65530;
		if (incoming >= 0) {
			PathfindCell &prev = f.elevated[1];
			prev.allocated = true;
			prev.x = incoming == 8 ? 9 : 9 - steps[incoming].x;
			prev.y = incoming == 8 ? 9 : 9 - steps[incoming].y;
			f.parentCell->previous = &prev;
			if (proof && incoming < 8) f.parentCell->rememberRouteStep(incoming);
		}
		for (int i = 0; i < 8; ++i) {
			auto &c = f.grid[9 + steps[i].x][9 + steps[i].y];
			c.fail = i == fail;
			c.blocked = true;
		}
		Cache cache;
		cache.activate(NX-1, NY-1);
		// This ally affects the north edge of the ring, but every
		// possible center of its footprint is at least ten rows from
		// the search start. The production page must price it as clear.
		if (moving) {
			auto &ally = f.grid[9][11];
			ally.allocated = true;
			ally.flags = PathfindCell::UNIT_GOAL_OTHER_MOVING;
			ally.owner = ALLY;
			cache.prepareGround(f.m_map, Corner{}, LAYER_GROUND, 1, true, true, 9, 0, proof != 0);
		} else {
			cache.prepareGround(f.m_map, Corner{}, LAYER_GROUND, 1, true, true, 9, 9, proof != 0);
		}
		CHECK(cache.ground() && cache.exactZones() && !cache.allMarked());
		CHECK(cache.routeProofs() == (proof != 0));
		Cache::SpanCounts observed = {};
		cache.observeSpans(&observed);
		PathfindLaneCounts stats = {};
		int charged = 0;
		Trace allocated = {}, hints = {};
		unsigned resume = 0;
		routeAllocations = &allocated;
		routeHints = &hints;
		const unsigned n = PathfindRoutePage::run(f.m_map, f.m_openList,
			[&](int &, int &) -> PathfindCell * { return f.parentCell->open ? f.parentCell : NULL; },
			[&]() { f.parentCell->open = false; f.parentCell->closed = true; },
			f.goalCell, f.m_extent, f.m_logicalExtent, false, 2, cache, charged, &stats,
			true, [](PathfindCell *) { std::abort(); }, [](PathfindCell *, bool) -> int { std::abort(); },
			&resume, direct != 0);
		CHECK(!resume && stats.directParents == unsigned(direct) && stats.directInserts == unsigned(direct * fail));
		CHECK(!observed.costSeeds && observed.headingReads == unsigned(proof && incoming >= 0 && incoming < 8));
		routeAllocations = routeHints = NULL;
		CHECK(n == 1 && charged == fail && f.m_openList.count == fail);
		CHECK(stats.navComplete == static_cast<unsigned>(fail == 8) && stats.frontierDirect == static_cast<unsigned>(fail));
		CHECK(allocated.count == (fail < 8 ? fail + 1 : 8) && hints.count == allocated.count);
		for (int i = 0; i < 8; ++i) {
			auto &c = f.grid[9 + steps[i].x][9 + steps[i].y];
			CHECK(c.allocated == (i < fail) && c.open == (i < fail) && c.blocked == (i >= fail));
			CHECK(c.getRouteStep() == unsigned(proof && i < fail ? i + 1 : 0));
			CHECK(bool(cache.ground()[c.x * NY + c.y] & Cache::Listed) == (i < fail));
			if (i < allocated.count) CHECK(allocated.id[i] == c.id());
			if (i >= fail) continue;
			const auto price = static_cast<unsigned short>(c.costSoFar(f.parentCell) + (i == 4 ? 0 : 1000));
			CHECK(c.cost == price && c.total == static_cast<unsigned short>(price + c.costToGoal(f.goalCell)));
			CHECK(c.previous == f.parentCell && f.m_openList.id[i] == c.id() && hints.id[i] == c.total);
		}
	}

	const auto head = [](Pathfinder &f) -> PathfindCell * {
		PathfindCell *best = NULL;
		for (auto &row : f.grid) for (auto &c : row)
			if (c.open && (!best || c.total < best->total ||
				(c.total == best->total && c.ticket < best->ticket)))
				best = &c;
		return best;
	};
	const auto close = [&](Pathfinder &f, Trace &order) {
		f.parentCell = head(f);
		order.add(f.parentCell->id());
		f.parentCell->open = false;
		f.parentCell->closed = true;
	};

	// Replay the actual dry page through the ordinary expansion one pop
	// at a time. The sorter chooses the live minimum after every append,
	// including a 16-bit wrap that jumps ahead of an older queued head.
	struct DryTrace : Trace {
		Pathfinder *owner;
		decltype(head) *minimum;
		PathfindCell *peekDryHead(int &x, int &y, unsigned &base, unsigned &incoming) const {
			PathfindCell *cell = (*minimum)(*owner);
			if (cell) {
				x = cell->x;
				y = cell->y;
				base = cell->cost;
				incoming = cell->getRouteStep();
			}
			return cell;
		}
	};
	enum DryCase { DryMask, DryDenied, DryTail, DryStale, DryPinch, DryInvalid, DryBusy, DryBlocked,
		DryBlockedTail, DryRevoked, SideTerrain, SidePinch, SideMixed, SidePrefix, SideObstacle, SideOwned, SideRevoked,
		SideLive, SideLiveTail, SideLiveLayer,
		DryLow, DryRay, DryLayer, DryGoal, DryLogical, DryEdge, DryEmpty, DryMarked, DryInexact, DryProof };
	// Compare each opt-in against SIDES with the same incoming step.
	// All variants also run against the ordinary scalar loop below.
	struct DryTrial { bool sides, headed, front, fused; };
	const DryTrial trials[] = {
		{},
		{ true, false, false, false }, { true, false, false, true },
		{ true, true, false, false }, { true, true, false, true },
		{ true, true, true, false }, { true, true, true, true }
	};
	unsigned sideSteps[NX][NY] = {};
	unsigned char sideCounts[sizeof(PathfindLaneCounts)] = {};
	Trace sideHints = {};
	unsigned sideResume = 0;
	for (int floor = 0; floor <= 1; ++floor)
	for (int mode = DryMask; mode <= DryProof; ++mode)
	for (int listed = 0; listed <= floor; ++listed)
	for (int variant = 0; variant < (mode == DryMask || mode == SideLive ? 256 : mode == SideTerrain ? 16 :
		mode == DryDenied || mode == DryTail || mode == SidePinch ? 8 : 1); ++variant)
	for (const DryTrial &trial : trials) {
		if (!floor && trial.sides) continue;
		const bool sides = (mode >= SideTerrain && mode <= SideLiveLayer) ||
			(trial.sides && mode != DryPinch && mode != DryInvalid);
		if (sides && !floor) continue;
		Pathfinder ref = {}, fast = {};
		Cache plain, cache;
		const auto initialize = [&](Pathfinder &f, Cache &line) -> bool {
			f.radius = 1;
			f.s_useFixedPathfinding = f.locomotorSet.clearSurface = true;
			f.m_zoneManager.unmarked = mode != DryMarked;
			f.bind(X, Y, 4, 3);
			f.m_logicalExtent = f.m_extent;
			f.goalCell->allocated = true;
			line.activate(NX-1, NY-1);
			line.setBlockRays(floor != 0);
			if (floor && &f == &fast) line.requestFloor();
			PathfindCell &east = f.grid[X+1][Y];
			if (mode == DryTail) f.grid[X+steps[variant].x][Y+steps[variant].y].allocated = true;
			if (mode == DryPinch) east.pinched = true;
			if (mode == DryInvalid) {
				east.invalid = true;
				east.type = PathfindCell::CELL_IMPASSABLE;
			}
			if (mode == DryBlockedTail) f.grid[X-1][Y].allocated = true;
			if (mode == SideTerrain || mode == SideMixed || mode == SidePrefix) {
				// Invalid movement closes a side. A later footprint denial
				// keeps that side open, even across a handoff to the scalar loop.
				const int mask = mode == SideMixed ? 9 : mode == SidePrefix ? 2 : variant;
				for (int i = 0; i < 4; ++i) if (mask & (1 << i)) {
					auto &c = f.grid[X+steps[i].x][Y+steps[i].y];
					c.invalid = true;
					c.type = PathfindCell::CELL_IMPASSABLE;
				}
				if (mode == SideMixed || mode == SidePrefix) f.grid[X-1][Y].allocated = true;
			}
			if (mode == SidePinch) f.grid[X+steps[variant].x][Y+steps[variant].y].pinched = true;
			if (mode == SideObstacle) {
				east.invalid = true;
				east.type = PathfindCell::CELL_OBSTACLE;
			}
			if (mode == SideOwned) east.pinched = east.allocated = true;
			// Pre-activation members have no ray cost and no Listed bit.
			// Alternate live queues, including diagonals cut by both sides.
			if (mode == SideLive) {
				for (int i = 0; i < 8; ++i) if (variant & (1 << i)) {
					auto &cell = f.grid[X+steps[i].x][Y+steps[i].y];
					cell.cost = 725;
					cell.total = 1000;
					cell.blocked = true;
					if (i & 1) cell.putOnSortedOpenList(f.m_openList);
					else cell.closed = true;
				}
			}
			if (mode == SideLiveTail) {
				east.closed = true;
				f.grid[X-1][Y].allocated = true;
				f.grid[X][Y-1].invalid = true;
				f.grid[X][Y-1].type = PathfindCell::CELL_IMPASSABLE;
			}
			if (mode == SideLiveLayer) {
				auto &ne = f.grid[X+1][Y+1];
				ne.closed = true;
				ne.layer = LAYER_LAST;
			}
			if (mode == DryLogical) f.grid[X-1][Y].closed = true;
			if (mode == DryInexact) line.get(X+1, Y) = 1;
			if (mode == DryLayer) f.parentCell->layer = LAYER_LAST;
			if (trial.headed && mode != DryStale) {
				const unsigned direction = variant & 7u;
				auto &prev = f.elevated[1];
				prev.x = X - steps[direction].x;
				prev.y = Y - steps[direction].y;
				prev.allocated = true;
				f.parentCell->setParentCell(&prev);
				f.parentCell->rememberRouteStep(direction);
			}
			f.parentCell->cost = 64530;
			f.parentCell->putOnSortedOpenList(f.m_openList);
			f.grid[1][Y].total = 500;
			f.grid[1][Y].putOnSortedOpenList(f.m_openList);
			line.prepareGround(f.m_map, f.m_zoneManager, LAYER_GROUND, 1, false, true, X, Y, mode == DryProof);
			CHECK(line.ground() && line.exactZones() == (mode != DryInexact));
			CHECK(bool(line.floorMap()) == (floor && &f == &fast && mode != DryMarked));
			if (line.floorMap()) {
				CHECK(!line.floorMap()[X*NY+Y] && !line.floorMap()[1*NY+Y]);
				CHECK(!line.floorMap()[10*NY+Y] && !line.floorMap()[X*NY+10]);
				CHECK(!line.floorMap()[f.goalCell->x*NY+f.goalCell->y]);
			}
			line.ground()[X*NY + Y] |= Cache::Listed;
			if (mode == SideRevoked) line.invalidateCost(X+1, Y);
			if (mode == SideMixed || mode == SideLiveTail)
				line.ground()[X*NY+Y+1] |= Cache::CheckFootprint | Cache::Checked | Cache::Blocked;
			if (mode == DryBusy) line.ground()[(X+1)*NY+Y] |= Cache::CheckFootprint;
			if (mode == DryBlocked || mode == DryBlockedTail)
				line.ground()[(X+1)*NY+Y] |= Cache::CheckFootprint | Cache::Checked | Cache::Blocked;
			if (mode == DryBlocked || mode == DryBlockedTail || mode == DryInvalid) {
				// NE can be admitted only through E. A denied footprint still
				// permits it. An actual movement rejection does not.
				f.grid[X][Y+1].closed = true;
				line.ground()[X*NY+Y+1] |= Cache::Listed;
			}
			if (mode == DryRevoked) {
				line.invalidateCost(X+1, Y);
				east.closed = true;
				CHECK(!line.floorMap() || !line.floorMap()[(X+1)*NY+Y]);
			}
			for (int i = 0; i < 8; ++i) {
				auto &next = f.grid[X+steps[i].x][Y+steps[i].y];
				if (mode == SideLive && (variant & (1 << i))) {
					auto &entry = line.ground()[next.x*NY + next.y];
					CHECK(!(entry & Cache::Listed));
					if (next.closed) entry |= Cache::CheckFootprint | Cache::Checked | Cache::Blocked;
				}
				if (mode == DryMask && (variant & (1 << i))) {
					next.closed = true;
					line.ground()[next.x*NY + next.y] |= Cache::Listed;
				}
				if (mode == DryDenied && variant == i) next.fail = true;
			}
			if (mode == DryStale) f.parentCell->previous = &f.elevated[1];
			if (mode == DryRay) line.ground()[(X+1)*NY+Y] |= Cache::MayTakeRayStep;
			if (mode == DryGoal) f.goalCell = f.parentCell;
			if (mode == DryLogical) f.m_logicalExtent.lo.x = X;
			if (mode == DryEdge || mode == DryEmpty) f.parentCell->open = false;
			if (mode == DryEmpty) f.grid[1][Y].open = false;
			return true;
		};
		CHECK(initialize(ref, plain) && initialize(fast, cache));
		DryTrace open = {};
		static_cast<Trace &>(open) = fast.m_openList;
		open.owner = &fast;
		open.minimum = &head;
		Trace a = {}, b = {}, claimsA = {}, claimsB = {};
		PathfindLaneCounts stats;
		memset(&stats, 0, sizeof(stats));
		Trace hints = {};
		unsigned resume = 0;
		int charged = 0, expected = 0;
		const unsigned initial = mode == DryLow ? 7 : mode == DryMask ? 28 : 8;
		routeFree = initial;
		trackedFree = &routeFree;
		routeAllocations = &claimsB;
		routeHints = &hints;
		typeReads = fusedClaims = 0;
		// Also exercise the unprofiled path with every cold membership mask.
		const bool profile = mode != SideLive || trial.sides;
		const unsigned n = PathfindRoutePage::runDry(fast.m_map, open, [&]() { close(fast, b); },
			fast.goalCell, fast.m_extent, fast.m_logicalExtent, mode == DryLogical, 2, cache, charged,
			profile ? &stats : nullptr, resume,
			sides, trial.front, trial.fused, listed != 0);
		routeHints = NULL;
		CHECK(fusedClaims == unsigned(trial.fused && sides ? claimsB.count : 0));
		if (trial.sides && !trial.front && !trial.fused) {
			for (int x = 0; x < NX; ++x) for (int y = 0; y < NY; ++y)
				sideSteps[x][y] = fast.grid[x][y].routeStep;
			memcpy(sideCounts, &stats, sizeof(stats));
			sideResume = resume;
			sideHints = hints;
		} else if (trial.sides) {
			for (int x = 0; x < NX; ++x) for (int y = 0; y < NY; ++y)
				CHECK(sideSteps[x][y] == fast.grid[x][y].routeStep);
			CHECK(!memcmp(sideCounts, &stats, sizeof(stats)));
			CHECK(sideResume == resume && sameTrace(sideHints, hints));
		}
		if (mode == SideLive) CHECK(bool(resume) == (!listed && variant));
		if (floor && profile) {
			typedef PathfindLaneCounts Counts;
			CHECK((sides || !typeReads) && stats.floorPops == n && stats.floorInserts == unsigned(charged));
			unsigned long long stops = 0;
			for (auto value : stats.floorStops) stops += value;
			CHECK(stops == (mode < DryMarked ? 1u : 0u));
			CHECK(stats.floorDenied == unsigned(mode == DryDenied));
			CHECK(stats.floorBlocked == unsigned(mode == DryBlocked || mode == DryBlockedTail || mode == SideMixed ||
				(mode == SideLiveTail && listed)));
			if (mode == SideLive) {
				unsigned hits = 0, cuts = 0;
				for (int i = 0; i < 8; ++i) {
					const bool cut = i >= 4 && (variant & (1 << (i-4))) && (variant & (1 << ((i-3)&3)));
					cuts += cut;
					hits += !cut && (variant & (1 << i));
				}
				CHECK(stats.floorStopListed == unsigned(!listed && variant));
				CHECK(stats.floorListed == (listed ? hits : 0));
				CHECK(stats.floorStops[Counts::Uncertified] == unsigned(!listed && variant));
				if (listed) CHECK(stats.floorCuts == cuts && stats.navComplete == 1);
			}
			if (mode == SideLiveTail) {
				// E is already closed, N is blocked after movement, W needs
				// ordinary admission. Only N carries an open side into the suffix.
				CHECK(resume == (listed ? 0x2fcu : 255u));
				CHECK(stats.floorListed == unsigned(listed) && stats.floorStopListed == unsigned(!listed));
			}
			if (mode == SideLiveLayer)
				CHECK(resume == 0xff0u && !stats.floorListed && !stats.floorStopListed);
			if (mode == SideTerrain) {
				unsigned denied = 0, cuts = 0;
				for (int i = 0; i < 4; ++i) {
					const bool closed = (variant & (1 << i)) != 0;
					const bool cut = closed && (variant & (1 << ((i+1) & 3)));
					denied += closed;
					cuts += cut;
					CHECK(fast.grid[X+steps[i+4].x][Y+steps[i+4].y].open == !cut);
				}
				CHECK(!resume && stats.floorTerrain == denied && stats.floorCuts == cuts);
			}
			if (mode == SidePinch) {
				const auto &c = fast.grid[X+steps[variant].x][Y+steps[variant].y];
				CHECK(!resume && stats.floorPinched == 1 && c.open);
				CHECK(c.cost == static_cast<unsigned short>(64530 + (variant < 4 ? 10 : 14) + 24 + 1000));
			}
			if (mode == SideMixed) CHECK(stats.floorTerrain == 1 && resume == (0x200u | 0xfcu));
			// E succeeded, N failed movement, W requires scalar admission.
			// NE must remain reachable through the already committed E.
			if (mode == SidePrefix) CHECK(stats.floorTerrain == 1 && resume == (0x100u | 0xfcu));
			if (mode == SideOwned || mode == SideObstacle || mode == SideRevoked)
				CHECK(resume == 255 && stats.floorStops[Counts::Uncertified] == 1);
			if (mode == DryRevoked) {
				CHECK(stats.floorListed == unsigned(listed && sides));
				CHECK(stats.floorStopListed == unsigned(!listed && sides));
				CHECK(bool(resume) == !(listed && sides));
				CHECK(stats.floorStops[Counts::Uncertified] == unsigned(!(listed && sides)));
			}
			if (mode == DryTail || mode == DryPinch || mode == DryInvalid || mode == DryBlockedTail)
				CHECK(stats.floorStops[Counts::Uncertified] == 1);
			if (mode == DryStale) CHECK(stats.floorStops[Counts::Stale] == 1);
			if (mode == DryBusy) CHECK(stats.floorStops[Counts::Footprint] == 1);
			if (mode == DryGoal) CHECK(stats.floorStops[Counts::Goal] == 1);
			if (mode == DryLayer) CHECK(stats.floorStops[Counts::Layer] == 1);
			if (mode == DryLogical) CHECK(stats.floorStops[Counts::Logical] == 1);
			if (mode == DryEdge) CHECK(stats.floorStops[Counts::Edge] == 1);
			if (mode == DryEmpty) CHECK(stats.floorStops[Counts::Empty] == 1);
			if (mode == DryRay) CHECK(stats.floorStops[Counts::Ray] == 1);
			if (mode == DryLow) CHECK(stats.floorStops[Counts::Pool] == 1);
			if (mode == DryBlockedTail) CHECK(resume == (0x100u | 0xfcu));
		}
		fast.m_openList = open;
		if (profile) CHECK(n == stats.dryPops && n == stats.streamPops && n == stats.frontierCloses);
		CHECK((n == 0) == (mode >= DryLow));
		if (mode == DryMask && !variant) CHECK(n > 1 && stats.dryHeadings > 0);
		if (mode == DryDenied) CHECK(claimsB.count == variant+1 && charged == variant && !resume);
		if (mode == DryTail) {
			const unsigned done = (1u << variant) - 1u;
			CHECK(resume == (floor ? ((255u ^ done) | ((done & 15u) << 8)) : 255u));
		}
		if (mode == DryStale) CHECK(resume == 255);
		if (resume) {
			fast.skipDirectLine = true;
			charged += fast.fast(&cache, NULL, resume);
		}
		if (mode == DryBlocked || mode == DryBlockedTail) CHECK(fast.grid[X+1][Y+1].open);
		if (mode == DryInvalid) CHECK(!fast.grid[X+1][Y+1].open);
		if (mode == SideMixed || mode == SideLiveTail) CHECK(fast.grid[X+1][Y+1].open && !fast.grid[X+1][Y-1].open);
		if (mode == SidePrefix) CHECK(fast.grid[X+1][Y+1].open && !fast.grid[X][Y+1].open);
		const unsigned remaining = routeFree;
		routeFree = initial;
		routeAllocations = &claimsA;
		for (unsigned i = 0; i < n; ++i) {
			CHECK(head(ref) && head(ref) != ref.goalCell);
			close(ref, a);
			expected += ref.fast(&plain);
		}
		routeAllocations = NULL;
		trackedFree = NULL;
		CHECK(remaining == routeFree && charged == expected && sameTrace(a, b) && sameTrace(claimsA, claimsB));
		CHECK(sameTrace(ref.m_openList, fast.m_openList) && sameTrace(ref.m_closedList, fast.m_closedList));
		for (int x = 0; x < NX; ++x) for (int y = 0; y < NY; ++y) {
			const auto &r = ref.grid[x][y], &f = fast.grid[x][y];
			CHECK(sameCell(r, f) && r.ticket == f.ticket && r.allocated == f.allocated);
			CHECK(plain.ground()[x*NY+y] == cache.ground()[x*NY+y]);
		}
	}

	// Only the optional byte map may fail. A boundary parent, a bridge
	// transition and fallback ray writes do not publish ordinary Listed
	// bits, so each must revoke the corresponding certificate instead.
	enum FloorCase { NoBlocks, NoFloorMemory, Boundary, Transition, Fallback };
	for (int mode = NoBlocks; mode <= Fallback; ++mode) {
		Pathfinder f = {};
		f.radius = 1;
		f.s_useFixedPathfinding = f.locomotorSet.clearSurface = true;
		f.m_zoneManager.unmarked = true;
		f.bind(1, Y, 4, 0);
		f.m_logicalExtent = f.m_extent;
		f.parentCell->closed = f.goalCell->allocated = true;
		Cache line;
		line.activate(NX-1, NY-1);
		line.setBlockRays(mode != NoBlocks);
		line.requestFloor();
		if (mode == NoFloorMemory) failOn = attempts + 2;
		line.prepareGround(f.m_map, f.m_zoneManager, LAYER_GROUND, 1, false, true, 1, Y);
		failOn = 0;
		CHECK(line.ground() && line.exactZones());
		CHECK(bool(line.floorMap()) == (mode >= Boundary));
		if (!line.floorMap()) continue;
		const int index = 2*NY+Y;
		CHECK(line.floorMap()[index]);
		line.revokeFloor(-1, Y);
		line.revokeFloor(2, NY);
		line.beforeLayerChange(f.parentCell, LAYER_INVALID);
		CHECK(line.floorMap()[index]);
		if (mode == Boundary) {
			f.skipDirectLine = true;
			CHECK(f.fast(&line) > 0 && f.grid[2][Y].open);
		} else if (mode == Transition) {
			PathfindCell &bridge = f.elevated[0];
			bridge.x = 2;
			bridge.y = Y;
			bridge.layer = LAYER_LAST;
			bridge.closed = true;
			line.beforeLayerChange(&bridge, LAYER_INVALID);
			f.checkChangeLayers(&bridge);
			CHECK(f.grid[2][Y].open && f.grid[2][Y].previous == &bridge);
		} else {
			line.get(2, Y) = 56;
			line.invalidateCost(2, Y);
			CHECK(line.get(2, Y) == 1);
		}
		CHECK(!line.floorMap()[index] && !(line.ground()[index] & Cache::Listed));
		CHECK(line.floorMap()[3*NY+Y]);
	}

	// Offer the same four ordered heads once. The open-list fixture checks
	// the real directory adapter, including a tie and the 63/64 boundary.
	struct HeadTrace : Trace {
		PathfindCell *cells[4];
		Pathfinder *owner;
		decltype(head) *minimum;
		bool offered;
		unsigned gatherRouteHeads(PathfindRoutePage::Head *out, unsigned limit) {
			if (offered) std::abort(); // The first batch crossed the low-pool threshold.
			offered = true;
			if (limit != 4) std::abort();
			for (int i = 0; i < 4; ++i) {
				out[i].parent = cells[i];
				out[i].key = cells[i]->total;
				out[i].x = cells[i]->x;
				out[i].y = cells[i]->y;
			}
			return 4;
		}
		bool readRoutePredecessor(PathfindRoutePage::Head &h) const {
			h.previous = h.parent->getParentCell();
			return !h.previous || h.previous->hasInfo();
		}
		bool matchesRouteHead(const PathfindRoutePage::Head &h) const {
			return (*minimum)(*owner) == h.parent && h.parent->total == h.key;
		}
	};
	enum HeadCase { Overlap, FailedClaim, Wrapped, MarkedCorner, ColdInfo, StaleParent,
		NewMinimum, ChangedParent, Layer, Ray, Goal, FewFree, Proof, AllMarked };
	for (int mode = Overlap; mode <= AllMarked; ++mode)
	for (int mask = 0; mask < (mode == Overlap ? 256 : mode == FailedClaim ? 8 : 1); ++mask) {
		Pathfinder ref = {}, fast = {};
		Cache plain, cache;
		HeadTrace open = {};
		open.owner = &fast;
		open.minimum = &head;
		const auto advance = [&](Pathfinder &f, Trace &order) {
			close(f, order);
			if (order.count == 1 && mode == NewMinimum) f.grid[3][6].total = 17;
			if (order.count == 1 && mode == ChangedParent) f.grid[5][3].previous = nullptr;
		};
		const auto initialize = [&](Pathfinder &f, Cache &line) -> bool {
			f.bind(3, 3, 6, 6);
			f.m_logicalExtent = f.m_extent;
			f.goalCell->allocated = true;
			f.m_zoneManager.unmarked = mode != AllMarked;
			line.activate(NX-1, NY-1);
			line.prepareGround(f.m_map, f.m_zoneManager, LAYER_GROUND, 1, true, true, 3, 3, mode == Proof);
			CHECK(line.ground() && line.exactZones());
			for (int i = 0; i < 4; ++i) {
				auto &cell = f.grid[3 + 2*(i%2)][3 + 3*(i/2)];
				cell.cost = 32 + i;
				cell.total = 128 + i;
				cell.putOnSortedOpenList(f.m_openList);
				line.ground()[cell.x*NY+cell.y] |= Cache::Listed;
				if (&f == &fast) open.cells[i] = &cell;
			}
			PathfindCell &second = f.grid[5][3];
			second.previous = &f.elevated[1];
			second.previous->x = 4;
			second.previous->y = 2;
			second.previous->allocated = mode != StaleParent;
			if (mode == Overlap) {
				for (int i = 0; i < 8; ++i) if (mask & (1 << i)) {
					auto &cell = f.grid[5 + steps[i].x][3 + steps[i].y];
					cell.closed = true;
					line.ground()[cell.x*NY+cell.y] |= Cache::Listed;
				}
			}
			if (mode == FailedClaim) f.grid[3 + steps[mask].x][3 + steps[mask].y].fail = true;
			if (mode == Wrapped) f.grid[3][3].cost = 64550;
			if (mode == MarkedCorner) line.ground()[4*NY+4] |= Cache::MayTakeRayStep;
			if (mode == ColdInfo) f.grid[6][3].allocated = true;
			if (mode == Layer) second.layer = LAYER_LAST;
			if (mode == Ray) line.ground()[6*NY+3] |= Cache::MayTakeRayStep;
			if (mode == Goal) f.goalCell = &second;
			return true;
		};
		CHECK(initialize(ref, plain) && initialize(fast, cache));
		static_cast<Trace &>(open) = fast.m_openList;
		const unsigned initialFree = mode == FewFree ? 31 : 32;
		routeFree = initialFree;
		trackedFree = &routeFree;
		int charged = 0, expected = 0;
		Trace a = {}, b = {}, claimsA = {}, claimsB = {};
		PathfindLaneCounts stats = {}, reference = {};
		PathfindHeadCounts trace = {};
		routeAllocations = &claimsB;
		const unsigned n = PathfindRoutePage::runHeads(fast.m_map, open, [&]() { advance(fast, b); },
			fast.goalCell, fast.m_extent, fast.m_logicalExtent, false, 2, cache, charged, &stats, &trace);
		fast.m_openList = open;
		CHECK(n == (mode == Overlap ? 4u : mode >= FewFree ? 0u : 1u));
		CHECK(trace.committed == n && trace.grouped == (n > 1 ? n : 0u));
		if (mode == Overlap && !mask) CHECK(trace.trimmed && trace.batches == 1 && trace.staged == 4);
		if (mode == Wrapped || mode == MarkedCorner) CHECK(trace.keyStops && trace.staged == 1);
		if (mode == FailedClaim) CHECK(charged == mask && claimsB.count == mask + 1);
		CHECK(routeFree == initialFree - charged);
		// Resume both sides at the live frontier. An uncertain parent must
		// still be open and no successful sibling may be repeated.
		const auto finish = [&](Pathfinder &f, Cache &line, Trace &order, int &count, PathfindLaneCounts &s) {
			PathfindRoutePage::run(f.m_map, f.m_openList,
				[&](int &, int &) -> PathfindCell * { return order.count < 4 ? head(f) : nullptr; },
				[&]() { advance(f, order); }, f.goalCell, f.m_extent, f.m_logicalExtent, false, 2,
				line, count, &s, false, [](PathfindCell *) { std::abort(); },
				[](PathfindCell *, bool) -> int { std::abort(); });
		};
		finish(fast, cache, b, charged, stats);
		const unsigned remaining = routeFree;
		routeFree = initialFree;
		routeAllocations = &claimsA;
		finish(ref, plain, a, expected, reference);
		routeAllocations = nullptr;
		trackedFree = nullptr;
		CHECK(routeFree == remaining && remaining == initialFree - charged);
		CHECK(expected == charged && sameTrace(claimsA, claimsB) && sameTrace(a, b));
		CHECK(sameTrace(ref.m_openList, fast.m_openList) && stats.parents == reference.parents &&
			stats.diagonalCuts == reference.diagonalCuts && stats.navInserts == reference.navInserts);
		for (int x = 0; x < NX; ++x) for (int y = 0; y < NY; ++y) {
			const auto &r = ref.grid[x][y], &f = fast.grid[x][y];
			CHECK(sameCell(r, f) && r.ticket == f.ticket && r.allocated == f.allocated);
			CHECK(plain.ground()[x*NY+y] == cache.ground()[x*NY+y]);
		}
	}
	routeFree = 8;

	// Replay each burst one parent at a time through the normal expansion.
	// Include all masks, failures at each allocation, and cold handoffs.
	// When fewer than eight records remain the pilot must still preflight
	// before popping. With room, verify two consecutive commits and every
	// kind of live handoff, including a stale predecessor before insert 1.
	for (int indexed = 0; indexed <= 1; ++indexed)
	for (int window = 0; window <= 1; ++window)
	for (int pass = 0; pass < 3; ++pass)
	for (int mode = 0; mode <= 273; ++mode) {
		const bool burst = pass == 2 && mode == 0;
		const bool handoff = pass == 2 && ((mode >= 267 && mode <= 270) || mode == 272);
		if (pass == 2 && !burst && !handoff) continue;
		routeFree = pass == 1 ? 7 : 8;
		const auto initialize = [mode, burst](Pathfinder &f, Cache &cache) -> bool {
			f.radius = 1 + (mode & 1);
			f.s_useFixedPathfinding = f.locomotorSet.clearSurface = true;
			f.m_zoneManager.unmarked = mode != 265;
			if (burst) {
				f.bind(X, Y, 0, 0);
				f.m_logicalExtent = f.m_extent;
				cache.activate(NX-1, NY-1);
				cache.prepareGround(f.m_map, f.m_zoneManager, LAYER_GROUND, f.radius, false, true, X, Y, true);
				CHECK(cache.routeProofs());
			} else {
				CHECK(prepare(f, cache, true));
			}
			f.bind(X, Y, 4, 3);
			f.goalCell->allocated = true;
			f.parentCell->cost = 65530;
			f.parentCell->putOnSortedOpenList(f.m_openList);
			cache.ground()[X * NY + Y] |= Cache::Listed;
			// New keys must run ahead of this older, expensive boundary cell.
			f.grid[1][Y].total = 60000;
			f.grid[1][Y].putOnSortedOpenList(f.m_openList);
			for (int i = 0; i < 8; ++i) {
				const int x = X + steps[i].x, y = Y + steps[i].y;
				if (mode < 256 && (mode & (1 << i))) {
					f.grid[x][y].closed = true;
					cache.ground()[x * NY + y] |= Cache::Listed;
				}
				if (mode == 256 + i)
					f.grid[x][y].fail = true;
			}
			if (mode == 264) f.goalCell = f.parentCell;
			if (mode == 266) f.parentCell->layer = LAYER_LAST;
			if (mode == 267) f.grid[X+1][Y-1].allocated = true;
			if (mode == 268) f.grid[X+1][Y-1].type = PathfindCell::CELL_IMPASSABLE;
			if (mode == 269) f.grid[X+1][Y-1].pinched = true;
			if (mode == 270) f.parentCell->previous = &f.elevated[1];
			if (mode == 271) {
				f.isHuman = true;
				f.m_logicalExtent.lo.x = X;
			}
			if (mode == 272) cache.ground()[(X+1)*NY + Y-1] |= Cache::CheckFootprint;
			if (mode == 273) f.m_map[X] = f.grid[X-1]; // Same indices, different ground owner.
			return true;
		};
		Pathfinder ref = {}, fast = {};
		Cache plain, cache;
		CHECK(initialize(ref, plain) && initialize(fast, cache));
		Trace a = {}, b = {};
		int expected = 0, actual = 0;
		PathfindLaneCounts stats = {};
		Trace prepared = {}, ordinary = {}, hints = {};
		Cache::SpanCounts observed = {};
		cache.observeSpans(&observed);
		unsigned resume = 0;
		routeAllocations = &prepared;
		routeHints = &hints;
		const auto next = [&]() { return burst && b.count == 2 ? nullptr : head(fast); };
		unsigned peeks = 0;
		const unsigned n = PathfindRoutePage::dispatch(window != 0, indexed != 0, &stats, fast.m_map, fast.m_openList,
			[&](int &, int &) { return next(); },
			[&](int &x, int &y) {
				++peeks;
				auto *cell = next();
				if (cell) {
					x = cell->x;
					y = cell->y;
				}
				return cell;
			}, [&]() { close(fast, b); },
			fast.goalCell, fast.m_extent, fast.m_logicalExtent, fast.isHuman,
			fast.radius + 1, cache, actual, &stats, false, [](PathfindCell *) { std::abort(); },
			[&](PathfindCell *, bool ranRay) {
				if (!handoff || ranRay) std::abort();
				fast.skipDirectLine = true;
				return fast.fast(&cache, NULL, resume);
			}, pass ? &resume : NULL, pass != 0);
		CHECK(fast.m_openList.windowCalls == (window ? n : 0u));
		CHECK((peeks != 0) == (indexed != 0));
		CHECK(stats.headAccepted <= stats.headEligible);
		if (!indexed || (mode >= 264 && mode <= 266) || mode == 271 || mode == 273)
			CHECK(!stats.headEligible);
		if (mode < 256 && (mode & 15) == 15) {
			// The remaining boundary head is never consumed. Unlisted
			// diagonals count as a cut, without a callback or allocation.
			CHECK(n == 1 && !actual && !prepared.count && !resume);
			CHECK(stats.headEligible == unsigned(indexed) && stats.headAccepted == unsigned(indexed));
			CHECK(stats.diagonalCuts == unsigned(mode != 255));
		}
		routeHints = NULL;
		routeAllocations = &ordinary;
		CHECK((n == 0) == (mode >= 264 && !handoff));
		CHECK(resume == (handoff ? 255u : 0u) && stats.directTails == unsigned(handoff));
		CHECK(observed.headingReads == unsigned(burst) && !observed.costSeeds);
		if (burst) CHECK(n == 2 && stats.directParents == 2 && stats.directInserts == stats.navInserts);
		else if (handoff) CHECK(n == 1 && stats.directParents == 1 && stats.directInserts == (mode == 270 ? 0u : 7u));
		else CHECK(!stats.directParents && !stats.directInserts);
		CHECK(n == stats.streamPops && n == stats.frontierCloses);
		if (!mode) CHECK(n > 1);
		for (unsigned i = 0; i < n; ++i) {
			CHECK(head(ref) && head(ref) != ref.goalCell);
			close(ref, a);
			ref.checkChangeLayers(ref.parentCell);
			expected += ref.fast(&plain);
		}
		routeAllocations = NULL;
		CHECK(sameTrace(prepared, ordinary));
		CHECK(hints.count == (handoff ? int(stats.directInserts) : prepared.count));
		int charged = 0;
		for (int i = 0; i < hints.count; ++i) {
			const int id = prepared.id[i] - 1;
			CHECK(id >= 0 && id/100 < NX && id%100 < NY);
			const auto &cell = fast.grid[id/100][id%100];
			if (!cell.fail) {
				CHECK(hints.id[i] == cell.total);
				++charged;
			}
		}
		CHECK((handoff || charged == actual) && stats.navInserts == static_cast<unsigned>(charged));
		CHECK(stats.frontierDirect == stats.navInserts && stats.parents == n);
		CHECK(expected == actual && sameTrace(a, b));
		CHECK(sameTrace(ref.m_openList, fast.m_openList) && sameTrace(ref.m_closedList, fast.m_closedList));
		for (int x = 0; x < NX; ++x) for (int y = 0; y < NY; ++y) {
			const auto &r = ref.grid[x][y], &f = fast.grid[x][y];
			CHECK(sameCell(r, f) && r.ticket == f.ticket);
			CHECK(cache.ground()[x * NY + y] == plain.ground()[x * NY + y]);
			CHECK(cache.get(x, y) == plain.get(x, y));
		}
	}
	// Both heads have four listed sides. The first still has a marked
	// east step, so its ray must run and can replace the next minimum.
	// Only the newly repriced head is eligible for the idle pop.
	{
		Pathfinder f = {};
		Cache cache;
		f.radius = 1;
		f.m_zoneManager.unmarked = true;
		CHECK(prepare(f, cache, true) && cache.exactZones() && !cache.allMarked());
		f.bind(9, Y, 1, 0);
		auto &first = f.grid[9][Y], &second = f.grid[X][Y], &boundary = f.grid[1][Y];
		first.total = 10;
		second.total = 90;
		boundary.total = 80;
		first.putOnSortedOpenList(f.m_openList);
		second.putOnSortedOpenList(f.m_openList);
		boundary.putOnSortedOpenList(f.m_openList);
		const int centers[] = { first.x, second.x };
		for (int x : centers) {
			for (int i = 0; i < 4; ++i) {
				auto &side = f.grid[x + steps[i].x][Y + steps[i].y];
				side.closed = true;
				cache.ground()[side.x * NY + side.y] |= Cache::Listed;
			}
		}
		PathfindLaneCounts stats = {};
		Trace order = {};
		int charged = 0;
		unsigned rays = 0, pending = 0;
		const unsigned n = PathfindRoutePage::run<true>(f.m_map, f.m_openList,
			[&](int &x, int &y) {
				auto *cell = head(f);
				if (!cell) std::abort();
				x = cell->x;
				y = cell->y;
				return cell;
			}, [&]() { close(f, order); }, f.goalCell, f.m_extent, f.m_logicalExtent,
			false, 2, cache, charged, &stats, true, [&](PathfindCell *cell) {
				if (cell != &first || head(f) != &boundary) std::abort();
				++rays;
				second.removeFromOpenList(f.m_openList);
				second.total = 20;
				second.putOnSortedOpenList(f.m_openList);
			}, [](PathfindCell *, bool) -> int { std::abort(); }, &pending);
		CHECK(n == 2 && rays == 1 && !charged && !pending && head(f) == &boundary);
		CHECK(order.count == 2 && order.id[0] == first.id() && order.id[1] == second.id());
		CHECK(stats.headEligible == 1 && stats.headAccepted == 1 && stats.diagonalCuts == 2);
		CHECK(stats.parents == 2 && stats.frontierCloses == 2 && stats.streamPops == 2);
	}
	// An elevated parent must stay on the queue for checkChangeLayers.
	// Enter the ground route through that real transition. A marked ray
	// will then rekey the first cell and reopen the second before the
	// neighbor mask can be read, including when the latter needs a tail.
	for (int stream = 0; stream <= 1; ++stream)
	for (int block = 0; block <= 1; ++block)
	for (int mode = 0; mode < 12; ++mode) {
		routeFree = mode == 8 || mode == 9 ? 7 : 8;
		const auto initialize = [=](Pathfinder &f, Cache &cache) -> bool {
			f.radius = 1;
			f.locomotorSet.clearSurface = f.s_useFixedPathfinding = true;
			cache.setBlockRays(block != 0);
			CHECK(prepare(f, cache, true) && cache.allMarked() && cache.exactZones());
			f.bind(X, Y, 3, 0);
			f.goalCell->allocated = true;
			if (mode != 3) {
				f.goalCell->invalid = true;
				f.goalCell->type = PathfindCell::CELL_IMPASSABLE;
			}
			PathfindCell &bridge = f.elevated[0];
			bridge.x = X;
			bridge.y = Y;
			bridge.layer = LAYER_LAST;
			bridge.open = true;
			bridge.cost = mode == 4 ? 65530 : 0;
			return true;
		};
		const auto changeLayer = [mode](Pathfinder &f, Cache &cache) {
			PathfindCell &bridge = f.elevated[0];
			bridge.open = false;
			bridge.closed = true;
			f.checkChangeLayers(&bridge);
			cache.ground()[X * NY + Y] |= Cache::Listed;
			auto &first = f.grid[X+1][Y], &second = f.grid[X+2][Y];
			first.cost = second.cost = 400;
			first.total = second.total = 500;
			first.putOnSortedOpenList(f.m_openList);
			second.closed = true;
			if (mode == 1) f.grid[X-1][Y].pinched = true;
			if (mode == 2) f.grid[X-1][Y].fail = true;
			if (mode == 5) f.grid[X][Y+1].allocated = true;
			if (mode == 6) f.grid[X][Y-2].putOnSortedOpenList(f.m_openList);
			if (mode >= 7 && mode <= 9) f.grid[X+1][Y-1].allocated = true;
			if (mode == 9) f.grid[X-1][Y].fail = true;
			if (mode == 10) f.grid[X-1][Y+1].pinched = true;
			if (mode == 11) {
				// After the ray only N and NE remain. N is a clear insert.
				// The existing NE record must still be reached through N,
				// even though every side now has the Listed bit.
				f.grid[X+1][Y+1].allocated = true;
				for (int i = 2; i < 8; ++i) {
					if (i == 4) continue;
					const int x = X + steps[i].x, y = Y + steps[i].y;
					f.grid[x][y].closed = true;
					cache.ground()[x * NY + y] |= Cache::Listed;
				}
			}
			f.m_openList.count = f.m_closedList.count = 0;
		};
		Pathfinder ref = {}, fast = {};
		Cache plain, cache;
		CHECK(initialize(ref, plain) && initialize(fast, cache));
		Trace a = {}, b = {}, callsA = {}, callsB = {};
		ref.callbacks = &callsA;
		fast.callbacks = &callsB;
		int actual = 0, expected = 0;
		unsigned rays = 0, tails = 0, rayPending = 0;
		PathfindLaneCounts stats = {};
		const auto run = [&]() {
			return PathfindRoutePage::run(fast.m_map, fast.m_openList,
				[&](int &, int &) -> PathfindCell * {
					if (fast.elevated[0].open) return &fast.elevated[0];
					return b.count < 12 ? head(fast) : NULL;
				}, [&]() { close(fast, b); }, fast.goalCell, fast.m_extent, fast.m_logicalExtent,
				fast.isHuman, fast.radius + 1, cache, actual, &stats, true,
				[&](PathfindCell *parent) {
					++rays;
					fast.routeRay(parent, cache);
				}, [&](PathfindCell *, bool ranRay) {
					if (!ranRay) std::abort();
					++tails;
					fast.skipDirectLine = true;
					const int count = fast.fast(&cache, NULL, rayPending);
					fast.skipDirectLine = false;
					return count;
				}, stream ? &rayPending : NULL);
		};
		CHECK(!run() && !rays && !tails && fast.elevated[0].open);
		changeLayer(ref, plain);
		changeLayer(fast, cache);
		CHECK(head(fast) == fast.parentCell && fast.parentCell->previous == &fast.elevated[0]);
		Trace live = {}, ordinary = {};
		routeAllocations = &live;
		const unsigned n = run();
		routeAllocations = &ordinary;
		CHECK(n && rays == n && n == stats.streamPops && n == stats.frontierCloses);
		if (!block || mode == 1 || mode == 5) CHECK(tails == 1 && n == 1);
		if (block && !mode) CHECK(n > 1);
		if (mode >= 7) {
			CHECK(tails == 1 && n == 1);
			CHECK(bool(rayPending) == (stream && routeFree >= 8));
			if (mode == 11 && block) {
				CHECK(fast.grid[X+1][Y+1].open && actual == 1);
				if (stream) CHECK(rayPending == 0x12u && stats.navInserts == 1);
			}
		}
		if (!mode) {
			CHECK(fast.m_openList.count && fast.m_openList.id[0] == -fast.grid[X+1][Y].id());
			CHECK(fast.m_closedList.count && fast.m_closedList.id[0] == -fast.grid[X+2][Y].id());
		}
		for (unsigned i = 0; i < n; ++i) {
			CHECK(head(ref) && head(ref) != ref.goalCell);
			close(ref, a);
			ref.checkChangeLayers(ref.parentCell);
			expected += ref.fast(&plain);
		}
		routeAllocations = NULL;
		CHECK(sameTrace(live, ordinary));
		CHECK(actual == expected && sameTrace(a, b) && sameTrace(callsA, callsB));
		CHECK(sameTrace(ref.m_openList, fast.m_openList) && sameTrace(ref.m_closedList, fast.m_closedList));
		for (int x = 0; x < NX; ++x) for (int y = 0; y < NY; ++y) {
			const auto &r = ref.grid[x][y], &f = fast.grid[x][y];
			CHECK(sameCell(r, f) && r.ticket == f.ticket);
			CHECK(plain.get(x, y) == cache.get(x, y));
			CHECK(plain.ground()[x * NY + y] == cache.ground()[x * NY + y]);
		}
	}
	// Vary the membership mask *inside* the ray, then force the first
	// uncertain entry at each direction. Compare the committed page plus
	// its live suffix to one ordinary post-ray expansion. At x=9 the
	// marked east side borders an unmarked zone, so costs can differ
	// between adjacent directions even for the same wrapping parent.
	// Also commit without a ray on unmarked terrain, including a cold
	// cell at every possible suffix boundary and zero eligible sides.
	routeFree = 8;
	for (int indexed = 0; indexed <= 1; ++indexed)
	for (int unmarked = 0; unmarked <= 1; ++unmarked)
	for (unsigned listed = 0; listed < 256; ++listed)
	for (unsigned uncertain = 0; uncertain <= 8; ++uncertain) {
		const bool mixed = !unmarked && (listed & 2u) != 0;
		const int x = mixed ? 9 : X;
		auto init = [&](Pathfinder &f, Cache &c) -> bool {
			f.radius = 1;
			f.locomotorSet.clearSurface = f.s_useFixedPathfinding = true;
			f.m_zoneManager.unmarked = mixed || unmarked;
			c.setBlockRays(true);
			CHECK(prepare(f, c, true) && c.exactZones() && c.allMarked() != f.m_zoneManager.unmarked);
			f.bind(x, Y, -4, 3);
			f.goalCell->allocated = true;
			f.parentCell->open = true;
			f.skipDirectLine = !unmarked;
			return true;
		};
		auto afterRay = [&](Pathfinder &f, Cache &c) {
			f.parentCell->cost = 65530;
			for (unsigned i = 0; i < 8; ++i) {
				const int cx = x + steps[i].x, cy = Y + steps[i].y;
				if (listed & (1u << i)) {
					f.grid[cx][cy].closed = true;
					c.ground()[cx * NY + cy] |= Cache::Listed;
				} else if (i == uncertain) {
					f.grid[cx][cy].allocated = true;
				}
			}
		};
		Pathfinder ref = {}, fast = {};
		Cache plain, cache;
		CHECK(init(ref, plain) && init(fast, cache));
		if (unmarked) afterRay(fast, cache);
		PathfindLaneCounts stats = {};
		unsigned resumed = 0, rays = 0;
		int actual = 0;
		Trace a = {}, b = {}, ordinary = {}, live = {};
		routeAllocations = &live;
		const unsigned n = PathfindRoutePage::dispatch(false, indexed && !cache.allMarked(), &stats,
			fast.m_map, fast.m_openList,
			[&](int &, int &) -> PathfindCell * { return fast.parentCell->open ? fast.parentCell : NULL; },
			[&](int &cx, int &cy) -> PathfindCell * {
				cx = fast.parentCell->x;
				cy = fast.parentCell->y;
				return fast.parentCell->open ? fast.parentCell : NULL;
			},
			[&]() { close(fast, b); }, fast.goalCell, fast.m_extent, fast.m_logicalExtent,
			false, 2, cache, actual, &stats, true, [&](PathfindCell *) {
				++rays;
				afterRay(fast, cache);
			}, [&](PathfindCell *, bool ranRay) {
				if (ranRay != !unmarked) std::abort();
				fast.skipDirectLine = true;
				return fast.fast(&cache, NULL, resumed);
			}, &resumed, true);
		routeAllocations = &ordinary;
		close(ref, a);
		afterRay(ref, plain);
		const int expected = ref.fast(&plain);
		routeAllocations = NULL;
		CHECK(n == 1 && rays == unsigned(!unmarked) && expected == actual);
		CHECK(stats.headEligible == unsigned(indexed && unmarked));
		CHECK(stats.headAccepted == unsigned(indexed && unmarked && (listed & 15u) == 15u));
		unsigned pending = (~listed) & 15u;
		for (unsigned i = 4; i < 8; ++i) {
			const unsigned adjacent = (1u << (i - 4)) | (1u << ((i - 3) & 3));
			if (!(listed & (1u << i)) && (pending & adjacent)) pending |= 1u << i;
		}
		CHECK(resumed == ((pending & (1u << uncertain)) ? pending : 0u));
		CHECK(stats.directParents == unsigned(unmarked && pending));
		CHECK(stats.directTails == unsigned(unmarked && resumed));
		unsigned prefix = 0;
		for (unsigned i = 0; i < (resumed ? uncertain : 8); ++i)
			prefix += (pending >> i) & 1u;
		CHECK(stats.directInserts == (unmarked ? prefix : 0u));
		CHECK(sameTrace(a, b) && sameTrace(ordinary, live) && sameTrace(ref.m_openList, fast.m_openList));
		for (const auto &step : steps) {
			const int cx = x + step.x, cy = Y + step.y;
			CHECK(sameCell(ref.grid[cx][cy], fast.grid[cx][cy]));
			CHECK(ref.grid[cx][cy].ticket == fast.grid[cx][cy].ticket);
			CHECK(plain.ground()[cx * NY + cy] == cache.ground()[cx * NY + cy]);
		}
	}
	pilot.frontier = pilot.nav = useProductionCosts = false;
#endif
	return true;
}

static bool footprints()
{
	const PathfindCell::CellFlags flags[] = { PathfindCell::UNIT_GOAL, PathfindCell::UNIT_PRESENT_MOVING,
		PathfindCell::UNIT_PRESENT_FIXED, PathfindCell::UNIT_GOAL_OTHER_MOVING };
	for (int peaks = 0; peaks <= 1; ++peaks)
	for (int width = 2; width <= 5; ++width) {
		for (int x = 0; x < NX; ++x)
		for (int y = 0; y < NY; ++y) {
			Pathfinder f = {};
			f.s_useFixedPathfinding = f.skipDirectLine = true;
			f.radius = width / 2;
			f.centerInCell = width % 2 != 0;
			Cache cache;
			CHECK(prepare(f, cache, peaks != 0));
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
			CHECK(prepare(f, cache, peaks != 0));
			CHECK(compare(f, &cache, true) && f.reads == 0);
			CHECK(cache.ground()[(X + 1) * NY + Y] & Cache::Checked);
		}
	}
	return true;
}

static bool ordinaryFootprints()
{
#if RTS_ZEROHOUR
	// Exercise the actual activation gate with a goal in all eight
	// footprints. A non-streaming fallback still computes its goal flag.
	for (int route = 0; route <= 1; ++route) {
		Pathfinder f = {};
		f.s_useFixedPathfinding = f.skipDirectLine = f.centerInCell = true;
		f.route = route != 0;
		f.radius = 1;
		f.grid[X][Y].flags = PathfindCell::UNIT_GOAL;
		CHECK(f.activation(0) && f.footprintCalls == (route ? 0 : 8));
	}

	// The north neighbor is 9 or 10 cells from the start. Place the moving
	// unit on the last row it sees. No other center closer to the start
	// can see this unit. Compare costs, charges, ray and insertion order.
	const PathfindCell::CellFlags transient[] = {PathfindCell::UNIT_GOAL,
		PathfindCell::UNIT_PRESENT_MOVING, PathfindCell::UNIT_GOAL_OTHER_MOVING};
	for (int width = 2; width <= 5; ++width)
	for (int close = 0; close <= 1; ++close)
	for (int ray = 0; ray <= 1; ++ray)
	for (int exhaust = 0; exhaust <= 1; ++exhaust)
	for (const auto flags : transient)
	for (int fixed = 0; fixed <= 2; ++fixed) {
		Pathfinder f = {};
		f.s_useFixedPathfinding = true;
		f.skipDirectLine = !ray;
		f.radius = width / 2;
		f.centerInCell = width % 2 != 0;
		f.startCellNdx = { X, close };
		const int y = 10 + width - f.radius - 1;
		auto &unit = f.grid[X][y];
		unit.allocated = true;
		unit.flags = flags;
		unit.owner = ALLY;
		// At width two the target already owns a record. At larger
		// widths exercise failure before any subsequent neighbor.
		f.grid[X][10].fail = exhaust != 0;
		if (fixed) {
			auto &other = f.grid[X - 1][y];
			other.allocated = true;
			other.flags = PathfindCell::UNIT_PRESENT_FIXED;
			other.owner = fixed == 1 ? ALLY : ENEMY;
		}
		f.bind(X, 9, 0, 2);
		Cache cache;
		cache.activate(NX - 1, NY - 1);
		cache.prepareGround(f.m_map, f.m_zoneManager, LAYER_GROUND, f.radius, f.centerInCell,
			true, f.startCellNdx.x, f.startCellNdx.y);
		const bool penalty = close && flags != PathfindCell::UNIT_GOAL;
		CHECK(cache.ground() && bool(cache.ground()[X * NY + 10] & Cache::CheckFootprint) == (fixed || penalty));
		Trace calls = {};
		f.callbacks = &calls;
		CHECK(compare(f, &cache, true, X, 9, 0, 2));
		CHECK((calls.count > 0) == bool(ray));
		const auto &north = f.grid[X][10];
		CHECK(north.open == (fixed != 2 && (!exhaust || y == 10)));
		if (!ray && north.open)
			CHECK(north.cost == 10 + 42 * (penalty + (fixed == 1)));
	}
#endif
	return true;
}

static bool repeatedOccupants()
{
	// A 4x4 footprint may cover many cells belonging to one vehicle. The
	// sixth distinct ally is deliberately *not* deduplicated by the game.
	for (int mode = 0; mode < 6; ++mode) {
		Pathfinder f = {};
		f.bind(X, Y, 0, 0);
		TCheckMovementInfo expected = {};
		expected.radius = 2;
		expected.cell.x = X;
		expected.cell.y = Y;
		expected.considerTransient = mode == 3;
		for (int k = 0; k < 16; ++k) {
			PathfindCell &cell = f.grid[X - 2 + k / 4][Y - 2 + k % 4];
			cell.owner = mode == 4 ? 40 + (k < 5 ? k : 5) : mode == 5 ? ENEMY : ALLY;
			cell.flags = mode == 1 || mode == 3 ? PathfindCell::UNIT_GOAL_OTHER_MOVING :
				mode == 2 && k < 8 ? PathfindCell::UNIT_PRESENT_MOVING : PathfindCell::UNIT_PRESENT_FIXED;
		}
		TCheckMovementInfo full = expected, blockers = expected;
		movementLookups = 0;
		CHECK(f.scalarCheckForMovement(f.obj, expected));
		CHECK(movementLookups == 16);
		movementLookups = 0;
		CHECK(f.checkForMovement(f.obj, full));
		CHECK(movementLookups == (mode == 4 ? 16 : mode == 2 ? 2 : 1));
		CHECK(full.allyMoving == expected.allyMoving && full.allyGoal == expected.allyGoal &&
			full.allyFixedCount == expected.allyFixedCount && full.enemyFixed == expected.enemyFixed);
		movementLookups = 0;
		CHECK(f.checkForMovement(f.obj, blockers, false));
		CHECK(movementLookups == (mode == 4 ? 16 : mode == 1 ? 0 : 1));
		CHECK(blockers.allyGoal == expected.allyGoal && blockers.allyFixedCount == expected.allyFixedCount &&
			blockers.enemyFixed == expected.enemyFixed);
	}
	return true;
}

static bool simpleMovementRows()
{
	// Exhaust all ordered row patterns, including 1|2 == 3 and 3|5 == 7.
	// A fixed busy ally fails immediately under the Generals rules. A goal
	// later in that row must not leak into the partial result.
	const PathfindCell::CellFlags flags[] = { PathfindCell::NO_UNITS, PathfindCell::UNIT_GOAL,
		PathfindCell::UNIT_PRESENT_MOVING, PathfindCell::UNIT_PRESENT_FIXED, PathfindCell::UNIT_GOAL_OTHER_MOVING };
	int patterns = 5;
	for (int width = 2; width <= 5; ++width) {
		patterns *= 5;
		Pathfinder f = {};
		f.bind(X, Y, 0, 0);
		const int radius = width / 2;
		for (int row = 0; row < width; ++row) {
			PathfindCell *cells = &f.grid[X - radius + row][Y - radius];
			for (int pattern = 0; pattern < patterns; ++pattern) {
				int digits = pattern;
				unsigned combined = 0;
				for (int j = 0; j < width; ++j) {
					cells[j].flags = flags[digits % 5];
					cells[j].owner = cells[j].flags == PathfindCell::UNIT_PRESENT_FIXED ? BUSY_ALLY : ALLY;
					combined |= cells[j].flags;
					digits /= 5;
				}
				for (int mode = 0; mode < 4; ++mode) {
					TCheckMovementInfo expected = {};
					expected.cell.x = X;
					expected.cell.y = Y;
					expected.radius = radius;
					expected.centerInCell = width % 2 != 0;
					expected.considerTransient = (mode & 1) != 0;
					const bool needMoving = (mode & 2) != 0;
					TCheckMovementInfo actual = expected;
					const bool ok = f.scalarCheckForMovement(f.obj, expected);
					ignoredObstacleReads = 0;
					CHECK(f.checkForMovement(f.obj, actual, needMoving) == ok);
					CHECK(actual.allyFixedCount == expected.allyFixedCount && actual.allyGoal == expected.allyGoal &&
						actual.enemyFixed == expected.enemyFixed && (!needMoving || actual.allyMoving == expected.allyMoving));
					if (combined <= 1 || (!mode && (combined == 2 || combined == 5)))
						CHECK(ignoredObstacleReads == 0);
				}
			}
			for (int j = 0; j < width; ++j)
				cells[j].flags = PathfindCell::NO_UNITS;
		}

		// Resuming the ordered scan must retain a goal from an earlier row.
		f.grid[X - radius][Y - radius].flags = PathfindCell::UNIT_GOAL;
		PathfindCell &busy = f.grid[X - radius + 1][Y - radius];
		busy.flags = PathfindCell::UNIT_PRESENT_FIXED;
		busy.owner = BUSY_ALLY;
		TCheckMovementInfo expected = {};
		expected.cell.x = X; expected.cell.y = Y;
		expected.radius = radius;
		expected.centerInCell = width % 2 != 0;
		TCheckMovementInfo actual = expected;
		const bool ok = f.scalarCheckForMovement(f.obj, expected);
		CHECK(f.checkForMovement(f.obj, actual) == ok);
		CHECK(actual.allyGoal && actual.allyFixedCount == expected.allyFixedCount);
	}
	return true;
}

static bool compareMovement()
{
	// Use the production scalar body as the oracle for direct row access
	// and for both the cold and warm search-local footprint lookup.
	for (int width = 1; width <= 6; ++width)
	for (int mode = 0; mode < 8; ++mode) {
		Pathfinder f = {};
		f.radius = width / 2;
		f.centerInCell = width % 2 != 0;
		for (int i = 0; i < NX; ++i)
		for (int j = 0; j < NY; ++j) {
			PathfindCell &c = f.grid[i][j];
			c.flags = static_cast<PathfindCell::CellFlags>((i * 7 + j * 3 + mode) % 5);
			if (static_cast<int>(c.flags) == 4)
				c.flags = PathfindCell::UNIT_GOAL_OTHER_MOVING;
			c.owner = mode == 0 ? ALLY : mode == 1 ? (i + j) % 2 ? ALLY : SECOND_ALLY :
				mode == 2 ? 40 + i * NY + j : (i * 11 + j * 5 + mode) % 7;
		}
		Cache cache;
		f.bind(X, Y, 0, 0);
		if (width >= 2 && width <= 5)
			CHECK(prepare(f, cache));
		for (int x = 0; x < NX; ++x)
		for (int y = 0; y < NY; ++y) {
			TCheckMovementInfo info = {};
			info.cell.x = x; info.cell.y = y;
			info.radius = f.radius;
			info.centerInCell = f.centerInCell;
			info.considerTransient = mode == 6;
			info.layer = mode == 7 ? LAYER_LAST : LAYER_GROUND;
			TCheckMovementInfo expected = info;
			const bool ok = f.scalarCheckForMovement(f.obj, expected);
			CHECK(f.checkForMovement(f.obj, info) == ok);
			CHECK(info.allyFixedCount == expected.allyFixedCount && info.allyGoal == expected.allyGoal &&
				info.allyMoving == expected.allyMoving && info.enemyFixed == expected.enemyFixed);
			TCheckMovementInfo blockers = info;
			CHECK(f.checkForMovement(f.obj, blockers, false) == ok);
			CHECK(blockers.allyFixedCount == expected.allyFixedCount &&
				blockers.allyGoal == expected.allyGoal && blockers.enemyFixed == expected.enemyFixed);
			unsigned char *entry = cache.interior(x, y, f.radius);
			if (!entry || info.considerTransient || info.layer != LAYER_GROUND)
				continue;
			for (int repeat = 0; repeat < 2; ++repeat) {
				info.allyFixedCount = -1;
				info.allyGoal = !expected.allyGoal;
				info.allyMoving = !expected.allyMoving;
				info.enemyFixed = true;
				const bool accepted = f.checkGroundFootprint(f.obj, info, *entry);
				CHECK(accepted == (ok && !expected.enemyFixed));
				if (accepted)
					CHECK(!info.enemyFixed && info.allyGoal == expected.allyGoal &&
						info.allyMoving == expected.allyMoving && info.allyFixedCount == expected.allyFixedCount);
			}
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

static bool waveAdmissions()
{
#if RTS_ZEROHOUR && defined(_M_X64)
	// Compare the complete callback with and without the uniform-zone
	// shortcut. Revisit the same destination to exercise learned footprint
	// flags, failed admissions and cells that are already listed.
	// Run the original wave, ray steps alone and both paths together.
	for (int config = 0; config < 3; ++config)
	for (int mode = 0; mode < 20; ++mode) {
		const int x = mode == 11 ? 0 : X+1;
		const int fromX = x ? X : 1;
		const auto setup = [&](Pathfinder &f, Cache &cache, bool wave) {
			f.s_useFixedPathfinding = true;
			f.radius = 1;
			f.centerInCell = true;
			f.isHuman = mode == 5;
			f.m_zoneManager.unmarked = mode == 12;
			PathfindCell &to = f.grid[x][Y];
			if (mode >= 1 && mode <= 3) {
				to.flags = mode == 3 ? PathfindCell::UNIT_PRESENT_MOVING : PathfindCell::UNIT_PRESENT_FIXED;
				to.owner = mode == 2 ? ENEMY : ALLY;
			}
			if (mode == 4) to.pinched = true;
			if (mode == 6) to.invalid = true;
			if (mode == 7) to.type = PathfindCell::CELL_CLIFF;
			if (mode == 8) to.fail = true;
			if (mode == 9 || mode == 10) {
				to.allocated = true;
				to.open = mode == 9;
				to.closed = !to.open;
				to.cost = 390;
			}
			if (mode == 13) f.grid[fromX][Y].layer = LAYER_LAST;
			if (mode == 16) {
				to.flags = f.grid[x][Y+1].flags = PathfindCell::UNIT_PRESENT_FIXED;
				to.owner = ALLY;
				f.grid[x][Y+1].owner = SECOND_ALLY;
			}
			if (mode == 17) f.m_isTunneling = true;
			if (mode == 18) {
				to.open = to.allocated = true;
				to.cost = 1;
				to.blocked = true;
			}
			if (mode == 19) to.fail = true;
			cache.setBlockRays(mode != 14);
			cache.requestOctets(wave);
			CHECK(prepare(f, cache, mode != 15));
			f.bind(fromX, Y, 3, 0);
			f.m_logicalExtent.hi.x = X;
			f.parentCell->closed = true;
			f.goalCell->allocated = true;
			if (mode == 9 || mode == 10 || mode == 18) cache.get(x,Y) = to.cost;
			return true;
		};
		Pathfinder ref = {}, actual = {};
		Cache plain, fast;
		CHECK(setup(ref, plain, false) && setup(actual, fast, config != 1));
		if (config) fast.enableRaySteps();
		CHECK(fast.raySteps() == (config != 0 && mode != 15));
		CHECK(fast.wave() == (config != 1 && mode != 12 && mode != 14 && mode != 15));
		PathfindRayCounts rays = {};
		Cache::SpanCounts counts = {};
		fast.observeSpans(&counts);
		const auto invoke = [&](Pathfinder &f, Cache &cache) {
			ExamineCellsStruct data = { &f, &f.locomotorSet, f.centerInCell, f.isHuman,
				false, f.radius, f.obj, f.goalCell, &cache, NULL };
			return Pathfinder::examineCellsCallback(&f, f.parentCell, &f.grid[x][Y], x, Y, &data);
		};
		for (int repeat = 0; repeat < 2; ++repeat) {
			if (mode == 19 && repeat) ref.grid[x][Y].fail = actual.grid[x][Y].fail = false;
			movementLookups = 0;
			const int expected = invoke(ref, plain);
			const int lookups = movementLookups;
			movementLookups = 0;
			s_capturedRays = &rays;
			const int observed = invoke(actual, fast);
			s_capturedRays = nullptr;
			CHECK(observed == expected && movementLookups == lookups);
			CHECK(sameCell(ref.grid[x][Y], actual.grid[x][Y]));
			CHECK(sameTrace(ref.m_openList, actual.m_openList) && sameTrace(ref.m_closedList, actual.m_closedList));
			CHECK(plain.get(x,Y) == fast.get(x,Y) && plain.ground()[x*NY+Y] == fast.ground()[x*NY+Y]);
		}
		CHECK(counts.liveSteps == (fast.wave() && mode != 17 ? 2u : 0u));
		CHECK((counts.clearSteps > 0) == (fast.wave() && (mode == 0 || mode == 7 || mode == 8 || mode == 19)));
		CHECK(rays.live == 2 && rays.pilot == (fast.raySteps() && mode != 17 ? 2u : 0u));
		CHECK(rays.live == rays.tunnel + rays.terrain + rays.zone + rays.pinched + rays.logical +
			rays.movement + rays.enemy + rays.cachedBlock + rays.ally + rays.multiAlly + rays.cliff +
			rays.saturated + rays.unchanged + rays.inserted + rays.repriced + rays.reopened);
		switch (mode) {
			case 0: CHECK(rays.inserted == 1 && rays.unchanged == 1 && rays.summaryHits == (config ? 1u : 0u)); break;
			case 1: CHECK(rays.ally == 2); break;
			case 2: CHECK(rays.enemy == 1 && rays.cachedBlock == 1); break;
			case 4: CHECK(rays.pinched == 2); break;
			case 5: CHECK(rays.logical == 2); break;
			case 6: CHECK(rays.terrain == 2); break;
			case 7: CHECK(rays.cliff == 2); break;
			case 8: CHECK(rays.saturated == 2 && fast.get(x,Y) == 1); break;
			case 9: CHECK(rays.repriced == 1 && rays.unchanged == 1); break;
			case 10: CHECK(rays.reopened == 1 && rays.unchanged == 1); break;
			case 11: CHECK(rays.movement == 2); break;
			case 12: CHECK(rays.zone == 2); break;
			case 16: CHECK(rays.multiAlly == 2 && movementLookups >= 2); break;
			case 17: CHECK(rays.tunnel == 2); break;
			case 18: CHECK(rays.unchanged == 2 && !actual.grid[x][Y].blocked); break;
			case 19: CHECK(rays.saturated == 1 && rays.inserted == 1); break;
		}
	}
#endif
	return true;
}

static bool rays()
{
	// Cold marked/unmarked, admission before activation, non-ground
	// first step and failed first allocation. Includes the y+1 tail.
	for (int blocks = 0; blocks <= 1; ++blocks)
	for (int mode = 0; mode < 7; ++mode)
	for (int dx = -5; dx <= 5; ++dx)
	for (int dy = -5; dy <= 5; ++dy) {
		Pathfinder f = {};
		f.s_useFixedPathfinding = true;
		f.radius = 1;
		f.m_zoneManager.unmarked = mode >= 1 && mode <= 3;
		Cache cache;
		cache.activate(NX - 1, NY - 1);
		CHECK(cache.isActive());
		cache.setBlockRays(blocks != 0);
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
		if (mode >= 5 && !blocks)
			cache.ground()[X * NY + Y + 1] |= Cache::Listed;
		CHECK(((cache.ground()[X * NY + Y + 1] & Cache::Listed) != 0) == (mode >= 5));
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

// CacheStep caches the span option per caller. Exercise the local packet
// walker and the existing span trials in separate specializations.
template<bool local>
bool Pathfinder::activation(int failedAllocation)
{
	CHECK(local == pathfindLanes().local);
	bind(X, Y, 0, 0);
	attempts = 0;
	failOn = failedAllocation;
#include "CacheSetup.inc"
	const bool enabled = s_useFixedPathfinding && !s_forceCleanCells &&
		(radius > 0 || (radius == 0 && centerInCell && !legacy));
	const bool window = enabled && !legacy && goalCell;
	const int fullAttempt = window ? 2 : 1;
	const bool summary = enabled && !legacy && !m_extent.lo.x && !m_extent.lo.y &&
		radius > 0 && radius <= 2 && failOn != fullAttempt;
	CHECK((remainingBeforeCaching > 0) == enabled && remainingBeforeSummary > 0);
	const int first = remainingBeforeCaching;
	const int normal = first + remainingBeforeSummary - 1;
	CHECK(!enabled || normal == 8703);
	const bool early = RTS_ZEROHOUR && route && pathfindLanes().earlySummary;
	const int second = early ? 4096 : normal;
	// Continue through the original threshold to catch retries, including
	// when the earlier map allocation failed.
	for (int step = 1; step <= normal + 2; ++step) {
		// Both gates count only ground expansions outside tunnels.
		for (int phase = 0; phase < 3; ++phase) {
			m_isTunneling = phase == 0;
			parentCell->layer = phase == 1 ? 1 : LAYER_GROUND;
#if RTS_ZEROHOUR
			// Bucket activation counts all pops, including these skipped layers.
			if ((step - 1) * 3 + phase + 1 == 2049) {
#include "RouteSummary.inc"
			}
#endif
#include "CacheStep.inc"
			const int done = step - (phase < 2 ? 1 : 0);
			const bool active = done < first ? window && done >= 4 && failOn != 1 :
				enabled && failOn != fullAttempt;
			CHECK(lineAdmissions.isActive() == active);
			CHECK(lineAdmissions.blockRays() == (active && !legacy && done >= first));
			// The new summary must pick up old listed costs. The first
			// post-activation ray will have to reopen this neighbor.
			if (early && active && phase == 2 && done == second - 1 && !m_zoneManager.unmarked) {
				PathfindCell &old = grid[X][Y + 1];
				old.closed = true;
				lineAdmissions.get(X, Y + 1) = old.cost = 99;
			}
			CHECK((lineAdmissions.ground() != NULL) == (summary && done >= second && failOn != fullAttempt + 1));
			CHECK(lineAdmissions.exactZones() == (lineAdmissions.ground() != NULL));
#if RTS_ZEROHOUR && defined(_M_X64)
			CHECK(lineAdmissions.raySteps() == (pathfindLanes().rayStep && lineAdmissions.exactZones()));
			const bool marked = pathfindLanes().routeMarked && local && !pathfindLanes().wave &&
				!pathfindLanes().chord && !m_zoneManager.unmarked;
			CHECK(lineAdmissions.routeProofs() == (route && (pathfindLanes().routeProof || marked) &&
				lineAdmissions.exactZones()));
#endif
		}
	}
	CHECK(attempts == (!enabled ? 0 : fullAttempt + (summary ? 1 : 0)));
	failOn = 0;
	CHECK(compare(*this, lineAdmissions.isActive() ? &lineAdmissions : NULL, lineAdmissions.ground() != NULL));
	if (early && lineAdmissions.isActive() && !m_zoneManager.unmarked)
		CHECK(m_closedList.count == 1 && grid[X][Y + 1].open && grid[X][Y + 1].cost == 5);
	return true;
}

void Pathfinder::bindLong(PathfindCell cells[][NY])
{
	bind(X, Y, 0, 0);
	s_useFixedPathfinding = centerInCell = true;
	radius = 1;
	m_extent.hi.x = LongX - 1;
	m_logicalExtent = m_extent;
	for (int i = 0; i < LongX; ++i) m_map[i] = cells[i];
	parentCell = &cells[2][3];
	goalCell = &cells[122][11]; // 120 x steps + 8 y steps
}

// Compare the actual production callback, expansion and cache gates against
// the ordinary scalar admission walk. Fully listed neighbors isolate the ray.
// In wrap cases, the first unlisted cell initially fails allocation, then
// succeeds immediately after a cached 32-step span and stores zero or one.
// CacheStep uses function-local static options in production. Instantiate
// distinct callers so each proof strategy runs through its actual switch.
template<bool octets, bool wave, int arcs, int chord>
bool Pathfinder::longSpans(int wrap, bool rayStep, bool marked)
{
	Pathfinder ref = {};
	PathfindCell original[LongX][NY] = {}, candidate[LongX][NY] = {};
	bindLong(candidate);
	ref.bindLong(original);
	Cache scalar;
	scalar.activate(LongX - 1, NY - 1);
	CHECK(scalar.isActive());
	attempts = failOn = 0;
	lastByteMap = NULL;
#include "CacheSetup.inc"
	pathfindLanes().local = octets;
	pathfindLanes().wave = wave;
	pathfindLanes().arcs = arcs != 0 && !marked;
	pathfindLanes().chord = chord != 0;
	for (int i = 0; i < expansionsBeforeCaching; ++i) {
#include "CacheStep.inc"
	}
	pathfindLanes().local = false;
	pathfindLanes().wave = false;
	pathfindLanes().arcs = false;
	pathfindLanes().chord = false;
	CHECK(lineAdmissions.isActive() && lineAdmissions.blockRays() && attempts == 2);
	const int initial = wrap < 0 ? 360 : 65531 + wrap - 96*5;
	for (int x = 0; x < LongX; ++x)
	for (int y = 0; y < NY; ++y) {
		PathfindCell &c = candidate[x][y];
		c.x = x;
		c.y = y;
		const int value = initial + 5*(x+y-5);
		c.cost = c.total = static_cast<unsigned short>(value > 65535 ? 65535 : value);
		c.open = ((x+y)&1) == 0;
		c.closed = !c.open;
		c.allocated = true;
		if (wrap >= 0 && x == 93 && y == 9) {
			c.open = c.closed = c.allocated = false;
			c.fail = true;
		}
		scalar.get(x,y) = lineAdmissions.get(x,y) = c.fail ? 0 : c.cost;
		original[x][y] = c;
	}
	Trace observed = {}, expected = {};
	callbacks = &observed;
	ref.callbacks = &expected;
	Cache::SpanCounts counts = {};
	if (octets) {
		// Supply one ordinary listed cost via the page proof. Both the live
		// blocker and the later layer relaxation below must invalidate it,
		// even after the surrounding arc has been reused.
		if (rayStep || marked) lineAdmissions.get(62,7) = 0;
		lineAdmissions.prepareGround(m_map, m_zoneManager, LAYER_GROUND, radius, centerInCell, true, 2, 3, rayStep, marked);
		CHECK(lineAdmissions.ground() && lineAdmissions.allMarked());
		CHECK(lineAdmissions.routeProofs() == (rayStep || marked));
		lineAdmissions.observeSpans(&counts);
		if (rayStep) lineAdmissions.enableRaySteps();
		if (rayStep || marked) {
			lineAdmissions.ground()[62*NY+7] |= Cache::Listed;
			lineAdmissions.seedFreshCost(62, 7, candidate[62][7].cost);
			CHECK(counts.costSeeds == 1);
		}
		CHECK(lineAdmissions.raySteps() == rayStep);
		if (arcs == 2 || chord == 2) failOn = 4; // No retry after the proof allocation fails.
	}
	// Only the span trial needs the long warmup threshold.
	const int warm = octets ? 2 : (wrap < 0 ? 1024 : 1366); // ceil(131072 / 128 or 96)
	for (int ray = 1; ray <= warm + 24; ++ray) {
		if (ray == warm+3) {
			if (wrap >= 0) {
				original[93][9].fail = candidate[93][9].fail = false;
			} else {
				scalar.invalidateCost(17,4);
				lineAdmissions.invalidateCost(17,4);
				injectBlocker = ref.injectBlocker = true;
			}
		}
		if (wrap < 0 && ray == warm+4)
			original[62][7].invalid = candidate[62][7].invalid = false;
		if (wrap < 0 && ray == warm+22) {
			// A layer-fallback relaxation lowers a listed cost. The next
			// ray must reopen all later cells, in order, through the goal.
			candidate[62][7].cost -= 20;
			original[62][7].cost -= 20;
			scalar.invalidateCost(62,7);
			lineAdmissions.invalidateCost(62,7);
		}
		m_openList.count = m_closedList.count = ref.m_openList.count = ref.m_closedList.count = 0;
		expected.count = observed.count = 0;
		accepted = refused = 0;
		const int modeled = ref.plain(&scalar);
#if RTS_ZEROHOUR && defined(_M_X64)
		PathfindRayCounts reasons = {};
		if (rayStep) s_capturedRays = &reasons;
#endif
		const int actual = fast(&lineAdmissions);
#if RTS_ZEROHOUR && defined(_M_X64)
		s_capturedRays = nullptr;
		if (rayStep && wrap < 0 && ray == warm + 22) {
			// The cheaper prefix changes previously certified costs.
			// Every mutation must be visible to the next proof and ray.
			CHECK(reasons.proofReads && reasons.reopened && reasons.repriced);
		}
#endif
		CHECK(modeled == actual);
		CHECK(sameTrace(expected, observed) && sameTrace(ref.m_openList, m_openList) &&
			sameTrace(ref.m_closedList, m_closedList));
		CHECK(attempts == (arcs || chord ? 4 : ray <= warm && !octets ? 2 : 3));
		if (ray <= warm) CHECK(!accepted && !refused);
		if (!octets && (ray == warm+1 || ray == warm+2)) CHECK(accepted == 1 && !refused);
		if (!octets && (ray == warm+2 || (wrap < 0 && ray == warm+21))) {
			CHECK(lastByteMap && lastByteMap[32*NY+5] == PathfindRaySpans::Ready &&
				lastByteMap[62*NY+7] == PathfindRaySpans::Ready);
		}
		if (ray == warm+3) {
			if (wrap < 0) {
				CHECK(!injectBlocker && !ref.injectBlocker && observed.count == 6 &&
					observed.id[5] == candidate[62][7].id() && !m_openList.count);
				if (!octets) {
					CHECK(lastByteMap[32*NY+5] != PathfindRaySpans::Ready);
					CHECK(!accepted && refused == 1);
				}
			} else {
				CHECK(candidate[93][9].open && candidate[93][9].cost == wrap &&
					candidate[93][9].parent == candidate[92][9].id() &&
					lineAdmissions.get(93,9) == 1 && candidate[122][11].cost == wrap+31*5);
			}
		}
		if (wrap < 0 && ray == warm+22)
			CHECK(!accepted && (octets || refused == 1) && m_openList.count && m_closedList.count && goalCell->cost == 980);
		if (ray <= warm) continue;
		for (int x = 0; x < LongX; ++x)
		for (int y = 0; y < NY; ++y)
			CHECK(sameCell(original[x][y], candidate[x][y]) &&
				original[x][y].allocated == candidate[x][y].allocated);
	}
	for (int x = 0; x < LongX; ++x)
	for (int y = 0; y < NY; ++y)
		CHECK(scalar.get(x,y) == lineAdmissions.get(x,y));
	if (chord == 1) {
		CHECK(counts.chordRays == static_cast<unsigned>(warm+24));
		CHECK(counts.chordLearned && counts.chordReused && !counts.hits && !counts.misses);
	} else {
		CHECK(!counts.chordRays && !counts.chordLearned && !counts.chordReused);
		if (octets)
			CHECK(counts.octets && counts.rejectedOctets && !counts.hits && !counts.misses);
	}
	if (arcs == 1) {
		CHECK(counts.arcRays == static_cast<unsigned>(warm+24));
		CHECK(counts.arcLearned && counts.arcReused);
	} else {
		CHECK(!counts.arcRays && !counts.arcLearned && !counts.arcReused && !counts.arcMisses);
	}
	failOn = 0;
	if (wave) {
		CHECK(counts.waves == static_cast<unsigned>(warm+24));
		CHECK(counts.liveSteps && counts.clearSteps && counts.admittedSteps);
		if (wrap < 0) CHECK(counts.prefixSteps != 0);
	} else {
		CHECK(!counts.waves && !counts.liveSteps && !counts.prefixSteps);
	}
	callbacks = NULL;
	lastByteMap = NULL;
	return true;
}

#if RTS_ZEROHOUR && defined(_M_X64)
// Identical live admissions, with no packet, chord or terminal proof.
static int scalarRouteRay(Pathfinder &f, Cache &line)
{
	PathfindGroundLineVisit<Pathfinder, PathfindCell, Pathfinder::CellAlongLineProc> visit(
		line, Pathfinder::examineCellsCallback, f.parentCell->cost, COST_ORTHOGONAL / 2);
	ExamineCellsStruct data = { &f, &f.locomotorSet, true, f.isHuman, false, 1, f.obj, f.goalCell, &line, nullptr };
	ICoord2D start = { f.parentCell->x, f.parentCell->y }, end = { f.goalCell->x, f.goalCell->y };
	return walkPathfindLine(&f, start, end, LAYER_GROUND, visit, &data);
}

static bool sameRayCell(const PathfindCell &a, const PathfindCell &b)
{
	CHECK(sameCell(a, b) && a.allocated == b.allocated && a.ticket == b.ticket && a.routeStep == b.routeStep);
	CHECK((a.previous ? a.previous->id() : 0) == (b.previous ? b.previous->id() : 0));
	return true;
}

static bool fastArcAngles()
{
	// A period of 512 addresses every bin exactly. The diagonal is the
	// closed upper endpoint of the final bin, never a ninth sector.
	typedef PathfindRayArcs Arcs;
	Arcs normal, full;
	normal.request();
	full.requestFast();
	Arcs::Row *last = nullptr;
	for (int minor = 0; minor <= Arcs::Bins; ++minor) {
		const int major = Arcs::Limit - minor;
		int bin = -1;
		auto *regular = normal.begin(600-major, 600-minor, 600, 600, 640, 640, major, minor, bin);
		CHECK(bool(regular) == (minor >= Arcs::First && minor <= Arcs::Last));
		auto *row = full.begin(600-major, 600-minor, 600, 600, 640, 640, major, minor, bin);
		CHECK(row && bin == (minor == Arcs::Bins ? Arcs::Bins-1 : minor));
		if (minor == Arcs::Bins) CHECK(row == last);
		else CHECK(row != last);
		last = row;
	}

	// The near-axis pair shares y=6 in opposite sectors. The near-diagonal
	// pair approaches x=y with different major directions. Both pairs
	// pass through the same cells on shells 36 and 16.
	enum { Axis, NearAxis, Diagonal, NearDiagonal };
	for (int mode = Axis; mode <= NearDiagonal; ++mode)
	for (int orientation = 0; orientation < 8; ++orientation)
	for (int lane = 0; lane < 3; ++lane) {
		const bool accel = lane != 0, cursor = lane == 2;
		const bool diagonal = mode >= Diagonal, swap = (orientation & 4) != 0;
		const int w = diagonal ? 42 : LongX, h = diagonal ? 42 : NY;
		const int width = swap ? h : w, height = swap ? w : h;
		const auto point = [&](int x, int y) {
			if (orientation & 1) x = w-1-x;
			if (orientation & 2) y = h-1-y;
			return swap ? ICoord2D{ y, x } : ICoord2D{ x, y };
		};
		const auto goal = diagonal ? point(40,40) : point(122,6);
		const auto stop = diagonal ? point(32,32) : point(106,6);
		const auto changed = diagonal ? point(22,22) : point(86,6);
		const auto first = diagonal ? point(3, mode == Diagonal ? 3 : 2) : point(2, mode == Axis ? 6 : 5);
		const auto second = diagonal ? point(mode == Diagonal ? 3 : 2, 3) : point(2, mode == Axis ? 6 : 7);
		PathfindCell original[LongX*NY] = {}, candidate[LongX*NY] = {};
		Pathfinder ref = {}, pilot = {};
		Cache plain, cache;
		Cache::SpanCounts counts = {};
		cache.observeSpans(&counts);
		const auto setup = [&](Pathfinder &f, PathfindCell *cells, Cache &line, bool enabled) -> bool {
			f.bind(X, Y, 0, 0);
			f.radius = 1;
			f.locomotorSet.clearSurface = f.s_useFixedPathfinding = f.centerInCell = true;
			f.m_extent.hi = { width-1, height-1 };
			f.m_logicalExtent = f.m_extent;
			line.activate(width-1, height-1);
			CHECK(line.isActive());
			line.setBlockRays(true);
			if (enabled) line.requestOctets();
			for (int x = 0; x < width; ++x) {
				f.m_map[x] = cells + x*height;
				for (int y = 0; y < height; ++y) {
					auto &cell = f.m_map[x][y];
					cell.x = x;
					cell.y = y;
					cell.closed = cell.allocated = true;
					line.get(x,y) = cell.cost = cell.total = 360;
				}
			}
			f.goalCell = &f.m_map[goal.x][goal.y];
			f.m_map[stop.x][stop.y].pinched = true;
			line.get(stop.x,stop.y) = 0;
			line.prepareGround(f.m_map, f.m_zoneManager, LAYER_GROUND, 1, true, true,
				first.x, first.y, false, enabled);
			CHECK(!line.fast());
			if (enabled) {
				line.requestFast(accel);
				if (cursor) line.requestCursor();
			}
			CHECK(line.fast() == enabled && line.accel() == (enabled && accel));
			CHECK(line.cursorEnabled() == (enabled && cursor));
			f.routeRay(&f.m_map[first.x][first.y], line);
			f.routeRay(&f.m_map[second.x][second.y], line);
			CHECK(!f.m_openList.count && !f.m_closedList.count);
			return true;
		};
		CHECK(setup(ref, original, plain, false) && setup(pilot, candidate, cache, true));
		counts = {};
		pilot.routeRay(&pilot.m_map[second.x][second.y], cache);
		CHECK(counts.edgeRays == 1);
		if (cursor) CHECK(counts.cursorRays == 1 && counts.cursorSteps == 2 && counts.cursorJumps == 1 &&
			counts.arcStopPinched == 1 && !counts.accelRays);
		else if (accel) CHECK(counts.accelRays == 1);
		else CHECK(counts.arcRays == 1 && counts.arcReused && counts.suffixReused && counts.arcStopPinched == 1);
		// A mutable access before the next ray could mask stale proof
		// bugs. Invalidate just this cell, then compare the live reopen.
		auto reprice = [&](Pathfinder &f, Cache &line, Trace &trace) {
			f.m_map[changed.x][changed.y].cost = 366;
			line.invalidateCost(changed.x,changed.y);
			f.callbacks = &trace;
			f.parentCell = &f.m_map[second.x][second.y];
			if (&f == &ref) scalarRouteRay(f, line);
			else f.routeRay(f.parentCell, line);
		};
		Trace a = {}, b = {};
		counts = {};
		reprice(ref, plain, a);
		reprice(pilot, cache, b);
		const auto &cell = pilot.m_map[changed.x][changed.y];
		CHECK(cell.open && !cell.closed && cell.cost == 365 && !counts.accelRays);
		CHECK(counts.cursorRays == unsigned(cursor));
		CHECK(a.count == 6 && a.id[3] == cell.id() && counts.arcStopPinched == 1);
		a.count -= 2; // Only the last cold rejection is skipped.
		CHECK(sameTrace(a,b) && sameTrace(ref.m_openList, pilot.m_openList) &&
			sameTrace(ref.m_closedList, pilot.m_closedList));
		if (cursor && mode == Diagonal) {
			// An exact diagonal also visits the minor neighbor beyond the goal.
			const int tail = goal.y + (second.y < goal.y ? 1 : -1);
			const auto finish = [&](Pathfinder &f, Cache &line) {
				f.callbacks->count = 0;
				f.m_map[stop.x][stop.y].pinched = false;
				line.get(stop.x,stop.y) = 360;
				f.goalCell->cost = 366;
				f.m_map[goal.x][tail].cost = 371;
				line.invalidateCost(goal.x,goal.y);
				line.invalidateCost(goal.x,tail);
			};
			finish(ref, plain);
			finish(pilot, cache);
			counts = {};
			CHECK(scalarRouteRay(ref, plain) == 0);
			pilot.routeRay(pilot.parentCell, cache);
			CHECK(counts.cursorRays == 1 && a.count == 6 && sameTrace(a,b));
			CHECK(a.id[3] == ref.goalCell->id() && a.id[5] == ref.m_map[goal.x][tail].id());
			CHECK(sameTrace(ref.m_openList, pilot.m_openList) && sameTrace(ref.m_closedList, pilot.m_closedList));
		}
		for (int i = 0; i < width*height; ++i) {
			CHECK(sameRayCell(original[i], candidate[i]));
			CHECK(plain.get(i/height,i%height) == cache.get(i/height,i%height));
			CHECK(plain.ground()[i] == cache.ground()[i]);
		}
	}
	return true;
}

static bool routePinchStops(bool terminal = false, bool arc = false, bool suffix = false, bool accel = false, bool cursor = false)
{
	// The 120:8 ray and its 105:7 suffix share a bin. The first
	// pinched target is on shell 16, unambiguous for that whole bin.
	enum { Hit, Extend, HighCost, Diagonal, LastStep, FirstBlocked, RepriceFirst, ColdFirst, Reopen, BadJoin,
		AdmittedStop, RemovedStop, Ambiguous, GoalOnly, OtherGoal, Short, NoProof, Partial,
		NoBlocks, NoChord, Disabled, NoStorage, Axis, SplitPinch, Blocked, FixedAlly, FailFirst, FailStop, HighProjection, MixedLayer,
		TerrainAndPinch, Outside, AfterPacket, InnerReopen, AxisReopen, BoundaryReopen, NoSuffixMemory,
		BridgeProjection, Diverge, MultiRekey, Limit40, Limit41, Limit513, Limit514 };
	const int last = cursor ? Limit514 : accel ? Diverge : suffix ? NoSuffixMemory :
		arc ? AfterPacket : terminal ? MixedLayer : NoStorage;
	for (int step = 0; step <= int(terminal && !accel); ++step)
	for (int mode = Hit; mode <= last; ++mode)
	for (int orientation = 0; orientation < (mode == Hit ? 8 : 1); ++orientation) {
		// Exact listed reprices are checked separately in the early page.
		if (accel && !cursor && mode == RepriceFirst) continue;
		const bool diagonal = mode == Diagonal, join = mode == Extend || mode == BadJoin;
		const bool swap = (orientation & 4) != 0;
		// A narrow vertical map fits the full mask limit in the same storage.
		const int period = mode == Limit40 ? 40 : mode == Limit41 ? 41 :
			mode == Limit513 ? 513 : mode == Limit514 ? 514 : 0;
		const int width = period ? 3 : diagonal ? 40 : swap ? NY : LongX;
		const int height = period ? period + 4 : diagonal ? 40 : swap ? LongX : NY;
		PathfindCell original[LongX*NY] = {}, candidate[LongX*NY] = {};
		Pathfinder ref = {}, fast = {};
		Cache plain, cache;
		Cache::SpanCounts counts = {};
		cache.observeSpans(&counts);
		const auto prepare = [&](Pathfinder &f, PathfindCell *storage, Cache &line, bool pilot) -> bool {
			f.bind(X, Y, 0, 0);
			f.radius = 1;
			f.locomotorSet.clearSurface = f.s_useFixedPathfinding = f.centerInCell = true;
			f.m_extent.hi = {width-1, height-1};
			f.m_logicalExtent = f.m_extent;
			line.activate(width-1, height-1);
			CHECK(line.isActive());
			line.setBlockRays(mode != NoBlocks);
			if (pilot) {
				line.requestOctets();
				if (!terminal && mode != NoChord) line.requestChords(mode != Disabled);
			}
			for (int x = 0; x < width; ++x) {
				f.m_map[x] = storage + x*height;
				for (int y = 0; y < height; ++y) {
					auto &cell = f.m_map[x][y];
					cell.x = x;
					cell.y = y;
					cell.closed = cell.allocated = true;
					line.get(x,y) = cell.cost = cell.total = 360;
				}
			}
			const auto at = [&](int x, int y) -> PathfindCell & {
				if (orientation & 1) x = LongX-1-x;
				if (orientation & 2) y = NY-1-y;
				return swap ? f.m_map[y][x] : f.m_map[x][y];
			};
			f.parentCell = period ? &at(1,2) : diagonal ? &at(2,2) : mode == Axis ? &at(2,11) : &at(2,3);
			f.goalCell = period ? &at(1,period+2) : diagonal ? &at(34,34) : &at(122,11);
			// At shell 40 the 120:8 and 117:8 rays share bin 32 but
			// choose (84,9) and (85,8) respectively. Check only the
			// actual next projection following an arc jump.
			auto &stop = period ? *f.goalCell : diagonal ? at(26,26) : mode == Axis ? at(107,11) :
				mode == AxisReopen ? at(118,11) :
				arc && !suffix && (mode == Hit || mode == Ambiguous || mode == SplitPinch ||
					mode == HighProjection || mode >= TerrainAndPinch) ? at(84,9) :
				(mode == Ambiguous || mode == SplitPinch || mode == HighProjection) ? at(99,10) :
				mode == LastStep ? at(94,9) : mode == FirstBlocked ? at(93,9) : at(107,10);
			f.goalCell->invalid = true;
			line.get(f.goalCell->x,f.goalCell->y) = 0;
			if (mode != GoalOnly && !period) {
				stop.pinched = true;
				line.get(stop.x,stop.y) = 0;
			}
			if (mode == SplitPinch) {
				// The ray takes the lower projection on shell 24 (chords)
				// or 40 (arcs). The chord proof needs both to reject.
				auto &other = arc && !suffix ? at(85,8) : at(100,9);
				other.pinched = true;
				line.get(other.x,other.y) = 0;
			}
			if (mode == MixedLayer) at(0,0).layer = LAYER_LAST;
			if (mode == BridgeProjection) {
				// Only the warm ray hits this pinch. The second ray passes
				// beside it at (85,8), then rejoins the certified suffix.
				at(84,9).pinched = true;
				line.get(84,9) = 0;
			}
			if (mode == Diverge) line.get(85,8) = at(85,8).cost = 359;
			struct Zones {
				enum { ZONE_BLOCK_SIZE = 10 };
				bool partial;
				bool clipIsPassable(int x, int) const { return !partial || x > 0; }
			} zones = { mode == Partial };
			if (zones.partial) for (int y = 0; y < height; ++y) line.get(0,y) = 0;
			line.prepareGround(f.m_map, zones, LAYER_GROUND, 1, true, true, 2, 3,
				!terminal && mode != NoProof, terminal && mode != NoProof && mode != NoChord,
				terminal && !arc && mode != Disabled);
			if (arc && pilot && mode != Disabled) {
				if (mode == NoSuffixMemory) failOn = attempts + 1;
				if (period) line.requestFast(true);
				else if (accel) line.requestAccel();
				else if (suffix) line.requestSuffix();
				else line.requestArcStops();
				failOn = 0;
			}
			CHECK(line.accel() == (pilot && accel && mode != Disabled && mode != NoProof &&
				mode != NoChord && mode != NoBlocks && mode != Partial && mode != MixedLayer));
			if (pilot && cursor) line.requestCursor();
			CHECK(line.cursorEnabled() == (cursor && line.accel()));
			if (pilot && accel && mode != Disabled && !line.accel()) {
				line.requestFast();
				CHECK(!line.fast());
			}
			CHECK(line.ground() && line.exactZones() && line.allMarked() == !zones.partial && !line.routeStops());
			if (step && pilot) line.enableRaySteps();
			if (pilot && mode == NoStorage) failOn = attempts + 1;
			f.routeRay(join ? &at(17,4) : f.parentCell, line);
			failOn = 0;
			CHECK(!f.m_openList.count && !f.m_closedList.count);
			CHECK(line.routeStops() == (!terminal && pilot && mode < NoProof));
			if (mode == Diverge) {
				// Both projections were certified at shell 40. The shorter
				// ray lowers (84,8) to 354. Its east successor is still safe
				// at 359, but the next long ray must now reopen (84,9).
				at(83,8).cost = 349;
				line.invalidateCost(83,8);
				f.routeRay(&at(83,8), line);
				CHECK(at(84,8).open && at(84,8).cost == 354 && at(84,9).closed);
				if (pilot) CHECK(counts.accelRekeys == 1 && !counts.accelPreserved);
			}
			if (mode == LastStep || mode == FirstBlocked) f.parentCell = &at(92,9);
			if (mode == HighCost || mode == RepriceFirst) {
				f.parentCell->cost = mode == HighCost ? 65535 : 354;
				line.invalidateCost(2,3);
			}
			if (mode == ColdFirst) line.get(3,3) = 0;
			if (mode == Reopen || mode == BadJoin) {
				auto &changed = join ? at(10,4) : at(62,7);
				changed.cost = 366;
				line.invalidateCost(changed.x,changed.y);
			}
			if (mode == InnerReopen || mode == AxisReopen || mode == BoundaryReopen) {
				// Repricing on shell 24, an axis shared by two octants, or
				// shell 32 must break the previously successful suffix.
				auto &changed = mode == InnerReopen ? at(99,10) : mode == AxisReopen ? at(115,11) : at(92,9);
				changed.cost = 366;
				line.invalidateCost(changed.x,changed.y);
			}
			if (mode == AdmittedStop) line.get(stop.x,stop.y) = 1;
			if (mode == RemovedStop) stop.pinched = false;
			if (mode == TerrainAndPinch) stop.invalid = true;
			if (mode == Outside) {
				stop.pinched = false;
				f.isHuman = true;
				f.m_logicalExtent.hi.x = 70;
			}
			// Force one live admission before another complete octet,
			// then jump on the packet continuation to the same cold stop.
			if (mode == AfterPacket) line.invalidateCost(62,7);
			if (mode == Blocked || mode == FixedAlly) {
				stop.pinched = false;
				line.ground()[stop.x * height + stop.y] |= Cache::CheckFootprint | Cache::Checked |
					(mode == Blocked ? Cache::Blocked : Cache::FixedAlly);
			}
			if (mode == FailFirst || mode == FailStop || mode == HighProjection) {
				// The 117:8 ray reaches the upper projection. Only the
				// lower one is pinched. A pending footprint still needs
				// a live admission attempt.
				if (mode == HighProjection) f.parentCell = &at(5,3);
				auto &denied = mode == FailFirst ? at(3,3) : mode == HighProjection ?
					(arc && !suffix ? at(85,8) : at(100,9)) : stop;
				denied.allocated = denied.closed = denied.pinched = false;
				denied.fail = denied.blocked = true;
				line.get(denied.x, denied.y) = 0;
				auto &flag = line.ground()[denied.x * height + denied.y];
				flag &= ~Cache::Listed;
				if (mode == HighProjection) flag = Cache::CheckFootprint;
			}
			if (mode == OtherGoal) f.goalCell = &at(121,11);
			if (mode == Short) f.parentCell = &at(110,11);
			if (mode == BridgeProjection) f.parentCell = &at(5,3);
			if (mode == MultiRekey) {
				// Two consecutive listed changes, a jump and another pair.
				// A fresh admission afterwards must still attempt allocation.
				for (int i = 0; i < 4; ++i) {
					auto &cell = i < 2 ? at(3+i,3) : at(60+i,7);
					cell.open = (i & 1) != 0;
					cell.closed = !cell.open;
					cell.blocked = true;
					cell.setParentCell(&at(1,1));
					cell.rememberRouteStep(1);
					line.get(cell.x,cell.y) = cell.cost = cell.open ? 371 : 366;
				}
				auto &fresh = at(92,9);
				fresh.allocated = fresh.closed = false;
				line.get(92,9) = 0;
				line.ground()[92*height+9] &= ~Cache::Listed;
			}
			return true;
		};
		CHECK(prepare(ref, original, plain, false) && prepare(fast, candidate, cache, true));
		if (suffix && !accel && (mode == Hit || mode == Extend || mode == InnerReopen ||
			mode == AxisReopen || mode == BoundaryReopen)) CHECK(counts.suffixLearned);
		if (terminal) counts = {};
		Trace callsA = {}, callsB = {}, allocA = {}, allocB = {};
		ref.callbacks = &callsA;
		fast.callbacks = &callsB;
		routeAllocations = &allocA;
		int scalarResult = 0;
		PathfindRayCounts scalarCounts = {}, pilotCounts = {};
		if (arc) s_capturedRays = &scalarCounts;
		if (terminal) scalarResult = scalarRouteRay(ref, plain);
		else ref.routeRay(ref.parentCell, plain);
		routeAllocations = &allocB;
		if (arc) s_capturedRays = &pilotCounts;
		fast.routeRay(fast.parentCell, cache);
		if (arc) s_capturedRays = nullptr;
		routeAllocations = nullptr;
		const bool eligible = cache.cursorEnabled() && mode != Diagonal && mode != Axis && mode != Short &&
			mode != LastStep && mode != FirstBlocked && mode != OtherGoal && mode != NoStorage &&
			mode != Limit40 && mode != Limit514;
		CHECK(counts.cursorRays == unsigned(eligible));
		if (eligible) {
			CHECK(counts.cursorSteps && !counts.accelRays && !counts.octets && !counts.rejectedOctets);
			CHECK(callsB.count >= 2 && !callsB.id[0] && callsB.id[1] == fast.parentCell->id());
			if (mode == Hit) CHECK(counts.cursorSteps == 2 && counts.cursorJumps == 1);
			if (mode == FailFirst) CHECK(counts.cursorSteps == 1 && !counts.cursorJumps);
			if (mode == GoalOnly || period) CHECK(counts.cursorJumps && callsB.count == 4 && callsB.id[3] == fast.goalCell->id());
		} else CHECK(!counts.cursorSteps && !counts.cursorJumps);
		if (accel && !cursor && (mode == Hit || mode == Extend || mode == Blocked || mode == FixedAlly || mode == BridgeProjection))
			CHECK(counts.accelRays == 1 && counts.accelSkipped == (mode == BridgeProjection ? 109u : 112u));
		if (counts.accelRays) {
			// Only the empty origin and one live rejection may disappear.
			CHECK(accel && counts.accelProbes && counts.accelRays == 1 && !counts.accelRekeys);
			CHECK(!counts.arcRays && !counts.arcStopProbes && !counts.suffixProbes);
			CHECK(scalarResult == 1 && scalarCounts.live == 1 && !pilotCounts.live);
			CHECK(scalarCounts.pinched + scalarCounts.cachedBlock + scalarCounts.ally +
				(mode == TerrainAndPinch ? scalarCounts.terrain : 0u) == 1);
			CHECK(callsA.count == 4 && !callsA.id[0] && !callsB.count && !allocA.count && !allocB.count);
		} else if (terminal) {
			const bool required = mode <= Diagonal || mode == RepriceFirst || mode == ColdFirst ||
				mode == Axis || mode == SplitPinch || mode == Blocked || mode == FixedAlly;
			unsigned stops = counts.stopRays;
			if (arc) {
				CHECK(!counts.chordRays && !counts.stopRays);
				const bool pinch = mode == Hit || mode == Extend || mode == HighCost ||
					mode == RepriceFirst || mode == ColdFirst || mode == Reopen || mode == BadJoin ||
					mode == Ambiguous || mode == SplitPinch || (mode >= AfterPacket && !period);
				CHECK(counts.arcStopPinched == unsigned(pinch) && counts.arcStopTerrain == unsigned(mode == TerrainAndPinch));
				CHECK(counts.arcStopLogical == unsigned(mode == Outside) && counts.arcStopBlocked == unsigned(mode == Blocked));
				CHECK(counts.arcStopAlly == unsigned(mode == FixedAlly));
				stops = counts.arcStopPinched + counts.arcStopTerrain + counts.arcStopLogical +
					counts.arcStopBlocked + counts.arcStopAlly;
				CHECK(counts.arcStopProbes >= stops);
				CHECK(scalarCounts.live == pilotCounts.live + stops && scalarCounts.zone == pilotCounts.zone);
				CHECK(scalarCounts.terrain == pilotCounts.terrain + counts.arcStopTerrain);
				CHECK(scalarCounts.pinched == pilotCounts.pinched + counts.arcStopPinched);
				CHECK(scalarCounts.logical == pilotCounts.logical + counts.arcStopLogical);
				CHECK(scalarCounts.cachedBlock == pilotCounts.cachedBlock + counts.arcStopBlocked);
				CHECK(scalarCounts.ally == pilotCounts.ally + counts.arcStopAlly);
				CHECK(scalarCounts.inserted == pilotCounts.inserted && scalarCounts.reopened == pilotCounts.reopened &&
					scalarCounts.repriced == pilotCounts.repriced && scalarCounts.saturated == pilotCounts.saturated);
				if (mode == Hit) CHECK(counts.arcReused && !counts.octets && !counts.rejectedOctets);
				if (suffix && (mode == Hit || mode == Extend))
					CHECK(counts.suffixProbes && counts.suffixReused && !counts.octets && !counts.rejectedOctets);
				if (suffix && (mode == NoSuffixMemory || mode == NoProof || mode == NoStorage ||
					mode == Partial || mode == Disabled || mode == MixedLayer)) CHECK(!counts.suffixReused);
				if (mode == AfterPacket && !cursor) CHECK(counts.octets && counts.rejectedOctets);
			} else if (mode != Reopen && mode != BadJoin) CHECK(stops == unsigned(required));
			if (stops) {
				// Only the final effect-free rejection can disappear.
				CHECK(scalarResult == 1 && stops == 1 && (arc || counts.stopSkipped) && callsA.count >= 4);
				callsA.count -= 2;
			}
			CHECK(sameTrace(callsA, callsB));
			if (mode == FailFirst || mode == FailStop || mode == HighProjection) {
				auto &denied = mode == FailFirst ? candidate[3*height+3] : mode == HighProjection ?
					candidate[arc && !suffix ? 85*height+8 : 100*height+9] : candidate[107*height+10];
				CHECK(allocB.count == 1 && !denied.hasInfo() && denied.blocked && cache.get(denied.x,denied.y) == 1);
			}
		} else {
			const bool hit = mode <= LastStep;
			CHECK(counts.stopRays == unsigned(hit) && counts.stopLearned == (mode == Extend ? 16u : 0u));
			CHECK(counts.stopSkipped == (!hit ? 0u : mode == LastStep ? 1u : diagonal ? 47u : 111u));
			CHECK(counts.stopProbes == unsigned(mode < OtherGoal));
			if (hit) CHECK(callsA.count == 4 && !callsB.count && !allocA.count);
			else CHECK(sameTrace(callsA, callsB));
		}
		if (mode == Reopen || mode == BadJoin || mode == RepriceFirst ||
			mode == InnerReopen || mode == AxisReopen || mode == BoundaryReopen) CHECK(fast.m_closedList.count);
		if (mode == MultiRekey) {
			CHECK(counts.cursorJumps >= 2 && counts.accelRekeys == 4 && pilotCounts.inserted == 1 &&
				pilotCounts.reopened == 2 && pilotCounts.repriced == 2);
			CHECK(allocA.count == 5 && allocB.count == 1 && allocB.id[0] == fast.m_map[92][9].id());
			for (int i = 0; i < 5; ++i) CHECK(allocA.id[i] == callsB.id[3+2*i]);
			allocA.id[0] = allocA.id[4];
			allocA.count = 1;
		} else if (cursor && mode == RepriceFirst) {
			CHECK(counts.accelRekeys == 1 && allocA.count == 1 && allocA.id[0] == fast.m_map[3][3].id());
			--allocA.count;
		} else if (mode == Diverge) {
			const auto &changed = fast.m_map[84][9];
			CHECK(changed.open && changed.cost == 359 && changed.previous == &fast.m_map[84][8]);
			CHECK(counts.accelRekeys == 1 && allocA.count == 2 && allocA.id[1] == changed.id());
			--allocA.count;
		}
		CHECK(sameTrace(allocA, allocB) && sameTrace(ref.m_openList, fast.m_openList) &&
			sameTrace(ref.m_closedList, fast.m_closedList));
		for (int i = 0; i < width*height; ++i) {
			CHECK(sameRayCell(original[i], candidate[i]));
			CHECK(plain.get(i/height,i%height) == cache.get(i/height,i%height));
			CHECK(plain.ground()[i] == cache.ground()[i]);
		}
	}
	return true;
}

bool Pathfinder::longArcTail(bool earlyMarked, bool failArc, bool bridgeRekey, RekeyCase rekey, bool cursor)
{
	// The route tail also visits the ordinary expansion helpers. Keep its
	// lane counters local so later tests can verify their own first visit.
	struct RestoreRouteState {
		TestLanes saved = pathfindLanes();
		bool costs = useProductionCosts;
		unsigned freeCount = routeFree;
		Trace *allocations = routeAllocations;
		int failure = failOn, allocationsAttempted = attempts;
		unsigned char *byteMap = lastByteMap;
		~RestoreRouteState()
		{
			pathfindLanes() = saved;
			useProductionCosts = costs;
			routeFree = freeCount;
			routeAllocations = allocations;
			failOn = failure;
			attempts = allocationsAttempted;
			lastByteMap = byteMap;
		}
	} restore;
	Pathfinder ref = {};
	Pathfinder &page = *this;
	PathfindCell original[LongX][NY] = {}, candidate[LongX][NY] = {};
	failOn = 0;
	Cache plain;
	plain.activate(LongX - 1, NY - 1);
	CHECK(plain.isActive());
	plain.setBlockRays(true);
	auto &pilot = pathfindLanes();
	pilot = {};
	pilot.local = true;
	pilot.earlySummary = pilot.routeMarked = earlyMarked;
	pilot.accel = rekey != Ordinary;
	pilot.cursor = cursor;
	pilot.arcs = !earlyMarked;
	bindLong(candidate);
	startCellNdx = {2, 3};
	parentCell->x = startCellNdx.x;
	parentCell->y = startCellNdx.y;
	goalCell->x = 122;
	goalCell->y = 11;
	locomotorSet.clearSurface = true;
	ref.bindLong(original);
	ref.startCellNdx = startCellNdx;
	ref.locomotorSet.clearSurface = true;
	attempts = 0;
#include "CacheSetup.inc"
	Cache &cache = lineAdmissions;
	Cache::SpanCounts counts = {};
	cache.observeSpans(&counts);
	const auto populate = [earlyMarked, bridgeRekey, rekey](Pathfinder &f, PathfindCell cells[][NY], Cache &line) {
		for (int x = 0; x < LongX; ++x)
		for (int y = 0; y < NY; ++y) {
			auto &c = cells[x][y];
			c.x = x;
			c.y = y;
			c.cost = c.total = static_cast<unsigned short>(360 + 5*(x+y-5));
			c.open = &c == f.parentCell || (bridgeRekey && x == 32 && y == 5);
			c.invalid = &c == f.goalCell;
			const bool east = x == 3 && y == 3, north = x == 2 && y == 4;
			// The page ray must lower E by one, replace its predecessor
			// and clear any flags or direction inherited from a prior insert.
			if (east && earlyMarked) ++c.cost;
			if (east && rekey != Ordinary) {
				c.open = rekey == RepriceEast;
				c.blocked = true;
				c.setParentCell(&cells[3][2]);
				c.rememberRouteStep(1);
			}
			c.allocated = (!east || earlyMarked) && !north;
			c.closed = c.allocated && !c.open && !c.invalid && !(x == 3 && y == 4);
			if (c.open || c.closed) line.get(x, y) = c.cost;
		}
		f.parentCell = &cells[17][4];
	};
	// Drive just the production countdowns until the boundary. The bucket
	// migration at pop 2049 lands before the full cache in the failed-arc
	// trial and after it in the others. Tunnel and layer pops don't count.
	const int phases = failArc ? 5 : 3;
	const int threshold = earlyMarked ? 4096 : 8703;
	for (int step = 1; step <= threshold; ++step) {
		for (int phase = 1; phase <= phases; ++phase) {
			m_isTunneling = phase < phases - 1;
			parentCell->layer = phase == phases - 1 ? LAYER_LAST : LAYER_GROUND;
			if ((step - 1) * phases + phase == 2049) {
				route = true;
#include "RouteSummary.inc"
			}
#include "CacheStep.inc"
			const bool ready = step == threshold && phase == phases;
			CHECK((cache.ground() != nullptr) == ready && cache.routeProofs() == (ready && earlyMarked));
		}
		if (step == threshold - 1) {
			CHECK(cache.isActive() && cache.blockRays() && attempts == 2);
			populate(ref, original, plain);
			populate(page, candidate, cache);
			if (rekey == NoSuffix) failOn = attempts + 2;
		}
	}
	CHECK(attempts == 3 + int(pilot.accel) && cache.exactZones() && cache.allMarked());
	CHECK(cache.accel() == pilot.accel && cache.raySteps() == pilot.accel);
	CHECK(cache.cursorEnabled() == cursor);
	CHECK(Cache::pendingNeighbors(cache.ground() + 2*NY + 3, NY) == (earlyMarked ? 0x12u : 0x13u));
	// At eligible expansion 4096 the previous defaults have only the admission cache.
	if (!bridgeRekey) {
		plain.prepareGround(ref.m_map, ref.m_zoneManager, LAYER_GROUND, 1, true, true, 2, 3);
		CHECK(plain.ground() && !plain.routeProofs());
	}
	// The boundary parent still expands normally. Warm the common suffix
	// of (2,3) -> (122,11) before handing the next head to the route page.
	const auto warm = [](Pathfinder &f, PathfindCell cells[][NY], Cache &line) -> bool {
		CHECK(f.fast(&line) == 0);
		CHECK(!f.m_openList.count && !f.m_closedList.count);
		f.parentCell = &cells[2][3];
		// This late step must reopen before the ray stops at the goal.
		++cells[107][10].cost;
		line.invalidateCost(107, 10);
		return true;
	};
	CHECK(warm(ref, original, plain));
	const int arcAttempt = attempts + 1;
	if (failArc) failOn = arcAttempt;
	CHECK(warm(page, candidate, cache));
	CHECK(attempts == arcAttempt && counts.arcRays == (failArc ? 0u : 1u));
	CHECK(bool(counts.arcLearned) == !failArc);
	Trace callsA = {}, callsB = {}, ordinary = {}, live = {};
	ref.callbacks = &callsA;
	page.callbacks = &callsB;
	pilot.frontier = pilot.nav = useProductionCosts = true;
	routeFree = 8;
	routeAllocations = &ordinary;
	ref.parentCell->open = false;
	ref.parentCell->closed = true;
	const int expected = ref.fast(&plain);
	const PathfindLaneCounts ordinaryStats = pilot.counts;
	pilot.counts = {};

	routeAllocations = &live;
	PathfindLaneCounts stats = {};
	unsigned pending = 0, tails = 0;
	int actual = 0;
	PathfindRayCounts reasons = {};
	if (pilot.accel) s_capturedRays = &reasons;
	const unsigned n = PathfindRoutePage::run(page.m_map, page.m_openList,
		[&](int &, int &) { return page.parentCell->open ? page.parentCell : nullptr; },
		[&]() { page.parentCell->open = false; page.parentCell->closed = true; },
		page.goalCell, page.m_extent, page.m_logicalExtent, page.isHuman, page.radius + 1,
		cache, actual, &stats, true,
		[&](PathfindCell *parent) { page.routeRay(parent, cache); },
		[&](PathfindCell *, bool ranRay) {
			if (!ranRay) std::abort();
			++tails;
			page.skipDirectLine = true;
			return page.fast(&cache, nullptr, pending);
		}, &pending);
	s_capturedRays = nullptr;
	routeAllocations = nullptr;

	// E was listed by the ray. N was the only fresh prefix insert.
	// NE already had a record but must inherit the successful N side.
	CHECK(n == 1 && tails == 1 && pending == 0x12u && stats.navInserts == 1);
	CHECK(stats.streamPops == n && stats.frontierCloses == n && stats.parents == n && stats.prefixes == 1);
	// The page and its resumed tail together do the ordinary parent's work.
	if (plain.ground()) {
		CHECK(stats.parents + pilot.counts.parents == ordinaryStats.parents);
		CHECK(stats.prefixes + pilot.counts.prefixes == ordinaryStats.prefixes);
		CHECK(stats.inserts + pilot.counts.inserts == ordinaryStats.inserts);
		CHECK(stats.navInserts + pilot.counts.navInserts == ordinaryStats.navInserts);
	}
	CHECK(attempts == arcAttempt); // A failed arc allocation must not be retried.
	CHECK(counts.cursorRays == unsigned(cursor && !failArc));
	if (failArc) {
		CHECK(!counts.arcRays && !counts.arcLearned && !counts.arcReused && counts.octets);
	} else {
		CHECK(counts.arcRays == 2 && counts.arcReused);
		CHECK(counts.arcIntervals && counts.arcExtensions && counts.arcIntervalSteps);
	}
	CHECK(counts.costSeeds == (earlyMarked ? 1u : 0u));
	CHECK(candidate[2][4].getRouteStep() == (earlyMarked ? 2u : 0u));
	CHECK(candidate[3][3].cost == 365 && !candidate[3][3].closed && candidate[3][3].previous == page.parentCell);
	CHECK(page.m_closedList.count == (earlyMarked && rekey != RepriceEast ? 2 : 1));
	CHECK(actual == 1 && expected == actual && candidate[3][3].open && candidate[2][4].open);
	CHECK(candidate[3][4].open && candidate[3][4].previous == page.parentCell);
	CHECK(candidate[107][10].open && !candidate[107][10].closed);
	CHECK(ordinary.count == 3 && ordinary.id[0] == candidate[3][3].id() &&
		ordinary.id[1] == candidate[107][10].id() && ordinary.id[2] == candidate[2][4].id());
	if (pilot.accel) {
		// Only E has an exact listed cost. The later admission-only
		// reopen and the fresh neighbor must still call allocateInfo.
		CHECK(counts.accelRekeys == 1 && !counts.accelRays && counts.accelPreserved == 1);
		CHECK(counts.accelInserts == 1 && stats.frontierDirect == 1);
		CHECK(reasons.live == 3 && reasons.repriced == unsigned(rekey == RepriceEast));
		CHECK(reasons.reopened == 2u - reasons.repriced);
		CHECK(!candidate[3][3].blocked && !candidate[3][3].getRouteStep());
		CHECK(live.count == 2 && live.id[0] == ordinary.id[1] && live.id[1] == ordinary.id[2]);
	} else CHECK(sameTrace(live, ordinary));
	CHECK(callsB.count == 8 && sameTrace(callsA, callsB));
	CHECK(callsB.id[1] == page.parentCell->id() && callsB.id[3] == ordinary.id[0] &&
		callsB.id[5] == ordinary.id[1] && callsB.id[7] == page.goalCell->id());
	CHECK(sameTrace(ref.m_openList, page.m_openList) && sameTrace(ref.m_closedList, page.m_closedList));
	if (bridgeRekey) {
		// A ray leaving a one-cell bridge falls back to ground at the seeded
		// N neighbor. The following ground ray shares the warm arc but turns
		// east at (44,6) where the bridge ray went north. A stale proof
		// would skip the cheaper predecessor and leave (45,6) closed.
		const auto cross = [](Pathfinder &f, Cache &line) -> bool {
			auto &layer = f.m_layers[LAYER_LAST];
			layer.m_width = layer.m_height = 1;
			auto &bridge = f.elevated[0];
			bridge.x = layer.m_xOrigin = 1;
			bridge.y = layer.m_yOrigin = 4;
			bridge.layer = LAYER_LAST;
			bridge.closed = bridge.allocated = true;
			bridge.cost = 355;
			f.parentCell = &bridge;
			f.skipDirectLine = false;
			f.callbacks->count = 0;
			f.checkChangeLayers(&bridge);
			CHECK(f.fast(&line) == 0);
			const auto &north = f.m_map[2][4];
			CHECK(north.open && north.previous == &bridge && north.cost == 360 && !north.getRouteStep());
			CHECK(f.m_map[44][6].open && f.m_map[44][6].cost == 580 && f.m_map[45][6].closed);
			return true;
		};
		CHECK(cross(ref, plain) && cross(page, cache));
		CHECK(sameTrace(callsA, callsB));
		// Reading a mutable cost would itself invalidate the proof.
		unsigned short seen;
		CHECK(!cache.beginRayAdmission(44, 6, seen) && seen == 1);
		const auto resume = [](Pathfinder &f, Cache &line) -> bool {
			f.parentCell = &f.m_map[32][5];
			f.parentCell->open = false;
			f.parentCell->closed = true;
			f.callbacks->count = 0;
			CHECK(f.fast(&line) == 0);
			const auto &east = f.m_map[45][6];
			CHECK(east.open && !east.closed && east.previous == &f.m_map[44][6] && east.cost == 585);
			return true;
		};
		const unsigned reused = counts.arcReused;
		CHECK(resume(ref, plain) && resume(page, cache));
		CHECK(counts.arcReused > reused && sameTrace(callsA, callsB));
		CHECK(sameTrace(ref.m_openList, page.m_openList) && sameTrace(ref.m_closedList, page.m_closedList));
	}
	for (int x = 0; x < LongX; ++x)
	for (int y = 0; y < NY; ++y) {
		const auto &a = original[x][y], &b = candidate[x][y];
		CHECK(sameCell(a, b) && a.allocated == b.allocated && a.ticket == b.ticket);
		if (plain.ground()) CHECK(cache.ground()[x*NY+y] == plain.ground()[x*NY+y]);
		if (earlyMarked && x == 2 && y == 4)
			CHECK(!plain.get(x,y) && cache.get(x,y) == (bridgeRekey ? 1 : b.cost));
		else
			CHECK(cache.get(x,y) == plain.get(x,y));
	}
	return true;
}
#endif

static bool longExpansion()
{
#if RTS_ZEROHOUR && defined(_M_X64)
	CHECK(routePinchStops());
	CHECK(routePinchStops(true));
	CHECK(routePinchStops(true, true));
	CHECK(routePinchStops(true, true, true));
	CHECK(routePinchStops(true, true, true, true));
	CHECK(routePinchStops(true, true, true, true, true));
	CHECK(fastArcAngles());
	CHECK(Pathfinder{}.longArcTail(false, false));
	CHECK(Pathfinder{}.longArcTail(true, false));
	CHECK(Pathfinder{}.longArcTail(true, true));
	CHECK(Pathfinder{}.longArcTail(true, false, true));
	CHECK(Pathfinder{}.longArcTail(true, false, false, Pathfinder::ReopenEast));
	CHECK(Pathfinder{}.longArcTail(true, false, false, Pathfinder::RepriceEast));
	CHECK(Pathfinder{}.longArcTail(true, false, false, Pathfinder::NoSuffix));
	CHECK(Pathfinder{}.longArcTail(true, false, true, Pathfinder::ReopenEast, true));
	CHECK(Pathfinder{}.longArcTail(true, false, false, Pathfinder::RepriceEast, true));
	CHECK(Pathfinder{}.longArcTail(true, false, false, Pathfinder::NoSuffix, true));
#endif
	for (int wrap = -1; wrap <= 1; ++wrap) {
		Pathfinder f = {};
		CHECK(f.longSpans<false>(wrap));
#if RTS_ZEROHOUR && defined(_M_X64)
		Pathfinder packed = {};
		CHECK(packed.longSpans<true>(wrap));
		Pathfinder partial = {};
		CHECK((partial.longSpans<true, true>(wrap)));
		Pathfinder indexed = {}, fallback = {};
		CHECK((indexed.longSpans<true, false, 1>(wrap)));
		CHECK((fallback.longSpans<true, false, 2>(wrap)));
		Pathfinder step = {};
		CHECK((step.longSpans<true, false, 1>(wrap, true)));
		// The combined option alone requests arc storage after the scan.
		// Even if allocation fails, seeded entries must stay coherent.
		Pathfinder marked = {}, noArcs = {};
		CHECK((marked.longSpans<true, false, 1>(wrap, false, true)));
		CHECK((noArcs.longSpans<true, false, 2>(wrap, false, true)));
		Pathfinder chord = {}, noStorage = {};
		CHECK((chord.longSpans<true, false, 0, 1>(wrap)));
		CHECK((noStorage.longSpans<true, false, 0, 2>(wrap)));
#endif
	}
	return true;
}

static bool localNeighbors()
{
	// Move successively through a single search. The oracle has fresh
	// observations each time, while the candidate retains its local window.
	for (int mode = 0; mode < 24; ++mode) {
		Pathfinder f = {};
		f.s_useFixedPathfinding = true;
		f.skipDirectLine = mode % 3 == 0;
		f.legacy = mode == 22;
		f.radius = mode % 3;
		f.centerInCell = f.radius == 0 || mode % 2;
		f.m_zoneManager.unmarked = mode % 4 == 0;
		if (mode & 1) f.startCellNdx.x = 50;
		for (int x = 0; x < NX; ++x)
		for (int y = 0; y < NY; ++y) {
			PathfindCell &c = f.grid[x][y];
			const int k = (x * 3 + y * 7 + mode) % 31;
			c.owner = k % 7;
			c.flags = k == 1 ? PathfindCell::UNIT_PRESENT_FIXED :
				k == 2 ? PathfindCell::UNIT_GOAL_OTHER_MOVING :
				k == 3 ? PathfindCell::UNIT_GOAL : PathfindCell::NO_UNITS;
			c.invalid = k == 5;
			c.blocked = k == 8;
			c.fail = k == 9;
		}
		PathfindGroundWindow window;
		for (int n = 0; n < 18; ++n) {
			const int dx = steps[n % 8].x, dy = steps[n % 8].y;
			const int x = X + dx, y = Y + dy;
			if (n == 8) {
				// Drop all local hints twice without touching the open lists.
				window.center(1200, 1600);
				f.grid[X][Y].fail = false;
			}
			CHECK(compare(f, NULL, n >= 3 && !f.legacy, x, y, -dx, -dy, &window));
		}
		CHECK(compare(f, NULL, false, 0, 0, 1, 1, &window));
	}

	Pathfinder f = {};
	f.s_useFixedPathfinding = f.skipDirectLine = f.centerInCell = true;
	f.radius = 1;
	// All eight neighboring footprints overlap this one fixed enemy. No
	// cell is inserted, so a retry tests negative caching independently.
	f.grid[X][Y].flags = PathfindCell::UNIT_PRESENT_FIXED;
	f.grid[X][Y].owner = ENEMY;
	PathfindGroundWindow window;
	for (int i = 0; i < 4; ++i)
		CHECK(compare(f, NULL, i == 3, X, Y, 0, 0, &window));
	f.bind(X, Y, 0, 0);
	movementLookups = 0;
	CHECK(f.fast(NULL, &window) == 0 && movementLookups == 0);
	movementLookups = 0;
	CHECK(f.plain(NULL) == 0 && movementLookups != 0);

	// Moving to a bridge bypasses the window. Ground membership remains
	// valid if a bridge ray reopens a closed ground cell at a lower cost.
	Pathfinder bridge = {};
	bridge.s_useFixedPathfinding = bridge.skipDirectLine = true;
	bridge.radius = 1;
	bridge.grid[X][Y].cost = 80;
	PathfindGroundWindow retained;
	for (int warm = 0; warm < 3; ++warm) CHECK(retained.center(X, Y) == NULL);
	CHECK(compare(bridge, NULL, true, X, Y, 0, 0, &retained));
	PathfindCell &closed = bridge.grid[X][Y + 1];
	closed.removeFromOpenList(bridge.m_openList);
	closed.closed = true;
	bridge.skipDirectLine = false;
	PathfindLayer &layer = bridge.m_layers[LAYER_LAST];
	layer.m_width = layer.m_height = 1;
	layer.m_xOrigin = X;
	layer.m_yOrigin = Y;
	bridge.elevated[0].layer = LAYER_LAST;
	bridge.elevated[0].x = X;
	bridge.elevated[0].y = Y;
	bridge.elevated[0].cost = 7;
	CHECK(compare(bridge, NULL, false, X, Y, 0, 1, &retained));
	CHECK(closed.open && !closed.closed && closed.cost == 12);
	bridge.skipDirectLine = true;
	bridge.elevated[0].layer = LAYER_GROUND;
	bridge.grid[X + 1][Y].removeFromOpenList(bridge.m_openList);
	CHECK(compare(bridge, NULL, true, X + 1, Y, 0, 0, &retained));

	// A failed allocation is retried in exactly the original order.
	for (int d = 0; d < 8; ++d) {
		Pathfinder retry = {};
		retry.s_useFixedPathfinding = retry.centerInCell = true;
		retry.radius = 2;
		PathfindGroundWindow local;
		for (int i = 0; i < 3; ++i) CHECK(local.center(X, Y) == NULL);
		PathfindCell &cell = retry.grid[X + steps[d].x][Y + steps[d].y];
		cell.fail = true;
		CHECK(compare(retry, NULL, true, X, Y, 3, -2, &local));
		cell.fail = false;
		CHECK(compare(retry, NULL, true, X, Y, 3, -2, &local));
	}
	return true;
}

static bool batchedGroundSummaries()
{
#if RTS_ZEROHOUR && defined(_M_X64)
	struct Zones {
		enum { ZONE_BLOCK_SIZE = 10 };
		unsigned mask;
		bool clipIsPassable(int, int y) const { return (mask & (1u << (y / ZONE_BLOCK_SIZE))) != 0; }
	};
	unsigned state = 0xf9a32bf1u;
	const auto next = [&]() {
		state ^= state << 13;
		state ^= state >> 17;
		return state ^= state << 5;
	};
	const PathfindCell::CellFlags flags[] = { PathfindCell::UNIT_GOAL, PathfindCell::UNIT_PRESENT_MOVING,
		PathfindCell::UNIT_PRESENT_FIXED, PathfindCell::UNIT_GOAL_OTHER_MOVING };
	const unsigned short costs[] = { 1, 2, 65535 };
	PathfindCell cells[7][40] = {};
	PathfindCell *rows[7];
	for (int x = 0; x < 7; ++x) rows[x] = cells[x];
	// Reuse the same live rows with new occupancy, ownership and zones.
	// Sparse cases allow an occupied strip to scatter into a cold one.
	for (int trial = 0; trial < 1024; ++trial) {
		const int width = 1 + next() % 7, height = 1 + trial % 40;
		const Zones zones = { next() & 15u };
		const int ground = trial % 3, radius = 1 + next() % 2;
		const int sx = trial % 5 ? static_cast<int>(next() % width) : -1, sy = next() % height;
		const bool centered = (next() & 1) != 0, block = next() % 5 != 0, exact = next() % 5 != 0;
		const bool proof = (next() & 1) != 0, marked = (next() & 1) != 0, wantFloor = next() % 4 != 0;
		const int failure = trial % 11 < 3 ? trial % 11 + 1 : 0;
		Cache caches[2];
		for (int i = 0; i < 2; ++i) {
			attempts = 0;
			failOn = failure;
			caches[i].activate(width - 1, height - 1);
			caches[i].setBlockRays(block);
			caches[i].requestOctets();
			if (wantFloor) caches[i].requestFloor();
			CHECK(caches[i].isActive() == (failure != 1));
		}
		for (int x = 0; x < width; ++x)
		for (int y = 0; y < height; ++y) {
			PathfindCell &c = cells[x][y];
			c.layer = ground + (next() % 97 == 0);
			c.flags = next() % (trial % 7 ? 53 : 3) ? PathfindCell::NO_UNITS : flags[next() % 4];
			c.type = next() % 3 ? PathfindCell::CELL_CLEAR : PathfindCell::CELL_OBSTACLE;
			c.pinched = next() % 11 == 0;
			c.allocated = next() % 13 == 0;
			if (failure != 1 && next() % 79 == 0)
				caches[0].get(x, y) = caches[1].get(x, y) = costs[next() % 3];
		}
		Cache &a = caches[0], &b = caches[1];
		typeReads = 0;
		a.prepareGround(rows, zones, ground, radius, centered, exact, sx, sy, proof, marked);
		const int allocations = attempts;
		const unsigned reads = typeReads;
		attempts = 1;
		typeReads = 0;
		b.prepareGround<true>(rows, zones, ground, radius, centered, exact, sx, sy, proof, marked);
		CHECK(allocations == attempts && reads == typeReads);
		CHECK(bool(a.ground()) == bool(b.ground()) && bool(a.floorMap()) == bool(b.floorMap()));
		CHECK(a.allMarked() == b.allMarked() && a.exactZones() == b.exactZones() && a.routeProofs() == b.routeProofs());
		if (a.ground()) CHECK(!memcmp(a.ground(), b.ground(), width * height));
		if (a.floorMap()) CHECK(!memcmp(a.floorMap(), b.floorMap(), width * height));
		if (a.isActive())
			for (int x = 0; x < width; ++x)
			for (int y = 0; y < height; ++y)
				CHECK(a.get(x, y) == b.get(x, y));
	}
	failOn = 0;
#endif
	return true;
}

static bool shortSearches()
{
	// Optional proof storage is never required to walk the ray.
	attempts = 0;
	failOn = 1;
	PathfindRaySpans spans;
	spans.request();
	spans.observed(131072);
	for (int i = 0; i < 1024; ++i)
		CHECK(!spans.begin(0, 0, 128, 128, 5));
	CHECK(attempts == 1);
	failOn = 0;
	for (int radius = 0; radius <= 2; ++radius) {
		for (int failure = 0; failure <= 3; ++failure) {
			Pathfinder f = {};
			f.s_useFixedPathfinding = f.centerInCell = true;
			f.radius = radius;
			CHECK(f.activation(failure));
#if RTS_ZEROHOUR && defined(_M_X64)
			// Default, failed route migration, early marked and early mixed zones.
			for (int test = 0; test < 8; ++test) {
				const int trial = test % 4;
				Pathfinder pilot = {};
				pilot.s_useFixedPathfinding = pilot.centerInCell = true;
				pilot.radius = radius;
				pilot.route = trial != 1;
				pilot.m_zoneManager.unmarked = trial == 3;
				pathfindLanes().earlySummary = trial != 0;
				pathfindLanes().batchSummary = test >= 4;
				pathfindLanes().routeProof = pathfindLanes().rayStep = true;
				CHECK(pilot.activation(failure));
				pathfindLanes().routeProof = pathfindLanes().rayStep = false;
				pathfindLanes().batchSummary = false;
				pathfindLanes().earlySummary = false;
			}
			enum { Marked, Terminal, FailedMigration, Mixed, Wave, Chord, Spans };
			for (int mode = Marked; mode <= Spans; ++mode) {
				Pathfinder pilot = {};
				pilot.s_useFixedPathfinding = pilot.centerInCell = true;
				pilot.radius = radius;
				pilot.route = mode != FailedMigration;
				pilot.m_zoneManager.unmarked = mode == Mixed;
				TestLanes &options = pathfindLanes();
				options.routeMarked = true;
				options.routeTerminal = mode == Terminal;
				options.local = mode != Spans;
				options.wave = mode == Wave;
				options.chord = mode == Chord;
				CHECK(options.local ? pilot.activation<true>(failure) : pilot.activation(failure));
				options.routeTerminal = options.routeMarked = options.local = options.wave = options.chord = false;
			}
#endif
		}
		// A cold window and a second expansion with existing listed costs.
		// Compare every cell and actual insertion/removal trace to a
		// separate full-map cache for each direction.
		for (int d = 0; d < 8; ++d) {
			Cache window;
			window.activateWindow(X, Y, X, Y);
			CHECK(window.isActive());
			Pathfinder f = {};
			f.s_useFixedPathfinding = f.centerInCell = true;
			f.radius = radius;
			const int dx = 3 * steps[d].x, dy = 3 * steps[d].y;
			CHECK(compare(f, &window, false, X, Y, dx, dy));
			CHECK(compare(f, &window, false, X, Y, dx, dy));
		}
	}
	Cache window;
	window.activateWindow(5, 5, 200, 200);
	CHECK(!window.isActive());
	window.activateWindow(100, 110, 115, 130);
	CHECK(window.isActive() && window.coversRay(92, 102, 115, 130));
	CHECK(!window.coversRay(91, 102, 115, 130) && !window.coversRay(92, 101, 115, 130));
	CHECK(!window.coversRay(100, 110, 123, 130) && !window.coversRay(100, 110, 115, 138));
	window.get(100, 110) = 77;
	window.invalidateCost(0, 0);
	window.invalidateCost(300, 300);
	CHECK(window.get(100, 110) == 77);
	window.invalidateCost(100, 110);
	CHECK(window.get(100, 110) == 1);
	window.retireWindow();
	CHECK(!window.isActive());
	window.activate(120, 130);
	CHECK(window.isActive() && window.get(100, 110) == 0);

	// A ray starts outside the window and improves a cost inside it.
	// Force the live walk through a shifted map with a nonzero cached cost.
	Pathfinder f = {};
	f.s_useFixedPathfinding = f.centerInCell = true;
	f.bind(11, 6, -6, 0);
	f.parentCell->closed = true;
	f.goalCell->allocated = true;
	f.grid[8][6].cost = 90;
	f.grid[8][6].open = true;
	Cache small;
	small.activateWindow(0, 6, 2, 6);
	CHECK(small.isActive() && !small.coversRay(11, 6, 5, 6));
	small.get(8, 6) = 90;
	f.fast(&small);
	CHECK(f.grid[8][6].cost == 15 && small.get(8, 6) == 1);
	return true;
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
	return directions() && simpleGroundCosts() && footprints() && ordinaryFootprints() && repeatedOccupants() &&
		simpleMovementRows() && compareMovement() &&
		alliedBlockers() && logicalEdges() && rays() && waveAdmissions() && layerFallback() && reopenAfterExpansion() &&
		localNeighbors() && batchedGroundSummaries() && shortSearches() && longExpansion() && fallback() && sweptLines() && groundSweeps() &&
		laneExpansions() && localNeighbors() && navExpansions() && freeOrder() && routeStack() && frontierExpansions() &&
		laneDefaults() && rayLaneOverrides() && dryLaneDefaults() && recordStorage() &&
		routeSelections() && routeExpansions();
}
