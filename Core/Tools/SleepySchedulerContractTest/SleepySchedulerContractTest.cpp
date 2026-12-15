// Differential contract for the native sleepy scheduler. Production methods
// are extracted separately from each title at CMake configure time. The oracle
// below models the legacy heap scan and swap-based sift on valid heap indices.
#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <random>
#include <vector>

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
    void validateSleepyUpdate() const {}
    void eraseSleepyUpdate(Int);
    Int rebalanceParentSleepyUpdate(Int);
    Int rebalanceChildSleepyUpdate(Int);
    void rebalanceSleepyUpdate(Int);
    void remakeSleepyUpdate();
    void collectAndErase(Object*);
};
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

int main() {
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
