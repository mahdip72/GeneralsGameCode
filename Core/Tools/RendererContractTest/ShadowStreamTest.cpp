/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ImmutableShadowRun.h"
#include "ShadowCasterRun.h"
#include "ShadowVolumeLanes.h"
#include "ShadowPassWalk.h"
#include "Renderer/ShadowVolumeUploadBatch.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <typeinfo>
#include <vector>

namespace {

using Block = rts::render::ImmutableShadowGeometry;
using Draw = rts::render::ImmutableShadowDraw;

void Check(bool ok, const char *description)
{
	if (!ok)
	{
		std::fprintf(stderr, "Shadow stream test failed: %s\n", description);
		std::abort();
	}
}

struct Source
{
	struct Vertex { float xyz[3]; };
	void WritePair(Vertex *out, int id)
	{
		out[0] = {{float(id), 0, 1}};
		out[1] = {{float(id), 2, 3}};
	}
};

void CheckStaticCapture()
{
	Source source;
	short edges[] = {1, 0, 5, 6, 0, 1};
	rts::StaticShadowStrip<Source> strip = {source, edges, 6};
	Check(strip.OrderAndCountVertices() == 8, "strip with open and closed edges");
	Source::Vertex vertices[8] = {};
	unsigned short elements[18] = {};
	rts::ImmutableShadowSnapshot snapshot;
	for (bool committed : {false, true})
	{
		rts::StaticShadowCapture<Source, 32> capture(strip);
		Check(capture.Write(vertices, elements, 8, 6), "complete private write");
		Check(!snapshot.Peek(8, 18), "no publication during locks");
		Check(capture.Finish(committed, snapshot) == committed, "slot result determines publication");
		Check((snapshot.Peek(8, 18) != nullptr) == committed, "only successful upload is mirrored");
	}
	const Block *block = snapshot.Peek(8, 18);
	Check(block && !snapshot.Peek(8, 12) && !snapshot.Peek(6, 18), "exact counts");
	Check(!std::memcmp(vertices, block->VertexData(), sizeof(vertices)) &&
		!std::memcmp(elements, block->IndexData(), sizeof(elements)), "byte-identical upload");
	float world[12] = {};
	rts::ShadowStreamRun run;
	Check(run.Append(block, world), "pin static geometry");
	snapshot.Invalidate();
	vertices[0].xyz[0] = -9;
	Check(block->ReferenceCount() == 1 && block->VertexData()[0] == 1,
		"reset or reused slot cannot invalidate admitted data");
	rts::StaticShadowCapture<Source, 8> narrow(strip);
	Check(narrow.Write(vertices, elements, 8, 6) && narrow.Finish(true, snapshot) &&
		!snapshot.Peek(8, 18) && vertices[0].xyz[0] == 1, "scratch overflow retains pool upload");
}

void CheckCursor()
{
	struct Task { int id; Task *m_nextTask; };
	struct Page { Page *m_nextVB; Task *m_renderTaskList; };
	Task last{3, nullptr}, second{2, nullptr}, first{1, &second};
	Page c{nullptr, &last}, b{&c, nullptr}, a{&b, &first};
	rts::ShadowStreamCursor<Page, Task> start{&a, &first};
	auto candidate = start;
	Check(candidate.Advance() && candidate.task == &second && candidate.buffer == &a,
		"in-page order");
	Check(candidate.Advance() && candidate.task == &last && candidate.buffer == &c,
		"cross empty page without reordering");
	Check(!candidate.Advance() && candidate.task == &last && candidate.buffer == &c,
		"ordinary final binding remains pending");
	Check(start.task == &first && start.buffer == &a, "declined run leaves cursor untouched");
}

// Real tasks are embedded in a caster. Exercise a callback that deletes
// the next caster, or deletes all casters including the admitting one.
void CheckRemovalDuringAdmission()
{
	struct Task { Task *m_nextTask = nullptr; };
	struct Caster { Task task; rts::ImmutableShadowSnapshot snapshot; };
	struct Page { Page *m_nextVB; Task *m_renderTaskList; };
	const float xyz[9] = {};
	const unsigned short elements[3] = {0, 1, 2};
	const float world[12] = {};
	for (const bool removeAll : {false, true})
	{
		for (const bool accept : {false, true})
		{
			unsigned int epoch = 17, active = 0;
			Caster *first = new Caster;
			Caster *next = new Caster;
			first->snapshot.Adopt(Block::Create(xyz, 3, elements, 3));
			Page b{nullptr, &next->task}, a{&b, &first->task};
			Task *dynamic = &next->task;
			int detached = 0;
			const auto clear = [&]() {
				Check(!dynamic && !active && epoch != 17, "retire before detaching static heads");
				a.m_renderTaskList = b.m_renderTaskList = nullptr;
				++detached;
			};
			{
				rts::ShadowTaskTraversal walk(epoch, active);
				rts::ShadowStreamCursor<Page, Task> cursor{&a, &first->task};
				rts::ShadowStreamRun run;
				Check(cursor.Advance() && cursor.task == &next->task &&
					run.Append(first->snapshot.Peek(3, 3), world), "private cursor and pinned draw");
				rts::render::ShadowVolumePassPlan<Task *, 2> plan;
				plan.Begin(true);
				plan.Append(&next->task);
				plan.Append(&first->task);
				int visits = 0;
				bool submitted = false;
				const auto admit = [&](Task *task) {
					Check(++visits == 1 && task == &first->task, "no visit of the removed suffix");
					Check(rts::ShadowTaskTraversal::Retire(epoch, active, dynamic, clear), "retire active walk");
					Check(!walk.IsCurrent() && !a.m_renderTaskList && !b.m_renderTaskList,
						"no heads still reference the deleted caster");
					delete next;
					if (removeAll) { delete first; first = nullptr; }
					Check(!rts::ShadowTaskTraversal::Retire(epoch, active, dynamic, clear) && detached == 1,
						"remaining removals do not scan the pool again");
					submitted = accept;
					return walk.IsCurrent();
				};
				Check(walk.Visit(plan, 0, admit) == rts::ShadowPassWalk::Retired && visits == 1 &&
					!walk.IsCurrent() && submitted == accept &&
					run.draws[0].geometry->ReferenceCount() == (removeAll ? 1u : 2u),
					"retirement forbids cursor publication and fallback, admission pin is independent");
			}
			delete first;
			const unsigned int retired = epoch;
			{
				rts::ShadowTaskTraversal fresh(epoch, active);
				Check(fresh.IsCurrent() && active == epoch, "next traversal starts clean");
				fresh.Finish();
				Check(!active && fresh.IsCurrent(), "release active marker before stencil cleanup");
			}
			Check(!active && !rts::ShadowTaskTraversal::Retire(epoch, active, dynamic, clear) &&
				epoch == retired && detached == 1, "inactive teardown is constant time");
		}
	}
}

struct Entry
{
	int id = 0;
	bool clean = true;
};

struct Sink
{
	bool current = true, immutable = true;
	int attempts = 0, reject = 0, retire = 0, ordinary = 0;
	std::vector<int> emitted;
	bool IsCurrent() const { return current; }
	bool SubmitRun(const Draw *draws, unsigned size)
	{
		Check(current && immutable && size && size <= Block::MaxDraws, "live admission");
		++attempts;
		if (attempts == retire) current = false;
		if (attempts == reject) return false;
		for (unsigned i = 0; i < size; ++i)
			emitted.push_back(static_cast<int>(draws[i].transform[3]));
		return true;
	}
	void DrawPrepared(const Entry &entry, bool secondPass)
	{
		Check(current && secondPass && entry.id, "live second pass fallback");
		++ordinary;
		emitted.push_back(entry.id);
	}
};

void CheckSecondPass()
{
	const float xyz[9] = {};
	const unsigned short elements[3] = {0, 1, 2};
	const Block *block = Block::Create(xyz, 3, elements, 3);
	Check(block != nullptr, "create triangle");
	const auto capture = [block](const Entry &entry, rts::ShadowStreamRun &run)
	{
		if (!entry.clean) return false;
		if (!entry.id) return true;
		float world[12] = {};
		world[3] = static_cast<float>(entry.id);
		return run.Append(block, world);
	};
	for (int mode = 0; mode < 5; ++mode)
	{
		Entry entries[71];
		for (int i = 1; i <= 70; ++i) entries[i].id = i;
		Sink sink;
		if (mode == 1) sink.reject = 2;
		if (mode == 2) entries[62].clean = false;
		if (mode == 3) sink.retire = 1;
		if (mode == 4) sink.retire = sink.reject = 1;
		{
			rts::ShadowStreamReplay<Entry> replay(true);
			Check(replay.Visit(entries[0], sink, capture), "empty geometry");
			for (int i = 70; i > 0; --i)
				if (!replay.Visit(entries[i], sink, capture)) break;
			Check(replay.Flush(sink) == sink.current, "retirement propagates");
		}
		Check(block->ReferenceCount() == 1, "release all run pins");
		const size_t count = mode == 3 ? 32 : mode == 4 ? 0 : 70;
		Check(sink.emitted.size() == count, "exact admitted prefix");
		for (size_t i = 0; i < count; ++i)
			Check(sink.emitted[i] == 70 - static_cast<int>(i), "second stencil order");
		Check(sink.ordinary == (mode == 1 ? 38 : mode == 2 ? 62 : 0), "fallback untouched suffix only");
	}
	block->Release();
}

#if defined(_M_X64) || defined(__x86_64__)
void CheckShadowWorld()
{
	struct V { float X, Y, Z; };
	struct Box { V Center, Extent; };
	static_assert(sizeof(Box) == 6 * sizeof(float));

	// Scalar updateMeshVolume and AABoxClass::Init, including sequential
	// corner updates and first-wins extrema. Compare every output bit.
	const auto compare = [](Box box, V light, float floor) {
		Box packed = box;
		float scale = -1;
		Check(rts::ProjectShadowBounds(packed, light, floor, scale), "finite shadow projection accepted");
		V p[8];
		p[0] = {box.Center.X + box.Extent.X, box.Center.Y + box.Extent.Y, box.Center.Z + box.Extent.Z};
		p[1] = p[0];
		p[1].X -= 2.0f * box.Extent.X;
		p[2] = p[1];
		p[2].Y -= 2.0f * box.Extent.Y;
		p[3] = p[2];
		p[3].X += 2.0f * box.Extent.X;
		float extrusion = 0;
		for (int i = 0; i < 4; ++i)
		{
			V ray{p[i].X - light.X, p[i].Y - light.Y, p[i].Z - light.Z};
			const float length = 1.0f / std::sqrt(ray.X*ray.X + ray.Y*ray.Y + ray.Z*ray.Z);
			ray.X *= length;
			ray.Y *= length;
			ray.Z *= length;
			float distance = std::fabs((p[i].Z - floor) / ray.Z);
			p[i + 4] = {p[i].X + ray.X*distance, p[i].Y + ray.Y*distance, p[i].Z + ray.Z*distance};
			distance *= length;
			if (i == 0 || distance > extrusion) extrusion = distance;
		}
		V lo = p[0], hi = p[0];
		for (int i = 1; i < 8; ++i)
		{
			if (p[i].X < lo.X) lo.X = p[i].X;
			if (p[i].Y < lo.Y) lo.Y = p[i].Y;
			if (p[i].Z < lo.Z) lo.Z = p[i].Z;
			if (p[i].X > hi.X) hi.X = p[i].X;
			if (p[i].Y > hi.Y) hi.Y = p[i].Y;
			if (p[i].Z > hi.Z) hi.Z = p[i].Z;
		}
		box.Center = {(hi.X+lo.X)*0.5f, (hi.Y+lo.Y)*0.5f, (hi.Z+lo.Z)*0.5f};
		box.Extent = {(hi.X-lo.X)*0.5f, (hi.Y-lo.Y)*0.5f, (hi.Z-lo.Z)*0.5f};
		Check(std::memcmp(&box, &packed, sizeof(box)) == 0, "world projection preserves bounds bits");
		Check(std::memcmp(&scale, &extrusion, sizeof(scale)) == 0, "world projection preserves strip scale bits");
	};

	compare({{-0.0f,0,-0.0f}, {-0.0f,0,-0.0f}}, {2,-4,200}, -0.0f);
	compare({{1,2,3}, {4,5,6}}, {-4,7,std::nextafter(9.0f, 10.0f)}, -10);
	compare({{1,2,3}, {4,5,6}}, {-4,7,-9}, 9);
	unsigned int seed = 47;
	const auto unit = [&seed]() {
		seed = 1664525u * seed + 1013904223u;
		return float(seed >> 8) / 16777215.0f;
	};
	for (int i = 0; i < 4096; ++i)
	{
		Box box{{unit()*8000-4000, unit()*8000-4000, unit()*700-200}, {unit()*150, unit()*90, unit()*250}};
		V light{unit()*30000-15000, unit()*30000-15000, (i & 1 ? -1 : 1)*(unit()*8000+1000)};
		compare(box, light, unit()*600-250);
	}

	const auto reject = [](V light, float floor) {
		const Box original{{1,2,3}, {4,5,6}};
		Box box = original;
		float scale = -7;
		Check(!rts::ProjectShadowBounds(box, light, floor, scale), "exceptional projection requests scalar path");
		Check(std::memcmp(&box, &original, sizeof(box)) == 0 && scale == -7, "fallback leaves inputs untouched");
	};
	reject({5,7,9}, 0);
	reject({0,0,9}, 0);
	reject({std::numeric_limits<float>::infinity(),0,80}, 0);
	reject({(std::numeric_limits<float>::max)(),0,80}, 0);
	reject({0,0,80}, std::numeric_limits<float>::quiet_NaN());
}
#endif

void CheckCasterProjection()
{
	struct Row { float X, Y, Z, W; };
	struct Vector
	{
		float x, y, z;
		Vector(float x, float y, float z) : x(x), y(y), z(z) {}
		bool operator!=(const Vector &b) const { return x != b.x || y != b.y || z != b.z; }
		static float Dot_Product(Vector a, Vector b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
	};
	const Row history[4] = {{1,0,0,0},{0,1,0,0},{0,0,1,0},{0,0,0,1}};
	Row world[3] = {history[0],history[1],history[2]};
	Vector sun{10,20,30}, light = sun;
#if defined(_M_X64) || defined(__x86_64__)
	using Projection = rts::ShadowProjection;
	const auto classify = [&]() {
		return rts::ClassifyShadowProjection(world, history, light, sun, 0.1f, 0.99999f);
	};
#endif
	const auto unchanged = [&]() {
		const bool original = rts::UnchangedShadowProjection(world, history, light, sun, 0.1f, 0.99999f);
		Check(original == rts::UnchangedShadowProjection(world, history, light, sun, 0.1f, 0.99999f, true),
			"packed and ordinary caster reconstruction decisions agree");
#if defined(_M_X64) || defined(__x86_64__)
		Check(original == (classify() == Projection::Unchanged), "paired axes preserve ordinary acceptance");
#endif
		return original;
	};
	world[0].W = 100;
	world[1].W = -120;
	world[2].W = 0.1f;
	Check(unchanged(), "directional light preserves horizontal translation and the inclusive height limit");
	world[2].W = 0.1001f;
	Check(!unchanged(), "excess height change requires reconstruction");
#if defined(_M_X64) || defined(__x86_64__)
	Check(classify() == Projection::Changed, "excess height proves reconstruction with the same light");
	world[2].W = std::numeric_limits<float>::quiet_NaN();
	Check(classify() == Projection::Retry, "unordered height cannot force a rebuild");
#endif
	world[2].W = 0;
	light.z += 1;
	Check(!unchanged(), "updated sun takes the complete light comparison");
#if defined(_M_X64) || defined(__x86_64__)
	world[2].W = 1;
	Check(classify() == Projection::Retry, "a moving light suppresses the vertical rebuild test");
	world[2].W = 0;
#endif
	light = sun;
	world[0].X = -1;
	Check(!unchanged(), "reversed axis cannot reuse a volume");
	world[0].X = 1;
	world[1].Y = 0.5f;
	Check(!unchanged(), "axis test keeps actual scale");
	world[1].Y = 1;
	world[2].Z = std::numeric_limits<float>::quiet_NaN();
	Check(!unchanged(), "unordered orientation falls back");
#if defined(_M_X64) || defined(__x86_64__)
	Check(classify() == Projection::Retry, "unordered last axis cannot prove a strict rotation");
	world[2] = history[2];
	// Horizontal translations can overflow or be infinite. Neither
	// translation enters any arithmetic, even in a discarded SIMD lane.
	Row translated[3] = {history[0], history[1], history[2]};
	world[0].W = translated[0].W = (std::numeric_limits<float>::max)();
	world[1].W = std::numeric_limits<float>::infinity();
	const unsigned saved = _mm_getcsr();
	_mm_setcsr((saved | _MM_MASK_MASK) & ~_MM_EXCEPT_MASK);
	const auto result = rts::ClassifyShadowProjection(world, translated, light, sun, 0.1f, 0.99999f);
	const unsigned flags = _mm_getcsr();
	_mm_setcsr(saved);
	Check(result == Projection::Unchanged && !(flags & (_MM_EXCEPT_INVALID | _MM_EXCEPT_OVERFLOW)),
		"paired products exclude both horizontal translations");
#endif

	Row prior[3] = {history[0],history[1],history[2]};
	world[2] = prior[2];
	prior[0].X = world[0].X = 0.5f;
	Check(!rts::UnchangedShadowProjection(world, prior, sun, sun, 0.1f, 0.99999f, true),
		"identical small-scale axes still rebuild");
	unsigned seed = 43;
	const auto sample = [&]() {
		seed = seed * 1664525u + 1013904223u;
		return float(int(seed >> 8) - 8388608) / 4000000.0f;
	};
	for (int i = 0; i < 4096; ++i)
	{
		for (int j = 0; j < 3; ++j)
			world[j] = prior[j] = {8.0f, 0, 0, 0};
		const int axis = i % 3;
		Row &a = prior[axis], &b = world[axis];
		a = {sample(), sample(), sample(), sample()};
		b = {sample(), sample(), sample(), a.W};
		const float dot = Vector::Dot_Product({a.X,a.Y,a.Z}, {b.X,b.Y,b.Z});
		Check(rts::UnchangedShadowProjection(world, prior, sun, sun, 0.1f, dot, true),
			"packed axes include the exact signed scalar threshold");
		Check(!rts::UnchangedShadowProjection(world, prior, sun, sun, 0.1f,
			std::nextafter(dot, 64.0f), true), "one ULP above the scalar threshold rebuilds");
#if defined(_M_X64) || defined(__x86_64__)
		Check(rts::ClassifyShadowProjection(world, prior, sun, sun, 0.1f, dot) == Projection::Unchanged,
			"paired products retain the exact signed scalar threshold");
		Check(rts::ClassifyShadowProjection(world, prior, sun, sun, 0.1f,
			std::nextafter(dot, 64.0f)) == Projection::Changed, "paired products detect a one ULP rotation");
#endif
	}
}

void CheckCasterPlan()
{
	struct Task { Task *m_nextTask; int id; };
	struct Item { Task *task; };
	rts::ShadowCasterPlan<Item, 5> plan;
	// Exercise an exact fit, overflow between casters, overflow during a
	// caster and multiple subsequent list traversals, including empty runs.
	for (bool enabled : {false, true})
	for (bool defer : {false, true})
	for (int firstCount = 0; firstCount <= 7; ++firstCount)
	for (int secondCount = 0; secondCount <= 7; ++secondCount)
	{
		Task poison{nullptr, -1}, tasks[16];
		Task *head = nullptr;
		std::vector<int> first, second, expectedFirst, expectedSecond;
		plan.Begin(enabled, defer);
		int total = 0;
		auto visit = [&](unsigned start, Task *stop, std::vector<int> &ids) {
			auto accept = [&](const Item &item) { ids.push_back(item.task->id); return true; };
			if (plan.VisitReverse(start, accept)) return;
			for (Task *task = head; task != stop; task = task->m_nextTask)
			{
				Check(task && task != &poison && ids.size() < 16, "bounded fallback chain");
				ids.push_back(task->id);
			}
		};
		for (int count : {firstCount, secondCount, 2})
		{
			Task *stop = head;
			Check(plan.CanAppend(count) == (enabled && total + count <= 5),
				"group capacity observes disabled, retired, exact and overflowing plans");
			const unsigned base = plan.Size();
			for (int i = 0; i < count; ++i)
			{
				Task *task = &tasks[total];
				*task = {&poison, total++};
				const bool link = plan.AppendAndNeedsLink({task});
				Check(link == (!enabled || !defer || total > 5), "materialize only on overflow");
				if (link) task->m_nextTask = head;
				head = task;
				expectedSecond.insert(expectedSecond.begin(), task->id);
			}
			for (int i = 0; i < count; ++i) expectedFirst.push_back(total - i - 1);
			visit(base, stop, first);
		}
		visit(0, nullptr, second);
		Check(first == expectedFirst && second == expectedSecond, "caster and stencil orders match prepend");
		plan.Begin(false);
		Check(!plan.Size() && plan.AppendAndNeedsLink({head}), "retirement forgets all deferred work");
	}
}

void CheckCasterWarmup()
{
	int a = 1, b = 2, c = 3;
	struct Task { int *m_volume; };
	Task slots[] = {{nullptr}, {&a}, {nullptr}, {&b}, {&c}};
	std::vector<int> seen;
	auto hint = [&](int i, const Task &slot) {
		Check(slot.m_volume && &slot == &slots[i], "hint reads only a current occupied slot");
		seen.push_back(*slot.m_volume);
	};
	rts::WarmShadowCasterSlots<4>(slots, hint);
	Check(seen == std::vector<int>({1,2}), "hint budget includes holes and excludes the oversized tail");
	seen.clear();
	slots[1].m_volume = nullptr;
	slots[2].m_volume = &c;
	slots[3].m_volume = &a;
	rts::WarmShadowCasterSlots<12>(slots, hint);
	Check(seen == std::vector<int>({3,1,3}), "replaced slots are reread and bounded by the caster capacity");
	auto missing = [&](const Task &slot) {
		Check(!slot.m_volume, "only missing slots use the projection hint");
		seen.push_back(-1 - static_cast<int>(&slot - slots));
	};
	seen.clear();
	rts::WarmShadowCasterInputs<12>(slots, -1, hint, missing);
	rts::WarmShadowCasterInputs<12>(slots, 0, hint, missing);
	Check(seen.empty(), "no inputs before a mesh count is available");
	rts::WarmShadowCasterInputs<12>(slots, 3, hint, missing);
	Check(seen == std::vector<int>({-1,-2,3}), "missing and occupied slots share the live mesh bounds");
	seen.clear();
	slots[0].m_volume = &b;
	slots[2].m_volume = nullptr;
	rts::WarmShadowCasterInputs<4>(slots, 200, hint, missing);
	Check(seen == std::vector<int>({2,-2,-3,1}), "a stale hint never authorizes access to a replaced volume");
	seen.clear();
	rts::WarmShadowCasterInputs<12>(slots, 200, hint, missing);
	Check(seen.size() == 5 && seen.back() == 3, "gather respects the backing array limit");
}

void CheckCasterRuns(bool direct)
{
	struct Object {
		Object *parent = nullptr;
		bool visible = true;
		Object *Get_Container() const { return parent; }
		virtual bool Is_Not_Hidden_At_All() { return visible; }
	};
	struct Mesh : Object { bool ready = true; };
	struct Special : Mesh {
		bool Is_Not_Hidden_At_All() override { Check(false, "no speculative callbacks"); return false; }
	};
	struct Lod : Object {
		bool dirty = false;
		int peeks = 0;
		bool inlineLookup = false;
		Object *slots[5] = {};
		Object *Peek_Shadow_Model(int slot) {
			Check(inlineLookup && slot >= 0 && slot < 5, "direct lookup uses live LOD zero only");
			++peeks;
			return slots[slot];
		}
		bool Are_Sub_Object_Transforms_Dirty() const { return dirty; }
		virtual Object *Peek_Lod_Model(int level, int slot) {
			Check(!inlineLookup && level == 0 && slot >= 0 && slot < 5, "live LOD zero only");
			++peeks;
			return slots[slot];
		}
	} lod;
	lod.inlineLookup = direct;
	Mesh a, b, c, hidden;
	Special special;
	a.parent = b.parent = c.parent = hidden.parent = special.parent = &lod;
	hidden.visible = false;
	lod.slots[3] = &a;
	lod.slots[1] = &hidden;
	lod.slots[2] = &b;
	lod.slots[4] = &c;
	int order[] = {3, 0, 1, 2, 4};
	std::vector<Mesh *> emitted;
	auto visit = [&](int count) {
		emitted.clear();
		lod.peeks = 0;
		return rts::VisitShadowCasterPrefix<5, Object, Mesh>(&lod, count,
			[&](int i) { return order[i]; }, [](int, Object *) {},
			[](Object &o) { return typeid(o) == typeid(Mesh); },
			[](int, Mesh *m) { return m->ready; },
			[&](int, Mesh *m) { emitted.push_back(m); }, direct);
	};
	Check(visit(5) == 5 && lod.peeks == 5 && emitted == std::vector<Mesh *>({&a,&b,&c}),
		"complete clean caster skips hidden and empty slots in model order");
	hidden.visible = true;
	lod.slots[2] = &c;
	Check(visit(5) == 5 && emitted == std::vector<Mesh *>({&a,&hidden,&c,&c}),
		"each visit rereads visibility, reassigned slots and duplicate bindings");
	lod.slots[2] = &special;
	Check(visit(5) == 3 && emitted == std::vector<Mesh *>({&a,&hidden}),
		"specialized leaf and all later slots return to ordinary traversal");
	lod.slots[2] = &b;
	b.ready = false;
	Check(visit(5) == 3 && emitted.size() == 2, "rebuild stops before any suffix publication");
	b.ready = true;
	b.parent = &a;
	Check(visit(5) == 3 && emitted.size() == 2, "live parent required for every mesh");
	lod.dirty = true;
	Check(visit(5) == 0 && !lod.peeks && emitted.empty(), "dirty hierarchy retains virtual validation");
	lod.dirty = false;
	lod.parent = &a;
	Check(visit(5) == 0 && !lod.peeks && emitted.empty(), "nested root retains virtual validation");
	lod.parent = nullptr;
	Check(visit(6) == 0 && !lod.peeks, "oversized caster uses existing walk");
	order[4] = -1;
	Check(visit(5) == 0 && emitted.empty(), "non-LOD input cannot partially publish a caster");

	if (!direct) return;
	order[4] = 4;
	b.parent = &lod; // Undo the deliberately detached leaf from the prefix test.
	hidden.visible = false;
	a.ready = false;
	int effect = 0;
	Mesh *stationary = nullptr;
	rts::ShadowVolumeBindings<5, Object> bindings;
	int warmed = 0;
	auto mixed = [&](int gathered = 0, int first = 0) {
		emitted.clear();
		lod.peeks = warmed = 0;
		lod.dirty = false;
		lod.slots[2] = &b;
		lod.slots[4] = &c;
		for (int i = 0; i < gathered; ++i) bindings.leaves[i] = lod.slots[order[i]];
		bindings.gathered = gathered;
		return rts::VisitShadowVolumeLanes<5, Object, Mesh>(&lod, 5,
			[&](int i) { return order[i]; }, [&](int, Object *) { ++warmed; },
			[](Object &o) { return typeid(o) == typeid(Mesh); },
			[](int, Mesh *m) { return m->ready; },
			[&](int, Mesh *m) { emitted.push_back(m); },
			[&](int, Mesh *m) {
				if (m != stationary) return false;
				emitted.push_back(m);
				return true;
			},
			[&](int i, Mesh *m) {
				Check(!bindings.gathered && !bindings.tail, "forget bindings before slow owner update");
				if (i == 4 && m == &b && effect == 4)
				{
					emitted.push_back(m);
					return true;
				}
				Check(i == 0 && m == &a, "only a slow leaf can replace later bindings");
				emitted.push_back(m);
				lod.slots[2] = effect == 1 ? static_cast<Mesh *>(&special) : &c;
				lod.slots[4] = &b;
				if (effect == 2) lod.dirty = true;
				return effect != 3;
			}, bindings, first);
	};
	a.ready = true;
	Check(mixed(0, 3) == 5 && !bindings.gathered && lod.peeks == 2 && warmed == 2 &&
		emitted == std::vector<Mesh *>({&b,&c}), "resume a fused prefix without requeueing earlier owners");
	order[4] = -1;
	Check(mixed(0, 3) == 3 && emitted.empty() && !bindings.gathered, "suffix gather failure preserves the prefix");
	order[4] = 4;
	Check(mixed() == 5 && bindings.gathered == 5 && bindings.leaves[0] == &a && !bindings.leaves[1] &&
		bindings.leaves[2] == &hidden && lod.peeks == 5 && warmed == 4, "clean seed keeps inactive slots");
	Check(mixed(5) == 5 && bindings.gathered == 5 && !lod.peeks && !warmed &&
		emitted == std::vector<Mesh *>({&a,&b,&c}), "complete live gather can survive a rejected pose");
	Check(mixed(4) == 5 && lod.peeks == 5 && warmed == 4, "partial gather cannot authorize a fast walk");
	b.parent = &a;
	Check(mixed(5) == 3 && !bindings.gathered && !lod.peeks && emitted == std::vector<Mesh *>({&a}),
		"a complete gather never certifies parent ownership");
	b.parent = &lod;
	stationary = &b;
	b.ready = false;
	Check(mixed() == 5 && bindings.gathered == 5 && !bindings.tail && lod.peeks == 5 &&
		emitted == std::vector<Mesh *>({&a,&b,&c}), "an unchanged static sibling preserves forward order and live bindings");
	a.ready = false;
	Check(mixed() == 5 && !bindings.gathered && bindings.tail == 1 &&
		emitted == std::vector<Mesh *>({&a,&c,&b}), "a trailing static sibling contributes no reverse dynamic draw");
	stationary = nullptr;
	effect = 4;
	Check(mixed() == 5 && !bindings.tail, "a final slow update revokes the earlier dynamic tail");
	effect = 0;
	b.ready = true;
	Check(mixed(5) == 5 && !bindings.gathered && lod.peeks == 4 && !warmed &&
		bindings.tail == 2 && emitted == std::vector<Mesh *>({&a,&c,&b}),
		"only the two live dynamic replacements can start the reverse walk");
	Check(mixed() == 5 && emitted == std::vector<Mesh *>({&a,&c,&b}),
		"after a rebuild use live bindings and skip holes and hidden leaves");
	effect = 1;
	Check(mixed() == 3 && !bindings.tail && emitted == std::vector<Mesh *>({&a}),
		"a newly specialized suffix falls back without callbacks");
	effect = 2;
	Check(mixed() == 1 && !bindings.tail && lod.peeks == 5 && emitted.size() == 1,
		"new hierarchy dirtiness stops the fast path before the next lookup");
	effect = 3;
	Check(mixed(5) == -1 && !bindings.gathered && !bindings.tail && !lod.peeks && emitted.size() == 1,
		"retired pre-gathered walk stops without a suffix lookup");
	Check(mixed() == -1 && lod.peeks == 5 && emitted.size() == 1,
		"retired walk stops before the next lookup");
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
void CheckCasterGroups()
{
	using Group = rts::ShadowCasterGroup<int, int, 5>;
	int leaves[] = {12, 13, 14, 15, 16};
	// Cover every visible subset, including hidden gaps, exact batch
	// tails and a failed publication at any ordinal. A declined group
	// leaves speculative destinations outside the committed batch count.
	for (unsigned mask = 0; mask != 32; ++mask)
	for (unsigned room = 0; room <= 5; ++room)
	for (int failure = -1; failure < 5; ++failure)
	{
		Group group(true);
		std::vector<int> expected, updated;
		int packed[7] = {};
		for (int i = 0; i < 5; ++i)
			if (mask & (1u << i))
			{
				Check(group.Hold(i, &leaves[i], &leaves[i]), "hold stable visible leaf");
				expected.push_back(i);
			}
		auto update = [&](int i, int *mesh, const int *proof) {
			Check(mesh == &leaves[i] && proof == mesh, "borrow belongs to the current leaf");
			updated.push_back(i);
		};
		auto write = [&](int i, int *mesh, const int *proof, unsigned offset) {
			Check(offset < room, "group never crosses the flush boundary");
			update(i, mesh, proof);
			if (i == failure) return false;
			packed[1 + offset] = *mesh;
			return true;
		};
		const unsigned draws = group.Finish(true, room, update, write);
		const bool failed = failure >= 0 && (mask & (1u << failure));
		Check(draws == (failed || room < expected.size() ? 0u : expected.size()) &&
			updated == expected && !group.Size(), "whole batch cursor and ordered owner updates");
		for (unsigned i = 0; i < draws; ++i)
			Check(packed[1 + i] == leaves[expected[draws - 1 - i]], "packed draws match reverse stencil order");
	}
	Group pending(true);
	std::vector<int> updates;
	auto normal = [&](int i, int *, const int *) { updates.push_back(i); };
	Check(pending.Hold(0, leaves, leaves) && !pending.Hold(1, leaves + 1, nullptr), "missing proof interrupts group");
	pending.Drain(normal);
	Check(updates == std::vector<int>({0}) && !pending.Hold(2, leaves + 2, leaves + 2),
		"drain pending work before a callback and seal the remainder of the walk");
	Group partial(true);
	Check(partial.Hold(4, leaves, leaves) && !partial.Finish(false, 4, normal,
		[](int, int *, const int *, unsigned) { Check(false, "partial walk cannot pack"); return false; }) &&
		updates == std::vector<int>({0, 4}), "unproven suffix resumes after the emitted prefix");
}
#endif

void CheckLimits()
{
	std::vector<float> xyz(3 * Block::MaxVertices);
	std::vector<unsigned short> elements(Block::MaxIndices);
	float world[12] = {};
	rts::ShadowStreamRun run;
	for (int i = 0; i < 2; ++i)
	{
		const Block *block = Block::Create(xyz.data(), i ? 3 : Block::MaxVertices,
			elements.data(), i ? Block::MaxIndices : 3);
		Check(block && run.Append(block, world) && !run.Append(block, world) &&
			run.count == 1 && block->ReferenceCount() == 2, "bounded XYZ and R16 totals");
		run.Clear();
		block->Release();
	}
}

} // namespace

int main()
{
	CheckStaticCapture();
	CheckCursor();
	CheckRemovalDuringAdmission();
	CheckSecondPass();
#if defined(_M_X64) || defined(__x86_64__)
	CheckShadowWorld();
#endif
	CheckCasterProjection();
	CheckCasterPlan();
	CheckCasterWarmup();
	CheckCasterRuns(false);
	CheckCasterRuns(true);
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	CheckCasterGroups();
#endif
	CheckLimits();
	return 0;
}
