#include "Utility/CppMacros.h"
#include "Renderer/RenderGameClient.h"
#include "Renderer/RenderGameTexturePass.h"
#include "Renderer/RenderGameClientNative.h"
#include "Renderer/RenderTexturePublication.h"
#include "Renderer/RenderMatrixMath.h"
#include "W3DDevice/GameClient/RenderTextureOperations.h"
#include "W3DDevice/GameClient/RenderTreeTextureAtlas.h"
#include "texturemipgenerator.h"
#include "camera.h"
#ifdef _WIN64
#include "NativeW3DMeshVisibility.h"
#if defined(RTS_ZEROHOUR)
#include "NativeFusedMeshBounds.h"
#endif
#endif
#include "dx8renderer.h"
#include "vertmaterial.h"
#include "shader.h"
#include "texture.h"
#include "texturefilter.h"
#include "nativew3dsampledtexture.h"
#include "nativew3d2.h"
#include "dx8vertexbuffer.h"
#include "dx8indexbuffer.h"
#include "render2d.h"
#include "ww3d.h"

#include <cfenv>
#include <cstddef>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <windows.h>

namespace
{
int Check(bool condition, const char *message)
{
	if (condition)
		return 0;
	std::fprintf(stderr, "FAIL: %s\n", message);
	return 1;
}

#ifdef _WIN64
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
int TestMeshBoundsStream()
{
	using rts::render::TryTransformMeshBounds;
	struct Restore {
		unsigned saved = _mm_getcsr();
		~Restore() { _mm_setcsr(saved); }
	} restore;
	unsigned seed = 0x581503u;
	const auto sample = [&]() {
		seed = seed * 1664525u + 1013904223u;
		return static_cast<float>(seed >> 8) / 65536.0f - 128.0f;
	};
	const auto equal = [](const Vector3 &a, const Vector3 &b) {
		return !std::memcmp(&a, &b, sizeof(Vector3));
	};
	const unsigned masked = (restore.saved | _MM_MASK_MASK) & ~(_MM_ROUND_MASK | _MM_EXCEPT_MASK);
	const unsigned modes[] = { _MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO };
	rts::render::MeshBoundsSlot slot = {};
	for (unsigned mode : modes) {
		_mm_setcsr(masked | mode);
		for (unsigned iteration = 0; iteration < 4096; ++iteration) {
			Matrix3D world(true);
			Vector3 center, extent, sphere;
			for (int axis = 0; axis < 3; ++axis) {
				center[axis] = sample();
				extent[axis] = std::fabs(sample());
				sphere[axis] = sample();
				if (iteration) {
					for (int component = 0; component < 4; ++component)
						world[axis][component] = sample();
				}
			}
			if (iteration % 13 == 0) {
				extent.Set(-0.0f, 0.0f, -0.0f);
				center.Set(-0.0f, -0.0f, -0.0f);
				sphere = center;
				world.Set_Translation(center);
			}
			AABoxClass box(center, extent), expected = box;
			SphereClass local(sphere, 2.0f);
			SphereClass first = local;
			AABoxClass firstBox = box;
			if (slot.Transform(world, first, firstBox) == rts::render::MeshBoundsSlot::Declined ||
				slot.Transform(world, local, box) != rts::render::MeshBoundsSlot::Reused ||
				!equal(first.Center, local.Center) || !equal(firstBox.Center, box.Center) ||
				!equal(firstBox.Extent, box.Extent))
				return Check(false, "replacing a bounds slot preserves the complete packed result");
			box = expected;
			Vector3 reference = sphere;
#ifdef ALLOW_TEMPORARIES
			reference = world * reference;
#else
			world.mulVector3(reference);
#endif
			expected.Transform(world);
			if (!TryTransformMeshBounds(world, sphere, box) || !equal(reference, sphere) ||
				!equal(local.Center, reference) || !equal(firstBox.Center, expected.Center) ||
				!equal(firstBox.Extent, expected.Extent) ||
				!equal(expected.Center, box.Center) || !equal(expected.Extent, box.Extent))
				return Check(false, "mesh stream reproduces the sphere and both box vectors bitwise");
		}
	}

	Matrix3D world(true);
	const Vector3 point(-0.0f, 1.0f, 2.0f);
	Vector3 sphere = point;
	AABoxClass box(point, point);
	const auto declined = [&]() {
		const unsigned before = _mm_getcsr();
		return !TryTransformMeshBounds(world, sphere, box) && _mm_getcsr() == before &&
			equal(sphere, point) && equal(box.Center, point) && equal(box.Extent, point);
	};
	_mm_setcsr(masked & ~_MM_MASK_INVALID);
	if (!declined()) return Check(false, "unmasked mesh bounds retain the ordinary scalar path");
	_mm_setcsr(masked);
	world[0][2] = (std::numeric_limits<float>::max)();
	if (!declined()) return Check(false, "overflow leaves both bounds and FP status untouched");
	world[0][2] = std::numeric_limits<float>::quiet_NaN();
	return Check(declined(), "nonfinite transforms decline before publishing either bound");
}

int TestMeshBoundsReuse()
{
	using Slot = rts::render::MeshBoundsSlot;
	struct Restore {
		unsigned saved = _mm_getcsr();
		~Restore() { _mm_setcsr(saved); }
	} restore;
	Slot slot = {};
	Matrix3D world(true);
	SphereClass sphere(Vector3(3.5f, -1.25f, 0.0f), 4.0f);
	AABoxClass box(Vector3(-2.0f, 1.0f, 8.0f), Vector3(1.0f, 1.25f, 2.0f));
	const auto compare = [&](Slot::Result wanted) {
		const unsigned before = _mm_getcsr();
		SphereClass reference = sphere, actual = sphere;
		AABoxClass expected = box, current = box;
		const bool ok = rts::render::TryTransformMeshBounds(world, reference.Center, expected);
		const unsigned after = _mm_getcsr();
		_mm_setcsr(before);
		return slot.Transform(world, actual, current) == wanted &&
			ok == (wanted != Slot::Declined) && _mm_getcsr() == after &&
			!std::memcmp(&actual, &reference, sizeof(actual)) &&
			!std::memcmp(&current, &expected, sizeof(current));
	};
	const unsigned masked = (restore.saved | _MM_MASK_MASK) & ~(_MM_ROUND_MASK | _MM_EXCEPT_MASK);
	_mm_setcsr(masked);
	if (!compare(Slot::Computed) || !compare(Slot::Reused))
		return Check(false, "a cold bounds slot computes once and returns exact live bounds");
	world[0][1] = -0.0f;
	if (!compare(Slot::Computed)) return Check(false, "matrix sign bits invalidate the slot");
	sphere.Center.Z = -0.0f;
	if (!compare(Slot::Computed)) return Check(false, "sphere center bits invalidate the slot");
	sphere.Radius = 5.0f;
	if (!compare(Slot::Computed)) return Check(false, "sphere radius changes invalidate the slot");
	box.Extent.Y = 1.5f;
	if (!compare(Slot::Computed)) return Check(false, "box extent changes invalidate the slot");
	box.Center.X = 4.0f;
	if (!compare(Slot::Computed)) return Check(false, "box center changes invalidate the slot");

	// Use the very same bounds after moving a plane at the same address.
	FrustumClass frustum;
	for (auto &plane : frustum.Planes) plane.Set(1.0f, 0.0f, 0.0f, 100.0f);
	for (int i = 0; i < 2; ++i) {
		frustum.Planes[5].D = i ? 0.0f : 100.0f;
		SphereClass currentSphere = sphere;
		AABoxClass currentBox = box;
		if (slot.Transform(world, currentSphere, currentBox) != Slot::Reused ||
			rts::render::CullMeshBox(frustum, currentBox, true) != (i != 0))
			return Check(false, "cached bounds must still use each current frustum");
	}

	world[1][0] = 1.1f;
	const unsigned modes[] = { _MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO };
	for (unsigned mode : modes) {
		_mm_setcsr(masked | mode);
		if (!compare(Slot::Computed) || !compare(Slot::Reused))
			return Check(false, "transformed bounds, controls and sticky exceptions match the kernel");
	}
	_mm_setcsr(masked | _MM_ROUND_TOWARD_ZERO | _MM_EXCEPT_INVALID);
	if (!compare(Slot::Computed) || !compare(Slot::Reused))
		return Check(false, "a changed sticky flag cannot silently restore an old calculation");
	_mm_setcsr(masked & ~_MM_MASK_INVALID);
	if (!compare(Slot::Declined)) return Check(false, "unmasked exceptions decline cached results");
	_mm_setcsr(masked);
	world[0][0] = std::numeric_limits<float>::infinity();
	if (!compare(Slot::Declined) || !compare(Slot::Declined))
		return Check(false, "nonfinite bounds never enter the slot");
	return 0;
}

int TestLiveMeshBounds()
{
	using namespace rts::render;
	struct Restore {
		unsigned saved = _mm_getcsr();
		~Restore() { _mm_setcsr(saved); }
	} restore;
	// Deliberately avoid 16-byte alignment of the prepared plane rows.
	struct alignas(16) View {
		unsigned pad;
		mesh_bounds::MeshFrustum planes;
	} view;
	static_assert(offsetof(View, planes) == 4, "Exercise unaligned camera storage");
	Matrix3D world(true);
	FrustumClass frustum;
	Vector3 lo(0, 0, 0), hi(0, 0, 0);
	SphereClass model(Vector3(1, 0, 0), 3.0f);
	const auto compare = [&](unsigned mode) {
		_mm_setcsr(mode);
		// MeshGeometryClass::Get_Bounding_Box, followed by the existing
		// separate transform, cache publication and packed frustum test.
		SphereClass expected = model;
		AABoxClass box((hi + lo) * 0.5f, (hi - lo) * 0.5f);
		if (!TryTransformMeshBounds(world, expected.Center, box)) return false;
		const bool outside = CullMeshBox(frustum, box, true, true);
		const unsigned status = _mm_getcsr();

		_mm_setcsr(mode);
		view.planes.Prepare(frustum);
		if (_mm_getcsr() != mode) return false;
		const auto matches = [&](const auto &planes) {
			_mm_setcsr(mode);
			unsigned published = 0;
			SphereClass actual;
			AABoxClass output;
			const auto result = TransformAndCullMeshBounds(planes, world, lo, hi, model.Center,
				[&](const mesh_bounds::Transformed &bounds) {
					bounds.Store(actual.Center, output);
					actual.Radius = model.Radius;
					++published;
				});
			return _mm_getcsr() == status && published == 1 &&
				result == (outside ? MeshBoundsCull::Outside : MeshBoundsCull::Visible) &&
				!std::memcmp(&expected, &actual, sizeof(actual)) && !std::memcmp(&box, &output, sizeof(output));
		};
#if defined(RTS_ZEROHOUR)
		// Compare a cold calculation and a warm republish against the
		// separate transform and plane walk, including the sticky flags.
		using Cache = FusedMeshBounds<1>;
		Cache cache;
		Cache::Counts counts;
		for (unsigned pass = 0; pass < 2; ++pass) {
			_mm_setcsr(pass ? status : mode);
			unsigned published = 0;
			SphereClass actual;
			AABoxClass output;
			const auto result = Cache::Span(&cache).Resolve(0, view.planes, world, lo, hi, model.Center,
				[&](const mesh_bounds::Transformed &bounds) {
					bounds.Store(actual.Center, output);
					actual.Radius = model.Radius;
					++published;
				}, &counts);
			if (_mm_getcsr() != status || published != 1 || counts.hits != pass ||
				result != (outside ? MeshBoundsCull::Outside : MeshBoundsCull::Visible) ||
				std::memcmp(&expected, &actual, sizeof(actual)) || std::memcmp(&box, &output, sizeof(output)))
				return false;
		}
#endif
		return matches(frustum) && matches(view.planes);
	};

	unsigned seed = 185337u;
	const auto sample = [&]() {
		seed = seed * 1664525u + 1013904223u;
		return float(seed >> 8) / 262144.0f - 32.0f;
	};
	for (unsigned i = 0; i < 16; ++i) {
		const unsigned mode = _MM_MASK_MASK | ((i & 3u) << 13) | ((i & 4u) << 13) | ((i & 8u) << 3);
		_mm_setcsr(mode);
		world.Make_Identity();
		for (auto &p : frustum.Planes) p.Set(1, -0.0f, 0, 100);
		lo.Set(-0.0f, (std::numeric_limits<float>::denorm_min)(), -0.0f);
		hi = lo;
		for (auto &plane : frustum.Planes) {
			plane.D = -1e-6f;
			if (!compare(mode)) return Check(false, "live bounds preserve tangent and epsilon decisions");
			plane.D = -2e-6f;
			if (!compare(mode)) return Check(false, "live bounds test each current plane in place");
			plane.D = 100;
		}
		lo.X = hi.X = 2;
		frustum.Planes[4].D = 0;
		frustum.Planes[5].N.X = (std::numeric_limits<float>::max)();
		if (!compare(mode)) return Check(false, "fifth-plane rejection avoids sixth-plane overflow");
		const unsigned signaling = 0x7f800001u;
		std::memcpy(&frustum.Planes[5].D, &signaling, sizeof(signaling));
		if (!compare(mode)) return Check(false, "preparing the unused sixth plane does no arithmetic");

		for (unsigned n = 0; n < 512; ++n) {
			for (int axis = 0; axis < 3; ++axis) {
				lo[axis] = sample();
				hi[axis] = lo[axis] + std::fabs(sample());
				model.Center[axis] = sample();
				for (int col = 0; col < 4; ++col) world[axis][col] = sample();
			}
			model.Radius = std::fabs(sample());
			for (auto &plane : frustum.Planes) {
				const float x = sample(), y = sample(), z = sample();
				plane.Set(x, y, z, sample() * 512.0f);
			}
			if (!compare(mode | (n & 1u ? _MM_EXCEPT_INVALID : 0u)))
				return Check(false, "live transforms, frustum decisions and sticky flags match both separate stages");
		}
	}

	const auto declines = [&](unsigned mode) {
		_mm_setcsr(mode);
		bool published = false;
		const auto publish = [&](const mesh_bounds::Transformed &) { published = true; };
		return TransformAndCullMeshBounds(frustum, world, lo, hi, model.Center, publish) == MeshBoundsCull::Ordinary &&
			!published && _mm_getcsr() == mode &&
			TransformAndCullMeshBounds(view.planes, world, lo, hi, model.Center, publish) == MeshBoundsCull::Ordinary &&
			!published && _mm_getcsr() == mode;
	};
	world.Make_Identity();
	if (!declines(_MM_MASK_MASK & ~_MM_MASK_INVALID))
		return Check(false, "unmasked live bounds leave publication and culling to the original path");
	lo.X = hi.X = (std::numeric_limits<float>::max)();
	if (!declines(_MM_MASK_MASK | _MM_EXCEPT_INEXACT))
		return Check(false, "local min/max overflow leaves caches and flags untouched");
	lo.X = hi.X = 1;
	world[1][2] = std::numeric_limits<float>::quiet_NaN();
	return Check(declines(_MM_MASK_MASK), "unordered transform keeps the ordinary bounds path");
}

#if defined(RTS_ZEROHOUR)
int TestFusedMeshBounds()
{
	using namespace rts::render;
	struct Restore {
		unsigned saved = _mm_getcsr();
		~Restore() { _mm_setcsr(saved); }
	} restore;
	_mm_setcsr(_MM_MASK_MASK);
	using Cache = FusedMeshBounds<2>;
	Cache cache;
	Cache::Counts counts;
	Matrix3D world(true);
	FrustumClass camera;
	for (auto &plane : camera.Planes) plane.Set(1, 0, 0, 10);
	mesh_bounds::MeshFrustum planes;
	planes.Prepare(camera);
	Vector3 lo(0, -1, -1), hi(2, 1, 1);
	SphereClass model(Vector3(1, 0, 0), 4);
	const auto compare = [&](Cache::Span &span, unsigned id, bool hit) {
		const unsigned before = _mm_getcsr();
		const auto previous = counts.hits;
		unsigned referenceWrites = 0, writes = 0;
		SphereClass reference, actual;
		AABoxClass box, output;
		const auto expected = TransformAndCullMeshBounds(planes, world, lo, hi, model.Center,
			[&](const mesh_bounds::Transformed &bounds) {
				bounds.Store(reference.Center, box);
				reference.Radius = model.Radius;
				++referenceWrites;
			});
		const unsigned status = _mm_getcsr();
		_mm_setcsr(before);
		const auto result = span.Resolve(id, planes, world, lo, hi, model.Center,
			[&](const mesh_bounds::Transformed &bounds) {
				bounds.Store(actual.Center, output);
				actual.Radius = model.Radius;
				++writes;
			}, &counts);
		return _mm_getcsr() == status && counts.hits == previous + hit &&
			result == expected && writes == referenceWrites &&
			(!writes || (!std::memcmp(&reference, &actual, sizeof(actual)) && !std::memcmp(&box, &output, sizeof(output))));
	};
	Cache::Span off(nullptr);
	if (!compare(off, 1, false) || counts.views) return Check(false, "disabled fused lookup uses live bounds");
	Cache::Span first(&cache);
	if (!compare(first, 1, false) || !compare(first, 2, false) || !compare(first, 1, true) ||
		counts.views != 1 || counts.empty != 2)
		return Check(false, "callback-free siblings share one exact frustum comparison");
	model.Radius = 9;
	Cache::Span next(&cache);
	if (!compare(next, 1, true) || counts.views != 2 || counts.changes != 1)
		return Check(false, "republication uses the current radius across equal views");
	world[0][1] = -0.0f;
	if (!compare(next, 3, false) || counts.world != 1)
		return Check(false, "colliding IDs still compare signed zero in the world matrix");
	lo.X = -0.0f;
	if (!compare(next, 3, false)) return Check(false, "local minimum sign changes invalidate");
	hi.X = 4;
	if (!compare(next, 3, false)) return Check(false, "local maximum changes invalidate");
	model.Center.Z = -0.0f;
	if (!compare(next, 3, false) || counts.local != 3)
		return Check(false, "local sphere changes invalidate at the same address");
	_mm_setcsr(_MM_MASK_MASK | _MM_EXCEPT_INVALID);
	if (!compare(next, 3, false) || !compare(next, 3, true) || counts.status != 1)
		return Check(false, "an unrelated sticky bit forces a fresh bounds and cull calculation");
	_mm_setcsr(_MM_MASK_MASK | _MM_ROUND_DOWN);
	if (!compare(next, 3, false) || !compare(next, 3, true) || counts.status != 2)
		return Check(false, "rounding changes invalidate even an exactly representable transform");
	camera.Planes[5].D = -1;
	planes.Prepare(camera);
	Cache::Span moved(&cache);
	if (!compare(moved, 3, false) || !compare(moved, 3, true) || counts.camera != 1 || counts.outside != 1)
		return Check(false, "a changed sixth plane can reject and still republish on reuse");
	_mm_setcsr(_MM_MASK_MASK & ~_MM_MASK_INVALID);
	if (!compare(moved, 3, false) || counts.declined != 1)
		return Check(false, "unmasked exceptions decline a previously cached result");
	_mm_setcsr(_MM_MASK_MASK);
	world[0][0] = std::numeric_limits<float>::infinity();
	if (!compare(moved, 3, false) || !compare(moved, 3, false) || counts.declined != 3)
		return Check(false, "nonfinite transforms do not publish or enter the fused cache");
	return 0;
}

int TestMeshCameraChanges()
{
	using namespace rts::render;
	struct Restore {
		unsigned saved = _mm_getcsr();
		~Restore() { _mm_setcsr(saved); }
	} restore;
	_mm_setcsr(_MM_MASK_MASK);
	Matrix3D world(true);
	world.Set_Translation(Vector3(0, 0, -20));
	const Vector3 lo(-1, -1, -1), hi(1, 1, 1), sphere(0, 0, 0);
	using Cache = FusedMeshBounds<1>;
	Cache cache;
	const auto check = [&](CameraClass &camera, MeshBoundsCull expected) {
		unsigned published = 0;
		Vector3 point;
		AABoxClass box;
		const auto &live = camera.Get_Frustum();
		const auto *planes = camera.Peek_Mesh_Frustum();
		if (!planes) return false;
		const unsigned before = _mm_getcsr();
		const auto result = TransformAndCullMeshBounds(*planes, world, lo, hi, sphere,
			[&](const mesh_bounds::Transformed &bounds) {
				bounds.Store(point, box);
				++published;
			});
		const unsigned status = _mm_getcsr();
		_mm_setcsr(before);
		Vector3 cachedPoint;
		AABoxClass cachedBox;
		const auto cached = Cache::Span(&cache).Resolve(0, *planes, world, lo, hi, sphere,
			[&](const mesh_bounds::Transformed &bounds) {
				bounds.Store(cachedPoint, cachedBox);
				++published;
			}, nullptr);
		return published == 2 && cached == result && _mm_getcsr() == status &&
			!std::memcmp(&cachedPoint, &point, sizeof(point)) && !std::memcmp(&cachedBox, &box, sizeof(box)) &&
			result == expected && point.Z == -20 && box.Center.Z == -20 &&
			CullMeshBox(live, box, true, true) == (expected == MeshBoundsCull::Outside);
	};
	CameraClass camera;
	if (!check(camera, MeshBoundsCull::Visible) || !check(camera, MeshBoundsCull::Visible))
		return Check(false, "successive leaves share the live camera");
	// A different consumer can refresh the ordinary frustum between
	// siblings. FrustumValid by itself cannot certify the packed layout.
	const auto callback = [&] {
		camera.Set_Position(Vector3(500, 0, 0));
		camera.Get_Frustum();
	};
	callback();
	if (!check(camera, MeshBoundsCull::Outside))
		return Check(false, "a callback may move and refresh the same camera");
	camera.Set_Transform(Matrix3D(true));
	if (camera.Peek_Mesh_Frustum()) return Check(false, "a dirty camera cannot validate a hierarchy during culling");
	if (!check(camera, MeshBoundsCull::Visible))
		return Check(false, "the mesh can be the first consumer after a transform change");
	CameraClass copy(camera);
	camera.Set_Clip_Planes(1, 10);
	if (!check(camera, MeshBoundsCull::Outside) || !check(copy, MeshBoundsCull::Visible))
		return Check(false, "copied cameras have independent clip planes");
	camera = copy;
	if (!check(camera, MeshBoundsCull::Visible))
		return Check(false, "camera assignment replaces an already prepared view");

	struct CustomCamera : CameraClass {
		void ChangePlane() { Frustum.Planes[0].Set(1, 0, 0, -100); }
	} custom;
	if (!check(custom, MeshBoundsCull::Visible)) return Check(false, "custom camera starts visible");
	custom.ChangePlane();
	return Check(check(custom, MeshBoundsCull::Outside), "custom cameras can edit protected planes in place");
}
#endif
#endif

int TestMeshFrustumRejection()
{
	using rts::render::CullMeshBox;
	FrustumClass frustum;
	// Isolate each plane in turn. Tangent and epsilon-distance point
	// boxes must be retained, even when comparing negative zero normals.
	const float offsets[] = { -2e-6f, -1e-6f, -0.0f, 0.0f, 1e-6f, 2e-6f };
	for (unsigned int plane = 0; plane < 6; ++plane)
	{
		for (unsigned int i = 0; i < 6; ++i)
			frustum.Planes[i].Set(1.0f, 0.0f, 0.0f, 100.0f);
		const float sign = (plane & 1) ? -1.0f : 1.0f;
		frustum.Planes[plane].Set(sign, -0.0f, 0.0f, 0.0f);
		for (float delta : offsets)
		{
			const AABoxClass point(Vector3(sign * delta, 0, 0), Vector3(0, 0, 0));
			const bool original = CollisionMath::Overlap_Test(frustum, point) == CollisionMath::OUTSIDE;
			if (original != (delta > 1e-6f) || CullMeshBox(frustum, point) != original ||
				CullMeshBox(frustum, point, true) != original ||
				CullMeshBox(frustum, point, true, true) != original)
				return Check(false, "mesh culling preserves plane tolerance on every face");
		}
	}

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	// A fifth-plane rejection must leave an overflowing sixth plane untouched.
	// Compare complete sticky status with the existing four-plane path.
	struct Restore {
		unsigned saved = _mm_getcsr();
		~Restore() { _mm_setcsr(saved); }
	} restore;
	const unsigned masked = (restore.saved | _MM_MASK_MASK) & ~(_MM_ROUND_MASK | _MM_EXCEPT_MASK);
	const unsigned modes[] = { _MM_ROUND_NEAREST, _MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO };
	const auto sameStatus = [&](const AABoxClass &box, unsigned control) {
		_mm_setcsr(control);
		const bool original = CullMeshBox(frustum, box, true);
		const unsigned status = _mm_getcsr();
		_mm_setcsr(control);
		const bool actual = CullMeshBox(frustum, box, true, true);
		const bool exact = original == actual && status == _mm_getcsr();
		_mm_setcsr(restore.saved);
		return exact;
	};
	for (unsigned i = 0; i < 5; ++i)
		frustum.Planes[i].Set(1.0f, -0.0f, 0.0f, i == 4 ? 0.0f : 100.0f);
	frustum.Planes[5].Set((std::numeric_limits<float>::max)(), 0, 0, 0);
	const AABoxClass early(Vector3(2, 0, 0), Vector3(0, 0, 0));
	for (unsigned mode : modes)
		if (!sameStatus(early, masked | mode))
			return Check(false, "mesh culling preserves the fifth-plane early exit");
#endif
	unsigned int inside = 0, outside = 0, overlapping = 0;
	unsigned int seed = 0x7117U;
	auto sample = [&seed]() {
		seed = seed * 1664525U + 1013904223U;
		return static_cast<float>(seed >> 8) / 16777216.0f;
	};
	for (unsigned int pass = 0; pass < 4; ++pass)
	{
		// Reuse one frustum address while changing orientation, camera
		// origin, clip distances and reflection parity between passes.
		Matrix3D camera(true);
		if (pass & 1) camera[0][0] = -1.0f;
		if (pass & 2)
		{
			camera[1][1] = 0.0f;
			camera[1][2] = -1.0f;
			camera[2][1] = 1.0f;
			camera[2][2] = 0.0f;
		}
		camera.Set_Translation(Vector3(11.0f * pass, 6.0f, -4.0f));
		frustum.Init(camera, Vector2(-1.1f, -0.8f), Vector2(0.9f, 0.7f),
			0.25f + pass, 100.0f + pass * 10.0f);
		for (unsigned int i = 0; i < 4096; ++i)
		{
			Vector3 center, extent;
			for (int axis = 0; axis < 3; ++axis)
			{
				center[axis] = 300.0f * sample() - 150.0f;
				extent[axis] = i % 7 == 0 ? 0.0f : 30.0f * sample();
			}
			const AABoxClass box(center, extent);
			const CollisionMath::OverlapType original = CollisionMath::Overlap_Test(frustum, box);
			if (CullMeshBox(frustum, box) != (original == CollisionMath::OUTSIDE) ||
				CullMeshBox(frustum, box, true) != (original == CollisionMath::OUTSIDE) ||
				CullMeshBox(frustum, box, true, true) != (original == CollisionMath::OUTSIDE))
				return Check(false, "mesh box rejection matches full classification");
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
			if (!sameStatus(box, masked | modes[i % 4]))
				return Check(false, "mesh culling preserves control and status under directed rounding");
#endif
			if (original == CollisionMath::OUTSIDE) ++outside;
			else if (original == CollisionMath::INSIDE) ++inside;
			else ++overlapping;
		}
	}
	return Check(inside && outside && overlapping, "mesh culling fixture exercises all classifications");
}
#endif

class InspectRender2D : public Render2DClass
{
public:
	const Vector2 &Vertex(int index) const { return Vertices[index]; }
};

class InspectRender2DText : public Render2DTextClass
{
public:
	const Vector2 &Vertex(int index) const { return Vertices[index]; }
};

int TestNative2DTileAlignment()
{
	int result = 0;
	const bool previousBias = WW3D::Is_Screen_UV_Biased();
	const RectClass previousResolution = Render2DClass::Get_Screen_Resolution();
	WW3D::Set_Screen_UV_Bias(true);
	const int widths[] = { 101, 800 };
	const int heights[] = { 79, 600 };
	for (int resolution = 0; resolution < 2; ++resolution)
	{
		const float width = static_cast<float>(widths[resolution]);
		const float height = static_cast<float>(heights[resolution]);
		Render2DClass::Set_Screen_Resolution(RectClass(0, 0, width, height));
		InspectRender2D image;
		image.Enable_Native_Pixel_Centers(true);
		image.Set_Coordinate_Range(RectClass(0, 0, width, height));
		image.Add_Quad(RectClass(10, 5, 20, 15));
		image.Add_Quad(RectClass(20, 5, 30, 15));
		const float left = 20.0f * 2.0f / width - 1.0f;
		result |= Check(std::fabs(image.Vertex(2).X - left) < 0.00001f &&
			std::fabs(image.Vertex(4).X - left) < 0.00001f,
			"native repeated image tiles meet at the D3D11 pixel boundary");
		result |= Check(std::fabs(image.Vertex(0).Y -
			(1.0f - 5.0f * 2.0f / height)) < 0.00001f,
			"native image top remains pixel aligned");
		InspectRender2D legacyAligned;
		legacyAligned.Set_Coordinate_Range(RectClass(0, 0, width, height));
		legacyAligned.Add_Quad(RectClass(10, 5, 20, 15));
		result |= Check(std::fabs(legacyAligned.Vertex(0).X -
			(9.5f * 2.0f / width - 1.0f)) < 0.00001f,
			"default 2D geometry retains its existing half-pixel offset");
		InspectRender2DText text;
		text.Set_Coordinate_Range(RectClass(0, 0, width, height));
		text.Add_Quad(RectClass(10, 5, 20, 15));
		result |= Check(std::fabs(text.Vertex(0).X -
			(9.5f * 2.0f / width - 1.0f)) < 0.00001f,
			"text geometry retains its existing half-pixel offset");
	}
	WW3D::Set_Screen_UV_Bias(previousBias);
	Render2DClass::Set_Screen_Resolution(previousResolution);
	return result;
}

const wchar_t *kWindowClassName = L"GeneralsGameCodeNativeTitleCameraAdapterTest";

LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
	return DefWindowProcW(window, message, wparam, lparam);
}

HWND CreateHiddenWindow()
{
	WNDCLASSEXW windowClass = {};
	windowClass.cbSize = sizeof(windowClass);
	windowClass.lpfnWndProc = WindowProcedure;
	windowClass.hInstance = GetModuleHandleW(0);
	windowClass.lpszClassName = kWindowClassName;
	RegisterClassExW(&windowClass);
	return CreateWindowExW(0, kWindowClassName, L"Native title camera adapter",
		WS_OVERLAPPEDWINDOW, 0, 0, 101, 79, 0, 0, windowClass.hInstance, 0);
}

// This sink observes the actual paired title adapter's complete output, not a
// copy of its conversion algorithm. Keeping malformed RED outputs here also
// prevents an invalid viewport from reaching the real GPU. The bootstrap still
// supplies the actual target-resolution query used by production.
class CameraOutputSink : public rts::render::IGameRenderClientNativeOwner
{
public:
	CameraOutputSink() : snapshots(0), viewportCount(0), commandCount(0), failures(0),
		lastFailure(rts::render::RENDER_RESULT_OK), operational(true),
		targetInfo()
	{
		targetInfo.width = 101;
		targetInfo.height = 79;
		targetInfo.format = rts::render::RENDER_FORMAT_B8G8R8A8_UNORM;
		targetInfo.multisampleCount = 1;
	}
	bool IsInitialized() const override { return true; }
	bool IsOperational() const override { return operational; }
	rts::render::RenderResult GetGameRenderTargetInfo(
		rts::render::RenderBackBufferInfo *info) const override
	{
		if (info == 0)
			return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
		*info = targetInfo;
		return rts::render::RENDER_RESULT_OK;
	}
	rts::render::RenderResult SetGameShaderCullInverted(bool) override
	{
		return rts::render::RENDER_RESULT_OK;
	}
	rts::render::RenderResult ApplyGameShaderBits(unsigned int bits) override
	{
		rts::render::TrackLegacyShaderBits(bits);
		return rts::render::RENDER_RESULT_OK;
	}
	rts::render::GameRenderTargetKind ActiveRenderTargetKind() const override
	{
		return rts::render::GAME_RENDER_TARGET_BACK_BUFFER;
	}
	rts::render::RenderResult SetGameRenderCameraSnapshot(
		const rts::render::GameCameraSnapshot &value) override
	{
		++snapshots;
		snapshot = value;
		return rts::render::RENDER_RESULT_OK;
	}
	rts::render::RenderResult SetGameViewport(
		const rts::render::RenderViewport &value) override
	{
		++viewportCount;
		viewport = value;
		return rts::render::RENDER_RESULT_OK;
	}
	rts::render::RenderResult ExecuteGameRenderCommand(
		const rts::render::GameRenderCommand &command) override
	{
		// Observe the actual Apply command path without forwarding RED payloads
		// to the GPU or retaining pointers to its synchronous matrix payloads.
		if (commandCount < 2)
		{
			commandTypes[commandCount] = command.type;
			commandSlots[commandCount] = command.value0;
			commandMatrixPresent[commandCount] =
				(command.type == rts::render::GAME_RENDER_COMMAND_SET_TRANSFORM ||
				 command.type == rts::render::GAME_RENDER_COMMAND_SET_PROJECTION_WITH_Z_BIAS) &&
				command.input != 0 && command.inputBytes == sizeof(rts::render::RenderMatrix4);
			if (commandMatrixPresent[commandCount])
				commandMatrices[commandCount] =
					*static_cast<const rts::render::RenderMatrix4 *>(command.input);
		}
		++commandCount;
		if (rejectTextureFilters && command.type ==
			rts::render::GAME_RENDER_COMMAND_SET_TEXTURE_FILTERS)
			return rts::render::RENDER_RESULT_FAILED;
		if (command.type == rts::render::GAME_RENDER_COMMAND_GET_TRANSFORM &&
			command.output != 0 && command.outputBytes == sizeof(transformReply))
			*static_cast<rts::render::RenderMatrix4 *>(command.output) = transformReply;
		if (command.type == rts::render::GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE &&
			command.value1 == rts::render::GAME_TEXTURE_STAGE_MAX_ANISOTROPY)
		{
			++anisotropyCount;
			anisotropyValid = anisotropyValid && command.value2 == 1U;
		}
		return rts::render::RENDER_RESULT_OK;
	}
	void RecordGameFailure(rts::render::RenderResult value) override
	{
		++failures;
		lastFailure = value;
	}
	void ResetObservations()
	{
		snapshots = 0;
		viewportCount = 0;
		commandCount = 0;
		failures = 0;
		lastFailure = rts::render::RENDER_RESULT_OK;
	}
	unsigned int snapshots;
	unsigned int anisotropyCount = 0;
	bool anisotropyValid = true;
	bool rejectTextureFilters = false;
	bool rejectTreeBarrier = false;
	unsigned treeBarriers = 0;
	rts::render::RenderResult FlushGameTextureDraws() override
	{
		++treeBarriers;
		return rejectTreeBarrier ? rts::render::RENDER_RESULT_FAILED : rts::render::RENDER_RESULT_OK;
	}
	unsigned int viewportCount;
	unsigned int commandCount;
	unsigned int failures;
	rts::render::RenderResult lastFailure;
	bool operational;
	rts::render::RenderBackBufferInfo targetInfo;
	rts::render::GameCameraSnapshot snapshot;
	rts::render::RenderViewport viewport;
	rts::render::GameRenderCommandType commandTypes[2];
	unsigned int commandSlots[2];
	bool commandMatrixPresent[2];
	rts::render::RenderMatrix4 commandMatrices[2];
	rts::render::RenderMatrix4 transformReply;
};

int TestTransformConvention(CameraOutputSink *sink)
{
	using namespace rts::render;
	int result = 0;
	Matrix3D affine(true);
	affine[0][0] = 0.0f;
	affine[0][1] = -1.0f;
	affine[1][0] = 1.0f;
	affine[1][1] = 0.0f;
	affine.Set_Translation(Vector3(7.0f, 11.0f, 13.0f));
	sink->ResetObservations();
	SetGameTransform(GAME_TRANSFORM_WORLD, affine);
	const RenderMatrix4 &world = sink->commandMatrices[0];
	result |= Check(world.values[12] == 7.0f && world.values[13] == 11.0f &&
		world.values[14] == 13.0f && world.values[3] == 0.0f &&
		world.values[7] == 0.0f && world.values[11] == 0.0f && world.values[15] == 1.0f,
		"affine translation reaches D3D row-vector constants, preserving homogeneous w");
#ifdef _WIN64
	const RenderMatrix4 expectedWorld = world;
	sink->ResetObservations();
	{
		GameRigidMeshScope rigid(affine);
		rigid.Draw(&affine, sink, 5, 3, 1, 2, 7);
	}
	result |= Check(sink->commandCount == 2 && sink->failures == 0 &&
		sink->commandTypes[0] == GAME_RENDER_COMMAND_SET_TRANSFORM &&
		sink->commandSlots[0] == GAME_TRANSFORM_WORLD && sink->commandMatrixPresent[0] &&
		std::memcmp(&sink->commandMatrices[0], &expectedWorld, sizeof(expectedWorld)) == 0 &&
		sink->commandTypes[1] == GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES &&
		sink->commandSlots[1] == 3,
		"pinned mesh emits world then one ordinary draw when instancing is unsupported");
#endif
	// A 90-degree Z rotation followed by translation maps (2,3,5) to
	// (4,13,18). Evaluate the row-vector operation consumed by the shader.
	const float point[4] = { 2.0f, 3.0f, 5.0f, 1.0f };
	const float expected[4] = { 4.0f, 13.0f, 18.0f, 1.0f };
	for (unsigned int column = 0; column < 4; ++column)
	{
		float transformed = 0.0f;
		for (unsigned int row = 0; row < 4; ++row)
			transformed += point[row] * world.values[row * 4 + column];
		result |= Check(transformed == expected[column],
			"shader row-vector transform rotates and translates the known point");
	}
	Matrix4x4 matrix;
	for (unsigned int row = 0; row < 4; ++row)
		for (unsigned int column = 0; column < 4; ++column)
			matrix[row][column] = static_cast<float>(row * 4 + column + 1);
	sink->ResetObservations();
	SetGameTransform(GAME_TRANSFORM_PROJECTION, matrix);
	for (unsigned int row = 0; row < 4; ++row)
		for (unsigned int column = 0; column < 4; ++column)
			result |= Check(sink->commandMatrices[0].values[column * 4 + row] == matrix[row][column],
				"typed projection transposes WWMath to D3D");
	sink->transformReply = sink->commandMatrices[0];
	float raw[16];
	GetGameTransform(GAME_TRANSFORM_PROJECTION, raw);
	for (unsigned int row = 0; row < 4; ++row)
		for (unsigned int column = 0; column < 4; ++column)
			result |= Check(raw[column * 4 + row] == matrix[row][column],
				"opaque GetGameTransform returns renderer row-vector bytes");
	Matrix4x4 typedReply;
	GetGameTransform(GAME_TRANSFORM_PROJECTION, &typedReply);
	for (unsigned int row = 0; row < 4; ++row)
		for (unsigned int column = 0; column < 4; ++column)
			result |= Check(typedReply[row][column] == matrix[row][column],
				"typed WWMath GetGameTransform preserves column-vector layout");
	sink->ResetObservations();
	SetGameTransform(GAME_TRANSFORM_TEXTURE0, static_cast<const void *>(raw));
	for (unsigned int index = 0; index < 16; ++index)
		result |= Check(sink->commandMatrices[0].values[index] == sink->transformReply.values[index],
			"opaque facade transform roundtrip preserves D3D constants");
	RenderMatrix4x4 rawProjective;
	RenderMatrixTranslation(&rawProjective, 7.0f, 11.0f, 13.0f);
	rawProjective.m[0][3] = 0.125f;
	rawProjective.m[1][2] = 0.75f;
	sink->ResetObservations();
	SetGameTransform(GAME_TRANSFORM_TEXTURE0, &rawProjective);
	for (unsigned int row = 0; row < 4; ++row)
		for (unsigned int column = 0; column < 4; ++column)
			result |= Check(sink->commandMatrices[0].values[row * 4 + column] ==
				rawProjective.m[row][column],
				"opaque projective transform preserves asymmetric row-vector fields");

	// Terrain noise coordinates use this row-vector Get/inverse/scale/translate
	// chain. A paired transpose can pass a roundtrip while reversing this order.
	RenderMatrix4x4 rawView;
	RenderMatrixTranslation(&rawView, 4.0f, 8.0f, 12.0f);
	for (unsigned int row = 0; row < 4; ++row)
		for (unsigned int column = 0; column < 4; ++column)
			sink->transformReply.values[row * 4 + column] = rawView.m[row][column];
	RenderMatrix4x4 readView, inverseView, scale, offset, noise;
	GetGameTransform(GAME_TRANSFORM_VIEW, &readView);
	float determinant = 0.0f;
	result |= Check(RenderMatrixInverse(&inverseView, &determinant, &readView),
		"raw view matrix remains invertible for terrain texture coordinates");
	RenderMatrixScaling(&scale, 2.0f, 3.0f, 4.0f);
	RenderMatrixTranslation(&offset, 0.25f, 0.5f, 0.75f);
	RenderMatrixMultiply(&noise, &inverseView, &scale);
	RenderMatrixMultiply(&noise, &noise, &offset);
	sink->ResetObservations();
	SetGameTransform(GAME_TRANSFORM_TEXTURE2, &noise);
	const float cameraPoint[4] = { 4.0f, 8.0f, 12.0f, 1.0f };
	const float expectedNoise[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
	for (unsigned int column = 0; column < 4; ++column)
	{
		float transformed = 0.0f;
		for (unsigned int row = 0; row < 4; ++row)
			transformed += cameraPoint[row] *
				sink->commandMatrices[0].values[row * 4 + column];
		result |= Check(transformed == expectedNoise[column],
			"terrain raw matrix arithmetic preserves inverse-scale-translation order");
	}
	CameraClass camera;
	camera.Set_Transform(affine);
	Matrix3D view;
	Matrix4x4 projection;
	camera.Get_View_Matrix(&view);
	camera.Get_D3D_Projection_Matrix(&projection);
	sink->ResetObservations();
	SetGameRenderCamera(&camera);
	result |= Check(sink->snapshots == 1, "translated camera publishes a snapshot");
	for (unsigned int row = 0; row < 4; ++row)
		for (unsigned int column = 0; column < 4; ++column)
		{
			const float expectedView = row < 3 ? view[row][column] :
				(column == 3 ? 1.0f : 0.0f);
			result |= Check(sink->snapshot.view.values[column * 4 + row] == expectedView &&
				sink->snapshot.projection.values[column * 4 + row] == projection[row][column],
				"paired title camera snapshots follow the D3D matrix convention");
		}
	TheDX8MeshRenderer.Set_Camera(0);
	return result;
}

class MaterialMapperProbe : public TextureMapperClass
{
public:
	explicit MaterialMapperProbe(CameraOutputSink *sink) :
		TextureMapperClass(0), sink(sink), calls(0), uvSource(-1),
		materialWasPublished(false) {}
	TextureMapperClass *Clone() const override { return 0; }
#if !defined(RTS_GENERALS)
	void Calculate_Texture_Matrix(Matrix4x4 &) override {}
#endif
	void Apply(int source) override
	{
		++calls;
		uvSource = source;
		materialWasPublished = sink->commandCount == 1 &&
			sink->commandTypes[0] == rts::render::GAME_RENDER_COMMAND_SET_MATERIAL;
	}
	CameraOutputSink *sink;
	unsigned int calls;
	int uvSource;
	bool materialWasPublished;
};

int TestMaterialMapperSubmission(CameraOutputSink *sink)
{
	VertexMaterialClass material;
	MaterialMapperProbe *mapper = new MaterialMapperProbe(sink);
	material.Set_Mapper(mapper, 0);
	material.Set_UV_Source(0, 1);
	int result = 0;
	sink->ResetObservations();
	rts::render::SetGameMaterial(&material);
	result |= Check(mapper->calls == 1 && mapper->uvSource == 1 &&
		mapper->materialWasPublished,
		"direct native mesh material publishes its mapper after material state");
	sink->ResetObservations();
	material.Apply();
	result |= Check(mapper->calls == 2 && mapper->materialWasPublished,
		"native VertexMaterial Apply runs its mapper exactly once");
	mapper->Release_Ref();
	return result;
}

class TextureApplyProbe : public TextureClass
{
public:
	TextureApplyProbe(bool publishTexture) :
		TextureClass(1, 1, WW3D_FORMAT_A8R8G8B8, MIP_LEVELS_1,
			TextureBaseClass::POOL_MANAGED, false, true, false),
		m_publishTexture(publishTexture), m_applyCalls(0) {}

	virtual void Apply(unsigned int stage) override
	{
		++m_applyCalls;
		rts::render::PublishTextureStage(stage,
			m_publishTexture ? static_cast<TextureBaseClass *>(this) : nullptr);
	}

	bool m_publishTexture;
	unsigned int m_applyCalls;
};

static_assert(rts::render::GAME_TEXTURE_STAGE_MAX_ANISOTROPY == 16,
	"existing texture-stage command ordinals remain stable");
static_assert(rts::render::GAME_TEXTURE_STAGE_MAX_MIP_LEVEL == 17,
	"native mip-LOD state is appended after existing texture-stage commands");

bool PublishLODTestMipChain(TextureClass *texture, unsigned int mipCount)
{
	if (texture == 0 || mipCount < 2 || mipCount > 3) return false;
	static const unsigned char mip0[4 * 4 * 4] = {};
	static const unsigned char mip1[2 * 2 * 4] = {};
	static const unsigned char mip2[1 * 1 * 4] = {};
	rts::render::NativeW3DSampledTextureMipView mips[3];
	mips[0].data = mip0;
	mips[0].dataSize = sizeof(mip0);
	mips[0].rowPitch = 4 * 4;
	mips[1].data = mip1;
	mips[1].dataSize = sizeof(mip1);
	mips[1].rowPitch = 2 * 4;
	mips[2].data = mip2;
	mips[2].dataSize = sizeof(mip2);
	mips[2].rowPitch = 1 * 4;
	rts::render::NativeW3DSampledTextureUpload upload;
	return upload.Prepare(WW3D_FORMAT_A8R8G8B8, 4, 4, mipCount, 1,
		mips, mipCount) && texture->Apply_Native_Texture(upload.Descriptor(),
		upload.Subresources(), upload.SubresourceCount(),
		WW3D_FORMAT_A8R8G8B8, true);
}

int TestNativeTextureApplyBoundary(CameraOutputSink *sink)
{
	int result = 0;
	TextureApplyProbe guardedTexture(false);
	sink->operational = false;
	sink->ResetObservations();
	rts::render::SetGameTexture(0, &guardedTexture);
	result |= Check(guardedTexture.m_applyCalls == 0 && sink->failures != 0 &&
		sink->lastFailure == rts::render::RENDER_RESULT_INVALID_ARGUMENT,
		"native texture binding rejects an unpublished owner before lazy Apply");
	sink->operational = true;

	TextureApplyProbe nullTexture(false);
	sink->ResetObservations();
	rts::render::SetGameTexture(0, &nullTexture);
	result |= Check(nullTexture.m_applyCalls == 1 && sink->failures == 0 &&
		sink->commandCount == 1 &&
		sink->commandTypes[0] ==
		rts::render::GAME_RENDER_COMMAND_SET_TEXTURE,
		"native texture binding applies the texture before honoring a published null texture");

	TextureApplyProbe unavailableTexture(true);
	sink->ResetObservations();
	rts::render::SetGameTexture(1, &unavailableTexture);
	result |= Check(unavailableTexture.m_applyCalls == 1 && sink->failures != 0 &&
		sink->lastFailure == rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
		sink->commandCount == 0,
		"native texture binding preserves legitimate acquisition failures after Apply");
	return result;
}

int TestTextureFilterSubmission(CameraOutputSink *sink)
{
	using namespace rts::render;
	TextureFilterClass filter;
	sink->ResetObservations();
	filter.Apply(2);
	int result = Check(sink->commandCount == 5 && sink->failures == 0 &&
		sink->commandTypes[0] == GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE,
		"standalone filtering retains the individual setters");
	NativeGameRenderOwnerScope scope;
	sink->ResetObservations();
	result |= Check(!TrySetGameTextureFilters(2, ~0U, 0, 0, true, false) &&
		sink->commandCount == 0, "malformed filters request fallback before dispatch");
	filter.Apply(2);
	result |= Check(sink->commandCount == 1 && sink->failures == 0 &&
		sink->commandTypes[0] == GAME_RENDER_COMMAND_SET_TEXTURE_FILTERS &&
		sink->commandSlots[0] == 2, "pinned filtering emits one command at its original stage");
	sink->ResetObservations();
	sink->rejectTextureFilters = true;
	filter.Apply(2);
	sink->rejectTextureFilters = false;
	result |= Check(sink->commandCount == 1 && sink->failures == 1 &&
		sink->lastFailure == RENDER_RESULT_FAILED,
		"an owner rejection is reported without replaying the individual setters");
	sink->ResetObservations();
	return result;
}

int TestTreeAtlasDrawFailure(CameraOutputSink &sink)
{
	RenderTreeTextureAtlas atlas;
	TextureClass deferred(64, 64, WW3D_FORMAT_A8R8G8B8, MIP_LEVELS_ALL,
		TextureBaseClass::POOL_MANAGED, false, true, false);
	const auto before = sink.treeBarriers;
	sink.rejectTreeBarrier = true;
	const bool failed = atlas.begin(64) && !atlas.publish(&deferred) &&
		atlas.finish() && !atlas.publish(&deferred);
	sink.rejectTreeBarrier = false;
	return Check(failed && sink.treeBarriers == before + 1 && !deferred.Is_Initialized(),
		"unfinished trees never enter the queue and a failed draw fence cannot publish a texture");
}

int TestTreeAtlasPixels(unsigned width)
{
	RenderTreeTextureAtlas atlas;
	if (atlas.begin(0) || atlas.begin(32) || atlas.begin(129) || atlas.begin(4096) ||
		!atlas.begin(width)) return Check(false, "tree atlas dimensions fit a complete power-of-two chain");
	std::vector<unsigned char> expected(width * width * 4);
	const unsigned char *levels[RenderTreeTextureAtlas::TileLevels] = {};
	if (atlas.place(0, 0, levels)) return Check(false, "tree tile needs every source level");
	std::vector<unsigned char> tile[RenderTreeTextureAtlas::TileLevels];
	for (unsigned i = 0; i < RenderTreeTextureAtlas::TileLevels; ++i) {
		const unsigned size = 64u >> i;
		tile[i].resize(size * size * 4);
		levels[i] = tile[i].data();
	}
	if (atlas.place(1, 0, levels) || atlas.place(64, 1, levels) ||
		atlas.place(width, 0, levels) || atlas.place(0, ~63u, levels))
		return Check(false, "invalid tree placement is rejected before writing pixels");

	// Two neighbors, a half-tile with transparent padding, a far corner
	// and a replacement. Every other atlas cell must stay transparent.
	const unsigned coords[][2] = {{0, 0}, {64, 0}, {0, 64},
		{width - 64, width - 64}, {64, 0}};
	unsigned seed = 719;
	for (unsigned t = 0; t < 5; ++t) {
		const unsigned x = coords[t][0], y = coords[t][1];
		for (unsigned row = 0; row < 64; ++row) {
			for (unsigned col = 0; col < 64; ++col)
				for (unsigned c = 0; c < 4; ++c) {
					seed = 1664525U * seed + 1013904223U;
					const unsigned char value = t == 2 && (row >= 32 || col >= 32) ?
						0 : static_cast<unsigned char>(seed >> 24);
					tile[0][(row * 64 + col) * 4 + c] = value;
					expected[((y + 63 - row) * width + x + col) * 4 + c] = value;
				}
		}
		// Match the per-channel integer filter in TileData::doMip.
		for (unsigned i = 1; i < RenderTreeTextureAtlas::TileLevels; ++i) {
			const unsigned w = 64u >> i;
			for (unsigned j = 0; j < w * w; ++j) {
				const unsigned base = ((j / w) * 4 * w + (j % w) * 2) * 4;
				for (unsigned c = 0; c < 4; ++c) {
					const unsigned char *p = levels[i - 1] + base + c;
					tile[i][4 * j + c] = static_cast<unsigned char>(
						(p[0] + p[4] + p[8 * w] + p[8 * w + 4] + 2) / 4);
				}
			}
		}
		if (!atlas.place(x, y, levels)) return Check(false, "place complete tree mip data");
	}
	if (!atlas.finish() || atlas.place(0, 0, levels) || atlas.finish())
		return Check(false, "finished tree atlas is immutable");
	TextureClass deferred(width, width, WW3D_FORMAT_A8R8G8B8, MIP_LEVELS_ALL,
		TextureBaseClass::POOL_MANAGED, false, true, false);
	if (deferred.Is_Initialized() || !atlas.publish(&deferred) ||
		!deferred.Is_Initialized() || atlas.publish(&deferred))
		return Check(false, "tree atlas publishes once into a new texture");
	Apply_Render_Texture_LOD_Policy(&deferred, 2, true, 0);
	if (deferred.Get_Effective_Native_Texture_LOD() != 2)
		return Check(false, "prepared tree atlas retains explicit LOD");
	for (unsigned i = 0, w = width; ; ++i, w >>= 1) {
		const unsigned char *pixels = nullptr;
		size_t pitch = 0, bytes = 0;
		if (!deferred.Get_Native_Subresource_Data(i, 0, &pixels, &pitch, &bytes) ||
			!pixels || pitch != w * 4 || bytes != expected.size() ||
			std::memcmp(pixels, expected.data(), bytes))
			return Check(false, "prepared tree atlas matches every boxed BGRA byte");
		if (w == 1)
			return Check(i + 1 == deferred.Get_Mip_Level_Count(), "full tree chain ends at 1x1");
		std::vector<unsigned char> next(w * w);
		if (!Generate_Texture_Mip_Level_Box(expected.data(), w * 4, w, w,
			next.data(), w * 2, WW3D_FORMAT_A8R8G8B8)) return Check(false, "reference tree mip");
		expected.swap(next);
	}
}

int TestNativeTextureLOD(NativeW3D2 *owner)
{
	using namespace rts::render;
	int result = 0;
	if (owner == 0 || !owner->IsOperational())
		return Check(false, "native texture LOD fixture has an operational owner");

	LegacyLogicalState saved;
	LegacyLogicalState applied;
	const bool haveSavedState = GetTrackedLegacyLogicalState(&saved);
	TextureClass fullMipTexture(32, 32, WW3D_FORMAT_A8R8G8B8,
		MIP_LEVELS_ALL);
	TextureClass shortMipTexture(32, 32, WW3D_FORMAT_A8R8G8B8,
		MIP_LEVELS_3);
	result |= Check(fullMipTexture.Is_Initialized() &&
		shortMipTexture.Is_Initialized() &&
		fullMipTexture.Get_Mip_Level_Count() >
		shortMipTexture.Get_Mip_Level_Count(),
		"native test textures publish distinct mip-chain lengths");
	result |= Check(fullMipTexture.Get_Effective_Native_Texture_LOD() == 0,
		"a texture with no LOD selection starts at full-fidelity mip zero");
	TextureClass noReductionDefault(32, 32, WW3D_FORMAT_A8R8G8B8,
		MIP_LEVELS_ALL);
	Apply_Render_Texture_LOD_Policy(&noReductionDefault, 0, false, 0);
	noReductionDefault.Apply(7);
	result |= Check(GetTrackedLegacyLogicalState(&applied) &&
		applied.pipeline.textureStages[7].sampler.maximumMipLevel == 0,
		"texture reduction zero keeps the native sampler on base mip zero");

	Set_Render_Texture_LOD(&fullMipTexture, 1);
	Set_Render_Texture_LOD(&shortMipTexture, 3);
	result |= Check(fullMipTexture.Get_Effective_Native_Texture_LOD() == 1 &&
		shortMipTexture.Get_Effective_Native_Texture_LOD() == 2,
		"requested LOD is independent per texture and clamps to its published chain");
	fullMipTexture.Apply(2);
	shortMipTexture.Apply(5);
	result |= Check(GetTrackedLegacyLogicalState(&applied) &&
		applied.pipeline.textureStages[2].sampler.maximumMipLevel == 1 &&
		applied.pipeline.textureStages[5].sampler.maximumMipLevel == 2,
		"distinct texture LODs reach their exact native texture stages");

	const LegacySamplerState originalSampler =
		applied.pipeline.textureStages[2].sampler;
	Set_Render_Texture_LOD(&fullMipTexture, 0);
	fullMipTexture.Apply(2);
	result |= Check(GetTrackedLegacyLogicalState(&applied) &&
		applied.pipeline.textureStages[2].sampler.maximumMipLevel == 0 &&
		applied.pipeline.textureStages[2].sampler.addressU ==
			originalSampler.addressU &&
		applied.pipeline.textureStages[2].sampler.addressV ==
			originalSampler.addressV &&
		applied.pipeline.textureStages[2].sampler.addressW ==
			originalSampler.addressW &&
		applied.pipeline.textureStages[2].sampler.minification ==
			originalSampler.minification &&
		applied.pipeline.textureStages[2].sampler.magnification ==
			originalSampler.magnification &&
		applied.pipeline.textureStages[2].sampler.mipmapping ==
			originalSampler.mipmapping &&
		applied.pipeline.textureStages[2].sampler.maximumAnisotropy ==
			originalSampler.maximumAnisotropy &&
		applied.pipeline.textureStages[2].sampler.mipLodBias ==
			originalSampler.mipLodBias,
		"LOD0 preserves full fidelity and leaves per-stage filter settings intact");
	Set_Render_Texture_LOD(&fullMipTexture, 1);
	fullMipTexture.Apply(2);
	result |= Check(GetTrackedLegacyLogicalState(&applied) &&
		applied.pipeline.textureStages[2].sampler.maximumMipLevel == 1,
		"explicit LOD1 is applied through the production texture Apply path");

	Set_Render_Texture_LOD(&fullMipTexture, 99);
	const unsigned int lastMip = fullMipTexture.Get_Mip_Level_Count() - 1;
	result |= Check(fullMipTexture.Get_Effective_Native_Texture_LOD() == lastMip,
		"oversized caller LOD is safely clamped to the available native mip chain");
	Set_Render_Texture_LOD(&fullMipTexture, -1);
	result |= Check(fullMipTexture.Get_Effective_Native_Texture_LOD() == 0,
		"negative caller LOD clamps to the full-fidelity base mip");

	TextureClass changingMipChain(4, 4, WW3D_FORMAT_A8R8G8B8,
		MIP_LEVELS_1, TextureBaseClass::POOL_MANAGED, false, true, false);
	Set_Render_Texture_LOD(&changingMipChain, 2);
	result |= Check(changingMipChain.Get_Effective_Native_Texture_LOD() == 2 &&
		PublishLODTestMipChain(&changingMipChain, 2) &&
		changingMipChain.Get_Effective_Native_Texture_LOD() == 1 &&
		PublishLODTestMipChain(&changingMipChain, 3) &&
		changingMipChain.Get_Effective_Native_Texture_LOD() == 2,
		"requested LOD survives a short initial chain and reclamps after publication");
	changingMipChain.Apply(6);
	result |= Check(GetTrackedLegacyLogicalState(&applied) &&
		applied.pipeline.textureStages[6].sampler.maximumMipLevel == 2,
		"the expanded replacement chain restores the retained request when applied");

	TextureClass globalDefaultBeforeRebuild(32, 32,
		WW3D_FORMAT_A8R8G8B8, MIP_LEVELS_ALL);
	Apply_Render_Texture_LOD_Policy(&globalDefaultBeforeRebuild, 0, false, 1);
	result |= Check(globalDefaultBeforeRebuild.Get_Effective_Native_Texture_LOD() == 1 &&
		Generate_Render_Texture_Mip_Levels(&globalDefaultBeforeRebuild) &&
		globalDefaultBeforeRebuild.Get_Effective_Native_Texture_LOD() == 1,
		"procedural mip regeneration retains the non-explicit default selection");
	globalDefaultBeforeRebuild.Apply(3);
	result |= Check(GetTrackedLegacyLogicalState(&applied) &&
		applied.pipeline.textureStages[3].sampler.maximumMipLevel == 1,
		"regenerated procedural content reapplies its current default LOD on draw");

	TextureClass globalDefaultAfterRebuild(32, 32,
		WW3D_FORMAT_A8R8G8B8, MIP_LEVELS_ALL);
	Apply_Render_Texture_LOD_Policy(&globalDefaultAfterRebuild, 0, false, 3);
	result |= Check(globalDefaultAfterRebuild.Get_Effective_Native_Texture_LOD() == 3,
		"a recreated atlas takes the latest global default when no explicit LOD exists");
	globalDefaultAfterRebuild.Apply(4);
	result |= Check(GetTrackedLegacyLogicalState(&applied) &&
		applied.pipeline.textureStages[4].sampler.maximumMipLevel == 3,
		"the recreated atlas sends its latest default through TextureClass::Apply");

	TextureClass explicitZero(32, 32, WW3D_FORMAT_A8R8G8B8, MIP_LEVELS_ALL);
	Apply_Render_Texture_LOD_Policy(&explicitZero, 0, true, 3);
	Set_Render_Texture_Default_LOD(&explicitZero, 4);
	result |= Check(explicitZero.Get_Effective_Native_Texture_LOD() == 0 &&
		Generate_Render_Texture_Mip_Levels(&explicitZero) &&
		explicitZero.Get_Effective_Native_Texture_LOD() == 0,
		"an explicit LOD0 survives a nonzero default and resource republish");
	explicitZero.Apply(6);
	result |= Check(GetTrackedLegacyLogicalState(&applied) &&
		applied.pipeline.textureStages[6].sampler.maximumMipLevel == 0,
		"full-fidelity procedural content applies explicit LOD0 after republish");

	if (haveSavedState) TrackLegacyPipelineState(saved.pipeline);
	else ResetTrackedLegacyState();
	return result;
}

int TestShaderCacheAndDisabledAnisotropy(CameraOutputSink *sink)
{
	using namespace rts::render;
	LegacyPipelineState saved;
	GetTrackedLegacyPipelineState(&saved);
	ShaderClass shader;
	shader.Set_Depth_Compare(ShaderClass::PASS_ALWAYS);
	shader.Set_Src_Blend_Func(ShaderClass::SRCBLEND_SRC_ALPHA);
	shader.Set_Dst_Blend_Func(ShaderClass::DSTBLEND_ONE_MINUS_SRC_ALPHA);
	shader.Apply();
	SeedTrackedLegacyPipelineState();
	shader.Apply();
	LegacyPipelineState restored;
	int result = Check(GetTrackedLegacyPipelineState(&restored) &&
		restored.blend.blendEnable &&
		restored.depthStencil.depthFunction == RENDER_COMPARE_ALWAYS,
		"same native UI shader restores its state after scene cache invalidation");
	TrackLegacyPipelineState(saved);
	ShaderClass::Invalidate();
	TextureFilterClass::_Set_Max_Anisotropy(
		static_cast<TextureFilterClass::AnisotropicFilterMode>(0));
	result |= Check(sink->anisotropyCount == LEGACY_TEXTURE_STAGE_COUNT &&
		sink->anisotropyValid,
		"disabled anisotropy publishes valid 1x sampler state for every stage");
	return result;
}

struct CameraInputs
{
	CameraInputs() : minX(0.125f), minY(0.25f), maxX(0.875f), maxY(0.75f),
		minimumDepth(0.25f), maximumDepth(0.75f), zNear(1.0f), zFar(3.0f),
		projectionType(CameraClass::PERSPECTIVE) {}
	float minX;
	float minY;
	float maxX;
	float maxY;
	float minimumDepth;
	float maximumDepth;
	float zNear;
	float zFar;
	CameraClass::ProjectionType projectionType;
};

void ConfigureCamera(CameraClass *camera, const CameraInputs &input)
{
	camera->Set_Projection_Type(input.projectionType);
	camera->Set_Viewport(Vector2(input.minX, input.minY), Vector2(input.maxX, input.maxY));
	camera->Set_Depth_Range(input.minimumDepth, input.maximumDepth);
	camera->Set_Clip_Planes(input.zNear, input.zFar);
}

int CheckRejectedCamera(CameraOutputSink *sink, CameraClass *priorCamera,
	const CameraInputs &input, const char *message)
{
	CameraClass camera;
	ConfigureCamera(&camera, input);
	TheDX8MeshRenderer.Set_Camera(priorCamera);
	sink->ResetObservations();
	std::feclearexcept(FE_ALL_EXCEPT);
	rts::render::SetGameRenderCamera(&camera);
	const int unsafeArithmetic = std::fetestexcept(FE_INVALID | FE_DIVBYZERO);
	return Check(sink->snapshots == 0 && sink->viewportCount == 0 &&
		sink->commandCount == 0 && sink->failures != 0 &&
		sink->lastFailure == rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
		TheDX8MeshRenderer.Peek_Camera() == priorCamera && unsafeArithmetic == 0,
		message);
}

int TestCameraOutputs(CameraOutputSink *sink)
{
	int result = 0;
	CameraClass priorCamera;
	CameraClass camera;
	CameraInputs input;
	ConfigureCamera(&camera, input);
	sink->ResetObservations();
	rts::render::SetGameRenderCamera(&camera);
	result |= Check(sink->snapshots == 1 && sink->failures == 0 &&
		sink->snapshot.viewport.x == 12.0f && sink->snapshot.viewport.y == 19.0f &&
		sink->snapshot.viewport.width == 75.0f && sink->snapshot.viewport.height == 39.0f &&
		sink->snapshot.viewport.minimumDepth == 0.25f &&
		sink->snapshot.viewport.maximumDepth == 0.75f &&
		sink->snapshot.zNear == 1.0f && sink->snapshot.zFar == 3.0f &&
		TheDX8MeshRenderer.Peek_Camera() == &camera,
		"real title camera adapter preserves fractional pixel truncation and camera association");

	input.minX = input.minY = 0.0f;
	input.maxX = input.maxY = 1.0f;
	input.minimumDepth = input.maximumDepth = 0.5f;
	ConfigureCamera(&camera, input);
	sink->ResetObservations();
	rts::render::SetGameRenderCamera(&camera);
	result |= Check(sink->snapshots == 1 && sink->failures == 0 &&
		sink->snapshot.viewport.x == 0.0f && sink->snapshot.viewport.y == 0.0f &&
		sink->snapshot.viewport.width == 101.0f && sink->snapshot.viewport.height == 79.0f &&
		sink->snapshot.viewport.minimumDepth == 0.5f &&
		sink->snapshot.viewport.maximumDepth == 0.5f,
		"real title camera adapter accepts normalized boundaries and equal depth endpoints");

	// Physical clipping planes feed divisions inside CameraClass. Unlike the
	// viewport depth interval above, they cannot have equal endpoints.
	input = CameraInputs();
	input.zNear = input.zFar = 3.0f;
	result |= CheckRejectedCamera(sink, &priorCamera, input,
		"camera adapter rejects equal perspective clip planes before arithmetic or output");

	const float invalidNormalizedValues[] = {
		std::numeric_limits<float>::quiet_NaN(),
		std::numeric_limits<float>::infinity(),
		-std::numeric_limits<float>::infinity(), -0.001f, 1.001f
	};
	for (unsigned int field = 0; field != 4; ++field)
	{
		for (unsigned int value = 0; value != 5; ++value)
		{
			input = CameraInputs();
			float *fields[] = { &input.minX, &input.minY, &input.maxX, &input.maxY };
			*fields[field] = invalidNormalizedValues[value];
			result |= CheckRejectedCamera(sink, &priorCamera, input,
				"invalid normalized camera coordinates reject before conversion and snapshot publication");
		}
	}
	const float invalidRectangles[][4] = {
		{ 0.875f, 0.25f, 0.125f, 0.75f },
		{ 0.125f, 0.75f, 0.875f, 0.25f },
		{ 0.5f, 0.25f, 0.5f, 0.75f },
		{ 0.125f, 0.5f, 0.875f, 0.5f },
		{ 0.5f, 0.25f, 0.5001f, 0.75f },
		{ 0.125f, 0.5f, 0.875f, 0.5001f }
	};
	for (unsigned int rectangle = 0; rectangle != 6; ++rectangle)
	{
		input = CameraInputs();
		input.minX = invalidRectangles[rectangle][0];
		input.minY = invalidRectangles[rectangle][1];
		input.maxX = invalidRectangles[rectangle][2];
		input.maxY = invalidRectangles[rectangle][3];
		result |= CheckRejectedCamera(sink, &priorCamera, input,
			"reversed or zero-pixel-area camera rectangles reject without replacing the prior camera");
	}

	for (unsigned int field = 0; field != 4; ++field)
	{
		for (unsigned int value = 0; value != 4; ++value)
		{
			input = CameraInputs();
			float *fields[] = { &input.minimumDepth, &input.maximumDepth,
				&input.zNear, &input.zFar };
			*fields[field] = invalidNormalizedValues[value];
			result |= CheckRejectedCamera(sink, &priorCamera, input,
				"invalid camera depth metadata rejects before arithmetic and snapshot publication");
		}
	}
	input = CameraInputs();
	input.minimumDepth = 1.001f;
	result |= CheckRejectedCamera(sink, &priorCamera, input,
		"camera minimum depth above one rejects before snapshot publication");
	input = CameraInputs();
	input.maximumDepth = 1.001f;
	result |= CheckRejectedCamera(sink, &priorCamera, input,
		"camera maximum depth above one rejects before snapshot publication");
	input = CameraInputs();
	input.minimumDepth = 0.75f;
	input.maximumDepth = 0.25f;
	result |= CheckRejectedCamera(sink, &priorCamera, input,
		"reversed camera depth range rejects before snapshot publication");
	input = CameraInputs();
	input.zNear = 4.0f;
	result |= CheckRejectedCamera(sink, &priorCamera, input,
		"reversed camera clip planes reject before snapshot publication");
	TheDX8MeshRenderer.Set_Camera(0);
	return result;
}

int TestCameraUsesSelectedTarget(CameraOutputSink *sink)
{
	using namespace rts::render;
	const RenderBackBufferInfo saved = sink->targetInfo;
	sink->targetInfo.width = 256;
	sink->targetInfo.height = 256;
	CameraClass camera;
	CameraInputs input;
	input.minX = input.minY = 0.0f;
	input.maxX = input.maxY = 1.0f;
	ConfigureCamera(&camera, input);
	sink->ResetObservations();
	SetGameRenderCamera(&camera);
	int result = Check(sink->snapshots == 1 && sink->failures == 0 &&
		sink->snapshot.viewport.x == 0.0f &&
		sink->snapshot.viewport.y == 0.0f &&
		sink->snapshot.viewport.width == 256.0f &&
		sink->snapshot.viewport.height == 256.0f,
		"title camera adapter uses the selected offscreen target extent");
	sink->targetInfo = saved;
	TheDX8MeshRenderer.Set_Camera(0);
	return result;
}

int CheckRejectedCameraApply(CameraOutputSink *sink, CameraClass *priorCamera,
	const CameraInputs &input, const char *message)
{
	CameraClass camera;
	ConfigureCamera(&camera, input);
	TheDX8MeshRenderer.Set_Camera(priorCamera);
	sink->ResetObservations();
	std::feclearexcept(FE_ALL_EXCEPT);
	camera.Apply();
	const int unsafeArithmetic = std::fetestexcept(FE_INVALID | FE_DIVBYZERO);
	int result = Check(sink->viewportCount == 0 && sink->commandCount == 0 &&
		sink->snapshots == 0 && sink->failures != 0 &&
		sink->lastFailure == rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
		TheDX8MeshRenderer.Peek_Camera() == priorCamera && unsafeArithmetic == 0,
		message);

	// Ordinary WW3D::Render calls this adapter after Apply. Check Apply above
	// first so this later, already-guarded boundary cannot mask earlier writes.
	sink->ResetObservations();
	std::feclearexcept(FE_ALL_EXCEPT);
	rts::render::SetGameRenderCamera(&camera);
	result |= Check(sink->viewportCount == 0 && sink->commandCount == 0 &&
		sink->snapshots == 0 && sink->failures != 0 &&
		sink->lastFailure == rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
		TheDX8MeshRenderer.Peek_Camera() == priorCamera &&
		std::fetestexcept(FE_INVALID | FE_DIVBYZERO) == 0,
		"guarded camera adapter still rejects after the actual Apply call");
	return result;
}

int TestCameraApplyOutputs(CameraOutputSink *sink)
{
	using namespace rts::render;
	int result = 0;
	CameraClass priorCamera;
	CameraClass camera;
	CameraInputs input;
	ConfigureCamera(&camera, input);
	TheDX8MeshRenderer.Set_Camera(&priorCamera);
	sink->ResetObservations();
	camera.Apply();
#if defined(RTS_GENERALS)
	const bool projectionCommand = sink->commandCount == 2 &&
		sink->commandTypes[0] == GAME_RENDER_COMMAND_SET_TRANSFORM &&
		sink->commandSlots[0] == GAME_TRANSFORM_PROJECTION;
#elif defined(RTS_ZEROHOUR)
	const bool projectionCommand = sink->commandCount == 2 &&
		sink->commandTypes[0] == GAME_RENDER_COMMAND_SET_PROJECTION_WITH_Z_BIAS;
#else
#error The actual camera Apply fixture requires a paired title interface.
#endif
	result |= Check(sink->viewportCount == 1 && sink->commandCount == 2 &&
		sink->snapshots == 0 && sink->failures == 0 && projectionCommand &&
		sink->commandTypes[1] == GAME_RENDER_COMMAND_SET_TRANSFORM &&
		sink->commandSlots[1] == GAME_TRANSFORM_VIEW &&
		sink->viewport.x == 12.0f && sink->viewport.y == 19.0f &&
		sink->viewport.width == 75.0f && sink->viewport.height == 39.0f &&
		sink->viewport.minimumDepth == 0.25f && sink->viewport.maximumDepth == 0.75f &&
		TheDX8MeshRenderer.Peek_Camera() == &priorCamera,
		"actual CameraClass::Apply preserves literal pixels, title commands and prior mesh camera");

	// This finite counterexample also appears in the full corpus below. Keep
	// it separately labelled: its failure does not depend on NaN conversion.
	input = CameraInputs();
	input.minX = -0.001f;
	result |= CheckRejectedCameraApply(sink, &priorCamera, input,
		"actual Apply rejects finite negative normalized X before it truncates to pixel zero");

	// Keep this Apply corpus separate from the previously verified adapter
	// test so failure accounting identifies which actual boundary emitted.
	const float invalidNormalizedValues[] = {
		std::numeric_limits<float>::quiet_NaN(),
		std::numeric_limits<float>::infinity(),
		-std::numeric_limits<float>::infinity(), -0.001f, 1.001f
	};
	for (unsigned int field = 0; field != 4; ++field)
	{
		for (unsigned int value = 0; value != 5; ++value)
		{
			input = CameraInputs();
			float *fields[] = { &input.minX, &input.minY, &input.maxX, &input.maxY };
			*fields[field] = invalidNormalizedValues[value];
			result |= CheckRejectedCameraApply(sink, &priorCamera, input,
				"actual Apply rejects invalid normalized coordinates before viewport or transform emission");
		}
	}
	const float invalidRectangles[][4] = {
		{ 0.875f, 0.25f, 0.125f, 0.75f },
		{ 0.125f, 0.75f, 0.875f, 0.25f },
		{ 0.5f, 0.25f, 0.5f, 0.75f },
		{ 0.125f, 0.5f, 0.875f, 0.5f },
		{ 0.5f, 0.25f, 0.5001f, 0.75f },
		{ 0.125f, 0.5f, 0.875f, 0.5001f }
	};
	for (unsigned int rectangle = 0; rectangle != 6; ++rectangle)
	{
		input = CameraInputs();
		input.minX = invalidRectangles[rectangle][0];
		input.minY = invalidRectangles[rectangle][1];
		input.maxX = invalidRectangles[rectangle][2];
		input.maxY = invalidRectangles[rectangle][3];
		result |= CheckRejectedCameraApply(sink, &priorCamera, input,
			"actual Apply rejects reversed or zero-pixel rectangles before viewport or transform emission");
	}
	for (unsigned int field = 0; field != 4; ++field)
	{
		for (unsigned int value = 0; value != 4; ++value)
		{
			input = CameraInputs();
			float *fields[] = { &input.minimumDepth, &input.maximumDepth,
				&input.zNear, &input.zFar };
			*fields[field] = invalidNormalizedValues[value];
			result |= CheckRejectedCameraApply(sink, &priorCamera, input,
				"actual Apply rejects invalid depth metadata before arithmetic or state emission");
		}
	}
	input = CameraInputs();
	input.minimumDepth = 1.001f;
	result |= CheckRejectedCameraApply(sink, &priorCamera, input,
		"actual Apply rejects minimum depth above one before state emission");
	input = CameraInputs();
	input.maximumDepth = 1.001f;
	result |= CheckRejectedCameraApply(sink, &priorCamera, input,
		"actual Apply rejects maximum depth above one before state emission");
	input = CameraInputs();
	input.minimumDepth = 0.75f;
	input.maximumDepth = 0.25f;
	result |= CheckRejectedCameraApply(sink, &priorCamera, input,
		"actual Apply rejects reversed depth range before state emission");
	input = CameraInputs();
	input.zNear = 4.0f;
	result |= CheckRejectedCameraApply(sink, &priorCamera, input,
		"actual Apply rejects reversed clip planes before arithmetic or state emission");
	TheDX8MeshRenderer.Set_Camera(0);
	return result;
}

bool HasFiniteMatrix(const rts::render::RenderMatrix4 &matrix)
{
	for (unsigned int index = 0; index < 16; ++index)
	{
		if (!std::isfinite(matrix.values[index]))
			return false;
	}
	return true;
}

int TestCameraClipConstruction(CameraOutputSink *sink)
{
	using namespace rts::render;
	int result = 0;
	CameraClass priorCamera;
	CameraInputs input;
	input.zNear = input.zFar = 3.0f;
	result |= CheckRejectedCameraApply(sink, &priorCamera, input,
		"actual Apply rejects equal perspective clip planes before arithmetic or output");
	input.projectionType = CameraClass::ORTHO;
	result |= CheckRejectedCamera(sink, &priorCamera, input,
		"camera adapter rejects equal orthographic clip planes before arithmetic or output");
	result |= CheckRejectedCameraApply(sink, &priorCamera, input,
		"actual Apply rejects equal orthographic clip planes before arithmetic or output");

	input = CameraInputs();
	input.zNear = 0.0f;
	result |= CheckRejectedCamera(sink, &priorCamera, input,
		"camera adapter rejects zero perspective near plane before arithmetic or output");
	result |= CheckRejectedCameraApply(sink, &priorCamera, input,
		"actual Apply rejects zero perspective near plane before arithmetic or output");

	// The real orthographic matrix implementation permits near=0 when far>near.
	// Require finite outputs from both real call paths so preserving that valid
	// allowance cannot repeat the former metadata-only equal-clip test mistake.
	input.projectionType = CameraClass::ORTHO;
	CameraClass camera;
	ConfigureCamera(&camera, input);
	TheDX8MeshRenderer.Set_Camera(&priorCamera);
	sink->ResetObservations();
	std::feclearexcept(FE_ALL_EXCEPT);
	SetGameRenderCamera(&camera);
	result |= Check(sink->snapshots == 1 && sink->viewportCount == 0 &&
		sink->commandCount == 0 && sink->failures == 0 &&
		sink->snapshot.zNear == 0.0f && sink->snapshot.zFar == 3.0f &&
		HasFiniteMatrix(sink->snapshot.view) && HasFiniteMatrix(sink->snapshot.projection) &&
		sink->snapshot.viewport.x == 12.0f && sink->snapshot.viewport.y == 19.0f &&
		sink->snapshot.viewport.width == 75.0f && sink->snapshot.viewport.height == 39.0f &&
		TheDX8MeshRenderer.Peek_Camera() == &camera &&
		std::fetestexcept(FE_INVALID | FE_DIVBYZERO) == 0,
		"camera adapter accepts zero orthographic near plane with finite projection and no unsafe arithmetic");

	ConfigureCamera(&camera, input);
	TheDX8MeshRenderer.Set_Camera(&priorCamera);
	sink->ResetObservations();
	std::feclearexcept(FE_ALL_EXCEPT);
	camera.Apply();
#if defined(RTS_GENERALS)
	const bool projectionCommand = sink->commandCount == 2 &&
		sink->commandTypes[0] == GAME_RENDER_COMMAND_SET_TRANSFORM &&
		sink->commandSlots[0] == GAME_TRANSFORM_PROJECTION;
#elif defined(RTS_ZEROHOUR)
	const bool projectionCommand = sink->commandCount == 2 &&
		sink->commandTypes[0] == GAME_RENDER_COMMAND_SET_PROJECTION_WITH_Z_BIAS;
#else
#error The actual camera clip fixture requires a paired title interface.
#endif
	result |= Check(sink->viewportCount == 1 && sink->commandCount == 2 &&
		sink->snapshots == 0 && sink->failures == 0 && projectionCommand &&
		sink->commandTypes[1] == GAME_RENDER_COMMAND_SET_TRANSFORM &&
		sink->commandSlots[1] == GAME_TRANSFORM_VIEW &&
		sink->commandMatrixPresent[0] && sink->commandMatrixPresent[1] &&
		HasFiniteMatrix(sink->commandMatrices[0]) && HasFiniteMatrix(sink->commandMatrices[1]) &&
		sink->viewport.x == 12.0f && sink->viewport.y == 19.0f &&
		sink->viewport.width == 75.0f && sink->viewport.height == 39.0f &&
		TheDX8MeshRenderer.Peek_Camera() == &priorCamera &&
		std::fetestexcept(FE_INVALID | FE_DIVBYZERO) == 0,
		"actual Apply accepts zero orthographic near plane with finite transforms and unchanged mesh camera");
	TheDX8MeshRenderer.Set_Camera(0);
	return result;
}
}

class NativeTargetRecoveryHook : public rts::render::GameRenderCleanupHook
{
public:
	NativeTargetRecoveryHook() : color(0), depth(0), failReacquire(false),
		releaseCount(0), reacquireCount(0), drawGateWasClosed(false),
		factoryFailed(false), createdDuringReacquire(false) {}
	~NativeTargetRecoveryHook()
	{
		REF_PTR_RELEASE(color);
		REF_PTR_RELEASE(depth);
	}

	void ReleaseResources() override
	{
		++releaseCount;
		REF_PTR_RELEASE(color);
		REF_PTR_RELEASE(depth);
	}

	void ReAcquireResources() override
	{
		++reacquireCount;
		rts::render::IGameRenderClientNativeOwner *owner =
			rts::render::GetGameRenderClientNativeOwner();
		drawGateWasClosed = owner != 0 && !owner->IsOperational();
		factoryFailed = false;
		createdDuringReacquire = false;

		TextureClass *newColor = 0;
		ZTextureClass *newDepth = 0;
		const int dimension = failReacquire ? 0 : 256;
		const rts::render::RenderResult result =
			rts::render::CreateGameRenderTargetPair(dimension, dimension,
			WW3D_FORMAT_A8R8G8B8, WW3D_ZFORMAT_D24S8, &newColor, &newDepth);
		if (result != rts::render::RENDER_RESULT_OK || newColor == 0 ||
			newDepth == 0)
		{
			factoryFailed = true;
			REF_PTR_RELEASE(newColor);
			REF_PTR_RELEASE(newDepth);
			return;
		}
		REF_PTR_RELEASE(color);
		REF_PTR_RELEASE(depth);
		color = newColor;
		depth = newDepth;
		createdDuringReacquire = true;
	}

	TextureClass *Color() const { return color; }
	ZTextureClass *Depth() const { return depth; }

	TextureClass *color;
	ZTextureClass *depth;
	bool failReacquire;
	unsigned int releaseCount;
	unsigned int reacquireCount;
	bool drawGateWasClosed;
	bool factoryFailed;
	bool createdDuringReacquire;
};

void PrepareNativeOffscreenDrawState()
{
	using namespace rts::render;
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		SetGameTexture(stage, 0);

	LegacyPipelineState pipeline;
	pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
	pipeline.depthStencil.depthEnable = false;
	pipeline.depthStencil.depthWrite = false;
	pipeline.lightingEnable = false;
	pipeline.blend.blendEnable = false;
	pipeline.textureStages[0].colorOperation =
		RENDER_TEXTURE_OP_SELECT_ARGUMENT_1;
	pipeline.textureStages[0].colorArgument1 = RENDER_TEXTURE_ARG_DIFFUSE;
	pipeline.textureStages[0].alphaOperation =
		RENDER_TEXTURE_OP_SELECT_ARGUMENT_1;
	pipeline.textureStages[0].alphaArgument1 = RENDER_TEXTURE_ARG_DIFFUSE;
	TrackLegacyPipelineState(pipeline);

	RenderMatrix4 identity;
	TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, identity.values);
	TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, identity.values);
	TrackLegacyTransform(LEGACY_TRANSFORM_PROJECTION, identity.values);
}

int CheckPublishedGpuTexture(NativeW3D2 *owner, TextureClass *texture,
	unsigned int *authorityEpoch, const char *message)
{
	using namespace rts::render;
	NativeW3DTextureHandle handle;
	NativeW3DGpuContentLease lease;
	NativeW3DTextureDescription description;
	const bool acquired = texture != 0 &&
		texture->Acquire_Native_Texture(&handle, &lease);
	const RenderResult described = acquired ? owner->Resources().DescribeTexture(
		handle.resource, &description) : RENDER_RESULT_INVALID_ARGUMENT;
	if (authorityEpoch != 0)
		*authorityEpoch = described == RENDER_RESULT_OK ?
			description.authorityEpoch : 0;
	return Check(acquired && lease.isValid() &&
		described == RENDER_RESULT_OK &&
		description.authority == NATIVE_W3D_CONTENT_GPU_RENDER_TARGET &&
		description.authorityEpoch != 0,
		message);
}

int RenderNativeOffscreenPass(NativeW3D2 *owner, TextureClass *color,
	ZTextureClass *depth, const rts::render::GameRenderColor &clearColor,
	unsigned int *authorityEpoch, TextureClass *copyDestination = 0)
{
	using namespace rts::render;
	int result = 0;
	GameTextureRenderPass reflectionPass(color, depth, false);
	result |= Check(reflectionPass.IsReady(),
		"water texture pass selects its target and opens a hidden native frame");
	RenderBackBufferInfo targetInfo;
	result |= Check(owner->ActiveRenderTargetKind() == GAME_RENDER_TARGET_TEXTURE &&
		owner->GetGameRenderTargetInfo(&targetInfo) == RENDER_RESULT_OK &&
		targetInfo.width == 256 && targetInfo.height == 256,
		"water hidden pass uses the exact paired 256x256 output");

	result |= Check(ClearGameRenderTargets(false, true, clearColor, 0.0f) ==
		RENDER_RESULT_OK, "water clears depth immediately after selecting its hidden pass");
	result |= Check(ClearGameRenderTargets(true, false, clearColor, 1.0f) ==
		RENDER_RESULT_OK, "offscreen fixture fills the sky background");
	CameraClass camera;
	CameraInputs cameraInput;
	cameraInput.projectionType = CameraClass::ORTHO;
	cameraInput.minX = cameraInput.minY = 0.0f;
	cameraInput.maxX = cameraInput.maxY = 1.0f;
	cameraInput.zNear = 0.0f;
	cameraInput.zFar = 3.0f;
	ConfigureCamera(&camera, cameraInput);
	SetGameRenderCamera(&camera);
	PrepareNativeOffscreenDrawState();
	VertexFormatXYZNDUV1 vertices[3] = {};
	vertices[0].x = -0.7f;
	vertices[0].y = -0.7f;
	vertices[0].z = 0.5f;
	vertices[0].nz = 1.0f;
	vertices[0].diffuse = 0xffff0000U;
	vertices[1].x = 0.7f;
	vertices[1].y = -0.7f;
	vertices[1].z = 0.5f;
	vertices[1].nz = 1.0f;
	vertices[1].diffuse = 0xffff0000U;
	vertices[2].x = 0.0f;
	vertices[2].y = 0.7f;
	vertices[2].z = 0.5f;
	vertices[2].nz = 1.0f;
	vertices[2].diffuse = 0xffff0000U;
	const RenderResult drawResult = DrawGamePrimitiveUP(
		GAME_PRIMITIVE_TRIANGLE_LIST, 1, vertices, sizeof(vertices[0]),
		GAME_VERTEX_XYZNDUV1);
	result |= Check(drawResult == RENDER_RESULT_OK,
		"native facade renders distinct offscreen color data");
	if (copyDestination != 0)
		result |= Check(CopyGameActiveTargetToTexture(copyDestination) ==
			RENDER_RESULT_OK, "projected shadow copies into an ordinary sampled destination");
	reflectionPass.RestoreTarget();
	SetGameRenderCamera(&camera);
	const RenderResult endResult = reflectionPass.Finish();
	result |= Check(endResult == RENDER_RESULT_OK,
		"native facade ends the non-presented offscreen frame");
	if (copyDestination != 0)
		result |= Check(AcquireGameCopiedTextureContent(copyDestination),
			"projected shadow publishes its copied content after hidden End_Render");

	// The pass restores its output before sealing the non-presented frame.
	SetGameRenderTarget(0, 0, true);
	RenderBackBufferInfo backBufferInfo;
	result |= Check(owner->ActiveRenderTargetKind() == GAME_RENDER_TARGET_BACK_BUFFER &&
		owner->GetGameRenderTargetInfo(&backBufferInfo) == RENDER_RESULT_OK &&
		backBufferInfo.width == 101 && backBufferInfo.height == 79,
		"native facade restores the bootstrap-sized back buffer outside the frame");
	result |= CheckPublishedGpuTexture(owner, color, authorityEpoch,
		"offscreen output publishes GPU authority and a current sampling lease");
	return result;
}

int RenderNativeMainPass(NativeW3D2 *owner)
{
	using namespace rts::render;
	int result = 0;
	RenderBackBufferInfo targetInfo;
	result |= Check(owner->GetGameRenderTargetInfo(&targetInfo) ==
		RENDER_RESULT_OK && targetInfo.width == 101 && targetInfo.height == 79,
		"main target query returns the bootstrap back buffer extent after restore");
	const GameRenderColor clearColor = { 0.02f, 0.03f, 0.04f, 1.0f };
	result |= Check(BeginGameRender(true, true, clearColor, 1.0f) ==
		RENDER_RESULT_OK, "native facade begins the restored main frame");
	CameraClass camera;
	CameraInputs cameraInput;
	cameraInput.minX = cameraInput.minY = 0.0f;
	cameraInput.maxX = cameraInput.maxY = 1.0f;
	cameraInput.zNear = 1.0f;
	cameraInput.zFar = 3.0f;
	ConfigureCamera(&camera, cameraInput);
	SetGameRenderCamera(&camera);
	const RenderResult endResult = EndGameRender(false);
	result |= Check(endResult == RENDER_RESULT_OK,
		"main camera frame ends without a recorded camera failure");
	result |= Check(owner->ActiveRenderTargetKind() == GAME_RENDER_TARGET_BACK_BUFFER,
		"main camera frame keeps the restored back buffer active");
	return result;
}

int TestNativeOffscreenFacade(HWND window,
	rts::render::IGameRenderClientNativeOwner *actualOwner,
	NativeTargetRecoveryHook *hook)
{
	using namespace rts::render;
	NativeW3D2 *owner = static_cast<NativeW3D2 *>(actualOwner);
	int result = 0;
	int bootstrapWidth = 0;
	int bootstrapHeight = 0;
	int bootstrapBitDepth = 0;
	bool bootstrapWindowed = false;
	result |= Check(GetGameRendererTargetResolution(&bootstrapWidth,
		&bootstrapHeight, &bootstrapBitDepth, &bootstrapWindowed) ==
		RENDER_RESULT_OK && bootstrapWidth == 101 && bootstrapHeight == 79,
		"offscreen fixture records the 101x79 bootstrap dimensions");

	TextureClass *color = 0;
	ZTextureClass *depth = 0;
	const RenderResult createResult = CreateGameRenderTargetPair(256, 256,
		WW3D_FORMAT_A8R8G8B8, WW3D_ZFORMAT_D24S8, &color, &depth);
	result |= Check(createResult == RENDER_RESULT_OK && color != 0 &&
		depth != 0 && color->Is_Initialized() && depth->Is_Initialized(),
		"offscreen fixture creates an initialized color/depth target pair");
	if (createResult != RENDER_RESULT_OK || color == 0 || depth == 0)
	{
		REF_PTR_RELEASE(color);
		REF_PTR_RELEASE(depth);
		return result;
	}

	const GameRenderColor firstClear = { 0.05f, 0.10f, 0.15f, 1.0f };
	// Match W3DShadowTexture::init: this is a sampled texture, not an RTV.
	TextureClass *shadow = new TextureClass(256, 256,
		WW3D_FORMAT_A8R8G8B8, MIP_LEVELS_1);
	NativeW3DTextureHandle shadowHandle;
	NativeW3DTextureDescription shadowDescription;
	result |= Check(shadow->Acquire_Native_Texture(&shadowHandle) &&
		owner->Resources().DescribeTexture(shadowHandle.resource,
			&shadowDescription) == RENDER_RESULT_OK &&
		(shadowDescription.descriptor.binding & RENDER_TEXTURE_RENDER_TARGET) == 0 &&
		shadowDescription.descriptor.usage == RENDER_USAGE_DEFAULT,
		"shadow fixture starts as an ordinary sampled texture without an RTV");
	unsigned int firstEpoch = 0;
	result |= RenderNativeOffscreenPass(owner, color, depth, firstClear,
		&firstEpoch, shadow);
	const GameRenderColor secondClear = { 0.60f, 0.20f, 0.05f, 1.0f };
	unsigned int secondEpoch = 0;
	result |= RenderNativeOffscreenPass(owner, color, depth, secondClear,
		&secondEpoch);
	result |= Check(secondEpoch > firstEpoch,
		"repeated offscreen passes advance the published GPU authority epoch");
	{
		GameTextureRenderPass earlyExit(color, depth, false);
		result |= Check(earlyExit.IsReady(),
			"water early-exit fixture opens its hidden frame");
		// Like renderMirror's clear failure return, leave without explicit Finish.
	}
	result |= Check(owner->ActiveRenderTargetKind() == GAME_RENDER_TARGET_BACK_BUFFER,
		"water early-exit cleanup restores the default target");
	result |= RenderNativeMainPass(owner);

	// Keep GPU-authored resources alive across resize and actual device recovery.
	TextureClass *oldColor = color;
	oldColor->Add_Ref();
	REF_PTR_RELEASE(color);
	REF_PTR_RELEASE(depth);

	SetGameCleanupHook(hook);
	const RenderResult recoveryResult = SetGameRendererResolution(101, 79, 32,
		1, true);
	result |= Check(recoveryResult == RENDER_RESULT_OK &&
		hook->releaseCount == 1 && hook->reacquireCount == 1 &&
		hook->drawGateWasClosed && hook->createdDuringReacquire &&
		hook->Color() != 0 && hook->Depth() != 0 &&
		owner->IsOperational() &&
		owner->ActiveRenderTargetKind() == GAME_RENDER_TARGET_BACK_BUFFER,
		"resize recovery closes the draw gate while recreating a real target pair");
	NativeW3DTextureHandle staleHandle;
	result |= Check(oldColor->Acquire_Native_Texture(&staleHandle) &&
		shadow->Acquire_Native_Texture(&shadowHandle),
		"ordinary resize preserves still-valid GPU content of retained textures");
	result |= Check(hook->Color() != 0 && hook->Color()->Is_Initialized() &&
		hook->Depth() != 0 && hook->Depth()->Is_Initialized(),
		"the fresh cleanup-hook target pair remains usable after recovery");

	const GameRenderColor recoveredClear = { 0.10f, 0.55f, 0.25f, 1.0f };
	unsigned int recoveredEpoch = 0;
	result |= RenderNativeOffscreenPass(owner, hook->Color(), hook->Depth(),
		recoveredClear, &recoveredEpoch);
	result |= Check(recoveredEpoch != 0,
		"the recreated target publishes fresh GPU authority after recovery");

	const RenderResult deviceRecoveryResult = owner->RecoverDevice();
	result |= Check(deviceRecoveryResult == RENDER_RESULT_OK,
		"actual device recovery succeeds outside a publication lifecycle scope");
	result |= Check(owner->IsOperational(),
		"actual device recovery reopens owner admission");
	result |= Check(hook->releaseCount == 2 && hook->reacquireCount == 2 &&
		hook->createdDuringReacquire,
		"actual device recovery invokes both hooks and rebuilds the title target pair");
	result |= Check(!oldColor->Acquire_Native_Texture(&staleHandle) &&
		!shadow->Acquire_Native_Texture(&shadowHandle),
		"actual device recovery invalidates GPU content without CPU-zero fallback");
	result |= RenderNativeOffscreenPass(owner, hook->Color(), hook->Depth(),
		recoveredClear, &recoveredEpoch, shadow);
	result |= Check(shadow->Acquire_Native_Texture(&shadowHandle),
		"a retained ordinary shadow destination is sampleable after GPU regeneration");

	// A void cleanup callback can ignore a failed factory call. The owner must
	// retain that recorded failure and leave all frame/draw admission closed.
	hook->failReacquire = true;
	const RenderResult failedRecovery = SetGameRendererResolution(101, 79, 32,
		1, true);
	result |= Check(failedRecovery != RENDER_RESULT_OK && hook->factoryFailed &&
		hook->releaseCount == 3 && hook->reacquireCount == 3 &&
		hook->drawGateWasClosed &&
		hook->Color() == 0 && hook->Depth() == 0 && !owner->IsOperational(),
		"a failed reacquire factory keeps outputs null and frame admission closed");

	oldColor->Release_Ref();
	shadow->Release_Ref();
	(void)window;
	return result;
}

int TestSortedFacadeAndStrip(HWND window)
{
	using namespace rts::render;
	int result = 0;
	NativeW3D2 owner;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = descriptor.height = 64;
	descriptor.enableVsync = false;
	if (owner.Initialize(window, descriptor) != RENDER_RESULT_OK)
		return Check(false, "sorting facade fixture initializes");
	VertexFormatXYZNDUV2 vertices[6] = {};
	for (unsigned int i = 0; i < 6; ++i)
	{
		vertices[i].x = i < 3 ? 10.0f : (i == 4 ? 0.5f : -0.5f);
		vertices[i].y = i == 5 ? 0.5f : -0.5f;
		vertices[i].z = 0.5f;
		vertices[i].nz = 1.0f;
		vertices[i].diffuse = 0xff00ff00U;
	}
	const unsigned short indices[3] = { 0, 1, 2 };
	// Keep this first: sorted flushes below retain two transient native buffers.
	BufferDescriptor vbDescriptor;
	vbDescriptor.byteCount = 3 * sizeof(VertexFormatXYZNDUV2);
	vbDescriptor.stride = sizeof(VertexFormatXYZNDUV2);
	vbDescriptor.binding = RENDER_BUFFER_VERTEX;
	BufferDescriptor ibDescriptor;
	ibDescriptor.byteCount = sizeof(indices);
	ibDescriptor.stride = sizeof(unsigned short);
	ibDescriptor.binding = RENDER_BUFFER_INDEX;
	GpuHandle vbHandle, ibHandle;
	result |= Check(owner.Resources().CreateBuffer(vbDescriptor, vertices + 3, vbDescriptor.byteCount, &vbHandle) == RENDER_RESULT_OK &&
		owner.Resources().CreateBuffer(ibDescriptor, indices, sizeof(indices), &ibHandle) == RENDER_RESULT_OK,
		"strip fixture creates exactly three indices");
	result |= Check(vbHandle.index() == 0 && vbHandle.generation() != 0 &&
		owner.Resources().IsValid(vbHandle),
		"strip fixture exercises a live native allocation in slot zero");
	unsigned char referencePixels[64 * 64 * 4] = {};
	bool haveReferencePixels = false;
	auto begin = [&]() {
		result |= Check(owner.Renderer().BeginFrame() == RENDER_RESULT_OK,
			"sorting facade begins a frame");
		owner.Renderer().SetViewport(RenderViewport(0, 0, 64, 64, 0, 1));
		owner.Renderer().ClearExternal(RENDER_CLEAR_COLOR, RenderFloat4(0, 0, 0, 1), 1, 0);
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
			SetGameTexture(stage, 0);
		RenderMatrix4 identity;
		TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, identity.values);
		TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, identity.values);
		TrackLegacyTransform(LEGACY_TRANSFORM_PROJECTION, identity.values);
		LegacyPipelineState pipeline;
		pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
		pipeline.depthStencil.depthEnable = false;
		pipeline.depthStencil.depthWrite = false;
		pipeline.lightingEnable = false;
		pipeline.blend.blendEnable = false;
		pipeline.textureStages[0].colorOperation = RENDER_TEXTURE_OP_SELECT_ARGUMENT_1;
		pipeline.textureStages[0].colorArgument1 = RENDER_TEXTURE_ARG_DIFFUSE;
		TrackLegacyPipelineState(pipeline);
	};
	auto finish = [&](bool compareSortedPixels) {
		const RenderResult end = owner.Renderer().EndFrame(false);
		result |= Check(end == RENDER_RESULT_OK, "sorting facade frame retains valid commands");
		if (end == RENDER_RESULT_OK)
			result |= Check(owner.Renderer().FinalizeEndedFrame(false) == RENDER_RESULT_OK,
				"sorting facade seals its frame");
		result |= Check(owner.Renderer().DrainThreaded() == RENDER_RESULT_OK,
			"sorting facade executes its frame");
		unsigned char pixels[64 * 64 * 4] = {};
		RenderFormat format;
		const RenderResult capture = owner.Renderer().CaptureBackBuffer(pixels,
			sizeof(pixels), 64 * 4, &format);
		unsigned int green = 0;
		for (unsigned int i = 0; i < sizeof(pixels); i += 4)
			if (pixels[i + 1] > 128 && pixels[i] < 40 && pixels[i + 2] < 40) ++green;
		result |= Check(capture == RENDER_RESULT_OK && green > 16,
			"sorting facade selects the visible base-offset vertices, not the offscreen prefix");
		if (capture == RENDER_RESULT_OK && compareSortedPixels)
		{
			if (!haveReferencePixels)
			{
				std::memcpy(referencePixels, pixels, sizeof(pixels));
				haveReferencePixels = true;
			}
			else
				result |= Check(std::memcmp(referencePixels, pixels,
					sizeof(pixels)) == 0,
					"sorted snapshot rebinds preserve exact rendered pixels");
		}
	};
	SortingVertexBufferClass *staticVB = new SortingVertexBufferClass(6);
	SortingIndexBufferClass *staticIB = new SortingIndexBufferClass(6);
	{
		VertexBufferClass::AppendLockClass lock(staticVB, 0, 6);
		if (lock.Get_Vertex_Array() != 0) std::memcpy(lock.Get_Vertex_Array(), vertices, sizeof(vertices));
		result |= Check(lock.Commit(), "static sorting vertex prefix is initialized");
		IndexBufferClass::AppendLockClass indexLock(staticIB, 0, 3);
		if (indexLock.Get_Index_Array() != 0) std::memcpy(indexLock.Get_Index_Array(), indices, sizeof(indices));
		result |= Check(indexLock.Commit(), "static sorting index prefix is initialized");
	}
	begin();
	SetGameVertexBuffer(staticVB);
	SetGameIndexBuffer(staticIB, 3);
	DrawGameSortedTriangles(0, 1, 0, 3);
	result |= Check(FlushGameSortedTriangles() == RENDER_RESULT_OK,
		"static sorting facade accepts initialized prefixes and a nonzero vertex base");
	finish(true);
	staticVB->Release_Ref();
	staticIB->Release_Ref();

	// Shorelines retain a whole map's vertices and stream absolute R16 indices.
	// A wrong IB offset or a rebased index selects the offscreen prefix.
	{
		DX8VertexBufferClass *retained = new DX8VertexBufferClass(
			GAME_VERTEX_XYZNDUV2, 6, DX8VertexBufferClass::USAGE_DEFAULT);
		void *bytes = nullptr;
		bool uploaded = retained && retained->Is_Valid() &&
			retained->Lock_Buffer_For_Full_Overwrite(0, sizeof(vertices), 0, &bytes) && bytes;
		if (uploaded)
		{
			std::memcpy(bytes, vertices, sizeof(vertices));
			uploaded = retained->Unlock_Buffer();
		}
		result |= Check(uploaded, "retained shoreline vertex upload succeeds");
		begin();
		const unsigned short visible[3] = { 3, 4, 5 };
		for (unsigned int slice = 0; slice < 2; ++slice)
		{
			DynamicIBAccessClass ib(GAME_BUFFER_TYPE_DYNAMIC_IMMEDIATE, 3);
			DynamicIBAccessClass::WriteLockClass lock(&ib);
			if (lock.Get_Index_Array())
				std::memcpy(lock.Get_Index_Array(), slice ? visible : indices, sizeof(indices));
			const bool committed = lock.Commit();
			result |= Check(committed, "shoreline index slice commits");
			if (slice == 0) continue;

			result |= Check(ib.Get_Index_Buffer_Offset() != 0,
				"visible shoreline indices occupy a nonzero stream offset");
			const bool bound = uploaded && committed && SetGameIndexBuffer(ib, 0) &&
				SetGameVertexBufferChecked(retained);
			result |= Check(bound, "immediate indices bind with a retained shoreline vertex buffer");
			if (bound)
				DrawGameTriangles(0, 1, 0, retained->Get_Vertex_Count());
		}
		finish(true);
		if (retained) retained->Release_Ref();
	}

	for (unsigned int allocation = 0; allocation < 2; ++allocation)
	{
		DynamicVBAccessClass vb(BUFFER_TYPE_DYNAMIC_SORTING, GAME_VERTEX_XYZNDUV2, 6);
		DynamicIBAccessClass ib(BUFFER_TYPE_DYNAMIC_SORTING, 3);
		{
			DynamicVBAccessClass::WriteLockClass lock(&vb);
			if (lock.Get_Formatted_Vertex_Array() != 0) std::memcpy(lock.Get_Formatted_Vertex_Array(), vertices, sizeof(vertices));
			result |= Check(lock.Commit(), "dynamic sorting vertices are initialized");
			DynamicIBAccessClass::WriteLockClass indexLock(&ib);
			if (indexLock.Get_Index_Array() != 0) std::memcpy(indexLock.Get_Index_Array(), indices, sizeof(indices));
			result |= Check(indexLock.Commit(), "dynamic sorting indices are initialized");
		}
		if (allocation != 0)
			result |= Check(vb.Get_Vertex_Buffer_Offset() != 0 && ib.Get_Index_Buffer_Offset() != 0,
				"second sorting allocation has nonzero physical pool offsets");
		begin();
		result |= Check(SetGameVertexBuffer(vb) && SetGameIndexBuffer(ib, allocation == 0 ? 3 : 0),
			"dynamic sorting facade binds allocation-relative snapshots");
		if (allocation != 0) SetGameIndexBufferOffset(3);
		DrawGameSortedTriangles(0, 1, 0, 3);
		result |= Check(FlushGameSortedTriangles() == RENDER_RESULT_OK,
			"dynamic sorting draws use relative indices and the current vertex base");
		finish(true);
	}
	const unsigned short repeatedIndices[6] = { 0, 1, 2, 0, 1, 2 };
	for (unsigned int iteration = 0; iteration < 4; ++iteration)
	{
		const unsigned short vertexCount = (iteration & 1U) ? 3 : 6;
		const unsigned short indexCount = (iteration & 1U) ? 3 : 6;
		DynamicVBAccessClass vb(BUFFER_TYPE_DYNAMIC_SORTING,
			GAME_VERTEX_XYZNDUV2, vertexCount);
		DynamicIBAccessClass ib(BUFFER_TYPE_DYNAMIC_SORTING, indexCount);
		{
			DynamicVBAccessClass::WriteLockClass lock(&vb);
			if (lock.Get_Formatted_Vertex_Array() != 0)
				std::memcpy(lock.Get_Formatted_Vertex_Array(),
					vertexCount == 6 ? vertices : vertices + 3,
					vertexCount * sizeof(vertices[0]));
			result |= Check(lock.Commit(), "variable-size sorted vertices are initialized");
			DynamicIBAccessClass::WriteLockClass indexLock(&ib);
			if (indexLock.Get_Index_Array() != 0)
				std::memcpy(indexLock.Get_Index_Array(), repeatedIndices,
					indexCount * sizeof(indices[0]));
			result |= Check(indexLock.Commit(), "variable-size sorted indices are initialized");
		}
		begin();
		result |= Check(SetGameVertexBuffer(vb) &&
			SetGameIndexBuffer(ib, vertexCount == 6 ? 3 : 0),
			"variable-size sorted snapshots bind on repeated frames");
		if (iteration == 3)
		{
			// The owner must retain its own bytes before the caller reuses them.
			std::memset(const_cast<void *>(vb.Get_Sorted_Vertex_Data()), 0,
				vertexCount * sizeof(vertices[0]));
			std::memset(const_cast<unsigned short *>(ib.Get_Sorted_Index_Data()),
				0, indexCount * sizeof(indices[0]));
		}
		DrawGameSortedTriangles(0, 1, 0, 3);
		result |= Check(FlushGameSortedTriangles() == RENDER_RESULT_OK,
			"variable-size sorted snapshots keep draw order and indices");
		finish(true);
	}
	begin();
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_SET_VERTEX_BUFFER;
	command.resource0.index = vbHandle.index(); command.resource0.generation = vbHandle.generation();
	command.value0 = GAME_VERTEX_XYZNDUV2; command.value1 = sizeof(VertexFormatXYZNDUV2);
	const RenderResult stripBind = owner.ExecuteGameRenderCommand(command);
	if (stripBind != RENDER_RESULT_OK)
	{
		NativeW3DBufferDescription description;
		const RenderResult described = owner.Resources().DescribeBuffer(vbHandle, &description);
		std::fprintf(stderr, "strip binding result=%u handle=%u:%u valid=%u described=%u stride=%u bytes=%llu fvf=%x\n",
			stripBind, vbHandle.index(), vbHandle.generation(), owner.Resources().IsValid(vbHandle),
			described, description.descriptor.stride,
			static_cast<unsigned long long>(description.descriptor.byteCount), command.value0);
	}
	result |= Check(stripBind == RENDER_RESULT_OK, "strip binds its vertex buffer");
	command = GameRenderCommand();
	command.type = GAME_RENDER_COMMAND_SET_INDEX_BUFFER;
	command.resource0.index = ibHandle.index(); command.resource0.generation = ibHandle.generation();
	command.value0 = RENDER_FORMAT_R16_UINT;
	result |= Check(owner.ExecuteGameRenderCommand(command) == RENDER_RESULT_OK, "strip binds its index buffer");
	DrawGameStrip(0, 1, 0, 3);
	finish(false);
	begin();
	{
		DynamicVBAccessClass vb(BUFFER_TYPE_DYNAMIC_SORTING,
			GAME_VERTEX_XYZNDUV2, 6);
		DynamicIBAccessClass ib(BUFFER_TYPE_DYNAMIC_SORTING, 3);
		{
			DynamicVBAccessClass::WriteLockClass lock(&vb);
			if (lock.Get_Formatted_Vertex_Array() != 0)
				std::memcpy(lock.Get_Formatted_Vertex_Array(), vertices,
					sizeof(vertices));
			result |= Check(lock.Commit(), "retained sorted vertex snapshot is initialized");
			DynamicIBAccessClass::WriteLockClass indexLock(&ib);
			if (indexLock.Get_Index_Array() != 0)
				std::memcpy(indexLock.Get_Index_Array(), indices,
					sizeof(indices));
			result |= Check(indexLock.Commit(), "retained sorted index snapshot is initialized");
		}
		result |= Check(SetGameVertexBuffer(vb) && SetGameIndexBuffer(ib, 3),
			"valid sorted snapshot binds before invalid replacements");
		GameRenderCommand rejected = {};
		rejected.type = GAME_RENDER_COMMAND_SET_VERTEX_BUFFER;
		rejected.value0 = GAME_VERTEX_XYZNDUV2;
		rejected.value1 = sizeof(VertexFormatXYZNDUV2);
		rejected.value3 = 6;
		rejected.input = vb.Get_Sorted_Vertex_Data();
		rejected.inputBytes = 6 * sizeof(VertexFormatXYZNDUV2) - 1;
		result |= Check(owner.ExecuteGameRenderCommand(rejected) ==
			RENDER_RESULT_INVALID_ARGUMENT,
			"invalid sorted vertex size rejects replacement");
		rejected = GameRenderCommand();
		rejected.type = GAME_RENDER_COMMAND_SET_INDEX_BUFFER;
		rejected.value0 = RENDER_FORMAT_R16_UINT;
		rejected.value2 = 3;
		rejected.input = ib.Get_Sorted_Index_Data();
		rejected.inputBytes = sizeof(indices) - 1;
		result |= Check(owner.ExecuteGameRenderCommand(rejected) ==
			RENDER_RESULT_INVALID_ARGUMENT,
			"invalid sorted index size rejects replacement");
		DrawGameSortedTriangles(0, 1, 0, 3);
		result |= Check(FlushGameSortedTriangles() == RENDER_RESULT_OK,
			"invalid sorted replacements preserve the prior draw binding");
	}
	command = GameRenderCommand();
	command.type = GAME_RENDER_COMMAND_DRAW_STRIP; command.value3 = 3;
	result |= Check(owner.ExecuteGameRenderCommand(command) == RENDER_RESULT_INVALID_ARGUMENT,
		"strip rejects zero primitives");
	command.value1 = UINT_MAX;
	result |= Check(owner.ExecuteGameRenderCommand(command) == RENDER_RESULT_INVALID_ARGUMENT,
		"strip rejects primitive-count overflow");
	command.value1 = 2;
	result |= Check(owner.ExecuteGameRenderCommand(command) == RENDER_RESULT_INVALID_ARGUMENT,
		"strip checks the additional two indices against the bound range");
	command = GameRenderCommand();
	command.type = GAME_RENDER_COMMAND_SET_VERTEX_BUFFER;
	command.resource0.index = 1;
	result |= Check(owner.ExecuteGameRenderCommand(command) == RENDER_RESULT_INVALID_ARGUMENT,
		"a non-null game handle cannot omit its generation");
	command.resource0.index = UINT_MAX; command.resource0.generation = 1;
	result |= Check(owner.ExecuteGameRenderCommand(command) == RENDER_RESULT_INVALID_ARGUMENT,
		"the native invalid-index sentinel cannot become a live game handle");
	result |= Check(owner.Renderer().EndFrame(false) == RENDER_RESULT_INVALID_ARGUMENT,
		"invalid strip commands remain frame failures");
	owner.Renderer().DrainThreaded();
	DynamicVBAccessClass::_Deinit();
	DynamicIBAccessClass::_Deinit();
	owner.Resources().Destroy(vbHandle); owner.Resources().Destroy(ibHandle);
	result |= Check(owner.Shutdown() == RENDER_RESULT_OK, "sorting facade fixture shuts down");
	return result;
}

int main()
{
#ifdef _WIN64
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (TestMeshBoundsStream() != 0) return 1;
	if (TestMeshBoundsReuse() != 0) return 1;
	if (TestLiveMeshBounds() != 0) return 1;
#if defined(RTS_ZEROHOUR)
	if (TestFusedMeshBounds() != 0) return 1;
	if (TestMeshCameraChanges() != 0) return 1;
#endif
#endif
	if (TestMeshFrustumRejection() != 0) return 1;
#endif
	HWND window = CreateHiddenWindow();
	if (window == 0)
		return Check(false, "camera adapter fixture creates a hidden window");
	const rts::render::RenderResult initialized = rts::render::InitializeGameRenderer(
		window, 101, 79, false, false);
	if (initialized != rts::render::RENDER_RESULT_OK)
	{
		DestroyWindow(window);
		return initialized == rts::render::RENDER_RESULT_UNSUPPORTED ? 77 :
			Check(false, "camera adapter fixture initializes the real native bootstrap");
	}

	int result = 0;
	CameraOutputSink sink;
	NativeTargetRecoveryHook recoveryHook;
	rts::render::IGameRenderClientNativeOwner *actualOwner = 0;
	{
		rts::render::NativeGameRenderOwnerLifecycleScope lifecycle;
		if (lifecycle.IsAcquired())
		{
			actualOwner = lifecycle.Get();
			lifecycle.Publish(&sink);
		}
	}
	if (actualOwner != 0)
	{
		result |= TestNative2DTileAlignment();
		result |= TestCameraOutputs(&sink);
		result |= TestCameraUsesSelectedTarget(&sink);
		result |= TestCameraApplyOutputs(&sink);
		result |= TestCameraClipConstruction(&sink);
		result |= TestMaterialMapperSubmission(&sink);
		result |= TestNativeTextureApplyBoundary(&sink);
		result |= TestTreeAtlasDrawFailure(sink);
		result |= TestTextureFilterSubmission(&sink);
		result |= TestTransformConvention(&sink);
		result |= TestShaderCacheAndDisabledAnisotropy(&sink);
		{
			rts::render::NativeGameRenderOwnerLifecycleScope lifecycle;
			result |= Check(lifecycle.IsAcquired(), "camera fixture reacquires its owner publication gate");
			if (lifecycle.IsAcquired())
				lifecycle.Publish(actualOwner);
		}
		result |= TestNativeTextureLOD(static_cast<NativeW3D2 *>(actualOwner));
		for (unsigned width = 512; width <= 2048; width *= 2)
			result |= TestTreeAtlasPixels(width);
		result |= TestNativeOffscreenFacade(window, actualOwner, &recoveryHook);
	}
	else
		result |= Check(false, "camera fixture observes the real native owner publication");
	result |= Check(rts::render::ShutdownGameRenderer() == rts::render::RENDER_RESULT_OK,
		"camera fixture restores and shuts down the real native owner");
	result |= TestSortedFacadeAndStrip(window);
	DestroyWindow(window);
	return result;
}
