#include "Utility/CppMacros.h"
#include "nativew3d2.h"

#include "Renderer/RenderGameClient.h"
#include "Renderer/NativeW3DRenderState.h"
#include "Renderer/ThreadedRenderDevice.h"
#include "Renderer/LegacyAsyncFramePolicy.h"
#include "Renderer/GameRigidDrawBatch.h"

#include "Renderer/LegacyBridgeValidation.h"
#include "Lib/FrameTimingDiagnostics.h"
#include "nativesorteddiagnostics.h"

namespace sorted_diag = rts::render::sorted_diagnostics;
#include "dx8indexbuffer.h"
#include "nativew3dbufferowner.h"
#include "nativew3dtextureowner.h"

#include <float.h>
#include <limits.h>
#include <new>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <utility>
#include <optional>

namespace
{

class NativeRigidDrawSink : public rts::render::GameRigidDrawSink
{
public:
	explicit NativeRigidDrawSink(NativeW3D2 &owner) : m_owner(owner) {}
	virtual rts::render::RenderResult Ordinary(
		const rts::render::LegacyLogicalState &state,
		const rts::render::NativeDrawPacket &packet)
	{
		return m_owner.SubmitGameTriangles(state, packet);
	}
	virtual rts::render::RenderResult Instanced(
		const rts::render::LegacyLogicalState &state,
		const rts::render::NativeDrawPacket &packet,
		const rts::render::RenderMatrix4 *worlds, unsigned int count)
	{
		if (!m_owner.IsOperational() || !m_owner.Renderer().IsFrameOpen())
			return rts::render::RENDER_RESULT_FAILED;
		return m_owner.Renderer().SubmitInstanced(m_owner.Resources(), state,
			packet, worlds, count);
	}
private:
	NativeW3D2 &m_owner; // Stack-only synchronous sink, never queued.
};

bool RigidCommandMayPrepareLogicalState(rts::render::GameRenderCommandType type)
{
	using namespace rts::render;
	switch (type)
	{
	case GAME_RENDER_COMMAND_SET_TEXTURE:
	case GAME_RENDER_COMMAND_SET_MATERIAL:
	case GAME_RENDER_COMMAND_SET_LIGHT:
	case GAME_RENDER_COMMAND_SET_LIGHT_ENVIRONMENT:
	case GAME_RENDER_COMMAND_SET_TRANSFORM:
	case GAME_RENDER_COMMAND_SET_TEXTURE_FILTERS:
	case GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE:
	case GAME_RENDER_COMMAND_SET_TEXTURE_BUMP_ENVIRONMENT:
	case GAME_RENDER_COMMAND_SET_VERTEX_BUFFER:
	case GAME_RENDER_COMMAND_SET_INDEX_BUFFER:
	case GAME_RENDER_COMMAND_SET_INDEX_BUFFER_OFFSET:
	case GAME_RENDER_COMMAND_APPLY_RENDER_STATE_CHANGES:
	case GAME_RENDER_COMMAND_SET_AMBIENT_COLOR:
	case GAME_RENDER_COMMAND_DRAW_SHADOW_VOLUME:
	case GAME_RENDER_COMMAND_DRAW_TRIANGLES:
		return true;
	default:
		return false;
	}
}

thread_local const rts::render::GameRenderCommand *g_failureCommand = 0;
thread_local bool g_gameFailureStreakObserved = false;

class GameRenderCommandFailureScope
{
public:
	explicit GameRenderCommandFailureScope(
		const rts::render::GameRenderCommand *command) :
		m_previous(g_failureCommand)
	{
		g_failureCommand = command;
	}
	~GameRenderCommandFailureScope()
	{
		g_failureCommand = m_previous;
	}
private:
	const rts::render::GameRenderCommand *m_previous;
};

void CopySortedCommandBytes(std::vector<unsigned char> &target,
	const void *source, size_t byteCount)
{
	if (byteCount > target.capacity())
	{
		// Keep the previous binding intact if growth allocation fails.
		std::vector<unsigned char> replacement(byteCount);
		memcpy(replacement.data(), source, byteCount);
		target.swap(replacement);
		return;
	}
	if (byteCount > target.size())
		target.resize(byteCount);
	// The source may refer to the previous owner snapshot.
	memmove(target.data(), source, byteCount);
	target.resize(byteCount);
}

uint64_t PackTraceHandle(const rts::render::GameRenderHandle &handle)
{
	return (static_cast<uint64_t>(handle.index) << 32) | handle.generation;
}

void TraceGameFailure(rts::render::RenderResult result,
	unsigned int displayIteration, uint64_t lastSubmittedSequence,
	const rts::render::GameRenderCommand *command, const char *caller,
	unsigned int site)
{
	const char *path = getenv("RTS_RENDER_FAILURE_TRACE");
	if (path == 0 || path[0] == '\0') return;
	LARGE_INTEGER qpc = {};
	QueryPerformanceCounter(&qpc);
	const sorted_diag::Origin *origin = sorted_diag::ActiveOrigin();
	const bool hasOrigin = origin != 0 && origin->present;
	FILE *trace = fopen(path, "ab");
	if (trace != 0)
	{
		fprintf(trace,
			"renderer_failure source=game display_iteration=%u last_submitted=%llu result=%d operation=game-command command=%u value0=%u value1=%u value2=%u value3=%u value4=%u value5=%u resource0=%llu resource1=%llu command_present=%u caller=%.128s site=%u qpc=%llu sorted_origin_present=%u sorted_origin_result=%d sorted_origin_caller=%.128s sorted_origin_site=%u sorted_origin_reason=%.64s sorted_origin_qpc=%llu sorted_value0=%llu sorted_value1=%llu sorted_value2=%llu sorted_value3=%llu sorted_value4=%llu sorted_value5=%llu",
			displayIteration,
			static_cast<unsigned long long>(lastSubmittedSequence),
			static_cast<int>(result),
			command == 0 ? 0U : static_cast<unsigned int>(command->type),
			command == 0 ? 0U : command->value0,
			command == 0 ? 0U : command->value1,
			command == 0 ? 0U : command->value2,
			command == 0 ? 0U : command->value3,
			command == 0 ? 0U : command->value4,
			command == 0 ? 0U : command->value5,
			static_cast<unsigned long long>(command == 0 ? 0U :
				PackTraceHandle(command->resource0)),
			static_cast<unsigned long long>(command == 0 ? 0U :
				PackTraceHandle(command->resource1)),
			command == 0 ? 0U : 1U,
			caller == 0 ? "external-unknown" : caller, site,
			static_cast<unsigned long long>(qpc.QuadPart),
			hasOrigin ? 1U : 0U, hasOrigin ? static_cast<int>(origin->result) : 0,
			hasOrigin && origin->caller != 0 ? origin->caller : "none",
			hasOrigin ? origin->site : 0U,
			hasOrigin && origin->reason != 0 ? origin->reason : "none",
			static_cast<unsigned long long>(hasOrigin ? origin->qpc : 0),
			static_cast<unsigned long long>(hasOrigin ? origin->values[0] : 0),
			static_cast<unsigned long long>(hasOrigin ? origin->values[1] : 0),
			static_cast<unsigned long long>(hasOrigin ? origin->values[2] : 0),
			static_cast<unsigned long long>(hasOrigin ? origin->values[3] : 0),
			static_cast<unsigned long long>(hasOrigin ? origin->values[4] : 0),
			static_cast<unsigned long long>(hasOrigin ? origin->values[5] : 0));
		fprintf(trace, " sorted_depth_present=%u", hasOrigin && origin->depth.present ? 1U : 0U);
		if (hasOrigin && origin->depth.present)
		{
			const sorted_diag::DepthSnapshot &depth = origin->depth;
#define RTS_DEPTH_FIELD(name) fprintf(trace, " sorted_depth_" #name "=%llu", static_cast<unsigned long long>(depth.name))
			RTS_DEPTH_FIELD(bounds); RTS_DEPTH_FIELD(stride); RTS_DEPTH_FIELD(minimum);
			RTS_DEPTH_FIELD(vertexCount); RTS_DEPTH_FIELD(vertexFormat); RTS_DEPTH_FIELD(layoutCount);
			RTS_DEPTH_FIELD(vertexHandleIndex); RTS_DEPTH_FIELD(vertexHandleGeneration);
			RTS_DEPTH_FIELD(indexHandleIndex); RTS_DEPTH_FIELD(indexHandleGeneration); RTS_DEPTH_FIELD(shaderBits);
			RTS_DEPTH_FIELD(preTransformed); RTS_DEPTH_FIELD(commonZ); RTS_DEPTH_FIELD(kernelResult);
			RTS_DEPTH_FIELD(batchCount); RTS_DEPTH_FIELD(descriptorCount); RTS_DEPTH_FIELD(submittedJobs);
			RTS_DEPTH_FIELD(completedJobs); RTS_DEPTH_FIELD(workerThreadsUsed);
			RTS_DEPTH_FIELD(scratchOutputCount); RTS_DEPTH_FIELD(scratchCapacityBytes);
			RTS_DEPTH_FIELD(vertexAddress); RTS_DEPTH_FIELD(vertexBytes); RTS_DEPTH_FIELD(indexAddress);
			RTS_DEPTH_FIELD(indexCount); RTS_DEPTH_FIELD(outputAddress); RTS_DEPTH_FIELD(outputCount);
			RTS_DEPTH_FIELD(scratchAddress); RTS_DEPTH_FIELD(descriptorAddress);
			RTS_DEPTH_FIELD(firstIndex); RTS_DEPTH_FIELD(outputSlot); RTS_DEPTH_FIELD(outputNode); RTS_DEPTH_FIELD(outputZ);
#undef RTS_DEPTH_FIELD
			for (unsigned int i = 0; i < 3; ++i)
				fprintf(trace, " sorted_depth_sourceIndex%u=%u sorted_depth_relativeIndex%u=%u sorted_depth_outputIndex%u=%u",
					i, depth.sourceIndices[i], i, depth.relativeIndices[i], i, depth.outputIndices[i]);
			for (unsigned int i = 0; i < 9; ++i)
				fprintf(trace, " sorted_depth_xyzBits%u=%u", i, depth.xyzBits[i]);
			for (unsigned int i = 0; i < 4; ++i)
				fprintf(trace, " sorted_depth_zBits%u=%u", i, depth.zBits[i]);
			for (unsigned int i = 0; i < depth.layoutCount && i < 16; ++i)
				fprintf(trace, " sorted_depth_layoutSemantic%u=%u sorted_depth_layoutIndex%u=%u sorted_depth_layoutFormat%u=%u sorted_depth_layoutOffset%u=%u",
					i, depth.layoutSemantic[i], i, depth.layoutIndex[i], i, depth.layoutFormat[i], i, depth.layoutOffset[i]);
		}
		fprintf(trace, "\r\n");
		fclose(trace);
	}
}

rts::render::RenderResult BindNativeResourceOwners(
	rts::render::NativeW3DResources *resources)
{
	using namespace rts::render;
	RenderResult result = BindNativeW3DBufferResources(resources);
	if (result != RENDER_RESULT_OK) return result;
	result = BindNativeW3DTextureResources(resources);
	if (result != RENDER_RESULT_OK) UnbindNativeW3DBufferResources(resources);
	return result;
}

rts::render::RenderResult UnbindNativeResourceOwners(
	rts::render::NativeW3DResources *resources)
{
	using namespace rts::render;
	RenderResult result = UnbindNativeW3DTextureResources(resources);
	if (result != RENDER_RESULT_OK) return result;
	result = UnbindNativeW3DBufferResources(resources);
	if (result != RENDER_RESULT_OK) BindNativeW3DTextureResources(resources);
	return result;
}

bool IsFiniteGameFloat(float value)
{
	return value == value && value <= FLT_MAX && value >= -FLT_MAX;
}

bool IsValidGameCompare(unsigned int value)
{
	return value <= static_cast<unsigned int>(rts::render::RENDER_COMPARE_ALWAYS);
}

bool IsValidGameBlendFactor(unsigned int value)
{
	return value <= static_cast<unsigned int>(
		rts::render::RENDER_BLEND_INVERSE_DESTINATION_COLOR);
}

bool IsValidGameBlendOperation(unsigned int value)
{
	return value <= static_cast<unsigned int>(rts::render::RENDER_BLEND_MAXIMUM);
}

bool IsValidGameStencilOperation(unsigned int value)
{
	return value <= static_cast<unsigned int>(
		rts::render::RENDER_STENCIL_DECREMENT);
}

bool NormalizeGameStencilByte(unsigned int value, unsigned int *normalized)
{
	if (normalized == 0)
		return false;
	if (value <= 0xffU)
	{
		*normalized = value;
		return true;
	}

	// The historical title path sometimes widened an 8-bit stencil value by
	// replicating it into all four bytes.  Its shadow path also complements a
	// low-byte mask in a 32-bit unsigned expression, producing 0xffffffNN.
	// Accept only those two lossless encodings; unrelated wide values remain
	// invalid rather than being silently truncated.
	const unsigned int lowByte = value & 0xffU;
	const unsigned int repeatedByte = lowByte * 0x01010101U;
	const unsigned int signExtendedByte = 0xffffff00U | lowByte;
	if (value != repeatedByte && value != signExtendedByte)
		return false;
	*normalized = lowByte;
	return true;
}

bool IsValidGameShaderPath(const char *assetPath, char *normalized,
	size_t capacity)
{
	if (assetPath == 0 || normalized == 0 || capacity < 2)
		return false;
	size_t length = 0;
	for (; assetPath[length] != '\0'; ++length)
	{
		if (length + 1 >= capacity)
			return false;
		char character = assetPath[length];
		if (character == '/')
			character = '\\';
		if (character >= 'A' && character <= 'Z')
			character = static_cast<char>(character - 'A' + 'a');
		normalized[length] = character;
	}
	normalized[length] = '\0';
	return length != 0;
}

bool GameShaderPathEquals(const char *path, const char *expected)
{
	return path != 0 && expected != 0 && strcmp(path, expected) == 0;
}

rts::render::GpuHandle ToGameGpuHandle(
	const rts::render::GameRenderHandle &handle)
{
	return handle.generation == 0 ?
		rts::render::GpuHandle() :
	rts::render::GpuHandle(handle.index, handle.generation);
}

bool IsWellFormedGameHandle(const rts::render::GameRenderHandle &handle)
{
	// Slot zero is a valid native allocation. Only the all-zero game tuple
	// denotes null; UINT_MAX is the native invalid-index sentinel.
	return handle.generation == 0U ? handle.index == 0U :
		handle.index != UINT_MAX;
}

bool IsValidGameTopology(unsigned int value)
{
	return value <= static_cast<unsigned int>(
		rts::render::RENDER_PRIMITIVE_LINE_STRIP);
}

bool IsFiniteGameColor(const rts::render::RenderFloat4 &color)
{
	return IsFiniteGameFloat(color.x) && IsFiniteGameFloat(color.y) &&
		IsFiniteGameFloat(color.z) && IsFiniteGameFloat(color.w);
}

bool IsValidGameMaterialSource(unsigned int value)
{
	return value <= static_cast<unsigned int>(
		rts::render::RENDER_MATERIAL_SOURCE_COLOR2);
}

bool DecodeGameTextureArgument(unsigned int value,
	rts::render::RenderTextureArgument *argument, bool *complement,
	bool *alphaReplicate)
{
	const unsigned int modifiers =
		rts::render::GAME_TEXTURE_ARGUMENT_COMPLEMENT |
		rts::render::GAME_TEXTURE_ARGUMENT_ALPHA_REPLICATE;
	if (argument == 0 || complement == 0 || alphaReplicate == 0 ||
		(value & ~(0xffU | modifiers)) != 0U ||
		(value & 0xffU) > static_cast<unsigned int>(
			rts::render::RENDER_TEXTURE_ARG_TEMP))
	{
		return false;
	}
	*argument = static_cast<rts::render::RenderTextureArgument>(value & 0xffU);
	*complement = (value & rts::render::GAME_TEXTURE_ARGUMENT_COMPLEMENT) != 0;
	*alphaReplicate =
		(value & rts::render::GAME_TEXTURE_ARGUMENT_ALPHA_REPLICATE) != 0;
	return true;
}

bool IsValidGameClearDepth(float depth)
{
	return IsFiniteGameFloat(depth) && depth >= 0.0f && depth <= 1.0f;
}

bool CheckedGameSizeMultiply(size_t left, size_t right, size_t *result)
{
	if (result == 0 || (left != 0 && right > static_cast<size_t>(-1) / left))
		return false;
	*result = left * right;
	return true;
}

const char *const kNativeGameCaptureFile = "D3D11RendererCapture.tga";
const unsigned int kNativeGameCaptureMaxDimension = 65535;

bool WriteNativeGameCaptureTga(unsigned int width, unsigned int height,
	size_t rowPitch, rts::render::RenderFormat format, const void *pixels,
	size_t pixelBytes)
{
	if (pixels == 0 || width == 0 || height == 0 ||
		width > kNativeGameCaptureMaxDimension ||
		height > kNativeGameCaptureMaxDimension ||
		(format != rts::render::RENDER_FORMAT_B8G8R8A8_UNORM &&
			format != rts::render::RENDER_FORMAT_R8G8B8A8_UNORM))
	{
		remove(kNativeGameCaptureFile);
		return false;
	}
	size_t sourceRowBytes = 0;
	size_t requiredBytes = 0;
	size_t outputRowBytes = 0;
	if (!CheckedGameSizeMultiply(static_cast<size_t>(width), 4,
		&sourceRowBytes) || rowPitch < sourceRowBytes ||
		!CheckedGameSizeMultiply(rowPitch, static_cast<size_t>(height),
		&requiredBytes) || pixelBytes < requiredBytes ||
		!CheckedGameSizeMultiply(static_cast<size_t>(width), 3,
		&outputRowBytes))
	{
		remove(kNativeGameCaptureFile);
		return false;
	}

	FILE *file = fopen(kNativeGameCaptureFile, "wb");
	if (file == 0)
	{
		remove(kNativeGameCaptureFile);
		return false;
	}
	unsigned char header[18];
	memset(header, 0, sizeof(header));
	header[2] = 2; // uncompressed true-color image
	header[12] = static_cast<unsigned char>(width & 0xff);
	header[13] = static_cast<unsigned char>((width >> 8) & 0xff);
	header[14] = static_cast<unsigned char>(height & 0xff);
	header[15] = static_cast<unsigned char>((height >> 8) & 0xff);
	header[16] = 24;
	bool wroteFile = fwrite(header, 1, sizeof(header), file) ==
		sizeof(header);
	std::vector<unsigned char> outputRow;
	if (wroteFile)
	{
		try
		{
			outputRow.resize(outputRowBytes);
		}
		catch (...)
		{
			wroteFile = false;
		}
	}
	const unsigned char *sourcePixels =
		static_cast<const unsigned char *>(pixels);
	for (unsigned int row = height; wroteFile && row != 0; --row)
	{
		const unsigned char *source = sourcePixels +
			static_cast<size_t>(row - 1) * rowPitch;
		for (unsigned int column = 0; column < width; ++column)
		{
			const unsigned char *sourcePixel = source +
				static_cast<size_t>(column) * 4;
			unsigned char *outputPixel = &outputRow[
				static_cast<size_t>(column) * 3];
			if (format == rts::render::RENDER_FORMAT_B8G8R8A8_UNORM)
			{
				outputPixel[0] = sourcePixel[0];
				outputPixel[1] = sourcePixel[1];
				outputPixel[2] = sourcePixel[2];
			}
			else
			{
				outputPixel[0] = sourcePixel[2];
				outputPixel[1] = sourcePixel[1];
				outputPixel[2] = sourcePixel[0];
			}
		}
		wroteFile = fwrite(&outputRow[0], 1, outputRowBytes, file) ==
			outputRowBytes;
	}
	if (wroteFile && fflush(file) != 0)
		wroteFile = false;
	if (fclose(file) != 0)
		wroteFile = false;
	if (!wroteFile)
	{
		remove(kNativeGameCaptureFile);
		return false;
	}
	return true;
}

rts::render::RenderResult FirstNativeThreadedFailure(
	rts::render::RenderResult first, rts::render::RenderResult next)
{
	if (next == rts::render::RENDER_RESULT_DEVICE_REMOVED)
		return next;
	return first == rts::render::RENDER_RESULT_OK ? next : first;
}

bool InvokeGameCleanupRelease(rts::render::GameRenderCleanupHook *hook)
{
	if (hook == 0)
		return true;
	try
	{
		hook->ReleaseResources();
		return true;
	}
	catch (...)
	{
		return false;
	}
}

bool InvokeGameCleanupReAcquire(rts::render::GameRenderCleanupHook *hook)
{
	if (hook == 0)
		return true;
	try
	{
		hook->ReAcquireResources();
		return true;
	}
	catch (...)
	{
		return false;
	}
}

} // namespace

namespace rts { namespace render {

RenderResult FlushNativeGameRigidDraws(NativeW3D2 &owner)
{
	if (!owner.Resources().IsOwnerThread()) return RENDER_RESULT_OK;
	if (owner.m_rigidDrawBatch.Count() != 0 &&
		(!owner.IsOperational() || !owner.Renderer().IsFrameOpen()))
	{
		owner.m_rigidDrawBatch.Abandon();
		owner.RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
		return RENDER_RESULT_FAILED;
	}
	NativeRigidDrawSink sink(owner);
	RenderResult result = RENDER_RESULT_FAILED;
	try { result = owner.m_rigidDrawBatch.Flush(sink); }
	catch (...) { result = RENDER_RESULT_FAILED; }
	if (result != RENDER_RESULT_OK) owner.RecordGameFailure(result, __FUNCTION__, __LINE__);
	if (!owner.m_rigidDrawBatch.Emitting())
	{
		// All physical mutations advance this conservative context boundary.
		if (owner.m_rigidContextEpoch != ~static_cast<uint64_t>(0))
			++owner.m_rigidContextEpoch;
		else owner.EndGameRigidDrawScope();
	}
	return result;
}

} }


NativeW3D2::NativeShaderEntry::NativeShaderEntry() : live(false),
	vertexShader(false),
	pixelProgram(rts::render::RENDER_LEGACY_PIXEL_FIXED_FUNCTION),
	vertexProgram(rts::render::RENDER_LEGACY_VERTEX_FIXED_FUNCTION),
	generation(1)
{
}

rts::render::RenderResult NativeW3D2::BeginGameRigidDrawScope(
	const void *geometry, const void *category)
{
	if (!m_resources.IsOwnerThread())
		return rts::render::RENDER_RESULT_UNSUPPORTED;
	m_rigidHintEnabled = false;
	if (!IsOperational() || !m_renderer.IsFrameOpen() ||
		!m_renderer.SupportsRigidInstancing() ||
		m_rigidContextEpoch == ~static_cast<uint64_t>(0))
		return rts::render::RENDER_RESULT_UNSUPPORTED;
	if (geometry == 0 || category == 0)
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	m_rigidGeometry = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(geometry));
	m_rigidCategory = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(category));
	m_rigidHintEnabled = true;
	return rts::render::RENDER_RESULT_OK;
}

void NativeW3D2::EndGameRigidDrawScope()
{
	// Teardown can close rendering before the owner retires its hint.
	if (!m_resources.IsOwnerThread())
		return;
	m_rigidHintEnabled = false;
	m_rigidGeometry = 0;
	m_rigidCategory = 0;
}

rts::render::RenderResult NativeW3D2::FlushGameRigidDraws()
{
	return rts::render::FlushNativeGameRigidDraws(*this);
}

rts::render::RenderResult NativeW3D2::GetGameRigidDrawMetrics(
	rts::render::GameRigidDrawMetrics *metrics) const
{
	if (metrics == 0 || !m_resources.IsOwnerThread())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	const rts::render::GameRigidDrawBatch::AdmissionDiagnostics &diagnostics =
		m_rigidDrawBatch.Diagnostics();
	// This seam is sampled at cohort warm/stop boundaries, never per draw.
	printf("R2_RIGID_ADMISSION_DIAGNOSTIC identity=%llu range=%llu layout=%llu topology=%llu pipeline=%llu blend_alpha_npatch=%llu world=%llu stride32=%llu stride36=%llu stride_other=%llu accepted32=%llu accepted36=%llu\n",
		static_cast<unsigned long long>(diagnostics.rejected[0]),
		static_cast<unsigned long long>(diagnostics.rejected[1]),
		static_cast<unsigned long long>(diagnostics.rejected[2]),
		static_cast<unsigned long long>(diagnostics.rejected[3]),
		static_cast<unsigned long long>(diagnostics.rejected[4]),
		static_cast<unsigned long long>(diagnostics.rejected[5]),
		static_cast<unsigned long long>(diagnostics.rejected[6]),
		static_cast<unsigned long long>(diagnostics.declarations[0]),
		static_cast<unsigned long long>(diagnostics.declarations[1]),
		static_cast<unsigned long long>(diagnostics.declarations[2]),
		static_cast<unsigned long long>(diagnostics.accepted[0]),
		static_cast<unsigned long long>(diagnostics.accepted[1]));
	*metrics = m_rigidDrawBatch.Metrics();
	return rts::render::RENDER_RESULT_OK;
}

NativeW3D2::NativeW3D2() : m_resourceHost(256), m_resources(4096),
	m_rigidDrawBatch(), m_rigidHintEnabled(false), m_rigidGeometry(0),
	m_rigidCategory(0), m_rigidContextEpoch(1),
	m_borrowedBackend(false), m_gameResourcesOperational(false),
	m_line3DContext(&m_renderer, &m_resources),
	m_activeRenderTargetKind(rts::render::GAME_RENDER_TARGET_UNKNOWN),
	m_gameRenderTargetBinding(),
	m_gameViewport(), m_gameViewportValid(false), m_sortedPassIdentity(1),
	m_sortedFlushFailed(false), m_sortedBlockedByRigidFailure(false),
	m_restoreDefaultOnFrameClose(false),
	m_sortedReplayActive(false), m_sortedContextRestoreFailed(false),
	m_debugConsoleDisabled(false), m_gameFailure(), m_deferredFailure(),
	m_deferredFailureSequence(0), m_recoveredFailureSequence(0),
	m_asyncResourceFailure(false), m_rebuildingResources(false),
	m_reacquiringResources(false), m_reacquireFailure(),
	m_gameCaptureQueue(8), m_gameCaptureRequest(),
	m_gameCaptureDescriptorQueued(false), m_gameCaptureCompleted(false),
	m_gameCaptureResult(rts::render::RENDER_RESULT_OK),
	m_displayIterationEpoch(1), m_nativeSortingRenderer(),
	m_gameShaderCullInverted(false), m_gameCleanupHook(0),
	m_gameCameraValid(false),
	m_gameCameraView(), m_gameCameraProjection(), m_gameCameraViewport(),
	m_gameCameraNear(0.0f), m_gameCameraFar(1.0f), m_gameVertexBuffer(),
	m_gameIndexBuffer(), m_gameVertexStream(0), m_gameVertexStride(0),
	m_gameVertexOffset(0), m_gameIndexOffset(0), m_gameIndexBaseVertex(0),
	m_gameIndexFormat(rts::render::RENDER_FORMAT_R16_UINT),
	m_gameVertexFormat(rts::render::RENDER_VERTEX_POSITION3_COLOR),
	m_gameVertexLayout(),
	m_gameTopology(rts::render::RENDER_PRIMITIVE_TRIANGLE_LIST),
	m_gameVertexBound(false), m_gameIndexBound(false),
	m_primitiveUpVertexBuffer(), m_primitiveUpVertexDescriptor(),
	m_sortedVertexBuffer(), m_sortedVertexDescriptor(),
	m_sortedIndexBuffer(), m_sortedIndexDescriptor(),
	m_gameSortedVertexBytes(), m_gameSortedIndexBytes(),
	m_gameSortedVertexMinimum(0), m_gameSortedVertexCount(0),
	m_gameSortedVertexSourceOffset(0), m_gameSortedIndexStart(0),
	m_gameSortedIndexCount(0), m_gameShaders()
{
	for (unsigned int stage = 0;
		stage < rts::render::LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		m_gameTextures[stage] = rts::render::GpuHandle();
	}
}

NativeW3D2::~NativeW3D2()
{
	// A failed owned recovery can detach the renderer facade while the resource
	// table still retains the terminal render state. Use whichever state still
	// exists to determine affinity; otherwise an off-owner destructor would
	// fall through to Shutdown, reject after partially entering teardown, and
	// leave publication metadata pointing at a dead aggregate.
	const bool ownerThread = m_renderer.HasBackendState() ?
		m_renderer.IsOwnerThread() : m_resources.IsOwnerThread();
	if (!ownerThread)
	{
		// Publication must be removed before the aggregate's members start
		// tearing down. NativeW3DRenderer (last member) transfers its owned
		// state reference to the render-owner fallback queue; the queue callback
		// is the only place allowed to stop a ThreadedRenderDevice.
		{
			rts::render::NativeGameRenderOwnerLifecycleScope ownerLifecycleScope;
			if (ownerLifecycleScope.IsAcquired() &&
				ownerLifecycleScope.Get() == this)
			{
				ownerLifecycleScope.Publish(0);
			}
			// The shared lifecycle gate remains held while these exact publication
			// records are cleared.  The helpers perform metadata-only invalidation;
			// no GPU operation is legal from this foreign destructor thread.
			rts::render::InvalidateNativeW3DBufferResources(&m_resources);
			rts::render::InvalidateNativeW3DTextureResources(&m_resources);
		}
		{
			rts::render::NativeLine3DSubmitterLifecycleScope lineLifecycleScope;
			if (lineLifecycleScope.Get() == &m_line3DContext)
				lineLifecycleScope.Publish(0);
		}
		rts::render::ClearGameRendererStateForDestroyedOwner(this);
		return;
	}
	const rts::render::RenderResult shutdownResult = Shutdown();
	if (shutdownResult != rts::render::RENDER_RESULT_OK)
	{
		// Owner-thread shutdown failures remain fail-closed; the resource table
		// retains its exact state for the caller's explicit retry path.
		return;
	}
	if (rts::render::Get_Native_Line3D_Submitter() == &m_line3DContext)
	{
		rts::render::Set_Native_Line3D_Submitter(0);
	}
}

rts::render::RenderResult NativeW3D2::Initialize(void *window,
	const rts::render::NativeW3DRendererDescriptor &descriptor)
{
	if (rts::render::IsNativeGameRenderOwnerPinnedByCurrentThread() ||
		m_borrowedBackend)
	{
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	m_gameRenderTargetBinding = rts::render::RenderTargetBinding();
	m_reacquiringResources = false;
	m_reacquireFailure.reset();
	const rts::render::RenderResult result = m_renderer.Initialize(window,
		descriptor);
	if (result != rts::render::RENDER_RESULT_OK)
	{
		return result;
	}
	const rts::render::RenderResult bindResult = m_resources.Bind(&m_renderer);
	if (bindResult != rts::render::RENDER_RESULT_OK)
	{
		m_renderer.Shutdown();
		return bindResult;
	}
	rts::render::RenderResult bufferBindResult =
		m_resources.SetThreadedCompletionFence(FenceBufferPublications, this);
	if (bufferBindResult == rts::render::RENDER_RESULT_OK)
		bufferBindResult = BindNativeResourceOwners(&m_resources);
	if (bufferBindResult != rts::render::RENDER_RESULT_OK)
	{
		m_resources.Shutdown();
		m_renderer.Shutdown();
		return bufferBindResult;
	}
	if (!m_gameCaptureQueue.bindOwnerThread())
	{
		UnbindNativeResourceOwners(&m_resources);
		m_resources.Shutdown();
		m_renderer.Shutdown();
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	m_deferredFailure = rts::render::RenderFrameOutcome();
	m_deferredFailureSequence = 0;
	m_recoveredFailureSequence = 0;
	m_asyncResourceFailure = false;
	m_rebuildingResources = false;
	m_activeRenderTargetKind = rts::render::GAME_RENDER_TARGET_BACK_BUFFER;
	m_gameResourcesOperational = true;
	// Publish directly through the scope held by this transition. Calling the
	// convenience setter here would attempt a nested lifecycle acquisition,
	// which is deliberately rejected while lifecycle state is being published.
	rts::render::NativeGameRenderOwnerLifecycleScope ownerLifecycleScope;
	if (!ownerLifecycleScope.IsAcquired())
	{
		UnbindNativeResourceOwners(&m_resources);
		m_resources.Shutdown();
		m_renderer.Shutdown();
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	m_renderer.m_recoveryResources = &m_resources;
	ownerLifecycleScope.Publish(this);
	rts::render::NativeLine3DSubmitterLifecycleScope lineLifecycleScope;
	lineLifecycleScope.Publish(&m_line3DContext);
	return rts::render::RENDER_RESULT_OK;
}

rts::render::RenderResult NativeW3D2::AttachBackend(
	rts::render::IRenderDevice *device, rts::render::IRenderContext *context)
{
	if (rts::render::IsNativeGameRenderOwnerPinnedByCurrentThread() ||
		m_borrowedBackend || m_renderer.IsInitialized())
	{
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	m_gameRenderTargetBinding = rts::render::RenderTargetBinding();
	m_reacquiringResources = false;
	m_reacquireFailure.reset();
	rts::render::RenderResult result = m_resourceHost.Attach(device, context);
	if (result != rts::render::RENDER_RESULT_OK)
	{
		return result;
	}
	result = m_renderer.AttachBorrowedState(m_resourceHost.State());
	if (result != rts::render::RENDER_RESULT_OK)
	{
		m_resourceHost.Detach();
		return result;
	}
	result = m_resources.BindHost(&m_resourceHost);
	if (result != rts::render::RENDER_RESULT_OK)
	{
		m_renderer.DetachBorrowedState();
		m_resourceHost.Detach();
		return result;
	}
	result = m_resources.SetThreadedCompletionFence(FenceBufferPublications, this);
	if (result == rts::render::RENDER_RESULT_OK)
		result = BindNativeResourceOwners(&m_resources);
	if (result != rts::render::RENDER_RESULT_OK)
	{
		m_resources.Shutdown();
		m_renderer.DetachBorrowedState();
		m_resourceHost.Detach();
		return result;
	}
	if (!m_gameCaptureQueue.bindOwnerThread())
	{
		UnbindNativeResourceOwners(&m_resources);
		m_resources.Shutdown();
		m_renderer.DetachBorrowedState();
		m_resourceHost.Detach();
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	m_borrowedBackend = true;
	m_deferredFailure = rts::render::RenderFrameOutcome();
	m_deferredFailureSequence = 0;
	m_recoveredFailureSequence = 0;
	m_asyncResourceFailure = false;
	m_rebuildingResources = false;
	m_activeRenderTargetKind = rts::render::GAME_RENDER_TARGET_BACK_BUFFER;
	m_gameResourcesOperational = true;
	// See Initialize: publish directly through the already-acquired lifecycle
	// scope so owner publication cannot be mistaken for recursive teardown.
	rts::render::NativeGameRenderOwnerLifecycleScope ownerLifecycleScope;
	if (!ownerLifecycleScope.IsAcquired())
	{
		UnbindNativeResourceOwners(&m_resources);
		m_resources.Shutdown();
		m_renderer.DetachBorrowedState();
		m_resourceHost.Detach();
		m_borrowedBackend = false;
		m_gameResourcesOperational = false;
		m_activeRenderTargetKind =
			rts::render::GAME_RENDER_TARGET_UNKNOWN;
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	ownerLifecycleScope.Publish(this);
	rts::render::NativeLine3DSubmitterLifecycleScope lineLifecycleScope;
	lineLifecycleScope.Publish(&m_line3DContext);
	return rts::render::RENDER_RESULT_OK;
}

rts::render::RenderResult NativeW3D2::ReplaceBackendContext(
	rts::render::IRenderContext *context)
{
	if (rts::render::IsNativeGameRenderOwnerPinnedByCurrentThread() ||
		!m_resources.IsOwnerThread() || !m_borrowedBackend ||
		context == 0 || m_renderer.IsFrameOpen())
	{
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	// The context and resource epochs are one lifecycle boundary for both
	// GameEngineDevice commands and Line3D. Hold both publication gates while
	// replacing the backend pointer; otherwise a render could pin this owner
	// between context replacement and its publication update.
	rts::render::NativeGameRenderOwnerLifecycleScope ownerLifecycleScope;
	if (!ownerLifecycleScope.IsAcquired())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	(void)rts::render::FlushNativeGameRigidDraws(*this);
	m_rigidDrawBatch.Abandon();
	EndGameRigidDrawScope();
	const bool wasOwnerPublished = ownerLifecycleScope.Get() == this;
	if (wasOwnerPublished)
		ownerLifecycleScope.Publish(0);
	rts::render::NativeLine3DSubmitterLifecycleScope lifecycleScope;
	const bool wasPublished = lifecycleScope.Get() == &m_line3DContext;
	if (wasPublished)
	{
		lifecycleScope.Publish(0);
	}
	const rts::render::RenderResult result =
		m_resourceHost.ReplaceContext(context);
	if (wasPublished)
	{
		// ReplaceContext either leaves the old context usable on failure or
		// installs the supplied context on success.  In both cases the aggregate
		// service remains the owner after this quiescent transition.
		lifecycleScope.Publish(&m_line3DContext);
	}
	if (wasOwnerPublished)
		ownerLifecycleScope.Publish(this);
	if (result == rts::render::RENDER_RESULT_OK)
	{
		// A borrowed context replacement is the bridge's recovery boundary. The
		// old output views no longer describe the new context, so only the default
		// swap-chain binding may be carried into the next owner frame.
		m_nativeSortingRenderer.Clear();
		m_gameViewportValid = false;
		m_sortedPassIdentity = 1;
		m_sortedFlushFailed = m_sortedBlockedByRigidFailure = m_restoreDefaultOnFrameClose = false;
		m_sortedReplayActive = m_sortedContextRestoreFailed = false;
		m_gameRenderTargetBinding = rts::render::RenderTargetBinding();
		m_activeRenderTargetKind =
			rts::render::GAME_RENDER_TARGET_BACK_BUFFER;
	}
	return result;
}

rts::render::RenderResult NativeW3D2::DrainResourceCleanup(
	unsigned int maxCommands, unsigned int *drained)
{
	if (drained != 0) *drained = 0;
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	return !m_borrowedBackend ? rts::render::RENDER_RESULT_INVALID_ARGUMENT :
		m_resourceHost.DrainCleanup(maxCommands, drained);
}

rts::render::RenderResult NativeW3D2::PublishThreadedCompletion(
	rts::render::NativeW3DSubmissionSequence submissionSequence,
	bool resourceFailure)
{
	// Both the owned native product and the legacy bridge may use the same
	// publication path.  The registry deliberately accepts a completion after
	// the threaded device has reported removal so failed optimistic ranges can
	// be invalidated before recovery; checking IsInitialized() here would drop
	// that authority transition.
	if (!m_renderer.HasBackendState() || !m_resources.IsOwnerThread())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	return m_resources.PublishThreadedCompletion(submissionSequence,
		resourceFailure);
}

void NativeW3D2::RememberThreadedFailure(
	const rts::render::RenderFrameOutcome &outcome,
	rts::render::NativeW3DSubmissionSequence sequence)
{
	if (outcome.result() == rts::render::RENDER_RESULT_OK)
		return;
	if (m_deferredFailureSequence == 0 ||
		rts::render::ShouldReplaceLegacyAsyncFrameFailure(m_deferredFailure,
			outcome, m_recoveredFailureSequence == m_deferredFailureSequence))
	{
		m_deferredFailure = outcome;
		m_deferredFailureSequence = sequence;
		m_recoveredFailureSequence = 0;
	}
}

rts::render::RenderResult NativeW3D2::PollThreadedCompletions(
	rts::render::NativeW3DSubmissionSequence wanted,
	rts::render::ThreadedRenderFrameCompletion *matched)
{
	using namespace rts::render;
	if (IsNativeGameRenderOwnerPinnedByCurrentThread() &&
		GetGameRenderClientNativeOwner() == this)
	{
		IRenderDevice *device = m_renderer.BorrowThreadedCompletionDevice();
		if (device == 0)
			return RENDER_RESULT_OK;
		if (!m_resources.IsOwnerThread())
			return RENDER_RESULT_INVALID_ARGUMENT;
		return PollThreadedCompletionsFromDevice(device, wanted, matched);
	}
	if (!m_renderer.IsThreaded())
		return RENDER_RESULT_OK;
	if (!m_resources.IsOwnerThread())
		return RENDER_RESULT_INVALID_ARGUMENT;
	IRenderDevice *device = 0;
	return PollThreadedCompletionsFromDevice(device, wanted, matched);
}

rts::render::RenderResult NativeW3D2::PollThreadedCompletionsFromDevice(
	rts::render::IRenderDevice *&device,
	rts::render::NativeW3DSubmissionSequence wanted,
	rts::render::ThreadedRenderFrameCompletion *matched)
{
	using namespace rts::render;
	if (matched != 0)
		*matched = ThreadedRenderFrameCompletion();
	RenderResult result = RENDER_RESULT_OK;
	ThreadedRenderFrameCompletion completed;
	// Neither publication nor failure retention invokes callbacks or drains
	// cleanup. Preserve their authority checks and the exact FIFO failure order.
	while (device != 0 ? PollThreadedRenderCompletion(device, &completed) :
		m_renderer.PollThreadedCompletion(&completed))
	{
		const RenderResult publication = PublishThreadedCompletion(
			completed.sequence, completed.resourceFailure);
		if (publication != RENDER_RESULT_OK)
		{
			// Failure handling observes live operational state. End the borrow
			// first and use the ordinary facade for the remaining FIFO records.
			device = 0;
			m_asyncResourceFailure = true;
			result = FirstNativeThreadedFailure(result, publication);
			RenderFrameOutcome publicationFailure;
			publicationFailure.recordCommandFailure(publication);
			publicationFailure.setOperational(m_renderer.IsBackendOperational());
			RememberThreadedFailure(publicationFailure, completed.sequence);
		}
		if (completed.resourceFailure)
			m_asyncResourceFailure = true;
		if (matched != 0 && wanted != 0 &&
			completed.sequence == wanted)
			*matched = completed;
		if (completed.result != RENDER_RESULT_OK)
			RememberThreadedFailure(completed.outcome, completed.sequence);
	}
	device = 0;
	return result;
}

rts::render::RenderResult NativeW3D2::FenceBufferPublications(void *owner)
{
	return static_cast<NativeW3D2 *>(owner)->FenceThreadedRender();
}

rts::render::RenderResult NativeW3D2::FenceThreadedRender()
{
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (!m_renderer.IsThreaded())
		return rigidBarrier;
	const rts::render::RenderResult drainResult = m_renderer.DrainThreaded();
	const rts::render::RenderResult publicationResult =
		PollThreadedCompletions();
	return FirstNativeThreadedFailure(rigidBarrier,
		FirstNativeThreadedFailure(drainResult, publicationResult));
}

rts::render::RenderResult NativeW3D2::CancelOpenThreadedFrame(
	rts::render::RenderResult reason)
{
	if (!m_renderer.IsFrameOpen() &&
		(!m_renderer.IsThreaded() ||
		 m_renderer.CurrentThreadedFrameSequence() == 0))
		return rts::render::RENDER_RESULT_OK;
	const bool threaded = m_renderer.IsThreaded();
	const rts::render::RenderResult result = threaded ?
		m_renderer.CancelThreadedFrame(reason) : m_renderer.EndFrame(false);
	ApplyDeferredDefaultAfterClose();
	return !threaded && result == rts::render::RENDER_RESULT_OK ? reason : result;
}

void NativeW3D2::ApplyDeferredDefaultAfterClose()
{
	// A failed restore leaves the current pass intact until the producer
	// closes. Begin replays retained passes on their own targets, then
	// binds the logical default before clearing.
	if (!m_restoreDefaultOnFrameClose || m_renderer.IsFrameOpen() ||
		m_renderer.CurrentThreadedFrameSequence() != 0)
		return;
	m_restoreDefaultOnFrameClose = false;
	m_gameRenderTargetBinding = rts::render::RenderTargetBinding();
	m_activeRenderTargetKind = rts::render::GAME_RENDER_TARGET_BACK_BUFFER;
}

bool NativeW3D2::CanRebuildResources() const
{
	return m_rebuildingResources && m_resources.IsOwnerThread() &&
		m_renderer.HasBackendState() && m_renderer.IsBackendOperational() &&
		!m_renderer.IsFrameOpen();
}

rts::render::RenderResult NativeW3D2::ServiceThreadedCompletions()
{
	rts::frame_timing::SampledScope serviceThreadedCompletionsTiming(
		rts::frame_timing::RendererNativeServiceThreadedCompletionsSampled64);
	using namespace rts::render;
	RenderResult result = RENDER_RESULT_OK;
	if (IsNativeGameRenderOwnerPinnedByCurrentThread() &&
		GetGameRenderClientNativeOwner() == this)
	{
		IRenderDevice *device = m_renderer.BorrowThreadedCompletionDevice();
		if (device == 0)
			return RENDER_RESULT_OK;
		if (!m_resources.IsOwnerThread())
			return RENDER_RESULT_INVALID_ARGUMENT;
		result = PollThreadedCompletionsFromDevice(device, 0, 0);
	}
	else
	{
		if (!m_renderer.IsThreaded())
			return RENDER_RESULT_OK;
		if (!m_resources.IsOwnerThread())
			return RENDER_RESULT_INVALID_ARGUMENT;
		result = PollThreadedCompletions();
	}
	// The device borrow has ended. Operational status can change asynchronously;
	// every probe, wait, callback and recovery below must observe the live facade.
	// Resource-only packets have no frame completion. If their owner-side fence
	// reports a removal, retain a synthetic outcome so recovery is still driven
	// by the next render-owner boundary.
	if (!m_renderer.IsBackendOperational() &&
		(m_deferredFailureSequence == 0 ||
			(m_recoveredFailureSequence == m_deferredFailureSequence &&
				m_deferredFailure.recoveryResult() == RENDER_RESULT_OK)))
	{
		const RenderResult stalledResult = m_renderer.DrainThreaded();
		const RenderResult publicationResult = PollThreadedCompletions();
		result = FirstNativeThreadedFailure(result, stalledResult);
		result = FirstNativeThreadedFailure(result, publicationResult);
		if (stalledResult != RENDER_RESULT_OK ||
			!m_renderer.IsBackendOperational())
		{
			RenderFrameOutcome stalledOutcome;
			// A resource-only packet has no completion mailbox record. The fence
			// normally carries its failure, but a backend can become non-operational
			// while returning OK from the control packet (for example after an
			// asynchronous device-loss transition). Keep that transition visible to
			// the aggregate instead of allowing the next draw to fail closed without
			// entering recovery.
			const RenderResult failure = stalledResult != RENDER_RESULT_OK ?
				stalledResult : RENDER_RESULT_DEVICE_REMOVED;
			stalledOutcome.recordCommandFailure(failure);
			stalledOutcome.setOperational(false);
			RememberThreadedFailure(stalledOutcome,
				static_cast<NativeW3DSubmissionSequence>(
					~static_cast<NativeW3DSubmissionSequence>(0)));
			m_asyncResourceFailure = true;
		}
	}
	if (m_deferredFailureSequence != 0 &&
		(m_deferredFailure.hasDeviceRemoval() ||
			!m_renderer.IsBackendOperational()) &&
		m_recoveredFailureSequence != m_deferredFailureSequence)
	{
		const RenderResult cancelResult = CancelOpenThreadedFrame(
			RENDER_RESULT_DEVICE_REMOVED);
		if (cancelResult != RENDER_RESULT_OK &&
			cancelResult != RENDER_RESULT_INVALID_ARGUMENT)
			result = FirstNativeThreadedFailure(result, cancelResult);
		const RenderResult fenceResult = FenceThreadedRender();
		result = FirstNativeThreadedFailure(result, fenceResult);
		const RenderResult recoveryResult =
			m_renderer.CanRecoverDevice() ? RecoverOwnedDevice() :
			RENDER_RESULT_INVALID_ARGUMENT;
		m_deferredFailure.recordRecovery(recoveryResult);
		m_deferredFailure.setOperational(
			m_renderer.IsBackendOperational());
		m_recoveredFailureSequence = m_deferredFailureSequence;
		if (recoveryResult != RENDER_RESULT_OK)
			result = FirstNativeThreadedFailure(result, recoveryResult);
	}
	if (m_asyncResourceFailure && m_renderer.IsBackendOperational())
	{
		// PublishThreadedCompletion already invalidates the exact failed ranges.
		// Cancel any producer work which was assembled after that completion and
		// retain one aggregate failure for the next display boundary.
		const RenderResult cancelResult = CancelOpenThreadedFrame(
			RENDER_RESULT_FAILED);
		if (cancelResult != RENDER_RESULT_OK &&
			cancelResult != RENDER_RESULT_INVALID_ARGUMENT)
			result = FirstNativeThreadedFailure(result, cancelResult);
		const RenderResult fenceResult = FenceThreadedRender();
		result = FirstNativeThreadedFailure(result, fenceResult);
		RenderFrameOutcome resourceFailure;
		resourceFailure.recordCommandFailure(RENDER_RESULT_FAILED);
		resourceFailure.setOperational(true);
		RememberThreadedFailure(resourceFailure,
			static_cast<NativeW3DSubmissionSequence>(
				~static_cast<NativeW3DSubmissionSequence>(0)));
		m_asyncResourceFailure = false;
	}
	return result;
}

rts::render::RenderResult NativeW3D2::RecoverDevice()
{
	if (rts::render::IsNativeGameRenderOwnerPinnedByCurrentThread() ||
		m_borrowedBackend || !m_resources.IsOwnerThread() ||
		(!m_renderer.CanRecoverDevice() &&
			!(m_renderer.IsThreaded() &&
				(m_renderer.IsFrameOpen() ||
				 m_renderer.CurrentThreadedFrameSequence() != 0) &&
				m_renderer.HasRecoverableOwnedDevice())))
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	// CanRecoverDevice requires a sealed frame. An owned threaded frame must
	// reach cancellation first; RecoverOwnedDevice rechecks that requirement
	// after the lifecycle fence. Borrowed/off-owner/pinned callers stay rejected.
	// Hold the lifecycle authority over the complete recovery transaction,
	// including the pre-recovery frame fence. A concurrent shutdown/replace
	// must not detach the aggregate between this admission check and the
	// cleanup/reacquire callbacks below.
	rts::render::NativeGameRenderOwnerLifecycleScope lifecycleScope;
	if (!lifecycleScope.IsAcquired())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	(void)rts::render::FlushNativeGameRigidDraws(*this);
	m_rigidDrawBatch.Abandon();
	EndGameRigidDrawScope();
	// A producer frame may still be open when an asynchronous completion reports
	// removal. Seal it as a failed non-visible frame before the lifecycle fence;
	// otherwise the threaded backend retains its reserved completion slot and a
	// later recovery/shutdown can never quiesce the owner.
	rts::render::NativeW3DSubmissionSequence cancelledSequence = 0;
	if (m_renderer.IsThreaded() &&
		(m_renderer.IsFrameOpen() ||
		 m_renderer.CurrentThreadedFrameSequence() != 0))
	{
		const rts::render::NativeW3DSubmissionSequence frameSequence =
			m_renderer.CurrentThreadedFrameSequence();
		const rts::render::NativeW3DSubmissionSequence previousSequence =
			m_renderer.LastThreadedSubmissionSequence();
		const rts::render::RenderResult cancelResult =
			CancelOpenThreadedFrame(rts::render::RENDER_RESULT_DEVICE_REMOVED);
		const rts::render::NativeW3DSubmissionSequence submittedSequence =
			m_renderer.LastThreadedSubmissionSequence();
		// Serial submission may return the first already-latched producer error,
		// while parallel submission returns enqueue success. Continue only when
		// the exact open producer sequence was accepted and the facade agrees it
		// is closed; a rejected/stale cancellation must not enter recovery.
		if (frameSequence == 0 || m_renderer.CurrentThreadedFrameSequence() != 0 ||
			m_renderer.IsFrameOpen() || submittedSequence != frameSequence ||
			submittedSequence == previousSequence)
		{
			return cancelResult == rts::render::RENDER_RESULT_OK ?
				rts::render::RENDER_RESULT_INVALID_ARGUMENT : cancelResult;
		}
		cancelledSequence = submittedSequence;
	}
	if (m_renderer.IsThreaded())
	{
		const rts::render::RenderResult fenceResult = FenceThreadedRender();
		const bool exactCancelledFrameFailure = cancelledSequence != 0 &&
			m_deferredFailureSequence == cancelledSequence &&
			m_deferredFailure.result() == fenceResult;
		if (fenceResult != rts::render::RENDER_RESULT_OK &&
			m_renderer.IsBackendOperational() && !exactCancelledFrameFailure)
			return fenceResult;
	}
	// The fence may have retained a failed frame for the next display boundary.
	// Associate this explicit recovery attempt with that exact outcome, just as
	// ServiceThreadedCompletions does, without consuming its failure telemetry.
	const rts::render::NativeW3DSubmissionSequence recoverySequence =
		m_deferredFailureSequence;
	const rts::render::RenderResult recoveryResult = RecoverOwnedDevice();
	if (recoverySequence != 0 &&
		m_deferredFailureSequence == recoverySequence)
	{
		m_deferredFailure.recordRecovery(recoveryResult);
		m_deferredFailure.setOperational(m_renderer.IsBackendOperational());
		m_recoveredFailureSequence = recoverySequence;
	}
	return recoveryResult;
}

rts::render::RenderResult NativeW3D2::ReAcquireGameResources()
{
	// GameRenderCleanupHook has a void callback, so resource factories report
	// their failures through RecordGameFailure. Isolate that callback result
	// from the ordinary frame latch and inspect it after the callback returns.
	m_reacquireFailure.reset();
	m_reacquiringResources = true;
	const bool callbackResult = InvokeGameCleanupReAcquire(m_gameCleanupHook);
	m_reacquiringResources = false;
	if (!callbackResult)
		return m_reacquireFailure.hasFailure() ? m_reacquireFailure.result() :
			rts::render::RENDER_RESULT_FAILED;
	return m_reacquireFailure.hasFailure() ? m_reacquireFailure.result() :
		rts::render::RENDER_RESULT_OK;
}

rts::render::RenderResult NativeW3D2::RecoverOwnedDevice()
{
	if (m_borrowedBackend || !m_resources.IsOwnerThread() ||
		!m_renderer.CanRecoverDevice())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	(void)rts::render::FlushNativeGameRigidDraws(*this);
	m_rigidDrawBatch.Abandon();
	EndGameRigidDrawScope();
	// Sorted submissions copy logical handles from the old device epoch. A
	// failed flush may retain them for a same-device retry, but recovery must
	// retire them before title resources are released and reacquired.
	m_nativeSortingRenderer.Clear();
	m_gameViewportValid = false;
	m_sortedPassIdentity = 1;
	m_sortedFlushFailed = m_sortedBlockedByRigidFailure = m_restoreDefaultOnFrameClose = false;
	m_sortedReplayActive = m_sortedContextRestoreFailed = false;
	m_gameResourcesOperational = false;
	m_activeRenderTargetKind = rts::render::GAME_RENDER_TARGET_UNKNOWN;
	m_gameRenderTargetBinding = rts::render::RenderTargetBinding();
	m_reacquiringResources = false;
	m_reacquireFailure.reset();
	m_rebuildingResources = true;
	if (m_gameCaptureQueue.bindOwnerThread())
	{
		m_gameCaptureQueue.cancelCurrent(rts::render::RENDER_RESULT_DEVICE_REMOVED);
		m_gameCaptureRequest.clear();
	}
	if (!InvokeGameCleanupRelease(m_gameCleanupHook))
	{
		m_rebuildingResources = false;
		m_gameCaptureRequest.clear();
		RecordGameFailure(rts::render::RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_FAILED;
	}
	const rts::render::RenderResult result = m_renderer.RecoverDevice();
	// ReAcquire is deliberately called only after the native backend has
	// completed recovery.  A failed recovery tears down the owner, so calling
	// into a retained game resource hook at that point would recreate objects
	// against a dead device. The rebuild flag admits only resource recreation;
	// frame/draw entry points still require m_gameResourcesOperational.
	if (result == rts::render::RENDER_RESULT_OK)
	{
		const rts::render::RenderResult reacquireResult =
			ReAcquireGameResources();
		if (reacquireResult != rts::render::RENDER_RESULT_OK)
		{
			m_rebuildingResources = false;
			m_gameResourcesOperational = false;
			m_activeRenderTargetKind =
				rts::render::GAME_RENDER_TARGET_UNKNOWN;
			if (m_gameCaptureQueue.bindOwnerThread())
			{
				m_gameCaptureQueue.cancelCurrent(reacquireResult);
				m_gameCaptureRequest.clear();
			}
			RecordGameFailure(reacquireResult, __FUNCTION__, __LINE__);
			return reacquireResult;
		}
	}
	m_rebuildingResources = false;
	if (result == rts::render::RENDER_RESULT_OK)
	{
		// Native D3D11 recovery recreates and binds the swap-chain back buffer;
		// any prior render-to-texture binding is no longer active. The title must
		// issue a fresh SET_RENDER_TARGET command before using a texture target.
		m_activeRenderTargetKind = rts::render::GAME_RENDER_TARGET_BACK_BUFFER;
		m_gameResourcesOperational = true;
		m_asyncResourceFailure = false;
	}
	else
	{
		m_gameResourcesOperational = false;
		m_activeRenderTargetKind = rts::render::GAME_RENDER_TARGET_UNKNOWN;
	}
	if (result != rts::render::RENDER_RESULT_OK)
	{
		RecordGameFailure(result, __FUNCTION__, __LINE__);
	}
	return result;
}

rts::render::RenderResult NativeW3D2::Shutdown()
{
	if (rts::render::IsNativeGameRenderOwnerPinnedByCurrentThread())
	{
		// A command scope pins this aggregate through its complete virtual call.
		// Teardown from a callback would otherwise clear the very owner that is
		// still executing and leave the caller dereferencing detached state.
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	// Failed owned recovery can detach the renderer while its resource
	// table is still bound. Only a fully detached aggregate has no owner.
	if ((m_renderer.HasBackendState() || m_renderer.m_recoveryResources == &m_resources) &&
		!m_resources.IsOwnerThread())
	{
		// Do not bind/cancel/unpublish anything from an arbitrary thread.  The
		// resource state and all backend interfaces are owned by the render thread.
		fputs("NativeW3D2::Shutdown called off owner thread\n", stderr);
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (m_borrowedBackend && m_renderer.IsFrameOpen())
	{
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	// Pin the complete drain/callback/teardown transaction. Queries may
	// recurse on this thread, but lifecycle mutation must wait or be rejected.
	rts::render::NativeGameRenderOwnerLifecycleScope ownerLifecycleScope;
	if (!ownerLifecycleScope.IsAcquired())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	(void)rts::render::FlushNativeGameRigidDraws(*this);
	m_rigidDrawBatch.Abandon();
	EndGameRigidDrawScope();
	if (!m_borrowedBackend && m_renderer.IsThreaded())
	{
		// Owned threaded shutdown must close the producer packet and wait for the
		// owner before resource metadata is detached.  A device-removal result is
		// retained for diagnostics, but does not justify abandoning accepted
		// packets or leaving the worker alive behind a destroyed aggregate.
		const rts::render::RenderResult cancelResult =
			CancelOpenThreadedFrame(rts::render::RENDER_RESULT_FAILED);
		if (cancelResult != rts::render::RENDER_RESULT_OK &&
			cancelResult != rts::render::RENDER_RESULT_INVALID_ARGUMENT)
			m_gameFailure.record(cancelResult);
		const rts::render::RenderResult fenceResult = FenceThreadedRender();
		if (fenceResult != rts::render::RENDER_RESULT_OK)
			m_gameFailure.record(fenceResult);
	}
	// Cancel retained callbacks while the still-published owner is pinned.
	if (m_gameCaptureQueue.bindOwnerThread())
		m_gameCaptureQueue.cancelCurrent(rts::render::RENDER_RESULT_FAILED);
	// Unpublish before any backend/resource teardown and keep the publication
	// gate held across the entire transition. Native wrappers either complete
	// before this scope or observe the null owner; they cannot dereference a
	// detached aggregate.
	if (ownerLifecycleScope.Get() == this)
		ownerLifecycleScope.Publish(0);
	m_activeRenderTargetKind = rts::render::GAME_RENDER_TARGET_UNKNOWN;
	m_gameRenderTargetBinding = rts::render::RenderTargetBinding();
	m_gameResourcesOperational = false;
	m_reacquiringResources = false;
	m_reacquireFailure.reset();
	m_nativeSortingRenderer.Clear();
	m_gameViewportValid = false;
	m_sortedPassIdentity = 1;
	m_sortedFlushFailed = m_sortedBlockedByRigidFailure = m_restoreDefaultOnFrameClose = false;
	m_sortedReplayActive = m_sortedContextRestoreFailed = false;
	m_gameFailure.reset();
	m_deferredFailure = rts::render::RenderFrameOutcome();
	m_deferredFailureSequence = 0;
	m_recoveredFailureSequence = 0;
	m_asyncResourceFailure = false;
	m_rebuildingResources = false;
	// Quiesce every Line3D caller before touching either the resource table or
	// its backend context.  The gate is held across the complete transition, so
	// a new render cannot observe a published context while resources are being
	// destroyed.  Drain registered per-line caches first; their handles then
	// become empty and remain reclaimable by Line3D objects destroyed later.
	rts::render::NativeLine3DSubmitterLifecycleScope lifecycleScope;
	const bool wasPublished = lifecycleScope.Get() == &m_line3DContext;
	if (wasPublished)
	{
		lifecycleScope.Publish(0);
	}
	m_line3DContext.DrainLine3D();
	// A foreign facade may have transferred its final ticket after the last
	// frame. Drain the accepted snapshot while the backend is still usable,
	// after the draw barrier and any threaded fence. Waiting until renderer
	// teardown would leave the table blocked by its own queued tickets.
	// A live or newly arriving ticket still prevents operational shutdown.
	if (m_renderer.m_state != 0)
	{
		unsigned int drained = 0;
		const rts::render::RenderResult cleanup =
			m_renderer.m_state->DrainCleanup(0, &drained);
		if (cleanup != rts::render::RENDER_RESULT_OK)
			return cleanup;
	}
	const rts::render::RenderResult unbindResult =
		UnbindNativeResourceOwners(&m_resources);
	if (unbindResult != rts::render::RENDER_RESULT_OK)
		return unbindResult;
	const rts::render::RenderResult resourcesResult = m_resources.Shutdown();
	if (resourcesResult != rts::render::RENDER_RESULT_OK)
	{
		// The table is still live after a failed shutdown. Restore the binding so
		// dynamic-buffer owners retain a valid retry path, while keeping the
		// public owner unpublished until the caller retries teardown.
		BindNativeResourceOwners(&m_resources);
		return resourcesResult;
	}
	m_primitiveUpVertexBuffer = rts::render::GpuHandle();
	m_primitiveUpVertexDescriptor = rts::render::BufferDescriptor();
	m_sortedVertexBuffer = rts::render::GpuHandle();
	m_sortedVertexDescriptor = rts::render::BufferDescriptor();
	m_sortedIndexBuffer = rts::render::GpuHandle();
	m_sortedIndexDescriptor = rts::render::BufferDescriptor();
	m_renderer.m_recoveryResources = 0;
	if (m_borrowedBackend)
	{
		const rts::render::RenderResult hostResult = m_resourceHost.Detach();
		if (hostResult == rts::render::RENDER_RESULT_OK)
		{
			const rts::render::RenderResult rendererResult =
				m_renderer.DetachBorrowedState();
			if (rendererResult != rts::render::RENDER_RESULT_OK)
			{
				return rendererResult;
			}
			m_borrowedBackend = false;
		}
		return hostResult;
	}
	return m_renderer.Shutdown();
}

bool NativeW3D2::IsInitialized() const
{
	return m_renderer.IsInitialized() || IsAttachedToBorrowedBackend();
}

bool NativeW3D2::IsOperational() const
{
	return IsInitialized() && m_gameResourcesOperational &&
		m_activeRenderTargetKind !=
		rts::render::GAME_RENDER_TARGET_UNKNOWN;
}

bool NativeW3D2::IsRebuildingResources() const
{
	// The title cleanup hook spans two phases: ReleaseResources runs while the
	// old backend may already be unavailable, then ReAcquireResources runs after
	// recovery. Expose the owner-thread lifecycle window to logical resource
	// deletion in both phases; actual native creation remains guarded by the
	// stricter CanRebuildResources() predicate below.
	return m_rebuildingResources && m_resources.IsOwnerThread();
}

rts::render::GameRenderTargetKind NativeW3D2::ActiveRenderTargetKind() const
{
	return m_activeRenderTargetKind;
}

rts::render::RenderResult NativeW3D2::FinishGameRenderFrame(bool capture,
	bool present)
{
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK)
	{
		// The rigid barrier stopped sorting before its first cohort. Preserve
		// every active pass across cancellation, including viewport changes.
		if (m_renderer.IsFrameOpen() && !m_nativeSortingRenderer.Empty())
			m_sortedBlockedByRigidFailure = true;
		if (capture && m_gameCaptureQueue.bindOwnerThread())
			m_gameCaptureQueue.cancelCurrent(rigidBarrier);
		m_gameCaptureRequest.clear();
		const rts::render::RenderResult cancelled = CancelOpenThreadedFrame(rigidBarrier);
		// WW3D publishes loaded textures and resets its allocators before the
		// next display iteration. Once the failed frame is closed, retire only
		// the consumed batch latch. End and the frame outcome keep the failure.
		if (!m_renderer.IsFrameOpen() && m_renderer.CurrentThreadedFrameSequence() == 0 &&
			!m_rigidDrawBatch.Emitting() && m_rigidDrawBatch.Count() == 0)
			m_rigidDrawBatch.Abandon();
		return FirstNativeThreadedFailure(rigidBarrier, cancelled);
	}
	using namespace rts::render;
	if (!m_renderer.IsFrameOpen())
	{
		const RenderResult result = RENDER_RESULT_INVALID_ARGUMENT;
		if (capture && m_gameCaptureQueue.bindOwnerThread())
			m_gameCaptureQueue.cancelCurrent(result);
		if (capture)
			m_gameCaptureRequest.clear();
		RecordGameFailure(result, __FUNCTION__, __LINE__);
		return result;
	}

	// D3D11 capture maps a staging copy only after the immediate frame has
	// ended. Keep teardown, readback, and presentation as three explicit owner
	// operations so a failed stage can cancel the outstanding callbacks without
	// presenting a partially completed frame. A non-visible frame must never
	// consume a visible capture request.
	const bool requestedCapture = capture && present &&
		m_activeRenderTargetKind == GAME_RENDER_TARGET_BACK_BUFFER &&
		m_gameCaptureQueue.bindOwnerThread() &&
		m_gameCaptureQueue.pendingCount() != 0U;
	const RenderResult endResult = m_renderer.EndFrame(false);
	if (endResult != RENDER_RESULT_OK)
	{
		ApplyDeferredDefaultAfterClose();
		// NativeW3DRenderer seals a failed threaded frame itself. Calling
		// FinalizeEndedFrame again here would submit an empty second packet (and
		// can hide the original failure behind INVALID_ARGUMENT). Keep callback
		// cancellation tied to the first failure and leave the facade in lockstep.
		RecordGameFailure(endResult, __FUNCTION__, __LINE__);
		if (capture && m_gameCaptureQueue.bindOwnerThread())
			m_gameCaptureQueue.cancelCurrent(endResult);
		if (capture)
			m_gameCaptureRequest.clear();
		return endResult;
	}

	RenderBackBufferInfo captureInfo;
	std::vector<unsigned char> capturePixels;
	size_t captureRowPitch = 0;
	RenderFormat captureFormat = RENDER_FORMAT_UNKNOWN;
	if (requestedCapture)
	{
		const RenderResult captureResult = PrepareGameBackBufferCapture(
			&captureInfo, &capturePixels, &captureRowPitch, &captureFormat);
		if (captureResult != RENDER_RESULT_OK)
		{
			// PrepareGameBackBufferCapture cancels the queue before returning a
			// readback failure. Latch it at the aggregate boundary so the title
			// adapter cannot mistake a failed capture for a visible frame.
			RecordGameFailure(captureResult, __FUNCTION__, __LINE__);
			const RenderResult finalizeResult =
				m_renderer.FinalizeEndedFrame(false);
			if (finalizeResult != RENDER_RESULT_OK)
				RecordGameFailure(finalizeResult, __FUNCTION__, __LINE__);
			return captureResult;
		}
	}

	// Queue admission is not execution success in the parallel owner. Keep the
	// sequence around the final submission and fence only when a capture needs
	// the actual presented-frame completion. Ordinary frames remain overlapped;
	// SYNC_RENDERER and the next owner boundary poll non-blockingly.
	const uint64_t previousSubmission =
		m_renderer.LastThreadedSubmissionSequence();
	const RenderResult finalizeResult = m_renderer.FinalizeEndedFrame(present);
	if (finalizeResult != RENDER_RESULT_OK)
	{
		if (requestedCapture && m_gameCaptureQueue.bindOwnerThread())
			m_gameCaptureQueue.cancelCurrent(finalizeResult);
		RecordGameFailure(finalizeResult, __FUNCTION__, __LINE__);
		return finalizeResult;
	}

	if (!requestedCapture)
		return RENDER_RESULT_OK;

	RenderResult completionResult = RENDER_RESULT_OK;
	bool wasPresented = present;
	if (m_renderer.IsThreaded())
	{
		// Capture readback is a deliberate CPU owner fence. Drain the final
		// packet, then poll through the aggregate so failed resource ranges and
		// the matching presentation outcome are published before callbacks run.
		const RenderResult drainResult = m_renderer.DrainThreaded();
		ThreadedRenderFrameCompletion completion;
		const NativeW3DSubmissionSequence submission =
			m_renderer.LastThreadedSubmissionSequence();
		const RenderResult pollResult = PollThreadedCompletions(submission,
			&completion);
		completionResult = FirstNativeThreadedFailure(drainResult, pollResult);
		if (submission == 0 || submission == previousSubmission ||
			completion.sequence != submission)
		{
			completionResult = FirstNativeThreadedFailure(completionResult,
				RENDER_RESULT_FAILED);
		}
		else if (completion.result != RENDER_RESULT_OK)
		{
			completionResult = FirstNativeThreadedFailure(completionResult,
				completion.result);
		}
		wasPresented = completion.result == RENDER_RESULT_OK &&
			completion.presented && completion.operational;
	}
	if (completionResult != RENDER_RESULT_OK || !wasPresented)
	{
		const RenderResult cancellation = completionResult != RENDER_RESULT_OK ?
			completionResult : RENDER_RESULT_FAILED;
		if (m_gameCaptureQueue.bindOwnerThread())
			m_gameCaptureQueue.cancelCurrent(cancellation);
		RecordGameFailure(cancellation, __FUNCTION__, __LINE__);
		return cancellation;
	}

	const RenderResult captureResult = CompleteGameBackBufferCaptures(
		captureInfo, captureRowPitch, captureFormat, capturePixels);
	if (captureResult != RENDER_RESULT_OK)
		RecordGameFailure(captureResult, __FUNCTION__, __LINE__);
	return captureResult;
}

rts::render::RenderResult NativeW3D2::FinishGameTextureRenderFrame()
{
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	using namespace rts::render;
	if (!m_renderer.IsFrameOpen())
		return RENDER_RESULT_INVALID_ARGUMENT;
	const NativeW3DSubmissionSequence previous = m_renderer.LastThreadedSubmissionSequence();
	const RenderResult sorted = FlushGameSortedTriangles();
	const RenderResult ended = FinishGameRenderFrame(false, false);
	RenderResult result = FirstNativeThreadedFailure(rigidBarrier,
		FirstNativeThreadedFailure(sorted, ended));
	if (m_renderer.IsThreaded())
	{
		rts::frame_timing::Scope ownerDrainTiming(
			rts::frame_timing::RendererTextureOwnerDrain);
		// Even a failed EndFrame seals once. Publish its exact owner outcome
		// before a hidden output can be consumed; SYNC remains nonblocking.
		const NativeW3DSubmissionSequence sequence = m_renderer.LastThreadedSubmissionSequence();
		const RenderResult drained = m_renderer.DrainThreaded();
		ThreadedRenderFrameCompletion completion;
		const RenderResult published = PollThreadedCompletions(sequence, &completion);
		result = FirstNativeThreadedFailure(result, drained);
		result = FirstNativeThreadedFailure(result, published);
		if (sequence == 0 || sequence == previous || completion.sequence != sequence)
			result = FirstNativeThreadedFailure(result, RENDER_RESULT_FAILED);
		else
		{
			result = FirstNativeThreadedFailure(result, completion.result);
			if (!completion.operational || completion.resourceFailure)
				result = FirstNativeThreadedFailure(result, RENDER_RESULT_FAILED);
		}
	}
	if (result != RENDER_RESULT_OK)
		RecordGameFailure(result, __FUNCTION__, __LINE__);
	return result;
}

rts::render::RenderResult NativeW3D2::AdvanceSortedPassIdentity()
{
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	using namespace rts::render;
	if (m_sortedPassIdentity == ~static_cast<NativeW3DSubmissionSequence>(0))
	{
		if (!m_nativeSortingRenderer.Empty())
			return RENDER_RESULT_FAILED;
		m_sortedPassIdentity = 1;
	}
	else
		++m_sortedPassIdentity;
	return RENDER_RESULT_OK;
}

rts::render::RenderResult NativeW3D2::RestoreSortedContext()
{
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	using namespace rts::render;
	RenderResult target = RENDER_RESULT_FAILED;
	RenderResult viewport = m_gameViewportValid ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
	try { target = m_renderer.SetRenderTargetsExternal(m_gameRenderTargetBinding); }
	catch (...) {}
	if (m_gameViewportValid)
	{
		try { viewport = m_renderer.SetViewportExternal(m_gameViewport); }
		catch (...) {}
	}
	const RenderResult result = FirstNativeThreadedFailure(target, viewport);
	m_sortedContextRestoreFailed = result != RENDER_RESULT_OK;
	return result;
}

rts::render::RenderResult NativeW3D2::ExecuteGameRenderCommand(
	const rts::render::GameRenderCommand &command)
{
	rts::frame_timing::SampledScope executeGameRenderCommandTiming(
		rts::frame_timing::RendererNativeExecuteCommandSampled64);
	using namespace rts::render;
	GameRenderCommandFailureScope failureCommandScope(&command);
	if ((command.type == GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE ||
		command.type == GAME_RENDER_COMMAND_ACQUIRE_COPIED_TEXTURE_CONTENT) &&
		command.output != 0 &&
		command.outputBytes == sizeof(NativeW3DGpuContentLease))
	{
		// A rejected public copy/acquire must not leave a previous successful
		// lease in a correctly-sized caller output, including owner/handle gates.
		*static_cast<NativeW3DGpuContentLease *>(command.output) =
			NativeW3DGpuContentLease();
	}
	if (!m_resources.IsOwnerThread())
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (command.type == GAME_RENDER_COMMAND_BEGIN_RENDER &&
		!m_renderer.IsFrameOpen() && m_rigidDrawBatch.Count() == 0)
		m_rigidDrawBatch.Abandon();
	RenderResult rigidResult = RENDER_RESULT_OK;
	if (!RigidCommandMayPrepareLogicalState(command.type) &&
		command.type != GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE)
	{
		rigidResult = FlushNativeGameRigidDraws(*this);
		if (rigidResult != RENDER_RESULT_OK &&
			command.type != GAME_RENDER_COMMAND_SET_RENDER_TARGET &&
			command.type != GAME_RENDER_COMMAND_END_RENDER &&
			command.type != GAME_RENDER_COMMAND_END_TEXTURE_RENDER_PASS &&
			command.type != GAME_RENDER_COMMAND_FLIP_RENDERER) return rigidResult;
	}
	// Completion publication is an owner-boundary operation. Service before the
	// operational gate so an async removal can recover the owned device instead
	// of being hidden by IsInitialized()/IsOperational() returning false.
	const RenderResult serviceResult = ServiceThreadedCompletions();
	if (serviceResult != RENDER_RESULT_OK &&
		!m_renderer.IsBackendOperational())
	{
		RecordGameFailure(serviceResult, __FUNCTION__, __LINE__);
		return serviceResult;
	}

	if (command.type == GAME_RENDER_COMMAND_INVALID ||
		!IsWellFormedGameHandle(command.resource0) ||
		!IsWellFormedGameHandle(command.resource1) || !IsOperational())
	{
		RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}

	if (command.type == GAME_RENDER_COMMAND_SET_DEVICE_BY_NAME ||
		command.type == GAME_RENDER_COMMAND_SET_DEVICE_BY_INDEX ||
		command.type == GAME_RENDER_COMMAND_SET_ANY_DEVICE ||
		command.type == GAME_RENDER_COMMAND_SET_NEXT_DEVICE ||
		command.type == GAME_RENDER_COMMAND_TOGGLE_WINDOWED)
	{
		// Device enumeration and adapter switching belong to the bootstrap
		// owner.  NativeW3D2 borrows or owns one already-selected device and
		// cannot truthfully fabricate an alternate device behind this command.
		RecordGameFailure(RENDER_RESULT_UNSUPPORTED, __FUNCTION__, __LINE__);
		return RENDER_RESULT_UNSUPPORTED;
	}

	const GpuHandle resource0 = ToGameGpuHandle(command.resource0);
	const GpuHandle resource1 = ToGameGpuHandle(command.resource1);
	// State preparation and checked target restoration remain admitted. Output
	// consumption cannot pass a failed deferred cohort or an unverified restore.
	if ((m_sortedFlushFailed || m_sortedContextRestoreFailed) &&
		(command.type == GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE ||
		 command.type == GAME_RENDER_COMMAND_ACQUIRE_COPIED_TEXTURE_CONTENT))
	{
		RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
		return RENDER_RESULT_FAILED;
	}

	rts::frame_timing::SampledScope nativeCommandBodyTiming(
		rts::frame_timing::RendererNativeCommandBodySampled64);
	switch (command.type)
	{
	case GAME_RENDER_COMMAND_SET_TEXTURE:
		if (command.value0 >= LEGACY_TEXTURE_STAGE_COUNT)
		{
			RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (resource0.isValid() && !m_resources.IsValid(resource0))
		{
			RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		m_gameTextures[command.value0] = resource0;
		if (!TrackLegacyTexturePresence(command.value0, resource0.isValid()))
		{
			RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_SET_MATERIAL:
		if (command.input == 0 || command.inputBytes !=
			sizeof(LegacyVertexMaterialState))
		{
			RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		{
			const LegacyVertexMaterialState &material =
				*static_cast<const LegacyVertexMaterialState *>(command.input);
			if ((material.textureStageResetMask &
					~((1U << LEGACY_TEXTURE_STAGE_COUNT) - 1U)) != 0U ||
				!IsValidGameMaterialSource(material.ambientMaterialSource) ||
				!IsValidGameMaterialSource(material.diffuseMaterialSource) ||
				!IsValidGameMaterialSource(material.emissiveMaterialSource) ||
				!IsFiniteGameColor(material.material.diffuse) ||
				!IsFiniteGameColor(material.material.ambient) ||
				!IsFiniteGameColor(material.material.specular) ||
				!IsFiniteGameColor(material.material.emissive) ||
				!IsFiniteGameFloat(material.material.specularPower))
			{
				RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			for (unsigned int stage = 0;
				stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
			{
				if (material.textureCoordinateIndex[stage] >=
					LEGACY_TEXTURE_STAGE_COUNT)
				{
					RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
					return RENDER_RESULT_INVALID_ARGUMENT;
				}
			}
			TrackValidatedLegacyVertexMaterial(material);
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_SET_LIGHT:
		if (command.input == 0 || command.inputBytes != sizeof(LegacyLightState))
		{
			RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		return SetGameLightState(command.value0,
			*static_cast<const LegacyLightState *>(command.input));

	case GAME_RENDER_COMMAND_SET_TRANSFORM:
		if (command.value0 >= LEGACY_TRANSFORM_COUNT || command.input == 0 ||
			command.inputBytes != sizeof(RenderMatrix4))
		{
			RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		{
			const RenderMatrix4 &transform =
				*static_cast<const RenderMatrix4 *>(command.input);
			for (unsigned int index = 0; index < 16; ++index)
			{
				if (!IsFiniteGameFloat(transform.values[index]))
				{
					RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
					return RENDER_RESULT_INVALID_ARGUMENT;
				}
			}
			if (!HasTrackedLegacyPipelineState())
				SeedTrackedLegacyPipelineState();
		}
		if (!TrackLegacyTransform(
				static_cast<LegacyTransformSlot>(command.value0),
				static_cast<const RenderMatrix4 *>(command.input)->values))
		{
			RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_GET_TRANSFORM:
		if (command.value0 >= LEGACY_TRANSFORM_COUNT || command.output == 0 ||
			command.outputBytes != sizeof(RenderMatrix4))
		{
			RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		{
			if (!GetTrackedLegacyTransform(
					static_cast<LegacyTransformSlot>(command.value0),
					static_cast<RenderMatrix4 *>(command.output)))
			{
				RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
				return RENDER_RESULT_FAILED;
			}
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_SET_PROJECTION_WITH_Z_BIAS:
		if (command.input == 0 || command.inputBytes != sizeof(RenderMatrix4) ||
			!IsFiniteGameFloat(command.float0) ||
			!IsFiniteGameFloat(command.float1) || command.float0 < 0.0f ||
			command.float1 < command.float0)
			goto invalid_command;
		{
			RenderMatrix4 projection =
				*static_cast<const RenderMatrix4 *>(command.input);
			for (unsigned int index = 0; index < 16; ++index)
			{
				if (!IsFiniteGameFloat(projection.values[index]))
					goto invalid_command;
			}
			int depthBias = 0;
			(void)GetTrackedLegacyDepthBias(&depthBias);
			if (!SupportsZBias() && command.float0 != command.float1)
			{
				const float depthRange = command.float1 - command.float0;
				if (depthRange == 0.0f || !IsFiniteGameFloat(depthRange))
					goto invalid_command;
				const float bias = static_cast<float>(
					depthBias) * (1.0f / 16.0f) /
					depthRange;
				if (!IsFiniteGameFloat(bias))
					goto invalid_command;
				projection.values[10] -= bias * projection.values[14];
				if (!IsFiniteGameFloat(projection.values[10]))
					goto invalid_command;
			}
			if (!TrackLegacyTransform(LEGACY_TRANSFORM_PROJECTION,
				projection.values))
				goto invalid_command;
			m_gameCameraProjection = projection;
			m_gameCameraNear = command.float0;
			m_gameCameraFar = command.float1;
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_SET_TEXTURE_FILTERS:
		if (command.value0 >= LEGACY_TEXTURE_STAGE_COUNT ||
			command.value1 > static_cast<unsigned int>(RENDER_TEXTURE_FILTER_ANISOTROPIC) ||
			command.value2 > static_cast<unsigned int>(RENDER_TEXTURE_FILTER_ANISOTROPIC) ||
			command.value3 > static_cast<unsigned int>(RENDER_TEXTURE_FILTER_ANISOTROPIC) ||
			command.value4 > static_cast<unsigned int>(RENDER_TEXTURE_ADDRESS_BORDER) ||
			command.value5 > static_cast<unsigned int>(RENDER_TEXTURE_ADDRESS_BORDER))
			goto invalid_command;
		{
			LegacyTextureStageState stage;
			if (GetTrackedLegacyTextureStageIfValid(command.value0, &stage))
			{
				stage.sampler.minification = static_cast<RenderTextureFilter>(command.value1);
				stage.sampler.magnification = static_cast<RenderTextureFilter>(command.value2);
				stage.sampler.mipmapping = static_cast<RenderTextureFilter>(command.value3);
				stage.sampler.addressU = static_cast<RenderTextureAddressMode>(command.value4);
			}
			else
			{
				// Each individual setter starts from defaults while invalid.
				// Only the last setter (address V) survives in the raw stage.
				LegacyPipelineState defaults;
				stage = defaults.textureStages[command.value0];
			}
			stage.sampler.addressV = static_cast<RenderTextureAddressMode>(command.value5);
			if (!TrackLegacyTextureStage(command.value0, stage))
				goto invalid_command;
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE:
		if (command.value0 >= LEGACY_TEXTURE_STAGE_COUNT || command.value1 >
			static_cast<unsigned int>(GAME_TEXTURE_STAGE_MAX_MIP_LEVEL))
		{
			RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		{
			LegacyTextureStageState stage;
			if (!GetTrackedLegacyTextureStageIfValid(command.value0, &stage))
			{
				LegacyPipelineState defaults;
				stage = defaults.textureStages[command.value0];
			}
			RenderTextureArgument argument;
			bool complement = false;
			bool alphaReplicate = false;
			switch (command.value1)
			{
			case GAME_TEXTURE_STAGE_COLOR_ARGUMENT0:
				if (!DecodeGameTextureArgument(command.value2, &argument,
					&complement, &alphaReplicate)) goto invalid_command;
				stage.colorArgument0 = argument;
				stage.colorArgument0Complement = complement;
				stage.colorArgument0AlphaReplicate = alphaReplicate;
				break;
			case GAME_TEXTURE_STAGE_COLOR_ARGUMENT1:
				if (!DecodeGameTextureArgument(command.value2, &argument,
					&complement, &alphaReplicate)) goto invalid_command;
				stage.colorArgument1 = argument;
				stage.colorArgument1Complement = complement;
				stage.colorArgument1AlphaReplicate = alphaReplicate;
				break;
			case GAME_TEXTURE_STAGE_COLOR_ARGUMENT2:
				if (!DecodeGameTextureArgument(command.value2, &argument,
					&complement, &alphaReplicate)) goto invalid_command;
				stage.colorArgument2 = argument;
				stage.colorArgument2Complement = complement;
				stage.colorArgument2AlphaReplicate = alphaReplicate;
				break;
			case GAME_TEXTURE_STAGE_ALPHA_ARGUMENT0:
				if (!DecodeGameTextureArgument(command.value2, &argument,
					&complement, &alphaReplicate)) goto invalid_command;
				stage.alphaArgument0 = argument;
				stage.alphaArgument0Complement = complement;
				stage.alphaArgument0AlphaReplicate = alphaReplicate;
				break;
			case GAME_TEXTURE_STAGE_ALPHA_ARGUMENT1:
				if (!DecodeGameTextureArgument(command.value2, &argument,
					&complement, &alphaReplicate)) goto invalid_command;
				stage.alphaArgument1 = argument;
				stage.alphaArgument1Complement = complement;
				stage.alphaArgument1AlphaReplicate = alphaReplicate;
				break;
			case GAME_TEXTURE_STAGE_ALPHA_ARGUMENT2:
				if (!DecodeGameTextureArgument(command.value2, &argument,
					&complement, &alphaReplicate)) goto invalid_command;
				stage.alphaArgument2 = argument;
				stage.alphaArgument2Complement = complement;
				stage.alphaArgument2AlphaReplicate = alphaReplicate;
				break;
			case GAME_TEXTURE_STAGE_COLOR_OPERATION:
				if (command.value2 > static_cast<unsigned int>(
					RENDER_TEXTURE_OP_LINEAR_INTERPOLATE)) goto invalid_command;
				stage.colorOperation = static_cast<RenderTextureOperation>(
					command.value2);
				break;
			case GAME_TEXTURE_STAGE_ALPHA_OPERATION:
				if (command.value2 > static_cast<unsigned int>(
					RENDER_TEXTURE_OP_LINEAR_INTERPOLATE)) goto invalid_command;
				stage.alphaOperation = static_cast<RenderTextureOperation>(
					command.value2);
				break;
			case GAME_TEXTURE_STAGE_ADDRESS_U:
			case GAME_TEXTURE_STAGE_ADDRESS_V:
			case GAME_TEXTURE_STAGE_ADDRESS_W:
				if (command.value2 > static_cast<unsigned int>(
					RENDER_TEXTURE_ADDRESS_BORDER)) goto invalid_command;
				if (command.value1 == GAME_TEXTURE_STAGE_ADDRESS_U)
					stage.sampler.addressU = static_cast<RenderTextureAddressMode>(
						command.value2);
				else if (command.value1 == GAME_TEXTURE_STAGE_ADDRESS_V)
					stage.sampler.addressV = static_cast<RenderTextureAddressMode>(
						command.value2);
				else
					stage.sampler.addressW = static_cast<RenderTextureAddressMode>(
						command.value2);
				break;
			case GAME_TEXTURE_STAGE_MAGNIFICATION_FILTER:
			case GAME_TEXTURE_STAGE_MINIFICATION_FILTER:
			case GAME_TEXTURE_STAGE_MIP_FILTER:
				if (command.value2 > static_cast<unsigned int>(
					RENDER_TEXTURE_FILTER_ANISOTROPIC)) goto invalid_command;
				if (command.value1 == GAME_TEXTURE_STAGE_MAGNIFICATION_FILTER)
					stage.sampler.magnification = static_cast<RenderTextureFilter>(
						command.value2);
				else if (command.value1 == GAME_TEXTURE_STAGE_MINIFICATION_FILTER)
					stage.sampler.minification = static_cast<RenderTextureFilter>(
						command.value2);
				else
					stage.sampler.mipmapping = static_cast<RenderTextureFilter>(
						command.value2);
				break;
			case GAME_TEXTURE_STAGE_COORDINATE_INDEX:
				if ((command.value2 & ~0x000300ffU) != 0U ||
					(command.value2 & 0xffU) >= LEGACY_TEXTURE_STAGE_COUNT)
					goto invalid_command;
				{
					const unsigned int coordinateMode = command.value2 &
						0x00030000U;
					stage.textureCoordinateIndex = command.value2 & 0xffU;
					stage.cameraSpaceNormal = coordinateMode ==
						GAME_TEXTURE_COORDINATE_CAMERA_NORMAL;
					stage.cameraSpacePosition = coordinateMode ==
						GAME_TEXTURE_COORDINATE_CAMERA_POSITION;
					stage.cameraSpaceReflectionVector = coordinateMode ==
						GAME_TEXTURE_COORDINATE_CAMERA_REFLECTION;
				}
				break;
			case GAME_TEXTURE_STAGE_TRANSFORM_FLAGS:
				if ((command.value2 & ~0x000001ffU) != 0U ||
					!IsLegacyProjectedTextureTransformValid(command.value2 & 0xffU,
						(command.value2 & GAME_TEXTURE_TRANSFORM_PROJECTED) != 0U))
					goto invalid_command;
				stage.textureTransformCount = command.value2 & 0xffU;
				stage.textureTransformEnable = stage.textureTransformCount != 0U;
				stage.projectedCoordinates = (command.value2 &
					GAME_TEXTURE_TRANSFORM_PROJECTED) != 0U;
				break;
			case GAME_TEXTURE_STAGE_MAX_ANISOTROPY:
				if (command.value2 == 0U)
					goto invalid_command;
				{
					GameTextureFilterCapabilities capabilities;
					if (GetTextureFilterCapabilities(&capabilities) !=
						RENDER_RESULT_OK || command.value2 >
						capabilities.maxAnisotropy)
					{
						RecordGameFailure(RENDER_RESULT_UNSUPPORTED, __FUNCTION__, __LINE__);
						return RENDER_RESULT_UNSUPPORTED;
					}
				}
				stage.sampler.maximumAnisotropy = command.value2;
				break;
			case GAME_TEXTURE_STAGE_MAX_MIP_LEVEL:
				if (command.value2 > static_cast<unsigned int>(
					GAME_TEXTURE_MAX_MIP_LEVEL_INDEX))
					goto invalid_command;
				stage.sampler.maximumMipLevel = command.value2;
				break;
			default:
				goto invalid_command;
			}
			if (!TrackLegacyTextureStage(command.value0, stage))
				goto invalid_command;
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_SET_TEXTURE_BUMP_ENVIRONMENT:
		if (command.value0 >= LEGACY_TEXTURE_STAGE_COUNT ||
			!IsFiniteGameFloat(command.float0) ||
			!IsFiniteGameFloat(command.float1) ||
			!IsFiniteGameFloat(command.float2) ||
			!IsFiniteGameFloat(command.float3))
		{
			RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		{
			LegacyTextureStageState stage;
			if (!GetTrackedLegacyTextureStage(command.value0, &stage))
				stage = LegacyTextureStageState();
			stage.bumpEnvironmentMatrix00 = command.float0;
			stage.bumpEnvironmentMatrix01 = command.float1;
			stage.bumpEnvironmentMatrix10 = command.float2;
			stage.bumpEnvironmentMatrix11 = command.float3;
			if (!TrackLegacyTextureStage(command.value0, stage))
				goto invalid_command;
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_SET_VERTEX_BUFFER:
		if (resource0.isValid() && command.value3 != 0U)
		{
			RecordGameFailure(RENDER_RESULT_UNSUPPORTED, __FUNCTION__, __LINE__);
			return RENDER_RESULT_UNSUPPORTED;
		}
		if (!resource0.isValid())
		{
			// A null handle with no input explicitly unbinds the immediate
			// stream.  With input, this is the sorted-stream form: copy the
			// selected source range while the caller owns the bytes, then use
			// that owner copy for the later sorted draw.  Do all validation and
			// allocation before replacing the previous binding.
			if (command.input != 0 || command.inputBytes != 0U)
			{
				size_t expectedBytes = 0;
				size_t expectedOffset = 0;
				RenderVertexLayout sortedLayout;
				if (command.input == 0 || command.inputBytes == 0U ||
					command.value1 == 0U || command.value3 == 0U ||
					command.value2 > 65535U || command.value3 > 65535U ||
					command.value3 > 65536U - command.value2 ||
					!CheckedGameSizeMultiply(static_cast<size_t>(command.value3),
						static_cast<size_t>(command.value1), &expectedBytes) ||
					!CheckedGameSizeMultiply(static_cast<size_t>(command.value2),
						static_cast<size_t>(command.value1), &expectedOffset) ||
					expectedOffset > static_cast<size_t>(UINT_MAX) ||
					command.value4 != static_cast<unsigned int>(expectedOffset) ||
					command.inputBytes != expectedBytes ||
					!DecodeLegacyFvfVertexLayout(command.value0, command.value1,
						&sortedLayout))
					goto invalid_command;
				try
				{
					CopySortedCommandBytes(m_gameSortedVertexBytes,
						command.input, expectedBytes);
				}
				catch (const std::bad_alloc &)
				{
					RecordGameFailure(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__);
					return RENDER_RESULT_OUT_OF_MEMORY;
				}
				catch (...)
				{
					RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
					return RENDER_RESULT_FAILED;
				}
				m_gameSortedVertexMinimum = command.value2;
				m_gameSortedVertexCount = command.value3;
				m_gameSortedVertexSourceOffset = command.value4;
				m_gameVertexBuffer = GpuHandle();
				m_gameVertexBound = false;
				m_gameVertexStride = command.value1;
				m_gameVertexOffset = 0;
				m_gameVertexStream = 0;
				m_gameVertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
				m_gameVertexLayout = sortedLayout;
				return RENDER_RESULT_OK;
			}
			m_gameVertexBuffer = GpuHandle();
			m_gameVertexBound = false;
			m_gameVertexStride = 0;
			m_gameVertexOffset = 0;
			m_gameVertexLayout = RenderVertexLayout();
			m_gameSortedVertexBytes.clear();
			m_gameSortedVertexMinimum = 0;
			m_gameSortedVertexCount = 0;
			m_gameSortedVertexSourceOffset = 0;
			return RENDER_RESULT_OK;
		}
		{
			if (command.input != 0 || command.inputBytes != 0U)
				goto invalid_command;
			NativeW3DBufferBinding binding;
			if (!m_resources.QueryBufferBinding(resource0, binding) ||
				(binding.binding & RENDER_BUFFER_VERTEX) == 0U)
				goto invalid_command;
			const unsigned int stride = command.value1 != 0U ? command.value1 :
				binding.stride;
			if (command.value0 == 0U || stride == 0U ||
				!DecodeLegacyFvfVertexLayout(command.value0, stride,
					&m_gameVertexLayout))
				goto invalid_command;
			m_gameVertexBuffer = resource0;
			m_gameVertexStride = stride;
			m_gameVertexOffset = command.value2;
			m_gameVertexStream = command.value3;
			m_gameVertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
			m_gameVertexBound = true;
			m_gameSortedVertexBytes.clear();
			m_gameSortedVertexMinimum = 0;
			m_gameSortedVertexCount = 0;
			m_gameSortedVertexSourceOffset = 0;
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_SET_INDEX_BUFFER:
		if (!resource0.isValid())
		{
			// As with the vertex command, a null handle plus input selects the
			// bounded CPU image used by deferred triangle sorting.  The image
			// retains absolute R16 source indices; the selected start/count are
			// retained separately for exact draw validation.
			if (command.input != 0 || command.inputBytes != 0U)
			{
				size_t expectedBytes = 0;
				if (command.input == 0 || command.inputBytes == 0U ||
					command.value0 != RENDER_FORMAT_R16_UINT ||
					command.value2 == 0U || command.value1 > 65535U ||
					command.value2 > 65535U ||
					command.value2 > 65536U - command.value1 ||
					!CheckedGameSizeMultiply(static_cast<size_t>(command.value2),
						sizeof(unsigned short), &expectedBytes) ||
					command.inputBytes != expectedBytes)
					goto invalid_command;
				try
				{
					CopySortedCommandBytes(m_gameSortedIndexBytes,
						command.input, expectedBytes);
				}
				catch (const std::bad_alloc &)
				{
					RecordGameFailure(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__);
					return RENDER_RESULT_OUT_OF_MEMORY;
				}
				catch (...)
				{
					RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
					return RENDER_RESULT_FAILED;
				}
				m_gameSortedIndexStart = command.value1;
				m_gameSortedIndexCount = command.value2;
				m_gameIndexBuffer = GpuHandle();
				m_gameIndexBound = false;
				m_gameIndexOffset = 0;
				m_gameIndexBaseVertex = command.signedValue0;
				m_gameIndexFormat = RENDER_FORMAT_R16_UINT;
				return RENDER_RESULT_OK;
			}
			m_gameIndexBuffer = GpuHandle();
			m_gameIndexBound = false;
			m_gameIndexOffset = 0;
			m_gameIndexBaseVertex = 0;
			m_gameSortedIndexBytes.clear();
			m_gameSortedIndexStart = 0;
			m_gameSortedIndexCount = 0;
			return RENDER_RESULT_OK;
		}
		if (command.input != 0 || command.inputBytes != 0U)
			goto invalid_command;
		if (command.value0 != RENDER_FORMAT_R16_UINT &&
			command.value0 != RENDER_FORMAT_R32_UINT)
			goto invalid_command;
		{
			NativeW3DBufferBinding binding;
			if (!m_resources.QueryBufferBinding(resource0, binding) ||
				(binding.binding & RENDER_BUFFER_INDEX) == 0U)
				goto invalid_command;
			const unsigned int alignment = command.value0 == RENDER_FORMAT_R16_UINT ?
				2U : 4U;
			if ((command.value1 % alignment) != 0U)
				goto invalid_command;
			m_gameIndexBuffer = resource0;
			m_gameIndexFormat = static_cast<RenderFormat>(command.value0);
			m_gameIndexOffset = command.value1;
			m_gameIndexBaseVertex = command.signedValue0;
			m_gameIndexBound = true;
			m_gameSortedIndexBytes.clear();
			m_gameSortedIndexStart = 0;
			m_gameSortedIndexCount = 0;
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_SET_INDEX_BUFFER_OFFSET:
		if (command.value0 > static_cast<unsigned int>(INT_MAX))
			goto invalid_command;
		m_gameIndexBaseVertex = static_cast<int>(command.value0);
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_APPLY_RENDER_STATE_CHANGES:
		{
			if (!HasTrackedLegacyPipelineState())
				SeedTrackedLegacyPipelineState();
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_INVALIDATE_RENDER_STATE_CACHE:
		// Native draws bind the complete logical state on every submission, so
		// invalidating the cache means reseeding the serialized defaults rather
		// than carrying a stale backend state into the next draw.
		SeedTrackedLegacyPipelineState();
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_SET_VERTEX_SHADER_CONSTANTS:
	case GAME_RENDER_COMMAND_SET_PIXEL_SHADER_CONSTANTS:
		{
			const unsigned int maximum = command.type ==
				GAME_RENDER_COMMAND_SET_VERTEX_SHADER_CONSTANTS ?
				LEGACY_VERTEX_CONSTANT_COUNT : LEGACY_PIXEL_CONSTANT_COUNT;
			size_t expectedBytes = 0;
			if (command.value1 == 0U || command.value0 >= maximum ||
				command.value1 > maximum - command.value0 || command.input == 0 ||
				!CheckedGameSizeMultiply(static_cast<size_t>(command.value1),
					sizeof(RenderFloat4), &expectedBytes) ||
				command.inputBytes != expectedBytes)
				goto invalid_command;
			if (!HasTrackedLegacyPipelineState())
				SeedTrackedLegacyPipelineState();
			const float *values = static_cast<const float *>(command.input);
			const bool tracked = command.type ==
				GAME_RENDER_COMMAND_SET_VERTEX_SHADER_CONSTANTS ?
				TrackLegacyVertexShaderConstants(command.value0, values,
					command.value1) : TrackLegacyPixelShaderConstants(command.value0,
					values, command.value1);
			if (!tracked)
				goto invalid_command;
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_DRAW_SHADOW_VOLUME:
	case GAME_RENDER_COMMAND_DRAW_TRIANGLES:
	case GAME_RENDER_COMMAND_DRAW_STRIP:
		if (command.type == GAME_RENDER_COMMAND_DRAW_SHADOW_VOLUME)
		{
			// Revalidate both handles after completion service, including any
			// intervening device recovery. The shared draw validates byte ranges.
			NativeW3DBufferBinding index, vertex;
#if !defined(_WIN64)
			RenderVertexLayout layout;
#endif
			if (command.input == 0 ||
				command.inputBytes != sizeof(RenderMatrix4) ||
				command.signedValue0 < 0 || command.signedValue0 > USHRT_MAX ||
				command.value0 > USHRT_MAX || command.value2 != 0 ||
				command.value1 == 0 || command.value1 > USHRT_MAX ||
				command.value3 == 0 || command.value3 > USHRT_MAX ||
				!m_resources.QueryBufferBinding(resource1, index) ||
				(index.binding & RENDER_BUFFER_INDEX) == 0U ||
				index.stride != sizeof(unsigned short) ||
				!m_resources.QueryBufferBinding(resource0, vertex) ||
				(vertex.binding & RENDER_BUFFER_VERTEX) == 0U ||
				vertex.stride != 3U * sizeof(float))
				goto invalid_command;
#if defined(_WIN64)
			// Only the CPU declaration is invariant. Stale handles and malformed
			// layouts reject the entire command before any retained state changes.
			static const RenderVertexLayout layout = []() {
				RenderVertexLayout decoded;
				if (!DecodeLegacyFvfVertexLayout(GAME_VERTEX_XYZ, 3U * sizeof(float), &decoded))
					return RenderVertexLayout();
				return decoded;
			}();
			if (layout.stride != vertex.stride)
#else
			if (!DecodeLegacyFvfVertexLayout(GAME_VERTEX_XYZ, vertex.stride, &layout))
#endif
				goto invalid_command;
			const RenderMatrix4 &world = *static_cast<const RenderMatrix4 *>(command.input);
			for (unsigned int i = 0; i < 16; ++i)
				if (!IsFiniteGameFloat(world.values[i]))
					goto invalid_command;

			// Completion publication can fail content without retiring the slot.
			// The ordinary index setter already acquired its handle before service
			// and binds a live slot independently of its content, then sets world.
			m_gameIndexBuffer = resource1;
			m_gameIndexFormat = RENDER_FORMAT_R16_UINT;
			m_gameIndexOffset = 0;
			m_gameIndexBaseVertex = command.signedValue0;
			m_gameIndexBound = true;
			m_gameSortedIndexBytes.clear();
			m_gameSortedIndexStart = 0;
			m_gameSortedIndexCount = 0;
			if (!HasTrackedLegacyPipelineState())
				SeedTrackedLegacyPipelineState();
			if (!TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values))
				goto invalid_command;
			if (vertex.authorityFailure)
			{
				// The later vertex acquisition would fail. Keep its prior binding
				// and run the ordinary shader barrier after latching that failure.
				RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
				NativeW3D2::SetGameVertexShader(GAME_VERTEX_XYZ);
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			m_gameVertexBuffer = resource0;
			m_gameVertexStride = vertex.stride;
			m_gameVertexOffset = 0;
			m_gameVertexStream = 0;
			m_gameVertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
			m_gameVertexLayout = layout;
			m_gameVertexBound = true;
			m_gameSortedVertexBytes.clear();
			m_gameSortedVertexMinimum = 0;
			m_gameSortedVertexCount = 0;
			m_gameSortedVertexSourceOffset = 0;

			// Preserve SetGameVertexShader's rigid barrier at this exact point.
			const RenderResult barrier = FlushNativeGameRigidDraws(*this);
			if (barrier != RENDER_RESULT_OK)
				return barrier;
			if (!IsOperational() || !m_resources.IsOwnerThread())
			{
				RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			TrackLegacyVertexProgram(RENDER_LEGACY_VERTEX_FIXED_FUNCTION);
			if (index.authorityFailure)
			{
				// Keep the setters, but never submit a draw with failed index data.
				RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
		}
		if (!m_gameVertexBound || !m_gameIndexBound ||
			command.value3 == 0U)
		{
			// Paired CPU sorting buffers are retained bindings. Procedural
			// triangle passes draw them immediately, not via the sorting queue.
			if (command.type == GAME_RENDER_COMMAND_DRAW_TRIANGLES &&
				command.value3 != 0U &&
				!m_gameVertexBound && !m_gameIndexBound &&
				!m_gameSortedVertexBytes.empty() && !m_gameSortedIndexBytes.empty())
				goto draw_cpu_sorting_buffers;
			goto invalid_command;
		}
		{
			unsigned int indexCount = 0U;
			if (command.type != GAME_RENDER_COMMAND_DRAW_STRIP)
			{
				size_t indexCountSize = 0;
				if (!CheckedGameSizeMultiply(static_cast<size_t>(command.value1),
					3U, &indexCountSize) || indexCountSize > UINT_MAX)
					goto invalid_command;
				indexCount = static_cast<unsigned int>(indexCountSize);
			}
			else
			{
				// The facade follows DrawIndexedPrimitive's primitive-count
				// contract: a strip consumes primitiveCount + 2 indices.
				if (command.value1 == 0U || command.value1 > UINT_MAX - 2U)
					goto invalid_command;
				indexCount = command.value1 + 2U;
			}
			if (indexCount == 0U)
				goto invalid_command;
			const auto submit = [&](const LegacyLogicalState &state) -> RenderResult
			{
				NativeDrawPacket packet;
				packet.vertexBuffer = m_gameVertexBuffer;
				packet.indexBuffer = m_gameIndexBuffer;
				packet.vertexStride = m_gameVertexStride;
				packet.vertexOffset = m_gameVertexOffset;
				packet.indexOffset = m_gameIndexOffset;
				packet.indexFormat = m_gameIndexFormat;
				packet.vertexFormat = m_gameVertexFormat;
				packet.vertexLayout = m_gameVertexLayout;
				packet.topology = command.type != GAME_RENDER_COMMAND_DRAW_STRIP ?
					RENDER_PRIMITIVE_TRIANGLE_LIST : RENDER_PRIMITIVE_TRIANGLE_STRIP;
				packet.texturePresenceMask = state.texturePresenceMask;
				packet.vertexCount = command.value3;
				packet.startVertex = command.value2;
				packet.indexCount = indexCount;
				packet.startIndex = command.value0;
				packet.minimumVertexIndex = command.value2;
				packet.baseVertex = m_gameIndexBaseVertex;
				packet.indexed = true;
				for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
					++stage)
					packet.textures[stage] = m_gameTextures[stage];
				NativeRigidDrawSink rigidSink(*this);
				const GameRigidCaptureResult capture = m_rigidDrawBatch.Capture(
					rigidSink, packet, state, m_rigidContextEpoch, m_rigidGeometry,
					m_rigidCategory, m_rigidHintEnabled &&
					m_renderer.SupportsRigidInstancing() && !m_sortedReplayActive &&
					!m_sortedFlushFailed && !m_sortedContextRestoreFailed);
				return capture == GAME_RIGID_PENDING_OWNED ?
					RENDER_RESULT_OK : capture == GAME_RIGID_FAILED ?
					m_rigidDrawBatch.Failure() : SubmitGamePacket(state, packet);
			};
			RenderResult result;
#ifdef _WIN64
			LegacyShadowSnapshot snapshot;
			const LegacyLogicalState *shadow = command.type == GAME_RENDER_COMMAND_DRAW_SHADOW_VOLUME ?
				snapshot.TryAcquire() : 0;
			if (shadow)
				result = submit(*shadow);
			else
#endif
			{
				bool stateValid = false;
				const LegacyLogicalState state = CaptureTrackedLegacyLogicalState(stateValid);
				if (!stateValid)
					goto invalid_command;
				result = submit(state);
			}
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}

	case GAME_RENDER_COMMAND_DRAW_SORTED_TRIANGLES:
	draw_cpu_sorting_buffers:
		if (m_gameSortedVertexBytes.empty() || m_gameSortedIndexBytes.empty() ||
			command.value1 == 0U || command.value2 > 65535U ||
			command.value3 == 0U || command.value3 > 65535U ||
			command.value2 > 65536U - command.value3 ||
			m_gameSortedVertexMinimum > 65535U ||
			m_gameSortedVertexCount == 0U ||
			m_gameSortedVertexMinimum >
				65536U - m_gameSortedVertexCount ||
			m_gameVertexStride == 0U)
			goto invalid_command;
		{
			size_t indexCountSize = 0;
			size_t vertexByteOffset = 0;
			size_t requestedSourceOffset = 0;
			size_t boundSourceOffset = 0;
			unsigned int relativeIndexStart = 0;
			const long long physicalVertexStart =
				static_cast<long long>(command.value2) + m_gameIndexBaseVertex;
			if (physicalVertexStart < m_gameSortedVertexMinimum ||
				physicalVertexStart > UINT_MAX)
				goto invalid_command;
			const unsigned int relativeVertexStart =
				static_cast<unsigned int>(physicalVertexStart) - m_gameSortedVertexMinimum;
			if (relativeVertexStart > m_gameSortedVertexCount ||
				command.value3 > m_gameSortedVertexCount - relativeVertexStart)
				goto invalid_command;
			if (!CheckedGameSizeMultiply(static_cast<size_t>(command.value1),
				3U, &indexCountSize) || indexCountSize == 0U ||
				indexCountSize > 65535U || indexCountSize >
				m_gameSortedIndexCount || command.value0 <
				m_gameSortedIndexStart)
				goto invalid_command;
			relativeIndexStart = command.value0 - m_gameSortedIndexStart;
			if (relativeIndexStart > m_gameSortedIndexCount ||
				indexCountSize > m_gameSortedIndexCount - relativeIndexStart ||
				!CheckedGameSizeMultiply(static_cast<size_t>(relativeVertexStart),
					static_cast<size_t>(m_gameVertexStride), &vertexByteOffset) ||
				!CheckedGameSizeMultiply(static_cast<size_t>(physicalVertexStart),
					static_cast<size_t>(m_gameVertexStride),
					&requestedSourceOffset) ||
				!CheckedGameSizeMultiply(static_cast<size_t>(
					m_gameSortedVertexMinimum), static_cast<size_t>(
					m_gameVertexStride), &boundSourceOffset) ||
				boundSourceOffset != static_cast<size_t>(
					m_gameSortedVertexSourceOffset) ||
				requestedSourceOffset < boundSourceOffset ||
				requestedSourceOffset - boundSourceOffset != vertexByteOffset ||
				vertexByteOffset > m_gameSortedVertexBytes.size() ||
				static_cast<size_t>(command.value3) >
					(m_gameSortedVertexBytes.size() - vertexByteOffset) /
					static_cast<size_t>(m_gameVertexStride) ||
				m_gameSortedIndexBytes.size() != static_cast<size_t>(
					m_gameSortedIndexCount) * sizeof(unsigned short) ||
				m_gameSortedVertexBytes.size() != static_cast<size_t>(
					m_gameSortedVertexCount) * m_gameVertexStride)
				goto invalid_command;
			bool stateValid = false;
			const LegacyLogicalState state = CaptureTrackedLegacyLogicalState(stateValid);
			if (!stateValid)
				goto invalid_command;
			NativeDrawPacket packet;
			packet.vertexBuffer = GpuHandle();
			packet.indexBuffer = GpuHandle();
			packet.vertexStride = m_gameVertexStride;
			packet.vertexOffset = 0;
			packet.indexOffset = 0;
			packet.indexFormat = RENDER_FORMAT_R16_UINT;
			packet.vertexFormat = m_gameVertexFormat;
			packet.vertexLayout = m_gameVertexLayout;
			packet.topology = RENDER_PRIMITIVE_TRIANGLE_LIST;
			packet.texturePresenceMask = state.texturePresenceMask;
			packet.vertexCount = command.value3;
			packet.startVertex = 0;
			packet.indexCount = static_cast<unsigned int>(indexCountSize);
			packet.startIndex = command.value0;
			packet.minimumVertexIndex = command.value2;
			packet.baseVertex = 0;
			packet.indexed = true;
			for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
				++stage)
				packet.textures[stage] = m_gameTextures[stage];
			if (command.type == GAME_RENDER_COMMAND_DRAW_TRIANGLES)
			{
				std::vector<unsigned short> rebasedIndices;
				try
				{
					rebasedIndices.resize(indexCountSize);
				}
				catch (const std::bad_alloc &)
				{
					RecordGameFailure(RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__);
					return RENDER_RESULT_OUT_OF_MEMORY;
				}
				const unsigned char *sourceIndices = m_gameSortedIndexBytes.data() +
					static_cast<size_t>(relativeIndexStart) * sizeof(unsigned short);
				for (size_t index = 0; index < indexCountSize; ++index)
				{
					unsigned short sourceIndex = 0;
					memcpy(&sourceIndex, sourceIndices + index * sizeof(sourceIndex),
						sizeof(sourceIndex));
					if (sourceIndex < command.value2 ||
						static_cast<unsigned int>(sourceIndex) - command.value2 >= command.value3)
						goto invalid_command;
					rebasedIndices[index] = static_cast<unsigned short>(
						static_cast<unsigned int>(sourceIndex) - command.value2);
				}
				packet.startIndex = 0;
				packet.minimumVertexIndex = 0;
				const NativeSortedDraw draw(state, packet);
				unsigned int submittedDraws = 0;
				const RenderResult result = SubmitNativeSortedBatch(&draw, 1,
					m_gameSortedVertexBytes.data() + vertexByteOffset,
					static_cast<size_t>(command.value3) * m_gameVertexStride,
					rebasedIndices.data(), indexCountSize * sizeof(unsigned short),
					&submittedDraws);
				if (result != RENDER_RESULT_OK)
					RecordGameFailure(result, __FUNCTION__, __LINE__);
				return result;
			}
			const RenderResult result = QueueGameSortedTriangles(state, packet,
				m_gameSortedVertexBytes.data() + vertexByteOffset,
				static_cast<size_t>(command.value3) * m_gameVertexStride,
				m_gameSortedIndexBytes.data() + static_cast<size_t>(
					relativeIndexStart) * sizeof(unsigned short),
				indexCountSize * sizeof(unsigned short),
				command.boundingSphere);
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}

	case GAME_RENDER_COMMAND_DRAW_SORTED_INDEXED_TRIANGLES_UP:
		if (command.input == 0 || command.inputBytes !=
			sizeof(GameSortedIndexedTrianglesUPData) || command.value0 == 0U ||
			command.value0 > UINT_MAX / 3U || command.value1 == 0U ||
			command.value1 > 65535U || command.value2 == 0U ||
			command.value3 == 0U || command.value4 > 1U)
			goto invalid_command;
		{
			GameSortedIndexedTrianglesUPData data;
			memcpy(&data, command.input, sizeof(data));
			size_t vertexBytes = 0;
			size_t indexCount = 0;
			size_t indexBytes = 0;
			if (data.vertices == 0 || data.indices == 0 ||
				!CheckedGameSizeMultiply(command.value1, command.value2,
					&vertexBytes) ||
				!CheckedGameSizeMultiply(command.value0, 3U, &indexCount) ||
				!CheckedGameSizeMultiply(indexCount, sizeof(unsigned short),
					&indexBytes) || data.vertexBytes != vertexBytes ||
				data.indexBytes != indexBytes)
				goto invalid_command;
			RenderVertexLayout layout;
			if (!DecodeLegacyFvfVertexLayout(command.value3, command.value2,
				&layout) || layout.preTransformed)
				goto invalid_command;
			const unsigned char *sourceIndices =
				reinterpret_cast<const unsigned char *>(data.indices);
			for (size_t index = 0; index < indexCount; ++index)
			{
				unsigned short vertexIndex = 0;
				memcpy(&vertexIndex, sourceIndices + index * sizeof(vertexIndex),
					sizeof(vertexIndex));
				if (vertexIndex >= command.value1)
					goto invalid_command;
			}
			bool stateValid = false;
			LegacyLogicalState state = CaptureTrackedLegacyLogicalState(stateValid);
			if (!stateValid)
				goto invalid_command;
			if (command.value4 == 1U)
			{
				// Owner completion processing can invalidate a prepared draw.
				// Never combine vertices packed with one view and another camera.
				const RenderMatrix4 identity;
				if (HasLegacyStatePublicationFailure() ||
					memcmp(state.constants.world.values, identity.values, sizeof(identity.values)) ||
					memcmp(state.constants.view.values, data.billboardView.values,
						sizeof(data.billboardView.values)))
					goto invalid_command;
				for (unsigned int i = 0; i < 16; ++i)
					if (!IsFiniteGameFloat(data.billboardView.values[i]))
						goto invalid_command;
				state.constants.view = identity;
			}
			NativeDrawPacket packet;
			packet.vertexStride = command.value2;
			packet.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
			packet.vertexLayout = layout;
			packet.topology = RENDER_PRIMITIVE_TRIANGLE_LIST;
			packet.indexFormat = RENDER_FORMAT_R16_UINT;
			packet.texturePresenceMask = state.texturePresenceMask;
			packet.vertexCount = command.value1;
			packet.indexCount = static_cast<unsigned int>(indexCount);
			packet.indexed = true;
			for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
				++stage)
				packet.textures[stage] = m_gameTextures[stage];
			const RenderResult result = QueueGameSortedTriangles(state, packet,
				data.vertices, vertexBytes, data.indices, indexBytes, 0);
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}

	case GAME_RENDER_COMMAND_DRAW_PRIMITIVE_UP:
		if (command.input == 0 || command.inputBytes == 0U ||
			command.value2 == 0U || !IsValidGameTopology(command.value0) ||
			command.value0 == GAME_PRIMITIVE_POINT_LIST || command.value3 == 0U)
			goto invalid_command;
		{
			unsigned int vertexCount = 0;
			switch (command.value0)
			{
			case GAME_PRIMITIVE_TRIANGLE_LIST:
				if (command.value1 > UINT_MAX / 3U) goto invalid_command;
				vertexCount = command.value1 * 3U; break;
			case GAME_PRIMITIVE_TRIANGLE_STRIP:
				if (command.value1 > UINT_MAX - 2U) goto invalid_command;
				vertexCount = command.value1 + 2U; break;
			case GAME_PRIMITIVE_LINE_LIST:
				if (command.value1 > UINT_MAX / 2U) goto invalid_command;
				vertexCount = command.value1 * 2U; break;
			case GAME_PRIMITIVE_LINE_STRIP:
				if (command.value1 > UINT_MAX - 1U) goto invalid_command;
				vertexCount = command.value1 + 1U; break;
			default: goto invalid_command;
			}
			size_t expectedBytes = 0;
			if (vertexCount == 0U || !CheckedGameSizeMultiply(
				static_cast<size_t>(vertexCount), command.value2,
				&expectedBytes) || command.inputBytes != expectedBytes)
				goto invalid_command;
			RenderVertexLayout layout;
			if (!DecodeLegacyFvfVertexLayout(command.value3, command.value2,
				&layout))
				goto invalid_command;
			bool stateValid = false;
			const LegacyLogicalState state = CaptureTrackedLegacyLogicalState(stateValid);
			if (!stateValid)
				goto invalid_command;
			BufferDescriptor descriptor;
			descriptor.byteCount = expectedBytes;
			descriptor.stride = command.value2;
			descriptor.binding = RENDER_BUFFER_VERTEX;
			descriptor.usage = RENDER_USAGE_DYNAMIC;
			RenderResult result = UploadTransientBuffer(descriptor, command.input,
				expectedBytes, &m_primitiveUpVertexBuffer,
				&m_primitiveUpVertexDescriptor);
			if (result != RENDER_RESULT_OK)
				return result;
			NativeDrawPacket packet;
			packet.vertexBuffer = m_primitiveUpVertexBuffer;
			packet.vertexStride = command.value2;
			packet.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
			packet.vertexLayout = layout;
			packet.topology = static_cast<RenderPrimitiveTopology>(command.value0);
			packet.texturePresenceMask = state.texturePresenceMask;
			packet.vertexCount = vertexCount;
			for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
				++stage)
				packet.textures[stage] = m_gameTextures[stage];
			result = SubmitGamePacket(state, packet);
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}

	case GAME_RENDER_COMMAND_SET_RENDER_TARGET:
		if (command.input == 0 || command.inputBytes !=
			sizeof(RenderTargetBinding))
			goto invalid_command;
		{
			const RenderTargetBinding &requestedBinding =
				*static_cast<const RenderTargetBinding *>(command.input);
			const RenderResult validationResult =
				ValidateGameRenderTargetBinding(requestedBinding, 0);
			if (validationResult != RENDER_RESULT_OK)
			{
				RecordGameFailure(validationResult, __FUNCTION__, __LINE__);
				return FirstNativeThreadedFailure(rigidResult, validationResult);
			}
			// A failed rigid prefix is consumed. Leave its sorted passes and
			// their target pins for the next Begin, before the clear.
			RenderResult pendingResult = rigidResult;
			if (pendingResult == RENDER_RESULT_OK && m_renderer.IsFrameOpen() &&
				!m_nativeSortingRenderer.Empty())
				pendingResult = FlushGameSortedTriangles();
			// Restoration must still run after failure. A new custom output may
			// not overwrite an unfinished pass, but default restoration is repair.
			const bool defaultTarget = requestedBinding.useBackBufferColor &&
				requestedBinding.useBackBufferDepth;
			if (pendingResult != RENDER_RESULT_OK && !defaultTarget)
				return pendingResult;
			if (m_renderer.IsFrameOpen())
			{
				const RenderResult result =
					m_renderer.SetRenderTargetsExternal(requestedBinding);
				if (result != RENDER_RESULT_OK)
				{
					if (defaultTarget && m_activeRenderTargetKind == GAME_RENDER_TARGET_TEXTURE)
						m_restoreDefaultOnFrameClose = true;
					RecordGameFailure(result, __FUNCTION__, __LINE__);
					return FirstNativeThreadedFailure(pendingResult, result);
				}
			}
			// Update the logical state only after descriptor validation and, when a
			// frame is open, after the backend transition succeeded. A successful
			// explicit selection supersedes any deferred default restoration.
			m_restoreDefaultOnFrameClose = false;
			m_gameRenderTargetBinding = requestedBinding;
			m_activeRenderTargetKind = defaultTarget ?
				GAME_RENDER_TARGET_BACK_BUFFER : GAME_RENDER_TARGET_TEXTURE;
			m_sortedContextRestoreFailed = false;
			// Repair does not open another pass in a cancelled frame. End
			// owns the rigid failure latch and Begin advances the identity.
			if (rigidResult != RENDER_RESULT_OK)
				return rigidResult;
			const RenderResult identityResult = AdvanceSortedPassIdentity();
			if (identityResult != RENDER_RESULT_OK)
				RecordGameFailure(identityResult, __FUNCTION__, __LINE__);
			return FirstNativeThreadedFailure(pendingResult, identityResult);
		}

	case GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE:
	case GAME_RENDER_COMMAND_ACQUIRE_COPIED_TEXTURE_CONTENT:
		if (!resource0.isValid() || !m_resources.IsValid(resource0))
			goto invalid_command;
		{
			NativeW3DGpuContentLease localLease;
			NativeW3DGpuContentLease *lease = &localLease;
			if (command.output != 0)
			{
				if (command.outputBytes != sizeof(NativeW3DGpuContentLease))
					goto invalid_command;
				lease = static_cast<NativeW3DGpuContentLease *>(command.output);
			}
			RenderResult result = RENDER_RESULT_OK;
			if (command.type == GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE)
			{
				*lease = NativeW3DGpuContentLease();
				if (!m_renderer.IsFrameOpen())
					result = RENDER_RESULT_INVALID_ARGUMENT;
				else
				{
					NativeW3DTextureDescription destination;
					RenderBackBufferInfo source;
					GpuHandle sourceResource;
					result = m_resources.DescribeTexture(resource0, &destination);
					if (result == RENDER_RESULT_OK)
						result = GetGameActiveColorTargetInfo(&source, &sourceResource);
					if (result == RENDER_RESULT_OK)
					{
						// Validate the selected logical layer before backend/queue entry.
						// These rejections cannot have mutated resource content; accepted
						// copy, fence, or texture-rebind failures remain fail-closed below.
						if ((sourceResource.isValid() && sourceResource == resource0) ||
							source.width == 0 || source.height == 0 || source.multisampleCount == 0)
							result = RENDER_RESULT_INVALID_ARGUMENT;
						else if (source.format != destination.descriptor.format ||
							source.width > destination.descriptor.width ||
							source.height > destination.descriptor.height ||
							(source.multisampleCount > 1 &&
							 (source.width != destination.descriptor.width ||
							  source.height != destination.descriptor.height)))
							result = RENDER_RESULT_UNSUPPORTED;
					}
					if (result == RENDER_RESULT_OK)
						result = m_resources.ValidateTextureCopy(resource0);
					if (result == RENDER_RESULT_OK)
						result = FlushGameTextureDraws();
					if (result == RENDER_RESULT_OK)
					{
						rts::frame_timing::Scope copyPublicationTiming(
							rts::frame_timing::RendererTextureCopyPublication);
						result = m_resources.CopyActiveColorTargetToTexture(resource0, lease);
					}
				}
			}
			else
				result = m_resources.AcquireGpuContentLease(resource0, lease);
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}

	case GAME_RENDER_COMMAND_BEGIN_RENDER:
		if (command.value0 & ~(RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH |
			RENDER_CLEAR_STENCIL) || !IsFiniteGameFloat(command.float0) ||
			!IsFiniteGameFloat(command.float1) || !IsFiniteGameFloat(command.float2) ||
			!IsFiniteGameFloat(command.float3) || !IsValidGameClearDepth(command.float4))
			goto invalid_command;
		{
			const RenderResult result = m_renderer.BeginFrame();
			if (result != RENDER_RESULT_OK)
			{
				RecordGameFailure(result, __FUNCTION__, __LINE__);
				return result;
			}
			// Retry an acknowledged cohort before clear. A rigid failure blocked
			// the entire frame, so drain all active cohorts even on repeated retry.
			// Both modes skip admissions still awaiting a matching Begin below.
			if (m_sortedFlushFailed || m_sortedBlockedByRigidFailure)
			{
				sorted_diag::Scope sortedFailureScope;
				const RenderResult retryResult = m_nativeSortingRenderer.Flush(*this,
					!m_sortedBlockedByRigidFailure);
				if (retryResult != RENDER_RESULT_OK)
				{
					m_sortedFlushFailed = true;
					RecordGameFailure(retryResult, __FUNCTION__, __LINE__);
					(void)m_renderer.EndFrame(false);
					return retryResult;
				}
				m_sortedFlushFailed = m_sortedBlockedByRigidFailure = false;
			}
			// D3D11 beginFrame restores the swap-chain attachments. Reapply the last
			// validated logical binding before any clear so a pre-frame target request
			// becomes the actual output for this frame. This is an owner-local backend
			// operation; it must not publish another facade/texture authority epoch.
			const RenderResult targetResult = m_renderer.SetRenderTargetsExternal(
				m_gameRenderTargetBinding);
			if (targetResult != RENDER_RESULT_OK)
			{
				m_renderer.RecordFrameFailure(targetResult);
				// EndFrame closes and seals a failed threaded recording. Do not
				// finalize a second time here; that would enqueue an empty packet
				// and replace the target failure with INVALID_ARGUMENT.
				const RenderResult endResult = m_renderer.EndFrame(false);
				if (endResult != RENDER_RESULT_OK)
					RecordGameFailure(endResult, __FUNCTION__, __LINE__);
				RecordGameFailure(targetResult, __FUNCTION__, __LINE__);
				return targetResult;
			}
			const RenderResult viewportResult = m_gameViewportValid ?
				m_renderer.SetViewport(m_gameViewport) : RENDER_RESULT_OK;
			if (viewportResult != RENDER_RESULT_OK)
			{
				m_sortedContextRestoreFailed = true;
				RecordGameFailure(viewportResult, __FUNCTION__, __LINE__);
				(void)m_renderer.EndFrame(false);
				return viewportResult;
			}
			m_sortedContextRestoreFailed = false;
			const RenderResult identityResult = AdvanceSortedPassIdentity();
			if (identityResult != RENDER_RESULT_OK)
			{
				RecordGameFailure(identityResult, __FUNCTION__, __LINE__);
				(void)m_renderer.EndFrame(false);
				return identityResult;
			}
			if (command.value0 != 0U)
			{
				const RenderResult clearResult = m_renderer.ClearExternal(command.value0,
					RenderFloat4(command.float0, command.float1, command.float2,
						command.float3), command.float4, command.value1);
				if (clearResult != RENDER_RESULT_OK)
				{
					m_renderer.RecordFrameFailure(clearResult);
					// EndFrame closes and seals a failed threaded recording. Do not
					// finalize a second time here; that would enqueue an empty packet
					// and replace the clear failure with INVALID_ARGUMENT.
					const RenderResult endResult = m_renderer.EndFrame(false);
					if (endResult != RENDER_RESULT_OK)
						RecordGameFailure(endResult, __FUNCTION__, __LINE__);
					RecordGameFailure(clearResult, __FUNCTION__, __LINE__);
					return clearResult;
				}
			}
			// Pre-frame bytes must not be replayed into a different hidden pass,
			// or before this clear erases them. Commit activation only after every
			// Begin admission step succeeds; captured state/viewport stay immutable.
			m_nativeSortingRenderer.ActivateMatchingPass(m_gameRenderTargetBinding,
				m_sortedPassIdentity);
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_CLEAR_RENDER_TARGETS:
		if ((command.value0 & ~(RENDER_CLEAR_COLOR | RENDER_CLEAR_DEPTH |
			RENDER_CLEAR_STENCIL)) != 0U || !IsFiniteGameFloat(command.float0) ||
			!IsFiniteGameFloat(command.float1) || !IsFiniteGameFloat(command.float2) ||
			!IsFiniteGameFloat(command.float3) || !IsValidGameClearDepth(command.float4))
			goto invalid_command;
		{
			if (!m_nativeSortingRenderer.Empty())
			{
				const RenderResult pendingResult = FlushGameSortedTriangles();
				if (pendingResult != RENDER_RESULT_OK)
					return pendingResult;
			}
			if (m_sortedContextRestoreFailed)
			{
				RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
				return RENDER_RESULT_FAILED;
			}
			const RenderResult identityResult = AdvanceSortedPassIdentity();
			if (identityResult != RENDER_RESULT_OK)
			{
				RecordGameFailure(identityResult, __FUNCTION__, __LINE__);
				return identityResult;
			}
			const RenderResult result = m_renderer.ClearExternal(command.value0,
				RenderFloat4(command.float0, command.float1, command.float2,
					command.float3), command.float4, command.value1);
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}

	case GAME_RENDER_COMMAND_SET_LIGHT_ENVIRONMENT:
	case GAME_RENDER_COMMAND_SET_AMBIENT_COLOR:
		if (command.type == GAME_RENDER_COMMAND_SET_LIGHT_ENVIRONMENT &&
			(command.input == 0 || command.inputBytes !=
				sizeof(LegacyLightState) * LEGACY_LIGHT_COUNT))
			goto invalid_command;
		if (!IsFiniteGameFloat(command.float0) ||
			!IsFiniteGameFloat(command.float1) || !IsFiniteGameFloat(command.float2) ||
			!IsFiniteGameFloat(command.float3))
			goto invalid_command;
		TrackLegacyGlobalAmbient(RenderFloat4(command.float0, command.float1,
			command.float2, command.float3));
		if (command.type == GAME_RENDER_COMMAND_SET_LIGHT_ENVIRONMENT)
		{
			// One value snapshot under the command's owner and readiness gate.
			// The fixed array guarantees every index is in range. No callbacks
			// or backend access occur between ambient and light publication.
			const LegacyLightState *lights =
				static_cast<const LegacyLightState *>(command.input);
			for (unsigned int index = 0; index < LEGACY_LIGHT_COUNT; ++index)
				(void)TrackLegacyLight(index, lights[index]);
		}
		return RENDER_RESULT_OK;

	case GAME_RENDER_COMMAND_END_RENDER:
		return FinishGameRenderFrame(command.value0 != 0U,
			command.value0 != 0U);
	case GAME_RENDER_COMMAND_END_TEXTURE_RENDER_PASS:
		if (command.value0 > static_cast<unsigned int>(RENDER_RESULT_FAILED))
			goto invalid_command;
		RecordGameFailure(static_cast<RenderResult>(command.value0), __FUNCTION__, __LINE__);
		return FinishGameTextureRenderFrame();

	case GAME_RENDER_COMMAND_FLIP_RENDERER:
		if (!m_renderer.IsFrameOpen())
			goto invalid_command;
		return FinishGameRenderFrame(true, true);

	case GAME_RENDER_COMMAND_SET_RESOLUTION:
		if (command.value0 == 0U || command.value1 == 0U ||
			command.value2 != 0U && command.value2 != 1U)
			goto invalid_command;
		{
			if (m_borrowedBackend)
			{
				RecordGameFailure(RENDER_RESULT_UNSUPPORTED, __FUNCTION__, __LINE__);
				return RENDER_RESULT_UNSUPPORTED;
			}
			if (m_renderer.IsFrameOpen())
			{
				RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
				return RENDER_RESULT_INVALID_ARGUMENT;
			}
			// Ordinary resize is not an intentional discard/recovery boundary.
			// The caller must drain retained passes before releasing their outputs.
			if (!m_nativeSortingRenderer.Empty())
			{
				RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
				return RENDER_RESULT_FAILED;
			}
			// Resize invalidates every title-owned default/present resource. Keep
			// the aggregate non-operational until the complete release/resize/
			// reacquire transaction has succeeded; callers must not render against
			// a partially restored resource graph.
			// The command boundary normally supplies the owner pin. Direct callers
			// acquire the lifecycle scope here so cleanup callbacks can query the
			// owner but cannot recursively tear it down.
			const bool ownerAlreadyPinned =
				rts::render::IsNativeGameRenderOwnerPinnedByCurrentThread();
			rts::render::NativeGameRenderOwnerLifecycleScope resizeLifecycleScope;
			if (!ownerAlreadyPinned && !resizeLifecycleScope.IsAcquired())
				return RENDER_RESULT_INVALID_ARGUMENT;
			RenderBackBufferInfo previousInfo;
			const bool havePreviousInfo =
				m_renderer.GetBackBufferInfo(&previousInfo) == RENDER_RESULT_OK;
			m_rebuildingResources = true;
			m_gameResourcesOperational = false;
			m_activeRenderTargetKind = GAME_RENDER_TARGET_UNKNOWN;
			m_gameRenderTargetBinding = RenderTargetBinding();
			m_reacquiringResources = false;
			m_reacquireFailure.reset();
			if (m_gameCaptureQueue.bindOwnerThread())
			{
				m_gameCaptureQueue.cancelCurrent(RENDER_RESULT_DEVICE_REMOVED);
				m_gameCaptureRequest.clear();
			}
			if (!InvokeGameCleanupRelease(m_gameCleanupHook))
			{
				m_rebuildingResources = false;
				m_gameCaptureRequest.clear();
				RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
				return RENDER_RESULT_FAILED;
			}
			RenderResult result = m_renderer.Resize(command.value0,
				command.value1);
			const RenderResult resizeResult = result;
			RenderBackBufferInfo currentInfo;
			const bool restoredPreviousTargets =
				result != RENDER_RESULT_OK &&
				result != RENDER_RESULT_DEVICE_REMOVED && havePreviousInfo &&
				m_renderer.IsBackendOperational() &&
				m_renderer.GetBackBufferInfo(&currentInfo) == RENDER_RESULT_OK &&
				currentInfo.width == previousInfo.width &&
				currentInfo.height == previousInfo.height;
			if (result == RENDER_RESULT_OK || restoredPreviousTargets)
			{
				result = ReAcquireGameResources();
				if (result != RENDER_RESULT_OK)
				{
					m_gameResourcesOperational = false;
					m_activeRenderTargetKind = GAME_RENDER_TARGET_UNKNOWN;
					if (m_gameCaptureQueue.bindOwnerThread())
					{
						m_gameCaptureQueue.cancelCurrent(result);
						m_gameCaptureRequest.clear();
					}
				}
			}
			if (result == RENDER_RESULT_OK)
			{
				// Resize rebinds the native swap-chain back buffer. A previous
				// texture target cannot remain active across that backend transition;
				// the title must explicitly select it again after reacquire.
				m_activeRenderTargetKind = GAME_RENDER_TARGET_BACK_BUFFER;
				m_gameResourcesOperational = true;
				result = resizeResult;
			}
			else
			{
				m_gameResourcesOperational = false;
				m_activeRenderTargetKind = GAME_RENDER_TARGET_UNKNOWN;
			}
			m_rebuildingResources = false;
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}

	case GAME_RENDER_COMMAND_CAPTURE_BACKBUFFER:
		if (command.output == 0 || command.outputBytes == 0U ||
			command.value0 == 0U)
			goto invalid_command;
		{
			RenderFormat format = RENDER_FORMAT_UNKNOWN;
			RenderFormat *formatOutput = &format;
			if (command.secondaryOutput != 0)
			{
				if (command.secondaryOutputBytes != sizeof(RenderFormat))
					goto invalid_command;
				formatOutput = static_cast<RenderFormat *>(command.secondaryOutput);
			}
			const RenderResult result = m_renderer.CaptureBackBuffer(command.output,
				command.outputBytes, command.value0, formatOutput);
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}

	case GAME_RENDER_COMMAND_GET_BACKBUFFER_INFO:
		if (command.output == 0 || command.outputBytes != sizeof(RenderBackBufferInfo))
			goto invalid_command;
		{
			const RenderResult result = m_renderer.GetBackBufferInfo(
				static_cast<RenderBackBufferInfo *>(command.output));
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}

	case GAME_RENDER_COMMAND_SET_SWAP_INTERVAL:
		if (command.signedLongValue < 0 ||
			command.signedLongValue > RENDER_SWAP_INTERVAL_MAX)
			goto invalid_command;
		{
			const RenderResult result = m_renderer.SetSwapInterval(
				static_cast<unsigned int>(command.signedLongValue));
			if (result != RENDER_RESULT_OK) RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}
	case GAME_RENDER_COMMAND_GET_SWAP_INTERVAL:
		if (command.output == 0 || command.outputBytes != sizeof(long))
			goto invalid_command;
		{
			unsigned int interval = 0;
			const RenderResult result = m_renderer.GetSwapInterval(&interval);
			if (result == RENDER_RESULT_OK)
				*static_cast<long *>(command.output) = static_cast<long>(interval);
			else
				RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}
	case GAME_RENDER_COMMAND_SET_GAMMA:
		if (!IsFiniteGameFloat(command.float0) ||
			!IsFiniteGameFloat(command.float1) ||
			!IsFiniteGameFloat(command.float2) || command.value0 > 1U)
			goto invalid_command;
		{
			// WW3D's four-argument API always used the legacy useLimit=true
			// default. Calibration is separate metadata, never the limit flag.
			const RenderResult result = m_renderer.SetGamma(command.float0,
				command.float1, command.float2, command.value0 != 0U, true);
			if (result != RENDER_RESULT_OK) RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}

	case GAME_RENDER_COMMAND_GET_RESOLUTION:
	case GAME_RENDER_COMMAND_GET_TARGET_RESOLUTION:
	case GAME_RENDER_COMMAND_GET_DEVICE_INDEX:
	case GAME_RENDER_COMMAND_GET_DEVICE_NAME:
	case GAME_RENDER_COMMAND_GET_DEVICE_COUNT:
	case GAME_RENDER_COMMAND_GET_DEVICE_DESC:
	case GAME_RENDER_COMMAND_GET_TEXTURE_BITDEPTH:
	case GAME_RENDER_COMMAND_GET_MSAA_MODE:
		// The concrete device-selection and display policy values remain owned by
		// the bootstrap adapter. They are intentionally not guessed from the
		// current swap-chain dimensions here.
		RecordGameFailure(RENDER_RESULT_UNSUPPORTED, __FUNCTION__, __LINE__);
		return RENDER_RESULT_UNSUPPORTED;

	case GAME_RENDER_COMMAND_SYNC_RENDERER:
		// WW3D sync is a timing/observation command, not a GPU fence. Poll
		// completions that are already available, but preserve overlap and leave
		// explicit owner fences to capture, resize, recovery, and shutdown.
		(void)command.value0;
		{
			const RenderResult result = PollThreadedCompletions();
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}
	case GAME_RENDER_COMMAND_SET_TEXTURE_BITDEPTH:
	case GAME_RENDER_COMMAND_SET_MSAA_MODE:
	case GAME_RENDER_COMMAND_SET_DEVICE_BY_NAME:
	case GAME_RENDER_COMMAND_SET_DEVICE_BY_INDEX:
	case GAME_RENDER_COMMAND_SET_ANY_DEVICE:
	case GAME_RENDER_COMMAND_SET_NEXT_DEVICE:
	case GAME_RENDER_COMMAND_TOGGLE_WINDOWED:
		RecordGameFailure(RENDER_RESULT_UNSUPPORTED, __FUNCTION__, __LINE__);
		return RENDER_RESULT_UNSUPPORTED;

	default:
		break;
	}

invalid_command:
	// Copy preflight rejection must preserve the accepted rigid/sorted prefix.
	if (command.type != GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE)
		(void)FlushNativeGameRigidDraws(*this);
	RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	return RENDER_RESULT_INVALID_ARGUMENT;
}

bool NativeW3D2::FindGameShaderAsset(const char *assetPath,
	bool vertexShader, rts::render::RenderLegacyPixelProgram *pixelProgram,
	rts::render::RenderLegacyVertexProgram *vertexProgram) const
{
	if (pixelProgram == 0 || vertexProgram == 0)
		return false;
	*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_FIXED_FUNCTION;
	*vertexProgram = rts::render::RENDER_LEGACY_VERTEX_FIXED_FUNCTION;
	char path[256];
	if (!IsValidGameShaderPath(assetPath, path, sizeof(path)))
		return false;

	if (vertexShader)
	{
		if (GameShaderPathEquals(path, "shaders\\trees.vso"))
		{
			*vertexProgram = rts::render::RENDER_LEGACY_VERTEX_TREES;
			return true;
		}
		if (GameShaderPathEquals(path, "shaders\\wave.vso"))
		{
			*vertexProgram = rts::render::RENDER_LEGACY_VERTEX_WATER_SEA;
			return true;
		}
		return false;
	}

	if (GameShaderPathEquals(path, "shaders\\monochrome.pso"))
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_MONOCHROME;
	else if (GameShaderPathEquals(path, "shaders\\terrain.pso"))
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_TERRAIN_BASE;
	else if (GameShaderPathEquals(path, "shaders\\terrainnoise.pso"))
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_TERRAIN_NOISE;
	else if (GameShaderPathEquals(path, "shaders\\terrainnoise2.pso"))
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_TERRAIN_NOISE2;
	else if (GameShaderPathEquals(path, "shaders\\roadnoise2.pso"))
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_ROAD_NOISE2;
	else if (GameShaderPathEquals(path, "shaders\\fterrain.pso"))
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_FLAT_TERRAIN_BASE;
	else if (GameShaderPathEquals(path, "shaders\\fterrain0.pso"))
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_FLAT_TERRAIN_BASE0;
	else if (GameShaderPathEquals(path, "shaders\\fterrainnoise.pso"))
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_FLAT_TERRAIN_NOISE;
	else if (GameShaderPathEquals(path, "shaders\\fterrainnoise2.pso"))
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_FLAT_TERRAIN_NOISE2;
	else if (GameShaderPathEquals(path, "shaders\\trees.pso"))
	{
		// The historical tree pixel asset is paired with the native tree
		// vertex program, while its fixed-function color path is selected by
		// the neutral pipeline.  Keep the asset in the whitelist without
		// inventing a second translated pixel program.
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_FIXED_FUNCTION;
	}
	else if (GameShaderPathEquals(path, "shaders\\wave.pso"))
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_WATER_SEA;
	else if (GameShaderPathEquals(path, "builtin\\water\\river"))
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_WATER_RIVER;
	else if (GameShaderPathEquals(path, "builtin\\water\\reflection") ||
		GameShaderPathEquals(path, "builtin\\water\\trapezoid"))
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_WATER_FLAT;
	else if (GameShaderPathEquals(path, "builtin\\profiler\\swizzle") ||
		GameShaderPathEquals(path, "builtin\\profiler\\swizzle.pso"))
		*pixelProgram = rts::render::RENDER_LEGACY_PIXEL_PROFILER_SWIZZLE;
	else
		return false;
	return true;
}

bool NativeW3D2::DecodeGameShaderHandle(bool vertexShader,
	unsigned int handle, NativeShaderEntry **entry)
{
	if (entry == 0)
		return false;
	*entry = 0;
	const unsigned int slotToken = handle & 0xffffU;
	const unsigned int generation = (handle >> 16) & 0xffffU;
	if (slotToken == 0 || generation == 0)
		return false;
	const size_t slot = static_cast<size_t>(slotToken - 1U);
	if (slot >= m_gameShaders.size())
		return false;
	NativeShaderEntry &candidate = m_gameShaders[slot];
	if (!candidate.live || candidate.vertexShader != vertexShader ||
		candidate.generation != generation)
		return false;
	*entry = &candidate;
	return true;
}

bool NativeW3D2::DecodeGameShaderHandle(bool vertexShader,
	unsigned int handle, const NativeShaderEntry **entry) const
{
	if (entry == 0)
		return false;
	*entry = 0;
	const unsigned int slotToken = handle & 0xffffU;
	const unsigned int generation = (handle >> 16) & 0xffffU;
	if (slotToken == 0 || generation == 0)
		return false;
	const size_t slot = static_cast<size_t>(slotToken - 1U);
	if (slot >= m_gameShaders.size())
		return false;
	const NativeShaderEntry &candidate = m_gameShaders[slot];
	if (!candidate.live || candidate.vertexShader != vertexShader ||
		candidate.generation != generation)
		return false;
	*entry = &candidate;
	return true;
}

rts::render::RenderResult NativeW3D2::ApplyGameShaderBits(
	unsigned int shaderBits)
{
	if (!IsOperational() || !m_resources.IsOwnerThread())
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	// D3D11 front-face winding is the inverse of the title's cull inversion.
	if (!rts::render::TryTrackNativeShaderBits(shaderBits, !m_gameShaderCullInverted))
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	return rts::render::RENDER_RESULT_OK;
}

rts::render::RenderResult NativeW3D2::SetGameRenderState(
	unsigned int state, unsigned int value)
{
	if (!IsOperational() || !m_resources.IsOwnerThread())
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}

	rts::render::LegacyPipelineState pipeline;
	if (!rts::render::GetTrackedLegacyPipelineState(&pipeline))
		pipeline = rts::render::LegacyPipelineState();
	rts::render::LegacyFogConstants fog;
	rts::render::RenderFloat4 ambient;
	unsigned int normalizedStencilByte = 0;
	bool publishFog = false;
	bool publishAmbient = false;
	switch (state)
	{
	case rts::render::GAME_RENDER_STATE_ALPHA_BLEND_ENABLE:
		pipeline.blend.blendEnable = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_SOURCE_BLEND:
		if (!IsValidGameBlendFactor(value))
			goto invalid_state;
		pipeline.blend.sourceColor =
			static_cast<rts::render::RenderBlendFactor>(value);
		pipeline.blend.sourceAlpha =
			static_cast<rts::render::RenderBlendFactor>(value);
		break;
	case rts::render::GAME_RENDER_STATE_DESTINATION_BLEND:
		if (!IsValidGameBlendFactor(value))
			goto invalid_state;
		pipeline.blend.destinationColor =
			static_cast<rts::render::RenderBlendFactor>(value);
		pipeline.blend.destinationAlpha =
			static_cast<rts::render::RenderBlendFactor>(value);
		break;
	case rts::render::GAME_RENDER_STATE_COLOR_WRITE_MASK:
		if ((value & ~0x0fU) != 0U)
			goto invalid_state;
		pipeline.blend.colorWriteMask = value;
		break;
	case rts::render::GAME_RENDER_STATE_DEPTH_ENABLE:
		pipeline.depthStencil.depthEnable = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_DEPTH_WRITE:
		pipeline.depthStencil.depthWrite = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_DEPTH_FUNCTION:
		if (!IsValidGameCompare(value))
			goto invalid_state;
		pipeline.depthStencil.depthFunction =
			static_cast<rts::render::RenderCompareFunction>(value);
		break;
	case rts::render::GAME_RENDER_STATE_ALPHA_TEST_ENABLE:
		pipeline.alphaTestEnable = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_ALPHA_FUNCTION:
		if (!IsValidGameCompare(value))
			goto invalid_state;
		pipeline.alphaFunction =
			static_cast<rts::render::RenderCompareFunction>(value);
		break;
	case rts::render::GAME_RENDER_STATE_ALPHA_REFERENCE:
		if (value > 0xffU)
			goto invalid_state;
		pipeline.alphaReference = value;
		break;
	case rts::render::GAME_RENDER_STATE_TEXTURE_FACTOR:
		pipeline.textureFactor = value;
		break;
	case rts::render::GAME_RENDER_STATE_LIGHTING:
		pipeline.lightingEnable = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_NORMALIZE_NORMALS:
		pipeline.normalizeNormals = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_Z_BIAS:
		if (value > static_cast<unsigned int>(INT_MAX))
			goto invalid_state;
		// Positive game Z-bias brings coplanar geometry forward. The native
		// rasterizer adds signed bias to depth, so translate at this seam only.
		pipeline.rasterizer.depthBias = -static_cast<int>(value);
		break;
	case rts::render::GAME_RENDER_STATE_BLEND_OPERATION:
		if (!IsValidGameBlendOperation(value))
			goto invalid_state;
		pipeline.blend.colorOperation =
			static_cast<rts::render::RenderBlendOperation>(value);
		pipeline.blend.alphaOperation =
			static_cast<rts::render::RenderBlendOperation>(value);
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_ENABLE:
		pipeline.depthStencil.stencilEnable = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_FUNCTION:
		if (!IsValidGameCompare(value))
			goto invalid_state;
		pipeline.depthStencil.stencilFunction =
			static_cast<rts::render::RenderCompareFunction>(value);
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE:
		if (!NormalizeGameStencilByte(value, &normalizedStencilByte))
			goto invalid_state;
		pipeline.depthStencil.stencilReference = normalizedStencilByte;
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_READ_MASK:
		if (!NormalizeGameStencilByte(value, &normalizedStencilByte))
			goto invalid_state;
		pipeline.depthStencil.stencilReadMask = normalizedStencilByte;
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_WRITE_MASK:
		if (!NormalizeGameStencilByte(value, &normalizedStencilByte))
			goto invalid_state;
		pipeline.depthStencil.stencilWriteMask = normalizedStencilByte;
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_FAIL_OPERATION:
		if (!IsValidGameStencilOperation(value))
			goto invalid_state;
		pipeline.depthStencil.stencilFail =
			static_cast<rts::render::RenderStencilOperation>(value);
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_DEPTH_FAIL_OPERATION:
		if (!IsValidGameStencilOperation(value))
			goto invalid_state;
		pipeline.depthStencil.stencilDepthFail =
			static_cast<rts::render::RenderStencilOperation>(value);
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_PASS_OPERATION:
		if (!IsValidGameStencilOperation(value))
			goto invalid_state;
		pipeline.depthStencil.stencilPass =
			static_cast<rts::render::RenderStencilOperation>(value);
		break;
	case rts::render::GAME_RENDER_STATE_CULL_MODE:
		switch (value)
		{
		case rts::render::GAME_RENDER_CULL_NONE:
			pipeline.rasterizer.cullMode =
				rts::render::RENDER_CULL_NONE;
			break;
		case rts::render::GAME_RENDER_CULL_CLOCKWISE:
			pipeline.rasterizer.cullMode =
				rts::render::RENDER_CULL_BACK;
			// The legacy value names the discarded winding. D3D11 names
			// the surviving front faces when back-face culling is enabled.
			pipeline.rasterizer.frontCounterClockwise = true;
			break;
		case rts::render::GAME_RENDER_CULL_COUNTER_CLOCKWISE:
			pipeline.rasterizer.cullMode =
				rts::render::RENDER_CULL_BACK;
			pipeline.rasterizer.frontCounterClockwise = false;
			break;
		default:
			goto invalid_state;
		}
		break;
	case rts::render::GAME_RENDER_STATE_SHADE_MODE:
		// The native fixed-function translation is Gouraud/interpolated. Flat
		// shading needs a provoking-vertex contract that is not present in the
		// neutral input layout, so reject it rather than silently changing it.
		if (value == rts::render::GAME_RENDER_SHADE_FLAT)
		{
			RecordGameFailure(rts::render::RENDER_RESULT_UNSUPPORTED, __FUNCTION__, __LINE__);
			return rts::render::RENDER_RESULT_UNSUPPORTED;
		}
		if (value != rts::render::GAME_RENDER_SHADE_GOURAUD)
			goto invalid_state;
		break;
	case rts::render::GAME_RENDER_STATE_FOG_ENABLE:
		{
			rts::render::LegacyLogicalState logical;
			if (!rts::render::GetTrackedLegacyLogicalState(&logical))
				logical = rts::render::LegacyLogicalState();
			fog = logical.constants.fog;
		}
		fog.enabled = value != 0;
		pipeline.fogMode = value != 0 ?
			(pipeline.fogMode == rts::render::RENDER_FOG_DISABLED ?
				rts::render::RENDER_FOG_LINEAR : pipeline.fogMode) :
			rts::render::RENDER_FOG_DISABLED;
		publishFog = true;
		break;
	case rts::render::GAME_RENDER_STATE_FILL_MODE:
		if (value == rts::render::GAME_RENDER_FILL_POINT)
		{
			RecordGameFailure(rts::render::RENDER_RESULT_UNSUPPORTED, __FUNCTION__, __LINE__);
			return rts::render::RENDER_RESULT_UNSUPPORTED;
		}
		if (value == rts::render::GAME_RENDER_FILL_WIREFRAME)
			pipeline.rasterizer.fillMode =
				rts::render::RENDER_FILL_WIREFRAME;
		else if (value == rts::render::GAME_RENDER_FILL_SOLID)
			pipeline.rasterizer.fillMode = rts::render::RENDER_FILL_SOLID;
		else
			goto invalid_state;
		break;
	case rts::render::GAME_RENDER_STATE_AMBIENT_COLOR:
		ambient =
			rts::render::DecodeLegacyAmbientColor(value);
		publishAmbient = true;
		break;
	case rts::render::GAME_RENDER_STATE_POINT_SPRITE_ENABLE:
	case rts::render::GAME_RENDER_STATE_POINT_SCALE_ENABLE:
	case rts::render::GAME_RENDER_STATE_POINT_SIZE:
	case rts::render::GAME_RENDER_STATE_POINT_SIZE_MIN:
	case rts::render::GAME_RENDER_STATE_POINT_SIZE_MAX:
	case rts::render::GAME_RENDER_STATE_POINT_SCALE_A:
	case rts::render::GAME_RENDER_STATE_POINT_SCALE_B:
	case rts::render::GAME_RENDER_STATE_POINT_SCALE_C:
		RecordGameFailure(rts::render::RENDER_RESULT_UNSUPPORTED, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_UNSUPPORTED;
	default:
		goto invalid_state;
	}

	rts::render::TrackLegacyPipelineState(pipeline);
	if (publishFog)
		rts::render::TrackLegacyFog(fog);
	if (publishAmbient)
		rts::render::TrackLegacyGlobalAmbient(ambient);
	return rts::render::RENDER_RESULT_OK;

invalid_state:
	RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
}

void NativeW3D2::SetGameRenderCamera(void *camera)
{
	// CameraClass extraction belongs to the paired title adapter.  Keeping this
	// owner hook explicit prevents an opaque pointer from being retained or
	// interpreted in the shared native layer.
	(void)camera;
	RecordGameFailure(rts::render::RENDER_RESULT_UNSUPPORTED, __FUNCTION__, __LINE__);
}

rts::render::RenderResult NativeW3D2::SetGameRenderCameraSnapshot(
	const rts::render::GameCameraSnapshot &snapshot)
{
	if (!IsOperational() || !m_resources.IsOwnerThread())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	if (snapshot.viewport.x < 0.0f || snapshot.viewport.y < 0.0f ||
		snapshot.viewport.width < 0.0f || snapshot.viewport.height < 0.0f ||
		snapshot.viewport.minimumDepth < 0.0f ||
		snapshot.viewport.minimumDepth > 1.0f ||
		snapshot.viewport.maximumDepth < 0.0f ||
		snapshot.viewport.maximumDepth > 1.0f ||
		snapshot.viewport.minimumDepth > snapshot.viewport.maximumDepth ||
		!IsFiniteGameFloat(snapshot.viewport.x) ||
		!IsFiniteGameFloat(snapshot.viewport.y) ||
		!IsFiniteGameFloat(snapshot.viewport.width) ||
		!IsFiniteGameFloat(snapshot.viewport.height) ||
		!IsFiniteGameFloat(snapshot.viewport.minimumDepth) ||
		!IsFiniteGameFloat(snapshot.viewport.maximumDepth) ||
		!IsFiniteGameFloat(snapshot.zNear) ||
		!IsFiniteGameFloat(snapshot.zFar) || snapshot.zNear < 0.0f ||
		snapshot.zFar < snapshot.zNear)
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	for (unsigned int index = 0; index < 16; ++index)
	{
		if (!IsFiniteGameFloat(snapshot.view.values[index]) ||
			!IsFiniteGameFloat(snapshot.projection.values[index]))
		{
			RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
			return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
		}
	}
	const rts::render::RenderResult viewportResult =
		SetGameViewport(snapshot.viewport);
	if (viewportResult != rts::render::RENDER_RESULT_OK)
	{
		RecordGameFailure(viewportResult, __FUNCTION__, __LINE__);
		return viewportResult;
	}
	if (!rts::render::TrackLegacyTransform(
		rts::render::LEGACY_TRANSFORM_VIEW, snapshot.view.values) ||
		!rts::render::TrackLegacyTransform(
			rts::render::LEGACY_TRANSFORM_PROJECTION,
		snapshot.projection.values))
	{
		RecordGameFailure(rts::render::RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_FAILED;
	}
	m_gameCameraView = snapshot.view;
	m_gameCameraProjection = snapshot.projection;
	m_gameCameraViewport = snapshot.viewport;
	m_gameCameraNear = snapshot.zNear;
	m_gameCameraFar = snapshot.zFar;
	m_gameCameraValid = true;
	return rts::render::RENDER_RESULT_OK;
}

rts::render::RenderResult NativeW3D2::CreateGameShaderFromAsset(
	const char *assetPath, bool vertexShader, const void *declarationWords,
	unsigned int declarationWordCount, unsigned int usage,
	unsigned int *handle)
{
	if (handle != 0) *handle = 0;
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	(void)declarationWords;
	(void)declarationWordCount;
	(void)usage;
	if (handle == 0)
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	if ((!IsOperational() && !CanRebuildResources()) ||
		!m_resources.IsOwnerThread())
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	rts::render::RenderLegacyPixelProgram pixelProgram;
	rts::render::RenderLegacyVertexProgram vertexProgram;
	if (!FindGameShaderAsset(assetPath, vertexShader, &pixelProgram,
		&vertexProgram))
	{
		RecordGameFailure(rts::render::RENDER_RESULT_UNSUPPORTED, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_UNSUPPORTED;
	}

	size_t slot = 0;
	bool found = false;
	for (; slot < m_gameShaders.size(); ++slot)
	{
		if (!m_gameShaders[slot].live && m_gameShaders[slot].generation != 0)
		{
			found = true;
			break;
		}
	}
	if (!found)
	{
		// The low handle word stores slot+1. Retire slots whose generation
		// exhausted its 16-bit wire representation instead of allowing a stale
		// handle to become valid after wraparound.
		if (m_gameShaders.size() >= 0xffffU)
		{
			RecordGameFailure(rts::render::RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__);
			return rts::render::RENDER_RESULT_OUT_OF_MEMORY;
		}
		try
		{
			m_gameShaders.push_back(NativeShaderEntry());
		}
		catch (const std::bad_alloc &)
		{
			RecordGameFailure(rts::render::RENDER_RESULT_OUT_OF_MEMORY, __FUNCTION__, __LINE__);
			return rts::render::RENDER_RESULT_OUT_OF_MEMORY;
		}
		catch (...)
		{
			RecordGameFailure(rts::render::RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
			return rts::render::RENDER_RESULT_FAILED;
		}
		slot = m_gameShaders.size() - 1;
	}
	NativeShaderEntry &entry = m_gameShaders[slot];
	if (entry.generation == 0 || entry.generation > 0xffffU)
	{
		RecordGameFailure(rts::render::RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_FAILED;
	}
	entry.live = true;
	entry.vertexShader = vertexShader;
	entry.pixelProgram = pixelProgram;
	entry.vertexProgram = vertexProgram;
	*handle = (entry.generation << 16) |
		static_cast<unsigned int>(slot + 1U);
	return rts::render::RENDER_RESULT_OK;
}

bool NativeW3D2::DeleteGameShader(bool vertexShader, unsigned int handle)
{
	if (rts::render::FlushNativeGameRigidDraws(*this) != rts::render::RENDER_RESULT_OK) return false;
	if ((!IsOperational() && !IsRebuildingResources()) ||
		!m_resources.IsOwnerThread())
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return false;
	}
	NativeShaderEntry *entry = 0;
	if (!DecodeGameShaderHandle(vertexShader, handle, &entry))
		return false;
	entry->live = false;
	if (entry->generation == 0xffffU)
		entry->generation = 0;
	else
		++entry->generation;
	return true;
}

void NativeW3D2::SetGameVertexShader(unsigned int shaderOrFormat)
{
	if (rts::render::FlushNativeGameRigidDraws(*this) != rts::render::RENDER_RESULT_OK) return;
	if (!IsOperational() || !m_resources.IsOwnerThread())
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return;
	}
	if (shaderOrFormat == 0)
	{
		rts::render::TrackLegacyVertexProgram(
			rts::render::RENDER_LEGACY_VERTEX_FIXED_FUNCTION);
		return;
	}
	if (shaderOrFormat <= 0xffffU)
	{
		if (rts::render::LegacyFvfVertexSize(shaderOrFormat) == 0)
		{
			RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
			return;
		}
		// Selecting an FVF replaces the programmable vertex shader. Water
		// and tree passes explicitly use this call to restore normal geometry.
		rts::render::TrackLegacyVertexProgram(
			rts::render::RENDER_LEGACY_VERTEX_FIXED_FUNCTION);
		return;
	}
	const NativeShaderEntry *entry = 0;
	if (!DecodeGameShaderHandle(true, shaderOrFormat, &entry))
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return;
	}
	rts::render::TrackLegacyVertexProgram(entry->vertexProgram);
}

void NativeW3D2::SetGamePixelShader(unsigned int shader)
{
	if (rts::render::FlushNativeGameRigidDraws(*this) != rts::render::RENDER_RESULT_OK) return;
	if (!IsOperational() || !m_resources.IsOwnerThread())
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return;
	}
	if (shader == 0)
	{
		rts::render::TrackLegacyPixelProgram(
			rts::render::RENDER_LEGACY_PIXEL_FIXED_FUNCTION);
		return;
	}
	const NativeShaderEntry *entry = 0;
	if (!DecodeGameShaderHandle(false, shader, &entry))
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return;
	}
	rts::render::TrackLegacyPixelProgram(entry->pixelProgram);
}

void NativeW3D2::SetGameLegacyVertexProgram(
	rts::render::RenderLegacyVertexProgram program)
{
	if (rts::render::FlushNativeGameRigidDraws(*this) != rts::render::RENDER_RESULT_OK) return;
	if (!IsOperational() || !m_resources.IsOwnerThread() ||
		program < rts::render::RENDER_LEGACY_VERTEX_FIXED_FUNCTION ||
		program > rts::render::RENDER_LEGACY_VERTEX_WATER_SEA)
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return;
	}
	rts::render::TrackLegacyVertexProgram(program);
}

void NativeW3D2::SetGameLegacyPixelProgram(
	rts::render::RenderLegacyPixelProgram program)
{
	if (rts::render::FlushNativeGameRigidDraws(*this) != rts::render::RENDER_RESULT_OK) return;
	if (!IsOperational() || !m_resources.IsOwnerThread() ||
		program < rts::render::RENDER_LEGACY_PIXEL_FIXED_FUNCTION ||
		program > rts::render::RENDER_LEGACY_PIXEL_PROFILER_SWIZZLE)
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return;
	}
	rts::render::TrackLegacyPixelProgram(program);
}

rts::render::RenderResult NativeW3D2::SetGameViewport(
	const rts::render::RenderViewport &viewport)
{
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	if (!m_resources.IsOwnerThread() || !IsOperational() ||
		!IsFiniteGameFloat(viewport.x) || !IsFiniteGameFloat(viewport.y) ||
		!IsFiniteGameFloat(viewport.width) || !IsFiniteGameFloat(viewport.height) ||
		!IsFiniteGameFloat(viewport.minimumDepth) ||
		!IsFiniteGameFloat(viewport.maximumDepth) ||
		viewport.x < 0.0f || viewport.y < 0.0f ||
		viewport.width <= 0.0f || viewport.height <= 0.0f ||
		viewport.minimumDepth < 0.0f || viewport.maximumDepth > 1.0f ||
		viewport.minimumDepth > viewport.maximumDepth)
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	// Backend viewport commands belong to an open frame. Pre-frame preparation
	// retains the logical value without issuing an out-of-frame command.
	const rts::render::RenderResult result = m_renderer.IsFrameOpen() ?
		m_renderer.SetViewport(viewport) : rts::render::RENDER_RESULT_OK;
	if (result == rts::render::RENDER_RESULT_OK)
	{
		m_gameViewport = viewport;
		m_gameViewportValid = true;
	}
	return result;
}

rts::render::RenderResult NativeW3D2::SubmitGamePacket(
	const rts::render::LegacyLogicalState &state,
	const rts::render::NativeDrawPacket &packet,
	rts::render::NativeW3DTextureBindingCache *textureBindingCache,
	rts::render::NativeW3DSortedBatchBindingCache *sortedBatchBindingCache,
	rts::render::ThreadedSortedDrawBatch *sortedDraws)
{
	// Logical state and target selection may be prepared between frames, but a
	// draw is only valid inside the frame that owns the backend command stream.
	// SubmitExternal is reserved for the legacy bridge and must not let this
	// owner write to an indeterminate target.
	if (!IsOperational())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	if (!m_renderer.IsFrameOpen())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	if (!m_sortedReplayActive && (m_sortedFlushFailed || m_sortedContextRestoreFailed))
		return rts::render::RENDER_RESULT_FAILED;
	const rts::render::RenderResult result =
		textureBindingCache != 0 || sortedBatchBindingCache != 0 ?
		m_renderer.SubmitInternal(m_resources, state, packet, true,
			textureBindingCache, sortedBatchBindingCache, sortedDraws) :
		m_renderer.Submit(m_resources, state, packet);
	return result;
}

rts::render::RenderResult NativeW3D2::SubmitGameTriangles(
	const rts::render::LegacyLogicalState &state,
	const rts::render::NativeDrawPacket &packet)
{
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	const rts::render::RenderResult result = SubmitGamePacket(state, packet);
	if (result != rts::render::RENDER_RESULT_OK)
		RecordGameFailure(result, __FUNCTION__, __LINE__);
	return result;
}

rts::render::RenderResult NativeW3D2::QueueGameSortedTriangles(
	const rts::render::LegacyLogicalState &state,
	const rts::render::NativeDrawPacket &packet, const void *vertexData,
	size_t vertexBytes, const void *indexData, size_t indexBytes,
	const rts::render::GameBoundingSphere *sphere)
{
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	if (!IsOperational() || !m_resources.IsOwnerThread())
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	using namespace rts::render;
	NativeSortedPass pass;
	pass.captured = true;
	pass.identity = m_sortedPassIdentity;
	const bool awaitMatchingBegin = !m_renderer.IsFrameOpen();
	pass.target = m_gameRenderTargetBinding;
	if (!m_gameViewportValid)
	{
		RenderBackBufferInfo target;
		const RenderResult info = GetGameRenderTargetInfo(&target);
		if (info != RENDER_RESULT_OK)
		{
			RecordGameFailure(info, __FUNCTION__, __LINE__);
			return info;
		}
		m_gameViewport = RenderViewport(0, 0, static_cast<float>(target.width),
			static_cast<float>(target.height), 0, 1);
		m_gameViewportValid = true;
	}
	pass.viewport = m_gameViewport;
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		if (packet.textures[stage].isValid())
		{
			const RenderResult retained = m_resources.RetainTexture(packet.textures[stage],
				&pass.textures[stage]);
			if (retained != RENDER_RESULT_OK)
			{
				RecordGameFailure(retained, __FUNCTION__, __LINE__);
				return retained;
			}
		}
	}
	RenderResult result = RENDER_RESULT_OK;
	if (!pass.target.useBackBufferColor && pass.target.hasColor)
		result = m_resources.RetainTexture(pass.target.color.resource, &pass.color);
	if (result == RENDER_RESULT_OK && !pass.target.useBackBufferDepth && pass.target.hasDepth)
		result = m_resources.RetainTexture(pass.target.depth.resource, &pass.depth);
	if (result == RENDER_RESULT_OK)
		result = m_nativeSortingRenderer.Queue(state, packet, vertexData, vertexBytes,
			indexData, indexBytes, sphere, std::move(pass), awaitMatchingBegin);
	if (result != rts::render::RENDER_RESULT_OK)
		RecordGameFailure(result, __FUNCTION__, __LINE__);
	return result;
}

rts::render::RenderResult NativeW3D2::FlushGameTextureDraws()
{
	using namespace rts::render;
	const RenderResult rigid = FlushNativeGameRigidDraws(*this);
	if (rigid != RENDER_RESULT_OK) return rigid;
	// Do not activate a closed-frame admission or submit an empty sorted batch.
	if (m_renderer.IsFrameOpen() &&
		(!m_nativeSortingRenderer.Empty() || m_sortedContextRestoreFailed))
	{
		const RenderResult sorted = FlushGameSortedTriangles();
		if (sorted != RENDER_RESULT_OK) return sorted;
	}
	if (!m_nativeSortingRenderer.Empty()) return RENDER_RESULT_INVALID_ARGUMENT;
	// Sorted admission alone cannot prove execution on serial/parallel owners.
	// The resource publication fence intentionally excludes prior draw failure.
	// EndFrame is asynchronous; a closed frame still needs its draw result.
	return m_renderer.BorrowThreadedCompletionDevice() != 0 ?
		m_renderer.DrainThreaded() : RENDER_RESULT_OK;
}

rts::render::RenderResult NativeW3D2::FlushGameSortedTriangles()
{
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	if (!IsOperational() || !m_resources.IsOwnerThread() ||
		(!m_renderer.IsFrameOpen() && !m_nativeSortingRenderer.Empty()))
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (m_sortedContextRestoreFailed)
	{
		const rts::render::RenderResult restored = RestoreSortedContext();
		if (restored != rts::render::RENDER_RESULT_OK)
		{
			RecordGameFailure(restored, __FUNCTION__, __LINE__);
			return restored;
		}
	}
	sorted_diag::Scope sortedFailureScope;
	const rts::render::RenderResult result =
		m_nativeSortingRenderer.Flush(*this);
	m_sortedFlushFailed = result != rts::render::RENDER_RESULT_OK;
	if (result != rts::render::RENDER_RESULT_OK)
		RecordGameFailure(result, __FUNCTION__, __LINE__);
	return result;
}

rts::render::RenderResult NativeW3D2::UploadTransientBuffer(
	const rts::render::BufferDescriptor &descriptor, const void *data,
	size_t dataBytes, rts::render::GpuHandle *buffer,
	rts::render::BufferDescriptor *allocatedDescriptor)
{
	using namespace rts::render;
	if (data == 0 || dataBytes == 0 || buffer == 0 ||
		allocatedDescriptor == 0 || descriptor.byteCount != dataBytes)
	{
		return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "upload-preflight", dataBytes, descriptor.byteCount, descriptor.stride, descriptor.binding);
	}
	if (buffer->isValid() && allocatedDescriptor->binding == descriptor.binding &&
		allocatedDescriptor->usage == descriptor.usage &&
		allocatedDescriptor->stride == descriptor.stride &&
		allocatedDescriptor->byteCount >= dataBytes)
	{
		const RenderResult updateResult = m_resources.UpdateBuffer(*buffer, data, dataBytes, 0,
			RENDER_BUFFER_UPDATE_DISCARD);
		if (updateResult != RENDER_RESULT_OK)
			sorted_diag::NoteFailure(updateResult, __FUNCTION__, __LINE__, "upload-update", dataBytes, descriptor.stride, descriptor.binding);
		return updateResult;
	}

	GpuHandle replacement;
	const RenderResult createResult = m_resources.CreateBuffer(descriptor, data,
		dataBytes, &replacement);
	if (createResult != RENDER_RESULT_OK)
	{
		return sorted_diag::NoteFailure(createResult, __FUNCTION__, __LINE__, "upload-create", dataBytes, descriptor.stride, descriptor.binding);
	}
	if (buffer->isValid() && !m_resources.Destroy(*buffer))
	{
		// The old allocation is still the published scratch buffer. Roll the new
		// candidate back so a resize failure cannot strand an unowned handle.
		RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
		if (!m_resources.Destroy(replacement))
		{
			RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
		}
		return RENDER_RESULT_FAILED;
	}
	*buffer = replacement;
	*allocatedDescriptor = descriptor;
	return RENDER_RESULT_OK;
}

rts::render::RenderResult NativeW3D2::SubmitNativeSortedBatch(
	const rts::render::NativeSortedDraw *draws, unsigned int drawCount,
	const void *vertexData, size_t vertexBytes, const void *indexData,
	size_t indexBytes, unsigned int *submittedDrawCount)
{
	if (submittedDrawCount != 0) *submittedDrawCount = 0;
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	if (!IsOperational() || draws == 0 || drawCount == 0 ||
		vertexData == 0 || vertexBytes == 0 || indexData == 0 ||
		indexBytes == 0 || submittedDrawCount == 0)
		return sorted_diag::NoteFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "batch-input", drawCount, vertexBytes, indexBytes);

	const rts::render::NativeDrawPacket &firstPacket = draws[0].packet;
	if (firstPacket.vertexStride == 0 ||
		vertexBytes % firstPacket.vertexStride != 0)
		return sorted_diag::NoteFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "batch-vertex-stride", drawCount, vertexBytes, indexBytes, firstPacket.vertexStride);
	if (indexBytes % sizeof(unsigned short) != 0 ||
		indexBytes / sizeof(unsigned short) > 65535U)
		return sorted_diag::NoteFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "batch-index-size", drawCount, vertexBytes, indexBytes);

	for (unsigned int drawIndex = 0; drawIndex < drawCount; ++drawIndex)
	{
		const rts::render::NativeDrawPacket &packet = draws[drawIndex].packet;
		if (packet.vertexStride != firstPacket.vertexStride ||
			packet.vertexFormat != firstPacket.vertexFormat ||
			packet.topology != firstPacket.topology ||
			packet.indexFormat != firstPacket.indexFormat ||
			!packet.indexed || packet.vertexCount == 0 ||
			packet.indexCount == 0 || (packet.indexCount % 3) != 0 ||
			packet.startIndex > indexBytes / sizeof(unsigned short) ||
			packet.indexCount > indexBytes / sizeof(unsigned short) -
				packet.startIndex ||
			packet.vertexOffset % packet.vertexStride != 0 ||
			packet.vertexOffset > vertexBytes ||
			packet.vertexCount > (vertexBytes - packet.vertexOffset) /
				packet.vertexStride)
			return sorted_diag::NoteFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "batch-draw-preflight", drawIndex, packet.vertexStride, packet.vertexOffset, packet.vertexCount, packet.startIndex, packet.indexCount);
	}

	rts::render::BufferDescriptor vertexDescriptor;
	vertexDescriptor.byteCount = vertexBytes;
	vertexDescriptor.stride = firstPacket.vertexStride;
	vertexDescriptor.binding = rts::render::RENDER_BUFFER_VERTEX;
	vertexDescriptor.usage = rts::render::RENDER_USAGE_DYNAMIC;
	rts::render::RenderResult result = UploadTransientBuffer(vertexDescriptor,
		vertexData, vertexBytes, &m_sortedVertexBuffer,
		&m_sortedVertexDescriptor);
	if (result != rts::render::RENDER_RESULT_OK)
		return sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "batch-upload", drawCount, vertexBytes, indexBytes);

	rts::render::BufferDescriptor indexDescriptor;
	indexDescriptor.byteCount = indexBytes;
	indexDescriptor.stride = sizeof(unsigned short);
	indexDescriptor.binding = rts::render::RENDER_BUFFER_INDEX;
	indexDescriptor.usage = rts::render::RENDER_USAGE_DYNAMIC;
	result = UploadTransientBuffer(indexDescriptor, indexData, indexBytes,
		&m_sortedIndexBuffer, &m_sortedIndexDescriptor);
	if (result != rts::render::RENDER_RESULT_OK)
	{
		return sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "batch-upload", drawCount, vertexBytes, indexBytes);
	}

	rts::render::NativeW3DTextureBindingCache textureBindingCache;
	rts::render::NativeW3DSortedBatchBindingCache sortedBatchBindingCache;
	std::optional<rts::render::ThreadedSortedDrawBatch> sortedDraws;
	if (drawCount > 1) sortedDraws.emplace();
	const unsigned int sortedPublishDrawInterval = 64U;
	rts::render::IRenderDevice *threadedDevice = drawCount >= sortedPublishDrawInterval ?
		m_renderer.BorrowThreadedCompletionDevice() : 0;
	for (unsigned int drawIndex = 0; drawIndex < drawCount; ++drawIndex)
	{
		rts::render::NativeDrawPacket packet = draws[drawIndex].packet;
		packet.vertexBuffer = m_sortedVertexBuffer;
		packet.indexBuffer = m_sortedIndexBuffer;
		packet.indexOffset = 0;
		packet.startVertex = 0;
		packet.minimumVertexIndex = 0;
		packet.baseVertex = 0;
		result = SubmitGamePacket(draws[drawIndex].state, packet,
			&textureBindingCache, &sortedBatchBindingCache, sortedDraws ? &*sortedDraws : 0);
		if (result != rts::render::RENDER_RESULT_OK)
			break;
		++*submittedDrawCount;
		// Admit work in the original order while the render owner executes
		// the preceding commands. The next iteration keeps using the same
		// buffer snapshots and binding caches.
		if (threadedDevice != 0 && *submittedDrawCount % sortedPublishDrawInterval == 0U)
			threadedDevice->PublishPendingDraws();
	}

	if (result != rts::render::RENDER_RESULT_OK)
		sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "batch-submit", drawCount, *submittedDrawCount, vertexBytes, indexBytes);
	return result;
}

rts::render::RenderResult NativeW3D2::SubmitNativeSortedPassBatch(
	const rts::render::NativeSortedPass &pass,
	const rts::render::NativeSortedDraw *draws, unsigned int drawCount,
	const void *vertexData, size_t vertexBytes, const void *indexData,
	size_t indexBytes, unsigned int *submittedDrawCount)
{
	if (submittedDrawCount != 0) *submittedDrawCount = 0;
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	using namespace rts::render;
	if (!pass.captured)
		return SubmitNativeSortedBatch(draws, drawCount, vertexData, vertexBytes,
			indexData, indexBytes, submittedDrawCount);
	if (!IsOperational() || !m_resources.IsOwnerThread() ||
		!m_renderer.IsFrameOpen() || m_sortedReplayActive)
		return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "pass-preflight", pass.identity, m_renderer.IsFrameOpen(), m_sortedReplayActive);
	RenderResult result = ValidateGameRenderTargetBinding(pass.target, 0);
	if (result != RENDER_RESULT_OK)
		return sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "pass-target-validation", pass.identity, pass.target.hasColor, pass.target.hasDepth);
	m_sortedReplayActive = true;
	try
	{
		result = m_renderer.SetRenderTargetsExternal(pass.target);
		if (result != RENDER_RESULT_OK)
			sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "pass-target-set", pass.identity);
		if (result == RENDER_RESULT_OK)
		{
			result = m_renderer.SetViewport(pass.viewport);
			if (result != RENDER_RESULT_OK)
				sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "pass-viewport-set", pass.identity);
		}
		if (result == RENDER_RESULT_OK)
			result = SubmitNativeSortedBatch(draws, drawCount, vertexData,
				vertexBytes, indexData, indexBytes, submittedDrawCount);
	}
	catch (...)
	{
		result = sorted_diag::NoteFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__, "pass-exception", pass.identity);
	}
	// A replay never publishes the retained target as the producer's active
	// target and never makes old content authority valid. Restore on ALL exits.
	// Preserve the primary origin before restoration can publish another error.
	if (result != RENDER_RESULT_OK)
		sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "pass-batch-return", pass.identity);
	const RenderResult restored = RestoreSortedContext();
	if (restored != RENDER_RESULT_OK)
		sorted_diag::NoteFailure(restored, __FUNCTION__, __LINE__, "pass-context-restore", pass.identity);
	m_sortedReplayActive = false;
	return FirstNativeThreadedFailure(result, restored);
}

rts::render::RenderResult NativeW3D2::BeginGameDisplayIteration()
{
	if (!m_resources.IsOwnerThread())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	if (!m_renderer.IsFrameOpen() && m_rigidDrawBatch.Count() == 0)
		m_rigidDrawBatch.Abandon();
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	const bool previousIterationSucceeded = !m_gameFailure.hasFailure();
	const rts::render::RenderResult serviceResult =
		ServiceThreadedCompletions();
	if (serviceResult != rts::render::RENDER_RESULT_OK &&
		!m_renderer.IsBackendOperational())
		return serviceResult;
	if (!IsOperational())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	m_displayIterationEpoch = rts::render::Advance_D3D11_Display_Epoch(
		m_displayIterationEpoch);
	m_gameFailure.reset();
	if (serviceResult == rts::render::RENDER_RESULT_OK &&
		previousIterationSucceeded)
		g_gameFailureStreakObserved = false;
	if (m_deferredFailureSequence != 0)
	{
		const rts::render::RenderResult deferredResult =
			m_deferredFailure.result();
		if (!m_deferredFailure.hasDeviceRemoval() ||
			m_recoveredFailureSequence == m_deferredFailureSequence)
		{
			m_deferredFailure = rts::render::RenderFrameOutcome();
			m_deferredFailureSequence = 0;
			m_recoveredFailureSequence = 0;
		}
		if (deferredResult != rts::render::RENDER_RESULT_OK)
			m_gameFailure.record(deferredResult);
		return deferredResult;
	}
	return serviceResult;
}

rts::render::RenderResult NativeW3D2::ResetGameRenderFrameResources(
	bool frameChanged)
{
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	const rts::render::RenderResult serviceResult =
		ServiceThreadedCompletions();
	if (serviceResult != rts::render::RENDER_RESULT_OK &&
		!m_renderer.IsBackendOperational())
		return serviceResult;
	if (!IsOperational() || !m_resources.IsOwnerThread())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	const rts::render::RenderResult result =
		rts::render::Reset_Native_W3D_Buffer_Allocators(frameChanged);
	if (result != rts::render::RENDER_RESULT_OK)
		RecordGameFailure(result, __FUNCTION__, __LINE__);
	return result;
}

bool NativeW3D2::SupportsPointSprites() const
{
	return false;
}

bool NativeW3D2::SupportsDot3() const
{
	return IsOperational();
}

bool NativeW3D2::SupportsZBias() const
{
	// D3D11 applies rasterizer bias; do not also bias camera projections or
	// request the title's physical decal-offset fallback.
	return IsOperational();
}

bool NativeW3D2::SupportsStencil() const
{
	return IsOperational();
}

bool NativeW3D2::SupportsNPatches() const
{
	return false;
}

bool NativeW3D2::IsGameTextureFormatSupported(
	rts::render::RenderFormat format) const
{
	if (!IsOperational() || !m_resources.IsOwnerThread() ||
		format == rts::render::RENDER_FORMAT_UNKNOWN)
	{
		return false;
	}

	// Probe the same resource creation path used by native texture uploads.
	// This asks the active device for a shader-resource-compatible texture and
	// therefore cannot report support solely because a CPU source conversion
	// exists.  The temporary handle is destroyed before returning; a failed
	// destroy is treated as a failed capability query rather than leaking a
	// resource or claiming support.
	rts::render::TextureDescriptor descriptor;
	descriptor.width = 1;
	descriptor.height = 1;
	descriptor.mipCount = 1;
	descriptor.arrayCount = 1;
	descriptor.dimension = rts::render::RENDER_TEXTURE_2D;
	descriptor.format = format;
	descriptor.binding = rts::render::RENDER_TEXTURE_SHADER_RESOURCE;
	descriptor.usage = rts::render::RENDER_USAGE_DEFAULT;
	rts::render::GpuHandle handle;
	NativeW3D2 *owner = const_cast<NativeW3D2 *>(this);
	const rts::render::RenderResult createResult = owner->m_resources.CreateTexture(
		descriptor, 0, 0, &handle);
	if (createResult != rts::render::RENDER_RESULT_OK)
	{
		return false;
	}
	if (!owner->m_resources.Destroy(handle))
	{
		owner->RecordGameFailure(rts::render::RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
		return false;
	}
	return true;
}

rts::render::RenderResult NativeW3D2::SetGameFogState(
	const rts::render::LegacyFogConstants &fog)
{
	if (!IsOperational() || !m_resources.IsOwnerThread())
	{
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	rts::render::TrackLegacyFog(fog);
	return rts::render::RENDER_RESULT_OK;
}

rts::render::RenderResult NativeW3D2::SetGameLightState(unsigned int index,
	const rts::render::LegacyLightState &light)
{
	if (!IsOperational() || !m_resources.IsOwnerThread() ||
		!rts::render::TrackLegacyLight(index, light))
	{
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	return rts::render::RENDER_RESULT_OK;
}

bool NativeW3D2::IsDebugConsoleDisabled() const
{
	return m_debugConsoleDisabled ||
		rts::render::GetGameDebugRenderStats().disableConsole;
}

rts::render::RenderResult NativeW3D2::GetTextureFilterCapabilities(
	rts::render::GameTextureFilterCapabilities *capabilities) const
{
	if (capabilities == 0)
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	*capabilities = rts::render::GameTextureFilterCapabilities();
	if (!IsOperational() || !m_resources.IsOwnerThread())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	rts::render::RenderTextureFilterCapabilities nativeCapabilities;
	const rts::render::RenderResult result =
		m_renderer.GetTextureFilterCapabilities(&nativeCapabilities);
	if (result != rts::render::RENDER_RESULT_OK)
		return result;
	capabilities->supportsPoint = nativeCapabilities.supportsPoint;
	capabilities->supportsLinear = nativeCapabilities.supportsLinear;
	capabilities->supportsAnisotropic = nativeCapabilities.supportsAnisotropic;
	capabilities->maxAnisotropy = nativeCapabilities.maxAnisotropy;
	return rts::render::RENDER_RESULT_OK;
}

unsigned int NativeW3D2::GetMaxTexturesPerPass() const
{
	return IsOperational() ? rts::render::LEGACY_TEXTURE_STAGE_COUNT : 0;
}

rts::render::RenderResult NativeW3D2::InvalidateGameMeshRendererCache()
{
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	return FlushGameSortedTriangles();
}

rts::render::RenderResult NativeW3D2::GetGameBackBufferInfo(
	rts::render::RenderBackBufferInfo *info) const
{
	if (info == 0 || !IsOperational())
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	return m_renderer.GetBackBufferInfo(info);
}

rts::render::RenderResult NativeW3D2::ValidateGameRenderTargetBinding(
	const rts::render::RenderTargetBinding &binding,
	rts::render::RenderBackBufferInfo *info) const
{
	using namespace rts::render;
	if (info != 0)
		*info = RenderBackBufferInfo();
	if (!IsOperational() || !m_resources.IsOwnerThread())
		return RENDER_RESULT_INVALID_ARGUMENT;
	if ((binding.useBackBufferColor && binding.hasColor) ||
		(binding.useBackBufferDepth && binding.hasDepth))
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (binding.hasColor && binding.hasDepth &&
		binding.color.resource == binding.depth.resource)
		return RENDER_RESULT_INVALID_ARGUMENT;

	NativeW3DTextureDescription colorDescription;
	NativeW3DTextureDescription depthDescription;
	if (binding.hasColor)
	{
		if (binding.useBackBufferColor || !binding.color.resource.isValid() ||
			!m_resources.IsValid(binding.color.resource))
			return RENDER_RESULT_INVALID_ARGUMENT;
		RenderResult result = m_resources.DescribeTexture(
			binding.color.resource, &colorDescription);
		if (result != RENDER_RESULT_OK)
			return result;
		if (binding.color.mip >= colorDescription.descriptor.mipCount ||
			binding.color.arraySlice >= colorDescription.descriptor.arrayCount)
			return RENDER_RESULT_INVALID_ARGUMENT;
		// D3D11RenderDevice creates one RTV for mip zero of a single 2D
		// subresource. Do not cache a binding that the backend cannot reapply on
		// the next BeginFrame.
		if (binding.color.mip != 0 || binding.color.arraySlice != 0)
			return RENDER_RESULT_UNSUPPORTED;
		if ((colorDescription.descriptor.binding &
			RENDER_TEXTURE_RENDER_TARGET) == 0 ||
			colorDescription.descriptor.width == 0 ||
			colorDescription.descriptor.height == 0 ||
			colorDescription.descriptor.format == RENDER_FORMAT_UNKNOWN ||
			colorDescription.descriptor.dimension != RENDER_TEXTURE_2D ||
			colorDescription.descriptor.mipCount != 1 ||
			colorDescription.descriptor.arrayCount != 1)
			return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (binding.hasDepth)
	{
		if (binding.useBackBufferDepth || !binding.depth.resource.isValid() ||
			!m_resources.IsValid(binding.depth.resource))
			return RENDER_RESULT_INVALID_ARGUMENT;
		RenderResult result = m_resources.DescribeTexture(
			binding.depth.resource, &depthDescription);
		if (result != RENDER_RESULT_OK)
			return result;
		if (binding.depth.mip >= depthDescription.descriptor.mipCount ||
			binding.depth.arraySlice >= depthDescription.descriptor.arrayCount)
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (binding.depth.mip != 0 || binding.depth.arraySlice != 0)
			return RENDER_RESULT_UNSUPPORTED;
		if ((depthDescription.descriptor.binding &
			RENDER_TEXTURE_DEPTH_STENCIL) == 0 ||
			depthDescription.descriptor.width == 0 ||
			depthDescription.descriptor.height == 0 ||
			depthDescription.descriptor.format == RENDER_FORMAT_UNKNOWN ||
			depthDescription.descriptor.dimension != RENDER_TEXTURE_2D ||
			depthDescription.descriptor.mipCount != 1 ||
			depthDescription.descriptor.arrayCount != 1)
			return RENDER_RESULT_INVALID_ARGUMENT;
	}

	RenderBackBufferInfo backBufferInfo;
	bool haveBackBufferInfo = false;
	const bool customColor = binding.hasColor &&
		!binding.useBackBufferColor;
	const bool customDepth = binding.hasDepth &&
		!binding.useBackBufferDepth;
	// A default color/depth attachment is still a real backend resource. Query
	// it when it participates in compatibility validation or when it is the
	// only target whose dimensions can describe an otherwise empty binding.
	if ((!customColor && binding.useBackBufferColor) ||
		(customDepth && binding.useBackBufferColor) ||
		(customColor && binding.useBackBufferDepth))
	{
		const RenderResult result = m_renderer.GetBackBufferInfo(
			&backBufferInfo);
		if (result != RENDER_RESULT_OK)
			return result;
		haveBackBufferInfo = true;
	}
	if (customColor && customDepth &&
		(colorDescription.descriptor.width != depthDescription.descriptor.width ||
		 colorDescription.descriptor.height != depthDescription.descriptor.height))
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (!customColor && customDepth && binding.useBackBufferColor &&
		(backBufferInfo.width != depthDescription.descriptor.width ||
		 backBufferInfo.height != depthDescription.descriptor.height ||
		 backBufferInfo.multisampleCount != 1U))
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (customColor && binding.useBackBufferDepth &&
		(backBufferInfo.width != colorDescription.descriptor.width ||
		 backBufferInfo.height != colorDescription.descriptor.height))
		return RENDER_RESULT_INVALID_ARGUMENT;

	if (info != 0)
	{
		if (customColor)
		{
			info->width = colorDescription.descriptor.width;
			info->height = colorDescription.descriptor.height;
			info->format = colorDescription.descriptor.format;
			info->multisampleCount = 1;
		}
		else if (customDepth && !binding.useBackBufferColor)
		{
			info->width = depthDescription.descriptor.width;
			info->height = depthDescription.descriptor.height;
			info->format = depthDescription.descriptor.format;
			info->multisampleCount = 1;
		}
		else if (haveBackBufferInfo)
		{
			*info = backBufferInfo;
		}
		else
		{
			const RenderResult result = m_renderer.GetBackBufferInfo(info);
			if (result != RENDER_RESULT_OK)
				return result;
		}
	}
	return RENDER_RESULT_OK;
}

rts::render::RenderResult NativeW3D2::GetGameRenderTargetInfo(
	rts::render::RenderBackBufferInfo *info) const
{
	if (info == 0)
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	return ValidateGameRenderTargetBinding(m_gameRenderTargetBinding, info);
}

rts::render::RenderResult NativeW3D2::GetGameActiveColorTargetInfo(
	rts::render::RenderBackBufferInfo *info,
	rts::render::GpuHandle *colorResource) const
{
	using namespace rts::render;
	if (info != 0)
		*info = RenderBackBufferInfo();
	if (colorResource != 0)
		*colorResource = GpuHandle();
	if (info == 0 || colorResource == 0 || !m_renderer.IsFrameOpen() ||
		(!m_gameRenderTargetBinding.useBackBufferColor &&
		 !m_gameRenderTargetBinding.hasColor))
		return RENDER_RESULT_INVALID_ARGUMENT;
	// Typed texture-owner copies also query this operation-specific seam and
	// bypass ExecuteGameRenderCommand. Logical output is not a safe physical
	// source until retained sorting and any failed restoration are repaired.
	if (m_sortedFlushFailed || m_sortedContextRestoreFailed)
		return RENDER_RESULT_FAILED;
	const RenderResult result = ValidateGameRenderTargetBinding(
		m_gameRenderTargetBinding, info);
	if (result == RENDER_RESULT_OK && m_gameRenderTargetBinding.hasColor)
		*colorResource = m_gameRenderTargetBinding.color.resource;
	return result;
}

rts::render::RenderResult NativeW3D2::QueueGameBackBufferCapture(
	const rts::render::RenderCaptureRequestDescriptor &descriptor,
	rts::render::RenderCaptureHandle *handle)
{
	if (handle != 0) *handle = rts::render::RenderCaptureHandle();
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	if (!IsOperational() || !m_resources.IsOwnerThread() ||
		!m_gameCaptureQueue.bindOwnerThread())
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	const rts::render::RenderResult result = m_gameCaptureQueue.enqueue(
		descriptor, handle);
	if (result != rts::render::RENDER_RESULT_OK)
		RecordGameFailure(result, __FUNCTION__, __LINE__);
	return result;
}

unsigned int NativeW3D2::CancelGameBackBufferCaptures(
	void *consumer, rts::render::RenderResult reason)
{
	if (!IsOperational() || !m_resources.IsOwnerThread() ||
		!m_gameCaptureQueue.bindOwnerThread())
	{
		if (IsOperational())
			RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return 0;
	}
	return m_gameCaptureQueue.cancelConsumer(consumer, reason);
}

void NativeW3D2::RequestGameBackBufferCapture()
{
	const rts::render::RenderResult rigidBarrier =
		rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK)
	{
		// This failed request must never expose a previous image or completion.
		// An admitted descriptor still belongs to the queue: retire it through
		// its cancellation callback, never by dropping its ownership flag.
		remove(kNativeGameCaptureFile);
		if (m_gameCaptureDescriptorQueued && m_resources.IsOwnerThread() &&
			m_gameCaptureQueue.bindOwnerThread())
			(void)m_gameCaptureQueue.cancelConsumer(this, rigidBarrier);
		m_gameCaptureCompleted = true;
		m_gameCaptureResult = rigidBarrier;
		if (!m_gameCaptureDescriptorQueued) m_gameCaptureRequest.clear();
		return;
	}
	if (!IsOperational() || !m_resources.IsOwnerThread())
	{
		m_gameCaptureCompleted = true;
		m_gameCaptureResult = rts::render::RENDER_RESULT_INVALID_ARGUMENT;
		m_gameCaptureDescriptorQueued = false;
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return;
	}
	if (!m_gameCaptureRequest.isRequested())
		m_gameCaptureRequest.request();
	if (m_gameCaptureDescriptorQueued)
		return;

	// The installed-runtime command has one stable output. Remove a stale file
	// before admission so a failed render can never be mistaken for this frame's
	// capture by an external harness.
	remove(kNativeGameCaptureFile);
	m_gameCaptureCompleted = false;
	m_gameCaptureResult = rts::render::RENDER_RESULT_OK;
	rts::render::RenderCaptureRequestDescriptor descriptor;
	descriptor.kind = rts::render::RENDER_CAPTURE_VISUAL_SMOKE;
	descriptor.consumer = this;
	descriptor.completed = CompleteGameCaptureFile;
	descriptor.cancelled = CancelGameCaptureFile;
	rts::render::RenderCaptureHandle handle;
	const rts::render::RenderResult result = m_gameCaptureQueue.enqueue(
		descriptor, &handle);
	if (result != rts::render::RENDER_RESULT_OK)
	{
		m_gameCaptureCompleted = true;
		m_gameCaptureResult = result;
		RecordGameFailure(result, __FUNCTION__, __LINE__);
		return;
	}
	m_gameCaptureDescriptorQueued = true;
}

bool NativeW3D2::ConsumeGameBackBufferCaptureSuccess()
{
	if (!m_gameCaptureCompleted)
		return false;
	const bool succeeded = m_gameCaptureResult ==
		rts::render::RENDER_RESULT_OK;
	m_gameCaptureCompleted = false;
	m_gameCaptureResult = rts::render::RENDER_RESULT_OK;
	if (succeeded)
		m_gameCaptureRequest.clear();
	return succeeded;
}

void NativeW3D2::CompleteGameCaptureFile(void *consumer,
	const rts::render::RenderCaptureHandle *handle, unsigned int width,
	unsigned int height, size_t rowPitch, rts::render::RenderFormat format,
	const void *pixels, size_t pixelBytes)
{
	(void)handle;
	NativeW3D2 *owner = static_cast<NativeW3D2 *>(consumer);
	if (owner == 0)
		return;
	owner->m_gameCaptureDescriptorQueued = false;
	owner->m_gameCaptureCompleted = true;
	owner->m_gameCaptureResult = WriteNativeGameCaptureTga(width, height,
		rowPitch, format, pixels, pixelBytes) ?
		rts::render::RENDER_RESULT_OK : rts::render::RENDER_RESULT_FAILED;
}

void NativeW3D2::CancelGameCaptureFile(void *consumer,
	const rts::render::RenderCaptureHandle *handle,
	rts::render::RenderResult reason)
{
	(void)handle;
	NativeW3D2 *owner = static_cast<NativeW3D2 *>(consumer);
	if (owner == 0)
		return;
	remove(kNativeGameCaptureFile);
	owner->m_gameCaptureDescriptorQueued = false;
	owner->m_gameCaptureCompleted = true;
	owner->m_gameCaptureResult = reason == rts::render::RENDER_RESULT_OK ?
		rts::render::RENDER_RESULT_FAILED : reason;
}

rts::render::RenderResult NativeW3D2::PrepareGameBackBufferCapture(
	rts::render::RenderBackBufferInfo *info,
	std::vector<unsigned char> *pixels, size_t *rowPitch,
	rts::render::RenderFormat *format)
{
	using namespace rts::render;
	if (info == 0 || pixels == 0 || rowPitch == 0 || format == 0 ||
		!m_resources.IsOwnerThread() || !m_gameCaptureQueue.bindOwnerThread())
		return RENDER_RESULT_INVALID_ARGUMENT;
	*info = RenderBackBufferInfo();
	pixels->clear();
	*rowPitch = 0;
	*format = RENDER_FORMAT_UNKNOWN;
	if (!IsOperational())
	{
		const RenderResult reason = m_renderer.IsBackendOperational() ?
			RENDER_RESULT_INVALID_ARGUMENT : RENDER_RESULT_DEVICE_REMOVED;
		m_gameCaptureQueue.cancelCurrent(reason);
		m_gameCaptureRequest.clear();
		return reason;
	}
	if (m_gameCaptureQueue.pendingCount() == 0U)
	{
		m_gameCaptureRequest.clear();
		return RENDER_RESULT_OK;
	}
	RenderResult result = m_renderer.GetBackBufferInfo(info);
	if (result != RENDER_RESULT_OK)
	{
		m_gameCaptureQueue.cancelCurrent(result);
		m_gameCaptureRequest.clear();
		return result;
	}
	if (info->width == 0U || info->height == 0U ||
		(info->format != RENDER_FORMAT_R8G8B8A8_UNORM &&
			info->format != RENDER_FORMAT_B8G8R8A8_UNORM))
	{
		m_gameCaptureQueue.cancelCurrent(RENDER_RESULT_UNSUPPORTED);
		m_gameCaptureRequest.clear();
		return RENDER_RESULT_UNSUPPORTED;
	}
	size_t pixelBytes = 0;
	if (!CheckedGameSizeMultiply(static_cast<size_t>(info->width), 4U,
		rowPitch) || !CheckedGameSizeMultiply(*rowPitch,
		static_cast<size_t>(info->height), &pixelBytes) || pixelBytes == 0U)
	{
		m_gameCaptureQueue.cancelCurrent(RENDER_RESULT_INVALID_ARGUMENT);
		m_gameCaptureRequest.clear();
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	try
	{
		pixels->resize(pixelBytes);
		RenderFormat capturedFormat = RENDER_FORMAT_UNKNOWN;
		result = m_renderer.CaptureBackBuffer(pixels->data(), pixelBytes,
			*rowPitch, &capturedFormat);
		if (result == RENDER_RESULT_OK)
		{
			if (capturedFormat != RENDER_FORMAT_R8G8B8A8_UNORM &&
				capturedFormat != RENDER_FORMAT_B8G8R8A8_UNORM)
				result = RENDER_RESULT_UNSUPPORTED;
			else
				*format = capturedFormat;
		}
	}
	catch (const std::bad_alloc &)
	{
		result = RENDER_RESULT_OUT_OF_MEMORY;
	}
	catch (...)
	{
		result = RENDER_RESULT_FAILED;
	}
	if (result != RENDER_RESULT_OK)
		m_gameCaptureQueue.cancelCurrent(result);
	if (result != RENDER_RESULT_OK)
	{
		pixels->clear();
		*rowPitch = 0;
		*format = RENDER_FORMAT_UNKNOWN;
	}
	if (result != RENDER_RESULT_OK)
		m_gameCaptureRequest.clear();
	return result;
}

rts::render::RenderResult NativeW3D2::CompleteGameBackBufferCaptures(
	const rts::render::RenderBackBufferInfo &info, size_t rowPitch,
	rts::render::RenderFormat format,
	const std::vector<unsigned char> &pixels)
{
	using namespace rts::render;
	if (!m_resources.IsOwnerThread() || !m_gameCaptureQueue.bindOwnerThread())
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (m_gameCaptureQueue.pendingCount() == 0U)
	{
		m_gameCaptureRequest.clear();
		return RENDER_RESULT_OK;
	}
	const RenderResult result = m_gameCaptureQueue.completeVisible(info.width,
		info.height, rowPitch, format, pixels.data(), pixels.size());
	if (result != RENDER_RESULT_OK)
		m_gameCaptureQueue.cancelCurrent(result);
	if (result != RENDER_RESULT_OK)
		return result;
	if (m_gameCaptureCompleted && !m_gameCaptureDescriptorQueued &&
		m_gameCaptureResult != RENDER_RESULT_OK)
	{
		// The descriptor callback owns the file-write result. Keep the request
		// pending so the title gate can retry on a later visible frame.
		return m_gameCaptureResult;
	}
	if (m_gameCaptureCompleted && !m_gameCaptureDescriptorQueued)
		m_gameCaptureRequest.clear();
	return RENDER_RESULT_OK;
}

void NativeW3D2::SetActiveRenderTargetKind(
	rts::render::GameRenderTargetKind targetKind)
{
	if (rts::render::FlushNativeGameRigidDraws(*this) != rts::render::RENDER_RESULT_OK) return;
	m_activeRenderTargetKind = targetKind;
}

void NativeW3D2::SetGameDebugConsoleDisabled(bool disabled)
{
	m_debugConsoleDisabled = disabled;
}

rts::render::RenderResult NativeW3D2::SetGameShaderCullInverted(bool inverted)
{
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	if (!IsOperational() || !m_resources.IsOwnerThread())
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
	}
	m_gameShaderCullInverted = inverted;
	rts::render::TrackNativeFrontFaceIfValid(!inverted);
	return rts::render::RENDER_RESULT_OK;
}

void NativeW3D2::SetGameCleanupHook(
	rts::render::GameRenderCleanupHook *hook)
{
	if (!IsOperational() || !m_resources.IsOwnerThread())
	{
		RecordGameFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return;
	}
	// The hook is intentionally retained by the owner across reset/resize;
	// callers must unregister it before destroying the implementing object.
	m_gameCleanupHook = hook;
}

unsigned int NativeW3D2::DisplayIterationEpoch() const
{
	return m_displayIterationEpoch;
}

void NativeW3D2::RecordGameFailure(rts::render::RenderResult result)
{
	// Preserve the game-owner virtual interface for callers outside this file.
	RecordGameFailure(result, "external-unknown", 0);
}

void NativeW3D2::RecordGameFailure(rts::render::RenderResult result,
	const char *caller, unsigned int site)
{
	if (result != rts::render::RENDER_RESULT_OK)
	{
		// Inner owner publication may precede the sorted propagation wrapper.
		sorted_diag::NoteFailure(result, caller, site, "owner-record-failure");
		if (!m_gameFailure.hasFailure() && !g_gameFailureStreakObserved)
		{
			g_gameFailureStreakObserved = true;
			TraceGameFailure(result, m_displayIterationEpoch,
				m_renderer.LastThreadedSubmissionSequence(), g_failureCommand, caller, site);
		}
		if (m_reacquiringResources)
			m_reacquireFailure.record(result);
		m_gameFailure.record(result);
		m_renderer.RecordFrameFailure(result);
	}
}

bool NativeW3D2::IsAttachedToBorrowedBackend() const
{
	return m_borrowedBackend && m_resourceHost.IsAttached();
}

rts::render::NativeW3DRenderer &NativeW3D2::Renderer()
{
	return m_renderer;
}

rts::render::NativeW3DResources &NativeW3D2::Resources()
{
	return m_resources;
}
