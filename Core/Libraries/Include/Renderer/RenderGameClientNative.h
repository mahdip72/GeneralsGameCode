/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
**
** Render-owner hook used by the native GameEngineDevice seam.  This header is
** deliberately backend-neutral: it carries no D3D, WW3D device, or title
** object types.  The owner publishes the active target kind at its existing
** NativeW3D2/renderer lifecycle boundary.
*/

#ifndef RTS_RENDERER_RENDERGAMECLIENTNATIVE_H
#define RTS_RENDERER_RENDERGAMECLIENTNATIVE_H

#include "Renderer/RendererDevice.h"
#include "Utility/stdint_adapter.h"

#include <stddef.h>

class NativeW3D2;

namespace rts
{
namespace render
{

struct GameBoundingSphere;
struct GameRenderCleanupHook;
struct NativeDrawPacket;
struct GameRigidDrawMetrics
{
	GameRigidDrawMetrics() : capturedDraws(0), instancedBatches(0),
		instancedInstances(0), singletonOrdinary(0), unsupportedFallbacks(0),
		ordinaryFallbackDraws(0), rejectedDraws(0) {}
	uint64_t capturedDraws;
	uint64_t instancedBatches;
	uint64_t instancedInstances;
	uint64_t singletonOrdinary;
	uint64_t unsupportedFallbacks;
	uint64_t ordinaryFallbackDraws;
	uint64_t rejectedDraws;
};

// Native rigid capture is owner-thread local. Hints are synchronous identities
// only; queued draws own values and never retain these caller pointers.
RenderResult BeginGameRigidDrawScope(const void *geometry, const void *category);
void EndGameRigidDrawScope();
RenderResult GetGameRigidDrawMetrics(GameRigidDrawMetrics *metrics);
inline RenderResult FlushGameRigidDraws();
// Internal owner seam also covers direct calls which bypass the command facade.
RenderResult FlushNativeGameRigidDraws(::NativeW3D2 &owner);

struct GameTextureFilterCapabilities
{
	GameTextureFilterCapabilities() : supportsPoint(false),
		supportsLinear(false), supportsAnisotropic(false), maxAnisotropy(1) {}

	bool supportsPoint;
	bool supportsLinear;
	bool supportsAnisotropic;
	unsigned int maxAnisotropy;
};

// Camera state crosses the WW3D/title boundary as a value object.  The title
// adapter owns the CameraClass-specific extraction; the native owner copies
// this complete snapshot synchronously and never retains the opaque caller
// pointer.  Matrices are row-major in the same convention as
// LegacyRenderState and viewport coordinates are pixel-space.
struct GameCameraSnapshot
{
	GameCameraSnapshot() : view(), projection(), viewport(), zNear(0.0f),
		zFar(1.0f) {}

	RenderMatrix4 view;
	RenderMatrix4 projection;
	RenderViewport viewport;
	float zNear;
	float zFar;
};

// A synchronous command envelope for the portions of the old render-client
// surface that do not need a title object.  Handles are index/generation
// values rather than backend pointers and all pointer fields below are
// caller-owned for the duration of ExecuteGameRenderCommand only.  The owner
// copies input PODs before returning and never retains input/output/consumer
// pointers.  value* fields have command-specific meanings documented by the
// command enum; unused fields must be zeroed by callers.
struct GameRenderHandle
{
	unsigned int index;
	unsigned int generation;
};

enum GameRenderCommandType
{
	GAME_RENDER_COMMAND_INVALID = 0,
	GAME_RENDER_COMMAND_SET_TEXTURE,
	GAME_RENDER_COMMAND_SET_MATERIAL,
	GAME_RENDER_COMMAND_SET_LIGHT,
	GAME_RENDER_COMMAND_SET_TRANSFORM,
	GAME_RENDER_COMMAND_GET_TRANSFORM,
	GAME_RENDER_COMMAND_SET_PROJECTION_WITH_Z_BIAS,
	GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE,
	GAME_RENDER_COMMAND_SET_TEXTURE_BUMP_ENVIRONMENT,
	GAME_RENDER_COMMAND_SET_VERTEX_BUFFER,
	GAME_RENDER_COMMAND_SET_INDEX_BUFFER,
	GAME_RENDER_COMMAND_SET_INDEX_BUFFER_OFFSET,
	GAME_RENDER_COMMAND_APPLY_RENDER_STATE_CHANGES,
	GAME_RENDER_COMMAND_INVALIDATE_RENDER_STATE_CACHE,
	GAME_RENDER_COMMAND_SET_VERTEX_SHADER_CONSTANTS,
	GAME_RENDER_COMMAND_SET_PIXEL_SHADER_CONSTANTS,
	GAME_RENDER_COMMAND_DRAW_TRIANGLES,
	GAME_RENDER_COMMAND_DRAW_STRIP,
	GAME_RENDER_COMMAND_DRAW_SORTED_TRIANGLES,
	GAME_RENDER_COMMAND_DRAW_PRIMITIVE_UP,
	GAME_RENDER_COMMAND_SET_RENDER_TARGET,
	GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE,
	GAME_RENDER_COMMAND_ACQUIRE_COPIED_TEXTURE_CONTENT,
	GAME_RENDER_COMMAND_BEGIN_RENDER,
	GAME_RENDER_COMMAND_CLEAR_RENDER_TARGETS,
	GAME_RENDER_COMMAND_SET_AMBIENT_COLOR,
	GAME_RENDER_COMMAND_END_RENDER,
	GAME_RENDER_COMMAND_FLIP_RENDERER,
	GAME_RENDER_COMMAND_SYNC_RENDERER,
	GAME_RENDER_COMMAND_SET_SWAP_INTERVAL,
	GAME_RENDER_COMMAND_GET_SWAP_INTERVAL,
	GAME_RENDER_COMMAND_SET_TEXTURE_BITDEPTH,
	GAME_RENDER_COMMAND_GET_TEXTURE_BITDEPTH,
	GAME_RENDER_COMMAND_SET_MSAA_MODE,
	GAME_RENDER_COMMAND_GET_MSAA_MODE,
	GAME_RENDER_COMMAND_SET_GAMMA,
	GAME_RENDER_COMMAND_CAPTURE_BACKBUFFER,
	GAME_RENDER_COMMAND_GET_BACKBUFFER_INFO,
	GAME_RENDER_COMMAND_SET_RESOLUTION,
	GAME_RENDER_COMMAND_SET_DEVICE_BY_NAME,
	GAME_RENDER_COMMAND_SET_DEVICE_BY_INDEX,
	GAME_RENDER_COMMAND_SET_ANY_DEVICE,
	GAME_RENDER_COMMAND_SET_NEXT_DEVICE,
	GAME_RENDER_COMMAND_TOGGLE_WINDOWED,
	GAME_RENDER_COMMAND_GET_DEVICE_INDEX,
	GAME_RENDER_COMMAND_GET_DEVICE_NAME,
	GAME_RENDER_COMMAND_GET_DEVICE_COUNT,
	GAME_RENDER_COMMAND_GET_DEVICE_DESC,
	GAME_RENDER_COMMAND_GET_RESOLUTION,
	GAME_RENDER_COMMAND_GET_TARGET_RESOLUTION,
	GAME_RENDER_COMMAND_DRAW_SORTED_INDEXED_TRIANGLES_UP,
	// Hidden output completion is an explicit fence, never the timing SYNC.
	// value0=first hidden-pass RenderResult; closes once, fences the exact
	// newly submitted completion, never presents (unlike ordinary END_RENDER).
	GAME_RENDER_COMMAND_END_TEXTURE_RENDER_PASS,
	GAME_RENDER_COMMAND_DRAW_SHADOW_VOLUME,
	GAME_RENDER_COMMAND_SET_LIGHT_ENVIRONMENT,
	GAME_RENDER_COMMAND_SET_TEXTURE_FILTERS,
	GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES,
	GAME_RENDER_COMMAND_DRAW_SHADOW_BATCH,
	GAME_RENDER_COMMAND_DRAW_IMMUTABLE_SHADOW_BATCH
};

// Exact synchronous byte views for sorted indexed UP submission. The native
// owner validates then copies both views into its existing sorting queue; this
// payload and its pointers are never retained after ExecuteGameRenderCommand.
struct GameSortedIndexedTrianglesUPData
{
	const void *vertices;
	size_t vertexBytes;
	const unsigned short *indices;
	size_t indexBytes;
	RenderMatrix4 billboardView;
};

// Command payload map (all sizes are exact and all pointer data is
// synchronous).  `resource0/1` are GameRenderHandle values; `value0..5`,
// signedValue*, signedLongValue and float* have no implicit backend encoding.
//
// SET_TEXTURE: value0=stage, resource0=texture (invalid clears the stage).
// SET_MATERIAL: input=LegacyVertexMaterialState, inputBytes=sizeof(...).
// SET_LIGHT: value0=light index, input=LegacyLightState,
// inputBytes=sizeof(...).
// SET_LIGHT_ENVIRONMENT: float0..3=ambient RGBA, input is a complete
// LegacyLightState[LEGACY_LIGHT_COUNT] including disabled slots, inputBytes
// is the exact array size. The owner copies all values synchronously.
// SET_TRANSFORM: value0=LegacyTransformSlot, input=RenderMatrix4,
// inputBytes=sizeof(RenderMatrix4).
// GET_TRANSFORM: value0=LegacyTransformSlot, output=RenderMatrix4,
// outputBytes=sizeof(RenderMatrix4).
// SET_PROJECTION_WITH_Z_BIAS: input=RenderMatrix4,
// inputBytes=sizeof(RenderMatrix4), float0=zNear, float1=zFar. The owner
// applies the no-hardware-bias projection fallback and stores both depths.
// SET_TEXTURE_FILTERS: value0=stage, value1..3=min/mag/mip filters,
// value4..5=U/V address modes. Equivalent to those five stage setters in
// order, including their per-setter defaults when the pipeline is invalid.
// SET_TEXTURE_STAGE_STATE: value0=stage, value1=GameTextureStageState,
// value2=semantic value.  SET_TEXTURE_BUMP_ENVIRONMENT uses value0=stage and
// float0..3=(00,01,10,11).
// SET_VERTEX_BUFFER: resource0=buffer, value0=legacy FVF, value1=stride,
// value2=byte offset, value3=stream (only stream zero is representable).
// A sorted CPU binding instead has an invalid resource0 and copies input:
// value0=legacy FVF, value1=stride, value2=minimum source vertex,
// value3=vertex count, value4=source byte offset, and inputBytes must equal
// value3*value1. The copied bytes begin at the selected minimum vertex.
// SET_INDEX_BUFFER: resource0=buffer, value0=RenderFormat,
// value1=byte offset, signedValue0=base vertex offset.
// A sorted CPU binding instead has an invalid resource0 and copies input:
// value0=RENDER_FORMAT_R16_UINT, value1=source start index, value2=index
// count, and inputBytes must equal value2*sizeof(unsigned short).
// SET_INDEX_BUFFER_OFFSET: value0=base vertex offset.
// APPLY_RENDER_STATE_CHANGES and INVALIDATE_RENDER_STATE_CACHE have no
// payload and complete the corresponding logical cache operation.
// SET_*_SHADER_CONSTANTS: value0=start register, value1=register count,
// input points to count*4 floats and inputBytes is the exact byte count.
// DRAW_TRIANGLES: value0=start index, value1=polygon count,
// value2=min vertex index, value3=vertex count.
// DRAW_MESH_TRIANGLES: DRAW_TRIANGLES with value4 setting the retained
// base vertex before draw validation, including paired CPU sorting buffers.
// DRAW_SHADOW_VOLUME: DRAW_TRIANGLES with value2=0, signedValue0=base
// vertex, resource0=XYZ vertex buffer, resource1=R16 index buffer, both at
// byte offset zero, input=world RenderMatrix4, inputBytes=sizeof(RenderMatrix4).
// DRAW_SHADOW_BATCH: same bindings and ranges as the final DRAW_SHADOW_VOLUME,
// value4=count, input=ordered RenderShadowVolume[count], with exact byte count.
// As with separate setters, a failed draw leaves prepared bindings active.
// DRAW_IMMUTABLE_SHADOW_BATCH: value4=count, input=ImmutableShadowDraw[count].
// output=bool, set true only on a no-admission rejection safe for fallback.
// Uses temporary geometry bindings, retaining the previous VB and IB.
// DRAW_STRIP: value0=start index, value1=index count, value2=min vertex index,
// value3=vertex count.
// DRAW_SORTED_TRIANGLES: value0=start index, value1=polygon count,
// value2=min vertex index, value3=vertex count, boundingSphere is copied
// synchronously when non-null. The owner uses the CPU bindings above and
// queues deterministic per-triangle ordering.
// DRAW_PRIMITIVE_UP: value0=RenderPrimitiveTopology, value1=primitive count,
// value2=vertex stride, value3=legacy FVF, input=vertex bytes,
// inputBytes is the exact copied byte count.
// DRAW_SORTED_INDEXED_TRIANGLES_UP: value0=triangle count, value1=vertex
// count, value2=vertex stride, value3=legacy FVF, input points to the exact
// GameSortedIndexedTrianglesUPData payload, inputBytes=sizeof(payload). Both
// byte counts must match the declared counts exactly; R16 indices are local.
// value4=0 uses the tracked transforms. With value4=1 the producer has already
// applied billboardView to the vertices. Require the same camera and identity
// world, then replace only the queued view with identity.
// The complete logical state/textures and geometry are copied into the shared
// translucent queue with no sphere (per-triangle depth), not drawn immediately.
// SET_RENDER_TARGET: input=RenderTargetBinding,
// inputBytes=sizeof(RenderTargetBinding); the owner copies it before return.
// COPY_ACTIVE_TARGET_TO_TEXTURE: resource0=destination texture,
// output=NativeW3DGpuContentLease, outputBytes=sizeof(...), or output null
// when no lease is requested.  ACQUIRE_COPIED_TEXTURE_CONTENT uses resource0,
// with the same optional lease output.
// BEGIN_RENDER: value0=RenderClearFlags, float0..3=color RGBA, float4=depth,
// value1=stencil. CLEAR_RENDER_TARGETS has the same payload but does not open
// or close a frame. SET_AMBIENT_COLOR uses float0..3=ambient RGBA.
// END_RENDER: value0=present flag. FLIP_RENDERER has no payload.
// SYNC_RENDERER: value0=step flag. SET_SWAP_INTERVAL uses signedLongValue and
// GET_SWAP_INTERVAL writes a long at output/outputBytes=sizeof(long).
// SET_TEXTURE_BITDEPTH uses signedValue0 and GET_TEXTURE_BITDEPTH writes int.
// SET_MSAA_MODE uses value0 and GET_MSAA_MODE writes unsigned int.
// SET_GAMMA uses float0=gamma, float1=brightness, float2=contrast,
// value0=calibrate flag. These display-policy commands are accepted only by
// an owner that can apply them to the active device.
// CAPTURE_BACKBUFFER: output=pixel destination, outputBytes=capacity,
// value0=row pitch, secondaryOutput=RenderFormat output slot (optional),
// secondaryOutputBytes=sizeof(RenderFormat) when supplied. GET_BACKBUFFER_INFO writes
// RenderBackBufferInfo to output/outputBytes=sizeof(...).
// SET_RESOLUTION: value0=width, value1=height, signedValue0=bit depth,
// value2=windowed flag, value3=resize-window flag.
// Device-selection/query commands are pre-frame policy operations: NAME uses
// input NUL-terminated name and output char buffer (value0=capacity), INDEX
// uses signedValue0=adapter and value0..3=(width,height,bit depth,windowed),
// value4=resize, value5=reset, signedValue1=restore-assets; ANY/NEXT/TOGGLE
// have no payload; GET_DEVICE_INDEX/COUNT write int; GET_DEVICE_NAME uses
// signedValue0=device and output char buffer/value0=capacity; GET_DEVICE_DESC
// uses signedValue0=device, output=GameRenderDeviceDesc/outputBytes exact,
// secondaryOutput=caller-owned GameRenderResolutionDesc array,
// secondaryOutputBytes=its byte capacity, value0=element capacity, and
// outputCount points to the number of descriptors written (zero on failure).
// GET_RESOLUTION and GET_TARGET_RESOLUTION write four scalar values as int[4]
// to output/outputBytes=sizeof(int[4]).

struct GameRenderCommand
{
	GameRenderCommandType type;
	unsigned int value0;
	unsigned int value1;
	unsigned int value2;
	unsigned int value3;
	unsigned int value4;
	unsigned int value5;
	int signedValue0;
	int signedValue1;
	long signedLongValue;
	float float0;
	float float1;
	float float2;
	float float3;
	float float4;
	float float5;
	GameRenderHandle resource0;
	GameRenderHandle resource1;
	const void *input;
	size_t inputBytes;
	void *output;
	size_t outputBytes;
	void *secondaryOutput;
	size_t secondaryOutputBytes;
	unsigned int *outputCount;
	void *consumer;
	const GameBoundingSphere *boundingSphere;
};

enum GameRenderTargetKind
{
	GAME_RENDER_TARGET_UNKNOWN = 0,
	GAME_RENDER_TARGET_BACK_BUFFER,
	GAME_RENDER_TARGET_TEXTURE
};

// The native implementation observes the already-existing render owner
// through this narrow capability contract.  It never constructs a device and
// never keeps a second backend.  Publication and removal are render-owner
// operations: publish only after initialization/target state is valid, clear
// before teardown or backend replacement, and do not mutate the pointer from
// worker threads while a query is in flight.
class IGameRenderClientNativeOwner
{
public:
	virtual ~IGameRenderClientNativeOwner() {}
	virtual RenderResult BeginGameRigidDrawScope(const void *, const void *)
		{ return RENDER_RESULT_UNSUPPORTED; }
	virtual void EndGameRigidDrawScope() {}
	virtual RenderResult FlushGameRigidDraws() { return RENDER_RESULT_OK; }
	virtual void PublishGamePendingDraws() {}
	// Content mutations need the accepted draw prefix, not a resource-only fence.
	virtual RenderResult FlushGameTextureDraws() { return FlushGameRigidDraws(); }
	virtual RenderResult GetGameRigidDrawMetrics(GameRigidDrawMetrics *) const
		{ return RENDER_RESULT_UNSUPPORTED; }
	virtual bool IsInitialized() const = 0;
	virtual bool IsOperational() const = 0;
	// Compatibility owners can expose independent initialization and readiness.
	// The native owner already validates initialization inside IsOperational.
	virtual bool IsReadyForRendering() const { return IsInitialized() && IsOperational(); }
	// Owner-thread resource callbacks may release logical objects while the
	// backend is unavailable. Creation still validates backend readiness in
	// the concrete owner; this does not admit frame or draw commands.
	virtual bool IsRebuildingResources() const { return false; }
	virtual GameRenderTargetKind ActiveRenderTargetKind() const = 0;
	// Executes one complete synchronous command.  Commands are never queued
	// behind this boundary: a non-OK result means the requested operation did
	// not become visible and the owner must not retain any envelope pointer.
	// For DRAW_SHADOW_VOLUME the result describes the draw; its successful
	// preceding setters retain their ordinary independent effects.
	virtual RenderResult ExecuteGameRenderCommand(
		const GameRenderCommand &command)
	{
		(void)command;
		return RENDER_RESULT_UNSUPPORTED;
	}
#ifdef _WIN64
	// Pinned meshes still publish the world before reading the draw range.
	// Alternate owners observe the original two command envelopes in order.
	virtual RenderResult SetGameWorldMatrix(const RenderMatrix4 &world)
	{
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_SET_TRANSFORM;
		command.value0 = LEGACY_TRANSFORM_WORLD;
		command.input = &world;
		command.inputBytes = sizeof(world);
		return ExecuteGameRenderCommand(command);
	}
	virtual RenderResult SubmitGameMesh(unsigned int baseVertex, unsigned short startIndex,
		unsigned short triangles, unsigned short minVertex, unsigned short vertices)
	{
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES;
		command.value0 = startIndex;
		command.value1 = triangles;
		command.value2 = minVertex;
		command.value3 = vertices;
		command.value4 = baseVertex;
		return ExecuteGameRenderCommand(command);
	}
	// These three synchronous operations bracket the common sorted sprite
	// path. Keep the original envelopes for owners that observe commands.
	virtual RenderResult ReadGameTransform(unsigned int slot, RenderMatrix4 &matrix)
	{
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_GET_TRANSFORM;
		command.value0 = slot;
		command.output = &matrix;
		command.outputBytes = sizeof(matrix);
		return ExecuteGameRenderCommand(command);
	}
	virtual RenderResult BindGameTexture(unsigned int stage, GameRenderHandle handle)
	{
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_SET_TEXTURE;
		command.value0 = stage;
		command.resource0 = handle;
		return ExecuteGameRenderCommand(command);
	}
	virtual RenderResult DrawGameSortedIndexedUP(unsigned int triangles,
		unsigned int vertices, unsigned int stride, unsigned int format,
		const GameSortedIndexedTrianglesUPData &data, bool snapshotView)
	{
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_DRAW_SORTED_INDEXED_TRIANGLES_UP;
		command.value0 = triangles;
		command.value1 = vertices;
		command.value2 = stride;
		command.value3 = format;
		command.value4 = snapshotView ? 1U : 0U;
		command.input = &data;
		command.inputBytes = sizeof(data);
		return ExecuteGameRenderCommand(command);
	}
	// This typed synchronous call has exactly the light command's payload.
	// Other owners can continue observing the ordinary command envelope.
	virtual RenderResult SetGameLightEnvironmentSnapshot(const RenderFloat4 &ambient,
		const LegacyLightState (&lights)[LEGACY_LIGHT_COUNT])
	{
		GameRenderCommand command = {};
		command.type = GAME_RENDER_COMMAND_SET_LIGHT_ENVIRONMENT;
		command.float0 = ambient.x;
		command.float1 = ambient.y;
		command.float2 = ambient.z;
		command.float3 = ambient.w;
		command.input = lights;
		command.inputBytes = sizeof(lights);
		return ExecuteGameRenderCommand(command);
	}
#endif
	virtual RenderResult SetGameViewport(const RenderViewport &viewport)
	{
		(void)viewport;
		return RENDER_RESULT_UNSUPPORTED;
	}
	// The shader bitfield is the serialized WW3D contract.  Implementations
	// must decode it as one state transaction and return failure instead of
	// leaving a partially updated pipeline visible to the next draw.
	virtual RenderResult ApplyGameShaderBits(unsigned int shaderBits)
	{
		(void)shaderBits;
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual RenderResult SetGameRenderState(unsigned int state,
		unsigned int value)
	{
		(void)state;
		(void)value;
		return RENDER_RESULT_UNSUPPORTED;
	}
	// This is intentionally a WW3D-layer escape hatch.  The caller passes the
	// active CameraClass synchronously; the native owner copies the camera's
	// matrices/viewport and never retains the pointer beyond this call.
	virtual void SetGameRenderCamera(void *camera)
	{
		(void)camera;
	}
	virtual RenderResult SetGameRenderCameraSnapshot(
		const GameCameraSnapshot &snapshot)
	{
		(void)snapshot;
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual RenderResult SetGameShaderCullInverted(bool inverted)
	{
		(void)inverted;
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual void SetGameCleanupHook(GameRenderCleanupHook *hook)
	{
		(void)hook;
	}
	virtual RenderResult CreateGameShaderFromAsset(const char *assetPath,
		bool vertexShader, const void *declarationWords,
		unsigned int declarationWordCount, unsigned int usage,
		unsigned int *handle)
	{
		(void)assetPath;
		(void)vertexShader;
		(void)declarationWords;
		(void)declarationWordCount;
		(void)usage;
		if (handle != 0)
			*handle = 0;
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual bool DeleteGameShader(bool vertexShader, unsigned int handle)
	{
		(void)vertexShader;
		(void)handle;
		return false;
	}
	virtual void SetGameVertexShader(unsigned int shaderOrFormat)
	{
		(void)shaderOrFormat;
	}
	virtual void SetGamePixelShader(unsigned int shader)
	{
		(void)shader;
	}
	virtual void SetGameLegacyVertexProgram(RenderLegacyVertexProgram program)
	{
		(void)program;
	}
	virtual void SetGameLegacyPixelProgram(RenderLegacyPixelProgram program)
	{
		(void)program;
	}
	virtual RenderResult SubmitGameTriangles(
		const LegacyLogicalState &state, const NativeDrawPacket &)
	{
		(void)state;
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual RenderResult QueueGameSortedTriangles(
		const LegacyLogicalState &state, const NativeDrawPacket &,
		const void *vertexData, size_t vertexBytes, const void *indexData,
		size_t indexBytes, const GameBoundingSphere *boundingSphere)
	{
		(void)state;
		(void)vertexData;
		(void)vertexBytes;
		(void)indexData;
		(void)indexBytes;
		(void)boundingSphere;
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual RenderResult FlushGameSortedTriangles()
	{
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual RenderResult BeginGameDisplayIteration()
	{
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual RenderResult ResetGameRenderFrameResources(bool frameChanged)
	{
		(void)frameChanged;
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual bool SupportsPointSprites() const { return false; }
	virtual bool SupportsDot3() const { return false; }
	virtual bool SupportsZBias() const { return false; }
	virtual bool SupportsStencil() const { return false; }
	virtual bool SupportsNPatches() const { return false; }
	// Reports support for the actual native resource format selected by the
	// logical WW3D format mapper.  This is deliberately distinct from a source
	// upload predicate: a caller must not infer device support merely because a
	// CPU conversion exists.  Unpublished owners fail closed.
	virtual bool IsGameTextureFormatSupported(RenderFormat format) const
	{
		(void)format;
		return false;
	}
	virtual RenderResult SetGameFogState(const LegacyFogConstants &fog)
	{
		(void)fog;
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual RenderResult SetGameLightState(unsigned int index,
		const LegacyLightState &light)
	{
		(void)index;
		(void)light;
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual bool IsDebugConsoleDisabled() const { return false; }
	virtual bool IsGameRenderingToTexture() const
	{
		return ActiveRenderTargetKind() == GAME_RENDER_TARGET_TEXTURE;
	}
	virtual RenderResult GetTextureFilterCapabilities(
		GameTextureFilterCapabilities *capabilities) const
	{
		if (capabilities != 0)
		{
			*capabilities = GameTextureFilterCapabilities();
		}
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual unsigned int GetMaxTexturesPerPass() const
	{
		return 0;
	}
	virtual RenderResult InvalidateGameMeshRendererCache()
	{
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual RenderResult GetGameBackBufferInfo(
		RenderBackBufferInfo *info) const
	{
		if (info != 0)
			*info = RenderBackBufferInfo();
		return RENDER_RESULT_UNSUPPORTED;
	}
	// Returns the dimensions and format of the logical output selected by the
	// owner. Older owners expose only the swap-chain query, so retain that
	// behavior as the source-compatible default.
	virtual RenderResult GetGameRenderTargetInfo(
		RenderBackBufferInfo *info) const
	{
		return GetGameBackBufferInfo(info);
	}
	// Capture admission is asynchronous.  The owner copies this descriptor
	// and retains only the callback/consumer values until completion or
	// cancellation; no caller-owned command envelope is retained.
	virtual RenderResult QueueGameBackBufferCapture(
		const RenderCaptureRequestDescriptor &descriptor,
		RenderCaptureHandle *handle)
	{
		(void)descriptor;
		if (handle != 0)
			*handle = RenderCaptureHandle();
		return RENDER_RESULT_UNSUPPORTED;
	}
	virtual unsigned int CancelGameBackBufferCaptures(
		void *consumer, RenderResult reason)
	{
		(void)consumer;
		(void)reason;
		return 0;
	}
	virtual void RequestGameBackBufferCapture() {}
	// Returns true exactly once for a successfully written one-shot capture.
	// Queue admission, frame-count advancement, and failed/cancelled captures do
	// not acknowledge the request.
	virtual bool ConsumeGameBackBufferCaptureSuccess() { return false; }
	virtual void RecordGameFailure(RenderResult result) { (void)result; }
	// Copy admission requires an open render frame with an actual selected color
	// output, not merely retained target dimensions (which may describe a
	// depth-only target). On success colorResource identifies the custom color
	// texture; an invalid handle denotes the selected backbuffer. Unknown owners
	// must not infer a source.
	virtual RenderResult GetGameActiveColorTargetInfo(
		RenderBackBufferInfo *info, GpuHandle *colorResource) const
	{
		if (info != 0)
			*info = RenderBackBufferInfo();
		if (colorResource != 0)
			*colorResource = GpuHandle();
		return RENDER_RESULT_UNSUPPORTED;
	}
};

// These functions are a lifecycle hook for the existing native owner, not a
// backend selector.  A null owner means that no native target is published.
IGameRenderClientNativeOwner *GetGameRenderClientNativeOwner();
void SetGameRenderClientNativeOwner(IGameRenderClientNativeOwner *owner);
// Clears bootstrap metadata when an aggregate is destroyed outside the
// normal ShutdownGameRenderer owner path. The caller must have unpublished
// the owner first; this function only touches the bootstrap bookkeeping.
void ClearGameRendererStateForDestroyedOwner(
	IGameRenderClientNativeOwner *owner);

// Lifecycle entry points must reject reentry before mutating resources or
// invoking callbacks. A same-thread command/lifecycle pin cannot be released
// by a nested shutdown, even though queries may safely reenter the facade.
bool IsNativeGameRenderOwnerPinnedByCurrentThread();
#ifdef _WIN64
// Check both the calling thread's pin and the live published owner.
bool IsPinnedNativeGameRenderOwner(const IGameRenderClientNativeOwner *owner);
#endif

// The published owner is an aggregate whose lifetime includes its renderer,
// resource registry, and backend context. A query must pin that aggregate for
// the complete virtual call; loading the pointer and dereferencing it later is
// a use-after-detach race. The implementation keeps the gate type opaque so
// this public contract remains C++98/VC6-compatible.
class NativeGameRenderOwnerScope
{
public:
	enum PinMode { WaitForOwner, TryOwner };
#ifdef _WIN64
	// The blocking pin always participates, even when no owner is published.
	// Keep its result local to the caller. The gate and both depths live
	// exclusively in the implementation that also performs publication.
	NativeGameRenderOwnerScope() : m_owner(Acquire()), m_locked(true) {}
	~NativeGameRenderOwnerScope() { if (m_locked) Release(); }
	IGameRenderClientNativeOwner *Get() const { return m_owner; }
#else
	NativeGameRenderOwnerScope();
	~NativeGameRenderOwnerScope();
	IGameRenderClientNativeOwner *Get() const;
#endif
	// TryOwner leaves Get() null when a different thread holds the gate.
	explicit NativeGameRenderOwnerScope(PinMode mode);

private:
#ifdef _WIN64
	static IGameRenderClientNativeOwner *Acquire();
	static void Release();
#endif
	NativeGameRenderOwnerScope(const NativeGameRenderOwnerScope &);
	NativeGameRenderOwnerScope &operator=(
		const NativeGameRenderOwnerScope &);

	IGameRenderClientNativeOwner *m_owner;
	bool m_locked;
};

inline RenderResult FlushGameRigidDraws()
{
	NativeGameRenderOwnerScope scope;
	return scope.Get() != 0 ? scope.Get()->FlushGameRigidDraws() :
		RENDER_RESULT_OK;
}

// Lifecycle code holds this same gate across clear/publish and teardown.
// Reentrant acquisition is rejected: callers must check IsAcquired before
// teardown, rather than deleting an aggregate still pinned by a callback.
class NativeGameRenderOwnerLifecycleScope
{
public:
	NativeGameRenderOwnerLifecycleScope();
	~NativeGameRenderOwnerLifecycleScope();

	bool IsAcquired() const;
	IGameRenderClientNativeOwner *Get() const;
	void Publish(IGameRenderClientNativeOwner *owner);

private:
	NativeGameRenderOwnerLifecycleScope(
		const NativeGameRenderOwnerLifecycleScope &);
	NativeGameRenderOwnerLifecycleScope &operator=(
		const NativeGameRenderOwnerLifecycleScope &);

	bool m_locked;
};

// True only for an initialized, operational owner that reports its active
// target as a texture.  Unknown/unpublished state is deliberately false and
// must not be interpreted as proof that the back buffer is active.
inline bool IsGameRenderingToTextureForOwner(
	const IGameRenderClientNativeOwner *owner)
{
	return owner != 0 && owner->IsReadyForRendering() &&
		owner->ActiveRenderTargetKind() == GAME_RENDER_TARGET_TEXTURE;
}

}
}

#endif
