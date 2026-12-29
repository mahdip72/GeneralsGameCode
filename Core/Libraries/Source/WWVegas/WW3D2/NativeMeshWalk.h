/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "NativeMeshTaskPage.h"
#ifdef RTS_HAS_MESH_TASK_PAGE
#include "NativeCasterEpoch.h"
#include "NativeMeshTemplates.h"
#include "NativeMeshVisit.h"
#include "Renderer/MeshLightEnvironment.h"
#include <cstddef>
#include <type_traits>
#include <xmmintrin.h>

namespace rts::render {

// All borrows are confined to a single owner-thread HLOD render. The first
// operation that can invoke user code or allocate a task ends the segment.
// Only the generation-checked, pointer-free hidden mask survives a callback.
class RigidWalk
{
	using Light = MeshLightEnvironment;
	static_assert(std::is_standard_layout_v<Light> && std::is_trivially_copyable_v<Light> &&
		sizeof(Light::Directional) == 6 * sizeof(float) &&
		offsetof(Light, lights) == sizeof(int) + sizeof(unsigned) + 3 * sizeof(float) &&
		offsetof(Light, points) == offsetof(Light, lights) + Light::Capacity * sizeof(Light::Directional),
		"Directional light prefix must have no padding");
	const Light *first = nullptr;
	size_t bytes = 0;

	struct Append
	{
		template<class Category, class Polygon, class Mesh>
		bool operator()(Category *category, Polygon *polygon, Mesh *mesh) const
		{
			auto *container = category->container;
			if (container->pendingSkins || category->render_task_head || category->renderingList ||
				category->clearingList || !category->taskPage.CanPushWithoutGrowth()) return false;

			// Match Add_Visible_Texture_Category's exact no-insertion cases.
			// A linked task, skin registration, new list node or page growth
			// must still go through the ordinary Add_Render_Task.
			auto &visible = container->visible_texture_category_list[category->pass];
			if (visible.Peek_Head() != category) {
				auto *node = category->Get_List_Node();
				if (category->idleRigidLimit <= 32 || !node || node->List != &visible) return false;
			}
			if (!category->taskPage.Push(polygon, mesh)) return false;
			++category->renderListEpoch;
			container->AnythingToRender = true;
			return true;
		}
	};

public:
	static bool Enabled()
	{
		if (!performance::UseNativeDefaults()) return false;
		static const bool enabled = performance::IsOne(performance::Option("RTS_RIGID_WALK")) &&
			MeshTaskPageEnabled() && MeshVisitEnabled() &&
			MeshTemplatesEnabled() && MeshStreamEnabled() && MaterialStreamEnabled();
		return enabled;
	}

	enum class Result { Ordinary, Outside, Visible };
	struct LayoutCounts {
		unsigned long long noProof = 0, builds = 0, hits = 0, newFrame = 0, newPose = 0;
		unsigned long long skipped = 0, hidden = 0, visible = 0, outside = 0, declined = 0, cold = 0;
		unsigned long long pushed = 0, consecutive = 0, alternating = 0;
	};
	struct Counts {
		LayoutCounts layout;
		unsigned long long runs = 0, hidden = 0, outside = 0, visible = 0, copies = 0;
		unsigned long long declined = 0, cold = 0;
		unsigned long long packets = 0, singles = 0, continued = 0, individual = 0, individualHot = 0;
	};

	static bool LayoutEnabled()
	{
		if (!performance::UseNativeDefaults()) return false;
		static const bool requested = performance::IsOne(std::getenv("RTS_RIGID_LAYOUT")) &&
			Enabled() && animation::ShadowCasterEpoch::Enabled();
		return requested;
	}

	static bool PacketEnabled()
	{
		if (!performance::UseNativeDefaults()) return false;
		static const bool requested = performance::IsOne(std::getenv("RTS_RIGID_PACKET")) && Enabled();
		return requested;
	}

	// An ordinary leaf outside the walk may also find every page warm.
	// SubmitWalk takes care of the *whole* suffix on its first cold task.
	template<class Mesh, class Renderer>
	static bool SubmitIndividual(Mesh *mesh, const MeshPolygonTemplate<Renderer> &list, Counts *stats)
	{
		if (!list.Ready()) return false;
		if (stats) ++stats->individual;
		const bool hot = list.SubmitWalk(mesh, Append{});
		if (hot && stats) ++stats->individualHot;
		return true;
	}

private:
	template<class Polygon, class Mesh>
	static bool Single(Polygon *polygon, Mesh *mesh, const void *&last, Counts *stats)
	{
		if (stats) ++stats->singles;
		auto *category = polygon->Get_Texture_Category();
		if (last && last == category) {
			// Only page pushes, never insertions or callouts, have occurred
			// since this category's membership was proven. Capacity can
			// still run out, including via a multi-polygon sibling.
			if (category->taskPage.CanPushWithoutGrowth() && category->taskPage.Push(polygon, mesh)) {
				++category->renderListEpoch;
				if (stats) ++stats->continued;
				return true;
			}
		} else if (Append{}(category, polygon, mesh)) {
			last = category;
			return true;
		}
		category->Add_Render_Task(polygon, mesh);
		return false;
	}

	// The caller resolved the live LOD-0 generation after animation and
	// checked every walk barrier. It proves exact owned leaves in this order.
	// Only the binding and the hidden bits may survive a different pose.
	template<class Mesh, class Pointer, class Eligible, class Visibility, class Observe>
	static int RenderLayout(const Pointer *children, unsigned count, int index,
		RigidLayout &layout, unsigned long long generation, unsigned frame, const Eligible &eligible,
		const Visibility &visibility, const Observe &observe, Counts *stats)
	{
		const bool reuse = layout.count == count && (layout.generation == generation ||
			animation::ShadowCasterEpoch::SameBinding(layout.generation, generation));
		if (!reuse) {
			unsigned hidden = 0;
			for (unsigned i = 0; i < count; ++i) {
				auto *mesh = static_cast<Mesh *>(children[i]);
				if (!mesh->Mesh::Is_Not_Hidden_At_All()) hidden |= 1u << i;
			}
			layout.hidden = static_cast<unsigned short>(hidden);
			layout.count = static_cast<unsigned short>(count);
			if (stats) ++stats->layout.builds;
		} else if (stats) {
			++stats->layout.hits;
			if (layout.frame != frame) ++stats->layout.newFrame;
			if (layout.generation != generation) ++stats->layout.newPose;
		}
		layout.generation = generation;
		if (stats) layout.frame = frame;
		const unsigned hidden = layout.hidden;

		// A vehicle often alternates two materials. Keep membership and
		// idle-page proofs only until the first ordinary insertion. Always
		// resolve the current polygon and category, including in a multi-
		// polygon leaf. Every task still retains its own mesh in order.
		const void *last = nullptr, *previous = nullptr;
		const auto append = [&](auto *category, auto *polygon, Mesh *mesh) {
			const bool same = category == last;
			if (same || category == previous) {
				if (!category->taskPage.CanPushWithoutGrowth() || !category->taskPage.Push(polygon, mesh))
					return false;
				++category->renderListEpoch;
				if (stats) ++(same ? stats->layout.consecutive : stats->layout.alternating);
			} else if (!Append{}(category, polygon, mesh)) return false;
			if (!same) {
				previous = last;
				last = category;
			}
			if (stats) ++stats->layout.pushed;
			return true;
		};
		for (; static_cast<unsigned>(index) < count; ++index) {
			auto *mesh = static_cast<Mesh *>(children[index]);
			if (stats && reuse) ++stats->layout.skipped;
			if (hidden & (1u << index)) {
				observe(mesh);
				if (stats) {
					++stats->hidden;
					++stats->layout.hidden;
				}
				continue;
			}
			auto *list = eligible(mesh);
			if (!list || !list->Ready()) break;
			const Result result = visibility(mesh);
			if (result == Result::Ordinary) break;
			if (result == Result::Outside) {
				if (stats) ++stats->layout.outside;
				continue;
			}
			if (stats) ++stats->layout.visible;
			if (!list->SubmitWalk(mesh, append)) {
				// The current suffix ran normally. Growth may even have
				// destroyed the remainder of the borrowed child array.
				if (stats) {
					++stats->cold;
					++stats->layout.cold;
				}
				return index + 1;
			}
		}
		if (static_cast<unsigned>(index) >= count) return -1;
		if (stats) {
			++stats->declined;
			++stats->layout.declined;
		}
		return index;
	}

	template<class Mesh, class Owner, class Visits, class Eligible, class Visibility, class Observe>
	static int RenderPackets(Owner *owner, const Visits &visits, int lod, int index, const Eligible &eligible,
		const Visibility &visibility, const Observe &observe, Counts *stats)
	{
		// A packet gathers only direct reads on exact children. Leave
		// culling, cache writes, hint order, refs and page growth at the
		// original index. Repeated leaves must see earlier writes.
		using List = decltype(eligible(static_cast<Mesh *>(nullptr)));
		using Polygon = std::decay_t<decltype(eligible(static_cast<Mesh *>(nullptr))->Polygons[0])>;
		struct Entry { Mesh *mesh; List list; Polygon single; };
		constexpr unsigned width = 8;
		Entry packet[width];
		const void *last = nullptr;
		for (;;) {
			unsigned size = 0;
			bool end = false;
			for (; size < width; ++size) {
				auto *child = visits.Peek(lod, index + int(size));
				if (!child) { end = true; break; }
				if (!child->Is_Plain_Mesh_Of(owner)) break;
				auto *mesh = static_cast<Mesh *>(child);
				if (!mesh->Mesh::Is_Not_Hidden_At_All()) {
					packet[size] = {mesh, nullptr, nullptr};
					continue;
				}
				auto *list = eligible(mesh);
				if (!list || !list->Ready()) break;
				auto *single = list->Count == 1 ? list->Polygons[0] : nullptr;
				packet[size] = {mesh, list, single};
				// Only embedded storage and a renderer owned by a live
				// template. Do not follow the category before culling.
				_mm_prefetch(reinterpret_cast<const char *>(&mesh->m_localLightEnv), _MM_HINT_T0);
				if (single) _mm_prefetch(reinterpret_cast<const char *>(single), _MM_HINT_T0);
			}
			if (stats && size) ++stats->packets;
			for (unsigned i = 0; i < size; ++i, ++index) {
				const auto &entry = packet[i];
				if (!entry.list) {
					observe(entry.mesh);
					if (stats) ++stats->hidden;
					continue;
				}
				const auto result = visibility(entry.mesh);
				if (result == Result::Outside) continue;
				if (result == Result::Ordinary) {
					if (stats) ++stats->declined;
					return index;
				}
				const bool hot = entry.single ? Single(entry.single, entry.mesh, last, stats) :
					entry.list->SubmitWalk(entry.mesh, Append{});
				if (hot) continue;
				// Growth or insertion may have replaced the owner view,
				// templates or lights. Never touch a queued child again.
				if (stats) ++stats->cold;
				return index + 1;
			}
			if (end) return -1;
			if (size != width) break;
		}
		if (stats) ++stats->declined;
		return index;
	}

public:
	// The owner is an exact HLOD with a prepared child view. Return the
	// first ordinary child index, or -1 when this LOD is exhausted. On a
	// cold insertion even the LOD itself may have changed before return.
	template<class Mesh, class Owner, class Visits, class Info, class Eligible, class Cull, class Observe>
	static int Render(Owner *owner, const Visits &visits, int lod, int index, Info &info,
		const Eligible &eligible, const Cull &cull, const Observe &observe, Counts *stats,
		RigidLayout *layout = nullptr, unsigned frame = 0)
	{
		if (!visits.Ready() || owner->Get_Container() || owner->Are_Sub_Object_Transforms_Dirty() ||
			info.Additional_Pass_Count() || info.Current_Override_Flags() ||
			(_mm_getcsr() & _MM_MASK_MASK) != _MM_MASK_MASK) return index;
		const auto *frustum = info.Camera.Peek_Valid_Frustum();
		if (!frustum) return index;
		if (stats) ++stats->runs;
		RigidWalk walk;
		const auto visibility = [&](Mesh *mesh) {
			// The packed cull cannot call out. Delay the address-only visit
			// hint until it succeeds so an ordinary retry records it once.
			const Result result = cull(mesh, *frustum);
			if (result == Result::Ordinary) return result;
			observe(mesh);
			if (result == Result::Outside) {
				if (stats) ++stats->outside;
				return result;
			}

			// Capture into mesh-owned storage. Queued tasks must see later
			// edits of this mesh, never the first mesh's lighting pointer.
			Light &dest = mesh->m_localLightEnv;
			if (walk.first) {
				if (&dest != walk.first) std::memcpy(&dest, walk.first, walk.bytes);
				mesh->LightEnvironment = &dest;
				if (stats) ++stats->copies;
			} else {
				mesh->LightEnvironment = dest.Capture(info.light_environment);
				if (mesh->LightEnvironment && static_cast<unsigned>(dest.count) <= Light::Capacity &&
					!dest.pointMask) {
					walk.first = &dest;
					walk.bytes = offsetof(Light, lights) + dest.count * sizeof(Light::Directional);
				}
			}
			mesh->m_alphaOverride = info.alphaOverride;
			mesh->m_materialPassAlphaOverride = info.materialPassAlphaOverride;
			mesh->m_materialPassEmissiveOverride = info.materialPassEmissiveOverride;
			if (stats) ++stats->visible;
			return result;
		};

		if (layout && lod == 0 && LayoutEnabled()) {
			unsigned count;
			const auto *children = visits.BorrowLodZero(count);
			if (children && count <= 16 && static_cast<unsigned>(index) < count) {
				const auto generation = owner->Shadow_Caster_Generation();
				if (generation)
					return RenderLayout<Mesh>(children, count, index, *layout, generation, frame,
						eligible, visibility, observe, stats);
				if (stats) ++stats->layout.noProof;
			}
		}
		if (PacketEnabled())
			return RenderPackets<Mesh>(owner, visits, lod, index, eligible, visibility, observe, stats);
		for (;; ++index) {
			auto *child = visits.Peek(lod, index);
			if (!child) return -1;
			if (!child->Is_Plain_Mesh_Of(owner)) break;
			auto *mesh = static_cast<Mesh *>(child);
			if (!mesh->Mesh::Is_Not_Hidden_At_All()) {
				observe(mesh);
				if (stats) ++stats->hidden;
				continue;
			}
			const auto *polygons = eligible(mesh);
			if (!polygons || !polygons->Ready()) break;
			const Result result = visibility(mesh);
			if (result == Result::Ordinary) break;
			if (result == Result::Outside) continue;
			if (!polygons->SubmitWalk(mesh, Append{})) {
				if (stats) ++stats->cold;
				return index + 1;
			}
		}
		if (stats) ++stats->declined;
		return index;
	}
};

}
#endif
