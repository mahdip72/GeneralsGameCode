/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2025 Electronic Arts Inc.
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include <cstdlib>
#include "Lib/NativePerformance.h"

namespace rts { namespace render {

inline bool CategoryStreamEnabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
	if (!performance::UseNativeDefaults()) return false;
	static const bool requested = performance::IsOne(performance::Option("RTS_CATEGORY_STREAM"));
	return requested;
#else
	return false;
#endif
}

// Only for a callback-free continuation on the category owner. Keep the
// pending tail strongly referenced and retire each successful append in
// encounter order. Publish both lists together before returning to code
// that can call out, even on an exceptional exit.
template<class Task, class Append>
unsigned ConsumeCategoryRun(Task *&pending, Task *&idle, unsigned &count, unsigned limit, Append append)
{
	struct Run {
		Task *&pending, *&idle;
		unsigned &count;
		Task *next, *empty;
		unsigned retired;
		~Run()
		{
			if (!retired) return;
			pending = next;
			idle = empty;
			count += retired;
		}
	} run{pending, idle, count, pending, idle, 0};
	const unsigned room = limit - count;
	while (run.next && run.retired < room && append(run.next)) {
		Task *task = run.next;
		run.next = task->Get_Next_Visible();
		task->Set_Next_Visible(run.empty);
		run.empty = task;
		++run.retired;
		task->Detach()->Release_Ref(); // Append proved a non-final reference.
	}
	return run.retired;
}

inline bool MeshStreamEnabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	static const bool enabled = performance::IsOne(performance::Option("RTS_MESH_STREAM"));
	return enabled;
#else
	return false;
#endif
}

inline bool MeshLanesEnabled()
{
	static const bool enabled = performance::IsOne(performance::Option("RTS_MESH_LANES"));
	return enabled;
}

inline bool RigidLanesEnabled()
{
	static const bool enabled = performance::IsOne(performance::Option("RTS_RIGID_LANES"));
	return enabled;
}

template<class Mesh>
bool MeshLaneHierarchyReady(Mesh *mesh)
{
	// Exactly the no-callback case of Validate_Transform_On_Read. Both
	// container reads and the dirty-bit query are nonvirtual in WW3D.
	if (!mesh->Is_Attached_Plain_Mesh()) return false;
	auto *parent = mesh->Get_Container();
	return parent && !parent->Get_Container() && !parent->Are_Sub_Object_Transforms_Dirty();
}

inline bool MeshTemplatesEnabled()
{
	static const bool enabled = [] {
		const char *option = rts::performance::Option("RTS_MESH_TEMPLATES");
		return option && option[0] == '1' && !option[1];
	}();
	return enabled;
}

// The model owns its polygon renderers. Their constructors are the only
// insertions into its list, and both append. A failed or partial recording
// stays cold until a new registration starts from the empty list.
template<class Renderer>
class MeshPolygonTemplate
{
public:
	template<class List>
	void Register(List &list, Renderer *renderer)
	{
		const bool empty = list.Is_Empty();
		const bool added = list.Add_Tail(renderer);
		if (empty) Count = 0;
		if (!added || (!empty && !Count) || Count == Capacity) {
			Invalidate();
			return;
		}
		Polygons[Count++] = renderer;
	}

	void Invalidate() { Count = 0; }

	// A recording starts at the first successful insertion. Both the
	// unregister drain and individual polygon destruction invalidate first.
	bool Ready() const { return Count != 0; }

	// Only ordinary concrete meshes enter here. Add_Render_Task retains
	// the mesh at each original insertion. Texture/material replacements
	// can move polygons between categories without changing list order.
	template<class Mesh>
	bool Submit(Mesh *mesh) const
	{
		if (!Count) return false;
		SubmitFrom(0, mesh);
		return true;
	}

	// As in Submit, resolve each category at its own insertion. On the
	// first cold task finish the exact remaining suffix normally. The
	// caller must then discard its traversal and lighting proofs.
	template<class Mesh, class Append>
	bool SubmitWalk(Mesh *mesh, const Append &append) const
	{
		if (!Count) return false;
		for (unsigned i = 0; i < Count; ++i) {
			Renderer *polygon = Polygons[i];
			if (!append(polygon->Get_Texture_Category(), polygon, mesh)) {
				SubmitFrom(i, mesh);
				return false;
			}
		}
		return true;
	}

	// Resolve the current head's container before inserting any tasks.
	// Skins share the polygon order but need one additional publication
	// after the last insertion, even if several categories were involved.
	template<class Mesh, class Publish>
	bool SubmitSkin(Mesh *mesh, const Publish &publish) const
	{
		if (!Count) return false;
		auto *container = Polygons[0]->Get_Texture_Category()->Get_Container();
		Submit(mesh);
		publish(container, mesh);
		return true;
	}

private:
	// The owner walk may stage a registered single renderer until the
	// first cold insertion. Its category is still read on submission.
	friend class RigidWalk;

	template<class Mesh>
	void SubmitFrom(unsigned i, Mesh *mesh) const
	{
		for (; i < Count; ++i) {
			Renderer *polygon = Polygons[i];
			polygon->Get_Texture_Category()->Add_Render_Task(polygon, mesh);
		}
	}

	static constexpr unsigned Capacity = 4;
	unsigned Count = 0;
	Renderer *Polygons[Capacity];
};

} }
