/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/LocalMotion.h"

#ifdef RTS_HAS_LOCAL_MOTION
#include "GameClient/Drawable.h"
#include "GameLogic/Object.h"
#include "GameLogic/Module/ContainModule.h"

namespace rts { namespace local_motion {

// Recheck after the client sweep. Update and draw callbacks can change the
// owner, model state, selection or visibility before the scene is submitted.
inline bool Eligible(Object &obj, Drawable &draw)
{
	if (!obj.isKindOf(KINDOF_VEHICLE) || !obj.isLocallyControlled() ||
		obj.getDrawable() != &draw || obj.getLayer() != LAYER_GROUND ||
		obj.isContained() || obj.isDisabled() || obj.isEffectivelyDead() || obj.isAirborneTarget() ||
		obj.isKindOf(KINDOF_AIRCRAFT) || obj.isKindOf(KINDOF_DRONE) ||
		(obj.getContain() && obj.getContain()->getContainCount()) ||
		draw.isSelected() || draw.isDrawableEffectivelyHidden() || draw.getFullyObscuredByShroud() ||
		draw.getStealthLook() != STEALTHLOOK_NONE || draw.getEffectiveOpacity() != 1.0f ||
		!draw.isInstanceIdentity() || draw.getInstanceScale() != 1.0f)
		return false;
	const auto &state = draw.getModelConditionFlags();
	return state.test(MODELCONDITION_MOVING) && !state.test(MODELCONDITION_ATTACKING) &&
		!state.test(MODELCONDITION_FIRING_A) && !state.test(MODELCONDITION_FIRING_B) &&
		!state.test(MODELCONDITION_FIRING_C);
}

} }
#endif
