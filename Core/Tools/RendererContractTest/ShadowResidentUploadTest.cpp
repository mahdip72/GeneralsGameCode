/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/

#include "Renderer/ShadowResidentUpload.h"
#include "Renderer/ShadowVolumeUploadBatch.h"
#include <cstdio>
#include <cstdlib>

using namespace rts::render;
namespace
{
void Check(bool ok, const char *message)
{
	if (!ok)
	{
		std::fprintf(stderr, "%s\n", message);
		std::exit(1);
	}
}

enum { Discard = 1, NoOverwrite = 2 };
using Cache = ShadowResidentUpload<Discard, NoOverwrite>;
static Cache cache;
static_assert(sizeof(Cache) <= 256 * 1024);

struct Volume
{
	unsigned int vertexCount = 2, indexCount = 3;
	unsigned int vertices[4] = {11, 22, 33, 44};
	unsigned short indices[6] = {0, 1, 0, 0, 1, 0};
	const void *VertexData() const { return vertices; }
	const void *IndexData() const { return indices; }
};

struct Buffer
{
	GpuHandle handle;
	unsigned char image[128] = {};
	unsigned int generation = 0, epoch = 0, discarded = 0;
	size_t written = 0;
	bool locked = false, hole = false, failLock = false, failUnlock = false;
	bool *retireOnLock = nullptr, *retireOnUnlock = nullptr;

	unsigned int Get_Generation() const { return generation; }
	const unsigned char *Peek_Dynamic_Prefix(unsigned int stride, unsigned int count,
		GpuHandle *id) const
	{
		if (locked || hole || count * stride > written) return nullptr;
		*id = handle;
		return image;
	}
	bool Lock_Buffer_For_Full_Overwrite(size_t start, size_t bytes, int mode, void **data)
	{
		if (failLock) return false;
		Check(!locked && start + bytes <= sizeof(image), "out-of-bounds lock");
		if (mode == Discard)
		{
			Check(start == 0, "DISCARD must start at zero");
			discarded = epoch;
			hole = false;
			std::memset(image, 0xcd, sizeof(image)); // Poison even the old CPU image.
		}
		else
			Check(mode == NoOverwrite && discarded == epoch && start == written,
				"NO_OVERWRITE into a previous or live frame");
		written = start + bytes;
		locked = true;
		*data = image + start;
		if (retireOnLock) *retireOnLock = false;
		return true;
	}
	bool Unlock_Buffer()
	{
		Check(locked, "unmatched unlock");
		locked = false;
		++generation;
		if (retireOnUnlock) *retireOnUnlock = false;
		return !failUnlock;
	}
};

struct Fixture
{
	Buffer vb[2], ib[2];
	ShadowStreamPageState vp[2], ip[2];
	unsigned char expectedV[2][128] = {}, expectedI[2][128] = {};
	unsigned int epoch = 0, sequence = 0;
	bool current = true;
	Cache::Result result;

	Fixture()
	{
		cache.Clear();
		for (unsigned int i = 0; i < 2; ++i)
		{
			vb[i].handle = GpuHandle(i, 1);
			ib[i].handle = GpuHandle(i + 2, 2);
			InitializeShadowStreamPageState(&vp[i], &vb[i]);
			InitializeShadowStreamPageState(&ip[i], &ib[i]);
		}
	}
	void Begin()
	{
		cache.Begin();
		++epoch;
		for (unsigned int i = 0; i < 2; ++i)
			vb[i].epoch = ib[i].epoch = epoch;
	}

	bool Submit(const Volume *items, unsigned int count = 1, bool second = false)
	{
		unsigned int nv = 0, ni = 0;
		for (unsigned int i = 0; i < count; ++i)
		{
			nv += items[i].vertexCount;
			ni += items[i].indexCount;
		}
		++sequence;
		ShadowStreamPageReservation v, j;
		Check(ReserveShadowStreamPageAppend(vp, 2, -1, epoch, 12, nv, sequence, &v) &&
			ReserveShadowStreamPageAppend(ip, 2, -1, epoch, 15, ni, sequence, &j), "reservation failed");
		return Upload(items, count, v, j, second);
	}

	bool Upload(const Volume *items, unsigned int count, const ShadowStreamPageReservation &v,
		const ShadowStreamPageReservation &j, bool second = false)
	{
		auto &a = vb[v.pageIndex];
		auto &b = ib[j.pageIndex];
		const Cache::Stream<Buffer> vs = {a, vp, v, 12, 4}, is = {b, ip, j, 15, 2};
		const unsigned int beforeV = a.generation, beforeI = b.generation;
		if (!cache.Submit(vs, is, 2, items, count, second, [&]() { return current; }, result))
			return false;
		Check((result.reused && beforeV == a.generation && beforeI == b.generation && !result.bytes) ||
			(!result.reused && beforeV + 1 == a.generation && beforeI + 1 == b.generation),
			"only both streams together may skip their upload");
		// Differential reference always uploads in order, with freshly
		// allocated storage at each logical discard, preserving append tails.
		auto *x = expectedV[v.pageIndex], *y = expectedI[j.pageIndex];
		unsigned int vx = v.start * 4, ix = j.start * 2;
		for (unsigned int i = 0; i < count; ++i)
		{
			std::memcpy(x + vx, items[i].VertexData(), items[i].vertexCount * 4);
			std::memcpy(y + ix, items[i].IndexData(), items[i].indexCount * 2);
			vx += items[i].vertexCount * 4;
			ix += items[i].indexCount * 2;
		}
		Check(vp[v.pageIndex].cursor * 4 == vx && ip[j.pageIndex].cursor * 2 == ix &&
			std::memcmp(x, a.image, vx) == 0 && std::memcmp(y, b.image, ix) == 0,
			"committed bytes or live offsets differ from fresh upload");
		return true;
	}
};

void TestStableAndChanged()
{
	Fixture f;
	Volume pair[2];
	pair[1].vertices[1] = 88;
	f.Begin();
	Check(f.Submit(pair, 2) && !f.result.reused && f.Submit(pair, 2), "seed two groups");
	f.Begin();
	Check(f.Submit(pair, 2) && f.result.reused && f.Submit(pair, 2) && f.result.reused,
		"retain both exact groups");
	f.Begin();
	Check(f.Submit(pair, 2) && f.result.reused, "prefix reuse");
	const unsigned int generation = f.vp[0].discardGeneration;
	pair[1].indices[2] = 1;
	Check(f.Submit(pair, 2) && !f.result.reused && f.result.bytes == 56 &&
		f.result.vertexDiscard && f.result.indexDiscard && f.vp[0].discardGeneration == generation,
		"index-only mismatch reconstructs the live prefix with stable logical generation");
	f.Begin();
	Check(f.Submit(pair, 2) && !f.result.reused, "changed index in first group");
	f.Begin();
	pair[1].vertices[1] = 99;
	Check(f.Submit(pair, 2) && !f.result.reused, "last vertex mismatch");
	f.Begin();
	Volume reversed[] = {pair[1], pair[0]};
	Check(f.Submit(reversed, 2) && !f.result.reused, "ordered volume change");
	f.Begin();
	Check(f.Submit(reversed, 2) && f.result.reused &&
		f.Submit(pair, 1, true) && !f.result.reused && f.result.bytes == 42,
		"second-pass miss must preserve the first-pass prefix");
}

void TestProof()
{
	Fixture f;
	Volume pair[2];
	f.Begin();
	Check(f.Submit(pair, 2), "seed shape");
	f.Begin();
	// The concatenated bytes are identical, only the per-volume counts change.
	pair[0].vertexCount = 1;
	pair[1].vertexCount = 3;
	pair[1].vertices[0] = 22;
	pair[1].vertices[1] = 11;
	pair[1].vertices[2] = 22;
	Check(f.Submit(pair, 2) && !f.result.reused, "count boundaries");
	f.Begin();
	f.vb[0].handle = GpuHandle(0, 10);
	Check(f.Submit(pair, 2) && !f.result.reused, "same address, new handle");
	f.Begin();
	AdvanceShadowStreamPageGeneration(&f.ip[0].discardGeneration);
	Check(f.Submit(pair, 2) && !f.result.reused, "new index discard generation");
	f.Begin();
	f.ib[0].hole = true;
	Check(f.Submit(pair, 2) && !f.result.reused, "missing initialized range");
	f.Begin();
	f.Begin();
	Check(f.Submit(pair, 2) && !f.result.reused, "cannot span skipped epoch");
	f.Begin();
	cache.Clear();
	Check(f.Submit(pair, 2) && !f.result.reused, "explicit release clears proofs");
}

void TestFailures()
{
	Volume v;
	for (int mode = 0; mode < 6; ++mode)
	{
		Fixture f;
		f.Begin();
		Check(f.Submit(&v), "seed failure case");
		f.Begin();
		Check(f.Submit(&v) && f.result.reused, "reuse before failure");
		if (mode == 0) f.ib[0].failLock = true;
		if (mode == 1) f.ib[0].failUnlock = true;
		if (mode == 2) f.vb[0].retireOnUnlock = &f.current;
		if (mode == 3) f.vb[0].hole = true;
		if (mode == 4) f.ib[0].handle = GpuHandle(2, 99);
		if (mode == 5) AdvanceShadowStreamPageGeneration(&f.vp[0].discardGeneration);
		Check(!f.Submit(&v) && f.vp[0].cursor == 2 && f.ip[0].cursor == 3 &&
			!f.vb[0].locked && !f.ib[0].locked, "failed upload published a range");
	}
}

// Exercise the actual batch retry loop and second-pass range policy together.
// A prefix has already drawn when the next two-volume group is attempted.
struct Batch : Fixture
{
	Volume items[3];
	ShadowSecondPassUploadReuseRecord records[3];
	unsigned int draws = 0, retries = 0, invalidations = 0;

	bool IsCurrent() const { return current; }

	bool Reserve(const Volume &v, ShadowStreamPageReservation &vertices, ShadowStreamPageReservation &indices)
	{
		++sequence;
		return ReserveShadowStreamPageAppend(vp, 2, -1, epoch, 12, v.vertexCount, sequence, &vertices) &&
			ReserveShadowStreamPageAppend(ip, 2, -1, epoch, 15, v.indexCount, sequence, &indices);
	}

	void Invalidate()
	{
		Check(current && !invalidations && draws == 1 && vp[0].cursor == 2 && ip[0].cursor == 3,
			"a failed pair must leave the prefix as the only published range");
		++invalidations;
		cache.Clear();
		for (unsigned int i = 0; i < 2; ++i)
		{
			InvalidateShadowStreamPageState(&vp[i]);
			InvalidateShadowStreamPageState(&ip[i]);
		}
		ib[0].failUnlock = false; // One-shot failure. Allow the ordinary retry.
	}

	ShadowSecondPassUploadReuseQuery Query(unsigned int i) const
	{
		ShadowSecondPassUploadReuseQuery q;
		q.task = &records[i];
		q.geometry = &items[i];
		q.vertexBuffer = &vb[0];
		q.indexBuffer = &ib[0];
		q.vertexCount = items[i].vertexCount;
		q.indexCount = items[i].indexCount;
		q.renderEpoch = epoch;
		q.vertexDiscardGeneration = vp[0].discardGeneration;
		q.indexDiscardGeneration = ip[0].discardGeneration;
		q.vertexCapacity = 12;
		q.indexCapacity = 15;
		q.vertexCursor = vp[0].cursor;
		q.indexCursor = ip[0].cursor;
		q.transform[3] = static_cast<float>(i + epoch);
		return q;
	}

	void CheckRange(unsigned int i, unsigned int startV, unsigned int startI, unsigned int slot)
	{
		Check(startV == slot * 2 && startI == slot * 3 &&
			std::memcmp(vb[0].image + startV * 4, items[i].VertexData(), 8) == 0 &&
			std::memcmp(ib[0].image + startI * 2, items[i].IndexData(), 6) == 0,
			"draw offsets or bytes differ from an ordered fresh upload");
	}

	void DrawUploaded(unsigned int i, unsigned int startV, unsigned int startI)
	{
		Check(current && i < 2 && draws == i + 1, "draw repeated, reordered or retired");
		CheckRange(i + 1, startV, startI, invalidations ? i : i + 1);
		RecordShadowSecondPassUpload(&records[i + 1], Query(i + 1), startV, startI);
		++draws;
	}

	void DrawSingleton(unsigned int i)
	{
		Check(current && invalidations == 1 && i == retries && i < 2 &&
			Submit(items + i + 1) && !result.reused, "invalid ordered singleton retry");
		++retries;
		DrawUploaded(i, vp[0].cursor - 2, ip[0].cursor - 3);
	}

	void Seed()
	{
		items[1].vertices[0] = 77;
		items[2].vertices[1] = 99;
		items[2].indices[0] = 1;
		Begin();
		Check(Submit(items) && Submit(items + 1, 2), "seed batch proof");
		Begin();
		Check(Submit(items) && result.reused, "adopt prefix before batch");
		RecordShadowSecondPassUpload(&records[0], Query(0), 0, 0);
		draws = 1;
	}

	void VerifySecondPass()
	{
		Check(draws == 3 && retries == invalidations * 2, "first-pass draw count");
		for (int i = 2; i >= 0; --i)
		{
			auto q = Query(i);
			q.secondPassFrozen = true;
			const bool reusable = CanReuseShadowSecondPassUpload(records[i], q);
			Check(reusable == (!invalidations || i != 0), "stale or missing second-pass proof");
			if (reusable)
				CheckRange(i, records[i].vertexStart, records[i].indexStart, invalidations ? i - 1 : i);
			else
			{
				Check(Submit(items, 1, true) && !result.reused, "refresh invalidated first draw");
				CheckRange(0, vp[0].cursor - 2, ip[0].cursor - 3, 2);
			}
		}
	}
};

void TestBatchRetirementAndRetry()
{
	enum { Stable, Changed, VertexMutation, IndexMutation, FailedIndexUnlock,
		RetireVertexLock, RetireIndexLock, RetireVertexUnlock, RetireIndexUnlock };
	for (int mode = Stable; mode <= RetireIndexUnlock; ++mode)
	{
		Batch f;
		f.Seed();
		if (mode == VertexMutation || mode == IndexMutation)
		{
			// Keep the handle and the candidate group's bytes identical, but
			// invalidate a previously adopted prefix on the same allocation.
			Buffer &b = mode == VertexMutation ? f.vb[0] : f.ib[0];
			b.image[0] ^= 1;
			++b.generation;
		}
		else if (mode != Stable) f.items[2].indices[2] ^= 1;
		if (mode == FailedIndexUnlock) f.ib[0].failUnlock = true;
		if (mode == RetireVertexLock) f.vb[0].retireOnLock = &f.current;
		if (mode == RetireIndexLock) f.ib[0].retireOnLock = &f.current;
		if (mode == RetireVertexUnlock) f.vb[0].retireOnUnlock = &f.current;
		if (mode == RetireIndexUnlock) f.ib[0].retireOnUnlock = &f.current;
		const unsigned int beforeV = f.vb[0].generation, beforeI = f.ib[0].generation;
		SubmitShadowVolumeUploadBatch(f.items + 1, 2, 12, 15, f);
		Check(!f.vb[0].locked && !f.ib[0].locked, "leaked batch lock");
		if (mode >= RetireVertexLock)
		{
			const bool reachedIndex = mode == RetireIndexLock || mode == RetireIndexUnlock;
			Check(!f.current && !f.invalidations && !f.retries && f.draws == 1 &&
				!f.records[1].valid && !f.records[2].valid &&
				f.vp[0].cursor == 2 && f.ip[0].cursor == 3 &&
				f.vb[0].generation == beforeV + 1 && f.ib[0].generation == beforeI + reachedIndex,
				"retired epoch published, retried or touched a subsequent stream");
		}
		else
		{
			Check(f.invalidations == (mode >= VertexMutation) &&
				f.result.reused == (mode == Stable), "unexpected batch disposition");
			f.VerifySecondPass();
		}
	}
}

void TestChurn()
{
	Fixture f;
	for (unsigned int frame = 0; frame < 48; ++frame)
	{
		f.Begin();
		for (unsigned int group = 0; group < 80; ++group)
		{
			Volume v;
			v.vertexCount += (group + frame / 3) % 3;
			v.vertices[1] += (group == frame % 7) ? frame : 0;
			v.indices[1] = static_cast<unsigned short>((group + frame / 5) % 2);
			Check(f.Submit(&v, 1, group >= 76), "churn or history overflow");
		}
	}
}
}

int main()
{
	TestStableAndChanged();
	TestProof();
	TestFailures();
	TestBatchRetirementAndRetry();
	TestChurn();
	return 0;
}
