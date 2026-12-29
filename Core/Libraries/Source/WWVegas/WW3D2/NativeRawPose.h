/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2025 Electronic Arts Inc.
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "NativePoseData.h"
#include "Lib/NativePerformance.h"
#include "Lib/NativePoseEqual.h"
#include "WWMath/quat.h"
#include "RawAnimationFrame.h"
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <emmintrin.h>
#include <memory>
#include <new>
#if defined(_WIN64)
#include <process.h>
#endif
#include <string.h>
#include <type_traits>

namespace rts
{
namespace animation
{
inline bool PackedPoseKeysEnabled()
{
	static const bool enabled = [] {
		const char *option = rts::performance::Option("RTS_POSE_KEYS");
		return option && !strcmp(option, "1");
	}();
	return enabled;
}

inline bool BaseWalkEnabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (!rts::performance::UseNativeDefaults()) return false;
	static const bool enabled = rts::performance::IsOne(std::getenv("RTS_BASE_WALK"));
	return enabled;
#else
	return false;
#endif
}

// Never recycle a token. Zero permanently disables reuse on exhaustion.
inline unsigned long long NextPoseId()
{
	static std::atomic<unsigned long long> next(1);
	unsigned long long id = next.load(std::memory_order_relaxed);
	while (id && !next.compare_exchange_weak(id, id + 1, std::memory_order_relaxed)) {}
	return id;
}

// Raw clips are immutable after loading, unless a caller obtains writable
// channels. A fresh load gets a new identity even when both allocations
// reuse the same addresses. A zero identity always takes the ordinary path.
class RawPoseSource
{
public:
	void Loaded() { Publish(0); }

	// Only the concrete Zero Hour reader can certify that missing XYZ
	// channels produce three positive zeroes at every phase. Store no
	// channel pointers. A writable escape withdraws this proof with Id().
	template<class Node>
	void Loaded(const Node *nodes, int count)
	{
		unsigned long long missing = 0;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		if (nodes && rts::performance::UseNativeDefaults()) {
			// An explicit rows option keeps the original on/off selection.
			static const bool enabled = !std::getenv("RTS_POSE_ROWS") && PackedPoseKeysEnabled() &&
				rts::performance::IsOne(rts::performance::Option("RTS_ANIM_STREAM"));
			if (enabled) {
				for (int i = 1; i < count && i < 64; ++i)
					if (!nodes[i].X && !nodes[i].Y && !nodes[i].Z) missing |= 1ull << i;
			}
		}
#endif
		Publish(missing);
	}

	void Invalidate() { Generation.store(0, std::memory_order_relaxed); }
	unsigned long long Id() const { return Generation.load(std::memory_order_relaxed); }
	unsigned long long Untranslated() const
	{
		return Generation.load(std::memory_order_acquire) ? Missing.load(std::memory_order_relaxed) : 0;
	}

	// Reader output can outlive its window in an exact or prefix cache hit.
	// Withdraw the channel proof for this load before publishing that page.
	// Its identity, samples and already applied results remain valid.
	void WithdrawOffsets() const { Missing.store(0, std::memory_order_relaxed); }

private:
	void Publish(unsigned long long missing)
	{
		Missing.store(missing, std::memory_order_relaxed);
		Generation.store(NextPoseId(), std::memory_order_release);
	}
	std::atomic<unsigned long long> Generation{0};
	mutable std::atomic<unsigned long long> Missing{0};
};

// A tree's pivots already contain its last world-space result. Only reuse
// that result while the tree has not been edited. Source zero denotes the
// base pose, never a clip with an invalid generation.
class AppliedTreePose
{
public:
	static constexpr unsigned long long All = ~0ull;
	static constexpr unsigned long long AllChildren = All ^ 1ull;
	void InvalidateResult() { Mode = 0; Dirty = 0; }
	void Invalidate() { InvalidateResult(); Layout = 0; }

	// Controls only change a single local pivot. Withdraw the world result
	// immediately, but retain its inputs until we see the next update.
	void ControlChanged(int bone)
	{
		Layout = 0;
		if (!Mode) return;
		if (bone <= 0 || bone >= OrderedCount) Invalidate();
		else Dirty |= 1ull << bone;
	}

	unsigned long long ResultId() const { return Mode && !Dirty ? Result : 0; }
	// A layout's first result supplies its unique identity. Only normal
	// world evaluation retains it. Control, scale and tree edits revoke it.
	unsigned long long LayoutId() const { return Layout; }
	unsigned long long ChangesSince(unsigned long long previous) const
	{
		return previous && previous == Previous && ResultId() ? Changed : All;
	}

	bool Matches(const RawPoseSource *source, float frame, const Matrix3D &root,
		const Matrix3D &appliedRoot) const
	{
		return !Dirty && SameInputs(source, root, appliedRoot) && !memcmp(&Phase, &frame, sizeof(frame));
	}

	unsigned long long Pending(const RawPoseSource *source, float frame, const Matrix3D &root,
		const Matrix3D &appliedRoot)
	{
		if (!SameInputs(source, root, appliedRoot)) return All;
		// Raw animation always sets pivot zero to the supplied root and
		// visible. A new phase still evaluates every other pivot, including
		// any pending controls, and publishes a distinct world result.
		if (memcmp(&Phase, &frame, sizeof(frame))) return source ? AllChildren : All;
		return PendingControls();
	}

	// A changed root always publishes a new full result. For a base pose
	// only, a pure translation leaves each unaffected 3x3 product intact.
	// Require the flags of the retained products to be sticky already.
	unsigned long long PendingBase(const Matrix3D &root, const Matrix3D &appliedRoot,
		unsigned long long &reuseBasis)
	{
		reuseBasis = 0;
		if (!VectorEquality) return Pending(nullptr, 0.0f, root, appliedRoot);
		if (!Mode || Id || std::bit_cast<unsigned>(Phase)) return All;
		const unsigned status = _mm_getcsr();
		if (Mode != (status & ~_MM_EXCEPT_MASK)) return All;
		const auto same = [&](int i) {
			return _mm_cmpeq_epi32(_mm_castps_si128(_mm_loadu_ps(&root[i].X)),
				_mm_castps_si128(_mm_loadu_ps(&appliedRoot[i].X)));
		};
		const auto mask = _mm_movemask_ps(_mm_castsi128_ps(
			_mm_and_si128(_mm_and_si128(same(0), same(1)), same(2))));
		if (mask == 0b1111) return PendingControls();
		if (mask == 0b0111 && !(RecordedFlags & ~status)) {
			// Record admitted a parent-first tree of 1..63 pivots.
			const auto children = ((1ull << OrderedCount) - 1) & AllChildren;
			reuseBasis = children & ~PendingControls();
		}
		return All;
	}

	template<class Pivot>
	void Record(const RawPoseSource *source, float frame, const Pivot *pivots, int count,
		unsigned long long changed = All)
	{
		InvalidateResult();
		if (count <= 0 || count >= 64) return;
		// A forward reference can consume a previous update's transform.
		// Topology is fixed from load/clone to Free; validate it just once.
		if (!Checked) {
			Checked = true;
			VectorEquality = rts::performance::PoseEqualEnabled();
			for (int i = 1; i < count; ++i) {
				const Pivot *parent = pivots[i].Parent;
				if (!parent || parent < pivots || parent >= pivots + i) return;
				Parent[i] = static_cast<unsigned char>(parent - pivots);
			}
			OrderedCount = count;
		}
		if (OrderedCount != count) return;
		Id = source ? source->Id() : 0;
		if (source && !Id) return;
		const unsigned status = _mm_getcsr();
		const unsigned mode = status & ~_MM_EXCEPT_MASK;
		if ((mode & _MM_MASK_MASK) != _MM_MASK_MASK) return;
		// Sparse edits leave earlier products in the tree. Their flags are
		// still required even if the caller cleared them before that edit.
		RecordedFlags = static_cast<unsigned char>((status & _MM_EXCEPT_MASK) |
			(changed == All ? 0 : RecordedFlags));
		Phase = frame;
		Previous = changed == All ? 0 : Result;
		Changed = changed;
		Result = NextPoseId();
		if (!Layout) Layout = Result;
		Mode = mode;
	}

private:
	unsigned long long PendingControls()
	{
		if (!Dirty) return 0;

		// Moving controls often touch exactly the same bones on successive
		// updates. Only the set of descendants depends solely on topology.
		// Always recompute their transforms from the current controls.
		if (Dirty == LastControls) return LastDescendants;
		unsigned long long pending = Dirty;
		// Parents precede children, even on interleaved branches.
		for (int i = std::countr_zero(Dirty) + 1; i < OrderedCount; ++i)
			pending |= ((pending >> Parent[i]) & 1ull) << i;
		LastControls = Dirty;
		LastDescendants = pending;
		return pending;
	}

	bool SameInputs(const RawPoseSource *source, const Matrix3D &root, const Matrix3D &appliedRoot) const
	{
		static_assert(sizeof(Matrix3D) == 48);
		return Mode && (source ? (Id && source->Id() == Id) : Id == 0) &&
			Mode == (_mm_getcsr() & ~_MM_EXCEPT_MASK) &&
			(VectorEquality ? rts::performance::EqualPose48SSE2(&root, &appliedRoot) :
				!memcmp(&root, &appliedRoot, sizeof(root)));
	}

	unsigned long long Id = 0;
	unsigned long long Result = 0;
	unsigned long long Layout = 0;
	float Phase = 0;
	unsigned Mode = 0;
	unsigned long long Previous = 0;
	unsigned long long Changed = All;
	unsigned long long Dirty = 0;
	// Reset with Parent on tree replacement, independent of pose generations.
	unsigned long long LastControls = 0;
	unsigned long long LastDescendants = 0;
	bool Checked = false;
	bool VectorEquality = false;
	unsigned char RecordedFlags = 0;
	int OrderedCount = 0;
	unsigned char Parent[64] = {};
};

// Start the contiguous pivot stream only after PendingBase requires every
// child. Leave sparse and unchanged trees alone. Limit the prefix to eight
// children even when a vehicle has many more bones than visible meshes.
template<class Pivot, class Hint>
unsigned HintBaseWalk(const Pivot *pivots, int count, unsigned long long changed, Hint hint)
{
	if (changed != AppliedTreePose::All || count < 5 || count >= 64 || !pivots) return 0;
	const int last = count > 9 ? 8 : count - 1;
	const auto first = reinterpret_cast<std::uintptr_t>(&pivots[1].Parent);
	const auto end = reinterpret_cast<std::uintptr_t>(&pivots[last].IsVisible);
	hint(first);
	for (auto line = (first | std::uintptr_t{63}) + 1; line <= end; line += 64)
		hint(line);
	return static_cast<unsigned>((end >> 6) - (first >> 6) + 1);
}

// Fractional phases often differ across units using the same animation.
// Decode sparse channels into frame-major keys once, without rounding the
// actual phase. Only unmodified clips can supply a nonzero generation.
struct alignas(16) RawFrameKey
{
	Quaternion Orientation;
	Vector3 Translation;
	bool Translated;
	bool Visible;
};
static_assert(sizeof(RawFrameKey) == 32);

template<class Node>
inline void DecodeRawKey(const Node &node, int frame, RawFrameKey &key)
{
	key.Translation.Set(0.0f, 0.0f, 0.0f);
	key.Translated = node.X || node.Y || node.Z;
	if (node.X) node.X->Get_Vector(frame, &key.Translation.X);
	if (node.Y) node.Y->Get_Vector(frame, &key.Translation.Y);
	if (node.Z) node.Z->Get_Vector(frame, &key.Translation.Z);
	if (node.Q) node.Q->Get_Vector_As_Quat(frame, key.Orientation);
	else key.Orientation.Set();
	key.Visible = !node.Vis || node.Vis->Get_Bit(frame) == 1;
}

template<class Node>
const RawFrameKey *ReadRawFrame(const Node *nodes, unsigned long long id, int count,
	int frame, const RawFrameKey *pinned)
{
	struct Tag
	{
		unsigned long long Id;
		int Frame;
		int Count;
	};
	// Keep the same 256 KiB key budget, but let four clips or phases
	// coexist in each set. Probe contiguous tags without fetching the
	// other rigs' keys. Never evict the other endpoint of this read.
	static thread_local Tag tags[32][4] = {};
	static thread_local unsigned char next[32] = {};
	static thread_local RawFrameKey keys[32][4][64] = {};
	const unsigned set = (static_cast<unsigned>(id) * 37u + static_cast<unsigned>(frame)) & 31u;
	unsigned way = next[set];
	for (unsigned i = 0; i < 4; ++i) {
		const Tag &candidate = tags[set][i];
		if (candidate.Id == id && candidate.Frame == frame) {
			if (candidate.Count >= count) return keys[set][i];
			way = i;
			break;
		}
	}
	if (keys[set][way] == pinned) way = (way + 1) & 3u;
	next[set] = static_cast<unsigned char>((way + 1) & 3u);
	Tag &page = tags[set][way];
	RawFrameKey *values = keys[set][way];
	page.Id = 0;
	for (int i = 1; i < count; ++i) DecodeRawKey(nodes[i], frame, values[i]);
	page.Frame = frame;
	page.Count = count;
	page.Id = id;
	return values;
}

// Fast_Slerp's dot product, hemisphere choice, angle and reciprocal sine
// depend only on the two decoded keys. Keep the interpolation ratio out of
// this cache: every fractional phase still evaluates both weights exactly.
struct RawRotationArc
{
	float Theta, InverseSine;
	bool Flip, Linear;

	// Fast_Sin uses a signed floor and wraps the table for general angles.
	// Our two weights sample [0, pi/2], so truncation is the same floor.
	static float Sine(float angle)
	{
		const float index = angle * (float(SIN_TABLE_SIZE) / (2.0f * WWMATH_PI));
		if (!(index >= 0.0f && index < float(SIN_TABLE_SIZE - 1)))
			return WWMath::Fast_Sin(angle);
		const int first = static_cast<int>(index);
		const float fraction = index - static_cast<float>(first);
		return (1.0f - fraction) * _FastSinTable[first] + fraction * _FastSinTable[first + 1];
	}

	void Prepare(const Quaternion &p, const Quaternion &q)
	{
		float cosine = p.X * q.X + p.Y * q.Y + p.Z * q.Z + p.W * q.W;
		Flip = cosine < 0.0f;
		if (Flip) cosine = -cosine;
		Linear = 1.0f - cosine < WWMATH_EPSILON * WWMATH_EPSILON;
		if (!Linear) {
			Theta = WWMath::Fast_Acos(cosine);
			InverseSine = 1.0f / Sine(Theta);
		}
	}

	float Weights(float &alpha) const
	{
		float beta;
		if (Linear) beta = 1.0f - alpha;
		else {
			const float scaled = alpha * Theta;
			beta = Sine(Theta - scaled) * InverseSine;
			alpha = Sine(scaled) * InverseSine;
		}
		if (Flip) alpha = -alpha;
		return beta;
	}

	void Sample(Quaternion &out, const Quaternion &p, const Quaternion &q, float alpha) const
	{
		const float beta = Weights(alpha);
		out.X = beta * p.X + alpha * q.X;
		out.Y = beta * p.Y + alpha * q.Y;
		out.Z = beta * p.Z + alpha * q.Z;
		out.W = beta * p.W + alpha * q.W;
	}
};

// Keep four colliding clips/phases resident in each set. Scan the tags
// together, without touching unrelated 64-bone payloads. A smaller tree
// can use a prefix, but a growing request must refill the entire entry.
template<class Value, unsigned Sets = 16, unsigned Width = 64>
class RawPoseCache
{
public:
	struct Tag
	{
		unsigned long long Id;
		unsigned Mode, First, Second;
		int Count;
	};
	struct Slot
	{
		Value *Bones;
		Tag *Publish;
	};

	int PublishedCount(unsigned index) const { return Tags[index / 4][index % 4].Count; }

	// Speculation must never evict an interval or mark a cold key as read.
	const Value *Peek(unsigned hash, const Tag &key) const
	{
		const unsigned set = hash & (Sets - 1);
		for (unsigned i = 0; i < 4; ++i) {
			const Tag &tag = Tags[set][i];
			if (tag.Id == key.Id && tag.Mode == key.Mode && tag.First == key.First &&
				tag.Second == key.Second && tag.Count >= key.Count) return Values[set][i];
		}
		return nullptr;
	}

	Slot Lookup(unsigned hash, const Tag &key, const Value *pinned = nullptr, unsigned *index = nullptr)
	{
		static_assert(Sets && !(Sets & (Sets - 1)), "Require power of two cache sets");
		const unsigned set = hash & (Sets - 1);
		unsigned way = Next[set];
		for (unsigned i = 0; i < 4; ++i) {
			const Tag &tag = Tags[set][i];
			if (tag.Id == key.Id && tag.Mode == key.Mode &&
				tag.First == key.First && tag.Second == key.Second) {
				if (tag.Count >= key.Count) {
					if (index) *index = set * 4 + i;
					return {Values[set][i], nullptr};
				}
				way = i;
				break;
			}
		}
		if (pinned == Values[set][way]) way = (way + 1) & 3u;
		Next[set] = static_cast<unsigned char>((way + 1) & 3u);
		Tags[set][way].Id = 0;
		if (index) *index = set * 4 + way;
		return {Values[set][way], &Tags[set][way]};
	}

private:
	Tag Tags[Sets][4] = {};
	unsigned char Next[Sets] = {};
	Value Values[Sets][4][Width];
};

template<unsigned Sets>
inline const RawRotationArc *PrepareRawArcs(RawPoseCache<RawRotationArc, Sets> &intervals,
	unsigned long long id, unsigned mode, int count,
	int first, int second, const RawFrameKey *a, const RawFrameKey *b)
{
	const typename RawPoseCache<RawRotationArc, Sets>::Tag key = {
		id, mode, static_cast<unsigned>(first), static_cast<unsigned>(second), count};
	const auto slot = intervals.Lookup(static_cast<unsigned>(id) * 37u + key.First, key);
	if (!slot.Publish) return slot.Bones;
	for (int i = 1; i < count; ++i)
		slot.Bones[i].Prepare(a[i].Orientation, b[i].Orientation);
	*slot.Publish = key;
	return slot.Bones;
}

inline const RawRotationArc *RawIntervalArcs(unsigned long long id, unsigned mode, int count,
	int first, int second, const RawFrameKey *a, const RawFrameKey *b)
{
	static thread_local RawPoseCache<RawRotationArc> intervals;
	return PrepareRawArcs(intervals, id, mode, count, first, second, a, b);
}

// The tree alone may supply scratch for synchronous consumption. Public
// pointer-returning reads always receive the ordinary persistent cache slot.
struct PoseScratch { RawPoseSample Bones[64]; };

inline bool PoseColumnsEnabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (!rts::performance::UseNativeDefaults()) return false;
	static const bool requested = rts::performance::IsOne(std::getenv("RTS_POSE_COLUMNS"));
	return requested;
#else
	return false;
#endif
}

// One record per exact pose-cache way. Store interpolated bits, never clip,
// tree, sine-table or interval addresses. Only used columns are initialized.
struct PoseColumns
{
	__m128 Rotation[15][4];
	unsigned char Channels[64];
	Vector3 Translations[32];
	RawPoseSample Tail[3];

	void Expand(int count, RawPoseSample *out) const;
};

struct PoseColumnCache
{
	static void *operator new(size_t n, const std::nothrow_t &) noexcept { return std::malloc(n); }
	static void operator delete(void *p) noexcept { std::free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }
	unsigned char Counts[128 * 4] = {};
	PoseColumns Slots[128 * 4];
};
static_assert(sizeof(PoseColumnCache) <= 801 * 1024);

inline bool PoseHotEnabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (!rts::performance::UseNativeDefaults()) return false;
	static const bool enabled = rts::performance::IsOne(std::getenv("RTS_POSE_HOT"));
	return enabled;
#else
	return false;
#endif
}

// Pack up to seven groups plus the unused root into 29 cache lines per
// way. The odd stride still walks all cache sets. No sample or pointer
// moves on a hit, and allocation failure leaves every full slot available.
struct HotPosePages
{
	static void *operator new(size_t n, const std::nothrow_t &) noexcept { return std::malloc(n); }
	static void operator delete(void *p) noexcept { std::free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }
	static constexpr int Width = 29;
	RawPoseSample Slots[128 * 4][Width];
};
static_assert(sizeof(HotPosePages) <= 928 * 1024);

// A crowd can visit hundreds of different phases before returning to a
// clip. Keep a bounded working set only on threads sampling concrete raw
// clips. No clip pointer survives a call, and nothing is decoded eagerly.
struct RawAnimationStream
{
	// Thread teardown can outlive the game's memory manager.
	static void *operator new(size_t bytes, const std::nothrow_t &) noexcept { return std::malloc(bytes); }
	static void operator delete(void *p) noexcept { std::free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }

	using KeyPages = RawPoseCache<RawFrameKey, 512>;
	// A 64-sample slot is exactly 4096 bytes. Skew successive starts
	// by one cache line without changing any key, way or eviction order.
	using PosePages = RawPoseCache<RawPoseSample, 128, 65>;
	KeyPages Keys;
	RawPoseCache<RawRotationArc, 256> Arcs;
	PosePages Poses;
	std::unique_ptr<PoseColumnCache> Columns{PoseColumnsEnabled() ? new (std::nothrow) PoseColumnCache : nullptr};
	std::unique_ptr<HotPosePages> Hot{PoseHotEnabled() ? new (std::nothrow) HotPosePages : nullptr};

	static RawAnimationStream *Current()
	{
		static const bool enabled = [] {
			const char *setting = rts::performance::Option("RTS_ANIM_STREAM");
			return setting && !strcmp(setting, "1");
		}();
		if (!enabled) return nullptr;
		static_assert(sizeof(RawAnimationStream) <= 8 * 1024 * 1024);
		static thread_local std::unique_ptr<RawAnimationStream> storage(new (std::nothrow) RawAnimationStream);
		return storage.get();
	}

	template<class Node>
	void ReadPair(const Node *nodes, unsigned long long id, int count, int first, int second,
		const RawFrameKey *&a, const RawFrameKey *&b)
	{
		// Raw channels copy stored bits. FP controls enter the keys only
		// for arcs and interpolated samples, where arithmetic takes place.
		const unsigned hash = static_cast<unsigned>(id) * 37u;
		const KeyPages::Tag left = {id, 0, static_cast<unsigned>(first), 0, count};
		const KeyPages::Tag right = {id, 0, static_cast<unsigned>(second), 0, count};
		const auto x = Keys.Lookup(hash + left.First, left);
		const auto y = first == second ? x : Keys.Lookup(hash + right.First, right, x.Bones);
		a = x.Bones;
		b = y.Bones;
		if (x.Publish && y.Publish && first != second) {
			// On two cold endpoints visit each sparse channel together.
			for (int i = 1; i < count; ++i) {
				DecodeRawKey(nodes[i], first, x.Bones[i]);
				DecodeRawKey(nodes[i], second, y.Bones[i]);
			}
			*x.Publish = left;
			*y.Publish = right;
		} else if (x.Publish) {
			for (int i = 1; i < count; ++i) DecodeRawKey(nodes[i], first, x.Bones[i]);
			*x.Publish = left;
		} else if (y.Publish) {
			for (int i = 1; i < count; ++i) DecodeRawKey(nodes[i], second, y.Bones[i]);
			*y.Publish = right;
		}
	}
};

// Each SIMD lane represents a different bone. Keep the float products and
// sums of Build_Matrix3D. Outside the ordinary packed interval, preserve
// the original conversion and subtraction sequence on the diagonal.
// The middle diagonal uses a float scale before conversion to double.
template<bool FloatScale, bool Ordinary = false>
inline __m128 PoseDiagonal(__m128 sum)
{
	if constexpr (Ordinary) {
		// For the checked quaternion range x = 2*sum is exact in [0,64].
		// For x >= 2^-29 the binary64 difference 1-x is exact (at most
		// 53 bits). Smaller positive x rounds to 1 in either sequence,
		// with inexact raised at the subtraction or final conversion.
		// Only the nearest, gradual-underflow interval enters here.
		return _mm_sub_ps(_mm_set1_ps(1.0f), _mm_add_ps(sum, sum));
	}
	if constexpr (FloatScale) sum = _mm_mul_ps(_mm_set1_ps(2.0f), sum);
	const auto pair = [](__m128 values) {
		__m128d d = _mm_cvtps_pd(values);
		if constexpr (!FloatScale) d = _mm_mul_pd(_mm_set1_pd(2.0), d);
		return _mm_cvtpd_ps(_mm_sub_pd(_mm_set1_pd(1.0), d));
	};
	return _mm_movelh_ps(pair(sum), pair(_mm_movehl_ps(sum, sum)));
}

inline void StorePoseRows(RawPoseSample *out, int row, __m128 x, __m128 y, __m128 z)
{
	__m128 w = _mm_setzero_ps();
	_MM_TRANSPOSE4_PS(x, y, z, w);
	_mm_storeu_ps(&out[0].Rotation[row].X, x);
	_mm_storeu_ps(&out[1].Rotation[row].X, y);
	_mm_storeu_ps(&out[2].Rotation[row].X, z);
	_mm_storeu_ps(&out[3].Rotation[row].X, w);
}

template<bool Ordinary = false>
inline bool BuildPoseColumns(__m128 x, __m128 y, __m128 z, __m128 w, RawPoseSample *out)
{
	// Keep unusual values on the original scalar path, including NaN
	// payload propagation. In this range the off-diagonal factor of two
	// cannot overflow and is an exact binary exponent shift.
	const auto unusual = [](__m128 v) {
		const __m128i bits = _mm_and_si128(_mm_castps_si128(v), _mm_set1_epi32(0x7fffffff));
		return _mm_castsi128_ps(_mm_cmpgt_epi32(bits, _mm_set1_epi32(0x40800000))); // |v| > 4
	};
	if (_mm_movemask_ps(_mm_or_ps(_mm_or_ps(unusual(x), unusual(y)),
		_mm_or_ps(unusual(z), unusual(w))))) return false;

	const __m128 xx = _mm_mul_ps(x, x), yy = _mm_mul_ps(y, y), zz = _mm_mul_ps(z, z);
	const __m128 xy = _mm_mul_ps(x, y), zx = _mm_mul_ps(z, x), yz = _mm_mul_ps(y, z);
	const __m128 xw = _mm_mul_ps(x, w), yw = _mm_mul_ps(y, w), zw = _mm_mul_ps(z, w);
	const __m128 two = _mm_set1_ps(2.0f);
	StorePoseRows(out, 0, PoseDiagonal<false, Ordinary>(_mm_add_ps(yy, zz)),
		_mm_mul_ps(two, _mm_sub_ps(xy, zw)), _mm_mul_ps(two, _mm_add_ps(zx, yw)));
	StorePoseRows(out, 1, _mm_mul_ps(two, _mm_add_ps(xy, zw)),
		PoseDiagonal<true, Ordinary>(_mm_add_ps(zz, xx)), _mm_mul_ps(two, _mm_sub_ps(yz, xw)));
	StorePoseRows(out, 2, _mm_mul_ps(two, _mm_sub_ps(zx, yw)),
		_mm_mul_ps(two, _mm_add_ps(yz, xw)), PoseDiagonal<false, Ordinary>(_mm_add_ps(yy, xx)));
	return true;
}

inline bool BuildPoseRotations(__m128 x, __m128 y, __m128 z, __m128 w, RawPoseSample *out)
{
	_MM_TRANSPOSE4_PS(x, y, z, w);
	return BuildPoseColumns(x, y, z, w, out);
}

inline __m128 InterpolatePoseKey(const RawFrameKey &a, const RawFrameKey &b,
	const RawRotationArc &arc, float alpha)
{
	static_assert(sizeof(Quaternion) == 4 * sizeof(float));
	const float beta = arc.Weights(alpha);
	return _mm_add_ps(_mm_mul_ps(_mm_set1_ps(beta), _mm_loadu_ps(&a.Orientation.X)),
		_mm_mul_ps(_mm_set1_ps(alpha), _mm_loadu_ps(&b.Orientation.X)));
}

struct PoseLaneCounters
{
	unsigned long long Queries = 0, Hits = 0, Pairs = 0, Linear = 0, Spherical = 0;
	unsigned long long HotQueries = 0, HotHits = 0;
	unsigned long long WorldRanges = 0, WorldBones = 0, WideWorldBones = 0;
	unsigned long long BaseHits = 0, BaseSparse = 0, BaseFull = 0, BaseWalks = 0, BaseLines = 0;

	static PoseLaneCounters *Storage()
	{
		static thread_local PoseLaneCounters counters;
		return &counters;
	}

	static PoseLaneCounters *WorldTrace()
	{
		static const bool enabled = [] {
			const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
			return dir && *dir;
		}();
		return enabled ? Storage() : nullptr;
	}

	static PoseLaneCounters *Current()
	{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		static const bool enabled = rts::performance::IsOne(rts::performance::Option("RTS_POSE_LANES"));
		if (enabled) return Storage();
#endif
		return nullptr;
	}

#if defined(_WIN64)
	~PoseLaneCounters()
	{
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!dir || !*dir || (!Queries && !Pairs && !WorldRanges && !BaseHits && !BaseSparse && !BaseFull)) return;
		static std::atomic<unsigned> ordinal{0};
		char path[1024];
		const int n = std::snprintf(path, sizeof(path), "%s\\pose-lanes-%d-%u.csv",
			dir, _getpid(), ++ordinal);
		if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
		if (FILE *file = std::fopen(path, "wx")) {
			const bool hot = PoseHotEnabled();
			std::fprintf(file, "stream_queries,pose_hits,pairs,linear_pairs,spherical_pairs,"
				"world_ranges,world_bones,wide_world_bones,base_hits,base_sparse,base_full,base_walks,base_lines%s\n"
				"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu",
				hot ? ",hot_queries,hot_hits" : "",
				Queries, Hits, Pairs, Linear, Spherical, WorldRanges, WorldBones, WideWorldBones,
				BaseHits, BaseSparse, BaseFull, BaseWalks, BaseLines);
			if (hot) std::fprintf(file, ",%llu,%llu", HotQueries, HotHits);
			std::fputc('\n', file);
			std::fclose(file);
		}
	}
#endif
};

inline bool TryPoseSines(__m128 angles, __m128 &sine)
{
	const __m128 index = _mm_mul_ps(angles, _mm_set1_ps(float(SIN_TABLE_SIZE) / (2.0f * WWMATH_PI)));
	const __m128 valid = _mm_and_ps(_mm_cmpge_ps(index, _mm_setzero_ps()),
		_mm_cmplt_ps(index, _mm_set1_ps(float(SIN_TABLE_SIZE - 1))));
	if (_mm_movemask_ps(valid) != 15) return false;
	const __m128i integer = _mm_cvttps_epi32(index);
	const __m128 fraction = _mm_sub_ps(index, _mm_cvtepi32_ps(integer));
	// Read exactly two adjacent table entries for each of the four angles.
	int offsets[4];
	memcpy(offsets, &integer, sizeof(offsets));
	const auto load = [&](int lane) {
		return _mm_loadl_epi64(reinterpret_cast<const __m128i *>(_FastSinTable + offsets[lane]));
	};
	const __m128 lo = _mm_castsi128_ps(_mm_unpacklo_epi64(load(0), load(1)));
	const __m128 hi = _mm_castsi128_ps(_mm_unpacklo_epi64(load(2), load(3)));
	const __m128 left = _mm_shuffle_ps(lo, hi, _MM_SHUFFLE(2,0,2,0));
	const __m128 right = _mm_shuffle_ps(lo, hi, _MM_SHUFFLE(3,1,3,1));
	sine = _mm_add_ps(_mm_mul_ps(_mm_sub_ps(_mm_set1_ps(1.0f), fraction), left),
		_mm_mul_ps(fraction, right));
	return true;
}

// Four weights for two adjacent bones, ordered beta0, beta1, alpha0, alpha1.
// Keep mixed pairs on the ordinary path. Linear arcs have no stored angle.
inline bool TryPosePair(const RawFrameKey *a, const RawFrameKey *b, const RawRotationArc *arc,
	float ratio, __m128 &first, __m128 &second)
{
	if (arc[0].Linear != arc[1].Linear) return false;
	const __m128 t = _mm_set1_ps(ratio);
	__m128 weights;
	if (arc[0].Linear) {
		weights = _mm_movelh_ps(_mm_sub_ps(_mm_set1_ps(1.0f), t), t);
	} else {
		const __m128 theta = _mm_setr_ps(arc[0].Theta, arc[1].Theta, arc[0].Theta, arc[1].Theta);
		const __m128 scaled = _mm_mul_ps(t, theta);
		const __m128 angles = _mm_movelh_ps(_mm_sub_ps(theta, scaled), scaled);
		__m128 sine;
		if (!TryPoseSines(angles, sine)) return false;
		weights = _mm_mul_ps(sine, _mm_setr_ps(arc[0].InverseSine, arc[1].InverseSine,
			arc[0].InverseSine, arc[1].InverseSine));
	}
	const __m128i flips = _mm_slli_epi32(_mm_setr_epi32(0, 0, arc[0].Flip, arc[1].Flip), 31);
	weights = _mm_xor_ps(weights, _mm_castsi128_ps(flips));
	first = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(weights, weights, 0x00), _mm_loadu_ps(&a[0].Orientation.X)),
		_mm_mul_ps(_mm_shuffle_ps(weights, weights, 0xaa), _mm_loadu_ps(&b[0].Orientation.X)));
	second = _mm_add_ps(_mm_mul_ps(_mm_shuffle_ps(weights, weights, 0x55), _mm_loadu_ps(&a[1].Orientation.X)),
		_mm_mul_ps(_mm_shuffle_ps(weights, weights, 0xff), _mm_loadu_ps(&b[1].Orientation.X)));
	return true;
}

// With two spherical arcs, keep a copy of each in the low pair. Usually
// 0/2 and 1/3 can share an angle. When both live arcs have the same
// parity, pair 0/3 and 1/2 instead. A lone spherical arc fills all lanes.
inline bool MirrorPoseAngles(int linear)
{
	return linear == 5 || linear == 10;
}

// Fractional poses can share an interval even when their exact phase differs.
// Keep the two endpoints transposed through interpolation and matrix assembly.
// Translation, visibility and hierarchy publication stay on the live path.
inline bool PackedRotationInterval::Prepare(const RawFrameKey *a, const RawFrameKey *b, const RawRotationArc *arcs)
{
	// Linear arcs have no initialized angle. Duplicate an active spherical
	// lane into ignored positions to avoid introducing new FP exceptions.
	int active = -1;
	for (int j = 0; j < 4; ++j) {
		if (!arcs[j].Linear) {
			const unsigned angle = std::bit_cast<unsigned>(arcs[j].Theta);
			const unsigned inverse = std::bit_cast<unsigned>(arcs[j].InverseSine);
			if (angle < 0x00800000u || angle > 0x40000000u ||
				inverse < 0x00800000u || inverse > 0x49800000u) return false;
			active = j;
		}
		A[j] = _mm_loadu_ps(&a[j].Orientation.X);
		B[j] = _mm_loadu_ps(&b[j].Orientation.X);
		const auto ordinary = [](__m128 q) {
			const __m128i v = _mm_and_si128(_mm_castps_si128(q), _mm_set1_epi32(0x7fffffff));
			const auto tiny = _mm_and_si128(_mm_cmpgt_epi32(v, _mm_setzero_si128()),
				_mm_cmplt_epi32(v, _mm_set1_epi32(0x00800000)));
			return !_mm_movemask_epi8(_mm_or_si128(tiny, _mm_cmpgt_epi32(v, _mm_set1_epi32(0x40000000))));
		};
		if (!ordinary(A[j]) || !ordinary(B[j])) return false;
	}
	_MM_TRANSPOSE4_PS(A[0], A[1], A[2], A[3]);
	_MM_TRANSPOSE4_PS(B[0], B[1], B[2], B[3]);
	Linear = _mm_castsi128_ps(_mm_setr_epi32(-int(arcs[0].Linear), -int(arcs[1].Linear),
		-int(arcs[2].Linear), -int(arcs[3].Linear)));
	Flip = _mm_castsi128_ps(_mm_slli_epi32(_mm_setr_epi32(arcs[0].Flip, arcs[1].Flip,
		arcs[2].Flip, arcs[3].Flip), 31));
	if (active >= 0) {
		const int partner = MirrorPoseAngles(_mm_movemask_ps(Linear)) ? 3 : 2;
		const auto lane = [&](int j) -> const RawRotationArc & {
			if (!arcs[j].Linear) return arcs[j];
			const int other = j ^ partner;
			return arcs[arcs[other].Linear ? active : other];
		};
		Theta = _mm_setr_ps(lane(0).Theta, lane(1).Theta, lane(2).Theta, lane(3).Theta);
		Inverse = _mm_setr_ps(lane(0).InverseSine, lane(1).InverseSine,
			lane(2).InverseSine, lane(3).InverseSine);
	}
	return true;
}

template<bool KeepColumns>
inline bool PackedRotationInterval::Sample(float ratio, RawPoseSample *out, __m128 *columns) const
{
	const int linear = _mm_movemask_ps(Linear);
	const __m128 t = _mm_set1_ps(ratio);
	__m128 alpha, beta;
	if (linear == 15) {
		alpha = t;
		beta = _mm_sub_ps(_mm_set1_ps(1.0f), t);
	} else {
		const __m128 scaled = _mm_mul_ps(t, Theta);
		const __m128 remaining = _mm_sub_ps(Theta, scaled);
		if (linear & (linear - 1)) {
			// At least two linear lanes. Prepare duplicated every spherical
			// angle into the low pair, so one lookup covers both weights.
			__m128 sine;
			if (!TryPoseSines(_mm_movelh_ps(remaining, scaled), sine)) return false;
			const __m128 weights = _mm_mul_ps(sine, _mm_movelh_ps(Inverse, Inverse));
			if (MirrorPoseAngles(linear)) {
				beta = _mm_shuffle_ps(weights, weights, _MM_SHUFFLE(0,1,1,0));
				alpha = _mm_shuffle_ps(weights, weights, _MM_SHUFFLE(2,3,3,2));
			} else {
				beta = _mm_movelh_ps(weights, weights);
				alpha = _mm_movehl_ps(weights, weights);
			}
		} else {
			if (!TryPoseSines(remaining, beta) || !TryPoseSines(scaled, alpha)) return false;
			alpha = _mm_mul_ps(alpha, Inverse);
			beta = _mm_mul_ps(beta, Inverse);
		}
		if (linear) {
			const __m128 complement = _mm_sub_ps(_mm_set1_ps(1.0f), t);
			alpha = _mm_or_ps(_mm_and_ps(Linear, t), _mm_andnot_ps(Linear, alpha));
			beta = _mm_or_ps(_mm_and_ps(Linear, complement), _mm_andnot_ps(Linear, beta));
		}
	}
	alpha = _mm_xor_ps(alpha, Flip);
	const auto column = [&](int k) {
		return _mm_add_ps(_mm_mul_ps(beta, A[k]), _mm_mul_ps(alpha, B[k]));
	};
	// PoseIntervalStream only publishes groups for standard MXCSR.
	const auto x = column(0), y = column(1), z = column(2), w = column(3);
	if constexpr (KeepColumns) {
		columns[0] = x;
		columns[1] = y;
		columns[2] = z;
		columns[3] = w;
	}
	return BuildPoseColumns<true>(x, y, z, w, out);
}

// Promotion must reconstruct the entire originally published extent, even
// when a prefix ends inside a group. A normal hit performs no FP arithmetic.
inline void PoseColumns::Expand(int count, RawPoseSample *out) const
{
	const unsigned status = _mm_getcsr();
	int i = 1;
	for (; i + 3 < count; i += 4) {
		const auto &q = Rotation[i / 4];
		// These exact four columns passed the same range test before publication.
		BuildPoseColumns<true>(q[0], q[1], q[2], q[3], out + i);
		for (int j = i; j < i + 4; ++j) {
			const unsigned channel = Channels[j] & 127;
			if (channel) out[j].Translation = Translations[channel - 1];
			else out[j].Translation.Set(0.0f, 0.0f, 0.0f);
			out[j].Visible = (Channels[j] & 128) != 0;
		}
	}
	for (int tail = 0; i < count; ++i, ++tail) out[i] = Tail[tail];
	_mm_setcsr(status);
}

// A native title can supply a checked eight-bone rotation kernel. Its
// output belongs to this unpublished pose slot, never to the live tree.
using WidePoseSampler = bool (*)(const PackedRotationInterval *, int, float, RawPoseSample *);

// Raw clips commonly translate just a few bones. Keep those endpoints,
// the stepped visibility bits and the ungrouped rotation tail with the
// transposed keys. A hit needs no pointers into the two decoded frames.
struct PackedPoseInterval
{
	static constexpr unsigned MaxTranslations = 32;
	struct Translation { Vector3 A, B; };
	struct Rotation { Quaternion A, B; };
	int Count;
	unsigned Mixed;
	unsigned char Channels[64]; // high bit visible, low bits 1-based translation
	Rotation Tail[3];
	// A 64-pivot clip excludes the root and has at most 15 complete groups.
	PackedRotationInterval Groups[15];
	Translation Translations[MaxTranslations];

	void RecordChannels(int count, const RawFrameKey *a, const RawFrameKey *b)
	{
		Count = 0;
		const auto finiteTranslation = [](const Vector3 &v) {
			return (std::bit_cast<unsigned>(v.X) & 0x7fffffffu) < 0x7f800000u &&
				(std::bit_cast<unsigned>(v.Y) & 0x7fffffffu) < 0x7f800000u &&
				(std::bit_cast<unsigned>(v.Z) & 0x7fffffffu) < 0x7f800000u;
		};
		unsigned used = 0;
		for (int i = 1; i < count; ++i) {
			unsigned channel = 0;
			if (a[i].Translated) {
				if (used == MaxTranslations || !finiteTranslation(a[i].Translation) ||
					!finiteTranslation(b[i].Translation)) return;
				Translations[used] = {a[i].Translation, b[i].Translation};
				channel = ++used;
			} else {
				// DecodeRawKey emits positive zero on all absent axes.
				const auto &t = a[i].Translation;
				if (std::bit_cast<unsigned>(t.X) | std::bit_cast<unsigned>(t.Y) |
					std::bit_cast<unsigned>(t.Z)) return;
			}
			Channels[i] = static_cast<unsigned char>(channel | (a[i].Visible ? 128 : 0));
		}
		const int tail = 1 + ((count - 1) & ~3);
		for (int i = tail; i < count; ++i) {
			// Keep exceptional scalar payloads in the original expression.
			const auto bounded = [](const Quaternion &q) {
				const auto bits = _mm_and_si128(_mm_castps_si128(_mm_loadu_ps(&q.X)), _mm_set1_epi32(0x7fffffff));
				return !_mm_movemask_epi8(_mm_cmpgt_epi32(bits, _mm_set1_epi32(0x40000000)));
			};
			if (!bounded(a[i].Orientation) || !bounded(b[i].Orientation)) return;
			Tail[i - tail] = {a[i].Orientation, b[i].Orientation};
		}
		Count = count;
	}

	void WriteChannel(int i, float ratio, RawPoseSample &sample) const
	{
		const unsigned channel = Channels[i] & 127;
		if (channel) {
			const auto &t = Translations[channel - 1];
			Vector3::Lerp(t.A, t.B, ratio, &sample.Translation);
		} else sample.Translation.Set(0.0f, 0.0f, 0.0f);
		sample.Visible = (Channels[i] & 128) != 0;
	}

	template<bool KeepColumns = false>
	bool Sample(float ratio, const RawRotationArc *arcs, RawPoseSample *out,
		WidePoseSampler wide, int &wideBones, PoseColumns *columns = nullptr) const
	{
		int i = 1;
		// A declined prefix is overwritten from bone one. The ordinary
		// four-bone groups and final scalar tail retain their boundaries.
		const int blocks = (Count - 1) / 8;
		if constexpr (KeepColumns) {
			if (!columns || wide) return false;
			std::memcpy(columns->Channels + 1, Channels + 1, (Count - 1) & ~3);
		}
		if (wide && blocks && wide(Groups, blocks, ratio, out + 1)) {
			wideBones = blocks * 8;
			for (; i <= wideBones; ++i) WriteChannel(i, ratio, out[i]);
		}
		for (; i + 3 < Count; i += 4) {
			if (!Groups[i / 4].Sample<KeepColumns>(ratio, out + i,
				KeepColumns ? columns->Rotation[i / 4] : nullptr)) return false;
			for (int j = i; j < i + 4; ++j) {
				WriteChannel(j, ratio, out[j]);
				if constexpr (KeepColumns) {
					const unsigned channel = Channels[j] & 127;
					if (channel) columns->Translations[channel - 1] = out[j].Translation;
				}
			}
		}
		const int tail = i;
		for (; i < Count; ++i) {
			WriteChannel(i, ratio, out[i]);
			Quaternion rotation;
			const auto &q = Tail[i - tail];
			arcs[i].Sample(rotation, q.A, q.B, ratio);
			::Build_Matrix3D(rotation, out[i].Rotation);
			if constexpr (KeepColumns) columns->Tail[i - tail] = out[i];
		}
		return true;
	}
};

struct PoseIntervalStream
{
	// Match the four-way rotation-arc working set. Capacity is independent
	// of the number of live clips; allocation failure retains ordinary keys.
	using Cache = RawPoseCache<PackedPoseInterval, 256, 1>;
	Cache Intervals;
	unsigned long long Queries = 0, Hits = 0, Groups = 0, Mixed = 0, Declined = 0;
	unsigned long long Direct = 0, WideBones = 0;
	unsigned long long ColumnWrites = 0, ColumnBones = 0, ColumnPromotions = 0, ColumnPrefixes = 0;
	const bool Trace = [] {
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		return dir && *dir;
	}();

	static void *operator new(size_t bytes, const std::nothrow_t &) noexcept { return std::malloc(bytes); }
	static void operator delete(void *p) noexcept { std::free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }

	static PoseIntervalStream *Current()
	{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		if (!rts::performance::UseNativeDefaults()) return nullptr;
		static const bool enabled = rts::performance::IsOne(rts::performance::Option("RTS_POSE_PACK"));
		if (enabled) {
			static_assert(sizeof(PoseIntervalStream) <= 4 * 1024 * 1024);
			static thread_local std::unique_ptr<PoseIntervalStream> storage(new (std::nothrow) PoseIntervalStream);
			return storage.get();
		}
#endif
		return nullptr;
	}

	static bool Eligible(unsigned long long id, unsigned mode, int count, float ratio)
	{
		const unsigned bits = std::bit_cast<unsigned>(ratio);
		return id && mode == _MM_MASK_MASK && count >= 5 && count <= 64 &&
			bits >= 0x00800000u && bits < 0x3f800000u;
	}

	bool TrySample(const RawAnimationStream &stream, unsigned long long id, unsigned mode, int count,
		int first, int second, float ratio, RawPoseSample *out, WidePoseSampler wide = nullptr,
		PoseColumns *columns = nullptr)
	{
		if (!Eligible(id, mode, count, ratio)) return false;
		const unsigned x = static_cast<unsigned>(first), y = static_cast<unsigned>(second);
		const unsigned hash = static_cast<unsigned>(id) * 37u + x;
		const auto *interval = Intervals.Peek(hash, {id, mode, x, y, count});
		// A prefix can end in a different scalar tail. It may reuse the
		// groups via Find but not these saved channels and tail.
		if (!interval || interval->Count != count) return false;
		// Preserve arc preparation and its FP effects on a cold arc entry.
		// Hits on the ordinary cache never advance its replacement cursor.
		const auto *arcs = stream.Arcs.Peek(hash, {id, mode, x, y, count});
		int wideBones = 0;
		if (!arcs) return false;
		if (columns) {
			if (wide || !interval->Sample<true>(ratio, arcs, out, nullptr, wideBones, columns)) return false;
			if (Trace) {
				++ColumnWrites;
				ColumnBones += (count - 1) & ~3;
			}
		} else if (!interval->Sample(ratio, arcs, out, wide, wideBones)) return false;
		if (Trace) {
			++Queries;
			++Hits;
			++Direct;
			WideBones += wideBones;
			Groups += (count - 1) / 4;
			Mixed += interval->Mixed;
		}
		return true;
	}

	const PackedRotationInterval *Find(unsigned long long id, unsigned mode, int count, int first, int second,
		float ratio, const RawFrameKey *a, const RawFrameKey *b, const RawRotationArc *arcs)
	{
		if (Trace) ++Queries;
		if (!Eligible(id, mode, count, ratio)) return nullptr;
		const Cache::Tag key = {id, mode, static_cast<unsigned>(first), static_cast<unsigned>(second), count};
		const auto slot = Intervals.Lookup(static_cast<unsigned>(id) * 37u + key.First, key);
		auto &interval = *slot.Bones;
		if (!slot.Publish) {
			if (Trace) ++Hits;
			return interval.Groups;
		}
		interval.Mixed = 0;
		for (int i = 1; i + 3 < count; i += 4) {
			auto &group = interval.Groups[i / 4];
			if (!group.Prepare(a + i, b + i, arcs + i)) return nullptr;
			const int mask = _mm_movemask_ps(group.Linear);
			if (mask && mask != 15) ++interval.Mixed;
		}
		interval.RecordChannels(count, a, b);
		*slot.Publish = key;
		return interval.Groups;
	}

#if defined(_WIN64)
	~PoseIntervalStream()
	{
		if (!Trace || !Queries) return;
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!dir || !*dir) return;
		static std::atomic<unsigned> ordinal{0};
		char path[1024];
		const auto serial = ++ordinal;
		const int n = _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\pose-pack-%d-%u.csv", dir, _getpid(), serial);
		if (n <= 0 || static_cast<size_t>(n) >= sizeof(path)) return;
		if (FILE *file = std::fopen(path, "wx")) {
			std::fprintf(file, "queries,hits,groups,mixed_groups,declined_groups,direct_hits,wide_bones\n"
				"%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
				Queries, Hits, Groups, Mixed, Declined, Direct, WideBones);
			std::fclose(file);
		}
		if (!PoseColumnsEnabled()) return;
		const int m = _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\pose-columns-%d-%u.csv",
			dir, _getpid(), serial);
		if (m <= 0 || static_cast<size_t>(m) >= sizeof(path)) return;
		if (FILE *file = std::fopen(path, "wx")) {
			std::fprintf(file, "writes,grouped_bones,promotions,prefix_promotions\n%llu,%llu,%llu,%llu\n",
				ColumnWrites, ColumnBones, ColumnPromotions, ColumnPrefixes);
			std::fclose(file);
		}
	}
#endif
};

// Endpoints and the final one to three bones stay on the scalar path.
// No tree data, root, scale or capture control enters the local sample.
inline int SamplePackedKeys(const RawFrameKey *a, const RawFrameKey *b,
	const RawRotationArc *arcs, float ratio, int count, RawPoseSample *out,
	PoseIntervalStream *pack = nullptr, const PackedRotationInterval *groups = nullptr)
{
	auto *lanes = PoseLaneCounters::Current();
	const auto interpolate = [&](int i, __m128 &first, __m128 &second) {
		if (lanes) {
			++lanes->Pairs;
			if (TryPosePair(a+i, b+i, arcs+i, ratio, first, second)) {
				if (arcs[i].Linear) ++lanes->Linear;
				else ++lanes->Spherical;
				return;
			}
		}
		first = InterpolatePoseKey(a[i], b[i], arcs[i], ratio);
		second = InterpolatePoseKey(a[i+1], b[i+1], arcs[i+1], ratio);
	};
	int i = 1;
	for (; i + 3 < count; i += 4) {
		if (groups && groups[i / 4].Sample(ratio, out + i)) {
			if (pack && pack->Trace) {
				++pack->Groups;
				const int mask = _mm_movemask_ps(groups[i / 4].Linear);
				if (mask && mask != 15) ++pack->Mixed;
			}
		} else {
			if (pack && pack->Trace) ++pack->Declined;
			__m128 q0, q1, q2, q3;
			interpolate(i, q0, q1);
			interpolate(i+2, q2, q3);
			if (!BuildPoseRotations(q0, q1, q2, q3, out + i)) break;
		}
		for (int j = i; j < i + 4; ++j) {
			if (a[j].Translated)
				Vector3::Lerp(a[j].Translation, b[j].Translation, ratio, &out[j].Translation);
			else out[j].Translation = a[j].Translation;
			out[j].Visible = a[j].Visible;
		}
	}
	return i;
}

// Only local interpolation can be prepared ahead. The original cache
// lookup, source version, clocks and all world/visibility writes stay live.
struct RawPoseReader
{
	static inline thread_local RawPoseReader *Active = nullptr;
	virtual bool Read(unsigned long long id, unsigned mode, int count, float frame,
		bool grouped, RawPoseSample *out) = 0;
};

inline void InterpolateRawKeys(const RawFrameKey *a, const RawFrameKey *b,
	const RawRotationArc *arcs, float ratio, int count, RawPoseSample *out,
	bool packed, PoseIntervalStream *pack, const PackedRotationInterval *groups)
{
	const int start = packed && arcs ? SamplePackedKeys(a, b, arcs, ratio, count, out, pack, groups) : 1;
	for (int i = start; i < count; ++i) {
		RawPoseSample &sample = out[i];
		if (ratio == 0.0f || !a[i].Translated) sample.Translation = a[i].Translation;
		else Vector3::Lerp(a[i].Translation, b[i].Translation, ratio, &sample.Translation);
		Quaternion rotation;
		if (ratio == 0.0f) rotation = a[i].Orientation;
		else if (ratio == 1.0f) rotation = b[i].Orientation;
		else arcs[i].Sample(rotation, a[i].Orientation, b[i].Orientation, ratio);
		::Build_Matrix3D(rotation, sample.Rotation);
		sample.Visible = a[i].Visible;
	}
}

// True only when an independent reader supplied the complete sample.
template<class Node>
bool SampleRawKeys(const Node *nodes, unsigned long long id, unsigned mode, int count,
	int frames, float frame, RawPoseSample *out, RawAnimationStream *stream = nullptr,
	bool packed = false, WidePoseSampler wide = nullptr, PoseColumns *columns = nullptr,
	PoseScratch *scratch = nullptr, unsigned char *extent = nullptr)
{
	const int first = SelectRawAnimationFrame0(frame);
	const int second = first + 1 < frames ? first + 1 : 0;
	const float ratio = frame - static_cast<float>(first);
	auto *pack = packed && stream && count >= 5 && ratio != 0.0f && ratio != 1.0f ?
		PoseIntervalStream::Current() : nullptr;
	// An active page owns the original sample/consume boundary.
	if (pack && !RawPoseReader::Active) {
		if (columns && scratch && extent && !wide && count >= 9) {
			if (pack->TrySample(*stream, id, mode, count, first, second, ratio, scratch->Bones, nullptr, columns)) {
				*extent = static_cast<unsigned char>(count);
				return false;
			}
			// A declined group has touched only scratch and the unpublished
			// columns. Rebuild the full ordinary slot from the original keys.
		} else if (pack->TrySample(*stream, id, mode, count, first, second, ratio, out, wide)) return false;
	}
	const RawFrameKey *a, *b;
	if (stream) stream->ReadPair(nodes, id, count, first, ratio == 0.0f ? first : second, a, b);
	else {
		a = ReadRawFrame(nodes, id, count, first, nullptr);
		b = ratio == 0.0f ? a : ReadRawFrame(nodes, id, count, second, a);
	}
	const RawRotationArc *arcs = nullptr;
	if (ratio != 0.0f && ratio != 1.0f) {
		arcs = stream ? PrepareRawArcs(stream->Arcs, id, mode, count, first, second, a, b) :
			RawIntervalArcs(id, mode, count, first, second, a, b);
	}
	const auto *groups = pack ? pack->Find(id, mode, count, first, second, ratio, a, b, arcs) : nullptr;
	if (RawPoseReader::Active && stream && packed && arcs &&
		RawPoseReader::Active->Read(id, mode, count, frame, groups != nullptr, out)) return true;
	InterpolateRawKeys(a, b, arcs, ratio, count, out, packed, pack, groups);
	return false;
}

// Only the local results of pure raw channel reads are reusable. The root,
// base transforms, scale, capture controls and parent chain belong to the
// caller and must be evaluated for each tree, even on a cache hit.
template<class Clip, class Node = void>
const RawPoseSample *SampleRawPose(Clip &clip, const RawPoseSource &source, int count, float frame,
	const Node *nodes = nullptr, int frames = 0, WidePoseSampler wide = nullptr, PoseScratch *scratch = nullptr)
{
	const unsigned long long id = source.Id();
	if (!id || count <= 1 || count > 64) return nullptr;
	const unsigned mode = _mm_getcsr() & ~_MM_EXCEPT_MASK;
	if ((mode & _MM_MASK_MASK) != _MM_MASK_MASK) return nullptr;

	unsigned phase;
	static_assert(sizeof(phase) == sizeof(frame), "Expected a binary32 frame");
	memcpy(&phase, &frame, sizeof(phase));
	const unsigned mixed = (phase ^ (phase >> 16)) * 0x9e3779b9u;
	if constexpr (!std::is_void<Node>::value) {
		auto *stream = nodes ? RawAnimationStream::Current() : nullptr;
		if (stream && frame >= 0.0f && frame < static_cast<float>(frames)) {
			const RawAnimationStream::PosePages::Tag key = {id, mode, phase, 0, count};
			unsigned index = 0;
			auto *columns = stream->Columns.get();
			auto *hot = stream->Hot.get();
			auto slot = stream->Poses.Lookup(static_cast<unsigned>(id) ^ (mixed >> 25), key, nullptr,
				columns || hot ? &index : nullptr);
			// A short prefix of a long entry still lives in the full slot.
			// Column promotion likewise expands the entire published extent.
			const bool compact = hot && (slot.Publish ? count : stream->Poses.PublishedCount(index)) <= HotPosePages::Width;
			if (compact) slot.Bones = hot->Slots[index];
			if (auto *lanes = PoseLaneCounters::Current()) {
				++lanes->Queries;
				if (!slot.Publish) ++lanes->Hits;
				if (compact) {
					++lanes->HotQueries;
					if (!slot.Publish) ++lanes->HotHits;
				}
			}
			if (slot.Publish) {
				// Any replacement, including a larger prefix or an ordinary
				// reader result, retires the previous compressed payload.
				unsigned char extent = 0;
				if (SampleRawKeys(nodes, id, mode, count, frames, frame, slot.Bones, stream,
					PackedPoseKeysEnabled(), wide, columns && scratch ? &columns->Slots[index] : nullptr,
					scratch, &extent)) source.WithdrawOffsets();
				if (columns) columns->Counts[index] = extent;
				*slot.Publish = key;
				if (extent) return scratch->Bones;
			} else if (columns && columns->Counts[index]) {
				const int original = columns->Counts[index];
				columns->Slots[index].Expand(original, slot.Bones);
				columns->Counts[index] = 0;
				if (auto *pack = PoseIntervalStream::Current(); pack && pack->Trace) {
					++pack->ColumnPromotions;
					if (original != count) ++pack->ColumnPrefixes;
				}
			}
			return slot.Bones;
		}
	}
	// Original fixed storage also handles failed stream allocation.
	static thread_local RawPoseCache<RawPoseSample> entries;
	const RawPoseCache<RawPoseSample>::Tag key = {id, mode, phase, 0, count};
	const auto entry = entries.Lookup(static_cast<unsigned>(id) ^ (mixed >> 28), key);
	if (!entry.Publish) return entry.Bones;

	bool sampled = false;
	if constexpr (!std::is_void<Node>::value) {
		if (nodes && frame >= 0.0f && frame < static_cast<float>(frames)) {
			SampleRawKeys(nodes, id, mode, count, frames, frame, entry.Bones, nullptr, PackedPoseKeysEnabled());
			sampled = true;
		}
	}
	if (!sampled) {
		for (int i = 1; i < count; ++i) {
			RawPoseSample &bone = entry.Bones[i];
			clip.Get_Translation(bone.Translation, i, frame);
			Quaternion q;
			clip.Get_Orientation(q, i, frame);
			::Build_Matrix3D(q, bone.Rotation);
			bone.Visible = clip.Get_Visibility(i, frame);
		}
	}
	*entry.Publish = key;
	return entry.Bones;
}

// Spell out the three independent row products so the compiler can
// schedule them together. Load each right operand before the first
// store, including when the destination aliases one of those operands.
struct PoseMatrixRows
{
	__m128 X, Y, Z;

	WWINLINE explicit PoseMatrixRows(const Matrix3D &m) :
		X(_mm_loadu_ps(&m[0].X)), Y(_mm_loadu_ps(&m[1].X)), Z(_mm_loadu_ps(&m[2].X))
	{
		static_assert(sizeof(Vector4) == 4 * sizeof(float), "Expected packed XYZW rows");
	}

	WWINLINE __m128 Product(__m128 row) const
	{
		const __m128 x = _mm_shuffle_ps(row, row, _MM_SHUFFLE(0,0,0,0));
		const __m128 y = _mm_shuffle_ps(row, row, _MM_SHUFFLE(1,1,1,1));
		const __m128 z = _mm_shuffle_ps(row, row, _MM_SHUFFLE(2,2,2,2));
		const __m128 xy = _mm_add_ps(_mm_mul_ps(x, X), _mm_mul_ps(y, Y));
		return _mm_add_ps(xy, _mm_mul_ps(z, Z));
	}

	WWINLINE void Multiply(const Vector4 &left, Vector4 &out) const
	{
		const __m128 row = _mm_loadu_ps(&left.X);
		const __m128 product = Product(row);
		// A descendant can immediately load the whole row. Complete W in
		// registers so there is no overlapping scalar store to forward.
		const __m128 wzyx = _mm_shuffle_ps(product, product, _MM_SHUFFLE(0,1,2,3));
		const __m128 result = _mm_add_ss(wzyx, _mm_shuffle_ps(row, row, _MM_SHUFFLE(3,3,3,3)));
		_mm_storeu_ps(&out.X, _mm_shuffle_ps(result, result, _MM_SHUFFLE(0,1,2,3)));
	}

	template<bool SharedOffset>
	WWINLINE void Apply(const Vector4 &parent, const PoseMatrixRows &rotation, __m128 translation, Vector4 &out) const
	{
		const __m128 row = Product(_mm_loadu_ps(&parent.X));
		const __m128 terms = _mm_mul_ps(row, translation);
		__m128 position, wzyx;
		if constexpr (SharedOffset) {
			// Translate and postMul use the same ordered three-term dot.
			// Reuse the fourth rotation lane, retaining both additions to
			// the position (including a possibly negative zero). The W lane
			// of terms is row.W * 1, exact under the checked FP controls.
			const __m128 offset = _mm_shuffle_ps(terms, terms, _MM_SHUFFLE(3,3,3,3));
			const __m128 rotated = rotation.Product(row);
			wzyx = _mm_shuffle_ps(rotated, rotated, _MM_SHUFFLE(0,1,2,3));
			position = _mm_add_ss(_mm_add_ss(offset, _mm_set_ss(parent.W)), wzyx);
		} else {
			const __m128 xy = _mm_add_ss(terms, _mm_shuffle_ps(terms, terms, _MM_SHUFFLE(1,1,1,1)));
			const __m128 xyz = _mm_add_ss(xy, _mm_movehl_ps(terms, terms));
			const __m128 offset = _mm_shuffle_ps(row, row, _MM_SHUFFLE(3,3,3,3));
			position = _mm_add_ss(_mm_add_ss(offset, _mm_set_ss(parent.W)), xyz);
			const __m128 rotated = rotation.Product(row);
			wzyx = _mm_shuffle_ps(rotated, rotated, _MM_SHUFFLE(0,1,2,3));
		}
		const __m128 result = _mm_move_ss(wzyx, _mm_add_ss(position, wzyx));
		_mm_storeu_ps(&out.X, _mm_shuffle_ps(result, result, _MM_SHUFFLE(0,1,2,3)));
	}
};

inline void MultiplyPose(const Matrix3D &left, const Matrix3D &right, Matrix3D &out)
{
	const PoseMatrixRows rows(right);
	rows.Multiply(left[0], out[0]);
	rows.Multiply(left[1], out[1]);
	rows.Multiply(left[2], out[2]);
}

// Evaluate just the fourth column of MultiplyPose. Each lane is one
// output row. The fourth repeats row two, including its FP operations.
// Always start from the live parent, never add a delta to rounded output.
inline bool TryBaseTranslation(const Matrix3D &parent, const Matrix3D &base, Matrix3D &out)
{
	__m128 x = _mm_loadu_ps(&parent[0].X);
	__m128 y = _mm_loadu_ps(&parent[1].X);
	__m128 z = _mm_loadu_ps(&parent[2].X);
	__m128 w = z;
	_MM_TRANSPOSE4_PS(x, y, z, w);
	const auto xy = _mm_add_ps(_mm_mul_ps(x, _mm_set1_ps(base[0].W)),
		_mm_mul_ps(y, _mm_set1_ps(base[1].W)));
	const auto xyz = _mm_add_ps(xy, _mm_mul_ps(z, _mm_set1_ps(base[2].W)));
	const auto position = _mm_add_ps(xyz, w);
	// Keep NaN payload selection on the exact original instruction path.
	const auto exponent = _mm_set1_epi32(0x7f800000);
	const auto bits = _mm_and_si128(_mm_castps_si128(position), exponent);
	if (_mm_movemask_epi8(_mm_cmpeq_epi32(bits, exponent))) return false;
	_mm_store_ss(&out[0].W, position);
	_mm_store_ss(&out[1].W, _mm_shuffle_ps(position, position, _MM_SHUFFLE(1,1,1,1)));
	_mm_store_ss(&out[2].W, _mm_movehl_ps(position, position));
	return true;
}

template<class Pivot>
void ApplyTranslatedBase(Pivot *pivots, int count, const Matrix3D &root, unsigned long long reuseBasis)
{
	assert(count > 1 && count < 64);
	pivots[0].Transform = root;
	pivots[0].IsVisible = true;
	for (int i = 1; i < count; ++i) {
		auto &p = pivots[i];
		const auto &parent = p.Parent->Transform;
		// Capture_Update consumes a fresh base transform. Dirty controls
		// and their descendants likewise require every column.
		if (!(reuseBasis & (1ull << i)) || p.Is_Captured() ||
			!TryBaseTranslation(parent, p.BaseTransform, p.Transform))
			MultiplyPose(parent, p.BaseTransform, p.Transform);
		p.IsVisible = true;
		if (p.Is_Captured()) p.Capture_Update();
	}
}

inline bool SharedPoseRowsEnabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (!rts::performance::UseNativeDefaults()) return false;
	static const bool enabled = rts::performance::IsOne(std::getenv("RTS_POSE_ROWS"));
	return enabled;
#else
	return false;
#endif
}

inline bool CanSharePoseRows(float scale)
{
	// A positive normal multiplier takes positive zero to positive zero
	// without raising a flag. Keep unusual modes on the original path.
	const auto bits = std::bit_cast<unsigned>(scale);
	return bits >= 0x00800000u && bits < 0x7f800000u &&
		(_mm_getcsr() & ~_MM_EXCEPT_MASK) == _MM_MASK_MASK;
}

inline bool SharesRotationOffset(const RawPoseSample &sample)
{
	// All rotation builders store +0 in W. Check those bits too so this
	// remains safe for independent producers and distinguishes -0.
	const auto &t = sample.Translation;
	const auto &r = sample.Rotation;
	return !(std::bit_cast<unsigned>(t.X) | std::bit_cast<unsigned>(t.Y) | std::bit_cast<unsigned>(t.Z) |
		std::bit_cast<unsigned>(r[0].W) | std::bit_cast<unsigned>(r[1].W) | std::bit_cast<unsigned>(r[2].W));
}

template<bool SharedOffset = false>
inline void ApplySample(const Matrix3D &parent, const Matrix3D &base,
	const RawPoseSample &sample, float scale, Matrix3D &out)
{
	const Vector3 t = SharedOffset ? Vector3(0.0f, 0.0f, 0.0f) : sample.Translation * scale;
	const __m128 translation = _mm_setr_ps(t.X, t.Y, t.Z, 1.0f);
	const PoseMatrixRows rows(base), rotation(sample.Rotation);
	rows.Apply<SharedOffset>(parent[0], rotation, translation, out[0]);
	rows.Apply<SharedOffset>(parent[1], rotation, translation, out[1]);
	rows.Apply<SharedOffset>(parent[2], rotation, translation, out[2]);
}

enum class PoseOffsets { Separate, CheckSample, FromClip };

template<bool Partial, PoseOffsets Offsets, class Pivot>
void ApplyRawPoseRows(Pivot *pivots, int count, float scale, const RawPoseSample *samples, int sampled,
	unsigned long long changed, int first = 1, unsigned long long untranslated = 0)
{
	if constexpr (Offsets == PoseOffsets::FromClip) assert(sampled <= 64);
	if constexpr (Partial) changed &= AppliedTreePose::AllChildren;
	for (int i = first; i < count; ++i) {
		if constexpr (Partial) {
			if (count < 64) {
				// Visit only affected bones, in original parent-first order.
				// countr_zero(0ull) is 64, beyond every eligible hierarchy.
				i = std::countr_zero(changed);
				if (i >= count) break;
				changed &= changed - 1;
			}
		}
		Pivot &pivot = pivots[i];
		assert(pivot.Parent != nullptr);
		if (i < sampled) {
			bool share = false;
			if constexpr (Offsets == PoseOffsets::FromClip) {
				share = (untranslated & (1ull << i)) != 0;
				assert(!share || SharesRotationOffset(samples[i]));
			}
			if constexpr (Offsets == PoseOffsets::CheckSample) share = SharesRotationOffset(samples[i]);
			if (share)
				ApplySample<true>(pivot.Parent->Transform, pivot.BaseTransform, samples[i], scale, pivot.Transform);
			else
				ApplySample(pivot.Parent->Transform, pivot.BaseTransform, samples[i], scale, pivot.Transform);
			pivot.IsVisible = samples[i].Visible;
		} else {
			MultiplyPose(pivot.Parent->Transform, pivot.BaseTransform, pivot.Transform);
			// A partial base update has no samples. Unlike the tail of a
			// partial raw clip, the base pose always resets visibility.
			if constexpr (Partial) {
				if (!samples) pivot.IsVisible = true;
			}
		}
		if (pivot.Is_Captured()) {
			pivot.Capture_Update();
			pivot.IsVisible = true;
		}
	}
}

// As in HTreeClass::Anim_Update, the caller has already positioned pivot
// zero. Nonanimated pivots retain their visibility unless captured.
template<bool Partial = false, class Pivot>
void ApplyRawPose(Pivot *pivots, int count, float scale, const RawPoseSample *samples, int sampled,
	unsigned long long changed = AppliedTreePose::All, const RawPoseSource *source = nullptr)
{
	// Dispatch once per tree. All built-in rotation writers publish +0 in
	// W. The immutable clip proves which translations have those same bits
	// without testing six floats at each bone. Never infer this from a page
	// supplied by an independent reader, or for a sparse control update.
	if constexpr (!Partial) {
		if (source && sampled > 1 && sampled <= 64 && !RawPoseReader::Active) {
			const auto mask = source->Untranslated();
			if (mask && CanSharePoseRows(scale)) {
				ApplyRawPoseRows<false, PoseOffsets::FromClip>(pivots, count, scale, samples, sampled, changed, 1, mask);
				return;
			}
		}
	}
	if (sampled > 1 && SharedPoseRowsEnabled() && CanSharePoseRows(scale))
		ApplyRawPoseRows<Partial, PoseOffsets::CheckSample>(pivots, count, scale, samples, sampled, changed);
	else
		ApplyRawPoseRows<Partial, PoseOffsets::Separate>(pivots, count, scale, samples, sampled, changed);
}
}
}
