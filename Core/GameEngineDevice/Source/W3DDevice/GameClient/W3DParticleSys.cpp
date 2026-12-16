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

// W3DParticleSys.cpp
// W3D Particle System implementation
// Author: Michael S. Booth, November 2001

#include "Common/GlobalData.h"
#include "Lib/FrameTimingDiagnostics.h"
#include "GameClient/Color.h"
#include "W3DDevice/GameClient/W3DParticleSys.h"
#include "W3DDevice/GameClient/W3DAssetManager.h"
#include "W3DDevice/GameClient/W3DDisplay.h"
#include "W3DDevice/GameClient/HeightMap.h"
#include "W3DDevice/GameClient/W3DSmudge.h"
#include "W3DDevice/GameClient/W3DSnow.h"
#include "W3DDevice/Common/EffectPrepare.h"
#include "Lib/PipelineExecutionPolicy.h"
#include "WW3D2/camera.h"

#if defined(_WIN64)
#include "WW3D2/ww3d.h"
#include "WW3D2/dx8vertexbuffer.h"
#include "WW3D2/vertmaterial.h"
#include "Renderer/RenderGameClient.h"

#include <algorithm>
#include <typeinfo>
#endif


//------------------------------------------------------------------------------ Performance Timers
//#include "Common/PerfMetrics.h"
//#include "Common/PerfTimer.h"

//-------------------------------------------------------------------------------------------------


W3DParticleSystemManager::W3DParticleSystemManager()
{
	m_pointGroup = nullptr;
	m_streakLine = nullptr;
	m_posBuffer = nullptr;
	m_RGBABuffer = nullptr;
	m_sizeBuffer = nullptr;
	m_angleBuffer = nullptr;
	m_readyToRender = false;

	m_onScreenParticleCount = 0;

	m_pointGroup = NEW PointGroupClass();
	//m_streakLine = nullptr;
	m_streakLine = NEW StreakLineClass();

	m_posBuffer = NEW_REF( ShareBufferClass<Vector3>, (MAX_POINTS_PER_GROUP, "W3DParticleSystemManager::m_posBuffer") );
	m_RGBABuffer = NEW_REF( ShareBufferClass<Vector4>, (MAX_POINTS_PER_GROUP, "W3DParticleSystemManager::m_RGBABuffer") );
	m_sizeBuffer = NEW_REF( ShareBufferClass<float>, (MAX_POINTS_PER_GROUP, "W3DParticleSystemManager::m_sizeBuffer") );
	m_angleBuffer = NEW_REF( ShareBufferClass<uint8>, (MAX_POINTS_PER_GROUP, "W3DParticleSystemManager::m_angleBuffer") );
}

W3DParticleSystemManager::~W3DParticleSystemManager()
{
	delete m_pointGroup;

//	W3DDisplay::m_3DScene->Remove_Render_Object( m_streakLine );

	if (m_streakLine)
	{
		REF_PTR_RELEASE(m_streakLine);
	}

	REF_PTR_RELEASE(m_posBuffer);
	REF_PTR_RELEASE(m_RGBABuffer);
	REF_PTR_RELEASE(m_sizeBuffer);
	REF_PTR_RELEASE(m_angleBuffer);
}

void W3DParticleSystemManager::reset()
{
	// GameEngine resets every subsystem before destroying them in reverse
	// registration order. The display owns the graphics runtime, but the
	// particle manager is destroyed later and its reusable render helpers can
	// still retain the last particle textures. Drop those references while the
	// graphics runtime is alive so their eventual destructors never release a
	// stale graphics-runtime object after the renderer has been unloaded.
	if (m_pointGroup != nullptr)
		m_pointGroup->Set_Texture(nullptr);
	if (m_streakLine != nullptr)
		m_streakLine->Set_Texture(nullptr);
	m_readyToRender = false;

	ParticleSystemManager::reset();
}

/**
 * Hack because DoParticles is called from Flush(), which is called
 * multiple times per frame.  We only want to render once.
 * @todo Clean up the flag/Flush hack.
 */
void W3DParticleSystemManager::queueParticleRender()
{
	m_readyToRender = true;
}

/**
 * Nasty hack to render particles last. Called directly by WW3D::Flush()
 */
void DoParticles( RenderInfoClass &rinfo )
{
	if (TheParticleSystemManager)
		TheParticleSystemManager->doParticles(rinfo);
}

static const ShaderClass *getParticleShader(ParticleSystemInfo::ParticleShaderType type)
{
	switch (type)
	{
		case ParticleSystemInfo::ADDITIVE:
			return &ShaderClass::_PresetAdditiveSpriteShader;
		case ParticleSystemInfo::ALPHA:
			return &ShaderClass::_PresetAlphaSpriteShader;
		case ParticleSystemInfo::ALPHA_TEST:
			return &ShaderClass::_PresetATestSpriteShader;
		case ParticleSystemInfo::MULTIPLY:
			return &ShaderClass::_PresetMultiplicativeSpriteShader;
		default:
			return nullptr;
	}
}

#if defined(_WIN64)
static bool canCombineParticleEmitters(TextureClass *texture)
{
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	// Only a regular file texture and the unmapped point material have no
	// per-emitter Apply side effects. Never reuse a published native handle.
	if (!texture || !texture->Is_Initialized() || texture->Is_Procedural() ||
		typeid(*texture) != typeid(TextureClass) ||
		!rts::render::IsNativeGameRendererActive() ||
		rts::render::HasLegacyStatePublicationFailure())
		return false;

	VertexMaterialClass *material =
		VertexMaterialClass::Get_Preset(VertexMaterialClass::PRELIT_DIFFUSE);
	if (!material)
		return false;
	bool unmapped = true;
	for (int stage = 0; stage < MeshBuilderClass::MAX_STAGES; ++stage)
	{
		if (material->Peek_Mapper(stage))
		{
			unmapped = false;
			break;
		}
	}
	material->Release_Ref();
	return unmapped;
#else
	(void)texture;
	return false;
#endif
}
#endif

void W3DParticleSystemManager::doParticles(RenderInfoClass &rinfo)
{
	rts::frame_timing::Scope particleTiming(rts::frame_timing::RendererParticles);

	if (m_readyToRender == false)
		return;

	// external mechanism must tell us when it's OK to render again...
	m_readyToRender = false;

	//reset each frame
	/// @todo lorenzen sez: this should be debug only:
	m_onScreenParticleCount = 0;

 	const FrustumClass & frustum = rinfo.Camera.Get_Frustum();
	AABoxClass bbox;

	//Get a bounding box around our visible universe.  Bounded by terrain and the sky
	//so much tighter fitting volume than what's actually visible.  This will cull
	//particles falling under the ground.

 	TheTerrainRenderObject->getMaximumVisibleBox(frustum, &bbox, TRUE);

	//@todo lorenzen sez: put these in registers for sure
	Real bcX = bbox.Center.X;
	Real bcY = bbox.Center.Y;
	Real bcZ = bbox.Center.Z;
	Real beX = bbox.Extent.X;
	Real beY = bbox.Extent.Y;
	Real beZ = bbox.Extent.Z;

	Vector3 *const batchPositions = m_posBuffer->Get_Array();
	Real *const batchSizes = m_sizeBuffer->Get_Array();
	Vector4 *const batchColors = m_RGBABuffer->Get_Array();
	uint8 *const batchAngles = m_angleBuffer->Get_Array();
#if defined(_WIN64)
	Vector3 stagedPositions[MAX_POINTS_PER_GROUP];
	Real stagedSizes[MAX_POINTS_PER_GROUP];
	Vector4 stagedColors[MAX_POINTS_PER_GROUP];
	uint8 stagedAngles[MAX_POINTS_PER_GROUP];
	Int pendingPointCount = 0;
	const ShaderClass *pendingShader = nullptr;
	const AsciiString *pendingTextureName = nullptr;
	Bool pendingBillboard = FALSE;

	// Native quads have no sorting sphere. Adjacent identical draws feed
	// the same ordered triangle stream to the depth sort, including ties.
	bool pendingSorted = false;
	PointGroupClass::SortedBillboardRun sortedRun;
	const auto flushPointBatch = [&]()
	{
		m_pointGroup->Set_Arrays(m_posBuffer, m_RGBABuffer, nullptr, m_sizeBuffer,
			m_angleBuffer, nullptr, pendingPointCount);
		m_pointGroup->Render(rinfo, pendingSorted ? &sortedRun : nullptr);
		pendingPointCount = 0;
		pendingSorted = false;
	};
#endif

	unsigned int personalities[MAX_POINTS_PER_GROUP];
	ParticleRenderBatch &preparedParticles = m_preparedParticles;
	ParticleRenderBounds particleBounds;
	particleBounds.centerX = bcX;
	particleBounds.centerY = bcY;
	particleBounds.centerZ = bcZ;
	particleBounds.extentX = beX;
	particleBounds.extentY = beY;
	particleBounds.extentZ = beZ;


	m_fieldParticleCount = 0;

	const Bool drawSmudge = TheSmudgeManager && TheSmudgeManager->getHardwareSupport() && TheGlobalData->m_useHeatEffects;

	if (drawSmudge)
	{
		TheSmudgeManager->resetDraw();
	}

	ParticleSystemManager::ParticleSystemList &particleSysList = TheParticleSystemManager->getAllParticleSystems();
	for( ParticleSystemManager::ParticleSystemListIt it = particleSysList.begin(); it != particleSysList.end(); ++it)
	{
		ParticleSystem *sys = (*it);
		if (!sys) {
			continue;
		}

		// only look at particle/point style systems
		if (sys->isUsingDrawables())
			continue;

		// Handle smudge type particles
		if (sys->isUsingSmudge())
		{
			if (!drawSmudge)
				continue;

			for (Particle *p = sys->getFirstParticle(); p; p = p->m_systemNext)
			{
				const Coord3D *pos = p->getPosition();
				Real psize = p->getSize();

				//Cull particle to edges of screen and terrain.
				if (WWMath::Fabs( pos->x - bcX ) > ( beX + psize ) )
					continue;

				if (WWMath::Fabs( pos->y - bcY ) > ( beY + psize ) )
					continue;

				if (WWMath::Fabs( pos->z - bcZ ) > ( beZ + psize ) )
					continue;

				if (Smudge *smudge = TheSmudgeManager->findSmudge(p))
				{
					// The particle is in view. Draw the smudge!
					smudge->m_draw = true;
				}
			}
			continue;
		}

		/// @todo lorenzen sez: declare these outside the sys loop, and put some in registers
		// initialize them here still, of course
		// build W3D particle buffer
		Int count = 0;
		const AsciiString &textureName = sys->getParticleTypeName();
		const ShaderClass *shader = getParticleShader(sys->getShaderType());
		const Bool billboard = sys->shouldBillboard();
		const Bool isStreak = sys->isUsingStreak();
		const Bool isVolume = sys->isUsingVolumeParticles();
		Vector3 *posArray = batchPositions;
		Real *sizeArray = batchSizes;
		Vector4 *RGBAArray = batchColors;
		uint8 *angleArray = batchAngles;

#if defined(_WIN64)
		// Match the immediate draw predicate in PointGroupClass::Render.
		const bool canBatch = m_pointGroup && !isStreak && !isVolume && shader &&
			(!billboard || shader->Get_Dst_Blend_Func() == ShaderClass::DSTBLEND_ZERO ||
			shader->Get_Alpha_Test() != ShaderClass::ALPHATEST_DISABLE || !WW3D::Is_Sorting_Enabled());

		// Only defer a sorted draw for a directly adjacent candidate. No
		// renderer calls or other particle types can intervene in this run.
		const auto hasMatchingNext = [&]()
		{
			auto next = it;
			if (++next == particleSysList.end())
				return false;
			ParticleSystem *other = *next;
			return other && other->m_particleType == ParticleSystemInfo::PARTICLE &&
				other->shouldBillboard() && other->getShaderType() == sys->getShaderType() &&
				other->getParticleTypeName() == textureName;
		};
		const bool stage = pendingPointCount != 0 &&
			(pendingSorted ? !canBatch && sys->m_particleType == ParticleSystemInfo::PARTICLE : canBatch) &&
			pendingShader == shader && pendingBillboard == billboard &&
			*pendingTextureName == textureName;
		if (stage)
		{
			// Gather this emitter independently so its first 512 visible particles
			// still qualify even if the preceding batch has almost filled.
			posArray = stagedPositions;
			sizeArray = stagedSizes;
			RGBAArray = stagedColors;
			angleArray = stagedAngles;
		}
		else if (pendingPointCount != 0)
		{
			// Draw the pending points before admitting another texture or rendering
			// any incompatible emitter.
			rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererParticleSubmit);
			flushPointBatch();
		}
#endif
		const Coord3D *pos;
		const RGBColor *color;
		Real psize;



		// Capture on the owner. Workers never see a Particle or shared W3D array.
		rts::frame_timing::Scope preparationTiming(rts::frame_timing::RendererParticlePrepare);
		Bool prepared = FALSE;
		const unsigned particleCount = sys->getParticleCount();
		if (rts::UseParallelPipelines() && particleCount >= 256 &&
			preparedParticles.initialize(particleCount))
		{
			unsigned captured = 0;
			Particle *particle = sys->getFirstParticle();
			for (; particle != nullptr && captured < particleCount;
				particle = particle->m_systemNext, ++captured)
			{
				ParticleRenderInput &input = preparedParticles.input()[captured];
				const Coord3D *position = particle->getPosition();
				const RGBColor *particleColor = particle->getColor();
				input.x = position->x;
				input.y = position->y;
				input.z = position->z;
				input.size = particle->getSize();
				input.red = particleColor->red;
				input.green = particleColor->green;
				input.blue = particleColor->blue;
				input.alpha = particle->getAlpha();
				input.angle = particle->getAngle();
				input.personality = particle->getPersonality();
			}
			prepared = captured == particleCount && particle == nullptr &&
				preparedParticles.run(particleBounds);
		}
		if (prepared)
		{
			// Stable compaction keeps the first 512 visible particles, field counts,
			// streak personalities and draw order identical to the reference loop.
			for (unsigned index = 0; index < particleCount && count < MAX_POINTS_PER_GROUP; ++index)
			{
				if (!preparedParticles.output()[index].visible)
					continue;
				const ParticleRenderInput &input = preparedParticles.input()[index];
				m_fieldParticleCount += (sys->getPriority() == AREA_EFFECT && sys->m_isGroundAligned != FALSE);
				personalities[count] = input.personality;
				posArray[count].X = input.x;
				posArray[count].Y = input.y;
				posArray[count].Z = input.z;
				sizeArray[count] = input.size;
				RGBAArray[count].X = input.red;
				RGBAArray[count].Y = input.green;
				RGBAArray[count].Z = input.blue;
				RGBAArray[count].W = input.alpha;
				angleArray[count] = static_cast<uint8>(preparedParticles.output()[index].angle);
				++count;
			}
		}

		// Small systems and failed capture/allocation retain the legacy path.
		for (Particle *p = prepared ? nullptr : sys->getFirstParticle(); p; p = p->m_systemNext)
		{
			pos = p->getPosition();
			psize = p->getSize();

			//Cull particle to edges of screen and terrain.
			if (WWMath::Fabs(pos->x - bcX) > (beX + psize))
				continue;

			if (WWMath::Fabs(pos->y - bcY) > (beY + psize))
				continue;

			if (WWMath::Fabs(pos->z - bcZ) > (beZ + psize))
				continue;

			m_fieldParticleCount += ( sys->getPriority() == AREA_EFFECT && sys->m_isGroundAligned != FALSE );

			//@todo lorenzen sez: use pointer arithmetic for these arrays
			personalities[count] = p->getPersonality();

			posArray[count].X = pos->x;
			posArray[count].Y = pos->y;
			posArray[count].Z = pos->z;

			sizeArray[count] = psize;

			color = p->getColor();
			RGBAArray[count].X = color->red;
			RGBAArray[count].Y = color->green;
			RGBAArray[count].Z = color->blue;
			RGBAArray[count].W = p->getAlpha();

			angleArray[count] = (uint8)(p->getAngle() * 255.0f / (2.0f * PI));

			if (++count == MAX_POINTS_PER_GROUP)
				break;
		}

		if ( count == 0 )
		{
#if defined(_WIN64)
			if (pendingSorted)
			{
				preparationTiming.finish();
				rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererParticleSubmit);
				flushPointBatch();
			}
#endif
			continue;	//this system has no particles to render
		}

		preparationTiming.finish();
		rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererParticleSubmit);
#if defined(_WIN64)
		// Keep each emitter whole. In particular, a nearly full batch never
		// reduces the next emitter's independent 512-visible-point limit.
		// Growing the sorted VB restarts its offset. Preserve that boundary
		// and each independent allocation near the 16-bit vertex limit.
		if (stage && (count > MAX_POINTS_PER_GROUP - pendingPointCount ||
			(pendingSorted && !DynamicVBAccessClass::Can_Append_Sorted_Vertices(
				4U * (pendingPointCount + count)))))
			flushPointBatch();

		// Preserve every emitter's real lookup. A name can resolve to a different
		// texture, in which case the old points still own the previous binding.
		TextureClass *texture = W3DDisplay::m_assetManager->Get_Texture(textureName.str());
		if (stage)
		{
			if (pendingPointCount != 0 && (!texture || texture != m_pointGroup->Peek_Texture() ||
				!texture->Is_Initialized()))
				flushPointBatch();

			std::copy_n(stagedPositions, count, batchPositions + pendingPointCount);
			std::copy_n(stagedSizes, count, batchSizes + pendingPointCount);
			std::copy_n(stagedColors, count, batchColors + pendingPointCount);
			std::copy_n(stagedAngles, count, batchAngles + pendingPointCount);
			if (pendingPointCount != 0)
			{
				m_pointGroup->Set_Texture(texture);
				texture->Release_Ref();
				pendingPointCount += count;
				if (pendingPointCount == MAX_POINTS_PER_GROUP || (pendingSorted && !hasMatchingNext()))
					flushPointBatch();
				m_onScreenParticleCount += count;
				continue;
			}
			// A flushed batch left this emitter at offset zero. Use
			// its own texture and the ordinary setup below.
		}

		const bool sortedBillboard = m_pointGroup && !isStreak && !isVolume &&
			billboard && shader && !canBatch && texture && texture->Is_Initialized();
		// A different initialized texture can share the material and shader.
		// Its own Apply, current sampler check and resource admission are mandatory.
		if (!sortedBillboard) sortedRun.ready = false;
#else
		TextureClass *texture = W3DDisplay::m_assetManager->Get_Texture(textureName.str());
#endif
		if (m_streakLine && isStreak && count >= 2)
		{
			m_streakLine->Reset_Line();

			m_streakLine->Set_Texture( texture );
			texture->Release_Ref();//release reference since it's held by streakline
			if (shader)
				m_streakLine->Set_Shader(*shader);

			//UPDATE THE STREAK'S ARRAYS
			m_streakLine->Set_LocsWidthsColors(
				count,
				m_posBuffer->Get_Array(),
				m_sizeBuffer->Get_Array(),
				m_RGBABuffer->Get_Array(),
				&personalities[0]
				);

			//WWASSERT( m_streakLine->Get_Num_Points() == count );

			// This is the happy place for this!
			batchColors[0].X = 0;//eliminates the scissor edge on the trailing edge of the streak
			batchColors[0].Y = 0;
			batchColors[0].Z = 0;
			batchColors[0].W = 0;


			//RENDER STREAK!
			m_streakLine->Render( rinfo );

		}
		else
		{

			WWASSERT( m_pointGroup );

			if ( m_pointGroup ) // this catches the particle and volumeparticle cases
			{
				// render all the systems' particles
				m_pointGroup->Set_Texture( texture );
				texture->Release_Ref();//release reference since it's held by pointGroup
				m_pointGroup->Set_Flag( PointGroupClass::TRANSFORM, true );	// transform to screen space

				if (shader)
					m_pointGroup->Set_Shader(*shader);

				/// @todo Use both QUADS and TRIS for particles
				m_pointGroup->Set_Point_Mode( PointGroupClass::QUADS );
#if defined(_WIN64)
				// Immediate and sorted draws both skip a virtual Apply when combined.
				// Preserve each boundary for derived textures or mapped materials.
				const bool defer = count < MAX_POINTS_PER_GROUP &&
					(canBatch || (sortedBillboard && sys->m_particleType == ParticleSystemInfo::PARTICLE &&
						hasMatchingNext())) && canCombineParticleEmitters(texture);
				if (!defer)
#endif
					m_pointGroup->Set_Arrays(m_posBuffer, m_RGBABuffer, nullptr, m_sizeBuffer,
						m_angleBuffer, nullptr, count);
				m_pointGroup->Set_Billboard(billboard);

				/// @todo Support animated texture particles
				/// @todo lorenzen sez: unimplemented code wastes cpu cycles
				m_pointGroup->Set_Point_Frame( 0 );

#if defined(_WIN64)
				if (defer)
				{
					pendingPointCount = count;
					pendingSorted = sortedBillboard;
					pendingShader = shader;
					pendingTextureName = &textureName;
					pendingBillboard = billboard;
					m_onScreenParticleCount += count;
					continue;
				}
#endif
				const UnsignedInt volumeParticleDepth = sys->getVolumeParticleDepth();
				if (isVolume && volumeParticleDepth > DEFAULT_VOLUME_PARTICLE_DEPTH)
					m_pointGroup->RenderVolumeParticle(rinfo, volumeParticleDepth);
#if defined(_WIN64)
				else if (sortedBillboard)
					m_pointGroup->Render(rinfo, &sortedRun);
#endif
				else
					m_pointGroup->Render(rinfo);

			}
		}


		m_onScreenParticleCount += count;

	/*
		// draw the wind vector for this particle system on the screen
		UnsignedInt width = TheDisplay->getWidth();
		UnsignedInt height = TheDisplay->getHeight();
		Coord3D worldStart, worldEnd;
		ICoord2D pixelStart, pixelEnd;
		sys->getPosition( &worldStart );
		worldEnd.x = Cos( sys->getWindAngle() ) * 50.0f + worldStart.x;
		worldEnd.y = Sin( sys->getWindAngle() ) * 50.0f + worldStart.y;
		worldEnd.z = worldStart.z;
		TheTacticalView->worldToScreen( &worldStart, &pixelStart );
		TheTacticalView->worldToScreen( &worldEnd, &pixelEnd );
		Color colorStart = GameMakeColor( 255, 255, 255, 255 );
		Color colorEnd = GameMakeColor( 255, 128, 128, 255 );
		TheDisplay->drawLine( pixelStart.x, pixelStart.y, pixelEnd.x, pixelEnd.y, 1.0f, colorStart, colorEnd );
	*/


	}

#if defined(_WIN64)
	if (pendingPointCount != 0)
	{
		rts::frame_timing::Scope submissionTiming(rts::frame_timing::RendererParticleSubmit);
		flushPointBatch();
	}
#endif

	TheParticleSystemManager->setOnScreenParticleCount(m_onScreenParticleCount);

	//Draw any particles belonging to weather effects
	if (TheSnowManager)
	{
		((W3DSnowManager *)TheSnowManager)->render(rinfo);
	}

	//Now process screen smudges which are particles that distort the background behind them.
	if(TheSmudgeManager)
	{
		((W3DSmudgeManager *)TheSmudgeManager)->render(rinfo);
	}
}
