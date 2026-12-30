/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "SkirmishCadence.h"

namespace rts { namespace debris_cadence {

// A newly visible or restored model can first appear between visual steps.
// Pose an unbound model without starting its clock. Even a one-frame ONCE
// animation would otherwise report completion on its first real step.
template<class Render, class Animation>
inline bool HoldPose(Render *model, Animation *animation, bool &posed)
{
	if (skirmish_cadence::AdvanceVisualStep()) return false;
	if (!posed && animation && !model->Peek_Animation())
	{
		model->Set_Animation(animation, 0, Render::ANIM_MODE_MANUAL);
		posed = true;
	}
	return true;
}

template<class Object, class Render>
inline int NextState(int state, int finalState, int frames, Object *object,
	Render *model, bool (*complete)(Render *))
{
	const int minFinalFrames = 3;
	if (state != finalState && object && !object->isAboveTerrain() && frames > minFinalFrames)
		return finalState;
	if (state < finalState && complete(model))
		return state + 1;
	return state;
}

template<class Render, class Animation>
inline bool StartPlayback(Render *model, Animation *animation, bool &posed, bool changed)
{
	const bool restart = posed || changed;
	posed = false;
	return animation && (animation != model->Peek_Animation() || restart);
}

inline bool PlayFinalFX(bool enteredFinal)
{
	// Rebinding the final pose (including after load) is not a new impact.
	return enteredFinal || !skirmish_cadence::VisualStepsActive();
}

} }
