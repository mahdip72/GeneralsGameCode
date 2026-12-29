/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2025 Electronic Arts Inc.
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "WWMath/vector3.h"
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#include <cfloat>
#include <climits>
#include <cstring>
#include <type_traits>
#include <emmintrin.h>
#endif

namespace rts
{
namespace streak
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
// Only the geometry between the camera transform and material selection is
// reusable. Do not retain a source pointer, sorted storage or binding state.
template<class Vertex, class Triangle>
struct ShortStreak
{
	static_assert(sizeof(Vector3) == 3 * sizeof(float));
	static_assert(std::is_trivially_copyable<Vertex>::value && std::is_trivially_copyable<Triangle>::value);
	enum : unsigned { MaxPoints = 16, Slots = 512 };

	static unsigned Slot(const Vector3 *points, unsigned count)
	{
		// Collisions only affect coverage. Always compare all used fields.
		if (!points || count < 2 || count > MaxPoints) return 0;
		unsigned x, y;
		std::memcpy(&x, &points[0].X, sizeof(x));
		std::memcpy(&y, &points[count - 1].Y, sizeof(y));
		const unsigned hash = (x * 0x9e3779b9u) ^ (y * 0x85ebca6bu);
		return (hash ^ (hash >> 16)) % Slots;
	}

	// The plane builder can nudge coincident points in place. Snapshot the
	// unmodified camera-space coordinates before building, never afterwards.
	bool Probe(const Vector3 *points, const float *widths, const unsigned *personalities,
		unsigned count, bool merge, float abortFactor, unsigned control)
	{
		if (!points || !widths || count < 2 || count > MaxPoints || (count > 2 && !personalities)) {
			vertexCount = pointCount = 0;
			return false;
		}
		const size_t pointBytes = count * sizeof(Vector3);
		// Widths are indexed by segment starting at 1. Only interior
		// intersections (indices 2..count-1) use a personality for TexV.
		const size_t widthBytes = (count - 1) * sizeof(float);
		const size_t personalityBytes = (count - 2) * sizeof(unsigned);
		if (vertexCount && pointCount == count && mergeEdges == merge && fpControl == control &&
			std::memcmp(&abort, &abortFactor, sizeof(float)) == 0 &&
			std::memcmp(xyz, points, pointBytes) == 0 &&
			std::memcmp(radius, widths + 1, widthBytes) == 0 &&
			(!personalityBytes || std::memcmp(uv, personalities + 2, personalityBytes) == 0))
			return true;

		vertexCount = 0;
		pointCount = count;
		mergeEdges = merge;
		fpControl = control;
		abort = abortFactor;
		std::memcpy(xyz, points, pointBytes);
		std::memcpy(radius, widths + 1, widthBytes);
		if (personalityBytes) std::memcpy(uv, personalities + 2, personalityBytes);
		return false;
	}

	void Store(const Vertex *source, unsigned nv, const Triangle *faces, unsigned nt)
	{
		vertexCount = 0;
		// Both fans and strips start with two vertices and add one per face.
		if (nv < 3 || nv > 2 * pointCount || nt != nv - 2) return;
		std::memcpy(vertices, source, nv * sizeof(Vertex));
		std::memcpy(triangles, faces, nt * sizeof(Triangle));
		vertexCount = nv;
	}

	void Copy(Vertex *target, Triangle *faces) const
	{
		if (!vertexCount) return;
		std::memcpy(target, vertices, vertexCount * sizeof(Vertex));
		std::memcpy(faces, triangles, (vertexCount - 2) * sizeof(Triangle));
	}

	unsigned vertexCount = 0;
private:
	unsigned pointCount = 0, fpControl;
	bool mergeEdges;
	float abort;
	unsigned char xyz[MaxPoints * sizeof(Vector3)];
	float radius[MaxPoints - 1];
	unsigned uv[MaxPoints - 2];
	Vertex vertices[2 * MaxPoints];
	Triangle triangles[2 * (MaxPoints - 1)];
};
#endif

// Keep WWMath's length, sqrt, reciprocal and multiply rounding points. The
// independent planes can share a packed sqrt and divide on native x64.
// Use the scalar path when a plane degenerates or WWMath uses x87.
inline void NormalizeEdges(Vector3 &top, Vector3 &bottom, Vector3 *fold = 0)
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	const float a = top.Length2();
	const float b = bottom.Length2();
	const float c = fold ? fold->Length2() : 1.0f;
	if (a > 0.0f && b > 0.0f && c > 0.0f) {
		const __m128 lengths = _mm_set_ps(1.0f, c, b, a);
		const __m128 inv = _mm_div_ps(_mm_set1_ps(1.0f), _mm_sqrt_ps(lengths));
		top *= _mm_cvtss_f32(inv);
		bottom *= _mm_cvtss_f32(_mm_shuffle_ps(inv, inv, _MM_SHUFFLE(1,1,1,1)));
		if (fold) *fold *= _mm_cvtss_f32(_mm_shuffle_ps(inv, inv, _MM_SHUFFLE(2,2,2,2)));
		return;
	}
#endif
	top.Normalize();
	bottom.Normalize();
	if (fold) fold->Normalize();
}

// The caller resolves coincident points first. A two-point streak has no fold.
inline void SegmentPlanes(const Vector3 &curr, const Vector3 &next, float radius,
	Vector3 &direction, Vector3 &topPlane, Vector3 &bottomPlane, Vector3 *fold)
{
	direction = next - curr;
	direction.Normalize();
	const Vector3 nearest = curr + direction * -Vector3::Dot_Product(direction, curr);
	Vector3 offset;
	Vector3::Cross_Product(direction, nearest, &offset);
	offset.Normalize();
	const Vector3 top = curr + offset * radius;
	const Vector3 bottom = curr + offset * -radius;
	Vector3::Cross_Product(top, direction, &topPlane);
	Vector3::Cross_Product(direction, bottom, &bottomPlane);
	if (fold) Vector3::Cross_Product(curr, next, fold);
	NormalizeEdges(topPlane, bottomPlane, fold);
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
// One segment per lane. Preserve Vector3's operation order including
// sqrt, reciprocal and multiply. Never replace either with an estimate.
struct PlaneCoverage
{
	unsigned long long attempted = 0, packed = 0;
};

struct SegmentBlock
{
	Vector3 directions[4], upper[4], lower[4], folds[4];

	bool Prepare(const Vector3 *points, const float *widths)
	{
		// Leave endpoint nudges on the sequential path. A single change
		// could affect both adjoining segments and all following folds.
		for (unsigned i = 0; i < 4; ++i)
			if (Equal_Within_Epsilon(points[i], points[i + 1], 0.0001f)) return false;
		const Lanes curr(points), next(points + 1);
		Lanes direction = next - curr;
		if (!direction.normalize()) return false;
		const Lanes nearest = curr + direction * negate(direction.dot(curr));
		Lanes offset = direction.cross(nearest);
		if (!offset.normalize()) return false;
		const __m128 radius = _mm_loadu_ps(widths);
		Lanes top = (curr + offset * radius).cross(direction);
		Lanes bottom = direction.cross(curr + offset * negate(radius));
		Lanes fold = curr.cross(next);
		if (!top.normalize() || !bottom.normalize() || !fold.normalize()) return false;
		direction.store(directions);
		top.store(upper);
		bottom.store(lower);
		fold.store(folds);
		return true;
	}

private:
	static __m128 negate(__m128 value)
	{
		return _mm_xor_ps(value, _mm_castsi128_ps(_mm_set1_epi32(INT_MIN)));
	}
	struct Lanes
	{
		__m128 x, y, z;
		Lanes(__m128 a, __m128 b, __m128 c) : x(a), y(b), z(c) {}
		explicit Lanes(const Vector3 *p) :
			x(_mm_set_ps(p[3].X,p[2].X,p[1].X,p[0].X)),
			y(_mm_set_ps(p[3].Y,p[2].Y,p[1].Y,p[0].Y)),
			z(_mm_set_ps(p[3].Z,p[2].Z,p[1].Z,p[0].Z)) {}
		Lanes operator+(Lanes b) const { return {_mm_add_ps(x,b.x), _mm_add_ps(y,b.y), _mm_add_ps(z,b.z)}; }
		Lanes operator-(Lanes b) const { return {_mm_sub_ps(x,b.x), _mm_sub_ps(y,b.y), _mm_sub_ps(z,b.z)}; }
		Lanes operator*(__m128 b) const { return {_mm_mul_ps(x,b), _mm_mul_ps(y,b), _mm_mul_ps(z,b)}; }
		__m128 dot(Lanes b) const
		{
			return _mm_add_ps(_mm_add_ps(_mm_mul_ps(x,b.x), _mm_mul_ps(y,b.y)), _mm_mul_ps(z,b.z));
		}
		Lanes cross(Lanes b) const
		{
			return {_mm_sub_ps(_mm_mul_ps(y,b.z), _mm_mul_ps(z,b.y)),
				_mm_sub_ps(_mm_mul_ps(z,b.x), _mm_mul_ps(x,b.z)),
				_mm_sub_ps(_mm_mul_ps(x,b.y), _mm_mul_ps(y,b.x))};
		}
		bool normalize()
		{
			const __m128 len = dot(*this);
			if (_mm_movemask_ps(_mm_cmpgt_ps(len, _mm_setzero_ps())) != 15 ||
				_mm_movemask_ps(_mm_cmple_ps(len, _mm_set1_ps(FLT_MAX))) != 15) return false;
			*this = *this * _mm_div_ps(_mm_set1_ps(1.0f), _mm_sqrt_ps(len));
			return true;
		}
		void store(Vector3 *out) const
		{
			__m128 a = x, b = y, c = z, d = _mm_setzero_ps();
			_MM_TRANSPOSE4_PS(a, b, c, d);
			std::memcpy(out, &a, sizeof(Vector3));
			std::memcpy(out + 1, &b, sizeof(Vector3));
			std::memcpy(out + 2, &c, sizeof(Vector3));
			std::memcpy(out + 3, &d, sizeof(Vector3));
		}
	};
};
#endif

// For nearly parallel planes choose the stable average normal. Otherwise
// their cross product gives the line, which we orient towards the midpoint.
inline void PrepareEdge(const Vector3 &prev, const Vector3 &next, float threshold,
	Vector3 &direction, bool &parallel)
{
	const float dot = Vector3::Dot_Product(prev, next);
	parallel = !(fabs(dot) < threshold);
	if (parallel) {
		direction = dot > 0.0f ? prev + next : prev - next;
	} else {
		Vector3::Cross_Product(prev, next, &direction);
	}
}

inline void OrientEdge(Vector3 &direction, bool parallel, const Vector3 &midpoint)
{
	const float dot = Vector3::Dot_Product(direction, midpoint);
	if (parallel) {
		direction = midpoint - direction * dot;
	} else if (dot < 0.0f) {
		direction = -direction;
	}
}

inline void IntersectEdges(const Vector3 &prevTop, const Vector3 &nextTop,
	const Vector3 &prevBottom, const Vector3 &nextBottom, const Vector3 &midpoint,
	float threshold, Vector3 &top, bool &topParallel, Vector3 &bottom, bool &bottomParallel)
{
	PrepareEdge(prevTop, nextTop, threshold, top, topParallel);
	PrepareEdge(prevBottom, nextBottom, threshold, bottom, bottomParallel);
	NormalizeEdges(top, bottom);
	OrientEdge(top, topParallel, midpoint);
	OrientEdge(bottom, bottomParallel, midpoint);

	// Only projected directions need another normalization.
	if (topParallel && bottomParallel) {
		NormalizeEdges(top, bottom);
	} else if (topParallel) {
		top.Normalize();
	} else if (bottomParallel) {
		bottom.Normalize();
	}
}
}
}
