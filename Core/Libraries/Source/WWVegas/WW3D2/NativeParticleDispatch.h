/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
namespace rts { namespace point {

enum class DispatchResult { Fallback, Appended, Submitted };

// Consume a borrowed live table result before any callout. The caller has
// already checked the sorted-buffer capacity for a staged prefix. Only an
// exact append needs no additional reference. All other hits supply one
// owned lookup reference to the group or to the ordinary path.
template<class Group, class Info, class Run, class Emitter, class Texture, class Shader, class Next>
inline DispatchResult DispatchBillboard(Group &group, Info &info, Run &run,
	Emitter &emitter, Texture *texture, const Shader *shader, int count, bool staged, Next &&next)
{
	if (!texture) return DispatchResult::Fallback;
	const bool initialized = texture->Is_Initialized();
	if (staged && initialized && texture == group.Peek_Texture()) return DispatchResult::Appended;
	texture->Add_Ref();
	if (staged || !initialized || !run.ready || run.afterStreak || next()) return DispatchResult::Fallback;
	emitter.texture = texture;
	emitter.shader = shader;
	emitter.count = count;
	// A consumed handoff can reset the manager or lose the draw. The
	// lookup reference belongs to the group even in those cases.
	const bool consumed = group.Try_Render_Particle_Emitter(info, run, emitter);
	emitter.texture = nullptr;
	return consumed ? DispatchResult::Submitted : DispatchResult::Fallback;
}

} }
#endif
