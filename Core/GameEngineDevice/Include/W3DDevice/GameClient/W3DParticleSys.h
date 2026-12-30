/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2025 Electronic Arts Inc.
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
**
**	This program is distributed in the hope that it will be useful,
**	but WITHOUT ANY WARRANTY; without even the implied warranty of
**	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
**	GNU General Public License for more details.
**
**	You should have received a copy of the GNU General Public License
**	along with this program.  If not, see <http://www.gnu.org/licenses/>.
*/

////////////////////////////////////////////////////////////////////////////////
//																																						//
//  (c) 2001-2003 Electronic Arts Inc.																				//
//																																						//
////////////////////////////////////////////////////////////////////////////////

// FILE: W3DParticleSys.h /////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////

#pragma once

#include "GameClient/ParticleSys.h"
#include "WW3D2/pointgr.h"
#include "WW3D2/streak.h"
#include "WW3D2/rinfo.h"
#include "WWLib/bittype.h"
#include "W3DDevice/Common/EffectPrepare.h"

//=============================================================================
/** W3D implementation of the game display which is responsible for creating
  * all interaction with the screen and updating the display
	*/
class W3DParticleSystemManager : public ParticleSystemManager
{

public:
	W3DParticleSystemManager();
	virtual ~W3DParticleSystemManager() override;
	virtual void reset() override;
	virtual void doParticles(RenderInfoClass &rinfo) override;
	virtual void queueParticleRender() override;
	///< returns the number of particles shown on screen per frame
	virtual Int getOnScreenParticleCount() override { return m_onScreenParticleCount; }

private:
	enum { MAX_POINTS_PER_GROUP = 512 };

	PointGroupClass *m_pointGroup;							///< the point group that contains all of the particles
	StreakLineClass *m_streakLine;							///< the streak class that contains all of the streaks
	ShareBufferClass<Vector3> *m_posBuffer;			///< array of particle positions
	ShareBufferClass<Vector4> *m_RGBABuffer;		///< array of particle color and alpha
	ShareBufferClass<float> *m_sizeBuffer;			///< array of particle sizes
	ShareBufferClass<uint8> *m_angleBuffer;			///< array of particle orientations
	Bool m_readyToRender;											///< if true, it is OK to render
	ParticleRenderBatch m_preparedParticles;
#if defined(_WIN64)
	struct PointAhead;
	PointAhead *m_pointAhead = nullptr;
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	rts::point::EffectHold *m_effectHold = nullptr;
#endif
	struct StreakAhead;
	StreakAhead *m_streakAhead = nullptr;
	unsigned long long m_resetSerial = 0;
	unsigned long long m_particleFrames = 0;
	unsigned long long m_sortedBatches = 0;
	unsigned long long m_afterStreakBatches = 0;
	unsigned long long m_materialResumeAttempts = 0;
	unsigned long long m_streamSubmissionsAccepted = 0;
	PointGroupClass::BillboardStreamCounters m_billboardCounters;
	PointGroupClass::PointStreamCounters m_pointCounters;
	ParticlePublicationLane::StreamCounters m_quadStreamCounters;
	unsigned long long m_rawViews = 0, m_packedStreaks = 0;
	unsigned long long m_laneStreaks = 0, m_laneMaterials = 0;
	unsigned long long m_laneStreakShaders = 0, m_lanePointShaders = 0;
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	bool m_effectPrep = false;
	unsigned long long m_foldedTextureNames = 0;
	unsigned long long m_streamSpans = 0, m_streamPoints = 0, m_streamWhole = 0, m_sharedNames = 0;
	unsigned long long m_effectEmitters = 0, m_effectInputs = 0;
	unsigned long long m_compactEmitters = 0, m_compactInputs = 0, m_compactVisible = 0;
#endif
#endif
};
