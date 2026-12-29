// Differential contract for the native sleepy scheduler. Production methods
// are extracted separately from each title at CMake configure time. The oracle
// below models the legacy heap scan and swap-based sift on valid heap indices.
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <random>
#include <utility>
#include <vector>
#include "GameLogic/SleepyHeapPriorities.h"

#if !defined(_WIN64) || !defined(DIRECT_UPDATEMODULE_ACCESS) || defined(ALLOW_NONSLEEPY_UPDATES)
#error This fixture must exercise the native direct-access paths.
#endif
#define USE_PERF_TIMER(...)
#define DEBUG_ASSERTCRASH(...)
using std::size_t;
typedef int Int;
typedef unsigned int UnsignedInt;
typedef bool Bool;
const Bool FALSE = false, TRUE = true;

struct Object;
struct UpdateModuleInterface { virtual ~UpdateModuleInterface() = default; };
struct BehaviorModule {
    virtual ~BehaviorModule() = default;
    virtual UpdateModuleInterface* getUpdate() { return nullptr; }
};
static std::vector<int> erased;
#if defined(TEST_ZH_UPDATE_STREAM) && !defined(_M_ARM64EC)
static std::vector<std::pair<int, int>> *indexWrites;
#endif
struct UpdateModule : BehaviorModule, UpdateModuleInterface {
    int id = -1, index = -1;
    unsigned priority = 0;
    Object* owner = nullptr;
    UpdateModuleInterface* getUpdate() override { return this; }
    unsigned friend_getPriority() const { return priority; }
    Object* friend_getObject() const { return owner; }
    int friend_getIndexInLogic() const { return index; }
    void friend_setIndexInLogic(int value) {
        index = value;
#if defined(TEST_ZH_UPDATE_STREAM) && !defined(_M_ARM64EC)
        if (indexWrites) indexWrites->emplace_back(id, value);
#endif
        if (value == -1) erased.push_back(id);
    }
};
using UpdateModulePtr = UpdateModule*;
struct Object {
    std::vector<BehaviorModule*> modules;
    BehaviorModule** getBehaviorModules() { return modules.data(); }
};
struct GameLogic {
    std::vector<UpdateModulePtr> m_sleepyUpdates;
    rts::SleepyHeapPriorities m_sleepyPriorities;
    void validateSleepyUpdate() const {}
    void eraseSleepyUpdate(Int);
    Int rebalanceParentSleepyUpdate(Int);
    Int rebalanceChildSleepyUpdate(Int);
    void rebalanceSleepyUpdate(Int);
    void remakeSleepyUpdate();
    void collectAndErase(Object*);
};
// Only the x64 Zero Hour method calls this gate. Exercise both
// selections within one process while preserving the production method.
#if defined(_M_X64)
namespace zh_update {
    static bool enabled;
    static unsigned enabledChecks;
#if defined(TEST_ZH_UPDATE_STREAM) && !defined(_M_ARM64EC)
    static bool prefixEnabled;
    static unsigned attempts, reuses;
    inline bool schedulePrefixEnabled() { return prefixEnabled; }
    inline void recordSchedulePrefix(bool reused) {
        ++attempts;
        if (reused) ++reuses;
    }
#endif
    inline bool wakePathEnabled() {
        if (enabled) ++enabledChecks;
        return enabled;
    }
}
#endif
#include "SleepyProduction.inc"

static void require(bool condition, int trial, const char* what) {
    if (!condition) {
        std::fprintf(stderr, "sleepy scheduler trial %d: %s\n", trial, what);
        std::exit(1);
    }
}

// Uses the original scan-first selection, 256 cap, reverse removal order,
// and swap-at-each-step heap semantics, without the original pointer UB on
// an empty vector. It deliberately does not call production heap helpers.
struct Legacy {
    std::vector<int> heap, position, owner;
    std::vector<unsigned> priority;

    int down(int i) {
        while (2 * i + 1 < static_cast<int>(heap.size())) {
            int child = 2 * i + 1;
            if (child + 1 < static_cast<int>(heap.size()) &&
                priority[heap[child]] > priority[heap[child + 1]])
                ++child;
            if (priority[heap[i]] <= priority[heap[child]]) break;
            std::swap(heap[i], heap[child]);
            position[heap[i]] = i;
            position[heap[child]] = child;
            i = child;
        }
        return i;
    }
    int up(int i) {
        while (i > 0) {
            int parent = (i - 1) / 2;
            if (priority[heap[parent]] <= priority[heap[i]]) break;
            std::swap(heap[parent], heap[i]);
            position[heap[parent]] = parent;
            position[heap[i]] = i;
            i = parent;
        }
        return i;
    }
    void remake() {
        for (int i = static_cast<int>(heap.size()) / 2; i >= 0; --i)
            down(i);
    }
    void erase(int index) {
        int removed = heap[index];
        int tail = heap.back();
        position[removed] = -1;
        heap.pop_back();
        if (index < static_cast<int>(heap.size())) {
            heap[index] = tail;
            position[tail] = index;
            down(up(index));
        }
    }
    std::vector<int> destroyFirstOwner() {
        std::vector<int> pending;
        for (int id : heap)
            if (owner[id] == 0 && pending.size() < 256) pending.push_back(id);
        std::reverse(pending.begin(), pending.end());
        for (int id : pending) erase(position[id]);
        return pending;
    }
};

static void compare(const GameLogic& game, const Legacy& legacy,
                    const std::vector<UpdateModule>& pool, int trial) {
    require(game.m_sleepyUpdates.size() == legacy.heap.size(), trial, "heap size");
    for (size_t i = 0; i < legacy.heap.size(); ++i)
        require(game.m_sleepyUpdates[i] == &pool[legacy.heap[i]], trial, "heap identity/order");
    for (size_t id = 0; id < pool.size(); ++id)
        require(pool[id].index == legacy.position[id], trial, "module back-index");
}

void testPhysicsCandidates();

// Exercise every transition from mirrored pairs to live reads in the first
// three levels, including a stale tail after pop and a changed moving key.
// Compare identity and inverse index, since equal priorities are common.
static void testPartialMirrorDescent() {
    GameLogic game;
    Legacy legacy;
    std::vector<UpdateModule> pool(8);
    legacy.position.assign(pool.size(), -1);
    const unsigned keys[] = {0u, 1u, ~0u};
    int combinations = 1;
    for (int n = 1; n <= 7; ++n) {
        combinations *= 3;
        legacy.heap.resize(n);
        legacy.priority.resize(n);
        for (int code = 0; code < combinations; ++code) {
            int digits = code;
            for (int j = 0; j < n; ++j, digits /= 3)
                legacy.priority[j] = keys[digits % 3];
            for (int prefix = 0; prefix <= n + 1; ++prefix) {
                for (int start = 0; start < n; ++start) {
                    game.m_sleepyPriorities.invalidate();
                    game.m_sleepyUpdates.clear();
                    for (int j = 0; j < n; ++j) {
                        legacy.heap[j] = legacy.position[j] = pool[j].index = j;
                        pool[j].priority = legacy.priority[j];
                    }
                    pool[start].priority ^= 1u;
                    for (int j = 0; j < prefix; ++j)
                        game.m_sleepyUpdates.push_back(&pool[j]);
                    game.m_sleepyPriorities.extend(game.m_sleepyUpdates);
                    if (prefix > n) game.m_sleepyUpdates.pop_back();
                    for (int j = prefix; j < n; ++j)
                        game.m_sleepyUpdates.push_back(&pool[j]);
                    pool[start].priority = legacy.priority[start];
                    const int expected = legacy.down(start);
                    require(game.rebalanceChildSleepyUpdate(start) == expected, code, "sift endpoint");
                    compare(game, legacy, pool, code);
                    for (int j = 0; j < n; ++j) {
                        const auto priority = legacy.priority[legacy.heap[j]];
                        const auto &mirror = game.m_sleepyPriorities;
                        require(mirror.mayBeDue(j, priority >> 2, priority & 3), code, "sift wake");
                        require(mirror.mayBeDue(j, priority >> 2, (priority + 1) & 3) == (j >= prefix),
                            code, "partial mirror boundary");
                    }
                }
            }
        }
    }
}

// Trace live reads and index writes separately from the swap-based oracle.
// Cached lookahead must never visit a module in an unchosen subtree.
static void testPairedDescent() {
    using Event = std::pair<int, int>; // module id, -1 for a read or destination for a write
    struct Module {
        int id, index;
        unsigned priority;
        std::vector<Event>* events;
        unsigned friend_getPriority() const {
            events->emplace_back(id, -1);
            return priority;
        }
        void friend_setIndexInLogic(int value) {
            events->emplace_back(id, value);
            index = value;
        }
    };

    rts::SleepyHeapPriorities mirror;
    int trial = 0;
    auto exercise = [&](int n, int prefix, unsigned path, int stop, int start, bool wake) {
        ++trial;
        Legacy legacy;
        legacy.heap.resize(n);
        std::iota(legacy.heap.begin(), legacy.heap.end(), 0);
        legacy.position = legacy.heap;
        legacy.priority.assign(n, 0);
        legacy.priority[start] = 0x80000000u;
        std::vector<Event> expected = {{start, -1}}, actual;
        int hole = start;
        for (int depth = 0; hole < n / 2; ++depth) {
            const int left = 2 * hole + 1, right = left + 1;
            if (right >= prefix || right >= n) {
                expected.emplace_back(left, -1);
                if (right < n) expected.emplace_back(right, -1);
            }
            // Left paths are ties. A promoted right key beats UINT_MAX.
            // Stop on exact equality at either level, or at a leaf.
            const bool takeRight = right < n && (path & (1u << depth));
            const unsigned best = depth == stop ? 0x80000000u : 0x7fffffffu;
            legacy.priority[left] = takeRight ? ~0u : best;
            if (right < n) legacy.priority[right] = best;
            if (depth == stop) break;
            const int child = takeRight ? right : left;
            expected.emplace_back(child, hole);
            hole = child;
        }
        if (hole != start) expected.emplace_back(start, hole);

        std::vector<Module> pool(n + 1);
        std::vector<Module*> heap(prefix);
        for (int j = 0; j <= n; ++j) {
            pool[j] = {j, j, j == n || j == start ? 0u : legacy.priority[j], &actual};
            if (j < prefix) heap[j] = &pool[j];
        }
        mirror.invalidate();
        mirror.extend(heap);
        heap.resize(n); // The mirror can include a popped, cheaper last child.
        for (int j = prefix; j < n; ++j) heap[j] = &pool[j];
        pool[start].priority = legacy.priority[start]; // Changed by the live callback.
        actual.clear();
        const int endpoint = wake ? mirror.siftWakeRoot(heap) : mirror.siftDown(heap, start);
        require(legacy.down(start) == hole && endpoint == hole, trial, "paired endpoint");
        require(expected == actual, trial, "paired read and notification order");
        for (int j = 0; j < n; ++j) {
            require(heap[j] == &pool[legacy.heap[j]] && pool[j].index == legacy.position[j],
                    trial, "paired heap and indices");
            const unsigned key = heap[j]->priority;
            require(mirror.mayBeDue(j, key >> 2, key & 3), trial, "paired priority mirror");
            if (j < prefix && (key >> 2))
                require(!mirror.mayBeDue(j, (key >> 2) - 1, key & 3), trial, "paired future key");
        }
    };
    for (int n : {62, 63, 64})
    for (int prefix : {0, 6, 7, 8, 14, 15, 29, 30, 31, 32, n - 1, n, n + 1})
    for (unsigned path = 0; path < 32; ++path)
    for (int stop = 0; stop <= 6; ++stop)
        exercise(n, prefix, path, stop, n == 64 ? static_cast<int>(path % 3) : 0, false);

    // Every path and every possible equality stop. Below a stop the
    // unvisited keys are zero, so checking only the last key is unsound.
    for (unsigned path = 0; path < 256; ++path)
    for (int stop = 0; stop <= 8; ++stop)
        exercise(511, 511, path, stop, 0, true);
    for (unsigned path : {0u, 0x55u, 0xaau, 0x1ffu})
    for (int stop : {3, 4, 7, 8, 9}) {
        exercise(510, 511, path, stop, 0, true);  // popped rightmost child
        exercise(512, 513, path, stop, 0, true);  // lone left in the tail
        for (int prefix : {0, 510, 511, 512, 513, 1023})
            exercise(1023, prefix, path, stop, 0, true);
    }
}

#if defined(TEST_ZH_UPDATE_STREAM) && !defined(_M_ARM64EC)
// Reuse is valid only while the four winning child slots retain their keys.
// Alternate strict right wins and tied left wins, then mutate the live heap.
static void testSchedulePrefix() {
    zh_update::prefixEnabled = true;
    const unsigned key = 0x80000002u;
    for (int path = 0; path < 16; ++path)
    for (int mutation = 0; mutation < 8; ++mutation) {
        const int trial = path * 8 + mutation;
        GameLogic game;
        Legacy legacy;
        std::vector<UpdateModule> pool(255);
        legacy.heap.resize(pool.size());
        std::iota(legacy.heap.begin(), legacy.heap.end(), 0);
        legacy.position = legacy.heap;
        legacy.priority.assign(pool.size(), ~0u);
        legacy.priority[0] = key;
        int at = 0;
        for (int level = 0; level < 7; ++level) {
            const int left = at * 2 + 1;
            const bool right = (path & (1 << level)) != 0;
            if (level < 4 && !right) legacy.priority[left + 1] = key;
            at = left + right;
            legacy.priority[at] = key + (mutation == 7 && level >= 4 ? 1u : 0u);
        }
        for (int id : legacy.heap) {
            pool[id].index = pool[id].id = id;
            pool[id].priority = legacy.priority[id];
            game.m_sleepyUpdates.push_back(&pool[id]);
        }
        auto &mirror = game.m_sleepyPriorities;
        mirror.extend(game.m_sleepyUpdates);
        auto wake = [&](unsigned value, bool expectReuse) {
            const unsigned attempts = zh_update::attempts, reuses = zh_update::reuses;
            const int id = legacy.heap[0];
            pool[id].priority = legacy.priority[id] = value;
            const int expected = legacy.down(0);
            std::vector<std::pair<int, int>> actualWrites, expectedWrites;
            for (int hole = expected; hole > 0; hole = (hole - 1) / 2) {
                const int parent = (hole - 1) / 2;
                expectedWrites.emplace_back(legacy.heap[parent], parent);
            }
            std::reverse(expectedWrites.begin(), expectedWrites.end());
            if (expected) expectedWrites.emplace_back(id, expected);
            indexWrites = &actualWrites;
            require(game.rebalanceChildSleepyUpdate(0) == expected, trial, "prefix endpoint");
            indexWrites = nullptr;
            require(actualWrites == expectedWrites, trial, "prefix notification order");
            require(zh_update::attempts == attempts + 1 &&
                zh_update::reuses == reuses + expectReuse, trial, "prefix activation");
            compare(game, legacy, pool, trial);
            for (int i = 0; i < static_cast<int>(legacy.heap.size()); ++i) {
                const unsigned k = legacy.priority[legacy.heap[i]];
                require(mirror.mayBeDue(i, k >> 2, k & 3) &&
                    !mirror.mayBeDue(i, (k >> 2) - 1, k & 3), trial, "prefix mirror");
            }
        };
        wake(~0u, false);
        if (mutation == 0) {
            wake(~0u, true);
            wake(~0u, true);
            wake(~0u, true); // fourth descent stops before the fifth promotion
        } else if (mutation == 1) {
            wake(key, false); // equal root stops without promoting a child
        } else if (mutation == 2) {
            const int sibling = (path & 1) ? 1 : 2;
            const int id = legacy.heap[sibling];
            pool[id].priority = legacy.priority[id] = key - 1;
            mirror.set(sibling, key - 1);
        } else if (mutation == 3) {
            mirror.invalidate();
            mirror.extend(game.m_sleepyUpdates);
        } else if (mutation == 4) {
            // A callback rebalanced another module.
            const int child = (path & 1) ? 2 : 1;
            const int id = legacy.heap[child];
            pool[id].priority = legacy.priority[id] = ~0u;
            legacy.down(child);
            game.rebalanceChildSleepyUpdate(child);
        } else if (mutation == 5) {
            // Pop tails without writing a surviving key.
            while (legacy.heap.size() > 16) {
                const int tail = static_cast<int>(legacy.heap.size()) - 1;
                legacy.erase(tail);
                game.eraseSleepyUpdate(tail);
            }
        } else if (mutation == 6) {
            mirror.extend(game.m_sleepyUpdates, true);
        }
        // Mutation 7 has four matching promotions and a different fifth.
        wake(~0u, false);
    }
    zh_update::prefixEnabled = false;
}
#endif

static void testPriorityMirror(bool extended) {
    std::mt19937 random(131337u);
    const int capacity = extended ? rts::SleepyHeapPriorities::ExtendedCapacity :
        rts::SleepyHeapPriorities::Capacity;
    for (int n : {1, 2, 31, 512, capacity - 1, capacity, capacity + 1, capacity * 2 + 3}) {
        GameLogic game;
        Legacy legacy;
        std::vector<UpdateModule> pool(n);
        auto append = [&](int id) {
            auto &module = pool[id];
            module.index = static_cast<int>(legacy.heap.size());
            legacy.position[id] = module.index;
            game.m_sleepyUpdates.push_back(&module);
            legacy.heap.push_back(id);
            require(game.rebalanceParentSleepyUpdate(module.index) == legacy.up(legacy.position[id]),
                n, "insertion path");
        };
        legacy.position.resize(n);
        legacy.priority.resize(n);
        for (int id = 0; id < n; ++id) {
            pool[id].id = id;
            pool[id].priority = legacy.priority[id] = random() % 16;
            append(id);
        }
        game.m_sleepyPriorities.extend(game.m_sleepyUpdates, extended);
        for (int step = 0; step < 256; ++step) {
#ifdef TEST_ZH_UPDATE_STREAM
            zh_update::enabled = step % 4 < 2;
#if !defined(_M_ARM64EC)
            zh_update::prefixEnabled = step % 4 == 2;
#endif
#endif
            int index = step % 3 == 0 ? 0 : static_cast<int>(random() % n);
            int id = legacy.heap[index];
            if (step % 7 == 0) {
                legacy.erase(index);
                game.eraseSleepyUpdate(index);
                // Reuse the old tail slot both with and without extending
                // the mirror across the intervening size change.
                if (step % 2) game.m_sleepyPriorities.extend(game.m_sleepyUpdates, extended);
                pool[id].priority = legacy.priority[id] = random();
                append(id);
            } else {
                pool[id].priority = legacy.priority[id] = step % 2 ? random() % 8 : random();
                legacy.down(legacy.up(index));
                game.rebalanceSleepyUpdate(index);
            }
            if (step % 17 == 0) {
                // Simulate xfer writing packed fields before the final rebuild.
                game.m_sleepyPriorities.invalidate();
                for (int j = 0; j < n; j += 7)
                    pool[j].priority = legacy.priority[j] = random() % 12;
                legacy.remake();
                game.remakeSleepyUpdate();
            }
            game.m_sleepyPriorities.extend(game.m_sleepyUpdates, extended);
            compare(game, legacy, pool, n);
            for (int i = 0; i < n; ++i) {
                const unsigned key = legacy.priority[legacy.heap[i]];
                const auto &keys = game.m_sleepyPriorities;
                require(keys.mayBeDue(i, key >> 2, key & 3), n, "current wake accepted");
                require(keys.mayBeDue(i, key >> 2, (key + 1) & 3) == (i >= capacity),
                    n, "phase and uncached suffix");
                if (key >> 2)
                    require(keys.mayBeDue(i, (key >> 2) - 1, key & 3) == (i >= capacity),
                        n, "future wake and uncached suffix");
            }
        }
    }
#ifdef TEST_ZH_UPDATE_STREAM
    require(zh_update::enabledChecks != 0, 0, "wake root gate never selected");
    zh_update::enabled = false;
#if !defined(_M_ARM64EC)
    zh_update::prefixEnabled = false;
#endif
#endif
}

int main() {
    testPhysicsCandidates();
    testPartialMirrorDescent();
    testPairedDescent();
    testPriorityMirror(false);
#ifdef TEST_ZH_UPDATE_STREAM
#if !defined(_M_ARM64EC)
    testSchedulePrefix();
#endif
    testPriorityMirror(true);
#endif
    std::mt19937 rng(1337);
    const int sizes[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 15, 16, 17, 255, 256, 257, 384};
    const int trials = 3000;
    for (int trial = 0; trial < trials; ++trial) {
        const int n = trial < 16 ? sizes[trial] : static_cast<int>(rng() % 380);
        GameLogic game;
        Legacy legacy;
        Object a, b;
        BehaviorModule nonUpdate;
        UpdateModule stray;
        std::vector<UpdateModule> pool(n);
        for (int id = 0; id < n; ++id) {
            UpdateModule& u = pool[id];
            u.id = u.index = id;
            u.owner = trial < 16 || rng() % 5 == 0 ? &a : &b;
            u.priority = trial % 5 == 0 ? 42u : trial % 3 ? rng() % 6 : rng();
            u.owner->modules.push_back(&u);
            game.m_sleepyUpdates.push_back(&u);
            legacy.heap.push_back(id);
            legacy.position.push_back(id);
            legacy.owner.push_back(u.owner == &a ? 0 : 1);
            legacy.priority.push_back(u.priority);
        }
        // These inconsistent module lists must trigger the production fallback.
        if (trial >= 16) {
            if (trial % 11 == 0 && !a.modules.empty())
                a.modules.push_back(a.modules.front());
            if (trial % 13 == 0) {
                stray.owner = &a;
                stray.index = trial % 2 ? -1 : (trial % 4 ? 0 : n + 1);
                a.modules.push_back(&stray);
            }
            if (trial % 17 == 0 && !b.modules.empty())
                a.modules.push_back(b.modules.front());
        }
        a.modules.push_back(&nonUpdate);
        std::shuffle(a.modules.begin(), a.modules.end(), rng);
        a.modules.push_back(nullptr);
        erased.clear();

        legacy.remake();
        game.remakeSleepyUpdate();
        compare(game, legacy, pool, trial);
        if (n && trial % 2) {
            int id = legacy.heap[0];
            pool[id].priority = legacy.priority[id] = ~0u;
            int expected = legacy.down(0);
            require(game.rebalanceChildSleepyUpdate(0) == expected, trial, "sift return");
            compare(game, legacy, pool, trial);
        }

        std::vector<int> expected = legacy.destroyFirstOwner();
        game.collectAndErase(&a);
        require(erased == expected, trial, "destroy erase order");
        compare(game, legacy, pool, trial);

        // Exercise individual erases at root, tail and varying interior slots;
        // compare the complete heap and every module index after each erase.
        erased.clear();
        const int count = std::min(32, static_cast<int>(legacy.heap.size()));
        for (int step = 0; step < count; ++step) {
            int index = step % 3 == 0 ? 0 : step % 3 == 1
                ? static_cast<int>(legacy.heap.size()) - 1
                : static_cast<int>(rng() % legacy.heap.size());
            int id = legacy.heap[index];
            legacy.erase(index);
            game.eraseSleepyUpdate(index);
            require(erased.size() == static_cast<size_t>(step + 1) && erased.back() == id,
                    trial, "individual erase identity");
            compare(game, legacy, pool, trial);
        }
    }
    std::printf("sleepy scheduler contract passed %d trials\n", trials);
}
