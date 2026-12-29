/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
namespace rts {

// A complete caster occupies consecutive entries in the forward plan.
// Retain only their ascending mesh indices and the publication identity.
struct ShadowCasterSlice
{
	enum { Capacity = 16, PlanCapacity = 8192 };
	unsigned char keys[Capacity];
	unsigned size = 0, epoch = 0, first = 0, membership = 0;
	unsigned long long generation = 0;

	void Invalidate()
	{
		size = epoch = first = membership = 0;
		generation = 0;
	}

	bool Seed(unsigned mask, unsigned count, unsigned draws, unsigned current,
		unsigned long long token, unsigned ordinal)
	{
		Invalidate();
		if (!current || !token || !count || count > Capacity || (mask >> count) ||
			!draws || draws > count || ordinal > PlanCapacity - draws) return false;

		unsigned shown = 0;
		for (unsigned k = 0; k < count; ++k)
			if (mask & (1u << k)) keys[shown++] = static_cast<unsigned char>(k);
		if (shown != draws) return false;
		size = shown;
		epoch = current;
		first = ordinal;
		membership = mask;
		generation = token;
		return true;
	}

	bool Current(unsigned now, unsigned long long token) const
	{
		return now && now == epoch && token && token == generation && size;
	}

	bool Previous(unsigned now, unsigned long long token, unsigned mask, unsigned draws) const
	{
		return now > 1 && Current(now - 1, token) && membership == mask && size == draws;
	}

	// The caller proved the live source and generation for this callback-free
	// walk. A revoked visit or full run leaves the unconsumed suffix untouched.
	template<class Snapshot, class Run, class Draw, class Task, class Row>
	unsigned Capture(Run &run, const Draw &last, unsigned available, unsigned ordinal,
		unsigned current, const Task *tasks, const Row *rows) const
	{
		if (!current || current != epoch || !generation || !tasks || !rows ||
			ordinal < first || ordinal - first >= size) return 0;
		const unsigned offset = ordinal - first;
		unsigned captured = 0;
		while (captured < available && captured <= offset)
		{
			const unsigned key = keys[offset - captured];
			const Draw &draw = *(&last - captured);
			const Task &task = tasks[key];
			const Row &row = rows[key];
			if (draw.task != &task || task.m_vertexSlot || task.m_indexSlot ||
				!draw.geometry || task.m_volume != draw.geometry ||
				draw.visit <= Snapshot::VisitCapacity || draw.visit != task.m_streamVisit ||
				row.epoch != current || row.slot != draw.visit || !draw.revision ||
				draw.revision != task.m_geometryRevision || row.revision != draw.revision) break;
			const auto *block = Snapshot::ReadTaskVisit(draw.visit, &task, draw.revision, current);
			if (!block || Snapshot::ReadVisit(draw.visit, &task.m_volume->snapshot) != block ||
				block->VertexCount() != row.vertices || block->IndexCount() != row.indices ||
				!run.Append(block, row.world)) break;
			++captured;
		}
		return captured;
	}
};

} // namespace rts
#endif
