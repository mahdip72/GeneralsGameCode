/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "ShadowOverlap.h"
#include "Lib/JobSystem.h"
#include "Lib/NativePerformance.h"
#include "Lib/PipelineExecutionPolicy.h"
#include <memory>
#include <optional>

namespace rts {

class ShadowOverlapWindow
{
	using Page = ShadowOverlapPage;
	struct Owner {
		Page *page = new(std::nothrow) Page;
		~Owner() { if (page) page->Release(); }
	};
	struct Work final : Job {
		static void *operator new(size_t n, const std::nothrow_t &) noexcept { return std::malloc(n); }
		static void operator delete(void *p) noexcept { std::free(p); }
		static void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }
		Page &page;
		unsigned index, first, end;
		Work(Page &source, unsigned slot, unsigned start, unsigned limit)
			: page(source), index(slot), first(start), end(limit) { page.Retain(); }
		~Work() override { page.Release(); }
		void execute(JobContext &context) override;
	};
	struct Ticket {
		JobHandle handle;
		bool submitted = false, ready = false;
	};
	std::optional<Ticket> tickets[Page::Groups];
	unsigned first = 0;
	ShadowOverlapWindow *previous = active;
	ShadowOverlapCapture *collection = ShadowOverlapCapture::collecting;

public:
	struct Counts {
		unsigned long long candidates = 0, groups = 0, submitted = 0;
		unsigned long long matched = 0, late = 0, projected = 0, transformed = 0, classified = 0;
		unsigned long long boxes = 0, badBoxes = 0, lights = 0, badLights = 0, masks = 0, badMasks = 0;
	};
	Counts *stats = nullptr;
	Page *page = nullptr;
	inline static thread_local ShadowOverlapWindow *active = nullptr;
	bool Verify() const
	{
		static const bool verify = performance::IsOne(std::getenv("RTS_SHADOW_OVERLAP_VERIFY"));
		return verify;
	}

	explicit ShadowOverlapWindow(bool primary)
	{
		active = nullptr;
		ShadowOverlapCapture::collecting = nullptr;
		if (!primary || !performance::UseNativeDefaults()) return;
		static const bool enabled = performance::IsOne(std::getenv("RTS_SHADOW_OVERLAP"));
		if (!enabled || !UseParallelPipelines()) return;
		auto &jobs = JobSystem::instance();
		if (!jobs.isRunning() || jobs.isWorkerThread() || !jobs.workerCount()) return;
		static thread_local Owner owner;
		if (!owner.page || !owner.page->Begin()) return;
		page = owner.page;
		page->Retain();
		active = this;
	}
	~ShadowOverlapWindow()
	{
		active = previous;
		ShadowOverlapCapture::collecting = collection;
		if (page) page->Release();
	}
	ShadowOverlapWindow(const ShadowOverlapWindow &) = delete;
	ShadowOverlapWindow &operator=(const ShadowOverlapWindow &) = delete;

	// The scene owner and each job hold separate page references. An
	// unfinished job simply makes the next scene decline. No waits or
	// owner-help execution, including at scene or producer teardown.
	void Flush()
	{
		const unsigned end = page->size;
		if (end - first < 24 || page->group == Page::Groups || (!stats && Verify())) return;
		const unsigned index = page->group++;
		const unsigned start = first;
		first = end;
		if (stats) { ++stats->groups; stats->candidates += end - start; }
		auto &ticket = tickets[index].emplace();
		page->finished[index] = false;
		auto &jobs = JobSystem::instance();
		JobGroup batch = jobs.createGroup();
		if (!batch.isValid()) return;
		std::unique_ptr<Work> work(new(std::nothrow) Work(*page, index, start, end));
		if (!work) return;
		JobSubmission submission;
		submission.job = work.get();
		submission.priority = JOB_PRIORITY_NORMAL;
		if (!jobs.trySubmitBatch(&submission, 1, batch, &ticket.handle)) return;
		work.release();
		ticket.submitted = true;
		if (stats) ++stats->submitted;
	}

	template<class Matrix, class Box, class Vector>
	const Page::Result *Lookup(const Matrix &world, const Box &box, const Vector &sun, float floor)
	{
		const auto *in = page->Lookup(world, box, sun, floor, _mm_getcsr() & ~_MM_EXCEPT_MASK);
		if (!in) return nullptr;
		auto &ticket = *tickets[in->group];
		if (!ticket.submitted) return nullptr;
		if (stats) ++stats->matched;
		// succeeded() acquires completion. A cancelled or nonphysical job
		// can have no published output even if it ran a partial prefix.
		if (!ticket.ready && !(ticket.ready = ticket.handle.succeeded() && page->finished[in->group])) {
			if (stats) ++stats->late;
			return nullptr;
		}
		const auto &out = page->output[in - page->inputs];
		return out.valid ? &out : nullptr;
	}
};

} // namespace rts
