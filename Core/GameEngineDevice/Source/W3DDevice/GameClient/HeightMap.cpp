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

// FILE: Heightmap.cpp ////////////////////////////////////////////////
//-----------------------------------------------------------------------------
//
//                       Westwood Studios Pacific.
//
//                       Confidential Information
//                Copyright (C) 2001 - All Rights Reserved
//
//-----------------------------------------------------------------------------
//
// Project:   RTS3
//
// File name: Heightmap.cpp
//
// Created:   Mark W., John Ahlquist, April/May 2001
//
// Desc:      Draw the terrain and scorchmarks in a scene.
//
//-----------------------------------------------------------------------------

//-----------------------------------------------------------------------------
//         Includes
//-----------------------------------------------------------------------------
#include "W3DDevice/GameClient/HeightMap.h"
#include "Lib/NativePerformance.h"
#include "W3DDevice/Common/HeightMapTerrainPrepare.h"
#include "W3DDevice/Common/HeightMapDynamicLightPrepare.h"
#include "Renderer/RenderSubmissionPolicy.h"

#ifndef USE_FLAT_HEIGHT_MAP // Flat height map uses flattened textures. jba. [3/20/2003]

#include <stddef.h>
#include <stdlib.h>
#include <WW3D2/assetmgr.h>
#include <WW3D2/texture.h>
#include <WWMath/tri.h>
#include <WWMath/colmath.h>
#include <WW3D2/coltest.h>
#include <WW3D2/rinfo.h>
#include <WW3D2/camera.h>
#include "Common/GlobalData.h"
#include "Common/PerfTimer.h"
#include "Lib/PipelineExecutionPolicy.h"
#include "Lib/RenderAssetTiming.h"

#include "GameClient/TerrainVisual.h"
#include "GameClient/View.h"
#include "GameClient/Water.h"

#if defined(_WIN64)
#include <xmmintrin.h>
#include <process.h>
#include <stdio.h>
#include <WW3D2/ww3d.h>
#include "GameLogic/GameLogic.h"
#endif
#include "GameLogic/AIPathfind.h"
#include "GameLogic/TerrainLogic.h"
#include "W3DDevice/GameClient/TerrainTex.h"
#include "W3DDevice/GameClient/W3DDynamicLight.h"
#include "W3DDevice/GameClient/W3DScene.h"
#include "W3DDevice/GameClient/W3DTerrainTracks.h"
#include "W3DDevice/GameClient/W3DBibBuffer.h"
#include "W3DDevice/GameClient/W3DTreeBuffer.h"
#include "W3DDevice/GameClient/W3DPropBuffer.h"
#include "W3DDevice/GameClient/W3DRoadBuffer.h"
#include "W3DDevice/GameClient/W3DBridgeBuffer.h"
#include "W3DDevice/GameClient/W3DWaypointBuffer.h"
#include "W3DDevice/GameClient/WorldHeightMap.h"
#include "W3DDevice/GameClient/W3DShaderManager.h"
#include "W3DDevice/GameClient/W3DShadow.h"
#include "W3DDevice/GameClient/W3DWater.h"
#include "W3DDevice/GameClient/W3DShroud.h"
#include "HeightMapDynamicLightEnvelope.h"
#include "Renderer/RenderGameClient.h"

// Keep the source-level contract explicit without importing the renderer namespace.
using rts::render::GAME_BUFFER_TYPE_DYNAMIC_IMMEDIATE;
using rts::render::GAME_COLOR_WRITE_BLUE;
using rts::render::GAME_COLOR_WRITE_GREEN;
using rts::render::GAME_COLOR_WRITE_RED;
using rts::render::GAME_RENDER_STATE_COLOR_WRITE_MASK;
using rts::render::GAME_RENDER_STATE_TEXTURE_FACTOR;
using rts::render::GAME_TEXTURE_ARGUMENT_FACTOR;
using rts::render::GAME_TEXTURE_STAGE_COLOR_ARGUMENT2;
using rts::render::GAME_TRANSFORM_WORLD;
using rts::render::GAME_VERTEX_XYZNDUV2;
using rts::render::GAME_VERTEX_XYZNUV2;

#include "WW3D2/light.h"
#include "WW3D2/scene.h"
#include "W3DDevice/GameClient/W3DPoly.h"
#include "W3DDevice/GameClient/W3DCustomScene.h"

#include "Common/UnitTimings.h" //Contains the DO_UNIT_TIMINGS define jba.


#define no_OPTIMIZED_HEIGHTMAP_LIGHTING	01
// Doesn't work well.  jba.

HeightMapRenderObjClass *TheHeightMap = nullptr;
//-----------------------------------------------------------------------------
//         Private Data
//-----------------------------------------------------------------------------
#define SC_DETAIL_BLEND ( SHADE_CNST(ShaderClass::PASS_LEQUAL, ShaderClass::DEPTH_WRITE_ENABLE, ShaderClass::COLOR_WRITE_ENABLE, ShaderClass::SRCBLEND_ONE, \
	ShaderClass::DSTBLEND_ZERO, ShaderClass::FOG_DISABLE, ShaderClass::GRADIENT_MODULATE, ShaderClass::SECONDARY_GRADIENT_DISABLE, ShaderClass::TEXTURING_ENABLE, \
	ShaderClass::ALPHATEST_DISABLE, ShaderClass::CULL_MODE_ENABLE, ShaderClass::DETAILCOLOR_SCALE, ShaderClass::DETAILALPHA_DISABLE) )

static ShaderClass detailOpaqueShader(SC_DETAIL_BLEND);

#define DEFAULT_MAX_FRAME_EXTRABLEND_TILES		256	//default number of terrain tiles rendered per call (must fit in one VB)
#define DEFAULT_MAX_MAP_EXTRABLEND_TILES		2048	//default size of array allocated to hold all map extra blend tiles.
#define DEFAULT_MAX_BATCH_SHORELINE_TILES		512	//maximum number of terrain tiles rendered per call (must fit in one VB)
#define DEFAULT_MAX_MAP_SHORELINE_TILES		4096	//default size of array allocated to hold all map shoreline tiles.

#define ADJUST_FROM_INDEX_TO_REAL(k) ((k-m_map->getBorderSizeInline())*MAP_XY_FACTOR)
inline Int IABS(Int x) {	if (x>=0) return x; return -x;};

struct HeightMapRenderObjClass::DynamicSources :
	HeightMapDynamicLightSources<MAX_ENABLED_DYNAMIC_LIGHTS> {};

#if defined(_WIN64)
#if defined(RTS_W3D_TILE_CAPTURE) && !defined(USE_NORMALS) && !OPTIMIZED_HEIGHTMAP_LIGHTING
#define RTS_W3D_TILE_INPUTS
static bool useTileInputs()
{
	static const bool enabled = rts::performance::IsOne(rts::performance::Option("RTS_TILE_INPUTS"));
	return enabled;
}
#endif

struct HeightMapRenderObjClass::DynamicTileInputs :
	HeightMapDynamicLightPublication<HeightMapTerrainWindow, MAX_ENABLED_DYNAMIC_LIGHTS>
{
#if defined(RTS_W3D_TILE_INPUTS)
	HeightMapDynamicLightVertexBounds vertexBounds;
#endif
};

// Diagnostic totals count prepared tile publications on the game owner.
// No per-frame file I/O, and no reliance on the Zero Hour default switch.
struct TerrainLightTransferTotals
{
	unsigned long long calls = 0, failed = 0, fullRequired = 0, unchanged = 0;
	unsigned long long envelopeBytes = 0, submittedBytes = 0, changedColors = 0;

	void record(bool ok, const rts::render::NativeTerrainLightReceipt &receipt, unsigned envelope)
	{
		++calls;
		if (!ok) { ++failed; return; }
		if (!receipt.stable) ++fullRequired;
		if (!receipt.submitted) ++unchanged;
		envelopeBytes += (receipt.stable ? envelope : HEIGHTMAP_VERTEX_NUM) * sizeof(VERTEX_FORMAT);
		submittedBytes += receipt.submitted * sizeof(VERTEX_FORMAT);
		changedColors += receipt.changed;
	}

	~TerrainLightTransferTotals()
	{
		const char *directory = getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		if (!directory || !*directory) return;
		char path[512];
		const int length = snprintf(path, sizeof(path), "%s\\terrain-light-%d.csv", directory, _getpid());
		if (length <= 0 || length >= int(sizeof(path))) return;
		if (FILE *file = fopen(path, "wx"))
		{
			fprintf(file, "calls,failed,full_required,unchanged,envelope_bytes,submitted_bytes,changed_colors\n"
				"%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
				calls, failed, fullRequired, unchanged, envelopeBytes, submittedBytes, changedColors);
			fclose(file);
		}
	}
};

static bool FastTerrainLightEnabled()
{
	static const bool enabled = []() {
		const char *value = rts::performance::Option("RTS_TERRAIN_FAST_LIGHT");
		return value && value[0] == '1' && !value[1];
	}();
	return enabled;
}

enum class TerrainTileStatus { Write, Current, Failed };

static TerrainTileStatus CheckTerrainLightTile(DX8VertexBufferClass *buffer,
	unsigned stride, unsigned generation)
{
	// Preserve the lock's rigid ordering barrier, even if the write is empty.
	if (rts::render::FlushGameRigidDraws() != rts::render::RENDER_RESULT_OK)
		return TerrainTileStatus::Failed;
	rts::render::GpuHandle validated;
	if (buffer && !buffer->Engine_Refs() && buffer->Get_Generation() == generation &&
		buffer->Get_Vertex_Count() == HEIGHTMAP_VERTEX_NUM &&
		buffer->FVF_Info().Get_FVF_Size() == stride &&
		buffer->Can_Preserve_Default_Vertices(stride, HEIGHTMAP_VERTEX_NUM) &&
		buffer->Acquire_Native_Vertex_Buffer(stride, 0, 0, HEIGHTMAP_VERTEX_NUM, &validated))
		return TerrainTileStatus::Current;
	return TerrainTileStatus::Write;
}

// A successful full-tile publication ties these exact worker inputs to one
// native VB generation. The static backup alone cannot prove a match because
// dynamic lights write the VB independently. Never cache a partial publication.
struct HeightMapRenderObjClass::StaticTileInputs
{
	enum { MaxSceneLights = 32 };
	unsigned generation;
	bool hasWindow;
	HeightMapTerrainWindow window;
	unsigned floatControl;
	HeightMapTerrainSnapshot key;
	HeightMapTerrainGlobalLight globals[HEIGHTMAP_TERRAIN_MAX_GLOBAL_LIGHTS];
	HeightMapTerrainSceneLight scene[MaxSceneLights];
	HeightMapTerrainCellInput cells[VERTEX_BUFFER_TILE_LENGTH * VERTEX_BUFFER_TILE_LENGTH];

	bool matches(const HeightMapTerrainSnapshot &s, unsigned control,
		const HeightMapTerrainCellInput *reusedCells) const
	{
		// Batch initialization zeroes the PODs, including padding. Normalize
		// allocation addresses and compare the pointees in capture order.
		HeightMapTerrainSnapshot current;
		memcpy(&current, &s, sizeof(current));
		current.cells = nullptr;
		current.globalLights = nullptr;
		current.sceneLights = nullptr;
		return control == floatControl && !memcmp(&key, &current, sizeof(key)) &&
			(!s.globalLightCount || !memcmp(globals, s.globalLights,
				s.globalLightCount * sizeof(globals[0]))) &&
			(!s.sceneLightCount || !memcmp(scene, s.sceneLights,
				s.sceneLightCount * sizeof(scene[0]))) &&
			(reusedCells ? reusedCells == cells : !memcmp(cells, s.cells, sizeof(cells)));
	}

	void remember(const HeightMapTerrainSnapshot &s, unsigned control, unsigned version)
	{
		memcpy(&key, &s, sizeof(key));
		key.cells = nullptr;
		key.globalLights = nullptr;
		key.sceneLights = nullptr;
		if (s.globalLightCount)
			memcpy(globals, s.globalLights, s.globalLightCount * sizeof(globals[0]));
		if (s.sceneLightCount)
			memcpy(scene, s.sceneLights, s.sceneLightCount * sizeof(scene[0]));
		memcpy(cells, s.cells, sizeof(cells));
		floatControl = control;
		generation = version;
	}
};
#endif

class RadarTerrainConsumerLeaseScope
{
public:
	RadarTerrainConsumerLeaseScope(RadarTerrainPrepareService &service,
		Bool &held)
		: m_service(service), m_held(held)
	{
	}

	~RadarTerrainConsumerLeaseScope()
	{
		if (m_held)
			m_service.release(4);
	}

private:
	RadarTerrainConsumerLeaseScope(const RadarTerrainConsumerLeaseScope &);
	RadarTerrainConsumerLeaseScope &operator=(
		const RadarTerrainConsumerLeaseScope &);

	RadarTerrainPrepareService &m_service;
	Bool &m_held;
};

//-----------------------------------------------------------------------------
//         Private Functions
//-----------------------------------------------------------------------------

//=============================================================================
// HeightMapRenderObjClass::freeIndexVertexBuffers
//=============================================================================
/** Frees the w3d resources used to draw the terrain. */
//=============================================================================
void HeightMapRenderObjClass::freeIndexVertexBuffers()
{
	REF_PTR_RELEASE(m_indexBuffer);

	if (m_vertexBufferTiles) {
		for (int i=0; i<m_numVertexBufferTiles; i++)
			REF_PTR_RELEASE(m_vertexBufferTiles[i]);
		delete[] m_vertexBufferTiles;
		m_vertexBufferTiles = nullptr;
	}

#if defined(_WIN64)
	delete[] m_staticTileInputs;
	m_staticTileInputs = nullptr;
	delete[] m_dynamicTileInputs;
	m_dynamicTileInputs = nullptr;
#endif
	delete[] m_vertexBufferBackup;
	m_vertexBufferBackup = nullptr;

	m_numVertexBufferTiles = 0;
}

//=============================================================================
// HeightMapRenderObjClass::freeMapResources
//=============================================================================
/** Frees the w3d resources used to draw the terrain. */
//=============================================================================
Int HeightMapRenderObjClass::freeMapResources()
{
	BaseHeightMapRenderObjClass::freeMapResources();
	m_dynamicLightBatch.reset();
	freeIndexVertexBuffers();

	return 0;
}

//=============================================================================

DX8VertexBufferClass *HeightMapRenderObjClass::getVertexBufferTile(Int x, Int y)
{
	return m_vertexBufferTiles[y*m_numVBTilesX+x];
}

//=============================================================================
VERTEX_FORMAT *HeightMapRenderObjClass::getVertexBufferBackup(Int x, Int y)
{
	return m_vertexBufferBackup + y*m_numVBTilesX*HEIGHTMAP_VERTEX_NUM + x*HEIGHTMAP_VERTEX_NUM;
}

//=============================================================================
// HeightMapRenderObjClass::doTheDynamicLight
//=============================================================================
/** Calculates the diffuse lighting as affected by dynamic lighting. */
//=============================================================================
UnsignedInt HeightMapRenderObjClass::doTheDynamicLight(VERTEX_FORMAT *vb, VERTEX_FORMAT *vbMirror, Vector3*light, Vector3*normal,  W3DDynamicLight *pLights[], Int numLights)
{
#ifdef USE_NORMALS
	return;
#else
	Real shadeR, shadeG, shadeB;
	Int diffuse = vbMirror->diffuse;
#ifdef RTS_DEBUG
	//vbMirror->diffuse += 30;	// Shows which vertexes are geting touched by dynamic light. debug only.
#endif

	// (gth) avoiding the extra divides (compiler unfortunately didn't do this automatically...)
	const float oo255 = (1.0f/255.0f);
	shadeR = ((diffuse>>16)&0x00FF) * oo255;
	shadeG = ((diffuse>>8)&0x00FF) * oo255;
	shadeB = (diffuse&0x00FF) * oo255;

	Int alpha = (diffuse>>24)&0x00FF;
	Int k;
	for (k=0; k<numLights; k++) {
		W3DDynamicLight *pLight = pLights[k];
		if (!pLight->isEnabled()) {
			continue; // he is turned off.
		}
		Vector3 lightDirection(vbMirror->x, vbMirror->y, vbMirror->z);
		Real factor = 1.0f;
		switch(pLight->Get_Type()) {
		case LightClass::POINT:
		case LightClass::SPOT: {
				Vector3 lightLoc = pLight->Get_Position();
				lightDirection -= lightLoc;
				double range, midRange;
				pLight->Get_Far_Attenuation_Range(midRange, range);
				Real dist = lightDirection.Length();
				if (dist >= range) continue;
				if (midRange < 0.1) continue;
				factor = 1.0f - (dist - midRange) / (range - midRange);
				factor = WWMath::Clamp(factor,0.0f,1.0f);

				// (gth) normalize here since we have the length
				lightDirection /= dist;
			}
			break;
		case LightClass::DIRECTIONAL:
			pLight->Get_Spot_Direction(lightDirection);
			factor = 1.0;
			break;
		};

		// (gth) unneeded due to above normalization
		//lightDirection.Normalize();

		Vector3 lightRay(-lightDirection.X, -lightDirection.Y, -lightDirection.Z);
		Real shade = Vector3::Dot_Product(lightRay, *normal);
		shade *= factor;
		Vector3 diffuse;
		pLight->Get_Diffuse(&diffuse);
		Vector3 ambient;
		pLight->Get_Ambient(&ambient);
		if (shade > 1.0) shade = 1.0;
		if(shade < 0.0f) shade = 0.0f;
		shadeR += shade*diffuse.X;
		shadeG += shade*diffuse.Y;
		shadeB += shade*diffuse.Z;
		shadeR += factor*ambient.X;
		shadeG += factor*ambient.Y;
		shadeB += factor*ambient.Z;

	}
	if (shadeR > 1.0) shadeR = 1.0;
	if(shadeR < 0.0f) shadeR = 0.0f;
	if (shadeG > 1.0) shadeG = 1.0;
	if(shadeG < 0.0f) shadeG = 0.0f;
	if (shadeB > 1.0) shadeB = 1.0;
	if(shadeB < 0.0f) shadeB = 0.0f;
	shadeR*=255.0f;
	shadeG*=255.0f;
	shadeB*=255.0f;

//	(gth) faster float to int conversion, return the result so we can re-use it.
//	vb->diffuse=REAL_TO_INT(shadeB) | (REAL_TO_INT(shadeG) << 8) | (REAL_TO_INT(shadeR) << 16) | ((int)alpha << 24);
	UnsignedInt light_val = WWMath::Float_To_Int_Chop(shadeB) | (WWMath::Float_To_Int_Chop(shadeG) << 8) | (WWMath::Float_To_Int_Chop(shadeR) << 16) | ((int)alpha << 24);
	vb->diffuse = light_val;
	return light_val;

#endif
}

//=============================================================================
// HeightMapRenderObjClass::getXWithOrigin
//=============================================================================
/** Gets the x index that corresponds to the data.  For example, if the columns
are shifted by 3, index 3 is actually the first row of polygons, or 0.  Yes it
is confusing, but it makes sliding the map 10x faster.  */
//=============================================================================
Int HeightMapRenderObjClass::getXWithOrigin(Int x)
{
	const Int xMax = m_x-1;
	x -= m_originX;
	if (x < 0) x += xMax;
	if (x >= xMax) x -= xMax;
	if (x < 0) { DEBUG_CRASH(("X out of range.")); x = 0; }
	if (x >= xMax) { DEBUG_CRASH(("X out of range.")); x = xMax; }
	return x;
}

//=============================================================================
// HeightMapRenderObjClass::getYWithOrigin
//=============================================================================
/** Gets the y index that corresponds to the data.  For example, if the rows
are shifted by 3, index 3 is actually the first row of polygons, or 0.  Yes it
is confusing, but it makes sliding the map 10x faster.  */
//=============================================================================
Int HeightMapRenderObjClass::getYWithOrigin(Int y)
{
	const Int yMax = m_y-1;
	y -= m_originY;
	if (y < 0) y += yMax;
	if (y >= yMax) y -= yMax;
	if (y < 0) { DEBUG_CRASH(("Y out of range.")); y = 0; }
	if (y >= yMax) { DEBUG_CRASH(("Y out of range.")); y = yMax; }
	return y;
}

//=============================================================================
// HeightMapRenderObjClass::updateVB
//=============================================================================
/** Update a rectangular block of the given Vertex Buffer.
data is expected to be an array same dimensions as current heightmap
mapped into this VB.
*/
//=============================================================================
void HeightMapRenderObjClass::applyHeightMapTerrainDiagnostics(
	HeightMapTerrainVertex *vertices, Int mapX, Int mapY, Int xCoord, Int yCoord,
	WorldHeightMap *pMap)
{
	if (!vertices || !pMap || !m_showImpassableAreas)
		return;

	DEBUG_ASSERTCRASH(PATHFIND_CELL_SIZE_F == MAP_XY_FACTOR, ("Pathfind must be terrain cell size, or this code needs reworking.  John A."));
	Real borderHiX = (pMap->getXExtent()-2*pMap->getBorderSizeInline())*MAP_XY_FACTOR;
	Real borderHiY = (pMap->getYExtent()-2*pMap->getBorderSizeInline())*MAP_XY_FACTOR;
	Bool border = vertices[0].x == -MAP_XY_FACTOR || vertices[0].y == -MAP_XY_FACTOR;
	Bool cliffMapped = pMap->isCliffMappedTexture(mapX, mapY);
	if (vertices[0].x == borderHiX)
		border = true;
	if (vertices[0].y == borderHiY)
		border = true;
	Bool isCliff = pMap->getCliffState(xCoord, yCoord) || showAsVisibleCliff(xCoord, yCoord);

	if (isCliff || border || cliffMapped)
	{
		Int cellX, cellY;
		for (cellX=0; cellX<2; cellX++)
		{
			for (cellY=0; cellY<2; cellY++)
			{
				Int vertex = cellX+2*cellY;
				if (border)
				{
					Bool doBorder = false;
					if (vertices[vertex].y >= 0 && vertices[vertex].y <= borderHiY)
					{
						if (vertices[vertex].x == 0 || vertices[vertex].x == borderHiX)
							doBorder = true;
					}
					if (vertices[vertex].x >= 0 && vertices[vertex].x <= borderHiX)
					{
						if (vertices[vertex].y == 0 || vertices[vertex].y == borderHiY)
							doBorder = true;
					}
					if (doBorder)
						vertices[vertex].diffuse &= 0xFF0000ff;
				}
				else if (isCliff)
				{
					vertices[vertex].diffuse &= 0xFFFF0000;
				}
				if (cliffMapped && vertex==0)
				{
					vertices[vertex].diffuse &= 0xFF000000;
					vertices[vertex].diffuse |= 0xff00;
				}
			}
		}
	}
}

Bool HeightMapRenderObjClass::captureHeightMapTerrainBatch(
	HeightMapTerrainBatch &batch, const HeightMapTerrainCellInput *cachedCells,
	Int x0, Int y0, Int x1, Int y1,
	Int originX, Int originY, WorldHeightMap *pMap,
	RefRenderObjListIterator *pLightsIterator)
{
	rts::render_asset_timing::Scope captureTiming("terrain-tile-capture");
	unsigned sceneLightCount = 0;
	Int globalLightCount;
	unsigned cellIndex = 0;
	unsigned sceneLightIndex = 0;
	Int j;
	HeightMapTerrainRgb terrainAmbient;

	if (!pMap || !TheGlobalData || x0 >= x1 || y0 >= y1 ||
		x0 < originX || y0 < originY ||
		x1 > originX + VERTEX_BUFFER_TILE_LENGTH ||
		y1 > originY + VERTEX_BUFFER_TILE_LENGTH)
		return false;

	if (pLightsIterator)
	{
		for (pLightsIterator->First(); !pLightsIterator->Is_Done();
			pLightsIterator->Next())
		{
			if (sceneLightCount == UINT_MAX)
				return false;
			++sceneLightCount;
		}
	}

	globalLightCount = TheGlobalData->m_numGlobalLights;
	if (globalLightCount < 0 || globalLightCount > HEIGHTMAP_TERRAIN_MAX_GLOBAL_LIGHTS ||
#if defined(_WIN64)
		!batch.beginCapture(static_cast<unsigned>(x1-x0), static_cast<unsigned>(y1-y0),
			static_cast<unsigned>(globalLightCount), sceneLightCount, cachedCells != nullptr))
#else
		!batch.initialize(static_cast<unsigned>(x1-x0),
			static_cast<unsigned>(y1-y0), static_cast<unsigned>(globalLightCount),
			sceneLightCount))
#endif
		return false;

	terrainAmbient.red = TheGlobalData->m_terrainAmbient[0].red;
	terrainAmbient.green = TheGlobalData->m_terrainAmbient[0].green;
	terrainAmbient.blue = TheGlobalData->m_terrainAmbient[0].blue;
	if (!batch.setParameters(MAP_XY_FACTOR, MAP_HEIGHT_SCALE,
		terrainAmbient, m_useDepthFade ? 1 : 0,
		m_depthFade.X, m_depthFade.Y, m_depthFade.Z,
		TheGlobalData->m_waterPositionZ))
	{
		return false;
	}
	for (Int lightIndex=0; lightIndex<globalLightCount; ++lightIndex)
	{
		const Coord3D &lightPos = TheGlobalData->m_terrainLightPos[lightIndex];
		batch.globalLights()[lightIndex].rayX = -lightPos.x;
		batch.globalLights()[lightIndex].rayY = -lightPos.y;
		batch.globalLights()[lightIndex].rayZ = -lightPos.z;
		batch.globalLights()[lightIndex].diffuse.red =
			TheGlobalData->m_terrainDiffuse[lightIndex].red;
		batch.globalLights()[lightIndex].diffuse.green =
			TheGlobalData->m_terrainDiffuse[lightIndex].green;
		batch.globalLights()[lightIndex].diffuse.blue =
			TheGlobalData->m_terrainDiffuse[lightIndex].blue;
	}

	if (pLightsIterator)
	{
		pLightsIterator->First();
		while (!pLightsIterator->Is_Done())
		{
			LightClass *pLight = (LightClass *)pLightsIterator->Peek_Obj();
			HeightMapTerrainSceneLight *captured;
			Vector3 position;
			Vector3 direction;
			Vector3 diffuse;
			Vector3 ambient;
			if (!pLight || sceneLightIndex >= sceneLightCount)
				return false;
			captured = &batch.sceneLights()[sceneLightIndex];
			captured->type = static_cast<unsigned>(pLight->Get_Type());
			position = pLight->Get_Position();
			captured->positionX = position.X;
			captured->positionY = position.Y;
			captured->positionZ = position.Z;
			direction = pLight->Get_Transform().Get_Z_Vector();
			captured->directionX = direction.X;
			captured->directionY = direction.Y;
			captured->directionZ = direction.Z;
			captured->range = 0.0;
			captured->midRange = 0.0;
			if (captured->type == HEIGHTMAP_TERRAIN_LIGHT_POINT ||
				captured->type == HEIGHTMAP_TERRAIN_LIGHT_SPOT)
			{
				pLight->Get_Far_Attenuation_Range(captured->midRange,
					captured->range);
			}
			pLight->Get_Diffuse(&diffuse);
			pLight->Get_Ambient(&ambient);
			captured->diffuse.red = diffuse.X;
			captured->diffuse.green = diffuse.Y;
			captured->diffuse.blue = diffuse.Z;
			captured->ambient.red = ambient.X;
			captured->ambient.green = ambient.Y;
			captured->ambient.blue = ambient.Z;
			++sceneLightIndex;
			pLightsIterator->Next();
		}
	}
	if (sceneLightIndex != sceneLightCount)
		return false;

#if defined(_WIN64)
	// Scene lights and parameters above are always captured afresh. The
	// normal snapshot, generation and native-resource checks still apply.
	if (cachedCells)
	{
		// The height window already identified the exact retained cell array.
		// Leave the batch incomplete until we know its workers need a copy.
		rts::render_asset_timing::markEvent(TheGameLogic ? TheGameLogic->getFrame() : 0,
			"terrain-tile-capture-reused");
		return true;
	}
#else
	(void)cachedCells;
#endif
	for (j=y0; j<y1; ++j)
	{
		const Int mapY = getYWithOrigin(j);
		Int topY = mapY-1;
		if (topY < -pMap->getDrawOrgY())
			topY = -pMap->getDrawOrgY();
		Int bottomY = getYWithOrigin(j+1)+1;
		if (bottomY >= pMap->getYExtent()-pMap->getDrawOrgY())
			bottomY = pMap->getYExtent()-pMap->getDrawOrgY()-1;
		for (Int i=x0; i<x1; ++i)
		{
			const Int mapX = getXWithOrigin(i);
			Int leftX = mapX-1;
			if (leftX < -pMap->getDrawOrgX())
				leftX = -pMap->getDrawOrgX();
			Int rightX = getXWithOrigin(i+1)+1;
			if (rightX >= pMap->getXExtent()-pMap->getDrawOrgX())
				rightX = pMap->getXExtent()-pMap->getDrawOrgX()-1;
			Real U[4], V[4], UA[4], VA[4];
			UnsignedByte alpha[4];
			Bool flipForBlend = false;
			pMap->getUVData(mapX, mapY, U, V);
			pMap->getAlphaUVData(mapX, mapY, UA, VA, alpha,
				&flipForBlend);
			if (!CaptureHeightMapTerrainCellInput(batch.cells()[cellIndex],
					pMap->getDataPtr(), static_cast<unsigned>(pMap->getXExtent()),
					static_cast<unsigned>(pMap->getYExtent()),
					pMap->getDrawOrgX(), pMap->getDrawOrgY(), mapX, mapY,
					leftX, rightX, topY, bottomY,
					mapX + pMap->getDrawOrgX(), mapY + pMap->getDrawOrgY(),
					pMap->getBorderSizeInline(), MAP_XY_FACTOR,
					U, V, UA, VA, alpha, flipForBlend ? 1 : 0))
				return false;
			++cellIndex;
		}
	}
	return cellIndex == batch.snapshot().cellCount && batch.markComplete();
}

Int HeightMapRenderObjClass::updateVB(
	DX8VertexBufferClass *pVB, VERTEX_FORMAT *data, Int x0, Int y0,
	Int x1, Int y1, Int originX, Int originY, WorldHeightMap *pMap,
	RefRenderObjListIterator *pLightsIterator)
{
	return updateVBSerial(pVB, data, x0, y0, x1, y1, originX, originY,
		pMap, pLightsIterator);
}

Int HeightMapRenderObjClass::updateVBWithTerrainPreparation(
	HeightMapTerrainBatch &batch,
	DX8VertexBufferClass *pVB, VERTEX_FORMAT *data, Int x0, Int y0, Int x1,
	Int y1, Int originX, Int originY, WorldHeightMap *pMap,
	RefRenderObjListIterator *pLightsIterator,
	RadarTerrainPrepareService *service, Bool *leaseHeld)
{
#if defined(_WIN64)
	StaticTileInputs *tile = m_staticTileInputs ?
		&m_staticTileInputs[(originY / VERTEX_BUFFER_TILE_LENGTH) * m_numVBTilesX +
			originX / VERTEX_BUFFER_TILE_LENGTH] : nullptr;
	const unsigned previousGeneration = tile ? tile->generation : 0;
	if (tile)
		tile->generation = 0; // All fallback and failure exits invalidate reuse.
	if (m_dynamicTileInputs)
		m_dynamicTileInputs[(originY / VERTEX_BUFFER_TILE_LENGTH) * m_numVBTilesX +
			originX / VERTEX_BUFFER_TILE_LENGTH].generation = 0;
#endif
	const unsigned width = x1 > x0 ? static_cast<unsigned>(x1-x0) : 0;
	const unsigned height = y1 > y0 ? static_cast<unsigned>(y1-y0) : 0;
	const unsigned destinationRowStrideBytes =
		VERTEX_BUFFER_TILE_LENGTH * HEIGHTMAP_TERRAIN_VERTEX_COUNT *
		static_cast<unsigned>(sizeof(VERTEX_FORMAT));
	const unsigned destinationCapacityBytes =
		VERTEX_BUFFER_TILE_LENGTH * VERTEX_BUFFER_TILE_LENGTH *
		HEIGHTMAP_TERRAIN_VERTEX_COUNT *
		static_cast<unsigned>(sizeof(VERTEX_FORMAT));
	Bool hardwareReady = false;
	bool ranParallel = false;
	if (sizeof(VERTEX_FORMAT) != sizeof(HeightMapTerrainVertex) ||
		offsetof(VERTEX_FORMAT, x) != offsetof(HeightMapTerrainVertex, x) ||
		offsetof(VERTEX_FORMAT, y) != offsetof(HeightMapTerrainVertex, y) ||
		offsetof(VERTEX_FORMAT, z) != offsetof(HeightMapTerrainVertex, z) ||
		offsetof(VERTEX_FORMAT, diffuse) !=
			offsetof(HeightMapTerrainVertex, diffuse) ||
		offsetof(VERTEX_FORMAT, u1) != offsetof(HeightMapTerrainVertex, u1) ||
		offsetof(VERTEX_FORMAT, v1) != offsetof(HeightMapTerrainVertex, v1) ||
		offsetof(VERTEX_FORMAT, u2) != offsetof(HeightMapTerrainVertex, u2) ||
		offsetof(VERTEX_FORMAT, v2) != offsetof(HeightMapTerrainVertex, v2))
		return updateVBSerial(pVB, data, x0, y0, x1, y1, originX, originY,
			pMap, pLightsIterator);
	REF_PTR_SET(m_map, pMap);
	const HeightMapTerrainCellInput *cachedCells = nullptr;
#if defined(_WIN64)
	HeightMapTerrainWindow window;
	bool haveWindow = false;
#ifndef EVAL_TILING_MODES
	// In game, texture indices, blend/cliff metadata and atlas layout are
	// fixed for the retained atlas lifetime. Both UV paths additionally
	// consult the four corner heights and the cliff-adjustment option.
	// World Builder edits these tables in place and always recaptures.
	if (tile && pMap && m_treeBuffer && m_stageZeroTexture && TheGlobalData &&
		!TheGlobalData->m_isWorldBuilder && !m_showImpassableAreas &&
		x0 == originX && y0 == originY &&
		width == HeightMapTerrainWindow::Length && height == HeightMapTerrainWindow::Length &&
		width == VERTEX_BUFFER_TILE_LENGTH && height == VERTEX_BUFFER_TILE_LENGTH)
	{
		const Int dx = pMap->getDrawOrgX(), dy = pMap->getDrawOrgY();
		haveWindow = window.capture(pMap->getDataPtr(), pMap->getXExtent(),
			pMap->getYExtent(), getXWithOrigin(x0)+dx, getYWithOrigin(y0)+dy,
			getXWithOrigin(x1-1)+dx, getYWithOrigin(y1-1)+dy,
			getXWithOrigin(x1)+dx, getYWithOrigin(y1)+dy,
			pMap->getBorderSizeInline(), TheGlobalData->m_adjustCliffTextures != 0);
		if (haveWindow && previousGeneration && tile->hasWindow &&
			tile->floatControl == (_mm_getcsr() & ~0x3fu) &&
			tile->window.matches(window))
			cachedCells = tile->cells;
	}
#endif
#endif
	if (!service || !leaseHeld || width == 0 || height < 2 ||
		width * height < 512 || !service->isInitialized() || !rts::UseParallelPipelines() ||
		!captureHeightMapTerrainBatch(batch, cachedCells, x0, y0, x1, y1, originX, originY,
			pMap, pLightsIterator))
	{
		return updateVBSerial(pVB, data, x0, y0, x1, y1, originX, originY,
			pMap, pLightsIterator);
	}
	if (!*leaseHeld)
	{
		if (!service->tryAcquire(4))
			return updateVBSerial(pVB, data, x0, y0, x1, y1, originX,
				originY, pMap, pLightsIterator);
		*leaseHeld = true;
	}
	const HeightMapTerrainSnapshot &snapshot = batch.snapshot();
#if defined(_WIN64)
	// Workers inherit the owner's MXCSR. Ignore sticky exception status only.
	const unsigned floatControl = _mm_getcsr() & ~0x3fu;
	// Only reuse synchronous terrain publications made outside rendering.
	if (!pVB || !data || WW3D::Is_Rendering() || m_showImpassableAreas ||
		x0 != originX || y0 != originY ||
		width != VERTEX_BUFFER_TILE_LENGTH || height != VERTEX_BUFFER_TILE_LENGTH ||
		pVB->Get_Vertex_Count() != HEIGHTMAP_VERTEX_NUM ||
		pVB->FVF_Info().Get_FVF_Size() != sizeof(VERTEX_FORMAT) ||
		snapshot.sceneLightCount > StaticTileInputs::MaxSceneLights ||
		snapshot.outputStrideBytes != destinationRowStrideBytes ||
		snapshot.outputCapacityBytes != destinationCapacityBytes)
		tile = nullptr;
	rts::render::GpuHandle validated;
	if (tile && previousGeneration && previousGeneration == pVB->Get_Generation() &&
		tile->matches(snapshot, floatControl, cachedCells) &&
		pVB->Acquire_Native_Vertex_Buffer(sizeof(VERTEX_FORMAT), 0, 0, HEIGHTMAP_VERTEX_NUM, &validated))
	{
		tile->generation = previousGeneration;
		rts::render_asset_timing::markEvent(TheGameLogic ? TheGameLogic->getFrame() : 0, "terrain-tile-reused");
		return 0;
	}
	// A changed light or buffer still needs a fresh, complete worker input.
	if (cachedCells && !batch.completeFromRetainedCells(cachedCells,
		VERTEX_BUFFER_TILE_LENGTH * VERTEX_BUFFER_TILE_LENGTH))
		return updateVBSerial(pVB, data, x0, y0, x1, y1, originX, originY,
			pMap, pLightsIterator);
#endif
	bool prepared;
	{
		rts::render_asset_timing::Scope workerTiming("terrain-tile-worker");
		prepared = RunHeightMapTerrainBatch(batch, *service, true, &ranParallel);
	}
	if (!prepared || !ranParallel)
	{
		return updateVBSerial(pVB, data, x0, y0, x1, y1, originX, originY,
			pMap, pLightsIterator);
	}

	HeightMapTerrainVertex *staged = batch.output();
	if (m_showImpassableAreas)
	{
		for (unsigned row=0; row<height; ++row)
		{
			HeightMapTerrainVertex *destination = staged +
				row * width * HEIGHTMAP_TERRAIN_VERTEX_COUNT;
			for (unsigned column=0; column<width; ++column)
			{
				const Int cellX = x0 + static_cast<Int>(column);
				const Int cellY = y0 + static_cast<Int>(row);
				const Int mapX = getXWithOrigin(cellX);
				const Int mapY = getYWithOrigin(cellY);
				applyHeightMapTerrainDiagnostics(destination +
					column * HEIGHTMAP_TERRAIN_VERTEX_COUNT, mapX, mapY,
					mapX + pMap->getDrawOrgX(), mapY + pMap->getDrawOrgY(), pMap);
			}
		}
	}
	if (!ValidatePreparedHeightMapTerrainOutput(snapshot, staged))
	{
		return updateVBSerial(pVB, data, x0, y0, x1, y1, originX, originY,
			pMap, pLightsIterator);
	}

	if (pVB && data)
	{
		rts::render_asset_timing::Scope publishTiming("terrain-tile-publish");
		DX8VertexBufferClass::WriteLockClass lockVtxBuffer(pVB);
		void *hardware = lockVtxBuffer.Get_Vertex_Array();
		if (!hardware)
		{
			m_needFullUpdate = true;
			return -1;
		}
		if (x0 == originX && y0 == originY &&
			width == VERTEX_BUFFER_TILE_LENGTH && height == VERTEX_BUFFER_TILE_LENGTH &&
			pVB->Get_Vertex_Count() == HEIGHTMAP_VERTEX_NUM &&
			pVB->FVF_Info().Get_FVF_Size() == sizeof(VERTEX_FORMAT) &&
			snapshot.outputStrideBytes == destinationRowStrideBytes &&
			snapshot.outputCapacityBytes == destinationCapacityBytes)
		{
			// A complete tile fills the separate backup and locked buffer in
			// the validated output order without rechecking each row.
			memcpy(data, staged, destinationCapacityBytes);
			memcpy(hardware, staged, destinationCapacityBytes);
			hardwareReady = true;
		}
		else
		{
			hardwareReady = ScatterPreparedHeightMapTerrainRows(
				snapshot, staged,
				static_cast<unsigned>(y0-originY),
				static_cast<unsigned>(x0-originX) *
					HEIGHTMAP_TERRAIN_VERTEX_COUNT *
					static_cast<unsigned>(sizeof(VERTEX_FORMAT)),
				destinationRowStrideBytes, data, destinationCapacityBytes,
				hardware, destinationCapacityBytes);
		}
		if (hardwareReady && !lockVtxBuffer.Commit())
		{
			m_needFullUpdate = true;
			return -1;
		}
	}
	if (!hardwareReady)
		return updateVBSerial(pVB, data, x0, y0, x1, y1, originX, originY,
			pMap, pLightsIterator);
#if defined(_WIN64)
	if (tile)
	{
		tile->remember(snapshot, floatControl, pVB->Get_Generation());
		tile->hasWindow = haveWindow;
		if (haveWindow)
			tile->window = window;
	}
#endif
	return 0;
}

Int HeightMapRenderObjClass::updateVBSerial(DX8VertexBufferClass	*pVB, VERTEX_FORMAT *data, Int x0, Int y0, Int x1, Int y1, Int originX, Int originY, WorldHeightMap *pMap, RefRenderObjListIterator *pLightsIterator)
{
	Int i,j;
	Vector3 lightRay[MAX_GLOBAL_LIGHTS];
	Int xCoord, yCoord;
	Int vn0,un0,vp1,up1;
	Vector3 l2r,n2f,normalAtTexel;
	constexpr const Int vertsPerRow=(VERTEX_BUFFER_TILE_LENGTH)*4;	//vertices per row of VB
	constexpr const Int cellOffset = 1;

	REF_PTR_SET(m_map, pMap);	//update our heightmap pointer in case it changed since last call.
#if defined(_WIN64)
	if (m_dynamicTileInputs)
		m_dynamicTileInputs[(originY / VERTEX_BUFFER_TILE_LENGTH) * m_numVBTilesX +
			originX / VERTEX_BUFFER_TILE_LENGTH].generation = 0;
#endif
	if (m_vertexBufferTiles && pMap)
	{
#ifdef RTS_DEBUG
		assert(x0 >= originX && y0 >= originY && x1>x0 && y1>y0 && x1<=originX+VERTEX_BUFFER_TILE_LENGTH && y1<=originY+VERTEX_BUFFER_TILE_LENGTH);
#endif

		for (Int lightIndex=0; lightIndex < TheGlobalData->m_numGlobalLights; lightIndex++)
		{
			const Coord3D& lightPos = TheGlobalData->m_terrainLightPos[lightIndex];
			lightRay[lightIndex].Set(-lightPos.x, -lightPos.y, -lightPos.z);
		}

		DX8VertexBufferClass::WriteLockClass lockVtxBuffer(pVB);
		VERTEX_FORMAT *vbHardware = (VERTEX_FORMAT*)lockVtxBuffer.Get_Vertex_Array();
		if (!vbHardware)
		{
			m_needFullUpdate = true;
			return -1;
		}
		VERTEX_FORMAT *vBase = data;
		// Note that we are building the vertex buffer data in the memory buffer, data.
		// At the bottom, we will copy the final vertex data for one cell into the
		// hardware vertex buffer.

		for (j=y0; j<y1; j++)
		{
			VERTEX_FORMAT *vb = vBase;
			vb += (j-originY)*vertsPerRow;	//skip to correct row in vertex buffer
			vb += (x0-originX)*4;		//skip to correct vertex in row.

			const Int mapY = getYWithOrigin(j);
			vn0 = mapY-cellOffset;
			if (vn0 < -pMap->getDrawOrgY())
				vn0=-pMap->getDrawOrgY();
			vp1 = getYWithOrigin(j+cellOffset)+cellOffset;
			if (vp1 >= pMap->getYExtent()-pMap->getDrawOrgY())
				vp1=pMap->getYExtent()-pMap->getDrawOrgY()-1;

			yCoord = mapY+pMap->getDrawOrgY();
			for (i=x0; i<x1; i++)
			{
				const Int mapX = getXWithOrigin(i);
				un0 = mapX-cellOffset;
				if (un0 < -pMap->getDrawOrgX())
					un0=-pMap->getDrawOrgX();
				up1 = getXWithOrigin(i+cellOffset)+cellOffset;
				if (up1 >= pMap->getXExtent()-pMap->getDrawOrgX())
					up1=pMap->getXExtent()-pMap->getDrawOrgX()-1;
				xCoord = mapX+pMap->getDrawOrgX();

				//update the 4 vertices in this block
				float U[4], V[4];
				UnsignedByte alpha[4];
				float UA[4], VA[4];
				Bool flipForBlend = false;			 // True if the blend needs the triangles flipped.

				pMap->getUVData(mapX, mapY, U, V);
				pMap->getAlphaUVData(mapX, mapY, UA, VA, alpha, &flipForBlend);

				//top-left sample
				l2r.Set(2*MAP_XY_FACTOR,0,MAP_HEIGHT_SCALE*(pMap->getDisplayHeight(mapX+cellOffset, mapY) - pMap->getDisplayHeight(un0, mapY)));
				n2f.Set(0,2*MAP_XY_FACTOR,MAP_HEIGHT_SCALE*(pMap->getDisplayHeight(mapX, (mapY+cellOffset)) - pMap->getDisplayHeight(mapX, vn0)));

#ifdef ALLOW_TEMPORARIES
				normalAtTexel= Normalize(Vector3::Cross_Product(l2r,n2f));
#else
				Vector3::Normalized_Cross_Product(l2r, n2f, &normalAtTexel);
#endif

				vb->x=xCoord;
				vb->y=yCoord;
				vb->z=  ((float)pMap->getDisplayHeight(mapX, mapY))*MAP_HEIGHT_SCALE;
				vb->x = ADJUST_FROM_INDEX_TO_REAL(vb->x);
				vb->y = ADJUST_FROM_INDEX_TO_REAL(vb->y);
				vb->u1=U[0];
				vb->v1=V[0];
				vb->u2=UA[0];
				vb->v2=VA[0];
				doTheLight(vb, lightRay, &normalAtTexel, pLightsIterator, alpha[0]);
				vb++;

				//top-right sample
				l2r.Set(2*MAP_XY_FACTOR,0,MAP_HEIGHT_SCALE*(pMap->getDisplayHeight(up1 , mapY ) - pMap->getDisplayHeight(mapX , mapY )));
				n2f.Set(0,2*MAP_XY_FACTOR,MAP_HEIGHT_SCALE*(pMap->getDisplayHeight(mapX+cellOffset , (mapY+cellOffset) ) - pMap->getDisplayHeight(mapX+cellOffset , vn0 )));

#ifdef ALLOW_TEMPORARIES
				normalAtTexel= Normalize(Vector3::Cross_Product(l2r,n2f));
#else
				Vector3::Normalized_Cross_Product(l2r, n2f, &normalAtTexel);
#endif

				vb->x=xCoord+cellOffset;
				vb->y=yCoord;
				vb->z=  ((float)pMap->getDisplayHeight(mapX+cellOffset, mapY))*MAP_HEIGHT_SCALE;
				vb->x = ADJUST_FROM_INDEX_TO_REAL(vb->x);
				vb->y = ADJUST_FROM_INDEX_TO_REAL(vb->y);
				vb->u1=U[1];
				vb->v1=V[1];
				vb->u2=UA[1];
				vb->v2=VA[1];
				doTheLight(vb, lightRay, &normalAtTexel, pLightsIterator, alpha[1]);
				vb++;

				//bottom-right sample
				l2r.Set(2*MAP_XY_FACTOR,0,MAP_HEIGHT_SCALE*(pMap->getDisplayHeight(up1 , (mapY+cellOffset) ) - pMap->getDisplayHeight(mapX , (mapY+cellOffset) )));
				n2f.Set(0,2*MAP_XY_FACTOR,MAP_HEIGHT_SCALE*(pMap->getDisplayHeight(mapX+cellOffset , vp1 ) - pMap->getDisplayHeight(mapX+cellOffset , mapY )));

#ifdef ALLOW_TEMPORARIES
				normalAtTexel= Normalize(Vector3::Cross_Product(l2r,n2f));
#else
				Vector3::Normalized_Cross_Product(l2r, n2f, &normalAtTexel);
#endif

				vb->x=xCoord+cellOffset;
				if (yCoord + 1 == pMap->getDrawOrgY() + m_y - 1) {
					vb->y=yCoord+1;
				} else {
					vb->y=yCoord+cellOffset;
				}
				vb->z=  ((float)pMap->getDisplayHeight(mapX+cellOffset, mapY+cellOffset))*MAP_HEIGHT_SCALE;
				vb->x = ADJUST_FROM_INDEX_TO_REAL(vb->x);
				vb->y = ADJUST_FROM_INDEX_TO_REAL(vb->y);
				vb->u1=U[2];
				vb->v1=V[2];
				vb->u2=UA[2];
				vb->v2=VA[2];
				doTheLight(vb, lightRay, &normalAtTexel, pLightsIterator, alpha[2]);
				vb++;

				//bottom-left sample
				l2r.Set(2*MAP_XY_FACTOR,0,MAP_HEIGHT_SCALE*(pMap->getDisplayHeight(mapX+cellOffset , (mapY+cellOffset) ) - pMap->getDisplayHeight(un0 , (mapY+cellOffset) )));
				n2f.Set(0,2*MAP_XY_FACTOR,MAP_HEIGHT_SCALE*(pMap->getDisplayHeight(mapX , vp1 ) - pMap->getDisplayHeight(mapX , mapY )));

#ifdef ALLOW_TEMPORARIES
				normalAtTexel= Normalize(Vector3::Cross_Product(l2r,n2f));
#else
				Vector3::Normalized_Cross_Product(l2r, n2f, &normalAtTexel);
#endif

				if (xCoord == pMap->getDrawOrgX()) {
					vb->x=xCoord;
					//if (vb->x < 0) vb->x = 0;
				} else {
					vb->x=xCoord;
				}
				if (yCoord + 1 == pMap->getDrawOrgY() + m_y - 1) {
					vb->y=yCoord+1;
				} else {
					vb->y=yCoord+cellOffset;
				}
				vb->z=  ((float)pMap->getDisplayHeight(mapX, mapY+cellOffset))*MAP_HEIGHT_SCALE;
				vb->x = ADJUST_FROM_INDEX_TO_REAL(vb->x);
				vb->y = ADJUST_FROM_INDEX_TO_REAL(vb->y);
				vb->u1=U[3];
				vb->v1=V[3];
				vb->u2=UA[3];
				vb->v2=VA[3];
				doTheLight(vb, lightRay, &normalAtTexel, pLightsIterator, alpha[3]);
				vb++;

				VERTEX_FORMAT *pCurVertices = vb-4;
#ifdef FLIP_TRIANGLES // jba - reduces "diamonding" in some cases, not others.  Better cliffs, though.
				VERTEX_FORMAT tmpVertex;
				if (flipForBlend) {
					tmpVertex = pCurVertices[0];
					pCurVertices[0] = pCurVertices[1];
					pCurVertices[1] = pCurVertices[2];
					pCurVertices[2] = pCurVertices[3];
					pCurVertices[3] = tmpVertex;
				}
#endif

				if (m_showImpassableAreas) {
					// Color impassable cells "red"
					DEBUG_ASSERTCRASH(PATHFIND_CELL_SIZE_F == MAP_XY_FACTOR, ("Pathfind must be terrain cell size, or this code needs reworking.  John A."));
					Real borderHiX = (pMap->getXExtent()-2*pMap->getBorderSizeInline())*MAP_XY_FACTOR;
					Real borderHiY = (pMap->getYExtent()-2*pMap->getBorderSizeInline())*MAP_XY_FACTOR;
					Bool border = pCurVertices[0].x == -MAP_XY_FACTOR || pCurVertices[0].y == -MAP_XY_FACTOR;
					Bool cliffMapped = pMap->isCliffMappedTexture(mapX, mapY);
					if (pCurVertices[0].x == borderHiX) {
						border = true;
					}
					if (pCurVertices[0].y == borderHiY) {
						border = true;
					}
					Bool isCliff = pMap->getCliffState(xCoord, yCoord) || showAsVisibleCliff(xCoord, yCoord);

					if ( isCliff || border || cliffMapped) {
						Int cellX, cellY;
						for (cellX=0; cellX<2; cellX++) {
							for (cellY=0; cellY<2; cellY++) {
								Int vertex = cellX+2*cellY;
								if (border) {
									Bool doBorder = false;
									if (pCurVertices[vertex].y >= 0 && pCurVertices[vertex].y <= borderHiY) {
										if (pCurVertices[vertex].x == 0 || pCurVertices[vertex].x == borderHiX) {
											doBorder = true;
										}
									}
									if (pCurVertices[vertex].x >= 0 && pCurVertices[vertex].x <= borderHiX) {
										if (pCurVertices[vertex].y == 0 || pCurVertices[vertex].y == borderHiY) {
											doBorder = true;
										}
									}
									if (doBorder) {
										pCurVertices[vertex].diffuse &= 0xFF0000ff; // blue with alpha.
									}
								} else if (isCliff) {
									pCurVertices[vertex].diffuse &= 0xFFFF0000; // red with alpha.
								}
								if (cliffMapped && vertex==0) {
									pCurVertices[vertex].diffuse &= 0xFF000000; // Black.
									pCurVertices[vertex].diffuse |= 0xff00; // Add green.
								}
							}
						}
					}
				}

				// Note - We have been building the vertex buffer in the memory location.
				// Now copy the set of vertices into the hardware buffer.
				// We don't copy the whole vertex buffer because we often update only
				// a couple of rows and its a lot faster to just copy the ones that change.
				Int offset = pCurVertices - vBase;
				memcpy(vbHardware+offset, pCurVertices, 4*sizeof(VERTEX_FORMAT));
			}
		}
		if (!lockVtxBuffer.Commit())
		{
			m_needFullUpdate = true;
			return -1;
		}
		return 0; //success.
	}
	return -1;
}

//=============================================================================
// HeightMapRenderObjClass::updateVBForLight
//=============================================================================
/** Update the dynamic lighting values only in a rectangular block of the given Vertex Buffer.
The vertex locations and texture coords are unchanged.
*/
Int HeightMapRenderObjClass::updateVBForLight(DX8VertexBufferClass	*pVB, VERTEX_FORMAT *data, Int x0, Int y0, Int x1, Int y1, Int originX, Int originY, W3DDynamicLight *pLights[], Int numLights)
{
#if defined(_WIN64)
	if (m_dynamicTileInputs)
		m_dynamicTileInputs[(originY / VERTEX_BUFFER_TILE_LENGTH) * m_numVBTilesX +
			originX / VERTEX_BUFFER_TILE_LENGTH].generation = 0;
#endif

#if (OPTIMIZED_HEIGHTMAP_LIGHTING)	// (gth) if optimizations are enabled, jump over to the "optimized" version of this function.
	return updateVBForLightOptimized( pVB, data, x0, y0, x1, y1, originX, originY, pLights, numLights );
#endif

	Int i,j,k;
	Int vn0,un0,vp1,up1;
	Vector3 l2r,n2f,normalAtTexel;
	constexpr const Int	vertsPerRow=(VERTEX_BUFFER_TILE_LENGTH)*4;	//vertices per row of VB

	if (m_vertexBufferTiles && m_map)
	{
#ifdef RTS_DEBUG
		assert(x0 >= originX && y0 >= originY && x1>x0 && y1>y0 && x1<=originX+VERTEX_BUFFER_TILE_LENGTH && y1<=originY+VERTEX_BUFFER_TILE_LENGTH);
#endif

		DX8VertexBufferClass::WriteLockClass lockVtxBuffer(pVB);
		VERTEX_FORMAT *vBase = (VERTEX_FORMAT*)lockVtxBuffer.Get_Vertex_Array();
		if (!vBase)
		{
			m_needFullUpdate = true;
			return -1;
		}
		VERTEX_FORMAT *vb;

		for (j=y0; j<y1; j++)
		{
			const Int mapY = getYWithOrigin(j);
			const Int yCoord = mapY+m_map->getDrawOrgY()-m_map->getBorderSizeInline();
			Bool intersect = false;
			for (k=0; k<numLights; k++) {
				if (pLights[k]->m_minY <= yCoord+1 &&
					pLights[k]->m_maxY >= yCoord) {
					intersect = true;
				}
				if (pLights[k]->m_prevMinY <= yCoord+1 &&
					pLights[k]->m_prevMaxY >= yCoord) {
					intersect = true;
				}
			}
			if (!intersect) {
				continue;
			}
			vn0 = mapY-1;
			if (vn0 < -m_map->getDrawOrgY())
				vn0=-m_map->getDrawOrgY();
			vp1 = getYWithOrigin(j+1)+1;
			if (vp1 >= m_map->getYExtent()-m_map->getDrawOrgY())
				vp1=m_map->getYExtent()-m_map->getDrawOrgY()-1;

			for (i=x0; i<x1; i++)
			{
				const Int mapX = getXWithOrigin(i);
				const Int xCoord = mapX+m_map->getDrawOrgX()-m_map->getBorderSizeInline();
				Bool intersect = false;
				for (k=0; k<numLights; k++) {
					if (pLights[k]->m_minX <= xCoord+1 &&
						pLights[k]->m_maxX >= xCoord &&
						pLights[k]->m_minY <= yCoord+1 &&
						pLights[k]->m_maxY >= yCoord) {
						intersect = true;
					}
					if (pLights[k]->m_prevMinX <= xCoord+1 &&
						pLights[k]->m_prevMaxX >= xCoord &&
						pLights[k]->m_prevMinY <= yCoord+1 &&
						pLights[k]->m_prevMaxY >= yCoord) {
						intersect = true;
					}
				}
				if (!intersect) {
					continue;
				}
				// vb is the pointer to the vertex in the hardware dx8 vertex buffer.
				Int offset = (j-originY)*vertsPerRow+4*(i-originX);
				vb = vBase + offset;	//skip to correct row in vertex buffer
				// vbMirror is the pointer to the vertex in our memory based copy.
				// The important point is that we can read out of our copy to get the original
				// diffuse color, and xyz location.  It is VERY SLOW to read out of the
				// hardware vertex buffer, possibly worse... jba.
				VERTEX_FORMAT *vbMirror = data + offset;
				un0 = mapX-1;
				if (un0 < -m_map->getDrawOrgX())
					un0=-m_map->getDrawOrgX();
				up1 = getXWithOrigin(i+1)+1;
				if (up1 >= m_map->getXExtent()-m_map->getDrawOrgX())
					up1=m_map->getXExtent()-m_map->getDrawOrgX()-1;

				Vector3 lightRay(0,0,0);

				//top-left sample
				l2r.Set(2*MAP_XY_FACTOR,0,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(mapX+1, mapY) - m_map->getDisplayHeight(un0, mapY)));
				n2f.Set(0,2*MAP_XY_FACTOR,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(mapX, (mapY+1)) - m_map->getDisplayHeight(mapX, vn0)));

#ifdef ALLOW_TEMPORARIES
				normalAtTexel= Normalize(Vector3::Cross_Product(l2r,n2f));
#else
				Vector3::Normalized_Cross_Product(l2r, n2f, &normalAtTexel);
#endif

				doTheDynamicLight(vb, vbMirror, &lightRay, &normalAtTexel, pLights, numLights);
				vb++;	vbMirror++;

				//top-right sample
				l2r.Set(2*MAP_XY_FACTOR,0,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(up1 , mapY ) - m_map->getDisplayHeight(mapX , mapY )));
				n2f.Set(0,2*MAP_XY_FACTOR,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(mapX+1 , (mapY+1) ) - m_map->getDisplayHeight(mapX+1 , vn0 )));

#ifdef ALLOW_TEMPORARIES
				normalAtTexel= Normalize(Vector3::Cross_Product(l2r,n2f));
#else
				Vector3::Normalized_Cross_Product(l2r, n2f, &normalAtTexel);
#endif

				doTheDynamicLight(vb, vbMirror, &lightRay, &normalAtTexel, pLights, numLights);
				vb++;	vbMirror++;

				//bottom-right sample
				l2r.Set(2*MAP_XY_FACTOR,0,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(up1 , (mapY+1) ) - m_map->getDisplayHeight(mapX , (mapY+1) )));
				n2f.Set(0,2*MAP_XY_FACTOR,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(mapX+1 , vp1 ) - m_map->getDisplayHeight(mapX+1 , mapY )));

#ifdef ALLOW_TEMPORARIES
				normalAtTexel= Normalize(Vector3::Cross_Product(l2r,n2f));
#else
				Vector3::Normalized_Cross_Product(l2r, n2f, &normalAtTexel);
#endif

				doTheDynamicLight(vb, vbMirror, &lightRay, &normalAtTexel, pLights, numLights);
				vb++;	vbMirror++;

				//bottom-left sample
				l2r.Set(2*MAP_XY_FACTOR,0,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(mapX+1 , (mapY+1) ) - m_map->getDisplayHeight(un0 , (mapY+1) )));
				n2f.Set(0,2*MAP_XY_FACTOR,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(mapX , vp1 ) - m_map->getDisplayHeight(mapX , mapY )));

#ifdef ALLOW_TEMPORARIES
				normalAtTexel= Normalize(Vector3::Cross_Product(l2r,n2f));
#else
				Vector3::Normalized_Cross_Product(l2r, n2f, &normalAtTexel);
#endif

				doTheDynamicLight(vb, vbMirror, &lightRay, &normalAtTexel, pLights, numLights);
				vb++;	vbMirror++;
			}
		}
		if (!lockVtxBuffer.Commit())
		{
			m_needFullUpdate = true;
			return -1;
		}
		return 0; //success.
	}
	return -1;
}


Int HeightMapRenderObjClass::updateVBForLightOptimized(DX8VertexBufferClass	*pVB, VERTEX_FORMAT *data, Int x0, Int y0, Int x1, Int y1, Int originX, Int originY, W3DDynamicLight *pLights[], Int numLights)
{
	Int i,j,k;
	Int vn0,un0,vp1,up1;
	Vector3 l2r,n2f,normalAtTexel;
	constexpr const Int vertsPerRow=(VERTEX_BUFFER_TILE_LENGTH)*4;	//vertices per row of VB

	if (m_vertexBufferTiles && m_map)
	{
#ifdef RTS_DEBUG
		assert(x0 >= originX && y0 >= originY && x1>x0 && y1>y0 && x1<=originX+VERTEX_BUFFER_TILE_LENGTH && y1<=originY+VERTEX_BUFFER_TILE_LENGTH);
#endif

		DX8VertexBufferClass::WriteLockClass lockVtxBuffer(pVB);
		VERTEX_FORMAT *vBase = (VERTEX_FORMAT*)lockVtxBuffer.Get_Vertex_Array();
		if (!vBase)
		{
			m_needFullUpdate = true;
			return -1;
		}
		VERTEX_FORMAT *vb;

		//
		// (gth) the optimization in this function is to take advantage of verts in the same
		// x,y position who have already computed their lighting.  To do this, we need to set up
		// some offsets in the vertex buffer.  I've computed these offsets to be consistent with
		// the formula's that Generals is using but in the case of the "half-res-mesh" I'm not
		// sure things are correct...
		//
		constexpr const Int quad_right_offset = 4;
		constexpr const Int quad_below_offset = vertsPerRow;
		//constexpr const Int quad_below_right_offset = vertsPerRow + 4;

		//
		// i,j loop over the quads affected by the light.  Each quad has its *own* 4 vertices.  This
		// means that for any vertex position on the map, there are actually 4 copies of the vertex.
		//
		for (j=y0; j<y1; j++)
		{
			const Int mapY = getYWithOrigin(j);
			const Int yCoord = mapY+m_map->getDrawOrgY()-m_map->getBorderSizeInline();
			Bool intersect = false;
			for (k=0; k<numLights; k++) {
				if (pLights[k]->m_minY <= yCoord+1 &&
					pLights[k]->m_maxY >= yCoord) {
					intersect = true;
				}
				if (pLights[k]->m_prevMinY <= yCoord+1 &&
					pLights[k]->m_prevMaxY >= yCoord) {
					intersect = true;
				}
			}
			if (!intersect) {
				continue;
			}
			vn0 = mapY-1;
			if (vn0 < -m_map->getDrawOrgY())
				vn0=-m_map->getDrawOrgY();
			vp1 = getYWithOrigin(j+1)+1;
			if (vp1 >= m_map->getYExtent()-m_map->getDrawOrgY())
				vp1=m_map->getYExtent()-m_map->getDrawOrgY()-1;

			for (i=x0; i<x1; i++)
			{
				const Int mapX = getXWithOrigin(i);
				const Int xCoord = mapX+m_map->getDrawOrgX()-m_map->getBorderSizeInline();
				Bool intersect = false;
				for (k=0; k<numLights; k++) {
					if (pLights[k]->m_minX <= xCoord+1 &&
						pLights[k]->m_maxX >= xCoord &&
						pLights[k]->m_minY <= yCoord+1 &&
						pLights[k]->m_maxY >= yCoord) {
						intersect = true;
					}
					if (pLights[k]->m_prevMinX <= xCoord+1 &&
						pLights[k]->m_prevMaxX >= xCoord &&
						pLights[k]->m_prevMinY <= yCoord+1 &&
						pLights[k]->m_prevMaxY >= yCoord) {
						intersect = true;
					}
				}
				if (!intersect) {
					continue;
				}
				// vb is the pointer to the vertex in the hardware dx8 vertex buffer.
				Int offset = (j-originY)*vertsPerRow+4*(i-originX);
				vb = vBase + offset;	//skip to correct row in vertex buffer
				// vbMirror is the pointer to the vertex in our memory based copy.
				// The important point is that we can read out of our copy to get the original
				// diffuse color, and xyz location.  It is VERY SLOW to read out of the
				// hardware vertex buffer, possibly worse... jba.
				VERTEX_FORMAT *vbMirror = data + offset;
				VERTEX_FORMAT *vbaseMirror = data;
				un0 = mapX-1;
				if (un0 < -m_map->getDrawOrgX())
					un0=-m_map->getDrawOrgX();
				up1 = getXWithOrigin(i+1)+1;
				if (up1 >= m_map->getXExtent()-m_map->getDrawOrgX())
					up1=m_map->getXExtent()-m_map->getDrawOrgX()-1;

				Vector3 lightRay(0,0,0);

				//
				// (gth) Following the set of rules below lets us take advantage of lighting values that have
				// been previously computed.  The idea is to copy them ahead to future quads that will need them
				// and then not compute them when we get to those quads.  This also avoids having to read-back
				// from the vertex buffer but we do jump around in memory... probably bad anyway, maybe we should
				// compute into a temporary buffer and copy all at once...
				//
				unsigned long light_copy;

				// top-left sample -> only compute when i==0 and j==0
				if ((i==x0) && (j==y0)) {
					l2r.Set(2*MAP_XY_FACTOR,0,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(mapX+1, mapY) - m_map->getDisplayHeight(un0, mapY)));
					n2f.Set(0,2*MAP_XY_FACTOR,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(mapX, (mapY+1)) - m_map->getDisplayHeight(mapX, vn0)));
					Vector3::Normalized_Cross_Product(l2r, n2f, &normalAtTexel);
					doTheDynamicLight(vb, vbMirror, &lightRay, &normalAtTexel, pLights, numLights);
				}
				vb++;	vbMirror++;

				//top-right sample -> compute when j==0, then copy to (right,0)
				if (j==y0) {
					l2r.Set(2*MAP_XY_FACTOR,0,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(up1 , mapY ) - m_map->getDisplayHeight(mapX , mapY )));
					n2f.Set(0,2*MAP_XY_FACTOR,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(mapX+1 , (mapY+1) ) - m_map->getDisplayHeight(mapX+1 , vn0 )));
					Vector3::Normalized_Cross_Product(l2r, n2f, &normalAtTexel);
					light_copy = doTheDynamicLight(vb, vbMirror, &lightRay, &normalAtTexel, pLights, numLights);

					if (i < x1-1) {
						// copy light to (right,0)
						(vBase + offset + quad_right_offset)->diffuse = (light_copy&0x00FFFFFF) | ((vbaseMirror + offset + quad_right_offset)->diffuse&0xff000000) ;
					}
				}
				vb++;	vbMirror++;

				//bottom-right sample -> always compute, then copy to (right,3), (down,1), (down+right,0)
				l2r.Set(2*MAP_XY_FACTOR,0,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(up1 , (mapY+1) ) - m_map->getDisplayHeight(mapX , (mapY+1) )));
				n2f.Set(0,2*MAP_XY_FACTOR,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(mapX+1 , vp1 ) - m_map->getDisplayHeight(mapX+1 , mapY )));
				Vector3::Normalized_Cross_Product(l2r, n2f, &normalAtTexel);
				light_copy = doTheDynamicLight(vb, vbMirror, &lightRay, &normalAtTexel, pLights, numLights);

				if (i < x1-1) {
					// copy light to (right,3)
					//(vBase + offset + quad_right_offset + 3)->diffuse = light_copy;
					(vBase + offset + quad_right_offset + 3)->diffuse = (light_copy&0x00FFFFFF) | ((vbaseMirror + offset + quad_right_offset + 3)->diffuse&0xff000000) ;
				}
				if (j < y1-1) {
					// copy light to (down,1)
					//(vBase + offset + quad_below_offset + 1)->diffuse = light_copy;
					(vBase + offset + quad_right_offset + 1)->diffuse = (light_copy&0x00FFFFFF) | ((vbaseMirror + offset + quad_right_offset + 1)->diffuse&0xff000000) ;
				}
				if ((i < x1-1) && (j < y1-1)) {
					// copy light to (right+down,0)
					//(vBase + offset + quad_below_right_offset)->diffuse = light_copy;
					(vBase + offset + quad_right_offset)->diffuse = (light_copy&0x00FFFFFF) | ((vbaseMirror + offset + quad_right_offset)->diffuse&0xff000000) ;
				}
				vb++;	vbMirror++;

				//bottom-left sample -> compute when i==0, otherwise copy from (left,2)
				if (i==x0) {
					l2r.Set(2*MAP_XY_FACTOR,0,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(mapX+1 , (mapY+1) ) - m_map->getDisplayHeight(un0 , (mapY+1) )));
					n2f.Set(0,2*MAP_XY_FACTOR,MAP_HEIGHT_SCALE*(m_map->getDisplayHeight(mapX , vp1 ) - m_map->getDisplayHeight(mapX , mapY )));
					Vector3::Normalized_Cross_Product(l2r, n2f, &normalAtTexel);
					light_copy = doTheDynamicLight(vb, vbMirror, &lightRay, &normalAtTexel, pLights, numLights);

					if (j < y1-1) {
						// copy light to (down,0)
						//(vBase + offset + quad_below_offset)->diffuse = light_copy;
						(vBase + offset + quad_below_offset)->diffuse = (light_copy&0x00FFFFFF) | ((vbaseMirror + offset + quad_below_offset)->diffuse&0xff000000) ;
					}
				}
				vb++;	vbMirror++;
			}
		}
		if (!lockVtxBuffer.Commit())
		{
			m_needFullUpdate = true;
			return -1;
		}
		return 0; //success.
	}
	return -1;
}

HeightMapDynamicLightBounds HeightMapRenderObjClass::dynamicLightBounds(
	const W3DDynamicLight &light)
{
	const HeightMapDynamicLightBounds bounds = {
		light.m_minX, light.m_minY, light.m_maxX, light.m_maxY,
		light.m_prevMinX, light.m_prevMinY, light.m_prevMaxX, light.m_prevMaxY
	};
	return bounds;
}

Bool HeightMapRenderObjClass::captureDynamicLightSources(DynamicSources &sources,
	W3DDynamicLight *pLights[], Int numLights)
{
	if (!pLights || numLights < 0 || numLights > MAX_ENABLED_DYNAMIC_LIGHTS)
		return false;
	sources.count = static_cast<unsigned>(numLights);
	// Normalize structure padding for the byte comparison.
	memset(sources.lights, 0, sources.count * sizeof(sources.lights[0]));
	for (unsigned lightIndex = 0; lightIndex < sources.count; ++lightIndex)
	{
		W3DDynamicLight *light = pLights[lightIndex];
		HeightMapDynamicLightSceneLight &captured = sources.lights[lightIndex];
		Vector3 position;
		Vector3 direction;
		Vector3 diffuse;
		Vector3 ambient;
		Int lightType;
		double range;
		double midRange;

		if (!light)
			return false;
		sources.bounds[lightIndex] = dynamicLightBounds(*light);
		lightType = light->Get_Type();
		if (lightType == LightClass::POINT)
			captured.type = HEIGHTMAP_DYNAMIC_LIGHT_POINT;
		else if (lightType == LightClass::SPOT)
			captured.type = HEIGHTMAP_DYNAMIC_LIGHT_SPOT;
		else if (lightType == LightClass::DIRECTIONAL)
			captured.type = HEIGHTMAP_DYNAMIC_LIGHT_DIRECTIONAL;
		else
			return false;

		captured.enabled = light->isEnabled() ? 1 : 0;
		position = light->Get_Position();
		captured.positionX = position.X;
		captured.positionY = position.Y;
		captured.positionZ = position.Z;
		light->Get_Spot_Direction(direction);
		captured.directionX = direction.X;
		captured.directionY = direction.Y;
		captured.directionZ = direction.Z;
		light->Get_Far_Attenuation_Range(midRange, range);
		captured.range = range;
		captured.midRange = midRange;
		light->Get_Diffuse(&diffuse);
		light->Get_Ambient(&ambient);
		captured.diffuseRed = diffuse.X;
		captured.diffuseGreen = diffuse.Y;
		captured.diffuseBlue = diffuse.Z;
		captured.ambientRed = ambient.X;
		captured.ambientGreen = ambient.Y;
		captured.ambientBlue = ambient.Z;
	}
	return ValidateHeightMapDynamicLightSceneLights(sources.lights, sources.count);
}

Bool HeightMapRenderObjClass::captureDynamicLightBatch(
	HeightMapDynamicLightBatch &batch, VERTEX_FORMAT *data, Int x0, Int y0,
	Int x1, Int y1, Int originX, Int originY, const DynamicSources &sources)
{
	const unsigned width = static_cast<unsigned>(x1 - x0);
	const unsigned height = static_cast<unsigned>(y1 - y0);
	const unsigned verticesPerRow = VERTEX_BUFFER_TILE_LENGTH * 4;
	unsigned cellIndex = 0;
	HeightMapDynamicLightVertexBounds vertexBounds;
	unsigned contributingLightCount = 0;
	bool hasVertexBounds = false;
	if (!batch.initialize(width, height, 0, sources.count))
		return false;

	for (Int row = y0; row < y1; ++row)
	{
		const Int mapY = getYWithOrigin(row);
		Int previousY = mapY - 1;
		Int nextY = getYWithOrigin(row + 1) + 1;
		if (previousY < -m_map->getDrawOrgY())
			previousY = -m_map->getDrawOrgY();
		if (nextY >= m_map->getYExtent() - m_map->getDrawOrgY())
			nextY = m_map->getYExtent() - m_map->getDrawOrgY() - 1;

		for (Int column = x0; column < x1; ++column)
		{
			const Int mapX = getXWithOrigin(column);
			const Int yCoord = mapY + m_map->getDrawOrgY() -
				m_map->getBorderSizeInline();
			const Int xCoord = mapX + m_map->getDrawOrgX() -
				m_map->getBorderSizeInline();
			Bool intersects = false;
			unsigned maskIndex;
			Int previousX = mapX - 1;
			Int nextX = getXWithOrigin(column + 1) + 1;
			const Int sourceOffset = (row - originY) * verticesPerRow +
				4 * (column - originX);
			HeightMapDynamicLightVertex *captured = batch.inputVertices() +
				cellIndex * HEIGHTMAP_DYNAMIC_LIGHT_VERTEX_COUNT;
			if (previousX < -m_map->getDrawOrgX())
				previousX = -m_map->getDrawOrgX();
			if (nextX >= m_map->getXExtent() - m_map->getDrawOrgX())
				nextX = m_map->getXExtent() - m_map->getDrawOrgX() - 1;
			for (maskIndex = 0; maskIndex < sources.count; ++maskIndex)
			{
				if (HeightMapDynamicLightCellHit(sources.bounds[maskIndex],
					xCoord, yCoord))
				{
					intersects = true;
					break;
				}
			}

			for (unsigned corner = 0; corner <
				HEIGHTMAP_DYNAMIC_LIGHT_VERTEX_COUNT; ++corner)
			{
				const VERTEX_FORMAT &source = data[sourceOffset + corner];
				Vector3 leftToRight;
				Vector3 backToForward;
				Vector3 normal;
				captured[corner].x = source.x;
				captured[corner].y = source.y;
				captured[corner].z = source.z;
				if (!hasVertexBounds)
				{
					vertexBounds.minX = vertexBounds.maxX = source.x;
					vertexBounds.minY = vertexBounds.maxY = source.y;
					vertexBounds.minZ = vertexBounds.maxZ = source.z;
					hasVertexBounds = true;
				}
				else
				{
					if (source.x < vertexBounds.minX) vertexBounds.minX = source.x;
					if (source.x > vertexBounds.maxX) vertexBounds.maxX = source.x;
					if (source.y < vertexBounds.minY) vertexBounds.minY = source.y;
					if (source.y > vertexBounds.maxY) vertexBounds.maxY = source.y;
					if (source.z < vertexBounds.minZ) vertexBounds.minZ = source.z;
					if (source.z > vertexBounds.maxZ) vertexBounds.maxZ = source.z;
				}
				captured[corner].diffuse = source.diffuse;
				captured[corner].applyLighting = intersects ? 1 : 0;
				if (!intersects)
				{
					captured[corner].normalX = 0.0f;
					captured[corner].normalY = 0.0f;
					captured[corner].normalZ = 1.0f;
					continue;
				}

				switch (corner)
				{
				case 0:
					leftToRight.Set(2 * MAP_XY_FACTOR, 0,
						MAP_HEIGHT_SCALE * (m_map->getDisplayHeight(mapX + 1,
							mapY) - m_map->getDisplayHeight(previousX, mapY)));
					backToForward.Set(0, 2 * MAP_XY_FACTOR,
						MAP_HEIGHT_SCALE * (m_map->getDisplayHeight(mapX, mapY + 1) -
							m_map->getDisplayHeight(mapX, previousY)));
					break;
				case 1:
					leftToRight.Set(2 * MAP_XY_FACTOR, 0,
						MAP_HEIGHT_SCALE * (m_map->getDisplayHeight(nextX, mapY) -
							m_map->getDisplayHeight(mapX, mapY)));
					backToForward.Set(0, 2 * MAP_XY_FACTOR,
						MAP_HEIGHT_SCALE * (m_map->getDisplayHeight(mapX + 1,
							mapY + 1) - m_map->getDisplayHeight(mapX + 1,
							previousY)));
					break;
				case 2:
					leftToRight.Set(2 * MAP_XY_FACTOR, 0,
						MAP_HEIGHT_SCALE * (m_map->getDisplayHeight(nextX, mapY + 1) -
							m_map->getDisplayHeight(mapX, mapY + 1)));
					backToForward.Set(0, 2 * MAP_XY_FACTOR,
						MAP_HEIGHT_SCALE * (m_map->getDisplayHeight(mapX + 1,
							nextY) - m_map->getDisplayHeight(mapX + 1, mapY)));
					break;
				default:
					leftToRight.Set(2 * MAP_XY_FACTOR, 0,
						MAP_HEIGHT_SCALE * (m_map->getDisplayHeight(mapX + 1,
							mapY + 1) - m_map->getDisplayHeight(previousX,
							mapY + 1)));
					backToForward.Set(0, 2 * MAP_XY_FACTOR,
						MAP_HEIGHT_SCALE * (m_map->getDisplayHeight(mapX, nextY) -
							m_map->getDisplayHeight(mapX, mapY)));
					break;
				}
				Vector3::Normalized_Cross_Product(leftToRight, backToForward,
					&normal);
				captured[corner].normalX = normal.X;
				captured[corner].normalY = normal.Y;
				captured[corner].normalZ = normal.Z;
			}
			++cellIndex;
		}
	}
	if (!hasVertexBounds || !HeightMapSelectDynamicLightContributors(
		sources.lights, sources.count, vertexBounds,
		batch.lights(), &contributingLightCount))
		return false;
	batch.snapshot().lightCount = contributingLightCount;

	return cellIndex == batch.snapshot().width * batch.snapshot().height;
}

Int HeightMapRenderObjClass::updateVBForLightWithPreparation(
	DX8VertexBufferClass *pVB, VERTEX_FORMAT *data, Int x0, Int y0, Int x1,
	Int y1, Int originX, Int originY, W3DDynamicLight *pLights[],
	Int numLights, RadarTerrainPrepareService *service)
{
	HeightMapDynamicLightBatch &batch = m_dynamicLightBatch;
	const unsigned width = x1 > x0 ? static_cast<unsigned>(x1 - x0) : 0;
	const unsigned height = y1 > y0 ? static_cast<unsigned>(y1 - y0) : 0;
	DynamicSources sources;
	if (!service || !pVB || !data || !m_map || width == 0 || height == 0 ||
		x0 < originX || y0 < originY || x1 > originX + VERTEX_BUFFER_TILE_LENGTH ||
		y1 > originY + VERTEX_BUFFER_TILE_LENGTH ||
		!captureDynamicLightSources(sources, pLights, numLights))
		return updateVBForLight(pVB, data, x0, y0, x1, y1, originX, originY,
			pLights, numLights);

#if defined(_WIN64)
	const bool fast = FastTerrainLightEnabled();
	DynamicTileInputs *tile = m_dynamicTileInputs ?
		&m_dynamicTileInputs[(originY / VERTEX_BUFFER_TILE_LENGTH) * m_numVBTilesX +
			originX / VERTEX_BUFFER_TILE_LENGTH] : nullptr;
	HeightMapTerrainWindow window;
	const unsigned control = _mm_getcsr() & ~0x3fu;
#if defined(RTS_W3D_TILE_INPUTS)
	HeightMapDynamicLightTile footprint;
	HeightMapDynamicLightVertexBounds vertexBounds = {};
	bool packed = useTileInputs();
#else
	const bool packed = false;
#endif
	if (tile || packed)
	{
		// Prove the complete normal stencil, including clamped and wrapped
		// right/bottom samples. An interior wrap always recaptures.
		const Int dx = m_map->getDrawOrgX(), dy = m_map->getDrawOrgY();
		const Int endX = originX + VERTEX_BUFFER_TILE_LENGTH;
		const Int endY = originY + VERTEX_BUFFER_TILE_LENGTH;
		sources.area = { x0, y0, x1, y1 };
		const bool contiguous = !m_needFullUpdate && TheGlobalData &&
			!TheGlobalData->m_isWorldBuilder && endX < m_x && endY < m_y &&
			VERTEX_BUFFER_TILE_LENGTH == HeightMapTerrainWindow::Length &&
			window.capture(m_map->getDataPtr(), m_map->getXExtent(), m_map->getYExtent(),
				getXWithOrigin(originX)+dx, getYWithOrigin(originY)+dy,
				getXWithOrigin(endX-1)+dx, getYWithOrigin(endY-1)+dy,
				getXWithOrigin(endX)+dx, getYWithOrigin(endY)+dy,
				m_map->getBorderSizeInline(), false);
		bool current = contiguous && tile && tile->matches(pVB->Get_Generation(), control, window, sources);
#if defined(RTS_W3D_TILE_INPUTS)
		static_assert(int(HeightMapDynamicLightTile::Side) == int(HeightMapTerrainWindow::Length),
			"One footprint bit per height cell");
		packed = packed && contiguous;
		if (packed && !current)
		{
			footprint.build(window, sources);
			if (tile)
				current = footprint.equivalent(*tile, pVB->Get_Generation(), control, window, sources,
					tile->vertexBounds);
		}
#endif
		if (current)
		{
			const TerrainTileStatus status = CheckTerrainLightTile(pVB,
				sizeof(VERTEX_FORMAT), tile->generation);
			if (status == TerrainTileStatus::Current)
				return 0;
			if (status == TerrainTileStatus::Failed)
			{
				tile->generation = 0;
				m_needFullUpdate = true;
				return -1;
			}
#if defined(RTS_W3D_TILE_INPUTS)
			// A flush that could not certify the image is a callback
			// boundary. Read the live stencil and publish no old proof.
			if (packed)
			{
				packed = false;
				tile->generation = 0;
				tile = nullptr;
			}
#endif
		}
		if (tile) tile->generation = 0;
		if (!contiguous) tile = nullptr;
	}
#else
	const bool fast = false;
#endif
	bool captured;
#if defined(RTS_W3D_TILE_INPUTS)
	if (packed)
	{
		captured = batch.initialize(width, height, 0, sources.count);
		if (captured)
		{
			footprint.capture(window, data, x0 - originX, y0 - originY, x1 - originX, y1 - originY,
				batch.inputVertices(), vertexBounds, [](int dx, int dy) {
					const Vector3 leftToRight(2 * MAP_XY_FACTOR, 0, MAP_HEIGHT_SCALE * dx);
					const Vector3 backToForward(0, 2 * MAP_XY_FACTOR, MAP_HEIGHT_SCALE * dy);
					Vector3 normal;
					Vector3::Normalized_Cross_Product(leftToRight, backToForward, &normal);
					return HeightMapDynamicLightTile::Normal{normal.X, normal.Y, normal.Z};
				});
			captured = HeightMapSelectDynamicLightContributors(sources.lights, sources.count,
				vertexBounds, batch.lights(), &batch.snapshot().lightCount);
		}
	}
	else
#endif
		captured = captureDynamicLightBatch(batch, data, x0, y0, x1, y1, originX, originY, sources);
	if (!captured || !batch.run(*service, nullptr, fast))
		return updateVBForLight(pVB, data, x0, y0, x1, y1, originX, originY,
			pLights, numLights);

	HeightMapDynamicLightUpload upload;
	if (!upload.plan(VERTEX_BUFFER_TILE_LENGTH, HEIGHTMAP_VERTEX_NUM,
		static_cast<unsigned>(x0 - originX), static_cast<unsigned>(y0 - originY),
		width, height))
	{
		m_needFullUpdate = true;
		return -1;
	}
	Bool published = false;
#if defined(_WIN64)
	if (pVB->Get_Vertex_Count() != HEIGHTMAP_VERTEX_NUM ||
		pVB->FVF_Info().Get_FVF_Size() != sizeof(VERTEX_FORMAT))
	{
		m_needFullUpdate = true;
		return -1;
	}
	static const bool stream = rts::performance::IsOne(rts::performance::Option("RTS_TILE_STREAM"));
	if (stream && !pVB->Engine_Refs())
	{
		const rts::render::NativeTerrainLightUpdate update = {
			batch.outputVertices(), batch.snapshot().vertexCount,
			upload.firstVertex, upload.rowStride, upload.rowVertices,
			sizeof(VERTEX_FORMAT), offsetof(VERTEX_FORMAT, diffuse)
		};
		rts::render::NativeTerrainLightReceipt receipt;
		published = pVB->Update_Terrain_Light(update, receipt);
		static TerrainLightTransferTotals totals;
		totals.record(published, receipt, upload.vertexCount);
	}
	else
#endif
	{
#if defined(_WIN64)
		// Both native locks use PRESERVE. Keep the complete write if older
		// pending updates or a reset could invalidate the untouched region.
		const bool narrow = upload.vertexCount < HEIGHTMAP_VERTEX_NUM &&
			pVB->Can_Preserve_Default_Vertices(sizeof(VERTEX_FORMAT), HEIGHTMAP_VERTEX_NUM);
		const unsigned start = narrow ? upload.firstVertex : 0;
		DX8VertexBufferClass::AppendLockClass lockVtxBuffer(pVB, start,
			narrow ? upload.vertexCount : HEIGHTMAP_VERTEX_NUM);
#else
		const unsigned start = 0;
		DX8VertexBufferClass::WriteLockClass lockVtxBuffer(pVB);
#endif
		VERTEX_FORMAT *hardware = (VERTEX_FORMAT *)lockVtxBuffer.Get_Vertex_Array();
		if (!hardware)
		{
			m_needFullUpdate = true;
			return -1;
		}
		upload.scatter(hardware + (upload.firstVertex - start), batch.outputVertices());
		published = lockVtxBuffer.Commit();
	}
	if (!published)
	{
		m_needFullUpdate = true;
		return -1;
	}
#if defined(_WIN64)
	// Keep the generation of the committed or proven unchanged image. A hit must
	// confirm completion and resource authority before skipping any writes.
	if (tile)
	{
#if defined(RTS_W3D_TILE_INPUTS)
		if (packed) tile->vertexBounds = vertexBounds;
#endif
		tile->remember(pVB->Get_Generation(), control, window, sources);
	}
#endif
	return 0;
}



//=============================================================================
// HeightMapRenderObjClass::doPartialUpdate
//=============================================================================
/** Updates a partial block of vertices from [x0,y0 to x1,y1]
The coordinates in partialRange are map cell coordinates, relative to the entire map.
The vertex coordinates and texture coordinates, as well as static lighting are updated.
*/
void HeightMapRenderObjClass::doPartialUpdate(const IRegion2D &partialRange, WorldHeightMap *htMap, RefRenderObjListIterator *pLightsIterator)
{
	// Adjust range into the current drawn map range.
	Int minX = partialRange.lo.x - htMap->getDrawOrgX();
	Int maxX = partialRange.hi.x - htMap->getDrawOrgX();
	Int minY = partialRange.lo.y - htMap->getDrawOrgY();
	Int maxY = partialRange.hi.y - htMap->getDrawOrgY();
	if (minX<0) minX = 0;
	if (minY<0) minY = 0;
	if (maxX > m_x-1) maxX = m_x-1;
	if (maxY > m_y-1) maxY = m_y-1;
	if (maxX < minX) return;
	if (maxY < minY) return;
	if (m_originX == 0 && m_originY == 0) {
		// simple case.
		updateBlock(minX, minY, maxX, maxY,
								htMap, pLightsIterator);
	}
	else
	{
		minY = minY+m_originY;
		maxY = maxY+m_originY;

		if (minY> m_y-1) {
			minY -= m_y-1;
 			maxY -= m_y-1;
		}
		if (maxY > m_y-1) {
			maxY -= m_y-1;
			updateBlock(0, minY, m_x-1, m_y-1, htMap, pLightsIterator);
			updateBlock(0, 0, m_x-1, maxY, htMap, pLightsIterator);
		} else {
			updateBlock(0, minY, m_x-1, maxY, htMap, pLightsIterator);
		}
	}

	if (!m_extraBlendTilePositions)
	{	//Need to allocate memory
		m_extraBlendTilePositions = NEW Int[DEFAULT_MAX_MAP_EXTRABLEND_TILES];
		m_extraBlendTilePositionsSize = DEFAULT_MAX_MAP_EXTRABLEND_TILES;
	}

	//Find list of all extra blend tiles used on map.  These are tiles with 3 materials/textures
	//over the same tile and require an extra render pass.

	Int i, j;
	//First remove any existing extra blend tiles within this partial region
	for (j=0; j<m_numExtraBlendTiles; j++)
	{	Int x = m_extraBlendTilePositions[j] & 0xffff;
		Int y = m_extraBlendTilePositions[j] >> 16;
		if (x >= partialRange.lo.x && x < partialRange.hi.x &&
			y >= partialRange.lo.y && y < partialRange.hi.y)
		{	//this tile is inside region being updated so remove it by shifting tile array
			memcpy(m_extraBlendTilePositions+j,m_extraBlendTilePositions+j+1,(m_numExtraBlendTiles-1-j)*sizeof(Int));
			m_numExtraBlendTiles--;
			j--;	//need to look at index j again because this tile was removed
		}
	}

	for (j=partialRange.lo.y; j<partialRange.hi.y; j++)
		for (i=partialRange.lo.x; i<partialRange.hi.x; i++)
		{
			if (j<0 || i<0) continue;
			Real U[4],V[4];
			UnsignedByte alpha[4];
			Bool flipState,cliffState;
			if (htMap->getExtraAlphaUVData(i,j,U,V,alpha,&flipState, &cliffState))
			{	if (m_numExtraBlendTiles >= m_extraBlendTilePositionsSize)
				{	//no more room to store extra blend tiles so enlarge the buffer.
					Int *tempPositions=NEW Int[m_extraBlendTilePositionsSize+512];
					memcpy(tempPositions, m_extraBlendTilePositions, m_extraBlendTilePositionsSize*sizeof(Int));
					delete [] m_extraBlendTilePositions;
					//enlarge by more tiles to reduce memory trashing
					m_extraBlendTilePositions = tempPositions;
					m_extraBlendTilePositionsSize += 512;
				}
				//Pack x and y position into single integer since maps are limited in size
				m_extraBlendTilePositions[m_numExtraBlendTiles]=i | (j <<16);
				m_numExtraBlendTiles++;
			}
		}
	updateShorelineTiles(partialRange.lo.x,partialRange.lo.y,partialRange.hi.x,partialRange.hi.y,htMap);

	updateViewImpassableAreas(TRUE, minX, maxX, minY, maxY);
}

//=============================================================================
// HeightMapRenderObjClass::updateBlock
//=============================================================================
/** Updates a block of vertices from [x0,y0 to x1,y1]
The vertex coordinates and texture coordinates, as well as static lighting are updated.
*/
Int HeightMapRenderObjClass::updateBlock(Int x0, Int y0, Int x1, Int y1,  WorldHeightMap *pMap, RefRenderObjListIterator *pLightsIterator)
{
#ifdef RTS_DEBUG
	DEBUG_ASSERTCRASH(x0>=0,  ("HeightMapRenderObjClass::UpdateBlock parameters extend beyond left edge."));
	DEBUG_ASSERTCRASH(y0>=0,  ("HeightMapRenderObjClass::UpdateBlock parameters extend beyond bottom edge."));
	DEBUG_ASSERTCRASH(x1<m_x, ("HeightMapRenderObjClass::UpdateBlock parameters extend beyond right edge."));
	DEBUG_ASSERTCRASH(y1<m_y, ("HeightMapRenderObjClass::UpdateBlock parameters extend beyond top edge."));
	DEBUG_ASSERTCRASH(x0<=x1, ("HeightMapRenderObjClass::UpdateBlock parameters have inside-out rectangle (on X)."));
	DEBUG_ASSERTCRASH(y0<=y1, ("HeightMapRenderObjClass::UpdateBlock parameters have inside-out rectangle (on Y)."));
#endif
	Invalidate_Cached_Bounding_Volumes();
	if (pMap && m_treeBuffer != nullptr) {
		TextureClass *atlas = pMap->getTerrainTexture();
#if defined(_WIN64)
		// Compare while the renderer still holds its old reference, so a
		// recycled address cannot masquerade as the same texture layout.
		if (m_staticTileInputs && (!atlas || atlas != m_stageZeroTexture ||
			!TheGlobalData || TheGlobalData->m_isWorldBuilder))
			for (Int n=0; n<m_numVertexBufferTiles; ++n)
				m_staticTileInputs[n].hasWindow = false;
#endif
		REF_PTR_SET(m_stageZeroTexture, atlas);
		REF_PTR_SET(m_stageOneTexture, pMap->getAlphaTerrainTexture());
	}

	Int i,j;
	Int originX,originY;
	RadarTerrainPrepareService &terrainService = GetRadarTerrainPrepareService();
	Bool terrainLeaseHeld = false;
	RadarTerrainConsumerLeaseScope terrainLease(terrainService,
		terrainLeaseHeld);
#if defined(_WIN64)
	HeightMapTerrainBatch batch;
#endif
	//step through each vertex buffer that needs updating
	for (j=0; j<m_numVBTilesY; j++)
	{
		originY=j*VERTEX_BUFFER_TILE_LENGTH;	//location of this VB on the large full-size heightmap
		Int yMin, yMax;
		yMin = originY;
		if (y0>yMin) yMin = y0;
		yMax = originY+VERTEX_BUFFER_TILE_LENGTH;
		if (y1<yMax) yMax = y1;
		if (yMin >= yMax) {
			continue;
		}
		for (i=0; i<m_numVBTilesX; i++)
		{
			originX=i*VERTEX_BUFFER_TILE_LENGTH;	//location of this VB on the large full-size heightmap
			Int xMin, xMax;
			xMin = originX;
			if (xMin<x0) xMin = x0;
			xMax = originX+VERTEX_BUFFER_TILE_LENGTH;
			if (xMax>x1) xMax = x1;
			if (xMin >= xMax) {
				continue;
			}
			DX8VertexBufferClass *pVB = getVertexBufferTile(i, j);
			VERTEX_FORMAT *pData = getVertexBufferBackup(i, j);
#if !defined(_WIN64)
			HeightMapTerrainBatch batch;
#endif
			updateVBWithTerrainPreparation(batch, pVB, pData, xMin, yMin,
				xMax, yMax, originX, originY, pMap, pLightsIterator,
				&terrainService, &terrainLeaseHeld);
		}
	}

	return 0;
}


//-----------------------------------------------------------------------------
//         Public Functions
//-----------------------------------------------------------------------------

//=============================================================================
// HeightMapRenderObjClass::~HeightMapRenderObjClass
//=============================================================================
/** Destructor. Releases w3d assets. */
//=============================================================================
HeightMapRenderObjClass::~HeightMapRenderObjClass()
{
	freeMapResources();

	delete [] m_extraBlendTilePositions;
	m_extraBlendTilePositions = nullptr;
}

//=============================================================================
// HeightMapRenderObjClass::HeightMapRenderObjClass
//=============================================================================
/** Constructor. Mostly nulls out the member variables. */
//=============================================================================
HeightMapRenderObjClass::HeightMapRenderObjClass():
m_extraBlendTilePositions(nullptr),
m_numExtraBlendTiles(0),
m_numVisibleExtraBlendTiles(0),
m_extraBlendTilePositionsSize(0),
m_vertexBufferTiles(nullptr),
m_vertexBufferBackup(nullptr),
#if defined(_WIN64)
m_staticTileInputs(nullptr),
m_dynamicTileInputs(nullptr),
#endif
m_originX(0),
m_originY(0),
m_desiredDrawWidth(WorldHeightMap::NORMAL_DRAW_WIDTH),
m_desiredDrawHeight(WorldHeightMap::NORMAL_DRAW_HEIGHT),
m_oversizeDrawWidth(0),
m_oversizeDrawHeight(0),
m_indexBuffer(nullptr),
m_numVBTilesX(0),
m_numVBTilesY(0),
m_numVertexBufferTiles(0),
m_numBlockColumnsInLastVB(0),
m_numBlockRowsInLastVB(0)
{
	TheHeightMap = this;
}


//=============================================================================
// HeightMapRenderObjClass::adjustTerrainLOD
//=============================================================================
/** Adjust the terrain Level Of Detail.  If adj > 0 , increases LOD 1 step, if
adj < 0 decreases it one step, if adj==0, then just sets up for the current LOD */
//=============================================================================
void HeightMapRenderObjClass::adjustTerrainLOD(Int adj)
{
	BaseHeightMapRenderObjClass::adjustTerrainLOD(adj);

	return;

#if 0
	if (adj>0 && TheGlobalData->m_terrainLOD<TERRAIN_LOD_MAX) TheWritableGlobalData->m_terrainLOD=(TerrainLOD)(TheGlobalData->m_terrainLOD+1);
	if (adj<0 && TheGlobalData->m_terrainLOD>TERRAIN_LOD_MIN) TheWritableGlobalData->m_terrainLOD=(TerrainLOD)(TheGlobalData->m_terrainLOD-1);

	switch (TheGlobalData->m_terrainLOD) {
		case	TERRAIN_LOD_MIN: TheWritableGlobalData->m_useCloudMap = false;
									TheWritableGlobalData->m_useLightMap = false ;
									TheWritableGlobalData->m_useWaterPlane = false;
									break;
		case TERRAIN_LOD_NO_CLOUDS: TheWritableGlobalData->m_useCloudMap = false;
									TheWritableGlobalData->m_useLightMap = false;
									TheWritableGlobalData->m_useWaterPlane = false;
									break;
		default:
		case TERRAIN_LOD_NO_WATER: TheWritableGlobalData->m_useCloudMap = true;
									TheWritableGlobalData->m_useLightMap = true;
									TheWritableGlobalData->m_useWaterPlane = false;
									break;
		case TERRAIN_LOD_MAX: TheWritableGlobalData->m_useCloudMap = true;
									TheWritableGlobalData->m_useLightMap = true;
									TheWritableGlobalData->m_useWaterPlane = true;
									break;
	}
	if (m_map==nullptr) return;
	m_map->setDrawOrg(m_map->getDrawOrgX(), m_map->getDrawOrgX());
	if (m_shroud)
		m_shroud->reset();	//need reset here since initHeightData will load new shroud.
	this->initHeightData(m_map->getDrawWidth(),
											m_map->getDrawHeight(), m_map, nullptr);
	staticLightingChanged();
	if (TheTacticalView) {
		TheTacticalView->forceRedraw();
	}
#endif
}

//=============================================================================
// HeightMapRenderObjClass::ReleaseResources
//=============================================================================
/** Releases all w3d assets, to prepare for Reset device call. */
//=============================================================================
void HeightMapRenderObjClass::ReleaseResources()
{
	BaseHeightMapRenderObjClass::ReleaseResources();
}

//=============================================================================
// HeightMapRenderObjClass::ReAcquireResources
//=============================================================================
/** Reallocates all W3D assets after a reset.. */
//=============================================================================
void HeightMapRenderObjClass::ReAcquireResources()
{
	BaseHeightMapRenderObjClass::ReAcquireResources();
}

//=============================================================================
// HeightMapRenderObjClass::reset
//=============================================================================
/** Updates the macro noise/lightmap texture (pass 3) */
//=============================================================================
void HeightMapRenderObjClass::reset()
{
	BaseHeightMapRenderObjClass::reset();
	m_oversizeDrawWidth = 0;
	m_oversizeDrawHeight = 0;
}

//=============================================================================
// HeightMapRenderObjClass::oversizeTerrain
//=============================================================================
/** Sets the terrain oversize amount. */
//=============================================================================
void HeightMapRenderObjClass::oversizeTerrain(Int tilesToOversize)
{
	if (tilesToOversize>0)
	{
		m_oversizeDrawWidth = WorldHeightMap::NORMAL_DRAW_WIDTH + VERTEX_BUFFER_TILE_LENGTH * tilesToOversize;
		m_oversizeDrawHeight = WorldHeightMap::NORMAL_DRAW_HEIGHT + VERTEX_BUFFER_TILE_LENGTH * tilesToOversize;
		setTerrainDrawSize(0, 0);
	}
	else
	{
		m_oversizeDrawWidth = 0;
		m_oversizeDrawHeight = 0;
		setTerrainDrawSize(m_desiredDrawWidth, m_desiredDrawHeight);
	}
}

void HeightMapRenderObjClass::setTerrainDrawSize(Int width, Int height)
{
	if (m_map == nullptr)
		return;

	if (width > 0)
		m_desiredDrawWidth = width;

	if (height > 0)
		m_desiredDrawHeight = height;

	width = std::max(m_oversizeDrawWidth, m_desiredDrawWidth);
	height = std::max(m_oversizeDrawHeight, m_desiredDrawHeight);

	width = std::min(width, m_map->getXExtent());
	height = std::min(height, m_map->getYExtent());

	if (width == m_map->getDrawWidth() && height == m_map->getDrawHeight())
		return;

	Int dx = width-m_map->getDrawWidth();
	Int dy = height-m_map->getDrawHeight();
	m_map->setDrawWidth(width);
	m_map->setDrawHeight(height);
	dx /= 2;
	dy /= 2;
	Int newOrgX = m_map->getDrawOrgX()-dx;
	Int newOrgY = m_map->getDrawOrgY()-dy;
	m_map->setDrawOrg(newOrgX,newOrgY);
	m_originX = 0;
	m_originY = 0;
	if (m_shroud)
		m_shroud->reset();
	//delete m_shroud;
	//m_shroud = nullptr;
	initHeightData(m_map->getDrawWidth(), m_map->getDrawHeight(), m_map, nullptr, FALSE);
	scheduleFullUpdate();
}




//=============================================================================
// HeightMapRenderObjClass::initHeightData
//=============================================================================
/** Allocate a heightmap of x by y vertices and fill with initial height values.
Also allocates all rendering resources such as vertex buffers, index buffers,
shaders, and materials.*/
//=============================================================================
Int HeightMapRenderObjClass::initHeightData(Int x, Int y, WorldHeightMap *pMap, RefRenderObjListIterator *pLightsIterator, Bool updateExtraPassTiles)
{
	BaseHeightMapRenderObjClass::initHeightData(x, y, pMap, pLightsIterator, updateExtraPassTiles);
	Int i,j;
//	Int	vertsPerRow=x*2-2;
//	Int	vertsPerColumn=y*2-2;

	HeightSampleType *data = nullptr;
	if (pMap) {
		data = pMap->getDataPtr();
	}

	if (updateExtraPassTiles)
	{
		m_numExtraBlendTiles = 0;
		//Do some preprocessing on map to extract useful data
		if (pMap)
		{
			Int m_mapDX=pMap->getXExtent();
			Int m_mapDY=pMap->getYExtent();
			if (!m_extraBlendTilePositions)
			{	//Need to allocate memory
				m_extraBlendTilePositions = NEW Int[DEFAULT_MAX_MAP_EXTRABLEND_TILES];
				m_extraBlendTilePositionsSize = DEFAULT_MAX_MAP_EXTRABLEND_TILES;
			}

			//Find list of all extra blend tiles used on map.  These are tiles with 3 materials/textures
			//over the same tile and require an extra render pass.
			for (j=0; j<(m_mapDY-1); j++)
				for (i=0; i<(m_mapDX-1); i++)
				{
					Real U[4],V[4];
					UnsignedByte alpha[4];
					Bool flipState,cliffState;
					if (pMap->getExtraAlphaUVData(i,j,U,V,alpha,&flipState, &cliffState))
					{	if (m_numExtraBlendTiles >= m_extraBlendTilePositionsSize)
						{	//no more room to store extra blend tiles so enlarge the buffer.
							Int *tempPositions=NEW Int[m_extraBlendTilePositionsSize+512];
							memcpy(tempPositions, m_extraBlendTilePositions, m_extraBlendTilePositionsSize*sizeof(Int));
							delete [] m_extraBlendTilePositions;
							//enlarge by more tiles to reduce memory trashing
							m_extraBlendTilePositions = tempPositions;
							m_extraBlendTilePositionsSize += 512;
						}
						//Pack x and y position into single integer since maps are limited in size
						m_extraBlendTilePositions[m_numExtraBlendTiles]=i | (j <<16);
						m_numExtraBlendTiles++;
					}
				}
		}
	}

	m_originX = 0;
	m_originY = 0;
	scheduleFullUpdate();

	// If the size changed, we need to allocate.
	Bool needToAllocate = (x != m_x || y != m_y);
	// If the textures aren't allocated (usually because of a hardware reset) need to allocate.
	if (m_stageOneTexture == nullptr) {
		needToAllocate = true;
	}
	if (data && needToAllocate && m_treeBuffer != nullptr)
	{	//requested heightmap different from old one.
		freeIndexVertexBuffers();
		//Create static index buffers.  These will index the vertex buffers holding the map.
		m_indexBuffer=NEW_REF(DX8IndexBufferClass,(VERTEX_BUFFER_TILE_LENGTH*VERTEX_BUFFER_TILE_LENGTH*2*3));

		// Fill up the IB
		DX8IndexBufferClass::WriteLockClass lockIdxBuffer(m_indexBuffer);
		UnsignedShort *ib=lockIdxBuffer.Get_Index_Array();

		for (j=0; j<(VERTEX_BUFFER_TILE_LENGTH*VERTEX_BUFFER_TILE_LENGTH*4); j+=VERTEX_BUFFER_TILE_LENGTH*4)
		{
			for (i=j; i<(j+VERTEX_BUFFER_TILE_LENGTH*4); i+=4)	//4 vertices per 2x2 block
			{
				ib[0]=i;
				ib[1]=i+2;
				ib[2]=i+3;

				ib[3]=i;
				ib[4]=i+1;
				ib[5]=i+2;

				ib+=6;	//skip the 6 indices we just filled
			}
		}

		//Get number of vertex buffers needed to hold current map
		//First round dimensions to next multiple of VERTEX_BUFFER_TILE_LENGTH since that's our block size
		m_numVBTilesX=1;
		for (i=VERTEX_BUFFER_TILE_LENGTH+1; i<x;)
		{	i+=VERTEX_BUFFER_TILE_LENGTH;
			m_numVBTilesX++;
		}
		m_numVBTilesY=1;
		for (j=VERTEX_BUFFER_TILE_LENGTH+1; j<y;)
		{	j+=VERTEX_BUFFER_TILE_LENGTH;
			m_numVBTilesY++;
		}

		m_numBlockColumnsInLastVB=(x-1)%VERTEX_BUFFER_TILE_LENGTH;	//right border within last VB
		m_numBlockRowsInLastVB=(y-1)%VERTEX_BUFFER_TILE_LENGTH;	//bottom border within last VB

		m_numVertexBufferTiles=m_numVBTilesX*m_numVBTilesY;
		m_x=x;
		m_y=y;

		m_vertexBufferTiles = NEW DX8VertexBufferClass*[m_numVertexBufferTiles];
		m_vertexBufferBackup = NEW VERTEX_FORMAT [m_numVertexBufferTiles * HEIGHTMAP_VERTEX_NUM];
#if defined(_WIN64)
		// Bound optional storage independently of oversized cinematic windows.
		if (m_numVertexBufferTiles > 0 && static_cast<size_t>(m_numVertexBufferTiles) <=
			(16u * 1024u * 1024u) / sizeof(StaticTileInputs))
		{
			try { m_staticTileInputs = NEW StaticTileInputs[m_numVertexBufferTiles]; }
			catch (...) { m_staticTileInputs = nullptr; }
			if (m_staticTileInputs)
				for (i=0; i<m_numVertexBufferTiles; ++i)
					m_staticTileInputs[i].generation = 0;
		}
		if (FastTerrainLightEnabled() && m_numVertexBufferTiles > 0 &&
			static_cast<size_t>(m_numVertexBufferTiles) <=
				(2u * 1024u * 1024u) / sizeof(DynamicTileInputs))
		{
			try { m_dynamicTileInputs = NEW DynamicTileInputs[m_numVertexBufferTiles]; }
			catch (...) { m_dynamicTileInputs = nullptr; }
			if (m_dynamicTileInputs)
				for (i=0; i<m_numVertexBufferTiles; ++i)
					m_dynamicTileInputs[i].generation = 0;
		}
#endif

		for (i=0; i<m_numVertexBufferTiles; i++) {
#ifdef USE_NORMALS
			m_vertexBufferTiles[i] = NEW_REF(DX8VertexBufferClass,(GAME_VERTEX_XYZNUV2,HEIGHTMAP_VERTEX_NUM,DX8VertexBufferClass::USAGE_DEFAULT));
#else
			m_vertexBufferTiles[i] = NEW_REF(DX8VertexBufferClass,(GAME_VERTEX_FORMAT,HEIGHTMAP_VERTEX_NUM,DX8VertexBufferClass::USAGE_DEFAULT));
#endif
		}

		//go with a preset material for now.
	}

	updateBlock(0,0,x-1,y-1,pMap,pLightsIterator);

	return 0;
}


//=============================================================================
// HeightMapRenderObjClass::On_Frame_Update
//=============================================================================
// Updates the diffuse color values in the vertices as affected by the dynamic
// lights.
// TheSuperHackers @bugfix xezon 15/12/2025 Now draws the dynamic lights
// properly on the entirety of the drawable map region.
//=============================================================================
void HeightMapRenderObjClass::On_Frame_Update()
{
	BaseHeightMapRenderObjClass::On_Frame_Update();
	Int i,j,k;
	Int originX,originY;
	if (Scene==nullptr) return;
	RTS3DScene *pMyScene = (RTS3DScene *)Scene;


	RefRenderObjListIterator pDynamicLightsIterator(pMyScene->getDynamicLights());
	if (m_map == nullptr) {
		return;
	}

#ifdef DO_UNIT_TIMINGS
#pragma MESSAGE("*** WARNING *** DOING DO_UNIT_TIMINGS!!!!")
	return;
#endif

#ifdef EXTENDED_STATS
	if (rts::render::IsGameTerrainRenderingDisabled()) {
		return;
	}
#endif

	Int numDynaLights=0;
	W3DDynamicLight *enabledLights[MAX_ENABLED_DYNAMIC_LIGHTS];

	const Int xCoordMin = m_map->getDrawOrgX() - m_map->getBorderSizeInline();
	const Int yCoordMin = m_map->getDrawOrgY() - m_map->getBorderSizeInline();
	const Int xCoordMax = xCoordMin + m_map->getDrawWidth();
	const Int yCoordMax = yCoordMin + m_map->getDrawHeight();

	for (pDynamicLightsIterator.First(); !pDynamicLightsIterator.Is_Done(); pDynamicLightsIterator.Next())
	{
		W3DDynamicLight *pLight = (W3DDynamicLight*)pDynamicLightsIterator.Peek_Obj();
		pLight->m_processMe = false;
		if (pLight->m_enabled || pLight->m_priorEnable) {
			Real range = pLight->Get_Attenuation_Range();
			if (pLight->m_priorEnable) {
				pLight->m_prevMinX = pLight->m_minX;
				pLight->m_prevMinY = pLight->m_minY;
				pLight->m_prevMaxX = pLight->m_maxX;
				pLight->m_prevMaxY = pLight->m_maxY;
			}
			Vector3	pos = pLight->Get_Position();
			pLight->m_minX = (pos.X-range)/MAP_XY_FACTOR;
			pLight->m_maxX = (pos.X+range)/MAP_XY_FACTOR+1.0f;
			pLight->m_minY = (pos.Y-range)/MAP_XY_FACTOR;
			pLight->m_maxY = (pos.Y+range)/MAP_XY_FACTOR+1.0f;
			if (!pLight->m_priorEnable) {
				pLight->m_prevMinX = pLight->m_minX;
				pLight->m_prevMinY = pLight->m_minY;
				pLight->m_prevMaxX = pLight->m_maxX;
				pLight->m_prevMaxY = pLight->m_maxY;
			}

			if (pLight->m_minX < xCoordMax &&
					pLight->m_minY < yCoordMax &&
					pLight->m_maxX > xCoordMin &&
					pLight->m_maxY > yCoordMin) {
				pLight->m_processMe = TRUE;
			} else if (pLight->m_prevMinX < xCoordMax &&
					pLight->m_prevMinY < yCoordMax &&
					pLight->m_prevMaxX > xCoordMin &&
					pLight->m_prevMaxY > yCoordMin) {
				pLight->m_processMe = TRUE;
			} else {
				pLight->m_processMe = false;
			}
			if (pLight->m_processMe) {
				enabledLights[numDynaLights] = pLight;
				numDynaLights++;
				if (numDynaLights == MAX_ENABLED_DYNAMIC_LIGHTS) {
					break;
				}
			}
		}
		pLight->m_priorEnable = pLight->m_enabled;
	}
	if (numDynaLights > 0) {
#if !OPTIMIZED_HEIGHTMAP_LIGHTING && !defined(USE_NORMALS)
		HeightMapDynamicLightBounds lightBounds[MAX_ENABLED_DYNAMIC_LIGHTS];
		for (k = 0; k < numDynaLights; ++k)
			lightBounds[k] = dynamicLightBounds(*enabledLights[k]);
#endif
		//step through each vertex buffer that needs updating
		for (j=0; j<m_numVBTilesY; j++)
		{
			originY=j*VERTEX_BUFFER_TILE_LENGTH;	//location of this VB on the large full-size heightmap
			Int yMin, yMax;
			yMin = originY;
			yMax = originY+VERTEX_BUFFER_TILE_LENGTH;
			Bool intersect = false;
			Int yCoordMin = getYWithOrigin(yMin)+m_map->getDrawOrgY()-m_map->getBorderSizeInline();
			Int yCoordMax = getYWithOrigin(yMax-1)+m_map->getDrawOrgY()+1-m_map->getBorderSizeInline();
			if (yCoordMax>yCoordMin) {
				// no wrap occurred.
				for (k=0; k<numDynaLights; k++) {
					if (enabledLights[k]->m_minY < yCoordMax &&
						enabledLights[k]->m_maxY > yCoordMin) {
						intersect = true;
						break;
					}
					if (enabledLights[k]->m_prevMinY < yCoordMax &&
						enabledLights[k]->m_prevMaxY > yCoordMin) {
						intersect = true;
						break;
					}
				}
			} else {
				// wrap occurred, so we are outside of this range.
				int tmp=yCoordMin;
				yCoordMin = yCoordMax;
				yCoordMax = tmp;
				for (k=0; k<numDynaLights; k++) {
					if (enabledLights[k]->m_minY <=  yCoordMin ||
						enabledLights[k]->m_maxY >= yCoordMax) {
						intersect = true;
						break;
					}
					if (enabledLights[k]->m_prevMinY <=  yCoordMin ||
						enabledLights[k]->m_prevMaxY >= yCoordMax) {
						intersect = true;
						break;
					}
				}
			}
			if (!intersect) {
				continue;
			}

			for (i=0; i<m_numVBTilesX; i++)
			{
				originX=i*VERTEX_BUFFER_TILE_LENGTH;	//location of this VB on the large full-size heightmap
				Int xMin, xMax;
				xMin = originX;
				xMax = originX+VERTEX_BUFFER_TILE_LENGTH;

				Bool intersect = false;
				Int xCoordMin = getXWithOrigin(xMin)+m_map->getDrawOrgX()-m_map->getBorderSizeInline();
				Int xCoordMax = getXWithOrigin(xMax-1)+m_map->getDrawOrgX()+1-m_map->getBorderSizeInline();
				if (xCoordMax>xCoordMin) {
					// no wrap occurred.
					for (k=0; k<numDynaLights; k++) {
						if (enabledLights[k]->m_minX < xCoordMax &&
							enabledLights[k]->m_maxX > xCoordMin) {
							intersect = true;
							break;
						}
						if (enabledLights[k]->m_prevMinX < xCoordMax &&
							enabledLights[k]->m_prevMaxX > xCoordMin) {
							intersect = true;
							break;
						}
					}
				} else {
					// wrap occurred, so we are outside of this range.
					int tmp=xCoordMin;
					xCoordMin = xCoordMax;
					xCoordMax = tmp;
					for (k=0; k<numDynaLights; k++) {
						if (enabledLights[k]->m_minX <=  xCoordMin ||
							enabledLights[k]->m_maxX >= xCoordMax) {
							intersect = true;
							break;
						}
						if (enabledLights[k]->m_prevMinX <=  xCoordMin ||
							enabledLights[k]->m_prevMaxX >= xCoordMax) {
							intersect = true;
							break;
						}
					}
				}
				if (!intersect) {
					continue;
				}
#if !OPTIMIZED_HEIGHTMAP_LIGHTING && !defined(USE_NORMALS)
				int xCoords[VERTEX_BUFFER_TILE_LENGTH];
				int yCoords[VERTEX_BUFFER_TILE_LENGTH];
				for (k = 0; k < VERTEX_BUFFER_TILE_LENGTH; ++k)
				{
					xCoords[k] = getXWithOrigin(originX + k) +
						m_map->getDrawOrgX() - m_map->getBorderSizeInline();
					yCoords[k] = getYWithOrigin(originY + k) +
						m_map->getDrawOrgY() - m_map->getBorderSizeInline();
				}
				HeightMapDynamicLightEnvelope envelope;
				const bool hasLightCells = HeightMapFindDynamicLightEnvelope(
					xCoords, VERTEX_BUFFER_TILE_LENGTH, yCoords,
					VERTEX_BUFFER_TILE_LENGTH, lightBounds, numDynaLights,
					envelope);
				if (hasLightCells)
				{
					xMin = originX + envelope.x0;
					xMax = originX + envelope.x1;
					yMin = originY + envelope.y0;
					yMax = originY + envelope.y1;
				}
#endif
				DX8VertexBufferClass *pVB = getVertexBufferTile(i, j);
				VERTEX_FORMAT *pData = getVertexBufferBackup(i, j);
#if defined(_WIN64)
				// Clear before even attempting a dynamic write, including failed locks.
				if (m_staticTileInputs)
					m_staticTileInputs[j*m_numVBTilesX+i].generation = 0;
#if !OPTIMIZED_HEIGHTMAP_LIGHTING && !defined(USE_NORMALS)
				if (!hasLightCells && FastTerrainLightEnabled() && !m_needFullUpdate && pVB)
				{
					// The separate X/Y broad checks can pick different lights.
					// A stable image requires no copy if neither footprint hits.
					const TerrainTileStatus status = CheckTerrainLightTile(pVB,
						sizeof(VERTEX_FORMAT), pVB->Get_Generation());
					if (status == TerrainTileStatus::Current)
					{
						// The serial loop reads the live bounds after its lock.
						for (k = 0; k < numDynaLights; ++k)
						{
							const HeightMapDynamicLightBounds current =
								dynamicLightBounds(*enabledLights[k]);
							if (memcmp(&current, &lightBounds[k], sizeof(current))) break;
						}
						if (k == numDynaLights) continue;
					}
					if (status == TerrainTileStatus::Failed)
					{
						m_needFullUpdate = true;
						continue;
					}
				}
#endif
#endif
				RadarTerrainPrepareService &lightService =
					GetRadarTerrainPrepareService();
				Bool lightLeaseHeld = false;
#if (OPTIMIZED_HEIGHTMAP_LIGHTING)
				updateVBForLight(pVB, pData, xMin, yMin, xMax, yMax, originX,
					originY, enabledLights, numDynaLights);
#elif defined(USE_NORMALS)
				/* Normal-mapped builds keep the legacy no-diffuse path. */
				updateVBForLight(pVB, pData, xMin, yMin, xMax, yMax, originX,
					originY, enabledLights, numDynaLights);
#else
				// Empty tiles without a stable native image still take the
				// original serial lock/Commit and recovery path.
				if (hasLightCells && lightService.tryAcquire(5))
				{
					lightLeaseHeld = true;
					updateVBForLightWithPreparation(pVB, pData, xMin, yMin,
						xMax, yMax, originX, originY, enabledLights,
						numDynaLights, &lightService);
				}
				else
				{
					updateVBForLight(pVB, pData, xMin, yMin, xMax, yMax,
						originX, originY, enabledLights, numDynaLights);
				}
#endif
				if (lightLeaseHeld)
					lightService.release(5);
			}
		}
	}
}

//=============================================================================
// HeightMapRenderObjClass::staticLightingChanged
//=============================================================================
/** Notification that all lighting needs to be recalculated. */
//=============================================================================
void HeightMapRenderObjClass::staticLightingChanged()
{
	BaseHeightMapRenderObjClass::staticLightingChanged();
}

#define CENTER_LIMIT 2
#define BIG_JUMP 16
#define WIDE_STEP 32

static Int visMinX, visMinY, visMaxX, visMaxY;
static Bool check(const FrustumClass & frustum, WorldHeightMap *pMap, Int x, Int y)
{
	if (x<0 || y<0) return(false);
	if (x>= pMap->getXExtent() || y>= pMap->getYExtent()) return(false);
	if (x >= visMinX && y >= visMinY && x <=visMaxX && y <= visMaxY) {
		return(true);
	}
	Int height = pMap->getHeight(x, y);
	Vector3 loc((x-pMap->getBorderSizeInline())*MAP_XY_FACTOR, (y-pMap->getBorderSizeInline())*MAP_XY_FACTOR, height*MAP_HEIGHT_SCALE);
	if (CollisionMath::Overlap_Test(frustum,loc) == CollisionMath::INSIDE) {
		if (x<visMinX) visMinX=x;
		if (x>visMaxX) visMaxX=x;
		if (y<visMinY) visMinY=y;
		if (y>visMaxY) visMaxY=y;
		return(true);
	}
	return(false);
}

static void calcVis(const FrustumClass & frustum, WorldHeightMap *pMap, Int minX, Int minY, Int maxX, Int maxY, Int limit)
{
	if (maxX-minX<2) return;
	if (maxY-minY<2) return;
	if (minX >=visMinX && minY >= visMinY && maxX <=visMaxX && maxY <= visMaxY) {
		return;
	}
	Int midX = (minX+maxX)/2;
	Int midY = (minY+maxY)/2;
	Bool recurse1 = maxX-minX>=limit;
	Bool recurse2 = recurse1;
	Bool recurse3 = recurse1;
	Bool recurse4 = recurse1;
	/* boxes are:

			1     2


			3			4 */

	if (check(frustum, pMap, midX, maxY)) {
		recurse1=true;
		recurse2=true;
	}
	if (check(frustum, pMap, midX, minY)) {
		recurse3=true;
		recurse4=true;
	}
	if (check(frustum, pMap, midX, midY)) {
		recurse1=true;
		recurse2=true;
		recurse3=true;
		recurse4=true;
	}
	if (check(frustum, pMap, minX, midY)) {
		recurse1=true;
		recurse3=true;
	}
	if (check(frustum, pMap, maxX, midY)) {
		recurse2=true;
		recurse4=true;
	}
	if (recurse1) {
		calcVis(frustum, pMap, minX, midY, midX, maxY, limit);
	}
	if (recurse2) {
		calcVis(frustum, pMap, midX, midY, maxX, maxY, limit);
	}
	if (recurse3) {
		calcVis(frustum, pMap, minX, minY, midX, midY, limit);
	}
	if (recurse4) {
		calcVis(frustum, pMap, midX, minY, maxX, midY, limit);
	}
}





//=============================================================================
// HeightMapRenderObjClass::updateCenter
//=============================================================================
/** Updates the positioning of the drawn portion of the height map in the
heightmap.  As the view slides around, this determines what is the actually
rendered portion of the terrain. Only a small section is rendered at any time.
*/
//=============================================================================
void HeightMapRenderObjClass::updateCenter(CameraClass *camera, const Vector3 *cameraPivot, RefRenderObjListIterator *pLightsIterator)
{
	if (m_map==nullptr) {
		return;
	}
	if (m_updating) {
		return;
	}
	if (m_vertexBufferTiles ==nullptr)
		return;		//did not initialize resources yet.

	{
		rts::render_asset_timing::Scope baseTiming("terrain-center-base");
		BaseHeightMapRenderObjClass::updateCenter(camera, cameraPivot, pLightsIterator);
	}

	m_updating = true;

	if (m_x >= m_map->getXExtent() && m_y >= m_map->getYExtent())
	{
		if (m_needFullUpdate)
		{
			rts::render_asset_timing::Scope rebuildTiming("terrain-center-dirty-block", "whole-map");
			m_needFullUpdate = false;
			updateBlock(0, 0, m_x-1, m_y-1, m_map, pLightsIterator);
		}

		m_updating = false;
		return; // no need to center.
	}

	const Real cameraPitch = asin(fabs(camera->Get_Forward_Dir().Z));
	Int newOrgX;
	Int newOrgY;

	if (cameraPitch > ViewDefaultLowPitchRadians)
	{
		// TheSuperHackers @info This is the original code to determine the center position for the visible terrain area.
		// It is relatively expensive and breaks when the frustum planes can no longer intersect with the terrain at low camera
		// pitch or when the camera is too far from the terrain, but it is very accurate when the camera is close to the
		// terrain. For now, we prefer to keep this code for the original camera pitch and above.

		// determine the ray corresponding to the camera and distance to projection plane
		const Matrix3D& camera_matrix = camera->Get_Transform();
		Vector3 camera_location  = camera->Get_Position();
		Vector3 rayLocation;
		Vector3 rayDirection;
		Vector3 rayDirectionPt;
		// the projected ray has the same origin as the camera
		rayLocation = camera_location;
		// determine the location of the screen coordinate in camera-model space
		const ViewportClass &viewport = camera->Get_Viewport();
		Int i, j, minHt;

		Real intersectionZ;
		minHt = m_map->getMaxHeightValue();
		for (j=0; j<m_y; j+=4) {
			for (i=0; i<m_x; i+=4) {
				Short cur = m_map->getDisplayHeight(i,j);
				if (cur<minHt) minHt = cur;
			}
		}
		intersectionZ = (float)minHt;
	//	float aspect = camera->Get_Aspect_Ratio();

		Vector2 min,max;
		camera->Get_View_Plane(min,max);
		float xscale = (max.X - min.X);
		float yscale = (max.Y - min.Y);

		float zmod = -1.0; // Scene->vpd; // Note: view plane distance is now always 1.0 from the camera
		float minX = 200000;
		float maxX = -minX;
		float minY = 200000;
		float maxY = -minY;
		for (i=0; i<2; i++) {
			for (j=0; j<2; j++) {
				float xmod = (-i + 0.5 + viewport.Min.X) * zmod * xscale;// / aspect;
				float ymod = (j - 0.5 - viewport.Min.Y) * zmod * yscale;// * aspect;

				// transform the screen coordinates by the camera's matrix into world coordinates.
				float x = zmod * camera_matrix[0][2] + xmod * camera_matrix[0][0] + ymod * camera_matrix[0][1];
				float y = zmod * camera_matrix[1][2] + xmod * camera_matrix[1][0] + ymod * camera_matrix[1][1];
				float z = zmod * camera_matrix[2][2] + xmod * camera_matrix[2][0] + ymod * camera_matrix[2][1];

				rayDirection.Set(x,y,z);
				rayDirection.Normalize();
				rayDirectionPt = rayLocation+rayDirection;

				x = Vector3::Find_X_At_Z(intersectionZ, rayLocation, rayDirectionPt);
				y = Vector3::Find_Y_At_Z(intersectionZ, rayLocation, rayDirectionPt);
				if (x<minX) minX = x;
				if (x>maxX) maxX = x;
				if (y<minY) minY = y;
				if (y>maxY) maxY = y;
			}
		}

		// convert back to cell indexes.
		minX /= MAP_XY_FACTOR;
		maxX /= MAP_XY_FACTOR;
		minY /= MAP_XY_FACTOR;
		maxY /= MAP_XY_FACTOR;

		minX += m_map->getBorderSizeInline();
		maxX += m_map->getBorderSizeInline();
		minY += m_map->getBorderSizeInline();
		maxY += m_map->getBorderSizeInline();

		visMinX = m_map->getXExtent();
		visMinY = m_map->getYExtent();
		visMaxX = 0;
		visMaxY = 0;

		///< @todo find out why values go out of range
		if (minX<0) minX=0;
		if (minY<0) minY=0;
		if (maxX > visMinX) maxX = visMinX;
		if (maxY > visMinY) maxY = visMinY;

		const FrustumClass & frustum = camera->Get_Frustum();
		Int limit = (maxX-minX)/2;
		if (limit > WIDE_STEP/2) {
			limit=WIDE_STEP/2;
		}
		calcVis(frustum, m_map, minX-WIDE_STEP/2, minY-WIDE_STEP/2, maxX+WIDE_STEP/2, maxY+WIDE_STEP/2, limit);

		newOrgX = (visMaxX+visMinX)/2 - m_x/2;
		newOrgY = (visMaxY+visMinY)/2 - m_y/2;
	}
	else
	{
		// TheSuperHackers @fix Very fast approximation. Works well for all camera pitches, but is less accurate
		// than the original implementation. Using this method for higher camera pitch would require to increase
		// the normal draw width by at least one tile length.
		const Real visibleTerrainEdgeLen = (m_x+m_y)/2 * MAP_XY_FACTOR;
		const Real magicEdgeLenScale = 0.25f * visibleTerrainEdgeLen;
		Vector3 viewDir = camera->Get_Forward_Dir();
		Vector2 shiftPivot;
		shiftPivot.X = viewDir.X * magicEdgeLenScale;
		shiftPivot.Y = viewDir.Y * magicEdgeLenScale;

		newOrgX = WWMath::Round((cameraPivot->X + shiftPivot.X)/MAP_XY_FACTOR) - m_x/2 + m_map->getBorderSizeInline();
		newOrgY = WWMath::Round((cameraPivot->Y + shiftPivot.Y)/MAP_XY_FACTOR) - m_y/2 + m_map->getBorderSizeInline();
	}

	WorldHeightMap::DrawArea newDrawArea = m_map->createDrawArea(newOrgX, newOrgY);

	if (m_needFullUpdate)
	{
		rts::render_asset_timing::Scope rebuildTiming("terrain-center-dirty-block", "visible-window");
		m_needFullUpdate = false;
		m_map->setDrawArea(newDrawArea);
		updateBlock(0, 0, m_x-1, m_y-1, m_map, pLightsIterator);
		m_updating = false;
		return;
	}
	else
	{
		constexpr const Int cellOffset = 1;
		const Int deltaX = newDrawArea.originX - m_map->getDrawOrgX();
		const Int deltaY = newDrawArea.originY - m_map->getDrawOrgY();

		if (IABS(deltaX) > m_x/2 || IABS(deltaY)>m_x/2) {
			if (m_map->setDrawArea(newDrawArea)) {
				m_originY = 0;
				m_originX = 0;
				updateBlock(0, 0, m_x-1, m_y-1, m_map, pLightsIterator);
			}
			m_updating = false;
			return;
		}

		if (abs(deltaY) > CENTER_LIMIT) {
			if (m_map->setDrawOrg(m_map->getDrawOrgX(), newOrgY)) {
				Int minY = 0;
				Int maxY = 0;
				m_originY += deltaY;
				if (m_originY >= m_y-1) m_originY -= m_y-1;
				if (deltaY<0) {
					minY = m_originY;
					maxY = m_originY-deltaY;
				} else {
					minY = m_originY - deltaY;
					maxY = m_originY;
				}
				minY-=cellOffset;
				if (m_originY < 0) m_originY += m_y-1;
				if (minY<0) {
					minY += m_y-1;
					if (minY<0) minY = 0;
					updateBlock(0, minY, m_x-1, m_y-1, m_map, pLightsIterator);
					updateBlock(0, 0, m_x-1, maxY, m_map, pLightsIterator);
				} else {
					updateBlock(0, minY, m_x-1, maxY, m_map, pLightsIterator);
				}
			}
			// It is much more efficient to update a couple of columns one frame, and then
			// a couple of rows.  So if we aren't "jumping" to a new view, and have done X
			// recently, return.
			if (abs(deltaX) < BIG_JUMP && !m_doXNextTime) {
				m_updating = false;
				m_doXNextTime = true;
				return;	// Only do the y this frame.  Do x next frame.  jba.
			}
		}
		if (abs(deltaX) > CENTER_LIMIT) {
			m_doXNextTime = false;
			newOrgX = m_map->getDrawOrgX() + deltaX;
			if (m_map->setDrawOrg(newOrgX, m_map->getDrawOrgY())) {
				Int minX = 0;
				Int maxX = 0;
				m_originX += deltaX;
				if (m_originX >= m_x-1) m_originX -= m_x-1;
				if (deltaX<0) {
					minX = m_originX;
					maxX = m_originX-deltaX;
				} else {
					minX = m_originX - deltaX;
					maxX = m_originX;
				}
				minX-=cellOffset;
				maxX+=cellOffset;
				if (m_originX < 0) m_originX += m_x-1;
				if (minX<0) {
					minX += m_x-1;
					if (minX<0) minX = 0;
					updateBlock(minX,0,m_x-1, m_y-1, m_map, pLightsIterator);
					updateBlock(0,0,maxX, m_y-1, m_map, pLightsIterator);
				} else {
					updateBlock(minX,0,maxX, m_y-1, m_map, pLightsIterator);
				}
			}
		}
	}
	m_updating = false;
}

//=============================================================================
// HeightMapRenderObjClass::Render
//=============================================================================
/** Renders (draws) the terrain. */
//=============================================================================
//DECLARE_PERF_TIMER(Terrain_Render)

void HeightMapRenderObjClass::Render(RenderInfoClass & rinfo)
{

	//USE_PERF_TIMER(Terrain_Render)

	Int i,j,devicePasses;
	W3DShaderManager::ShaderTypes st;
	const Bool doCloud = useCloud();

	if (doCloud)
	{
		// TheSuperHackers @tweak Updates the cloud movement before applying it to the world.
		// Is now decoupled from logic step.
		W3DShaderManager::updateCloud();
	}

	Matrix3D tm(Transform);
#if 0 // There is some weirdness sometimes with the dx8 static buffers.
			// This usually fixes terrain flashing.  jba.
	static Int delay = 1;
	delay --;
	if (delay<1) {
		delay = 1;
		static Int ndx = -1;
		ndx++;
		if (ndx>=m_numVertexBufferTiles) {
			ndx = 0;
		}
		DX8VertexBufferClass::WriteLockClass lockVtxBuffer(m_vertexBufferTiles + ndx);
		VERTEX_FORMAT *vb = (VERTEX_FORMAT*)lockVtxBuffer.Get_Vertex_Array();
		vb = 0;
	}
#endif
	// If there are trees, tell them to draw at the transparent time to draw.
	if (m_treeBuffer) {
		m_treeBuffer->setIsTerrain();
	}


#ifdef DO_UNIT_TIMINGS
#pragma MESSAGE("*** WARNING *** DOING DO_UNIT_TIMINGS!!!!")
	return;
#endif

#ifdef EXTENDED_STATS
	if (rts::render::IsGameTerrainRenderingDisabled()) {
		return;
	}
#endif

	rts::render::SetGameLightEnvironment(rinfo.light_environment);

	// Force shaders to update.
	m_stageTwoTexture->restore();
	rts::render::SetGameTexture(0,nullptr);
	rts::render::SetGameTexture(1,nullptr);
	ShaderClass::Invalidate();

	//	tm.Scale(ObjSpaceExtent);
	rts::render::SetGameTransform(GAME_TRANSFORM_WORLD,tm);

	//Apply the shader and material

	rts::render::SetGameIndexBuffer(m_indexBuffer,0);

	Bool doMultiPassWireFrame=FALSE;

	if (((RTS3DScene *)rinfo.Camera.Get_User_Data())->getCustomPassMode() == SCENE_PASS_ALPHA_MASK ||
		((SceneClass *)rinfo.Camera.Get_User_Data())->Get_Extra_Pass_Polygon_Mode() == SceneClass::EXTRA_PASS_CLEAR_LINE)
	{
			if (WW3D::Is_Texturing_Enabled())
			{	//first pass where we just fill the z-buffer

				devicePasses=1;	//one pass solid, next in wireframe.
				doMultiPassWireFrame=TRUE;

				if (rinfo.Additional_Pass_Count())
				{
					rinfo.Peek_Additional_Pass(0)->Install_Materials();
					renderTerrainPass(&rinfo.Camera);
					rinfo.Peek_Additional_Pass(0)->UnInstall_Materials();
					return;
				}
			}
			else
			{	//wireframe pass
				//Set to vertex diffuse lighting
				rts::render::SetGameMaterial(m_vertexMaterialClass);
				//Set shader to non-textured solid color from vertex
				rts::render::SetGameShader(ShaderClass::_PresetOpaqueSolidShader);
				devicePasses=1;	//one pass solid, next in wireframe.
				rts::render::ApplyGameRenderStateChanges();
				rts::render::SetGameTextureStageState( 0, GAME_TEXTURE_STAGE_COLOR_ARGUMENT2, GAME_TEXTURE_ARGUMENT_FACTOR );
				rts::render::SetGameRenderState(GAME_RENDER_STATE_TEXTURE_FACTOR,0xff808080);
				doMultiPassWireFrame=TRUE;
				renderTerrainPass(&rinfo.Camera);
				rts::render::SetGameRenderState(GAME_RENDER_STATE_TEXTURE_FACTOR,0xff008000);
				return;
			}
	}
	else
	{
		rts::render::SetGameMaterial(m_vertexMaterialClass);
		rts::render::SetGameShader(m_shaderClass);

 		st=W3DShaderManager::ST_TERRAIN_BASE; //set default shader

 		//set correct shader based on current settings
 		if (!ShaderClass::Is_Backface_Culling_Inverted())
 		{	//not reflection pass
 			if (TheGlobalData->m_useLightMap && doCloud)
 			{	st=W3DShaderManager::ST_TERRAIN_BASE_NOISE12;
 			}
 			else
 			if (TheGlobalData->m_useLightMap)
 			{	//lightmap only
 				st=W3DShaderManager::ST_TERRAIN_BASE_NOISE2;
 			}
 			else
 			if (doCloud)
 			{	//cloudmap only
 				st=W3DShaderManager::ST_TERRAIN_BASE_NOISE1;
 			}
 		}
 		else
 		{	//reflection pass, just do base texture
 			st=W3DShaderManager::ST_TERRAIN_BASE;
 		}

 		//Find number of passes required to render current shader
 		devicePasses=W3DShaderManager::getShaderPasses(st);

 		if (m_disableTextures)
 			devicePasses=1;	//force to 1 lighting-only pass

 		//Specify all textures that this shader may need.
 		W3DShaderManager::setTexture(0,m_stageZeroTexture);
 		W3DShaderManager::setTexture(1,m_stageZeroTexture);
 		W3DShaderManager::setTexture(2,m_stageTwoTexture);	//cloud
 		W3DShaderManager::setTexture(3,m_stageThreeTexture);//noise
		//Disable writes to destination alpha channel (if there is one)
		if (rts::render::GetGameBackBufferFormat() == WW3D_FORMAT_A8R8G8B8)
			rts::render::SetGameRenderState(GAME_RENDER_STATE_COLOR_WRITE_MASK,GAME_COLOR_WRITE_BLUE|GAME_COLOR_WRITE_GREEN|GAME_COLOR_WRITE_RED);
	}

	Int pass;
 	for (pass=0; pass<devicePasses; pass++) {
#ifdef TIMING_TESTS
#endif
		if (!doMultiPassWireFrame)	//multi-pass wireframe doesn't use regular shaders.
		{
			if (m_disableTextures ) {
				rts::render::SetGameShader(ShaderClass::_PresetOpaque2DShader);
				rts::render::SetGameTexture(0,nullptr);
   			} else {
 				W3DShaderManager::setShader(st, pass);
			}
		}

		for (j=0; j<m_numVBTilesY; j++)
			for (i=0; i<m_numVBTilesX; i++)
			{
				rts::render::SetGameVertexBuffer(getVertexBufferTile(i, j));
#ifdef PRE_TRANSFORM_VERTEX
				// Pre-transformed vertex buffers are not part of the native render
				// contract. The native path consumes the tile buffer bound above.
#endif
				if (Is_Hidden() == 0) {
					rts::render::DrawGameTriangles(0, HEIGHTMAP_POLYGON_NUM, 0, HEIGHTMAP_VERTEX_NUM);
				}

			}
	}

	if (!doMultiPassWireFrame)
	{
		if (pass)	//shader was applied at least once?
 			W3DShaderManager::resetShader(st);

		//Draw feathered shorelines
		renderShoreLines(&rinfo.Camera);

		//Do additional pass over any tiles that have 3 textures blended together.
		if (TheGlobalData->m_use3WayTerrainBlends)
			renderExtraBlendTiles();

		Int yCoordMin = m_map->getDrawOrgY();
		Int yCoordMax = m_y+m_map->getDrawOrgY()-1;
		Int xCoordMin = m_map->getDrawOrgX();
		Int xCoordMax = m_x+m_map->getDrawOrgX()-1;
#ifdef DO_ROADS
		rts::render::SetGameTexture(0,nullptr);
		rts::render::SetGameTexture(1,nullptr);
		m_stageTwoTexture->restore();

		ShaderClass::Invalidate();
		if (!ShaderClass::Is_Backface_Culling_Inverted()) {
			rts::render::SetGameMaterial(m_vertexMaterialClass);
			if (Scene) {
				RTS3DScene *pMyScene = (RTS3DScene *)Scene;
				RefRenderObjListIterator pDynamicLightsIterator(pMyScene->getDynamicLights());
				m_roadBuffer->drawRoads(&rinfo.Camera, doCloud?m_stageTwoTexture:nullptr, TheGlobalData->m_useLightMap?m_stageThreeTexture:nullptr,
					m_disableTextures,xCoordMin-m_map->getBorderSizeInline(), xCoordMax-m_map->getBorderSizeInline(), yCoordMin-m_map->getBorderSizeInline(), yCoordMax-m_map->getBorderSizeInline(), &pDynamicLightsIterator);
			}
		}
	#endif
	if (m_propBuffer) {
		m_propBuffer->drawProps(rinfo);
	}
		rts::render::SetGameTexture(0,nullptr);
		rts::render::SetGameTexture(1,nullptr);
		m_stageTwoTexture->restore();

		drawScorches();

		rts::render::SetGameTexture(0,nullptr);
		rts::render::SetGameTexture(1,nullptr);
		m_stageTwoTexture->restore();
		ShaderClass::Invalidate();
		rts::render::ApplyGameRenderStateChanges();

		m_bridgeBuffer->drawBridges(&rinfo.Camera, m_disableTextures, doCloud?m_stageTwoTexture:nullptr);

		if (TheTerrainTracksRenderObjClassSystem)
			TheTerrainTracksRenderObjClassSystem->flush();

		if (m_shroud && rinfo.Additional_Pass_Count())
		{
			rinfo.Peek_Additional_Pass(0)->Install_Materials();
			renderTerrainPass(&rinfo.Camera);
			rinfo.Peek_Additional_Pass(0)->UnInstall_Materials();
		}

		ShaderClass::Invalidate();
		rts::render::ApplyGameRenderStateChanges();
	}
	else
			m_bridgeBuffer->drawBridges(&rinfo.Camera, m_disableTextures, m_stageTwoTexture);

  if ( m_waypointBuffer )
	  m_waypointBuffer->drawWaypoints(rinfo);

	m_bibBuffer->renderBibs();

	// We do some custom blending, so tell the shader class to reset everything.
	rts::render::SetGameTexture(0,nullptr);
	rts::render::SetGameTexture(1,nullptr);
	m_stageTwoTexture->restore();
	ShaderClass::Invalidate();
	rts::render::SetGameMaterial(nullptr);

}



///Performs additional terrain rendering pass, blending in the black shroud texture.
void HeightMapRenderObjClass::renderTerrainPass(CameraClass *pCamera)
{
	rts::render::SetGameTransform(GAME_TRANSFORM_WORLD,Matrix3D(true));

	//Apply the shader and material

	rts::render::SetGameIndexBuffer(m_indexBuffer,0);

	for (Int j=0; j<m_numVBTilesY; j++)
		for (Int i=0; i<m_numVBTilesX; i++)
		{
			rts::render::SetGameVertexBuffer(getVertexBufferTile(i, j));
#ifdef PRE_TRANSFORM_VERTEX
			// Pre-transformed vertex buffers are not part of the native render
			// contract. The native path consumes the tile buffer bound above.
#endif
			if (Is_Hidden() == 0) {
				rts::render::DrawGameTriangles(0, HEIGHTMAP_POLYGON_NUM, 0, HEIGHTMAP_VERTEX_NUM);
			}
		}
}

//=============================================================================
// HeightMapRenderObjClass::renderExtraBlendTiles
//=============================================================================
/** Renders an additional terrain pass including only those tiles which have more than 2 textures
blended together.  Used primarily for corner cases where 3 different textures meet.*/
void HeightMapRenderObjClass::renderExtraBlendTiles()
{
	Int vertexCount = 0;
	Int indexCount = 0;
	Int xExtent = m_map->getXExtent();
	Int border = m_map->getBorderSizeInline();
	static Int maxBlendTiles = DEFAULT_MAX_FRAME_EXTRABLEND_TILES;

	m_numVisibleExtraBlendTiles = 0;

	if (!m_numExtraBlendTiles)
		return;	//nothing to draw

	if (maxBlendTiles > 10000)	//we can only fit about 10000 tiles into a single VB.
		maxBlendTiles = 10000;

	DynamicVBAccessClass vb_access(GAME_BUFFER_TYPE_DYNAMIC_IMMEDIATE,GAME_VERTEX_XYZNDUV2,maxBlendTiles*4);
	DynamicIBAccessClass ib_access(GAME_BUFFER_TYPE_DYNAMIC_IMMEDIATE,maxBlendTiles*6);
	{

		DynamicVBAccessClass::WriteLockClass lock(&vb_access);
		VertexFormatXYZNDUV2* vb= lock.Get_Formatted_Vertex_Array();
		DynamicIBAccessClass::WriteLockClass lockib(&ib_access);
		UnsignedShort *ib=lockib.Get_Index_Array();

		if (!vb || !ib) return;

		const UnsignedByte* data = m_map->getDataPtr();

		//Loop over visible terrain and extract all the tiles that need extra blend
		Int drawEdgeY=m_map->getDrawOrgY()+m_map->getDrawHeight()-1;
		Int drawEdgeX=m_map->getDrawOrgX()+m_map->getDrawWidth()-1;
		if (drawEdgeX > (m_map->getXExtent()-1))
			drawEdgeX = m_map->getXExtent()-1;
		if (drawEdgeY > (m_map->getYExtent()-1))
			drawEdgeY = m_map->getYExtent()-1;
		Int drawStartX=m_map->getDrawOrgX();
		Int drawStartY=m_map->getDrawOrgY();

		for (Int j=0; j<m_numExtraBlendTiles; j++)
		{
			if (vertexCount >= (maxBlendTiles*4))
				break;	//no room in vertex buffer

			Real U[4],V[4];
			UnsignedByte alpha[4];
			Bool flipState,cliffState;
			Int x = m_extraBlendTilePositions[j] & 0xffff;
			Int y = m_extraBlendTilePositions[j] >> 16;

			if (x >= drawStartX && x < drawEdgeX &&
				y >= drawStartY && y < drawEdgeY &&
				m_map->getExtraAlphaUVData(x,y,U,V,alpha,&flipState, &cliffState))
			{	//this tile is inside visible region and has 3rd blend layer.

				Int idx = x+y*xExtent;

				Real p0=data[idx]*MAP_HEIGHT_SCALE;
				Real p1=data[idx+1]*MAP_HEIGHT_SCALE;
				Real p2=data[idx + 1 + xExtent]*MAP_HEIGHT_SCALE;
				Real p3=data[idx + xExtent]*MAP_HEIGHT_SCALE;
				if (cliffState && abs(p0-p2) > abs(p1-p3))	//cliffs sometimes force a flip
					flipState = TRUE;

				vb->x=(x-border)*MAP_XY_FACTOR;
				vb->y=(y-border)*MAP_XY_FACTOR;
				vb->z=p0;
				vb->nx=0;
				vb->ny=0;
				vb->nz=0;
				vb->diffuse=(alpha[0]<<24)|(getStaticDiffuse(x,y) & 0x00ffffff);
				vb->u1=U[0];
				vb->v1=V[0];
				vb->u2=0;
				vb->v2=0;
				vb++;

				vb->x=(x+1-border)*MAP_XY_FACTOR;
				vb->y=(y-border)*MAP_XY_FACTOR;
				vb->z=p1;
				vb->nx=0;
				vb->ny=0;
				vb->nz=0;
				vb->diffuse=(alpha[1]<<24)|(getStaticDiffuse(x+1,y) & 0x00ffffff);
				vb->u1=U[1];
				vb->v1=V[1];
				vb->u2=0;
				vb->v2=0;
				vb++;

				vb->x=(x+1-border)*MAP_XY_FACTOR;
				vb->y=(y+1-border)*MAP_XY_FACTOR;
				vb->z=p2;
				vb->nx=0;
				vb->ny=0;
				vb->nz=0;
				vb->diffuse=(alpha[2]<<24)|(getStaticDiffuse(x+1,y+1) & 0x00ffffff);
				vb->u1=U[2];
				vb->v1=V[2];
				vb->u2=0;
				vb->v2=0;
				vb++;

				vb->x=(x-border)*MAP_XY_FACTOR;
				vb->y=(y+1-border)*MAP_XY_FACTOR;
				vb->z=p3;
				vb->nx=0;
				vb->ny=0;
				vb->nz=0;
				vb->diffuse=(alpha[3]<<24)|(getStaticDiffuse(x,y+1) & 0x00ffffff);
				vb->u1=U[3];
				vb->v1=V[3];
				vb->u2=0;
				vb->v2=0;
				vb++;

				if (flipState)
				{
					ib[0]=1+vertexCount;
					ib[1]=3+vertexCount;
					ib[2]=0+vertexCount;
					ib[3]=1+vertexCount;
					ib[4]=2+vertexCount;
					ib[5]=3+vertexCount;
				}
				else
				{
					ib[0]=0+vertexCount;
					ib[1]=2+vertexCount;
					ib[2]=3+vertexCount;
					ib[3]=0+vertexCount;
					ib[4]=1+vertexCount;
					ib[5]=2+vertexCount;
				}
				ib += 6;
				vertexCount +=4;
				indexCount +=6;
			}
		}
	}

	if (vertexCount)
	{
		//Check if we couldn't fit all blend tiles into vertex buffer so we can enlarge it for next frame.
		if (vertexCount == (maxBlendTiles*4))
			maxBlendTiles += 16;	//enlarge by 16 to reduce trashing.

		ShaderClass::Invalidate();	//invalidate to force shader to reset since we directly changed states
		rts::render::SetGameIndexBuffer(ib_access,0);
		rts::render::SetGameVertexBuffer(vb_access);
		VertexMaterialClass *vmat=VertexMaterialClass::Get_Preset(VertexMaterialClass::PRELIT_DIFFUSE);
		rts::render::SetGameMaterial(vmat);
		REF_PTR_RELEASE(vmat);
		ShaderClass shader=ShaderClass::_PresetOpaqueShader;
		shader.Set_Depth_Mask(ShaderClass::DEPTH_WRITE_DISABLE);	//disable writes to z
		rts::render::SetGameShader(shader);

		if (TheGlobalData->m_use3WayTerrainBlends == 2)
		{
			shader.Set_Primary_Gradient(ShaderClass::GRADIENT_DISABLE);	//disable lighting.
			shader.Set_Texturing(ShaderClass::TEXTURING_DISABLE);		//disable texturing.
			rts::render::SetGameShader(shader);
			rts::render::SetGameTexture(0,nullptr);	//debug mode which draws terrain tiles in white.
			if (Is_Hidden() == 0) {
				rts::render::DrawGameTriangles(	0,indexCount/3, 0,	vertexCount);	//draw a quad, 2 triangles, 4 verts
				m_numVisibleExtraBlendTiles += indexCount/6;
			}
		}
		else
		{
			W3DShaderManager::setTexture(0,m_stageOneTexture);
			W3DShaderManager::setTexture(1,m_stageTwoTexture);	//cloud
			W3DShaderManager::setTexture(2,m_stageThreeTexture);	//noise/lightmap

			W3DShaderManager::ShaderTypes st = W3DShaderManager::ST_ROAD_BASE;

			const Bool doCloud = useCloud();

			if (TheGlobalData->m_useLightMap && doCloud)
 			{
				st = W3DShaderManager::ST_ROAD_BASE_NOISE12;
 			}
 			else if (TheGlobalData->m_useLightMap)
 			{	//lightmap only
 				st = W3DShaderManager::ST_ROAD_BASE_NOISE2;
 			}
 			else if (doCloud)
 			{	//cloudmap only
 				st = W3DShaderManager::ST_ROAD_BASE_NOISE1;
 			}

			Int devicePasses=W3DShaderManager::getShaderPasses(st);

			for (Int pass=0; pass < devicePasses; pass++)
			{
				W3DShaderManager::setShader(st, pass);
				if (Is_Hidden() == 0) {
					rts::render::DrawGameTriangles(	0,indexCount/3, 0,	vertexCount);	//draw a quad, 2 triangles, 4 verts
					m_numVisibleExtraBlendTiles += indexCount/6;
				}
			}
			W3DShaderManager::resetShader(st);
		}
  }
}
#endif
