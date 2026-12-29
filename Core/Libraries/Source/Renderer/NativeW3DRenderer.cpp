#include "Renderer/NativeW3DRenderer.h"
#include "Renderer/DeferredSortedSprites.h"
#include "Renderer/RigidInstancingPolicy.h"
#include "Renderer/ShadowBatchPolicy.h"
#if defined(_WIN64)
#include "Renderer/ImmutableShadowBatch.h"
#endif
#include "Renderer/NativeW3DResources.h"
#include "Renderer/NativeW3DRenderState.h"
#include "Lib/FrameTimingDiagnostics.h"
#include "Renderer/ThreadedRenderDevice.h"
#if defined(RTS_RENDERER_HAS_D3D11)
#include "Lib/PipelineExecutionPolicy.h"
#include "ThreadedDrawPadding.h"
#include <cstddef>
#include <type_traits>
#endif

#include <assert.h>
#include <limits.h>
#include <new>
#include <stdio.h>
#include <string.h>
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

template<class IndexedDraw>
bool ComputeIndexedVertexStart(const IndexedDraw &packet, unsigned int *declaredStart)
{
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

bool ComputeDeclaredVertexStart(const NativeDrawPacket &packet,
	unsigned int *declaredStart)
{
	if (!declaredStart) return false;
	if (packet.indexed) return ComputeIndexedVertexStart(packet, declaredStart);
	*declaredStart = packet.startVertex;
	return true;
}

#if defined(RTS_RENDERER_HAS_D3D11)
template<class Bindings, class Range>
void PopulateMeshBindings(const Bindings &packet, const Range &range,
	RenderPrimitiveTopology topology, unsigned mask, ThreadedIndexedDraw &shared)
{
	PopulateLegacyLayout(packet.vertexLayout, shared.layout);
	shared.vertexFormat = packet.vertexFormat;
	shared.useVertexFormat = false;
	shared.texturePresenceMask = mask;
	detail::ClearDrawInputPadding(shared);
	shared.vertexBuffer = packet.vertexBuffer;
	shared.vertexStride = packet.vertexStride;
	shared.vertexOffset = packet.vertexOffset;
	shared.indexBuffer = packet.indexBuffer;
	shared.indexFormat = packet.indexFormat;
	shared.indexOffset = packet.indexOffset;
	shared.topology = topology;
	shared.bindIndexBuffer = true;
	shared.indexCount = range.indexCount;
	shared.startIndex = range.startIndex;
	shared.baseVertex = range.baseVertex;
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		shared.textures[stage] = packet.textures[stage];
}

void PopulateRigidBindings(const NativeDrawPacket &packet, ThreadedIndexedDraw &shared)
{
	PopulateMeshBindings(packet, packet, packet.topology, packet.texturePresenceMask, shared);
}

// Called only for an uninterrupted native writer loan. Keep the *whole*
// validated declaration, including inactive elements and its own padding.
// Never compare inactive source elements or the padding after preTransformed.
template<class Bindings, class Range>
bool RetainMeshInputs(const Bindings &packet, const Range &range,
	RenderPrimitiveTopology topology, unsigned mask, ThreadedIndexedDraw &draw)
{
	using A = LegacyVertexElement;
	using B = RenderVertexElement;
	static_assert(std::is_trivially_copyable<A>::value && std::is_trivially_copyable<B>::value &&
		sizeof(A) == sizeof(B) && sizeof(A) == sizeof(A::semantic) + sizeof(A::semanticIndex) +
			sizeof(A::format) + sizeof(A::byteOffset) &&
		offsetof(A, semantic) == offsetof(B, semantic) && offsetof(A, semanticIndex) == offsetof(B, semanticIndex) &&
		offsetof(A, format) == offsetof(B, format) && offsetof(A, byteOffset) == offsetof(B, byteOffset),
		"Active vertex elements must have identical, padding-free representations");
	const RenderVertexLayout &layout = packet.vertexLayout;
	if (!draw.bindIndexBuffer || draw.vertexBuffer != packet.vertexBuffer || draw.indexBuffer != packet.indexBuffer ||
		draw.indexFormat != packet.indexFormat || draw.indexOffset != packet.indexOffset ||
		draw.vertexStride != packet.vertexStride || draw.topology != topology ||
		draw.vertexFormat != packet.vertexFormat || draw.texturePresenceMask != mask ||
		draw.layout.stride != layout.stride || draw.layout.elementCount != layout.elementCount ||
		draw.layout.preTransformed != layout.preTransformed ||
		draw.useVertexFormat != (!mask && packet.vertexFormat == RENDER_VERTEX_POSITION3_COLOR &&
			IsCompactPositionColorLayout(layout, packet.vertexStride)) ||
		memcmp(draw.layout.elements, layout.elements, layout.elementCount * sizeof(B)) != 0)
		return false;
	draw.vertexOffset = packet.vertexOffset;
	draw.indexCount = range.indexCount;
	draw.startIndex = range.startIndex;
	draw.baseVertex = range.baseVertex;
	// The queue independently checks the handles and address bounds.
	memcpy(draw.textures, packet.textures, sizeof(draw.textures));
	return true;
}
#endif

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
#ifdef _WIN64
	if (device && m_state->m_ownerView.operational)
		return m_state->m_ownerView.operational->load(std::memory_order_acquire) &&
			m_state->m_ownerView.rigid->load(std::memory_order_acquire);
#endif
	return device != 0 && device->isOperational() &&
		device->supportsRigidInstancing();
}

bool NativeW3DRenderer::SupportsRigidRanges() const
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	return device != 0 && device->isOperational() && device->supportsRigidRanges();
}

bool NativeW3DRenderer::SupportsLitRigidRanges() const
{
	IRenderDevice *device = m_state == 0 ? 0 : m_state->Device();
	return device != 0 && device->isOperational() && device->supportsLitRigidRanges();
}

RenderResult NativeW3DRenderer::SubmitLitRigidRanges(
	const NativeW3DResources &resources, const LegacyLogicalState &state,
	const NativeDrawPacket &packet, const RenderMatrix4 *worlds,
	const RenderRigidRange *ranges, unsigned int count,
	const RenderRigidLightRun *runs, unsigned int runCount)
{
	if (!ranges || !runs)
		return RENDER_RESULT_INVALID_ARGUMENT;
	return SubmitInstancedInternal(resources, state, packet, worlds, count, true,
		ranges, runs, runCount);
}

RenderResult NativeW3DRenderer::SubmitRigidRanges(
	const NativeW3DResources &resources, const LegacyLogicalState &state,
	const NativeDrawPacket &packet, const RenderMatrix4 *worlds,
	const RenderRigidRange *ranges, unsigned int count)
{
	if (!ranges) return RENDER_RESULT_INVALID_ARGUMENT;
	return SubmitInstancedInternal(resources, state, packet, worlds, count, true, ranges);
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
	unsigned int instanceCount, bool requireFacadeFrame, const RenderRigidRange *ranges,
	const RenderRigidLightRun *runs, unsigned int runCount, unsigned int certifiedWorlds)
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
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
	// Require the exact queue before tail validation and capability queries.
	// A proxy must not be able to opt in by rebinding during a callback.
	const bool drawPages = ranges && m_state && m_state->m_ownerView.drawPages;
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
	const bool instanceWriter = !ranges && m_state && m_state->m_ownerView.instanceWriter;
#endif
#endif
	if (ranges)
	{
		// Inspect caller-owned lighting only after proving owner and frame
		// admission. All range and binding checks still precede any setup.
		if (runs && !ValidRigidLightRuns(runs, runCount, instanceCount))
			return RENDER_RESULT_INVALID_ARGUMENT;
		const RenderRigidRange &first = ranges[0];
		if (packet.topology != RENDER_PRIMITIVE_TRIANGLE_LIST ||
			packet.indexFormat != RENDER_FORMAT_R16_UINT || packet.indexOffset % 2 ||
			packet.startVertex != first.startVertex || packet.vertexCount != first.vertexCount ||
			packet.minimumVertexIndex != first.minimumVertexIndex || packet.baseVertex != first.baseVertex ||
			packet.startIndex != first.startIndex || packet.indexCount != first.indexCount ||
			!rigid_instancing_detail::Equal(state.constants.world, worlds[0]))
			return RENDER_RESULT_INVALID_ARGUMENT;
		// No callbacks or writes in this loop. Only a complete initialized
		// image in the current epoch can replace the per-range slot lookups.
		size_t vertexLimit = 0, indexLimit = 0;
#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
		const bool full = drawPages && instanceCount >= 4 &&
			resources.TryRigidRangeLimits(packet, vertexLimit, indexLimit);
#else
		const bool full = false;
#endif
		for (unsigned int i = 0; i < instanceCount; ++i)
		{
			const RenderRigidRange &range = ranges[i];
			if (!range.indexCount || range.indexCount % 3 || range.startIndex > UINT_MAX - range.indexCount ||
				!range.vertexCount || range.minimumVertexIndex >= 65536U ||
				range.vertexCount > 65536U - range.minimumVertexIndex)
				return RENDER_RESULT_INVALID_ARGUMENT;
			// The packet already proved initialized bytes for the first range.
			// Other ranges can repeat, overlap or walk the shared buffers backwards.
			if (!i) continue;
			unsigned int start = 0;
			if (!ComputeIndexedVertexStart(range, &start) || range.vertexCount > UINT_MAX - start)
				return RENDER_RESULT_INVALID_ARGUMENT;
			if (full)
			{
				if (start + range.vertexCount > vertexLimit || range.startIndex + range.indexCount > indexLimit)
					return RENDER_RESULT_INVALID_ARGUMENT;
			}
			else if (!resources.IsVertexRangeValidForSubmission(packet.vertexBuffer,
					packet.vertexStride, packet.vertexOffset, start, range.vertexCount) ||
				!resources.IsIndexRangeValidForSubmission(packet.indexBuffer,
					packet.indexFormat, packet.indexOffset, range.startIndex, range.indexCount))
				return RENDER_RESULT_INVALID_ARGUMENT;
		}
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
	// Only the native aggregate's private batch can certify individual
	// immutable copies. All public submitters pass zero. The queue still
	// owns its complete image and the backend builds every normal matrix.
	for (unsigned int i = 0; i < instanceCount; ++i, certifiedWorlds >>= 1)
		if (!(certifiedWorlds & 1U) && !RigidInstancingWorldValid(worlds[i]))
			return RENDER_RESULT_INVALID_ARGUMENT;
	// These are the only clean fallback returns. No state, uploads or queued
	// commands have been accepted before this complete preparation succeeds.
	const bool supported = runs ? SupportsLitRigidRanges() :
		ranges ? SupportsRigidRanges() : SupportsRigidInstancing();
	if (!supported || !RigidInstancingDrawEligible(packet, state))
		return RENDER_RESULT_UNSUPPORTED;

#if defined(RTS_RENDERER_HAS_D3D11)
	IRenderDevice *const queueDevice = m_state->Device();
	if (IsThreadedRenderDevice(queueDevice))
	{
		if (ranges)
		{
#if defined(_WIN64)
			if (drawPages && m_state->m_ownerView.drawPages)
			{
				ThreadedDrawWriter writer(queueDevice->threadedDevice());
				if (auto *shared = writer.PrepareRanges(queueDevice, context, instanceCount, runCount))
				{
					// Restore inactive elements, too, when a shorter layout
					// follows a longer one in the reusable binding record.
					if (shared->layout.elementCount > packet.vertexLayout.elementCount)
						shared->layout = LegacyVertexLayout();
					PopulateRigidBindings(packet, *shared);
					const RenderResult admitted = writer.SubmitRanges(state, worlds, ranges,
						instanceCount, runs, runCount);
					return admitted == RENDER_RESULT_UNSUPPORTED ? RENDER_RESULT_FAILED : admitted;
				}
			}
#endif
			ThreadedRigidRangeDraw draw(state);
			PopulateRigidBindings(packet, draw.shared);
			draw.count = instanceCount;
			for (unsigned int i = 0; i < instanceCount; ++i)
			{
				draw.worlds[i] = worlds[i];
				draw.ranges[i] = ranges[i];
			}
			const RenderResult admitted = runs ?
				SubmitThreadedLitRigidRangeDraw(queueDevice, draw, runs, runCount) :
				SubmitThreadedRigidRangeDraw(queueDevice, draw);
			return admitted == RENDER_RESULT_UNSUPPORTED ? RENDER_RESULT_FAILED : admitted;
		}
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		if (instanceWriter && m_state->m_ownerView.instanceWriter)
		{
			ThreadedDrawWriter writer(queueDevice->threadedDevice());
			if (auto *shared = writer.PrepareInstances(queueDevice, context, instanceCount))
			{
				// The reusable scratch must retain the same inactive declaration
				// bytes as a freshly constructed complete draw.
				if (shared->layout.elementCount > packet.vertexLayout.elementCount)
					shared->layout = LegacyVertexLayout();
				PopulateRigidBindings(packet, *shared);
				const RenderResult admitted = writer.SubmitInstances(state, worlds, instanceCount);
				return admitted == RENDER_RESULT_UNSUPPORTED ? RENDER_RESULT_FAILED : admitted;
			}
		}
#endif
		ThreadedIndexedInstancedDraw draw(state);
		PopulateRigidBindings(packet, draw.shared);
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
		result = runs ? context->drawLitRigidRanges(worlds, ranges, instanceCount, runs, runCount) :
			ranges ? context->drawRigidRanges(worlds, ranges, instanceCount) :
			context->drawIndexedInstanced(packet.indexCount,
				packet.startIndex, packet.baseVertex, worlds, instanceCount);
	return result == RENDER_RESULT_UNSUPPORTED ? RENDER_RESULT_FAILED : result;
}

#if defined(_WIN64)
RenderResult NativeW3DRenderer::SubmitImmutableShadowVolumes(const NativeW3DResources &resources,
	const LegacyLogicalState &state, const GpuHandle *textures,
	const ImmutableShadowDraw *draws, unsigned int count)
{
	IRenderContext *context = m_state ? m_state->Context() : 0;
	IRenderDevice *device = m_state ? m_state->Device() : 0;
	if (!context || !device || !device->isOperational() || !m_frameOpen ||
		!resources.IsBoundTo(this) || !textures ||
		(state.texturePresenceMask & ~((1U << LEGACY_TEXTURE_STAGE_COUNT) - 1U)))
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (!device->supportsImmutableShadowBatch() || !ShadowBatchEligible(state))
		return RENDER_RESULT_UNSUPPORTED;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__))
	ThreadedDrawWriter writer(device->threadedDevice());
#endif
	if (!ValidImmutableShadowBatch(draws, count))
		return RENDER_RESULT_INVALID_ARGUMENT;
	const RenderMatrix4 last = ImmutableShadowWorld(draws[count - 1]);
	if (std::memcmp(state.constants.world.values, last.values, sizeof(last.values)) != 0)
		return RENDER_RESULT_INVALID_ARGUMENT;
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		const bool expected = (state.texturePresenceMask & (1U << stage)) != 0;
		if (expected != textures[stage].isValid() ||
			(expected && !resources.IsTextureValidOrEmpty(textures[stage])))
			return RENDER_RESULT_INVALID_ARGUMENT;
	}

	// The backend owns temporary geometry buffers. Preserve logical VB/IB
	// bindings and issue all other shared state through the ordinary context.
	LegacyVertexLayout layout;
	layout.stride = 3 * sizeof(float);
	layout.elementCount = 1;
	layout.preTransformed = false;
	layout.elements[0].semantic = RENDER_VERTEX_SEMANTIC_POSITION;
	layout.elements[0].semanticIndex = 0;
	layout.elements[0].format = RENDER_VERTEX_DATA_FLOAT3;
	layout.elements[0].byteOffset = 0;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_M_X64) || defined(__x86_64__))
	const RenderResult pair = writer.TryAppendValidatedShadow(device, context, state, layout, textures, draws, count);
	if (pair != RENDER_RESULT_UNSUPPORTED) return pair;
#endif
	RenderResult result = context->setLegacyStateForLayout(state, layout, state.texturePresenceMask);
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT && result == RENDER_RESULT_OK; ++stage)
		result = context->setTexture(stage, textures[stage]);
	if (result == RENDER_RESULT_OK)
		result = context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST);
	if (result == RENDER_RESULT_OK)
		result = context->drawImmutableShadowBatch(draws, count);
	// No unsupported fallback once even the first state command was issued.
	return result == RENDER_RESULT_UNSUPPORTED ? RENDER_RESULT_FAILED : result;
}
#endif

RenderResult NativeW3DRenderer::SubmitShadowVolumes(const NativeW3DResources &resources,
	const LegacyLogicalState &state, const NativeDrawPacket &packet,
	const RenderShadowVolume *volumes, unsigned int count)
{
	if (!volumes || count < 2 || count > RENDER_SHADOW_VOLUME_MAX ||
		!packet.indexed || packet.vertexStride != 3 * sizeof(float) ||
		packet.vertexOffset || packet.indexOffset || packet.indexFormat != RENDER_FORMAT_R16_UINT ||
		packet.topology != RENDER_PRIMITIVE_TRIANGLE_LIST ||
		packet.vertexLayout.preTransformed || packet.vertexLayout.elementCount != 1 ||
		packet.vertexLayout.elements[0].semantic != RENDER_VERTEX_SEMANTIC_POSITION ||
		packet.vertexLayout.elements[0].semanticIndex != 0 ||
		packet.vertexLayout.elements[0].format != RENDER_VERTEX_DATA_FLOAT3 ||
		packet.vertexLayout.elements[0].byteOffset != 0)
		return RENDER_RESULT_INVALID_ARGUMENT;
	IRenderDevice *device = m_state ? m_state->Device() : 0;
	if (!device || !device->isOperational() || !m_frameOpen || !resources.IsBoundTo(this))
		return RENDER_RESULT_INVALID_ARGUMENT;
	if (!device->supportsShadowBatch() || !ShadowBatchEligible(state))
		return RENDER_RESULT_UNSUPPORTED;
	unsigned int total = 0;
	for (unsigned int i = 0; i < count; ++i)
	{
		const RenderShadowVolume &v = volumes[i];
		if (!v.vertexCount || v.vertexStart >= 16384U || v.vertexCount > 16384U - v.vertexStart ||
			!v.indexCount || v.indexCount % 3 || v.indexStart >= 49152U ||
			v.indexCount > 49152U - v.indexStart || v.indexCount > 49152U - total ||
			!resources.IsVertexRangeValidForSubmission(packet.vertexBuffer, packet.vertexStride,
				0, v.vertexStart, v.vertexCount) ||
			!resources.IsIndexRangeValidForSubmission(packet.indexBuffer, packet.indexFormat,
				0, v.indexStart, v.indexCount))
			return RENDER_RESULT_INVALID_ARGUMENT;
		total += v.indexCount;
		for (unsigned int j = 0; j < i; ++j)
			if (v.vertexStart < volumes[j].vertexStart + volumes[j].vertexCount &&
				volumes[j].vertexStart < v.vertexStart + v.vertexCount)
				return RENDER_RESULT_UNSUPPORTED;
	}
	// No fallback is safe beyond the first state change or queue admission.
	const RenderResult result = SubmitInternal(resources, state, packet, true,
		0, 0, 0, 0, volumes, count);
	return result == RENDER_RESULT_UNSUPPORTED ? RENDER_RESULT_FAILED : result;
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
bool NativeW3DRenderer::PrepareDeferredSprites(NativeW3DResources &resources,
	const NativeW3DSortedUpload &upload, ThreadedDeferredSprites &transaction)
{
#if defined(RTS_RENDERER_HAS_D3D11)
	const auto &sprites = transaction.sprites;
	using Batch = DeferredSortedSprites;
	if (!m_frameOpen || !m_state || !m_state->Context() || !resources.IsBoundTo(this))
		return false;
	IRenderDevice *device = m_state->Device();
	const NativeDrawPacket &first = sprites.declaration;
	if (!device || !first.indexed || first.indexFormat != RENDER_FORMAT_R16_UINT ||
		first.topology != RENDER_PRIMITIVE_TRIANGLE_LIST || first.vertexStride != Batch::Stride ||
		first.vertexLayout.stride != first.vertexStride ||
		first.vertexLayout.elementCount > RenderVertexLayout::MAX_ELEMENT_COUNT ||
		sprites.vertices.empty() || sprites.vertices.size() % Batch::Stride ||
		sprites.vertices.size() > 65536U * Batch::Stride || sprites.triangles.empty() ||
		sprites.triangles.size() > Batch::MaxTriangles || sprites.indices.size() != 3 * sprites.triangles.size() ||
		sprites.sources.empty() || sprites.sources.size() > Batch::MaxSources ||
		sprites.bindings.empty() || sprites.bindings.size() > Batch::MaxBindings)
		return false;

	// Validate every possible first binding before the first resource
	// mutation. The sorter already verified common geometry and all R16
	// indices. A miss resumes ordinary per-run admission and retry handling.
	for (const auto &binding : sprites.bindings)
	{
		if (!binding.state || !binding.textures || binding.group >= sprites.bindings.size() ||
			(binding.mask >> LEGACY_TEXTURE_STAGE_COUNT) ||
			binding.state->pipeline.vertexProgram != RENDER_LEGACY_VERTEX_FIXED_FUNCTION ||
			binding.state->pipeline.nPatchEnable)
			return false;
		for (unsigned stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		{
			const GpuHandle texture = binding.textures[stage];
			if (texture.isValid() != ((binding.mask & (1U << stage)) != 0) ||
				(texture.isValid() && !resources.IsTextureValidOrEmpty(texture)))
				return false;
		}
	}
	auto &draw = transaction.input;
	PopulateLegacyLayout(first.vertexLayout, draw.layout);
	detail::ClearDrawInputPadding(draw);
	draw.vertexFormat = first.vertexFormat;
	draw.vertexStride = first.vertexStride;
	draw.vertexBuffer = upload.vertex;
	draw.indexBuffer = upload.index;
	return transaction.Prepare(device, m_state->Context());
#else
	(void)resources; (void)upload; (void)transaction;
	return false;
#endif
}

RenderResult NativeW3DRenderer::SubmitPreparedSprites(NativeW3DResources &resources,
	ThreadedDeferredSprites &transaction)
{
#if defined(RTS_RENDERER_HAS_D3D11)
	// Only the concrete producer can pass preflight. No packet split,
	// application callback or completion service intervenes before admission.
	const auto &sprites = transaction.sprites;
	const auto &draw = transaction.input;
	const RenderResult vertex = resources.UpdateBuffer(draw.vertexBuffer, sprites.vertices.data(),
		sprites.vertices.size_bytes(), 0, RENDER_BUFFER_UPDATE_DISCARD);
	if (vertex != RENDER_RESULT_OK) return vertex;
	return resources.UpdateBufferInternal(draw.indexBuffer, nullptr,
		sprites.indices.size_bytes(), 0, RENDER_BUFFER_UPDATE_DISCARD, nullptr, &transaction);
#else
	(void)resources; (void)transaction;
	return RENDER_RESULT_UNSUPPORTED;
#endif
}
#endif

RenderResult NativeW3DRenderer::TrySubmitSortedRuns(
	const NativeW3DResources &resources, const NativeW3DSortedUpload &upload,
	const NativeW3DSortedRunView *runs, unsigned int count,
	NativeW3DTextureBindingCache &textures, NativeW3DSortedBatchBindingCache &bindings,
	ThreadedSortedDrawBatch &batch, unsigned int &accepted)
{
	accepted = 0;
#if defined(RTS_RENDERER_HAS_D3D11)
	if (!runs || count < 2 || count > NativeW3DSortedRunView::Capacity ||
		!runs[0].packet || !m_state || !m_state->Context() || !m_frameOpen)
		return RENDER_RESULT_OK;
	IRenderDevice *device = m_state->Device();
	ThreadedRenderDevice *queue = device ? device->threadedDevice() : 0;
	if (!queue || !resources.IsBoundTo(this)) return RENDER_RESULT_OK;

	const NativeDrawPacket &first = *runs[0].packet;
	const unsigned int stride = first.vertexStride;
	const RenderVertexLayout &layout = first.vertexLayout;
	if (!stride || layout.stride != stride ||
		layout.elementCount > RenderVertexLayout::MAX_ELEMENT_COUNT ||
		first.indexFormat != RENDER_FORMAT_R16_UINT ||
		first.topology != RENDER_PRIMITIVE_TRIANGLE_LIST)
		return RENDER_RESULT_OK;

	// Admission stops before a split, allocation or wait. No callback can
	// change a table generation, source declaration or texture during the
	// span. A collision only repeats validation. The queue still checks
	// every live texture and target alias at the point of admission.
	const NativeDrawPacket *checked[16] = {};
	GpuHandle verifiedTextures[LEGACY_TEXTURE_STAGE_COUNT];
	ThreadedSortedDrawBatch::Run prepared[NativeW3DSortedRunView::Capacity];
	unsigned int vertexEnd = 0, indexEnd = 0, ready = 0;
	for (; ready < count; ++ready)
	{
		const NativeW3DSortedRunView &run = runs[ready];
		if (!run.packet || !run.state || !run.vertexCount || !run.indexCount ||
			run.indexCount % 3 || run.vertexOffset % stride ||
			run.vertexCount > UINT_MAX - run.vertexOffset / stride ||
			run.indexCount > UINT_MAX - run.startIndex)
			break;

		const NativeDrawPacket &source = *run.packet;
		const NativeDrawPacket *&known = checked[(reinterpret_cast<size_t>(&source) >> 4) & 15U];
		if (known != &source)
		{
			if (!source.indexed || source.vertexStride != stride ||
				source.indexFormat != first.indexFormat || source.topology != first.topology ||
				source.vertexFormat != first.vertexFormat ||
				(source.texturePresenceMask >> LEGACY_TEXTURE_STAGE_COUNT) ||
				source.vertexLayout.stride != layout.stride ||
				source.vertexLayout.preTransformed != layout.preTransformed ||
				source.vertexLayout.elementCount != layout.elementCount ||
				memcmp(source.vertexLayout.elements, layout.elements,
					layout.elementCount * sizeof(RenderVertexElement)) != 0)
				break;
			unsigned int stage = 0;
			for (; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
			{
				const GpuHandle handle = source.textures[stage];
				if (handle.isValid() != ((source.texturePresenceMask & (1U << stage)) != 0))
					break;
				if (handle.isValid() && verifiedTextures[stage] != handle)
				{
					if (!resources.IsTextureValidOrEmpty(handle)) break;
					verifiedTextures[stage] = handle;
				}
			}
			if (stage != LEGACY_TEXTURE_STAGE_COUNT) break;
			known = &source;
		}
		const unsigned int vertices = run.vertexOffset / stride + run.vertexCount;
		const unsigned int indices = run.startIndex + run.indexCount;
		if (vertices > vertexEnd) vertexEnd = vertices;
		if (indices > indexEnd) indexEnd = indices;
		prepared[ready] = {run.state, source.textures, run.vertexOffset, run.startIndex,
			run.indexCount, source.texturePresenceMask};
	}
	if (ready < 2) return RENDER_RESULT_OK;

	// Sorted transient uploads start at zero. Proving both complete prefixes
	// proves every bounded subrange above. A hole, generation change or other
	// miss is retried draw by draw to preserve the exact rejection boundary.
	NativeDrawPacket proof = first;
	proof.vertexOffset = proof.startIndex = 0;
	proof.vertexCount = vertexEnd;
	proof.indexCount = indexEnd;
	if (!resources.AreSortedRangesValidForSubmission(upload, proof))
		return RENDER_RESULT_OK;

	ThreadedIndexedDraw &draw = batch.scratch;
	if (draw.layout.elementCount > layout.elementCount) draw.layout = LegacyVertexLayout();
	PopulateLegacyLayout(layout, draw.layout);
	detail::ClearDrawInputPadding(draw);
	draw.vertexFormat = first.vertexFormat;
	const bool compactPositionColor = first.vertexFormat == RENDER_VERTEX_POSITION3_COLOR &&
		IsCompactPositionColorLayout(layout, stride);
	draw.vertexBuffer = upload.vertex;
	draw.vertexStride = stride;
	draw.indexBuffer = upload.index;
	draw.indexFormat = first.indexFormat;
	draw.indexOffset = 0;
	draw.baseVertex = 0;
	draw.topology = first.topology;
	draw.bindIndexBuffer = !bindings.IsIndexBufferKnown(upload.index, first.indexFormat, 0);

	const RenderResult result = batch.SubmitRuns(queue, prepared, ready, compactPositionColor, accepted);
	if (accepted)
	{
		textures.Acknowledge(prepared[accepted - 1].textures);
		bindings.Acknowledge(first.topology, upload.index, first.indexFormat, 0);
	}
	return result;
#else
	(void)resources; (void)upload; (void)runs; (void)count;
	(void)textures; (void)bindings; (void)batch;
	return RENDER_RESULT_OK;
#endif
}

#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11)
bool NativeW3DRenderer::TryWriteMesh(const NativeW3DResources &resources,
	const LegacyLogicalState &state, const NativeMeshBindings &bindings,
	const RenderRigidRange &range, RenderResult &result)
{
	// The bound view proves an exact concrete producer/context pair. A
	// forwarding device could reenter while we borrow the owner's bindings.
	// Prepare requires a complete uncompressed slot without a wait or split.
	if (!BorrowMeshOwnerView() || m_borrowedMode ||
		bindings.vertexFormat != RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1)
		return false;
	ThreadedDrawWriter writer(m_state->m_device->threadedDevice());
	auto *draw = writer.Prepare();
	if (!draw) return false;

	// This concrete, pinned owner has no pending rigid work. Keep the live
	// readiness, table generation, initialized ranges and texture authority
	// checks from SubmitGamePacket/SubmitInternal in the same order. A
	// previous binding match never establishes resource content validity.
	result = RENDER_RESULT_INVALID_ARGUMENT;
	unsigned start;
	if (!IsInitialized() || !m_frameOpen || !resources.IsBoundTo(this) ||
		!bindings.vertexBuffer.isValid() || !bindings.vertexStride ||
		bindings.vertexLayout.stride != bindings.vertexStride || !range.vertexCount ||
		bindings.vertexLayout.elementCount > RenderVertexLayout::MAX_ELEMENT_COUNT ||
		!ComputeIndexedVertexStart(range, &start) || range.vertexCount > UINT_MAX - start ||
		!resources.IsVertexRangeValidForSubmission(bindings.vertexBuffer, bindings.vertexStride,
			bindings.vertexOffset, start, range.vertexCount) ||
		!resources.IsIndexRangeValidForSubmission(bindings.indexBuffer, bindings.indexFormat,
			bindings.indexOffset, range.startIndex, range.indexCount) ||
		(state.texturePresenceMask >> LEGACY_TEXTURE_STAGE_COUNT))
		return true;
	for (unsigned stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		const auto texture = bindings.textures[stage];
		if (texture.isValid() != ((state.texturePresenceMask & (1U << stage)) != 0) ||
			(texture.isValid() && !resources.IsTextureValidOrEmpty(texture)))
			return true;
	}

	// Only the writer scratch is mutable here. Submit owns the same logical
	// bytes, offsets and command charge as the regular indexed path.
	if (writer.canRetain && RetainMeshInputs(bindings, range,
		RENDER_PRIMITIVE_TRIANGLE_LIST, state.texturePresenceMask, *draw))
	{
		result = writer.Submit(state, true);
		return true;
	}
	if (draw->layout.elementCount > bindings.vertexLayout.elementCount)
		draw->layout = LegacyVertexLayout();
	PopulateMeshBindings(bindings, range, RENDER_PRIMITIVE_TRIANGLE_LIST, state.texturePresenceMask, *draw);
	result = writer.Submit(state);
	return true;
}
#endif

RenderResult NativeW3DRenderer::SubmitInternal(
	const NativeW3DResources &resources, const LegacyLogicalState &state,
	const NativeDrawPacket &packet, bool requireFacadeFrame,
	NativeW3DTextureBindingCache *textureBindingCache,
	NativeW3DSortedBatchBindingCache *sortedBatchBindingCache,
	ThreadedSortedDrawBatch *sortedDraws, const NativeW3DSortedUpload *sortedUpload,
	const RenderShadowVolume *volumes,
	unsigned int volumeCount)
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
	const GpuHandle vertexBuffer = sortedUpload ? sortedUpload->vertex : packet.vertexBuffer;
	const GpuHandle indexBuffer = sortedUpload ? sortedUpload->index : packet.indexBuffer;
	const unsigned int indexOffset = sortedUpload ? 0U : packet.indexOffset;
	const int baseVertex = sortedUpload ? 0 : packet.baseVertex;
	if (!vertexBuffer.isValid())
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
	if (sortedUpload)
	{
		if (!packet.indexed || !resources.AreSortedRangesValidForSubmission(*sortedUpload, packet))
			return RENDER_RESULT_INVALID_ARGUMENT;
	}
	else
	{
		unsigned int declaredVertexStart = 0;
		if (!ComputeDeclaredVertexStart(packet, &declaredVertexStart))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (packet.vertexCount > UINT_MAX - declaredVertexStart)
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (!resources.IsVertexRangeValidForSubmission(vertexBuffer,
			packet.vertexStride, packet.vertexOffset, declaredVertexStart,
			packet.vertexCount))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
		if (packet.indexed && !resources.IsIndexRangeValidForSubmission(
			indexBuffer, packet.indexFormat, indexOffset,
			packet.startIndex, packet.indexCount))
		{
			return RENDER_RESULT_INVALID_ARGUMENT;
		}
	}
	if ((packet.texturePresenceMask & ~((1U << LEGACY_TEXTURE_STAGE_COUNT) - 1U)) != 0)
	{
		return RENDER_RESULT_INVALID_ARGUMENT;
	}
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		const bool expected = (packet.texturePresenceMask & (1U << stage)) != 0;
		const bool supplied = packet.textures[stage].isValid();
		if (expected != supplied || (supplied && !resources.IsTextureValidOrEmpty(packet.textures[stage])))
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
	ThreadedRenderDevice *const threaded = queueDevice ? queueDevice->threadedDevice() : 0;
	if (threaded)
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
			detail::ClearDrawInputPadding(draw);
			draw.vertexBuffer = vertexBuffer; draw.vertexStride = packet.vertexStride;
			draw.vertexOffset = packet.vertexOffset;
			draw.indexBuffer = indexBuffer; draw.indexFormat = packet.indexFormat;
			draw.indexOffset = indexOffset; draw.topology = packet.topology;
			draw.bindIndexBuffer = sortedBatchBindingCache == 0 ||
				!sortedBatchBindingCache->IsIndexBufferKnown(indexBuffer,
					packet.indexFormat, indexOffset);
			draw.indexCount = packet.indexCount; draw.startIndex = packet.startIndex;
			draw.baseVertex = baseVertex;
			for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
				draw.textures[stage] = packet.textures[stage];
		};
		RenderResult admitted;
		if (volumes)
		{
			ThreadedShadowDraw draw(state);
			populate(draw.shared);
			draw.count = volumeCount;
			for (unsigned int i = 0; i < volumeCount; ++i) draw.volumes[i] = volumes[i];
			return SubmitThreadedShadowDraw(queueDevice, draw);
		}
		if (sortedDraws != 0)
		{
			populate(sortedDraws->scratch);
			admitted = sortedDraws->Submit(threaded, state);
		}
		else
		{
			ThreadedDrawWriter writer(threaded);
			if (ThreadedIndexedDraw *draw = writer.Prepare())
			{
				// A forwarding device may reenter during threadedDevice(). The
				// ordinary encoder publishes the handles and range captured before
				// that call. Never replace them with unchecked caller edits.
				const bool retained = writer.canRetain && !sortedUpload && !sortedBatchBindingCache &&
					packet.vertexBuffer == vertexBuffer && packet.indexBuffer == indexBuffer &&
					packet.indexOffset == indexOffset && packet.baseVertex == baseVertex &&
					RetainMeshInputs(packet, packet, packet.topology, packet.texturePresenceMask, *draw);
				if (!retained) populate(*draw);
				admitted = writer.Submit(state, retained);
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
				sortedBatchBindingCache->Acknowledge(packet.topology, indexBuffer,
					packet.indexFormat, indexOffset);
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
	result = context->setVertexBuffer(vertexBuffer,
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
		sortedBatchBindingCache->BindIndexBuffer(context, indexBuffer,
			packet.indexFormat, indexOffset) :
		context->setIndexBuffer(indexBuffer, packet.indexFormat,
			indexOffset);
	if (result != RENDER_RESULT_OK)
	{
		return result;
	}
	if (volumes) return context->drawShadowBatch(volumes, volumeCount);
	result = context->drawIndexed(packet.indexCount, packet.startIndex,
		baseVertex);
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
	// The device checks any bound texture target at close. Only the
	// explicit pass API also knows about outputs unbound before close.
	return EndFrameInternal(present, FrameOutputPolicy::InspectBinding);
}

RenderResult NativeW3DRenderer::EndFrameInternal(bool present, FrameOutputPolicy policy)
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
			SubmitFailedThreadedRenderFrame(m_state->Device(), frameFailure, policy);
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
	return m_state != 0 && m_state->IsBackendReady();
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
	return m_state != 0 && m_state->IsBackendReady();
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
