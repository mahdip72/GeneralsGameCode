#include "Renderer/GameRigidDrawBatch.h"
#include "Renderer/LegacyFvfLayout.h"
#include "Renderer/MeshLaneLights.h"
#ifdef _WIN64
#include "Lib/NativePerformance.h"
#endif

#include <stdio.h>
#include <string.h>
#include <limits>
#include <vector>

using namespace rts::render;

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
namespace rts { namespace render {
class LegacyMeshSnapshotTestAccess
{
public:
	static unsigned long long Base(const LegacyLogicalState &state)
	{
		return LegacyMeshSnapshot::PacketBase(state);
	}
	static unsigned long long Constants(const LegacyLogicalState &state)
	{
		return LegacyMeshSnapshot::FactoredConstants(state);
	}
};
} }
#endif

namespace {
int failures = 0;
#define CHECK(x) do { if (!(x)) { ++failures; fprintf(stderr, "line %d: %s\n", __LINE__, #x); } } while (0)

struct Event
{
	unsigned int geometry;
	unsigned int count;
	bool instanced;
	float ambient;
	float material;
	float worlds[RENDER_RIGID_INSTANCE_MAX];
};

class RecordingSink : public GameRigidDrawSink
{
public:
	RecordingSink() : instanceResult(RENDER_RESULT_OK),
		ordinaryResult(RENDER_RESULT_OK), instanceCalls(0), ordinaryCalls(0) {}
	virtual RenderResult Ordinary(const LegacyLogicalState &state,
		const NativeDrawPacket &packet)
	{
		++ordinaryCalls;
#ifdef _WIN64
		ordinaryProof = LegacyShadowSnapshot::Proof(state);
		CHECK(!LegacyShadowSnapshot::NonWorldIdentity(state));
		const LegacyLogicalState copy = state;
		CHECK(!LegacyShadowSnapshot::Proof(copy).base);
#endif
		Record(state, packet, &state.constants.world, 1, false);
		return ordinaryResult;
	}
	virtual RenderResult Instanced(const LegacyLogicalState &state,
		const NativeDrawPacket &packet, const RenderMatrix4 *worlds,
		unsigned int count)
	{
		++instanceCalls;
		if (instanceResult != RENDER_RESULT_UNSUPPORTED)
			Record(state, packet, worlds, count, true);
		return instanceResult;
	}
	void Record(const LegacyLogicalState &state, const NativeDrawPacket &packet,
		const RenderMatrix4 *worlds, unsigned int count, bool instanced)
	{
		Event event;
		event.geometry = packet.vertexBuffer.index();
		event.count = count;
		event.instanced = instanced;
		event.ambient = state.constants.globalAmbient.x;
		event.material = state.constants.material.diffuse.x;
		for (unsigned int i = 0; i < count; ++i)
			event.worlds[i] = worlds[i].values[12];
		events.push_back(event);
	}
	RenderResult instanceResult;
	RenderResult ordinaryResult;
	unsigned int instanceCalls;
	unsigned int ordinaryCalls;
#ifdef _WIN64
	LegacyShadowSnapshot::DrawProof ordinaryProof{};
#endif
	std::vector<Event> events;
};

NativeDrawPacket Packet(unsigned int id)
{
	NativeDrawPacket p;
	p.vertexBuffer = GpuHandle(id, 1);
	p.indexBuffer = GpuHandle(100, 1);
	p.indexed = true;
	p.vertexCount = 3;
	p.indexCount = 3;
	p.vertexStride = 36;
	p.vertexFormat = RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
	p.topology = RENDER_PRIMITIVE_TRIANGLE_LIST;
	p.vertexLayout.stride = 36;
	p.vertexLayout.elementCount = 4;
	const RenderVertexSemantic semantic[4] = { RENDER_VERTEX_SEMANTIC_POSITION,
		RENDER_VERTEX_SEMANTIC_NORMAL, RENDER_VERTEX_SEMANTIC_DIFFUSE,
		RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE };
	const RenderVertexDataFormat format[4] = { RENDER_VERTEX_DATA_FLOAT3,
		RENDER_VERTEX_DATA_FLOAT3, RENDER_VERTEX_DATA_COLOR_BGRA8,
		RENDER_VERTEX_DATA_FLOAT2 };
	const unsigned int offset[4] = { 0, 12, 24, 28 };
	for (unsigned int i = 0; i < 4; ++i)
	{
		p.vertexLayout.elements[i].semantic = semantic[i];
		p.vertexLayout.elements[i].semanticIndex = 0;
		p.vertexLayout.elements[i].format = format[i];
		p.vertexLayout.elements[i].byteOffset = offset[i];
	}
	return p;
}

LegacyLogicalState State(float x)
{
	LegacyLogicalState s;
	s.constants.world.values[12] = x;
	s.constants.globalAmbient.x = 0.25f;
	s.constants.material.diffuse.x = 0.75f;
	return s;
}

GameRigidCaptureResult Capture(GameRigidDrawBatch &batch, RecordingSink &sink,
	const NativeDrawPacket &packet, const LegacyLogicalState &state,
	uint64_t epoch = 1, uint64_t geometry = 1, uint64_t category = 1,
	bool enabled = true)
{
	return batch.Capture(sink, packet, state, epoch, geometry, category, enabled);
}

NativeDrawPacket Packet32(unsigned int id)
{
	NativeDrawPacket packet = Packet(id);
	const unsigned int fvf = LEGACY_FVF_XYZ | LEGACY_FVF_NORMAL | (1U << LEGACY_FVF_TEXCOUNT_SHIFT);
	packet.vertexStride = LegacyFvfVertexSize(fvf);
	CHECK(packet.vertexStride == 32);
	CHECK(DecodeLegacyFvfVertexLayout(fvf, packet.vertexStride, &packet.vertexLayout));
	CHECK(packet.vertexLayout.elementCount == 3 &&
		packet.vertexLayout.elements[2].byteOffset == 24);
	return packet;
}

void Exact32AdjacentBarrierOrderAndCapacity()
{
	GameRigidDrawBatch batch;
	RecordingSink sink;
	const NativeDrawPacket a = Packet32(1), b = Packet32(2);
	CHECK(IsRigidInstancingLayout(a.vertexLayout));
	CHECK(Capture(batch, sink, a, State(10)) == GAME_RIGID_PENDING_OWNED);
	CHECK(Capture(batch, sink, a, State(20)) == GAME_RIGID_PENDING_OWNED);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.events.size() == 1 && sink.events[0].instanced && sink.events[0].count == 2);
	CHECK(sink.events[0].worlds[0] == 10 && sink.events[0].worlds[1] == 20);
	// Real producer declaration, explicit barrier, then A,B,A in encounter order.
	CHECK(Capture(batch, sink, a, State(30), 2) == GAME_RIGID_PENDING_OWNED);
	CHECK(Capture(batch, sink, b, State(40), 2) == GAME_RIGID_PENDING_OWNED);
	CHECK(Capture(batch, sink, a, State(50), 2) == GAME_RIGID_PENDING_OWNED);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.events.size() == 4 && sink.instanceCalls == 1);
	CHECK(sink.events[1].geometry == 1 && sink.events[2].geometry == 2 && sink.events[3].geometry == 1);
	for (unsigned int i = 0; i < 33; ++i)
		CHECK(Capture(batch, sink, a, State(static_cast<float>(i)), 3) == GAME_RIGID_PENDING_OWNED);
	CHECK(batch.Count() == 1 && sink.events.back().count == RENDER_RIGID_INSTANCE_MAX);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.events.back().worlds[0] == 32);
	CHECK(batch.Diagnostics().accepted[0] == 38 && batch.Diagnostics().accepted[1] == 0);
	CHECK(batch.Diagnostics().declarations[0] == 38 && batch.Metrics().rejectedDraws == 0);
}

void AdmissionReasonCountsAndSaturation()
{
	GameRigidDrawBatch batch;
	RecordingSink sink;
	NativeDrawPacket packet = Packet32(1);
	LegacyLogicalState state = State(1);
	CHECK(Capture(batch, sink, packet, state, 1, 0) == GAME_RIGID_ORDINARY_REQUIRED);
	packet.indexed = false;
	CHECK(Capture(batch, sink, packet, state) == GAME_RIGID_ORDINARY_REQUIRED);
	packet = Packet32(1); packet.vertexStride = 40;
	CHECK(Capture(batch, sink, packet, state) == GAME_RIGID_ORDINARY_REQUIRED);
	packet = Packet32(1); packet.vertexLayout.elements[2].byteOffset = 28;
	CHECK(Capture(batch, sink, packet, state) == GAME_RIGID_ORDINARY_REQUIRED);
	packet = Packet32(1); packet.topology = RENDER_PRIMITIVE_TRIANGLE_STRIP;
	CHECK(Capture(batch, sink, packet, state) == GAME_RIGID_ORDINARY_REQUIRED);
	packet = Packet32(1);
	state.pipeline.vertexProgram = RENDER_LEGACY_VERTEX_TREES;
	CHECK(Capture(batch, sink, packet, state) == GAME_RIGID_ORDINARY_REQUIRED);
	state = State(1); state.pipeline.pixelProgram = RENDER_LEGACY_PIXEL_WATER_FLAT;
	CHECK(Capture(batch, sink, packet, state) == GAME_RIGID_ORDINARY_REQUIRED);
	state = State(1); state.pipeline.blend.blendEnable = true;
	CHECK(Capture(batch, sink, packet, state) == GAME_RIGID_ORDINARY_REQUIRED);
	state = State(1); state.pipeline.nPatchEnable = true;
	CHECK(Capture(batch, sink, packet, state) == GAME_RIGID_ORDINARY_REQUIRED);
	state = State(1); state.pipeline.alphaTestEnable = true;
	CHECK(Capture(batch, sink, packet, state) == GAME_RIGID_ORDINARY_REQUIRED);
	state = State(1); state.constants.world.values[0] = 0;
	CHECK(Capture(batch, sink, packet, state) == GAME_RIGID_ORDINARY_REQUIRED);
	// Multiple bad gates classify once at the first group, disabled hints count nothing.
	packet.indexed = false; packet.vertexStride = 40;
	CHECK(Capture(batch, sink, packet, state, 1, 0) == GAME_RIGID_ORDINARY_REQUIRED);
	CHECK(Capture(batch, sink, packet, state, 1, 0, 0, false) == GAME_RIGID_ORDINARY_REQUIRED);
	const GameRigidDrawBatch::AdmissionDiagnostics &d = batch.Diagnostics();
	CHECK(d.rejected[0] == 2);
	CHECK(d.rejected[1] == 1 && d.rejected[2] == 2 && d.rejected[3] == 1);
	CHECK(d.rejected[4] == 2 && d.rejected[5] == 3 && d.rejected[6] == 1);
	CHECK(batch.Metrics().rejectedDraws == 12 && batch.Metrics().capturedDraws == 0);
	CHECK(d.declarations[0] == 10 && d.declarations[1] == 0 && d.declarations[2] == 2);
	CHECK(sink.events.empty());
	CHECK(Capture(batch, sink, Packet(1), State(2)) == GAME_RIGID_PENDING_OWNED);
	CHECK(batch.Diagnostics().accepted[1] == 1 && batch.Diagnostics().declarations[1] == 1);
	uint64_t value = ~static_cast<uint64_t>(0) - 1;
	GameRigidDrawBatch::AdmissionDiagnostics::Increment(value);
	CHECK(value == ~static_cast<uint64_t>(0));
	GameRigidDrawBatch::AdmissionDiagnostics::Increment(value);
	CHECK(value == ~static_cast<uint64_t>(0));
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
}

void OwnedAdjacentAndSingleton()
{
	GameRigidDrawBatch batch;
	RecordingSink sink;
	NativeDrawPacket packet = Packet(1);
	LegacyLogicalState state = State(10);
	CHECK(Capture(batch, sink, packet, state) == GAME_RIGID_PENDING_OWNED);
	state.constants.world.values[12] = 20;
	CHECK(Capture(batch, sink, packet, state) == GAME_RIGID_PENDING_OWNED);
	CHECK(sink.events.empty());
	packet = Packet(99);
	state = State(99);
	state.constants.globalAmbient.x = 99;
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.events.size() == 1 && sink.instanceCalls == 1 && sink.ordinaryCalls == 0);
	CHECK(sink.events[0].geometry == 1 && sink.events[0].count == 2);
	CHECK(sink.events[0].worlds[0] == 10 && sink.events[0].worlds[1] == 20);
	CHECK(sink.events[0].ambient == 0.25f && sink.events[0].material == 0.75f);
	CHECK(batch.Metrics().capturedDraws == 2 && batch.Metrics().instancedBatches == 1);
	CHECK(batch.Metrics().instancedInstances == 2);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.events.size() == 1);
	CHECK(Capture(batch, sink, Packet(2), State(30)) == GAME_RIGID_PENDING_OWNED);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.ordinaryCalls == 1 && sink.events[1].geometry == 2);
	CHECK(batch.Metrics().singletonOrdinary == 1);
}

void OrderedBoundaryAttribution()
{
	using Reason = GameRigidDrawBatch::BoundaryStats;
	GameRigidDrawBatch batch;
	RecordingSink sink;
	batch.MeasureBoundaries(true);
	const NativeDrawPacket packet = Packet(3);
	LegacyLogicalState current = State(1);
	CHECK(Capture(batch, sink, packet, current) == GAME_RIGID_PENDING_OWNED);
	current.constants.world.values[12] = 2.0f;
	CHECK(Capture(batch, sink, packet, current) == GAME_RIGID_PENDING_OWNED);
	current.constants.lights[0].diffuse.y = 0.4375f;
	CHECK(Capture(batch, sink, packet, current) == GAME_RIGID_PENDING_OWNED);
	current.constants.globalAmbient.y = 0.125f;
	CHECK(Capture(batch, sink, packet, current) == GAME_RIGID_PENDING_OWNED);
	CHECK(Capture(batch, sink, packet, current, 1, 2) == GAME_RIGID_PENDING_OWNED);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	const auto &stats = batch.Boundaries();
	CHECK(stats.reasons[Reason::DiffuseOnly] == 1 && !stats.singletons[Reason::DiffuseOnly]);
	CHECK(stats.singletons[Reason::AmbientOnly] == 1 && stats.singletons[Reason::Geometry] == 1);
	CHECK(stats.reasons[Reason::Barrier] == 1 && stats.singletons[Reason::Barrier] == 1);
	CHECK(sink.instanceCalls == 1 && sink.ordinaryCalls == 3);
}

void EncounterOrderAndResolvedLight()
{
	GameRigidDrawBatch batch;
	RecordingSink sink;
	CHECK(Capture(batch, sink, Packet(1), State(1)) == GAME_RIGID_PENDING_OWNED);
	CHECK(Capture(batch, sink, Packet(2), State(2)) == GAME_RIGID_PENDING_OWNED);
	CHECK(Capture(batch, sink, Packet(1), State(3)) == GAME_RIGID_PENDING_OWNED);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.events.size() == 3 && sink.instanceCalls == 0);
	CHECK(sink.events[0].geometry == 1 && sink.events[1].geometry == 2 && sink.events[2].geometry == 1);
	LegacyLogicalState lightA = State(4), lightB = State(5);
	lightB.constants.lights[0].enabled = true;
	lightB.constants.lights[0].diffuse.x = 0.8f;
	CHECK(Capture(batch, sink, Packet(3), lightA) == GAME_RIGID_PENDING_OWNED);
	CHECK(Capture(batch, sink, Packet(3), lightB) == GAME_RIGID_PENDING_OWNED);
	// A null light environment leaves the actual tracked light values intact.
	// Producer supplies that resolved snapshot, not a null/default light key.
	lightB.constants.world.values[12] = 6;
	CHECK(Capture(batch, sink, Packet(3), lightB) == GAME_RIGID_PENDING_OWNED);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.events.size() == 5 && !sink.events[3].instanced && sink.events[4].count == 2);
}

#ifdef _WIN64
bool AppendMesh(GameRigidDrawBatch &batch, const GameRenderCommand &draw,
	const NativeDrawPacket &live, uint64_t epoch = 1, uint64_t geometry = 1, uint64_t category = 1,
	GameRigidDrawSink *rangeSink = nullptr)
{
	const GameRigidDrawBatch::MeshBindings bindings = {
		live.vertexBuffer, live.indexBuffer, live.textures, live.vertexStride,
		live.vertexOffset, live.indexOffset, live.indexFormat, live.vertexFormat, live.vertexLayout };
	return batch.TryAppendMesh(draw, bindings, epoch, geometry, category, rangeSink);
}

void AdjacentMeshBindings(NativeDrawPacket packet)
{
	GameRigidDrawBatch batch;
	RecordingSink sink;
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	packet.vertexOffset = 16;
	packet.indexOffset = 2;
	packet.baseVertex = 7;
	packet.startIndex = 11;
	packet.minimumVertexIndex = packet.startVertex = 5;
	GameRenderCommand draw = {};
	draw.type = GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES;
	draw.value0 = packet.startIndex;
	draw.value1 = packet.indexCount / 3;
	draw.value2 = packet.minimumVertexIndex;
	draw.value3 = packet.vertexCount;
	draw.value4 = static_cast<unsigned int>(packet.baseVertex);
	auto laneAppend = [&](const NativeDrawPacket &live) {
		const GameRigidDrawBatch::MeshBindings bindings = {
			live.vertexBuffer, live.indexBuffer, live.textures, live.vertexStride,
			live.vertexOffset, live.indexOffset, live.indexFormat, live.vertexFormat, live.vertexLayout };
		return batch.TryAppendMeshTriangles({draw.value4, draw.value0, draw.value1, draw.value2, draw.value3},
			bindings, 1, 1, 1, nullptr, true);
	};
	CHECK(!AppendMesh(batch, draw, packet));
	{
		LegacyShadowSnapshot lease;
		const LegacyLogicalState *state = lease.TryAcquire();
		CHECK(state != 0);
		if (!state) return;
		packet.texturePresenceMask = state->texturePresenceMask;
		CHECK(Capture(batch, sink, packet, *state) == GAME_RIGID_PENDING_OWNED);
		CHECK(!AppendMesh(batch, draw, packet)); // Nested capture cannot borrow the lease.
		CHECK(!laneAppend(packet));
	}
	CHECK(!AppendMesh(batch, draw, packet, 2));
	CHECK(!AppendMesh(batch, draw, packet, 1, 2));
	CHECK(!AppendMesh(batch, draw, packet, 1, 1, 2));
	GameRenderCommand other = draw;
	other.type = GAME_RENDER_COMMAND_DRAW_TRIANGLES;
	CHECK(!AppendMesh(batch, other, packet));
	other = draw; ++other.value0;
	CHECK(!AppendMesh(batch, other, packet));
	other = draw; ++other.value1;
	CHECK(!AppendMesh(batch, other, packet));
	other = draw; other.value1 = UINT_MAX;
	CHECK(!AppendMesh(batch, other, packet));
	other = draw; ++other.value2;
	CHECK(!AppendMesh(batch, other, packet));
	other = draw; ++other.value3;
	CHECK(!AppendMesh(batch, other, packet));
	other = draw; ++other.value4;
	CHECK(!AppendMesh(batch, other, packet));
	other.value4 = UINT_MAX;
	CHECK(!AppendMesh(batch, other, packet));

	NativeDrawPacket changed = packet;
	changed.vertexBuffer = GpuHandle(packet.vertexBuffer.index(), 2);
	CHECK(!AppendMesh(batch, draw, changed));
	CHECK(!laneAppend(changed));
	changed = packet; changed.indexBuffer = GpuHandle(packet.indexBuffer.index(), 2);
	CHECK(!AppendMesh(batch, draw, changed));
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		changed = packet; changed.textures[stage] = GpuHandle(42, 1);
		CHECK(!AppendMesh(batch, draw, changed));
	}
	changed = packet; ++changed.vertexStride;
	CHECK(!AppendMesh(batch, draw, changed));
	changed = packet; ++changed.vertexOffset;
	CHECK(!AppendMesh(batch, draw, changed));
	changed = packet; ++changed.indexOffset;
	CHECK(!AppendMesh(batch, draw, changed));
	changed = packet; changed.indexFormat = RENDER_FORMAT_R32_UINT;
	CHECK(!AppendMesh(batch, draw, changed));
	changed = packet; changed.vertexFormat = RENDER_VERTEX_POSITION3_COLOR;
	CHECK(!AppendMesh(batch, draw, changed));
	changed = packet; changed.vertexLayout.preTransformed = true;
	CHECK(!AppendMesh(batch, draw, changed));
	changed = packet; ++changed.vertexLayout.elements[0].semanticIndex;
	CHECK(!AppendMesh(batch, draw, changed));
	changed = packet; ++changed.vertexLayout.elements[RenderVertexLayout::MAX_ELEMENT_COUNT - 1].byteOffset;
	CHECK(!AppendMesh(batch, draw, changed));
	CHECK(!laneAppend(changed));

	RenderMatrix4 singular;
	singular.values[0] = 0;
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, singular.values));
	CHECK(!AppendMesh(batch, draw, packet));
	CHECK(!laneAppend(packet));
	const unsigned int lane = packet.vertexStride == 32 ? 0 : 1;
	CHECK(batch.Count() == 1 && sink.events.empty() && batch.Metrics().capturedDraws == 1 &&
		batch.Diagnostics().accepted[lane] == 1 && batch.Diagnostics().declarations[lane] == 1);
	for (unsigned int i = 1; i < RENDER_RIGID_INSTANCE_MAX; ++i)
	{
		RenderMatrix4 world;
		world.values[12] = static_cast<float>(i);
		CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
		CHECK(i % 2 ? laneAppend(packet) : AppendMesh(batch, draw, packet));
	}
	CHECK(batch.Diagnostics().laneWorlds == RENDER_RIGID_INSTANCE_MAX / 2);
	CHECK(!laneAppend(packet));
	CHECK(!AppendMesh(batch, draw, packet));
	CHECK(batch.Count() == RENDER_RIGID_INSTANCE_MAX && sink.events.empty());
	CHECK(batch.Metrics().capturedDraws == RENDER_RIGID_INSTANCE_MAX &&
		batch.Diagnostics().accepted[lane] == RENDER_RIGID_INSTANCE_MAX &&
		batch.Diagnostics().declarations[lane] == RENDER_RIGID_INSTANCE_MAX);
	// A clean backend decline still replays each owned world once, in order.
	sink.instanceResult = RENDER_RESULT_UNSUPPORTED;
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.instanceCalls == 1 && sink.events.size() == RENDER_RIGID_INSTANCE_MAX);
	for (unsigned int i = 0; i < sink.events.size(); ++i)
		CHECK(!sink.events[i].instanced && sink.events[i].worlds[0] == static_cast<float>(i));
	CHECK(!AppendMesh(batch, draw, packet));
	ResetTrackedLegacyState();
}

#if defined(_M_X64) || defined(__x86_64__)
void MeshLaneProofs()
{
	struct Lights
	{
		struct RGB { float X, Y, Z; };
		RGB ambient{0.375f, 0.5f, 0.125f}, diffuse{1.f, -0.f, 0.75f}, direction{-0.f, 1.f, 0.5f};
		RGB center{10.f, 12.f, 5.f};
		bool point = false;
		int count = 2;
		int Get_Light_Count() const { return count; }
		RGB Get_Equivalent_Ambient() const { return ambient; }
		RGB Get_Light_Direction(int) const { return direction; }
		RGB Get_Light_Diffuse(int) const { return diffuse; }
		bool isPointLight(int index) const { return point && !index; }
		RGB getPointCenter(int) const { return center; }
		RGB getPointAmbient(int) const { return ambient; }
		RGB getPointDiffuse(int) const { return diffuse; }
		float getPointIrad(int) const { return 2.f; }
		float getPointOrad(int) const { return 8.f; }
	} lights;
	static thread_local MeshLaneLights lane;
	MeshLightEnvironment input;
	auto publish = [&] { return lane.Publish(*input.Capture(&lights)); };
	auto seal = [] {
		LegacyShadowSnapshot lease;
		CHECK(lease.TryAcquire());
	};
	const unsigned saved = _mm_getcsr();
	_mm_setcsr((saved | _MM_MASK_MASK) & ~_MM_ROUND_MASK);
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	CHECK(publish() == MeshLaneLights::Published);
	CHECK(publish() == MeshLaneLights::Reused);
	seal();
	CHECK(publish() == MeshLaneLights::Published);
	CHECK(publish() == MeshLaneLights::Reused);
	// A material update must still surface in the next sealed snapshot.
	// Reusing the unchanged lights cannot consume its dirty bit or base.
	LegacyShadowSnapshot::DrawProof before{};
	{
		LegacyShadowSnapshot lease;
		const auto *state = lease.TryAcquire();
		if (state) before = LegacyShadowSnapshot::Proof(*state);
		CHECK(before.nonWorld && before.base);
	}
	LegacyMaterialState material;
	material.diffuse.x = 0.75f;
	TrackLegacyMaterial(material);
	bool valid = false;
	const auto expected = CaptureTrackedLegacyLogicalState(valid);
	CHECK(valid && publish() == MeshLaneLights::Reused && publish() == MeshLaneLights::Reused);
	{
		LegacyShadowSnapshot lease;
		const auto *state = lease.TryAcquire();
		CHECK(state && !memcmp(state, &expected, sizeof(expected)) &&
			LegacyShadowSnapshot::Proof(*state).nonWorld != before.nonWorld &&
			LegacyShadowSnapshot::Proof(*state).base == before.base);
	}
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	TrackLegacyCullState(true, true);
	CHECK(publish() == MeshLaneLights::Reused);
	// Even byte-identical setter writes revoke an old revision.
	TrackLegacyGlobalAmbient(expected.constants.globalAmbient);
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	CHECK(TrackLegacyLight(0, expected.constants.lights[0]));
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	TrackLegacyFog(expected.constants.fog);
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	TrackValidatedLegacyLightEnvironment(expected.constants.globalAmbient, expected.constants.lights);
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	// A second converter writes the same inputs while dirty. The first
	// converter cannot carry its witness through that publication.
	static thread_local MeshLaneLights other;
	CHECK(other.Publish(input) == MeshLaneLights::Published);
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	{
		LegacyBillboardSnapshot held;
		CHECK(held.TryAcquire(RenderMatrix4()));
		CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Published);
	}
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
#if !defined(_M_ARM64EC)
	{
		LegacyMeshSnapshot held;
		CHECK(held.TryAcquire());
		CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Published);
	}
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
#endif
	MarkLegacyStatePublicationFailure();
	CHECK(publish() == MeshLaneLights::Published);
	ResetLegacyStatePublicationFailure();
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	// Quantization can collapse distinct ambient inputs into the same byte.
	// Exact source bits and FP controls must still select the scalar path.
	lights.ambient.X = 0.0f;
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	lights.ambient.X = -0.0f;
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	const unsigned subnormal = 1;
	memcpy(&lights.ambient.X, &subnormal, sizeof(subnormal));
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Published);
	lights.ambient.X = 0.375f;
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	_MM_SET_ROUNDING_MODE(_MM_ROUND_DOWN);
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	_MM_SET_ROUNDING_MODE(_MM_ROUND_NEAREST);
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	seal();
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	RenderMatrix4 moved;
	moved.values[12] = -137.25f;
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, moved.values));
	CHECK(publish() == MeshLaneLights::Reused);
	LegacyLogicalState state;
	CHECK(GetTrackedLegacyLogicalState(&state) && state.constants.world.values[12] == -137.25f);
	// Active direction changes include the sign of zero, even at the same
	// mesh address. A disabled-slot edit also revokes the non-world proof.
	const float zero = 0.0f;
	CHECK(!memcmp(&state.constants.lights[0].direction.x, &zero, sizeof(float)));
	lights.direction.X = 0.0f;
	CHECK(publish() == MeshLaneLights::Published);
	CHECK(GetTrackedLegacyLogicalState(&state) &&
		memcmp(&state.constants.lights[0].direction.x, &zero, sizeof(float)));
	seal();
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	LegacyLightState edited;
	edited.phi = 1.5f;
	CHECK(TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, edited));
	CHECK(publish() == MeshLaneLights::Published && GetTrackedLegacyLogicalState(&state) &&
		state.constants.lights[LEGACY_LIGHT_COUNT - 1].phi == 0.0f);
	seal();
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	{
		LegacyShadowSnapshot held;
		const auto *previous = held.TryAcquire();
		CHECK(previous && publish() == MeshLaneLights::Published);
		lights.diffuse.Z = 0.125f;
		CHECK(publish() == MeshLaneLights::Published &&
			previous && previous->constants.lights[0].diffuse.z == 0.75f);
	}
	seal();
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	_MM_SET_ROUNDING_MODE(_MM_ROUND_UP);
	CHECK(publish() == MeshLaneLights::Published);
	lights.ambient.Z = std::numeric_limits<float>::quiet_NaN();
	CHECK(publish() == MeshLaneLights::Published);
	seal();
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Published);
	lights.ambient.Z = 0.125f;
	lights.point = true;
	CHECK(publish() == MeshLaneLights::Published);
	lights.center.X = -8.25f;
	CHECK(publish() == MeshLaneLights::Published && GetTrackedLegacyLogicalState(&state) &&
		state.constants.lights[0].position.x == -8.25f && state.constants.lights[0].range == 8.f);
	lights.point = false;
	lights.count = 1;
	CHECK(publish() == MeshLaneLights::Published && GetTrackedLegacyLogicalState(&state) &&
		state.constants.lights[0].type == RENDER_LIGHT_DIRECTIONAL &&
		state.constants.lights[0].position.x == 0.0f && !state.constants.lights[1].enabled);
	lights.count = 5;
	CHECK(publish() == MeshLaneLights::Declined);
	lights.count = 1;
	seal();
	CHECK(publish() == MeshLaneLights::Published && publish() == MeshLaneLights::Reused);
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	seal();
	CHECK(publish() == MeshLaneLights::Published && GetTrackedLegacyLogicalState(&state) &&
		state.constants.lights[0].enabled);
	_mm_setcsr(saved);
	ResetTrackedLegacyState();
}
#endif

void RigidStateStream()
{
	// Check the bytes actually emitted, including the first and last fields
	// outside the changing block and the proof advertised to the packet writer.
	struct ExactSink : RecordingSink
	{
		LegacyLogicalState expected;
		LegacyShadowSnapshot::DrawProof proof{};
		bool resetOnEmit = false;

		RenderResult Ordinary(const LegacyLogicalState &state, const NativeDrawPacket &packet) override
		{
			CHECK(!memcmp(&expected, &state, sizeof(state)));
			const auto actual = LegacyShadowSnapshot::Proof(state);
			CHECK(actual.base == proof.base && actual.nonWorld == proof.nonWorld);
			if (resetOnEmit)
			{
				resetOnEmit = false;
				ResetTrackedLegacyState();
				SeedTrackedLegacyPipelineState();
			}
			return RecordingSink::Ordinary(state, packet);
		}
	} sink;
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	GameRigidDrawBatch batch;
	unsigned int draws = 0;
	const auto submit = [&](bool newBase) {
		RenderMatrix4 world;
		world.values[12] = static_cast<float>(++draws);
		CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
		LegacyShadowSnapshot lease;
		const auto *state = lease.TryAcquire();
		CHECK(state);
		if (!state) return;
		const auto proof = LegacyShadowSnapshot::Proof(*state);
		CHECK(proof.base && (proof.base != sink.proof.base) == newBase);
		CHECK(Capture(batch, sink, Packet(1), *state) == GAME_RIGID_PENDING_OWNED);
		CHECK(batch.Count() == 1 && sink.ordinaryCalls + 1 == draws);
		memcpy(&sink.expected, state, sizeof(*state));
		sink.proof = proof;
	};
	submit(true);
	LegacyMaterialState material;
	material.diffuse.x = 0.75f;
	TrackLegacyMaterial(material);
	submit(false);
	LegacyLightState light;
	light.phi = 0.125f;
	CHECK(TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, light));
	submit(false);
	LegacyFogConstants fog;
	fog.density = 0.5f;
	TrackLegacyFog(fog);
	submit(false);
	TrackLegacyGlobalAmbient(RenderFloat4(0.625f, 0, 0, 1));
	submit(false);
	TrackLegacyCullState(false, false);
	submit(true);
	const float values[4] = { 1, 2, 3, 4 };
	CHECK(TrackLegacyClipPlane(0, values));
	submit(true);
	CHECK(TrackLegacyPixelShaderConstants(LEGACY_PIXEL_CONSTANT_COUNT - 1, values, 1));
	submit(true);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	submit(false); // world alone changed after a barrier
	// Publication during the outgoing callback cannot alter the incoming
	// leased values. The next admission must see the replacement state.
	sink.resetOnEmit = true;
	TrackLegacyGlobalAmbient(RenderFloat4(0.875f, 0, 0, 1));
	submit(false);
	submit(true);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.ordinaryCalls == draws && !sink.instanceCalls);

	// Publishing an equivalent value changes its revision but must preserve
	// grouping. A subsequent direct append uses the new revision.
	submit(false);
	TrackLegacyGlobalAmbient(sink.expected.constants.globalAmbient);
	{
		LegacyShadowSnapshot lease;
		const auto *state = lease.TryAcquire();
		CHECK(state && LegacyShadowSnapshot::NonWorldIdentity(*state) != sink.proof.nonWorld);
		if (state) CHECK(Capture(batch, sink, Packet(1), *state) == GAME_RIGID_PENDING_OWNED);
	}
	GameRenderCommand draw = {};
	draw.type = GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES;
	draw.value1 = 1; draw.value3 = 3;
	CHECK(AppendMesh(batch, draw, Packet(1)));
	CHECK(batch.Count() == 3 && batch.Flush(sink) == RENDER_RESULT_OK && sink.instanceCalls == 1);
	ResetTrackedLegacyState();
}

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
void OwnerStreamState()
{
	ResetTrackedLegacyState();
	CHECK(!TryTrackTextureCoordinate(0, 1, true, false, false));
	CHECK(!TryTrackTextureTransformMode(0, 3, true));
	LegacyVertexMaterialState material;
	material.textureStageResetMask = 3;
	material.material.diffuse.z = -0.0f;
	material.material.emissive.y = .25f;
	material.material.specularPower = 5.0f;
	material.lightingEnable = true;
	CHECK(TryTrackOrdinaryMaterial(material));
	CHECK(TryTrackTextureCoordinate(1, 7, false, false, true));
	CHECK(TryTrackTextureTransformMode(1, 3, true));
	bool valid = false;
	const auto streamed = CaptureTrackedLegacyLogicalState(valid);
	CHECK(valid);
	// Restore the same pipeline without replacing unrelated constants or
	// their padding. The ordinary publication must reproduce every byte.
	SeedTrackedLegacyPipelineState();
	TrackValidatedLegacyVertexMaterial(material);
	LegacyTextureStageState stage;
	CHECK(GetTrackedLegacyTextureStageIfValid(1, &stage));
	stage.textureCoordinateIndex = 7;
	stage.cameraSpaceReflectionVector = true;
	CHECK(TrackLegacyTextureStage(1, stage));
	stage.textureTransformEnable = stage.projectedCoordinates = true;
	stage.textureTransformCount = 3;
	CHECK(TrackLegacyTextureStage(1, stage));
	const auto expected = CaptureTrackedLegacyLogicalState(valid);
	CHECK(valid && !memcmp(&streamed, &expected, sizeof(expected)));

	LegacyShadowSnapshot::DrawProof previous{};
	{
		LegacyShadowSnapshot lease;
		const auto *held = lease.TryAcquire();
		CHECK(held);
		if (held) previous = LegacyShadowSnapshot::Proof(*held);
	}
	CHECK(!TryTrackTextureTransformMode(0, 1, true));
	CHECK(!TryTrackTextureTransformMode(0, 5, false));
	CHECK(!TryTrackTextureCoordinate(0, 8, false, false, false));
	CHECK(!TryTrackTextureCoordinate(8, 0, false, false, false));
	auto invalid = material;
	invalid.textureCoordinateIndex[7] = 0x80000000U;
	CHECK(!TryTrackOrdinaryMaterial(invalid));
	invalid = material;
	invalid.textureStageResetMask = 256;
	CHECK(!TryTrackOrdinaryMaterial(invalid));
	for (unsigned bits : { 1U, 0x7f800000U, 0x7f800001U, 0xffc00000U })
	{
		invalid = material;
		memcpy(&invalid.material.specular.w, &bits, sizeof(bits));
		const unsigned csr = _mm_getcsr();
		CHECK(!TryTrackOrdinaryMaterial(invalid) && _mm_getcsr() == csr);
		invalid = material;
		memcpy(&invalid.material.specularPower, &bits, sizeof(bits));
		CHECK(!TryTrackOrdinaryMaterial(invalid) && _mm_getcsr() == csr);
	}
	{
		LegacyShadowSnapshot lease;
		const auto *held = lease.TryAcquire();
		CHECK(held && !memcmp(held, &expected, sizeof(expected)) &&
			LegacyShadowSnapshot::Proof(*held).nonWorld == previous.nonWorld);
	}
	ResetTrackedLegacyState();
}

void OrdinaryMeshSnapshots()
{
	ResetTrackedLegacyState();
	CHECK(!LegacyMeshSnapshot().TryAcquire());
	SeedTrackedLegacyPipelineState();
	auto check = [](bool full) {
		LegacyMeshSnapshot mesh;
		const auto *state = mesh.TryAcquire();
		bool valid = false;
		const auto expected = CaptureTrackedLegacyLogicalState(valid);
		CHECK(valid && state && mesh.FullCopy() == full && !memcmp(state, &expected, sizeof(expected)));
		if (!state) return;
		const auto proof = LegacyShadowSnapshot::Proof(*state);
		CHECK(!proof.nonWorld && !proof.base && !LegacyShadowSnapshot::NonWorldIdentity(*state));
		CHECK(!LegacyBillboardSnapshot::Identity(*state));
	};
	check(true);
	RenderMatrix4 moved;
	moved.values[12] = -15.0f;
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, moved.values));
	CHECK(TrackLegacyTexturePresence(1, true));
	TrackLegacyCullState(true, true);
	LegacyLightState light;
	light.phi = -0.0f;
	CHECK(TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, light));
	LegacyMaterialState material;
	material.diffuse.y = .375f;
	TrackLegacyMaterial(material);
	LegacyFogConstants fog;
	fog.density = .875f;
	TrackLegacyFog(fog);
	TrackLegacyGlobalAmbient(RenderFloat4(.25f, 0, 0, 1));
	check(false);
	// Recheck both widths of the partial copy against a complete capture.
	// The rigid snapshot can consume dirtiness ahead of the ordinary mesh.
	material.specularPower = 7.0f;
	TrackLegacyMaterial(material);
	check(false);
	auto seal = [] {
		LegacyShadowSnapshot lease;
		CHECK(lease.TryAcquire());
	};
	light.phi = 1.5f;
	CHECK(TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, light));
	seal();
	check(false);
	fog.density = .125f;
	TrackLegacyFog(fog);
	seal();
	check(false);
	TrackLegacyGlobalAmbient(RenderFloat4(.25f, -0.0f, 0, 1));
	seal();
	check(false);
	check(false);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, moved.values));
	check(true);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_PROJECTION, moved.values));
	check(true);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_TEXTURE0, moved.values));
	check(!MapperStreamEnabled());
	const float data[] = {1, 2, 3, 4};
	CHECK(TrackLegacyVertexShaderConstants(LEGACY_VERTEX_CONSTANT_COUNT - 1, data, 1));
	check(true);
	CHECK(TrackLegacyPixelShaderConstants(LEGACY_PIXEL_CONSTANT_COUNT - 1, data, 1));
	check(true);
	CHECK(TrackLegacyClipPlane(0, data));
	check(true);
	{
		LegacyMeshSnapshot outer;
		const auto *held = outer.TryAcquire();
		bool valid = false;
		const auto before = CaptureTrackedLegacyLogicalState(valid);
		ResetTrackedLegacyState();
		SeedTrackedLegacyPipelineState();
		CHECK(!LegacyMeshSnapshot().TryAcquire());
		LegacyShadowSnapshot nested;
		CHECK(nested.TryAcquire()); // An ordinary lease must not block the original rigid path.
		CHECK(held && valid && !memcmp(held, &before, sizeof(before)));
	}
	check(true);
	{
		LegacyShadowSnapshot rigid;
		CHECK(rigid.TryAcquire() && !LegacyMeshSnapshot().TryAcquire());
	}
	MarkLegacyStatePublicationFailure();
	CHECK(!LegacyMeshSnapshot().TryAcquire());
	ResetLegacyStatePublicationFailure();
	check(false);
	ResetTrackedLegacyState();
}

void MapperTextureSnapshots(bool enabled)
{
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	using Access = LegacyMeshSnapshotTestAccess;
	unsigned long long base = 0;
	unsigned long long constants = 0;
	auto check = [&](unsigned int mask, bool forceFull = false) {
		LegacyMeshSnapshot mesh;
		const auto *held = mesh.TryAcquire();
		bool valid = false;
		const auto expected = CaptureTrackedLegacyLogicalState(valid);
		CHECK(valid && held && !memcmp(held, &expected, sizeof(expected)));
		CHECK(mesh.FullCopy() == (forceFull || (!enabled && mask)));
		CHECK(mesh.PatchedTextureStages() == (enabled && !forceFull ? mask : 0));
		if (!held) return;
		const auto current = Access::Base(*held);
		CHECK(current && !Access::Base(expected));
		CHECK((mask || forceFull) ? current > base : current == base);
		base = current;
		const auto invariant = Access::Constants(*held);
		CHECK(invariant && !Access::Constants(expected));
		CHECK((mesh.FullCopy() || (mask & ~3U)) ? invariant > constants : invariant == constants);
		constants = invariant;
	};
	check(0, true);
	RenderMatrix4 matrix;
	matrix.values[7] = -0.0f;
	for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
	{
		const auto slot = static_cast<LegacyTransformSlot>(LEGACY_TRANSFORM_TEXTURE0 + stage);
		matrix.values[12] = float(stage + 1);
		CHECK(TrackLegacyTransform(slot, matrix.values));
		check(1U << stage);
		// Identical writes still constitute a new packet authority.
		CHECK(TrackLegacyTransform(slot, matrix.values));
		check(1U << stage);
		check(0);
	}
	{
		LegacyMeshSnapshot outer;
		const auto *held = outer.TryAcquire();
		bool valid = false;
		const auto expected = CaptureTrackedLegacyLogicalState(valid);
		for (unsigned int stage = 0; stage < LEGACY_TEXTURE_STAGE_COUNT; ++stage)
		{
			matrix.values[12] = -float(stage + 1);
			CHECK(TrackLegacyTransform(static_cast<LegacyTransformSlot>(LEGACY_TRANSFORM_TEXTURE0 + stage),
				matrix.values));
		}
		matrix.values[7] = 0.0f;
		CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_TEXTURE0, matrix.values));
		CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, matrix.values));
		TrackLegacyGlobalAmbient(RenderFloat4(.3f, .5f, -0.0f, 1));
		CHECK(!LegacyMeshSnapshot().TryAcquire());
		CHECK(valid && held && !memcmp(held, &expected, sizeof(expected)) && Access::Base(*held) == base);
		CHECK(held && Access::Constants(*held) == constants);
	}
	{
		LegacyShadowSnapshot rigid;
		CHECK(rigid.TryAcquire() && !LegacyMeshSnapshot().TryAcquire());
	}
	MarkLegacyStatePublicationFailure();
	CHECK(!LegacyMeshSnapshot().TryAcquire());
	ResetLegacyStatePublicationFailure();
	check(255);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, matrix.values));
	check(0);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_TEXTURE0, matrix.values));
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_PROJECTION, matrix.values));
	check(1, true);
	check(0);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_TEXTURE0, matrix.values));
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	check(0, true);
	check(0);
	ResetTrackedLegacyState();
}
#endif

void BillboardAndShadowRevisions()
{
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	RenderMatrix4 camera, identity;
	auto billboard = [&]() -> uint64_t {
		LegacyBillboardSnapshot lease;
		const auto *state = lease.TryAcquire(camera);
		if (!state) return 0;
		bool valid = false;
		auto expected = CaptureTrackedLegacyLogicalState(valid);
		expected.constants.view = identity;
		CHECK(valid && RigidInstancingSharedStateEqual(*state, expected));
		CHECK(rigid_instancing_detail::Equal(state->constants.world, identity));
		return LegacyBillboardSnapshot::Identity(*state);
	};
	auto shadow = [&]() {
		LegacyShadowSnapshot lease;
		const auto *state = lease.TryAcquire();
		CHECK(state && rigid_instancing_detail::Equal(state->constants.view, camera));
		return state ? LegacyShadowSnapshot::Proof(*state) : LegacyShadowSnapshot::DrawProof{};
	};
	const auto first = billboard();
	const auto initial = shadow();
	CHECK(first && initial.base && initial.nonWorld);
	RenderMatrix4 moved;
	moved.values[12] = 15;
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, moved.values));
	CHECK(!billboard()); // Stale camera.
	camera = moved;
	CHECK(billboard() == first);
	const auto view = shadow();
	CHECK(view.base != initial.base && view.nonWorld != initial.nonWorld);

	LegacyMaterialState material;
	TrackLegacyMaterial(material);
	CHECK(billboard() == first);
	const auto republished = shadow();
	CHECK(republished.base == view.base && republished.nonWorld != view.nonWorld);
	material.diffuse.y = .375f;
	TrackLegacyMaterial(material);
	const auto tinted = billboard();
	CHECK(tinted && tinted != first);
	TrackLegacyMaterial(LegacyMaterialState());
	CHECK(billboard() == first);
	{
		LegacyBillboardSnapshot outer;
		const auto *held = outer.TryAcquire(camera);
		TrackLegacyMaterial(material);
		CHECK(!billboard() && held && LegacyBillboardSnapshot::Identity(*held) == first &&
			held->constants.material.diffuse.y != material.diffuse.y);
	}
	CHECK(billboard() == tinted);
	LegacyLightState light;
	light.phi = -0.0f;
	CHECK(TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, light));
	const auto changed = billboard();
	CHECK(changed && changed != tinted);
	CHECK(TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, light) && billboard() == changed);
	LegacyFogConstants fog;
	fog.density = .875f;
	TrackLegacyFog(fog);
	const auto fogged = billboard();
	CHECK(fogged && fogged != changed);
	TrackLegacyFog(fog);
	CHECK(billboard() == fogged);
	TrackLegacyGlobalAmbient(RenderFloat4(.25f, 0, 0, 1));
	const auto ambient = billboard();
	CHECK(ambient && ambient != fogged);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_PROJECTION, identity.values) && billboard() == ambient);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_PROJECTION, moved.values));
	const auto projected = billboard();
	CHECK(projected && projected != ambient);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_TEXTURE0, moved.values));
	const auto mapped = billboard();
	CHECK(mapped && mapped != projected);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_TEXTURE0, moved.values) && billboard() == mapped);
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, moved.values) && !billboard());
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, identity.values) && billboard() == mapped);
	MarkLegacyStatePublicationFailure();
	CHECK(!billboard());
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	camera = identity;
	CHECK(billboard() != first);
	ResetTrackedLegacyState();
}

void LeasedRigidState()
{
	GameRigidDrawBatch batch;
	batch.MeasureBoundaries(true);
	RecordingSink sink;
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	LegacyLightState lights[LEGACY_LIGHT_COUNT];
	const RenderFloat4 ambient(0.25f, 0, 0, 1);
	TrackValidatedLegacyLightEnvironment(ambient, lights);
	uint64_t identity = 0, base = 0;
	{
		LegacyShadowSnapshot lease;
		const LegacyLogicalState *state = lease.TryAcquire();
		CHECK(state != 0);
		if (!state) return;
		identity = LegacyShadowSnapshot::NonWorldIdentity(*state);
		base = LegacyShadowSnapshot::Proof(*state).base;
		CHECK(identity != 0 && base != 0);
		// Copy even the padding for a guaranteed byte-identical publication.
		memcpy(lights, state->constants.lights, sizeof(lights));
		CHECK(Capture(batch, sink, Packet(1), *state) == GAME_RIGID_PENDING_OWNED);
	}
	RenderMatrix4 world;
	world.values[12] = 3;
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
	TrackValidatedLegacyLightEnvironment(ambient, lights);
	{
		LegacyShadowSnapshot lease;
		const LegacyLogicalState *state = lease.TryAcquire();
		CHECK(state != 0);
		if (!state) return;
		CHECK(LegacyShadowSnapshot::NonWorldIdentity(*state) == identity);
		CHECK(Capture(batch, sink, Packet(1), *state) == GAME_RIGID_PENDING_OWNED);
		CHECK(batch.Count() == 2 && sink.events.empty());
		// Same leased state, geometry and category, different packet.
		CHECK(Capture(batch, sink, Packet(2), *state) == GAME_RIGID_PENDING_OWNED);
		CHECK(batch.Count() == 1 && sink.events.size() == 1);
		if (!sink.events.empty())
			CHECK(sink.events[0].count == 2 && sink.events[0].worlds[0] == 0 &&
				sink.events[0].worlds[1] == 3);
	}
	// A bit change in an unused slot must break the run too.
	const unsigned int negativeZero = 0x80000000U;
	memcpy(&lights[LEGACY_LIGHT_COUNT - 1].ambient.x, &negativeZero, sizeof(float));
	TrackValidatedLegacyLightEnvironment(ambient, lights);
	GameRenderCommand draw = {};
	draw.type = GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES;
	draw.value1 = 1;
	draw.value3 = 3;
	CHECK(!AppendMesh(batch, draw, Packet(2)));
	CHECK(batch.Count() == 1 && sink.events.size() == 1);
	{
		LegacyShadowSnapshot lease;
		const LegacyLogicalState *state = lease.TryAcquire();
		CHECK(state != 0);
		if (!state) return;
		CHECK(LegacyShadowSnapshot::NonWorldIdentity(*state) != identity);
		CHECK(Capture(batch, sink, Packet(2), *state) == GAME_RIGID_PENDING_OWNED);
		CHECK(batch.Count() == 1 && sink.ordinaryCalls == 1);
		CHECK(sink.ordinaryProof.nonWorld == identity && sink.ordinaryProof.base == base);
		identity = LegacyShadowSnapshot::NonWorldIdentity(*state);
	}
	TrackValidatedLegacyLightEnvironment(RenderFloat4(0.75f, 0, 0, 1), lights);
	{
		LegacyShadowSnapshot lease;
		const LegacyLogicalState *state = lease.TryAcquire();
		CHECK(state != 0);
		if (!state) return;
		CHECK(Capture(batch, sink, Packet(2), *state) == GAME_RIGID_PENDING_OWNED);
		CHECK(batch.Count() == 1 && sink.ordinaryCalls == 2);
		CHECK(sink.ordinaryProof.nonWorld == identity && sink.ordinaryProof.base == base);
		identity = LegacyShadowSnapshot::NonWorldIdentity(*state);
	}
	ResetTrackedLegacyState();
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.events.size() == 4 && sink.events.back().ambient == 0.75f);
	if (const auto *stats = batch.Adjacency())
	{
		using Detail = GameRigidDrawBatch::AdjacencyStats;
		CHECK(stats->totals[Detail::SameNonWorldProof].groups == 1);
		CHECK(stats->totals[Detail::SameBaseProof].groups == 3);
		CHECK(stats->totals[Detail::CompatibleBaseProof].groups == 2);
		CHECK(stats->totals[Detail::OtherDisabled].groups == 1);
	}
	else CHECK(false);
	CHECK(sink.ordinaryProof.nonWorld == identity && sink.ordinaryProof.base == base);
	const LegacyLogicalState unleased = State(49);
	CHECK(Capture(batch, sink, Packet(2), unleased) == GAME_RIGID_PENDING_OWNED);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(!sink.ordinaryProof.nonWorld && !sink.ordinaryProof.base);
}
#endif

void CapacityAndBarrier()
{
	GameRigidDrawBatch batch;
	RecordingSink sink;
	for (unsigned int i = 0; i < 33; ++i)
		CHECK(Capture(batch, sink, Packet(1), State(static_cast<float>(i))) == GAME_RIGID_PENDING_OWNED);
	CHECK(sink.events.size() == 1 && sink.events[0].count == 32 && batch.Count() == 1);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.events.size() == 2);
	CHECK(sink.events[1].worlds[0] == 32);
	// Target/resource/pass mutation is permitted only after this flush returns.
	const unsigned int prior = static_cast<unsigned int>(sink.events.size());
	CHECK(Capture(batch, sink, Packet(2), State(40)) == GAME_RIGID_PENDING_OWNED);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.events.size() == prior + 1);
	CHECK(Capture(batch, sink, Packet(2), State(41), 2) == GAME_RIGID_PENDING_OWNED);
	CHECK(Capture(batch, sink, Packet(2), State(42), 3) == GAME_RIGID_PENDING_OWNED);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.events.size() == prior + 3);
}

void FallbackAndAcceptedFailure()
{
	GameRigidDrawBatch batch;
	RecordingSink sink;
	sink.instanceResult = RENDER_RESULT_UNSUPPORTED;
	Capture(batch, sink, Packet(1), State(10));
	Capture(batch, sink, Packet(1), State(20));
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.instanceCalls == 1 && sink.ordinaryCalls == 2 && sink.events.size() == 2);
	CHECK(sink.events[0].worlds[0] == 10 && sink.events[1].worlds[0] == 20);
	CHECK(batch.Metrics().unsupportedFallbacks == 1 && batch.Metrics().ordinaryFallbackDraws == 2);
	sink.instanceResult = RENDER_RESULT_FAILED;
	Capture(batch, sink, Packet(1), State(30));
	Capture(batch, sink, Packet(1), State(40));
	CHECK(Capture(batch, sink, Packet(2), State(50)) == GAME_RIGID_FAILED);
	CHECK(batch.Count() == 0 && sink.instanceCalls == 2 && sink.ordinaryCalls == 2);
	CHECK(batch.Flush(sink) == RENDER_RESULT_FAILED && sink.instanceCalls == 2);
	CHECK(Capture(batch, sink, Packet(3), State(60)) == GAME_RIGID_FAILED);
}

void RejectionAndIdentityBoundaries()
{
	GameRigidDrawBatch batch;
	RecordingSink sink;
	Capture(batch, sink, Packet(1), State(1));
	LegacyLogicalState alpha = State(2);
	alpha.pipeline.alphaTestEnable = true;
	CHECK(Capture(batch, sink, Packet(1), alpha) == GAME_RIGID_ORDINARY_REQUIRED);
	CHECK(sink.ordinaryCalls == 1 && sink.events[0].worlds[0] == 1);
	// Current rejected draw belongs to the original caller exactly once.
	CHECK(sink.Ordinary(alpha, Packet(1)) == RENDER_RESULT_OK);
	NativeDrawPacket skinned = Packet(1);
	skinned.vertexLayout.elements[0].semantic = RENDER_VERTEX_SEMANTIC_BLEND_WEIGHT;
	CHECK(Capture(batch, sink, skinned, State(3)) == GAME_RIGID_ORDINARY_REQUIRED);
	CHECK(Capture(batch, sink, Packet(1), State(4), 1, 1, 1, false) == GAME_RIGID_ORDINARY_REQUIRED);
	LegacyLogicalState singular = State(5);
	singular.constants.world.values[0] = 0;
	CHECK(Capture(batch, sink, Packet(1), singular) == GAME_RIGID_ORDINARY_REQUIRED);
	Capture(batch, sink, Packet(1), State(6), 1, 1, 1);
	Capture(batch, sink, Packet(1), State(7), 1, 2, 1);
	Capture(batch, sink, Packet(1), State(8), 1, 2, 2);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.instanceCalls == 0);
}

class ReentrantSink : public RecordingSink
{
public:
	explicit ReentrantSink(GameRigidDrawBatch &batch) : m_batch(batch) {}
	virtual RenderResult Instanced(const LegacyLogicalState &state,
		const NativeDrawPacket &packet, const RenderMatrix4 *worlds, unsigned int count)
	{
#ifdef _WIN64
		// ClearPrefix has run, but the outer emission is still active.
		CHECK(!m_batch.TryFlushEmptyPrefix());
#endif
		CHECK(Capture(m_batch, *this, Packet(99), State(99)) == GAME_RIGID_FAILED);
		// The failed reentry cannot replace the prefix currently being emitted.
		CHECK(worlds[0].values[12] == 10 && worlds[1].values[12] == 20);
		return RecordingSink::Instanced(state, packet, worlds, count);
	}
private:
	GameRigidDrawBatch &m_batch;
};

void ReentrantCaptureDoesNotOverwrite()
{
	GameRigidDrawBatch batch;
	ReentrantSink sink(batch);
#ifdef _WIN64
	CHECK(batch.TryFlushEmptyPrefix() && batch.Count() == 0);
#endif
	Capture(batch, sink, Packet(1), State(10));
	Capture(batch, sink, Packet(1), State(20));
#ifdef _WIN64
	CHECK(!batch.TryFlushEmptyPrefix() && batch.Count() == 2);
#endif
	CHECK(batch.Flush(sink) == RENDER_RESULT_FAILED);
#ifdef _WIN64
	CHECK(!batch.TryFlushEmptyPrefix() && batch.Failure() == RENDER_RESULT_FAILED);
#endif
	CHECK(batch.Count() == 0 && sink.ordinaryCalls == 0 && sink.instanceCalls == 1);
	CHECK(batch.Metrics().capturedDraws == 2);
	CHECK(batch.Flush(sink) == RENDER_RESULT_FAILED && sink.instanceCalls == 1);
}

class RangeSink : public RecordingSink
{
public:
	bool supported = true;
	mutable unsigned int probes = 0;
	unsigned int rangeCalls = 0, failOrdinary = 0;
	RenderResult rangeResult = RENDER_RESULT_OK;
	bool throwProbe = false, throwRange = false;
	GameRigidDrawBatch *reenter = 0;
	GameRigidDrawBatch *reenterProbe = 0;
	NativeDrawPacket first;
	std::vector<RenderRigidRange> ranges;
	std::vector<NativeDrawPacket> ordinary;
#ifdef _WIN64
	LegacyShadowSnapshot::DrawProof firstProof{};
#endif

	virtual bool SupportsRigidRanges() const
	{
		++probes;
		if (throwProbe) throw 1;
		if (reenterProbe)
		{
			RecordingSink nested;
			CHECK(Capture(*reenterProbe, nested, Packet(99), State(99)) == GAME_RIGID_FAILED);
		}
		return supported;
	}
	virtual RenderResult Ranges(const LegacyLogicalState &state, const NativeDrawPacket &packet,
		const RenderMatrix4 *worlds, const RenderRigidRange *input, unsigned int count)
	{
		++rangeCalls;
		CHECK(supported && count >= 2 && count <= RENDER_RIGID_INSTANCE_MAX);
		CHECK(!memcmp(&state.constants.world, worlds, sizeof(RenderMatrix4)));
		if (reenter) CHECK(Capture(*reenter, *this, Packet(99), State(99)) == GAME_RIGID_FAILED);
		if (throwRange) throw 1;
		first = packet;
		ranges.assign(input, input + count);
		if (rangeResult == RENDER_RESULT_OK) Record(state, packet, worlds, count, true);
		return rangeResult;
	}
	virtual RenderResult Ordinary(const LegacyLogicalState &state, const NativeDrawPacket &packet)
	{
		ordinary.push_back(packet);
		const RenderResult result = RecordingSink::Ordinary(state, packet);
#ifdef _WIN64
		if (ordinaryCalls == 1) firstProof = ordinaryProof;
#endif
		return ordinaryCalls == failOrdinary ? RENDER_RESULT_FAILED : result;
	}
};

NativeDrawPacket SecondRange(NativeDrawPacket p)
{
	p.vertexCount = 4;
	p.startVertex = 5;
	p.minimumVertexIndex = 7;
	p.indexCount = 6;
	p.startIndex = 11;
	p.baseVertex = -2;
	return p;
}

void CheckRange(const RenderRigidRange &r, const NativeDrawPacket &p)
{
	CHECK(r.vertexCount == p.vertexCount && r.startVertex == p.startVertex &&
		r.minimumVertexIndex == p.minimumVertexIndex && r.indexCount == p.indexCount &&
		r.startIndex == p.startIndex && r.baseVertex == p.baseVertex);
}

void OrderedRanges(const NativeDrawPacket &a)
{
	GameRigidDrawBatch batch;
	RangeSink sink;
	batch.MeasureBoundaries(true);
	const NativeDrawPacket b = SecondRange(a);
	CHECK(!RigidInstancingPacketEqual(a, b));
	Capture(batch, sink, a, State(1));
	Capture(batch, sink, a, State(2));
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.instanceCalls == 1 && !sink.probes && !sink.rangeCalls);

	// Backfill the homogeneous prefix, then alternate through capacity.
	for (unsigned int i = 0; i <= RENDER_RIGID_INSTANCE_MAX; ++i)
	{
		const bool useB = i >= 2 && !(i & 1);
		CHECK(Capture(batch, sink, useB ? b : a, State(static_cast<float>(i)),
			1, useB ? 2 : 1) == GAME_RIGID_PENDING_OWNED);
	}
	CHECK(batch.Count() == 1 && sink.rangeCalls == 1 && !sink.ordinaryCalls);
	CHECK(RigidInstancingPacketEqual(sink.first, a));
	CHECK(sink.ranges.size() == RENDER_RIGID_INSTANCE_MAX && sink.events.size() == 2);
	for (unsigned int i = 0; i < sink.ranges.size(); ++i)
	{
		CheckRange(sink.ranges[i], i >= 2 && !(i & 1) ? b : a);
		CHECK(sink.events.back().worlds[i] == static_cast<float>(i));
	}
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.ordinary.size() == 1);
	CHECK(sink.ordinary.size() == 1 && RigidInstancingPacketEqual(sink.ordinary[0], b));
	CHECK(batch.Metrics().instancedBatches == 2 &&
		batch.Metrics().instancedInstances == 2 + RENDER_RIGID_INSTANCE_MAX);
	CHECK(batch.Boundaries().rangeBatches == 1 &&
		batch.Boundaries().rangeDraws == RENDER_RIGID_INSTANCE_MAX && !batch.Boundaries().rangeFallbacks);
	batch.MeasureBoundaries(false);
	// Either a changed range or a changed geometry alone selects the range path.
	Capture(batch, sink, a, State(1));
	Capture(batch, sink, b, State(2));
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.rangeCalls == 2);
	Capture(batch, sink, a, State(1));
	Capture(batch, sink, a, State(2), 1, 2);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.rangeCalls == 3);
	CHECK(batch.Boundaries().rangeBatches == 1);
}

void OrderedRangeFallback(bool loseCapability)
{
	GameRigidDrawBatch batch;
	RangeSink sink;
	batch.MeasureBoundaries(true);
	sink.rangeResult = RENDER_RESULT_UNSUPPORTED;
	const NativeDrawPacket a = Packet(1), b = SecondRange(a);
	NativeDrawPacket source = b;
	Capture(batch, sink, a, State(10));
	Capture(batch, sink, source, State(20), 1, 2);
	source = Packet(99);
	Capture(batch, sink, a, State(30));
	sink.supported = !loseCapability;
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && !sink.instanceCalls);
	CHECK(sink.rangeCalls == (loseCapability ? 0U : 1U));
	CHECK(sink.ordinary.size() == 3 && sink.events.size() == 3);
	for (unsigned int i = 0; i < sink.ordinary.size(); ++i)
	{
		CHECK(RigidInstancingPacketEqual(sink.ordinary[i], i == 1 ? b : a));
		CHECK(sink.events[i].worlds[0] == 10.f * (i + 1));
	}
	CHECK(batch.Metrics().unsupportedFallbacks == 1 && batch.Metrics().ordinaryFallbackDraws == 3);
	CHECK(batch.Boundaries().rangeFallbacks == 1 && !batch.Boundaries().rangeBatches);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.ordinaryCalls == 3);
}

void RangeBoundaries()
{
	const NativeDrawPacket a = Packet(1), b = SecondRange(a);
	auto split = [](const NativeDrawPacket &first, const NativeDrawPacket &next,
		const LegacyLogicalState &state, uint64_t epoch, uint64_t category)
	{
		GameRigidDrawBatch batch;
		RangeSink sink;
		CHECK(Capture(batch, sink, first, State(1)) == GAME_RIGID_PENDING_OWNED);
		CHECK(Capture(batch, sink, next, state, epoch, 2, category) == GAME_RIGID_PENDING_OWNED);
		CHECK(batch.Count() == 1 && sink.ordinaryCalls == 1);
		CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.ordinaryCalls == 2);
		CHECK(!sink.rangeCalls && !sink.instanceCalls);
	};
	const LegacyLogicalState s = State(2);
	split(a, b, s, 2, 1);
	split(a, b, s, 1, 2);
	LegacyLogicalState changed = s;
	changed.constants.material.diffuse.x = 0.5f;
	split(a, b, changed, 1, 1);
	changed = s;
	changed.constants.lights[LEGACY_LIGHT_COUNT - 1].ambient.x = 0.5f;
	split(a, b, changed, 1, 1);
	changed = s; changed.pipeline.blend.blendEnable = true;
	GameRigidDrawBatch batch;
	RangeSink sink;
	Capture(batch, sink, a, State(1));
	Capture(batch, sink, b, s);
	CHECK(Capture(batch, sink, a, changed) == GAME_RIGID_ORDINARY_REQUIRED);
	CHECK(!batch.Count() && sink.rangeCalls == 1 && sink.ranges.size() == 2);

	NativeDrawPacket p = b;
	p.vertexBuffer = GpuHandle(1, 2); split(a, p, s, 1, 1);
	p = b; p.indexBuffer = GpuHandle(100, 2); split(a, p, s, 1, 1);
	p = b; p.textures[LEGACY_TEXTURE_STAGE_COUNT - 1] = GpuHandle(3, 1); split(a, p, s, 1, 1);
	p = b; ++p.vertexOffset; split(a, p, s, 1, 1);
	p = b; p.indexOffset = 2; split(a, p, s, 1, 1);
	p = b; ++p.texturePresenceMask; split(a, p, s, 1, 1);
	p = b; ++p.vertexLayout.elements[RenderVertexLayout::MAX_ELEMENT_COUNT - 1].byteOffset;
	split(a, p, s, 1, 1);
	split(a, SecondRange(Packet32(1)), s, 1, 1);

	// Both packets can be individually eligible for ordinary instancing,
	// yet neither may introduce invalid shape into a range group.
	p = a; p.indexFormat = RENDER_FORMAT_R32_UINT; split(p, SecondRange(p), s, 1, 1);
	p = a; p.indexOffset = 1; split(p, SecondRange(p), s, 1, 1);
	p = b; ++p.indexCount; split(a, p, s, 1, 1); split(p, a, s, 1, 1);
	p = b; p.startIndex = UINT_MAX - 1; split(a, p, s, 1, 1);
	p = b; p.baseVertex = -8; split(a, p, s, 1, 1);
	p = b; p.minimumVertexIndex = 65533; split(a, p, s, 1, 1);
	p.minimumVertexIndex = 65532; p.baseVertex = -65532;
	Capture(batch, sink, a, State(1));
	Capture(batch, sink, p, s);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.rangeCalls == 2);
	// A disabled sink still receives each homogeneous run as one instance call.
	sink.supported = false;
	Capture(batch, sink, a, State(1));
	Capture(batch, sink, a, State(2));
	Capture(batch, sink, b, State(3), 1, 2);
	Capture(batch, sink, b, State(4), 1, 2);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.instanceCalls == 2);
	CHECK(!sink.ordinaryCalls && sink.rangeCalls == 2);
}

void RangeFailures()
{
	GameRigidDrawBatch batch;
	const NativeDrawPacket a = Packet(1), b = SecondRange(a);
	enum Mode { Failed, Throw, Reenter, FailSecondOrdinary, ProbeException, ProbeReentry };
	for (int mode = Failed; mode <= ProbeReentry; ++mode)
	{
		RangeSink sink;
		const bool probeFailure = mode == ProbeException || mode == ProbeReentry;
		sink.rangeResult = mode == Failed ? RENDER_RESULT_FAILED : RENDER_RESULT_UNSUPPORTED;
		sink.throwProbe = mode == ProbeException;
		sink.throwRange = mode == Throw;
		if (mode == Reenter) sink.reenter = &batch;
		if (mode == ProbeReentry) sink.reenterProbe = &batch;
		if (mode == FailSecondOrdinary) sink.failOrdinary = 2;
		CHECK(Capture(batch, sink, a, State(1)) == GAME_RIGID_PENDING_OWNED);
		CHECK(Capture(batch, sink, b, State(2)) ==
			(probeFailure ? GAME_RIGID_FAILED : GAME_RIGID_PENDING_OWNED));
		if (!probeFailure)
			CHECK(Capture(batch, sink, a, State(3)) == GAME_RIGID_PENDING_OWNED);
		CHECK(batch.Flush(sink) == RENDER_RESULT_FAILED);
		CHECK(!batch.Count() && !batch.Emitting());
		CHECK(Capture(batch, sink, a, State(4)) == GAME_RIGID_FAILED);
		CHECK(batch.Flush(sink) == RENDER_RESULT_FAILED);
		CHECK(sink.rangeCalls == (probeFailure ? 0U : 1U));
		CHECK(!sink.instanceCalls && sink.ordinaryCalls == (mode == FailSecondOrdinary ? 2U : 0U));
		batch.Abandon();
	}
	RangeSink sink;
	Capture(batch, sink, a, State(1));
	Capture(batch, sink, b, State(2));
	batch.Abandon();
	Capture(batch, sink, a, State(3));
	Capture(batch, sink, a, State(4));
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.instanceCalls == 1 && !sink.rangeCalls);
}

#ifdef _WIN64
void FastMixedMesh(NativeDrawPacket first, bool fallback)
{
	GameRigidDrawBatch batch;
	RangeSink sink;
	if (fallback) sink.rangeResult = RENDER_RESULT_UNSUPPORTED;
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	{
		LegacyShadowSnapshot lease;
		const LegacyLogicalState *state = lease.TryAcquire();
		CHECK(state != nullptr);
		if (!state) return;
		first.texturePresenceMask = state->texturePresenceMask;
		CHECK(Capture(batch, sink, first, *state) == GAME_RIGID_PENDING_OWNED);
	}
	GameRenderCommand draw = {};
	draw.type = GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES;
	draw.value1 = 1;
	draw.value3 = 3;
	RenderMatrix4 world;
	world.values[12] = 1;
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
	CHECK(AppendMesh(batch, draw, first, 1, 1, 1, &sink));
	CHECK(batch.Count() == 2 && !sink.probes);

	// A changed geometry, range or both can promote this homogeneous
	// prefix. Invalid bindings and ranges must miss before the probe.
	NativeDrawPacket second = first;
	second.startIndex = draw.value0 = 11;
	second.indexCount = 6; draw.value1 = 2;
	second.startVertex = second.minimumVertexIndex = draw.value2 = 7;
	second.vertexCount = draw.value3 = 4;
	second.baseVertex = 5; draw.value4 = 5;
	CHECK(!AppendMesh(batch, draw, first, 1, 0, 1, &sink));
	CHECK(!AppendMesh(batch, draw, first, 2, 2, 1, &sink));
	CHECK(!AppendMesh(batch, draw, first, 1, 2, 2, &sink));
	NativeDrawPacket changed = first;
	changed.indexBuffer = GpuHandle(first.indexBuffer.index(), 2);
	CHECK(!AppendMesh(batch, draw, changed, 1, 2, 1, &sink));
	changed = first; changed.textures[LEGACY_TEXTURE_STAGE_COUNT - 1] = GpuHandle(7, 2);
	CHECK(!AppendMesh(batch, draw, changed, 1, 2, 1, &sink));
	for (unsigned int bad = 0; bad < 7; ++bad)
	{
		auto invalid = draw;
		if (bad == 0) invalid.value0 = UINT_MAX;
		if (bad == 1) invalid.value1 = UINT_MAX;
		if (bad == 2) invalid.value1 = 0;
		if (bad == 3) invalid.value2 = 65535;
		if (bad == 4) invalid.value3 = 0;
		if (bad == 5) invalid.value4 = UINT_MAX;
		if (bad == 6) invalid.type = GAME_RENDER_COMMAND_DRAW_STRIP;
		CHECK(!AppendMesh(batch, invalid, first, 1, 2, 1, &sink));
	}
	CHECK(!sink.probes && batch.Count() == 2);
	world.values[12] = 2;
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
	CHECK(AppendMesh(batch, draw, first, 1, fallback ? 1 : 2, 1, &sink));
	CHECK(sink.probes == 1 && batch.Count() == 3);
	CHECK(!AppendMesh(batch, draw, changed, 1, 2, 1, &sink));
	for (unsigned int i = 3; i < RENDER_RIGID_INSTANCE_MAX; ++i)
	{
		world.values[12] = static_cast<float>(i);
		CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
		const auto &p = i % 2 ? first : second;
		draw.value0 = p.startIndex;
		draw.value1 = p.indexCount / 3;
		draw.value2 = p.minimumVertexIndex;
		draw.value3 = p.vertexCount;
		draw.value4 = static_cast<unsigned int>(p.baseVertex);
		CHECK(AppendMesh(batch, draw, first, 1, i + 1, 1, &sink));
	}
	CHECK(!AppendMesh(batch, draw, first, 1, 44, 1, &sink));
	CHECK(sink.probes == 1 && batch.Metrics().capturedDraws == RENDER_RIGID_INSTANCE_MAX);
	const unsigned int lane = first.vertexStride == 32 ? 0 : 1;
	CHECK(batch.Diagnostics().accepted[lane] == RENDER_RIGID_INSTANCE_MAX &&
		batch.Diagnostics().declarations[lane] == RENDER_RIGID_INSTANCE_MAX);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && !batch.Count());
	CHECK(sink.probes == 2 && sink.rangeCalls == 1 && !sink.instanceCalls);
	CHECK(sink.ranges.size() == RENDER_RIGID_INSTANCE_MAX);
	CHECK(sink.events.size() == (fallback ? RENDER_RIGID_INSTANCE_MAX : 1));
	CHECK(sink.ordinary.size() == (fallback ? RENDER_RIGID_INSTANCE_MAX : 0));
	for (unsigned int i = 0; i < sink.ranges.size(); ++i)
	{
		const auto &expected = i >= 2 && !(i % 2) ? second : first;
		CheckRange(sink.ranges[i], expected);
		if (fallback && i < sink.ordinary.size())
			CHECK(RigidInstancingPacketEqual(sink.ordinary[i], expected));
		if (sink.events.size() > (fallback ? i : 0))
			CHECK(sink.events[fallback ? i : 0].worlds[fallback ? 0 : i] == static_cast<float>(i));
	}
	ResetTrackedLegacyState();
}

void FastMeshPromotionFailures()
{
	for (unsigned int mode = 0; mode < 4; ++mode)
	{
		ResetTrackedLegacyState();
		SeedTrackedLegacyPipelineState();
		GameRigidDrawBatch batch;
		RangeSink sink;
		sink.supported = mode != 0;
		sink.throwProbe = mode == 1;
		if (mode == 2) sink.reenterProbe = &batch;
		NativeDrawPacket packet = Packet(1);
		GameRenderCommand draw = {};
		draw.type = GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES;
		draw.value1 = 1; draw.value3 = 3;
		{
			LegacyShadowSnapshot lease;
			const LegacyLogicalState *state = lease.TryAcquire();
			CHECK(state != nullptr);
			if (!state) return;
			packet.texturePresenceMask = state->texturePresenceMask;
			CHECK(Capture(batch, sink, packet, *state) == GAME_RIGID_PENDING_OWNED);
			CHECK(!AppendMesh(batch, draw, packet, 1, 2, 1, &sink));
			CHECK(!sink.probes);
		}
		if (mode == 3)
		{
			LegacyLightState lights[LEGACY_LIGHT_COUNT];
			TrackValidatedLegacyLightEnvironment(RenderFloat4(0.375f, 0, 0, 1), lights);
		}
		// A new geometry alone would otherwise promote the identical range.
		CHECK(!AppendMesh(batch, draw, packet, 1, 2, 1, &sink));
		CHECK(sink.probes == (mode == 3 ? 0U : 1U) && !batch.Emitting());
		CHECK(batch.Metrics().capturedDraws == 1 && !sink.rangeCalls && !sink.ordinaryCalls);
		if (mode == 1 || mode == 2)
		{
			CHECK(!batch.Count() && batch.Flush(sink) == RENDER_RESULT_FAILED);
			CHECK(!sink.ordinaryCalls);
		}
		else
		{
			CHECK(batch.Count() == 1 && batch.Flush(sink) == RENDER_RESULT_OK);
			CHECK(sink.ordinaryCalls == 1);
		}
	}
	ResetTrackedLegacyState();
}

void RigidLightingAdjacency()
{
	using Detail = GameRigidDrawBatch::AdjacencyStats;
	GameRigidDrawBatch batch;
	RangeSink sink;
	CHECK(!batch.Adjacency());
	batch.MeasureBoundaries(true);
	CHECK(batch.Adjacency());
	if (!batch.Adjacency()) return;
	const auto &t = batch.Adjacency()->totals;
	NativeDrawPacket a = Packet(1), b = SecondRange(a), c = a, d = a;
	// b ends at 7 - 2 + 4 = 9, index 11 + 6 = 17. Comparing to the first
	// range instead of the last would incorrectly infer two extra gaps.
	c.minimumVertexIndex = 9;
	c.startIndex = 17;
	d.minimumVertexIndex = 13;
	d.startIndex = 21;
	LegacyLogicalState s = State(1);
	auto &lights = s.constants.lights;
	lights[0].enabled = true;
	lights[0].type = RENDER_LIGHT_POINT;
	const auto add = [&](const NativeDrawPacket &packet) {
		s.constants.world.values[12] += 1;
		CHECK(Capture(batch, sink, packet, s) == GAME_RIGID_PENDING_OWNED);
	};
	add(a);
	add(b);
	lights[0].position.y = 1;
	lights[0].attenuation1 = 0.25f;
	add(c);
	CHECK(batch.Adjacency()->Read(Detail::Projected).draws == 2);
	CHECK(batch.Adjacency()->Read(Detail::Projected).groups == 1);
	lights[0].position.y = lights[0].attenuation1 = 0;
	add(c);
	lights[1].enabled = true;
	add(c);
	const unsigned int negativeZero = 0x80000000U;
	memcpy(&lights[3].ambient.x, &negativeZero, sizeof(float));
	add(c);
	lights[1].specular.x = 0.5f;
	add(c);
	s.constants.globalAmbient.x += 1;
	add(d);
	s.constants.fog.enabled = true;
	add(d);
	s.constants.clipPlanes[0].x = 1;
	add(d);
	s.texturePresenceMask ^= 1;
	add(d);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(sink.probes == 2 && sink.rangeCalls == 1 && sink.ordinaryCalls == 9);
	CHECK(batch.Boundaries().reasons[GameRigidDrawBatch::BoundaryStats::Other] == 7);
	CHECK(!t[Detail::OtherIdentical].groups);
	for (unsigned int i = Detail::OtherTextureMask; i <= Detail::OtherRemainingLight; ++i)
		CHECK(t[i].singletons == 1);
	CHECK(t[Detail::Actual].groups == 10 && t[Detail::Actual].draws == 11);
	CHECK(t[Detail::Projected].groups == 4 && t[Detail::Projected].draws == 11);
	CHECK(t[Detail::LightingChange].groups == 6 && t[Detail::LightingChange].draws == 7);
	CHECK(t[Detail::LightingPoint].groups == 2 && t[Detail::LightingMask].groups == 1);
	CHECK(t[Detail::LightingPosition].groups == 2 && t[Detail::LightingAttenuation].groups == 2);
	CHECK(t[Detail::LightingDisabled].groups == 1 && t[Detail::LightingReturn].groups == 1);
	CHECK(t[Detail::LightingMixedPrefix].groups == 1 && t[Detail::LightingSameRange].groups == 4);
	CHECK(t[Detail::Contiguous].groups == 1 && t[Detail::Contiguous].draws == 2);
	CHECK(t[Detail::IndexGap].groups == 1 && t[Detail::VertexGap].groups == 1);
	batch.MeasureBoundaries(false);
	CHECK(!batch.Adjacency());
}

void RigidAdjacencyLimits()
{
	using Detail = GameRigidDrawBatch::AdjacencyStats;
	GameRigidDrawBatch batch;
	RangeSink sink;
	batch.MeasureBoundaries(true);
	CHECK(batch.Adjacency());
	if (!batch.Adjacency()) return;
	const auto &t = batch.Adjacency()->totals;
	NativeDrawPacket p = Packet(1);
	for (unsigned int i = 0; i < 33; ++i)
		CHECK(Capture(batch, sink, p, State(static_cast<float>(i))) == GAME_RIGID_PENDING_OWNED);
	CHECK(t[Detail::CompatibleSameState].groups == 1 && t[Detail::EqualNonWorld].groups == 1);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(t[Detail::Projected].groups == 2 && t[Detail::Projected].singletons == 1);
	LegacyLogicalState s = State(1);
	for (unsigned int i = 0; i < 33; ++i)
	{
		s.constants.globalAmbient.x += 1;
		Capture(batch, sink, p, s);
	}
	Capture(batch, sink, p, s, 2);
	Capture(batch, sink, p, s, 2, 1, 2);
	p.vertexBuffer = GpuHandle(1, 2);
	Capture(batch, sink, p, s, 2, 1, 2);
	CHECK(Capture(batch, sink, p, s, 2, 0, 2) == GAME_RIGID_ORDINARY_REQUIRED);
	CHECK(t[Detail::LightingChange].groups == 32);
	CHECK(t[Detail::Projected].groups == 7 && t[Detail::Projected].draws == 69);
	CHECK(t[Detail::Actual].draws == 69 && !sink.probes);
	Capture(batch, sink, p, State(2));
	Capture(batch, sink, p, s);
	batch.Abandon();
	Capture(batch, sink, p, State(3));
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK);
	CHECK(t[Detail::Projected].groups == 9 && t[Detail::Projected].draws == 71);
}

class LitSink : public RangeSink
{
public:
	bool lighting = true;
	mutable unsigned int litProbes = 0;
	unsigned int litCalls = 0;
	GameRigidDrawBatch *cancel = nullptr;
	std::vector<LegacyLogicalState> output;
	std::vector<RenderRigidLightRun> changes;
	bool SupportsLitRigidRanges() const override
	{
		++litProbes;
		if (throwProbe) throw 1;
		if (reenterProbe)
		{
			RecordingSink nested;
			CHECK(Capture(*reenterProbe, nested, Packet(1), State(1)) == GAME_RIGID_FAILED);
		}
		return lighting;
	}
	RenderResult LitRanges(const LegacyLogicalState &state, const NativeDrawPacket &packet,
		const RenderMatrix4 *worlds, const RenderRigidRange *input, unsigned int count,
		const RenderRigidLightRun *runs, unsigned int runCount) override
	{
		++litCalls;
		CHECK(lighting && ValidRigidLightRuns(runs, runCount, count));
		CHECK(rigid_instancing_detail::Equal(state.constants.world, worlds[0]));
		CheckRange(input[0], packet);
		if (cancel) cancel->Abandon();
		if (reenter) CHECK(Capture(*reenter, *this, Packet(1), State(1)) == GAME_RIGID_FAILED);
		if (throwRange) throw 1;
		ranges.assign(input, input + count);
		changes.assign(runs, runs + runCount);
		if (rangeResult != RENDER_RESULT_OK) return rangeResult;
		LegacyLogicalState current = state;
		unsigned int next = 0;
		for (unsigned int i = 0; i < count; ++i)
		{
			if (next < runCount && runs[next].first == i)
			{
				current.constants.globalAmbient = runs[next].globalAmbient;
				for (unsigned int j = 0; j < LEGACY_LIGHT_COUNT; ++j)
					current.constants.lights[j] = runs[next].lights[j];
				++next;
			}
			current.constants.world = worlds[i];
			output.push_back(current);
		}
		return RENDER_RESULT_OK;
	}
	RenderResult Ordinary(const LegacyLogicalState &state, const NativeDrawPacket &packet) override
	{
		output.push_back(state);
		return RangeSink::Ordinary(state, packet);
	}
};

struct LitSource
{
	LitSource() { ResetTrackedLegacyState(); SeedTrackedLegacyPipelineState(); }
	~LitSource() { ResetTrackedLegacyState(); }
	void Publish(float x, unsigned int value)
	{
		RenderMatrix4 world;
		world.values[12] = x;
		CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
		LegacyLightState lights[LEGACY_LIGHT_COUNT];
		lights[0].enabled = true;
		if (value == 1)
		{
			lights[1].enabled = true;
			lights[1].type = RENDER_LIGHT_POINT;
			lights[1].position.y = 3.f;
			lights[1].range = 100.f;
			lights[1].attenuation2 = 0.125f;
		}
		if (value == 2)
		{
			const unsigned int negativeZero = 0x80000000U;
			memcpy(&lights[3].specular.x, &negativeZero, sizeof(float));
		}
		TrackValidatedLegacyLightEnvironment(RenderFloat4(value == 1 ? 0.5f : 0.25f, 0, 0, 1), lights);
	}
	GameRigidCaptureResult Add(GameRigidDrawBatch &batch, LitSink &sink, const NativeDrawPacket &p,
		uint64_t epoch = 1, uint64_t geometry = 1, uint64_t category = 1)
	{
		LegacyShadowSnapshot lease;
		const auto *state = lease.TryAcquire();
		CHECK(state && LegacyShadowSnapshot::Proof(*state).base);
		return state ? Capture(batch, sink, p, *state, epoch, geometry, category) : GAME_RIGID_FAILED;
	}
};

void CompactMeshParity(NativeDrawPacket first, bool replay, bool meshLane = false)
{
	LitSource source;
	GameRigidDrawBatch ordinary, joined;
	LitSink expected, actual;
	if (replay) expected.rangeResult = actual.rangeResult = RENDER_RESULT_UNSUPPORTED;
	NativeDrawPacket second = first;
	second.vertexCount = 4;
	second.startVertex = second.minimumVertexIndex = 7;
	second.startIndex = 11;
	second.indexCount = 6;
	second.baseVertex = 5;
	const GameRigidDrawBatch::MeshBindings bindings = {
		first.vertexBuffer, first.indexBuffer, first.textures, first.vertexStride,
		first.vertexOffset, first.indexOffset, first.indexFormat, first.vertexFormat, first.vertexLayout };
	for (unsigned int i = 0; i < RENDER_RIGID_INSTANCE_MAX; ++i)
	{
		const auto &packet = i % 2 ? second : first;
		if (meshLane && i && !(i % 2))
		{
			// Keep the previous light run alive, but move to a different
			// world, geometry and range. The next draw changes lights again.
			RenderMatrix4 moved;
			moved.values[12] = static_cast<float>(i + 1);
			CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, moved.values));
		}
		else source.Publish(static_cast<float>(i + 1), i % 3);
		CHECK(source.Add(ordinary, expected, packet, 1, i + 1) == GAME_RIGID_PENDING_OWNED);
		// Use the full handler for the initial draw and the first lighting
		// promotion. Later appends must not borrow or probe a sink.
		if (i < 2)
		{
			CHECK(source.Add(joined, actual, packet, 1, i + 1) == GAME_RIGID_PENDING_OWNED);
			continue;
		}
		const GameRigidDrawBatch::MeshTriangles draw = {static_cast<unsigned int>(packet.baseVertex),
			packet.startIndex, packet.indexCount / 3, packet.minimumVertexIndex, packet.vertexCount};
		if (i == 2)
		{
			auto stale = bindings;
			stale.vertexBuffer = GpuHandle(first.vertexBuffer.index(), 2);
			CHECK(!joined.TryAppendMeshTriangles(draw, stale, 1, i + 1, 1));
			CHECK(!joined.TryAppendMeshTriangles(draw, bindings, 2, i + 1, 1));
			CHECK(!joined.TryAppendMeshTriangles({0, 0, UINT_MAX, 0, 3}, bindings, 1, i + 1, 1));
			CHECK(!joined.TryAppendMeshTriangles({UINT_MAX, 0, 1, 0, 3}, bindings, 1, i + 1, 1));
			CHECK(!joined.TryAppendMeshTriangles({0, 0, 1, 65535, 2}, bindings, 1, i + 1, 1));
			CHECK(joined.Count() == i);
		}
		CHECK(joined.TryAppendMeshTriangles(draw, bindings, 1, i + 1, 1, nullptr, meshLane));
	}
	CHECK(joined.Diagnostics().laneWorlds == (meshLane ? RENDER_RIGID_INSTANCE_MAX / 2 - 1 : 0));
	CHECK(!joined.TryAppendMeshTriangles({0, 0, 1, 0, 3}, bindings, 1, 1, 1));
	source.Publish(99, 0);
	CHECK(ordinary.Flush(expected) == RENDER_RESULT_OK && joined.Flush(actual) == RENDER_RESULT_OK);
	CHECK(expected.output.size() == RENDER_RIGID_INSTANCE_MAX && actual.output.size() == expected.output.size());
	CHECK(expected.ranges.size() == RENDER_RIGID_INSTANCE_MAX && actual.ranges.size() == expected.ranges.size());
	CHECK(expected.litCalls == 1 && actual.litCalls == 1 && actual.litProbes == expected.litProbes);
	CHECK(actual.ordinaryCalls == (replay ? RENDER_RIGID_INSTANCE_MAX : 0));
	for (size_t i = 0; i < expected.output.size() && i < actual.output.size(); ++i)
	{
		CHECK(RigidInstancingSharedStateEqual(expected.output[i], actual.output[i]));
		CHECK(rigid_instancing_detail::Equal(expected.output[i].constants.world, actual.output[i].constants.world));
	}
	for (size_t i = 0; i < actual.ranges.size(); ++i)
		CheckRange(actual.ranges[i], i % 2 ? second : first);
	for (size_t i = 0; i < actual.ordinary.size(); ++i)
		CHECK(RigidInstancingPacketEqual(actual.ordinary[i], i % 2 ? second : first));
}

void OrderedLitRanges(bool mixed, bool unsupported, bool loseCapability)
{
	GameRigidDrawBatch batch;
	batch.MeasureBoundaries(true);
	LitSource source;
	LitSink sink;
	if (unsupported) sink.rangeResult = RENDER_RESULT_UNSUPPORTED;
	const NativeDrawPacket a = mixed ? Packet32(1) : Packet(1), b = mixed ? SecondRange(a) : a;
	const unsigned int sequence[] = {0, 0, 1, 1, 0, 2};
	LegacyLogicalState expected[6];
	GameRenderCommand draw = {};
	draw.type = GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES;
	draw.value1 = 1;
	draw.value3 = 3;
	for (unsigned int i = 0; i < 6; ++i)
	{
		source.Publish(static_cast<float>(i + 1), sequence[i]);
		CHECK(GetTrackedLegacyLogicalState(&expected[i]));
		if (i == 2) CHECK(!AppendMesh(batch, draw, a)); // No capability yet.
		if (i == 3 || (mixed && i == 4))
			CHECK(AppendMesh(batch, draw, a));
		else
			CHECK(source.Add(batch, sink, i == 1 ? b : a, 1, mixed && i == 1 ? 2 : 1) == GAME_RIGID_PENDING_OWNED);
	}
	CHECK(batch.Count() == 6 && !sink.litCalls && !sink.ordinaryCalls && sink.litProbes == 1);
	// Force reuse of the live shadow object before emission.
	source.Publish(99, 1);
	{ LegacyShadowSnapshot lease; CHECK(lease.TryAcquire()); }
	sink.lighting = !loseCapability;
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && batch.Flush(sink) == RENDER_RESULT_OK);
	const bool replay = unsupported || loseCapability;
	CHECK(sink.litProbes == 2 && sink.litCalls == (loseCapability ? 0U : 1U));
	CHECK(!sink.instanceCalls && !sink.rangeCalls && sink.ordinaryCalls == (replay ? 6U : 0U));
	CHECK(batch.Metrics().ordinaryFallbackDraws == (replay ? 6U : 0U));
	if (!loseCapability)
		CHECK(sink.changes.size() == 3 && sink.changes[0].first == 2 &&
			sink.changes[1].first == 4 && sink.changes[2].first == 5);
	CHECK(sink.output.size() == 6);
	for (unsigned int i = 0; i < sink.output.size() && i < 6; ++i)
	{
		CHECK(RigidInstancingSharedStateEqual(sink.output[i], expected[i]));
		CHECK(rigid_instancing_detail::Equal(sink.output[i].constants.world, expected[i].constants.world));
		const auto &packet = i == 1 ? b : a;
		if (replay) CHECK(i < sink.ordinary.size() && RigidInstancingPacketEqual(packet, sink.ordinary[i]));
		else if (i < sink.ranges.size()) CheckRange(sink.ranges[i], packet);
	}
	if (replay) CHECK(sink.firstProof.base && !sink.ordinaryProof.base);
	const auto *detail = batch.Adjacency();
	CHECK(detail && detail->lit.draws == (replay ? 0U : 6U) && detail->lightChanges == (replay ? 0U : 3U));
	CHECK(detail && detail->litFallbacks.groups == (replay ? 1U : 0U) && !detail->litFailures.groups);
}

void LitRangeGates()
{
	enum Gate { Unsupported, NoProof, NewBase, NewMaterial, NewFog, Epoch, Category,
		Generation, Offset, Format, Remainder, InvalidRange, LastGate };
	for (int gate = Unsupported; gate < LastGate; ++gate)
	{
		GameRigidDrawBatch batch;
		LitSource source;
		LitSink sink;
		NativeDrawPacket p = Packet(1);
		if (gate == Format) p.indexFormat = RENDER_FORMAT_R32_UINT;
		if (gate == Remainder) ++p.indexCount;
		if (gate == Unsupported) sink.lighting = false;
		source.Publish(1, 0);
		CHECK(source.Add(batch, sink, p) == GAME_RIGID_PENDING_OWNED);
		if (gate == NewBase) SeedTrackedLegacyPipelineState(); // Same values, fresh base.
		if (gate == NewMaterial)
		{
			LegacyMaterialState material;
			material.specularPower = 99.f;
			TrackLegacyMaterial(material);
		}
		if (gate == NewFog)
		{
			LegacyFogConstants fog;
			fog.enabled = true;
			TrackLegacyFog(fog);
		}
		if (gate == Generation) p.vertexBuffer = GpuHandle(1, 2);
		if (gate == Offset) ++p.vertexOffset;
		if (gate == InvalidRange) p.minimumVertexIndex = 65535;
		source.Publish(2, 1);
		if (gate == NoProof)
		{
			LegacyLogicalState copy;
			CHECK(GetTrackedLegacyLogicalState(&copy));
			CHECK(Capture(batch, sink, p, copy) == GAME_RIGID_PENDING_OWNED);
		}
		else CHECK(source.Add(batch, sink, p, gate == Epoch ? 2 : 1, 1, gate == Category ? 2 : 1)
			== GAME_RIGID_PENDING_OWNED);
		CHECK(batch.Count() == 1 && batch.Flush(sink) == RENDER_RESULT_OK);
		CHECK(sink.ordinaryCalls == 2 && !sink.litCalls && sink.litProbes == (gate == Unsupported ? 1U : 0U));
	}
}

void LitRangeCapacity()
{
	GameRigidDrawBatch batch;
	LitSource source;
	LitSink sink;
	const auto p = Packet(1);
	for (unsigned int i = 0; i < 65; ++i)
	{
		source.Publish(static_cast<float>(i), i & 1);
		CHECK(source.Add(batch, sink, p) == GAME_RIGID_PENDING_OWNED);
	}
	CHECK(batch.Count() == 1 && sink.litCalls == 2 && sink.changes.size() == 31);
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.output.size() == 65);
	for (unsigned int i = 0; i < sink.output.size(); ++i)
	{
		CHECK(sink.output[i].constants.world.values[12] == static_cast<float>(i));
		CHECK(sink.output[i].constants.lights[1].enabled == ((i & 1) != 0));
	}
}

void LitRangeInvalidation()
{
	GameRigidDrawBatch batch;
	LitSource source;
	LitSink sink;
	const auto p = Packet(1);
	GameRenderCommand draw = {};
	draw.type = GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES;
	draw.value1 = 1;
	draw.value3 = 3;
	for (unsigned int i = 0; i < 2; ++i)
	{
		source.Publish(static_cast<float>(i + 1), i);
		CHECK(source.Add(batch, sink, p) == GAME_RIGID_PENDING_OWNED);
	}
	LegacyFogConstants fog;
	fog.enabled = true;
	TrackLegacyFog(fog);
	CHECK(!AppendMesh(batch, draw, p) && batch.Count() == 2);
	TrackLegacyFog(LegacyFogConstants());
	SeedTrackedLegacyPipelineState(); // Fresh proof, otherwise equal to draw zero.
	source.Publish(3, 0);
	CHECK(!AppendMesh(batch, draw, p) && batch.Count() == 2);
	CHECK(source.Add(batch, sink, p) == GAME_RIGID_PENDING_OWNED);
	CHECK(sink.litCalls == 1 && sink.output.size() == 2 && batch.Count() == 1);
	source.Publish(4, 1);
	CHECK(source.Add(batch, sink, p) == GAME_RIGID_PENDING_OWNED);
	CHECK(batch.Count() == 2);
	batch.Abandon();
	CHECK(source.Add(batch, sink, p) == GAME_RIGID_PENDING_OWNED);
	CHECK(AppendMesh(batch, draw, p));
	CHECK(batch.Flush(sink) == RENDER_RESULT_OK && sink.litCalls == 1 && sink.instanceCalls == 1);
}

void LitRangeFailures()
{
	enum Mode { Fail, Throw, Reenter, Cancel, ReplayFailure, ProbeThrow, ProbeReenter, EmitProbeThrow };
	GameRigidDrawBatch batch;
	const auto p = Packet(1);
	for (int mode = Fail; mode <= EmitProbeThrow; ++mode)
	{
		LitSource source;
		LitSink sink;
		const bool probe = mode == ProbeThrow || mode == ProbeReenter;
		sink.rangeResult = mode == Fail ? RENDER_RESULT_FAILED : RENDER_RESULT_UNSUPPORTED;
		sink.throwProbe = mode == ProbeThrow;
		sink.throwRange = mode == Throw;
		if (mode == Reenter) sink.reenter = &batch;
		if (mode == Cancel) sink.cancel = &batch;
		if (mode == ProbeReenter) sink.reenterProbe = &batch;
		if (mode == ReplayFailure) sink.failOrdinary = 2;
		source.Publish(1, 0);
		CHECK(source.Add(batch, sink, p) == GAME_RIGID_PENDING_OWNED);
		source.Publish(2, 1);
		CHECK(source.Add(batch, sink, p) == (probe ? GAME_RIGID_FAILED : GAME_RIGID_PENDING_OWNED));
		if (mode == EmitProbeThrow) sink.throwProbe = true;
		CHECK(batch.Flush(sink) == RENDER_RESULT_FAILED && !batch.Count() && !batch.Emitting());
		CHECK(batch.Flush(sink) == RENDER_RESULT_FAILED && source.Add(batch, sink, p) == GAME_RIGID_FAILED);
		CHECK(sink.litCalls == (probe || mode == EmitProbeThrow ? 0U : 1U));
		CHECK(!sink.rangeCalls && !sink.instanceCalls && sink.ordinaryCalls == (mode == ReplayFailure ? 2U : 0U));
		batch.Abandon();
	}
}

void MixedMeshProof()
{
	GameRigidDrawBatch batch;
	RangeSink sink;
	sink.rangeResult = RENDER_RESULT_UNSUPPORTED;
	ResetTrackedLegacyState();
	SeedTrackedLegacyPipelineState();
	NativeDrawPacket a = Packet(1), b = SecondRange(a);
	uint64_t base = 0;
	for (unsigned int i = 0; i < 2; ++i)
	{
		RenderMatrix4 world;
		world.values[12] = static_cast<float>(i + 1);
		CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
		LegacyShadowSnapshot lease;
		const LegacyLogicalState *state = lease.TryAcquire();
		CHECK(state != 0);
		if (!state) return;
		if (!i) base = LegacyShadowSnapshot::Proof(*state).base;
		a.texturePresenceMask = b.texturePresenceMask = state->texturePresenceMask;
		CHECK(Capture(batch, sink, i ? b : a, *state, 1, i + 1) == GAME_RIGID_PENDING_OWNED);
	}
	GameRenderCommand draw = {};
	draw.type = GAME_RENDER_COMMAND_DRAW_MESH_TRIANGLES;
	draw.value1 = 1; draw.value3 = 3;
	RenderMatrix4 world;
	world.values[12] = 3;
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
	// Capture already promoted this batch. The remaining commands can
	// append their ranges without retaining or borrowing a sink.
	CHECK(!AppendMesh(batch, draw, a, 1, 0));
	CHECK(AppendMesh(batch, draw, a, 1, 2));
	world.values[12] = 4;
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
	NativeDrawPacket c = a;
	c.startIndex = draw.value0 = b.startIndex;
	CHECK(AppendMesh(batch, draw, a));
	world.values[12] = 5;
	CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
	draw.value0 = 0;
	CHECK(AppendMesh(batch, draw, a));
	CHECK(sink.probes == 1 && batch.Flush(sink) == RENDER_RESULT_OK && sink.rangeCalls == 1);
	CHECK(base && sink.firstProof.base == base && !sink.ordinaryProof.base);
	CHECK(sink.ordinary.size() == 5 && sink.ranges.size() == 5);
	for (unsigned int i = 0; i < sink.ordinary.size() && i < sink.ranges.size(); ++i)
	{
		const auto &expected = i == 1 ? b : i == 3 ? c : a;
		CheckRange(sink.ranges[i], expected);
		CHECK(RigidInstancingPacketEqual(sink.ordinary[i], expected));
		CHECK(sink.events[i].worlds[0] == static_cast<float>(i + 1));
	}
	ResetTrackedLegacyState();
}
#endif
} // namespace

int main(int argc, char **argv)
{
	if (argc == 3 && !strcmp(argv[1], "--mapper-stream"))
	{
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
		const bool useDefault = !strcmp(argv[2], "default");
		if (useDefault) CHECK(_putenv_s("RTS_MAPPER_STREAM", "") == 0);
		const bool enabled = useDefault || !strcmp(argv[2], "on");
		CHECK(!MapperStreamEnabled());
		if (strcmp(argv[2], "no_title")) rts::performance::SelectZeroHourDefaults();
		CHECK(MapperStreamEnabled() == enabled);
		MapperTextureSnapshots(enabled);
		OrdinaryMeshSnapshots();
		return failures ? 1 : 0;
#else
		return 77;
#endif
	}
	Exact32AdjacentBarrierOrderAndCapacity();
	AdmissionReasonCountsAndSaturation();
	OwnedAdjacentAndSingleton();
	EncounterOrderAndResolvedLight();
	OrderedBoundaryAttribution();
#ifdef _WIN64
	AdjacentMeshBindings(Packet(1));
	AdjacentMeshBindings(Packet32(1));
#if defined(_M_X64) || defined(__x86_64__)
	MeshLaneProofs();
#if !defined(_M_ARM64EC)
	OwnerStreamState();
	OrdinaryMeshSnapshots();
#endif
#endif
	RigidStateStream();
	BillboardAndShadowRevisions();
	LeasedRigidState();
#endif
	CapacityAndBarrier();
	FallbackAndAcceptedFailure();
	RejectionAndIdentityBoundaries();
	ReentrantCaptureDoesNotOverwrite();
	OrderedRanges(Packet(1));
	OrderedRanges(Packet32(1));
	OrderedRangeFallback(false);
	OrderedRangeFallback(true);
	RangeBoundaries();
	RangeFailures();
#ifdef _WIN64
	FastMeshPromotionFailures();
	FastMixedMesh(Packet(1), false);
	FastMixedMesh(Packet32(1), true);
	RigidLightingAdjacency();
	RigidAdjacencyLimits();
	CompactMeshParity(Packet(1), false);
	CompactMeshParity(Packet32(1), true);
	CompactMeshParity(Packet(1), true, true);
	CompactMeshParity(Packet32(1), false, true);
	for (bool mixed : {false, true})
	{
		OrderedLitRanges(mixed, false, false);
		OrderedLitRanges(mixed, true, false);
		OrderedLitRanges(mixed, false, true);
	}
	LitRangeGates();
	LitRangeCapacity();
	LitRangeInvalidation();
	LitRangeFailures();
	MixedMeshProof();
#endif
	if (failures) return 1;
	puts("GameRigidDrawBatch contract passed");
	return 0;
}
