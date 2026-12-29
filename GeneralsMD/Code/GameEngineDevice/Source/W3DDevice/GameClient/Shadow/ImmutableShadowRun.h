/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Renderer/ImmutableShadowGeometry.h"
#include "Renderer/StaticShadowBuild.h"
#include <cassert>
#include <cstddef>

namespace rts {

struct ShadowLaneStats
{
	unsigned long long runs = 0, draws = 0, promoted = 0, proven = 0;
};

// Only the producer mutates snapshots. During a synchronous submission the
// same producer can reenter, revoke a snapshot and even destroy its caster.
// Borrow from that owner until revocation, then pin once per enclosing run.
// Every queued packet still takes independent strong references. No pointer
// to this stack or to a snapshot crosses the producer/owner boundary.
class ShadowRunPins
{
	using Block = render::ImmutableShadowGeometry;
	ShadowRunPins *previous = nullptr;
	ShadowLaneStats *lanes;
	// The caster stream writes transforms into a producer-owned contiguous
	// range before admission. It remains live through all synchronous
	// callbacks, just like the ordinary local draw array.
	render::ImmutableShadowDraw *active;
	unsigned int promoted = 0;
	static_assert(Block::MaxDraws <= 32, "One promotion bit per draw");

	static ShadowRunPins *&Active()
	{
		static thread_local ShadowRunPins *active = nullptr;
		return active;
	}

public:
	static void BeforeSnapshotRelease(const Block *block)
	{
		for (auto *run = Active(); run; run = run->previous)
		{
			for (unsigned int i = 0; i < run->count; ++i)
			{
				if (run->active[i].geometry != block) continue;
				if (!(run->promoted & (1u << i)))
				{
					block->AddRef();
					run->promoted |= 1u << i;
					++run->lanes->promoted;
				}
				break; // One pin covers all duplicates until this run clears.
			}
		}
	}

	render::ImmutableShadowDraw draws[Block::MaxDraws];
	unsigned int count = 0;

protected:
	// Pass counters only when every draw comes from ImmutableShadowSnapshot.
	explicit ShadowRunPins(ShadowLaneStats *stats, render::ImmutableShadowDraw *prepared = nullptr)
		: lanes(stats), active(prepared ? prepared : draws)
	{
		if (lanes)
		{
			previous = Active();
			Active() = this;
		}
	}
	ShadowRunPins(const ShadowRunPins &) = delete;
	ShadowRunPins &operator=(const ShadowRunPins &) = delete;
	~ShadowRunPins()
	{
		ClearPins();
		if (lanes) Active() = previous;
	}

	render::ImmutableShadowDraw &Hold(const Block *block)
	{
		if (!lanes) block->AddRef();
		active[count].geometry = block;
		return active[count++];
	}

	void ClearPins()
	{
		const unsigned int size = count;
		if (!size) return;
		count = 0;
		if (lanes)
		{
			++lanes->runs;
			lanes->draws += size;
			if (!promoted) return;
			for (unsigned int i = 0; i < size; ++i)
				if (promoted & (1u << i)) active[i].geometry->Release();
			promoted = 0;
		}
		else
			for (unsigned int i = 0; i < size; ++i) active[i].geometry->Release();
	}
};

// This reference belongs to one Geometry on the game thread. Its projected
// coordinates may change even if the edge list and both counts stay fixed.
class ImmutableShadowSnapshot
{
public:
	ImmutableShadowSnapshot() = default;
	ImmutableShadowSnapshot(const ImmutableShadowSnapshot &) = delete;
	ImmutableShadowSnapshot &operator=(const ImmutableShadowSnapshot &) = delete;
	~ImmutableShadowSnapshot() { Invalidate(); }

	// Producer-only views of existing blocks. A new plan assigns slots
	// from scratch, and reads one only after publishing it for this walk.
	// Invalidate before releasing a block or changing flags or ranges.
	// Queued commands always retain their own independent pins.
	// The lower range is still assigned afresh in draw order. The upper
	// range is producer-only and belongs to live snapshots until revoked.
	// Stable slots never evict a dense or another live publication.
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	enum { VisitCapacity = 8192, LastVisit = 2 * VisitCapacity };
#else
	enum { VisitCapacity = 8192, LastVisit = VisitCapacity };
#endif
	template<class Volume>
	bool PublishVisit(unsigned int slot, Volume &volume, unsigned int vertices, unsigned int indices,
		const void *task = nullptr, unsigned int revision = 0, unsigned int epoch = 0)
	{
		if (!slot || slot > VisitCapacity || !block || !ValidRange(volume, vertices, indices)) return false;
		if (published != slot)
		{
			RevokeVisit();
			published = slot;
		}
		publishedEpoch = epoch;
		Visits()[slot] = {this, block, task, revision, epoch};
		return true;
	}

	// Renew only an unmodified publication in the same dense slot, for
	// the very next render. Counts and flags revoke this slot, as does
	// every block replacement. Nothing is carried over an admission:
	// this is called only while processing a proven clean caster.
	bool RenewTaskVisit(unsigned int slot, const void *task, unsigned int previousRevision,
		unsigned int revision, unsigned int epoch)
	{
		if (!slot || slot > VisitCapacity || published != slot || !task || epoch <= 1 ||
			!previousRevision || !revision || publishedEpoch != epoch - 1) return false;
		const unsigned int advanced = previousRevision + 1u;
		if (revision != (advanced ? advanced : 1u)) return false;
		Visit &entry = Visits()[slot];
		if (entry.owner != this || !block || entry.block != block || entry.task != task ||
			entry.revision != previousRevision || entry.epoch != epoch - 1) return false;
		publishedEpoch = entry.epoch = epoch;
		entry.revision = revision;
		return true;
	}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	// Retaining an owned slot needs no free entry. On exhaustion keep
	// the ordinary dense renewal path without consulting volume ranges.
	bool StreamAvailable() const
	{
		const auto &slots = Slots();
		return published > VisitCapacity || slots.free || slots.last < LastVisit;
	}

	// Only a clean, visible, non-pending dynamic leaf with a sealed
	// snapshot may seed a stable visit. The task's slot number is just
	// a hint. Destruction, replacement, range, flag and visibility edits
	// revoke this ownership before a later leaf can observe the slot.
	template<class Volume>
	unsigned int PublishStream(Volume &volume, unsigned int vertices, unsigned int indices,
		const void *task, unsigned int revision, unsigned int epoch)
	{
		if (!task || !revision || !epoch || !StreamAvailable() ||
			!Peek(vertices, indices) || !ValidRange(volume, vertices, indices))
			return 0;
		if (published <= VisitCapacity)
		{
			auto &slots = Slots();
			RevokeVisit();
			if (slots.free)
			{
				published = slots.free;
				slots.free = Visits()[published].revision;
			}
			else published = ++slots.last;
		}
		Visits()[published] = {this, block, task, revision, epoch};
		return published;
	}

	static const render::ImmutableShadowGeometry *PreviousStream(unsigned int slot, const ImmutableShadowSnapshot *owner,
		const void *task, unsigned int revision, unsigned int epoch)
	{
		if (slot <= VisitCapacity || slot > LastVisit || epoch <= 1 || !owner || !task) return nullptr;
		const Visit &entry = Visits()[slot];
		return entry.owner == owner && entry.task == task && entry.revision == revision &&
			entry.epoch == epoch - 1 ? entry.block : nullptr;
	}

	// Recheck immediately before capture. Never rely on a borrowed pointer
	// from the forward visibility walk, which may have run a callback.
	static const render::ImmutableShadowGeometry *AdvanceStream(unsigned int slot,
		const ImmutableShadowSnapshot *owner, const void *task, unsigned int revision, unsigned int epoch)
	{
		if (slot <= VisitCapacity || slot > LastVisit || epoch <= 1 || !owner || !task) return nullptr;
		Visit &entry = Visits()[slot];
		const unsigned int next = entry.revision + 1u;
		if (entry.owner != owner || entry.task != task || entry.epoch != epoch - 1 ||
			revision != (next ? next : 1u)) return nullptr;
		entry.epoch = epoch;
		entry.revision = revision;
		return entry.block;
	}

	// Validate every LOD-0 binding, including trailing hidden slots,
	// before changing any task. A stable visit identifies a unique task
	// and sealed block. Keep a compact list of proven slot pairs only
	// through this callback-free walk. The commit loop can advance them
	// without repeating the ownership checks in AdvanceStream. Admission
	// still rechecks each visit separately.
	//
	// validate, advance and emit must not call into the renderer, resolve
	// lazy transforms or mutate another slot. advance is the ordinary
	// producer task update with a known prior block (one nonzero increment).
	template<unsigned Capacity, class Task, std::size_t N, class Validate, class Advance, class Emit>
	static bool ActivateCaster(Task (&tasks)[N], unsigned count, unsigned visible, unsigned draws,
		unsigned epoch, const Validate &validate, const Advance &advance, const Emit &emit)
	{
		static_assert(Capacity && Capacity < 32, "One visibility bit per caster slot");
		if (!count || count > Capacity || count > N || !draws || draws > count ||
			epoch <= 1 || (visible >> count)) return false;
		static_assert(LastVisit <= 65535, "Stable visits fit a 16-bit index");
		struct Leaf { unsigned short visit, key; };
		Leaf dense[Capacity];
		unsigned size = 0;
		for (unsigned k = 0; k < count; ++k)
		{
			if (!validate(k)) return false;
			if (!(visible & (1u << k))) continue;
			const Task &task = tasks[k];
			if (!task.m_volume || task.m_vertexSlot || !task.m_geometryRevision ||
				!PreviousStream(task.m_streamVisit, &task.m_volume->snapshot,
					&task, task.m_geometryRevision, epoch)) return false;
			dense[size++] = {static_cast<unsigned short>(task.m_streamVisit), static_cast<unsigned short>(k)};
		}
		if (size != draws) return false;
		for (unsigned i = 0; i < size; ++i)
		{
			Visit &entry = Visits()[dense[i].visit];
			const unsigned k = dense[i].key;
			advance(k, entry.block);
			const unsigned revision = tasks[k].m_geometryRevision;
			assert(revision == (entry.revision == ~0u ? 1u : entry.revision + 1u));
			entry.epoch = epoch;
			entry.revision = revision;
			emit(k, size - i - 1);
		}
		return true;
	}

	// A different source of authority from a retained manifest. Read the
	// actual LOD-0 bindings and check the current transform against build
	// history for every shown slot. A prior stable visit proves only a live
	// visible dynamic shape. No visibility or world survives this walk.
	//
	// Called only on an exact HLod. No callback, allocation, renderer call
	// or lazy transform validation is allowed through commit. Static writes
	// refresh plain mesh bounds and prepend a verified existing VB slot.
	// Dynamic writes must advance one revision and publish to reserved space.
	template<unsigned Capacity, class Base, class Root, class Task, std::size_t N, class Bindings,
		class Index, class Warm, class Matches, class Reserve, class EnqueueStatic, class Advance, class Emit>
	static bool ActivateChain(Root *root, int count, Task (&tasks)[N], unsigned epoch, unsigned dynamicMask,
		Bindings &bindings, const Index &index, const Warm &warm, const Matches &matches,
		const Reserve &reserve, const EnqueueStatic &enqueueStatic, const Advance &advance, const Emit &emit)
	{
		static_assert(Capacity && Capacity <= N && Capacity <= 65535 && LastVisit <= 65535,
			"Bounded live caster slots");
		static_assert(sizeof(bindings.leaves) / sizeof(bindings.leaves[0]) >= Capacity, "Live binding storage");
		bindings.gathered = 0;
		if (!root || count <= 0 || static_cast<unsigned>(count) > Capacity || epoch <= 1 ||
			root->Get_Container() || root->Are_Sub_Object_Transforms_Dirty() ||
			root->Get_Lod_Count() <= 0) return false;
		for (int k = 0; k < count; ++k)
		{
			const int model = index(k);
			if (model < 0) return false;
			Base *leaf = root->Peek_Shadow_Model(model);
			bindings.leaves[k] = leaf;
			if (leaf) warm(k, leaf);
		}
		// Hand back a complete gather on a miss. The ordinary lane walk
		// repeats the live checks and drops the suffix at the first callback.
		bindings.gathered = count;
		struct Row { unsigned short key, visit; };
		Row active[Capacity];
		unsigned size = 0, draws = 0;
		for (int k = 0; k < count; ++k)
		{
			Base *leaf = bindings.leaves[k];
			if (!leaf) continue;
			if (!leaf->Is_Plain_Mesh_Of(root)) return false;
			if (!leaf->Base::Is_Not_Hidden_At_All()) continue;
			const Task &task = tasks[k];
			auto *volume = task.m_volume;
			if (!volume || !task.m_geometryRevision) return false;
			unsigned short visit = 0;
			if (task.m_vertexSlot)
			{
				if (!task.m_indexSlot || !task.m_vertexSlot->m_VB || volume->staticUploadPending ||
					(volume->GetFlags() & dynamicMask)) return false;
			}
			else
			{
				if (task.m_indexSlot || !PreviousStream(task.m_streamVisit, &volume->snapshot, &task,
					task.m_geometryRevision, epoch)) return false;
				visit = static_cast<unsigned short>(task.m_streamVisit);
				++draws;
			}
			if (!matches(k, leaf)) return false;
			active[size++] = {static_cast<unsigned short>(k), visit};
		}
		if (!reserve(draws)) return false;
		bindings.gathered = 0;
		for (unsigned i = 0; i < size; ++i)
		{
			const int k = active[i].key;
			Base *leaf = bindings.leaves[k];
			if (!active[i].visit)
			{
				// The ordinary no-rebuild path still populates invalid bounds.
				// A direct plain mesh under this clean root cannot validate a
				// dirty transform or invoke a custom mesh override.
				(void)leaf->Base::Get_Bounding_Box();
				enqueueStatic(k);
				continue;
			}
			Visit &entry = Visits()[active[i].visit];
			advance(k, entry.block);
			const unsigned revision = tasks[k].m_geometryRevision;
			assert(revision == (entry.revision == ~0u ? 1u : entry.revision + 1u));
			entry.epoch = epoch;
			entry.revision = revision;
			emit(k, leaf, entry.block, --draws);
		}
		return true;
	}

	struct FusedPrefix
	{
		int next;
		unsigned draws;
		bool packed;
	};

	// The predicted count only chooses the reverse destinations. Every
	// binding, world and stable owner comes from this callback-free walk.
	// Commit each task to the forward plan immediately. On any miss the
	// caller discards the speculative upload suffix, keeps those plan
	// entries and resumes at the first unconsumed mesh. A wrong prediction
	// cannot expose an unwritten slot or require rolling back a task.
	template<unsigned Capacity, class Base, class Root, class Task, std::size_t N,
		class Index, class Matches, class Reserve, class Advance, class Emit>
	static FusedPrefix FuseCaster(Root *root, int count, Task (&tasks)[N], unsigned epoch,
		unsigned &prediction, const Index &index, const Matches &matches, const Reserve &reserve,
		const Advance &advance, const Emit &emit)
	{
		static_assert(Capacity && Capacity <= N, "Bounded caster walk");
		if (!root || count <= 0 || static_cast<unsigned>(count) > Capacity || epoch <= 1 ||
			root->Get_Container() || root->Are_Sub_Object_Transforms_Dirty() || root->Get_Lod_Count() <= 0)
			return {0, 0, false};
		const unsigned expected = prediction && prediction <= static_cast<unsigned>(count) ?
			prediction : static_cast<unsigned>(count);
		// Reserve for every possible plan entry, even on an underprediction.
		if (!reserve(expected, static_cast<unsigned>(count))) return {0, 0, false};
		unsigned draws = 0;
		for (int k = 0; k < count; ++k)
		{
			const int model = index(k);
			if (model < 0) return {k, draws, false};
			Base *leaf = root->Peek_Shadow_Model(model);
			if (!leaf) continue;
			if (!leaf->Is_Plain_Mesh_Of(root)) return {k, draws, false};
			if (!leaf->Base::Is_Not_Hidden_At_All()) continue;
			auto &task = tasks[k];
			auto *volume = task.m_volume;
			const unsigned slot = task.m_streamVisit;
			if (!volume || task.m_vertexSlot || task.m_indexSlot || !task.m_geometryRevision ||
				!PreviousStream(slot, &volume->snapshot, &task, task.m_geometryRevision, epoch) ||
				!matches(k, leaf)) return {k, draws, false};

			// No admissions, lazy getters or mutation of siblings in this
			// interval. The stable slot proves the sealed dynamic block.
			Visit &entry = Visits()[slot];
			advance(k, entry.block);
			assert(task.m_geometryRevision == (entry.revision == ~0u ? 1u : entry.revision + 1u));
			entry.revision = task.m_geometryRevision;
			entry.epoch = epoch;
			++draws;
			emit(k, leaf, entry.block, static_cast<int>(expected) - static_cast<int>(draws));
		}
		prediction = draws;
		return {count, draws, draws == expected};
	}

	void RevokeStream()
	{
		if (published > VisitCapacity) RevokeVisit();
	}
#endif

	// A previous render cannot consume its visit again. Avoid clearing
	// that slot on every unchanged caster just before republishing it.
	// Destruction and geometry mutation always revoke unconditionally.
	void RevokeTaskVisit(unsigned int epoch)
	{
		// Stable entries advance in the table without touching the owner.
		// A normal task update must retire them, even on an epoch gap.
		if (published > VisitCapacity || publishedEpoch == epoch) RevokeVisit();
	}

	void RevokeVisit()
	{
		if (!published) return;
		Visit &entry = Visits()[published];
		// A newer walk can reuse the slot for another live owner.
		if (entry.owner == this)
		{
			entry = {};
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
			if (published > VisitCapacity)
			{
				// Free slots have no task, owner or block. Thread the free
				// list through the unused revision until the next claim.
				auto &slots = Slots();
				entry.revision = slots.free;
				slots.free = published;
			}
#endif
		}
		published = 0;
	}

	// The table itself has static storage. Prefetch the owner check
	// without following the current block or retaining its address.
	static const char *VisitAddress(unsigned int slot)
	{
		return slot && slot <= LastVisit ? reinterpret_cast<const char *>(&Visits()[slot]) : nullptr;
	}

	static const char *VisitHint(unsigned int slot)
	{
		return slot && slot <= LastVisit ? reinterpret_cast<const char *>(Visits()[slot].block) : nullptr;
	}

	static const render::ImmutableShadowGeometry *ReadVisit(unsigned int slot,
		const ImmutableShadowSnapshot *expected)
	{
		if (!slot || slot > LastVisit) return nullptr;
		const Visit &entry = Visits()[slot];
		return entry.owner == expected ? entry.block : nullptr;
	}

	// A task proof is published only for the current owner of a live
	// single-light volume. Task revisions revoke the active render's visit
	// first, including revisions that leave the geometry itself unchanged.
	// This lets replay test the dense slot without dereferencing the task.
	static const render::ImmutableShadowGeometry *ReadTaskVisit(unsigned int slot,
		const void *task, unsigned int revision, unsigned int epoch)
	{
		if (!slot || slot > LastVisit || !task || !epoch) return nullptr;
		const Visit &entry = Visits()[slot];
		return entry.task == task && entry.revision == revision && entry.epoch == epoch ? entry.block : nullptr;
	}

	static const render::ImmutableShadowGeometry *MatchVisit(unsigned int slot,
		const ImmutableShadowSnapshot *expected, unsigned int vertices, unsigned int indices)
	{
		const auto *candidate = ReadVisit(slot, expected);
		return candidate && candidate->VertexCount() == vertices && candidate->IndexCount() == indices ?
			candidate : nullptr;
	}

	void Invalidate()
	{
		RevokeVisit();
		if (block)
		{
			ShadowRunPins::BeforeSnapshotRelease(block);
			block->Release();
			block = nullptr;
		}
	}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	enum class PackResult { Missing, Shared, Invalid, Packed };

	// Only after ShadowStripMask::Reproject has updated the independent
	// CPU volume. Every miss has the same postcondition as Invalidate:
	// no old visit or block, so normal admission can retry from live data.
	template<class Volume>
	PackResult PackRetained(Volume &volume)
	{
		RevokeVisit();
		const auto *owned = block;
		if (!owned) return PackResult::Missing;
		block = nullptr;
		ShadowRunPins::BeforeSnapshotRelease(owned);
		if (!ValidRange(volume, owned->VertexCount(), owned->IndexCount()))
		{
			owned->Release();
			return PackResult::Invalid;
		}

		bool shared;
		block = render::ImmutableShadowGeometry::RetireAndPack(owned, volume.GetVertex(0),
			volume.GetIndexData(), shared);
		if (shared) return PackResult::Shared;
		return block ? PackResult::Packed : PackResult::Invalid;
	}
#endif

	void Adopt(const render::ImmutableShadowGeometry *owned)
	{
		Invalidate();
		block = owned;
	}

	// No ownership or validity proof. Never retain across an admission.
	const char *PrefetchAddress() const { return reinterpret_cast<const char *>(block); }

	const render::ImmutableShadowGeometry *Peek(unsigned int vertices, unsigned int indices) const
	{
		return block && block->VertexCount() == vertices && block->IndexCount() == indices ?
			block : nullptr;
	}

	template<class Volume>
	const render::ImmutableShadowGeometry *Get(Volume &volume, unsigned int vertices, unsigned int indices)
	{
		if (!ValidRange(volume, vertices, indices)) return nullptr;
		if (!block)
			block = render::ImmutableShadowGeometry::Create(volume.GetVertex(0), vertices,
				volume.GetIndexData(), indices);
		return Peek(vertices, indices);
	}

private:
	template<class Volume>
	static bool ValidRange(Volume &volume, unsigned int vertices, unsigned int indices)
	{
		return volume.GetNumActiveVertex() > 0 && volume.GetNumActivePolygon() > 0 &&
			volume.GetNumActiveVertex() <= volume.GetNumVertex() &&
			volume.GetNumActivePolygon() <= volume.GetNumPolygon() &&
			static_cast<unsigned int>(volume.GetNumActiveVertex()) == vertices &&
			static_cast<unsigned int>(volume.GetNumActivePolygon()) == indices / 3u && !(indices % 3u);
	}

	struct Visit
	{
		const ImmutableShadowSnapshot *owner;
		const render::ImmutableShadowGeometry *block;
		const void *task;
		unsigned int revision, epoch;
	};
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	struct StreamSlots { unsigned int last, free; };
	static StreamSlots &Slots()
	{
		static StreamSlots slots = {VisitCapacity, 0};
		return slots;
	}
#endif
	static Visit *Visits()
	{
		static Visit entries[LastVisit + 1] = {};
		return entries;
	}

	const render::ImmutableShadowGeometry *block = nullptr;
	unsigned int published = 0, publishedEpoch = 0;
};

// Capture a mirror of a static slot without reading a write-only lock.
// BuildShadowStrip calls Write only for the pool path. A dynamic spill uses
// the ordinary Emit into Geometry and its existing snapshot invalidation.
template<class Source, unsigned Capacity>
struct StaticShadowCapture : StaticShadowStrip<Source>
{
	using Strip = StaticShadowStrip<Source>;
	using Block = render::ImmutableShadowGeometry;
	using Vertex = typename Source::Vertex;
	explicit StaticShadowCapture(const Strip &strip) : Strip(strip) {}
	StaticShadowCapture(const StaticShadowCapture &) = delete;
	StaticShadowCapture &operator=(const StaticShadowCapture &) = delete;
	~StaticShadowCapture() { if (block) block->Release(); }

	bool Write(void *vertices, unsigned short *indices, int nv, int np)
	{
		static_assert(sizeof(Vertex) == 3 * sizeof(float), "Static shadow vertices are XYZ");
		// Only the render producer enters this writer. Nested work can use
		// the normal locks directly and simply omit the optional mirror.
		static Vertex xyz[Capacity];
		static unsigned short elements[Capacity];
		static bool busy = false;
		if (busy || nv <= 0 || np <= 0 || static_cast<unsigned int>(nv) > Capacity ||
			static_cast<unsigned int>(np) > Capacity / 3)
			return Strip::Write(vertices, indices, nv, np);
		struct Guard
		{
			bool &active;
			explicit Guard(bool &flag) : active(flag) { active = true; }
			~Guard() { active = false; }
		} guard(busy);

		if (!Strip::Emit(xyz, elements, nv, np)) return false;
		std::memcpy(vertices, xyz, nv * sizeof(Vertex));
		std::memcpy(indices, elements, np * 3 * sizeof(unsigned short));
		block = Block::Create(xyz, nv, elements, np * 3);
		return true;
	}

	// The slot transaction owns all publication decisions, including
	// failure of either unlock or retirement in the last lock destructor.
	bool Finish(bool committed, ImmutableShadowSnapshot &snapshot)
	{
		if (committed)
		{
			snapshot.Adopt(block);
			block = nullptr;
		}
		return committed;
	}

private:
	const Block *block = nullptr;
};

// Iterate the existing intrusive lists in exactly the same order, across
// buffer boundaries. Leave the last draw to publish the ordinary IA bindings.
// A tentative cursor stays private until the entire prefix is admitted.
template<class Buffer, class Task>
struct ShadowStreamCursor
{
	Buffer *buffer;
	Task *task;

	bool Advance()
	{
		auto *next = static_cast<Task *>(task->m_nextTask);
		auto *page = buffer;
		while (!next)
		{
			page = page->m_nextVB;
			if (!page) return false;
			next = static_cast<Task *>(page->m_renderTaskList);
		}
		task = next;
		buffer = page;
		return true;
	}
};

// One consecutive run, borrowed by the backend only during admission.
// Each accepted packet takes its own pins. Local admission also covers
// synchronous reset or destruction of a source inside the admission call.
class ShadowStreamRun : public ShadowRunPins
{
	using Block = render::ImmutableShadowGeometry;
public:
	explicit ShadowStreamRun(ShadowLaneStats *lanes = nullptr) : ShadowRunPins(lanes) {}

	template<class Matrix>
	bool Append(const Block *block, const Matrix &world)
	{
		if (!block || count == Block::MaxDraws ||
			block->VertexCount() > Block::MaxVertices - vertices ||
			block->IndexCount() > Block::MaxIndices - indices)
			return false;
		auto &draw = Hold(block);
		static_assert(sizeof(world) == sizeof(draw.transform), "Packed Matrix3D rows");
		std::memcpy(draw.transform, &world, sizeof(draw.transform));
		vertices += block->VertexCount();
		indices += block->IndexCount();
		return true;
	}

	void Clear()
	{
		ClearPins();
		vertices = indices = 0;
	}

private:
	unsigned int vertices = 0, indices = 0;
};

// Re-read current transforms and revisions in the second pass. Only
// callback-free entries may be collected. Keep the original plan entries
// until admission so a declined run can follow the normal path in order.
template<class Entry>
class ShadowStreamReplay
{
public:
	explicit ShadowStreamReplay(bool active, ShadowLaneStats *lanes = nullptr)
		: run(active ? lanes : nullptr), enabled(active) {}

	// Keep the same fallback entries as Visit, including a prefix cut short
	// by a palette limit. No flush here. Visit handles the first untouched
	// draw and reacquires its live state after any admission.
	template<class Batch, class Capture>
	unsigned int CaptureReverse(const Entry &last, unsigned int remaining, const Batch &batch, const Capture &capture)
	{
		if (!enabled || !remaining || run.count == render::ImmutableShadowGeometry::MaxDraws ||
			!batch.IsCurrent()) return 0;
		const unsigned int first = run.count;
		capture(run, last, remaining);
		const unsigned int captured = run.count - first;
		assert(captured <= remaining);
		for (unsigned int i = 0; i < captured; ++i) pending[first + i] = &last - i;
		return captured;
	}

	template<class Batch, class Capture>
	bool Visit(const Entry &entry, Batch &batch, const Capture &capture)
	{
		if (enabled)
		{
			const unsigned int slot = run.count;
			if (capture(entry, run))
			{
				if (run.count != slot) pending[slot] = &entry;
				return true;
			}
			if (run.count)
			{
				if (!Flush(batch)) return false;
				// Admission may have serviced callbacks. Never carry the
				// borrowed mesh, block, or transform across that boundary.
				if (enabled && capture(entry, run))
				{
					if (run.count) pending[0] = &entry;
					return true;
				}
			}
			enabled = false;
		}
		batch.DrawPrepared(entry, true);
		return batch.IsCurrent();
	}

	template<class Batch>
	bool Flush(Batch &batch)
	{
		if (!batch.IsCurrent()) return false;
		if (!run.count) return true;
		if (!batch.SubmitRun(run.draws, run.count))
		{
			enabled = false;
			batch.immutable = false;
			for (unsigned int i = 0; i < run.count && batch.IsCurrent(); ++i)
				batch.DrawPrepared(*pending[i], true);
		}
		run.Clear();
		return batch.IsCurrent();
	}

private:
	ShadowStreamRun run;
	const Entry *pending[render::ImmutableShadowGeometry::MaxDraws];
	bool enabled;
};

// These references span synchronous command admission, including callbacks
// which may retire the render epoch and destroy the cache. Queued commands
// retain their own references. No caster or task pointer crosses threads.
class ImmutableShadowRun : private ShadowRunPins
{
	using Block = render::ImmutableShadowGeometry;
	explicit ImmutableShadowRun(ShadowLaneStats *lanes, render::ImmutableShadowDraw *prepared)
		: ShadowRunPins(lanes, prepared) {}
public:

	// Return the admitted prefix. Only the untouched suffix may fall back.
	// If a callback retires the epoch the caller must abandon that suffix.
	template<class Source>
	static unsigned int Submit(Source &source, unsigned int size, ShadowLaneStats *lanes = nullptr)
	{
		return SubmitImpl<false>(source, size, lanes, nullptr);
	}

	// Reuse the completed transform lane only. Acquire each sealed block at
	// its normal flush point; a preceding palette may have retired any later
	// task. A declined palette leaves every captured transform unchanged.
	template<class Source, unsigned Capacity>
	static unsigned int SubmitPacked(Source &source, unsigned int size, ShadowLaneStats *lanes,
		render::ImmutableShadowDraw (&prepared)[Capacity])
	{
		if (size > Capacity) return 0;
		return SubmitImpl<true>(source, size, lanes, prepared);
	}

private:
	template<bool Packed, class Source>
	static unsigned int SubmitImpl(Source &source, unsigned int size, ShadowLaneStats *lanes,
		render::ImmutableShadowDraw *prepared)
	{
		unsigned int first = 0;
		while (first < size && source.IsCurrent())
		{
			ImmutableShadowRun run(lanes, Packed ? prepared + first : nullptr);
			unsigned int vertices = 0, indices = 0;
			while (run.count < Block::MaxDraws && first + run.count < size)
			{
				const unsigned int next = first + run.count;
				const Block *block = source.Snapshot(next);
				if (!block) return first;
				if (block->VertexCount() > Block::MaxVertices - vertices ||
					block->IndexCount() > Block::MaxIndices - indices)
					break;
				vertices += block->VertexCount();
				indices += block->IndexCount();
				if constexpr (Packed)
					run.Hold(block);
				else
				{
					auto &draw = run.Hold(block);
					const auto &world = source.World(next);
					static_assert(sizeof(world) == sizeof(draw.transform), "Packed Matrix3D rows");
					std::memcpy(draw.transform, &world, sizeof(draw.transform));
				}
			}
			if (!run.count || !source.SubmitRun(Packed ? prepared + first : run.draws, run.count)) return first;
			first += run.count;
		}
		return first;
	}
};

} // namespace rts
