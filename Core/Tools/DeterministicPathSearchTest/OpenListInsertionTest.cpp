// Production bodies/accessors are extracted at configure time. These substitutes
// expose only used storage/services; this is not a full game ABI/runtime fixture.
#include <algorithm>
#include <array>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
#include <type_traits>
#include "../../GameEngine/Include/GameLogic/PathfindCompactRoute.h"
#define RTS_TEST_PATH_BUCKETS 1
static bool failBucketAllocation;
static unsigned bucketAllocations;
static void *testBucketCalloc(size_t count, size_t size)
{
    ++bucketAllocations;
    return failBucketAllocation ? nullptr : std::calloc(count, size);
}
#include "OpenListDirectory.h"
#include "BoundedFreeCounter.h"
// Shrink the retail traversal cap to exercise it with four cells.
constexpr unsigned PATHFIND_CELLS_PER_FRAME = 2;
#if RETAIL_COMPATIBLE_PATHFINDING
static bool s_useFixedPathfinding = true;
static bool s_forceCleanCells = false;
#endif
using Bool = bool;
using Int = int;
using UnsignedInt = unsigned int;
using UnsignedShort = unsigned short;
constexpr Bool TRUE = true, FALSE = false;
#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); std::abort(); } } while (false)
#define DEBUG_ASSERTCRASH(condition, ignored) CHECK(condition)
#define DEBUG_CRASH(ignored) CHECK(false)
#define DEBUG_LOG(ignored) ((void)0)
static unsigned s_cellInfosToAllocate;
#if defined(RTS_DEBUG) || defined(PATHFIND_DIAGNOSTICS)
static unsigned s_pathfindCellInfoInUse, s_pathfindCellInfoHighWater, s_pathfindCellInfoAllocationFailureCount;
#endif
constexpr unsigned INVALID_ID = 0;
class PathfindCell;
struct ICoord2D { int x, y; };
#ifndef RTS_HAVE_COMPACT_ROUTE
static std::vector<unsigned> *releaseTrace;
static bool trackFreeStack;
#endif
static std::vector<const void *> *prefetchTrace;
struct FrontierTestOptions
{
    bool frontier = false;
    unsigned long long frontierDrains = 0, frontierQuads = 0;
    unsigned long long journalCloses = 0, journalReopens = 0, journalDrains = 0, journalMaterialized = 0;
    FrontierTestOptions *counters() { return this; }
};
static FrontierTestOptions &pathfindLanes()
{
    static FrontierTestOptions options;
    return options;
}
static void testPathPrefetch(const void *address)
{
    if (prefetchTrace) prefetchTrace->push_back(address);
}
class PathfindCellInfo
#ifdef RTS_HAVE_COMPACT_ROUTE
    : public PathfindCompactRoute<PathfindCellInfo, PathfindCell, ICoord2D, unsigned, INVALID_ID>
#endif
{
public:
    static inline PathfindCellInfo *s_firstFree;
    static inline unsigned s_freeCount;
    static PathfindCellInfo *takeFreeCellInfo();
    static PathfindCellInfo *claimCellInfo(PathfindCell *, const ICoord2D&);
    static PathfindCellInfo *getACellInfo(PathfindCell *, const ICoord2D&);
    static void releaseACellInfo(PathfindCellInfo *);
#ifdef RTS_HAVE_COMPACT_ROUTE
    static inline PathfindCellInfo *s_infoArray;
    static inline ObjectIDs *s_objectIDs;
#else
    bool m_isFree = false;
    unsigned m_obstacleID = 0, m_goalUnitID = 0, m_posUnitID = 0, m_goalAircraftID = 0;
    bool m_obstacleIsFence = false, m_obstacleIsTransparent = false, m_blockedByAlly = false;
#include "OpenListCosts.inc"
    Bool m_open = false, m_closed = false;
    PathfindCellInfo *m_nextOpen = nullptr, *m_prevOpen = nullptr;
    PathfindCellInfo *m_pathParent = nullptr;
    PathfindCellInfo *previousOpen() const { return m_prevOpen; }
    PathfindCellInfo *pathParent() const { return m_pathParent; }
    void setPreviousOpen(PathfindCellInfo *info) { m_prevOpen = info; }
    void setPathParent(PathfindCellInfo *info) { m_pathParent = info; }
    PathfindCell *m_cell = nullptr;
    ICoord2D m_pos = {};
#endif
};
#include "OpenListCellList.inc"
class PathfindCell
{
public:
#ifdef RTS_HAVE_COMPACT_ROUTE
    PathfindCellInfo *m_info = nullptr;
    enum { CELL_CLEAR, CELL_OBSTACLE } m_type = CELL_CLEAR;
    enum { NO_UNITS } m_flags = NO_UNITS;
    bool m_aircraftGoal = false;
    void releaseInfo();
#else
    PathfindCellInfo info{};
    PathfindCellInfo *m_info = &info;
    unsigned id = 0;
    bool retained = false;
    PathfindCell() { info.m_cell = this; }
#endif
    bool m_blockedByAlly = false;
    void setBlockedByAlly(Bool);
    void setParentCell(PathfindCell *);
    void setParentCellHierarchical(PathfindCell *);
    void clearParentCell();
    bool openFreshOnFrontier(PathfindCellList &, const ICoord2D &, PathfindCell *, unsigned, unsigned, int &);
#ifdef RTS_HAVE_COMPACT_ROUTE
    bool openDryOnFrontier(PathfindCellList &, const ICoord2D &, PathfindCell *, unsigned, unsigned, int &, unsigned);
#endif
#include "OpenListAccessors.inc"
    UnsignedInt getTotalCostDifference(PathfindCell&) const;
    void forwardInsertionSort(PathfindCellList&, PathfindCell * = nullptr);
    void forwardInsertionSortRetailCompatible(PathfindCellList&);
    void reverseInsertionSort(PathfindCellList&);
    static bool beginOpenBuckets(PathfindCellList&);
    static void finishOpenBuckets(PathfindCellList&);
    static bool active(const PathfindCellList& list) { return list.m_directory.m_buckets != nullptr; }
    void putOnSortedOpenList(PathfindCellList&);
    static PathfindCell *popFrontier(PathfindCellList&, PathfindCellList&, PathfindCell*, PathfindCellInfo*&);
    bool putOnFrontier(PathfindCellList&);
    void removeFromOpenList(PathfindCellList&);
    static Int releaseOpenList(PathfindCellList&);
    Bool allocateInfo(const ICoord2D&);
    void putOnClosedList(PathfindCellList&);
    void removeFromClosedList(PathfindCellList&);
    static Int releaseClosedList(PathfindCellList&);
#ifndef RTS_HAVE_COMPACT_ROUTE
    void releaseInfo() {
        if (releaseTrace) releaseTrace->push_back(id);
        if (m_info && m_info != &info) {
            CHECK(!m_info->m_nextOpen && !m_info->m_prevOpen && !m_info->m_open && !m_info->m_closed);
            m_info->m_pathParent = nullptr;
            PathfindCellInfo::releaseACellInfo(m_info);
        } else if (trackFreeStack) {
            CHECK(m_info == &info && !info.m_nextOpen && !info.m_prevOpen);
            CHECK(!info.m_closed && !info.m_open && !info.m_isFree);
            info.m_pathParent = nullptr;
            if (retained) return;
            info.m_pathParent = PathfindCellInfo::s_firstFree;
            PathfindCellInfo::s_firstFree = &info;
            info.m_isFree = true;
        }
        m_info = nullptr;
    }
#endif
};
#include "OpenListMethods.inc"
struct RouteHead {
    const PathfindCellInfo *info;
    PathfindCell *parent;
    const PathfindCell *previous;
    unsigned key;
    int x, y;
};
#ifdef RTS_HAVE_COMPACT_ROUTE

// Exercise the optimized dry append against the existing fresh append plus
// its caller's heading write. Each run has a real compact pool and stream.
static std::vector<unsigned> compactDryFrontier(bool dry, unsigned available, bool journal)
{
    using Info = PathfindCellInfo;
    constexpr unsigned order[] = {5, 2, 8, 1, 7, 3, 6, 4};
    constexpr unsigned costs[] = {65530u, 65540u, 1025u, UINT_MAX, 0u, 65536u, 65520u, 6096u};
    constexpr unsigned left[] = {70u, 60u, 3071u, 1u, 64u, UINT_MAX, 15u, UINT_MAX - 6095u};
    constexpr ICoord2D steps[] = {{1,0}, {0,1}, {-1,0}, {0,-1},
        {1,1}, {-1,1}, {-1,-1}, {1,-1}};
    Info pool[9];
    Info::ObjectIDs ids[9] = {};
    Info::initializeFreeRecords(pool, 9);
    Info::s_infoArray = Info::s_firstFree = pool;
    Info::s_objectIDs = ids;
    Info::s_freeCount = s_cellInfosToAllocate = 9;
    PathfindCell parent, held[8], cells[9];
    CHECK(parent.allocateInfo({10, 10}) && parent.m_info == &pool[0]);

    // Reserve the unused records, and permute the real remaining free stack.
    std::vector<unsigned> freeOrder;
    for (unsigned i = available; i < 8; ++i) freeOrder.push_back(order[i]);
    for (unsigned i = 0; i < available; ++i) freeOrder.push_back(order[i]);
    for (unsigned i = 0; i < 8; ++i)
        pool[freeOrder[i]].setPathParent(i + 1 < 8 ? &pool[freeOrder[i + 1]] : nullptr);
    Info::s_firstFree = &pool[freeOrder[0]];
    for (unsigned i = available; i < 8; ++i)
        CHECK(held[i].allocateInfo({10, 10}) && held[i].m_info == &pool[order[i]]);
    CHECK(Info::s_freeCount == available);

    PathfindCellList open, closed;
    parent.setTotalCost(12);
    parent.putOnSortedOpenList(open);
    CHECK(PathfindCell::beginOpenBuckets(open) && open.beginSearchStream());
    CHECK(open.popStreamHead() == &parent && open.empty());
    closed.beginCloseHints();
    if (journal) closed.beginCloseJournal();

    // Reused slots can contain stale IDs, links, membership and flags.
    for (unsigned i = 0; i < available; ++i) {
        Info &info = pool[order[i]];
        info.editObjectIDs() = {11, 22, 33, 44};
        info.m_obstacleIsFence = info.m_obstacleIsTransparent = info.m_blockedByAlly = true;
        info.m_open = info.m_closed = true;
        info.m_routeStep = 15;
        info.m_nextOpen = parent.m_info;
        info.setPreviousOpen(parent.m_info);
        info.m_cell = &parent;
    }

    std::vector<unsigned> trace, expected;
    int count = 0;
    for (unsigned i = 0; i <= available; ++i) {
        PathfindCell &cell = cells[i];
        cell.m_blockedByAlly = true;
        const unsigned direction = i % 8;
        const ICoord2D pos = {10 + steps[direction].x, 10 + steps[direction].y};
        bool ok = dry
            ? cell.openDryOnFrontier(open, pos, &parent, costs[direction], left[direction], count, direction)
            : cell.openFreshOnFrontier(open, pos, &parent, costs[direction], left[direction], count);
        if (ok && !dry) cell.m_info->m_routeStep = direction + 1;
        trace.push_back(ok);
        CHECK(ok == (i < available) && count == static_cast<int>(i + ok));
        CHECK(Info::s_freeCount == available - count);
        CHECK(Info::s_firstFree == (Info::s_freeCount ? &pool[order[count]] : nullptr));
        if (!ok) {
            CHECK(!cell.m_info && cell.m_blockedByAlly);
            break;
        }

        Info &info = pool[order[i]];
        CHECK(cell.m_info == &info && info.m_cell == &cell && !info.m_isFree);
        CHECK(info.m_pos.x == pos.x && info.m_pos.y == pos.y && !cell.m_blockedByAlly);
        CHECK(!info.m_obstacleIsFence && !info.m_obstacleIsTransparent && !info.m_blockedByAlly);
        CHECK(!info.m_hasObjectIDs && !info.objectIDs().m_goalUnitID && !info.objectIDs().m_posUnitID);
        CHECK(!info.objectIDs().m_goalAircraftID && !info.objectIDs().m_obstacleID);
        CHECK(info.pathParent() == parent.m_info && info.m_routeStep == direction + 1);
        CHECK(cell.getRouteStep() == direction + 1);
        CHECK(info.m_costSoFar == static_cast<unsigned short>(costs[direction]));
        CHECK(info.m_totalCost == static_cast<unsigned short>(costs[direction] + left[direction]));
        CHECK(info.m_open && !info.m_closed && !info.m_nextOpen);
        CHECK(info.m_openBucketCost == info.m_totalCost);
        Info *prev = nullptr;
        for (unsigned j = 0; j < i; ++j)
            if (cells[j].m_info->m_totalCost == info.m_totalCost) prev = cells[j].m_info;
        CHECK(info.previousOpen() == prev);
        if (prev) CHECK(prev->m_nextOpen == &info);
        trace.insert(trace.end(), {order[i], info.m_costSoFar, info.m_totalCost,
            static_cast<unsigned>(info.m_routeStep), prev ? static_cast<unsigned>(prev - pool) : 0u});
        expected.push_back(i);
    }

    if (available) {
        RouteHead head[4] = {};
        CHECK(open.gatherRouteHeads(head, 4) && open.readRoutePredecessor(head[0]));
        CHECK(head[0].previous == &parent);
        parent.m_info = cells[0].m_info;
        CHECK(!open.readRoutePredecessor(head[0]));
        parent.m_info = &pool[0];
        CHECK(open.readRoutePredecessor(head[0]));
    }
    if (available >= 3) {
        // A ray can mutate the price before removal; reinsert after live ties.
        CHECK(cells[2].m_info->m_openBucketCost == 4096);
        cells[2].setTotalCost(64);
        cells[2].removeFromOpenList(open);
        CHECK(cells[2].putOnFrontier(open));
        CHECK(cells[2].m_info->m_openBucketCost == 64 && cells[2].getRouteStep() == 3);
        expected.erase(expected.begin() + 2);
        expected.push_back(2);
    }
    std::stable_sort(expected.begin(), expected.end(), [&](unsigned a, unsigned b) {
        return cells[a].m_info->m_totalCost < cells[b].m_info->m_totalCost;
    });
    Info *previous = nullptr;
    for (unsigned i : expected) {
        CHECK(PathfindCell::popFrontier(open, closed, nullptr, previous) == &cells[i]);
        CHECK(cells[i].m_info->m_closed && !cells[i].m_info->m_open);
        CHECK(cells[i].getRouteStep() == i + 1);
        trace.push_back(i);
    }
    if (available >= 5) {
        // A later ray can reopen NE via E. Its former heading must not
        // survive the new parent, and only the last close can free it.
        PathfindCell &ne = cells[4];
        ne.removeFromClosedList(closed);
        ne.setParentCell(&cells[0]);
        CHECK(ne.m_info->pathParent() == cells[0].m_info && !ne.getRouteStep());
        CHECK(ne.putOnFrontier(open));
        CHECK(PathfindCell::popFrontier(open, closed, nullptr, previous) == &ne);
        CHECK(ne.m_info->m_closed && !ne.getRouteStep());
        expected.erase(std::find(expected.begin(), expected.end(), 4u));
        expected.push_back(4);
    }
    CHECK(open.empty());
    PathfindCell::finishOpenBuckets(open);
    CHECK(PathfindCell::releaseClosedList(closed) == count && closed.empty());
    CHECK(Info::s_freeCount == available);
    Info *next = Info::s_firstFree;
    for (unsigned i : expected) {
        CHECK(next == &pool[order[i]] && next->m_isFree && !cells[i].m_info);
        next = next->pathParent();
    }
    CHECK(!next);
    for (unsigned i = available; i < 8; ++i) held[i].releaseInfo();
    parent.releaseInfo();
    CHECK(Info::s_freeCount == 9);
    Info::s_firstFree = Info::s_infoArray = nullptr;
    Info::s_objectIDs = nullptr;
    Info::s_freeCount = s_cellInfosToAllocate = 0;
    return trace;
}

static void checkCompactDryFrontier()
{
    for (bool journal : {false, true})
        for (unsigned available = 0; available <= 8; ++available) {
            const auto reference = compactDryFrontier(false, available, journal);
            CHECK(compactDryFrontier(true, available, journal) == reference);
        }
}

int main()
{
    using Info = PathfindCellInfo;
    for (bool journal : {false, true}) {
        Info pool[5];
        Info::ObjectIDs ids[5] = {};
        Info::initializeFreeRecords(pool, 5);
        Info::s_infoArray = Info::s_firstFree = pool;
        Info::s_objectIDs = ids;
        Info::s_freeCount = s_cellInfosToAllocate = 5;
        PathfindCell cells[5];
        PathfindCellList open, closed;
        closed.beginCloseHints();
        if (journal) {
            closed.beginCloseJournal();
            CHECK(closed.m_journalLive == 0);
        }

        // Seed stale IDs in a real slot, then return it to the pool as a map reset does.
        PathfindCell prior;
        Info *old = Info::getACellInfo(&prior, {0, 0});
        CHECK(old == pool);
        old->editObjectIDs() = {11, 22, 33, 44};
        Info::releaseACellInfo(old);
        for (int i = 0; i < 3; ++i) {
            CHECK(cells[i].allocateInfo({i, 0}) && cells[i].m_info == &pool[i]);
            cells[i].setTotalCost(i == 1 ? 64 : 65535);
            cells[i].putOnSortedOpenList(open);
        }
        CHECK(!old->objectIDs().m_goalUnitID && !old->objectIDs().m_posUnitID);
        CHECK(!old->objectIDs().m_goalAircraftID && !old->objectIDs().m_obstacleID);
        CHECK(PathfindCell::beginOpenBuckets(open) && open.beginSearchStream());
        RouteHead heads[4] = {};
        CHECK(open.gatherRouteHeads(heads, 4) == 1 && open.matchesRouteHead(heads[0]));
        CHECK(heads[0].info == &pool[1] && heads[0].key == 64);
        pool[1].setPathParent(Info::s_firstFree);
        CHECK(!open.readRoutePredecessor(heads[0]));
        pool[1].setPathParent(nullptr);
        Info *previous = nullptr;
        const auto pop = [&](int i) {
            CHECK(PathfindCell::popFrontier(open, closed, nullptr, previous) == &cells[i]);
            CHECK(pool[i].m_closed && !pool[i].m_open);
        };
        pop(1);
        int count = 0;
        CHECK(cells[3].openFreshOnFrontier(open, {0, 1}, &cells[1], 60, 4, count));
        // Overwrite the live cost before unlinking from the original 65535 bucket.
        cells[0].setTotalCost(64);
        cells[0].removeFromOpenList(open);
        CHECK(cells[0].putOnFrontier(open));
        CHECK(cells[4].openFreshOnFrontier(open, {1, 1}, &cells[1], 63, 1, count));
        CHECK(count == 2 && !Info::s_firstFree && !Info::s_freeCount);
        CHECK(pool[4].pathParent() == &pool[1] && pool[4].previousOpen() == &pool[0]);
        CHECK(!open.matchesRouteHead(heads[0]));
        CHECK(open.gatherRouteHeads(heads, 4) == 1 && heads[0].info == &pool[3]);
        CHECK(open.readRoutePredecessor(heads[0]) && heads[0].previous == &cells[1]);
        cells[1].m_info = &pool[2];
        CHECK(!open.readRoutePredecessor(heads[0]));
        cells[1].m_info = &pool[1];
        cells[4].m_aircraftGoal = true;
        pool[4].editObjectIDs().m_goalAircraftID = 71;
        pop(3);
        cells[3].removeFromClosedList(closed);
        cells[3].setTotalCost(65535);
        CHECK(cells[3].putOnFrontier(open));
        for (int i : {0, 4, 2, 3}) pop(i);
        CHECK(open.empty());
        PathfindCell::finishOpenBuckets(open);

        // The aircraft keeps its record but loses its parent. Release it last.
        CHECK(PathfindCell::releaseClosedList(closed) == 5 && closed.empty());
        CHECK(Info::s_freeCount == 4 && cells[4].m_info == &pool[4]);
        CHECK(!pool[4].pathParent() && pool[4].objectIDs().m_goalAircraftID == 71);
        cells[4].m_aircraftGoal = false;
        pool[4].editObjectIDs().m_goalAircraftID = INVALID_ID;
        cells[4].releaseInfo();
        CHECK(Info::s_freeCount == 5);
        PathfindCell next[5];
        int n = 0;
        for (int i : {4, 1, 0, 2, 3}) {
            CHECK(!cells[i].m_info && Info::s_firstFree == &pool[i] && pool[i].m_isFree);
            CHECK(next[n].allocateInfo({n, 2}) && next[n].m_info == &pool[i]);
            CHECK(pool[i].m_cell == &next[n] && !pool[i].pathParent() && !pool[i].m_isFree);
            ++n;
        }
        CHECK(!Info::s_firstFree && !Info::s_freeCount);
        for (auto &cell : next) cell.releaseInfo();
        Info::s_firstFree = Info::s_infoArray = nullptr;
        Info::s_objectIDs = nullptr;
        Info::s_freeCount = s_cellInfosToAllocate = 0;
    }
    checkCompactDryFrontier();
    std::puts("PASS: compact pool, dry append equivalence, FIFO repricing and reuse");
}
#else
// Directory fixture: the sorted identity sequence and stored insertion costs
// are an independent oracle, including when a live cell is mutated on removal.
template <size_t Count>
struct Fixture
{
    std::array<PathfindCell, Count> cells;
    PathfindCellList list;
    std::array<bool, Count> present{};
    std::array<unsigned, Count> storedCost{};
    std::vector<unsigned> oracle;
    unsigned generation = 0;

    Fixture() { for (unsigned i = 0; i < cells.size(); ++i) cells[i].id = i; }

    PathfindCell *expectedPredecessor(unsigned cost)
    {
        size_t lo = 0, hi = oracle.size();
        while (lo < hi)
        {
            const size_t mid = lo + (hi - lo) / 2;
            if (storedCost[oracle[mid]] <= cost) lo = mid + 1;
            else hi = mid;
        }
        return lo ? &cells[oracle[lo - 1]] : nullptr;
    }

    void check()
    {
        CHECK(list.empty() == oracle.empty());
        PathfindCell *cell = list.m_head, *previous = nullptr;
        for (size_t i = 0; i < oracle.size(); ++i)
        {
            const unsigned id = oracle[i];
            CHECK(id < Count && present[id]);
            CHECK(cell == &cells[id] && cell->m_info == &cell->info);
            CHECK(cell->info.m_cell == cell && cell->info.m_open && !cell->info.m_closed);
            CHECK(cell->getTotalCost() == storedCost[id]);
            CHECK(cell->getPrevOpen() == previous);
            CHECK(cell->getNextOpen() == (i + 1 < oracle.size() ? &cells[oracle[i + 1]] : nullptr));
            if (i) CHECK(storedCost[oracle[i - 1]] <= storedCost[id]);
            previous = cell;
            cell = cell->getNextOpen();
        }
        CHECK(!cell && list.m_tail == previous);
        cell = list.m_tail;
        for (size_t i = oracle.size(); i > 0; --i)
        {
            CHECK(cell == &cells[oracle[i - 1]]);
            cell = cell->getPrevOpen();
        }
        CHECK(!cell);
        for (size_t i = 0; i < Count; ++i)
        {
            CHECK(cells[i].info.m_open == present[i] && !cells[i].info.m_closed);
            if (!present[i]) CHECK(!cells[i].info.m_nextOpen && !cells[i].info.m_prevOpen);
        }
#if defined(MEMORYPOOL_OVERRIDE_MALLOC)
        // With storage disabled, the list must fall back to the original sort.
        CHECK(!list.m_directory.enabled());
#else
        if (!oracle.empty()) CHECK(list.m_directory.enabled());
        if (list.m_directory.enabled())
        {
            // Check the last live tie at every occupied cost and immediately
            // below it, exercising every directory predecessor transition.
            PathfindCell *prior = nullptr;
            for (size_t first = 0; first < oracle.size(); )
            {
                const unsigned cost = storedCost[oracle[first]];
                size_t last = first;
                while (last + 1 < oracle.size() && storedCost[oracle[last + 1]] == cost) ++last;
                if (cost) CHECK(list.m_directory.predecessor(cost - 1) == prior);
                CHECK(list.m_directory.predecessor(cost) == &cells[oracle[last]]);
                prior = &cells[oracle[last]];
                first = last + 1;
            }
            const unsigned boundaries[] = {0, 1, 62, 63, 64, 65, 4094, 4095, 4096,
                4097, 32767, 32768, 32769, 65534, 65535};
            for (unsigned cost : boundaries)
                CHECK(list.m_directory.predecessor(cost) == expectedPredecessor(cost));
            for (unsigned i = 0; i < 8; ++i)
            {
                const unsigned cost = (generation * 2654435761u + i * 2246822519u) & 65535u;
                CHECK(list.m_directory.predecessor(cost) == expectedPredecessor(cost));
            }
        }
#endif
    }

    void insert(unsigned id, unsigned input)
    {
        CHECK(id < Count && !present[id] && cells[id].m_info == &cells[id].info);
        cells[id].setTotalCost(input);
        storedCost[id] = static_cast<UnsignedShort>(input);
        CHECK(cells[id].getTotalCost() == storedCost[id]);
        const auto at = std::upper_bound(oracle.begin(), oracle.end(), storedCost[id],
            [this](unsigned cost, unsigned other) { return cost < storedCost[other]; });
        oracle.insert(at, id); // Upper bound preserves insertion order for ties.
        present[id] = true;
        cells[id].putOnSortedOpenList(list);
        ++generation;
        check();
    }

    void remove(unsigned id, unsigned changedCost, bool mutate = true)
    {
        CHECK(id < Count && present[id] && cells[id].info.m_open);
        if (mutate) cells[id].setTotalCost(changedCost); // Real callbacks can mutate first.
        cells[id].removeFromOpenList(list);
        const auto found = std::find(oracle.begin(), oracle.end(), id);
        CHECK(found != oracle.end());
        oracle.erase(found);
        present[id] = false;
        ++generation;
        check();
    }

    unsigned pop()
    {
        CHECK(!oracle.empty());
        const unsigned id = oracle.front();
        CHECK(list.m_head == &cells[id]);
        remove(id, 0, false);
        return id;
    }

    void release()
    {
        const auto released = oracle;
        CHECK(PathfindCell::releaseOpenList(list) == static_cast<Int>(oracle.size()));
        for (unsigned id : released)
        {
            present[id] = false;
            CHECK(!cells[id].m_info);
        }
        oracle.clear();
        ++generation;
        check();
    }

    void restoreReleased()
    {
        CHECK(oracle.empty());
        for (auto &cell : cells)
            if (!cell.m_info)
            {
                cell.info = PathfindCellInfo{};
                cell.info.m_cell = &cell;
                cell.m_info = &cell.info;
            }
        list.reset();
        ++generation;
        check();
    }
};

static unsigned variedCost(std::mt19937 &random, unsigned operation)
{
    const unsigned edges[] = {0, 1, 62, 63, 64, 65, 4094, 4095, 4096, 4097,
        32767, 32768, 32769, 65534, 65535};
    switch (random() % 7)
    {
    case 0: return edges[(operation + random()) % (sizeof(edges) / sizeof(edges[0]))];
    case 1: return 65536u + edges[random() % (sizeof(edges) / sizeof(edges[0]))];
    case 2: return random() % 8; // Dense ties.
    case 3: return 4092u + random() % 10;
    case 4: return 32764u + random() % 10;
    default: return random(); // Broad costs and many wraps into 16 bits.
    }
}

static void checkMigration()
{
    Fixture<16> f;
    CHECK(!PathfindCell::beginOpenBuckets(f.list));
    CHECK(!f.list.beginSearchStream());
    for (unsigned i = 0; i < 8; ++i) f.insert(i, (i/2)*63);
#if RETAIL_COMPATIBLE_PATHFINDING
    s_useFixedPathfinding = false;
    CHECK(!PathfindCell::beginOpenBuckets(f.list));
    s_useFixedPathfinding = true;
    s_forceCleanCells = true;
    CHECK(!PathfindCell::beginOpenBuckets(f.list));
    s_forceCleanCells = false;
#endif
    f.cells[3].info.m_isFree = true;
    CHECK(!PathfindCell::beginOpenBuckets(f.list));
    f.cells[3].info.m_isFree = false;
    f.cells[3].info.m_prevOpen = nullptr;
    CHECK(!PathfindCell::beginOpenBuckets(f.list));
    f.cells[3].info.m_prevOpen = &f.cells[2].info;
    f.cells[4].setTotalCost(0);
    CHECK(!PathfindCell::beginOpenBuckets(f.list));
    f.cells[4].setTotalCost(126);
    f.check();
    CHECK(bucketAllocations == 0);
    failBucketAllocation = true;
    CHECK(!PathfindCell::beginOpenBuckets(f.list));
    CHECK(!f.list.beginSearchStream());
    failBucketAllocation = false;
    f.check();
#if defined(MEMORYPOOL_OVERRIDE_MALLOC)
    CHECK(!PathfindCell::beginOpenBuckets(f.list) && bucketAllocations == 0);
#else
    CHECK(bucketAllocations == 1 && PathfindCell::beginOpenBuckets(f.list));
    CHECK(!PathfindCell::beginOpenBuckets(f.list));
    PathfindCell::finishOpenBuckets(f.list);
    f.check();
    CHECK(PathfindCell::beginOpenBuckets(f.list) && bucketAllocations == 2);
    CHECK(f.list.beginSearchStream() && !f.list.beginSearchStream());
    CHECK(!f.list.empty() && f.list.getHead() == &f.cells[0]);
    // Forced cleanup may clear all records before resetting the list.
    for (auto &c : f.cells) c.m_info = nullptr;
    f.list.reset();
    CHECK(f.list.empty() && !f.list.getHead() && !f.list.beginSearchStream());
    CHECK(!PathfindCell::active(f.list) && !f.list.m_directory.predecessor(65535));
    std::vector<const void *> hints;
    prefetchTrace = &hints;
    f.list.prefetchRouteTail(63);
    prefetchTrace = nullptr;
    CHECK(hints.empty());
    f.present.fill(false);
    f.oracle.clear();
    f.restoreReleased();
    // Reuse key zero but move the other ties. A stale tail for 63 must
    // not be hinted even after re-entering stream mode.
    for (unsigned i = 0; i < 8; ++i) f.insert(i, i < 2 ? 0 : (i/2)*63 + 1);
    CHECK(PathfindCell::beginOpenBuckets(f.list) && bucketAllocations == 2);
    CHECK(f.list.beginSearchStream());
    prefetchTrace = &hints;
    f.list.prefetchRouteTail(0);
    f.list.prefetchRouteTail(63);
    f.list.prefetchRouteTail(65536 + 64);
    prefetchTrace = nullptr;
    CHECK(hints.size() == 2 && hints[0] == &f.cells[1].info && hints[1] == &f.cells[3].info);
    PathfindCell::finishOpenBuckets(f.list);
    f.check();
#endif
    f.release();
}

#if !defined(MEMORYPOOL_OVERRIDE_MALLOC)
static void streamBoundaries()
{
    PathfindCellList open;
    PathfindCell cells[10];
    RouteHead heads[4] = {};
    CHECK(!open.gatherRouteHeads(heads, 4));
    const auto put = [&](unsigned id, unsigned cost) {
        auto &cell = cells[id];
        cell.setTotalCost(cost);
        if (cell.info.m_open) cell.removeFromOpenList(open);
        cell.putOnSortedOpenList(open);
    };
    int x = -1, y = -1;
    const auto pop = [&](unsigned id) {
        CHECK(!open.empty() && open.getHead() == &cells[id]);
        CHECK(open.peekRouteHead(x, y) == &cells[id]);
        CHECK(x == static_cast<unsigned short>(cells[id].info.m_pos.x));
        CHECK(y == static_cast<unsigned short>(cells[id].info.m_pos.y));
        CHECK(open.popStreamHead() == &cells[id]);
        CHECK(!cells[id].info.m_open && !cells[id].info.m_closed);
        CHECK(!cells[id].getNextOpen() && !cells[id].getPrevOpen());
    };
    const unsigned costs[] = {0, 0, 1, 63, 64, 4095, 4096, 32768, 65535};
    for (unsigned i = 0; i < 9; ++i) put(i, costs[i]);
    std::vector<const void *> hints;
    prefetchTrace = &hints;
    CHECK(!open.peekRouteHead(x, y) && x == -1 && y == -1);
    open.prefetchRouteTail(0); // Ordinary list, no bucket is available.
    prefetchTrace = nullptr;
    CHECK(hints.empty());
    CHECK(PathfindCell::beginOpenBuckets(open) && open.beginSearchStream());
    CHECK(open.gatherRouteHeads(heads, 4) == 1 && open.matchesRouteHead(heads[0]));
    CHECK(heads[0].parent == cells && heads[0].key == 0);
    put(0, 65536); // Mutate the head and reinsert at the back of the same tie.
    CHECK(!open.matchesRouteHead(heads[0]));
    cells[1].info.m_pathParent = &cells[9].info;
    unsigned base = 0, step = 0;
    cells[1].info.m_costSoFar = 65534;
    cells[1].rememberRouteStep(7);
    CHECK(open.peekDryHead(x, y, base, step) == cells + 1 && base == 65534 && step == 8);
    cells[1].info.m_routeStep = 9;
    CHECK(open.peekDryHead(x, y, base, step) == cells + 1 && step == 0);
    cells[1].rememberRouteStep(0);
    cells[1].clearParentCell();
    CHECK(open.peekDryHead(x, y, base, step) == cells + 1 && step == 0);
    cells[1].setParentCellHierarchical(&cells[9]);
    CHECK(open.peekDryHead(x, y, base, step) == cells + 1 && step == 0);
    prefetchTrace = &hints;
    open.prefetchRouteTail(65536);
    open.prefetchRouteTail(65); // Empty bucket.
    open.prefetchRouteTail(UINT_MAX);
    prefetchTrace = nullptr;
    CHECK(hints.size() == 2 && hints[0] == &cells[0].info && hints[1] == &cells[8].info);
    CHECK(open.getHead() == &cells[1] && cells[1].getNextOpen() == &cells[0]);
    CHECK(open.gatherRouteHeads(heads, 4) == 1 && open.readRoutePredecessor(heads[0]));
    CHECK(heads[0].previous == &cells[9]);
    cells[1].m_info = nullptr;
    CHECK(!open.readRoutePredecessor(heads[0]) && !open.matchesRouteHead(heads[0]));
    cells[1].m_info = &cells[1].info;
    cells[9].info.m_isFree = true;
    CHECK(!open.readRoutePredecessor(heads[0]));
    cells[9].info.m_isFree = false;
    cells[9].m_info = nullptr;
    CHECK(!open.readRoutePredecessor(heads[0]));
    cells[9].m_info = &cells[9].info;
    PathfindCell *map[] = { cells + 6, cells, cells + 3 };
    unsigned char ground[9] = {};
    for (const auto position : { ICoord2D{0, 1}, ICoord2D{1, 2}, ICoord2D{INT_MAX, 1},
        ICoord2D{1, INT_MIN}, ICoord2D{1, 1} }) {
        hints.clear();
        cells[1].info.m_pos = position;
        CHECK(open.peekRouteHead(x, y) == &cells[1]);
        CHECK(x == static_cast<unsigned short>(position.x) && y == static_cast<unsigned short>(position.y));
        CHECK(open.gatherRouteHeads(heads, 4) == 1 && heads[0].parent == cells + 1);
        CHECK(heads[0].x == x && heads[0].y == y && open.matchesRouteHead(heads[0]));
        prefetchTrace = &hints;
        open.prefetchRouteHead(map, ground, 2, 3);
        prefetchTrace = nullptr;
        const bool interior = position.x == 1 && position.y == 1;
        CHECK((std::find(hints.begin(), hints.end(), ground+4) != hints.end()) == interior);
        if (interior) {
            CHECK(std::find(hints.begin(), hints.end(), ground+1) != hints.end());
            CHECK(std::find(hints.begin(), hints.end(), ground+7) != hints.end());
            CHECK(std::find(hints.begin(), hints.end(), &cells[7]) != hints.end());
            CHECK(std::find(hints.begin(), hints.end(), &cells[4]) != hints.end());
        }
        CHECK(open.getHead() == &cells[1]);
    }
    // A layer cell at the same coordinate is not the ground-map owner.
    map[1] = cells + 1;
    hints.clear();
    prefetchTrace = &hints;
    open.prefetchRouteHead(map, ground, 2, 3);
    prefetchTrace = nullptr;
    CHECK(std::find(hints.begin(), hints.end(), ground+4) == hints.end());
    hints.clear();
    prefetchTrace = &hints;
    pop(1);
    prefetchTrace = nullptr;
    CHECK(!open.matchesRouteHead(heads[0]));
    CHECK(open.gatherRouteHeads(heads, 2) == 2 && open.gatherRouteHeads(heads, 4) == 3);
    CHECK(heads[0].key == 0 && heads[1].key == 1 && heads[2].key == 63);
    CHECK(open.matchesRouteHead(heads[0]) && !open.matchesRouteHead(heads[1]));
    CHECK(std::find(hints.begin(), hints.end(), &cells[9].info) != hints.end());
    CHECK(cells[1].info.m_pathParent == &cells[9].info);
    PathfindCellInfo first{}, second{};
    PathfindCellInfo::s_firstFree = &first;
    first.m_pathParent = &second;
    cells[0].info.m_pathParent = &cells[9].info;
    hints.clear();
    prefetchTrace = &hints;
    open.prefetchNavHead();
    prefetchTrace = nullptr;
    CHECK(std::find(hints.begin(), hints.end(), &cells[0]) != hints.end());
    CHECK(std::find(hints.begin(), hints.end(), &cells[9].info) != hints.end());
    CHECK(std::find(hints.begin(), hints.end(), &second) != hints.end());
    CHECK(PathfindCellInfo::s_firstFree == &first && first.m_pathParent == &second);
    PathfindCellInfo::s_firstFree = nullptr;
    pop(0);
    CHECK(open.matchesRouteHead(heads[1]));
    pop(2); // Next occupied bit is the last one of the same word.
    CHECK(open.matchesRouteHead(heads[2]));
    open.prefetchNavHead(); // The predicted head is rekeyed before the next pop.
    map[1] = cells + 2;
    cells[3].info.m_pos = {1, 1};
    hints.clear();
    prefetchTrace = &hints;
    open.prefetchRouteHead(map, ground, 2, 3);
    prefetchTrace = nullptr;
    CHECK(std::find(hints.begin(), hints.end(), ground+4) != hints.end());
    put(3, UINT_MAX); // Unlink the last minimum via a ray, not a pop.
    CHECK(!open.matchesRouteHead(heads[2]));
    CHECK(open.getHead() == &cells[4]);
    hints.clear();
    prefetchTrace = &hints;
    open.prefetchRouteTail(63);
    open.prefetchRouteTail(UINT_MAX);
    prefetchTrace = nullptr;
    CHECK(hints.size() == 1 && hints[0] == &cells[3].info);
    put(9, 0); // Reoccupy a word that was just emptied.
    for (unsigned id : {9u, 4u, 5u, 6u, 7u, 8u, 3u}) pop(id);
    CHECK(open.empty() && !open.getHead());
    CHECK(!open.gatherRouteHeads(heads, 4));
    open.prefetchNavHead();
    hints.clear();
    prefetchTrace = &hints;
    open.prefetchRouteHead(map, ground, 2, 3);
    open.prefetchRouteTail(UINT_MAX);
    prefetchTrace = nullptr;
    CHECK(hints.empty());
    put(2, 65535);
    cells[2].removeFromOpenList(open);
    CHECK(open.empty() && !open.getHead() && !open.peekRouteHead(x, y));
    CHECK(!open.peekDryHead(x, y, base, step));
    put(5, 4096);
    put(2, 4096);
    put(1, 65536);
    pop(1);
    PathfindCell::finishOpenBuckets(open);
    CHECK(open.getHead() == &cells[5] && cells[5].getNextOpen() == &cells[2]);
    CHECK(cells[2].getPrevOpen() == &cells[5] && open.m_tail == &cells[2]);
    CHECK(PathfindCell::releaseOpenList(open) == 2 && open.empty());
}

static void frontierBoundaries()
{
    PathfindCellList open, closed;
    PathfindCell cells[6];
    PathfindCellInfo *previous = nullptr;
    pathfindLanes().frontier = true;
    for (unsigned i = 0; i < 6; ++i) {
        cells[i].id = i;
        cells[i].setTotalCost(65536u + 10);
        CHECK(!cells[i].putOnFrontier(open)); // Before migration.
    }
    CHECK(PathfindCell::beginOpenBuckets(open) && open.beginSearchStream());
    closed.beginCloseHints();
    CHECK(PathfindCell::popFrontier(open, closed, cells + 5, previous) == cells);
    CHECK(PathfindCell::popFrontier(open, closed, cells + 5, previous) == cells + 1);
    CHECK(closed.getHead() == cells + 1 && cells[1].getNextOpen() == cells);
    // A ray reopens the latest close and moves the minimum behind a tie.
    cells[1].removeFromClosedList(closed);
    cells[1].setTotalCost(10);
    CHECK(cells[1].putOnFrontier(open));
    cells[2].setTotalCost(65546);
    cells[2].removeFromOpenList(open);
    CHECK(cells[2].putOnFrontier(open));
    for (unsigned id : {3u, 4u, 5u}) {
        CHECK(PathfindCell::popFrontier(open, closed, cells + 5, previous) == cells + id);
    }
    CHECK(closed.getHead() == cells + 4 && cells[4].getNextOpen() == cells + 3);
    CHECK(cells[3].getNextOpen() == cells && cells[0].getPrevOpen() == cells + 3);
    CHECK(!cells[5].info.m_closed && !cells[5].info.m_open && !cells[5].getNextOpen());
    CHECK(open.getHead() == cells + 1 && cells[1].getNextOpen() == cells + 2);
    std::vector<unsigned> released;
    releaseTrace = &released;
    const auto before = pathfindLanes().frontierDrains;
    CHECK(PathfindCell::releaseOpenList(open) == 2);
    CHECK(PathfindCell::releaseClosedList(closed) == 3);
    releaseTrace = nullptr;
    CHECK((released == std::vector<unsigned>{1, 2, 4, 3, 0}));
    CHECK(pathfindLanes().frontierDrains == before + 3);
    pathfindLanes().frontier = false;
}

// Compare a complete fresh frontier lifetime with ordinary allocation.
// Seed every record with dirty fields, and take records in a permutation
// that makes a guessed contiguous allocation observably wrong.
static void freshFrontier()
{
    using Info = PathfindCellInfo;
    constexpr unsigned order[] = {5, 2, 4, 0, 7, 1, 6, 3};
    constexpr unsigned costs[] = {65530, 65540, 1025, 65535, 0, 65536, 65520, 6096};
    constexpr unsigned remaining[] = {70, 60, 3071, 1, 64, 65535, 15, 59440};
    pathfindLanes().frontier = true;
    for (bool journal : {false, true})
    for (unsigned available = 0; available <= 8; ++available) {
        std::vector<unsigned> reference;
        for (bool direct : {false, true}) {
            PathfindCellList open, closed;
            PathfindCell parent, cells[9];
            parent.info.m_pos = {10, 10};
            parent.setTotalCost(12);
            parent.putOnSortedOpenList(open);
            CHECK(PathfindCell::beginOpenBuckets(open) && open.beginSearchStream());
            CHECK(open.popStreamHead() == &parent && open.empty());
            closed.beginCloseHints();
            if (journal) closed.beginCloseJournal();

            Info pool[8] = {};
            CHECK(!Info::s_firstFree && !Info::s_freeCount);
            s_cellInfosToAllocate = 8;
            for (unsigned i = available; i; --i) {
                Info &info = pool[order[i - 1]];
                info.m_obstacleID = info.m_goalUnitID = info.m_posUnitID = info.m_goalAircraftID = 123;
                info.m_obstacleIsFence = info.m_obstacleIsTransparent = info.m_blockedByAlly = true;
                info.m_open = info.m_closed = true;
                info.m_routeStep = 8;
                info.m_nextOpen = info.m_prevOpen = &parent.info;
                info.m_cell = &parent;
                Info::releaseACellInfo(&info);
            }
            int count = 0;
            std::vector<unsigned> expected;
            for (unsigned i = 0; i <= available; ++i) {
                auto &cell = cells[i];
                cell.id = i;
                cell.m_info = nullptr;
                cell.m_blockedByAlly = true;
                const ICoord2D pos = {9 + int(i % 3), 9 + int(i / 3)};
                const unsigned cost = costs[i % 8], left = remaining[i % 8];
                bool ok;
                if (direct) {
                    ok = cell.openFreshOnFrontier(open, pos, &parent, cost, left, count);
                } else {
                    ok = cell.allocateInfo(pos);
                    if (ok) {
                        CHECK(!cell.m_info->m_routeStep);
                        ++count;
                        cell.setBlockedByAlly(false);
                        cell.m_info->m_costSoFar = static_cast<UnsignedShort>(cost);
                        cell.setParentCell(&parent);
                        cell.setTotalCost(cell.m_info->m_costSoFar + left);
                        CHECK(cell.putOnFrontier(open));
                    }
                }
                CHECK(ok == (i < available) && count == int(i + ok));
                CHECK(Info::s_freeCount == available - count);
                CHECK(Info::s_firstFree == (Info::s_freeCount ? &pool[order[count]] : nullptr));
                if (!ok) {
                    CHECK(!cell.m_info && cell.m_blockedByAlly);
                    break;
                }
                const Info &info = pool[order[i]];
                CHECK(cell.m_info == &info && info.m_cell == &cell && info.m_pathParent == &parent.info);
                CHECK(info.m_pos.x == pos.x && info.m_pos.y == pos.y && !cell.m_blockedByAlly);
                CHECK(!info.m_obstacleID && !info.m_goalUnitID && !info.m_posUnitID && !info.m_goalAircraftID);
                CHECK(!info.m_obstacleIsFence && !info.m_obstacleIsTransparent && !info.m_blockedByAlly);
                CHECK(info.m_open && !info.m_closed && !info.m_isFree && !info.m_nextOpen);
                CHECK(info.m_costSoFar == static_cast<UnsignedShort>(cost));
                CHECK(info.m_totalCost == static_cast<UnsignedShort>(cost + left));
                CHECK(info.m_openBucketCost == info.m_totalCost && !cell.getRouteStep());
                cell.rememberRouteStep(i);
                CHECK(cell.getRouteStep() == i + 1);
                expected.push_back(i);
            }
            if (available >= 3) {
                // Reprice in place before unlink, including an existing tie.
                cells[0].clearParentCell();
                CHECK(!cells[0].getRouteStep());
                cells[0].setParentCell(&parent);
                CHECK(!cells[0].getRouteStep());
                cells[1].setParentCellHierarchical(&parent);
                CHECK(!cells[1].getRouteStep());
                cells[2].setParentCell(&parent);
                CHECK(!cells[2].getRouteStep());
                cells[2].setTotalCost(64);
                cells[2].removeFromOpenList(open);
                CHECK(cells[2].putOnFrontier(open));
                expected.erase(expected.begin() + 2);
                expected.push_back(2);
            }
            std::stable_sort(expected.begin(), expected.end(), [&](unsigned a, unsigned b) {
                return cells[a].getTotalCost() < cells[b].getTotalCost();
            });
            Info *previous = nullptr;
            for (unsigned id : expected) {
                CHECK(PathfindCell::popFrontier(open, closed, nullptr, previous) == &cells[id]);
                CHECK(cells[id].getRouteStep() == (available >= 3 && id < 3 ? 0 : id + 1));
            }
            CHECK(open.empty());
            PathfindCell::finishOpenBuckets(open);
            std::vector<unsigned> trace;
            releaseTrace = &trace;
            CHECK(PathfindCell::releaseClosedList(closed) == count);
            releaseTrace = nullptr;
            CHECK(trace == std::vector<unsigned>(expected.rbegin(), expected.rend()));
            if (!direct) reference = trace;
            else CHECK(trace == reference);
            CHECK(Info::s_freeCount == available);
            Info *it = Info::s_firstFree;
            for (unsigned id : expected) {
                CHECK(it == &pool[order[id]] && it->m_isFree && !cells[id].m_info);
                it = it->m_pathParent;
            }
            CHECK(!it);
            Info::s_firstFree = nullptr;
            Info::s_freeCount = s_cellInfosToAllocate = 0;
        }
    }
    pathfindLanes().frontier = false;
}

static void frontierDrainWindows()
{
    // Include an unhinted prefix. Exercise each position of the first
    // two windows with a removed close or a mismatched hint owner.
    constexpr int lead = PathfindCellList::LookAhead;
    PathfindCellList closed;
    auto &pilot = pathfindLanes();
    pilot.frontier = trackFreeStack = true;
    for (int n = lead - 1; n <= lead + 11; ++n)
    for (int gap = -1; gap < 8; ++gap)
    for (int mismatch = 0; mismatch <= (gap >= 0); ++mismatch) {
        PathfindCell cells[lead + 12];
        for (int i = 0; i <= n; ++i) {
            if (i == 1) closed.beginCloseHints();
            cells[i].id = i;
            cells[i].retained = i % 3 == 1;
            cells[i].info.m_pathParent = &cells[0].info;
            cells[i].putOnClosedList(closed);
        }
        CHECK(closed.m_hintCount == n);
        const int removed = gap >= 0 && !mismatch ? n - gap : -1;
        if (removed >= 0) cells[removed].removeFromClosedList(closed);
        if (mismatch) closed.m_hints[n - gap - 1].cell = &cells[0];

        std::vector<unsigned> trace, expected;
        for (int i = n; i >= 0; --i)
            if (i != removed) expected.push_back(i);
        const auto before = pilot.frontierDrains, batches = pilot.frontierQuads;
        releaseTrace = &trace;
        CHECK(PathfindCell::releaseClosedList(closed) == static_cast<int>(expected.size()));
        releaseTrace = nullptr;
        CHECK(trace == expected && closed.empty() && closed.m_hintCount < 0);
        CHECK(pilot.frontierDrains - before == static_cast<unsigned>(mismatch ? gap : n - (removed >= 0)));
        if (gap < 0)
            CHECK(pilot.frontierQuads - batches == static_cast<unsigned>(n > lead ? (n - lead) / 4 : 0));
        if (n == lead + 4 && gap >= 0 && gap < 4) CHECK(pilot.frontierQuads == batches);

        auto *freeHead = PathfindCellInfo::s_firstFree;
        for (int i = 0; i <= n; ++i) {
            auto &c = cells[i];
            if (i == removed) {
                CHECK(c.m_info == &c.info && c.info.m_pathParent == &cells[0].info);
            } else if (c.retained) {
                CHECK(c.m_info == &c.info && !c.info.m_pathParent && !c.info.m_isFree);
            } else {
                CHECK(!c.m_info && c.info.m_isFree && freeHead == &c.info);
                freeHead = freeHead->m_pathParent;
            }
        }
        CHECK(!freeHead);
        PathfindCellInfo::s_firstFree = nullptr;
    }
    trackFreeStack = false;
#if RETAIL_COMPATIBLE_PATHFINDING
    // Policy or recovery can change after hints have been recorded.
    for (bool fixed : {false, true}) {
        PathfindCell cells[lead + 4];
        closed.beginCloseHints();
        for (auto &cell : cells) cell.putOnClosedList(closed);
        const auto before = pilot.frontierDrains;
        s_useFixedPathfinding = fixed;
        s_forceCleanCells = fixed;
        CHECK(PathfindCell::releaseClosedList(closed) == lead + 4 && closed.empty());
        CHECK(pilot.frontierDrains == before);
        s_useFixedPathfinding = true;
        s_forceCleanCells = false;
    }
#endif
    pilot.frontier = false;
}

// The linked prefix contains a single item, indistinguishable by links
// alone from an entry in the journal. Reprice before unlink as a ray does.
static void journalReopens()
{
    enum Exit { Direct, Observe, Goal, Scalar, Prefix, Empty, Recovery };
    auto &pilot = pathfindLanes();
    pilot.frontier = trackFreeStack = true;
    for (Exit exitMode : {Direct, Observe, Goal, Scalar, Prefix, Empty, Recovery}) {
#if !RETAIL_COMPATIBLE_PATHFINDING
        if (exitMode == Recovery) continue;
#endif
        PathfindCellList open, closed;
        PathfindCell cells[7];
        PathfindCellInfo *previous = nullptr;
        const auto before = pilot;
        CHECK(!PathfindCellInfo::s_firstFree);
        for (unsigned i = 0; i < 7; ++i) {
            auto &c = cells[i];
            c.id = i;
            c.info.m_pathParent = &cells[0].info;
            c.info.m_costSoFar = static_cast<UnsignedShort>(65535u - i);
            c.retained = i == 0 || i == 2 || i == 3;
            c.setTotalCost(65536u + 100 + i);
            if (!i) c.putOnClosedList(closed);
            else c.putOnSortedOpenList(open);
        }
        CHECK(PathfindCell::beginOpenBuckets(open) && open.beginSearchStream());
        closed.beginCloseJournal(); // Missing hint storage cannot activate.
        CHECK(closed.m_journalLive < 0);
        closed.beginCloseHints();
        closed.beginCloseJournal();
        const auto pop = [&](unsigned id) {
            CHECK(PathfindCell::popFrontier(open, closed, cells + 5, previous) == cells + id);
            CHECK(!cells[id].info.m_open && cells[id].info.m_closed == (id != 5));
        };
        const auto reopen = [&](unsigned id, unsigned cost) {
            cells[id].setTotalCost(65536u + cost);
            cells[id].removeFromClosedList(closed);
            CHECK(!cells[id].info.m_closed && !cells[id].info.m_open);
            CHECK(cells[id].putOnFrontier(open));
        };
        for (unsigned id : {1u, 2u, 3u, 4u}) pop(id);
        reopen(2, 9); pop(2);
        reopen(4, 8); pop(4);
        reopen(3, 1000);
        reopen(2, 6); pop(2);
        CHECK(closed.m_journalLive == 3 && closed.m_hintCount == 7);
        CHECK(closed.m_head == cells && !cells[0].getPrevOpen());
        std::vector<unsigned> expected = {5, 6, 3, 2, 4, 1, 0};
        if (exitMode == Prefix || exitMode == Empty) {
            reopen(0, 1004);
            CHECK(!closed.m_head && !closed.empty() && closed.m_journalLive == 3);
            expected = {5, 6, 3, 0, 2, 4, 1};
            if (exitMode == Empty) {
                reopen(2, 1001); reopen(4, 1002); reopen(1, 1003);
                CHECK(closed.empty() && closed.m_journalLive == 0);
                expected = {5, 6, 3, 2, 4, 1, 0};
            }
        } else if (exitMode == Goal) {
            pop(5);
            CHECK(closed.m_journalLive < 0);
            expected = {6, 3, 2, 4, 1, 0, 5};
        } else if (exitMode == Scalar) {
            CHECK(open.popStreamHead() == cells + 5);
            cells[5].putOnClosedList(closed);
            CHECK(closed.m_journalLive < 0);
            expected = {6, 3, 5, 2, 4, 1, 0};
        } else if (exitMode == Observe) {
            PathfindCell *last = nullptr;
            auto *current = closed.getHead();
            CHECK(closed.m_journalLive < 0);
            for (unsigned id : {2u, 4u, 1u, 0u}) {
                CHECK(current == cells + id && current->getPrevOpen() == last);
                last = current;
                current = current->getNextOpen();
            }
            CHECK(!current);
            // After observation a ray must remove from the rebuilt links.
            reopen(4, 1001);
            CHECK(cells[2].getNextOpen() == cells + 1 && cells[1].getPrevOpen() == cells + 2);
            expected = {5, 6, 3, 4, 2, 1, 0};
        }

        std::vector<unsigned> trace;
        releaseTrace = &trace;
        int charged = PathfindCell::releaseOpenList(open);
#if RETAIL_COMPATIBLE_PATHFINDING
        s_forceCleanCells = exitMode == Recovery;
#endif
        if (closed.empty()) closed.endCloseHints();
        else charged += PathfindCell::releaseClosedList(closed);
#if RETAIL_COMPATIBLE_PATHFINDING
        s_forceCleanCells = false;
#endif
        if (exitMode == Goal) cells[5].releaseInfo();
        releaseTrace = nullptr;
        CHECK(charged == (exitMode == Goal ? 6 : 7));
        CHECK(trace == expected && closed.empty() && closed.m_journalLive < 0);
        CHECK(pilot.journalCloses - before.journalCloses == 7);
        CHECK(pilot.journalReopens - before.journalReopens == (exitMode == Empty ? 7u : 4u));
        CHECK(pilot.journalDrains - before.journalDrains == (exitMode == Direct || exitMode == Prefix ? 3u : 0u));
        CHECK(pilot.journalMaterialized - before.journalMaterialized ==
            (exitMode == Observe || exitMode == Goal || exitMode == Scalar || exitMode == Recovery ? 3u : 0u));
        auto *freeHead = PathfindCellInfo::s_firstFree;
        for (auto i = expected.rbegin(); i != expected.rend(); ++i) {
            auto &c = cells[*i];
            if (c.retained) {
                CHECK(c.m_info == &c.info && !c.info.m_isFree && !c.info.m_pathParent);
                CHECK(c.info.m_costSoFar == 65535u - c.id);
            } else {
                CHECK(!c.m_info && c.info.m_isFree && freeHead == &c.info);
                freeHead = freeHead->m_pathParent;
            }
        }
        CHECK(!freeHead);
        PathfindCellInfo::s_firstFree = nullptr;
    }
    pilot.frontier = trackFreeStack = false;
}

static void journalCapacity()
{
    auto &pilot = pathfindLanes();
    pilot.frontier = true;
    PathfindCellList open, closed;
    for (bool forcedReset : {true, false}) {
        PathfindCell cells[3];
        PathfindCellInfo *previous = nullptr;
        for (unsigned i = 0; i < 3; ++i) {
            cells[i].id = i;
            cells[i].setTotalCost(i);
            cells[i].putOnSortedOpenList(open);
        }
        CHECK(PathfindCell::beginOpenBuckets(open) && open.beginSearchStream());
        closed.beginCloseHints();
        closed.beginCloseJournal();
        CHECK(PathfindCell::popFrontier(open, closed, nullptr, previous) == cells);
        if (forcedReset) {
            // A forced reset discards owners before abandoning list state.
            closed.m_hints[0] = {nullptr, nullptr};
            closed.reset();
            open.reset();
            CHECK(closed.empty() && closed.m_journalLive < 0 && closed.m_hintCount < 0);
            continue;
        }
        // Keep the oldest entry live while a single cell fills the buffer.
        for (int i = 1; i < PathfindCellList::HintCapacity; ++i) {
            if (i > 1) {
                cells[1].removeFromClosedList(closed);
                CHECK(cells[1].putOnFrontier(open));
            }
            CHECK(PathfindCell::popFrontier(open, closed, nullptr, previous) == cells + 1);
        }
        CHECK(closed.m_hintCount == PathfindCellList::HintCapacity && closed.m_journalLive == 2);
        const auto before = pilot.journalMaterialized;
        CHECK(PathfindCell::popFrontier(open, closed, nullptr, previous) == cells + 2);
        CHECK(pilot.journalMaterialized == before + 2 && closed.m_journalLive < 0);
        CHECK(closed.getHead() == cells + 2 && cells[2].getNextOpen() == cells + 1);
        CHECK(cells[1].getNextOpen() == cells && cells[0].getPrevOpen() == cells + 1);
        std::vector<unsigned> trace;
        releaseTrace = &trace;
        CHECK(PathfindCell::releaseOpenList(open) == 0);
        CHECK(PathfindCell::releaseClosedList(closed) == 3);
        releaseTrace = nullptr;
        CHECK((trace == std::vector<unsigned>{2, 1, 0}));
    }
    pilot.frontier = false;
}

struct Search
{
    static constexpr unsigned capacity = 1024;
    PathfindCellList open, closed;
    std::array<PathfindCell,capacity+1> cells;
    unsigned reopens = 0, reprices = 0, failed = 0, popped = 0, streamed = 0;
    bool stream = false;
    bool frontier = false;
    PathfindCellInfo *previous = nullptr;

    Search()
    {
        for (unsigned i = 0; i <= capacity; ++i) cells[i].id = i;
        cells.back().m_info = nullptr;
    }

    void insert(unsigned id, unsigned cost)
    {
        PathfindCell &c = cells[id];
        if (!c.allocateInfo({int(id), 0})) { CHECK(id == capacity); ++failed; return; }
        c.setTotalCost(cost); // Match the ray's write-before-unlink order.
        if (c.info.m_closed) { ++reopens; c.removeFromClosedList(closed); }
        if (c.info.m_open) { ++reprices; c.removeFromOpenList(open); }
        if (frontier && stream) {
            CHECK(c.putOnFrontier(open));
        } else {
            c.putOnSortedOpenList(open);
        }
    }

    unsigned pop()
    {
        auto *head = open.getHead();
        CHECK(head && head->info.m_open);
        ++popped;
        if (stream && frontier) {
            CHECK(PathfindCell::popFrontier(open, closed, nullptr, previous) == head);
            CHECK(!head->info.m_open && head->info.m_closed);
            if (closed.m_journalLive >= 0) {
                CHECK(!closed.empty() && !head->info.m_prevOpen && !head->info.m_nextOpen);
            } else {
                CHECK(closed.getHead() == head);
            }
            ++streamed;
            return head->id;
        }
        if (stream) {
            CHECK(open.popStreamHead() == head);
            ++streamed;
        } else {
            head->removeFromOpenList(open);
        }
        CHECK(!head->info.m_open && !head->info.m_closed);
        CHECK(!head->getNextOpen() && !head->getPrevOpen());
        head->putOnClosedList(closed);
        return head->id;
    }

    std::vector<unsigned> cleanup()
    {
        std::vector<unsigned> trace;
        releaseTrace = &trace;
        const int openCount = PathfindCell::releaseOpenList(open);
        const int closedCount = PathfindCell::releaseClosedList(closed);
        releaseTrace = nullptr;
        CHECK(openCount + closedCount == capacity && trace.size() == capacity);
        CHECK(open.empty() && closed.empty() && !PathfindCell::active(open));
        return trace;
    }
};

static void compareLinks(const PathfindCellList &a, const PathfindCellList &b)
{
    auto *i = a.getHead(), *j = b.getHead();
    PathfindCell *previous = nullptr;
    unsigned count = 0;
    for (; i && j; i = i->getNextOpen(), j = j->getNextOpen()) {
        CHECK(++count <= Search::capacity);
        CHECK(i->id == j->id && i->getTotalCost() == j->getTotalCost());
        CHECK(j->getPrevOpen() == previous);
        previous = j;
    }
    CHECK(!i && !j);
}

static void longSearch(bool stream, bool frontier = false, bool journal = false)
{
    Search sorted, buckets;
    const auto beforeJournal = pathfindLanes();
    const unsigned iterations = journal ? 34000u : 180000u;
    buckets.frontier = pathfindLanes().frontier = frontier;
    std::mt19937 rng(237912);
    const auto migrate = [&]() {
        CHECK(PathfindCell::beginOpenBuckets(buckets.open));
        if (stream) CHECK(buckets.open.beginSearchStream());
        buckets.stream = stream;
        if (journal) {
            buckets.closed.beginCloseHints();
            buckets.closed.beginCloseJournal();
            CHECK(buckets.closed.m_journalLive == 0);
        }
    };
    const auto insert = [&](unsigned id, unsigned cost) {
        sorted.insert(id, cost);
        buckets.insert(id, cost);
        CHECK(sorted.open.getHead()->id == buckets.open.getHead()->id);
    };
    for (unsigned i = 0; i < Search::capacity; ++i) insert(i, variedCost(rng, i));
    const unsigned before = bucketAllocations;
    for (unsigned i = 0; i < iterations; ++i) {
        if (i == 2048) {
            migrate();
            if (!journal) buckets.closed.beginCloseHints();
            CHECK(buckets.closed.m_hintCount == 0);
        }
        CHECK(sorted.pop() == buckets.pop());
        CHECK(sorted.open.empty() == buckets.open.empty());
        if (i == (journal ? 15000u : 55000u)) {
            // Temporary empty frontier before a layer/ray refills it.
            while (!sorted.open.empty()) CHECK(sorted.pop() == buckets.pop());
            CHECK(buckets.open.empty() && PathfindCell::active(buckets.open));
            for (unsigned k = 0; k < Search::capacity; ++k) insert(k, 65536 + (k & 1));
        }
        for (unsigned j = 0; j < (i % 3 ? 1u : 2u); ++j) {
            const unsigned id = rng() % Search::capacity;
            insert(id, variedCost(rng, i+j));
        }
        if (i % 13 == 0) insert(Search::capacity, 0);
        if (i % 19 == 0) {
            const unsigned id = sorted.open.getHead()->id;
            insert(id, sorted.cells[id].getTotalCost() + 65536); // Head moves to end of tie.
        }
        if (i > 2048 && i % 8192 == 0) {
            PathfindCell::finishOpenBuckets(buckets.open);
            compareLinks(sorted.open, buckets.open);
            compareLinks(sorted.closed, buckets.closed);
            CHECK(sorted.open.m_tail->id == buckets.open.m_tail->id);
            for (auto *c = buckets.open.getHead(); c; c = c->getNextOpen()) {
                auto *next = c->getNextOpen();
                if (!next || next->getTotalCost() != c->getTotalCost())
                    CHECK(buckets.open.m_directory.predecessor(c->getTotalCost()) == c);
            }
            migrate();
        }
    }
    CHECK(bucketAllocations == before + 1);
    CHECK(sorted.popped == buckets.popped && sorted.popped >= iterations);
    CHECK(buckets.streamed == (stream ? buckets.popped - 2048 : 0u));
    CHECK(sorted.reopens && sorted.reopens == buckets.reopens);
    CHECK(sorted.reprices && sorted.reprices == buckets.reprices);
    CHECK(sorted.failed && sorted.failed == buckets.failed);
    CHECK(PathfindCell::active(buckets.open));
    const auto expected = sorted.cleanup();
    CHECK(buckets.cleanup() == expected);
    const auto &now = pathfindLanes();
    const auto closes = now.journalCloses - beforeJournal.journalCloses;
    CHECK(closes == (journal ? buckets.streamed : 0u));
    if (journal) {
        CHECK(now.journalMaterialized > beforeJournal.journalMaterialized);
        CHECK(now.journalReopens > beforeJournal.journalReopens);
        CHECK(closes == (now.journalMaterialized - beforeJournal.journalMaterialized) +
            (now.journalReopens - beforeJournal.journalReopens) + (now.journalDrains - beforeJournal.journalDrains));
    }
    pathfindLanes().frontier = false;
}
#endif

static void closeLocality()
{
    PathfindCellList closed;
    PathfindCell cells[64];
    PathfindCellInfo nextFree;
    PathfindCellInfo::s_firstFree = &nextFree;
    std::vector<const void *> hints;
    std::vector<unsigned> released;
    prefetchTrace = &hints;
    releaseTrace = &released;
    for (unsigned i = 0; i < 64; ++i) cells[i].id = i;
    cells[0].putOnClosedList(closed); // Already live when hints activate.
    CHECK(hints.empty());
    closed.beginCloseHints();
#if !defined(MEMORYPOOL_OVERRIDE_MALLOC)
    CHECK(closed.m_hintCount == 0 && closed.m_hints);
    // Reopen a cell often enough to fill the bounded stream. The next
    // close must start a fresh suffix without disturbing the old tail.
    PathfindCellInfo::s_firstFree = nullptr;
    for (int i = 0; i < PathfindCellList::HintCapacity; ++i) {
        cells[1].putOnClosedList(closed);
        cells[1].removeFromClosedList(closed);
    }
    CHECK(closed.m_hintCount == PathfindCellList::HintCapacity && hints.empty());
    PathfindCellInfo::s_firstFree = &nextFree;
#else
    CHECK(!closed.m_hints && closed.m_hintCount < 0);
    closed.beginCloseJournal();
    CHECK(closed.m_journalLive < 0);
#endif
    for (unsigned i = 1; i < 64; ++i) cells[i].putOnClosedList(closed);
#if !defined(MEMORYPOOL_OVERRIDE_MALLOC)
    CHECK(closed.m_hintCount == 63 && hints.size() == 126);
    CHECK(hints.front() == &nextFree);
#else
    CHECK(hints.empty());
#endif
    CHECK(PathfindCellInfo::s_firstFree == &nextFree);
    PathfindCellInfo::s_firstFree = nullptr;
    // Skip one removed close and an older duplicate close at cleanup.
    cells[62].removeFromClosedList(closed);
    cells[61].removeFromClosedList(closed);
    cells[61].putOnClosedList(closed);
    hints.clear();
    CHECK(PathfindCell::releaseClosedList(closed) == 63 && closed.empty());
    CHECK(released.size() == 63 && released[0] == 61 && released[1] == 63);
    for (unsigned i = 2; i < 63; ++i) CHECK(released[i] == 62 - i);
    CHECK(closed.m_hintCount < 0);
#if !defined(MEMORYPOOL_OVERRIDE_MALLOC)
    // First three live heads match history slots 64, 63 and 60.
    const unsigned lead = PathfindCellList::LookAhead;
    CHECK(hints.size() == 3 * (63 - lead - 1));
    CHECK(hints[0] == &cells[64 - lead] && hints[1] == &cells[64 - lead].info);
    CHECK(hints[3] == &cells[63 - lead] && hints[6] == &cells[60 - lead]);
#else
    CHECK(hints.empty());
#endif
    // A forced reset abandons nonempty history. A later ordinary list
    // cannot observe those addresses, even when the backing store is reused.
    hints.clear();
    closed.beginCloseHints();
    cells[62].putOnClosedList(closed);
    closed.reset();
    CHECK(closed.m_hintCount < 0 && hints.empty());
    PathfindCell reopened;
    closed.beginCloseHints();
    reopened.putOnClosedList(closed);
    reopened.removeFromClosedList(closed);
    CHECK(closed.empty());
    closed.endCloseHints();
    PathfindCellInfo::s_firstFree = &nextFree;
    reopened.putOnClosedList(closed);
    CHECK(PathfindCell::releaseClosedList(closed) == 1 && hints.empty());
    PathfindCellInfo::s_firstFree = nullptr;
    prefetchTrace = nullptr;
    releaseTrace = nullptr;
}

// The extracted methods use independent, non-contiguous records. Exercise
// the production compact representation separately with a real array base.
struct CompactInfo : PathfindCompactRoute<CompactInfo, PathfindCell, ICoord2D, unsigned, INVALID_ID>
{
    static inline CompactInfo *s_infoArray;
    static inline ObjectIDs *s_objectIDs;
};

static void compactRouteRecords()
{
    static_assert(sizeof(void *) != 8 || sizeof(CompactInfo) == 32);
    static_assert(std::is_trivially_default_constructible_v<CompactInfo> &&
                  std::is_trivially_destructible_v<CompactInfo>);
    static_assert(CompactInfo::MaxCapacity == 262143);
    CompactInfo prior{};
    prior.m_isFree = true;
    std::vector<CompactInfo> pool(CompactInfo::MaxCapacity);
    std::vector<CompactInfo::ObjectIDs> ids(pool.size());
    for (unsigned count : {1u, 30000u, 150000u, 262143u}) {
        // A replacement is prepared while the old base is still published.
        CompactInfo::s_infoArray = &prior;
        CompactInfo::initializeFreeRecords(pool.data(), count);
        CHECK(CompactInfo::s_infoArray == &prior && prior.m_isFree && !prior.pathParent());
        CompactInfo::s_infoArray = pool.data();
        CompactInfo *head = pool.data();
        for (unsigned i = 0; i < count; ++i) {
            CHECK(head == &pool[i] && head->m_isFree);
            CHECK(!head->previousOpen() && !head->m_nextOpen);
            head = head->pathParent();
        }
        CHECK(!head);
    }

    CompactInfo::s_objectIDs = ids.data();
    constexpr unsigned at[] = {0, 1, 29999, 65534, 65535, 131070, 131071, 149999, 262142};
    constexpr unsigned n = sizeof(at) / sizeof(at[0]);
    PathfindCellInfo plain[n] = {};
    PathfindCell owner;
    const auto link = [&](const PathfindCellInfo *p) -> CompactInfo * {
        return p ? &pool[at[p - plain]] : nullptr;
    };
    std::mt19937 random(67123u);
    const auto pick = [&]() -> PathfindCellInfo * {
        const unsigned i = random() % (n + 1);
        return i == n ? nullptr : &plain[i];
    };
    for (unsigned key = 0; key <= 65535; ++key) {
        PathfindCellInfo &ref = plain[key % n];
        CompactInfo &r = *link(&ref);
        r.m_cell = ref.m_cell = &owner;
        r.m_pos = ref.m_pos = {INT_MIN, INT_MAX};
        r.m_openBucketCost = ref.m_openBucketCost = key;
        r.m_totalCost = ref.m_totalCost = static_cast<unsigned short>(key + 1);
        r.m_costSoFar = ref.m_costSoFar = static_cast<unsigned short>(~key);
        r.m_routeStep = ref.m_routeStep = key & 15;
        r.m_isFree = ref.m_isFree = (key & 16) != 0;
        r.m_open = ref.m_open = (key & 32) != 0;
        r.m_closed = ref.m_closed = (key & 64) != 0;
        r.m_obstacleIsFence = ref.m_obstacleIsFence = (key & 128) != 0;
        r.m_obstacleIsTransparent = ref.m_obstacleIsTransparent = (key & 256) != 0;
        r.m_blockedByAlly = ref.m_blockedByAlly = (key & 512) != 0;
        // Poison every field before a claim. The first partial write must
        // not resurrect an occupant from the previous use of this slot.
        auto &row = r.editObjectIDs();
        CHECK(&row == &ids[at[key % n]]);
        row = {11, 22, 33, 44};
        r.resetObjectIDs();
        CHECK(!r.m_hasObjectIDs && row.m_goalUnitID == 11 && row.m_obstacleID == 44);
        CHECK(r.objectIDs().m_goalUnitID == INVALID_ID && r.objectIDs().m_posUnitID == INVALID_ID);
        CHECK(r.objectIDs().m_goalAircraftID == INVALID_ID && r.objectIDs().m_obstacleID == INVALID_ID);
        ref.m_goalUnitID = ref.m_posUnitID = ref.m_goalAircraftID = ref.m_obstacleID = INVALID_ID;
        switch (key % 4) {
        case 0: r.editObjectIDs().m_goalUnitID = ref.m_goalUnitID = UINT_MAX; break;
        case 1: r.editObjectIDs().m_posUnitID = ref.m_posUnitID = 0x80000000u; break;
        case 2: r.editObjectIDs().m_goalAircraftID = ref.m_goalAircraftID = 0x7fffffffu; break;
        case 3: r.editObjectIDs().m_obstacleID = ref.m_obstacleID = 0x10000u; break;
        }
        if (key & 4)
            r.editObjectIDs().m_goalUnitID = ref.m_goalUnitID = key;
        r.setPreviousOpen(link(ref.m_prevOpen = pick()));
        r.setPathParent(link(ref.m_pathParent = pick()));
        r.m_nextOpen = link(ref.m_nextOpen = pick());
        CHECK(r.previousOpen() == link(ref.m_prevOpen) && r.pathParent() == link(ref.m_pathParent));
        CHECK(r.m_nextOpen == link(ref.m_nextOpen));
        if (r.m_nextOpen) CHECK(r.m_nextOpen->m_cell == ref.m_nextOpen->m_cell);
        CHECK(r.m_cell == ref.m_cell && r.m_pos.x == ref.m_pos.x && r.m_pos.y == ref.m_pos.y);
        CHECK(r.m_openBucketCost == ref.m_openBucketCost && r.m_totalCost == ref.m_totalCost);
        CHECK(r.m_costSoFar == ref.m_costSoFar && r.m_routeStep == ref.m_routeStep);
        CHECK(r.m_open == ref.m_open && r.m_closed == ref.m_closed && r.m_isFree == ref.m_isFree);
        CHECK(r.m_obstacleIsFence == ref.m_obstacleIsFence && r.m_blockedByAlly == ref.m_blockedByAlly);
        CHECK(r.m_obstacleIsTransparent == ref.m_obstacleIsTransparent);
        CHECK(r.objectIDs().m_goalUnitID == ref.m_goalUnitID && r.objectIDs().m_posUnitID == ref.m_posUnitID);
        CHECK(r.objectIDs().m_goalAircraftID == ref.m_goalAircraftID && r.objectIDs().m_obstacleID == ref.m_obstacleID);
    }
    CompactInfo::s_infoArray = nullptr;
    CompactInfo::s_objectIDs = nullptr;
}

int main()
{
    compactRouteRecords();
    closeLocality();
    checkMigration();
#if !defined(MEMORYPOOL_OVERRIDE_MALLOC)
    streamBoundaries();
    frontierBoundaries();
    freshFrontier();
    frontierDrainWindows();
    journalReopens();
    journalCapacity();
    longSearch(false);
    longSearch(true);
    longSearch(true, true);
    longSearch(true, true, true);
#endif
#if RETAIL_COMPATIBLE_PATHFINDING
    {
        // The retail traversal stops at its cap even when this breaks sort
        // order. It neither builds a tail nor consults the fixed directory.
        PathfindCellList list;
        PathfindCell cells[4];
        cells[0].setTotalCost(10);
        cells[0].putOnSortedOpenList(list);
        CHECK(list.m_directory.predecessor(10) == &cells[0]);
        cells[0].info.m_open = false;
        list.reset(); // Simulate forced cleanup of a non-empty list.
        CHECK(!list.m_directory.predecessor(65535));
        s_useFixedPathfinding = false;
        cells[0].info.m_open = true;
        list.reset(&cells[0]);
        for (unsigned i = 1; i < 4; ++i)
        {
            cells[i].setTotalCost(10 * (i + 1));
            cells[i].putOnSortedOpenList(list);
        }
        CHECK(list.getHead() == &cells[0] && !list.m_tail);
        CHECK(cells[0].getNextOpen() == &cells[1]);
        CHECK(cells[1].getNextOpen() == &cells[3]);
        CHECK(cells[3].getNextOpen() == &cells[2]);
        CHECK(!cells[2].getNextOpen() && !list.m_directory.predecessor(65535));
        cells[3].removeFromOpenList(list);
        CHECK(cells[1].getNextOpen() == &cells[2] && !list.m_tail);
        CHECK(PathfindCell::releaseOpenList(list) == 3 && list.empty());
        CHECK(!s_forceCleanCells);
        s_useFixedPathfinding = true;
    }
#endif
    for (unsigned cost : {32767u, 32768u, 32769u})
    {
        Fixture<96> f; CHECK(!f.list.canReverseSort(f.cells[0]));
        f.insert(0, 32768); f.insert(1, 32768); f.cells[2].setTotalCost(cost);
        CHECK(f.list.canReverseSort(f.cells[2]) == (cost >= 32768));
        f.insert(2, cost);
        if (cost < 32768) CHECK(f.list.m_head == &f.cells[2]);
        else CHECK(f.list.m_tail == &f.cells[2]);
        f.remove(1, 65536); f.insert(1, cost); f.release();
    }
    {
        Fixture<96> f;
        const unsigned inputs[] = {65535, 65536, 65537, 0, 65535, 65536, 131073, 1};
        for (unsigned i = 0; i < 8; ++i)
        {
            f.insert(i, inputs[i]);
            CHECK(f.cells[i].getTotalCost() == static_cast<UnsignedShort>(inputs[i]));
        }
        CHECK(f.list.m_head == &f.cells[1]); f.remove(0, 65536); f.insert(0, 65537); f.release();
    }
    {
        Fixture<96> f;
        // Across bitmap boundaries, ties, empty buckets, and the top bit.
        const unsigned inputs[] = {63, 64, 4095, 4096, 32767, 32768, 65535,
            64, 65599, 65536, UINT_MAX, 0, 4096};
        for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); ++i) f.insert(i, inputs[i]);
        f.remove(0, 64); f.remove(1, 4096); f.remove(7, 65535);
        f.remove(2, 4096); f.remove(3, 4095); f.remove(5, 0); f.remove(6, 63);
        f.insert(0, 64); f.insert(1, 65536 + 64); f.insert(7, 64);
        f.insert(2, 4095); f.insert(3, 4096); f.insert(5, 32768); f.insert(6, 65535);
        f.pop(); f.pop();
        f.release(); f.restoreReleased();
        f.insert(0, 65535); f.insert(1, 0); f.insert(2, 65536 + 4096);
        while (!f.oracle.empty()) f.pop();
        f.list.reset(); f.check();
    }
    for (unsigned seed : {3u, 17u, 97u})
    {
        Fixture<96> f; std::mt19937 random(seed);
        for (unsigned operation = 0; operation < 3000; ++operation)
        {
            const unsigned id = random() % f.cells.size();
            if (f.present[id]) f.remove(id, variedCost(random, operation));
            if (random() % 4) f.insert(id, operation % 3 ? random() % 8 : random());
        }
        f.release();
    }
    {
        // Two independently owned, realistic-sized lists with interleaved work.
        Fixture<1280> a, b; std::mt19937 random(80139u);
        for (unsigned i = 0; i < 1100; ++i)
        {
            a.insert(i, variedCost(random, i));
            b.insert(i, variedCost(random, i + 1));
            if ((i & 31u) == 0) { a.check(); b.check(); }
        }
        CHECK(a.oracle.size() >= 1024 && b.oracle.size() >= 1024);
        for (unsigned operation = 0; operation < 2400; ++operation)
        {
            Fixture<1280> &f = random() & 1u ? a : b;
            Fixture<1280> &other = &f == &a ? b : a;
            const unsigned id = random() % f.cells.size();
            if ((random() % 8) == 0 && !f.oracle.empty()) f.pop();
            else if (f.present[id]) f.remove(id, variedCost(random, operation));
            else f.insert(id, variedCost(random, operation));
            if ((operation & 15u) == 0) other.check();
        }
        a.check(); b.check();
        a.release(); b.check(); // Releasing one list must not disturb the other.
        a.restoreReleased(); b.check();
        for (unsigned i = 0; i < 64; ++i) a.insert(i, variedCost(random, i));
        b.check();
        while (!a.oracle.empty()) a.pop();
        a.list.reset(); a.check(); b.check();
        b.release(); a.check();
    }
    std::puts("PASS: extracted fixed open-list order, directory, mutation, release and reuse");
}
#endif
