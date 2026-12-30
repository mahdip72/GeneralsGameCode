/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_M_X64) || defined(__x86_64__)
#include "Renderer/ImmutableShadowGeometry.h"
#include "Lib/NativePerformance.h"
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <xmmintrin.h>

namespace rts {

// Resolve the native caster switches together, once the title has
// selected its defaults. Keep dependencies explicit: no child option
// can enable an owner or a publication route that was switched off.
struct ShadowCasterOptions
{
	const bool volumeStream, groups, packStream, blocks, epochs;
	const bool volumePack, casterStream, volumeLanes, lane, gather, translation, outside, page, returnRanges, replay, absent, chain;
	const bool reverse;

	template<class Enabled>
	ShadowCasterOptions(bool shadowLanes, const Enabled &enabled)
		: volumeStream(shadowLanes && enabled("RTS_VOLUME_STREAM")),
		  groups(volumeStream && enabled("RTS_CASTER_GROUPS")),
		  packStream(enabled("RTS_SHADOW_PACK_STREAM")),
		  blocks(groups && packStream && enabled("RTS_CASTER_BLOCKS")),
		  epochs(blocks && performance::UseNativeDefaults() && enabled("RTS_CASTER_EPOCHS")),
		  volumePack(enabled("RTS_VOLUME_PACK")),
		  casterStream(enabled("RTS_CASTER_STREAM")),
		  volumeLanes(enabled("RTS_VOLUME_LANES")),
#if defined(_M_ARM64EC)
		  lane(false),
#else
		  lane(performance::UseNativeDefaults() && performance::IsOne(performance::Option("RTS_CASTER_LANE"))),
#endif
		  gather(shadowLanes && lane && casterStream && performance::IsOne(std::getenv("RTS_SHADOW_GATHER"))),
		  translation(blocks && lane && casterStream && performance::IsOne(std::getenv("RTS_SHADOW_TRANSLATION"))),
		  outside(shadowLanes && packStream && lane && casterStream &&
			performance::IsOne(std::getenv("RTS_SHADOW_OUTSIDE"))),
		  page(epochs && lane && casterStream && performance::IsOne(std::getenv("RTS_CASTER_PAGE"))),
		  returnRanges(epochs && lane && casterStream && performance::IsOne(std::getenv("RTS_CAST_RETURN"))),
		  replay(returnRanges || (epochs && lane && casterStream && performance::IsOne(std::getenv("RTS_CASTER_REPLAY")))),
		  absent(shadowLanes && packStream && lane && casterStream &&
			performance::IsOne(std::getenv("RTS_CAST_ABSENT"))),
		  chain(groups && volumeLanes && lane && casterStream && !page && !replay && !translation &&
			performance::IsOne(std::getenv("RTS_CAST_CHAIN"))),
		  reverse(shadowLanes && lane && casterStream && !replay && performance::IsOne(std::getenv("RTS_CAST_REVERSE")))
	{}
};

// The caller has proved an exact HLod and a current, frozen pass. Resolve
// only one live owner here. A range ends before any callback, admission or
// lazy transform update. Only the copied draws enter the pending palette.
template<class Snapshot, class Run, class Entry, class Root, class Source, class Task, std::size_t N, class Warm>
void CaptureLiveShadowReverse(Run &run, unsigned epoch, const Entry &last, unsigned left,
	Root *root, Source *source, Task (&tasks)[N], const Warm &warm)
{
	if (!left || !last.task || !last.task->m_parentShadow || !root || !source ||
		root->Get_Container() || root->Are_Sub_Object_Transforms_Dirty() || root->Get_Lod_Count() <= 0)
		return;
	const int count = source->getMeshCount();
	if (count <= 0 || static_cast<unsigned>(count) > N) return;
	const auto *owner = last.task->m_parentShadow;
	for (unsigned i = 0; i < left && run.count < render::ImmutableShadowGeometry::MaxDraws; ++i)
	{
		const auto &draw = *(&last - i);
		const auto *task = draw.task;
		if (!task || task->m_parentShadow != owner || !draw.visit || !draw.mesh || !draw.geometry ||
			task->m_lightIndex || !draw.revision || task->m_geometryRevision != draw.revision ||
			task->m_volume != draw.geometry || task->m_vertexSlot || task->m_indexSlot) return;
		const unsigned k = task->m_meshIndex;
		if (k >= static_cast<unsigned>(count) || &tasks[k] != task ||
			(draw.visit > Snapshot::VisitCapacity && task->m_streamVisit != draw.visit)) return;
		const int model = source->casterModel(k, true);
		auto *leaf = model >= 0 ? root->Peek_Shadow_Model(model) : nullptr;
		// A prior admission may have destroyed the prepared mesh. Only
		// the freshly resolved binding can supply the current transform.
		if (!leaf || leaf != draw.mesh || !leaf->Is_Plain_Mesh_Of(root)) return;
		const auto *block = Snapshot::ReadTaskVisit(draw.visit, task, draw.revision, epoch);
		if (!block || Snapshot::ReadVisit(draw.visit, &task->m_volume->snapshot) != block ||
			!run.Append(block, leaf->Get_Transform_No_Validity_Check())) return;
		warm(draw, left - i);
	}
}

// A mixed caster can run callbacks between its visibility walk and
// first-pass capture. Reacquire the exact current dynamic owner after
// transform validation. This proves geometry only, never a transform,
// projection, or the eligibility of adjacent leaves.
template<class Draw, class Task, class Volume, class Owns>
bool LiveShadowStream(const Draw *draw, const Task *task, Volume *volume,
	unsigned int capacity, int dynamic, const Owns &owns)
{
	return draw && task && volume && draw->task == task && draw->geometry == volume &&
		draw->revision && draw->revision == task->m_geometryRevision &&
		!task->m_lightIndex && task->m_meshIndex < capacity && task->m_parentShadow &&
		owns(*task->m_parentShadow, task->m_meshIndex) && !volume->staticUploadPending &&
		volume->getVisibleState() == Volume::STATE_VISIBLE && (volume->GetFlags() & dynamic);
}

// Off-screen leaves without any allocated volume must retry projection
// every render. Cache ONLY the world-space sphere from a successful packed
// projection. Its complete inputs are the mesh box, light, floor and FP
// controls. Always test the current camera and fall through to the full
// box path unless the sphere alone proves OUTSIDE. Never cache visibility.
template<unsigned Capacity>
class ShadowCasterSpheres
{
	static_assert(Capacity && !(Capacity & (Capacity - 1)), "Power-of-two sphere slots");
	struct alignas(64) Entry
	{
		float input[10];
		float x, y, z, radius;
		unsigned int controls;
		bool valid;
	};
	static_assert(sizeof(Entry) == 64, "One cache line per projected sphere");
	Entry entries[Capacity] = {};

	// The address is only a distribution hint. Collisions and allocator
	// reuse cannot skip any of the exact input comparisons.
	Entry &Slot(const void *hint)
	{
		const auto bits = reinterpret_cast<std::uintptr_t>(hint);
		return entries[((bits >> 4) ^ (bits >> 16)) & (Capacity - 1)];
	}
	// The native task is 64 bytes. Use consecutive lines for siblings
	// instead of striding through every fourth entry. Give collisions one
	// adjacent alternative within the same fixed storage budget.
	static unsigned int GatherIndex(const void *hint)
	{
		const auto bits = reinterpret_cast<std::uintptr_t>(hint);
		return static_cast<unsigned int>((bits >> 6) ^ (bits >> 18) ^ (bits >> 30)) & (Capacity - 1);
	}
	static unsigned int Alternate(unsigned int index) { return index ^ (Capacity > 1 ? 1u : 0u); }
	static unsigned int Controls() { return _mm_getcsr() & 0xffc0u; }

public:
	void Warm(const void *hint) const
	{
		const auto index = GatherIndex(hint);
		_mm_prefetch(reinterpret_cast<const char *>(&entries[index]), _MM_HINT_T0);
	}

	// Only for a missing volume, after the task revision has advanced.
	// Camera acceptance, ambiguous projections and failed sphere tests
	// must resume full setup, including the ordinary box refinement.
	template<bool Gather = false, class Box, class Vector, class Sphere, class Project, class Outside>
	bool RejectUnbuilt(const void *hint, const Box &box, const Vector &light, float floor, Sphere &sphere,
		bool &matched, const Project &project, const Outside &outside)
	{
		matched = Find<Gather>(hint, box, light, floor, sphere);
		if (matched) return outside(sphere);
		if (!project(sphere) || !outside(sphere)) return false;
		Remember<Gather>(hint, box, light, floor, sphere);
		return true;
	}

	template<bool Gather = false, class Box, class Vector, class Sphere>
	bool Find(const void *hint, const Box &box, const Vector &light, float floor, Sphere &sphere)
	{
		const Entry *entry = Gather ? &entries[GatherIndex(hint)] : &Slot(hint);
		if (!Gather && !entry->valid) return false;
		const unsigned int controls = Controls();
		const float input[] = {box.Center.X, box.Center.Y, box.Center.Z, box.Extent.X, box.Extent.Y,
			box.Extent.Z, light.X, light.Y, light.Z, floor};
		const auto exact = [&](const Entry &candidate) {
			return candidate.valid && candidate.controls == controls &&
				!std::memcmp(candidate.input, input, sizeof(input));
		};
		if (!exact(*entry))
		{
			if (!Gather) return false;
			entry = &entries[Alternate(GatherIndex(hint))];
			if (!exact(*entry)) return false;
		}
		sphere.Init(Vector{entry->x, entry->y, entry->z}, entry->radius);
		return true;
	}

	template<bool Gather = false, class Box, class Vector, class Sphere>
	void Remember(const void *hint, const Box &box, const Vector &light, float floor, const Sphere &sphere)
	{
		const float input[] = {box.Center.X, box.Center.Y, box.Center.Z, box.Extent.X, box.Extent.Y,
			box.Extent.Z, light.X, light.Y, light.Z, floor};
		const float projected[] = {sphere.Center.X, sphere.Center.Y, sphere.Center.Z, sphere.Radius};
		if (!render::shadow_lanes::Finite<true>(input, 10) ||
			!render::shadow_lanes::Finite<true>(projected, 4)) return;
		unsigned int index = GatherIndex(hint);
		if (Gather && entries[index].valid && !entries[Alternate(index)].valid)
			index = Alternate(index);
		Entry &entry = Gather ? entries[index] : Slot(hint);
		std::memcpy(entry.input, input, sizeof(input));
		entry.x = projected[0];
		entry.y = projected[1];
		entry.z = projected[2];
		entry.radius = projected[3];
		entry.controls = Controls();
		entry.valid = true;
	}
};

} // namespace rts
#endif
