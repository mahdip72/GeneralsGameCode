/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "ImmutableShadowRun.h"
#include "ShadowCasterStream.h"
#include "ShadowCasterRun.h"
#include "ShadowPackStream.h"
#include "ShadowCasterSlice.h"
#include "ShadowCasterSeal.h"
#include "Lib/ShadowAheadDiagnostics.h"
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#include "ShadowOverlap.h"
#endif
#include "Renderer/ImmutableShadowBatch.h"
#include "ShadowPassWalk.h"
#include "Renderer/ShadowVolumeUploadBatch.h"
#include "Renderer/ShadowBufferRecovery.h"
#include <atomic>
#include <cstdint>
#include <functional>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace {
using Block = rts::render::ImmutableShadowGeometry;
using Draw = rts::render::ImmutableShadowDraw;
using Run = rts::ImmutableShadowRun;

void Check(bool valid, const char *message)
{
	if (!valid)
	{
		std::fprintf(stderr, "%s\n", message);
		std::exit(1);
	}
}

void CheckShadowAheadProbe()
{
	static rts::ShadowAheadProbe probe;
	float world[12]{}, box[6]{}, light[3]{};
	const auto flush = [&] { probe.Flush([] { return 100LL; }); };
	const auto classify = [&](float floor = 0.f, unsigned table = 1, unsigned controls = 0x1f80) {
		probe.Classified(world, box, light, floor, table, 12, controls, 140, [] { return 150LL; });
	};
	const auto capture = [&] { probe.Capture(world, box, 0x1f80); };
	probe.Begin(17);
	capture();
	flush();
	classify();
	Check(!probe.row->candidates && probe.row->classified == 1, "no prediction before a real classification");
	probe.Begin(17);
	capture();
	world[0] = -0.f;
	capture();
	capture();
	flush();
	flush();
	classify();
	Check(probe.row == &probe.rows[1] && probe.row->candidates == 1 && probe.row->groups == 1 &&
		probe.row->exact == 1 && probe.row->timed == 1 && probe.row->lead == 40 && probe.row->ticks == 10,
		"one changed signed-zero pose captures one flushed request on a repeat");
	probe.Begin(18);
	world[0] = 1.f;
	capture();
	world[0] = 2.f;
	capture();
	flush();
	classify();
	Check(probe.row == &probe.rows[0] && probe.row->captured == 1 && !probe.row->geometry,
		"an intervening transform cannot alter a sealed candidate");
	probe.Begin(19);
	world[0] = 3.f;
	capture();
	flush();
	box[2] = -0.f;
	classify();
	Check(probe.row->captured == 2 && !probe.row->geometry, "box bytes belong to the capture");
	for (unsigned i = 0; i < 3; ++i) {
		probe.Begin(20 + i);
		world[0] += 1.f;
		capture();
		flush();
		classify(-0.f, i ? 2 : 1, i == 2 ? 0x9f80 : 0x1f80);
	}
	Check(probe.row->geometry == 3 && !probe.row->exact,
		"bound matches alone cannot prove the floor, table or floating point controls");
	probe.Begin(23);
	world[0] += 1.f;
	capture();
	Check(probe.row->candidates == 5, "changed arithmetic mode declines early");
	classify();
	probe.Begin(24);
	world[0] += 1.f;
	capture();
	classify();
	Check(probe.row->captured == 5, "unflushed requests do not count toward exposure");
	for (unsigned i = 0; i < 9; ++i) probe.Begin(25 + i);
	world[0] += 1.f;
	capture();
	Check(probe.row->candidates == 6, "expired training data does not generate requests");
	unsigned slots = 0;
	for (unsigned i = 0; i < 4096; ++i)
		if (probe.Sample()) slots |= 1u << (i % 16);
	Check(slots == 0xffff, "counter sampling can observe every position in repeating casters");
}

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
void CheckShadowOverlap()
{
	using Page = rts::ShadowOverlapPage;
	struct V {
		float X, Y, Z;
		void Set(float x, float y, float z) { X = x; Y = y; Z = z; }
	};
	struct Bounds { V Center, Extent; };
	struct Restore { unsigned mode; ~Restore() { _mm_setcsr(mode); } } restore{_mm_getcsr()};
	const unsigned mode = _MM_MASK_MASK;
	_mm_setcsr(mode);
	auto *page = new(std::nothrow) Page;
	Check(page && page->Available(), "one owner allocation for shadow overlap");
	page->Begin();
	float world[12]{};
	V sun{3.f, 2.f, 30.f};
	const Bounds box{{4.f, 8.f, 6.f}, {2.f, 1.f, 3.f}};
	rts::render::ShadowFaceBlock blocks[3];
	for (unsigned i = 0; i < 12; ++i)
		blocks[i / 4].Set(i % 4, V{float(i), 0.f, 0.f}, V{1.f, 0.f, 0.f});
	page->Remember(world, sun, 0.f, 23, blocks, 9);
	page->Begin();
	page->Capture(world, box, mode);
	Check(!page->size, "skip unchanged world");
	world[0] = -0.f;
	page->Capture(world, box, mode);
	page->Capture(world, box, mode);
	auto lookup = [&] { return page->Lookup(world, box, sun, 0.f, mode); };
	Check(page->size == 1 && !lookup(), "first changed pose only and no unpublished group");
	++page->group;
	Check(lookup() == page->inputs, "matching immutable request");
	world[0] = 0.f;
	Check(!lookup(), "changed world sign");
	world[0] = -0.f;
	Bounds changed = box;
	changed.Extent.Y = 2.f;
	Check(!page->Lookup(world, changed, sun, 0.f, mode) &&
		!page->Lookup(world, box, sun, -0.f, mode) &&
		!page->Lookup(world, box, sun, 0.f, mode | _MM_FLUSH_ZERO_MASK),
		"world-space bounds, floor and controls must be exact");
	sun.X = 2.f;
	Check(!lookup(), "live sun changed");
	sun.X = 3.f;

	// Neither the owner scratch nor any of the source face arrays may
	// be consulted once the request has been sealed.
	const auto inverse = [](const float (&rows)[12], const Page::Point &light, Page::Point &local) {
		local = {light.X + 1.f, light.Y, light.Z};
		_mm_setcsr(_mm_getcsr() | _MM_EXCEPT_INEXACT);
		return std::signbit(rows[0]);
	};
	const V expectedLight{4.f, 2.f, 30.f};
	rts::render::ShadowStripMask expected;
	expected.Classify(23, blocks, 9, expectedLight);
	std::memset(blocks, 0, sizeof(blocks));
	world[0] = 1.f;
	page->Retain();
	Check(!page->Available() && !page->Begin(), "pending job blocks reuse");
	const auto saved = mode | _MM_ROUND_DOWN | _MM_EXCEPT_UNDERFLOW;
	_mm_setcsr(saved);
	page->Run(0, 0, 1, inverse, [] { return false; });
	Check(_mm_getcsr() == saved && page->finished[0] && page->output[0].valid,
		"worker restores controls and exception flags");
	auto &out = page->output[0];
	V light{};
	Check(!out.Transform(light), "changed rounding mode rejects prepared inverse");
	_mm_setcsr(mode);
	auto reference = box;
	float scale = 0.f;
	Check(rts::ProjectShadowBounds(reference, sun, 0.f, scale), "ordinary projection accepted");
	const unsigned flags = _mm_getcsr();
	_mm_setcsr(mode | _MM_EXCEPT_UNDERFLOW);
	Bounds projected{};
	float distance = 0.f;
	out.Project(projected, distance);
	Check(!std::memcmp(&reference, &projected, sizeof(reference)) && !std::memcmp(&scale, &distance, sizeof(scale)) &&
		_mm_getcsr() == (flags | _MM_EXCEPT_UNDERFLOW), "bitwise projection and sticky flags");
	Check(out.SameProjection(reference, scale, mode | _MM_EXCEPT_UNDERFLOW) &&
		!out.SameProjection(changed, scale, mode | _MM_EXCEPT_UNDERFLOW), "projection verification detects altered inputs");
	_mm_setcsr(mode);
	Check(out.Transform(light) && !std::memcmp(&expectedLight, &light, sizeof(light)) &&
		(_mm_getcsr() & _MM_EXCEPT_INEXACT), "inverse flags delivered on use");
	Check(out.SameLight(expectedLight, mode) && !out.SameLight(expectedLight, mode | _MM_EXCEPT_INVALID),
		"verification rejects incorrect floating point status");
	rts::render::ShadowStripMask mask;
	Check(!out.Classify(24, 9, light, mask) && !out.Classify(23, 8, light, mask) &&
		!out.Classify(23, 9, sun, mask) && !mask.Valid(), "new table, face count or local light reject");
	unsigned char actual[9], comparison[9];
	const unsigned before = _mm_getcsr();
	Check(out.Classify(23, 9, light, mask) && out.SameMask(expected, before) &&
		mask.Expand(actual, 9) && expected.Expand(comparison, 9) &&
		!std::memcmp(actual, comparison, 9), "copied partial face block matches ordinary classification");
	page->finished[0] = false;
	page->Run(0, 0, 1, inverse, [] { return true; });
	Check(!page->finished[0], "cancelled job cannot publish old output");
	page->Run(0, 0, 1, [](const auto &, const auto &, auto &) { return false; }, [] { return false; });
	Check(page->finished[0] && !page->output[0].valid, "failed inverse leaves the owner in control");
	page->Release();
	Check(page->Available(), "retired job permits the following display");
	_mm_setcsr(mode);
	// New adjacency IDs can collide modulo 1024. A live lease must
	// prevent reclamation, including when the directory is under pressure.
	for (unsigned i = 0; i < 240; ++i) page->Begin();
	page->Remember(world, sun, 0.f, 23, blocks, 9);
	float other[12]{};
	page->Remember(other, sun, 0.f, 1047, blocks, 9);
	page->Retain();
	Check(!page->Begin(), "cannot recycle a borrowed face table");
	page->Release();
	Check(page->Begin(), "retired page can recycle");
	world[0] = 2.f;
	page->Capture(world, box, mode);
	Check(!page->size, "old offsets do not survive directory recycling");
	page->Remember(other, sun, 0.f, 1047, blocks, 9);
	page->Begin();
	other[0] = 1.f;
	page->Capture(other, box, mode);
	Check(page->size == 1 && page->inputs[0].table == 1047, "new map can learn fresh tables");
	page->Release();
}
#endif

struct Volume
{
	float xyz[12] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
	unsigned short indices[6] = { 0, 1, 2, 2, 1, 3 };
	int activeVertices = 4, activePolygons = 2;
	int GetNumActiveVertex() const { return activeVertices; }
	int GetNumActivePolygon() const { return activePolygons; }
	int GetNumVertex() const { return 4; }
	int GetNumPolygon() const { return 2; }
	const float *GetVertex(int i) const { return xyz + 3 * i; }
	const unsigned short *GetIndexData() const { return indices; }
};

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
using PackSnapshot = rts::ImmutableShadowSnapshot;
using PackResult = PackSnapshot::PackResult;

void CheckPreparedReentry()
{
	using Walk = rts::ShadowPassWalk;
	struct Batch {
		bool current = true;
		bool IsCurrent() const { return current; }
	} batch;
	struct Mesh {
		int refs = 1;
		std::function<void()> validate, destroy;
		void Add_Ref() { ++refs; }
		void Release_Ref() { if (!--refs && destroy) destroy(); }
		int Num_Refs() const { return refs; }
		void Validate_Transform() { Check(refs == 2, "pin validation receiver"); validate(); }
	} mesh, replacement;
	int volume = 1, other = 2;
	struct Owner { Mesh *mesh; int *geometry; } owner{&mesh, &volume};
	struct Task { Owner *m_parentShadow; unsigned m_geometryRevision, m_meshIndex, m_lightIndex; };
	Task task{&owner, 9, 2, 0};
	struct Draw { Task *task; mutable Mesh *mesh; mutable int *geometry; unsigned revision; };
	Draw draw{&task, &mesh, &volume, 9};
	int probes = 0;
	auto run = [&] {
		probes = 0;
		return Walk::ValidatePrepared(batch, draw, [&](Owner &live, unsigned slot, unsigned light) {
			++probes;
			return slot == 2 && !light && draw.mesh == live.mesh && draw.geometry == live.geometry;
		});
	};
	mesh.validate = [] {};
	Check(run() == Walk::Visited && probes == 2 && mesh.refs == 1 && draw.geometry == &volume,
		"an unchanged callback keeps its draw and releases the pin");
	mesh.validate = [&] { ++task.m_geometryRevision; };
	Check(run() == Walk::UseTaskList && !draw.geometry && !draw.mesh && probes == 1,
		"same-pass revision change revokes both borrows before a second slot read");
	draw = {&task, &mesh, &volume, task.m_geometryRevision};
	mesh.validate = [&] { owner.geometry = &other; };
	Check(run() == Walk::UseTaskList && !draw.geometry && !draw.mesh && probes == 2,
		"same-revision replacement must resolve its new live geometry");
	owner.geometry = &volume;
	draw = {&task, &mesh, &volume, task.m_geometryRevision};
	mesh.validate = [&] { owner.mesh = &replacement; };
	Check(run() == Walk::UseTaskList && !draw.geometry && !draw.mesh && probes == 2,
		"same-slot mesh replacement invalidates the transform and later replay");
	draw = {&task, &mesh, &volume, task.m_geometryRevision};
	mesh.validate = [] { Check(false, "do not validate an unproven mesh"); };
	Check(run() == Walk::UseTaskList && probes == 1 && !draw.geometry && !draw.mesh,
		"unproven slot resolves directly on the ordinary path");
	owner.mesh = &mesh;
	draw = {&task, &mesh, &volume, task.m_geometryRevision};
	mesh.validate = [&] { batch.current = false; draw.mesh = &replacement; draw.geometry = &other; };
	Check(run() == Walk::Retired && draw.mesh == &replacement && draw.geometry == &other && probes == 1,
		"retirement cannot touch the new pass's plan or the former owner");
	batch.current = true;
	draw = {&task, &mesh, &volume, task.m_geometryRevision};
	mesh.validate = [&] { mesh.Release_Ref(); };
	mesh.destroy = [&] { batch.current = false; draw.geometry = &other; };
	Check(run() == Walk::Retired && !mesh.refs && draw.geometry == &other && probes == 1,
		"last-reference callback retirement also leaves the replacement plan intact");

	// Two draws from one live owner. Validation of A can remove B
	// without touching the task revision, volume, or render epoch.
	for (bool retained : {false, true})
	{
		batch.current = true;
		Mesh a, b, rebound;
		if (retained) b.Add_Ref();
		bool destroyed = false;
		b.destroy = [&] { destroyed = true; };
		struct Slots { Mesh *models[2]; int *volumes[2]; } slots{{&a, &b}, {&volume, &other}};
		struct Job { Slots *m_parentShadow; unsigned m_geometryRevision, m_meshIndex, m_lightIndex; };
		Job first{&slots, 7, 0, 0}, second{&slots, 7, 1, 0};
		struct Entry { Job *task; mutable Mesh *mesh; mutable int *geometry; unsigned revision; };
		rts::render::ShadowVolumePassPlan<Entry, 2> plan;
		plan.Begin(true);
		plan.Append({&second, &b, &other, 7});
		plan.Append({&first, &a, &volume, 7});
		a.validate = [&] {
			slots.models[1] = &rebound;
			b.Release_Ref();
		};
		b.validate = [] { Check(false, "never validate the detached second mesh"); };
		for (bool replay : {false, true})
		{
			unsigned reads = 0, ordinary = 0;
			auto visit = [&](const Entry &entry) {
				const auto bound = [&](Slots &live, unsigned k, unsigned light) {
					return k < 2 && !light && live.models[k] == entry.mesh && live.volumes[k] == entry.geometry;
				};
				if (!Walk::PreparedBound(batch, entry, bound))
				{
					Check(entry.task == &second && slots.models[1] == &rebound && destroyed != retained,
						"only B resolves through its live replacement");
					++ordinary;
					return true;
				}
				Check(entry.mesh == &a && !ordinary, "only the bound first draw can read its mesh");
				++reads;
				if (!replay)
					Check(Walk::ValidatePrepared(batch, entry, bound) == Walk::Visited,
						"A remains valid while its callback detaches B");
				return true;
			};
			Check(plan.VisitReverse(0, visit) && reads == 1 && ordinary == 1,
				"first capture and replay both reject B even with an external reference");
		}
		if (retained) b.Release_Ref();
		Check(destroyed, "release fixture leaves no extra mesh references");
	}
}

void CheckColdShadowUploads()
{
	using namespace rts::render;
	struct Task
	{
		ShadowSecondPassUploadReuseRecord *storage;
		bool m_hasUpload;
		mutable int reads;
		ShadowSecondPassUploadReuseRecord &uploadStorage() const { ++reads; return *storage; }
	};
	ShadowSecondPassUploadReuseRecord records[2];
	Task a{&records[0], false, 0}, b{&records[1], false, 0};
	rts::InvalidateShadowUpload(a);
	Check(!rts::FindShadowUpload(a) && !a.reads, "immutable tasks never touch unused page records");

	int geometry, vertex, index;
	ShadowSecondPassUploadReuseQuery q;
	q.task = &a;
	q.geometry = &geometry;
	q.geometryRevision = 11;
	q.transform[0] = q.transform[5] = q.transform[10] = 1.0f;
	q.vertexBuffer = &vertex;
	q.indexBuffer = &index;
	q.renderEpoch = 7;
	q.vertexDiscardGeneration = 5;
	q.indexDiscardGeneration = 9;
	q.vertexCount = 4;
	q.indexCount = 6;
	q.vertexCursor = q.vertexCapacity = q.indexCursor = q.indexCapacity = 64;
	rts::PublishShadowUpload(a, q, 12, 18);
	auto other = q;
	other.task = &b;
	rts::PublishShadowUpload(b, other, 16, 24);
	const auto *record = rts::FindShadowUpload(a);
	Check(record == records && !CanReuseShadowSecondPassUpload(*record, q), "second pass must be frozen");
	q.secondPassFrozen = other.secondPassFrozen = true;
	Check(CanReuseShadowSecondPassUpload(*record, q) && record->vertexStart == 12 && record->indexStart == 18 &&
		!CanReuseShadowSecondPassUpload(*record, other), "sibling slots have independent proofs and offsets");
	auto changed = q;
	++changed.geometryRevision;
	Check(ShadowSecondPassUploadReuseReason(*record, changed) == ShadowReuseGeometryChanged, "changed revision");
	changed = q;
	changed.transform[3] = 3.0f;
	Check(ShadowSecondPassUploadReuseReason(*record, changed) == ShadowReuseTransformChanged, "changed pose");
	changed = q;
	++changed.indexDiscardGeneration;
	Check(ShadowSecondPassUploadReuseReason(*record, changed) == ShadowReuseIndexDiscarded, "discarded page");
	changed = q;
	++changed.renderEpoch;
	Check(!CanReuseShadowSecondPassUpload(*record, changed), "changed render");
	rts::InvalidateShadowUpload(a);
	const auto reads = a.reads;
	rts::InvalidateShadowUpload(a);
	Check(!record->valid && !rts::FindShadowUpload(a) && a.reads == reads &&
		rts::FindShadowUpload(b) == &records[1] && CanReuseShadowSecondPassUpload(records[1], other),
		"switching to immutable clears only this slot and stays cold on later calls");
	rts::PublishShadowUpload(a, changed, 24, 36);
	Check(rts::FindShadowUpload(a) == record && record->vertexStart == 24 && record->indexStart == 36 &&
		CanReuseShadowSecondPassUpload(*record, changed) && !CanReuseShadowSecondPassUpload(*record, q),
		"return to page submission replaces the old proof");
}

void CheckPackedCasterRows()
{
	rts::ShadowPackStream pack;
	float world[12] = { 1,0,0,123, 0,1,0,456, 0,0,1,789 };
	constexpr unsigned last = rts::ShadowPackStream::Capacity - 1;
	auto &row = pack.rows[last];
	pack.Begin();
	Check(!pack.MatchProjection(last, 9, 21, world), "cold caster cannot skip the ordinary signed projection");
	row.Remember(8, 21, pack.controls, world, 5, 4, 6, false);
	Check(pack.MatchProjection(last, 9, 21, world) && pack.Matched(last), "accepted adjacent clean pose");
	Check(!pack.MatchProjection(last, 9, 22, world) && !pack.Matched(last) &&
		!pack.MatchProjection(last, 10, 21, world) && !pack.MatchProjection(last + 1, 9, 21, world),
		"changed history revision, render gap and oversized caster decline");
	for (float &value : world)
	{
		unsigned int bits;
		std::memcpy(&bits, &value, sizeof(bits));
		const unsigned int changed = bits ^ (value == 0.f ? 0x80000000u : 1u);
		std::memcpy(&value, &changed, sizeof(changed));
		Check(!pack.MatchProjection(last, 9, 21, world), "every world bit matters, including signed zero");
		std::memcpy(&value, &bits, sizeof(bits));
	}
	const unsigned int controls = _mm_getcsr();
	_mm_setcsr(controls ^ 0x2000u);
	pack.Begin();
	const bool altered = pack.MatchProjection(last, 9, 21, world);
	_mm_setcsr(controls);
	pack.Begin();
	Check(!altered && pack.MatchProjection(last, 9, 21, world), "changed FP controls require re-evaluation");
	row.Remember(9, 22, pack.controls, world, 6, 4, 6, true);
	pack.Begin();
	Check(!pack.Matched(last) && pack.MatchProjection(last, 10, 22, world) && row.slot == 6,
		"re-published row retains its exact world but clears transient authorization");
	pack.Invalidate(last);
	Check(!pack.Matched(last) && !pack.MatchProjection(last, 10, 22, world), "explicit orientation write retires the row");
	row.Remember(~0u, 22, pack.controls, world, 6, 4, 6, false);
	Check(!pack.MatchProjection(last, 1, 22, world), "render wrap takes the ordinary path");
	row.Remember(10, 22, pack.controls, world, 6, 4, 5, false);
	Check(!pack.MatchProjection(last, 11, 22, world), "partial triangle cannot enter the packed stream");
}

void CheckCasterManifest()
{
	rts::ShadowPackStream pack;
	pack.manifest = new rts::ShadowCasterManifest;
	auto &map = *pack.manifest;
	int root, source, leaves[4], geometry[4], other;
	float sun[3] = {4.f, 5.f, 6.f};
	float world[4][12] = {};
	pack.Begin();
	Check(!map.Current(&root, &source, 4, pack.controls, sun, 12), "unseeded manifest");
	map.Begin(&root, &source, 4, pack.controls, sun);
	for (int i = 0; i < 4; ++i)
	{
		world[i][3] = static_cast<float>(i);
		auto &row = pack.rows[i];
		const bool active = i == 0 || i == 2;
		row.Remember(11, 17, pack.controls, world[i], 9000 + i, 4, 6, false);
		map.Record(i, 10 - i, i == 3 ? nullptr : &leaves[i], &geometry[i], nullptr,
			17, active, &world[i], row);
	}
	map.epoch = 11;
	Check(map.draws == 2 && pack.rows[1].epoch == 0 && pack.rows[3].epoch == 0 &&
		map.Current(&root, &source, 4, pack.controls, sun, 12), "visible subset and inactive pose isolation");
	Check(!map.Current(&other, &source, 4, pack.controls, sun, 12) &&
		!map.Current(&root, &other, 4, pack.controls, sun, 12) &&
		!map.Current(&root, &source, 3, pack.controls, sun, 12) &&
		!map.Current(&root, &source, 4, pack.controls ^ 0x2000, sun, 12) &&
		!map.Current(&root, &source, 4, pack.controls, sun, 13),
		"root, source, slot count, FP controls and adjacent epoch");
	sun[0] += 1.f;
	Check(!map.Current(&root, &source, 4, pack.controls, sun, 12), "changed light");
	sun[0] -= 1.f;
	Check(!map.SameBinding(1, 9, &leaves[1], &geometry[1], nullptr, 18) &&
		!map.SameBinding(1, 9, &leaves[1], &other, nullptr, 17) &&
		!map.SameBinding(2, 8, &leaves[2], &geometry[2], &other, 17) &&
		!map.SameBinding(3, 6, nullptr, &geometry[3], nullptr, 17),
		"hidden revision, owner replacement, static binding and remapped hole");
	Check(!map.SamePose(0, false, world[0], pack.rows[0], 17, 9000) &&
		!map.SamePose(0, true, world[0], pack.rows[0], 18, 9000) &&
		!map.SamePose(0, true, world[0], pack.rows[0], 17, 9001) &&
		!map.SamePose(1, true, world[1], pack.rows[1], 17, 9001), "visibility, task and sealed owner changes");
	int *binding[4] = {&leaves[0], &leaves[1], &leaves[2], nullptr};
	std::vector<int> owners, destinations;
	auto validate = [&](int i) {
		return map.SameBinding(i, 10 - i, binding[i], &geometry[i], nullptr, 17) &&
			(!binding[i] || map.SamePose(i, i != 1, world[i], pack.rows[i], 17, 9000 + i));
	};
	auto publish = [&](int i, unsigned offset) { owners.push_back(i); destinations.push_back(offset); };
	binding[3] = &other;
	Check(!map.Visit(validate, publish) && owners.empty(), "late hole replacement cannot update a prefix");
	binding[3] = nullptr;
	world[1][11] = 0.1f;
	Check(!map.Visit(validate, publish) && owners.empty(), "a changed hidden transform also rejects the manifest");
	world[1][11] = 0.f;
	world[2][0] = 0.001f;
	Check(!map.Visit(validate, publish) && owners.empty(), "changed visible pose rejects the whole caster");
	world[2][0] = 0.f;
	Check(map.Visit(validate, publish) && owners == std::vector<int>({0, 2}) &&
		destinations == std::vector<int>({1, 0}), "unchanged owner order and reverse draw slots");
	pack.Invalidate(1);
	Check(!map.Current(&root, &source, 4, pack.controls, sun, 12), "any history write retires the manifest");
}

void CheckCasterEpochs()
{
	constexpr unsigned long long first = 0x100000001ull, next = 0x200000001ull;
	rts::ShadowPackStream pack;
	pack.manifest = new rts::ShadowCasterManifest;
	auto &map = *pack.manifest;
	Volume volume;
	PackSnapshot owners[3];
	struct Task { Task *m_nextTask = nullptr; } tasks[3], prefix, overflow;
	int root, source, leaves[3];
	unsigned int slots[3] = {}, revisions[3] = {31, 32, 33};
	float light[3] = {3, 2, 1}, poses[3][12] = {};
	pack.Begin();
	map.Begin(&root, &source, 3, pack.controls, light);
	for (int k = 0; k < 3; ++k)
	{
		auto &row = pack.rows[k];
		if (k != 1)
		{
			Check(owners[k].Get(volume, 4, 6) != nullptr, "epoch fixture sealed geometry");
			slots[k] = owners[k].PublishStream(volume, 4, 6, &tasks[k], revisions[k], 8);
			Check(slots[k] != 0, "epoch fixture stable visit");
			row.Remember(8, revisions[k], pack.controls, poses[k], slots[k], 4, 6, false);
		}
		map.Record(k, k, &leaves[k], &owners[k], nullptr, revisions[k], k != 1, &poses[k], row);
	}
	map.Seal(8, 0);
	Check(!map.SameHierarchy(0) && !map.SameHierarchy(first), "cold hierarchy needs live validation");
	map.Seal(8, first);
	Check(map.SameHierarchy(first) && !map.SameHierarchy(0) && !map.SameHierarchy(next),
		"nonzero generation equality includes all 64 bits");
	Check(map.Current(&root, &source, 3, pack.controls, light, 9) &&
		!map.Current(&root, &source, 3, pack.controls ^ 0x2000, light, 9) &&
		!map.Current(&root, &source, 3, pack.controls, light, 10),
		"matching hierarchy never overrides FP controls or render gaps");
	light[1] = -1;
	Check(!map.Current(&root, &source, 3, pack.controls, light, 9), "matching hierarchy never overrides light");
	light[1] = 2;

	std::vector<int> published;
	auto validate = [&](int k) {
		if (!map.SameSlot(k, k, &owners[k], nullptr, revisions[k])) return false;
		if (!map.Visible(k)) return true;
		return map.SameObject(k, &leaves[k]) && map.SameRow(pack.rows[k], revisions[k], slots[k]) &&
			PackSnapshot::PreviousStream(slots[k], &owners[k], &tasks[k], revisions[k], 9);
	};
	auto emit = [&](int k, unsigned offset) { published.push_back(10 * k + offset); };
	Check(map.Visit(validate, emit) && published == std::vector<int>({1, 20}),
		"certified pose keeps owner order and reverse output");
	published.clear();
	++revisions[1];
	Check(!map.Visit(validate, emit) && published.empty(), "hidden slot revision still matters");
	--revisions[1];
	++revisions[2];
	Check(!map.Visit(validate, emit) && published.empty(), "late task edit leaves prefix untouched");
	--revisions[2];
	Check(!map.SameObject(2, &leaves[0]) && !map.SameSlot(2, 2, &owners[2], &volume, 33) &&
		!map.SameRow(pack.rows[2], 33, slots[0]), "changed binding, VB or stream slot cannot reuse");
	// The retained publication changes the manager head once on the
	// deferred route. A failed grouped write still queues every draw.
	struct Entry { Task *task; unsigned int visit; };
	for (bool deferred : {false, true})
	{
		rts::ShadowCasterPlan<Entry, 3> plan;
		plan.Begin(true, deferred);
		prefix.m_nextTask = tasks[0].m_nextTask = tasks[2].m_nextTask = &overflow;
		Task *head = nullptr;
		int heads = 0;
		auto setHead = [&](Task *task, bool link) {
			if (link) task->m_nextTask = head;
			head = task;
			++heads;
		};
		setHead(&prefix, plan.AppendAndNeedsLink({&prefix, 0}));
		Check(plan.CanAppend(map.draws) && !plan.CanAppend(map.draws + 1), "reserve complete caster only");
		auto append = [&](int k, unsigned offset) {
			// Simulate decline on the last write. No active visit on that entry.
			plan.AppendReserved({&tasks[k], offset ? slots[k] : 0}, offset, setHead);
		};
		++revisions[2];
		Check(!map.Visit(validate, append) && plan.Size() == 1 && head == &prefix,
			"late rejection leaves the reserved plan and prior manager head untouched");
		--revisions[2];
		Check(map.Visit(validate, append) && head == &tasks[2] && heads == (deferred ? 2 : 3) &&
			tasks[2].m_nextTask == (deferred ? &overflow : &tasks[0]),
			"publish the newest task and keep the declined suffix");
		std::vector<Task *> order;
		auto reverse = [&](const Entry &draw) {
			order.push_back(draw.task);
			Check(draw.visit == (draw.task == &tasks[0] ? slots[0] : 0), "preserve per-draw visit");
			return true;
		};
		Check(plan.VisitReverse(1, reverse) && order == std::vector<Task *>({&tasks[2], &tasks[0]}),
			"reverse caster order excludes hidden slots");
		order.clear();
		Check(plan.VisitReverse(0, reverse) && order == std::vector<Task *>({&tasks[2], &tasks[0], &prefix}),
			"second pass includes the prior caster");
		setHead(&overflow, plan.AppendAndNeedsLink({&overflow, 0}));
		Check(head == &overflow && head->m_nextTask == &tasks[2] && tasks[2].m_nextTask == &tasks[0] &&
			tasks[0].m_nextTask == &prefix && !prefix.m_nextTask && !plan.CanAppend(0),
			"overflow restores the exact reserved group links");
	}
	owners[2].RevokeTaskVisit(8);
	Check(!map.Visit(validate, emit) && published.empty(), "reentrant revocation defeats a matching root");
	map.Seal(0, next);
	Check(!map.SameHierarchy(next), "declined publication cannot retag");
	map.Seal(9, next);
	pack.Invalidate(1);
	Check(!map.SameHierarchy(next), "history write retires hierarchy association");
	map.Seal(9, next);
	map.Begin(&root, &source, 3, pack.controls, light);
	Check(!map.SameHierarchy(next) && !map.generation, "new seed starts untrusted");
}

void CheckCasterActivation()
{
	struct Geometry { PackSnapshot snapshot; } geometry[5];
	struct Task {
		Geometry *m_volume;
		void *m_vertexSlot;
		unsigned m_streamVisit, m_geometryRevision;
	} tasks[5] = {};
	Volume volume;
	struct Batch {
		struct Upload { Geometry *geometry; unsigned vertexCount, indexCount; } volumes[4];
		struct Binding { Task *task; } draws[4];
		unsigned revisions[4], visits[4], renderEpoch;
		Draw packed[4];
	} batch = {};
	batch.renderEpoch = 9;
	rts::ShadowPackRow rows[5] = {};
	float world[5][12] = {};
	constexpr unsigned visible = 0xdu; // Slots 0, 2 and 3. Trailing inactive owner at 4.
	for (unsigned k = 0; k < 5; ++k)
	{
		if (!(visible & (1u << k))) continue;
		Task &task = tasks[k];
		task.m_volume = &geometry[k];
		task.m_geometryRevision = k ? k + 22 : ~0u;
		auto &snapshot = geometry[k].snapshot;
		Check(snapshot.Get(volume, 4, 6), "activate sealed owner");
		task.m_streamVisit = snapshot.PublishStream(volume, 4, 6, &task, task.m_geometryRevision, 8);
		Check(task.m_streamVisit, "activate stable stream slot");
		world[k][11] = static_cast<float>(k + 1);
		rows[k].Remember(8, task.m_geometryRevision, 0, world[k], task.m_streamVisit, 4, 6, false);
	}

	unsigned rejected = 5, advances = 0, written = 0, visited = 0, order[3] = {};
	auto activate = [&](unsigned epoch, unsigned mask, unsigned size, unsigned count) {
		visited = 0;
		return PackSnapshot::ActivateCaster<16>(tasks, count, mask, size, epoch,
			[&](unsigned k) { visited |= 1u << k; return k != rejected; },
			[&](unsigned k, const Block *block) {
				auto &task = tasks[k];
				Check(visited == 31 && block && block == PackSnapshot::PreviousStream(
					task.m_streamVisit, &task.m_volume->snapshot, &task, task.m_geometryRevision, epoch),
					"every owner including the last hidden one is checked before the first mutation");
				if (!++task.m_geometryRevision) ++task.m_geometryRevision;
				++advances;
			},
			[&](unsigned k, unsigned offset) {
				const auto &task = tasks[k];
				Check(written < 3 && advances == written + 1 &&
					PackSnapshot::ReadTaskVisit(task.m_streamVisit, &task, task.m_geometryRevision, epoch),
					"one current owner for every publication");
				order[written++] = 10 * k + offset;
				// Movement refresh precedes the value copy. Keep a prefix
				// from an earlier group in the same batch.
				if (k == 2) {
					world[k][3] = -8.25f;
					rts::ShadowCasterLane::Copy(rows[k], world[k]);
				}
				rts::WriteActivatedShadow(batch, 1 + offset, tasks[k], rows[k]);
			});
	};
	Check(!activate(1, visible, 3, 5) && !activate(10, visible, 3, 5) &&
		!activate(9, visible, 2, 5) && !activate(9, visible, 4, 5) &&
		!activate(9, visible, 3, 6) && !activate(9, visible | 32u, 3, 5),
		"epoch gaps, size and mask errors cannot advance a prefix");
	rejected = 4;
	Check(!activate(9, visible, 3, 5) && visited == 31, "trailing inactive binding can veto activation");
	rejected = 5;
	auto &tail = tasks[3];
	const Task original = tail;
	++tail.m_geometryRevision;
	Check(!activate(9, visible, 3, 5), "late revision change");
	tail = original;
	tail.m_streamVisit = tasks[0].m_streamVisit;
	Check(!activate(9, visible, 3, 5), "another task's slot is not an owner");
	tail = original;
	tail.m_volume = &geometry[2];
	Check(!activate(9, visible, 3, 5), "another owner's geometry cannot borrow the same visit");
	tail.m_volume = nullptr;
	Check(!activate(9, visible, 3, 5), "missing geometry");
	tail = original;
	tail.m_vertexSlot = &tail;
	Check(!activate(9, visible, 3, 5), "static owner is ineligible");
	tail = original;
	Check(!advances && !written && tasks[0].m_geometryRevision == ~0u &&
		rows[0].epoch == 8 && !batch.draws[3].task,
		"all failures return to the original path before mutation");
	Check(activate(9, visible, 3, 5) && advances == 3 && written == 3 &&
		order[0] == 2 && order[1] == 21 && order[2] == 30 &&
		tasks[0].m_geometryRevision == 1 && !tasks[1].m_geometryRevision && !tasks[4].m_geometryRevision,
		"nonzero revision wrap, forward mutations and reverse destinations");
	Check(!batch.draws[0].task && !rows[1].epoch && !rows[4].epoch, "prefix and inactive rows stay untouched");
	for (unsigned i = 1; i <= 3; ++i) {
		const unsigned k = i == 3 ? 0 : 4 - i;
		const auto &task = tasks[k];
		Check(batch.draws[i].task == &task && batch.volumes[i].geometry == task.m_volume &&
			batch.volumes[i].vertexCount == 4 && batch.volumes[i].indexCount == 6 &&
			batch.revisions[i] == task.m_geometryRevision && batch.visits[i] == task.m_streamVisit &&
			rows[k].Matches(10, task.m_geometryRevision, 0, world[k]), "direct grouped upload and current row");
		rows[k].world[11] = 0;
		Check(!std::memcmp(batch.packed[i].transform, world[k], sizeof(world[k])),
			"direct draw owns its exact transform independently of the caster");
	}
	geometry[3].snapshot.RevokeStream();
	Check(!PackSnapshot::ReadTaskVisit(batch.visits[1], batch.draws[1].task, batch.revisions[1], batch.renderEpoch),
		"later revocation remains visible at direct draw admission");
	Check(!activate(10, visible, 3, 5) && advances == 3 && written == 3 &&
		PackSnapshot::ReadTaskVisit(tasks[0].m_streamVisit, &tasks[0], 1, 9),
		"revoked last draw preserves previous ownership of the valid prefix");
}

void CheckLiveCasterChain()
{
	struct Row { float X, Y, Z, W; };
	struct Light
	{
		float x, y, z;
		Light(float a, float b, float c) : x(a), y(b), z(c) {}
		bool operator!=(const Light &b) const { return x != b.x || y != b.y || z != b.z; }
		static float Dot_Product(Light a, Light b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
	};
	struct Root;
	struct Leaf
	{
		Root *owner;
		bool plain = true, shown = true;
		Row world[3] = {{1,0,0,0}, {0,1,0,0}, {0,0,1,0}};
		unsigned boundsReads = 0;
		void Get_Bounding_Box() { ++boundsReads; }
		bool Is_Plain_Mesh_Of(Root *root) const { return plain && owner == root; }
		bool Is_Not_Hidden_At_All() const { return shown; }
	};
	struct Root
	{
		Leaf *models[6];
		bool nested = false, dirty = false;
		int levels = 1;
		Root *Get_Container() { return nested ? this : nullptr; }
		bool Are_Sub_Object_Transforms_Dirty() const { return dirty; }
		int Get_Lod_Count() const { return levels; }
		Leaf *Peek_Shadow_Model(int model) const { return models[model]; }
	} root{};
	struct Geometry
	{
		PackSnapshot snapshot;
		bool staticUploadPending = false;
		unsigned flags = 0;
		unsigned GetFlags() const { return flags; }
	} shapes[6];
	struct Slot { int *m_VB; };
	struct Task
	{
		Geometry *m_volume;
		Slot *m_vertexSlot;
		void *m_indexSlot;
		unsigned m_geometryRevision, m_streamVisit;
		Light light{4,5,6};
	} tasks[6] = {};
	struct Bindings { Leaf *leaves[6]; int gathered = 0; } bindings;
	Leaf objects[6]{};
	const Row built[4] = {{1,0,0,0}, {0,1,0,0}, {0,0,1,0}, {0,0,0,1}};
	const Light light{4,5,6};
	int head = -1;
	Slot slot{&head};
	Volume volume;
	for (int k = 0; k < 6; ++k)
	{
		objects[k].owner = &root;
		root.models[k] = &objects[k];
		if (k == 2 || k == 3) continue;
		auto &task = tasks[k];
		task.m_volume = &shapes[k];
		task.m_geometryRevision = k ? 7u : ~0u;
		if (k == 1 || k == 4)
		{
			task.m_vertexSlot = &slot;
			task.m_indexSlot = &head;
			continue;
		}
		shapes[k].flags = 1;
		auto &snapshot = shapes[k].snapshot;
		Check(snapshot.Get(volume, 4, 6), "chain fixture owns a sealed dynamic shape");
		task.m_streamVisit = snapshot.PublishStream(volume, 4, 6, &task, task.m_geometryRevision, 8);
		Check(task.m_streamVisit, "chain fixture owns a stable slot");
	}
	objects[2].shown = false;
	root.models[3] = nullptr;
	objects[0].world[1].W = -0.f;
	objects[5].world[0].W = 23.f;
	objects[5].world[2].W = 0.09f;
	int indices[6] = {0,1,2,3,4,5}, order[6]{}, next[6]{};
	Row packed[6][3]{};
	unsigned mutations = 0, writes = 0, room = 2;
	auto attempt = [&](unsigned epoch = 9, int count = 6) {
		head = -1;
		mutations = writes = 0;
		return PackSnapshot::ActivateChain<6, Leaf>(&root, count, tasks, epoch, 1, bindings,
			[&](int k) { return indices[k]; }, [](int, Leaf *) {},
			[&](int k, Leaf *leaf) {
				return rts::UnchangedShadowProjection(leaf->world, built, light, tasks[k].light, 0.1f, 0.99999f, true);
			},
			[&](unsigned size) { return size <= room; },
			[&](int k) {
				order[mutations++] = k;
				++tasks[k].m_geometryRevision;
				next[k] = head;
				head = k;
			},
			[&](int k, const Block *block) {
				order[mutations++] = k;
				auto &task = tasks[k];
				Check(block && PackSnapshot::PreviousStream(task.m_streamVisit, &shapes[k].snapshot,
					&task, task.m_geometryRevision, epoch) == block, "current owner required before advance");
				rts::render::AdvanceShadowStreamPageGeneration(&task.m_geometryRevision);
			},
			[&](int k, Leaf *leaf, const Block *block, unsigned offset) {
				const auto &task = tasks[k];
				Check(offset < room && PackSnapshot::ReadTaskVisit(task.m_streamVisit, &task,
					task.m_geometryRevision, epoch) == block, "current upload proof at reverse destination");
				std::memcpy(packed[offset], leaf->world, sizeof(leaf->world));
				++writes;
			});
	};
	Check(!attempt(1) && !attempt(10) && !attempt(9, 7), "unknown epoch, skipped render and over-capacity decline");
	root.dirty = true;
	Check(!attempt() && !bindings.gathered, "dirty hierarchy cannot seed the gather");
	root.dirty = false;
	root.nested = true;
	Check(!attempt(), "no speculation for nested roots");
	root.nested = false;
	root.levels = 0;
	Check(!attempt(), "missing base LOD");
	root.levels = 1;
	indices[5] = -1;
	Check(!attempt() && !bindings.gathered, "partial index map cannot reach the fallback");
	indices[5] = 5;
	objects[5].plain = false;
	Check(!attempt() && bindings.gathered == 6 && bindings.leaves[5] == &objects[5],
		"ordinary callback-aware walk receives a complete gather");
	objects[5].plain = true;
	objects[5].owner = nullptr;
	Check(!attempt(), "late direct binding loss");
	objects[5].owner = &root;
	objects[2].shown = true;
	Check(!attempt(), "newly shown unallocated sibling requires a full update");
	objects[2].shown = false;
	shapes[4].staticUploadPending = true;
	Check(!attempt(), "pending static upload requires retry");
	shapes[4].staticUploadPending = false;
	shapes[4].flags = 1;
	Check(!attempt(), "dynamic transition cannot use static history");
	shapes[4].flags = 0;
	tasks[4].m_indexSlot = nullptr;
	Check(!attempt(), "incomplete static slot declines");
	tasks[4].m_indexSlot = &head;
	slot.m_VB = nullptr;
	Check(!attempt(), "released vertex buffer cannot receive a static task");
	slot.m_VB = &head;
	objects[4].world[1].Y = -1;
	Check(!attempt(), "signed axes include static slots");
	objects[4].world[1].Y = 1;
	auto &tail = tasks[5];
	const Task original = tail;
	++tail.light.z;
	Check(!attempt(), "a changed light defeats unchanged world bytes");
	tail = original;
	++tail.m_geometryRevision;
	Check(!attempt(), "changed tail revision");
	tail = original;
	tail.m_streamVisit = tasks[0].m_streamVisit;
	Check(!attempt(), "slot belonging to a different task");
	tail = original;
	tail.m_volume = &shapes[0];
	Check(!attempt(), "replacement owner");
	tail = original;
	room = 1;
	Check(!attempt() && !mutations && !writes && tasks[0].m_geometryRevision == ~0u &&
		tasks[1].m_geometryRevision == 7 && head == -1 && !objects[1].boundsReads && !objects[4].boundsReads,
		"all failures including final reservation occur before mutation");
	room = 2;
	Check(attempt() && !bindings.gathered && mutations == 4 && writes == 2 &&
		order[0] == 0 && order[1] == 1 && order[2] == 4 && order[3] == 5 &&
		!objects[0].boundsReads && objects[1].boundsReads == 1 && objects[4].boundsReads == 1 &&
		!objects[5].boundsReads &&
		head == 4 && next[4] == 1 && next[1] == -1 && tasks[0].m_geometryRevision == 1 &&
		!std::memcmp(packed[0], objects[5].world, sizeof(packed[0])) &&
		!std::memcmp(packed[1], objects[0].world, sizeof(packed[1])),
		"interleaved forward updates, static prepend order and exact reverse dynamic worlds");
	objects[5].world[2].W = 0.12f;
	Check(!attempt(10) && !mutations, "small steps compare against original build height, never last accepted pose");
	Leaf replacement{&root};
	replacement.world[0].W = -7.f;
	root.models[5] = &replacement;
	Check(attempt(10) && !std::memcmp(packed[0], replacement.world, sizeof(packed[0])),
		"live replacement supplies current draw bytes");
	shapes[5].snapshot.RevokeStream();
	Check(!PackSnapshot::ReadTaskVisit(tail.m_streamVisit, &tail, tail.m_geometryRevision, 10) &&
		!attempt(11) && !mutations && PackSnapshot::ReadTaskVisit(tasks[0].m_streamVisit, &tasks[0], 2, 10),
		"intervening invalidation revokes admission and preserves the next walk's prefix");

	// The fused route keeps an already queued prefix on a miss. Reuse the
	// live fixture with static slots hidden and a replacement at the tail.
	objects[1].shown = objects[4].shown = false;
	unsigned prediction = 2, planRoom = 6;
	auto seed = [&]() {
		for (const int k : {0, 5})
		{
			auto &task = tasks[k];
			task.m_geometryRevision = k ? 7u : ~0u;
			task.m_streamVisit = shapes[k].snapshot.PublishStream(volume, 4, 6, &task, task.m_geometryRevision, 10);
			Check(task.m_streamVisit, "fused fixture owns its stable visit");
		}
	};
	auto fuse = [&]() {
		mutations = writes = 0;
		return PackSnapshot::FuseCaster<6, Leaf>(&root, 6, tasks, 11, prediction,
			[&](int k) { return indices[k]; },
			[&](int k, Leaf *leaf) {
				return rts::UnchangedShadowProjection(leaf->world, built, light, tasks[k].light, 0.1f, 0.99999f, true);
			},
			[&](unsigned expected, unsigned maximum) { return expected <= room && maximum <= planRoom; },
			[&](int k, const Block *) {
				order[mutations++] = k;
				rts::render::AdvanceShadowStreamPageGeneration(&tasks[k].m_geometryRevision);
			},
			[&](int k, Leaf *leaf, const Block *block, int offset) {
				const auto &task = tasks[k];
				Check(PackSnapshot::ReadTaskVisit(task.m_streamVisit, &task, task.m_geometryRevision, 11) == block,
					"fused plan always gets the live owner");
				if (offset < 0) return;
				Check(static_cast<unsigned>(offset) < room, "fused write stays inside reserved suffix");
				std::memcpy(packed[offset], leaf->world, sizeof(leaf->world));
				++writes;
			});
	};
	seed();
	planRoom = 5;
	Check(!fuse().next && !mutations, "reserve the maximum possible forward plan before mutation");
	planRoom = 6;
	room = 1;
	Check(!fuse().next && !mutations, "do not cross a batch tail");
	room = 2;
	root.dirty = true;
	Check(!fuse().next && !mutations, "dirty hierarchy requires ordinary evaluation");
	root.dirty = false;
	replacement.world[2].W = 0.12f;
	auto prefix = fuse();
	Check(!prefix.packed && prefix.next == 5 && prefix.draws == 1 && mutations == 1 && order[0] == 0 &&
		tasks[0].m_geometryRevision == 1 && tail.m_geometryRevision == 7 && prediction == 2,
		"pose rejection leaves exactly one queued owner and retries the unconsumed suffix");
	seed();
	replacement.world[2].W = 0;
	shapes[5].snapshot.RevokeStream();
	prefix = fuse();
	Check(!prefix.packed && prefix.next == 5 && mutations == 1 && tail.m_geometryRevision == 7,
		"revoked tail cannot publish speculative destinations");
	seed();
	objects[1].shown = true;
	prefix = fuse();
	Check(!prefix.packed && prefix.next == 1 && mutations == 1, "newly visible static slot ends the prefix");
	objects[1].shown = false;
	seed();
	prediction = 1;
	prefix = fuse();
	Check(!prefix.packed && prefix.next == 6 && mutations == 2 && writes == 1 && prediction == 2,
		"underprediction retains both plan entries and cannot write before batch start");
	seed();
	replacement.shown = false;
	prefix = fuse();
	Check(!prefix.packed && prefix.next == 6 && mutations == 1 && writes == 1 && prediction == 1,
		"overprediction cannot expose an empty batch lane");
	seed();
	replacement.shown = true;
	prediction = 2;
	prefix = fuse();
	Check(prefix.packed && prefix.next == 6 && prefix.draws == 2 && mutations == 2 && writes == 2 &&
		order[0] == 0 && order[1] == 5 && !std::memcmp(packed[0], replacement.world, sizeof(packed[0])) &&
		!std::memcmp(packed[1], objects[0].world, sizeof(packed[1])),
		"complete prefix packs exact current worlds in reverse task order");
	shapes[0].snapshot.RevokeStream();
	Check(!PackSnapshot::ReadTaskVisit(tasks[0].m_streamVisit, &tasks[0], 1, 11),
		"fused admission still loses ownership on revocation");
}

void CheckCasterSealProbe()
{
	using Probe = rts::ShadowCasterSealProbe<4>;
	struct Shape
	{
		unsigned identity;
		unsigned StreamIdentity() const { return identity; }
		unsigned VertexCount() const { return 4; }
		unsigned IndexCount() const { return 6; }
	};
	struct Packet { const Shape *geometry; float transform[12]; };
	enum Case { Clean, Advancing, Camera, Admission, Reordered, Interleaved, WrongWorld, Repacked, NoPriorReturn,
		NoPriorToken, NoToken, DifferentToken, Uncertified, SilentPoseEdit, RevisionGap, MovedVisit,
		DenseVisit, ZeroIdentity, WrongCount, ChangedMask, ChangedFloor, Gap, Retired, Last };
	for (int test = Clean; test < Last; ++test)
	{
		Probe probe;
		Probe::Leaf leaves[] = {{5, 3, 9, 101, 4, 6, {}}, {8, 1, ~0u, 102, 4, 6, {}}};
		Shape shapes[] = {{101}, {102}};
		Packet packets[] = {{&shapes[0], {}}, {&shapes[1], {}}};
		probe.Begin(10, 21, true);
		probe.Observe(test == NoPriorToken ? 0 : 7, false, 10, 4, leaves, 2, 1, 2, 5);
		for (int i = 0; i < 2; ++i) probe.Admit(10, leaves[i].visit, packets[i], false, false);
		if (test != NoPriorReturn)
			for (int i = 0; i < 2; ++i) probe.Admit(10, leaves[i].visit, packets[i], true, false);
		const unsigned now = test == Gap ? 12 : 11;
		probe.Begin(now, test == Advancing ? 22 : 21, test != Camera);
		Check(probe.row == &probe.rows[test != Gap && test != Advancing], "repeat cohort requires consecutive epochs");
		leaves[0].revision = test == RevisionGap ? 11 : 10;
		leaves[1].revision = 1;
		if (test == SilentPoseEdit) leaves[0].world[11] = -0.f;
		if (test == MovedVisit) leaves[1].visit = 6;
		if (test == DenseVisit) leaves[1].visit = 4;
		if (test == ZeroIdentity) leaves[1].identity = 0;
		if (test == WrongCount) leaves[1].indices = 3;
		if (test == ChangedMask) leaves[1].key = 0;
		probe.Observe(test == NoToken ? 0 : test == DifferentToken ? 8 : 7,
			test != Uncertified, test == ChangedMask ? 9 : 10, 4, leaves, 2, 1, test == ChangedFloor ? 3.f : 2.f, 17);
		for (int i = 0; i < 2; ++i) probe.Admit(now, leaves[i].visit, packets[i], false, !i);
		if (test == Repacked) shapes[1].identity = 103;
		if (test == WrongWorld) packets[1].transform[3] = -0.f;
		if (test == Retired) probe.Begin(12, 21, true);
		for (int i = 0; i < (test == Admission ? 1 : 2); ++i)
		{
			const int key = test == Reordered ? 1 - i : i;
			if (i && test == Interleaved) probe.Admit(now, 0, packets[0], true, false);
			probe.Admit(now, leaves[key].visit, packets[key], true, true);
		}
		const auto &s = *probe.row;
		if (test == Clean || test == Advancing)
			Check(s.exact == 1 && s.first == 1 && s.both == 1 && s.bothDraws == 2 &&
				s.multi == 1 && s.split == 1 && s.bothTicks == 17 && !s.mismatch,
				"an exact sparse caster covers both orders through a palette split");
		else Check(!s.both && !s.bothDraws && !s.bothTicks, "a missed proof cannot complete a caster");
		if (test == Camera) Check(s.camera == 1 && s.exact == 1 && !s.first, "camera rejection is independent");
		if (test == NoToken) Check(s.unavailable == 1 && !s.exact, "a zero generation is never a hit");
		if (test == Reordered || test == Interleaved || test == WrongWorld || test == Repacked)
			Check(s.mismatch == 1, "replay mismatch revokes the rest of the group");
	}
}

void CheckCasterSlice()
{
	using Slice = rts::ShadowCasterSlice;
	enum : unsigned { Epoch = 72 };
	constexpr unsigned long long Token = 0x100000002ull;
	constexpr unsigned Mask = (1u << 0) | (1u << 2) | (1u << 4);
	Slice slice;
	const auto reject = [&](unsigned mask, unsigned count, unsigned draws, unsigned epoch,
		unsigned long long token, unsigned ordinal, const char *reason) {
		Check(slice.Seed(Mask, 5, 3, Epoch, Token, 100), "seed before rejection");
		Check(!slice.Seed(mask, count, draws, epoch, token, ordinal) &&
			!slice.Current(Epoch, Token) && !slice.Previous(Epoch + 1, Token, Mask, 3), reason);
	};
	reject(Mask, 0, 3, Epoch, Token, 100, "zero caster size invalidates the slice");
	reject(Mask, 17, 3, Epoch, Token, 100, "caster size exceeds key capacity");
	reject(Mask | (1u << 5), 5, 4, Epoch, Token, 100, "mask cannot contain a leaf outside the caster");
	reject(Mask, 5, 2, Epoch, Token, 100, "draw count must match the visible mask");
	reject(0, 5, 0, Epoch, Token, 100, "an empty group cannot be reused");
	reject(Mask, 5, 3, 0, Token, 100, "zero render epoch is not published");
	reject(Mask, 5, 3, Epoch, 0, 100, "zero generation is not published");
	reject(Mask, 5, 3, Epoch, Token, 8190, "group cannot extend past the plan");
	reject(Mask, 5, 3, Epoch, Token, ~0u, "plan ordinal addition cannot wrap");
	Check(slice.Seed(1u << 15, 16, 1, ~0u, Token, 8191) && slice.size == 1 &&
		slice.keys[0] == 15 && slice.Current(~0u, Token) &&
		!slice.Previous(0, Token, 1u << 15, 1) && !slice.Previous(1, Token, 1u << 15, 1),
		"last legal key and plan ordinal work without accepting epoch wrap");
	Check(slice.Seed(Mask, 5, 3, Epoch, Token, 100) && slice.first == 100 &&
		slice.size == 3 && slice.keys[0] == 0 && slice.keys[1] == 2 && slice.keys[2] == 4 &&
		slice.Current(Epoch, Token) && slice.Previous(Epoch + 1, Token, Mask, 3),
		"visible keys are recorded in forward plan order");
	Check(!slice.Current(Epoch + 1, Token) && !slice.Current(Epoch, 0) &&
		!slice.Current(Epoch, Token ^ (1ull << 32)) &&
		!slice.Previous(Epoch, Token, Mask, 3) && !slice.Previous(Epoch + 2, Token, Mask, 3) &&
		!slice.Previous(Epoch + 1, Token, Mask ^ 1u, 3) &&
		!slice.Previous(Epoch + 1, Token, Mask, 2),
		"identity, complete membership and adjacent renders are required");

	struct Shape { PackSnapshot snapshot; } shapes[5];
	struct Task {
		Shape *m_volume = nullptr;
		void *m_vertexSlot = nullptr, *m_indexSlot = nullptr;
		unsigned m_streamVisit = 0, m_geometryRevision = 0;
	} tasks[5];
	struct Entry {
		Task *task;
		int *mesh;
		Shape *geometry;
		unsigned revision, visit;
	} entries[3];
	rts::ShadowPackRow rows[5] = {};
	float worlds[5][12] = {};
	int meshes[5] = {};
	Volume volume;
	for (unsigned i = 0; i < 3; ++i)
	{
		const unsigned k = slice.keys[i];
		auto &task = tasks[k];
		task.m_volume = &shapes[k];
		task.m_geometryRevision = 10 + k;
		worlds[k][3] = static_cast<float>(k + 1);
		const unsigned negativeZero = 0x80000000u;
		std::memcpy(&worlds[k][7], &negativeZero, sizeof(negativeZero));
		Check(shapes[k].snapshot.Get(volume, 4, 6), "slice fixture seals dynamic geometry");
		task.m_streamVisit = shapes[k].snapshot.PublishStream(volume, 4, 6, &task, task.m_geometryRevision, Epoch);
		Check(task.m_streamVisit > PackSnapshot::VisitCapacity, "slice fixture uses a stable stream slot");
		rows[k].Remember(Epoch, task.m_geometryRevision, 0, worlds[k], task.m_streamVisit, 4, 6, false);
		entries[i] = {&task, &meshes[k], &shapes[k], task.m_geometryRevision, task.m_streamVisit};
	}
	// The caller has validated the live hierarchy and token. A prepared
	// plan may deliberately omit the mesh pointer once that proof exists.
	entries[2].mesh = nullptr;
	rts::ShadowStreamRun run;
	const auto capture = [&](unsigned available, unsigned ordinal, unsigned epoch = Epoch) {
		return slice.Capture<PackSnapshot>(run, entries[2], available, ordinal, epoch, tasks, rows);
	};
	Check(!capture(0, 102) && !capture(3, 99) && !capture(3, 103) &&
		!capture(3, 102, Epoch + 1) && !run.count, "bounds and render epoch reject before appending");
	Check(capture(3, 102) == 3 && run.count == 3, "a null cached mesh is allowed by the live hierarchy proof");
	for (unsigned i = 0; i < 3; ++i)
	{
		const unsigned k = slice.keys[2 - i];
		Check(run.draws[i].geometry == shapes[k].snapshot.Peek(4, 6) &&
			!std::memcmp(run.draws[i].transform, worlds[k], sizeof(worlds[k])),
			"capture preserves reverse order and exact world bytes");
	}
	rows[4].world[3] = -11.f;
	Check(!std::memcmp(run.draws[0].transform, worlds[4], sizeof(worlds[4])),
		"accepted packets own their transform bytes");
	rows[4].world[3] = worlds[4][3];
	run.Clear();
	Check(capture(2, 102) == 2 && run.count == 2 &&
		slice.Capture<PackSnapshot>(run, entries[0], 1, 100, Epoch, tasks, rows) == 1 &&
		run.count == 3 && run.draws[2].geometry == shapes[0].snapshot.Peek(4, 6),
		"a split capture resumes at the exact remaining plan ordinal");
	run.Clear();
	Check(capture(2, 102) == 2, "capture the prefix before an intervening mutation");
	++tasks[0].m_geometryRevision;
	Check(!slice.Capture<PackSnapshot>(run, entries[0], 1, 100, Epoch, tasks, rows) && run.count == 2,
		"a resumed suffix rechecks the live task after a split");
	--tasks[0].m_geometryRevision;
	run.Clear();

	const auto blocked = [&](const char *reason) {
		Check(!capture(3, 102) && !run.count, reason);
	};
	Task copy = tasks[4];
	entries[2].task = &copy;
	blocked("a different task address cannot borrow this slice");
	entries[2].task = &tasks[4];
	tasks[4].m_volume = nullptr;
	blocked("missing live geometry cannot be captured");
	tasks[4].m_volume = &shapes[2];
	blocked("replacement geometry cannot borrow the old draw");
	entries[2].geometry = &shapes[2];
	blocked("matching replacement pointers still need their own sealed snapshot");
	tasks[4].m_volume = &shapes[4];
	entries[2].geometry = nullptr;
	blocked("missing prepared geometry cannot be captured");
	entries[2].geometry = &shapes[4];
	tasks[4].m_vertexSlot = &tasks[4];
	blocked("a vertex slot makes the leaf static");
	tasks[4].m_vertexSlot = nullptr;
	tasks[4].m_indexSlot = &tasks[4];
	blocked("an index slot makes the leaf static");
	tasks[4].m_indexSlot = nullptr;
	const unsigned visit = entries[2].visit, revision = entries[2].revision;
	entries[2].visit = PackSnapshot::VisitCapacity;
	blocked("ordinary dense slots are not stable stream slots");
	entries[2].visit = entries[1].visit;
	blocked("a sibling's stable slot cannot authorize this task");
	entries[2].visit = PackSnapshot::LastVisit + 1;
	tasks[4].m_streamVisit = entries[2].visit;
	rows[4].slot = static_cast<unsigned short>(entries[2].visit);
	blocked("a stable-looking slot outside the visit table is invalid");
	entries[2].visit = visit;
	tasks[4].m_streamVisit = visit;
	rows[4].slot = static_cast<unsigned short>(entries[1].visit);
	blocked("the row and live visit must agree");
	rows[4].slot = static_cast<unsigned short>(visit);
	entries[2].revision = 0;
	blocked("zero revision is not a publication");
	entries[2].revision = revision + 1;
	blocked("draw revision must match the live task");
	entries[2].revision = revision;
	++rows[4].revision;
	blocked("row revision must match the live task");
	--rows[4].revision;
	--rows[4].epoch;
	blocked("row must belong to this render");
	++rows[4].epoch;
	++rows[4].vertices;
	blocked("retained vertex counts must match the live block");
	--rows[4].vertices;
	++rows[4].indices;
	blocked("retained index counts must match the live block");
	--rows[4].indices;

	++entries[1].revision;
	Check(capture(3, 102) == 1 && run.count == 1 &&
		run.draws[0].geometry == shapes[4].snapshot.Peek(4, 6),
		"a stale middle draw leaves the proven reverse prefix only");
	Check(run.Append(PackSnapshot::ReadTaskVisit(tasks[2].m_streamVisit, &tasks[2],
		tasks[2].m_geometryRevision, Epoch), rows[2].world) &&
		slice.Capture<PackSnapshot>(run, entries[0], 1, 100, Epoch, tasks, rows) == 1 &&
		run.count == 3 && run.draws[1].geometry == shapes[2].snapshot.Peek(4, 6) &&
		run.draws[2].geometry == shapes[0].snapshot.Peek(4, 6),
		"ordinary fallback and resumed capture preserve the reverse plan");
	--entries[1].revision;
	run.Clear();
	for (unsigned i = 1; i < Block::MaxDraws; ++i)
		Check(run.Append(shapes[0].snapshot.Peek(4, 6), worlds[0]), "fill all but one run slot");
	Check(capture(3, 102) == 1 && run.count == Block::MaxDraws &&
		!slice.Capture<PackSnapshot>(run, entries[1], 2, 101, Epoch, tasks, rows),
		"a full run leaves its next draw for a later submission");
	run.Clear();
	shapes[4].snapshot.RevokeStream();
	blocked("same-render stream revocation defeats a matching row");
	slice.Invalidate();
	Check(!slice.Current(Epoch, Token) && !slice.Previous(Epoch + 1, Token, Mask, 3) &&
		!capture(3, 102), "explicit invalidation retires both capture and reuse");

	rts::ShadowPackStream pack;
	pack.manifest = new rts::ShadowCasterManifest;
	auto &map = *pack.manifest;
	map.Seal(Epoch, Token);
	Check(map.slice.Seed(Mask, 5, 3, Epoch, Token, 100), "publish group before history edit");
	pack.Invalidate(1);
	Check(!map.slice.Current(Epoch, Token), "an inactive slot's history edit revokes the whole slice");
	map.Seal(Epoch, Token);
	Check(map.slice.Seed(Mask, 5, 3, Epoch, Token, 100), "publish group before hierarchy edit");
	map.Seal(Epoch, Token + 1);
	Check(!map.slice.Current(Epoch, Token), "changing the hierarchy generation revokes the slice");
}

void CheckCasterReplay()
{
	using Cursor = rts::ShadowCasterReplay<PackSnapshot>;
	enum : unsigned { Epoch = 72 };
	struct Owner;
	struct Task {
		Owner *m_parentShadow;
		PackSnapshot *m_volume;
		void *m_vertexSlot;
		unsigned m_meshIndex, m_lightIndex, m_geometryRevision, m_streamVisit;
		Task *m_nextTask = nullptr;
	};
	struct Entry {
		Task *task;
		int *mesh;
		PackSnapshot *geometry;
		unsigned revision, visit;
		unsigned short replayCandidate = 1;
	};
	struct Owner {
		rts::ShadowPackStream pack;
		PackSnapshot shapes[2];
		Task tasks[2];
		Entry entries[2];
		int models[2] = {4, 3}, leaves[2] = {};
		unsigned long long generation = 0x100000002ull;
		float world[2][12] = {};

		void Seed(unsigned first)
		{
			pack.Begin();
			pack.manifest = new rts::ShadowCasterManifest;
			float sun[3] = {3, 4, 5};
			pack.manifest->Begin(this, models, 2, pack.controls, sun);
			Volume volume;
			for (unsigned k = 0; k < 2; ++k)
			{
				auto &task = tasks[k];
				auto &shape = shapes[k];
				world[k][3] = volume.xyz[0] = static_cast<float>(first + k);
				const unsigned sign = 0x80000000u;
				std::memcpy(&world[k][7], &sign, sizeof(sign));
				Check(shape.Get(volume, 4, 6), "replay fixture sealed geometry");
				const unsigned slot = shape.PublishStream(volume, 4, 6, &task, 9, Epoch);
				Check(slot != 0, "replay fixture stable slot");
				task = {this, &shape, nullptr, k, 0, 9, slot};
				entries[k] = {&task, &leaves[k], &shape, 9, slot};
				auto &row = pack.rows[k];
				row.Remember(Epoch, 9, pack.controls, world[k], slot, 4, 6, false);
				pack.manifest->Record(k, models[k], &leaves[k], &shape, nullptr, 9, true, &world[k], row);
			}
			pack.manifest->Seal(Epoch, generation);
		}
	};

	unsigned probes = 0;
	const auto resolve = [&](const Owner &owner) {
		++probes;
		return owner.pack.Replayable(Epoch, &owner, owner.models, 2, [&] { return owner.generation; }) ?
			&owner.pack : nullptr;
	};
	const auto model = [](const Owner &owner, unsigned k, const Task *task) {
		return &owner.tasks[k] == task ? owner.models[k] : -1;
	};
	Owner a;
	a.Seed(12);
	const auto token = [&] { return a.generation; };
	Check(!a.pack.Replayable(Epoch + 1, &a, a.models, 2, token) &&
		!a.pack.Replayable(Epoch, &a, a.leaves, 2, token) &&
		!a.pack.Replayable(Epoch, a.leaves, a.models, 2, token) &&
		!a.pack.Replayable(Epoch, &a, a.models, 1, token) &&
		!a.pack.Replayable(Epoch, &a, a.models, 2, [] { return 0ull; }),
		"only this render's complete caster with a current hierarchy can replay");
	Cursor cursor;
	rts::ShadowStreamRun run;
	auto &entry = a.entries[0];
	const auto tryRow = [&] { return cursor.Capture(run, Epoch, entry, resolve, model); };
	Check(tryRow() == Cursor::Appended && !std::memcmp(run.draws[0].transform, a.world[0], sizeof(a.world[0])),
		"replay preserves all world bytes including signed zero");
	run.Clear();
	std::vector<float> xyz(3 * Block::MaxVertices);
	const unsigned short tri[] = {0, 1, 2};
	auto *large = Block::Create(xyz.data(), Block::MaxVertices, tri, 3);
	Check(large && run.Append(large, a.world[1]), "fill the vertex page");
	large->Release();
	Cursor::CaptureReverse(run, Epoch, a.entries[1], 2, resolve, model);
	Check(run.count == 1, "a full vertex page cannot consume any of the reverse range");
	Check(tryRow() == Cursor::Full && run.count == 1, "vertex exhaustion leaves the retry draw untouched");
	run.Clear();
	a.generation ^= 1ull << 32;
	Entry unproven = a.entries[1];
	unproven.replayCandidate = 0;
	Check(cursor.Capture(run, Epoch, unproven, resolve, model) == Cursor::UseLive &&
		run.Append(a.shapes[1].Peek(4, 6), a.world[1]), "first ordinary draw after a flush");
	Check(tryRow() == Cursor::UseLive, "a sibling cannot reuse the prior interval after an ordinary draw");
	run.Clear();
	a.generation = a.pack.manifest->generation;
	++a.models[0];
	Check(tryRow() == Cursor::UseLive, "remapped shadow slot");
	--a.models[0];
	Task copy = *entry.task;
	entry.task = &copy;
	Check(tryRow() == Cursor::UseLive, "task address must be canonical");
	entry.task = a.tasks;
	entry.mesh = &a.leaves[1];
	Check(tryRow() == Cursor::UseLive, "replaced mesh");
	entry.mesh = a.leaves;
	entry.task->m_volume = &a.shapes[1];
	Check(tryRow() == Cursor::UseLive, "same-revision geometry replacement");
	entry.task->m_volume = entry.geometry;
	entry.task->m_vertexSlot = &a;
	Check(tryRow() == Cursor::UseLive, "static slot");
	entry.task->m_vertexSlot = nullptr;
	++entry.visit;
	Check(tryRow() == Cursor::UseLive, "changed stream slot");
	--entry.visit;
	a.pack.manifest->visible &= ~1u;
	Check(tryRow() == Cursor::UseLive, "inactive row");
	a.pack.manifest->visible |= 1u;
	++entry.task->m_geometryRevision;
	Check(tryRow() == Cursor::UseLive, "changed task revision");
	--entry.task->m_geometryRevision;
	a.pack.rows[0].epoch = 0;
	Check(tryRow() == Cursor::UseLive && !run.count, "a stale row cannot publish a draw");

	{
		Owner pair;
		pair.Seed(4);
		auto reverse = [&](unsigned available) {
			run.Clear();
			Cursor::CaptureReverse(run, Epoch, pair.entries[1], available, resolve, model);
			return run.count;
		};
		probes = 0;
		Check(reverse(2) == 2 && probes == 1 &&
			!std::memcmp(run.draws[0].transform, pair.world[1], sizeof(pair.world[1])) &&
			!std::memcmp(run.draws[1].transform, pair.world[0], sizeof(pair.world[0])) &&
			run.draws[0].geometry == pair.shapes[1].Peek(4, 6) &&
			run.draws[1].geometry == pair.shapes[0].Peek(4, 6), "one live probe, exact reverse descriptors");
		Check(reverse(1) == 1 && !reverse(0), "the plan boundary limits a range");
		pair.generation ^= 1ull << 32;
		Check(!reverse(2), "generation changes include high bits");
		pair.generation = pair.pack.manifest->generation;
		pair.entries[0].mesh = &pair.leaves[1];
		Check(reverse(2) == 1, "a detached sibling ends the range before the stale binding");
		pair.entries[0].mesh = pair.leaves;
		pair.tasks[0].m_parentShadow = &a;
		Check(reverse(2) == 1, "a new owner requires a new probe");
		pair.tasks[0].m_parentShadow = &pair;
		++pair.tasks[0].m_geometryRevision;
		Check(reverse(2) == 1, "the live revision is mandatory for every sibling");
		--pair.tasks[0].m_geometryRevision;
		pair.shapes[0].RevokeVisit();
		Check(reverse(2) == 1, "a revoked shape leaves the next draw for live replay");
		run.Clear();
	}

	// Split one owner between two palettes. The first admission edits its
	// remaining world. A declined second admission edits it once more.
	for (const bool reject : {false, true})
	{
		Owner owners[17];
		for (unsigned i = 0; i < 17; ++i) owners[i].Seed(2 * i);
		owners[1].pack.Invalidate(1); // Mixed update retires the whole first-pass group.
		owners[2].shapes[0].RevokeVisit();
		struct Batch {
			Owner *last;
			bool reject;
			bool immutable = true;
			unsigned calls = 0;
			std::vector<int> order;
			bool IsCurrent() const { return true; }
			bool SubmitRun(const Draw *draws, unsigned count)
			{
				++calls;
				last->generation += 2;
				last->world[0][3] = calls == 1 ? 101.f : 103.f;
				if (calls == 2 && reject) return false;
				for (unsigned i = 0; i < count; ++i)
					order.push_back(static_cast<int>(draws[i].transform[3]));
				return true;
			}
			void DrawPrepared(const Entry &item, bool second)
			{
				Check(second && !immutable && item.task == last->tasks, "retry only the declined suffix");
				order.push_back(static_cast<int>(last->world[0][3]));
			}
		} batch{owners, reject};
		probes = 0;
		unsigned hits = 0, revoked = 0;
		rts::ShadowStreamReplay<Entry> replay(true);
		const auto capture = [&](const Entry &item, rts::ShadowStreamRun &pending) {
			if (pending.count == Block::MaxDraws) return false;
			auto result = cursor.Capture(pending, Epoch, item, resolve, model);
			if (result == Cursor::Appended) { ++hits; return true; }
			if (result == Cursor::Full) return false;
			if (result == Cursor::Revoked) ++revoked;
			const auto &task = *item.task;
			return pending.Append(task.m_volume->Peek(4, 6), task.m_parentShadow->world[task.m_meshIndex]);
		};
		for (int i = 32; i >= 0; --i)
			Check(replay.Visit(owners[i / 2].entries[i % 2], batch, capture), "reverse caster walk");
		Check(replay.Flush(batch) && batch.calls == 2 && probes == 18 && hits == 29 && revoked == 1,
			"retry rechecks the split owner, the mixed caster and the independently revoked visit stay live");
		Check(batch.order.size() == 33 && batch.order.back() == (reject ? 103 : 101),
			"admission changes and live fallback must reach the last draw");
		for (int i = 0; i < 32; ++i) Check(batch.order[i] == 32 - i, "exact reverse order");
	}
	// Run the same split through a real prepared plan. Exercise both
	// admission failures, an intervening edit and a retired epoch.
	for (unsigned mode = 0; mode < 4; ++mode)
	{
		Owner owners[17];
		for (unsigned i = 0; i < 17; ++i) owners[i].Seed(2 * i);
		owners[1].pack.Invalidate(1);
		owners[2].shapes[0].RevokeVisit();
		struct Batch {
			Owner &last;
			unsigned mode, epoch = Epoch, calls = 0;
			bool immutable = true;
			std::vector<int> order;
			bool IsCurrent() const { return epoch == Epoch; }
			bool SubmitRun(const Draw *draws, unsigned count)
			{
				++calls;
				Check(count == (calls == 1 ? 32u : 1u), "unchanged palette boundaries");
				last.generation += 2;
				last.world[0][3] = calls == 1 ? 101.f : 103.f;
				if (mode == 3) ++epoch;
				if (mode == calls) return false;
				for (unsigned i = 0; i < count; ++i) order.push_back(static_cast<int>(draws[i].transform[3]));
				return true;
			}
			void DrawPrepared(const Entry &item, bool second)
			{
				Check(second && !immutable && IsCurrent(), "only live declined entries may fall back");
				auto *task = item.task;
				order.push_back(static_cast<int>(task->m_parentShadow->world[task->m_meshIndex][3]));
			}
		} batch{owners[0], mode};
		rts::ShadowCasterPlan<Entry, 33> plan;
		plan.Begin(true);
		for (unsigned i = 0; i < 33; ++i) plan.AppendAndNeedsLink(owners[i / 2].entries[i % 2]);
		rts::ShadowPassWalk walk(batch.epoch);
		rts::ShadowStreamReplay<Entry> replay(true);
		const auto capture = [&](rts::ShadowStreamRun &pending, const Entry &last, unsigned left) {
			Cursor::CaptureReverse(pending, Epoch, last, left, resolve, model);
		};
		const auto ordinary = [](const Entry &draw, rts::ShadowStreamRun &pending) {
			const auto &task = *draw.task;
			return pending.Append(task.m_volume->Peek(4, 6), task.m_parentShadow->world[task.m_meshIndex]);
		};
		unsigned hits = 0;
		const auto submit = [&](const Entry &last, unsigned left) {
			const unsigned used = replay.CaptureReverse(last, left, batch, capture);
			hits += used;
			if (used) return used;
			return replay.Visit(last, batch, ordinary) ? 1u : 0u;
		};
		const auto result = walk.VisitRanges(plan, submit);
		Check(hits == 29 && batch.calls == 1, "mixed and revoked ranges stay live until the exact split");
		if (mode == 3)
		{
			Check(result == rts::ShadowPassWalk::Retired && batch.order.size() == 32,
				"retirement inside admission abandons the untouched suffix");
			continue;
		}
		Check(result == rts::ShadowPassWalk::Visited && replay.Flush(batch) &&
			batch.calls == (mode == 1 ? 1u : 2u) && batch.order.size() == 33 &&
			batch.order.back() == (mode == 2 ? 103 : 101), "split and declined ranges retry exactly once with current poses");
		for (int i = 0; i < 32; ++i) Check(batch.order[i] == 32 - i, "reverse range order including fallbacks");
		plan.AppendAndNeedsLink(owners[16].entries[1]);
		Check(walk.VisitRanges(plan, submit) == rts::ShadowPassWalk::UseTaskList && batch.order.size() == 33,
			"an incomplete plan cannot submit a prefix");
	}
}

void CheckLiveShadowReverse()
{
	enum : unsigned { Epoch = 74 };
	struct Owner;
	struct Mesh {
		Owner *parent = nullptr;
		float world[12] = {};
		unsigned reads = 0;
		bool Is_Plain_Mesh_Of(const Owner *root) const { return parent == root; }
		const auto &Get_Transform_No_Validity_Check() { ++reads; return world; }
	};
	struct Shape : Volume {
		PackSnapshot snapshot;
		std::vector<float> large;
		int GetNumVertex() const { return activeVertices; }
		const float *GetVertex(int i) const { return large.empty() ? Volume::GetVertex(i) : large.data() + 3 * i; }
	};
	struct Task {
		Owner *m_parentShadow;
		Shape *m_volume;
		void *m_vertexSlot, *m_indexSlot;
		unsigned m_meshIndex, m_lightIndex, m_geometryRevision, m_streamVisit;
		Task *m_nextTask = nullptr;
	};
	struct Entry { Task *task; Mesh *mesh; Shape *geometry; unsigned revision, visit; };
	struct Owner {
		bool nested = false, dirty = false;
		int lods = 1, count = 3, models[3] = {2, 1, 0};
		unsigned probes = 0;
		Mesh meshes[3];
		Shape shapes[3];
		Task tasks[3] = {};
		Entry entries[2];
		bool Get_Container() const { return nested; }
		bool Are_Sub_Object_Transforms_Dirty() const { return dirty; }
		int Get_Lod_Count() const { return lods; }
		int getMeshCount() { ++probes; return count; }
		int casterModel(unsigned k, bool compact) const { return compact ? models[k] : -1; }
		Mesh *Peek_Shadow_Model(int model) { return model >= 0 && model < 3 ? meshes + model : nullptr; }

		// Two dynamic leaves around a static one. The low slot uses a
		// dense visit and the high slot a stable visit, without a manifest.
		void Seed(bool split)
		{
			tasks[1].m_vertexSlot = this;
			for (unsigned k : {0u, 2u})
			{
				auto &task = tasks[k];
				auto &shape = shapes[k];
				auto *leaf = Peek_Shadow_Model(models[k]);
				leaf->parent = this;
				leaf->world[3] = static_cast<float>(10 + k);
				const unsigned sign = 0x80000000u;
				std::memcpy(&leaf->world[7], &sign, sizeof(sign));
				if (split && k == 2)
				{
					shape.activeVertices = Block::MaxVertices;
					shape.large.resize(3 * Block::MaxVertices);
				}
				const unsigned nv = shape.activeVertices;
				Check(shape.snapshot.Get(shape, nv, 6), "live reverse fixture sealed geometry");
				task = {this, &shape, nullptr, nullptr, k, 0, 7, 0};
				if (k) task.m_streamVisit = shape.snapshot.PublishStream(shape, nv, 6, &task, 7, Epoch);
				else Check(shape.snapshot.PublishVisit(1, shape, nv, 6, &task, 7, Epoch), "dense visit");
				entries[k / 2] = {&task, leaf, &shape, 7, k ? task.m_streamVisit : 1u};
				Check(entries[k / 2].visit != 0, "live reverse fixture visit");
			}
		}
	};

	const auto capture = [](rts::ShadowStreamRun &run, const Entry &last, unsigned left) {
		auto *root = last.task->m_parentShadow;
		rts::CaptureLiveShadowReverse<PackSnapshot>(run, Epoch, last, left, root, root, root->tasks,
			[](const Entry &, unsigned remaining) { Check(remaining > 0, "bounded reverse hint"); });
	};
	{
		Owner a, other;
		a.Seed(false);
		rts::ShadowStreamRun run;
		auto reverse = [&](unsigned left = 2) {
			run.Clear();
			capture(run, a.entries[1], left);
			return run.count;
		};
		Check(reverse() == 2 && a.probes == 1 &&
			!std::memcmp(run.draws[0].transform, a.meshes[0].world, sizeof(a.meshes[0].world)) &&
			!std::memcmp(run.draws[1].transform, a.meshes[2].world, sizeof(a.meshes[2].world)),
			"mixed reverse range shares a live root check and copies exact worlds in plan order");
		a.meshes[0].world[3] = 70.f;
		Check(reverse(1) == 1 && run.draws[0].transform[3] == 70.f && !reverse(0), "current pose and plan bounds");
		a.nested = true;
		Check(!reverse(), "nested owner must validate live transforms");
		a.nested = false;
		a.dirty = true;
		Check(!reverse(), "dirty owner must validate live transforms");
		a.dirty = false;
		a.lods = 0;
		Check(!reverse(), "no speculative fallback lookup for a missing LOD");
		a.lods = 1;
		a.count = 2;
		Check(!reverse(), "source bounds before model lookup");
		a.count = 3;
		auto &tail = a.tasks[0];
		const unsigned reads = a.meshes[2].reads;
		tail.m_parentShadow = &other;
		Check(reverse() == 1, "owner boundary");
		tail.m_parentShadow = &a;
		a.models[0] = 1;
		Check(reverse() == 1, "rebound mesh");
		a.models[0] = 2;
		a.meshes[2].parent = nullptr;
		Check(reverse() == 1, "detached sibling");
		a.meshes[2].parent = &a;
		tail.m_indexSlot = &a;
		Check(reverse() == 1, "static slot replacement");
		tail.m_indexSlot = nullptr;
		++tail.m_geometryRevision;
		Check(reverse() == 1, "revision changed independently of the visit");
		--tail.m_geometryRevision;
		tail.m_volume = &a.shapes[1];
		Check(reverse() == 1, "same-revision geometry replacement");
		a.entries[0].geometry = tail.m_volume;
		Check(reverse() == 1, "a task visit cannot certify another snapshot");
		a.entries[0].geometry = tail.m_volume = &a.shapes[0];
		a.shapes[0].snapshot.RevokeVisit();
		Check(reverse() == 1 && a.meshes[2].reads == reads, "no transform reads past an unproven sibling");
		a.tasks[2].m_streamVisit = 0;
		Check(!reverse(), "a stale stable slot must reacquire its visit");
	}

	// Force a split inside one caster. Admission can also replace a
	// sibling without retiring the whole pass.
	enum Scenario { Accept, RejectFirst, RejectSecond, Retire, RevokeCurrent, ReplaceNext, RevokeNext };
	for (const auto mode : {Accept, RejectFirst, RejectSecond, Retire, RevokeCurrent, ReplaceNext, RevokeNext})
	{
		Owner a;
		a.Seed(true);
		struct Batch {
			Owner &owner;
			Scenario mode;
			unsigned epoch = Epoch, calls = 0, detachedReads = 0;
			bool immutable = true;
			std::vector<int> order;
			bool IsCurrent() const { return epoch == Epoch; }
			bool SubmitRun(const Draw *draws, unsigned count)
			{
				Check(count == 1, "vertex limit preserves the palette split");
				owner.meshes[2].world[3] = ++calls == 1 ? 21.f : 23.f;
				if (mode == Retire) ++epoch;
				if (mode == RevokeCurrent && calls == 1)
				{
					owner.shapes[2].snapshot.Invalidate();
					Check(draws[0].geometry->VertexCount() == Block::MaxVertices, "in-flight pin survives revocation");
				}
				if (mode == ReplaceNext && calls == 1)
				{
					detachedReads = owner.meshes[2].reads;
					owner.meshes[2].parent = nullptr;
					owner.models[0] = 1;
					owner.meshes[1].parent = &owner;
					owner.meshes[1].world[3] = 31.f;
				}
				if (mode == RevokeNext && calls == 1) owner.shapes[0].snapshot.Invalidate();
				if ((mode == RejectFirst && calls == 1) || (mode == RejectSecond && calls == 2)) return false;
				order.push_back(static_cast<int>(draws[0].transform[3]));
				return true;
			}
			void DrawPrepared(const Entry &draw, bool second)
			{
				Check(second && IsCurrent() && (!immutable || mode == ReplaceNext || mode == RevokeNext),
					"only declined or invalidated draws need ordinary resolution");
				auto *leaf = owner.Peek_Shadow_Model(owner.casterModel(draw.task->m_meshIndex, true));
				Check(leaf && leaf->Is_Plain_Mesh_Of(&owner), "resolve the current fallback binding");
				order.push_back(static_cast<int>(leaf->Get_Transform_No_Validity_Check()[3]));
			}
		} batch{a, mode};
		rts::ShadowCasterPlan<Entry, 2> plan;
		plan.Begin(true);
		for (const auto &draw : a.entries) plan.AppendAndNeedsLink(draw);
		rts::ShadowPassWalk walk(batch.epoch);
		rts::ShadowLaneStats stats;
		rts::ShadowStreamReplay<Entry> replay(true, &stats);
		const auto ordinary = [](const Entry &item, rts::ShadowStreamRun &pending) {
			auto *owner = item.task->m_parentShadow;
			auto *leaf = owner->Peek_Shadow_Model(owner->casterModel(item.task->m_meshIndex, true));
			const auto *block = PackSnapshot::ReadTaskVisit(item.visit, item.task, item.revision, Epoch);
			return block && leaf && leaf == item.mesh && leaf->Is_Plain_Mesh_Of(owner) &&
				pending.Append(block, leaf->Get_Transform_No_Validity_Check());
		};
		unsigned hits = 0;
		const auto submit = [&](const Entry &last, unsigned left) {
			const unsigned used = replay.CaptureReverse(last, left, batch, capture);
			hits += used;
			if (used) return used;
			return replay.Visit(last, batch, ordinary) ? 1u : 0u;
		};
		const auto result = walk.VisitRanges(plan, submit);
		Check(hits == 1 && batch.calls == 1, "the split suffix stays pending until live admission");
		if (mode == Retire)
		{
			Check(result == rts::ShadowPassWalk::Retired && batch.order == std::vector<int>({12}),
				"retired walk leaves the suffix untouched");
			continue;
		}
		const bool fallback = mode == RejectFirst || mode == ReplaceNext || mode == RevokeNext;
		Check(result == rts::ShadowPassWalk::Visited && replay.Flush(batch) &&
			batch.calls == (fallback ? 1u : 2u) && stats.promoted == (mode == RevokeCurrent ? 1u : 0u) &&
			batch.order == std::vector<int>({12, mode == ReplaceNext ? 31 : mode == RejectSecond ? 23 : 21}),
			"exact live retry order and pose across admission");
		Check(mode != ReplaceNext || a.meshes[2].reads == batch.detachedReads, "never read a detached suffix");
		plan.AppendAndNeedsLink(a.entries[0]);
		Check(walk.VisitRanges(plan, submit) == rts::ShadowPassWalk::UseTaskList && hits == 1 &&
			batch.order.size() == 2, "no prefix capture from an incomplete plan");
	}
}

void CheckCasterPage()
{
	struct Geometry { PackSnapshot snapshot; };
	struct Task {
		Task *m_nextTask = nullptr;
		Geometry *m_volume = nullptr;
		void *m_vertexSlot = nullptr;
		unsigned m_streamVisit = 0, m_geometryRevision = 30;
	};
	struct Entry { Task *task; Geometry *geometry; unsigned revision, visit; };
	struct Upload { Geometry *geometry; unsigned vertexCount, indexCount; };
	struct Replay { Task *task; };
	using Plan = rts::ShadowCasterPlan<Entry, 41>;
	using Page = rts::ShadowCasterPage<Entry, 41>;
	unsigned short lane = 7;
	unsigned shape = 11;
	Check(!Page::Encode(41, 4, 6, lane, shape) && !Page::Encode(0, 65536, 6, lane, shape) &&
		!Page::Encode(0, 4, 7, lane, shape) && !Page::Encode(0, 0, 6, lane, shape) &&
		lane == 7 && shape == 11 && !Page::Tagged(PackSnapshot::LastVisit),
		"invalid range and ordinary visit leave page data untouched");
	Check(Page::Encode(0, 65535, 65535, lane, shape) && Page::Tagged(lane) &&
		Page::Vertices(shape) == 65535 && Page::Indices(shape) == 65535,
		"ordinal zero and maximum packed shape");

	struct Source
	{
		unsigned mode = 0, epoch = 9, calls = 0;
		Task tasks[5][8], prefix, overflow;
		Geometry owners[40];
		PackSnapshot replacement;
		Volume volume;
		Plan plan;
		Page page;
		unsigned short lanes[40];
		unsigned shapes[40];
		Draw packed[40] = {};

		bool IsCurrent() const { return epoch == 9; }
		static unsigned Slot(unsigned i) { return i ^ 7u; } // Eight draws per caster.
		Task &At(unsigned k) { return tasks[k / 8][k % 8]; }
		void Fill()
		{
			plan.Begin(true, true);
			Check(!page.Bind(plan, epoch), "an empty plan cannot be bound");
			plan.AppendAndNeedsLink({&prefix, nullptr, 0, 0});
			for (unsigned k = 0; k < 40; ++k)
			{
				auto &owner = owners[k].snapshot;
				auto &task = At(k);
				volume.xyz[0] = static_cast<float>(k);
				Check(owner.Get(volume, 4, 6), "sealed caster fixture");
				task.m_volume = &owners[k];
				task.m_streamVisit = owner.PublishStream(volume, 4, 6, &task, task.m_geometryRevision, 8);
			}
			for (unsigned g = 0; g < 5; ++g)
			{
				auto &group = tasks[g];
				auto publish = [&](unsigned slot, unsigned offset) {
					auto &task = group[slot];
					const unsigned destination = g * 8 + offset;
					Check(Page::Encode(plan.Size(), 4, 6, lanes[destination], shapes[destination]),
						"plan ordinal fits independently of reverse destination");
					packed[destination].transform[0] = static_cast<float>(g * 8 + slot + 1);
					plan.AppendReserved({&task, task.m_volume, task.m_geometryRevision, task.m_streamVisit},
						offset, [](Task *, bool) {});
					Check(!page.Read(lanes[destination], epoch), "incomplete group cannot escape");
				};
				Check(plan.CanAppend(8) && PackSnapshot::ActivateCaster<16>(group, 8, 255u, 8, epoch,
					[](unsigned) { return true; }, [&](unsigned k, const Block *) { ++group[k].m_geometryRevision; },
					publish) && page.Bind(plan, epoch), "commit a complete group");
				const auto *first = page.Read(lanes[g * 8], epoch);
				Check(first && first->task == &group[7], "the last task is first in upload order");
			}
			Check(plan.AppendAndNeedsLink({&overflow, nullptr, 0, 0}) && !plan.CanAppend(0) &&
				!page.Bind(plan, epoch) && At(39).m_nextTask == &At(38) && At(0).m_nextTask == &prefix,
				"later plan overflow restores links without overwriting prior page entries");
		}
		const Block *Snapshot(unsigned i)
		{
			const auto *entry = page.Read(lanes[i], epoch);
			Check(entry && entry->task == &At(Slot(i)), "resolve live plan in upload order");
			const auto *block = PackSnapshot::ReadTaskVisit(entry->visit, entry->task, entry->revision, epoch);
			return block && block->VertexCount() == Page::Vertices(shapes[i]) &&
				block->IndexCount() == Page::Indices(shapes[i]) ? block : nullptr;
		}
		bool SubmitRun(const Draw *draws, unsigned count)
		{
			Check(count == (calls ? 8u : 32u), "palette boundary unchanged");
			for (unsigned i = 0; i < count; ++i) {
				const auto k = Slot(calls * 32 + i);
				Check(draws[i].geometry->VertexData()[0] == k && draws[i].transform[0] == k + 1,
					"each transform stays paired with its original geometry");
			}
			if (++calls == 1 && mode == 2) {
				owners[Slot(0)].snapshot.Invalidate();
				Check(draws[0].geometry->VertexData()[0] == Slot(0), "active packet survives owner release");
				const auto *tail = page.Read(lanes[32], epoch);
				tail->geometry->snapshot.Invalidate();
				++tail->task->m_geometryRevision;
				Check(replacement.Get(volume, 4, 6) && replacement.PublishStream(volume, 4, 6,
					&overflow, tail->revision, epoch) == tail->visit, "recycle a revoked slot in a callback");
			}
			if (mode == 3) ++epoch;
			return mode != 4 && (mode != 1 || calls == 1);
		}
	};
	for (unsigned mode = 0; mode < 5; ++mode) {
		Source source;
		source.mode = mode;
		source.Fill();
		rts::ShadowLaneStats stats;
		const auto accepted = Run::SubmitPacked(source, 40, &stats, source.packed);
		Check(stats.promoted == (mode == 2 ? 1u : 0u), "only an active released block takes an extra pin");
		Check(accepted == (mode == 4 ? 0u : mode ? 32u : 40u) && source.calls == (mode >= 2 ? 1u : 2u),
			"only an untouched current suffix may fall back");
		for (unsigned i = accepted; i < 40; ++i) {
			Replay draw = {};
			Upload upload = {};
			auto &laneId = source.lanes[i];
			auto &revision = source.shapes[i];
			const bool ok = source.page.Restore(laneId, revision, draw, upload, source.epoch);
			if (mode == 3) {
				Check(!ok && !draw.task && Page::Tagged(laneId), "retired batch cannot revive its plan");
				continue;
			}
			const auto k = Source::Slot(i);
			Check(ok && draw.task == &source.At(k) && upload.geometry == &source.owners[k] &&
				upload.vertexCount == 4 && upload.indexCount == 6 && !Page::Tagged(laneId) &&
				revision == 31 && source.packed[i].transform[0] == k + 1,
				"materialize the captured identity, shape and revision on a decline");
			Check((draw.task->m_geometryRevision != revision) == (mode == 2 && i == 32),
				"changed owner forces ordinary resolution of precisely that task");
		}
	}
}

void CheckCasterLane(bool translation)
{
	struct Row { float X, Y, Z, W; };
	struct Sun
	{
		float x, y, z;
		Sun(float a, float b, float c) : x(a), y(b), z(c) {}
		bool operator!=(const Sun &b) const { return x != b.x || y != b.y || z != b.z; }
		static float Dot_Product(Sun a, Sun b) { return a.x*b.x + a.y*b.y + a.z*b.z; }
	};
	const Row built[4] = {{1,0,0,0}, {0,1,0,0}, {0,0,1,0}, {0,0,0,1}};
	const Sun light(4, 5, 6);
	Sun history = light;
	rts::ShadowPackStream pack;
	rts::ShadowCasterManifest map;
	int root, source, objects[3], volumes[3];
	Row world[3][3];
	pack.Begin();
	map.Begin(&root, &source, 3, pack.controls, light);
	for (int k = 0; k < 3; ++k)
	{
		std::memcpy(world[k], built, sizeof(world[k]));
		auto &row = pack.rows[k];
		row.Remember(9, 18, pack.controls, world[k], 9000 + k, 4, 6, false);
		map.Record(k, k, &objects[k], &volumes[k], nullptr, 18, k != 1, &world[k], row);
	}
	map.Seal(9, 16);
	std::vector<int> draws;
	unsigned int lastSlot = 9002;
	bool hidden = true;
	unsigned int projected = 0;
	auto attempt = [&] {
		projected = 0;
		rts::ShadowCasterLane lane;
		const bool ok = map.Visit([&](int k) {
			return map.SameBinding(k, k, &objects[k], &volumes[k], nullptr, 18) &&
				lane.Check(map, k, k != 1 || !hidden, world[k], pack.rows[k], 18,
					k == 2 ? lastSlot : 9000 + k, [&] {
						Check(k != 1, "a hidden pose never tests the build history");
						projected |= 1u << k;
						return rts::UnchangedShadowProjection(world[k], built, light, history, 0.1f, 0.99999f, true);
					}, translation) && (k == 1 || !(light != history));
		}, [&](int k, unsigned offset) {
			if (lane.moving & (1u << k)) lane.Copy(pack.rows[k], world[k]);
			draws.push_back(k * 10 + offset);
		});
		if (ok)
		{
			Check(lane.MatchedRows(map.visible, false) == 0 && lane.MatchedRows(map.visible, true) == 5,
				"declined grouped publication must recopy moved suffix transforms");
			if (lane.inactive & 2) lane.Copy(pack.rows[1], world[1]);
		}
		return ok;
	};
	world[0][0].W = 400;
	world[1][2].W = 7;
	world[2][0].X = -1;
	Check(!attempt() && draws.empty() && pack.rows[0].world[3] == 0 && pack.rows[1].world[11] == 0,
		"late rotation leaves the entire moving prefix and hidden rows untouched");
	world[2][0].X = 1;
	world[2][2].W = 0.08f;
	hidden = false;
	Check(!attempt() && draws.empty(), "newly visible leaf requires normal traversal");
	hidden = true;
	++lastSlot;
	Check(!attempt() && draws.empty(), "changed slot cannot accept an otherwise legal translation");
	--lastSlot;
	history.x = 9;
	Check(!attempt() && draws.empty(), "recheck independent live light history");
	history = light;
	Check(attempt() && draws == std::vector<int>({1,20}) && !pack.rows[1].epoch &&
		pack.rows[1].world[11] == 7 && pack.rows[0].world[3] == 400 && pack.rows[2].world[11] == 0.08f,
		"refresh actual worlds and keep inactive rows out of reversed draw positions");
	const bool enabled = translation && (pack.controls & _MM_MASK_MASK) == _MM_MASK_MASK;
	Check(projected == (enabled ? 4u : 5u), "only horizontal motion can bypass build projection");
	draws.clear();
	world[2][2].W = 0.16f;
	Check(!attempt() && draws.empty() && pack.rows[2].world[11] == 0.08f,
		"height changes accumulate against the build, never the preceding accepted world");
}

void CheckHorizontalCasterRows()
{
	using Lane = rts::ShadowCasterLane;
	using Pose = Lane::Pose;
	// Deliberately unaligned, including the final four floats.
	struct alignas(16) Source { unsigned pad; unsigned bits[12]; } source = {};
	source.bits[0] = source.bits[5] = source.bits[10] = 0x3f800000u;
	rts::ShadowPackStream pack;
	pack.controls = _MM_MASK_MASK;
	auto &row = pack.rows[0];
	row.Remember(4, 8, pack.controls, source.bits, 9020, 4, 6, false);
	Check(Lane::Compare(source.bits, row, true) == Pose::Exact, "bit-identical caster row");
	Check(pack.MatchProjection(0, 5, 8, source.bits, 9020) && pack.Matched(0),
		"exact pose keeps the copy shortcut");
	for (unsigned i = 0; i < 12; ++i)
		for (unsigned bit : {1u, 0x80000000u})
		{
			source.bits[i] ^= bit;
			const Pose expected = i == 3 || i == 7 ? Pose::Horizontal : Pose::Recheck;
			Check(Lane::Compare(source.bits, row, true) == expected, "one changed word, including negative zero");
			source.bits[i] ^= bit;
		}

	rts::ShadowCasterManifest map;
	int root, object, volume;
	const float sun[3] = {1, 2, 3};
	map.Begin(&root, &volume, 1, _MM_MASK_MASK, sun);
	map.Record(0, 0, &object, &volume, nullptr, 8, true, &source.bits, row);
	map.Seal(4, 1);
	source.bits[3] = 0x80000000u;
	source.bits[7] = 0x40400000u;
	Check(pack.MatchProjection(0, 5, 8, source.bits, 9020) && !pack.Matched(0),
		"translated stable row must clear any previous copy shortcut");
	Check(!pack.MatchProjection(0, 5, 8, source.bits) && !pack.MatchProjection(0, 5, 8, source.bits, 9021) &&
		!pack.MatchProjection(0, 6, 8, source.bits, 9020) && !pack.MatchProjection(0, 5, 9, source.bits, 9020),
		"changed motion needs a live slot, matching revision and adjacent epoch");
	pack.controls ^= 0x2000u;
	Check(!pack.MatchProjection(0, 5, 8, source.bits, 9020), "motion requires the same FP controls");
	pack.controls ^= 0x2000u;
	unsigned probes = 0;
	const auto project = [&] { ++probes; return false; };
	Lane lane;
	Check(!lane.Check(map, 0, true, source.bits, row, 9, 9020, project, true) &&
		!lane.Check(map, 0, true, source.bits, row, 8, 9021, project, true) && !lane.moving && !probes,
		"translation still requires the exact task revision and visit");
	Check(lane.Check(map, 0, true, source.bits, row, 8, 9020, project, true) &&
		!probes && lane.moving == 1 && !lane.MatchedRows(1, false),
		"an unpublished horizontal shift must recopy the live world on fallback");
	lane.Copy(row, source.bits);
	Check(!std::memcmp(row.world, source.bits, sizeof(source.bits)), "both new translation words are published");
	map.controls = row.controls = 0;
	source.bits[7] = 0;
	Lane unmasked;
	Check(!unmasked.Check(map, 0, true, source.bits, row, 8, 9020, project, true) &&
		probes == 1 && !unmasked.moving, "unmasked exceptions keep the normal projection path");
	row.controls = _MM_MASK_MASK;
	Check(pack.MatchProjection(0, 5, 8, source.bits, 9020), "the shifted row is current before invalidation");
	pack.Invalidate(0);
	Check(!pack.MatchProjection(0, 5, 8, source.bits, 9020), "history invalidation also retires translation");
}

void CheckRenewedVisits()
{
	PackSnapshot a, b;
	Volume volume;
	const auto *old = a.Get(volume, 4, 6);
	Check(old && a.PublishVisit(7, volume, 4, 6, &a, 40, 8), "publish preceding clean task");
	a.RevokeTaskVisit(9);
	Check(!a.RenewTaskVisit(8, &a, 40, 41, 9) && !a.RenewTaskVisit(7, &b, 40, 41, 9) &&
		!a.RenewTaskVisit(7, &a, 41, 42, 9) && !a.RenewTaskVisit(7, &a, 40, 42, 9) &&
		!a.RenewTaskVisit(7, &a, 40, 41, 10) && !a.RenewTaskVisit(7, &a, 40, 41, 8),
		"shifted slot, changed task and skipped revisions or renders must republish");
	Check(a.RenewTaskVisit(7, &a, 40, 41, 9) && !PackSnapshot::ReadTaskVisit(7, &a, 40, 8) &&
		PackSnapshot::ReadTaskVisit(7, &a, 41, 9) == old && old->ReferenceCount() == 1,
		"new proof replaces the old epoch, taking no ownership");
	a.RevokeTaskVisit(9);
	Check(!PackSnapshot::ReadTaskVisit(7, &a, 41, 9), "same-render callback revokes a renewed proof");
	Check(a.PublishVisit(7, volume, 4, 6, &a, ~0u, 12) && a.RenewTaskVisit(7, &a, ~0u, 1, 13),
		"task wrap skips zero exactly as the owner does");
	a.RevokeVisit();
	Check(!a.RenewTaskVisit(7, &a, 1, 2, 14), "active counts and flag writes revoke renewal");
	Check(a.PublishVisit(7, volume, 4, 6, &a, 2, 14) && b.Get(volume, 4, 6) &&
		b.PublishVisit(7, volume, 4, 6, &b, 2, 14) && !a.RenewTaskVisit(7, &a, 2, 3, 15),
		"a reused dense slot rejects the old owner");
	a.Invalidate();
	Check(b.RenewTaskVisit(7, &b, 2, 3, 15), "late retirement cannot revoke the new slot owner");
	b.Invalidate();
	Check(b.Get(volume, 4, 6) && !b.RenewTaskVisit(7, &b, 3, 4, 16),
		"same-sized replacement requires fresh admission");
}

void CheckVolumeStream()
{
	using Snapshot = PackSnapshot;
	Volume volume;
	Snapshot a, b;
	int task = 0, other = 0;
	Check(!a.PublishStream(volume, 4, 6, &task, 11, 8), "stream cannot allocate an absent block");
	const auto *block = a.Get(volume, 4, 6);
	Check(block && !a.PublishStream(volume, 3, 6, &task, 11, 8) &&
		!a.PublishStream(volume, 4, 6, nullptr, 11, 8), "sealed shape and task required");
	volume.activePolygons = 1;
	Check(!a.PublishStream(volume, 4, 6, &task, 11, 8), "active range must still match");
	volume.activePolygons = 2;
	const auto slot = a.PublishStream(volume, 4, 6, &task, 11, 8);
	const auto *address = Snapshot::VisitAddress(slot);
	Check(address && address != Snapshot::VisitAddress(1) && Snapshot::VisitAddress(Snapshot::LastVisit) &&
		!Snapshot::VisitAddress(0) && !Snapshot::VisitAddress(Snapshot::LastVisit + 1),
		"warm hints cover only bounded table entries");
	Check(slot > Snapshot::VisitCapacity && slot <= Snapshot::LastVisit &&
		Snapshot::ReadTaskVisit(slot, &task, 11, 8) == block && block->ReferenceCount() == 1,
		"stream is a revocable borrow separate from the ordinary visit range");
	Check(b.Get(volume, 4, 6) && b.PublishVisit(1, volume, 4, 6, &other, 12, 9),
		"other draws can move ahead of a stable leaf");
	Check(!Snapshot::PreviousStream(slot, &b, &task, 11, 9) &&
		!Snapshot::PreviousStream(slot, &a, &other, 11, 9) &&
		!Snapshot::PreviousStream(slot, &a, &task, 12, 9) &&
		!Snapshot::PreviousStream(slot, &a, &task, 11, 10) &&
		!Snapshot::PreviousStream(1, &b, &other, 12, 10) &&
		!Snapshot::AdvanceStream(slot, &a, &task, 13, 9),
		"owner, task, revision, adjacent render and stable range are mandatory");
	Check(Snapshot::PreviousStream(slot, &a, &task, 11, 9) &&
		Snapshot::AdvanceStream(slot, &a, &task, 12, 9) == block &&
		!Snapshot::AdvanceStream(slot, &a, &task, 12, 9) &&
		Snapshot::ReadTaskVisit(slot, &task, 12, 9) == block &&
		Snapshot::AdvanceStream(slot, &a, &task, 13, 10) == block, "advance once per consecutive render");
	a.RevokeTaskVisit(10);
	Check(!Snapshot::ReadTaskVisit(slot, &task, 13, 10) &&
		!Snapshot::AdvanceStream(slot, &a, &task, 14, 11), "same-render callback retires in-place proof");
	Check(a.PublishStream(volume, 4, 6, &task, ~0u, 10) == slot &&
		Snapshot::AdvanceStream(slot, &a, &task, 1, 11) == block &&
		Snapshot::PreviousStream(slot, &a, &task, 1, 12), "revision roll skips zero");
	a.RevokeStream();
	Check(address == Snapshot::VisitAddress(slot) && !Snapshot::VisitHint(slot),
		"revocation preserves the table address but clears the block hint");
	Check(!Snapshot::AdvanceStream(slot, &a, &task, 2, 12),
		"visibility change between forward walk and capture invalidates stream");
	Check(b.PublishStream(volume, 4, 6, &other, 1, 11) == slot &&
		!Snapshot::ReadVisit(1, &b) && !Snapshot::AdvanceStream(slot, &a, &task, 2, 12),
		"recycled slot rejects stale tasks even on matching revisions");
	a.Invalidate();
	Check(Snapshot::AdvanceStream(slot, &b, &other, 2, 12) &&
		b.PublishVisit(2, volume, 4, 6, &other, 2, 12) && !Snapshot::VisitHint(slot),
		"late destruction is isolated and ordinary publication retires the stream");
	b.RevokeStream();
	Check(Snapshot::ReadTaskVisit(2, &other, 2, 12) != nullptr, "stream-only revocation leaves ordinary visits intact");
	Check(b.PublishStream(volume, 4, 6, &other, 2, ~0u) == slot &&
		!Snapshot::AdvanceStream(slot, &b, &other, 3, 1), "render epoch wrap requires a fresh admission");
	Check(b.PublishStream(volume, 4, 6, &other, 2, 12) == slot, "reseed existing stable slot");
	b.Invalidate();
	Check(b.Get(volume, 4, 6) && !Snapshot::PreviousStream(slot, &b, &other, 2, 13),
		"same-sized replacement cannot inherit a previous proof");
}

void CheckMixedShadowStream()
{
	struct Dynamic : Volume
	{
		enum { STATE_VISIBLE = 1 };
		bool staticUploadPending = false;
		int state = STATE_VISIBLE, flags = 4;
		int getVisibleState() const { return state; }
		int GetFlags() const { return flags; }
	} volume, replacement;
	struct Owner { Dynamic *live; bool vb; } owner = { &volume, false };
	struct Task { unsigned int m_geometryRevision, m_lightIndex, m_meshIndex; Owner *m_parentShadow; };
	Task task = { 17, 0, 1, &owner };
	struct Prepared { Task *task; Dynamic *geometry; unsigned int revision; };
	Prepared draw = { &task, &volume, 17 };
	const auto admit = [&]() {
		return rts::LiveShadowStream(&draw, &task, &volume, 2, 4, [&](const Owner &current, unsigned int k) {
			Check(k < 2, "reject invalid mesh before slot access");
			return current.live == &volume && !current.vb;
		});
	};
	PackSnapshot snapshot;
	const auto *block = snapshot.Get(volume, 4, 6);
	Check(block && admit(), "mixed capture can publish an independently live dynamic slot");
	const auto slot = snapshot.PublishStream(volume, 4, 6, &task, 17, 14);
	Check(slot && PackSnapshot::PreviousStream(slot, &snapshot, &task, 17, 15) == block,
		"next clean walk may borrow mixed geometry");
	++task.m_geometryRevision;
	Check(!admit(), "capture rejects a revision changed during transform validation");
	++draw.revision;
	owner.live = &replacement;
	Check(!admit(), "live slot replaced by an equal-sized owner");
	owner.live = &volume;
	owner.vb = true;
	Check(!admit(), "switched to static binding");
	owner.vb = false;
	task.m_lightIndex = 1;
	Check(!admit(), "single-light scope");
	task.m_lightIndex = 0;
	task.m_meshIndex = 2;
	Check(!admit(), "mesh outside owner range");
	task.m_meshIndex = 1;
	volume.staticUploadPending = true;
	Check(!admit(), "upload still pending");
	volume.staticUploadPending = false;
	volume.flags = 2;
	Check(!admit(), "dynamic flag required");
	volume.flags = 4;
	volume.state = 0;
	snapshot.RevokeStream();
	Check(!admit(), "visibility loss invalidates mixed publication");
	volume.state = Dynamic::STATE_VISIBLE;
	Check(admit() && !PackSnapshot::AdvanceStream(slot, &snapshot, &task, 18, 15),
		"restored flags cannot advance a revoked prior visit");
}

void CheckVolumeStreamCapacity()
{
	using Snapshot = PackSnapshot;
	Volume volume;
	Snapshot extra;
	const auto *block = extra.Get(volume, 4, 6);
	Check(block != nullptr, "stream capacity fixture");
	{
		std::vector<Snapshot> owners(Snapshot::LastVisit - Snapshot::VisitCapacity);
		for (auto &owner : owners)
		{
			block->AddRef();
			owner.Adopt(block);
			Check(owner.PublishStream(volume, 4, 6, &owner, 4, 7) != 0, "fill bounded stable slots");
		}
		struct CountedVolume : Volume
		{
			int reads = 0;
			int GetNumActiveVertex() { ++reads; return activeVertices; }
		} counted;
		Check(owners[0].StreamAvailable() && !extra.StreamAvailable() &&
			extra.PublishVisit(1, volume, 4, 6, &extra, 4, 7) &&
			!extra.PublishStream(counted, 4, 6, &extra, 5, 8) && counted.reads == 0 &&
			extra.RenewTaskVisit(1, &extra, 4, 5, 8),
			"exhaustion preserves dense renewal without reading shape data");
		owners[3].Invalidate();
		Check(extra.StreamAvailable() && extra.PublishStream(volume, 4, 6, &extra, 5, 8) && !Snapshot::VisitHint(1),
			"released slot is reusable without evicting live owners");
	}
	Check(block->ReferenceCount() == 1, "all owner pins released after pool turnover");
}

void CheckRetainedPacking()
{
	Volume volume;
	PackSnapshot snapshot;
	Check(snapshot.PackRetained(volume) == PackResult::Missing, "first allocation remains lazy");
	auto *original = snapshot.Get(volume, 4, 6);
	Check(original && snapshot.PublishVisit(1, volume, 4, 6, &volume, 9, 2), "initial retained draw");
	const auto address = reinterpret_cast<std::uintptr_t>(original);
	const unsigned int identity = original->StreamIdentity();
	volume.xyz[3] = -12.25f;
	const unsigned int negativeZero = 0x80000000u;
	std::memcpy(volume.xyz + 11, &negativeZero, sizeof(negativeZero));
	const Block *expected = Block::Create(volume.xyz, 4, volume.indices, 6);
	Check(expected && snapshot.PackRetained(volume) == PackResult::Packed &&
		!PackSnapshot::ReadTaskVisit(1, &volume, 9, 2) && !PackSnapshot::ReadVisit(1, &snapshot),
		"packing revokes both visit proofs");
	const Block *fresh = snapshot.Peek(4, 6);
	Check(fresh && fresh->ReferenceCount() == 1 && reinterpret_cast<std::uintptr_t>(fresh) == address &&
		identity && fresh->StreamIdentity() && fresh->StreamIdentity() != identity,
		"same allocation with a new residency identity and one cache reference");
	Check(!std::memcmp(fresh->VertexData(), expected->VertexData(), sizeof(volume.xyz)) &&
		!std::memcmp(fresh->IndexData(), expected->IndexData(), sizeof(volume.indices)),
		"repacked XYZ and R16 match ordinary sealing byte for byte");
	expected->Release();

	volume.indices[1] = 3;
	Check(snapshot.PackRetained(volume) == PackResult::Invalid && !snapshot.Peek(4, 6),
		"equal counts do not certify different topology");
	const auto *changed = snapshot.Get(volume, 4, 6);
	Check(changed && changed->IndexData()[1] == 3, "replacement indices validated on ordinary admission");
	volume.indices[5] = 4;
	Check(snapshot.PackRetained(volume) == PackResult::Invalid && !snapshot.Get(volume, 4, 6),
		"invalid replacement falls through to normal range validation");
	volume = {};
	Check(snapshot.Get(volume, 4, 6), "restore original topology");
	volume.activeVertices = 3;
	Check(snapshot.PackRetained(volume) == PackResult::Invalid && !snapshot.Peek(4, 6),
		"smaller active range drops the mirror");
	volume.activeVertices = 4;
	Check(snapshot.Get(volume, 4, 6), "restore active range");
	volume.activePolygons = 0;
	Check(snapshot.PackRetained(volume) == PackResult::Invalid && !snapshot.Peek(4, 6),
		"empty strip keeps no stale geometry");
	volume.activePolygons = 2;
	for (unsigned int bits : {0x7f800000u, 0xff800000u, 0x7fc00001u})
	{
		Check(snapshot.Get(volume, 4, 6), "restore finite geometry");
		std::memcpy(volume.xyz + 11, &bits, sizeof(bits));
		Check(snapshot.PackRetained(volume) == PackResult::Invalid && !snapshot.Peek(4, 6) &&
			!snapshot.Get(volume, 4, 6), "nonfinite final component cannot be published");
		volume.xyz[11] = 11;
	}
}

void CheckRetainedBorrowers()
{
	Volume volume;
	PackSnapshot snapshot;
	const Block *old = snapshot.Get(volume, 4, 6);
	Check(old && snapshot.PublishVisit(2, volume, 4, 6, &volume, 1, 9), "borrowed visit");
	rts::ShadowLaneStats stats;
	rts::ShadowStreamRun outer(&stats);
	Check(outer.Append(old, volume.xyz) && outer.Append(old, volume.xyz), "duplicated outer borrow");
	{
		rts::ShadowStreamRun inner(&stats);
		Check(inner.Append(old, volume.xyz), "nested borrow");
		volume.xyz[3] = -27;
		Check(snapshot.PackRetained(volume) == PackResult::Shared && stats.promoted == 2 &&
			!PackSnapshot::VisitHint(2) && !snapshot.Peek(4, 6), "active runs promote before retirement");
		const auto *replacement = snapshot.Get(volume, 4, 6);
		Check(replacement && replacement != old && replacement->VertexData()[3] == -27 &&
			old->VertexData()[3] == 3 && old->ReferenceCount() == 2, "new projection leaves both borrows intact");
	}
	Check(old->ReferenceCount() == 1 && outer.draws[1].geometry->VertexData()[3] == 3,
		"outer admission remains pinned after inner exit");
}

void CheckRetainedBudget()
{
	struct FullStrip
	{
		std::vector<float> xyz;
		std::vector<unsigned short> elements;
		FullStrip() : xyz(3u * Block::MaxVertices), elements(Block::MaxIndices, Block::MaxVertices - 1) {}
		int GetNumActiveVertex() const { return Block::MaxVertices; }
		int GetNumActivePolygon() const { return Block::MaxIndices / 3; }
		int GetNumVertex() const { return GetNumActiveVertex(); }
		int GetNumPolygon() const { return GetNumActivePolygon(); }
		const float *GetVertex(int i) const { return xyz.data() + 3 * i; }
		const unsigned short *GetIndexData() const { return elements.data(); }
	} strip;
	PackSnapshot snapshot;
	Check(snapshot.Get(strip, Block::MaxVertices, Block::MaxIndices), "maximal sealed strip");
	// More than the live budget in cumulative replacements must still
	// occupy one allocation. Include a final-component and final-index check.
	for (int i = 0; i < 256; ++i)
	{
		strip.xyz.back() = float(i);
		Check(snapshot.PackRetained(strip) == PackResult::Packed, "one charge during repeated recycling");
	}
	const Block *last = snapshot.Peek(Block::MaxVertices, Block::MaxIndices);
	Check(last && last->VertexData()[strip.xyz.size() - 1] == 255.f, "last component copied");
	strip.elements.back() = 0;
	Check(snapshot.PackRetained(strip) == PackResult::Invalid, "changed final index rejects recycling");
	Check(snapshot.Get(strip, Block::MaxVertices, Block::MaxIndices), "ordinary allocation after retirement");
}

void CheckRetainedPacketRace()
{
	// One producer, one asynchronous packet owner. Either may perform
	// the terminal decrement. The old payload must survive all its reads.
	constexpr int rounds = 128;
	std::atomic<const Block *> pending(nullptr);
	std::thread consumer([&] {
		for (int i = 0; i < rounds; ++i)
		{
			const Block *packet;
			while (!(packet = pending.exchange(nullptr, std::memory_order_acquire)))
				std::this_thread::yield();
			Check(packet->VertexData()[3] == float(i) && packet->StreamIdentity() &&
				packet->IndexData()[5] == 3, "packet observes the sealed generation");
			packet->Release();
		}
	});
	Volume volume;
	PackSnapshot snapshot;
	volume.xyz[3] = 0;
	for (int i = 0; i < rounds; ++i)
	{
		const auto *old = snapshot.Get(volume, 4, 6);
		Check(old && old->VertexData()[3] == float(i), "producer generation");
		old->AddRef();
		while (pending.load(std::memory_order_relaxed)) std::this_thread::yield();
		pending.store(old, std::memory_order_release);
		volume.xyz[3] = float(i + 1);
		const auto result = snapshot.PackRetained(volume);
		Check(result == PackResult::Packed || result == PackResult::Shared, "only a terminal release recycles");
	}
	consumer.join();
	const auto *finalBlock = snapshot.Get(volume, 4, 6);
	Check(finalBlock && finalBlock->VertexData()[3] == float(rounds), "final projection survives packet drain");
}
#endif

void CheckVisitLifetime()
{
	using Snapshot = rts::ImmutableShadowSnapshot;
	Volume volume;
	Snapshot a, b;
	Check(!a.PublishVisit(1, volume, 4, 6) && !a.Peek(4, 6), "visits never trigger early allocation");
	const Block *original = a.Get(volume, 4, 6);
	Check(original, "first visit geometry");
	for (int nv : {-1, 0, 3, 4, 5})
	for (int np : {-1, 0, 1, 2, 3})
	{
		volume.activeVertices = nv;
		volume.activePolygons = np;
		Check(a.PublishVisit(1, volume, 4, 6) == (a.Get(volume, 4, 6) != nullptr),
			"range validation matches the ordinary snapshot");
		a.RevokeVisit();
	}
	volume.activeVertices = 4;
	volume.activePolygons = 2;
	Check(!a.PublishVisit(1, volume, 4, 7), "visit rejects incomplete triangles");
	a.PublishVisit(0, volume, 4, 6);
	a.PublishVisit(Snapshot::VisitCapacity + 1, volume, 4, 6);
	Check(!Snapshot::ReadVisit(0, &a) && !Snapshot::VisitHint(Snapshot::VisitCapacity + 1),
		"empty and out-of-range visits cannot publish");
	a.PublishVisit(1, volume, 4, 6);
	Check(Snapshot::ReadVisit(1, &a) == original && !Snapshot::ReadVisit(1, &b) &&
		original->ReferenceCount() == 1, "borrow is owner-specific and takes no pin");
	Check(Snapshot::MatchVisit(1, &a, 4, 6) == original && !Snapshot::MatchVisit(1, &a, 3, 6) &&
		!Snapshot::MatchVisit(1, &a, 4, 3), "first admission must match both sealed counts");
	a.PublishVisit(Snapshot::VisitCapacity, volume, 4, 6);
	Check(!Snapshot::VisitHint(1) && Snapshot::ReadVisit(Snapshot::VisitCapacity, &a) == original,
		"one owner can only publish one active slot");

	const Block *other = b.Get(volume, 4, 6);
	Check(other && other != original, "independent owner");
	b.PublishVisit(Snapshot::VisitCapacity, volume, 4, 6);
	a.Invalidate();
	Check(Snapshot::ReadVisit(Snapshot::VisitCapacity, &b) == other, "old owner cannot revoke a reused slot");
	b.RevokeVisit();
	Check(!Snapshot::VisitHint(Snapshot::VisitCapacity) && b.Peek(4, 6) == other,
		"flags and active count changes revoke only the shortcut");
	b.PublishVisit(1, volume, 4, 6);
	other->AddRef();
	b.Invalidate();
	Check(!Snapshot::ReadVisit(1, &b) && other->ReferenceCount() == 1, "release revokes before queued pin");
	other->Release();
	{
		Snapshot temporary;
		Check(temporary.Get(volume, 4, 6) != nullptr, "temporary owner");
		temporary.PublishVisit(1, volume, 4, 6);
	}
	Check(!Snapshot::VisitHint(1), "destruction clears the slot");
}

// The first replay run can change the next geometry and world during
// admission. Compare a normal capture with the dense view, including a
// declined second run and ordinary fallback of its untouched suffix.
std::vector<int> CaptureVisitReplay(bool dense, bool reject, bool borrow = false)
{
	using Snapshot = rts::ImmutableShadowSnapshot;
	struct Item { Snapshot snapshot; float world[12] = {}; unsigned slot = 0; };
	Item items[35];
	Volume volume;
	for (unsigned i = 0; i < 35; ++i)
	{
		Item &item = items[i];
		item.world[3] = static_cast<float>(i);
		volume.xyz[0] = static_cast<float>(100 + i);
		Check(item.snapshot.Get(volume, 4, 6), "prepare first pass");
		if (dense)
		{
			item.slot = i + 1;
			Check(item.snapshot.PublishVisit(item.slot, volume, 4, 6, borrow ? &item : nullptr, 1, 50) &&
				Snapshot::MatchVisit(item.slot, &item.snapshot, 4, 6) == item.snapshot.Get(volume, 4, 6),
				"first admission sees the same bytes");
		}
	}
	struct Batch
	{
		Item *items;
		bool reject;
		bool immutable = true;
		unsigned calls = 0;
		std::vector<int> values;
		bool IsCurrent() const { return true; }
		void Record(const Block *block, const float *world)
		{
			values.push_back(static_cast<int>(block->VertexData()[0]));
			values.push_back(static_cast<int>(world[3]));
		}
		bool SubmitRun(const Draw *draws, unsigned size)
		{
			if (++calls == 1)
			{
				Check(size == 32, "full first palette");
				items[2].world[3] = 200;
				items[1].snapshot.Invalidate();
				Volume replacement;
				replacement.xyz[0] = 300;
				Check(items[1].snapshot.Get(replacement, 4, 6), "replace same-sized geometry");
				items[0].snapshot.RevokeVisit();
			}
			else if (reject) return false;
			for (unsigned i = 0; i < size; ++i) Record(draws[i].geometry, draws[i].transform);
			return true;
		}
		void DrawPrepared(const Item &item, bool second)
		{
			Check(second && !immutable, "declined suffix uses the live path");
			Record(item.snapshot.Peek(4, 6), item.world);
		}
	} batch{items, reject};

	unsigned int hits = 0;
	auto capture = [&](const Item &item, rts::ShadowStreamRun &run) {
		if (run.count == Block::MaxDraws) return false;
		const auto *block = borrow ? Snapshot::ReadTaskVisit(item.slot, &item, 1, 50) :
			Snapshot::ReadVisit(item.slot, &item.snapshot);
		if (block) ++hits;
		return run.Append(block ? block : item.snapshot.Peek(4, 6), item.world);
	};
	rts::ShadowLaneStats stats;
	rts::ShadowStreamReplay<Item> replay(true, borrow ? &stats : nullptr);
	for (int i = 34; i >= 0; --i) Check(replay.Visit(items[i], batch, capture), "live replay");
	Check(replay.Flush(batch) && batch.calls == 2, "flush remaining draws");
	Check(stats.draws == (borrow ? 35u : 0u) && !stats.promoted, "unrelated revocations leave runs borrowed");
	Check(hits == (dense ? 33u : 0u), "exactly the two revoked visits use ordinary capture");
	Check(batch.values.size() == 70 && batch.values[65] == 200 && batch.values[66] == 300,
		"current transform and replacement geometry are consumed");
	for (auto &item : items) Check(item.snapshot.Peek(4, 6)->ReferenceCount() == 1, "no extra visit pins");
	return batch.values;
}

void CheckTaskVisits()
{
	using Snapshot = rts::ImmutableShadowSnapshot;
	Volume volume;
	Snapshot first, second;
	int a = 0, b = 0;
	const Block *block = first.Get(volume, 4, 6);
	Check(block && first.PublishVisit(1, volume, 4, 6, &a, 9, 23), "publish task proof");
	Check(Snapshot::ReadTaskVisit(1, &a, 9, 23) == block &&
		!Snapshot::ReadTaskVisit(1, &b, 9, 23) && !Snapshot::ReadTaskVisit(1, &a, 8, 23) &&
		!Snapshot::ReadTaskVisit(1, nullptr, 9, 23) && !Snapshot::ReadTaskVisit(0, &a, 9, 23) &&
		!Snapshot::ReadTaskVisit(Snapshot::VisitCapacity + 1, &a, 9, 23), "proof requires the exact live task");
	first.RevokeTaskVisit(22);
	Check(!Snapshot::ReadTaskVisit(1, &a, 9, 24) && Snapshot::ReadTaskVisit(1, &a, 9, 23) == block,
		"epoch mismatch cannot consume or revoke another walk");
	first.RevokeTaskVisit(23); // BeginMeshShadowUpdate, retaining all bytes.
	Check(first.Peek(4, 6) == block && !Snapshot::ReadTaskVisit(1, &a, 9, 23),
		"a retained strip does not extend task authority");
	Check(first.PublishVisit(2, volume, 4, 6, &a, 10, 23) && !Snapshot::ReadTaskVisit(2, &a, 9, 23),
		"new revision cannot match the prior visit");
	const auto *other = second.Get(volume, 4, 6);
	Check(other && second.PublishVisit(2, volume, 4, 6, &b, 10, 23), "new walk reuses slot");
	first.Invalidate();
	Check(!Snapshot::ReadTaskVisit(2, &a, 10, 23) && Snapshot::ReadTaskVisit(2, &b, 10, 23) == other,
		"retiring the old owner preserves the newer proof");
	second.Invalidate();
	Check(!Snapshot::ReadTaskVisit(2, &b, 10, 23), "destruction revokes before release");
}

void CheckShadowLanes()
{
	namespace lanes = rts::render::shadow_lanes;
	// The pointer preceding transform puts this matrix eight bytes off
	// a vector boundary on x64. Exercise all four lanes of all three rows.
	alignas(16) Draw affine = {};
	for (float &value : affine.transform)
	{
		for (unsigned exponent = 0; exponent < 256; ++exponent)
			for (unsigned rest : {0u, 0x807fffffu})
			{
				const unsigned bits = (exponent << 23) | rest;
				std::memcpy(&value, &bits, sizeof(bits));
				const bool valid = exponent != 255;
				Check(lanes::FiniteTransform<true>(affine.transform) == valid &&
					lanes::Finite<true>(affine.transform, 12) == valid &&
					lanes::FiniteTransform<false>(affine.transform) == valid, "every binary32 exponent and row");
			}
		value = 0;
	}
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	const unsigned source[12] = {
		0x80000000u, 0x00000001u, 0x7f7fffffu, 0xff7fffffu,
		0x3f800000u, 0x7f800001u, 0xffc12345u, 0x807fffffu,
		0x40000000u, 0x7f800000u, 0xff800000u, 0x3f000001u
	};
	std::memcpy(affine.transform, source, sizeof(source));
	unsigned expected[16] = {};
	for (unsigned row = 0; row < 4; ++row)
		for (unsigned col = 0; col < 3; ++col)
			expected[4 * row + col] = source[4 * col + row];
	expected[15] = 0x3f800000u;
	const auto world = rts::render::ImmutableShadowWorld(affine);
	Check(!std::memcmp(world.values, expected, sizeof(expected)), "affine transpose preserves every bit");
#endif

	// Offset both inputs, sweep tail lengths, and corrupt every position.
	float xyz[39] = {};
	unsigned short elements[39] = {};
	for (unsigned int n = 1; n <= 37; ++n)
	{
		const unsigned int guard = 0x7fc00001u;
		std::memcpy(&xyz[n + 1], &guard, sizeof(guard));
		elements[n + 1] = 65535u;
		for (unsigned int i = 1; i <= n; ++i)
		{
			for (unsigned bits : {0u, 0x80000000u, 1u, 0x7f7fffffu, 0xff800000u, 0x7f800001u, 0xffc12345u})
			{
				std::memcpy(&xyz[i], &bits, sizeof(bits));
				Check(lanes::Finite<true>(xyz + 1, n) == lanes::Finite<false>(xyz + 1, n),
					"packed exponent test agrees on every lane and tail");
				xyz[i] = 0;
			}
			for (unsigned index : {0u, 1u, 16383u, 16384u, 32767u, 32768u, 65535u})
			{
				elements[i] = static_cast<unsigned short>(index);
				for (unsigned vertices : {1u, 5u, 16384u})
					Check(lanes::InRange<true>(elements + 1, n, vertices) ==
						lanes::InRange<false>(elements + 1, n, vertices), "unsigned R16 lane comparison");
				elements[i] = 0;
			}
		}
		xyz[n + 1] = 0;
		elements[n + 1] = 0;
	}

	Volume volume;
	rts::ImmutableShadowSnapshot cache;
	const Block *block = cache.Get(volume, 4, 6);
	Check(block != nullptr, "lane fixture");
	Draw draws[Block::MaxDraws] = {};
	for (auto &draw : draws) draw.geometry = block;
	unsigned v = 0, k = 0;
	Check(lanes::ValidBatch<true>(draws, Block::MaxDraws, &v, &k) && v == 128 && k == 192,
		"full packed batch totals");
	Check(!lanes::ValidBatch<true>(nullptr, 1, &v, &k) &&
		!lanes::ValidBatch<true>(draws, 0, &v, &k) &&
		!lanes::ValidBatch<true>(draws, Block::MaxDraws + 1, &v, &k), "packed batch boundaries");
	draws[1].geometry = nullptr;
	Check(!lanes::ValidBatch<true>(draws, 2, &v, &k) && v == 128 && k == 192,
		"missing geometry rejects before committing any totals");
	draws[1].geometry = block;
	const unsigned int nan = 0x7f800001u;
	for (float &value : draws[Block::MaxDraws - 1].transform)
	{
		std::memcpy(&value, &nan, sizeof(nan));
		Check(!lanes::ValidBatch<true>(draws, Block::MaxDraws, &v, &k) &&
			!lanes::ValidBatch<false>(draws, Block::MaxDraws, &v, &k) && v == 128 && k == 192,
			"malformed last transform fails before publishing any partial totals");
		value = 0;
	}
	for (bool vertexLimit : {false, true})
	{
		const unsigned nv = vertexLimit ? Block::MaxVertices : 4;
		const unsigned ni = vertexLimit ? 6 : Block::MaxIndices;
		std::vector<float> points(3u * nv);
		std::vector<unsigned short> triangles(ni);
		const auto *limit = Block::Create(points.data(), nv, triangles.data(), ni);
		Check(limit != nullptr, "independent batch limit fixture");
		const Draw pair[] = {{limit, {}}, {block, {}}};
		Check(lanes::ValidBatch<true>(pair, 1, &v, &k) && v == nv && k == ni,
			"exact vertex or index limit is accepted");
		Check(!lanes::ValidBatch<true>(pair, 2, &v, &k) &&
			!lanes::ValidBatch<false>(pair, 2, &v, &k) && v == nv && k == ni,
			"either aggregate overflow rejects without publishing partial totals");
		limit->Release();
	}
}

void CheckBorrowedRuns()
{
	struct Borrower
	{
		Volume volume;
		rts::ImmutableShadowSnapshot cache;
		rts::ShadowLaneStats stats;
		unsigned calls = 0;
		bool current = true, reject = false;
		const Block *packet = nullptr;
		bool IsCurrent() const { return current; }
		const auto &World(unsigned) const { return volume.xyz; }
		const Block *Snapshot(unsigned) { return cache.Get(volume, 4, 6); }
		bool SubmitRun(const Draw *run, unsigned count)
		{
			Check(count == 32 && run[0].geometry->ReferenceCount() == 1, "no speculative local pins");
			if (++calls == 1) return true;
			const auto *old = run[31].geometry;
			packet = old;
			packet->AddRef();
			rts::ShadowStreamRun nested(&stats);
			rts::ImmutableShadowSnapshot other;
			const auto *different = other.Get(volume, 4, 6);
			Check(different, "nested fixture");
			for (unsigned i = 0; i < 31; ++i) Check(nested.Append(different, volume.xyz), "nested prefix");
			Check(nested.Append(old, volume.xyz), "nested tail");
			cache.Invalidate();
			Check(old->ReferenceCount() == 3 && stats.promoted == 2,
				"one pin per nested borrower, including duplicate draws and slot 31");
			nested.Clear();
			Check(old->ReferenceCount() == 2 && different->ReferenceCount() == 1,
				"nested clear releases only the promoted geometry");
			Check(nested.Append(different, volume.xyz), "fresh run after clear");
			other.Invalidate();
			Check(different->ReferenceCount() == 1 && stats.promoted == 3 &&
				nested.draws[0].geometry->VertexData()[0] == 0,
				"reused run protects the sole reference after snapshot destruction");
			volume.xyz[0] = -7;
			const auto *replacement = cache.Get(volume, 4, 6);
			Check(replacement && replacement != old && run[0].geometry->VertexData()[0] == 0 &&
				run[31].transform[0] == 0, "same-sized replacement leaves captured data intact");
			current = false;
			return !reject;
		}
	};
	for (bool packed : {false, true})
	for (bool reject : {false, true})
	{
		Borrower source;
		source.reject = reject;
		Draw prepared[80];
		for (auto &draw : prepared) std::memcpy(draw.transform, source.volume.xyz, sizeof(draw.transform));
		const unsigned int prefix = packed ? Run::SubmitPacked(source, 80, &source.stats, prepared) :
			Run::Submit(source, 80, &source.stats);
		Check(prefix == (reject ? 32u : 64u) && source.calls == 2,
			"nested retirement respects the admitted prefix");
		Check(source.stats.draws == 97 && source.stats.runs == 4 && source.stats.promoted == 3,
			"balanced run counters");
		Check(source.packet->ReferenceCount() == 1 && source.packet->VertexData()[0] == 0,
			"packet still owns original bytes after callback");
		source.packet->Release();
	}
}

void CheckLifetime()
{
	Volume volume;
	rts::ImmutableShadowSnapshot cache;
	const Block *original = cache.Get(volume, 4, 6);
	Check(original && original->ReferenceCount() == 1 && cache.Get(volume, 4, 6) == original,
		"unchanged evaluations reuse the same sealed bytes");
	Check(!std::memcmp(original->VertexData(), volume.xyz, sizeof(volume.xyz)) &&
		!std::memcmp(original->IndexData(), volume.indices, sizeof(volume.indices)), "exact XYZ and R16");
	original->AddRef(); // in-flight command
	volume.xyz[3] = -42.0f; // retained strip, new extruded tip, same counts
	cache.Invalidate();
	const Block *changed = cache.Get(volume, 4, 6);
	Check(changed && changed != original && changed->VertexData()[3] == -42.0f, "strip reprojection");
	Check(original->ReferenceCount() == 1 && original->VertexData()[3] == 3, "old data still pinned");
	std::thread consumer([original] {
		Check(original->IndexData()[0] == 0, "packet outlives changed indices");
		original->Release();
	});
	cache.Invalidate();
	volume.indices[0] = 3;
	const Block *rebuilt = cache.Get(volume, 4, 6);
	Check(rebuilt && rebuilt->IndexData()[0] == 3, "replacement triangle list");
	consumer.join();
	volume.activePolygons = 0;
	Check(!cache.Get(volume, 4, 6), "empty rebuild");
	volume.activePolygons = 2;
	volume.activeVertices = 5;
	Check(!cache.Get(volume, 5, 6), "active range outside storage");
	cache.Invalidate();
	Check(!Block::Create(volume.xyz, 3, volume.indices, 6), "local index outside vertex range");
	Check(!Block::Create(volume.xyz, 4, volume.indices, 5), "incomplete triangle");
	Check(!Block::Create(volume.xyz, Block::MaxVertices + 1, volume.indices, 6), "vertex limit");
	Check(!Block::Create(volume.xyz, 4, volume.indices, Block::MaxIndices + 3), "index limit");
	const unsigned int nan = 0x7fc00001u;
	std::memcpy(volume.xyz, &nan, sizeof(nan));
	Check(!Block::Create(volume.xyz, 4, volume.indices, 6), "non-finite coordinate");
}

struct Source
{
	explicit Source(unsigned int vertices = 4, unsigned int indices = 6)
	{
		std::vector<float> xyz(vertices * 3u, 5.0f);
		std::vector<unsigned short> local(indices, 0);
		block = Block::Create(xyz.data(), vertices, local.data(), indices);
		Check(block != nullptr, "test geometry");
		for (unsigned int i = 0; i < 128; ++i)
			worlds[i][3] = static_cast<float>(i);
	}
	~Source() { if (block) block->Release(); }
	bool IsCurrent() const { return block != nullptr; }
	const Block *Snapshot(unsigned int index) const
	{
		Check(IsCurrent(), "never revisit retired source");
		return index == invalid ? nullptr : block;
	}
	const auto &World(unsigned int index) const { return worlds[index]; }
	bool SubmitRun(const Draw *run, unsigned int size)
	{
		Check(size && size <= Block::MaxDraws && size * block->VertexCount() <= Block::MaxVertices &&
			size * block->IndexCount() <= Block::MaxIndices, "run capacity");
		Check(block->ReferenceCount() == size + 1, "each entry pinned through admission");
		if (++calls == retire)
		{
			if (epoch) ++*epoch;
			block->Release();
			block = nullptr;
		}
		for (unsigned int i = 0; i < size; ++i)
			Check(run[i].geometry->VertexData()[0] == 5.0f &&
				!std::memcmp(run[i].transform, worlds[accepted + i], sizeof(run[i].transform)),
				"ordered current transforms and pinned snapshot");
		if (calls == reject) return false;
		accepted += size;
		return true;
	}
	const Block *block;
	unsigned int *epoch = nullptr;
	float worlds[128][12] = {};
	unsigned int calls = 0, accepted = 0, retire = 0, reject = 0, invalid = 128;
};

void CheckRuns()
{
	Source wide;
	Check(Run::Submit(wide, 128) == 128 && wide.calls == 4 && wide.block->ReferenceCount() == 1,
		"four palettes in a full producer flush");
	Source unsupported;
	unsupported.reject = 1;
	Check(Run::Submit(unsupported, 33) == 0 && unsupported.block->ReferenceCount() == 1,
		"unsupported device can use full reference path");
	Source declined;
	declined.reject = 2;
	Check(Run::Submit(declined, 65) == 32 && declined.accepted == 32 && declined.calls == 2,
		"fall back only on untouched suffix");
	Source invalid;
	invalid.invalid = 45;
	Check(Run::Submit(invalid, 65) == 32 && invalid.calls == 1 && invalid.block->ReferenceCount() == 1,
		"source change rolls back the unsubmitted partial palette");
	Source reset;
	reset.retire = 1;
	Check(Run::Submit(reset, 65) == 32 && !reset.IsCurrent() && reset.calls == 1,
		"device recovery during admission stops the walk");
	Source resetDeclined;
	resetDeclined.retire = resetDeclined.reject = 1;
	Check(Run::Submit(resetDeclined, 65) == 0 && !resetDeclined.IsCurrent(),
		"decline from a retired epoch cannot be replayed");
	Source maxVertices(Block::MaxVertices, 3);
	Source maxIndices(3, Block::MaxIndices);
	Check(Run::Submit(maxVertices, 2) == 2 && maxVertices.calls == 2, "vertex split");
	Check(Run::Submit(maxIndices, 2) == 2 && maxIndices.calls == 2, "index split");
}

void CheckPackedRuns()
{
	// No World accessor: the first-pass transform is already captured.
	// A callback between palettes may, however, revoke later snapshots.
	struct PackedSource
	{
		Draw rows[64] = {};
		Volume volume;
		rts::ImmutableShadowSnapshot snapshot;
		unsigned int calls = 0;
		bool IsCurrent() const { return true; }
		const Block *Snapshot(unsigned) { return snapshot.Get(volume, 4, 6); }
		bool SubmitRun(const Draw *run, unsigned size)
		{
			Check(size == 32 && run == rows + calls * 32, "admit the original contiguous matrix range");
			for (unsigned int i = 0; i < size; ++i)
				Check(run[i].transform[3] == float(i + 32 * calls) &&
					run[i].geometry->VertexData()[0] == float(calls),
					"frozen transform with the current block after earlier admission");
			snapshot.Invalidate();
			volume.xyz[0] = float(++calls);
			return true;
		}
	} packedSource;
	for (unsigned int i = 0; i < 64; ++i) packedSource.rows[i].transform[3] = float(i);
	Check(Run::SubmitPacked(packedSource, 64, nullptr, packedSource.rows) == 64 && packedSource.calls == 2,
		"reread the current snapshot for each admitted palette");

	for (unsigned fault = 0; fault < 9; ++fault)
	{
		Source source(fault == 7 ? Block::MaxVertices : 4, fault == 8 ? Block::MaxIndices : 6);
		Draw packed[128];
		for (unsigned i = 0; i < 128; ++i)
		{
			source.worlds[i][7] = -float(i);
			std::memcpy(packed[i].transform, source.worlds[i], sizeof(packed[i].transform));
		}
		unsigned size = 128;
		unsigned expected = size;
		switch (fault)
		{
			case 1: source.reject = 1; expected = 0; break;
			case 2: source.reject = 2; expected = 32; break;
			case 3: source.retire = 1; expected = 32; break;
			case 4: source.retire = source.reject = 2; expected = 32; break;
			case 5: source.invalid = 39; expected = 32; break;
			case 6: size = 129; expected = 0; break;
			case 7: case 8: size = expected = 3; break;
		}
		const unsigned int prefix = Run::SubmitPacked(source, size, nullptr, packed);
		Check(prefix == expected && source.accepted == expected, "packed admission, split and retirement");
		if (fault == 7 || fault == 8) Check(source.calls == 3, "packed XYZ and R16 boundaries");
		if (fault == 6) Check(!source.calls, "oversize capture fails before access");
		if (source.block) Check(source.block->ReferenceCount() == 1, "no residual packed pins");
		for (unsigned i = prefix; i < 128; ++i)
			Check(!std::memcmp(packed[i].transform, source.worlds[i], sizeof(packed[i].transform)),
				"untouched suffix retains the captured fallback matrices");
	}
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
void CheckShadowAbsentRange()
{
	using Range = rts::ShadowAbsentRange;
	struct V
	{
		float X, Y, Z;
		float Length() const { return std::sqrt(X*X + Y*Y + Z*Z); }
	};
	struct Box { V Center, Extent; };
	struct Plane { V N; float D; };
	struct Root;
	struct Leaf
	{
		Root *parent;
		Box box;
		bool plain = true, shown = true;
		int reads = 0;
		bool Is_Plain_Mesh_Of(Root *owner) const { return plain && parent == owner; }
		bool Is_Not_Hidden_At_All() const { return shown; }
		const Box &Get_Bounding_Box() { ++reads; return box; }
	};
	struct Root
	{
		Leaf *models[4] = {};
		bool nested = false, dirty = false;
		int levels = 1, positionReads = 0;
		V position{};
		Root *Get_Container() { return nested ? this : nullptr; }
		bool Are_Sub_Object_Transforms_Dirty() const { return dirty; }
		int Get_Lod_Count() const { return levels; }
		V Get_Position() { ++positionReads; return position; }
		Leaf *Peek_Shadow_Model(int i) const { return models[i]; }
	} root;
	struct Slot
	{
		bool m_volume, m_vertexSlot, m_indexSlot;
		unsigned revision = ~0u;
		bool m_hasUpload = true;
		rts::render::ShadowSecondPassUploadReuseRecord record{};
		auto &uploadStorage() { return record; }
	} tasks[4] = {};
	for (auto &task : tasks) task.record.valid = true;
	const Box farBox{{200.f, 0.f, 4.f}, {4.f, 2.f, 4.f}};
	Leaf first{&root, farBox}, hidden{&root, farBox}, last{&root, farBox};
	hidden.shown = false;
	root.models[0] = &first;
	root.models[1] = &hidden;
	root.models[3] = &last;
	int indices[] = {0, 1, 2, 3};
	V light{0.f, 0.f, 10000.f};
	float offset = 0.f;
	Plane planes[6] = {};
	planes[5] = {{1.f, 0.f, 0.f}, 100.f};
	const unsigned restore = _mm_getcsr();
	_mm_setcsr(0x1f80u);
	rts::ShadowPackStream pack;
	Check(!pack.absent, "default caster pack has no absent range storage");
	pack.absent = new Range;
	auto &range = *pack.absent;
	int calls = 0;
	const auto outside = [&](const V &center, float radius) {
		++calls;
		for (const auto &p : planes)
			if (center.X*p.N.X + center.Y*p.N.Y + center.Z*p.N.Z - p.D > radius) return true;
		return false;
	};
	std::vector<int> advances;
	Range::Result results[4];
	const auto visit = [&](int start = 0, int count = 4) {
		advances.clear();
		for (auto &result : results) result = Range::Retry;
		return range.Visit<Leaf>(&root, start, count, tasks, [&](int k) { return indices[k]; },
			light, offset, planes, [](Leaf *) {}, outside, [&](int k, Range::Result result) {
				advances.push_back(k);
				results[k] = result;
				rts::render::AdvanceShadowStreamPageGeneration(&tasks[k].revision);
				rts::InvalidateShadowUpload(tasks[k]);
			});
	};

	Check(visit(1, 3) == 3 && advances.empty() && !root.positionReads && !hidden.reads && !calls,
		"null and hidden siblings require no position, bounds or camera work");
	Check(visit() == 4 && advances == std::vector<int>({0, 3}) && hidden.reads == 0 && calls == 2 &&
		root.positionReads == 1,
		"only live, non-hidden outside slots advance, in source order");
	Check(tasks[0].revision == 1 && !tasks[0].m_hasUpload && !tasks[0].record.valid &&
		tasks[3].revision == 1 && tasks[1].revision == ~0u && tasks[1].record.valid &&
		tasks[2].revision == ~0u && tasks[2].record.valid, "only accepted slots retire a prior upload");
	Check(visit() == 4 && advances == std::vector<int>({0, 3}) && first.reads == 2 && last.reads == 2 &&
		results[0] == Range::Exact && results[3] == Range::Exact && calls == 2 && tasks[3].revision == 2,
		"unchanged camera and inputs still read both live boxes and advance both slots");
	planes[5].D += 1.f;
	Check(visit() == 4 && results[0] == Range::Retested && results[3] == Range::Retested && calls == 4,
		"camera change retests every projected sphere");
	planes[5].D = 210.f;
	Check(visit() == 0 && advances.empty() && last.reads == 3,
		"camera admission resumes before the first possible draw without consuming the suffix");
	planes[5].D = 100.f;
	Check(visit() == 4 && results[0] == Range::Retested, "admission cannot poison a later camera test");
	last.box.Center.X = 0.f;
	Check(visit() == 3 && advances == std::vector<int>({0}), "a live box change can admit a sibling");
	last.box = farBox;
	last.box.Extent.Y += 1.f;
	Check(visit() == 4 && results[0] == Range::Exact && results[3] == Range::Projected,
		"reproject only changed boxes");
	light.X = -0.f;
	Check(visit() == 4 && results[0] == Range::Projected, "signed zero in the light is significant");
	root.position.Z += 1.f;
	Check(visit() == 4 && results[3] == Range::Projected, "a moving root changes the extrusion floor");
	offset += 2.f;
	Check(visit() == 4 && results[0] == Range::Projected, "airborne depth changes the extrusion floor");
	_mm_setcsr(0x9f80u);
	Check(visit() == 4 && results[0] == Range::Projected, "flush-to-zero invalidates prior projections");
	_mm_setcsr(0x3f80u);
	Check(visit() == 0 && advances.empty(), "non-nearest rounding declines");
	_mm_setcsr(0x1f00u);
	Check(visit() == 0 && advances.empty(), "unmasked traps decline");
	_mm_setcsr(0x1f80u);
	light.Z = 8.f;
	Check(visit() == 0 && advances.empty(), "degenerate extrusion resumes the ordinary builder");
	light.Z = 10000.f;

	hidden.plain = false;
	const int reads = last.reads;
	Check(visit() == 1 && advances == std::vector<int>({0}) && last.reads == reads,
		"stop before an arbitrary visibility callback, even on a hidden mesh");
	// The ordinary callback replaced a later binding. Retry only its suffix.
	Leaf replacement{&root, farBox};
	replacement.box.Center.X = 0.f;
	root.models[3] = &replacement;
	Check(visit(2) == 3 && advances.empty() && replacement.reads == 1 && last.reads == reads,
		"no gathered pointer or old visibility crosses the fallback");
	replacement.box = farBox;
	hidden.plain = true;
	hidden.shown = true;
	Check(visit() == 4 && advances == std::vector<int>({0, 1, 3}),
		"newly visible siblings join the next walk");
	for (const auto &occupied : {Slot{true, false, false}, Slot{false, true, false}, Slot{false, false, true}})
	{
		tasks[1] = occupied;
		Check(visit() == 1 && advances == std::vector<int>({0}), "allocated task resumes with full history");
	}
	tasks[1] = {};
	hidden.parent = nullptr;
	Check(visit() == 1 && advances == std::vector<int>({0}), "reparented child declines");
	hidden.parent = &root;
	indices[0] = -1;
	Check(visit() == 0 && advances.empty(), "root-as-mesh declines");
	indices[0] = 0;
	root.dirty = true;
	Check(visit() == 0 && advances.empty(), "dirty hierarchy must validate transforms");
	root.dirty = false;
	root.nested = true;
	Check(visit() == 0 && advances.empty(), "nested root declines");
	root.nested = false;
	root.levels = 0;
	Check(visit() == 0 && advances.empty(), "missing LOD declines");
	root.levels = 1;
	Check(visit(0, 5) == 0 && advances.empty(), "out-of-range count declines before lookup");
	first.box = {{100.f, 0.f, 0.f}, {}};
	root.position.Z = offset;
	for (auto &p : planes) p = {};
	for (auto &p : planes)
	{
		p = {{1.f, 0.f, 0.f}, 99.f};
		Check(visit(0, 1) == 1 && advances.size() == 1, "a single separating plane suffices");
		p.D = 100.f;
		Check(visit(0, 1) == 0 && advances.empty(), "exact plane contact always takes the ordinary path");
		p = {};
	}
	_mm_setcsr(restore);
}

void CheckShadowOutsideCell()
{
	struct V { float X, Y, Z; };
	struct Box { V Center, Extent; };
	struct Plane { V N; float D; };
	const auto dot = [](const V &a, const V &b) { return a.X*b.X + a.Y*b.Y + a.Z*b.Z; };
	Plane planes[6] = {};
	const unsigned restore = _mm_getcsr();
	_mm_setcsr(0x1f80u);
	unsigned tests = 0;
	const auto outside = [&](const Plane &p, const V &center, float radius) {
		++tests;
		return dot(center, p.N) - p.D > radius;
	};
	const V sun{300.f, 100.f, 10000.f};
	const Box first{{2048.f, 10.f, 3.f}, {4.f, 6.f, 4.f}};
	rts::ShadowOutsideCell cell;
	planes[4] = {{1.f,0.f,0.f}, 1800.f};
	Check(cell.Reject(1, first, sun, 1.f, planes, outside) && tests == 5, "find a separating camera plane");
	Box second = first;
	second.Center.X -= 12.f;
	second.Center.Z += 8.f;
	planes[0].D = 10.f;
	Check(cell.Reject(1, second, sun, -1.f, planes, outside) && tests == 5,
		"moving sibling reuses a proof even when an unrelated plane changes");
	Check(!cell.Reject(1, second, sun, -1.1f, planes, outside), "longer extrusion must reproject");
	second.Extent.X += 0.25f;
	Check(!cell.Reject(1, second, sun, 1.f, planes, outside), "a larger sibling cannot inherit rejection");
	V moved = sun;
	moved.Y += 1.f;
	Check(!cell.Reject(1, first, moved, 1.f, planes, outside), "a changed light cannot inherit rejection");
	planes[4].D = 2100.f;
	Check(!cell.Reject(1, first, sun, 1.f, planes, outside) &&
		!cell.Reject(2, first, sun, 1.f, planes, outside), "camera acceptance must resume the complete walk");
	const unsigned failed = tests;
	Check(!cell.Reject(3, first, sun, 1.f, planes, outside) && failed == tests,
		"near-plane backoff always requests the original visibility calculation");
	planes[4].D = 1800.f;
	Check(cell.Reject(3, first, sun, 1.f, planes, outside), "failed reseed keeps a still-valid earlier proof");
	_mm_setcsr(0x3f80u);
	Check(!cell.Reject(3, first, sun, 1.f, planes, outside), "directed rounding declines");
	_mm_setcsr(0x1f00u);
	Check(!cell.Reject(4, first, sun, 1.f, planes, outside), "unmasked traps decline");
	_mm_setcsr(0x1f80u);
	moved.Z = 518.f;
	Check(!cell.Reject(6, first, moved, 1.f, planes, outside), "sun too close to the top face declines");
	const unsigned invalid = 0x7fc00001u;
	std::memcpy(&second.Extent.Y, &invalid, sizeof(invalid));
	Check(!cell.Reject(10, second, sun, 1.f, planes, outside), "unordered live bounds decline");
	std::memcpy(&moved.Z, &invalid, sizeof(invalid));
	Check(!cell.Reject(14, first, moved, 1.f, planes, outside), "unordered light declines");
	std::memcpy(&planes[4].N.X, &invalid, sizeof(invalid));
	Check(!cell.Reject(18, first, sun, 1.f, planes, outside), "unordered separating plane declines");

	// Put a plane just beyond the exact rejection threshold of each
	// envelope. Check changed boxes and floors against the real four
	// corner projection, including the closest supported light and the
	// extrema of the input domain. The cell must skip the plane walk.
	unsigned random = 0x54610u;
	const auto next = [&]() {
		random = random * 1664525u + 1013904223u;
		return static_cast<float>(random >> 8) / 16777216.f;
	};
	for (unsigned seed = 0; seed < 256; ++seed)
	{
		_mm_setcsr(0x1f80u | ((seed & 1u) ? 0x8040u : 0u));
		const float x = seed & 2 ? -32768.f : 32768.f;
		const float y = seed & 4 ? -32768.f : 32768.f;
		const float z = seed & 8 ? -32768.f : 32768.f;
		const Box base{{x,y,z}, {0.f,0.f,0.f}};
		const V light{seed & 16 ? -65536.f : 65536.f, seed & 32 ? 65536.f : -65536.f,
			seed & 64 ? z + 512.f : 65536.f};
		const V n{2.f*next()-1.f, 2.f*next()-1.f, 2.f*next()-1.f};
		Plane view[6] = {};
		view[0] = {n,-1000000.f};
		rts::ShadowOutsideCell region;
		float boundary = 0.f;
		const auto threshold = [&](const Plane &plane, const V &center, float radius) {
			boundary = dot(center, plane.N) - radius;
			return outside(plane, center, radius);
		};
		Check(region.Reject(7, base, light, z, view, threshold), "extreme region seeds");
		view[0].D = boundary - 0.03125f;
		Check(region.Reject(8, base, light, z, view, outside), "tight separating plane still rejects");
		const unsigned before = tests;
		for (unsigned trial = 0; trial < 128; ++trial)
		{
			const float ex = trial < 16 ? 0.f : static_cast<int>(next()*4097.f) / 256.f;
			const float ey = trial < 16 ? 0.f : static_cast<int>(next()*4097.f) / 256.f;
			const float cx = x + ((trial & 1) ? 16.f - ex : ex - 16.f);
			const float cy = y + ((trial & 2) ? 16.f - ey : ey - 16.f);
			const float top = z + ((trial & 4) ? 8.f : -8.f);
			const float floor = top + ((trial & 8) ? 16.f : -16.f);
			Box live{{cx,cy,top}, {ex,ey,0.f}};
			Check(region.Reject(8, live, light, floor, view, outside) && tests == before,
				"exact envelope boundary avoids per-leaf setup");
			float scale;
			Check(rts::ProjectShadowBounds(live, light, floor, scale) &&
				dot(live.Center, n) - view[0].D > std::sqrt(dot(live.Extent, live.Extent)),
				"every rejected leaf is outside under the production projection");
		}
	}
	_mm_setcsr(restore);
}
#endif

#if defined(_M_X64) || defined(__x86_64__)
template<bool Gather>
void CheckCasterSpheres()
{
	struct Vector { float X, Y, Z; };
	struct Box { Vector Center, Extent; };
	struct Sphere
	{
		Vector Center;
		float Radius;
		void Init(Vector p, float r) { Center = p; Radius = r; }
	};
	const Box box = {{1,2,3}, {4,5,6}};
	Box live = box;
	const Vector light = {7,8,9};
	Vector sun = light;
	float floor = 10;
	const Sphere projected = {{11,12,13},14};
	Sphere found = {};
	rts::ShadowCasterSpheres<1> slots;
	const auto hit = [&] { return slots.Find<Gather>(&box, live, sun, floor, found); };
	Check(!hit(), "cold offscreen sphere");
	slots.Remember<Gather>(&box, live, sun, floor, projected);
	Check(hit() && std::memcmp(&found, &projected, sizeof(found)) == 0, "exact sphere restored");
	// Visibility always depends on the live view, including on a cache hit.
	for (float cut : {-100.f, 100.f})
		Check(hit() && (found.Center.X - cut > found.Radius) == (cut < 0.f), "live plane after camera shift");
	for (float *input : {&live.Center.X, &live.Center.Y, &live.Center.Z, &live.Extent.X, &live.Extent.Y,
		&live.Extent.Z, &sun.X, &sun.Y, &sun.Z, &floor})
	{
		const float old = *input;
		unsigned bits;
		std::memcpy(&bits, input, sizeof(bits));
		++bits;
		std::memcpy(input, &bits, sizeof(bits));
		Check(!hit(), "one-bit change in any projection input is a miss");
		*input = old;
	}
	const unsigned mode = _mm_getcsr();
	_mm_setcsr(mode ^ 0x2000u);
	const bool changedMode = hit();
	_mm_setcsr(mode);
	Check(!changedMode && hit(), "only identical FP controls authorize a sphere");
	Box replacement = box;
	replacement.Center.X = -100.f;
	slots.Remember<Gather>(&replacement, replacement, light, floor, projected);
	Check(!hit(), "collision must compare the full projection input");
	Sphere bad = projected;
	const unsigned infinity = 0x7f800000u;
	std::memcpy(&bad.Radius, &infinity, sizeof(infinity));
	slots.Remember<Gather>(&box, box, light, floor, bad);
	Check(!hit(), "overflowed sphere cannot become evidence for rejection");

	int projections = 0, tests = 0;
	bool matched = false, valid = true, outside = true;
	const auto reject = [&]() {
		return slots.RejectUnbuilt<Gather>(&box, live, sun, floor, found, matched,
			[&](Sphere &sphere) {
				++projections;
				sphere = projected;
				return valid;
			}, [&](const Sphere &sphere) {
				++tests;
				return outside && sphere.Radius == projected.Radius;
			});
	};
	Check(reject() && !matched && projections == 1 && tests == 1, "fresh unbuilt projection rejects early");
	outside = false;
	Check(!reject() && matched && projections == 1 && tests == 2, "camera reentry requires full setup");
	outside = true;
	Check(reject() && matched && projections == 1 && tests == 3, "repeat checks the camera again");
	++floor;
	valid = false;
	Check(!reject() && !matched && projections == 2 && tests == 3, "failed projection takes original setup");
	valid = true;
	outside = false;
	Check(!reject() && !matched && projections == 3 && tests == 4 && !hit(),
		"visible or overlapping projection cannot seed an early rejection");

	if (!Gather) return;
	rts::ShadowCasterSpheres<2> pair;
	const Sphere other = {{-1, -2, -3}, 19};
	pair.Warm(&box);
	Check(!pair.Find<true>(&box, live, sun, floor, found), "warming cannot publish a sphere");
	pair.Remember<true>(&box, live, sun, floor, projected);
	pair.Remember<true>(&box, replacement, sun, floor, other);
	Check(pair.Find<true>(&box, live, sun, floor, found) && found.Radius == projected.Radius &&
		pair.Find<true>(&box, replacement, sun, floor, found) && found.Radius == other.Radius,
		"colliding live inputs retain two independent projection results");
	_mm_setcsr(mode ^ 0x2000u);
	const bool alternateMode = pair.Find<true>(&box, replacement, sun, floor, found);
	_mm_setcsr(mode);
	Check(!alternateMode, "the second projection must match the FP controls as well");
	Check(!pair.Find<true>(&box, replacement, sun, floor + 1.0f, found),
		"a reused hint never proves the live floor");
	projections = tests = 0;
	Check(!pair.RejectUnbuilt<true>(&box, replacement, sun, floor, found, matched,
		[&](Sphere &) { ++projections; return false; },
		[&](const Sphere &) { ++tests; return false; }) &&
		matched && !projections && tests == 1, "alternate hits still run the live camera test");
}
#endif

void CheckPassOrder()
{
	rts::render::ShadowVolumePassPlan<unsigned int, 5> plan;
	plan.Begin(true);
	Source source;
	unsigned int cursor = 0;
	auto capture = [&](unsigned int mesh) {
		source.worlds[cursor++][3] = static_cast<float>(mesh);
		return true;
	};
	plan.Append(0); plan.Append(1); plan.Append(2);
	Check(plan.VisitReverse(0, capture), "first caster");
	plan.Append(3); plan.Append(4);
	Check(plan.VisitReverse(3, capture), "second caster");
	Check(Run::Submit(source, 5) == 5, "first pass");
	Check(plan.VisitReverse(0, capture), "return pass");
	const unsigned int expected[] = { 2, 1, 0, 4, 3, 4, 3, 2, 1, 0 };
	for (unsigned int i = 0; i < 10; ++i)
		Check(source.worlds[i][3] == static_cast<float>(expected[i]), "caster and mesh order");
	for (unsigned int i = 0; i < 5; ++i)
		source.worlds[i][3] = source.worlds[i + 5][3] + 10.0f;
	source.accepted = 0;
	Check(Run::Submit(source, 5) == 5, "return pass reads updated worlds");
}

struct PassBatch
{
	unsigned int epoch = 1, first = 0, second = 0;
	bool immutable = true;
	Source source;
	struct Pending
	{
		unsigned int *epoch;
		unsigned int calls = 0;
		void Flush() { ++calls; ++*epoch; }
	} pending{ &epoch };

	PassBatch() { source.epoch = &epoch; }
	void Flush()
	{
		++first;
		source.accepted = 0;
		if (immutable) Run::Submit(source, 1);
		else ++epoch;
	}
	void FlushImmutable(bool returnPass)
	{
		Check(returnPass, "second stencil pass");
		++second;
		Run::Submit(source, 1);
	}
};

void CheckPassRetirement()
{
	using Walk = rts::ShadowPassWalk;
	rts::render::ShadowVolumePassPlan<unsigned int, 4> plan;
	plan.Begin(true);
	plan.Append(1); plan.Append(2);
	for (bool immutable : {false, true})
	{
		PassBatch batch;
		batch.immutable = immutable;
		batch.source.retire = 1;
		Walk walk(batch.epoch);
		unsigned int casters = 0;
		auto visit = [&](unsigned int) { return walk.FlushFirst(batch); };
		for (unsigned int i = 0; i != 2; ++i)
		{
			++casters;
			const auto result = walk.Visit(plan, 0, visit);
			Check(result == Walk::Retired, "visitor stop cannot authorize fallback or continuation");
			if (result == Walk::Retired) break;
		}
		Check(casters == 1 && !walk.FlushFirst(batch) && batch.first == 1,
			"no next caster or trailing flush after a partial visit");

		PassBatch tail;
		tail.immutable = immutable;
		tail.source.retire = 1;
		Walk firstPass(tail.epoch);
		Check(!firstPass.FlushFirst(tail), "first-pass tail reset must prevent static traversal");
		Check(!firstPass.FlushSecond(tail) && !tail.second && !tail.pending.calls,
			"retired walk cannot enter return pass");

		PassBatch last;
		last.immutable = immutable;
		last.source.retire = 1;
		Walk secondPass(last.epoch);
		Check(!secondPass.FlushSecond(last), "return-pass reset must prevent stencil fill");
		Check(last.second == (immutable ? 1u : 0u) && last.pending.calls == (immutable ? 0u : 1u),
			"no pending flush after immutable callback retirement");
	}
	PassBatch recovered;
	Walk walk(recovered.epoch);
	auto visit = [&](unsigned int) { return walk.FlushFirst(recovered); };
	Check(walk.Visit(plan, 0, visit) == Walk::Visited && recovered.first == 2, "current walk resumes");
	plan.Begin(false);
	Check(walk.Visit(plan, 0, visit) == Walk::UseTaskList, "only incomplete plans request fallback");
}

// Exercise the same reservation, lock and publication code as constructVolumeVB.
// The simulated owner observes every point that can retire a render epoch.
struct StaticUpload
{
	enum Fault {
		None, NoVertexSlot, NoIndexSlot, NoVertexArray, NoIndexArray, BadGeometry,
		IndexCommitFailed, VertexCommitFailed, ResetVertexSlot, ResetIndexSlot,
		ResetVertexLock, ResetIndexLock, ResetIndexCommit, ResetVertexCommit,
		ResetIndexDestructor, ResetVertexDestructor
	};
	enum { VBM_FVF_XYZ = 0 };
	struct VertexBuffer { StaticUpload *m_DX8VertexBuffer; } vb{this};
	struct IndexBuffer { StaticUpload *m_DX8IndexBuffer; } ib{this};
	struct VertexSlot { int m_size, m_start; VertexBuffer *m_VB; } vs{4, 2, &vb};
	struct IndexSlot { int m_size, m_start; IndexBuffer *m_IB; } is{6, 3, &ib};
	VertexSlot *vertex = nullptr;
	IndexSlot *index = nullptr;
	Fault fault;
	unsigned int epoch = 1;
	int vertices = 0, polygons = 0, locks = 0, writes = 0;
	int reservedV = 0, reservedI = 0, releasedV = 0, releasedI = 0;
	int vertexCommits = 0, indexCommits = 0;
	unsigned short elements[6] = {};
	enum { STATE_VISIBLE, STATE_INVISIBLE };
	int visibleState = STATE_VISIBLE;
	bool staticUploadPending = false;
	int expectedVertices = 4, requests = 0;
	void setVisibleState(int state) { visibleState = state; }
	void Reset()
	{
		++epoch;
		rts::RetireStaticShadow(*this, vertex, index, this);
	}

	explicit StaticUpload(Fault f) : fault(f) {}
	void Callback(Fault phase)
	{
		Check(!vertex && !index && !vertices && !polygons, "no partial slot or count publication");
		if (fault == phase) Reset();
	}
	VertexSlot *getSlot(int, int count)
	{
		++requests;
		Check(count == expectedVertices, "vertex allocation count");
		Callback(ResetVertexSlot);
		if (fault == NoVertexSlot) return nullptr;
		++reservedV;
		return &vs;
	}
	IndexSlot *getSlot(int count)
	{
		Check(count == 6, "index allocation count");
		Callback(ResetIndexSlot);
		if (fault == NoIndexSlot) return nullptr;
		++reservedI;
		return &is;
	}
	void releaseSlot(VertexSlot *slot)
	{
		Check(slot == &vs && !locks && ++releasedV == reservedV, "return vertex after both locks unwind");
	}
	void releaseSlot(IndexSlot *slot)
	{
		Check(slot == &is && !locks && ++releasedI == reservedI, "return index after both locks unwind");
	}
	void SetNumActivePolygon(int n) { Check(!locks, "publish polygons after unwind"); polygons = n; }
	void SetNumActiveVertex(int n) { Check(!locks, "publish vertices after unwind"); vertices = n; }
	bool Write(void *v, unsigned short *i, int nv, int np)
	{
		Check(v == this && i == elements && nv == 4 && np == 2 && locks == 2,
			"write uses both live locks and exact counts");
		++writes;
		return fault != BadGeometry;
	}

	template<bool Index>
	struct Lock
	{
		StaticUpload &owner;
		bool locked;
		Lock(StaticUpload *state, int start, int size) : owner(*state),
			locked(state->fault != (Index ? NoIndexArray : NoVertexArray))
		{
			Check(start == (Index ? 3 : 2) && size == (Index ? 6 : 4), "slot offsets and counts");
			++owner.locks;
			owner.Callback(Index ? ResetIndexLock : ResetVertexLock);
		}
		void *Get_Vertex_Array() { return locked ? &owner : nullptr; }
		unsigned short *Get_Index_Array() { return locked ? owner.elements : nullptr; }
		bool Commit()
		{
			if (!locked) return false;
			locked = false;
			if (Index) ++owner.indexCommits;
			else ++owner.vertexCommits;
			owner.Callback(Index ? ResetIndexCommit : ResetVertexCommit);
			return owner.fault != (Index ? IndexCommitFailed : VertexCommitFailed);
		}
		~Lock()
		{
			Commit();
			owner.Callback(Index ? ResetIndexDestructor : ResetVertexDestructor);
			--owner.locks;
		}
	};

	bool Attempt()
	{
		const rts::ShadowPassWalk walk(epoch);
		Check(rts::render::BeginShadowVolumeRebuild(*this, 2), "nonempty strip");
		staticUploadPending = true;
		if (!rts::BuildStaticShadow<Lock<false>, Lock<true>>(walk, *this, vertex, index, *this, 4, 2, *this))
			return false;
		staticUploadPending = false;
		return true;
	}
};

void CheckStaticRetirement()
{
	StaticUpload upload(StaticUpload::None);
	Check(upload.Attempt(), "initial resident shadow");
	// Along +X, caster at 2, current light at 1 and cleared history at 0.
	// Both normalized vectors equal +X, so the angular test cannot force a rebuild.
	const bool moved = (2 - 1) / 1 * ((2 - 0) / 2) < 1;
	Check(!rts::NeedsShadowBuild(moved, false, &upload), "unchanged resident shadow");
	upload.Reset();
	upload.Reset();
	Check(!upload.vertex && !upload.index && upload.releasedV == 1 && upload.releasedI == 1 &&
		!upload.vertices && !upload.polygons && upload.visibleState == StaticUpload::STATE_INVISIBLE &&
		rts::NeedsShadowBuild(moved, false, &upload), "release unpublishes collinear caster exactly once");
	upload.fault = StaticUpload::ResetVertexCommit;
	Check(!upload.Attempt() && upload.staticUploadPending && !upload.vertex && !upload.index,
		"another retirement during refill preserves retry");
	upload.fault = StaticUpload::None;
	Check(upload.Attempt() && upload.vertices == 4 && upload.polygons == 2 &&
		!rts::NeedsShadowBuild(moved, false, &upload), "fresh upload permits reuse again");
	upload.Reset();
}

// Simulate typed CPU storage and a real static writer with distinguishable
// source and extruded vertices. The pool intentionally refuses reservations.
struct Spill : StaticUpload
{
	typedef int Vertex;
	std::vector<int> xyz;
	std::vector<unsigned short> indices;
	bool streamedStatic = false, failAllocation = false;
	int flags = 0;

	Spill() : StaticUpload(NoVertexSlot) {}
	int GetFlags() const { return flags; }
	void SetFlags(int value) { flags = value; }
	int *GetVertex(int i) { return xyz.data() + i; }
	unsigned short *GetMutableIndexData() { return indices.data(); }
	bool Create(int nv, int np)
	{
		Check(xyz.empty() && indices.empty(), "old spill relinquished before replacement");
		xyz.resize(nv);
		if (failAllocation) return false;
		indices.resize(3 * np);
		return true;
	}
	void Release()
	{
		xyz.clear();
		indices.clear();
		vertices = polygons = 0;
		staticUploadPending = streamedStatic = false;
	}
	void WritePair(int *out, int source)
	{
		out[0] = 2 * source;
		out[1] = 2 * source + 1;
	}
	bool Build(std::vector<short> &edges, int vertexLimit = 4096, int indexLimit = 8192)
	{
		rts::ResetStaticSpill(this, 1);
		staticUploadPending = true;
		const rts::ShadowBuildEpoch walk(epoch);
		const rts::StaticShadowLimits limits = {4096, 4096, vertexLimit, indexLimit};
		rts::StaticShadowStrip<Spill> strip = {*this, edges.data(), static_cast<int>(edges.size())};
		if (!rts::BuildShadowStrip<Lock<false>, Lock<true>>(walk, *this, vertex, index, *this, 1, limits, strip))
			return false;
		staticUploadPending = false;
		return true;
	}
};

std::vector<short> ClosedLoop(int count)
{
	std::vector<short> edges;
	for (int i = 0; i < count; ++i)
	{
		edges.push_back(static_cast<short>(i));
		edges.push_back(static_cast<short>((i + 1) % count));
	}
	return edges;
}

void CheckStaticSpill()
{
	Spill spill;
	auto small = ClosedLoop(682), large = ClosedLoop(683), larger = ClosedLoop(684);
	spill.expectedVertices = 1364;
	Check(!spill.Build(small) && spill.requests == 1 && spill.staticUploadPending && !spill.flags,
		"4092 indices use the pool, transient failure retries");
	spill.failAllocation = true;
	Check(!spill.Build(large) && spill.xyz.empty() && spill.indices.empty() && !spill.flags &&
		spill.staticUploadPending && spill.requests == 1, "4098 indices bypass pool, partial allocation unwinds");
	spill.failAllocation = false;
	Check(spill.Build(large) && spill.streamedStatic && spill.flags == 1 && spill.vertices == 1366 &&
		spill.polygons == 1366 && spill.indices.size() == 4098 && !spill.staticUploadPending &&
		!spill.vertex && !spill.index && spill.requests == 1, "complete spill enters dynamic traversal");
	for (int i = 0; i < 683; ++i)
	{
		int a = 2 * i, b = 2 * ((i + 1) % 683);
		const int expected[] = {a, a+1, b, b, a+1, b+1};
		for (int j = 0; j < 6; ++j)
		{
			const unsigned short index = spill.indices[6 * i + j];
			Check(index < spill.xyz.size() && spill.xyz[index] == expected[j], "ordered spill triangles");
		}
	}
	spill.Reset();
	Check(spill.streamedStatic && spill.vertices == 1366 && spill.indices.size() == 4098 &&
		!rts::NeedsShadowBuild(false, false, &spill), "device release preserves CPU spill");
	Check(spill.Build(larger) && spill.vertices == 1368 && spill.indices.size() == 4104,
		"changed spill takes new capacity");
	Check(!spill.Build(small) && !spill.flags && spill.xyz.empty() && spill.requests == 2,
		"smaller projection returns to static allocation");

	auto huge = ClosedLoop(1366);
	Check(spill.Build(huge) && !spill.flags && !spill.vertices && !spill.polygons &&
		!rts::NeedsShadowBuild(false, false, &spill) && rts::NeedsShadowBuild(true, false, &spill) &&
		rts::NeedsShadowBuild(false, true, &spill), "oversized projection does not retry while unchanged");
	Check(spill.Build(huge, 16384, 49152) && spill.indices.size() == 8196, "larger arena fits complete shape");
	Check(spill.Build(large, 1365) && !spill.flags && !spill.vertices && !spill.polygons &&
		spill.xyz.empty() && spill.indices.empty(), "vertex limit also rejects without partial data");

	short mixed[] = {1,2, 6,7, 3,1, 2,3, 7,8};
	rts::StaticShadowStrip<Spill> strip = {spill, mixed, 10};
	int xyz[12] = {};
	unsigned short indices[30] = {};
	const int expected[] = {2,3,4,5,6,7,12,13,14,15,16,17};
	Check(strip.OrderAndCountVertices() == 12 && strip.Write(xyz, indices, 12, 10) &&
		!std::memcmp(expected, xyz, sizeof(xyz)) && indices[14] == 0 && indices[18] == 6 && indices[29] == 11,
		"static writer keeps greedy order, closed loop and disconnected open strip");
}

// A native Create can return a wrapper whose underlying resource failed.
// Model ownership, mutation failure and re-entrant reset without a device.
struct FakeShadowBuffer
{
	bool valid = true;
	unsigned releases = 0;
	std::function<void()> onRelease;
	bool Is_Valid() const { return valid; }
	void Release_Ref()
	{
		Check(++releases == 1, "shadow wrapper released twice");
		if (onRelease) onRelease();
	}
};

void CheckStaticBufferRecovery()
{
	using Buffer = FakeShadowBuffer;
	struct Vertex { Buffer *m_DX8VertexBuffer = nullptr; } v[2];
	struct Index { Buffer *m_DX8IndexBuffer = nullptr; } i[2];
	rts::StaticShadowBuffers<Buffer, Buffer, 2, 2> pool;
	auto detached = [&]() {
		return !v[0].m_DX8VertexBuffer && !v[1].m_DX8VertexBuffer &&
			!i[0].m_DX8IndexBuffer && !i[1].m_DX8IndexBuffer;
	};
	auto restore = [&](Buffer *set) {
		unsigned n = 0;
		auto next = [&](const auto &) {
			Check(detached() && !pool.BeginReservation(), "no private wrapper visible during restore");
			return &set[n++];
		};
		return pool.Restore(v, 2, i, 2, next, next);
	};
	Buffer invalid, interrupted;
	invalid.valid = false;
	Check(pool.BeginReservation() && !pool.Allocate([&]() { return &invalid; }) &&
		invalid.releases == 1, "invalid fresh buffer returned to owner");
	Check(!pool.Allocate([&]() { pool.BeginReservation(); return &interrupted; }) &&
		interrupted.releases == 1, "recursive reservation rejects interrupted allocation");
	Check(pool.Release(v, 2, i, 2) && !pool.BeginReservation(), "retired pool rejects reservations");
	Check(!pool.Restore(v, 2, i, 2, [](const Vertex &) -> Buffer * { return nullptr; },
		[](const Index &) -> Buffer * { return nullptr; }) && detached(), "null wrapper rejected");
	for (unsigned failure = 0; failure < 4; ++failure)
	{
		Buffer set[4];
		set[failure].valid = false;
		Check(!restore(set) && detached() && !pool.Valid(v, 2, i, 2), "no partial static pool");
		for (unsigned j = 0; j < 4; ++j)
			Check(set[j].releases == unsigned(j <= failure), "static partial rollback");
	}
	Buffer resident[4], replacement[4];
	Check(restore(resident) && pool.Valid(v, 2, i, 2), "retry after failed static restoration");
	resident[3].valid = false;
	Check(!pool.Valid(v, 2, i, 2), "failed mutation poisons published page");
	resident[0].onRelease = [&]() {
		Check(detached() && restore(replacement), "nested refill sees both arrays detached");
	};
	Check(!pool.Release(v, 2, i, 2) && pool.Valid(v, 2, i, 2) &&
		v[0].m_DX8VertexBuffer == replacement && i[1].m_DX8IndexBuffer == replacement + 3,
		"outer release leaves nested publication intact");
	for (auto &buffer : resident) Check(buffer.releases == 1, "retire poisoned pool");
	Check(pool.Release(v, 2, i, 2), "second retirement");
	Buffer retired, finalSet[4];
	Check(!pool.Restore(v, 2, i, 2, [&](const Vertex &) {
		Check(pool.Release(v, 2, i, 2) && restore(finalSet), "reset during new buffer creation");
		return &retired;
	}, [](const Index &) -> Buffer * { return nullptr; }) &&
		retired.releases == 1 && pool.Valid(v, 2, i, 2) && v[1].m_DX8VertexBuffer == finalSet + 1,
		"stale acquisition cannot replace live wrappers");
	pool.Release(v, 2, i, 2);
	for (auto &buffer : replacement) Check(buffer.releases == 1, "replacement lifetime");
	for (auto &buffer : finalSet) Check(buffer.releases == 1, "final static lifetime");
}

void CheckStreamBufferRecovery()
{
	using Buffer = FakeShadowBuffer;
	using Pages = rts::ShadowStreamPages<Buffer, Buffer, 2>;
	unsigned epoch = 1;
	Buffer *vertices[2] = {}, *indices[2] = {};
	{
		Pages pending;
		auto unexpected = []() -> Buffer * { Check(false, "unexpected page allocation"); return nullptr; };
		Check(!pending.Create(3, epoch, epoch, unexpected, unexpected) &&
			!pending.Create(1, epoch, epoch + 1, unexpected, unexpected), "page count and epoch gates");
	}
	for (unsigned failure = 0; failure < 4; ++failure)
	{
		Buffer set[4];
		set[failure].valid = false;
		unsigned n = 0;
		auto next = [&]() { return &set[n++]; };
		{
			Pages pending;
			Check(!pending.Create(2, epoch, epoch, next, next), "invalid dynamic page refused");
		}
		for (unsigned j = 0; j < 4; ++j)
			Check(set[j].releases == unsigned(j <= failure), "dynamic partial rollback");
	}
	Buffer stale, fresh[2], newer[2];
	auto publish = [&](Buffer *set) {
		Pages pending;
		Check(pending.Create(1, epoch, epoch, [&]() { return set; }, [&]() { return set + 1; }),
			"complete dynamic pair");
		pending.Exchange(vertices, indices);
	};
	{
		Pages pending;
		Check(!pending.Create(2, epoch, epoch, [&]() {
			++epoch;
			publish(fresh);
			return &stale;
		}, []() -> Buffer * { return nullptr; }), "reset interrupts stream preparation");
	}
	Check(stale.releases == 1 && indices[0] == fresh && vertices[0] == fresh + 1,
		"late cleanup preserves newly published pair");
	fresh[0].onRelease = [&]() {
		Check(!vertices[0] && !indices[0], "dynamic pairs detached before release callbacks");
		++epoch;
		publish(newer);
	};
	{
		Pages old;
		old.Exchange(vertices, indices);
	}
	Check(fresh[1].releases == 1 && indices[0] == newer && vertices[0] == newer + 1,
		"nested stream creation survives sibling release");
	{
		Pages old;
		old.Exchange(vertices, indices);
	}
	Check(newer[0].releases == 1 && newer[1].releases == 1, "final dynamic lifetime");
}

void CheckStaticUpload()
{
	for (int f = StaticUpload::NoVertexSlot; f <= StaticUpload::ResetVertexDestructor; ++f)
	{
		StaticUpload upload(static_cast<StaticUpload::Fault>(f));
		Check(!upload.Attempt(), "invalid or retired upload rejected");
		Check(!upload.vertex && !upload.index && !upload.vertices && !upload.polygons &&
			!upload.locks && upload.reservedV == upload.releasedV && upload.reservedI == upload.releasedI,
			"failed construction releases both slots and publishes no counts");
		if (f == StaticUpload::IndexCommitFailed || f == StaticUpload::VertexCommitFailed)
			Check(upload.vertexCommits == 1 && upload.indexCommits == 1, "consume both failed transaction locks");
		if (f == StaticUpload::ResetVertexLock || f == StaticUpload::ResetIndexLock)
			Check(!upload.writes, "retired lock acquisition prevents geometry writes");
		upload.fault = StaticUpload::None;
		Check(upload.Attempt() && upload.vertex == &upload.vs && upload.index == &upload.is &&
			upload.vertices == 4 && upload.polygons == 2 && !upload.locks &&
			upload.reservedV == upload.releasedV + 1 && upload.reservedI == upload.releasedI + 1,
			"retry publishes exactly one complete pair");
	}
}
} // namespace

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#include "Lib/NativePerformanceWin.h"
void CheckShadowDefaults(bool disableLanes)
{
	using namespace rts::performance;
	const char *switches[] = {
		"RTS_VOLUME_STREAM", "RTS_CASTER_GROUPS", "RTS_SHADOW_PACK_STREAM", "RTS_CASTER_BLOCKS",
		"RTS_CASTER_EPOCHS", "RTS_VOLUME_PACK", "RTS_CASTER_STREAM", "RTS_VOLUME_LANES", "RTS_CASTER_LANE",
		"RTS_SHADOW_GATHER", "RTS_SHADOW_TRANSLATION", "RTS_SHADOW_OUTSIDE", "RTS_CASTER_PAGE", "RTS_CASTER_REPLAY",
		"RTS_CAST_ABSENT", "RTS_CAST_CHAIN", "RTS_CAST_RETURN", "RTS_CAST_REVERSE"
	};
	auto set = [](const char *name, const char *value) {
		Check(!_putenv_s(name, value), "set process-local shadow test option");
	};
	for (const auto *name : switches) set(name, "");
	set("RTS_ZH_OPTIMIZATIONS", "");
	set("RTS_SHADOW_LANES", disableLanes ? "0" : "");
	auto read = [] {
		return rts::ShadowCasterOptions(rts::render::shadow_lanes::Enabled(),
			[](const char *name) { return rts::performance::Enabled(name); });
	};
	auto none = [](const rts::ShadowCasterOptions &s) {
		return !s.volumeStream && !s.groups && !s.packStream && !s.blocks && !s.epochs &&
			!s.volumePack && !s.casterStream && !s.volumeLanes && !s.lane && !s.gather && !s.translation &&
			!s.outside && !s.page && !s.replay && !s.returnRanges && !s.absent && !s.chain && !s.reverse;
	};
	Check(!UseNativeDefaults() && !rts::render::shadow_lanes::Enabled() && none(read()),
		"tools and pre-startup callers keep ordinary defaults");
	SelectZeroHourDefaults();
	const auto native = read();
	Check(UseNativeDefaults() && rts::render::shadow_lanes::Enabled() == !disableLanes &&
		native.volumeStream == !disableLanes && native.groups == !disableLanes && native.packStream &&
		native.blocks == !disableLanes && native.epochs == !disableLanes &&
		native.volumePack && native.casterStream && native.volumeLanes && native.lane &&
		!native.gather && !native.translation && !native.outside && !native.page && !native.replay &&
		!native.absent && !native.chain && !native.returnRanges && !native.reverse,
		"title enables the native routes after startup and respects an explicit lane opt-out");
	set("RTS_CAST_REVERSE", "10");
	Check(!read().reverse, "live reverse capture requires exact opt-in");
	set("RTS_CAST_REVERSE", "1");
	Check(read().reverse == !disableLanes && !read().replay, "live reverse capture respects shadow lanes");
	for (const auto *name : {"RTS_CASTER_REPLAY", "RTS_CAST_RETURN"})
	{
		set(name, "1");
		Check(!read().reverse && read().replay == !disableLanes, "retained replay takes precedence");
		set(name, "");
	}
	for (const auto *name : {"RTS_CASTER_LANE", "RTS_CASTER_STREAM"})
	{
		set(name, "0");
		Check(!read().reverse, "live reverse capture requires enabled caster lanes and stream");
		set(name, "");
	}
	set("RTS_SHADOW_PACK_STREAM", "0");
	Check(read().reverse == !disableLanes, "live reverse capture needs no retained pose or manifest");
	set("RTS_SHADOW_PACK_STREAM", "");
	set("RTS_CAST_REVERSE", "");
	set("RTS_CAST_ABSENT", "10");
	Check(!read().absent, "absent ranges require an exact opt-in");
	set("RTS_CAST_ABSENT", "1");
	Check(read().absent == !disableLanes && !read().outside && !read().gather && !read().page,
		"absent ranges respect lanes independently of optional caster pilots");
	set("RTS_CAST_CHAIN", "10");
	Check(!read().chain, "live caster chains require exact opt-in");
	set("RTS_CAST_CHAIN", "1");
	Check(read().chain == !disableLanes, "live caster chains respect shadow lanes");
	for (const auto *name : {"RTS_VOLUME_STREAM", "RTS_VOLUME_LANES", "RTS_CASTER_GROUPS",
		"RTS_CASTER_LANE", "RTS_CASTER_STREAM"})
	{
		set(name, "0");
		Check(!read().chain, "live chain cannot enable a disabled path");
		set(name, "");
	}
	for (const auto *name : {"RTS_CASTER_REPLAY", "RTS_CASTER_PAGE", "RTS_SHADOW_TRANSLATION", "RTS_CAST_RETURN"})
	{
		set(name, "1");
		Check(!read().chain, "explicit retained-row pilots take precedence");
		set(name, "");
	}
	set("RTS_SHADOW_PACK_STREAM", "0");
	Check(read().chain == !disableLanes, "live chain does not require retained rows");
	set("RTS_SHADOW_PACK_STREAM", "");
	set("RTS_CAST_RETURN", "10");
	Check(!read().returnRanges && !read().replay, "reverse ranges require an exact opt-in");
	set("RTS_CAST_RETURN", "1");
	Check(read().returnRanges == !disableLanes && read().replay == !disableLanes && !read().page,
		"reverse ranges share prepared replay tags and respect the lane opt-out");
	set("RTS_CASTER_EPOCHS", "0");
	Check(!read().returnRanges && !read().replay, "reverse ranges require certified hierarchies");
	set("RTS_CASTER_EPOCHS", "");
	set("RTS_CAST_RETURN", "");
	set("RTS_CASTER_REPLAY", "10");
	Check(!read().replay, "reverse caster replay requires an exact opt-in");
	set("RTS_CASTER_REPLAY", "1");
	Check(read().replay == !disableLanes && !read().page, "replay respects lanes and runs independently of page");
	set("RTS_CASTER_PAGE", "10");
	Check(!read().page, "caster page requires an exact opt-in");
	set("RTS_CASTER_PAGE", "1");
	Check(read().page == !disableLanes, "caster page respects the shadow lane opt-out");
	set("RTS_CASTER_EPOCHS", "0");
	Check(!read().page && !read().replay, "page and replay cannot enable a disabled hierarchy proof");
	set("RTS_CASTER_EPOCHS", "");
	set("RTS_SHADOW_TRANSLATION", "10");
	Check(!read().translation, "translation requires an exact opt-in");
	set("RTS_SHADOW_TRANSLATION", "1");
	Check(read().translation == !disableLanes && !read().gather, "translation is independent of gather");
	set("RTS_SHADOW_OUTSIDE", "10");
	Check(!read().outside, "outside proof requires an exact opt-in");
	set("RTS_SHADOW_OUTSIDE", "1");
	Check(read().outside == !disableLanes, "outside proof respects the shadow lane opt-out");
	set("RTS_SHADOW_GATHER", "10");
	Check(!read().gather, "gather requires an exact opt-in");
	set("RTS_SHADOW_GATHER", "1");
	Check(read().gather == !disableLanes, "gather respects the shadow lane opt-out");
	if (disableLanes) return;
	set("RTS_CASTER_LANE", "0");
	Check(!read().gather && !read().translation && !read().outside && !read().page && !read().replay && !read().absent,
		"caster pilots respect the lane opt-out");
	set("RTS_CASTER_LANE", "1");
	set("RTS_CASTER_STREAM", "0");
	Check(!read().gather && !read().translation && !read().outside && !read().page && !read().replay && !read().absent,
		"caster pilots respect the stream opt-out");
	for (const char *value : {"0", "10", "false"})
	{
		for (const auto *name : switches) set(name, value);
		Check(none(read()), "zero and malformed overrides disable shadow routes");
	}
	for (const auto *name : switches) set(name, "1");
	set("RTS_SHADOW_PACK_STREAM", "0");
	const auto unpacked = read();
	Check(unpacked.groups && !unpacked.packStream && !unpacked.blocks && !unpacked.epochs &&
		!unpacked.translation && !unpacked.outside && !unpacked.page && !unpacked.replay && !unpacked.absent,
		"a child cannot enable its disabled pack dependency");
	set("RTS_SHADOW_PACK_STREAM", "1");
	set("RTS_VOLUME_STREAM", "0");
	const auto dense = read();
	Check(!dense.volumeStream && !dense.groups && !dense.blocks && !dense.epochs && !dense.page && !dense.replay && dense.packStream,
		"volume opt-out keeps ordinary dense visits");
	for (const auto *name : switches) set(name, "");
	set("RTS_ZH_OPTIMIZATIONS", "0");
	SelectZeroHourDefaults();
	Check(!UseNativeDefaults() && !rts::render::shadow_lanes::Enabled() && none(read()),
		"global opt-out restores tool policy");
	set("RTS_CASTER_STREAM", "1");
	set("RTS_CASTER_LANE", "1");
	set("RTS_SHADOW_GATHER", "1");
	set("RTS_SHADOW_TRANSLATION", "1");
	set("RTS_SHADOW_OUTSIDE", "1");
	set("RTS_CASTER_PAGE", "1");
	set("RTS_CASTER_REPLAY", "1");
	set("RTS_CAST_ABSENT", "1");
	set("RTS_CAST_CHAIN", "1");
	set("RTS_CAST_RETURN", "1");
	set("RTS_CAST_REVERSE", "1");
	Check(read().casterStream && !read().lane && !read().gather && !read().translation && !read().outside &&
		!read().page && !read().replay && !read().returnRanges && !read().absent && !read().chain && !read().reverse,
		"caster lane and pilots require the title");
}
#endif

int main(int argc, char **argv)
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (argc == 2 && (!std::strcmp(argv[1], "--shadow-defaults") || !std::strcmp(argv[1], "--shadow-lanes-off")))
	{
		CheckShadowDefaults(!std::strcmp(argv[1], "--shadow-lanes-off"));
		return 0;
	}
#else
	(void)argc;
	(void)argv;
#endif
	CheckShadowAheadProbe();
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	CheckShadowOverlap();
#endif
	CheckTaskVisits();
	CheckShadowLanes();
	CheckBorrowedRuns();
	CheckVisitLifetime();
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	CheckPreparedReentry();
	CheckColdShadowUploads();
	CheckPackedCasterRows();
	CheckCasterManifest();
	CheckCasterEpochs();
	CheckCasterActivation();
	CheckLiveCasterChain();
	CheckCasterPage();
	CheckCasterSlice();
	CheckCasterSealProbe();
	CheckCasterReplay();
	CheckLiveShadowReverse();
	CheckCasterLane(false);
	CheckCasterLane(true);
	CheckHorizontalCasterRows();
	CheckRenewedVisits();
	CheckVolumeStream();
	CheckMixedShadowStream();
	CheckVolumeStreamCapacity();
	CheckRetainedPacking();
	CheckRetainedBorrowers();
	CheckRetainedBudget();
	CheckRetainedPacketRace();
#endif
	for (bool reject : {false, true})
	{
		const auto ordinary = CaptureVisitReplay(false, reject);
		Check(CaptureVisitReplay(true, reject) == ordinary, "dense and ordinary replay parity");
		Check(CaptureVisitReplay(true, reject, true) == ordinary &&
			CaptureVisitReplay(false, reject, true) == ordinary, "borrowed replay parity on fallback and success");
	}
	CheckLifetime();
	CheckRuns();
	CheckPackedRuns();
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	CheckShadowAbsentRange();
	CheckShadowOutsideCell();
#endif
#if defined(_M_X64) || defined(__x86_64__)
	CheckCasterSpheres<false>();
	CheckCasterSpheres<true>();
#endif
	CheckPassOrder();
	CheckPassRetirement();
	CheckStaticBufferRecovery();
	CheckStreamBufferRecovery();
	CheckStaticUpload();
	CheckStaticRetirement();
	CheckStaticSpill();
	return 0;
}
