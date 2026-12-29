/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/

// Device-free C++98 checks for generation- and range-safe shadow upload reuse.
#include "Renderer/ShadowSecondPassUploadReusePolicy.h"
#include "Renderer/ShadowVolumeUploadBatch.h"
#include "Renderer/ShadowSilhouetteCache.h"
#include "../../../GeneralsMD/Code/GameEngineDevice/Source/W3DDevice/GameClient/Shadow/StaticShadowRun.h"
#include <stdio.h>
#include <vector>

static int failures = 0;

static void Check(bool condition, const char *message)
{
	if (!condition)
	{
		fprintf(stderr, "FAIL: %s\n", message);
		++failures;
	}
}

static rts::render::ShadowSecondPassUploadReuseQuery Query(
	unsigned int epoch,
	unsigned int vertexGeneration,
	unsigned int indexGeneration,
	const void *geometry,
	const float *transform,
	const void *vertexBuffer,
	const void *indexBuffer)
{
	rts::render::ShadowSecondPassUploadReuseQuery query;
	query.geometry = geometry;
	for (unsigned int i=0; i<12; ++i) query.transform[i]=transform[i];
	query.geometryRevision=1;
	query.secondPassFrozen=true;
	query.task=geometry;
	query.vertexBuffer = vertexBuffer;
	query.indexBuffer = indexBuffer;
	query.renderEpoch = epoch;
	query.vertexDiscardGeneration = vertexGeneration;
	query.indexDiscardGeneration = indexGeneration;
	query.vertexCount = 128;
	query.indexCount = 384;
	query.vertexCapacity = 4096;
	query.indexCapacity = 8192;
	query.vertexCursor = 512;
	query.indexCursor = 1536;
	return query;
}

static void Record(rts::render::ShadowSecondPassUploadReuseRecord *record,
	const rts::render::ShadowSecondPassUploadReuseQuery &query)
{
	rts::render::RecordShadowSecondPassUpload(record, query, 256, 768);
}

static rts::render::ShadowSecondPassUploadReuseQuery PageQuery(
	unsigned int epoch,
	const void *geometry,
	const float *transform,
	const rts::render::ShadowStreamPageState &vertexPage,
	const rts::render::ShadowStreamPageState &indexPage,
	unsigned int capacity)
{
	rts::render::ShadowSecondPassUploadReuseQuery query = Query(epoch,
		vertexPage.discardGeneration, indexPage.discardGeneration, geometry,
		transform, vertexPage.owner, indexPage.owner);
	query.vertexCount = 2;
	query.indexCount = 2;
	query.vertexCapacity = capacity;
	query.indexCapacity = capacity;
	query.vertexCursor = vertexPage.cursor;
	query.indexCursor = indexPage.cursor;
	return query;
}

static bool SameShadowPageStateFields(
	const rts::render::ShadowStreamPageState &left,
	const rts::render::ShadowStreamPageState &right)
{
	return left.owner == right.owner &&
		left.renderEpoch == right.renderEpoch &&
		left.discardGeneration == right.discardGeneration &&
		left.cursor == right.cursor &&
		left.lastUseSequence == right.lastUseSequence &&
		left.usedThisEpoch == right.usedThisEpoch;
}

static bool SameShadowPageArrayFields(
	const rts::render::ShadowStreamPageState *left,
	const rts::render::ShadowStreamPageState *right,
	unsigned int pageCount)
{
	for (unsigned int i=0; i<pageCount; ++i)
		if (!SameShadowPageStateFields(left[i],right[i]))
			return false;
	return true;
}

struct TestShadowVolume
{
	unsigned int vertexCount;
	unsigned int indexCount;
};

struct TestShadowDraw
{
	unsigned int volume;
	unsigned int vertexStart;
	unsigned int indexStart;
};

struct TestShadowVolumeSubmitter
{
	enum { VertexCapacity = 8, IndexCapacity = 12 };

	const TestShadowVolume *volumes;
	const unsigned int vertexCapacity, indexCapacity;
	rts::render::ShadowStreamPageState vertexPage;
	rts::render::ShadowStreamPageState indexPage;
	unsigned int sequence;
	bool failIndexCommit;
	bool groupCommitted;
	unsigned int renderEpoch;
	unsigned int liveEpoch;
	char recoverAt;
	std::vector<TestShadowDraw> draws;
	std::vector<char> events;

	explicit TestShadowVolumeSubmitter(const TestShadowVolume *geometry,
		unsigned int vertices = VertexCapacity, unsigned int indices = IndexCapacity)
		: volumes(geometry), vertexCapacity(vertices), indexCapacity(indices),
		  sequence(0), failIndexCommit(false), groupCommitted(false),
		  renderEpoch(1), liveEpoch(1), recoverAt(0)
	{
		rts::render::InitializeShadowStreamPageState(&vertexPage, &vertexPage);
		rts::render::InitializeShadowStreamPageState(&indexPage, &indexPage);
	}

	bool IsCurrent() const { return renderEpoch == liveEpoch; }

	void RecoverAt(char event)
	{
		if (event != recoverAt)
			return;
		recoverAt = 0;
		rts::render::AdvanceShadowStreamPageGeneration(&liveEpoch);
		// Even immediate reacquisition at the same addresses retires the offsets.
		rts::render::InitializeShadowStreamPageState(&vertexPage, &vertexPage);
		rts::render::InitializeShadowStreamPageState(&indexPage, &indexPage);
		groupCommitted = false;
	}

	bool Reserve(const TestShadowVolume &volume,
		rts::render::ShadowStreamPageReservation &vertices,
		rts::render::ShadowStreamPageReservation &indices)
	{
		++sequence;
		return rts::render::ReserveShadowStreamPageAppend(
			&vertexPage, 1, 0, liveEpoch, vertexCapacity, volume.vertexCount, sequence, &vertices) &&
			rts::render::ReserveShadowStreamPageAppend(
				&indexPage, 1, 0, liveEpoch, indexCapacity, volume.indexCount, sequence, &indices);
	}

	bool Upload(const TestShadowVolume *, unsigned int,
		const rts::render::ShadowStreamPageReservation &vertices,
		const rts::render::ShadowStreamPageReservation &indices)
	{
		events.push_back('U');
		groupCommitted = rts::render::CommitShadowStreamPageAppend(&vertexPage, 1, vertexCapacity, vertices) &&
			!failIndexCommit &&
			rts::render::CommitShadowStreamPageAppend(&indexPage, 1, indexCapacity, indices);
		RecoverAt('U');
		return groupCommitted;
	}

	void Invalidate()
	{
		events.push_back('R');
		Check(vertexPage.cursor != 0 && indexPage.cursor == 0,
			"failed index upload leaves a committed vertex range to invalidate");
		rts::render::InvalidateShadowStreamPageState(&vertexPage);
		rts::render::InvalidateShadowStreamPageState(&indexPage);
	}

	void DrawUploaded(unsigned int volume, unsigned int vertexStart, unsigned int indexStart)
	{
		Check(groupCommitted, "grouped draw requires both buffer commits");
		events.push_back('D');
		const TestShadowDraw range = { volume, vertexStart, indexStart };
		draws.push_back(range);
		RecoverAt('D');
	}

	void DrawSingleton(unsigned int volume)
	{
		events.push_back('S');
		rts::render::ShadowStreamPageReservation vertices;
		rts::render::ShadowStreamPageReservation indices;
		const bool committed = Reserve(volumes[volume], vertices, indices) &&
			rts::render::CommitShadowStreamPageAppend(&vertexPage, 1, vertexCapacity, vertices) &&
			rts::render::CommitShadowStreamPageAppend(&indexPage, 1, indexCapacity, indices);
		Check(committed, "the ordinary path can recover its exact ranges");
		const TestShadowDraw range = { volume, vertices.start, indices.start };
		draws.push_back(range);
		RecoverAt('S');
	}

	bool MatchesEvents(const char *expected) const
	{
		unsigned int i = 0;
		for (; i < events.size() && expected[i] != 0; ++i)
			if (events[i] != expected[i])
				return false;
		return i == events.size() && expected[i] == 0;
	}

	bool MatchesDraw(unsigned int ordinal, unsigned int vertexStart, unsigned int indexStart) const
	{
		return ordinal < draws.size() && draws[ordinal].volume == ordinal &&
			draws[ordinal].vertexStart == vertexStart && draws[ordinal].indexStart == indexStart;
	}
};

static void CheckRetiredShadowBatch(TestShadowVolumeSubmitter &batch)
{
	const unsigned int sequence = batch.sequence;
	const rts::render::ShadowStreamPageState vertex = batch.vertexPage;
	const rts::render::ShadowStreamPageState index = batch.indexPage;
	const size_t events = batch.events.size();
	const size_t draws = batch.draws.size();
	// Later grouped and singleton flushes belong to the same cancelled pass.
	rts::render::SubmitShadowVolumeUploadBatch(batch.volumes, 3,
		TestShadowVolumeSubmitter::VertexCapacity, TestShadowVolumeSubmitter::IndexCapacity, batch);
	rts::render::SubmitShadowVolumeUploadBatch(batch.volumes, 1,
		TestShadowVolumeSubmitter::VertexCapacity, TestShadowVolumeSubmitter::IndexCapacity, batch);
	Check(!batch.IsCurrent() && batch.sequence == sequence && batch.events.size() == events &&
		batch.draws.size() == draws && SameShadowPageStateFields(vertex, batch.vertexPage) &&
		SameShadowPageStateFields(index, batch.indexPage),
		"a retired batch cannot reserve, draw or change either reacquired page");
}

static void CheckWideShadowUploads()
{
	// Exercise multiple 32-draw palettes in one upload and independent
	// wraparound of each page, including a singleton at a page boundary.
	TestShadowVolume volumes[128];
	for (unsigned int i = 0; i < 128; ++i)
	{
		volumes[i].vertexCount = 4;
		volumes[i].indexCount = 6;
	}
	TestShadowVolumeSubmitter full(volumes, 512, 768);
	rts::render::SubmitShadowVolumeUploadBatch(volumes, 128, 512, 768, full);
	Check(full.sequence == 1 && full.draws.size() == 128,
		"four palettes share a single pair of buffer writes");
	for (unsigned int i = 0; i < 128; ++i)
		Check(full.MatchesDraw(i, 4 * i, 6 * i),
			"each palette keeps the original vertex and index offsets");

	TestShadowVolumeSubmitter split(volumes, 4 * 65, 6 * 64);
	rts::render::SubmitShadowVolumeUploadBatch(volumes, 128, 4 * 65, 6 * 64, split);
	Check(split.draws.size() == 128 && split.events.size() == 130 &&
		split.events[0] == 'U' && split.events[65] == 'S' && split.events[66] == 'U',
		"the index ring wraps before the vertex ring without crossing a singleton");
	for (unsigned int i = 0; i < 128; ++i)
		Check(split.MatchesDraw(i, 4 * (i % 65), 6 * (i % 64)),
			"independent wraps preserve the original ordered stencil draws");
}

struct ShadowPlanRecorder
{
	std::vector<int> sequence;
	unsigned int stopAfter;

	ShadowPlanRecorder() : stopAfter(0) {}

	bool operator()(int id)
	{
		sequence.push_back(id);
		return stopAfter == 0 || sequence.size() < stopAfter;
	}
};

static void CheckShadowVolumePassPlan()
{
	rts::render::ShadowVolumePassPlan<int, 5> plan;
	ShadowPlanRecorder first;
	plan.Begin(true);
	plan.Append(10);
	plan.Append(11);
	Check(plan.VisitReverse(0, first), "first caster is admitted");
	const unsigned int start = plan.Size();
	Check(plan.VisitReverse(start, first), "hidden caster emits nothing");
	plan.Append(20);
	plan.Append(21);
	plan.Append(22);
	Check(plan.VisitReverse(start, first), "second caster fits exactly");
	Check(first.sequence.size() == 5 && first.sequence[0] == 11 && first.sequence[1] == 10 &&
		first.sequence[2] == 22 && first.sequence[3] == 21 && first.sequence[4] == 20,
		"increment walks casters forward and meshes backward");

	ShadowPlanRecorder second;
	Check(plan.VisitReverse(0, second) && second.sequence.size() == 5 &&
		second.sequence[0] == 22 && second.sequence[1] == 21 && second.sequence[2] == 20 &&
		second.sequence[3] == 11 && second.sequence[4] == 10,
		"decrement reverses caster order and preserves local order");
	ShadowPlanRecorder interrupted;
	interrupted.stopAfter = 2;
	Check(plan.VisitReverse(0, interrupted) && interrupted.sequence.size() == 2 &&
		interrupted.sequence[0] == 22 && interrupted.sequence[1] == 21,
		"epoch retirement stops the accepted walk without requesting prefix replay");

	plan.Begin(true);
	ShadowPlanRecorder overflow;
	plan.Append(10);
	Check(plan.VisitReverse(0, overflow), "new render begins with an empty plan");
	for (int i = 20; i <= 24; ++i) plan.Append(i);
	Check(!plan.VisitReverse(1, overflow) && !plan.VisitReverse(0, overflow) &&
		overflow.sequence.size() == 1 && overflow.sequence[0] == 10,
		"mid-caster overflow falls back for that whole caster and the whole second pass");
	plan.Begin(false);
	plan.Append(30);
	Check(!plan.VisitReverse(0, overflow) && overflow.sequence.size() == 1,
		"disabled plan preserves the linked-list path");
	plan.Begin(true);
	plan.Append(40);
	Check(plan.VisitReverse(0, overflow) && overflow.sequence.size() == 2 &&
		overflow.sequence[1] == 40, "a later render ignores all previous entries");
}

static void CheckShadowVolumeUploadBatch()
{
	CheckWideShadowUploads();
	const TestShadowVolume volumes[] = {{2, 3}, {2, 3}, {2, 6}, {2, 3}, {2, 3}};
	TestShadowVolumeSubmitter submitter(volumes);
	rts::render::ShadowStreamPageReservation vertices;
	rts::render::ShadowStreamPageReservation indices;
	const TestShadowVolume existing = {1, 3};
	Check(submitter.Reserve(existing, vertices, indices) &&
		rts::render::CommitShadowStreamPageAppend(&submitter.vertexPage, 1,
			TestShadowVolumeSubmitter::VertexCapacity, vertices) &&
		rts::render::CommitShadowStreamPageAppend(&submitter.indexPage, 1,
			TestShadowVolumeSubmitter::IndexCapacity, indices),
		"batch setup begins from independent vertex and index tails");

	rts::render::SubmitShadowVolumeUploadBatch(volumes, 5,
		TestShadowVolumeSubmitter::VertexCapacity, TestShadowVolumeSubmitter::IndexCapacity, submitter);
	Check(submitter.MatchesEvents("UDDSUDD"),
		"independent page boundaries split ordered groups with a singleton between");
	Check(submitter.MatchesDraw(0, 1, 3) && submitter.MatchesDraw(1, 3, 6) &&
		submitter.MatchesDraw(2, 5, 0) && submitter.MatchesDraw(3, 0, 6) &&
		submitter.MatchesDraw(4, 2, 9),
		"every draw retains its original order and independent vertex and index ranges");

	TestShadowVolumeSubmitter failed(volumes);
	failed.failIndexCommit = true;
	rts::render::SubmitShadowVolumeUploadBatch(volumes, 3,
		TestShadowVolumeSubmitter::VertexCapacity, TestShadowVolumeSubmitter::IndexCapacity, failed);
	Check(failed.MatchesEvents("URSSS"),
		"a partial upload invalidates before retrying each volume in order");
	Check(failed.MatchesDraw(0, 0, 0) && failed.MatchesDraw(1, 2, 3) &&
		failed.MatchesDraw(2, 4, 6),
		"recovery discards the partial upload and draws every volume once");

	TestShadowVolumeSubmitter interrupted(volumes);
	interrupted.recoverAt = 'D';
	rts::render::SubmitShadowVolumeUploadBatch(volumes, 5,
		TestShadowVolumeSubmitter::VertexCapacity, TestShadowVolumeSubmitter::IndexCapacity, interrupted);
	CheckRetiredShadowBatch(interrupted);
	Check(interrupted.MatchesEvents("UD") && interrupted.draws.size() == 1 &&
		interrupted.vertexPage.cursor == 0 && interrupted.indexPage.cursor == 0,
		"cleanup during a grouped draw retires the rest of the group and later batches in that pass");
	interrupted.renderEpoch = interrupted.liveEpoch;
	interrupted.events.clear();
	interrupted.draws.clear();
	rts::render::SubmitShadowVolumeUploadBatch(volumes, 3,
		TestShadowVolumeSubmitter::VertexCapacity, TestShadowVolumeSubmitter::IndexCapacity, interrupted);
	Check(interrupted.MatchesEvents("UDDD") && interrupted.MatchesDraw(0, 0, 0) &&
		interrupted.MatchesDraw(1, 2, 3) && interrupted.MatchesDraw(2, 4, 6),
		"a fresh pass uploads and draws all ranges on the reacquired pages");

	TestShadowVolumeSubmitter retiredUpload(volumes);
	retiredUpload.recoverAt = 'U';
	rts::render::SubmitShadowVolumeUploadBatch(volumes, 3,
		TestShadowVolumeSubmitter::VertexCapacity, TestShadowVolumeSubmitter::IndexCapacity, retiredUpload);
	CheckRetiredShadowBatch(retiredUpload);
	Check(retiredUpload.MatchesEvents("U"),
		"retired uploads cannot invalidate or retry against replacement pages");

	TestShadowVolumeSubmitter retiredRetry(volumes);
	retiredRetry.failIndexCommit = true;
	retiredRetry.recoverAt = 'S';
	rts::render::SubmitShadowVolumeUploadBatch(volumes, 3,
		TestShadowVolumeSubmitter::VertexCapacity, TestShadowVolumeSubmitter::IndexCapacity, retiredRetry);
	CheckRetiredShadowBatch(retiredRetry);
	Check(retiredRetry.MatchesEvents("URS"),
		"cleanup during a singleton retry stops the remaining retries");
}

struct TestShadowActiveCounts
{
	int vertices, polygons;
	void SetNumActivePolygon(int count) { polygons = count; }
	void SetNumActiveVertex(int count) { vertices = count; }
};

static void CheckEmptySilhouetteTransition()
{
	using namespace rts::render;
	ShadowSilhouetteCache cache;
	const unsigned char visible[8] = {0};
	short indices[6] = {0, 1, 1, 2, 2, 0};
	cache.remember(visible, 8, indices, 0);
	TestShadowActiveCounts volume = {6, 6};
	const int empty = cache.lookup(visible, 8, indices, 6);
	Check(empty == 0 && !BeginShadowVolumeRebuild(volume, empty) &&
		!volume.vertices && !volume.polygons,
		"a cached empty silhouette must suppress the previous extruded geometry");
	Check(BeginShadowVolumeRebuild(volume, 6) && !volume.vertices && !volume.polygons,
		"a new nonempty silhouette does not publish counts before construction");
	volume.vertices = volume.polygons = 6;
	Check(!BeginShadowVolumeRebuild(volume, 0) && !volume.vertices && !volume.polygons,
		"an uncached empty silhouette must also retire a previously visible volume");
}

struct ShadowPoint
{
	float X, Y, Z;
	ShadowPoint(float x = 0, float y = 0, float z = 0) : X(x), Y(y), Z(z) {}
	ShadowPoint operator-(const ShadowPoint &b) const { return ShadowPoint(X-b.X, Y-b.Y, Z-b.Z); }
	void operator*=(float d) { X *= d; Y *= d; Z *= d; }
	void operator+=(const ShadowPoint &b) { X += b.X; Y += b.Y; Z += b.Z; }
};

struct ShadowPairVolume
{
	ShadowPoint points[8];
	int vertices, polygons;
	int GetNumActiveVertex() const { return vertices; }
	int GetNumVertex() const { return 8; }
	int GetNumActivePolygon() const { return polygons; }
	int GetNumPolygon() const { return 8; }
	ShadowPoint *GetVertex(int i) { return points + i; }
};

static void CheckRetainedShadowStrip()
{
	using namespace rts::render;
	ShadowFaceBlock blocks[ShadowSilhouetteCache::MaxFaces / 4];
	const ShadowPoint sun(1.5f, -10.0f, 4.0f);
	unsigned char expected[ShadowSilhouetteCache::MaxFaces], actual[ShadowSilhouetteCache::MaxFaces];
	for (int i = 0; i < ShadowSilhouetteCache::MaxFaces; ++i)
	{
		const ShadowPoint base(i % 7 - 2.5f, i % 5 - 10.0f, i % 11 - 4.0f);
		const ShadowPoint normal(i % 3 - 1.0f, 0.5f, -0.75f);
		const ShadowPoint v = base - sun;
		expected[i] = v.X * normal.X + v.Y * normal.Y + v.Z * normal.Z < 0.0f ? 1 : 0;
		blocks[i / 4].Set(i % 4, base, normal);
	}
	ShadowStripMask current, saved;
	for (int count = 1; count <= ShadowSilhouetteCache::MaxFaces; ++count)
	{
		current.Classify(23, blocks, count, sun);
		Check(current.Expand(actual, count) && !memcmp(actual, expected, count),
			"packed classification matches every prefix and partial lane");
	}
	// Force a grazing final face and then move it just below the plane.
	blocks[2].Set(0, sun, ShadowPoint(1, 0, 0));
	current.Classify(23, blocks, 9, sun);
	Check(current.Expand(actual, 9) && actual[8] == 0, "strict grazing comparison");
	saved.Remember(current);
	ShadowPairVolume volume;
	volume.vertices = 8;
	volume.polygons = 6;
	ShadowPoint reference[8];
	for (int i = 0; i < 8; i += 2)
	{
		reference[i] = volume.points[i] = ShadowPoint(i * 0.25f, -i * 4.0f, 1.0f);
		reference[i+1] = reference[i] - sun;
		reference[i+1] *= 0.625f;
		reference[i+1] += reference[i];
	}
	Check(saved.Reproject(current, volume, 6, sun, 0.625f) &&
		!memcmp(reference, volume.points, sizeof(reference)), "same topology reprojects only odd vertices");
	current.Classify(24, blocks, 9, sun);
	Check(!saved.Reproject(current, volume, 6, sun, 2.0f) &&
		!saved.Reproject(current, volume, 6, sun, 2.0f, true), "new adjacency rejects matching bits");
	blocks[2].Set(0, ShadowPoint(1.4999999f, -10, 4), ShadowPoint(1, 0, 0));
	current.Classify(23, blocks, 9, sun);
	Check(current.Expand(actual, 9) && actual[8] == 1 &&
		!saved.Reproject(current, volume, 6, sun, 2.0f), "single changed tail face rejects reuse");
	saved.Remember(current);
	Check(!saved.Reproject(current, volume, 0, sun, 2.0f) &&
		!saved.Reproject(current, volume, 4, sun, 2.0f), "empty and stale silhouettes reject reuse");
	volume.vertices = 7;
	Check(!saved.Reproject(current, volume, 6, sun, 2.0f) &&
		!saved.Reproject(current, volume, 6, sun, 2.0f, true), "partial vertex pair rejects reuse");
	volume.vertices = 8;
	saved.Invalidate();
	Check(!saved.Reproject(current, volume, 6, sun, 2.0f) &&
		!memcmp(reference, volume.points, sizeof(reference)), "failed proofs never modify geometry");
}

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
struct ShadowStripWindow
{
	ShadowPoint points[69]; // Leading and trailing sentinels at each 4-byte alignment.
	int offset, vertices;
	int GetNumActiveVertex() const { return vertices; }
	int GetNumVertex() const { return 64; }
	int GetNumActivePolygon() const { return 6; }
	int GetNumPolygon() const { return 6; }
	ShadowPoint *GetVertex(int i) { return points + offset + i; }
};

static void CheckPackedShadowStrip()
{
	using namespace rts::render;
	ShadowFaceBlock block;
	for (int i = 0; i < 4; ++i) block.Set(i, ShadowPoint(), ShadowPoint(0, 0, 1));
	ShadowStripMask saved, current;
	current.Classify(17, &block, 4, ShadowPoint(1, 2, 3));
	saved.Remember(current);
	const unsigned int initial = _mm_getcsr();
	const unsigned int control = (initial | _MM_MASK_MASK) & ~(_MM_ROUND_MASK | _MM_EXCEPT_MASK);
	const unsigned int poison = 0x7f800001U;
	const unsigned int inputs[] = {0x80000000U, 1U, 0x7f7fffffU, 0x7f800000U, 0x7fc01234U, poison};
	for (int alignment = 1; alignment <= 4; ++alignment)
	for (int pairs = 1; pairs <= 32; ++pairs)
	{
		ShadowStripWindow reference, packed;
		reference.offset = alignment;
		reference.vertices = pairs * 2;
		for (int i = 0; i < reference.vertices; i += 2)
		{
			ShadowPoint *p = reference.GetVertex(i);
			p[0] = ShadowPoint(0.125f * i, -2.25f * i, i + 0.5f);
			memcpy(&p[1].X, &poison, sizeof(poison));
		}
		ShadowPoint light(17.125f, -5.25f, 0.0f);
		float distance = 0.712345f;
		const int sample = pairs % 8;
		if (sample < 6)
			memcpy(&reference.GetVertex(reference.vertices - 2)->Z, inputs + sample, sizeof(float));
		else if (sample == 6) memcpy(&distance, &poison, sizeof(float));
		else memcpy(&light.Y, &poison, sizeof(float));
		packed = reference;
		const unsigned int mode = (control ^ ((pairs & 8) ? _MM_FLUSH_ZERO_MASK : 0)) |
			((alignment - 1) << 13) | _MM_EXCEPT_DIV_ZERO;
		_mm_setcsr(mode);
		const bool original = saved.Reproject(current, reference, 6, light, distance);
		const unsigned int originalStatus = _mm_getcsr();
		_mm_setcsr(mode);
		const bool projected = saved.Reproject(current, packed, 6, light, distance, true);
		const unsigned int packedStatus = _mm_getcsr();
		_mm_setcsr(initial);
		Check(original && projected && !memcmp(reference.points, packed.points, sizeof(packed.points)),
			"packed tips match scalar bytes, including the final pair, bases and guards");
		Check(originalStatus == packedStatus, "packed tips preserve scalar MXCSR status and controls");
	}
}
#endif

static void CheckOrderedSilhouettes()
{
	using rts::render::ShadowSilhouetteCache;
	ShadowSilhouetteCache cache;
	unsigned char lit[ShadowSilhouetteCache::MaxFaces] = {0};
	short edges[] = {5, 1, 9, 5, 1, 9};
	short out[6] = {0};
	const int faces = ShadowSilhouetteCache::MaxFaces;
	Check(cache.lookup(lit, faces, out, 6) == -1, "an uncached face mask requires a neighbor walk");
	cache.remember(lit, faces, edges, 6);
	edges[0] = 99;
	Check(cache.lookup(lit, faces, out, 6) == 6 && out[0] == 5 && out[5] == 9,
		"strip builder reordering cannot change retained edge order");
	Check(cache.lookup(lit, faces, out, 5) == -1 && cache.lookup(lit, faces - 1, out, 6) == -1,
		"both capacity and the complete face count must match");
	for (int i = 0; i < faces; ++i)
	{
		lit[i] = 1;
		Check(cache.lookup(lit, faces, out, 6) == -1,
			"changing any one face rejects the old silhouette");
		lit[i] = 0;
	}
	lit[0] = 1;
	cache.remember(lit, faces, edges, 0);
	Check(cache.lookup(lit, faces, out, 6) == 0, "an empty edge list is a valid hit");
	lit[0] = 0;
	out[0] = -1;
	Check(cache.lookup(lit, faces, out, 6) == 6 && out[0] == 5,
		"interleaved casters get independent copies of the original edge list");
	for (int key = 0; key < ShadowSilhouetteCache::Slots; ++key)
	{
		lit[key + 1] = 1;
		cache.remember(lit, faces, edges, 6);
	}
	memset(lit, 0, sizeof(lit));
	Check(cache.lookup(lit, faces, out, 6) == -1, "evicted poses use the original traversal");
}

struct StaticDraw
{
	const void *transform;
	unsigned int vertexStart, vertexCount, indexStart, indexCount;
};

static void CheckStaticShadowRuns()
{
	int ibA = 0, ibB = 0, transformA = 0, transformB = 0;
	rts::StaticShadowRun<StaticDraw, 2> run;
	const StaticDraw a = { &transformA, 100, 12, 200, 9 };
	const StaticDraw b = { &transformB, 87, 13, 0, 6 };
	Check(run.append(&ibA, a, 112, 209), "static slot may end at both buffer limits");
	Check(!run.append(&ibB, b, 112, 209), "new index buffer ends the static run");
	StaticDraw overlap = b;
	++overlap.vertexStart;
	Check(!run.append(&ibA, overlap, 112, 209), "one overlapping vertex requires a new palette");
	Check(run.append(&ibA, b, 112, 209), "reverse-order adjacent vertices with sparse index slots");
	const StaticDraw c = { &transformB, 0, 8, 32, 6 };
	Check(!run.append(&ibA, c, 112, 209), "static palette capacity ends a run");
	Check(run.count == 2 && run.draws[0].transform == &transformA && run.draws[1].transform == &transformB &&
		run.draws[0].vertexStart == 100 && run.draws[1].vertexStart == 87 &&
		run.draws[0].indexStart == 200 && run.draws[1].indexStart == 0,
		"rejections preserve the submitted prefix in original stencil order");

	rts::StaticShadowRun<StaticDraw, 32> limits;
	Check(!limits.append(0, a, 112, 209) && !limits.append(&ibA, a, 111, 209) &&
		!limits.append(&ibA, a, 112, 208), "missing or undersized static buffers rejected");
	StaticDraw bad = a;
	bad.transform = 0;
	Check(!limits.append(&ibA, bad, 112, 209), "missing transform rejected");
	bad = a;
	bad.indexCount = 8;
	Check(!limits.append(&ibA, bad, 112, 209), "incomplete triangles rejected");
	bad.indexCount = 0;
	Check(!limits.append(&ibA, bad, 112, 209), "empty index range rejected");
	bad = a;
	bad.vertexCount = 0;
	Check(!limits.append(&ibA, bad, 112, 209), "empty vertex range rejected");
	bad.vertexCount = ~0U;
	Check(!limits.append(&ibA, bad, ~0U, ~0U), "vertex count cannot wrap");
	bad = a;
	bad.indexCount = ~0U;
	Check(!limits.append(&ibA, bad, ~0U, ~0U), "index count cannot wrap");
	bad = a;
	bad.indexStart = 49144;
	Check(!limits.append(&ibA, bad, ~0U, ~0U), "native index bound applies even on a larger buffer");
	bad = a;
	bad.vertexStart = 16373;
	Check(!limits.append(&ibA, bad, ~0U, ~0U), "native vertex bound applies even on a larger buffer");
	const StaticDraw full = { &transformA, 16372, 12, 0, 49152 };
	Check(limits.append(&ibB, full, 16384, 49152) &&
		!limits.append(&ibB, c, 16384, 49152) && limits.count == 1,
		"native limits inclusive, packed index budget cannot be exceeded");
}

int main()
{
	CheckStaticShadowRuns();
	CheckEmptySilhouetteTransition();
	CheckRetainedShadowStrip();
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	CheckPackedShadowStrip();
#endif
	CheckOrderedSilhouettes();
	CheckShadowVolumePassPlan();
	CheckShadowVolumeUploadBatch();
	int geometryA = 0, geometryB = 0;
	float transformA[12]={0};
	int vertexBufferA = 0, vertexBufferB = 0;
	int indexBufferA = 0, indexBufferB = 0;
	const rts::render::ShadowSecondPassUploadReuseQuery base = Query(
		7, 3, 5, &geometryA, transformA, &vertexBufferA, &indexBufferA);
	rts::render::ShadowSecondPassUploadReuseRecord record;

	Check(!rts::render::CanReuseShadowSecondPassUpload(record, base),
		"an unrecorded range is never reusable");
	Record(&record, base);
	Check(rts::render::CanReuseShadowSecondPassUpload(record, base),
		"same-render ranges in unchanged generations remain reusable");

	rts::render::ShadowSecondPassUploadReuseQuery changed = base;
	changed.renderEpoch++;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"a new render epoch rejects cross-frame reuse");
	changed = base;
	changed.vertexDiscardGeneration++;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"a vertex DISCARD rejects stale vertex ranges");
	changed = base;
	changed.indexDiscardGeneration++;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"an index DISCARD rejects stale index ranges");
	changed = base;
	changed.geometry = &geometryB;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"changed geometry identity rejects reuse");
	changed = base;
	changed.transform[11] = 1;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"changed transform value at the same address rejects reuse");
	changed = base;
	changed.vertexBuffer = &vertexBufferB;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"changed vertex-buffer identity rejects reuse");
	changed = base;
	changed.indexBuffer = &indexBufferB;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"changed index-buffer identity rejects reuse");
	changed = base;
	changed.vertexCount++;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"changed vertex count rejects reuse");
	changed = base;
	changed.indexCount++;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"changed index count rejects reuse");

	changed = base;
	changed.vertexCapacity = 300;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"a vertex range beyond capacity rejects reuse");
	changed = base;
	changed.indexCapacity = 800;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"an index range beyond capacity rejects reuse");
	changed = base;
	changed.vertexCursor = 300;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"a vertex range beyond the current cursor rejects reuse");
	changed = base;
	changed.indexCursor = 800;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"an index range beyond the current cursor rejects reuse");
	changed = base;
	changed.vertexCursor = 0xffffffffU;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"an invalid vertex cursor rejects reuse");
	changed = base;
	changed.indexCursor = 0xffffffffU;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"an invalid index cursor rejects reuse");

	// NO_OVERWRITE appends at later cursors in the same generation, so the
	// already-recorded range remains valid.
	changed = base;
	changed.vertexCursor = 640;
	changed.indexCursor = 1920;
	Check(rts::render::CanReuseShadowSecondPassUpload(record, changed),
		"NO_OVERWRITE appends preserve earlier recorded ranges");

	// The transform snapshot owns its values; changing the original storage
	// after recording must not silently change the proof.
	transformA[0]=2;
	changed=Query(7,3,5,&geometryA,transformA,&vertexBufferA,&indexBufferA);
	Check(!rts::render::CanReuseShadowSecondPassUpload(record,changed), "same-address matrix mutation rejects reuse");
	changed=base; changed.geometryRevision++;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record,changed), "same-size pose or light-derived geometry mutation rejects reuse");
	changed=base; changed.secondPassFrozen=false;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record,changed), "first-pass or resumed mutation cannot reuse");
	changed=base; changed.task=&geometryB;
	Check(!rts::render::CanReuseShadowSecondPassUpload(record,changed), "another task cannot borrow the proof");

	// Hand-authored allocation history: first global pass visits A1,A2,B1,B2.
	// The second global pass visits B1,B2,A1,A2, with static passes between.
	// Only B2 remains after the last VB wrap. Uploading the B1 miss can wrap
	// again BEFORE B2 is visited. A final-generation suffix is not a hit guarantee.
	rts::render::ShadowSecondPassUploadReuseRecord b2;
	changed=base; changed.vertexDiscardGeneration=9; changed.vertexCount=2;
	changed.indexCount=6; changed.vertexCapacity=4; changed.indexCapacity=12;
	changed.vertexCursor=2; changed.indexCursor=6;
	rts::render::RecordShadowSecondPassUpload(&b2,changed,0,0);
	Check(rts::render::CanReuseShadowSecondPassUpload(b2,changed), "tail survives at the global pass boundary");
	changed.vertexDiscardGeneration=10; changed.vertexCursor=3;
	Check(rts::render::ShadowSecondPassUploadReuseReason(b2,changed)==rts::render::ShadowReuseVertexDiscarded,
		"earlier second-pass fallback DISCARD invalidates the unvisited tail");
	changed.vertexDiscardGeneration=9; changed.indexDiscardGeneration++;
	Check(rts::render::ShadowSecondPassUploadReuseReason(b2,changed)==rts::render::ShadowReuseIndexDiscarded,
		"IB-only wrap independently invalidates the tail");
	changed=base; changed.vertexCount=16384; changed.indexCount=49152;
	changed.vertexCapacity=changed.vertexCursor=16384;
	changed.indexCapacity=changed.indexCursor=49152;
	rts::render::RecordShadowSecondPassUpload(&b2,changed,0,0);
	Check(rts::render::CanReuseShadowSecondPassUpload(b2,changed), "exact bounded arena capacity is reusable");
	changed.vertexCount=16385;
	rts::render::RecordShadowSecondPassUpload(&b2,changed,0,0);
	Check(!rts::render::CanReuseShadowSecondPassUpload(b2,changed), "oversized vertex upload cannot authorize reuse");
	changed=base; changed.indexCount=49153; changed.indexCapacity=49152;
	rts::render::RecordShadowSecondPassUpload(&b2,changed,0,0);
	Check(!rts::render::CanReuseShadowSecondPassUpload(b2,changed), "oversized index upload cannot authorize reuse");

	// Four-page history: a draw recorded on VB page 0 and IB page 2 remains
	// reusable after the writer switches to other pages. The query must bind
	// the actual recorded owners rather than whichever pages are currently active.
	int vertexOwners[4], indexOwners[4];
	rts::render::ShadowStreamPageState vertexPages[4], indexPages[4];
	for (unsigned int i=0; i<4; ++i)
	{
		vertexOwners[i]=static_cast<int>(i);
		indexOwners[i]=static_cast<int>(i+10);
		rts::render::InitializeShadowStreamPageState(&vertexPages[i], &vertexOwners[i]);
		rts::render::InitializeShadowStreamPageState(&indexPages[i], &indexOwners[i]);
	}
	rts::render::ShadowStreamPageReservation reservation;
	Check(rts::render::ReserveShadowStreamPageAppend(vertexPages,4,-1,20,4,2,1,&reservation) &&
		reservation.pageIndex==0 && reservation.discard && reservation.start==0,
		"the first append claims the first owner with a DISCARD");
	Check(rts::render::CommitShadowStreamPageAppend(vertexPages,4,4,reservation),
		"a successful first upload commits its page range");
	Check(rts::render::ReserveShadowStreamPageAppend(indexPages,4,-1,20,4,4,1,&reservation) &&
		reservation.pageIndex==0 && reservation.discard &&
		rts::render::CommitShadowStreamPageAppend(indexPages,4,4,reservation),
		"the independent index stream owns its own page cursor");
	Check(rts::render::ReserveShadowStreamPageAppend(indexPages,4,0,20,4,4,2,&reservation) &&
		reservation.pageIndex==1 && reservation.discard &&
		rts::render::CommitShadowStreamPageAppend(indexPages,4,4,reservation),
		"the index stream switches to an untouched owner before eviction");
	Check(rts::render::ReserveShadowStreamPageAppend(indexPages,4,1,20,4,2,3,&reservation) &&
		reservation.pageIndex==2 && reservation.discard &&
		rts::render::CommitShadowStreamPageAppend(indexPages,4,4,reservation),
		"independent cursors can place a draw on a different index page");
	rts::render::ShadowSecondPassUploadReuseRecord pageRecord;
	rts::render::ShadowSecondPassUploadReuseQuery pageQuery=PageQuery(20,
		&geometryA,transformA,vertexPages[0],indexPages[2],4);
	rts::render::RecordShadowSecondPassUpload(&pageRecord,pageQuery,0,0);

	Check(rts::render::ReserveShadowStreamPageAppend(vertexPages,4,0,20,4,2,2,&reservation) &&
		!reservation.discard && reservation.pageIndex==0 &&
		rts::render::CommitShadowStreamPageAppend(vertexPages,4,4,reservation),
		"a page with safe tail space appends without invalidating old ranges");
	Check(rts::render::ReserveShadowStreamPageAppend(vertexPages,4,0,20,4,1,3,&reservation) &&
		reservation.pageIndex==1 && reservation.discard &&
		rts::render::CommitShadowStreamPageAppend(vertexPages,4,4,reservation),
		"a full writer switches to the next unused vertex page");
	Check(rts::render::ReserveShadowStreamPageAppend(vertexPages,4,1,20,4,3,4,&reservation) &&
		!reservation.discard &&
		rts::render::CommitShadowStreamPageAppend(vertexPages,4,4,reservation),
		"the switched vertex page keeps its independent append cursor");
	Check(rts::render::ReserveShadowStreamPageAppend(vertexPages,4,1,20,4,4,5,&reservation) &&
		reservation.pageIndex==2 && reservation.discard &&
		rts::render::CommitShadowStreamPageAppend(vertexPages,4,4,reservation),
		"the third vertex page is used before any live page is evicted");
	Check(rts::render::ReserveShadowStreamPageAppend(vertexPages,4,2,20,4,4,6,&reservation) &&
		reservation.pageIndex==3 && reservation.discard &&
		rts::render::CommitShadowStreamPageAppend(vertexPages,4,4,reservation),
		"the fourth vertex page is used before the pool cycles");
	pageQuery=PageQuery(20,&geometryA,transformA,vertexPages[0],indexPages[2],4);
	Check(rts::render::CanReuseShadowSecondPassUpload(pageRecord,pageQuery),
		"second-pass proof rebinds to its recorded VB and IB owners after page switching");
	Check(rts::render::ReserveShadowStreamPageAppend(vertexPages,4,3,20,4,1,7,&reservation) &&
		reservation.pageIndex==0 && reservation.discard &&
		rts::render::CommitShadowStreamPageAppend(vertexPages,4,4,reservation),
		"a full pool evicts the deterministic least-recently-used vertex page");
	pageQuery=PageQuery(20,&geometryA,transformA,vertexPages[0],indexPages[2],4);
	Check(rts::render::ShadowSecondPassUploadReuseReason(pageRecord,pageQuery)==
		rts::render::ShadowReuseVertexDiscarded,
		"evicting a recorded VB page invalidates that proof by generation");

	// Index-only eviction must not be hidden by a VB generation change.
	rts::render::ShadowSecondPassUploadReuseRecord indexRecord;
	rts::render::ShadowSecondPassUploadReuseQuery indexQuery=PageQuery(20,
		&geometryA,transformA,vertexPages[0],indexPages[0],4);
	rts::render::RecordShadowSecondPassUpload(&indexRecord,indexQuery,0,0);
	Check(rts::render::ReserveShadowStreamPageAppend(indexPages,4,2,20,4,2,4,&reservation) &&
		!reservation.discard && rts::render::CommitShadowStreamPageAppend(indexPages,4,4,reservation),
		"the index stream can append on its own selected page");
	Check(rts::render::ReserveShadowStreamPageAppend(indexPages,4,2,20,4,4,5,&reservation) &&
		reservation.pageIndex==3 && reservation.discard &&
		rts::render::CommitShadowStreamPageAppend(indexPages,4,4,reservation),
		"the fourth index page is used before eviction");
	Check(rts::render::ReserveShadowStreamPageAppend(indexPages,4,3,20,4,1,6,&reservation) &&
		reservation.pageIndex==0 && reservation.discard &&
		rts::render::CommitShadowStreamPageAppend(indexPages,4,4,reservation),
		"index-page eviction advances only the selected index generation");
	indexQuery=PageQuery(20,&geometryA,transformA,vertexPages[0],indexPages[0],4);
	Check(rts::render::ShadowSecondPassUploadReuseReason(indexRecord,indexQuery)==
		rts::render::ShadowReuseIndexDiscarded,
		"an IB-only discard independently invalidates the stored index range");

	// A fail-closed reset invalidates every page proof; the next ordinary
	// upload still obtains a page through the normal discard/fallback route.
	rts::render::InvalidateShadowStreamPageState(&vertexPages[0]);
	pageQuery=PageQuery(20,&geometryA,transformA,vertexPages[0],indexPages[2],4);
	Check(rts::render::ShadowSecondPassUploadReuseReason(pageRecord,pageQuery)==
		rts::render::ShadowReuseVertexDiscarded,
		"failure invalidation suppresses stale hits until recovery uploads");
	Check(rts::render::ReserveShadowStreamPageAppend(vertexPages,4,-1,20,4,1,8,&reservation) &&
		reservation.pageIndex==0 && reservation.discard &&
		rts::render::CommitShadowStreamPageAppend(vertexPages,4,4,reservation),
		"the fallback recovery write starts at offset zero with a DISCARD");
	pageQuery=PageQuery(21,&geometryA,transformA,vertexPages[0],indexPages[2],4);
	Check(rts::render::ShadowSecondPassUploadReuseReason(pageRecord,pageQuery)==
		rts::render::ShadowReuseMissingProof,
		"a new render epoch rejects the prior page lifetime");

	// Capacity and count are validated before reservation; no 16-bit API may
	// be asked to represent a larger page or wrapped append range.
	rts::render::ShadowStreamPageReservation invalidReservation;
	Check(!rts::render::ReserveShadowStreamPageAppend(vertexPages,4,0,20,65536U,1,9,
		&invalidReservation) && !invalidReservation.valid,
		"a page larger than the unsigned-short API range is rejected");
	Check(!rts::render::ReserveShadowStreamPageAppend(vertexPages,4,0,20,4,5,9,
		&invalidReservation) && !invalidReservation.valid,
		"an append larger than one page cannot wrap or reserve a range");
	enum { PoolSize = rts::render::ShadowStreamPageMaximumCount };
	int poolOwners[PoolSize];
	rts::render::ShadowStreamPageState pool[PoolSize];
	rts::render::ShadowStreamPageReservation append;
	for (unsigned int slot=0; slot<PoolSize; ++slot)
	{
		rts::render::InitializeShadowStreamPageState(&pool[slot],&poolOwners[slot]);
		Check(rts::render::ReserveShadowStreamPageAppend(pool,PoolSize,-1,20,4,4,slot+1,&append) &&
			append.discard && append.pageIndex==slot &&
			rts::render::CommitShadowStreamPageAppend(pool,PoolSize,4,append),
			"every configured page fills before the first eviction");
	}
	Check(rts::render::ReserveShadowStreamPageAppend(pool,PoolSize,-1,20,4,1,PoolSize+1,&append) &&
		append.discard && append.pageIndex==0 && pool[0].discardGeneration==2 &&
		rts::render::CommitShadowStreamPageAppend(pool,PoolSize,4,append) &&
		pool[0].discardGeneration==3 && pool[PoolSize-1].discardGeneration==2,
		"overflow discards only the oldest page at the configured limit");
	Check(!rts::render::ReserveShadowStreamPageAppend(pool,PoolSize+1,0,20,4,1,PoolSize+2,
		&invalidReservation) && !invalidReservation.valid,
		"page count is bounded by the fixed owner array");

	// A resource release followed by acquisition changes the owner identity,
	// even if the slot number is reused.
	int replacementVertexOwner=99;
	rts::render::ReleaseShadowStreamPageState(&vertexPages[0]);
	rts::render::InitializeShadowStreamPageState(&vertexPages[0],&replacementVertexOwner);
	pageQuery=PageQuery(20,&geometryA,transformA,vertexPages[0],indexPages[2],4);
	Check(rts::render::ShadowSecondPassUploadReuseReason(pageRecord,pageQuery)==
		rts::render::ShadowReuseMissingProof,
		"reacquired page slots cannot borrow proofs from released buffer owners");

	// Rejected policy operations must leave all page-state fields untouched.
	int rejectionOwners[4];
	rts::render::ShadowStreamPageState rejectionPages[4];
	rts::render::ShadowStreamPageState beforeRejectedOperation[4];
	for (unsigned int i=0; i<4; ++i)
	{
		rejectionOwners[i]=static_cast<int>(i+20);
		rts::render::InitializeShadowStreamPageState(&rejectionPages[i],
			&rejectionOwners[i]);
	}
	rts::render::ShadowStreamPageReservation setupReservation;
	Check(rts::render::ReserveShadowStreamPageAppend(rejectionPages,4,0,31,4,2,1,
		&setupReservation) &&
		rts::render::CommitShadowStreamPageAppend(rejectionPages,4,4,setupReservation),
		"rejected-operation checks start from a committed live page");

	for (unsigned int i=0; i<4; ++i)
		beforeRejectedOperation[i]=rejectionPages[i];
	rts::render::ShadowStreamPageReservation failedReservation;
	Check(!rts::render::ReserveShadowStreamPageAppend(rejectionPages,4,0,31,4,5,2,
		&failedReservation) && !failedReservation.valid,
		"an oversized append reservation is rejected before selecting a page");
	Check(SameShadowPageArrayFields(rejectionPages,beforeRejectedOperation,4),
		"failed reservation preserves every owner's identity, epoch, generation, cursor, LRU stamp and used flag");

	rts::render::ShadowStreamPageReservation validReservation;
	Check(rts::render::ReserveShadowStreamPageAppend(rejectionPages,4,0,31,4,1,3,
		&validReservation) && !validReservation.discard,
		"invalid-commit checks obtain a live tail reservation");
	for (unsigned int i=0; i<4; ++i)
		beforeRejectedOperation[i]=rejectionPages[i];
	rts::render::ShadowStreamPageReservation invalidPageCommit=validReservation;
	invalidPageCommit.pageIndex=rts::render::ShadowStreamPageMaximumCount;
	Check(!rts::render::CommitShadowStreamPageAppend(rejectionPages,4,4,invalidPageCommit),
		"commit rejects a page index outside the owner array");
	Check(SameShadowPageArrayFields(rejectionPages,beforeRejectedOperation,4),
		"out-of-range page commit leaves all page-state fields unchanged");

	rts::render::ShadowStreamPageReservation invalidRangeCommit=validReservation;
	invalidRangeCommit.start=4;
	invalidRangeCommit.appendCount=1;
	Check(!rts::render::CommitShadowStreamPageAppend(rejectionPages,4,4,invalidRangeCommit),
		"commit rejects a range extending beyond page capacity");
	Check(SameShadowPageArrayFields(rejectionPages,beforeRejectedOperation,4),
		"out-of-capacity commit leaves all page-state fields unchanged");

	rts::render::ShadowStreamPageReservation staleCursorCommit;
	rts::render::ShadowStreamPageReservation winningCommit;
	Check(rts::render::ReserveShadowStreamPageAppend(rejectionPages,4,0,31,4,1,4,
		&staleCursorCommit) &&
		rts::render::ReserveShadowStreamPageAppend(rejectionPages,4,0,31,4,1,5,
			&winningCommit) &&
		rts::render::CommitShadowStreamPageAppend(rejectionPages,4,4,winningCommit),
		"a second valid commit advances the page beyond an earlier reservation");
	for (unsigned int i=0; i<4; ++i)
		beforeRejectedOperation[i]=rejectionPages[i];
	Check(!rts::render::CommitShadowStreamPageAppend(rejectionPages,4,4,staleCursorCommit),
		"commit rejects a reservation made stale by a newer cursor commit");
	Check(SameShadowPageArrayFields(rejectionPages,beforeRejectedOperation,4),
		"stale cursor commit preserves the winning page state field by field");

	rts::render::ShadowStreamPageReservation staleEpochCommit;
	Check(rts::render::ReserveShadowStreamPageAppend(rejectionPages,4,0,31,4,1,6,
		&staleEpochCommit),
		"epoch-staleness check obtains a live reservation");
	rts::render::InvalidateShadowStreamPageState(&rejectionPages[0]);
	for (unsigned int i=0; i<4; ++i)
		beforeRejectedOperation[i]=rejectionPages[i];
	Check(!rts::render::CommitShadowStreamPageAppend(rejectionPages,4,4,staleEpochCommit),
		"commit rejects a reservation after page invalidation");
	Check(SameShadowPageArrayFields(rejectionPages,beforeRejectedOperation,4),
		"stale epoch commit preserves the invalidated page and every peer field by field");

	record.invalidate();
	Check(!rts::render::CanReuseShadowSecondPassUpload(record, base),
		"failed uploads invalidate reuse eligibility");

	if (!failures)
		printf("shadow second-pass upload reuse policy contracts passed\n");
	return failures ? 1 : 0;
}
