// Reuse the modeled native owner, recording sink and mechanically extracted
// production facade from the neighboring line-group fixture. Its test main is
// renamed; only the particle cases below execute in this target.
#include <cfloat>
#include <typeinfo>
#include <limits>
#define main line_group_fixture_unused_main
#include "../NativeLineGroupSortingTest/NativeLineGroupSortingTest.cpp"
#undef main

typedef LineGroupVertex VertexFormatXYZNDUV2;
static const unsigned int dynamic_fvf_type = GAME_VERTEX_XYZNDUV2;
#define MAX_VB_SIZE 2048
#define MAX_QUAD_IB_SIZE (6 * (MAX_VB_SIZE / 4))
namespace rts { namespace render {
#include "pointgroup-failure.inc"
} }
#include "pointgroup-submit.inc"

// Use the producer's actual admission predicate with modeled title objects.
// The extractor checks that both producer paths require this predicate.
namespace BatchGuardProbe {
namespace rts { namespace render {
static bool active = true, failed = false;
static bool IsNativeGameRendererActive() { return active; }
static bool HasLegacyStatePublicationFailure() { return failed; }
} }
struct MeshBuilderClass { enum { MAX_STAGES = 4 }; };
struct VertexMaterialClass {
    enum { PRELIT_DIFFUSE };
    static inline int mapper = -1, references = 0;
    static VertexMaterialClass *Get_Preset(int) {
        static VertexMaterialClass material;
        ++references;
        return &material;
    }
    bool Peek_Mapper(int stage) const { return stage == mapper; }
    void Release_Ref() { --references; }
};
struct TextureClass {
    bool initialized = true, procedural = false;
    bool Is_Initialized() const { return initialized; }
    bool Is_Procedural() const { return procedural; }
    virtual unsigned int Apply() { return 1; }
    virtual ~TextureClass() = default;
};
struct ChangingTexture : TextureClass {
    unsigned int calls = 0;
    unsigned int Apply() override { return ++calls; }
};
#include "particle-batch-guard.inc"

static void TestAdmission() {
    TextureClass regular;
    ChangingTexture changing;
    TextureClass *texture = &changing;
    // Two visible, ground-aligned emitters with an identical name and shader.
    // Combining them would use the first publication for both.
    const bool combine = canCombineParticleEmitters(texture);
    const unsigned int first = texture->Apply();
    const unsigned int second = combine ? first : texture->Apply();
    CHECK(!combine && first == 1 && second == 2 && changing.calls == 2);
    CHECK(!canCombineParticleEmitters(nullptr));
    regular.initialized = false;
    CHECK(!canCombineParticleEmitters(&regular));
    regular.initialized = true;
    regular.procedural = true;
    CHECK(!canCombineParticleEmitters(&regular));
    regular.procedural = false;
    VertexMaterialClass::mapper = MeshBuilderClass::MAX_STAGES - 1;
    CHECK(!canCombineParticleEmitters(&regular));
    VertexMaterialClass::mapper = -1;
    rts::render::active = false;
    CHECK(!canCombineParticleEmitters(&regular));
    rts::render::active = true;
    rts::render::failed = true;
    CHECK(!canCombineParticleEmitters(&regular));
    rts::render::failed = false;
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
    CHECK(canCombineParticleEmitters(&regular));
#else
    CHECK(!canCombineParticleEmitters(&regular));
#endif
    CHECK(VertexMaterialClass::references == 0);
}
}

struct ParticleCapture {
    NativeDrawPacket packet;
    LegacyLogicalState state;
    std::vector<unsigned char> vertices;
    std::vector<unsigned short> indices;
};
class ParticleOwner : public FixtureOwner {
public:
    std::vector<ParticleCapture> captures;
    RenderResult QueueGameSortedTriangles(const LegacyLogicalState &state,
        const NativeDrawPacket &packet, const void *vertices, size_t vertexBytes,
        const void *indices, size_t indexBytes, const GameBoundingSphere *sphere) override {
        ParticleCapture capture;
        capture.packet = packet; capture.state = state;
        const unsigned char *v = static_cast<const unsigned char *>(vertices);
        const unsigned short *i = static_cast<const unsigned short *>(indices);
        capture.vertices.assign(v, v + vertexBytes);
        capture.indices.assign(i, i + indexBytes / sizeof(*i));
        captures.push_back(capture);
        return FixtureOwner::QueueGameSortedTriangles(state, packet, vertices,
            vertexBytes, indices, indexBytes, sphere);
    }
};

static std::vector<unsigned short> ParticleIndices(unsigned int quads) {
    std::vector<unsigned short> indices;
    for (unsigned int q = 0; q < quads; ++q) {
        const unsigned short b = static_cast<unsigned short>(q * 4);
        const unsigned short quad[] = { b, static_cast<unsigned short>(b+1),
            static_cast<unsigned short>(b+2), static_cast<unsigned short>(b+2),
            static_cast<unsigned short>(b+3), b };
        indices.insert(indices.end(), quad, quad + 6);
    }
    return indices;
}
static std::vector<VertexFormatXYZNDUV2> ParticleVertices(unsigned int quads) {
    std::vector<VertexFormatXYZNDUV2> vertices(quads * 4);
    for (unsigned int p = 0; p < quads; ++p) {
        for (unsigned int c = 0; c < 4; ++c) {
            VertexFormatXYZNDUV2 &v = vertices[p * 4 + c];
            std::memset(&v, 0, sizeof(v));
            v.x = static_cast<float>(p); v.y = static_cast<float>(c);
            v.z = static_cast<float>(p); v.nz = 1.0f;
            v.diffuse = ((1U + p % 254U) << 24) | (p & 0x00ffffffU);
            v.u1 = static_cast<float>(c) * .25f; v.v1 = static_cast<float>(p) * .01f;
        }
    }
    return vertices;
}
static void InitParticleOwner(ParticleOwner &owner) {
    CameraClass camera; Initialize(owner, camera);
    Matrix4x4 identity;
    SetGameTransform(GAME_TRANSFORM_WORLD, identity);
    SetGameTransform(GAME_TRANSFORM_VIEW, identity);
    ShaderClass shader; SetGameShader(shader);
    TextureClass texture; SetGameTexture(0, &texture);
}
static bool SubmitParticle(const void *vertices, unsigned int count,
    const unsigned short *indices, unsigned int initialized = MAX_QUAD_IB_SIZE) {
    return Submit_Native_Sorted_Quads(vertices, count, sizeof(VertexFormatXYZNDUV2),
        dynamic_fvf_type, indices, initialized);
}
static void CheckCapture(const ParticleCapture &c,
    const VertexFormatXYZNDUV2 *vertices, unsigned int count,
    const unsigned short *indices) {
    const size_t indexCount = size_t(count / 4) * 6;
    CHECK(c.packet.vertexCount == count);
    CHECK(c.packet.indexCount == indexCount);
    CHECK(c.packet.vertexStride == sizeof(VertexFormatXYZNDUV2));
    CHECK(c.vertices.size() == size_t(count) * sizeof(*vertices));
    CHECK(c.indices.size() == indexCount);
    if (c.vertices.size() == size_t(count) * sizeof(*vertices))
        CHECK(std::memcmp(c.vertices.data(), vertices, c.vertices.size()) == 0);
    if (c.indices.size() == indexCount)
        CHECK(std::memcmp(c.indices.data(), indices, indexCount * sizeof(*indices)) == 0);
}
static void TestExactUsedRangesAndRefusals() {
    ParticleOwner owner; InitParticleOwner(owner);
    std::vector<VertexFormatXYZNDUV2> vertices = ParticleVertices(513);
    std::vector<unsigned short> indices = ParticleIndices(512);
    const unsigned int counts[] = {4, 2044, 2048};
    for (unsigned int count : counts) {
        CHECK(SubmitParticle(vertices.data(), count, indices.data()));
        CHECK(!owner.captures.empty());
        if (!owner.captures.empty()) CheckCapture(owner.captures.back(), vertices.data(), count, indices.data());
    }
    CHECK(owner.captures.size() == 3); CHECK(owner.queued == 3);
    const unsigned int failuresBefore = owner.failureCount;
    CHECK(!SubmitParticle(0, 4, indices.data()));
    CHECK(!SubmitParticle(vertices.data(), 4, 0));
    CHECK(!SubmitParticle(vertices.data(), 0, indices.data()));
    CHECK(!SubmitParticle(vertices.data(), 3, indices.data()));
    CHECK(!SubmitParticle(vertices.data(), 2052, indices.data()));
    CHECK(!SubmitParticle(vertices.data(), 4, indices.data(), 5));
    CHECK(!SubmitParticle(vertices.data(), 4, indices.data(), MAX_QUAD_IB_SIZE + 1));
    CHECK(!Submit_Native_Sorted_Quads(vertices.data(), 4, 1, dynamic_fvf_type, indices.data(), 6));
    CHECK(!Submit_Native_Sorted_Quads(vertices.data(), 4, sizeof(vertices[0]), 0, indices.data(), 6));
    CHECK(owner.failureCount == failuresBefore + 9);
    CHECK(owner.captures.size() == 3 && owner.queued == 3);
    owner.sorter.Clear();
    owner.queueResult = RENDER_RESULT_OUT_OF_MEMORY;
    CHECK(!SubmitParticle(vertices.data(), 4, indices.data()));
    CHECK(owner.sorter.Empty()); CHECK(scopeDepth == 0);
}
static Triangle ParticleTriangle(const ParticleCapture &c,
    const std::vector<VertexFormatXYZNDUV2> &vertices,
    unsigned int a, unsigned int b, unsigned int d) {
    Triangle result; result.state = c.state; result.texture = c.packet.textures[0];
    const unsigned int index[] = {a, b, d};
    for (unsigned int i : index) {
        const unsigned char *bytes = reinterpret_cast<const unsigned char *>(&vertices[i]);
        result.vertices.insert(result.vertices.end(), bytes, bytes + sizeof(vertices[i]));
    }
    return result;
}
static void TestAlphaTiesSnapshotAndInterleaving() {
    ParticleOwner owner; InitParticleOwner(owner);
    std::vector<VertexFormatXYZNDUV2> vertices = ParticleVertices(3);
    const float depths[] = {5.0f, 1.0f, 1.0f};
    for (unsigned int p = 0; p < 3; ++p)
        for (unsigned int c = 0; c < 4; ++c) vertices[p * 4 + c].z = depths[p];
    const std::vector<VertexFormatXYZNDUV2> saved = vertices;
    std::vector<unsigned short> indices = ParticleIndices(512);
    Triangle nearMarker = Marker(0.0f, 501), farMarker = Marker(6.0f, 502);
    QueueReference(owner.sorter, {nearMarker});
    CHECK(SubmitParticle(vertices.data(), 12, indices.data()));
    CHECK(owner.captures.size() == 1);
    if (owner.captures.size() != 1) return;
    const ParticleCapture capture = owner.captures[0];
    QueueReference(owner.sorter, {farMarker});
    std::vector<Triangle> expected;
    expected.push_back(nearMarker);
    const unsigned int order[] = {1, 2, 0};
    for (unsigned int point : order) {
        unsigned int b = point * 4;
        expected.push_back(ParticleTriangle(capture, saved, b, b+1, b+2));
        expected.push_back(ParticleTriangle(capture, saved, b+2, b+3, b));
    }
    expected.push_back(farMarker);
    std::memset(vertices.data(), 0, vertices.size() * sizeof(vertices[0]));
    std::fill(indices.begin(), indices.end(), 0);
    TrackLegacyShaderBits(999); owner.m_gameTextures[0] = GpuHandle(99, 1);
    Sink sink;
    CHECK(owner.sorter.Flush(sink) == RENDER_RESULT_OK);
    CHECK(owner.sorter.Empty()); CHECK(SameStream(expected, sink.triangles));
    CHECK(scopeDepth == 0);
}
static void TestBillboardViewSnapshot() {
    ParticleOwner owner; InitParticleOwner(owner);
    auto vertices = ParticleVertices(1);
    auto indices = ParticleIndices(1);
    for (auto &v : vertices) v.z = 2.0f;
    Matrix4x4 view;
    view[0][1] = -0.25f; view[0][3] = 7.0f; view[2][3] = 12.0f;
    SetGameTransform(GAME_TRANSFORM_VIEW, view);
    Matrix4x4 packed;
    RenderMatrix4 camera, identity;
    CHECK(GetGameTransformChecked(GAME_TRANSFORM_VIEW, &packed, &camera));
    CHECK(camera.values[4] == -0.25f && camera.values[12] == 7.0f &&
        camera.values[14] == 12.0f);
    for (unsigned int row = 0; row < 4; ++row)
        for (unsigned int col = 0; col < 4; ++col)
            CHECK(packed[row][col] == view[row][col]);
    const auto submit = [&]() {
        return Submit_Native_Sorted_Quads(vertices.data(), 4, sizeof(vertices[0]),
            dynamic_fvf_type, indices.data(), 6, &camera);
    };
    const auto unchanged = [&]() {
        RenderMatrix4 live;
        CHECK(GetTrackedLegacyTransform(LEGACY_TRANSFORM_VIEW, &live));
        CHECK(std::memcmp(live.values, camera.values, sizeof(live.values)) == 0);
    };
    CHECK(submit());
    unchanged();
    // An ordinary UP draw continues to see the camera. A marker between
    // depths 2 and 14 verifies real sorter placement of both triangles.
    CHECK(SubmitParticle(vertices.data(), 4, indices.data()));
    CHECK(owner.captures.size() == 2);
    if (owner.captures.size() != 2) return;
    const auto &billboard = owner.captures[0];
    const auto &ordinary = owner.captures[1];
    CHECK(!std::memcmp(billboard.state.constants.view.values, identity.values, sizeof(identity.values)));
    CHECK(!std::memcmp(ordinary.state.constants.view.values, camera.values, sizeof(camera.values)));
    CheckCapture(billboard, vertices.data(), 4, indices.data());
    Triangle marker = Marker(6.0f, 503);
    marker.state.constants.view.setIdentity();
    QueueReference(owner.sorter, {marker});
    const std::vector<Triangle> expected = {
        ParticleTriangle(billboard, vertices, 0, 1, 2),
        ParticleTriangle(billboard, vertices, 2, 3, 0), marker,
        ParticleTriangle(ordinary, vertices, 0, 1, 2),
        ParticleTriangle(ordinary, vertices, 2, 3, 0)
    };
    Sink sink;
    CHECK(owner.sorter.Flush(sink) == RENDER_RESULT_OK);
    CHECK(SameStream(expected, sink.triangles));
    unchanged();

    const unsigned int before = owner.failureCount;
    owner.correctThread = false;
    RenderMatrix4 refused;
    CHECK(!GetGameTransformChecked(GAME_TRANSFORM_VIEW, &packed, &refused));
    CHECK(!std::memcmp(refused.values, identity.values, sizeof(identity.values)));
    owner.correctThread = true;
    camera.values[14] += 1.0f;
    CHECK(!submit());
    camera.values[14] -= 1.0f;
    RenderMatrix4 moved; moved.values[12] = 1.0f;
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, moved.values));
    CHECK(!submit());
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, identity.values));
    MarkLegacyStatePublicationFailure();
    CHECK(!submit());
    ResetLegacyStatePublicationFailure();
    RenderMatrix4 nonfinite = camera;
    nonfinite.values[0] = (std::numeric_limits<float>::infinity)();
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, nonfinite.values));
    const RenderMatrix4 saved = camera;
    camera = nonfinite;
    CHECK(!submit());
    camera = saved;
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, camera.values));
    CHECK(owner.captures.size() == 2 && owner.sorter.Empty());
    CHECK(owner.failureCount > before);
    owner.queueResult = RENDER_RESULT_OUT_OF_MEMORY;
    CHECK(!submit());
    CHECK(owner.lastFailure == RENDER_RESULT_OUT_OF_MEMORY);
    CHECK(owner.sorter.Empty() && scopeDepth == 0);
    unchanged();
}
static void TestBillboardTrackedState() {
    ResetTrackedLegacyState();
    LegacyPipelineState expected;
    LegacyMaterialState material;
    CHECK(!MatchesTrackedLegacyBillboardState(expected, material));
    CHECK(!HasTrackedLegacyPipelineState());
    SeedTrackedLegacyPipelineState();
    CHECK(GetTrackedLegacyPipelineState(&expected));
    CHECK(MatchesTrackedLegacyBillboardState(expected, material));
    // Changes outside the reused subset remain live for the actual draw.
    RenderMatrix4 view;
    view.values[12] = 17.0f;
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, view.values));
    CHECK(TrackLegacyTexturePresence(0, true));
    LegacyLightState light;
    light.enabled = true;
    CHECK(TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, light));
    CHECK(MatchesTrackedLegacyBillboardState(expected, material));
    MarkLegacyStatePublicationFailure();
    CHECK(!MatchesTrackedLegacyBillboardState(expected, material));
    CHECK(HasLegacyStatePublicationFailure());
    ResetLegacyStatePublicationFailure();
    RenderMatrix4 world;
    world.values[13] = 3.0f;
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
    CHECK(!MatchesTrackedLegacyBillboardState(expected, material));
    world.setIdentity();
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
    LegacyMaterialState changed = material;
    changed.specularPower = 12.0f;
    TrackLegacyMaterial(changed);
    CHECK(!MatchesTrackedLegacyBillboardState(expected, material));
    CHECK(MatchesTrackedLegacyBillboardState(expected, changed));
    LegacyPipelineState other = expected;
    other.textureStages[LEGACY_TEXTURE_STAGE_COUNT - 1].sampler.maximumMipLevel = 1U;
    TrackLegacyPipelineState(other);
    CHECK(!MatchesTrackedLegacyBillboardState(expected, changed));
    CHECK(GetTrackedLegacyPipelineState(&expected));
    CHECK(MatchesTrackedLegacyBillboardState(expected, changed));
    TrackLegacyShaderBits(123U);
    CHECK(!MatchesTrackedLegacyBillboardState(expected, changed));
    CHECK(GetTrackedLegacyPipelineState(&expected));
    CHECK(MatchesTrackedLegacyBillboardState(expected, changed));
    bool valid = false;
    const LegacyLogicalState state = CaptureTrackedLegacyLogicalState(valid);
    CHECK(valid && state.texturePresenceMask == 1U && state.constants.view.values[12] == 17.0f &&
        state.constants.lights[LEGACY_LIGHT_COUNT - 1].enabled);
    TrackLegacyShaderBits(0xffffffffU);
    CHECK(!MatchesTrackedLegacyBillboardState(expected, changed));
    ResetTrackedLegacyState();
}
static void TestChunkTransitionAndSourceReuse() {
    ParticleOwner owner; InitParticleOwner(owner);
    std::vector<VertexFormatXYZNDUV2> vertices = ParticleVertices(513);
    std::vector<unsigned short> indices = ParticleIndices(512);
    CHECK(SubmitParticle(vertices.data(), 2048, indices.data()));
    CHECK(SubmitParticle(vertices.data() + 2048, 4, indices.data()));
    CHECK(owner.captures.size() == 2);
    if (owner.captures.size() == 2) {
        CheckCapture(owner.captures[0], vertices.data(), 2048, indices.data());
        CheckCapture(owner.captures[1], vertices.data() + 2048, 4, indices.data());
    }
    std::memset(vertices.data(), 0, vertices.size() * sizeof(vertices[0]));
    std::fill(indices.begin(), indices.end(), 0);
    Sink sink; CHECK(owner.sorter.Flush(sink) == RENDER_RESULT_OK);
    CHECK(sink.triangles.size() == 1026);
    std::vector<unsigned int> seen(513, 0);
    float previousDepth = -1.0f;
    for (const Triangle &triangle : sink.triangles) {
        if (triangle.vertices.size() != 3 * sizeof(VertexFormatXYZNDUV2)) { CHECK(false); continue; }
        VertexFormatXYZNDUV2 v[3]; std::memcpy(v, triangle.vertices.data(), sizeof(v));
        CHECK(v[0].z >= previousDepth); previousDepth = v[0].z;
        const unsigned int p = static_cast<unsigned int>(v[0].x);
        CHECK(p < seen.size()); if (p >= seen.size()) continue;
        ++seen[p];
        for (unsigned int c = 0; c < 3; ++c) {
            CHECK(v[c].x == static_cast<float>(p) && v[c].z == static_cast<float>(p));
            CHECK(v[c].diffuse == (((1U + p % 254U) << 24) | (p & 0x00ffffffU)));
        }
    }
    for (unsigned int count : seen) CHECK(count == 2);
    CHECK(owner.sorter.Empty()); CHECK(scopeDepth == 0);
}

// Compare independent no-sphere emitter submissions with contiguous,
// identical-state whole emitters coalesced into at most 512 quads.
struct BatchDiffEvent {
    bool marker;
    unsigned int count, shader, texture, generation, depthMode;
    float markerDepth;
};
static BatchDiffEvent BatchEmitter(unsigned int count, unsigned int shader = 123,
    unsigned int texture = 17, unsigned int generation = 2, unsigned int depthMode = 0) {
    BatchDiffEvent event = {false, count, shader, texture, generation, depthMode, 0.0f};
    return event;
}
static BatchDiffEvent BatchMarker(float depth, unsigned int id) {
    BatchDiffEvent event = {true, 0, id, 0, 0, 0, depth};
    return event;
}
static void BatchDiffBind(unsigned int shaderBits, unsigned int textureIndex,
    unsigned int textureGeneration) {
    ShaderClass shader; shader.bits = shaderBits; SetGameShader(shader);
    TextureClass texture; texture.handle = GpuHandle(textureIndex, textureGeneration);
    SetGameTexture(0, &texture);
}
static std::vector<VertexFormatXYZNDUV2> BatchDiffVertices(
    const BatchDiffEvent &event, unsigned int first) {
    std::vector<VertexFormatXYZNDUV2> vertices = ParticleVertices(event.count);
    for (unsigned int p = 0; p < event.count; ++p) {
        const unsigned int id = first + p;
        const float z = event.depthMode == 0 ? 1.0f :
            static_cast<float>(static_cast<int>((id * 17U + 3U) % 19U) - 9);
        for (unsigned int c = 0; c < 4; ++c) {
            VertexFormatXYZNDUV2 &v = vertices[p * 4 + c];
            v.x = static_cast<float>(id); v.z = z;
            v.diffuse = ((1U + id % 254U) << 24) | (id & 0x00ffffffU);
            v.v1 = static_cast<float>(id) * .01f;
        }
    }
    return vertices;
}
static void BatchDiffRun(const std::vector<BatchDiffEvent> &events, bool combine, bool retry,
    std::vector<Triangle> &stream, std::vector<unsigned int> &packets) {
    ParticleOwner owner; InitParticleOwner(owner);
    const std::vector<unsigned short> indices = ParticleIndices(512);
    std::vector<VertexFormatXYZNDUV2> pending;
    unsigned int shader = 0, texture = 0, generation = 0, nextId = 0;
    auto flush = [&]() {
        if (pending.empty()) return;
        CHECK(pending.size() % 4 == 0 && pending.size() <= 2048);
        BatchDiffBind(shader, texture, generation);
        CHECK(SubmitParticle(pending.data(), static_cast<unsigned int>(pending.size()), indices.data()));
        packets.push_back(static_cast<unsigned int>(pending.size() / 4));
        // The queue must own the geometry snapshot.
        std::memset(pending.data(), 0, pending.size() * sizeof(pending[0]));
        pending.clear();
    };
    for (const BatchDiffEvent &event : events) {
        if (event.marker) {
            flush();
            BatchDiffBind(123, 17, 2);
            QueueReference(owner.sorter, {Marker(event.markerDepth, event.shader)});
            continue;
        }
        CHECK(event.count > 0 && event.count <= 512);
        if (event.count == 0 || event.count > 512) continue;
        if (!pending.empty() && (shader != event.shader || texture != event.texture ||
            generation != event.generation || pending.size() / 4 + event.count > 512))
            flush();
        if (pending.empty()) {
            shader = event.shader; texture = event.texture; generation = event.generation;
        }
        const std::vector<VertexFormatXYZNDUV2> vertices = BatchDiffVertices(event, nextId);
        nextId += event.count;
        pending.insert(pending.end(), vertices.begin(), vertices.end());
        if (!combine) flush();
    }
    flush();
    CHECK(owner.captures.size() == packets.size());
    CHECK(owner.queued == packets.size());
    for (size_t i = 0; i < owner.captures.size() && i < packets.size(); ++i) {
        CHECK(owner.captures[i].packet.vertexCount == packets[i] * 4U);
        CHECK(owner.captures[i].packet.indexCount == packets[i] * 6U);
    }
    Sink sink;
    if (retry) {
        sink.failCall = 1; sink.acceptedOnFailure = 1;
        CHECK(owner.sorter.Flush(sink) == RENDER_RESULT_FAILED);
        CHECK(!owner.sorter.Empty());
        sink.failCall = 0;
    }
    CHECK(owner.sorter.Flush(sink) == RENDER_RESULT_OK);
    CHECK(owner.sorter.Empty()); CHECK(scopeDepth == 0);
    stream.swap(sink.triangles); currentOwner = 0;
}
static void BatchDiffCase(const char *name, const std::vector<BatchDiffEvent> &events,
    const std::vector<unsigned int> &expectedPackets, bool retry = false) {
    std::vector<Triangle> reference, combined;
    std::vector<unsigned int> referencePackets, combinedPackets;
    BatchDiffRun(events, false, false, reference, referencePackets);
    BatchDiffRun(events, true, retry, combined, combinedPackets);
    CHECK(combinedPackets == expectedPackets);
    size_t expectedTriangles = 0, emitter = 0;
    for (const BatchDiffEvent &event : events) {
        expectedTriangles += event.marker ? 1U : size_t(event.count) * 2U;
        if (!event.marker) {
            CHECK(emitter < referencePackets.size());
            if (emitter < referencePackets.size()) CHECK(referencePackets[emitter] == event.count);
            ++emitter;
        }
    }
    CHECK(referencePackets.size() == emitter);
    CHECK(reference.size() == expectedTriangles && combined.size() == expectedTriangles);
    size_t first = 0;
    while (first < reference.size() && first < combined.size() &&
        SameTriangle(reference[first], combined[first])) ++first;
    if (first != reference.size() || first != combined.size())
        std::fprintf(stderr, "BATCH_STREAM_MISMATCH case=%s first=%zu reference=%zu combined=%zu\n",
            name, first, reference.size(), combined.size());
    CHECK(SameStream(reference, combined));
}
static void TestWholeEmitterBatchDifferential() {
    // Large equal-depth cohort reaches the exact packet capacity.
    BatchDiffCase("equal depth 512", {BatchEmitter(64), BatchEmitter(96),
        BatchEmitter(128), BatchEmitter(224)}, {512});
    // Intervening markers are ordering barriers, even when all depths tie.
    BatchDiffCase("equal depth interleaved markers", {BatchEmitter(50), BatchEmitter(50),
        BatchMarker(1.0f, 501), BatchEmitter(60), BatchEmitter(60),
        BatchMarker(1.0f, 502), BatchEmitter(40)}, {100, 120, 40});
    // Mixed depths and markers form multiple state runs; retry after accepting
    // the first draw of the first sink call and compare the complete stream.
    BatchDiffCase("mixed depths and retry", {BatchEmitter(20, 123, 17, 2, 1),
        BatchEmitter(17, 123, 17, 2, 1), BatchMarker(-3.0f, 503),
        BatchEmitter(13, 123, 17, 2, 1), BatchMarker(4.0f, 504),
        BatchEmitter(42, 123, 17, 2, 1)}, {37, 13, 42}, true);
    // Shader, texture identity and texture generation changes split runs.
    BatchDiffCase("state and texture boundaries", {BatchEmitter(20), BatchEmitter(20),
        BatchEmitter(7, 124), BatchEmitter(9), BatchEmitter(5, 123, 18),
        BatchEmitter(5, 123, 18), BatchEmitter(4), BatchEmitter(5, 123, 17, 3)},
        {40, 7, 9, 10, 4, 5});
    // Exact fit, overflow and 512 + 1: whole emitters are never split.
    BatchDiffCase("overflow and exact limit", {BatchEmitter(511), BatchEmitter(2),
        BatchEmitter(510), BatchEmitter(1), BatchEmitter(512), BatchEmitter(1)},
        {511, 512, 1, 512, 1});
}

int main() {
    rts::JobSystem::setStartupWorkerCount(6);
    BatchGuardProbe::TestAdmission();
    TestExactUsedRangesAndRefusals();
    TestAlphaTiesSnapshotAndInterleaving();
    TestBillboardViewSnapshot();
    TestBillboardTrackedState();
    TestChunkTransitionAndSourceReuse();
    TestWholeEmitterBatchDifferential();
    currentOwner = 0;
    std::printf("failures=%u outstanding_owner_scopes=%u\n", failures, scopeDepth);
    return failures ? 1 : 0;
}
