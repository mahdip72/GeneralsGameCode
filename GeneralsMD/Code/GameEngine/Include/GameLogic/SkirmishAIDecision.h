/*
**	Command & Conquer Generals Zero Hour(tm)
**	Copyright 2026 TheSuperHackers
**
**	This program is free software: you can redistribute it and/or modify
**	it under the terms of the GNU General Public License as published by
**	the Free Software Foundation, either version 3 of the License, or
**	(at your option) any later version.
*/

#pragma once

enum SkirmishAIDecisionDifficulty
{
	SKIRMISH_AI_DIFFICULTY_EASY = 0,
	SKIRMISH_AI_DIFFICULTY_NORMAL,
	SKIRMISH_AI_DIFFICULTY_HARD
};

enum SkirmishAIRouteClass
{
	SKIRMISH_AI_ROUTE_UNKNOWN = 0,
	SKIRMISH_AI_ROUTE_GROUND_REACHABLE,
	SKIRMISH_AI_ROUTE_MIXED_UNREACHABLE,
	SKIRMISH_AI_ROUTE_GROUND_UNREACHABLE
};

enum SkirmishAITargetRouteClass
{
	SKIRMISH_AI_TARGET_ROUTE_UNKNOWN = 0,
	SKIRMISH_AI_TARGET_ROUTE_REACHABLE,
	SKIRMISH_AI_TARGET_ROUTE_UNREACHABLE
};

enum SkirmishAIProductionMode
{
	SKIRMISH_AI_PRODUCTION_BALANCED = 0,
	SKIRMISH_AI_PRODUCTION_FORTIFY,
	SKIRMISH_AI_PRODUCTION_ASSAULT
};

struct SkirmishAICostRange
{
	int minimumCost;
	int plannedCost;
};

struct SkirmishAITeamScoreInput
{
	int configuredPriority;
	int counterFitScore;
	int resources;
	int minimumCost;
	int plannedCost;
	int reserve;
	int factoryWaitFrames;
	int logicFramesPerSecond;
	SkirmishAIRouteClass routeClass;
	int recentLossCount;
	int recentPathFailureCount;
	SkirmishAIDecisionDifficulty difficulty;
};

struct SkirmishAITeamScoreResult
{
	int counterFitScore;
	int economyScore;
	int factoryWaitScore;
	int routeScore;
	int lossScore;
	int pathFailureScore;
	int rawContextScore;
	__int64 finalScore;
};

struct SkirmishAIEnemyScoreInput
{
	int knownAssetScore;
	bool targetingThisAI;
	SkirmishAITargetRouteClass routeClass;
	int alliedAIsTargeting;
	int distanceScore;
	bool crippled;
};

struct SkirmishAIEnemyScoreResult
{
	int knownAssetScore;
	int retaliationScore;
	int routeScore;
	int allyTargetScore;
	int distanceScore;
	int crippledScore;
	int totalScore;
};

struct SkirmishAITargetSnapshotState
{
	int enemyPlayerIndex;
	unsigned int nextEvaluationFrame;
};

struct SkirmishAIFeedbackState
{
	int recentLossCount;
	int recentPathFailureCount;
	unsigned int lastLossFrame;
	unsigned int lastPathFailureFrame;
	unsigned int nextDecayFrame;
	bool hasPathFailureFrame;
};

inline int ClampSkirmishAIDecisionValue(int value, int minimum, int maximum)
{
	if (value < minimum)
		return minimum;
	if (value > maximum)
		return maximum;
	return value;
}

inline bool IsSkirmishAIIntelEligible(
	bool isStructure, bool isVisible, bool isFogged, bool isStealthed, bool isDetected,
	bool isMasked)
{
	if (isMasked)
		return false;
	if (isStealthed && !isDetected)
		return false;
	if (isStructure)
		return isVisible || isFogged;
	return isVisible;
}

inline bool IsSkirmishAIKnownCrippled(
	bool hasKnownObject, bool hasKnownUnit, bool hasKnownBuildFacility)
{
	// Hidden forces must not change targeting.  Only classify a player as
	// crippled when the available intel shows assets but no known way to fight
	// or produce replacements.
	return hasKnownObject && !hasKnownUnit && !hasKnownBuildFacility;
}

inline int GetSkirmishAIKnownAssetScore(int knownAssetValue, int maximumKnownAssetValue)
{
	if (knownAssetValue <= 0 || maximumKnownAssetValue <= 0)
		return 0;
	if (knownAssetValue >= maximumKnownAssetValue)
		return 300;
	return ClampSkirmishAIDecisionValue(
		(int)(300.0 * (double)knownAssetValue / (double)maximumKnownAssetValue + 0.5), 0, 300);
}

inline int GetSkirmishAIDistanceScore(int distance, int minimumDistance, int maximumDistance)
{
	if (maximumDistance <= minimumDistance || distance <= minimumDistance)
		return 0;
	if (distance >= maximumDistance)
		return -300;
	return -ClampSkirmishAIDecisionValue(
		(int)(300.0 * (double)(distance - minimumDistance) /
			(double)(maximumDistance - minimumDistance) + 0.5), 0, 300);
}

inline int GetSkirmishAITargetRouteScore(SkirmishAITargetRouteClass routeClass)
{
	if (routeClass == SKIRMISH_AI_TARGET_ROUTE_REACHABLE)
		return 150;
	if (routeClass == SKIRMISH_AI_TARGET_ROUTE_UNREACHABLE)
		return -150;
	return 0;
}

inline SkirmishAIEnemyScoreResult ScoreSkirmishAIEnemy(const SkirmishAIEnemyScoreInput &input)
{
	SkirmishAIEnemyScoreResult result;
	result.knownAssetScore = ClampSkirmishAIDecisionValue(input.knownAssetScore, 0, 300);
	result.retaliationScore = input.targetingThisAI ? 250 : 0;
	result.routeScore = GetSkirmishAITargetRouteScore(input.routeClass);
	result.allyTargetScore = -150 * ClampSkirmishAIDecisionValue(input.alliedAIsTargeting, 0, 3);
	result.distanceScore = ClampSkirmishAIDecisionValue(input.distanceScore, -300, 0);
	result.crippledScore = input.crippled ? -600 : 0;
	result.totalScore = result.knownAssetScore + result.retaliationScore + result.routeScore +
		result.allyTargetScore + result.distanceScore + result.crippledScore;
	return result;
}

inline bool ShouldReplaceSkirmishAITargetCandidate(
	bool hasBest, int candidateScore, int candidatePlayerIndex, int bestScore, int bestPlayerIndex)
{
	return !hasBest || candidateScore > bestScore ||
		(candidateScore == bestScore && candidatePlayerIndex < bestPlayerIndex);
}

inline bool ShouldSwitchSkirmishAITarget(
	bool currentValid, bool challengerValid, int currentScore, int challengerScore)
{
	if (!challengerValid)
		return false;
	if (!currentValid)
		return true;
	return (double)challengerScore - (double)currentScore >= 200.0;
}

inline bool ShouldEvaluateSkirmishAITarget(
	bool currentInvalid, unsigned int currentFrame, unsigned int nextEvaluationFrame,
	bool evaluationAllowed)
{
	return evaluationAllowed && (currentInvalid || currentFrame >= nextEvaluationFrame);
}

inline SkirmishAITargetSnapshotState GetSkirmishAITargetSnapshotState(
	int snapshotVersion, int storedEnemyPlayerIndex, unsigned int storedNextEvaluationFrame)
{
	SkirmishAITargetSnapshotState result;
	if (snapshotVersion < 2)
	{
		result.enemyPlayerIndex = -1;
		result.nextEvaluationFrame = 0;
	}
	else
	{
		result.enemyPlayerIndex = storedEnemyPlayerIndex;
		result.nextEvaluationFrame = storedNextEvaluationFrame;
	}
	return result;
}

inline SkirmishAIFeedbackState MakeSkirmishAIFeedbackState()
{
	SkirmishAIFeedbackState result;
	result.recentLossCount = 0;
	result.recentPathFailureCount = 0;
	result.lastLossFrame = 0;
	result.lastPathFailureFrame = 0;
	result.nextDecayFrame = 0;
	result.hasPathFailureFrame = false;
	return result;
}

inline bool HasSkirmishAIFrameArrived(unsigned int currentFrame, unsigned int targetFrame)
{
	return (int)(currentFrame - targetFrame) >= 0;
}

inline SkirmishAIFeedbackState GetSkirmishAIFeedbackSnapshotState(
	int snapshotVersion,
	int storedLossCount,
	int storedPathFailureCount,
	unsigned int storedLastLossFrame,
	unsigned int storedLastPathFailureFrame,
	unsigned int storedNextDecayFrame,
	bool storedHasPathFailureFrame)
{
	if (snapshotVersion < 2)
		return MakeSkirmishAIFeedbackState();

	SkirmishAIFeedbackState result;
	result.recentLossCount = ClampSkirmishAIDecisionValue(storedLossCount, 0, 3);
	result.recentPathFailureCount = ClampSkirmishAIDecisionValue(
		storedPathFailureCount, 0, 3);
	result.lastLossFrame = storedLastLossFrame;
	result.lastPathFailureFrame = storedLastPathFailureFrame;
	result.nextDecayFrame = storedNextDecayFrame;
	result.hasPathFailureFrame = storedHasPathFailureFrame;
	return result;
}

inline SkirmishAIFeedbackState DecaySkirmishAIFeedback(
	SkirmishAIFeedbackState state,
	unsigned int currentFrame,
	unsigned int decayIntervalFrames)
{
	if (decayIntervalFrames == 0)
		return state;

	if (state.recentLossCount <= 0 && state.recentPathFailureCount <= 0)
	{
		state.recentLossCount = 0;
		state.recentPathFailureCount = 0;
		if (state.nextDecayFrame != 0 &&
			HasSkirmishAIFrameArrived(currentFrame, state.nextDecayFrame))
		{
			state.nextDecayFrame = 0;
		}
		return state;
	}

	if (!HasSkirmishAIFrameArrived(currentFrame, state.nextDecayFrame))
		return state;

	unsigned int elapsedFrames = currentFrame - state.nextDecayFrame;
	unsigned int decaySteps = 1 + elapsedFrames / decayIntervalFrames;
	if (decaySteps > 3)
		decaySteps = 3;
	state.recentLossCount -= (int)decaySteps;
	state.recentPathFailureCount -= (int)decaySteps;
	if (state.recentLossCount < 0)
		state.recentLossCount = 0;
	if (state.recentPathFailureCount < 0)
		state.recentPathFailureCount = 0;
	if (state.recentLossCount == 0 && state.recentPathFailureCount == 0)
		state.nextDecayFrame = 0;
	else
		state.nextDecayFrame += decaySteps * decayIntervalFrames;
	return state;
}

inline SkirmishAIFeedbackState RecordSkirmishAILoss(
	SkirmishAIFeedbackState state,
	unsigned int currentFrame,
	unsigned int decayIntervalFrames)
{
	state = DecaySkirmishAIFeedback(state, currentFrame, decayIntervalFrames);
	bool hadFeedback = state.recentLossCount > 0 ||
		state.recentPathFailureCount > 0;
	state.recentLossCount = ClampSkirmishAIDecisionValue(
		state.recentLossCount + 1, 0, 3);
	state.lastLossFrame = currentFrame;
	if (!hadFeedback && decayIntervalFrames != 0)
		state.nextDecayFrame = currentFrame + decayIntervalFrames;
	return state;
}

inline SkirmishAIFeedbackState RecordSkirmishAIPathFailure(
	SkirmishAIFeedbackState state,
	unsigned int currentFrame,
	unsigned int rateLimitFrames,
	unsigned int decayIntervalFrames)
{
	state = DecaySkirmishAIFeedback(state, currentFrame, decayIntervalFrames);
	if (state.hasPathFailureFrame && rateLimitFrames != 0 &&
		currentFrame - state.lastPathFailureFrame < rateLimitFrames)
	{
		return state;
	}
	bool hadFeedback = state.recentLossCount > 0 ||
		state.recentPathFailureCount > 0;
	state.recentPathFailureCount = ClampSkirmishAIDecisionValue(
		state.recentPathFailureCount + 1, 0, 3);
	state.lastPathFailureFrame = currentFrame;
	state.hasPathFailureFrame = true;
	if (!hadFeedback && decayIntervalFrames != 0)
		state.nextDecayFrame = currentFrame + decayIntervalFrames;
	return state;
}

inline SkirmishAIFeedbackState ApplySkirmishAITeamSuccess(
	SkirmishAIFeedbackState state,
	unsigned int currentFrame,
	unsigned int decayIntervalFrames)
{
	state = DecaySkirmishAIFeedback(state, currentFrame, decayIntervalFrames);
	if (state.recentLossCount > 0)
		--state.recentLossCount;
	if (state.recentPathFailureCount > 0)
		--state.recentPathFailureCount;
	if (state.recentLossCount == 0 && state.recentPathFailureCount == 0)
		state.nextDecayFrame = 0;
	return state;
}

inline SkirmishAIFeedbackState ResetSkirmishAIFeedbackForOwnerChange(
	SkirmishAIFeedbackState state, bool ownerChanged)
{
	return ownerChanged ? MakeSkirmishAIFeedbackState() : state;
}

inline bool ShouldRecordSkirmishAITeamLoss(
	bool isSkirmishOwner,
	bool isActiveTeam,
	bool isFeedbackEligible,
	bool hasRemainingObjects)
{
	return isSkirmishOwner && isActiveTeam && isFeedbackEligible &&
		!hasRemainingObjects;
}

inline bool ShouldRecordSkirmishAIPathFailure(
	bool isSkirmishOwner,
	bool isGroundMovement,
	bool isFinalPath,
	bool isApproachPath,
	bool isSafePath,
	bool isAttackPathFallback,
	bool pathFound)
{
	return isSkirmishOwner && isGroundMovement && !pathFound && !isSafePath &&
		!isAttackPathFallback && (isFinalPath || isApproachPath);
}

inline int AddSkirmishAICostValue(int total, int unitCost, int count)
{
	if (unitCost <= 0 || count <= 0)
		return total;
	double result = (double)total + (double)unitCost * (double)count;
	if (result > 2147483647.0)
		return 2147483647;
	return (int)result;
}

inline SkirmishAICostRange MakeSkirmishAICostRange()
{
	SkirmishAICostRange result;
	result.minimumCost = 0;
	result.plannedCost = 0;
	return result;
}

inline SkirmishAICostRange AddSkirmishAIUnitCost(
	SkirmishAICostRange range, int unitCost, int minimumCount, int plannedCount)
{
	if (minimumCount < 0)
		minimumCount = 0;
	if (plannedCount < minimumCount)
		plannedCount = minimumCount;
	range.minimumCost = AddSkirmishAICostValue(range.minimumCost, unitCost, minimumCount);
	range.plannedCost = AddSkirmishAICostValue(range.plannedCost, unitCost, plannedCount);
	return range;
}

inline int GetSkirmishAIPriorityMagnitude(int priority)
{
	if (priority >= 0)
		return priority;
	if (priority == (-2147483647 - 1))
		return 2147483647;
	return -priority;
}

inline int GetSkirmishAIPriorityBandWidth(int highestPriority, SkirmishAIDecisionDifficulty difficulty)
{
	int magnitude = GetSkirmishAIPriorityMagnitude(highestPriority);
	if (difficulty == SKIRMISH_AI_DIFFICULTY_EASY)
		return 0;
	if (difficulty == SKIRMISH_AI_DIFFICULTY_NORMAL)
	{
		int width = magnitude / 20;
		return width > 1 ? width : 1;
	}
	int width = magnitude / 10;
	return width > 2 ? width : 2;
}

inline bool IsSkirmishAIPriorityAdmitted(
	int candidatePriority, int highestPriority, SkirmishAIDecisionDifficulty difficulty)
{
	if (candidatePriority > highestPriority)
		return false;
	return (double)highestPriority - (double)candidatePriority <=
		(double)GetSkirmishAIPriorityBandWidth(highestPriority, difficulty);
}

inline bool ShouldReplaceSkirmishAIHighestPriority(
	bool hasCandidate, int candidatePriority, int highestPriority)
{
	return !hasCandidate || candidatePriority > highestPriority;
}

inline int GetSkirmishAIReserve(int resourcesPoor, int rebuildCost)
{
	if (resourcesPoor < 0)
		resourcesPoor = 0;
	if (rebuildCost < 0)
		rebuildCost = 0;
	return resourcesPoor > rebuildCost ? resourcesPoor : rebuildCost;
}

inline bool IsSkirmishAIOffensiveTargetEligible(
	bool targetExists, bool isEnemy, bool hasObjects)
{
	return targetExists && isEnemy && hasObjects;
}

inline bool HasSkirmishAIOffensiveTargetObjects(
	bool productionBehavior, bool hasAnyObjects,
	bool hasOffensiveTargetableObjects)
{
	return productionBehavior ? hasOffensiveTargetableObjects : hasAnyObjects;
}

inline bool IsSkirmishAIOffensiveTargetObjectEligible(
	bool exists, bool owned, bool rebuildHole, bool effectivelyDead,
	bool destroyed, bool sold, bool underConstruction, bool reconstructing,
	bool unattackable, bool inert, bool projectile, bool mine, int scoreValue)
{
	(void)underConstruction;
	(void)reconstructing;
	(void)scoreValue;
	return exists && owned && !rebuildHole && !effectivelyDead && !destroyed &&
		!sold && !unattackable && !inert && !projectile && !mine;
}

// This is a boolean existence query, never a target selection. No pointer
// or eligibility decision survives a call. An ID can disappear, change
// owners, or be reused during load, and lookup can precede registration.
template<class World, class ObjectType, class ID, class Eligible>
bool HasSkirmishTargetWithHint(World *world, ObjectType *first, ID &hint,
	ID invalid, Eligible eligible)
{
	if (first && hint != invalid) {
		ObjectType *candidate = world->findObjectByID(hint);
		if (candidate && candidate->getID() == hint &&
			candidate->isInList(&first) && eligible(candidate))
			return true;
	}
	for (ObjectType *object = first; object; object = object->getNextObject()) {
		if (eligible(object)) {
			hint = object->getID();
			return true;
		}
	}
	hint = invalid;
	return false;
}

inline int GetSkirmishAISupplyCollectorDemand(
	int aggregateDesired, int usableAssigned, bool collectorQueued)
{
	if (aggregateDesired < 0)
		aggregateDesired = 0;
	if (usableAssigned < 0)
		usableAssigned = 0;
	if (collectorQueued || usableAssigned >= aggregateDesired)
		return 0;
	return aggregateDesired - usableAssigned;
}

inline int AddSkirmishAISupplyCollectorDeficit(
	int aggregateDeficit, int desired, int assigned)
{
	int deficit = GetSkirmishAISupplyCollectorDemand(desired, assigned, false);
	if (aggregateDeficit < 0)
		aggregateDeficit = 0;
	if (deficit > 2147483647 - aggregateDeficit)
		return 2147483647;
	return aggregateDeficit + deficit;
}

inline bool IsSkirmishAIPendingCollectorEntry(
	bool hasCollectorOrder, bool hasNonCollectorOrder,
	int outstandingOrderQuantity, int matchingEntryQuantity,
	bool strictAutomaticCollectorProof)
{
	if (hasCollectorOrder || hasNonCollectorOrder)
		return hasCollectorOrder && !hasNonCollectorOrder &&
			outstandingOrderQuantity > 0 &&
			outstandingOrderQuantity == matchingEntryQuantity;
	return strictAutomaticCollectorProof;
}

inline bool IsSkirmishAIEligibleCollector(
	bool exists, bool owned, bool harvester, bool hasAI,
	bool effectivelyDead, bool destroyed, bool sold,
	bool underConstruction, bool reconstructing, bool contained,
	bool unmanned, bool activeDozerTask, bool hasSupplyTruckAI)
{
	return exists && owned && harvester && hasAI && !effectivelyDead &&
		!destroyed && !sold && !underConstruction && !reconstructing &&
		!contained && !unmanned && !activeDozerTask && hasSupplyTruckAI;
}

inline bool ShouldRouteSkirmishAICollectorToCenter(
	bool usableCenter, int desiredGatherers, int currentGatherers)
{
	return usableCenter && desiredGatherers > 0 &&
		currentGatherers < desiredGatherers;
}

inline bool ShouldTrySkirmishAIRecruitBeforePaidTraining(
	int currentCount, int maximumCount, bool factoryExists,
	bool paidTrainingAffordable)
{
	(void)factoryExists;
	(void)paidTrainingAffordable;
	return currentCount < maximumCount;
}

inline bool ShouldSelectSkirmishAIReinforcementCandidate(
	bool recruitedForFree, bool compatibleIdleProducer, bool reserveAdmitted)
{
	return recruitedForFree || (compatibleIdleProducer && reserveAdmitted);
}

inline bool IsSkirmishAIOperationalProducer(
	bool owned, bool effectivelyDead, bool destroyed, bool rebuildHole,
	bool sold, bool underConstruction, bool reconstructing,
	bool disabled, bool unmanned, bool hasProduction)
{
	return owned && !effectivelyDead && !destroyed && !rebuildHole &&
		!sold && !underConstruction && !reconstructing && !disabled &&
		!unmanned && hasProduction;
}

inline bool IsSkirmishAICollectorProducerEligible(
	bool supplyCenter, bool hasUsableLocalSource)
{
	return !supplyCenter || hasUsableLocalSource;
}

inline bool ShouldRetainSkirmishAIDepletedCollectorProduction(
	bool matchingEntry, bool queueHead, float percentComplete)
{
	return matchingEntry && queueHead && percentComplete > 0.0f;
}

inline bool IsSkirmishAIDepletedCollectorQueueMappingUnambiguous(
	int outstandingOrderQuantity, int matchingEntryQuantity,
	bool ambiguousTail)
{
	return outstandingOrderQuantity > 0 && !ambiguousTail &&
		outstandingOrderQuantity == matchingEntryQuantity;
}

inline int GetSkirmishAIDepletedCollectorRetainedOrderQuantity(
	int outstandingOrderQuantity, int retainedHeadQuantity)
{
	if (outstandingOrderQuantity <= 0 || retainedHeadQuantity <= 0)
		return 0;
	return retainedHeadQuantity < outstandingOrderQuantity
		? retainedHeadQuantity : outstandingOrderQuantity;
}

inline bool ShouldRetainSkirmishAIStrategicPowerDispatchLock(
	bool lockStillPresent, bool acceptanceObserved)
{
	return lockStillPresent && acceptanceObserved;
}

inline int GetSkirmishAIAggregateReserve(
	int resourcesPoor, int rebuildCost, int recoveryCost)
{
	int reserve = GetSkirmishAIReserve(resourcesPoor, rebuildCost);
	if (recoveryCost < 0)
		recoveryCost = 0;
	return recoveryCost > reserve ? recoveryCost : reserve;
}

inline int GetFreshSkirmishAIProductionReserve(
	int resourcesPoor, int rebuildCost, int recoveryCost)
{
	return GetSkirmishAIAggregateReserve(
		resourcesPoor, rebuildCost, recoveryCost);
}

enum SkirmishAISpendAuthorization
{
	SKIRMISH_AI_SPEND_AUTHORIZATION_NONE = 0,
	SKIRMISH_AI_SPEND_AUTHORIZATION_BUILDER,
	SKIRMISH_AI_SPEND_AUTHORIZATION_COLLECTOR,
	SKIRMISH_AI_SPEND_AUTHORIZATION_PRIORITY_STRUCTURE
};

inline bool CanSkirmishAISpendWithAuthorization(
	int resources, int cost, int productionReserve, int recoveryReserve,
	SkirmishAISpendAuthorization authorization)
{
	if (cost < 0)
		cost = 0;
	if (productionReserve < 0)
		productionReserve = 0;
	if (recoveryReserve < 0)
		recoveryReserve = 0;
	const int reserve = authorization == SKIRMISH_AI_SPEND_AUTHORIZATION_NONE
		? productionReserve : recoveryReserve;
	return (double)resources >= (double)cost + (double)reserve;
}

inline bool ShouldLockSkirmishAIStrategicPowerSource(
	bool attemptPending, bool sourceCommandLocked, bool exactReadyCompatibleSource)
{
	return attemptPending && !sourceCommandLocked && exactReadyCompatibleSource;
}

inline bool ShouldFailSkirmishAIStrategicPowerSourceLock(
	bool sourceCommandLocked, bool attemptPending, bool trackedSourceValid)
{
	return sourceCommandLocked && attemptPending && !trackedSourceValid;
}

inline bool IsSkirmishAIStrategicPowerDispatchable(
	bool countdownPaused, bool sourceDisabled)
{
	return !countdownPaused && !sourceDisabled;
}

inline bool ShouldRejectSkirmishAIStrategicPowerRequest(
	bool sourceCommandLocked, bool lockedCommandValid)
{
	return sourceCommandLocked && lockedCommandValid;
}

inline bool GetSkirmishAIStrategicPowerSourceLockForVersion(
	int version, bool savedLock)
{
	return version >= 11 ? savedLock : false;
}

inline unsigned int GetSkirmishAIReinforcementCursorForVersion(
	int version, unsigned int savedCursor)
{
	return version >= 11 ? savedCursor : 0;
}

inline int GetSkirmishAIProductionCounterFitScore(
	int counterFitScore, SkirmishAIProductionMode mode)
{
	counterFitScore = ClampSkirmishAIDecisionValue(counterFitScore, 0, 300);
	if (mode == SKIRMISH_AI_PRODUCTION_ASSAULT)
		return ClampSkirmishAIDecisionValue(counterFitScore * 2, 0, 500);
	if (mode == SKIRMISH_AI_PRODUCTION_FORTIFY)
		return ClampSkirmishAIDecisionValue(counterFitScore * 3 / 2, 0, 400);
	return counterFitScore;
}

inline bool IsSkirmishAISupplyRevenueAvailable(
	bool centerExists, bool centerOwned, bool isRebuildHole,
	bool sourceExists, bool sourceIsEnemy, int boxesStored)
{
	return centerExists && centerOwned && !isRebuildHole && sourceExists &&
		!sourceIsEnemy && boxesStored > 0;
}

inline bool IsSkirmishAIAlternateIncomeStructure(
	bool cashGenerator, bool supplyDropzone,
	bool blackMarket, bool internetCenter)
{
	return cashGenerator || supplyDropzone || blackMarket || internetCenter;
}

inline int GetSkirmishAIRenewableIncomeTarget(
	SkirmishAIDecisionDifficulty difficulty)
{
	if (difficulty == SKIRMISH_AI_DIFFICULTY_EASY)
		return 4;
	if (difficulty == SKIRMISH_AI_DIFFICULTY_NORMAL)
		return 6;
	return 8;
}

inline int GetSkirmishAIRenewableEconomyHealth(
	int cashScore, int liveIncomeSources, int targetIncomeSources)
{
	const int cash = ClampSkirmishAIDecisionValue(cashScore, 0, 100);
	const int sources = ClampSkirmishAIDecisionValue(liveIncomeSources, 0,
		targetIncomeSources > 0 ? targetIncomeSources : 1);
	const int sourceScore = targetIncomeSources > 0
		? sources * 100 / targetIncomeSources : 0;
	return (25 * cash + 75 * sourceScore) / 100;
}

inline bool NeedsSkirmishAIPowerReserve(bool sufficientPower,
	int production, int consumption, int livePlants)
{
	if (!sufficientPower)
		return true;
	if (livePlants <= 0)
		return true;
	if (consumption <= 0)
		return false;
	return livePlants < 2 ||
		(__int64)production * 4 < (__int64)consumption * 5;
}

inline bool ShouldReviveSkirmishAICoreBuild(
	bool builtObjectExists, bool buildable, bool coreStructure)
{
	return !builtObjectExists && !buildable && coreStructure;
}

inline int GetSkirmishAIInfrastructurePriority(
	int normalPriority, bool commandCenter, bool missingPower,
	bool advancedTechnology, bool renewableIncome)
{
	if (commandCenter)
		return 1200;
	if (missingPower)
		return 1100;
	if (advancedTechnology && normalPriority < 1080)
		return 1080;
	if (renewableIncome && normalPriority < 1050)
		return 1050;
	return normalPriority;
}

inline int GetSkirmishAICoreRebuildDelaySeconds(
	int configuredSeconds, bool coreStructure)
{
	return coreStructure && configuredSeconds > 3 ? 3 : configuredSeconds;
}

inline bool ShouldBuildSkirmishAIPrerequisiteSupplyCenter(
	bool hasUsableSupply, bool hasOwnedSupplyCenter, bool hasQueuedSupplyCenter)
{
	return !hasUsableSupply && !hasOwnedSupplyCenter && !hasQueuedSupplyCenter;
}

inline bool ShouldKeepSkirmishAISuperweaponConstructionPending(
	bool exists, bool owned, bool superweapon, bool isRebuildHole,
	bool effectivelyDead, bool destroyed, bool sold,
	bool underConstruction, bool reconstructing)
{
	return exists && owned && superweapon && !isRebuildHole &&
		!effectivelyDead && !destroyed && !sold &&
		(underConstruction || reconstructing);
}

inline bool ShouldContinueSkirmishAIStrategyAfterRecovery(
	bool recoveryImpossible, bool productionBehavior)
{
	return !recoveryImpossible || productionBehavior;
}

inline bool DoesSkirmishAIDependentStructureSatisfyPrerequisiteDemand(
	bool exists, bool owned, bool isRebuildHole, bool effectivelyDead,
	bool destroyed, bool sold, bool underConstruction, bool reconstructing)
{
	return exists && owned && !isRebuildHole && !effectivelyDead &&
		!destroyed && !sold && !underConstruction && !reconstructing;
}

inline bool ShouldInspectSkirmishAIPrerequisiteAlternative(
	bool prerequisiteExists, bool prerequisiteSatisfied)
{
	return prerequisiteExists && !prerequisiteSatisfied;
}

inline bool ShouldUseSkirmishAIStrategicPowerSource(
	bool productionBehavior, bool fortifyMode, bool strategicPower,
	bool attemptPending, bool exactReadyCompatibleSource)
{
	if (!productionBehavior || !fortifyMode || !strategicPower)
		return true;
	return attemptPending && exactReadyCompatibleSource;
}

inline int GetSkirmishAIStructurePriority(
	bool scriptedPriority, bool commandCenter, bool requiredPower,
	bool cashGenerator, bool usableSupplyCenter, bool productionFacility,
	bool baseDefense, bool fortifyMode, bool admittedSuperweapon)
{
	if (scriptedPriority)
		return 1000;
	if (commandCenter)
		return 900;
	if (requiredPower)
		return 850;
	if (cashGenerator)
		return 800;
	if (usableSupplyCenter)
		return 775;
	if (productionFacility)
		return 700;
	if (baseDefense)
		return fortifyMode ? 675 : 550;
	if (admittedSuperweapon)
		return 625;
	return 100;
}

inline bool IsSkirmishAIAffordable(int resources, int minimumCost, int reserve)
{
	if (minimumCost < 0)
		minimumCost = 0;
	if (reserve < 0)
		reserve = 0;
	return (double)resources >= (double)minimumCost + (double)reserve;
}

inline bool ShouldRetrySkirmishAIReserve(
	bool criticalRebuildCanStart, bool rebuildReserveApplied, bool anyCandidatePreservesReserve)
{
	return rebuildReserveApplied && !criticalRebuildCanStart && !anyCandidatePreservesReserve;
}

inline bool IsSkirmishAICriticalRebuildStartable(
	bool hasDozer, bool canMake, bool hasAI, bool rebuildReady, bool clearOfEnemies)
{
	return hasDozer && canMake && hasAI && rebuildReady && clearOfEnemies;
}

inline bool ShouldSkirmishAIConsiderRebuild(
	bool isAutomatic, bool isPriority, bool isPower, bool isUnderpowered)
{
	return isAutomatic || isPriority || (isPower && isUnderpowered);
}

inline int AddSkirmishAIFrameValue(int total, int frames)
{
	if (frames <= 0)
		return total;
	if (total > 2147483647 - frames)
		return 2147483647;
	return total + frames;
}

inline int GetSkirmishAIProductionEntryWaitFrames(
	int buildFrames, float percentComplete, bool firstEntry, int /*productionQuantityRemaining*/ = 1)
{
	if (buildFrames <= 0)
		return 0;
	if (!firstEntry)
		return buildFrames;
	if (percentComplete < 0.0f)
		percentComplete = 0.0f;
	if (percentComplete > 100.0f)
		percentComplete = 100.0f;
	return (int)((double)buildFrames * (100.0 - (double)percentComplete) / 100.0);
}

inline int GetSkirmishAIUnitsRemainingAfterProductionEntry(
	int unitsRemaining, int productionQuantity)
{
	if (unitsRemaining <= 0)
		return 0;
	if (productionQuantity < 1)
		productionQuantity = 1;
	unitsRemaining -= productionQuantity;
	return unitsRemaining > 0 ? unitsRemaining : 0;
}

inline int GetSkirmishAILeastLoadedFactoryIndex(
	const int *projectedLoads, const int *compatibleFactories, int factoryCount)
{
	int selected = -1;
	for (int i = 0; i < factoryCount; ++i)
	{
		if (!compatibleFactories[i])
			continue;
		if (selected < 0 || projectedLoads[i] < projectedLoads[selected])
			selected = i;
	}
	return selected;
}

inline bool IsSkirmishAIGroundRouteTarget(
	bool isStructure, bool isAircraft, bool isVehicle, bool isInfantry)
{
	return !isStructure && !isAircraft && (isVehicle || isInfantry);
}

inline int GetSkirmishAICounterFitScore(
	int enemyAircraftValue,
	int enemyVehicleValue,
	int enemyInfantryValue,
	int candidatePlannedValue,
	int candidateAntiAircraftValue,
	int candidateAntiVehicleValue,
	int candidateAntiInfantryValue)
{
	if (enemyAircraftValue < 0)
		enemyAircraftValue = 0;
	if (enemyVehicleValue < 0)
		enemyVehicleValue = 0;
	if (enemyInfantryValue < 0)
		enemyInfantryValue = 0;
	double enemyTotal = (double)enemyAircraftValue + enemyVehicleValue + enemyInfantryValue;
	if (enemyTotal <= 0.0 || candidatePlannedValue <= 0)
		return 0;
	double matchedValue = 0.0;
	double coverage = (double)candidateAntiAircraftValue / (double)candidatePlannedValue;
	if (coverage > 1.0)
		coverage = 1.0;
	if (coverage > 0.0)
		matchedValue += (double)enemyAircraftValue * coverage;
	coverage = (double)candidateAntiVehicleValue / (double)candidatePlannedValue;
	if (coverage > 1.0)
		coverage = 1.0;
	if (coverage > 0.0)
		matchedValue += (double)enemyVehicleValue * coverage;
	coverage = (double)candidateAntiInfantryValue / (double)candidatePlannedValue;
	if (coverage > 1.0)
		coverage = 1.0;
	if (coverage > 0.0)
		matchedValue += (double)enemyInfantryValue * coverage;
	return ClampSkirmishAIDecisionValue((int)(300.0 * matchedValue / enemyTotal + 0.5), 0, 300);
}

inline int GetSkirmishAIEconomyScore(
	int resources, int minimumCost, int plannedCost, int reserve)
{
	if (IsSkirmishAIAffordable(resources, plannedCost, reserve))
		return 100;
	if (IsSkirmishAIAffordable(resources, minimumCost, reserve))
		return -150;
	return -350;
}

inline int GetSkirmishAIFactoryWaitScore(int waitFrames, int logicFramesPerSecond)
{
	if (waitFrames <= 0 || logicFramesPerSecond <= 0)
		return 0;
	int maximumFrames = 30 * logicFramesPerSecond;
	if (waitFrames >= maximumFrames)
		return -250;
	return -(250 * waitFrames / maximumFrames);
}

inline int GetSkirmishAIRouteScore(SkirmishAIRouteClass routeClass)
{
	switch (routeClass)
	{
		case SKIRMISH_AI_ROUTE_GROUND_REACHABLE:
			return 50;
		case SKIRMISH_AI_ROUTE_MIXED_UNREACHABLE:
			return -125;
		case SKIRMISH_AI_ROUTE_GROUND_UNREACHABLE:
			return -250;
		default:
			return 0;
	}
}

inline int GetSkirmishAIFeedbackScore(int count, int scorePerEvent)
{
	return ClampSkirmishAIDecisionValue(count, 0, 3) * scorePerEvent;
}

inline int GetSkirmishAIContextInfluencePercent(SkirmishAIDecisionDifficulty difficulty)
{
	if (difficulty == SKIRMISH_AI_DIFFICULTY_EASY)
		return 25;
	if (difficulty == SKIRMISH_AI_DIFFICULTY_NORMAL)
		return 50;
	return 100;
}

inline __int64 GetSkirmishAIFinalScore(int configuredPriority, int contextScore, int contextPercent)
{
	return (__int64)configuredPriority * 1000 +
		(__int64)contextScore * contextPercent / 100;
}

inline SkirmishAITeamScoreResult ScoreSkirmishAITeam(
	const SkirmishAITeamScoreInput &input, bool allowExpandedCounterFit)
{
	SkirmishAITeamScoreResult result;
	result.counterFitScore = ClampSkirmishAIDecisionValue(
		input.counterFitScore, 0, allowExpandedCounterFit ? 500 : 300);
	result.economyScore = GetSkirmishAIEconomyScore(
		input.resources, input.minimumCost, input.plannedCost, input.reserve);
	result.factoryWaitScore = GetSkirmishAIFactoryWaitScore(
		input.factoryWaitFrames, input.logicFramesPerSecond);
	result.routeScore = GetSkirmishAIRouteScore(input.routeClass);
	result.lossScore = GetSkirmishAIFeedbackScore(input.recentLossCount, -75);
	result.pathFailureScore = GetSkirmishAIFeedbackScore(input.recentPathFailureCount, -100);
	result.rawContextScore = ClampSkirmishAIDecisionValue(
		result.counterFitScore + result.economyScore + result.factoryWaitScore + result.routeScore +
		result.lossScore + result.pathFailureScore,
		-1000,
		1000);
	result.finalScore = GetSkirmishAIFinalScore(
		input.configuredPriority,
		result.rawContextScore,
		GetSkirmishAIContextInfluencePercent(input.difficulty));
	return result;
}

inline SkirmishAITeamScoreResult ScoreSkirmishAITeam(
	const SkirmishAITeamScoreInput &input)
{
	return ScoreSkirmishAITeam(input, false);
}

inline int GetSkirmishAIReinforcementRoundRobinPass(
	unsigned int candidateID, unsigned int cursorID)
{
	if (candidateID > cursorID)
		return 0;
	if (candidateID < cursorID)
		return 1;
	return 2;
}

inline unsigned int AdvanceSkirmishAIRoundRobinCursor(
	unsigned int cursorID, unsigned int selectedID, bool selectionSucceeded)
{
	return selectionSucceeded ? selectedID : cursorID;
}

inline bool IsSkirmishAITeamScoreTie(__int64 firstScore, __int64 secondScore)
{
	return firstScore == secondScore;
}

inline int GetSkirmishAITieSelectionIndex(int tieCount, int seededRandomIndex)
{
	if (tieCount <= 1)
		return 0;
	return ClampSkirmishAIDecisionValue(seededRandomIndex, 0, tieCount - 1);
}

template <typename PlanType>
inline PlanType *GetSkirmishAutomaticConstructionPlan(PlanType *currentPlan, PlanType * /*previousPlan*/)
{
	return currentPlan;
}

inline int GetSupplyDefenseMemoryFrames(int logicFramesPerSecond)
{
	return 10 * logicFramesPerSecond;
}

inline bool ShouldPreferSkirmishRetaliation(bool candidateIsSkirmishAI, bool candidateTargetsThisAI)
{
	return candidateIsSkirmishAI && candidateTargetsThisAI;
}

inline bool HasSkirmishRallyOffset(float x, float y)
{
	return x > 1.0f || x < -1.0f || y > 1.0f || y < -1.0f;
}
