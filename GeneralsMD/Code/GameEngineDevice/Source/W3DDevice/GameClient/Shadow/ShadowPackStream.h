/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include "ShadowOutsideCell.h"
#include "ShadowCasterSlice.h"
#include <cstring>
#include <cstdint>
#include <emmintrin.h>
#include <xmmintrin.h>

namespace rts {

// One compact row for a previously accepted, clean dynamic leaf. Never
// cache a mesh, a geometry pointer, a visibility result or a block. The
// caller rechecks the current binding, parent, flags, light and visibility.
// A full update advances the live task revision before changing history.
struct ShadowPackRow
{
	unsigned int epoch = 0;
	unsigned int revision;
	unsigned short slot, vertices, indices, controls;
	float world[12];

	bool Current(unsigned int currentEpoch, unsigned int taskRevision, unsigned int mode) const
	{
		return currentEpoch > 1 && epoch == currentEpoch - 1 && revision == taskRevision && controls == mode;
	}

	template<class Matrix>
	bool Matches(unsigned int currentEpoch, unsigned int taskRevision,
		unsigned int mode, const Matrix &matrix) const
	{
		static_assert(sizeof(world) == sizeof(matrix), "Packed Matrix3D rows");
		return Current(currentEpoch, taskRevision, mode) && !std::memcmp(world, &matrix, sizeof(world));
	}

	template<class Matrix>
	void Remember(unsigned int currentEpoch, unsigned int taskRevision,
		unsigned int mode, const Matrix &matrix, unsigned int visit,
		unsigned int nv, unsigned int ni, bool sameWorld)
	{
		static_assert(sizeof(world) == sizeof(matrix), "Packed Matrix3D rows");
		if (!taskRevision || !visit || visit > 65535 || !nv || nv > 65535 || !ni || ni > 65535 || ni % 3u)
		{
			epoch = 0;
			return;
		}
		if (!sameWorld || !epoch) std::memcpy(world, &matrix, sizeof(world));
		epoch = currentEpoch;
		revision = taskRevision;
		controls = static_cast<unsigned short>(mode);
		slot = static_cast<unsigned short>(visit);
		vertices = static_cast<unsigned short>(nv);
		indices = static_cast<unsigned short>(ni);
	}
};
static_assert(sizeof(ShadowPackRow) == 64, "Compact caster row");

// The caller already advanced this live owner via AdvanceStream or the
// callback-free ActivateCaster commit. Write the ordinary grouped payload
// without borrowing the block again. Admission still resolves the visit.
template<class Batch, class Task>
void WriteActivatedShadow(Batch &batch, unsigned int index, Task &task, ShadowPackRow &row)
{
	static_assert(sizeof(row.world) == sizeof(batch.packed[index].transform), "Packed Matrix3D rows");
	batch.volumes[index].geometry = task.m_volume;
	batch.volumes[index].vertexCount = row.vertices;
	batch.volumes[index].indexCount = row.indices;
	batch.draws[index].task = &task;
	batch.revisions[index] = row.revision = task.m_geometryRevision;
	batch.visits[index] = task.m_streamVisit;
	std::memcpy(batch.packed[index].transform, row.world, sizeof(row.world));
	row.epoch = batch.renderEpoch;
}

// An optional complete LOD-0 map for the immediately preceding clean
// group. Addresses are comparison values only, never a source of live
// pointers. The caller either validates every current mesh or has an
// exact, non-recycled hierarchy generation. Neither proves shadow state.
struct ShadowCasterManifest
{
	enum { Capacity = 16 };
	struct Binding
	{
		std::uintptr_t object, volume, vb;
		int model;
		unsigned int inactiveRevision;
	};
	Binding bindings[Capacity];
	std::uintptr_t root, source;
	unsigned long long generation = 0;
	unsigned int epoch = 0, controls, visible, draws;
	int count;
	float light[3];
	ShadowCasterSlice slice;

	template<class Vector>
	void Begin(const void *object, const void *geometry, int size, unsigned int mode, const Vector &sun)
	{
		static_assert(sizeof(sun) == sizeof(light), "Packed light");
		slice.Invalidate();
		generation = 0;
		epoch = draws = visible = 0;
		root = reinterpret_cast<std::uintptr_t>(object);
		source = reinterpret_cast<std::uintptr_t>(geometry);
		count = size;
		controls = mode;
		std::memcpy(light, &sun, sizeof(light));
	}

	template<class Vector>
	bool Current(const void *object, const void *geometry, int size, unsigned int mode,
		const Vector &sun, unsigned int now) const
	{
		static_assert(sizeof(sun) == sizeof(light), "Packed light");
		return now > 1 && epoch == now - 1 && size > 0 && size <= Capacity && size == count &&
			root == reinterpret_cast<std::uintptr_t>(object) &&
			source == reinterpret_cast<std::uintptr_t>(geometry) && controls == mode &&
			!std::memcmp(light, &sun, sizeof(light));
	}

	// Only publish a generation for a fully committed group. A zero
	// token, including loss of the root certificate, always falls back.
	void Seal(unsigned int renderEpoch, unsigned long long current)
	{
		if (!renderEpoch || !current || current != generation) slice.Invalidate();
		epoch = renderEpoch;
		generation = renderEpoch ? current : 0;
	}

	bool SameHierarchy(unsigned long long current) const
	{
		return epoch && current && current == generation;
	}

	bool Visible(int k) const { return (visible & (1u << k)) != 0; }

	// No mutation before the final slot, including trailing holes or
	// hidden leaves. The caller keeps only live references in this walk.
	template<class Validate, class Emit>
	bool Visit(const Validate &validate, const Emit &emit) const
	{
		for (int k = 0; k < count; ++k)
			if (!validate(k)) return false;
		unsigned int remaining = draws;
		for (int k = 0; k < count; ++k)
			if (Visible(k)) emit(k, --remaining);
		return true;
	}

	template<class Matrix>
	void Record(int k, int model, const void *object, const void *volume, const void *vb,
		unsigned int revision, bool shown, const Matrix *world, ShadowPackRow &row)
	{
		static_assert(sizeof(*world) == sizeof(row.world), "Packed transform");
		bindings[k] = {reinterpret_cast<std::uintptr_t>(object), reinterpret_cast<std::uintptr_t>(volume),
			reinterpret_cast<std::uintptr_t>(vb), model, revision};
		if (shown)
		{
			visible |= 1u << k;
			++draws;
		}
		else
		{
			// A hidden pose is useful only to this manifest. Never let
			// it authorize the projection shortcut on becoming visible.
			row.epoch = 0;
			if (world) std::memcpy(row.world, world, sizeof(row.world));
		}
	}

	bool SameSlot(int k, int model, const void *volume, const void *vb, unsigned int revision) const
	{
		const Binding &slot = bindings[k];
		return slot.model == model && slot.volume == reinterpret_cast<std::uintptr_t>(volume) &&
			slot.vb == reinterpret_cast<std::uintptr_t>(vb) &&
			(Visible(k) || slot.inactiveRevision == revision);
	}

	bool SameObject(int k, const void *object) const
	{
		return bindings[k].object == reinterpret_cast<std::uintptr_t>(object);
	}

	bool SameBinding(int k, int model, const void *object, const void *volume, const void *vb,
		unsigned int revision) const
	{
		return SameObject(k, object) && SameSlot(k, model, volume, vb, revision);
	}

	// On an exact hierarchy hit the pose bytes are already proven.
	// History, FP mode and task ownership still belong to the caster.
	bool SameRow(const ShadowPackRow &row, unsigned int revision, unsigned int slot) const
	{
		return epoch && row.epoch == epoch && slot && slot == row.slot &&
			row.revision == revision && row.controls == controls;
	}

	template<class Matrix>
	bool SamePose(int k, bool shown, const Matrix &world, const ShadowPackRow &row,
		unsigned int revision, unsigned int slot) const
	{
		static_assert(sizeof(world) == sizeof(row.world), "Packed transform");
		if (Visible(k) != shown) return false;
		if (!shown) return !std::memcmp(&world, row.world, sizeof(row.world));
		return row.epoch && slot && slot == row.slot && row.Matches(epoch + 1, revision, controls, world);
	}
};

// A moving root can preserve the caster list even when the world rows
// change. Gather only a write mask until the entire manifest validates.
// The projection predicate MUST compare against live build history, never
// the last accepted row. Otherwise small changes would accumulate drift.
struct ShadowCasterLane
{
	unsigned int moving = 0, inactive = 0;

	// Directional projection uses the signed axes and height, never
	// horizontal position. Compare all twelve words without FP arithmetic.
	// Even a change only in the sign of zero must reach the draw packet.
	enum class Pose { Exact, Horizontal, Recheck };
	template<class Matrix>
	static Pose Compare(const Matrix &world, const ShadowPackRow &row, bool translation)
	{
		static_assert(sizeof(world) == sizeof(row.world), "Three packed affine rows");
		if (!translation || (row.controls & _MM_MASK_MASK) != _MM_MASK_MASK)
			return std::memcmp(&world, row.world, sizeof(row.world)) ? Pose::Recheck : Pose::Exact;
		const auto equal = [&](unsigned i) {
			__m128i live, prior;
			std::memcpy(&live, reinterpret_cast<const unsigned char *>(&world) + i * sizeof(live), sizeof(live));
			std::memcpy(&prior, row.world + 4 * i, sizeof(prior));
			return _mm_cmpeq_epi32(live, prior);
		};
		const int xy = _mm_movemask_ps(_mm_castsi128_ps(_mm_and_si128(equal(0), equal(1))));
		const int z = _mm_movemask_ps(_mm_castsi128_ps(equal(2)));
		if (z != 15 || (xy & 7) != 7) return Pose::Recheck;
		return xy == 15 ? Pose::Exact : Pose::Horizontal;
	}

	template<class Matrix, class Project>
	bool Check(const ShadowCasterManifest &map, int k, bool shown, const Matrix &world,
		const ShadowPackRow &row, unsigned int revision, unsigned int slot, const Project &unchanged,
		bool translation = false)
	{
		static_assert(sizeof(world) == sizeof(row.world), "Packed transform");
		if (map.Visible(k) != shown) return false;
		if (shown && !map.SameRow(row, revision, slot)) return false;
		// An accepted visible row already proved these exact axes and Z
		// against the build. A history write invalidates both row and map.
		// As for Exact, the caller must still check the live light and owner.
		const Pose pose = Compare(world, row, shown && translation);
		if (pose == Pose::Exact) return true;
		if (!shown) inactive |= 1u << k;
		else
		{
			if (pose == Pose::Recheck && !unchanged()) return false;
			moving |= 1u << k;
		}
		return true;
	}

	// If a grouped write declines, ordinary capture must copy every
	// moved world again. The untouched suffix still has last render's
	// bytes even though all of its owners have already advanced.
	unsigned int MatchedRows(unsigned int visible, bool accepted) const
	{
		return accepted ? visible : visible & ~moving;
	}

	template<class Matrix>
	static void Copy(ShadowPackRow &row, const Matrix &world)
	{
		static_assert(sizeof(world) == sizeof(row.world), "Packed transform");
		std::memcpy(row.world, &world, sizeof(row.world));
	}
};

// The mask is producer-local for one callback-free caster. An admission
// or a slow mesh ends that interval. Scratch never crosses a submission.
struct ShadowPackStream
{
	enum { Capacity = ShadowCasterManifest::Capacity };
	ShadowPackStream() = default;
	ShadowPackStream(const ShadowPackStream &) = delete;
	ShadowPackStream &operator=(const ShadowPackStream &) = delete;
	~ShadowPackStream() { delete manifest; delete absent; }

	ShadowPackRow rows[Capacity];
	ShadowCasterManifest *manifest = nullptr;
	unsigned int controls = 0, matches = 0;
	ShadowAbsentRange *absent = nullptr;
	ShadowOutsideCell outside;

	void Invalidate(unsigned int mesh)
	{
		if (mesh >= Capacity) return;
		if (manifest) manifest->Seal(0, 0);
		rows[mesh].epoch = 0;
		matches &= ~(1u << mesh);
	}

	void Begin()
	{
		controls = _mm_getcsr() & 0xffc0u;
		matches = 0;
	}

	// A prior stable slot can authorize a projection after XY movement.
	// Only a byte-identical world authorizes skipping the row refresh.
	template<class Matrix>
	bool MatchProjection(unsigned int mesh, unsigned int epoch, unsigned int revision,
		const Matrix &matrix, unsigned int stableSlot = 0)
	{
		if (mesh >= Capacity) return false;
		const auto &row = rows[mesh];
		using Pose = ShadowCasterLane::Pose;
		const Pose pose = row.Current(epoch, revision, controls) ?
			ShadowCasterLane::Compare(matrix, row, stableSlot && stableSlot == row.slot) : Pose::Recheck;
		if (pose == Pose::Exact) matches |= 1u << mesh;
		else matches &= ~(1u << mesh);
		return pose != Pose::Recheck;
	}

	bool Matched(unsigned int mesh) const
	{
		return mesh < Capacity && (matches & (1u << mesh));
	}

	// Reverse replay requires a first pass from the same render. Even a
	// world-only edit requires a live transform again. Only a committed
	// group has both a complete binding map and a pose for every draw.
	template<class Generation>
	bool Replayable(unsigned int epoch, const void *root, const void *source, int size,
		const Generation &generation) const
	{
		return manifest && epoch && manifest->epoch == epoch && manifest->generation &&
			size > 0 && size <= Capacity && size == manifest->count && root && source &&
			manifest->root == reinterpret_cast<std::uintptr_t>(root) &&
			manifest->source == reinterpret_cast<std::uintptr_t>(source) &&
			manifest->SameHierarchy(generation());
	}
};

// One callback-free interval in ShadowStreamReplay. Call Capture on every
// capture, including unqualified draws. An empty run always starts a new
// interval, including a retry of the same item after admission. Never use
// a previous interval's pointer, even to check its epoch.
template<class Snapshot>
class ShadowCasterReplay
{
	const void *owner = nullptr;
	const ShadowPackStream *pack = nullptr;

public:
	enum Result { UseLive, Revoked, Appended, Full };

private:
	template<class Draw>
	static bool Candidate(const Draw &draw)
	{
		const auto *task = draw.task;
		return draw.replayCandidate && task && draw.mesh && draw.geometry && draw.revision && draw.visit &&
			!task->m_lightIndex && !task->m_vertexSlot && task->m_volume == draw.geometry &&
			task->m_geometryRevision == draw.revision && task->m_streamVisit == draw.visit;
	}

	template<class Run, class Draw, class Owner, class Model>
	static Result Append(Run &run, unsigned int epoch, const Draw &draw, const Owner &current,
		const ShadowPackStream &live, const Model &model)
	{
		const auto &map = *live.manifest;
		const auto *task = draw.task;
		const unsigned int k = task->m_meshIndex;
		if (k >= static_cast<unsigned int>(map.count) || !map.Visible(k)) return UseLive;
		const int index = model(current, k, task);
		const auto &row = live.rows[k];
		if (index < 0 || !map.SameBinding(k, index, draw.mesh, draw.geometry, nullptr, draw.revision) ||
			!map.SameRow(row, draw.revision, draw.visit)) return UseLive;

		const auto *block = Snapshot::ReadTaskVisit(draw.visit, task, draw.revision, epoch);
		if (!block) return Revoked;
		return run.Append(block, row.world) ? Appended : Full;
	}

public:
	// Resolve returns a live, Replayable pack. Model checks the canonical
	// task address and returns its live shadow model index or -1.
	template<class Run, class Draw, class Resolve, class Model>
	Result Capture(Run &run, unsigned int epoch, const Draw &draw, const Resolve &resolve, const Model &model)
	{
		if (!Candidate(draw))
		{
			// An ordinary capture may still fill the first slot after
			// admission. Its sibling must not inherit the prior interval.
			owner = nullptr;
			pack = nullptr;
			return UseLive;
		}
		const auto *current = draw.task->m_parentShadow;
		if (!run.count || current != owner)
		{
			owner = current;
			pack = current ? resolve(*current) : nullptr;
		}
		return pack ? Append(run, epoch, draw, *current, *pack, model) : UseLive;
	}

	// The caller supplies a bounded suffix of the complete prepared plan.
	// Borrow one live hierarchy only until a slot fails or the palette fills.
	// Neither a callback nor an admission is allowed inside this loop.
	template<class Run, class Draw, class Resolve, class Model>
	static void CaptureReverse(Run &run, unsigned int epoch, const Draw &last, unsigned int available,
		const Resolve &resolve, const Model &model)
	{
		if (!available || !Candidate(last)) return;
		const auto *current = last.task->m_parentShadow;
		const auto *live = current ? resolve(*current) : nullptr;
		if (!live) return;
		const unsigned int limit = live->manifest->draws;
		if (!limit || limit > ShadowPackStream::Capacity) return;
		for (unsigned int i = 0; i < limit && i < available; ++i)
		{
			const auto &draw = *(&last - i);
			if (i && (!Candidate(draw) || draw.task->m_parentShadow != current)) break;
			if (Append(run, epoch, draw, *current, *live, model) != Appended) break;
		}
	}
};
} // namespace rts
#endif
