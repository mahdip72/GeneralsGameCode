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

// FILE: W3DGameClient.cpp /////////////////////////////////////////////////
//
// W3DImplementaion of the GameClient.  If there were a client/server
// architecture, this game interface could be thought of as the "client"
// that the user uses to interact with the logic of the game world which
// would be known as the "server"
//
// Author: Colin Day, April 2001
//
///////////////////////////////////////////////////////////////////////////////

// SYSTEM INCLUDES ////////////////////////////////////////////////////////////
#include <stdlib.h>

// USER INCLUDES //////////////////////////////////////////////////////////////

#include "Common/ThingTemplate.h"
#include "Common/ThingFactory.h"
#include "Common/ModuleFactory.h"
#include "Common/RandomValue.h"
#include "Common/GlobalData.h"
#include "Common/GameLOD.h"
#if defined(_WIN64)
#include "Common/GameThreadOwnership.h"
#include "Common/Player.h"
#include "Common/PlayerList.h"
#include "GameClient/ControlBar.h"
#include "GameClient/Display.h"
#include "GameLogic/GameLogic.h"
#include "GameLogic/Object.h"
#include "GameLogic/ObjectCreationList.h"
#include "GameLogic/Module/SlowDeathBehavior.h"
#include "GameLogic/Module/SupplyCenterDockUpdate.h"
#include "GameLogic/SidesList.h"
#include "Lib/ProducerCpuPhaseDiagnostics.h"
#include "Lib/SkirmishStructureModels.h"
#include "W3DDevice/GameClient/Module/W3DModelDraw.h"
#endif
#include "GameClient/Drawable.h"
#include "GameClient/GameClient.h"
#include "GameClient/ParticleSys.h"
#include "GameClient/RayEffect.h"
#include "W3DDevice/GameClient/W3DAssetManager.h"
#include "W3DDevice/GameClient/W3DGameClient.h"
#include "W3DDevice/GameClient/W3DStatusCircle.h"
#include "W3DDevice/GameClient/W3DScene.h"
#include "W3DDevice/GameClient/W3DShadow.h"
#include "W3DDevice/GameClient/HeightMap.h"
#include "WW3D2/part_emt.h"
#include "WW3D2/hanim.h"
#include "WW3D2/htree.h"
#include "WW3D2/animobj.h"  ///< @todo superhack for demo, remove!

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
W3DGameClient::W3DGameClient()
{

}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
W3DGameClient::~W3DGameClient()
{

}

//-------------------------------------------------------------------------------------------------
/** Initialize resources for the w3d game client */
//-------------------------------------------------------------------------------------------------
void W3DGameClient::init()
{

	// extending initialization routine
	GameClient::init();

}

#if defined(_WIN64)
// Map-load hints only. Leave object selection, random rolls, and creation
// to the original death path, including fallback for uncached prototypes.
static void collectSkirmishDebris(rts::SkirmishStructureModels &models)
{
	char enabled[2] = {};
	if (GetEnvironmentVariableA("RTS_DEBRIS_WARM", enabled, sizeof(enabled)) != 1 ||
		enabled[0] != '1' || TheGlobalData->m_preloadAssets) return;

	constexpr unsigned budget = 32;
	const std::size_t start = models.size();
	for (const ThingTemplate *unit = TheThingFactory->firstTemplate(); unit; unit = unit->friend_getNextTemplate())
	{
		if (!unit->isKindOf(KINDOF_VEHICLE) || !unit->isKindOf(KINDOF_CAN_ATTACK) ||
			unit->isKindOf(KINDOF_AIRCRAFT) || unit->getBuildable() == BSTATUS_NO ||
			unit->getDefaultOwningSide().isEmpty()) continue;
		bool activeSide = false;
		for (Int i = 0; i < ThePlayerList->getPlayerCount(); ++i)
		{
			const Player *player = ThePlayerList->getNthPlayer(i);
			if (player && player->isPlayerActive() && player->getSide() == unit->getDefaultOwningSide())
			{
				activeSide = true;
				break;
			}
		}
		if (!activeSide) continue;
		const ModuleInfo &behavior = unit->getBehaviorModuleInfo();
		for (Int j = 0; j < behavior.getCount(); ++j)
		{
			const auto *death = dynamic_cast<const SlowDeathBehaviorModuleData *>(behavior.getNthData(j));
			if (!death) continue;
			for (const ObjectCreationList *list : death->m_ocls[SDPHASE_FINAL])
			{
				if (!list) continue;
				const char *names[budget];
				const unsigned count = list->getDebrisModelNames(names, budget);
				for (unsigned k = 0; k < count; ++k)
				{
					models.add(names[k], true, true);
					if (models.size() - start == budget || models.size() == models.Capacity) return;
				}
			}
		}
	}
}

void W3DGameClient::preloadSkirmishStructures()
{
	ASSERT_GAME_THREAD("W3DGameClient::preloadSkirmishStructures");
	if (!TheDisplay || !TheThingFactory || !TheGameLODManager || !ThePlayerList) return;
	char disabled[2] = {};
	if (GetEnvironmentVariableA("RTS_DISABLE_AI_STRUCTURE_PRELOAD", disabled, sizeof(disabled)) == 1 &&
		disabled[0] == '1') return;

	rts::producer_cpu::Scope timing(rts::producer_cpu::SkirmishStructurePreload);
	const Bool night = TheGlobalData->m_timeOfDay == TIME_OF_DAY_NIGHT;
	const Bool snowy = TheGlobalData->m_weather == WEATHER_SNOWY;
	rts::SkirmishStructureModels models;
	using Candidate = rts::SkirmishStructureCandidate;
	const auto collect = [&](const ThingTemplate *plan, Candidate::Source source)
	{
		if (!plan) return;
		Candidate candidate;
		candidate.structure = plan->isKindOf(KINDOF_STRUCTURE);
		candidate.buildable = plan->getBuildable() != BSTATUS_NO;
		candidate.hasVariations = !plan->getBuildVariations().empty();
		candidate.supplyCenter = plan->isKindOf(KINDOF_FS_SUPPLY_CENTER);
		candidate.power = plan->isKindOf(KINDOF_FS_POWER);
		candidate.cashGenerator = plan->isKindOf(KINDOF_CASH_GENERATOR);
		if (source == Candidate::Source::BuilderCommand && !candidate.supplyCenter)
		{
			// Some variants are cash generators without the supply-center flag.
			// Inspect parsed data only. Do not instantiate a logic module.
			const ModuleInfo &behavior = plan->getBehaviorModuleInfo();
			for (Int j = 0; j < behavior.getCount(); ++j)
				if (dynamic_cast<const SupplyCenterDockUpdateModuleData *>(behavior.getNthData(j)))
				{
					candidate.supplyDock = true;
					break;
				}
		}
		if (!candidate.eligible(source)) return;

		const ModuleInfo &draw = plan->getDrawModuleInfo();
		for (Int j = 0; j < draw.getCount(); ++j)
		{
			const ModuleData *module = draw.getNthData(j);
			if (!module || (TheGlobalData->m_useDrawModuleLOD &&
				module->getMinimumRequiredGameLOD() > TheGameLODManager->getStaticLODLevel())) continue;
			const W3DModelDrawModuleData *data = module->getAsW3DModelDrawModuleData();
			if (!data) continue;

			// Match the normal and current states visited by the draw module.
			// Leave logical bones, transitions and animations to construction.
			for (const ModelConditionInfo &state : data->m_conditionStates)
				models.add(state.m_modelName.str(), state.matchesMode(false, false), state.matchesMode(night, snowy));
		}
	};

	const auto eligiblePlayer = [](Player *player)
	{
		return player && player->isPlayerActive() && player->isSkirmishAIPlayer() &&
			player->getCanBuildBase();
	};
	for (Int i = 0; i < ThePlayerList->getPlayerCount(); ++i)
	{
		Player *player = ThePlayerList->getNthPlayer(i);
		if (!eligiblePlayer(player)) continue;
		for (BuildListInfo *item = player->getBuildList(); item; item = item->getNext())
		{
			if (item->isInitiallyBuilt() || !item->isBuildable()) continue;
			collect(TheThingFactory->findTemplate(item->getTemplateName(), FALSE), Candidate::Source::BuildList);
		}
	}

	// Supply placement can be requested after newMap, without a build-list
	// entry. Use only the construction commands of this match's live builders.
	if (TheGameLogic && TheControlBar)
	{
		for (const Object *builder = TheGameLogic->getFirstObject(); builder; builder = builder->getNextObject())
		{
			if (!builder->isKindOf(KINDOF_DOZER) || builder->isEffectivelyDead() || builder->isDestroyed() ||
				builder->testStatus(OBJECT_STATUS_SOLD) || builder->testStatus(OBJECT_STATUS_UNDER_CONSTRUCTION) ||
				!eligiblePlayer(builder->getControllingPlayer())) continue;
			const AsciiString &name = builder->getCommandSetString();
			// findControlBarOverride uses a 256-byte key with a one-byte slot prefix.
			if (name.isEmpty() || name.getLength() > 254) continue;
			const CommandSet *commands = TheControlBar->findCommandSet(name);
			if (!commands) continue;
			for (Int slot = 0; slot < MAX_COMMANDS_PER_SET; ++slot)
			{
				const CommandButton *button = commands->getCommandButton(slot);
				if (button && button->getCommandType() == GUI_COMMAND_DOZER_CONSTRUCT)
					collect(button->getThingTemplate(), Candidate::Source::BuilderCommand);
			}
		}
	}

	collectSkirmishDebris(models);
	if (!models.size()) return;
	TheDisplay->beginModelPreload();
	for (std::size_t i = 0; i < models.size(); ++i)
		TheDisplay->preloadModelAssets(AsciiString(models[i]));
	TheDisplay->endModelPreload();
}
#endif

//-------------------------------------------------------------------------------------------------
/** Per frame update, note we are extending functionality */
//-------------------------------------------------------------------------------------------------
void W3DGameClient::update()
{

	// call base
	GameClient::update();

}

//-------------------------------------------------------------------------------------------------
/** Reset this device client system.  Note we are extending reset functionality from
	* the device independent client */
//-------------------------------------------------------------------------------------------------
void W3DGameClient::reset()
{

	// call base class
	GameClient::reset();

}

//-------------------------------------------------------------------------------------------------
/** allocate a new drawable using the thing template for initialization.
	* if we want to have the thing manager actually contain the pools of
	* object and drawable storage it seems OK to have it be friends with the
	* GameLogic/Client for those purposes, or we could put the allocation pools
	* in the GameLogic and GameClient themselves */
//-------------------------------------------------------------------------------------------------
Drawable *W3DGameClient::friend_createDrawable( const ThingTemplate *tmplate,
																								DrawableStatusBits statusBits )
{
	Drawable *draw = nullptr;

	// sanity
	if( tmplate == nullptr )
		return nullptr;

	draw = newInstance(Drawable)( tmplate, statusBits );

	return draw;

}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
void W3DGameClient::addScorch(const Coord3D *pos, Real radius, Scorches type)
{
	if (TheTerrainRenderObject)
	{
		Vector3 loc(pos->x, pos->y, pos->z);
		TheTerrainRenderObject->addScorch(loc, radius, type);
	}
}

//-------------------------------------------------------------------------------------------------
/** create an effect that requires a start and end location */
//-------------------------------------------------------------------------------------------------
void W3DGameClient::createRayEffectByTemplate( const Coord3D *start,
																		 const Coord3D *end,
																		 const ThingTemplate* tmpl )
{
	Drawable *draw = TheThingFactory->newDrawable(tmpl);

	if( draw )
	{
		Coord3D pos;

		// add to world, the location of the drawable is at the midpoint of laser
		pos.x = (end->x - start->x) * 0.5f + start->x;
		pos.y = (end->y - start->y) * 0.5f + start->y;
		pos.z = (end->z - start->z) * 0.5f + start->z;
		draw->setPosition( &pos );

		// add this ray effect to the list of ray effects
		TheRayEffects->addRayEffect( draw, start, end );

	}

}

//-------------------------------------------------------------------------------------------------
/**  Tell all the drawables what time of day it is now */
//-------------------------------------------------------------------------------------------------
void W3DGameClient::setTimeOfDay( TimeOfDay tod )
{

	GameClient::setTimeOfDay(tod);

	//tell cloud/water plane to update its lighting/texture
	if (TheWaterRenderObj)
		TheWaterRenderObj->setTimeOfDay(tod);
	if (TheW3DShadowManager)
		TheW3DShadowManager->setTimeOfDay(tod);

	//tell the display to update its lighting
	TheDisplay->setTimeOfDay( tod );

}


//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
void W3DGameClient::setTeamColor(Int red, Int green, Int blue)
{

	W3DStatusCircle::setColor(red, green, blue);

}

//-------------------------------------------------------------------------------------------------
//-------------------------------------------------------------------------------------------------
void W3DGameClient::setTextureLOD( Int level )
{
	if (WW3D::Get_Texture_Reduction() != level)
	{
		WW3D::Set_Texture_Reduction(level, 32);

		if( TheTerrainRenderObject )
			TheTerrainRenderObject->setTextureLOD(level);
	}
}

//-------------------------------------------------------------------------------------------------
/**  Tell the terrain that an object moved, so it can knock down trees or crush grass
		or whatever is appropriate. jba. */
//-------------------------------------------------------------------------------------------------
void W3DGameClient::notifyTerrainObjectMoved(Object *obj)
{
	if (TheTerrainRenderObject) {
		TheTerrainRenderObject->unitMoved(obj);
	}

}


