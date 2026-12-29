#include "Utility/CppMacros.h"
#include "Renderer/DeferredSortedSprites.h"
#include "Lib/NativePerformance.h"
#include "nativew3d2.h"

#include "Renderer/RenderGameClient.h"
#include "Renderer/NativeW3DRenderState.h"
#include "Renderer/ThreadedRenderDevice.h"
#if defined(_WIN64)
#include "Renderer/ImmutableShadowBatch.h"
#include "NativeMeshTemplates.h"
#if defined(_M_X64) || defined(__x86_64__)
#include "nativew3daffinematrix.h"
#if defined(RTS_HAS_MAPPER_STREAM)
#include "WWMath/matrix4.h"
#endif
#endif
#endif
#include "Renderer/LegacyAsyncFramePolicy.h"
#include "Renderer/GameRigidDrawBatch.h"
#include "Renderer/MeshLaneLights.h"

#include "Renderer/LegacyBridgeValidation.h"
#include "Lib/FrameTimingDiagnostics.h"
#include "nativew3d2ready.h"
#include "Lib/ProducerCpuPhaseDiagnostics.h"
#include "Lib/RigidMetricsCsv.h"
#include "nativesorteddiagnostics.h"

namespace sorted_diag = rts::render::sorted_diagnostics;
#include "dx8indexbuffer.h"
#include "nativew3dbufferowner.h"
#include "nativew3dtextureowner.h"

#include <cassert>
#include <float.h>
#include <limits.h>
#include <new>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <utility>
#include <optional>
#if defined(_WIN64) && (defined(_CPPRTTI) || defined(__cpp_rtti))
#include <typeinfo>
#endif

class NativeW3D2::NativeRigidDrawSink final : public rts::render::GameRigidDrawSink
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
		return Submit(state, packet, worlds, count, nullptr, nullptr, 0);
	}
	virtual bool SupportsRigidRanges() const
	{
		return m_owner.Renderer().SupportsRigidRanges();
	}
	virtual rts::render::RenderResult Ranges(
		const rts::render::LegacyLogicalState &state,
		const rts::render::NativeDrawPacket &packet,
		const rts::render::RenderMatrix4 *worlds,
		const rts::render::RenderRigidRange *ranges, unsigned int count)
	{
		if (!m_owner.IsOperational() || !m_owner.Renderer().IsFrameOpen())
			return rts::render::RENDER_RESULT_FAILED;
		if (!ranges) return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
		return Submit(state, packet, worlds, count, ranges, nullptr, 0);
	}
#ifdef _WIN64
	bool SupportsLitRigidRanges() const override
	{
		return m_owner.Renderer().SupportsLitRigidRanges();
	}
	rts::render::RenderResult LitRanges(
		const rts::render::LegacyLogicalState &state,
		const rts::render::NativeDrawPacket &packet,
		const rts::render::RenderMatrix4 *worlds,
		const rts::render::RenderRigidRange *ranges, unsigned int count,
		const rts::render::RenderRigidLightRun *runs, unsigned int runCount) override
	{
		if (!m_owner.IsOperational() || !m_owner.Renderer().IsFrameOpen())
			return rts::render::RENDER_RESULT_FAILED;
		if (!ranges || !runs) return rts::render::RENDER_RESULT_INVALID_ARGUMENT;
		return Submit(state, packet, worlds, count, ranges, runs, runCount);
	}
#endif
private:
	rts::render::RenderResult Submit(const rts::render::LegacyLogicalState &state,
		const rts::render::NativeDrawPacket &packet, const rts::render::RenderMatrix4 *worlds,
		unsigned int count, const rts::render::RenderRigidRange *ranges,
		const rts::render::RenderRigidLightRun *runs, unsigned int runCount)
	{
		auto &renderer = m_owner.Renderer();
		unsigned int certified = 0;
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__))
		certified = m_owner.m_rigidDrawBatch.CertifiedWorlds(worlds, count);
		if (certified && !renderer.BorrowMeshOwnerView()) certified = 0;
#endif
		return renderer.SubmitInstancedInternal(m_owner.Resources(), state, packet, worlds, count,
			true, ranges, runs, runCount, certified);
	}
	NativeW3D2 &m_owner; // Stack-only synchronous sink, never queued.
};

namespace
{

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
	case GAME_RENDER_COMMAND_DRAW_SHADOW_BATCH:
	case GAME_RENDER_COMMAND_DRAW_SHADOW_VOLUME:
	case GAME_RENDER_COMMAND_DRAW_TRIANGLES:
	case GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES:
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

bool IsFiniteGameMatrixValues(const float (&values)[16], bool *normalOrZero)
{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	const bool common = rts::render::rigid_instancing_detail::NormalOrZeroMatrix(values, 16);
	if (normalOrZero) *normalOrZero = common;
	if (common) return true;
#else
	(void)normalOrZero;
#endif
	for (unsigned int i = 0; i < 16; ++i)
		if (!IsFiniteGameFloat(values[i]))
			return false;
	return true;
}

bool IsFiniteGameMatrix(const rts::render::RenderMatrix4 &matrix)
{
	return IsFiniteGameMatrixValues(matrix.values, nullptr);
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

// CPU streak bindings and the indexed billboard path use the same pure FVF
// decode. Only the declaration and packet defaults are independent of the
// live command. A different stride, including a padded layout, must decode.
const rts::render::NativeDrawPacket *SortedSpriteDeclaration(unsigned int format,
	unsigned int stride)
{
	using namespace rts::render;
	if (format != GAME_VERTEX_XYZNDUV2 || stride != 44U)
		return nullptr;
	static const NativeDrawPacket sprite = [] {
		NativeDrawPacket value;
		if (DecodeLegacyFvfVertexLayout(GAME_VERTEX_XYZNDUV2, 44U, &value.vertexLayout))
			value.vertexStride = 44U;
		return value;
	}();
	return sprite.vertexStride == stride ? &sprite : nullptr;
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
	return owner.FlushRigidOnOwner();
}

} }

rts::render::RenderResult NativeW3D2::FlushRigidOnOwner()
{
	using namespace rts::render;
	m_drawStreamBindings = false;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	// Empty, healthy prefixes have no sink work. Keep the epoch transition
	// even when there is no geometry, and retain the ordinary overflow hook.
	if (m_ownerStream && m_rigidContextEpoch != ~static_cast<uint64_t>(0) &&
		m_rigidDrawBatch.TryFlushEmptyPrefix())
	{
		++m_rigidContextEpoch;
		return RENDER_RESULT_OK;
	}
#endif
	if (m_rigidDrawBatch.Count() != 0 &&
		(!IsOperational() || !m_renderer.IsFrameOpen()))
	{
		m_rigidDrawBatch.Abandon();
		RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
		return RENDER_RESULT_FAILED;
	}
	NativeRigidDrawSink sink(*this);
	RenderResult result = RENDER_RESULT_FAILED;
	try { result = m_rigidDrawBatch.Flush(sink); }
	catch (...) { result = RENDER_RESULT_FAILED; }
	if (result != RENDER_RESULT_OK) RecordGameFailure(result, __FUNCTION__, __LINE__);
	if (!m_rigidDrawBatch.Emitting())
	{
		// All physical mutations advance this conservative context boundary.
		if (m_rigidContextEpoch != ~static_cast<uint64_t>(0))
			++m_rigidContextEpoch;
		else EndGameRigidDrawScope();
	}
	return result;
}

NativeW3D2::NativeShaderEntry::NativeShaderEntry() : live(false),
	vertexShader(false),
	pixelProgram(rts::render::RENDER_LEGACY_PIXEL_FIXED_FUNCTION),
	vertexProgram(rts::render::RENDER_LEGACY_VERTEX_FIXED_FUNCTION),
	generation(1)
{
}

#ifdef _WIN64
// Only called immediately after the command's resource-owner check. Flush
// still advances the context epoch and reports latched failures when empty.
// A nonempty prefix, epoch exhaustion (virtual EndGameRigidDrawScope) or an
// error can call out, so each requires the normal post-flush owner check.
rts::render::RenderResult NativeW3D2::FlushRigidForCommand(bool &recheckResourceOwner)
{
	using namespace rts::render;
	if (!NativeW3DOwnerQueue::InlineReadyEnabled())
	{
		recheckResourceOwner = true;
		return FlushNativeGameRigidDraws(*this);
	}
	const bool empty = !m_rigidDrawBatch.Count() &&
		m_rigidContextEpoch != ~static_cast<uint64_t>(0);
	const RenderResult result = FlushRigidOnOwner();
	recheckResourceOwner = !empty || result != RENDER_RESULT_OK;
	return result;
}

// Caller has checked resource ownership. A rigid flush can call out and
// invalidate that proof. Never carry readiness across two command boundaries.
bool NativeW3D2::ReadyForPinnedCommand(bool recheckResourceOwner, bool requireRigid,
	const rts::render::ThreadedRenderOwnerView *checked) const
{
	using namespace rts::render;
	if (m_deferredFailureSequence || m_asyncResourceFailure || !m_gameResourcesOperational ||
		m_activeRenderTargetKind == GAME_RENDER_TARGET_UNKNOWN) return false;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (m_ownerStream)
	{
		if (!IsPinnedNativeGameRenderOwner(this) ||
			(recheckResourceOwner && !m_resources.IsOwnerThread())) return false;
		// Keep exactly one poll, including the non-threaded fallback.
		if (checked && !recheckResourceOwner && m_renderer.SharesCommandOwner(checked))
			return NativeW3DRenderer::PollOwnerView(*checked, requireRigid);
		return m_renderer.ReadyWithoutThreadedService(requireRigid);
	}
#else
	(void)checked;
#endif
	return (NativeW3DOwnerQueue::InlineReadyEnabled() ? IsPinnedNativeGameRenderOwner(this) :
		IsNativeGameRenderOwnerPinnedByCurrentThread() && GetGameRenderClientNativeOwner() == this) &&
		(!recheckResourceOwner || m_resources.IsOwnerThread()) &&
		m_renderer.ReadyWithoutThreadedService(requireRigid);
}

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
NativeW3D2::BillboardLane::BillboardLane()
{
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	enabled = rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(rts::performance::Option("RTS_BILLBOARD_LANE"));
	const char *dir = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
	measure = enabled && dir && *dir;
	continuePoints = enabled && rts::performance::IsOne(std::getenv("RTS_POINT_CONTINUE"));
	const bool ownerCommands = enabled &&
		rts::performance::IsOne(rts::performance::Option("RTS_OWNER_STREAM")) &&
		rts::performance::IsOne(rts::performance::Option("RTS_OWNER_VIEW")) &&
		rts::performance::IsOne(rts::performance::Option("RTS_COMMAND_STREAM"));
	fusion = ownerCommands && rts::performance::IsOne(std::getenv("RTS_EFFECT_FUSION"));
#if !defined(_DEBUG) && !defined(DEBUG_CRASHING) && !defined(WWDEBUG) && !defined(ENABLE_WWPROFILE)
	warm = ownerCommands && rts::performance::IsOne(std::getenv("RTS_EFFECT_WARM"));
#endif
	profilePoints = measure && rts::performance::IsOne(std::getenv("RTS_POINT_CONTINUE_PROFILE"));
#endif
}
#endif

template<bool FlushRigid, bool CapturePin>
rts::render::RenderResult NativeW3D2::AdmitTypedGameCommand(TypedCommandPin *command)
{
	using namespace rts::render;
	const ThreadedRenderOwnerView *checked = nullptr;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	// A single live query can prove both resource affinity and admission
	// when the renderer uses this exact resource state. Do not share a
	// proof across arbitrary rigid emission or another typed submission.
	if (!FlushRigid || (CapturePin && command && command->eligible))
	{
		if (!NativeW3DRenderer::CheckCommandOwner(m_resources, checked))
			return RENDER_RESULT_INVALID_ARGUMENT;
		if (!m_ownerStream) checked = nullptr;
	}
	else
#endif
	if (!m_resources.IsOwnerThread())
		return RENDER_RESULT_INVALID_ARGUMENT;
	m_drawStreamBindings = false;
	// Sorted draws and transform reads observe the rigid prefix. Texture,
	// light and world updates prepare logical state. A mesh draw can extend
	// the prefix. Preserve completion service at each original boundary.
	bool recheckResourceOwner = FlushRigid;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__)) && \
	!defined(_M_ARM64EC) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	if constexpr (FlushRigid && CapturePin)
	{
		// Only a live pin on the exact threaded aggregate can certify this
		// callback-free prefix. Never keep the borrowed addresses across a
		// shader change, texture Apply, completion or another command.
		if (m_billboardLane.enabled && command && command->eligible &&
			!m_borrowedBackend && typeid(*this) == typeid(NativeW3D2) &&
			!m_deferredFailureSequence && !m_asyncResourceFailure && m_gameResourcesOperational &&
			m_activeRenderTargetKind != GAME_RENDER_TARGET_UNKNOWN &&
			m_rigidContextEpoch != ~static_cast<uint64_t>(0) && IsPinnedNativeGameRenderOwner(this))
		{
			const auto *view = checked && m_renderer.SharesCommandOwner(checked) ?
				checked : m_renderer.BorrowMeshOwnerView();
			if (view && m_rigidDrawBatch.TryFlushEmptyPrefix())
			{
				const auto admitted = AdmitEmptyBillboard(*view, *command);
				// Only the exact command/resource owner pair may continue.
				// The independent renderer lookup above proves less.
				if (command->direct && checked == view && m_billboardLane.continuePoints)
					command->continued = view;
				return admitted;
			}
		}
	}
#endif
	if constexpr (FlushRigid)
	{
		checked = nullptr;
		const RenderResult rigid = FlushRigidForCommand(recheckResourceOwner);
		if (rigid != RENDER_RESULT_OK)
			return rigid;
	}
	// Rigid emission can pump callbacks. Re-establish the current resource
	// owner after it, then fuse the empty poll and live readiness checks.
	// Any pending failure must run the full publication and recovery path.
	if (!ReadyForPinnedCommand(recheckResourceOwner, false, checked))
		return ServiceTypedGameCommand();
	if constexpr (CapturePin)
	{
		if (command) command->pinned = true;
	}
	return RENDER_RESULT_OK;
}

#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11)
rts::render::RenderResult NativeW3D2::AdmitEmptyBillboard(
	const rts::render::ThreadedRenderOwnerView &view, TypedCommandPin &command)
{
	using namespace rts::render;
	// FlushRigidOnOwner also retires an empty rigid context. Service a
	// missed poll once. No proof survives the service or its callbacks.
	++m_rigidContextEpoch;
	if (NativeW3DRenderer::PollOwnerView(view, false))
	{
		command.direct = command.pinned = true;
		return RENDER_RESULT_OK;
	}
	if (m_billboardLane.measure) ++m_billboardLane.pollsMissed;
	return ServiceTypedGameCommand();
}
#endif

rts::render::RenderResult NativeW3D2::ServiceTypedGameCommand()
{
	using namespace rts::render;
	const RenderResult service = ServiceThreadedCompletions();
	// A completion can itself submit a new prefix. Never carry a proof
	// established by that callback into this command's eventual writes.
	m_drawStreamBindings = false;
	if (service != RENDER_RESULT_OK && !m_renderer.IsBackendOperational())
	{
		RecordGameFailure(service, __FUNCTION__, __LINE__);
		return service;
	}
	if (!IsOperational())
	{
		RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	return RENDER_RESULT_OK;
}

rts::render::RenderResult NativeW3D2::SetGameWorldMatrix(
	const rts::render::RenderMatrix4 &world)
{
	return SetTypedGameMatrix(rts::render::LEGACY_TRANSFORM_WORLD, world);
}

rts::render::RenderResult NativeW3D2::SetGameViewMatrix(
	const rts::render::RenderMatrix4 &view)
{
	return SetTypedGameMatrix(rts::render::LEGACY_TRANSFORM_VIEW, view);
}

rts::render::RenderResult NativeW3D2::SetTypedGameMatrix(
	rts::render::LegacyTransformSlot slot, const rts::render::RenderMatrix4 &matrix)
{
	using namespace rts::render;
	GameRenderCommand transform = {};
	transform.type = GAME_RENDER_COMMAND_SET_TRANSFORM;
	transform.value0 = slot;
	transform.input = &matrix;
	transform.inputBytes = sizeof(matrix);
	GameRenderCommandFailureScope failureCommandScope(&transform);
	const RenderResult admitted = AdmitTypedGameCommand<false>();
	if (admitted != RENDER_RESULT_OK)
		return admitted;
	return SetAdmittedGameMatrix(slot, matrix);
}

// Retain the individual CPU bindings, even on a later draw failure. A texture
// or shader callback between the binds and the draw can inspect or replace them.
rts::render::RenderResult NativeW3D2::BindGameSortedIndex(
	const unsigned short *indices, unsigned int indexCount)
{
	using namespace rts::render;
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_SET_INDEX_BUFFER;
	command.value0 = RENDER_FORMAT_R16_UINT;
	command.value2 = indexCount;
	command.input = indices;
	command.inputBytes = static_cast<size_t>(indexCount) * sizeof(unsigned short);
	GameRenderCommandFailureScope failureCommandScope(&command);
	const RenderResult admitted = AdmitTypedGameCommand<false>();
	if (admitted != RENDER_RESULT_OK)
		return admitted;
	return BindAdmittedSortedIndex(command);
}

rts::render::RenderResult NativeW3D2::BindGameSortedVertex(const void *vertices,
	unsigned int vertexCount, unsigned int stride, unsigned int fvf)
{
	using namespace rts::render;
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_SET_VERTEX_BUFFER;
	command.value0 = fvf;
	command.value1 = stride;
	command.value3 = vertexCount;
	command.input = vertices;
	command.inputBytes = static_cast<size_t>(vertexCount) * stride;
	GameRenderCommandFailureScope failureCommandScope(&command);
	const RenderResult admitted = AdmitTypedGameCommand<false>();
	if (admitted != RENDER_RESULT_OK)
		return admitted;
	return BindAdmittedSortedVertex(command);
}

namespace
{
// Per producer thread. Report cumulative samples at the existing warm and
// stop boundaries. No clock reads or extra trace files in normal play.
struct StreakDrawTiming
{
	unsigned long long calls = 0, samples = 0, drawTicks = 0, submitTicks = 0;
};
thread_local StreakDrawTiming streakDrawTiming;
thread_local unsigned long long effectBatchDraws = 0, effectBatchStreams = 0;
}

rts::render::RenderResult NativeW3D2::DrawGameSortedStreak(
	const rts::render::GameBoundingSphere &sphere, unsigned int triangles, unsigned int vertices)
{
	using namespace rts::render;
	static const bool profile = [] {
		const char *directory = std::getenv("RTS_PRODUCER_CPU_PHASE_DIR");
		return directory && *directory && rts::performance::UseNativeDefaults() &&
			rts::performance::IsOne(std::getenv("RTS_STREAK_PROFILE"));
	}();
	const auto begin = profile && (++streakDrawTiming.calls % 61U == 0) ?
		rts::frame_timing::Capture::clock() : 0;
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_DRAW_SORTED_TRIANGLES;
	command.value1 = triangles;
	command.value3 = vertices;
	command.boundingSphere = &sphere;
	GameRenderCommandFailureScope failureCommandScope(&command);
	const RenderResult admitted = AdmitTypedGameCommand<true>();
	if (admitted != RENDER_RESULT_OK)
		return admitted;

	// Check the current bindings after the barrier. Only whole, zero-based
	// images avoid the general offset and subrange calculations. The sorter
	// still validates the packet, bounds and indices and retains all resources.
	if (vertices && vertices <= 65535U && triangles && triangles <= 65535U / 3U &&
		!m_gameIndexBaseVertex && !m_gameSortedIndexStart && !m_gameSortedVertexMinimum &&
		!m_gameSortedVertexSourceOffset && m_gameVertexStride &&
		m_gameSortedVertexCount == vertices && m_gameSortedIndexCount == triangles * 3U &&
		m_gameSortedVertexBytes.size() == static_cast<size_t>(vertices) * m_gameVertexStride &&
		m_gameSortedIndexBytes.size() == triangles * 3U * sizeof(unsigned short))
	{
		// A streak has already set the view to identity. Reuse the billboard
		// snapshot only if it would preserve both live transforms bit for bit.
		LegacyBillboardSnapshot lease;
		if (const LegacyLogicalState *state = lease.TryAcquire(RenderMatrix4()))
		{
			const auto submit = begin ? rts::frame_timing::Capture::clock() : 0;
			const auto result = SubmitBoundCpuTriangles(command, *state, 0, 0, triangles * 3U);
			if (submit)
			{
				const auto end = rts::frame_timing::Capture::clock();
				if (end >= submit && submit >= begin)
				{
					++streakDrawTiming.samples;
					streakDrawTiming.drawTicks += end - begin;
					streakDrawTiming.submitTicks += end - submit;
				}
			}
			return result;
		}
	}
	// Rebinds, custom transforms, invalid state, and nested leases follow
	// the ordinary path without a second admission or a second draw.
	return ExecuteGameDrawOrDeviceCommand(command, GpuHandle(), RENDER_RESULT_OK);
}

bool NativeW3D2::TrySetPinnedRigidWorld(const rts::render::RenderMatrix4 &world)
{
	using namespace rts::render;
	// The positive proof includes live device readiness after an empty
	// completion poll. Leave seeding, diagnostics and errors to the full path.
	if (!m_resources.IsOwnerThread() || m_borrowedBackend ||
		!ReadyForPinnedCommand(false) || !HasTrackedLegacyPipelineState() ||
		!IsFiniteGameMatrix(world) || !TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values))
		return false;
	GameRigidDrawBatch::AdmissionDiagnostics::Increment(m_pinnedRigidWorlds);
	m_drawStreamBindings = false;
	return true;
}

#if defined(_M_X64) || defined(__x86_64__)
// Share a single light witness across first admissions and continuations.
static rts::render::MeshLaneLights::Result PublishMeshLaneLights(const rts::render::MeshLightEnvironment &lights,
	rts::render::MeshWorldStream *chain)
{
	static thread_local rts::render::MeshLaneLights cache;
	return cache.Publish(lights, chain);
}

// Keep the callback-capable admission path out of the streamed specialization.
template<bool Streaming, bool SkinIdentity, bool InPlace>
bool NativeW3D2::TrySetMeshLaneValues(const rts::render::MeshLightEnvironment *lights,
	const float (&values)[16], bool &lightsApplied, bool continuing, rts::render::MeshWorldStream *stream)
{
	using namespace rts::render;
	using Counter = GameRigidDrawBatch::AdmissionDiagnostics;
	static_assert(!InPlace || (Streaming && !SkinIdentity));
	if constexpr (Streaming) continuing = true;
	lightsApplied = false;
	if (!continuing && (!m_resources.IsOwnerThread() || m_borrowedBackend)) return false;
	Counter::Increment(m_laneVisits);
	// Continuations retain the concrete owner gate from an append, or
	// prove it here for this skin's empty barrier, without calls out.
	// Device failure and completions can still arrive between any two polls.
	if (!continuing && (!m_gameVertexBound || !m_gameIndexBound || m_rigidHintEnabled ||
		m_sortedReplayActive || m_sortedFlushFailed || m_sortedContextRestoreFailed ||
		!m_renderer.IsFrameOpen() || !HasTrackedLegacyPipelineState())) return false;
	const auto ready = [&](bool rigid) {
#if defined(RTS_RENDERER_HAS_D3D11)
		if constexpr (Streaming) return NativeW3DRenderer::PollOwnerView(stream->owner, rigid);
#endif
		return continuing ? m_renderer.ReadyWithoutThreadedService(rigid) :
			ReadyForPinnedCommand(false, rigid);
	};
	if (lights)
	{
		if (!ready(true)) return false;
		const auto published = PublishMeshLaneLights(*lights, Streaming && stream->chainLights ? stream : nullptr);
		if (published == MeshLaneLights::Declined) return false;
		lightsApplied = true;
		Counter::Increment(m_laneLights);
		if (published == MeshLaneLights::Reused) Counter::Increment(m_laneLightHits);
	}
	if (!ready(!lights)) return false;
	if constexpr (!SkinIdentity)
		if ((!InPlace || !stream->normalOrZero) &&
			!IsFiniteGameMatrixValues(values, Streaming ? &stream->normalOrZero : nullptr)) return false;
	// A finite but singular matrix still publishes. Instancing validation
	// belongs to the later draw, after its separate readiness poll.
	if constexpr (Streaming) stream->Publish(values);
	else if (!TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, values)) return false;
	if constexpr (!InPlace)
	{
		Counter::Increment(m_pinnedRigidWorlds);
		Counter::Increment(m_laneWorlds);
		if (continuing && !SkinIdentity) Counter::Increment(m_laneContinuations);
	}
	return true;
}

#if defined(RTS_RENDERER_HAS_D3D11) && !defined(_M_ARM64EC)
bool NativeW3D2::TrySetSkinWorld(const rts::render::MeshLightEnvironment *lights,
	bool &lightsApplied, bool &flushed)
{
	using namespace rts::render;
	// Prove the exact current queue before consuming the empty rigid
	// barrier. All other cases require ordinary flush and fresh leaf reads.
	const ThreadedRenderOwnerView *view = nullptr;
	if (!m_ownerStream || !NativeW3DRenderer::CheckCommandOwner(m_resources, view) ||
		!view || !m_renderer.SharesCommandOwner(view) || m_borrowedBackend ||
		!IsPinnedNativeGameRenderOwner(this) || !m_gameVertexBound || !m_gameIndexBound ||
		m_rigidHintEnabled || m_sortedReplayActive || m_sortedFlushFailed || m_sortedContextRestoreFailed ||
		!m_renderer.IsFrameOpen() || !HasTrackedLegacyPipelineState() ||
		m_deferredFailureSequence || m_asyncResourceFailure || !m_gameResourcesOperational ||
		m_activeRenderTargetKind != GAME_RENDER_TARGET_BACK_BUFFER ||
		m_rigidContextEpoch == ~static_cast<uint64_t>(0) || !m_rigidDrawBatch.TryFlushEmptyPrefix())
		return false;
	m_drawStreamBindings = false;
	++m_rigidContextEpoch;
	flushed = true;

	// Exactly CopyNativeAffineValues(Matrix3D(true)). The light and world
	// polls remain independent. The draw gets its own typed admission.
	static constexpr float identity[16] = {
		1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1
	};
	MeshWorldStream stream(*view);
	return TrySetMeshLaneValues<true, true>(lights, identity, lightsApplied, true, &stream);
}
#endif

bool NativeW3D2::TrySetMeshLane(const rts::render::MeshLightEnvironment *lights,
	const rts::render::RenderMatrix4 &world, bool &lightsApplied, bool continuing)
{
	return TrySetMeshLaneValues<false>(lights, world.values, lightsApplied, continuing, nullptr);
}

// A miss leaves the complete draw (including its poll) to Render_Rigid.
// Try the compact append first. Starts and promotions require the full
// packet and a separate proof that no callback or emission can occur.
template<bool Streaming, bool InPlace>
bool NativeW3D2::TryAppendLaneDraw(const void *geometry, const void *category,
	const rts::render::GameRigidDrawBatch::MeshTriangles &draw, const rts::render::MeshWorldStream *stream,
	bool sameBindings, const rts::render::ThreadedRenderOwnerView **nextView)
{
	using Counter = rts::render::GameRigidDrawBatch::AdmissionDiagnostics;
	const auto ready = [&] {
#if defined(RTS_RENDERER_HAS_D3D11)
		if constexpr (Streaming) return rts::render::NativeW3DRenderer::PollOwnerView(stream->owner, true);
#endif
		return m_renderer.ReadyWithoutThreadedService(true);
	};
	if (!geometry || !category || !draw.triangles || !draw.vertices ||
		m_rigidGeometry || m_rigidCategory || m_rigidContextEpoch == ~static_cast<uint64_t>(0))
		return false;
	const unsigned int count = m_rigidDrawBatch.Count();
	if (count && !ready()) return false;
	const auto geometryId = reinterpret_cast<uintptr_t>(geometry);
	const auto categoryId = reinterpret_cast<uintptr_t>(category);
	bool streamed = false;
#if defined(RTS_RENDERER_HAS_D3D11) && !defined(_M_ARM64EC)
	if (count && sameBindings && (Streaming || m_renderer.BorrowMeshOwnerView()))
		streamed = m_rigidDrawBatch.TryStreamLane<Streaming, InPlace>(draw, m_rigidContextEpoch,
			geometryId, categoryId, stream);
	// Only the clean store can extend a borrow. In particular, neither
	// packet promotion nor a fallback with a new snapshot carries it.
	if constexpr (Streaming)
		if (streamed && nextView) *nextView = &stream->owner;
	if constexpr (InPlace)
		if (streamed)
		{
			// The same live bindings remain valid. Base vertex changes are
			// observable immediately, unlike the private page diagnostics.
			m_gameIndexBaseVertex = static_cast<int>(draw.baseVertex);
			return true;
		}
#endif
	if (!count || (!streamed && !m_rigidDrawBatch.TryAppendMeshTriangles(draw, CurrentMeshBindings(),
		m_rigidContextEpoch, geometryId, categoryId, nullptr, true, stream)))
	{
#if defined(RTS_RENDERER_HAS_D3D11) && !defined(_M_ARM64EC)
		static const bool pack = rts::performance::UseNativeDefaults() &&
			rts::performance::IsOne(rts::performance::Option("RTS_RIGID_PACK"));
		if (!pack || !TryPackLaneDraw(geometry, category, draw)) return false;
#else
		return false;
#endif
	}
	else Counter::Increment(m_pinnedRigidAppends);
	// Only a successful non-emitting append can prove the next leaf's
	// bindings, and only while GameRigidMeshScope retains this same pin.
	m_drawStreamBindings = true;
	m_gameIndexBaseVertex = static_cast<int>(draw.baseVertex);
	Counter::Increment(m_joinedRigidDraws);
	Counter::Increment(m_laneAppends);
	return true;
}

void NativeW3D2::CountPageWorlds(unsigned int count)
{
	using Counter = rts::render::GameRigidDrawBatch::AdmissionDiagnostics;
	Counter::Add(m_pinnedRigidWorlds, count);
	Counter::Add(m_laneWorlds, count);
	Counter::Add(m_laneContinuations, count);
}

void NativeW3D2::FinishRigidPage(unsigned int narrow, unsigned int colored)
{
	using Counter = rts::render::GameRigidDrawBatch::AdmissionDiagnostics;
	const unsigned int count = narrow + colored;
	CountPageWorlds(count);
	Counter::Add(m_pinnedRigidAppends, count);
	Counter::Add(m_joinedRigidDraws, count);
	Counter::Add(m_laneAppends, count);
	m_rigidDrawBatch.AccountPage(narrow, colored);
}

#if defined(RTS_RENDERER_HAS_D3D11) && !defined(_M_ARM64EC)
static bool RigidLightChainEnabled()
{
	static const bool enabled = rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(std::getenv("RTS_LIGHT_CHAIN"));
	return enabled;
}

// The previous streamed append under this pin proved PageSlot's category,
// epoch and prefix checks. Only the count can advance while this run owns
// the view. Every leaf still publishes its light, world and draw separately.
bool NativeW3D2::WriteRigidPageSlot(const rts::render::MeshLightEnvironment *lights,
	const Matrix3D &world, bool &lightsApplied, const void *geometry, const void *category,
	const rts::render::GameRigidDrawBatch::MeshTriangles &draw, bool &appended,
	const rts::render::ThreadedRenderOwnerView *&view, unsigned int *page)
{
	using namespace rts::render;
	auto &batch = m_rigidDrawBatch;
	auto &slot = batch.m_worlds[batch.Count()];
	assert(batch.PageSlot(m_rigidContextEpoch, reinterpret_cast<uintptr_t>(category)) == &slot);
	MeshWorldStream stream(*view, RigidLightChainEnabled());
	view = nullptr;
	appended = false;
	// Exactly the twelve source lanes plus the known (0,0,0,1)
	// affine column. Exceptional bits still take the original scalar
	// finite test after lighting and the world readiness poll.
	using matrix_lanes::ExceptionalMatrixLanes;
	const __m128i rare = _mm_or_si128(ExceptionalMatrixLanes(&world[0].X),
		_mm_or_si128(ExceptionalMatrixLanes(&world[1].X), ExceptionalMatrixLanes(&world[2].X)));
	stream.normalOrZero = _mm_movemask_epi8(rare) == 0;
	CopyNativeAffineValues(world, slot.values);
	if (!TrySetMeshLaneValues<true, false, true>(lights, slot.values, lightsApplied, true, &stream))
		return false;
	appended = TryAppendLaneDraw<true, true>(geometry, category, draw, &stream, true, &view);
	if (view) ++page[batch.m_packet.vertexStride == 32 ? 0 : 1];
	else CountPageWorlds(1); // Includes a promotion or a world-only result.
	return true;
}
#endif

// The return value retires only the world. Only a successful append can
// authorize the next continuation. No world proof survives this call.
bool NativeW3D2::TrySetAndAppendMeshLane(const rts::render::MeshLightEnvironment *lights,
	const Matrix3D &world, bool &lightsApplied, bool continuing, const void *geometry, const void *category,
	const rts::render::GameRigidDrawBatch::MeshTriangles &draw, bool &appended,
	const rts::render::ThreadedRenderOwnerView **categoryView, unsigned int *page)
{
	appended = false;
	bool sameBindings = false;
#if defined(RTS_RENDERER_HAS_D3D11) && !defined(_M_ARM64EC)
	// Only TryStreamLane, with both options enabled under this same pin,
	// can extend a borrow. Consume it before any possible fallback.
	const auto *view = categoryView ? *categoryView : nullptr;
	const bool extend = view && continuing && m_drawStreamBindings;
	if (extend && page &&
		m_rigidDrawBatch.PageSlot(m_rigidContextEpoch, reinterpret_cast<uintptr_t>(category)))
		return WriteRigidPageSlot(lights, world, lightsApplied, geometry, category, draw, appended,
			*categoryView, page);
	if (categoryView) *categoryView = nullptr;
	bool chain = false;
	if (extend)
	{
		sameBindings = true;
		chain = RigidLightChainEnabled();
	}
	else
	{
		static const bool drawStream = rts::performance::UseNativeDefaults() &&
			rts::performance::IsOne(rts::performance::Option("RTS_DRAW_STREAM"));
		if (drawStream && continuing)
		{
			// A command between leaves also invalidates the pin's fast
			// admission. Re-check every owner and binding condition on a miss.
			continuing = sameBindings = m_drawStreamBindings;
		}
		static const bool enabled = rts::performance::UseNativeDefaults() &&
			rts::performance::IsOne(rts::performance::Option("RTS_WORLD_STREAM"));
		view = enabled && continuing ? m_renderer.BorrowMeshOwnerView() : nullptr;
	}
	if (view)
	{
		rts::render::MeshWorldStream stream(*view, chain);
		float values[16];
		rts::render::CopyNativeAffineValues(world, values);
		if (!TrySetMeshLaneValues<true>(lights, values, lightsApplied, true, &stream)) return false;
		appended = TryAppendLaneDraw<true>(geometry, category, draw, &stream, sameBindings, categoryView);
		return true;
	}
#endif
	rts::render::RenderMatrix4 converted;
	rts::render::CopyNativeAffine(world, &converted);
	if (!TrySetMeshLane(lights, converted, lightsApplied, continuing)) return false;
	appended = TryAppendLaneDraw<false>(geometry, category, draw, nullptr, sameBindings);
	return true;
}

namespace rts { namespace render {

#if !defined(_M_ARM64EC)
GameRigidMeshScope::SkinResult GameRigidMeshScope::PrepareSkin(
	const MeshLightEnvironment *lights, bool &lightsApplied)
{
	lightsApplied = false;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	if (!m_native)
	{
		auto *owner = m_pin.Get();
		if (!owner || typeid(*owner) != typeid(NativeW3D2)) return SkinResult::Bypass;
		m_native = static_cast<NativeW3D2 *>(owner);
	}
	bool flushed = false;
	if (m_native->TrySetSkinWorld(lights, lightsApplied, flushed)) return SkinResult::World;
	return flushed ? SkinResult::Flushed : SkinResult::Bypass;
#else
	return SkinResult::Bypass;
#endif
}

GameRigidMeshScope::SkinResult GameRigidMeshScope::SubmitSkin(unsigned int baseVertex,
	unsigned short startIndex, unsigned short triangles, unsigned short minVertex, unsigned short vertices)
{
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	// Only called immediately after PrepareSkin returned World.
	// Mirror DrawGameMeshTriangles while this exact owner is pinned. A
	// completion can run here, with the active task already unlinked.
	rts::frame_timing::SampledScope timing(rts::frame_timing::RendererNativeSubmitCommandSampled64);
	const auto submitted = m_native->IsReadyForPinnedRendering() ?
		m_native->SubmitTypedMesh(baseVertex, startIndex, triangles, minVertex, vertices) :
		NativeW3D2::TypedMeshResult{RENDER_RESULT_INVALID_ARGUMENT, false};
	if (submitted.result != RENDER_RESULT_OK) m_native->RecordGameFailure(submitted.result);
	return submitted.written ? SkinResult::Written : SkinResult::Submitted;
#else
	return SkinResult::Bypass;
#endif
}
#endif

unsigned int GameRigidMeshScope::CategoryRun::FinishPage(GameRigidMeshScope &scope)
{
	const unsigned int count = direct[0] + direct[1];
	if (count) scope.m_native->FinishRigidPage(direct[0], direct[1]);
	direct[0] = direct[1] = 0;
	view = nullptr;
	page = false;
	return count;
}

#if !defined(_M_ARM64EC)
GameRigidMeshScope::LaneResult GameRigidMeshScope::TryRunDraw(
	const MeshLightEnvironment *lights, const Matrix3D &world, bool &lightsApplied, CategoryRun &run)
{
#if defined(RTS_RENDERER_HAS_D3D11)
	// A clean store is the only source of run.view. The category loop
	// makes only direct reads and a non-final release between such stores.
	// Capacity, service and promotion take the full path to establish a
	// fresh proof. No command has been attempted at that point.
	if (run.view && run.page && m_laneContinues && m_native->m_drawStreamBindings &&
		m_native->m_rigidDrawBatch.Count() && m_native->m_rigidDrawBatch.Count() < RENDER_RIGID_INSTANCE_MAX)
	{
		if (!m_native->WriteRigidPageSlot(lights, world, lightsApplied, run.geometry, run.category,
			{run.baseVertex, run.startIndex, run.triangles, run.minVertex, run.vertices},
			m_laneContinues, run.view, run.direct)) return LaneResult::Declined;
		return m_laneContinues ? LaneResult::Appended : LaneResult::World;
	}
#endif
	return TryCategoryDraw(lights, world, lightsApplied, run);
}
#endif

GameRigidMeshScope::LaneResult GameRigidMeshScope::TryCategoryDraw(
	const MeshLightEnvironment *lights, const Matrix3D &world, bool &lightsApplied, CategoryRun &run)
{
	// Only the callback-free category loop may retain a concrete view
	// between leaves. Poll every command and validate each range anew.
	if (m_laneContinues)
	{
		if (!m_native->TrySetAndAppendMeshLane(lights, world, lightsApplied, true, run.geometry, run.category,
			{run.baseVertex, run.startIndex, run.triangles, run.minVertex, run.vertices},
			m_laneContinues, &run.view, run.page ? run.direct : nullptr))
			return LaneResult::Declined;
		return m_laneContinues ? LaneResult::Appended : LaneResult::World;
	}
	run.view = nullptr;
	return TryLaneDraw(lights, world, lightsApplied, run.geometry, run.category,
		run.baseVertex, run.startIndex, run.triangles, run.minVertex, run.vertices);
}

GameRigidMeshScope::LaneResult GameRigidMeshScope::TryLaneDraw(
	const MeshLightEnvironment *lights, const Matrix3D &world, bool &lightsApplied,
	const void *geometry, const void *category, unsigned int baseVertex,
	unsigned short startIndex, unsigned short triangles, unsigned short minVertex, unsigned short vertices)
{
	lightsApplied = false;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	const bool continuing = m_laneContinues;
	m_laneContinues = false;
	if (!continuing)
	{
		auto *owner = m_pin.Get();
		if (!owner || typeid(*owner) != typeid(NativeW3D2)) return LaneResult::Declined;
		// First admission in TrySetMeshLane checks resource ownership,
		// excludes borrowed devices and requires an empty threaded poll.
		m_native = static_cast<NativeW3D2 *>(owner);
		m_meshLane = m_joinDraw = true;
	}
	if (!m_native->TrySetAndAppendMeshLane(lights, world, lightsApplied, continuing,
		geometry, category, {baseVertex, startIndex, triangles, minVertex, vertices}, m_laneContinues))
		return LaneResult::Declined;
	return m_laneContinues ? LaneResult::Appended : LaneResult::World;
#else
	return LaneResult::Declined;
#endif
}

} }
#endif

static rts::render::GameRenderCommand MeshCommand(unsigned int baseVertex,
	unsigned short startIndex, unsigned short triangles, unsigned short minVertex,
	unsigned short vertices)
{
	using namespace rts::render;
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES;
	command.value0 = startIndex;
	command.value1 = triangles;
	command.value2 = minVertex;
	command.value3 = vertices;
	command.value4 = baseVertex;
	return command;
}

#if defined(RTS_RENDERER_HAS_D3D11) && !defined(_M_ARM64EC) && (defined(_M_X64) || defined(__x86_64__))
bool NativeW3D2::TryPackLaneDraw(const void *geometry, const void *category,
	const rts::render::GameRigidDrawBatch::MeshTriangles &draw)
{
	using namespace rts::render;
	if (m_rigidDrawBatch.Count() == RENDER_RIGID_INSTANCE_MAX ||
		m_rigidDrawBatch.Emitting() || m_rigidDrawBatch.Failure() != RENDER_RESULT_OK ||
		draw.baseVertex > static_cast<unsigned int>(INT_MAX) || draw.triangles > UINT_MAX / 3U)
		return false;
	// The light/world sequence proved the pinned, owned backend. A proxy
	// can forward threadedDevice() and still call out. Only the concrete
	// queue view proves the sink's range queries are atomic reads.
	const auto *view = m_renderer.BorrowMeshOwnerView();
	if (!view || !NativeW3DRenderer::PollOwnerView(*view, true)) return false;
	LegacyShadowSnapshot snapshot;
	const LegacyLogicalState *state = snapshot.TryAcquire();
	if (!state) return false;
	NativeDrawPacket packet;
	// Construct the same triangle-list packet without a command envelope.
	// Defer changing the retained base until the draw is actually consumed.
	FillBoundIndexedBindings(packet, *state);
	packet.topology = RENDER_PRIMITIVE_TRIANGLE_LIST;
	rigid_instancing_detail::ApplyRange(packet, {draw.vertices, draw.minVertex, draw.minVertex,
		draw.triangles * 3U, draw.startIndex, static_cast<int>(draw.baseVertex)});
	NativeRigidDrawSink sink(*this);
	return m_rigidDrawBatch.TryPackLane(sink, packet, *state, m_rigidContextEpoch,
		reinterpret_cast<uintptr_t>(geometry), reinterpret_cast<uintptr_t>(category));
}
#endif

bool NativeW3D2::TryAppendPinnedRigidMesh(const void *geometry, const void *category,
	unsigned int baseVertex, unsigned short startIndex, unsigned short triangles,
	unsigned short minVertex, unsigned short vertices)
{
	// This is a separate command from the transform. Accept only on the owned
	// threaded renderer with no outstanding hint, no callback and a live prefix.
	// Query capabilities only after proving live threaded admission. Never reuse
	// a successful world admission across the caller's task/range reads.
	if (!m_resources.IsOwnerThread() || m_borrowedBackend || !geometry || !category ||
		m_rigidHintEnabled || m_rigidGeometry || m_rigidCategory ||
		!m_rigidDrawBatch.Count() || !m_gameVertexBound || !m_gameIndexBound ||
		m_sortedReplayActive || m_sortedFlushFailed || m_sortedContextRestoreFailed ||
		m_rigidContextEpoch == ~static_cast<uint64_t>(0) || !m_renderer.IsFrameOpen() ||
		!ReadyForPinnedCommand(false) || !m_renderer.SupportsRigidInstancing())
		return false;

	// A null sink forbids promotion or emission. No callback can observe an
	// intermediate hint. On a miss the caller begins and retires it normally.
	if (!AppendBoundRigidMesh(MeshCommand(baseVertex, startIndex, triangles, minVertex, vertices),
		reinterpret_cast<uintptr_t>(geometry), reinterpret_cast<uintptr_t>(category), nullptr))
		return false;
	rts::render::GameRigidDrawBatch::AdmissionDiagnostics::Increment(m_pinnedRigidAppends);
	return true;
}

bool NativeW3D2::TrySubmitJoinedRigidMesh(const void *geometry, const void *category,
	unsigned int baseVertex, unsigned short startIndex, unsigned short triangles,
	unsigned short minVertex, unsigned short vertices, bool meshLane)
{
	using namespace rts::render;
	// Only GameRigidMeshScope on the exact concrete owner enters here.
	// World submission and the intervening mesh getters may call out. Read
	// the live bindings, ownership, completion queue and capability anew.
	if (!m_resources.IsOwnerThread() || m_borrowedBackend || !geometry || !category ||
		!vertices || !triangles || baseVertex > static_cast<unsigned int>(INT_MAX) ||
		m_rigidHintEnabled || m_rigidGeometry || m_rigidCategory ||
		!m_gameVertexBound || !m_gameIndexBound || m_sortedReplayActive ||
		m_sortedFlushFailed || m_sortedContextRestoreFailed ||
		m_rigidContextEpoch == ~static_cast<uint64_t>(0) || !m_renderer.IsFrameOpen() ||
		!ReadyForPinnedCommand(false, true))
		return false;

	// No callbacks between the empty poll and admission. A null sink can
	// only extend a compatible prefix, never emit it or probe promotion.
	const uintptr_t geometryId = reinterpret_cast<uintptr_t>(geometry);
	const uintptr_t categoryId = reinterpret_cast<uintptr_t>(category);
	m_drawStreamBindings = false;
	GameRigidDrawBatch::AdmissionDiagnostics::Increment(m_joinedRigidDraws);
	if (m_rigidDrawBatch.Count() &&
		m_rigidDrawBatch.TryAppendMeshTriangles({baseVertex, startIndex, triangles, minVertex, vertices},
			CurrentMeshBindings(), m_rigidContextEpoch, geometryId, categoryId, nullptr, meshLane))
	{
		m_gameIndexBaseVertex = static_cast<int>(baseVertex);
		GameRigidDrawBatch::AdmissionDiagnostics::Increment(m_pinnedRigidAppends);
		return true;
	}

	// Prefix start or change. The successful admission established Begin's
	// conditions. Install its hint before any possible promotion, emission
	// or fallback, including the original nested failure-command scopes.
	m_rigidGeometry = geometryId;
	m_rigidCategory = categoryId;
	m_rigidHintEnabled = true;
	struct RetireHint
	{
		NativeW3D2 &owner;
		~RetireHint() { owner.EndGameRigidDrawScope(); }
	} retire{*this};
	RenderResult result;
	{
		const GameRenderCommand command = MeshCommand(baseVertex, startIndex, triangles, minVertex, vertices);
		GameRenderCommandFailureScope failureCommandScope(&command);
		result = SubmitAdmittedMesh(command);
	}
	if (result != RENDER_RESULT_OK) RecordGameFailure(result);
	return true;
}

rts::render::RenderResult NativeW3D2::SubmitGameMesh(unsigned int baseVertex,
	unsigned short startIndex, unsigned short triangles, unsigned short minVertex,
	unsigned short vertices)
{
	return SubmitTypedMesh(baseVertex, startIndex, triangles, minVertex, vertices).result;
}

NativeW3D2::TypedMeshResult NativeW3D2::SubmitTypedMesh(unsigned int baseVertex,
	unsigned short startIndex, unsigned short triangles, unsigned short minVertex,
	unsigned short vertices)
{
	using namespace rts::render;
	const GameRenderCommand command = MeshCommand(baseVertex, startIndex, triangles, minVertex, vertices);
	GameRenderCommandFailureScope failureCommandScope(&command);
	TypedCommandPin admission{false};
	const RenderResult admitted = AdmitTypedGameCommand<false, true>(&admission);
	if (admitted != RENDER_RESULT_OK)
		return {admitted, false};
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	// Only this typed call guarantees a mesh triangle list and 16-bit
	// counts. Re-read the hint and bindings after completion service.
	static const bool stream = rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(rts::performance::Option("RTS_MESH_STATE_STREAM"));
	if (stream && !m_rigidHintEnabled && m_gameVertexBound && m_gameIndexBound &&
		baseVertex <= static_cast<unsigned int>(INT_MAX) && triangles && vertices &&
		!m_sortedReplayActive && !m_sortedFlushFailed && !m_sortedContextRestoreFailed)
	{
		m_gameIndexBaseVertex = static_cast<int>(baseVertex);
		// Capture can emit a pending rigid prefix and service nested draws.
		// Leave the rigid lease and its queue proofs entirely untouched.
		LegacyMeshSnapshot mesh;
		const LegacyLogicalState *state = mesh.TryAcquire();
		if (m_measureMeshState)
		{
			GameRigidDrawBatch::AdmissionDiagnostics::Increment(
				!state ? m_meshFallback : mesh.FullCopy() ? m_meshFull : m_meshPartial);
			if (state && mesh.PatchedTextureStages())
				GameRigidDrawBatch::AdmissionDiagnostics::Increment(m_mapperPatchedMeshes);
		}
		if (state)
		{
			RenderResult result = RENDER_RESULT_INVALID_ARGUMENT;
			bool handled = false;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
			// Keep the ordinary Capture barrier for every pending, failed or
			// emitting prefix. Only a concrete owner that passed the original
			// empty completion poll can lend bindings without a packet copy.
			static const bool writer = rts::performance::IsOne(rts::performance::Option("RTS_MESH_WRITER"));
			if (writer)
			{
				if (admission.pinned && !m_borrowedBackend && typeid(*this) == typeid(NativeW3D2) &&
					!m_rigidDrawBatch.Count() && !m_rigidDrawBatch.Emitting() &&
					m_rigidDrawBatch.Failure() == RENDER_RESULT_OK &&
					m_gameResourcesOperational && m_activeRenderTargetKind == GAME_RENDER_TARGET_BACK_BUFFER)
				{
					const RenderRigidRange range = {vertices, minVertex, minVertex, triangles * 3U,
						startIndex, m_gameIndexBaseVertex};
					handled = m_renderer.TryWriteMesh(m_resources, *state, CurrentMeshBindings(), range, result);
				}
				if (m_measureMeshState)
					GameRigidDrawBatch::AdmissionDiagnostics::Increment(!handled ? m_meshWriterMiss :
						result == RENDER_RESULT_OK ? m_meshWritten : m_meshWriterFailed);
			}
#endif
			if (!handled)
			{
				NativeDrawPacket packet;
				FillBoundIndexedPacket(packet, command, triangles * 3U, *state);
				result = CaptureBoundIndexedPacket(*state, packet);
			}
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, "NativeW3D2::SubmitGameMesh", __LINE__);
			// Only the direct writer proved uncompressed packet capacity
			// without growth, completion service or packet publication.
			return {result, handled && result == RENDER_RESULT_OK};
		}
	}
#endif
	return {SubmitAdmittedMesh(command), false};
}

rts::render::RenderResult NativeW3D2::ReadGameTransform(unsigned int slot,
	rts::render::RenderMatrix4 &matrix)
{
	using namespace rts::render;
	GameRenderCommandFailureScope failureCommandScope(0);
	TypedCommandPin command{slot == LEGACY_TRANSFORM_VIEW};
	const RenderResult admitted = AdmitTypedGameCommand<true, true>(&command);
	if (admitted != RENDER_RESULT_OK)
		return admitted;
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (command.direct && m_billboardLane.measure) ++m_billboardLane.views;
#endif
	return ReadAdmittedGameTransform(slot, matrix);
}

rts::render::RenderResult NativeW3D2::ReadAdmittedGameTransform(unsigned int slot,
	rts::render::RenderMatrix4 &matrix)
{
	using namespace rts::render;
	if (slot >= LEGACY_TRANSFORM_COUNT)
	{
		RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (!GetTrackedLegacyTransform(static_cast<LegacyTransformSlot>(slot), &matrix))
	{
		RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
		return RENDER_RESULT_FAILED;
	}
	return RENDER_RESULT_OK;
}

rts::render::RenderResult NativeW3D2::BindGameTexture(unsigned int stage,
	rts::render::GameRenderHandle handle)
{
	using namespace rts::render;
	GameRenderCommandFailureScope failureCommandScope(0);
	const RenderResult admitted = AdmitTypedGameCommand<false>();
	if (admitted != RENDER_RESULT_OK)
		return admitted;
	return BindAdmittedGameTexture(stage, handle);
}

rts::render::RenderResult NativeW3D2::BindAdmittedGameTexture(unsigned int stage,
	rts::render::GameRenderHandle handle, const TypedCommandPin *command)
{
	using namespace rts::render;
	const GpuHandle texture = ToGameGpuHandle(handle);
	const auto valid = [&] {
#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11)
		if (command && command->continued)
		{
			if (m_billboardLane.measure && m_billboardLane.fusion) ++m_billboardLane.fusedBinds;
			return m_resources.IsValidOnView(texture, *command->continued);
		}
#else
		(void)command;
#endif
		return m_resources.IsValid(texture);
	};
	if (!IsWellFormedGameHandle(handle) || stage >= LEGACY_TEXTURE_STAGE_COUNT ||
		(texture.isValid() && !valid()))
	{
		RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	m_gameTextures[stage] = texture;
	if (!TrackLegacyTexturePresence(stage, texture.isValid()))
	{
		RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	return RENDER_RESULT_OK;
}

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
rts::render::RenderResult NativeW3D2::SamplePointQueue(unsigned int triangles, unsigned int vertices,
	const rts::render::GameSortedIndexedTrianglesUPData &data, const TypedCommandPin &command)
{
	// Both direct paths have admitted this exact declaration. Measure the
	// same post-poll interval in either mode, including a declined append.
	const auto calibration = rts::frame_timing::Capture::clock();
	const auto begin = rts::frame_timing::Capture::clock();
	const auto result = QueueGameSortedIndexedUP(triangles, vertices, 44U, rts::render::GAME_VERTEX_XYZNDUV2,
		data, true, &command);
	const auto end = rts::frame_timing::Capture::clock();
	if (calibration && begin >= calibration && end >= begin)
	{
		++m_billboardLane.samples;
		m_billboardLane.queueTicks += end - begin;
		m_billboardLane.clockTicks += begin - calibration;
	}
	return result;
}
#endif

rts::render::RenderResult NativeW3D2::DrawGameSortedIndexedUP(unsigned int triangles,
	unsigned int vertices, unsigned int stride, unsigned int format,
	const rts::render::GameSortedIndexedTrianglesUPData &data, bool snapshotView)
{
	using namespace rts::render;
	GameRenderCommandFailureScope failureCommandScope(0);
	TypedCommandPin command{snapshotView && format == GAME_VERTEX_XYZNDUV2 && stride == 44U};
	const RenderResult admitted = AdmitTypedGameCommand<true, true>(&command);
	if (admitted != RENDER_RESULT_OK)
		return admitted;
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (command.direct && m_billboardLane.RecordDraw())
		return SamplePointQueue(triangles, vertices, data, command);
#endif
	return QueueGameSortedIndexedUP(triangles, vertices, stride, format, data, snapshotView, &command);
}

#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11)
// A facade readiness observation and the ensuing admission may share
// owner affinity on the same pin. Both backend observations remain live.
// A nonempty or failed prefix still needs the ordinary flush and its
// post-callback checks. The fallback consumes only the readiness check.
template<bool FlushRigid, class Submit>
rts::render::RenderResult NativeW3D2::DispatchPinned(bool eligible, Submit submit, bool fuseBind,
	const rts::render::ThreadedRenderOwnerView **next, const rts::render::ThreadedRenderOwnerView *previous)
{
	using namespace rts::render;
	if (next) *next = nullptr;
	const ThreadedRenderOwnerView *view = nullptr;
#if defined(_CPPRTTI) || defined(__cpp_rtti)
	if ((m_typedState || fuseBind || ((next || previous) && m_billboardLane.warm)) &&
		eligible && (!FlushRigid || m_billboardLane.enabled) &&
		&typeid(*this) == &typeid(NativeW3D2))
	{
		if (previous && m_billboardLane.warm && m_renderer.SharesCommandOwner(previous))
		{
			view = previous;
			if (m_billboardLane.measure) ++m_billboardLane.warmDraws;
		}
		else view = PreparePinnedView();
	}
#endif
	if (!(view ? ReadyFromView(*view) : IsReadyForRendering()))
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (!view || (FlushRigid && (m_rigidContextEpoch == ~static_cast<uint64_t>(0) ||
		!m_rigidDrawBatch.TryFlushEmptyPrefix())))
		return submit(nullptr);

	GameRenderCommandFailureScope failure(0);
	m_drawStreamBindings = false;
	TypedCommandPin command{true};
	RenderResult result = RENDER_RESULT_OK;
	if constexpr (FlushRigid)
	{
		result = AdmitEmptyBillboard(*view, command);
		// A serviced completion (even a successful one) invalidates the
		// admitted view. Never lend it to a fallback or a later command.
		if (command.direct && m_billboardLane.continuePoints) command.continued = view;
		if (!command.direct && m_measureMeshState)
			GameRigidDrawBatch::AdmissionDiagnostics::Increment(m_typedCounts.services);
	}
	else if (!NativeW3DRenderer::PollOwnerView(*view, false))
	{
		if (m_measureMeshState) GameRigidDrawBatch::AdmissionDiagnostics::Increment(m_typedCounts.services);
		result = ServiceTypedGameCommand();
	}
	else if (fuseBind)
		command.continued = view;
	if (result != RENDER_RESULT_OK) return result;
	result = submit(&command);
	// Only the non-calling GET_VIEW and texture bind can produce a view.
	// A serviced poll, failed command or ordinary admission never lends one.
	if (next && m_billboardLane.warm && result == RENDER_RESULT_OK &&
		(FlushRigid ? command.direct : command.continued != nullptr))
	{
		*next = view;
		if (m_billboardLane.measure)
			++(FlushRigid ? m_billboardLane.warmViews : m_billboardLane.warmBinds);
	}
	return result;
}

rts::render::RenderResult NativeW3D2::ReadPinnedBillboardView(rts::render::RenderMatrix4 &matrix,
	const rts::render::ThreadedRenderOwnerView **next)
{
	using namespace rts::render;
	return DispatchPinned<true>(true, [&](TypedCommandPin *command) {
		if (!command) return ReadGameTransform(GAME_TRANSFORM_VIEW, matrix);
		if (m_measureMeshState) GameRigidDrawBatch::AdmissionDiagnostics::Increment(m_typedCounts.views);
		if (command->direct && m_billboardLane.measure) ++m_billboardLane.views;
		return ReadAdmittedGameTransform(GAME_TRANSFORM_VIEW, matrix);
	}, false, next);
}

bool NativeW3D2::TryApplyPinnedBillboardShader(unsigned bits, bool inverted, bool &published)
{
	return TryApplyWarmShader(bits, inverted, published, nullptr);
}

bool NativeW3D2::TryApplyWarmShader(unsigned bits, bool inverted, bool &published,
	const rts::render::ThreadedRenderOwnerView *previous)
{
	using namespace rts::render;
#if defined(_CPPRTTI) || defined(__cpp_rtti)
	const bool warm = previous && m_billboardLane.warm && m_renderer.SharesCommandOwner(previous);
	if ((!warm && !m_billboardLane.fusion) || &typeid(*this) != &typeid(NativeW3D2)) return false;
	const auto *view = warm ? previous : PreparePinnedView();
	if (!view || m_rigidContextEpoch == ~static_cast<uint64_t>(0) ||
		m_rigidDrawBatch.Count() || m_rigidDrawBatch.Emitting() ||
		m_rigidDrawBatch.Failure() != RENDER_RESULT_OK)
		return false;

	// These two shader setters do not poll completions. Only an empty
	// cull barrier can share the command owner. The backend can still
	// change independently, so keep all five readiness observations.
	if (m_billboardLane.measure)
	{
		if (warm) ++m_billboardLane.warmShaders;
		if (m_billboardLane.fusion) ++m_billboardLane.fusedShaders;
	}
	published = false;
	if (!ReadyFromView(*view)) return true; // IsInitialized
	if (!ReadyFromView(*view)) return true; // IsOperational before the cull command

	// No callbacks between the prefix test above and this empty flush.
	// Use the same epoch, binding invalidation and prefix retirement as
	// SetGameShaderCullInverted. A later failure must not undo the cull.
	m_drawStreamBindings = false;
	if (!m_rigidDrawBatch.TryFlushEmptyPrefix())
	{
		// Retain the ordinary continuation even if the prefix policy changes.
		const auto cull = SetGameShaderCullInverted(inverted);
		if (cull != RENDER_RESULT_OK) RecordGameFailure(cull);
		else if (IsReadyForPinnedRendering())
		{
			const auto shader = ApplyGameShaderBits(bits);
			if (shader != RENDER_RESULT_OK) RecordGameFailure(shader);
			else published = true;
		}
		return true;
	}
	++m_rigidContextEpoch;
	const auto reject = [&](const char *setter) {
		// Match the setter and the facade's separate failure publications.
		RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, setter, __LINE__);
		RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
		return true;
	};
	if (!ReadyFromView(*view)) return reject("NativeW3D2::SetGameShaderCullInverted");
	m_gameShaderCullInverted = inverted;
	TrackNativeFrontFaceIfValid(!inverted);
	if (!ReadyFromView(*view)) return true; // IsReadyForPinnedRendering before the bits command
	if (!ReadyFromView(*view) || !TryTrackNativeShaderBits(bits, !inverted))
		return reject("NativeW3D2::ApplyGameShaderBits");
	published = true;
	return true;
#else
	(void)bits; (void)inverted; (void)published; (void)previous;
	return false;
#endif
}

rts::render::RenderResult NativeW3D2::BindPinnedTexture(unsigned int stage,
	rts::render::GameRenderHandle handle, bool effect, const rts::render::ThreadedRenderOwnerView **next)
{
	using namespace rts::render;
	if (next) *next = nullptr;
	const bool warm = next && effect && !stage && m_billboardLane.warm;
	return DispatchPinned<false>(true, [&](TypedCommandPin *command) {
		if (!command) return BindGameTexture(stage, handle);
		if (m_measureMeshState) GameRigidDrawBatch::AdmissionDiagnostics::Increment(m_typedCounts.binds);
		return BindAdmittedGameTexture(stage, handle, command);
	}, warm || (effect && !stage && m_billboardLane.fusion), warm ? next : nullptr);
}

rts::render::RenderResult NativeW3D2::SubmitPinnedBillboard(unsigned int triangles,
	unsigned int vertices, unsigned int stride, unsigned int format,
	const rts::render::GameSortedIndexedTrianglesUPData &data)
{
	return SubmitWarmBillboard(triangles, vertices, stride, format, data, nullptr);
}

rts::render::RenderResult NativeW3D2::SubmitWarmBillboard(unsigned int triangles,
	unsigned int vertices, unsigned int stride, unsigned int format,
	const rts::render::GameSortedIndexedTrianglesUPData &data,
	const rts::render::ThreadedRenderOwnerView *previous)
{
	using namespace rts::render;
	return DispatchPinned<true>(format == GAME_VERTEX_XYZNDUV2 && stride == 44U, [&](TypedCommandPin *command) {
		if (!command) return DrawGameSortedIndexedUP(triangles, vertices, stride, format, data, true);
		if (m_measureMeshState) GameRigidDrawBatch::AdmissionDiagnostics::Increment(m_typedCounts.draws);
		if (command->direct && m_billboardLane.RecordDraw())
			return SamplePointQueue(triangles, vertices, data, *command);
		return QueueGameSortedIndexedUP(triangles, vertices, stride, format, data, true, command);
	}, false, nullptr, previous);
}
#endif

rts::render::RenderResult NativeW3D2::SetGameLightEnvironmentSnapshot(
	const rts::render::RenderFloat4 &ambient,
	const rts::render::LegacyLightState (&lights)[rts::render::LEGACY_LIGHT_COUNT])
{
	using namespace rts::render;
	GameRenderCommandFailureScope failureCommandScope(0);
	const RenderResult admitted = AdmitTypedGameCommand<false>();
	if (admitted != RENDER_RESULT_OK)
		return admitted;
	if (!IsFiniteGameColor(ambient))
	{
		RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	TrackValidatedLegacyLightEnvironment(ambient, lights);
	return RENDER_RESULT_OK;
}
#endif

rts::render::RenderResult NativeW3D2::BeginGameRigidDrawScope(
	const void *geometry, const void *category)
{
	if (!m_resources.IsOwnerThread())
		return rts::render::RENDER_RESULT_UNSUPPORTED;
	m_drawStreamBindings = false;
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
	m_drawStreamBindings = false;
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
#ifdef _WIN64
	const char *directory = getenv("RTS_PRODUCER_CPU_PHASE_DIR");
	if (directory && *directory)
	{
		using Boundaries = rts::render::GameRigidDrawBatch::BoundaryStats;
		const auto &stats = m_rigidDrawBatch.Boundaries();
		const char *names[] = { "barrier", "excluded", "capacity", "epoch", "category",
			"geometry", "packet", "pipeline", "material", "ambient", "diffuse",
			"direction", "multiple_lighting_fields", "other" };
		static_assert(sizeof(names) / sizeof(names[0]) == Boundaries::ReasonCount, "rigid labels");
		char path[MAX_PATH];
		const int bytes = _snprintf(path, sizeof(path), "%s\\rigid-boundaries-%lu-%llu.csv",
			directory, GetCurrentProcessId(), m_rigidDrawBatch.Metrics().capturedDraws);
		if (bytes > 0 && bytes < static_cast<int>(sizeof(path)))
		{
			if (rts::rigid_csv::File trace{path})
			{
				trace.print("reason,groups,singletons\n");
				for (unsigned int i = 0; i < Boundaries::ReasonCount; ++i)
					trace.print("%s,%llu,%llu\n", names[i], stats.reasons[i], stats.singletons[i]);
			}
		}
		const int rangeBytes = _snprintf(path, sizeof(path), "%s\\rigid-groups-%lu-%llu.csv",
			directory, GetCurrentProcessId(), m_rigidDrawBatch.Metrics().capturedDraws);
		if (rangeBytes > 0 && rangeBytes < static_cast<int>(sizeof(path)))
		{
			if (rts::rigid_csv::File trace{path})
			{
				const auto *detail = m_rigidDrawBatch.Adjacency();
				trace.print("range_batches,range_draws,unsupported_batches,pinned_worlds,pinned_appends,"
					"lit_batches,lit_draws,light_changes,lit_fallbacks,lit_failures,joined_draws\n");
				trace.print("%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n",
					stats.rangeBatches, stats.rangeDraws, stats.rangeFallbacks, m_pinnedRigidWorlds,
					m_pinnedRigidAppends, detail ? detail->lit.groups : 0ULL, detail ? detail->lit.draws : 0ULL,
					detail ? detail->lightChanges : 0ULL, detail ? detail->litFallbacks.groups : 0ULL,
					detail ? detail->litFailures.groups : 0ULL, m_joinedRigidDraws);
			}
		}
#if defined(_M_X64) || defined(__x86_64__)
#if !defined(_M_ARM64EC)
		if (m_ownerStream)
		{
			const int written = _snprintf(path, sizeof(path), "%s\\owner-stream-%lu-%llu.csv",
				directory, GetCurrentProcessId(), m_streamMaterials + m_streamCoordinates + m_streamTransforms + m_streamStateEdits);
			if (written > 0 && written < static_cast<int>(sizeof(path)))
				if (rts::rigid_csv::File trace{path})
				{
					trace.print("materials,coordinates,transforms,state_edits\n%llu,%llu,%llu,%llu\n",
						m_streamMaterials, m_streamCoordinates, m_streamTransforms, m_streamStateEdits);
				}
		}
		if (m_mapperMaterials || m_mapperStarts || m_mapperPatchedMeshes)
		{
			const int written = _snprintf(path, sizeof(path), "%s\\mapper-stream-%lu-%llu.csv",
				directory, GetCurrentProcessId(), m_mapperMaterials + m_mapperStarts + m_mapperPatchedMeshes);
			if (written > 0 && written < static_cast<int>(sizeof(path)))
				if (rts::rigid_csv::File trace{path})
				{
					trace.print("materials,mapper_starts,complete_triples,services,patched_meshes,direct_writes,tread_continuations\n"
						"%llu,%llu,%llu,%llu,%llu,%llu,%llu\n", m_mapperMaterials, m_mapperStarts, m_mapperComplete,
						m_mapperServices, m_mapperPatchedMeshes, m_directMapWrites, m_treadContinuations);
				}
		}
		if (m_typedState && m_measureMeshState)
		{
			const auto &c = m_typedCounts;
			const int written = _snprintf(path, sizeof(path), "%s\\typed-state-%lu-%llu.csv",
				directory, GetCurrentProcessId(), c.matrices + c.stages + c.filters + c.mapperChecks +
					c.binds + c.views + c.draws + c.services);
			if (written > 0 && written < static_cast<int>(sizeof(path)))
				if (rts::rigid_csv::File trace{path})
				{
					trace.print("matrices,stages,filters,mapper_checks,binds,views,draws,services\n"
						"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu\n", c.matrices, c.stages, c.filters,
						c.mapperChecks, c.binds, c.views, c.draws, c.services);
				}
		}
		if (m_meshWritten || m_meshWriterMiss || m_meshWriterFailed)
		{
			const int written = _snprintf(path, sizeof(path), "%s\\mesh-writer-%lu-%llu.csv",
				directory, GetCurrentProcessId(), m_meshWritten + m_meshWriterMiss + m_meshWriterFailed);
			if (written > 0 && written < static_cast<int>(sizeof(path)))
				if (rts::rigid_csv::File trace{path})
				{
					trace.print("written,declined,failed\n%llu,%llu,%llu\n",
						m_meshWritten, m_meshWriterMiss, m_meshWriterFailed);
				}
		}
		if (m_meshFull || m_meshPartial || m_meshFallback)
		{
			const int written = _snprintf(path, sizeof(path), "%s\\mesh-state-%lu-%llu.csv",
				directory, GetCurrentProcessId(), m_meshFull + m_meshPartial + m_meshFallback);
			if (written > 0 && written < static_cast<int>(sizeof(path)))
				if (rts::rigid_csv::File trace{path})
				{
					trace.print("full,partial,fallback\n%llu,%llu,%llu\n",
						m_meshFull, m_meshPartial, m_meshFallback);
				}
		}
#endif
		if (diagnostics.streamedDraws)
		{
			const int written = _snprintf(path, sizeof(path), "%s\\draw-stream-%lu-%llu.csv",
				directory, GetCurrentProcessId(), m_rigidDrawBatch.Metrics().capturedDraws);
			if (written > 0 && written < static_cast<int>(sizeof(path)))
				if (rts::rigid_csv::File trace{path})
				{
					trace.print("streamed_draws,certified_groups\n%llu,%llu\n",
						diagnostics.streamedDraws, diagnostics.certifiedGroups);
				}
		}
		if (diagnostics.packedStarts || diagnostics.packedPromotions)
		{
			const int written = _snprintf(path, sizeof(path), "%s\\rigid-pack-%lu-%llu.csv",
				directory, GetCurrentProcessId(), m_rigidDrawBatch.Metrics().capturedDraws);
			if (written > 0 && written < static_cast<int>(sizeof(path)))
				if (rts::rigid_csv::File trace{path})
				{
					trace.print("starts,promotions\n%llu,%llu\n",
						diagnostics.packedStarts, diagnostics.packedPromotions);
				}
		}
		if (m_laneAppends || m_laneContinuations)
		{
			const int written = _snprintf(path, sizeof(path), "%s\\rigid-lanes-%lu-%llu.csv",
				directory, GetCurrentProcessId(), m_rigidDrawBatch.Metrics().capturedDraws);
			if (written > 0 && written < static_cast<int>(sizeof(path)))
				if (rts::rigid_csv::File trace{path})
				{
					trace.print("appends,continued_worlds,streamed_worlds\n%llu,%llu,%llu\n",
						m_laneAppends, m_laneContinuations, diagnostics.streamedWorlds);
				}
		}
#endif
		if (rts::render::MeshLanesEnabled())
		{
			const int written = _snprintf(path, sizeof(path), "%s\\mesh-lanes-%lu-%llu.csv",
				directory, GetCurrentProcessId(), m_rigidDrawBatch.Metrics().capturedDraws);
			if (written > 0 && written < static_cast<int>(sizeof(path)))
				if (rts::rigid_csv::File trace{path})
				{
					trace.print("visits,lights,light_hits,worlds,clean_appends,light_chains\n");
					trace.print("%llu,%llu,%llu,%llu,%llu,%llu\n", m_laneVisits, m_laneLights,
						m_laneLightHits, m_laneWorlds, diagnostics.laneWorlds, diagnostics.lightChains);
				}
		}
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		if (streakDrawTiming.calls)
		{
			const auto &s = streakDrawTiming;
			const int written = _snprintf(path, sizeof(path), "%s\\particle-streak-profile-%lu-%llu.csv",
				directory, GetCurrentProcessId(), s.calls);
			LARGE_INTEGER frequency = {};
			if (written > 0 && written < static_cast<int>(sizeof(path)) && QueryPerformanceFrequency(&frequency))
				if (rts::rigid_csv::File trace{path})
					trace.print("calls,leased_samples,draw_qpc,submit_qpc,qpc_frequency\n%llu,%llu,%llu,%llu,%lld\n",
						s.calls, s.samples, s.drawTicks, s.submitTicks, frequency.QuadPart);
		}
		if (m_billboardLane.measure && (m_billboardLane.views || m_billboardLane.draws || m_billboardLane.pollsMissed))
		{
			const auto &lane = m_billboardLane;
			const int written = _snprintf(path, sizeof(path), "%s\\billboard-lane-%lu-%llu.csv",
				directory, GetCurrentProcessId(), lane.draws);
			if (written > 0 && written < static_cast<int>(sizeof(path)))
				if (rts::rigid_csv::File trace{path})
				{
					trace.print("views,draws,poll_misses,second_barriers,streams,thread_batch_draws,thread_batch_streams,"
						"fusion_enabled,fused_shaders,fused_binds,warm_enabled,warm_views,warm_shaders,warm_binds,warm_draws\n"
						"%llu,%llu,%llu,%llu,%llu,%llu,%llu,%d,%llu,%llu,%d,%llu,%llu,%llu,%llu\n",
						lane.views, lane.draws, lane.pollsMissed, lane.barriers, lane.streams,
						effectBatchDraws, effectBatchStreams, int(lane.fusion), lane.fusedShaders, lane.fusedBinds,
						int(lane.warm), lane.warmViews, lane.warmShaders, lane.warmBinds, lane.warmDraws);
				}
			const int points = _snprintf(path, sizeof(path), "%s\\particle-point-continue-%lu-%llu.csv",
				directory, GetCurrentProcessId(), lane.draws);
			LARGE_INTEGER frequency = {};
			if (lane.draws && points > 0 && points < static_cast<int>(sizeof(path)) &&
				QueryPerformanceFrequency(&frequency))
				if (rts::rigid_csv::File trace{path})
					trace.print("enabled,direct_draws,continued,continued_streams,samples,queue_qpc,clock_qpc,qpc_frequency\n"
						"%d,%llu,%llu,%llu,%llu,%llu,%llu,%lld\n", int(lane.continuePoints),
						lane.draws, lane.continued, lane.continuedStreams, lane.samples,
						lane.queueTicks, lane.clockTicks, frequency.QuadPart);
		}
#endif
		if (const auto *adjacency = m_rigidDrawBatch.Adjacency())
		{
			using Detail = rts::render::GameRigidDrawBatch::AdjacencyStats;
			const char *rows[] = {
				"other_identical_except_world", "other_texture_mask", "other_fog", "other_non_lighting",
				"other_enabled_mask", "other_point", "other_disabled_slots", "other_remaining_light",
				"eligible_pair", "same_bindings", "same_base_proof", "same_non_world_proof", "equal_except_world",
				"compatible", "compatible_base_proof", "compatible_equal_except_world", "lighting_change",
				"lighting_same_range", "lighting_mixed_prefix", "lighting_point", "lighting_enabled_mask",
				"lighting_type", "lighting_position", "lighting_range_or_attenuation", "lighting_slot_ambient",
				"lighting_specular", "lighting_cone", "lighting_global_ambient", "lighting_diffuse",
				"lighting_direction", "lighting_disabled_slot", "lighting_return_aba",
				"lighting_index_gap", "lighting_vertex_gap", "lighting_contiguous", "actual", "projected" };
			static_assert(sizeof(rows) / sizeof(rows[0]) == Detail::RowCount, "rigid adjacency labels");
			const int size = _snprintf(path, sizeof(path), "%s\\rigid-adjacency-%lu-%llu.csv",
				directory, GetCurrentProcessId(), m_rigidDrawBatch.Metrics().capturedDraws);
			if (size > 0 && size < static_cast<int>(sizeof(path)))
			{
				if (rts::rigid_csv::File trace{path})
				{
					trace.print("reason,groups,singletons,draws\n");
					for (unsigned int i = 0; i < Detail::RowCount; ++i)
					{
						const auto t = adjacency->Read(static_cast<Detail::Row>(i));
						trace.print("%s,%llu,%llu,%llu\n", rows[i], t.groups, t.singletons, t.draws);
					}
				}
			}
		}
	}
#endif
	*metrics = m_rigidDrawBatch.Metrics();
	return rts::render::RENDER_RESULT_OK;
}

void NativeW3D2::SortedCommandBytes::Assign(const void *source, size_t byteCount)
{
	// No reference escapes the owner thread. A pinned image may also be
	// the caller's input. Publish only after all allocation and copy work.
	if (image.use_count() != 1)
	{
		const auto *first = static_cast<const unsigned char *>(source);
		image = std::make_shared<Bytes>(first, first + byteCount);
		return;
	}
	if (byteCount > image->capacity())
	{
		const auto *first = static_cast<const unsigned char *>(source);
		Bytes replacement(first, first + byteCount);
		image->swap(replacement);
		return;
	}
	if (byteCount > image->size())
		image->resize(byteCount);
	memmove(image->data(), source, byteCount);
	image->resize(byteCount);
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
#ifdef _WIN64
	const char *directory = getenv("RTS_PRODUCER_CPU_PHASE_DIR");
	m_rigidDrawBatch.MeasureBoundaries(directory && *directory);
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	m_ownerStream = rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(rts::performance::Option("RTS_OWNER_STREAM"));
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	m_typedState = m_ownerStream && rts::performance::IsOne(std::getenv("RTS_TYPED_STATE")) &&
		rts::performance::IsOne(rts::performance::Option("RTS_COMMAND_STREAM")) &&
		rts::performance::IsOne(rts::performance::Option("RTS_OWNER_VIEW"));
	m_mapWrites = m_ownerStream && rts::performance::IsOne(std::getenv("RTS_MAP_WRITES")) &&
		rts::render::MapperStreamEnabled();
#endif
	m_measureMeshState = directory && *directory;
#endif
#endif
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
		if (matched != 0 && wanted != 0 &&
			completed.sequence == wanted)
		{
			*matched = completed;
			// A failed texture close fences and consumes this exact outcome
			// before another frame can start. Its invalidation is now published.
			// Never re-latch that same rejection at the next display boundary.
			if (completed.rejectedOutputOnly && publication == RENDER_RESULT_OK)
				continue;
		}
		if (completed.resourceFailure)
			m_asyncResourceFailure = true;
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
		m_drawStreamBindings = false;
		result = PollThreadedCompletionsFromDevice(device, 0, 0);
	}
	else
	{
		if (!m_renderer.IsThreaded())
			return RENDER_RESULT_OK;
		if (!m_resources.IsOwnerThread())
			return RENDER_RESULT_INVALID_ARGUMENT;
		m_drawStreamBindings = false;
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
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (m_ownerStream) return StreamInitialized();
#endif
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
	bool present, bool texturePass)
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
	// Display admission can reject a copy before it touches the destination.
	// Only an explicit texture pass requires its entire output to succeed.
	rts::producer_cpu::Scope rendererCloseTiming(rts::producer_cpu::RendererClose);
	const RenderResult endResult = m_renderer.EndFrameInternal(false,
		texturePass ? FrameOutputPolicy::TexturePass : FrameOutputPolicy::Display);
	rendererCloseTiming.finish();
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
	rts::producer_cpu::Scope rendererSubmitTiming(rts::producer_cpu::RendererSubmit);
	const RenderResult finalizeResult = m_renderer.FinalizeEndedFrame(present);
	rendererSubmitTiming.finish();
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
	const RenderResult ended = FinishGameRenderFrame(false, false, true);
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

rts::render::RenderResult NativeW3D2::SetAdmittedGameMatrix(
	rts::render::LegacyTransformSlot slot, const rts::render::RenderMatrix4 &matrix)
{
	using namespace rts::render;
	if (!IsFiniteGameMatrix(matrix))
	{
		RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (!HasTrackedLegacyPipelineState())
		SeedTrackedLegacyPipelineState();
	if (!TrackLegacyTransform(slot, matrix.values))
	{
		RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	return RENDER_RESULT_OK;
}

// Both entry points have paid admission. A miss is side-effect free and
// leaves failure publication and the rigid barrier to the ordinary decoder.
static bool TryTrackGameTextureFilters(const rts::render::GameRenderCommand &command)
{
	using namespace rts::render;
	if (command.value0 >= LEGACY_TEXTURE_STAGE_COUNT ||
		command.value1 > static_cast<unsigned int>(RENDER_TEXTURE_FILTER_ANISOTROPIC) ||
		command.value2 > static_cast<unsigned int>(RENDER_TEXTURE_FILTER_ANISOTROPIC) ||
		command.value3 > static_cast<unsigned int>(RENDER_TEXTURE_FILTER_ANISOTROPIC) ||
		command.value4 > static_cast<unsigned int>(RENDER_TEXTURE_ADDRESS_BORDER) ||
		command.value5 > static_cast<unsigned int>(RENDER_TEXTURE_ADDRESS_BORDER))
		return false;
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
	return TrackLegacyTextureStage(command.value0, stage);
}

#if defined(RTS_HAS_MAPPER_STREAM)
bool NativeW3D2::TryTrackStageCommand(const rts::render::GameRenderCommand &command)
{
	using namespace rts::render;
	using Counter = GameRigidDrawBatch::AdmissionDiagnostics;
	const unsigned int value = command.value2;
	if (command.value1 == GAME_TEXTURE_STAGE_COORDINATE_INDEX && !(value & ~0x000300ffU))
	{
		const unsigned int mode = value & 0x00030000U;
		if (TryTrackTextureCoordinate(command.value0, value & 0xffU,
			mode == GAME_TEXTURE_COORDINATE_CAMERA_NORMAL,
			mode == GAME_TEXTURE_COORDINATE_CAMERA_POSITION,
			mode == GAME_TEXTURE_COORDINATE_CAMERA_REFLECTION))
		{
			if (m_measureMeshState) Counter::Increment(m_streamCoordinates);
			return true;
		}
	}
	if (command.value1 == GAME_TEXTURE_STAGE_TRANSFORM_FLAGS && !(value & ~0x000001ffU) &&
		TryTrackTextureTransformMode(command.value0, value & 0xffU,
			(value & GAME_TEXTURE_TRANSFORM_PROJECTED) != 0U))
	{
		if (m_measureMeshState) Counter::Increment(m_streamTransforms);
		return true;
	}
	return false;
}

#if defined(RTS_RENDERER_HAS_D3D11)
const rts::render::ThreadedRenderOwnerView *NativeW3D2::PreparePinnedView() const
{
	using namespace rts::render;
	// Reacquire after every callback, including texture Apply, native
	// handle resolution, matrix calculation and completion service.
	const ThreadedRenderOwnerView *view = nullptr;
	if (!m_ownerStream || !IsPinnedNativeGameRenderOwner(this) || m_borrowedBackend ||
		!NativeW3DRenderer::CheckCommandOwner(m_resources, view) || !view ||
		!m_renderer.SharesCommandOwner(view) || m_deferredFailureSequence ||
		m_asyncResourceFailure || !m_gameResourcesOperational ||
		m_activeRenderTargetKind == GAME_RENDER_TARGET_UNKNOWN)
		return nullptr;
	return view;
}

bool NativeW3D2::ReadyFromView(const rts::render::ThreadedRenderOwnerView &view) const
{
	// PreparePinnedView established open affinity, device and context on
	// this exact non-borrowed owner. Backend readiness can change at any
	// instant. Preserve its original acquire separately from the later poll.
	rts::frame_timing::SampledScope timing(rts::frame_timing::RendererReadinessCheckSampled64);
	const bool ready = rts::render::NativeW3DRenderer::OwnerViewOperational(view);
	timing.finish();
	return ready && m_gameResourcesOperational &&
		m_activeRenderTargetKind != rts::render::GAME_RENDER_TARGET_UNKNOWN;
}

template<NativeW3D2::MapperEdit Edit>
rts::render::RenderResult NativeW3D2::ExecuteMapperEdit(
	const rts::render::ThreadedRenderOwnerView &view,
	const rts::render::GameRenderCommand &command, bool &clean)
{
	using namespace rts::render;
	rts::frame_timing::SampledScope timing(rts::frame_timing::RendererNativeExecuteCommandSampled64);
	GameRenderCommandFailureScope failure(&command);
	// These commands all prepare logical state, use empty
	// handles and leave pending rigid geometry untouched. Keep the poll
	// at every setter. No proof survives a callback or a decoder fallback.
	m_drawStreamBindings = false;
	clean = NativeW3DRenderer::PollOwnerView(view, false);
	return FinishPolledMapperEdit<Edit>(command, clean);
}

// The caller has already observed readiness and polled this exact setter.
// Service a miss once, with the original failure command installed.
template<NativeW3D2::MapperEdit Edit>
rts::render::RenderResult NativeW3D2::FinishPolledMapperEdit(
	const rts::render::GameRenderCommand &command, bool &clean)
{
	using namespace rts::render;
	using Counter = GameRigidDrawBatch::AdmissionDiagnostics;
	if (!clean)
	{
		if (m_measureMeshState)
		{
			if constexpr (Edit != MapperEdit::State) Counter::Increment(m_mapperServices);
			if constexpr (Edit != MapperEdit::Material)
				if (m_typedState) Counter::Increment(m_typedCounts.services);
		}
		const RenderResult service = ServiceTypedGameCommand();
		if (service != RENDER_RESULT_OK) return service;
	}
	rts::frame_timing::SampledScope body(rts::frame_timing::RendererNativeCommandBodySampled64);
	if (clean)
	{
		if constexpr (Edit == MapperEdit::State)
		{
			if (command.type == GAME_RENDER_COMMAND_SET_TRANSFORM)
				return SetAdmittedGameMatrix(static_cast<LegacyTransformSlot>(command.value0),
					*static_cast<const RenderMatrix4 *>(command.input));
			if ((command.type == GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE && TryTrackStageCommand(command)) ||
				(command.type == GAME_RENDER_COMMAND_SET_TEXTURE_FILTERS && TryTrackGameTextureFilters(command)))
				return RENDER_RESULT_OK;
		}
		else if constexpr (Edit == MapperEdit::Matrix)
			return SetAdmittedGameMatrix(static_cast<LegacyTransformSlot>(command.value0),
				*static_cast<const RenderMatrix4 *>(command.input));
		else if constexpr (Edit == MapperEdit::Material)
		{
			if (TryTrackOrdinaryMaterial(*static_cast<const LegacyVertexMaterialState *>(command.input)))
			{
				if (m_measureMeshState) Counter::Increment(m_streamMaterials);
				return RENDER_RESULT_OK;
			}
		}
		else if constexpr (Edit == MapperEdit::Coordinate)
		{
			if (TryTrackTextureCoordinate(command.value0, command.value2, false, false, false))
			{
				if (m_measureMeshState) Counter::Increment(m_streamCoordinates);
				return RENDER_RESULT_OK;
			}
		}
		else if (TryTrackTextureTransformMode(command.value0, command.value2, false))
		{
			if (m_measureMeshState) Counter::Increment(m_streamTransforms);
			return RENDER_RESULT_OK;
		}
	}
	clean = false;
	return ExecuteAdmittedGameCommand(command, GpuHandle(), RENDER_RESULT_OK);
}

template<NativeW3D2::MapperEdit Edit>
bool NativeW3D2::SubmitMapperEdit(const rts::render::ThreadedRenderOwnerView &view,
	const rts::render::GameRenderCommand &command, bool tread)
{
	using namespace rts::render;
	using Counter = GameRigidDrawBatch::AdmissionDiagnostics;
	bool clean = false;
	if (m_typedState && m_measureMeshState)
		Counter::Increment(m_typedCounts.mapperChecks);
	// ApplyMapper rechecks the view after a virtual calculation. The
	// concrete tread path inherits it from a clean material publication.
	// Each setter needs a fresh readiness load and a separate completion poll.
	// Leave sampled frame timing on its fully instrumented path.
	if ((m_mapWrites || tread) && !rts::frame_timing::IsActive())
	{
		static_assert(Edit == MapperEdit::Matrix || Edit == MapperEdit::Coordinate || Edit == MapperEdit::Mode);
		if (!ReadyFromView(view))
		{
			RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT);
			return false;
		}
		m_drawStreamBindings = false;
		clean = NativeW3DRenderer::PollOwnerView(view, false);
		if (clean)
		{
			bool written;
			if constexpr (Edit == MapperEdit::Matrix)
			{
				// Probe bits only. Seed, denormals and nonfinite values
				// require the ordinary ordered checks and failure scope.
				const auto &matrix = *static_cast<const RenderMatrix4 *>(command.input);
				written = rigid_instancing_detail::NormalOrZeroMatrix(matrix.values, 16) &&
					HasTrackedLegacyPipelineState() &&
					TrackLegacyTransform(static_cast<LegacyTransformSlot>(command.value0), matrix.values);
			}
			else if constexpr (Edit == MapperEdit::Coordinate)
				written = TryTrackTextureCoordinate(command.value0, command.value2, false, false, false);
			else
				written = TryTrackTextureTransformMode(command.value0, command.value2, false);
			if (written)
			{
				if (m_measureMeshState)
				{
					Counter::Increment(m_directMapWrites);
					if constexpr (Edit == MapperEdit::Coordinate) Counter::Increment(m_streamCoordinates);
					if constexpr (Edit == MapperEdit::Mode) Counter::Increment(m_streamTransforms);
				}
				return true;
			}
		}
		RenderResult result;
		{
			GameRenderCommandFailureScope failure(&command);
			if (clean && Edit != MapperEdit::Matrix)
			{
				// A failed stage probe made no edits. The decoder owns
				// this command, and the caller resumes at the next setter.
				clean = false;
				result = ExecuteAdmittedGameCommand(command, GpuHandle(), RENDER_RESULT_OK);
			}
			else result = FinishPolledMapperEdit<Edit>(command, clean);
		}
		if (result != RENDER_RESULT_OK) RecordGameFailure(result);
		return clean && result == RENDER_RESULT_OK;
	}
	rts::frame_timing::SampledScope timing(rts::frame_timing::RendererNativeSubmitCommandSampled64);
	const RenderResult result = (m_typedState ? ReadyFromView(view) : IsReadyForPinnedRendering()) ?
		ExecuteMapperEdit<Edit>(view, command, clean) : RENDER_RESULT_INVALID_ARGUMENT;
	if (result != RENDER_RESULT_OK) RecordGameFailure(result);
	return clean && result == RENDER_RESULT_OK;
}

// The native owner fixture also exercises the individual continuation
// boundaries with completion service pending at the second or third poll.
template bool NativeW3D2::SubmitMapperEdit<NativeW3D2::MapperEdit::Coordinate>(
	const rts::render::ThreadedRenderOwnerView &, const rts::render::GameRenderCommand &, bool);
template bool NativeW3D2::SubmitMapperEdit<NativeW3D2::MapperEdit::Mode>(
	const rts::render::ThreadedRenderOwnerView &, const rts::render::GameRenderCommand &, bool);

bool NativeW3D2::TrySubmitPinnedState(rts::render::IGameRenderClientNativeOwner *owner,
	const rts::render::GameRenderCommand &command, rts::render::RenderResult &result)
{
#if defined(_CPPRTTI) || defined(__cpp_rtti)
	using namespace rts::render;
	if (!owner) return false;
	// Only the three handle-free setters from the command facade. A
	// malformed envelope stays on the original validation/failure path.
	if (command.type == GAME_RENDER_COMMAND_SET_TRANSFORM)
	{
		if (command.value0 >= LEGACY_TRANSFORM_COUNT || !command.input ||
			command.inputBytes != sizeof(RenderMatrix4)) return false;
	}
	else if (command.type != GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE &&
		command.type != GAME_RENDER_COMMAND_SET_TEXTURE_FILTERS) return false;
	if (command.resource0.index || command.resource0.generation ||
		command.resource1.index || command.resource1.generation) return false;
	if (&typeid(*owner) != &typeid(NativeW3D2)) return false;
	auto *native = static_cast<NativeW3D2 *>(owner);
	if (!native->m_typedState) return false;
	const auto *view = native->PreparePinnedView();
	if (!view) return false;
	// This consumes the outer readiness observation. The facade owns its
	// original failure notification, including an unsuccessful observation.
	if (!native->ReadyFromView(*view))
	{
		result = RENDER_RESULT_INVALID_ARGUMENT;
		return true;
	}
	if (native->m_measureMeshState)
	{
		auto &c = native->m_typedCounts;
		GameRigidDrawBatch::AdmissionDiagnostics::Increment(
			command.type == GAME_RENDER_COMMAND_SET_TRANSFORM ? c.matrices :
			command.type == GAME_RENDER_COMMAND_SET_TEXTURE_FILTERS ? c.filters : c.stages);
	}
	bool clean;
	result = native->ExecuteMapperEdit<MapperEdit::State>(*view, command, clean);
	return true;
#else
	return false;
#endif
}
#endif

namespace rts { namespace render {

// Only a stack-local SetGameMaterial scope can lend its real command
// pin here. A lifecycle-only pin is insufficient. Keep no pointer to a
// mapper, its stage or any device state between calls.
static thread_local NativeW3D2 *mapperOwner = nullptr;

GameMapperStream::~GameMapperStream()
{
	if (active) mapperOwner = previous;
}

bool GameMapperStream::TreadStreamEnabled()
{
	static const bool enabled = performance::IsOne(std::getenv("RTS_TREAD_STREAM")) &&
		MapperStreamEnabled() && performance::IsOne(performance::Option("RTS_TREAD_MATERIAL")) &&
		performance::IsOne(performance::Option("RTS_MAP_WRITES"));
	return enabled;
}

bool GameMapperStream::TryPublish(const NativeGameRenderOwnerScope &pin,
	const LegacyVertexMaterialState &state, RenderResult &result,
	const ThreadedRenderOwnerView **continuation)
{
	if (continuation) *continuation = nullptr;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	if (active || !MapperStreamEnabled()) return false;
	auto *owner = pin.Get();
	if (!owner || typeid(*owner) != typeid(NativeW3D2)) return false;
	auto *native = static_cast<NativeW3D2 *>(owner);
	const auto *view = native->PreparePinnedView();
	if (!view) return false;

	// The title checked IsInitialized and IsOperational before sampling
	// material properties. Keep the original command's failure scope too.
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_SET_MATERIAL;
	command.input = &state;
	command.inputBytes = sizeof(state);
	bool clean;
	if (native->m_measureMeshState) GameRigidDrawBatch::AdmissionDiagnostics::Increment(native->m_mapperMaterials);
	result = native->ExecuteMapperEdit<NativeW3D2::MapperEdit::Material>(*view, command, clean);
	if (result != RENDER_RESULT_OK) native->RecordGameFailure(result);
	else
	{
		previous = mapperOwner;
		mapperOwner = native;
		active = true;
		// Only the concrete tread calculation can keep this view. A
		// serviced publication must look up every live mapper again.
		if (clean && continuation) *continuation = view;
	}
	return true;
#else
	return false;
#endif
}

unsigned int GameMapperStream::TryApply(unsigned int stage, unsigned int uv, const Matrix4x4 &matrix)
{
	return ApplyMapper(stage, uv, matrix, nullptr);
}

unsigned int GameMapperStream::ApplyMapper(unsigned int stage, unsigned int uv, const Matrix4x4 &matrix,
	const ThreadedRenderOwnerView *continuation)
{
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	auto *owner = mapperOwner;
	if (!owner || stage >= LEGACY_TEXTURE_STAGE_COUNT || uv >= LEGACY_TEXTURE_STAGE_COUNT) return 0;
	static_assert(GAME_TEXTURE_COORDINATE_PASSTHROUGH == 0 && GAME_TEXTURE_TRANSFORM_COUNT2 == 2 &&
		static_cast<unsigned int>(GAME_TRANSFORM_TEXTURE0) == LEGACY_TRANSFORM_TEXTURE0,
		"mapper command encodings must match the admitted setters");
	const auto *view = continuation ? continuation : owner->PreparePinnedView();
	if (!view) return 0;
	using Edit = NativeW3D2::MapperEdit;
	using Counter = GameRigidDrawBatch::AdmissionDiagnostics;
	const bool tread = continuation != nullptr;
	if (owner->m_measureMeshState)
	{
		Counter::Increment(owner->m_mapperStarts);
		if (tread) Counter::Increment(owner->m_treadContinuations);
	}
	// CopyMatrix from the ordinary Matrix4x4 setter, including signed zero.
	RenderMatrix4 converted;
	for (unsigned int row = 0; row < 4; ++row)
		for (unsigned int column = 0; column < 4; ++column)
			converted.values[column * 4 + row] = matrix[row][column];
	GameRenderCommand command = {};
	command.type = GAME_RENDER_COMMAND_SET_TRANSFORM;
	command.value0 = GAME_TRANSFORM_TEXTURE0 + stage;
	command.input = &converted;
	command.inputBytes = sizeof(converted);
	if (!owner->SubmitMapperEdit<Edit::Matrix>(*view, command, tread)) return 1;

	command.input = nullptr;
	command.inputBytes = 0;
	command.type = GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE;
	command.value0 = stage;
	command.value1 = GAME_TEXTURE_STAGE_COORDINATE_INDEX;
	command.value2 = GAME_TEXTURE_COORDINATE_PASSTHROUGH | uv;
	if (!owner->SubmitMapperEdit<Edit::Coordinate>(*view, command, tread)) return 2;

	command.value1 = GAME_TEXTURE_STAGE_TRANSFORM_FLAGS;
	command.value2 = GAME_TEXTURE_TRANSFORM_COUNT2;
	if (owner->SubmitMapperEdit<Edit::Mode>(*view, command, tread) && owner->m_measureMeshState)
		Counter::Increment(owner->m_mapperComplete);
	return 3;
#else
	return 0;
#endif
}

} }
#endif

// Both the ordinary command decoder and the typed mesh path arrive with
// validated counts and live bindings. Snapshot all bindings before invoking
// any capability or submission callback.
void NativeW3D2::FillBoundIndexedBindings(rts::render::NativeDrawPacket &packet,
	const rts::render::LegacyLogicalState &state) const
{
	using namespace rts::render;
	packet.vertexBuffer = m_gameVertexBuffer;
	packet.indexBuffer = m_gameIndexBuffer;
	packet.vertexStride = m_gameVertexStride;
	packet.vertexOffset = m_gameVertexOffset;
	packet.indexOffset = m_gameIndexOffset;
	packet.indexFormat = m_gameIndexFormat;
	packet.vertexFormat = m_gameVertexFormat;
	packet.vertexLayout = m_gameVertexLayout;
	packet.texturePresenceMask = state.texturePresenceMask;
	packet.indexed = true;
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		packet.textures[stage] = m_gameTextures[stage];
}

void NativeW3D2::FillBoundIndexedPacket(rts::render::NativeDrawPacket &packet,
	const rts::render::GameRenderCommand &command, unsigned int indexCount,
	const rts::render::LegacyLogicalState &state) const
{
	using namespace rts::render;
	FillBoundIndexedBindings(packet, state);
	packet.topology = command.type != GAME_RENDER_COMMAND_DRAW_STRIP ?
		RENDER_PRIMITIVE_TRIANGLE_LIST : RENDER_PRIMITIVE_TRIANGLE_STRIP;
	packet.vertexCount = command.value3;
	packet.startVertex = command.value2;
	packet.indexCount = indexCount;
	packet.startIndex = command.value0;
	packet.minimumVertexIndex = command.value2;
	packet.baseVertex = m_gameIndexBaseVertex;
}

rts::render::RenderResult NativeW3D2::CaptureBoundIndexedPacket(
	const rts::render::LegacyLogicalState &state, const rts::render::NativeDrawPacket &packet)
{
	using namespace rts::render;
	NativeRigidDrawSink rigidSink(*this);
	m_drawStreamBindings = false;
	const GameRigidCaptureResult capture = m_rigidDrawBatch.Capture(
		rigidSink, packet, state, m_rigidContextEpoch, m_rigidGeometry,
		m_rigidCategory, m_rigidHintEnabled &&
		m_renderer.SupportsRigidInstancing() && !m_sortedReplayActive &&
		!m_sortedFlushFailed && !m_sortedContextRestoreFailed);
	return capture == GAME_RIGID_PENDING_OWNED ?
		RENDER_RESULT_OK : capture == GAME_RIGID_FAILED ?
		m_rigidDrawBatch.Failure() : SubmitGamePacket(state, packet);
}

#ifdef _WIN64
rts::render::GameRigidDrawBatch::MeshBindings NativeW3D2::CurrentMeshBindings() const
{
	return { m_gameVertexBuffer, m_gameIndexBuffer, m_gameTextures, m_gameVertexStride,
		m_gameVertexOffset, m_gameIndexOffset, m_gameIndexFormat,
		m_gameVertexFormat, m_gameVertexLayout };
}

bool NativeW3D2::AppendBoundRigidMesh(const rts::render::GameRenderCommand &command,
	uint64_t geometry, uint64_t category, rts::render::GameRigidDrawSink *rangeSink)
{
	m_drawStreamBindings = false;
	if (!m_rigidDrawBatch.TryAppendMesh(command, CurrentMeshBindings(), m_rigidContextEpoch,
		geometry, category, rangeSink))
		return false;
	m_gameIndexBaseVertex = static_cast<int>(command.value4);
	return true;
}

rts::render::RenderResult NativeW3D2::SubmitAdmittedMesh(
	const rts::render::GameRenderCommand &command)
{
	using namespace rts::render;
	// Read bindings only after service, which can replace the device. On
	// a miss, the normal handler still applies the base vertex even for
	// rejected draws and retains the paired CPU sorting buffer path.
	if (m_rigidHintEnabled && m_rigidDrawBatch.Count() && m_gameVertexBound &&
		m_gameIndexBound && !m_sortedReplayActive && !m_sortedFlushFailed &&
		!m_sortedContextRestoreFailed && m_renderer.SupportsRigidInstancing())
	{
		NativeRigidDrawSink sink(*this);
		if (AppendBoundRigidMesh(command, m_rigidGeometry, m_rigidCategory, &sink))
			return RENDER_RESULT_OK;
	}
	// First draw, full prefix or changed state. Avoid entering the large
	// general decoder for a bound mesh with a lease. Re-read bindings and
	// the hint after any range probe. Keep the base setter before capture
	// and the ordinary path for CPU sorting buffers and invalid commands.
	if (m_rigidHintEnabled && m_gameVertexBound && m_gameIndexBound &&
		command.value4 <= static_cast<unsigned int>(INT_MAX) && command.value3 &&
		command.value1 && command.value1 <= UINT_MAX / 3U)
	{
		m_gameIndexBaseVertex = static_cast<int>(command.value4);
		LegacyShadowSnapshot snapshot;
		if (const LegacyLogicalState *state = snapshot.TryAcquire())
		{
			NativeDrawPacket packet;
			FillBoundIndexedPacket(packet, command, command.value1 * 3U, *state);
			const RenderResult result = CaptureBoundIndexedPacket(*state, packet);
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}
	}
	return ExecuteGameDrawOrDeviceCommand(command, GpuHandle(), RENDER_RESULT_OK);
}
#endif

rts::render::RenderResult NativeW3D2::BindAdmittedSortedVertex(
	const rts::render::GameRenderCommand &command)
{
	using namespace rts::render;
	{
		size_t expectedBytes = 0;
		size_t expectedOffset = 0;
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
			command.inputBytes != expectedBytes)
			goto invalid_command;
		const NativeDrawPacket *sprite = SortedSpriteDeclaration(command.value0, command.value1);
		std::optional<RenderVertexLayout> decoded;
		if (!sprite && !DecodeLegacyFvfVertexLayout(command.value0, command.value1,
			&decoded.emplace()))
			goto invalid_command;
		try
		{
			m_gameSortedVertexBytes.Assign(command.input, expectedBytes);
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
		m_drawStreamBindings = false;
		m_gameSortedVertexMinimum = command.value2;
		m_gameSortedVertexCount = command.value3;
		m_gameSortedVertexSourceOffset = command.value4;
		m_gameVertexBuffer = GpuHandle();
		m_gameVertexBound = false;
		m_gameVertexStride = command.value1;
		m_gameVertexOffset = 0;
		m_gameVertexStream = 0;
		m_gameVertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
		m_gameVertexLayout = sprite ? sprite->vertexLayout : *decoded;
		return RENDER_RESULT_OK;
	}
invalid_command:
	(void)FlushNativeGameRigidDraws(*this);
	RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	return RENDER_RESULT_INVALID_ARGUMENT;
}

rts::render::RenderResult NativeW3D2::BindAdmittedSortedIndex(
	const rts::render::GameRenderCommand &command)
{
	using namespace rts::render;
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
			m_gameSortedIndexBytes.Assign(command.input, expectedBytes);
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
		m_drawStreamBindings = false;
		m_gameSortedIndexStart = command.value1;
		m_gameSortedIndexCount = command.value2;
		m_gameIndexBuffer = GpuHandle();
		m_gameIndexBound = false;
		m_gameIndexOffset = 0;
		m_gameIndexBaseVertex = command.signedValue0;
		m_gameIndexFormat = RENDER_FORMAT_R16_UINT;
		return RENDER_RESULT_OK;
	}
invalid_command:
	(void)FlushNativeGameRigidDraws(*this);
	RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	return RENDER_RESULT_INVALID_ARGUMENT;
}

// Both routes have validated the complete byte ranges. Pin the images
// before any call that can replace them, including a reentrant sorted queue.
rts::render::RenderResult NativeW3D2::SubmitBoundCpuTriangles(
	const rts::render::GameRenderCommand &command, const rts::render::LegacyLogicalState &state,
	size_t vertexByteOffset, unsigned int relativeIndexStart, size_t indexCountSize)
{
	using namespace rts::render;
	{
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
		// The rigid flush, viewport query and texture probes may rebind
		// either CPU buffer, even without changing the sorting queue.
		const auto vertexImage = m_gameSortedVertexBytes.Pin();
		const auto indexImage = m_gameSortedIndexBytes.Pin();
		if (command.type == GAME_RENDER_COMMAND_DRAW_TRIANGLES ||
			command.type == GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES)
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
			const unsigned char *sourceIndices = indexImage->data() +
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
				vertexImage->data() + vertexByteOffset,
				static_cast<size_t>(command.value3) * m_gameVertexStride,
				rebasedIndices.data(), indexCountSize * sizeof(unsigned short),
				&submittedDraws);
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}
		const RenderResult result = QueueGameSortedTriangles(state, packet,
			vertexImage->data() + vertexByteOffset,
			static_cast<size_t>(command.value3) * m_gameVertexStride,
			indexImage->data() + static_cast<size_t>(
				relativeIndexStart) * sizeof(unsigned short),
			indexCountSize * sizeof(unsigned short),
			command.boundingSphere);
		if (result != RENDER_RESULT_OK)
			RecordGameFailure(result, __FUNCTION__, __LINE__);
		return result;
	}
invalid_command:
	// Drop the images before the rejection barrier can reenter either bind.
	(void)FlushNativeGameRigidDraws(*this);
	RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	return RENDER_RESULT_INVALID_ARGUMENT;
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
	const bool flushRigid = !RigidCommandMayPrepareLogicalState(command.type) &&
		command.type != GAME_RENDER_COMMAND_COPY_ACTIVE_TARGET_TO_TEXTURE;
#if defined(_WIN64) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	const ThreadedRenderOwnerView *checked = nullptr;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	// As for typed commands, the accepting owner can prove both resource
	// affinity and the renderer's attachment when they share one state.
	// Never borrow through a rigid flush, including a virtual overflow hook.
	if (!flushRigid)
	{
		if (!NativeW3DRenderer::CheckCommandOwner(m_resources, checked))
			return RENDER_RESULT_INVALID_ARGUMENT;
	}
	else
#endif
#endif
	if (!m_resources.IsOwnerThread())
		return RENDER_RESULT_INVALID_ARGUMENT;
	m_drawStreamBindings = false;
	if (command.type == GAME_RENDER_COMMAND_BEGIN_RENDER &&
		!m_renderer.IsFrameOpen() && m_rigidDrawBatch.Count() == 0)
		m_rigidDrawBatch.Abandon();
	RenderResult rigidResult = RENDER_RESULT_OK;
#ifdef _WIN64
	bool recheckResourceOwner = flushRigid;
#endif
	if (flushRigid)
	{
#ifdef _WIN64
		rigidResult = FlushRigidForCommand(recheckResourceOwner);
#else
		rigidResult = FlushNativeGameRigidDraws(*this);
#endif
		if (rigidResult != RENDER_RESULT_OK &&
			command.type != GAME_RENDER_COMMAND_SET_RENDER_TARGET &&
			command.type != GAME_RENDER_COMMAND_END_RENDER &&
			command.type != GAME_RENDER_COMMAND_END_TEXTURE_RENDER_PASS &&
			command.type != GAME_RENDER_COMMAND_FLIP_RENDERER) return rigidResult;
	}
	// Completion publication is an owner-boundary operation. Service before the
	// operational gate so an async removal can recover the owned device instead
	// of being hidden by IsInitialized()/IsOperational() returning false.
#if defined(_WIN64) && (defined(_CPPRTTI) || defined(__cpp_rtti))
	// Match typed admission for the concrete owner. A derived facade may
	// override its readiness gate, so preserve virtual dispatch there.
	static const bool commandStream = [] {
		const char *value = rts::performance::Option("RTS_COMMAND_STREAM");
		return value && strcmp(value, "1") == 0;
	}();
	const bool ready = commandStream && typeid(*this) == typeid(NativeW3D2) &&
		ReadyForPinnedCommand(recheckResourceOwner, false, checked);
#else
	const bool ready = false;
#endif
	const RenderResult serviceResult = ready ? RENDER_RESULT_OK : ServiceThreadedCompletions();
	if (!ready) m_drawStreamBindings = false;
	if (serviceResult != RENDER_RESULT_OK &&
		!m_renderer.IsBackendOperational())
	{
		RecordGameFailure(serviceResult, __FUNCTION__, __LINE__);
		return serviceResult;
	}

	if (command.type == GAME_RENDER_COMMAND_INVALID ||
		!IsWellFormedGameHandle(command.resource0) ||
		!IsWellFormedGameHandle(command.resource1) || (!ready && !IsOperational()))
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
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	// Only the concrete pinned owner can arrive with ready=true. Both
	// handles and the original completion boundary have already been
	// checked. Misses resume the decoder without polling a second time.
	if (m_ownerStream && ready)
	{
		using Counter = GameRigidDrawBatch::AdmissionDiagnostics;
		if (command.type == GAME_RENDER_COMMAND_SET_MATERIAL && command.input &&
			command.inputBytes == sizeof(LegacyVertexMaterialState) &&
			TryTrackOrdinaryMaterial(*static_cast<const LegacyVertexMaterialState *>(command.input)))
		{
			if (m_measureMeshState) Counter::Increment(m_streamMaterials);
			return RENDER_RESULT_OK;
		}
		if (command.type == GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE && TryTrackStageCommand(command))
			return RENDER_RESULT_OK;
	}
#endif
	return ExecuteAdmittedGameCommand(command, ToGameGpuHandle(command.resource0), rigidResult);
}

// Keep the stage, transform and pipeline temporaries off the common material
// path. Admission, handle validation, failure attribution and both sampled
// timings remain in the caller. Never poll again on a fast setter miss.
rts::render::RenderResult NativeW3D2::ExecuteAdmittedGameCommand(
	const rts::render::GameRenderCommand &command,
	rts::render::GpuHandle resource0, rts::render::RenderResult rigidResult)
{
	using namespace rts::render;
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
		return SetAdmittedGameMatrix(static_cast<LegacyTransformSlot>(command.value0),
			*static_cast<const RenderMatrix4 *>(command.input));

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
			if (!IsFiniteGameMatrix(projection))
				goto invalid_command;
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
		if (!TryTrackGameTextureFilters(command)) goto invalid_command;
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
				return BindAdmittedSortedVertex(command);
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
				return BindAdmittedSortedIndex(command);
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

#ifdef _WIN64
	case GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES:
		return SubmitAdmittedMesh(command);
#endif

	default:
		return ExecuteGameDrawOrDeviceCommand(command, resource0, rigidResult);
	}

invalid_command:
	(void)FlushNativeGameRigidDraws(*this);
	RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__);
	return RENDER_RESULT_INVALID_ARGUMENT;
}

// Keep the large draw snapshots off the stack for frequent transform,
// material, texture and buffer commands. The caller still owns all admission,
// completion, timing and failure scopes for this synchronous dispatch.
rts::render::RenderResult NativeW3D2::ExecuteGameDrawOrDeviceCommand(
	const rts::render::GameRenderCommand &command,
	rts::render::GpuHandle resource0, rts::render::RenderResult rigidResult)
{
	using namespace rts::render;
	const GpuHandle resource1 = ToGameGpuHandle(command.resource1);
	switch (command.type)
	{
#if defined(_WIN64)
	case GAME_RENDER_COMMAND_DRAW_IMMUTABLE_SHADOW_BATCH:
	{
		// The normal dispatcher has flushed rigid draws and serviced
		// completions. Check all gates after that barrier.
		const ImmutableShadowDraw *draws = static_cast<const ImmutableShadowDraw *>(command.input);
		if (!draws || !command.value4 || command.value4 > ImmutableShadowGeometry::MaxDraws ||
			command.inputBytes != command.value4 * sizeof(*draws) ||
			!command.output || command.outputBytes != sizeof(bool))
			goto invalid_command;
		bool &fallback = *static_cast<bool *>(command.output);
		fallback = false;
		if (!m_renderer.IsFrameOpen() || m_sortedReplayActive ||
			m_sortedFlushFailed || m_sortedContextRestoreFailed)
		{
			RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
			return RENDER_RESULT_FAILED;
		}
		bool valid = false;
		LegacyLogicalState state = CaptureTrackedLegacyLogicalState(valid);
		if (!valid)
		{
			fallback = true;
			return RENDER_RESULT_OK;
		}
		state.pipeline.vertexProgram = RENDER_LEGACY_VERTEX_FIXED_FUNCTION;
		state.constants.world = ImmutableShadowWorld(draws[command.value4 - 1]);
		const RenderResult result = m_renderer.SubmitImmutableShadowVolumes(m_resources,
			state, m_gameTextures, draws, command.value4);
		if (result == RENDER_RESULT_UNSUPPORTED)
		{
			fallback = true;
			return RENDER_RESULT_OK;
		}
		if (result != RENDER_RESULT_OK)
		{
			RecordGameFailure(result, __FUNCTION__, __LINE__);
			return result;
		}
		// Publish the final world and XYZ program, never a transient handle.
		// Ordinary buffer bindings remain exactly as before this run.
		if (!TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, state.constants.world.values))
			goto invalid_command;
		TrackLegacyVertexProgram(RENDER_LEGACY_VERTEX_FIXED_FUNCTION);
		return RENDER_RESULT_OK;
	}
#endif
	case GAME_RENDER_COMMAND_DRAW_SHADOW_BATCH:
	case GAME_RENDER_COMMAND_DRAW_SHADOW_VOLUME:
	case GAME_RENDER_COMMAND_DRAW_TRIANGLES:
	case GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES:
	case GAME_RENDER_COMMAND_DRAW_STRIP:
		if (command.type == GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES)
		{
			// Equivalent to SET_INDEX_BUFFER_OFFSET followed immediately by
			// DRAW_TRIANGLES. Preserve the setter even if the draw fails.
			if (command.value4 > static_cast<unsigned int>(INT_MAX))
				goto invalid_command;
			m_gameIndexBaseVertex = static_cast<int>(command.value4);
		}
		if (command.type == GAME_RENDER_COMMAND_DRAW_SHADOW_VOLUME ||
			command.type == GAME_RENDER_COMMAND_DRAW_SHADOW_BATCH)
		{
			// Revalidate both handles after completion service, including any
			// intervening device recovery. The shared draw validates byte ranges.
			NativeW3DBufferBinding index, vertex;
#if !defined(_WIN64)
			RenderVertexLayout layout;
#endif
			const RenderShadowVolume *volumes = command.type == GAME_RENDER_COMMAND_DRAW_SHADOW_BATCH ?
				static_cast<const RenderShadowVolume *>(command.input) : 0;
			if (volumes)
			{
				if (command.value4 < 2 || command.value4 > RENDER_SHADOW_VOLUME_MAX ||
					command.inputBytes != command.value4 * sizeof(*volumes))
					goto invalid_command;
				for (unsigned int i = 0; i < command.value4; ++i)
				{
					const RenderShadowVolume &v = volumes[i];
					if (!v.vertexCount || !v.indexCount || v.indexCount % 3 ||
						v.vertexStart >= 16384U || v.vertexCount > 16384U - v.vertexStart ||
						v.indexStart >= 49152U || v.indexCount > 49152U - v.indexStart)
						goto invalid_command;
					if (!IsFiniteGameMatrix(v.world)) goto invalid_command;
				}
				const RenderShadowVolume &last = volumes[command.value4 - 1];
				if (command.value0 != last.indexStart || command.value1 != last.indexCount / 3 ||
					command.value3 != last.vertexCount || command.signedValue0 != static_cast<int>(last.vertexStart))
					goto invalid_command;
			}
			if (command.input == 0 ||
				(!volumes && command.inputBytes != sizeof(RenderMatrix4)) ||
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
			const RenderMatrix4 &world = volumes ? volumes[command.value4 - 1].world :
				*static_cast<const RenderMatrix4 *>(command.input);
			// A batch already validated every world, including its final one.
			if (!volumes && !IsFiniteGameMatrix(world))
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
			if ((command.type == GAME_RENDER_COMMAND_DRAW_TRIANGLES ||
				command.type == GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES) &&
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
				FillBoundIndexedPacket(packet, command, indexCount, state);
				if (command.type == GAME_RENDER_COMMAND_DRAW_SHADOW_BATCH)
				{
					if (!IsOperational() || !m_renderer.IsFrameOpen() || m_sortedReplayActive ||
						m_sortedFlushFailed || m_sortedContextRestoreFailed)
						return RENDER_RESULT_FAILED;
					const RenderShadowVolume *volumes = static_cast<const RenderShadowVolume *>(command.input);
					const RenderResult batch = m_renderer.SubmitShadowVolumes(m_resources,
						state, packet, volumes, command.value4);
					if (batch != RENDER_RESULT_UNSUPPORTED) return batch;
					// Unsupported is guaranteed to precede admission. Retained bindings
					// already match the last volume, including its world and base vertex.
					LegacyLogicalState ordinary = state;
					for (unsigned int i = 0; i < command.value4; ++i)
					{
						const RenderShadowVolume &v = volumes[i];
						ordinary.constants.world = v.world;
						packet.baseVertex = static_cast<int>(v.vertexStart);
						packet.vertexCount = v.vertexCount;
						packet.startIndex = v.indexStart;
						packet.indexCount = v.indexCount;
						const RenderResult result = SubmitGamePacket(ordinary, packet);
						if (result != RENDER_RESULT_OK) return result;
					}
					return RENDER_RESULT_OK;
				}
				return CaptureBoundIndexedPacket(state, packet);
			};
			RenderResult result;
#ifdef _WIN64
			LegacyShadowSnapshot snapshot;
			const bool reuseState = command.type == GAME_RENDER_COMMAND_DRAW_SHADOW_VOLUME ||
				m_rigidHintEnabled;
			const LegacyLogicalState *leased = reuseState ? snapshot.TryAcquire() : 0;
			if (leased)
				result = submit(*leased);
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
			return SubmitBoundCpuTriangles(command, state, vertexByteOffset,
				relativeIndexStart, indexCountSize);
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
			return QueueGameSortedIndexedUP(command.value0, command.value1,
				command.value2, command.value3, data, command.value4 == 1U);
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
		if (command.type == GAME_RENDER_COMMAND_SET_LIGHT_ENVIRONMENT)
			TrackValidatedLegacyLightEnvironment(RenderFloat4(command.float0, command.float1,
				command.float2, command.float3), static_cast<const LegacyLightState *>(command.input));
		else
			TrackLegacyGlobalAmbient(RenderFloat4(command.float0, command.float1,
				command.float2, command.float3));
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

// The command and typed paths share all index, layout, camera and capture
// checks. The sorter acquires its own geometry, state and resource tickets.
rts::render::RenderResult NativeW3D2::QueueGameSortedIndexedUP(unsigned int triangles,
	unsigned int vertices, unsigned int stride, unsigned int format,
	const rts::render::GameSortedIndexedTrianglesUPData &data, bool snapshotView,
	const TypedCommandPin *billboard)
{
	using namespace rts::render;
	(void)billboard;
	const char *const caller = __FUNCTION__;
	const auto invalid = [&] {
		(void)FlushGameRigidDraws();
		RecordGameFailure(RENDER_RESULT_INVALID_ARGUMENT, caller, __LINE__);
		return RENDER_RESULT_INVALID_ARGUMENT;
	};
#ifdef _WIN64
	// Observe each option on its original first use, shared by both paths.
	const auto particleAdmission = [] {
		static const bool enabled = rts::performance::IsOne(rts::performance::Option("RTS_PARTICLE_ADMISSION"));
		return enabled;
	};
#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11) && \
	(defined(_CPPRTTI) || defined(__cpp_rtti))
	const auto spriteStream = [] {
		static const bool enabled = rts::performance::UseNativeDefaults() &&
			rts::performance::IsOne(rts::performance::Option("RTS_SPRITE_STREAM"));
		return enabled;
	};
#endif
	// A miss is possible only before taking the snapshot. Once acquired,
	// every outcome consumes the draw, including a failed second barrier.
	const auto tryParticle = [&]<bool fixed>(const NativeDrawPacket *sprite,
		size_t vertexBytes, size_t indexBytes) -> std::optional<RenderResult> {
		// The canonical R16 byte comparison proves all index bounds at this
		// command boundary. Preserve the rigid barrier and live owner/device
		// checks, including virtual dispatch for derived owners. A nested draw
		// cannot obtain another lease while this header is being observed.
		if (particleAdmission() && (fixed || snapshotView) && sprite &&
			m_nativeSortingRenderer.CanPrepareParticlePacket(vertices, data.indices, indexBytes))
		{
			// Only the integer matrix check is known to be trap-free. Keep
			// the original scalar comparisons and full owner path otherwise.
			bool ordinaryCamera = false;
			if (!IsFiniteGameMatrixValues(data.billboardView.values, &ordinaryCamera))
				return invalid();
			LegacyBillboardSnapshot lease;
			if (const auto *held = lease.TryAcquire(data.billboardView))
			{
#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11) && \
	(defined(_CPPRTTI) || defined(__cpp_rtti))
				// Size, declaration, canonical indices, matrix and snapshot checks
				// above are local. Only this command's own successful empty
				// admission can carry the concrete owner proof to this point.
				const bool direct = fixed || (billboard && billboard->direct);
				if (spriteStream() && (fixed || (billboard && billboard->pinned)) &&
					(direct || (typeid(*this) == typeid(NativeW3D2) && !m_borrowedBackend)) &&
					m_gameViewportValid && m_activeRenderTargetKind == GAME_RENDER_TARGET_BACK_BUFFER &&
					m_gameRenderTargetBinding.useBackBufferColor && m_gameRenderTargetBinding.useBackBufferDepth &&
					!m_gameRenderTargetBinding.hasColor && !m_gameRenderTargetBinding.hasDepth &&
					m_gameTextures[0].isValid() && m_renderer.IsFrameOpen() &&
					m_rigidContextEpoch != ~static_cast<uint64_t>(0) &&
					(direct || (!m_rigidDrawBatch.Count() && !m_rigidDrawBatch.Emitting() &&
						m_rigidDrawBatch.Failure() == RENDER_RESULT_OK &&
						m_renderer.BorrowMeshOwnerView() && m_resources.IsOwnerThread())))
				{
					// The typed command has already serviced completions. Keep
					// QueueGameSortedTriangles' second barrier and live poll.
					// Neither can call out for this exact empty producer pair.
					RenderResult queued = RENDER_RESULT_OK;
					const ThreadedRenderOwnerView *continued = nullptr;
					if (direct && m_rigidDrawBatch.TryFlushEmptyPrefix())
					{
						m_drawStreamBindings = false;
						++m_rigidContextEpoch;
						// The pass check below also compares viewport floats.
						// Allow no exceptional trap handlers in the borrowed span.
						if (ordinaryCamera && billboard->continued &&
							(_mm_getcsr() & _MM_MASK_MASK) == _MM_MASK_MASK)
							continued = billboard->continued;
						if (m_billboardLane.measure)
						{
							++m_billboardLane.barriers;
							if (continued) ++m_billboardLane.continued;
						}
					}
					else queued = FlushRigidOnOwner();
					if (queued == RENDER_RESULT_OK)
					{
						// The original post-barrier backend observation is still
						// live. Only owner affinity survives this empty prefix.
						if (!(continued ? ReadyFromView(*continued) : IsOperational()))
							queued = RENDER_RESULT_INVALID_ARGUMENT;
						else if (m_nativeSortingRenderer.TryStreamParticle(m_renderer, m_resources,
							m_sortedPassIdentity, m_gameRenderTargetBinding, m_gameViewport,
							*held, m_gameTextures, vertices, data.vertices, continued))
						{
							if (direct && m_billboardLane.measure)
							{
								++m_billboardLane.streams;
								if constexpr (fixed) ++effectBatchStreams;
								if (continued) ++m_billboardLane.continuedStreams;
							}
							return RENDER_RESULT_OK;
						}
						else
						{
							// Freeze the header before any callback-capable probe.
							// Resume after the barrier already paid above.
							const NativeDrawPacket &particle = m_nativeSortingRenderer.PrepareParticlePacket(
								*sprite, m_gameTextures, held->texturePresenceMask, vertices);
							queued = m_nativeSortingRenderer.QueueBackBufferSprites(m_resources,
								m_sortedPassIdentity, m_gameRenderTargetBinding, m_gameViewport, *held,
								particle, data.vertices, vertexBytes, data.indices, indexBytes);
						}
						// Preserve both failure observations. FlushRigidOnOwner
						// reports its own errors, as in QueueGameSortedTriangles.
						if (queued != RENDER_RESULT_OK)
							RecordGameFailure(queued, caller, __LINE__);
					}
					if (queued != RENDER_RESULT_OK)
						RecordGameFailure(queued, caller, __LINE__);
					return queued;
				}
#endif
				const NativeDrawPacket &particle = m_nativeSortingRenderer.PrepareParticlePacket(
					*sprite, m_gameTextures, held->texturePresenceMask, vertices);
				const RenderResult result = QueueGameSortedTriangles(*held, particle,
					data.vertices, vertexBytes, data.indices, indexBytes, nullptr);
				if (result != RENDER_RESULT_OK)
					RecordGameFailure(result, caller, __LINE__);
				return result;
			}
		}
		return std::nullopt;
	};
#endif
	// Keep the general packet and by-value logical state off the direct
	// particle stack, including when a warm texture needs a fresh anchor.
	const auto ordinary = [&](const NativeDrawPacket *sprite, size_t vertexBytes,
		size_t indexBytes) -> RenderResult {
		const size_t indexCount = indexBytes / sizeof(unsigned short);
		NativeDrawPacket packet = sprite ? *sprite : NativeDrawPacket();
		if ((!sprite && !DecodeLegacyFvfVertexLayout(format, stride, &packet.vertexLayout)) ||
			packet.vertexLayout.preTransformed)
			return invalid();
		const unsigned char *sourceIndices =
			reinterpret_cast<const unsigned char *>(data.indices);
		for (size_t index = 0; index < indexCount; ++index)
		{
			unsigned short vertexIndex = 0;
			memcpy(&vertexIndex, sourceIndices + index * sizeof(vertexIndex),
				sizeof(vertexIndex));
			if (vertexIndex >= vertices)
				return invalid();
		}
		packet.vertexStride = stride;
		packet.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
		packet.topology = RENDER_PRIMITIVE_TRIANGLE_LIST;
		packet.indexFormat = RENDER_FORMAT_R16_UINT;
		packet.vertexCount = vertices;
		packet.indexCount = static_cast<unsigned int>(indexCount);
		packet.indexed = true;
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT;
			++stage)
			packet.textures[stage] = m_gameTextures[stage];
		const auto queue = [&](const LegacyLogicalState &state) {
			packet.texturePresenceMask = state.texturePresenceMask;
			const RenderResult result = QueueGameSortedTriangles(state, packet,
				data.vertices, vertexBytes, data.indices, indexBytes, 0);
			if (result != RENDER_RESULT_OK)
				RecordGameFailure(result, caller, __LINE__);
			return result;
		};
		if (snapshotView)
		{
			if (!IsFiniteGameMatrix(data.billboardView))
				return invalid();
#ifdef _WIN64
			LegacyBillboardSnapshot lease;
			if (const LegacyLogicalState *held = lease.TryAcquire(data.billboardView))
				return queue(*held);
#endif
		}
		bool stateValid = false;
		LegacyLogicalState state = CaptureTrackedLegacyLogicalState(stateValid);
		if (!stateValid)
			return invalid();
		if (snapshotView)
		{
			// Owner completion processing can invalidate a prepared draw.
			// Never combine vertices packed with one view and another camera.
			const RenderMatrix4 identity;
			if (HasLegacyStatePublicationFailure() ||
				memcmp(state.constants.world.values, identity.values, sizeof(identity.values)) ||
				memcmp(state.constants.view.values, data.billboardView.values,
					sizeof(data.billboardView.values)))
				return invalid();
			state.constants.view = identity;
		}
		return queue(state);
	};

#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_RENDERER_HAS_D3D11) && \
	(defined(_CPPRTTI) || defined(__cpp_rtti))
	static const bool effectBatch = rts::performance::UseNativeDefaults() &&
		rts::performance::IsOne(rts::performance::Option("RTS_EFFECT_BATCH"));
	// Both direct callers admit the same fixed declaration. Verify the UP
	// ranges here even for a pinned command. The vertex bound proves both
	// products, and CanPrepareParticlePacket still checks every R16 byte.
	if (effectBatch && billboard && billboard->direct && billboard->pinned && snapshotView &&
		format == GAME_VERTEX_XYZNDUV2 && stride == 44U && vertices && vertices <= 65535U &&
		vertices % 4U == 0 && triangles == vertices / 2U)
	{
		const size_t vb = vertices * 44U, ib = triangles * 3U * sizeof(unsigned short);
		if (!data.vertices || !data.indices || data.vertexBytes != vb || data.indexBytes != ib)
			return invalid();
		const auto *sprite = SortedSpriteDeclaration(GAME_VERTEX_XYZNDUV2, 44U);
		if (m_billboardLane.measure) ++effectBatchDraws;
		if (auto result = tryParticle.operator()<true>(sprite, vb, ib)) return *result;
		return ordinary(sprite, vb, ib);
	}
#endif
	if (triangles == 0U || triangles > UINT_MAX / 3U || vertices == 0U ||
		vertices > 65535U || stride == 0U || format == 0U)
		return invalid();
	{
		size_t vertexBytes = 0;
		size_t indexCount = 0;
		size_t indexBytes = 0;
		if (data.vertices == 0 || data.indices == 0 ||
			!CheckedGameSizeMultiply(vertices, stride,
				&vertexBytes) ||
			!CheckedGameSizeMultiply(triangles, 3U, &indexCount) ||
			!CheckedGameSizeMultiply(indexCount, sizeof(unsigned short),
				&indexBytes) || data.vertexBytes != vertexBytes ||
			data.indexBytes != indexBytes)
			return invalid();
		const NativeDrawPacket *sprite = SortedSpriteDeclaration(format, stride);
#ifdef _WIN64
		if (auto result = tryParticle.operator()<false>(sprite, vertexBytes, indexBytes))
			return *result;
#endif
		return ordinary(sprite, vertexBytes, indexBytes);
	}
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

	// Validate each case before its first pipeline() access. After that
	// access the case must complete without failure or callbacks. Publish
	// once even for Gouraud or ambient, which have no pipeline field.
	using Pipeline = rts::render::LegacyPipelineState;
	std::optional<Pipeline> copy;
	Pipeline *target = nullptr;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	if (!m_ownerStream || !rts::render::IsPinnedNativeGameRenderOwner(this))
#endif
	{
		target = &copy.emplace();
		(void)rts::render::GetTrackedLegacyPipelineState(target);
	}
	const auto pipeline = [&]() -> Pipeline & {
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		if (!target) target = &Pipeline::BeginValidatedEdit();
#endif
		return *target;
	};
	std::optional<rts::render::LegacyFogConstants> fog;
	std::optional<rts::render::RenderFloat4> ambient;
	unsigned int normalizedStencilByte = 0;
	switch (state)
	{
	case rts::render::GAME_RENDER_STATE_ALPHA_BLEND_ENABLE:
		pipeline().blend.blendEnable = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_SOURCE_BLEND:
		if (!IsValidGameBlendFactor(value))
			goto invalid_state;
		pipeline().blend.sourceColor =
			static_cast<rts::render::RenderBlendFactor>(value);
		pipeline().blend.sourceAlpha =
			static_cast<rts::render::RenderBlendFactor>(value);
		break;
	case rts::render::GAME_RENDER_STATE_DESTINATION_BLEND:
		if (!IsValidGameBlendFactor(value))
			goto invalid_state;
		pipeline().blend.destinationColor =
			static_cast<rts::render::RenderBlendFactor>(value);
		pipeline().blend.destinationAlpha =
			static_cast<rts::render::RenderBlendFactor>(value);
		break;
	case rts::render::GAME_RENDER_STATE_COLOR_WRITE_MASK:
		if ((value & ~0x0fU) != 0U)
			goto invalid_state;
		pipeline().blend.colorWriteMask = value;
		break;
	case rts::render::GAME_RENDER_STATE_DEPTH_ENABLE:
		pipeline().depthStencil.depthEnable = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_DEPTH_WRITE:
		pipeline().depthStencil.depthWrite = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_DEPTH_FUNCTION:
		if (!IsValidGameCompare(value))
			goto invalid_state;
		pipeline().depthStencil.depthFunction =
			static_cast<rts::render::RenderCompareFunction>(value);
		break;
	case rts::render::GAME_RENDER_STATE_ALPHA_TEST_ENABLE:
		pipeline().alphaTestEnable = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_ALPHA_FUNCTION:
		if (!IsValidGameCompare(value))
			goto invalid_state;
		pipeline().alphaFunction =
			static_cast<rts::render::RenderCompareFunction>(value);
		break;
	case rts::render::GAME_RENDER_STATE_ALPHA_REFERENCE:
		if (value > 0xffU)
			goto invalid_state;
		pipeline().alphaReference = value;
		break;
	case rts::render::GAME_RENDER_STATE_TEXTURE_FACTOR:
		pipeline().textureFactor = value;
		break;
	case rts::render::GAME_RENDER_STATE_LIGHTING:
		pipeline().lightingEnable = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_NORMALIZE_NORMALS:
		pipeline().normalizeNormals = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_Z_BIAS:
		if (value > static_cast<unsigned int>(INT_MAX))
			goto invalid_state;
		// Positive game Z-bias brings coplanar geometry forward. The native
		// rasterizer adds signed bias to depth, so translate at this seam only.
		pipeline().rasterizer.depthBias = -static_cast<int>(value);
		break;
	case rts::render::GAME_RENDER_STATE_BLEND_OPERATION:
		if (!IsValidGameBlendOperation(value))
			goto invalid_state;
		pipeline().blend.colorOperation =
			static_cast<rts::render::RenderBlendOperation>(value);
		pipeline().blend.alphaOperation =
			static_cast<rts::render::RenderBlendOperation>(value);
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_ENABLE:
		pipeline().depthStencil.stencilEnable = value != 0;
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_FUNCTION:
		if (!IsValidGameCompare(value))
			goto invalid_state;
		pipeline().depthStencil.stencilFunction =
			static_cast<rts::render::RenderCompareFunction>(value);
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_REFERENCE:
		if (!NormalizeGameStencilByte(value, &normalizedStencilByte))
			goto invalid_state;
		pipeline().depthStencil.stencilReference = normalizedStencilByte;
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_READ_MASK:
		if (!NormalizeGameStencilByte(value, &normalizedStencilByte))
			goto invalid_state;
		pipeline().depthStencil.stencilReadMask = normalizedStencilByte;
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_WRITE_MASK:
		if (!NormalizeGameStencilByte(value, &normalizedStencilByte))
			goto invalid_state;
		pipeline().depthStencil.stencilWriteMask = normalizedStencilByte;
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_FAIL_OPERATION:
		if (!IsValidGameStencilOperation(value))
			goto invalid_state;
		pipeline().depthStencil.stencilFail =
			static_cast<rts::render::RenderStencilOperation>(value);
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_DEPTH_FAIL_OPERATION:
		if (!IsValidGameStencilOperation(value))
			goto invalid_state;
		pipeline().depthStencil.stencilDepthFail =
			static_cast<rts::render::RenderStencilOperation>(value);
		break;
	case rts::render::GAME_RENDER_STATE_STENCIL_PASS_OPERATION:
		if (!IsValidGameStencilOperation(value))
			goto invalid_state;
		pipeline().depthStencil.stencilPass =
			static_cast<rts::render::RenderStencilOperation>(value);
		break;
	case rts::render::GAME_RENDER_STATE_CULL_MODE:
		switch (value)
		{
		case rts::render::GAME_RENDER_CULL_NONE:
			pipeline().rasterizer.cullMode =
				rts::render::RENDER_CULL_NONE;
			break;
		case rts::render::GAME_RENDER_CULL_CLOCKWISE:
			pipeline().rasterizer.cullMode =
				rts::render::RENDER_CULL_BACK;
			// The legacy value names the discarded winding. D3D11 names
			// the surviving front faces when back-face culling is enabled.
			pipeline().rasterizer.frontCounterClockwise = true;
			break;
		case rts::render::GAME_RENDER_CULL_COUNTER_CLOCKWISE:
			pipeline().rasterizer.cullMode =
				rts::render::RENDER_CULL_BACK;
			pipeline().rasterizer.frontCounterClockwise = false;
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
			// Read before editing. An invalid pipeline ignores any stale fog.
			fog = rts::render::GetTrackedLegacyFogOrDefault();
			fog->enabled = value != 0;
			auto &mode = pipeline().fogMode;
			if (!value) mode = rts::render::RENDER_FOG_DISABLED;
			else if (mode == rts::render::RENDER_FOG_DISABLED) mode = rts::render::RENDER_FOG_LINEAR;
		}
		break;
	case rts::render::GAME_RENDER_STATE_FILL_MODE:
		if (value == rts::render::GAME_RENDER_FILL_POINT)
		{
			RecordGameFailure(rts::render::RENDER_RESULT_UNSUPPORTED, __FUNCTION__, __LINE__);
			return rts::render::RENDER_RESULT_UNSUPPORTED;
		}
		if (value == rts::render::GAME_RENDER_FILL_WIREFRAME)
			pipeline().rasterizer.fillMode =
				rts::render::RENDER_FILL_WIREFRAME;
		else if (value == rts::render::GAME_RENDER_FILL_SOLID)
			pipeline().rasterizer.fillMode = rts::render::RENDER_FILL_SOLID;
		else
			goto invalid_state;
		break;
	case rts::render::GAME_RENDER_STATE_AMBIENT_COLOR:
		ambient = rts::render::DecodeLegacyAmbientColor(value);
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

	if (copy) rts::render::TrackLegacyPipelineState(*copy);
	else
	{
		(void)pipeline();
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		if (m_measureMeshState)
			rts::render::GameRigidDrawBatch::AdmissionDiagnostics::Increment(m_streamStateEdits);
#endif
	}
	if (fog) rts::render::TrackLegacyFog(*fog);
	if (ambient) rts::render::TrackLegacyGlobalAmbient(*ambient);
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
	rts::render::ThreadedSortedDrawBatch *sortedDraws,
	const rts::render::NativeW3DSortedUpload *sortedUpload)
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
			textureBindingCache, sortedBatchBindingCache, sortedDraws, sortedUpload) :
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
	const bool awaitMatchingBegin = !m_renderer.IsFrameOpen();
	const NativeW3DSubmissionSequence identity = m_sortedPassIdentity;
	const RenderTargetBinding targetBinding = m_gameRenderTargetBinding;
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
	if (!awaitMatchingBegin && targetBinding.useBackBufferColor &&
		targetBinding.useBackBufferDepth && !packet.vertexBuffer.isValid() &&
		!packet.indexBuffer.isValid() && packet.textures[0].isValid())
	{
		const RenderResult queued = m_nativeSortingRenderer.QueueBackBufferSprites(
			m_resources, identity, targetBinding, m_gameViewport, state, packet,
			vertexData, vertexBytes, indexData, indexBytes, sphere);
		if (queued != RENDER_RESULT_OK)
			RecordGameFailure(queued, __FUNCTION__, __LINE__);
		return queued;
	}
	NativeSortedPass pass;
	pass.captured = true;
	pass.identity = identity;
	pass.target = targetBinding;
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
	rts::render::BufferDescriptor *allocatedDescriptor, bool reserveSprites)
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

	// A growing sprite cohort otherwise loses owner-side sorting and pays
	// synchronous creation and retirement at every new high-water mark.
	// Round each stream independently. Larger requests keep exact sizing.
	BufferDescriptor allocation = descriptor;
	if (reserveSprites)
	{
		const size_t quadBytes = descriptor.binding == RENDER_BUFFER_VERTEX ?
			4 * descriptor.stride : 6 * sizeof(unsigned short);
		for (size_t quads = 512; quads <= 8192; quads *= 2)
		{
			if (dataBytes <= quads * quadBytes)
			{
				allocation.byteCount = quads * quadBytes;
				break;
			}
		}
	}
	// Creation consumes the entire descriptor or no data. Never read past
	// the caller's span or mark spare bytes initialized on any backend.
	const bool prefix = allocation.byteCount != dataBytes;
	GpuHandle replacement;
	const RenderResult createResult = m_resources.CreateBuffer(allocation, prefix ? nullptr : data,
		prefix ? 0 : dataBytes, &replacement);
	if (createResult != RENDER_RESULT_OK)
	{
		return sorted_diag::NoteFailure(createResult, __FUNCTION__, __LINE__, "upload-create", dataBytes, descriptor.stride, descriptor.binding);
	}
	if (prefix)
	{
		const RenderResult update = m_resources.UpdateBuffer(replacement, data, dataBytes, 0,
			RENDER_BUFFER_UPDATE_DISCARD);
		if (update != RENDER_RESULT_OK)
		{
			if (!m_resources.RetireBuffer(replacement))
				RecordGameFailure(RENDER_RESULT_FAILED, __FUNCTION__, __LINE__);
			return sorted_diag::NoteFailure(update, __FUNCTION__, __LINE__, "upload-prefix", dataBytes, descriptor.stride, descriptor.binding);
		}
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
	*allocatedDescriptor = allocation;
	return RENDER_RESULT_OK;
}

rts::render::RenderResult NativeW3D2::SubmitNativeSortedBatch(
	const rts::render::NativeSortedDraw *draws, unsigned int drawCount,
	const void *vertexData, size_t vertexBytes, const void *indexData,
	size_t indexBytes, unsigned int *submittedDrawCount)
{
	return SubmitNativeSortedBatch(rts::render::NativeSortedBatch(draws, drawCount),
		vertexData, vertexBytes, indexData, indexBytes, submittedDrawCount);
}

rts::render::RenderResult NativeW3D2::SubmitNativeSortedBatch(
	const rts::render::NativeSortedBatch &batch,
	const void *vertexData, size_t vertexBytes, const void *indexData,
	size_t indexBytes, unsigned int *submittedDrawCount)
{
	const unsigned int drawCount = batch.drawCount;
	if (submittedDrawCount != 0) *submittedDrawCount = 0;
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	if (!IsOperational() || !batch.HasStorage() ||
		vertexData == 0 || vertexBytes == 0 || indexData == 0 ||
		indexBytes == 0 || submittedDrawCount == 0)
		return sorted_diag::NoteFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "batch-input", drawCount, vertexBytes, indexBytes);

	const rts::render::NativeDrawPacket &firstPacket = batch.sources[0].packet;
	if (firstPacket.vertexStride == 0 ||
		vertexBytes % firstPacket.vertexStride != 0)
		return sorted_diag::NoteFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "batch-vertex-stride", drawCount, vertexBytes, indexBytes, firstPacket.vertexStride);
	if (indexBytes % sizeof(unsigned short) != 0 ||
		indexBytes / sizeof(unsigned short) > 65535U)
		return sorted_diag::NoteFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "batch-index-size", drawCount, vertexBytes, indexBytes);

	// Check each complete source declaration once and every individual
	// range before either upload. Direct draws carry their own ranges.
	const unsigned int stride = firstPacket.vertexStride;
	const size_t indexCapacity = indexBytes / sizeof(unsigned short);
	const auto validRange = [&](const auto &range) {
		return range.vertexCount && range.indexCount && range.indexCount % 3 == 0 &&
			range.startIndex <= indexCapacity && range.indexCount <= indexCapacity - range.startIndex &&
			(!range.vertexOffset || range.vertexOffset % stride == 0) &&
			static_cast<uint64_t>(range.vertexCount) * stride + range.vertexOffset <= vertexBytes;
	};
	for (unsigned int i = 0; i < batch.sourceCount; ++i)
	{
		const rts::render::NativeDrawPacket &packet = batch.sources[i].packet;
		if (packet.vertexStride != stride || packet.vertexFormat != firstPacket.vertexFormat ||
			packet.topology != firstPacket.topology || packet.indexFormat != firstPacket.indexFormat ||
			!packet.indexed || (!batch.runs && !validRange(packet)))
			return sorted_diag::NoteFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "batch-draw-preflight", i, packet.vertexStride, packet.vertexOffset, packet.vertexCount, packet.startIndex, packet.indexCount);
	}
	if (batch.runs)
	{
		for (unsigned int i = 0; i < drawCount; ++i)
		{
			const rts::render::NativeSortedRun &run = batch.runs[i];
			if (run.source >= batch.sourceCount || !validRange(run))
				return sorted_diag::NoteFailure(rts::render::RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "batch-draw-preflight", i, stride, run.vertexOffset, run.vertexCount, run.startIndex, run.indexCount);
		}
	}

	bool reserveSprites = false;
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
	static const bool growth = rts::performance::IsOne(std::getenv("RTS_SORTED_GROWTH"));
	reserveSprites = growth && stride == rts::render::DeferredSortedSprites::Stride && m_renderer.IsThreaded();
#endif
	rts::render::BufferDescriptor vertexDescriptor;
	vertexDescriptor.byteCount = vertexBytes;
	vertexDescriptor.stride = firstPacket.vertexStride;
	vertexDescriptor.binding = rts::render::RENDER_BUFFER_VERTEX;
	vertexDescriptor.usage = rts::render::RENDER_USAGE_DYNAMIC;
	rts::render::RenderResult result = UploadTransientBuffer(vertexDescriptor,
		vertexData, vertexBytes, &m_sortedVertexBuffer,
		&m_sortedVertexDescriptor, reserveSprites);
	if (result != rts::render::RENDER_RESULT_OK)
		return sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "batch-upload", drawCount, vertexBytes, indexBytes);

	rts::render::BufferDescriptor indexDescriptor;
	indexDescriptor.byteCount = indexBytes;
	indexDescriptor.stride = sizeof(unsigned short);
	indexDescriptor.binding = rts::render::RENDER_BUFFER_INDEX;
	indexDescriptor.usage = rts::render::RENDER_USAGE_DYNAMIC;
	result = UploadTransientBuffer(indexDescriptor, indexData, indexBytes,
		&m_sortedIndexBuffer, &m_sortedIndexDescriptor, reserveSprites);
	if (result != rts::render::RENDER_RESULT_OK)
	{
		return sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "batch-upload", drawCount, vertexBytes, indexBytes);
	}

	rts::render::NativeW3DTextureBindingCache textureBindingCache;
	rts::render::NativeW3DSortedBatchBindingCache sortedBatchBindingCache;
	std::optional<rts::render::ThreadedSortedDrawBatch> sortedDraws;
	if (drawCount > 1) sortedDraws.emplace();
	const unsigned int sortedPublishDrawInterval = rts::render::NativeW3DSortedRunView::Capacity;
	static const bool sortedRunsEnabled = []() {
		const char *setting = rts::performance::Option("RTS_SORTED_RUNS");
		return !setting || strcmp(setting, "0") != 0;
	}();
	static const bool sortedCohortEnabled = []() {
		const char *setting = rts::performance::Option("RTS_SORTED_COHORT");
		return setting && strcmp(setting, "1") == 0;
	}();
	unsigned int drawIndex = 0, nextAttempt = 0;
	while (drawIndex < drawCount)
	{
		// Borrow only as far as the next publication. A queue split, growth
		// or callback stays on the ordinary path, with fresh upload handles.
		const unsigned int toPublish = sortedPublishDrawInterval - drawIndex % sortedPublishDrawInterval;
		const unsigned int remaining = drawCount - drawIndex;
		const unsigned int count = remaining < toPublish ? remaining : toPublish;
		unsigned int accepted = 0;
		if (sortedRunsEnabled && drawIndex >= nextAttempt && batch.runs && sortedDraws && count >= 2 &&
			IsOperational() && (m_sortedReplayActive || (!m_sortedFlushFailed && !m_sortedContextRestoreFailed)))
		{
			rts::render::NativeW3DSortedRunView views[sortedPublishDrawInterval];
			unsigned int ready = 0;
			for (; ready < count; ++ready)
			{
				const rts::render::NativeSortedRun &run = batch.runs[drawIndex + ready];
				if (run.source >= batch.sourceCount) break;
				const rts::render::NativeSortedDraw &source = batch.sources[run.source];
				views[ready] = {&source.state, &source.packet, run.vertexOffset,
					run.vertexCount, run.startIndex, run.indexCount};
			}
			const rts::render::NativeW3DSortedUpload upload = {m_sortedVertexBuffer, m_sortedIndexBuffer};
			result = m_renderer.TrySubmitSortedRuns(m_resources, upload, views, ready,
				textureBindingCache, sortedBatchBindingCache, *sortedDraws, accepted);
			// Mirror Resolve's scratch fields only for runs actually consumed.
			// A terminal queue rejection also resolved its own input. Leave the
			// untouched tail intact. Use ordinary admission through the next
			// publication to avoid repeatedly probing a short packet.
			const unsigned int resolved = accepted + (result != rts::render::RENDER_RESULT_OK ? 1U : 0U);
			if (sortedCohortEnabled)
				batch.ResolvePrefix(drawIndex, resolved);
			else
				for (unsigned int i = 0; i < resolved; ++i)
					(void)batch.Resolve(drawIndex + i);
			nextAttempt = drawIndex + count;
			drawIndex += accepted;
			*submittedDrawCount = drawIndex;
			if (result != rts::render::RENDER_RESULT_OK) break;
		}
		if (!accepted)
		{
			const rts::render::NativeW3DSortedUpload upload = {m_sortedVertexBuffer, m_sortedIndexBuffer};
			const rts::render::NativeSortedDraw *draw = batch.Resolve(drawIndex);
			if (!draw)
			{
				result = rts::render::RENDER_RESULT_INVALID_ARGUMENT;
				break;
			}
			result = SubmitGamePacket(draw->state, draw->packet,
				&textureBindingCache, &sortedBatchBindingCache, sortedDraws ? &*sortedDraws : 0, &upload);
			if (result != rts::render::RENDER_RESULT_OK) break;
			*submittedDrawCount = ++drawIndex;
		}
		// Admit work in the original order while the render owner executes
		// the preceding commands. The next iteration keeps using the same
		// buffer snapshots and binding caches.
		if (*submittedDrawCount % sortedPublishDrawInterval == 0U)
		{
			// A submission can pump callbacks. Never carry a borrowed owner
			// across the submission or a previous publication.
			if (auto *device = m_renderer.BorrowThreadedCompletionDevice())
				device->PublishPendingDraws();
		}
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
	return SubmitNativeSortedPassRuns(pass, rts::render::NativeSortedBatch(draws, drawCount),
		vertexData, vertexBytes, indexData, indexBytes, submittedDrawCount);
}

template<class Prepare, class Submit>
rts::render::RenderResult NativeW3D2::ReplayCapturedSortedPass(
	const rts::render::NativeSortedPass &pass, Prepare prepare, Submit submit)
{
	using namespace rts::render;
	if (!IsOperational() || !m_resources.IsOwnerThread() ||
		!m_renderer.IsFrameOpen() || m_sortedReplayActive)
		return sorted_diag::NoteFailure(RENDER_RESULT_INVALID_ARGUMENT, __FUNCTION__, __LINE__, "pass-preflight", pass.identity, m_renderer.IsFrameOpen(), m_sortedReplayActive);
	RenderResult result = ValidateGameRenderTargetBinding(pass.target, 0);
	if (result != RENDER_RESULT_OK)
		return sorted_diag::NoteFailure(result, __FUNCTION__, __LINE__, "pass-target-validation", pass.identity, pass.target.hasColor, pass.target.hasDepth);
	// A declined optional batch must not queue a target, viewport or restore.
	// Switching an output alone can invalidate its CPU recovery image.
	if (!prepare()) return RENDER_RESULT_OK;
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
			result = submit();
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
	RenderResult restored = RENDER_RESULT_FAILED;
	try { restored = RestoreSortedContext(); }
	catch (...) { m_sortedContextRestoreFailed = true; }
	if (restored != RENDER_RESULT_OK)
		sorted_diag::NoteFailure(restored, __FUNCTION__, __LINE__, "pass-context-restore", pass.identity);
	m_sortedReplayActive = false;
	return FirstNativeThreadedFailure(result, restored);
}

rts::render::RenderResult NativeW3D2::SubmitNativeSortedPassRuns(
	const rts::render::NativeSortedPass &pass,
	const rts::render::NativeSortedBatch &batch,
	const void *vertexData, size_t vertexBytes, const void *indexData,
	size_t indexBytes, unsigned int *submittedDrawCount)
{
	if (submittedDrawCount != 0) *submittedDrawCount = 0;
	const rts::render::RenderResult rigidBarrier = rts::render::FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != rts::render::RENDER_RESULT_OK) return rigidBarrier;
	using namespace rts::render;
	if (!pass.captured)
		return SubmitNativeSortedBatch(batch, vertexData, vertexBytes,
			indexData, indexBytes, submittedDrawCount);
	return ReplayCapturedSortedPass(pass, [] { return true; }, [&] {
		return SubmitNativeSortedBatch(batch, vertexData, vertexBytes, indexData, indexBytes, submittedDrawCount);
	});
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
rts::render::RenderResult NativeW3D2::TrySubmitNativeDeferredSprites(
	const rts::render::NativeSortedPass &pass, const rts::render::DeferredSortedSprites &sprites,
	bool &accepted)
{
	using namespace rts::render;
	accepted = false;
	if (!pass.captured || !pass.target.useBackBufferColor || !pass.target.useBackBufferDepth ||
		pass.target.hasColor || pass.target.hasDepth || !m_renderer.IsThreaded())
		return RENDER_RESULT_OK;
	const RenderResult rigidBarrier = FlushNativeGameRigidDraws(*this);
	if (rigidBarrier != RENDER_RESULT_OK) return rigidBarrier;

	// Growth and replacement still use the ordinary transactional uploads.
	// A warm pair is updated at offset zero with two exact DISCARD prefixes.
	if (!m_sortedVertexBuffer.isValid() || !m_sortedIndexBuffer.isValid())
	{
		m_nativeSortingRenderer.NoteDeferredScratchMiss(true);
		return RENDER_RESULT_OK;
	}
	if (m_sortedVertexDescriptor.binding != RENDER_BUFFER_VERTEX ||
		m_sortedVertexDescriptor.usage != RENDER_USAGE_DYNAMIC ||
		m_sortedVertexDescriptor.stride != sprites.declaration.vertexStride ||
		m_sortedIndexDescriptor.binding != RENDER_BUFFER_INDEX ||
		m_sortedIndexDescriptor.usage != RENDER_USAGE_DYNAMIC ||
		m_sortedIndexDescriptor.stride != sizeof(unsigned short))
		return RENDER_RESULT_OK;
	if (m_sortedVertexDescriptor.byteCount < sprites.vertices.size_bytes() ||
		m_sortedIndexDescriptor.byteCount < sprites.indices.size_bytes())
	{
		m_nativeSortingRenderer.NoteDeferredScratchMiss(false);
		return RENDER_RESULT_OK;
	}
	ThreadedDeferredSprites transaction(sprites);
	const RenderResult result = ReplayCapturedSortedPass(pass, [&] {
		const NativeW3DSortedUpload upload = {m_sortedVertexBuffer, m_sortedIndexBuffer};
		return m_renderer.PrepareDeferredSprites(m_resources, upload, transaction);
	}, [&] {
		const RenderResult submitted = m_renderer.SubmitPreparedSprites(m_resources, transaction);
		accepted = submitted == RENDER_RESULT_OK;
		return submitted;
	});
	// Keep the acknowledgement even if restoration failed. Publish only
	// after restoring the original context, without retaining a device pointer.
	if (accepted)
		if (auto *device = m_renderer.BorrowThreadedCompletionDevice())
			device->PublishPendingDraws();
	return result;
}
#endif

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
