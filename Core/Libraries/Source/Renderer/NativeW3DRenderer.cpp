#include "Renderer/NativeW3DRenderer.h"
#include "Renderer/RigidInstancingPolicy.h"
#include "Renderer/NativeW3DResources.h"
#include "Renderer/NativeW3DRenderState.h"
#include "Lib/FrameTimingDiagnostics.h"
#if defined(RTS_RENDERER_HAS_D3D11)
#include "Renderer/ThreadedRenderDevice.h"
#include "Lib/PipelineExecutionPolicy.h"
#endif

#include <assert.h>
#include <limits.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>

namespace rts
{
namespace render
{
namespace
{
void PopulateLegacyLayout(const RenderVertexLayout &source,
	LegacyVertexLayout &destination)
{
	destination.stride = source.stride;
	destination.elementCount = source.elementCount;
	destination.preTransformed = source.preTransformed;
	for (unsigned int index = 0; index < source.elementCount; ++index)
	{
		destination.elements[index].semantic = source.elements[index].semantic;
		destination.elements[index].semanticIndex =
			source.elements[index].semanticIndex;
		destination.elements[index].format = source.elements[index].format;
		destination.elements[index].byteOffset = source.elements[index].byteOffset;
	}
}

bool IsCompactPositionColorLayout(const RenderVertexLayout &layout,
	unsigned int vertexStride)
{
	return vertexStride == sizeof(float) * 4 &&
		layout.stride == vertexStride && !layout.preTransformed &&
		layout.elementCount == 2 &&
		layout.elements[0].semantic == RENDER_VERTEX_SEMANTIC_POSITION &&
		layout.elements[0].semanticIndex == 0 &&
		layout.elements[0].format == RENDER_VERTEX_DATA_FLOAT3 &&
		layout.elements[0].byteOffset == 0 &&
		layout.elements[1].semantic == RENDER_VERTEX_SEMANTIC_DIFFUSE &&
		layout.elements[1].semanticIndex == 0 &&
		layout.elements[1].format == RENDER_VERTEX_DATA_COLOR_BGRA8 &&
		layout.elements[1].byteOffset == sizeof(float) * 3;
}

bool ComputeDeclaredVertexStart(const NativeDrawPacket &packet,
	unsigned int *declaredStart)
{
	if (declaredStart == 0)
	{
		return false;
	}
	if (!packet.indexed)
	{
		*declaredStart = packet.startVertex;
		return true;
	}

	// Indexed draws address vertexBuffer[baseVertex + index].  The legacy
	// minimumVertexIndex is the minimum raw index declared by the caller; keep
	// the signed base offset legal while rejecting negative or overflowing
	// effective ranges before consulting the initialized-byte proof.
	if (packet.baseVertex >= 0)
	{
		const unsigned int base = static_cast<unsigned int>(packet.baseVertex);
		if (base > UINT_MAX - packet.minimumVertexIndex)
		{
			return false;
		}
		*declaredStart = base + packet.minimumVertexIndex;
		return true;
	}
	const unsigned int magnitude = static_cast<unsigned int>(
		-(packet.baseVertex + 1)) + 1U;
	if (magnitude > packet.minimumVertexIndex)
	{
		return false;
	}
	*declaredStart = packet.minimumVertexIndex - magnitude;
	return true;
}

}

struct NativeW3DRenderer::DeferredShutdown
{
	explicit DeferredShutdown(NativeW3DRenderState *requestedState) :
		state(requestedState), device(0), detached(false), entry()
	{
	}

	NativeW3DRenderState *state;
	IRenderDevice *device;
	bool detached;
	NativeW3DOwnerFallbackEntry entry;
};

NativeW3DRendererDescriptor::NativeW3DRendererDescriptor() :
	width(0), height(0), adapterIndex(UINT_MAX), enableDebugLayer(false),
	enableVsync(true), allowSoftwareFallback(true), multisampleCount(1)
{
}

NativeDrawPacket::NativeDrawPacket() :
	vertexStride(0), vertexOffset(0), indexOffset(0),
	indexFormat(RENDER_FORMAT_R16_UINT),
	vertexFormat(RENDER_VERTEX_POSITION3_COLOR),
	topology(RENDER_PRIMITIVE_TRIANGLE_LIST), texturePresenceMask(0),
	vertexCount(0), startVertex(0), indexCount(0), startIndex(0),
	minimumVertexIndex(0),
	baseVertex(0), indexed(false)
{
}

NativeW3DRenderer::NativeW3DRenderer() :
	m_state(0), m_recoveryResources(0), m_frameOpen(false),
	m_frameFailure(RENDER_RESULT_OK),
	m_ownsBackend(false), m_borrowedMode(false)
{
}

NativeW3DRenderer::~NativeW3DRenderer()
{
	if (m_state != 0)
	{
		if (!IsOwnerThread())
		{
			const RenderResult deferredResult = DeferShutdownOnOwner();
			if (deferredResult != RENDER_RESULT_OK)
			{
				// The queue is the only safe handoff for a threaded backend. A
				// closed/unbound owner is terminally abandoned rather than
				// invoking ThreadedRenderDevice::shutdown from this thread.
				fputs("NativeW3DRenderer off-owner shutdown deferred/retained\n",
					stderr);
			}
			return;
		}
		if (m_ownsBackend)
		{
			Shutdown();
		}
		else
		{
			m_state->Release();
			m_state = 0;
		}
	}
}

RenderResult NativeW3DRenderer::Initialize(void *window,
	const NativeW3DRendererDescriptor &descriptor)
{
	if (m_state != 0 || m_borrowedMode || window == 0 || descriptor.width == 0 ||
		descriptor.height == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}

#if !defined(RTS_RENDERER_HAS_D3D11)
	// The native facade has no backend implementation on the legacy compiler
	// lane.  Keep the public neutral contract linkable and fail explicitly
	// instead of naming the C++20 threaded factory or manufacturing an OOM
	// result for an unavailable backend.
	(void)window;
	(void)descriptor;
	return RENDER_RESULT_UNSUPPORTED;
#else
	ThreadedRenderOptions threadedOptions;
	// Native product rendering owns one dedicated backend thread.  Preserve the
	// process-wide serial policy as a mode switch: serial remains a dedicated
	// owner (and therefore keeps the same lifecycle/publication contract), while
	// parallel permits bounded producer/owner overlap.
	threadedOptions.serial = !rts::UseParallelPipelines();
	IRenderDevice *device = CreateThreadedD3D11RenderDevice(threadedOptions);
	if (device == 0)
	{
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	RenderDeviceParameters parameters;
	parameters.backend = RENDER_BACKEND_D3D11;
	parameters.window = window;
	parameters.width = descriptor.width;
	parameters.height = descriptor.height;
	parameters.adapterIndex = descriptor.adapterIndex;
	parameters.multisampleCount = descriptor.multisampleCount;
	parameters.enableDebugLayer = descriptor.enableDebugLayer;
	parameters.enableVsync = descriptor.enableVsync;
	parameters.allowSoftwareFallback = descriptor.allowSoftwareFallback;
	const RenderResult result = device->initialize(parameters);
	if (result != RENDER_RESULT_OK)
	{
		delete device;
		return result;
	}
	IRenderContext *context = device->immediateContext();
	if (context == 0)
	{
		device->shutdown();
		delete device;
		return RENDER_RESULT_FAILED;
	}
	NativeW3DRenderState *state = NativeW3DRenderState::Create();
	if (state == 0)
	{
		device->shutdown();
		delete device;
		return RENDER_RESULT_OUT_OF_MEMORY;
	}
	if (state->BindOwner() != RENDER_RESULT_OK ||
		state->AttachBackend(device, context) != RENDER_RESULT_OK)
	{
		state->Release();
		device->shutdown();
		delete device;
		return RENDER_RESULT_FAILED;
	}
	m_state = state;
	m_ownsBackend = true;
	return RENDER_RESULT_OK;
#endif
}

RenderResult NativeW3DRenderer::Shutdown()
{
	if (m_state == 0)
	{
		return RENDER_RESULT_OK;
	}
	if (!IsOwnerThread())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (!m_ownsBackend)
	{
		if (m_frameOpen)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		m_state->Release();
		m_state = 0;
		m_frameOpen = false;
		m_frameFailure = RENDER_RESULT_OK;
		return RENDER_RESULT_OK;
	}
	if (m_state->BoundResourceTables() != 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	const RenderResult admissionResult = m_state->BeginShutdown();
	unsigned int drained = 0;
	const RenderResult cleanupResult = admissionResult == RENDER_RESULT_OK ?
		m_state->DrainCleanup(0, &drained) : admissionResult;
	IRenderDevice *device = m_state->Device();
	if (device != 0)
	{
		device->shutdown();
		delete device;
	}
	m_state->DetachBackend();
	m_state->Release();
	m_state = 0;
	m_frameOpen = false;
	m_frameFailure = RENDER_RESULT_OK;
	m_ownsBackend = false;
	return cleanupResult;
}

RenderResult NativeW3DRenderer::BeginFrame()
{
	IRenderContext *context = m_state == 0 ? 0 : m_state->Context();
	if (context == 0 || m_frameOpen || !IsOwnerThread())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	// Producer-side destruction is bounded so a worker burst cannot consume an
	// entire render frame.  Shutdown drains the remaining accepted work before
	// releasing the backend.
	unsigned int drained = 0;
	const RenderResult cleanupResult = m_state->DrainCleanup(64, &drained);
	if (cleanupResult != RENDER_RESULT_OK)
	{
		return cleanupResult;
	}
	m_frameFailure = RENDER_RESULT_OK;
	const RenderResult result = context->beginFrame();
	if (result == RENDER_RESULT_OK)
	{
		m_frameOpen = true;
	}
	return result;
}

RenderResult NativeW3DRenderer::SetViewport(const RenderViewport &viewport)
{
	return SetViewportInternal(viewport, true);
}

RenderResult NativeW3DRenderer::SetViewportExternal(
	const RenderViewport &viewport)
{
	return SetViewportInternal(viewport, false);
}

RenderResult NativeW3DRenderer::SetRenderTargetsExternal(
	const RenderTargetBinding &binding)
{
	IRenderContext *context = m_state == 0 ? 0 : m_state->Context();
	if (context == 0 || !IsOwnerThread())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	return context->setRenderTargets(binding);
}

RenderResult NativeW3DRenderer::ClearExternal(unsigned int clearFlags,
	const RenderFloat4 &color, float depth, unsigned int stencil)
{
	IRenderContext *context = m_state == 0 ? 0 : m_state->Context();
	if (context == 0 || !IsOwnerThread())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	return context->clearTargets(clearFlags, color, depth, stencil);
}

RenderResult NativeW3DRenderer::CaptureBackBuffer(void *destination,
	size_t destinationBytes, size_t destinationRowPitch, RenderFormat *format)
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	if (device == 0 || !IsOwnerThread() || destination == 0 ||
		destinationBytes == 0 || destinationRowPitch == 0 || format == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	return device->captureBackBuffer(destination, destinationBytes,
		destinationRowPitch, format);
}

RenderResult NativeW3DRenderer::SetViewportInternal(
	const RenderViewport &viewport, bool requireFacadeFrame)
{
	IRenderContext *context = m_state == 0 ? 0 : m_state->Context();
	if (context == 0 || (requireFacadeFrame && !m_frameOpen))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	return context->setViewport(viewport.x, viewport.y, viewport.width,
		viewport.height, viewport.minimumDepth, viewport.maximumDepth);
}

RenderResult NativeW3DRenderer::Submit(const NativeW3DResources &resources,
	const LegacyLogicalState &state,
	const NativeDrawPacket &packet)
{
	return SubmitInternal(resources, state, packet, true, 0, 0);
}

RenderResult NativeW3DRenderer::SubmitExternal(
	const NativeW3DResources &resources, const LegacyLogicalState &state,
	const NativeDrawPacket &packet)
{
	return SubmitInternal(resources, state, packet, false, 0, 0);
}

bool NativeW3DRenderer::SupportsRigidInstancing() const
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	return device != 0 && device->isOperational() &&
		device->supportsRigidInstancing();
}

RenderResult NativeW3DRenderer::SubmitInstanced(
	const NativeW3DResources &resources, const LegacyLogicalState &state,
	const NativeDrawPacket &packet, const RenderMatrix4 *worlds,
	unsigned int instanceCount)
{
	return SubmitInstancedInternal(resources, state, packet, worlds,
		instanceCount, true);
}

RenderResult NativeW3DRenderer::SubmitInstancedExternal(
	const NativeW3DResources &resources, const LegacyLogicalState &state,
	const NativeDrawPacket &packet, const RenderMatrix4 *worlds,
	unsigned int instanceCount)
{
	return SubmitInstancedInternal(resources, state, packet, worlds,
		instanceCount, false);
}

RenderResult NativeW3DRenderer::SubmitInstancedInternal(
	const NativeW3DResources &resources, const LegacyLogicalState &state,
	const NativeDrawPacket &packet, const RenderMatrix4 *worlds,
	unsigned int instanceCount, bool requireFacadeFrame)
{
	if (worlds == 0 || instanceCount < 2 ||
		instanceCount > RENDER_RIGID_INSTANCE_MAX || !packet.indexed)
		return RENDER_RESULT_INVALID_ARGUMENT;
	IRenderContext *context = m_state == 0 ? 0 : m_state->Context();
	// Context() already checked this thread. Keep the independent table,
	// generation, admission and live backend checks in IsBoundTo.
	if (context == 0 || (requireFacadeFrame && !m_frameOpen))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (!resources.IsBoundTo(this))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (!packet.vertexBuffer.isValid())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (packet.vertexStride == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (packet.vertexLayout.stride != packet.vertexStride)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (packet.vertexCount == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (packet.vertexLayout.elementCount >
		RenderVertexLayout::MAX_ELEMENT_COUNT)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	unsigned int declaredVertexStart = 0;
	if (!ComputeDeclaredVertexStart(packet, &declaredVertexStart))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (packet.vertexCount > UINT_MAX - declaredVertexStart)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (!resources.IsVertexRangeValidForSubmission(packet.vertexBuffer,
		packet.vertexStride, packet.vertexOffset, declaredVertexStart,
		packet.vertexCount))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (packet.indexed && !resources.IsIndexRangeValidForSubmission(
		packet.indexBuffer, packet.indexFormat, packet.indexOffset,
		packet.startIndex, packet.indexCount))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if ((packet.texturePresenceMask & ~((1U << LEGACY_TEXTURE_STAGE_COUNT) - 1U)) != 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		const bool expected = (packet.texturePresenceMask & (1U << stage)) != 0;
		const bool supplied = packet.textures[stage].isValid();
		if (expected != supplied || !resources.IsTextureValidOrEmpty(packet.textures[stage]))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
	}
	for (unsigned int i = 0; i < instanceCount; ++i)
		if (!RigidInstancingWorldValid(worlds[i]))
			return RENDER_RESULT_INVALID_ARGUMENT;
	// These are the only clean fallback returns. No state, uploads or queued
	// commands have been accepted before this complete preparation succeeds.
	if (!SupportsRigidInstancing() || !RigidInstancingDrawEligible(packet, state))
		return RENDER_RESULT_UNSUPPORTED;

#if defined(RTS_RENDERER_HAS_D3D11)
	IRenderDevice *const queueDevice = m_state->Device();
	if (IsThreadedRenderDevice(queueDevice))
	{
		ThreadedIndexedInstancedDraw draw(state);
		PopulateLegacyLayout(packet.vertexLayout, draw.shared.layout);
		draw.shared.vertexFormat = packet.vertexFormat;
		draw.shared.useVertexFormat = false;
		draw.shared.texturePresenceMask = packet.texturePresenceMask;
		draw.shared.vertexBuffer = packet.vertexBuffer;
		draw.shared.vertexStride = packet.vertexStride;
		draw.shared.vertexOffset = packet.vertexOffset;
		draw.shared.indexBuffer = packet.indexBuffer;
		draw.shared.indexFormat = packet.indexFormat;
		draw.shared.indexOffset = packet.indexOffset;
		draw.shared.topology = packet.topology;
		draw.shared.bindIndexBuffer = true;
		draw.shared.indexCount = packet.indexCount;
		draw.shared.startIndex = packet.startIndex;
		draw.shared.baseVertex = packet.baseVertex;
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
			draw.shared.textures[stage] = packet.textures[stage];
		draw.instanceCount = instanceCount;
		for (unsigned int i = 0; i < instanceCount; ++i)
			draw.worlds[i] = worlds[i];
		const RenderResult admitted = SubmitThreadedIndexedInstancedDraw(
			queueDevice, draw);
		// A backend/wrapper capability inconsistency is terminal here. Never
		// expose UNSUPPORTED after entering admission as permission to replay.
		return admitted == RENDER_RESULT_UNSUPPORTED ? RENDER_RESULT_FAILED : admitted;
	}
#endif
	LegacyVertexLayout layout;
	PopulateLegacyLayout(packet.vertexLayout, layout);
	RenderResult result = context->setLegacyStateForInstancedDraw(state, layout,
		packet.texturePresenceMask);
	if (result == RENDER_RESULT_OK)
		result = context->setVertexBuffer(packet.vertexBuffer,
			packet.vertexStride, packet.vertexOffset);
	for (unsigned int textureStage = 0; result == RENDER_RESULT_OK &&
		textureStage < LEGACY_TEXTURE_STAGE_COUNT; ++textureStage)
		result = context->setTexture(textureStage, packet.textures[textureStage]);
	if (result == RENDER_RESULT_OK)
		result = context->setPrimitiveTopology(packet.topology);
	if (result == RENDER_RESULT_OK)
		result = context->setIndexBuffer(packet.indexBuffer, packet.indexFormat,
			packet.indexOffset);
	if (result == RENDER_RESULT_OK)
		result = context->drawIndexedInstanced(packet.indexCount,
			packet.startIndex, packet.baseVertex, worlds, instanceCount);
	return result == RENDER_RESULT_UNSUPPORTED ? RENDER_RESULT_FAILED : result;
}

RenderResult NativeW3DRenderer::SubmitInternal(
	const NativeW3DResources &resources, const LegacyLogicalState &state,
	const NativeDrawPacket &packet, bool requireFacadeFrame,
	NativeW3DTextureBindingCache *textureBindingCache,
	NativeW3DSortedBatchBindingCache *sortedBatchBindingCache,
	ThreadedSortedDrawBatch *sortedDraws)
{
#if !defined(RTS_RENDERER_HAS_D3D11)
	(void)sortedDraws;
#endif
	IRenderContext *context = m_state == 0 ? 0 : m_state->Context();
	// Context() already checked this thread. Keep the independent table,
	// generation, admission and live backend checks in IsBoundTo.
	if (context == 0 || (requireFacadeFrame && !m_frameOpen))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (!resources.IsBoundTo(this))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (!packet.vertexBuffer.isValid())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (packet.vertexStride == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (packet.vertexLayout.stride != packet.vertexStride)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (packet.vertexCount == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (packet.vertexLayout.elementCount >
		RenderVertexLayout::MAX_ELEMENT_COUNT)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	unsigned int declaredVertexStart = 0;
	if (!ComputeDeclaredVertexStart(packet, &declaredVertexStart))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (packet.vertexCount > UINT_MAX - declaredVertexStart)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (!resources.IsVertexRangeValidForSubmission(packet.vertexBuffer,
		packet.vertexStride, packet.vertexOffset, declaredVertexStart,
		packet.vertexCount))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if (packet.indexed && !resources.IsIndexRangeValidForSubmission(
		packet.indexBuffer, packet.indexFormat, packet.indexOffset,
		packet.startIndex, packet.indexCount))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	if ((packet.texturePresenceMask & ~((1U << LEGACY_TEXTURE_STAGE_COUNT) - 1U)) != 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		const bool expected = (packet.texturePresenceMask & (1U << stage)) != 0;
		const bool supplied = packet.textures[stage].isValid();
		if (expected != supplied || !resources.IsTextureValidOrEmpty(packet.textures[stage]))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
	}
	// The compact native position/color stream has a real untextured shader and
	// canonical input layout in D3D11.  Route that exact declaration through the
	// explicit enum path; setLegacyStateForLayout historically receives the
	// textured compatibility enum and would bind POSITION3_NORMAL_COLOR_TEX1 to
	// this four-float stream.  All other packets retain the declaration-aware
	// compatibility path.
	#if defined(RTS_RENDERER_HAS_D3D11)
	IRenderDevice *const queueDevice = packet.indexed ? m_state->Device() : 0;
	if (IsThreadedRenderDevice(queueDevice))
	{
		auto populate = [&](ThreadedIndexedDraw &draw) {
			// Restore newly inactive elements when a scratch layout shrinks.
			if (draw.layout.elementCount > packet.vertexLayout.elementCount)
				draw.layout = LegacyVertexLayout();
			PopulateLegacyLayout(packet.vertexLayout, draw.layout);
			draw.vertexFormat = packet.vertexFormat;
			draw.useVertexFormat = packet.texturePresenceMask == 0 &&
				packet.vertexFormat == RENDER_VERTEX_POSITION3_COLOR &&
				IsCompactPositionColorLayout(packet.vertexLayout, packet.vertexStride);
			draw.texturePresenceMask = packet.texturePresenceMask;
			draw.vertexBuffer = packet.vertexBuffer; draw.vertexStride = packet.vertexStride;
			draw.vertexOffset = packet.vertexOffset;
			draw.indexBuffer = packet.indexBuffer; draw.indexFormat = packet.indexFormat;
			draw.indexOffset = packet.indexOffset; draw.topology = packet.topology;
			draw.bindIndexBuffer = sortedBatchBindingCache == 0 ||
				!sortedBatchBindingCache->IsIndexBufferKnown(packet.indexBuffer,
					packet.indexFormat, packet.indexOffset);
			draw.indexCount = packet.indexCount; draw.startIndex = packet.startIndex;
			draw.baseVertex = packet.baseVertex;
			for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
				draw.textures[stage] = packet.textures[stage];
		};
		RenderResult admitted;
		if (sortedDraws != 0)
		{
			populate(sortedDraws->scratch);
			admitted = sortedDraws->Submit(queueDevice, state);
		}
		else
		{
			ThreadedDrawWriter writer(queueDevice);
			if (ThreadedIndexedDraw *draw = writer.Prepare())
			{
				populate(*draw);
				admitted = writer.Submit(state);
			}
			else
			{
				ThreadedIndexedDraw owned(state);
				populate(owned);
				admitted = SubmitThreadedIndexedDraw(queueDevice, owned);
			}
		}
		if (admitted == RENDER_RESULT_OK)
		{
			if (textureBindingCache != 0) textureBindingCache->Acknowledge(packet.textures);
			if (sortedBatchBindingCache != 0)
				sortedBatchBindingCache->Acknowledge(packet.topology, packet.indexBuffer,
					packet.indexFormat, packet.indexOffset);
		}
		return admitted;
	}
	#endif
	RenderResult result = RENDER_RESULT_OK;
	if (packet.texturePresenceMask == 0 &&
		packet.vertexFormat == RENDER_VERTEX_POSITION3_COLOR &&
		IsCompactPositionColorLayout(packet.vertexLayout, packet.vertexStride))
	{
		result = context->setLegacyState(state,
			RENDER_VERTEX_POSITION3_COLOR, 0);
	}
	else
	{
		LegacyVertexLayout legacyLayout;
		PopulateLegacyLayout(packet.vertexLayout, legacyLayout);
		result = context->setLegacyStateForLayout(state,
			legacyLayout, packet.texturePresenceMask);
	}
	if (result != RENDER_RESULT_OK)
	{
		return result;
	}
	result = context->setVertexBuffer(packet.vertexBuffer,
		packet.vertexStride, packet.vertexOffset);
	if (result != RENDER_RESULT_OK)
	{
		return result;
	}
	if (textureBindingCache != 0)
	{
		result = textureBindingCache->Bind(context, packet.textures);
		if (result != RENDER_RESULT_OK)
		{
			return result;
		}
	}
	else
	{
		for (unsigned int textureStage = 0;
			textureStage < LEGACY_TEXTURE_STAGE_COUNT; ++textureStage)
		{
			result = context->setTexture(textureStage,
				packet.textures[textureStage]);
			if (result != RENDER_RESULT_OK)
			{
				return result;
			}
		}
	}
	result = sortedBatchBindingCache != 0 ?
		sortedBatchBindingCache->BindTopology(context, packet.topology) :
		context->setPrimitiveTopology(packet.topology);
	if (result != RENDER_RESULT_OK)
	{
		return result;
	}
	if (!packet.indexed)
	{
		result = context->draw(packet.vertexCount, packet.startVertex);
		return result;
	}
	result = sortedBatchBindingCache != 0 ?
		sortedBatchBindingCache->BindIndexBuffer(context, packet.indexBuffer,
			packet.indexFormat, packet.indexOffset) :
		context->setIndexBuffer(packet.indexBuffer, packet.indexFormat,
			packet.indexOffset);
	if (result != RENDER_RESULT_OK)
	{
		return result;
	}
	result = context->drawIndexed(packet.indexCount, packet.startIndex,
		packet.baseVertex);
	return result;
}

RenderResult NativeW3DRenderer::GetBackBufferInfo(
	RenderBackBufferInfo *info) const
{
	IRenderDevice *device = info == 0 || m_state == 0 ? 0 : m_state->Device();
	if (device == 0)
		return RENDER_RESULT_INVALID_ARGUMENT;
	return device->getBackBufferInfo(info);
}

RenderResult NativeW3DRenderer::GetTextureFilterCapabilities(
	RenderTextureFilterCapabilities *capabilities) const
{
	IRenderDevice *device = capabilities == 0 || m_state == 0 ? 0 : m_state->Device();
	if (device == 0)
		return RENDER_RESULT_INVALID_ARGUMENT;
	return device->getTextureFilterCapabilities(capabilities);
}

RenderResult NativeW3DRenderer::EndFrame(bool present)
{
	IRenderContext *context = m_state == 0 ? 0 : m_state->Context();
	if (context == 0 || !m_frameOpen || !IsOwnerThread())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	const RenderResult frameFailure = m_frameFailure;
	m_frameFailure = RENDER_RESULT_OK;
	const RenderResult endResult = context->endFrame();
	m_frameOpen = false;
	if (endResult != RENDER_RESULT_OK)
	{
		// ThreadedRenderDevice::endFrame marks the producer packet ended before
		// returning a producer-side command failure. A visible direct caller still
		// needs a sealed packet; the aggregate's non-present path finalizes it
		// explicitly after any readback/cancellation work.
	#if defined(RTS_RENDERER_HAS_D3D11)
		if (IsThreadedRenderDevice(m_state->Device()))
			FinalizeEndedFrame(false);
	#endif
		return endResult;
	}
	if (frameFailure != RENDER_RESULT_OK)
	{
	#if defined(RTS_RENDERER_HAS_D3D11)
		if (IsThreadedRenderDevice(m_state->Device()))
			FinalizeEndedFrame(false);
	#endif
		return frameFailure;
	}
	if (!present)
		return RENDER_RESULT_OK;
	return FinalizeEndedFrame(present);
}

RenderResult NativeW3DRenderer::FinalizeEndedFrame(bool present)
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	if (device == 0 || m_frameOpen || !IsOwnerThread())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	#if defined(RTS_RENDERER_HAS_D3D11)
	if (IsThreadedRenderDevice(device))
		return SubmitThreadedRenderFrame(device, present);
	#endif
	if (!present)
		return RENDER_RESULT_OK;
	return device->present();
}

RenderResult NativeW3DRenderer::Present()
{
	return FinalizeEndedFrame(true);
}

RenderResult NativeW3DRenderer::DrainFailedRecoveryCleanup(
	NativeW3DRenderState *state, unsigned int *drained)
{
	if (state == 0 || drained == 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	// A failed recovery has already discarded the backend allocation table.
	// Publish that terminal authority before queue Close races any producer.
	state->MarkBackendTerminal();
	const RenderResult closeResult = state->BeginShutdown();
	if (closeResult != RENDER_RESULT_OK)
	{
		return closeResult;
	}
	// Recovery has already made the backend non-operational.  Unpublish it
	// before accepted cleanup runs so callbacks can release their tokens
	// without calling through a stale backend pointer.
	const RenderResult detachResult = state->DetachBackend(true);
	if (detachResult != RENDER_RESULT_OK)
	{
		return detachResult;
	}
	return state->DrainCleanup(0, drained);
}

RenderResult NativeW3DRenderer::RecoverDevice()
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	if (device == 0 || m_frameOpen || !IsOwnerThread() || !m_ownsBackend)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	const RenderResult result = device->recoverDevice();
	if (result != RENDER_RESULT_OK)
	{
		// D3D11RenderDevice tears down its native context on failed recovery.
		// The facade must make the same terminal transition before a caller can
		// observe it again; retaining m_context would permit a later frame to
		// call through a released immediate-context object.
		unsigned int drained = 0;
		DrainFailedRecoveryCleanup(m_state, &drained);
		device->shutdown();
		delete device;
		m_state->Release();
		m_state = 0;
		m_frameOpen = false;
		m_frameFailure = RENDER_RESULT_OK;
		m_ownsBackend = false;
		return result;
	}
	IRenderContext *context = device->immediateContext();
	if (context == 0)
	{
		unsigned int drained = 0;
		DrainFailedRecoveryCleanup(m_state, &drained);
		device->shutdown();
		delete device;
		m_state->Release();
		m_state = 0;
		m_frameOpen = false;
		m_frameFailure = RENDER_RESULT_OK;
		m_ownsBackend = false;
		return RENDER_RESULT_FAILED;
	}
	const unsigned int expectedResourceTables = m_recoveryResources == 0 ? 0U : 1U;
	RenderResult publicationResult =
		m_state->BoundResourceTables() == expectedResourceTables &&
		(m_recoveryResources == 0 ||
			m_recoveryResources->IsBoundTo(this)) ?
			m_state->ReplaceContext(context) : RENDER_RESULT_INVALID_ARGUMENT;
	if (publicationResult == RENDER_RESULT_OK && m_recoveryResources != 0)
	{
		publicationResult =
			m_recoveryResources->RestoreStaticBuffersAfterRecovery();
	}
	if (publicationResult != RENDER_RESULT_OK)
	{
		// Context publication and buffer restoration are one transaction. A
		// partially restored facade must become terminal before any later frame
		// can observe stale mutable bytes or only a subset of static geometry.
		unsigned int drained = 0;
		DrainFailedRecoveryCleanup(m_state, &drained);
		device->shutdown();
		delete device;
		m_state->Release();
		m_state = 0;
		m_frameOpen = false;
		m_frameFailure = RENDER_RESULT_OK;
		m_ownsBackend = false;
		return publicationResult;
	}
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DRenderer::Resize(unsigned int width, unsigned int height)
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	if (device == 0 || m_frameOpen || !IsOwnerThread() || !m_ownsBackend)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	const unsigned int expectedResourceTables = m_recoveryResources == 0 ? 0U : 1U;
	if (m_state->BoundResourceTables() != expectedResourceTables ||
		(m_recoveryResources != 0 &&
			!m_recoveryResources->IsBoundTo(this)))
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	RenderBackBufferInfo previousInfo;
	const bool havePreviousInfo =
		device->getBackBufferInfo(&previousInfo) == RENDER_RESULT_OK;
	bool recovered = false;
	RenderResult result = device->resizeWithRecovery(width, height,
		&recovered);
	if (result == RENDER_RESULT_OK && recovered)
	{
		// A successful resize may have replaced every native resource. Publish
		// the new backend epoch before any surviving GPU-only lease is queried.
		result = m_state->ReplaceContext(device->immediateContext());
	}
	bool restoredPreviousTargets = false;
	if (result != RENDER_RESULT_OK && result != RENDER_RESULT_DEVICE_REMOVED &&
		havePreviousInfo && m_state->IsOperational() &&
		device->isOperational() && device->immediateContext() != 0)
	{
		RenderBackBufferInfo currentInfo;
		restoredPreviousTargets =
			device->getBackBufferInfo(&currentInfo) == RENDER_RESULT_OK &&
			currentInfo.width == previousInfo.width &&
			currentInfo.height == previousInfo.height;
	}
	bool resourcesPublished = true;
	if ((result == RENDER_RESULT_OK || restoredPreviousTargets) &&
		width != 0 && height != 0 &&
		m_recoveryResources != 0)
	{
		const RenderResult publicationResult = recovered ?
			m_recoveryResources->RestoreStaticBuffersAfterRecovery() :
			m_recoveryResources->RepublishStaticBuffersAfterResize();
		resourcesPublished = publicationResult == RENDER_RESULT_OK;
		if (!resourcesPublished)
			result = publicationResult;
	}
	// A failed resize can still have restored the old native targets. Recheck
	// static buffer publication because ResizeBuffers may have recovered a
	// removed device before its one permitted retry failed.
	if (restoredPreviousTargets && resourcesPublished)
		return result;
	if (result != RENDER_RESULT_OK)
	{
		unsigned int drained = 0;
		DrainFailedRecoveryCleanup(m_state, &drained);
		device->shutdown();
		delete device;
		m_state->Release();
		m_state = 0;
		m_frameOpen = false;
		m_frameFailure = RENDER_RESULT_OK;
		m_ownsBackend = false;
	}
	return result;
}

RenderResult NativeW3DRenderer::SetSwapInterval(unsigned int interval)
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	if (device == 0 || m_frameOpen || !IsOwnerThread())
		return RENDER_RESULT_INVALID_ARGUMENT;
	return device->setSwapInterval(interval);
}

RenderResult NativeW3DRenderer::GetSwapInterval(unsigned int *interval) const
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	if (device == 0 || m_frameOpen || !IsOwnerThread() || interval == 0)
		return RENDER_RESULT_INVALID_ARGUMENT;
	return device->getSwapInterval(interval);
}

RenderResult NativeW3DRenderer::SetGamma(float gamma, float brightness,
	float contrast, bool calibrate, bool useLimit)
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	if (device == 0 || m_frameOpen || !IsOwnerThread())
		return RENDER_RESULT_INVALID_ARGUMENT;
	return device->setGamma(gamma, brightness, contrast, calibrate, useLimit);
}

bool NativeW3DRenderer::IsInitialized() const
{
	rts::frame_timing::SampledScope readinessTiming(rts::frame_timing::RendererReadinessCheckSampled64);
	// IsOperational proves owner affinity and attached pointers together. No
	// callback or wait intervenes before the live backend readiness observation.
	return m_state != 0 && m_state->IsOperational() &&
		m_state->m_device->isOperational();
}

bool NativeW3DRenderer::IsFrameOpen() const
{
	return m_frameOpen;
}

unsigned int NativeW3DRenderer::PendingCleanup() const
{
	return m_state == 0 ? 0 : m_state->PendingCleanup();
}

bool NativeW3DRenderer::IsOwnerThread() const
{
	return m_state != 0 && m_state->IsOwnerThread();
}

bool NativeW3DRenderer::HasBackendState() const
{
	return m_state != 0;
}

bool NativeW3DRenderer::IsThreaded() const
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
#if defined(RTS_RENDERER_HAS_D3D11)
	return device != 0 && IsThreadedRenderDevice(device);
#else
	(void)device;
	return false;
#endif
}

IRenderDevice *NativeW3DRenderer::BorrowThreadedCompletionDevice() const
{
	// Device() proves owner affinity. Queued foreign cleanup does not change
	// that affinity; only a later owner lifecycle/drain can detach the backend.
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
#if defined(RTS_RENDERER_HAS_D3D11)
	return device != 0 && IsThreadedRenderDevice(device) ? device : 0;
#else
	(void)device;
	return 0;
#endif
}

bool NativeW3DRenderer::IsBackendOperational() const
{
	rts::frame_timing::SampledScope readinessTiming(rts::frame_timing::RendererReadinessCheckSampled64);
	return m_state != 0 && m_state->IsOperational() &&
		m_state->m_device->isOperational();
}

bool NativeW3DRenderer::CanRecoverDevice() const
{
	return !m_frameOpen && HasRecoverableOwnedDevice();
}

bool NativeW3DRenderer::HasRecoverableOwnedDevice() const
{
	return m_state != 0 && m_ownsBackend &&
		IsOwnerThread() && m_state->IsOperational() &&
		m_state->Device() != 0;
}

uint64_t NativeW3DRenderer::LastThreadedSubmissionSequence() const
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
#if defined(RTS_RENDERER_HAS_D3D11)
	return device == 0 ? 0 : LastThreadedRenderFrameSequence(device);
#else
	(void)device;
	return 0;
#endif
}

uint64_t NativeW3DRenderer::CurrentThreadedFrameSequence() const
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
#if defined(RTS_RENDERER_HAS_D3D11)
	return device == 0 ? 0 : CurrentThreadedRenderFrameSequence(device);
#else
	(void)device;
	return 0;
#endif
}

bool NativeW3DRenderer::PollThreadedCompletion(
	ThreadedRenderFrameCompletion *completion)
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
#if defined(RTS_RENDERER_HAS_D3D11)
	return device != 0 && IsThreadedRenderDevice(device) && IsOwnerThread() &&
		PollThreadedRenderCompletion(device, completion);
#else
	(void)device;
	(void)completion;
	return false;
#endif
}

RenderResult NativeW3DRenderer::DrainThreaded()
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	if (device == 0 || !IsOwnerThread())
		return RENDER_RESULT_INVALID_ARGUMENT;
#if defined(RTS_RENDERER_HAS_D3D11)
	return IsThreadedRenderDevice(device) ? DrainThreadedRenderDevice(device) :
		RENDER_RESULT_UNSUPPORTED;
#else
	(void)device;
	return RENDER_RESULT_UNSUPPORTED;
#endif
}

RenderResult NativeW3DRenderer::CancelThreadedFrame(RenderResult reason)
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	if (device == 0 || !IsOwnerThread())
		return RENDER_RESULT_INVALID_ARGUMENT;
#if defined(RTS_RENDERER_HAS_D3D11)
	if (!IsThreadedRenderDevice(device))
		return RENDER_RESULT_UNSUPPORTED;
	const uint64_t frameSequence = CurrentThreadedRenderFrameSequence(device);
	const uint64_t previousSequence = LastThreadedRenderFrameSequence(device);
	// A facade-side frame failure precedes the requested cancellation reason.
	// Pass that first failure into the producer packet so serial completion and
	// parallel completion publish the same non-present frame outcome.
	const RenderResult frameReason = m_frameFailure == RENDER_RESULT_OK ?
		reason : m_frameFailure;
	const RenderResult result = CancelThreadedRenderFrame(device, frameReason);
	const uint64_t currentSequence = CurrentThreadedRenderFrameSequence(device);
	const uint64_t submittedSequence = LastThreadedRenderFrameSequence(device);
	// INVALID_ARGUMENT can be the already-latched result of a successfully
	// sealed frame. Clear facade state only when the exact recording sequence
	// was accepted; an unaccepted/no-open cancellation remains fail-closed.
	const bool sealed = frameSequence != 0 && currentSequence == 0 &&
		submittedSequence == frameSequence && submittedSequence != previousSequence;
	if (sealed)
	{
		m_frameOpen = false;
		m_frameFailure = RENDER_RESULT_OK;
	}
	return result;
#else
	(void)device;
	(void)reason;
	return RENDER_RESULT_UNSUPPORTED;
#endif
}

bool NativeW3DRenderer::GetThreadedMetrics(ThreadedRenderMetrics *metrics) const
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
#if defined(RTS_RENDERER_HAS_D3D11)
	return device != 0 && IsThreadedRenderDevice(device) && IsOwnerThread() &&
		GetThreadedRenderMetrics(device, metrics);
#else
	(void)device;
	(void)metrics;
	return false;
#endif
}

void NativeW3DRenderer::RecordFrameFailure(RenderResult result)
{
	if (result != RENDER_RESULT_OK && m_frameOpen && IsOwnerThread() &&
		m_frameFailure == RENDER_RESULT_OK)
	{
		m_frameFailure = result;
	}
}

RenderResult NativeW3DRenderer::DeferShutdownOnOwner()
{
	if (m_state == 0)
		return RENDER_RESULT_OK;
	if (IsOwnerThread())
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (!m_ownsBackend)
	{
		// Borrowed backends are owned by the bridge. Releasing this facade's
		// state reference is thread-safe; detaching the borrowed device is not
		// and remains the bridge owner's responsibility.
		m_state->Release();
		m_state = 0;
		m_recoveryResources = 0;
		m_frameOpen = false;
		m_frameFailure = RENDER_RESULT_OK;
		m_borrowedMode = false;
		return RENDER_RESULT_OK;
	}

	DeferredShutdown *deferred = new (std::nothrow) DeferredShutdown(m_state);
	if (deferred == 0)
		return RENDER_RESULT_OUT_OF_MEMORY;
	const RenderResult enqueueResult = m_state->EnqueueFallbackCleanup(
		CompleteDeferredShutdown, deferred, ReleaseDeferredShutdown,
		&deferred->entry);
	if (enqueueResult != RENDER_RESULT_OK)
	{
		delete deferred;
		return enqueueResult;
	}

	// The deferred context now owns the renderer's final state reference. It
	// will close the owner queue, detach the backend, and delete the device on
	// the producer before releasing that reference.
	m_state = 0;
	m_recoveryResources = 0;
	m_frameOpen = false;
	m_frameFailure = RENDER_RESULT_OK;
	m_ownsBackend = false;
	m_borrowedMode = false;
	return RENDER_RESULT_OK;
}

void NativeW3DRenderer::CompleteDeferredShutdown(void *context)
{
	DeferredShutdown *deferred = static_cast<DeferredShutdown *>(context);
	if (deferred == 0 || deferred->state == 0 ||
		!deferred->state->IsOwnerThread())
		throw 1;
	NativeW3DRenderState *state = deferred->state;
	if (!deferred->detached)
	{
		// NativeW3D2's resource-table fallback is queued before this renderer
		// fallback (the renderer is destroyed last), so a non-zero count means a
		// terminal resource callback still needs an owner retry.
		if (state->BoundResourceTables() != 0)
			throw 1;
		const RenderResult closeResult = state->BeginShutdown();
		if (closeResult != RENDER_RESULT_OK)
			throw 1;
		deferred->device = state->m_device;
		if (state->DetachBackend() != RENDER_RESULT_OK)
			throw 1;
		deferred->detached = true;
	}
	if (deferred->device != 0)
	{
		deferred->device->shutdown();
		delete deferred->device;
		deferred->device = 0;
	}
}

void NativeW3DRenderer::ReleaseDeferredShutdown(void *context)
{
	DeferredShutdown *deferred = static_cast<DeferredShutdown *>(context);
	if (deferred == 0)
		return;
	if (deferred->state != 0)
		deferred->state->Release();
	delete deferred;
}

RenderResult NativeW3DRenderer::AttachBorrowedState(
	NativeW3DRenderState *state)
{
	if (m_state != 0 || m_borrowedMode || state == 0 || !state->IsOperational() ||
		!state->IsOwnerThread())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	state->AddRef();
	m_state = state;
	m_frameOpen = false;
	m_frameFailure = RENDER_RESULT_OK;
	m_ownsBackend = false;
	m_borrowedMode = true;
	return RENDER_RESULT_OK;
}

RenderResult NativeW3DRenderer::DetachBorrowedState()
{
	if (m_state == 0)
	{
		m_borrowedMode = false;
		return RENDER_RESULT_OK;
	}
	if (m_ownsBackend || m_frameOpen || !m_state->IsOwnerThread())
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	m_state->Release();
	m_state = 0;
	m_frameFailure = RENDER_RESULT_OK;
	m_borrowedMode = false;
	return RENDER_RESULT_OK;
}
}
}
