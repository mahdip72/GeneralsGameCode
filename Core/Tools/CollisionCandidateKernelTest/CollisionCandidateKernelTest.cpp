/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2025 Electronic Arts Inc.
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#include "Lib/CollisionCandidateKernel.h"
#if defined(_WIN64)
#include "Lib/KernelPerformanceDiagnostics.h"
#include "Lib/KernelPerformanceReference.h"
#include "../TestSupport/NativeKernelSourceConsumerTest.h"
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#endif
#include "../TestSupport/LocalCapacityTestLane.h"

#include <limits.h>
#include <stdio.h>
#if defined(_WIN64)
#include <string.h>
#include <vector>
#endif

#if !defined(_MSC_VER) || _MSC_VER >= 1300
#include <atomic>
#include <chrono>
#include <thread>
#endif

#if defined(RTS_BUILD_CORE_EXTRAS) && \
	(!defined(_MSC_VER) || _MSC_VER >= 1300)
extern "C" void rts_job_system_set_test_fault(unsigned fault,
	unsigned occurrence);
extern "C" void rts_job_system_set_test_pause_mask(unsigned pauseMask);
extern "C" bool rts_job_system_wait_for_test_pause(unsigned pausePoint,
	unsigned timeoutMilliseconds);
extern "C" void rts_job_system_release_test_pause(unsigned pausePoint);
extern "C" void rts_collision_candidate_set_test_allocation_failure(
	unsigned occurrence);
#endif

namespace
{
int failures = 0;

enum
{
	PARITY_INPUT_COUNT = 512,
	PARITY_UNIQUE_COUNT = 300
};

void expect(bool condition, const char *message)
{
	if (condition)
		return;
	printf("FAIL: %s\n", message);
	++failures;
}

void setInput(rts::CollisionCandidateInput &input, unsigned firstID,
	unsigned secondID, unsigned discoveryOrder)
{
	input.firstID = firstID;
	input.secondID = secondID;
	input.firstGeneration = firstID == 0 ? 0 : 1;
	input.secondGeneration = secondID == 0 ? 0 : 2;
	input.discoveryOrder = discoveryOrder;
}

void setSentinel(rts::CollisionCandidate *output, unsigned count)
{
	for (unsigned index = 0; index != count; ++index)
	{
		output[index].key.lowID = 0x12345678u;
		output[index].key.highID = 0x9abcdef0u;
		output[index].firstID = 0x13579bdfu;
		output[index].secondID = 0x2468ace0u;
		output[index].firstGeneration = 0x10203040u;
		output[index].secondGeneration = 0x50607080u;
		output[index].discoveryOrder = UINT_MAX;
	}
}

bool isSentinel(const rts::CollisionCandidate &candidate)
{
	return candidate.key.lowID == 0x12345678u &&
		candidate.key.highID == 0x9abcdef0u &&
		candidate.firstID == 0x13579bdfu &&
		candidate.secondID == 0x2468ace0u &&
		candidate.firstGeneration == 0x10203040u &&
		candidate.secondGeneration == 0x50607080u &&
		candidate.discoveryOrder == UINT_MAX;
}

bool sameCandidates(const rts::CollisionCandidate *left,
	const rts::CollisionCandidate *right, unsigned count)
{
	for (unsigned index = 0; index != count; ++index)
	{
		if (left[index].key.lowID != right[index].key.lowID ||
			left[index].key.highID != right[index].key.highID ||
			left[index].firstID != right[index].firstID ||
			left[index].secondID != right[index].secondID ||
			left[index].firstGeneration != right[index].firstGeneration ||
			left[index].secondGeneration != right[index].secondGeneration ||
			left[index].discoveryOrder != right[index].discoveryOrder)
			return false;
	}
	return true;
}

void makeParityInputs(rts::CollisionCandidateInput *inputs)
{
	for (unsigned index = 0; index != PARITY_INPUT_COUNT; ++index)
	{
		const unsigned pairIndex = index % PARITY_UNIQUE_COUNT;
		const unsigned firstID = pairIndex + 1;
		const unsigned secondID = pairIndex + 1001;
		if (index < PARITY_UNIQUE_COUNT)
			setInput(inputs[index], firstID, secondID, index);
		else
			setInput(inputs[index], secondID, firstID, index);
	}
}

bool startJobSystem(unsigned workerCount)
{
	rts::JobSystem &jobs = rts::JobSystem::instance();
	jobs.shutdown();
	rts::JobSystemConfig config;
	config.workerCount = workerCount;
	config.queueCapacity = 128;
	config.scratchBytesPerWorker = 4096;
	config.pinWorkers = false;
	if (!jobs.start(config))
	{
		expect(false, "job system starts for collision candidate test");
		return false;
	}
	if (!jobs.registerCurrentThread(rts::JOB_OWNER_GAME))
	{
		expect(false, "collision candidate test registers the game owner");
		jobs.shutdown();
		return false;
	}
	return true;
}

void stopJobSystem()
{
	rts::JobSystem &jobs = rts::JobSystem::instance();
	jobs.shutdown();
	expect(jobs.unregisterCurrentThread(rts::JOB_OWNER_GAME),
		"collision candidate test unregisters the game owner");
}

void testUnsignedKey()
{
	rts::CollisionCandidateKey forward;
	rts::CollisionCandidateKey reverse;
	expect(rts::MakeCollisionCandidateKey(UINT_MAX, 40000u, forward),
		"large unsigned IDs normalize");
	expect(rts::MakeCollisionCandidateKey(40000u, UINT_MAX, reverse),
		"reversed large unsigned IDs normalize");
	expect(forward.lowID == 40000u && forward.highID == UINT_MAX,
		"large key is ordered without a signed comparison");
	expect(forward.lowID == reverse.lowID &&
		forward.highID == reverse.highID,
		"pair orientation does not change the normalized key");
	expect(rts::HashCollisionCandidateKey(forward) ==
		rts::HashCollisionCandidateKey(reverse),
		"normalized pair orientations hash identically");
	expect(!rts::MakeCollisionCandidateKey(0, 4, forward),
		"invalid zero ID is rejected");
	expect(!rts::MakeCollisionCandidateKey(4, 4, forward),
		"self pair is rejected");
}

void testAdmissionSamplesWholeEncounterSpan()
{
	rts::CollisionAdmissionSampler useful;
	for (unsigned usefulIndex = 1; usefulIndex <= 512; ++usefulIndex)
		useful.observe(usefulIndex);
	expect(useful.encounterCount() == 512 &&
		useful.sampleCount() == rts::COLLISION_ADMISSION_SAMPLE_CAPACITY &&
		useful.hasUsefulSpread(),
		"distributed admission sample accepts unique work across the span");

	rts::CollisionAdmissionSampler duplicateTail;
	for (unsigned prefixIndex = 1;
		prefixIndex <= rts::COLLISION_ADMISSION_SAMPLE_CAPACITY; ++prefixIndex)
		duplicateTail.observe(prefixIndex);
	for (unsigned tailIndex = 0; tailIndex != 4096; ++tailIndex)
		duplicateTail.observe(7);
	expect(duplicateTail.encounterCount() == 4160 &&
		!duplicateTail.hasUsefulSpread(),
		"duplicate-heavy later cells cannot hide behind a unique 64-item prefix");
}

void testOrderAndDedup()
{
	rts::CollisionCandidateInput inputs[6];
	setInput(inputs[0], 9, 2, 0);
	setInput(inputs[1], 2, 9, 1);
	setInput(inputs[2], UINT_MAX, 40000u, 2);
	setInput(inputs[3], 7, 4, 3);
	setInput(inputs[4], 5, 5, 4);
	setInput(inputs[5], 0, 8, 5);
	rts::CollisionCandidate output[6];
	rts::CollisionCandidate scratch[6];
	rts::CollisionCandidateOptions options;
	unsigned outputCount = 99;
	rts::CollisionCandidateResult result = rts::PrepareCollisionCandidates(
		inputs, 6, output, 6, scratch, 6, options, &outputCount);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL,
		"small preparation uses the serial pure kernel");
	expect(outputCount == 3, "invalid and duplicate pairs are removed");
	expect(output[0].firstID == 7 && output[0].secondID == 4 &&
		output[0].discoveryOrder == 3,
		"legacy-compatible output begins with latest unique discovery");
	expect(output[1].key.lowID == 40000u &&
		output[1].key.highID == UINT_MAX,
		"large unsigned pair survives sort and dedup");
	expect(output[2].firstID == 9 && output[2].secondID == 2 &&
		output[2].discoveryOrder == 0,
		"dedup keeps first-discovery callback orientation");

	options.order = rts::COLLISION_CANDIDATE_CANONICAL_KEY;
	outputCount = 99;
	result = rts::PrepareCollisionCandidates(inputs, 6, output, 6, scratch,
		6, options, &outputCount);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL && outputCount == 3,
		"canonical preparation succeeds");
	expect(output[0].key.lowID == 2 && output[0].key.highID == 9 &&
		output[1].key.lowID == 4 && output[1].key.highID == 7 &&
		output[2].key.lowID == 40000u &&
		output[2].key.highID == UINT_MAX,
		"canonical output is lexicographically ordered");
}

void testTransactionalFailure()
{
	rts::CollisionCandidateInput input;
	setInput(input, 1, 2, 0);
	rts::CollisionCandidate output;
	output.key.lowID = 123;
	output.key.highID = 456;
	unsigned outputCount = 77;
	rts::CollisionCandidateOptions options;
	const rts::CollisionCandidateResult result =
		rts::PrepareCollisionCandidates(&input, 1, &output, 1, &output, 1,
			options, &outputCount);
	expect(result == rts::COLLISION_CANDIDATE_INVALID_INPUT,
		"overlapping output and scratch are rejected");
	expect(output.key.lowID == 123 && output.key.highID == 456 &&
		outputCount == 77,
		"failed preparation leaves publication untouched");
}

void makePartitionOwner(rts::PartitionCollisionObjectSnapshot &owner);

void expectGenericOverlapRejected(
	const rts::CollisionCandidateInput *inputs,
	rts::CollisionCandidate *output, rts::CollisionCandidate *scratch,
	bool parallel, const char *message)
{
	rts::CollisionCandidateOptions options;
	options.parallel = parallel;
	options.minimumGrain = 32;
	output[0].key.lowID = 0x12345678u;
	output[0].key.highID = 0x9abcdef0u;
	unsigned outputCount = 73;
	const rts::CollisionCandidateResult result =
		rts::PrepareCollisionCandidates(inputs, PARITY_INPUT_COUNT, output,
			PARITY_INPUT_COUNT, scratch, PARITY_INPUT_COUNT, options,
			&outputCount);
	expect(result == rts::COLLISION_CANDIDATE_INVALID_INPUT &&
		outputCount == 73 && output[0].key.lowID == 0x12345678u &&
		output[0].key.highID == 0x9abcdef0u, message);
}

void expectPartitionOverlapRejected(
	const rts::PartitionCollisionObjectSnapshot &owner,
	const rts::PartitionCollisionCellSnapshot *cells,
	const rts::PartitionCollisionOccupantSnapshot *occupants,
	rts::CollisionCandidate *output, rts::CollisionCandidate *scratch,
	bool parallel, const char *message)
{
	rts::CollisionCandidateOptions options;
	options.parallel = parallel;
	options.minimumGrain = 32;
	output[0].key.lowID = 0x23456789u;
	output[0].key.highID = 0xabcdef01u;
	unsigned outputCount = 74;
	const rts::CollisionCandidateResult result =
		rts::PreparePartitionCollisionCandidates(owner, cells, 1, occupants,
			PARITY_INPUT_COUNT, output, PARITY_INPUT_COUNT, scratch,
			PARITY_INPUT_COUNT, options, &outputCount);
	expect(result == rts::COLLISION_CANDIDATE_INVALID_INPUT &&
		outputCount == 74 && output[0].key.lowID == 0x23456789u &&
		output[0].key.highID == 0xabcdef01u, message);
}

void testPartialOverlapRejectedInSerialAndParallelModes()
{
	union GenericInputCandidateStorage
	{
		rts::CollisionCandidateInput inputs[PARITY_INPUT_COUNT];
		rts::CollisionCandidate candidates[PARITY_INPUT_COUNT + 1];
	};
	union PartitionInputCandidateStorage
	{
		rts::PartitionCollisionOccupantSnapshot occupants[PARITY_INPUT_COUNT];
		rts::CollisionCandidate candidates[PARITY_INPUT_COUNT + 1];
	};
	union PartitionCellCandidateStorage
	{
		rts::PartitionCollisionCellSnapshot cells[2];
		rts::CollisionCandidate candidates[PARITY_INPUT_COUNT];
	};
	union PartitionCellOccupantStorage
	{
		rts::PartitionCollisionCellSnapshot cells[2];
		rts::PartitionCollisionOccupantSnapshot occupants[PARITY_INPUT_COUNT];
	};
	static GenericInputCandidateStorage genericInputStorage;
	static PartitionInputCandidateStorage partitionInputStorage;
	static PartitionCellCandidateStorage partitionCellStorage;
	static PartitionCellOccupantStorage partitionInputsStorage;
	static rts::CollisionCandidateInput genericInputs[PARITY_INPUT_COUNT];
	static rts::PartitionCollisionOccupantSnapshot
		partitionOccupants[PARITY_INPUT_COUNT];
	static rts::CollisionCandidate output[PARITY_INPUT_COUNT];
	static rts::CollisionCandidate scratch[PARITY_INPUT_COUNT];
	static rts::CollisionCandidate shared[PARITY_INPUT_COUNT + 1];

	makeParityInputs(genericInputs);
	makeParityInputs(genericInputStorage.inputs);
	for (unsigned index = 0; index != PARITY_INPUT_COUNT; ++index)
	{
		partitionOccupants[index].objectID = index + 20;
		partitionOccupants[index].generation = index + 2;
		partitionInputStorage.occupants[index] = partitionOccupants[index];
	}
	rts::PartitionCollisionCellSnapshot cell;
	cell.occupantBegin = 0;
	cell.occupantCount = PARITY_INPUT_COUNT;
	cell.discoveryBase = 0;
	rts::PartitionCollisionObjectSnapshot owner;
	makePartitionOwner(owner);

	for (unsigned mode = 0; mode != 2; ++mode)
	{
		const bool parallel = mode != 0;
		expectGenericOverlapRejected(genericInputStorage.inputs,
			genericInputStorage.candidates + 1, scratch, parallel,
			"generic input/output partial overlap is rejected transactionally");
		expectGenericOverlapRejected(genericInputStorage.inputs, output,
			genericInputStorage.candidates + 1, parallel,
			"generic input/scratch partial overlap is rejected transactionally");
		expectGenericOverlapRejected(genericInputs, shared, shared + 1,
			parallel,
			"generic output/scratch partial overlap is rejected transactionally");

		partitionInputsStorage.cells[1] = cell;
		expectPartitionOverlapRejected(owner, partitionInputsStorage.cells + 1,
			partitionInputsStorage.occupants, output, scratch, parallel,
			"partition cell/occupant partial overlap is rejected transactionally");
		partitionCellStorage.cells[1] = cell;
		expectPartitionOverlapRejected(owner, partitionCellStorage.cells + 1,
			partitionOccupants, partitionCellStorage.candidates, scratch,
			parallel,
			"partition cell/output partial overlap is rejected transactionally");
		partitionCellStorage.cells[1] = cell;
		expectPartitionOverlapRejected(owner, partitionCellStorage.cells + 1,
			partitionOccupants, output, partitionCellStorage.candidates,
			parallel,
			"partition cell/scratch partial overlap is rejected transactionally");
		expectPartitionOverlapRejected(owner, &cell,
			partitionInputStorage.occupants,
			partitionInputStorage.candidates + 1, scratch, parallel,
			"partition occupant/output partial overlap is rejected transactionally");
		expectPartitionOverlapRejected(owner, &cell,
			partitionInputStorage.occupants, output,
			partitionInputStorage.candidates + 1, parallel,
			"partition occupant/scratch partial overlap is rejected transactionally");
		expectPartitionOverlapRejected(owner, &cell, partitionOccupants,
			shared, shared + 1, parallel,
			"partition output/scratch partial overlap is rejected transactionally");
	}
}

void testEmptyInputAcceptsNullAndAliasedBuffers()
{
	rts::CollisionCandidateOptions options;
	unsigned outputCount = 17;
	rts::CollisionCandidateResult result = rts::PrepareCollisionCandidates(
		0, 0, 0, 0, 0, 0, options, &outputCount);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL && outputCount == 0,
		"empty generic input accepts null aliased buffers transactionally");

	rts::CollisionCandidate shared;
	outputCount = 18;
	result = rts::PrepareCollisionCandidates(0, 0, &shared, 0, &shared, 0,
		options, &outputCount);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL && outputCount == 0,
		"empty generic input permits an unused non-null output/scratch alias");

	rts::PartitionCollisionObjectSnapshot owner;
	makePartitionOwner(owner);
	outputCount = 19;
	result = rts::PreparePartitionCollisionCandidates(owner, 0, 0, 0, 0,
		0, 0, 0, 0, options, &outputCount);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL && outputCount == 0,
		"empty partition input accepts null aliased buffers transactionally");

	outputCount = 20;
	result = rts::PreparePartitionCollisionCandidates(owner, 0, 0, 0, 0,
		&shared, 0, &shared, 0, options, &outputCount);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL && outputCount == 0,
		"empty partition input permits an unused non-null output/scratch alias");
}

void testColdParallelRequestDoesNotStartWorkers()
{
	rts::JobSystem &jobs = rts::JobSystem::instance();
	jobs.shutdown();
	rts::CollisionCandidateInput inputs[PARITY_INPUT_COUNT];
	rts::CollisionCandidate output[PARITY_INPUT_COUNT];
	rts::CollisionCandidate scratch[PARITY_INPUT_COUNT];
	makeParityInputs(inputs);
	setSentinel(output, PARITY_INPUT_COUNT);
	rts::CollisionCandidateOptions options;
	options.parallel = true;
	options.minimumGrain = 64;
	unsigned outputCount = 77;
	const rts::CollisionCandidateResult result =
		rts::PrepareCollisionCandidates(inputs, PARITY_INPUT_COUNT, output,
			PARITY_INPUT_COUNT, scratch, PARITY_INPUT_COUNT, options,
			&outputCount);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL_FALLBACK,
		"cold parallel request returns an explicit serial fallback");
	expect(!jobs.isRunning(),
		"collision candidate kernel never starts engine workers lazily");
	expect(outputCount == 77 && isSentinel(output[0]),
		"cold fallback leaves publication untouched");
}

void testOneWorkerFallbackAndCancellation()
{
	if (!startJobSystem(1))
		return;
	rts::JobSystem &jobs = rts::JobSystem::instance();
	expect(jobs.workerCount() == 1,
		"one-worker collision fixture owns exactly one worker lane");
	rts::CollisionCandidateInput inputs[PARITY_INPUT_COUNT];
	rts::CollisionCandidate output[PARITY_INPUT_COUNT];
	rts::CollisionCandidate scratch[PARITY_INPUT_COUNT];
	makeParityInputs(inputs);
	setSentinel(output, PARITY_INPUT_COUNT);
	rts::CollisionCandidateOptions options;
	options.parallel = true;
	options.minimumGrain = 64;
	unsigned outputCount = 91;
	rts::CollisionCandidateMetrics metrics;
	rts::CollisionCandidateResult result = rts::PrepareCollisionCandidates(
		inputs, PARITY_INPUT_COUNT, output, PARITY_INPUT_COUNT, scratch,
		PARITY_INPUT_COUNT, options, &outputCount, &metrics);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL_FALLBACK,
		"one-worker parallel request returns the expected serial fallback");
	expect(metrics.submittedJobs == 0 && metrics.completedJobs == 0 &&
		metrics.serialFallbacks == 1,
		"one-worker fallback records no false parallel work");
	expect(outputCount == 91 && isSentinel(output[0]),
		"one-worker fallback leaves publication untouched");

	rts::JobGroup cancellation = jobs.createGroup();
	expect(cancellation.isValid() && jobs.cancel(cancellation),
		"cancellation fixture creates a cancelled group");
	options.cancellationGroup = &cancellation;
	outputCount = 92;
	result = rts::PrepareCollisionCandidates(inputs, PARITY_INPUT_COUNT,
		output, PARITY_INPUT_COUNT, scratch, PARITY_INPUT_COUNT, options,
		&outputCount);
	expect(result == rts::COLLISION_CANDIDATE_CANCELLED,
		"cancelled collision candidate request is reported");
	expect(outputCount == 92 && isSentinel(output[0]),
		"cancellation leaves publication untouched");
	stopJobSystem();
}


struct GenerationState
{
	unsigned ids[8];
	unsigned generations[8];
	bool alive[8];
	unsigned count;
};

bool resolveGeneration(unsigned objectID, unsigned generation, void *context)
{
	GenerationState *state = static_cast<GenerationState *>(context);
	for (unsigned index = 0; index != state->count; ++index)
	{
		if (state->ids[index] == objectID)
			return state->alive[index] &&
				state->generations[index] == generation;
	}
	return false;
}

void makePartitionOwner(rts::PartitionCollisionObjectSnapshot &owner)
{
	owner.objectID = 10;
	owner.generation = 7;
	owner.dirtyOrder = 3;
	owner.positionX = 12.0f;
	owner.positionY = 15.0f;
	owner.positionZ = 2.0f;
	owner.orientation = 0.5f;
	owner.majorRadius = 8.0f;
	owner.minorRadius = 4.0f;
	owner.geometryType = 2;
	owner.smallGeometry = false;
}

void testPartitionOrderingGenerationAndCallbackDestruction()
{
	rts::PartitionCollisionObjectSnapshot owner;
	makePartitionOwner(owner);
	rts::PartitionCollisionCellSnapshot cells[2];
	cells[0].occupantBegin = 0;
	cells[0].occupantCount = 3;
	cells[0].discoveryBase = 0;
	cells[1].occupantBegin = 3;
	cells[1].occupantCount = 3;
	cells[1].discoveryBase = 3;
	rts::PartitionCollisionOccupantSnapshot occupants[6];
	const unsigned ids[6] = { 10, 20, 30, 20, 40, 30 };
	const unsigned generations[6] = { 7, 2, 3, 4, 5, 6 };
	for (unsigned index = 0; index != 6; ++index)
	{
		occupants[index].objectID = ids[index];
		occupants[index].generation = generations[index];
	}
	rts::CollisionCandidate output[6];
	rts::CollisionCandidate scratch[6];
	rts::CollisionCandidateOptions options;
	unsigned outputCount = 0;
	rts::CollisionCandidateMetrics metrics;
	const rts::CollisionCandidateResult result =
		rts::PreparePartitionCollisionCandidates(owner, cells, 2, occupants,
			6, output, 6, scratch, 6, options, &outputCount, &metrics);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL && outputCount == 3,
		"partition snapshot removes self pairs and cross-cell duplicates");
	expect(output[0].secondID == 40 && output[0].discoveryOrder == 4 &&
		output[1].secondID == 30 && output[1].discoveryOrder == 2 &&
		output[2].secondID == 20 && output[2].discoveryOrder == 1,
		"partition reduction preserves legacy reverse discovery order");
	expect(output[1].secondGeneration == 3 &&
		output[2].secondGeneration == 2,
		"partition dedup retains the first discovered snapshot generation");
	expect(metrics.preparedPairs == 6 && metrics.uniqueCandidates == 3,
		"partition preparation reports candidate-volume metrics");

	// Independent contact-list model: pair 10/30 exists before this owner is
	// visited, and each successful legacy encounter prepends one new contact.
	rts::CollisionCandidate expectedInserted[6];
	unsigned expectedInsertedCount = 0;
	for (unsigned expectedIndex = 0; expectedIndex != outputCount;
		++expectedIndex)
	{
		if (output[expectedIndex].secondID != 30)
			expectedInserted[expectedInsertedCount++] = output[expectedIndex];
	}
	rts::CollisionCandidate legacyInserted[6];
	unsigned legacyInsertedCount = 0;
	bool seen20 = false;
	bool seen30 = true;
	bool seen40 = false;
	for (unsigned discovery = 0; discovery != 6; ++discovery)
	{
		const unsigned otherID = ids[discovery];
		bool *seen = otherID == 20 ? &seen20 :
			(otherID == 30 ? &seen30 : (otherID == 40 ? &seen40 : 0));
		if (otherID == owner.objectID || seen == 0 || *seen)
			continue;
		*seen = true;
		rts::CollisionCandidate &inserted =
			legacyInserted[legacyInsertedCount++];
		inserted.firstID = owner.objectID;
		inserted.secondID = otherID;
		inserted.firstGeneration = owner.generation;
		inserted.secondGeneration = generations[discovery];
		inserted.discoveryOrder = discovery;
		rts::MakeCollisionCandidateKey(inserted.firstID, inserted.secondID,
			inserted.key);
	}
	for (unsigned first = 0, last = legacyInsertedCount;
		first < last && first < --last; ++first)
	{
		rts::CollisionCandidate temporary = legacyInserted[first];
		legacyInserted[first] = legacyInserted[last];
		legacyInserted[last] = temporary;
	}
	unsigned legacyDifference = 99;
	expect(rts::CollisionCandidatesEqual(expectedInserted,
		expectedInsertedCount, legacyInserted, legacyInsertedCount,
		&legacyDifference),
		"independent legacy prepend oracle preserves exact orientation/order and existing-pair filtering");

	GenerationState state;
	state.count = 4;
	state.ids[0] = 10; state.generations[0] = 7; state.alive[0] = true;
	state.ids[1] = 20; state.generations[1] = 2; state.alive[1] = true;
	state.ids[2] = 30; state.generations[2] = 3; state.alive[2] = true;
	state.ids[3] = 40; state.generations[3] = 5; state.alive[3] = true;
	unsigned staleIndex = 99;
	expect(rts::ValidateCollisionCandidateGenerations(output, outputCount,
		resolveGeneration, &state, &staleIndex),
		"owner generation validation accepts an unchanged snapshot");
	state.generations[2] = 99;
	expect(!rts::ValidateCollisionCandidateGenerations(output, outputCount,
		resolveGeneration, &state, &staleIndex) && staleIndex == 1,
		"stale generation rejects the complete publication");
	state.generations[2] = 3;

	unsigned firstDifference = 99;
	expect(rts::CollisionCandidatesEqual(output, outputCount, output,
		outputCount, &firstDifference) && firstDifference == outputCount,
		"shadow comparison accepts every field of identical output");
	rts::CollisionCandidate changed[6];
	for (unsigned changedIndex = 0; changedIndex != outputCount; ++changedIndex)
		changed[changedIndex] = output[changedIndex];
	++changed[1].secondGeneration;
	expect(!rts::CollisionCandidatesEqual(output, outputCount, changed,
		outputCount, &firstDifference) && firstDifference == 1,
		"shadow comparison rejects a differing candidate field");
	expect(!rts::CollisionCandidatesEqual(output, outputCount, output,
		outputCount - 1, &firstDifference) &&
		firstDifference == outputCount - 1,
		"shadow comparison rejects a differing candidate count");

	unsigned callbacks = 0;
	for (unsigned callbackIndex = 0; callbackIndex != outputCount; ++callbackIndex)
	{
		if (!resolveGeneration(output[callbackIndex].firstID,
				output[callbackIndex].firstGeneration, &state) ||
			!resolveGeneration(output[callbackIndex].secondID,
				output[callbackIndex].secondGeneration, &state))
			continue;
		++callbacks;
		// Mirrors the live contact-list contract: detaching during onCollide
		// invalidates every later contact containing the destroyed object.
		state.alive[0] = false;
	}
	expect(callbacks == 1,
		"callback destruction prevents later stale contact invocation");

	rts::ResetCollisionCandidateRuntimeMetrics();
	rts::RecordCollisionCandidateOwnerCommit(true, false, outputCount);
	rts::RecordCollisionCandidateOwnerCommit(false, true, 2);
	rts::RecordCollisionCandidateShadowMismatch();
	rts::CollisionCandidateMetrics parallelWork;
	parallelWork.preparedPairs = 6;
	parallelWork.uniqueCandidates = 3;
	parallelWork.submittedJobs = 4;
	parallelWork.completedJobs = 4;
	parallelWork.localSortRuns = 4;
	parallelWork.locallyUniqueCandidates = 5;
	parallelWork.ownerMergeComparisons = 12;
	parallelWork.maximumRangeInputs = 2;
	parallelWork.physicalWorkerJobs = 3;
	parallelWork.ownerHelpedJobs = 1;
	parallelWork.physicalWorkerMask = 5;
	parallelWork.distinctPhysicalWorkers = 2;
	parallelWork.physicalWorkerMaskComplete = true;
	parallelWork.peakConcurrentPhysicalWorkers = 2;
	rts::RecordCollisionCandidateAcceptedParallelWork(parallelWork);
	rts::RecordCollisionCandidateIneligibleSlice();
	rts::RecordCollisionCandidateOwnerFallback(true, true);
	const rts::CollisionCandidateRuntimeMetrics runtime =
		rts::GetCollisionCandidateRuntimeMetrics();
	expect(runtime.resetEpoch != 0 && runtime.authoritativeCommits == 1 &&
		runtime.shadowExecutions == 1 && runtime.shadowMismatches == 1 &&
		runtime.ownerFallbacks == 1 && runtime.unexpectedFallbacks == 1 &&
		runtime.ineligibleSlices == 1 && runtime.staleRejections == 1 &&
		runtime.committedCandidates == 3 &&
		runtime.shadowComparedCandidates == 2 && runtime.preparedPairs == 6 &&
		runtime.uniqueCandidates == 3 && runtime.submittedJobs == 4 &&
		runtime.completedJobs == 4 && runtime.localSortRuns == 4 &&
		runtime.locallyUniqueCandidates == 5 &&
		runtime.ownerMergeComparisons == 12 &&
		runtime.maximumRangeInputs == 2 &&
		runtime.physicalWorkerJobs == 3 && runtime.ownerHelpedJobs == 1 &&
		runtime.physicalWorkerMask == 5 &&
		runtime.distinctPhysicalWorkers == 2 &&
		runtime.maximumPeakConcurrentPhysicalWorkers == 2 &&
		runtime.physicalWorkerMaskComplete,
		"runtime metrics separate commits, shadows, failures, useful work, and jobs");
	parallelWork.distinctPhysicalWorkers = 65;
	parallelWork.physicalWorkerMaskComplete = false;
	parallelWork.peakConcurrentPhysicalWorkers = 3;
	rts::RecordCollisionCandidateParallelWork(parallelWork);
	const rts::CollisionCandidateRuntimeMetrics highCoreRuntime =
		rts::GetCollisionCandidateRuntimeMetrics();
	expect(highCoreRuntime.distinctPhysicalWorkers == 65 &&
		highCoreRuntime.maximumPeakConcurrentPhysicalWorkers == 3 &&
		!highCoreRuntime.physicalWorkerMaskComplete,
		"runtime authority retains exact high-core identity count when its mask truncates");
	rts::ResetCollisionCandidateRuntimeMetrics();
	const rts::CollisionCandidateRuntimeMetrics resetRuntime =
		rts::GetCollisionCandidateRuntimeMetrics();
	expect(resetRuntime.resetEpoch == runtime.resetEpoch + 1 &&
		resetRuntime.authoritativeCommits == 0 &&
		resetRuntime.shadowExecutions == 0 &&
		resetRuntime.shadowMismatches == 0 &&
		resetRuntime.ownerFallbacks == 0 &&
		resetRuntime.unexpectedFallbacks == 0 &&
		resetRuntime.ineligibleSlices == 0 &&
		resetRuntime.staleRejections == 0 &&
		resetRuntime.committedCandidates == 0 &&
		resetRuntime.shadowComparedCandidates == 0 &&
		resetRuntime.preparedPairs == 0 &&
		resetRuntime.uniqueCandidates == 0 &&
		resetRuntime.submittedJobs == 0 &&
		resetRuntime.completedJobs == 0 && resetRuntime.localSortRuns == 0 &&
		resetRuntime.locallyUniqueCandidates == 0 &&
		resetRuntime.ownerMergeComparisons == 0 &&
		resetRuntime.maximumRangeInputs == 0 &&
		resetRuntime.physicalWorkerJobs == 0 &&
		resetRuntime.ownerHelpedJobs == 0 &&
		resetRuntime.physicalWorkerMask == 0 &&
		resetRuntime.distinctPhysicalWorkers == 0 &&
		resetRuntime.maximumPeakConcurrentPhysicalWorkers == 0 &&
		resetRuntime.physicalWorkerMaskComplete,
		"runtime metric lifecycle reset advances its epoch and clears every collision counter");
}

#if defined(_WIN64)
struct CollisionPerformanceClock
{
	CollisionPerformanceClock() : now(100), calls(0) {}
	rts::JobMetricCounter now;
	unsigned calls;
	static rts::JobMetricCounter read(void *context)
	{
		CollisionPerformanceClock &clock =
			*static_cast<CollisionPerformanceClock *>(context);
		++clock.calls;
		return ++clock.now;
	}
};

void openAndClosePerformanceInterval(
	rts::performance::KernelPerformanceLedger &ledger,
	rts::performance::KernelPerformanceBatch batch,
	rts::performance::KernelPerformanceStage stage,
	CollisionPerformanceClock &clock)
{
	const rts::performance::KernelPerformanceInterval interval =
		ledger.beginInterval(batch, stage);
	expect(interval.valid(), "collision performance interval opens");
	++clock.now;
	expect(ledger.endInterval(interval), "collision performance interval closes");
}

void makePerformancePartition(
	rts::PartitionCollisionObjectSnapshot &owner,
	rts::PartitionCollisionCellSnapshot *cells,
	rts::PartitionCollisionOccupantSnapshot *occupants,
	unsigned occupantCount)
{
	makePartitionOwner(owner);
	const unsigned cellCount = 2;
	const unsigned perCell = occupantCount / cellCount;
	for (unsigned cell = 0; cell != cellCount; ++cell)
	{
		cells[cell].occupantBegin = cell * perCell;
		cells[cell].occupantCount = perCell;
		cells[cell].discoveryBase = cell * perCell;
	}
	for (unsigned index = 0; index != occupantCount; ++index)
	{
		occupants[index].objectID = index + 20;
		occupants[index].generation = index + 2;
	}
}

void testPerformanceTokenHandoffAndCommittedStages()
{
	enum { OCCUPANT_COUNT = 512 };
	if (!startJobSystem(4))
		return;
	rts::PartitionCollisionObjectSnapshot owner;
	rts::PartitionCollisionCellSnapshot cells[2];
	rts::PartitionCollisionOccupantSnapshot occupants[OCCUPANT_COUNT];
	rts::CollisionCandidate output[OCCUPANT_COUNT];
	rts::CollisionCandidate scratch[OCCUPANT_COUNT];
	makePerformancePartition(owner, cells, occupants, OCCUPANT_COUNT);
	CollisionPerformanceClock clock;
	rts::performance::KernelPerformanceLedger ledger;
	expect(ledger.beginRun(true, CollisionPerformanceClock::read, &clock),
		"collision performance run starts");
	const rts::performance::KernelPerformanceBatch batch = ledger.beginBatch(
		rts::performance::KERNEL_PERFORMANCE_COLLISION, 0, 42, 7);
	expect(batch.valid(), "collision performance batch carries frame and owner ordinal");
	{
		openAndClosePerformanceInterval(ledger, batch,
			rts::performance::KERNEL_PERFORMANCE_CAPTURE, clock);
		rts::CollisionCandidateOptions options;
		options.parallel = true;
		options.minimumGrain = 32;
		options.performanceLedger = &ledger;
		options.performanceBatch = batch;
		unsigned outputCount = 0;
		rts::CollisionCandidateMetrics metrics;
		const rts::CollisionCandidateResult result =
			rts::PreparePartitionCollisionCandidates(owner, cells, 2, occupants,
			OCCUPANT_COUNT, output, OCCUPANT_COUNT, scratch, OCCUPANT_COUNT,
			options, &outputCount, &metrics);
		expect(result == rts::COLLISION_CANDIDATE_PARALLEL && outputCount != 0,
			"collision performance token survives shared parallel preparation");
		openAndClosePerformanceInterval(ledger, batch,
			rts::performance::KERNEL_PERFORMANCE_VALIDATE, clock);
		openAndClosePerformanceInterval(ledger, batch,
			rts::performance::KERNEL_PERFORMANCE_COMMIT, clock);
	}
	expect(ledger.endBatch(batch,
		rts::performance::KERNEL_PERFORMANCE_COMMITTED),
		"collision performance committed batch closes after owner publication");
	const rts::performance::KernelPerformanceSnapshot snapshot = ledger.freeze();
	expect(snapshot.complete && snapshot.streamCount == 1,
		"collision performance committed run freezes completely");
	if (snapshot.streamCount == 1)
	{
		const rts::performance::KernelPerformanceStream &stream = snapshot.streams[0];
		expect(stream.kernel == rts::performance::KERNEL_PERFORMANCE_COLLISION &&
			stream.subtype == 0 && stream.firstFrame == 42 && stream.lastFrame == 42,
			"collision performance identity retains fixed kernel subtype and captured frame");
		expect(stream.attemptedBatches == 1 && stream.admittedBatches == 1 &&
			stream.committedBatches == 1 && stream.abortedBatches == 0,
			"collision performance committed disposition is authoritative only");
		for (unsigned stage = 0;
			stage != rts::performance::KERNEL_PERFORMANCE_STAGE_COUNT; ++stage)
			expect(stream.stageSamples[stage] != 0,
			"committed collision performance stage has a real sample");
		expect(stream.stageSamples[rts::performance::KERNEL_PERFORMANCE_SCHEDULE] == 1 &&
			stream.stageSamples[rts::performance::KERNEL_PERFORMANCE_WAIT] == 1,
			"shared collision kernel records one schedule and one wait interval");
	}
	stopJobSystem();
}

void testPerformanceAbortedAndDisabledPaths()
{
	enum { OCCUPANT_COUNT = 512 };
	if (!startJobSystem(4))
		return;
	rts::PartitionCollisionObjectSnapshot owner;
	rts::PartitionCollisionCellSnapshot cells[2];
	rts::PartitionCollisionOccupantSnapshot occupants[OCCUPANT_COUNT];
	rts::CollisionCandidate output[OCCUPANT_COUNT];
	rts::CollisionCandidate scratch[OCCUPANT_COUNT];
	makePerformancePartition(owner, cells, occupants, OCCUPANT_COUNT);
	CollisionPerformanceClock clock;
	rts::performance::KernelPerformanceLedger ledger;
	expect(ledger.beginRun(true, CollisionPerformanceClock::read, &clock),
		"aborted collision performance run starts");
	const rts::performance::KernelPerformanceBatch batch = ledger.beginBatch(
		rts::performance::KERNEL_PERFORMANCE_COLLISION, 0, 43, 8);
	{
		openAndClosePerformanceInterval(ledger, batch,
			rts::performance::KERNEL_PERFORMANCE_CAPTURE, clock);
		rts::CollisionCandidateOptions options;
		options.parallel = true;
		options.minimumGrain = 32;
		options.performanceLedger = &ledger;
		options.performanceBatch = batch;
		unsigned outputCount = 0;
		const rts::CollisionCandidateResult result =
			rts::PreparePartitionCollisionCandidates(owner, cells, 2, occupants,
			OCCUPANT_COUNT, output, OCCUPANT_COUNT, scratch, OCCUPANT_COUNT,
			options, &outputCount);
		expect(result == rts::COLLISION_CANDIDATE_PARALLEL,
			"aborted collision performance path admits shared work");
		openAndClosePerformanceInterval(ledger, batch,
			rts::performance::KERNEL_PERFORMANCE_VALIDATE, clock);
	}
	expect(ledger.endBatch(batch,
		rts::performance::KERNEL_PERFORMANCE_ABORTED_AFTER_ADMISSION),
		"aborted collision performance batch preserves reached overhead");
	const rts::performance::KernelPerformanceSnapshot aborted = ledger.freeze();
	expect(aborted.complete && aborted.streamCount == 1,
		"aborted collision performance run still freezes accounting");
	if (aborted.streamCount == 1)
	{
		const rts::performance::KernelPerformanceStream &stream = aborted.streams[0];
		expect(stream.abortedBatches == 1 && stream.committedBatches == 0 &&
			stream.stageSamples[rts::performance::KERNEL_PERFORMANCE_COMMIT] == 0,
			"aborted collision performance cannot invent an authoritative commit stage");
	}
	stopJobSystem();

	CollisionPerformanceClock disabledClock;
	rts::performance::KernelPerformanceLedger disabled;
	expect(disabled.beginRun(false, CollisionPerformanceClock::read,
		&disabledClock), "disabled collision performance run configures");
	const rts::performance::KernelPerformanceBatch disabledBatch =
		disabled.beginBatch(rts::performance::KERNEL_PERFORMANCE_COLLISION, 0, 44, 9);
	expect(!disabledBatch.valid(), "disabled collision performance has no timing token");
	unsigned outputCount = 0;
	rts::CollisionCandidateOptions options;
	options.parallel = false;
	options.performanceLedger = &disabled;
	options.performanceBatch = disabledBatch;
	const rts::CollisionCandidateResult result =
		rts::PreparePartitionCollisionCandidates(owner, cells, 2, occupants,
		OCCUPANT_COUNT, output, OCCUPANT_COUNT, scratch, OCCUPANT_COUNT,
		options, &outputCount);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL && outputCount != 0 &&
		disabledClock.calls == 0,
		"disabled collision telemetry leaves gameplay result intact without reading its clock");
	const rts::performance::KernelPerformanceSnapshot disabledSnapshot =
		disabled.freeze();
	expect(!disabledSnapshot.enabled && !disabledSnapshot.complete &&
		disabledSnapshot.streamCount == 0,
		"disabled collision telemetry publishes no timing evidence");
}

void testReferenceTokenHandoffFromAdmittedPartition()
{
	enum { OCCUPANT_COUNT = 512 };
	if (!startJobSystem(4))
		return;
	rts::PartitionCollisionObjectSnapshot owner;
	rts::PartitionCollisionCellSnapshot cells[2];
	rts::PartitionCollisionOccupantSnapshot occupants[OCCUPANT_COUNT];
	rts::CollisionCandidate output[OCCUPANT_COUNT];
	rts::CollisionCandidate scratch[OCCUPANT_COUNT];
	rts::CollisionCandidate referenceOutput[OCCUPANT_COUNT];
	makePerformancePartition(owner, cells, occupants, OCCUPANT_COUNT);
	CollisionPerformanceClock timingClock;
	CollisionPerformanceClock referenceClock;
	rts::performance::KernelPerformanceLedger timing;
	rts::performance::KernelPerformanceReferenceLedger reference;
	expect(timing.beginRun(true, CollisionPerformanceClock::read, &timingClock),
		"reference collision timing run starts");
	expect(reference.beginRun(
		rts::performance::KERNEL_REFERENCE_THROUGHPUT_BINDING,
		CollisionPerformanceClock::read, &referenceClock),
		"reference collision throughput run starts");
	const rts::performance::KernelPerformanceBatch timingBatch =
		timing.beginBatch(rts::performance::KERNEL_PERFORMANCE_COLLISION, 0, 45, 0);
	expect(timingBatch.valid(),
		"reference collision timing batch accepts zero-based owner ordinal");
	rts::performance::KernelPerformanceReferenceBatch referenceBatch;
	rts::PartitionCollisionReferenceInput referenceInput;
	rts::PartitionCollisionReferenceOutput referenceProductionOutput;
	rts::CollisionCandidateReferenceBatchTransport referenceTransport;
	unsigned outputCount = 0;
	rts::CollisionCandidateMetrics metrics;
	{
		rts::CollisionCandidateOptions options;
		options.parallel = true;
		options.minimumGrain = 32;
		options.performanceLedger = &timing;
		options.performanceBatch = timingBatch;
		options.performanceReferenceLedger = &reference;
		options.performanceReferenceBatch = &referenceBatch;
		options.performanceReferenceOutput = referenceOutput;
		options.performanceReferenceOutputCapacity = OCCUPANT_COUNT;
		const rts::CollisionCandidateResult result =
			rts::PreparePartitionCollisionCandidates(owner, cells, 2, occupants,
			OCCUPANT_COUNT, output, OCCUPANT_COUNT, scratch, OCCUPANT_COUNT,
			options, &outputCount, &metrics);
		expect(result == rts::COLLISION_CANDIDATE_PARALLEL && outputCount != 0,
			"reference collision transport reaches a real admitted partition kernel");
	}
	// Treat the completed owner snapshot as the fixture's live-validation
	// boundary; no reference failure may alter authoritative output.
	referenceInput.owner = owner;
	referenceInput.cells = cells;
	referenceInput.cellCount = 2;
	referenceInput.occupants = occupants;
	referenceInput.occupantCount = OCCUPANT_COUNT;
	referenceInput.order = rts::COLLISION_CANDIDATE_REVERSE_DISCOVERY;
	referenceProductionOutput.candidates = output;
	referenceProductionOutput.scratch = 0;
	referenceProductionOutput.count = outputCount;
	referenceProductionOutput.capacity = OCCUPANT_COUNT;
	referenceTransport.referenceLedger = &reference;
	referenceTransport.referenceBatch = &referenceBatch;
	referenceTransport.writeInput =
		rts::WritePartitionCollisionReferenceInput;
	referenceTransport.immutableInput = &referenceInput;
	referenceTransport.writeOutput =
		rts::WritePartitionCollisionReferenceOutput;
	referenceTransport.productionOutput = &referenceProductionOutput;
	referenceTransport.operationCount = metrics.preparedPairs;
	referenceTransport.fieldSchema =
		rts::COLLISION_CANDIDATE_REFERENCE_FIELD_SCHEMA;
	expect(rts::ObserveCollisionCandidateReferenceBatch(
		&timing, &timingBatch, &referenceTransport),
		"reference observer accepts the validated shared collision output");
	expect(referenceBatch.valid(),
		"admitted partition kernel emits one canonical reference token");
	if (referenceBatch.valid())
	{
		expect(reference.finishBatch(referenceBatch, true),
			"canonical collision reference token closes after owner publication");
		const rts::performance::KernelPerformanceReferenceSnapshot snapshot =
			reference.freeze();
		expect(snapshot.complete && snapshot.streamCount == 1,
			"canonical collision reference run freezes completely");
		if (snapshot.streamCount == 1)
		{
			const rts::performance::KernelPerformanceReferenceStream &stream =
				snapshot.streams[0];
			expect(stream.kernel == rts::performance::KERNEL_PERFORMANCE_COLLISION &&
				stream.subtype == 0 && stream.firstFrame == 45 &&
				stream.lastFrame == 45,
				"canonical collision reference preserves timing identity");
			expect(stream.validatedBatchCount == 1 &&
				stream.committedBatchCount == 1 &&
				stream.validatedOperationCount == OCCUPANT_COUNT &&
				stream.committedOperationCount == OCCUPANT_COUNT &&
				stream.serialSampleCount == 0,
				"throughput reference records occupant operations without serial work");
		}
	}
	stopJobSystem();
}

void testReferenceSerialOracleUsesDetachedPartitionStorage()
{
	enum { OCCUPANT_COUNT = 512 };
	if (!startJobSystem(4))
		return;
	rts::PartitionCollisionObjectSnapshot owner;
	rts::PartitionCollisionCellSnapshot cells[2];
	rts::PartitionCollisionOccupantSnapshot occupants[OCCUPANT_COUNT];
	rts::CollisionCandidate output[OCCUPANT_COUNT];
	rts::CollisionCandidate scratch[OCCUPANT_COUNT];
	rts::CollisionCandidate referenceOutput[OCCUPANT_COUNT];
	rts::CollisionCandidate referenceScratch[OCCUPANT_COUNT];
	makePerformancePartition(owner, cells, occupants, OCCUPANT_COUNT);
	CollisionPerformanceClock timingClock;
	CollisionPerformanceClock referenceClock;
	rts::performance::KernelPerformanceLedger timing;
	rts::performance::KernelPerformanceReferenceLedger reference;
	expect(timing.beginRun(true, CollisionPerformanceClock::read, &timingClock),
		"serial collision reference timing run starts");
	expect(reference.beginRun(
		rts::performance::KERNEL_REFERENCE_SERIAL_ORACLE,
		CollisionPerformanceClock::read, &referenceClock),
		"serial collision reference oracle starts");
	rts::performance::KernelPerformanceBatch timingBatch = timing.beginBatch(
		rts::performance::KERNEL_PERFORMANCE_COLLISION, 0, 46, 1);
	expect(timingBatch.valid(), "serial collision reference timing batch starts");
	unsigned outputCount = 0;
	rts::CollisionCandidateMetrics metrics;
	rts::CollisionCandidateOptions options;
	options.parallel = true;
	options.minimumGrain = 32;
	options.performanceLedger = &timing;
	options.performanceBatch = timingBatch;
	openAndClosePerformanceInterval(timing, timingBatch,
		rts::performance::KERNEL_PERFORMANCE_CAPTURE, timingClock);
	const rts::CollisionCandidateResult result =
		rts::PreparePartitionCollisionCandidates(owner, cells, 2, occupants,
		OCCUPANT_COUNT, output, OCCUPANT_COUNT, scratch, OCCUPANT_COUNT,
		options, &outputCount, &metrics);
	expect(result == rts::COLLISION_CANDIDATE_PARALLEL && outputCount != 0,
		"serial collision oracle uses a real admitted partition output");
	rts::PartitionCollisionReferenceInput input;
	input.owner = owner;
	input.cells = cells;
	input.cellCount = 2;
	input.occupants = occupants;
	input.occupantCount = OCCUPANT_COUNT;
	input.order = rts::COLLISION_CANDIDATE_REVERSE_DISCOVERY;
	rts::PartitionCollisionReferenceOutput production;
	production.candidates = output;
	production.scratch = 0;
	production.count = outputCount;
	production.capacity = OCCUPANT_COUNT;
	rts::PartitionCollisionReferenceOutput detached;
	detached.candidates = referenceOutput;
	detached.scratch = referenceScratch;
	detached.count = 0;
	detached.capacity = OCCUPANT_COUNT;
	rts::performance::KernelPerformanceReferenceBatch referenceBatch;
	rts::CollisionCandidateReferenceBatchTransport transport;
	transport.referenceLedger = &reference;
	transport.referenceBatch = &referenceBatch;
	transport.writeInput = rts::WritePartitionCollisionReferenceInput;
	transport.immutableInput = &input;
	transport.writeOutput = rts::WritePartitionCollisionReferenceOutput;
	transport.productionOutput = &production;
	transport.serialCompute =
		rts::ComputePartitionCollisionCandidatesSerialReference;
	transport.detachedSerialOutput = &detached;
	transport.operationCount = metrics.preparedPairs;
	transport.fieldSchema = rts::COLLISION_CANDIDATE_REFERENCE_FIELD_SCHEMA;
	{
		rts::performance::KernelPerformanceScope validateTiming(
			&timing, timingBatch,
			rts::performance::KERNEL_PERFORMANCE_VALIDATE);
		expect(rts::ObserveCollisionCandidateReferenceBatch(
			&timing, &timingBatch, &transport),
			"serial collision oracle observes the validated candidate output");
		expect(referenceBatch.valid() && detached.count == outputCount &&
			rts::CollisionCandidatesEqual(output, outputCount,
				referenceOutput, detached.count),
			"serial collision oracle matches production output in detached storage");
	}
	expect(referenceClock.calls != 0,
		"serial collision oracle measures its detached computation");
	if (referenceBatch.valid())
	{
		rts::performance::KernelPerformanceScope commitTiming(
			&timing, timingBatch,
			rts::performance::KERNEL_PERFORMANCE_COMMIT);
		expect(rts::FinishCollisionCandidateReferenceBatch(&transport, true),
			"serial collision oracle token closes after publication");
	}
	expect(timing.endBatch(timingBatch,
		rts::performance::KERNEL_PERFORMANCE_COMMITTED),
		"serial collision timing batch closes after oracle publication");
	const rts::performance::KernelPerformanceReferenceSnapshot snapshot =
		reference.freeze();
	expect(snapshot.complete && snapshot.streamCount == 1,
		"serial collision reference run freezes completely");
	if (snapshot.streamCount == 1)
		expect(snapshot.streams[0].serialSampleCount == 1 &&
			snapshot.streams[0].committedOperationCount == OCCUPANT_COUNT,
			"serial collision reference records one detached sample and pair count");
	stopJobSystem();
}

// These tests enter the real public native kernel. They do not implement a
// dispatcher, range body, checkpoint probe, canonical serializer or oracle.
struct ActualNativeCollisionObservations
{
	std::atomic<unsigned> entries[2]{}, finishes[2]{}, items[1536]{}, polls[2][4]{};
	std::atomic<unsigned> units[2]{}, completed[2]{}, releases[2]{};
	std::atomic<unsigned> validations{0}, reductions{0}, publications{0};
	std::atomic<bool> wrongIdentity{false};
	std::atomic<unsigned> truePredicates[2]{};
	std::atomic<unsigned> sorts[2]{}; bool partition = false;
	rts::JobGroup *ownerCancellation = 0;
	rts_test::NativeKernelClock *clock = 0;
	bool baseline = false;
	unsigned variant = 0;

	static void observe(void *opaque, rts::CollisionCandidateTestEvent event,
		unsigned rangeIndex, unsigned begin, unsigned end, unsigned workUnits,
		bool complete, rts::CollisionCandidate *mutableStorage)
	{
		auto &self = *static_cast<ActualNativeCollisionObservations *>(opaque);
		const bool body = event <= rts::COLLISION_CANDIDATE_TEST_RANGE_FINISHED;
		if (rts::JobSystem::instance().isCurrentThread(rts::JOB_OWNER_GAME) !=
			(body ? self.baseline : true)) self.wrongIdentity = true;
		if (body || event == rts::COLLISION_CANDIDATE_TEST_RANGE_RELEASED)
		{
			if (rangeIndex >= 2 || begin != rangeIndex * 768 || end != begin + 768)
			{ self.wrongIdentity = true; return; }
		}
		if (event == rts::COLLISION_CANDIDATE_TEST_RANGE_ENTERED)
		{
			++self.entries[rangeIndex];
			if (!self.baseline && self.variant != 5)
			{
				const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
				while ((self.entries[0] == 0 || self.entries[1] == 0) && std::chrono::steady_clock::now() < deadline)
					std::this_thread::yield();
				if (self.entries[0] != 1 || self.entries[1] != 1) self.wrongIdentity = true;
			}
		}
		else if (event == rts::COLLISION_CANDIDATE_TEST_GENERIC_NORMALIZED || event == rts::COLLISION_CANDIDATE_TEST_PARTITION_NORMALIZED)
		{
			if ((event == rts::COLLISION_CANDIDATE_TEST_PARTITION_NORMALIZED) != self.partition) self.wrongIdentity = true;
			if (workUnits >= 768) self.wrongIdentity = true;
			else ++self.items[begin + workUnits];
			++self.clock->now;
		}
		else if (event == rts::COLLISION_CANDIDATE_TEST_LOCAL_SORT) { ++self.sorts[rangeIndex]; self.clock->now.fetch_add(31); }
		else if (event == rts::COLLISION_CANDIDATE_TEST_RANGE_FINISHED)
		{
			++self.finishes[rangeIndex]; self.units[rangeIndex] = workUnits;
			self.completed[rangeIndex] = complete ? 1 : 0;
		}
		else if (event == rts::COLLISION_CANDIDATE_TEST_RANGE_RELEASED)
		{
			++self.releases[rangeIndex];
			const auto scheduler = rts_test::NativeKernelSchedulerBoundary();
			if (scheduler.pendingJobs != 0 || scheduler.outstandingJobs != 0) self.wrongIdentity = true;
			self.clock->now.fetch_add(13);
		}
		else
		{
			if (event == rts::COLLISION_CANDIDATE_TEST_OWNER_VALIDATION)
			{
				++self.validations;
				if (self.variant == 4 && (self.ownerCancellation == 0 ||
					!rts::JobSystem::instance().cancel(*self.ownerCancellation))) self.wrongIdentity = true;
			}
			else if (event == rts::COLLISION_CANDIDATE_TEST_OWNER_REDUCTION) ++self.reductions;
			else if (event == rts::COLLISION_CANDIDATE_TEST_PUBLICATION) ++self.publications;
			else self.wrongIdentity = true;
			self.clock->now.fetch_add(17);
		}
	}

	static bool checkpoint(void *opaque, unsigned rangeIndex,
		rts::CollisionCandidateTestCheckpoint site, unsigned workUnits, bool actual)
	{
		auto &self = *static_cast<ActualNativeCollisionObservations *>(opaque);
		if (rangeIndex >= 2 || static_cast<unsigned>(site) >= 4 ||
			rts::JobSystem::instance().isCurrentThread(rts::JOB_OWNER_GAME) != self.baseline)
		{ self.wrongIdentity = true; return true; }
		++self.polls[rangeIndex][static_cast<unsigned>(site)];
		if ((site == rts::COLLISION_CANDIDATE_TEST_CHECKPOINT_ENTRY && workUnits != 0) ||
			(site == rts::COLLISION_CANDIDATE_TEST_CHECKPOINT_BLOCK && (workUnits % 256 != 0 || workUnits >= 768)) ||
			(site >= rts::COLLISION_CANDIDATE_TEST_CHECKPOINT_POST_NORMALIZE && workUnits != 768))
			self.wrongIdentity = true;
		const bool cut = rangeIndex == 0 && (
			(self.variant == 1 && site == rts::COLLISION_CANDIDATE_TEST_CHECKPOINT_ENTRY) ||
			(self.variant == 2 && site == rts::COLLISION_CANDIDATE_TEST_CHECKPOINT_BLOCK && workUnits == 512) ||
			(self.variant == 3 && site == rts::COLLISION_CANDIDATE_TEST_CHECKPOINT_POST_SORT));
		// A current deadline is deliberately the opposite of the source cut.
		// Only the authenticated native replay probe may select baseline work.
		if (!self.baseline && (actual || cut)) ++self.truePredicates[rangeIndex];
		return self.baseline ? !cut : actual || cut;
	}
};

#if defined(RTS_BUILD_CORE_EXTRAS)
// The controller only observes the real first job retiring while the owner is
// paused at its second queue-push failure. It never executes a kernel body.
class ActualNativeCollisionPartialSubmission
{
public:
	explicit ActualNativeCollisionPartialSubmission(ActualNativeCollisionObservations &observed, bool enabled)
		: pauseReached(false), firstRetired(false), m_enabled(enabled)
	{
		if (!m_enabled) return;
		rts_job_system_set_test_pause_mask(4);
		rts_job_system_set_test_fault(6, 2);
		try
		{
			m_controller = std::thread([this, &observed]()
			{
				pauseReached = rts_job_system_wait_for_test_pause(4, 1000);
				const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
				while (pauseReached && std::chrono::steady_clock::now() < deadline)
				{
					if (observed.finishes[0] == 1 && observed.completed[0] == 1 && observed.units[0] == 768 &&
						rts::JobSystem::instance().outstandingJobCount() == 1)
					{ firstRetired = true; break; }
					std::this_thread::yield();
				}
				// The remaining outstanding record is the paused, provisional second
				// submission. Its real rollback and the native cancel/drain follow.
				rts_job_system_release_test_pause(4);
			});
		}
		catch (...)
		{
			rts_job_system_set_test_fault(0, 0);
			rts_job_system_set_test_pause_mask(0);
		}
	}
	~ActualNativeCollisionPartialSubmission() { finish(); }
	void finish()
	{
		if (!m_enabled) return;
		rts_job_system_release_test_pause(4);
		if (m_controller.joinable()) m_controller.join();
		rts_job_system_set_test_fault(0, 0);
		rts_job_system_set_test_pause_mask(0);
		m_enabled = false;
	}
	bool pauseReached, firstRetired;
private:
	bool m_enabled;
	std::thread m_controller;
};
#endif

bool runActualNativeCollisionRole(rts_test::NativeKernelTrace &trace, bool baseline, unsigned variant, bool partition)
{
	using namespace rts::performance;
	printf("B_NATIVE Collision BEGIN role=%s variant=%u path=%s\n",
		baseline ? "consumer" : "source", variant, partition ? "partition" : "generic");
	rts::JobSystem &jobs = rts::JobSystem::instance();
	rts::JobSystemConfig config;
	config.workerCount = baseline ? 1 : 2; config.queueCapacity = 16;
	config.scratchBytesPerWorker = 4096; config.pinWorkers = false;
	if (!jobs.start(config) || !jobs.registerCurrentThread(rts::JOB_OWNER_GAME))
	{ expect(false, "Collision source fixture starts its declared native worker policy"); return false; }
	rts_test::NativeKernelOwnerRun run;
	const bool started = run.begin(trace, baseline, 900, KERNEL_PHASE_SPATIAL_WORK);
	expect(started, "Collision owner validates real source artifact binding before native entry");
	if (!started) { jobs.shutdown(); jobs.unregisterCurrentThread(rts::JOB_OWNER_GAME); return false; }
	const auto attempt = run.beginAttempt(KERNEL_PERFORMANCE_COLLISION, 0);
	expect(attempt.valid(), "Collision owner opens the authentic attempt before native capture");
	auto timingBatch = run.timing.beginBatch(KERNEL_PERFORMANCE_COLLISION, 0, 900, 1);
	const auto capture = run.timing.beginInterval(timingBatch, KERNEL_PERFORMANCE_CAPTURE);
	std::vector<rts::CollisionCandidateInput> input(1536);
	std::vector<rts::PartitionCollisionOccupantSnapshot> occupants(1536);
	rts::PartitionCollisionObjectSnapshot owner;
	rts::PartitionCollisionCellSnapshot cells[2];
	makePerformancePartition(owner, cells, occupants.data(), 1536);
	for (unsigned index = 0; index != 1536; ++index)
		input[index] = {10, 20 + index % 300, 1, 2, index};
	std::vector<rts::CollisionCandidate> output(1536), scratch(1536), untouched(1536), detached(1536);
	memset(output.data(), 0xcd, output.size() * sizeof(output[0])); untouched = output; detached = output;
	unsigned outputCount = 0xdeadbeefu;
	auto ownerCancellation = jobs.createGroup();
	run.clock.now.fetch_add(5);
	expect(run.timing.endInterval(capture), "Collision immutable owner capture closes before native work");
	KernelPerformanceReferenceBatch validated;
	ActualNativeCollisionObservations observed;
	observed.clock = &run.clock; observed.baseline = baseline; observed.variant = variant;
	rts::CollisionCandidateTestHooks hooks;
	hooks.context = &observed; hooks.observe = ActualNativeCollisionObservations::observe;
	hooks.checkpoint = ActualNativeCollisionObservations::checkpoint;
	hooks.physicalWaitMilliseconds = 1000;
	rts::CollisionCandidateOptions options; options.parallel = true;
	options.order = rts::COLLISION_CANDIDATE_REVERSE_DISCOVERY;
	options.cancellationGroup = &ownerCancellation; options.performanceLedger = &run.timing;
	observed.partition = partition; observed.ownerCancellation = &ownerCancellation;
	options.minimumGrain = 768; options.testHooks = &hooks;
	options.performanceBatch = timingBatch; options.performanceReferenceLedger = &run.reference;
	options.performanceReferenceAttempt = attempt; options.performanceReferenceBatch = &validated;
	options.performanceReferenceOutput = detached.data(); options.performanceReferenceOutputCapacity = 1536;
	if (variant == 5 && baseline)
	{
		KernelPerformanceDispatchPlan admitted = {};
		KernelPerformanceRangePlan range = {};
		expect(run.reference.readSourceDispatch(attempt, 1, admitted) && admitted.rangeCount == 1 &&
			admitted.operationCount == 768 && admitted.sourceGrain == 768 &&
			run.reference.readSourceRange(attempt, 1, 0, range) && range.begin == 0 && range.end == 768 &&
			range.operationCount == 768 && range.bodyKind == (partition ? 2U : 1U),
			"Collision partial wave authenticates only the actual first admitted range, not the failed second submission");
	}
	rts::CollisionCandidateMetrics metrics;
#if defined(RTS_BUILD_CORE_EXTRAS)
	ActualNativeCollisionPartialSubmission partialSubmission(observed, !baseline && variant == 5);
#endif
	const auto result = partition ?
		rts::PreparePartitionCollisionCandidates(owner, cells, 2, occupants.data(), 1536,
			output.data(), 1536, scratch.data(), 1536, options, &outputCount, &metrics) :
		rts::PrepareCollisionCandidates(input.data(), 1536, output.data(), 1536,
			scratch.data(), 1536, options, &outputCount, &metrics);
#if defined(RTS_BUILD_CORE_EXTRAS)
	partialSubmission.finish();
	if (variant == 5 && !baseline)
		expect(partialSubmission.pauseReached && partialSubmission.firstRetired &&
			observed.truePredicates[0] == 0 && observed.truePredicates[1] == 0,
			"Collision real second queue-push failure follows the first completed job retiring without a true body poll");
#endif
	const bool validatedOwnerAbort = variant == 6;
	const bool published = result == rts::COLLISION_CANDIDATE_PARALLEL;
	const bool committed = published && !validatedOwnerAbort;
	// The public collision kernel leaves live owner validation to its caller.
	// These actual literal-output/sentinel checks occupy that owner interval.
	const auto ownerValidation = run.timing.beginInterval(timingBatch, KERNEL_PERFORMANCE_VALIDATE);
	expect(published == (variant == 0 || (validatedOwnerAbort && !baseline)),
		"Collision native outcome matches the predeclared source case without retries");
	if (validatedOwnerAbort && baseline)
		expect(result == rts::COLLISION_CANDIDATE_SERIAL_FALLBACK,
			"Collision baseline reconstructs validated-aborted output without publishing it to gameplay");
	if (variant == 5)
		expect(result == rts::COLLISION_CANDIDATE_SERIAL_FALLBACK,
			"Collision actual partial-submission failure retains the exact native serial fallback result in both roles");
	if (published)
	{
		const unsigned expectedCount = partition ? 1536 : 300;
		expect(outputCount == expectedCount && metrics.ownerMergeComparisons > 0,
			"actual native collision performs owner reduction to literal unique count");
		for (unsigned index = 0; index != expectedCount; ++index)
		{
			const auto &candidate = output[index];
			expect(candidate.key.lowID == 10 && candidate.key.highID == (partition ? 1555 : 319) - index &&
				candidate.firstID == 10 && candidate.secondID == candidate.key.highID &&
				candidate.firstGeneration == (partition ? 7U : 1U) &&
				candidate.secondGeneration == (partition ? 1537 - index : 2U) &&
				candidate.discoveryOrder == (partition ? 1535 : 299) - index,
				"actual native generic and partition reducers preserve literal orientation, generation and first-discovery order");
		}
	}
	else expect(outputCount == 0xdeadbeefu && memcmp(output.data(), untouched.data(), output.size() * sizeof(output[0])) == 0,
		"actual native collision abort preserves count and every output byte");
	expect(memcmp(detached.data(), untouched.data(), detached.size() * sizeof(detached[0])) == 0,
		"Collision source and baseline do not execute detached serial-reference storage");
	run.clock.now.fetch_add(19);
	expect(run.timing.endInterval(ownerValidation), "Collision owner output validation closes outside native bodies");
	const unsigned targetUnits = variant == 1 ? 0 : variant == 2 ? 512 : 768;
	for (unsigned range = 0; range != 2; ++range)
	{
		if (variant == 5 && range == 1)
		{
			expect(observed.entries[range] == 0 && observed.finishes[range] == 0 &&
				observed.units[range] == 0 && observed.completed[range] == 0 &&
				observed.releases[range] == (baseline ? 0U : 1U) && observed.sorts[range] == 0 &&
				observed.polls[range][0] == 0 && observed.polls[range][1] == 0 &&
				observed.polls[range][2] == 0 && observed.polls[range][3] == 0,
				"Collision unadmitted second body never enters; only the actual source allocation releases its unused slot");
			for (unsigned index = 0; index != 768; ++index)
				expect(observed.items[768 + index] == 0,
					"Collision failed second submission executes none of its input items");
			continue;
		}
		const unsigned units = range == 0 ? targetUnits : 768;
		expect(observed.entries[range] == 1 && observed.finishes[range] == 1 && observed.releases[range] == 1 &&
			observed.units[range] == units && observed.completed[range] == ((range == 0 && variant >= 1 && variant <= 3) ? 0U : 1U),
			"Collision real admitted range enters once, retains its exact terminal prefix and releases after drain");
		for (unsigned index = 0; index != 768; ++index)
			expect(observed.items[range * 768 + index] == (index < units ? 1U : 0U),
				"Collision actual compiled item helper executes precisely the recorded prefix once");
		expect(observed.polls[range][0] == 1 &&
			observed.polls[range][1] == ((range == 0 && variant == 1) ? 0U : 3U) &&
			observed.polls[range][2] == ((range == 0 && (variant == 1 || variant == 2)) ? 0U : 1U) &&
			observed.polls[range][3] == ((range == 0 && (variant == 1 || variant == 2)) ? 0U : 1U),
			"Collision exact native entry, 256-item and post-body checkpoint sites are reached");
		expect(observed.sorts[range] == ((range == 0 && (variant == 1 || variant == 2)) ? 0U : 1U),
			"both actual collision normalizers reach local sort only after their full input prefix");
	}
	expect(!observed.wrongIdentity && observed.publications ==
		((variant == 0 || (validatedOwnerAbort && !baseline)) ? 1U : 0U) &&
		observed.validations == ((variant == 0 || variant == 4 || validatedOwnerAbort) ? 1U : 0U) &&
		observed.reductions == ((variant == 0 || validatedOwnerAbort) ? 1U : 0U),
		"Collision owner-only validation/reduction rejects finished-discarded bodies before publication");
	const auto scheduler = rts_test::NativeKernelSchedulerBoundary();
	expect(scheduler.pendingJobs == 0 && scheduler.outstandingJobs == 0 && scheduler.ownerHelpJobs == 0,
		"Collision native return follows actual release/acquire and scheduler drain");
	if (baseline)
		expect(scheduler.submittedJobs == 0 && scheduler.executedJobs == 0 && metrics.submittedJobs == 0 &&
			metrics.physicalWorkerJobs == 0 && metrics.ownerHelpedJobs == 0 && metrics.physicalWorkerMask == 0 &&
			metrics.distinctPhysicalWorkers == 0 && metrics.peakConcurrentPhysicalWorkers == 0,
			"Collision source-shaped baseline bodies manufacture no worker or owner-help authority");
	else
		expect(scheduler.submittedJobs == (variant == 5 ? 1U : 2U) &&
			scheduler.executedJobs == (variant == 5 ? 1U : 2U) && metrics.submittedJobs == (variant == 5 ? 1U : 2U),
			"Collision source dispatch counts only the real admitted native jobs");
	expect(validated.valid() == (variant == 0 || validatedOwnerAbort),
		"Collision kernel links committed and owner-discarded validated output to its attempt");
	if (validated.valid()) expect(run.reference.finishBatch(validated, committed),
		"Collision owner closes the actual validated batch before attempt finish");
	KernelPerformanceAttemptFinish finish = {};
	finish.disposition = committed ? KERNEL_PERFORMANCE_COMMITTED : KERNEL_PERFORMANCE_ABORTED_AFTER_ADMISSION;
	finish.reasonSchema = 1; finish.reason = committed ? 1 : 2; finish.validatedBatch = validated;
	expect(run.reference.finishAttempt(attempt, finish), "Collision authentic native attempt closes its actual outcome");
	KernelPerformanceAttemptReap reap = {}; reap.reasonSchema = 1; reap.reason = 1;
	reap.pendingJobs = scheduler.pendingJobs; reap.outstandingJobs = scheduler.outstandingJobs;
	expect(run.reference.reapAttempt(attempt, reap), "Collision native owner reaps only after real storage release and drain");
	if (committed)
	{
		const auto commit = run.timing.beginInterval(timingBatch, KERNEL_PERFORMANCE_COMMIT);
		run.clock.now.fetch_add(11); run.timing.endInterval(commit);
	}
	expect(run.timing.endBatch(timingBatch, finish.disposition), "Collision timing records actual native outcome");
	const bool sealed = run.reference.sealObservationWindow() && run.reference.sealExecutionClosure();
	const auto snapshot = run.reference.freeze();
	const bool timingClosed = run.closeTiming(scheduler);
	expect(timingClosed, "Collision actual scheduler and owner phase timing reconcile");
	if (baseline && timingClosed)
	{
		const auto &phase = run.timingSnapshot.phaseAccounting.phases[KERNEL_PHASE_SPATIAL_WORK];
		expect(phase.pureNanoseconds == (variant == 0 ? 1598U : 0U) && phase.serialNanoseconds >= 31,
			"Collision only committed actual native bodies are pure; reduction and all discarded work stay serial");
	}
	const bool canonicalState = variant == 0 ? snapshot.complete && snapshot.streamCount == 1 :
		validatedOwnerAbort ? snapshot.complete && snapshot.streamCount == 1 &&
			snapshot.streams[0].validatedBatchCount == 1 &&
			snapshot.streams[0].committedBatchCount == 0 &&
			snapshot.streams[0].abortedBatchCount == 1 :
		!snapshot.complete && snapshot.streamCount == 0;
	const bool sourceComplete = sealed && canonicalState && snapshot.errors == 0 && snapshot.trace.complete &&
		snapshot.trace.attemptCount == 1 && snapshot.trace.admittedAttemptCount == 1 &&
		snapshot.trace.capturedAttemptCount == 1 && snapshot.trace.capturedOperationCount == 1536 &&
		snapshot.trace.dispatchCount == 1 && snapshot.trace.rangeCount == (variant == 5 ? 1U : 2U) &&
		snapshot.trace.releasedRangeCount == (variant == 5 ? 1U : 2U) && snapshot.trace.reapCount == 1;
	expect(sourceComplete, "Collision actual native entry supplies capture, dispatch, exact released bodies and attempt closure");
	if (!baseline) trace.source = snapshot;
	else if (sourceComplete && (committed || validatedOwnerAbort))
		expect(snapshot.streams[0].inputDigest.equals(trace.source.streams[0].inputDigest) &&
			snapshot.streams[0].outputDigest.equals(trace.source.streams[0].outputDigest) &&
			snapshot.streams[0].commitDigest.equals(trace.source.streams[0].commitDigest),
			"Collision once-only native consumer binds every canonical input/output/commit byte to source");
	printf("B_NATIVE Collision END role=%s variant=%u path=%s source_closure=%u\n",
		baseline ? "consumer" : "source", variant, partition ? "partition" : "generic", static_cast<unsigned>(sourceComplete));
	jobs.shutdown(); jobs.unregisterCurrentThread(rts::JOB_OWNER_GAME);
	return sourceComplete;
}

void testActualNativeCollisionSourceConsumer()
{
	// Breaks caught: missing native integration, copied/detached executor,
	// recomputed baseline range shape, changed polling, partial publication,
	// premature release, or treating completed-discarded bodies as pure.
#if defined(RTS_BUILD_CORE_EXTRAS)
	const unsigned variantCount = 6;
#else
	const unsigned variantCount = 5;
#endif
	for (unsigned path = 0; path != 2; ++path)
	for (unsigned variant = 0; variant != variantCount; ++variant)
	{
		// Variant five catches a real failed second submission after the first
		// native job retired: disposal must not change SERIAL_FALLBACK to CANCELLED.
		rts_test::NativeKernelTrace trace(variant == 5 ? 90 + path : 80 + variant + 5 * path);
		// A real source failure is not repaired by synthesizing trace records.
		// All source buffers leave scope before the authenticated consumer call.
		if (runActualNativeCollisionRole(trace, false, variant, path != 0))
			runActualNativeCollisionRole(trace, true, variant, path != 0);
	}
	for (unsigned path = 0; path != 2; ++path)
	{
		// A fully validated native batch may still be rejected by live owner
		// identity checks. The source token must survive that abort so the
		// baseline can reconstruct, validate and discard the same canonical bytes.
		rts_test::NativeKernelTrace trace(100 + path);
		if (runActualNativeCollisionRole(trace, false, 6, path != 0))
			runActualNativeCollisionRole(trace, true, 6, path != 0);
	}
}
#endif

#if !defined(_MSC_VER) || _MSC_VER >= 1300
#if defined(_WIN64)
// Local functional coverage only. The owner may legally drain the entire
// queue. Hold early ranges inside their physical execution scopes until the
// required workers overlap. External qualification keeps its ungated wave.
struct CollisionWaveRendezvous
{
	explicit CollisionWaveRendezvous(unsigned minimumWorkers)
		: required(minimumWorkers), owner(std::this_thread::get_id()),
		  deadline(std::chrono::steady_clock::now() + std::chrono::seconds(5)) {}

	const unsigned required;
	const std::thread::id owner;
	const std::chrono::steady_clock::time_point deadline;
	std::mutex mutex;
	std::condition_variable ready;
	unsigned arrivals = 0;
	bool timedOut = false;
	bool cancelled = false;

	bool released() const { return arrivals == required || timedOut || cancelled; }

	static bool checkpoint(void *opaque, unsigned,
		rts::CollisionCandidateTestCheckpoint site, unsigned workUnits, bool actualCancellation)
	{
		if (!actualCancellation &&
			(site != rts::COLLISION_CANDIDATE_TEST_CHECKPOINT_BLOCK || workUnits != 0))
			return actualCancellation;

		auto &wave = *static_cast<CollisionWaveRendezvous *>(opaque);
		std::unique_lock<std::mutex> lock(wave.mutex);
		if (wave.released())
			return actualCancellation;
		if (actualCancellation)
			wave.cancelled = true;
		else if (std::chrono::steady_clock::now() >= wave.deadline)
			wave.timedOut = true;
		else
		{
			// Owner help also runs in worker context. Never count it. Each
			// waiting worker is still in its first range and cannot arrive twice.
			if (std::this_thread::get_id() != wave.owner)
				++wave.arrivals;
			if (!wave.ready.wait_until(lock, wave.deadline, [&wave] { return wave.released(); }))
				wave.timedOut = true;
		}
		wave.ready.notify_all();
		return actualCancellation;
	}
};
#endif

void testActualWorkerMatrixParity(bool localCapacity)
{
	enum { OCCUPANT_COUNT = 65536, UNIQUE_COUNT = 24000, CELL_COUNT = 16 };
	static rts::PartitionCollisionOccupantSnapshot occupants[OCCUPANT_COUNT];
	static rts::CollisionCandidate serialOutput[OCCUPANT_COUNT];
	static rts::CollisionCandidate parallelOutput[OCCUPANT_COUNT];
	static rts::CollisionCandidate serialScratch[OCCUPANT_COUNT];
	static rts::CollisionCandidate parallelScratch[OCCUPANT_COUNT];
	rts::PartitionCollisionObjectSnapshot owner;
	makePartitionOwner(owner);
	rts::PartitionCollisionCellSnapshot cells[CELL_COUNT];
	for (unsigned cell = 0; cell != CELL_COUNT; ++cell)
	{
		cells[cell].occupantBegin = cell * (OCCUPANT_COUNT / CELL_COUNT);
		cells[cell].occupantCount = OCCUPANT_COUNT / CELL_COUNT;
		cells[cell].discoveryBase = cells[cell].occupantBegin;
	}
	for (unsigned index = 0; index != OCCUPANT_COUNT; ++index)
	{
		occupants[index].objectID = index % UNIQUE_COUNT + 20;
		occupants[index].generation = index + 2;
	}
	rts::CollisionCandidateOptions options;
	options.minimumGrain = 32;
	unsigned serialCount = 0;
	rts::CollisionCandidateResult result =
		rts::PreparePartitionCollisionCandidates(owner, cells, CELL_COUNT,
			occupants, OCCUPANT_COUNT, serialOutput, OCCUPANT_COUNT,
			serialScratch, OCCUPANT_COUNT, options, &serialCount);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL,
		"partition parity oracle uses the serial candidate kernel");
	expect(serialCount == UNIQUE_COUNT,
		"partition serial oracle retains each pair exactly once");

	rts::CollisionCandidateInput genericInputs[PARITY_INPUT_COUNT];
	rts::CollisionCandidate genericSerial[PARITY_INPUT_COUNT];
	rts::CollisionCandidate genericParallel[PARITY_INPUT_COUNT];
	rts::CollisionCandidate genericSerialScratch[PARITY_INPUT_COUNT];
	rts::CollisionCandidate genericParallelScratch[PARITY_INPUT_COUNT];
	makeParityInputs(genericInputs);
	unsigned genericSerialCount = 0;
	result = rts::PrepareCollisionCandidates(genericInputs,
		PARITY_INPUT_COUNT, genericSerial, PARITY_INPUT_COUNT,
		genericSerialScratch, PARITY_INPUT_COUNT, options,
		&genericSerialCount);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL &&
		genericSerialCount == PARITY_UNIQUE_COUNT,
		"reverse-oriented duplicate oracle is exact before worker matrix");

	options.parallel = true;
	const unsigned workerCounts[] = { 1, 2, 4, 8, 16 };
	for (unsigned worker = 0;
		worker != sizeof(workerCounts) / sizeof(workerCounts[0]); ++worker)
	{
		const unsigned requestedWorkerCount = workerCounts[worker];
		const unsigned workerCount = rts_test::ResolveActualWorkerCount(
			requestedWorkerCount, localCapacity);
		rts_test::PrintWorkerCountSubstitution(
			"Collision candidate kernel", requestedWorkerCount, workerCount,
			localCapacity);
		if (!startJobSystem(workerCount))
			continue;
		rts::JobSystem &jobs = rts::JobSystem::instance();
		expect(jobs.workerCount() == workerCount,
			"worker-matrix fixture starts the exact requested lane count");
		unsigned parallelCount = 71;
		setSentinel(parallelOutput, OCCUPANT_COUNT);
		jobs.resetMetrics();
		rts::CollisionCandidateMetrics metrics;
		rts::CollisionCandidateOptions partitionOptions = options;
#if defined(_WIN64)
		CollisionWaveRendezvous wave(localCapacity && workerCount > 1 ?
			(workerCount >= 4 ? 2u : 1u) : 0u);
		rts::CollisionCandidateTestHooks hooks;
		if (wave.required != 0)
		{
			hooks.context = &wave;
			hooks.checkpoint = CollisionWaveRendezvous::checkpoint;
			partitionOptions.testHooks = &hooks;
		}
#endif
		result = rts::PreparePartitionCollisionCandidates(owner, cells,
			CELL_COUNT, occupants, OCCUPANT_COUNT, parallelOutput,
			OCCUPANT_COUNT, parallelScratch, OCCUPANT_COUNT, partitionOptions,
			&parallelCount, &metrics);
		if (workerCount == 1)
		{
			expect(result == rts::COLLISION_CANDIDATE_SERIAL_FALLBACK &&
				parallelCount == 71 && isSentinel(parallelOutput[0]),
				"one-worker partition request preserves exact legacy fallback");
		}
		else
		{
#if defined(_WIN64)
			printf("Collision partition wave requested=%u effective=%u actual=%u "
				"result=%u submitted=%u completed=%u physical=%u owner=%u "
				"distinct=%u mask=0x%llx maskComplete=%u peak=%u "
				"gateRequired=%u arrivals=%u timedOut=%u cancelled=%u\n",
				requestedWorkerCount, workerCount, jobs.workerCount(),
				static_cast<unsigned>(result), metrics.submittedJobs, metrics.completedJobs,
				metrics.physicalWorkerJobs, metrics.ownerHelpedJobs, metrics.distinctPhysicalWorkers,
				static_cast<unsigned long long>(metrics.physicalWorkerMask),
				static_cast<unsigned>(metrics.physicalWorkerMaskComplete),
				metrics.peakConcurrentPhysicalWorkers, wave.required, wave.arrivals,
				static_cast<unsigned>(wave.timedOut), static_cast<unsigned>(wave.cancelled));
			if (wave.required != 0)
				expect(!wave.timedOut && !wave.cancelled && wave.arrivals == wave.required,
					"local collision wave reaches its worker rendezvous before the deadline");
#endif
			const unsigned expectedRanges = rts::JobSystem::chooseRangeCount(
				OCCUPANT_COUNT, options.minimumGrain, workerCount);
			const unsigned expectedMaximumRange =
				(OCCUPANT_COUNT + expectedRanges - 1) / expectedRanges;
			expect(result == rts::COLLISION_CANDIDATE_PARALLEL,
				"worker-matrix partition fixture uses actual ranged jobs");
			expect(metrics.submittedJobs >= workerCount &&
				metrics.completedJobs == metrics.submittedJobs &&
				metrics.serialFallbacks == 0,
				"large partition wave queues at least one range per configured lane");
			expect(metrics.localSortRuns == metrics.completedJobs &&
				metrics.locallyUniqueCandidates >= serialCount &&
				metrics.ownerMergeComparisons != 0 &&
				metrics.ownerMergeComparisons <
					static_cast<rts::JobMetricCounter>(OCCUPANT_COUNT) * 20 &&
				metrics.maximumRangeInputs == expectedMaximumRange,
				"workers own local sort/dedup and owner reports bounded merge cost");
			expect(metrics.physicalWorkerJobs + metrics.ownerHelpedJobs ==
				metrics.completedJobs && metrics.physicalWorkerJobs != 0 &&
				metrics.distinctPhysicalWorkers != 0 &&
				metrics.peakConcurrentPhysicalWorkers != 0 &&
				metrics.peakConcurrentPhysicalWorkers <=
					metrics.distinctPhysicalWorkers &&
				metrics.distinctPhysicalWorkers <= workerCount &&
				metrics.physicalWorkerMaskComplete &&
				(metrics.physicalWorkerMask >> workerCount) == 0,
				"range identities distinguish physical workers from owner help");
			expect(parallelCount == serialCount && sameCandidates(
				serialOutput, parallelOutput, serialCount),
				"all worker counts preserve exact serial partition ordering");
			expect(metrics.peakConcurrentPhysicalWorkers <=
				workerCount && metrics.peakConcurrentPhysicalWorkers != 0 &&
				(workerCount < 4 ||
					metrics.peakConcurrentPhysicalWorkers >= 2),
				"large collision wave records bounded physical-worker peak occupancy");
		}

		unsigned genericParallelCount = 72;
		setSentinel(genericParallel, PARITY_INPUT_COUNT);
		rts::CollisionCandidateMetrics genericMetrics;
		result = rts::PrepareCollisionCandidates(genericInputs,
			PARITY_INPUT_COUNT, genericParallel, PARITY_INPUT_COUNT,
			genericParallelScratch, PARITY_INPUT_COUNT, options,
			&genericParallelCount, &genericMetrics);
		if (workerCount == 1)
		{
			expect(result == rts::COLLISION_CANDIDATE_SERIAL_FALLBACK &&
				genericParallelCount == 72 && isSentinel(genericParallel[0]),
				"one-worker reverse-pair request remains transactional");
		}
		else
		{
			expect(result == rts::COLLISION_CANDIDATE_PARALLEL &&
				genericParallelCount == genericSerialCount &&
				sameCandidates(genericSerial, genericParallel,
					genericSerialCount),
				"2/4/8/16 workers preserve reversed-pair duplicate parity");
		}
		expect(jobs.outstandingJobCount() == 0,
			"partition worker matrix drains every submitted job");
		stopJobSystem();
	}
}

class WorkerBlockerJob : public rts::Job
{
public:
	WorkerBlockerJob(std::atomic<unsigned> *started,
		std::atomic<bool> *release)
		: m_started(started), m_release(release)
	{
	}

	virtual void execute(rts::JobContext &context)
	{
		m_started->fetch_add(1, std::memory_order_release);
		while (!m_release->load(std::memory_order_acquire) &&
			!context.isCancellationRequested())
			std::this_thread::yield();
	}

private:
	std::atomic<unsigned> *m_started;
	std::atomic<bool> *m_release;
};

void testOwnerHelpIdentityAndParity()
{
	if (!startJobSystem(4))
		return;
	rts::JobSystem &jobs = rts::JobSystem::instance();
	std::atomic<unsigned> started(0);
	std::atomic<bool> release(false);
	rts::JobGroup blockers = jobs.createGroup();
	bool submitted = blockers.isValid();
	for (unsigned worker = 0; worker != jobs.workerCount() && submitted;
		++worker)
	{
		WorkerBlockerJob *job = new WorkerBlockerJob(&started, &release);
		if (!jobs.trySubmit(job, rts::JOB_PRIORITY_FRAME_CRITICAL,
			blockers).isValid())
		{
			delete job;
			submitted = false;
		}
	}
	const std::chrono::steady_clock::time_point deadline =
		std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (submitted && started.load(std::memory_order_acquire) !=
		jobs.workerCount() && std::chrono::steady_clock::now() < deadline)
		std::this_thread::yield();
	const bool allBlocked = submitted &&
		started.load(std::memory_order_acquire) == jobs.workerCount();
	expect(allBlocked, "owner-help fixture occupies every physical worker");

	if (allBlocked)
	{
		rts::CollisionCandidateInput inputs[PARITY_INPUT_COUNT];
		rts::CollisionCandidate serialOutput[PARITY_INPUT_COUNT];
		rts::CollisionCandidate ownerHelpOutput[PARITY_INPUT_COUNT];
		rts::CollisionCandidate serialScratch[PARITY_INPUT_COUNT];
		rts::CollisionCandidate ownerHelpScratch[PARITY_INPUT_COUNT];
		makeParityInputs(inputs);
		rts::CollisionCandidateOptions options;
		options.minimumGrain = 32;
		unsigned serialCount = 0;
		rts::CollisionCandidateResult result =
			rts::PrepareCollisionCandidates(inputs, PARITY_INPUT_COUNT,
				serialOutput, PARITY_INPUT_COUNT, serialScratch,
				PARITY_INPUT_COUNT, options, &serialCount);
		expect(result == rts::COLLISION_CANDIDATE_SERIAL,
			"owner-help fixture creates serial oracle");
		options.parallel = true;
		unsigned ownerHelpCount = 0;
		rts::CollisionCandidateMetrics metrics;
		result = rts::PrepareCollisionCandidates(inputs, PARITY_INPUT_COUNT,
			ownerHelpOutput, PARITY_INPUT_COUNT, ownerHelpScratch,
			PARITY_INPUT_COUNT, options, &ownerHelpCount, &metrics);
		expect(result == rts::COLLISION_CANDIDATE_PARALLEL &&
			ownerHelpCount == serialCount && sameCandidates(serialOutput,
				ownerHelpOutput, serialCount),
			"owner-help execution preserves exact reverse-pair parity");
		expect(metrics.ownerHelpedJobs == metrics.completedJobs &&
			metrics.physicalWorkerJobs == 0 &&
			metrics.physicalWorkerMask == 0 &&
			metrics.distinctPhysicalWorkers == 0 &&
			metrics.peakConcurrentPhysicalWorkers == 0 &&
			metrics.physicalWorkerMaskComplete,
			"owner-help identity cannot masquerade as a physical worker");
	}

	release.store(true, std::memory_order_release);
	if (!submitted)
		jobs.cancel(blockers);
	jobs.wait(blockers);
	expect(jobs.outstandingJobCount() == 0,
		"owner-help fixture releases and drains every blocker");
	stopJobSystem();
}

void testPartitionInputLimitTransactional()
{
	enum
	{
		MAXIMUM = rts::COLLISION_CANDIDATE_MAXIMUM_INPUTS,
		TOO_MANY = MAXIMUM + 1,
		UNIQUE_COUNT = 1000
	};
	static rts::PartitionCollisionOccupantSnapshot occupants[TOO_MANY];
	static rts::CollisionCandidate output[TOO_MANY];
	static rts::CollisionCandidate scratch[TOO_MANY];
	rts::PartitionCollisionObjectSnapshot owner;
	makePartitionOwner(owner);
	for (unsigned index = 0; index != TOO_MANY; ++index)
	{
		occupants[index].objectID = index % UNIQUE_COUNT + 20;
		occupants[index].generation = index + 2;
	}
	rts::PartitionCollisionCellSnapshot cell;
	cell.occupantBegin = 0;
	cell.occupantCount = MAXIMUM;
	cell.discoveryBase = 0;
	rts::CollisionCandidateOptions options;
	unsigned outputCount = UINT_MAX;
	rts::CollisionCandidateMetrics metrics;
	rts::CollisionCandidateResult result =
		rts::PreparePartitionCollisionCandidates(owner, &cell, 1, occupants,
			MAXIMUM, output, MAXIMUM, scratch, MAXIMUM, options,
			&outputCount, &metrics);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL &&
		outputCount == UNIQUE_COUNT && metrics.preparedPairs == MAXIMUM,
		"partition preparation accepts exactly 65,536 occupants");

	setSentinel(output, TOO_MANY);
	outputCount = 95;
	cell.occupantCount = TOO_MANY;
	result = rts::PreparePartitionCollisionCandidates(owner, &cell, 1,
		occupants, TOO_MANY, output, TOO_MANY, scratch, TOO_MANY, options,
		&outputCount, &metrics);
	expect(result == rts::COLLISION_CANDIDATE_INVALID_INPUT,
		"partition preparation rejects exactly 65,537 occupants");
	expect(outputCount == 95 && isSentinel(output[0]) &&
		isSentinel(output[TOO_MANY - 1]),
		"over-limit partition rejection leaves output and count transactional");
}
#endif

#if defined(RTS_BUILD_CORE_EXTRAS) && \
	(!defined(_MSC_VER) || _MSC_VER >= 1300)
void testInjectedSubmissionFailure()
{
	if (!startJobSystem(4))
		return;
	rts::JobSystem &jobs = rts::JobSystem::instance();
	if (jobs.workerCount() <= 1)
	{
		expect(false, "failure fixture has multiple actual worker lanes");
		stopJobSystem();
		return;
	}
	rts::PartitionCollisionObjectSnapshot owner;
	makePartitionOwner(owner);
	rts::PartitionCollisionCellSnapshot cell;
	cell.occupantBegin = 0;
	cell.occupantCount = PARITY_INPUT_COUNT;
	cell.discoveryBase = 0;
	rts::PartitionCollisionOccupantSnapshot occupants[PARITY_INPUT_COUNT];
	rts::CollisionCandidate output[PARITY_INPUT_COUNT];
	rts::CollisionCandidate scratch[PARITY_INPUT_COUNT];
	for (unsigned index = 0; index != PARITY_INPUT_COUNT; ++index)
	{
		occupants[index].objectID = index % PARITY_UNIQUE_COUNT + 20;
		occupants[index].generation = index + 2;
	}
	setSentinel(output, PARITY_INPUT_COUNT);
	rts::CollisionCandidateOptions options;
	options.parallel = true;
	options.minimumGrain = 64;
	unsigned outputCount = 93;
	rts::CollisionCandidateMetrics metrics;
	// Reject the second queue publication after one accepted job. The kernel
	// must cancel/fence that partial wave before returning its serial fallback.
	rts_job_system_set_test_fault(6, 2);
	const rts::CollisionCandidateResult result =
		rts::PreparePartitionCollisionCandidates(owner, &cell, 1, occupants,
			PARITY_INPUT_COUNT, output, PARITY_INPUT_COUNT, scratch,
			PARITY_INPUT_COUNT, options, &outputCount, &metrics);
	rts_job_system_set_test_fault(0, 0);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL_FALLBACK,
		"injected JobSystem submission failure returns serial fallback");
	expect(metrics.serialFallbacks == 1,
		"injected failure records the fallback");
	expect(outputCount == 93 && isSentinel(output[0]) &&
		isSentinel(output[PARITY_INPUT_COUNT - 1]),
		"injected partition submission failure leaves output and count transactional");
	expect(jobs.outstandingJobCount() == 0,
		"injected collision failure drains accepted work");
	stopJobSystem();
}

void testInjectedAllocationFailure()
{
	if (!startJobSystem(4))
		return;
	rts::PartitionCollisionObjectSnapshot owner;
	makePartitionOwner(owner);
	rts::PartitionCollisionCellSnapshot cell;
	cell.occupantBegin = 0;
	cell.occupantCount = PARITY_INPUT_COUNT;
	cell.discoveryBase = 0;
	rts::PartitionCollisionOccupantSnapshot occupants[PARITY_INPUT_COUNT];
	rts::CollisionCandidate output[PARITY_INPUT_COUNT];
	rts::CollisionCandidate scratch[PARITY_INPUT_COUNT];
	for (unsigned index = 0; index != PARITY_INPUT_COUNT; ++index)
	{
		occupants[index].objectID = index % PARITY_UNIQUE_COUNT + 20;
		occupants[index].generation = index + 2;
	}
	setSentinel(output, PARITY_INPUT_COUNT);
	rts::CollisionCandidateOptions options;
	options.parallel = true;
	options.minimumGrain = 64;
	unsigned outputCount = 94;
	rts::CollisionCandidateMetrics metrics;
	rts_collision_candidate_set_test_allocation_failure(1);
	const rts::CollisionCandidateResult result =
		rts::PreparePartitionCollisionCandidates(owner, &cell, 1, occupants,
			PARITY_INPUT_COUNT, output, PARITY_INPUT_COUNT, scratch,
			PARITY_INPUT_COUNT, options, &outputCount, &metrics);
	rts_collision_candidate_set_test_allocation_failure(0);
	expect(result == rts::COLLISION_CANDIDATE_SERIAL_FALLBACK &&
		metrics.serialFallbacks == 1,
		"injected kernel allocation failure returns an explicit fallback");
	expect(outputCount == 94 && isSentinel(output[0]) &&
		isSentinel(output[PARITY_INPUT_COUNT - 1]),
		"partition allocation failure leaves output and count transactional");
	expect(rts::JobSystem::instance().outstandingJobCount() == 0,
		"allocation failure publishes no jobs");
	stopJobSystem();
}
#endif
}

int main(int argc, char **argv)
{
	bool localCapacity = false;
	if (!rts_test::ParseTestCapacityLane(argc, argv, &localCapacity))
	{
		fprintf(stderr,
			"Usage: core_collision_candidate_kernel_tests "
			"[--local-capacity|--external-qualification]\n");
		return 2;
	}
	rts_test::PrintTestCapacityLane(localCapacity);
	testUnsignedKey();
	testAdmissionSamplesWholeEncounterSpan();
	testOrderAndDedup();
	testTransactionalFailure();
	testPartialOverlapRejectedInSerialAndParallelModes();
	testEmptyInputAcceptsNullAndAliasedBuffers();
	testColdParallelRequestDoesNotStartWorkers();
	testOneWorkerFallbackAndCancellation();
	testPartitionOrderingGenerationAndCallbackDestruction();
#if defined(_WIN64)
	testPerformanceTokenHandoffAndCommittedStages();
	testPerformanceAbortedAndDisabledPaths();
	testReferenceTokenHandoffFromAdmittedPartition();
	testReferenceSerialOracleUsesDetachedPartitionStorage();
	testActualNativeCollisionSourceConsumer();
#endif
#if !defined(_MSC_VER) || _MSC_VER >= 1300
	testActualWorkerMatrixParity(localCapacity);
	testOwnerHelpIdentityAndParity();
	testPartitionInputLimitTransactional();
#endif
#if defined(RTS_BUILD_CORE_EXTRAS) && \
	(!defined(_MSC_VER) || _MSC_VER >= 1300)
	testInjectedSubmissionFailure();
	testInjectedAllocationFailure();
#endif
	if (failures != 0)
		return 1;
	printf("Collision candidate kernel tests passed.\n");
	return 0;
}
