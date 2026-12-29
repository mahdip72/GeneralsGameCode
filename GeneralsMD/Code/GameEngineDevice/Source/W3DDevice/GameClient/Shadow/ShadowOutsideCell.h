/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include "ShadowCasterRun.h"
#include <cmath>
#include <cstring>
#include <climits>
#include <emmintrin.h>

namespace rts {

// A separating plane for a region of inputs, never an object visibility
// flag. The task must still be unallocated and have advanced its revision.
// The region can cover siblings, or a changed pose after a logic tick.
class ShadowOutsideCell
{
	float x, y, z;
	float light[3], plane[4];
	unsigned int controls;
	unsigned int index = 6, attempted = 0, retry = 1;

	static __m128 Magnitude(__m128 value)
	{
		return _mm_andnot_ps(_mm_castsi128_ps(_mm_set1_epi32(INT_MIN)), value);
	}

	template<class Box>
	static bool Covers(const Box &box, float top, float floor, float cx, float cy, float cz)
	{
		const __m128 center = _mm_setr_ps(box.Center.X, box.Center.Y, top, top);
		const __m128 delta = _mm_sub_ps(center, _mm_setr_ps(cx, cy, cz, floor));
		const __m128 size = _mm_setr_ps(box.Extent.X, box.Extent.Y, 0.f, 0.f);
		const __m128 reach = _mm_add_ps(Magnitude(delta), Magnitude(size));
		return _mm_movemask_ps(_mm_cmple_ps(reach, _mm_setr_ps(16.f, 16.f, 8.f, 16.f))) == 15;
	}

public:
	// Outside invokes the very same plane/sphere test as the ordinary
	// frustum walk. A hit for any one of the six planes is sufficient.
	template<class Box, class Vector, class Plane, class Outside>
	bool Reject(unsigned int epoch, const Box &box, const Vector &sun, float floor,
		const Plane (&planes)[6], const Outside &outside)
	{
		static_assert(sizeof(Plane) == sizeof(plane) && sizeof(Vector) == sizeof(light),
			"packed frustum plane and light");
		const unsigned int mode = _mm_getcsr() & 0xffc0U;
		if ((mode & 0x7f80U) != 0x1f80U) return false; // nearest, all traps masked
		const float top = box.Center.Z + box.Extent.Z;
		if (index < 6 && controls == mode && !std::memcmp(light, &sun, sizeof(light)) &&
			!std::memcmp(plane, &planes[index], sizeof(plane)) && Covers(box, top, floor, x, y, z))
			return true;

		// Near the frustum edge, avoid repeatedly searching all six
		// planes when only the exact projection can separate. Delaying
		// a search always means doing the full ordinary test instead.
		if (epoch - attempted < retry) return false;
		attempted = epoch;
		const bool found = Seed(box, sun, floor, top, mode, planes, outside);
		retry = found ? 1u : 4u;
		return found;
	}

private:
	template<class Box, class Vector, class Plane, class Outside>
#if defined(_MSC_VER)
	__declspec(noinline)
#endif
	bool Seed(const Box &box, const Vector &sun, float floor, float top, unsigned int mode,
		const Plane (&planes)[6], const Outside &outside)
	{
		const float cx = box.Center.X, cy = box.Center.Y;
		const __m128 anchor = _mm_setr_ps(cx, cy, top, 0.f);
		const __m128 source = _mm_setr_ps(sun.X, sun.Y, sun.Z, 0.f);
		if (_mm_movemask_ps(_mm_cmple_ps(Magnitude(anchor), _mm_set1_ps(32768.f))) != 15 ||
			_mm_movemask_ps(_mm_cmple_ps(Magnitude(source), _mm_set1_ps(65536.f))) != 15 ||
			sun.Z - top < 512.f || !Covers(box, top, floor, cx, cy, top)) return false;

		// Covers bounds all four top corners within +/-17 in XY and
		// +/-9 in Z, including the subtract/re-add of corner 3. Each
		// rounded coordinate operation here costs at most 1/128 unit.
		// In ProjectShadowBounds, dz is negative, |dz| >= 502 and the
		// length squared is in [2^17, 2^35]. The same positive inverse
		// length multiplies dx and dz. Their rounded products, division
		// and final multiplication cost < 2^-19 relative error for normal
		// terms. Underflows contribute < 2^-90 absolute displacement.
		// Inflate the 16-unit drop to 17 and give every endpoint another
		// unit of slack. The real projection still runs on any doubt.
		const float slope = 17.f / (sun.Z - top - 10.f);
		const auto positive = [](float v) { return v > 0.f ? v : 0.f; };
		const float lx = cx - 18.f - slope * positive(sun.X - cx + 18.f);
		const float hx = cx + 18.f + slope * positive(cx - sun.X + 18.f);
		const float ly = cy - 18.f - slope * positive(sun.Y - cy + 18.f);
		const float hy = cy + 18.f + slope * positive(cy - sun.Y + 18.f);
		const float lz = top - 27.f, hz = top + 10.f;
		// Every projected AABox center lies inside this envelope, and
		// each half-span is bounded by the envelope's half-span. Use
		// the worst center for the plane and the largest possible radius.
		const float dx = hx - lx, dy = hy - ly, dz = hz - lz;
		const float radius = 0.5f * std::sqrt(dx*dx + dy*dy + dz*dz) + 1.f;
		// If the camera moved, the same plane often still separates.
		const unsigned int first = index < 6 ? index : 0;
		for (unsigned int probe = 0; probe < 6; ++probe)
		{
			const unsigned int i = !probe ? first : probe == first ? 0 : probe;
			const auto &p = planes[i];
			const __m128 coefficients = _mm_setr_ps(p.N.X, p.N.Y, p.N.Z, p.D);
			if (_mm_movemask_ps(_mm_cmple_ps(Magnitude(coefficients),
				_mm_setr_ps(2.f, 2.f, 2.f, 1048576.f))) != 15) continue;
			const Vector center{p.N.X < 0.f ? hx : lx, p.N.Y < 0.f ? hy : ly, p.N.Z < 0.f ? hz : lz};
			if (!outside(p, center, radius)) continue;
			x = cx; y = cy; z = top;
			std::memcpy(light, &sun, sizeof(light));
			std::memcpy(plane, &p, sizeof(plane));
			controls = mode;
			index = i;
			return true;
		}
		return false;
	}
};

// A caster-local table of pure projection results for unallocated slots.
// No binding, transform, mesh visibility flag or pointer outlives a walk. In
// particular, hierarchy coherence alone cannot certify a mesh's live box.
class ShadowAbsentRange
{
	enum { Capacity = 16 };
	struct Sphere { float x, y, z, radius; };
	unsigned int controls = 0, projected = 0, rejected = 0;
	float common[4];
	unsigned char camera[6 * 16];
	unsigned char boxes[Capacity][24];
	Sphere spheres[Capacity];

	template<class Vector, class Plane>
	bool Begin(unsigned int mode, const Vector &light, float floor, const Plane (&planes)[6])
	{
		static_assert(sizeof(Vector) == 12 && sizeof(planes) == sizeof(camera), "Packed light and planes");
		const float values[] = {light.X, light.Y, light.Z, floor};
		const bool changed = mode != controls || std::memcmp(common, values, sizeof(values));
		// CollisionMath's sphere/frustum test consults exactly these six
		// planes. A moved camera can still use a projected sphere, never
		// a previous classification. Compare signed zeros bit for bit.
		if (changed || std::memcmp(camera, planes, sizeof(camera)))
		{
			for (const auto &p : planes)
				if (!std::isfinite(p.N.X) || !std::isfinite(p.N.Y) ||
					!std::isfinite(p.N.Z) || !std::isfinite(p.D)) return false;
			if (changed)
			{
				for (float v : values) if (!std::isfinite(v)) return false;
				std::memcpy(common, values, sizeof(values));
				controls = mode;
				projected = 0;
			}
			std::memcpy(camera, planes, sizeof(camera));
			rejected = 0;
		}
		return true;
	}

public:
	enum Result { Retry, Exact, Retested, Projected };

private:
	template<class Box, class Vector, class Outside>
	Result Reject(int k, const Box &live, const Vector &light, float floor, const Outside &outside)
	{
		static_assert(sizeof(Box) == sizeof(boxes[0]), "Packed world bounds");
		const unsigned int bit = 1u << k;
		if ((projected & bit) && !std::memcmp(boxes[k], &live, sizeof(live)))
		{
			if (rejected & bit) return Exact;
			const auto &s = spheres[k];
			if (!outside(Vector{s.x, s.y, s.z}, s.radius)) return Retry;
			rejected |= bit;
			return Retested;
		}

		Box box(live);
		float scale;
		if (!ProjectShadowBounds(box, light, floor, scale)) return Retry;
		const float radius = box.Extent.Length();
		if (!std::isfinite(radius) || !outside(box.Center, radius)) return Retry;
		std::memcpy(boxes[k], &live, sizeof(live));
		spheres[k] = {box.Center.X, box.Center.Y, box.Center.Z, radius};
		projected |= bit;
		rejected |= bit;
		return Projected;
	}

public:
	// Only for an exact HLod and its direct plain meshes. Gather live
	// bindings to overlap their cache misses. A dirty hierarchy, special
	// mesh, allocated slot or possible visibility ends the range BEFORE
	// that task advances. Discard the entire unconsumed gather on return.
	template<class Base, class Root, class Task, int N, class Index, class Vector, class Plane,
		class Warm, class Outside, class Advance>
	int Visit(Root *root, int first, int count, Task (&tasks)[N], const Index &index,
		const Vector &light, float zoffset, const Plane (&planes)[6], const Warm &warm,
		const Outside &outside, const Advance &advance)
	{
		if (!root || first < 0 || first >= count || count > N || count > Capacity ||
			root->Get_Container() || root->Are_Sub_Object_Transforms_Dirty() ||
			root->Get_Lod_Count() <= 0) return first;
		Base *leaves[Capacity];
		int end = first;
		for (; end < count; ++end)
		{
			const auto &task = tasks[end];
			if (task.m_volume || task.m_vertexSlot || task.m_indexSlot) break;
			const int model = index(end);
			if (model < 0) break;
			leaves[end] = root->Peek_Shadow_Model(model);
			if (leaves[end]) warm(leaves[end]);
		}
		bool begun = false;
		float floor = 0.f;
		for (int k = first; k < end; ++k)
		{
			Base *leaf = leaves[k];
			if (!leaf) continue;
			if (!leaf->Is_Plain_Mesh_Of(root)) return k;
			if (!leaf->Base::Is_Not_Hidden_At_All()) continue;
			if (!begun)
			{
				// As in the ordinary walk, no root position or arithmetic
				// for a range containing only null or hidden meshes.
				const unsigned int mode = _mm_getcsr() & 0xffc0u;
				if ((mode & 0x7f80u) != 0x1f80u) return k; // nearest, all traps masked
				floor = root->Get_Position().Z - zoffset;
				if (!Begin(mode, light, floor, planes)) return k;
				begun = true;
			}
			// Get_Transform is a no-op validation for this clean direct
			// child. The live getter still refreshes invalid mesh bounds
			// and sets the parent's MeshBoundsRefreshed bit as usual.
			const auto &box = leaf->Base::Get_Bounding_Box();
			const Result result = Reject(k, box, light, floor, outside);
			if (result == Retry) return k;
			advance(k, result);
		}
		return end;
	}
};

} // namespace rts
#endif
