#pragma once

#include "WWMath/colmath.h"
#include "WWMath/colmathplane.h"
#include "WWMath/frustum.h"
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include "WWMath/sphere.h"
#include <emmintrin.h>
#include <climits>
#include <cstring>
#endif

namespace rts { namespace render {

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
namespace mesh_bounds {

// Vector3 has no padding. Do not read the following field as a fourth
// coordinate, even when that field happens to be another float.
WWINLINE __m128 LoadXYZ(const Vector3 &v)
{
	return _mm_set_ps(0.0f, v.Z, v.Y, v.X);
}

template<int I>
WWINLINE __m128 Splat(const Vector3 &v)
{
	return _mm_set1_ps(I == 0 ? v.X : I == 1 ? v.Y : v.Z);
}

template<int I>
WWINLINE __m128 Splat(__m128 v)
{
	return _mm_shuffle_ps(v, v, _MM_SHUFFLE(I, I, I, I));
}

#if !defined(_M_ARM64EC)
struct Transformed
{
	__m128 point, center, extent;

	WWINLINE void Store(Vector3 &sphere, AABoxClass &box) const
	{
		const auto store = [](Vector3 &value, __m128 xyz) {
			float components[4];
			_mm_storeu_ps(components, xyz);
			value.Set(components[0], components[1], components[2]);
		};
		store(sphere, point);
		store(box.Center, center);
		store(box.Extent, extent);
	}
};

// Evaluate the three destination axes together, using this draw's matrix
// and object-space bounds. Matrix3D adds translation last for points but
// first for boxes. Keep both accumulation orders and the positive-zero
// extent seed, including under directed rounding.
template<class Coordinates>
WWINLINE bool Transform(const Matrix3D &world, const Vector3 &sphere, const Coordinates &localCenter,
	const Coordinates &localExtent, unsigned csr, Transformed &out)
{
	static_assert(sizeof(Vector4) == 4 * sizeof(float), "Expected packed matrix rows");
	__m128 x = _mm_loadu_ps(&world[0].X);
	__m128 y = _mm_loadu_ps(&world[1].X);
	__m128 z = _mm_loadu_ps(&world[2].X);
	__m128 translation = _mm_setzero_ps();
	_MM_TRANSPOSE4_PS(x, y, z, translation);
	const auto magnitude = [](__m128 axis, __m128 extent) {
		return _mm_and_ps(_mm_castsi128_ps(_mm_set1_epi32(0x7fffffff)), _mm_mul_ps(axis, extent));
	};
	const __m128 xy = _mm_add_ps(_mm_mul_ps(x, Splat<0>(sphere)), _mm_mul_ps(y, Splat<1>(sphere)));
	out.point = _mm_add_ps(_mm_add_ps(xy, _mm_mul_ps(z, Splat<2>(sphere))), translation);
	const __m128 cx = _mm_add_ps(translation, _mm_mul_ps(x, Splat<0>(localCenter)));
	const __m128 cxy = _mm_add_ps(cx, _mm_mul_ps(y, Splat<1>(localCenter)));
	out.center = _mm_add_ps(cxy, _mm_mul_ps(z, Splat<2>(localCenter)));
	const __m128 ex = _mm_add_ps(_mm_setzero_ps(), magnitude(x, Splat<0>(localExtent)));
	const __m128 exy = _mm_add_ps(ex, magnitude(y, Splat<1>(localExtent)));
	out.extent = _mm_add_ps(exy, magnitude(z, Splat<2>(localExtent)));

	// Do not publish a partial result or change the scalar handling of
	// nonfinite inputs, overflow or NaN payloads.
	const auto exceptional = [](__m128 value) {
		const __m128i exponent = _mm_set1_epi32(0x7f800000);
		return _mm_cmpeq_epi32(_mm_and_si128(_mm_castps_si128(value), exponent), exponent);
	};
	if (_mm_movemask_epi8(_mm_or_si128(exceptional(out.point),
		_mm_or_si128(exceptional(out.center), exceptional(out.extent))))) {
		_mm_setcsr(csr);
		return false;
	}
	return true;
}
#endif
} // namespace mesh_bounds
#endif

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
inline bool TryTransformMeshBounds(const Matrix3D &world, Vector3 &sphere, AABoxClass &box)
{
	const unsigned csr = _mm_getcsr();
	if ((csr & _MM_MASK_MASK) != _MM_MASK_MASK) return false;
	mesh_bounds::Transformed out;
	if (!mesh_bounds::Transform(world, sphere, box.Center, box.Extent, csr, out)) return false;
	out.Store(sphere, box);
	return true;
}

// One independent calculation, never a mesh reference or a culling result.
// The caller still reads the current model and republishes both bounds.
// A zeroed slot is empty because successful transforms mask all exceptions.
struct MeshBoundsSlot
{
	unsigned char matrix[48];
	unsigned status;
	unsigned char localSphere[16], localBox[24];
	float xyz[9];

	enum Result { Declined, Computed, Reused };
	Result Transform(const Matrix3D &world, SphereClass &sphere, AABoxClass &box)
	{
		static_assert(sizeof(world) == sizeof(matrix) && sizeof(sphere) == sizeof(localSphere) &&
			sizeof(box) == sizeof(localBox), "Expected packed mesh inputs");
		// Compare against the previous *output* status. Masked exceptions
		// only set sticky bits. With identical controls and operands, every
		// bit the calculation would set is then already present.
		if (status && status == _mm_getcsr() &&
			!std::memcmp(matrix, &world, sizeof(matrix)) &&
			!std::memcmp(localSphere, &sphere, sizeof(localSphere)) &&
			!std::memcmp(localBox, &box, sizeof(localBox))) {
			sphere.Center.Set(xyz[0], xyz[1], xyz[2]);
			box.Center.Set(xyz[3], xyz[4], xyz[5]);
			box.Extent.Set(xyz[6], xyz[7], xyz[8]);
			return Reused;
		}
		Vector3 center = sphere.Center;
		AABoxClass transformed = box;
		if (!TryTransformMeshBounds(world, center, transformed)) return Declined;
		std::memcpy(matrix, &world, sizeof(matrix));
		std::memcpy(localSphere, &sphere, sizeof(localSphere));
		std::memcpy(localBox, &box, sizeof(localBox));
		static_assert(sizeof(Vector3) == 3 * sizeof(float), "Expected packed XYZ");
		std::memcpy(xyz, &center, sizeof(center));
		std::memcpy(xyz + 3, &transformed, sizeof(transformed));
		status = _mm_getcsr();
		sphere.Center = center;
		box = transformed;
		return Computed;
	}
};
static_assert(sizeof(MeshBoundsSlot) == 128, "Bounded mesh slot size");
#endif

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
namespace mesh_bounds {

WWINLINE __m128 LoadPlane(const PlaneClass &plane)
{
	static_assert(sizeof(PlaneClass) == sizeof(__m128), "expected packed normal and D");
	__m128 values;
	std::memcpy(&values, &plane, sizeof(values));
	return values;
}

WWINLINE __m128 FlipMask(__m128 normal)
{
	// get_far_extent uses the sign bit, including negative zero.
	return _mm_andnot_ps(normal, _mm_castsi128_ps(_mm_set1_epi32(INT_MIN)));
}

template<class Coordinates>
WWINLINE bool OutsideColumns(__m128 x, __m128 y, __m128 z, __m128 d,
	__m128 flipX, __m128 flipY, __m128 flipZ, const Coordinates &center, const Coordinates &extent)
{
	const auto term = [](__m128 normal, __m128 flip, __m128 e, __m128 c) {
		return _mm_mul_ps(_mm_add_ps(_mm_xor_ps(e, flip), c), normal);
	};
	const __m128 xy = _mm_add_ps(term(x, flipX, Splat<0>(extent), Splat<0>(center)),
		term(y, flipY, Splat<1>(extent), Splat<1>(center)));
	const __m128 delta = _mm_sub_ps(_mm_add_ps(xy, term(z, flipZ, Splat<2>(extent), Splat<2>(center))), d);
	// Same strict positive-side threshold as CollisionMath::COINCIDENCE_EPSILON.
	return _mm_movemask_ps(_mm_cmpgt_ps(delta, _mm_set1_ps(0.000001f))) != 0;
}

WWINLINE void LoadColumns(const FrustumClass &frustum, __m128 &x, __m128 &y, __m128 &z, __m128 &d)
{
	x = LoadPlane(frustum.Planes[0]);
	y = LoadPlane(frustum.Planes[1]);
	z = LoadPlane(frustum.Planes[2]);
	d = LoadPlane(frustum.Planes[3]);
	_MM_TRANSPOSE4_PS(x, y, z, d);
}

template<class Coordinates>
WWINLINE bool OutsideFirstFour(const FrustumClass &frustum, const Coordinates &center, const Coordinates &extent)
{
	__m128 x, y, z, d;
	LoadColumns(frustum, x, y, z, d);
	return OutsideColumns(x, y, z, d, FlipMask(x), FlipMask(y), FlipMask(z), center, extent);
}

WWINLINE __m128 LoadNormal(const PlaneClass &plane)
{
	// Clear D before any arithmetic, even for a nonfinite plane.
	return _mm_and_ps(LoadPlane(plane),
		_mm_castsi128_ps(_mm_set_epi32(0, -1, -1, -1)));
}

WWINLINE bool OutsidePlane(__m128 normal, __m128 flip, float d, __m128 center, __m128 extent)
{
	const __m128 nearest = _mm_add_ps(_mm_xor_ps(extent, flip), center);
	const __m128 terms = _mm_mul_ps(nearest, normal);
	const __m128 sum = _mm_add_ss(terms, _mm_shuffle_ps(terms, terms, _MM_SHUFFLE(1,1,1,1)));
	const __m128 dot = _mm_add_ss(sum, _mm_shuffle_ps(terms, terms, _MM_SHUFFLE(2,2,2,2)));
	return _mm_cvtss_f32(dot) - d > 0.000001f;
}

WWINLINE bool OutsidePlane(const PlaneClass &plane, __m128 center, __m128 extent)
{
	const __m128 normal = LoadNormal(plane);
	return OutsidePlane(normal, FlipMask(normal), plane.D, center, extent);
}

WWINLINE bool OutsideLastTwo(const FrustumClass &frustum, __m128 center, __m128 extent)
{
	// Evaluating the sixth plane on a fifth-plane rejection could change
	// sticky exception flags.
	if (OutsidePlane(frustum.Planes[4], center, extent)) return true;
	return OutsidePlane(frustum.Planes[5], center, extent);
}

#if !defined(_M_ARM64EC)
// A view of plane coefficients only. Preparation does no floating-point
// arithmetic. Each mesh still evaluates its live box, under its own controls,
// in the same two stages and with the same early-outs as the unpacked view.
class MeshFrustum
{
	// Camera storage need not be aligned for __m128.
	struct Column {
		float value[4];
		void Store(__m128 data) { _mm_storeu_ps(value, data); }
		WWINLINE __m128 Load() const { return _mm_loadu_ps(value); }
	};
	Column x, y, z, d, flipX, flipY, flipZ;
	struct Tail {
		Column normal, flip;
		float distance;

		WWINLINE bool Outside(__m128 center, __m128 extent) const
		{
			return OutsidePlane(normal.Load(), flip.Load(), distance, center, extent);
		}
	} tail[2];

public:
	void Prepare(const FrustumClass &frustum)
	{
		__m128 nx, ny, nz, distance;
		LoadColumns(frustum, nx, ny, nz, distance);
		x.Store(nx); y.Store(ny); z.Store(nz); d.Store(distance);
		flipX.Store(FlipMask(nx)); flipY.Store(FlipMask(ny)); flipZ.Store(FlipMask(nz));
		for (int i = 0; i < 2; ++i) {
			const PlaneClass &plane = frustum.Planes[4 + i];
			const __m128 normal = LoadNormal(plane);
			tail[i].normal.Store(normal);
			tail[i].flip.Store(FlipMask(normal));
			tail[i].distance = plane.D;
		}
	}

	WWINLINE bool Outside(__m128 center, __m128 extent) const
	{
		return OutsideColumns(x.Load(), y.Load(), z.Load(), d.Load(), flipX.Load(), flipY.Load(),
			flipZ.Load(), center, extent) || tail[0].Outside(center, extent) || tail[1].Outside(center, extent);
	}
};
static_assert(alignof(MeshFrustum) == alignof(float), "Keep the camera's native alignment");

WWINLINE bool Outside(const FrustumClass &frustum, __m128 center, __m128 extent)
{
	return OutsideFirstFour(frustum, center, extent) || OutsideLastTwo(frustum, center, extent);
}

WWINLINE bool Outside(const MeshFrustum &frustum, __m128 center, __m128 extent)
{
	return frustum.Outside(center, extent);
}
#endif

} // namespace mesh_bounds

#if !defined(_M_ARM64EC)
enum class MeshBoundsCull { Ordinary, Visible, Outside };

// Only for a live, rigid, unaligned plain mesh on a clean root. Both model
// getters are nonvirtual. Form their exact results from the current model
// fields and feed the transformed vectors straight into the frustum tests.
// Publish writes both caches and the usual leaf and parent validity flags.
// It must not invoke callbacks, change FP modes or traverse the hierarchy.
template<class View, class Publish>
inline MeshBoundsCull TransformAndCullMeshBounds(const View &frustum, const Matrix3D &world,
	const Vector3 &minimum, const Vector3 &maximum, const Vector3 &sphere, const Publish &publish)
{
	const unsigned csr = _mm_getcsr();
	if ((csr & _MM_MASK_MASK) != _MM_MASK_MASK) return MeshBoundsCull::Ordinary;
	const __m128 lo = mesh_bounds::LoadXYZ(minimum), hi = mesh_bounds::LoadXYZ(maximum);
	const __m128 half = _mm_set1_ps(0.5f);
	const __m128 center = _mm_mul_ps(_mm_add_ps(hi, lo), half);
	const __m128 extent = _mm_mul_ps(_mm_sub_ps(hi, lo), half);
	mesh_bounds::Transformed out;
	if (!mesh_bounds::Transform(world, sphere, center, extent, csr, out)) return MeshBoundsCull::Ordinary;
	publish(out);
	if (mesh_bounds::Outside(frustum, out.center, out.extent)) return MeshBoundsCull::Outside;
	return MeshBoundsCull::Visible;
}
#endif
#endif

// Mesh submission needs only OUTSIDE. In the full frustum classification the
// opposite corner distinguishes INSIDE from OVERLAPPED, both of which draw.
// Keep the original sign-bit selection, negation, addition and plane epsilon.
inline bool CullMeshBox(const FrustumClass &frustum, const AABoxClass &box,
	bool packed = false, bool packedCorners = false)
{
	unsigned first = 0;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	// Keep scalar early rejection when FP exceptions are unmasked. Otherwise
	// evaluate four planes together, without changing the XYZ addition order.
	if (packed && (_mm_getcsr() & _MM_MASK_MASK) == _MM_MASK_MASK)
	{
		if (mesh_bounds::OutsideFirstFour(frustum, box.Center, box.Extent)) return true;
		if (packedCorners)
			return mesh_bounds::OutsideLastTwo(frustum,
				mesh_bounds::LoadXYZ(box.Center), mesh_bounds::LoadXYZ(box.Extent));
		first = 4;
	}
#else
	(void)packed;
	(void)packedCorners;
#endif
	for (unsigned int i = first; i < 6; ++i)
	{
		const PlaneClass &plane = frustum.Planes[i];
		Vector3 farExtent;
		get_far_extent(plane.N, box.Extent, &farExtent);
		Vector3 nearest = -farExtent;
		nearest += box.Center;
		if (CollisionMath::Overlap_Test(plane, nearest) == CollisionMath::POS)
			return true;
	}
	return false;
}

} }
