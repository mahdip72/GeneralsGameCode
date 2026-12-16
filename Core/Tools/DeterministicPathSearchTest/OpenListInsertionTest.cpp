// Production bodies/accessors are extracted at configure time. These substitutes
// expose only used storage/services; this is not a full game ABI/runtime fixture.
#include <algorithm>
#include <array>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
#include "../../GameEngine/Include/GameLogic/PathfindOpenDirectory.h"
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
class PathfindCell;
struct PathfindCellInfo
{
#include "OpenListCosts.inc"
    Bool m_open = false, m_closed = false;
    PathfindCellInfo *m_nextOpen = nullptr, *m_prevOpen = nullptr;
    PathfindCell *m_cell = nullptr;
};
#include "OpenListCellList.inc"
class PathfindCell
{
public:
    PathfindCellInfo info{};
    PathfindCellInfo *m_info = &info;
    unsigned id = 0;
    PathfindCell() { info.m_cell = this; }
#include "OpenListAccessors.inc"
    UnsignedInt getTotalCostDifference(PathfindCell&) const;
    void forwardInsertionSort(PathfindCellList&, PathfindCell * = nullptr);
    void forwardInsertionSortRetailCompatible(PathfindCellList&);
    void reverseInsertionSort(PathfindCellList&);
    void putOnSortedOpenList(PathfindCellList&);
    void removeFromOpenList(PathfindCellList&);
    static Int releaseOpenList(PathfindCellList&);
    void releaseInfo() { m_info = nullptr; }
};
#include "OpenListMethods.inc"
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

int main()
{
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
