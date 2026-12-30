/*
** Command & Conquer Generals(tm)
** Copyright 2026 TheSuperHackers
**
** Native title-owned portion of the renderer-neutral WW3D2 seam.
**
** Camera, material, and light objects are title ABI types, so their
** conversion belongs beside the title WW3D2 sources.  The owner receives
** only synchronous renderer-neutral values and never retains these objects.
*/

#include "Utility/CppMacros.h"
#include "Renderer/RenderGameClient.h"
#include "Renderer/RenderGameClientNative.h"
#include "Renderer/LegacyColorPacking.h"
#ifdef _WIN64
#include "Renderer/GameDirectionalLights.h"
#include "Renderer/MeshLightEnvironment.h"
#endif
#include "dx8renderer.h"
#include "camera.h"
#include "lightenvironment.h"
#include "shader.h"
#include "statistics.h"
#include "vertmaterial.h"
#include "ww3d.h"
#include "WWMath/matrix3d.h"
#include "WWMath/matrix4.h"

#include <cmath>
#include <math.h>
#include <string.h>
#ifdef RTS_HAS_TREAD_MATERIAL
#include <typeinfo>
#endif

namespace
{

using namespace rts::render;

// The snapshot is a value transfer, not a pointer alias.  Keep this check
// close to the copy code so a future contract change cannot silently change
// the row-major matrix payload used by the native owner.
typedef char GameCameraSnapshotMatrixLayoutCheck[
	sizeof(RenderMatrix4) == sizeof(float) * 16 ? 1 : -1];

bool IsOperationalOwner(IGameRenderClientNativeOwner *owner)
{
	return owner != 0 && owner->IsInitialized() && owner->IsOperational();
}

RenderResult SubmitCommand(IGameRenderClientNativeOwner *owner,
	const GameRenderCommand &command)
{
	const RenderResult result = owner->ExecuteGameRenderCommand(command);
	if (result != RENDER_RESULT_OK)
		owner->RecordGameFailure(result);
	return result;
}

void CopyMatrix(const Matrix4x4 &source, RenderMatrix4 *destination)
{
	for (unsigned int row = 0; row < 4; ++row)
	{
		for (unsigned int column = 0; column < 4; ++column)
			destination->values[column * 4 + row] = source[row][column];
	}
}

void CopyMatrix(const Matrix3D &source, RenderMatrix4 *destination)
{
	for (unsigned int row = 0; row < 3; ++row)
	{
		for (unsigned int column = 0; column < 4; ++column)
			destination->values[column * 4 + row] = source[row][column];
	}
	destination->values[3] = 0.0f;
	destination->values[7] = 0.0f;
	destination->values[11] = 0.0f;
	destination->values[15] = 1.0f;
}

}

namespace rts
{
namespace render
{

void SetGameShader(const ShaderClass &shader)
{
	// Apply only reads the instance bits and updates the process-wide shader
	// cache.  Copying keeps this const facade honest while retaining the exact
	// ShaderClass::Apply path used by direct title calls.
	ShaderClass appliedShader(shader);
	appliedShader.Apply();
}

RenderResult SetGameShaderCullInverted(bool inverted)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
		return RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult result = owner->SetGameShaderCullInverted(inverted);
	if (result != RENDER_RESULT_OK)
		owner->RecordGameFailure(result);
	return result;
}

static void ReadVertexMaterial(const VertexMaterialClass *material, LegacyVertexMaterialState &state)
{
	if (material != 0)
	{
		// The historical color-source and UV accessors predate const-correctness;
		// they only read the material and do not alter its state.
		VertexMaterialClass *mutableMaterial =
			const_cast<VertexMaterialClass *>(material);
		state.material = mutableMaterial->Get_Renderer_Material_State();
		state.lightingEnable = WW3D::Is_Coloring_Enabled() ? false :
			mutableMaterial->Get_Lighting();
		state.ambientMaterialSource =
			static_cast<RenderMaterialSource>(
				mutableMaterial->Get_Ambient_Color_Source());
		state.diffuseMaterialSource =
			static_cast<RenderMaterialSource>(
				mutableMaterial->Get_Diffuse_Color_Source());
		state.emissiveMaterialSource =
			static_cast<RenderMaterialSource>(
				mutableMaterial->Get_Emissive_Color_Source());
		for (unsigned int stage = 0;
			stage < MeshBuilderClass::MAX_STAGES; ++stage)
		{
			state.textureCoordinateIndex[stage] = static_cast<unsigned int>(
				mutableMaterial->Get_UV_Source(stage));
			if (mutableMaterial->Peek_Mapper(stage) == 0)
				state.textureStageResetMask |= 1U << stage;
		}
	}
}

void PublishVertexMaterial(const NativeGameRenderOwnerScope &scope,
	const VertexMaterialClass *material, const LegacyVertexMaterialState &state)
{
#ifdef RTS_HAS_MAPPER_STREAM
	GameMapperStream stream;
	RenderResult result;
	if (stream.TryPublish(scope, state, result))
	{
		if (result != RENDER_RESULT_OK) return;
	}
	else
#endif
	{
		GameRenderCommand command;
		memset(&command, 0, sizeof(command));
		command.type = GAME_RENDER_COMMAND_SET_MATERIAL;
		command.input = &state;
		command.inputBytes = sizeof(state);
		if (SubmitCommand(scope.Get(), command) != RENDER_RESULT_OK)
			return;
	}
	// Direct mesh submissions use this facade without VertexMaterial::Apply.
	// Publish mapper state after the base material has reset unmapped stages.
	if (material != 0)
	{
		VertexMaterialClass *mutableMaterial =
			const_cast<VertexMaterialClass *>(material);
		for (unsigned int stage = 0; stage < MeshBuilderClass::MAX_STAGES; ++stage)
		{
			TextureMapperClass *mapper = mutableMaterial->Peek_Mapper(stage);
			if (mapper != 0)
				mapper->Apply(mutableMaterial->Get_UV_Source(stage));
		}
	}
}

void SetGameMaterial(const VertexMaterialClass *material)
{
	NativeGameRenderOwnerScope scope;
	if (!IsOperationalOwner(scope.Get())) return;
	LegacyVertexMaterialState state;
	ReadVertexMaterial(material, state);
	PublishVertexMaterial(scope, material, state);
}

#ifdef RTS_HAS_TREAD_MATERIAL
bool SetGameTreadMaterial(const VertexMaterialClass *material, LegacyVertexMaterialState &base)
{
	NativeGameRenderOwnerScope scope;
	if (!IsOperationalOwner(scope.Get())) return false;
	if (!material)
	{
		// Apply_Null uses the default constructor, including its zero reset mask.
		static const LegacyVertexMaterialState reset;
		PublishVertexMaterial(scope, nullptr, reset);
		return true;
	}

	// The preceding material, draw or reset may have serviced a callback.
	// Prove the mapper layout again under this command's pin. Never retain a
	// mapper across the poll: PublishVertexMaterial reads all stages afresh.
	static_assert(int(MeshBuilderClass::MAX_STAGES) == int(LEGACY_TEXTURE_STAGE_COUNT));
	const auto *mapper = material->Mapper[0];
	bool single = mapper && typeid(*mapper) == typeid(LinearOffsetTextureMapperClass) &&
		mapper->Get_Stage() == 0;
	for (unsigned stage = 1; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		single &= material->Mapper[stage] == nullptr;
	if (!single)
	{
		LegacyVertexMaterialState ordinary;
		ReadVertexMaterial(material, ordinary);
		PublishVertexMaterial(scope, material, ordinary);
		return false;
	}

	// Only the layout is invariant. Refresh every mutable value directly,
	// including unused UV slots and the live coloring toggle. Neither CRC nor
	// object identity proves equality after a reentrant material assignment.
	base.material = material->Material;
	base.lightingEnable = !WW3D::Is_Coloring_Enabled() && material->UseLighting;
	base.ambientMaterialSource = material->AmbientColorSource;
	base.diffuseMaterialSource = material->DiffuseColorSource;
	base.emissiveMaterialSource = material->EmissiveColorSource;
	memcpy(base.textureCoordinateIndex, material->UVSource, sizeof(base.textureCoordinateIndex));
	base.textureStageResetMask = (1U << LEGACY_TEXTURE_STAGE_COUNT) - 2U;
	if (GameMapperStream::TreadStreamEnabled())
	{
		GameMapperStream stream;
		const ThreadedRenderOwnerView *view;
		RenderResult result;
		if (stream.TryPublish(scope, base, result, &view))
		{
			if (result != RENDER_RESULT_OK) return true;
			unsigned int first = 0;
			if (view)
			{
				// The exact type and stage were checked before a callback-free
				// publication. This concrete calculation only edits its offsets
				// and timestamp. Keep its FP operations and live clock read.
				auto *linear = static_cast<LinearOffsetTextureMapperClass *>(material->Mapper[0]);
				const unsigned int uv = material->UVSource[0];
				Matrix4x4 matrix;
				linear->LinearOffsetTextureMapperClass::Calculate_Texture_Matrix(matrix);
				const unsigned int done = GameMapperStream::ApplyMapper(0, uv, matrix, view);
				// A service consumes that setter and can move the mapper.
				// Resume exactly where ScaleTextureMapperClass::Apply would.
				if (done < 1) SetGameTransform(GAME_TRANSFORM_TEXTURE0, matrix);
				if (done < 2) SetGameTextureStageState(linear->Get_Stage(),
					GAME_TEXTURE_STAGE_COORDINATE_INDEX, GAME_TEXTURE_COORDINATE_PASSTHROUGH | uv);
				if (done < 3) SetGameTextureStageState(linear->Get_Stage(),
					GAME_TEXTURE_STAGE_TRANSFORM_FLAGS, GAME_TEXTURE_TRANSFORM_COUNT2);
				first = 1;
			}
			// Even the final mode poll can install a higher-stage mapper.
			auto *live = const_cast<VertexMaterialClass *>(material);
			for (unsigned int stage = first; stage < MeshBuilderClass::MAX_STAGES; ++stage)
				if (auto *next = live->Peek_Mapper(stage))
					next->Apply(live->Get_UV_Source(stage));
			return true;
		}
	}
	PublishVertexMaterial(scope, material, base);
	return true;
}
#endif

#ifdef _WIN64
static_assert(MeshLightEnvironment::Capacity == LEGACY_LIGHT_COUNT, "mesh light slots");
static_assert(int(LightEnvironmentClass::MAX_LIGHTS) == MeshLightEnvironment::Capacity, "title light slots");

// Both adapters share one reentrancy guard, even when completion processing
// calls the other adapter while a light snapshot is being published.
static GameDirectionalLights &TitleDirectionalLights()
{
	static thread_local GameDirectionalLights directional;
	return directional;
}
#endif

template<class LightInput>
static void PublishGameLights(const LightInput *lightEnvironment)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!owner || !owner->IsReadyForRendering() || lightEnvironment == 0)
		return;

	const int lightCount = lightEnvironment->Get_Light_Count();
	if (lightCount < 0 || lightCount > static_cast<int>(LEGACY_LIGHT_COUNT))
	{
		owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return;
	}

	// The old path packed ambient through its ARGB state cache before
	// publishing it.  Decode the packed value so native and compatibility
	// paths see the same quantized channels and historical opaque alpha.
	const auto &equivalentAmbient =
		lightEnvironment->Get_Equivalent_Ambient();
#ifdef _WIN64
	GameDirectionalLights &scratch = TitleDirectionalLights();
	const RenderFloat4 ambient = scratch.QuantizeAmbient(equivalentAmbient.X,
		equivalentAmbient.Y, equivalentAmbient.Z);
#else
	const unsigned int ambientColor = PackLegacyARGB(equivalentAmbient.X,
		equivalentAmbient.Y, equivalentAmbient.Z, 0.0f);
	const RenderFloat4 ambient = DecodeLegacyAmbientColor(ambientColor);
#endif
#ifdef _WIN64
	RenderResult published;
	if (scratch.TryPublish(*lightEnvironment, lightCount, ambient, *owner, published))
	{
		if (published != RENDER_RESULT_OK)
			owner->RecordGameFailure(published);
		return;
	}
#endif
	// Default construction disables every unused slot, clearing lights
	// retained from the previous mesh even for an empty environment.
	LegacyLightState lights[LEGACY_LIGHT_COUNT];
	for (int index = 0; index < lightCount; ++index)
	{
		LegacyLightState &light = lights[index];
		light.enabled = true;
		light.type = RENDER_LIGHT_DIRECTIONAL;
		const auto &diffuse =
			lightEnvironment->Get_Light_Diffuse(index);
		light.diffuse = RenderFloat4(diffuse.X, diffuse.Y, diffuse.Z, 0.0f);
		const auto &direction =
			lightEnvironment->Get_Light_Direction(index);
		// WW3D's historical light setup negates the stored direction.
		light.direction = RenderFloat4(-direction.X, -direction.Y,
			-direction.Z, 0.0f);
		if (index == 0)
		{
			light.specular = RenderFloat4(1.0f, 1.0f, 1.0f, 0.0f);
		}

		if (lightEnvironment->isPointLight(index))
		{
			light.type = RENDER_LIGHT_POINT;
			const auto &pointDiffuse =
				lightEnvironment->getPointDiffuse(index);
			const auto &pointAmbient =
				lightEnvironment->getPointAmbient(index);
			const auto &pointCenter =
				lightEnvironment->getPointCenter(index);
			light.diffuse = RenderFloat4(pointDiffuse.X, pointDiffuse.Y,
				pointDiffuse.Z, 0.0f);
			light.ambient = RenderFloat4(pointAmbient.X, pointAmbient.Y,
				pointAmbient.Z, 0.0f);
			light.position = RenderFloat4(pointCenter.X, pointCenter.Y,
				pointCenter.Z, 1.0f);
			const float innerRadius = lightEnvironment->getPointIrad(index);
			const float outerRadius = lightEnvironment->getPointOrad(index);
			light.range = outerRadius;
			if (::fabs(static_cast<double>(innerRadius) -
				static_cast<double>(outerRadius)) < 1e-5)
			{
				light.attenuation1 = 0.0f;
			}
			else
			{
				light.attenuation1 = 0.1f / innerRadius;
			}
			light.attenuation0 = 1.0f;
			light.attenuation2 = 8.0f /
				(outerRadius * outerRadius);
		}
	}

#ifdef _WIN64
	const RenderResult result = owner->SetGameLightEnvironmentSnapshot(ambient, lights);
	if (result != RENDER_RESULT_OK)
		owner->RecordGameFailure(result);
#else
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_SET_LIGHT_ENVIRONMENT;
	command.float0 = ambient.x;
	command.float1 = ambient.y;
	command.float2 = ambient.z;
	command.float3 = ambient.w;
	command.input = lights;
	command.inputBytes = sizeof(lights);
	(void)SubmitCommand(owner, command);
#endif
}

void SetGameLightEnvironment(LightEnvironmentClass *lightEnvironment)
{
	PublishGameLights(lightEnvironment);
}

#ifdef _WIN64
void SetGameLightEnvironment(const MeshLightEnvironment *lightEnvironment)
{
	PublishGameLights(lightEnvironment);
}
#endif

void SetGameRenderCamera(void *cameraOpaque)
{
	CameraClass *camera = static_cast<CameraClass *>(cameraOpaque);
	if (camera == 0)
		return;

	// Camera pixels follow the active render target, which can be a smaller
	// offscreen texture than the swap-chain back buffer. Keep the owner pin
	// across the metadata query and snapshot submission so target selection
	// cannot change between the two operations.
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	RenderBackBufferInfo targetInfo;
	const RenderResult resolutionResult = owner != 0 &&
		owner->IsInitialized() && owner->IsOperational() ?
		owner->GetGameRenderTargetInfo(&targetInfo) :
		RENDER_RESULT_INVALID_ARGUMENT;
	const unsigned int width = targetInfo.width;
	const unsigned int height = targetInfo.height;
	if (resolutionResult != RENDER_RESULT_OK || width == 0 || height == 0)
	{
		if (owner != 0)
		{
			owner->RecordGameFailure(resolutionResult != RENDER_RESULT_OK ?
				resolutionResult : RENDER_RESULT_INVALID_ARGUMENT);
		}
		return;
	}

	const ViewportClass &viewport = camera->Get_Viewport();
	float zNear = 0.0f;
	float zFar = 1.0f;
	float minimumDepth = 0.0f;
	float maximumDepth = 1.0f;
	camera->Get_Clip_Planes(zNear, zFar);
	camera->Get_Depth_Range(&minimumDepth, &maximumDepth);
	// Validate raw camera metadata before projection arithmetic or conversion
	// of normalized viewport coordinates to unsigned pixel values.
	if (!std::isfinite(viewport.Min.X) || !std::isfinite(viewport.Min.Y) ||
		!std::isfinite(viewport.Max.X) || !std::isfinite(viewport.Max.Y) ||
		!std::isfinite(minimumDepth) || !std::isfinite(maximumDepth) ||
		!std::isfinite(zNear) || !std::isfinite(zFar) ||
		viewport.Min.X < 0.0f || viewport.Min.Y < 0.0f ||
		viewport.Max.X > 1.0f || viewport.Max.Y > 1.0f ||
		viewport.Min.X > viewport.Max.X || viewport.Min.Y > viewport.Max.Y ||
		minimumDepth < 0.0f || minimumDepth > 1.0f ||
		maximumDepth < 0.0f || maximumDepth > 1.0f ||
		minimumDepth > maximumDepth || zNear < 0.0f || zFar <= zNear ||
		(camera->Get_Projection_Type() == CameraClass::PERSPECTIVE && zNear == 0.0f))
	{
		if (owner != 0)
			owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return;
	}

	const unsigned int viewportX = static_cast<unsigned int>(
		viewport.Min.X * static_cast<float>(width));
	const unsigned int viewportY = static_cast<unsigned int>(
		viewport.Min.Y * static_cast<float>(height));
	const unsigned int viewportWidth = static_cast<unsigned int>(
		(viewport.Max.X - viewport.Min.X) * static_cast<float>(width));
	const unsigned int viewportHeight = static_cast<unsigned int>(
		(viewport.Max.Y - viewport.Min.Y) * static_cast<float>(height));
	if (viewportWidth == 0 || viewportHeight == 0)
	{
		if (owner != 0)
			owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return;
	}

	Matrix4x4 projection;
	Matrix3D view;
	camera->Get_D3D_Projection_Matrix(&projection);
	camera->Get_View_Matrix(&view);

	GameCameraSnapshot snapshot;
	CopyMatrix(view, &snapshot.view);
	CopyMatrix(projection, &snapshot.projection);
	snapshot.viewport = RenderViewport(static_cast<float>(viewportX),
		static_cast<float>(viewportY), static_cast<float>(viewportWidth),
		static_cast<float>(viewportHeight), minimumDepth, maximumDepth);
	snapshot.zNear = zNear;
	snapshot.zFar = zFar;

	if (!IsOperationalOwner(owner))
		return;
	const RenderResult result = owner->SetGameRenderCameraSnapshot(snapshot);
	if (result != RENDER_RESULT_OK)
	{
		owner->RecordGameFailure(result);
		return;
	}

	// Mesh sorting uses the title camera synchronously while flushing.  Keep
	// the historical camera association alongside the neutral snapshot.
	TheDX8MeshRenderer.Set_Camera(camera);
}

void FlushGameRenderMeshes()
{
	TheDX8MeshRenderer.Flush();
}

void ClearGameRenderMeshPendingDeletes()
{
	TheDX8MeshRenderer.Clear_Pending_Delete_Lists();
}

void InvalidateGameMeshCache()
{
	// This is the direct category-cache operation used by WW3D's mesh-cache
	// invalidation hook.  Sorted work belongs to the renderer-cache operation.
	TheDX8MeshRenderer.Invalidate();
}

void InvalidateGameMeshRendererCache()
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
		return;
	const RenderResult result = owner->FlushGameSortedTriangles();
	if (result != RENDER_RESULT_OK)
	{
		owner->RecordGameFailure(result);
		return;
	}
	TheDX8MeshRenderer.Invalidate();
}

unsigned int GetGameLastFramePolygonCount()
{
	return static_cast<unsigned int>(Debug_Statistics::Get_DX8_Polygons());
}

unsigned int GetGameLastFrameVertexCount()
{
	return static_cast<unsigned int>(Debug_Statistics::Get_DX8_Vertices());
}

}
}
