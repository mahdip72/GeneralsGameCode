/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "NativeSkinPacking.h"
#include "NativeSkinLinks.h"
#include "Lib/NativePerformance.h"
#include "Lib/NativePoseEqual.h"
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstdint>
#include <intrin.h>
#if defined(RTS_HAS_POSE_WIDE)
#include <malloc.h>
#endif
#include <process.h>
#include <type_traits>

class DX8SkinFVFCategoryContainer;
class HTreeClass;
struct PivotClass;

namespace rts::render {

// The leaf has its own compilation unit and receives only borrowed pointers
// for one synchronous write. Never retain an upload, tree or asset pointer.
bool PackSkinStreamAVX2(const Matrix3D *const *bones, const SkinInputs &src,
	int count, VertexFormatXYZNDUV2 *vertices, const SkinAxisPairs *pairs);
#if defined(RTS_HAS_POSE_WIDE)
// Only the Zero Hour builds with the title's pivot layout can pass the
// checked, borrowed hierarchy array straight through to the grouped writer.
bool PackSkinPivotsAVX2(const PivotClass *pivots, const SkinInputs &src,
	int count, VertexFormatXYZNDUV2 *vertices, const SkinAxisPairs *pairs, bool bounded);
// Only the source layout changes. Omitted source diffuse is zero in the
// original 44-byte upload, while an absent GPU color semantic is white.
// A failed result leaves the range private for the same serial replay.
bool PackSkinCompactAVX2(const PivotClass *pivots, const SkinInputs &src,
	int count, VertexFormatXYZNDUV2 *vertices, const SkinAxisPlanes &pairs, bool bounded,
	unsigned *wideVertices);
// Requires bounded source pairs and an exact plan for the validated links.
// False leaves the private destination and floating-point status untouched.
bool PackSkinBandsAVX2(const PivotClass *pivots, const SkinInputs &src,
	VertexFormatXYZNDUV2 *vertices, const SkinAxisPairs *pairs, const SkinRunPlan &plan);
bool PackSkinWarmAVX2(const PivotClass *pivots, const SkinInputs &src,
	VertexFormatXYZNDUV2 *vertices, const SkinAxisPlanes &planes, const SkinRunPlan &plan,
	unsigned *wideVertices);
bool PackSkinColumnsAVX2(const PivotClass *pivots, const Vector2 *uv,
	VertexFormatXYZNDUV2 *vertices, const SkinColumns *columns, const SkinRunPlan &plan);
#endif
// The palette leaf requires TryPack's validated 24..1023 vertices, links
// below 64, and a matching axis-pair range for this synchronous call.
bool PackSkinPaletteAVX2(const Matrix3D *const *bones, const SkinInputs &src,
	int count, VertexFormatXYZNDUV2 *vertices, const SkinAxisPairs *pairs);
// As for the grouped leaf, with exact, validated runs covering this mesh.
bool PackSkinRunsAVX2(const Matrix3D *const *bones, const SkinInputs &src,
	VertexFormatXYZNDUV2 *vertices, const SkinAxisPairs *pairs, const SkinRunPlan &plan);
bool EqualSkinSourcesAVX2(const void *positions, const void *livePositions,
	const void *normals, const void *liveNormals, size_t bytes);

struct SkinStreamCPU
{
	void Query(int leaf, int *words) const { __cpuidex(words, leaf, 0); }
	unsigned long long XState() const { return _xgetbv(0); }
};

template<class CPU>
bool SkinStreamSupported(const CPU &cpu)
{
	int words[4];
	cpu.Query(0, words);
	if (words[0] < 7) return false;
	cpu.Query(1, words);
	constexpr unsigned support = (1u << 26) | (1u << 27) | (1u << 28); // XSAVE, OSXSAVE, AVX
	if ((words[2] & support) != support) return false;
	if ((cpu.XState() & 6u) != 6u) return false; // OS preserves both XMM and YMM
	cpu.Query(7, words);
	return (words[1] & (1u << 5)) != 0;
}

// One thread's bounded source-layout cache. Writable model arrays can change
// behind identical pointers or during a later mesh callback. No asset address
// survives the call, and the hash only selects which exact byte match to try.
template<bool Planar>
class SkinSourceCache
{
	static constexpr unsigned Capacity = 8192;
#if defined(RTS_HAS_POSE_WIDE)
public:
	struct ColumnStorage { SkinColumns Values[Capacity]; };
private:
	// Fixed for the lifetime of this cache. The same monotonic entry.Start,
	// ring expiry and exact byte comparison govern both source layouts.
	ColumnStorage *const Columns = nullptr;
#endif
	struct Entry { unsigned long long Start; unsigned Count; bool Bounded; };
	Entry Tags[256] = {};
	const bool VectorEquality;
	unsigned long long Head = 0;
	unsigned char Positions[Capacity * sizeof(Vector3)], Normals[Capacity * sizeof(Vector3)];
	struct Interleaved { SkinAxisPairs Pairs[Capacity]; };
	struct Planes { float X[Capacity][2], Y[Capacity][2], Z[Capacity][2]; };
	std::conditional_t<Planar, Planes, Interleaved> Layout;
	using Borrow = std::conditional_t<Planar, SkinAxisPlanes, const SkinAxisPairs *>;

	Borrow View(unsigned start, [[maybe_unused]] bool bounded) const
	{
		if constexpr (Planar) {
			SkinAxisPlanes planes{Layout.X + start, Layout.Y + start, Layout.Z + start};
#if defined(RTS_HAS_POSE_WIDE)
			if (Columns && bounded) planes.Columns = Columns->Values + start;
#endif
			return planes;
		} else return Layout.Pairs + start;
	}

	bool SameSources(const SkinInputs &src, size_t offset, size_t bytes) const
	{
		if (VectorEquality)
			return EqualSkinSourcesAVX2(Positions + offset, src.Positions, Normals + offset, src.Normals, bytes);
		return !memcmp(Positions + offset, src.Positions, bytes) && !memcmp(Normals + offset, src.Normals, bytes);
	}

public:
	// Reuse the stream's CPU and OS admission, once per cache.
	explicit SkinSourceCache(bool avx2) : VectorEquality(avx2 && rts::performance::PoseEqualEnabled()) {}
#if defined(RTS_HAS_POSE_WIDE)
	SkinSourceCache(bool avx2, ColumnStorage &columns) : Columns(&columns),
		VectorEquality(avx2 && rts::performance::PoseEqualEnabled()) {}
#endif

	// The stream can outlive the game allocator during thread teardown.
	static void *operator new(size_t bytes, const std::nothrow_t &) noexcept { return std::malloc(bytes); }
	static void operator delete(void *p) noexcept { std::free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }

	template<class Probe = void>
	Borrow Acquire(const SkinInputs &src, unsigned count, bool &hit,
		unsigned long long *source = nullptr, bool *bounded = nullptr, Probe *probe = nullptr)
	{
		hit = false;
		if (bounded) *bounded = false;
		if (!count || count >= 1024 || !src.Positions || !src.Normals ||
			Head > ~0ull - 2 * Capacity) return {};
		const auto address = reinterpret_cast<std::uintptr_t>(src.Positions);
		auto &entry = Tags[((address >> 4) ^ (address >> 12) ^ (address >> 20)) & 255];
		const size_t bytes = count * sizeof(Vector3);
		const unsigned start = static_cast<unsigned>(entry.Start % Capacity);
		const size_t offset = start * sizeof(Vector3);
		if (entry.Count == count && Head - entry.Start <= Capacity && SameSources(src, offset, bytes)) {
			hit = true;
			if (source) *source = entry.Start;
			if (bounded) *bounded = entry.Bounded;
			return View(start, entry.Bounded);
		}

		// Close the measured run before even advancing the ring cursor.
		// An uninterrupted run consists exclusively of non-mutating hits.
		if constexpr (!std::is_void_v<Probe>) probe->BeforeInsert();
		// A published range never straddles the end of the ring. Padding
		// counts against every older range's remaining lifetime.
		const unsigned left = Capacity - static_cast<unsigned>(Head % Capacity);
		if (left < count) Head += left;
		const unsigned first = static_cast<unsigned>(Head % Capacity);
		memcpy(Positions + first * sizeof(Vector3), src.Positions, bytes);
		memcpy(Normals + first * sizeof(Vector3), src.Normals, bytes);
		// Certify only the exact bytes copied into this layout. Keep the
		// classification integer-only, including for signaling NaNs.
		const auto inRange = [](const float &v) {
			return (std::bit_cast<unsigned>(v) & 0x7fffffffu) < SkinAxisPairs::MagnitudeLimit;
		};
		bool safe = true;
		for (unsigned i = 0; i < count; ++i) {
			const auto &p = src.Positions[i];
			const auto &n = src.Normals[i];
			if constexpr (Planar) {
				Layout.X[first + i][0] = p.X;
				Layout.X[first + i][1] = n.X;
				Layout.Y[first + i][0] = p.Y;
				Layout.Y[first + i][1] = n.Y;
				Layout.Z[first + i][0] = p.Z;
				Layout.Z[first + i][1] = n.Z;
			} else Layout.Pairs[first + i] = {{p.X, n.X}, {p.Y, n.Y}, {p.Z, n.Z}};
			safe = safe && inRange(p.X) && inRange(p.Y) && inRange(p.Z) &&
				inRange(n.X) && inRange(n.Y) && inRange(n.Z);
		}
#if defined(RTS_HAS_POSE_WIDE)
		if constexpr (Planar) {
			// Populate only before publication, never mutate on a warm span.
			if (Columns && safe) {
				for (unsigned i = first; i < first + count; ++i) {
					const auto expand = [](float *out, const float *pair) {
						out[0] = out[1] = out[2] = pair[0];
						out[3] = out[4] = out[5] = pair[1];
						out[6] = out[7] = 0.0f;
					};
					expand(Columns->Values[i].X, Layout.X[i]);
					expand(Columns->Values[i].Y, Layout.Y[i]);
					expand(Columns->Values[i].Z, Layout.Z[i]);
				}
			}
		}
#endif
		entry = {Head, count, safe};
		if (bounded) *bounded = safe;
		if (source) *source = entry.Start;
		Head += count;
		return View(first, safe);
	}
};
using SkinGroupCache = SkinSourceCache<false>;
using SkinPlaneCache = SkinSourceCache<true>;
static_assert(sizeof(SkinPlaneCache) == sizeof(SkinGroupCache));
static_assert(sizeof(SkinGroupCache) <= 392 * 1024);

// Diagnostic only. Reconstruct one ordinary streamed skin from copied data.
// Static records live for one sampled page. A collision pays another capture,
// and no mesh, mutable model pointer or tree escapes the current visit.
struct SkinSnapshotProbe
{
	struct Source {
		int count = 0;
		unsigned long long used;
		Vector3 positions[1024], normals[1024];
		Vector2 uv[1024];
		unsigned short links[1024];
		SkinAxisPairs pairs[1024];
	} slots[8];
	Matrix3D matrices[64];
	VertexFormatXYZNDUV2 output[1024];
	unsigned slot = 0, bones;
	bool hit, inserted, evicted;

	void Reset() { slot = 0; for (auto &entry : slots) entry.count = 0; }

	// Zero or magnitudes in [2^-30, 2^30]. Every exact product is a
	// multiple of 2^-106. Rounding and adding up to four terms preserve
	// this lattice and cannot overflow, so only inexact could be raised.
	static bool Bounded(const float &v)
	{
		const unsigned bits = std::bit_cast<unsigned>(v) & 0x7fffffff;
		return !bits || (bits >= 0x30800000u && bits <= 0x4e800000u);
	}

	enum Result { Mode, Model, Pose, Ready, Rounding };
	template<class Tree>
	Result Prepare(const Tree &tree, const SkinInputs &src, int count, unsigned csr, bool gpu = false)
	{
		hit = inserted = evicted = false;
		if (gpu && (csr & _MM_ROUND_MASK) != _MM_ROUND_NEAREST) return Rounding;
		if ((csr & _MM_MASK_MASK) != _MM_MASK_MASK || !(csr & _MM_EXCEPT_INEXACT)) return Mode;
		const int pivots = tree.Num_Pivots();
		if (count < 24 || count >= 1024 || pivots <= 0 || pivots > 64 || !src.Positions ||
			!src.Normals || !src.Links || !src.UV0 || src.UV1 || src.Diffuse) return Model;
		const auto address = reinterpret_cast<std::uintptr_t>(src.Positions);
		const unsigned home = ((address >> 4) ^ (address >> 12) ^ (address >> 20)) & 7;
		const auto xyz = count * sizeof(Vector3), uv = count * sizeof(Vector2), links = count * sizeof(*src.Links);
		const auto matches = [&](const Source &s) {
			return s.count == count && EqualSkinSourcesAVX2(s.positions, src.Positions, s.normals, src.Normals, xyz) &&
				!memcmp(s.links, src.Links, links) && !memcmp(s.uv, src.UV0, uv);
		};
		// The original replay diagnostic uses its direct-mapped cache. For
		// eligibility, try the last source first and search all eight entries
		// by content. Insertions count distinct valid sources until eviction.
		if (!gpu) slot = home;
		hit = matches(slots[slot]);
		if (gpu && !hit) {
			unsigned destination = home;
			for (unsigned i = 0; i < 8; ++i) {
				if (!slots[i].count) destination = i;
				else if (i != slot && matches(slots[i])) {
					hit = true;
					destination = i;
					break;
				}
			}
			slot = destination;
		}
		auto &s = slots[slot];
		if (!hit) {
			evicted = s.count != 0;
			s.count = 0;
			memcpy(s.positions, src.Positions, xyz);
			memcpy(s.normals, src.Normals, xyz);
			memcpy(s.uv, src.UV0, uv);
			memcpy(s.links, src.Links, links);
			s.used = 0;
			for (int i = 0; i < count; ++i) {
				const auto &p = s.positions[i], &n = s.normals[i];
				if (s.links[i] >= pivots || !Bounded(p.X) || !Bounded(p.Y) || !Bounded(p.Z) ||
					!Bounded(n.X) || !Bounded(n.Y) || !Bounded(n.Z)) return Model;
				s.used |= 1ull << s.links[i];
				s.pairs[i] = {{p.X, n.X}, {p.Y, n.Y}, {p.Z, n.Z}};
			}
			s.count = count;
			inserted = true;
		}
		if (pivots < 64 && (s.used >> pivots)) return Model;
		bones = 0;
		for (auto mask = s.used; mask; mask &= mask - 1) {
			const unsigned index = std::countr_zero(mask);
			auto &m = matrices[index];
			memcpy(&m, &tree.Get_Transform(index), sizeof(m));
			for (int j = 0; j < 3; ++j)
				if (!Bounded(m[j].X) || !Bounded(m[j].Y) || !Bounded(m[j].Z) || !Bounded(m[j].W)) return Pose;
			++bones;
		}
		return Ready;
	}

	// Call only for Ready. Replay writes exclusively to private storage.
	bool Replay()
	{
		const auto &s = slots[slot];
		const Matrix3D *rows[64];
		for (auto mask = s.used; mask; mask &= mask - 1) {
			const unsigned index = std::countr_zero(mask);
			rows[index] = &matrices[index];
		}
		const SkinInputs copy{s.positions, s.normals, s.links, s.uv, nullptr, nullptr};
		return PackSkinStreamAVX2(rows, copy, s.count, output, s.pairs);
	}
};

// Geometry-only estimate at the lock. A later category callback, changed
// material or backend pipeline can still disqualify a draw.
struct SkinEligibilitySample
{
	bool sorted, deferred, split, procedural, extraPass, specialState;
	unsigned streamedMeshes, attempts, rounded, insertions, insertedVertices, evictions;
	unsigned readyMeshes, hitMeshes, plainVertices, restored, reuseCapture;
	long long hitCapture, missCapture, hitWriter, emptyPair;

	void Record(const SkinSnapshotProbe &probe, SkinSnapshotProbe::Result status,
		unsigned count, long long capture, long long writer, bool plain)
	{
		++attempts;
		if (status == SkinSnapshotProbe::Rounding) rounded += count;
		if (probe.inserted) {
			++insertions;
			insertedVertices += count;
		}
		if (probe.evicted) ++evictions;
		if (status != SkinSnapshotProbe::Ready) return;
		++readyMeshes;
		if (plain) plainVertices += count;
		if (probe.hit) {
			++hitMeshes;
			hitCapture += capture;
			hitWriter += writer;
		} else missCapture += capture;
	}

	bool WholePage(unsigned vertices, bool direct, bool valid, unsigned failures) const
	{
		return valid && direct && vertices && !failures && plainVertices == vertices &&
			!sorted && !deferred && !split && !procedural && !extraPass && !specialState;
	}
};

// A layout can recur across many models and pose changes. Use the length
// only to select a candidate, then compare every live index. The caller
// must still validate the live range against the current tree on every use.
class SkinRunCache
{
	struct Entry {
		int Count = 0;
		unsigned short Links[1024];
		SkinRunPlan Plan;
	} Entries[16];
public:
	static void *operator new(size_t bytes, const std::nothrow_t &) noexcept { return std::malloc(bytes); }
	static void operator delete(void *p) noexcept { std::free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }

	template<class Probe = void>
	const SkinRunPlan *Acquire(const unsigned short *links, int count, bool &hit, Probe *probe = nullptr)
	{
		hit = false;
		if (!links || count < 24 || count >= 1024) return nullptr;
		auto &entry = Entries[(count ^ (count >> 4)) & 15];
		auto &plan = entry.Plan;
		const size_t bytes = count * sizeof(*links);
		if (entry.Count == count && !memcmp(entry.Links, links, bytes)) {
			hit = true;
		} else {
			if constexpr (!std::is_void_v<Probe>) {
				if (probe) probe->BeforeInsert();
			}
			memcpy(entry.Links, links, bytes);
			plan.Count = 0;
			for (int i = 0; i < count; ) {
				// Keep the ordinary writer below four vertices per run
				// on average, or when the remaining runs will not fit.
				if (plan.Count == SkinRunPlan::Limit || plan.Count == count / 4) {
					plan.Count = 0;
					break;
				}
				const auto bone = entry.Links[i++];
				while (i < count && entry.Links[i] == bone) ++i;
				plan.Ranges[plan.Count++] = {bone, static_cast<unsigned short>(i)};
			}
			entry.Count = count;
		}
		return plan.Count ? &plan : nullptr;
	}
};
static_assert(sizeof(SkinRunCache) <= 37 * 1024);

#if defined(RTS_HAS_POSE_WIDE)
struct SkinColumnCache
{
	// Each 96-byte source begins on a vector boundary so none of its
	// three 32-byte operands straddles a cache line.
	static void *operator new(size_t bytes, const std::nothrow_t &) noexcept { return _aligned_malloc(bytes, 32); }
	static void operator delete(void *p) noexcept { _aligned_free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { _aligned_free(p); }

	SkinPlaneCache::ColumnStorage Storage;
	SkinRunCache Runs;
};
static_assert(sizeof(SkinColumnCache) <= 805 * 1024);
#endif

// Telemetry only. Sample consecutive windows to preserve local ordering.
// Compare against eight previous exact source layouts, never asset pointers.
// The live UV and color streams are outside this transform opportunity.
struct SkinBindingSamples
{
	static void *operator new(size_t bytes, const std::nothrow_t &) noexcept { return std::malloc(bytes); }
	static void operator delete(void *p) noexcept { std::free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }

	struct Entry {
		unsigned long long Source;
		unsigned Mode;
		int Count = 0;
		unsigned short Links[1024];
		unsigned char Matrices[64][48];

		void Capture(unsigned long long source, unsigned mode, const unsigned short *links,
			int count, const auto &bones)
		{
			Source = source;
			Mode = mode;
			Count = count;
			memcpy(Links, links, count * sizeof(*links));
			for (int i = 0; i < count; ++i)
				if (!i || links[i] != links[i - 1])
					memcpy(Matrices[links[i]], bones[links[i]], 48);
		}
	} Recent[8];
	unsigned long long Vertices = 0, Bindings = 0, Bases = 0, Transforms = 0;

	void Observe(unsigned long long ordinal, unsigned long long source, unsigned mode,
		const unsigned short *links, int count, const auto &bones)
	{
		static_assert(sizeof(Matrix3D) == 48);
		const unsigned slot = static_cast<unsigned>(ordinal % 2048);
		if (slot >= 32) return;
		const auto bytes = count * sizeof(*links);
		// The first eight observations prime the window. Only inspect
		// referenced transforms, and compare their bits without FP arithmetic.
		if (slot >= 8) {
			Vertices += count;
			bool binding = false, basis = false, exact = false;
			for (const auto &old : Recent) {
				if (old.Count != count || old.Source != source || old.Mode != mode ||
					memcmp(old.Links, links, bytes)) continue;
				binding = true;
				bool same = true, moved = false;
				for (int i = 0; i < count; ++i) {
					if (i && links[i] == links[i - 1]) continue;
					const auto *a = old.Matrices[links[i]];
					const auto *b = reinterpret_cast<const unsigned char *>(bones[links[i]]);
					if (!memcmp(a, b, 48)) continue;
					moved = true;
					if (memcmp(a, b, 12) || memcmp(a + 16, b + 16, 12) || memcmp(a + 32, b + 32, 12)) {
						same = false;
						break;
					}
				}
				basis |= same;
				if (same && !moved) { exact = true; break; }
			}
			if (binding) Bindings += count;
			if (basis) Bases += count;
			if (exact) Transforms += count;
		}
		Recent[slot % 8].Capture(source, mode, links, count, bones);
	}
};
static_assert(sizeof(SkinBindingSamples) <= 41 * 1024);

// Diagnostics only. The neighboring-mesh sample above misses repeat visits
// to one tree on later renders. Follow a small subset by a lossy address tag,
// never storing the address. Reuse of an address or a collision may affect
// the sample, never the renderer. Compare only transform work, not UV bytes.
struct SkinTreeSamples
{
	static void *operator new(size_t bytes, const std::nothrow_t &) noexcept { return std::malloc(bytes); }
	static void operator delete(void *p) noexcept { std::free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }

	struct Row {
		SkinBindingSamples::Entry Input;
		unsigned Tag;
		unsigned long long Pose;
	} Rows[32];
	unsigned long long Sampled = 0, Comparable = 0, SameBones = 0, Full = 0, SamePose = 0, NoPose = 0;

	void Observe(unsigned tag, unsigned long long pose, unsigned long long source, unsigned mode,
		const unsigned short *links, int count, const auto &bones)
	{
		if ((tag & 31) || count <= 0 || count >= 1024) return;
		Sampled += count;
		auto &row = Rows[(tag >> 5) & 31];
		auto &old = row.Input;
		if (old.Count == count && row.Tag == tag && old.Mode == mode && old.Source == source &&
			!memcmp(old.Links, links, count * sizeof(*links))) {
			Comparable += count;
			bool all = true;
			for (int i = 0; i < count;) {
				const int start = i;
				const unsigned bone = links[i++];
				while (i < count && links[i] == bone) ++i;
				if (!memcmp(old.Matrices[bone], bones[bone], sizeof(Matrix3D))) SameBones += i - start;
				else all = false;
			}
			if (all) {
				Full += count;
				if (!pose || !row.Pose) NoPose += count;
				else if (pose == row.Pose) SamePose += count;
			}
		}
		row.Tag = tag;
		row.Pose = pose;
		old.Capture(source, mode, links, count, bones);
	}
};
static_assert(sizeof(SkinTreeSamples) <= 162 * 1024);

class NativeSkinStream
{
	struct Metrics
	{
		unsigned long long Pages = 0, Candidates = 0, Restored = 0, Captures = 0;
		unsigned long long Serial = 0, SerialVertices = 0, Packed = 0, PackedVertices = 0, Replays = 0;
		unsigned long long Grouped = 0, GroupVertices = 0, Warm = 0, WarmVertices = 0;
		unsigned long long CompactPages = 0, LastCompactPage = 0, CompactMeshes = 0;
		unsigned long long CompactVertices = 0, WideVertices = 0, ReplayVertices = 0;
		unsigned long long Palettes = 0, Samples = 0, Runs = 0, Bones = 0;
		unsigned long long PlanQueries = 0, PlanHits = 0, PlanMeshes = 0, PlanRanges = 0, PlanVertices = 0;
		unsigned long long WindowVisits = 0, WindowTrees = 0, WindowPivots = 0;
		std::unique_ptr<SkinBindingSamples> Binding;
		std::unique_ptr<SkinTreeSamples> Trees;
		bool Requested = false;
		bool Supported = false;
		bool CompactEnabled = false;
		bool ColumnsEnabled = false;
		bool WarmPlanEnabled = false;
		void ObserveCompact(unsigned count, unsigned wide, bool success)
		{
			if (LastCompactPage != Pages) {
				LastCompactPage = Pages;
				++CompactPages;
			}
			++CompactMeshes;
			CompactVertices += count;
			if (success) WideVertices += wide;
			else ReplayVertices += count;
		}

		void ObservePlan(const SkinRunPlan &plan, int count)
		{
			++PlanMeshes;
			PlanRanges += plan.Count;
			PlanVertices += count;
		}

		void ObservePalette(const unsigned short *links, int count)
		{
			if (Palettes++ % 64) return;
			++Samples;
			unsigned long long mask = 0;
			for (int i = 0; i < count; ++i) {
				if (!i || links[i] != links[i - 1]) ++Runs;
				mask |= 1ull << links[i];
			}
			for (; mask; mask &= mask - 1) ++Bones;
		}
		~Metrics()
		{
			const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
			if (!dir || !*dir || !Pages) return;
			static std::atomic<unsigned> ordinal{0};
			char path[1024];
			const unsigned serial = ++ordinal;
			const int n = std::snprintf(path, sizeof(path), "%s\\skin-stream-%d-%u.csv",
				dir, _getpid(), serial);
			if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
			if (FILE *file = std::fopen(path, "wx")) {
				std::fprintf(file, "avx2,pages,candidates,restored,captures,serial,serial_vertices,"
					"packed,packed_vertices,nan_replays\n%d,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
					int(Supported), Pages, Candidates, Restored, Captures, Serial, SerialVertices,
					Packed, PackedVertices, Replays);
				std::fclose(file);
			}
			if (!Requested) return;
			const int length = std::snprintf(path, sizeof(path), "%s\\skin-groups-%d-%u.csv", dir, _getpid(), serial);
			if (length <= 0 || static_cast<size_t>(length) >= sizeof(path)) return;
			if (FILE *file = std::fopen(path, "wx")) {
				std::fprintf(file, "grouped,grouped_vertices,warm,warm_vertices\n%llu,%llu,%llu,%llu\n",
					Grouped, GroupVertices, Warm, WarmVertices);
				std::fclose(file);
			}
			if (CompactEnabled) {
				const int len = std::snprintf(path, sizeof(path), "%s\\skin-compact-%d-%u.csv", dir, _getpid(), serial);
				if (len > 0 && static_cast<size_t>(len) < sizeof(path)) {
					if (FILE *file = std::fopen(path, "wx")) {
						std::fprintf(file, "pages,compact_pages,serial_vertices,compact_meshes,compact_vertices,"
							"wide_vertices,replay_vertices\n%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
							Pages, CompactPages, SerialVertices, CompactMeshes, CompactVertices,
							WideVertices, ReplayVertices);
						std::fclose(file);
					}
				}
			}
			if (Binding && Binding->Vertices) {
				const int len = std::snprintf(path, sizeof(path), "%s\\skin-binding-%d-%u.csv", dir, _getpid(), serial);
				if (len > 0 && static_cast<size_t>(len) < sizeof(path)) {
					if (FILE *file = std::fopen(path, "wx")) {
						std::fprintf(file, "sampled_vertices,binding_vertices,basis_vertices,transform_vertices\n%llu,%llu,%llu,%llu\n",
							Binding->Vertices, Binding->Bindings, Binding->Bases, Binding->Transforms);
						std::fclose(file);
					}
				}
			}
			if (PlanQueries || ColumnsEnabled || WarmPlanEnabled) {
				const int len = std::snprintf(path, sizeof(path), "%s\\skin-%s-%d-%u.csv", dir,
					ColumnsEnabled ? "columns" : WarmPlanEnabled ? "warm" : "runs", _getpid(), serial);
				if (len > 0 && static_cast<size_t>(len) < sizeof(path)) {
					if (FILE *file = std::fopen(path, "wx")) {
						std::fprintf(file, "queries,layout_hits,planned_meshes,ranges,planned_vertices\n%llu,%llu,%llu,%llu,%llu\n",
							PlanQueries, PlanHits, PlanMeshes, PlanRanges, PlanVertices);
						std::fclose(file);
					}
				}
			}
			if (WindowVisits) {
				const int len = std::snprintf(path, sizeof(path), "%s\\skin-window-%d-%u.csv", dir, _getpid(), serial);
				if (len > 0 && static_cast<size_t>(len) < sizeof(path)) {
					if (FILE *file = std::fopen(path, "wx")) {
						std::fprintf(file, "visits,trees,pivots\n%llu,%llu,%llu\n",
							WindowVisits, WindowTrees, WindowPivots);
						std::fclose(file);
					}
				}
			}
			if (Trees && Trees->Sampled) {
				const int len = std::snprintf(path, sizeof(path), "%s\\skin-trees-%d-%u.csv", dir, _getpid(), serial);
				if (len > 0 && static_cast<size_t>(len) < sizeof(path)) {
					if (FILE *file = std::fopen(path, "wx")) {
						std::fprintf(file, "sampled_vertices,comparable_vertices,same_bone_vertices,"
							"full_match_vertices,full_same_pose_vertices,full_missing_pose_vertices\n"
							"%llu,%llu,%llu,%llu,%llu,%llu\n", Trees->Sampled, Trees->Comparable,
							Trees->SameBones, Trees->Full, Trees->SamePose, Trees->NoPose);
						std::fclose(file);
					}
				}
			}
			if (!Palettes) return;
			const int size = std::snprintf(path, sizeof(path), "%s\\skin-palette-%d-%u.csv", dir, _getpid(), serial);
			if (size <= 0 || static_cast<size_t>(size) >= sizeof(path)) return;
			if (FILE *file = std::fopen(path, "wx")) {
				std::fprintf(file, "palettes,sampled_meshes,sampled_runs,sampled_bones\n%llu,%llu,%llu,%llu\n",
					Palettes, Samples, Runs, Bones);
				std::fclose(file);
			}
		}
	};

	NativeSkinStream() : Supported(SkinStreamSupported(SkinStreamCPU{}))
	{
		if (Supported && GroupsEnabled()) {
#if defined(RTS_HAS_POSE_WIDE)
			// The explicit alternative writers keep their existing layouts.
			// Never allocate both views of the same source ring.
			if (rts::performance::IsOne(rts::performance::Option("RTS_SKIN_COMPACT")) &&
				!rts::performance::IsOne(std::getenv("RTS_SKIN_PALETTE")) &&
				!rts::performance::IsOne(std::getenv("RTS_SKIN_RUNS")) &&
				!rts::performance::IsOne(std::getenv("RTS_SKIN_BANDS"))) {
				if (rts::performance::IsOne(std::getenv("RTS_SKIN_COLUMNS")))
					Columns.reset(new (std::nothrow) SkinColumnCache);
				if (Columns) {
					Compact.reset(new (std::nothrow) SkinPlaneCache(Supported, Columns->Storage));
					if (!Compact) Columns.reset();
				}
				if (!Compact) Compact.reset(new (std::nothrow) SkinPlaneCache(Supported));
				if (Compact && !Columns && rts::performance::IsOne(std::getenv("RTS_SKIN_WARM")))
					WarmCache.reset(new (std::nothrow) SkinRunCache);
			}
#endif
			if (!Compact) Groups.reset(new (std::nothrow) SkinGroupCache(Supported));
		}
#if defined(_CPPRTTI) || defined(__cpp_rtti)
		Window = HasGroups() && rts::performance::IsOne(std::getenv("RTS_SKIN_WINDOW"));
#endif
		Palette = Groups && rts::performance::IsOne(std::getenv("RTS_SKIN_PALETTE"));
		if (Groups && !Palette && rts::performance::IsOne(std::getenv("RTS_SKIN_RUNS")))
			RunCache.reset(new (std::nothrow) SkinRunCache);
#if defined(RTS_HAS_POSE_WIDE)
		// Groups already requires the native Zero Hour defaults and AVX2.
		// An explicit palette or original run writer keeps precedence.
		else if (Groups && !Palette && rts::performance::IsOne(std::getenv("RTS_SKIN_BANDS")))
			BandCache.reset(new (std::nothrow) SkinRunCache);
#endif
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (dir && *dir) {
			static thread_local Metrics counters;
			counters.Supported = Supported;
			counters.Requested = GroupsEnabled();
			counters.CompactEnabled = bool(Compact);
#if defined(RTS_HAS_POSE_WIDE)
			counters.ColumnsEnabled = bool(Columns);
			counters.WarmPlanEnabled = bool(WarmCache);
#endif
			if (HasGroups()) counters.Binding.reset(new (std::nothrow) SkinBindingSamples);
			if (Window) counters.Trees.reset(new (std::nothrow) SkinTreeSamples);
			Stats = &counters;
		}
	}

	const bool Supported;
	bool Window = false;
	bool Palette = false;
	std::unique_ptr<SkinGroupCache> Groups;
#if defined(RTS_HAS_POSE_WIDE)
	std::unique_ptr<SkinColumnCache> Columns;
	std::unique_ptr<SkinRunCache> WarmCache;
#endif
	std::unique_ptr<SkinPlaneCache> Compact;
	std::unique_ptr<SkinRunCache> RunCache;
#if defined(RTS_HAS_POSE_WIDE)
	std::unique_ptr<SkinRunCache> BandCache;
#endif
	Metrics *Stats = nullptr;

	static bool StreamRequested()
	{
		static const bool enabled = rts::performance::IsOne(rts::performance::Option("RTS_SKIN_STREAM"));
		return enabled;
	}

public:
	static bool GroupsEnabled()
	{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		if (!rts::performance::UseNativeDefaults()) return false;
		// Explicit groups still imply the stream. Implicit groups follow
		// the stream so disabling it alone selects the ordinary path.
		static const bool enabled = [] {
			const char *setting = std::getenv("RTS_SKIN_GROUPS");
			return setting ? rts::performance::IsOne(setting) : StreamRequested();
		}();
		return enabled;
#else
		return false;
#endif
	}

	bool HasGroups() const { return Groups || Compact; }
	bool HasPalette() const { return Palette; }
	bool HasRuns() const { return bool(RunCache); }
#if defined(RTS_HAS_POSE_WIDE)
	bool HasBands() const { return bool(BandCache); }
	bool HasCompact() const { return bool(Compact); }
	bool HasColumns() const { return bool(Columns); }
	bool HasWarmPlan() const { return bool(WarmCache); }
#endif
	bool HasWindow() const { return Window; }

	static NativeSkinStream *Current()
	{
		if (!StreamRequested() && !GroupsEnabled()) return nullptr;
		static thread_local NativeSkinStream stream;
		return &stream;
	}

	void BeginPage() { if (Stats) ++Stats->Pages; }
	void Observe(NativeSkinReuse<>::Decision reuse)
	{
		if (!Stats) return;
		++Stats->Candidates;
		if (reuse == NativeSkinReuse<>::Restored) ++Stats->Restored;
		if (reuse == NativeSkinReuse<>::Capture) ++Stats->Captures;
	}

	// Optional counts distinguish full groups of four and planned writes
	// in differential tests. Declines, replays and other writers report zero.
	template<class Tree>
	bool TryPack(const Tree &tree, const SkinInputs &src, int count, VertexFormatXYZNDUV2 *out,
		unsigned *wideVertices = nullptr, unsigned *columnVertices = nullptr, unsigned *warmVertices = nullptr)
	{
		if (wideVertices) *wideVertices = 0;
		if (columnVertices) *columnVertices = 0;
		if (warmVertices) *warmVertices = 0;
		return TryPackLive<Tree, void>(tree, src, count, out, nullptr, nullptr, wideVertices, columnVertices, warmVertices);
	}

private:
	friend class ::DX8SkinFVFCategoryContainer;
	template<class Hierarchy, class Mesh>
	void WarmFollowing(Mesh *current, Mesh *tail)
	{
		const auto count = WarmNextSkin<Hierarchy>(current, tail, [](const Matrix3D &matrix) {
			const auto *first = reinterpret_cast<const char *>(&matrix);
			_mm_prefetch(first, _MM_HINT_T0);
			_mm_prefetch(first + sizeof(Matrix3D) - 1, _MM_HINT_T0);
		});
		if (Stats) {
			++Stats->WindowVisits;
			if (count) ++Stats->WindowTrees;
			Stats->WindowPivots += count;
		}
	}

	// Only the container can carry its current per-mesh validation over
	// the callback-free path. Never cache the link pointer between calls.
	template<class Tree, class Probe = void>
	bool TryPackLive(const Tree &tree, const SkinInputs &src, int count, VertexFormatXYZNDUV2 *out,
		const unsigned short *checked, Probe *probe = nullptr, [[maybe_unused]] unsigned *wideVertices = nullptr,
		[[maybe_unused]] unsigned *columnVertices = nullptr, [[maybe_unused]] unsigned *warmVertices = nullptr)
	{
		if (Stats && count > 0) {
			++Stats->Serial;
			Stats->SerialVertices += count;
		}
		if (!Supported || count < 24 || count >= 1024 || !out || !src.Positions || !src.Normals ||
			!src.Links || !src.UV0 || src.UV1 || src.Diffuse) return false;
		const unsigned saved = _mm_getcsr();
		if ((saved & _MM_MASK_MASK) != _MM_MASK_MASK) return false;
		const int pivots = tree.Num_Pivots();
		if (pivots <= 0 || pivots > 64 ||
			(checked != src.Links && !ValidSkinLinks(src.Links, count, pivots))) return false;

		bool warm = false, bounded = false;
		unsigned long long source = 0;
		const auto *pairs = Groups ? Groups->Acquire(src, static_cast<unsigned>(count), warm,
			Stats ? &source : nullptr, &bounded, probe) : nullptr;
		SkinAxisPlanes planes{};
#if defined(RTS_HAS_POSE_WIDE)
		if constexpr (requires { tree.Skin_Pivots(); }) {
			if (Compact) planes = Compact->Acquire(src, static_cast<unsigned>(count), warm,
				Stats ? &source : nullptr, &bounded, probe);
		}
#endif
		if ((pairs || planes.X) && Stats) {
			// Even with diagnostics enabled, visit only the sampled rows.
			struct Rows {
				const Tree &owner;
				const Matrix3D *operator[](int i) const { return &owner.Get_Transform(i); }
			} bones{tree};
			if (Stats->Binding)
				Stats->Binding->Observe(Stats->Grouped, source, saved & ~_MM_EXCEPT_MASK, src.Links, count, bones);
			if constexpr (std::is_same_v<Tree, ::HTreeClass>) {
				if (Stats->Trees) {
					const auto id = reinterpret_cast<std::uintptr_t>(&tree) >> 4;
					const auto tag = static_cast<unsigned>((id * 0x9e3779b97f4a7c15ull) >> 32);
					Stats->Trees->Observe(tag, tree.Skin_Pose_Id(), source, saved & ~_MM_EXCEPT_MASK,
						src.Links, count, bones);
				}
			}
			++Stats->Grouped;
			Stats->GroupVertices += count;
			if (Palette) Stats->ObservePalette(src.Links, count);
			if (warm) {
				++Stats->Warm;
				Stats->WarmVertices += count;
			}
		}
		const auto acquirePlan = [&](SkinRunCache &cache, Probe *span = nullptr) {
			bool hit;
			const auto *plan = cache.Acquire(src.Links, count, hit, span);
			if (span && !hit) warm = false; // BeforeInsert already closed the span.
			if (Stats) {
				++Stats->PlanQueries;
				if (hit) ++Stats->PlanHits;
			}
			return plan;
		};
		const auto write = [&] {
#if defined(RTS_HAS_POSE_WIDE)
			// Every link has been checked against this live tree. No pose
			// or matrix address survives the call.
			if constexpr (requires { tree.Skin_Pivots(); }) {
				if (planes.X) {
					const auto *live = tree.Skin_Pivots();
					unsigned wide = 0;
					auto *cache = planes.Columns ? &Columns->Runs : bounded ? WarmCache.get() : nullptr;
					const auto *plan = cache ? acquirePlan(*cache, warm ? probe : nullptr) : nullptr;
					const auto pack = [&] {
						if (plan && planes.Columns && PackSkinColumnsAVX2(live, src.UV0, out, planes.Columns, *plan)) {
							if (Stats) Stats->ObservePlan(*plan, count);
							if (columnVertices) *columnVertices = static_cast<unsigned>(count);
							return true;
						}
						if (plan && !planes.Columns && PackSkinWarmAVX2(live, src, out, planes, *plan,
							Stats || wideVertices ? &wide : nullptr)) {
							if (Stats) Stats->ObservePlan(*plan, count);
							if (warmVertices) *warmVertices = static_cast<unsigned>(count);
							return true;
						}
						return PackSkinCompactAVX2(live, src, count, out, planes, bounded,
							Stats || wideVertices ? &wide : nullptr);
					};
					const bool success = [&] {
						if constexpr (!std::is_void_v<Probe>)
							if (warm) return probe->Write(pack);
						return pack();
					}();
					if (Stats) Stats->ObserveCompact(count, wide, success);
					if (wideVertices && success) *wideVertices = wide;
					return success;
				}
				if (pairs && !Palette && !RunCache) {
					const auto *live = tree.Skin_Pivots();
					if (BandCache && bounded) {
						const auto *plan = acquirePlan(*BandCache);
						if (plan && PackSkinBandsAVX2(live, src, out, pairs, *plan)) {
							if (Stats) Stats->ObservePlan(*plan, count);
							return true;
						}
					}
					if constexpr (!std::is_void_v<Probe>) {
						if (warm) return probe->Write([&] {
							return PackSkinPivotsAVX2(live, src, count, out, pairs, bounded);
						});
					}
					return PackSkinPivotsAVX2(live, src, count, out, pairs, bounded);
				}
			}
#endif
			const auto *plan = RunCache && pairs ? acquirePlan(*RunCache) : nullptr;
			if (Stats && plan) Stats->ObservePlan(*plan, count);
			const Matrix3D *bones[64];
			for (int i = 0; i < pivots; ++i) bones[i] = &tree.Get_Transform(i);
			return plan ? PackSkinRunsAVX2(bones, src, out, pairs, *plan) :
				Palette && pairs ? PackSkinPaletteAVX2(bones, src, count, out, pairs) :
				PackSkinStreamAVX2(bones, src, count, out, pairs);
		};
		if (!write()) {
			// Different instruction encodings can select different NaN
			// payloads. Replay the whole still-private range before publication.
			_mm_setcsr(saved);
			PackSerialSkin<true>(tree, src, count, out);
			if (Stats) ++Stats->Replays;
		} else if (Stats) {
			++Stats->Packed;
			Stats->PackedVertices += count;
		}
		return true;
	}
};
}
