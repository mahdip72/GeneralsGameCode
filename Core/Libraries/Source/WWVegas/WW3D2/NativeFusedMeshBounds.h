/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "NativeW3DMeshVisibility.h"

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
namespace rts::render {

// Cache the arithmetic only. The live leaf must still publish its own
// bounds and parent validity, including on an outside result.
template<unsigned Capacity>
class FusedMeshBounds
{
	using Planes = mesh_bounds::MeshFrustum;
	using Transformed = mesh_bounds::Transformed;
	static constexpr unsigned Outside = 1u << 31;
	static constexpr unsigned ViewMask = Outside - 1;
	struct alignas(64) Slot {
		unsigned view, status;
		unsigned char matrix[48], lo[12], hi[12], sphere[12];
		float xyz[9];
	};
	static_assert(sizeof(Matrix3D) == 48 && sizeof(Vector3) == 12 && sizeof(Slot) == 128);
	static_assert(Capacity && !(Capacity & (Capacity - 1)));
	Slot slots[Capacity] = {};
	unsigned view = 0;
	unsigned char last[sizeof(Planes)];

	unsigned Observe(const Planes &planes)
	{
		// Compare only the prepared coefficients, including signed zeros.
		// Prepare initializes all seven columns and both tails. No camera
		// address, lifetime, scene frame or transform revision is a key.
		static_assert(sizeof(Planes) == (7 * 4 + 2 * 9) * sizeof(float));
		if (view && !std::memcmp(last, &planes, sizeof(last))) return view;
		if (view == ViewMask) return 0; // Never alias an older view on wrap.
		std::memcpy(last, &planes, sizeof(last));
		return ++view;
	}

public:
	struct Counts {
		unsigned long long views = 0, changes = 0, empty = 0, camera = 0, world = 0;
		unsigned long long local = 0, status = 0, hits = 0, outside = 0, declined = 0;
	};

	// Create a fresh span for one ordinary leaf or one callback-free
	// RigidWalk. Growth, insertion and virtual calls all end that walk.
	class Span
	{
		FusedMeshBounds *owner;
		unsigned view = 0;
	public:
		explicit Span(FusedMeshBounds *table) : owner(table) {}

		// Keep the normal, disabled path a direct call to the existing
		// fused kernel, without entering the lookup or observing a view.
		template<class Publish>
		WWINLINE MeshBoundsCull Resolve(unsigned id, const Planes &planes, const Matrix3D &world,
			const Vector3 &lo, const Vector3 &hi, const Vector3 &sphere, const Publish &publish, Counts *counts)
		{
			if (!owner) return TransformAndCullMeshBounds(planes, world, lo, hi, sphere, publish);
			return Lookup(id, planes, world, lo, hi, sphere, publish, counts);
		}

	private:
		template<class Publish>
		MeshBoundsCull Lookup(unsigned id, const Planes &planes, const Matrix3D &world,
			const Vector3 &lo, const Vector3 &hi, const Vector3 &sphere, const Publish &publish, Counts *counts)
		{
			if (!view) {
				const unsigned previous = owner->view;
				view = owner->Observe(planes);
				if (counts) {
					++counts->views;
					if (view != previous) ++counts->changes;
				}
				if (!view) return TransformAndCullMeshBounds(planes, world, lo, hi, sphere, publish);
			}

			// The sequential debug ID selects storage only. Even a reused
			// ID must match every live operand of the fused calculation.
			auto &slot = owner->slots[id & (Capacity - 1)];
			if ((slot.view & ViewMask) != view) {
				if (counts) ++(slot.view ? counts->camera : counts->empty);
			} else if (std::memcmp(slot.matrix, &world, sizeof(slot.matrix))) {
				if (counts) ++counts->world;
			} else if (std::memcmp(slot.lo, &lo, sizeof(lo)) || std::memcmp(slot.hi, &hi, sizeof(hi)) ||
				std::memcmp(slot.sphere, &sphere, sizeof(sphere))) {
				if (counts) ++counts->local;
			} else if (slot.status != _mm_getcsr()) {
				if (counts) ++counts->status;
			} else {
				// Successful transforms mask all exceptions. The previous
				// output MXCSR already contains every sticky bit this exact
				// transform and short-circuit plane walk would set.
				const auto *v = slot.xyz;
				publish(Transformed{_mm_loadu_ps(v), _mm_loadu_ps(v + 3), _mm_set_ps(0, v[8], v[7], v[6])});
				const bool outside = (slot.view & Outside) != 0;
				if (counts) {
					++counts->hits;
					if (outside) ++counts->outside;
				}
				return outside ? MeshBoundsCull::Outside : MeshBoundsCull::Visible;
			}

			const auto result = TransformAndCullMeshBounds(planes, world, lo, hi, sphere,
				[&](const Transformed &out) {
					publish(out);
					std::memcpy(slot.xyz, &out.point, 12);
					std::memcpy(slot.xyz + 3, &out.center, 12);
					std::memcpy(slot.xyz + 6, &out.extent, 12);
				});
			if (result == MeshBoundsCull::Ordinary) {
				if (counts) ++counts->declined;
				return result;
			}
			std::memcpy(slot.matrix, &world, sizeof(world));
			std::memcpy(slot.lo, &lo, sizeof(lo));
			std::memcpy(slot.hi, &hi, sizeof(hi));
			std::memcpy(slot.sphere, &sphere, sizeof(sphere));
			slot.status = _mm_getcsr();
			slot.view = view | (result == MeshBoundsCull::Outside ? Outside : 0);
			return result;
		}
	};
};

} // namespace rts::render
#endif
