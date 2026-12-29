/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2025 Electronic Arts Inc.
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "WWMath/matrix3d.h"
#include "Lib/NativePerformance.h"
#include "NativeMeshVisit.h"
#include "NativeCasterEpoch.h"
#include <emmintrin.h>
#include <atomic>
#include <cstdlib>
#include <typeinfo>
#include <cstdint>

namespace rts
{
namespace animation
{
// Muzzle flashes ask for the first attached child on the same few bones
// every frame. Keep only array coordinates, never a model or a reference.
// Structural edits invalidate all coordinates because a new earlier match
// can supersede a still-valid later match.
class FirstBoneChild
{
public:
	FirstBoneChild() { Invalidate(); }

	void Invalidate()
	{
		for (auto &slot : Slots) slot.store(0, std::memory_order_relaxed);
	}

	// Invalidate after insertion: a preceding Notify_Added callback can
	// already have repopulated the old coordinates.
	template<class Models, class Node>
	bool Add(Models &models, const Node &node)
	{
		const bool added = models.Add(node);
		Invalidate();
		return added;
	}

	template<class Models>
	void Remove(Models &models, int index)
	{
		models.Delete(index);
		Invalidate();
	}

	template<class Models>
	auto Acquire(int bone, int lodCount, const Models *lods, const Models &additional) const
		-> decltype(additional[0].Model)
	{
		auto *child = Peek(bone, lodCount, lods, additional);
		if (child) child->Add_Ref();
		return child;
	}

	template<class Models>
	auto Peek(int bone, int lodCount, const Models *lods, const Models &additional) const
		-> decltype(additional[0].Model)
	{
		if (lodCount < 0) lodCount = 0;
		auto &slot = Slots[static_cast<unsigned>(bone) % Capacity];
		const unsigned hint = slot.load(std::memory_order_relaxed);
		if (hint) {
			const int group = static_cast<int>(hint >> 16) - 1;
			const int model = hint & 0xffff;
			if (group >= 0 && group <= lodCount) {
				const Models &list = group == lodCount ? additional : lods[group];
				if (model < list.Count()) {
					const auto &node = list[model];
					// A hash collision is a miss. Always use the live pointer.
					if (node.BoneIndex == bone && node.Model) return node.Model;
				}
			}
		}
		// The original order spans every LOD, then additional attachments.
		// Large coordinates are legal but never truncated into a hint.
		for (int group = 0; ; ++group) {
			const Models &list = group == lodCount ? additional : lods[group];
			for (int model = 0; model < list.Count(); ++model) {
				const auto &node = list[model];
				if (node.BoneIndex != bone) continue;
				if (!node.Model) return nullptr;
				if (group < 0xffff && model <= 0xffff)
					slot.store((static_cast<unsigned>(group + 1) << 16) | static_cast<unsigned>(model),
						std::memory_order_relaxed);
				return node.Model;
			}
			if (group == lodCount) break;
		}
		return nullptr;
	}

private:
	// Independent const lookups can share hints. The arrays themselves
	// retain their existing owner-thread mutation contract.
	static constexpr unsigned Capacity = 8;
	mutable std::atomic<unsigned> Slots[Capacity];
};

// Owner-thread muzzle visits only. Entries alias children already held by
// the owner's model arrays. No extra reference survives a visit. Invalidate
// before detach callbacks and after edits, including earlier insertions.
// Ordinary independent const queries still use the coordinate index above.
template<class Child>
class ClientBoneVisits
{
public:
	void Invalidate()
	{
		Index.Invalidate();
		ForgetVisits();
	}

	template<class Models, class Node>
	bool Add(Models &models, const Node &node)
	{
		const bool added = Index.Add(models, node);
		ForgetVisits();
		return added;
	}

	template<class Models>
	void Remove(Models &models, int index)
	{
		Index.Remove(models, index);
		ForgetVisits();
	}

	void Prefetch() const
	{
		for (const auto &slot : Slots)
			if (slot.Model) _mm_prefetch(reinterpret_cast<const char *>(slot.Model), _MM_HINT_T0);
	}

	template<class Models>
	Child *Acquire(int bone, int lodCount, const Models *lods, const Models &additional) const
	{
		return Index.Acquire(bone, lodCount, lods, additional);
	}

	template<class Models>
	Child *AcquireClient(int bone, int lodCount, const Models *lods, const Models &additional)
	{
		auto &slot = Slots[static_cast<unsigned>(bone) % Capacity];
		if (!slot.Valid || slot.Bone != bone) {
			// Peek has no callbacks. Publish before acquiring the caller's
			// reference so no callback can resurrect a detached alias.
			slot = {Index.Peek(bone, lodCount, lods, additional), bone, true};
		}
		Child *child = slot.Model;
		if (child) child->Add_Ref();
		return child;
	}
private:
	void ForgetVisits()
	{
		for (auto &slot : Slots) slot = {};
	}
	FirstBoneChild Index;
	struct Entry { Child *Model; int Bone; bool Valid; };
	static constexpr unsigned Capacity = 4;
	Entry Slots[Capacity]{};
};

// Class_ID is inherited by subclasses that can override the transform,
// visibility or recursion callbacks. Only the concrete mesh is a leaf.
template<class Mesh, class Object>
inline bool IsPlainMesh(const Object &object)
{
#if defined(_CPPRTTI) || defined(__cpp_rtti)
	return typeid(object) == typeid(Mesh);
#else
	return false;
#endif
}

template<class Object>
inline bool CleanMeshParent(bool plainMesh, Object *parent)
{
	// A deeper chain can have dirty ancestors even when its first link is
	// clean. Preserve the ordinary virtual validation for that entire case.
	return plainMesh && parent && !parent->Get_Container() &&
		!parent->Are_Sub_Object_Transforms_Dirty();
}

// Only the concrete HLOD confines edits of its protected arrays to its
// insertion, removal and replacement hooks.
template<class Owner>
inline bool PoseVisitsEnabled(const Owner &owner)
{
#if defined(_CPPRTTI) || defined(__cpp_rtti)
#if defined(_M_ARM64EC)
	static const bool enabled = rts::performance::IsOne(std::getenv("RTS_POSE_VISIT"));
#else
	static const bool enabled = [] {
		// An explicit request for mesh visits has always implied pose
		// visits. A default mesh setting must not override a pose opt-out.
		return rts::performance::IsOne(rts::performance::Option("RTS_POSE_VISIT")) ||
			(rts::performance::IsOne(std::getenv("RTS_MESH_VISIT")) && rts::render::MeshVisitEnabled());
	}();
#endif
	return enabled && typeid(owner) == typeid(Owner);
#else
	return false;
#endif
}

// Owner-thread view of small HLODs, including non-mesh children. The model
// arrays still own the references. Every structural edit invalidates this
// view before a child can be released. Never cache a transform, visibility,
// current LOD or the result of a virtual call here.
template<class Pointer>
class PoseVisits
{
public:
	PoseVisits() = default;
	PoseVisits(const PoseVisits &) = delete;
	PoseVisits &operator=(const PoseVisits &) = delete;
	~PoseVisits() { Invalidate(); }

	void Invalidate()
	{
		Levels = 0;
		if (Wide) {
			std::free(Extra);
			Wide = false;
		}
	}
	bool Ready() const { return Levels && Levels <= MaxLevels; }

	template<class Models>
	void Prepare(int lodCount, const Models *lods, const Models &additional)
	{
		if (Levels) return;
		Levels = MaxLevels + 1; // unsupported until the next topology edit
		if (!lods || lodCount <= 0 || lodCount > MaxLevels) return;
		// Count first, while all arrays are stable and before any callbacks.
		// Preserve the inline footprint for the common six-binding case.
		const int limit = rts::render::MeshVisitEnabled() ? Capacity : Inline;
		int total = 0;
		for (int lod = 0; lod <= lodCount; ++lod) {
			const Models &list = lod < lodCount ? lods[lod] : additional;
			const int count = list.Count();
			if (count < 0 || count > limit - total) return;
			total += count;
			End[lod] = static_cast<unsigned char>(total);
		}
		if (total > Inline) {
			Extra = static_cast<Overflow *>(std::malloc(sizeof(Overflow)));
			if (!Extra) return;
			Wide = true;
		}
		int at = 0;
		for (int lod = 0; lod <= lodCount; ++lod) {
			const Models &list = lod < lodCount ? lods[lod] : additional;
			for (int i = 0; at < End[lod]; ++i, ++at) {
				const auto &node = list[i];
				if (!node.Model || static_cast<unsigned>(node.BoneIndex) > 255) return;
				if (Wide) {
					Extra->Children[at] = node.Model;
					Extra->Bones[at] = static_cast<unsigned char>(node.BoneIndex);
				} else {
					Children[at] = node.Model;
					Bones[at] = static_cast<unsigned char>(node.BoneIndex);
				}
			}
		}
		Levels = static_cast<unsigned char>(lodCount);
	}

	// Only for an uninterrupted owner-thread walk. Any callback or list
	// insertion can invalidate both this span and its length.
	const Pointer *BorrowLodZero(unsigned &count) const
	{
		count = Ready() ? End[0] : 0;
		return count ? ModelPointers() : nullptr;
	}

	// The caller checks Ready before every lookup. A callback can both
	// invalidate and rebuild the view. Resolve the next live list index
	// afresh, exactly as the original nested loops would do.
	Pointer Peek(int lod, int index) const
	{
		if (!Ready() || static_cast<unsigned>(lod) >= Levels ||
			static_cast<unsigned>(index) >= Capacity) return nullptr;
		const int at = (lod ? End[lod - 1] : 0) + index;
		return at < End[lod] ? ModelPointers()[at] : nullptr;
	}

	// Return the next ordinary list index on invalidation, -1 on exhaustion.
	// The additional list follows all LODs, even if a callback adds a LOD.
	template<class Apply>
	int Visit(int lod, Apply &apply) const
	{
		int index = 0;
		while (Ready()) {
			const int list = lod < 0 ? Levels : lod;
			if (lod >= Levels) return -1;
			const int at = (list ? End[list - 1] : 0) + index;
			if (at >= End[list]) return -1;
			// Copy both arguments before apply can discard or replace Extra.
			Pointer child = ModelPointers()[at];
			const int bone = BoneIndices()[at];
			apply(child, bone);
			++index;
		}
		return index;
	}

private:
	friend class MeshPublication;
	static constexpr int Inline = 6, Capacity = 16, MaxLevels = 4;
	struct Overflow {
		Pointer Children[Capacity];
		unsigned char Bones[Capacity];
	};
	union {
		Pointer Children[Inline];
		Overflow *Extra;
	};
	unsigned char Bones[Inline];
	unsigned char End[MaxLevels + 1];
	unsigned char Levels = 0;
	bool Wide = false;
	const Pointer *ModelPointers() const { return Wide ? Extra->Children : Children; }
	const unsigned char *BoneIndices() const { return Wide ? Extra->Bones : Bones; }
};

// Only a callback-free traversal of directly owned leaves may publish.
// A nonzero tree result identifies the entire world pose, including visibility.
// An independent transform, visibility or ownership change revokes it.
class MeshPublication
{
public:
	void Invalidate() { Pose = 0; }

	template<class Pointer>
	void PrefetchLeaves(const PoseVisits<Pointer> &visits, unsigned hinted = 0) const
	{
		if (!visits.Ready()) return;
		const auto *models = visits.ModelPointers();
		// Player hints predict a prefix of the first LOD only. Continue
		// warming every additional model and all other LODs.
		const unsigned first = hinted < visits.End[0] ? hinted : visits.End[0];
		for (unsigned i = first; i < visits.End[visits.Levels]; ++i) {
			const auto *child = models[i];
			_mm_prefetch(reinterpret_cast<const char *>(&child->Bits), _MM_HINT_T0);
			_mm_prefetch(reinterpret_cast<const char *>(&child->Transform[2].W), _MM_HINT_T0);
			_mm_prefetch(reinterpret_cast<const char *>(&child->IsTransformIdentity), _MM_HINT_T0);
		}
	}

	// Without a compact view only a previous all-leaf publication merits
	// the extra reads. Probe a bounded prefix using nonvirtual array access.
	template<class Models>
	void PrefetchLeaves(int lodCount, const Models *lods, const Models &additional, unsigned budget = 6) const
	{
		if (!Pose || !lods || lodCount <= 0 || lodCount > 4) return;
		for (int lod = 0; lod <= lodCount && budget; ++lod) {
			const auto &list = lod < lodCount ? lods[lod] : additional;
			const int count = list.Count();
			for (int i = 0; i < count && budget; ++i, --budget) {
				const auto *child = list[i].Model;
				if (!child) continue;
				_mm_prefetch(reinterpret_cast<const char *>(&child->Bits), _MM_HINT_T0);
				_mm_prefetch(reinterpret_cast<const char *>(&child->Transform[2].W), _MM_HINT_T0);
				_mm_prefetch(reinterpret_cast<const char *>(&child->IsTransformIdentity), _MM_HINT_T0);
			}
		}
	}

	// Keep references to the hierarchy fields. A virtual callback can change
	// the current tree or model list during the ordinary traversal.
	template<class Owner, class Tree, class Models>
	void Update(Owner *owner, Tree *const &tree, const int &lodCount,
		Models *const &lods, Models &additional,
		const PoseVisits<decltype(additional[0].Model)> *visits = nullptr)
	{
		auto visit = [&](auto apply) {
			for (int lod = 0; lod < lodCount; ++lod) {
				int i = visits ? visits->Visit(lod, apply) : 0;
				if (i < 0 || lod >= lodCount) continue;
				for (; i < lods[lod].Count(); ++i) {
					apply(lods[lod][i].Model, lods[lod][i].BoneIndex);
				}
			}
			int i = visits ? visits->Visit(-1, apply) : 0;
			if (i < 0) return;
			for (; i < additional.Count(); ++i) {
				apply(additional[i].Model, additional[i].BoneIndex);
			}
		};
		// Only an existing publication certifies every binding callback-free.
		// Keep first publication and mixed hierarchies on the live traversal.
		const bool enabled = rts::render::MeshVisitEnabled();
		const int count = enabled && visits && visits->Ready() ? visits->End[visits->Levels] : -1;
		auto *stats = enabled ? rts::render::MeshVisitCounts::Current() : nullptr;
		if (stats) {
			if (count < 0) ++stats->fallback;
			else if (count <= 6) ++stats->compact;
			else if (count <= 12) ++stats->medium;
			else ++stats->large;
		}
		auto published = [&](auto apply) {
			if (count < 0) return visit(apply);
			if (stats) {
				++stats->flat;
				stats->bindings += count;
			}
			const auto *models = visits->ModelPointers();
			const auto *bones = visits->BoneIndices();
			for (int i = 0; i < count; ++i) apply(models[i], static_cast<int>(bones[i]));
		};
		const unsigned long long pose = tree ? tree->Skin_Pose_Id() : 0;
		const auto changed = Pose && pose && Pose != pose ? tree->Pose_Changes_Since(Pose) : ~0ull;
		// A valid publication covers every binding across every LOD. A
		// changed pose can leave that entire set untouched (for example,
		// skinned leaves attached only to the unchanged root).
		if (pose && (Pose == pose || (changed != ~0ull && !(changed & Bindings)))) {
			// Culling can refresh bounds between identical poses. Restore the
			// ordinary invalidation without reading pivots or copying matrices.
			if (owner->MeshBoundsRefreshed) {
				published([](auto *child, int) { child->Invalidate_Cached_Bounding_Volumes(); });
				owner->MeshBoundsRefreshed = false;
			}
			Pose = pose;
			return;
		}
		// Pose proves every binding is still an owned, callback-free leaf.
		// Replacing the root or skipping a generation discards the delta
		// but leaves that structural proof intact. Rewrite every binding
		// from the live tree in that case, in the original order.
		if (Pose && pose) {
			if (!(Bindings & ~changed)) {
				// All bindings changed. Preserve order without tracking duplicates.
				published([&](auto *child, int bone) {
					child->Set_Mesh_Bone_Transform(tree->Get_Transform(bone), tree->Get_Visibility(bone));
				});
			} else {
				unsigned long long written = 0;
				const bool refresh = owner->MeshBoundsRefreshed;
				published([&](auto *child, int bone) {
					// Repeated attachments must finish on their last binding.
					// A hash collision only causes a redundant exact write.
					const auto bit = 1ull << ((reinterpret_cast<std::uintptr_t>(child) >> 4) & 63);
					if (static_cast<unsigned>(bone) >= 64 || (changed & (1ull << bone)) || (written & bit)) {
						child->Set_Mesh_Bone_Transform(tree->Get_Transform(bone), tree->Get_Visibility(bone));
						written |= bit;
					} else if (refresh) {
						child->Invalidate_Cached_Bounding_Volumes();
					}
				});
			}
			Pose = pose;
			owner->MeshBoundsRefreshed = false;
			return;
		}
		Invalidate();
		bool allPlain = true;
		unsigned long long bindings = 0;
		visit([&](auto *child, int bone) {
			if (child->AttachedPlainMesh && child->Container == owner) {
				bindings |= static_cast<unsigned>(bone) < 64 ? 1ull << bone : ~0ull;
				child->Set_Mesh_Bone_Transform(tree->Get_Transform(bone), tree->Get_Visibility(bone));
			} else {
				allPlain = false;
				child->Set_Transform(tree->Get_Transform(bone));
				child->Set_Animation_Hidden(!tree->Get_Visibility(bone));
				child->Update_Sub_Object_Transforms();
				// A nested update may have republished during the callbacks.
				Invalidate();
			}
		});
		if (allPlain) {
			Pose = pose;
			Bindings = bindings;
			owner->MeshBoundsRefreshed = false;
		}
	}

private:
	unsigned long long Pose = 0;
	unsigned long long Bindings = 0;
};

// The exact leaf inherits all three operations from RenderObjClass.
// Set_Transform copies all bits and invalidates bounds, even when unchanged.
// Identity uses a bitwise comparison (negative zero is not positive zero).
// Set_Animation_Hidden adjusts one bit. Its recursive update is empty.
inline void WriteMeshTransform(const Matrix3D &source, bool visible, Matrix3D &target,
	bool &identity, unsigned long &bits, unsigned long validBounds, unsigned long animationVisible,
	ShadowCasterEpoch *epoch = nullptr)
{
	static_assert(sizeof(Vector4) == 4 * sizeof(float), "Expected packed matrix rows");
	const __m128 a = _mm_loadu_ps(&source[0].X);
	const __m128 b = _mm_loadu_ps(&source[1].X);
	const __m128 c = _mm_loadu_ps(&source[2].X);
	// Compare the actual destination before every write. A changed pose
	// can publish identical leaves. A duplicate binding can overwrite an
	// earlier bone and must never restore a token revoked by that write.
	if (epoch && epoch->Published()) {
		if (visible != ((bits & animationVisible) != 0)) {
			epoch->Invalidate(ShadowCasterEpoch::AnimationVisibility);
		} else if (!epoch->WorldPending()) {
			// One world difference already dirtied the pose. Later writes
			// still check the animation visibility above on every leaf.
			const __m128 x = _mm_xor_ps(a, _mm_loadu_ps(&target[0].X));
			const __m128 y = _mm_xor_ps(b, _mm_loadu_ps(&target[1].X));
			const __m128 z = _mm_xor_ps(c, _mm_loadu_ps(&target[2].X));
			const __m128i change = _mm_castps_si128(_mm_or_ps(x, _mm_or_ps(y, z)));
			if (_mm_movemask_epi8(_mm_cmpeq_epi8(change, _mm_setzero_si128())) != 0xffff)
				epoch->Invalidate(ShadowCasterEpoch::World);
		}
	}
	_mm_storeu_ps(&target[0].X, a);
	_mm_storeu_ps(&target[1].X, b);
	_mm_storeu_ps(&target[2].X, c);
	const __m128 ax = _mm_xor_ps(a, _mm_setr_ps(1, 0, 0, 0));
	const __m128 by = _mm_xor_ps(b, _mm_setr_ps(0, 1, 0, 0));
	const __m128 cz = _mm_xor_ps(c, _mm_setr_ps(0, 0, 1, 0));
	const __m128i delta = _mm_castps_si128(_mm_or_ps(ax, _mm_or_ps(by, cz)));
	identity = _mm_movemask_epi8(_mm_cmpeq_epi8(delta, _mm_setzero_si128())) == 0xffff;
	bits = (bits & ~(validBounds | animationVisible)) | (visible ? animationVisible : 0);
}
}
}
