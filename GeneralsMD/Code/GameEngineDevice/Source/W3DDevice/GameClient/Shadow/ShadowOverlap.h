/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/ShadowOverlapCapture.h"
#include "Renderer/ShadowSilhouetteCache.h"
#include "ShadowCasterRun.h"
#include <atomic>
#include <cstdlib>
#include <new>

namespace rts {

// One producer page, with disjoint fixed input/output ranges for each
// submitted group. No worker reads the predictor, directory, current
// cursors or a game allocation. Blocks are copied once per immutable
// adjacency incarnation and never overwritten while a job holds a lease.
class ShadowOverlapPage final : public ShadowOverlapCapture
{
	using Block = render::ShadowFaceBlock;
	static constexpr unsigned Blocks = 16384;
	struct Entry { unsigned table = 0, offset, faces; };
	Entry directory[1024]{};
	Block blocks[Blocks];
	unsigned used = 0, age = 0;
	bool pressure = false;
	std::atomic<unsigned> references{1};

	template<std::size_t N>
	static bool Finite(const float (&values)[N])
	{
		for (float value : values) {
			unsigned bits;
			std::memcpy(&bits, &value, sizeof(bits));
			if ((bits & 0x7f800000u) == 0x7f800000u) return false;
		}
		return true;
	}

public:
	static void *operator new(size_t n, const std::nothrow_t &) noexcept { return std::malloc(n); }
	static void operator delete(void *p) noexcept { std::free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }

	void Retain() { references.fetch_add(1, std::memory_order_relaxed); }
	void Release() { if (references.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this; }
	bool Available() const { return references.load(std::memory_order_acquire) == 1; }

	// Recycle only between displays under the sole producer reference.
	// Retire every offset together. Throttle repeated collisions on large
	// maps so a full table cannot force recopying all geometry each frame.
	bool Begin()
	{
		if (!Available()) return false;
		if (age < 240) ++age;
		const bool discard = pressure && age == 240;
		if (discard) {
			for (auto &entry : directory) entry.table = 0;
			age = used = 0;
			pressure = false;
		}
		ShadowOverlapCapture::Begin(discard);
		return true;
	}

	struct Point { float X, Y, Z; };
	struct Box { Point Center, Extent; };
	struct Result
	{
		Box box;
		float scale;
		Point light;
		render::ShadowStripMask facing;
		unsigned table, faces, controls, projectionFlags, lightFlags, faceFlags;
		bool valid;

		template<class Bounds>
		bool SameProjection(const Bounds &live, float extrusion, unsigned before) const
		{
			static_assert(sizeof(live) == sizeof(box));
			return !std::memcmp(&box, &live, sizeof(box)) && !std::memcmp(&extrusion, &scale, sizeof(scale)) &&
				_mm_getcsr() == (before | projectionFlags);
		}

		template<class Vector>
		bool SameLight(const Vector &local, unsigned before) const
		{
			static_assert(sizeof(local) == sizeof(light));
			return !std::memcmp(&local, &light, sizeof(light)) && _mm_getcsr() == (before | lightFlags);
		}

		bool SameMask(const render::ShadowStripMask &live, unsigned before) const
		{
			unsigned char expected[render::ShadowSilhouetteCache::MaxFaces], actual[sizeof(expected)];
			return _mm_getcsr() == (before | faceFlags) && facing.Expand(expected, faces) &&
				live.Expand(actual, faces) && !std::memcmp(expected, actual, faces);
		}

		template<class Bounds>
		void Project(Bounds &out, float &extrusion) const
		{
			out.Center.Set(box.Center.X, box.Center.Y, box.Center.Z);
			out.Extent.Set(box.Extent.X, box.Extent.Y, box.Extent.Z);
			extrusion = scale;
			if (projectionFlags) _mm_setcsr(_mm_getcsr() | projectionFlags);
		}

		template<class Vector>
		bool Transform(Vector &out) const
		{
			if ((_mm_getcsr() & ~_MM_EXCEPT_MASK) != controls) return false;
			out.Set(light.X, light.Y, light.Z);
			if (lightFlags) _mm_setcsr(_mm_getcsr() | lightFlags);
			return true;
		}

		template<class Vector>
		bool Classify(unsigned id, unsigned count, const Vector &local, render::ShadowStripMask &mask) const
		{
			static_assert(sizeof(local) == sizeof(light));
			if (id != table || count != faces || (_mm_getcsr() & ~_MM_EXCEPT_MASK) != controls ||
				std::memcmp(&light, &local, sizeof(light))) return false;
			mask.Remember(facing);
			if (faceFlags) _mm_setcsr(_mm_getcsr() | faceFlags);
			return true;
		}
	};
	Result output[Capacity];
	bool finished[Groups]{};

	template<class Matrix, class Vector>
	void Remember(const Matrix &world, const Vector &sun, float floor, unsigned id,
		const Block *source, unsigned faces)
	{
		const unsigned mode = _mm_getcsr() & ~_MM_EXCEPT_MASK;
		if (!id || !source || !faces || faces > render::ShadowSilhouetteCache::MaxFaces ||
			(mode & (_MM_MASK_MASK | _MM_ROUND_MASK)) != _MM_MASK_MASK) return;
		auto &entry = directory[id % 1024];
		if (entry.table && (entry.table != id || entry.faces != faces)) { pressure = true; return; }
		if (!entry.table) {
			const unsigned count = (faces + 3u) / 4u;
			if (count > Blocks - used) { pressure = true; return; }
			std::memcpy(blocks + used, source, count * sizeof(Block));
			entry = {id, used, faces};
			used += count;
		}
		Learn(world, sun, floor, id, entry.offset, faces, mode);
	}

	// The live owner still decides all visibility and whether this leaf
	// needs reconstruction. Sticky flags are published separately at the
	// original operations. Discard speculative flags on every miss.
	template<class Inverse, class Cancelled>
	void Run(unsigned index, unsigned first, unsigned end, const Inverse &inverse, const Cancelled &cancelled)
	{
		struct Restore { unsigned csr; ~Restore() { _mm_setcsr(csr); } } restore{_mm_getcsr()};
		for (unsigned i = first; i < end; ++i) {
			if (((i - first) & 15u) == 0 && cancelled()) return;
			const auto &in = inputs[i];
			auto &out = output[i];
			out.valid = false;
			out.controls = in.controls;
			_mm_setcsr(in.controls);
			if (!Finite(in.world) || !Finite(in.box) || !Finite(in.light) || !std::isfinite(in.floor)) continue;
			const Point sun{in.light[0], in.light[1], in.light[2]};
			out.box = {{in.box[0], in.box[1], in.box[2]}, {in.box[3], in.box[4], in.box[5]}};
			if (!ProjectShadowBounds(out.box, sun, in.floor, out.scale)) continue;
			out.projectionFlags = _mm_getcsr() & _MM_EXCEPT_MASK;
			_mm_setcsr(in.controls);
			if (!inverse(in.world, sun, out.light)) continue;
			out.lightFlags = _mm_getcsr() & _MM_EXCEPT_MASK;
			_mm_setcsr(in.controls);
			out.facing.Classify(in.table, blocks + in.offset, in.faces, out.light);
			out.faceFlags = _mm_getcsr() & _MM_EXCEPT_MASK;
			out.table = in.table;
			out.faces = in.faces;
			out.valid = out.facing.Valid() &&
				!((out.projectionFlags | out.lightFlags | out.faceFlags) &
					(_MM_EXCEPT_INVALID | _MM_EXCEPT_DIV_ZERO | _MM_EXCEPT_OVERFLOW));
		}
		finished[index] = true;
	}
};

} // namespace rts
