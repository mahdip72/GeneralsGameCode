/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Renderer/ShadowVolumeUploadBatch.h"
#include <cassert>
#include <cmath>
#if defined(_M_X64) || defined(__x86_64__)
#include <cfloat>
#include <cstring>
#include <xmmintrin.h>
#endif

namespace rts {

#if defined(_M_X64) || defined(__x86_64__)
// One lane per top corner. Keep the original subtraction and re-addition
// for the fourth corner, the two divisions and each intermediate rounding.
// The extrusion factor also drives the actual strip, so an approximate
// reciprocal or a cancelled normalization would change the geometry.
template<class Box, class Vector>
inline bool ProjectShadowBounds(Box &box, const Vector &light, float floor, float &extrusion)
{
	const float x0 = box.Center.X + box.Extent.X;
	const float y0 = box.Center.Y + box.Extent.Y;
	const float z0 = box.Center.Z + box.Extent.Z;
	const float x1 = x0 - 2.0f * box.Extent.X;
	const float y2 = y0 - 2.0f * box.Extent.Y;
	const float x3 = x1 + 2.0f * box.Extent.X;
	__m128 x = _mm_setr_ps(x0, x1, x1, x3);
	__m128 y = _mm_setr_ps(y0, y0, y2, y2);
	__m128 z = _mm_set1_ps(z0);
	const __m128 dx = _mm_sub_ps(x, _mm_set1_ps(light.X));
	const __m128 dy = _mm_sub_ps(y, _mm_set1_ps(light.Y));
	const __m128 dz = _mm_sub_ps(z, _mm_set1_ps(light.Z));
	const __m128 square = _mm_add_ps(_mm_add_ps(_mm_mul_ps(dx, dx), _mm_mul_ps(dy, dy)), _mm_mul_ps(dz, dz));
	const __m128 limit = _mm_set1_ps(FLT_MAX);
	if (z0 == light.Z || _mm_movemask_ps(_mm_and_ps(_mm_cmpgt_ps(square, _mm_setzero_ps()),
		_mm_cmple_ps(square, limit))) != 15) return false;

	const __m128 length = _mm_div_ps(_mm_set1_ps(1.0f), _mm_sqrt_ps(square));
	const __m128 rayZ = _mm_mul_ps(dz, length);
	const __m128 scale = _mm_andnot_ps(_mm_set1_ps(-0.0f),
		_mm_div_ps(_mm_set1_ps(z0 - floor), rayZ));
	__m128 px = _mm_add_ps(x, _mm_mul_ps(_mm_mul_ps(dx, length), scale));
	__m128 py = _mm_add_ps(y, _mm_mul_ps(_mm_mul_ps(dy, length), scale));
	__m128 pz = _mm_add_ps(z, _mm_mul_ps(rayZ, scale));
	const __m128 factors = _mm_mul_ps(scale, length);
	if (_mm_movemask_ps(_mm_and_ps(_mm_cmple_ps(scale, limit), _mm_cmple_ps(factors, limit))) != 15)
		return false;

	// AABoxClass::Init retains the earlier value on ties, including signed
	// zero. SSE min/max return the second operand on ties, so place
	// earlier corners second at each level of the reduction.
	__m128 w = _mm_setzero_ps(), pw = w;
	_MM_TRANSPOSE4_PS(x, y, z, w);
	_MM_TRANSPOSE4_PS(px, py, pz, pw);
	const __m128 topLo = _mm_min_ps(_mm_min_ps(w, z), _mm_min_ps(y, x));
	const __m128 topHi = _mm_max_ps(_mm_max_ps(w, z), _mm_max_ps(y, x));
	const __m128 lo = _mm_min_ps(_mm_min_ps(_mm_min_ps(pw, pz), _mm_min_ps(py, px)), topLo);
	const __m128 hi = _mm_max_ps(_mm_max_ps(_mm_max_ps(pw, pz), _mm_max_ps(py, px)), topHi);
	const __m128 sum = _mm_add_ps(hi, lo);
	const __m128 span = _mm_sub_ps(hi, lo);
	if (_mm_movemask_ps(_mm_and_ps(_mm_cmple_ps(_mm_andnot_ps(_mm_set1_ps(-0.0f), sum), limit),
		_mm_cmple_ps(span, limit))) != 15) return false;

	float center[4], extent[4], scales[4];
	const __m128 half = _mm_set1_ps(0.5f);
	_mm_storeu_ps(center, _mm_mul_ps(sum, half));
	_mm_storeu_ps(extent, _mm_mul_ps(span, half));
	_mm_storeu_ps(scales, factors);
	box.Center = Vector{center[0], center[1], center[2]};
	box.Extent = Vector{extent[0], extent[1], extent[2]};
	extrusion = scales[0];
	for (unsigned int i = 1; i < 4; ++i)
		if (scales[i] > extrusion) extrusion = scales[i];
	return true;
}
#endif

// The manager always publishes the newest task as its head. In a complete
// plan neither pass follows the intrusive links. Reconstruct them once, in
// original prepend order, before the first overflowing caster can use them.
template<class Entry, unsigned Capacity>
class ShadowCasterPlan : private render::ShadowVolumePassPlan<Entry, Capacity>
{
	using Base = render::ShadowVolumePassPlan<Entry, Capacity>;
public:
	using Base::Size;
	using Base::VisitReverse;

	void Begin(bool enabled, bool deferLinks = false)
	{
		Base::Begin(enabled);
		deferred = enabled && deferLinks;
	}

	// Check completeness through an empty suffix. Size alone cannot
	// distinguish a disabled or retired plan from an empty live one.
	bool CanAppend(unsigned int count) const
	{
		auto empty = [](const Entry &) { return false; };
		return count <= Capacity - Base::Size() && Base::VisitReverse(Base::Size(), empty);
	}

	// The caller checked CanAppend for the entire caster before changing
	// any owner. There are no callbacks between that check and the last
	// append. Deferred links need only the final head, even on a declined
	// grouped write. Immediate links still prepend every task in order.
	template<class SetHead>
	void AppendReserved(const Entry &entry, unsigned int reverseOffset, const SetHead &setHead)
	{
		assert(CanAppend(reverseOffset + 1));
		Base::Append(entry);
		if (!deferred || !reverseOffset) setHead(entry.task, !deferred);
	}

	bool AppendAndNeedsLink(const Entry &entry)
	{
		if (deferred && Base::Size() == Capacity) RestoreLinks();
		Base::Append(entry);
		return !deferred;
	}

private:
	void RestoreLinks()
	{
		const Entry *previous = nullptr;
		auto link = [&](const Entry &older) {
			if (previous) previous->task->m_nextTask = older.task;
			previous = &older;
			return true;
		};
		Base::VisitReverse(0, link);
		if (previous) previous->task->m_nextTask = nullptr;
		deferred = false;
	}

	bool deferred = false;
};

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
// A complete first-pass caster already has a fixed, forward-ordered entry
// in the second-pass plan. Point the reverse upload lanes there instead
// of copying task, geometry and revision into three separate arrays.
// The ordinary stream visit ids never use the high bit. Only a committed
// range is readable. A failed write leaves the batch cursor unchanged.
template<class Entry, unsigned Capacity>
class ShadowCasterPage
{
	const Entry *first = nullptr;
	unsigned int epoch = 0, committed = 0;

public:
	enum : unsigned int { Marker = 0x8000u };
	static_assert(Capacity <= Marker, "Caster plan ordinal fits the tagged lane");

	static bool Tagged(unsigned int lane) { return (lane & Marker) != 0; }
	static unsigned int Vertices(unsigned int shape) { return shape & 0xffffu; }
	static unsigned int Indices(unsigned int shape) { return shape >> 16; }

	static bool Encode(unsigned int ordinal, unsigned int vertices, unsigned int indices,
		unsigned short &lane, unsigned int &shape)
	{
		if (ordinal >= Capacity || !vertices || vertices > 65535 || !indices || indices > 65535 || indices % 3u)
			return false;
		lane = static_cast<unsigned short>(Marker | ordinal);
		shape = vertices | (indices << 16);
		return true;
	}

	// ShadowVolumePassPlan stores entries in a fixed array. VisitReverse
	// exposes references to this storage, which remains intact even if a
	// later append overflows and the plan restores the intrusive links.
	// A fresh plan or nested pass always retires the batch's render epoch.
	bool Bind(const ShadowCasterPlan<Entry, Capacity> &plan, unsigned int current)
	{
		const unsigned int size = plan.Size();
		if (!current || !size || size < committed || (first && epoch != current)) return false;
		bool bound = false;
		auto bind = [&](const Entry &last) {
			const Entry *base = &last - (size - 1);
			if (first && base != first) return false;
			first = base;
			committed = size;
			epoch = current;
			bound = true;
			return false;
		};
		return plan.VisitReverse(size - 1, bind) && bound;
	}

	const Entry *Read(unsigned int lane, unsigned int current) const
	{
		const unsigned int ordinal = lane ^ Marker;
		return first && epoch == current && ordinal < committed ? first + ordinal : nullptr;
	}

	template<class Draw, class Volume>
	bool Restore(unsigned short &lane, unsigned int &shape, Draw &draw, Volume &volume, unsigned int current) const
	{
		const Entry *entry = Read(lane, current);
		if (!entry) return false;
		draw.task = entry->task;
		volume.geometry = entry->geometry;
		volume.vertexCount = Vertices(shape);
		volume.indexCount = Indices(shape);
		lane = static_cast<unsigned short>(entry->visit);
		shape = entry->revision;
		return true;
	}
};
#endif

// The caster arrays are initialized for every slot, including hidden and
// absent models. Hint only a bounded prefix of existing allocations. Never
// consult a future model or keep an address across an admission callback.
template<int Limit, class Task, int Capacity, class Warm>
inline void WarmShadowCasterSlots(const Task (&slots)[Capacity], const Warm &warm)
{
	static_assert(Limit > 0, "Positive shadow hint budget");
	constexpr int count = Capacity < Limit ? Capacity : Limit;
	for (int i = 0; i < count; ++i)
		if (slots[i].m_volume) warm(i, slots[i]);
}

// A missing volume is useful work too. Only touch slots that belong to the
// current geometry. Neither hints nor pointers from this walk can serve as
// evidence in the later update, which may follow a reentrant callback.
template<int Limit, class Task, int Capacity, class Warm, class Missing>
inline void WarmShadowCasterInputs(const Task (&slots)[Capacity], int meshes,
	const Warm &warm, const Missing &missing)
{
	static_assert(Limit > 0, "Positive shadow hint budget");
	constexpr int limit = Capacity < Limit ? Capacity : Limit;
	for (int i = 0; i < meshes && i < limit; ++i)
	{
		if (slots[i].m_volume) warm(i, slots[i]);
		else missing(slots[i]);
	}
}

#if defined(_M_X64) || defined(__x86_64__)
// Compare all three signed axis products together. Even identical matrices
// must be tested: scaled or reversed axes need not pass the cosine threshold.
template<class Rows>
inline void ShadowCasterAxes(const Rows &matrix, __m128 &x, __m128 &y, __m128 &z)
{
	static_assert(sizeof(matrix[0]) == sizeof(__m128), "Packed XYZW transform rows");
	__m128 w = _mm_setzero_ps();
	std::memcpy(&x, &matrix[0], sizeof(x));
	std::memcpy(&y, &matrix[1], sizeof(y));
	std::memcpy(&z, &matrix[2], sizeof(z));
	_MM_TRANSPOSE4_PS(x, y, z, w);
}

template<class World, class History>
inline bool ShadowCasterAxesMatch(const World &world, const History &previous, float minimumCosine)
{
	__m128 ax, ay, az, bx, by, bz;
	ShadowCasterAxes(previous, ax, ay, az);
	ShadowCasterAxes(world, bx, by, bz);
	const __m128 xy = _mm_add_ps(_mm_mul_ps(ax, bx), _mm_mul_ps(ay, by));
	const __m128 dot = _mm_add_ps(xy, _mm_mul_ps(az, bz));
	return (_mm_movemask_ps(_mm_cmpge_ps(dot, _mm_set1_ps(minimumCosine))) & 7) == 7;
}

// Keep coordinate pairs together through multiplication. This avoids
// two full transposes and never multiplies the translations, even in an
// unused lane. The duplicated third row supplies the padding.
template<class Rows>
inline void ShadowAxisPairs(const Rows &matrix, __m128 &xy01, __m128 &xy22, __m128 &z0122)
{
	static_assert(sizeof(matrix[0]) == sizeof(__m128), "Packed XYZW transform rows");
	__m128 a, b, c;
	std::memcpy(&a, &matrix[0], sizeof(a));
	std::memcpy(&b, &matrix[1], sizeof(b));
	std::memcpy(&c, &matrix[2], sizeof(c));
	xy01 = _mm_movelh_ps(a, b);
	xy22 = _mm_movelh_ps(c, c);
	z0122 = _mm_shuffle_ps(_mm_unpackhi_ps(a, b), c, _MM_SHUFFLE(2, 2, 1, 0));
}

enum class ShadowProjection { Unchanged, Changed, Retry };

// A changed sun requires the ordinary normalized direction comparison.
// Unordered height and final-axis comparisons are also inconclusive:
// the full path uses strict > and < there, not the inverse of <= and >=.
template<class World, class History, class Vector>
inline ShadowProjection ClassifyShadowProjection(const World &world, const History &previous,
	const Vector &light, const Vector &previousLight, float verticalBuffer, float minimumCosine)
{
	if (light != previousLight) return ShadowProjection::Retry;
	const float height = std::fabs(world[2].W - previous[2].W);
	if (!(height <= verticalBuffer))
		return height > verticalBuffer ? ShadowProjection::Changed : ShadowProjection::Retry;
	__m128 a, b, c, d, e, f;
	ShadowAxisPairs(previous, a, b, c);
	ShadowAxisPairs(world, d, e, f);
	const __m128 xy01 = _mm_mul_ps(a, d);
	const __m128 xy22 = _mm_mul_ps(b, e);
	const __m128 x = _mm_shuffle_ps(xy01, xy22, _MM_SHUFFLE(2, 0, 2, 0));
	const __m128 y = _mm_shuffle_ps(xy01, xy22, _MM_SHUFFLE(3, 1, 3, 1));
	const __m128 dot = _mm_add_ps(_mm_add_ps(x, y), _mm_mul_ps(c, f));
	const __m128 threshold = _mm_set1_ps(minimumCosine);
	if (_mm_movemask_ps(_mm_cmpge_ps(dot, threshold)) == 15) return ShadowProjection::Unchanged;
	return _mm_movemask_ps(_mm_cmplt_ps(dot, threshold)) ? ShadowProjection::Changed : ShadowProjection::Retry;
}
#endif

// Match the existing directional-light reconstruction test. Matrix4x4
// copies the first three rows of Matrix3D verbatim. Keep signed, unnormalised
// products including scale, and fall back for changed light or unordered data.
template<class World, class History, class Vector>
inline bool UnchangedShadowProjection(const World &world, const History &previous,
	const Vector &light, const Vector &previousLight, float verticalBuffer, float minimumCosine,
	bool packed = false)
{
	if (light != previousLight || !(std::fabs(world[2].W - previous[2].W) <= verticalBuffer))
		return false;
#if defined(_M_X64) || defined(__x86_64__)
	if (packed) return ShadowCasterAxesMatch(world, previous, minimumCosine);
#else
	(void)packed;
#endif
	for (unsigned int axis = 0; axis < 3; ++axis)
	{
		const auto &a = previous[axis];
		const auto &b = world[axis];
		if (!(Vector::Dot_Product(Vector(a.X, a.Y, a.Z), Vector(b.X, b.Y, b.Z)) >= minimumCosine))
			return false;
	}
	return true;
}

// Read the live LOD-0 slots together before touching their scattered leaves.
// The caller proves an exact HLodClass and the ordinary parent visibility
// shortcut. No virtual calls, validation, allocation or submission are allowed
// in this prefix. The first uncertain leaf and the entire suffix go back to
// the ordinary walk, which may run callbacks and change any later slot.
template<int Capacity, class Base, class Mesh, class Hierarchy, class Index, class Warm,
	class Plain, class Ready, class Emit>
int VisitShadowCasterPrefix(Hierarchy *root, int count, const Index &index, const Warm &warm,
	const Plain &plain, const Ready &ready, const Emit &emit, bool direct = false)
{
	if (count <= 0 || count > Capacity || root->Get_Container() ||
		root->Are_Sub_Object_Transforms_Dirty()) return 0;

	Base *leaves[Capacity];
	for (int i = 0; i < count; ++i)
	{
		const int model = index(i);
		if (model < 0) return 0;
		leaves[i] = direct ? root->Peek_Shadow_Model(model) : root->Hierarchy::Peek_Lod_Model(0, model);
		if (leaves[i]) warm(i, leaves[i]);
	}

	for (int i = 0; i < count; ++i)
	{
		Base *object = leaves[i];
		if (!object) continue;
		if (!plain(*object) || object->Get_Container() != root) return i;
		if (!object->Base::Is_Not_Hidden_At_All()) continue;
		Mesh *mesh = static_cast<Mesh *>(object);
		if (!ready(i, mesh)) return i;
		emit(i, mesh);
	}
	return count;
}

} // namespace rts
