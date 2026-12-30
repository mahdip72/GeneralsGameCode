#include "Renderer/NativeW3DRenderer.h"
#include "Renderer/RigidInstancingPolicy.h"
#include <climits>
#include "Renderer/NativeW3DResources.h"
#include "Renderer/NativeW3DRenderState.h"
#include "Renderer/RenderTexturePublication.h"

#include <cstdio>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace rts { namespace render {
// Exercise the existing internal lifecycle seam with the production renderer,
// state and queue. This grants no extra access to runtime callers.
class NativeW3DRecoveryTestAccess
{
public:
	static RenderResult SortedDraw(NativeW3DRenderer &renderer, NativeW3DResources &resources,
		const LegacyLogicalState &state, const NativeDrawPacket &packet,
		const NativeW3DSortedUpload *upload, NativeW3DTextureBindingCache &textures,
		NativeW3DSortedBatchBindingCache &bindings)
	{
		return renderer.SubmitInternal(resources, state, packet, true, &textures,
			&bindings, nullptr, upload);
	}
	static RenderResult InvalidateBuffers(NativeW3DRenderState &state)
	{
		return state.AdvanceBufferEpoch();
	}
	static RenderResult Attach(NativeW3DRenderer &renderer,
		NativeW3DRenderState *state, IRenderDevice *device)
	{
		const RenderResult attached = state->AttachBackend(device,
			device->immediateContext());
		return attached == RENDER_RESULT_OK ?
			renderer.AttachBorrowedState(state) : attached;
	}
	static bool BackendOperational(const NativeW3DRenderer &renderer)
	{
		return renderer.IsBackendOperational();
	}
	static IRenderDevice *Device(const NativeW3DRenderState &state)
	{
		return state.Device();
	}
	static RenderResult Detach(NativeW3DRenderer &renderer,
		NativeW3DRenderState *state)
	{
		const RenderResult detached = renderer.DetachBorrowedState();
		return detached == RENDER_RESULT_OK ? state->DetachBackend() : detached;
	}
};
} }

namespace
{
int Check(bool condition, const char *message)
{
	if (condition)
	{
		return 0;
	}
	std::fprintf(stderr, "FAIL: %s\n", message);
	return 1;
}

using namespace rts::render;
// Exercise producer admission against real resource authority tables, with a
// deterministic synchronous context that records only accepted commands.
class InstancingTraceContext : public rts::render::IRenderContext
{
public:
	InstancingTraceContext() : commands(0), ordinary(0), instanced(0),
		drawResult(rts::render::RENDER_RESULT_OK), stateResult(rts::render::RENDER_RESULT_OK) {}
	unsigned int commands, ordinary, instanced;
	rts::render::RenderResult drawResult, stateResult;
	rts::render::RenderMatrix4 copied[rts::render::RENDER_RIGID_INSTANCE_MAX];
	RenderRigidRange copiedRanges[RENDER_RIGID_INSTANCE_MAX] = {};
	unsigned int rangeDraws = 0;
	unsigned int litRangeDraws = 0;
	std::vector<RenderRigidLightRun> copiedLights;
	unsigned int copiedCount;
	enum Route { OrdinaryLayout, InstancedLayout, Vertex, Texture, Topology, Index, Indexed, Instanced, Ranges, LitRanges };
	std::vector<Route> route;
	LegacyLogicalState routedState;
	LegacyVertexLayout routedLayout;
	unsigned int routedMask;
	GpuHandle boundVertex, boundIndex;
	unsigned int boundVertexOffset = 0, boundIndexOffset = 0;
	int drawnBase = 0;
	RenderResult recordLayout(Route kind, const LegacyLogicalState &state,
		const LegacyVertexLayout &layout, unsigned int mask)
	{
		++commands; route.push_back(kind); routedState = state;
		routedLayout = layout; routedMask = mask; return stateResult;
	}

RenderResult beginFrame() { return RENDER_RESULT_OK; }
RenderResult updateBuffer(GpuHandle, const void *, size_t, size_t, RenderBufferUpdateMode) { return RENDER_RESULT_OK; }
RenderResult clear(const RenderFloat4 &, float, unsigned int) { ++commands; return RENDER_RESULT_OK; }
RenderResult clearTargets(unsigned int, const RenderFloat4 &, float, unsigned int) { ++commands; return RENDER_RESULT_OK; }
RenderResult setRenderTargets(const RenderTargetBinding &) { ++commands; return RENDER_RESULT_OK; }
RenderResult setRenderTargets(GpuHandle, GpuHandle) { ++commands; return RENDER_RESULT_OK; }
RenderResult setViewport(float, float, float, float, float, float) { ++commands; return RENDER_RESULT_OK; }
RenderResult setLegacyState(const LegacyLogicalState &, LegacyVertexFormat, unsigned int) { ++commands; return stateResult; }
RenderResult setLegacyStateForLayout(const LegacyLogicalState &state, const LegacyVertexLayout &layout, unsigned int mask)
{ return recordLayout(OrdinaryLayout, state, layout, mask); }
RenderResult setLegacyStateForInstancedDraw(const LegacyLogicalState &state, const LegacyVertexLayout &layout, unsigned int mask)
{ return recordLayout(InstancedLayout, state, layout, mask); }
RenderResult setVertexBuffer(GpuHandle buffer, unsigned int, unsigned int offset)
{
	boundVertex = buffer; boundVertexOffset = offset;
	++commands; route.push_back(Vertex); return RENDER_RESULT_OK;
}
RenderResult setIndexBuffer(GpuHandle buffer, RenderFormat, unsigned int offset)
{
	boundIndex = buffer; boundIndexOffset = offset;
	++commands; route.push_back(Index); return RENDER_RESULT_OK;
}
RenderResult setTexture(unsigned int, GpuHandle) { ++commands; route.push_back(Texture); return RENDER_RESULT_OK; }
RenderResult setPrimitiveTopology(RenderPrimitiveTopology) { ++commands; route.push_back(Topology); return RENDER_RESULT_OK; }
RenderResult draw(unsigned int, unsigned int) { ++ordinary; return RENDER_RESULT_OK; }
RenderResult drawIndexed(unsigned int, unsigned int, int base)
{
	drawnBase = base; ++ordinary; route.push_back(Indexed); return RENDER_RESULT_OK;
}
RenderResult drawIndexedInstanced(unsigned int, unsigned int, int, const RenderMatrix4 *worlds, unsigned int count)
{
	++commands; ++instanced; route.push_back(Instanced); copiedCount = count;
	for (unsigned int i = 0; i < count; ++i) copied[i] = worlds[i];
	return drawResult;
}
RenderResult recordRanges(Route kind, const RenderMatrix4 *worlds, const RenderRigidRange *ranges,
	unsigned int count)
{
	++commands; route.push_back(kind); copiedCount = count;
	for (unsigned int i = 0; i < count; ++i)
	{
		copied[i] = worlds[i];
		copiedRanges[i] = ranges[i];
	}
	return drawResult;
}
RenderResult drawRigidRanges(const RenderMatrix4 *worlds, const RenderRigidRange *ranges,
	unsigned int count) override
{
	++rangeDraws;
	return recordRanges(Ranges, worlds, ranges, count);
}
RenderResult drawLitRigidRanges(const RenderMatrix4 *worlds, const RenderRigidRange *ranges,
	unsigned int count, const RenderRigidLightRun *runs, unsigned int runCount) override
{
	++litRangeDraws;
	if (!worlds || !ranges || !runs || runCount >= RENDER_RIGID_INSTANCE_MAX ||
		count > RENDER_RIGID_INSTANCE_MAX)
		return RENDER_RESULT_FAILED;
	copiedLights.assign(runs, runs + runCount);
	return recordRanges(LitRanges, worlds, ranges, count);
}
RenderResult endFrame() { return RENDER_RESULT_OK; }
};
class InstancingTraceDevice : public IRenderDevice
{
public:
	InstancingTraceDevice() : capability(true), handles(16) {}
	bool capability;
	bool rangeCapability = true;
	bool litCapability = true;
	bool operational = true;
	GpuHandleAllocator handles;
	InstancingTraceContext context;
	RenderBackend backend() const { return RENDER_BACKEND_D3D11; }
	bool isOperational() const { return operational; }
	bool supportsRigidInstancing() const { return capability; }
	bool supportsRigidRanges() const override { return rangeCapability; }
	bool supportsLitRigidRanges() const override { return litCapability; }
	RenderResult initialize(const RenderDeviceParameters &) { return RENDER_RESULT_OK; }
	void shutdown() {}
	IRenderContext *immediateContext() { return &context; }
	RenderResult createBuffer(const BufferDescriptor &, const void *, size_t, GpuHandle *buffer)
	{ *buffer = handles.allocate(); return buffer->isValid() ? RENDER_RESULT_OK : RENDER_RESULT_FAILED; }
	RenderResult createTexture(const TextureDescriptor &, const TextureSubresourceData *, unsigned int, GpuHandle *texture)
	{ *texture = handles.allocate(); return texture->isValid() ? RENDER_RESULT_OK : RENDER_RESULT_FAILED; }
	RenderResult refreshTexture(GpuHandle, const TextureDescriptor &, const TextureSubresourceData *, unsigned int)
	{ return RENDER_RESULT_UNSUPPORTED; }
	RenderResult copyActiveColorTargetToTexture(GpuHandle) { return RENDER_RESULT_UNSUPPORTED; }
	bool destroyResource(GpuHandle buffer) { return handles.release(buffer); }
	RenderResult recoverDevice() { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult resize(unsigned int, unsigned int) { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult present() { return RENDER_RESULT_OK; }
	RenderResult getBackBufferInfo(RenderBackBufferInfo *) const { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult captureBackBuffer(void *, size_t, size_t, RenderFormat *) { return RENDER_RESULT_UNSUPPORTED; }
	RenderResult getDebugValidationErrorCount(unsigned int *count) const { *count = 0; return RENDER_RESULT_OK; }
	RenderResult reportDebugLiveObjects() { return RENDER_RESULT_UNSUPPORTED; }
};

NativeDrawPacket RigidTestPacket()
{
	NativeDrawPacket p;
	p.indexed = true; p.vertexCount = 3; p.indexCount = 3;
	p.vertexStride = p.vertexLayout.stride = 36;
	p.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
	p.vertexLayout.elementCount = 4;
	const RenderVertexSemantic semantics[] = { RENDER_VERTEX_SEMANTIC_POSITION,
		RENDER_VERTEX_SEMANTIC_NORMAL, RENDER_VERTEX_SEMANTIC_DIFFUSE, RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE };
	const RenderVertexDataFormat formats[] = { RENDER_VERTEX_DATA_FLOAT3,
		RENDER_VERTEX_DATA_FLOAT3, RENDER_VERTEX_DATA_COLOR_BGRA8, RENDER_VERTEX_DATA_FLOAT2 };
	const unsigned int offsets[] = { 0, 12, 24, 28 };
	for (unsigned int i = 0; i < 4; ++i) {
		p.vertexLayout.elements[i].semantic = semantics[i];
		p.vertexLayout.elements[i].format = formats[i];
		p.vertexLayout.elements[i].byteOffset = offsets[i];
	}
	return p;
}

#if defined(_WIN32)
struct ForeignDrawProbe
{
	NativeW3DRenderer *renderer;
	const NativeW3DResources *resources;
	const LegacyLogicalState *state;
	const NativeDrawPacket *packet;
	const RenderMatrix4 *worlds;
	bool rejected;
};

DWORD WINAPI ProbeForeignDraws(void *parameter)
{
	ForeignDrawProbe &probe = *static_cast<ForeignDrawProbe *>(parameter);
	RenderBackBufferInfo info;
	RenderTextureFilterCapabilities filters;
	probe.rejected = !probe.renderer->SupportsRigidInstancing() && !probe.renderer->SupportsRigidRanges() &&
		!probe.renderer->SupportsLitRigidRanges() &&
		probe.renderer->GetBackBufferInfo(&info) == RENDER_RESULT_INVALID_ARGUMENT &&
		probe.renderer->GetTextureFilterCapabilities(&filters) == RENDER_RESULT_INVALID_ARGUMENT &&
		probe.renderer->SetViewportExternal(RenderViewport(0, 0, 8, 8, 0, 1)) ==
			RENDER_RESULT_INVALID_ARGUMENT &&
		probe.renderer->SubmitExternal(*probe.resources, *probe.state, *probe.packet) ==
			RENDER_RESULT_INVALID_ARGUMENT &&
		probe.renderer->SubmitInstancedExternal(*probe.resources, *probe.state, *probe.packet,
			probe.worlds, 2) == RENDER_RESULT_INVALID_ARGUMENT;
	return 0;
}
#endif

int TestLitRigidRangeAdmission(NativeW3DRenderer &renderer, InstancingTraceDevice &device,
	NativeW3DResources &resources, NativeDrawPacket packet, RenderMatrix4 *worlds,
	RenderRigidRange *ranges, std::vector<InstancingTraceContext::Route> expected)
{
	using rigid_instancing_detail::Equal;
	const unsigned int count = RENDER_RIGID_INSTANCE_MAX;
	LegacyLogicalState state;
	state.pipeline.lightingEnable = true;
	state.texturePresenceMask = packet.texturePresenceMask;
	state.constants.world = worlds[0];
	state.constants.lights[0].enabled = true;
	state.constants.globalAmbient = RenderFloat4(0.25f, 0.5f, 0.75f, 1);
	RenderRigidLightRun changes[count - 1];
	for (unsigned int i = 0; i < count - 1; ++i)
	{
		changes[i].first = i + 1;
		const float intensity = static_cast<float>(i) / 32.0f;
		changes[i].globalAmbient = RenderFloat4(intensity, -0.0f, 0.5f, 1);
		for (unsigned int j = 0; j < LEGACY_LIGHT_COUNT; ++j)
		{
			LegacyLightState &light = changes[i].lights[j];
			light.enabled = (i + j) % 2 != 0;
			light.type = j == 1 ? RENDER_LIGHT_POINT : RENDER_LIGHT_DIRECTIONAL;
			light.range = 100 + static_cast<float>(i);
			light.diffuse = RenderFloat4(intensity, static_cast<float>(j) / 4.0f, 0, 1);
			light.direction.x = -0.0f;
			light.phi = static_cast<float>(i + j) / 64.0f;
		}
	}
	auto submit = [&](unsigned int runCount = 2) {
		return renderer.SubmitLitRigidRanges(resources, state, packet, worlds, ranges,
			count, changes, runCount);
	};
	auto &trace = device.context;
	const unsigned int before = trace.commands, ordinary = trace.ordinary,
		instanced = trace.instanced, originalRanges = trace.rangeDraws;
	int result = Check(submit() == RENDER_RESULT_INVALID_ARGUMENT &&
		renderer.BeginFrame() == RENDER_RESULT_OK, "lit ranges require a facade frame");
	device.litCapability = false;
	result |= Check(!device.IRenderDevice::supportsLitRigidRanges() &&
		trace.IRenderContext::drawLitRigidRanges(worlds, ranges, count, changes, 2) == RENDER_RESULT_UNSUPPORTED &&
		renderer.SupportsRigidRanges() && !renderer.SupportsLitRigidRanges() &&
		submit() == RENDER_RESULT_UNSUPPORTED, "ordinary ranges cannot authorize light changes");
	device.litCapability = true;
	device.operational = false;
	result |= Check(!renderer.SupportsLitRigidRanges(), "a lost device cannot offer lit ranges");
	device.operational = true;
	result |= Check(renderer.SubmitLitRigidRanges(resources, state, packet, nullptr, ranges,
			count, changes, 2) == RENDER_RESULT_INVALID_ARGUMENT &&
		renderer.SubmitLitRigidRanges(resources, state, packet, worlds, nullptr,
			count, changes, 2) == RENDER_RESULT_INVALID_ARGUMENT &&
		renderer.SubmitLitRigidRanges(resources, state, packet, worlds, ranges,
			count, nullptr, 2) == RENDER_RESULT_INVALID_ARGUMENT &&
		submit(0) == RENDER_RESULT_INVALID_ARGUMENT && submit(count) == RENDER_RESULT_INVALID_ARGUMENT,
		"lit ranges require nonempty bounded runs and both geometry arrays");
	changes[0].first = 0;
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "range zero uses the shared light state");
	changes[0].first = 2;
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "reject duplicate light changes");
	changes[1].first = 1;
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "reject decreasing light changes");
	changes[0].first = 1;
	changes[1].first = count;
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "reject a change past the final range");
	changes[1].first = count - 1;
	++ranges[count - 1].startIndex;
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "validate initialized bytes through the last lit range");
	--ranges[count - 1].startIndex;
	worlds[count - 1].values[0] = 0;
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "a singular last lit world rejects the batch");
	worlds[count - 1].values[0] = 1;
	const GpuHandle texture = packet.textures[0];
	packet.textures[0] = GpuHandle(texture.index(), texture.generation() + 1);
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "lit ranges require a live texture generation");
	packet.textures[0] = texture;
	state.pipeline.alphaTestEnable = true;
	result |= Check(submit() == RENDER_RESULT_UNSUPPORTED && trace.commands == before,
		"ineligible pipeline and malformed lit ranges leave the context untouched");
	state.pipeline.alphaTestEnable = false;
	expected.back() = InstancingTraceContext::LitRanges;
	trace.route.clear();
	result |= Check(renderer.SupportsLitRigidRanges() && submit() == RENDER_RESULT_OK &&
		trace.route == expected && trace.litRangeDraws == 1 && trace.copiedCount == count &&
		trace.copiedLights.size() == 2 && trace.copiedLights[0].first == 1 &&
		trace.copiedLights[1].first == count - 1 && trace.routedMask == 1 &&
		Equal(trace.routedState.constants.globalAmbient, state.constants.globalAmbient) &&
		Equal(trace.routedState.constants.lights[0], state.constants.lights[0]),
		"sparse lighting uses one ordered draw and preserves the first range's state");
	changes[1].first = 2;
	result |= Check(submit(count - 1) == RENDER_RESULT_OK && trace.copiedLights.size() == count - 1,
		"accept a lighting change at every later range");
	for (unsigned int i = 0; i < trace.copiedLights.size() && i < count - 1; ++i)
	{
		const auto &run = trace.copiedLights[i];
		result |= Check(run.first == i + 1 && Equal(run.globalAmbient, changes[i].globalAmbient) &&
			Equal(trace.copied[i + 1], worlds[i + 1]) &&
			trace.copiedRanges[i + 1].baseVertex == ranges[i + 1].baseVertex,
			"light runs stay aligned with their original worlds and signed ranges");
		for (unsigned int j = 0; j < LEGACY_LIGHT_COUNT; ++j)
			result |= Check(Equal(run.lights[j], changes[i].lights[j]), "preserve every enabled and disabled slot");
	}
	trace.drawResult = RENDER_RESULT_UNSUPPORTED;
	result |= Check(submit() == RENDER_RESULT_FAILED && trace.litRangeDraws == 3,
		"lit draw rejection after setup is terminal");
	trace.drawResult = RENDER_RESULT_DEVICE_REMOVED;
	result |= Check(submit() == RENDER_RESULT_DEVICE_REMOVED && trace.litRangeDraws == 4,
		"lit draw preserves device removal");
	trace.route.clear();
	trace.stateResult = RENDER_RESULT_UNSUPPORTED;
	result |= Check(submit() == RENDER_RESULT_FAILED && trace.route.size() == 1 &&
		trace.litRangeDraws == 4 && trace.rangeDraws == originalRanges && trace.ordinary == ordinary &&
		trace.instanced == instanced, "lit setup and draw failures never authorize replay");
	trace.stateResult = trace.drawResult = RENDER_RESULT_OK;
	result |= Check(renderer.EndFrame(false) == RENDER_RESULT_OK, "finish lit range admission frame");
	return result;
}

int TestRigidRangeAdmission(NativeW3DRenderer &renderer, InstancingTraceDevice &device,
	NativeW3DResources &resources, NativeDrawPacket packet)
{
	int result = 0;
	BufferDescriptor vb, ib;
	vb.byteCount = 9 * 36; vb.stride = 36; vb.binding = RENDER_BUFFER_VERTEX;
	vb.usage = RENDER_USAGE_DYNAMIC;
	ib.byteCount = 9 * 2; ib.stride = 2; ib.binding = RENDER_BUFFER_INDEX;
	ib.usage = RENDER_USAGE_DYNAMIC;
	// Leave the final two entries uninitialized and skip one entry in each
	// binding. Ignoring either offset would accept an out-of-prefix tail.
	unsigned char vertices[7 * 36] = {};
	unsigned short indices[] = {99, 3, 4, 5, 0, 1, 2};
	result |= Check(resources.CreateBuffer(vb, nullptr, 0, &packet.vertexBuffer) == RENDER_RESULT_OK &&
		resources.CreateBuffer(ib, nullptr, 0, &packet.indexBuffer) == RENDER_RESULT_OK &&
		resources.UpdateBuffer(packet.vertexBuffer, vertices, sizeof(vertices), 0) == RENDER_RESULT_OK &&
		resources.UpdateBuffer(packet.indexBuffer, indices, sizeof(indices), 0) == RENDER_RESULT_OK,
		"rigid ranges use initialized prefixes of shared buffers");
	packet.vertexOffset = 36; packet.indexOffset = 2;
	packet.startVertex = 101; packet.minimumVertexIndex = 3; packet.baseVertex = -3;
	const RenderRigidRange first = {3, 101, 3, 3, 0, -3}, second = {3, 102, 0, 3, 3, 3};
	RenderRigidRange ranges[RENDER_RIGID_INSTANCE_MAX];
	RenderMatrix4 worlds[RENDER_RIGID_INSTANCE_MAX];
	LegacyLogicalState state;
	for (unsigned int i = 0; i < RENDER_RIGID_INSTANCE_MAX; ++i)
	{
		ranges[i] = (i & 1) ? second : first;
		worlds[i].values[12] = static_cast<float>(i + 1);
	}
	state.constants.world = worlds[0];
	auto &trace = device.context;
	const unsigned int before = trace.commands, ordinary = trace.ordinary, instanced = trace.instanced;
	auto submit = [&](unsigned int count = 2) {
		return renderer.SubmitRigidRanges(resources, state, packet, worlds, ranges, count);
	};
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT &&
		renderer.BeginFrame() == RENDER_RESULT_OK, "rigid ranges require a facade frame");
	result |= Check(!device.IRenderDevice::supportsRigidRanges() &&
		trace.IRenderContext::drawRigidRanges(worlds, ranges, 2) == RENDER_RESULT_UNSUPPORTED &&
		renderer.SubmitRigidRanges(resources, state, packet, worlds, nullptr, 2) == RENDER_RESULT_INVALID_ARGUMENT &&
		renderer.SubmitRigidRanges(resources, state, packet, nullptr, ranges, 2) == RENDER_RESULT_INVALID_ARGUMENT &&
		submit(1) == RENDER_RESULT_INVALID_ARGUMENT &&
		submit(RENDER_RIGID_INSTANCE_MAX + 1) == RENDER_RESULT_INVALID_ARGUMENT,
		"range defaults, capacity and null arrays reject before admission");
	device.rangeCapability = false;
	result |= Check(!renderer.SupportsRigidRanges() && submit() == RENDER_RESULT_UNSUPPORTED,
		"ordinary instancing capability alone cannot admit different ranges");
	device.rangeCapability = true;
	device.capability = false;
	state.pipeline.blend.blendEnable = true;
	result |= Check(submit() == RENDER_RESULT_UNSUPPORTED, "blended state cannot use rigid ranges");
	state.pipeline.blend.blendEnable = false;
	const NativeDrawPacket valid = packet;
	packet.indexed = false;
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "only indexed packets have rigid ranges");
	packet = valid; packet.indexBuffer = GpuHandle(valid.indexBuffer.index(), valid.indexBuffer.generation() + 1);
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "reject stale shared index buffer");
	packet = valid; packet.indexFormat = RENDER_FORMAT_R32_UINT;
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "reject non-R16 ranges");
	packet = valid; packet.indexOffset = 1;
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "reject unaligned index offset");
	packet = valid; packet.topology = RENDER_PRIMITIVE_TRIANGLE_STRIP;
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "reject non-list topology");
	packet = valid; packet.texturePresenceMask = 0;
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "shared texture proof is mandatory");
	packet = valid;
	state.constants.world.values[1] = -0.0f;
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "first world must match shared state bitwise");
	state.constants.world = worlds[0];
	const RenderRigidRange mismatches[] = {
		{2, 101, 3, 3, 0, -3}, {3, 102, 3, 3, 0, -3}, {3, 101, 4, 3, 0, -3},
		{3, 101, 3, 6, 0, -3}, {3, 101, 3, 3, 3, -3}, {3, 101, 3, 3, 0, -2}
	};
	for (const auto &mismatch : mismatches)
	{
		ranges[0] = mismatch;
		result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "first descriptor must match the packet");
	}
	ranges[0] = first;
	worlds[1].values[0] = 0;
	result |= Check(submit() == RENDER_RESULT_INVALID_ARGUMENT, "reject a singular last world");
	worlds[1].values[0] = 1;
	const RenderRigidRange invalid[] = {
		{0, 0, 0, 3, 3, 3}, {3, 0, 0, 0, 3, 3}, {3, 0, 0, 2, 3, 3},
		{3, 0, 0, 3, 3, 4}, {3, 0, 0, 3, 4, 3}, {3, 0, 0, 3, 3, INT_MIN},
		{3, 0, UINT_MAX, 3, 3, INT_MAX}, {3, 0, 0, 3, UINT_MAX, 3},
		{3, 0, 65535, 3, 3, -65535}
	};
	for (const auto &tail : invalid)
	{
		ranges[RENDER_RIGID_INSTANCE_MAX - 1] = tail;
		result |= Check(submit(RENDER_RIGID_INSTANCE_MAX) == RENDER_RESULT_INVALID_ARGUMENT &&
			trace.commands == before, "a bad final range rejects the complete batch before setup");
	}
	ranges[RENDER_RIGID_INSTANCE_MAX - 1] = second;
	trace.route.clear();
	std::vector<InstancingTraceContext::Route> expected = {
		InstancingTraceContext::InstancedLayout, InstancingTraceContext::Vertex};
	expected.insert(expected.end(), LEGACY_TEXTURE_STAGE_COUNT, InstancingTraceContext::Texture);
	expected.push_back(InstancingTraceContext::Topology);
	expected.push_back(InstancingTraceContext::Index);
	expected.push_back(InstancingTraceContext::Ranges);
	result |= Check(renderer.SupportsRigidRanges() && submit(RENDER_RIGID_INSTANCE_MAX) == RENDER_RESULT_OK &&
		trace.route == expected && trace.routedMask == 1 && trace.boundVertexOffset == 36 &&
		trace.boundIndexOffset == 2 && trace.rangeDraws == 1 && trace.copiedCount == RENDER_RIGID_INSTANCE_MAX,
		"one ordered textured range batch binds the instanced layout and original offsets");
	for (unsigned int i = 0; i < RENDER_RIGID_INSTANCE_MAX; ++i)
		result |= Check(trace.copiedRanges[i].baseVertex == ranges[i].baseVertex &&
			trace.copiedRanges[i].minimumVertexIndex == ranges[i].minimumVertexIndex &&
			trace.copiedRanges[i].startVertex == ranges[i].startVertex &&
			trace.copiedRanges[i].vertexCount == ranges[i].vertexCount &&
			trace.copiedRanges[i].indexCount == ranges[i].indexCount &&
			trace.copiedRanges[i].startIndex == ranges[i].startIndex &&
			trace.copied[i].values[12] == worlds[i].values[12], "overlap and reverse range order survive submission");
	trace.drawResult = RENDER_RESULT_UNSUPPORTED;
	result |= Check(submit() == RENDER_RESULT_FAILED && trace.rangeDraws == 2,
		"backend range rejection after setup is terminal");
	trace.drawResult = RENDER_RESULT_FAILED;
	result |= Check(submit() == RENDER_RESULT_FAILED && trace.rangeDraws == 3,
		"backend range failure never retries");
	trace.stateResult = RENDER_RESULT_UNSUPPORTED;
	trace.route.clear();
	result |= Check(submit() == RENDER_RESULT_FAILED && trace.rangeDraws == 3 &&
		trace.route.size() == 1 && trace.ordinary == ordinary && trace.instanced == instanced,
		"setup failure is terminal with no ordinary or instanced replay");
	trace.stateResult = trace.drawResult = RENDER_RESULT_OK;
	device.capability = true;
	result |= Check(renderer.EndFrame(false) == RENDER_RESULT_OK, "finish rigid range admission frame");
	result |= TestLitRigidRangeAdmission(renderer, device, resources, packet, worlds, ranges, expected);
	return result;
}

int TestInstancingAdmission()
{
	int result = 0;
	InstancingTraceDevice device;
	NativeW3DRenderer renderer;
	NativeW3DResources resources;
	NativeW3DRenderState *owner = NativeW3DRenderState::Create(8);
	if (!owner) return Check(false, "instancing creates production owner state");
	result |= Check(owner->BindOwner() == RENDER_RESULT_OK &&
		NativeW3DRecoveryTestAccess::Attach(renderer, owner, &device) == RENDER_RESULT_OK &&
		resources.Bind(&renderer) == RENDER_RESULT_OK, "instancing binds resource authority");
	BufferDescriptor vb, ib;
	vb.byteCount = 6 * 36; vb.stride = 36; vb.binding = RENDER_BUFFER_VERTEX;
	vb.usage = RENDER_USAGE_DYNAMIC;
	ib.byteCount = 6 * sizeof(unsigned short); ib.stride = sizeof(unsigned short);
	ib.binding = RENDER_BUFFER_INDEX; ib.usage = RENDER_USAGE_DYNAMIC;
	unsigned char vertices[6 * 36] = {};
	unsigned short indices[6] = { 0, 1, 2, 3, 4, 5 };
	NativeDrawPacket packet = RigidTestPacket();
	result |= Check(resources.CreateBuffer(vb, 0, 0, &packet.vertexBuffer) == RENDER_RESULT_OK &&
		resources.CreateBuffer(ib, 0, 0, &packet.indexBuffer) == RENDER_RESULT_OK &&
		resources.UpdateBuffer(packet.vertexBuffer, vertices, 3 * 36, 0) == RENDER_RESULT_OK &&
		resources.UpdateBuffer(packet.indexBuffer, indices, 3 * sizeof(unsigned short), 0) == RENDER_RESULT_OK,
		"producer fixture publishes only initialized geometry prefixes");
	LegacyLogicalState state;
	RenderMatrix4 worlds[RENDER_RIGID_INSTANCE_MAX];
	worlds[1].values[12] = 2;
	const unsigned int before = device.context.commands;
#if defined(_WIN32)
	ForeignDrawProbe probe = { &renderer, &resources, &state, &packet, worlds, false };
	HANDLE worker = CreateThread(0, 0, ProbeForeignDraws, &probe, 0, 0);
	result |= Check(worker != 0, "foreign draw probe starts");
	if (worker != 0)
	{
		WaitForSingleObject(worker, INFINITE);
		CloseHandle(worker);
		result |= Check(probe.rejected && device.context.commands == before &&
			renderer.SupportsRigidInstancing(),
			"foreign calls fail before backend access and owner capability remains available");
	}
#endif
	result |= Check(!device.IRenderDevice::supportsRigidInstancing() &&
		device.context.IRenderContext::drawIndexedInstanced(3, 0, 0, worlds, 2) == RENDER_RESULT_UNSUPPORTED &&
		device.context.commands == before, "default optional seam accepts no commands");
	result |= Check(renderer.SubmitInstancedExternal(resources, state, packet, worlds, 1) == RENDER_RESULT_INVALID_ARGUMENT &&
		renderer.SubmitInstancedExternal(resources, state, packet, worlds, 33) == RENDER_RESULT_INVALID_ARGUMENT &&
		renderer.SubmitInstancedExternal(resources, state, packet, 0, 2) == RENDER_RESULT_INVALID_ARGUMENT &&
		device.context.commands == before, "invalid capacity and null arrays admit no commands");
	device.capability = false;
	result |= Check(!renderer.SupportsRigidInstancing() &&
		renderer.SubmitInstancedExternal(resources, state, packet, worlds, 2) == RENDER_RESULT_UNSUPPORTED &&
		device.context.commands == before, "unsupported capability rejects before side effects");
	device.capability = true;
	NativeDrawPacket bad = packet; bad.minimumVertexIndex = 3;
	result |= Check(renderer.SubmitInstancedExternal(resources, state, bad, worlds, 2) == RENDER_RESULT_INVALID_ARGUMENT &&
		device.context.commands == before, "uninitialized declared vertex range rejects before admission");
	bad = packet; bad.startIndex = 3;
	result |= Check(renderer.SubmitInstancedExternal(resources, state, bad, worlds, 2) == RENDER_RESULT_INVALID_ARGUMENT &&
		device.context.commands == before, "uninitialized index prefix rejects before admission");
	bad = packet; bad.baseVertex = -1;
	result |= Check(renderer.SubmitInstancedExternal(resources, state, bad, worlds, 2) == RENDER_RESULT_INVALID_ARGUMENT &&
		device.context.commands == before, "negative effective minimum vertex rejects");
	bad = packet; bad.baseVertex = INT_MAX; bad.minimumVertexIndex = UINT_MAX;
	result |= Check(renderer.SubmitInstancedExternal(resources, state, bad, worlds, 2) == RENDER_RESULT_INVALID_ARGUMENT &&
		device.context.commands == before, "overflowing base plus minimum rejects");
	bad = packet; bad.vertexBuffer = GpuHandle(packet.vertexBuffer.index(), packet.vertexBuffer.generation() + 1);
	result |= Check(renderer.SubmitInstancedExternal(resources, state, bad, worlds, 2) == RENDER_RESULT_INVALID_ARGUMENT &&
		device.context.commands == before, "stale generation rejects before admission");
	bad = packet; bad.texturePresenceMask = 1;
	result |= Check(renderer.SubmitInstancedExternal(resources, state, bad, worlds, 2) == RENDER_RESULT_INVALID_ARGUMENT &&
		device.context.commands == before, "texture mask mismatch rejects before admission");
	result |= Check(renderer.SubmitInstancedExternal(resources, state, packet, worlds, 2) == RENDER_RESULT_OK &&
		device.context.instanced == 1 && device.context.ordinary == 0 &&
		device.context.copiedCount == 2 && device.context.copied[1].values[12] == 2,
		"one admitted batch owns distinct worlds without ordinary replay");
	worlds[1].values[12] = 99;
	result |= Check(device.context.copied[1].values[12] == 2, "caller world poison does not change accepted values");
	result |= Check(renderer.SubmitInstancedExternal(resources, state, packet, worlds, 32) == RENDER_RESULT_OK &&
		device.context.copiedCount == 32, "maximum capacity accepted");
	bad = packet; bad.minimumVertexIndex = 1; bad.baseVertex = -1;
	result |= Check(renderer.SubmitInstancedExternal(resources, state, bad, worlds, 2) == RENDER_RESULT_OK,
		"indexed range uses base plus minimum rather than startVertex");
	// This synchronous backend executes the real direct facade, with no threaded
	// device special case or copy of SubmitInstancedInternal in the fixture.
	TextureDescriptor texture; texture.width = texture.height = 1;
	texture.format = RENDER_FORMAT_R8G8B8A8_UNORM;
	unsigned int pixel = 0xffffffffU; TextureSubresourceData textureData;
	textureData.data = &pixel; textureData.rowPitch = textureData.slicePitch = sizeof(pixel);
	NativeDrawPacket textured = packet;
	result |= Check(resources.CreateTexture(texture, &textureData, 1,
		&textured.textures[0]) == RENDER_RESULT_OK, "direct route publishes real texture authority");
	textured.texturePresenceMask = 1;
	device.context.route.clear();
	result |= Check(renderer.BeginFrame() == RENDER_RESULT_OK &&
		renderer.SubmitInstanced(resources, state, textured, worlds, 2) == RENDER_RESULT_OK,
		"direct facade accepts an instanced textured record");
	std::vector<InstancingTraceContext::Route> expectedRoute = {
		InstancingTraceContext::InstancedLayout, InstancingTraceContext::Vertex};
	expectedRoute.insert(expectedRoute.end(), LEGACY_TEXTURE_STAGE_COUNT, InstancingTraceContext::Texture);
	expectedRoute.push_back(InstancingTraceContext::Topology);
	expectedRoute.push_back(InstancingTraceContext::Index);
	expectedRoute.push_back(InstancingTraceContext::Instanced);
	result |= Check(device.context.route == expectedRoute && device.context.routedMask == 1,
		"direct instanced setter precedes geometry and draw with the real mask");
	const LegacyVertexLayout routed = device.context.routedLayout;
	result |= Check(routed.stride == textured.vertexLayout.stride &&
		routed.elementCount == textured.vertexLayout.elementCount &&
		routed.preTransformed == textured.vertexLayout.preTransformed &&
		device.context.routedState.constants.world.values[0] == state.constants.world.values[0],
		"direct route preserves state and layout header");
	for (unsigned int i = 0; i < textured.vertexLayout.elementCount; ++i)
		result |= Check(routed.elements[i].semantic == textured.vertexLayout.elements[i].semantic &&
			routed.elements[i].semanticIndex == textured.vertexLayout.elements[i].semanticIndex &&
			routed.elements[i].format == textured.vertexLayout.elements[i].format &&
			routed.elements[i].byteOffset == textured.vertexLayout.elements[i].byteOffset,
			"direct route forwards every active layout element");
	device.context.route.clear();
	expectedRoute.front() = InstancingTraceContext::OrdinaryLayout;
	expectedRoute.back() = InstancingTraceContext::Indexed;
	result |= Check(renderer.Submit(resources, state, textured) == RENDER_RESULT_OK &&
		device.context.route == expectedRoute && device.context.routedMask == 1 &&
		renderer.EndFrame(false) == RENDER_RESULT_OK,
		"ordinary direct draw retains its ordinary layout setter and order");
	result |= TestRigidRangeAdmission(renderer, device, resources, textured);
	device.context.drawResult = RENDER_RESULT_UNSUPPORTED;
	const unsigned int ordinaryBefore = device.context.ordinary;
	result |= Check(renderer.SubmitInstancedExternal(resources, state, packet, worlds, 2) == RENDER_RESULT_FAILED &&
		device.context.ordinary == ordinaryBefore, "post-admission unsupported is terminal and never replays");
	device.context.drawResult = RENDER_RESULT_FAILED;
	result |= Check(renderer.SubmitInstancedExternal(resources, state, packet, worlds, 2) == RENDER_RESULT_FAILED &&
		device.context.ordinary == ordinaryBefore, "accepted execution failure is never ordinary replay");
	device.context.stateResult = RENDER_RESULT_UNSUPPORTED;
	const unsigned int instancedBefore = device.context.instanced;
	result |= Check(renderer.SubmitInstancedExternal(resources, state, packet, worlds, 2) == RENDER_RESULT_FAILED &&
		device.context.instanced == instancedBefore, "setup failure stops before draw and cannot invite replay");
	result |= Check(resources.Shutdown() == RENDER_RESULT_OK, "fixture releases resources");
	result |= Check(owner->BeginShutdown() == RENDER_RESULT_OK &&
		NativeW3DRecoveryTestAccess::Detach(renderer, owner) == RENDER_RESULT_OK, "fixture detaches borrowed state");
	owner->Release();
	return result;
}

int TestSortedUploadAdmission()
{
	int result = 0;
	InstancingTraceDevice device;
	NativeW3DRenderer renderer;
	NativeW3DResources resources;
	NativeW3DRenderState *owner = NativeW3DRenderState::Create(8);
	if (!owner) return Check(false, "sorted upload creates owner state");
	result |= Check(owner->BindOwner() == RENDER_RESULT_OK &&
		NativeW3DRecoveryTestAccess::Attach(renderer, owner, &device) == RENDER_RESULT_OK &&
		resources.Bind(&renderer) == RENDER_RESULT_OK, "sorted upload binds authority");
	BufferDescriptor vb, ib;
	unsigned char vertices[6 * 36] = {};
	unsigned short indices[] = {0, 1, 2, 2, 0, 1};
	vb.byteCount = sizeof(vertices); vb.stride = 36;
	vb.binding = RENDER_BUFFER_VERTEX; vb.usage = RENDER_USAGE_DYNAMIC;
	ib.byteCount = sizeof(indices); ib.stride = 2;
	ib.binding = RENDER_BUFFER_INDEX; ib.usage = RENDER_USAGE_DYNAMIC;
	NativeW3DSortedUpload upload;
	result |= Check(resources.CreateBuffer(vb, nullptr, 0, &upload.vertex) == RENDER_RESULT_OK &&
		resources.CreateBuffer(ib, nullptr, 0, &upload.index) == RENDER_RESULT_OK &&
		resources.UpdateBuffer(upload.vertex, vertices, sizeof(vertices), 0) == RENDER_RESULT_OK &&
		resources.UpdateBuffer(upload.index, indices, sizeof(indices), 0) == RENDER_RESULT_OK,
		"sorted fixture publishes the complete upload");
	LegacyLogicalState state;
	NativeDrawPacket source = RigidTestPacket();
	source.vertexOffset = 3 * 36;
	source.startIndex = 3;
	source.baseVertex = INT_MIN;
	source.minimumVertexIndex = source.startVertex = source.indexOffset = UINT_MAX;
	NativeW3DTextureBindingCache textures[2];
	NativeW3DSortedBatchBindingCache bindings[2];
	auto compare = [&](NativeW3DSortedUpload handles, RenderResult expected, const char *message)
	{
		// Reconstruct the former local packet, including every offset reset.
		NativeDrawPacket former = source;
		former.vertexBuffer = handles.vertex;
		former.indexBuffer = handles.index;
		former.indexOffset = former.startVertex = former.minimumVertexIndex = 0;
		former.baseVertex = 0;
		device.context.route.clear();
		const RenderResult previous = NativeW3DRecoveryTestAccess::SortedDraw(
			renderer, resources, state, former, nullptr, textures[0], bindings[0]);
		const auto commands = device.context.route;
		device.context.route.clear();
		const RenderResult current = NativeW3DRecoveryTestAccess::SortedDraw(
			renderer, resources, state, source, &handles, textures[1], bindings[1]);
		result |= Check(previous == expected && current == expected &&
			commands == device.context.route && (expected == RENDER_RESULT_OK ?
				device.context.boundVertex == handles.vertex && device.context.boundIndex == handles.index &&
				device.context.boundIndexOffset == 0 && device.context.boundVertexOffset == source.vertexOffset &&
				device.context.drawnBase == 0 : commands.empty()), message);
	};
	compare(upload, RENDER_RESULT_INVALID_ARGUMENT, "sorted submission requires a frame");
	result |= Check(renderer.BeginFrame() == RENDER_RESULT_OK, "start sorted upload frame");
	compare(upload, RENDER_RESULT_OK, "sorted normalization matches copied packet");
	compare(upload, RENDER_RESULT_OK, "known bindings retain the same ordered draw trace");
	device.operational = false;
	compare(upload, RENDER_RESULT_INVALID_ARGUMENT, "known bindings recheck backend readiness");
	device.operational = true;
	NativeW3DSortedUpload stale = upload;
	stale.vertex = GpuHandle(upload.vertex.index(), upload.vertex.generation() + 1);
	compare(stale, RENDER_RESULT_INVALID_ARGUMENT, "reject stale vertex generation");
	stale = upload;
	stale.index = GpuHandle(upload.index.index(), upload.index.generation() + 1);
	compare(stale, RENDER_RESULT_INVALID_ARGUMENT, "reject stale index generation");
	source.textures[7] = upload.vertex;
	compare(upload, RENDER_RESULT_INVALID_ARGUMENT, "reject undeclared texture handle");
	source.texturePresenceMask = 1U << 7;
	compare(upload, RENDER_RESULT_INVALID_ARGUMENT, "reject nontexture resource");
	TextureDescriptor texture;
	texture.width = texture.height = 1;
	texture.format = RENDER_FORMAT_R8G8B8A8_UNORM;
	unsigned int pixel = 0xffffffffU;
	TextureSubresourceData data;
	data.data = &pixel;
	data.rowPitch = data.slicePitch = sizeof(pixel);
	result |= Check(resources.CreateTexture(texture, &data, 1, &source.textures[7]) == RENDER_RESULT_OK,
		"publish last-stage texture");
	compare(upload, RENDER_RESULT_OK, "sorted submission binds live last-stage texture");
	result |= Check(resources.Destroy(source.textures[7]), "destroy known texture");
	compare(upload, RENDER_RESULT_INVALID_ARGUMENT, "known texture still requires live authority");
	source.textures[7] = GpuHandle();
	source.texturePresenceMask = 0;
	source.startIndex = UINT_MAX;
	compare(upload, RENDER_RESULT_INVALID_ARGUMENT, "index arithmetic cannot wrap");
	source.startIndex = 3;
	result |= Check(resources.UpdateBuffer(upload.vertex, vertices, 3 * 36, 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK, "discard old vertex suffix");
	compare(upload, RENDER_RESULT_INVALID_ARGUMENT, "discard invalidates known vertex range");
	source.vertexOffset = 0;
	compare(upload, RENDER_RESULT_OK, "new vertex prefix is usable");
	result |= Check(resources.UpdateBuffer(upload.index, indices, 6, 0,
		RENDER_BUFFER_UPDATE_DISCARD) == RENDER_RESULT_OK, "discard old index suffix");
	compare(upload, RENDER_RESULT_INVALID_ARGUMENT, "discard invalidates known index range");
	source.startIndex = 0;
	compare(upload, RENDER_RESULT_OK, "new index prefix is usable");
	result |= Check(NativeW3DRecoveryTestAccess::InvalidateBuffers(*owner) == RENDER_RESULT_OK,
		"advance the live buffer epoch");
	compare(upload, RENDER_RESULT_INVALID_ARGUMENT, "both paths reject stale epochs");
	result |= Check(renderer.EndFrame(false) == RENDER_RESULT_OK &&
		resources.Shutdown() == RENDER_RESULT_OK && owner->BeginShutdown() == RENDER_RESULT_OK &&
		NativeW3DRecoveryTestAccess::Detach(renderer, owner) == RENDER_RESULT_OK,
		"release sorted upload fixture");
	owner->Release();
	return result;
}

int TestTexturePublicationContract()
{
	int result = 0;
	int sentinel = 0;
	TextureBaseClass *texture =
		reinterpret_cast<TextureBaseClass *>(&sentinel);
	TextureClass *textureClass = reinterpret_cast<TextureClass *>(&sentinel);
	rts::render::ResetTrackedLegacyState();
	rts::render::SeedTrackedLegacyPipelineState();
	rts::render::PublishTextureStage(0, texture);
	rts::render::LegacyLogicalState state;
	result |= Check(rts::render::GetPublishedTextureStage(0) == texture,
		"native texture publication retains the typed stage source");
	result |= Check(rts::render::GetTrackedLegacyLogicalState(&state) &&
		(state.texturePresenceMask & 1U) != 0,
		"native texture publication updates neutral texture presence");
	rts::render::PublishTextureStage(
		rts::render::LEGACY_TEXTURE_STAGE_COUNT, texture);
	result |= Check(rts::render::GetPublishedTextureStage(
		rts::render::LEGACY_TEXTURE_STAGE_COUNT) == 0,
		"native texture publication rejects an out-of-range stage");
	rts::render::RecordTextureUse(textureClass);
	result |= Check(rts::render::GetTextureUseCount() == 1,
		"native texture publication records one stage use");
	rts::render::UnpublishTexture(texture);
	result |= Check(rts::render::GetPublishedTextureStage(0) == 0,
		"native texture unpublication clears the stage source");
	result |= Check(rts::render::GetTrackedLegacyLogicalState(&state) &&
		(state.texturePresenceMask & 1U) == 0,
		"native texture unpublication clears neutral texture presence");
	return result;
}

int TestTexturePublicationOperationalContract()
{
	int result = 0;
	result |= Check(
		rts::render::IsRenderTexturePublicationOperationalState(
			true, false, false, false),
		"legacy publication remains operational before a scene frame");
	result |= Check(
		!rts::render::IsRenderTexturePublicationOperationalState(
			true, true, false, false),
		"legacy publication is suppressed while the device is lost or resetting");
	result |= Check(
		!rts::render::IsRenderTexturePublicationOperationalState(
			false, false, false, false),
		"publication is suppressed after renderer shutdown");
	result |= Check(
		rts::render::IsRenderTexturePublicationOperationalState(
			true, false, true, true),
		"native publication is operational after bridge recovery");
	result |= Check(
		!rts::render::IsRenderTexturePublicationOperationalState(
			true, false, true, false),
		"native publication is suppressed while the bridge is inactive");
	return result;
}

struct TextureStageCommand
{
	unsigned int stage;
	rts::render::GpuHandle texture;
};

class TextureStageTraceContext
{
public:
	TextureStageTraceContext() : failStage(-1), failNext(false), commands()
	{
	}

	rts::render::RenderResult setTexture(unsigned int stage,
		rts::render::GpuHandle texture)
	{
		TextureStageCommand command;
		command.stage = stage;
		command.texture = texture;
		commands.push_back(command);
		if (failNext && static_cast<int>(stage) == failStage)
		{
			failNext = false;
			return rts::render::RENDER_RESULT_FAILED;
		}
		return rts::render::RENDER_RESULT_OK;
	}

	int failStage;
	bool failNext;
	std::vector<TextureStageCommand> commands;
};

int TestTextureBindingCacheCommandTrace()
{
	using namespace rts::render;
	int result = 0;
	GpuHandle textures[LEGACY_TEXTURE_STAGE_COUNT];
	textures[1] = GpuHandle(4, 7);
	textures[5] = GpuHandle(9, 2);
	NativeW3DTextureBindingCache cache;
	TextureStageTraceContext trace;
	const unsigned int stageCount = LEGACY_TEXTURE_STAGE_COUNT;

	result |= Check(cache.Bind(&trace, textures) == RENDER_RESULT_OK &&
		trace.commands.size() == stageCount,
		"first sorted packet submits one texture command for each unknown stage");
	bool orderedStages = trace.commands.size() == stageCount;
	for (unsigned int stage = 0; orderedStages && stage < stageCount; ++stage)
	{
		orderedStages = trace.commands[stage].stage == stage &&
			trace.commands[stage].texture == textures[stage];
	}
	result |= Check(orderedStages,
		"first texture command trace preserves stage order and full handles");
	result |= Check(cache.Bind(&trace, textures) == RENDER_RESULT_OK &&
		trace.commands.size() == stageCount,
		"identical consecutive texture bindings emit no extra commands");

	textures[1] = GpuHandle(4, 8);
	result |= Check(cache.Bind(&trace, textures) == RENDER_RESULT_OK &&
		trace.commands.size() == stageCount + 1 &&
		trace.commands.back().stage == 1 &&
		trace.commands.back().texture == textures[1],
		"a reused texture slot with a new generation is submitted");

	const GpuHandle textureA = textures[1];
	textures[1] = GpuHandle();
	result |= Check(cache.Bind(&trace, textures) == RENDER_RESULT_OK &&
		trace.commands.size() == stageCount + 2 &&
		trace.commands.back().stage == 1 &&
		!trace.commands.back().texture.isValid(),
		"A-to-null transition submits the required unbind");
	textures[1] = textureA;
	result |= Check(cache.Bind(&trace, textures) == RENDER_RESULT_OK &&
		trace.commands.size() == stageCount + 3 &&
		trace.commands.back().stage == 1 &&
		trace.commands.back().texture == textureA,
		"null-to-A transition submits the required rebind");

	NativeW3DTextureBindingCache failureCache;
	TextureStageTraceContext failureTrace;
	failureTrace.failStage = 3;
	failureTrace.failNext = true;
	GpuHandle failureTextures[LEGACY_TEXTURE_STAGE_COUNT];
	failureTextures[0] = GpuHandle(20, 1);
	failureTextures[1] = GpuHandle(21, 1);
	failureTextures[2] = GpuHandle(22, 1);
	failureTextures[3] = GpuHandle(23, 1);
	result |= Check(failureCache.Bind(&failureTrace, failureTextures) ==
		RENDER_RESULT_FAILED && failureTrace.commands.size() == 4,
		"a failed texture command stops the current batch immediately");
	result |= Check(failureCache.Bind(&failureTrace, failureTextures) ==
		RENDER_RESULT_OK && failureTrace.commands.size() == 9 &&
		failureTrace.commands[4].stage == 3,
		"a failed stage is retried while earlier successful stages stay cached");

	NativeW3DTextureBindingCache nextBatchCache;
	const size_t beforeNextBatch = trace.commands.size();
	result |= Check(nextBatchCache.Bind(&trace, textures) == RENDER_RESULT_OK &&
		trace.commands.size() == beforeNextBatch + stageCount,
		"each sorted batch starts unknown and rebinds all stages");
	std::fprintf(stdout,
		"texture binding trace counts: first=%u repeat=0 generation=1 "
		"A-null-A=2 failed-attempt=4 retry=5 batch-reset=%u\n",
		stageCount, stageCount);
	return result;
}

enum SortedBatchCommandType
{
	SORTED_BATCH_TOPOLOGY_COMMAND,
	SORTED_BATCH_INDEX_BUFFER_COMMAND
};

struct SortedBatchCommand
{
	SortedBatchCommandType type;
	rts::render::GpuHandle buffer;
	rts::render::RenderFormat format;
	unsigned int offset;
	rts::render::RenderPrimitiveTopology topology;
};

class SortedBatchTraceContext
{
public:
	SortedBatchTraceContext() : failNextTopology(false), failNextIndexBuffer(false),
		commands()
	{
	}

	rts::render::RenderResult setPrimitiveTopology(
		rts::render::RenderPrimitiveTopology topology)
	{
		SortedBatchCommand command;
		command.type = SORTED_BATCH_TOPOLOGY_COMMAND;
		command.buffer = rts::render::GpuHandle();
		command.format = rts::render::RENDER_FORMAT_UNKNOWN;
		command.offset = 0;
		command.topology = topology;
		commands.push_back(command);
		if (failNextTopology)
		{
			failNextTopology = false;
			return rts::render::RENDER_RESULT_FAILED;
		}
		return rts::render::RENDER_RESULT_OK;
	}

	rts::render::RenderResult setIndexBuffer(rts::render::GpuHandle buffer,
		rts::render::RenderFormat format, unsigned int offset)
	{
		SortedBatchCommand command;
		command.type = SORTED_BATCH_INDEX_BUFFER_COMMAND;
		command.buffer = buffer;
		command.format = format;
		command.offset = offset;
		command.topology = rts::render::RENDER_PRIMITIVE_TRIANGLE_LIST;
		commands.push_back(command);
		if (failNextIndexBuffer)
		{
			failNextIndexBuffer = false;
			return rts::render::RENDER_RESULT_FAILED;
		}
		return rts::render::RENDER_RESULT_OK;
	}

	bool failNextTopology;
	bool failNextIndexBuffer;
	std::vector<SortedBatchCommand> commands;
};

int TestCompactRecordBindingAcknowledgements()
{
	using namespace rts::render;
	int result = 0;
	NativeW3DTextureBindingCache textures;
	TextureStageTraceContext textureTrace;
	GpuHandle slots[LEGACY_TEXTURE_STAGE_COUNT];
	slots[0] = GpuHandle(8, 2);
	textures.Acknowledge(slots);
	result |= Check(textures.Bind(&textureTrace, slots) == RENDER_RESULT_OK &&
		textureTrace.commands.empty(), "admitted compact draw acknowledges every texture slot");
	textures.Reset();
	result |= Check(textures.Bind(&textureTrace, slots) == RENDER_RESULT_OK &&
		textureTrace.commands.size() == LEGACY_TEXTURE_STAGE_COUNT,
		"reset forgets compact texture acknowledgements");
	NativeW3DSortedBatchBindingCache sorted;
	SortedBatchTraceContext sortedTrace;
	GpuHandle index(12, 3);
	result |= Check(!sorted.IsIndexBufferKnown(index, RENDER_FORMAT_R16_UINT, 0),
		"fresh batch requires the compact index binding");
	sorted.Acknowledge(RENDER_PRIMITIVE_TRIANGLE_LIST, index, RENDER_FORMAT_R16_UINT, 0);
	result |= Check(sorted.IsIndexBufferKnown(index, RENDER_FORMAT_R16_UINT, 0) &&
		!sorted.IsIndexBufferKnown(GpuHandle(12, 4), RENDER_FORMAT_R16_UINT, 0) &&
		!sorted.IsIndexBufferKnown(index, RENDER_FORMAT_R32_UINT, 0) &&
		!sorted.IsIndexBufferKnown(index, RENDER_FORMAT_R16_UINT, 2),
		"compact acknowledgement retains the complete generation and index tuple");
	result |= Check(sorted.BindTopology(&sortedTrace, RENDER_PRIMITIVE_TRIANGLE_LIST) == RENDER_RESULT_OK &&
		sorted.BindIndexBuffer(&sortedTrace, index, RENDER_FORMAT_R16_UINT, 0) == RENDER_RESULT_OK &&
		sortedTrace.commands.empty(), "fallback submissions reuse acknowledged compact bindings");
	sorted.Reset();
	result |= Check(!sorted.IsIndexBufferKnown(index, RENDER_FORMAT_R16_UINT, 0),
		"batch reset forgets the compact index acknowledgement");
	return result;
}

int TestSortedBatchBindingCacheCommandTrace()
{
	using namespace rts::render;
	int result = 0;
	NativeW3DSortedBatchBindingCache cache;
	SortedBatchTraceContext trace;
	const GpuHandle indexA(30, 4);
	const GpuHandle indexANextGeneration(30, 5);

	result |= Check(cache.BindTopology(&trace, RENDER_PRIMITIVE_TRIANGLE_LIST) ==
		RENDER_RESULT_OK && trace.commands.size() == 1 &&
		trace.commands[0].type == SORTED_BATCH_TOPOLOGY_COMMAND,
		"first sorted packet records its topology command");
	result |= Check(cache.BindIndexBuffer(&trace, indexA, RENDER_FORMAT_R16_UINT,
		0) == RENDER_RESULT_OK && trace.commands.size() == 2 &&
		trace.commands[1].type == SORTED_BATCH_INDEX_BUFFER_COMMAND &&
		trace.commands[1].buffer == indexA &&
		trace.commands[1].format == RENDER_FORMAT_R16_UINT &&
		trace.commands[1].offset == 0,
		"first sorted packet records the full index binding tuple");
	result |= Check(cache.BindTopology(&trace, RENDER_PRIMITIVE_TRIANGLE_LIST) ==
		RENDER_RESULT_OK && cache.BindIndexBuffer(&trace, indexA,
		RENDER_FORMAT_R16_UINT, 0) == RENDER_RESULT_OK &&
		trace.commands.size() == 2,
		"repeated topology and exact index bindings emit no commands");

	result |= Check(cache.BindIndexBuffer(&trace, indexANextGeneration,
		RENDER_FORMAT_R16_UINT, 0) == RENDER_RESULT_OK &&
		trace.commands.size() == 3 &&
		trace.commands.back().buffer == indexANextGeneration,
		"recycled index slots with a new generation are rebound");
	result |= Check(cache.BindIndexBuffer(&trace, indexANextGeneration,
		RENDER_FORMAT_R32_UINT, 0) == RENDER_RESULT_OK &&
		trace.commands.size() == 4 &&
		trace.commands.back().format == RENDER_FORMAT_R32_UINT,
		"an index-format change is rebound");
	result |= Check(cache.BindIndexBuffer(&trace, indexANextGeneration,
		RENDER_FORMAT_R32_UINT, 4) == RENDER_RESULT_OK &&
		trace.commands.size() == 5 && trace.commands.back().offset == 4,
		"an index-offset change is rebound");
	result |= Check(cache.BindTopology(&trace, RENDER_PRIMITIVE_LINE_LIST) ==
		RENDER_RESULT_OK && trace.commands.size() == 6 &&
		trace.commands.back().topology == RENDER_PRIMITIVE_LINE_LIST,
		"a topology change is rebound");

	trace.failNextIndexBuffer = true;
	result |= Check(cache.BindIndexBuffer(&trace, indexA, RENDER_FORMAT_R16_UINT,
		0) == RENDER_RESULT_FAILED && trace.commands.size() == 7,
		"a failed index bind is surfaced and not cached");
	result |= Check(cache.BindIndexBuffer(&trace, indexA, RENDER_FORMAT_R16_UINT,
		0) == RENDER_RESULT_OK && trace.commands.size() == 8 &&
		trace.commands.back().buffer == indexA &&
		cache.BindIndexBuffer(&trace, indexA, RENDER_FORMAT_R16_UINT, 0) ==
			RENDER_RESULT_OK && trace.commands.size() == 8,
		"the failed index bind is retried, then the successful tuple is cached");

	trace.failNextTopology = true;
	result |= Check(cache.BindTopology(&trace, RENDER_PRIMITIVE_TRIANGLE_STRIP) ==
		RENDER_RESULT_FAILED && trace.commands.size() == 9,
		"a failed topology bind is surfaced and not cached");
	result |= Check(cache.BindTopology(&trace, RENDER_PRIMITIVE_TRIANGLE_STRIP) ==
		RENDER_RESULT_OK && trace.commands.size() == 10 &&
		cache.BindTopology(&trace, RENDER_PRIMITIVE_TRIANGLE_STRIP) ==
			RENDER_RESULT_OK && trace.commands.size() == 10,
		"the failed topology bind is retried, then the successful value is cached");

	NativeW3DSortedBatchBindingCache nextBatchCache;
	result |= Check(nextBatchCache.BindTopology(&trace,
		RENDER_PRIMITIVE_TRIANGLE_STRIP) == RENDER_RESULT_OK &&
		nextBatchCache.BindIndexBuffer(&trace, indexA, RENDER_FORMAT_R16_UINT,
			0) == RENDER_RESULT_OK && trace.commands.size() == 12,
		"a new sorted batch starts unknown and reissues both bindings");
	std::fprintf(stdout,
		"sorted batch binding trace counts: first=2 repeated=0 tuple-changes=4 "
		"failed-bind-retries=2 batch-reset=2\n");
	return result;
}

#if defined(_WIN32) && defined(RTS_RENDERER_HAS_D3D11)
void CountReadinessCleanup(void *context)
{
	++*static_cast<unsigned int *>(context);
}

struct ForeignReadinessRequest
{
	rts::render::NativeW3DRenderer *renderer;
	rts::render::NativeW3DRenderState *state;
	rts::render::NativeW3DOwnerToken *token;
	bool initialized;
	bool backendOperational;
	rts::render::RenderResult enqueued;
};

DWORD WINAPI ProbeAndEnqueueReadinessCleanup(void *parameter)
{
	ForeignReadinessRequest *request = static_cast<ForeignReadinessRequest *>(parameter);
	request->initialized = request->renderer->IsInitialized();
	request->backendOperational =
		rts::render::NativeW3DRecoveryTestAccess::BackendOperational(*request->renderer);
	request->enqueued = request->state->EnqueueCleanup(
		CountReadinessCleanup, request->token);
	return 0;
}

// Called after the existing native device fixture has finished its draws. It
// owns shutdown of that device and tests readiness against its real transition.
int TestRendererReadinessLifecycle(rts::render::IRenderDevice *device)
{
	using namespace rts::render;
	int result = 0;
	NativeW3DRenderer renderer;
	NativeW3DRenderState *state = NativeW3DRenderState::Create(2);
	if (state == 0) return Check(false, "readiness fixture creates its production state");
	const RenderResult bound = state->BindOwner();
	const RenderResult attached = bound == RENDER_RESULT_OK ?
		NativeW3DRecoveryTestAccess::Attach(renderer, state, device) : bound;
	result |= Check(attached == RENDER_RESULT_OK,
		"readiness fixture attaches the initialized device to the real renderer");
	if (attached != RENDER_RESULT_OK)
	{
		state->BeginShutdown();
		NativeW3DRecoveryTestAccess::Detach(renderer, state);
		state->Release();
		return result;
	}
	result |= Check(renderer.IsInitialized() &&
		NativeW3DRecoveryTestAccess::BackendOperational(renderer),
		"attached owner observes live backend readiness");
	unsigned int callbacks = 0;
	NativeW3DOwnerToken *token = NativeW3DOwnerToken::Create(&callbacks, 0);
	result |= Check(token != 0, "readiness fixture creates an opaque cleanup token");
	if (token != 0)
	{
		ForeignReadinessRequest request = { &renderer, state, token, true, true,
			RENDER_RESULT_FAILED };
		HANDLE worker = CreateThread(0, 0, ProbeAndEnqueueReadinessCleanup, &request, 0, 0);
		result |= Check(worker != 0, "readiness fixture starts its joined foreign producer");
		if (worker != 0)
		{
			WaitForSingleObject(worker, INFINITE);
			CloseHandle(worker);
			result |= Check(!request.initialized && !request.backendOperational &&
				request.enqueued == RENDER_RESULT_OK && state->PendingCleanup() == 1,
				"foreign readiness is rejected while foreign cleanup is accepted");
			result |= Check(renderer.IsInitialized() &&
				NativeW3DRecoveryTestAccess::BackendOperational(renderer) && callbacks == 0,
				"owner readiness neither hides nor executes pending foreign cleanup");
		}
		token->Release();
	}
	device->shutdown();
	result |= Check(!renderer.IsInitialized() &&
		!NativeW3DRecoveryTestAccess::BackendOperational(renderer) && state->IsOwnerThread(),
		"backend unavailability is observed live without losing cleanup ownership");
	result |= Check(state->BeginShutdown() == RENDER_RESULT_OK &&
		!renderer.IsInitialized() && !NativeW3DRecoveryTestAccess::BackendOperational(renderer) &&
		NativeW3DRecoveryTestAccess::Device(*state) == device,
		"closed owner rejects readiness but retains attached device access for cleanup");
	const unsigned int pending = state->PendingCleanup();
	unsigned int drained = 0;
	result |= Check(state->DrainCleanup(0, &drained) == RENDER_RESULT_OK &&
		drained == pending && callbacks == pending && state->PendingCleanup() == 0,
		"closed owner drains exactly the accepted foreign cleanup");
	result |= Check(NativeW3DRecoveryTestAccess::Detach(renderer, state) == RENDER_RESULT_OK &&
		!renderer.IsInitialized() && !NativeW3DRecoveryTestAccess::BackendOperational(renderer),
		"terminal detachment leaves no stale renderer readiness");
	state->Release();
	return result;
}

const wchar_t *kD3D11InputLayoutTestWindowClass =
	L"GeneralsGameCodeD3D11InputLayoutTestWindow";

LRESULT CALLBACK D3D11InputLayoutTestWindowProcedure(HWND window,
	UINT message, WPARAM wparam, LPARAM lparam)
{
	return DefWindowProcW(window, message, wparam, lparam);
}

int TestD3D11TexturedInputLayoutSafety()
{
	using namespace rts::render;
	WNDCLASSEXW windowClass;
	ZeroMemory(&windowClass, sizeof(windowClass));
	windowClass.cbSize = sizeof(windowClass);
	windowClass.lpfnWndProc = D3D11InputLayoutTestWindowProcedure;
	windowClass.hInstance = GetModuleHandleW(0);
	windowClass.lpszClassName = kD3D11InputLayoutTestWindowClass;
	const ATOM classAtom = RegisterClassExW(&windowClass);
	if (classAtom == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
	{
		return Check(false, "D3D11 input-layout test registers its window class");
	}
	HWND window = CreateWindowExW(0, kD3D11InputLayoutTestWindowClass,
		L"D3D11 input-layout safety", WS_OVERLAPPED, 0, 0, 64, 64, 0, 0,
		windowClass.hInstance, 0);
	if (window == 0)
	{
		return Check(false, "D3D11 input-layout test creates a hidden window");
	}

	IRenderDevice *device = CreateD3D11RenderDevice();
	int result = Check(device != 0,
		"D3D11 input-layout test creates a native device");
	if (device == 0)
	{
		DestroyWindow(window);
		return result;
	}
	RenderDeviceParameters parameters;
	parameters.backend = RENDER_BACKEND_D3D11;
	parameters.window = window;
	parameters.width = 64;
	parameters.height = 64;
	parameters.enableVsync = false;
	parameters.allowSoftwareFallback = true;
	const RenderResult initializeResult = device->initialize(parameters);
	result |= Check(initializeResult == RENDER_RESULT_OK,
		"D3D11 input-layout test initializes its native device");
	if (initializeResult != RENDER_RESULT_OK)
	{
		device->shutdown();
		delete device;
		DestroyWindow(window);
		return result;
	}

	struct XYZVertex
	{
		float x;
		float y;
		float z;
	};
	const XYZVertex xyzVertices[3] = {
		{ -0.5f, -0.5f, 0.0f },
		{ 0.0f, 0.5f, 0.0f },
		{ 0.5f, -0.5f, 0.0f }
	};
	BufferDescriptor xyzDescriptor;
	xyzDescriptor.byteCount = sizeof(xyzVertices);
	xyzDescriptor.stride = sizeof(XYZVertex);
	xyzDescriptor.binding = RENDER_BUFFER_VERTEX;
	xyzDescriptor.usage = RENDER_USAGE_IMMUTABLE;
	GpuHandle xyzBuffer;
	result |= Check(device->createBuffer(xyzDescriptor, xyzVertices,
		sizeof(xyzVertices), &xyzBuffer) == RENDER_RESULT_OK,
		"plain XYZ input fixture creates a 12-byte vertex stream");

	LegacyVertexLayout xyzLayout;
	xyzLayout.stride = sizeof(XYZVertex);
	xyzLayout.elementCount = 1;
	xyzLayout.elements[0].semantic = RENDER_VERTEX_SEMANTIC_POSITION;
	xyzLayout.elements[0].semanticIndex = 0;
	xyzLayout.elements[0].format = RENDER_VERTEX_DATA_FLOAT3;
	xyzLayout.elements[0].byteOffset = 0;
	LegacyLogicalState state;
	IRenderContext *context = device->immediateContext();
	bool frameStarted = context != 0 &&
		context->beginFrame() == RENDER_RESULT_OK;
	result |= Check(frameStarted,
		"plain XYZ input fixture begins a D3D11 frame");
	if (frameStarted)
	{
		const RenderResult layoutResult = context->setLegacyStateForLayout(
			state, xyzLayout, 0);
		result |= Check(layoutResult == RENDER_RESULT_OK,
			"plain XYZ selects the unweighted shader and bounded layout");
		result |= Check(context->setVertexBuffer(xyzBuffer,
			sizeof(XYZVertex), 0) == RENDER_RESULT_OK,
			"plain XYZ binds its exact 12-byte source stride");
		result |= Check(context->setPrimitiveTopology(
			RENDER_PRIMITIVE_TRIANGLE_LIST) == RENDER_RESULT_OK &&
			context->draw(3, 0) == RENDER_RESULT_OK,
			"plain XYZ draws without a synthesized 16-byte read");
		result |= Check(context->endFrame() == RENDER_RESULT_OK,
			"plain XYZ input fixture ends its D3D11 frame");
	}

	struct WeightedVertex
	{
		float x;
		float y;
		float z;
		float weight0[4];
	};
	const WeightedVertex weightedVertices[3] = {
		{ -0.5f, -0.5f, 0.0f, { 1.0f, 0.0f, 0.0f, 0.0f } },
		{ 0.0f, 0.5f, 0.0f, { 1.0f, 0.0f, 0.0f, 0.0f } },
		{ 0.5f, -0.5f, 0.0f, { 1.0f, 0.0f, 0.0f, 0.0f } }
	};
	BufferDescriptor weightedDescriptor;
	weightedDescriptor.byteCount = sizeof(weightedVertices);
	weightedDescriptor.stride = sizeof(WeightedVertex);
	weightedDescriptor.binding = RENDER_BUFFER_VERTEX;
	weightedDescriptor.usage = RENDER_USAGE_IMMUTABLE;
	GpuHandle weightedBuffer;
	result |= Check(device->createBuffer(weightedDescriptor, weightedVertices,
		sizeof(weightedVertices), &weightedBuffer) == RENDER_RESULT_OK,
		"weighted input fixture creates its source stream");
	LegacyVertexLayout weightedLayout = xyzLayout;
	weightedLayout.stride = sizeof(WeightedVertex);
	weightedLayout.elementCount = 2;
	weightedLayout.elements[1].semantic = RENDER_VERTEX_SEMANTIC_BLEND_WEIGHT;
	weightedLayout.elements[1].semanticIndex = 0;
	weightedLayout.elements[1].format = RENDER_VERTEX_DATA_FLOAT4;
	weightedLayout.elements[1].byteOffset = 12;
	frameStarted = context->beginFrame() == RENDER_RESULT_OK;
	result |= Check(frameStarted,
		"weighted input fixture begins a D3D11 frame");
	if (frameStarted)
	{
		const RenderResult layoutResult = context->setLegacyStateForLayout(
			state, weightedLayout, 0);
		result |= Check(layoutResult == RENDER_RESULT_OK,
			"weighted XYZ selects the weighted shader and layout");
		result |= Check(context->setVertexBuffer(weightedBuffer,
			sizeof(WeightedVertex), 0) == RENDER_RESULT_OK &&
			context->setPrimitiveTopology(
				RENDER_PRIMITIVE_TRIANGLE_LIST) == RENDER_RESULT_OK &&
			context->draw(3, 0) == RENDER_RESULT_OK,
			"weighted XYZ draws through its explicit blend declaration");
		result |= Check(context->endFrame() == RENDER_RESULT_OK,
			"weighted input fixture ends its D3D11 frame");
	}

	LegacyVertexLayout shortLayout = xyzLayout;
	shortLayout.stride = 8;
	frameStarted = context->beginFrame() == RENDER_RESULT_OK;
	result |= Check(frameStarted,
		"short XYZ input fixture begins a D3D11 frame");
	if (frameStarted)
	{
		result |= Check(context->setLegacyStateForLayout(state, shortLayout, 0) ==
			RENDER_RESULT_INVALID_ARGUMENT,
			"short XYZ rejects a position declaration outside its source stride");
		result |= Check(context->endFrame() == RENDER_RESULT_OK,
			"short XYZ input fixture ends its D3D11 frame");
	}

	if (xyzBuffer.isValid())
	{
		result |= Check(device->destroyResource(xyzBuffer),
			"plain XYZ input fixture releases its buffer");
	}
	if (weightedBuffer.isValid())
	{
		result |= Check(device->destroyResource(weightedBuffer),
			"weighted input fixture releases its buffer");
	}
	result |= TestRendererReadinessLifecycle(device);
	device->shutdown();
	delete device;
	DestroyWindow(window);
	return result;
}
#endif
}

int main()
{
	int result = 0;
	result |= TestInstancingAdmission();
	result |= TestSortedUploadAdmission();
	result |= TestTexturePublicationContract();
	result |= TestTexturePublicationOperationalContract();
	result |= TestTextureBindingCacheCommandTrace();
	result |= TestSortedBatchBindingCacheCommandTrace();
	result |= TestCompactRecordBindingAcknowledgements();
#if defined(_WIN32) && defined(RTS_RENDERER_HAS_D3D11)
	result |= TestD3D11TexturedInputLayoutSafety();
#endif
	rts::render::NativeW3DRenderer renderer;
	rts::render::NativeW3DResources resources;
	rts::render::NativeW3DRendererDescriptor descriptor;
	rts::render::NativeDrawPacket packet;
	rts::render::LegacyLogicalState state;
	rts::render::RenderViewport viewport(0.0f, 0.0f, 640.0f, 480.0f,
		0.0f, 1.0f);
	rts::render::RenderVertexLayout layout;
	rts::render::RenderMatrix4 matrix;
	result |= Check(layout.elements[0].format ==
		rts::render::RENDER_VERTEX_DATA_FLOAT3,
		"neutral position elements preserve the legacy FLOAT3 default");

	layout.stride = 16;
	layout.elementCount = 1;
	layout.elements[0].semantic = rts::render::RENDER_VERTEX_SEMANTIC_POSITION;
	layout.elements[0].format = rts::render::RENDER_VERTEX_DATA_FLOAT3;
	result |= Check(layout.elements[0].semantic ==
		rts::render::RENDER_VERTEX_SEMANTIC_POSITION &&
		viewport.width == 640.0f && viewport.maximumDepth == 1.0f &&
		matrix.values[0] == 1.0f && matrix.values[15] == 1.0f &&
		packet.indexFormat == rts::render::RENDER_FORMAT_R16_UINT &&
		packet.topology == rts::render::RENDER_PRIMITIVE_TRIANGLE_LIST,
		"native vocabulary has stable neutral defaults");

	result |= Check(renderer.BeginFrame() == rts::render::RENDER_RESULT_INVALID_ARGUMENT,
		"cannot begin a native frame before initialization");
	result |= Check(renderer.SetViewport(viewport) ==
		rts::render::RENDER_RESULT_INVALID_ARGUMENT,
		"cannot set a native viewport before initialization");
	result |= Check(renderer.EndFrame(false) == rts::render::RENDER_RESULT_INVALID_ARGUMENT,
		"cannot end a native frame before initialization");
	result |= Check(renderer.Submit(resources, state, packet) == rts::render::RENDER_RESULT_INVALID_ARGUMENT,
		"cannot submit a native draw before initialization");
	descriptor.width = 640;
	descriptor.height = 480;
	result |= Check(renderer.Initialize(0, descriptor) == rts::render::RENDER_RESULT_INVALID_ARGUMENT,
		"a native facade rejects a null window without creating a legacy device");
	result |= Check(!renderer.IsInitialized() && !renderer.IsFrameOpen(),
		"a failed initialization leaves no native renderer state behind");
	result |= Check(renderer.RecoverDevice() == rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
		renderer.Resize(640, 480) == rts::render::RENDER_RESULT_INVALID_ARGUMENT,
		"recovery and resize reject an uninitialized native facade");
	result |= Check(renderer.Shutdown() == rts::render::RENDER_RESULT_OK,
		"shutdown is idempotent before native initialization");
	result |= Check(resources.Bind(0) == rts::render::RENDER_RESULT_INVALID_ARGUMENT &&
		!resources.Destroy(packet.vertexBuffer),
		"native resource tables reject an unbound renderer and stale handles");
	return result;
}
