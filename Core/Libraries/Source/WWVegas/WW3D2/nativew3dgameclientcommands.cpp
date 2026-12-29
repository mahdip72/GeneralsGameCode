/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
**
** Native GameEngineDevice command facade.  The title-facing WW3D2 API is
** kept in this translation unit while the published owner receives only
** synchronous renderer-neutral commands.  Every call pins the owner for the
** entire virtual dispatch; no title object or caller-owned command envelope
** is retained by the native owner.
*/

#include "Utility/CppMacros.h"
#include "Lib/NativePerformance.h"
#include "Lib/FrameTimingDiagnostics.h"
#include "Renderer/LegacyColorPacking.h"
#include "Renderer/BenchmarkFrameIntegrity.h"
#include "Renderer/RenderGameClient.h"
#include "Renderer/RenderGameClientNative.h"
#include "Renderer/NativeW3DResources.h"
#include "Renderer/RenderTexturePublication.h"
#include "dx8indexbuffer.h"
#include "dx8vertexbuffer.h"
#include "nativew3dclearcommand.h"
#include "nativew3d2.h"
#include "nativew3d2ready.h"
#include "nativew3daffinematrix.h"
#include "NativeQuadPack.h"
#include <optional>
#include "surfaceclass.h"
#include "texture.h"
#include "WWMath/matrix3d.h"
#include "WWMath/matrix4.h"
#include "WWMath/vector4.h"

#include <float.h>
#include <cstdlib>
#include <typeinfo>
#include <limits.h>
#include <string.h>

#if defined(_WIN64)

namespace rts { namespace render {

RenderResult GetGameRigidDrawMetrics(GameRigidDrawMetrics *metrics)
{
	NativeGameRenderOwnerScope scope;
	return scope.Get() != 0 ? scope.Get()->GetGameRigidDrawMetrics(metrics) :
		RENDER_RESULT_UNSUPPORTED;
}

RenderResult BeginGameRigidDrawScope(const void *geometry, const void *category)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	return owner != 0 ? owner->BeginGameRigidDrawScope(geometry, category) :
		RENDER_RESULT_UNSUPPORTED;
}

void EndGameRigidDrawScope()
{
	NativeGameRenderOwnerScope scope;
	if (scope.Get() != 0) scope.Get()->EndGameRigidDrawScope();
}

} }

namespace
{

using namespace rts::render;

bool IsOperationalOwner(IGameRenderClientNativeOwner *owner)
{
	return owner != 0 && owner->IsReadyForRendering();
}

// Title-owned resources may be released/recreated during a device/resource
// rebuild while the owner intentionally closes frame/draw admission. The
// concrete owner separately verifies backend readiness before creating
// anything; this outer predicate opens only the narrow resource lifecycle
// seam and never admits ordinary rendering commands.
bool IsResourceAdmissionOwner(IGameRenderClientNativeOwner *owner)
{
	return owner != 0 && owner->IsInitialized() &&
		(owner->IsOperational() || owner->IsRebuildingResources());
}

void InitializeCommand(GameRenderCommand *command,
	GameRenderCommandType type)
{
	memset(command, 0, sizeof(*command));
	command->type = type;
}

RenderResult SubmitCommand(IGameRenderClientNativeOwner *owner,
	const GameRenderCommand &command)
{
	rts::frame_timing::SampledScope submitCommandTiming(
		rts::frame_timing::RendererNativeSubmitCommandSampled64);
	RenderResult result;
#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11) && \
	(defined(_CPPRTTI) || defined(__cpp_rtti))
	// Avoid RTTI and an extra call on every ordinary command when the
	// startup switch is off. The live owner enforces title and stream gates.
	static const bool typed = rts::performance::IsOne(std::getenv("RTS_TYPED_STATE"));
	if (!typed || !NativeW3D2::TrySubmitPinnedState(owner, command, result))
#endif
	{
		if (!IsOperationalOwner(owner))
		{
			if (owner != 0)
				owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		result = owner->ExecuteGameRenderCommand(command);
	}
	if (result != RENDER_RESULT_OK)
		owner->RecordGameFailure(result);
	return result;
}

RenderResult DispatchCommand(const GameRenderCommand &command)
{
	NativeGameRenderOwnerScope scope;
	return SubmitCommand(scope.Get(), command);
}

GameRenderHandle ToGameHandle(const GpuHandle &handle)
{
	GameRenderHandle result = { 0, 0 };
	if (handle.isValid())
	{
		result.index = handle.index();
		result.generation = handle.generation();
	}
	return result;
}

GameRenderHandle ToGameHandle(const NativeW3DTextureHandle &handle)
{
	return ToGameHandle(handle.resource);
}

bool AcquireTextureHandle(TextureBaseClass *texture,
	GameRenderHandle *handle, NativeGameRenderOwnerScope *pin = nullptr)
{
	if (handle == 0)
		return false;
	*handle = GameRenderHandle();
	if (texture == 0)
		return true;
	NativeW3DTextureHandle nativeHandle;
	const bool sampled = pin ? texture->Acquire_Native_Texture_Pinned(*pin, &nativeHandle) :
		texture->Acquire_Native_Texture(&nativeHandle);
	if (!sampled || !nativeHandle.isValid())
		return false;
	*handle = ToGameHandle(nativeHandle);
	return handle->index != 0 || handle->generation != 0;
}

bool AcquireTextureResource(TextureBaseClass *texture, GpuHandle *resource)
{
	if (resource == 0)
		return false;
	*resource = GpuHandle();
	if (texture == 0)
		return true;
	NativeW3DTextureHandle nativeHandle;
	if (!texture->Acquire_Native_Texture(&nativeHandle) ||
		!nativeHandle.isValid())
		return false;
	*resource = nativeHandle.resource;
	return resource->isValid();
}

bool AcquireOutputSurface(TextureBaseClass *texture,
	NativeW3DSurfaceHandle *surface)
{
	if (texture == 0 || surface == 0)
		return false;
	*surface = NativeW3DSurfaceHandle();
	return texture->Acquire_Native_Surface(0, 0, true, surface) &&
		surface->isValid();
}

void CopyRenderTargetSubresource(const NativeW3DSurfaceHandle &surface,
	RenderTargetSubresource *subresource)
{
	subresource->resource = surface.texture.resource;
	subresource->mip = surface.mipLevel;
	subresource->arraySlice = surface.arraySlice;
}

void CopyMatrix(const Matrix3D &source, RenderMatrix4 *destination)
{
	CopyNativeAffine(source, destination);
}

void CopyMatrix(const Matrix4x4 &source, RenderMatrix4 *destination)
{
	for (unsigned int row = 0; row < 4; ++row)
	{
		for (unsigned int column = 0; column < 4; ++column)
			destination->values[column * 4 + row] = source[row][column];
	}
}

void CopyMatrixFromLegacy(const void *source, RenderMatrix4 *destination)
{
	memcpy(destination->values, source, sizeof(destination->values));
}

bool IsFiniteFloat(float value)
{
	return value == value && value <= FLT_MAX && value >= -FLT_MAX;
}

bool IsValidColor(const GameRenderColor &color)
{
	return IsFiniteFloat(color.red) && IsFiniteFloat(color.green) &&
		IsFiniteFloat(color.blue) && IsFiniteFloat(color.alpha);
}

void SetClearCommandFields(GameRenderCommand *command, bool clear,
	bool clearz, const GameRenderColor &color, float destinationAlpha)
{
	command->value0 = NativeGameClearFlags(clear, clearz);
	command->value1 = 0;
	command->float0 = color.red;
	command->float1 = color.green;
	command->float2 = color.blue;
	command->float3 = destinationAlpha;
	command->float4 = 1.0f;
}

bool SetStaticVertexBufferCommand(GameRenderCommand *command,
	const VertexBufferClass *buffer, unsigned int stream)
{
	if (command == 0 || stream != 0U)
		return false;
	if (buffer == 0)
		return true;
	if (buffer->Type() == BUFFER_TYPE_SORTING)
	{
		const SortingVertexBufferClass *sorting =
			static_cast<const SortingVertexBufferClass *>(buffer);
		const unsigned int count = sorting->Get_Initialized_Vertex_Count();
		const unsigned int stride = buffer->FVF_Info().Get_FVF_Size();
		if (count == 0 || count > buffer->Get_Vertex_Count() || stride == 0 ||
			sorting->Get_Vertex_Data() == 0)
			return false;
		command->value0 = buffer->FVF_Info().Get_FVF();
		command->value1 = stride;
		command->value3 = count;
		command->input = sorting->Get_Vertex_Data();
		command->inputBytes = static_cast<size_t>(count) * stride;
		return true;
	}
	if (buffer->Type() != BUFFER_TYPE_DX8 || buffer->Get_Vertex_Count() == 0)
		return false;
	const DX8VertexBufferClass *nativeBuffer =
		static_cast<const DX8VertexBufferClass *>(buffer);
	GpuHandle handle;
	const unsigned int stride = buffer->FVF_Info().Get_FVF_Size();
	if (stride == 0 || !nativeBuffer->Acquire_Native_Vertex_Buffer(&handle))
		return false;
	command->resource0 = ToGameHandle(handle);
	command->value0 = buffer->FVF_Info().Get_FVF();
	command->value1 = stride;
	command->value2 = 0;
	command->value3 = stream;
	return true;
}

bool SetStaticIndexBufferCommand(GameRenderCommand *command,
	const IndexBufferClass *buffer, unsigned short indexBaseOffset)
{
	if (command == 0)
		return false;
	command->value0 = RENDER_FORMAT_R16_UINT;
	command->signedValue0 = indexBaseOffset;
	if (buffer == 0)
		return true;
	if (buffer->Type() == BUFFER_TYPE_SORTING)
	{
		const SortingIndexBufferClass *sorting =
			static_cast<const SortingIndexBufferClass *>(buffer);
		const unsigned int count = sorting->Get_Initialized_Index_Count();
		if (count == 0 || count > buffer->Get_Index_Count() ||
			sorting->Get_Index_Data() == 0)
			return false;
		command->value2 = count;
		command->input = sorting->Get_Index_Data();
		command->inputBytes = static_cast<size_t>(count) * sizeof(unsigned short);
		return true;
	}
	if (buffer->Type() != BUFFER_TYPE_DX8 || buffer->Get_Index_Count() == 0)
		return false;
	const DX8IndexBufferClass *nativeBuffer =
		static_cast<const DX8IndexBufferClass *>(buffer);
	GpuHandle handle;
	if (!nativeBuffer->Acquire_Native_Index_Buffer(&handle))
		return false;
	command->resource0 = ToGameHandle(handle);
	return true;
}

}

namespace rts
{
namespace render
{

RenderResult ApplyGameShaderBits(unsigned int shaderBits)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
		return RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult result = owner->ApplyGameShaderBits(shaderBits);
	if (result != RENDER_RESULT_OK)
		owner->RecordGameFailure(result);
	return result;
}

bool IsEmitterBatchEnabled()
{
	static const bool enabled = [] {
		const char *value = rts::performance::Option("RTS_EMITTER_BATCH");
		return value && value[0] == '1' && !value[1];
	}();
	return enabled;
}

template<bool pinned>
static void ApplyGameTexture(NativeGameRenderOwnerScope &scope, unsigned int stage,
	TextureBaseClass *texture, const rts::render::ThreadedRenderOwnerView **next = nullptr)
{
	if (next) *next = nullptr;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (pinned && (!owner || GetGameRenderClientNativeOwner() != owner))
		return;
	// A borrowed pin holds this exact object through the virtual Apply.
	// Its device state can change. Observe readiness again after sampling.
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti)) && \
	(defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	NativeW3D2 *native = owner && &typeid(*owner) == &typeid(NativeW3D2) ?
		static_cast<NativeW3D2 *>(owner) : nullptr;
	const auto ready = [&] {
		return pinned && native ? native->IsReadyForPinnedRendering() : IsOperationalOwner(owner);
	};
	const auto bind = [&](GameRenderHandle handle) {
		// Apply and handle resolution can reenter. Only the aggregate
		// identity survives. Check readiness anew at the actual bind.
		if (native) return native->BindPinnedTexture(stage, handle, pinned, next);
		return ready() ? owner->BindGameTexture(stage, handle) : RENDER_RESULT_INVALID_ARGUMENT;
	};
#else
	const auto ready = [&] { return IsOperationalOwner(owner); };
	const auto bind = [&](GameRenderHandle handle) {
		return ready() ? owner->BindGameTexture(stage, handle) : RENDER_RESULT_INVALID_ARGUMENT;
	};
#endif
	if (!ready())
	{
		if (owner != 0)
			owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return;
	}
	if (stage >= LEGACY_TEXTURE_STAGE_COUNT)
	{
		owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return;
	}
	TextureBaseClass *sampledTexture = texture;
	if (texture != 0)
	{
		// TextureClass::Apply owns lazy loading, stage publication, usage
		// accounting, and sampler policy. Native binding must consume the
		// effective published texture because aliases and the global texturing
		// toggle can deliberately publish a different texture or nullptr.
		texture->Apply(stage);
		sampledTexture = GetPublishedTextureStage(stage);
	}
	GameRenderHandle handle;
	if (!AcquireTextureHandle(sampledTexture, &handle, pinned ? &scope : nullptr))
	{
		owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return;
	}
	const RenderResult result = bind(handle);
	if (result != RENDER_RESULT_OK)
		owner->RecordGameFailure(result);
}

void SetGameTexture(unsigned int stage, TextureBaseClass *texture)
{
	NativeGameRenderOwnerScope scope;
	ApplyGameTexture<false>(scope, stage, texture);
}

void SetGameTexturePinned(NativeGameRenderOwnerScope &scope, unsigned int stage,
	TextureBaseClass *texture, const rts::render::ThreadedRenderOwnerView **next)
{
	// Check the calling thread before reading a borrowed scope. The helper
	// checks its owner against the live binding before any virtual call.
	if (!IsNativeGameRenderOwnerPinnedByCurrentThread())
	{
		if (next) *next = nullptr;
		return;
	}
	ApplyGameTexture<true>(scope, stage, texture, next);
}

// Typed streak commands are synchronous. Each pin ends at the same command
// boundary as DispatchCommand. In particular, never inspect the next buffer
// or borrow its storage before the previous admission has returned.
static NativeW3D2 *EmitterOwner(const NativeGameRenderOwnerScope &scope)
{
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (owner && typeid(*owner) == typeid(NativeW3D2))
		return static_cast<NativeW3D2 *>(owner);
#endif
	return nullptr;
}

static bool EmitterCommandResult(NativeW3D2 &owner, RenderResult result)
{
	if (result == RENDER_RESULT_OK) return true;
	owner.RecordGameFailure(result);
	return false;
}

void SetGameEmitterTransform(GameRenderTransformSlot slot, const Matrix4x4 &matrix)
{
	if (slot == GAME_TRANSFORM_WORLD || slot == GAME_TRANSFORM_VIEW)
	{
		RenderMatrix4 converted;
		CopyMatrix(matrix, &converted);
		NativeGameRenderOwnerScope scope;
		if (NativeW3D2 *owner = EmitterOwner(scope))
		{
			EmitterCommandResult(*owner, !IsOperationalOwner(owner) ? RENDER_RESULT_INVALID_ARGUMENT :
				slot == GAME_TRANSFORM_WORLD ? owner->SetGameWorldMatrix(converted) :
				owner->SetGameViewMatrix(converted));
			return;
		}
	}
	SetGameTransform(slot, matrix);
}

template<bool packed>
static bool BindEmitterIndex(const DynamicIBAccessClass &buffer)
{
	std::optional<NativeGameRenderOwnerScope> scope;
	if (packed) scope.emplace();
	const unsigned int count = buffer.Get_Index_Count();
	if (buffer.Get_Type() == BUFFER_TYPE_DYNAMIC_SORTING && count && buffer.Is_Valid())
	{
		const unsigned short *data = buffer.Get_Sorted_Index_Data();
		const unsigned int offset = buffer.Get_Index_Buffer_Offset();
		if (data && offset % sizeof(unsigned short) == 0U)
		{
			if (!packed) scope.emplace();
			if (NativeW3D2 *owner = EmitterOwner(*scope))
				return EmitterCommandResult(*owner, IsOperationalOwner(owner) ?
					owner->BindGameSortedIndex(data, count) : RENDER_RESULT_INVALID_ARGUMENT);
		}
	}
	scope.reset();
	return SetGameIndexBuffer(buffer, 0);
}

template<bool packed>
static bool BindEmitterBuffers(const DynamicIBAccessClass &indices, const DynamicVBAccessClass &vertices)
{
	if (!BindEmitterIndex<packed>(indices)) return false;
	// The index command may have called out. Start a fresh pin for vertex
	// reads and the vertex command, including a new owner and validity check.
	std::optional<NativeGameRenderOwnerScope> scope;
	if (packed) scope.emplace();
	const unsigned int stride = vertices.Get_Vertex_Stride();
	const unsigned int count = vertices.Get_Vertex_Count();
	const unsigned int fvf = vertices.FVF_Info().Get_FVF();
	if (vertices.Get_Type() == BUFFER_TYPE_DYNAMIC_SORTING && stride && count && fvf && vertices.Is_Valid())
	{
		const void *data = vertices.Get_Sorted_Vertex_Data();
		const unsigned int offset = vertices.Get_Vertex_Buffer_Offset();
		if (data && offset % stride == 0U)
		{
			if (!packed) scope.emplace();
			if (NativeW3D2 *owner = EmitterOwner(*scope))
				return EmitterCommandResult(*owner, IsOperationalOwner(owner) ?
					owner->BindGameSortedVertex(data, count, stride, fvf) : RENDER_RESULT_INVALID_ARGUMENT);
		}
	}
	scope.reset();
	return SetGameVertexBuffer(vertices);
}

bool SetGameEmitterBuffers(const DynamicIBAccessClass &indices, const DynamicVBAccessClass &vertices)
{
	return BindEmitterBuffers<false>(indices, vertices);
}

#if defined(_M_X64) || defined(__x86_64__)
bool SetPackedEmitterBuffers(const DynamicIBAccessClass &indices, const DynamicVBAccessClass &vertices)
{
	return BindEmitterBuffers<true>(indices, vertices);
}
#endif

void DrawGameEmitterStreak(const GameBoundingSphere &sphere,
	unsigned short triangles, unsigned short vertices)
{
	{
		NativeGameRenderOwnerScope scope;
		if (NativeW3D2 *owner = EmitterOwner(scope))
		{
			EmitterCommandResult(*owner, IsOperationalOwner(owner) ?
				owner->DrawGameSortedStreak(sphere, triangles, vertices) : RENDER_RESULT_INVALID_ARGUMENT);
			return;
		}
	}
	DrawGameSortedTriangles(sphere, 0, triangles, 0, vertices);
}

void SetGameTransform(GameRenderTransformSlot slot, const Matrix3D &matrix)
{
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_SET_TRANSFORM);
	RenderMatrix4 converted;
	CopyMatrix(matrix, &converted);
	command.value0 = static_cast<unsigned int>(slot);
	command.input = &converted;
	command.inputBytes = sizeof(converted);
	(void)DispatchCommand(command);
}

void SetGameTransform(GameRenderTransformSlot slot, const Matrix4x4 &matrix)
{
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_SET_TRANSFORM);
	RenderMatrix4 converted;
	CopyMatrix(matrix, &converted);
	command.value0 = static_cast<unsigned int>(slot);
	command.input = &converted;
	command.inputBytes = sizeof(converted);
	(void)DispatchCommand(command);
}

void SetGameTransform(GameRenderTransformSlot slot, const void *matrix)
{
	if (matrix == 0)
	{
		NativeGameRenderOwnerScope scope;
		if (scope.Get() != 0)
			scope.Get()->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return;
	}
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_SET_TRANSFORM);
	RenderMatrix4 converted;
	CopyMatrixFromLegacy(matrix, &converted);
	command.value0 = static_cast<unsigned int>(slot);
	command.input = &converted;
	command.inputBytes = sizeof(converted);
	(void)DispatchCommand(command);
}

void GetGameTransform(GameRenderTransformSlot slot, Matrix4x4 *matrix)
{
	(void)GetGameTransformChecked(slot, matrix, nullptr);
}

bool GetGameTransformChecked(GameRenderTransformSlot slot, Matrix4x4 *matrix,
	RenderMatrix4 *snapshot, const NativeGameRenderOwnerScope *pin)
{
	const auto read = [&](const NativeGameRenderOwnerScope &scope) {
		IGameRenderClientNativeOwner *owner = scope.Get();
		RenderMatrix4 converted;
		const RenderResult result = matrix && IsOperationalOwner(owner) ?
			owner->ReadGameTransform(static_cast<unsigned int>(slot), converted) :
			RENDER_RESULT_INVALID_ARGUMENT;
		if (result != RENDER_RESULT_OK)
		{
			if (owner) owner->RecordGameFailure(result);
			return false;
		}
		if (snapshot)
			*snapshot = converted;
		for (unsigned int row = 0; row < 4; ++row)
		{
			for (unsigned int column = 0; column < 4; ++column)
				(*matrix)[row][column] = converted.values[column * 4 + row];
		}
		return true;
	};
	return pin ? read(*pin) : read(NativeGameRenderOwnerScope());
}

void GetGameTransform(GameRenderTransformSlot slot, void *matrix)
{
	NativeGameRenderOwnerScope scope;
	if (matrix == 0)
	{
		if (scope.Get() != 0)
			scope.Get()->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return;
	}
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_GET_TRANSFORM);
	RenderMatrix4 converted;
	command.value0 = static_cast<unsigned int>(slot);
	command.output = &converted;
	command.outputBytes = sizeof(converted);
	if (SubmitCommand(scope.Get(), command) == RENDER_RESULT_OK)
		memcpy(matrix, converted.values, sizeof(converted.values));
}

void SetGameViewport(unsigned int x, unsigned int y, unsigned int width,
	unsigned int height, float minimumDepth, float maximumDepth)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
		return;
	const RenderViewport viewport(static_cast<float>(x), static_cast<float>(y),
		static_cast<float>(width), static_cast<float>(height), minimumDepth,
		maximumDepth);
	const RenderResult result = owner->SetGameViewport(viewport);
	if (result != RENDER_RESULT_OK)
		owner->RecordGameFailure(result);
}

void SetGameProjectionTransformWithZBias(const Matrix4x4 &projection,
	float zNear, float zFar)
{
	GameRenderCommand command;
	InitializeCommand(&command,
		GAME_RENDER_COMMAND_SET_PROJECTION_WITH_Z_BIAS);
	RenderMatrix4 converted;
	CopyMatrix(projection, &converted);
	command.input = &converted;
	command.inputBytes = sizeof(converted);
	command.float0 = zNear;
	command.float1 = zFar;
	(void)DispatchCommand(command);
}

void SetGameTextureBumpEnvironment(unsigned int stage, float matrix00,
	float matrix01, float matrix10, float matrix11)
{
	GameRenderCommand command;
	InitializeCommand(&command,
		GAME_RENDER_COMMAND_SET_TEXTURE_BUMP_ENVIRONMENT);
	command.value0 = stage;
	command.float0 = matrix00;
	command.float1 = matrix01;
	command.float2 = matrix10;
	command.float3 = matrix11;
	(void)DispatchCommand(command);
}

bool TrySetGameTextureFilters(unsigned int stage, unsigned int minFilter,
	unsigned int magFilter, unsigned int mipFilter, bool clampU, bool clampV)
{
	// Keep standalone Apply calls and malformed tables on the original
	// independent setters. SetGameTexture already holds the outer pin.
	if (!IsNativeGameRenderOwnerPinnedByCurrentThread() ||
		stage >= LEGACY_TEXTURE_STAGE_COUNT ||
		minFilter > static_cast<unsigned int>(RENDER_TEXTURE_FILTER_ANISOTROPIC) ||
		magFilter > static_cast<unsigned int>(RENDER_TEXTURE_FILTER_ANISOTROPIC) ||
		mipFilter > static_cast<unsigned int>(RENDER_TEXTURE_FILTER_ANISOTROPIC))
		return false;
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
		return false;

	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_SET_TEXTURE_FILTERS);
	command.value0 = stage;
	command.value1 = minFilter;
	command.value2 = magFilter;
	command.value3 = mipFilter;
	command.value4 = clampU ? RENDER_TEXTURE_ADDRESS_CLAMP : RENDER_TEXTURE_ADDRESS_WRAP;
	command.value5 = clampV ? RENDER_TEXTURE_ADDRESS_CLAMP : RENDER_TEXTURE_ADDRESS_WRAP;
	(void)SubmitCommand(owner, command);
	return true;
}

void SetGameTextureStageState(unsigned int stage, GameTextureStageState state,
	unsigned int value)
{
	GameRenderCommand command;
	InitializeCommand(&command,
		GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE);
	command.value0 = stage;
	command.value1 = static_cast<unsigned int>(state);
	command.value2 = value;
	(void)DispatchCommand(command);
}

void SetGameRenderState(GameRenderState state, unsigned int value)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
		return;
	const RenderResult result = owner->SetGameRenderState(
		static_cast<unsigned int>(state), value);
	if (result != RENDER_RESULT_OK)
		owner->RecordGameFailure(result);
}

void ApplyGameRenderStateChanges()
{
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_APPLY_RENDER_STATE_CHANGES);
	(void)DispatchCommand(command);
}

void InvalidateGameRenderStateCache()
{
	GameRenderCommand command;
	InitializeCommand(&command,
		GAME_RENDER_COMMAND_INVALIDATE_RENDER_STATE_CACHE);
	(void)DispatchCommand(command);
}

void SetGameAmbientColor(const GameRenderColor &color)
{
	if (!IsValidColor(color))
	{
		NativeGameRenderOwnerScope scope;
		if (scope.Get() != 0)
			scope.Get()->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return;
	}
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_SET_AMBIENT_COLOR);
	command.float0 = color.red;
	command.float1 = color.green;
	command.float2 = color.blue;
	command.float3 = color.alpha;
	(void)DispatchCommand(command);
}

void SetGameVertexShader(unsigned int shaderOrFormat)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
		return;
	owner->SetGameVertexShader(shaderOrFormat);
}

void SetGamePixelShader(unsigned int shader)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
		return;
	owner->SetGamePixelShader(shader);
}

void SetGameLegacyVertexProgram(RenderLegacyVertexProgram program)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
		return;
	owner->SetGameLegacyVertexProgram(program);
}

void SetGameLegacyPixelProgram(RenderLegacyPixelProgram program)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
		return;
	owner->SetGameLegacyPixelProgram(program);
}

void SetGameVertexShaderConstant(int reg, const void *data, int count)
{
	if (reg < 0 || count <= 0 || data == 0 ||
		static_cast<unsigned int>(reg) >= LEGACY_VERTEX_CONSTANT_COUNT ||
		static_cast<unsigned int>(count) > LEGACY_VERTEX_CONSTANT_COUNT -
			static_cast<unsigned int>(reg))
	{
		NativeGameRenderOwnerScope scope;
		if (scope.Get() != 0)
			scope.Get()->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return;
	}
	GameRenderCommand command;
	InitializeCommand(&command,
		GAME_RENDER_COMMAND_SET_VERTEX_SHADER_CONSTANTS);
	command.value0 = static_cast<unsigned int>(reg);
	command.value1 = static_cast<unsigned int>(count);
	command.input = data;
	command.inputBytes = static_cast<size_t>(count) * sizeof(RenderFloat4);
	(void)DispatchCommand(command);
}

void SetGamePixelShaderConstant(int reg, const void *data, int count)
{
	if (reg < 0 || count <= 0 || data == 0 ||
		static_cast<unsigned int>(reg) >= LEGACY_PIXEL_CONSTANT_COUNT ||
		static_cast<unsigned int>(count) > LEGACY_PIXEL_CONSTANT_COUNT -
			static_cast<unsigned int>(reg))
	{
		NativeGameRenderOwnerScope scope;
		if (scope.Get() != 0)
			scope.Get()->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return;
	}
	GameRenderCommand command;
	InitializeCommand(&command,
		GAME_RENDER_COMMAND_SET_PIXEL_SHADER_CONSTANTS);
	command.value0 = static_cast<unsigned int>(reg);
	command.value1 = static_cast<unsigned int>(count);
	command.input = data;
	command.inputBytes = static_cast<size_t>(count) * sizeof(RenderFloat4);
	(void)DispatchCommand(command);
}

void SetGameVertexBuffer(const VertexBufferClass *buffer, unsigned int stream)
{
	(void)SetGameVertexBufferChecked(buffer, stream);
}

bool SetGameVertexBufferChecked(const VertexBufferClass *buffer, unsigned int stream)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
	{
		if (owner != 0)
			owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return false;
	}
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_SET_VERTEX_BUFFER);
	if (!SetStaticVertexBufferCommand(&command, buffer, stream))
	{
		owner->RecordGameFailure(stream != 0U ?
			RENDER_RESULT_UNSUPPORTED : RENDER_RESULT_INVALID_ARGUMENT);
		return false;
	}
	return SubmitCommand(owner, command) == RENDER_RESULT_OK;
}

bool SetGameVertexBuffer(const DynamicVBAccessClass &buffer)
{
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_SET_VERTEX_BUFFER);
	const unsigned int type = buffer.Get_Type();
	const unsigned int stride = buffer.Get_Vertex_Stride();
	const unsigned int count = buffer.Get_Vertex_Count();
	const unsigned int fvf = buffer.FVF_Info().Get_FVF();
	if (stride == 0U || count == 0U || fvf == 0U || !buffer.Is_Valid())
		goto invalid_buffer;
	if (type == BUFFER_TYPE_DYNAMIC_DX8)
	{
		GpuHandle handle;
		if (!buffer.Acquire_Native_Vertex_Buffer(&handle) || !handle.isValid())
			goto invalid_buffer;
		command.resource0 = ToGameHandle(handle);
		command.value0 = fvf;
		command.value1 = stride;
		command.value2 = buffer.Get_Vertex_Buffer_Offset();
		command.value3 = 0;
	}
	else if (type == BUFFER_TYPE_DYNAMIC_SORTING)
	{
		const void *data = buffer.Get_Sorted_Vertex_Data();
		const unsigned int byteOffset = buffer.Get_Vertex_Buffer_Offset();
		if (data == 0 || byteOffset % stride != 0U)
			goto invalid_buffer;
		command.value0 = fvf;
		command.value1 = stride;
		// The pointer already selects this allocation. Draw indices are relative
		// to the retained copy, independently of the shared pool's byte offset.
		command.value2 = 0;
		command.value3 = count;
		command.value4 = 0;
		command.input = data;
		command.inputBytes = static_cast<size_t>(count) * stride;
	}
	else
		goto invalid_buffer;
	return DispatchCommand(command) == RENDER_RESULT_OK;

invalid_buffer:
	{
		NativeGameRenderOwnerScope scope;
		if (scope.Get() != 0)
			scope.Get()->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
	}
	return false;
}

void SetGameIndexBuffer(const IndexBufferClass *buffer,
	unsigned short indexBaseOffset)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
	{
		if (owner != 0)
			owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return;
	}
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_SET_INDEX_BUFFER);
	if (!SetStaticIndexBufferCommand(&command, buffer, indexBaseOffset))
	{
		owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return;
	}
	(void)SubmitCommand(owner, command);
}

bool SetGameIndexBuffer(const DynamicIBAccessClass &buffer,
	unsigned short indexBaseOffset)
{
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_SET_INDEX_BUFFER);
	const unsigned int type = buffer.Get_Type();
	const unsigned int count = buffer.Get_Index_Count();
	if (count == 0U || !buffer.Is_Valid())
		goto invalid_buffer;
	command.value0 = RENDER_FORMAT_R16_UINT;
	command.signedValue0 = indexBaseOffset;
	if (type == BUFFER_TYPE_DYNAMIC_DX8)
	{
		GpuHandle handle;
		if (!buffer.Acquire_Native_Index_Buffer(&handle) || !handle.isValid())
			goto invalid_buffer;
		command.resource0 = ToGameHandle(handle);
		command.value1 = buffer.Get_Index_Buffer_Offset();
	}
	else if (type == BUFFER_TYPE_DYNAMIC_SORTING)
	{
		const unsigned short *data = buffer.Get_Sorted_Index_Data();
		const unsigned int byteOffset = buffer.Get_Index_Buffer_Offset();
		if (data == 0 || (byteOffset % sizeof(unsigned short)) != 0U)
			goto invalid_buffer;
		// The retained copy starts at this allocation, not at the pool origin.
		command.value1 = 0;
		command.value2 = count;
		command.input = data;
		command.inputBytes = static_cast<size_t>(count) *
			sizeof(unsigned short);
	}
	else
		goto invalid_buffer;
	return DispatchCommand(command) == RENDER_RESULT_OK;

invalid_buffer:
	{
		NativeGameRenderOwnerScope scope;
		if (scope.Get() != 0)
			scope.Get()->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
	}
	return false;
}

void SetGameIndexBufferOffset(unsigned int offset)
{
	GameRenderCommand command;
	InitializeCommand(&command,
		GAME_RENDER_COMMAND_SET_INDEX_BUFFER_OFFSET);
	command.value0 = offset;
	(void)DispatchCommand(command);
}

bool DeleteGameShader(bool vertexShader, unsigned int handle)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsResourceAdmissionOwner(owner) || handle == 0U)
	{
		if (owner != 0)
			owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return false;
	}
	const bool deleted = owner->DeleteGameShader(vertexShader, handle);
	if (!deleted)
		owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
	return deleted;
}

bool DeleteGameVertexShader(unsigned int shader)
{
	return DeleteGameShader(true, shader);
}

bool DeleteGamePixelShader(unsigned int shader)
{
	return DeleteGameShader(false, shader);
}

RenderResult CreateGameShaderFromAsset(const char *assetPath,
	bool vertexShader, const void *declarationWords,
	unsigned int declarationWordCount, unsigned int usage,
	unsigned int *handle)
{
	if (assetPath == 0 || assetPath[0] == '\0' || handle == 0)
	{
		NativeGameRenderOwnerScope scope;
		if (scope.Get() != 0)
			scope.Get()->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsResourceAdmissionOwner(owner))
		return RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult result = owner->CreateGameShaderFromAsset(assetPath,
		vertexShader, declarationWords, declarationWordCount, usage, handle);
	if (result != RENDER_RESULT_OK)
		owner->RecordGameFailure(result);
	return result;
}

unsigned int ConvertGameColorClamp(const Vector4 &color)
{
	return PackLegacyARGB(color[0], color[1], color[2], color[3]);
}

bool TryDrawGameShadowBatch(const IndexBufferClass *indices, const VertexBufferClass *vertices,
	const GameShadowDraw *draws, unsigned int count)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner) || !indices || !vertices || !draws ||
		count < 2 || count > RENDER_SHADOW_VOLUME_MAX ||
		indices->Type() != BUFFER_TYPE_DX8 || vertices->Type() != BUFFER_TYPE_DX8 ||
		vertices->FVF_Info().Get_FVF() != GAME_VERTEX_XYZ ||
		vertices->FVF_Info().Get_FVF_Size() != 3U * sizeof(float))
		return false;
	RenderShadowVolume volumes[RENDER_SHADOW_VOLUME_MAX];
	for (unsigned int i = 0; i < count; ++i)
	{
		if (!draws[i].transform) return false;
		RenderShadowVolume &v = volumes[i];
		CopyMatrix(*draws[i].transform, &v.world);
		for (unsigned int k = 0; k < 16; ++k)
			if (!IsFiniteFloat(v.world.values[k])) return false;
		v.vertexStart = draws[i].vertexStart;
		v.vertexCount = draws[i].vertexCount;
		v.indexStart = draws[i].indexStart;
		v.indexCount = draws[i].indexCount;
	}
	const RenderShadowVolume &last = volumes[count - 1];
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_DRAW_SHADOW_BATCH);
	if (!SetStaticIndexBufferCommand(&command, indices, static_cast<unsigned short>(last.vertexStart)))
		return false;
	command.resource1 = command.resource0;
	if (!SetStaticVertexBufferCommand(&command, vertices, 0)) return false;
	command.value0 = last.indexStart;
	command.value1 = last.indexCount / 3;
	command.value3 = last.vertexCount;
	command.value4 = count;
	command.input = volumes;
	command.inputBytes = count * sizeof(volumes[0]);
	(void)SubmitCommand(owner, command);
	return true;
}

bool TryDrawGameShadowVolume(const IndexBufferClass *indices,
	const VertexBufferClass *vertices, const Matrix3D &transform,
	unsigned short baseVertex, unsigned short startIndex,
	unsigned short polygonCount, unsigned short vertexCount)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner) || indices == 0 || vertices == 0 ||
		indices->Type() != BUFFER_TYPE_DX8 || vertices->Type() != BUFFER_TYPE_DX8 ||
		vertices->FVF_Info().Get_FVF() != GAME_VERTEX_XYZ ||
		vertices->FVF_Info().Get_FVF_Size() != 3U * sizeof(float) ||
		polygonCount == 0 || vertexCount == 0)
		return false;

	// Malformed inputs and failed acquisitions retain ordinary setter behavior.
	RenderMatrix4 world;
	CopyMatrix(transform, &world);
	for (unsigned int i = 0; i < 16; ++i)
		if (!IsFiniteFloat(world.values[i]))
			return false;
	// Both DX8 binding helpers write resource0. Save the index handle
	// before the vertex helper fills the same envelope for stream zero.
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_DRAW_SHADOW_VOLUME);
	if (!SetStaticIndexBufferCommand(&command, indices, baseVertex))
		return false;
	command.resource1 = command.resource0;
	if (!SetStaticVertexBufferCommand(&command, vertices, 0))
		return false;
	command.value0 = startIndex;
	command.value1 = polygonCount;
	command.value3 = vertexCount;
	command.input = &world;
	command.inputBytes = sizeof(world);
	(void)SubmitCommand(owner, command);
	return true;
}

void DrawGameTriangles(unsigned short startIndex, unsigned short polygonCount,
	unsigned short minVertexIndex, unsigned short vertexCount)
{
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_DRAW_TRIANGLES);
	command.value0 = startIndex;
	command.value1 = polygonCount;
	command.value2 = minVertexIndex;
	command.value3 = vertexCount;
	(void)DispatchCommand(command);
}

void DrawGameStrip(unsigned short startIndex, unsigned short indexCount,
	unsigned short minVertexIndex, unsigned short vertexCount)
{
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_DRAW_STRIP);
	command.value0 = startIndex;
	command.value1 = indexCount;
	command.value2 = minVertexIndex;
	command.value3 = vertexCount;
	(void)DispatchCommand(command);
}

void DrawGameSortedTriangles(unsigned short startIndex,
	unsigned short polygonCount, unsigned short minVertexIndex,
	unsigned short vertexCount)
{
	GameRenderCommand command;
	InitializeCommand(&command,
		GAME_RENDER_COMMAND_DRAW_SORTED_TRIANGLES);
	command.value0 = startIndex;
	command.value1 = polygonCount;
	command.value2 = minVertexIndex;
	command.value3 = vertexCount;
	(void)DispatchCommand(command);
}

void DrawGameSortedTriangles(const GameBoundingSphere &boundingSphere,
	unsigned short startIndex, unsigned short polygonCount,
	unsigned short minVertexIndex, unsigned short vertexCount)
{
	GameRenderCommand command;
	InitializeCommand(&command,
		GAME_RENDER_COMMAND_DRAW_SORTED_TRIANGLES);
	command.value0 = startIndex;
	command.value1 = polygonCount;
	command.value2 = minVertexIndex;
	command.value3 = vertexCount;
	command.boundingSphere = &boundingSphere;
	(void)DispatchCommand(command);
}

RenderResult FlushGameSortedTriangles()
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
		return RENDER_RESULT_INVALID_ARGUMENT;
	const RenderResult result = owner->FlushGameSortedTriangles();
	if (result != RENDER_RESULT_OK)
		owner->RecordGameFailure(result);
	return result;
}

RenderResult DrawGamePrimitiveUP(GamePrimitiveTopology topology,
	unsigned int primitiveCount, const void *vertices, unsigned int stride,
	unsigned int vertexFormat)
{
	if (vertices == 0 || primitiveCount == 0U || stride == 0U ||
		vertexFormat == 0U)
	{
		NativeGameRenderOwnerScope scope;
		if (scope.Get() != 0)
			scope.Get()->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	unsigned int vertexCount = 0;
	switch (topology)
	{
	case GAME_PRIMITIVE_TRIANGLE_LIST:
		if (primitiveCount > UINT_MAX / 3U) return RENDER_RESULT_INVALID_ARGUMENT;
		vertexCount = primitiveCount * 3U;
		break;
	case GAME_PRIMITIVE_TRIANGLE_STRIP:
		if (primitiveCount > UINT_MAX - 2U) return RENDER_RESULT_INVALID_ARGUMENT;
		vertexCount = primitiveCount + 2U;
		break;
	case GAME_PRIMITIVE_LINE_LIST:
		if (primitiveCount > UINT_MAX / 2U) return RENDER_RESULT_INVALID_ARGUMENT;
		vertexCount = primitiveCount * 2U;
		break;
	case GAME_PRIMITIVE_LINE_STRIP:
		if (primitiveCount > UINT_MAX - 1U) return RENDER_RESULT_INVALID_ARGUMENT;
		vertexCount = primitiveCount + 1U;
		break;
	case GAME_PRIMITIVE_POINT_LIST:
	default:
		{
			NativeGameRenderOwnerScope scope;
			if (scope.Get() != 0)
				scope.Get()->RecordGameFailure(RENDER_RESULT_UNSUPPORTED);
		}
		return RENDER_RESULT_UNSUPPORTED;
	}
	if (vertexCount == 0U || static_cast<size_t>(vertexCount) >
		static_cast<size_t>(-1) / stride)
		return RENDER_RESULT_INVALID_ARGUMENT;
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_DRAW_PRIMITIVE_UP);
	command.value0 = static_cast<unsigned int>(topology);
	command.value1 = primitiveCount;
	command.value2 = stride;
	command.value3 = vertexFormat;
	command.input = vertices;
	command.inputBytes = static_cast<size_t>(vertexCount) * stride;
	return DispatchCommand(command);
}

RenderResult DrawGameSortedIndexedTrianglesUP(unsigned int triangleCount,
	const void *vertices, unsigned int vertexCount, unsigned int stride,
	unsigned int vertexFormat, const unsigned short *indices,
	size_t vertexBytes, size_t indexBytes,
	const RenderMatrix4 *billboardView, const NativeGameRenderOwnerScope *pin)
{
	if (vertices == 0 || indices == 0 || triangleCount == 0U ||
		triangleCount > UINT_MAX / 3U || vertexCount == 0U ||
		vertexCount > 65535U || stride == 0U || vertexFormat == 0U ||
		static_cast<size_t>(vertexCount) > static_cast<size_t>(-1) / stride ||
		vertexBytes != static_cast<size_t>(vertexCount) * stride ||
		static_cast<size_t>(triangleCount) * 3U >
			static_cast<size_t>(-1) / sizeof(unsigned short) ||
		indexBytes != static_cast<size_t>(triangleCount) * 3U *
			sizeof(unsigned short))
	{
		NativeGameRenderOwnerScope scope;
		if (scope.Get() != 0)
			scope.Get()->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	GameSortedIndexedTrianglesUPData data;
	data.vertices = vertices;
	data.vertexBytes = vertexBytes;
	data.indices = indices;
	data.indexBytes = indexBytes;
	if (billboardView)
		data.billboardView = *billboardView;
	const auto draw = [&](const NativeGameRenderOwnerScope &scope) {
		IGameRenderClientNativeOwner *owner = scope.Get();
		const RenderResult result = IsOperationalOwner(owner) ?
			owner->DrawGameSortedIndexedUP(triangleCount, vertexCount, stride, vertexFormat,
				data, billboardView != nullptr) : RENDER_RESULT_INVALID_ARGUMENT;
		if (result != RENDER_RESULT_OK && owner)
			owner->RecordGameFailure(result);
		return result;
	};
	return pin ? draw(*pin) : draw(NativeGameRenderOwnerScope());
}

void SetGameRenderTarget(TextureClass *colorTexture,
	ZTextureClass *depthTexture, bool useDefaultDepth)
{
	(void)SetGameRenderTargetChecked(colorTexture, depthTexture, useDefaultDepth);
}

RenderResult SetGameRenderTargetChecked(TextureClass *colorTexture,
	ZTextureClass *depthTexture, bool useDefaultDepth)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
	{
		if (owner != 0)
			owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_SET_RENDER_TARGET);
	RenderTargetBinding binding;
	NativeW3DSurfaceHandle colorSurface;
	NativeW3DSurfaceHandle depthSurface;
	if (colorTexture == 0)
	{
		// A null color target is the historical restore-default operation.  The
		// neutral binding leaves both default attachments selected.
		if (depthTexture != 0)
		{
			owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
	}
	else
	{
		// Render-target binding is an output operation. Sampling acquisition can
		// refresh a stale CPU image and leaves the resource table believing that
		// the old CPU bytes remain authoritative after the GPU writes it.
		if (!AcquireOutputSurface(colorTexture, &colorSurface))
		{
			owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		CopyRenderTargetSubresource(colorSurface, &binding.color);
		binding.useBackBufferColor = false;
		binding.hasColor = true;
		if (depthTexture != 0)
		{
			if (!AcquireOutputSurface(depthTexture, &depthSurface))
			{
				owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			CopyRenderTargetSubresource(depthSurface, &binding.depth);
			binding.useBackBufferDepth = false;
			binding.hasDepth = true;
		}
		else if (!useDefaultDepth)
		{
			binding.useBackBufferDepth = false;
			binding.hasDepth = false;
		}
	}
	command.input = &binding;
	command.inputBytes = sizeof(binding);
	const RenderResult selected = SubmitCommand(owner, command);
	if (selected != RENDER_RESULT_OK)
		return selected;

	// Accepted output selection relinquishes CPU recovery authority. A pre-frame
	// selection is applied by Begin_Render before its clear; publish the exact
	// subresources now so later sampling uses the texture's GPU lease rather
	// than refreshing its creation image over a rendered result.
	bool publicationSucceeded = true;
	if (colorTexture != 0 &&
		!colorTexture->Publish_Native_Output(colorSurface))
		publicationSucceeded = false;
	if (depthTexture != 0 &&
		!depthTexture->Publish_Native_Output(depthSurface))
		publicationSucceeded = false;
	if (!publicationSucceeded)
		owner->RecordGameFailure(RENDER_RESULT_FAILED);
	return publicationSucceeded ? RENDER_RESULT_OK : RENDER_RESULT_FAILED;
}

void RecordGameRenderFailure(RenderResult failure)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (owner != 0)
		owner->RecordGameFailure(failure);
}

RenderResult EndGameTextureRenderPass(RenderResult failure)
{
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_END_TEXTURE_RENDER_PASS);
	command.value0 = static_cast<unsigned int>(failure);
	return DispatchCommand(command);
}

RenderResult CopyGameActiveTargetToTexture(TextureClass *destination)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (destination == 0)
	{
		owner->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	// Copy is a write-side operation. Do not require a sampling acquisition
	// first: a retained GPU-authored destination may intentionally reject a
	// stale sampling lease after recovery, while its owner still has the valid
	// resource/write identity needed to accept this copy and refresh its cache.
	if (!destination->Copy_Native_Active_Color_Target())
	{
		owner->RecordGameFailure(RENDER_RESULT_FAILED);
		return RENDER_RESULT_FAILED;
	}
	return RENDER_RESULT_OK;
}

bool AcquireGameCopiedTextureContent(TextureClass *destination)
{
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsOperationalOwner(owner))
		return false;
	if (destination == 0)
	{
		NativeGameRenderOwnerScope scope;
		if (scope.Get() != 0)
			scope.Get()->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return false;
	}
	GameRenderHandle handle;
	if (!AcquireTextureHandle(destination, &handle) ||
		(handle.index == 0U && handle.generation == 0U))
		return false;
	GameRenderCommand command;
	InitializeCommand(&command,
		GAME_RENDER_COMMAND_ACQUIRE_COPIED_TEXTURE_CONTENT);
	command.resource0 = handle;
	NativeW3DGpuContentLease lease;
	command.output = &lease;
	command.outputBytes = sizeof(lease);
	if (SubmitCommand(owner, command) != RENDER_RESULT_OK)
		return false;
	NativeW3DTextureHandle sampled;
	return destination->Acquire_Native_Texture(&sampled, &lease);
}

TextureClass *CreateGameRenderTarget(int width, int height, WW3DFormat format)
{
	if (width <= 0 || height <= 0)
	{
		NativeGameRenderOwnerScope scope;
		if (scope.Get() != 0)
			scope.Get()->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return 0;
	}
	if (format == WW3D_FORMAT_UNKNOWN)
		format = WW3D_FORMAT_X8R8G8B8;
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsResourceAdmissionOwner(owner))
		return 0;
	TextureClass *texture = NEW_REF(TextureClass, (width, height, format,
		MIP_LEVELS_1, TextureBaseClass::POOL_DEFAULT, true, false));
	if (texture == 0 || !texture->Is_Initialized())
	{
		REF_PTR_RELEASE(texture);
		owner->RecordGameFailure(RENDER_RESULT_FAILED);
		return 0;
	}
	NativeW3DSurfaceHandle outputSurface;
	if (!AcquireOutputSurface(texture, &outputSurface))
	{
		REF_PTR_RELEASE(texture);
		owner->RecordGameFailure(RENDER_RESULT_FAILED);
		return 0;
	}
	return texture;
}

RenderResult CreateGameRenderTargetPair(int width, int height,
	WW3DFormat colorFormat, WW3DZFormat depthFormat,
	TextureClass **colorTarget, ZTextureClass **depthTarget)
{
	if (colorTarget != 0)
		*colorTarget = 0;
	if (depthTarget != 0)
		*depthTarget = 0;
	if (colorTarget == 0 || depthTarget == 0 || width <= 0 || height <= 0)
	{
		NativeGameRenderOwnerScope scope;
		if (scope.Get() != 0)
			scope.Get()->RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (colorFormat == WW3D_FORMAT_UNKNOWN)
		colorFormat = WW3D_FORMAT_A8R8G8B8;
	NativeGameRenderOwnerScope scope;
	IGameRenderClientNativeOwner *owner = scope.Get();
	if (!IsResourceAdmissionOwner(owner))
		return RENDER_RESULT_INVALID_ARGUMENT;
	TextureClass *color = NEW_REF(TextureClass, (width, height, colorFormat,
		MIP_LEVELS_1, TextureBaseClass::POOL_DEFAULT, true, false));
	ZTextureClass *depth = NEW_REF(ZTextureClass, (width, height, depthFormat,
		MIP_LEVELS_1, TextureBaseClass::POOL_DEFAULT));
	NativeW3DSurfaceHandle colorSurface;
	NativeW3DSurfaceHandle depthSurface;
	if (color == 0 || depth == 0 || !color->Is_Initialized() ||
		!depth->Is_Initialized() || !AcquireOutputSurface(color, &colorSurface) ||
		!AcquireOutputSurface(depth, &depthSurface))
	{
		REF_PTR_RELEASE(color);
		REF_PTR_RELEASE(depth);
		owner->RecordGameFailure(RENDER_RESULT_FAILED);
		return RENDER_RESULT_FAILED;
	}
	*colorTarget = color;
	*depthTarget = depth;
	return RENDER_RESULT_OK;
}

RenderResult BeginGameRender(bool clear, bool clearz,
	const GameRenderColor &color, float destinationAlpha)
{
	if (!IsValidColor(color) || !IsFiniteFloat(destinationAlpha))
		return RENDER_RESULT_INVALID_ARGUMENT;
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_BEGIN_RENDER);
	SetClearCommandFields(&command, clear, clearz, color, destinationAlpha);
	return DispatchCommand(command);
}

RenderResult ClearGameRenderTargets(bool clear, bool clearz,
	const GameRenderColor &color, float destinationAlpha)
{
	if (!IsValidColor(color) || !IsFiniteFloat(destinationAlpha))
		return RENDER_RESULT_INVALID_ARGUMENT;
	GameRenderCommand command;
	InitializeCommand(&command,
		GAME_RENDER_COMMAND_CLEAR_RENDER_TARGETS);
	SetClearCommandFields(&command, clear, clearz, color, destinationAlpha);
	return DispatchCommand(command);
}

RenderResult EndGameRender(bool present)
{
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_END_RENDER);
	command.value0 = present ? 1U : 0U;
	const RenderResult result = DispatchCommand(command);
	if (present && BenchmarkFrames().active)
		BenchmarkFrames().admitted(result == RENDER_RESULT_OK);
	return result;
}

RenderResult FlipGameRenderer()
{
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_FLIP_RENDERER);
	const RenderResult result = DispatchCommand(command);
	if (BenchmarkFrames().active)
		BenchmarkFrames().admitted(result == RENDER_RESULT_OK);
	return result;
}

RenderResult SyncGameRenderer(bool step)
{
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_SYNC_RENDERER);
	command.value0 = step ? 1U : 0U;
	return DispatchCommand(command);
}

RenderResult SetGameRendererSwapInterval(long interval)
{
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_SET_SWAP_INTERVAL);
	command.signedLongValue = interval;
	return DispatchCommand(command);
}

long GetGameRendererSwapInterval()
{
	long interval = 0;
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_GET_SWAP_INTERVAL);
	command.output = &interval;
	command.outputBytes = sizeof(interval);
	if (DispatchCommand(command) != RENDER_RESULT_OK)
		return 0;
	return interval;
}

RenderResult SetGameGamma(float gamma, float brightness, float contrast,
	bool calibrate)
{
	if (!IsFiniteFloat(gamma) || !IsFiniteFloat(brightness) ||
		!IsFiniteFloat(contrast))
		return RENDER_RESULT_INVALID_ARGUMENT;
	GameRenderCommand command;
	InitializeCommand(&command, GAME_RENDER_COMMAND_SET_GAMMA);
	command.float0 = gamma;
	command.float1 = brightness;
	command.float2 = contrast;
	command.value0 = calibrate ? 1U : 0U;
	return DispatchCommand(command);
}

}
}

#endif // defined(_WIN64)
