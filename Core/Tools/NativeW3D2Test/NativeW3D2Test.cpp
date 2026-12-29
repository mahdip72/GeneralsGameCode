#include "Utility/CppMacros.h"
#include "nativew3d2.h"
#include "nativew3dclearcommand.h"
#include "nativew3dbufferowner.h"
#include "nativew3dtextureowner.h"
#include "Renderer/LegacyRenderState.h"
#if defined(_WIN64)
#include "Renderer/ImmutableShadowBatch.h"
#include "Renderer/DeferredSortedSprites.h"
#include "Renderer/MeshLightEnvironment.h"
#include "NativeMeshTemplates.h"
#include "NativeMeshTaskPage.h"
#include "WWMath/matrix3d.h"
#ifdef RTS_HAS_MAPPER_STREAM
#include "WWMath/matrix4.h"
#endif
#endif
#include "Renderer/LegacyFvfLayout.h"
#include "Renderer/RigidInstancingPolicy.h"
#include "Renderer/NativeW3DRenderState.h"
#include "Renderer/ThreadedRenderDevice.h"
#include "Lib/PipelineExecutionPolicy.h"
#include "Lib/NativePerformance.h"

#include <cstdio>
#include <climits>
#include <cstring>
#include <limits>
#include <new>
#include <thread>
#include <vector>
#include <windows.h>
#include "nativew3d2ready.h"

#if defined(_WIN64)
enum class TypedCase { None, Enabled, Disabled };
static TypedCase typedCase = TypedCase::None;
enum class PointCase { None, Enabled, Disabled };
static PointCase pointCase = PointCase::None;
static int fusionCase = -1;
static int warmCase = -1;
static bool rigidPage = false;
static bool rigidWriter = false;
static int lightChain = -1;
#endif

namespace rts
{
namespace render
{
// The production renderer intentionally keeps its backend device private. A
// test-only friend exposes the existing deterministic fault hook without
// widening the game-facing owner ABI or returning a backend pointer to game
// code.
class NativeW3DRecoveryTestAccess
{
public:
	static IRenderDevice *BorrowCompletionDevice(NativeW3DRenderer *renderer)
	{
		return renderer->BorrowThreadedCompletionDevice();
	}

	static RenderResult PollCompletions(NativeW3D2 *owner,
		NativeW3DSubmissionSequence wanted,
		ThreadedRenderFrameCompletion *matched)
	{
		return owner->PollThreadedCompletions(wanted, matched);
	}

	static RenderResult ServiceCompletions(NativeW3D2 *owner)
	{
		return owner->ServiceThreadedCompletions();
	}

#ifdef _WIN64
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	static void MeasureMesh(NativeW3D2 &owner)
	{
		// Enable the existing counters without publishing a diagnostic file.
		owner.m_measureMeshState = true;
	}

	static uint64_t StateEdits(const NativeW3D2 &owner) { return owner.m_streamStateEdits; }

	static bool MeshCounts(const NativeW3D2 &owner, unsigned full, unsigned partial, unsigned nested)
	{
		return owner.m_meshFull == full && owner.m_meshPartial == partial && owner.m_meshFallback == nested;
	}

	static bool WriterCounts(const NativeW3D2 &owner, unsigned written, unsigned missed, unsigned failed)
	{
		return owner.m_meshWritten == written && owner.m_meshWriterMiss == missed && owner.m_meshWriterFailed == failed;
	}

	static GameRigidMeshScope::SkinResult DrawSkin(GameRigidMeshScope &run,
		const MeshLightEnvironment *lights, bool &applied)
	{
		const auto prepared = run.PrepareSkin(lights, applied);
		return prepared == GameRigidMeshScope::SkinResult::World ? run.SubmitSkin(0, 0, 1, 0, 3) : prepared;
	}

	static bool RejectStaleMesh(NativeW3D2 &owner, bool skin)
	{
		auto &texture = owner.m_gameTextures[0];
		const GpuHandle saved = texture;
		if (!saved.isValid()) return false;
		texture = GpuHandle(saved.index(), saved.generation() == 1 ? 2 : 1);
		bool rejected;
		if (skin)
		{
			GameRigidMeshScope run;
			bool applied = false;
			rejected = DrawSkin(run, nullptr, applied) == GameRigidMeshScope::SkinResult::Submitted && !applied;
		}
		else rejected = owner.SubmitGameMesh(0, 0, 1, 0, 3) == RENDER_RESULT_INVALID_ARGUMENT;
		texture = saved;
		return rejected &&
			GetFrameFailure(&owner.m_renderer) == RENDER_RESULT_INVALID_ARGUMENT;
	}

	static bool OwnerCounts(const NativeW3D2 &owner, bool enabled, unsigned count)
	{
		const unsigned expected = enabled ? count : 0;
		return owner.m_ownerStream == enabled && (enabled || !owner.m_mapWrites) &&
			owner.m_streamMaterials == expected &&
			owner.m_streamCoordinates == expected && owner.m_streamTransforms == expected;
	}

	static bool MeshFailureLatched(const NativeW3D2 &owner)
	{
		return owner.m_gameIndexBaseVertex == 0 && !owner.m_rigidDrawBatch.Count() &&
			owner.m_rigidDrawBatch.Failure() == RENDER_RESULT_INVALID_ARGUMENT &&
			GetFrameFailure(&owner.m_renderer) == RENDER_RESULT_INVALID_ARGUMENT;
	}
#endif

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && defined(RTS_RENDERER_HAS_D3D11)
	static bool CheckTypedSetters(NativeW3D2 &owner)
	{
		const unsigned enabled = typedCase == TypedCase::Enabled;
		const auto epoch = owner.m_rigidContextEpoch;
		if (owner.m_typedState != enabled || owner.m_rigidDrawBatch.Count() != 1) return false;
		LegacyTextureStageState savedStage;
		RenderMatrix4 savedMatrix, matrix, live;
		if (!GetTrackedLegacyTextureStage(7, &savedStage) ||
			!GetTrackedLegacyTransform(LEGACY_TRANSFORM_TEXTURE7, &savedMatrix)) return false;
		matrix.values[3] = -0.0f;
		matrix.values[12] = .75f;
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_SET_TRANSFORM;
		command.value0 = GAME_TRANSFORM_TEXTURE7;
		command.input = &matrix;
		RenderResult result = RENDER_RESULT_FAILED;
		const auto attempt = [&] { return NativeW3D2::TrySubmitPinnedState(&owner, command, result); };
		const auto submit = [&] {
			const bool handled = attempt();
			return handled == enabled && (handled ? result : owner.ExecuteGameRenderCommand(command)) == RENDER_RESULT_OK;
		};
		// No outer observation or command on a malformed envelope or lost proof.
		if (attempt()) return false;
		command.inputBytes = sizeof(matrix);
		command.resource1.generation = 1;
		if (attempt()) return false;
		command.resource1.generation = 0;
		owner.m_asyncResourceFailure = true;
		const bool declined = !attempt();
		owner.m_asyncResourceFailure = false;
		auto &view = owner.m_renderer.m_state->m_ownerView;
		std::atomic<bool> stopped{false};
		const auto *operational = view.operational;
		view.operational = &stopped;
		owner.m_drawStreamBindings = true;
		const bool refused = attempt() == enabled && (!enabled || result == RENDER_RESULT_INVALID_ARGUMENT) &&
			owner.ReadPinnedBillboardView(live) == RENDER_RESULT_INVALID_ARGUMENT &&
			owner.BindPinnedTexture(0, {}) == RENDER_RESULT_INVALID_ARGUMENT && owner.m_drawStreamBindings;
		view.operational = operational;
		if (!declined || !refused || !submit() || owner.m_drawStreamBindings ||
			!GetTrackedLegacyTransform(LEGACY_TRANSFORM_TEXTURE7, &live) ||
			std::memcmp(&live, &matrix, sizeof(live))) return false;

		// A missed poll consumes this setter once through the ordinary decoder.
		command = {};
		command.type = GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE;
		command.value0 = 7;
		command.value1 = GAME_TEXTURE_STAGE_COORDINATE_INDEX;
		command.value2 = 1;
		const bool waiting = true;
		const bool *prior = view.waiting;
		view.waiting = &waiting;
		const bool serviced = submit();
		view.waiting = prior;
		command.value1 = GAME_TEXTURE_STAGE_TRANSFORM_FLAGS;
		command.value2 = GAME_TEXTURE_TRANSFORM_COUNT2;
		if (!serviced || !submit()) return false;
		command.type = GAME_RENDER_COMMAND_SET_TEXTURE_FILTERS;
		command.value1 = command.value2 = command.value3 = RENDER_TEXTURE_FILTER_POINT;
		command.value4 = command.value5 = RENDER_TEXTURE_ADDRESS_CLAMP;
		LegacyTextureStageState stage;
		const auto &c = owner.m_typedCounts;
		return submit() && GetTrackedLegacyTextureStage(7, &stage) &&
			stage.textureCoordinateIndex == 1 && stage.textureTransformCount == 2 &&
			stage.sampler.minification == RENDER_TEXTURE_FILTER_POINT &&
			stage.sampler.addressV == RENDER_TEXTURE_ADDRESS_CLAMP &&
			TrackLegacyTextureStage(7, savedStage) && TrackLegacyTransform(LEGACY_TRANSFORM_TEXTURE7, savedMatrix.values) &&
			owner.m_rigidContextEpoch == epoch && owner.m_rigidDrawBatch.Count() == 1 &&
			c.matrices == enabled && c.stages == 2 * enabled && c.filters == enabled && c.services == enabled;
	}

	static bool CheckTypedFlushAndFailure(NativeW3D2 &owner)
	{
		// The ordinary read flushes the nonempty prefix once. A malformed
		// filter still pays its own decoder rejection barrier exactly once.
		const auto epoch = owner.m_rigidContextEpoch;
		RenderMatrix4 read;
		const unsigned enabled = typedCase == TypedCase::Enabled;
		if (owner.m_typedCounts.mapperChecks != 10 * enabled || owner.m_typedCounts.services != 2 * enabled ||
			owner.m_rigidDrawBatch.Count() != 1 || owner.ReadPinnedBillboardView(read) != RENDER_RESULT_OK ||
			owner.m_rigidDrawBatch.Count() || owner.m_typedCounts.views || owner.m_rigidContextEpoch != epoch + 1 ||
			GetFrameFailure(&owner.m_renderer) != RENDER_RESULT_OK) return false;
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_SET_TEXTURE_FILTERS;
		command.value5 = static_cast<unsigned int>(RENDER_TEXTURE_ADDRESS_BORDER) + 1;
		RenderResult result = RENDER_RESULT_FAILED;
		const bool handled = NativeW3D2::TrySubmitPinnedState(&owner, command, result);
		return handled == (typedCase == TypedCase::Enabled) &&
			(handled ? result : owner.ExecuteGameRenderCommand(command)) == RENDER_RESULT_INVALID_ARGUMENT &&
			owner.m_rigidContextEpoch == epoch + 2 &&
			GetFrameFailure(&owner.m_renderer) == RENDER_RESULT_INVALID_ARGUMENT;
	}

	static bool CheckMapperStream(NativeW3D2 &owner, const NativeGameRenderOwnerScope &pin, bool tread)
	{
		if (!MapperStreamEnabled() || owner.m_rigidDrawBatch.Count() != 1) return false;
		const char *option = std::getenv("RTS_MAP_WRITES");
		const bool direct = option && !std::strcmp(option, "1");
		// The dedicated case must exercise the material continuation with
		// global direct writes off. An inactive pilot cannot satisfy it.
		if (tread && (!GameMapperStream::TreadStreamEnabled() || direct)) return false;
		if (owner.m_mapWrites != direct || owner.m_directMapWrites) return false;
		Matrix4x4 matrix(true);
		matrix[0][3] = .125f;
		matrix[0][1] = -0.0f;
		RenderMatrix4 expected, live;
		expected.values[12] = .125f;
		expected.values[4] = -0.0f;
		LegacyPipelineState pipeline;
		const auto &stage = pipeline.textureStages[0];
		auto mapped = [&](unsigned int uv, unsigned int count) {
			return GetTrackedLegacyTransform(LEGACY_TRANSFORM_TEXTURE0, &live) &&
				!std::memcmp(&live, &expected, sizeof(live)) && GetTrackedLegacyPipelineState(&pipeline) &&
				stage.textureCoordinateIndex == uv && stage.textureTransformCount == count &&
				stage.textureTransformEnable == (count != 0) && !stage.projectedCoordinates &&
				!stage.cameraSpaceNormal && !stage.cameraSpacePosition && !stage.cameraSpaceReflectionVector;
		};
		auto apply = [&] { return GameMapperStream::TryApply(0, 0, matrix); };
		if (apply()) return false; // An unrelated owner pin cannot start a mapper.
		{
			LegacyVertexMaterialState material;
			material.textureStageResetMask = 1;
			material.textureCoordinateIndex[0] = 1;
			GameMapperStream outer;
			RenderResult result = RENDER_RESULT_FAILED;
			if (!outer.TryPublish(pin, material, result) || result != RENDER_RESULT_OK ||
				GameMapperStream::TryApply(8, 0, matrix) || GameMapperStream::TryApply(0, 8, matrix))
				return false;
			// Changes during virtual matrix calculation invalidate the proof
			// before any setter is consumed, even with a live command pin.
			owner.m_asyncResourceFailure = true;
			const auto async = apply();
			owner.m_asyncResourceFailure = false;
			owner.m_gameResourcesOperational = false;
			const auto stopped = apply();
			owner.m_gameResourcesOperational = true;
			if (async || stopped || owner.m_mapperStarts) return false;
			{
				NativeGameRenderOwnerScope nested;
				GameMapperStream inner;
				const ThreadedRenderOwnerView *continuation = nullptr;
				if (!inner.TryPublish(nested, material, result, tread ? &continuation : nullptr) ||
					result != RENDER_RESULT_OK || tread != (continuation != nullptr) ||
					GameMapperStream::ApplyMapper(0, 1, matrix, continuation) != 3 || !mapped(1, 2) ||
					owner.m_treadContinuations != (tread ? 1u : 0u) ||
					(tread && owner.m_directMapWrites != 3)) return false;
			}
			// Force a service on the matrix. No subsequent setter can rely
			// on the captured stage, and no caller should replay the matrix.
			auto &view = owner.m_renderer.m_state->m_ownerView;
			const bool waiting = true;
			const auto *prior = view.waiting;
			view.waiting = &waiting;
			expected.values[12] = matrix[0][3] = .25f;
			const auto consumed = apply();
			view.waiting = prior;
			if (consumed != 1 || !mapped(1, 2) || owner.m_mapperServices != 1 ||
				owner.m_directMapWrites != (direct || tread ? 3u : 0u) ||
				owner.m_mapperComplete != 1 || owner.m_mapperMaterials != 2 ||
				owner.m_rigidDrawBatch.Count() != 1) return false;
			// Publish fresh live UV state, then draw twice with a changed
			// texture matrix. The second ordinary mesh must patch that slot.
			// A constant (0,0) UV with W=1 samples each texel in turn.
			auto &image = pipeline.textureStages[0];
			image.colorArgument1 = image.alphaArgument1 = RENDER_TEXTURE_ARG_TEXTURE;
			image.sampler.minification = image.sampler.magnification = RENDER_TEXTURE_FILTER_POINT;
			TrackLegacyPipelineState(pipeline);
			RenderMatrix4 world;
			world.values[12] = -.25f;
			if (apply() != 3 || !mapped(0, 2) || owner.FlushGameRigidDraws() != RENDER_RESULT_OK ||
				owner.SetGameWorldMatrix(world) != RENDER_RESULT_OK ||
				owner.SubmitGameMesh(0, 0, 1, 0, 3) != RENDER_RESULT_OK) return false;
			const auto patches = owner.m_mapperPatchedMeshes;
			world.values[12] = .25f;
			expected.values[12] = matrix[0][3] = .75f;
			if (apply() != 3 || !mapped(0, 2) || owner.SetGameWorldMatrix(world) != RENDER_RESULT_OK ||
				owner.SubmitGameMesh(0, 0, 1, 0, 3) != RENDER_RESULT_OK ||
				owner.m_mapperPatchedMeshes != patches + 1) return false;
		}
		return !apply() && owner.m_mapperStarts == 4 && owner.m_mapperComplete == 3 &&
			owner.m_directMapWrites == (direct ? 9u : tread ? 3u : 0u);
	}

	static bool CheckMapWriteBoundaries(NativeW3D2 &owner, const NativeGameRenderOwnerScope &pin)
	{
		// The typed-state fixture checks its own exact command totals.
		if (typedCase != TypedCase::None) return true;
		LegacyVertexMaterialState material;
		RenderResult result = RENDER_RESULT_FAILED;
		GameMapperStream stream;
		if (!stream.TryPublish(pin, material, result) || result != RENDER_RESULT_OK) return false;
		const auto writes = owner.m_directMapWrites;
		Matrix4x4 matrix(true);
		const unsigned int tiny = 1;
		std::memcpy(&matrix[1][0], &tiny, sizeof(tiny));
		owner.m_drawStreamBindings = true;
		RenderMatrix4 live;
		// The matrix must use the ordered scalar checks, but a successful
		// finite result leaves both subsequent writes eligible.
		if (GameMapperStream::TryApply(7, 1, matrix) != 3 || owner.m_drawStreamBindings ||
			!GetTrackedLegacyTransform(LEGACY_TRANSFORM_TEXTURE7, &live) ||
			std::memcmp(&live.values[1], &tiny, sizeof(tiny)) ||
			owner.m_directMapWrites != writes + (owner.m_mapWrites ? 2u : 0u)) return false;
		// An identical second publication must still dirty stage seven so
		// the next immutable mesh snapshot cannot reuse its old base proof.
		matrix[1][0] = .375f;
		for (unsigned repeat = 0; repeat < 2; ++repeat)
		{
			if (GameMapperStream::TryApply(7, 1, matrix) != 3) return false;
			LegacyMeshSnapshot snapshot;
			const auto *state = snapshot.TryAcquire();
			if (!state || state->constants.textureTransforms[7].values[1] != .375f ||
				(repeat && snapshot.PatchedTextureStages() != (1u << 7))) return false;
		}
		if (owner.m_directMapWrites != writes + (owner.m_mapWrites ? 8u : 0u)) return false;

		// Interrupt each tail setter separately. Service consumes it once
		// and stops continuation, even though the current edit succeeds.
		using Edit = NativeW3D2::MapperEdit;
		auto &view = owner.m_renderer.m_state->m_ownerView;
		const bool waiting = true;
		const auto *prior = view.waiting;
		const auto services = owner.m_mapperServices;
		const auto direct = owner.m_directMapWrites;
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE;
		command.value0 = 7;
		command.value1 = GAME_TEXTURE_STAGE_COORDINATE_INDEX;
		command.value2 = 0;
		if (owner.PreparePinnedView() != &view) return false;
		view.waiting = &waiting;
		const bool continued = owner.SubmitMapperEdit<Edit::Coordinate>(view, command);
		view.waiting = prior;
		LegacyPipelineState pipeline;
		if (continued || owner.m_mapperServices != services + 1 ||
			!GetTrackedLegacyPipelineState(&pipeline) || pipeline.textureStages[7].textureCoordinateIndex != 0)
			return false;
		pipeline.textureStages[7].textureTransformEnable = false;
		pipeline.textureStages[7].textureTransformCount = 0;
		TrackLegacyPipelineState(pipeline);
		if (owner.PreparePinnedView() != &view) return false;
		command.value1 = GAME_TEXTURE_STAGE_TRANSFORM_FLAGS;
		command.value2 = GAME_TEXTURE_TRANSFORM_COUNT2;
		view.waiting = &waiting;
		const bool finished = owner.SubmitMapperEdit<Edit::Mode>(view, command);
		view.waiting = prior;
		return !finished && owner.m_mapperServices == services + 2 &&
			owner.m_directMapWrites == direct && GetTrackedLegacyPipelineState(&pipeline) &&
			pipeline.textureStages[7].textureTransformEnable && pipeline.textureStages[7].textureTransformCount == 2 &&
			GetFrameFailure(&owner.m_renderer) == RENDER_RESULT_OK;
	}

	static bool RejectBadMapper(NativeW3D2 &owner, const NativeGameRenderOwnerScope &pin)
	{
		LegacyVertexMaterialState material;
		RenderResult result = RENDER_RESULT_FAILED;
		GameMapperStream outer;
		if (!outer.TryPublish(pin, material, result) || result != RENDER_RESULT_OK) return false;
		Matrix4x4 matrix(true);
		matrix[1][0] = std::numeric_limits<float>::infinity();
		RenderMatrix4 before, after;
		if (!GetTrackedLegacyTransform(LEGACY_TRANSFORM_TEXTURE0, &before) ||
			GameMapperStream::TryApply(0, 1, matrix) != 1 ||
			GetFrameFailure(&owner.m_renderer) != RENDER_RESULT_INVALID_ARGUMENT ||
			!GetTrackedLegacyTransform(LEGACY_TRANSFORM_TEXTURE0, &after) ||
			std::memcmp(&before, &after, sizeof(before))) return false;
		// An invalid existing projected transform rejects the UV setter.
		// The matrix was accepted, the UV write must not leak through, and
		// only the final mode setter remains for the ordinary path.
		LegacyPipelineState pipeline;
		if (!GetTrackedLegacyPipelineState(&pipeline)) return false;
		auto &stage = pipeline.textureStages[0];
		stage.projectedCoordinates = stage.textureTransformEnable = true;
		stage.textureTransformCount = 1;
		TrackLegacyPipelineState(pipeline);
		matrix[1][0] = .25f;
		if (GameMapperStream::TryApply(0, 1, matrix) != 2 ||
			!GetTrackedLegacyTransform(LEGACY_TRANSFORM_TEXTURE0, &after) || after.values[1] != .25f ||
			!GetTrackedLegacyPipelineState(&pipeline) || stage.textureCoordinateIndex != 0 ||
			!stage.projectedCoordinates || stage.textureTransformCount != 1) return false;
		GameRenderCommand tail = {};
		tail.type = GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE;
		tail.value1 = GAME_TEXTURE_STAGE_TRANSFORM_FLAGS;
		tail.value2 = GAME_TEXTURE_TRANSFORM_COUNT2;
		if (owner.ExecuteGameRenderCommand(tail) != RENDER_RESULT_OK ||
			!GetTrackedLegacyPipelineState(&pipeline) || stage.projectedCoordinates ||
			stage.textureTransformCount != 2 ||
			GetFrameFailure(&owner.m_renderer) != RENDER_RESULT_INVALID_ARGUMENT) return false;
		// Let the ordinary decoder reject a material outside the fast domain.
		material.textureCoordinateIndex[7] = 8;
		GameMapperStream invalid;
		return invalid.TryPublish(pin, material, result) && result == RENDER_RESULT_INVALID_ARGUMENT;
	}

	static bool CheckSkinSubmit(NativeW3D2 &owner)
	{
		using Result = GameRigidMeshScope::SkinResult;
		MeshLightEnvironment lights{};
		GameRigidMeshScope run;
		bool applied = false;
		const auto draw = [&] { return DrawSkin(run, &lights, applied); };
		const auto start = owner.m_rigidContextEpoch;
		const auto written = owner.m_meshWritten;
		if (owner.m_rigidDrawBatch.Count() != 1 || draw() != Result::Bypass || applied ||
			owner.m_rigidContextEpoch != start || owner.m_rigidDrawBatch.Count() != 1 ||
			owner.FlushGameRigidDraws() != RENDER_RESULT_OK) return false;

		// Force only the first light poll to miss. It consumes the empty
		// barrier exactly once and leaves the old world and lights intact.
		auto &view = owner.m_renderer.m_state->m_ownerView;
		const bool waiting = true;
		const bool *prior = view.waiting;
		view.waiting = &waiting;
		const auto declined = draw();
		view.waiting = prior;
		RenderMatrix4 identity, live;
		if (declined != Result::Flushed || applied || owner.m_rigidContextEpoch != start + 2 ||
			!GetTrackedLegacyTransform(LEGACY_TRANSFORM_WORLD, &live) || live.values[12] != -.75f ||
			draw() != Result::Written || !applied || owner.m_rigidContextEpoch != start + 3 ||
			!GetTrackedLegacyTransform(LEGACY_TRANSFORM_WORLD, &live) ||
			std::memcmp(&live, &identity, sizeof(live))) return false;

		// Invalidate each independent proof under the existing pin.
		const auto epoch = owner.m_rigidContextEpoch;
		owner.m_asyncResourceFailure = true;
		const bool async = draw() == Result::Bypass && !applied;
		owner.m_asyncResourceFailure = false;
		owner.m_gameIndexBound = false;
		const bool unbound = draw() == Result::Bypass && !applied;
		owner.m_gameIndexBound = true;
		owner.m_rigidContextEpoch = ~static_cast<uint64_t>(0);
		const bool exhausted = draw() == Result::Bypass && !applied;
		owner.m_rigidContextEpoch = epoch;
		if (!async || !unbound || !exhausted ||
			owner.BeginGameRigidDrawScope(&owner, &run) != RENDER_RESULT_OK) return false;
		const bool hinted = draw() == Result::Bypass && !applied;
		owner.EndGameRigidDrawScope();
		if (!hinted || owner.m_rigidContextEpoch != epoch) return false;

		// A nested typed world is replaced. A leased mesh snapshot forces
		// ordinary capture while preserving the outer borrow byte for byte.
		RenderMatrix4 outside;
		outside.values[12] = 4.0f;
		if (owner.SetGameWorldMatrix(outside) != RENDER_RESULT_OK ||
			DrawSkin(run, nullptr, applied) != Result::Written || applied ||
			!GetTrackedLegacyTransform(LEGACY_TRANSFORM_WORLD, &live) ||
			std::memcmp(&live, &identity, sizeof(live)) ||
			owner.SetGameWorldMatrix(outside) != RENDER_RESULT_OK) return false;
		LegacyMeshSnapshot outer;
		const auto *saved = outer.TryAcquire();
		const auto fallback = owner.m_meshFallback;
		return saved && draw() == Result::Submitted && applied &&
			owner.m_meshWritten == written + 2 && owner.m_meshFallback == fallback + 1 &&
			!std::memcmp(&saved->constants.world, &outside, sizeof(outside)) &&
			GetTrackedLegacyTransform(LEGACY_TRANSFORM_WORLD, &live) &&
			!std::memcmp(&live, &identity, sizeof(live));
	}

	static bool MeasureBillboard(NativeW3D2 &owner, bool enabled)
	{
		owner.m_billboardLane.measure = true;
		if (pointCase != PointCase::None)
		{
			if (owner.m_billboardLane.continuePoints != (pointCase == PointCase::Enabled)) return false;
			// Exercise the sampled queue without requiring a diagnostics folder.
			owner.m_billboardLane.profilePoints = true;
		}
		return owner.m_billboardLane.enabled == enabled;
	}

	static bool CheckPinnedReadiness(NativeW3D2 &owner, GpuHandle vertex, GpuHandle texture)
	{
		const auto matches = [&](bool expected) {
			return owner.IsReadyForPinnedRendering() == expected &&
				owner.IsReadyForRendering() == expected && owner.IsOperational() == expected;
		};
		if (!matches(true)) return false;
		const auto priorTarget = owner.m_activeRenderTargetKind;
		owner.m_activeRenderTargetKind = GAME_RENDER_TARGET_UNKNOWN;
		const bool rejectedTarget = matches(false);
		owner.m_activeRenderTargetKind = priorTarget;
		owner.m_gameResourcesOperational = false;
		const bool rejectedResources = matches(false);
		owner.m_gameResourcesOperational = true;
		if (!rejectedTarget || !rejectedResources || !matches(true)) return false;

		auto &table = owner.m_resources;
		NativeW3DTextureHandle image;
		NativeW3DTextureDescription description;
		if (table.AcquireTexture(texture, &image) != RENDER_RESULT_OK ||
			table.DescribeTexture(texture, &description) != RENDER_RESULT_OK) return false;
		GpuHandle empty[LEGACY_TEXTURE_STAGE_COUNT];
		NativeW3DTextureRetention pins[LEGACY_TEXTURE_STAGE_COUNT];
		const auto resourcesMatch = [&](bool expected) {
			NativeW3DBufferBinding binding;
			binding.stride = 1;
			return table.IsValid(vertex) == expected &&
				table.QueryBufferBinding(vertex, binding) == expected &&
				(binding.stride != 0) == expected &&
				table.MatchesRetainedTextures(empty, pins) == expected &&
				table.HasStableCpuTexture(image, description.descriptor) == expected;
		};
		if (!resourcesMatch(true)) return false;

		// Replace only the producer view, never the queue's actual flag.
		auto &view = owner.m_renderer.m_state->m_ownerView;
		if (!view.operational) return true;
		auto *prior = view.operational;
		auto *priorCount = view.completions;
		std::atomic<bool> live{false};
		std::atomic<unsigned int> pending{0};
		view.operational = &live;
		view.completions = &pending;
		const auto commandReady = [&] {
			const ThreadedRenderOwnerView *checked = nullptr;
			return NativeW3DRenderer::CheckCommandOwner(owner.m_resources, checked) &&
				checked == &view && owner.ReadyForPinnedCommand(false, false, checked);
		};
		const bool rejectedBackend = matches(false) && !commandReady() && resourcesMatch(false);
		live.store(true);
		pending.store(1);
		// A pending completion bars command admission. It does not turn
		// a live resource probe into another completion poll.
		const bool rejectedCompletion = matches(true) && !commandReady() && resourcesMatch(true);
		pending.store(0);
		const bool recovered = commandReady();
		view.completions = priorCount;
		view.operational = prior;
		return rejectedBackend && rejectedCompletion && recovered;
	}

	static bool CheckEffectFusion(NativeW3D2 &owner)
	{
		auto &lane = owner.m_billboardLane;
		if (lane.fusion != (fusionCase == 1) || lane.fusedShaders || lane.fusedBinds) return false;
		const bool inverted = owner.m_gameShaderCullInverted;
		constexpr unsigned bits = (1U << 14) | (1U << 4) | 2U;
		LegacyPipelineState saved, expected, actual;
		if (!GetTrackedLegacyPipelineState(&saved)) return false;
		bool published = true;
		const auto apply = [&] { return owner.TryApplyPinnedBillboardShader(bits, !inverted, published); };
		const auto epoch = owner.m_rigidContextEpoch;
		if (!lane.fusion)
			return !apply() && published && owner.m_rigidContextEpoch == epoch;

		owner.m_rigidContextEpoch = ~static_cast<uint64_t>(0);
		const bool exhausted = !apply() && published && !lane.fusedShaders;
		owner.m_rigidContextEpoch = epoch;
		if (!exhausted || !owner.PreparePinnedView()) return false;
		auto &view = owner.m_renderer.m_state->m_ownerView;
		auto *original = view.operational;
		std::atomic<bool> lost{false};
		view.operational = &lost;
		const bool rejected = apply() && !published && owner.m_rigidContextEpoch == epoch &&
			owner.m_gameShaderCullInverted == inverted;
		view.operational = original;
		if (!rejected || owner.SetGameShaderCullInverted(!inverted) != RENDER_RESULT_OK ||
			owner.ApplyGameShaderBits(bits) != RENDER_RESULT_OK || !GetTrackedLegacyPipelineState(&expected) ||
			owner.SetGameShaderCullInverted(inverted) != RENDER_RESULT_OK) return false;
		TrackLegacyPipelineState(saved);
		owner.m_drawStreamBindings = true;
		const auto start = owner.m_rigidContextEpoch;
		const bool matches = apply() && published && lane.fusedShaders == 2 &&
			owner.m_rigidContextEpoch == start + 1 && !owner.m_drawStreamBindings &&
			owner.m_gameShaderCullInverted == !inverted && GetTrackedLegacyPipelineState(&actual) &&
			rigid_instancing_detail::Equal(actual, expected);
		if (owner.SetGameShaderCullInverted(inverted) != RENDER_RESULT_OK) return false;
		TrackLegacyPipelineState(saved);
		return matches;
	}

	static bool CheckRejectedEffectBits(NativeW3D2 &owner)
	{
		// A bad bits command must retain the completed cull, publish the
		// failure, and stop after the first barrier. No draw is replayed.
		const bool inverted = owner.m_gameShaderCullInverted;
		LegacyPipelineState before, actual;
		TrackLegacyPipelineState(before);
		const auto epoch = owner.m_rigidContextEpoch;
		bool published = true;
		before.rasterizer.frontCounterClockwise = inverted;
		return owner.TryApplyPinnedBillboardShader(~0U, !inverted, published) && !published &&
			owner.m_gameFailure.hasFailure() && owner.m_rigidContextEpoch == epoch + 1 &&
			owner.m_gameShaderCullInverted == !inverted && GetTrackedLegacyPipelineState(&actual) &&
			rigid_instancing_detail::Equal(actual, before) &&
			owner.BeginGameDisplayIteration() == RENDER_RESULT_OK;
	}

	static bool CheckWarmBillboards(NativeW3D2 &owner, GameRenderHandle texture)
	{
		auto &lane = owner.m_billboardLane;
		auto *state = owner.m_renderer.m_state;
		auto &view = state->m_ownerView;
		const ThreadedRenderOwnerView *next = &view;
		RenderMatrix4 camera;
		if (lane.warm != (warmCase == 1) || lane.warmViews || lane.warmShaders ||
			lane.warmBinds || lane.warmDraws) return false;
		if (!lane.warm)
			return owner.ReadPinnedBillboardView(camera, &next) == RENDER_RESULT_OK && !next &&
				owner.BindPinnedTexture(0, texture, true, &next) == RENDER_RESULT_OK && !next;

		const bool waiting = true;
		const auto *savedWaiting = view.waiting;
		view.waiting = &waiting;
		const bool read = owner.ReadPinnedBillboardView(camera, &next) == RENDER_RESULT_OK && !next;
		if (state != owner.m_renderer.m_state) return false;
		next = &view;
		const bool bound = owner.BindPinnedTexture(0, texture, true, &next) == RENDER_RESULT_OK && !next;
		if (state != owner.m_renderer.m_state) return false;
		view.waiting = savedWaiting;
		if (!read || !bound || lane.warmViews || lane.warmBinds ||
			owner.ReadPinnedBillboardView(camera, &next) != RENDER_RESULT_OK || next != &view) return false;

		// The borrowed owner still has to observe asynchronous device loss
		// before the shader cull. No epoch can advance on that rejection.
		const auto epoch = owner.m_rigidContextEpoch;
		const auto *savedReady = view.operational;
		std::atomic<bool> lost{false};
		view.operational = &lost;
		bool published = true;
		const bool rejected = owner.TryApplyWarmShader(0, false, published, next) && !published &&
			owner.m_rigidContextEpoch == epoch;
		view.operational = savedReady;
		return rejected && lane.warmViews == 1 && lane.warmShaders == 1;
	}

	static bool CheckEffectBindService(NativeW3D2 &owner, GameRenderHandle texture)
	{
		auto &lane = owner.m_billboardLane;
		if (!lane.fusion) return !lane.fusedBinds;
		if (lane.fusedBinds != 2) return false;
		auto *state = owner.m_renderer.m_state;
		auto &view = state->m_ownerView;
		const bool waiting = true;
		const auto *original = view.waiting;
		view.waiting = &waiting;
		const auto result = owner.BindPinnedTexture(0, texture, true);
		if (state != owner.m_renderer.m_state) return false;
		view.waiting = original;
		return result == RENDER_RESULT_OK && lane.fusedBinds == 2 &&
			owner.BindPinnedTexture(0, texture, true) == RENDER_RESULT_OK && lane.fusedBinds == 3;
	}

	static bool CheckBillboardReads(NativeW3D2 &owner, bool active)
	{
		auto &lane = owner.m_billboardLane;
		if (lane.views || lane.draws || lane.barriers || lane.streams || lane.pollsMissed)
			return false; // unpinned warm-up must never certify a command
		RenderMatrix4 camera, read;
		if (!GetTrackedLegacyTransform(LEGACY_TRANSFORM_VIEW, &camera)) return false;
		const auto get = [&] {
			return typedCase == TypedCase::None ? owner.ReadGameTransform(LEGACY_TRANSFORM_VIEW, read) :
				owner.ReadPinnedBillboardView(read);
		};
		const auto readView = [&] {
			const uint64_t epoch = owner.m_rigidContextEpoch;
			owner.m_drawStreamBindings = true;
			return get() == RENDER_RESULT_OK &&
				!memcmp(camera.values, read.values, sizeof(camera.values)) &&
				!owner.m_drawStreamBindings && owner.m_rigidContextEpoch == epoch + 1;
		};
		if (!readView() || lane.views != (active ? 1U : 0U)) return false;
		const uint64_t saved = owner.m_rigidContextEpoch;
		owner.m_rigidContextEpoch = ~static_cast<uint64_t>(0);
		const bool exhausted = get() == RENDER_RESULT_OK &&
			owner.m_rigidContextEpoch == ~static_cast<uint64_t>(0);
		owner.m_rigidContextEpoch = saved;
		if (!exhausted || lane.views != (active ? 1U : 0U)) return false;
		if (!active) return true;
		// Force only the producer's empty-poll witness to decline. Actual
		// recovery must service the live device and advance the epoch once.
		auto *state = owner.m_renderer.m_state;
		auto &view = state->m_ownerView;
		const bool waiting = true;
		const bool *prior = view.waiting;
		view.waiting = &waiting;
		const bool serviced = readView();
		if (owner.m_renderer.m_state != state) return false;
		view.waiting = prior;
		return serviced && lane.pollsMissed == 1 && lane.views == 1 && readView() && lane.views == 2;
	}

	static bool BillboardCounts(const NativeW3D2 &owner, bool active, unsigned expectedDraws)
	{
		if (typedCase != TypedCase::None)
		{
			const unsigned enabled = typedCase == TypedCase::Enabled;
			const auto &c = owner.m_typedCounts;
			if (owner.m_typedState != enabled || c.views != 3 * enabled || c.services != enabled ||
				c.draws != expectedDraws * enabled || c.binds != ((enabled || fusionCase == 1) ? 2U : 0U)) return false;
		}
		const auto &lane = owner.m_billboardLane;
		if (pointCase != PointCase::None)
		{
			const bool enabled = pointCase == PointCase::Enabled;
			if (lane.continued != (enabled ? 4U : 0U) || lane.continuedStreams != (enabled ? 2U : 0U) ||
				lane.samples != (active ? 1U : 0U)) return false;
		}
		return lane.draws == (active ? expectedDraws : 0U) && lane.barriers == (active ? 4U : 0U) &&
			lane.streams == (active ? 2U : 0U) && lane.pollsMissed == (active ? 1U : 0U);
	}

	template<class Draw>
	static bool CheckPointFallbacks(NativeW3D2 &owner, Draw draw)
	{
		// A subnormal camera takes the ordinary scalar validation path.
		// Its live bits must still match and seed the new texture anchor.
		RenderMatrix4 camera;
		const unsigned int tiny = 1U;
		std::memcpy(&camera.values[12], &tiny, sizeof(tiny));
		const auto &lane = owner.m_billboardLane;
		const auto previous = lane;
		if (owner.SetGameViewMatrix(camera) != RENDER_RESULT_OK || !draw(3.f, false, &camera) ||
			owner.SetGameViewMatrix(RenderMatrix4()) != RENDER_RESULT_OK ||
			lane.barriers != previous.barriers + 1 || lane.continued != previous.continued)
			return false;

		auto *state = owner.m_renderer.m_state;
		auto &view = state->m_ownerView;
		{
			// Model a backend loss between readiness and the final slot
			// check. Swap only this producer's view of the atomic flag.
			const unsigned short indices[] = {0, 1, 2, 2, 3, 0};
			auto &sorter = owner.m_nativeSortingRenderer;
			if (owner.PreparePinnedView() != &view ||
				!sorter.CanPrepareParticlePacket(4, indices, sizeof(indices))) return false;
			LegacyBillboardSnapshot snapshot;
			const auto *held = snapshot.TryAcquire(RenderMatrix4());
			if (!held) return false;
			alignas(16) unsigned char quad[4 * 44] = {};
			std::atomic<bool> live{true};
			auto *actual = view.operational;
			view.operational = &live;
			const bool ready = owner.ReadyFromView(view);
			live.store(false);
			const bool accepted = sorter.TryStreamParticle(owner.m_renderer, owner.m_resources,
				owner.m_sortedPassIdentity, owner.m_gameRenderTargetBinding, owner.m_gameViewport,
				*held, owner.m_gameTextures, 4, quad, lane.continuePoints ? &view : nullptr);
			view.operational = actual;
			if (!ready || accepted) return false;
		}

		// With a possible floating-point trap, a warm quad still streams
		// using the original full owner checks.
		const unsigned int controls = _mm_getcsr();
		_mm_setcsr(controls & ~(_MM_MASK_DIV_ZERO | _MM_EXCEPT_DIV_ZERO));
		const bool warm = draw(3.f);
		_mm_setcsr(controls);
		if (!warm || owner.m_renderer.m_state != state || lane.streams != previous.streams + 1 ||
			lane.continued != previous.continued || lane.barriers != previous.barriers + 2) return false;

		// A missed poll must submit the offscreen quad once through the
		// ordinary path, with no continuation from the preceding draw.
		const auto before = lane;
		const auto epoch = owner.m_rigidContextEpoch;
		const bool waiting = true;
		const bool *saved = view.waiting;
		view.waiting = &waiting;
		const bool submitted = draw(3.f);
		if (owner.m_renderer.m_state != state) return false;
		view.waiting = saved;
		return submitted && owner.m_rigidContextEpoch == epoch + 2 &&
			lane.pollsMissed == before.pollsMissed + 1 && lane.draws == before.draws &&
			lane.continued == before.continued && lane.continuedStreams == before.continuedStreams;
	}
#endif

	struct ParticleCounts
	{
		unsigned long long appended, streamed;
		bool empty;
	};

	static ParticleCounts Particles(const NativeW3D2 &owner)
	{
		const auto &sorter = owner.m_nativeSortingRenderer;
		return {sorter.ParticleAppends(), sorter.ParticleStreams(), sorter.Empty()};
	}

	static NativeW3DSortedUpload SortedScratch(const NativeW3D2 &owner)
	{
		return {owner.m_sortedVertexBuffer, owner.m_sortedIndexBuffer};
	}

	static RenderResult SubmitSprite(NativeW3D2 &owner, const GameSortedIndexedTrianglesUPData &data,
		const GameRenderHandle *warmTexture = nullptr)
	{
#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11)
		if (warmTexture)
		{
			const ThreadedRenderOwnerView *next = nullptr;
			auto &lane = owner.m_billboardLane;
			if (owner.BindPinnedTexture(0, *warmTexture, true, &next) != RENDER_RESULT_OK ||
				!next || lane.warmBinds != 1 || lane.warmDraws) return RENDER_RESULT_FAILED;
			const auto epoch = owner.m_rigidContextEpoch;
			const auto result = owner.SubmitWarmBillboard(2, 4, 44, GAME_VERTEX_XYZNDUV2, data, next);
			return lane.warmDraws == 1 && owner.m_rigidContextEpoch == epoch + 2 ?
				result : RENDER_RESULT_FAILED;
		}
		if (typedCase != TypedCase::None)
			return owner.SubmitPinnedBillboard(2, 4, 44, GAME_VERTEX_XYZNDUV2, data);
#endif
		return owner.DrawGameSortedIndexedUP(2, 4, 44, GAME_VERTEX_XYZNDUV2, data, true);
	}

	static bool RejectStaleSprite(NativeW3D2 &owner, const GameSortedIndexedTrianglesUPData &data)
	{
		// A real ticket blocks retirement. Model a stale logical binding
		// with the same index without modifying the ticket or resource table.
		auto &texture = owner.m_gameTextures[0];
		const GpuHandle saved = texture;
		if (!saved.isValid()) return false;
		texture = GpuHandle(saved.index(), saved.generation() == 1 ? 2 : 1);
		const auto result = SubmitSprite(owner, data);
		texture = saved;
		return result == RENDER_RESULT_INVALID_ARGUMENT &&
			GetFrameFailure(&owner.Renderer()) == RENDER_RESULT_INVALID_ARGUMENT;
	}

	static bool ReadyForPinnedCommand(NativeW3D2 *owner)
	{
		return owner->ReadyForPinnedCommand(true);
	}

	static bool ReadyForJoinedDraw(NativeW3D2 *owner)
	{
		return owner->ReadyForPinnedCommand(true, true);
	}

	static bool TryRigidWorld(NativeW3D2 &owner, const RenderMatrix4 &world)
	{
		return owner.TrySetPinnedRigidWorld(world);
	}

	static bool CheckPinnedRigidPrefix(NativeW3D2 &owner, const void *geometry, const void *category)
	{
		const auto append = [&] {
			return owner.TryAppendPinnedRigidMesh(geometry, category, 0, 3, 1, 0, 3);
		};
		const unsigned int count = owner.m_rigidDrawBatch.Count();
		if (!count || !HasRigidHint(&owner, true, geometry, category)) return false;
		owner.EndGameRigidDrawScope();
		if (append() || owner.TrySetPinnedRigidWorld(RenderMatrix4())) return false;
		NativeGameRenderOwnerScope pin;
		if (pin.Get() != &owner || !owner.TrySetPinnedRigidWorld(RenderMatrix4()) ||
			owner.m_asyncResourceFailure || owner.m_deferredFailureSequence)
			return false;
		// New failures between the world and draw must defeat the second proof.
		owner.m_asyncResourceFailure = true;
		const bool asyncRejected = !append();
		owner.m_asyncResourceFailure = false;
		owner.m_deferredFailureSequence = 1;
		const bool deferredRejected = !append();
		owner.m_deferredFailureSequence = 0;
		const uint64_t epoch = owner.m_rigidContextEpoch;
		owner.m_rigidContextEpoch = ~static_cast<uint64_t>(0);
		const bool exhausted = !append();
		owner.m_rigidContextEpoch = epoch;
		if (!asyncRejected || !deferredRejected || !exhausted ||
			owner.TryAppendPinnedRigidMesh(category, category, 0, 3, 1, 0, 3) ||
			owner.m_rigidDrawBatch.Count() != count || !append() ||
			!HasRigidHint(&owner, false, nullptr, nullptr))
			return false;
		LegacyLightState changed;
		changed.phi = 0.25f;
		const bool split = TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, changed) && !append();
		return TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, LegacyLightState()) &&
			owner.BeginGameRigidDrawScope(geometry, category) == RENDER_RESULT_OK &&
			!append() && split && owner.m_rigidDrawBatch.Count() == count + 1 &&
			HasRigidHint(&owner, true, geometry, category);
	}

#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__))
	// Run the real writer through the same capacity, delivery, lighting
	// and failed-submission checks as the existing category path.
	static GameRigidMeshScope::LaneResult CategoryDraw(GameRigidMeshScope &scope,
		const MeshLightEnvironment *lights, const Matrix3D &world, bool &applied,
		GameRigidMeshScope::CategoryRun &run)
	{
#if !defined(_M_ARM64EC)
		if (rigidWriter) return scope.TryRunDraw(lights, world, applied, run);
#endif
		return scope.TryCategoryDraw(lights, world, applied, run);
	}

	static bool CheckDrawStream(NativeW3D2 &owner, const void *geometry, const void *category, bool enabled)
	{
		using Result = GameRigidMeshScope::LaneResult;
		auto &batch = owner.m_rigidDrawBatch;
		const auto &stats = batch.Diagnostics();
		if (owner.FlushGameRigidDraws() != RENDER_RESULT_OK || batch.Count()) return false;
		const auto hits = stats.streamedDraws, groups = stats.certifiedGroups;
		const auto before = batch.Metrics();
		const auto emitted = [&](unsigned int batches, unsigned int worlds) {
			const auto &now = batch.Metrics();
			return now.capturedDraws == before.capturedDraws + worlds &&
				now.instancedInstances == before.instancedInstances + worlds &&
				now.instancedBatches == before.instancedBatches + batches &&
				now.singletonOrdinary == before.singletonOrdinary &&
				now.unsupportedFallbacks == before.unsupportedFallbacks &&
				now.ordinaryFallbackDraws == before.ordinaryFallbackDraws;
		};
		GameRigidMeshScope run;
		GameRigidMeshScope::CategoryRun sequence{nullptr, geometry, category, 0, 3, 1, 0, 3};
		sequence.page = rigidPage;
		const auto initialWorlds = owner.m_laneWorlds, initialAppends = owner.m_laneAppends;
		const auto initial = stats;
		const bool borrow = enabled && rts::performance::IsOne(rts::performance::Option("RTS_WORLD_STREAM"));
		bool applied = false;
		const auto draw = [&](const Matrix3D &world, unsigned short triangles = 1) {
			sequence.triangles = triangles;
			return CategoryDraw(run, nullptr, world, applied, sequence);
		};
		const Matrix3D unit(true);
		// Cover the highest bit in a native group. A full prefix may not
		// consume another draw or publish any of its instances twice.
		for (unsigned int i = 0; i < RENDER_RIGID_INSTANCE_MAX; ++i)
			if (draw(unit) != Result::Appended || applied || batch.Count() != i + 1 ||
				(sequence.view != nullptr) != (borrow && i != 0)) return false;
		const auto full = hits + (enabled ? RENDER_RIGID_INSTANCE_MAX - 1U : 0U);
		if (draw(unit) != Result::World || applied || sequence.view ||
			batch.Metrics().capturedDraws != before.capturedDraws + RENDER_RIGID_INSTANCE_MAX ||
			sequence.FinishPage(run) != (rigidPage ? RENDER_RIGID_INSTANCE_MAX - 2U : 0U) ||
			sequence.FinishPage(run) || stats.streamedDraws != full ||
			owner.m_laneWorlds != initialWorlds + RENDER_RIGID_INSTANCE_MAX + 1 ||
			owner.m_laneAppends != initialAppends + RENDER_RIGID_INSTANCE_MAX ||
			stats.accepted[0] != initial.accepted[0] + RENDER_RIGID_INSTANCE_MAX ||
			stats.declarations[0] != initial.declarations[0] + RENDER_RIGID_INSTANCE_MAX ||
			stats.accepted[1] != initial.accepted[1] || stats.declarations[1] != initial.declarations[1] ||
			batch.Count() != RENDER_RIGID_INSTANCE_MAX ||
			batch.Metrics().instancedBatches != before.instancedBatches ||
			batch.Metrics().instancedInstances != before.instancedInstances ||
			owner.FlushGameRigidDraws() != RENDER_RESULT_OK || batch.Count() ||
			!emitted(1, RENDER_RIGID_INSTANCE_MAX) || owner.FlushGameRigidDraws() != RENDER_RESULT_OK ||
			!emitted(1, RENDER_RIGID_INSTANCE_MAX) ||
			stats.certifiedGroups != groups + (enabled ? 1U : 0U)) return false;

		// Model a callback re-entering typed and enveloped command dispatch
		// while this pin is still held. Reacquire even on identical bindings.
		sequence.page = rigidPage;
		if (draw(unit) != Result::Appended || owner.SetGameWorldMatrix(RenderMatrix4()) != RENDER_RESULT_OK ||
			draw(unit) != Result::Appended || stats.streamedDraws != full) return false;
		GameRenderCommand bind = {};
		bind.type = GAME_RENDER_COMMAND_SET_INDEX_BUFFER;
		const auto saved = owner.m_gameIndexBuffer;
		if (owner.ExecuteGameRenderCommand(bind) != RENDER_RESULT_OK ||
			(enabled && draw(unit) != Result::Declined) || batch.Count() != 2) return false;
		bind.resource0.index = saved.index();
		bind.resource0.generation = saved.generation();
		bind.value0 = RENDER_FORMAT_R16_UINT;
		if (owner.ExecuteGameRenderCommand(bind) != RENDER_RESULT_OK ||
			draw(unit) != Result::Appended || stats.streamedDraws != full ||
			draw(unit) != Result::Appended || stats.streamedDraws != full + (enabled ? 1U : 0U) ||
			(sequence.view != nullptr) != borrow)
			return false;
		{
			LegacyShadowSnapshot nested;
			if (!nested.TryAcquire() || draw(unit) != Result::World || applied || sequence.view || batch.Count() != 4)
				return false;
		}
		Matrix3D singular(true), invalid(true);
		singular[0].X = 0.0f;
		invalid[1].W = std::numeric_limits<float>::infinity();
		RenderMatrix4 liveWorld;
		if (draw(unit) != Result::Appended || draw(singular) != Result::World || applied ||
			!GetTrackedLegacyTransform(LEGACY_TRANSFORM_WORLD, &liveWorld) || liveWorld.values[0] != 0.0f ||
			draw(unit) != Result::Appended || draw(invalid) != Result::Declined || sequence.view ||
			draw(unit) != Result::Appended || draw(unit, 0) != Result::World || batch.Count() != 7)
			return false;
		// Changing producer rounding must restore full validation at emission.
		if (sequence.FinishPage(run)) return false;
		const unsigned int controls = _mm_getcsr();
		_mm_setcsr(controls ^ _MM_ROUND_DOWN);
		const RenderResult flushed = owner.FlushGameRigidDraws();
		_mm_setcsr(controls);
		if (flushed != RENDER_RESULT_OK || batch.Count() || !emitted(2, RENDER_RIGID_INSTANCE_MAX + 7) ||
			stats.streamedDraws != full + (enabled ? 1U : 0U) ||
			stats.certifiedGroups != groups + (enabled ? 1U : 0U)) return false;

		// The status bits matter independently of the rounding and exception
		// masks. Clear a sticky bit without executing a faulting operation.
		_mm_setcsr(controls | _MM_EXCEPT_DIV_ZERO);
		const bool built = draw(unit) == Result::Appended && draw(unit) == Result::Appended &&
			batch.Count() == 2 && (_mm_getcsr() & _MM_EXCEPT_DIV_ZERO);
		_mm_setcsr(controls & ~_MM_EXCEPT_DIV_ZERO);
		const auto cleared = owner.FlushGameRigidDraws();
		_mm_setcsr(controls);
		std::printf("DRAW_STREAM hits=%llu groups=%llu\n", stats.streamedDraws - hits,
			stats.certifiedGroups - groups);
		const bool complete = built && cleared == RENDER_RESULT_OK && !batch.Count() &&
			emitted(3, RENDER_RIGID_INSTANCE_MAX + 9) &&
			stats.streamedDraws == full + (enabled ? 2U : 0U) &&
			stats.certifiedGroups == groups + (enabled ? 1U : 0U) &&
			HasRigidHint(&owner, false, nullptr, nullptr);
		if (!complete || !borrow) return complete;

		// A pending completion must stop a warm run before either a light
		// publication or the world. Substitute only the synchronous view.
		GameRigidMeshScope warm;
		GameRigidMeshScope::CategoryRun live{nullptr, geometry, category, 0, 3, 1, 0, 3};
		live.page = rigidPage;
		Matrix3D outside(true);
		outside[0].W = 4.0f;
		const auto append = [&] { return CategoryDraw(warm, nullptr, outside, applied, live); };
		if (append() != Result::Appended || live.view || append() != Result::Appended || !live.view)
			return false;
		ThreadedRenderOwnerView pending = *live.view;
		std::atomic<unsigned int> completions{1};
		pending.completions = &completions;
		live.view = &pending;
		MeshLightEnvironment empty{};
		const auto lights = owner.m_laneLights, worlds = owner.m_laneWorlds;
		if (CategoryDraw(warm, &empty, outside, applied, live) != Result::Declined || applied || live.view ||
			owner.m_laneLights != lights || owner.m_laneWorlds != worlds || batch.Count() != 2 ||
			append() != Result::Appended || live.view || append() != Result::Appended || !live.view)
			return false;
		// Re-entry through a typed command invalidates a live borrow. It
		// must not poll this stale view, even if bindings remain identical.
		live.view = &pending;
		if (owner.SetGameWorldMatrix(RenderMatrix4()) != RENDER_RESULT_OK ||
			append() != Result::Appended || live.view || append() != Result::Appended || !live.view)
			return false;
		live.triangles = 0;
		return append() == Result::World && !live.view && !live.FinishPage(warm) && batch.Count() == 6 &&
			owner.FlushGameRigidDraws() == RENDER_RESULT_OK && !batch.Count() &&
			emitted(4, RENDER_RIGID_INSTANCE_MAX + 15);
	}

	// CheckPackedPrefixes already warmed the light-run allocation. Retain
	// one pin through both promotions and a fresh append after each.
	static bool CheckMixedDrawStream(NativeW3D2 &owner, const void *geometry, const void *category,
		bool enabled, bool lit, bool badTail)
	{
		using Result = GameRigidMeshScope::LaneResult;
		auto &batch = owner.m_rigidDrawBatch;
		if (batch.Count() || batch.Failure() != RENDER_RESULT_OK ||
			!TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, LegacyLightState())) return false;
		const auto before = batch.Metrics();
		const auto &stats = batch.Diagnostics();
		const auto hits = stats.streamedDraws, groups = stats.certifiedGroups;
		const auto starts = stats.packedStarts, promotions = stats.packedPromotions;
		const auto continued = owner.m_laneContinuations;
		const unsigned int count = badTail ? 6U : 5U;
		const unsigned int promoted = lit ? 2U : 1U;
		{
			GameRigidMeshScope run;
			GameRigidMeshScope::CategoryRun sequence{nullptr, geometry, category, 0, 0, 1, 0, 3};
			sequence.page = rigidPage;
			Matrix3D world(true);
			const auto append = [&](const void *key, unsigned short start, float x) {
				world[0].W = x;
				sequence.geometry = key;
				sequence.startIndex = start;
				bool applied = true;
				return CategoryDraw(run, nullptr, world, applied, sequence) == Result::Appended && !applied;
			};
			// The starter and light change use the degenerate range. The
			// first promotion is off screen. Only the two streamed worlds
			// can produce the two green triangles in the capture.
			LegacyLightState changed;
			changed.phi = 0.25f;
			if (!append(geometry, 0, 0.5f) || !append(category, 3, 4.0f) || sequence.view ||
				stats.packedPromotions != promotions + 1 || !append(category, 3, 0.0f) ||
				stats.streamedDraws != hits + (enabled ? 1U : 0U) ||
				(lit && !TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, changed)) ||
				!append(geometry, 0, 0.5f) || (lit && sequence.view) ||
				stats.packedPromotions != promotions + promoted ||
				!append(category, 3, 1.0f) ||
				(!rigidPage && stats.streamedDraws != hits + (enabled ? 4U - promoted : 0U)))
				return false;
			// Valid triangle shape, but the six-index buffer ends at index 5.
			// Capture owns the tail until native submission validates its bytes.
			if (badTail && !append(geometry, 6, 0.5f)) return false;
			// A light promotion ends the previous borrow. The next draw
			// restores it. A subsequent invalid byte range is still captured.
			const unsigned int direct = (lit ? 0U : 2U) + (badTail ? 1U : 0U);
			if (sequence.FinishPage(run) != (rigidPage ? direct : 0U)) return false;
			world[0].W = 4.0f;
		}
		if (batch.Count() != count || owner.m_laneContinuations != continued + count - 1 ||
			stats.packedStarts != starts + 1 || stats.packedPromotions != promotions + promoted ||
			stats.streamedDraws != hits + (enabled ? count - 1 - promoted : 0U) ||
			!TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, LegacyLightState()) ||
			owner.SetGameWorldMatrix(RenderMatrix4()) != RENDER_RESULT_OK) return false;
		const auto expected = badTail ? RENDER_RESULT_INVALID_ARGUMENT : RENDER_RESULT_OK;
		const auto verify = [&] {
			const auto &now = batch.Metrics();
			return !batch.Count() && batch.Failure() == expected &&
				GetFrameFailure(&owner.Renderer()) == expected &&
				stats.certifiedGroups == groups + (enabled ? 1U : 0U) &&
				now.capturedDraws == before.capturedDraws + count &&
				now.instancedInstances == before.instancedInstances + (badTail ? 0U : count) &&
				now.instancedBatches == before.instancedBatches + (badTail ? 0U : 1U) &&
				now.singletonOrdinary == before.singletonOrdinary &&
				now.ordinaryFallbackDraws == before.ordinaryFallbackDraws &&
				now.unsupportedFallbacks == before.unsupportedFallbacks &&
				now.rejectedDraws == before.rejectedDraws;
		};
		return owner.FlushGameRigidDraws() == expected && verify() &&
			owner.FlushGameRigidDraws() == expected && verify();
	}

	static bool CheckRigidPage(NativeW3D2 &owner, const void *geometry, const void *category)
	{
		using Result = GameRigidMeshScope::LaneResult;
		using Counter = GameRigidDrawBatch::AdmissionDiagnostics;
		uint64_t saturated = ~static_cast<uint64_t>(0) - 2;
		Counter::Add(saturated, 3);
		if (saturated != ~static_cast<uint64_t>(0)) return false;
		auto &batch = owner.m_rigidDrawBatch;
		const auto &stats = batch.Diagnostics();
		LegacyLogicalState before;
		if (batch.Count() || !GetTrackedLegacyLogicalState(&before)) return false;
		const auto lights = owner.m_laneLights, worlds = owner.m_laneWorlds;
		const auto captured = batch.Metrics().capturedDraws;
		const auto written = stats.streamedDraws, checked = stats.streamedWorlds;
		MeshLightEnvironment empty{};
		GameRigidMeshScope scope;
		GameRigidMeshScope::CategoryRun page{nullptr, geometry, category, 0, 3, 1, 0, 3};
		page.page = true;
		Matrix3D world(true);
		world[1].W = -0.0f;
		bool applied = false;
		for (unsigned int i = 0; i < 6; ++i)
		{
			world[0].W = 4.0f + i; // offscreen
			// The fourth draw misses only the sufficient determinant bound.
			// Ordinary validation accepts it but cannot extend the borrow.
			world[2].Z = i == 3 ? 1.0f / 2048.0f : 1.0f;
			if (CategoryDraw(scope, nullptr, world, applied, page) != Result::Appended ||
				applied || batch.Count() != i + 1 ||
				(page.view != nullptr) != (i != 0 && i != 3) ||
				batch.Metrics().capturedDraws != captured + i + 1) return false;
		}
		// An uncommitted slot may contain exceptional bytes. Reject the
		// world after the light, preserve the last live world and emit six.
		world[0].X = std::numeric_limits<float>::infinity();
		RenderMatrix4 live, expected;
		expected.values[12] = 9.0f;
		expected.values[13] = -0.0f;
		if (CategoryDraw(scope, &empty, world, applied, page) != Result::Declined ||
			!applied || page.view || batch.Count() != 6 ||
			page.FinishPage(scope) != 2 || owner.m_laneLights != lights + 1 ||
			owner.m_laneWorlds != worlds + 6 || stats.streamedDraws != written + 4 ||
			stats.streamedWorlds != checked + 5 || !GetTrackedLegacyTransform(LEGACY_TRANSFORM_WORLD, &live) ||
			std::memcmp(&live, &expected, sizeof(live)) || owner.FlushGameRigidDraws() != RENDER_RESULT_OK ||
			batch.Count() || batch.Metrics().capturedDraws != captured + 6) return false;
		TrackValidatedLegacyLightEnvironment(before.constants.globalAmbient, before.constants.lights);
		return TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, before.constants.world.values);
	}

	static bool CheckLightChain(NativeW3D2 &owner, const void *geometry, const void *category)
	{
		struct Source {
			Vector3 ray{0.0f, 0.0f, 1.0f};
			int Get_Light_Count() const { return 1; }
			Vector3 Get_Equivalent_Ambient() const { return Vector3(0, 0, 0); }
			Vector3 Get_Light_Direction(int) const { return ray; }
			Vector3 Get_Light_Diffuse(int) const { return Vector3(1, 1, 1); }
			bool isPointLight(int) const { return false; }
			Vector3 getPointCenter(int) const { return ray; }
			Vector3 getPointAmbient(int) const { return ray; }
			Vector3 getPointDiffuse(int) const { return ray; }
			float getPointIrad(int) const { return 1; }
			float getPointOrad(int) const { return 2; }
		} source;
		using Result = GameRigidMeshScope::LaneResult;
		auto &batch = owner.m_rigidDrawBatch;
		const auto &stats = batch.Diagnostics();
		const auto chains = stats.lightChains;
		LegacyLogicalState before, live;
		if (batch.Count() || !GetTrackedLegacyLogicalState(&before)) return false;
		GameRigidMeshScope scope;
		GameRigidMeshScope::CategoryRun run{nullptr, geometry, category, 0, 3, 1, 0, 3};
		run.page = rigidPage;
		Matrix3D world(true);
		MeshLightEnvironment inputs[2];
		bool applied = false;
		// Different addresses with the same active bytes. The starter and
		// first continuation have no prior category view to borrow.
		for (unsigned i = 0; i < 4; ++i)
		{
			world[0].W = 4.0f + i;
			if (CategoryDraw(scope, inputs[i & 1].Capture(&source), world, applied, run) != Result::Appended ||
				!applied || batch.Count() != i + 1 || (run.view != nullptr) != (i != 0) ||
				!GetTrackedLegacyLogicalState(&live) || live.constants.world.values[12] != world[0].W ||
				!live.constants.lights[0].enabled || live.constants.lights[0].direction.z != -1.0f) return false;
		}
		const auto expected = chains + (lightChain ? 2U : 0U);
		if (stats.lightChains != expected) return false;
		// A live lease blocks reuse even on identical bytes. Only the
		// light and world retire, and the immutable prefix stays intact.
		{
			LegacyShadowSnapshot lease;
			const auto *snapshot = lease.TryAcquire();
			world[0].W = 8.0f;
			if (!snapshot || CategoryDraw(scope, &inputs[0], world, applied, run) != Result::World ||
				!applied || run.view || snapshot->constants.world.values[12] != 7.0f ||
				!GetTrackedLegacyLogicalState(&live) || live.constants.world.values[12] != 8.0f ||
				batch.Count() != 4 || stats.lightChains != expected) return false;
		}
		if (run.FinishPage(scope) != (rigidPage ? 2U : 0U) ||
			owner.FlushGameRigidDraws() != RENDER_RESULT_OK || batch.Count()) return false;
		TrackValidatedLegacyLightEnvironment(before.constants.globalAmbient, before.constants.lights);
		return TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, before.constants.world.values);
	}

	static bool CheckPackedPrefixes(NativeW3D2 &owner, const void *geometry, const void *category,
		bool enabled, int drawMode)
	{
		using Result = GameRigidMeshScope::LaneResult;
		if (!owner.Renderer().SupportsLitRigidRanges()) return false;
		owner.EndGameRigidDrawScope();
		if (drawMode >= 0 && !CheckDrawStream(owner, geometry, category, drawMode == 1)) return false;
		if (rigidPage && !CheckRigidPage(owner, geometry, category)) return false;
		if (lightChain >= 0 && !CheckLightChain(owner, geometry, category)) return false;
		auto &batch = owner.m_rigidDrawBatch;
		const auto &stats = batch.Diagnostics();
		const auto starts = stats.packedStarts;
		const auto promotions = stats.packedPromotions;
		const Matrix3D world(true);
		const auto draw = [&](const void *polygon, unsigned short start, bool packed) {
			GameRigidMeshScope scope;
			bool applied = true;
			const auto result = scope.TryLaneDraw(nullptr, world, applied, polygon, category, 0, start, 1, 0, 3);
			if (applied || result != (packed ? Result::Appended : Result::World)) return false;
			if (!packed) scope.Draw(polygon, category, 0, start, 1, 0, 3);
			return !owner.m_gameIndexBaseVertex && HasRigidHint(&owner, false, nullptr, nullptr);
		};
		for (int pass = 0; pass < 2; ++pass)
		{
			if (owner.FlushGameRigidDraws() != RENDER_RESULT_OK || batch.Count()) return false;
			owner.m_gameIndexBaseVertex = 1;
			{
				// No empty-prefix shortcut may steal an outstanding lease.
				LegacyShadowSnapshot lease;
				bool applied = true;
				if (!lease.TryAcquire() || GameRigidMeshScope().TryLaneDraw(nullptr, world, applied,
					geometry, category, 0, 3, 1, 0, 3) != Result::World || applied ||
					batch.Count() || owner.m_gameIndexBaseVertex != 1) return false;
			}
			// The second range uses the other three initialized indices.
			// Only the first lighting promotion needs a cold allocation.
			LegacyLightState changed;
			changed.phi = 0.125f;
			if (!draw(geometry, 3, enabled) || batch.Count() != 1 ||
				!draw(category, 0, enabled) || batch.Count() != 2 ||
				!TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, changed) ||
				!draw(geometry, 3, enabled && pass != 0) || batch.Count() != 3 ||
				!TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, LegacyLightState())) return false;
		}
		std::printf("RIGID_PACK starts=%llu promotions=%llu\n",
			stats.packedStarts - starts, stats.packedPromotions - promotions);
		// Keep the second owned prefix queued for the shadow ordering and pixel checks.
		return stats.packedStarts - starts == (enabled ? 2U : 0U) &&
			stats.packedPromotions - promotions == (enabled ? 3U : 0U) &&
			owner.BeginGameRigidDrawScope(geometry, category) == RENDER_RESULT_OK;
	}

	static bool CheckStreamedWorlds(NativeW3D2 &owner, const void *geometry)
	{
		if (!owner.m_renderer.BorrowMeshOwnerView()) return false;
		bool refused = false;
		std::thread worker([&] { refused = !owner.m_renderer.BorrowMeshOwnerView(); });
		worker.join();
		if (!refused) return false;

		// A borrowed view is not a positive readiness result. Change each
		// field separately without disturbing the real producer's queue.
		bool waiting = false;
		std::atomic<unsigned int> completions{0};
		std::atomic<bool> operational{true}, rigid{true};
		ThreadedRenderOwnerView view;
		view.waiting = &waiting;
		view.completions = &completions;
		view.operational = &operational;
		view.rigid = &rigid;
		const auto poll = [&](bool requireRigid) { return NativeW3DRenderer::PollOwnerView(view, requireRigid); };
		if (!poll(true)) return false;
		waiting = true;
		if (poll(false)) return false;
		waiting = false;
		completions = 1;
		if (poll(false)) return false;
		completions = 0;
		operational = false;
		if (poll(false)) return false;
		operational = true;
		rigid = false;
		if (!poll(false) || poll(true)) return false;

		LegacyLogicalState before, after;
		if (!GetTrackedLegacyLogicalState(&before)) return false;
		using Result = GameRigidMeshScope::LaneResult;
		GameRigidMeshScope run;
		GameRigidMeshScope::CategoryRun sequence{nullptr, geometry, geometry, 0, 3, 1, 0, 3};
		bool applied = true;
		const auto draw = [&](const Matrix3D &world, const MeshLightEnvironment *light = nullptr) {
			return run.TryCategoryDraw(light, world, applied, sequence);
		};
		const auto &stats = owner.m_rigidDrawBatch.Diagnostics();
		const auto hits = stats.streamedWorlds;
		const auto count = owner.m_rigidDrawBatch.Count();
		Matrix3D unit(true), small(true), singular(true), invalid(true);
		small[0].W = -0.0f;
		small[2].Z = 1.0f / 2048.0f; // Below the cheap bound, above the ordinary inverse threshold.
		singular[0].X = 0.0f;
		singular[1].W = 0.125f;
		invalid[0].W = std::numeric_limits<float>::infinity();
		RenderMatrix4 expected, live;
		expected.values[12] = -0.0f;
		expected.values[10] = small[2].Z;
		if (draw(unit) != Result::Appended || applied || stats.streamedWorlds != hits ||
			draw(small) != Result::Appended || applied || stats.streamedWorlds != hits + 1 ||
			!GetTrackedLegacyTransform(LEGACY_TRANSFORM_WORLD, &live) ||
			std::memcmp(&live, &expected, sizeof(live))) return false;
		// This publishes the world but leaves the draw for normal handling.
		if (draw(singular) != Result::World || applied || stats.streamedWorlds != hits + 1 ||
			owner.m_rigidDrawBatch.Count() != count + 2 ||
			!GetTrackedLegacyTransform(LEGACY_TRANSFORM_WORLD, &live) ||
			live.values[0] != 0.0f || live.values[13] != 0.125f) return false;
		// A nested shadow lease must block even a clean continuation.
		// Publication still changes only the live world.
		if (draw(unit) != Result::Appended || applied) return false;
		{
			LegacyShadowSnapshot lease;
			const auto *snapshot = lease.TryAcquire();
			if (!snapshot || draw(small) != Result::World || applied ||
				snapshot->constants.world.values[10] != 1.0f ||
				!GetTrackedLegacyTransform(LEGACY_TRANSFORM_WORLD, &live) ||
				std::memcmp(&live, &expected, sizeof(live)) ||
				owner.m_rigidDrawBatch.Count() != count + 3 || stats.streamedWorlds != hits + 1)
				return false;
		}
		// Re-enter through the full gate, then reject a non-finite world
		// after retiring the light. The previous world stays published.
		MeshLightEnvironment empty{};
		const auto lights = owner.m_laneLights;
		const bool ok = draw(unit) == Result::Appended && !applied &&
			draw(invalid, &empty) == Result::Declined && applied && owner.m_laneLights == lights + 1 &&
			owner.m_rigidDrawBatch.Count() == count + 4 && stats.streamedWorlds == hits + 1 &&
			GetTrackedLegacyLogicalState(&after) && !after.constants.lights[0].enabled &&
			!std::memcmp(&before.constants.world, &after.constants.world, sizeof(RenderMatrix4));
		TrackValidatedLegacyLightEnvironment(before.constants.globalAmbient, before.constants.lights);
		return ok;
	}
#endif

	static bool CheckJoinedRigidPrefix(NativeW3D2 &owner, const void *geometry, const void *category,
		bool expectJoin, bool expectStream)
	{
		const auto draw = [&](const void *key) {
			return owner.TrySubmitJoinedRigidMesh(geometry, key, 0, 3, 1, 0, 3);
		};
		const unsigned int count = owner.m_rigidDrawBatch.Count();
		const uint64_t joined = owner.m_joinedRigidDraws;
		if (!count || !HasRigidHint(&owner, true, geometry, category) ||
			owner.m_asyncResourceFailure || owner.m_deferredFailureSequence)
			return false;
		owner.EndGameRigidDrawScope();
		const bool unpinned = !draw(category);
		NativeGameRenderOwnerScope pin;
		bool ok = unpinned && !draw(nullptr) &&
			!owner.TrySubmitJoinedRigidMesh(geometry, category, UINT_MAX, 3, 1, 0, 3) &&
			!owner.TrySubmitJoinedRigidMesh(geometry, category, 0, 3, 0, 0, 3);
		if (!owner.Renderer().IsThreaded())
			ok = ok && !draw(category) && owner.m_joinedRigidDraws == joined &&
				owner.m_rigidDrawBatch.Count() == count;
		else
		{
			ok = ok && pin.Get() == &owner && owner.TrySetPinnedRigidWorld(RenderMatrix4());
			owner.m_asyncResourceFailure = true;
			const bool asyncRejected = !draw(category);
			owner.m_asyncResourceFailure = false;
			owner.m_deferredFailureSequence = 1;
			const bool deferredRejected = !draw(category);
			owner.m_deferredFailureSequence = 0;
			ok = ok && asyncRejected && deferredRejected && owner.m_joinedRigidDraws == joined &&
				owner.m_rigidDrawBatch.Count() == count && HasRigidHint(&owner, false, nullptr, nullptr);
			// A new category forces the normal capture handler, then the same
			// geometry extends it using the compact range. Both retire the hint.
			ok = ok && draw(geometry) && owner.m_rigidDrawBatch.Count() == 1 &&
				HasRigidHint(&owner, false, nullptr, nullptr);
			const uint64_t appends = owner.m_pinnedRigidAppends;
			owner.m_gameIndexBaseVertex = 1;
			ok = ok && draw(geometry) && owner.m_gameIndexBaseVertex == 0 &&
				owner.m_pinnedRigidAppends == appends + 1 && owner.m_rigidDrawBatch.Count() == 2 &&
				HasRigidHint(&owner, false, nullptr, nullptr) &&
				draw(category) && owner.m_rigidDrawBatch.Count() == 1 &&
				owner.m_joinedRigidDraws == joined + 3;
			// Compare the public mesh scope in separate processes with the
			// same warm prefix. The first draw appends, then a category
			// boundary takes the full handler with its temporary hint.
			const uint64_t worldsBefore = owner.m_pinnedRigidWorlds;
			const uint64_t appendsBefore = owner.m_pinnedRigidAppends;
			const uint64_t joinedBefore = owner.m_joinedRigidDraws;
			const Matrix3D world(true);
#if defined(_M_X64) || defined(__x86_64__)
			const bool lane = expectJoin && MeshLanesEnabled();
			if (expectStream && !lane) return false;
			const auto streamBefore = owner.m_rigidDrawBatch.Diagnostics().streamedWorlds;
			const auto cleanBefore = owner.m_rigidDrawBatch.Diagnostics().laneWorlds;
			const auto laneBefore = owner.m_laneWorlds;
#endif
			for (unsigned int i = 0; i < 3; ++i)
			{
#if defined(_M_X64) || defined(__x86_64__)
				if (lane)
				{
					GameRigidMeshScope scope;
					bool applied = true;
					if (!scope.TryLane(nullptr, world, applied) || applied) return false;
					scope.Draw(geometry, i == 1 ? geometry : category, 0, 3, 1, 0, 3);
				}
				else
#endif
				{
					GameRigidMeshScope scope(world);
					scope.Draw(geometry, i == 1 ? geometry : category, 0, 3, 1, 0, 3);
				}
				ok = ok && owner.m_rigidDrawBatch.Count() == (i ? 1U : 2U) &&
					HasRigidHint(&owner, false, nullptr, nullptr);
			}
			const uint64_t worlds = owner.m_pinnedRigidWorlds - worldsBefore;
			const uint64_t appended = owner.m_pinnedRigidAppends - appendsBefore;
			const uint64_t consumed = owner.m_joinedRigidDraws - joinedBefore;
#if defined(_M_X64) || defined(__x86_64__)
			if (lane)
			{
				ok = ok && owner.m_laneWorlds == laneBefore + 3 &&
					owner.m_rigidDrawBatch.Diagnostics().laneWorlds == cleanBefore + 1;
				// The category may continue on the same pin only after a
				// callback-free append. A boundary leaves just the draw.
				using Result = GameRigidMeshScope::LaneResult;
				const auto fastBefore = owner.m_laneAppends;
				const auto reusedBefore = owner.m_laneContinuations;
				{
					GameRigidMeshScope run;
					bool applied = true;
					const auto submit = [&](const void *key) {
						return run.TryLaneDraw(nullptr, world, applied, geometry, key, 0, 3, 1, 0, 3);
					};
					if (submit(category) != Result::Appended || applied ||
						submit(category) != Result::Appended || applied ||
						submit(geometry) != Result::World || applied ||
						owner.m_rigidDrawBatch.Count() != 3 ||
						owner.m_laneAppends != fastBefore + 2 ||
						owner.m_laneContinuations != reusedBefore + 2)
						return false;
					run.Draw(geometry, geometry, 0, 3, 1, 0, 3);
				}
				ok = ok && owner.m_rigidDrawBatch.Count() == 1 &&
					HasRigidHint(&owner, false, nullptr, nullptr);
				const auto hits = owner.m_rigidDrawBatch.Diagnostics().streamedWorlds - streamBefore;
				std::printf("WORLD_STREAM clean_continuations=%llu\n", hits);
				if (hits != (expectStream ? 1U : 0U)) return false;
#if defined(RTS_RENDERER_HAS_D3D11)
				if (expectStream && !CheckStreamedWorlds(owner, geometry)) return false;
#endif
				// The owner can reject before lighting or after it. Only the
				// latter must retire the light command on ordinary fallback.
				LegacyLogicalState before, after;
				if (!GetTrackedLegacyLogicalState(&before)) return false;
				MeshLightEnvironment empty{};
				const auto priorLights = owner.m_laneLights;
				bool applied = true;
				owner.m_asyncResourceFailure = true;
				const bool declined = !owner.TrySetMeshLane(&empty, RenderMatrix4(), applied) &&
					GameRigidMeshScope().TryLaneDraw(&empty, world, applied, geometry, category,
						0, 3, 1, 0, 3) == Result::Declined;
				owner.m_asyncResourceFailure = false;
				ok = ok && declined && !applied && owner.m_laneLights == priorLights;
				RenderMatrix4 invalid;
				invalid.values[12] = std::numeric_limits<float>::infinity();
				ok = ok && !owner.TrySetMeshLane(&empty, invalid, applied) && applied &&
					owner.m_laneLights == priorLights + 1 && GetTrackedLegacyLogicalState(&after) &&
					!after.constants.lights[0].enabled && after.constants.globalAmbient.x == 0.f &&
					!std::memcmp(&before.constants.world, &after.constants.world, sizeof(RenderMatrix4));
				TrackValidatedLegacyLightEnvironment(before.constants.globalAmbient, before.constants.lights);
			}
#endif
			std::printf("RIGID_JOIN pinned_worlds=%llu pinned_appends=%llu joined_draws=%llu\n",
				worlds, appended, consumed);
			ok = ok && worlds == 3 && appended == 1 && consumed == (expectJoin ? 3U : 0U);
		}
		return owner.BeginGameRigidDrawScope(geometry, category) == RENDER_RESULT_OK &&
			!draw(category) && HasRigidHint(&owner, true, geometry, category) && ok;
	}

	static bool CheckJoinedDrawRejection(NativeW3D2 &owner, const void *geometry, const void *category,
		bool expectJoin)
	{
		const uint64_t rejected = owner.m_rigidDrawBatch.Metrics().rejectedDraws;
		const uint64_t joined = owner.m_joinedRigidDraws;
		// The retained XYZ declaration requires ordinary dispatch. Its six
		// vertices cannot cover base 4 plus three vertices. Count capture
		// attempts to detect accidental replay after this admitted failure.
		{
			const Matrix3D world(true);
			GameRigidMeshScope scope(world);
			scope.Draw(geometry, category, 4, 3, 1, 0, 3);
		}
		return owner.m_gameIndexBaseVertex == 4 && !owner.m_rigidDrawBatch.Count() &&
			HasRigidHint(&owner, false, nullptr, nullptr) &&
			owner.m_rigidDrawBatch.Metrics().rejectedDraws == rejected + 1 &&
			owner.m_joinedRigidDraws == joined + (expectJoin ? 1U : 0U) &&
			GetFrameFailure(&owner.Renderer()) == RENDER_RESULT_INVALID_ARGUMENT;
	}

	static bool CheckLiveCommandReadiness(NativeW3D2 &owner)
	{
		if (!owner.Resources().IsOwnerThread() || owner.m_rigidDrawBatch.Count() ||
			owner.m_asyncResourceFailure || owner.m_deferredFailureSequence ||
			!owner.ReadyForPinnedCommand(true))
			return false;
		owner.m_asyncResourceFailure = true;
		const bool rejectedAsync = !owner.ReadyForPinnedCommand(false);
		owner.m_asyncResourceFailure = false;
		owner.m_deferredFailureSequence = 1;
		const bool rejectedDeferred = !owner.ReadyForPinnedCommand(false);
		owner.m_deferredFailureSequence = 0;

		// Empty batches still have an epoch side effect. At exhaustion the
		// virtual hint teardown must also force fresh ownership validation.
		const uint64_t savedEpoch = owner.m_rigidContextEpoch;
		owner.m_rigidContextEpoch = 7;
		bool recheck = true;
		const bool ordinary = owner.FlushRigidForCommand(recheck) == RENDER_RESULT_OK &&
			owner.m_rigidContextEpoch == 8 && recheck == !NativeW3DOwnerQueue::InlineReadyEnabled();
		owner.m_rigidContextEpoch = ~static_cast<uint64_t>(0);
		recheck = true;
		const bool exhausted = owner.FlushRigidForCommand(recheck) == RENDER_RESULT_OK && recheck;
		owner.m_rigidContextEpoch = savedEpoch;
		return ordinary && exhausted && rejectedAsync && rejectedDeferred &&
			owner.ReadyForPinnedCommand(true);
	}
#endif

	static NativeW3DSubmissionSequence DeferredFailure(NativeW3D2 *owner)
	{
		return owner->m_deferredFailureSequence;
	}

	static void RecordFrameFailure(NativeW3DRenderer *renderer, RenderResult result)
	{
		renderer->RecordFrameFailure(result);
	}

	static RenderResult GetFrameFailure(const NativeW3DRenderer *renderer)
	{
		return renderer == 0 ? RENDER_RESULT_INVALID_ARGUMENT :
			renderer->m_frameFailure;
	}

	static void SetFacadeFrameOpen(NativeW3DRenderer *renderer, bool open)
	{
		if (renderer != 0)
			renderer->m_frameOpen = open;
	}

	static RenderResult ConfigureResourceFault(NativeW3DRenderer *renderer,
		RenderResourceFaultPoint point, unsigned int failOnInvocation,
		RenderResult result)
	{
		if (renderer == 0 || renderer->m_state == 0)
			return RENDER_RESULT_INVALID_ARGUMENT;
		IRenderDevice *device = renderer->m_state->Device();
		return device == 0 ? RENDER_RESULT_INVALID_ARGUMENT :
			device->configureResourceFaultInjection(point, failOnInvocation,
				result);
	}

	static RenderResult GetResourceStatistics(NativeW3DRenderer *renderer,
		RenderResourceStatistics *statistics)
	{
		if (renderer == 0 || renderer->m_state == 0)
			return RENDER_RESULT_INVALID_ARGUMENT;
		IRenderDevice *device = renderer->m_state->Device();
		return device == 0 ? RENDER_RESULT_INVALID_ARGUMENT :
			device->getDebugResourceStatistics(statistics);
	}

#if defined(_WIN64)
	static bool SupportsImmutableShadows(NativeW3DRenderer &renderer)
	{
		return renderer.m_state && renderer.m_state->Device() &&
			renderer.m_state->Device()->supportsImmutableShadowBatch();
	}
#endif
	static bool IsThreaded(NativeW3DRenderer *renderer)
	{
		return renderer != 0 && renderer->m_state != 0 &&
			IsThreadedRenderDevice(renderer->m_state->Device());
	}

	static bool PopulateGpuOnlyTexture(NativeW3DRenderer *renderer)
	{
		if (renderer == 0 || renderer->m_state == 0)
			return false;
		IRenderDevice *device = renderer->m_state->Device();
		RenderBackBufferInfo info;
		if (device == 0 || device->getBackBufferInfo(&info) != RENDER_RESULT_OK)
			return false;
		TextureDescriptor descriptor;
		descriptor.width = info.width;
		descriptor.height = info.height;
		descriptor.mipCount = 1;
		descriptor.arrayCount = 1;
		descriptor.dimension = RENDER_TEXTURE_2D;
		descriptor.format = info.format;
		descriptor.binding = RENDER_TEXTURE_SHADER_RESOURCE;
		descriptor.usage = RENDER_USAGE_DEFAULT;
		GpuHandle texture;
		if (device->createTexture(descriptor, 0, 0, &texture) != RENDER_RESULT_OK ||
			!texture.isValid() || renderer->BeginFrame() != RENDER_RESULT_OK)
			return false;
		const RenderResult copy = device->copyActiveColorTargetToTexture(texture);
		const RenderResult end = renderer->EndFrame(false);
		const RenderResult finalize = renderer->FinalizeEndedFrame(false);
		return copy == RENDER_RESULT_OK && end == RENDER_RESULT_OK &&
			finalize == RENDER_RESULT_OK &&
			renderer->DrainThreaded() == RENDER_RESULT_OK;
	}


	static unsigned int PendingRigidDraws(const NativeW3D2 *owner)
	{
		return owner->m_rigidDrawBatch.Count();
	}

	static bool HasRigidHint(const NativeW3D2 *owner, bool enabled,
		const void *geometry, const void *category)
	{
		return owner->m_rigidHintEnabled == enabled &&
			owner->m_rigidGeometry == static_cast<uint64_t>(reinterpret_cast<uintptr_t>(geometry)) &&
			owner->m_rigidCategory == static_cast<uint64_t>(reinterpret_cast<uintptr_t>(category));
	}

	static bool HasShadowBindings(const NativeW3D2 *owner, GpuHandle vb,
		GpuHandle ib, int baseVertex)
	{
		// Check every field, including defaults in inactive slots. Object
		// padding is not part of the declaration contract.
		RenderVertexLayout expected;
		const RenderVertexLayout &actual = owner->m_gameVertexLayout;
		if (!DecodeLegacyFvfVertexLayout(GAME_VERTEX_XYZ, 12U, &expected) ||
			actual.stride != expected.stride || actual.elementCount != expected.elementCount ||
			actual.preTransformed != expected.preTransformed)
			return false;
		for (unsigned int i = 0; i < RenderVertexLayout::MAX_ELEMENT_COUNT; ++i)
		{
			const RenderVertexElement &a = actual.elements[i];
			const RenderVertexElement &b = expected.elements[i];
			if (a.semantic != b.semantic || a.semanticIndex != b.semanticIndex ||
				a.format != b.format || a.byteOffset != b.byteOffset)
				return false;
		}
		return owner->m_gameVertexBound && owner->m_gameIndexBound &&
			owner->m_gameVertexBuffer == vb && owner->m_gameIndexBuffer == ib &&
			owner->m_gameVertexStride == 12U && owner->m_gameVertexOffset == 0U &&
			owner->m_gameVertexStream == 0U && owner->m_gameIndexOffset == 0U &&
			owner->m_gameIndexFormat == RENDER_FORMAT_R16_UINT &&
			owner->m_gameIndexBaseVertex == baseVertex &&
			owner->m_gameVertexLayout.stride == 12U &&
			owner->m_gameVertexLayout.elementCount == 1U &&
			owner->m_gameVertexLayout.elements[0].semantic == RENDER_VERTEX_SEMANTIC_POSITION &&
			owner->m_gameVertexLayout.elements[0].format == RENDER_VERTEX_DATA_FLOAT3;
	}

	static NativeW3DRenderState *RetainState(NativeW3DRenderer *renderer)
	{
		NativeW3DRenderState *state = renderer == 0 ? 0 : renderer->m_state;
		if (state != 0)
		{
			state->AddRef();
		}
		return state;
	}
};
}
}

namespace
{
const wchar_t *WINDOW_CLASS_NAME = L"GeneralsGameCodeNativeW3D2ContractWindow";

LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
	return DefWindowProcW(window, message, wparam, lparam);
}

HWND CreateHiddenWindow()
{
	WNDCLASSEXW windowClass;
	ZeroMemory(&windowClass, sizeof(windowClass));
	windowClass.cbSize = sizeof(windowClass);
	windowClass.lpfnWndProc = WindowProcedure;
	windowClass.hInstance = GetModuleHandleW(0);
	windowClass.lpszClassName = WINDOW_CLASS_NAME;
	RegisterClassExW(&windowClass);
	return CreateWindowExW(0, WINDOW_CLASS_NAME, L"Native W3D2 contract",
		WS_OVERLAPPEDWINDOW, 0, 0, 64, 64, 0, 0, windowClass.hInstance, 0);
}

int Check(bool condition, const char *message)
{
	if (condition)
	{
		return 0;
	}
	std::fprintf(stderr, "FAIL: %s\n", message);
	return 1;
}

struct NativeVertex
{
	float x;
	float y;
	float z;
	unsigned int color;
};

struct DestroyResourcesRequest
{
	rts::render::NativeW3DResources *resources;
};

struct ShutdownRequest
{
	NativeW3D2 *owner;
	rts::render::RenderResult result;
};

struct ResizeRequest
{
	rts::render::IRenderDevice *device;
	rts::render::RenderResult result;
};

struct CaptureProbe
{
	NativeW3D2 *owner;
	unsigned int completed;
	unsigned int cancelled;
	rts::render::RenderResult cancellationReason;
	bool attemptShutdown;
	rts::render::RenderResult shutdownResult;
	bool frameWasOpen;
	unsigned int *presentCalls;
	unsigned int presentCallsAtCompletion;
	bool inspectFirstPixel;
	bool firstPixelIsOpaqueRed;
};

struct ThreadedCaptureFactoryContext
{
	ThreadedCaptureFactoryContext() : failCapture(false), failClear(false),
		failUpdateRemoval(false), failUpdate(false),
		presentCalls(0), captureCalls(0), destroyCalls(0), destroyRefusals(0) {}

	bool failCapture;
	bool failClear;
	bool failUpdateRemoval;
	bool failUpdate;
	unsigned int presentCalls;
	unsigned int captureCalls;
	unsigned int destroyCalls;
	unsigned int destroyRefusals;
};

struct ThrowingCleanupHook : public rts::render::GameRenderCleanupHook
{
	ThrowingCleanupHook() : owner(0), probeReentry(false), releaseCalls(0),
		reacquireCalls(0), releaseShutdownResult(rts::render::RENDER_RESULT_OK),
		reacquireShutdownResult(rts::render::RENDER_RESULT_OK) {}

	virtual void ReleaseResources()
	{
		++releaseCalls;
		if (probeReentry && owner != 0)
		{
			(void)rts::render::IsNativeGameRendererActive();
			releaseShutdownResult = owner->Shutdown();
		}
	}

	virtual void ReAcquireResources()
	{
		++reacquireCalls;
		if (probeReentry && owner != 0)
		{
			(void)rts::render::IsNativeGameRendererActive();
			reacquireShutdownResult = owner->Shutdown();
		}
		throw 1;
	}

	NativeW3D2 *owner;
	bool probeReentry;
	unsigned int releaseCalls;
	unsigned int reacquireCalls;
	rts::render::RenderResult releaseShutdownResult;
	rts::render::RenderResult reacquireShutdownResult;
};

struct CountingResizeHook : public rts::render::GameRenderCleanupHook
{
	CountingResizeHook() : releaseCalls(0), reacquireCalls(0) {}
	virtual void ReleaseResources() { ++releaseCalls; }
	virtual void ReAcquireResources() { ++reacquireCalls; }
	unsigned int releaseCalls;
	unsigned int reacquireCalls;
};

// The borrowed-threaded capture test keeps the real D3D11 device while
// injecting only the capture result. The wrapper is created on the threaded
// owner, so every forwarded backend call retains the same owner affinity as
// production without adding a test-only backend to the product graph.
class ThreadedCaptureBackend final : public rts::render::IRenderDevice,
	public rts::render::IRenderContext
{
public:
	explicit ThreadedCaptureBackend(ThreadedCaptureFactoryContext *context) :
		m_contextState(context), m_backend(rts::render::CreateD3D11RenderDevice()),
		m_backendContext(0) {}

	~ThreadedCaptureBackend() override
	{
		delete m_backend;
		m_backend = 0;
		m_backendContext = 0;
	}

	rts::render::RenderBackend backend() const override
	{
		return rts::render::RENDER_BACKEND_D3D11;
	}

	bool isOperational() const override
	{
		return m_backend != 0 && m_backend->isOperational();
	}

	rts::render::RenderResult initialize(
		const rts::render::RenderDeviceParameters &parameters) override
	{
		if (m_backend == 0)
			return rts::render::RENDER_RESULT_OUT_OF_MEMORY;
		const rts::render::RenderResult result = m_backend->initialize(
			parameters);
		if (result == rts::render::RENDER_RESULT_OK)
			m_backendContext = m_backend->immediateContext();
		return result;
	}

	void shutdown() override
	{
		if (m_backend != 0)
			m_backend->shutdown();
		m_backendContext = 0;
	}

	rts::render::IRenderContext *immediateContext() override
	{
		return m_backendContext == 0 ? 0 : this;
	}

	rts::render::RenderResult createBuffer(
		const rts::render::BufferDescriptor &descriptor,
		const void *initialData, size_t initialDataBytes,
		rts::render::GpuHandle *buffer) override
	{
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->createBuffer(descriptor, initialData, initialDataBytes,
				buffer);
	}

	rts::render::RenderResult createTexture(
		const rts::render::TextureDescriptor &descriptor,
		const rts::render::TextureSubresourceData *initialData,
		unsigned int initialDataCount, rts::render::GpuHandle *texture) override
	{
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->createTexture(descriptor, initialData, initialDataCount,
				texture);
	}

	rts::render::RenderResult refreshTexture(
		rts::render::GpuHandle texture,
		const rts::render::TextureDescriptor &descriptor,
		const rts::render::TextureSubresourceData *data,
		unsigned int dataCount) override
	{
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->refreshTexture(texture, descriptor, data, dataCount);
	}

	rts::render::RenderResult copyActiveColorTargetToTexture(
		rts::render::GpuHandle texture) override
	{
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->copyActiveColorTargetToTexture(texture);
	}

	bool destroyResource(rts::render::GpuHandle resource) override
	{
		if (m_backend == 0)
			return false;
		if (m_contextState != 0)
			++m_contextState->destroyCalls;
		const bool destroyed = m_backend->destroyResource(resource);
		if (!destroyed && m_contextState != 0)
			++m_contextState->destroyRefusals;
		return destroyed;
	}

	rts::render::RenderResult recoverDevice() override
	{
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->recoverDevice();
	}

	rts::render::RenderResult resize(unsigned int width,
		unsigned int height) override
	{
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->resize(width, height);
	}

	rts::render::RenderResult present() override
	{
		if (m_contextState != 0)
			++m_contextState->presentCalls;
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->present();
	}

	rts::render::RenderResult getBackBufferInfo(
		rts::render::RenderBackBufferInfo *info) const override
	{
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->getBackBufferInfo(info);
	}

	rts::render::RenderResult getTextureFilterCapabilities(
		rts::render::RenderTextureFilterCapabilities *capabilities) const override
	{
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->getTextureFilterCapabilities(capabilities);
	}

	rts::render::RenderResult captureBackBuffer(void *destination,
		size_t destinationBytes, size_t destinationRowPitch,
		rts::render::RenderFormat *format) override
	{
		if (m_contextState != 0)
			++m_contextState->captureCalls;
		if (m_contextState != 0 && m_contextState->failCapture)
			return rts::render::RENDER_RESULT_FAILED;
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->captureBackBuffer(destination, destinationBytes,
				destinationRowPitch, format);
	}

	rts::render::RenderResult getDebugValidationErrorCount(
		unsigned int *count) const override
	{
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->getDebugValidationErrorCount(count);
	}

	rts::render::RenderResult configureResourceFaultInjection(
		rts::render::RenderResourceFaultPoint point,
		unsigned int failOnInvocation, rts::render::RenderResult result) override
	{
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->configureResourceFaultInjection(point, failOnInvocation,
				result);
	}

	rts::render::RenderResult getDebugResourceStatistics(
		rts::render::RenderResourceStatistics *statistics) const override
	{
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->getDebugResourceStatistics(statistics);
	}

	rts::render::RenderResult reportDebugLiveObjects() override
	{
		return m_backend == 0 ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backend->reportDebugLiveObjects();
	}

	rts::render::RenderResult beginFrame() override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->beginFrame();
	}

	rts::render::RenderResult updateBuffer(rts::render::GpuHandle buffer,
		const void *data, size_t byteCount, size_t destinationOffset,
		rts::render::RenderBufferUpdateMode mode) override
	{
		if (m_contextState != 0 && m_contextState->failUpdateRemoval)
			return rts::render::RENDER_RESULT_DEVICE_REMOVED;
		if (m_contextState != 0 && m_contextState->failUpdate)
			return rts::render::RENDER_RESULT_FAILED;
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->updateBuffer(buffer, data, byteCount,
				destinationOffset, mode);
	}

	rts::render::RenderResult clear(const rts::render::RenderFloat4 &color,
		float depth, unsigned int stencil) override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->clear(color, depth, stencil);
	}

	rts::render::RenderResult clearTargets(unsigned int clearFlags,
		const rts::render::RenderFloat4 &color, float depth,
		unsigned int stencil) override
	{
		if (m_contextState != 0 && m_contextState->failClear)
			return rts::render::RENDER_RESULT_FAILED;
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->clearTargets(clearFlags, color, depth, stencil);
	}

	rts::render::RenderResult setRenderTargets(
		const rts::render::RenderTargetBinding &binding) override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->setRenderTargets(binding);
	}

	rts::render::RenderResult setRenderTargets(
		rts::render::GpuHandle colorTarget,
		rts::render::GpuHandle depthTarget) override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->setRenderTargets(colorTarget, depthTarget);
	}

	rts::render::RenderResult setViewport(float x, float y, float width,
		float height, float minimumDepth, float maximumDepth) override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->setViewport(x, y, width, height, minimumDepth,
				maximumDepth);
	}

	rts::render::RenderResult setLegacyState(
		const rts::render::LegacyLogicalState &state,
		rts::render::LegacyVertexFormat vertexFormat,
		unsigned int texturePresenceMask) override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->setLegacyState(state, vertexFormat,
				texturePresenceMask);
	}

	rts::render::RenderResult setLegacyStateForLayout(
		const rts::render::LegacyLogicalState &state,
		const rts::render::LegacyVertexLayout &vertexLayout,
		unsigned int texturePresenceMask) override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->setLegacyStateForLayout(state, vertexLayout,
				texturePresenceMask);
	}

	rts::render::RenderResult setVertexBuffer(
		rts::render::GpuHandle buffer, unsigned int stride,
		unsigned int offset) override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->setVertexBuffer(buffer, stride, offset);
	}

	rts::render::RenderResult setIndexBuffer(
		rts::render::GpuHandle buffer, rts::render::RenderFormat format,
		unsigned int offset) override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->setIndexBuffer(buffer, format, offset);
	}

	rts::render::RenderResult setTexture(unsigned int stage,
		rts::render::GpuHandle texture) override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->setTexture(stage, texture);
	}

	rts::render::RenderResult setPrimitiveTopology(
		rts::render::RenderPrimitiveTopology topology) override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->setPrimitiveTopology(topology);
	}

	rts::render::RenderResult draw(unsigned int vertexCount,
		unsigned int startVertex) override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->draw(vertexCount, startVertex);
	}

	rts::render::RenderResult drawIndexed(unsigned int indexCount,
		unsigned int startIndex, int baseVertex) override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->drawIndexed(indexCount, startIndex, baseVertex);
	}

	rts::render::RenderResult endFrame() override
	{
		return m_backendContext == 0 ?
			rts::render::RENDER_RESULT_INVALID_ARGUMENT :
			m_backendContext->endFrame();
	}

private:
	ThreadedCaptureFactoryContext *m_contextState;
	rts::render::IRenderDevice *m_backend;
	rts::render::IRenderContext *m_backendContext;
};

rts::render::IRenderDevice *CreateThreadedCaptureBackend(void *context)
{
	return new (std::nothrow) ThreadedCaptureBackend(
		static_cast<ThreadedCaptureFactoryContext *>(context));
}

DWORD WINAPI DestroyResourcesFromWorker(void *parameter)
{
	DestroyResourcesRequest *request = static_cast<DestroyResourcesRequest *>(parameter);
	delete request->resources;
	request->resources = 0;
	return 0;
}

struct DestroyAggregateRequest
{
	NativeW3D2 *owner;
};

DWORD WINAPI DestroyAggregateFromWorker(void *parameter)
{
	DestroyAggregateRequest *request =
		static_cast<DestroyAggregateRequest *>(parameter);
	delete request->owner;
	request->owner = 0;
	return 0;
}

DWORD WINAPI ShutdownFromWorker(void *parameter)
{
	ShutdownRequest *request = static_cast<ShutdownRequest *>(parameter);
	request->result = request->owner->Shutdown();
	return 0;
}

DWORD WINAPI ResizeFromWorker(void *parameter)
{
	ResizeRequest *request = static_cast<ResizeRequest *>(parameter);
	request->result = request->device->resize(80, 72);
	return 0;
}

void CaptureCompleted(void *consumer, const rts::render::RenderCaptureHandle *,
	unsigned int width, unsigned int height, size_t rowPitch,
	rts::render::RenderFormat format, const void *pixels, size_t bytes)
{
	CaptureProbe *probe = static_cast<CaptureProbe *>(consumer);
	++probe->completed;
	probe->frameWasOpen = probe->owner->Renderer().IsFrameOpen();
	if (probe->presentCalls != 0)
		probe->presentCallsAtCompletion = *probe->presentCalls;
	if (probe->inspectFirstPixel)
	{
		const unsigned char *pixel = static_cast<const unsigned char *>(pixels);
		probe->firstPixelIsOpaqueRed = width != 0 && height != 0 &&
			rowPitch >= 4 && bytes >= 4 && pixel != 0 &&
			format == rts::render::RENDER_FORMAT_B8G8R8A8_UNORM &&
			pixel[0] == 0 && pixel[1] == 0 && pixel[2] == 255 &&
			pixel[3] == 255;
	}
}

void CaptureCancelled(void *consumer, const rts::render::RenderCaptureHandle *,
	rts::render::RenderResult reason)
{
	CaptureProbe *probe = static_cast<CaptureProbe *>(consumer);
	++probe->cancelled;
	probe->cancellationReason = reason;
	if (probe->attemptShutdown)
	{
		(void)rts::render::IsNativeGameRendererActive();
		probe->shutdownResult = probe->owner->Shutdown();
	}
}

bool HasNativeCaptureTga(unsigned int width, unsigned int height)
{
	std::FILE *file = std::fopen("D3D11RendererCapture.tga", "rb");
	if (file == 0)
		return false;
	unsigned char header[18] = {};
	const bool readHeader = std::fread(header, 1, sizeof(header), file) ==
		sizeof(header);
	std::fclose(file);
	return readHeader && header[2] == 2 && header[16] == 24 &&
		((static_cast<unsigned int>(header[12]) |
			(static_cast<unsigned int>(header[13]) << 8)) == width) &&
		((static_cast<unsigned int>(header[14]) |
			(static_cast<unsigned int>(header[15]) << 8)) == height);
}

int TestNativeOneShotCapture(NativeW3D2 *owner)
{
	int result = 0;
	rts::render::GameRenderCommand clearCommand = {};
	clearCommand.type = rts::render::GAME_RENDER_COMMAND_CLEAR_RENDER_TARGETS;
	clearCommand.value0 = rts::render::RENDER_CLEAR_COLOR;
	clearCommand.float3 = 1.0f;
	clearCommand.float4 = 1.0f;
	rts::render::GameRenderCommand endCommand = {};
	endCommand.type = rts::render::GAME_RENDER_COMMAND_END_RENDER;
	endCommand.value0 = 1;
	const rts::render::GameRenderCommand invalidCommand = {};

	std::remove("D3D11RendererCapture.tga");
	owner->RequestGameBackBufferCapture();
	const rts::render::RenderResult successBegin = owner->Renderer().BeginFrame();
	const rts::render::RenderResult successEnd = successBegin ==
		rts::render::RENDER_RESULT_OK &&
		owner->ExecuteGameRenderCommand(clearCommand) ==
			rts::render::RENDER_RESULT_OK ?
		owner->ExecuteGameRenderCommand(endCommand) :
		rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	const bool successAck = owner->ConsumeGameBackBufferCaptureSuccess();
	result |= Check(successBegin ==
		rts::render::RENDER_RESULT_OK,
		"native one-shot capture begins its owner frame");
	result |= Check(successEnd == rts::render::RENDER_RESULT_OK && successAck &&
		!owner->ConsumeGameBackBufferCaptureSuccess() &&
		HasNativeCaptureTga(64, 64),
		"native one-shot capture writes and acknowledges a deterministic TGA once");

	std::remove("D3D11RendererCapture.tga");
	owner->RequestGameBackBufferCapture();
	const rts::render::RenderResult failedBegin = owner->Renderer().BeginFrame();
	const rts::render::RenderResult failedCommand = failedBegin ==
		rts::render::RENDER_RESULT_OK ?
		owner->ExecuteGameRenderCommand(invalidCommand) :
		rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	const rts::render::RenderResult failedEnd = failedBegin ==
		rts::render::RENDER_RESULT_OK ?
		owner->ExecuteGameRenderCommand(endCommand) :
		rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	const bool failedAck = owner->ConsumeGameBackBufferCaptureSuccess();
	result |= Check(failedCommand == rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
		failedEnd == rts::render::RENDER_RESULT_INVALID_ARGUMENT && !failedAck &&
		!HasNativeCaptureTga(64, 64),
		"native one-shot capture does not acknowledge a failed frame or stale file");

	std::remove("D3D11RendererCapture.tga");
	owner->RequestGameBackBufferCapture();
	const rts::render::RenderResult retryBegin = owner->Renderer().BeginFrame();
	const rts::render::RenderResult retryEnd = retryBegin ==
		rts::render::RENDER_RESULT_OK &&
		owner->ExecuteGameRenderCommand(clearCommand) ==
			rts::render::RENDER_RESULT_OK ?
		owner->ExecuteGameRenderCommand(endCommand) :
		rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	const bool retryAck = owner->ConsumeGameBackBufferCaptureSuccess();
	result |= Check(retryEnd == rts::render::RENDER_RESULT_OK && retryAck &&
		HasNativeCaptureTga(64, 64),
		"native one-shot capture retries after a failed frame");
	std::remove("D3D11RendererCapture.tga");
	return result;
}

void ConfigurePacket(rts::render::NativeDrawPacket *packet,
	rts::render::GpuHandle vertexBuffer)
{
	packet->vertexBuffer = vertexBuffer;
	packet->vertexStride = sizeof(NativeVertex);
	packet->vertexLayout.stride = sizeof(NativeVertex);
	packet->vertexLayout.elementCount = 2;
	packet->vertexLayout.elements[0].semantic = rts::render::RENDER_VERTEX_SEMANTIC_POSITION;
	packet->vertexLayout.elements[0].semanticIndex = 0;
	packet->vertexLayout.elements[0].format = rts::render::RENDER_VERTEX_DATA_FLOAT3;
	packet->vertexLayout.elements[0].byteOffset = 0;
	packet->vertexLayout.elements[1].semantic = rts::render::RENDER_VERTEX_SEMANTIC_DIFFUSE;
	packet->vertexLayout.elements[1].semanticIndex = 0;
	packet->vertexLayout.elements[1].format = rts::render::RENDER_VERTEX_DATA_COLOR_BGRA8;
	packet->vertexLayout.elements[1].byteOffset = 12;
	packet->vertexCount = 3;
}

bool HasNativeCapturePixel(unsigned int x, unsigned int y,
	unsigned char blue, unsigned char green, unsigned char red)
{
	std::FILE *file = std::fopen("D3D11RendererCapture.tga", "rb");
	if (file == 0)
		return false;
	unsigned char header[18] = {};
	const bool validHeader = std::fread(header, 1, sizeof(header), file) ==
		sizeof(header) && header[2] == 2 && header[16] == 24;
	const unsigned int width = static_cast<unsigned int>(header[12]) |
		(static_cast<unsigned int>(header[13]) << 8);
	const unsigned int height = static_cast<unsigned int>(header[14]) |
		(static_cast<unsigned int>(header[15]) << 8);
	unsigned char pixel[3] = {};
	const long offset = static_cast<long>(sizeof(header) +
		(static_cast<size_t>(y) * width + x) * sizeof(pixel));
	const bool readPixel = validHeader && x < width && y < height &&
		std::fseek(file, offset, SEEK_SET) == 0 &&
		std::fread(pixel, 1, sizeof(pixel), file) == sizeof(pixel);
	std::fclose(file);
	return readPixel && pixel[0] == blue && pixel[1] == green &&
		pixel[2] == red;
}

int TestSortedScratchRendering(NativeW3D2 *owner)
{
	using namespace rts::render;
	int result = 0;
	LegacyLogicalState scratchState;
	scratchState.pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
	NativeSortedDraw draw(scratchState);
	draw.packet.vertexStride = sizeof(NativeVertex);
	draw.packet.vertexLayout.stride = sizeof(NativeVertex);
	draw.packet.vertexLayout.elementCount = 2;
	draw.packet.vertexLayout.elements[0].semantic =
		RENDER_VERTEX_SEMANTIC_POSITION;
	draw.packet.vertexLayout.elements[0].format = RENDER_VERTEX_DATA_FLOAT3;
	draw.packet.vertexLayout.elements[1].semantic =
		RENDER_VERTEX_SEMANTIC_DIFFUSE;
	draw.packet.vertexLayout.elements[1].format = RENDER_VERTEX_DATA_COLOR_BGRA8;
	draw.packet.vertexLayout.elements[1].byteOffset = 12;
	draw.packet.vertexCount = 3;
	draw.packet.indexCount = 3;
	draw.packet.indexed = true;
	const unsigned short indices[3] = { 0, 1, 2 };
	const NativeVertex queuedVertices[3] = {
		{ -0.8f, -0.8f, 0.0f, 0xff0000ffU },
		{  0.0f,  0.8f, 0.0f, 0xff0000ffU },
		{  0.8f, -0.8f, 0.0f, 0xff0000ffU }
	};
	unsigned int queuedDraws = 0;
	const RenderResult queuedBegin = owner->Renderer().BeginFrame();
	if (queuedBegin == RENDER_RESULT_OK)
	{
		NativeSortedGeometrySink &sink = *owner;
		const NativeSortedRun valid = {0, 0, 3, 0, 3};
		const NativeSortedRun invalid[] = {
			{1, 0, 3, 0, 3}, {0, 1, 2, 0, 3}, {0, 0, 0, 0, 3},
			{0, 0, ~0U, 0, 3}, {0, 0, 3, 0, 2}, {0, 0, 3, ~0U, 3},
			{0, 0, 3, 1, 3}, {0, 0, 3, 0, 0}
		};
		for (const NativeSortedRun &bad : invalid)
		{
			const NativeSortedRun runs[] = {valid, bad};
			unsigned int accepted = ~0U;
			const RenderResult rejected = sink.SubmitNativeSortedPassRuns(
				NativeSortedPass(), NativeSortedBatch(&draw, 1, runs, 2),
				queuedVertices, sizeof(queuedVertices), indices, sizeof(indices), &accepted);
			result |= Check(rejected == RENDER_RESULT_INVALID_ARGUMENT && accepted == 0,
				"native sorted run preflight rejects a malformed tail before any draw");
		}
		const NativeSortedRun runs[] = {valid, {0, 0, 3, 3, 3}};
		const unsigned short sharedIndices[] = {0, 1, 2, 2, 1, 0};
		NativeSortedDraw source(draw);
		unsigned int accepted = 0;
		const RenderResult shared = sink.SubmitNativeSortedPassRuns(
			NativeSortedPass(), NativeSortedBatch(&source, 1, runs, 2),
			queuedVertices, sizeof(queuedVertices), sharedIndices, sizeof(sharedIndices), &accepted);
		result |= Check(shared == RENDER_RESULT_OK && accepted == 2 && source.packet.startIndex == 3,
			"native sorted submission resolves both ranges of one source");

		// A source texture mismatch is an admission failure after the two
		// transient uploads, unlike a malformed range rejected by preflight.
		// Advance through one whole publication and one additional draw.
		NativeSortedDraw sources[] = {draw, draw};
		sources[1].packet.texturePresenceMask = 1;
		NativeSortedRun many[66];
		unsigned short repeated[66 * 3];
		for (unsigned int i = 0; i < 66; ++i)
		{
			many[i] = {i == 65 ? 1U : 0U, 0, 3, i * 3, 3};
			for (unsigned int j = 0; j < 3; ++j) repeated[i * 3 + j] = indices[j];
		}
		result |= Check(sink.SubmitNativeSortedPassRuns(NativeSortedPass(),
			NativeSortedBatch(sources, 2, many, 66), queuedVertices, sizeof(queuedVertices),
			repeated, sizeof(repeated), &accepted) == RENDER_RESULT_INVALID_ARGUMENT &&
			accepted == 65 && sources[0].packet.startIndex == 64 * 3 &&
			sources[1].packet.startIndex == 65 * 3,
			"texture rejection preserves the acknowledged prefix across publication");
		sources[1].packet.texturePresenceMask = 0;
		many[65].source = 0;
		result |= Check(sink.SubmitNativeSortedPassRuns(NativeSortedPass(),
			NativeSortedBatch(sources + 1, 1, many + 65, 1), queuedVertices, sizeof(queuedVertices),
			repeated, sizeof(repeated), &accepted) == RENDER_RESULT_OK && accepted == 1,
			"retry submits only the unacknowledged sorted tail");
	}
	const RenderResult queuedSubmit = queuedBegin == RENDER_RESULT_OK ?
		owner->SubmitNativeSortedBatch(&draw, 1, queuedVertices,
			sizeof(queuedVertices), indices, sizeof(indices), &queuedDraws) :
		RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult queuedEnd = queuedBegin == RENDER_RESULT_OK ?
		owner->Renderer().EndFrame(false) : RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult queuedFinalize = queuedEnd == RENDER_RESULT_OK ?
		owner->Renderer().FinalizeEndedFrame(false) : queuedEnd;
	result |= Check(queuedSubmit == RENDER_RESULT_OK && queuedDraws == 1 &&
		queuedFinalize == RENDER_RESULT_OK,
		"native sorted scratch queues a prior frame before reuse");

	const NativeVertex leftVertices[3] = {
		{ -0.9f, -0.6f, 0.0f, 0xffff0000U },
		{ -0.5f,  0.6f, 0.0f, 0xffff0000U },
		{ -0.1f, -0.6f, 0.0f, 0xffff0000U }
	};
	const NativeVertex rightVertices[3] = {
		{ 0.1f, -0.6f, 0.0f, 0xff00ff00U },
		{ 0.5f,  0.6f, 0.0f, 0xff00ff00U },
		{ 0.9f, -0.6f, 0.0f, 0xff00ff00U }
	};
	std::remove("D3D11RendererCapture.tga");
	owner->RequestGameBackBufferCapture();
	unsigned int leftDraws = 0;
	unsigned int rightDraws = 0;
	const RenderResult visibleBegin = owner->Renderer().BeginFrame();
	const RenderResult viewportResult = visibleBegin == RENDER_RESULT_OK ?
		owner->Renderer().SetViewport(RenderViewport(0.0f, 0.0f, 64.0f,
			64.0f, 0.0f, 1.0f)) : RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult clearResult = viewportResult == RENDER_RESULT_OK ?
		owner->Renderer().ClearExternal(RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH,
			RenderFloat4(), 1.0f, 0) : RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult leftResult = clearResult == RENDER_RESULT_OK ?
		owner->SubmitNativeSortedBatch(&draw, 1, leftVertices,
			sizeof(leftVertices), indices, sizeof(indices), &leftDraws) :
		RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult rightResult = leftResult == RENDER_RESULT_OK ?
		owner->SubmitNativeSortedBatch(&draw, 1, rightVertices,
			sizeof(rightVertices), indices, sizeof(indices), &rightDraws) :
		RENDER_RESULT_INVALID_ARGUMENT;
	// Overlap two exact ranges of one compact source. The second range
	// must win at the center while both previous transient draws survive.
	LegacyLogicalState centerState = scratchState;
	centerState.pipeline.depthStencil.depthFunction = RENDER_COMPARE_ALWAYS;
	NativeSortedDraw center(centerState, draw.packet);
	const NativeVertex overlap[] = {
		{-0.2f, -0.4f, 0.0f, 0xffff0000U}, {0.0f, 0.4f, 0.0f, 0xffff0000U},
		{0.2f, -0.4f, 0.0f, 0xffff0000U}, {-0.2f, -0.4f, 0.0f, 0xff0000ffU},
		{0.0f, 0.4f, 0.0f, 0xff0000ffU}, {0.2f, -0.4f, 0.0f, 0xff0000ffU}
	};
	const unsigned short overlapIndices[] = {0, 1, 2, 0, 1, 2};
	const NativeSortedRun overlapRuns[] = {{0, 0, 3, 0, 3}, {0, 3 * sizeof(NativeVertex), 3, 3, 3}};
	unsigned int centerDraws = 0;
	NativeSortedGeometrySink &visibleSink = *owner;
	const RenderResult centerResult = rightResult == RENDER_RESULT_OK ?
		visibleSink.SubmitNativeSortedPassRuns(NativeSortedPass(),
			NativeSortedBatch(&center, 1, overlapRuns, 2), overlap, sizeof(overlap),
			overlapIndices, sizeof(overlapIndices), &centerDraws) : RENDER_RESULT_INVALID_ARGUMENT;
	GameRenderCommand endCommand = {};
	endCommand.type = GAME_RENDER_COMMAND_END_RENDER;
	endCommand.value0 = 1;
	const RenderResult endResult = centerResult == RENDER_RESULT_OK ?
		owner->ExecuteGameRenderCommand(endCommand) :
		RENDER_RESULT_INVALID_ARGUMENT;
	const bool captureSucceeded = owner->ConsumeGameBackBufferCaptureSuccess();
	result |= Check(leftDraws == 1 && rightDraws == 1 && centerDraws == 2 &&
		endResult == RENDER_RESULT_OK && captureSucceeded &&
		HasNativeCapturePixel(16, 32, 0, 0, 255) &&
		HasNativeCapturePixel(48, 32, 0, 255, 0) &&
		HasNativeCapturePixel(32, 32, 255, 0, 0),
		"successive sorted scratch updates preserve prior draws and ordered overlap");
	std::remove("D3D11RendererCapture.tga");
	return result;
}

enum class SpriteCase { None, On, Off, NoTitle, NoAdmission };
enum class MeshCase { None, Off, Mesh, Owner, Both, NoTitle, Writer, WriterNoView, WriterLane, Skin, Mapper, Tread };
enum class SortPackCase { None, On, Off, NoTitle, Direct, Both };

#if defined(_WIN64)
bool MakeSpriteTexture(NativeW3D2 &owner, unsigned color, rts::render::GpuHandle &handle)
{
	using namespace rts::render;
	TextureDescriptor texture;
	texture.width = texture.height = texture.mipCount = texture.arrayCount = 1;
	texture.dimension = RENDER_TEXTURE_2D;
	texture.format = RENDER_FORMAT_B8G8R8A8_UNORM;
	texture.binding = RENDER_TEXTURE_SHADER_RESOURCE;
	texture.usage = RENDER_USAGE_IMMUTABLE;
	TextureSubresourceData pixel;
	pixel.data = &color;
	pixel.rowPitch = pixel.slicePitch = sizeof(color);
	return owner.Resources().CreateTexture(texture, &pixel, 1, &handle) == RENDER_RESULT_OK;
}

enum class BillboardCase { None, Enabled, Disabled, NoView };
static BillboardCase billboardCase = BillboardCase::None;

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
bool CheckPinnedStateEdits(NativeW3D2 &owner)
{
	using namespace rts::render;
	ResetTrackedLegacyState();
	if (owner.SetGameRenderState(GAME_RENDER_STATE_ALPHA_REFERENCE, 256) != RENDER_RESULT_INVALID_ARGUMENT ||
		HasTrackedLegacyPipelineState()) return false;
	LegacyLogicalState state;
	LegacyFogConstants fog;
	fog.start = 4.f;
	fog.end = 80.f;
	TrackLegacyFog(fog);
	if (owner.SetGameRenderState(GAME_RENDER_STATE_FOG_ENABLE, 1) != RENDER_RESULT_OK ||
		!GetTrackedLegacyLogicalState(&state) || !state.constants.fog.enabled ||
		state.constants.fog.start != 0.f || state.constants.fog.end != 1.f) return false;
	ResetTrackedLegacyState();
	if (owner.SetGameRenderState(GAME_RENDER_STATE_TEXTURE_FACTOR, 0xaabbccddU) != RENDER_RESULT_OK ||
		!GetTrackedLegacyLogicalState(&state) || state.pipeline.textureFactor != 0xaabbccddU)
		return false;
	LegacyBillboardPipeline proof;
	const auto &material = state.constants.material;
	if (!proof.Capture() || !proof.Current(material) ||
		owner.SetGameRenderState(GAME_RENDER_STATE_CULL_MODE, ~0U) != RENDER_RESULT_INVALID_ARGUMENT ||
		owner.SetGameRenderState(GAME_RENDER_STATE_SHADE_MODE, GAME_RENDER_SHADE_FLAT) != RENDER_RESULT_UNSUPPORTED ||
		!proof.Current(material)) return false;
	// Successful setters invalidate earlier snapshots even with no field
	// change. An invalid command must never invalidate the same proof.
	if (owner.SetGameRenderState(GAME_RENDER_STATE_SHADE_MODE, GAME_RENDER_SHADE_GOURAUD) != RENDER_RESULT_OK ||
		proof.Current(material) || !proof.Capture() ||
		owner.SetGameRenderState(GAME_RENDER_STATE_TEXTURE_FACTOR, 0xaabbccddU) != RENDER_RESULT_OK ||
		proof.Current(material)) return false;
	TrackLegacyFog(fog);
	return owner.SetGameRenderState(GAME_RENDER_STATE_CULL_MODE, GAME_RENDER_CULL_CLOCKWISE) == RENDER_RESULT_OK &&
		owner.SetGameRenderState(GAME_RENDER_STATE_STENCIL_READ_MASK, 0x80808080U) == RENDER_RESULT_OK &&
		owner.SetGameRenderState(GAME_RENDER_STATE_FOG_ENABLE, 1) == RENDER_RESULT_OK &&
		owner.SetGameRenderState(GAME_RENDER_STATE_AMBIENT_COLOR, 0x00ff00U) == RENDER_RESULT_OK &&
		GetTrackedLegacyLogicalState(&state) &&
		state.pipeline.textureFactor == 0xaabbccddU && state.pipeline.rasterizer.frontCounterClockwise &&
		state.pipeline.rasterizer.cullMode == RENDER_CULL_BACK && state.pipeline.depthStencil.stencilReadMask == 0x80U &&
		state.pipeline.fogMode == RENDER_FOG_LINEAR && state.constants.fog.enabled &&
		state.constants.fog.start == 4.f && state.constants.fog.end == 80.f &&
		state.constants.globalAmbient.x == 0.f && state.constants.globalAmbient.y == 1.f &&
		state.constants.globalAmbient.z == 0.f && state.constants.globalAmbient.w == 1.f;
}

int TestMeshLease(HWND window, MeshCase mode)
{
	using namespace rts::render;
	using Access = NativeW3DRecoveryTestAccess;
	const unsigned writer = mode == MeshCase::Writer || mode == MeshCase::WriterLane ||
		mode == MeshCase::Skin || mode == MeshCase::Mapper || mode == MeshCase::Tread;
	const unsigned probe = writer || mode == MeshCase::WriterNoView;
	const unsigned stream = mode == MeshCase::Mesh || mode == MeshCase::Both || probe;
	const bool fastOwner = mode == MeshCase::Owner || mode == MeshCase::Both || probe;
	{
		struct CustomOwner final : NativeW3D2
		{
			mutable unsigned initialized = 0, operational = 0;
			bool IsInitialized() const override { ++initialized; return false; }
			bool IsOperational() const override { ++operational; return true; }
#if defined(RTS_RENDERER_HAS_D3D11)
			unsigned binds = 0, reads = 0;
			RenderResult BindGameTexture(unsigned, GameRenderHandle) override
			{
				++binds;
				RenderMatrix4 view;
				return ReadPinnedBillboardView(view);
			}
			RenderResult ReadGameTransform(unsigned slot, RenderMatrix4 &) override
			{
				++reads;
				return slot == GAME_TRANSFORM_VIEW ? RENDER_RESULT_FAILED : RENDER_RESULT_INVALID_ARGUMENT;
			}
#endif
		} custom;
		if (!custom.IsReadyForRendering() || custom.NativeW3D2::IsOperational() ||
			custom.operational != 1 || custom.initialized != 1)
			return Check(false, "custom owner readiness retains both virtual dispatch boundaries");
#if defined(RTS_RENDERER_HAS_D3D11)
		if (typedCase != TypedCase::None)
		{
			GameRenderCommand command = {};
			command.type = GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE;
			RenderResult result = RENDER_RESULT_OK;
			if (NativeW3D2::TrySubmitPinnedState(&custom, command, result) ||
				custom.BindPinnedTexture(0, {}) != RENDER_RESULT_FAILED || custom.binds != 1 ||
				custom.reads != 1 || custom.operational != 3)
				return Check(false, "virtual texture bind can reenter a checked view read and return its failure");
		}
#endif
	}
	NativeW3D2 owner;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;
	const auto initialized = owner.Initialize(window, descriptor);
	if (initialized == RENDER_RESULT_UNSUPPORTED) return 77;
	auto &renderer = owner.Renderer();
	if (initialized != RENDER_RESULT_OK || !renderer.IsThreaded() || !renderer.SupportsRigidInstancing())
		return Check(false, "mesh lease fixture requires a threaded owner with rigid rendering");
	Access::MeasureMesh(owner);
	if (owner.SetGameRenderState(GAME_RENDER_STATE_TEXTURE_FACTOR, 0xaabbccddU) != RENDER_RESULT_OK ||
		Access::StateEdits(owner))
		return Check(false, "unpinned state edit uses the ordinary publication path");
	struct Vertex { float x, y, z, nx, ny, nz, u, v; };
	const Vertex vertices[] = {
		{-.22f, -.8f, .5f, 0, 0, 1, 0, 0},
		{    0,  .8f, .5f, 0, 0, 1, 0, 0},
		{ .22f, -.8f, .5f, 0, 0, 1, 0, 0}
	};
	const unsigned short indices[] = {0, 1, 2};
	GpuHandle vb, ib, white, yellow;
	BufferDescriptor buffer;
	buffer.binding = RENDER_BUFFER_VERTEX;
	buffer.usage = RENDER_USAGE_DEFAULT;
	buffer.byteCount = sizeof(vertices);
	buffer.stride = sizeof(Vertex);
	if (owner.Resources().CreateBuffer(buffer, vertices, sizeof(vertices), &vb) != RENDER_RESULT_OK)
		return Check(false, "create rigid mesh vertices");
	buffer.binding = RENDER_BUFFER_INDEX;
	buffer.byteCount = sizeof(indices);
	buffer.stride = sizeof(unsigned short);
	if (owner.Resources().CreateBuffer(buffer, indices, sizeof(indices), &ib) != RENDER_RESULT_OK ||
		!MakeSpriteTexture(owner, 0xffffffffU, white) || !MakeSpriteTexture(owner, 0xffffff00U, yellow))
		return Check(false, "create mesh indices and textures");
	NativeGameRenderOwnerScope pin;
	if (pin.Get() != &owner) return Check(false, "pin the concrete mesh owner");
#if defined(RTS_RENDERER_HAS_D3D11)
	if (!Access::CheckPinnedReadiness(owner, vb, white))
		return Check(false, "pinned readiness observes live target, resources and backend recovery");
#endif
	const auto position = [&](float x) {
		RenderMatrix4 world;
		world.values[12] = x;
		return owner.SetGameWorldMatrix(world) == RENDER_RESULT_OK;
	};
	const auto texture = [&](GpuHandle handle) {
		const GameRenderHandle binding = {handle.index(), handle.generation()};
		return owner.BindGameTexture(0, binding) == RENDER_RESULT_OK;
	};
	const auto prefix = [&](unsigned base) {
		ResetTrackedLegacyState();
		LegacyPipelineState pipeline;
		pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
		pipeline.depthStencil.depthEnable = pipeline.depthStencil.depthWrite = false;
		auto &stage = pipeline.textureStages[0];
		stage.colorOperation = stage.alphaOperation = RENDER_TEXTURE_OP_SELECT_ARGUMENT_1;
		stage.colorArgument1 = stage.alphaArgument1 = RENDER_TEXTURE_ARG_TEXTURE_FACTOR;
		pipeline.textureFactor = 0xffff0000U;
		TrackLegacyPipelineState(pipeline);
		GameRenderCommand vertex = {}, index = {};
		vertex.type = GAME_RENDER_COMMAND_SET_VERTEX_BUFFER;
		vertex.resource0 = {vb.index(), vb.generation()};
		vertex.value0 = GAME_VERTEX_XYZNUV1;
		vertex.value1 = sizeof(Vertex);
		index.type = GAME_RENDER_COMMAND_SET_INDEX_BUFFER;
		index.resource0 = {ib.index(), ib.generation()};
		index.value0 = RENDER_FORMAT_R16_UINT;
		if (renderer.BeginFrame() != RENDER_RESULT_OK ||
			renderer.SetViewport(RenderViewport(0, 0, 64, 64, 0, 1)) != RENDER_RESULT_OK ||
			renderer.ClearExternal(RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH, RenderFloat4(), 1, 0) != RENDER_RESULT_OK ||
			owner.ExecuteGameRenderCommand(vertex) != RENDER_RESULT_OK ||
			owner.ExecuteGameRenderCommand(index) != RENDER_RESULT_OK)
			return false;
		if (probe)
		{
			// Force distinct full records on the ordinary path to grow the
			// producer arena before testing a resident, non-splitting write.
			if (!position(-4.f)) return false;
			GameRenderCommand warm = {};
			warm.type = GAME_RENDER_COMMAND_DRAW_TRIANGLES;
			warm.value1 = 1;
			warm.value3 = 3;
			for (unsigned i = 1; i <= 5; ++i)
			{
				pipeline.textureFactor = 0xffff0000U | i;
				TrackLegacyPipelineState(pipeline);
				if (owner.ExecuteGameRenderCommand(warm) != RENDER_RESULT_OK) return false;
			}
			pipeline.textureFactor = 0xffff0000U;
			TrackLegacyPipelineState(pipeline);
		}
		if (!position(-.75f) || owner.BeginGameRigidDrawScope(vertices, indices) != RENDER_RESULT_OK)
			return false;
		const auto result = owner.SubmitGameMesh(base, 0, 1, 0, 3);
		owner.EndGameRigidDrawScope();
		return result == RENDER_RESULT_OK && Access::PendingRigidDraws(&owner) == 1;
	};
	std::vector<unsigned char> reference, pixels(64 * 64 * 4);
	for (unsigned typed = 0; typed < 2; ++typed)
	{
		// The generic command decoder is independent of the typed mesh lease.
		const auto draw = [&] {
			if (typed) return owner.SubmitGameMesh(0, 0, 1, 0, 3);
			GameRenderCommand mesh = {};
			mesh.type = GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES;
			mesh.value1 = 1;
			mesh.value3 = 3;
			return owner.ExecuteGameRenderCommand(mesh);
		};
		if (!prefix(0)) return Check(false, "retain a red prefix after the rigid hint ends");
		LegacyPipelineState lit;
		lit.rasterizer.cullMode = RENDER_CULL_NONE;
		lit.depthStencil.depthEnable = lit.depthStencil.depthWrite = false;
		TrackLegacyPipelineState(lit);
		LegacyVertexMaterialState material;
		material.lightingEnable = true;
		GameRenderCommand set = {};
		set.type = GAME_RENDER_COMMAND_SET_MATERIAL;
		set.input = &material;
		set.inputBytes = sizeof(material);
		GameRenderCommand stage = {};
		stage.type = GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE;
		stage.value1 = GAME_TEXTURE_STAGE_COORDINATE_INDEX;
		if (owner.ExecuteGameRenderCommand(set) != RENDER_RESULT_OK ||
			owner.ExecuteGameRenderCommand(stage) != RENDER_RESULT_OK)
			return Check(false, "prepare a pinned material and texture coordinate");
		stage.value1 = GAME_TEXTURE_STAGE_TRANSFORM_FLAGS;
		stage.value2 = 2;
		LegacyLightState lights[LEGACY_LIGHT_COUNT];
		if (owner.ExecuteGameRenderCommand(stage) != RENDER_RESULT_OK ||
			!Access::OwnerCounts(owner, fastOwner, typed + 1) ||
			owner.SetGameLightEnvironmentSnapshot(RenderFloat4(0, 1, 0, 1), lights) != RENDER_RESULT_OK ||
			!texture(yellow) || !position(-.25f) || Access::PendingRigidDraws(&owner) != 1 ||
			draw() != RENDER_RESULT_OK || Access::PendingRigidDraws(&owner) ||
			!Access::WriterCounts(owner, 0, typed * probe, 0) ||
			!Access::MeshCounts(owner, typed * stream, 0, 0))
			return Check(false, "ordinary mesh emits the pending prefix before the first leased state");
		auto &last = lights[LEGACY_LIGHT_COUNT - 1];
		last.enabled = true;
		last.ambient = RenderFloat4(0, 0, 1, 1);
		if (owner.SetGameLightEnvironmentSnapshot(RenderFloat4(), lights) != RENDER_RESULT_OK ||
			!texture(white) || !position(.25f) || draw() != RENDER_RESULT_OK ||
			!Access::MeshCounts(owner, typed * stream, typed * stream, 0))
			return Check(false, "partial mesh state refreshes world, last light and texture");
		{
			LegacyMeshSnapshot outer;
			const auto *saved = outer.TryAcquire();
			last.enabled = false;
			if (!saved || owner.SetGameLightEnvironmentSnapshot(RenderFloat4(1, 1, 1, 1), lights) != RENDER_RESULT_OK ||
				!texture(yellow) || !position(.75f) || draw() != RENDER_RESULT_OK ||
				!Access::WriterCounts(owner, typed * writer, typed * (2 * probe - writer), 0) ||
				!Access::MeshCounts(owner, typed * stream, typed * stream, typed * stream) ||
				saved->constants.world.values[12] != .25f || !saved->constants.lights[LEGACY_LIGHT_COUNT - 1].enabled)
				return Check(false, "nested mesh uses live state without overwriting the outer lease");
		}
		const GameRenderHandle none = {};
		RenderFormat format = RENDER_FORMAT_UNKNOWN;
		if (owner.BindGameTexture(0, none) != RENDER_RESULT_OK ||
			renderer.EndFrame(false) != RENDER_RESULT_OK || renderer.FinalizeEndedFrame(false) != RENDER_RESULT_OK ||
			renderer.DrainThreaded() != RENDER_RESULT_OK ||
			renderer.CaptureBackBuffer(pixels.data(), pixels.size(), 64 * 4, &format) != RENDER_RESULT_OK ||
			Access::ServiceCompletions(&owner) != RENDER_RESULT_OK)
			return Check(false, "drain mesh submissions and read the real backbuffer");
		const auto rgb = [&](unsigned x, unsigned r, unsigned g, unsigned b) {
			const auto *p = &pixels[(32 * 64 + x) * 4];
			const bool bgra = format == RENDER_FORMAT_B8G8R8A8_UNORM;
			return (bgra || format == RENDER_FORMAT_R8G8B8A8_UNORM) &&
				p[bgra ? 2 : 0] == r && p[1] == g && p[bgra ? 0 : 2] == b;
		};
		if (!rgb(8, 255, 0, 0) || !rgb(24, 0, 255, 0) || !rgb(40, 0, 0, 255) ||
			!rgb(56, 255, 255, 0) || (typed && reference != pixels))
			return Check(false, "typed and generic mesh frames agree on all four independent colors and every pixel");
		reference = pixels;
	}

	// Prefix capture accepts a structurally valid mesh. Only the physical
	// submission discovers that its base is past the end of the vertex buffer.
	if (!prefix(3) || owner.SubmitGameMesh(0, 0, 1, 0, 3) != RENDER_RESULT_INVALID_ARGUMENT ||
		!Access::MeshFailureLatched(owner) || owner.FlushGameRigidDraws() != RENDER_RESULT_INVALID_ARGUMENT ||
		!Access::WriterCounts(owner, writer, 3 * probe - writer, 0) ||
		!Access::MeshCounts(owner, 2 * stream, stream, stream))
		return Check(false, "failed prefix is consumed once and blocks an otherwise valid mesh");
	GameRenderCommand end = {};
	end.type = GAME_RENDER_COMMAND_END_RENDER;
	const auto sequence = renderer.CurrentThreadedFrameSequence();
	if (!sequence || owner.ExecuteGameRenderCommand(end) != RENDER_RESULT_INVALID_ARGUMENT || renderer.IsFrameOpen() ||
		renderer.LastThreadedSubmissionSequence() != sequence || renderer.DrainThreaded() != RENDER_RESULT_INVALID_ARGUMENT ||
		owner.BeginGameDisplayIteration() != RENDER_RESULT_INVALID_ARGUMENT ||
		owner.BeginGameDisplayIteration() != RENDER_RESULT_OK ||
		owner.FlushGameRigidDraws() != RENDER_RESULT_OK)
		return Check(false, "failed mesh frame closes and clears its consumed rigid latch");
	if (probe)
	{
		if (!prefix(0) || owner.FlushGameRigidDraws() != RENDER_RESULT_OK || !texture(white) ||
			!Access::RejectStaleMesh(owner, mode == MeshCase::Skin) ||
			!Access::WriterCounts(owner, writer, 4 - 2 * writer, writer))
			return Check(false, "stale texture generation fails once before mesh packet publication");
		const auto rejected = renderer.CurrentThreadedFrameSequence();
		ThreadedRenderFrameCompletion completion;
		const GameRenderHandle none = {};
		if (owner.BindGameTexture(0, none) != RENDER_RESULT_OK || !rejected ||
			owner.ExecuteGameRenderCommand(end) != RENDER_RESULT_INVALID_ARGUMENT || renderer.IsFrameOpen() ||
			renderer.LastThreadedSubmissionSequence() != rejected || renderer.DrainThreaded() != RENDER_RESULT_OK ||
			Access::PollCompletions(&owner, rejected, &completion) != RENDER_RESULT_OK ||
			completion.sequence != rejected || completion.presented || !completion.operational ||
			completion.result != RENDER_RESULT_OK || completion.resourceFailure ||
			completion.displayRejection != RENDER_RESULT_INVALID_ARGUMENT ||
			owner.BeginGameDisplayIteration() != RENDER_RESULT_OK)
			return Check(false, "retire the rejected mesh frame once without a present or resource failure");
	}
#if defined(RTS_RENDERER_HAS_D3D11)
	if (mode == MeshCase::Mapper || mode == MeshCase::Tread)
	{
		TextureDescriptor desc;
		desc.width = 2;
		desc.height = desc.mipCount = desc.arrayCount = 1;
		desc.dimension = RENDER_TEXTURE_2D;
		desc.format = RENDER_FORMAT_B8G8R8A8_UNORM;
		desc.binding = RENDER_TEXTURE_SHADER_RESOURCE;
		desc.usage = RENDER_USAGE_IMMUTABLE;
		const unsigned colors[] = {0xff00ff00U, 0xff0000ffU};
		TextureSubresourceData image;
		image.data = colors;
		image.rowPitch = image.slicePitch = sizeof(colors);
		GpuHandle pair;
		const GameRenderHandle none = {};
		RenderFormat format = RENDER_FORMAT_UNKNOWN;
		if (owner.Resources().CreateTexture(desc, &image, 1, &pair) != RENDER_RESULT_OK ||
			!prefix(0) || !texture(pair) ||
			(typedCase != TypedCase::None && !Access::CheckTypedSetters(owner)) ||
			!Access::CheckMapperStream(owner, pin, mode == MeshCase::Tread) ||
			!Access::CheckMapWriteBoundaries(owner, pin) ||
			owner.BindGameTexture(0, none) != RENDER_RESULT_OK ||
			renderer.EndFrame(false) != RENDER_RESULT_OK || renderer.FinalizeEndedFrame(false) != RENDER_RESULT_OK ||
			renderer.DrainThreaded() != RENDER_RESULT_OK ||
			renderer.CaptureBackBuffer(pixels.data(), pixels.size(), 64 * 4, &format) != RENDER_RESULT_OK ||
			Access::ServiceCompletions(&owner) != RENDER_RESULT_OK || !owner.Resources().Destroy(pair))
			return Check(false, "mapper pin nesting, live admission, completion service and matrix patches");
		const bool bgra = format == RENDER_FORMAT_B8G8R8A8_UNORM;
		for (unsigned x : {8U, 24U, 40U})
		{
			const auto *p = &pixels[(32 * 64 + x) * 4];
			if ((!bgra && format != RENDER_FORMAT_R8G8B8A8_UNORM) ||
				p[bgra ? 2 : 0] != (x == 8 ? 255 : 0) || p[1] != (x == 24 ? 255 : 0) ||
				p[bgra ? 0 : 2] != (x == 40 ? 255 : 0))
				return Check(false, "retain red prefix and select green then blue from one transformed texture");
		}
		if (!prefix(0) || (typedCase == TypedCase::None ? owner.FlushGameRigidDraws() != RENDER_RESULT_OK :
			!Access::CheckTypedFlushAndFailure(owner)) ||
			!Access::RejectBadMapper(owner, pin))
			return Check(false, "invalid mapper commands are consumed and latch their original failure");
		const auto rejected = renderer.CurrentThreadedFrameSequence();
		ThreadedRenderFrameCompletion completion;
		if (!rejected || owner.ExecuteGameRenderCommand(end) != RENDER_RESULT_INVALID_ARGUMENT ||
			renderer.IsFrameOpen() || renderer.DrainThreaded() != RENDER_RESULT_OK ||
			Access::PollCompletions(&owner, rejected, &completion) != RENDER_RESULT_OK ||
			completion.sequence != rejected || completion.presented || !completion.operational ||
			completion.result != RENDER_RESULT_OK || completion.resourceFailure ||
			completion.displayRejection != RENDER_RESULT_INVALID_ARGUMENT ||
			owner.BeginGameDisplayIteration() != RENDER_RESULT_OK)
			return Check(false, "retire rejected mapper commands once without a present or resource failure");
	}
	if (mode == MeshCase::Skin)
	{
		RenderFormat format = RENDER_FORMAT_UNKNOWN;
		if (!prefix(0) || !Access::CheckSkinSubmit(owner) ||
			renderer.EndFrame(false) != RENDER_RESULT_OK || renderer.FinalizeEndedFrame(false) != RENDER_RESULT_OK ||
			renderer.DrainThreaded() != RENDER_RESULT_OK ||
			renderer.CaptureBackBuffer(pixels.data(), pixels.size(), 64 * 4, &format) != RENDER_RESULT_OK ||
			Access::ServiceCompletions(&owner) != RENDER_RESULT_OK)
			return Check(false, "skin writer observes each barrier, live binding, world and nested lease after recovery");
		const bool bgra = format == RENDER_FORMAT_B8G8R8A8_UNORM;
		for (unsigned x : {8U, 32U})
		{
			const auto *p = &pixels[(32 * 64 + x) * 4];
			if ((!bgra && format != RENDER_FORMAT_R8G8B8A8_UNORM) ||
				p[bgra ? 2 : 0] != 255 || p[1] || p[bgra ? 0 : 2])
				return Check(false, "draw the rigid prefix and identity skins at their independent positions");
		}
	}
#endif
	if (mode == MeshCase::WriterLane)
	{
		// Reuse the same owner after both failures. The three ordinary
		// meshes must stay in the writer with independent world matrices.
		ThreadedRenderMetrics before, after;
		if (!renderer.GetThreadedMetrics(&before) || !prefix(0) || owner.FlushGameRigidDraws() != RENDER_RESULT_OK)
			return Check(false, "warm the packet after a rejected frame");
		for (float x : {-.25f, .25f, .75f})
			if (!position(x) || owner.SubmitGameMesh(0, 0, 1, 0, 3) != RENDER_RESULT_OK)
				return Check(false, "submit consecutive meshes through the pinned writer");
		RenderFormat format = RENDER_FORMAT_UNKNOWN;
		if (!Access::WriterCounts(owner, 4, 2, 1) || renderer.EndFrame(false) != RENDER_RESULT_OK ||
			renderer.FinalizeEndedFrame(false) != RENDER_RESULT_OK || renderer.DrainThreaded() != RENDER_RESULT_OK ||
			renderer.CaptureBackBuffer(pixels.data(), pixels.size(), 64 * 4, &format) != RENDER_RESULT_OK ||
			Access::ServiceCompletions(&owner) != RENDER_RESULT_OK || !renderer.GetThreadedMetrics(&after) ||
			after.packetLaneWrites < before.packetLaneWrites + 2 || after.packetLaneProbes < before.packetLaneProbes + 2)
			return Check(false, "two or more resident writes and leased comparisons survive recovery");
		const bool bgra = format == RENDER_FORMAT_B8G8R8A8_UNORM;
		for (unsigned x : {8U, 24U, 40U, 56U})
		{
			const auto *p = &pixels[(32 * 64 + x) * 4];
			if ((!bgra && format != RENDER_FORMAT_R8G8B8A8_UNORM) ||
				p[bgra ? 2 : 0] != 255 || p[1] || p[bgra ? 0 : 2])
				return Check(false, "rigid prefix and all three resident mesh positions must be red");
		}
	}
	const auto beforeEdits = Access::StateEdits(owner);
	const bool edited = CheckPinnedStateEdits(owner) &&
		Access::StateEdits(owner) == beforeEdits + (fastOwner ? 8U : 0U);
	ResetTrackedLegacyState();
	return Check(edited, "pinned pipeline edits publish exactly on success and preserve unrelated fields") |
		Check(owner.Resources().Destroy(white) && owner.Resources().Destroy(yellow) &&
			owner.Resources().Destroy(vb) && owner.Resources().Destroy(ib), "release mesh lease resources");
}
#endif

int TestTypedParticlePixels(NativeW3D2 &owner, SpriteCase mode)
{
	using namespace rts::render;
	using Access = NativeW3DRecoveryTestAccess;
	struct Vertex { float x, y, z, nx, ny, nz; unsigned color; float uv[4]; };
	static_assert(sizeof(Vertex) == 44);
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && defined(RTS_RENDERER_HAS_D3D11)
	const bool probeLane = billboardCase != BillboardCase::None;
	const bool activeLane = billboardCase == BillboardCase::Enabled;
	if (typedCase != TypedCase::None) Access::MeasureMesh(owner);
	if (probeLane && !Access::MeasureBillboard(owner, activeLane || billboardCase == BillboardCase::NoView))
		return Check(false, "strict title and option gates for the billboard lane");
#endif
	GpuHandle red, green;
	if (!MakeSpriteTexture(owner, 0xffff0000U, red) || !MakeSpriteTexture(owner, 0xff00ff00U, green))
		return Check(false, "create immutable textured particle inputs");
	const GameRenderHandle left = {red.index(), red.generation()};
	const GameRenderHandle right = {green.index(), green.generation()};
	const GameRenderHandle none = {};
	ResetTrackedLegacyState();
	LegacyPipelineState pipeline;
	pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
	pipeline.depthStencil.depthEnable = pipeline.depthStencil.depthWrite = false;
	auto &stage = pipeline.textureStages[0];
	stage.colorOperation = stage.alphaOperation = RENDER_TEXTURE_OP_SELECT_ARGUMENT_1;
	stage.colorArgument1 = stage.alphaArgument1 = RENDER_TEXTURE_ARG_TEXTURE;
	TrackLegacyPipelineState(pipeline);
	auto &renderer = owner.Renderer();
	const auto begin = [&] {
		return renderer.BeginFrame() == RENDER_RESULT_OK &&
			owner.SetGameViewport(RenderViewport(0, 0, 64, 64, 0, 1)) == RENDER_RESULT_OK &&
			renderer.ClearExternal(RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH, RenderFloat4(), 1, 0) == RENDER_RESULT_OK;
	};
	const auto bind = [&](GameRenderHandle handle) {
#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11)
		if (typedCase != TypedCase::None) return owner.BindPinnedTexture(0, handle, fusionCase >= 0);
#endif
		return owner.BindGameTexture(0, handle);
	};
	const auto draw = [&](float x, bool stale = false, const RenderMatrix4 *camera = nullptr,
		const GameRenderHandle *warmTexture = nullptr) {
		Vertex quad[] = {
			{x - .25f, -.5f, .5f, 0, 0, 1, 0xffffffffU, {}},
			{x - .25f,  .5f, .5f, 0, 0, 1, 0xffffffffU, {}},
			{x + .25f,  .5f, .5f, 0, 0, 1, 0xffffffffU, {}},
			{x + .25f, -.5f, .5f, 0, 0, 1, 0xffffffffU, {}}
		};
		unsigned short indices[] = {0, 1, 2, 2, 3, 0};
		const GameSortedIndexedTrianglesUPData data = {
			quad, sizeof(quad), indices, sizeof(indices), camera ? *camera : RenderMatrix4()};
		const bool passed = stale ? Access::RejectStaleSprite(owner, data) :
			Access::SubmitSprite(owner, data, warmTexture) == RENDER_RESULT_OK;
		std::memset(quad, 0, sizeof(quad));
		std::memset(indices, 0, sizeof(indices));
		return passed;
	};

	// Grow the real queue and geometry pages without an owner pin. A warm
	// ordinary append here is essential to distinguish it from streaming.
	if (!begin() || bind(left) != RENDER_RESULT_OK)
		return Check(false, "begin typed sprite frame with a live texture");
	for (unsigned int i = 0; i < 16; ++i)
		if (!draw(3.f)) return Check(false, "warm the ordinary particle queue");
	const auto warm = Access::Particles(owner);
	const bool admitted = mode != SpriteCase::NoAdmission;
	const bool stream = mode == SpriteCase::On;
	if (warm.streamed || (warm.appended != 0) != admitted || warm.empty ||
		owner.FlushGameSortedTriangles() != RENDER_RESULT_OK || !Access::Particles(owner).empty)
		return Check(false, "unpinned particles use ordinary admission and retain no pending group");

	NativeGameRenderOwnerScope pin;
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && defined(RTS_RENDERER_HAS_D3D11)
	if (fusionCase >= 0 && !Access::CheckEffectFusion(owner))
		return Check(false, "pinned shader matches live winding, state, loss and rigid barrier behavior");
	if (probeLane && !Access::CheckBillboardReads(owner, activeLane))
		return Check(false, "unpaid and completed view barriers, completion service and epoch exhaustion");
#endif
	if (pin.Get() != &owner || bind(left) != RENDER_RESULT_OK ||
		!draw(3.f) || !draw(-.5f) || bind(right) != RENDER_RESULT_OK ||
		!draw(3.f) || !draw(.5f))
		return Check(false, "queue a fresh anchor and a visible same-texture quad per binding");
	const auto visible = Access::Particles(owner);
	std::printf("SPRITE_STREAM appended=%llu streamed=%llu\n",
		visible.appended - warm.appended, visible.streamed);
	if (visible.empty || visible.streamed != (stream ? 2U : 0U) ||
		visible.appended != warm.appended + (admitted ? 2U : 0U))
		return Check(false, "only opted-in pinned particles on the concrete owner may stream");
	{
		LegacyBillboardSnapshot nested;
		if (!nested.TryAcquire(RenderMatrix4()) || !draw(3.f) ||
			Access::Particles(owner).streamed != visible.streamed ||
			Access::Particles(owner).appended != visible.appended)
			return Check(false, "nested billboard lease forces ordinary capture");
	}
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && defined(RTS_RENDERER_HAS_D3D11)
	if (probeLane && !Access::BillboardCounts(owner, activeLane, 5))
		return Check(false, "only two warm appends, four eligible second barriers and one nested fallback");
	if (fusionCase >= 0 && !Access::CheckEffectBindService(owner, right))
		return Check(false, "effect bind shares owner only after a clean poll and drops it during service");
	if (warmCase >= 0 && !Access::CheckWarmBillboards(owner, right))
		return Check(false, "warm views require a clean command and live shader readiness");
#endif
	if (bind(none) != RENDER_RESULT_OK ||
		owner.Resources().Destroy(red) || owner.Resources().Destroy(green) ||
		owner.FlushGameSortedTriangles() != RENDER_RESULT_OK || !Access::Particles(owner).empty)
		return Check(false, "both unbound allocations stay pinned through sorted replay");
	owner.RequestGameBackBufferCapture();
	GameRenderCommand end = {};
	end.type = GAME_RENDER_COMMAND_END_RENDER;
	end.value0 = 1;
	if (owner.ExecuteGameRenderCommand(end) != RENDER_RESULT_OK || !owner.ConsumeGameBackBufferCaptureSuccess() ||
		!HasNativeCapturePixel(16, 32, 0, 0, 255) || !HasNativeCapturePixel(48, 32, 0, 255, 0) ||
		!HasNativeCapturePixel(32, 32, 0, 0, 0) || !owner.Resources().Destroy(green))
		return Check(false, "only the two copied, independently textured warm quads contribute pixels");

	// Hit a fresh red anchor, then present an invalid generation at the
	// same slot. Neither the stream nor ordinary retention can accept it.
	if (!begin() || bind(left) != RENDER_RESULT_OK)
		return Check(false, "bind a live texture before testing stale generation");
	auto expectedStreams = visible.streamed + (stream ? 1U : 0U);
#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11)
	if (activeLane && pointCase != PointCase::None)
	{
		if (!Access::CheckPointFallbacks(owner, draw))
			return Check(false, "point continuation respects scalar validation, backend loss, traps and poll service");
		++expectedStreams;
	}
	else
#endif
	{
		if (!draw(3.f, false, nullptr, warmCase == 1 ? &left : nullptr))
			return Check(false, "seed the live texture anchor with both original draw barriers");
	}
	if (!draw(-.5f)) return Check(false, "a fresh pinned draw can stream again after service");
	const auto valid = Access::Particles(owner);
	if (valid.streamed != expectedStreams || !draw(.5f, true) ||
		Access::Particles(owner).streamed != valid.streamed || Access::Particles(owner).appended != valid.appended ||
		Access::Particles(owner).empty || owner.Resources().Destroy(red) ||
		bind(none) != RENDER_RESULT_OK || owner.FlushGameSortedTriangles() != RENDER_RESULT_OK ||
		!Access::Particles(owner).empty)
		return Check(false, "same-slot stale generation fails without consuming or releasing the valid prefix");
	const auto sequence = renderer.CurrentThreadedFrameSequence();
	end.value0 = 0;
	ThreadedRenderFrameCompletion completion;
	const int failed = Check(sequence && owner.ExecuteGameRenderCommand(end) == RENDER_RESULT_INVALID_ARGUMENT &&
		!renderer.IsFrameOpen() && renderer.LastThreadedSubmissionSequence() == sequence &&
		renderer.DrainThreaded() == RENDER_RESULT_OK &&
		Access::PollCompletions(&owner, sequence, &completion) == RENDER_RESULT_OK &&
		completion.sequence == sequence && !completion.presented && completion.operational &&
		completion.result == RENDER_RESULT_OK && !completion.resourceFailure &&
		completion.displayRejection == RENDER_RESULT_INVALID_ARGUMENT &&
		owner.BeginGameDisplayIteration() == RENDER_RESULT_OK && owner.Resources().Destroy(red) &&
		bind(left) == RENDER_RESULT_INVALID_ARGUMENT &&
		owner.BeginGameDisplayIteration() == RENDER_RESULT_OK,
		"failed display retires once without presenting and releases the final texture ticket");
#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11)
	if (!failed && fusionCase == 1)
		return Check(Access::CheckRejectedEffectBits(owner), "invalid fused bits retain only the completed cull");
#endif
	return failed;
}

#if defined(_M_X64) || defined(__x86_64__)
int TestSortedGrowth(NativeW3D2 &owner, const rts::render::NativeSortedDraw &draw)
{
	using namespace rts::render;
	using Access = NativeW3DRecoveryTestAccess;
	auto &renderer = owner.Renderer();
	auto &resources = owner.Resources();
	const char *option = std::getenv("RTS_SORTED_GROWTH");
	const bool enabled = option && !std::strcmp(option, "1");
	const auto valid = [&](unsigned written, unsigned capacity) {
		if (Access::ServiceCompletions(&owner) != RENDER_RESULT_OK) return false;
		const auto pair = Access::SortedScratch(owner);
		NativeW3DBufferDescription vb, ib;
		GpuHandle handle;
		const unsigned stride = draw.packet.vertexStride;
		return resources.DescribeBuffer(pair.vertex, &vb) == RENDER_RESULT_OK &&
			resources.DescribeBuffer(pair.index, &ib) == RENDER_RESULT_OK &&
			vb.descriptor.byteCount == capacity * 4 * stride &&
			ib.descriptor.byteCount == capacity * 6 * sizeof(unsigned short) &&
			resources.AcquireVertexBufferRange(pair.vertex, stride, 0, 0, written * 4, &handle) == RENDER_RESULT_OK &&
			resources.AcquireVertexBufferRange(pair.vertex, stride, 0, written * 4, 1, &handle) == RENDER_RESULT_INVALID_ARGUMENT &&
			resources.AcquireIndexBufferRange(pair.index, RENDER_FORMAT_R16_UINT, 0, 0, written * 6, &handle) == RENDER_RESULT_OK &&
			resources.AcquireIndexBufferRange(pair.index, RENDER_FORMAT_R16_UINT, 0, written * 6, 1, &handle) == RENDER_RESULT_INVALID_ARGUMENT;
	};

	// The pixel fixture ended with a deferred upload of 256 quads. Submit a
	// slightly larger span, keeping the draw itself at one degenerate quad.
	const auto warm = Access::SortedScratch(owner);
	if (!valid(256, enabled ? 512 : 256)) return Check(false, "exact deferred sprite prefix");
	unsigned accepted = 0;
	const auto submit = [&](unsigned count) {
		std::vector<unsigned char> vertices(count * 4 * draw.packet.vertexStride);
		std::vector<unsigned short> indices(count * 6);
		return owner.SubmitNativeSortedBatch(&draw, 1, vertices.data(), vertices.size(),
			indices.data(), indices.size() * sizeof(unsigned short), &accepted);
	};
	const auto frame = [&](unsigned count, unsigned capacity) {
		if (renderer.BeginFrame() != RENDER_RESULT_OK) return false;
		const RenderResult result = submit(count);
		const RenderResult end = renderer.EndFrame(false);
		return end == RENDER_RESULT_OK && renderer.FinalizeEndedFrame(false) == RENDER_RESULT_OK &&
			renderer.DrainThreaded() == RENDER_RESULT_OK && result == RENDER_RESULT_OK &&
			accepted == 1 && valid(count, capacity);
	};
	if (!frame(257, enabled ? 512 : 257))
		return Check(false, "sorted scratch growth publishes just the new initialized prefix");
	const auto grown = Access::SortedScratch(owner);
	if ((grown.vertex == warm.vertex) != enabled || (grown.index == warm.index) != enabled)
		return Check(false, "only the reserved pair avoids both retirements");
	if (!enabled) return 0;

	if (!frame(513, 1024) || resources.IsValid(warm.vertex) || resources.IsValid(warm.index) ||
		!frame(256, 1024))
		return Check(false, "larger reserves retire both old handles and shorter DISCARD revokes the tail");
	const auto current = Access::SortedScratch(owner);
	// Grow past the second bucket. Refusal to retire the old VB must fail
	// the frame, keep the pair and roll back the new partially filled VB.
	RenderResourceStatistics before, after;
	if (Access::GetResourceStatistics(&renderer, &before) != RENDER_RESULT_OK ||
		Access::ConfigureResourceFault(&renderer, RENDER_RESOURCE_FAULT_BUFFER_DESTRUCTION,
			1, RENDER_RESULT_FAILED) != RENDER_RESULT_OK || renderer.BeginFrame() != RENDER_RESULT_OK)
		return Check(false, "arm sorted growth retirement refusal");
	const RenderResult failed = submit(1025);
	const RenderResult end = renderer.EndFrame(false);
	const auto retained = Access::SortedScratch(owner);
	return Check(failed == RENDER_RESULT_FAILED && !accepted && end == RENDER_RESULT_FAILED &&
		renderer.DrainThreaded() == RENDER_RESULT_OK && retained.vertex == current.vertex &&
		retained.index == current.index && Access::GetResourceStatistics(&renderer, &after) == RENDER_RESULT_OK &&
		after.liveHandles == before.liveHandles && after.bufferCount == before.bufferCount,
		"failed sorted growth rolls back the candidate without publishing it");
}
#endif

int TestDeferredSpritePixels(NativeW3D2 &owner, SortPackCase mode)
{
#if defined(_M_X64) || defined(__x86_64__)
	using namespace rts::render;
	struct Vertex { float x, y, z, nx, ny, nz; unsigned color; float uv[4]; };
	static_assert(sizeof(Vertex) == 44);
	NativeDrawPacket packet;
	packet.indexed = true;
	packet.vertexStride = sizeof(Vertex);
	packet.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
	packet.vertexCount = 4;
	packet.indexCount = 6;
	if (!DecodeLegacyFvfVertexLayout(GAME_VERTEX_XYZNDUV2, sizeof(Vertex), &packet.vertexLayout))
		return Check(false, "decode production sprite declaration");
	const unsigned short indices[] = {0, 1, 2, 2, 3, 0};
	const unsigned colors[] = {0x80ff0000U, 0x8000ff00U, 0x800000ffU, 0x80ffff00U};
	const float depths[] = {.125f, .5f, .5f, .875f};
	LegacyLogicalState state;
	const bool textured = mode != SortPackCase::None;
	GpuHandle textures[2], retired;
	// Fixed function, texture-only, color writes, source alpha. Alternate
	// the destination field below without changing any other logical bytes.
	constexpr unsigned spriteBits = (1U << 16) | (2U << 14) | (1U << 4);
	if (textured)
	{
		if (!MakeSpriteTexture(owner, 0x80000060U, retired) || !owner.Resources().Destroy(retired) ||
			!MakeSpriteTexture(owner, 0x80600000U, textures[0]) ||
			!MakeSpriteTexture(owner, 0x80006000U, textures[1]) ||
			!DecodeLegacyShaderBits(spriteBits | (5U << 5), &state.pipeline))
			return Check(false, "prepare live and retired sprite textures and the alpha shader");
		packet.texturePresenceMask = state.texturePresenceMask = 1;
	}
	state.pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
	state.pipeline.depthStencil.depthEnable = false;
	state.pipeline.depthStencil.depthWrite = false;
	state.pipeline.blend.blendEnable = true;
	state.pipeline.blend.sourceColor = RENDER_BLEND_SOURCE_ALPHA;
	state.pipeline.blend.destinationColor = RENDER_BLEND_INVERSE_SOURCE_ALPHA;
	auto &renderer = owner.Renderer();
	std::vector<unsigned char> reference, pixels(64 * 64 * 4);
	RenderFormat referenceFormat = RENDER_FORMAT_UNKNOWN;
	uint64_t targets = 0, viewports = 0, warmTargets = 0, warmViewports = 0;
	for (unsigned image = 0; image < 4; ++image)
	{
		// Frame zero creates the transient pair on the ordinary path.
		// Every subsequent frame uses that pair on the render owner.
		// Reverse depth once as a blend-order negative control.
		if (renderer.BeginFrame() != RENDER_RESULT_OK ||
			renderer.SetViewport(RenderViewport(0, 0, 64, 64, 0, 1)) != RENDER_RESULT_OK ||
			renderer.ClearExternal(RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH, RenderFloat4(), 1, 0) != RENDER_RESULT_OK)
			return Check(false, "begin deferred sprite frame");
		if (image == 3)
		{
			// The buffers are warm, but the last binding needs a 65th state.
			// The real facade must decline without recording a redundant
			// viewport or render target change before the normal draw.
			using Batch = DeferredSortedSprites;
			constexpr unsigned count = Batch::MaxStates + 1;
			std::vector<LegacyLogicalState> states(count, state);
			std::vector<Batch::Binding> bindings(count);
			std::vector<triangle_order::CompactTriangle> order(count);
			std::vector<Batch::Source> sources(count);
			std::vector<unsigned char> vertices(4 * sizeof(Vertex));
			std::vector<unsigned short> original(3 * count);
			for (unsigned i = 0; i < count; ++i)
			{
				bindings[i] = {&states[i], packet.textures, packet.texturePresenceMask, i};
				order[i] = {i, 0, .5f};
				sources[i] = {static_cast<unsigned short>(3 * i), 3, 0, static_cast<unsigned short>(i)};
				std::memcpy(&original[3 * i], indices, 3 * sizeof(unsigned short));
			}
			const Batch batch{packet, vertices, order, sources, original, bindings, _mm_getcsr()};
			NativeSortedPass pass;
			pass.captured = true;
			pass.viewport = RenderViewport(0, 0, 32, 32, 0, 1);
			bool accepted = true;
			NativeSortedGeometrySink &sink = owner;
			if (sink.TrySubmitNativeDeferredSprites(pass, batch, accepted) != RENDER_RESULT_OK || accepted)
				return Check(false, "decline the warm over-capacity batch");
			if (textured)
			{
				// Now the state fits. Only the very last texture is stale.
				// The valid replay below must still have the warm target and
				// viewport counts, one upload and exactly the reference pixels.
				for (auto &binding : bindings) binding.state = &state;
				GpuHandle stale[LEGACY_TEXTURE_STAGE_COUNT] = {};
				stale[0] = retired;
				bindings.back().textures = stale;
				accepted = true;
				if (sink.TrySubmitNativeDeferredSprites(pass, batch, accepted) != RENDER_RESULT_OK || accepted)
					return Check(false, "decline a retired texture at the end of a warm sprite batch");
			}
		}
		for (unsigned tile = 0; tile < 64; ++tile)
		for (unsigned layer = 0; layer < 4; ++layer)
		{
			const float x = -.875f + .25f * (tile % 8), y = -.875f + .25f * (tile / 8);
			const float depth = textured ? (layer * 64 + tile + 1) / 512.f : depths[layer];
			const float z = image == 2 ? 1.f - depth : depth;
			const unsigned color = colors[layer];
			if (textured)
			{
				// Every sorted layer changes texture at each tile while
				// retaining one state. Layer boundaries revisit A/B/A/B.
				const bool additive = (layer & 1U) != 0;
				packet.textures[0] = textures[(tile + layer) & 1U];
				state.pipeline.shaderBits = spriteBits | ((additive ? 1U : 5U) << 5);
				state.pipeline.blend.destinationAlpha = state.pipeline.blend.destinationColor =
					additive ? RENDER_BLEND_ONE : RENDER_BLEND_INVERSE_SOURCE_ALPHA;
			}
			else state.constants.world.values[12] = (tile + layer) % 2 ? .015625f : -.015625f;
			const Vertex quad[] = {
				{x - .1f, y - .1f, z, 0, 0, 1, color, {}},
				{x - .1f, y + .1f, z, 0, 0, 1, color, {}},
				{x + .1f, y + .1f, z, 0, 0, 1, color, {}},
				{x + .1f, y - .1f, z, 0, 0, 1, color, {}}
			};
			if (owner.QueueGameSortedTriangles(state, packet, quad, sizeof(quad),
				indices, sizeof(indices), nullptr) != RENDER_RESULT_OK)
				return Check(false, "capture sorted sprites");
		}
		if (textured && (owner.Resources().Destroy(textures[0]) || owner.Resources().Destroy(textures[1])))
			return Check(false, "pending deferred sprites must retain both textures");
		RenderFormat format = RENDER_FORMAT_UNKNOWN;
		if (owner.FlushGameSortedTriangles() != RENDER_RESULT_OK ||
			renderer.EndFrame(false) != RENDER_RESULT_OK || renderer.FinalizeEndedFrame(false) != RENDER_RESULT_OK ||
			renderer.DrainThreaded() != RENDER_RESULT_OK ||
			renderer.CaptureBackBuffer(pixels.data(), pixels.size(), 64 * 4, &format) != RENDER_RESULT_OK)
			return Check(false, "drain and read back deferred sprites");
		if (!image)
		{
			reference = pixels;
			referenceFormat = format;
		}
		else if (format != referenceFormat || (image == 2 ? pixels == reference : pixels != reference))
			return Check(false, "only reversing layer depths may change deferred pixels");
		ThreadedRenderMetrics metrics;
		if (!renderer.GetThreadedMetrics(&metrics) || metrics.deferredSpriteUploads != image ||
			metrics.deferredSpriteTriangles != image * 512U || (image && !metrics.deferredSpriteDraws))
			return Check(false, "deferred owner executed every warm sprite cohort");
		if (textured)
		{
			// All 256 quads remain distinct draws. Each warm layer reuses
			// its first state 63 times. Only the second visit to each blend
			// can reuse its slot, and only with a proven MXCSR publication.
			const unsigned packed = mode == SortPackCase::On || mode == SortPackCase::Both ? image : 0U;
			const unsigned direct = mode == SortPackCase::Direct || mode == SortPackCase::Both ? image * 255U : 0U;
#if defined(_MSC_VER) && defined(_M_X64)
			const unsigned blends = 2U * packed;
#else
			const unsigned blends = 0;
#endif
			std::printf("SORT_PACK image=%u draws=%llu ordinary=%llu identical=%llu blend=%llu direct=%llu\n",
				image, static_cast<unsigned long long>(metrics.deferredSpriteDraws),
				static_cast<unsigned long long>(metrics.deferredSpritePackOrdinary),
				static_cast<unsigned long long>(metrics.deferredSpritePackIdentical),
				static_cast<unsigned long long>(metrics.deferredSpritePackBlend),
				static_cast<unsigned long long>(metrics.deferredSpriteDirectRuns));
			if (metrics.deferredSpriteDraws != image * 256U ||
				metrics.deferredSpritePackOrdinary != 4U * packed - blends ||
				metrics.deferredSpritePackIdentical != 252U * packed ||
				metrics.deferredSpritePackBlend != blends || metrics.deferredSpriteDirectRuns != direct)
				return Check(false, "owner sprite state calls match the exact opt-in and layer transitions");
		}
		if (image == 1)
		{
			warmTargets = metrics.spriteTargetCalls - targets;
			warmViewports = metrics.spriteViewportCalls - viewports;
			if (!warmTargets || !warmViewports) return Check(false, "observe ordinary replay bindings");
		}
		if (image == 3 && (metrics.spriteTargetCalls - targets != warmTargets ||
			metrics.spriteViewportCalls - viewports != warmViewports))
			return Check(false, "declined transaction did not issue any target or viewport commands");
		targets = metrics.spriteTargetCalls;
		viewports = metrics.spriteViewportCalls;
	}
	if (textured && (!owner.Resources().Destroy(textures[0]) || !owner.Resources().Destroy(textures[1])))
		return Check(false, "both deferred textures retire after the final readback");
	return textured ? 0 : TestSortedGrowth(owner, NativeSortedDraw(state, packet));
#else
	(void)owner;
	(void)mode;
	return 77;
#endif
}

int TestSortedCohortParity(HWND window, bool enabled, bool deferred, SpriteCase sprites, SortPackCase sortPack)
{
	using namespace rts::render;
	NativeW3D2 owner;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = descriptor.height = 64;
	descriptor.enableVsync = false;
	char hardware[2] = {};
	const bool hardwareOnly = GetEnvironmentVariableA("RTS_TEST_HARDWARE_ONLY", hardware, sizeof(hardware)) == 1 &&
		hardware[0] == '1';
	descriptor.allowSoftwareFallback = !hardwareOnly;
	const RenderResult initialized = owner.Initialize(window, descriptor);
	if (initialized == RENDER_RESULT_UNSUPPORTED && !hardwareOnly) return 77;
	NativeW3DRenderer &renderer = owner.Renderer();
	if (initialized != RENDER_RESULT_OK || !renderer.IsThreaded())
		return Check(false, "sorted cohort fixture needs the threaded native backend");
	if (sprites != SpriteCase::None)
	{
		const int result = TestTypedParticlePixels(owner, sprites);
		std::remove("D3D11RendererCapture.tga");
		ResetTrackedLegacyState();
		return result | Check(owner.Shutdown() == RENDER_RESULT_OK, "shut down the typed particle fixture");
	}
	if (deferred) return TestDeferredSpritePixels(owner, sortPack);

	NativeDrawPacket packet;
	packet.indexed = true;
	packet.vertexStride = packet.vertexLayout.stride = sizeof(NativeVertex);
	packet.vertexLayout.elementCount = 2;
	packet.vertexLayout.elements[0].semantic = RENDER_VERTEX_SEMANTIC_POSITION;
	packet.vertexLayout.elements[0].format = RENDER_VERTEX_DATA_FLOAT3;
	packet.vertexLayout.elements[1].semantic = RENDER_VERTEX_SEMANTIC_DIFFUSE;
	packet.vertexLayout.elements[1].format = RENDER_VERTEX_DATA_COLOR_BGRA8;
	packet.vertexLayout.elements[1].byteOffset = 12;
	packet.vertexCount = 4;
	packet.indexCount = 3;

	// Each 8x8 tile receives three differently colored translucent triangles.
	// Independent vertex/index offsets and four alternating state identities
	// make both range decoding and ordering observable in the full readback.
	const unsigned count = 3 * 64;
	const unsigned colors[] = { 0x80ff0000U, 0x8000ff00U, 0x800000ffU };
	std::vector<unsigned char> reference, pixels(64 * 64 * 4);
	RenderFormat referenceFormat = RENDER_FORMAT_UNKNOWN;
	ThreadedRenderMetrics before, after;
	for (unsigned image = 0; image < 6; ++image)
	{
		const bool expanded = image < 3;
		const bool reversed = image == 2;
		const bool retry = image == 5;
		if (retry && !renderer.GetThreadedMetrics(&before)) return Check(false, "read pre-retry metrics");
		// Cycle through more distinct source addresses than the encoder can
		// retain during warm-up. Each packet then has space for the four
		// unique states of the measured run even when it starts with uploads.
		std::vector<LegacyLogicalState> states(expanded ? 16 : 4);
		std::vector<NativeSortedDraw> sources, scalar;
		std::vector<NativeSortedRun> runs(count);
		std::vector<NativeVertex> vertices(count * 4);
		std::vector<unsigned short> indices(count * 3);
		for (unsigned i = 0; i < states.size(); ++i)
		{
			LegacyLogicalState &state = states[i];
			state.pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
			state.pipeline.depthStencil.depthEnable = false;
			state.pipeline.depthStencil.depthWrite = false;
			state.pipeline.blend.blendEnable = true;
			state.pipeline.blend.sourceColor = RENDER_BLEND_SOURCE_ALPHA;
			state.pipeline.blend.destinationColor = RENDER_BLEND_INVERSE_SOURCE_ALPHA;
			state.constants.world.values[12] = (i & 1) ? .015625f : -.015625f;
			state.constants.world.values[13] = (i & 2) ? .015625f : -.015625f;
			if (!expanded) sources.emplace_back(state, packet);
		}
		for (unsigned i = 0; i < count; ++i)
		{
			const unsigned slot = reversed ? count - 1 - i : i;
			const unsigned layer = slot / 64;
			const unsigned tile = slot % 64;
			const unsigned source = (tile + layer) % 4;
			const unsigned base = (count - 1 - slot) * 4;
			const unsigned start = ((slot * 5 + 2) % count) * 3;
			const float x = -.875f + .25f * (tile % 8);
			const float y = -.875f + .25f * (tile / 8);
			vertices[base] = { x - .10f, y - .10f, .5f, colors[layer] };
			vertices[base + 1] = { x - .04f, y + .10f, .5f, colors[layer] };
			vertices[base + 2] = { x + .10f, y - .10f, .5f, colors[layer] };
			vertices[base + 3] = { x + .04f, y + .10f, .5f, colors[layer] };
			indices[start] = 0;
			indices[start + 1] = (tile & 2) ? 1 : 3;
			indices[start + 2] = 2;
			const unsigned offset = base * sizeof(NativeVertex);
			runs[i] = { source, offset, 4, start, 3 };
			if (expanded)
			{
				scalar.emplace_back(states[source + (i / 4 % 4) * 4], packet);
				scalar.back().packet.vertexOffset = offset;
				scalar.back().packet.startIndex = start;
			}
		}
		if (renderer.BeginFrame() != RENDER_RESULT_OK ||
			renderer.SetViewport(RenderViewport(0, 0, 64, 64, 0, 1)) != RENDER_RESULT_OK ||
			renderer.ClearExternal(RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH, RenderFloat4(), 1, 0) != RENDER_RESULT_OK)
			return Check(false, "begin sorted parity frame");
		unsigned accepted = 0;
		NativeSortedGeometrySink &sink = owner;
		auto submit = [&](const NativeSortedBatch &batch) {
			return sink.SubmitNativeSortedPassRuns(NativeSortedPass(), batch,
				vertices.data(), vertices.size() * sizeof(NativeVertex),
				indices.data(), indices.size() * sizeof(unsigned short), &accepted);
		};
		if (expanded)
		{
			// No compact runs. Also warm the queue before the no-growth path.
			if (submit(NativeSortedBatch(scalar.data(), count)) != RENDER_RESULT_OK || accepted != count)
				return Check(false, "expanded sorted reference submits every draw");
		}
		else
		{
			unsigned begin = 0;
			if (retry)
			{
				// Reject a missing texture after two complete publications. A
				// duplicate prefix during retry would change the blended pixels.
				begin = 128;
				const unsigned saved = runs[begin].source;
				sources.emplace_back(states[saved], packet);
				sources.back().packet.texturePresenceMask = 1;
				runs[begin].source = 4;
				if (submit(NativeSortedBatch(sources.data(), 5, runs.data(), count)) != RENDER_RESULT_INVALID_ARGUMENT ||
					accepted != begin || sources.back().packet.startIndex != runs[begin].startIndex)
					return Check(false, "late sorted rejection preserves the exact accepted prefix");
				runs[begin].source = saved;
			}
			if (submit(NativeSortedBatch(sources.data(), 4, runs.data() + begin, count - begin)) != RENDER_RESULT_OK ||
				accepted != count - begin)
				return Check(false, "compact sorted submission accepts only the remaining draws");
		}
		// The sink's borrow has ended, even if the owner is still executing.
		for (auto &state : states) state.constants.world.values[12] = 8;
		std::memset(vertices.data(), 0, vertices.size() * sizeof(NativeVertex));
		std::memset(indices.data(), 0, indices.size() * sizeof(unsigned short));
		sources.clear();
		scalar.clear();
		runs.clear();
		RenderFormat format = RENDER_FORMAT_UNKNOWN;
		if (renderer.EndFrame(false) != RENDER_RESULT_OK || renderer.FinalizeEndedFrame(false) != RENDER_RESULT_OK ||
			renderer.DrainThreaded() != RENDER_RESULT_OK ||
			renderer.CaptureBackBuffer(pixels.data(), pixels.size(), 64 * 4, &format) != RENDER_RESULT_OK)
			return Check(false, "drain and read back sorted native frame");
		if (!image)
		{
			reference = pixels;
			referenceFormat = format;
		}
		else if (format != referenceFormat || (reversed ? pixels == reference : pixels != reference))
			return Check(false, "only reversing the transparent reference may change sorted pixels");
		if (reversed && (!renderer.GetThreadedMetrics(&before) || before.sortedCohorts || before.sortedCohortDraws))
			return Check(false, "expanded reference bypasses cohort admission");
		if (retry && enabled && (!renderer.GetThreadedMetrics(&after) ||
			after.sortedCohortDraws - before.sortedCohortDraws != count))
			return Check(false, "cohort executes both the accepted prefix and retried tail exactly once");
	}
	if (!renderer.GetThreadedMetrics(&after)) return Check(false, "read sorted execution counters");
	std::printf("SORTED_COHORT enabled=%u cohorts=%llu draws=%llu\n", enabled ? 1U : 0U,
		static_cast<unsigned long long>(after.sortedCohorts),
		static_cast<unsigned long long>(after.sortedCohortDraws));
	return Check(enabled ? after.sortedCohorts > 0 && after.sortedCohortDraws >= 64 :
		!after.sortedCohorts && !after.sortedCohortDraws, "sorted backend counters agree with opt-in");
}
#endif

struct PollCompletionFromWorkerRequest
{
	NativeW3D2 *owner;
	bool refusedBorrow;
	bool refusedPublicPoll;
	rts::render::RenderResult result;
};

DWORD WINAPI PollCompletionFromWorker(void *parameter)
{
	using namespace rts::render;
	PollCompletionFromWorkerRequest *request =
		static_cast<PollCompletionFromWorkerRequest *>(parameter);
	ThreadedRenderFrameCompletion completed;
	request->refusedBorrow = NativeW3DRecoveryTestAccess::BorrowCompletionDevice(
		&request->owner->Renderer()) == 0;
	request->refusedPublicPoll =
		!request->owner->Renderer().PollThreadedCompletion(&completed);
	request->result = NativeW3DRecoveryTestAccess::PollCompletions(
		request->owner, 0, 0);
	return 0;
}

// The serial backend completes a failed upload without publishing its mailbox.
// The next owner command publishes it while cancelling a different open frame.
int TestShadowUploadPublication(NativeW3D2 &owner, ThreadedCaptureFactoryContext &context,
	bool compact, bool failVertex, bool failIndex)
{
	using namespace rts::render;
	NativeGameRenderOwnerScope scope;
	NativeW3DBufferOwner previousVertices, previousIndices, vertices, indices;
	const float xyz[6 * 3] = {};
	const unsigned short triangle[3] = { 0, 1, 2 };
	BufferDescriptor buffer;
	buffer.usage = RENDER_USAGE_DYNAMIC;
	buffer.binding = RENDER_BUFFER_VERTEX;
	buffer.stride = 3 * sizeof(float);
	buffer.byteCount = sizeof(xyz);
	GpuHandle oldVb, oldIb, vb, ib;
	if (Check(scope.Get() == &owner && previousVertices.Create(buffer) == RENDER_RESULT_OK &&
		vertices.Create(buffer) == RENDER_RESULT_OK &&
		previousVertices.AcquireVertexBinding(&oldVb) == RENDER_RESULT_OK &&
		vertices.AcquireVertexBinding(&vb) == RENDER_RESULT_OK && oldVb != vb,
		"shadow publication creates two distinct XYZ buffers")) return 1;
	buffer.binding = RENDER_BUFFER_INDEX;
	buffer.stride = sizeof(unsigned short);
	buffer.byteCount = sizeof(triangle);
	if (Check(previousIndices.Create(buffer) == RENDER_RESULT_OK &&
		indices.Create(buffer) == RENDER_RESULT_OK &&
		previousIndices.AcquireIndexBinding(&oldIb) == RENDER_RESULT_OK &&
		indices.AcquireIndexBinding(&ib) == RENDER_RESULT_OK && oldIb != ib,
		"shadow publication creates two distinct R16 buffers")) return 1;

	GameRenderCommand vertex = {}, index = {}, transform = {};
	vertex.type = GAME_RENDER_COMMAND_SET_VERTEX_BUFFER;
	vertex.resource0 = { oldVb.index(), oldVb.generation() };
	vertex.value0 = GAME_VERTEX_XYZ;
	vertex.value1 = 3 * sizeof(float);
	index.type = GAME_RENDER_COMMAND_SET_INDEX_BUFFER;
	index.resource0 = { oldIb.index(), oldIb.generation() };
	index.value0 = RENDER_FORMAT_R16_UINT;
	RenderMatrix4 world;
	transform.type = GAME_RENDER_COMMAND_SET_TRANSFORM;
	transform.value0 = LEGACY_TRANSFORM_WORLD;
	transform.input = &world;
	transform.inputBytes = sizeof(world);
	ResetTrackedLegacyState();
	LegacyPipelineState pipeline;
	pipeline.vertexProgram = RENDER_LEGACY_VERTEX_TREES;
	TrackLegacyPipelineState(pipeline);
	if (Check(owner.ExecuteGameRenderCommand(index) == RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(transform) == RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(vertex) == RENDER_RESULT_OK &&
		NativeW3DRecoveryTestAccess::HasShadowBindings(&owner, oldVb, oldIb, 0),
		"shadow publication starts with a different vertex, index and base")) return 1;

	const unsigned int presents = context.presentCalls;
	auto upload = [&]() {
		return (!failVertex || owner.Resources().UpdateBuffer(vb, xyz, sizeof(xyz), 0,
			RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK) &&
			(!failIndex || owner.Resources().UpdateBuffer(ib, triangle, sizeof(triangle), 0,
				RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK);
	};
	// In the paired case also fail the new DISCARD writes. A successful
	// replacement during cancellation would restore the published ranges.
	if (Check(owner.Renderer().BeginFrame() == RENDER_RESULT_OK && upload() &&
		owner.Renderer().EndFrame(false) == RENDER_RESULT_OK &&
		owner.Renderer().FinalizeEndedFrame(true) == RENDER_RESULT_FAILED &&
		owner.Renderer().BeginFrame() == RENDER_RESULT_OK && (!(failVertex && failIndex) || upload()),
		"failed upload leaves a completion for the next frame")) return 1;
	const NativeW3DSubmissionSequence open = owner.Renderer().CurrentThreadedFrameSequence();
	GpuHandle acquired;
	if (Check(open != 0 && owner.IsReadyForRendering() &&
		indices.AcquireIndexBinding(&acquired) == RENDER_RESULT_OK && acquired == ib &&
		vertices.AcquireVertexBinding(&acquired) == RENDER_RESULT_OK && acquired == vb &&
		!owner.Resources().HasBufferAuthorityFailure(vb) &&
		!owner.Resources().HasBufferAuthorityFailure(ib),
		"both shadow bindings are live and admitted before publication")) return 1;

	world.values[12] = 0.375f;
	index.resource0 = { ib.index(), ib.generation() };
	index.signedValue0 = 3;
	GameRenderCommand draw = {};
	draw.value1 = 1;
	draw.value3 = 3;
	if (compact)
	{
		draw.type = GAME_RENDER_COMMAND_DRAW_SHADOW_VOLUME;
		draw.resource0 = { vb.index(), vb.generation() };
		draw.resource1 = index.resource0;
		draw.signedValue0 = index.signedValue0;
		draw.input = &world;
		draw.inputBytes = sizeof(world);
	}
	else
	{
		// As in the title, acquire the vertex only after index and world.
		if (Check(owner.ExecuteGameRenderCommand(index) == RENDER_RESULT_OK &&
			owner.ExecuteGameRenderCommand(transform) == RENDER_RESULT_OK,
			"ordinary index and world survive publication")) return 1;
		const RenderResult bound = vertices.AcquireVertexBinding(&acquired);
		if (failVertex)
		{
			if (Check(bound == RENDER_RESULT_FAILED && !acquired.isValid(),
				"ordinary vertex acquisition rejects failed content")) return 1;
			owner.RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		}
		else
		{
			vertex.resource0 = { acquired.index(), acquired.generation() };
			if (Check(bound == RENDER_RESULT_OK && acquired == vb &&
				owner.ExecuteGameRenderCommand(vertex) == RENDER_RESULT_OK,
				"ordinary vertex setter survives failed index content")) return 1;
		}
		owner.SetGameVertexShader(GAME_VERTEX_XYZ);
		draw.type = GAME_RENDER_COMMAND_DRAW_TRIANGLES;
	}
	const RenderResult rejected = owner.ExecuteGameRenderCommand(draw);
	LegacyLogicalState tracked;
	int result = Check(rejected == RENDER_RESULT_INVALID_ARGUMENT && owner.IsOperational() &&
		!owner.Renderer().IsFrameOpen() && owner.Renderer().CurrentThreadedFrameSequence() == 0 &&
		owner.Renderer().LastThreadedSubmissionSequence() == open && context.presentCalls == presents &&
		owner.Resources().IsValid(vb) && owner.Resources().IsValid(ib) &&
		owner.Resources().HasBufferAuthorityFailure(vb) == failVertex &&
		owner.Resources().HasBufferAuthorityFailure(ib) == failIndex,
		"publication cancels the exact frame without presenting or retiring handles");
	result |= Check(GetTrackedLegacyLogicalState(&tracked) &&
		std::memcmp(tracked.constants.world.values, world.values, sizeof(world.values)) == 0 &&
		tracked.pipeline.vertexProgram == RENDER_LEGACY_VERTEX_FIXED_FUNCTION &&
		NativeW3DRecoveryTestAccess::HasShadowBindings(&owner, failVertex ? oldVb : vb, ib, 3),
		compact ? "compact shadow retains the ordinary setters after failed publication" :
			"ordinary shadow retains successful setters after failed publication");
	result |= Check(owner.BeginGameDisplayIteration() == RENDER_RESULT_FAILED &&
		owner.BeginGameDisplayIteration() == RENDER_RESULT_OK,
		"shadow publication reports the deferred failure exactly once");
	ResetTrackedLegacyState();
	return result;
}

int TestPinnedCompletionPolling(HWND window)
{
	using namespace rts::render;
	int result = 0;
	{
		NativeW3D2 empty;
		ThreadedRenderFrameCompletion untouched;
		untouched.sequence = 7;
		result |= Check(NativeW3DRecoveryTestAccess::BorrowCompletionDevice(
			&empty.Renderer()) == 0 &&
			!empty.Renderer().PollThreadedCompletion(&untouched) &&
			NativeW3DRecoveryTestAccess::PollCompletions(&empty, 7, &untouched) ==
				RENDER_RESULT_OK && untouched.sequence == 7,
			"unattached polling retains public refusal and leaves match untouched");
	}
	RenderDeviceParameters parameters;
	parameters.backend = RENDER_BACKEND_D3D11;
	parameters.window = window;
	parameters.width = parameters.height = 64;
	parameters.enableVsync = false;
	parameters.allowSoftwareFallback = true;
	IRenderDevice *immediate = CreateD3D11RenderDevice();
	if (immediate == 0)
		return result | Check(false, "poll fixture allocates immediate backend");
	const RenderResult immediateInitialize = immediate->initialize(parameters);
	if (immediateInitialize != RENDER_RESULT_OK)
	{
		immediate->shutdown();
		delete immediate;
		return immediateInitialize == RENDER_RESULT_UNSUPPORTED ? 77 :
			result | Check(false, "poll fixture initializes immediate backend");
	}
	{
		NativeW3D2 unthreaded;
		result |= Check(unthreaded.AttachBackend(immediate,
			immediate->immediateContext()) == RENDER_RESULT_OK,
			"poll fixture attaches nonthreaded backend");
		NativeGameRenderOwnerScope scope;
		ThreadedRenderFrameCompletion untouched;
		untouched.sequence = 7;
		result |= Check(NativeW3DRecoveryTestAccess::BorrowCompletionDevice(
			&unthreaded.Renderer()) == 0 &&
			!unthreaded.Renderer().PollThreadedCompletion(&untouched) &&
			NativeW3DRecoveryTestAccess::PollCompletions(&unthreaded, 7,
				&untouched) == RENDER_RESULT_OK && untouched.sequence == 7 &&
			NativeW3DRecoveryTestAccess::ServiceCompletions(&unthreaded) ==
				RENDER_RESULT_OK,
			"pinned nonthreaded polling retains ordinary early return");
	}
	immediate->shutdown();
	delete immediate;

	ThreadedCaptureFactoryContext factoryContext;
	ThreadedRenderOptions options;
	options.serial = true;
	options.maxFramesInFlight = 2;
	options.maxPacketBytes = 1024 * 1024;
	options.maxPacketCommands = 256;
	options.resourceCapacity = 16;
	IRenderDevice *device = CreateThreadedRenderDevice(
		CreateThreadedCaptureBackend, &factoryContext, options);
	if (device == 0)
		return result | Check(false, "poll fixture allocates threaded backend");
	const RenderResult initialize = device->initialize(parameters);
	if (initialize != RENDER_RESULT_OK)
	{
		device->shutdown();
		delete device;
		return initialize == RENDER_RESULT_UNSUPPORTED ? 77 :
			result | Check(false, "poll fixture initializes threaded backend");
	}
	NativeW3D2 owner;
	result |= Check(owner.AttachBackend(device, device->immediateContext()) ==
		RENDER_RESULT_OK, "poll fixture attaches threaded aggregate");
	{
		NativeGameRenderOwnerScope scope;
		ThreadedRenderFrameCompletion matched;
		matched.sequence = 7;
		result |= Check(scope.Get() == &owner &&
			NativeW3DRecoveryTestAccess::BorrowCompletionDevice(
				&owner.Renderer()) == device &&
			!owner.Renderer().PollThreadedCompletion(0) &&
			NativeW3DRecoveryTestAccess::PollCompletions(&owner, 7, &matched) ==
				RENDER_RESULT_OK && matched.sequence == 0 &&
			NativeW3DRecoveryTestAccess::ServiceCompletions(&owner) ==
				RENDER_RESULT_OK,
			"pinned empty mailbox resets match and services successfully");
	}
	PollCompletionFromWorkerRequest request = { &owner, false, false,
		RENDER_RESULT_FAILED };
	HANDLE thread = CreateThread(0, 0, PollCompletionFromWorker, &request, 0, 0);
	result |= Check(thread != 0, "off-owner poll worker starts");
	if (thread != 0)
	{
		WaitForSingleObject(thread, INFINITE);
		CloseHandle(thread);
		result |= Check(request.refusedBorrow && request.refusedPublicPoll &&
			request.result == RENDER_RESULT_OK,
			"wrong-thread private and public polling retain original refusal");
	}
	const unsigned int bytes[6] = { 1, 2, 3, 4, 5, 6 };
	BufferDescriptor descriptor;
	descriptor.byteCount = sizeof(bytes);
	descriptor.stride = sizeof(bytes[0]);
	descriptor.binding = RENDER_BUFFER_VERTEX;
	descriptor.usage = RENDER_USAGE_DEFAULT;
	GpuHandle buffer, retired;
	result |= Check(owner.Resources().CreateBuffer(descriptor, 0, 0, &buffer) ==
		RENDER_RESULT_OK && owner.Resources().CreateBuffer(descriptor, 0, 0,
			&retired) == RENDER_RESULT_OK,
		"poll fixture creates pending and retiring ranges");
	NativeW3DSubmissionSequence sequences[2] = {};
	for (unsigned int frame = 0; frame != 2; ++frame)
	{
		result |= Check(owner.Renderer().BeginFrame() == RENDER_RESULT_OK &&
			owner.Resources().UpdateBuffer(buffer, bytes + frame * 3,
				3 * sizeof(bytes[0]), frame * 3 * sizeof(bytes[0])) ==
				RENDER_RESULT_OK &&
			owner.Resources().UpdateBuffer(retired, bytes, sizeof(bytes), 0) ==
				RENDER_RESULT_OK &&
			owner.Renderer().EndFrame(false) == RENDER_RESULT_OK &&
			owner.Renderer().FinalizeEndedFrame(false) == RENDER_RESULT_OK,
			"poll fixture seals a frame without aggregate servicing");
		sequences[frame] = owner.Renderer().LastThreadedSubmissionSequence();
	}
	const unsigned int beforeDestroyCalls = factoryContext.destroyCalls;
	const unsigned int beforeDestroyRefusals = factoryContext.destroyRefusals;
	RenderResourceStatistics beforeRetirement, afterRetirement;
	result |= Check(owner.Renderer().DrainThreaded() == RENDER_RESULT_OK &&
		sequences[0] != 0 && sequences[1] > sequences[0] &&
		NativeW3DRecoveryTestAccess::GetResourceStatistics(&owner.Renderer(),
			&beforeRetirement) == RENDER_RESULT_OK && beforeRetirement.bufferCount >= 2 &&
		NativeW3DRecoveryTestAccess::ConfigureResourceFault(&owner.Renderer(),
			RENDER_RESOURCE_FAULT_BUFFER_DESTRUCTION, 1,
			RENDER_RESULT_FAILED) == RENDER_RESULT_OK &&
		owner.Resources().RetireBuffer(retired),
		"two FIFO completions precede refused destruction and exact-slot retirement");
	NativeW3DBufferDescription retiredDescription;
	GpuHandle retiredRange = retired;
	// Rollback refusal is a synchronous control reply, not a failed frame.
	// A successful destroy would remove the slot and reduce backend counts;
	// failed retirement retains that exact slot while refusing draw authority.
	result |= Check(NativeW3DRecoveryTestAccess::GetResourceStatistics(
		&owner.Renderer(), &afterRetirement) == RENDER_RESULT_OK &&
		factoryContext.destroyCalls == beforeDestroyCalls + 1 &&
		factoryContext.destroyRefusals == beforeDestroyRefusals + 1 &&
		afterRetirement.bufferCount == beforeRetirement.bufferCount &&
		afterRetirement.liveHandles == beforeRetirement.liveHandles &&
		afterRetirement.nativeResourceCount == beforeRetirement.nativeResourceCount &&
		owner.Resources().DescribeBuffer(retired, &retiredDescription) == RENDER_RESULT_OK &&
		retiredDescription.authority == NATIVE_W3D_CONTENT_INVALID &&
		!owner.Resources().IsValid(retired) &&
		owner.Resources().AcquireVertexBufferRange(retired, sizeof(bytes[0]),
			0, 0, 6, &retiredRange) == RENDER_RESULT_INVALID_ARGUMENT &&
		!retiredRange.isValid() && owner.Renderer().DrainThreaded() == RENDER_RESULT_OK,
		"actual destruction refusal retains allocation and exact retired slot without poisoning the frame fence");
	NativeW3DResources *foreign = new NativeW3DResources(2);
	GpuHandle foreignBuffer;
	result |= Check(foreign->Bind(&owner.Renderer()) == RENDER_RESULT_OK &&
		foreign->CreateBuffer(descriptor, bytes, sizeof(bytes), &foreignBuffer) ==
			RENDER_RESULT_OK, "foreign cleanup table binds to shared state");
	DestroyResourcesRequest cleanup = { foreign };
	thread = CreateThread(0, 0, DestroyResourcesFromWorker, &cleanup, 0, 0);
	result |= Check(thread != 0, "foreign cleanup worker starts");
	if (thread != 0)
	{
		WaitForSingleObject(thread, INFINITE);
		CloseHandle(thread);
		result |= Check(cleanup.resources == 0 &&
			owner.Renderer().PendingCleanup() == 1,
			"foreign destruction queues cleanup before pinned polling");
	}
	else
		delete foreign;
	{
		NativeGameRenderOwnerScope scope;
		ThreadedRenderFrameCompletion matched;
		GpuHandle range;
		retiredRange = retired;
		result |= Check(NativeW3DRecoveryTestAccess::PollCompletions(&owner,
			sequences[0], &matched) == RENDER_RESULT_OK &&
			matched.sequence == sequences[0] && matched.result == RENDER_RESULT_OK &&
			owner.Resources().AcquireVertexBufferRange(buffer, sizeof(bytes[0]),
				0, 0, 6, &range) == RENDER_RESULT_OK && range.isValid() &&
			!owner.Resources().IsValid(retired) &&
			owner.Resources().DescribeBuffer(retired, &retiredDescription) == RENDER_RESULT_OK &&
			retiredDescription.authority == NATIVE_W3D_CONTENT_INVALID &&
			owner.Resources().AcquireVertexBufferRange(retired, sizeof(bytes[0]),
				0, 0, 6, &retiredRange) == RENDER_RESULT_INVALID_ARGUMENT &&
			!retiredRange.isValid() &&
			(thread == 0 || owner.Renderer().PendingCleanup() == 1),
			"pinned FIFO poll matches wanted sequence, publishes ranges, skips retired slot and does not drain foreign cleanup");
		matched.sequence = 7;
		result |= Check(NativeW3DRecoveryTestAccess::PollCompletions(&owner,
			sequences[1], &matched) == RENDER_RESULT_OK && matched.sequence == 0,
			"wanted matching still consumes all later FIFO completions");
	}
	result |= Check(owner.Renderer().BeginFrame() == RENDER_RESULT_OK &&
		owner.Renderer().PendingCleanup() == 0 &&
		owner.Renderer().EndFrame(false) == RENDER_RESULT_OK &&
		owner.Renderer().FinalizeEndedFrame(false) == RENDER_RESULT_OK &&
		owner.Renderer().DrainThreaded() == RENDER_RESULT_OK,
		"subsequent frame boundary drains queued cleanup");
	{
		NativeGameRenderOwnerScope scope;
#ifdef _WIN64
		RenderMatrix4 world, actualWorld;
		world.values[12] = 17.0f;
		result |= Check(scope.Get() == &owner && !ThreadedCompletionQueueEmpty(device) &&
			!NativeW3DRecoveryTestAccess::ReadyForJoinedDraw(&owner) &&
			!NativeW3DRecoveryTestAccess::TryRigidWorld(owner, world) &&
			!ThreadedCompletionQueueEmpty(device) &&
			owner.SetGameWorldMatrix(world) == RENDER_RESULT_OK &&
			ThreadedCompletionQueueEmpty(device),
			"typed mesh admission drains the pinned pending completion");
		world.values[12] = 23.0f;
		result |= Check(owner.SetGameWorldMatrix(world) == RENDER_RESULT_OK &&
			GetTrackedLegacyTransform(LEGACY_TRANSFORM_WORLD, &actualWorld) &&
			actualWorld.values[12] == 23.0f && ThreadedCompletionQueueEmpty(device),
			"pinned typed mesh accepts a second transform on an empty queue");
		result |= Check(NativeW3DRecoveryTestAccess::CheckLiveCommandReadiness(owner),
			"warm command admission observes both failure channels and preserves empty flush boundaries");
#endif
		result |= Check(NativeW3DRecoveryTestAccess::ServiceCompletions(&owner) ==
			RENDER_RESULT_OK, "subsequent service obtains a fresh poll borrow");
	}
#ifdef _WIN64
	// The generic particle path alternates transform writes with reads that
	// flush rigid work. Neither the pin nor the previous command proves that
	// a new completion has not arrived.
	result |= Check(!NativeW3DRecoveryTestAccess::ReadyForPinnedCommand(&owner) &&
		owner.Renderer().BeginFrame() == RENDER_RESULT_OK &&
		owner.Renderer().EndFrame(false) == RENDER_RESULT_OK &&
		owner.Renderer().FinalizeEndedFrame(false) == RENDER_RESULT_OK &&
		owner.Renderer().DrainThreaded() == RENDER_RESULT_OK,
		"an unpinned owner cannot borrow command readiness");
	{
		NativeGameRenderOwnerScope scope;
		RenderMatrix4 view, observed;
		view.values[12] = 42.5f;
		GameRenderCommand set = {};
		set.type = GAME_RENDER_COMMAND_SET_TRANSFORM;
		set.value0 = LEGACY_TRANSFORM_VIEW;
		set.input = &view;
		set.inputBytes = sizeof(view);
		GameRenderCommand get = {};
		get.type = GAME_RENDER_COMMAND_GET_TRANSFORM;
		get.value0 = LEGACY_TRANSFORM_VIEW;
		get.output = &observed;
		get.outputBytes = sizeof(observed);
		result |= Check(scope.Get() == &owner && !ThreadedCompletionQueueEmpty(device) &&
			!NativeW3DRecoveryTestAccess::ReadyForPinnedCommand(&owner) &&
			owner.ExecuteGameRenderCommand(set) == RENDER_RESULT_OK &&
			ThreadedCompletionQueueEmpty(device) &&
			NativeW3DRecoveryTestAccess::ReadyForPinnedCommand(&owner) &&
			owner.ExecuteGameRenderCommand(get) == RENDER_RESULT_OK &&
			!std::memcmp(view.values, observed.values, sizeof(view.values)),
			"generic command publishes a queued completion before the next pinned read");
		observed.values[12] = -1.0f;
		get.resource1.index = 1;
		result |= Check(owner.ExecuteGameRenderCommand(get) == RENDER_RESULT_INVALID_ARGUMENT &&
			observed.values[12] == -1.0f && owner.BeginGameDisplayIteration() == RENDER_RESULT_OK,
			"empty pinned mailbox never authorizes a malformed secondary handle");
	}
#endif
	factoryContext.failUpdate = true;
	for (unsigned int path = 0; path != 2; ++path)
	{
		result |= TestShadowUploadPublication(owner, factoryContext, path != 0, true, false);
		result |= TestShadowUploadPublication(owner, factoryContext, path != 0, false, true);
		result |= TestShadowUploadPublication(owner, factoryContext, path != 0, true, true);
	}
	factoryContext.failUpdate = false;
	factoryContext.failClear = true;
	NativeW3DSubmissionSequence firstFailure = 0;
	for (unsigned int frame = 0; frame != 2; ++frame)
	{
		result |= Check(owner.Renderer().BeginFrame() == RENDER_RESULT_OK &&
			owner.Renderer().ClearExternal(RENDER_CLEAR_COLOR,
				RenderFloat4(), 1.0f, 0) == RENDER_RESULT_OK &&
			owner.Renderer().EndFrame(false) == RENDER_RESULT_OK &&
			owner.Renderer().FinalizeEndedFrame(false) == RENDER_RESULT_FAILED,
			"poll fixture queues independent failed clear frames");
		if (frame == 0)
			firstFailure = owner.Renderer().LastThreadedSubmissionSequence();
	}
	factoryContext.failClear = false;
	result |= Check(owner.Renderer().DrainThreaded() == RENDER_RESULT_FAILED,
		"failed frame results remain observable at the original fence");
	{
		NativeGameRenderOwnerScope scope;
		ThreadedRenderFrameCompletion matched;
		result |= Check(NativeW3DRecoveryTestAccess::PollCompletions(&owner,
			firstFailure, &matched) == RENDER_RESULT_OK &&
			matched.sequence == firstFailure && matched.result == RENDER_RESULT_FAILED &&
			NativeW3DRecoveryTestAccess::DeferredFailure(&owner) == firstFailure,
			"pinned polling retains the first FIFO failure and wanted failure record");
#ifdef _WIN64
		result |= Check(!NativeW3DRecoveryTestAccess::ReadyForPinnedCommand(&owner),
			"an empty mailbox cannot bypass an unpublished failure");
#endif
		result |= Check(owner.BeginGameDisplayIteration() == RENDER_RESULT_FAILED &&
			NativeW3DRecoveryTestAccess::DeferredFailure(&owner) == 0,
			"ordinary display boundary consumes the retained failure before resource-only test");
	}
	// Outside a frame this upload produces no frame-mailbox completion. The
	// borrowed owner cannot recover the external device, so recovery fails closed.
	factoryContext.failUpdateRemoval = true;
	result |= Check(device->updateBufferResource(buffer, bytes, sizeof(bytes), 0) ==
		RENDER_RESULT_OK && owner.Renderer().DrainThreaded() ==
			RENDER_RESULT_DEVICE_REMOVED,
		"resource-only packet reports removal without a frame mailbox");
	factoryContext.failUpdateRemoval = false;
	{
		NativeGameRenderOwnerScope scope;
		ThreadedRenderFrameCompletion matched;
		result |= Check(NativeW3DRecoveryTestAccess::PollCompletions(&owner, 0,
			&matched) == RENDER_RESULT_OK && matched.sequence == 0 &&
			NativeW3DRecoveryTestAccess::ServiceCompletions(&owner) !=
				RENDER_RESULT_OK &&
			NativeW3DRecoveryTestAccess::DeferredFailure(&owner) != 0,
			"live post-poll probe retains mailbox-free failure and failed recovery");
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_BEGIN_RENDER;
		result |= Check(owner.ExecuteGameRenderCommand(command) ==
			RENDER_RESULT_INVALID_ARGUMENT && !owner.Renderer().IsFrameOpen(),
			"next command rejects the failed backend instead of retaining old operational state");
	}
	(void)owner.Shutdown();
	result |= Check(NativeW3DRecoveryTestAccess::BorrowCompletionDevice(
		&owner.Renderer()) == 0, "shutdown ends all device borrows");
	device->shutdown();
	delete device;
	return result;
}

int TestPinnedOwnedRecoveryFailure(HWND window)
{
	using namespace rts::render;
	int result = 0;
	NativeW3D2 owner;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;
	const RenderResult initialize = owner.Initialize(window, descriptor);
	if (initialize == RENDER_RESULT_UNSUPPORTED) return 77;
	result |= Check(initialize == RENDER_RESULT_OK,
		"pinned terminal recovery fixture initializes owned backend");
	if (initialize != RENDER_RESULT_OK) return result;
	CountingResizeHook hook;
	owner.SetGameCleanupHook(&hook);
	// The existing recovery transaction rejects an unexpected bound registry
	// after backend recovery. This deterministic production refusal tears down
	// the owned facade, not merely its operational flag.
	NativeW3DResources extraRegistry(1);
	result |= Check(extraRegistry.Bind(&owner.Renderer()) == RENDER_RESULT_OK &&
		owner.Renderer().SetGamma(1.1f, 0.0f, 1.0f, false, true) ==
			RENDER_RESULT_OK &&
		NativeW3DRecoveryTestAccess::ConfigureResourceFault(&owner.Renderer(),
			RENDER_RESOURCE_FAULT_PRESENTATION_PASS, 1,
			RENDER_RESULT_DEVICE_REMOVED) == RENDER_RESULT_OK &&
		owner.Renderer().BeginFrame() == RENDER_RESULT_OK &&
		owner.Renderer().EndFrame(true) == RENDER_RESULT_OK &&
		owner.Renderer().DrainThreaded() == RENDER_RESULT_DEVICE_REMOVED,
		"owned fixture seals removal before pinned completion recovery");
	{
		NativeGameRenderOwnerScope scope;
		result |= Check(scope.Get() == &owner &&
#ifdef _WIN64
			owner.SetGameWorldMatrix(RenderMatrix4()) != RENDER_RESULT_OK &&
#else
			NativeW3DRecoveryTestAccess::ServiceCompletions(&owner) != RENDER_RESULT_OK &&
#endif
			!owner.Renderer().HasBackendState() &&
			NativeW3DRecoveryTestAccess::BorrowCompletionDevice(&owner.Renderer()) == 0 &&
			hook.releaseCalls == 1 && hook.reacquireCalls == 0,
			"pinned service ends polling before callback and terminal recovery deletes facade");
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_BEGIN_RENDER;
		result |= Check(owner.ExecuteGameRenderCommand(command) ==
			RENDER_RESULT_INVALID_ARGUMENT && !owner.Renderer().IsFrameOpen() &&
			NativeW3DRecoveryTestAccess::ServiceCompletions(&owner) == RENDER_RESULT_OK,
			"next command and poll observe detached state without a stale device borrow");
	}
	result |= Check(!owner.Renderer().HasBackendState() &&
		owner.Resources().IsOwnerThread() &&
		GetGameRenderClientNativeOwner() == &owner,
		"terminal recovery retains its published owner and attached resource state");
	// The command pin above has been released. The original owner thread waits
	// for the worker before inspecting the result or touching the aggregate.
	ShutdownRequest foreignShutdown = { &owner, RENDER_RESULT_OK };
	HANDLE shutdownThread = CreateThread(0, 0, ShutdownFromWorker,
		&foreignShutdown, 0, 0);
	result |= Check(shutdownThread != 0,
		"terminal recovery starts an off-owner shutdown probe");
	if (shutdownThread != 0)
	{
		WaitForSingleObject(shutdownThread, INFINITE);
		CloseHandle(shutdownThread);
		result |= Check(foreignShutdown.result == RENDER_RESULT_INVALID_ARGUMENT,
			"terminal recovery rejects off-owner shutdown");
		result |= Check(GetGameRenderClientNativeOwner() == &owner,
			"rejected off-owner shutdown preserves owner publication");
		result |= Check(owner.Resources().IsOwnerThread(),
			"rejected off-owner shutdown preserves the attached resource state");
	}
	(void)extraRegistry.Shutdown();
	(void)owner.Shutdown();
	return result;
}

int TestBorrowedThreadedCapture(HWND window)
{
	int result = 0;
	ThreadedCaptureFactoryContext factoryContext;
	rts::render::ThreadedRenderOptions options;
	options.serial = true;
	options.maxFramesInFlight = 2;
	options.maxPacketBytes = 1024 * 1024;
	options.maxPacketCommands = 256;
	options.resourceCapacity = 16;
	rts::render::IRenderDevice *device =
		rts::render::CreateThreadedRenderDevice(
		CreateThreadedCaptureBackend, &factoryContext, options);
	result |= Check(device != 0,
		"borrowed threaded capture fixture allocates a device");
	if (device == 0)
		return result;
	rts::render::RenderDeviceParameters parameters;
	parameters.backend = rts::render::RENDER_BACKEND_D3D11;
	parameters.window = window;
	parameters.width = 64;
	parameters.height = 64;
	parameters.enableVsync = false;
	parameters.allowSoftwareFallback = true;
	const rts::render::RenderResult initializeResult =
		device->initialize(parameters);
	if (initializeResult == rts::render::RENDER_RESULT_UNSUPPORTED)
	{
		device->shutdown();
		delete device;
		return 77;
	}
	result |= Check(initializeResult == rts::render::RENDER_RESULT_OK,
		"borrowed threaded capture fixture initializes D3D11");
	if (initializeResult != rts::render::RENDER_RESULT_OK)
	{
		device->shutdown();
		delete device;
		return result;
	}
	NativeW3D2 owner;
	result |= Check(owner.AttachBackend(device, device->immediateContext()) ==
		rts::render::RENDER_RESULT_OK,
		"NativeW3D2 attaches the threaded capture owner without a second device");
	if (result != 0)
	{
		device->shutdown();
		delete device;
		return result;
	}
	result |= Check(rts::render::NativeGameClearFlags(false, false) == 0U &&
		rts::render::NativeGameClearFlags(true, false) ==
			rts::render::RENDER_CLEAR_COLOR &&
		rts::render::NativeGameClearFlags(false, true) ==
			(rts::render::RENDER_CLEAR_DEPTH | rts::render::RENDER_CLEAR_STENCIL) &&
		rts::render::NativeGameClearFlags(true, true) ==
			(rts::render::RENDER_CLEAR_COLOR | rts::render::RENDER_CLEAR_DEPTH |
				rts::render::RENDER_CLEAR_STENCIL),
		"game depth clears include stencil for volumetric shadow frames");

	rts::render::RenderCaptureRequestDescriptor captureDescriptor;
	CaptureProbe capture;
	capture.owner = &owner;
	capture.completed = 0;
	capture.cancelled = 0;
	capture.cancellationReason = rts::render::RENDER_RESULT_OK;
	capture.attemptShutdown = false;
	capture.shutdownResult = rts::render::RENDER_RESULT_OK;
	capture.frameWasOpen = true;
	capture.presentCalls = &factoryContext.presentCalls;
	capture.presentCallsAtCompletion = 0;
	capture.inspectFirstPixel = false;
	capture.firstPixelIsOpaqueRed = false;
	captureDescriptor.kind = rts::render::RENDER_CAPTURE_WW3D_SCREENSHOT;
	captureDescriptor.consumer = &capture;
	captureDescriptor.completed = CaptureCompleted;
	captureDescriptor.cancelled = CaptureCancelled;
	rts::render::RenderCaptureHandle handle;
	result |= Check(owner.QueueGameBackBufferCapture(captureDescriptor, &handle) ==
		rts::render::RENDER_RESULT_OK &&
		owner.Renderer().BeginFrame() == rts::render::RENDER_RESULT_OK,
		"borrowed threaded owner opens a frame with a pending capture");
	rts::render::GameRenderCommand endCommand = {};
	endCommand.type = rts::render::GAME_RENDER_COMMAND_END_RENDER;
	endCommand.value0 = 1;
	result |= Check(owner.ExecuteGameRenderCommand(endCommand) ==
		rts::render::RENDER_RESULT_OK && capture.completed == 1 &&
		capture.cancelled == 0 && !capture.frameWasOpen &&
		factoryContext.captureCalls == 1 && factoryContext.presentCalls == 1 &&
		capture.presentCallsAtCompletion == 1,
		"borrowed threaded capture finalizes after readback and presents once");

	endCommand.value0 = 0;
	result |= Check(owner.Renderer().BeginFrame() == rts::render::RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(endCommand) ==
			rts::render::RENDER_RESULT_OK && factoryContext.presentCalls == 1,
		"borrowed threaded non-present frame finalizes without presenting");
	// The next frame proves the explicit non-present finalizer cleared the
	// ThreadedRenderDevice recording/ended state rather than leaving it stuck.
	result |= Check(owner.Renderer().BeginFrame() == rts::render::RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(endCommand) ==
			rts::render::RENDER_RESULT_OK,
		"borrowed threaded owner accepts the frame after non-present finalization");

	CaptureProbe failedCapture;
	failedCapture.owner = &owner;
	failedCapture.completed = 0;
	failedCapture.cancelled = 0;
	failedCapture.cancellationReason = rts::render::RENDER_RESULT_OK;
	failedCapture.attemptShutdown = true;
	failedCapture.shutdownResult = rts::render::RENDER_RESULT_OK;
	failedCapture.frameWasOpen = true;
	failedCapture.presentCalls = 0;
	failedCapture.presentCallsAtCompletion = 0;
	failedCapture.inspectFirstPixel = false;
	failedCapture.firstPixelIsOpaqueRed = false;
	captureDescriptor.consumer = &failedCapture;
	factoryContext.failCapture = true;
	endCommand.value0 = 1;
	result |= Check(owner.QueueGameBackBufferCapture(captureDescriptor, &handle) ==
		rts::render::RENDER_RESULT_OK &&
		owner.Renderer().BeginFrame() == rts::render::RENDER_RESULT_OK,
		"borrowed threaded owner opens a frame for capture failure");
	rts::render::RenderResult captureFailure =
		rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	{
		// Production command dispatch pins the aggregate for the entire virtual
		// call. Reproduce that boundary so a cancellation callback can query the
		// owner but cannot destroy it reentrantly.
		rts::render::NativeGameRenderOwnerScope ownerScope;
		captureFailure = owner.ExecuteGameRenderCommand(endCommand);
	}
	result |= Check(captureFailure == rts::render::RENDER_RESULT_FAILED &&
		failedCapture.completed == 0 && failedCapture.cancelled == 1 &&
		failedCapture.cancellationReason ==
			rts::render::RENDER_RESULT_FAILED &&
		failedCapture.shutdownResult ==
			rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
		factoryContext.captureCalls == 2 && factoryContext.presentCalls == 1,
		"borrowed threaded capture failure cancels without presenting or reentrant shutdown");
	factoryContext.failCapture = false;
	result |= Check(owner.Renderer().BeginFrame() == rts::render::RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(endCommand) ==
			rts::render::RENDER_RESULT_OK,
		"borrowed threaded owner accepts a frame after failed capture finalization");

	factoryContext.failClear = true;
	// Even the serial-reference threaded device queues clear commands until
	// submission. Keep the backend fault active through END_RENDER and verify
	// failure at that execution boundary, not at producer queue admission.
	rts::render::GameRenderCommand beginCommand = {};
	beginCommand.type = rts::render::GAME_RENDER_COMMAND_BEGIN_RENDER;
	beginCommand.value0 = rts::render::RENDER_CLEAR_COLOR;
	beginCommand.float0 = 0.0f;
	beginCommand.float1 = 0.0f;
	beginCommand.float2 = 0.0f;
	beginCommand.float3 = 1.0f;
	beginCommand.float4 = 1.0f;
	const rts::render::RenderResult clearAdmission =
		owner.ExecuteGameRenderCommand(beginCommand);
	endCommand.value0 = 0;
	const rts::render::RenderResult clearFailure =
		owner.ExecuteGameRenderCommand(endCommand);
	factoryContext.failClear = false;
	result |= Check(clearAdmission == rts::render::RENDER_RESULT_OK &&
		clearFailure == rts::render::RENDER_RESULT_FAILED &&
		!owner.Renderer().IsFrameOpen(),
		"borrowed threaded clear failure is reported by sealed submission");
	result |= Check(
		owner.Renderer().BeginFrame() == rts::render::RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(endCommand) ==
			rts::render::RENDER_RESULT_OK,
		"borrowed threaded owner accepts a frame after backend clear failure");

	rts::render::ThreadedRenderMetrics beforeFailure, afterFailure;
	result |= Check(owner.Renderer().GetThreadedMetrics(&beforeFailure),
		"serial capture fixture observes owner metrics before the facade rejection");
	const rts::render::RenderResult failedFrameBegin = owner.Renderer().BeginFrame();
	rts::render::NativeW3DRecoveryTestAccess::RecordFrameFailure(
		&owner.Renderer(), rts::render::RENDER_RESULT_FAILED);
	const rts::render::RenderResult producerFailure =
		owner.ExecuteGameRenderCommand(endCommand);
	result |= Check(failedFrameBegin == rts::render::RENDER_RESULT_OK &&
		producerFailure == rts::render::RENDER_RESULT_FAILED &&
		!owner.Renderer().IsFrameOpen(),
		"borrowed threaded producer frame failure seals the packet");
	result |= Check(owner.Renderer().GetThreadedMetrics(&afterFailure) &&
		afterFailure.submittedFrames == beforeFailure.submittedFrames + 1 &&
		afterFailure.completedFrames == beforeFailure.completedFrames + 1 &&
		afterFailure.failedFrames == beforeFailure.failedFrames + 1,
		"facade rejection produces one failed owner completion");
	result |= Check(owner.Renderer().BeginFrame() == rts::render::RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(endCommand) == rts::render::RENDER_RESULT_OK,
		"borrowed threaded owner accepts a frame after producer failure");

	result |= Check(owner.Shutdown() == rts::render::RENDER_RESULT_OK,
		"borrowed threaded NativeW3D2 shutdown leaves backend ownership external");
	device->shutdown();
	delete device;
	return result;
}

int TestPrelatchedOpenFrameRecovery(HWND window, rts::render::RenderResult firstFailure)
{
	using namespace rts::render;
	int result = 0;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;
	NativeW3D2 owner;
	CountingResizeHook hook;
	const RenderResult initialize = owner.Initialize(window, descriptor);
	if (initialize == RENDER_RESULT_UNSUPPORTED) return 77;
	result |= Check(initialize == RENDER_RESULT_OK && owner.Renderer().IsThreaded(),
		"prelatched-failure recovery initializes the production threaded owner");
	if (initialize != RENDER_RESULT_OK) return result;
	owner.SetGameCleanupHook(&hook);

	TextureDescriptor texture;
	texture.width = texture.height = 64;
	texture.mipCount = texture.arrayCount = 1;
	texture.dimension = RENDER_TEXTURE_2D;
	RenderBackBufferInfo backBuffer;
	result |= Check(owner.GetGameRenderTargetInfo(&backBuffer) == RENDER_RESULT_OK,
		"prelatched-failure recovery reads the current backbuffer descriptor");
	texture.format = backBuffer.format;
	texture.binding = RENDER_TEXTURE_SHADER_RESOURCE;
	texture.usage = RENDER_USAGE_DEFAULT;
	GpuHandle gpuTexture;
	NativeW3DTextureHandle retainedTexture;
	NativeW3DSurfaceHandle oldSurface;
	result |= Check(owner.Resources().CreateTexture(texture, 0, 0, &gpuTexture) ==
		RENDER_RESULT_OK && owner.Resources().AcquireTexture(gpuTexture,
			&retainedTexture) == RENDER_RESULT_OK &&
		owner.Resources().AcquireTextureSurface(retainedTexture, 0, 0,
			&oldSurface) == RENDER_RESULT_OK,
		"prelatched-failure recovery retains GPU texture identity and old-epoch surface");
	NativeW3DGpuContentLease oldLease;
	const RenderResult contentBegin = owner.Renderer().BeginFrame();
	const RenderResult contentCopy = contentBegin == RENDER_RESULT_OK ?
		owner.Resources().CopyActiveColorTargetToTexture(gpuTexture, &oldLease) :
		RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult contentEnd = contentBegin == RENDER_RESULT_OK ?
		owner.Renderer().EndFrame(false) : RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult contentFinalize = contentEnd == RENDER_RESULT_OK ?
		owner.Renderer().FinalizeEndedFrame(false) : RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult contentDrain = contentFinalize == RENDER_RESULT_OK ?
		owner.Renderer().DrainThreaded() : RENDER_RESULT_INVALID_ARGUMENT;
	result |= Check(contentCopy == RENDER_RESULT_OK && oldLease.isValid() &&
		contentEnd == RENDER_RESULT_OK && contentFinalize == RENDER_RESULT_OK &&
		contentDrain == RENDER_RESULT_OK,
		"prelatched-failure recovery starts with an exact GPU-content lease");

	ThreadedRenderMetrics before;
	result |= Check(owner.Renderer().GetThreadedMetrics(&before) &&
		owner.Renderer().BeginFrame() == RENDER_RESULT_OK &&
		owner.Renderer().CurrentThreadedFrameSequence() != 0,
		"prelatched failure is recorded on a real open producer frame");
	RenderResult injected = RENDER_RESULT_OK;
	if (firstFailure == RENDER_RESULT_INVALID_ARGUMENT)
	{
		RenderTargetBinding invalid;
		invalid.useBackBufferColor = invalid.useBackBufferDepth = false;
		invalid.hasColor = true;
		invalid.color.resource = GpuHandle();
		injected = owner.Renderer().SetRenderTargetsExternal(invalid);
		// The production NativeW3D2 caller records a rejected target operation
		// through RecordGameFailure, which also latches the facade's first frame
		// error before cancellation. Model that real adapter step after verifying
		// the producer-side rejection above.
		if (injected != RENDER_RESULT_OK)
			owner.RecordGameFailure(injected);
	}
	else if (firstFailure == RENDER_RESULT_FAILED)
	{
		NativeW3DRecoveryTestAccess::RecordFrameFailure(&owner.Renderer(),
			firstFailure);
		injected = NativeW3DRecoveryTestAccess::GetFrameFailure(
			&owner.Renderer());
	}
	else
		injected = RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult latchedFailure =
		NativeW3DRecoveryTestAccess::GetFrameFailure(&owner.Renderer());
	result |= Check(injected == firstFailure && latchedFailure == firstFailure,
		"fixture injects and reads the requested first producer/facade failure");
	const NativeW3DSubmissionSequence cancelledSequence =
		owner.Renderer().CurrentThreadedFrameSequence();
	const NativeW3DSubmissionSequence previousSequence =
		owner.Renderer().LastThreadedSubmissionSequence();
	const RenderResult recover = owner.RecoverDevice();
	ThreadedRenderMetrics after;
	result |= Check(cancelledSequence != 0 && cancelledSequence != previousSequence &&
		recover == RENDER_RESULT_OK && owner.IsOperational() &&
		!owner.Renderer().IsFrameOpen() &&
		owner.Renderer().CurrentThreadedFrameSequence() == 0 &&
		owner.Renderer().LastThreadedSubmissionSequence() == cancelledSequence &&
		hook.releaseCalls == 1 && hook.reacquireCalls == 1,
		"recovery accepts only the exact sealed prelatched-failure sequence");
	result |= Check(owner.Renderer().GetThreadedMetrics(&after) &&
		after.submittedFrames == before.submittedFrames + 1 &&
		after.completedFrames == before.completedFrames + 1 &&
		after.failedFrames == before.failedFrames + 1,
		"recovery fences one failed cancellation packet before rebuilding");
	if (recover == RENDER_RESULT_OK)
	{
		NativeW3DGpuContentLease reacquiredLease = oldLease;
		const RenderResult leaseResult = owner.Resources().AcquireGpuContentLease(
			gpuTexture, &reacquiredLease);
		NativeW3DTextureDescription textureDescription;
		const RenderResult descriptionResult = owner.Resources().DescribeTexture(
			gpuTexture, &textureDescription);
		const unsigned int oldBackendEpoch = oldSurface.backendEpoch;
		const RenderResult oldSurfaceResult = owner.Resources().AcquireTextureSurface(
			retainedTexture, 0, 0, &oldSurface);
		NativeW3DTextureHandle currentTexture;
		const RenderResult currentTextureResult = owner.Resources().AcquireTexture(
			gpuTexture, &currentTexture);
		NativeW3DSurfaceHandle nextSurface;
		const RenderResult nextSurfaceResult = currentTextureResult == RENDER_RESULT_OK ?
			owner.Resources().AcquireTextureSurface(currentTexture, 0, 0,
				&nextSurface) : RENDER_RESULT_INVALID_ARGUMENT;
		result |= Check(leaseResult == RENDER_RESULT_INVALID_ARGUMENT &&
			!reacquiredLease.isValid() && descriptionResult == RENDER_RESULT_OK &&
			textureDescription.authority == NATIVE_W3D_CONTENT_INVALID &&
			oldSurfaceResult == RENDER_RESULT_INVALID_ARGUMENT &&
			!oldSurface.isValid() && nextSurfaceResult == RENDER_RESULT_OK &&
			nextSurface.isValid() && nextSurface.backendEpoch != oldBackendEpoch,
			"recovery invalidates the old GPU lease/surface and reacquires the new epoch");
		const RenderResult reset = owner.ResetGameRenderFrameResources(true);
		const RenderResult failedBoundary = owner.BeginGameDisplayIteration();
		const RenderResult healthyBoundary = owner.BeginGameDisplayIteration();
		result |= Check(reset == RENDER_RESULT_OK && failedBoundary == firstFailure &&
			healthyBoundary == RENDER_RESULT_OK && owner.IsOperational() &&
			hook.releaseCalls == 1 && hook.reacquireCalls == 1,
			"the exact first cancellation error is acknowledged once after recovery");
		GameRenderCommand begin = {};
		begin.type = GAME_RENDER_COMMAND_BEGIN_RENDER;
		begin.value0 = RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH;
		begin.float3 = begin.float4 = 1.0f;
		GameRenderCommand end = {};
		end.type = GAME_RENDER_COMMAND_END_RENDER;
		const RenderResult healthyBegin = owner.ExecuteGameRenderCommand(begin);
		const RenderResult healthyEnd = healthyBegin == RENDER_RESULT_OK ?
			owner.ExecuteGameRenderCommand(end) : RENDER_RESULT_INVALID_ARGUMENT;
		const RenderResult healthyDrain = healthyEnd == RENDER_RESULT_OK ?
			owner.Renderer().DrainThreaded() : RENDER_RESULT_INVALID_ARGUMENT;
		result |= Check(healthyBoundary == RENDER_RESULT_OK &&
			healthyBegin == RENDER_RESULT_OK && healthyEnd == RENDER_RESULT_OK &&
			healthyDrain == RENDER_RESULT_OK && owner.IsOperational(),
			"normal game commands render after prelatched-error recovery");
	}
	owner.SetGameCleanupHook(0);
	result |= Check(owner.Shutdown() == RENDER_RESULT_OK,
		"prelatched-error recovery releases the owner without a stranded frame");
	return result;
}

int TestRejectedStaleFacadeCancellation(HWND window)
{
	using namespace rts::render;
	int result = 0;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;
	NativeW3D2 owner;
	CountingResizeHook hook;
	const RenderResult initialize = owner.Initialize(window, descriptor);
	if (initialize == RENDER_RESULT_UNSUPPORTED) return 77;
	result |= Check(initialize == RENDER_RESULT_OK && owner.Renderer().IsThreaded(),
		"stale-facade cancellation initializes the production threaded owner");
	if (initialize != RENDER_RESULT_OK) return result;
	owner.SetGameCleanupHook(&hook);
	ThreadedRenderMetrics before;
	result |= Check(owner.Renderer().GetThreadedMetrics(&before),
		"stale-facade fixture snapshots queue state before rejection");
	const NativeW3DSubmissionSequence previousSequence =
		owner.Renderer().LastThreadedSubmissionSequence();
	NativeW3DRecoveryTestAccess::SetFacadeFrameOpen(&owner.Renderer(), true);
	const RenderResult rejected = owner.RecoverDevice();
	ThreadedRenderMetrics after;
	result |= Check(rejected == RENDER_RESULT_INVALID_ARGUMENT &&
		owner.Renderer().IsFrameOpen() &&
		owner.Renderer().CurrentThreadedFrameSequence() == 0 &&
		owner.Renderer().LastThreadedSubmissionSequence() == previousSequence &&
		owner.Renderer().GetThreadedMetrics(&after) &&
		after.submittedFrames == before.submittedFrames &&
		after.completedFrames == before.completedFrames &&
		hook.releaseCalls == 0 && hook.reacquireCalls == 0 && owner.IsOperational(),
		"an INVALID_ARGUMENT with no accepted producer sequence cannot authorize recovery");
	NativeW3DRecoveryTestAccess::SetFacadeFrameOpen(&owner.Renderer(), false);
	const RenderResult begin = owner.Renderer().BeginFrame();
	const RenderResult end = begin == RENDER_RESULT_OK ?
		owner.Renderer().EndFrame(false) : RENDER_RESULT_INVALID_ARGUMENT;
	const NativeW3DSubmissionSequence endedSequence =
		owner.Renderer().CurrentThreadedFrameSequence();
	const RenderResult recovered = owner.RecoverDevice();
	ThreadedRenderMetrics recoveredMetrics;
	const RenderResult failedBoundary = owner.BeginGameDisplayIteration();
	const RenderResult healthyBoundary = owner.BeginGameDisplayIteration();
	result |= Check(begin == RENDER_RESULT_OK && end == RENDER_RESULT_OK &&
		endedSequence != 0 && !owner.Renderer().IsFrameOpen() &&
		recovered == RENDER_RESULT_OK && owner.IsOperational() &&
		owner.Renderer().CurrentThreadedFrameSequence() == 0 &&
		owner.Renderer().LastThreadedSubmissionSequence() == endedSequence &&
		owner.Renderer().GetThreadedMetrics(&recoveredMetrics) &&
		recoveredMetrics.submittedFrames == before.submittedFrames + 1 &&
		recoveredMetrics.completedFrames == before.completedFrames + 1 &&
		recoveredMetrics.failedFrames == before.failedFrames + 1 &&
		failedBoundary == RENDER_RESULT_DEVICE_REMOVED &&
		healthyBoundary == RENDER_RESULT_OK && hook.releaseCalls == 1 &&
		hook.reacquireCalls == 1,
		"recovery cancels an ended producer sequence even when the facade flag is closed");
	GameRenderCommand gameBegin = {};
	gameBegin.type = GAME_RENDER_COMMAND_BEGIN_RENDER;
	gameBegin.value0 = RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH;
	gameBegin.float3 = gameBegin.float4 = 1.0f;
	GameRenderCommand gameEnd = {};
	gameEnd.type = GAME_RENDER_COMMAND_END_RENDER;
	const RenderResult healthyBegin = owner.ExecuteGameRenderCommand(gameBegin);
	const RenderResult healthyEnd = healthyBegin == RENDER_RESULT_OK ?
		owner.ExecuteGameRenderCommand(gameEnd) : RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult healthyDrain = healthyEnd == RENDER_RESULT_OK ?
		owner.Renderer().DrainThreaded() : RENDER_RESULT_INVALID_ARGUMENT;
	result |= Check(healthyBoundary == RENDER_RESULT_OK &&
		healthyBegin == RENDER_RESULT_OK && healthyEnd == RENDER_RESULT_OK &&
		healthyDrain == RENDER_RESULT_OK && owner.IsOperational(),
		"normal game rendering follows actual producer-sequence recovery");
	owner.SetGameCleanupHook(0);
	result |= Check(owner.Shutdown() == RENDER_RESULT_OK,
		"stale-facade cancellation fixture shuts down cleanly");
	return result;
}

int TestExplicitRecoveryWithOpenFrame(HWND window)
{
	using namespace rts::render;
	int result = 0;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = 64;
	descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;
	NativeW3D2 owner;
	CountingResizeHook hook;
	const RenderResult initialize = owner.Initialize(window, descriptor);
	if (initialize == RENDER_RESULT_UNSUPPORTED) return 77;
	result |= Check(initialize == RENDER_RESULT_OK,
		"explicit open-frame recovery initializes the actual native owner");
	if (initialize != RENDER_RESULT_OK) return result;
	owner.SetGameCleanupHook(&hook);
	result |= Check(owner.Renderer().IsThreaded(),
		"explicit open-frame recovery uses the production threaded backend");

	const NativeVertex vertices[3] = {
		{ -0.8f, -0.8f, 0.0f, 0xff0000ffU },
		{  0.0f,  0.8f, 0.0f, 0xff0000ffU },
		{  0.8f, -0.8f, 0.0f, 0xff0000ffU }
	};
	BufferDescriptor buffer;
	buffer.byteCount = sizeof(vertices);
	buffer.stride = sizeof(vertices[0]);
	buffer.binding = RENDER_BUFFER_VERTEX;
	buffer.usage = RENDER_USAGE_IMMUTABLE;
	GpuHandle staticBuffer;
	GpuHandle dynamicBuffer;
	result |= Check(owner.Resources().CreateBuffer(buffer, vertices,
		sizeof(vertices), &staticBuffer) == RENDER_RESULT_OK,
		"explicit recovery retains immutable CPU-backed bytes");
	buffer.usage = RENDER_USAGE_DYNAMIC;
	result |= Check(owner.Resources().CreateBuffer(buffer, vertices,
		sizeof(vertices), &dynamicBuffer) == RENDER_RESULT_OK,
		"explicit recovery creates authoritative dynamic bytes before cancellation");
	const unsigned int pixel = 0xffffffffU;
	TextureDescriptor texture;
	texture.width = texture.height = texture.mipCount = texture.arrayCount = 1;
	texture.dimension = RENDER_TEXTURE_2D;
	texture.format = RENDER_FORMAT_B8G8R8A8_UNORM;
	texture.binding = RENDER_TEXTURE_SHADER_RESOURCE;
	texture.usage = RENDER_USAGE_IMMUTABLE;
	TextureSubresourceData data;
	data.data = &pixel;
	data.rowPitch = sizeof(pixel);
	data.slicePitch = sizeof(pixel);
	GpuHandle textureResource;
	NativeW3DTextureHandle retainedTexture;
	NativeW3DSurfaceHandle oldSurface;
	result |= Check(owner.Resources().CreateTexture(texture, &data, 1,
		&textureResource) == RENDER_RESULT_OK &&
		owner.Resources().AcquireTexture(textureResource, &retainedTexture) ==
			RENDER_RESULT_OK &&
		owner.Resources().AcquireTextureSurface(retainedTexture, 0, 0,
			&oldSurface) == RENDER_RESULT_OK,
		"explicit recovery retains a typed surface from the old backend epoch");
	ThreadedRenderMetrics before;
	result |= Check(owner.Renderer().GetThreadedMetrics(&before) &&
		owner.Renderer().BeginFrame() == RENDER_RESULT_OK &&
		owner.Renderer().IsFrameOpen(),
		"explicit recovery starts with a real open producer frame");
	const RenderResult recover = owner.RecoverDevice();
	ThreadedRenderMetrics after;
	result |= Check(recover == RENDER_RESULT_OK && owner.IsOperational() &&
		!owner.Renderer().IsFrameOpen() && hook.releaseCalls == 1 &&
		hook.reacquireCalls == 1,
		"expected frame cancellation does not bypass lifecycle cleanup and recovery");
	result |= Check(owner.Renderer().GetThreadedMetrics(&after) &&
		after.submittedFrames == before.submittedFrames + 1 &&
		after.completedFrames == before.completedFrames + 1 &&
		after.failedFrames == before.failedFrames + 1,
		"recovery fences exactly one canceled frame before rebuilding the backend");
	if (recover == RENDER_RESULT_OK)
	{
		GpuHandle validated;
		result |= Check(owner.Resources().AcquireVertexBufferRange(staticBuffer,
			sizeof(vertices[0]), 0, 0, 3, &validated) == RENDER_RESULT_OK &&
			owner.Resources().AcquireVertexBufferRange(dynamicBuffer,
				sizeof(vertices[0]), 0, 0, 3, &validated) ==
				RENDER_RESULT_INVALID_ARGUMENT,
			"recovery restores immutable bytes but invalidates old dynamic authority");
		const unsigned int oldEpoch = oldSurface.backendEpoch;
		result |= Check(owner.Resources().AcquireTextureSurface(retainedTexture,
			0, 0, &oldSurface) == RENDER_RESULT_INVALID_ARGUMENT &&
			!oldSurface.isValid(),
			"recovery rejects and clears a cached old-backend surface");
		NativeW3DSurfaceHandle newSurface;
		result |= Check(owner.Resources().AcquireTexture(textureResource,
			&retainedTexture) == RENDER_RESULT_OK &&
			owner.Resources().AcquireTextureSurface(retainedTexture, 0, 0,
				&newSurface) == RENDER_RESULT_OK && newSurface.backendEpoch != oldEpoch,
			"recovery reacquires CPU-backed texture authority in the new backend epoch");
		// Service through the real next owner boundaries, not the renderer-only
		// shortcut: the retained cancellation must report once, without a second
		// cleanup/reacquire transaction after explicit recovery already completed.
		const RenderResult reset = owner.ResetGameRenderFrameResources(true);
		const RenderResult failedBoundary = owner.BeginGameDisplayIteration();
		const RenderResult healthyBoundary = owner.BeginGameDisplayIteration();
		result |= Check(reset == RENDER_RESULT_OK &&
			failedBoundary == RENDER_RESULT_DEVICE_REMOVED &&
			healthyBoundary == RENDER_RESULT_OK && owner.IsOperational() &&
			hook.releaseCalls == 1 && hook.reacquireCalls == 1,
			"next owner boundaries report cancellation once without repeating explicit recovery");
		GameRenderCommand begin = {};
		begin.type = GAME_RENDER_COMMAND_BEGIN_RENDER;
		begin.value0 = RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH;
		begin.float3 = begin.float4 = 1.0f;
		GameRenderCommand end = {};
		end.type = GAME_RENDER_COMMAND_END_RENDER;
		result |= Check(healthyBoundary == RENDER_RESULT_OK &&
			owner.ExecuteGameRenderCommand(begin) == RENDER_RESULT_OK &&
			owner.ExecuteGameRenderCommand(end) == RENDER_RESULT_OK &&
			owner.Renderer().DrainThreaded() == RENDER_RESULT_OK &&
			owner.ResetGameRenderFrameResources(true) == RENDER_RESULT_OK &&
			hook.releaseCalls == 1 && hook.reacquireCalls == 1,
			"normal commands complete the recovered frame with exactly one lifecycle transaction");
	}
	owner.SetGameCleanupHook(0);
	result |= Check(owner.Shutdown() == RENDER_RESULT_OK,
		"explicit open-frame recovery shuts down without a stranded frame reservation");

	// A successful cancellation must not hide an actual recovery callback failure.
	NativeW3D2 failingOwner;
	ThrowingCleanupHook failingHook;
	result |= Check(failingOwner.Initialize(window, descriptor) == RENDER_RESULT_OK,
		"open-frame reacquire failure fixture initializes");
	if (failingOwner.IsOperational())
	{
		failingOwner.SetGameCleanupHook(&failingHook);
		failingHook.owner = &failingOwner;
		failingHook.probeReentry = true;
		result |= Check(failingOwner.Renderer().BeginFrame() == RENDER_RESULT_OK &&
			failingOwner.RecoverDevice() == RENDER_RESULT_FAILED &&
			!failingOwner.IsOperational() && !failingOwner.Renderer().IsFrameOpen() &&
			failingHook.releaseCalls == 1 && failingHook.reacquireCalls == 1,
			"open-frame cancellation preserves real reacquire failure and fails closed");
		result |= Check(failingHook.releaseShutdownResult ==
			RENDER_RESULT_INVALID_ARGUMENT && failingHook.reacquireShutdownResult ==
			RENDER_RESULT_INVALID_ARGUMENT,
			"open-frame recovery retains lifecycle authority across cleanup callbacks");
		result |= Check(failingOwner.ResetGameRenderFrameResources(true) ==
			RENDER_RESULT_INVALID_ARGUMENT &&
			failingOwner.BeginGameDisplayIteration() == RENDER_RESULT_INVALID_ARGUMENT &&
			failingHook.releaseCalls == 1 && failingHook.reacquireCalls == 1,
			"later owner boundaries do not repeat the failed explicit reacquire attempt");
		failingOwner.SetGameCleanupHook(0);
		result |= Check(failingOwner.Shutdown() == RENDER_RESULT_OK,
			"failed open-frame recovery still releases owner resources");
	}
	const int failedRecovery = TestPrelatchedOpenFrameRecovery(window,
		RENDER_RESULT_FAILED);
	if (failedRecovery == 77) return result == 0 ? 77 : result;
	result |= failedRecovery;
	const int invalidArgumentRecovery = TestPrelatchedOpenFrameRecovery(window,
		RENDER_RESULT_INVALID_ARGUMENT);
	if (invalidArgumentRecovery == 77) return result == 0 ? 77 : result;
	result |= invalidArgumentRecovery;
	const int staleFacadeRecovery = TestRejectedStaleFacadeCancellation(window);
	if (staleFacadeRecovery == 77) return result == 0 ? 77 : result;
	result |= staleFacadeRecovery;
	return result;
}

int TestPublicFrameResetRecoversRemovedDevice(HWND window)
{
	using namespace rts::render;
	int result = 0;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = 64;
	descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;
	NativeW3D2 owner;
	result |= Check(owner.Initialize(window, descriptor) == RENDER_RESULT_OK,
		"public frame recovery fixture initializes");
	if (!owner.IsInitialized()) return result;
	result |= Check(owner.Renderer().IsThreaded(),
		"public frame recovery exercises asynchronous rendering");
	result |= Check(owner.Renderer().SetGamma(1.1f, 0.0f, 1.0f, false, true) ==
		RENDER_RESULT_OK, "public frame recovery enables the presentation pass");
	NativeDrawPacket sortedPacket;
	sortedPacket.vertexStride = sizeof(NativeVertex);
	sortedPacket.vertexLayout.stride = sizeof(NativeVertex);
	sortedPacket.vertexLayout.elementCount = 2;
	sortedPacket.vertexLayout.elements[0].semantic =
		RENDER_VERTEX_SEMANTIC_POSITION;
	sortedPacket.vertexLayout.elements[0].format = RENDER_VERTEX_DATA_FLOAT3;
	sortedPacket.vertexLayout.elements[1].semantic =
		RENDER_VERTEX_SEMANTIC_DIFFUSE;
	sortedPacket.vertexLayout.elements[1].format = RENDER_VERTEX_DATA_COLOR_BGRA8;
	sortedPacket.vertexLayout.elements[1].byteOffset = 12;
	sortedPacket.vertexCount = 3;
	sortedPacket.indexCount = 3;
	sortedPacket.indexed = true;
	const NativeVertex sortedVertices[3] = {
		{ -0.8f, -0.8f, 0.0f, 0xff0000ffU },
		{  0.0f,  0.8f, 0.0f, 0xff0000ffU },
		{  0.8f, -0.8f, 0.0f, 0xff0000ffU }
	};
	const unsigned short sortedIndices[3] = { 0, 1, 2 };
	LegacyLogicalState staleState;
	staleState.constants.world.values[0] =
		std::numeric_limits<float>::quiet_NaN();
	result |= Check(owner.QueueGameSortedTriangles(staleState, sortedPacket,
		sortedVertices, sizeof(sortedVertices), sortedIndices,
		sizeof(sortedIndices), 0) == RENDER_RESULT_OK &&
		owner.FlushGameSortedTriangles() == RENDER_RESULT_INVALID_ARGUMENT &&
		owner.FlushGameSortedTriangles() == RENDER_RESULT_INVALID_ARGUMENT,
		"failed sorted flush retains its copied packet before recovery");
	result |= Check(NativeW3DRecoveryTestAccess::ConfigureResourceFault(
		&owner.Renderer(), RENDER_RESOURCE_FAULT_PRESENTATION_PASS, 1,
		RENDER_RESULT_DEVICE_REMOVED) == RENDER_RESULT_OK,
		"public frame recovery arms device removal during presentation");
	result |= Check(BeginGameDisplayIteration() == RENDER_RESULT_OK,
		"public frame recovery enters the first display boundary");
	GameRenderCommand begin = {};
	begin.type = GAME_RENDER_COMMAND_BEGIN_RENDER;
	begin.value0 = RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH;
	begin.float3 = 1.0f;
	begin.float4 = 1.0f;
	GameRenderCommand end = {};
	end.type = GAME_RENDER_COMMAND_END_RENDER;
	end.value0 = 1;
	result |= Check(owner.ExecuteGameRenderCommand(begin) == RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(end) == RENDER_RESULT_OK,
		"public frame recovery admits the frame before asynchronous removal");
	(void)owner.Renderer().DrainThreaded();
	result |= Check(!owner.IsInitialized() && !owner.IsOperational(),
		"asynchronous removal is published before the next public frame entry");
	// WW3D::Begin_Render resets resources before BeginGameDisplayIteration.
	// Calling the concrete owner's display method first hides this regression.
	const RenderResult reset = ResetGameRenderFrameResources(true);
	result |= Check(reset == RENDER_RESULT_OK && owner.IsOperational(),
		"public frame resource reset reaches recovery while the device is removed");
	if (reset == RENDER_RESULT_OK)
	{
		// Completion is deferred until the public display boundary.  The caller
		// must not issue BEGIN_RENDER after that error; a later healthy boundary
		// is allowed to start the recovered frame.
		const RenderResult failedBoundary = BeginGameDisplayIteration();
		const RenderResult rejectedBegin = failedBoundary == RENDER_RESULT_OK ?
			owner.ExecuteGameRenderCommand(begin) : failedBoundary;
		result |= Check(failedBoundary == RENDER_RESULT_DEVICE_REMOVED &&
			rejectedBegin == RENDER_RESULT_DEVICE_REMOVED &&
			!owner.Renderer().IsFrameOpen(),
			"public boundary propagates deferred worker failure without opening another frame");
		const RenderResult healthyBoundary = BeginGameDisplayIteration();
		result |= Check(healthyBoundary == RENDER_RESULT_OK,
			"public display boundary clears the deferred failure for the following frame");
		result |= Check(owner.FlushGameSortedTriangles() == RENDER_RESULT_OK,
			"device recovery discards the stale sorted packet");
		result |= Check(healthyBoundary == RENDER_RESULT_OK &&
			owner.ExecuteGameRenderCommand(begin) == RENDER_RESULT_OK &&
			owner.ExecuteGameRenderCommand(end) == RENDER_RESULT_OK &&
			owner.Renderer().DrainThreaded() == RENDER_RESULT_OK,
			"public frame rendering resumes after device recovery");
	}
	result |= Check(owner.Shutdown() == RENDER_RESULT_OK,
		"public frame recovery fixture shuts down");
	return result;
}

int TestResizeRollback(HWND window)
{
	using namespace rts::render;
	int result = 0;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = 64;
	descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;
	GameRenderCommand resizeCommand = {};
	resizeCommand.type = GAME_RENDER_COMMAND_SET_RESOLUTION;
	resizeCommand.value0 = 80;
	resizeCommand.value1 = 72;
	resizeCommand.value2 = 1;
	const RenderResourceFaultPoint faults[] = {
		RENDER_RESOURCE_FAULT_RESIZE_TARGETS,
		RENDER_RESOURCE_FAULT_RESIZE_TARGETS_AND_ROLLBACK,
		RENDER_RESOURCE_FAULT_RESIZE_TARGETS,
		RENDER_RESOURCE_FAULT_RESIZE_RECOVERY_RETRY_TARGETS,
		RENDER_RESOURCE_FAULT_RESIZE_TARGETS_RECOVERY_FAILURE,
		RENDER_RESOURCE_FAULT_NONE
	};
	const RenderResult injectedResults[] = {
		RENDER_RESULT_OUT_OF_MEMORY,
		RENDER_RESULT_OUT_OF_MEMORY,
		RENDER_RESULT_DEVICE_REMOVED,
		RENDER_RESULT_OUT_OF_MEMORY,
		RENDER_RESULT_OUT_OF_MEMORY,
		RENDER_RESULT_OK
	};
	for (unsigned int scenario = 0; scenario < 6; ++scenario)
	{
		NativeW3D2 owner;
		CountingResizeHook hook;
		result |= Check(owner.Initialize(window, descriptor) == RENDER_RESULT_OK,
			"resize rollback fixture initializes native owner");
		if (!owner.IsOperational()) continue;
		owner.SetGameCleanupHook(&hook);
		GpuHandle retainedDynamicBuffer;
		GpuHandle retainedGpuTexture;
		NativeW3DGpuContentLease retainedGpuLease;
		if (scenario == 2 || scenario == 5)
		{
			const unsigned int vertices[3] = { 1U, 2U, 3U };
			BufferDescriptor bufferDescriptor;
			bufferDescriptor.byteCount = sizeof(vertices);
			bufferDescriptor.stride = sizeof(vertices[0]);
			bufferDescriptor.binding = RENDER_BUFFER_VERTEX;
			bufferDescriptor.usage = RENDER_USAGE_DYNAMIC;
			GpuHandle validated;
			result |= Check(owner.Resources().CreateBuffer(bufferDescriptor,
				vertices, sizeof(vertices), &retainedDynamicBuffer) ==
				RENDER_RESULT_OK &&
				owner.Resources().AcquireVertexBufferRange(retainedDynamicBuffer,
					sizeof(vertices[0]), 0, 0, 3, &validated) ==
					RENDER_RESULT_OK,
				"resize fixture retains an initialized dynamic buffer");
			TextureDescriptor textureDescriptor;
			textureDescriptor.width = 64;
			textureDescriptor.height = 64;
			textureDescriptor.mipCount = 1;
			textureDescriptor.arrayCount = 1;
			textureDescriptor.dimension = RENDER_TEXTURE_2D;
			textureDescriptor.format = RENDER_FORMAT_B8G8R8A8_UNORM;
			textureDescriptor.binding = RENDER_TEXTURE_SHADER_RESOURCE;
			textureDescriptor.usage = RENDER_USAGE_DEFAULT;
			result |= Check(owner.Resources().CreateTexture(textureDescriptor,
				0, 0, &retainedGpuTexture) == RENDER_RESULT_OK,
				"resize fixture creates a GPU-copy texture");
			const RenderResult beginResult = owner.Renderer().BeginFrame();
			const RenderResult copyResult = beginResult == RENDER_RESULT_OK ?
				owner.Resources().CopyActiveColorTargetToTexture(
					retainedGpuTexture, &retainedGpuLease) :
				RENDER_RESULT_INVALID_ARGUMENT;
			const RenderResult endResult = beginResult == RENDER_RESULT_OK ?
				owner.Renderer().EndFrame(false) :
				RENDER_RESULT_INVALID_ARGUMENT;
			const RenderResult fenceResult = endResult == RENDER_RESULT_OK ?
				owner.Renderer().FinalizeEndedFrame(false) :
				RENDER_RESULT_INVALID_ARGUMENT;
			result |= Check(copyResult == RENDER_RESULT_OK &&
				retainedGpuLease.isValid() && endResult == RENDER_RESULT_OK &&
				fenceResult == RENDER_RESULT_OK &&
				owner.Renderer().DrainThreaded() == RENDER_RESULT_OK,
				"resize fixture publishes GPU-authored texture content");
		}
		if (scenario == 3 || scenario == 4)
			result |= Check(NativeW3DRecoveryTestAccess::PopulateGpuOnlyTexture(
				&owner.Renderer()),
				"resize recovery fixture populates a shader-only texture on the GPU");
		if (scenario != 5)
			result |= Check(NativeW3DRecoveryTestAccess::ConfigureResourceFault(
				&owner.Renderer(), faults[scenario], 1,
				injectedResults[scenario]) == RENDER_RESULT_OK,
				"resize rollback fixture arms target failure");
		const RenderResult resizeResult =
			owner.ExecuteGameRenderCommand(resizeCommand);
		RenderBackBufferInfo info;
		if (scenario == 0)
		{
			result |= Check(resizeResult == RENDER_RESULT_OUT_OF_MEMORY &&
				hook.releaseCalls == 1 && hook.reacquireCalls == 1 &&
				owner.IsOperational() && owner.Renderer().GetBackBufferInfo(&info) ==
					RENDER_RESULT_OK && info.width == 64 && info.height == 64,
				"failed target creation restores old targets and title resources");
			GameRenderCommand begin = {};
			begin.type = GAME_RENDER_COMMAND_BEGIN_RENDER;
			begin.value0 = RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH;
			begin.float3 = 1.0f;
			begin.float4 = 1.0f;
			GameRenderCommand end = {};
			end.type = GAME_RENDER_COMMAND_END_RENDER;
			end.value0 = 1;
			GameRenderCommand retryOldSize = resizeCommand;
			retryOldSize.value0 = 64;
			retryOldSize.value1 = 64;
			result |= Check(owner.ExecuteGameRenderCommand(retryOldSize) ==
				RENDER_RESULT_OK && hook.releaseCalls == 2 &&
				hook.reacquireCalls == 2 && owner.IsOperational(),
				"retrying the old resolution leaves title resources operational");
			result |= Check(owner.Renderer().DrainThreaded() ==
				RENDER_RESULT_OUT_OF_MEMORY,
				"resize failure remains visible at the next threaded fence");
			const RenderResult beginResult = owner.ExecuteGameRenderCommand(begin);
			const RenderResult endResult = owner.ExecuteGameRenderCommand(end);
			const RenderResult drainResult = owner.Renderer().DrainThreaded();
			result |= Check(beginResult == RENDER_RESULT_OK &&
				endResult == RENDER_RESULT_OK && drainResult == RENDER_RESULT_OK,
				"old-size rendering and presentation continue after resize rollback");
		}
		else if (scenario == 2 || scenario == 5)
		{
			result |= Check(resizeResult == RENDER_RESULT_OK &&
				hook.releaseCalls == 1 && hook.reacquireCalls == 1 &&
				owner.IsOperational() && owner.Renderer().GetBackBufferInfo(&info) ==
					RENDER_RESULT_OK && info.width == 80 && info.height == 72,
				"removed-target recovery and ordinary resize publish new targets");
			GameRenderCommand begin = {};
			begin.type = GAME_RENDER_COMMAND_BEGIN_RENDER;
			begin.value0 = RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH;
			begin.float3 = 1.0f;
			begin.float4 = 1.0f;
			GameRenderCommand end = {};
			end.type = GAME_RENDER_COMMAND_END_RENDER;
			end.value0 = 1;
			result |= Check(owner.ExecuteGameRenderCommand(begin) ==
				RENDER_RESULT_OK && owner.ExecuteGameRenderCommand(end) ==
				RENDER_RESULT_OK && owner.Renderer().DrainThreaded() ==
				RENDER_RESULT_OK,
				"new-size rendering and presentation use valid recovered targets");
			NativeW3DBufferDescription bufferDescription;
			NativeW3DTextureDescription textureDescription;
			GpuHandle validated;
			NativeW3DGpuContentLease acquiredLease = retainedGpuLease;
			const RenderResult rangeResult =
				owner.Resources().AcquireVertexBufferRange(
					retainedDynamicBuffer, sizeof(unsigned int), 0, 0, 3,
					&validated);
			const RenderResult leaseResult =
				owner.Resources().AcquireGpuContentLease(retainedGpuTexture,
					&acquiredLease);
			result |= Check(owner.Resources().DescribeBuffer(retainedDynamicBuffer,
				&bufferDescription) == RENDER_RESULT_OK &&
				owner.Resources().DescribeTexture(retainedGpuTexture,
					&textureDescription) == RENDER_RESULT_OK &&
				(scenario == 2 ?
					(bufferDescription.authority == NATIVE_W3D_CONTENT_INVALID &&
						textureDescription.authority ==
						NATIVE_W3D_CONTENT_INVALID &&
						rangeResult == RENDER_RESULT_INVALID_ARGUMENT &&
						leaseResult == RENDER_RESULT_INVALID_ARGUMENT &&
						!acquiredLease.isValid()) :
					(bufferDescription.authority == NATIVE_W3D_CONTENT_CPU &&
						textureDescription.authority ==
						NATIVE_W3D_CONTENT_GPU_RENDER_TARGET &&
						rangeResult == RENDER_RESULT_OK &&
						leaseResult == RENDER_RESULT_OK &&
						acquiredLease.isValid())),
				"recovered resize invalidates old content; ordinary resize retains it");
		}
		else
		{
			result |= Check(resizeResult == injectedResults[scenario] &&
				hook.releaseCalls == 1 && hook.reacquireCalls == 0 &&
				!owner.IsOperational() && !owner.Renderer().IsInitialized(),
				"failed rollback or recovery retry terminates the native facade");
		}
		if (retainedDynamicBuffer.isValid() && owner.IsOperational())
			result |= Check(owner.Resources().Destroy(retainedDynamicBuffer),
				"resize fixture releases retained dynamic buffer");
		if (retainedGpuTexture.isValid() && owner.IsOperational())
			result |= Check(owner.Resources().Destroy(retainedGpuTexture),
				"resize fixture releases retained GPU texture");
		result |= Check(owner.Shutdown() == RENDER_RESULT_OK,
			"resize rollback fixture shuts down");
	}
	return result;
}

int TestResizeOwnerThread(HWND window)
{
	using namespace rts::render;
	int result = 0;
	IRenderDevice *device = CreateD3D11RenderDevice();
	result |= Check(device != 0, "resize owner fixture allocates D3D11 device");
	if (device == 0) return result;
	RenderDeviceParameters parameters;
	parameters.backend = RENDER_BACKEND_D3D11;
	parameters.window = window;
	parameters.width = 64;
	parameters.height = 64;
	parameters.enableVsync = false;
	parameters.allowSoftwareFallback = true;
	const RenderResult initialized = device->initialize(parameters);
	result |= Check(initialized == RENDER_RESULT_OK,
		"resize owner fixture initializes D3D11");
	if (initialized == RENDER_RESULT_OK)
	{
		ResizeRequest request = { device, RENDER_RESULT_OK };
		HANDLE worker = CreateThread(0, 0, ResizeFromWorker, &request, 0, 0);
		result |= Check(worker != 0, "resize owner fixture starts worker");
		if (worker != 0)
		{
			WaitForSingleObject(worker, INFINITE);
			CloseHandle(worker);
			RenderBackBufferInfo info;
			result |= Check(request.result == RENDER_RESULT_INVALID_ARGUMENT &&
				device->isOperational() &&
				device->getBackBufferInfo(&info) == RENDER_RESULT_OK &&
				info.width == 64 && info.height == 64 &&
				device->resize(80, 72) == RENDER_RESULT_OK,
				"off-owner resize is refused and owner resize remains usable");
		}
	}
	device->shutdown();
	delete device;
	return result;
}

int TestReacquireFailureFailClosed(HWND window)
{
	int result = 0;
	rts::render::NativeW3DRendererDescriptor descriptor;
	descriptor.width = 64;
	descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;
	rts::render::GameRenderCommand resizeCommand = {};
	resizeCommand.type = rts::render::GAME_RENDER_COMMAND_SET_RESOLUTION;
	resizeCommand.value0 = 64;
	resizeCommand.value1 = 64;
	resizeCommand.value2 = 1;

	NativeW3D2 resizeOwner;
	ThrowingCleanupHook resizeHook;
	result |= Check(resizeOwner.Initialize(window, descriptor) ==
		rts::render::RENDER_RESULT_OK,
		"resize failure fixture initializes the native owner");
	if (resizeOwner.IsInitialized())
	{
		resizeOwner.SetGameCleanupHook(&resizeHook);
		resizeHook.owner = &resizeOwner;
		resizeHook.probeReentry = true;
		const unsigned int resizeEpoch = resizeOwner.DisplayIterationEpoch();
		rts::render::RenderResult resizeResult =
			rts::render::RENDER_RESULT_INVALID_ARGUMENT;
		{
			rts::render::NativeGameRenderOwnerScope ownerScope;
			resizeResult = resizeOwner.ExecuteGameRenderCommand(resizeCommand);
		}
		result |= Check(resizeResult == rts::render::RENDER_RESULT_FAILED &&
			resizeHook.releaseCalls == 1 &&
			resizeHook.reacquireCalls == 1 && !resizeOwner.IsOperational() &&
			resizeHook.releaseShutdownResult ==
				rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			resizeHook.reacquireShutdownResult ==
				rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			resizeOwner.ActiveRenderTargetKind() ==
				rts::render::GAME_RENDER_TARGET_UNKNOWN &&
			rts::render::GetGameRenderClientNativeOwner() == &resizeOwner,
			"resize ReAcquire exception leaves the native owner published but unavailable");
		result |= Check(resizeOwner.BeginGameDisplayIteration() ==
			rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			rts::render::ResetGameRenderFrameResources(true) ==
				rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			resizeOwner.DisplayIterationEpoch() == resizeEpoch &&
			resizeOwner.SetGameViewport(rts::render::RenderViewport(
				0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f)) ==
				rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			resizeOwner.ExecuteGameRenderCommand(resizeCommand) ==
				rts::render::RENDER_RESULT_INVALID_ARGUMENT,
			"resize failure refuses display reset and all later rendering wrappers");
		result |= Check(resizeOwner.Shutdown() ==
			rts::render::RENDER_RESULT_OK,
			"resize failure fixture shuts down after fail-closed publication");
	}

	NativeW3D2 recoverOwner;
	ThrowingCleanupHook recoverHook;
	result |= Check(recoverOwner.Initialize(window, descriptor) ==
		rts::render::RENDER_RESULT_OK,
		"recovery failure fixture initializes the native owner");
	if (recoverOwner.IsInitialized())
	{
		recoverOwner.SetGameCleanupHook(&recoverHook);
		recoverHook.owner = &recoverOwner;
		recoverHook.probeReentry = true;
		const unsigned int recoverEpoch = recoverOwner.DisplayIterationEpoch();
		result |= Check(recoverOwner.RecoverDevice() ==
			rts::render::RENDER_RESULT_FAILED && recoverHook.releaseCalls == 1 &&
			recoverHook.reacquireCalls == 1 && !recoverOwner.IsOperational() &&
			recoverHook.releaseShutdownResult ==
				rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			recoverHook.reacquireShutdownResult ==
				rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			recoverOwner.ActiveRenderTargetKind() ==
				rts::render::GAME_RENDER_TARGET_UNKNOWN &&
			rts::render::GetGameRenderClientNativeOwner() == &recoverOwner,
			"device-recovery ReAcquire exception leaves the native owner unavailable");
		result |= Check(recoverOwner.BeginGameDisplayIteration() ==
			rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			rts::render::ResetGameRenderFrameResources(true) ==
				rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			recoverOwner.DisplayIterationEpoch() == recoverEpoch &&
			recoverOwner.SetGameViewport(rts::render::RenderViewport(
				0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f)) ==
				rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			recoverOwner.ExecuteGameRenderCommand(
			resizeCommand) == rts::render::RENDER_RESULT_INVALID_ARGUMENT,
			"recovery failure refuses display reset and all later rendering wrappers");
		result |= Check(recoverOwner.Shutdown() ==
			rts::render::RENDER_RESULT_OK,
			"recovery failure fixture shuts down after fail-closed publication");
	}
	return result;
}

int TestNativeHardwareZBias(NativeW3D2 *owner)
{
	int result = 0;
	if (owner == 0 || !owner->IsOperational())
		return Check(false, "Z-bias fixture has an operational native owner");

	// D3D8 positive ZBIAS brings coplanar geometry forward. D3D11 adds its
	// signed rasterizer bias to depth, so the native game seam must negate the
	// logical value for the game's LESS/LESSEQUAL depth convention. This tests
	// the existing unit scale, not equality with a particular D3D8 GPU's pixels.
	rts::render::ResetTrackedLegacyState();
	rts::render::SeedTrackedLegacyPipelineState();
	struct BiasCase
	{
		unsigned int logicalBias;
		int rasterizerBias;
	};
	const BiasCase cases[] = {
		{ 0U, 0 }, { 1U, -1 }, { 8U, -8 }, { 16U, -16 },
		{ static_cast<unsigned int>(INT_MAX), -INT_MAX }
	};
	rts::render::LegacyLogicalState state;
	for (unsigned int index = 0; index != sizeof(cases) / sizeof(cases[0]); ++index)
	{
		result |= Check(owner->SetGameRenderState(
			rts::render::GAME_RENDER_STATE_Z_BIAS, cases[index].logicalBias) ==
			rts::render::RENDER_RESULT_OK &&
			rts::render::GetTrackedLegacyLogicalState(&state) &&
			state.pipeline.rasterizer.depthBias == cases[index].rasterizerBias,
			"native positive logical Z-bias maps toward the viewer without signed overflow");
	}
	result |= Check(owner->SupportsZBias(),
		"native hardware bias suppresses the title's extra physical decal offset");

	result |= Check(owner->SetGameRenderState(
		rts::render::GAME_RENDER_STATE_Z_BIAS, 16U) ==
		rts::render::RENDER_RESULT_OK,
		"Z-bias boundary fixture restores a normal prior value");
	const unsigned int invalidValues[] = {
		static_cast<unsigned int>(INT_MAX) + 1U, UINT_MAX
	};
	for (unsigned int index = 0; index != sizeof(invalidValues) / sizeof(invalidValues[0]); ++index)
	{
		result |= Check(owner->SetGameRenderState(
			rts::render::GAME_RENDER_STATE_Z_BIAS, invalidValues[index]) ==
			rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			rts::render::GetTrackedLegacyLogicalState(&state) &&
			state.pipeline.rasterizer.depthBias == -16,
			"out-of-range logical Z-bias preserves the prior signed rasterizer bias");
	}
	result |= Check(owner->SetGameRenderState(
		rts::render::GAME_RENDER_STATE_Z_BIAS, 0U) ==
		rts::render::RENDER_RESULT_OK &&
		rts::render::GetTrackedLegacyLogicalState(&state) &&
		state.pipeline.rasterizer.depthBias == 0,
		"clearing native logical Z-bias restores unbiased rasterization");
	return result;
}

bool HasUnmodifiedCameraProjection(const rts::render::LegacyLogicalState &state)
{
	// Hand-written perspective fixture: near=1, far=3, unit X/Y scale.
	const float expected[16] = {
		1.0f, 0.0f, 0.0f, 0.0f,
		0.0f, 1.0f, 0.0f, 0.0f,
		0.0f, 0.0f, -1.5f, -1.0f,
		0.0f, 0.0f, -1.5f, 0.0f
	};
	for (unsigned int index = 0; index != 16; ++index)
		if (state.constants.projection.values[index] != expected[index])
			return false;
	return true;
}

int TestNativeCameraBiasSequences(NativeW3D2 *owner)
{
	int result = 0;
	if (owner == 0 || !owner->IsOperational())
		return Check(false, "camera bias fixture has an operational native owner");
	// Snapshots publish a viewport to the real threaded context. That command
	// belongs to an open frame, just as it does in the title's render loop.
	result |= Check(owner->BeginGameDisplayIteration() ==
		rts::render::RENDER_RESULT_OK && owner->Renderer().BeginFrame() ==
		rts::render::RENDER_RESULT_OK,
		"camera bias fixture begins a real native frame");
	if (result != 0)
		return result;
	rts::render::ResetTrackedLegacyState();
	rts::render::SeedTrackedLegacyPipelineState();
	rts::render::GameCameraSnapshot snapshot;
	snapshot.projection.values[10] = -1.5f;
	snapshot.projection.values[11] = -1.0f;
	snapshot.projection.values[14] = -1.5f;
	snapshot.projection.values[15] = 0.0f;
	snapshot.viewport = rts::render::RenderViewport(
		0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f);
	snapshot.zNear = 1.0f;
	snapshot.zFar = 3.0f;

	for (unsigned int title = 0; title != 2; ++title)
	{
		// Exercise each title's real native command sequence: Generals applies
		// a plain projection; Zero Hour uses the bias-aware projection command.
		// Both subsequently publish the same raw camera snapshot for meshes.
		rts::render::GameRenderCommand command = {};
		command.type = title == 0 ?
			rts::render::GAME_RENDER_COMMAND_SET_TRANSFORM :
			rts::render::GAME_RENDER_COMMAND_SET_PROJECTION_WITH_Z_BIAS;
		command.value0 = rts::render::LEGACY_TRANSFORM_PROJECTION;
		command.input = &snapshot.projection;
		command.inputBytes = sizeof(snapshot.projection);
		command.float0 = snapshot.zNear;
		command.float1 = snapshot.zFar;
		result |= Check(owner->SetGameRenderState(
			rts::render::GAME_RENDER_STATE_Z_BIAS, 8U) ==
			rts::render::RENDER_RESULT_OK,
			"camera fixture enables the game's decal bias");
		rts::render::LegacyLogicalState state;
		result |= Check(owner->ExecuteGameRenderCommand(command) ==
			rts::render::RENDER_RESULT_OK &&
			rts::render::GetTrackedLegacyLogicalState(&state) &&
			HasUnmodifiedCameraProjection(state),
			title == 0 ? "Generals camera leaves bias exclusively in the rasterizer" :
			"Zero Hour camera does not also fold hardware bias into its projection");
		for (unsigned int repeat = 0; repeat != 3; ++repeat)
		{
			result |= Check(owner->SetGameRenderCameraSnapshot(snapshot) ==
				rts::render::RENDER_RESULT_OK &&
				rts::render::GetTrackedLegacyLogicalState(&state) &&
				HasUnmodifiedCameraProjection(state) &&
				state.pipeline.rasterizer.depthBias == -8,
				"repeated title camera snapshots preserve hardware bias without accumulating projection bias");
		}
		result |= Check(owner->SetGameRenderState(
			rts::render::GAME_RENDER_STATE_Z_BIAS, 16U) ==
			rts::render::RENDER_RESULT_OK &&
			owner->ExecuteGameRenderCommand(command) ==
			rts::render::RENDER_RESULT_OK &&
			rts::render::GetTrackedLegacyLogicalState(&state) &&
			HasUnmodifiedCameraProjection(state) &&
			state.pipeline.rasterizer.depthBias == -16,
			"changing bias and reapplying either title camera does not alter projection");
		command.float0 = command.float1 = 2.0f;
		result |= Check(owner->ExecuteGameRenderCommand(command) ==
			rts::render::RENDER_RESULT_OK &&
			rts::render::GetTrackedLegacyLogicalState(&state) &&
			HasUnmodifiedCameraProjection(state),
			"equal clip planes do not introduce a projection fallback or division");
		result |= Check(owner->SetGameRenderState(
			rts::render::GAME_RENDER_STATE_Z_BIAS, 0U) ==
			rts::render::RENDER_RESULT_OK &&
			owner->SetGameRenderCameraSnapshot(snapshot) ==
			rts::render::RENDER_RESULT_OK &&
			rts::render::GetTrackedLegacyLogicalState(&state) &&
			HasUnmodifiedCameraProjection(state) &&
			state.pipeline.rasterizer.depthBias == 0,
			"ending either title's biased pass restores the unmodified camera and zero bias");
	}
	const rts::render::RenderResult endResult = owner->Renderer().EndFrame(false);
	const rts::render::RenderResult finalizeResult = endResult ==
		rts::render::RENDER_RESULT_OK ? owner->Renderer().FinalizeEndedFrame(false) :
		endResult;
	const rts::render::RenderResult drainResult = owner->Renderer().DrainThreaded();
	result |= Check(endResult == rts::render::RENDER_RESULT_OK &&
		finalizeResult == rts::render::RENDER_RESULT_OK &&
		drainResult == rts::render::RENDER_RESULT_OK,
		"camera bias fixture completes its native frame without presentation");
	return result;
}

int TestOwnedLogicalStateCapture()
{
	using namespace rts::render;
	int result = 0;
	ResetTrackedLegacyState();
	bool valid = true;
	const LegacyLogicalState unseeded = CaptureTrackedLegacyLogicalState(valid);
	LegacyLogicalState prior;
	result |= Check(!valid && !HasTrackedLegacyPipelineState() &&
		!GetTrackedLegacyLogicalState(&prior) && unseeded.texturePresenceMask == 0,
		"owned capture reports reset validity without seeding or changing the old getter");
	LegacyPipelineState pipeline;
	pipeline.textureFactor = 0x12345678U;
	pipeline.rasterizer.depthBias = -7;
	pipeline.textureStages[LEGACY_TEXTURE_STAGE_COUNT - 1].projectedCoordinates = true;
	pipeline.textureStages[LEGACY_TEXTURE_STAGE_COUNT - 1].bumpEnvironmentLuminanceOffset = 19;
	TrackLegacyPipelineState(pipeline);
	RenderMatrix4 transform;
	for (unsigned int element = 0; element != 16; ++element)
		transform.values[element] = static_cast<float>(element + 1);
	const float constants[4] = { 23, 29, 31, 37 };
	result |= Check(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, transform.values) &&
		TrackLegacyTransform(LEGACY_TRANSFORM_TEXTURE7, transform.values) &&
		TrackLegacyVertexShaderConstants(LEGACY_VERTEX_CONSTANT_COUNT - 1, constants, 1) &&
		TrackLegacyPixelShaderConstants(LEGACY_PIXEL_CONSTANT_COUNT - 1, constants, 1) &&
		TrackLegacyTexturePresence(LEGACY_TEXTURE_STAGE_COUNT - 1, true) &&
		GetTrackedLegacyLogicalState(&prior),
		"owned capture fixture publishes pipeline, transforms, final constants and texture presence");
	MarkLegacyStatePublicationFailure();
	const LegacyLogicalState captured = CaptureTrackedLegacyLogicalState(valid);
	result |= Check(valid && HasLegacyStatePublicationFailure() &&
		BuildLegacyShaderKey(captured.pipeline, 0, captured.texturePresenceMask) ==
			BuildLegacyShaderKey(prior.pipeline, 0, prior.texturePresenceMask) &&
		captured.pipeline.textureFactor == prior.pipeline.textureFactor &&
		captured.pipeline.rasterizer.depthBias == prior.pipeline.rasterizer.depthBias &&
		captured.pipeline.textureStages[LEGACY_TEXTURE_STAGE_COUNT - 1].bumpEnvironmentLuminanceOffset == 19 &&
		std::memcmp(captured.constants.world.values, prior.constants.world.values, sizeof(transform.values)) == 0 &&
		std::memcmp(captured.constants.textureTransforms[LEGACY_TEXTURE_STAGE_COUNT - 1].values,
			prior.constants.textureTransforms[LEGACY_TEXTURE_STAGE_COUNT - 1].values, sizeof(transform.values)) == 0 &&
		std::memcmp(captured.constants.vertexShaderConstants, prior.constants.vertexShaderConstants,
			sizeof(prior.constants.vertexShaderConstants)) == 0 &&
		std::memcmp(captured.constants.pixelShaderConstants, prior.constants.pixelShaderConstants,
			sizeof(prior.constants.pixelShaderConstants)) == 0,
		"owned capture matches the existing getter and does not clear the separate failure latch");
	pipeline.textureFactor = 0;
	TrackLegacyPipelineState(pipeline);
	transform.setIdentity();
	TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, transform.values);
	ResetTrackedLegacyState();
	bool resetValid = true;
	const LegacyLogicalState reset = CaptureTrackedLegacyLogicalState(resetValid);
	result |= Check(!resetValid && !HasTrackedLegacyPipelineState() &&
		valid && captured.pipeline.textureFactor == 0x12345678U &&
		captured.pipeline.rasterizer.depthBias == -7 &&
		captured.pipeline.textureStages[LEGACY_TEXTURE_STAGE_COUNT - 1].projectedCoordinates &&
		captured.texturePresenceMask == (1U << (LEGACY_TEXTURE_STAGE_COUNT - 1)) &&
		std::memcmp(captured.constants.world.values, prior.constants.world.values, sizeof(transform.values)) == 0 &&
		std::memcmp(captured.constants.vertexShaderConstants, prior.constants.vertexShaderConstants,
			sizeof(prior.constants.vertexShaderConstants)) == 0 &&
		reset.texturePresenceMask == 0,
		"captured value and its validity remain independent after tracked mutation and reset");
	SeedTrackedLegacyPipelineState();
	TrackLegacyShaderBits(0xffffffffU);
	bool invalidValid = true;
	const LegacyLogicalState invalid = CaptureTrackedLegacyLogicalState(invalidValid);
	result |= Check(!invalidValid && !HasTrackedLegacyPipelineState() &&
		!GetTrackedLegacyLogicalState(&prior) && invalid.texturePresenceMask == 0,
		"owned capture retains invalid-shader rejection semantics");
	ResetTrackedLegacyState();
	return result;
}

int TestMaterialPublication(NativeW3D2 *owner)
{
	using namespace rts::render;
	int result = 0;
	ResetTrackedLegacyState();
	const unsigned int last = LEGACY_TEXTURE_STAGE_COUNT - 1U;
	LegacyPipelineState live;
	live.textureFactor = 0x12345678U;
	live.textureStages[0].cameraSpaceNormal = true;
	live.textureStages[last].cameraSpacePosition = true;
	live.textureStages[last].cameraSpaceReflectionVector = true;
	live.textureStages[last].textureTransformEnable = true;
	live.textureStages[last].textureTransformCount = 3U;
	live.textureStages[last].projectedCoordinates = true;
	live.textureStages[last].colorOperation = RENDER_TEXTURE_OP_ADD;
	live.textureStages[last].sampler.addressU = RENDER_TEXTURE_ADDRESS_BORDER;
	TrackLegacyPipelineState(live);
	RenderMatrix4 view;
	view.values[12] = 23.0f;
	TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, view.values);
	TrackLegacyTexturePresence(last, true);
	LegacyVertexMaterialState material;
	material.textureStageResetMask = 1U << last;
	material.textureCoordinateIndex[last] = 1U;
	material.lightingEnable = true;
	material.material.diffuse.x = 0.25f;
	material.ambientMaterialSource = RENDER_MATERIAL_SOURCE_COLOR1;
	material.emissiveMaterialSource = RENDER_MATERIAL_SOURCE_COLOR2;
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_SET_MATERIAL;
	command.input = &material;
	command.inputBytes = sizeof(material);
	LegacyLogicalState state;
	result |= Check(owner->ExecuteGameRenderCommand(command) == RENDER_RESULT_OK &&
		GetTrackedLegacyLogicalState(&state) &&
		state.pipeline.textureFactor == live.textureFactor &&
		state.pipeline.textureStages[0].cameraSpaceNormal &&
		!state.pipeline.textureStages[last].cameraSpacePosition &&
		!state.pipeline.textureStages[last].cameraSpaceReflectionVector &&
		!state.pipeline.textureStages[last].textureTransformEnable &&
		!state.pipeline.textureStages[last].projectedCoordinates &&
		state.pipeline.textureStages[last].textureTransformCount == 0 &&
		state.pipeline.textureStages[last].textureCoordinateIndex == 1U &&
		state.pipeline.textureStages[last].sampler.addressU == RENDER_TEXTURE_ADDRESS_BORDER &&
		state.pipeline.textureStages[last].colorOperation == RENDER_TEXTURE_OP_ADD &&
		state.pipeline.ambientMaterialSource == RENDER_MATERIAL_SOURCE_COLOR1 &&
		state.pipeline.emissiveMaterialSource == RENDER_MATERIAL_SOURCE_COLOR2 &&
		state.pipeline.lightingEnable && state.constants.material.diffuse.x == 0.25f,
		"material changes only its mapped fields and the selected coordinate generator");

	TrackLegacyShaderBits(0xffffffffU);
	MarkLegacyStatePublicationFailure();
	LegacyPipelineState defaults;
	result |= Check(!HasTrackedLegacyPipelineState() &&
		owner->ExecuteGameRenderCommand(command) == RENDER_RESULT_OK &&
		GetTrackedLegacyLogicalState(&state) &&
		state.pipeline.textureFactor == defaults.textureFactor &&
		!state.pipeline.textureStages[0].cameraSpaceNormal &&
		state.pipeline.textureStages[last].sampler.addressU == defaults.textureStages[last].sampler.addressU &&
		state.pipeline.textureStages[last].colorOperation == defaults.textureStages[last].colorOperation &&
		state.pipeline.textureStages[last].textureCoordinateIndex == 1U &&
		state.constants.view.values[12] == 23.0f && state.texturePresenceMask == (1U << last) &&
		state.constants.material.diffuse.x == 0.25f && HasLegacyStatePublicationFailure(),
		"material seeds invalid pipeline without erasing constants, texture presence or failure");
	ResetLegacyStatePublicationFailure();
	material.material.diffuse.x = 0.75f;
	material.lightingEnable = false;
	material.textureCoordinateIndex[last] = LEGACY_TEXTURE_STAGE_COUNT;
	result |= Check(owner->ExecuteGameRenderCommand(command) == RENDER_RESULT_INVALID_ARGUMENT &&
		GetTrackedLegacyLogicalState(&state) && state.pipeline.lightingEnable &&
		state.constants.material.diffuse.x == 0.25f &&
		state.pipeline.textureStages[last].textureCoordinateIndex == 1U,
		"invalid final coordinate rejects the whole material before publication");
	result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK,
		"begin clean iteration after rejected material");
	ResetTrackedLegacyState();
	return result;
}

int TestLightEnvironmentCommand(NativeW3D2 *owner)
{
	using namespace rts::render;
	int result = 0;
	ResetTrackedLegacyState();
	LegacyLightState lights[LEGACY_LIGHT_COUNT];
	for (unsigned int i = 0; i < LEGACY_LIGHT_COUNT; ++i)
	{
		lights[i].enabled = true;
		lights[i].diffuse.x = static_cast<float>(i + 1);
	}
	lights[0].specular.x = 1.0f;
	lights[0].direction.z = -1.0f;
	lights[1].type = RENDER_LIGHT_POINT;
	lights[1].position.y = 13.0f;
	lights[1].attenuation2 = 0.125f;
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_SET_LIGHT_ENVIRONMENT;
	command.float0 = 0.25f;
	command.float1 = 0.5f;
	command.float2 = 0.75f;
	command.float3 = 1.0f;
	command.input = lights;
	command.inputBytes = sizeof(lights);
	result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK &&
		owner->ExecuteGameRenderCommand(command) == RENDER_RESULT_OK &&
		!HasTrackedLegacyPipelineState(),
		"an environment updates constants without seeding a pipeline");
	SeedTrackedLegacyPipelineState();
	LegacyLogicalState state;
	for (unsigned int i = 0; i < LEGACY_LIGHT_COUNT; ++i)
		lights[i] = LegacyLightState();
	result |= Check(GetTrackedLegacyLogicalState(&state) &&
		state.constants.globalAmbient.x == 0.25f && state.constants.globalAmbient.y == 0.5f &&
		state.constants.globalAmbient.z == 0.75f && state.constants.globalAmbient.w == 1.0f &&
		state.constants.lights[0].specular.x == 1.0f && state.constants.lights[0].direction.z == -1.0f &&
		state.constants.lights[1].type == RENDER_LIGHT_POINT &&
		state.constants.lights[1].position.y == 13.0f && state.constants.lights[1].attenuation2 == 0.125f,
		"ambient, directional and point lights survive caller storage reuse");
	for (unsigned int i = 0; i < LEGACY_LIGHT_COUNT; ++i)
		result |= Check(state.constants.lights[i].enabled &&
			state.constants.lights[i].diffuse.x == static_cast<float>(i + 1),
			"environment retains every slot in order");

	command.float0 = 0.0f;
	for (unsigned int i = 0; i < 5; ++i)
	{
		GameRenderCommand bad = command;
		if (i == 0) bad.input = 0;
		else if (i == 1) --bad.inputBytes;
		else if (i == 2) ++bad.inputBytes;
		else if (i == 3) bad.float3 = std::numeric_limits<float>::quiet_NaN();
		else bad.resource1.index = 1;
		result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK &&
			owner->ExecuteGameRenderCommand(bad) == RENDER_RESULT_INVALID_ARGUMENT &&
			GetTrackedLegacyLogicalState(&state) && state.constants.globalAmbient.x == 0.25f &&
			state.constants.lights[0].enabled && state.constants.lights[LEGACY_LIGHT_COUNT - 1].enabled,
			"invalid envelopes leave ambient and all light slots untouched");
	}
	result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK &&
		owner->ExecuteGameRenderCommand(command) == RENDER_RESULT_OK &&
		GetTrackedLegacyLogicalState(&state) && state.constants.globalAmbient.x == 0.0f,
		"empty environment publishes its new ambient");
	for (unsigned int i = 0; i < LEGACY_LIGHT_COUNT; ++i)
		result |= Check(!state.constants.lights[i].enabled &&
			state.constants.lights[i].diffuse.x == 0.0f,
			"empty environment clears previously enabled lights");
#ifdef _WIN64
	const RenderFloat4 ambient(0.25f, 0.5f, 0.75f, 1.0f);
	lights[1].enabled = true;
	lights[1].type = RENDER_LIGHT_POINT;
	lights[1].position.y = 13.0f;
	lights[1].attenuation2 = 0.125f;
	result |= Check(owner->SetGameLightEnvironmentSnapshot(ambient, lights) == RENDER_RESULT_OK,
		"typed environment accepts a complete array");
	lights[1] = LegacyLightState();
	RenderResult foreign = RENDER_RESULT_OK;
	std::thread foreignCaller([&]() {
		foreign = owner->SetGameLightEnvironmentSnapshot(RenderFloat4(), lights);
	});
	foreignCaller.join();
	result |= Check(foreign == RENDER_RESULT_INVALID_ARGUMENT &&
		GetTrackedLegacyLogicalState(&state) && state.constants.globalAmbient.y == 0.5f &&
		state.constants.lights[1].enabled && state.constants.lights[1].position.y == 13.0f &&
		state.constants.lights[1].attenuation2 == 0.125f,
		"typed environment owns values and rejects a foreign thread without publication");
	RenderFloat4 invalid = ambient;
	invalid.z = std::numeric_limits<float>::quiet_NaN();
	result |= Check(owner->SetGameLightEnvironmentSnapshot(invalid, lights) == RENDER_RESULT_INVALID_ARGUMENT &&
		GetTrackedLegacyLogicalState(&state) && state.constants.globalAmbient.z == 0.75f &&
		state.constants.lights[1].enabled,
		"invalid typed ambient changes no light slot");
	result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK &&
		owner->SetGameLightEnvironmentSnapshot(RenderFloat4(), lights) == RENDER_RESULT_OK &&
		GetTrackedLegacyLogicalState(&state) && !state.constants.lights[1].enabled,
		"typed empty environment clears an old point light");
#endif
	ResetTrackedLegacyState();
	return result;
}

int TestNativeShaderPublication(NativeW3D2 *owner)
{
	using namespace rts::render;
	int result = 0;
	ResetTrackedLegacyState();
	LegacyPipelineState scene;
	scene.blend.blendEnable = true;
	scene.blend.sourceColor = RENDER_BLEND_SOURCE_ALPHA;
	scene.blend.destinationColor = RENDER_BLEND_INVERSE_SOURCE_ALPHA;
	scene.blend.sourceAlpha = RENDER_BLEND_DESTINATION_ALPHA;
	scene.blend.destinationAlpha = RENDER_BLEND_INVERSE_DESTINATION_ALPHA;
	scene.blend.colorOperation = RENDER_BLEND_SUBTRACT;
	scene.blend.colorWriteMask = 5;
	scene.alphaTestEnable = true;
	scene.alphaFunction = RENDER_COMPARE_NOT_EQUAL;
	scene.alphaReference = 37;
	scene.rasterizer.depthBias = 9;
	scene.rasterizer.cullMode = RENDER_CULL_FRONT;
	scene.depthStencil.stencilReference = 12;
	scene.lightingEnable = true;
	scene.textureFactor = 0x12345678U;
	for (unsigned int i = 0; i < LEGACY_TEXTURE_STAGE_COUNT; ++i)
	{
		LegacyTextureStageState &s = scene.textureStages[i];
		s.colorOperation = s.alphaOperation = RENDER_TEXTURE_OP_ADD;
		s.colorArgument0 = s.alphaArgument0 = RENDER_TEXTURE_ARG_SPECULAR;
		s.colorArgument1 = s.alphaArgument1 = RENDER_TEXTURE_ARG_TEMP;
		s.colorArgument2 = s.alphaArgument2 = RENDER_TEXTURE_ARG_TEXTURE_FACTOR;
		s.colorArgument0Complement = s.alphaArgument0Complement = true;
		s.colorArgument0AlphaReplicate = s.alphaArgument0AlphaReplicate = true;
		s.colorArgument1Complement = s.alphaArgument1Complement = true;
		s.colorArgument1AlphaReplicate = s.alphaArgument1AlphaReplicate = true;
		s.colorArgument2Complement = s.alphaArgument2Complement = true;
		s.colorArgument2AlphaReplicate = s.alphaArgument2AlphaReplicate = true;
		s.resultArgument = RENDER_TEXTURE_ARG_TEMP;
		s.textureTransformEnable = s.cameraSpacePosition = true;
		s.textureCoordinateIndex = 7 - i;
		s.sampler.addressU = RENDER_TEXTURE_ADDRESS_CLAMP;
		s.bumpEnvironmentMatrix01 = 3.0f;
	}
	for (int seeded = 0; seeded < 2; ++seeded)
	{
		TrackLegacyPipelineState(scene);
		if (!seeded) TrackLegacyShaderBits(0xffffffffU);
		bool valid = false;
		LegacyPipelineState expected = scene;
		expected.rasterizer.frontCounterClockwise = seeded != 0;
		result |= Check(owner->SetGameShaderCullInverted(false) == RENDER_RESULT_OK &&
			rigid_instancing_detail::Equal(CaptureTrackedLegacyLogicalState(valid).pipeline, expected) &&
			valid == (seeded != 0), "cull inversion writes only the winding of a valid pipeline");
		result |= Check(owner->ApplyGameShaderBits(0xffffffffU) == RENDER_RESULT_INVALID_ARGUMENT &&
			rigid_instancing_detail::Equal(CaptureTrackedLegacyLogicalState(valid).pipeline, expected) &&
			valid == (seeded != 0), "invalid native shader preserves stored fields and validity");
		result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK,
			"clear rejected native shader iteration");

		const unsigned int opaque = (1U << 14) | (1U << 4) | 2U;
		expected.shaderBits = opaque;
		expected.rasterizer.frontCounterClockwise = true;
		expected.rasterizer.cullMode = RENDER_CULL_NONE;
		expected.depthStencil.depthFunction = RENDER_COMPARE_EQUAL;
		expected.depthStencil.depthWrite = false;
		expected.blend.blendEnable = expected.alphaTestEnable = false;
		for (unsigned int i = 0; i < 2; ++i)
		{
			LegacyTextureStageState &s = expected.textureStages[i];
			s.colorOperation = s.alphaOperation = RENDER_TEXTURE_OP_DISABLE;
			s.colorArgument1 = s.alphaArgument1 = RENDER_TEXTURE_ARG_TEXTURE;
			s.colorArgument2 = s.alphaArgument2 = i ? RENDER_TEXTURE_ARG_DIFFUSE : RENDER_TEXTURE_ARG_CURRENT;
			s.colorArgument1Complement = s.alphaArgument1Complement = false;
			s.colorArgument1AlphaReplicate = s.alphaArgument1AlphaReplicate = false;
			s.colorArgument2Complement = s.alphaArgument2Complement = false;
			s.colorArgument2AlphaReplicate = s.alphaArgument2AlphaReplicate = false;
		}
		LegacyPipelineState actual;
		result |= Check(owner->ApplyGameShaderBits(opaque) == RENDER_RESULT_OK &&
			GetTrackedLegacyPipelineState(&actual) && rigid_instancing_detail::Equal(actual, expected),
			"opaque shader replaces only its fields while retaining inactive factors and alpha reference");
		const unsigned int detail = (3U << 24) | (12U << 20) | (1U << 19) | (1U << 18) |
			(1U << 16) | (3U << 14) | (5U << 10) | (1U << 4);
		result |= Check(owner->SetGameShaderCullInverted(true) == RENDER_RESULT_OK &&
			owner->ApplyGameShaderBits(detail) == RENDER_RESULT_OK &&
			GetTrackedLegacyPipelineState(&actual) && !actual.rasterizer.frontCounterClockwise &&
			actual.rasterizer.cullMode == RENDER_CULL_BACK && actual.blend.colorWriteMask == 5 &&
			actual.blend.blendEnable && actual.blend.sourceColor == RENDER_BLEND_INVERSE_SOURCE_ALPHA &&
			actual.alphaTestEnable && actual.alphaReference == 0x9fU &&
			actual.alphaFunction == RENDER_COMPARE_LESS_EQUAL &&
			actual.textureStages[0].colorOperation == RENDER_TEXTURE_OP_MODULATE_2X &&
			actual.textureStages[1].colorOperation == RENDER_TEXTURE_OP_MODULATE_ALPHA_ADD_COLOR &&
			actual.textureStages[1].alphaOperation == RENDER_TEXTURE_OP_ADD_SMOOTH,
			"native shader publishes active factors, alpha test, winding and detail combiners");
	}
	result |= Check(owner->SetGameShaderCullInverted(false) == RENDER_RESULT_OK,
		"restore the default native shader winding");
	ResetTrackedLegacyState();
	return result;
}

int TestTrackedPipelineValidityQuery(NativeW3D2 *owner)
{
	using namespace rts::render;
	int result = 0;
	if (owner == 0 || !owner->IsOperational())
		return Check(false, "pipeline validity fixture has an operational owner");
	ResetTrackedLegacyState();
	LegacyPipelineState pipeline;
	result |= Check(!HasTrackedLegacyPipelineState() &&
		!HasTrackedLegacyPipelineState() && !GetTrackedLegacyPipelineState(&pipeline),
		"validity query leaves a reset pipeline unseeded");
	RenderMatrix4 world;
	world.values[12] = 13;
	result |= Check(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values) &&
		!HasTrackedLegacyPipelineState(),
		"constant mutation and validity query do not seed the pipeline");
	SeedTrackedLegacyPipelineState();
	LegacyPipelineState defaults;
	LegacyLogicalState logical;
	result |= Check(HasTrackedLegacyPipelineState() &&
		!GetTrackedLegacyPipelineState(0) && GetTrackedLegacyLogicalState(&logical) &&
		BuildLegacyShaderKey(logical.pipeline, 0, 0) == BuildLegacyShaderKey(defaults, 0, 0) &&
		std::memcmp(logical.constants.world.values, world.values, sizeof(world.values)) == 0,
		"explicit seed publishes default pipeline without resetting constants");
	pipeline.textureFactor = 0x12345678U;
	pipeline.textureStages[LEGACY_TEXTURE_STAGE_COUNT - 1].bumpEnvironmentLuminanceOffset = 19;
	TrackLegacyPipelineState(pipeline);
	MarkLegacyStatePublicationFailure();
	result |= Check(HasTrackedLegacyPipelineState() &&
		HasTrackedLegacyPipelineState() && GetTrackedLegacyLogicalState(&logical) &&
		logical.pipeline.textureFactor == pipeline.textureFactor &&
		logical.pipeline.textureStages[LEGACY_TEXTURE_STAGE_COUNT - 1].bumpEnvironmentLuminanceOffset == 19 &&
		logical.constants.world.values[12] == 13 && HasLegacyStatePublicationFailure(),
		"read-only validity queries retain mutation values and the separate failure latch");
	TrackLegacyShaderBits(0xffffffffU);
	result |= Check(!HasTrackedLegacyPipelineState() &&
		!GetTrackedLegacyPipelineState(&pipeline) && HasLegacyStatePublicationFailure(),
		"invalid shader decoding invalidates queried state without changing failure publication");
	ResetTrackedLegacyState();
	const GameRenderCommandType types[] = {
		GAME_RENDER_COMMAND_SET_TRANSFORM, GAME_RENDER_COMMAND_APPLY_RENDER_STATE_CHANGES,
		GAME_RENDER_COMMAND_SET_VERTEX_SHADER_CONSTANTS, GAME_RENDER_COMMAND_SET_PIXEL_SHADER_CONSTANTS
	};
	RenderMatrix4 view;
	view.values[12] = 5;
	const RenderFloat4 constants(23, 29, 31, 37);
	for (unsigned int index = 0; index != sizeof(types) / sizeof(types[0]); ++index)
	{
		GameRenderCommand command = {};
		command.type = types[index];
		if (index == 0)
		{
			command.value0 = LEGACY_TRANSFORM_VIEW;
			command.input = &view; command.inputBytes = sizeof(view);
		}
		else if (index >= 2)
		{
			command.value0 = index == 2 ? LEGACY_VERTEX_CONSTANT_COUNT - 1 : LEGACY_PIXEL_CONSTANT_COUNT - 1;
			command.value1 = 1;
			command.input = &constants; command.inputBytes = sizeof(constants);
		}
		result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK,
			"validity command fixture begins a clean display iteration");
		ResetTrackedLegacyState();
		TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values);
		result |= Check(!HasTrackedLegacyPipelineState() &&
			owner->ExecuteGameRenderCommand(command) == RENDER_RESULT_OK &&
			HasTrackedLegacyPipelineState() && GetTrackedLegacyLogicalState(&logical) &&
			BuildLegacyShaderKey(logical.pipeline, 0, 0) == BuildLegacyShaderKey(defaults, 0, 0) &&
			logical.constants.world.values[12] == 13,
			"valid production command seeds an unseeded pipeline without changing retained constants");
		if (index == 0)
			result |= Check(std::memcmp(logical.constants.view.values, view.values, sizeof(view.values)) == 0,
				"unseeded transform command publishes the exact requested matrix");
		else if (index >= 2)
		{
			const RenderFloat4 &actual = index == 2 ? logical.constants.vertexShaderConstants[command.value0] :
				logical.constants.pixelShaderConstants[command.value0];
			result |= Check(std::memcmp(&actual, &constants, sizeof(constants)) == 0,
				"unseeded shader command publishes the exact last register");
		}
		if (index == 1) continue;
		for (unsigned int malformed = 0; malformed != 4; ++malformed)
		{
			GameRenderCommand rejected = command;
			RenderMatrix4 nonfinite = view;
			if (malformed == 0) rejected.input = 0;
			else if (malformed == 1) --rejected.inputBytes;
			else if (malformed == 2) rejected.value0 = index == 0 ? LEGACY_TRANSFORM_COUNT :
				(index == 2 ? LEGACY_VERTEX_CONSTANT_COUNT : LEGACY_PIXEL_CONSTANT_COUNT);
			else if (index == 0)
			{
				nonfinite.values[15] = std::numeric_limits<float>::quiet_NaN();
				rejected.input = &nonfinite;
			}
			else rejected.value1 = 0;
			result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK,
				"rejected validity command starts a clean display iteration");
			ResetTrackedLegacyState();
			TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values);
			RenderMatrix4 after;
			result |= Check(owner->ExecuteGameRenderCommand(rejected) == RENDER_RESULT_INVALID_ARGUMENT &&
				!HasTrackedLegacyPipelineState() && !GetTrackedLegacyLogicalState(&logical) &&
				GetTrackedLegacyTransform(LEGACY_TRANSFORM_WORLD, &after) &&
				std::memcmp(after.values, world.values, sizeof(world.values)) == 0,
				"invalid production arguments neither seed the pipeline nor mutate retained constants");
		}
	}
	result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK,
		"validity fixture clears its last rejected display iteration");
	ResetTrackedLegacyState();
	TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values);
	TrackLegacyPipelineState(pipeline);
	GameRenderCommand invalidate = {};
	invalidate.type = GAME_RENDER_COMMAND_INVALIDATE_RENDER_STATE_CACHE;
	result |= Check(owner->ExecuteGameRenderCommand(invalidate) == RENDER_RESULT_OK &&
		HasTrackedLegacyPipelineState() && GetTrackedLegacyLogicalState(&logical) &&
		BuildLegacyShaderKey(logical.pipeline, 0, 0) == BuildLegacyShaderKey(defaults, 0, 0) &&
		logical.constants.world.values[12] == 13,
		"cache invalidation still reseeds deterministic pipeline defaults only");
	return result;
}

int TestTextureFilterCommand(NativeW3D2 *owner)
{
	using namespace rts::render;
	int result = 0;
	const GameTextureStageState states[] = {
		GAME_TEXTURE_STAGE_MINIFICATION_FILTER, GAME_TEXTURE_STAGE_MAGNIFICATION_FILTER,
		GAME_TEXTURE_STAGE_MIP_FILTER, GAME_TEXTURE_STAGE_ADDRESS_U, GAME_TEXTURE_STAGE_ADDRESS_V
	};
	GameRenderCommand filters = {};
	filters.type = GAME_RENDER_COMMAND_SET_TEXTURE_FILTERS;
	filters.value1 = RENDER_TEXTURE_FILTER_ANISOTROPIC;
	filters.value2 = RENDER_TEXTURE_FILTER_POINT;
	filters.value3 = RENDER_TEXTURE_FILTER_NONE;
	filters.value4 = RENDER_TEXTURE_ADDRESS_CLAMP;
	filters.value5 = RENDER_TEXTURE_ADDRESS_CLAMP;
	const unsigned int values[] = {
		filters.value1, filters.value2, filters.value3, filters.value4, filters.value5
	};
	for (unsigned int slot = 0; slot < LEGACY_TEXTURE_STAGE_COUNT; ++slot)
	{
		filters.value0 = slot;
		LegacyPipelineState pipeline;
		LegacyTextureStageState &stage = pipeline.textureStages[slot];
		stage.colorOperation = RENDER_TEXTURE_OP_ADD;
		stage.textureCoordinateIndex = 3;
		stage.textureTransformEnable = true;
		stage.textureTransformCount = 3;
		stage.projectedCoordinates = true;
		stage.sampler.addressW = RENDER_TEXTURE_ADDRESS_BORDER;
		stage.sampler.maximumMipLevel = 2;
		stage.sampler.maximumAnisotropy = 4;
		stage.sampler.mipLodBias = -0.5f;
		for (unsigned int mode = 0; mode < 3; ++mode)
		{
			LegacyTextureStageState expected;
			for (unsigned int grouped = 0; grouped < 2; ++grouped)
			{
				ResetTrackedLegacyState();
				if (mode != 0) TrackLegacyPipelineState(pipeline);
				if (mode == 2) TrackLegacyShaderBits(0xffffffffU);
				if (!grouped)
				{
					GameRenderCommand single = {};
					single.type = GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE;
					single.value0 = slot;
					for (unsigned int i = 0; i < 5; ++i)
					{
						single.value1 = states[i];
						single.value2 = values[i];
						result |= Check(owner->ExecuteGameRenderCommand(single) == RENDER_RESULT_OK,
							"individual filter setter succeeds");
					}
					result |= Check(GetTrackedLegacyTextureStage(slot, &expected),
						"read raw stage after individual setters");
				}
				else
				{
					LegacyTextureStageState actual;
					result |= Check(owner->ExecuteGameRenderCommand(filters) == RENDER_RESULT_OK &&
						GetTrackedLegacyTextureStage(slot, &actual) &&
						rigid_instancing_detail::Equal(expected, actual),
						"grouped filters match every raw stage field with a reset, live or stale pipeline");
				}
				result |= Check(HasTrackedLegacyPipelineState() == (mode == 1),
					"filter publication preserves pipeline validity");
			}
		}
	}
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	LegacyTextureStageState saved;
	result |= Check(GetTrackedLegacyTextureStage(filters.value0, &saved),
		"save last stage before rejecting malformed filters");
	for (unsigned int i = 0; i < 6; ++i)
	{
		GameRenderCommand bad = filters;
		if (i == 0) bad.value0 = LEGACY_TEXTURE_STAGE_COUNT;
		else if (i == 1) bad.value1 = UINT_MAX;
		else if (i == 2) bad.value2 = UINT_MAX;
		else if (i == 3) bad.value3 = UINT_MAX;
		else if (i == 4) bad.value4 = UINT_MAX;
		else bad.value5 = UINT_MAX;
		LegacyTextureStageState actual;
		result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK &&
			owner->ExecuteGameRenderCommand(bad) == RENDER_RESULT_INVALID_ARGUMENT &&
			GetTrackedLegacyTextureStageIfValid(filters.value0, &actual) &&
			rigid_instancing_detail::Equal(saved, actual),
			"malformed filter envelopes leave the stage untouched");
	}
	result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK,
		"clear the last rejected filter iteration");
	ResetTrackedLegacyState();
	return result;
}

int TestNativeCommandsPreservePipelineState(NativeW3D2 *owner)
{
	int result = 0;
	if (owner == 0 || !owner->IsOperational())
		return Check(false, "pipeline preservation fixture has an operational owner");
	rts::render::RenderMatrix4 view;
	view.values[12] = 5.0f;
	const rts::render::RenderFloat4 constants(1.0f, 2.0f, 3.0f, 4.0f);
	const rts::render::GameRenderCommandType types[] = {
		rts::render::GAME_RENDER_COMMAND_SET_TRANSFORM,
		rts::render::GAME_RENDER_COMMAND_APPLY_RENDER_STATE_CHANGES,
		rts::render::GAME_RENDER_COMMAND_SET_VERTEX_SHADER_CONSTANTS,
		rts::render::GAME_RENDER_COMMAND_SET_PIXEL_SHADER_CONSTANTS
	};
	const char *messages[] = {
		"plain transforms preserve live bias, stencil reference, and alpha blending",
		"applying render-state changes preserves live bias, stencil reference, and alpha blending",
		"vertex constants preserve live bias, stencil reference, and alpha blending",
		"pixel constants preserve live bias, stencil reference, and alpha blending"
	};
	for (unsigned int index = 0; index != sizeof(types) / sizeof(types[0]); ++index)
	{
		rts::render::ResetTrackedLegacyState();
		rts::render::SeedTrackedLegacyPipelineState();
		result |= Check(owner->SetGameRenderState(
			rts::render::GAME_RENDER_STATE_Z_BIAS, 8U) ==
			rts::render::RENDER_RESULT_OK &&
			owner->SetGameRenderState(
			rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE, 0x3fU) ==
			rts::render::RENDER_RESULT_OK &&
			owner->SetGameRenderState(
			rts::render::GAME_RENDER_STATE_ALPHA_BLEND_ENABLE, 1U) ==
			rts::render::RENDER_RESULT_OK,
			"pipeline preservation fixture publishes nondefault render state");
		rts::render::GameRenderCommand command = {};
		command.type = types[index];
		if (index == 0)
		{
			command.value0 = rts::render::LEGACY_TRANSFORM_VIEW;
			command.input = &view;
			command.inputBytes = sizeof(view);
		}
		else if (index >= 2)
		{
			command.value1 = 1U;
			command.input = &constants;
			command.inputBytes = sizeof(constants);
		}
		rts::render::LegacyLogicalState state;
		result |= Check(owner->ExecuteGameRenderCommand(command) ==
			rts::render::RENDER_RESULT_OK &&
			rts::render::GetTrackedLegacyLogicalState(&state) &&
			state.pipeline.rasterizer.depthBias == -8 &&
			state.pipeline.depthStencil.stencilReference == 0x3fU &&
			state.pipeline.blend.blendEnable, messages[index]);
		if (index == 0)
			result |= Check(state.constants.view.values[12] == 5.0f,
				"preserving pipeline state still publishes the requested view transform");
		else if (index >= 2)
		{
			const rts::render::RenderFloat4 &published = index == 2 ?
				state.constants.vertexShaderConstants[0] :
				state.constants.pixelShaderConstants[0];
			result |= Check(published.x == 1.0f && published.y == 2.0f &&
				published.z == 3.0f && published.w == 4.0f,
				"preserving pipeline state still publishes the requested shader constants");
		}
	}
	{
		using namespace rts::render;
		static_assert(GAME_TEXTURE_STAGE_MAX_ANISOTROPY == 16,
			"existing texture-stage command ordinals remain stable");
		static_assert(GAME_TEXTURE_STAGE_MAX_MIP_LEVEL == 17,
			"native mip-LOD command is appended");
		ResetTrackedLegacyState();
		SeedTrackedLegacyPipelineState();
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE;
		command.value0 = 2;
		command.value1 = GAME_TEXTURE_STAGE_MAX_MIP_LEVEL;
		command.value2 = GAME_TEXTURE_MAX_MIP_LEVEL_INDEX;
		LegacyLogicalState state;
		result |= Check(owner->ExecuteGameRenderCommand(command) ==
			RENDER_RESULT_OK && GetTrackedLegacyLogicalState(&state) &&
			state.pipeline.textureStages[2].sampler.maximumMipLevel ==
			GAME_TEXTURE_MAX_MIP_LEVEL_INDEX,
			"native stage conversion accepts the maximum supported mip index");
		command.value2 = GAME_TEXTURE_MAX_MIP_LEVEL_INDEX + 1U;
		result |= Check(owner->ExecuteGameRenderCommand(command) ==
			RENDER_RESULT_INVALID_ARGUMENT &&
			GetTrackedLegacyLogicalState(&state) &&
			state.pipeline.textureStages[2].sampler.maximumMipLevel ==
			GAME_TEXTURE_MAX_MIP_LEVEL_INDEX,
			"native stage conversion rejects an invalid mip payload without mutation");
		result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK,
			"the rejected sampler payload does not poison the next native iteration");
	}
	return result;
}

int TestTextureStageGetterValidity(NativeW3D2 *owner)
{
	using namespace rts::render;
	int result = 0;
	if (owner == 0 || !owner->IsOperational())
		return Check(false, "texture-stage validity fixture has an operational owner");

	LegacyLogicalState savedState;
	RenderMatrix4 savedView;
	if (!GetTrackedLegacyLogicalState(&savedState) ||
		!GetTrackedLegacyTransform(LEGACY_TRANSFORM_VIEW, &savedView))
		return Check(false, "texture-stage validity fixture starts from valid tracked state");

	const unsigned int laterStage = LEGACY_TEXTURE_STAGE_COUNT - 1U;
	LegacyPipelineState stalePipeline = savedState.pipeline;
	LegacyTextureStageState staleStage = stalePipeline.textureStages[0];
	staleStage.colorOperation = RENDER_TEXTURE_OP_ADD;
	staleStage.textureCoordinateIndex = 3U;
	staleStage.sampler.addressU = RENDER_TEXTURE_ADDRESS_BORDER;
	staleStage.sampler.maximumMipLevel = GAME_TEXTURE_MAX_MIP_LEVEL_INDEX;
	stalePipeline.textureStages[0] = staleStage;
	staleStage = stalePipeline.textureStages[laterStage];
	staleStage.colorOperation = RENDER_TEXTURE_OP_ADD;
	staleStage.textureCoordinateIndex = 1U;
	staleStage.sampler.addressU = RENDER_TEXTURE_ADDRESS_BORDER;
	staleStage.sampler.maximumMipLevel = GAME_TEXTURE_MAX_MIP_LEVEL_INDEX;
	stalePipeline.textureStages[laterStage] = staleStage;
	TrackLegacyPipelineState(stalePipeline);

	RenderMatrix4 retainedView;
	for (unsigned int index = 0; index != 16U; ++index)
		retainedView.values[index] = static_cast<float>(index + 1U);
	result |= Check(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW,
		retainedView.values),
		"texture-stage validity fixture tracks an unrelated view constant");

	LegacyTextureStageState stage;
	const bool seededStageZeroRead = GetTrackedLegacyTextureStageIfValid(0, &stage);
	result |= Check(seededStageZeroRead && stage.colorOperation == RENDER_TEXTURE_OP_ADD,
		"valid texture-stage getter reads stage zero");
	const bool seededLaterStageRead =
		GetTrackedLegacyTextureStageIfValid(laterStage, &stage);
	result |= Check(seededLaterStageRead && stage.colorOperation == RENDER_TEXTURE_OP_ADD,
		"valid texture-stage getter reads a later stage");
	result |= Check(!GetTrackedLegacyTextureStageIfValid(
		LEGACY_TEXTURE_STAGE_COUNT, &stage),
		"valid texture-stage getter rejects an invalid index");
	result |= Check(!GetTrackedLegacyTextureStageIfValid(0, 0),
		"valid texture-stage getter rejects a null output");

	TrackLegacyShaderBits(0xffffffffU);
	LegacyTextureStageState rawStage;
	LegacyTextureStageState invalidOutput;
	invalidOutput.sampler.maximumMipLevel = 77U;
	LegacyPipelineState invalidPipeline;
	LegacyLogicalState invalidLogical;
	const bool rawInvalidStageRead = GetTrackedLegacyTextureStage(0, &rawStage);
	result |= Check(rawInvalidStageRead &&
		rawStage.colorOperation == RENDER_TEXTURE_OP_ADD &&
		rawStage.sampler.maximumMipLevel == GAME_TEXTURE_MAX_MIP_LEVEL_INDEX,
		"legacy texture-stage getter still reads stored stage data while invalid");
	const bool rejectedInvalidStageRead =
		!GetTrackedLegacyTextureStageIfValid(0, &invalidOutput);
	result |= Check(rejectedInvalidStageRead &&
		invalidOutput.sampler.maximumMipLevel == 77U &&
		!GetTrackedLegacyPipelineState(&invalidPipeline) &&
		!GetTrackedLegacyLogicalState(&invalidLogical),
		"validity-gated getter refuses stale stage data without validating the pipeline");

	LegacyPipelineState defaults;
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE;
	command.value0 = 0;
	command.value1 = GAME_TEXTURE_STAGE_MAX_MIP_LEVEL;
	command.value2 = 3U;
	const RenderResult invalidStageZeroResult =
		owner->ExecuteGameRenderCommand(command);
	const bool invalidStageZeroRead = GetTrackedLegacyTextureStage(0, &stage);
	result |= Check(invalidStageZeroResult == RENDER_RESULT_OK &&
		invalidStageZeroRead &&
		stage.colorOperation == defaults.textureStages[0].colorOperation &&
		stage.alphaOperation == defaults.textureStages[0].alphaOperation &&
		stage.textureCoordinateIndex == defaults.textureStages[0].textureCoordinateIndex &&
		stage.sampler.addressU == defaults.textureStages[0].sampler.addressU &&
		stage.sampler.maximumMipLevel == 3U,
		"invalid pipeline uses stage-zero defaults for the production setter");
	const bool invalidStageZeroStillInvalid =
		!GetTrackedLegacyTextureStageIfValid(0, &invalidOutput);
	result |= Check(invalidStageZeroStillInvalid &&
		!GetTrackedLegacyPipelineState(&invalidPipeline) &&
		!GetTrackedLegacyLogicalState(&invalidLogical),
		"stage-zero setter does not seed shared pipeline validity");
	command.value0 = laterStage;
	command.value2 = 5U;
	const RenderResult invalidLaterStageResult =
		owner->ExecuteGameRenderCommand(command);
	const bool invalidLaterStageRead = GetTrackedLegacyTextureStage(laterStage, &stage);
	result |= Check(invalidLaterStageResult == RENDER_RESULT_OK &&
		invalidLaterStageRead &&
		stage.colorOperation == defaults.textureStages[laterStage].colorOperation &&
		stage.alphaOperation == defaults.textureStages[laterStage].alphaOperation &&
		stage.textureCoordinateIndex ==
			defaults.textureStages[laterStage].textureCoordinateIndex &&
		stage.sampler.addressU == defaults.textureStages[laterStage].sampler.addressU &&
		stage.sampler.maximumMipLevel == 5U,
		"invalid pipeline uses later-stage defaults for the production setter");
	const bool invalidLaterStageStillInvalid =
		!GetTrackedLegacyTextureStageIfValid(laterStage, &invalidOutput);
	result |= Check(invalidLaterStageStillInvalid &&
		!GetTrackedLegacyPipelineState(&invalidPipeline) &&
		!GetTrackedLegacyLogicalState(&invalidLogical),
		"later-stage setter does not seed shared pipeline validity");
	RenderMatrix4 actualView;
	result |= Check(GetTrackedLegacyTransform(LEGACY_TRANSFORM_VIEW, &actualView) &&
		std::memcmp(actualView.values, retainedView.values,
			sizeof(retainedView.values)) == 0,
		"texture-stage setters preserve unrelated tracked constants while invalid");

	LegacyPipelineState validPipeline;
	TrackLegacyPipelineState(validPipeline);
	LegacyTextureStageState validStage = validPipeline.textureStages[0];
	validStage.colorOperation = RENDER_TEXTURE_OP_ADD;
	validStage.textureCoordinateIndex = 2U;
	validStage.sampler.addressU = RENDER_TEXTURE_ADDRESS_BORDER;
	validStage.sampler.maximumMipLevel = 8U;
	result |= Check(TrackLegacyTextureStage(0, validStage),
		"texture-stage validity fixture seeds a nondefault valid stage");
	validStage = validPipeline.textureStages[laterStage];
	validStage.colorOperation = RENDER_TEXTURE_OP_ADD;
	validStage.textureCoordinateIndex = 2U;
	validStage.sampler.addressU = RENDER_TEXTURE_ADDRESS_BORDER;
	validStage.sampler.maximumMipLevel = 6U;
	result |= Check(TrackLegacyTextureStage(laterStage, validStage),
		"texture-stage validity fixture seeds a nondefault later stage");
	command.value0 = 0;
	command.value2 = 4U;
	const RenderResult validStageZeroResult =
		owner->ExecuteGameRenderCommand(command);
	const bool validStageZeroRead = GetTrackedLegacyTextureStageIfValid(0, &stage);
	result |= Check(validStageZeroResult == RENDER_RESULT_OK && validStageZeroRead &&
		stage.colorOperation == RENDER_TEXTURE_OP_ADD &&
		stage.textureCoordinateIndex == 2U &&
		stage.sampler.addressU == RENDER_TEXTURE_ADDRESS_BORDER &&
		stage.sampler.maximumMipLevel == 4U,
		"valid stage-zero setter preserves unrelated nondefault stage fields");
	command.value0 = laterStage;
	command.value2 = 5U;
	const RenderResult validLaterStageResult =
		owner->ExecuteGameRenderCommand(command);
	const bool validLaterStageRead =
		GetTrackedLegacyTextureStageIfValid(laterStage, &stage);
	result |= Check(validLaterStageResult == RENDER_RESULT_OK && validLaterStageRead &&
		stage.colorOperation == RENDER_TEXTURE_OP_ADD &&
		stage.textureCoordinateIndex == 2U &&
		stage.sampler.addressU == RENDER_TEXTURE_ADDRESS_BORDER &&
		stage.sampler.maximumMipLevel == 5U,
		"valid later-stage setter preserves unrelated nondefault stage fields");
	result |= Check(GetTrackedLegacyTransform(LEGACY_TRANSFORM_VIEW, &actualView) &&
		std::memcmp(actualView.values, retainedView.values,
			sizeof(retainedView.values)) == 0,
		"valid texture-stage setters preserve unrelated tracked constants");

	TrackLegacyPipelineState(savedState.pipeline);
	TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, savedView.values);
	return result;
}

#ifdef _WIN64
int TestTypedSpriteCommands(NativeW3D2 *owner)
{
	using namespace rts::render;
	int result = 0;
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	const unsigned int pixel = 0xffffffffU;
	TextureDescriptor texture;
	texture.width = texture.height = texture.mipCount = texture.arrayCount = 1;
	texture.dimension = RENDER_TEXTURE_2D;
	texture.format = RENDER_FORMAT_B8G8R8A8_UNORM;
	texture.binding = RENDER_TEXTURE_SHADER_RESOURCE;
	texture.usage = RENDER_USAGE_IMMUTABLE;
	TextureSubresourceData texel;
	texel.data = &pixel;
	texel.rowPitch = texel.slicePitch = sizeof(pixel);
	GpuHandle gpu;
	if (owner->Resources().CreateTexture(texture, &texel, 1, &gpu) != RENDER_RESULT_OK)
		return Check(false, "create a typed sprite texture");
	const GameRenderHandle handle = { gpu.index(), gpu.generation() };
	const GameRenderHandle none = {};
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_SET_TEXTURE;
	command.resource0 = handle;
	LegacyLogicalState state;
	result |= Check(owner->ExecuteGameRenderCommand(command) == RENDER_RESULT_OK &&
		GetTrackedLegacyLogicalState(&state) && state.texturePresenceMask == 1U &&
		owner->BindGameTexture(0, none) == RENDER_RESULT_OK &&
		GetTrackedLegacyLogicalState(&state) && state.texturePresenceMask == 0U &&
		owner->BindGameTexture(0, handle) == RENDER_RESULT_OK &&
		GetTrackedLegacyLogicalState(&state) && state.texturePresenceMask == 1U,
		"typed binding and clearing share the ordinary texture stage");

	RenderMatrix4 camera, read;
	camera.values[12] = 31.25f;
	TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, camera.values);
	GameSortedIndexedTrianglesUPData data = {};
	const float vertices[] = {0,0,0, 1,0,0, 0,1,0};
	const unsigned short indices[] = {0, 1, 2};
	data.vertices = vertices;
	data.vertexBytes = sizeof(vertices);
	data.indices = indices;
	data.indexBytes = sizeof(indices);
	data.billboardView = camera;
	RenderResult foreignRead = RENDER_RESULT_OK, foreignBind = RENDER_RESULT_OK,
		foreignDraw = RENDER_RESULT_OK;
	std::thread foreign([&]() {
		foreignRead = owner->ReadGameTransform(LEGACY_TRANSFORM_VIEW, read);
		foreignBind = owner->BindGameTexture(0, none);
		foreignDraw = owner->DrawGameSortedIndexedUP(1, 3, 12, GAME_VERTEX_XYZ, data, true);
	});
	foreign.join();
	result |= Check(foreignRead == RENDER_RESULT_INVALID_ARGUMENT &&
		foreignBind == RENDER_RESULT_INVALID_ARGUMENT && foreignDraw == RENDER_RESULT_INVALID_ARGUMENT &&
		read.values[12] == 0.0f && GetTrackedLegacyLogicalState(&state) && state.texturePresenceMask == 1U &&
		owner->ReadGameTransform(LEGACY_TRANSFORM_VIEW, read) == RENDER_RESULT_OK &&
		std::memcmp(camera.values, read.values, sizeof(camera.values)) == 0,
		"foreign sprite operations reject without reading or replacing live state");
	data.billboardView.values[12] = 0.0f;
	result |= Check(owner->DrawGameSortedIndexedUP(1, 3, 12, GAME_VERTEX_XYZ, data, true) ==
		RENDER_RESULT_INVALID_ARGUMENT, "typed draw rejects a stale camera");
	// Give the live state and the supplied view identical invalid bytes so
	// that the stale-camera check alone cannot make this test pass.
	for (unsigned int lane = 0; lane < 16; ++lane)
	{
		data.billboardView = camera;
		data.billboardView.values[lane] = lane & 1U ?
			std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
		result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK &&
			TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, data.billboardView.values) &&
			owner->DrawGameSortedIndexedUP(1, 3, 12, GAME_VERTEX_XYZ, data, true) ==
				RENDER_RESULT_INVALID_ARGUMENT, "typed draw rejects a matching nonfinite camera");
	}
	TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, camera.values);
	data.billboardView = camera;
	--data.indexBytes;
	result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK &&
		owner->DrawGameSortedIndexedUP(1, 3, 12, GAME_VERTEX_XYZ, data, true) ==
		RENDER_RESULT_INVALID_ARGUMENT, "typed draw rejects truncated index data");
	command.resource0 = none;
	result |= Check(owner->BeginGameDisplayIteration() == RENDER_RESULT_OK &&
		owner->ExecuteGameRenderCommand(command) == RENDER_RESULT_OK &&
		owner->Resources().Destroy(gpu) &&
		owner->BindGameTexture(0, handle) == RENDER_RESULT_INVALID_ARGUMENT &&
		GetTrackedLegacyLogicalState(&state) && state.texturePresenceMask == 0U,
		"a retired texture cannot replace the cleared stage");
	owner->BeginGameDisplayIteration();
	ResetTrackedLegacyState();
	return result;
}
#endif

int TestGetTransformWithInvalidPipeline(NativeW3D2 *owner)
{
	int result = 0;
	if (owner == 0 || !owner->IsOperational())
		return Check(false, "transform read fixture has an operational owner");

	using namespace rts::render;
	ResetTrackedLegacyState();
	LegacyLogicalState logical;
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_GET_TRANSFORM;
	command.value0 = LEGACY_TRANSFORM_VIEW;
	RenderMatrix4 actual;
	command.output = &actual;
	command.outputBytes = sizeof(actual);
	RenderMatrix4 identity;
	result |= Check(!GetTrackedLegacyLogicalState(&logical) &&
		owner->ExecuteGameRenderCommand(command) == RENDER_RESULT_OK &&
		std::memcmp(actual.values, identity.values, sizeof(identity.values)) == 0,
		"transform read returns identity after reset while pipeline state is invalid");
	result |= Check(!GetTrackedLegacyTransform(
		static_cast<LegacyTransformSlot>(LEGACY_TRANSFORM_COUNT), &actual) &&
		!GetTrackedLegacyTransform(LEGACY_TRANSFORM_VIEW, 0),
		"transform tracker rejects invalid slots and null outputs");

	RenderMatrix4 expected;
	for (unsigned int index = 0; index != 16; ++index)
		expected.values[index] = static_cast<float>(index + 1U);
	command = GameRenderCommand();
	command.type = GAME_RENDER_COMMAND_SET_TRANSFORM;
	command.value0 = LEGACY_TRANSFORM_VIEW;
	command.input = &expected;
	command.inputBytes = sizeof(expected);
	result |= Check(owner->ExecuteGameRenderCommand(command) == RENDER_RESULT_OK,
		"transform read fixture publishes a known view matrix");

	TrackLegacyShaderBits(0xffffffffU);
	result |= Check(!GetTrackedLegacyLogicalState(&logical),
		"invalid shader bits keep the logical pipeline unavailable");

	command = GameRenderCommand();
	command.type = GAME_RENDER_COMMAND_GET_TRANSFORM;
	command.value0 = LEGACY_TRANSFORM_VIEW;
	command.output = &actual;
	command.outputBytes = sizeof(actual);
	const RenderResult getResult = owner->ExecuteGameRenderCommand(command);
	result |= Check(getResult == RENDER_RESULT_OK &&
		std::memcmp(actual.values, expected.values, sizeof(expected.values)) == 0 &&
		!GetTrackedLegacyLogicalState(&logical),
		"transform read preserves the exact view matrix without revalidating invalid pipeline state");

	const float vertices[9] = {
		0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f
	};
	command = GameRenderCommand();
	command.type = GAME_RENDER_COMMAND_DRAW_PRIMITIVE_UP;
	command.value0 = GAME_PRIMITIVE_TRIANGLE_LIST;
	command.value1 = 1U;
	command.value2 = 3U * sizeof(float);
	command.value3 = GAME_VERTEX_XYZ;
	command.input = vertices;
	command.inputBytes = sizeof(vertices);
	result |= Check(owner->ExecuteGameRenderCommand(command) ==
		RENDER_RESULT_INVALID_ARGUMENT && !GetTrackedLegacyLogicalState(&logical),
		"draw submission remains rejected while the tracked pipeline is invalid");
	const GameRenderCommand primitiveUp = command;
	const unsigned short indices[3] = { 0, 1, 2 };
	GameSortedIndexedTrianglesUPData sorted = {};
	sorted.vertices = vertices; sorted.vertexBytes = sizeof(vertices);
	sorted.indices = indices; sorted.indexBytes = sizeof(indices);
	command = GameRenderCommand();
	command.type = GAME_RENDER_COMMAND_DRAW_SORTED_INDEXED_TRIANGLES_UP;
	command.value0 = 1; command.value1 = 3;
	command.value2 = 3 * sizeof(float); command.value3 = GAME_VERTEX_XYZ;
	command.input = &sorted; command.inputBytes = sizeof(sorted);
	result |= Check(owner->ExecuteGameRenderCommand(command) == RENDER_RESULT_INVALID_ARGUMENT &&
		!HasTrackedLegacyPipelineState(),
		"sorted UP draw also rejects invalid captured state before retaining a draw");

	owner->BeginGameDisplayIteration();
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	const RenderResult begin = owner->Renderer().BeginFrame();
	const RenderResult immediate = begin == RENDER_RESULT_OK ?
		owner->ExecuteGameRenderCommand(primitiveUp) : begin;
	const RenderResult deferred = immediate == RENDER_RESULT_OK ?
		owner->ExecuteGameRenderCommand(command) : immediate;
#ifdef _WIN64
	sorted.billboardView.values[12] = 31.25f;
	result |= Check(deferred == RENDER_RESULT_OK &&
		TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, sorted.billboardView.values) &&
		owner->DrawGameSortedIndexedUP(1, 3, 3 * sizeof(float), GAME_VERTEX_XYZ, sorted, true) ==
			RENDER_RESULT_OK && GetTrackedLegacyTransform(LEGACY_TRANSFORM_VIEW, &actual) &&
		actual.values[12] == 31.25f, "typed billboard leaves the live camera intact");
#endif
	// Both submissions own the previously captured logical state. Resetting the
	// global tracker cannot change an admitted immediate or deferred draw.
	ResetTrackedLegacyState();
	const RenderResult flushed = deferred == RENDER_RESULT_OK ?
		owner->FlushGameSortedTriangles() : deferred;
	const RenderResult ended = begin == RENDER_RESULT_OK ?
		owner->Renderer().EndFrame(false) : begin;
	const RenderResult finalized = ended == RENDER_RESULT_OK ?
		owner->Renderer().FinalizeEndedFrame(false) : ended;
	result |= Check(immediate == RENDER_RESULT_OK && deferred == RENDER_RESULT_OK &&
		flushed == RENDER_RESULT_OK && finalized == RENDER_RESULT_OK &&
		owner->Renderer().DrainThreaded() == RENDER_RESULT_OK && !HasTrackedLegacyPipelineState(),
		"valid immediate and sorted UP draws execute owned captured state after a tracker reset");
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	return result;
}

int TestPlainTransformPreservesFiniteBits(NativeW3D2 *owner)
{
	using namespace rts::render;
	int result = 0;
	if (!owner || !owner->IsOperational())
		return Check(false, "finite matrix test has an operational owner");
	RenderMatrix4 world, output;
	for (unsigned int i = 0; i < 16; ++i)
		result |= Check(world.values[i] == (i % 5 == 0 ? 1.0f : 0.0f),
			"world transform starts with the identity");
	// Include signed zeros, subnormal endpoints and exponents on both
	// sides of the normal boundary. Never do arithmetic on the tiny inputs.
	const unsigned int bits[] = {
		0U, 0x80000000U, 0x00000001U, 0x807fffffU,
		0x00800000U, 0x80800000U, 0x7f7fffffU, 0xff7fffffU,
		0x007fffffU, 0x80000001U, 0x00800001U, 0x80800001U,
		0x3f800000U, 0xbf800000U, 0x3f000000U, 0x3f000001U
	};
	static_assert(sizeof(bits) == sizeof(world.values), "matrix bits");
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_SET_TRANSFORM;
	command.value0 = LEGACY_TRANSFORM_WORLD;
	command.input = &world;
	command.inputBytes = sizeof(world);
	for (unsigned int offset = 0; offset < 16; ++offset)
	{
		for (unsigned int i = 0; i < 16; ++i)
			std::memcpy(&world.values[i], &bits[(i + offset) % 16], sizeof(float));
		result |= Check(owner->ExecuteGameRenderCommand(command) == RENDER_RESULT_OK &&
			GetTrackedLegacyTransform(LEGACY_TRANSFORM_WORLD, &output) &&
			std::memcmp(world.values, output.values, sizeof(world.values)) == 0,
			"all finite matrix lanes retain their exact representation");
	}
	// Exercise the all-normal vector path with an explicitly reset matrix.
	world.setIdentity();
	world.values[3] = (std::numeric_limits<float>::max)();
	world.values[11] = -(std::numeric_limits<float>::min)();
	result |= Check(owner->ExecuteGameRenderCommand(command) == RENDER_RESULT_OK &&
		GetTrackedLegacyTransform(LEGACY_TRANSFORM_WORLD, &output) &&
		std::memcmp(world.values, output.values, sizeof(world.values)) == 0,
		"normal values at the exponent limits are finite");
	return result;
}

int TestPlainTransformRejectsNonfiniteValues(NativeW3D2 *owner)
{
	int result = 0;
	if (owner == 0 || !owner->IsOperational())
		return Check(false, "nonfinite transform fixture has an operational owner");
	const float invalidValues[] = {
		std::numeric_limits<float>::quiet_NaN(),
		std::numeric_limits<float>::infinity(),
		-std::numeric_limits<float>::infinity()
	};
	rts::render::RenderMatrix4 priorTransform;
	for (unsigned int element = 0; element != 16; ++element)
		priorTransform.values[element] = static_cast<float>(element + 1);

	for (unsigned int published = 0; published != 2; ++published)
	{
		const rts::render::LegacyTransformSlot slot = published == 0 ?
			rts::render::LEGACY_TRANSFORM_PROJECTION :
			rts::render::LEGACY_TRANSFORM_VIEW;
		for (unsigned int invalid = 0; invalid != 3; ++invalid)
		{
			for (unsigned int element = 0; element != 16; ++element)
			{
				rts::render::ResetTrackedLegacyState();
				result |= Check(rts::render::TrackLegacyTransform(slot,
					priorTransform.values), "nonfinite fixture seeds a prior transform");
				if (published != 0)
				{
					rts::render::SeedTrackedLegacyPipelineState();
					result |= Check(owner->SetGameRenderState(
						rts::render::GAME_RENDER_STATE_Z_BIAS, 8U) ==
						rts::render::RENDER_RESULT_OK &&
						owner->SetGameRenderState(
						rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE, 0x3fU) ==
						rts::render::RENDER_RESULT_OK &&
						owner->SetGameRenderState(
						rts::render::GAME_RENDER_STATE_ALPHA_BLEND_ENABLE, 1U) ==
						rts::render::RENDER_RESULT_OK,
						"nonfinite fixture publishes nondefault pipeline state");
				}
				if (owner->BeginGameDisplayIteration() != rts::render::RENDER_RESULT_OK ||
					owner->Renderer().BeginFrame() != rts::render::RENDER_RESULT_OK)
					return result | Check(false, "nonfinite fixture starts a real frame");

				rts::render::RenderMatrix4 malformed = priorTransform;
				malformed.values[element] = invalidValues[invalid];
				rts::render::GameRenderCommand command = {};
				command.type = rts::render::GAME_RENDER_COMMAND_SET_TRANSFORM;
				command.value0 = slot;
				command.input = &malformed;
				command.inputBytes = sizeof(malformed);
				const rts::render::RenderResult commandResult =
					owner->ExecuteGameRenderCommand(command);
				rts::render::LegacyPipelineState pipeline;
				const bool pipelinePublished =
					rts::render::GetTrackedLegacyPipelineState(&pipeline);
				// Publish only after observing the rejection so the ordinary getter
				// can inspect the retained transform of the unpublished fixture.
				if (!pipelinePublished)
					rts::render::SeedTrackedLegacyPipelineState();
				rts::render::LegacyLogicalState after;
				const bool hasState = rts::render::GetTrackedLegacyLogicalState(&after);
				const rts::render::RenderMatrix4 &actualTransform = published == 0 ?
					after.constants.projection : after.constants.view;
				const bool pipelinePreserved = published == 0 ? !pipelinePublished :
					pipelinePublished && pipeline.rasterizer.depthBias == -8 &&
					pipeline.depthStencil.stencilReference == 0x3fU &&
					pipeline.blend.blendEnable;
				const rts::render::RenderResult endResult = owner->Renderer().EndFrame(false);
				if (endResult == rts::render::RENDER_RESULT_OK)
					result |= Check(owner->Renderer().FinalizeEndedFrame(false) ==
						rts::render::RENDER_RESULT_OK,
						"nonfinite RED fixture finalizes an incorrectly accepted command");
				const rts::render::RenderResult drainResult = owner->Renderer().DrainThreaded();
				const bool rejectedAtomically = commandResult ==
					rts::render::RENDER_RESULT_INVALID_ARGUMENT && hasState &&
					pipelinePreserved && std::memcmp(actualTransform.values,
					priorTransform.values, sizeof(priorTransform.values)) == 0 &&
					endResult == rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
					drainResult == rts::render::RENDER_RESULT_OK;
				if (!rejectedAtomically)
					std::fprintf(stderr, "Transform case: published=%u invalid=%u element=%u command=%d end=%d\n",
						published, invalid, element, commandResult, endResult);
				result |= Check(rejectedAtomically,
					"plain transform rejects nonfinite values before state publication and reports frame failure");
			}
		}
	}
	return result;
}

int TestStencilStateEncoding(NativeW3D2 *owner)
{
	int result = 0;
	if (owner == 0 || !owner->IsOperational())
		return Check(false, "stencil compatibility fixture has an operational owner");

	// The Generals title still publishes several D3D8-era DWORD encodings to
	// the native seam even though D3D11 consumes an 8-bit stencil reference and
	// masks.  Seed a clean logical state so each assertion observes only this
	// setter's result rather than a previous test's publication.
	rts::render::ResetTrackedLegacyState();
	rts::render::SeedTrackedLegacyPipelineState();
	rts::render::LegacyLogicalState state;
	result |= Check(owner->SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE, 0x80808080U) ==
		rts::render::RENDER_RESULT_OK &&
		rts::render::GetTrackedLegacyLogicalState(&state) &&
		state.pipeline.depthStencil.stencilReference == 0x80U,
		"stencil reference accepts the historical repeated-byte encoding");
	result |= Check(owner->SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_READ_MASK, 0xffffffffU) ==
		rts::render::RENDER_RESULT_OK &&
		rts::render::GetTrackedLegacyLogicalState(&state) &&
		state.pipeline.depthStencil.stencilReadMask == 0xffU,
		"stencil read mask accepts the historical full-byte encoding");
	result |= Check(owner->SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_WRITE_MASK, 0x80808080U) ==
		rts::render::RENDER_RESULT_OK &&
		rts::render::GetTrackedLegacyLogicalState(&state) &&
		state.pipeline.depthStencil.stencilWriteMask == 0x80U,
		"stencil write mask accepts the historical repeated-byte encoding");
	result |= Check(owner->SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_READ_MASK,
		static_cast<unsigned int>(~0xc0U)) ==
		rts::render::RENDER_RESULT_OK &&
		rts::render::GetTrackedLegacyLogicalState(&state) &&
		state.pipeline.depthStencil.stencilReadMask == 0x3fU,
		"stencil read mask preserves the low-byte semantics of a complemented mask");

	// An unrelated wide value remains an error and must not overwrite any of the
	// already-published 8-bit fields.  Exercise every stencil field because the
	// title uses all three setter paths.
	result |= Check(owner->SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE, 0x12345678U) ==
		rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
		rts::render::GetTrackedLegacyLogicalState(&state) &&
		state.pipeline.depthStencil.stencilReference == 0x80U,
		"invalid wide stencil reference preserves the prior value and reports an error");
	result |= Check(owner->SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_READ_MASK, 0x12345678U) ==
		rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
		rts::render::GetTrackedLegacyLogicalState(&state) &&
		state.pipeline.depthStencil.stencilReadMask == 0x3fU,
		"invalid wide stencil read mask preserves the prior value and reports an error");
	result |= Check(owner->SetGameRenderState(
		rts::render::GAME_RENDER_STATE_STENCIL_WRITE_MASK, 0x12345678U) ==
		rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
		rts::render::GetTrackedLegacyLogicalState(&state) &&
		state.pipeline.depthStencil.stencilWriteMask == 0x80U,
		"invalid wide stencil write mask preserves the prior value and reports an error");

	return result;
}
}

int TestOffOwnerAggregatePublication(HWND window)
{
	int result = 0;
	rts::render::NativeW3DRendererDescriptor descriptor;
	descriptor.width = 64;
	descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;

	NativeW3D2 *aggregate = new (std::nothrow) NativeW3D2();
	result |= Check(aggregate != 0,
		"off-owner aggregate fixture allocates its owner");
	if (aggregate == 0)
	{
		return result;
	}
	const rts::render::RenderResult initializeResult = aggregate->Initialize(
		window, descriptor);
	result |= Check(initializeResult == rts::render::RENDER_RESULT_OK,
		"off-owner aggregate fixture initializes its renderer");
	if (initializeResult != rts::render::RENDER_RESULT_OK)
	{
		delete aggregate;
		return result;
	}
	rts::render::NativeW3DRenderState *state =
		rts::render::NativeW3DRecoveryTestAccess::RetainState(
		&aggregate->Renderer());
	result |= Check(state != 0,
		"off-owner aggregate fixture retains its owner state for drain");

	{
		rts::render::BufferDescriptor bufferDescriptor;
		bufferDescriptor.byteCount = 16;
		bufferDescriptor.stride = 4;
		bufferDescriptor.binding = rts::render::RENDER_BUFFER_VERTEX;
		bufferDescriptor.usage = rts::render::RENDER_USAGE_DEFAULT;
		rts::render::NativeW3DBufferOwner buffer;
		result |= Check(buffer.Create(bufferDescriptor) ==
			rts::render::RENDER_RESULT_OK,
			"off-owner fixture creates a surviving native buffer");

		rts::render::TextureDescriptor textureDescriptor;
		textureDescriptor.width = 2;
		textureDescriptor.height = 2;
		textureDescriptor.mipCount = 1;
		textureDescriptor.arrayCount = 1;
		textureDescriptor.dimension = rts::render::RENDER_TEXTURE_2D;
		textureDescriptor.format = rts::render::RENDER_FORMAT_B8G8R8A8_UNORM;
		textureDescriptor.binding = rts::render::RENDER_TEXTURE_SHADER_RESOURCE;
		textureDescriptor.usage = rts::render::RENDER_USAGE_DEFAULT;
		static const unsigned char texturePixels[16] = {
			0xff, 0x00, 0xff, 0xff, 0x00, 0x00, 0x00, 0xff,
			0x00, 0x00, 0x00, 0xff, 0xff, 0x00, 0xff, 0xff };
		rts::render::TextureSubresourceData subresource;
		subresource.data = texturePixels;
		subresource.rowPitch = 8;
		subresource.slicePitch = sizeof(texturePixels);
		rts::render::NativeW3DTextureOwner texture;
		rts::render::NativeW3DTextureCandidate candidate;
		result |= Check(texture.CreateCandidate(textureDescriptor, &subresource,
			1, &candidate) == rts::render::RENDER_RESULT_OK &&
			texture.PublishCandidate(&candidate, texture.PublicationGeneration()) ==
				rts::render::RENDER_RESULT_OK,
			"off-owner fixture creates a surviving native texture");

		DestroyAggregateRequest request;
		request.owner = aggregate;
		HANDLE destroyThread = CreateThread(0, 0, DestroyAggregateFromWorker,
			&request, 0, 0);
		result |= Check(destroyThread != 0,
			"off-owner aggregate fixture starts worker destruction");
		if (destroyThread != 0)
		{
			WaitForSingleObject(destroyThread, INFINITE);
			CloseHandle(destroyThread);
		}
		result |= Check(request.owner == 0,
			"off-owner aggregate fixture destroys on the worker");

		void *lockedBytes = 0;
		const rts::render::RenderResult lockResult = buffer.Lock(0, 4,
			rts::render::RENDER_BUFFER_UPDATE_PRESERVE, &lockedBytes);
		rts::render::NativeW3DTextureHandle sampledTexture;
		const rts::render::RenderResult sampleResult =
			texture.AcquireForSampling(&sampledTexture);
		result |= Check(lockResult == rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			lockedBytes == 0 &&
			sampleResult != rts::render::RENDER_RESULT_OK &&
			!sampledTexture.isValid(),
			"surviving native owners fail closed after aggregate destruction");
		result |= Check(buffer.Reset() == rts::render::RENDER_RESULT_OK,
			"surviving native buffer releases its transferred ticket");
	}

	if (state != 0)
	{
		unsigned int drained = 0;
		result |= Check(state->DrainCleanup(0, &drained) ==
			rts::render::RENDER_RESULT_OK && drained != 0,
			"off-owner aggregate fallback cleanup drains on its owner");
		state->Release();
	}

	NativeW3D2 replacement;
	const rts::render::RenderResult replacementResult = replacement.Initialize(
		window, descriptor);
	result |= Check(replacementResult == rts::render::RENDER_RESULT_OK,
		"native resource publications rebind after off-owner destruction");
	if (replacementResult == rts::render::RENDER_RESULT_OK)
	{
		result |= Check(replacement.Shutdown() == rts::render::RENDER_RESULT_OK,
			"replacement aggregate shuts down after publication rebind");
	}
	return result;
}


// The owner is idle while each foreign call runs; join before reading either
// the result or the hint. Re-arm after the first probe so a failed Begin does
// not mask an independently broken End.
int TestRigidDrawScopeOwnerThread(HWND window)
{
	using namespace rts::render;
	NativeW3D2 owner;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;
	const RenderResult initialized = owner.Initialize(window, descriptor);
	if (initialized == RENDER_RESULT_UNSUPPORTED) return 77;
	if (initialized != RENDER_RESULT_OK)
		return Check(false, "rigid scope fixture initializes production owner");
	if (!owner.Renderer().SupportsRigidInstancing())
	{
		const RenderResult shutdown = owner.Shutdown();
		if (shutdown != RENDER_RESULT_OK)
			return Check(false, "unsupported rigid scope fixture shuts down");
		std::fprintf(stderr, "SKIP: rigid instancing unavailable for owner scope probe\n");
		return 77;
	}
	const RenderResult frame = owner.Renderer().BeginFrame();
	if (frame != RENDER_RESULT_OK)
	{
		(void)owner.Shutdown();
		return Check(false, "rigid scope fixture opens a frame");
	}

	int geometry = 0, category = 0, foreignGeometry = 0, foreignCategory = 0;
	int result = Check(owner.Resources().IsOwnerThread() &&
		owner.BeginGameRigidDrawScope(&geometry, &category) == RENDER_RESULT_OK &&
		NativeW3DRecoveryTestAccess::HasRigidHint(&owner, true, &geometry, &category),
		"owner opens a valid rigid hint");
#ifdef _WIN64
	RenderResult foreignWorld = RENDER_RESULT_OK, foreignMesh = RENDER_RESULT_OK;
	std::thread foreign([&]() {
		foreignWorld = owner.SetGameWorldMatrix(RenderMatrix4());
		foreignMesh = owner.SubmitGameMesh(0, 0, 1, 0, 3);
	});
	foreign.join();
	result |= Check(foreignWorld == RENDER_RESULT_INVALID_ARGUMENT &&
		foreignMesh == RENDER_RESULT_INVALID_ARGUMENT &&
		NativeW3DRecoveryTestAccess::HasRigidHint(&owner, true, &geometry, &category),
		"foreign typed mesh commands cannot mutate the rigid hint");
#endif
	RenderResult foreignBegin = RENDER_RESULT_OK;
	bool beginJoined = false;
	try
	{
		std::thread worker([&]() {
			foreignBegin = owner.BeginGameRigidDrawScope(&foreignGeometry, &foreignCategory);
		});
		worker.join();
		beginJoined = true;
	}
	catch (...) {}
	result |= Check(beginJoined && foreignBegin == RENDER_RESULT_UNSUPPORTED &&
		NativeW3DRecoveryTestAccess::HasRigidHint(&owner, true, &geometry, &category),
		"foreign Begin is rejected without changing the active owner hint");

	result |= Check(owner.BeginGameRigidDrawScope(&geometry, &category) == RENDER_RESULT_OK &&
		NativeW3DRecoveryTestAccess::HasRigidHint(&owner, true, &geometry, &category),
		"owner reopens the rigid hint before the foreign End probe");
	bool endJoined = false;
	try
	{
		std::thread worker([&]() { owner.EndGameRigidDrawScope(); });
		worker.join();
		endJoined = true;
	}
	catch (...) {}
	result |= Check(endJoined &&
		NativeW3DRecoveryTestAccess::HasRigidHint(&owner, true, &geometry, &category),
		"foreign End leaves the active owner hint untouched");
	owner.EndGameRigidDrawScope();
	result |= Check(NativeW3DRecoveryTestAccess::HasRigidHint(&owner, false, 0, 0),
		"owner End clears the rigid hint and its identities");

	const RenderResult end = owner.Renderer().EndFrame(false);
	const RenderResult finalized = end == RENDER_RESULT_OK ?
		owner.Renderer().FinalizeEndedFrame(false) : end;
	const RenderResult drained = owner.Renderer().DrainThreaded();
	result |= Check(end == RENDER_RESULT_OK && finalized == RENDER_RESULT_OK &&
		drained == RENDER_RESULT_OK, "rigid scope fixture closes its frame");
	result |= Check(owner.Shutdown() == RENDER_RESULT_OK,
		"rigid scope fixture shuts down");
	return result;
}

int TestCompactShadowVolumeCommand(HWND window, bool requireImmutable = false, int joinMode = -1,
	bool expectStream = false, int packMode = -1, int drawMode = -1)
{
#ifndef _WIN64
	if (requireImmutable) return Check(false, "immutable shadows require the x64 backend");
#endif
#if !defined(_WIN64) || (!defined(_CPPRTTI) && !defined(__cpp_rtti))
	if (joinMode >= 0) return 77;
#endif
	using namespace rts::render;
#ifdef _WIN64
	CountingResizeHook recoveryHook; // Outlive the owner even on a failed rebuild.
#endif
	NativeW3D2 owner;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;
	const RenderResult initialized = owner.Initialize(window, descriptor);
	if (initialized == RENDER_RESULT_UNSUPPORTED) return 77;
	int result = Check(initialized == RENDER_RESULT_OK,
		"shadow command fixture initializes its production owner");
	if (result) return result;

	struct Position { float x, y, z; };
	const Position vertices[6] = {
		{ 0.0f, -0.8f, 0 }, { 0.15f, 0.8f, 0 }, { 0.3f, -0.8f, 0 },
		{ -0.9f, -0.8f, 0 }, { -0.5f, 0.8f, 0 }, { -0.1f, -0.8f, 0 }
	};
	const unsigned short indices[6] = { 0, 0, 0, 0, 1, 2 };
	struct RigidVertex { float x, y, z, nx, ny, nz, u, v; };
	const RigidVertex rigidVertices[3] = {
		{ -0.9f, -0.8f, 0, 0, 0, 1, 0, 0 },
		{ -0.5f,  0.8f, 0, 0, 0, 1, 0, 0 },
		{ -0.1f, -0.8f, 0, 0, 0, 1, 0, 0 }
	};
	BufferDescriptor buffer;
	buffer.byteCount = sizeof(vertices);
	buffer.stride = sizeof(Position);
	buffer.binding = RENDER_BUFFER_VERTEX;
	buffer.usage = RENDER_USAGE_DEFAULT;
	GpuHandle vb, ib, rigidVb;
	const RenderResult createVb = owner.Resources().CreateBuffer(buffer, vertices,
		sizeof(vertices), &vb);
	buffer.byteCount = sizeof(indices);
	buffer.stride = sizeof(unsigned short);
	buffer.binding = RENDER_BUFFER_INDEX;
	const RenderResult createIb = owner.Resources().CreateBuffer(buffer, indices,
		sizeof(indices), &ib);
	buffer.byteCount = sizeof(rigidVertices);
	buffer.stride = sizeof(RigidVertex);
	buffer.binding = RENDER_BUFFER_VERTEX;
	const RenderResult createRigid = owner.Resources().CreateBuffer(buffer,
		rigidVertices, sizeof(rigidVertices), &rigidVb);
	result |= Check(sizeof(Position) == 12U && sizeof(RigidVertex) == 32U &&
		createVb == RENDER_RESULT_OK && createIb == RENDER_RESULT_OK &&
		createRigid == RENDER_RESULT_OK, "shadow command creates distinct XYZ, R16 and rigid buffers");
	if (result)
	{
		if (vb.isValid()) (void)owner.Resources().Destroy(vb);
		if (ib.isValid()) (void)owner.Resources().Destroy(ib);
		if (rigidVb.isValid()) (void)owner.Resources().Destroy(rigidVb);
		(void)owner.Shutdown();
		return result;
	}

	ResetTrackedLegacyState();
	LegacyPipelineState pipeline;
	pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
	pipeline.depthStencil.depthEnable = false;
	pipeline.depthStencil.depthWrite = false;
	pipeline.textureStages[0].colorOperation = RENDER_TEXTURE_OP_SELECT_ARGUMENT_1;
	pipeline.textureStages[0].colorArgument1 = RENDER_TEXTURE_ARG_TEXTURE_FACTOR;
	pipeline.textureStages[0].alphaOperation = RENDER_TEXTURE_OP_SELECT_ARGUMENT_1;
	pipeline.textureStages[0].alphaArgument1 = RENDER_TEXTURE_ARG_TEXTURE_FACTOR;
	pipeline.textureFactor = 0xff00ff00U;
	TrackLegacyPipelineState(pipeline);
	auto begin = [&]() {
		return owner.Renderer().BeginFrame() == RENDER_RESULT_OK &&
			owner.Renderer().SetViewport(RenderViewport(0, 0, 64, 64, 0, 1)) == RENDER_RESULT_OK &&
			owner.Renderer().ClearExternal(RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH,
				RenderFloat4(), 1, 0) == RENDER_RESULT_OK;
	};
	auto capture = [&]() {
		owner.RequestGameBackBufferCapture();
		GameRenderCommand end = {};
		end.type = GAME_RENDER_COMMAND_END_RENDER;
		end.value0 = 1;
		return owner.ExecuteGameRenderCommand(end) == RENDER_RESULT_OK &&
			owner.ConsumeGameBackBufferCaptureSuccess();
	};
	GameRenderCommand shadow = {};
	shadow.type = GAME_RENDER_COMMAND_DRAW_SHADOW_VOLUME;
	shadow.resource0.index = vb.index();
	shadow.resource0.generation = vb.generation();
	shadow.resource1.index = ib.index();
	shadow.resource1.generation = ib.generation();
	RenderMatrix4 world;
	world.values[12] = 0.125f;
	shadow.input = &world;
	shadow.inputBytes = sizeof(world);
	shadow.value0 = 3; shadow.value1 = 1; shadow.value2 = 0; shadow.value3 = 3;
	shadow.signedValue0 = 3;
	std::remove("D3D11RendererCapture.tga");
	result |= Check(begin(), "shadow command begins a clean frame");
	// If the backend supports rigid batching, leave a green draw pending. The
	// red shadow draw overlaps it and must be emitted after that prefix.
	const bool rigidSupported = owner.Renderer().SupportsRigidInstancing();
	if (joinMode >= 0)
		result |= Check(rigidSupported && owner.Renderer().IsThreaded(),
			"rigid join comparison requires a threaded device with instancing");
	if (rigidSupported)
	{
		GameRenderCommand bind = {};
		bind.type = GAME_RENDER_COMMAND_SET_VERTEX_BUFFER;
		bind.resource0.index = rigidVb.index();
		bind.resource0.generation = rigidVb.generation();
		bind.value0 = GAME_VERTEX_XYZNUV1; bind.value1 = sizeof(RigidVertex);
		const RenderResult bindVb = owner.ExecuteGameRenderCommand(bind);
		bind = {};
		bind.type = GAME_RENDER_COMMAND_SET_INDEX_BUFFER;
		bind.resource0.index = ib.index(); bind.resource0.generation = ib.generation();
		bind.value0 = RENDER_FORMAT_R16_UINT;
		const RenderResult bindIb = owner.ExecuteGameRenderCommand(bind);
		const RenderResult scope = owner.BeginGameRigidDrawScope(&vertices, &indices);
		GameRenderCommand rigid = {};
		rigid.type = GAME_RENDER_COMMAND_DRAW_TRIANGLES;
		rigid.value0 = 3; rigid.value1 = 1; rigid.value3 = 3;
		result |= Check(bindVb == RENDER_RESULT_OK && bindIb == RENDER_RESULT_OK &&
			scope == RENDER_RESULT_OK && owner.ExecuteGameRenderCommand(rigid) == RENDER_RESULT_OK &&
			NativeW3DRecoveryTestAccess::PendingRigidDraws(&owner) == 1,
			"shadow command fixture queues an eligible rigid prefix");
#ifdef _WIN64
		rigid.type = GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES;
		rigid.value4 = 0;
		result |= Check(owner.ExecuteGameRenderCommand(rigid) == RENDER_RESULT_OK &&
			NativeW3DRecoveryTestAccess::PendingRigidDraws(&owner) == 2,
			"mesh base vertex command extends an identical pending rigid draw");
		result |= Check(owner.SetGameWorldMatrix(RenderMatrix4()) == RENDER_RESULT_OK &&
			owner.SubmitGameMesh(0, 3, 1, 0, 3) == RENDER_RESULT_OK &&
			NativeW3DRecoveryTestAccess::PendingRigidDraws(&owner) == 3,
			"typed world and mesh commands retain the accepting rigid prefix");
		if (owner.Renderer().IsThreaded())
			result |= Check(NativeW3DRecoveryTestAccess::CheckPinnedRigidPrefix(owner, &vertices, &indices),
				"pinned rigid append requires current ownership, health, geometry and lighting");
		if (joinMode >= 0 || !owner.Renderer().IsThreaded())
			result |= Check(NativeW3DRecoveryTestAccess::CheckJoinedRigidPrefix(
				owner, &vertices, &indices, joinMode == 1, expectStream),
				"joined mesh checks live ownership and failure state, retains base and retires every hint");
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__))
		if (packMode >= 0)
			result |= Check(NativeW3DRecoveryTestAccess::CheckPackedPrefixes(
				owner, &vertices, &indices, packMode == 1, drawMode),
				"packed rigid starts and transitions preserve the lease, hint, retained base and draw count");
		else
#endif
		{
			// The first typed command after a lighting boundary captures a new
			// prefix even when only an unused light changes. Follow with a normal
			// append and an enveloped command to exercise both admission routes.
			LegacyLightState unused;
			unused.phi = 0.125f;
			result |= Check(TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, unused) &&
				owner.SubmitGameMesh(0, 3, 1, 0, 3) == RENDER_RESULT_OK &&
				NativeW3DRecoveryTestAccess::PendingRigidDraws(&owner) == 1 &&
				owner.SubmitGameMesh(0, 3, 1, 0, 3) == RENDER_RESULT_OK &&
				NativeW3DRecoveryTestAccess::PendingRigidDraws(&owner) == 2,
				"bound typed mesh captures the new state before appending");
			result |= Check(TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, LegacyLightState()) &&
				owner.ExecuteGameRenderCommand(rigid) == RENDER_RESULT_OK &&
				NativeW3DRecoveryTestAccess::PendingRigidDraws(&owner) == 1 &&
				owner.SubmitGameMesh(0, 3, 1, 0, 3) == RENDER_RESULT_OK &&
				owner.SubmitGameMesh(0, 3, 1, 0, 3) == RENDER_RESULT_OK &&
				NativeW3DRecoveryTestAccess::PendingRigidDraws(&owner) == 3,
				"enveloped mesh restores the rigid prefix before the shadow barrier");
		}
#endif
	}
	pipeline.textureFactor = 0xffff0000U;
	pipeline.vertexProgram = RENDER_LEGACY_VERTEX_TREES;
	TrackLegacyPipelineState(pipeline);
	const RenderResult first = owner.ExecuteGameRenderCommand(shadow);
	LegacyLogicalState tracked;
	result |= Check(first == RENDER_RESULT_OK && GetTrackedLegacyLogicalState(&tracked) &&
		std::memcmp(tracked.constants.world.values, world.values, sizeof(world.values)) == 0 &&
		tracked.pipeline.vertexProgram == RENDER_LEGACY_VERTEX_FIXED_FUNCTION &&
		NativeW3DRecoveryTestAccess::HasShadowBindings(&owner, vb, ib, 3) &&
		(!rigidSupported || NativeW3DRecoveryTestAccess::PendingRigidDraws(&owner) == 0),
		"shadow command installs world, fixed vertex state and retained XYZ/R16 bindings after the rigid prefix");
	owner.EndGameRigidDrawScope();
	result |= Check(capture() && HasNativeCapturePixel(16, 32, 0, 0, 255) &&
		HasNativeCapturePixel(48, 32, 0, 0, 0),
		"shadow command renders its nonzero index/base offsets after the rigid prefix");

	pipeline.vertexProgram = RENDER_LEGACY_VERTEX_FIXED_FUNCTION;
	pipeline.textureFactor = 0xff00ff00U;
	TrackLegacyPipelineState(pipeline);
	GameRenderCommand ordinary = {};
	ordinary.type = GAME_RENDER_COMMAND_DRAW_TRIANGLES;
	ordinary.value0 = 3; ordinary.value1 = 1; ordinary.value2 = 0; ordinary.value3 = 3;
	result |= Check(begin() && owner.ExecuteGameRenderCommand(ordinary) == RENDER_RESULT_OK &&
		capture() && HasNativeCapturePixel(16, 32, 0, 255, 0),
		"later ordinary draw uses the shadow command's retained buffers and base vertex");

#ifdef _WIN64
	{
		// No producer upload or buffer bind. A rejected stencil-only run must
		// leave world untouched. An accepted one sets the final world while
		// retaining the buffers and nonzero base used by the next normal draw.
		GpuHandle texture;
		if (requireImmutable)
		{
			result |= Check(owner.Renderer().IsThreaded() &&
				NativeW3DRecoveryTestAccess::SupportsImmutableShadows(owner.Renderer()),
				"opted-in threaded backend must expose the immutable geometry stream");
			const unsigned int magenta = 0xffff00ffU;
			TextureDescriptor desc;
			desc.width = desc.height = desc.mipCount = desc.arrayCount = 1;
			desc.dimension = RENDER_TEXTURE_2D;
			desc.format = RENDER_FORMAT_B8G8R8A8_UNORM;
			desc.binding = RENDER_TEXTURE_SHADER_RESOURCE;
			desc.usage = RENDER_USAGE_IMMUTABLE;
			TextureSubresourceData texel;
			texel.data = &magenta;
			texel.rowPitch = texel.slicePitch = sizeof(magenta);
			result |= Check(owner.Resources().CreateTexture(desc, &texel, 1, &texture) == RENDER_RESULT_OK,
				"create a non-null texture for the immutable shadow continuation");
		}
		const auto block = ImmutableShadowGeometry::Create(vertices, 3, indices + 3, 3);
		const ImmutableShadowDraw draws[2] = {
			{block, {1,0,0,0, 0,1,0,0, 0,0,1,0}},
			{block, {1,0,0,1.125f, 0,1,0,0, 0,0,1,0}}
		};
		const bool began = block && begin();
		if (requireImmutable)
		{
			const GameRenderHandle handle = {texture.index(), texture.generation()};
			result |= Check(began && texture.isValid() && owner.BindGameTexture(0, handle) == RENDER_RESULT_OK,
				"bind the continuation texture before the immutable draw");
		}
		result |= Check(began && !TryDrawGameImmutableShadowBatch(draws, 2) &&
			GetTrackedLegacyLogicalState(&tracked) &&
			std::memcmp(&tracked.constants.world, &world, sizeof(world)) == 0 &&
			NativeW3DRecoveryTestAccess::HasShadowBindings(&owner, vb, ib, 3),
			"immutable color draw rejects before changing retained bindings or world");
		LegacyPipelineState stencil = pipeline;
		stencil.depthStencil.stencilEnable = true;
		stencil.blend.colorWriteMask = 0;
		TrackLegacyPipelineState(stencil);
		const bool expectDraw = requireImmutable ||
			NativeW3DRecoveryTestAccess::SupportsImmutableShadows(owner.Renderer());
		const RenderMatrix4 expected = expectDraw ? ImmutableShadowWorld(draws[1]) : world;
		result |= Check(began && TryDrawGameImmutableShadowBatch(draws, 2) == expectDraw &&
			GetTrackedLegacyLogicalState(&tracked) && (!requireImmutable || tracked.texturePresenceMask == 1U) &&
			std::memcmp(&tracked.constants.world, &expected, sizeof(expected)) == 0 &&
			NativeW3DRecoveryTestAccess::HasShadowBindings(&owner, vb, ib, 3),
			"immutable stencil draw publishes its final transform only after admission");
		if (block) block->Release();
		LegacyPipelineState continuation = pipeline;
		if (requireImmutable)
		{
			// Sample the retained 1x1 texture, not the green texture factor.
			continuation.textureStages[0].colorArgument1 = RENDER_TEXTURE_ARG_TEXTURE;
			continuation.textureStages[0].alphaArgument1 = RENDER_TEXTURE_ARG_TEXTURE;
		}
		TrackLegacyPipelineState(continuation);
		result |= Check(began && owner.ExecuteGameRenderCommand(ordinary) == RENDER_RESULT_OK &&
			capture() && HasNativeCapturePixel(expectDraw ? 48 : 16, 32,
				requireImmutable ? 255 : 0, requireImmutable ? 0 : 255, requireImmutable ? 255 : 0) &&
			HasNativeCapturePixel(expectDraw ? 16 : 48, 32, 0, 0, 0),
			"ordinary draw uses retained XYZ/R16 buffers, texture and final world");
		if (requireImmutable)
		{
			const GameRenderHandle none = {};
			result |= Check(owner.BindGameTexture(0, none) == RENDER_RESULT_OK &&
				owner.Resources().Destroy(texture), "release the continuation texture");
			TrackLegacyPipelineState(pipeline);
		}
		result |= Check(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values), "restore original world");
	}

	// Color writes deliberately reject the stencil-only shader. The ordinary
	// fallback must still issue both volumes with distinct transforms, then
	// leave the last retained world and base vertex available to its successor.
	RenderShadowVolume volumes[2] = {};
	volumes[0].world.values[12] = 0.35f;
	volumes[1].world = world;
	volumes[1].vertexStart = 3;
	for (unsigned int i = 0; i < 2; ++i)
		volumes[i].vertexCount = volumes[i].indexCount = volumes[i].indexStart = 3;
	GameRenderCommand group = shadow;
	group.type = GAME_RENDER_COMMAND_DRAW_SHADOW_BATCH;
	group.value4 = 2;
	group.input = volumes;
	group.inputBytes = sizeof(volumes);
	result |= Check(begin() && owner.ExecuteGameRenderCommand(group) == RENDER_RESULT_OK &&
		NativeW3DRecoveryTestAccess::HasShadowBindings(&owner, vb, ib, 3) &&
		GetTrackedLegacyLogicalState(&tracked) &&
		std::memcmp(&tracked.constants.world, &world, sizeof(world)) == 0 &&
		capture() && HasNativeCapturePixel(16, 32, 0, 255, 0) &&
		HasNativeCapturePixel(48, 32, 0, 255, 0),
		"shadow batch fallback preserves both worlds and the final retained bindings");

	// Fence a faulted copy, leaving the threaded producer frame open. Enter
	// the owner directly to model removal after the client's readiness check.
	// Neither a polling loop nor an actual adapter reset is needed.
	auto recoverOnDraw = [&](bool compact) {
		RenderBackBufferInfo info;
		if (!owner.Renderer().IsThreaded() ||
			owner.GetGameRenderTargetInfo(&info) != RENDER_RESULT_OK)
			return false;
		TextureDescriptor texture;
		texture.width = info.width;
		texture.height = info.height;
		texture.mipCount = texture.arrayCount = 1;
		texture.dimension = RENDER_TEXTURE_2D;
		texture.format = info.format;
		texture.binding = RENDER_TEXTURE_SHADER_RESOURCE;
		texture.usage = RENDER_USAGE_DEFAULT;
		GpuHandle target;
		if (owner.Resources().CreateTexture(texture, 0, 0, &target) != RENDER_RESULT_OK)
			return false;

		auto prepare = [&]() {
			if (compact) return true;
			GameRenderCommand index = {}, transform = {}, vertex = {};
			index.type = GAME_RENDER_COMMAND_SET_INDEX_BUFFER;
			index.resource0 = shadow.resource1;
			index.value0 = RENDER_FORMAT_R16_UINT;
			index.signedValue0 = shadow.signedValue0;
			transform.type = GAME_RENDER_COMMAND_SET_TRANSFORM;
			transform.value0 = LEGACY_TRANSFORM_WORLD;
			transform.input = &world;
			transform.inputBytes = sizeof(world);
			vertex.type = GAME_RENDER_COMMAND_SET_VERTEX_BUFFER;
			vertex.resource0 = shadow.resource0;
			vertex.value0 = GAME_VERTEX_XYZ;
			vertex.value1 = sizeof(Position);
			return owner.ExecuteGameRenderCommand(index) == RENDER_RESULT_OK &&
				owner.ExecuteGameRenderCommand(transform) == RENDER_RESULT_OK &&
				owner.ExecuteGameRenderCommand(vertex) == RENDER_RESULT_OK;
		};
		const GameRenderCommand &draw = compact ? shadow : ordinary;
		recoveryHook.releaseCalls = recoveryHook.reacquireCalls = 0;
		owner.SetGameCleanupHook(&recoveryHook);
		if (NativeW3DRecoveryTestAccess::ConfigureResourceFault(&owner.Renderer(),
			RENDER_RESOURCE_FAULT_TEXTURE_COPY_AFTER_ISSUE, 1,
			RENDER_RESULT_DEVICE_REMOVED) != RENDER_RESULT_OK || !begin() || !prepare())
			return false;
		const NativeW3DSubmissionSequence sequence = owner.Renderer().CurrentThreadedFrameSequence();
		NativeW3DGpuContentLease lease;
		if (Check(sequence != 0 && owner.Resources().CopyActiveColorTargetToTexture(target, &lease) ==
			RENDER_RESULT_DEVICE_REMOVED && !lease.isValid() && !owner.IsOperational() &&
			owner.Renderer().IsFrameOpen() && owner.Renderer().CurrentThreadedFrameSequence() == sequence &&
			recoveryHook.releaseCalls == 0 && recoveryHook.reacquireCalls == 0,
			"copy fence reports removal without sealing the frame or invoking cleanup"))
			return false;

		// The stale draw must service recovery itself, then reject the now
		// closed frame. Check the callbacks before any other service boundary.
		if (Check(owner.ExecuteGameRenderCommand(draw) == RENDER_RESULT_INVALID_ARGUMENT &&
			recoveryHook.releaseCalls == 1 && recoveryHook.reacquireCalls == 1 &&
			owner.IsOperational() && !owner.Renderer().IsFrameOpen() &&
			owner.Renderer().CurrentThreadedFrameSequence() == 0 &&
			owner.Renderer().LastThreadedSubmissionSequence() == sequence,
			"shadow draw seals the removed frame and completes both resource callbacks"))
			return false;

		// The title may still traverse the second stencil pass. Even with
		// surviving bindings, recovery cannot resume or present this frame.
		GameRenderCommand visibleEnd = {};
		visibleEnd.type = GAME_RENDER_COMMAND_END_RENDER;
		visibleEnd.value0 = 1;
		if (Check(prepare() && owner.ExecuteGameRenderCommand(draw) == RENDER_RESULT_INVALID_ARGUMENT &&
			owner.ExecuteGameRenderCommand(visibleEnd) == RENDER_RESULT_INVALID_ARGUMENT &&
			!owner.Renderer().IsFrameOpen() && owner.Renderer().CurrentThreadedFrameSequence() == 0 &&
			owner.Renderer().LastThreadedSubmissionSequence() == sequence,
			"later shadow draws and visible end cannot submit a second packet for the removed frame"))
			return false;
		if (Check(owner.BeginGameDisplayIteration() == RENDER_RESULT_DEVICE_REMOVED &&
			owner.BeginGameDisplayIteration() == RENDER_RESULT_OK &&
			recoveryHook.releaseCalls == 1 && recoveryHook.reacquireCalls == 1,
			"the next boundary reports removal once without repeating cleanup"))
			return false;
		owner.SetGameCleanupHook(0);
		pipeline.textureFactor = compact ? 0xffff0000U : 0xff00ff00U;
		TrackLegacyPipelineState(pipeline);
		std::remove("D3D11RendererCapture.tga");
		return owner.Resources().Destroy(target) && begin() && prepare() &&
			owner.ExecuteGameRenderCommand(draw) == RENDER_RESULT_OK &&
			NativeW3DRecoveryTestAccess::HasShadowBindings(&owner, vb, ib, 3) &&
			capture() && HasNativeCapturePixel(16, 32, 0, compact ? 0 : 255, compact ? 255 : 0);
	};
	result |= Check(recoverOnDraw(true), "compact shadow draw services open-frame removal and renders again");
	if (!result)
		result |= Check(recoverOnDraw(false), "ordinary shadow draw services open-frame removal and renders again");
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__))
	if (!result && drawMode >= 0)
	{
		// Start each comparison with the same initialized R16/XYZNUV1 pair.
		// The following shadow sequence installs its own retained bindings.
		const auto mixed = [&](bool lit, bool badTail) {
			GameRenderCommand vertex = {}, index = {};
			vertex.type = GAME_RENDER_COMMAND_SET_VERTEX_BUFFER;
			vertex.resource0.index = rigidVb.index();
			vertex.resource0.generation = rigidVb.generation();
			vertex.value0 = GAME_VERTEX_XYZNUV1;
			vertex.value1 = sizeof(RigidVertex);
			index.type = GAME_RENDER_COMMAND_SET_INDEX_BUFFER;
			index.resource0 = shadow.resource1;
			index.value0 = RENDER_FORMAT_R16_UINT;
			return begin() && owner.ExecuteGameRenderCommand(vertex) == RENDER_RESULT_OK &&
				owner.ExecuteGameRenderCommand(index) == RENDER_RESULT_OK &&
				NativeW3DRecoveryTestAccess::CheckMixedDrawStream(owner, &vertices, &indices,
					drawMode == 1, lit, badTail);
		};
		const auto rendered = [&](bool lit) {
			return mixed(lit, false) && capture() && HasNativeCapturePixel(16, 32, 0, 255, 0) &&
				HasNativeCapturePixel(48, 32, 0, 255, 0) && HasNativeCapturePixel(32, 32, 0, 0, 0);
		};
		result |= Check(rendered(false), "one pin preserves both worlds across mixed ranges");
		if (!result)
			result |= Check(rendered(true), "one pin preserves both worlds across a warmed light promotion");
		if (!result)
		{
			GameRenderCommand end = {};
			end.type = GAME_RENDER_COMMAND_END_RENDER;
			const bool rejected = mixed(true, true);
			const auto sequence = owner.Renderer().CurrentThreadedFrameSequence();
			result |= Check(rejected && sequence && owner.ExecuteGameRenderCommand(end) ==
				RENDER_RESULT_INVALID_ARGUMENT && !owner.Renderer().IsFrameOpen() &&
				owner.Renderer().LastThreadedSubmissionSequence() == sequence &&
				owner.Renderer().DrainThreaded() == RENDER_RESULT_INVALID_ARGUMENT &&
				owner.BeginGameDisplayIteration() == RENDER_RESULT_INVALID_ARGUMENT &&
				owner.BeginGameDisplayIteration() == RENDER_RESULT_OK,
				"invalid tail latches without replay, closes one failed frame and recovers");
		}
	}
#endif
	if (result)
	{
		(void)owner.Shutdown();
		return result;
	}
#endif

	// A/B/A uses the same non-world state but distinct worlds. The third
	// draw uses the other triangle in the same buffers, so its visible pixel
	// proves both its world override and its base-vertex suffix were retained.
	const RenderMatrix4 worldA = world;
	pipeline.textureFactor = 0xffff0000U;
	TrackLegacyPipelineState(pipeline);
	const bool sequenceBegan = begin();
	auto drawShadow = [&](float x, int base) {
		world.values[12] = x;
		shadow.signedValue0 = base;
		return sequenceBegan && owner.ExecuteGameRenderCommand(shadow) == RENDER_RESULT_OK &&
			GetTrackedLegacyLogicalState(&tracked) &&
			tracked.pipeline.vertexProgram == RENDER_LEGACY_VERTEX_FIXED_FUNCTION &&
			tracked.pipeline.textureFactor == pipeline.textureFactor &&
			std::memcmp(tracked.constants.world.values, world.values, sizeof(world.values)) == 0 &&
			NativeW3DRecoveryTestAccess::HasShadowBindings(&owner, vb, ib, base);
	};
	const bool drawA = drawShadow(worldA.values[12], 3);
	const bool drawB = drawShadow(worldA.values[12] + 1.0f, 3);
	const bool drawAgainA = drawShadow(worldA.values[12], 0);
	pipeline.textureFactor = 0xff00ff00U;
	TrackLegacyPipelineState(pipeline);
	const bool changed = drawShadow(worldA.values[12], 3);
	const bool sequenceCaptured = sequenceBegan && capture();
	result |= Check(drawA && drawB && drawAgainA && changed && sequenceCaptured &&
		HasNativeCapturePixel(16, 32, 0, 255, 0) &&
		HasNativeCapturePixel(48, 32, 0, 0, 255) &&
		HasNativeCapturePixel(40, 32, 0, 0, 255),
		"queued shadow A/B/A worlds, geometry suffix, changed pipeline and retained bindings");

#ifdef _WIN64
	// Simulate a producer-side nested command while an outer draw owns the
	// snapshot. The nested command must use an owned value, not alter the lease.
	{
		LegacyShadowSnapshot outer;
		const LegacyLogicalState *leased = outer.TryAcquire();
		const LegacyLogicalState before = leased ? *leased : LegacyLogicalState();
		const unsigned long long identity = leased ? LegacyShadowSnapshot::NonWorldIdentity(*leased) : 0;
		world.values[12] = worldA.values[12] + 1.0f;
		const bool nestedBegan = begin();
		const RenderResult nested = nestedBegan ? owner.ExecuteGameRenderCommand(shadow) : RENDER_RESULT_FAILED;
		const bool preserved = leased && identity != 0 &&
			LegacyShadowSnapshot::NonWorldIdentity(*leased) == identity &&
			rigid_instancing_detail::Equal(*leased, before) &&
			std::memcmp(leased->constants.world.values, before.constants.world.values, sizeof(world.values)) == 0 &&
			GetTrackedLegacyLogicalState(&tracked) &&
			std::memcmp(tracked.constants.world.values, world.values, sizeof(world.values)) == 0 &&
			NativeW3DRecoveryTestAccess::HasShadowBindings(&owner, vb, ib, 3);
		const bool nestedCaptured = nestedBegan && capture();
		result |= Check(nestedBegan && nested == RENDER_RESULT_OK && preserved && nestedCaptured &&
			HasNativeCapturePixel(16, 32, 0, 0, 0) &&
			HasNativeCapturePixel(48, 32, 0, 255, 0),
			"nested shadow command owns its live world without modifying the outer lease");
	}
	world = worldA;
	result |= Check(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values),
		"restore shadow world after the nested command");
#endif

	for (unsigned int invalid = 0; invalid != 5; ++invalid)
	{
		GameRenderCommand bad = shadow;
		bad.signedValue0 = 0;
		RenderMatrix4 malformed = world;
		if (invalid == 0) { malformed.values[0] = std::numeric_limits<float>::quiet_NaN(); bad.input = &malformed; }
		if (invalid == 1) { bad.resource0 = shadow.resource1; bad.resource1 = shadow.resource0; }
		if (invalid == 2) bad.inputBytes = sizeof(world) - 1U;
		if (invalid == 3) ++bad.resource0.generation;
		if (invalid == 4) { bad.resource0.index = rigidVb.index(); bad.resource0.generation = rigidVb.generation(); }
		const bool began = begin();
		const RenderResult rejected = began ? owner.ExecuteGameRenderCommand(bad) : RENDER_RESULT_FAILED;
		const bool preserved = GetTrackedLegacyLogicalState(&tracked) &&
			std::memcmp(tracked.constants.world.values, world.values, sizeof(world.values)) == 0 &&
			tracked.pipeline.vertexProgram == RENDER_LEGACY_VERTEX_FIXED_FUNCTION &&
			NativeW3DRecoveryTestAccess::HasShadowBindings(&owner, vb, ib, 3);
		const RenderResult ended = began ? owner.Renderer().EndFrame(false) : RENDER_RESULT_FAILED;
		result |= Check(began && rejected == RENDER_RESULT_INVALID_ARGUMENT && preserved &&
			ended == RENDER_RESULT_INVALID_ARGUMENT,
			"malformed world, stale or swapped handles and wrong stride preserve retained state");
		(void)owner.Renderer().DrainThreaded();
	}
#ifdef _WIN64
	if (joinMode >= 0)
	{
		const bool began = begin();
		const bool rejected = began && NativeW3DRecoveryTestAccess::CheckJoinedDrawRejection(
			owner, &vertices, &indices, joinMode == 1);
		const RenderResult ended = began ? owner.Renderer().EndFrame(false) : RENDER_RESULT_FAILED;
		result |= Check(rejected && ended == RENDER_RESULT_INVALID_ARGUMENT,
			"an admitted mesh failure records once, retires the hint and fails the frame");
		(void)owner.Renderer().DrainThreaded();
	}
#endif
	const bool recoveredBegin = begin();
	const RenderResult recoveredDraw = recoveredBegin ? owner.ExecuteGameRenderCommand(shadow) : RENDER_RESULT_FAILED;
	const RenderResult recoveredEnd = recoveredBegin ? owner.Renderer().EndFrame(false) : RENDER_RESULT_FAILED;
	result |= Check(recoveredBegin && recoveredDraw == RENDER_RESULT_OK &&
		recoveredEnd == RENDER_RESULT_OK && owner.Renderer().FinalizeEndedFrame(false) == RENDER_RESULT_OK &&
		owner.Renderer().DrainThreaded() == RENDER_RESULT_OK,
		"valid shadow command recovers in a fresh frame after rejection");
	// Completion publication can close the frame between acquisition and
	// submission. Valid setters still take effect before the draw rejects it.
	world.values[12] = -0.375f;
	shadow.signedValue0 = 0;
	TrackLegacyVertexProgram(RENDER_LEGACY_VERTEX_TREES);
	result |= Check(!owner.Renderer().IsFrameOpen() &&
		owner.ExecuteGameRenderCommand(shadow) == RENDER_RESULT_INVALID_ARGUMENT &&
		GetTrackedLegacyLogicalState(&tracked) &&
		std::memcmp(tracked.constants.world.values, world.values, sizeof(world.values)) == 0 &&
		tracked.pipeline.vertexProgram == RENDER_LEGACY_VERTEX_FIXED_FUNCTION &&
		NativeW3DRecoveryTestAccess::HasShadowBindings(&owner, vb, ib, 0),
		"closed frame rejects shadow draw after ordinary setter and barrier semantics");
#ifdef _WIN64
	{
		LegacyShadowSnapshot afterFailure;
		const LegacyLogicalState *leased = afterFailure.TryAcquire();
		result |= Check(leased && LegacyShadowSnapshot::NonWorldIdentity(*leased) != 0 &&
			std::memcmp(leased->constants.world.values, world.values, sizeof(world.values)) == 0,
			"failed closed-frame shadow submission releases its snapshot lease");
	}
#endif
	result |= Check(owner.Resources().Destroy(vb) && owner.Resources().Destroy(ib) &&
		owner.Resources().Destroy(rigidVb), "shadow command fixture releases its buffers");
	std::remove("D3D11RendererCapture.tga");
	ResetTrackedLegacyState();
	result |= Check(owner.Shutdown() == RENDER_RESULT_OK, "shadow command fixture shuts down");
	return result;
}

#ifdef _WIN64
int TestSortedStreakAdmission(HWND window)
{
	using namespace rts::render;
	// Intercept only the queue boundary, leaving the production admission,
	// state capture, binding copies and dispatch in place.
	struct Probe final : NativeW3D2
	{
		unsigned int calls = 0;
		bool verified = true;
		bool leased = false;
		bool rebind = false;
		RenderResult reply = RENDER_RESULT_OK;
		RenderMatrix4 expectedView;
		float xyz[9] = {0,0,0, 1,0,0, 0,1,0};
		unsigned short indices[3] = {0,1,2};
		const GameBoundingSphere sphere{12, 34, 56, 78};

		RenderResult QueueGameSortedTriangles(const LegacyLogicalState &state,
			const NativeDrawPacket &packet, const void *vb, size_t vbBytes,
			const void *ib, size_t ibBytes, const GameBoundingSphere *bounds) override
		{
			++calls;
			const auto identity = LegacyBillboardSnapshot::Identity(state);
			verified &= bounds && bounds->centerX == sphere.centerX &&
				bounds->centerY == sphere.centerY && bounds->centerZ == sphere.centerZ &&
				bounds->radius == sphere.radius && packet.indexed && packet.vertexCount == 3 &&
				packet.vertexStride == 12 && packet.vertexLayout.stride == 12 &&
				!packet.startIndex && !packet.minimumVertexIndex && !packet.baseVertex &&
				packet.indexCount == 3 && packet.indexFormat == RENDER_FORMAT_R16_UINT &&
				!std::memcmp(state.constants.view.values, expectedView.values, sizeof(expectedView.values)) &&
				vbBytes == sizeof(xyz) && ibBytes == sizeof(indices) &&
				!std::memcmp(vb, xyz, sizeof(xyz)) && !std::memcmp(ib, indices, sizeof(indices));
			leased = identity != 0;
			if (rebind)
			{
				rebind = false;
				const float replacement[9] = {3,0,0, 4,0,0, 3,1,0};
				const unsigned short reverse[3] = {2,1,0};
				RenderMatrix4 camera;
				camera.values[12] = 37.0f;
				verified &= leased &&
					BindGameSortedIndex(reverse, 3) == RENDER_RESULT_OK &&
					BindGameSortedVertex(replacement, 3, 12, GAME_VERTEX_XYZ) == RENDER_RESULT_OK &&
					SetGameViewMatrix(camera) == RENDER_RESULT_OK &&
					!std::memcmp(vb, xyz, sizeof(xyz)) && !std::memcmp(ib, indices, sizeof(indices)) &&
					!std::memcmp(state.constants.view.values, expectedView.values, sizeof(expectedView.values)) &&
					LegacyBillboardSnapshot::Identity(state) == identity;
				std::memcpy(xyz, replacement, sizeof(xyz));
				std::memcpy(indices, reverse, sizeof(indices));
				expectedView = camera;
			}
			return reply;
		}
	} owner;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;
	const RenderResult initialized = owner.Initialize(window, descriptor);
	if (initialized == RENDER_RESULT_UNSUPPORTED) return 77;
	if (initialized != RENDER_RESULT_OK) return Check(false, "initialize streak admission probe");
	int result = 0;
	{
		NativeGameRenderOwnerScope pin;
		ResetTrackedLegacyState();
		SeedTrackedLegacyPipelineState();
		result |= Check(pin.Get() == &owner &&
			owner.BindGameSortedIndex(owner.indices, 3) == RENDER_RESULT_OK &&
			owner.BindGameSortedVertex(owner.xyz, 3, 12, GAME_VERTEX_XYZ) == RENDER_RESULT_OK,
			"typed streak binds independent CPU images");
		bool foreignRejected = false;
		std::thread foreign([&] {
			foreignRejected = owner.BindGameSortedIndex(owner.indices, 3) == RENDER_RESULT_INVALID_ARGUMENT &&
				owner.BindGameSortedVertex(owner.xyz, 3, 12, GAME_VERTEX_XYZ) == RENDER_RESULT_INVALID_ARGUMENT &&
				owner.SetGameViewMatrix(RenderMatrix4()) == RENDER_RESULT_INVALID_ARGUMENT &&
				owner.DrawGameSortedStreak(owner.sphere, 1, 3) == RENDER_RESULT_INVALID_ARGUMENT;
		});
		foreign.join();
		result |= Check(foreignRejected && !owner.calls, "foreign streak operations never reach the queue");
		owner.rebind = true;
		result |= Check(owner.DrawGameSortedStreak(owner.sphere, 1, 3) == RENDER_RESULT_OK &&
			owner.verified && owner.leased && owner.calls == 1,
			"streak keeps sphere, state and both pinned images through a reentrant rebind");
		result |= Check(owner.DrawGameSortedStreak(owner.sphere, 1, 3) == RENDER_RESULT_OK &&
			owner.verified && !owner.leased && owner.calls == 2,
			"nonidentity view uses the replacement bindings and live transform exactly once");
		owner.expectedView = RenderMatrix4();
		result |= Check(owner.SetGameViewMatrix(owner.expectedView) == RENDER_RESULT_OK,
			"restore identity for nested streak admission");
		{
			LegacyBillboardSnapshot nested;
			result |= Check(nested.TryAcquire(owner.expectedView) &&
				owner.DrawGameSortedStreak(owner.sphere, 1, 3) == RENDER_RESULT_OK &&
				owner.verified && !owner.leased && owner.calls == 3,
				"an outstanding snapshot forces one ordinary capture");
		}
		MarkLegacyStatePublicationFailure();
		result |= Check(owner.DrawGameSortedStreak(owner.sphere, 1, 3) == RENDER_RESULT_OK &&
			owner.verified && !owner.leased && owner.calls == 4 && HasLegacyStatePublicationFailure(),
			"publication failure forbids lease reuse and preserves the ordinary capture and latch");
		ResetLegacyStatePublicationFailure();
		GameRenderCommand base = {};
		base.type = GAME_RENDER_COMMAND_SET_INDEX_BUFFER_OFFSET;
		base.value0 = 1;
		float shifted[12] = {};
		std::memcpy(shifted + 3, owner.xyz, sizeof(owner.xyz));
		result |= Check(owner.BindGameSortedVertex(shifted, 4, 12, GAME_VERTEX_XYZ) == RENDER_RESULT_OK &&
			owner.ExecuteGameRenderCommand(base) == RENDER_RESULT_OK &&
			owner.DrawGameSortedStreak(owner.sphere, 1, 3) == RENDER_RESULT_OK &&
			owner.verified && !owner.leased && owner.calls == 5,
			"generic base change selects the correct retained CPU subrange");
		result |= Check(owner.BindGameSortedIndex(owner.indices, 3) == RENDER_RESULT_OK &&
			owner.BindGameSortedVertex(owner.xyz, 3, 12, GAME_VERTEX_XYZ) == RENDER_RESULT_OK &&
			owner.BindGameSortedIndex(nullptr, 3) == RENDER_RESULT_INVALID_ARGUMENT &&
			owner.BindGameSortedVertex(owner.xyz, 65536, 12, GAME_VERTEX_XYZ) == RENDER_RESULT_INVALID_ARGUMENT &&
			owner.DrawGameSortedStreak(owner.sphere, 2, 3) == RENDER_RESULT_INVALID_ARGUMENT &&
			owner.DrawGameSortedStreak(owner.sphere, 1, 4) == RENDER_RESULT_INVALID_ARGUMENT &&
			owner.calls == 5 && owner.BeginGameDisplayIteration() == RENDER_RESULT_OK,
			"invalid bindings and overlong draws never reach the sorted queue");
		owner.reply = RENDER_RESULT_FAILED;
		result |= Check(owner.DrawGameSortedStreak(owner.sphere, 1, 3) == RENDER_RESULT_FAILED &&
			owner.verified && owner.leased && owner.calls == 6 &&
			owner.BeginGameDisplayIteration() == RENDER_RESULT_OK,
			"failed binds retain previous images and a queue failure never retries the draw");
		ResetTrackedLegacyState();
	}
	result |= Check(owner.Shutdown() == RENDER_RESULT_OK, "shutdown streak admission probe");
	return result;
}
#endif

int TestCpuSortingImmediateTriangles(HWND window)
{
	using namespace rts::render;
	NativeW3D2 owner;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;
	const RenderResult initialized = owner.Initialize(window, descriptor);
	if (initialized == RENDER_RESULT_UNSUPPORTED) return 77;
	int result = Check(initialized == RENDER_RESULT_OK,
		"CPU sorting immediate fixture initializes production owner");
	if (result) return result;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	NativeW3DRecoveryTestAccess::MeasureMesh(owner);
#endif
	struct Vertex
	{
		float x, y, z, nx, ny, nz;
		unsigned int diffuse;
		float u0, v0, u1, v1;
	};
	Vertex vertices[8] = {
		{ -0.9f, -0.6f, 0, 0, 0, 1, 0xffff0000U },
		{ -0.9f,  0.6f, 0, 0, 0, 1, 0xffff0000U },
		{ -0.1f,  0.6f, 0, 0, 0, 1, 0xffff0000U },
		{ -0.1f, -0.6f, 0, 0, 0, 1, 0xffff0000U },
		{  0.1f, -0.6f, 0, 0, 0, 1, 0xff00ff00U },
		{  0.1f,  0.6f, 0, 0, 0, 1, 0xff00ff00U },
		{  0.9f,  0.6f, 0, 0, 0, 1, 0xff00ff00U },
		{  0.9f, -0.6f, 0, 0, 0, 1, 0xff00ff00U }
	};
	const unsigned short indices[12] = { 0, 1, 2, 0, 2, 3, 4, 5, 6, 4, 6, 7 };
	result |= Check(sizeof(Vertex) == LegacyFvfVertexSize(GAME_VERTEX_XYZNDUV2),
		"CPU sorting immediate fixture keeps production FVF stride");
	auto begin = [&]() {
		ResetTrackedLegacyState();
		LegacyPipelineState pipeline;
		pipeline.rasterizer.cullMode = RENDER_CULL_NONE;
		pipeline.depthStencil.depthEnable = false;
		pipeline.depthStencil.depthWrite = false;
		TrackLegacyPipelineState(pipeline);
		return owner.Renderer().BeginFrame() == RENDER_RESULT_OK &&
			owner.Renderer().SetViewport(RenderViewport(0, 0, 64, 64, 0, 1)) ==
				RENDER_RESULT_OK && owner.Renderer().ClearExternal(
					RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH, RenderFloat4(), 1, 0) ==
					RENDER_RESULT_OK;
	};
	auto bind = [&](unsigned int minimum, unsigned int indexStart,
		int baseVertex, const unsigned short *sourceIndices, unsigned int indexCount) {
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_SET_VERTEX_BUFFER;
		command.value0 = GAME_VERTEX_XYZNDUV2;
		command.value1 = sizeof(Vertex);
		command.value2 = minimum;
		command.value3 = 8;
		command.value4 = minimum * sizeof(Vertex);
		command.input = vertices;
		command.inputBytes = sizeof(vertices);
		const RenderResult vb = owner.ExecuteGameRenderCommand(command);
		command = {};
		command.type = GAME_RENDER_COMMAND_SET_INDEX_BUFFER;
		command.value0 = RENDER_FORMAT_R16_UINT;
		command.value1 = indexStart;
		command.value2 = indexCount;
		command.signedValue0 = baseVertex;
		command.input = sourceIndices;
		command.inputBytes = indexCount * sizeof(unsigned short);
		return vb == RENDER_RESULT_OK &&
			owner.ExecuteGameRenderCommand(command) == RENDER_RESULT_OK;
	};
	auto draw = [&](unsigned int start, unsigned int polygons,
		unsigned int minimum, unsigned int count) {
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_DRAW_TRIANGLES;
		command.value0 = start; command.value1 = polygons;
		command.value2 = minimum; command.value3 = count;
		return owner.ExecuteGameRenderCommand(command);
	};
	auto capture = [&]() {
		owner.RequestGameBackBufferCapture();
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_END_RENDER;
		command.value0 = 1;
		const RenderResult ended = owner.ExecuteGameRenderCommand(command);
		return ended == RENDER_RESULT_OK && owner.ConsumeGameBackBufferCaptureSuccess();
	};
	std::remove("D3D11RendererCapture.tga");
	result |= Check(begin() && bind(0, 0, 0, indices, 12),
		"generic quad draw binds paired retained CPU sorting images");
	result |= Check(draw(0, 4, 0, 8) == RENDER_RESULT_OK,
		"generic 0/4/0/8 triangle draw accepts valid CPU sorting geometry");
	if (result != 0)
	{
		(void)owner.Renderer().EndFrame(false);
		(void)owner.Renderer().DrainThreaded();
		(void)owner.Shutdown();
		return result;
	}
	for (unsigned int vertex = 0; vertex < 4; ++vertex)
		vertices[vertex].diffuse = 0xff0000ffU;
	result |= Check(bind(0, 0, 0, indices, 12) &&
		draw(0, 2, 0, 4) == RENDER_RESULT_OK && capture() &&
		HasNativeCapturePixel(16, 32, 255, 0, 0) &&
		HasNativeCapturePixel(48, 32, 0, 255, 0),
		"generic CPU sorting draws execute immediately in order without sorter flush");
	// The retained source begins at physical vertex 2, while indices remain
	// relative to the mesh and the index binding has a nonzero selected start.
	result |= Check(begin() && bind(2, 5, 2, indices, 12) &&
		draw(5, 4, 0, 8) == RENDER_RESULT_OK && capture() &&
		HasNativeCapturePixel(16, 32, 255, 0, 0) &&
		HasNativeCapturePixel(48, 32, 0, 255, 0),
		"generic CPU sorting draw honors retained origins and nonzero base vertex");
#ifdef _WIN64
	{
		NativeGameRenderOwnerScope pin;
		const GameBoundingSphere bounds(0, 0, 0, 2);
		result |= Check(pin.Get() == &owner && begin() &&
			owner.BindGameSortedIndex(indices, 12) == RENDER_RESULT_OK &&
			owner.BindGameSortedVertex(vertices, 8, sizeof(Vertex), GAME_VERTEX_XYZNDUV2) == RENDER_RESULT_OK &&
			owner.DrawGameSortedStreak(bounds, 4, 8) == RENDER_RESULT_OK &&
			owner.BindGameSortedIndex(indices, 6) == RENDER_RESULT_OK &&
			owner.BindGameSortedVertex(vertices, 4, sizeof(Vertex), GAME_VERTEX_XYZNDUV2) == RENDER_RESULT_OK &&
			owner.FlushGameSortedTriangles() == RENDER_RESULT_OK && capture() &&
			HasNativeCapturePixel(16, 32, 255, 0, 0) && HasNativeCapturePixel(48, 32, 0, 255, 0),
			"sorted streak retains both colored quads after smaller bindings replace its inputs");
	}
	GameRenderCommand mesh = {};
	mesh.type = GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES;
	mesh.value0 = 5; mesh.value1 = 2; mesh.value3 = 4; mesh.value4 = 2;
	result |= Check(begin() && bind(2, 5, 0, indices, 12) &&
		owner.ExecuteGameRenderCommand(mesh) == RENDER_RESULT_OK &&
		draw(11, 2, 4, 4) == RENDER_RESULT_OK && capture() &&
		HasNativeCapturePixel(16, 32, 255, 0, 0) &&
		HasNativeCapturePixel(48, 32, 0, 255, 0),
		"mesh draw sets and retains a nonzero base vertex for immediate CPU sorting geometry");
	result |= Check(begin() && bind(2, 5, 0, indices, 12) &&
		owner.SubmitGameMesh(2, 5, 2, 0, 4) == RENDER_RESULT_OK &&
		draw(11, 2, 4, 4) == RENDER_RESULT_OK && capture() &&
		HasNativeCapturePixel(16, 32, 255, 0, 0) &&
		HasNativeCapturePixel(48, 32, 0, 255, 0),
		"typed mesh preserves base vertex and immediate CPU sorting order");
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	result |= Check(NativeW3DRecoveryTestAccess::MeshCounts(owner, 0, 0, 0),
		"paired CPU sorting buffers bypass the GPU mesh lease entirely");
#endif
#endif
	const unsigned short subrange[6] = { 2, 3, 4, 2, 4, 5 };
	result |= Check(begin() && bind(2, 5, 0, subrange, 6) &&
		draw(5, 2, 2, 4) == RENDER_RESULT_OK && capture() &&
		HasNativeCapturePixel(16, 32, 255, 0, 0),
		"generic CPU sorting draw rebases a nonzero minimum vertex window");

	BufferDescriptor gpuDescriptor;
	gpuDescriptor.byteCount = sizeof(vertices);
	gpuDescriptor.stride = sizeof(Vertex);
	gpuDescriptor.binding = RENDER_BUFFER_VERTEX;
	gpuDescriptor.usage = RENDER_USAGE_DEFAULT;
	GpuHandle gpuVertex, gpuIndex;
	result |= Check(owner.Resources().CreateBuffer(gpuDescriptor, vertices,
		sizeof(vertices), &gpuVertex) == RENDER_RESULT_OK,
		"mixed-mode negative fixture creates an actual GPU vertex resource");
	gpuDescriptor.byteCount = sizeof(indices);
	gpuDescriptor.stride = sizeof(unsigned short);
	gpuDescriptor.binding = RENDER_BUFFER_INDEX;
	result |= Check(owner.Resources().CreateBuffer(gpuDescriptor, indices,
		sizeof(indices), &gpuIndex) == RENDER_RESULT_OK,
		"mixed-mode negative fixture creates an actual GPU index resource");
	for (unsigned int invalid = 0; invalid < 8; ++invalid)
	{
		unsigned short badIndices[12];
		std::memcpy(badIndices, indices, sizeof(indices));
		if (invalid == 2) badIndices[1] = 8;
		if (invalid == 3) badIndices[1] = 1;
		result |= Check(begin() && bind(0, 0, 0, badIndices, 12),
			"generic CPU sorting negative case starts with valid retained bindings");
		if (invalid >= 4)
		{
			GameRenderCommand command = {};
			command.type = invalid == 5 ? GAME_RENDER_COMMAND_SET_INDEX_BUFFER :
				GAME_RENDER_COMMAND_SET_VERTEX_BUFFER;
			if (invalid == 4)
			{
				command.resource0.index = gpuVertex.index();
				command.resource0.generation = gpuVertex.generation();
				command.value0 = GAME_VERTEX_XYZNDUV2;
				command.value1 = sizeof(Vertex);
			}
			else if (invalid == 5)
			{
				command.resource0.index = gpuIndex.index();
				command.resource0.generation = gpuIndex.generation();
				command.value0 = RENDER_FORMAT_R16_UINT;
			}
			result |= Check(owner.ExecuteGameRenderCommand(command) == RENDER_RESULT_OK,
				"generic negative fixture selects mixed or unbound vertex/index mode");
			if (invalid == 7)
			{
				command = {};
				command.type = GAME_RENDER_COMMAND_SET_INDEX_BUFFER;
				result |= Check(owner.ExecuteGameRenderCommand(command) == RENDER_RESULT_OK,
					"generic negative fixture explicitly unbinds both images");
			}
		}
		const RenderResult rejected = draw(invalid == 0 ? 12 : 0,
			invalid == 1 ? 5 : (invalid == 3 ? 2 : 4),
			invalid == 3 ? 2 : 0, invalid == 3 ? 4 : 8);
		result |= Check(rejected == RENDER_RESULT_INVALID_ARGUMENT &&
			owner.Renderer().EndFrame(false) == RENDER_RESULT_INVALID_ARGUMENT,
			"generic CPU sorting rejects invalid ranges/references and mixed/unbound modes");
		(void)owner.Renderer().DrainThreaded();
	}
	result |= Check(owner.Resources().Destroy(gpuVertex) &&
		owner.Resources().Destroy(gpuIndex), "mixed-mode fixture releases GPU resources");
	std::remove("D3D11RendererCapture.tga");
	result |= Check(owner.Shutdown() == RENDER_RESULT_OK,
		"CPU sorting immediate fixture shuts down its production owner");
	if (result == 0) std::printf("CPU sorting immediate triangle tests passed.\n");
	return result;
}

constexpr int NativeFixtureExitCode(int failures, bool skipped)
{
	return failures != 0 ? failures : (skipped ? 77 : 0);
}

static_assert(NativeFixtureExitCode(0, false) == 0, "completed tests pass");
static_assert(NativeFixtureExitCode(0, true) == 77, "unsupported tests skip");
static_assert(NativeFixtureExitCode(1, false) == 1, "failed tests fail");
static_assert(NativeFixtureExitCode(1, true) == 1, "failures dominate skips");

int TestPublicCopyPreflight(HWND window, bool typedOnly = false)
{
	using namespace rts::render;
	int result = 0;
	NativeW3D2 owner;
	NativeW3DRendererDescriptor descriptor;
	descriptor.width = descriptor.height = 64;
	descriptor.multisampleCount = 4;
	descriptor.enableVsync = false;
	const RenderResult initialized = owner.Initialize(window, descriptor);
	if (initialized == RENDER_RESULT_UNSUPPORTED) return 77;
	if (initialized != RENDER_RESULT_OK)
		return Check(false, "public copy fixture initializes production owner");
	RenderBackBufferInfo mainInfo;
	result |= Check(owner.GetGameRenderTargetInfo(&mainInfo) == RENDER_RESULT_OK &&
		mainInfo.width == 64 && mainInfo.height == 64 && mainInfo.multisampleCount == 4,
		"public copy fixture has actual AA4 main layer");
	RenderBackBufferInfo colorInfo;
	GpuHandle colorResource(1, 1);
	result |= Check(owner.GetGameActiveColorTargetInfo(&colorInfo, &colorResource) ==
		RENDER_RESULT_INVALID_ARGUMENT && colorInfo.width == 0 &&
		colorInfo.height == 0 && !colorResource.isValid(),
		"copy admission rejects the retained AA4 backbuffer outside a frame");
	TextureDescriptor textureDescriptor;
	textureDescriptor.width = textureDescriptor.height = 64;
	textureDescriptor.format = mainInfo.format;
	textureDescriptor.binding = RENDER_TEXTURE_SHADER_RESOURCE;
	textureDescriptor.usage = RENDER_USAGE_DEFAULT;
	GpuHandle mainCopy, layer, layerCopy, smallCopy, wrongFormat, largeCopy, independent, depth;
	bool created = owner.Resources().CreateTexture(textureDescriptor, 0, 0, &mainCopy) ==
		RENDER_RESULT_OK;
	textureDescriptor.width = textureDescriptor.height = 16;
	textureDescriptor.binding |= RENDER_TEXTURE_RENDER_TARGET;
	// A valid CPU-backed image also permits the typed owner to borrow this
	// exact selected color resource for the self-copy admission regression.
	const unsigned int layerPixels[16 * 16] = {};
	TextureSubresourceData layerData;
	layerData.data = layerPixels;
	layerData.rowPitch = 16 * sizeof(unsigned int);
	layerData.slicePitch = sizeof(layerPixels);
	created = created && owner.Resources().CreateTexture(textureDescriptor, &layerData, 1, &layer) ==
		RENDER_RESULT_OK;
	textureDescriptor.binding = RENDER_TEXTURE_SHADER_RESOURCE;
	textureDescriptor.width = textureDescriptor.height = 32;
	created = created && owner.Resources().CreateTexture(textureDescriptor, 0, 0, &layerCopy) ==
		RENDER_RESULT_OK;
	textureDescriptor.width = textureDescriptor.height = 8;
	created = created && owner.Resources().CreateTexture(textureDescriptor, 0, 0, &smallCopy) ==
		RENDER_RESULT_OK;
	textureDescriptor.width = textureDescriptor.height = 32;
	textureDescriptor.format = mainInfo.format == RENDER_FORMAT_B8G8R8A8_UNORM ?
		RENDER_FORMAT_R8G8B8A8_UNORM : RENDER_FORMAT_B8G8R8A8_UNORM;
	created = created && owner.Resources().CreateTexture(textureDescriptor, 0, 0, &wrongFormat) ==
		RENDER_RESULT_OK;
	textureDescriptor.format = mainInfo.format;
	textureDescriptor.width = textureDescriptor.height = 128;
	created = created && owner.Resources().CreateTexture(textureDescriptor, 0, 0, &largeCopy) ==
		RENDER_RESULT_OK;
	textureDescriptor.width = textureDescriptor.height = 1;
	const unsigned int pixel = 0xff00ff00U;
	TextureSubresourceData data;
	data.data = &pixel;
	data.rowPitch = data.slicePitch = sizeof(pixel);
	created = created && owner.Resources().CreateTexture(textureDescriptor, &data, 1, &independent) ==
		RENDER_RESULT_OK;
	textureDescriptor.width = textureDescriptor.height = 16;
	textureDescriptor.format = RENDER_FORMAT_D24_UNORM_S8_UINT;
	textureDescriptor.binding = RENDER_TEXTURE_DEPTH_STENCIL;
	created = created && owner.Resources().CreateTexture(textureDescriptor, 0, 0, &depth) ==
		RENDER_RESULT_OK;
	const NativeVertex vertices[3] = {};
	const unsigned short indices[3] = { 0, 1, 2 };
	BufferDescriptor bufferDescriptor;
	bufferDescriptor.byteCount = sizeof(vertices);
	bufferDescriptor.stride = sizeof(NativeVertex);
	bufferDescriptor.usage = RENDER_USAGE_DEFAULT;
	GpuHandle vertexBuffer, indexBuffer;
	created = created && owner.Resources().CreateBuffer(bufferDescriptor, vertices,
		sizeof(vertices), &vertexBuffer) == RENDER_RESULT_OK;
	bufferDescriptor.byteCount = sizeof(indices);
	bufferDescriptor.stride = sizeof(unsigned short);
	bufferDescriptor.binding = RENDER_BUFFER_INDEX;
	created = created && owner.Resources().CreateBuffer(bufferDescriptor, indices,
		sizeof(indices), &indexBuffer) == RENDER_RESULT_OK;
	if (!created)
	{
		owner.Shutdown();
		return result | Check(false, "public copy fixture creates independent resources");
	}
	NativeW3DTextureDescription before;
	result |= Check(owner.Resources().DescribeTexture(independent, &before) == RENDER_RESULT_OK,
		"public copy fixture snapshots independent CPU authority");
	auto preserved = [&]()
	{
		NativeW3DTextureDescription after;
		GpuHandle vertex, index;
		return owner.Resources().DescribeTexture(independent, &after) == RENDER_RESULT_OK &&
			after.authority == before.authority && after.authorityEpoch == before.authorityEpoch &&
			owner.Resources().AcquireVertexBufferRange(vertexBuffer, sizeof(NativeVertex),
				0, 0, 3, &vertex) == RENDER_RESULT_OK &&
			owner.Resources().AcquireIndexBufferRange(indexBuffer, RENDER_FORMAT_R16_UINT,
				0, 0, 3, &index) == RENDER_RESULT_OK;
	};
	NativeW3DGpuContentLease lease;
	auto copy = [&](GpuHandle destination, GameRenderCommandType type)
	{
		GameRenderCommand command = {};
		command.type = type;
		command.resource0.index = destination.index();
		command.resource0.generation = destination.generation();
		command.output = &lease;
		command.outputBytes = sizeof(lease);
		return owner.ExecuteGameRenderCommand(command);
	};
	RenderTargetBinding selected;
	selected.useBackBufferColor = selected.useBackBufferDepth = false;
	selected.hasColor = true;
	selected.color.resource = layer;
	auto select = [&](bool custom)
	{
		const RenderTargetBinding binding = custom ? selected : RenderTargetBinding();
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_SET_RENDER_TARGET;
		command.input = &binding;
		command.inputBytes = sizeof(binding);
		return owner.ExecuteGameRenderCommand(command);
	};
	GameRenderCommand begin = {};
	begin.type = GAME_RENDER_COMMAND_BEGIN_RENDER;
	begin.value0 = RENDER_CLEAR_COLOR;
	begin.float1 = begin.float3 = begin.float4 = 1.0f;
	GameRenderCommand end = {};
	end.type = GAME_RENDER_COMMAND_END_RENDER;
	result |= Check(owner.ExecuteGameRenderCommand(begin) == RENDER_RESULT_OK &&
		copy(mainCopy, GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE) == RENDER_RESULT_OK &&
		lease.isValid() && owner.ExecuteGameRenderCommand(end) == RENDER_RESULT_OK &&
		owner.Renderer().DrainThreaded() == RENDER_RESULT_OK,
		"public command performs exact-size AA4 main copy/resolve");
	result |= Check(select(true) == RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(begin) == RENDER_RESULT_OK &&
		copy(layerCopy, GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE) == RENDER_RESULT_OK &&
		lease.isValid() && lease.resource == layerCopy &&
		copy(layerCopy, GAME_RENDER_COMMAND_ACQUIRE_COPIED_TEXTURE_CONTENT) == RENDER_RESULT_OK &&
		lease.isValid() && owner.ExecuteGameRenderCommand(end) == RENDER_RESULT_OK &&
		owner.Renderer().DrainThreaded() == RENDER_RESULT_OK,
		"public copy/acquire uses selected 16-square layer, not 64-square AA4 main");
	const NativeW3DGpuContentLease savedLease = lease;
	NativeW3DTextureOwner typedLayer, typedMainCopy, typedLayerCopy;
	auto borrow = [&](GpuHandle resource, NativeW3DTextureOwner &destination)
	{
		NativeW3DTextureHandle handle;
		NativeW3DTextureDescription description;
		NativeW3DTextureCandidate candidate;
		return owner.Resources().AcquireTexture(resource, &handle) == RENDER_RESULT_OK &&
			owner.Resources().DescribeTexture(resource, &description) == RENDER_RESULT_OK &&
			destination.BorrowCandidate(handle, description.descriptor, &candidate) == RENDER_RESULT_OK &&
			destination.PublishCandidate(&candidate, 0) == RENDER_RESULT_OK;
	};
	if (typedOnly && !(borrow(layer, typedLayer) && borrow(mainCopy, typedMainCopy) &&
		borrow(layerCopy, typedLayerCopy)))
	{
		(void)typedLayer.Reset();
		(void)typedMainCopy.Reset();
		(void)typedLayerCopy.Reset();
		owner.Shutdown();
		return result | Check(false, "typed copy fixture borrows actual current texture identities");
	}
	result |= Check(select(true) == RENDER_RESULT_OK,
		"copy fixture retains the selected custom layer outside a frame");
	RenderBackBufferInfo retainedInfo;
	GpuHandle retainedResource = layer;
	const RenderResult retainedQuery = owner.GetGameActiveColorTargetInfo(
		&retainedInfo, &retainedResource);
	NativeW3DTextureDescription destinationBeforeNoFrame;
	const RenderResult destinationSnapshot = owner.Resources().DescribeTexture(
		layerCopy, &destinationBeforeNoFrame);
	lease = savedLease;
	const RenderResult noFrameCopy = typedOnly ?
		typedLayerCopy.CopyActiveColorTarget(&lease) :
		copy(layerCopy, GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE);
	NativeW3DTextureDescription destinationAfterNoFrame;
	const RenderResult destinationAfter = owner.Resources().DescribeTexture(
		layerCopy, &destinationAfterNoFrame);
	result |= Check(retainedQuery == RENDER_RESULT_INVALID_ARGUMENT &&
		retainedInfo.width == 0 && retainedInfo.height == 0 &&
		!retainedResource.isValid(),
		"retained custom target cannot satisfy active-copy admission outside a frame");
	result |= Check(destinationSnapshot == RENDER_RESULT_OK &&
		destinationAfter == RENDER_RESULT_OK &&
		destinationAfterNoFrame.authority == destinationBeforeNoFrame.authority &&
		destinationAfterNoFrame.authorityEpoch == destinationBeforeNoFrame.authorityEpoch &&
		noFrameCopy == RENDER_RESULT_INVALID_ARGUMENT && !lease.isValid() && preserved(),
		"out-of-frame public/typed copy clears its lease before mutation and preserves content authority");
	if (typedOnly) owner.RecordGameFailure(RENDER_RESULT_FAILED);
	const RenderResult noFrameBoundary = owner.BeginGameDisplayIteration();
	const RenderResult followupBegin = owner.ExecuteGameRenderCommand(begin);
	const RenderResult followupCopy = followupBegin == RENDER_RESULT_OK ?
		(typedOnly ? typedLayerCopy.CopyActiveColorTarget(&lease) :
		 copy(layerCopy, GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE)) :
		RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult followupEnd = followupBegin == RENDER_RESULT_OK ?
		owner.ExecuteGameRenderCommand(end) : RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult followupDrain = followupEnd == RENDER_RESULT_OK ?
		owner.Renderer().DrainThreaded() : RENDER_RESULT_INVALID_ARGUMENT;
	result |= Check(noFrameBoundary == RENDER_RESULT_OK &&
		followupBegin == RENDER_RESULT_OK && followupCopy == RENDER_RESULT_OK &&
		lease.isValid() && followupEnd == RENDER_RESULT_OK &&
		followupDrain == RENDER_RESULT_OK && preserved(),
		"a healthy in-frame copy follows out-of-frame rejection without recovery");
	const GpuHandle rejected[] = { smallCopy, wrongFormat, largeCopy, GpuHandle(),
		layer, mainCopy, layerCopy };
	for (unsigned int scenario = typedOnly ? 4 : 0; scenario < 7; ++scenario)
	{
		const RenderResult expected = scenario >= 3 ? RENDER_RESULT_INVALID_ARGUMENT :
			RENDER_RESULT_UNSUPPORTED;
		RenderTargetBinding noColor;
		noColor.useBackBufferColor = noColor.useBackBufferDepth = false;
		noColor.hasDepth = scenario == 6;
		noColor.depth.resource = scenario == 6 ? depth : GpuHandle();
		GameRenderCommand noColorCommand = {};
		noColorCommand.type = GAME_RENDER_COMMAND_SET_RENDER_TARGET;
		noColorCommand.input = &noColor;
		noColorCommand.inputBytes = sizeof(noColor);
		begin.value0 = scenario >= 5 ? 0 : RENDER_CLEAR_COLOR;
		result |= Check(owner.BeginGameDisplayIteration() == RENDER_RESULT_OK,
			"copy rejection begins at a healthy owner boundary");
		result |= Check((scenario >= 5 ? owner.ExecuteGameRenderCommand(noColorCommand) :
			select(scenario != 2)) == RENDER_RESULT_OK &&
			owner.ExecuteGameRenderCommand(begin) == RENDER_RESULT_OK,
			"public copy rejection begins with valid selected output");
		if (scenario >= 4)
		{
			RenderBackBufferInfo source;
			GpuHandle sourceResource = layer;
			const RenderResult queried = owner.GetGameActiveColorTargetInfo(&source, &sourceResource);
			result |= Check(scenario == 4 ? (queried == RENDER_RESULT_OK && sourceResource == layer) :
				(queried == RENDER_RESULT_INVALID_ARGUMENT && !sourceResource.isValid() &&
				 source.width == 0 && source.height == 0),
				"active color query reports exact alias identity or clears absent-color output");
		}
		lease = savedLease;
		NativeW3DTextureOwner *typedDestination = scenario == 4 ? &typedLayer :
			(scenario == 5 ? &typedMainCopy : &typedLayerCopy);
		const RenderResult rejectedResult = typedOnly ? typedDestination->CopyActiveColorTarget(&lease) :
			copy(rejected[scenario],
			GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE);
		result |= Check(rejectedResult == expected && !lease.isValid() && preserved(),
			"public copy preflight clears stale lease and preserves CPU texture/static VB/IB");
		// The direct typed owner returns its raw failure; the production title
		// facade maps a false TextureClass copy to FAILED and records it. Model
		// only that caller latch here without changing the typed-owner contract.
		if (typedOnly) owner.RecordGameFailure(RENDER_RESULT_FAILED);
		const RenderResult frameExpected = typedOnly ? RENDER_RESULT_FAILED : expected;
		const RenderResult ended = owner.ExecuteGameRenderCommand(end);
		const RenderResult drained = owner.Renderer().DrainThreaded();
		// The producer rejects before admitting a copy: command/frame failure
		// remains visible, while the backend fence completes its valid work.
		result |= Check(ended == frameExpected && drained == RENDER_RESULT_OK && preserved(),
			"rejected public command reports frame failure with successful fence and retained authority");
		// Consume the failed completion without hiding it; the following display
		// iteration may then render again against the still-valid resource table.
		const RenderResult boundary = owner.BeginGameDisplayIteration();
		result |= Check((boundary == frameExpected || boundary == RENDER_RESULT_OK) &&
			owner.BeginGameDisplayIteration() == RENDER_RESULT_OK && preserved(),
			"public copy rejection does not require device recovery to retain geometry");
		std::printf("PUBLIC_COPY_PREFLIGHT typed=%u case=%u copy=%d end=%d drain=%d lease=%u authorities=%u\n",
			typedOnly, scenario, rejectedResult, ended, drained, lease.isValid(), preserved());
	}
	begin.value0 = RENDER_CLEAR_COLOR;
	result |= Check(select(true) == RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(begin) == RENDER_RESULT_OK &&
		(typedOnly ? typedLayerCopy.CopyActiveColorTarget(&lease) :
		 copy(layerCopy, GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE)) == RENDER_RESULT_OK &&
		lease.isValid() && owner.ExecuteGameRenderCommand(end) == RENDER_RESULT_OK &&
		owner.Renderer().DrainThreaded() == RENDER_RESULT_OK && preserved(),
		"valid public layer copy resumes after rejection without resource/device recovery");
	// Unlike display preflight, a rejected texture pass invalidates its own
	// output. Its synchronous close also consumes that exact failure.
	GameRenderCommand closePass = {};
	closePass.type = GAME_RENDER_COMMAND_END_TEXTURE_RENDER_PASS;
	closePass.value0 = RENDER_RESULT_INVALID_ARGUMENT;
	result |= Check(owner.BeginGameDisplayIteration() == RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(begin) == RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(closePass) == RENDER_RESULT_INVALID_ARGUMENT &&
		!owner.Renderer().IsFrameOpen() && preserved(),
		"failed texture close reports the rejection and preserves independent resources");
	closePass.value0 = RENDER_RESULT_OK;
	result |= Check(owner.BeginGameDisplayIteration() == RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(begin) == RENDER_RESULT_OK &&
		owner.ExecuteGameRenderCommand(closePass) == RENDER_RESULT_OK && preserved(),
		"acknowledged texture rejection permits immediate clear and retry");
	result |= Check(typedLayer.Reset() == RENDER_RESULT_OK &&
		typedMainCopy.Reset() == RENDER_RESULT_OK && typedLayerCopy.Reset() == RENDER_RESULT_OK,
		"typed borrowed copy owners release before production owner shutdown");
	result |= Check(owner.Shutdown() == RENDER_RESULT_OK,
		"public copy fixture releases owner and resources");
	return result;
}

int main(int argc, char **argv)
{
	const bool explicitSerial = argc == 2 &&
		std::strcmp(argv[1], "--explicit-open-recovery-serial") == 0;
	const bool explicitParallel = argc == 2 &&
		std::strcmp(argv[1], "--explicit-open-recovery-parallel") == 0;
	const bool copySerial = argc == 2 &&
		std::strcmp(argv[1], "--copy-active-preflight-serial") == 0;
	const bool copyParallel = argc == 2 &&
		std::strcmp(argv[1], "--copy-active-preflight-parallel") == 0;
	const bool shadowSerial = argc == 2 &&
		std::strcmp(argv[1], "--shadow-volume-command-serial") == 0;
	const bool shadowParallel = argc == 2 &&
		std::strcmp(argv[1], "--shadow-volume-command-parallel") == 0;
	const bool immutableParallel = argc == 2 &&
		std::strcmp(argv[1], "--immutable-shadow-volume-parallel") == 0;
	const bool joinOff = argc == 2 && std::strcmp(argv[1], "--rigid-join-off") == 0;
	// The title enables the joined world path alongside mixed and lit draws.
	const bool rigidDefaults = argc == 2 && std::strcmp(argv[1], "--rigid-defaults") == 0;
	const bool streamOn = rigidDefaults || (argc == 2 && std::strcmp(argv[1], "--world-stream-on") == 0);
	const bool streamOff = argc == 2 && std::strcmp(argv[1], "--world-stream-off") == 0;
	const bool writerTest = argc == 2 && std::strcmp(argv[1], "--rigid-run-writer") == 0;
	const bool pageTest = writerTest || (argc == 2 && std::strcmp(argv[1], "--rigid-page") == 0);
	const bool drawOn = rigidDefaults || pageTest || (argc == 2 && std::strcmp(argv[1], "--draw-stream-on") == 0);
	const bool drawOff = argc == 2 && std::strcmp(argv[1], "--draw-stream-off") == 0;
	const bool packOn = drawOn || drawOff || (argc == 2 && std::strcmp(argv[1], "--rigid-pack-on") == 0);
	const bool packOff = argc == 2 && std::strcmp(argv[1], "--rigid-pack-off") == 0;
	const bool packOther = argc == 2 && std::strcmp(argv[1], "--rigid-pack-no-title") == 0;
	const int packMode = packOn ? 1 : (packOff || packOther) ? 0 : -1;
	if (streamOn || streamOff || packMode >= 0)
	{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && defined(RTS_RENDERER_HAS_D3D11)
		if (!packOther) rts::performance::SelectZeroHourDefaults();
#if defined(RTS_HAS_MESH_TASK_PAGE) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
		if (pageTest) {
			rigidPage = rts::render::RigidPageEnabled();
			lightChain = rts::performance::IsOne(std::getenv("RTS_LIGHT_CHAIN")) ? 1 : 0;
			if (rigidPage != rts::performance::IsOne(std::getenv("RTS_RIGID_PAGE"))) return 1;
			if (writerTest) {
				rigidWriter = rts::render::RigidRunWriterEnabled();
				if (!rigidWriter) return 1;
				rigidPage = true;
			}
		}
#else
		if (pageTest) return 77;
#endif
#else
		return 77;
#endif
	}
	const bool joinOn = streamOn || streamOff || packMode >= 0 ||
		(argc == 2 && std::strcmp(argv[1], "--rigid-join-on") == 0);
	const bool cohortOff = argc == 2 && std::strcmp(argv[1], "--sorted-cohort-off") == 0;
	const bool cohortOn = argc == 2 && std::strcmp(argv[1], "--sorted-cohort-on") == 0;
	SortPackCase sortPack = SortPackCase::None;
	SpriteCase sprites = SpriteCase::None;
	MeshCase meshes = MeshCase::None;
	if (argc == 2)
	{
		if (!std::strcmp(argv[1], "--mesh-lease-off")) meshes = MeshCase::Off;
		if (!std::strcmp(argv[1], "--mesh-lease-on")) meshes = MeshCase::Mesh;
		if (!std::strcmp(argv[1], "--mesh-lease-owner")) meshes = MeshCase::Owner;
		if (!std::strcmp(argv[1], "--mesh-lease-both")) meshes = MeshCase::Both;
		if (!std::strcmp(argv[1], "--mesh-lease-no-title")) meshes = MeshCase::NoTitle;
		if (!std::strcmp(argv[1], "--mesh-lease-writer")) meshes = MeshCase::Writer;
		if (!std::strcmp(argv[1], "--mesh-lease-writer-lane")) meshes = MeshCase::WriterLane;
		if (!std::strcmp(argv[1], "--mesh-lease-skin")) meshes = MeshCase::Skin;
		if (!std::strcmp(argv[1], "--mesh-lease-mapper")) meshes = MeshCase::Mapper;
		if (!std::strcmp(argv[1], "--mesh-lease-tread-stream")) meshes = MeshCase::Tread;
		if (!std::strcmp(argv[1], "--mesh-lease-writer-no-view")) meshes = MeshCase::WriterNoView;
		if (!std::strcmp(argv[1], "--sort-pack-on")) sortPack = SortPackCase::On;
		if (!std::strcmp(argv[1], "--sort-pack-off")) sortPack = SortPackCase::Off;
		if (!std::strcmp(argv[1], "--sort-pack-direct")) sortPack = SortPackCase::Direct;
		if (!std::strcmp(argv[1], "--sort-pack-both")) sortPack = SortPackCase::Both;
		if (!std::strcmp(argv[1], "--sort-pack-no-title")) sortPack = SortPackCase::NoTitle;
		if (!std::strcmp(argv[1], "--sprite-stream-on")) sprites = SpriteCase::On;
		if (!std::strcmp(argv[1], "--sprite-stream-off")) sprites = SpriteCase::Off;
		if (!std::strcmp(argv[1], "--sprite-stream-no-title")) sprites = SpriteCase::NoTitle;
		if (!std::strcmp(argv[1], "--sprite-stream-no-admission")) sprites = SpriteCase::NoAdmission;
#ifdef _WIN64
		if (!std::strcmp(argv[1], "--mesh-lease-typed-state") ||
			!std::strcmp(argv[1], "--mesh-lease-typed-state-off")) {
			meshes = MeshCase::Mapper;
			typedCase = std::strstr(argv[1], "-off") ? TypedCase::Disabled : TypedCase::Enabled;
		}
		if (!std::strcmp(argv[1], "--billboard-lane-typed-state") ||
			!std::strcmp(argv[1], "--billboard-lane-typed-state-off")) {
			sprites = SpriteCase::On;
			billboardCase = BillboardCase::Enabled;
			typedCase = std::strstr(argv[1], "-off") ? TypedCase::Disabled : TypedCase::Enabled;
		}
		if (!std::strcmp(argv[1], "--billboard-lane-warm") ||
			!std::strcmp(argv[1], "--billboard-lane-warm-typed") ||
			!std::strcmp(argv[1], "--billboard-lane-warm-off") ||
			!std::strcmp(argv[1], "--billboard-lane-warm-no-title")) {
			const bool noTitle = std::strstr(argv[1], "-no-title") != nullptr;
			sprites = noTitle ? SpriteCase::NoTitle : SpriteCase::On;
			billboardCase = noTitle ? BillboardCase::Disabled : BillboardCase::Enabled;
			typedCase = std::strstr(argv[1], "-typed") ? TypedCase::Enabled : TypedCase::Disabled;
			warmCase = noTitle || std::strstr(argv[1], "-off") ? 0 : 1;
#if defined(_DEBUG) || defined(DEBUG_CRASHING) || defined(WWDEBUG) || defined(ENABLE_WWPROFILE)
			warmCase = 0;
#endif
		}
		if (!std::strcmp(argv[1], "--billboard-lane-fusion") ||
			!std::strcmp(argv[1], "--billboard-lane-fusion-typed") ||
			!std::strcmp(argv[1], "--billboard-lane-fusion-off") ||
			!std::strcmp(argv[1], "--billboard-lane-fusion-no-title")) {
			const bool noTitle = std::strstr(argv[1], "-no-title") != nullptr;
			sprites = noTitle ? SpriteCase::NoTitle : SpriteCase::On;
			billboardCase = noTitle ? BillboardCase::Disabled : BillboardCase::Enabled;
			typedCase = std::strstr(argv[1], "-typed") ? TypedCase::Enabled : TypedCase::Disabled;
			fusionCase = noTitle || std::strstr(argv[1], "-off") ? 0 : 1;
		}
		if (!std::strcmp(argv[1], "--billboard-lane-point-continue") ||
			!std::strcmp(argv[1], "--billboard-lane-point-continue-typed") ||
			!std::strcmp(argv[1], "--billboard-lane-point-continue-off") ||
			!std::strcmp(argv[1], "--billboard-lane-point-continue-no-title")) {
			const bool noTitle = std::strstr(argv[1], "-no-title") != nullptr;
			sprites = noTitle ? SpriteCase::NoTitle : SpriteCase::On;
			billboardCase = noTitle ? BillboardCase::Disabled : BillboardCase::Enabled;
			typedCase = std::strstr(argv[1], "-typed") ? TypedCase::Enabled : TypedCase::Disabled;
			pointCase = noTitle || std::strstr(argv[1], "-off") ? PointCase::Disabled : PointCase::Enabled;
		}
		if (!std::strcmp(argv[1], "--billboard-lane")) {
			sprites = SpriteCase::On;
			billboardCase = BillboardCase::Enabled;
		}
		if (!std::strcmp(argv[1], "--billboard-lane-off")) {
			sprites = SpriteCase::On;
			billboardCase = BillboardCase::Disabled;
		}
		if (!std::strcmp(argv[1], "--billboard-lane-no-view")) {
			sprites = SpriteCase::Off;
			billboardCase = BillboardCase::NoView;
		}
		if (!std::strcmp(argv[1], "--billboard-lane-no-title") ||
			!std::strcmp(argv[1], "--billboard-lane-typed-state-no-title")) {
			sprites = SpriteCase::NoTitle;
			billboardCase = BillboardCase::Disabled;
			if (std::strstr(argv[1], "-typed-state")) typedCase = TypedCase::Disabled;
		}
#endif
	}
	const bool deferred = sortPack != SortPackCase::None ||
		(argc == 2 && std::strcmp(argv[1], "--deferred-sprites") == 0);
	if (sprites != SpriteCase::None || sortPack != SortPackCase::None || meshes != MeshCase::None)
	{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && \
	defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
		if (sprites != SpriteCase::NoTitle && sortPack != SortPackCase::NoTitle && meshes != MeshCase::NoTitle)
			rts::performance::SelectZeroHourDefaults();
#else
		return 77;
#endif
	}
	// Startup policy is immutable after any execution owner starts. Run each
	// production mode in its own process, before even the invalid-window probe.
	if ((explicitSerial || explicitParallel || copySerial || copyParallel || shadowSerial || shadowParallel ||
		immutableParallel || cohortOff || cohortOn || deferred || joinOff || joinOn || sprites != SpriteCase::None ||
		meshes != MeshCase::None) &&
		!rts::SetPipelineExecutionMode((explicitSerial || copySerial || shadowSerial) ?
			rts::PIPELINE_EXECUTION_SERIAL : rts::PIPELINE_EXECUTION_PARALLEL))
		return 1;
	int result = 0;
	bool skipped = false;
	NativeW3D2 w3d;
	rts::render::NativeW3DRendererDescriptor descriptor;
	descriptor.width = 64;
	descriptor.height = 64;
	descriptor.enableVsync = false;
	descriptor.allowSoftwareFallback = true;
	descriptor.multisampleCount = 4;
	if (w3d.Initialize(0, descriptor) != rts::render::RENDER_RESULT_INVALID_ARGUMENT)
	{
		std::fprintf(stderr, "FAIL: native WW3D2 accepted an invalid window\n");
		return 1;
	}
	HWND window = CreateHiddenWindow();
	if (window == 0)
	{
		std::fprintf(stderr, "FAIL: could not create hidden native window\n");
		return 1;
	}
#if defined(_WIN64)
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (meshes != MeshCase::None)
	{
		int meshResult = TestMeshLease(window, meshes);
		if (!meshResult) meshResult = TestCpuSortingImmediateTriangles(window);
		DestroyWindow(window);
		return meshResult;
	}
#endif
	if (argc == 2 && std::strcmp(argv[1], "--emitter-batch") == 0)
	{
		int emitterResult = TestSortedStreakAdmission(window);
		if (emitterResult == 0) emitterResult = TestCpuSortingImmediateTriangles(window);
		DestroyWindow(window);
		return emitterResult;
	}
	if (cohortOff || cohortOn || deferred || sprites != SpriteCase::None)
	{
		const int parity = TestSortedCohortParity(window, cohortOn, deferred, sprites, sortPack);
		DestroyWindow(window);
		return parity;
	}
#endif
	if (explicitSerial || explicitParallel)
	{
		const int recoveryResult = TestExplicitRecoveryWithOpenFrame(window);
		DestroyWindow(window);
		return recoveryResult;
	}
	if (copySerial || copyParallel)
	{
		int copyResult = TestPublicCopyPreflight(window);
		if (copyResult != 77) copyResult |= TestPublicCopyPreflight(window, true);
		DestroyWindow(window);
		return copyResult;
	}
	if (argc == 2 && std::strcmp(argv[1], "--pinned-completion-poll") == 0)
	{
		int pollResult = TestPinnedCompletionPolling(window);
		if (pollResult != 77) pollResult |= TestPinnedOwnedRecoveryFailure(window);
		DestroyWindow(window);
		return pollResult;
	}
	if (argc == 2 && std::strcmp(argv[1], "--cpu-sorting-immediate") == 0)
	{
		const int immediateResult = TestCpuSortingImmediateTriangles(window);
		DestroyWindow(window);
		return immediateResult;
	}
	if (shadowSerial || shadowParallel || immutableParallel || joinOff || joinOn ||
		(argc == 2 && std::strcmp(argv[1], "--shadow-volume-command") == 0))
	{
		const int shadowResult = TestCompactShadowVolumeCommand(window, immutableParallel,
			joinOn ? 1 : joinOff ? 0 : -1, streamOn, packMode, drawOn ? 1 : drawOff ? 0 : -1);
		DestroyWindow(window);
		return shadowResult;
	}
	if (argc == 2 && std::strcmp(argv[1], "--rigid-scope-owner-thread") == 0)
	{
		const int scopeResult = TestRigidDrawScopeOwnerThread(window);
		DestroyWindow(window);
		return scopeResult;
	}
	const int scopeResult = TestRigidDrawScopeOwnerThread(window);
	if (scopeResult == 77) skipped = true;
	else result |= scopeResult;
	// Keep the owned/borrowed threaded lifecycle fixture independent from the
	// longer native contract sequence below. Earlier negative assertions in the
	// latter must not suppress coverage for capture ordering, failed clear
	// sealing, or the serial borrowed-backend teardown path.
	const int threadedResult = TestBorrowedThreadedCapture(window);
	if (threadedResult == 77)
	{
		DestroyWindow(window);
		return 77;
	}
	result |= threadedResult;
	result |= TestPublicFrameResetRecoversRemovedDevice(window);
	result |= TestResizeRollback(window);
	result |= TestResizeOwnerThread(window);
	result |= TestReacquireFailureFailClosed(window);
	const int shadowResult = TestCompactShadowVolumeCommand(window);
	if (shadowResult == 77) skipped = true;
	else result |= shadowResult;
	const int cpuSortingResult = TestCpuSortingImmediateTriangles(window);
	if (cpuSortingResult == 77)
		skipped = true;
	else
		result |= cpuSortingResult;
	const rts::render::RenderResult initializeResult = w3d.Initialize(window, descriptor);
	if (initializeResult == rts::render::RENDER_RESULT_UNSUPPORTED)
	{
		DestroyWindow(window);
		return NativeFixtureExitCode(result, true);
	}
	result |= Check(initializeResult == rts::render::RENDER_RESULT_OK,
		"native WW3D2 initializes a hidden D3D11 swap chain");
	if (initializeResult == rts::render::RENDER_RESULT_OK)
	{
		rts::render::RenderBackBufferInfo multisampleInfo;
		result |= Check(w3d.Renderer().GetBackBufferInfo(&multisampleInfo) ==
			rts::render::RENDER_RESULT_OK &&
			multisampleInfo.multisampleCount == 4,
			"native WW3D2 publishes its effective 4x scene sample count");
		result |= Check(w3d.Renderer().Resize(80, 72) ==
			rts::render::RENDER_RESULT_OK &&
			w3d.Renderer().GetBackBufferInfo(&multisampleInfo) ==
				rts::render::RENDER_RESULT_OK &&
			multisampleInfo.width == 80 && multisampleInfo.height == 72 &&
			multisampleInfo.multisampleCount == 4,
			"native WW3D2 preserves 4x scene targets across resize");
		result |= Check(w3d.Renderer().Resize(64, 64) ==
			rts::render::RENDER_RESULT_OK,
			"native WW3D2 restores the fixture resolution after MSAA resize");
		result |= TestNativeHardwareZBias(&w3d);
		result |= TestNativeCameraBiasSequences(&w3d);
		result |= TestOwnedLogicalStateCapture();
		result |= TestMaterialPublication(&w3d);
		result |= TestLightEnvironmentCommand(&w3d);
		result |= TestNativeShaderPublication(&w3d);
		result |= TestTrackedPipelineValidityQuery(&w3d);
		result |= TestTextureFilterCommand(&w3d);
		result |= TestNativeCommandsPreservePipelineState(&w3d);
		result |= TestTextureStageGetterValidity(&w3d);
#ifdef _WIN64
		result |= TestTypedSpriteCommands(&w3d);
#endif
		result |= TestGetTransformWithInvalidPipeline(&w3d);
		{
			using namespace rts::render;
			LegacyPipelineState saved;
			GetTrackedLegacyPipelineState(&saved);
			LegacyPipelineState actual;
			result |= Check(w3d.SetGameRenderState(GAME_RENDER_STATE_CULL_MODE,
				GAME_RENDER_CULL_CLOCKWISE) == RENDER_RESULT_OK &&
				GetTrackedLegacyPipelineState(&actual) &&
				actual.rasterizer.cullMode == RENDER_CULL_BACK &&
				actual.rasterizer.frontCounterClockwise,
				"legacy clockwise culling preserves counter-clockwise front faces");
			result |= Check(w3d.SetGameRenderState(GAME_RENDER_STATE_CULL_MODE,
				GAME_RENDER_CULL_COUNTER_CLOCKWISE) == RENDER_RESULT_OK &&
				GetTrackedLegacyPipelineState(&actual) &&
				actual.rasterizer.cullMode == RENDER_CULL_BACK &&
				!actual.rasterizer.frontCounterClockwise,
				"legacy counter-clockwise culling preserves clockwise front faces");
			result |= Check(w3d.SetGameRenderState(GAME_RENDER_STATE_CULL_MODE,
				GAME_RENDER_CULL_NONE) == RENDER_RESULT_OK &&
				GetTrackedLegacyPipelineState(&actual) &&
				actual.rasterizer.cullMode == RENDER_CULL_NONE,
				"legacy no-cull mode preserves both windings");
			TrackLegacyPipelineState(saved);
		}
		{
			using namespace rts::render;
			LegacyPipelineState saved;
			GetTrackedLegacyPipelineState(&saved);
			LegacyPipelineState scene = saved;
			scene.textureStages[0].colorOperation = RENDER_TEXTURE_OP_ADD;
			scene.textureStages[0].alphaOperation = RENDER_TEXTURE_OP_SELECT_ARGUMENT_2;
			scene.textureStages[0].colorArgument1Complement = true;
			scene.textureStages[1].colorOperation = RENDER_TEXTURE_OP_MODULATE;
			scene.textureStages[1].alphaOperation = RENDER_TEXTURE_OP_MODULATE;
			scene.textureStages[0].sampler.addressU = RENDER_TEXTURE_ADDRESS_CLAMP;
			scene.textureStages[0].textureCoordinateIndex = 1;
			scene.textureStages[0].textureTransformEnable = true;
			TrackLegacyPipelineState(scene);
			// Texturing + diffuse modulation, with no detail stage.
			result |= Check(w3d.ApplyGameShaderBits((1U << 16) | (1U << 10)) ==
				RENDER_RESULT_OK, "native UI shader publication succeeds");
			LegacyPipelineState ui;
			result |= Check(GetTrackedLegacyPipelineState(&ui) &&
				ui.textureStages[0].colorOperation == RENDER_TEXTURE_OP_MODULATE &&
				ui.textureStages[0].alphaOperation == RENDER_TEXTURE_OP_MODULATE &&
				!ui.textureStages[0].colorArgument1Complement &&
				ui.textureStages[1].colorOperation == RENDER_TEXTURE_OP_DISABLE &&
				ui.textureStages[1].alphaOperation == RENDER_TEXTURE_OP_DISABLE &&
				ui.textureStages[0].sampler.addressU == RENDER_TEXTURE_ADDRESS_CLAMP &&
				ui.textureStages[0].textureCoordinateIndex == 1 &&
				ui.textureStages[0].textureTransformEnable,
				"native UI shader replaces scene combiners while preserving sampler and UV mapping");
			TrackLegacyPipelineState(saved);
		}
		{
			using namespace rts::render;
			LegacyPipelineState saved;
			GetTrackedLegacyPipelineState(&saved);
			const RenderLegacyVertexProgram programs[] = {
				RENDER_LEGACY_VERTEX_TREES, RENDER_LEGACY_VERTEX_WATER_SEA };
			for (unsigned int pass = 0; pass < 2; ++pass)
			{
				w3d.SetGameLegacyVertexProgram(programs[pass]);
				LegacyPipelineState active;
				result |= Check(GetTrackedLegacyPipelineState(&active) &&
					active.vertexProgram == programs[pass],
					"native scene pass can deliberately select its vertex program");
				w3d.SetGameVertexShader(GAME_VERTEX_XYZDUV1);
				result |= Check(GetTrackedLegacyPipelineState(&active) &&
					active.vertexProgram == RENDER_LEGACY_VERTEX_FIXED_FUNCTION,
					"FVF restore disables the prior water or tree vertex program");
			}
			TrackLegacyPipelineState(saved);
		}
		{
			using namespace rts::render;
			LegacyPipelineState savedPipeline;
			GetTrackedLegacyPipelineState(&savedPipeline);
			LegacyPipelineState uiPipeline = savedPipeline;
			LegacyTextureStageState &stage = uiPipeline.textureStages[0];
			stage.colorOperation = RENDER_TEXTURE_OP_MODULATE;
			stage.alphaOperation = RENDER_TEXTURE_OP_MODULATE;
			stage.cameraSpacePosition = true;
			stage.textureTransformEnable = true;
			stage.projectedCoordinates = true;
			stage.textureTransformCount = 3;
			TrackLegacyPipelineState(uiPipeline);
			LegacyVertexMaterialState material;
			material.textureStageResetMask = 1U;
			material.textureCoordinateIndex[0] = 1U;
			GameRenderCommand command;
			memset(&command, 0, sizeof(command));
			command.type = GAME_RENDER_COMMAND_SET_MATERIAL;
			command.input = &material;
			command.inputBytes = sizeof(material);
			LegacyLogicalState materialBefore;
			GetTrackedLegacyLogicalState(&materialBefore);
			// Render2D submits its prelit material for each batch, while an
			// unchanged ShaderClass may skip reapplying its combiners.
			for (unsigned int batch = 0; batch < 2; ++batch)
			{
				result |= Check(w3d.ExecuteGameRenderCommand(command) ==
					RENDER_RESULT_OK, "native UI material command succeeds");
				LegacyPipelineState actual;
				result |= Check(GetTrackedLegacyPipelineState(&actual) &&
					actual.textureStages[0].colorOperation == RENDER_TEXTURE_OP_MODULATE &&
					actual.textureStages[0].alphaOperation == RENDER_TEXTURE_OP_MODULATE &&
					actual.textureStages[0].textureCoordinateIndex == 1U &&
					!actual.textureStages[0].cameraSpacePosition &&
					!actual.textureStages[0].textureTransformEnable &&
					!actual.textureStages[0].projectedCoordinates &&
					actual.textureStages[0].textureTransformCount == 0U,
					"repeated UI material preserves shader combiners and resets mapping");
				LegacyLogicalState materialAfter;
				result |= Check(GetTrackedLegacyLogicalState(&materialAfter) &&
					std::memcmp(&materialAfter.constants.world, &materialBefore.constants.world,
						sizeof(materialBefore.constants.world)) == 0 &&
					std::memcmp(&materialAfter.constants.view, &materialBefore.constants.view,
						sizeof(materialBefore.constants.view)) == 0 &&
					std::memcmp(&materialAfter.constants.projection, &materialBefore.constants.projection,
						sizeof(materialBefore.constants.projection)) == 0 &&
					std::memcmp(materialAfter.constants.textureTransforms, materialBefore.constants.textureTransforms,
						sizeof(materialBefore.constants.textureTransforms)) == 0 &&
					std::memcmp(materialAfter.constants.vertexShaderConstants, materialBefore.constants.vertexShaderConstants,
						sizeof(materialBefore.constants.vertexShaderConstants)) == 0 &&
					std::memcmp(materialAfter.constants.pixelShaderConstants, materialBefore.constants.pixelShaderConstants,
						sizeof(materialBefore.constants.pixelShaderConstants)) == 0 &&
					materialAfter.texturePresenceMask == materialBefore.texturePresenceMask,
					"pipeline-only material admission preserves transforms, shader constants and textures");
			}
			TrackLegacyPipelineState(savedPipeline);
		}
		{
			using namespace rts::render;
			LegacyPipelineState saved;
			GetTrackedLegacyPipelineState(&saved);
			const unsigned int modes[] = {
				GAME_TEXTURE_COORDINATE_CAMERA_REFLECTION,
				GAME_TEXTURE_COORDINATE_CAMERA_POSITION,
				GAME_TEXTURE_COORDINATE_CAMERA_NORMAL,
				GAME_TEXTURE_COORDINATE_PASSTHROUGH };
			const bool normal[] = { false, false, true, false };
			const bool position[] = { false, true, false, false };
			const bool reflection[] = { true, false, false, false };
			for (unsigned int mode = 0; mode < 4; ++mode)
			{
				GameRenderCommand command;
				memset(&command, 0, sizeof(command));
				command.type = GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE;
				command.value0 = 0;
				command.value1 = GAME_TEXTURE_STAGE_COORDINATE_INDEX;
				command.value2 = modes[mode] | 3U;
				LegacyPipelineState actual;
				result |= Check(w3d.ExecuteGameRenderCommand(command) ==
					RENDER_RESULT_OK && GetTrackedLegacyPipelineState(&actual) &&
					actual.textureStages[0].textureCoordinateIndex == 3U &&
					actual.textureStages[0].cameraSpaceNormal == normal[mode] &&
					actual.textureStages[0].cameraSpacePosition == position[mode] &&
					actual.textureStages[0].cameraSpaceReflectionVector ==
						reflection[mode],
					"coordinate-generation mode decodes as one exclusive legacy mode");
			}
			TrackLegacyPipelineState(saved);
		}
		result |= TestPlainTransformPreservesFiniteBits(&w3d);
		result |= TestPlainTransformRejectsNonfiniteValues(&w3d);
		result |= TestStencilStateEncoding(&w3d);
		const bool usesDedicatedThreadedOwner =
			rts::render::NativeW3DRecoveryTestAccess::IsThreaded(
				&w3d.Renderer());
		result |= Check(usesDedicatedThreadedOwner,
			"native WW3D2 uses the dedicated threaded render owner");
		if (usesDedicatedThreadedOwner)
		{
			bool overlapFramesSucceeded = true;
			for (unsigned int frame = 0; frame != 72 && overlapFramesSucceeded;
				++frame)
			{
				if (w3d.BeginGameDisplayIteration() !=
					rts::render::RENDER_RESULT_OK ||
					w3d.Renderer().BeginFrame() !=
						rts::render::RENDER_RESULT_OK ||
					w3d.Renderer().EndFrame(true) !=
						rts::render::RENDER_RESULT_OK)
					overlapFramesSucceeded = false;
			}
			result |= Check(overlapFramesSucceeded,
				"native WW3D2 services completed frames before the mailbox fills");
		}

		rts::render::RenderResourceStatistics beforeOffOwnerShutdown;
		result |= Check(rts::render::NativeW3DRecoveryTestAccess::
			GetResourceStatistics(&w3d.Renderer(), &beforeOffOwnerShutdown) ==
				rts::render::RENDER_RESULT_OK,
			"native WW3D2 reads resource state before off-owner shutdown");
		ShutdownRequest shutdownRequest;
		shutdownRequest.owner = &w3d;
		shutdownRequest.result = rts::render::RENDER_RESULT_OK;
		HANDLE shutdownThread = CreateThread(0, 0, ShutdownFromWorker,
			&shutdownRequest, 0, 0);
		result |= Check(shutdownThread != 0,
			"native WW3D2 starts an off-owner shutdown probe");
		if (shutdownThread != 0)
		{
			WaitForSingleObject(shutdownThread, INFINITE);
			CloseHandle(shutdownThread);
		}
		rts::render::RenderResourceStatistics afterOffOwnerShutdown;
		result |= Check(shutdownRequest.result ==
			rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			w3d.IsInitialized() &&
			rts::render::GetGameRenderClientNativeOwner() == &w3d &&
			rts::render::NativeW3DRecoveryTestAccess::GetResourceStatistics(
				&w3d.Renderer(), &afterOffOwnerShutdown) ==
				rts::render::RENDER_RESULT_OK &&
			afterOffOwnerShutdown.liveHandles == beforeOffOwnerShutdown.liveHandles &&
			afterOffOwnerShutdown.bufferCount == beforeOffOwnerShutdown.bufferCount &&
			afterOffOwnerShutdown.textureCount == beforeOffOwnerShutdown.textureCount &&
			afterOffOwnerShutdown.nativeResourceCount ==
				beforeOffOwnerShutdown.nativeResourceCount,
			"off-owner shutdown leaves publication and resources untouched");

		NativeVertex vertices[3] = {
			{ -0.5f, -0.5f, 0.0f, 0xffffffffU },
			{  0.0f,  0.5f, 0.0f, 0xffffffffU },
			{  0.5f, -0.5f, 0.0f, 0xffffffffU }
		};
		rts::render::BufferDescriptor bufferDescriptor;
		bufferDescriptor.byteCount = sizeof(vertices);
		bufferDescriptor.stride = sizeof(NativeVertex);
		bufferDescriptor.binding = rts::render::RENDER_BUFFER_VERTEX;
		bufferDescriptor.usage = rts::render::RENDER_USAGE_IMMUTABLE;
		rts::render::GpuHandle vertexBuffer;
		result |= Check(w3d.Resources().CreateBuffer(bufferDescriptor, vertices,
			sizeof(vertices), &vertexBuffer) == rts::render::RENDER_RESULT_OK,
			"native WW3D2 creates a logical vertex buffer");
		rts::render::BufferDescriptor staticDescriptor = bufferDescriptor;
		staticDescriptor.usage = rts::render::RENDER_USAGE_DEFAULT;
		rts::render::GpuHandle staticVertexBuffer;
		result |= Check(w3d.Resources().CreateBuffer(staticDescriptor, vertices,
			sizeof(vertices), &staticVertexBuffer) ==
				rts::render::RENDER_RESULT_OK,
			"native WW3D2 creates recoverable static geometry");
		rts::render::BufferDescriptor dynamicDescriptor = bufferDescriptor;
		dynamicDescriptor.usage = rts::render::RENDER_USAGE_DYNAMIC;
		rts::render::GpuHandle dynamicVertexBuffer;
	result |= Check(w3d.Resources().CreateBuffer(dynamicDescriptor, vertices,
		sizeof(vertices), &dynamicVertexBuffer) ==
				rts::render::RENDER_RESULT_OK,
		"native WW3D2 creates explicitly unrestorable dynamic geometry");
	// A buffer created without an initial image has no committed draw range.
	// Its first full write is intentionally made inside a threaded frame so the
	// range must remain unpublished until the aggregate observes completion.
	rts::render::GpuHandle completionBuffer;
	result |= Check(w3d.Resources().CreateBuffer(staticDescriptor, 0, 0,
		&completionBuffer) == rts::render::RENDER_RESULT_OK,
		"native WW3D2 creates a buffer for completion publication");
	if (completionBuffer.isValid())
	{
		rts::render::GpuHandle unpublishedRange;
		const rts::render::RenderResult completionBegin =
			w3d.Renderer().BeginFrame();
		const rts::render::RenderResult updateResult = completionBegin ==
			rts::render::RENDER_RESULT_OK ? w3d.Resources().UpdateBuffer(
				completionBuffer, vertices, sizeof(vertices), 0,
				rts::render::RENDER_BUFFER_UPDATE_PRESERVE) :
			rts::render::RENDER_RESULT_INVALID_ARGUMENT;
		const rts::render::RenderResult beforeCompletion = updateResult ==
			rts::render::RENDER_RESULT_OK ?
			w3d.Resources().AcquireVertexBufferRange(completionBuffer,
				sizeof(NativeVertex), 0, 0, 3, &unpublishedRange) :
			rts::render::RENDER_RESULT_INVALID_ARGUMENT;
		const rts::render::RenderResult completionEnd = completionBegin ==
			rts::render::RENDER_RESULT_OK ? w3d.Renderer().EndFrame(true) :
			rts::render::RENDER_RESULT_INVALID_ARGUMENT;
		const rts::render::RenderResult completionFence = completionEnd ==
			rts::render::RENDER_RESULT_OK ? w3d.Renderer().DrainThreaded() :
			rts::render::RENDER_RESULT_INVALID_ARGUMENT;
		const rts::render::RenderResult completionService = completionFence ==
			rts::render::RENDER_RESULT_OK ? w3d.BeginGameDisplayIteration() :
			rts::render::RENDER_RESULT_INVALID_ARGUMENT;
		rts::render::GpuHandle publishedRange;
		const rts::render::RenderResult afterCompletion = completionService ==
			rts::render::RENDER_RESULT_OK ?
			w3d.Resources().AcquireVertexBufferRange(completionBuffer,
				sizeof(NativeVertex), 0, 0, 3, &publishedRange) :
			rts::render::RENDER_RESULT_INVALID_ARGUMENT;
		result |= Check(updateResult == rts::render::RENDER_RESULT_OK &&
			beforeCompletion == rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
			!unpublishedRange.isValid() && completionEnd ==
			rts::render::RENDER_RESULT_OK && completionFence ==
			rts::render::RENDER_RESULT_OK && completionService ==
			rts::render::RENDER_RESULT_OK && afterCompletion ==
			rts::render::RENDER_RESULT_OK && publishedRange.isValid(),
			"native WW3D2 publishes an in-frame buffer range after completion");
		result |= Check(w3d.Resources().Destroy(completionBuffer),
			"native WW3D2 destroys the completion publication buffer");
	}
	rts::render::NativeDrawPacket packet;
		ConfigurePacket(&packet, vertexBuffer);
		rts::render::LegacyLogicalState state;
		const rts::render::RenderViewport viewport(0.0f, 0.0f, 64.0f,
			64.0f, 0.0f, 1.0f);
		result |= Check(w3d.Renderer().BeginFrame() == rts::render::RENDER_RESULT_OK,
			"native WW3D2 begins a hidden frame");
		result |= Check(w3d.Renderer().SetViewport(viewport) ==
			rts::render::RENDER_RESULT_OK,
			"native WW3D2 applies a neutral viewport descriptor");
		result |= Check(w3d.Renderer().Submit(w3d.Resources(), state, packet) ==
			rts::render::RENDER_RESULT_OK,
			"native WW3D2 submits a triangle through the logical facade");
		// DynamicMesh binds the complete sorting allocation once, then emits
		// per-material runs with narrower index/minimum-vertex ranges.  The
		// command sink must retain the source offsets while validating and
		// copying only the requested sub-range for the deferred sorter.
		const unsigned int sortedStride = rts::render::LegacyFvfVertexSize(
			rts::render::GAME_VERTEX_XYZNDUV2);
		unsigned char sortedVertices[4 * 44] = {};
		const unsigned short sortedIndices[6] = { 2, 3, 4, 3, 4, 5 };
		result |= Check(sortedStride == 44U,
			"dynamic sorting FVF keeps its historical 44-byte stride");
		if (sortedStride == 44U)
		{
			rts::render::GameRenderCommand command = {};
			command.type = rts::render::GAME_RENDER_COMMAND_APPLY_RENDER_STATE_CHANGES;
			result |= Check(w3d.ExecuteGameRenderCommand(command) ==
				rts::render::RENDER_RESULT_OK,
				"native command sink seeds sorted draw state");

			command = {};
			command.type = rts::render::GAME_RENDER_COMMAND_SET_VERTEX_BUFFER;
			command.value0 = rts::render::GAME_VERTEX_XYZNDUV2;
			command.value1 = sortedStride;
			command.value2 = 2U;
			command.value3 = 4U;
			command.value4 = 2U * sortedStride;
			command.input = sortedVertices;
			command.inputBytes = sizeof(sortedVertices);
			result |= Check(w3d.ExecuteGameRenderCommand(command) ==
				rts::render::RENDER_RESULT_OK,
				"native command sink binds the full sorted vertex allocation");

			command = {};
			command.type = rts::render::GAME_RENDER_COMMAND_SET_INDEX_BUFFER;
			command.value0 = rts::render::RENDER_FORMAT_R16_UINT;
			command.value1 = 0U;
			command.value2 = 6U;
			command.input = sortedIndices;
			command.inputBytes = sizeof(sortedIndices);
			result |= Check(w3d.ExecuteGameRenderCommand(command) ==
				rts::render::RENDER_RESULT_OK,
				"native command sink binds the full sorted index allocation");

			command = {};
			command.type = rts::render::GAME_RENDER_COMMAND_DRAW_SORTED_TRIANGLES;
			command.value0 = 0U;
			command.value1 = 1U;
			command.value2 = 1U;
			command.value3 = 1U;
			result |= Check(w3d.ExecuteGameRenderCommand(command) ==
				rts::render::RENDER_RESULT_INVALID_ARGUMENT,
				"native sorted draw rejects a minimum vertex range below its binding");

			command.value0 = 6U;
			command.value2 = 3U;
			command.value3 = 3U;
			result |= Check(w3d.ExecuteGameRenderCommand(command) ==
				rts::render::RENDER_RESULT_INVALID_ARGUMENT,
				"native sorted draw rejects an index range beyond its binding");
			// Invalid commands deliberately latch the active frame failure. Close
			// that negative-test frame and start a clean one before exercising the
			// accepted sub-range; this also verifies failure propagation rather than
			// allowing the negative cases to hide a later success.
			result |= Check(w3d.Renderer().EndFrame(false) ==
				rts::render::RENDER_RESULT_INVALID_ARGUMENT,
				"native sorted command failures propagate at frame end");
			result |= Check(w3d.Renderer().BeginFrame() ==
				rts::render::RENDER_RESULT_OK,
				"native sorted command test starts a clean frame");

			command.value0 = 3U;
			command.value2 = 3U;
			command.value3 = 3U;
			result |= Check(w3d.ExecuteGameRenderCommand(command) ==
				rts::render::RENDER_RESULT_OK,
				"native sorted draw accepts a DynamicMesh sub-range");
			result |= Check(w3d.FlushGameSortedTriangles() ==
				rts::render::RENDER_RESULT_OK,
				"native sorted sub-range copies the selected vertex/index data");
			const rts::render::RenderResult sortedEndResult =
				w3d.Renderer().EndFrame(false);
			const rts::render::RenderResult sortedFinalizeResult =
				sortedEndResult == rts::render::RENDER_RESULT_OK ?
				w3d.Renderer().FinalizeEndedFrame(false) :
				rts::render::RENDER_RESULT_INVALID_ARGUMENT;
			result |= Check(sortedEndResult == rts::render::RENDER_RESULT_OK &&
				sortedFinalizeResult == rts::render::RENDER_RESULT_OK,
				"native sorted success frame closes before cleanup fault injection");
			result |= Check(rts::render::NativeW3DRecoveryTestAccess::
				ConfigureResourceFault(&w3d.Renderer(),
					rts::render::RENDER_RESOURCE_FAULT_BUFFER_DESTRUCTION, 1,
					rts::render::RENDER_RESULT_FAILED) ==
					rts::render::RENDER_RESULT_OK,
				"native sorted cleanup fault injection arms one buffer refusal");
			rts::render::RenderResourceStatistics beforeCleanupFault;
			result |= Check(rts::render::NativeW3DRecoveryTestAccess::
				GetResourceStatistics(&w3d.Renderer(), &beforeCleanupFault) ==
					rts::render::RENDER_RESULT_OK,
				"native sorted cleanup test reads the pre-fault resource count");
			result |= Check(w3d.Renderer().BeginFrame() ==
				rts::render::RENDER_RESULT_OK,
				"native sorted cleanup test starts a faulted frame");
			rts::render::NativeSortedDraw faultDraw(state);
			faultDraw.packet.vertexStride = sizeof(NativeVertex);
			faultDraw.packet.vertexLayout.stride = sizeof(NativeVertex);
			faultDraw.packet.vertexLayout.elementCount = 2;
			faultDraw.packet.vertexLayout.elements[0].semantic =
				rts::render::RENDER_VERTEX_SEMANTIC_POSITION;
			faultDraw.packet.vertexLayout.elements[0].semanticIndex = 0;
			faultDraw.packet.vertexLayout.elements[0].format =
				rts::render::RENDER_VERTEX_DATA_FLOAT3;
			faultDraw.packet.vertexLayout.elements[0].byteOffset = 0;
			faultDraw.packet.vertexLayout.elements[1].semantic =
				rts::render::RENDER_VERTEX_SEMANTIC_DIFFUSE;
			faultDraw.packet.vertexLayout.elements[1].semanticIndex = 0;
			faultDraw.packet.vertexLayout.elements[1].format =
				rts::render::RENDER_VERTEX_DATA_COLOR_BGRA8;
			faultDraw.packet.vertexLayout.elements[1].byteOffset = 12;
			faultDraw.packet.vertexCount = 3;
			faultDraw.packet.indexCount = 3;
			faultDraw.packet.indexed = true;
			const unsigned short faultIndices[3] = { 0, 1, 2 };
			unsigned int submittedFaultDraws = 0;
			const rts::render::RenderResult cleanupFaultResult =
				w3d.SubmitNativeSortedBatch(&faultDraw, 1, vertices,
					sizeof(vertices), faultIndices, sizeof(faultIndices),
					&submittedFaultDraws);
			// A changed vertex shape grows the reusable scratch allocation. Its old
			// handle retirement remains synchronous; refusal must fail the batch
			// while the new candidate is rolled back.
			// Always close the packet, even if an earlier assertion fails.
			const rts::render::RenderResult faultEnd = w3d.Renderer().EndFrame(false);
			const rts::render::RenderResult faultSubmit = faultEnd ==
				rts::render::RENDER_RESULT_OK ?
				w3d.Renderer().FinalizeEndedFrame(false) : faultEnd;
			const rts::render::RenderResult faultFence = w3d.Renderer().DrainThreaded();
			if (cleanupFaultResult != rts::render::RENDER_RESULT_FAILED ||
				faultEnd != rts::render::RENDER_RESULT_FAILED ||
				faultSubmit != rts::render::RENDER_RESULT_FAILED ||
				faultFence != rts::render::RENDER_RESULT_OK)
				std::fprintf(stderr, "Sorted cleanup: admission=%d draws=%u end=%d submit=%d fence=%d\n",
					cleanupFaultResult, submittedFaultDraws, faultEnd, faultSubmit, faultFence);
			rts::render::RenderResourceStatistics afterCleanupFault;
			result |= Check(cleanupFaultResult ==
				rts::render::RENDER_RESULT_FAILED && submittedFaultDraws == 0 &&
				faultEnd == rts::render::RENDER_RESULT_FAILED &&
				faultSubmit == rts::render::RENDER_RESULT_FAILED &&
				faultFence == rts::render::RENDER_RESULT_OK,
				"native sorted scratch retirement refusal rolls back growth and fails frame end");
			result |= Check(rts::render::NativeW3DRecoveryTestAccess::
				GetResourceStatistics(&w3d.Renderer(), &afterCleanupFault) ==
					rts::render::RENDER_RESULT_OK &&
					afterCleanupFault.liveHandles == beforeCleanupFault.liveHandles &&
					afterCleanupFault.bufferCount == beforeCleanupFault.bufferCount,
				"native sorted scratch growth rollback leaves no candidate allocation");
			const rts::render::RenderResult faultBoundary = w3d.BeginGameDisplayIteration();
			if (faultBoundary != rts::render::RENDER_RESULT_OK)
				std::fprintf(stderr, "Sorted cleanup: display boundary=%d\n", faultBoundary);
			result |= Check(faultBoundary ==
				rts::render::RENDER_RESULT_OK,
				"native sorted cleanup frame leaves no unreported asynchronous failure");
			result |= Check(w3d.Renderer().BeginFrame() ==
				rts::render::RENDER_RESULT_OK,
				"native sorted cleanup test starts a clean recovery frame");
		}
		rts::render::NativeDrawPacket invalidLayoutPacket = packet;
		invalidLayoutPacket.vertexLayout.elementCount =
			rts::render::RenderVertexLayout::MAX_ELEMENT_COUNT + 1;
		result |= Check(w3d.Renderer().Submit(w3d.Resources(), state,
			invalidLayoutPacket) == rts::render::RENDER_RESULT_INVALID_ARGUMENT,
			"native WW3D2 bounds neutral vertex layout descriptors");
		result |= Check(w3d.Renderer().EndFrame(true) == rts::render::RENDER_RESULT_OK,
			"native WW3D2 presents a hidden D3D11 frame");
		result |= TestSortedScratchRendering(&w3d);
		result |= Check(w3d.RecoverDevice() == rts::render::RENDER_RESULT_OK,
			"native WW3D2 recovers a hidden D3D11 device");
		result |= Check(w3d.Renderer().GetBackBufferInfo(&multisampleInfo) ==
			rts::render::RENDER_RESULT_OK &&
			multisampleInfo.multisampleCount == 4,
			"native WW3D2 preserves 4x scene targets through device recovery");
		result |= Check(w3d.Renderer().BeginFrame() == rts::render::RENDER_RESULT_OK,
			"native WW3D2 begins a frame after device recovery");
		result |= Check(w3d.Renderer().Submit(w3d.Resources(), state, packet) ==
			rts::render::RENDER_RESULT_OK,
			"native WW3D2 republishes immutable creation bytes through recovery");
		rts::render::NativeDrawPacket staticPacket;
		ConfigurePacket(&staticPacket, staticVertexBuffer);
		result |= Check(w3d.Renderer().Submit(w3d.Resources(), state,
			staticPacket) == rts::render::RENDER_RESULT_OK,
			"native WW3D2 republishes DEFAULT static bytes through recovery");
		rts::render::NativeDrawPacket dynamicPacket;
		ConfigurePacket(&dynamicPacket, dynamicVertexBuffer);
		result |= Check(w3d.Renderer().Submit(w3d.Resources(), state,
			dynamicPacket) == rts::render::RENDER_RESULT_INVALID_ARGUMENT,
			"native WW3D2 fails closed for dynamic bytes after recovery");
		result |= Check(w3d.Renderer().EndFrame(true) == rts::render::RENDER_RESULT_OK,
			"native WW3D2 presents after device recovery");

		rts::render::NativeW3DResources *deferredResources =
			new rts::render::NativeW3DResources(2);
		result |= Check(deferredResources != 0 &&
			deferredResources->Bind(&w3d.Renderer()) == rts::render::RENDER_RESULT_OK,
			"a detached resource table binds to the shared native render state");
		if (deferredResources != 0)
		{
			rts::render::GpuHandle deferredBuffer;
			result |= Check(deferredResources->CreateBuffer(bufferDescriptor, vertices,
				sizeof(vertices), &deferredBuffer) == rts::render::RENDER_RESULT_OK,
				"detached resources create owner-thread handles before worker teardown");
			DestroyResourcesRequest destroyRequest;
			destroyRequest.resources = deferredResources;
			HANDLE destroyThread = CreateThread(0, 0, DestroyResourcesFromWorker,
				&destroyRequest, 0, 0);
			result |= Check(destroyThread != 0,
				"resource teardown worker starts");
			if (destroyThread != 0)
			{
				WaitForSingleObject(destroyThread, INFINITE);
				CloseHandle(destroyThread);
				result |= Check(destroyRequest.resources == 0 &&
					w3d.Renderer().PendingCleanup() == 1,
					"off-owner resource teardown queues one owner cleanup packet");
				const rts::render::RenderResult cleanupFrameBegin =
					w3d.Renderer().BeginFrame();
				const rts::render::RenderResult cleanupFrameEnd =
					cleanupFrameBegin == rts::render::RENDER_RESULT_OK ?
					w3d.Renderer().EndFrame(false) :
					rts::render::RENDER_RESULT_INVALID_ARGUMENT;
				const rts::render::RenderResult cleanupFrameFinalize =
					cleanupFrameEnd == rts::render::RENDER_RESULT_OK ?
					w3d.Renderer().FinalizeEndedFrame(false) :
					rts::render::RENDER_RESULT_INVALID_ARGUMENT;
				result |= Check(cleanupFrameBegin == rts::render::RENDER_RESULT_OK &&
					cleanupFrameEnd == rts::render::RENDER_RESULT_OK &&
					cleanupFrameFinalize == rts::render::RENDER_RESULT_OK &&
					w3d.Renderer().PendingCleanup() == 0,
					"the next render frame drains detached resource cleanup on its owner");
			}
		}
	}
	result |= TestNativeOneShotCapture(&w3d);
	CaptureProbe completedCapture;
	completedCapture.owner = &w3d;
	completedCapture.completed = 0;
	completedCapture.cancelled = 0;
	completedCapture.cancellationReason = rts::render::RENDER_RESULT_OK;
	completedCapture.attemptShutdown = false;
	completedCapture.shutdownResult = rts::render::RENDER_RESULT_OK;
	completedCapture.frameWasOpen = true;
	completedCapture.presentCalls = 0;
	completedCapture.presentCallsAtCompletion = 0;
	completedCapture.inspectFirstPixel = true;
	completedCapture.firstPixelIsOpaqueRed = false;
	rts::render::RenderCaptureRequestDescriptor captureDescriptor;
	captureDescriptor.kind = rts::render::RENDER_CAPTURE_WW3D_SCREENSHOT;
	captureDescriptor.consumer = &completedCapture;
	captureDescriptor.completed = CaptureCompleted;
	captureDescriptor.cancelled = CaptureCancelled;
	rts::render::RenderCaptureHandle captureHandle;
	result |= Check(w3d.QueueGameBackBufferCapture(captureDescriptor,
		&captureHandle) == rts::render::RENDER_RESULT_OK,
		"native WW3D2 queues a capture before frame teardown");
	result |= Check(w3d.Renderer().BeginFrame() ==
		rts::render::RENDER_RESULT_OK,
		"native WW3D2 begins a frame for ordered capture");
	rts::render::GameRenderCommand clearCaptureCommand = {};
	clearCaptureCommand.type =
		rts::render::GAME_RENDER_COMMAND_CLEAR_RENDER_TARGETS;
	clearCaptureCommand.value0 = rts::render::RENDER_CLEAR_COLOR;
	clearCaptureCommand.float0 = 1.0f;
	clearCaptureCommand.float1 = 0.0f;
	clearCaptureCommand.float2 = 0.0f;
	clearCaptureCommand.float3 = 1.0f;
	clearCaptureCommand.float4 = 1.0f;
	result |= Check(w3d.ExecuteGameRenderCommand(clearCaptureCommand) ==
		rts::render::RENDER_RESULT_OK,
		"native WW3D2 clears the multisampled scene for capture");
	rts::render::GameRenderCommand endRenderCommand = {};
	endRenderCommand.type = rts::render::GAME_RENDER_COMMAND_END_RENDER;
	endRenderCommand.value0 = 1;
	result |= Check(w3d.ExecuteGameRenderCommand(endRenderCommand) ==
		rts::render::RENDER_RESULT_OK && completedCapture.completed == 1 &&
		completedCapture.cancelled == 0 && !completedCapture.frameWasOpen &&
		completedCapture.firstPixelIsOpaqueRed,
		"END_RENDER resolves MSAA before capture and presents after readback");

	CaptureProbe cancelledCapture;
	cancelledCapture.owner = &w3d;
	cancelledCapture.completed = 0;
	cancelledCapture.cancelled = 0;
	cancelledCapture.cancellationReason = rts::render::RENDER_RESULT_OK;
	cancelledCapture.attemptShutdown = false;
	cancelledCapture.shutdownResult = rts::render::RENDER_RESULT_OK;
	cancelledCapture.frameWasOpen = true;
	cancelledCapture.presentCalls = 0;
	cancelledCapture.presentCallsAtCompletion = 0;
	cancelledCapture.inspectFirstPixel = false;
	cancelledCapture.firstPixelIsOpaqueRed = false;
	captureDescriptor.consumer = &cancelledCapture;
	result |= Check(w3d.QueueGameBackBufferCapture(captureDescriptor,
		&captureHandle) == rts::render::RENDER_RESULT_OK,
		"native WW3D2 queues a capture for failure cancellation");
	result |= Check(w3d.Renderer().BeginFrame() ==
		rts::render::RENDER_RESULT_OK,
		"native WW3D2 begins a frame for capture cancellation");
	rts::render::GameRenderCommand invalidFrameCommand = {};
	invalidFrameCommand.type = rts::render::GAME_RENDER_COMMAND_SET_TEXTURE;
	invalidFrameCommand.value0 = rts::render::LEGACY_TEXTURE_STAGE_COUNT;
	result |= Check(w3d.ExecuteGameRenderCommand(invalidFrameCommand) ==
		rts::render::RENDER_RESULT_INVALID_ARGUMENT,
		"native WW3D2 latches a frame command failure before capture");
	result |= Check(w3d.ExecuteGameRenderCommand(endRenderCommand) ==
		rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
		cancelledCapture.completed == 0 && cancelledCapture.cancelled == 1 &&
		cancelledCapture.cancellationReason ==
			rts::render::RENDER_RESULT_INVALID_ARGUMENT,
		"END_RENDER cancels capture when frame teardown fails");

	CaptureProbe flippedCapture;
	flippedCapture.owner = &w3d;
	flippedCapture.completed = 0;
	flippedCapture.cancelled = 0;
	flippedCapture.cancellationReason = rts::render::RENDER_RESULT_OK;
	flippedCapture.attemptShutdown = false;
	flippedCapture.shutdownResult = rts::render::RENDER_RESULT_OK;
	flippedCapture.frameWasOpen = true;
	flippedCapture.presentCalls = 0;
	flippedCapture.presentCallsAtCompletion = 0;
	flippedCapture.inspectFirstPixel = false;
	flippedCapture.firstPixelIsOpaqueRed = false;
	captureDescriptor.consumer = &flippedCapture;
	result |= Check(w3d.QueueGameBackBufferCapture(captureDescriptor,
		&captureHandle) == rts::render::RENDER_RESULT_OK &&
		w3d.Renderer().BeginFrame() == rts::render::RENDER_RESULT_OK,
		"native WW3D2 begins a frame for FLIP capture");
	rts::render::GameRenderCommand flipCommand = {};
	flipCommand.type = rts::render::GAME_RENDER_COMMAND_FLIP_RENDERER;
	result |= Check(w3d.ExecuteGameRenderCommand(flipCommand) ==
		rts::render::RENDER_RESULT_OK && flippedCapture.completed == 1 &&
		flippedCapture.cancelled == 0 && !flippedCapture.frameWasOpen,
		"FLIP ends before capture and presents through the native seam");

	result |= Check(w3d.Shutdown() == rts::render::RENDER_RESULT_OK,
		"native WW3D2 shuts down after a presented frame");
	result |= TestOffOwnerAggregatePublication(window);
	DestroyWindow(window);
	if (result != 0)
	{
		return result;
	}
	if (w3d.Shutdown() != rts::render::RENDER_RESULT_OK)
	{
		std::fprintf(stderr, "FAIL: native WW3D2 shutdown was not deterministic\n");
		return 1;
	}
	return NativeFixtureExitCode(result, skipped);
}
