/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "NativeSkinStream.h"
#include "Lib/JobSystem.h"
#include "Lib/PipelineExecutionPolicy.h"

namespace rts::render {

// One immutable candidate per visible short skin. The job can finish late,
// or never run. Neither the live mesh nor the dynamic lock is borrowed.
class NativeSkinAhead
{
	using Id = unsigned long long;
	static constexpr unsigned MaxItems = 128, MaxInputs = 4096, MaxVertices = 16384;
	static constexpr unsigned MinVertices = 4096;
	struct Asset {
		unsigned First, Count, Bones;
	};
	struct Item {
		Id Pose;
		unsigned Start, Exceptions;
		Asset Source;
		Matrix3D Matrices[64];
		bool Valid;
	};
	struct Allocation {
		static void *operator new(size_t size, const std::nothrow_t &) noexcept { return std::malloc(size); }
		static void operator delete(void *p) noexcept { std::free(p); }
		static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }
	};
	struct Page : Allocation {
		std::atomic<unsigned> Refs{1};
		unsigned Size, Used, Mode;
		Item Items[MaxItems];
		Vector3 Positions[MaxInputs], Normals[MaxInputs];
		Vector2 UV[MaxInputs];
		unsigned short Links[MaxInputs];
		VertexFormatXYZNDUV2 Output[MaxVertices];
		bool Finished;

		void Release() { if (Refs.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this; }
		void Run(JobContext &context)
		{
			struct Restore { unsigned Saved; ~Restore() { _mm_setcsr(Saved); } } restore{_mm_getcsr()};
			for (unsigned i = 0; i < Size; ++i) {
				if (context.isCancellationRequested()) return;
				auto &item = Items[i];
				const auto &a = item.Source;
				const Matrix3D *bones[64];
				for (unsigned j = 0; j < a.Bones; ++j) bones[j] = &item.Matrices[j];
				const auto off = a.First;
				SkinInputs src{Positions + off, Normals + off, Links + off, UV + off, nullptr, nullptr};
				_mm_setcsr(Mode);
				item.Valid = PackSkinStreamAVX2(bones, src, a.Count, Output + item.Start, nullptr);
				item.Exceptions = _mm_getcsr() & _MM_EXCEPT_MASK;
			}
			Finished = true;
		}
	};
	static_assert(sizeof(Page) < 1280 * 1024);
	struct Work final : Job, Allocation {
		Page &Data;
		explicit Work(Page &page) : Data(page) { Data.Refs.fetch_add(1, std::memory_order_relaxed); }
		~Work() override { Data.Release(); }
		void execute(JobContext &context) override
		{
			if (context.isPhysicalWorkerExecution()) Data.Run(context);
		}
	};

	// Hints only. No vertex address is dereferenced after gathering. Even
	// a shared source can be modified by an intervening material callback.
	struct Hint { std::uintptr_t Address; Asset Source; };
	Hint Recent[64];
	unsigned char Slots[512];
	unsigned Inputs = 0;
	Page *Data = nullptr;
	JobHandle Handle;
	bool Gathering = false, Inside = false, Submitted = false, Ready = false;
	const bool Trace = [] {
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		return dir && *dir;
	}();
	Id Jobs = 0, Prepared = 0, Probed = 0, Copied = 0, Late = 0, Busy = 0, Unique = 0;

	static unsigned Hash(Id pose) { return unsigned(pose ^ (pose >> 32)) & 511; }
	static bool Eligible(const SkinInputs &src, int count)
	{
		return count >= 24 && count < 1024 && src.Positions && src.Normals && src.Links &&
			src.UV0 && !src.UV1 && !src.Diffuse;
	}
	bool Begin()
	{
		if (!Enabled() || !UseParallelPipelines()) return false;
		auto &jobs = JobSystem::instance();
		if (jobs.isWorkerThread() || !jobs.isRunning() || !jobs.workerCount()) return false;
		if (!Data) Data = new(std::nothrow) Page;
		if (!Data) return false;
		if (Data->Refs.load(std::memory_order_acquire) != 1) {
			if (Trace) ++Busy;
			return false;
		}
		Inputs = Data->Size = Data->Used = 0;
		Data->Mode = _mm_getcsr() & ~_MM_EXCEPT_MASK;
		Data->Finished = false;
		memset(Recent, 0, sizeof(Recent));
		memset(Slots, 0, sizeof(Slots));
		Gathering = true;
		return true;
	}
	bool Submit()
	{
		if (!Gathering || Data->Used < MinVertices) return false;
		auto &jobs = JobSystem::instance();
		const auto group = jobs.createGroup();
		if (!group.isValid()) return false;
		std::unique_ptr<Work> work(new(std::nothrow) Work(*Data));
		if (!work) return false;
		JobSubmission item;
		item.priority = JOB_PRIORITY_NORMAL;
		item.job = work.get();
		if (!jobs.trySubmitBatch(&item, 1, group, &Handle)) return false;
		work.release();
		if (Trace) {
			++Jobs;
			Prepared += Data->Used;
			Unique += Inputs;
		}
		return true;
	}

public:
	NativeSkinAhead() = default;
	NativeSkinAhead(const NativeSkinAhead &) = delete;
	NativeSkinAhead &operator=(const NativeSkinAhead &) = delete;
	~NativeSkinAhead()
	{
		if (Data) Data->Release();
		const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!Trace || !dir || !*dir || (!Jobs && !Probed)) return;
		char path[1024];
		const int n = _snprintf_s(path, sizeof(path), _TRUNCATE, "%s\\skin-ahead-%d.csv", dir, _getpid());
		if (n <= 0 || size_t(n) >= sizeof(path)) return;
		if (FILE *file = std::fopen(path, "wx")) {
			std::fprintf(file, "jobs,prepared_vertices,unique_vertices,probed_vertices,copied_vertices,"
				"late_vertices,busy_probes\n%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
				Jobs, Prepared, Unique, Probed, Copied, Late, Busy);
			std::fclose(file);
		}
	}

	static bool Enabled()
	{
		static const bool requested = rts::performance::IsOne(std::getenv("RTS_SKIN_AHEAD"));
		if (!requested || !rts::performance::UseNativeDefaults()) return false;
		static const bool supported = SkinStreamSupported(SkinStreamCPU{});
		return supported;
	}
	static NativeSkinAhead *Current()
	{
		if (!Enabled()) return nullptr;
		static thread_local NativeSkinAhead state;
		return &state;
	}

	// Called only on the producer for an exact mesh with an already
	// published tree. Data is copied here before any later callback.
	template<class Tree>
	void Gather(const Tree &tree, Id pose, const SkinInputs &src, int count)
	{
		if (Inside || !pose || !Eligible(src, count) || (_mm_getcsr() & _MM_MASK_MASK) != _MM_MASK_MASK ||
			(!Gathering && !Begin())) return;
		const unsigned n = unsigned(count);
		const int pivots = tree.Num_Pivots();
		if (pivots < 1 || pivots > 64 || Data->Size == MaxItems || n > MaxVertices - Data->Used) return;
		auto &slot = Slots[Hash(pose)];
		if (slot && Data->Items[slot - 1].Pose == pose) return;
		const auto address = reinterpret_cast<std::uintptr_t>(src.Positions);
		auto &hint = Recent[((address >> 4) ^ (address >> 12)) & 63];
		if (hint.Address != address || hint.Source.Count != n) {
			if (n > MaxInputs - Inputs) return;
			unsigned highest = 0;
			for (unsigned i = 0; i < n; ++i)
				if (src.Links[i] > highest) highest = src.Links[i];
			if (highest >= unsigned(pivots)) return;
			memcpy(Data->Positions + Inputs, src.Positions, n * sizeof(Vector3));
			memcpy(Data->Normals + Inputs, src.Normals, n * sizeof(Vector3));
			memcpy(Data->Links + Inputs, src.Links, n * sizeof(unsigned short));
			memcpy(Data->UV + Inputs, src.UV0, n * sizeof(Vector2));
			hint = {address, {Inputs, n, highest + 1}};
			Inputs += n;
		}
		if (hint.Source.Bones > unsigned(pivots)) return;
		auto &item = Data->Items[Data->Size];
		item.Pose = pose;
		item.Source = hint.Source;
		item.Start = Data->Used;
		for (unsigned i = 0; i < item.Source.Bones; ++i) item.Matrices[i] = tree.Get_Transform(i);
		Data->Used += n;
		slot = static_cast<unsigned char>(++Data->Size);
	}

	// The original admission, reuse cache and page writer remain in charge.
	// Only replace the final private vertex write on an exact match.
	template<class Tree>
	bool Copy(const Tree &tree, Id pose, const SkinInputs &src, int count, VertexFormatXYZNDUV2 *out)
	{
		if (!out || !Eligible(src, count)) return false;
		if (Trace) Probed += count;
		if (!pose || !Submitted) return false;
		if (!Ready && !(Ready = Handle.succeeded() && Data->Finished)) {
			if (Trace) Late += count;
			return false;
		}
		const unsigned slot = Slots[Hash(pose)];
		const unsigned csr = _mm_getcsr();
		if (!slot || (csr & ~_MM_EXCEPT_MASK) != Data->Mode) return false;
		const auto &item = Data->Items[slot - 1];
		const auto &a = item.Source;
		const auto n = unsigned(count);
		if (!item.Valid || item.Pose != pose || a.Count != n || tree.Num_Pivots() < int(a.Bones) ||
			memcmp(Data->Positions + a.First, src.Positions, n * sizeof(Vector3)) ||
			memcmp(Data->Normals + a.First, src.Normals, n * sizeof(Vector3)) ||
			memcmp(Data->Links + a.First, src.Links, n * sizeof(unsigned short)) ||
			memcmp(Data->UV + a.First, src.UV0, n * sizeof(Vector2))) return false;
		for (unsigned i = 0; i < a.Bones; ++i)
			if (memcmp(&item.Matrices[i], &tree.Get_Transform(i), sizeof(Matrix3D))) return false;
		memcpy(out, Data->Output + item.Start, n * sizeof(*out));
		if (item.Exceptions) _mm_setcsr(csr | item.Exceptions);
		if (Trace) Copied += count;
		return true;
	}

	struct Flush {
		NativeSkinAhead *Owner;
		bool Nested = false, Resume = false;
		explicit Flush(NativeSkinAhead *owner) : Owner(owner)
		{
			if (owner && owner->Inside) {
				Nested = true;
				Resume = owner->Submitted;
				owner->Submitted = false;
			} else if (Owner) {
				Owner->Inside = true;
				Owner->Submitted = Owner->Submit();
			}
		}
		~Flush()
		{
			if (Nested) Owner->Submitted = Resume;
			else if (Owner) {
				if (Owner->Submitted) Owner->Handle = JobHandle();
				Owner->Inside = Owner->Gathering = Owner->Submitted = Owner->Ready = false;
			}
		}
		Flush(const Flush &) = delete;
		Flush &operator=(const Flush &) = delete;
	};
};
}
