/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#include "Utility/CppMacros.h"
#include "NativeSkinPacking.h"
#if defined(RTS_HAS_POSE_WIDE)
#include "pivot.h"
#endif
#include <immintrin.h>
#include <intrin.h>

namespace rts::render {

static inline bool EqualSkinBytes(const void *left, const void *right, size_t bytes)
{
	const auto *a = static_cast<const unsigned char *>(left);
	const auto *b = static_cast<const unsigned char *>(right);
	if (bytes < 32) {
		for (size_t i = 0; i < bytes; ++i)
			if (a[i] != b[i]) return false;
		return true;
	}
	const auto equal = [&](size_t offset) {
		return _mm256_cmpeq_epi8(_mm256_loadu_si256(reinterpret_cast<const __m256i *>(a + offset)),
			_mm256_loadu_si256(reinterpret_cast<const __m256i *>(b + offset)));
	};
	size_t i = 0;
	for (; bytes - i >= 128; i += 128) {
		const auto low = _mm256_and_si256(equal(i), equal(i + 32));
		const auto high = _mm256_and_si256(equal(i + 64), equal(i + 96));
		if (_mm256_movemask_epi8(_mm256_and_si256(low, high)) != -1) return false;
	}
	if (i == bytes) return true;
	for (; bytes - i > 32; i += 32)
		if (_mm256_movemask_epi8(equal(i)) != -1) return false;
	// Overlap a partial tail with the preceding block. Never load beyond
	// the source or into the next allocation in the cache ring.
	return _mm256_movemask_epi8(equal(bytes - 32)) == -1;
}

__declspec(noinline) bool EqualSkinSourcesAVX2(const void *positions, const void *livePositions,
	const void *normals, const void *liveNormals, size_t bytes)
{
	const bool same = EqualSkinBytes(positions, livePositions, bytes) &&
		EqualSkinBytes(normals, liveNormals, bytes);
	_mm256_zeroupper();
	return same;
}

// TryPack has already checked count >= 24 and every live link against
// the tree (at most 64 pivots). Overlap the last four links, never read
// padding, and never load an unreferenced or uninitialized matrix.
static inline unsigned long long ReferencedBones(const unsigned short *links, int count)
{
	const auto bits = [&](int i) {
		const auto words = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(links + i));
		return _mm256_sllv_epi64(_mm256_set1_epi64x(1), _mm256_cvtepu16_epi64(words));
	};
	__m256i used = bits(count - 4);
	for (int i = 0; i < count - 4; i += 4) used = _mm256_or_si256(used, bits(i));
	const auto halves = _mm_or_si128(_mm256_castsi256_si128(used), _mm256_extracti128_si256(used, 1));
	return static_cast<unsigned long long>(_mm_cvtsi128_si64(_mm_or_si128(halves, _mm_srli_si128(halves, 8))));
}

struct SkinAxes { __m256 X, Y, Z, Translation; };

static __forceinline bool BoundedSkinRows(__m128 a, __m128 b, __m128 c)
{
	const auto magnitude = [](__m128 row) {
		return _mm_and_si128(_mm_castps_si128(row), _mm_set1_epi32(0x7fffffff));
	};
	const auto high = _mm_max_epi32(magnitude(a), _mm_max_epi32(magnitude(b), magnitude(c)));
	return !_mm_movemask_epi8(_mm_cmpgt_epi32(high, _mm_set1_epi32(SkinAxisPairs::MagnitudeLimit - 1)));
}

template<bool Grouped>
static __forceinline SkinAxes LoadSkinAxes(const Matrix3D &matrix, bool *bounded = nullptr)
{
	__m128 a = _mm_loadu_ps(&matrix[0].X);
	__m128 b = _mm_loadu_ps(&matrix[1].X);
	__m128 c = _mm_loadu_ps(&matrix[2].X);
	if constexpr (Grouped) {
		if (bounded) *bounded = BoundedSkinRows(a, b, c);
		// Each position/normal pair needs a duplicate coefficient.
		// Shuffle rows A,B in the low half and C,C in the high half:
		// A[j],A[j],B[j],B[j],C[j],C[j],C[j],C[j]. The final pair
		// repeats Z, preserving even the discarded lanes' FP behavior.
		const auto ac = _mm256_insertf128_ps(_mm256_castps128_ps256(a), c, 1);
		const auto bc = _mm256_insertf128_ps(_mm256_castps128_ps256(b), c, 1);
		const auto positionMask = _mm256_setr_epi32(-1, 0, -1, 0, -1, 0, -1, 0);
		return SkinAxes{
			_mm256_shuffle_ps(ac, bc, _MM_SHUFFLE(0, 0, 0, 0)),
			_mm256_shuffle_ps(ac, bc, _MM_SHUFFLE(1, 1, 1, 1)),
			_mm256_shuffle_ps(ac, bc, _MM_SHUFFLE(2, 2, 2, 2)),
			_mm256_and_ps(_mm256_shuffle_ps(ac, bc, _MM_SHUFFLE(3, 3, 3, 3)),
				_mm256_castsi256_ps(positionMask))};
	} else {
		const __m128i xyz = _mm_setr_epi32(-1, -1, -1, 0);
		__m128 d = c;
		_MM_TRANSPOSE4_PS(a, b, c, d);
		const __m256i repeat = _mm256_setr_epi32(0, 1, 2, 0, 1, 2, 2, 2);
		return SkinAxes{
			_mm256_permutevar8x32_ps(_mm256_castps128_ps256(a), repeat),
			_mm256_permutevar8x32_ps(_mm256_castps128_ps256(b), repeat),
			_mm256_permutevar8x32_ps(_mm256_castps128_ps256(c), repeat),
			_mm256_insertf128_ps(_mm256_setzero_ps(), _mm_and_ps(d, _mm_castsi128_ps(xyz)), 0)};
	}
}

// Keep one ordered transform and store sequence for every scalar source
// layout. Inlining preserves the original grouped and ungrouped kernels.
template<bool Grouped, bool Check>
static __forceinline void WriteSkinValues(const SkinAxes &axis, const SkinInputs &input,
	VertexFormatXYZNDUV2 *vertices, int i, __m256i &largest, __m256 vx, __m256 vy, __m256 vz)
{
	static_assert(sizeof(Vector3) == 12 && sizeof(Vector2) == 8 && sizeof(VertexFormatXYZNDUV2) == 44);
	const __m256 xx = _mm256_mul_ps(axis.X, vx);
	const __m256 yy = _mm256_mul_ps(axis.Y, vy);
	const __m256 zz = _mm256_mul_ps(axis.Z, vz);
	__m256 result = _mm256_add_ps(_mm256_add_ps(_mm256_add_ps(xx, yy), zz), axis.Translation);
	// Check for NaNs as bits. A float comparison could itself set
	// the denormal operand flag when a result is subnormal.
	if constexpr (Check)
		largest = _mm256_max_epi32(largest, _mm256_and_si256(_mm256_castps_si256(result),
			_mm256_set1_epi32(0x7fffffff)));
	// Clear diffuse and overlap only the low UV word. The second
	// store replaces it with the exact UV bits and zeros U2/V2.
	if constexpr (Grouped)
		result = _mm256_permutevar8x32_ps(result, _mm256_setr_epi32(0, 2, 4, 1, 3, 5, 6, 7));
	_mm256_storeu_si256(reinterpret_cast<__m256i *>(&vertices[i].x),
		_mm256_castps_si256(_mm256_blend_ps(result, _mm256_setzero_ps(), 0xc0)));
	_mm_storeu_si128(reinterpret_cast<__m128i *>(&vertices[i].u1),
		_mm_loadl_epi64(reinterpret_cast<const __m128i *>(input.UV0 + i)));
}

// Only entered through the baseline dispatch in NativeSkinStream.h. Keep
// one transform and store sequence for all layouts, with no contraction.
template<bool Grouped, bool Check = true>
static __forceinline void WriteSkinVertex(const SkinAxes &axis, const SkinInputs &input,
	const SkinAxisPairs *pairs, VertexFormatXYZNDUV2 *vertices, int i, __m256i &largest)
{
	__m256 vx, vy, vz;
	if constexpr (Grouped) {
		const auto broadcast = [](const float *values) {
			const auto raw = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(values));
			return _mm256_castsi256_ps(_mm256_broadcastq_epi64(raw));
		};
		vx = broadcast(pairs[i].X);
		vy = broadcast(pairs[i].Y);
		vz = broadcast(pairs[i].Z);
	} else {
		const __m128i xyz = _mm_setr_epi32(-1, -1, -1, 0);
		const __m256i selectX = _mm256_setr_epi32(0, 0, 0, 4, 4, 4, 4, 4);
		const __m256i selectY = _mm256_setr_epi32(1, 1, 1, 5, 5, 5, 5, 5);
		const __m256i selectZ = _mm256_setr_epi32(2, 2, 2, 6, 6, 6, 6, 6);
		// Never load past the final three-float vector.
		const __m128 position = _mm_maskload_ps(&input.Positions[i].X, xyz);
		const __m128 normal = _mm_maskload_ps(&input.Normals[i].X, xyz);
		const __m256 v = _mm256_insertf128_ps(_mm256_castps128_ps256(position), normal, 1);
		vx = _mm256_permutevar8x32_ps(v, selectX);
		vy = _mm256_permutevar8x32_ps(v, selectY);
		vz = _mm256_permutevar8x32_ps(v, selectZ);
	}
	WriteSkinValues<Grouped, Check>(axis, input, vertices, i, largest, vx, vy, vz);
}

static __forceinline bool FinishSkinVertices(const __m256i &largest)
{
	const bool valid = !_mm256_movemask_epi8(_mm256_cmpgt_epi32(largest, _mm256_set1_epi32(0x7f800000)));
	_mm256_zeroupper();
	return valid;
}

#if defined(RTS_HAS_POSE_WIDE)
// Plane storage retains the original position/normal bits, but puts four
// adjacent pairs of each component in one load. Scalar tails keep the exact
// grouped writer's lane order, result check and original 44-byte output.
template<bool Check>
static __forceinline void WriteSkinPlaneVertex(const SkinAxes &axis, const SkinInputs &input,
	const SkinAxisPlanes &planes, VertexFormatXYZNDUV2 *vertices, int i, __m256i &largest)
{
	const auto broadcast = [](const float (*plane)[2], int index) {
		const auto raw = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(plane + index));
		return _mm256_castsi256_ps(_mm256_broadcastq_epi64(raw));
	};
	const __m256 vx = broadcast(planes.X, i);
	const __m256 vy = broadcast(planes.Y, i);
	const __m256 vz = broadcast(planes.Z, i);
	WriteSkinValues<true, Check>(axis, input, vertices, i, largest, vx, vy, vz);
}

struct SkinPlaneRows
{
	__m256 X, Y, Z;
	__m256 TX, TY, TZ;
};

static __forceinline SkinPlaneRows MakeSkinPlaneRows(__m128 a, __m128 b, __m128 c)
{
	const auto expand = [](__m128 row) {
		return _mm256_insertf128_ps(_mm256_castps128_ps256(row), row, 1);
	};
	const __m256 x = expand(a), y = expand(b), z = expand(c);
	const __m256 position = _mm256_castsi256_ps(_mm256_setr_epi32(-1, 0, -1, 0, -1, 0, -1, 0));
	return {x, y, z,
		_mm256_and_ps(_mm256_permute_ps(x, _MM_SHUFFLE(3, 3, 3, 3)), position),
		_mm256_and_ps(_mm256_permute_ps(y, _MM_SHUFFLE(3, 3, 3, 3)), position),
		_mm256_and_ps(_mm256_permute_ps(z, _MM_SHUFFLE(3, 3, 3, 3)), position)};
}

// Each lane is a position or normal from one vertex. Keep the original
// multiply/add sequence, including the final addition of +0 to normals.
static __forceinline __m256 TransformSkinPlane(__m256 row, __m256 translation,
	__m256 vx, __m256 vy, __m256 vz)
{
	const __m256 xx = _mm256_mul_ps(_mm256_permute_ps(row, _MM_SHUFFLE(0, 0, 0, 0)), vx);
	const __m256 yy = _mm256_mul_ps(_mm256_permute_ps(row, _MM_SHUFFLE(1, 1, 1, 1)), vy);
	const __m256 zz = _mm256_mul_ps(_mm256_permute_ps(row, _MM_SHUFFLE(2, 2, 2, 2)), vz);
	return _mm256_add_ps(_mm256_add_ps(_mm256_add_ps(xx, yy), zz), translation);
}

template<bool Tail = false>
static __forceinline void WriteSkinPlaneFour(const SkinPlaneRows &rows, const SkinInputs &input,
	const SkinAxisPlanes &planes, VertexFormatXYZNDUV2 *vertices, int i, int first = 0)
{
	const __m256 vx = _mm256_loadu_ps(&planes.X[i][0]);
	const __m256 vy = _mm256_loadu_ps(&planes.Y[i][0]);
	const __m256 vz = _mm256_loadu_ps(&planes.Z[i][0]);
	const __m256 x = TransformSkinPlane(rows.X, rows.TX, vx, vy, vz);
	const __m256 y = TransformSkinPlane(rows.Y, rows.TY, vx, vy, vz);
	const __m256 z = TransformSkinPlane(rows.Z, rows.TZ, vx, vy, vz);
	const __m256 zero = _mm256_setzero_ps();
	const __m256 evenXY = _mm256_unpacklo_ps(x, y), oddXY = _mm256_unpackhi_ps(x, y);
	const __m256 evenZ = _mm256_unpacklo_ps(z, zero), oddZ = _mm256_unpackhi_ps(z, zero);
	const auto order = _mm256_setr_epi32(0, 1, 4, 2, 3, 6, 5, 5);
	const auto store = [&](int index, __m256 components) {
		// Reorder XYZ/NXYZ and place +0 in diffuse and the overlapping UV
		// lane. The second store supplies the exact UV bits and zero U2/V2.
		const __m256 vertex = _mm256_permutevar8x32_ps(components, order);
		_mm256_storeu_si256(reinterpret_cast<__m256i *>(&vertices[index].x),
			_mm256_castps_si256(vertex));
		_mm_storeu_si128(reinterpret_cast<__m128i *>(&vertices[index].u1),
			_mm_loadl_epi64(reinterpret_cast<const __m128i *>(input.UV0 + index)));
	};
	if constexpr (!Tail) store(i, _mm256_permute2f128_ps(evenXY, evenZ, 0x20));
	if (!Tail || first <= i + 1) store(i + 1, _mm256_permute2f128_ps(oddXY, oddZ, 0x20));
	if (!Tail || first <= i + 2) store(i + 2, _mm256_permute2f128_ps(evenXY, evenZ, 0x31));
	store(i + 3, _mm256_permute2f128_ps(oddXY, oddZ, 0x31));
}

__declspec(noinline) bool PackSkinCompactAVX2(const PivotClass *pivots, const SkinInputs &src,
	int count, VertexFormatXYZNDUV2 *vertices, const SkinAxisPlanes &planes,
	bool bounded, unsigned *wideVertices)
{
	if (wideVertices) *wideVertices = 0;
	const SkinInputs input = src;
	__m256i largest = _mm256_setzero_si256();
	unsigned wide = 0;
	int i = 0;
	while (i < count) {
		const int bone = input.Links[i];
		const Matrix3D &matrix = pivots[bone].Transform;
		const auto repeated = static_cast<unsigned long long>(bone) * 0x0001000100010001ull;
		const auto sameFour = [&](int first) {
			unsigned long long group;
			memcpy(&group, input.Links + first, sizeof(group));
			return group == repeated;
		};
		bool safe = false;
		const bool candidate = bounded && count - i >= 4 && sameFour(i);
		if (candidate) {
			const __m128 a = _mm_loadu_ps(&matrix[0].X);
			const __m128 b = _mm_loadu_ps(&matrix[1].X);
			const __m128 c = _mm_loadu_ps(&matrix[2].X);
			// Source and matrix magnitudes below 2^60 cannot yield NaNs.
			safe = BoundedSkinRows(a, b, c);
			if (safe) {
				const SkinPlaneRows rows = MakeSkinPlaneRows(a, b, c);
				do {
					WriteSkinPlaneFour(rows, input, planes, vertices, i);
					i += 4;
					wide += 4;
				} while (count - i >= 4 && sameFour(i));
			}
		}
		if (i < count && input.Links[i] == bone) {
			const SkinAxes axis = LoadSkinAxes<true>(matrix, !candidate && bounded ? &safe : nullptr);
			do {
				if (safe) WriteSkinPlaneVertex<false>(axis, input, planes, vertices, i, largest);
				else WriteSkinPlaneVertex<true>(axis, input, planes, vertices, i, largest);
				++i;
			} while (i < count && input.Links[i] == bone);
		}
	}
	if (wideVertices) *wideVertices = wide;
	return FinishSkinVertices(largest);
}
#endif

template<bool Grouped, bool Palette = false, class Bones>
static bool PackSkinVertices(Bones bones, const SkinInputs &src,
	int count, VertexFormatXYZNDUV2 *vertices, const SkinAxisPairs *pairs)
{
	const SkinInputs input = src;
	// Build only this call's live palette. These are lane moves and masks,
	// with no extra floating point operations. Keep all vertex writes in
	// their original order even for alternating, non-contiguous bindings.
	SkinAxes axes[Palette ? 64 : 1];
	if constexpr (Palette) {
		unsigned long index;
		auto used = ReferencedBones(input.Links, count);
		while (_BitScanForward64(&index, used)) {
			axes[index] = LoadSkinAxes<Grouped>(*bones[index]);
			used &= used - 1;
		}
	}
	__m256i largest = _mm256_setzero_si256();
	int i = 0, next = input.Links[0];
	while (i < count) {
		const int bone = next;
		if constexpr (requires { bones.Bounded; }) {
			// Below 2^60 on both sides, each product is at most 2^120.
			// Three terms plus translation stay below 2^123 even rounding
			// outward. Flushing denormals cannot increase that bound.
			bool safe = false;
			axes[0] = LoadSkinAxes<Grouped>(*bones[bone], bones.Bounded ? &safe : nullptr);
			if (safe) {
				// Check the four links we emit, including a complete group
				// at the end of a run. No successor or sentinel is required.
				const auto repeated = static_cast<unsigned long long>(bone) * 0x0001000100010001ull;
				while (count - i >= 4) {
					unsigned long long group;
					static_assert(sizeof(group) == 4 * sizeof(*input.Links));
					memcpy(&group, input.Links + i, sizeof(group));
					if (group != repeated) break;
					WriteSkinVertex<Grouped, false>(axes[0], input, pairs, vertices, i, largest);
					WriteSkinVertex<Grouped, false>(axes[0], input, pairs, vertices, i + 1, largest);
					WriteSkinVertex<Grouped, false>(axes[0], input, pairs, vertices, i + 2, largest);
					WriteSkinVertex<Grouped, false>(axes[0], input, pairs, vertices, i + 3, largest);
					i += 4;
				}
				// The next link can already start a different run.
				while (i < count) {
					next = input.Links[i];
					if (next != bone) break;
					WriteSkinVertex<Grouped, false>(axes[0], input, pairs, vertices, i, largest);
					++i;
				}
				continue;
			}
		} else if constexpr (!Palette) axes[0] = LoadSkinAxes<Grouped>(*bones[bone]);
		const auto &axis = axes[Palette ? bone : 0];
		do {
			WriteSkinVertex<Grouped>(axis, input, pairs, vertices, i, largest);
			if (++i == count) break;
			next = input.Links[i];
		} while (!Palette && next == bone);
	}
	return FinishSkinVertices(largest);
}

#if defined(RTS_HAS_POSE_WIDE)
// The title and WWMath fixture that provide pivot.h share its actual
// layout. Read only the current run's transform, without an address table.
__declspec(noinline) bool PackSkinPivotsAVX2(const PivotClass *pivots, const SkinInputs &src,
	int count, VertexFormatXYZNDUV2 *vertices, const SkinAxisPairs *pairs, bool bounded)
{
	struct Rows {
		const PivotClass *Pivots;
		bool Bounded;
		const Matrix3D *operator[](int i) const { return &Pivots[i].Transform; }
	};
	return PackSkinVertices<true>(Rows{pivots, bounded}, src, count, vertices, pairs);
}

// Reduce the live matrix bounds once per mesh. Independent loads across
// the plan bring the sparsely spaced pivot rows in before vertex work.
// Only referenced matrices are initialized. The two loads cover exactly
// their 48 bytes, including all three translations.
static __forceinline bool BoundedSkinPlan(const PivotClass *pivots, const SkinRunPlan &plan)
{
	static_assert(sizeof(Matrix3D) == 48 && sizeof(Vector4) == 16);
	const int runs = plan.Count;
	const auto mask = _mm256_set1_epi32(0x7fffffff);
	auto first = _mm256_setzero_si256();
	auto last = _mm_setzero_si128();
	for (int r = 0; r < runs; ++r) {
		const auto &matrix = pivots[plan.Ranges[r].Bone].Transform;
		const auto ab = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(&matrix[0].X));
		const auto c = _mm_loadu_si128(reinterpret_cast<const __m128i *>(&matrix[2].X));
		first = _mm256_max_epi32(first, _mm256_and_si256(ab, mask));
		last = _mm_max_epi32(last, _mm_and_si128(c, _mm256_castsi256_si128(mask)));
	}
	const auto high = _mm_max_epi32(last,
		_mm_max_epi32(_mm256_castsi256_si128(first), _mm256_extracti128_si256(first, 1)));
	return !_mm_movemask_epi8(_mm_cmpgt_epi32(high, _mm_set1_epi32(SkinAxisPairs::MagnitudeLimit - 1)));
}

// The compact source and all live links have already been checked. A
// rejected matrix must leave the whole range private and untouched.
__declspec(noinline) bool PackSkinWarmAVX2(const PivotClass *pivots, const SkinInputs &src,
	VertexFormatXYZNDUV2 *vertices, const SkinAxisPlanes &planes, const SkinRunPlan &plan,
	unsigned *wideVertices)
{
	if (!BoundedSkinPlan(pivots, plan)) {
		_mm256_zeroupper();
		return false;
	}
	const SkinInputs input = src;
	unsigned wide = 0;
	int i = 0;
	for (int r = 0; r < plan.Count; ++r) {
		const auto range = plan.Ranges[r];
		const int end = range.End;
		const Matrix3D &matrix = pivots[range.Bone].Transform;
		if (end - i < 4) {
			const auto axis = LoadSkinAxes<true>(matrix);
			__m256i unused = _mm256_setzero_si256();
			do {
				WriteSkinPlaneVertex<false>(axis, input, planes, vertices, i++, unused);
			} while (i < end);
			continue;
		}
		const auto rows = MakeSkinPlaneRows(_mm_loadu_ps(&matrix[0].X),
			_mm_loadu_ps(&matrix[1].X), _mm_loadu_ps(&matrix[2].X));
		wide += static_cast<unsigned>(end - i) & ~3u;
		do {
			WriteSkinPlaneFour(rows, input, planes, vertices, i);
			i += 4;
		} while (end - i >= 4);
		if (i < end) {
			// Reuse the same rows for the final 1..3 vertices. Overlap
			// only reads in this run. Repeated lanes perform identical
			// masked FP operations, and each vertex is stored once.
			WriteSkinPlaneFour<true>(rows, input, planes, vertices, end - 4, i);
			i = end;
		}
	}
	if (wideVertices) *wideVertices = wide;
	_mm256_zeroupper();
	return true;
}

static __forceinline SkinAxes LoadSkinColumns(const Matrix3D &matrix)
{
	__m128 a = _mm_loadu_ps(&matrix[0].X);
	__m128 b = _mm_loadu_ps(&matrix[1].X);
	__m128 c = _mm_loadu_ps(&matrix[2].X);
	__m128 d = _mm_setzero_ps();
	_MM_TRANSPOSE4_PS(a, b, c, d);
	const auto duplicate = [](__m128 column) {
		return _mm256_permutevar8x32_ps(_mm256_castps128_ps256(column),
			_mm256_setr_epi32(0, 1, 2, 0, 1, 2, 3, 3));
	};
	return {duplicate(a), duplicate(b), duplicate(c),
		_mm256_insertf128_ps(_mm256_setzero_ps(), d, 0)};
}

static __forceinline void WriteSkinColumns(const SkinAxes &axis, const SkinColumns &v,
	const Vector2 &uv, VertexFormatXYZNDUV2 &out)
{
	// XYZ, NXYZ and two positive zeros. The spare lanes evaluate only
	// +0 * +0 and +0 + +0, so no mask, shuffle or extra FP status is needed.
	const auto xx = _mm256_mul_ps(axis.X, _mm256_loadu_ps(v.X));
	const auto yy = _mm256_mul_ps(axis.Y, _mm256_loadu_ps(v.Y));
	const auto zz = _mm256_mul_ps(axis.Z, _mm256_loadu_ps(v.Z));
	const auto value = _mm256_add_ps(_mm256_add_ps(_mm256_add_ps(xx, yy), zz), axis.Translation);
	_mm256_storeu_si256(reinterpret_cast<__m256i *>(&out.x), _mm256_castps_si256(value));
	_mm_storeu_si128(reinterpret_cast<__m128i *>(&out.u1),
		_mm_loadl_epi64(reinterpret_cast<const __m128i *>(&uv)));
}

__declspec(noinline) bool PackSkinColumnsAVX2(const PivotClass *pivots, const Vector2 *uv,
	VertexFormatXYZNDUV2 *vertices, const SkinColumns *columns, const SkinRunPlan &plan)
{
	// A failed check leaves both the destination and MXCSR untouched.
	if (!BoundedSkinPlan(pivots, plan)) {
		_mm256_zeroupper();
		return false;
	}
	int i = 0;
	for (int r = 0; r < plan.Count; ++r) {
		const auto range = plan.Ranges[r];
		const auto axis = LoadSkinColumns(pivots[range.Bone].Transform);
		for (; i + 4 <= range.End; i += 4) {
			WriteSkinColumns(axis, columns[i], uv[i], vertices[i]);
			WriteSkinColumns(axis, columns[i + 1], uv[i + 1], vertices[i + 1]);
			WriteSkinColumns(axis, columns[i + 2], uv[i + 2], vertices[i + 2]);
			WriteSkinColumns(axis, columns[i + 3], uv[i + 3], vertices[i + 3]);
		}
		for (; i < range.End; ++i) WriteSkinColumns(axis, columns[i], uv[i], vertices[i]);
	}
	_mm256_zeroupper();
	return true;
}

__declspec(noinline) bool PackSkinBandsAVX2(const PivotClass *pivots, const SkinInputs &src,
	VertexFormatXYZNDUV2 *vertices, const SkinAxisPairs *pairs, const SkinRunPlan &plan)
{
	const int runs = plan.Count;
	if (!BoundedSkinPlan(pivots, plan)) {
		_mm256_zeroupper();
		return false;
	}

	// Both sides are now below 2^60. Keep the same operations, duplicate
	// lanes and store order as the bounded path in PackSkinVertices.
	const SkinInputs input = src;
	__m256i unused = _mm256_setzero_si256();
	int i = 0;
	for (int r = 0; r < runs; ++r) {
		const auto range = plan.Ranges[r];
		const auto axis = LoadSkinAxes<true>(pivots[range.Bone].Transform);
		for (; i + 4 <= range.End; i += 4) {
			WriteSkinVertex<true, false>(axis, input, pairs, vertices, i, unused);
			WriteSkinVertex<true, false>(axis, input, pairs, vertices, i + 1, unused);
			WriteSkinVertex<true, false>(axis, input, pairs, vertices, i + 2, unused);
			WriteSkinVertex<true, false>(axis, input, pairs, vertices, i + 3, unused);
		}
		if (i + 2 <= range.End) {
			WriteSkinVertex<true, false>(axis, input, pairs, vertices, i, unused);
			WriteSkinVertex<true, false>(axis, input, pairs, vertices, i + 1, unused);
			i += 2;
		}
		if (i < range.End) WriteSkinVertex<true, false>(axis, input, pairs, vertices, i++, unused);
	}
	_mm256_zeroupper();
	return true;
}
#endif

__declspec(noinline) bool PackSkinStreamAVX2(const Matrix3D *const *bones, const SkinInputs &src,
	int count, VertexFormatXYZNDUV2 *vertices, const SkinAxisPairs *pairs)
{
	return pairs ? PackSkinVertices<true>(bones, src, count, vertices, pairs) :
		PackSkinVertices<false>(bones, src, count, vertices, nullptr);
}

__declspec(noinline) bool PackSkinPaletteAVX2(const Matrix3D *const *bones, const SkinInputs &src,
	int count, VertexFormatXYZNDUV2 *vertices, const SkinAxisPairs *pairs)
{
	return PackSkinVertices<true, true>(bones, src, count, vertices, pairs);
}

__declspec(noinline) bool PackSkinRunsAVX2(const Matrix3D *const *bones, const SkinInputs &src,
	VertexFormatXYZNDUV2 *vertices, const SkinAxisPairs *pairs, const SkinRunPlan &plan)
{
	static_assert(sizeof(Matrix3D) == 48);
	const SkinInputs input = src;
	const int runCount = plan.Count;
	__m256i largest = _mm256_setzero_si256();
	// Bring the referenced live rows in together before the dependent
	// matrix loads. Both hints are within the same validated 48 bytes.
	for (int r = 0; r < runCount; ++r) {
		const auto *matrix = reinterpret_cast<const char *>(bones[plan.Ranges[r].Bone]);
		_mm_prefetch(matrix, _MM_HINT_T0);
		_mm_prefetch(matrix + sizeof(Matrix3D) - 1, _MM_HINT_T0);
	}
	int i = 0;
	for (int r = 0; r < runCount; ++r) {
		const auto range = plan.Ranges[r];
		const SkinAxes axis = LoadSkinAxes<true>(*bones[range.Bone]);
		for (; i + 1 < range.End; i += 2) {
			WriteSkinVertex<true>(axis, input, pairs, vertices, i, largest);
			WriteSkinVertex<true>(axis, input, pairs, vertices, i + 1, largest);
		}
		if (i < range.End) WriteSkinVertex<true>(axis, input, pairs, vertices, i++, largest);
	}
	return FinishSkinVertices(largest);
}
}
