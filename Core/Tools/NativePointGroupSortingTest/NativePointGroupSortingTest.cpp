// Reuse the modeled native owner, recording sink and mechanically extracted
// production facade from the neighboring line-group fixture. Its test main is
// renamed; only the particle cases below execute in this target.
#include <cfloat>
#include <cstddef>
#include <typeinfo>
#include <thread>
#include <limits>
#include <optional>
#include <functional>
#include "Lib/ParticleSystemVisits.h"
#include "NativeQuadPack.h"
#include "Renderer/ThreadedRenderDevice.h"
#if defined(_M_X64) || defined(__x86_64__)
#include <emmintrin.h>
#endif
#define main line_group_fixture_unused_main
#include "../NativeLineGroupSortingTest/NativeLineGroupSortingTest.cpp"
#undef main

typedef LineGroupVertex VertexFormatXYZNDUV2;
static const unsigned int dynamic_fvf_type = GAME_VERTEX_XYZNDUV2;
#define MAX_VB_SIZE 2048
#define MAX_QUAD_POINTS (MAX_VB_SIZE / 4)
#define MAX_QUAD_IB_SIZE (6 * MAX_QUAD_POINTS)
namespace rts { namespace render {
#include "pointgroup-failure.inc"
} }
struct Vector2 { float X, Y; };
static Vector3 operator*(const Vector3 &a, float s) {
    return Vector3(a.X*s, a.Y*s, a.Z*s);
}
static Vector4 operator*(const Matrix4x4 &a, const Vector3 &v) {
    const auto row = [&](int i) {
        return a[i][0]*v.X + a[i][1]*v.Y + a[i][2]*v.Z + a[i][3]*1.f;
    };
    return Vector4(row(0), row(1), row(2), row(3));
}
#include <memory>
#include "NativePointAhead.h"
#include "NativeParticleDispatch.h"
#include "NativeEffectHold.h"
#include "Lib/ParticleEffectStream.h"
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && \
    (defined(_CPPRTTI) || defined(__cpp_rtti))
#define RTS_TYPED_POINT_OWNER
struct ParticleShaderProbe {
    static inline bool ShaderDirty = true;
    static inline unsigned long CurrentShader = 0;
    static bool Is_Backface_Culling_Inverted() { return true; }
    unsigned bits = 0;
    unsigned Get_Bits() const { return bits; }
};
struct ParticleCommandOwner : FixtureOwner {
    ThreadedRenderOwnerView viewToken;
    bool warm = false;
    bool CanWarmBillboards() const { return warm; }
    unsigned warmDraws = 0, warmShaders = 0;
    GameRenderHandle bound = {};
    unsigned textureBinds = 0;
    RenderResult bindResult = RENDER_RESULT_OK;
    RenderResult BindPinnedTexture(unsigned stage, GameRenderHandle handle, bool effect,
        const ThreadedRenderOwnerView **next) {
        CHECK(stage == 0 && effect && scopeDepth == 1 && warm == (next != nullptr));
        ++textureBinds;
        if (!IsReadyForPinnedRendering()) return RENDER_RESULT_INVALID_ARGUMENT;
        if (bindResult != RENDER_RESULT_OK) return bindResult;
        bound = handle;
        if (next) *next = &viewToken;
        return RENDER_RESULT_OK;
    }
    bool ReadyFromView(const ThreadedRenderOwnerView &view) const {
        CHECK(warm && &view == &viewToken);
        return IsReadyForPinnedRendering();
    }
    mutable unsigned shaderOrder = 0;
    bool initialized = true, rejectCull = false, loseReadiness = false, rejectBits = false;
    ParticleShaderProbe *source = nullptr;
    int fusion = -1;
    bool TryApplyWarmShader(unsigned bits, bool inverted, bool &published, const ThreadedRenderOwnerView *previous) {
        if (previous) { CHECK(warm && previous == &viewToken); ++warmShaders; }
        if (fusion < 0) return false;
        CHECK(scopeDepth == 1 && inverted && bits == 123 && source);
        source->bits = 456;
        shaderOrder = 6;
        published = fusion != 0;
        return true;
    }
    bool IsInitialized() const override {
        if (source) shaderOrder = shaderOrder * 10 + 1;
        return initialized;
    }
    bool IsOperational() const override {
        if (source) shaderOrder = shaderOrder * 10 + 2;
        return operational;
    }
    RenderResult SetGameShaderCullInverted(bool inverted) override {
        CHECK(scopeDepth == 1 && inverted && source);
        shaderOrder = shaderOrder * 10 + 3;
        if (source) source->bits = 456;
        if (loseReadiness) operational = false;
        return rejectCull ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
    }
    RenderResult ApplyGameShaderBits(unsigned bits) override {
        CHECK(scopeDepth == 1 && bits == 123);
        shaderOrder = shaderOrder * 10 + 5;
        return rejectBits ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
    }
    mutable unsigned directChecks = 0, virtualChecks = 0;
    unsigned pinnedReads = 0, pinnedDraws = 0;
    unsigned reads = 0, draws = 0;
    const RenderMatrix4 *lastView = nullptr;
    bool sameView = false, refuse = false;
    bool IsReadyForPinnedRendering() const {
        if (source) shaderOrder = shaderOrder * 10 + 4;
        CHECK(scopeDepth == 1); ++directChecks; return operational;
    }
    bool IsReadyForRendering() const override {
        CHECK(scopeDepth == 1); ++virtualChecks; return operational;
    }
    RenderResult ReadGameTransform(unsigned slot, RenderMatrix4 &out) override {
        ++reads;
        lastView = &out;
        return refuse ? RENDER_RESULT_FAILED : FixtureOwner::ReadGameTransform(slot, out);
    }
    RenderResult DrawGameSortedIndexedUP(unsigned triangles, unsigned vertices,
        unsigned stride, unsigned format, const GameSortedIndexedTrianglesUPData &data, bool snapshot) override {
        ++draws;
        sameView = &data.billboardView == lastView;
        CHECK(snapshot && data.billboardView.values[14] == 3.f);
        return refuse ? RENDER_RESULT_FAILED :
            FixtureOwner::DrawGameSortedIndexedUP(triangles, vertices, stride, format, data, snapshot);
    }
    // Count entry independently of admission. A failed readiness check
    // never reaches the modeled command or publishes a second failure.
    RenderResult ReadPinnedBillboardView(RenderMatrix4 &view, const ThreadedRenderOwnerView **next) {
        ++pinnedReads;
        const auto result = IsReadyForPinnedRendering() ? ReadGameTransform(GAME_TRANSFORM_VIEW, view)
            : RENDER_RESULT_INVALID_ARGUMENT;
        if (next) *next = warm && result == RENDER_RESULT_OK ? &viewToken : nullptr;
        return result;
    }
    RenderResult SubmitWarmBillboard(unsigned triangles, unsigned vertices,
        unsigned stride, unsigned format, const GameSortedIndexedTrianglesUPData &data,
        const ThreadedRenderOwnerView *previous) {
        if (previous) { CHECK(warm && previous == &viewToken); ++warmDraws; }
        ++pinnedDraws;
        return IsReadyForPinnedRendering() ?
            DrawGameSortedIndexedUP(triangles, vertices, stride, format, data, true)
            : RENDER_RESULT_INVALID_ARGUMENT;
    }
};
#endif
#include "pointgroup-submit.inc"

#if defined(_M_X64) || defined(__x86_64__)
static void TestQuadPack() {
    float values[16];
    for (unsigned i = 0; i < 16; ++i) values[i] = i ? float(i) * -0.13f : -0.0f;
    values[7] = FLT_MAX;
    values[12] = -FLT_MAX;
    CHECK(rts::quad::FiniteView(values));
    Matrix4x4 decoded;
    rts::quad::UnpackView(values, decoded);
    for (unsigned i = 0; i < 16; ++i) {
        CHECK(!std::memcmp(&decoded[i%4][i/4], &values[i], sizeof(float)));
        const float saved = values[i];
        for (float invalid : {std::numeric_limits<float>::denorm_min(),
            -std::numeric_limits<float>::denorm_min(), std::numeric_limits<float>::infinity(),
            -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()}) {
            values[i] = invalid;
            CHECK(!rts::quad::FiniteView(values));
        }
        values[i] = saved;
    }
    struct StripVertex { float x, y, z, u1, v1; };
    StripVertex src[258];
    Vector4 colors[129];
    for (int i = 0; i < 258; ++i) {
        src[i] = {i * .71f, -0.f, 10.f - i, i * .5f, float(i & 1)};
        if (!(i & 1)) colors[i/2] = Vector4(i/255.f, .51f, -.1f, 1.2f);
    }
    for (unsigned count : {1, 3, 4, 15, 16, 21, 22, 257, 258}) {
        VertexFormatXYZNDUV2 expected[260], actual[260];
        std::memset(expected, 0x3b, sizeof(expected));
        std::memcpy(actual, expected, sizeof(actual));
        CHECK(!rts::quad::PackStreak(actual+1, src, 259, colors, 130));
        CHECK(!rts::quad::PackStreak(actual+1, src, count, colors, (count-1)/2));
        CHECK(!std::memcmp(actual, expected, sizeof(actual)));
        for (unsigned i = 0; i < count; ++i) {
            auto &v = expected[1+i];
            const auto &c = colors[i/2];
            v.x = src[i].x; v.y = src[i].y; v.z = src[i].z;
            v.u1 = src[i].u1; v.v1 = src[i].v1;
            v.diffuse = PackLegacyARGB(c.X, c.Y, c.Z, c.W);
        }
        CHECK(rts::quad::PackStreak(actual+1, src, count, colors, (count+1)/2));
        CHECK(!std::memcmp(actual, expected, sizeof(actual)));
    }
}
#endif

static void TestParticleVertexBytes() {
    Matrix4x4 view;
    view[0][0] = 0.736f; view[0][1] = -0.51f; view[0][3] = 19.2f;
    view[1][2] = 0.125f; view[2][0] = -0.038f; view[2][3] = -21.7f;
    view[3][1] = 3.5f; // W must never leak into the stored normal.
    RenderMatrix4 captured;
    for (unsigned row = 0; row < 4; ++row)
        for (unsigned column = 0; column < 4; ++column)
            captured.values[column*4 + row] = view[row][column];
    const Vector2 uv[4] = {{-0.f,0.25f}, {0.125f,1.f}, {1.f,0.875f}, {0.75f,-0.f}};
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
    Vector2 frame[4] = {{0.f,0.f}, {0.f,1.f}, {1.f,1.f}, {1.f,0.f}};
    CHECK(!Standard_Particle_UV(nullptr) && !Standard_Particle_UV(uv));
    CHECK(Standard_Particle_UV(frame));
    for (auto &corner : frame) {
        for (auto *value : {&corner.X, &corner.Y}) {
            const float saved = *value;
            unsigned bits;
            std::memcpy(&bits, value, sizeof(bits));
            bits ^= 0x80000000U; // In particular, -0 is not a canonical +0.
            std::memcpy(value, &bits, sizeof(bits));
            CHECK(!Standard_Particle_UV(frame));
            *value = saved;
        }
    }
    CHECK(Standard_Particle_UV(frame));
#endif
    Vector4 offsets[256][4], diffuse[512];
    Vector3 locations[512];
    float sizes[512];
    unsigned char angles[512];
    for (int i = 0; i < 256; ++i)
        for (int j = 0; j < 4; ++j)
            offsets[i][j] = Vector4((i-99)*0.0031f, (j-1)*0.72f, j == 3 ? -0.0f : 0.f, 0.f);
    for (int i = 0; i < 512; ++i) {
        locations[i] = Vector3(i*0.77f, 3.25f-i*0.02f, -i*1.27f);
        sizes[i] = i ? (i-43)*0.065f : -0.0f;
        angles[i] = static_cast<unsigned char>(i);
        diffuse[i] = Vector4(i/255.f, 0.62f, -0.0f, 0.88f);
    }
    for (int count : {1, 2, 3, 4, 7, 256, 511, 512}) {
        const size_t bytes = size_t(count)*4*sizeof(VertexFormatXYZNDUV2);
        std::vector<unsigned char> actual(bytes+2, 0x5b), expected = actual;
        Pack_Particle_Quad_Vertices(actual.data()+1, count, view,
            locations, diffuse, sizes, angles, offsets, uv);
        for (int i = 0; i < count; ++i) {
            const Vector4 v = view * locations[i];
            const Vector3 center(v.X, v.Y, v.Z);
            const Vector4 &c = diffuse[i];
            for (int j = 0; j < 4; ++j) {
                const Vector4 &o = offsets[angles[i]][j];
                const Vector3 p = center + Vector3(o.X, o.Y, o.Z)*sizes[i];
                const VertexFormatXYZNDUV2 vertex = {p.X, p.Y, p.Z, 0.f, 0.f, 1.f,
                    PackLegacyARGB(c.X, c.Y, c.Z, c.W), uv[j].X, uv[j].Y, 0.f, 0.f};
                std::memcpy(expected.data()+1+(4*i+j)*sizeof(vertex), &vertex, sizeof(vertex));
            }
        }
        CHECK(actual == expected);
        std::fill(actual.begin(), actual.end(), 0x5b);
        Pack_Particle_Quad_Vertices(actual.data()+1, count, view,
            locations, diffuse, sizes, angles, offsets, uv, captured.values);
        CHECK(actual == expected);
#if defined(_M_X64) || defined(__x86_64__)
        std::fill(actual.begin(), actual.end(), 0x5b);
        Pack_Particle_Quad_Vertices<true>(actual.data()+1, count, view,
            locations, diffuse, sizes, angles, offsets, uv, captured.values);
        CHECK(actual == expected);
        for (size_t skip : {0U, 1U, 4U, 8U, 12U, 15U}) {
            std::vector<unsigned char> stream(bytes+32, 0x5b);
            Pack_Particle_Quad_Vertices<true, true>(stream.data()+skip, count, view,
                locations, diffuse, sizes, angles, offsets, uv, captured.values);
            CHECK(std::memcmp(stream.data()+skip, expected.data()+1, bytes)==0);
            for (size_t i = 0; i < skip; ++i) CHECK(stream[i]==0x5b);
            for (size_t i = skip+bytes; i < stream.size(); ++i) CHECK(stream[i]==0x5b);
#if defined(_WIN64) && !defined(_M_ARM64EC)
            // Same live arrays, all orientations and unaligned destinations.
            // Include both guard regions and sticky flags in the comparison.
            std::fill(stream.begin(), stream.end(), 0x6c);
            auto reference = stream;
            const unsigned saved = _mm_getcsr();
            const unsigned mode = ((saved | _MM_MASK_MASK) & ~(_MM_EXCEPT_MASK | _MM_ROUND_MASK)) |
                _MM_EXCEPT_OVERFLOW;
            _mm_setcsr(mode);
            Pack_Particle_Quad_Vertices<true, true>(reference.data()+skip, count, view,
                locations, diffuse, sizes, angles, offsets, frame, captured.values);
            const unsigned flags = _mm_getcsr();
            _mm_setcsr(mode);
            Pack_Particle_Quad_Vertices<true, true, true>(stream.data()+skip, count, view,
                locations, diffuse, sizes, angles, offsets, frame, captured.values);
            const unsigned result = _mm_getcsr();
            _mm_setcsr(saved);
            CHECK(reference == stream && flags == result);
#endif
        }
#endif
    }
}

#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
static void TestMicroQuadSpans() {
    struct Position {
        float X,Y,Z;
        void Set(float x, float y, float z) { X=x; Y=y; Z=z; }
    };
    struct Color {
        float X,Y,Z,W;
        void Set(float x, float y, float z, float w) { X=x; Y=y; Z=z; W=w; }
    };
    struct Output {
        Position pos[258];
        Color colors[258];
        float sizes[258];
        unsigned char angles[258];
    } ordinary, packed;
    const ParticleEffectStream stream({0,0,0,10,10,10});
    const unsigned original = _mm_getcsr();
    ParticleRenderInput inputs[256];
    for (unsigned i=0; i<256; ++i)
        inputs[i] = {float(i%7), -0.f, 0.03125f*i, i*0.125f, -0.f, i*0.125f,
            i*0.25f, 1.f-i*0.5f, i%3 ? .125f*i/10.f : -0.f, i};
    inputs[0].x = 10.f; // visible boundary
    inputs[2].blue = std::numeric_limits<float>::quiet_NaN();
    inputs[3].y = std::numeric_limits<float>::denorm_min();
    inputs[5].z = std::numeric_limits<float>::quiet_NaN();
    inputs[7].angle = std::numeric_limits<float>::denorm_min();
    const auto compare = [&](unsigned count, unsigned capacity, unsigned mode) {
        std::memset(&ordinary, 0x5b, sizeof(ordinary));
        std::memset(&packed, 0x5b, sizeof(packed));
        _mm_setcsr(mode);
        const int expected = stream.compact(inputs, count, capacity, ordinary.pos+1,
            ordinary.sizes+1, ordinary.colors+1, ordinary.angles+1, nullptr);
        const unsigned flags = _mm_getcsr();
        _mm_setcsr(mode);
        const int visible = stream.compactBillboards(inputs, count, capacity, packed.pos+1,
            packed.sizes+1, packed.colors+1, packed.angles+1);
        const unsigned result = _mm_getcsr();
        _mm_setcsr(original);
        CHECK(expected == visible && flags == result);
        CHECK(!std::memcmp(&ordinary, &packed, sizeof(ordinary)));
    };
    const unsigned mode = (original | _MM_MASK_MASK) & ~(_MM_EXCEPT_MASK | _MM_ROUND_MASK);
    for (unsigned n : {0u,1u,2u,3u,4u,5u,6u,7u,8u,9u,15u,16u,255u,256u}) {
        compare(n,n,mode);
        compare(n,n,mode | _MM_FLUSH_ZERO_ON | _MM_ROUND_DOWN | _MM_EXCEPT_OVERFLOW);
        compare(n,n,mode & ~_MM_MASK_INVALID); // decline before touching the arrays
        if (!n) continue;
        compare(n,n-1,mode);
        for (unsigned hole : {0u, n/2, n-1}) {
            const float saved = inputs[hole].x;
            inputs[hole].x = 100.f;
            compare(n,n,mode);
            inputs[hole].x = saved;
        }
    }
}

static void TestEffectAngles() {
    struct XYZ {
        float x, y, z;
        void Set(float a, float b, float c) { x=a; y=b; z=c; }
    };
    struct RGBA {
        float r, g, b, a;
        void Set(float w, float x, float y, float z) { r=w; g=x; b=y; a=z; }
    };
    struct Output {
        XYZ xyz[8];
        RGBA colors[8];
        float sizes[8];
        unsigned ids[8];
        unsigned char angles[8];
    };
    const ParticleRenderBounds box = {0, 0, 0, 10, 10, 10};
    const ParticleEffectStream stream(box);
    const unsigned original = _mm_getcsr();
    ParticleRenderInput particles[8] = {};
    for (unsigned i=0; i<8; ++i) {
        particles[i].x = float(i);
        particles[i].green = float(i)*0.125f;
        particles[i].personality = 11*i;
        particles[i].angle = i & 1 ? -0.f : 0.f;
    }
    for (unsigned mode : {0u, static_cast<unsigned>(_MM_FLUSH_ZERO_ON)}) {
        const unsigned controls = ((original | _MM_MASK_MASK) & ~(_MM_FLUSH_ZERO_MASK | _MM_EXCEPT_MASK)) | mode;
        for (float angle : {-0.f, 0.f, 2.25f, std::numeric_limits<float>::denorm_min()}) {
            for (unsigned n=1; n<=8; ++n) {
                particles[n-1].angle = angle;
                Output expected, actual;
                std::memset(&expected, 0x5b, sizeof(expected));
                std::memset(&actual, 0x5b, sizeof(actual));
                _mm_setcsr(controls);
                const int count = CompactParticleSpan(particles, n, box, n, expected.xyz, expected.sizes,
                    expected.colors, expected.angles, expected.ids);
                const unsigned flags = _mm_getcsr();
                _mm_setcsr(controls);
                const int visible = stream.compact(particles, n, n, actual.xyz, actual.sizes,
                    actual.colors, actual.angles, actual.ids);
                const unsigned streamedFlags = _mm_getcsr();
                _mm_setcsr(original);
                CHECK(visible == count && flags == streamedFlags);
                CHECK(!std::memcmp(&expected, &actual, sizeof(actual)));
                particles[n-1].angle = -0.f;
            }
        }
    }
}

// Re-run both actual CPU stages and compare the complete output, including
// untouched tails and MXCSR. Nothing in the held path owns the live arrays.
static void TestEffectHold(bool heldRun) {
    using namespace rts::point;
    struct Position {
        float X,Y,Z;
        void Set(float x, float y, float z) { X=x; Y=y; Z=z; }
    };
    struct Color {
        float X,Y,Z,W;
        void Set(float x, float y, float z, float w) { X=x; Y=y; Z=z; W=w; }
    };
    struct Arrays {
        Position pos[512];
        Color color[512];
        float size[512];
        unsigned char angle[512];
        unsigned personality[512];
    } expected, actual;
    auto cache = std::make_unique<EffectHold>(true, heldRun);
    CHECK(cache->runsOnly == heldRun);
    auto &stats = cache->totals;
    ParticleRenderPage live;
    live.initialize(EffectHold::Sources);
    using Span = ParticleRenderPage::Span;
    const auto emit = [&](unsigned n, unsigned hole, float delta) {
        Span pending, result;
        CHECK(live.reserve(n+hole, pending));
        for (unsigned i=0; i<n; ++i) {
            auto *p = live.write(pending,i);
            CHECK(p);
            if (!p) return result;
            *p = {delta + i*0.125f, -0.0f, 7.25f, 1.f+i*0.03125f,
                0.2f, 0.8f, -0.0f, 0.25f, (i%20)*0.125f, i};
            if (i==2) p->angle=std::numeric_limits<float>::denorm_min();
            if (i==3) p->angle=-0.0f;
        }
        live.publish(result,pending,n,n);
        return result;
    };
    const unsigned original = _mm_getcsr();
    const unsigned mode = (original | _MM_MASK_MASK) & ~(_MM_ROUND_MASK | _MM_EXCEPT_MASK);
    const unsigned sticky = mode | _MM_EXCEPT_MASK;
    _mm_setcsr(sticky);
    ParticleRenderBounds box = {0,0,0,128,128,128};
    HeldBatch batch;
    auto begin = [&] {
        _mm_setcsr(sticky);
        CHECK(batch.begin(*cache,live,box));
        std::memset(&expected,0xa5,sizeof(expected));
        std::memset(&actual,0xa5,sizeof(actual));
    };
    auto compact = [&](const Span &span, unsigned n, unsigned offset, unsigned csr, int visible,
                       bool streak=false) {
        const auto *p=live.read(span,n);
        const ParticleEffectStream stream(box);
        unsigned slot=0;
        _mm_setcsr(csr);
        const int baseline=stream.compact(p,n,512-offset,expected.pos+offset,expected.size+offset,
            expected.color+offset,expected.angle+offset,streak ? expected.personality+offset : nullptr);
        const unsigned status=_mm_getcsr();
        _mm_setcsr(csr);
        const int result=batch.compact(stream,p,n,512-offset,actual.pos+offset,actual.size+offset,
            actual.color+offset,actual.angle+offset,slot,streak ? actual.personality+offset : nullptr);
        CHECK(status==_mm_getcsr() && result==baseline && result==visible);
        CHECK(!std::memcmp(&expected,&actual,sizeof(actual)));
        return slot;
    };

    Matrix4x4 view;
    float camera[16];
    for (unsigned i=0;i<16;++i) camera[i]=view[i%4][i/4];
    Vector2 uv[4]={{0,0},{1,-0.f},{1,1},{0,1}};
    if (heldRun) {
        uv[1]={0,1};
        uv[3]={1,0};
    }
    CHECK(Standard_Particle_UV(uv)==heldRun);
    Vector4 offsets[256][4];
    for (unsigned i=0;i<256;++i)
        for (unsigned j=0;j<4;++j)
            offsets[i][j]=Vector4(float(i)*0.007f,j*0.3f-1.f,-0.0f,0.f);
    std::uint64_t table=17;
    auto pack = [&](unsigned offset, unsigned n, unsigned csr, bool expectReuse) {
        Vector3 positions[512];
        Vector4 colors[512];
        for (unsigned i=0;i<n;++i) {
            const auto &p=actual.pos[offset+i];
            const auto &c=actual.color[offset+i];
            positions[i]=Vector3(p.X,p.Y,p.Z);
            colors[i]=Vector4(c.X,c.Y,c.Z,c.W);
        }
        auto *sizes=actual.size+offset;
        auto *angles=actual.angle+offset;
        const auto write = [&](unsigned char *out) {
            if (heldRun)
                Pack_Particle_Quad_Vertices<true,true,true>(out,n,view,positions,colors,sizes,angles,offsets,uv,camera);
            else
                Pack_Particle_Quad_Vertices<true,true>(out,n,view,positions,colors,sizes,angles,offsets,uv,camera);
        };
        std::vector<unsigned char> ordinary(2+n*EffectHold::QuadBytes,0x5a), held=ordinary;
        _mm_setcsr(csr);
        write(ordinary.data()+1);
        const unsigned status=_mm_getcsr();
        _mm_setcsr(csr);
        unsigned writes=0;
        batch.pack(held.data()+1,n,camera,table,positions,colors,sizes,angles,[&]{
            ++writes;
            write(held.data()+1);
        });
        CHECK(status==_mm_getcsr() && writes==(expectReuse?0U:1U));
        CHECK(ordinary==held);
    };

    // Source holes do not become visible or break the compacted stream.
    // Different batch boundaries can overlap only for byte-identical slots.
    const unsigned sizes[]={1,2,3,4,8,255,239};
    Span spans[7];
    for (unsigned i=0;i<7;++i) spans[i]=emit(sizes[i],i+1,static_cast<float>(i));
    auto gather = [&] {
        unsigned start=0;
        for (unsigned i=0;i<7;++i) {
            const auto slot=compact(spans[i],sizes[i],start,sticky,sizes[i]);
            CHECK(slot==start);
            if (!start) batch.start(slot,sizes[i]); else batch.append(slot,sizes[i]);
            start+=sizes[i];
        }
        CHECK(start==512);
    };
    begin();
    gather();
    pack(0,512,sticky,false);
    begin();
    gather();
    pack(0,512,sticky,true);
    CHECK(stats.recorded==7 && stats.reused==7 && stats.reusedPoints==512);
    CHECK(stats.packed==1 && stats.replayed==1 && stats.replayedPoints==512);
    unsigned first=0;
    for (unsigned n : sizes) {
        batch.start(first,n);
        pack(first,n,sticky,false);
        pack(first,n,sticky,true);
        first+=n;
    }
    begin();
    gather();
    pack(0,512,sticky,false);
    batch.start(1,2); // still valid after the overlapping full batch
    pack(1,2,sticky,true);
    batch.start(0,1);
    batch.append(3,2);
    pack(0,3,sticky,false);
    CHECK(stats.split==1);

    // An Apply callback may leave the same addresses and counts while
    // changing just one byte at the end. Never publish that as a cache hit.
    batch.start(0,512);
    actual.pos[511].Y=0.f; pack(0,512,sticky,false); actual.pos[511].Y=-0.f;
    actual.color[511].Z=0.f; pack(0,512,sticky,false); actual.color[511].Z=-0.f;
    actual.size[511]+=1.f; pack(0,512,sticky,false); actual.size[511]-=1.f;
    actual.angle[511]^=1; pack(0,512,sticky,false); actual.angle[511]^=1;
    CHECK(stats.changed==4);
    pack(0,512,sticky,true);
    camera[1]=-0.f; pack(0,512,sticky,false);
    camera[12]=13.f; pack(0,512,sticky,false);
    pack(0,512,sticky,true);
    ++table;
    if (heldRun) offsets[0][0].X=0.75f;
    else uv[0].X=0.75f;
    pack(0,512,sticky,false);
    pack(0,512,sticky,true);
    table=0; pack(0,512,sticky,false);
    table=18;
    CHECK(stats.cameraChanges==2 && stats.tableChanges==2);

    // Recompute if a repeated operation might set a previously clear flag.
    CHECK(compact(spans[0],1,0,mode,1)==EffectHold::Miss);
    pack(0,512,mode,false);
    CHECK(stats.flags==2);
    for (unsigned csr : {sticky | static_cast<unsigned>(_MM_ROUND_UP),
        sticky ^ static_cast<unsigned>(_MM_FLUSH_ZERO_MASK)}) {
        CHECK(compact(spans[0],1,0,csr,1)==EffectHold::Miss);
        pack(0,512,csr,false);
    }
    _mm_setcsr(mode & ~_MM_MASK_DIV_ZERO);
    HeldBatch masked;
    CHECK(!masked.begin(*cache,live,box));
    _mm_setcsr(sticky);
    pack(0,512,sticky,false); // the nested traversal revoked this group

    // Unchanged tick, changed visibility. The first element lies exactly
    // on the x boundary and the second is outside.
    box.extentX=0.f;
    begin();
    CHECK(compact(spans[3],4,0,sticky,0)==EffectHold::Miss);
    auto clipped=emit(2,0,1.f);
    CHECK(compact(clipped,2,0,sticky,1)==EffectHold::Miss);
    CHECK(compact(clipped,2,511,sticky,-1)==EffectHold::Miss);
    CHECK(compact(spans[0],1,0,sticky,1)==0);
    batch.start(0,1);
    pack(0,1,sticky,false);
    pack(0,1,sticky,true);
    cache->interrupt();
    pack(0,1,sticky,false);
    begin();
    CHECK(compact(spans[0],1,0,sticky,1)==0);
    batch.start(0,1);
    pack(0,1,sticky,true);
    cache->reset();
    pack(0,1,sticky,false);
    begin();
    CHECK(compact(spans[0],1,0,sticky,1)==0);
    batch.start(0,1);
    pack(0,1,sticky,false);
    spans[0].invalidate();
    CHECK(compact(spans[0],1,0,sticky,-1)==EffectHold::Miss);
    live.beginTick();
    pack(0,1,sticky,false);
    begin();
    auto replacement=emit(1,0,-1.f);
    CHECK(compact(replacement,1,0,sticky,1)==0 && actual.pos[0].X==-1.f);
    batch.start(0,1);
    pack(0,1,sticky,false);

    // A streak has an additional output. Preserve every personality, and
    // restore even the leading color mutated by the previous streak draw.
    live.beginTick();
    box.extentX=128.f;
    begin();
    const auto streak=emit(31,0,0.f);
    CHECK(compact(streak,31,4,sticky,31,true)==0);
    actual.color[4].X=0.f;
    actual.personality[34]=0;
    CHECK(compact(streak,31,4,sticky,31,true)==0);
    CHECK(actual.personality[34]==30 && actual.color[4].X==0.2f);
    CHECK(compact(streak,31,4,sticky,31)==EffectHold::Miss);
    CHECK(stats.streakPoints==31 && stats.reusedStreakPoints==31);

    // A new tick with clean exception flags can still be held. An exact
    // hit retains any additional status set by the caller before replay.
    live.beginTick();
    begin();
    const auto fresh=emit(1,0,0.f);
    CHECK(compact(fresh,1,0,mode,1)==0);
    CHECK(compact(fresh,1,0,mode | _MM_EXCEPT_OVERFLOW,1)==0);
    batch.start(0,1);
    pack(0,1,mode,false);
    pack(0,1,sticky,true);

    // Saturating the independent store never limits the original emitter.
    live.beginTick();
    box.extentX=128.f;
    begin();
    for (unsigned i=0;i<EffectHold::Capacity;i+=128) {
        const auto part=emit(128,0,1.f);
        CHECK(compact(part,128,0,sticky,128)==i);
    }
    const auto overflow=emit(4,0,2.f);
    CHECK(compact(overflow,4,0,sticky,4)==EffectHold::Miss);
    CHECK(compact(emit(256,0,2.f),256,0,sticky,-1)==EffectHold::Miss);
    _mm_setcsr(original);
}

static void TestPointAhead(bool keys) {
    using namespace rts::point;
    auto storage = std::make_shared<AheadPage>();
    auto &page = *storage;
    ParticleRenderPage live;
    live.initialize(530);
    live.enablePointIndex(8);
    auto reserve = [&](unsigned n, unsigned active) {
        ParticleRenderPage::Span pending, span;
        CHECK(live.reserve(n,pending));
        for (unsigned i=0; i<active; ++i) {
            auto *p = live.write(pending,i);
            const unsigned j = live.offsetOf(p);
            *p = {j*0.037f-4, j*0.01f-83, -0.0f, j*0.013f-1,
                j*0.003f, 0.8125f, -0.0f, 0.625f, (int(j%36)-18)*0.125f, j};
        }
        live.publish(span,pending,active,active);
        live.indexPoint(span);
        return span;
    };
    reserve(3,0);
    auto one = reserve(1,1);
    auto three = reserve(8,3);
    auto large = reserve(253,253);
    auto last = reserve(255,255);
    CHECK(live.pointCount()==4);
    // A hole, a following span and the exact end of the live page.
    live.prefetchFollowing(live.read(three, 3), 3);
    live.prefetchFollowing(live.read(one, 1), 1);
    live.prefetchFollowing(live.read(last, 255), 255);
    page.epoch=live.epoch();
    page.tables=17;
    page.fp=_mm_getcsr() & ~_MM_EXCEPT_MASK;
    page.keysEnabled=keys;
    Matrix4x4 view;
    view[0][1]=-0.5f;
    view[1][3]=7.125f;
    view[2][0]=0.3125f;
    float camera[16];
    for (int i=0;i<16;++i) camera[i]=page.camera[i]=view[i%4][i/4];
    const Vector2 uv[4]={{-0.0f,0.25f},{0,1},{1,1},{1,0}};
    Vector4 offsets[256][4];
    for (unsigned j=0; j<4; ++j) {
        page.uv[j]={uv[j].X,uv[j].Y};
        for (unsigned i=0;i<256;++i) {
            auto &o=offsets[i][j];
            o=Vector4((int(i)-88)*0.007f,j*0.625f-1,-0.0f,0.0f);
            page.offsets[i][j]={o.X,o.Y,o.Z,o.W};
        }
    }
    live.copyPoints(page);
    CHECK(page.used==512 && page.ranges==4 && page.find(3,1)==AheadPage::Miss);
    CHECK(!page.build(0,0) && !page.build(0,129) && !page.build(511,2));
    std::thread worker([storage] {
        _mm_setcsr(storage->fp);
        for (unsigned i=0; i<512; i+=128)
            if (!storage->build(i,128)) return;
        storage->built=true;
    });
    worker.join();
    CHECK(page.reusable(live.epoch(),page.fp,camera,17));
    CHECK(!page.reusable(live.epoch(),page.fp,camera,0));
    CHECK(!page.reusable(live.epoch(),page.fp ^ _MM_FLUSH_ZERO_MASK,camera,17));
    CHECK(page.find(0,1)==AheadPage::Miss && page.find(3,2)==AheadPage::Miss);
    CHECK(page.find(8,1)==AheadPage::Miss && page.find(16384,1)==AheadPage::Miss);

    Vector3 pos[512];
    Vector4 rgba[512];
    float size[512];
    unsigned char angle[512];
    uint64_t phase=7;
    AheadStats stats;
    rts::point::Batch batch;
    batch.page=&page; batch.live=&live; batch.phase=phase; batch.current=&phase;
    batch.xyz=pos; batch.colors=rgba; batch.sizes=size; batch.angles=angle; batch.stats=&stats;
    const auto add = [&](const ParticleRenderPage::Span &span, unsigned n, unsigned dest) {
        const auto *src=live.read(span,n);
        const auto first=page.find(live.offsetOf(src),n);
        CHECK(first==dest);
        if (!dest) batch.start(first,n); else batch.append(first,n);
        for (unsigned i=0; i<n; ++i) {
            const auto &p=src[i];
            pos[dest+i]=Vector3(p.x,p.y,p.z);
            rgba[dest+i]=Vector4(p.red,p.green,p.blue,p.alpha);
            size[dest+i]=p.size;
            angle[dest+i]=static_cast<unsigned char>(static_cast<int>(p.angle*255.0f/(2.0f*PI)));
        }
    };
    add(one,1,0); add(three,3,1); add(large,253,4); add(last,255,257);
    std::vector<unsigned char> out(512*AheadPage::QuadBytes+2,0x51), expected=out;
    Pack_Particle_Quad_Vertices<true>(expected.data()+1,512,view,pos,rgba,size,angle,offsets,uv,camera);
    const auto copy = [&] { return batch.copy(out.data()+1,512,camera,17,pos,rgba,size,angle); };
    const unsigned initialStatus = _mm_getcsr();
    _mm_setcsr(initialStatus | _MM_EXCEPT_MASK);
    CHECK(copy() && expected==out && stats.hits==1 && stats.quads==512);
    CHECK(_mm_getcsr()==(initialStatus | _MM_EXCEPT_MASK));
    CHECK((batch.depths()!=nullptr)==keys && stats.keyed==(keys?1:0));
    std::fill(out.begin(),out.end(),0x51);
    const auto unchanged=out;
    // A previously clear precision flag must force the serial arithmetic.
    CHECK((page.sticky[0] & _MM_EXCEPT_INEXACT)!=0);
    _mm_setcsr(page.fp);
    CHECK(!copy() && stats.flags==1 && _mm_getcsr()==page.fp);
    _mm_setcsr(initialStatus | _MM_EXCEPT_MASK);
    ++phase; CHECK(!copy()); --phase;
    camera[1]=-0.0f; CHECK(!copy()); camera[1]=page.camera[1];
    camera[2]=-0.0f; // change an existing nonzero coefficient
    CHECK(!copy() && stats.views==2); camera[2]=page.camera[2];
    angle[511]^=1; CHECK(!copy()); angle[511]^=1;
    CHECK(!batch.copy(out.data()+1,511,camera,17,pos,rgba,size,angle));
    CHECK(!batch.copy(out.data()+1,512,camera,18,pos,rgba,size,angle));
    CHECK(!batch.copy(out.data()+1,512,camera,17,pos+1,rgba,size,angle));
    const unsigned old=_mm_getcsr();
    _mm_setcsr(old ^ _MM_FLUSH_ZERO_MASK); CHECK(!copy()); _mm_setcsr(old);
    batch.start(0,1); batch.append(2,511); CHECK(!copy());
    batch.start(0,1); batch.append(AheadPage::Miss,511); CHECK(!copy());
    batch.start(0,512);
    live.beginTick();
    CHECK(!copy() && !live.pointCount() && out==unchanged);
    CHECK(!page.reusable(live.epoch(),page.fp,camera,17));
    // Resetting the owner cannot reclaim the active traversal's snapshot.
    std::shared_ptr<const AheadPage> active=storage;
    storage.reset();
    CHECK(active->built && !std::memcmp(active->vertices, expected.data()+1,512*AheadPage::QuadBytes));
    _mm_setcsr(initialStatus);
}
#endif

static void TestParticlePackedColor() {
#if defined(_M_X64) || defined(__x86_64__)
    const unsigned int saved = _mm_getcsr();
    for (unsigned mode : {_MM_ROUND_DOWN, _MM_ROUND_UP, _MM_ROUND_TOWARD_ZERO}) {
        _mm_setcsr(((saved | _MM_MASK_MASK) & ~_MM_ROUND_MASK) | mode);
        CHECK(!rts::quad::NearestMode());
    }
    _mm_setcsr(((saved | _MM_MASK_MASK) & ~_MM_ROUND_MASK) | _MM_ROUND_NEAREST);
    CHECK(rts::quad::NearestMode());
#endif
    const auto check = [](const Vector4 &color) {
#if defined(_M_X64) || defined(__x86_64__)
        CHECK(rts::quad::PackColor(color) == Pack_Particle_Color(color));
        struct alignas(16) Sample { float pad; Vector4 value; };
        static_assert(offsetof(Sample, value) == 4);
        const Sample unaligned = {0.f, color};
        const auto packed = rts::quad::PackColorLanes(unaligned.value);
        unsigned lanes[4];
        std::memcpy(lanes, &packed, sizeof(lanes));
        CHECK(lanes[0] == Pack_Particle_Color(color) && !(lanes[1] | lanes[2] | lanes[3]));
#endif
        CHECK(Pack_Particle_Color(color) ==
            PackLegacyARGB(color.X, color.Y, color.Z, color.W));
    };
    const float inf = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    check(Vector4(nan, inf, -inf, -0.0f));
    check(Vector4(2.0f, -4.0f, 0.5f, nan));
    for (int step = 0; step <= 255; ++step) {
        const float value = step / 255.f;
        const float below = std::nextafter(value, -inf);
        const float above = std::nextafter(value, inf);
        check(Vector4(value, below, above, 1.f));
        check(Vector4(above, value, below, 0.f));
        check(Vector4(below, above, value, below));
        check(Vector4(0.25f, 0.75f, 0.f, value));
        check(Vector4(0.75f, 0.25f, 1.f, above));
    }
#if defined(_M_X64) || defined(__x86_64__)
    _mm_setcsr(saved);
#endif
}

// Use the producer's actual admission predicate with modeled title objects.
// The extractor checks that both producer paths require this predicate.
namespace BatchGuardProbe {
namespace rts { namespace performance = ::rts::performance; }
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
    unsigned refs = 1;
    unsigned Num_Refs() const { return refs; }
    void Add_Ref() { ++refs; ++acquisitions; }
    void Release_Ref() { CHECK(refs > 1); --refs; }
    bool initialized = true, procedural = false;
    unsigned acquisitions = 0;
    bool Is_Initialized() const { return initialized; }
    bool Is_Procedural() const { return procedural; }
    virtual unsigned int Apply() { return 1; }
    virtual ~TextureClass() = default;
};
struct ChangingTexture : TextureClass {
    unsigned int calls = 0;
    unsigned int Apply() override { return ++calls; }
};
// The actual dispatcher's reference handoff is under test. A modeled
// render can fail or clear its own binding before returning to the caller.
struct RenderInfoClass { bool reset = false; };
template<class T> using ShareBufferClass = const int;
struct PointGroupClass {
    struct Counters {
        unsigned compactBindings = 0, runBatchProbes = 0, runBatches = 0, runBatchPoints = 0;
    };
    struct SortedBillboardRun {
        bool compactEmitters = true, ready = true, afterStreak = false;
        bool billboardRun = false;
        bool stream = true, emitterBatch = true, directBillboards = true;
        bool pointStream = true, quadPack = true, ahead = false, held = false;
        Counters *billboardCounters = nullptr;
    };
    struct ParticleEmitter {
        TextureClass *texture;
        const int *shader, *locations, *colors, *sizes, *orientations;
        int count;
    };
    TextureClass *Texture = nullptr;
    TextureClass *Peek_Texture() const { return Texture; }
    int buffers[4] = {};
    const int *PointLoc = buffers, *PointDiffuse = buffers + 1;
    const int *PointSize = buffers + 2, *PointOrientation = buffers + 3;
    bool APT = false, PointFrame = false, Billboard = false;
    enum { TRANSFORM = 0, QUADS = 1 };
    int FrameRowColumnCountLog2 = 0, PointMode = 0, DefaultPointFrame = 7;
    int PointCount = 0, Shader = 0, Flags = 8, calls = 0;
    float VPXMin = 1, VPYMin = 2, VPXMax = 3, VPYMax = 4;
    enum Dispatch { None, Generic, Batch, Compact } last = None;
    bool layoutValid = true, changeCount = false;
    void Set_Arrays(const int *loc, const int *color, std::nullptr_t, const int *size,
            const int *orientation, std::nullptr_t, int count) {
        PointLoc = loc; PointDiffuse = color; PointSize = size; PointOrientation = orientation;
        APT = PointFrame = false;
        PointCount = changeCount ? count - 1 : count;
        VPXMin = VPYMin = VPXMax = VPYMax = 0;
    }
    bool Can_Pack_Billboard_Quads(unsigned fvf, size_t stride) const {
        return layoutValid && fvf == dynamic_fvf_type && stride == sizeof(VertexFormatXYZNDUV2);
    }
    template<bool particleBatch, bool compact = false>
    void Render_Internal(RenderInfoClass &info, SortedBillboardRun *run) {
        static_assert(!compact || particleBatch);
        last = compact ? Compact : particleBatch ? Batch : Generic;
        CHECK(Texture && Texture->refs == 2 && Shader == 123 && Flags == 9);
        CHECK(Billboard && PointMode == QUADS && DefaultPointFrame == 0);
        CHECK(VPXMin == 0 && VPYMin == 0 && VPXMax == 0 && VPYMax == 0);
        ++calls;
        run->ready = false;
        if (info.reset) {
            Texture->Release_Ref();
            Texture = nullptr;
        }
    }
    bool Try_Render_Particle_Emitter(RenderInfoClass &, SortedBillboardRun &, const ParticleEmitter &);
    void Render_Particle_Batch(RenderInfoClass &, SortedBillboardRun &, const int *, const int *,
        const int *, const int *, int);
};
#include "particle-batch-guard.inc"

#ifdef RTS_TYPED_POINT_OWNER
static void TestBillboardRun(bool heldRun) {
    PointGroupClass::SortedBillboardRun run;
    run.held = heldRun;
    TextureClass texture;
    ChangingTexture derived;
    CHECK(!Can_Render_Billboard_Run(run, &texture, 1));
    run.billboardRun = true;
    // Finished batches already own the texture, including its last reference.
    for (int count : {1, 32, 33, MAX_QUAD_POINTS})
        CHECK(Can_Render_Billboard_Run(run, &texture, count));
    for (int count : {-1, 0, MAX_QUAD_POINTS + 1})
        CHECK(!Can_Render_Billboard_Run(run, &texture, count));
    CHECK(!Can_Render_Billboard_Run(run, nullptr, 1));
    CHECK(!Can_Render_Billboard_Run(run, &derived, 1));
    for (bool *flag : {&run.ready, &run.stream, &run.emitterBatch, &run.pointStream,
            &run.directBillboards, &run.quadPack, &texture.initialized}) {
        *flag = false;
        CHECK(!Can_Render_Billboard_Run(run, &texture, 1));
        *flag = true;
    }
    for (bool *flag : {&run.afterStreak, &run.ahead, &texture.procedural}) {
        *flag = true;
        CHECK(!Can_Render_Billboard_Run(run, &texture, 1));
        *flag = false;
    }
    CHECK(texture.refs == 1 && derived.refs == 1 && !derived.calls);
}

static void TestBillboardBatchDispatch() {
    PointGroupClass group;
    TextureClass texture;
    texture.Add_Ref();
    group.Texture = &texture;
    group.Shader = 123;
    group.Flags = 9;
    group.PointMode = PointGroupClass::QUADS;
    group.Billboard = true;
    group.DefaultPointFrame = 0;
    PointGroupClass::Counters counters;
    PointGroupClass::SortedBillboardRun run;
    run.billboardCounters = &counters;
    RenderInfoClass info;
    const auto dispatch = [&](int count, PointGroupClass::Dispatch expected) {
        const int before = group.calls;
        run.ready = true;
        group.Render_Particle_Batch(info, run, group.buffers, group.buffers + 1,
            group.buffers + 2, group.buffers + 3, count);
        CHECK(group.calls == before + 1 && group.last == expected && !run.ready);
    };
    dispatch(33, PointGroupClass::Batch);
    run.billboardRun = true;
    dispatch(0, PointGroupClass::Generic);
    dispatch(MAX_QUAD_POINTS + 1, PointGroupClass::Generic);
    group.layoutValid = false;
    dispatch(1, PointGroupClass::Generic);
    CHECK(!counters.runBatchProbes);
    group.layoutValid = true;
    run.afterStreak = true;
    dispatch(1, PointGroupClass::Batch);
    run.afterStreak = false;
    group.APT = group.changeCount = true;
    dispatch(33, PointGroupClass::Batch);
    CHECK(group.PointCount == 32 && !group.APT);
    group.PointFrame = true;
    group.changeCount = false;
    dispatch(MAX_QUAD_POINTS, PointGroupClass::Compact);
    CHECK(!group.PointFrame && group.PointCount == MAX_QUAD_POINTS);
    CHECK(counters.runBatchProbes == 3 && counters.runBatches == 1);
    CHECK(counters.runBatchPoints == MAX_QUAD_POINTS && !counters.compactBindings);
    run.held = true;
    dispatch(MAX_QUAD_POINTS, PointGroupClass::Compact);
    CHECK(counters.runBatches == 2 && counters.runBatchPoints == 2 * MAX_QUAD_POINTS);
    texture.procedural = true;
    dispatch(1, PointGroupClass::Batch);
    texture.procedural = false;
    // A reset under the admitted draw must never dispatch the fallback.
    run.billboardCounters = nullptr;
    info.reset = true;
    dispatch(1, PointGroupClass::Compact);
    CHECK(!group.Texture && texture.refs == 1);
}

static void TestDirectDispatch() {
    using ::rts::point::DispatchResult;
    PointGroupClass group;
    PointGroupClass::SortedBillboardRun run;
    run.billboardRun = true;
    RenderInfoClass info;
    TextureClass first, second;
    first.Add_Ref();
    group.Texture = &first;
    PointGroupClass::ParticleEmitter emitter = {nullptr, nullptr, group.PointLoc,
        group.PointDiffuse, group.PointSize, group.PointOrientation, 0};
    const int shader = 123;
    bool adjacent = false;
    unsigned lookaheads = 0;
    const auto dispatch = [&](TextureClass *texture, bool staged) {
        return ::rts::point::DispatchBillboard(group, info, run, emitter, texture, &shader, 17, staged,
            [&] { ++lookaheads; return adjacent; });
    };
    CHECK(dispatch(nullptr, false) == DispatchResult::Fallback);
    CHECK(dispatch(&first, true) == DispatchResult::Appended);
    CHECK(first.refs == 2 && first.acquisitions == 1 && !group.calls && !lookaheads);
    CHECK(dispatch(&second, true) == DispatchResult::Fallback);
    CHECK(second.refs == 2);
    second.Release_Ref();
    second.initialized = false;
    CHECK(dispatch(&second, false) == DispatchResult::Fallback);
    second.Release_Ref();
    second.initialized = true;
    run.afterStreak = true;
    CHECK(dispatch(&second, false) == DispatchResult::Fallback);
    run.afterStreak = false;
    CHECK(!lookaheads && second.refs == 2);
    second.Release_Ref();
    adjacent = true;
    CHECK(dispatch(&second, false) == DispatchResult::Fallback);
    second.Release_Ref();
    adjacent = false;
    group.PointDiffuse = group.PointLoc;
    CHECK(dispatch(&second, false) == DispatchResult::Fallback);
    CHECK(second.refs == 2 && !emitter.texture && !group.calls && lookaheads == 2);
    second.Release_Ref();
    group.PointDiffuse = emitter.colors;
    CHECK(dispatch(&second, false) == DispatchResult::Submitted);
    CHECK(first.refs == 1 && second.refs == 2 && group.Texture == &second && !emitter.texture);
    CHECK(group.PointCount == 17 && group.calls == 1 && !run.ready);
    run.ready = true;
    info.reset = true;
    CHECK(dispatch(&second, false) == DispatchResult::Submitted);
    CHECK(!group.Texture && !emitter.texture && group.calls == 2 && second.refs == 1);
}

static void TestCompactEmitter(bool heldRun) {
    TextureClass first, second;
    ChangingTexture derived;
    RenderInfoClass info;
    PointGroupClass group;
    PointGroupClass::Counters counters;
    PointGroupClass::SortedBillboardRun run;
    run.billboardCounters = &counters;
    const int shader = 123;
    group.Texture = &first;
    second.Add_Ref();
    PointGroupClass::ParticleEmitter emitter = {&second, &shader, group.PointLoc,
        group.PointDiffuse, group.PointSize, group.PointOrientation, 1};
    const auto miss = [&] {
        const auto refs = first.refs;
        CHECK(!group.Try_Render_Particle_Emitter(info, run, emitter));
        CHECK(group.Texture == &first && !group.calls && !counters.compactBindings);
        CHECK(group.Shader == 0 && group.PointCount == 0 && !group.Billboard);
        CHECK(first.refs == refs && second.refs == 2);
    };
    miss(); // Last reference could invoke a destructor.
    first.Add_Ref();
    for (bool *flag : {&run.compactEmitters, &run.ready, &run.stream, &run.emitterBatch,
            &run.directBillboards, &run.pointStream, &run.quadPack, &second.initialized}) {
        *flag = false; miss(); *flag = true;
    }
    for (bool *flag : {&run.afterStreak, &run.ahead, &run.held, &group.APT,
            &group.PointFrame, &second.procedural}) {
        *flag = true; miss(); *flag = false;
    }
    emitter.texture = &derived; miss(); emitter.texture = &second;
    emitter.colors = group.PointLoc; miss(); emitter.colors = group.PointDiffuse;
    for (int count : {-1, 0, 33}) { emitter.count = count; miss(); }
    emitter.count = 32;
    CHECK(group.Try_Render_Particle_Emitter(info, run, emitter));
    CHECK(group.PointCount == 32 && group.Texture == &second && first.refs == 1 && second.refs == 2);
    CHECK(group.last == PointGroupClass::Compact);
    CHECK(group.calls == 1 && !run.ready && counters.compactBindings == 1);
    run.ready = true;
    info.reset = true;
    second.Add_Ref(); // Same texture. Reset releases the surviving group reference.
    emitter.count = 1;
    CHECK(group.Try_Render_Particle_Emitter(info, run, emitter));
    CHECK(group.PointCount == 1 && !group.Texture && second.refs == 1 && group.calls == 2);
    CHECK(group.last == PointGroupClass::Compact);
    CHECK(counters.compactBindings == 2 && !run.ready);

    // The run can consume a full single chunk. A spill must leave the
    // incoming reference and the previous binding untouched for fallback.
    run.held = heldRun;
    run.billboardRun = run.ready = true;
    info.reset = false;
    group.Texture = &first;
    first.Add_Ref();
    second.Add_Ref();
    emitter.count = MAX_QUAD_POINTS + 1;
    CHECK(!group.Try_Render_Particle_Emitter(info, run, emitter));
    CHECK(group.Texture == &first && first.refs == 2 && second.refs == 2 && run.ready);
    CHECK(group.calls == 2 && counters.compactBindings == 2);
    emitter.count = MAX_QUAD_POINTS;
    CHECK(group.Try_Render_Particle_Emitter(info, run, emitter));
    CHECK(group.PointCount == MAX_QUAD_POINTS && group.Texture == &second);
    CHECK(group.last == PointGroupClass::Compact);
    CHECK(first.refs == 1 && second.refs == 2 && group.calls == 3);
    CHECK(counters.compactBindings == 3 && !run.ready);
    second.Release_Ref();
    group.Texture = nullptr;
}
#endif

#if defined(_WIN64)
namespace VisitProbe {
// Mimic COW string ownership with distinct inline buffers. Reusing an
// emitter overwrites the original argument even if its address is unchanged.
struct AsciiString {
    char text[32] = "spark.dds";
    const char *str() const { return text; }
};
struct ParticleSystemInfo { enum { PARTICLE }; };
struct ParticleSystem {
    unsigned m_visitSlot = 0;
    int m_particleType = ParticleSystemInfo::PARTICLE;
    AsciiString name;
    bool shouldBillboard() const { return true; }
    int getShaderType() const { return 1; }
    const AsciiString &getParticleTypeName() const { return name; }
};
struct DynamicVBAccessClass {
    static inline unsigned room, probes;
    static bool Can_Append_Sorted_Vertices(unsigned n) { CHECK(n == 24); ++probes; return n <= room; }
};
struct Assets {
    TextureClass texture, replacement;
    TextureClass *current = &texture;
    TextureClass *acquire() { current->Add_Ref(); return current; }
    std::function<void()> callback;
    unsigned calls = 0;
    const char *expected = "spark.dds";
    bool direct = false;
    TextureClass *Get_Texture(const char *name) {
        ++calls;
        if (callback) callback();
        CHECK(!std::strcmp(expected, name));
        return *name ? acquire() : nullptr;
    }
};
struct W3DDisplay { static inline Assets *m_assetManager; };
namespace rts { namespace render {
static TextureClass *TryPointTexture(Assets *assets, const char *name) {
    CHECK(!std::strcmp(assets->expected, name));
    return assets->direct ? assets->acquire() : nullptr;
}
static TextureClass *TryBatchPointTexture(Assets *assets, const char *name, unsigned long long *hits) {
    auto *texture = TryPointTexture(assets, name);
    if (texture && hits) ++*hits;
    return texture;
}
} }

enum class Case { Direct, NoPrefix, DirectReplace, DirectRename, Rename, ClearName, EraseDuringDraw, EraseDuringLookup,
    Capacity, Sorting, Replace, ResetBefore, Reset };
static void Run(unsigned capacity, Case event, bool micro, bool effectBatch) {
    unsigned long long m_foldedTextureNames = 0;
    constexpr bool streamStats = true;
    Assets assets;
    W3DDisplay::m_assetManager = &assets;
    ParticleSystem prefix, source, next;
    std::list<ParticleSystem *> systems;
    ParticleSystemVisits<ParticleSystem> visits(systems);
    visits.initialize(capacity);
    const auto add = [&](ParticleSystem *p) { visits.appended(systems.insert(systems.end(), p)); };
    add(&prefix);
    add(&source);
    add(&next);
    ParticleSystemVisits<ParticleSystem>::Cursor it(visits);
    CHECK(it.current() == &prefix);
    const AsciiString pendingTextureName = prefix.name;
    it.advance();
    ParticleSystem *sys = it.current();
    const AsciiString &textureName = sys->getParticleTypeName();
    const auto sameName = [](const AsciiString &a, const AsciiString &b) {
        return !std::strcmp(a.str(), b.str());
    };
    const auto recycle = [&] {
        auto row = std::find(systems.begin(), systems.end(), &source);
        visits.removing(row);
        systems.erase(row);
        source.name = AsciiString{"replacement.dds"};
        next.name = source.name;
        add(&source);
        CHECK(!it.stillCurrent());
    };
    constexpr int count = 2, MAX_POINTS_PER_GROUP = 512;
    const bool stage = event != Case::NoPrefix;
    int pendingPointCount = stage ? 4 : 0;
    constexpr bool pendingSorted = true, pendingBillboard = true, pointStream = true;
    unsigned m_resetSerial = 0;
    const unsigned renderSerial = m_resetSerial;
    bool sorting = true, canBatch = false;
    const auto immediate = [&] { return !sorting; };
    struct Shader { unsigned Get_Bits() const { return 7; } } shader;
    const auto *pendingShader = &shader;
    struct Group {
        TextureClass *bound;
        TextureClass *Peek_Texture() const { return bound; }
        Shader Get_Shader() const { return {}; }
        bool Get_Billboard() const { return true; }
    } group{&assets.texture};
    auto *m_pointGroup = &group;
    group.bound->Add_Ref();
#if !defined(RTS_RENDERER_HAS_D3D11) || (!defined(_CPPRTTI) && !defined(__cpp_rtti))
    const auto canCombineParticleEmitters = [](TextureClass *) { return true; };
#endif
    struct {
        struct Counters { unsigned probes = 0, hits = 0; } values, *pointCounters = &values;
        bool microQuads;
    } sortedRun;
    sortedRun.microQuads = micro;
    unsigned draws = 0;
    const bool reset = event == Case::ResetBefore || event == Case::Reset;
    const bool before = event == Case::ResetBefore || event == Case::Rename || event == Case::DirectRename ||
        event == Case::ClearName || event == Case::EraseDuringDraw;
    const bool after = event == Case::Capacity || event == Case::Sorting ||
        event == Case::Replace || event == Case::DirectReplace;
    DynamicVBAccessClass::room = before ? 20 : 32;
    DynamicVBAccessClass::probes = 0;
    assets.direct = event == Case::Direct || event == Case::DirectReplace ||
        event == Case::NoPrefix || event == Case::DirectRename;
    if (event == Case::DirectReplace) assets.current = &assets.replacement;
    if (event == Case::EraseDuringLookup) assets.callback = recycle;
    if (event == Case::Capacity) assets.callback = [] { DynamicVBAccessClass::room -= 12; };
    if (event == Case::Sorting) assets.callback = [&] { sorting = false; };
    if (event == Case::Replace) assets.callback = [&] {
        visits.removing(systems.begin());
        systems.pop_front();
        prefix.name = AsciiString{"gone.dds"};
        assets.current = &assets.replacement;
    };
    const auto resetManager = [&] {
        ++m_resetSerial;
        group.bound->Release_Ref();
        group.bound = nullptr;
        while (!systems.empty()) {
            visits.removing(systems.begin());
            systems.pop_front();
        }
    };
    if (event == Case::Reset) assets.callback = resetManager;
    const auto flushPointBatch = [&] {
        CHECK(pendingPointCount == 4 && group.bound == &assets.texture);
        if (before) CHECK(!assets.calls && !sortedRun.values.probes);
        else CHECK(after && assets.calls + sortedRun.values.hits == 1);
        if (event == Case::DirectReplace)
            CHECK(assets.texture.refs == 2 && assets.replacement.refs == 2);
        if (event == Case::Replace) {
            CHECK(sameName(pendingTextureName, source.name));
            CHECK(assets.texture.refs == 2 && assets.replacement.refs == 2);
            recycle();
        }
        if (event == Case::Capacity) CHECK(assets.texture.refs == 3);
        pendingPointCount = 0;
        ++draws;
        if (event == Case::ResetBefore) resetManager();
        if (event == Case::EraseDuringDraw) recycle();
        if (event == Case::Rename || event == Case::DirectRename) {
            source.name = AsciiString{"live.dds"};
            assets.expected = "live.dds";
        }
        if (event == Case::ClearName) {
            source.name = AsciiString{""};
            assets.expected = "";
        }
    };

#define RTS_EFFECT_STREAM_IMPL
#include "particle-visit.inc"
#undef RTS_EFFECT_STREAM_IMPL
    CHECK(hasMatchingNext());
    TextureClass *texture = nullptr;
    bool accepted = false;
    const auto resolve = [&] {
#include "particle-lookup.inc"
        accepted = true;
    };
    resolve();
    CHECK(accepted == !reset);
    CHECK(texture == (event == Case::ClearName || reset ? nullptr : assets.current));
    CHECK(draws == unsigned(before || after));
    CHECK(canBatch == (event == Case::Sorting));
    if (event == Case::Capacity) CHECK(DynamicVBAccessClass::probes == 2);
    if (texture) texture->Release_Ref();
    if (group.bound) group.bound->Release_Ref();
    CHECK(assets.texture.refs == 1 && assets.replacement.refs == 1);
#if (defined(_CPPRTTI) || defined(__cpp_rtti)) && !defined(WWDEBUG) && !defined(ENABLE_WWPROFILE)
    CHECK(sortedRun.values.probes == unsigned(event != Case::ResetBefore));
    CHECK(sortedRun.values.hits == unsigned(assets.direct));
    CHECK(m_foldedTextureNames == unsigned(effectBatch && assets.direct));
    CHECK(assets.calls == unsigned(!assets.direct && event != Case::ResetBefore));
    if (assets.direct) CHECK(DynamicVBAccessClass::probes == unsigned(stage));
#else
    CHECK(assets.calls == unsigned(event != Case::ResetBefore));
#endif
    CHECK(hasMatchingNext() == (event == Case::Direct || event == Case::NoPrefix ||
        event == Case::DirectReplace || event == Case::Capacity || event == Case::Sorting));
    if (reset) CHECK(!it.stillCurrent());
    it.advance();
    CHECK(it.current() == (reset ? nullptr : &next));
    it.advance();
    const bool recycled = event == Case::EraseDuringLookup || event == Case::EraseDuringDraw || event == Case::Replace;
    CHECK(it.current() == (recycled ? &source : nullptr));
    W3DDisplay::m_assetManager = nullptr;
}
static void TestCallbacks() {
    for (unsigned capacity : {0u, 1u, 8u})
        for (Case event : {Case::Direct, Case::NoPrefix, Case::DirectRename, Case::DirectReplace,
            Case::Rename, Case::ClearName, Case::EraseDuringDraw,
            Case::EraseDuringLookup, Case::Capacity, Case::Sorting, Case::Replace, Case::ResetBefore, Case::Reset})
            for (bool micro : {false, true})
                for (bool effectBatch : {false, true}) Run(capacity, event, micro, effectBatch);
}
} // namespace VisitProbe

static void TestEmitterTail() {
    struct Storage {
        Vector3 positions[513];
        float sizes[513];
        Vector4 colors[513];
        unsigned char angles[513];
        ParticlePointArrays arrays() { return {positions, sizes, colors, angles, 512}; }
    } output, temporary;
    const auto batch = output.arrays(), scratch = temporary.arrays();
    const auto fill = [](const ParticlePointArrays &a, int i, int id) {
        const float f = float(id);
        a.positions[i] = Vector3(f, f+1, f+2);
        a.sizes[i] = f+3;
        a.colors[i] = Vector4(f+4, f+5, f+6, f+7);
        a.angles[i] = static_cast<unsigned char>(id);
    };
    const auto verify = [](const ParticlePointArrays &a, int i, int id) {
        const float f = float(id);
        CHECK(a.positions[i].X == f && a.positions[i].Y == f+1 && a.positions[i].Z == f+2);
        CHECK(a.sizes[i] == f+3);
        CHECK(a.colors[i].X == f+4 && a.colors[i].Y == f+5 &&
            a.colors[i].Z == f+6 && a.colors[i].W == f+7);
        CHECK(a.angles[i] == static_cast<unsigned char>(id));
    };
    const auto run = [&](int prefix, int inputs, int visible, bool forceFlush) {
        for (int i = 0; i <= 512; ++i) {
            fill(batch, i, -i-1);
            fill(scratch, i, -1000-i);
        }
        auto points = batch.tail(prefix);
        int count = 0;
        for (int i = 0; i < inputs; ++i) {
            if (i >= visible) continue;
            fill(points, count, i);
            if (++count == points.capacity && points.finishSpan(scratch, i+1 < inputs)) break;
        }
        CHECK(count == (visible < 512 ? visible : 512));
        for (int i = 0; i < prefix; ++i) verify(batch, i, -i-1);
        if (inputs <= 512-prefix) {
            CHECK(points.positions == batch.positions+prefix);
            verify(scratch, 0, -1000);
        }
        const int offset = (forceFlush || count > 512-prefix) ? 0 : prefix;
        points.copyTo(batch.tail(offset), count);
        for (int i = 0; i < count; ++i) verify(batch, offset+i, i);
        verify(batch, 512, -513);
        verify(scratch, 512, -1512);
    };
    run(11, 5, 5, false);      // Direct append.
    run(11, 501, 501, false);  // Exact fit.
    run(3, 509, 509, true);    // Texture or VB change, overlapping relocation.
    run(511, 2, 1, false);     // Remaining input culled after filling the tail.
    run(511, 2, 2, false);     // Spill then flush.
    run(1, 700, 700, false);   // Full independent 512-visible cap.
    run(0, 700, 700, false);   // Unbatched cap.
}
#endif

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
#ifdef _WIN64
    unsigned long long billboardId = 0;
#endif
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
#ifdef _WIN64
        capture.billboardId = LegacyBillboardSnapshot::Identity(state);
#endif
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
    {
        NativeGameRenderOwnerScope pin;
        RenderMatrix4 camera;
        Matrix4x4 packed;
        CHECK(GetGameTransformChecked(GAME_TRANSFORM_VIEW, &packed, &camera, &pin));
        const auto submit = [&](unsigned count, unsigned initialized) {
            return Submit_Native_Sorted_Quads(vertices.data(), count, sizeof(vertices[0]),
                dynamic_fvf_type, indices.data(), initialized, &camera, &pin, true);
        };
        for (unsigned count : counts) {
            CHECK(submit(count, MAX_QUAD_IB_SIZE));
            if (!owner.captures.empty())
                CheckCapture(owner.captures.back(), vertices.data(), count, indices.data());
        }
        const unsigned before = owner.failureCount;
        CHECK(!submit(2048, MAX_QUAD_IB_SIZE - 1));
        CHECK(!submit(2052, MAX_QUAD_IB_SIZE));
        CHECK(!submit(7, 12));
        CHECK(owner.failureCount == before + 3);
        CHECK(owner.captures.size() == 6 && owner.queued == 6);
        owner.sorter.Clear();
    }
    owner.queueResult = RENDER_RESULT_OUT_OF_MEMORY;
    CHECK(!SubmitParticle(vertices.data(), 4, indices.data()));
    CHECK(owner.sorter.Empty()); CHECK(scopeDepth == 0);
}
static void TestParticlePacketDeclaration() {
    ParticleOwner owner; InitParticleOwner(owner);
    const auto vertices = ParticleVertices(1);
    auto indices = ParticleIndices(1);
    const auto submit = [&](unsigned stride, unsigned format) {
        return DrawGameSortedIndexedTrianglesUP(2, vertices.data(), 4, stride,
            format, indices.data(), size_t(stride)*4, sizeof(unsigned short)*6);
    };
    for (unsigned format : {unsigned(GAME_VERTEX_XYZNDUV2), unsigned(GAME_VERTEX_XYZDUV1),
            unsigned(GAME_VERTEX_XYZNDUV2)}) {
        const unsigned stride = sizeof(vertices[0]);
        const GpuHandle texture(7, 1 + static_cast<unsigned>(owner.captures.size()));
        owner.m_gameTextures[0] = texture;
        CHECK(submit(stride, format) == RENDER_RESULT_OK);
        if (owner.captures.empty()) return;
        const NativeDrawPacket &packet = owner.captures.back().packet;
        RenderVertexLayout decoded;
        CHECK(DecodeLegacyFvfVertexLayout(format, stride, &decoded));
        CHECK(packet.vertexLayout.stride == stride && !packet.vertexLayout.preTransformed &&
            packet.vertexLayout.elementCount == decoded.elementCount && packet.textures[0] == texture);
        for (unsigned i = 0; i < RenderVertexLayout::MAX_ELEMENT_COUNT; ++i) {
            const auto &a = packet.vertexLayout.elements[i], &b = decoded.elements[i];
            CHECK(a.semantic == b.semantic && a.semanticIndex == b.semanticIndex &&
                a.format == b.format && a.byteOffset == b.byteOffset);
        }
    }
    CHECK(submit(40, dynamic_fvf_type) == RENDER_RESULT_INVALID_ARGUMENT);
    indices.back() = 4;
    CHECK(submit(44, dynamic_fvf_type) == RENDER_RESULT_INVALID_ARGUMENT);
    CHECK(owner.captures.size() == 3 && owner.queued == 3 && !scopeDepth);
    owner.sorter.Clear();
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
#ifdef RTS_TYPED_POINT_OWNER
static void TestTypedPointCommand(ParticleCommandOwner &owner, bool exact) {
    CameraClass camera;
    Initialize(owner, camera);
    Matrix4x4 identity;
    SetGameTransform(GAME_TRANSFORM_WORLD, identity);
    ShaderClass shader; SetGameShader(shader);
    TextureClass texture; SetGameTexture(0, &texture);
    const auto vertices = ParticleVertices(1);
    const auto indices = ParticleIndices(1);
    owner.directChecks = owner.virtualChecks = 0;
    {
        NativeGameRenderOwnerScope pin;
        PackedQuadCommand command;
        auto &view = command.packet.billboardView;
        const auto read = [&] { return Read_Packed_Quad_View(pin, view, &command); };
        const auto draw = [&] {
            return Submit_Native_Sorted_Quads(vertices.data(), 4, sizeof(vertices[0]),
                dynamic_fvf_type, indices.data(), 6, &view, &pin, true, &command);
        };
        CHECK(read() && view.values[14] == 3.f);
        CHECK((command.native == &owner) == exact);
        CHECK(command.ready(pin) && command.ready(pin));
        CHECK(draw() && command.ready(pin));
        CHECK(owner.queued == 1 && owner.sameView == exact);
        CHECK(owner.directChecks == (exact ? 5u : 0u));
        CHECK(owner.virtualChecks == (exact ? 0u : 5u));
        CHECK(owner.pinnedReads == (exact ? 1u : 0u) && owner.pinnedDraws == (exact ? 1u : 0u));
        CHECK(owner.reads == 1 && owner.draws == 1);

        // An intervening failure is observed at each admission. Failure
        // notification must not replay an unsuccessful typed command.
        const unsigned errors = owner.failureCount;
        owner.operational = false;
        CHECK(!command.ready(pin) && !draw() && !read());
        CHECK(owner.pinnedReads == (exact ? 2u : 0u) && owner.pinnedDraws == (exact ? 2u : 0u));
        CHECK(owner.reads == 1 && owner.draws == 1);
        CHECK(owner.failureCount == errors + 2 && owner.lastFailure == RENDER_RESULT_INVALID_ARGUMENT);
        owner.operational = true;
        owner.refuse = true;
        CHECK(!read());
        owner.refuse = false;
        CHECK(read());
        owner.refuse = true;
        CHECK(!draw());
        CHECK(owner.reads == 3 && owner.draws == 2 && owner.queued == 1);
        CHECK(owner.pinnedReads == (exact ? 4u : 0u) && owner.pinnedDraws == (exact ? 3u : 0u));
        CHECK(owner.failureCount == errors + 4 && owner.lastFailure == RENDER_RESULT_FAILED);
        CHECK(exact ? !owner.virtualChecks : !owner.directChecks);
        owner.refuse = false;
        if (exact) {
            // A different camera destination loses the direct path even
            // with the same pin and bit-identical matrix.
            RenderMatrix4 copy;
            CHECK(Read_Packed_Quad_View(pin, copy, &command));
            owner.refuse = true;
            CHECK(!Submit_Native_Sorted_Quads(vertices.data(), 4, sizeof(vertices[0]),
                dynamic_fvf_type, indices.data(), 6, &copy, &pin, true, &command));
            CHECK(owner.virtualChecks == 2 && owner.pinnedReads == 4 && owner.pinnedDraws == 3);
            CHECK(owner.failureCount == errors + 5 && owner.queued == 1);
            owner.refuse = false;
            // The compact route observes committed storage and the current
            // index range. Never retry null storage or a failed typed draw.
            CHECK(read());
            const unsigned failuresBefore = owner.failureCount;
            const unsigned pinnedBefore = owner.pinnedDraws;
            CHECK(!command.submit(nullptr, 4, indices.data(), 6));
            CHECK(!command.submit(vertices.data(), 4, nullptr, 6));
            CHECK(!command.submit(vertices.data(), 4, indices.data(), 5));
            CHECK(!command.submit(vertices.data(), 4, indices.data(), MAX_QUAD_IB_SIZE + 1));
            CHECK(owner.pinnedDraws == pinnedBefore && owner.failureCount == failuresBefore + 4);
            owner.operational = false;
            CHECK(!command.submit(vertices.data(), 4, indices.data(), 6));
            CHECK(owner.pinnedDraws == pinnedBefore + 1 && owner.failureCount == failuresBefore + 5);
            CHECK(owner.queued == 1 && owner.lastFailure == RENDER_RESULT_INVALID_ARGUMENT);
            owner.operational = true;
            owner.warm = command.warm = true;
            CHECK(read() && command.continuation == &owner.viewToken);
            owner.operational = false;
            CHECK(!command.ready(pin));
            owner.operational = true;
            ParticleShaderProbe source{123};
            owner.source = &source;
            owner.fusion = 1;
            CHECK(command.tryShader(pin, source) && !command.continuation && owner.warmShaders == 1);
            owner.source = nullptr;
            // Only a new successful bind can supply the draw. A refusal
            // consumes the view without retrying the already issued draw.
            command.continuation = &owner.viewToken;
            owner.refuse = true;
            const auto before = owner.pinnedDraws;
            CHECK(!draw() && !command.continuation && owner.warmDraws == 1);
            CHECK(owner.pinnedDraws == before + 1 && owner.queued == 1);
            CHECK(!read() && !command.continuation);
            owner.refuse = false;
        }
        owner.lastView = nullptr;
    }
    Sink sink;
    CHECK(owner.sorter.Flush(sink) == RENDER_RESULT_OK && sink.triangles.size() == 2);
    CHECK(!scopeDepth);
    currentOwner = nullptr;
}

static void TestDispatchedTexture(bool warm) {
    struct Published {
        unsigned sampled = 0;
        bool stale = false, empty = false, loseOwner = false;
        bool Acquire_Native_Texture_Pinned(NativeGameRenderOwnerScope &pin, NativeW3DTextureHandle *handle) {
            CHECK(pin.Get() == currentOwner && scopeDepth == 1);
            ++sampled;
            if (loseOwner) currentOwner->operational = false;
            if (!empty) {
                handle->resource = GpuHandle(21, sampled);
                handle->attachmentGeneration = 5;
            }
            return !stale;
        }
    } alias;
    struct Request {
        struct ScopedBillboardHint {
            Request *owner;
            explicit ScopedBillboardHint(Request *p) : owner(p) { CHECK(!owner->hint); owner->hint = true; }
            ~ScopedBillboardHint() { owner->hint = false; }
        };
        bool hint = false;
        unsigned applies = 0;
        Published *publish = nullptr, *stage = nullptr;
        PackedQuadCommand *command = nullptr;
        void Apply(unsigned index) {
            CHECK(hint && index == 0 && scopeDepth == 1 && !command->continuation);
            ++applies;
            stage = publish;
        }
    } request;
    ParticleCommandOwner owner;
    owner.warm = warm;
    currentOwner = &owner;
    {
        NativeGameRenderOwnerScope pin;
        PackedQuadCommand command;
        request.command = &command;
        const auto bind = [&] {
            return command.tryTexture(pin, request, [&] { CHECK(request.hint); return request.stage; });
        };
        CHECK(!bind() && !request.applies);
        command.warm = warm;
        command.identify(pin);
        request.publish = &alias;
        if (warm) command.continuation = &owner.viewToken;
        CHECK(bind() && !request.hint && owner.bound.index == 21 && owner.bound.generation == 1);
        CHECK((command.continuation != nullptr) == warm);
        CHECK(bind() && owner.bound.generation == 2 && alias.sampled == 2);
        request.publish = nullptr;
        CHECK(bind() && !owner.bound.index && !owner.bound.generation && alias.sampled == 2);
        request.publish = &alias;
        alias.stale = true;
        CHECK(bind() && !command.continuation && owner.failureCount == 1 && owner.textureBinds == 3);
        alias.stale = false;
        alias.empty = true;
        CHECK(bind() && !command.continuation && owner.failureCount == 2 && owner.textureBinds == 3);
        alias.empty = false;
        alias.loseOwner = true;
        CHECK(bind() && !command.continuation && owner.failureCount == 3 && owner.textureBinds == 4);
        CHECK(bind() && owner.failureCount == 4 && request.applies == 6 && alias.sampled == 5);
        owner.operational = true;
        alias.loseOwner = false;
        owner.bindResult = RENDER_RESULT_OUT_OF_MEMORY;
        CHECK(bind() && !command.continuation && owner.failureCount == 5 && owner.textureBinds == 5);
        CHECK(!request.hint && request.applies == 7 && owner.lastFailure == RENDER_RESULT_OUT_OF_MEMORY);
    }
    currentOwner = nullptr;
}

static void TestPinnedPointShader() {
    enum Case { Uninitialized, Closed, CullFailed, ClosedAfterCull, BitsFailed, Success, Fused, FuseFailed };
    for (Case event : {Uninitialized, Closed, CullFailed, ClosedAfterCull, BitsFailed, Success, Fused, FuseFailed}) {
        const bool published = event == Success || event == Fused;
        ParticleCommandOwner owner;
        ParticleShaderProbe source{123};
        source.CurrentShader = 17;
        source.ShaderDirty = true;
        owner.source = &source;
        owner.initialized = event != Uninitialized;
        owner.operational = event != Closed;
        owner.rejectCull = event == CullFailed;
        owner.loseReadiness = event == ClosedAfterCull;
        owner.rejectBits = event == BitsFailed;
        owner.fusion = event == Fused ? 1 : event == FuseFailed ? 0 : -1;
        ResetLegacyStatePublicationFailure();
        currentOwner = &owner;
        {
            NativeGameRenderOwnerScope pin;
            PackedQuadCommand command;
            CHECK(!command.tryShader(pin, source));
            command.identify(pin);
            CHECK(command.tryShader(pin, source));
            CHECK(scopeDepth == 1);
        }
        CHECK(!scopeDepth);
        CHECK(owner.shaderOrder == (event == Uninitialized ? 1u : event == Closed ? 12u :
            event == CullFailed ? 123u : event == ClosedAfterCull ? 1234u : owner.fusion >= 0 ? 6u : 12345u));
        CHECK(HasLegacyStatePublicationFailure() == !published);
        CHECK(owner.failureCount == (event == CullFailed || event == BitsFailed ? 1u : 0u));
        if (owner.failureCount) CHECK(owner.lastFailure == RENDER_RESULT_FAILED);
        CHECK(source.CurrentShader == (published ? 123u : 17u));
        CHECK(source.ShaderDirty == !published);
        currentOwner = nullptr;
    }
    ResetLegacyStatePublicationFailure();
}

static void TestTypedPointOwners() {
    ParticleCommandOwner owner;
    TestTypedPointCommand(owner, true);
    struct Alternate : ParticleCommandOwner {} alternate;
    TestTypedPointCommand(alternate, false);
    NativeGameRenderOwnerScope unbound;
    PackedQuadCommand command;
    CHECK(!Read_Packed_Quad_View(unbound, command.packet.billboardView, &command));
    CHECK(!command.native && !command.ready(unbound));
}
#endif

static void TestPinnedBillboardCommands(bool stream) {
    struct PinnedOwner : ParticleOwner {
        mutable unsigned probes = 0;
        bool IsReadyForRendering() const override {
            ++probes;
            CHECK(scopeDepth == 1);
            return operational;
        }
    } owner;
    InitParticleOwner(owner);
    const auto vertices = ParticleVertices(1);
    const auto indices = ParticleIndices(1);
    Matrix4x4 packed;
    RenderMatrix4 camera;
    {
        NativeGameRenderOwnerScope pin;
        const auto draw = [&]() {
            return Submit_Native_Sorted_Quads(vertices.data(), 4, sizeof(vertices[0]),
                dynamic_fvf_type, indices.data(), 6, &camera, &pin, stream);
        };
        const unsigned before = owner.probes;
        CHECK(GetGameTransformChecked(GAME_TRANSFORM_VIEW, &packed, &camera, &pin));
        CHECK(draw());
        CHECK(owner.probes == before + 2 && owner.queued == 1);
        // A pin protects lifetime only. The next operations must observe an
        // intervening failure without admitting geometry or changing output.
        const unsigned failuresBefore = owner.failureCount;
        owner.operational = false;
        camera.values[12] = 19.f;
        CHECK(!GetGameTransformChecked(GAME_TRANSFORM_VIEW, &packed, &camera, &pin));
        CHECK(camera.values[12] == 19.f);
        CHECK(!draw());
        CHECK(owner.failureCount == failuresBefore + 2);
        CHECK(owner.probes == before + 4 && owner.queued == 1);
#if defined(_M_X64) || defined(__x86_64__)
        CHECK(!Read_Packed_Quad_View(pin, camera));
        CHECK(owner.failureCount == failuresBefore + 3 && owner.probes == before + 5);
        owner.operational = true;
        RenderMatrix4 raw;
        CHECK(Read_Packed_Quad_View(pin, raw));
        CHECK(GetGameTransformChecked(GAME_TRANSFORM_VIEW, &packed, &camera, &pin));
        CHECK(owner.probes == before + 7 && !std::memcmp(raw.values, camera.values, sizeof(raw.values)));
#endif
        CHECK(scopeDepth == 1);
    }
    CHECK(scopeDepth == 0);
    currentOwner = nullptr;
}
static void TestBillboardViewSnapshot(bool stream) {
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
        if (stream) {
            NativeGameRenderOwnerScope pin;
            return Submit_Native_Sorted_Quads(vertices.data(), 4, sizeof(vertices[0]),
                dynamic_fvf_type, indices.data(), 6, &camera, &pin, true);
        }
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
#if defined(_WIN64)
static void TestBillboardShaderTransitions() {
    const Vector3 positions[] = {{1.f, 2.f, 5.f}, {-2.f, 0.f, 5.f}};
    const Vector4 colors[] = {{.5f, .25f, .4f, .8f}, {1.f, .3f, .6f, .4f}};
    const float sizes[] = {1.25f, .6f};
    const unsigned char angles[] = {0, 0};
    const Vector4 offsets[][4] = {{{-1, -1, 0, 0}, {-1, 1, 0, 0}, {1, 1, 0, 0}, {1, -1, 0, 0}}};
    const Vector2 uv[4] = {{0,0}, {0,1}, {1,1}, {1,0}};
    const auto indices = ParticleIndices(2);
    // LEQUAL, color writes, modulated gradient, texture and no culling.
    const unsigned common = 3U | (1U << 4) | (1U << 10) | (1U << 16);
    const unsigned additive = common | (1U << 14) | (1U << 5);
    const unsigned alpha = common | (2U << 14) | (5U << 5);
    const unsigned shaders[] = {additive, alpha, additive, alpha};
    const auto render = [&](bool snapshot, bool stream, Sink &sink) {
        ParticleOwner owner; InitParticleOwner(owner);
        Matrix4x4 view, identity;
        view[0][1] = -0.5f;
        view[2][3] = 35.0f;
        SetGameTransform(GAME_TRANSFORM_VIEW, view);
        for (unsigned shader : shaders) {
            NativeGameRenderOwnerScope pin;
            Matrix4x4 packed;
            RenderMatrix4 camera;
            CHECK(GetGameTransformChecked(GAME_TRANSFORM_VIEW, &packed, &camera, &pin));
            CHECK(packed[0][1] == -0.5f && packed[2][3] == 35.0f);
            const unsigned before = owner.commands;
            if (!snapshot) SetGameTransform(GAME_TRANSFORM_VIEW, identity);
            CHECK(TryTrackNativeShaderBits(shader, true));
            auto vertices = ParticleVertices(2);
            Pack_Particle_Quad_Vertices(reinterpret_cast<unsigned char *>(vertices.data()),
                2, packed, positions, colors, sizes, angles, offsets, uv,
                stream ? camera.values : nullptr);
            CHECK(Submit_Native_Sorted_Quads(vertices.data(), 8, sizeof(vertices[0]),
                dynamic_fvf_type, indices.data(), 12, snapshot ? &camera : nullptr,
                snapshot ? &pin : nullptr, stream));
            if (!snapshot) SetGameTransform(GAME_TRANSFORM_VIEW, packed);
            CHECK(owner.commands == before + (snapshot ? 1U : 3U));
            if (!owner.captures.empty()) {
                const auto &state = owner.captures.back().state;
                CHECK(state.pipeline.shaderBits == shader);
                CHECK(state.constants.view.values[14] == 0.0f);
                CHECK(state.constants.lights[0].enabled && state.constants.fog.density == .125f);
            }
        }
        CHECK(owner.captures.size() == 4 && owner.failureCount == 0);
        if (owner.captures.size() == 4) {
            const auto &c = owner.captures;
            CHECK(c[0].billboardId == c[2].billboardId && c[1].billboardId == c[3].billboardId);
            CHECK(snapshot ? (c[0].billboardId && c[1].billboardId &&
                c[0].billboardId != c[1].billboardId) : (!c[0].billboardId && !c[1].billboardId));
        }
        CHECK(owner.sorter.Flush(sink) == RENDER_RESULT_OK);
        currentOwner = nullptr;
    };
    Sink ordinary, snapshot, streamed;
    render(false, false, ordinary);
    render(true, false, snapshot);
    render(true, true, streamed);
    CHECK(ordinary.triangles.size() == 16 && SameStream(ordinary.triangles, snapshot.triangles));
    CHECK(SameStream(ordinary.triangles, streamed.triangles));
}

static void TestBillboardShaderReuse() {
    const unsigned common = 3u | (1u << 4) | (1u << 10) | (1u << 16);
    const unsigned additive = common | (1u << 14) | (1u << 5);
    const unsigned alpha = common | (2u << 14) | (5u << 5);
    RenderMatrix4 camera;
    LegacyMaterialState material;
    LegacyBillboardPipeline proof;
    const auto publish = [&](unsigned bits, bool winding, bool reused) {
        CHECK(TryTrackNativeShaderBits(bits, winding));
        CHECK(!proof.Current(material)); // Every publication invalidates prior revisions.
        CHECK(proof.Capture() && proof.ShaderBits() == bits);
        CHECK(proof.ReusedShaderPublication() == reused);
    };
    const auto snapshot = [&]() -> unsigned long long {
        LegacyBillboardSnapshot lease;
        const auto *live = proof.Current(material);
        const auto *state = lease.TryAcquire(camera);
        CHECK(live && state);
        if (!live || !state) return 0;
        // The retained packet must agree even in unused stages and padding.
        CHECK(!std::memcmp(&state->pipeline, live, sizeof(*live)));
        return LegacyBillboardSnapshot::Identity(*state);
    };
    const auto prime = [&]() {
        ResetTrackedLegacyState();
        SeedTrackedLegacyPipelineState();
        publish(additive, true, false);
        const auto first = snapshot();
        publish(alpha, true, false);
        const auto second = snapshot();
        CHECK(first && second && first != second);
        return first;
    };
    // The native title sets front-face orientation on every Apply, even
    // between two ordinary shaders with exactly the same winding.
    const auto nativeFirst = prime();
    for (unsigned i = 0; i != 8; ++i) {
        TrackNativeFrontFaceIfValid(true);
        CHECK(!proof.Current(material));
        CHECK(proof.Capture() && !proof.ReusedShaderPublication());
        publish((i & 1) ? alpha : additive, true, true);
        const auto active = snapshot();
        CHECK(active && ((active == nativeFirst) == !(i & 1)));
    }

    const auto first = prime();
    publish(additive, true, true);
    CHECK(snapshot() == first);
    publish(alpha, true, true);
    publish(additive, false, false); // Same bits, different winding.
    CHECK(proof.Current(material) && !proof.Current(material)->rasterizer.frontCounterClockwise);
    CHECK(snapshot() != first);

    // Vary every detail color operation and all four detail alpha modes.
    // The return must restore both combiners, depth, fog and gradient flags.
    for (unsigned i = 0; i <= 12; ++i) {
        ResetTrackedLegacyState();
        SeedTrackedLegacyPipelineState();
        const unsigned varied = (additive & ~(7u << 10)) | ((i % 6) << 10) |
            (i << 20) | ((i & 3u) << 24) | ((i & 3u) << 8) |
            ((i & 1u) ? (1u << 13) | (1u << 3) : 0u);
        publish(varied, true, false);
        const auto initial = snapshot();
        publish(alpha, true, false);
        CHECK(snapshot() != initial);
        publish(varied, true, true);
        CHECK(snapshot() == initial);
    }

    const auto breakRun = [&](auto edit) {
        prime();
        edit();
        publish(additive, true, false);
        CHECK(snapshot());
    };
    breakRun([] { SeedTrackedLegacyPipelineState(); });
    breakRun([] { TrackLegacyShaderBits(123u); });
    breakRun([] { TrackLegacyShaderBits(0xffffffffu); });
    breakRun([] { TrackNativeFrontFaceIfValid(false); });
    breakRun([] { TrackNativeFrontFaceIfValid(false); TrackNativeFrontFaceIfValid(true); });
    breakRun([] { TrackLegacyVertexProgram(RENDER_LEGACY_VERTEX_TREES); TrackNativeFrontFaceIfValid(true); });
    breakRun([] { TrackLegacyVertexProgram(RENDER_LEGACY_VERTEX_TREES); });
    breakRun([] { TrackValidatedLegacyVertexMaterial(LegacyVertexMaterialState()); });
    breakRun([&] { CHECK(TryTrackNativeShaderBits(common | (1u << 14), true)); });
    breakRun([&] { CHECK(TryTrackNativeShaderBits(alpha | (1u << 18), true)); });
    const auto *tested = proof.Current(material);
    CHECK(tested && !tested->alphaTestEnable && tested->alphaReference == 0x60u &&
        tested->alphaFunction == RENDER_COMPARE_GREATER_EQUAL);

    prime();
    MarkLegacyStatePublicationFailure();
    CHECK(TryTrackNativeShaderBits(additive, true) && !proof.Capture());
    ResetLegacyStatePublicationFailure();
    CHECK(proof.Capture() && !proof.ReusedShaderPublication());
    CHECK(snapshot());

    // Shader reuse must not implicitly reuse independent material constants.
    const auto previous = prime();
    material.specularPower = 9.f;
    TrackLegacyMaterial(material);
    publish(additive, true, true);
    CHECK(snapshot() != previous);
    material = LegacyMaterialState();

    // Replacing a complete pipeline can preserve its bits while changing
    // the final stage. Never use its edited shader fields as a decode.
    prime();
    LegacyPipelineState changed;
    CHECK(GetTrackedLegacyPipelineState(&changed));
    changed.textureStages[LEGACY_TEXTURE_STAGE_COUNT-1].sampler.maximumMipLevel = 7;
    changed.depthStencil.depthWrite = true;
    TrackLegacyPipelineState(changed);
    CHECK(proof.Capture() && snapshot());
    publish(additive, true, false);
    publish(alpha, true, false);
    const auto *restored = proof.Current(material);
    CHECK(restored && !restored->depthStencil.depthWrite &&
        restored->textureStages[LEGACY_TEXTURE_STAGE_COUNT-1].sampler.maximumMipLevel == 7);
    CHECK(snapshot());
    CHECK(!TryTrackNativeShaderBits(0xffffffffu, false));
    CHECK(proof.Current(material));

    prime();
    {
        LegacyBillboardSnapshot held;
        const auto *outer = held.TryAcquire(camera);
        CHECK(outer && outer->pipeline.shaderBits == alpha);
        publish(additive, true, false);
        CHECK(outer && outer->pipeline.shaderBits == alpha);
        ResetTrackedLegacyState();
        CHECK(outer && outer->pipeline.shaderBits == alpha);
    }
    SeedTrackedLegacyPipelineState();
    publish(alpha, true, false);
    CHECK(snapshot());
    ResetTrackedLegacyState();
}

static void TestBillboardBitComparisons() {
    ResetTrackedLegacyState();
    SeedTrackedLegacyPipelineState();
    LegacyBillboardPipeline proof;
    CHECK(proof.Capture());
    LegacyMaterialState material;
    const RenderMatrix4 identity;
    const unsigned negativeZero = 0x80000000u;
    for (unsigned i = 0; i < 16; ++i) {
        RenderMatrix4 other;
        std::memcpy(&other.values[i], &negativeZero, sizeof(negativeZero));
        CHECK(!MatchesTrackedBillboardView(other));
        CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, other.values));
        CHECK(!MatchesTrackedBillboardView(identity) && MatchesTrackedBillboardView(other));
        CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, identity.values));
        CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, other.values));
        CHECK(!proof.Current(material));
        CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, identity.values));
        CHECK(proof.Current(material));
    }
    RenderMatrix4 camera;
    unsigned bits = 0x7fc01234u;
    std::memcpy(&camera.values[11], &bits, sizeof(bits));
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, camera.values));
    CHECK(MatchesTrackedBillboardView(camera));
    ++bits;
    std::memcpy(&camera.values[11], &bits, sizeof(bits));
    CHECK(!MatchesTrackedBillboardView(camera));
    for (float *member : {&material.diffuse.z, &material.ambient.w, &material.specular.y,
        &material.emissive.x, &material.specularPower}) {
        const float saved = *member;
        std::memcpy(member, &negativeZero, sizeof(negativeZero));
        CHECK(!proof.Current(material));
        TrackLegacyMaterial(material);
        CHECK(proof.Current(material));
        *member = saved;
        CHECK(!proof.Current(material));
        TrackLegacyMaterial(material);
    }
    ResetTrackedLegacyState();
}

static void TestBillboardLeaseLifetime() {
    ParticleOwner owner; InitParticleOwner(owner);
    const auto vertices = ParticleVertices(1);
    const auto indices = ParticleIndices(1);
    RenderMatrix4 camera;
    CHECK(GetTrackedLegacyTransform(LEGACY_TRANSFORM_VIEW, &camera));
    const auto submit = [&]() -> unsigned long long {
        if (!Submit_Native_Sorted_Quads(vertices.data(), 4, sizeof(vertices[0]),
            dynamic_fvf_type, indices.data(), 6, &camera)) {
            CHECK(false);
            return 0;
        }
        return owner.captures.back().billboardId;
    };
    const auto first = submit();
    CHECK(first != 0 && submit() == first);
    LegacyTextureStageState stage;
    stage.sampler.maximumMipLevel = 7;
    CHECK(TrackLegacyTextureStage(LEGACY_TEXTURE_STAGE_COUNT - 1, stage));
    const auto changed = submit();
    CHECK(changed && changed != first);
    CHECK(TrackLegacyTexturePresence(LEGACY_TEXTURE_STAGE_COUNT - 1, true));
    const auto present = submit();
    CHECK(present && present != changed);
    const float values[] = { 2.f, 4.f, 6.f, 8.f };
    CHECK(TrackLegacyPixelShaderConstants(LEGACY_PIXEL_CONSTANT_COUNT - 1, values, 1));
    const auto constants = submit();
    CHECK(constants && constants != present);
    {
        LegacyBillboardSnapshot outer;
        const auto *held = outer.TryAcquire(camera);
        CHECK(held && LegacyBillboardSnapshot::Identity(*held) == constants);
        ResetTrackedLegacyState();
        SeedTrackedLegacyPipelineState();
        camera.values[12] = 7.f;
        CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, camera.values));
        CHECK(submit() == 0); // A nested draw must take the ordinary value path.
        CHECK(held && LegacyBillboardSnapshot::Identity(*held) == constants &&
            held->constants.pixelShaderConstants[LEGACY_PIXEL_CONSTANT_COUNT - 1].w == 8.f);
    }
    const auto reset = submit();
    CHECK(reset && reset != constants);
    Sink sink;
    CHECK(owner.sorter.Flush(sink) == RENDER_RESULT_OK);
    CHECK(owner.captures.size() == 7 && sink.triangles.size() == 14);
    // Equal depth can permute ties. Verify the multiplicities after all
    // producer slots were overwritten and the owner's tracker was reset.
    unsigned sampled = 0, presentCount = 0, constantCount = 0;
    for (const Triangle &triangle : sink.triangles) {
        const auto &s = triangle.state;
        sampled += s.pipeline.textureStages[LEGACY_TEXTURE_STAGE_COUNT - 1].sampler.maximumMipLevel == 7;
        presentCount += (s.texturePresenceMask >> (LEGACY_TEXTURE_STAGE_COUNT - 1)) & 1U;
        constantCount += s.constants.pixelShaderConstants[LEGACY_PIXEL_CONSTANT_COUNT - 1].w == 8.f;
        CHECK(s.constants.view.values[12] == 0.f);
    }
    CHECK(sampled == 6 && presentCount == 4 && constantCount == 2);
    currentOwner = nullptr;
}
#endif
#if defined(_WIN64)
// Model only the title objects. The extracted resume code consults the real
// renderer tracker, including world, view, mapper reset and failure history.
namespace ResumeProbe {
using BatchGuardProbe::TextureClass;
using BatchGuardProbe::MeshBuilderClass;
struct NativeW3D2 : FixtureOwner {
    bool borrowed = false, open = true, pending = false;
    bool CanReuseParticlePublication() const { return operational && !pending; }
    unsigned long long sequence = 5;
    GameRenderTargetKind target = GAME_RENDER_TARGET_BACK_BUFFER;
    const NativeW3D2 &Resources() const { return *this; }
    const NativeW3D2 &Renderer() const { return *this; }
    bool IsOwnerThread() const { return correctThread; }
    bool IsFrameOpen() const { return open; }
    bool IsAttachedToBorrowedBackend() const { return borrowed; }
    unsigned long long CurrentThreadedFrameSequence() const { return sequence; }
    GameRenderTargetKind ActiveRenderTargetKind() const override { return target; }
};
struct WW3D { static bool Is_Coloring_Enabled() { return false; } };
struct ShaderClass { static bool Is_Backface_Culling_Inverted() { return false; } };
struct VertexMaterialClass {
    virtual ~VertexMaterialClass() = default;
    LegacyVertexMaterialState data;
    int mapper = -1;
    const LegacyMaterialState &Get_Renderer_Material_State() const { return data.material; }
    bool Get_Lighting() const { return data.lightingEnable; }
    auto Get_Ambient_Color_Source() const { return data.ambientMaterialSource; }
    auto Get_Diffuse_Color_Source() const { return data.diffuseMaterialSource; }
    auto Get_Emissive_Color_Source() const { return data.emissiveMaterialSource; }
    unsigned Get_UV_Source(unsigned i) const { return data.textureCoordinateIndex[i]; }
    const auto &Particle_UV_Sources() const { return data.textureCoordinateIndex; }
    bool Peek_Mapper(int i) const { return mapper == i; }
};
struct PointGroupClass {
    struct SortedBillboardRun {
        LegacyBillboardPipeline pipeline;
        bool ready = false;
        unsigned resumeAttempts = 0;
    };
};
#include "particle-resume.inc"

#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
static void TestBillboardStages() {
    VertexMaterialClass material;
    LegacyTextureStageState stages[LEGACY_TEXTURE_STAGE_COUNT];
    auto &uv = material.data.textureCoordinateIndex;
    for (unsigned i = 0; i < LEGACY_TEXTURE_STAGE_COUNT; ++i) {
        uv[i] = stages[i].textureCoordinateIndex = (3 * i + 1) % LEGACY_TEXTURE_STAGE_COUNT;
        // Neither disabled stages nor unrelated combiner settings are special.
        stages[i].colorArgument0Complement = (i & 1) != 0;
        stages[i].bumpEnvironmentMatrix00 = -0.f;
    }
    const auto matches = [&] {
        return rts::quad::MatchesBillboardStages(material, stages, material.Particle_UV_Sources());
    };
    CHECK(matches());
    for (unsigned i = 0; i < LEGACY_TEXTURE_STAGE_COUNT; ++i) {
        auto &s = stages[i];
        material.mapper = static_cast<int>(i);
        CHECK(!matches());
        material.mapper = -1;
        uv[i] ^= 0x80000000U;
        CHECK(!matches());
        s.textureCoordinateIndex = uv[i];
        CHECK(matches()); // This check compares selectors. Range validation is separate.
        uv[i] ^= 0x80000000U;
        s.textureCoordinateIndex = uv[i];
        for (bool *flag : {&s.cameraSpacePosition, &s.cameraSpaceNormal,
                &s.cameraSpaceReflectionVector, &s.textureTransformEnable, &s.projectedCoordinates}) {
            *flag = true;
            CHECK(!matches());
            *flag = false;
        }
        s.textureTransformCount = 0x80000000U;
        CHECK(!matches());
        s.textureTransformCount = 0;
        CHECK(matches());
    }
}
#endif

static void TestPublicationLane() {
    ResetTrackedLegacyState();
    SeedTrackedLegacyPipelineState();
    NativeW3D2 owner;
    VertexMaterialClass material;
    material.data.textureStageResetMask = 15;
    TrackValidatedLegacyVertexMaterial(material.data);
    CHECK(TryTrackNativeShaderBits(123U, true));
    ParticlePublicationLane lane;
    CHECK(!lane.CanHintSampler(&owner));
    lane.quadStream = true;
    CHECK(lane.CanHintSampler(&owner) && !lane.CanHintSampler(nullptr));
    owner.borrowed = true; CHECK(!lane.CanHintSampler(&owner)); owner.borrowed = false;
    owner.open = false; CHECK(!lane.CanHintSampler(&owner)); owner.open = true;
    owner.operational = false; CHECK(!lane.CanHintSampler(&owner)); owner.operational = true;
    owner.pending = true; CHECK(!lane.CanHintSampler(&owner)); owner.pending = false;
    CHECK(lane.CanHintSampler(&owner));
    const auto accepts = [&] { return lane.ReuseShader(&owner, 123U, material.data.material); };
    CHECK(lane.ReuseMaterial(&owner, &material));
    CHECK(!accepts());
    lane.PublishShader(&owner, 123U);
    CHECK(accepts());
    CHECK(!lane.ReuseShader(&owner, 124U, material.data.material));
    owner.borrowed = true; CHECK(!accepts()); owner.borrowed = false;
    owner.correctThread = false; CHECK(!accepts()); owner.correctThread = true;
    owner.operational = false; CHECK(!accepts()); owner.operational = true;
    owner.pending = true;
    CHECK(!accepts() && !lane.ReuseMaterial(&owner, &material));
    owner.pending = false;
    ++owner.sequence; CHECK(!accepts()); --owner.sequence;
    material.mapper = 1; CHECK(!lane.ReuseMaterial(&owner, &material)); material.mapper = -1;
    material.data.material.specularPower = 2.0f;
    CHECK(!accepts() && !lane.ReuseMaterial(&owner, &material));
    TrackValidatedLegacyVertexMaterial(material.data);
    CHECK(lane.ReuseMaterial(&owner, &material) && !accepts());
    CHECK(TryTrackNativeShaderBits(123U, true));
    lane.PublishShader(&owner, 123U);
    CHECK(accepts());
    LegacyTextureStageState stage;
    CHECK(GetTrackedLegacyTextureStage(0, &stage));
    stage.colorOperation = stage.colorOperation == RENDER_TEXTURE_OP_MODULATE ?
        RENDER_TEXTURE_OP_DISABLE : RENDER_TEXTURE_OP_MODULATE;
    CHECK(TrackLegacyTextureStage(0, stage));
    CHECK(!accepts()); // Same shader bits, different combiner.
    CHECK(TryTrackNativeShaderBits(123U, true));
    lane.PublishShader(&owner, 123U);
    MarkLegacyStatePublicationFailure();
    CHECK(!lane.CanHintSampler(&owner));
    CHECK(!accepts() && !lane.ReuseMaterial(&owner, &material));
    lane.PublishShader(&owner, 123U);
    ResetLegacyStatePublicationFailure();
    CHECK(!accepts());
    material.data.material.specularPower = (std::numeric_limits<float>::infinity)();
    TrackValidatedLegacyVertexMaterial(material.data);
    CHECK(!lane.ReuseMaterial(&owner, &material));
    ResetTrackedLegacyState();
}

static void TestAfterStreak() {
    ResetTrackedLegacyState();
    SeedTrackedLegacyPipelineState();
    NativeW3D2 owner;
    VertexMaterialClass material;
    TextureClass texture;
    RenderMatrix4 view;
    view.values[13] = -3.0f;
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, view.values));
    material.data.textureStageResetMask = 15;
    material.data.diffuseMaterialSource = RENDER_MATERIAL_SOURCE_COLOR1;
    TrackValidatedLegacyVertexMaterial(material.data);
    CHECK(TryTrackNativeShaderBits(123U, true));
    const auto frame = Active_Particle_Frame(&owner);
    CHECK(frame == 5);
    PointGroupClass::SortedBillboardRun run;
    const auto resume = [&] {
        return Resume_After_Streak(run, &owner, &material, &texture, view, frame);
    };
    CHECK(resume());
    CHECK(run.ready && run.resumeAttempts == 1 && run.pipeline.Current(material.data.material));
    run.ready = false;
    // GET_VIEW and the following readiness check can service completions.
    ++owner.sequence; CHECK(!resume()); --owner.sequence;
    owner.correctThread = false; CHECK(!resume()); owner.correctThread = true;
    owner.borrowed = true; CHECK(!resume()); owner.borrowed = false;
    owner.open = false; CHECK(!resume()); owner.open = true;
    owner.target = GAME_RENDER_TARGET_TEXTURE; CHECK(!resume());
    owner.target = GAME_RENDER_TARGET_BACK_BUFFER;
    struct Foreign : NativeW3D2 {} foreign;
    CHECK(!Active_Particle_Frame(&foreign) && !Active_Particle_Frame(nullptr));
    CHECK(!Resume_After_Streak(run, &owner, &material, &texture, view, 0));
    BatchGuardProbe::ChangingTexture changing;
    CHECK(!Resume_After_Streak(run, &owner, &material, &changing, view, frame));
    CHECK(changing.calls == 0);
    texture.initialized = false; CHECK(!resume()); texture.initialized = true;
    texture.procedural = true; CHECK(!resume()); texture.procedural = false;
    material.mapper = 3; CHECK(!resume()); material.mapper = -1;
    material.data.lightingEnable = true; CHECK(!resume()); material.data.lightingEnable = false;
    material.data.textureCoordinateIndex[1] = 2; CHECK(!resume());
    material.data.textureCoordinateIndex[1] = 1;
    LegacyTextureStageState stage;
    CHECK(GetTrackedLegacyTextureStage(1, &stage));
    stage.textureTransformEnable = true;
    stage.textureTransformCount = 3;
    stage.projectedCoordinates = true;
    CHECK(TrackLegacyTextureStage(1, stage));
    CHECK(!resume());
    CHECK(GetTrackedLegacyTextureStage(1, &stage) && stage.projectedCoordinates);
    TrackValidatedLegacyVertexMaterial(material.data);
    material.data.material.specularPower = 2.0f;
    CHECK(!resume());
    material.data.material.specularPower = (std::numeric_limits<float>::infinity)();
    TrackValidatedLegacyVertexMaterial(material.data);
    CHECK(!resume());
    material.data.material.specularPower = 2.0f;
    TrackValidatedLegacyVertexMaterial(material.data);
    RenderMatrix4 changed;
    changed.values[12] = 7.0f;
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, changed.values));
    CHECK(!resume());
    changed.setIdentity();
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, changed.values));
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, changed.values));
    CHECK(!resume());
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, view.values));
    MarkLegacyStatePublicationFailure();
    CHECK(!resume() && HasLegacyStatePublicationFailure());
    ResetLegacyStatePublicationFailure();
    CHECK(!run.ready && run.resumeAttempts == 1);
    CHECK(resume() && run.ready && run.resumeAttempts == 2);
    // A streak can leave modified combiners even with matching shader bits.
    CHECK(GetTrackedLegacyTextureStage(0, &stage));
    const auto original = stage.colorOperation;
    stage.colorOperation = original == RENDER_TEXTURE_OP_MODULATE ?
        RENDER_TEXTURE_OP_DISABLE : RENDER_TEXTURE_OP_MODULATE;
    CHECK(TrackLegacyTextureStage(0, stage));
    run.ready = false;
    CHECK(resume() && run.pipeline.ShaderBits() == 123U);
    CHECK(TryTrackNativeShaderBits(run.pipeline.ShaderBits(), true));
    CHECK(GetTrackedLegacyTextureStage(0, &stage) && stage.colorOperation == original);
    ResetTrackedLegacyState();
}
}
#endif

#if defined(_WIN64) && defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
namespace EmitterProbe {
static bool IsNativeGameRenderOwnerPinnedByCurrentThread() { return scopeDepth != 0; }
static IGameRenderClientNativeOwner *GetGameRenderClientNativeOwner() { return currentOwner; }
// Real facade methods, with observable buffer reads and a modeled typed
// owner. The index admission may replace vertex data before it is fetched.
enum { BUFFER_TYPE_DYNAMIC_SORTING = 3 };
static bool expectPinnedReads;
struct DynamicIBAccessClass {
    unsigned short bytes[3] = {0, 1, 2};
    unsigned Get_Index_Count() const { return 3; }
    unsigned Get_Type() const { return BUFFER_TYPE_DYNAMIC_SORTING; }
    bool Is_Valid() const { return true; }
    const unsigned short *Get_Sorted_Index_Data() const {
        CHECK(scopeDepth == (expectPinnedReads ? 1U : 0U)); return bytes;
    }
    unsigned Get_Index_Buffer_Offset() const { return 8; }
};
struct DynamicVBAccessClass {
    VertexFormatXYZNDUV2 first[3] = {}, second[3] = {};
    const void *data = first;
    mutable unsigned reads = 0;
    unsigned Get_Type() const { return BUFFER_TYPE_DYNAMIC_SORTING; }
    unsigned Get_Vertex_Stride() const { return sizeof(first[0]); }
    unsigned Get_Vertex_Count() const { return 3; }
    const DynamicVBAccessClass &FVF_Info() const { return *this; }
    unsigned Get_FVF() const { return dynamic_fvf_type; }
    bool Is_Valid() const { return true; }
    const void *Get_Sorted_Vertex_Data() const {
        CHECK(scopeDepth == (expectPinnedReads ? 1U : 0U)); ++reads; return data;
    }
    unsigned Get_Vertex_Buffer_Offset() const { return 44; }
};
static unsigned fallback = 0;
static bool SetGameIndexBuffer(const DynamicIBAccessClass &, unsigned short base) {
    CHECK(!base); ++fallback; return true;
}
static bool SetGameVertexBuffer(const DynamicVBAccessClass &) { ++fallback; return true; }
struct NativeW3D2 : FixtureOwner {
    ThreadedRenderOwnerView bindView;
    DynamicVBAccessClass vb;
    bool rejectIndex = false, rejectVertex = false;
    unsigned indices = 0, vertices = 0, draws = 0, bindings = 0;
    unsigned pinnedBindings = 0;
    mutable unsigned directReadiness = 0, virtualReadiness = 0;
    RenderResult bindResult = RENDER_RESULT_OK;
    bool IsReadyForPinnedRendering() const {
        CHECK(scopeDepth == 1); ++directReadiness; return operational;
    }
    bool IsReadyForRendering() const override {
        ++virtualReadiness; return operational;
    }
    GameRenderHandle bound = {};
    RenderMatrix4 camera;
    RenderResult BindGameSortedIndex(const unsigned short *data, unsigned count) {
        CHECK(scopeDepth == 1 && data[2] == 2 && count == 3);
        if (rejectIndex) return RENDER_RESULT_INVALID_ARGUMENT;
        ++indices;
        vb.data = vb.second;
        return RENDER_RESULT_OK;
    }
    RenderResult BindGameSortedVertex(const void *data, unsigned count, unsigned stride, unsigned fvf) {
        CHECK(scopeDepth == 1 && data == vb.second && count == 3 &&
            stride == sizeof(VertexFormatXYZNDUV2) && fvf == dynamic_fvf_type);
        if (rejectVertex) return RENDER_RESULT_OUT_OF_MEMORY;
        ++vertices;
        return RENDER_RESULT_OK;
    }
    RenderResult SetGameViewMatrix(const RenderMatrix4 &view) {
        CHECK(scopeDepth == 1); camera = view; return RENDER_RESULT_OK;
    }
    RenderResult DrawGameSortedStreak(const GameBoundingSphere &sphere, unsigned tris, unsigned verts) {
        CHECK(scopeDepth == 1 && tris == 1 && verts == 3 && sphere.centerX == 9.f &&
            sphere.centerY == -7.f && sphere.centerZ == 4.f && sphere.radius == 3.f);
        ++draws; return queueResult;
    }
    RenderResult BindGameTexture(unsigned stage, GameRenderHandle handle) override {
        CHECK(stage == 0 && scopeDepth == 1);
        ++bindings; bound = handle; return bindResult;
    }
    unsigned effectBindings = 0;
    RenderResult BindPinnedTexture(unsigned stage, GameRenderHandle handle, bool effect,
        const ThreadedRenderOwnerView **next) {
        if (effect) ++effectBindings;
        ++pinnedBindings;
        const auto result = IsReadyForPinnedRendering() ? BindGameTexture(stage, handle) : RENDER_RESULT_INVALID_ARGUMENT;
        if (next) *next = effect && result == RENDER_RESULT_OK ? &bindView : nullptr;
        return result;
    }
};
struct TextureBaseClass;
static TextureBaseClass *published;
static TextureBaseClass *GetPublishedTextureStage(unsigned stage) {
    CHECK(stage == 0); return published;
}
struct TextureBaseClass {
    TextureBaseClass *alias = nullptr;
    unsigned applies = 0, sampled = 0;
    bool stale = false, invalidate = false;
    void Apply(unsigned stage) {
        CHECK(stage == 0 && scopeDepth == 1);
        ++applies; published = alias;
    }
    bool Acquire_Native_Texture_Pinned(NativeGameRenderOwnerScope &pin,
        NativeW3DTextureHandle *handle) {
        CHECK(scopeDepth == 1 && pin.Get() == currentOwner);
        ++sampled;
        if (invalidate) currentOwner->operational = false;
        handle->resource = GpuHandle(17, 8);
        handle->attachmentGeneration = 5;
        return !stale;
    }
    bool Acquire_Native_Texture(NativeW3DTextureHandle *) { CHECK(false); return false; }
};
static GameRenderHandle ToGameHandle(const NativeW3DTextureHandle &texture) {
    return {texture.resource.index(), texture.resource.generation()};
}
void SetGameTexturePinned(NativeGameRenderOwnerScope &, unsigned int, TextureBaseClass *,
    const ThreadedRenderOwnerView ** = nullptr);
#include "emitter-commands.inc"

static void TestCommands(bool packed) {
    fallback = 0;
    expectPinnedReads = packed;
    const auto bind = packed ? &EmitterProbe::SetPackedEmitterBuffers : &EmitterProbe::SetGameEmitterBuffers;
    NativeW3D2 owner;
    currentOwner = &owner;
    DynamicIBAccessClass ib;
    Matrix4x4 view;
    view[2][3] = 42.f;
    EmitterProbe::SetGameEmitterTransform(GAME_TRANSFORM_VIEW, view);
    CHECK(owner.camera.values[14] == 42.f);
    owner.rejectIndex = true;
    CHECK(!bind(ib, owner.vb));
    CHECK(owner.indices == 0 && owner.vb.reads == 0 && owner.failureCount == 1);
    owner.rejectIndex = false; owner.rejectVertex = true;
    CHECK(!bind(ib, owner.vb));
    CHECK(owner.indices == 1 && owner.vertices == 0 && owner.failureCount == 2);
    CHECK(owner.lastFailure == RENDER_RESULT_OUT_OF_MEMORY);
    owner.rejectVertex = false;
    CHECK(bind(ib, owner.vb));
    CHECK(owner.indices == 2 && owner.vertices == 1 && fallback == 0);
    const GameBoundingSphere sphere(9.f, -7.f, 4.f, 3.f);
    EmitterProbe::DrawGameEmitterStreak(sphere, 1, 3);
    owner.operational = false;
    EmitterProbe::DrawGameEmitterStreak(sphere, 1, 3);
    CHECK(owner.draws == 1 && owner.failureCount == 3);
    owner.operational = true;
    owner.queueResult = RENDER_RESULT_FAILED;
    EmitterProbe::DrawGameEmitterStreak(sphere, 1, 3);
    CHECK(owner.draws == 2 && owner.failureCount == 4 && owner.lastFailure == RENDER_RESULT_FAILED);
    {
        TextureBaseClass requested, alias;
        NativeGameRenderOwnerScope pin;
        // The ordinary call still enters through virtual readiness. Only
        // the exact owner can combine its second check with the bind.
        owner.directReadiness = owner.virtualReadiness = 0;
        EmitterProbe::ApplyGameTexture<false>(pin, 0, nullptr);
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
        CHECK(owner.virtualReadiness == 1 && owner.directReadiness == 1);
        CHECK(owner.pinnedBindings == 1 && owner.bindings == 1 && !owner.effectBindings);
#else
        CHECK(owner.virtualReadiness == 2 && !owner.directReadiness && owner.bindings == 1);
        CHECK(!owner.pinnedBindings);
#endif
        owner.directReadiness = owner.virtualReadiness = 0;
        owner.pinnedBindings = owner.bindings = 0;
        requested.alias = &alias;
        std::thread foreignPin([&] {
            SetGameTexturePinned(pin, 0, &requested);
            EmitterProbe::SetGameTexturePinned(pin, 0, nullptr);
        });
        foreignPin.join();
        CHECK(!published && !requested.applies && !alias.sampled && !owner.bindings && owner.failureCount == 4);
        currentOwner = nullptr;
        SetGameTexturePinned(pin, 0, &requested);
        CHECK(!requested.applies && !published && !owner.bindings);
        currentOwner = &owner;
        const ThreadedRenderOwnerView *next = nullptr;
        SetGameTexturePinned(pin, 0, &requested, &next);
        CHECK(requested.applies == 1 && !requested.sampled && alias.sampled == 1);
        CHECK(owner.bindings == 1 && owner.bound.index == 17 && owner.bound.generation == 8);
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
        CHECK(owner.effectBindings == 1);
        CHECK(next == &owner.bindView);
#endif
        alias.stale = true;
        SetGameTexturePinned(pin, 0, &requested, &next);
        CHECK(!next);
        CHECK(owner.bindings == 1 && owner.failureCount == 5);
        requested.alias = nullptr;
        SetGameTexturePinned(pin, 0, &requested);
        CHECK(owner.bindings == 2 && !owner.bound.index && !owner.bound.generation);
        requested.alias = &alias; alias.stale = false; alias.invalidate = true;
        SetGameTexturePinned(pin, 0, &requested);
        CHECK(owner.bindings == 2 && owner.failureCount == 6 && requested.applies == 4);
        // Now closed before Apply. Do not sample or bind.
        SetGameTexturePinned(pin, 0, &requested);
        CHECK(owner.failureCount == 7 && requested.applies == 4 && alias.sampled == 3);
        owner.operational = true;
        alias.invalidate = false;
        owner.bindResult = RENDER_RESULT_FAILED;
        next = &owner.bindView;
        SetGameTexturePinned(pin, 0, &requested, &next);
        CHECK(!next);
        CHECK(owner.failureCount == 8 && owner.lastFailure == RENDER_RESULT_FAILED);
        CHECK(owner.bindings == 3 && requested.applies == 5 && alias.sampled == 4);
        SetGameTexturePinned(pin, LEGACY_TEXTURE_STAGE_COUNT, &requested);
        CHECK(owner.failureCount == 9 && owner.lastFailure == RENDER_RESULT_INVALID_ARGUMENT);
        CHECK(owner.bindings == 3 && requested.applies == 5 && alias.sampled == 4);
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
        CHECK(owner.directReadiness == 11 && !owner.virtualReadiness);
        // Alias, null, device loss during sampling, then a refused bind.
        CHECK(owner.pinnedBindings == 4);
#else
        CHECK(!owner.directReadiness && owner.virtualReadiness == 11);
        CHECK(!owner.pinnedBindings);
#endif
        published = nullptr;
    }
    struct ForeignOwner : NativeW3D2 {
        bool overridden = false;
        RenderResult BindGameTexture(unsigned stage, GameRenderHandle handle) override {
            overridden = true;
            return NativeW3D2::BindGameTexture(stage, handle);
        }
    } foreign;
    currentOwner = &foreign;
    {
        NativeGameRenderOwnerScope pin;
        TextureBaseClass requested;
        requested.alias = &requested;
        SetGameTexturePinned(pin, 0, &requested);
        CHECK(foreign.virtualReadiness == 2 && !foreign.directReadiness && foreign.overridden);
        CHECK(!foreign.pinnedBindings);
        CHECK(foreign.bindings == 1 && requested.applies == 1 && requested.sampled == 1);
        foreign.overridden = false;
        EmitterProbe::ApplyGameTexture<false>(pin, 0, nullptr);
        CHECK(foreign.virtualReadiness == 4 && !foreign.directReadiness && foreign.overridden);
        CHECK(!foreign.pinnedBindings && foreign.bindings == 2);
        published = nullptr;
    }
    CHECK(bind(ib, foreign.vb));
    CHECK(fallback == 2 && !foreign.indices && !foreign.vertices && scopeDepth == 0);
    currentOwner = nullptr;
}
}
#endif

static void TestBillboardTrackedState() {
    ResetTrackedLegacyState();
    LegacyBillboardPipeline expected;
    LegacyMaterialState material;
    CHECK(!expected.Current(material));
    CHECK(!expected.Capture());
    CHECK(!HasTrackedLegacyPipelineState());
    SeedTrackedLegacyPipelineState();
    CHECK(!expected.Current(material));
    CHECK(expected.Capture());
    CHECK(expected.Current(material));
    // Changes outside the reused subset remain live for the actual draw.
    RenderMatrix4 view;
    view.values[12] = 17.0f;
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_VIEW, view.values));
    CHECK(TrackLegacyTexturePresence(0, true));
    LegacyLightState light;
    light.enabled = true;
    CHECK(TrackLegacyLight(LEGACY_LIGHT_COUNT - 1, light));
    CHECK(expected.Current(material));
    MarkLegacyStatePublicationFailure();
    CHECK(!expected.Current(material));
    CHECK(HasLegacyStatePublicationFailure());
    ResetLegacyStatePublicationFailure();
    RenderMatrix4 world;
    world.values[13] = 3.0f;
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
    CHECK(!expected.Current(material));
    world.setIdentity();
    CHECK(TrackLegacyTransform(LEGACY_TRANSFORM_WORLD, world.values));
    LegacyMaterialState changed = material;
    changed.specularPower = 12.0f;
    TrackLegacyMaterial(changed);
    CHECK(!expected.Current(material));
    CHECK(expected.Current(changed));
    LegacyPipelineState other;
    CHECK(GetTrackedLegacyPipelineState(&other));
    other.textureStages[LEGACY_TEXTURE_STAGE_COUNT - 1].sampler.maximumMipLevel = 1U;
    TrackLegacyPipelineState(other);
    CHECK(!expected.Current(changed));
    CHECK(expected.Capture());
    CHECK(expected.Current(changed));
    TrackLegacyShaderBits(123U);
    CHECK(!expected.Current(changed));
    CHECK(expected.Capture());
    CHECK(expected.ShaderBits() == 123U);
    CHECK(expected.Current(changed));
    bool valid = false;
    const LegacyLogicalState state = CaptureTrackedLegacyLogicalState(valid);
    CHECK(valid && state.texturePresenceMask == 1U && state.constants.view.values[12] == 17.0f &&
        state.constants.lights[LEGACY_LIGHT_COUNT - 1].enabled);
    TrackLegacyShaderBits(0xffffffffU);
    CHECK(!expected.Current(changed));
    CHECK(!expected.Capture());
    ResetTrackedLegacyState();
    SeedTrackedLegacyPipelineState();
    CHECK(!expected.Current(material));
    CHECK(expected.Capture());
    CHECK(expected.Current(material));
    // Reinitializing the tracker reuses the same address and identical
    // bytes. A stamp from before recovery must never authorize a new draw.
    ResetTrackedLegacyState();
    SeedTrackedLegacyPipelineState();
    CHECK(!expected.Current(material));
    const auto checkWrite = [&](auto write) {
        CHECK(expected.Capture() && expected.Current(material));
        write();
        CHECK(!expected.Current(material));
    };
    checkWrite([] { SeedTrackedLegacyPipelineState(); });
    checkWrite([] { TrackLegacyPipelineState(LegacyPipelineState()); });
    checkWrite([] { TrackLegacyCullState(true, false); });
    checkWrite([] { TrackNativeFrontFaceIfValid(true); });
    checkWrite([] { CHECK(TryTrackNativeShaderBits(123U, false)); });
    checkWrite([] { TrackLegacyPixelProgram(RENDER_LEGACY_PIXEL_FIXED_FUNCTION); });
    checkWrite([] { TrackLegacyVertexProgram(RENDER_LEGACY_VERTEX_TREES); });
    checkWrite([] { CHECK(TrackLegacyTextureStage(0, LegacyTextureStageState())); });
    checkWrite([] { TrackValidatedLegacyVertexMaterial(LegacyVertexMaterialState()); });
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

#if defined(_M_X64) && defined(NDEBUG)
#include "Lib/NativePerformanceWin.h"

// A fresh test process selects title defaults before the first feature
// probe. No changes to the caller's environment are required.
static int TestParticleDefaults() {
    using namespace rts::performance;
    const char *const options[] = {
        "RTS_EFFECT_PREP", "RTS_PARTICLE_LANES", "RTS_POINT_STREAM", "RTS_BILLBOARD_STREAM",
        "RTS_EMITTER_AHEAD", "RTS_QUAD_STREAM", "RTS_QUAD_PACK", "RTS_EFFECT_STREAM"
    };
    const auto enabled = [](const char *name) {
        return !std::strcmp(name, "RTS_EFFECT_PREP") ?
            ::rts::performance::Enabled(name) : BatchGuardProbe::particleOptionEnabled(name);
    };
    CHECK(!UseNativeDefaults());
    CHECK(!_putenv_s("RTS_EFFECT_HELD_RUN", "1"));
    CHECK(!BatchGuardProbe::heldRunEnabled());
    CHECK(!_putenv_s("RTS_EFFECT_BATCH", ""));
    CHECK(!_putenv_s("RTS_BILLBOARD_RUN", ""));
    CHECK(!_putenv_s("RTS_COMPACT_EMITTERS", ""));
    CHECK(!BatchGuardProbe::effectBatchEnabled() && !BatchGuardProbe::billboardRunEnabled());
    CHECK(!_putenv_s("RTS_EFFECT_BATCH", "1"));
    CHECK(!BatchGuardProbe::effectBatchEnabled());
    CHECK(!_putenv_s("RTS_MICRO_QUADS", "1"));
    CHECK(!_putenv_s("RTS_POINT_SHADER", "1"));
    CHECK(!_putenv_s("RTS_COMPACT_EMITTERS", "1"));
    CHECK(!_putenv_s("RTS_BILLBOARD_RUN", "1"));
    CHECK(!BatchGuardProbe::billboardRunEnabled());
    CHECK(!BatchGuardProbe::compactEmittersEnabled());
    CHECK(!BatchGuardProbe::pointShaderEnabled());
    CHECK(!BatchGuardProbe::microQuadsEnabled());
    CHECK(!_putenv_s("RTS_ZH_OPTIMIZATIONS", ""));
    for (const char *name : options) {
        CHECK(!_putenv_s(name, ""));
        CHECK(!enabled(name));
    }
    SelectZeroHourDefaults();
    CHECK(BatchGuardProbe::effectBatchEnabled());
    // _putenv_s(name, "") removes a variable. Only a missing switch
    // gets the title default. A present empty string is not an exact "1".
    CHECK(!IsOne(""));
    for (const char *value : {"0", "01", "10", "false"}) {
        CHECK(!_putenv_s("RTS_EFFECT_BATCH", value));
        CHECK(!BatchGuardProbe::effectBatchEnabled() && BatchGuardProbe::billboardRunEnabled());
    }
    CHECK(!_putenv_s("RTS_EFFECT_BATCH", ""));
    CHECK(!std::getenv("RTS_EFFECT_BATCH") && BatchGuardProbe::effectBatchEnabled());
    CHECK(BatchGuardProbe::billboardRunEnabled());
    CHECK(BatchGuardProbe::microQuadsEnabled());
    CHECK(BatchGuardProbe::pointShaderEnabled());
    CHECK(BatchGuardProbe::compactEmittersEnabled());
    CHECK(!_putenv_s("RTS_COMPACT_EMITTERS", ""));
    CHECK(!BatchGuardProbe::compactEmittersEnabled() && BatchGuardProbe::billboardRunEnabled());
    CHECK(!_putenv_s("RTS_POINT_SHADER", ""));
    CHECK(enabled("RTS_POINT_SHADER") && !BatchGuardProbe::pointShaderEnabled());
    CHECK(!_putenv_s("RTS_POINT_SHADER", "0"));
    CHECK(!enabled("RTS_POINT_SHADER") && BatchGuardProbe::billboardRunEnabled());
    for (const char *value : {"0", "01", "10", "false"}) {
        CHECK(!_putenv_s("RTS_COMPACT_EMITTERS", value));
        CHECK(!BatchGuardProbe::billboardRunEnabled());
    }
    CHECK(!_putenv_s("RTS_COMPACT_EMITTERS", "1"));
    for (const char *value : {"0", "01", "10", "false"}) {
        CHECK(!_putenv_s("RTS_BILLBOARD_RUN", value));
        CHECK(!BatchGuardProbe::billboardRunEnabled() && BatchGuardProbe::effectBatchEnabled());
        CHECK(BatchGuardProbe::compactEmittersEnabled());
    }
    CHECK(!_putenv_s("RTS_BILLBOARD_RUN", ""));
    CHECK(!std::getenv("RTS_BILLBOARD_RUN") && BatchGuardProbe::billboardRunEnabled());
    for (const char *value : {"", "0", "01", "10", "false"}) {
        CHECK(!_putenv_s("RTS_COMPACT_EMITTERS", value));
        CHECK(!BatchGuardProbe::compactEmittersEnabled());
        CHECK(BatchGuardProbe::billboardRunEnabled() == (value[0] == '\0'));
        CHECK(!_putenv_s("RTS_POINT_SHADER", value));
        CHECK(enabled("RTS_POINT_SHADER") == (value[0] == '\0'));
        CHECK(!BatchGuardProbe::pointShaderEnabled());
        CHECK(!_putenv_s("RTS_MICRO_QUADS", value));
        CHECK(!BatchGuardProbe::microQuadsEnabled());
    }
    for (const char *name : options) {
        CHECK(enabled(name) && !std::getenv(name));
        for (const char *value : {"0", "10", "01", "false"}) {
            CHECK(!_putenv_s(name, value));
            CHECK(!enabled(name));
        }
        CHECK(!_putenv_s(name, ""));
    }
    CHECK(!_putenv_s("RTS_COMPACT_EMITTERS", ""));
    CHECK(!_putenv_s("RTS_POINT_SHADER", ""));
    CHECK(BatchGuardProbe::billboardRunEnabled() && BatchGuardProbe::effectBatchEnabled());
    CHECK(!_putenv_s("RTS_POINT_AHEAD", ""));
    CHECK(!_putenv_s("RTS_PARTICLE_DISPATCH", ""));
    CHECK(!_putenv_s("RTS_MICRO_QUADS", ""));
    for (const char *value : {"", "0", "01", "10", "false", " 1", "1 "}) {
        CHECK(!_putenv_s("RTS_EFFECT_HELD_RUN", value));
        CHECK(!BatchGuardProbe::heldRunEnabled() && BatchGuardProbe::billboardRunEnabled());
    }
    CHECK(!_putenv_s("RTS_EFFECT_HELD_RUN", "1"));
    CHECK(BatchGuardProbe::heldRunEnabled());
    for (const char *name : {"RTS_POINT_AHEAD", "RTS_PARTICLE_DISPATCH", "RTS_MICRO_QUADS"}) {
        CHECK(!_putenv_s(name, "1"));
        CHECK(!BatchGuardProbe::heldRunEnabled() && BatchGuardProbe::billboardRunEnabled());
        CHECK(!_putenv_s(name, ""));
    }
    for (const char *name : {"RTS_BILLBOARD_RUN", "RTS_COMPACT_EMITTERS", "RTS_QUAD_PACK"}) {
        CHECK(!_putenv_s(name, "0"));
        CHECK(!BatchGuardProbe::heldRunEnabled());
        CHECK(!_putenv_s(name, ""));
    }
    CHECK(!_putenv_s("RTS_POINT_SHADER", "0"));
    CHECK(BatchGuardProbe::heldRunEnabled() && !enabled("RTS_POINT_SHADER"));
    CHECK(!_putenv_s("RTS_ZH_OPTIMIZATIONS", "0"));
    SelectZeroHourDefaults();
    CHECK(!BatchGuardProbe::heldRunEnabled());
    CHECK(!BatchGuardProbe::effectBatchEnabled() && !BatchGuardProbe::billboardRunEnabled());
    CHECK(!_putenv_s("RTS_EFFECT_BATCH", "1"));
    CHECK(!BatchGuardProbe::effectBatchEnabled());
    CHECK(!_putenv_s("RTS_COMPACT_EMITTERS", "1"));
    CHECK(!_putenv_s("RTS_BILLBOARD_RUN", "1"));
    CHECK(!BatchGuardProbe::billboardRunEnabled());
    CHECK(!_putenv_s("RTS_MICRO_QUADS", "1"));
    CHECK(!BatchGuardProbe::microQuadsEnabled());
    for (const char *name : options) {
        CHECK(!enabled(name));
        CHECK(!_putenv_s(name, "1"));
        CHECK(enabled(name));
    }
    return failures ? 1 : 0;
}
#endif

int main(int argc, char **argv) {
#if defined(_M_X64) && defined(NDEBUG)
    if (argc == 2 && !std::strcmp(argv[1], "--particle-defaults")) return TestParticleDefaults();
#else
    (void)argc;
    (void)argv;
#endif
    rts::JobSystem::setStartupWorkerCount(6);
    BatchGuardProbe::TestAdmission();
#if defined(_WIN64)
    BatchGuardProbe::TestEmitterTail();
    BatchGuardProbe::VisitProbe::TestCallbacks();
#endif
    TestExactUsedRangesAndRefusals();
    TestParticlePacketDeclaration();
    TestAlphaTiesSnapshotAndInterleaving();
    TestPinnedBillboardCommands(false);
    TestPinnedBillboardCommands(true);
#ifdef RTS_TYPED_POINT_OWNER
    for (bool heldRun : {false, true}) {
        BatchGuardProbe::TestBillboardRun(heldRun);
        BatchGuardProbe::TestCompactEmitter(heldRun);
    }
    BatchGuardProbe::TestBillboardBatchDispatch();
    BatchGuardProbe::TestDirectDispatch();
    TestDispatchedTexture(false);
    TestDispatchedTexture(true);
    TestTypedPointOwners();
    TestPinnedPointShader();
#endif
    TestParticlePackedColor();
    TestParticleVertexBytes();
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
    TestEffectAngles();
    TestMicroQuadSpans();
    TestEffectHold(false);
    TestEffectHold(true);
    TestPointAhead(false);
    TestPointAhead(true);
#endif
#if defined(_M_X64) || defined(__x86_64__)
    TestQuadPack();
#endif
    TestBillboardViewSnapshot(false);
    TestBillboardViewSnapshot(true);
#if defined(_WIN64)
    TestBillboardShaderTransitions();
    TestBillboardShaderReuse();
    TestBillboardBitComparisons();
    TestBillboardLeaseLifetime();
    ResumeProbe::TestAfterStreak();
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
    ResumeProbe::TestBillboardStages();
#endif
    ResumeProbe::TestPublicationLane();
#if defined(RTS_RENDERER_HAS_D3D11) && (defined(_CPPRTTI) || defined(__cpp_rtti))
    EmitterProbe::TestCommands(false);
    EmitterProbe::TestCommands(true);
#endif
#endif
    TestBillboardTrackedState();
    TestChunkTransitionAndSourceReuse();
    TestWholeEmitterBatchDifferential();
    currentOwner = 0;
    std::printf("failures=%u outstanding_owner_scopes=%u\n", failures, scopeDepth);
    return failures ? 1 : 0;
}
