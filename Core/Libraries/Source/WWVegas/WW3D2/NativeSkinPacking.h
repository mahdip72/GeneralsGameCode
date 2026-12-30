/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "NativeSkinReuse.h"
#include "dx8fvf.h"
#include "WWMath/matrix3d.h"
#include <emmintrin.h>
#include <string.h>

namespace rts
{
namespace render
{
// A position component and its matching normal component form one 64-bit
// broadcast. Keep the source bits only, before any pose or scale is applied.
struct SkinAxisPairs
{
	// An IEEE binary32 magnitude strictly below 2^60. Both source and
	// live matrix must satisfy the bound to omit the result NaN check.
	static constexpr unsigned MagnitudeLimit = 0x5d800000u;
	float X[2], Y[2], Z[2];
};
static_assert(sizeof(SkinAxisPairs) == 24);

#if defined(RTS_HAS_POSE_WIDE)
// Three operands in final vertex order. The last two lanes are positive
// zero on both sides of the transform, even when rounding downward.
struct SkinColumns
{
	float X[8], Y[8], Z[8];
};
static_assert(sizeof(SkinColumns) == 96);
#endif

// Alternate view of the same six source floats per vertex. A 32-byte
// read from one plane covers four adjacent position/normal pairs. Neither
// the live UVs nor any bone binding is cached in these planes.
struct SkinAxisPlanes
{
	const float (*X)[2];
	const float (*Y)[2];
	const float (*Z)[2];
#if defined(RTS_HAS_POSE_WIDE)
	const SkinColumns *Columns = nullptr;
#endif
};

// Consecutive equal links in original vertex order. End is exclusive.
// No source address, transform or output is part of the plan.
struct SkinRunPlan
{
	struct Range { unsigned short Bone, End; };
	static constexpr int Limit = 64;
	int Count;
	Range Ranges[Limit];
};

// A DISCARD lock used to clear the whole page up front. Every completed mesh
// writes all 44 bytes per vertex, so only clear the unused suffix, including
// the last page and any gap where the next mesh would not fit. The lock
// destructor also commits on unwind, so this guard must die first.
class SkinDiscardTail
{
public:
	SkinDiscardTail(VertexFormatXYZNDUV2 *vertices, unsigned capacity, unsigned &written)
		: Vertices(vertices), Capacity(capacity), Written(written) {}
	SkinDiscardTail(const SkinDiscardTail &) = delete;
	SkinDiscardTail &operator=(const SkinDiscardTail &) = delete;
	~SkinDiscardTail() { Finish(); }

	void Finish()
	{
		if (Written < Capacity)
			memset(Vertices + Written, 0, (Capacity - Written) * sizeof(*Vertices));
		Capacity = 0;
	}

private:
	VertexFormatXYZNDUV2 *Vertices;
	unsigned Capacity;
	const unsigned &Written;
};

// Same three lanes and operation order as VectorProcessorClass::Transform_Skin.
// Never load a fourth float from the packed source XYZ arrays.
inline __m128 TransformSkinXYZ(const Vector3 &v, __m128 x, __m128 y,
	__m128 z, __m128 translation)
{
	const __m128 xy = _mm_add_ps(_mm_mul_ps(x, _mm_set1_ps(v.X)),
		_mm_mul_ps(y, _mm_set1_ps(v.Y)));
	const __m128 xyz = _mm_add_ps(xy, _mm_mul_ps(z, _mm_set1_ps(v.Z)));
	return _mm_add_ps(xyz, translation);
}

template<bool SingleUV, class Tree>
inline void PackSerialSkin(const Tree &tree, const SkinInputs &src, int count,
	VertexFormatXYZNDUV2 *vertices)
{
	static_assert(sizeof(VertexFormatXYZNDUV2) == 44 && sizeof(Vector2) == 8,
		"Serial skin packing requires the packed XYZNDUV2 layout");

	// The input descriptor may sit next to the submission record. Keep its
	// immutable pointers live across stores to the separate upload range.
	const SkinInputs inputs = src;
	int i = 0;
	int next = inputs.Links[0];
	for (;;) {
		const int bone = next;
		const Matrix3D &matrix = tree.Get_Transform(bone);
		__m128 x = _mm_loadu_ps(&matrix[0].X);
		__m128 y = _mm_loadu_ps(&matrix[1].X);
		__m128 z = _mm_loadu_ps(&matrix[2].X);
		__m128 translation = z;
		_MM_TRANSPOSE4_PS(x, y, z, translation);
		do {
			VertexFormatXYZNDUV2 &out = vertices[i];
			const __m128 position = TransformSkinXYZ(inputs.Positions[i], x, y, z, translation);
			const __m128 normal = TransformSkinXYZ(inputs.Normals[i], x, y, z, _mm_setzero_ps());
			// Overlap only the spare position lane with NX. The next store
			// replaces it and clears diffuse, even for negative zero or NaN.
			_mm_storeu_si128(reinterpret_cast<__m128i *>(&out.x), _mm_castps_si128(position));
			_mm_storeu_si128(reinterpret_cast<__m128i *>(&out.nx),
				_mm_and_si128(_mm_castps_si128(normal), _mm_set_epi32(0, -1, -1, -1)));
			if (SingleUV) {
				// MOVQ clears the high half (the missing second UV).
				_mm_storeu_si128(reinterpret_cast<__m128i *>(&out.u1),
					_mm_loadl_epi64(reinterpret_cast<const __m128i *>(inputs.UV0 + i)));
			} else {
				if (inputs.Diffuse) out.diffuse = inputs.Diffuse[i];
				const __m128i uv0 = inputs.UV0 ?
					_mm_loadl_epi64(reinterpret_cast<const __m128i *>(inputs.UV0 + i)) : _mm_setzero_si128();
				const __m128i uv1 = inputs.UV1 ?
					_mm_loadl_epi64(reinterpret_cast<const __m128i *>(inputs.UV1 + i)) : _mm_setzero_si128();
				_mm_storeu_si128(reinterpret_cast<__m128i *>(&out.u1), _mm_unpacklo_epi64(uv0, uv1));
			}
			if (++i >= count) return;
			next = inputs.Links[i];
		} while (next == bone);
	}
}

template<class Tree>
inline void PackValidatedSkin(const Tree &tree, const SkinInputs &src, int count,
	VertexFormatXYZNDUV2 *vertices)
{
	if (src.UV0 && !src.UV1 && !src.Diffuse)
		PackSerialSkin<true>(tree, src, count, vertices);
	else
		PackSerialSkin<false>(tree, src, count, vertices);
}

// A short serial mesh has a private range in the locked dynamic buffer.
// Interleave position and normal work only with FP exceptions masked. The
// parallel path and any model requiring normal generation keep their writer.
template<class Tree>
bool TryPackSerialSkin(const Tree &tree, const SkinInputs &src, int count,
	VertexFormatXYZNDUV2 *vertices)
{
	if (count <= 0 || count >= 1024 || !vertices ||
		!src.Positions || !src.Normals || !src.Links ||
		(_mm_getcsr() & _MM_MASK_MASK) != _MM_MASK_MASK)
		return false;
	PackValidatedSkin(tree, src, count, vertices);
	return true;
}
}
}
