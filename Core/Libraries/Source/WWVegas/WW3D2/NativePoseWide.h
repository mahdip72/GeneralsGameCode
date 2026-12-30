/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "NativeRawPose.h"
#include "pivot.h"
#include <intrin.h>

namespace rts::animation {

// Both leaves run synchronously on borrowed storage. The baseline
// translation units select the CPU path and own any capture updates.
bool SamplePoseWideAVX2(const PackedRotationInterval *groups, int blocks, float ratio, RawPoseSample *out);
int ApplyPoseWorldAVX2(PivotClass *pivots, int sampled, const RawPoseSample *samples, float scale);

struct PoseCPU
{
	void Query(int leaf, int *words) const { __cpuidex(words, leaf, 0); }
	unsigned long long XState() const { return _xgetbv(0); }
};

template<class CPU>
bool PoseWideSupported(const CPU &cpu)
{
	int words[4];
	cpu.Query(0, words);
	if (words[0] < 7) return false;
	cpu.Query(1, words);
	constexpr unsigned required = (1u << 26) | (1u << 27) | (1u << 28);
	if ((words[2] & required) != required || (cpu.XState() & 6u) != 6u) return false;
	cpu.Query(7, words);
	return (words[1] & (1u << 5)) != 0;
}

inline bool PoseWideAvailable()
{
	static const bool supported = PoseWideSupported(PoseCPU{});
	return supported;
}

inline WidePoseSampler SelectWidePoseSampler()
{
	if (!performance::UseNativeDefaults()) return nullptr;
	static const bool enabled = performance::IsOne(std::getenv("RTS_POSE_WIDE")) && PoseWideAvailable();
	return enabled ? &SamplePoseWideAVX2 : nullptr;
}

inline bool PoseWorldEnabled()
{
	if (!performance::UseNativeDefaults()) return false;
	static const bool enabled = performance::IsOne(std::getenv("RTS_POSE_WORLD")) && PoseWideAvailable();
	return enabled;
}

// Enter only from a dense, sampled update. The first captured or unusual
// bone and its entire suffix use the original loop, including unanimated
// children. Never repeat a captured update or publish a speculative result.
inline int ApplyPoseWorld(PivotClass *pivots, int count, float scale, const RawPoseSample *samples, int sampled,
	const RawPoseSource *source = nullptr)
{
	if (sampled >= 9 && sampled <= 64 && sampled <= count && PoseWorldEnabled() && CanSharePoseRows(scale)) {
		const int first = ApplyPoseWorldAVX2(pivots, sampled, samples, scale);
		if (first < count) {
			// The entry checks have already verified the scale and MXCSR.
			// Preserve the selected owner calculation for the entire suffix.
			if (SharedPoseRowsEnabled())
				ApplyRawPoseRows<false, PoseOffsets::CheckSample>(pivots, count, scale, samples, sampled, AppliedTreePose::All, first);
			else
				ApplyRawPoseRows<false, PoseOffsets::Separate>(pivots, count, scale, samples, sampled, AppliedTreePose::All, first);
		}
		if (auto *stats = PoseLaneCounters::WorldTrace()) {
			++stats->WorldRanges;
			stats->WorldBones += sampled - 1;
			stats->WideWorldBones += first - 1;
		}
		return first - 1;
	}
	ApplyRawPose(pivots, count, scale, samples, sampled, AppliedTreePose::All, source);
	return 0;
}

}
