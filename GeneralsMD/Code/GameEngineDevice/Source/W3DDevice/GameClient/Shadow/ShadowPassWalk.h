/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Renderer/StaticShadowBuild.h"

namespace rts {

#if defined(_WIN64)
// The legacy page proof stays with its owning task for the entire life
// of the caster. Immutable submissions do not even fetch the record.
// A previous legacy publication is invalidated before clearing the hot
// flag, including when the page path changes partway through a render.
template<class Task>
inline void InvalidateShadowUpload(Task &task)
{
	if (!task.m_hasUpload) return;
	task.uploadStorage().invalidate();
	task.m_hasUpload = false;
}

template<class Task>
inline const render::ShadowSecondPassUploadReuseRecord *FindShadowUpload(const Task &task)
{
	return task.m_hasUpload ? &task.uploadStorage() : nullptr;
}

template<class Task>
inline void PublishShadowUpload(Task &task, const render::ShadowSecondPassUploadReuseQuery &query,
	unsigned int vertexStart, unsigned int indexStart)
{
	auto &record = task.uploadStorage();
	render::RecordShadowSecondPassUpload(&record, query, vertexStart, indexStart);
	task.m_hasUpload = record.valid;
}
#endif

// One render epoch owns both dynamic traversals and the intervening static
// passes, including the unbatched paths. A device callback can release and
// reacquire everything before control returns, so pointer validity alone
// cannot establish that the walk still belongs to this render.
class ShadowPassWalk : public ShadowBuildEpoch
{
public:
	explicit ShadowPassWalk(const unsigned int &epoch) : ShadowBuildEpoch(epoch) {}

#if defined(_WIN64)
	enum Result { Retired, UseTaskList, Visited };

	// A validating hierarchy may detach the very mesh being read.
	template<class MeshPointer>
	class MeshPin
	{
		MeshPointer held;
	public:
		explicit MeshPin(MeshPointer mesh) : held(mesh) { held->Add_Ref(); }
		~MeshPin() { held->Release_Ref(); }
		bool HasOtherReference() const { return held->Num_Refs() > 1; }
		MeshPin(const MeshPin &) = delete;
		MeshPin &operator=(const MeshPin &) = delete;
	};

	// Valid task storage does not imply a live child. A callback on
	// an earlier draw can release or rebind a later mesh without
	// advancing the shadow epoch. Check each exposed draw, including
	// replay, before reading either of those borrowed objects.
	template<class Batch, class Draw, class Bound>
	static bool PreparedBound(const Batch &batch, const Draw &draw, const Bound &bound)
	{
		if (!batch.IsCurrent() || !draw.mesh || !draw.geometry || !draw.task) return false;
		auto *task = draw.task;
		auto *owner = task->m_parentShadow;
		return owner && task->m_geometryRevision == draw.revision &&
			bound(*owner, task->m_meshIndex, task->m_lightIndex);
	}

	// Only the dirty or nested path calls virtual transform validation.
	// Hold the mesh through that call, but never hold a task or plan
	// reference across a retired pass. A same-pass replacement instead
	// forces ordinary resolution now and on any subsequent replay.
	template<class Batch, class Draw, class Bound>
	static Result ValidatePrepared(const Batch &batch, const Draw &draw, const Bound &bound)
	{
		if (!batch.IsCurrent()) return Retired;
		auto *mesh = draw.mesh;
		auto *geometry = draw.geometry;
		auto *task = draw.task;
		auto *owner = task->m_parentShadow;
		const auto revision = draw.revision;
		const auto slot = task->m_meshIndex;
		const auto light = task->m_lightIndex;
		// A custom binding that cannot be checked without another
		// virtual call goes directly to ordinary resolution.
		if (owner && mesh && geometry && task->m_geometryRevision == revision && bound(*owner, slot, light))
		{
			const MeshPin<decltype(mesh)> pin(mesh);
			mesh->Validate_Transform();
			// The owner must still hold a reference. In that case the
			// local release cannot destroy the mesh or call back again.
			if (batch.IsCurrent() && pin.HasOtherReference() && draw.task == task && draw.mesh == mesh &&
				draw.geometry == geometry && draw.revision == revision && task->m_parentShadow == owner &&
				task->m_geometryRevision == revision && task->m_meshIndex == slot &&
				task->m_lightIndex == light && bound(*owner, slot, light))
				return Visited;
		}
		// Destruction of a detached mesh can itself retire the pass.
		if (!batch.IsCurrent()) return Retired;
		draw.geometry = nullptr;
		draw.mesh = nullptr;
		return UseTaskList;
	}

	template<class Plan, class Visitor>
	Result Visit(const Plan &plan, unsigned int first, Visitor &visit) const
	{
		if (!IsCurrent()) return Retired;
		// VisitReverse also returns true when its visitor stopped after an
		// admitted prefix. Never fall back or advance the caster in that case.
		const bool visited = plan.VisitReverse(first, visit);
		if (!IsCurrent()) return Retired;
		return visited ? Visited : UseTaskList;
	}

	// VisitReverse supplies the last element of a complete, fixed array.
	// Consume that array once, in its original reverse order. A zero
	// advance stops after retirement, never retrying an admitted prefix.
	template<class Plan, class Visitor>
	Result VisitRanges(const Plan &plan, const Visitor &visit) const
	{
		auto consume = [&](const auto &last) {
			const unsigned int size = plan.Size();
			for (unsigned int left = size; left; )
			{
				const unsigned int used = visit(*(&last - (size - left)), left);
				if (!used || used > left || !IsCurrent()) break;
				left -= used;
			}
			return false; // This visitor consumed the whole walk or it retired.
		};
		return Visit(plan, 0, consume);
	}

	template<class Batch>
	bool FlushFirst(Batch &batch) const
	{
		if (!IsCurrent()) return false;
		batch.Flush();
		return IsCurrent();
	}

	template<class Batch>
	bool FlushSecond(Batch &batch) const
	{
		if (!IsCurrent()) return false;
		if (batch.immutable)
		{
			batch.FlushImmutable(true);
			if (!IsCurrent()) return false;
		}
		batch.pending.Flush();
		return IsCurrent();
	}
#endif
};

// A live walk borrows task nodes embedded in the casters. Removing even
// one caster invalidates every prepared cursor. Mark the walk retired
// before unlinking its heads, and pay that cost only once per active walk.
class ShadowTaskTraversal : public ShadowPassWalk
{
public:
	ShadowTaskTraversal(const unsigned int &epoch, unsigned int &activeEpoch)
		: ShadowPassWalk(epoch), active(activeEpoch), started(epoch) { active = started; }
	~ShadowTaskTraversal() { Finish(); }
	void Finish() const { if (active == started) active = 0; }

	template<class Task, class ClearStatic>
	static bool Retire(unsigned int &epoch, unsigned int &activeEpoch,
		Task *&dynamicHead, ClearStatic clearStatic)
	{
		if (!activeEpoch || activeEpoch != epoch) return false;
		activeEpoch = 0;
		render::AdvanceShadowStreamPageGeneration(&epoch);
		dynamicHead = 0;
		clearStatic();
		return true;
	}

private:
	ShadowTaskTraversal(const ShadowTaskTraversal &);
	ShadowTaskTraversal &operator=(const ShadowTaskTraversal &);
	unsigned int &active;
	const unsigned int started;
};

} // namespace rts
