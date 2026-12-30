/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "Lib/DebrisCadence.h"
#include <cassert>

#ifdef RTS_HAS_SKIRMISH_CADENCE
namespace debris_test {

enum { Initial, Flying, Final };

struct Model
{
	enum Mode { ANIM_MODE_MANUAL, Once, Loop };
	int *bound = nullptr;
	int binds = 0;
	Mode mode = ANIM_MODE_MANUAL;
	int *Peek_Animation() { return bound; }
	void Set_Animation(int *animation, float, Mode playback)
	{
		bound = animation;
		mode = playback;
		++binds;
	}
	static bool complete(Model *model)
	{
		// One-frame initial clip. Manual and looping clips never finish.
		return model->mode == Once;
	}
};

struct Debris
{
	Model model;
	int initial = 0, flying = 1;
	int state = Initial, frames = 0, impacts = 0;
	bool posed = false, airborne = false;
	bool isAboveTerrain() const { return airborne; }

	void draw(bool advanced)
	{
		using namespace rts::debris_cadence;
		rts::skirmish_cadence::Current().client(true, advanced);
		int *clips[] = { &initial, &flying, &flying }; // STOP reuses the flying clip.
		if (HoldPose(&model, clips[state], posed)) return;
		const int old = state;
		state = NextState(state, Final, frames, this, &model, Model::complete);
		if (StartPlayback(&model, clips[state], posed, old != state))
		{
			if (state == Final && PlayFinalFX(old != state)) ++impacts;
			model.Set_Animation(clips[state], 0, state == Final ? Model::ANIM_MODE_MANUAL :
				(state == Initial ? Model::Once : Model::Loop));
		}
		++frames;
	}
};

}
#endif

static void TestDebrisCadence()
{
#ifdef RTS_HAS_SKIRMISH_CADENCE
	using namespace debris_test;
	auto &session = rts::skirmish_cadence::Current();
	const auto saved = session;
	session = rts::skirmish_cadence::Session();
	session.started = true;

	Debris d;
	for (int i = 0; i < 9; ++i) d.draw(false);
	assert(d.frames == 0 && d.state == Initial && d.impacts == 0);
	assert(d.model.binds == 1 && d.model.bound == &d.initial && d.posed);
	assert(d.model.mode == Model::ANIM_MODE_MANUAL);

	// A fresh restore of the serialized state before the first advancing
	// draw must reach the same animation as the already posed drawable.
	Debris restored;
	restored.frames = d.frames;
	restored.state = d.state;
	for (int step = 1; step <= 5; ++step)
	{
		d.draw(true);
		restored.draw(true);
		for (int i = 0; i < 7; ++i) d.draw(false);
		assert(d.frames == step && d.frames == restored.frames && !d.posed);
		assert(d.state == (step == 1 ? Initial : step < 5 ? Flying : Final));
		assert(d.state == restored.state && d.model.mode == restored.model.mode);
		assert(d.impacts == (step == 5 ? 1 : 0) && d.impacts == restored.impacts);
	}
	assert(d.model.mode == Model::ANIM_MODE_MANUAL && d.model.binds == 4);
	d.model.bound = nullptr;
	d.draw(true);
	assert(d.impacts == 1 && d.model.bound == &d.flying);

	// A previously invisible model can be restored directly into FINAL.
	Debris landed;
	landed.frames = 12;
	landed.state = Final;
	landed.draw(false);
	landed.draw(true);
	assert(landed.frames == 13 && landed.model.bound == &landed.flying && !landed.impacts);

	Debris flying;
	flying.airborne = true;
	flying.frames = 23;
	flying.state = Flying;
	flying.draw(false);
	flying.draw(true);
	assert(flying.state == Flying && flying.frames == 24 && flying.model.mode == Model::Loop);
	flying.airborne = false;
	flying.draw(false);
	assert(flying.state == Flying && !flying.impacts);
	flying.draw(true);
	assert(flying.state == Final && flying.impacts == 1);

	// Legacy draws advance unconditionally and retain the original rebind FX.
	session.started = false;
	flying.model.bound = nullptr;
	flying.draw(false);
	assert(flying.frames == 26 && flying.impacts == 2);
	session = saved;
#endif
}
