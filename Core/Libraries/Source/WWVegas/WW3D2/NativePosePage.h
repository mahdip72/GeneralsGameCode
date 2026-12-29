/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "NativeRawPose.h"
#include "Lib/JobSystem.h"
#include "Lib/PipelineExecutionPolicy.h"
#include <chrono>

namespace rts { namespace animation {

inline bool PosePageEnabled()
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	static const bool requested = rts::performance::IsOne(std::getenv("RTS_POSE_PAGE"));
	return requested && rts::performance::UseNativeDefaults() && PackedPoseKeysEnabled();
#else
	return false;
#endif
}

inline bool PivotPageEnabled()
{
	static const bool requested = rts::performance::IsOne(std::getenv("RTS_PIVOT_PAGE"));
	return requested && PosePageEnabled();
}

// The worker has only value copies. No motion, render object, tree, device,
// channel or pointers into the producer's live caches cross this boundary.
class PosePage
{
	using Id = unsigned long long;
	struct Interval {
		Id Source;
		int First, Second, Count;
		unsigned Controls;
		bool Grouped;
		RawFrameKey Left[64], Right[64];
		RawRotationArc Arcs[64];
		PackedRotationInterval Groups[15];
	};
	struct Request {
		Id Source;
		unsigned Phase, Index, Offset;
		int Count;
		float Ratio;
		unsigned Exceptions;
	};
	static constexpr unsigned MaxIntervals = 192, MaxRequests = 1024, MaxBones = 16384;
	Interval Intervals[MaxIntervals];
	Request Requests[MaxRequests];
	RawPoseSample Output[MaxBones];
	unsigned short Keys[2048], Pairs[512];
	unsigned Mode, PairCount;

	struct Palettes {
		static void *operator new(size_t n, const std::nothrow_t &) noexcept { return std::malloc(n); }
		static void operator delete(void *p) noexcept { std::free(p); }
		static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }
		struct Layout {
			Matrix3D Base[64];
			unsigned char Parent[64];
		};
		struct Item {
			Id Generation = 0, Previous;
			unsigned RequestSlot, Offset, Exceptions;
			float Scale;
			int Count;
			Matrix3D Root;
		};
		Layout Layouts[512];
		Item Items[512];
		Matrix3D World[MaxBones];
		unsigned short Order[512];
		bool Busy[512], Reserved[MaxIntervals];
		unsigned short LastInterval[512] = {};
		unsigned Trees, Used, Retained, Next, Reused;

		void Reset()
		{
			Trees = Used = Retained = Next = Reused = 0;
			memset(Busy, 0, sizeof(Busy));
			memset(Reserved, 0, sizeof(Reserved));
		}
	};
	std::unique_ptr<Palettes> Pivots;

	static unsigned Hash(Id id, unsigned phase)
	{
		return (unsigned(id) * 37u ^ ((phase ^ (phase >> 16)) * 0x9e3779b9u >> 12)) & 2047u;
	}

public:
	// The TLS owner may disappear while the scheduler still owns the job.
	// The last reference frees the page even on cancellation before execute.
	static void *operator new(size_t bytes, const std::nothrow_t &) noexcept { return std::malloc(bytes); }
	static void operator delete(void *p) noexcept { std::free(p); }
	static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }
	std::atomic<unsigned> References{1};
	void Release() { if (References.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this; }

	unsigned Size, Bones;
	bool Finished;
	bool HasPivots() const { return Pivots != nullptr; }
	unsigned TreeCount() const { return Pivots ? Pivots->Trees : 0; }
	unsigned WarmTrees() const { return Pivots ? Pivots->Retained : 0; }
	unsigned WarmIntervals() const { return Pivots ? Pivots->Reused : 0; }
	void Reset(unsigned mode)
	{
		if (!Pivots && PivotPageEnabled()) Pivots.reset(new(std::nothrow) Palettes);
		if (Pivots) Pivots->Reset();
		Mode = mode;
		PairCount = Size = Bones = 0;
		Finished = false;
		memset(Keys, 0, sizeof(Keys));
		memset(Pairs, 0, sizeof(Pairs));
	}

	bool Seed(const RawAnimationStream &stream, Id id, int frames, int count, float frame)
	{
		if (!id || count < 5 || count > 64 || Size == MaxRequests || Bones + count > MaxBones ||
			!(frame >= 0 && frame < float(frames))) return false;
		const unsigned phase = std::bit_cast<unsigned>(frame);
		auto &slot = Keys[Hash(id, phase)];
		if (slot) return false; // Duplicate or collision. Never displace a previous request.
		const int first = SelectRawAnimationFrame0(frame);
		const int second = first + 1 < frames ? first + 1 : 0;
		const float ratio = frame - float(first);
		if (!(ratio > 0 && ratio < 1)) return false;
		const unsigned hash = unsigned(id) * 37u;
		const unsigned bucket = (hash + unsigned(first)) & 511u;
		auto &pair = Pairs[bucket];
		// A nonzero clip generation guarantees immutable decoded keys. Reuse
		// the private copy only under identical endpoints and arithmetic mode.
		if (!pair && Pivots) {
			const unsigned old = Pivots->LastInterval[bucket];
			if (old && !Pivots->Reserved[old - 1]) {
				const auto &p = Intervals[old - 1];
				if (p.Source == id && p.First == first && p.Second == second &&
					p.Count >= count && p.Controls == Mode) {
					pair = static_cast<unsigned short>(old);
					Pivots->Reserved[old - 1] = true;
					++PairCount;
					++Pivots->Reused;
				}
			}
		}
		if (pair) {
			const auto &p = Intervals[pair - 1];
			if (p.Source != id || p.First != first || p.Second != second || p.Count < count) return false;
		} else {
			if (PairCount == MaxIntervals) return false;
			const unsigned x = unsigned(first), y = unsigned(second);
			const auto *a = stream.Keys.Peek(hash + x, {id, 0, x, 0, count});
			const auto *b = stream.Keys.Peek(hash + y, {id, 0, y, 0, count});
			const auto *arcs = stream.Arcs.Peek(hash + x, {id, Mode, x, y, count});
			if (!a || !b || !arcs) return false;
			const auto *pack = PoseIntervalStream::Current();
			const auto *interval = pack ? pack->Intervals.Peek(hash + x, {id, Mode, x, y, count}) : nullptr;
			const auto *groups = interval ? interval->Groups : nullptr;
			if (pack && Mode == _MM_MASK_MASK && !groups) return false;
			unsigned index = PairCount++;
			if (Pivots) {
				while (Pivots->Reserved[Pivots->Next]) ++Pivots->Next;
				index = Pivots->Next++;
				Pivots->Reserved[index] = true;
				Pivots->LastInterval[bucket] = static_cast<unsigned short>(index + 1);
			}
			auto &p = Intervals[index];
			p.Controls = Mode;
			p.Source = id;
			p.First = first;
			p.Second = second;
			p.Count = count;
			p.Grouped = groups != nullptr;
			for (int i = 1; i < count; ++i) {
				p.Left[i] = a[i];
				p.Right[i] = b[i];
			}
			memcpy(p.Arcs + 1, arcs + 1, (count - 1) * sizeof(*arcs));
			if (groups) memcpy(p.Groups, groups, ((count - 1) / 4) * sizeof(*groups));
			pair = static_cast<unsigned short>(index + 1);
		}
		Requests[Size] = {id, phase, unsigned(pair - 1), Bones, count, ratio, 0};
		Bones += count;
		slot = static_cast<unsigned short>(++Size);
		return true;
	}

	template<class Pivot>
	bool SeedPivots(Id id, float frame, int sampled, Id previous, Id layout,
		const Matrix3D &root, float scale, const Pivot *pivots, int count)
	{
		if (!Pivots || !layout || !previous || !pivots || sampled < 5 || count < sampled || count >= 64 ||
			Pivots->Used + count > MaxBones) return false;
		const unsigned phase = std::bit_cast<unsigned>(frame);
		const unsigned slot = Keys[Hash(id, phase)];
		if (!slot) return false;
		const auto &request = Requests[slot - 1];
		if (request.Source != id || request.Phase != phase || request.Count != sampled) return false;
		const unsigned key = unsigned(layout) & 511u;
		auto &p = *Pivots;
		if (p.Busy[key]) return false;
		auto &item = p.Items[key];
		if (item.Generation != layout || item.Count != count) {
			auto &shape = p.Layouts[key];
			item.Generation = 0;
			for (int i = 1; i < count; ++i) {
				const Pivot *parent = pivots[i].Parent;
				if (pivots[i].Is_Captured() || !parent || parent < pivots || parent >= pivots + i) return false;
				shape.Parent[i] = static_cast<unsigned char>(parent - pivots);
				shape.Base[i] = pivots[i].BaseTransform;
			}
			item.Generation = layout;
			item.Count = count;
		} else ++p.Retained;
		item.Previous = previous;
		item.RequestSlot = slot;
		item.Offset = p.Used;
		item.Root = root;
		item.Scale = scale;
		p.Order[p.Trees++] = static_cast<unsigned short>(key);
		p.Busy[key] = true;
		p.Used += count;
		return true;
	}

	void Run(JobContext *context = nullptr)
	{
		struct Restore { unsigned Saved; ~Restore() { _mm_setcsr(Saved); } } restore{_mm_getcsr()};
		for (unsigned i = 0; i < Size; ++i) {
			if (context && !(i & 31) && context->isCancellationRequested()) return;
			auto &item = Requests[i];
			const auto &p = Intervals[item.Index];
			_mm_setcsr(Mode);
			InterpolateRawKeys(p.Left, p.Right, p.Arcs, item.Ratio, item.Count,
				Output + item.Offset, true, nullptr, p.Grouped ? p.Groups : nullptr);
			item.Exceptions = _mm_getcsr() & _MM_EXCEPT_MASK;
		}
		if (Pivots) {
			auto &p = *Pivots;
			for (unsigned i = 0; i < p.Trees; ++i) {
				if (context && !(i & 31) && context->isCancellationRequested()) return;
				const unsigned key = p.Order[i];
				auto &item = p.Items[key];
				const auto &shape = p.Layouts[key];
				const auto &request = Requests[item.RequestSlot - 1];
				auto *world = p.World + item.Offset;
				world[0] = item.Root;
				_mm_setcsr(Mode);
				for (int j = 1; j < item.Count; ++j) {
					const auto &parent = world[shape.Parent[j]];
					if (j < request.Count)
						ApplySample(parent, shape.Base[j], Output[request.Offset + j], item.Scale, world[j]);
					else MultiplyPose(parent, shape.Base[j], world[j]);
				}
				item.Exceptions = _mm_getcsr() & _MM_EXCEPT_MASK;
			}
		}
		Finished = true;
	}

	bool Copy(Id id, unsigned mode, int count, float frame, bool grouped, RawPoseSample *out,
		unsigned *receipt = nullptr) const
	{
		if (!Finished || mode != Mode) return false;
		const unsigned phase = std::bit_cast<unsigned>(frame);
		const unsigned slot = Keys[Hash(id, phase)];
		if (!slot) return false;
		const auto &r = Requests[slot - 1];
		if (r.Source != id || r.Phase != phase || r.Count != count ||
			Intervals[r.Index].Grouped != grouped) return false;
		for (int i = 1; i < count; ++i) out[i] = Output[r.Offset + i];
		if (receipt) *receipt = slot;
		// As on the ordinary path, only a pose cache miss incurs this math.
		if (r.Exceptions) _mm_setcsr(_mm_getcsr() | r.Exceptions);
		return true;
	}

	template<class Pivot>
	bool Apply(unsigned receipt, Id previous, Id layout, const Matrix3D &root, float scale,
		Pivot *pivots, int count, const RawPoseSample *samples, int sampled) const
	{
		// The receipt is issued only by the immediately preceding live
		// sample. Cache hits and late/changed sample paths stay serial.
		if (!receipt || receipt > Size || !Pivots || !Finished || !previous || !layout || !samples || !pivots ||
			(_mm_getcsr() & ~_MM_EXCEPT_MASK) != Mode) return false;
		const unsigned key = unsigned(layout) & 511u;
		const auto &item = Pivots->Items[key];
		if (!Pivots->Busy[key] || item.Generation != layout || item.Previous != previous ||
			item.RequestSlot != receipt || item.Count != count || Requests[receipt - 1].Count != sampled ||
			memcmp(&item.Root, &root, sizeof(root)) || memcmp(&item.Scale, &scale, sizeof(scale))) return false;
		for (int i = 1; i < count; ++i) {
			pivots[i].Transform = Pivots->World[item.Offset + i];
			if (i < sampled) pivots[i].IsVisible = samples[i].Visible;
		}
		if (item.Exceptions) _mm_setcsr(_mm_getcsr() | item.Exceptions);
		return true;
	}
};

struct PosePageStats
{
	using Counter = unsigned long long;
	Counter builds = 0, submitted = 0, requests = 0, bones = 0, late = 0, misses = 0, hits = 0, used = 0;
	Counter seedNs = 0;
	Counter trees = 0, warmTrees = 0, warmIntervals = 0, applied = 0, appliedBones = 0;
	static PosePageStats *Current()
	{
		static const bool enabled = [] {
			const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
			return dir && *dir;
		}();
		if (!enabled) return nullptr;
		static thread_local PosePageStats stats;
		return &stats;
	}
	~PosePageStats()
	{
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!dir || !*dir || !builds) return;
		char path[1024];
		const int n = _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\pose-page-%d.csv", dir, _getpid());
		if (n <= 0 || size_t(n) >= sizeof(path)) return;
		if (FILE *file = std::fopen(path, "wx")) {
			std::fprintf(file, "builds,submitted,requests,bones,late,misses,hits,used_bones,seed_ns,"
				"trees,warm_trees,warm_intervals,applied_trees,applied_bones\n"
				"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
				builds, submitted, requests, bones, late, misses, hits, used, seedNs,
				trees, warmTrees, warmIntervals, applied, appliedBones);
			std::fclose(file);
		}
	}
};

class PosePageWindow final : public RawPoseReader
{
	struct Owner {
		PosePage *Page = new(std::nothrow) PosePage;
		~Owner() { if (Page) Page->Release(); }
	};
	static PosePage *Available()
	{
		// All gather sites on one producer share the same exclusion fence.
		static thread_local Owner owner;
		return owner.Page && owner.Page->References.load(std::memory_order_acquire) == 1 ?
			owner.Page : nullptr;
	}
	struct Work final : Job {
		PosePage &Page;
		explicit Work(PosePage &page) : Page(page) { Page.References.fetch_add(1, std::memory_order_relaxed); }
		~Work() override { Page.Release(); }
		void execute(JobContext &context) override
		{
			if (context.isPhysicalWorkerExecution()) Page.Run(&context);
		}
	};
	JobHandle Handle;
	PosePage *Page = nullptr;
	PosePageStats *Stats = nullptr;
	bool Ready = false;
	unsigned Receipt = 0;
	const RawPoseSample *Delivered = nullptr;
	PosePageWindow *Previous = nullptr;

public:
	static inline thread_local PosePageWindow *Pending = nullptr;
	static PosePageWindow *ForPivots()
	{
		return Pending && Active == Pending && Pending->Page->HasPivots() ? Pending : nullptr;
	}
	void BeginSample() { Receipt = 0; Delivered = nullptr; }

	template<class Pivot>
	bool Apply(unsigned long long previous, unsigned long long layout, const Matrix3D &root, float scale,
		Pivot *pivots, int count, const RawPoseSample *samples, int sampled)
	{
		// A nested sampler cannot lend its delivery to the outer caller.
		if (!Receipt || Delivered != samples || !Page->Apply(Receipt, previous, layout, root, scale,
				pivots, count, samples, sampled)) return false;
		BeginSample();
		if (Stats) { ++Stats->applied; Stats->appliedBones += count; }
		return true;
	}
	PosePageWindow() : Previous(Pending) { Pending = this; }
	~PosePageWindow()
	{
		if (Active == this) Active = nullptr;
		Pending = Previous;
	}

	template<class Gather, class Accepted = decltype(nullptr)>
	void Start(Gather gather, Accepted accepted = nullptr)
	{
		if (Active || Page || !PosePageEnabled() || !UseParallelPipelines()) return;
		const unsigned csr = _mm_getcsr();
		if ((csr & _MM_MASK_MASK) != _MM_MASK_MASK) return;
		auto &jobs = JobSystem::instance();
		if (!jobs.isRunning() || !jobs.workerCount() || jobs.isWorkerThread()) return;
		auto *available = Available();
		if (!available) return;
		// Reserve the shared producer page before gathering. A nested view
		// must decline even before the worker acquires its own reference.
		available->References.fetch_add(1, std::memory_order_relaxed);
		struct GatherLease {
			PosePage *page;
			~GatherLease() { page->Release(); }
		} lease{available};
		auto *stream = RawAnimationStream::Current();
		if (!stream) return;
		Page = available;
		Stats = PosePageStats::Current();
		using Clock = std::chrono::steady_clock;
		const auto start = Stats ? Clock::now() : Clock::time_point{};
		{
			struct Restore { unsigned Saved; ~Restore() { _mm_setcsr(Saved); } } restore{csr};
			Page->Reset(csr & ~_MM_EXCEPT_MASK);
			gather(*Page, *stream);
		}
		if (Stats) {
			++Stats->builds;
			Stats->requests += Page->Size;
			Stats->bones += Page->Bones;
			Stats->trees += Page->TreeCount();
			Stats->warmTrees += Page->WarmTrees();
			Stats->warmIntervals += Page->WarmIntervals();
			Stats->seedNs += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
		}
		if (Page->Bones < 512) return;
		JobGroup group = jobs.createGroup();
		if (!group.isValid()) return;
		std::unique_ptr<Work> work(new(std::nothrow) Work(*Page));
		if (!work) return;
		JobSubmission submission;
		submission.job = work.get();
		submission.priority = JOB_PRIORITY_NORMAL;
		if (!jobs.trySubmitBatch(&submission, 1, group, &Handle)) return;
		work.release();
		if (Stats) ++Stats->submitted;
		Active = this;
		// Only the fixture instantiates a hook for cancelling a queued page.
		if constexpr (!std::is_same_v<Accepted, decltype(nullptr)>) accepted(group);
	}

	bool Read(unsigned long long id, unsigned mode, int count, float frame,
		bool grouped, RawPoseSample *out) override
	{
		// A successful handle is the acquire fence for the entire page.
		if (!Ready && !(Ready = Handle.succeeded())) {
			if (Stats) ++Stats->late;
			return false;
		}
		const bool hit = Page->Copy(id, mode, count, frame, grouped, out, &Receipt);
		Delivered = hit ? out : nullptr;
		if (Stats) {
			if (hit) { ++Stats->hits; Stats->used += count; }
			else ++Stats->misses;
		}
		return hit;
	}
};

} }
