#include "GameLogic/NativeBehaviorIndex.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

#define CHECK(e) do { if (!(e)) { std::fprintf(stderr, "behavior index line %d: %s\n", __LINE__, #e); std::abort(); } } while (0)

using NameKeyType = int;
struct Coord3D {};
struct Object;
struct Module {};
enum { OBJECT_STATUS_NO_COLLISIONS };
struct CollideModuleInterface {
	int id;
	Object *owner;
	void onCollide(Object *, const Coord3D *, const Coord3D *);
};
struct BehaviorModule : Module {
	int key;
	CollideModuleInterface *collision;
	int queries = 0, probes = 0;
	NameKeyType getModuleNameKey() { ++queries; return key; }
	CollideModuleInterface *getCollide() { ++probes; return collision; }
};
struct Object {
	BehaviorModule **m_behaviors;
	rts::NativeBehaviorIndex<CollideModuleInterface> m_behaviorIndex;
	bool disabled = false;
	int stopAfter = -1;
	std::vector<int> trace;
	Object *peer = nullptr;
	const Coord3D *point = nullptr, *direction = nullptr;
	const Object &getStatusBits() const { return *this; }
	bool test(int bit) const { CHECK(bit == OBJECT_STATUS_NO_COLLISIONS); return disabled; }
	Module *findModule(NameKeyType) const;
	void onCollide(Object *, const Coord3D *, const Coord3D *);
};
void CollideModuleInterface::onCollide(Object *other, const Coord3D *loc, const Coord3D *normal)
{
	CHECK(other == owner->peer && loc == owner->point && normal == owner->direction);
	owner->trace.push_back(id);
	if (id == owner->stopAfter)
		owner->disabled = true;
}
#include "NativeBehaviorProduction.inc"

static void testLookup()
{
	Object object;
	BehaviorModule pool[270] = {};
	BehaviorModule *modules[271] = {};
	for (int i = 0; i < 270; ++i) {
		modules[i] = &pool[i];
		pool[i].key = i;
	}
	pool[3].key = 1;
	pool[8].key = -1;
	pool[9].key = 0x1000001;
	object.m_behaviors = modules;
	CHECK(object.findModule(1) == &pool[1]);
	CHECK(pool[0].queries == 1 && pool[1].queries == 1 && pool[2].queries == 0);
	object.m_behaviorIndex.bind(modules);
	CHECK(pool[0].queries == 1 && pool[2].queries == 0);
	CHECK(object.findModule(1) == &pool[1]);
	CHECK(object.findModule(1) == &pool[1]);
	CHECK(pool[0].queries == 2 && pool[1].queries == 2 && pool[2].queries == 0);
	CHECK(!object.findModule(65537) && !object.findModule(65537));
	CHECK(pool[269].queries == 1);
	// Misses, the 24-bit boundary, collisions in a cache slot, and positions
	// above the packed index limit must never alias an unrelated module.
	for (int key : {1, 0, 257, 9, 1, 253, 254, 269, -1, 0x1000001, 0xffffff, 1, 3, 0}) {
		Module *first = nullptr;
		for (BehaviorModule **p = modules; *p; ++p)
			if ((*p)->key == key) { first = *p; break; }
		for (int i = 0; i < 4; ++i)
			CHECK(object.findModule(key) == first);
	}
	object.m_behaviorIndex.unbind();
	modules[0] = nullptr;
	CHECK(!object.findModule(0) && !object.findModule(1));
	modules[0] = &pool[3];
	object.m_behaviorIndex.bind(modules);
	CHECK(object.findModule(1) == &pool[3]);
}

static void testCollisions()
{
	Coord3D loc, normal;
	Object owner, peer;
	owner.peer = &peer;
	owner.point = &loc;
	owner.direction = &normal;
	BehaviorModule pool[8] = {};
	BehaviorModule *modules[9] = {};
	CollideModuleInterface handlers[8] = {};
	owner.m_behaviors = modules;
	for (int mask = 0; mask < 256; ++mask) {
		int count = 0;
		for (int i = 0; i < 8; ++i) {
			modules[i] = &pool[i];
			handlers[i] = { i, &owner };
			pool[i].collision = (mask & (1 << i)) ? &handlers[i] : nullptr;
			if (pool[i].collision) ++count;
		}
		for (int stop = -2; stop < 8; ++stop) {
			owner.m_behaviorIndex.unbind();
			owner.disabled = stop == -2;
			owner.stopAfter = stop;
			owner.trace.clear();
			owner.onCollide(&peer, &loc, &normal);
			const auto expected = owner.trace;
			const bool disabled = owner.disabled;
			owner.m_behaviorIndex.bind(modules);
			CHECK((owner.m_behaviorIndex.collisions() != nullptr) == (count <= 3));
			const int probes = pool[0].probes;
			owner.trace.clear();
			owner.disabled = stop == -2;
			owner.onCollide(&peer, &loc, &normal);
			CHECK(owner.trace == expected && owner.disabled == disabled);
			CHECK((pool[0].probes == probes) == (count <= 3));
		}
		owner.m_behaviorIndex.unbind();
	}
}

int main()
{
	testLookup();
	testCollisions();
}
