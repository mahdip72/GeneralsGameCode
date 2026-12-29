/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

namespace rts {

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
// A pending group spans only the callback-free part of one root walk.
// Hidden meshes do not occupy a slot. Drain before any slow evaluation,
// even when the pending leaves would themselves fit an upload.
template<class Mesh, class Block, unsigned Capacity = 32>
class ShadowCasterGroup
{
	struct Leaf
	{
		int index;
		Mesh *mesh;
		const Block *block;
	};
	Leaf leaves[Capacity];
	unsigned int size = 0;
	bool active;

public:
	enum { Limit = Capacity };
	explicit ShadowCasterGroup(bool enabled) : active(enabled) {}
	bool Active() const { return active; }
	unsigned int Size() const { return size; }

	bool Hold(int index, Mesh *mesh, const Block *block)
	{
		if (!active || !block || size == Capacity) return false;
		leaves[size++] = {index, mesh, block};
		return true;
	}

	template<class Emit>
	void Drain(const Emit &emit)
	{
		active = false;
		for (unsigned int i = 0; i < size; ++i)
			emit(leaves[i].index, leaves[i].mesh, leaves[i].block);
		size = 0;
	}

	// Emit owner changes in ordinary order. Only the output destinations
	// run backwards. If a publication declines, the complete plan is
	// still available for normal capture and no batch cursor was moved.
	template<class Emit, class Write>
	unsigned int Finish(bool complete, unsigned int room, const Emit &emit, const Write &write)
	{
		if (!complete || size > room)
		{
			Drain(emit);
			return 0;
		}
		active = false;
		bool accepted = true;
		for (unsigned int i = 0; i < size; ++i)
		{
			const Leaf &leaf = leaves[i];
			if (accepted)
				accepted = write(leaf.index, leaf.mesh, leaf.block, size - 1 - i);
			else
				emit(leaf.index, leaf.mesh, leaf.block);
		}
		const unsigned int draws = accepted ? size : 0;
		size = 0;
		return draws;
	}
};
#endif

// Stack storage for one root and one callback-free segment. A manifest
// can reject a pose after the complete live binding gather. In that case
// the ordinary walk can keep the addresses but must repeat all ownership,
// visibility and projection checks. Never share these with a later caster.
template<int Capacity, class Base>
struct ShadowVolumeBindings
{
	Base *leaves[Capacity];
	int gathered = 0;
	// Only the dynamic entries since the last possible callback can
	// start the immediate reverse walk without looking up their owner.
	unsigned int tail = 0;
};

// The ordinary prefix stops at the first static leaf or change in pose.
// Warm the same live bindings but keep walking after a slow update. Bounds
// and buffer callbacks may change ANY later binding, so never save a leaf
// across such a call. A retired walk may no longer even own the root.
template<int Capacity, class Base, class Mesh, class Root, class Index, class Warm,
	class Plain, class Ready, class Emit, class KeepStatic, class Update>
int VisitShadowVolumeLanes(Root *root, int count, const Index &index, const Warm &warm,
	const Plain &plain, const Ready &ready, const Emit &emit, const KeepStatic &keepStatic, const Update &update,
	ShadowVolumeBindings<Capacity, Base> &bindings, int first = 0)
{
	// A fused prefix has already advanced and queued [0, first).
	// Never revisit it, including when this gather itself declines.
	const bool gathered = !first && bindings.gathered == count;
	// Consume the gather before any early exit or callback. Only a
	// complete, callback-free walk can return it for manifest seeding.
	bindings.gathered = 0;
	bindings.tail = 0;
	if (count <= 0 || count > Capacity || root->Get_Container() ||
		root->Are_Sub_Object_Transforms_Dirty()) return first;

	auto &leaves = bindings.leaves;
	if (!gathered)
	{
		for (int i = first; i < count; ++i)
		{
			const int model = index(i);
			if (model < 0) return first;
			leaves[i] = root->Peek_Shadow_Model(model);
			if (leaves[i]) warm(i, leaves[i]);
		}
	}

	bool refresh = false;
	unsigned int tail = 0;
	for (int i = first; i < count; ++i)
	{
		const int model = refresh ? index(i) : 0;
		if (model < 0) return i;
		Base *object = refresh ? root->Peek_Shadow_Model(model) : leaves[i];
		if (!object) continue;
		if (!plain(*object) || object->Get_Container() != root) return i;
		if (!object->Base::Is_Not_Hidden_At_All()) continue;
		Mesh *mesh = static_cast<Mesh *>(object);
		if (ready(i, mesh))
		{
			emit(i, mesh);
			if (refresh) ++tail;
		}
		// A successful static visit must commit in forward order without
		// any callbacks. It contributes no entry to the dynamic plan.
		else if (!keepStatic(i, mesh))
		{
			tail = 0;
			if (!update(i, mesh)) return -1;
			if (root->Get_Container() || root->Are_Sub_Object_Transforms_Dirty()) return i + 1;
			refresh = true;
		}
	}
	if (!refresh && !first) bindings.gathered = count;
	else bindings.tail = tail;
	return count;
}

} // namespace rts
