// Compile the two production passes around the owner's storage setup.
// Compare all capture attempts and accepted ordinals to a plain heap scan.
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
#include "GameLogic/SleepyHeapPriorities.h"

namespace rts { enum { PHYSICS_INTEGRATION_MAXIMUM_SNAPSHOTS = 65536 }; }

namespace {
namespace zh_update {
struct Counts { unsigned physicsHints; };
struct Stream { Counts *counts; };
static Stream *active;
static bool scan;
[[maybe_unused]] static bool physicsKeysEnabled() { return scan; }
[[maybe_unused]] static Stream *stream() { return active; }
}
using UnsignedInt = unsigned;
using Bool = bool;
constexpr bool FALSE = false;
enum { PHASE_PHYSICS = 1, physicsNameKey = 17 };

struct PhysicsBehavior;
static std::vector<const PhysicsBehavior*> visits;
static std::vector<unsigned> attempts;
struct Object {
    PhysicsBehavior* physics;
    PhysicsBehavior* getPhysics() { return physics; }
    void friend_prefetchUpdateFields(bool finalPhase) const {
        if (finalPhase) std::abort();
    }
};
struct PhysicsBehavior {
    Object* owner;
    unsigned frame, phase, key;
    bool reject;
    unsigned friend_getNextCallFrame() const { visits.push_back(this); return frame; }
    unsigned friend_getNextCallPhase() const { return phase; }
    unsigned friend_getPriority() const { return (frame << 2) | phase; }
    Object* friend_getObject() const { return owner; }
    unsigned getModuleNameKey() const { return key; }
    bool captureIntegrationPrefixSnapshot(unsigned& out, unsigned now, unsigned epoch,
                                          unsigned priority, unsigned ordinal) const {
        if (frame > now || epoch != 73 || priority != friend_getPriority()) std::abort();
        attempts.push_back(ordinal);
        out = ordinal;
        return !reject;
    }
};
using UpdateModulePtr = PhysicsBehavior*;
struct Logic {
    ::rts::SleepyHeapPriorities priorities;
    const ::rts::SleepyHeapPriorities &getSleepyPriorities() const { return priorities; }
    unsigned getPhysicsWorldEpoch() const { return 73; }
};

bool run(const std::vector<UpdateModulePtr>& sleepyUpdates, unsigned now, bool cached) {
    struct {
        std::vector<unsigned> snapshots;
        std::vector<UpdateModulePtr> owners;
    } batch;
    batch.snapshots.resize(sleepyUpdates.size());
    batch.owners.resize(sleepyUpdates.size());
    Logic storage, *logic = &storage;
    if (cached) {
        storage.priorities.extend(sleepyUpdates, zh_update::scan);
        // Force false positives. Only live rechecks may admit these slots.
        if (zh_update::scan)
            for (unsigned i = 0; i < sleepyUpdates.size(); i += 16)
                storage.priorities.set(i, (now << 2) | PHASE_PHYSICS);
    }
    #include "PhysicsCandidates.inc"
    unsigned accepted = 0;
    for (auto ordinal : attempts) {
        if (sleepyUpdates[ordinal]->reject) continue;
        if (accepted >= captured || batch.snapshots[accepted] != ordinal ||
            batch.owners[accepted] != sleepyUpdates[ordinal]) std::abort();
        ++accepted;
    }
    if (captured != accepted) std::abort();
    return captured != 0;
}
}

#ifdef TEST_ZH_UPDATE_STREAM
static void testKeyWindows() {
    rts::SleepyHeapPriorities keys;
    constexpr unsigned edge = rts::SleepyHeapPriorities::ExtendedCapacity;
    std::vector<PhysicsBehavior> modules(edge + 7);
    std::vector<UpdateModulePtr> heap;
    for (auto& module : modules) {
        module.frame = 0x3fffffffU;
        module.phase = PHASE_PHYSICS;
        heap.push_back(&module);
    }
    // Include tied deadlines across both cutoffs, wrong phases, missing keys
    // and a popped suffix. The census must reach every unmirrored ordinal.
    for (unsigned i : {0u, 3u, 5u, 8190u, 8191u, edge - 2, edge - 1, edge + 2})
        modules[i].frame = 17;
    modules[4].phase = 2;
    for (bool extended : {false, true, false, true}) {
        keys.extend(heap, extended);
        const unsigned limit = extended ? edge : rts::SleepyHeapPriorities::Capacity;
        for (unsigned n : {0u, 1u, 3u, 4u, 7u, limit - 1, limit, limit + 1, edge + 7})
        for (unsigned now : {16u, 17u, 0x3ffffffeU, 0x3fffffffU, ~0U}) {
            for (unsigned i = 0; i < n; ++i) {
                const unsigned actual = keys.nextDue(i, n, now, PHASE_PHYSICS);
                while (i < n && i < limit && (modules[i].frame > now || modules[i].phase != PHASE_PHYSICS))
                    ++i;
                if (actual != i) std::abort();
            }
        }
    }
    // A callback changes two adjacent deadlines before the next census.
    modules[3].frame = 18;
    modules[4].phase = PHASE_PHYSICS;
    modules[4].frame = 17;
    keys.set(3, modules[3].friend_getPriority());
    keys.set(4, modules[4].friend_getPriority());
    if (keys.nextDue(1, 8, 17, PHASE_PHYSICS) != 4) std::abort();
    keys.invalidate();
    if (keys.nextDue(1, 8, 17, PHASE_PHYSICS) != 1) std::abort();
}
#endif

void testPhysicsCandidates() {
#ifdef TEST_ZH_UPDATE_STREAM
    testKeyWindows();
#endif
    std::mt19937 random(637808953);
    for (unsigned count : {0u, 1u, 43u, 512u, 2047u, 2048u, 2049u, 65536u, 65537u}) {
        std::vector<PhysicsBehavior> modules(count * 2 + 11);
        std::vector<Object> objects(modules.size());
        std::vector<UpdateModulePtr> heap;
        std::vector<unsigned> expected;
        for (unsigned i = 0; i < modules.size(); ++i) {
            auto& m = modules[i];
            objects[i].physics = &m;
            m = {&objects[i], static_cast<unsigned>(random() % 31), PHASE_PHYSICS, physicsNameKey, i % 5 == 1};
            if (i % 2 == 1 && i / 2 < count) {
                expected.push_back(i);
            } else {
                switch (random() % 6) {
                    case 0: heap.push_back(nullptr); continue;
                    case 1: m.frame = 31; break;
                    case 2: m.phase = 2; break;
                    case 3: m.owner = nullptr; break;
                    case 4: objects[i].physics = &modules[0]; m.owner = i ? &objects[i] : nullptr; break;
                    default: m.key = 0; break;
                }
            }
            heap.push_back(&m);
        }
        const bool admitted = count != 0 && count <= rts::PHYSICS_INTEGRATION_MAXIMUM_SNAPSHOTS;
        if (!admitted) expected.clear();
#ifdef TEST_ZH_UPDATE_STREAM
        for (bool scan : {false, true})
#else
        for (bool scan : {false})
#endif
        for (bool enabled : {false, true}) for (bool cached : {false, true}) {
            zh_update::scan = scan;
            zh_update::Counts counts = {};
            zh_update::Stream stream = {&counts};
            zh_update::active = enabled ? &stream : nullptr;
            visits.clear();
            attempts.clear();
            bool accepted = run(heap, 30, cached);
            zh_update::active = nullptr;
#ifdef TEST_ZH_UPDATE_STREAM
            const unsigned hints = enabled && count > 6 && count <= 2048 ? count - 6 : 0;
            if (counts.physicsHints != hints) std::abort();
#endif
            std::vector<const PhysicsBehavior*> inspected;
            const unsigned limit = scan ? ::rts::SleepyHeapPriorities::ExtendedCapacity :
                ::rts::SleepyHeapPriorities::Capacity;
            for (unsigned i = 0; i < heap.size(); ++i) {
                auto *m = heap[i];
                if (m && (!cached || i >= limit || (scan && i % 16 == 0) ||
                        (m->frame <= 30 && m->phase == PHASE_PHYSICS))) inspected.push_back(m);
            }
            if (admitted && count <= 2048) {
                for (unsigned i : expected) inspected.push_back(heap[i]);
            } else if (admitted) {
                for (auto *m : heap) if (m) inspected.push_back(m);
            }
            if (attempts != expected || visits != inspected || accepted != (admitted && count > 1)) {
                std::fprintf(stderr, "physics candidate differential failed at count %u\n", count);
                std::exit(1);
            }
        }
    }
}
