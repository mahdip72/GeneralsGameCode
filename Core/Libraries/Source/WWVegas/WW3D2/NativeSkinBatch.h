/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "NativeSkinPacking.h"
#include "Lib/JobSystem.h"
#include "Lib/PipelineExecutionPolicy.h"
#include <algorithm>
#include <stdlib.h>
#include <type_traits>

namespace rts
{
namespace render
{
// One owner, one locked CPU staging page. Defer only uncached short skins.
// Geometry accessors are writable, even on shared models. Snapshot at the
// original point of consumption, before any later mesh can run callbacks.
class NativeSkinBatch
{
	static constexpr unsigned MinVertices = 24576;
	static constexpr unsigned MaxJobs = 3;
	static constexpr unsigned MaxItems = 512;
	static constexpr unsigned MaxMatrices = 16384;
	static constexpr unsigned MaxVertices = 65535;

	struct Item
	{
		SkinInputs Inputs;
		const Matrix3D *Matrices;
		unsigned BoneCount, Count, Offset;
		const Matrix3D &Get_Transform(int index) const { return Matrices[index]; }
	};

	// The scheduler deletes accepted jobs on its own threads. Thread-exit
	// scratch cleanup must also be independent of the game's memory manager.
	struct Allocation
	{
		static void *operator new(size_t size, const std::nothrow_t &) noexcept { return malloc(size); }
		static void operator delete(void *p) noexcept { free(p); }
		static void operator delete(void *p, const std::nothrow_t &) noexcept { free(p); }
	};

	struct Storage : Allocation
	{
		bool Busy = false;
		Item Items[MaxItems];
		Matrix3D Matrices[MaxMatrices];
		Vector3 Positions[MaxVertices], Normals[MaxVertices];
		Vector2 UV0[MaxVertices], UV1[MaxVertices];
		unsigned short Links[MaxVertices];
		unsigned Colors[MaxVertices];
		const Item *Recent[64];
	};

	template<class T>
	static bool Same(const T *a, const T *b, unsigned count)
	{
		return a && b ? !memcmp(a, b, count * sizeof(T)) : a == b;
	}

	template<class T>
	static const T *Copy(T *destination, const T *source, unsigned count)
	{
		if (!source) return nullptr;
		std::copy_n(source, count, destination);
		return destination;
	}

	template<class Probe = void>
	static unsigned Pack(const Item *first, const Item *end, VertexFormatXYZNDUV2 *destination,
		unsigned mode, JobContext *context = nullptr, Probe *probe = nullptr)
	{
		const unsigned saved = _mm_getcsr();
		_mm_setcsr(mode);
		for (; first != end; ++first) {
			if (context && context->isCancellationRequested()) break;
			// Admission checked all serial preconditions before copying.
			PackValidatedSkin(*first, first->Inputs, first->Count, destination + first->Offset);
			if constexpr (!std::is_void_v<Probe>) {
				if (probe) {
					probe->AfterFirst(*context, destination + first->Offset, first->Count);
					probe = nullptr;
				}
			}
		}
		const unsigned exceptions = _mm_getcsr() & _MM_EXCEPT_MASK;
		_mm_setcsr(saved);
		return exceptions;
	}

	template<class Probe>
	struct Worker : Job, Allocation
	{
		const Item *First, *End;
		VertexFormatXYZNDUV2 *Destination;
		unsigned Mode, *Exceptions;
		Probe *Checkpoint;

		void execute(JobContext &context) override
		{
			*Exceptions = Pack(First, End, Destination, Mode, &context, Checkpoint);
		}
	};

	template<class Probe>
	bool Dispatch(unsigned &exceptions, unsigned timeout, Probe *probe)
	{
		JobSystem &jobs = JobSystem::instance();
		unsigned lanes = VertexCount / 8192;
		if (lanes > MaxJobs + 1) lanes = MaxJobs + 1;
		if (lanes > Workers + 1) lanes = Workers + 1;
		JobGroup group = jobs.createGroup();
		if (!group.isValid()) return false;

		JobSubmission submissions[MaxJobs];
		JobHandle handles[MaxJobs];
		unsigned status[MaxJobs] = {};
		std::unique_ptr<Worker<Probe>> pending[MaxJobs];
		const Item *first = Scratch->Items;
		const Item *end = first + ItemCount;
		unsigned covered = 0;
		for (unsigned i = 0; i < lanes - 1; ++i) {
			pending[i].reset(new(std::nothrow) Worker<Probe>);
			if (!pending[i]) return false;
			auto &job = *pending[i];
			job.First = first;
			const unsigned target = VertexCount * (i + 1) / lanes;
			while (first != end && covered < target) covered += (first++)->Count;
			job.End = first;
			job.Destination = Destination;
			job.Mode = Mode;
			job.Exceptions = status + i;
			job.Checkpoint = i == 0 ? probe : nullptr;
			submissions[i].job = &job;
			submissions[i].priority = JOB_PRIORITY_FRAME_CRITICAL;
		}

		// All or none. No completion callbacks or waits from inside workers.
		if (!jobs.trySubmitBatch(submissions, lanes - 1, group, handles)) return false;
		for (unsigned i = 0; i < lanes - 1; ++i) pending[i].release();
		try {
			exceptions = Pack(first, end, Destination, Mode);
			// Only the differential fixture instantiates the checkpoint.
			// Hold an actual writer at an item boundary before forcing the
			// same cancellation and drain as a production fence timeout.
			bool forceTimeout = false;
			if constexpr (!std::is_void_v<Probe>) {
				if (probe) {
					probe->WaitForFirst();
					forceTimeout = true;
				}
			}
			if (forceTimeout || (!group.isComplete() && !jobs.waitWithoutOwnerHelp(group, timeout))) {
				jobs.cancel(group);
				// Avoid running unrelated jobs under the buffer lock. Only
				// enter the normal wait after all writers have quiesced.
				while (!group.isComplete()) jobs.waitWithoutOwnerHelp(group, 5);
				jobs.wait(group);
				if constexpr (!std::is_void_v<Probe>) {
					if (probe) probe->BeforeReplay(group);
				}
				return false;
			}
		} catch (...) {
			// An exceptional wait cannot release staging or stack status
			// while an admitted writer can still reference either one.
			while (!group.isComplete()) _mm_pause();
			return false;
		}
		if (group.failed() || group.wasCancelled()) return false;
		for (unsigned i = 0; i < lanes - 1; ++i) exceptions |= status[i];
		return true;
	}

	void Complete(unsigned exceptions)
	{
		// SSE status flags are sticky. Preserve owner work in the gaps.
		_mm_setcsr(_mm_getcsr() | exceptions);
		Scratch->Busy = false;
		Scratch = nullptr;
	}

public:
	NativeSkinBatch(bool enabled, VertexFormatXYZNDUV2 *destination, unsigned capacity)
		: Destination(destination), Capacity(capacity)
	{
		if (!enabled || !destination || capacity < MinVertices || capacity > MaxVertices ||
			!UseParallelPipelines()) return;
		JobSystem &jobs = JobSystem::instance();
		if (jobs.isWorkerThread() || !jobs.isRunning() || (Workers = jobs.workerCount()) < 2) return;
		Mode = _mm_getcsr() & ~_MM_EXCEPT_MASK;
		if ((Mode & _MM_MASK_MASK) != _MM_MASK_MASK) return;
		static thread_local std::unique_ptr<Storage> arena;
		if (!arena) arena.reset(new(std::nothrow) Storage);
		if (!arena || arena->Busy) return;
		Scratch = arena.get();
		Scratch->Busy = true;
		memset(Scratch->Recent, 0, sizeof(Scratch->Recent));
	}

	NativeSkinBatch(const NativeSkinBatch &) = delete;
	NativeSkinBatch &operator=(const NativeSkinBatch &) = delete;

	~NativeSkinBatch()
	{
		// A lock also commits on unwind. Complete deferred ranges before the
		// discard-tail guard and lock destructors run.
		if (Scratch) Complete(Pack(Scratch->Items, Scratch->Items + ItemCount, Destination, Mode));
	}

	template<class Tree>
	bool Queue(const Tree &tree, const SkinInputs &src, int count, unsigned offset)
	{
		if (!Scratch || ItemCount == MaxItems || count <= 0 || count >= 1024 ||
			!src.Positions || !src.Normals || !src.Links ||
			offset < PreviousEnd || offset > Capacity || static_cast<unsigned>(count) > Capacity - offset ||
			(_mm_getcsr() & ~_MM_EXCEPT_MASK) != Mode) return false;
		const int pivots = tree.Num_Pivots();
		if (pivots <= 0 || pivots > 64) return false;

		// A hash collision can only miss sharing. Even an identical address
		// must match every byte, including the presence of optional streams.
		const uintptr_t key = reinterpret_cast<uintptr_t>(src.Positions);
		const Item *&prior = Scratch->Recent[((key >> 4) ^ (key >> 13)) & 63];
		Item &item = Scratch->Items[ItemCount];
		const unsigned n = static_cast<unsigned>(count);
		if (prior && prior->Count == n &&
			Same(src.Positions, prior->Inputs.Positions, n) && Same(src.Normals, prior->Inputs.Normals, n) &&
			Same(src.Links, prior->Inputs.Links, n) && Same(src.UV0, prior->Inputs.UV0, n) &&
			Same(src.UV1, prior->Inputs.UV1, n) && Same(src.Diffuse, prior->Inputs.Diffuse, n)) {
			item.Inputs = prior->Inputs;
			item.BoneCount = prior->BoneCount;
		} else {
			unsigned highest = 0;
			for (unsigned i = 0; i < n; ++i)
				if (src.Links[i] > highest) highest = src.Links[i];
			item.BoneCount = highest + 1;
			if (highest >= static_cast<unsigned>(pivots)) return false;
			item.Inputs = {
				Copy(Scratch->Positions + offset, src.Positions, n),
				Copy(Scratch->Normals + offset, src.Normals, n),
				Copy(Scratch->Links + offset, src.Links, n),
				Copy(Scratch->UV0 + offset, src.UV0, n),
				Copy(Scratch->UV1 + offset, src.UV1, n),
				Copy(Scratch->Colors + offset, src.Diffuse, n)
			};
		}
		if (item.BoneCount > static_cast<unsigned>(pivots) || item.BoneCount > MaxMatrices - MatrixCount) return false;
		item.Matrices = Scratch->Matrices + MatrixCount;
		for (unsigned i = 0; i < item.BoneCount; ++i)
			Scratch->Matrices[MatrixCount + i] = tree.Get_Transform(i);
		item.Count = n;
		item.Offset = offset;
		MatrixCount += item.BoneCount;
		VertexCount += n;
		PreviousEnd = offset + n;
		++ItemCount;
		prior = &item;
		return true;
	}

	enum Result { Disabled, Serial, Parallel, Fallback };

	template<class Probe = void>
	Result Finish(unsigned timeout = 5, Probe *probe = nullptr)
	{
		if (!Scratch) return Disabled;
		unsigned exceptions = 0;
		const bool attempt = VertexCount >= MinVertices;
		const bool success = attempt && Dispatch(exceptions, timeout, probe);
		if (!success) {
			if (attempt) JobSystem::instance().recordSerialFallback();
			exceptions = Pack(Scratch->Items, Scratch->Items + ItemCount, Destination, Mode);
		}
		Complete(exceptions);
		return success ? Parallel : (attempt ? Fallback : Serial);
	}

private:
	Storage *Scratch = nullptr;
	VertexFormatXYZNDUV2 *Destination;
	unsigned Capacity, Workers = 0, Mode = 0;
	unsigned PreviousEnd = 0, VertexCount = 0, ItemCount = 0, MatrixCount = 0;
};
}
}
