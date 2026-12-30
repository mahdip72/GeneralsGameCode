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

// AI.cpp
// The Artificial Intelligence system
// Author: Michael S. Booth, November 2000
#include "PreRTS.h"	// This must go first in EVERY cpp file in the GameEngine

#include "Common/CRCDebug.h"
#include "Common/GameState.h"
#include "Common/PerfTimer.h"
#include "Common/Player.h"
#include "Common/PlayerList.h"
#include "Common/Recorder.h"
#include "Common/RandomValue.h"
#include "Common/SkirmishAIReplayEpoch.h"
#include "Common/ThingTemplate.h"
#include "Common/Xfer.h"
#include "Common/XferCRC.h"

#include "GameLogic/AI.h"
#include "GameLogic/AIPlayer.h"
#include "GameLogic/AISkirmishPlayer.h"
#include "GameLogic/GameLogic.h"
#include "GameLogic/PartitionManager.h"
#include "GameLogic/Module/AIUpdate.h"
#include "GameLogic/Module/ContainModule.h"
#include "GameLogic/ScriptEngine.h"
#include "GameLogic/SidesList.h"
#include "GameLogic/AIPathfind.h"
#include "GameLogic/Weapon.h"
#include "Lib/ProducerCpuPhaseDiagnostics.h"

#if defined(_WIN64)
#include "GameNetwork/MultiplayerSimulationRuntimePolicy.h"
#include "Lib/DeterministicAIPlanning.h"
#include "Lib/SimulationExecutionPolicy.h"
#include <new>
#include <vector>
#endif

extern void addIcon(const Coord3D *pos, Real width, Int numFramesDuration, RGBColor color);


///////////////////////////////////////////////////////////////////////////////////////////////////
// PRIVATE CLASS ///////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////
void TAiData::addSideInfo(AISideInfo *infoToAdd)
{
	infoToAdd->m_next = m_sideInfo;
	m_sideInfo = infoToAdd;
}

void TAiData::addFactionBuildList(AISideBuildList *buildList)
{

	AISideBuildList *info = m_sideBuildLists;
	while (info) {
		if (buildList->m_side == info->m_side) {
			deleteInstance(info->m_buildList);
			info->m_buildList = buildList->m_buildList;
			buildList->m_buildList = nullptr;
			buildList->m_next = nullptr;
			deleteInstance(buildList);
			return;
		}
		info = info->m_next;
	}
	buildList->m_next = m_sideBuildLists;
	m_sideBuildLists = buildList;
}

TAiData::~TAiData()
{
	AISideInfo *info = m_sideInfo;
	m_sideInfo = nullptr;
	while (info) {
		AISideInfo *cur = info;
		info = info->m_next;
		deleteInstance(cur);
	}

	AISideBuildList *build = m_sideBuildLists;
	m_sideBuildLists = nullptr;
	while (build) {
		AISideBuildList *cur = build;
		build = build->m_next;
		deleteInstance(cur);
	}

}

///////////////////////////////////////////////////////////////////////////////////////////////////
// PRIVATE CLASS ///////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////
AISideBuildList::AISideBuildList( AsciiString side ) :
	m_side(side),
	m_buildList(nullptr),
	m_next(nullptr)
{
}

AISideBuildList::~AISideBuildList()
{
	deleteInstance(m_buildList); // note - deletes all in the list.
	m_buildList = nullptr;
}

void AISideBuildList::addInfo(BuildListInfo *info)
{
	// Add to the end of the list.
	if (m_buildList == nullptr) {
		m_buildList = info;
	} else {
		BuildListInfo *cur = m_buildList;
		while (cur && cur->getNext()) {
			cur = cur->getNext();
		}
		DEBUG_ASSERTCRASH(cur && cur->getNext()==nullptr, ("Logic error."));
		cur->setNextBuildList(info);
	}
	info->setNextBuildList(nullptr); // should be at the end of the list.
}

///////////////////////////////////////////////////////////////////////////////////////////////////
// PRIVATE DATA ///////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////
static const FieldParse TheAIFieldParseTable[] =
{

	{ "StructureSeconds",				INI::parseReal,nullptr,		offsetof( TAiData, m_structureSeconds ) },
	{ "TeamSeconds",						INI::parseReal,nullptr,		offsetof( TAiData, m_teamSeconds ) },
	{ "Wealthy",								INI::parseInt,nullptr,			offsetof( TAiData, m_resourcesWealthy ) },
	{ "Poor",										INI::parseInt,nullptr,		  offsetof( TAiData, m_resourcesPoor ) },
	{ "ForceIdleMSEC",					INI::parseDurationUnsignedInt,nullptr,offsetof( TAiData, m_forceIdleFramesCount )	},
	{ "StructuresWealthyRate",	INI::parseReal,nullptr,		offsetof( TAiData, m_structuresWealthyMod ) },
	{ "TeamsWealthyRate",				INI::parseReal,nullptr,		offsetof( TAiData, m_teamWealthyMod ) },
	{ "StructuresPoorRate",			INI::parseReal,nullptr,		offsetof( TAiData, m_structuresPoorMod ) },
	{ "TeamsPoorRate",					INI::parseReal,nullptr,		offsetof( TAiData, m_teamPoorMod ) },
	{ "TeamResourcesToStart",		INI::parseReal,nullptr,		offsetof( TAiData, m_teamResourcesToBuild ) },
	{ "GuardInnerModifierAI",		INI::parseReal,nullptr,		offsetof( TAiData, m_guardInnerModifierAI ) },
	{ "GuardOuterModifierAI",		INI::parseReal,nullptr,		offsetof( TAiData, m_guardOuterModifierAI ) },
	{ "GuardInnerModifierHuman",INI::parseReal,nullptr,		offsetof( TAiData, m_guardInnerModifierHuman ) },
	{ "GuardOuterModifierHuman",INI::parseReal,nullptr,		offsetof( TAiData, m_guardOuterModifierHuman ) },
	{ "GuardChaseUnitsDuration",				INI::parseDurationUnsignedInt,nullptr,		offsetof( TAiData, m_guardChaseUnitFrames ) },
	{ "GuardEnemyScanRate",				INI::parseDurationUnsignedInt,nullptr,		offsetof( TAiData, m_guardEnemyScanRate ) },
	{ "GuardEnemyReturnScanRate",				INI::parseDurationUnsignedInt,nullptr,		offsetof( TAiData, m_guardEnemyReturnScanRate ) },
	{ "SkirmishGroupFudgeDistance",	INI::parseReal,nullptr,		offsetof( TAiData, m_skirmishGroupFudgeValue ) },

	{ "RepulsedDistance",				INI::parseReal,nullptr,		offsetof( TAiData, m_repulsedDistance ) },
	{ "EnableRepulsors",				INI::parseBool,nullptr,		offsetof( TAiData, m_enableRepulsors ) },

	{	"AlertRangeModifier",			INI::parseReal,nullptr,		offsetof( TAiData, m_alertRangeModifier)	},
	{	"AggressiveRangeModifier",INI::parseReal,nullptr,		offsetof( TAiData, m_aggressiveRangeModifier)	},

	{ "ForceSkirmishAI",				INI::parseBool,nullptr,		offsetof( TAiData, m_forceSkirmishAI ) },
	{ "RotateSkirmishBases",		INI::parseBool,nullptr,		offsetof( TAiData, m_rotateSkirmishBases ) },

	{ "AttackUsesLineOfSight",	INI::parseBool,nullptr,		offsetof( TAiData, m_attackUsesLineOfSight ) },
	{ "AttackIgnoreInsignificantBuildings",	INI::parseBool,nullptr,		offsetof( TAiData, m_attackIgnoreInsignificantBuildings ) },


	{ "AttackPriorityDistanceModifier", INI::parseReal,nullptr, offsetof( TAiData, m_attackPriorityDistanceModifier) },
 	{ "MaxRecruitRadius",				INI::parseReal,nullptr,		offsetof( TAiData, m_maxRecruitDistance ) },
	{ "SkirmishBaseDefenseExtraDistance",	INI::parseReal,nullptr,	offsetof( TAiData, m_skirmishBaseDefenseExtraDistance ) },

 	{ "WallHeight",							INI::parseReal,nullptr,		offsetof( TAiData, m_wallHeight ) },

	{ "SideInfo",			AI::parseSideInfo,			nullptr, 0 },


	{ "SkirmishBuildList",			AI::parseSkirmishBuildList,			nullptr, 0 },


 	{ "MinInfantryForGroup",		INI::parseInt,nullptr,			offsetof( TAiData, m_minInfantryForGroup ) },
 	{ "MinVehiclesForGroup",		INI::parseInt,nullptr,			offsetof( TAiData, m_minVehiclesForGroup ) },

 	{ "MinDistanceForGroup",		INI::parseReal,nullptr,			offsetof( TAiData, m_minDistanceForGroup ) },
 	{ "DistanceRequiresGroup",	INI::parseReal,nullptr,			offsetof( TAiData, m_distanceRequiresGroup ) },
 	{ "MinClumpDensity",				INI::parseReal,nullptr,			offsetof( TAiData, m_minClumpDensity ) },

 	{ "InfantryPathfindDiameter",		INI::parseInt,nullptr,			offsetof( TAiData, m_infantryPathfindDiameter ) },
 	{ "VehiclePathfindDiameter",		INI::parseInt,nullptr,			offsetof( TAiData, m_vehiclePathfindDiameter ) },
 	{ "RebuildDelayTimeSeconds",		INI::parseInt,nullptr,			offsetof( TAiData, m_rebuildDelaySeconds ) },
 	{ "SupplyCenterSafeRadius",			INI::parseReal,nullptr,			offsetof( TAiData, m_supplyCenterSafeRadius ) },

 	{ "AIDozerBoredRadiusModifier",	INI::parseReal,nullptr,			offsetof( TAiData, m_aiDozerBoredRadiusModifier ) },
 	{ "AICrushesInfantry",	INI::parseBool,nullptr,			offsetof( TAiData, m_aiCrushesInfantry ) },

 	{ "MaxRetaliationDistance",	INI::parseReal,nullptr,			offsetof( TAiData, m_maxRetaliateDistance ) },
 	{ "RetaliationFriendsRadius",	INI::parseReal,nullptr,			offsetof( TAiData, m_retaliateFriendsRadius ) },


	{ nullptr,					nullptr,						nullptr,						0 }

};

void AI::parseSideInfo(INI *ini, void *instance, void* /*store*/, const void* /*userData*/)
{
	const char* c = ini->getNextToken();
	AsciiString side(c);

	static const FieldParse myFieldParse[] =
		{
			{ "ResourceGatherersEasy",				INI::parseInt,						nullptr, offsetof( AISideInfo, m_easy ) },
			{ "ResourceGatherersNormal",			INI::parseInt,						nullptr, offsetof( AISideInfo, m_normal ) },
      { "ResourceGatherersHard",				INI::parseInt,						nullptr, offsetof( AISideInfo, m_hard ) },
      { "BaseDefenseStructure1",				INI::parseAsciiString,		nullptr, offsetof( AISideInfo, m_baseDefenseStructure1 ) },
			{ "SkillSet1",										AI::parseSkillSet,				nullptr, offsetof( AISideInfo, m_skillSet1 ) },
			{ "SkillSet2",										AI::parseSkillSet,				nullptr, offsetof( AISideInfo, m_skillSet2 ) },
			{ "SkillSet3",										AI::parseSkillSet,				nullptr, offsetof( AISideInfo, m_skillSet3 ) },
			{ "SkillSet4",										AI::parseSkillSet,				nullptr, offsetof( AISideInfo, m_skillSet4 ) },
			{ "SkillSet5",										AI::parseSkillSet,				nullptr, offsetof( AISideInfo, m_skillSet5 ) },
			{ nullptr,							nullptr,											nullptr, 0 }
		};

	AISideInfo *resourceInfo = ((TAiData*)instance)->m_sideInfo;
	while (resourceInfo) {
		if (side == resourceInfo->m_side) {
			break;
		}
		resourceInfo = resourceInfo->m_next;
	}
	if (resourceInfo==nullptr)
	{
		resourceInfo = newInstance(AISideInfo);
		((TAiData*)instance)->addSideInfo(resourceInfo);
	}
	resourceInfo->m_side = side;
	ini->initFromINI(resourceInfo, myFieldParse);

}

void AI::parseSkillSet(INI *ini, void *instance, void* store, const void* /*userData*/)
{
	static const FieldParse myFieldParse[] =
		{
			{ "Science",											AI::parseScience,					nullptr, 0 },
			{ nullptr,							nullptr,											nullptr, 0 }
		};

	TSkillSet *skillset = ((TSkillSet*)store);
	skillset->m_numSkills = 0;
	ini->initFromINI(store, myFieldParse);
}

void AI::parseScience(INI *ini, void *instance, void* /*store*/, const void* /*userData*/)
{
	TSkillSet *skillset = ((TSkillSet*)instance);
	if (skillset->m_numSkills>=MAX_AI_UPGRADES) {
#ifdef DEBUG_CRASHING
		const char* c = ini->getNextToken();
		DEBUG_CRASH(("Too many SCIENCE skills in skillset. Skill = %s, max is %d", c, MAX_AI_UPGRADES));
#endif
		return;
	}
	skillset->m_skills[skillset->m_numSkills] = SCIENCE_INVALID;
	INI::parseScience(ini, instance, skillset->m_skills+skillset->m_numSkills, nullptr);
	ScienceType science = skillset->m_skills[skillset->m_numSkills];
	if (science != SCIENCE_INVALID) {
		if (TheScienceStore->getSciencePurchaseCost(science)==0) {
			DEBUG_CRASH(("Science %s is not purchaseable, can't be bought.",
				TheScienceStore->getInternalNameForScience(science).str()));
			return;
		}
		skillset->m_numSkills++;
	}
}

void AI::parseSkirmishBuildList(INI *ini, void *instance, void* /*store*/, const void* /*userData*/)
{
	const char* c = ini->getNextToken();
	AsciiString faction(c);

	static const FieldParse myFieldParse[] =
		{
			{ "Structure",			BuildListInfo::parseStructure,			nullptr, 0 },
			{ nullptr,							nullptr,											nullptr, 0 }
		};

	AISideBuildList *build = newInstance(AISideBuildList)(faction);
	ini->initFromINI(build, myFieldParse);
	((TAiData*)instance)->addFactionBuildList(build);

}

//--------------------------------------------------------------------------------------------------------

/// The AI system singleton
AI *TheAI = nullptr;


/**
 * Constructor for the AI system
 */
AI::AI()
{
	m_aiData = NEW TAiData;
	m_pathfinder = NEW Pathfinder;
	m_nextFormationID = NO_FORMATION_ID;
	resetAlliedCoordination();
}

/**
 * Initialize the AI system
 */
void AI::init()
{
	m_nextGroupID = 0;
}

/**
 * Reset the AI system in preparation for a new map
 */
void AI::reset()
{
	resetAlliedCoordination();
	m_pathfinder->reset();
	while (m_aiData && m_aiData->m_next) {
		TAiData *cur = m_aiData;
		m_aiData = m_aiData->m_next;
		delete cur;
	}

#if RETAIL_COMPATIBLE_AIGROUP
	while (!m_groupList.empty())
	{
		AIGroup *groupToRemove = m_groupList.front();
		if (groupToRemove)
		{
			destroyGroup(groupToRemove);
		}
		else
		{
			m_groupList.pop_front(); // nullptr group, just kill from list.  Shouldn't really happen, but just in case.
		}
	}
#else
	DEBUG_ASSERTCRASH(m_groupList.empty(), ("AI::m_groupList is expected empty already"));

	m_groupList.clear(); // Clear just in case...
#endif

	m_nextGroupID = 0;
	m_nextFormationID = NO_FORMATION_ID;
	getNextFormationID(); // increment once past NO_FORMATION_ID.  jba.
}

/**
 * Update the AI system
 */
#if defined(_WIN64)
namespace
{
rts::JobMetricCounter s_aiPlanningPerformanceOrdinal = 0;

rts::JobMetricCounter NextAIPlanningPerformanceOrdinal()
{
	if (s_aiPlanningPerformanceOrdinal !=
		~static_cast<rts::JobMetricCounter>(0))
		++s_aiPlanningPerformanceOrdinal;
	return s_aiPlanningPerformanceOrdinal;
}

Bool ShouldRunCounterBasedEnemyPlanning()
{
	return ShouldUseSkirmishAICounterRng(
		TheGameLogic->isInReplayGame(),
		TheRecorder ? TheRecorder->getSkirmishAIReplayEpoch() :
			SKIRMISH_AI_REPLAY_EPOCH_LEGACY);
}

rts::AIPlanningExecutionMode GetEnemyPlanningExecutionMode()
{
	if (TheGameLogic->isInMultiplayerGame() &&
		(TheNetwork == nullptr ||
		 !rts::ShouldPrepareLiveSimulationKernelOffThread(
			rts::MULTIPLAYER_SIMULATION_KERNEL_AI_PLANNING)))
		return rts::AI_PLANNING_EXECUTION_SERIAL;
	switch (rts::GetSimulationExecutionMode())
	{
		case rts::SIMULATION_EXECUTION_PARALLEL:
			return rts::AI_PLANNING_EXECUTION_PARALLEL;
		case rts::SIMULATION_EXECUTION_SHADOW:
			return rts::AI_PLANNING_EXECUTION_SHADOW;
		default:
			return rts::AI_PLANNING_EXECUTION_SERIAL;
	}
}

rts::AICounterRngKey MakeProductionPlanningRandomKey(UnsignedInt playerIndex)
{
	rts::AICounterRngKey key;
	rts::ClearAICounterRngKey(&key);
	key.simulationEpoch = SKIRMISH_AI_REPLAY_EPOCH_COUNTER_RNG;
	key.matchSeed = GetGameLogicRandomSeed();
	key.frame = TheGameLogic->getFrame();
	key.domain = rts::AI_COUNTER_RNG_DOMAIN_PLAYER_PLANNING;
	key.playerIndex = playerIndex;
	key.ownerStableId = playerIndex;
	key.sourceStableId = 0U;
	key.eventKind = rts::AI_COUNTER_RNG_EVENT_PRODUCTION_TIE;
	key.eventOrdinal = 0U;
	key.drawOrdinal = 0U;
	return key;
}

void ConfigureSharedAIPlanningReferenceTransport(
	const std::vector<rts::AIPlayerPlanningSnapshot> &snapshots,
	std::vector<rts::AIPlayerPlanningResult> &parallelResults,
	rts::AIPlayerPlanningResult *serialScratch, UnsignedInt subtype,
	rts::AIPlanningReferenceBatchTransport *transport,
	rts::performance::KernelPerformanceReferenceBatch *referenceBatch,
	rts::AIPlanningReferencePlayerInputView *inputView,
	rts::AIPlanningReferencePlayerOutputView *outputView,
	rts::AIPlanningReferencePlayerOutputView *detachedOutputView)
{
	if (!transport || !referenceBatch || !inputView || !outputView ||
		!detachedOutputView ||
		snapshots.empty() || parallelResults.size() != snapshots.size())
		return;
	rts::performance::KernelPerformanceReferenceLedger &referenceLedger =
		rts::performance::KernelPerformanceReferenceLedger::instance();
	transport->referenceLedger = &referenceLedger;
	transport->referenceBatch = referenceBatch;
	transport->writeInput = rts::WriteAIPlanningReferenceInput;
	transport->immutableInput = inputView;
	transport->writeOutput = rts::WriteAIPlanningReferenceOutput;
	transport->productionOutput = outputView;
	transport->operationCount =
		static_cast<rts::JobMetricCounter>(snapshots.size());
	transport->fieldSchema = 1U;
	inputView->snapshots = &snapshots[0];
	inputView->count = static_cast<uint32_t>(snapshots.size());
	inputView->subtype = subtype;
	outputView->results = &parallelResults[0];
	outputView->count = static_cast<uint32_t>(parallelResults.size());
	outputView->subtype = subtype;
	detachedOutputView->results = serialScratch;
	detachedOutputView->count = static_cast<uint32_t>(snapshots.size());
	detachedOutputView->subtype = subtype;
	if (referenceLedger.mode() ==
		rts::performance::KERNEL_REFERENCE_SERIAL_ORACLE)
	{
		transport->serialCompute = rts::ComputeAIPlanningReferenceSerial;
		transport->detachedSerialOutput = detachedOutputView;
	}
}

void BeginLiveAIPlanningReferenceAttempt(
	rts::AIPlanningReferenceBatchTransport *transport,
	rts::AIPlanningExecutionMode executionMode, UnsignedInt subtype,
	UnsignedInt nativeJobCount)
{
	if (!transport || !transport->referenceLedger || !TheGameLogic ||
		executionMode != rts::AI_PLANNING_EXECUTION_PARALLEL ||
		nativeJobCount < 2U || !transport->referenceLedger->traceRequested())
		return;
	transport->referenceAttempt = TheGameLogic->beginPerformanceReceiptAttempt(
		rts::performance::KERNEL_PERFORMANCE_AI, subtype);
}

struct DeferredAIPlanningReferenceFinish
{
	DeferredAIPlanningReferenceFinish() : disposition(
		rts::performance::KERNEL_PERFORMANCE_NOT_ADMITTED), active(FALSE) {}
	rts::performance::KernelPerformanceAttempt attempt;
	rts::performance::KernelPerformanceReferenceBatch batch;
	rts::performance::KernelPerformanceDisposition disposition;
	Bool active;
};

DeferredAIPlanningReferenceFinish s_deferredAIPlanningReferenceFinish;

Bool CompleteDeferredAIPlanningReferenceFinish()
{
	if (!s_deferredAIPlanningReferenceFinish.active)
		return true;
	const Bool closed = TheGameLogic != 0 &&
		TheGameLogic->finishPerformanceReceiptAttempt(
			s_deferredAIPlanningReferenceFinish.attempt,
			s_deferredAIPlanningReferenceFinish.batch,
			s_deferredAIPlanningReferenceFinish.disposition, true, true);
	s_deferredAIPlanningReferenceFinish = DeferredAIPlanningReferenceFinish();
	return closed;
}

Bool FinishLiveAIPlanningReferenceAttempt(
	rts::AIPlanningReferenceBatchTransport *transport,
	const rts::AIPlanningBatchStatus *status, Bool ownerCommitted)
{
	if (!transport || !transport->referenceLedger ||
		!transport->referenceBatch)
		return false;
	const rts::performance::KernelPerformanceReferenceBatch linked =
		*transport->referenceBatch;
	const Bool fallbackCompleted = ownerCommitted && status &&
		status->usedSerialFallback != 0U;
	const Bool attemptCommitted = ownerCommitted && linked.valid() &&
		!fallbackCompleted;
	const rts::performance::KernelPerformanceDisposition disposition =
		attemptCommitted ? rts::performance::KERNEL_PERFORMANCE_COMMITTED :
		(status && status->nativeAdmissionAccepted != 0U ?
			rts::performance::KERNEL_PERFORMANCE_ABORTED_AFTER_ADMISSION :
			rts::performance::KERNEL_PERFORMANCE_NOT_ADMITTED);
	if (transport->referenceAttempt.valid())
	{
		if (!TheGameLogic)
			return false;
		if (!ownerCommitted)
		{
			s_deferredAIPlanningReferenceFinish.attempt =
				transport->referenceAttempt;
			s_deferredAIPlanningReferenceFinish.batch = linked;
			s_deferredAIPlanningReferenceFinish.disposition = disposition;
			s_deferredAIPlanningReferenceFinish.active = TRUE;
			*transport->referenceBatch =
				rts::performance::KernelPerformanceReferenceBatch();
			transport->referenceAttempt =
				rts::performance::KernelPerformanceAttempt();
			return true;
		}
		const Bool closed = TheGameLogic->finishPerformanceReceiptAttempt(
			transport->referenceAttempt, linked, disposition,
			fallbackCompleted != FALSE, fallbackCompleted != FALSE);
		*transport->referenceBatch =
			rts::performance::KernelPerformanceReferenceBatch();
		transport->referenceAttempt =
			rts::performance::KernelPerformanceAttempt();
		return closed;
	}
	if (linked.valid())
		return rts::FinishAIPlanningReferenceBatch(transport,
			attemptCommitted != FALSE);
	return true;
}

Bool RunSkirmishEnemyPlanningBatch()
{
	if (!ShouldRunCounterBasedEnemyPlanning())
		return true;
	const rts::AIPlanningExecutionMode executionMode =
		GetEnemyPlanningExecutionMode();
	const UnsignedInt planningFrame = TheGameLogic->getFrame();
	rts::AIPlanningPerformanceBatchScope performanceBatch(
		executionMode == rts::AI_PLANNING_EXECUTION_PARALLEL,
		rts::performance::KERNEL_PERFORMANCE_AI, 0U, planningFrame,
		NextAIPlanningPerformanceOrdinal());
	performanceBatch.begin(rts::performance::KERNEL_PERFORMANCE_CAPTURE);
	rts::AIPlanningReferenceBatchTransport referenceTransport;
	rts::performance::KernelPerformanceReferenceBatch referenceBatch;
	rts::AIPlanningReferencePlayerInputView referenceInput;
	rts::AIPlanningReferencePlayerOutputView referenceOutput;
	rts::AIPlanningReferencePlayerOutputView referenceDetachedOutput;
	rts::AIPlanningBatchStatus status = {};

	try
	{
	std::vector<AISkirmishPlayer *> owners;
	std::vector<rts::AIPlayerPlanningSnapshot> snapshots;
	std::vector<uint32_t> ownerSourceOrdinals;
	rts::AIEnemyPlanningOrderState orderState = {};
	if (ThePlayerList->getPlayerCount() > rts::AI_PLANNING_MAX_PLAYERS)
		return false;
	orderState.playerCount = (uint32_t)ThePlayerList->getPlayerCount();
	for (uint32_t source = 0U; source < orderState.playerCount; ++source)
	{
		Player *player = ThePlayerList->getNthPlayer((Int)source);
		orderState.playerIndices[source] = player ? player->getPlayerIndex() : -1;
		Player *enemy = player ? player->getCachedCurrentEnemy() : nullptr;
		orderState.cachedEnemyIndices[source] = enemy ? enemy->getPlayerIndex() : -1;
		for (uint32_t ally = 0U; player && ally < orderState.playerCount; ++ally)
		{
			Player *other = ThePlayerList->getNthPlayer((Int)ally);
			if (other && other != player && other->isSkirmishAIPlayer() &&
				player->getRelationship(other->getDefaultTeam()) == ALLIES)
				orderState.alliedSkirmishMasks[source] |= 1U << ally;
		}
	}
	for (Int sourceOrdinal = 0; sourceOrdinal < ThePlayerList->getPlayerCount(); ++sourceOrdinal)
	{
		Player *player = ThePlayerList->getNthPlayer(sourceOrdinal);
		if (!player || !player->isSkirmishAIPlayer())
			continue;
		AIPlayer *aiPlayer = player->getAIPlayerForPlanning();
		AISkirmishPlayer *owner = static_cast<AISkirmishPlayer *>(aiPlayer);
		if (!owner || !owner->isEnemyPlanningDue())
			continue;
		if (snapshots.size() >= rts::AI_PLANNING_MAX_PLAYERS)
		{
			performanceBatch.abort();
			rts::RecordAIPlanningOwnerCommit(false);
			return false;
		}

		rts::AIPlayerPlanningSnapshot snapshot;
		rts::ClearAIPlayerPlanningSnapshot(&snapshot);
		snapshot.frame = TheGameLogic->getFrame();
		snapshot.playerIndex = (UnsignedInt)player->getPlayerIndex();
		snapshot.planEnemyTarget = 1U;
		if (!owner->captureEnemyPlanningSnapshot(&snapshot.enemyTarget))
		{
			performanceBatch.abort();
			rts::RecordAIPlanningOwnerCommit(false);
			return false;
		}
		rts::RecordAIPlanningOwnerCapture(snapshot.enemyTarget.candidateCount);
		owners.push_back(owner);
		snapshots.push_back(snapshot);
		ownerSourceOrdinals.push_back((uint32_t)sourceOrdinal);
	}
	performanceBatch.end();
	if (snapshots.empty())
	{
		performanceBatch.notAdmitted();
		return true;
	}
	// Preserve main's cached-target reads in PlayerList order before independent
	// workers validate these immutable projected snapshots. Nothing live changes.
	if (!rts::ProjectAIEnemyPlanningOrder(orderState,
		&ownerSourceOrdinals[0], &snapshots[0], (uint32_t)snapshots.size()))
	{
		performanceBatch.abort();
		rts::RecordAIPlanningOwnerCommit(false);
		return false;
	}

	std::vector<rts::AIPlayerPlanningResult> committed(snapshots.size());
	std::vector<rts::AIPlayerPlanningResult> serialScratch(snapshots.size());
	std::vector<rts::AIPlayerPlanningResult> parallelScratch(snapshots.size());
	ConfigureSharedAIPlanningReferenceTransport(snapshots, parallelScratch,
		&serialScratch[0], 0U, &referenceTransport, &referenceBatch,
		&referenceInput, &referenceOutput, &referenceDetachedOutput);
	BeginLiveAIPlanningReferenceAttempt(&referenceTransport, executionMode, 0U,
		rts::CountAIPlanningBatchJobs(&snapshots[0],
			static_cast<uint32_t>(snapshots.size())));
	if (!rts::ExecuteAIPlanningBatchOnJobSystem(executionMode,
		&snapshots[0], (UnsignedInt)snapshots.size(), &committed[0],
		&serialScratch[0], &parallelScratch[0], &status,
		performanceBatch.token(), &referenceTransport))
	{
		performanceBatch.abort();
		FinishLiveAIPlanningReferenceAttempt(&referenceTransport, &status, false);
		rts::RecordAIPlanningOwnerCommit(false);
		return false;
	}

	Player *resolved[rts::AI_PLANNING_MAX_PLAYERS] = { nullptr };
	// Resolve the complete live membership set before closing the receipt. No
	// target becomes visible unless both validation and checked closure succeed.
	performanceBatch.begin(rts::performance::KERNEL_PERFORMANCE_COMMIT);
	for (UnsignedInt i = 0; i < snapshots.size(); ++i)
	{
		if (!owners[i]->resolveEnemyPlanningCommit(
			snapshots[i].enemyTarget, committed[i].enemyTarget, &resolved[i]))
		{
			performanceBatch.abort();
			FinishLiveAIPlanningReferenceAttempt(&referenceTransport, &status, false);
			rts::RecordAIPlanningOwnerCommit(false);
			return false;
		}
	}
	const Bool referenceCommitted =
		executionMode == rts::AI_PLANNING_EXECUTION_PARALLEL &&
		status.parallelSucceeded != 0U &&
		status.committedMode == rts::AI_PLANNING_EXECUTION_PARALLEL &&
		status.usedSerialFallback == 0U;
	const Bool referenceClosed = FinishLiveAIPlanningReferenceAttempt(
		&referenceTransport, &status, true);
	if (!referenceClosed)
	{
		performanceBatch.abort();
		rts::RecordAIPlanningOwnerCommit(false);
		return false;
	}
	for (UnsignedInt i = 0; i < snapshots.size(); ++i)
		owners[i]->applyEnemyPlanningCommit(resolved[i]);
	performanceBatch.end();
	rts::RecordAIPlanningOwnerCommit(true, &status);
	if (referenceCommitted)
		performanceBatch.commit();
	else
		performanceBatch.abort();
	return true;
	}
	catch (const std::bad_alloc &)
	{
		// The capture is owner-only and queue markers are consumed by the normal
		// owner update. A failed batch therefore returns control to that
		// deterministic serial boundary without publishing a partial result.
		performanceBatch.abort();
		FinishLiveAIPlanningReferenceAttempt(&referenceTransport, &status, false);
		rts::RecordAIPlanningOwnerCommit(false);
		return false;
	}
}

Bool RunSkirmishProductionPlanningBatch()
{
	if (!ShouldRunCounterBasedEnemyPlanning())
		return true;
	const rts::AIPlanningExecutionMode executionMode =
		GetEnemyPlanningExecutionMode();
	const UnsignedInt planningFrame = TheGameLogic->getFrame();
	rts::AIPlanningPerformanceBatchScope performanceBatch(
		executionMode == rts::AI_PLANNING_EXECUTION_PARALLEL,
		rts::performance::KERNEL_PERFORMANCE_AI, 1U, planningFrame,
		NextAIPlanningPerformanceOrdinal());
	performanceBatch.begin(rts::performance::KERNEL_PERFORMANCE_CAPTURE);
	rts::AIPlanningReferenceBatchTransport referenceTransport;
	rts::performance::KernelPerformanceReferenceBatch referenceBatch;
	rts::AIPlanningReferencePlayerInputView referenceInput;
	rts::AIPlanningReferencePlayerOutputView referenceOutput;
	rts::AIPlanningReferencePlayerOutputView referenceDetachedOutput;
	rts::AIPlanningBatchStatus status = {};

	try
	{
	std::vector<AISkirmishPlayer *> owners;
	std::vector<rts::AIPlayerPlanningSnapshot> snapshots;
	for (Int sourceOrdinal = 0; sourceOrdinal < ThePlayerList->getPlayerCount(); ++sourceOrdinal)
	{
		Player *player = ThePlayerList->getNthPlayer(sourceOrdinal);
		if (!player || !player->isSkirmishAIPlayer())
			continue;
		AIPlayer *aiPlayer = player->getAIPlayerForPlanning();
		AISkirmishPlayer *owner = static_cast<AISkirmishPlayer *>(aiPlayer);
		if (!owner || !owner->isProductionPlanningDue())
			continue;
		if (snapshots.size() >= rts::AI_PLANNING_MAX_PLAYERS)
		{
			performanceBatch.abort();
			rts::RecordAIPlanningOwnerCommit(false);
			return false;
		}

		rts::AIPlayerPlanningSnapshot snapshot;
		rts::ClearAIPlayerPlanningSnapshot(&snapshot);
		snapshot.frame = TheGameLogic->getFrame();
		snapshot.playerIndex = (UnsignedInt)player->getPlayerIndex();
		owner->prepareProductionPlanningQueue();
		Bool handled = false;
		Bool overflowed = false;
		if (!owner->prepareAdaptiveProductionPlanningSnapshot(
			&snapshot.production,
			MakeProductionPlanningRandomKey(snapshot.playerIndex),
			&handled, &overflowed))
		{
			// The per-player overflow/failure lane remains the owner-side serial
			// implementation and will run at the normal process boundary.
			if (overflowed)
				continue;
			performanceBatch.abort();
			rts::RecordAIPlanningOwnerCommit(false);
			return false;
		}
		if (handled)
			continue;
		if (snapshot.production.candidateCount == 0U)
		{
			owner->markProductionPlanningHandled();
			continue;
		}
		snapshot.planProduction = 1U;
		rts::RecordAIPlanningOwnerCapture(snapshot.production.candidateCount);
		owners.push_back(owner);
		snapshots.push_back(snapshot);
	}
	performanceBatch.end();
	if (snapshots.empty())
	{
		performanceBatch.notAdmitted();
		return true;
	}

	std::vector<rts::AIPlayerPlanningResult> committed(snapshots.size());
	std::vector<rts::AIPlayerPlanningResult> serialScratch(snapshots.size());
	std::vector<rts::AIPlayerPlanningResult> parallelScratch(snapshots.size());
	ConfigureSharedAIPlanningReferenceTransport(snapshots, parallelScratch,
		&serialScratch[0], 1U, &referenceTransport, &referenceBatch,
		&referenceInput, &referenceOutput, &referenceDetachedOutput);
	BeginLiveAIPlanningReferenceAttempt(&referenceTransport, executionMode, 1U,
		rts::CountAIPlanningBatchJobs(&snapshots[0],
			static_cast<uint32_t>(snapshots.size())));
	if (!rts::ExecuteAIPlanningBatchOnJobSystem(executionMode,
		&snapshots[0], (UnsignedInt)snapshots.size(), &committed[0],
		&serialScratch[0], &parallelScratch[0], &status,
		performanceBatch.token(), &referenceTransport))
	{
		performanceBatch.abort();
		FinishLiveAIPlanningReferenceAttempt(&referenceTransport, &status, false);
		rts::RecordAIPlanningOwnerCommit(false);
		return false;
	}

	// Validate all owner memberships before staging any result. The actual queue
	// mutation remains in PlayerList order at the normal team subphase.
	performanceBatch.begin(rts::performance::KERNEL_PERFORMANCE_COMMIT);
	for (UnsignedInt i = 0; i < snapshots.size(); ++i)
	{
		if (!owners[i]->validateProductionPlanningBatchCommit(
			snapshots[i].production, committed[i].production))
		{
			performanceBatch.abort();
			FinishLiveAIPlanningReferenceAttempt(&referenceTransport, &status, false);
			rts::RecordAIPlanningOwnerCommit(false);
			return false;
		}
	}
	for (UnsignedInt i = 0; i < snapshots.size(); ++i)
	{
		if (!owners[i]->stageProductionPlanningResult(
			snapshots[i].production, committed[i].production))
		{
			for (UnsignedInt prior = 0; prior < i; ++prior)
				owners[prior]->discardStagedProductionPlanningResult();
			performanceBatch.abort();
			FinishLiveAIPlanningReferenceAttempt(&referenceTransport, &status, false);
			rts::RecordAIPlanningOwnerCommit(false);
			return false;
		}
	}
	performanceBatch.end();
	const Bool referenceCommitted =
		executionMode == rts::AI_PLANNING_EXECUTION_PARALLEL &&
		status.parallelSucceeded != 0U &&
		status.committedMode == rts::AI_PLANNING_EXECUTION_PARALLEL &&
		status.usedSerialFallback == 0U;
	const Bool referenceClosed = FinishLiveAIPlanningReferenceAttempt(
		&referenceTransport, &status, true);
	if (!referenceClosed)
	{
		for (UnsignedInt i = 0; i < owners.size(); ++i)
			owners[i]->discardStagedProductionPlanningResult();
		performanceBatch.abort();
		rts::RecordAIPlanningOwnerCommit(false);
		return false;
	}
	rts::RecordAIPlanningOwnerCommit(true, &status);
	if (referenceCommitted)
		performanceBatch.commit();
	else
		performanceBatch.abort();
	return true;
	}
	catch (const std::bad_alloc &)
	{
		// No result has been staged when allocation fails. PlayerList::UPDATE
		// consumes any owner queue marker and runs the legacy serial selector.
		performanceBatch.abort();
		FinishLiveAIPlanningReferenceAttempt(&referenceTransport, &status, false);
		rts::RecordAIPlanningOwnerCommit(false);
		return false;
	}
}
}
#endif

void AI::update()
{
	// Do pathfinding.
	rts::producer_cpu::Scope pathfinding(rts::producer_cpu::AiPathfinding);
	m_pathfinder->processPathfindQueue();
	pathfinding.finish();

	rts::producer_cpu::Scope planning(rts::producer_cpu::AiPlanning);
#if defined(_WIN64)
	// A failed capture/validation simply leaves the existing per-player serial
	// acquisition path in charge during PlayerList::UPDATE.
	const Bool enemyPlanningReady = RunSkirmishEnemyPlanningBatch();
#endif
	// All titles other than Zero Hour compile their own AI.cpp. This boundary
	// is owner-only on both Win32 and native and publishes a complete roster
	// before any Player update or production snapshot can spend donated cash.
	updateAlliedCoordination();
#if defined(_WIN64)
	if (enemyPlanningReady)
		RunSkirmishProductionPlanningBatch();
#endif

	// run player updates
	planning.finish();
	{
		rts::producer_cpu::Scope players(rts::producer_cpu::AiPlayers);
		ThePlayerList->UPDATE();
	}
#if defined(_WIN64)
	if (!CompleteDeferredAIPlanningReferenceFinish())
		rts::RecordAIPlanningOwnerCommit(false);
#endif

}

void AI::resetAlliedCoordination()
{
	m_alliedEvaluationScheduled = false;
	m_nextAlliedEvaluationFrame = 0;
	for (Int i = 0; i < SKIRMISH_AI_ALLIED_MAX_PLAYERS; ++i) {
		m_alliedStarvationStreaks[i] = 0;
		m_alliedRecipientCooldownActive[i] = false;
		m_alliedRecipientReliefUntil[i] = 0;
		memset(&m_alliedPlayerFacts[i], 0, sizeof(m_alliedPlayerFacts[i]));
		m_alliedPlayerFacts[i].playerIndex = i;
		m_alliedPlayerFacts[i].targetEnemyIndex = -1;
		m_alliedPlayerFacts[i].targetObjectID = INVALID_ID;
	}
}

const SkirmishAIAlliedPlayerFacts *AI::getAlliedPlayerFacts(Int playerIndex) const
{
	return playerIndex >= 0 && playerIndex < SKIRMISH_AI_ALLIED_MAX_PLAYERS &&
		m_alliedPlayerFacts[playerIndex].valid
		? &m_alliedPlayerFacts[playerIndex] : 0;
}

void AI::updateAlliedCoordination()
{
	if (!TheGameLogic || !ThePlayerList ||
		!ShouldUseSkirmishAIAlliedCoordinationBehavior(
			TheGameLogic->isInReplayGame(), TheRecorder ?
			TheRecorder->getSkirmishAIReplayEpoch() : SKIRMISH_AI_REPLAY_EPOCH_LEGACY))
		return;
	const Int mode = TheGameLogic->isInReplayGame() && TheRecorder ?
		TheRecorder->getGameMode() : TheGameLogic->getGameMode();
	if (mode != GAME_SKIRMISH && mode != GAME_LAN && mode != GAME_INTERNET)
		return;
	const UnsignedInt now = TheGameLogic->getFrame();
	if (m_alliedEvaluationScheduled &&
		!IsSkirmishStrategyFrameReached(now, m_nextAlliedEvaluationFrame))
		return;
	SkirmishAIAlliedPlayerFacts captured[SKIRMISH_AI_ALLIED_MAX_PLAYERS];
	AISkirmishPlayer *owners[SKIRMISH_AI_ALLIED_MAX_PLAYERS];
	memset(captured, 0, sizeof(captured));
	memset(owners, 0, sizeof(owners));
	// Empty roster slots still need unique identities: the policy rejects
	// duplicate indices before testing validity, including absent players.
	for (Int slot = 0; slot < SKIRMISH_AI_ALLIED_MAX_PLAYERS; ++slot) {
		captured[slot].playerIndex = slot;
		captured[slot].targetEnemyIndex = -1;
		captured[slot].targetObjectID = INVALID_ID;
	}
	// Actual player indices, never pointer order, name, or a local UI player.
	for (Int i = 0; i < ThePlayerList->getPlayerCount(); ++i) {
		Player *player = ThePlayerList->getNthPlayer(i);
		const Int index = player ? player->getPlayerIndex() : -1;
		if (index < 0 || index >= SKIRMISH_AI_ALLIED_MAX_PLAYERS)
			continue;
		if (player->isSkirmishAIPlayer()) {
			owners[index] = static_cast<AISkirmishPlayer *>(player->getAIPlayerForPlanning());
			// Win32's serial enemy path must resolve before the roster is frozen.
			// Native normally already committed the complete enemy batch above.
			if (owners[index] && owners[index]->usesAlliedCoordinationBehavior())
				owners[index]->getAiEnemy();
		}
	}
	for (Int source = 0; source < ThePlayerList->getPlayerCount(); ++source) {
		Player *player = ThePlayerList->getNthPlayer(source);
		const Int index = player ? player->getPlayerIndex() : -1;
		if (index >= 0 && index < SKIRMISH_AI_ALLIED_MAX_PLAYERS) {
			AISkirmishPlayer::captureAlliedPlayerFacts(player, &captured[index]);
			captured[index].aidBlocked = m_alliedRecipientCooldownActive[index] &&
				!IsSkirmishStrategyFrameReached(now, m_alliedRecipientReliefUntil[index]);
		}
	}
	SkirmishAIAlliedDecision decision;
	EvaluateSkirmishAIAlliedCoordination(captured, SKIRMISH_AI_ALLIED_MAX_PLAYERS,
		m_alliedStarvationStreaks, &decision);
	for (Int index = 0; index < SKIRMISH_AI_ALLIED_MAX_PLAYERS; ++index) {
		m_alliedPlayerFacts[index] = captured[index];
		m_alliedStarvationStreaks[index] = decision.starvationStreaks[index];
	}
	m_alliedEvaluationScheduled = true;
	m_nextAlliedEvaluationFrame = now + 5 * LOGICFRAMES_PER_SECOND;
	// The immutable decision is complete before any assignment or cash writes.
	for (Int owner = 0; owner < SKIRMISH_AI_ALLIED_MAX_PLAYERS; ++owner)
		if (owners[owner] && owners[owner]->usesAlliedCoordinationBehavior())
			owners[owner]->commitAlliedCoordination(decision, now);
	if (decision.donorIndex >= 0 &&
		decision.donorIndex < SKIRMISH_AI_ALLIED_MAX_PLAYERS &&
		decision.recipientIndex >= 0 &&
		decision.recipientIndex < SKIRMISH_AI_ALLIED_MAX_PLAYERS &&
		owners[decision.donorIndex] && decision.donationAmount >= 500 &&
		owners[decision.donorIndex]->donateToAlly(
			decision.recipientIndex, decision.donationAmount)) {
		// Recipient protection prevents another donor replacing the same relief
		// on the next evaluation while its cash score catches up.
		m_alliedStarvationStreaks[decision.recipientIndex] = 0;
		m_alliedRecipientCooldownActive[decision.recipientIndex] = true;
		m_alliedRecipientReliefUntil[decision.recipientIndex] =
			now + 120 * LOGICFRAMES_PER_SECOND;
	}
}

void AI::xferAlliedCoordination(Xfer *xfer)
{
	xfer->xferBool(&m_alliedEvaluationScheduled);
	xfer->xferUnsignedInt(&m_nextAlliedEvaluationFrame);
	for (Int i = 0; i < SKIRMISH_AI_ALLIED_MAX_PLAYERS; ++i) {
		xfer->xferInt(&m_alliedStarvationStreaks[i]);
		xfer->xferBool(&m_alliedRecipientCooldownActive[i]);
		xfer->xferUnsignedInt(&m_alliedRecipientReliefUntil[i]);
		SkirmishAIAlliedPlayerFacts &f = m_alliedPlayerFacts[i];
		xfer->xferBool(&f.valid);
		xfer->xferBool(&f.alive);
		xfer->xferBool(&f.isAI);
		xfer->xferBool(&f.missingIncome);
		xfer->xferBool(&f.missingProduction);
		xfer->xferBool(&f.recoverable);
		xfer->xferBool(&f.hasReadyForce);
		xfer->xferBool(&f.donationBlocked);
		xfer->xferBool(&f.aidBlocked);
		xfer->xferInt(&f.playerIndex);
		xfer->xferInt(&f.economyHealth);
		xfer->xferInt(&f.baseIntegrity);
		xfer->xferInt(&f.armyReadiness);
		xfer->xferInt(&f.immediateThreat);
		xfer->xferInt(&f.distress);
		xfer->xferInt(&f.cash);
		xfer->xferInt(&f.protectedReserve);
		xfer->xferInt(&f.combatValue);
		xfer->xferInt(&f.localCombatValue);
		xfer->xferInt(&f.localEnemyValue);
		xfer->xferInt(&f.supportAvailableValue);
		xfer->xferInt(&f.targetEnemyIndex);
		xfer->xferInt(&f.targetScore);
		xfer->xferObjectID(&f.targetObjectID);
		xfer->xferUnsignedInt(&f.alliedMask);
		Int mode = (Int)f.mode;
		xfer->xferInt(&mode);
		if (xfer->getXferMode() == XFER_LOAD) {
			f.mode = (SkirmishStrategyMode)mode;
			if (m_alliedStarvationStreaks[i] < 0 ||
				m_alliedStarvationStreaks[i] > 2)
				m_alliedStarvationStreaks[i] = 0;
			if (f.playerIndex != i)
				f.valid = false;
		}
	}
}

void AI::xferAlliedFactExtensions(Xfer *xfer)
{
	// Keep the complete version-2 block unchanged and append version-3 facts.
	for (Int i = 0; i < SKIRMISH_AI_ALLIED_MAX_PLAYERS; ++i) {
		SkirmishAIAlliedPlayerFacts &facts = m_alliedPlayerFacts[i];
		xfer->xferInt(&facts.starvationCashLimit);
		xfer->xferUnsignedInt(&facts.enemyMask);
		if (xfer->getXferMode() == XFER_LOAD) {
			if (facts.starvationCashLimit < 0) facts.starvationCashLimit = 0;
			facts.enemyMask &= 0x0000ffffU;
		}
	}
}

/**
 * Destroy the AI system
 */
AI::~AI()
{
	delete m_pathfinder;
	m_pathfinder = nullptr;

	while (m_aiData)
	{
		TAiData *cur = m_aiData;
		m_aiData = m_aiData->m_next;
		delete cur;
	}
}


void AI::newOverride()
{
	TAiData *cur = m_aiData;
	m_aiData = NEW TAiData;
	*m_aiData = *cur;
	m_aiData->m_sideInfo = nullptr;
	AISideInfo *info = cur->m_sideInfo;
	while (info) {
		AISideInfo *newInfo = newInstance(AISideInfo);
		*newInfo = *info;
		newInfo->m_next = nullptr;
		addSideInfo(newInfo);
		info = info->m_next;
	}
	m_aiData->m_sideBuildLists = nullptr;
	AISideBuildList *build = cur->m_sideBuildLists;
	while (build) {
		AISideBuildList *newbuild = newInstance(AISideBuildList)(build->m_side);
		newbuild->m_next = nullptr;
		newbuild->m_buildList = build->m_buildList->duplicate();
		m_aiData->addFactionBuildList(newbuild);
		build = build->m_next;
	}
	m_aiData->m_next = cur;
}

void AI::addSideInfo(AISideInfo *infoToAdd)
{
	m_aiData->addSideInfo(infoToAdd);

}

//-------------------------------------------------------------------------------------------------
/** Parse GameData entry */
//-------------------------------------------------------------------------------------------------
void AI::parseAiDataDefinition( INI* ini )
{
	if( TheAI )
	{

		//
		// if the type of loading we're doing creates override data, we need to
		// be loading into a new override item
		//
		if( ini->getLoadType() == INI_LOAD_CREATE_OVERRIDES )
			TheAI->newOverride();

		// parse the ini weapon definition
		ini->initFromINI( TheAI->m_aiData, TheAIFieldParseTable );

	}
}




//--------------------------------------------------------------------------------------------------------
/**
 * Create a new AI Group
 */
AIGroupPtr AI::createGroup()
{
	// create a new instance
#if RETAIL_COMPATIBLE_AIGROUP
	AIGroup *group = newInstance(AIGroup);
#else
	AIGroupPtr group;
	group.Assign_No_Add_Ref(newInstance(AIGroup));
#endif

	// add it to the list
//	DEBUG_LOG(("***AIGROUP %x is being added to m_groupList.", group ));
#if RETAIL_COMPATIBLE_AIGROUP
	m_groupList.push_back( group );
#else
	m_groupList.push_back( group.Peek() );
#endif

	return group;
}

/**
 * Destroy the given AI Group
 */
void AI::destroyGroup( AIGroup *group )
{
	std::list<AIGroup *>::iterator i = std::find( m_groupList.begin(), m_groupList.end(), group );

	// make sure group is actually in the list
	if (i == m_groupList.end())
		return;

	DEBUG_ASSERTCRASH(group != nullptr, ("A null group made its way into the AIGroup list.. jkmcd"));

	// remove it
//	DEBUG_LOG(("***AIGROUP %x is being removed from m_groupList.", group ));
	m_groupList.erase( i );

	// destroy group
	deleteInstance(group);
}

/**
 * Given an ID, return the associated AIGroup
 */
AIGroup *AI::findGroup( UnsignedInt id )
{
	/// @todo Optimize this (MSB)
	std::list<AIGroup *>::iterator i;
	for( i=m_groupList.begin(); i!=m_groupList.end(); ++i )
		if ((*i)->getID() == id)
			return (*i);

	return nullptr;
}

Bool AI::doesGroupExist(AIGroup* group) const
{
	return std::find(m_groupList.begin(), m_groupList.end(), group) != m_groupList.end();
}

//--------------------------------------------------------------------------------------------------------
/**
 * Get the next formation id.
 */
FormationID AI::getNextFormationID()
{
	FormationID nextVal = m_nextFormationID;
	m_nextFormationID = (FormationID) (nextVal+1);
	return nextVal;
}

//-----------------------------------------------------------------------------
class PartitionFilterLiveMapEnemies : public PartitionFilter
{
private:
	const Object *m_obj;
public:
	PartitionFilterLiveMapEnemies(const Object *obj) : m_obj(obj) { }

	virtual Bool allow(Object *objOther) override
	{
		// this is way fast (bit test) so do it first.
		if (objOther->isEffectivelyDead())
			return false;

		// this is also way fast (bit test) so do it next.
		if (objOther->isOffMap() != m_obj->isOffMap())
			return false;

		Relationship r = m_obj->getRelationship(objOther);
		if (r != ENEMIES)
			return false;

		return true;
	}

#if defined(RTS_DEBUG)
	virtual const char* debugGetName() override { return "PartitionFilterLiveMapEnemies"; }
#endif
};

//-----------------------------------------------------------------------------
class PartitionFilterWithinAttackRange : public PartitionFilter
{
private:
	const Object* m_obj;
public:
	PartitionFilterWithinAttackRange(const Object* obj) : m_obj(obj) { }

	virtual Bool allow(Object* objOther) override
	{
		for (Int i = 0; i < WEAPONSLOT_COUNT;	i++ )
		{
			// ignore empty slots.
			const Weapon* w = m_obj->getWeaponInWeaponSlot((WeaponSlotType)i);
			if (w == nullptr)
				continue;

			if (w->isWithinAttackRange(m_obj, objOther))
			{
				return true;
			}
		}
		return false;
	}

#if defined(RTS_DEBUG)
	virtual const char* debugGetName() override { return "PartitionFilterWithinAttackRange"; }
#endif
};


typedef struct
{
	Int priority;
	const AttackPriorityInfo *info;
} TPriorityInfo;

static void priorityFunc(Object *obj, void *userData)
{
	TPriorityInfo *dp;
	dp = (TPriorityInfo*)userData;
	Int curPriority = dp->info->getPriority(obj->getTemplate());
	if (curPriority>dp->priority) {
		dp->priority = curPriority;
	}
}


//-----------------------------------------------------------------------------
/**
 * Return the closest enemy, according to the qualifiers.
 */
Object *AI::findClosestEnemy( const Object *me, Real range, UnsignedInt qualifiers,
														 const AttackPriorityInfo *info, PartitionFilter *optionalFilter)
{

	if ((qualifiers & CAN_ATTACK) && !me->isAbleToAttack())
	{
		/*
			PartitionFilterPossibleToAttack would filter out everything anyway,
			so just punt here.
		*/
		return nullptr;
	}

	// only consider live, on-map enemies.
	// since this gets called a ton, I made a special custom filter to
	// combine several canned ones, in the name of speed (srj)
	PartitionFilterLiveMapEnemies filterObvious(me);

	PartitionFilterWithinAttackRange filterWithinAttackRange(me);

	// never target buildings (unless they can attack)
	PartitionFilterRejectBuildings filterBldgs(me);

	// and only stuff that isn't stealthed (and not detected)
	// (note that stealthed allies aren't hidden from us, but we're only looking for enemies here)
	// *** This doesn't cut it anymore. Bombtrucks can be disguised as an enemy member meaning we
	//     still want to acquire it -- however this old filter fails because the unit is stealthed.
	//PartitionFilterRejectByObjectStatus filterStealth(OBJECT_STATUS_STEALTHED, OBJECT_STATUS_DETECTED);
	// *** Use this new filter
	PartitionFilterStealthedAndUndetected filterStealth( me, false );

	// (optional) only stuff we can see.
	PartitionFilterLineOfSight	filterLOS(me);

	// (optional) only stuff we can attack
	PartitionFilterPossibleToAttack filterAttack(ATTACK_NEW_TARGET, me, CMD_FROM_AI);

	// (optional) only stuff that is significant
	PartitionFilterInsignificantBuildings filterInsignificant(true, false);

	// (optional) only stuff clear of fog
	PartitionFilterFreeOfFog filterFogged(me->getControllingPlayer()->getPlayerIndex());

	PartitionFilter *filters[16];
	Int numFilters = 0;

	// Important note: the filters are called in order, and once one rejects an object,
	// the remaining ones are not called, so you should endeavor to
	// arrange them such that the most-coarse (ie, the ones that will usually REJECT
	// the most objects) should come first.
	//
	// srj sez: I actually did profiling on USA04 (enabling FILTER_PROFILING in partition mgr)
	// to determine the order of these. some observations:
	//
	// -- filterTeam is BY FAR the best to put first (since most things near you tend to be nonenemies).
	// -- filterLOS tends to reject a very large number, but is computationally expensive
	// -- filterStealth is BY FAR the least common to be useful, so it goes last.
	// GS Fog check used to be inside can attack, so it feels right to be right after it

	filters[numFilters++] = &filterObvious;

	if( !(qualifiers & ATTACK_BUILDINGS) )
		filters[numFilters++] = &filterBldgs;

	if (qualifiers & WITHIN_ATTACK_RANGE)
		filters[numFilters++] = &filterWithinAttackRange;

	if (qualifiers & CAN_SEE)
		filters[numFilters++] = &filterLOS;

	if (qualifiers & CAN_ATTACK)
		filters[numFilters++] = &filterAttack;

	if (qualifiers & UNFOGGED)
		filters[numFilters++] = &filterFogged;

	if (qualifiers & IGNORE_INSIGNIFICANT_BUILDINGS)
		filters[numFilters++] = &filterInsignificant;

	filters[numFilters++] = &filterStealth;

	if (optionalFilter)
	{
		filters[numFilters++] = optionalFilter;
	}

	filters[numFilters] = nullptr;

	if (info == nullptr || info == TheScriptEngine->getDefaultAttackInfo())
	{
		// No additional attack info, so just return the closest one.
		Object* o = ThePartitionManager->getClosestObject( me, range, FROM_BOUNDINGSPHERE_2D, filters );
		return o;
	}

	Object *bestEnemy = nullptr;
	Int			effectivePriority=0;
	Int			actualPriority=0;
	ObjectIterator *iter = ThePartitionManager->iterateObjectsInRange(me, range, FROM_BOUNDINGSPHERE_2D, filters, ITER_SORTED_NEAR_TO_FAR);
	MemoryPoolObjectHolder holder(iter);
	for (Object *theEnemy = iter->first(); theEnemy; theEnemy = iter->next())
	{
		Int curPriority = info->getPriority(theEnemy->getTemplate());
		if (curPriority == 0)
			continue; // don't attack 0 priority targets.

		/* check for garrisoned buildings/vehicles & see if a higher priority unit is inside. */
		ContainModuleInterface* contain = theEnemy->getContain();
		if (contain) {
			TPriorityInfo priorityInfo;
			priorityInfo.priority = curPriority;
			priorityInfo.info = info;
			contain->iterateContained( priorityFunc, &priorityInfo, false ) ;
			if (priorityInfo.priority > curPriority) {
				curPriority = priorityInfo.priority;
			}
		}

		Real distSqr = ThePartitionManager->getDistanceSquared(me, theEnemy, FROM_BOUNDINGSPHERE_2D);
		Real dist = sqrt(distSqr);
		Int modifier = dist/getAiData()->m_attackPriorityDistanceModifier;
		Int modPriority = curPriority-modifier;
		if (modPriority < 1)
			modPriority = 1;
		if (modPriority > effectivePriority)
		{
			effectivePriority = modPriority;
			actualPriority = curPriority;
			bestEnemy = theEnemy;
		}
		if (modPriority == effectivePriority && curPriority > actualPriority)
		{
			effectivePriority = modPriority;
			actualPriority = curPriority;
			bestEnemy = theEnemy;
		}
	}
	if (bestEnemy) {
		//DEBUG_LOG(("Find closest found %s, hunter %s, info %s", bestEnemy->getTemplate()->getName().str(),
		//	me->getTemplate()->getName().str(), info->getName().str()));
	}
	return bestEnemy;
}




 /////////////////////////////
/**
 * Return the closest ally, according to the qualifiers.
 */
Object *AI::findClosestAlly( const Object *me, Real range, UnsignedInt qualifiers)
{
	// never target buildings (unless they can attack)
	PartitionFilterRejectBuildings		filterBldgs(me);

	// only consider allies.
	PartitionFilterRelationship	filterTeam(me, PartitionFilterRelationship::ALLOW_ALLIES);

	// and only stuff that is not dead
	PartitionFilterAlive filterAlive;

	// and on map (or not)
	PartitionFilterSameMapStatus filterMapStatus(me);

	// (optional) only stuff we can see.
	PartitionFilterLineOfSight	filterLOS(me);

	PartitionFilter *filters[16];
	Int numFilters = 0;

	filters[numFilters++] = &filterBldgs;
	filters[numFilters++] = &filterTeam;
	filters[numFilters++] = &filterAlive;
	filters[numFilters++] = &filterMapStatus;

	if (qualifiers & CAN_SEE)
		filters[numFilters++] = &filterLOS;

	filters[numFilters] = nullptr;

	return ThePartitionManager->getClosestObject( me, range, FROM_BOUNDINGSPHERE_2D, filters );
}
/////////////////////////////



 /////////////////////////////
/**
 * Return the closest repulsor.
 */
Object *AI::findClosestRepulsor( const Object *me, Real range)
{

	if (!getAiData()->m_enableRepulsors) {
		return nullptr;
	}

	// never target buildings (unless they can attack)
	PartitionFilterRepulsor		filter(me);

	// and only stuff that isn't stealthed (and not detected)
	// (note that stealthed allies aren't hidden from us, but that's ok. jba.)
	PartitionFilterRejectByObjectStatus filterStealth( MAKE_OBJECT_STATUS_MASK( OBJECT_STATUS_STEALTHED ),
																										 MAKE_OBJECT_STATUS_MASK2( OBJECT_STATUS_DETECTED, OBJECT_STATUS_DISGUISED ) );

	PartitionFilter *filters[16];
	Int numFilters = 0;

	filters[numFilters++] = &filter;
	filters[numFilters++] = &filterStealth;
	filters[numFilters] = nullptr;

	return ThePartitionManager->getClosestObject( me, range, FROM_BOUNDINGSPHERE_2D, filters );
}
/////////////////////////////

Real AI::getAdjustedVisionRangeForObject(const Object *object, Int factorsToConsider)
{
	Real originalRange = object->getVisionRange();
	const AIUpdateInterface *ai = object->getAI();
	const TAiData *aiData = TheAI->getAiData();

	if (!ai)
	{
		DEBUG_CRASH(("Unit without AI ('%s') calling AI::getAdjustedVisionRangeForObject. Notify jkmcd.", object->getTemplate()->getName().str()));
		return 0.0f;
	}

	UnsignedInt moodMatrixVal = ai->getMoodMatrixValue();

	if (factorsToConsider & AI_VISIONFACTOR_OWNERTYPE)
	{
		Bool playerIsHuman = (moodMatrixVal & MM_Controller_Player) != 0;

		if (playerIsHuman)
		{
			if (factorsToConsider & AI_VISIONFACTOR_GUARDINNER)
				originalRange *= aiData->m_guardInnerModifierHuman;
			else
				originalRange *= aiData->m_guardOuterModifierHuman;
		}
		else
		{
			if (factorsToConsider & AI_VISIONFACTOR_GUARDINNER)
				originalRange *= aiData->m_guardInnerModifierAI;
			else
				originalRange *= aiData->m_guardOuterModifierAI;
		}
	}

	if (object->getContainedBy() != nullptr)
	{
		originalRange = object->getLargestWeaponRange();
	}
	else
	{
		if ((factorsToConsider & AI_VISIONFACTOR_MOOD) && ((moodMatrixVal & MM_Controller_Player) == 0) )
		{
			switch(moodMatrixVal & MM_Mood_Bitmask)
			{
				case MM_Mood_Sleep:
					return 0.0f;

				case MM_Mood_Passive:
				case MM_Mood_Normal:
					break;

				case MM_Mood_Alert:
					originalRange *= TheAI->getAiData()->m_alertRangeModifier;
					break;

				case MM_Mood_Aggressive:
					originalRange *= TheAI->getAiData()->m_aggressiveRangeModifier;
					break;
			}
		}
	}

#if defined(RTS_DEBUG)
	if (TheGlobalData->m_debugVisibility)
	{
		// ICK. This really nasty statement is used so that we only initialize this color once.
		// It should be exactly double the intensity of its targettable brother.
		static RGBColor theAdjustedVisionColor = {
			(TheGlobalData->m_debugVisibilityTargettableColor.red * 2 <= 1.0f ?
				TheGlobalData->m_debugVisibilityTargettableColor.red * 2 :
				1.0f),
			(TheGlobalData->m_debugVisibilityTargettableColor.green * 2 <= 1.0f ?
				TheGlobalData->m_debugVisibilityTargettableColor.green * 2 :
				1.0f),
			(TheGlobalData->m_debugVisibilityTargettableColor.blue * 2 <= 1.0f ?
				TheGlobalData->m_debugVisibilityTargettableColor.blue * 2 :
				1.0f)
		};

		Vector3 pos(originalRange, 0, 0);
		for (int i = 0; i < TheGlobalData->m_debugVisibilityTileCount; ++i)
		{
			pos.Rotate_Z(1.0f * i / TheGlobalData->m_debugVisibilityTileCount * 2 * PI);
			Coord3D coord = { pos.X + object->getPosition()->x, pos.Y + object->getPosition()->y, pos.Z + object->getPosition()->z };

			addIcon(&coord, TheGlobalData->m_debugVisibilityTileWidth,
											TheGlobalData->m_debugVisibilityTileDuration,
											theAdjustedVisionColor);
		}
	}
#endif
	return originalRange;
}

//-------------------------------------------------------------------------------------------------
TAiData::TAiData() :
m_next(nullptr),
m_sideInfo(nullptr),
m_attackIgnoreInsignificantBuildings(false),
m_skirmishGroupFudgeValue(0.0f),
m_structureSeconds(0),
m_teamSeconds(0),
m_resourcesWealthy(0),
m_resourcesPoor(0),
m_forceIdleFramesCount(1),
m_structuresWealthyMod(0),
m_teamPoorMod(0),
m_teamResourcesToBuild(0),
m_guardInnerModifierAI(0),
m_guardOuterModifierAI(0),
m_guardInnerModifierHuman(0),
m_guardOuterModifierHuman(0),
m_guardChaseUnitFrames(0),
m_guardEnemyScanRate(LOGICFRAMES_PER_SECOND/2),
m_guardEnemyReturnScanRate(LOGICFRAMES_PER_SECOND),
m_wallHeight(0),
m_alertRangeModifier(0),
m_aggressiveRangeModifier(0),
m_attackPriorityDistanceModifier(0),
m_maxRecruitDistance(0),
m_skirmishBaseDefenseExtraDistance(0),
m_repulsedDistance(0),
m_enableRepulsors(false),
m_forceSkirmishAI(false),
m_rotateSkirmishBases(false),
m_attackUsesLineOfSight(true),
m_minInfantryForGroup(3),
m_minVehiclesForGroup(4),
m_minDistanceForGroup(100),
m_minClumpDensity(0.5f),
m_infantryPathfindDiameter(6),
m_vehiclePathfindDiameter(6),
m_supplyCenterSafeRadius(250),
m_rebuildDelaySeconds(10),
m_distanceRequiresGroup(0.0f),
m_sideBuildLists(nullptr),
m_structuresPoorMod(0.0f),
m_teamWealthyMod(0.0f),
m_aiDozerBoredRadiusModifier(2.0),
m_aiCrushesInfantry(true),
m_maxRetaliateDistance(210.0f),
m_retaliateFriendsRadius(120.0f)
{
}

//-------------------------------------------------------------------------------------------------
void TAiData::crc( Xfer *xfer )
{
	xfer->xferReal( &m_structureSeconds );
	xfer->xferReal( &m_teamSeconds );
	xfer->xferInt( &m_resourcesWealthy );
	xfer->xferInt( &m_resourcesPoor );
	xfer->xferUnsignedInt( &m_forceIdleFramesCount );
	xfer->xferReal( &m_structuresWealthyMod );
	xfer->xferReal( &m_teamWealthyMod );
	xfer->xferReal( &m_structuresPoorMod );
	xfer->xferReal( &m_teamPoorMod );
	xfer->xferReal( &m_teamResourcesToBuild );
	xfer->xferReal( &m_guardInnerModifierAI );
	xfer->xferReal( &m_guardOuterModifierAI );
	xfer->xferReal( &m_guardInnerModifierHuman );
	xfer->xferReal( &m_guardOuterModifierHuman );
	xfer->xferUnsignedInt( &m_guardChaseUnitFrames );
	xfer->xferUnsignedInt( &m_guardEnemyScanRate );
	xfer->xferUnsignedInt( &m_guardEnemyReturnScanRate );
	xfer->xferReal( &m_alertRangeModifier );
	xfer->xferReal( &m_aggressiveRangeModifier );
	xfer->xferReal( &m_attackPriorityDistanceModifier );
	xfer->xferReal( &m_maxRecruitDistance );
	xfer->xferReal( &m_skirmishBaseDefenseExtraDistance );
	xfer->xferReal( &m_repulsedDistance );
	xfer->xferBool( &m_enableRepulsors );
	CRCGEN_LOG(("CRC after AI TAiData for frame %d is 0x%8.8X", TheGameLogic->getFrame(), ((XferCRC *)xfer)->getCRC()));

}

//-----------------------------------------------------------------------------
void TAiData::xfer( Xfer *xfer )
{

	// version
	XferVersion currentVersion = 1;
	XferVersion version = currentVersion;
	xfer->xferVersion( &version, currentVersion );

}

//-----------------------------------------------------------------------------
void TAiData::loadPostProcess()
{

}

//-----------------------------------------------------------------------------
void AI::crc( Xfer *xfer )
{

	xfer->xferSnapshot( m_pathfinder );
	CRCGEN_LOG(("CRC after AI pathfinder for frame %d is 0x%8.8X", TheGameLogic->getFrame(), ((XferCRC *)xfer)->getCRC()));

	AsciiString marker;
	TAiData *aiData = m_aiData;
	while (aiData)
	{
		marker = "MARKER:TAiData";
		xfer->xferAsciiString(&marker);
		xfer->xferSnapshot( aiData );
		aiData = aiData->m_next;
	}

	for (std::list<AIGroup *>::iterator groupIt = m_groupList.begin(); groupIt != m_groupList.end(); ++groupIt)
	{
		if (*groupIt)
		{
			marker = "MARKER:AIGroup";
			xfer->xferAsciiString(&marker);
			xfer->xferSnapshot( (*groupIt) );
		}
	}
	if (ShouldIncludeSkirmishAIAlliedCoordinationCRCFields(
			TheGameLogic && TheGameLogic->isInReplayGame(),
			TheRecorder ? TheRecorder->getSkirmishAIReplayEpoch() :
				SKIRMISH_AI_REPLAY_EPOCH_LEGACY)) {
		xferAlliedCoordination(xfer);
		xferAlliedFactExtensions(xfer);
	}
}

//-----------------------------------------------------------------------------
void AI::xfer( Xfer *xfer )
{

	// version
	XferVersion currentVersion = 3;
	XferVersion version = currentVersion;
	xfer->xferVersion( &version, currentVersion );
	if (version >= 2)
		xferAlliedCoordination(xfer);
	else if (xfer->getXferMode() == XFER_LOAD)
		resetAlliedCoordination();
	if (version >= 3)
		xferAlliedFactExtensions(xfer);
	else if (xfer->getXferMode() == XFER_LOAD) {
		// Old snapshots have no proof of low cash or hostile relationships.
		// Fail closed until the next owner-thread roster capture.
		for (Int i = 0; i < SKIRMISH_AI_ALLIED_MAX_PLAYERS; ++i) {
			m_alliedPlayerFacts[i].starvationCashLimit = 0;
			m_alliedPlayerFacts[i].enemyMask = 0;
		}
	}
}

//-----------------------------------------------------------------------------
void AI::loadPostProcess()
{

}


