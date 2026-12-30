// Executes the real production backend and compares every captured pixel.
#include "Renderer/RendererDevice.h"
#include "Renderer/NativeW3DRenderer.h"
#include "Renderer/NativeW3DResources.h"
#include "Renderer/NativeW3DRenderState.h"
#include "Renderer/ThreadedRenderDevice.h"
#include "../../Libraries/Source/Renderer/D3D11Modulation.h"
#include "../../Libraries/Source/Renderer/D3D11RigidRangeProof.h"
namespace rts { namespace render {
// Reuse the existing friend seam, without adding a production injection API.
class NativeW3DRecoveryTestAccess {
public:
    static RenderResult Attach(NativeW3DRenderer &renderer,
        NativeW3DRenderState *state, IRenderDevice *device) {
        RenderResult result=state->AttachBackend(device,device->immediateContext());
        return result==RENDER_RESULT_OK ? renderer.AttachBorrowedState(state) : result;
    }
    static RenderResult Detach(NativeW3DRenderer &renderer, NativeW3DRenderState *state) {
        RenderResult result=renderer.DetachBorrowedState();
        return result==RENDER_RESULT_OK ? state->DetachBackend() : result;
    }
};
} }
#include <windows.h>
#include <dxgi1_2.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include <memory>
using namespace rts::render;
namespace {
int Check(bool value, const char *message) {
    if (!value) fprintf(stderr, "FAIL: %s\n", message);
    return value ? 0 : 1;
}
struct Fixture {
    struct WindowLifetime {
        explicit WindowLifetime(HWND value) : value(value) {}
        ~WindowLifetime() { if (value) DestroyWindow(value); }
        HWND value;
    };
    HWND window;
    WindowLifetime windowLifetime;
    IRenderDevice *device;
    std::unique_ptr<IRenderDevice> deviceLifetime;
    IRenderContext *context;
    GpuHandle vb, vb36, vb32, ib, colorTexture, shadowTexture;
    LegacyVertexLayout layout, layout36, layout32;
    std::vector<unsigned char> vertexBytes32;
    // 0 is the unchanged low-level reference; 1/2/3 are direct/queued/serial facade.
    unsigned int routeMode, completedFrames;
    NativeW3DRenderer facade;
    NativeW3DResources resources;
    NativeW3DRenderState *borrowed;
    bool facadeFrameOpen;
    LegacyLogicalState submittedState;
    LegacyVertexLayout submittedLayout;
    unsigned int submittedMask, submittedStride;
    GpuHandle submittedVertex;
    LUID adapterLuid;
    static IRenderDevice *MakeDevice(unsigned int route) {
        if (route<2) return CreateD3D11RenderDevice();
        ThreadedRenderOptions options; options.serial=route==3;
        return CreateThreadedD3D11RenderDevice(options);
    }
    const char *RouteName() const {
        return routeMode==1 ? "direct" : routeMode==2 ? "queued" : "serial";
    }
    explicit Fixture(unsigned int route=0) : window(CreateWindowExW(0, L"STATIC", L"", WS_OVERLAPPED,
        0, 0, 96, 96, 0, 0, GetModuleHandleW(0), 0)),
        windowLifetime(window), device(MakeDevice(route)), deviceLifetime(device), context(0), routeMode(route), completedFrames(0),
        borrowed(0), facadeFrameOpen(false), submittedMask(0), submittedStride(0) {
        adapterLuid.LowPart=0; adapterLuid.HighPart=0;
    }
    // Member destruction is resources -> facade -> backend owner -> window.
    // Even a failed explicit cleanup cannot leave a destructor using a freed device.
    ~Fixture() { CloseRoute(); }
    int CloseRoute() {
        if (!borrowed) return 0;
        int result=0;
        if (facadeFrameOpen) result|=Finish();
        if (routeMode>=2) result|=DrainAndPublishCleanup();
        result|=Check(resources.Shutdown()==RENDER_RESULT_OK,"route resource authority shutdown");
        if (routeMode>=2) result|=Check(DrainThreadedRenderDevice(device)==RENDER_RESULT_OK,
            "route cleanup drains resource retirements");
        result|=Check(borrowed->BeginShutdown()==RENDER_RESULT_OK &&
            NativeW3DRecoveryTestAccess::Detach(facade,borrowed)==RENDER_RESULT_OK,
            "route closes cleanup authority before device destruction");
        borrowed->Release(); borrowed=0;
        return result;
    }
    RenderResult CreateBuffer(const BufferDescriptor &d, const void *data, size_t bytes, GpuHandle *out) {
        return routeMode ? resources.CreateBuffer(d,data,bytes,out) : device->createBuffer(d,data,bytes,out);
    }
    RenderResult CreateTexture(const TextureDescriptor &d, const TextureSubresourceData *data,
        unsigned int count, GpuHandle *out) {
        return routeMode ? resources.CreateTexture(d,data,count,out) : device->createTexture(d,data,count,out);
    }
    RenderResult SetVertex(GpuHandle buffer, unsigned int stride, unsigned int offset) {
        submittedVertex=buffer; submittedStride=stride;
        return routeMode ? (offset==0 ? RENDER_RESULT_OK : RENDER_RESULT_INVALID_ARGUMENT) :
            context->setVertexBuffer(buffer,stride,offset);
    }
    RenderResult SetState(const LegacyLogicalState &state, const LegacyVertexLayout &layout,
        unsigned int mask, bool instanced=false) {
        submittedState=state; submittedLayout=layout; submittedMask=mask;
        if (routeMode) return RENDER_RESULT_OK;
        return instanced ? context->setLegacyStateForInstancedDraw(state,layout,mask) :
            context->setLegacyStateForLayout(state,layout,mask);
    }
    NativeDrawPacket Packet(unsigned int count, unsigned int first, int base) const {
        NativeDrawPacket packet; packet.indexed=true; packet.vertexCount=3;
        packet.indexCount=count; packet.startIndex=first; packet.baseVertex=base;
        packet.vertexBuffer=submittedVertex; packet.vertexStride=submittedStride;
        packet.indexBuffer=ib; packet.indexFormat=RENDER_FORMAT_R16_UINT;
        packet.vertexFormat=RENDER_VERTEX_POSITION3_NORMAL_COLOR_TEX1;
        packet.vertexLayout.stride=submittedLayout.stride;
        packet.vertexLayout.elementCount=submittedLayout.elementCount;
        packet.vertexLayout.preTransformed=submittedLayout.preTransformed;
        for (unsigned int i=0;i<submittedLayout.elementCount;++i) {
            packet.vertexLayout.elements[i].semantic=submittedLayout.elements[i].semantic;
            packet.vertexLayout.elements[i].semanticIndex=submittedLayout.elements[i].semanticIndex;
            packet.vertexLayout.elements[i].format=submittedLayout.elements[i].format;
            packet.vertexLayout.elements[i].byteOffset=submittedLayout.elements[i].byteOffset;
        }
        packet.texturePresenceMask=submittedMask;
        packet.textures[0]=(submittedMask&1) ? colorTexture : GpuHandle();
        packet.textures[1]=(submittedMask&2) ? shadowTexture : GpuHandle();
        return packet;
    }
    RenderResult Draw(unsigned int count, unsigned int first, int base) {
        return routeMode ? facade.Submit(resources,submittedState,Packet(count,first,base)) :
            context->drawIndexed(count,first,base);
    }
    RenderResult DrawInstanced(unsigned int count, unsigned int first, int base,
        const RenderMatrix4 *worlds, unsigned int instances) {
        return routeMode ? facade.SubmitInstanced(resources,submittedState,
            Packet(count,first,base),worlds,instances) :
            context->drawIndexedInstanced(count,first,base,worlds,instances);
    }
    RenderResult Update32(bool beforeFrame) {
        if (routeMode) return resources.UpdateBuffer(vb32,vertexBytes32.data(),
            vertexBytes32.size(),0,RENDER_BUFFER_UPDATE_DISCARD);
        return beforeFrame ? device->updateBufferResource(vb32,vertexBytes32.data(),
            vertexBytes32.size(),0,RENDER_BUFFER_UPDATE_DISCARD) :
            context->updateBuffer(vb32,vertexBytes32.data(),vertexBytes32.size(),0,RENDER_BUFFER_UPDATE_DISCARD);
    }
    int PublishOwnerCompletion(const ThreadedRenderFrameCompletion &completion) {
        int result=Check(completion.sequence==completedFrames+1,
            "route completion publication preserves exact owner sequence");
        const RenderResult published=resources.PublishThreadedCompletion(
            completion.sequence,completion.resourceFailure);
        result|=Check(published==RENDER_RESULT_OK,"route publishes consumed completion into resource authority");
        if (published==RENDER_RESULT_OK) completedFrames=static_cast<unsigned int>(completion.sequence);
        return result;
    }
    int DrainAndPublishCleanup() {
        int result=Check(DrainThreadedRenderDevice(device)==RENDER_RESULT_OK,
            "route cleanup drains accepted owner commands");
        // MakeDevice retains the production default of at most three frame slots.
        // A fourth poll detects overflow; any consumed completion is still published.
        for (unsigned int count=0;count<4;++count) {
            ThreadedRenderFrameCompletion completion;
            if (!PollThreadedRenderCompletion(device,&completion)) return result;
            result|=PublishOwnerCompletion(completion);
            result|=Check(count<3,"route cleanup completion count respects three frame slots");
            result|=Check(completion.result==RENDER_RESULT_OK && completion.operational &&
                !completion.resourceFailure && !completion.outcome.hasCommandFailure(),
                "route cleanup preserves reported owner failures");
        }
        return result;
    }
    int Finish() {
        if (!routeMode) return Check(context->endFrame()==RENDER_RESULT_OK,"frame completion");
        const RenderResult ended=facade.EndFrame(false); facadeFrameOpen=false;
        if (Check(ended==RENDER_RESULT_OK,"route facade ends frame")) return 1;
        int result=Check(facade.FinalizeEndedFrame(false)==RENDER_RESULT_OK,"route seals non-present frame");
        if (routeMode>=2) {
            result|=Check(DrainThreadedRenderDevice(device)==RENDER_RESULT_OK,"route drains real owner before readback");
            ThreadedRenderFrameCompletion completion;
            const bool found=PollThreadedRenderCompletion(device,&completion);
            result|=Check(found,"route retains the exact frame completion");
            if (found) {
                result|=Check(completion.result==RENDER_RESULT_OK && completion.operational &&
                    !completion.resourceFailure && !completion.presented && !completion.outcome.hasCommandFailure(),
                    "exact successful non-present route completion before capture");
                // Polling acknowledges the mailbox, not NativeW3DResources uploads.
                // Publish even a failed completion with its actual resource flag.
                result|=PublishOwnerCompletion(completion);
            }
            if (PollThreadedRenderCompletion(device,&completion)) {
                result|=PublishOwnerCompletion(completion);
                result|=Check(false,"route consumes exactly one frame completion");
            }
        }
        return result;
    }
    bool Initialize(unsigned int samples=0) {
        RenderDeviceParameters parameters;
        parameters.backend = RENDER_BACKEND_D3D11; parameters.window = window;
        parameters.width = parameters.height = 96; parameters.enableVsync = false;
        parameters.allowSoftwareFallback = false;
        if (samples) parameters.multisampleCount=samples;
        // Bind the production device to this exact verified hardware adapter.
        // Its explicit-index path uses D3D_DRIVER_TYPE_UNKNOWN and cannot WARP-retry.
        IDXGIFactory1 *factory=0;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),reinterpret_cast<void **>(&factory))))
            return false;
        DXGI_ADAPTER_DESC1 selected = {};
        bool hardware=false;
        for (UINT index=0;;++index) {
            IDXGIAdapter1 *adapter=0;
            if (FAILED(factory->EnumAdapters1(index,&adapter))) break;
            DXGI_ADAPTER_DESC1 description = {};
            const HRESULT described=adapter->GetDesc1(&description);
            adapter->Release();
            if (SUCCEEDED(described) && !(description.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
                selected=description; parameters.adapterIndex=index; hardware=true; break;
            }
        }
        factory->Release();
        if (!hardware) { fprintf(stderr,"FAIL: no hardware DXGI adapter for qualification\n"); return false; }
        if (routeMode && parameters.adapterIndex!=0) return false;
        adapterLuid=selected.AdapterLuid;
        if (!device || !window || device->initialize(parameters) != RENDER_RESULT_OK)
            return false;
        printf(routeMode ? "INSTANCING_ROUTE_BACKEND backend=D3D11 driver=explicit-hardware allow_software_fallback=0 adapter_index=%u vendor=0x%04x device=0x%04x luid=%08x:%08x software=%u description=%ls\n" : "INSTANCING_BACKEND backend=D3D11 driver=explicit-hardware allow_software_fallback=0 adapter_index=%u vendor=0x%04x device=0x%04x luid=%08x:%08x software=%u description=%ls\n",
            parameters.adapterIndex,selected.VendorId,selected.DeviceId,
            static_cast<unsigned int>(selected.AdapterLuid.HighPart),selected.AdapterLuid.LowPart,
            (selected.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)?1U:0U,selected.Description);
        if (selected.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) return false;
        context = device->immediateContext();
        if (routeMode) {
            borrowed=NativeW3DRenderState::Create();
            if (!borrowed || borrowed->BindOwner()!=RENDER_RESULT_OK ||
                NativeW3DRecoveryTestAccess::Attach(facade,borrowed,device)!=RENDER_RESULT_OK ||
                resources.Bind(&facade)!=RENDER_RESULT_OK) return false;
        }
        unsigned int colorPixels[64], shadowPixels[64];
        for (unsigned int y=0;y<8;++y) for (unsigned int x=0;x<8;++x) {
            const unsigned int cell=y*8+x;
            colorPixels[cell]=0xff000000U | ((35+x*27)<<16) | ((45+y*25)<<8) |
                (((x+y)&1)?210U:55U);
            const int dx=static_cast<int>(x)-3, dy=static_cast<int>(y)-3;
            const unsigned int shade=dx*dx+dy*dy<9 ? 65U : 220U;
            shadowPixels[cell]=0xff000000U | (shade<<16) | (shade<<8) | shade;
        }
        TextureDescriptor texture;
        texture.width=texture.height=8; texture.mipCount=texture.arrayCount=1;
        texture.dimension=RENDER_TEXTURE_2D; texture.format=RENDER_FORMAT_B8G8R8A8_UNORM;
        texture.binding=RENDER_TEXTURE_SHADER_RESOURCE; texture.usage=RENDER_USAGE_IMMUTABLE;
        TextureSubresourceData pixels; pixels.rowPitch=8*4; pixels.slicePitch=sizeof(colorPixels);
        pixels.data=colorPixels;
        if (CreateTexture(texture,&pixels,1,&colorTexture)!=RENDER_RESULT_OK) return false;
        pixels.data=shadowPixels;
        if (CreateTexture(texture,&pixels,1,&shadowTexture)!=RENDER_RESULT_OK) return false;
        struct Vertex { float position[3], normal[3]; unsigned int color; float uv[2]; };
        const Vertex vertices[] = {
            {{-.75f,-.65f,.35f},{.3f,.4f,-.85f},0xffd0a080U,{0,1}},
            {{0,.75f,.35f},{-.2f,.6f,-.75f},0xff80c0e0U,{.5f,0}},
            {{.75f,-.65f,.35f},{.5f,-.2f,-.8f},0xffe080b0U,{1,1}}
        };
        const unsigned short indices[] = {0,1,2};
        BufferDescriptor buffer;
        buffer.byteCount = sizeof(vertices); buffer.stride = sizeof(Vertex);
        buffer.binding = RENDER_BUFFER_VERTEX; buffer.usage = RENDER_USAGE_IMMUTABLE;
        if (CreateBuffer(buffer, vertices, sizeof(vertices), &vb) != RENDER_RESULT_OK)
            return false;
        vb36=vb;
        struct Vertex32 { float position[3], normal[3], uv[2]; };
        Vertex32 uncolored[3];
        for (unsigned int i=0;i<3;++i) {
            memcpy(uncolored[i].position,vertices[i].position,sizeof(uncolored[i].position));
            memcpy(uncolored[i].normal,vertices[i].normal,sizeof(uncolored[i].normal));
            memcpy(uncolored[i].uv,vertices[i].uv,sizeof(uncolored[i].uv));
        }
        vertexBytes32.assign(reinterpret_cast<const unsigned char *>(uncolored),
            reinterpret_cast<const unsigned char *>(uncolored)+sizeof(uncolored));
        buffer.byteCount=sizeof(uncolored); buffer.stride=sizeof(Vertex32);
        buffer.usage=RENDER_USAGE_DYNAMIC;
        if (CreateBuffer(buffer,uncolored,sizeof(uncolored),&vb32)!=RENDER_RESULT_OK) return false;
        buffer.usage=RENDER_USAGE_IMMUTABLE;
        buffer.byteCount = sizeof(indices); buffer.stride = 2; buffer.binding = RENDER_BUFFER_INDEX;
        if (CreateBuffer(buffer, indices, sizeof(indices), &ib) != RENDER_RESULT_OK)
            return false;
        layout.stride = sizeof(Vertex); layout.elementCount = 4;
        const LegacyVertexSemantic semantics[] = {RENDER_VERTEX_SEMANTIC_POSITION,
            RENDER_VERTEX_SEMANTIC_NORMAL, RENDER_VERTEX_SEMANTIC_DIFFUSE,
            RENDER_VERTEX_SEMANTIC_TEXTURE_COORDINATE};
        const LegacyVertexDataFormat formats[] = {RENDER_VERTEX_DATA_FLOAT3,
            RENDER_VERTEX_DATA_FLOAT3, RENDER_VERTEX_DATA_COLOR_BGRA8, RENDER_VERTEX_DATA_FLOAT2};
        const unsigned int offsets[] = {0,12,24,28};
        for (unsigned int i=0;i<4;++i) {
            layout.elements[i].semantic=semantics[i]; layout.elements[i].format=formats[i];
            layout.elements[i].byteOffset=offsets[i];
        }
        layout36=layout; layout32=layout;
        layout32.stride=32; layout32.elementCount=3;
        layout32.elements[2]=layout32.elements[3]; layout32.elements[2].byteOffset=24;
        layout32.elements[3]=LegacyVertexElement();
        return context && device->supportsRigidInstancing();
    }
    void Select32(bool uncolored) {
        layout=uncolored?layout32:layout36; vb=uncolored?vb32:vb36;
    }
    int Begin(const LegacyLogicalState &state, unsigned int textureMask=0) {
        if (routeMode) {
            if (facade.BeginFrame()!=RENDER_RESULT_OK) return Check(false,"route facade begin");
            facadeFrameOpen=true;
            return Check(context->clear(RenderFloat4(.03f,.07f,.11f,1),1,0)==RENDER_RESULT_OK &&
                SetVertex(vb,layout.stride,0)==RENDER_RESULT_OK &&
                SetState(state,layout,textureMask)==RENDER_RESULT_OK,"route clear and packet values");
        }
        return Check(context->beginFrame()==RENDER_RESULT_OK &&
            context->clear(RenderFloat4(.03f,.07f,.11f,1),1,0)==RENDER_RESULT_OK &&
            context->setVertexBuffer(vb,layout.stride,0)==RENDER_RESULT_OK &&
            context->setIndexBuffer(ib,RENDER_FORMAT_R16_UINT,0)==RENDER_RESULT_OK &&
            context->setPrimitiveTopology(RENDER_PRIMITIVE_TRIANGLE_LIST)==RENDER_RESULT_OK &&
            context->setTexture(0,(textureMask&1)?colorTexture:GpuHandle())==RENDER_RESULT_OK &&
            context->setTexture(1,(textureMask&2)?shadowTexture:GpuHandle())==RENDER_RESULT_OK &&
            context->setLegacyStateForLayout(state,layout,textureMask)==RENDER_RESULT_OK,"frame bindings");
    }
};
LegacyLogicalState State(unsigned int scenario) {
    LegacyLogicalState state;
    state.pipeline.rasterizer.cullMode=RENDER_CULL_NONE;
    state.pipeline.normalizeNormals=true;
    if (scenario>=2) {
        state.pipeline.lightingEnable=true;
        state.pipeline.diffuseMaterialSource=RENDER_MATERIAL_SOURCE_MATERIAL;
        state.constants.material.diffuse=RenderFloat4(.65f,.45f,.85f,1);
        state.constants.material.ambient=RenderFloat4(.3f,.4f,.2f,1);
        state.constants.material.specular=RenderFloat4(.25f,.2f,.3f,1);
        state.constants.material.specularPower=9;
        state.constants.globalAmbient=RenderFloat4(.15f,.2f,.1f,1);
        state.constants.lights[0].enabled=true;
        state.constants.lights[0].type=RENDER_LIGHT_DIRECTIONAL;
        state.constants.lights[0].direction=RenderFloat4(.3f,.4f,.85f,0);
        state.constants.lights[0].diffuse=RenderFloat4(.8f,.65f,.9f,1);
        state.constants.lights[0].specular=RenderFloat4(.2f,.3f,.4f,1);
        state.constants.view.values[1]=.075f;
        state.constants.view.values[14]=.12f;
    }
    if (scenario>=3) {
        state.pipeline.clipPlaneEnableMask=1;
        state.constants.clipPlanes[0]=RenderFloat4(1,.25f,0,.15f);
        state.pipeline.fogMode=RENDER_FOG_LINEAR;
        state.pipeline.rangeFogEnable=true;
        state.constants.fog.enabled=true;
        state.constants.fog.start=.05f; state.constants.fog.end=1.2f;
        state.constants.fog.color=RenderFloat4(.18f,.32f,.5f,1);
    }
    if (scenario>=5) {
        // Two sampled channels, real material/light/normal/fog/clip state, and
        // a nontrivial second-stage combiner. Both stages use mesh UV0.
        for (unsigned int stage=0;stage<2;++stage) {
            LegacyTextureStageState &t=state.pipeline.textureStages[stage];
            t.textureCoordinateIndex=0;
            t.sampler.addressU=t.sampler.addressV=RENDER_TEXTURE_ADDRESS_CLAMP;
            t.sampler.minification=t.sampler.magnification=RENDER_TEXTURE_FILTER_POINT;
            t.sampler.mipmapping=RENDER_TEXTURE_FILTER_NONE;
            t.colorArgument1=RENDER_TEXTURE_ARG_TEXTURE;
            t.colorArgument2=stage==0?RENDER_TEXTURE_ARG_DIFFUSE:RENDER_TEXTURE_ARG_CURRENT;
            t.colorOperation=stage==0?RENDER_TEXTURE_OP_MODULATE:RENDER_TEXTURE_OP_ADD_SIGNED;
            t.alphaOperation=RENDER_TEXTURE_OP_SELECT_ARGUMENT_1;
            t.alphaArgument1=RENDER_TEXTURE_ARG_CURRENT;
        }
        state.pipeline.textureStages[2].colorOperation=RENDER_TEXTURE_OP_DISABLE;
    }
    if (scenario==6) {
        // Eligible opaque shadow-mask receiver: sample its attenuation mask,
        // modulate the existing textured surface, and retain depth/stencil.
        state.pipeline.textureStages[1].colorOperation=RENDER_TEXTURE_OP_MODULATE;
        state.pipeline.depthStencil.depthEnable=true;
        state.pipeline.depthStencil.depthWrite=true;
        state.pipeline.depthStencil.depthFunction=RENDER_COMPARE_LESS_EQUAL;
        state.pipeline.depthStencil.stencilEnable=true;
        state.pipeline.depthStencil.stencilFunction=RENDER_COMPARE_ALWAYS;
        state.pipeline.depthStencil.stencilReference=1;
        state.pipeline.depthStencil.stencilPass=RENDER_STENCIL_REPLACE;
    }
    if (scenario==7) {
        state=State(2);
        state.pipeline.secondaryGradientEnable=true;
        state.constants.material.specular=RenderFloat4(.8f,.6f,.7f,1);
        state.constants.material.specularPower=4;
        state.constants.lights[0].specular=RenderFloat4(.6f,.8f,.7f,1);
        state.constants.view.setIdentity();
        state.constants.view.values[0]=-.8f; state.constants.view.values[2]=.6f;
        state.constants.view.values[8]=-.6f; state.constants.view.values[10]=-.8f;
        state.constants.view.values[14]=.7f;
    }
    return state;
}
int Image(Fixture &f, unsigned int scenario, bool instanced, std::vector<unsigned char> &pixels, bool sampled=true, bool applyProjectedShadow=true, bool color1Defaults=false, bool emitGeometry=true, bool specular=true, bool atomicState=true) {
    LegacyLogicalState state=State(scenario);
    if (!specular) state.pipeline.secondaryGradientEnable=false;
    const bool uncolored=f.layout.stride==32;
    if (color1Defaults) {
        state.pipeline.diffuseMaterialSource=state.pipeline.ambientMaterialSource=
            state.pipeline.emissiveMaterialSource=state.pipeline.specularMaterialSource=RENDER_MATERIAL_SOURCE_COLOR1;
    }
    if (uncolored && Check(f.Update32(true)==RENDER_RESULT_OK,"dynamic32 full image restored before frame")) return 1;
    const unsigned int textureMask=(scenario==5 || scenario==6) && sampled ? 3U : 0U;
    int result=f.Begin(state,textureMask); if (result) return result;
    const unsigned int count=scenario==4 ? 32 : 3;
    RenderMatrix4 worlds[32];
    for (unsigned int i=0;i<count;++i) {
        worlds[i].setIdentity();
        worlds[i].values[0]=scenario==0 ? .32f : .63f;
        worlds[i].values[5]=scenario==0 ? .45f : .55f;
        worlds[i].values[10]=.75f + .07f*i;
        worlds[i].values[4]=.09f*(i+1);
        worlds[i].values[12]=scenario==0 ? -.6f+.6f*i : -.15f+.12f*(i%3);
        worlds[i].values[13]=scenario==4 ? -.3f+.12f*(i%5) : -.1f+.1f*i;
        worlds[i].values[14]=.006f*i;
    }
    // Scenario 4 issues multiple admitted batches in one frame to exercise
    // DISCARD renaming while prior GPU reads may still be in flight.
    const unsigned int repeats=scenario==4 ? 4 : 1;
    if (!emitGeometry) {
        state.constants.world=worlds[count-1];
        result|=Check(f.SetState(state,f.layout,textureMask)==RENDER_RESULT_OK,
            "sentinel-only contribution baseline");
    }
    else if (instanced) {
        state.constants.world=worlds[count-1];
        result|=Check((atomicState ? f.SetState(state,f.layout,textureMask,true) : f.SetState(state,f.layout,textureMask))==RENDER_RESULT_OK,"instance state");
        for (unsigned int batch=0;batch<repeats;++batch) {
            if (uncolored) result|=Check(f.Update32(false)==RENDER_RESULT_OK,"dynamic32 batch DISCARD");
            result|=Check(f.DrawInstanced(3,0,0,worlds,count)==RENDER_RESULT_OK,"real instanced draw");
        }
    }
    else for (unsigned int batch=0;batch<repeats;++batch) for (unsigned int i=0;i<count;++i) {
        if (uncolored && i==0) result|=Check(f.Update32(false)==RENDER_RESULT_OK,"ordinary32 batch DISCARD");
        state.constants.world=worlds[i];
        result|=Check(f.SetState(state,f.layout,textureMask)==RENDER_RESULT_OK &&
            f.Draw(3,0,0)==RENDER_RESULT_OK,"ordinary reference draw");
    }
    // State-equal sentinel first, then changed ordinary state. It must restore
    // the ordinary input layout and VS even when logical-state caching hits.
    if (instanced && scenario!=7) result|=Check(f.SetState(state,f.layout,textureMask)==RENDER_RESULT_OK,
        "equal-state ordinary sentinel binding");
    result|=Check(f.Draw(3,0,0)==RENDER_RESULT_OK,"equal-state ordinary sentinel");
    // The equal-state sentinel's world must match in both images.
    // Reset and cover a dedicated corner for a changed-state sentinel.
    state=State(0); state.constants.world.values[0]=state.constants.world.values[5]=.2f;
    state.constants.world.values[12]=-.7f; state.constants.world.values[13]=.7f;
    if (uncolored) result|=Check(f.SetVertex(f.vb36,36,0)==RENDER_RESULT_OK,
        "switch from instanced32 to ordinary36 sentinel");
    result|=Check(f.SetState(state,uncolored?f.layout36:f.layout,0)==RENDER_RESULT_OK &&
        f.Draw(3,0,0)==RENDER_RESULT_OK,"changed-state ordinary sentinel");
    if (uncolored) {
        state.constants.world.values[12]=.7f;
        result|=Check(f.SetVertex(f.vb32,32,0)==RENDER_RESULT_OK &&
            f.SetState(state,f.layout32,0)==RENDER_RESULT_OK &&
            f.Draw(3,0,0)==RENDER_RESULT_OK,"switch ordinary36 back to ordinary32 sentinel");
    }
    if (scenario==6 && applyProjectedShadow) {
        // Production projected-shadow multiplicative blending is outside the
        // opaque whitelist. A clean rejection is followed by exactly one
        // ordinary shadow-shading draw; never retry an accepted batch.
        state=State(6); state.constants.world=worlds[0];
        state.constants.world.values[14]-=.002f;
        state.pipeline.blend.blendEnable=true;
        state.pipeline.blend.sourceColor=RENDER_BLEND_DESTINATION_COLOR;
        state.pipeline.blend.destinationColor=RENDER_BLEND_ZERO;
        state.pipeline.depthStencil.depthWrite=false;
        state.pipeline.depthStencil.stencilFunction=RENDER_COMPARE_EQUAL;
        state.pipeline.depthStencil.stencilPass=RENDER_STENCIL_KEEP;
        result|=Check(f.SetState(state,f.layout,textureMask)==RENDER_RESULT_OK,"ordinary projected shadow state");
        if (instanced) result|=Check(f.DrawInstanced(3,0,0,worlds,3)==RENDER_RESULT_UNSUPPORTED,
            "projected multiplicative shadow cleanly uses ordinary path");
        result|=Check(f.Draw(3,0,0)==RENDER_RESULT_OK,"projected shadow ordinary draw once");
    }
    result|=f.Finish();
    if (f.routeMode && result) return result; // No capture or later upload after failed publication.
    RenderFormat format=RENDER_FORMAT_UNKNOWN;
    result|=Check(f.device->captureBackBuffer(pixels.data(),pixels.size(),96*4,&format)==RENDER_RESULT_OK &&
        format==RENDER_FORMAT_B8G8R8A8_UNORM,"actual GPU full-frame capture");
    return result;
}
int Rejections(Fixture &f) {
    LegacyLogicalState state=State(0);
    int result=f.Begin(state); if (result) return result;
    RenderMatrix4 worlds[33]; for (unsigned int i=0;i<33;++i) worlds[i].setIdentity();
    result|=Check(f.context->drawIndexedInstanced(3,0,0,worlds,1)==RENDER_RESULT_INVALID_ARGUMENT &&
        f.context->drawIndexedInstanced(3,0,0,worlds,33)==RENDER_RESULT_INVALID_ARGUMENT &&
        f.context->drawIndexedInstanced(3,0,0,0,2)==RENDER_RESULT_INVALID_ARGUMENT,"count and pointer rejection");
    result|=Check(f.context->drawIndexedInstanced(4,0,0,worlds,2)==RENDER_RESULT_INVALID_ARGUMENT &&
        f.context->drawIndexedInstanced(3,0,-1,worlds,2)==RENDER_RESULT_INVALID_ARGUMENT,"shared complete indexed validation");
    worlds[0].values[5]=0;
    result|=Check(f.context->drawIndexedInstanced(3,0,0,worlds,2)==RENDER_RESULT_INVALID_ARGUMENT,"singular normal rejection");
    worlds[0].setIdentity();
    LegacyVertexLayout reordered=f.layout;
    const LegacyVertexElement position=reordered.elements[0];
    reordered.elements[0]=reordered.elements[1]; reordered.elements[1]=position;
    result|=Check(f.context->setLegacyStateForLayout(state,reordered,0)==RENDER_RESULT_OK &&
        f.device->supportsRigidInstancing() &&
        f.context->drawIndexedInstanced(3,0,0,worlds,2)==RENDER_RESULT_UNSUPPORTED &&
        f.context->drawIndexed(3,0,0)==RENDER_RESULT_OK,"noncanonical ordinary layout keeps eager capability intact");
    state.pipeline.alphaTestEnable=true;
    result|=Check(f.context->setLegacyStateForLayout(state,f.layout,0)==RENDER_RESULT_OK &&
        f.context->drawIndexedInstanced(3,0,0,worlds,2)==RENDER_RESULT_UNSUPPORTED,"unsupported alpha-test state");
    result|=Check(f.context->drawIndexed(3,0,0)==RENDER_RESULT_OK &&
        f.context->endFrame()==RENDER_RESULT_OK,"rejected batch leaves ordinary state usable");
    // Empty and partial vertex images are rejected by the same initialized
    // byte proof as ordinary draws, even after another buffer seeded caches.
    BufferDescriptor empty;
    empty.byteCount=108; empty.stride=36; empty.binding=RENDER_BUFFER_VERTEX;
    empty.usage=RENDER_USAGE_DYNAMIC;
    GpuHandle incomplete;
    result|=Check(f.device->createBuffer(empty,0,0,&incomplete)==RENDER_RESULT_OK,"empty vertex resource");
    state=State(0);
    result|=f.Begin(state);
    // Empty content is rejected at binding. A rejected binding preserves the
    // previous valid stream; do not mistake that old stream for this fixture.
    result|=Check(f.context->setVertexBuffer(incomplete,36,0)==RENDER_RESULT_INVALID_ARGUMENT,
        "uninitialized vertex binding rejection");
    unsigned char firstVertex[36]={0};
    result|=Check(f.context->updateBuffer(incomplete,firstVertex,sizeof(firstVertex),0,
        RENDER_BUFFER_UPDATE_DISCARD)==RENDER_RESULT_OK &&
        f.context->setVertexBuffer(incomplete,36,0)==RENDER_RESULT_OK &&
        f.context->drawIndexedInstanced(3,0,0,worlds,2)==RENDER_RESULT_INVALID_ARGUMENT,"partial vertex rejection");
    result|=Check(f.context->endFrame()==RENDER_RESULT_OK &&
        f.device->destroyResource(incomplete),"partial fixture cleanup");
    return result;
}
int ReadViewPixels(Fixture &f, std::vector<unsigned char> &pixels) {
    RenderFormat format=RENDER_FORMAT_UNKNOWN;
    return Check(f.device->captureBackBuffer(pixels.data(),pixels.size(),96*4,&format)==RENDER_RESULT_OK &&
        format==RENDER_FORMAT_B8G8R8A8_UNORM,"View transition full-frame hardware capture");
}
int OrdinaryViewImage(Fixture &f, LegacyLogicalState state, const RenderMatrix4 *worlds,
    std::vector<unsigned char> &pixels) {
    if (f.layout.stride==32 && Check(f.Update32(true)==RENDER_RESULT_OK,"View oracle restores32 stream")) return 1;
    int result=f.Begin(state); if (result) return result;
    for (unsigned int i=0;i<3;++i) {
        state.constants.world=worlds[i];
        result|=Check(f.SetState(state,f.layout,0)==RENDER_RESULT_OK &&
            f.Draw(3,0,0)==RENDER_RESULT_OK,"independent ordinary View oracle draw");
    }
    result|=f.Finish();
    return result ? result : ReadViewPixels(f,pixels);
}
int ViewTransitionImage(Fixture &f, const LegacyLogicalState &prime,
    const LegacyLogicalState &viewChanged, const LegacyLogicalState &worldChanged,
    const RenderMatrix4 *worlds, const RenderMatrix4 *nextWorlds,
    bool includeWorldStep, std::vector<unsigned char> &pixels) {
    if (f.layout.stride==32 && Check(f.Update32(true)==RENDER_RESULT_OK,"View route restores32 authority")) return 1;
    int result=f.Begin(prime); if (result) return result;
    result|=Check(f.SetState(prime,f.layout,0,true)==RENDER_RESULT_OK &&
        f.DrawInstanced(3,0,0,worlds,3)==RENDER_RESULT_OK,"prime real valid instanced publication");
    // Clear removes priming pixels without changing the live legacy state proof.
    // No ordinary setter intervenes:07 itself chooses its strict View-only
    // ordinary-domain path inside the next specialized setter.
    result|=Check(f.context->clear(RenderFloat4(.03f,.07f,.11f,1),1,0)==RENDER_RESULT_OK &&
        f.SetState(viewChanged,f.layout,0,true)==RENDER_RESULT_OK &&
        f.DrawInstanced(3,0,0,worlds,3)==RENDER_RESULT_OK,"View-only refresh then actual instanced draw");
    if (includeWorldStep) {
        // Same frame, immediately following that View-only path:stable View,
        // only original World changes before the next canonical admission/draw.
        result|=Check(f.context->clear(RenderFloat4(.03f,.07f,.11f,1),1,0)==RENDER_RESULT_OK &&
            f.SetState(worldChanged,f.layout,0,true)==RENDER_RESULT_OK &&
            f.DrawInstanced(3,0,0,nextWorlds,3)==RENDER_RESULT_OK,"stable View changed World canonical draw");
    }
    result|=f.Finish();
    return result ? result : ReadViewPixels(f,pixels);
}
int ViewTransitionCases(Fixture &referenceDevice, Fixture &actualDevice) {
    int result=0;
    for (unsigned int layout=0;layout<2 && !result;++layout) {
        referenceDevice.Select32(layout!=0); actualDevice.Select32(layout!=0);
        RenderMatrix4 worlds[3], nextWorlds[3];
        for (unsigned int i=0;i<3;++i) {
            worlds[i].setIdentity(); worlds[i].values[0]=.63f; worlds[i].values[5]=.55f;
            worlds[i].values[10]=.75f+.07f*i; worlds[i].values[4]=.09f*(i+1);
            worlds[i].values[12]=-.15f+.12f*i; worlds[i].values[13]=-.1f+.1f*i;
            worlds[i].values[14]=.006f*i;
            nextWorlds[i]=worlds[i]; nextWorlds[i].values[12]+=.14f;
        }
        LegacyLogicalState prime=State(7); prime.constants.world=worlds[2];
        LegacyLogicalState changedView, changedWorld, proof;
        memcpy(&changedView,&prime,sizeof(prime));
        changedView.constants.view.values[0]=-.6f; changedView.constants.view.values[2]=.8f;
        changedView.constants.view.values[8]=-.8f; changedView.constants.view.values[10]=-.6f;
        memcpy(&proof,&changedView,sizeof(proof)); proof.constants.view=prime.constants.view;
        result|=Check(memcmp(&proof,&prime,sizeof(prime))==0 &&
            memcmp(&changedView.constants.view,&prime.constants.view,sizeof(prime.constants.view))!=0,
            "strict input transition changes only View bytes");
        memcpy(&changedWorld,&changedView,sizeof(changedWorld)); changedWorld.constants.world=nextWorlds[2];
        memcpy(&proof,&changedWorld,sizeof(proof)); proof.constants.world=changedView.constants.world;
        result|=Check(memcmp(&proof,&changedView,sizeof(proof))==0 &&
            memcmp(&changedWorld.constants.world,&changedView.constants.world,sizeof(prime.constants.world))!=0,
            "next input changes only World and retains the same View bytes");
        std::vector<unsigned char> viewReference(96*96*4), oldView(viewReference.size()), noSpecular(viewReference.size());
        result|=OrdinaryViewImage(referenceDevice,changedView,worlds,viewReference);
        result|=OrdinaryViewImage(referenceDevice,prime,worlds,oldView);
        LegacyLogicalState withoutSpecular; memcpy(&withoutSpecular,&changedView,sizeof(withoutSpecular));
        withoutSpecular.pipeline.secondaryGradientEnable=false;
        result|=OrdinaryViewImage(referenceDevice,withoutSpecular,worlds,noSpecular);
        result|=Check(viewReference!=oldView && viewReference!=noSpecular,
            "targeted rotated View and active specular each contribute visible pixels");
        bool visible=false;
        for (size_t i=4;i<viewReference.size();i+=4)
            visible=visible || memcmp(viewReference.data(),viewReference.data()+i,4)!=0;
        result|=Check(visible,"View transition oracle contains visible geometry");
        for (unsigned int phase=0;phase<2 && !result;++phase) {
            std::vector<unsigned char> expected(viewReference), actual(viewReference.size());
            if (phase) result|=OrdinaryViewImage(referenceDevice,changedWorld,nextWorlds,expected);
            result|=ViewTransitionImage(actualDevice,prime,changedView,changedWorld,
                worlds,nextWorlds,phase!=0,actual);
            result|=Check(expected==actual,"strict View transition all-pixel ordinary/production-route parity");
            printf("INSTANCING_ROUTE_VIEW_GPU route=%s stride=%u phase=%s view_visible=%u specular_visible=%u full_pixel_parity=%u\n",
                actualDevice.RouteName(),actualDevice.layout.stride,phase?"stable-view-world":"view-only",
                result==0?1U:0U,result==0?1U:0U,result==0?1U:0U);
        }
    }
    return result;
}
// Replay each prefix so a later draw cannot conceal a missed blend or mask change.
int ModulationCases(Fixture &f) {
    f.Select32(false);
    const unsigned int channels[] = {0,1,63,127,128,192,254,255};
    unsigned int texels[64];
    for (unsigned int y=0;y<8;++y) for (unsigned int x=0;x<8;++x)
        texels[y*8+x]=(channels[(x+y)%8]<<24)|(channels[x]<<16)|
            (channels[y]<<8)|channels[7-x];
    TextureDescriptor texture;
    texture.width=texture.height=8; texture.mipCount=texture.arrayCount=1;
    texture.dimension=RENDER_TEXTURE_2D; texture.format=RENDER_FORMAT_B8G8R8A8_UNORM;
    texture.binding=RENDER_TEXTURE_SHADER_RESOURCE; texture.usage=RENDER_USAGE_IMMUTABLE;
    TextureSubresourceData pixels;
    pixels.rowPitch=8*4; pixels.slicePitch=sizeof(texels); pixels.data=texels;
    GpuHandle extremes, spriteBuffer;
    if (Check(f.CreateTexture(texture,&pixels,1,&extremes)==RENDER_RESULT_OK,
        "modulation edge-channel texture")) return 1;

    struct Sprite { float position[3]; unsigned int color; float uv[2]; };
    const Sprite sprites[] = {
        {{-.75f,-.65f,.35f},0x00ff00ffU,{0,1}},
        {{0,.75f,.35f},0x80ff7f01U,{.5f,0}},
        {{.75f,-.65f,.35f},0xff01ff80U,{1,1}}
    };
    BufferDescriptor buffer;
    buffer.byteCount=sizeof(sprites); buffer.stride=sizeof(Sprite);
    buffer.binding=RENDER_BUFFER_VERTEX; buffer.usage=RENDER_USAGE_IMMUTABLE;
    if (Check(f.CreateBuffer(buffer,sprites,sizeof(sprites),&spriteBuffer)==RENDER_RESULT_OK,
        "modulation sprite buffer")) return 1;
    LegacyVertexLayout sprite=f.layout36;
    sprite.stride=sizeof(Sprite); sprite.elementCount=3;
    sprite.elements[1]=f.layout36.elements[2]; sprite.elements[1].byteOffset=12;
    sprite.elements[2]=f.layout36.elements[3]; sprite.elements[2].byteOffset=16;

    std::vector<unsigned char> reference(96*96*4), actual(reference.size()), first;
    for (unsigned int scenario=0;scenario<8;++scenario) {
        if (scenario==7) {
            if (Check(f.device->recoverDevice()==RENDER_RESULT_OK,"modulation recovery")) return 1;
            f.context=f.device->immediateContext();
            if (!f.context) return 1;
        }
        LegacyLogicalState state=State(scenario==2 ? 2 : scenario==3 ? 3 : scenario==4 ? 7 : 0);
        state.texturePresenceMask=1;
        LegacyTextureStageState &stage=state.pipeline.textureStages[0];
        if (scenario==1) {
            state.pipeline.alphaTestEnable=true;
            state.pipeline.alphaFunction=RENDER_COMPARE_GREATER_EQUAL;
            state.pipeline.alphaReference=128;
            stage.sampler.minification=stage.sampler.magnification=RENDER_TEXTURE_FILTER_POINT;
        }
        if (scenario==5 || scenario==6) {
            stage.colorArgument2=stage.alphaArgument2=RENDER_TEXTURE_ARG_CURRENT;
            state.pipeline.blend.blendEnable=true;
            state.pipeline.blend.sourceColor=RENDER_BLEND_SOURCE_ALPHA;
            state.pipeline.blend.destinationColor=scenario==5 ?
                RENDER_BLEND_INVERSE_SOURCE_ALPHA : RENDER_BLEND_ONE;
            f.vb=spriteBuffer; f.layout=sprite;
        } else f.Select32(false);
        for (unsigned int specialized=0;specialized<2;++specialized) {
            // MODULATE consumes args 1 and 2 only. Mark the unused arg 0
            // as complemented to force the general single-stage shader.
            stage.colorArgument0Complement=!specialized;
            if (f.Begin(state,1) ||
                Check(f.context->setTexture(0,extremes)==RENDER_RESULT_OK &&
                    f.Draw(3,0,0)==RENDER_RESULT_OK &&
                    detail::D3D11ModulationBound(f.device)==(specialized!=0),
                    "hardware draw uses the intended shader") || f.Finish()) return 1;
            std::vector<unsigned char> &image=specialized ? actual : reference;
            RenderFormat format=RENDER_FORMAT_UNKNOWN;
            if (Check(f.device->captureBackBuffer(image.data(),image.size(),96*4,&format)==RENDER_RESULT_OK &&
                format==RENDER_FORMAT_B8G8R8A8_UNORM,"modulation image capture")) return 1;
        }
        unsigned int visible=0;
        for (size_t p=4;p<reference.size();p+=4)
            if (memcmp(reference.data(),reference.data()+p,4)) ++visible;
        if (Check(visible>100 && actual==reference,"nonblank modulation all-pixel parity")) {
            fprintf(stderr,"Modulation mismatch in scenario %u\n",scenario);
            return 1;
        }
        if (!scenario) first=reference;
        else if (Check((actual==first)==(scenario==7),"modulation varied inputs and recovery parity"))
            return 1;
    }

    LegacyLogicalState base=State(0);
    base.texturePresenceMask=1;
    if (f.Begin(base,1)) return 1;
    for (unsigned int test=0;test<12;++test) {
        LegacyLogicalState other=base;
        LegacyTextureStageState &s=other.pipeline.textureStages[0];
        switch (test) {
        case 0: s.colorArgument1Complement=true; break;
        case 1: s.alphaArgument2Complement=true; break;
        case 2: s.colorArgument2AlphaReplicate=true; break;
        case 3: s.colorOperation=RENDER_TEXTURE_OP_ADD; break;
        case 4: s.alphaOperation=RENDER_TEXTURE_OP_DISABLE; break;
        case 5: s.resultArgument=RENDER_TEXTURE_ARG_TEMP; break;
        case 6: s.textureCoordinateIndex=1; break;
        case 7: s.textureTransformEnable=true; s.textureTransformCount=2; break;
        case 8: s.cameraSpaceNormal=true; break;
        case 9: s.colorArgument2=RENDER_TEXTURE_ARG_TEXTURE_FACTOR; break;
        case 10: other.pipeline.textureStages[1].colorOperation=RENDER_TEXTURE_OP_ADD; break;
        case 11: s.projectedCoordinates=true; s.textureTransformCount=3; break;
        }
        if (Check(f.SetState(other,f.layout,1)==RENDER_RESULT_OK &&
            f.Draw(3,0,0)==RENDER_RESULT_OK && !detail::D3D11ModulationBound(f.device) &&
            f.SetState(base,f.layout,1)==RENDER_RESULT_OK &&
            f.Draw(3,0,0)==RENDER_RESULT_OK && detail::D3D11ModulationBound(f.device),
            "unsupported modulation state falls back and restores within one frame")) return 1;
    }
    if (f.Finish()) return 1;
    printf("MODULATION_GPU all_pixel_pairs=8 fallback_transitions=12 recovery=1\n");
    return 0;
}

int BlendPrefix(Fixture &f, const unsigned int *masks, unsigned int count,
    bool forceFullBind, std::vector<unsigned char> &pixels) {
    const unsigned int sprite=(1U<<16)|(1U<<10)|(1U<<4)|RENDER_COMPARE_LESS_EQUAL;
    LegacyLogicalState state;
    LegacyPipelineState alpha;
    if (Check(DecodeLegacyShaderBits(sprite|(1U<<14)|(1U<<5),&state.pipeline) &&
        DecodeLegacyShaderBits(sprite|(2U<<14)|(5U<<5),&alpha),"decode additive and alpha sprites")) return 1;
    const LegacyPipelineState additive=state.pipeline;
    // Retain t1 as in the measured case. The fixed-function combiner at stage 1 is disabled.
    const unsigned int textureMask=3;
    state.texturePresenceMask=textureMask;
    // The fixture texture is opaque. Modulate it to give both source and
    // destination visible weight and leave headroom for additive draws.
    state.pipeline.textureFactor=0x80404040U;
    state.pipeline.textureStages[0].colorArgument2=RENDER_TEXTURE_ARG_TEXTURE_FACTOR;
    state.pipeline.textureStages[0].alphaArgument2=RENDER_TEXTURE_ARG_TEXTURE_FACTOR;
    int result=f.Begin(state,textureMask); if (result) return result;
    for (unsigned int i=0;i<count && !result;++i) {
        const LegacyPipelineState &preset=(i&1U) ? alpha : additive;
        state.pipeline.shaderBits=preset.shaderBits;
        state.pipeline.blend=preset.blend;
        state.pipeline.blend.colorWriteMask=masks[i];
        // The reference changes both the depth bits and the decoded comparison
        // on every transition. Both tests pass z=.35 against clear depth 1,
        // and neither sprite writes depth.
        if (forceFullBind) {
            state.pipeline.depthStencil.depthFunction=(i&1U) ? RENDER_COMPARE_ALWAYS : RENDER_COMPARE_LESS_EQUAL;
            state.pipeline.shaderBits=(preset.shaderBits&~7U)|state.pipeline.depthStencil.depthFunction;
        }
        result|=Check(f.SetState(state,f.layout,textureMask)==RENDER_RESULT_OK &&
            f.Draw(3,0,0)==RENDER_RESULT_OK,"textured blend transition draw");
    }
    result|=f.Finish();
    if (result) return result;
    RenderFormat format=RENDER_FORMAT_UNKNOWN;
    return Check(f.device->captureBackBuffer(pixels.data(),pixels.size(),96*4,&format)==RENDER_RESULT_OK &&
        format==RENDER_FORMAT_B8G8R8A8_UNORM,"blend transition hardware capture");
}
int BlendTransitionCases(Fixture &reference, Fixture &actual) {
    const unsigned int masks[]={15,15,15,0,0,15,15,1,15};
    const unsigned int steps=sizeof(masks)/sizeof(masks[0]);
    reference.Select32(false); actual.Select32(false);
    std::vector<unsigned char> previous(96*96*4), expected(previous.size()), observed(previous.size());
    if (BlendPrefix(reference,masks,0,true,previous)) return 1;
    for (unsigned int i=0;i<steps;++i) {
        if (BlendPrefix(reference,masks,i+1,true,expected) ||
            BlendPrefix(actual,masks,i+1,false,observed)) return 1;
        unsigned int changedRGB=0;
        for (size_t p=0;p<expected.size();p+=4) {
            if (previous[p+2]!=expected[p+2]) changedRGB|=1;
            if (previous[p+1]!=expected[p+1]) changedRGB|=2;
            if (previous[p]!=expected[p]) changedRGB|=4;
        }
        if (Check(changedRGB==(masks[i]&7U) && (masks[i]!=0 || previous==expected),
                "each enabled RGB channel contributes and zero writes preserve every byte") ||
            Check(expected==observed,"blend transition matches forced full bind on every pixel")) {
            fprintf(stderr,"Blend transition failed on %s draw %u with mask %u\n",actual.RouteName(),i+1,masks[i]);
            return 1;
        }
        previous.swap(expected);
    }
    printf("BLEND_TRANSITION_GPU route=%s prefixes=%u full_pixel_parity=1\n",actual.RouteName(),steps);
    return 0;
}
int RouteImages(Fixture &referenceDevice) {
    int result=0;
    for (unsigned int route=1;route<=3 && !result;++route) {
        Fixture actualDevice(route);
        if (Check(actualDevice.Initialize(),"production hardware facade route initialization")) return 1;
        result|=Check(actualDevice.adapterLuid.LowPart==referenceDevice.adapterLuid.LowPart &&
            actualDevice.adapterLuid.HighPart==referenceDevice.adapterLuid.HighPart,
            "route and independent ordinary oracle use the same explicit hardware adapter0");
        for (unsigned int layout=0;layout<2 && !result;++layout) {
            referenceDevice.Select32(layout!=0); actualDevice.Select32(layout!=0);
            for (unsigned int scenario=0;scenario<8 && !result;++scenario) {
                std::vector<unsigned char> reference(96*96*4), actual(reference.size());
                // Ordinary low-level renderer remains the independent pixel oracle.
                result|=Image(referenceDevice,scenario,false,reference);
                result|=Image(actualDevice,scenario,true,actual);
                result|=Check(reference==actual,"combined production-route all-pixel parity");
                printf("INSTANCING_ROUTE_GPU route=%s stride=%u scenario=%u instances=%u batches=%u full_pixel_parity=%u\n",
                    actualDevice.RouteName(),actualDevice.layout.stride,scenario,
                    scenario==4?32U:3U,scenario==4?4U:1U,result==0?1U:0U);
            }
        }
        if (!result) result|=ViewTransitionCases(referenceDevice,actualDevice);
        if (!result) result|=BlendTransitionCases(referenceDevice,actualDevice);
        result|=actualDevice.CloseRoute();
    }
    return result;
}

// Explicit hardware qualification: core_d3d11_instancing_parity_tests --rigid-ranges
// Never change the default CTest capability or sample requirements.
struct RangeMesh {
    GpuHandle vertex, index;
    std::vector<unsigned char> bytes;
    std::vector<unsigned short> elements;
    unsigned int stride;
    RenderBufferUpdateMode update;

    int Create(Fixture &f, unsigned int vertexStride, RenderUsage usage, bool oversize=false) {
        stride=vertexStride;
        struct Vertex { float xyz[3], normal[3]; unsigned int color; float uv[2]; };
        static_assert(sizeof(Vertex)==36 && sizeof(unsigned short)==2,"range vertex and R16 source");
        const Vertex vertices[]={
            // The first element is padding. The bound offsets are a vertex and an index.
            {{0,0,0},{0,0,-1},0xffffffffU,{0,0}},
            {{-.81f,-.57f,.35f},{.3f,.4f,-.85f},0xfff06060U,{0,1}},
            {{-.69f,.54f,.35f},{-.2f,.6f,-.75f},0xff60f0a0U,{0,0}},
            {{.42f,.51f,.35f},{.5f,-.2f,-.8f},0xffa080e0U,{1,0}},
            {{.36f,-.49f,.35f},{-.1f,.5f,-.85f},0xffe0c090U,{1,1}},
            {{-.62f,-.34f,.35f},{-.4f,-.2f,-.85f},0xff80f0ffU,{1,0}},
            {{.15f,.63f,.35f},{.1f,-.4f,-.79f},0xffc080d0U,{.4f,1}},
            {{.89f,-.46f,.35f},{-.2f,.3f,-.7f},0xff50b0e0U,{0,.75f}},
            // Independent ordinary triangle, outside the mixed-mesh group.
            {{.75f,.82f,.35f},{0,0,-1},0xfff0c080U,{0,1}},
            {{.91f,1.21f,.35f},{0,0,-1},0xff80b0e0U,{.5f,0}},
            {{1.22f,.83f,.35f},{0,0,-1},0xffe0f090U,{1,1}}
        };
        for (const Vertex &v : vertices) {
            const unsigned char *src=reinterpret_cast<const unsigned char *>(&v);
            bytes.insert(bytes.end(),src,src+(stride==36?28:24));
            bytes.insert(bytes.end(),src+28,src+36);
        }
        elements={2, 0,1,2,0,2,3, 5,6,7, 1,2,3};
        if (oversize) {
            // Degenerate padding makes the ordered fallback cheap to rasterize.
            elements.resize(7);
            elements.resize(1+196608,0);
            elements.insert(elements.end(),{5,6,7});
        }
        BufferDescriptor desc;
        desc.usage=usage;
        update=usage==RENDER_USAGE_DYNAMIC?RENDER_BUFFER_UPDATE_DISCARD:RENDER_BUFFER_UPDATE_PRESERVE;
        desc.binding=RENDER_BUFFER_VERTEX; desc.stride=stride; desc.byteCount=bytes.size();
        if (Check(f.CreateBuffer(desc,bytes.data(),bytes.size(),&vertex)==RENDER_RESULT_OK,
            "range vertex resource")) return 1;
        desc.binding=RENDER_BUFFER_INDEX; desc.stride=2; desc.byteCount=elements.size()*2;
        return Check(f.CreateBuffer(desc,elements.data(),desc.byteCount,&index)==RENDER_RESULT_OK,
            "range R16 resource");
    }
    int WriteVertices(Fixture &f) const {
        return Check(f.device->updateBufferResource(vertex,bytes.data(),bytes.size(),0,
            update)==RENDER_RESULT_OK,"range vertex replacement");
    }
    int WriteIndices(Fixture &f) const {
        return Check(f.device->updateBufferResource(index,elements.data(),elements.size()*2,0,
            update)==RENDER_RESULT_OK,"range index replacement");
    }
};

struct RangeGroup {
    RenderMatrix4 worlds[RENDER_RIGID_INSTANCE_MAX];
    RenderRigidRange draws[RENDER_RIGID_INSTANCE_MAX]={};
    unsigned int count;
    explicit RangeGroup(unsigned int n) : count(n) {
        const RenderRigidRange cases[]={
            {4,0,0,6,0,0}, {3,0,5,3,6,-1}, {3,0,1,3,9,0}, {3,0,0,3,0,4}
        };
        for (unsigned int i=0;i<count;++i) {
            draws[i]=cases[i%4];
            RenderMatrix4 &world=worlds[i];
            world.setIdentity();
            world.values[0]=.72f-.015f*(i%5); world.values[5]=.68f+.01f*(i%3);
            world.values[1]=.035f*(i%4); world.values[4]=.07f-.006f*i;
            world.values[12]=-.09f+.055f*(i%5); world.values[13]=-.06f+.02f*(i%7);
        }
    }
};

enum RangeRoute { OrdinaryRanges, PackedRanges, ReversedRanges, InvalidTail, IncompleteTail, EmptyRanges };
enum RangeControl { LitRanges, NoRangeTexture, NoRangeLighting, NoRangeColor, NoRangeSentinel,
    ZeroVertexOffset, ZeroIndexOffset, ZeroOffsets };
typedef std::vector<unsigned char> RangePixels;

int RangeImage(Fixture &f, const RangeMesh &mesh, const RangeGroup &group,
    RangeRoute route, RangePixels &pixels, RangeControl control=LitRanges) {
    LegacyLogicalState state=State(6);
    state.pipeline.clipPlaneEnableMask=0;
    state.pipeline.depthStencil.stencilEnable=false;
    state.pipeline.depthStencil.depthFunction=RENDER_COMPARE_ALWAYS;
    if (mesh.stride==36 && control!=NoRangeColor)
        state.pipeline.diffuseMaterialSource=RENDER_MATERIAL_SOURCE_COLOR1;
    if (control==NoRangeLighting) state.pipeline.lightingEnable=false;
    const unsigned int mask=control==NoRangeTexture?0U:3U;
    f.Select32(mesh.stride==32);
    f.vb=mesh.vertex; f.ib=mesh.index;
    if (f.Begin(State(0),mask)) return 1;
    const unsigned int vbOffset=control==ZeroVertexOffset || control==ZeroOffsets ? 0 : mesh.stride;
    const unsigned int ibOffset=control==ZeroIndexOffset || control==ZeroOffsets ? 0 : 2;
    int result=Check(f.SetVertex(mesh.vertex,mesh.stride,vbOffset)==RENDER_RESULT_OK &&
        f.context->setIndexBuffer(mesh.index,RENDER_FORMAT_R16_UINT,ibOffset)==RENDER_RESULT_OK,
        "range vertex and index binding offsets");
    state.constants.world=group.worlds[0];
    if (!result && (route==PackedRanges || route==InvalidTail || route==IncompleteTail)) {
        result|=Check(f.SetState(state,f.layout,mask,true)==RENDER_RESULT_OK,"stage first rigid world");
        if (!result && route==PackedRanges) {
            result|=Check(f.context->drawRigidRanges(group.worlds,group.draws,group.count)==RENDER_RESULT_OK,
                "ordered mixed geometry submission");
        } else if (!result && route==IncompleteTail) {
            result|=Check(f.context->drawRigidRanges(group.worlds,group.draws,group.count)==RENDER_RESULT_INVALID_ARGUMENT,
                "invalid actual tail reference rejected before the first draw");
        } else if (!result) {
            RangeGroup bad=group;
            bad.draws[group.count-1].startIndex=UINT_MAX;
            result|=Check(f.context->drawRigidRanges(bad.worlds,bad.draws,bad.count)==RENDER_RESULT_INVALID_ARGUMENT,
                "invalid last range rejected before any prefix");
            bad=group;
            bad.draws[group.count-1].baseVertex=INT_MIN;
            result|=Check(f.context->drawRigidRanges(bad.worlds,bad.draws,bad.count)==RENDER_RESULT_INVALID_ARGUMENT,
                "invalid tail vertex address rejected");
            // Both edits retain the previous cache bucket, handles and offsets.
            bad=group;
            bad.draws[group.count-1].vertexCount=UINT_MAX;
            result|=Check(f.context->drawRigidRanges(bad.worlds,bad.draws,bad.count)==RENDER_RESULT_INVALID_ARGUMENT,
                "same-bucket tail vertex extent rejected");
            bad=group;
            bad.draws[group.count-1].indexCount=UINT_MAX;
            result|=Check(f.context->drawRigidRanges(bad.worlds,bad.draws,bad.count)==RENDER_RESULT_INVALID_ARGUMENT,
                "same-bucket tail index extent rejected");
            bad=group;
            memset(bad.worlds[group.count-1].values,0,sizeof(bad.worlds[0].values));
            result|=Check(f.context->drawRigidRanges(bad.worlds,bad.draws,bad.count)==RENDER_RESULT_INVALID_ARGUMENT,
                "an unchanged range list cannot certify a singular world");
            bad=group;
            const unsigned int nan=0x7fc00000U;
            memcpy(&bad.worlds[group.count-1].values[12],&nan,sizeof(nan));
            result|=Check(f.context->drawRigidRanges(bad.worlds,bad.draws,bad.count)==RENDER_RESULT_INVALID_ARGUMENT,
                "nonfinite final world rejected");
        }
    } else if (!result && route!=EmptyRanges) {
        for (unsigned int i=0;i<group.count && !result;++i) {
            const unsigned int j=route==ReversedRanges?group.count-1-i:i;
            const RenderRigidRange &d=group.draws[j];
            state.constants.world=group.worlds[j];
            result|=Check(f.SetState(state,f.layout,mask)==RENDER_RESULT_OK &&
                f.Draw(d.indexCount,d.startIndex,d.baseVertex)==RENDER_RESULT_OK,"ordinary mixed geometry");
        }
        state.constants.world=group.worlds[0];
        result|=Check(f.SetState(state,f.layout,mask)==RENDER_RESULT_OK,"ordinary restores first world");
    }
    // Do not rebind anything on the packed path. The ordinary draw must see the
    // original shaders, both offsets, textures, layout and FIRST world.
    if (!result && (route==OrdinaryRanges || route==ReversedRanges || route==PackedRanges) &&
        control!=NoRangeSentinel)
        result|=Check(f.Draw(3,0,7)==RENDER_RESULT_OK,"ordinary draw immediately after ranges");
    result|=f.Finish();
    if (result) return result;
    pixels.resize(96*96*4);
    return ReadViewPixels(f,pixels);
}
int RangeSamples(Fixture &f, unsigned int samples) {
    RenderBackBufferInfo info;
    return Check(f.context && f.device->supportsRigidRanges() &&
        f.device->getBackBufferInfo(&info)==RENDER_RESULT_OK &&
        info.width==96 && info.height==96 && info.multisampleCount==samples,
        "hardware rigid ranges and exact requested MSAA are required");
}

int RangeRewrites(Fixture &f, unsigned int stride, RenderUsage usage, unsigned int samples) {
    RangeMesh mesh;
    if (mesh.Create(f,stride,usage)) return 1;
    const RangeGroup group(2);
    RangePixels reference, actual, old;
    // Run the accelerated call first after each write, without an intervening
    // oracle draw that might invalidate the backend's cached packing.
    for (unsigned int step=0;step<4;++step) {
        if (step==1) {
            const float x=.24f;
            memcpy(mesh.bytes.data()+7*stride,&x,sizeof(x));
            if (mesh.WriteVertices(f)) return 1;
        } else if (step==2) {
            mesh.elements[9]=5; // Collapse the second primitive, retaining a valid index range.
            if (mesh.WriteIndices(f)) return 1;
        } else if (step==3) {
            if (Check(f.device->recoverDevice()==RENDER_RESULT_OK,"mutable rigid range recovery")) return 1;
            f.context=f.device->immediateContext();
            mesh.elements[9]=7;
            const float x=.65f;
            memcpy(mesh.bytes.data()+7*stride,&x,sizeof(x));
            if (RangeSamples(f,samples) || mesh.WriteVertices(f) || mesh.WriteIndices(f)) return 1;
        }
        if (RangeImage(f,mesh,group,PackedRanges,actual) ||
            RangeImage(f,mesh,group,OrdinaryRanges,reference) ||
            Check(reference!=old,"each buffer replacement changes visible geometry") ||
            Check(reference==actual,"mutable geometry has no stale packed vertices or indices") ||
            RangeImage(f,mesh,group,PackedRanges,actual) ||
            Check(reference==actual,"repeat hit after buffer replacement")) return 1;
        old=reference;
    }
    if (usage==RENDER_USAGE_DYNAMIC) {
        // The padding and first quad are initialized. A previous positive
        // result for this same resource and group must no longer be usable.
        if (RangeImage(f,mesh,group,EmptyRanges,reference) ||
            Check(f.device->updateBufferResource(mesh.vertex,mesh.bytes.data(),5*stride,0,
                RENDER_BUFFER_UPDATE_DISCARD)==RENDER_RESULT_OK,"partial dynamic replacement") ||
            RangeImage(f,mesh,group,IncompleteTail,actual) ||
            Check(reference==actual,"invalidated dynamic tail cannot leak its valid prefix")) return 1;
    }
    if (usage==RENDER_USAGE_DEFAULT) {
        // A current declaration is insufficient: the actual final reference
        // can become invalid with no change to the range records.
        RangePixels empty;
        if (RangeImage(f,mesh,group,EmptyRanges,empty)) return 1;
        mesh.elements[9]=65535;
        if (mesh.WriteIndices(f) || RangeImage(f,mesh,group,IncompleteTail,actual) ||
            Check(actual==empty,"updated invalid index cannot borrow an old validation")) return 1;
        mesh.elements[9]=7;
        if (mesh.WriteIndices(f) || RangeImage(f,mesh,group,PackedRanges,actual) ||
            Check(actual==old,"restored indices retry with current bytes")) return 1;

        const auto stale=mesh.index;
        BufferDescriptor desc;
        desc.binding=RENDER_BUFFER_INDEX; desc.usage=usage; desc.stride=2; desc.byteCount=mesh.elements.size()*2;
        mesh.elements[9]=65535;
        if (Check(f.device->destroyResource(stale) &&
            f.CreateBuffer(desc,mesh.elements.data(),desc.byteCount,&mesh.index)==RENDER_RESULT_OK &&
            stale.index()==mesh.index.index() && stale.generation()!=mesh.index.generation() &&
            f.device->updateBufferResource(stale,mesh.elements.data(),desc.byteCount,0,mesh.update)
                ==RENDER_RESULT_INVALID_ARGUMENT,"recycled buffer rejects the stale handle") ||
            RangeImage(f,mesh,group,IncompleteTail,actual) ||
            Check(actual==empty,"new generation requires independent validation")) return 1;
        mesh.elements[9]=7;
        if (mesh.WriteIndices(f) || RangeImage(f,mesh,group,PackedRanges,actual) ||
            Check(actual==old,"repaired replacement buffer renders the original image")) return 1;
    }
    return 0;
}

int RangeCases(Fixture &f, unsigned int stride, unsigned int samples) {
    RangeMesh mesh;
    if (mesh.Create(f,stride,RENDER_USAGE_IMMUTABLE)) return 1;
    const RangeGroup pair(2);
    RangePixels reference, actual, empty, expectedPair;
    if (RangeImage(f,mesh,pair,EmptyRanges,empty) ||
        RangeImage(f,mesh,pair,OrdinaryRanges,expectedPair) ||
        RangeImage(f,mesh,pair,OrdinaryRanges,actual,NoRangeSentinel) ||
        Check(actual!=empty && actual!=expectedPair,"range geometry and ordinary restoration sentinel both visible") ||
        RangeImage(f,mesh,pair,ReversedRanges,actual) ||
        Check(actual!=expectedPair,"overlapping range order affects the oracle")) return 1;
    for (RangeControl control : {NoRangeTexture,NoRangeLighting,NoRangeColor}) {
        if (stride==32 && control==NoRangeColor) continue;
        if (RangeImage(f,mesh,pair,OrdinaryRanges,actual,control) ||
            Check(actual!=expectedPair,"texture, lighting and available vertex color affect reference pixels")) return 1;
    }

    // Change one binding offset at a time with the same immutable handles
    // and draw descriptors. Every transition must invalidate cached addressing.
    RangePixels previous=expectedPair;
    if (RangeImage(f,mesh,pair,PackedRanges,actual) || Check(actual==previous,"seed offset cache")) return 1;
    for (RangeControl offsets : {ZeroVertexOffset,ZeroOffsets,ZeroIndexOffset,LitRanges}) {
        if (RangeImage(f,mesh,pair,PackedRanges,actual,offsets) ||
            RangeImage(f,mesh,pair,OrdinaryRanges,reference,offsets) ||
            Check(previous!=reference && actual==reference,"binding offset changes affect packed addressing")) return 1;
        previous=reference;
    }
    for (unsigned int count=2;count<=RENDER_RIGID_INSTANCE_MAX;++count) {
        const RangeGroup group(count);
        if (RangeImage(f,mesh,group,OrdinaryRanges,reference) ||
            RangeImage(f,mesh,group,PackedRanges,actual) ||
            Check(reference==actual,"every pixel of ordered range group") ||
            RangeImage(f,mesh,group,PackedRanges,actual) ||
            Check(reference==actual,"repeated immutable geometry hit")) {
            fprintf(stderr,"FAIL: rigid ranges stride=%u samples=%u count=%u\n",stride,samples,count);
            return 1;
        }
    }
    const RangeGroup full(RENDER_RIGID_INSTANCE_MAX);
    RangeGroup moved=full;
    moved.worlds[0].values[12]+=.08f;
    moved.worlds[moved.count-1].values[13]-=.3f;
    RangePixels movedReference;
    if (RangeImage(f,mesh,moved,PackedRanges,actual) ||
        RangeImage(f,mesh,moved,OrdinaryRanges,movedReference) ||
        Check(movedReference!=reference && actual==movedReference,"fresh palette on unchanged range addresses") ||
        RangeImage(f,mesh,full,InvalidTail,actual) ||
        Check(actual==empty,"invalid tail leaves every pixel clear") ||
        Check(f.device->recoverDevice()==RENDER_RESULT_OK,"immutable range recovery")) return 1;
    f.context=f.device->immediateContext();
    if (RangeSamples(f,samples) || RangeImage(f,mesh,full,PackedRanges,actual) ||
        Check(actual==reference,"all pixels match the pre-recovery ordinary oracle")) return 1;

    RangeMesh large;
    RangeGroup oversized(2);
    oversized.draws[0].indexCount=196608;
    oversized.draws[1].startIndex=196608;
    if (large.Create(f,stride,RENDER_USAGE_IMMUTABLE,true) ||
        RangeImage(f,large,oversized,OrdinaryRanges,reference) ||
        Check(reference==expectedPair,"oversized padding has no visible contribution") ||
        RangeImage(f,large,oversized,PackedRanges,actual) ||
        Check(actual==reference,"valid un-packable ranges preserve ordered fallback pixels") ||
        RangeImage(f,large,oversized,InvalidTail,actual) ||
        Check(actual==empty,"fallback validates the full group before drawing") ||
        RangeRewrites(f,stride,RENDER_USAGE_DYNAMIC,samples) ||
        RangeRewrites(f,stride,RENDER_USAGE_DEFAULT,samples)) return 1;
    printf("RIGID_RANGES_GPU samples=%u stride=%u counts=2..32 ordered_overlap=1 binding_offsets=1 "
        "immutable_repeat=1 dynamic_discard=1 default_preserve=1 recovery=1 oversized=1 invalid_tail=1 "
        "full_pixel_parity=1\n",samples,stride);
    return 0;
}

int RigidRangeParity() {
    if (Check(SetEnvironmentVariableA("RTS_RIGID_RANGES","1")!=FALSE,"enable range path before device creation"))
        return 1;
    for (unsigned int samples : {1U,8U}) {
        Fixture f;
        if (Check(f.Initialize(samples),"rigid ranges hardware initialization") ||
            RangeSamples(f,samples) || RangeCases(f,36,samples) || RangeCases(f,32,samples)) return 1;
    }
    return 0;
}

// Qualify a different entry point from --rigid-ranges. Range zero lives in
// ordinary VS constants. The remaining entries describe changes, not draws.
struct LitPalette {
    LegacyLogicalState state;
    RenderRigidLightRun entries[RENDER_RIGID_INSTANCE_MAX]={};
    unsigned int size;
    LitPalette(unsigned int stride, unsigned int count) : state(State(6)), size(count) {
        state.pipeline.clipPlaneEnableMask=0;
        state.pipeline.depthStencil.stencilEnable=false;
        state.pipeline.depthStencil.depthFunction=RENDER_COMPARE_ALWAYS;
        state.pipeline.secondaryGradientEnable=true;
        state.pipeline.specularMaterialSource=RENDER_MATERIAL_SOURCE_MATERIAL;
        if (stride==36) state.pipeline.diffuseMaterialSource=RENDER_MATERIAL_SOURCE_COLOR1;
        state.constants.fog.enabled=false;
        state.constants.material.specular=RenderFloat4(.65f,.45f,.7f,1);
        state.constants.material.specularPower=4;
        // Turn the -Z normals toward +Z in eye space. The directional
        // and point lights still operate on the unrotated world positions.
        RenderMatrix4 &view=state.constants.view;
        view.setIdentity();
        view.values[0]=view.values[10]=-1;
        view.values[1]=.045f;
        view.values[14]=.72f;
        for (unsigned int i=0;i<count;++i) {
            RenderRigidLightRun &run=entries[i];
            run.first=i;
            run.globalAmbient=RenderFloat4(.08f+.04f*(i%6),.11f,.14f+.03f*(i%5),1);
            LegacyLightState &light=run.lights[i%LEGACY_LIGHT_COUNT];
            light.enabled=true;
            light.type=(i%2)?RENDER_LIGHT_POINT:RENDER_LIGHT_DIRECTIONAL;
            light.direction=RenderFloat4(.18f,-.24f,.85f,0);
            light.position=RenderFloat4(-.3f+.2f*(i%4),.17f,-1.1f,1);
            light.range=4;
            light.attenuation0=.85f;
            light.attenuation1=.17f;
            light.attenuation2=.04f;
            light.ambient=RenderFloat4(.03f,.12f,.07f,1);
            light.diffuse=RenderFloat4(.7f,.38f+.03f*(i%7),.48f,1);
            light.specular=RenderFloat4(.38f,.52f,.29f,1);
        }
    }
    LegacyLogicalState At(const RangeGroup &group, unsigned int slot) const {
        unsigned int current=0;
        while (current+1<size && entries[current+1].first<=slot) ++current;
        LegacyLogicalState value=state;
        value.constants.world=group.worlds[slot];
        value.constants.globalAmbient=entries[current].globalAmbient;
        for (unsigned int i=0;i<LEGACY_LIGHT_COUNT;++i)
            value.constants.lights[i]=entries[current].lights[i];
        return value;
    }
};

RangeGroup LitGrid(unsigned int count) {
    RangeGroup group(count);
    for (unsigned int i=0;i<count;++i) {
        // Every range has its own visible pixels, including all 32 palette
        // slots. Preserve the independent sentinel in the first cell.
        RenderMatrix4 &world=group.worlds[i];
        world.values[0]=.10f;
        world.values[5]=.17f;
        world.values[10]=.16f+.01f*(i%5);
        world.values[1]=.004f*(i%3);
        world.values[4]=.006f*(i%5)-.012f;
        world.values[12]=-.84f+.24f*(i%8);
        world.values[13]=-.72f+.47f*(i/8);
        world.values[14]=.22f+.01f*(i%8);
    }
    return group;
}

int RejectLitRanges(Fixture &f, const RangeGroup &group, const LitPalette &lights) {
    const auto reject=[&](const RangeGroup &g, const RenderRigidLightRun *changes,
        unsigned int size, const char *message) {
        return Check(f.context->drawLitRigidRanges(g.worlds,g.draws,g.count,changes,size)
            ==RENDER_RESULT_INVALID_ARGUMENT,message);
    };
    const RenderRigidLightRun *changes=lights.entries+1;
    const unsigned int size=lights.size-1;
    int result=reject(group,nullptr,size,"missing light runs");
    result|=Check(f.context->drawLitRigidRanges(nullptr,group.draws,group.count,changes,size)
        ==RENDER_RESULT_INVALID_ARGUMENT &&
        f.context->drawLitRigidRanges(group.worlds,nullptr,group.count,changes,size)
        ==RENDER_RESULT_INVALID_ARGUMENT,"missing lit geometry");
    result|=reject(group,changes,0,"empty light changes");
    result|=reject(group,lights.entries,group.count,"too many light changes");
    RenderRigidLightRun bad[2]={changes[0],changes[1]};
    bad[0].first=0;
    result|=reject(group,bad,2,"light change cannot replace the shared state");
    bad[0].first=bad[1].first;
    result|=reject(group,bad,2,"duplicate light boundary");
    bad[1].first=1;
    result|=reject(group,bad,2,"unordered light boundary");
    bad[1].first=group.count;
    result|=reject(group,bad,2,"light change after the final range");
    RangeGroup invalid=group;
    invalid.draws[group.count-1].startIndex=UINT_MAX;
    result|=reject(invalid,changes,size,"lit last index address");
    invalid=group;
    invalid.draws[group.count-1].baseVertex=INT_MIN;
    result|=reject(invalid,changes,size,"lit last vertex address");
    invalid=group;
    invalid.worlds[0].values[12]+=.05f;
    result|=reject(invalid,changes,size,"lit shared world mismatch");
    invalid=group;
    const unsigned int nan=0x7fc00000U;
    memcpy(&invalid.worlds[group.count-1].values[12],&nan,sizeof(nan));
    result|=reject(invalid,changes,size,"lit nonfinite final world");
    LegacyLogicalState unsupported=lights.At(group,0);
    unsupported.pipeline.alphaTestEnable=true;
    result|=Check(f.SetState(unsupported,f.layout,3)==RENDER_RESULT_OK &&
        f.context->drawLitRigidRanges(group.worlds,group.draws,group.count,changes,size)
        ==RENDER_RESULT_UNSUPPORTED,"alpha-tested lighting requires ordinary geometry");
    return result;
}

enum LitRoute { LitOrdinary, LitPacked, LitEmpty, LitRejected, LitMissingTail };
int LitImage(Fixture &f, const RangeMesh &mesh, const RangeGroup &group,
    const LitPalette &lights, LitRoute route, RangePixels &pixels, bool sentinel=true,
    const LitPalette *primeRuns=nullptr) {
    f.Select32(mesh.stride==32);
    f.vb=mesh.vertex; f.ib=mesh.index;
    if (f.Begin(State(0),3)) return 1;
    int result=Check(f.SetVertex(mesh.vertex,mesh.stride,mesh.stride)==RENDER_RESULT_OK &&
        f.context->setIndexBuffer(mesh.index,RENDER_FORMAT_R16_UINT,2)==RENDER_RESULT_OK,
        "lit ranges bound offsets");
    const LegacyLogicalState first=lights.At(group,0);
    if (!result && route==LitOrdinary) {
        for (unsigned int slot=0;slot<group.count && !result;++slot) {
            const RenderRigidRange &d=group.draws[slot];
            result|=Check(f.SetState(lights.At(group,slot),f.layout,3)==RENDER_RESULT_OK &&
                f.Draw(d.indexCount,d.startIndex,d.baseVertex)==RENDER_RESULT_OK,
                "independent ordinary draw with this slot's world and lights");
        }
        result|=Check(f.SetState(first,f.layout,3)==RENDER_RESULT_OK,"ordinary restores first lights and world");
    } else if (!result && route!=LitEmpty) {
        result|=Check(f.SetState(first,f.layout,3,true)==RENDER_RESULT_OK,"stage shared lit range state");
        if (!result && primeRuns) {
            // Only the run list changes. Clear the pixels without touching the
            // shared state or bindings between two palette draws in one frame.
            result|=Check(f.context->drawLitRigidRanges(group.worlds,group.draws,group.count,
                primeRuns->entries+1,primeRuns->size-1)==RENDER_RESULT_OK &&
                f.context->clear(RenderFloat4(.03f,.07f,.11f,1),1,0)==RENDER_RESULT_OK,
                "prime preceding light runs without resetting bindings");
        }
        if (!result && route==LitRejected)
            result|=RejectLitRanges(f,group,lights);
        else if (!result) {
            const RenderResult expected=route==LitMissingTail?RENDER_RESULT_INVALID_ARGUMENT:RENDER_RESULT_OK;
            result|=Check(f.context->drawLitRigidRanges(group.worlds,group.draws,group.count,
                lights.entries+1,lights.size-1)==expected,"lit range result");
        }
    }
    // No state call on the accelerated path. The ordinary triangle must see
    // the original layout, offsets, world, global ambient and all light slots.
    if (!result && sentinel && (route==LitOrdinary || route==LitPacked))
        result|=Check(f.Draw(3,0,7)==RENDER_RESULT_OK,"ordinary sentinel after lit ranges");
    result|=f.Finish();
    if (result) return result;
    pixels.resize(96*96*4);
    return ReadViewPixels(f,pixels);
}

int LitCompare(Fixture &f, const RangeMesh &mesh, const RangeGroup &group,
    const LitPalette &lights, RangePixels &reference) {
    RangePixels actual;
    // Always probe first, before an ordinary draw could conceal stale state.
    return LitImage(f,mesh,group,lights,LitPacked,actual) ||
        LitImage(f,mesh,group,lights,LitOrdinary,reference) ||
        Check(actual==reference,"exact full-image lit range parity");
}

int LitSamples(Fixture &f, unsigned int samples) {
    return RangeSamples(f,samples) ||
        Check(f.device->supportsLitRigidRanges(),"hardware lit rigid ranges required");
}

int LitUpdates(Fixture &f, unsigned int stride, RenderUsage usage) {
    RangeMesh mesh;
    if (mesh.Create(f,stride,usage)) return 1;
    const RangeGroup pair(2);
    const LitPalette lights(stride,2);
    RangePixels original, changed, actual;
    if (LitCompare(f,mesh,pair,lights,original)) return 1;
    const float x=.24f;
    memcpy(mesh.bytes.data()+7*stride,&x,sizeof(x));
    if (mesh.WriteVertices(f) || LitCompare(f,mesh,pair,lights,changed) ||
        Check(original!=changed,"lit vertex replacement is visible")) return 1;
    mesh.elements[9]=5; // Collapse the second triangle only.
    if (mesh.WriteIndices(f) || LitCompare(f,mesh,pair,lights,actual) ||
        Check(changed!=actual,"lit index replacement is visible")) return 1;
    mesh.elements[9]=7;
    if (mesh.WriteIndices(f) || LitCompare(f,mesh,pair,lights,actual) ||
        Check(actual==changed,"lit index replacement can be reversed")) return 1;

    if (usage==RENDER_USAGE_DYNAMIC) {
        // With the bound VB offset, the first triangle (0,2,3) references
        // absolute vertices 1,3,4. Leave vertex 2 unwritten. Only a contiguous
        // packing copy would read it. The sentinel and range 1 stay intact.
        RangeGroup gapped=pair;
        gapped.draws[0].startIndex=3;
        gapped.draws[0].indexCount=3;
        if (LitImage(f,mesh,gapped,lights,LitOrdinary,original) ||
            Check(f.device->updateBufferResource(mesh.vertex,mesh.bytes.data(),2*stride,0,
                RENDER_BUFFER_UPDATE_DISCARD)==RENDER_RESULT_OK &&
                f.device->updateBufferResource(mesh.vertex,mesh.bytes.data()+3*stride,
                mesh.bytes.size()-3*stride,3*stride,RENDER_BUFFER_UPDATE_NO_OVERWRITE)==RENDER_RESULT_OK,
                "partial writes leave an unreferenced interior gap") ||
            LitCompare(f,mesh,gapped,lights,actual) ||
            Check(original==actual,"gap fallback preserves the original pixels and first lights")) return 1;
        if (LitImage(f,mesh,pair,lights,LitEmpty,original) ||
            Check(f.device->updateBufferResource(mesh.vertex,mesh.bytes.data(),5*stride,0,
                RENDER_BUFFER_UPDATE_DISCARD)==RENDER_RESULT_OK,"discard second range vertices") ||
            LitImage(f,mesh,pair,lights,LitMissingTail,actual) ||
            Check(actual==original,"unwritten lit tail cannot draw its valid prefix")) return 1;
    }
    return 0;
}

int LitSlots(Fixture &f, const RangeMesh &mesh, const RangeGroup &full,
    const LitPalette &lights, const RangePixels &original) {
    RangePixels expected, actual;
    for (unsigned int slot=0;slot<full.count;++slot) {
        LitPalette changed=lights;
        RenderRigidLightRun &entry=changed.entries[slot];
        entry.globalAmbient=RenderFloat4(.02f,.92f,.03f,1);
        for (auto &light : entry.lights) light.enabled=false;
        // Three accelerated submissions in succession, without an intervening
        // oracle draw, changing only this light slot on identical geometry.
        if (LitImage(f,mesh,full,changed,LitOrdinary,expected) ||
            Check(expected!=original,"the changed palette slot has visible pixels") ||
            LitImage(f,mesh,full,lights,LitPacked,actual) || Check(actual==original,"lit slot A") ||
            LitImage(f,mesh,full,changed,LitPacked,actual,true,slot?&lights:nullptr) ||
            Check(actual==expected,"lit slot B") ||
            LitImage(f,mesh,full,lights,LitPacked,actual,true,slot?&changed:nullptr) ||
            Check(actual==original,"lit slot A restored")) {
            fprintf(stderr,"FAIL: lit A/B/A slot=%u stride=%u\n",slot,mesh.stride);
            return 1;
        }
    }
    return 0;
}

int LitCases(Fixture &f, unsigned int stride, unsigned int samples) {
    RangeMesh mesh;
    if (mesh.Create(f,stride,RENDER_USAGE_IMMUTABLE)) return 1;
    RangePixels reference, actual, empty;
    // Unlike the grid, these two meshes overlap. Reverse geometry together
    // with its lights and omit the sentinel to isolate primitive ordering.
    const RangeGroup pair(2);
    const LitPalette pairLights(stride,2);
    RangeGroup reverse=pair;
    LitPalette reversedLights=pairLights;
    for (unsigned int i=0;i<2;++i) {
        reverse.worlds[i]=pair.worlds[1-i];
        reverse.draws[i]=pair.draws[1-i];
        reversedLights.entries[i]=pairLights.entries[1-i];
        reversedLights.entries[i].first=i;
    }
    if (LitImage(f,mesh,pair,pairLights,LitOrdinary,reference,false) ||
        LitImage(f,mesh,pair,pairLights,LitPacked,actual,false) ||
        Check(actual==reference,"overlapping lit ranges retain order") ||
        LitImage(f,mesh,reverse,reversedLights,LitOrdinary,actual,false) ||
        Check(actual!=reference,"reversing overlapping lit draws changes pixels")) return 1;
    for (unsigned int count=2;count<=RENDER_RIGID_INSTANCE_MAX;++count) {
        if (LitCompare(f,mesh,LitGrid(count),LitPalette(stride,count),reference)) {
            fprintf(stderr,"FAIL: lit rigid ranges samples=%u stride=%u count=%u\n",samples,stride,count);
            return 1;
        }
    }
    const RangeGroup full=LitGrid(RENDER_RIGID_INSTANCE_MAX);
    const LitPalette lights(stride,full.count);
    if (LitImage(f,mesh,full,lights,LitEmpty,empty) ||
        LitImage(f,mesh,full,lights,LitOrdinary,actual,false) ||
        Check(actual!=reference && actual!=empty,"lit geometry and independent ordinary sentinel visible") ||
        LitSlots(f,mesh,full,lights,reference) ||
        LitImage(f,mesh,full,lights,LitRejected,actual) ||
        Check(actual==empty,"all malformed light lists and geometry rejected without a prefix")) return 1;

    // Negative controls prove that these lighting terms really reach pixels.
    enum Control { Ambient, Directional, Point, Specular, Disabled };
    for (Control mode : {Ambient,Directional,Point,Specular,Disabled}) {
        LitPalette changed=lights;
        if (mode==Specular) changed.state.pipeline.secondaryGradientEnable=false;
        if (mode==Disabled) changed.state.pipeline.lightingEnable=false;
        for (unsigned int i=0;i<changed.size;++i) {
            RenderRigidLightRun &entry=changed.entries[i];
            if (mode==Ambient) entry.globalAmbient=RenderFloat4(0,0,0,1);
            for (auto &light : entry.lights)
                if ((mode==Directional && light.type==RENDER_LIGHT_DIRECTIONAL) ||
                    (mode==Point && light.type==RENDER_LIGHT_POINT)) light.enabled=false;
        }
        if (LitCompare(f,mesh,full,changed,actual) ||
            Check(actual!=reference,"ordinary lighting control changes the visible result")) {
            fprintf(stderr,"FAIL: lit control=%u stride=%u\n",unsigned(mode),stride);
            return 1;
        }
    }

    // A persists until 7, B until 25, then restore A. Exercise multiple
    // simultaneously enabled slots as well as disabled slots in the runs.
    LitPalette sparse=lights;
    sparse.size=3;
    sparse.entries[1].first=7;
    sparse.entries[1].lights[0]=lights.entries[0].lights[0];
    sparse.entries[1].lights[2]=lights.entries[2].lights[2];
    sparse.entries[1].lights[3]=lights.entries[3].lights[3];
    sparse.entries[2]=lights.entries[0];
    sparse.entries[2].first=25;
    if (LitCompare(f,mesh,full,sparse,actual) ||
        Check(actual!=reference,"sparse changes propagate through the following ranges")) return 1;

    RangeGroup moved=full;
    moved.worlds[0].values[12]+=.05f;
    moved.worlds[full.count-1].values[13]-=.10f;
    if (LitCompare(f,mesh,moved,lights,actual) ||
        Check(actual!=reference,"transforms change pixels independently of cached lit geometry") ||
        Check(f.device->recoverDevice()==RENDER_RESULT_OK,"recover lit ranges hardware")) return 1;
    f.context=f.device->immediateContext();
    if (LitSamples(f,samples) || LitImage(f,mesh,full,lights,LitPacked,actual) ||
        Check(actual==reference,"recovered lit batch matches pre-recovery ordinary image") ||
        LitUpdates(f,stride,RENDER_USAGE_DEFAULT) || LitUpdates(f,stride,RENDER_USAGE_DYNAMIC)) return 1;

    printf("LIT_RIGID_RANGES_GPU samples=%u stride=%u counts=2..32 slots_aba=32 sparse=1 "
        "directional=1 point=1 ambient=1 specular=1 disabled=1 ordered_overlap=1 cached=1 default_preserve=1 "
        "dynamic_discard=1 gapped=1 transforms=1 recovery=1 invalid_tail=1 sentinel=1 full_pixel_parity=1\n",
        samples,stride);
    return 0;
}

int LitRigidRangeParity() {
    if (Check(SetEnvironmentVariableA("RTS_RIGID_RANGES","1")!=FALSE &&
        SetEnvironmentVariableA("RTS_RIGID_LIGHTS","1")!=FALSE,"enable lit ranges before device creation"))
        return 1;
    for (unsigned int samples : {1U,8U}) {
        Fixture f;
        if (Check(f.Initialize(samples),"lit rigid range hardware initialization") ||
            LitSamples(f,samples) || LitCases(f,36,samples) || LitCases(f,32,samples)) return 1;
    }
    return 0;
}

}
int main(int argc, char **argv) {
    if (argc==2 && strcmp(argv[1],"--reuse-rigid-ranges")==0) {
#if defined(_M_X64) && !defined(_M_ARM64EC)
        rts::performance::SelectZeroHourDefaults();
        return Check(SetEnvironmentVariableA("RTS_RIGID_RANGE_REUSE","1") &&
            detail::RigidRangeReuseRequested(),"range reuse explicitly requested") ||
            RigidRangeParity() || LitRigidRangeParity();
#else
        return 77;
#endif
    }
    if (argc==2 && strcmp(argv[1],"--lit-rigid-ranges")==0) return LitRigidRangeParity();
    if (argc==2 && strcmp(argv[1],"--rigid-ranges")==0) return RigidRangeParity();
    Fixture f;
    if (Check(f.Initialize(),"real D3D11 instancing fixture initialization")) return 1;
    int result=Rejections(f);
    for (unsigned int scenario=0;scenario<8 && !result;++scenario) {
        std::vector<unsigned char> reference(96*96*4), actual(reference.size());
        result|=Image(f,scenario,false,reference);
        result|=Image(f,scenario,true,actual);
        result|=Check(reference==actual,"all pixels ordinary/instanced parity");
        if (scenario==7 && !result) {
            std::vector<unsigned char> noSpecular(reference.size()), oldApi(reference.size());
            result|=Image(f,scenario,false,noSpecular,true,true,false,true,false);
            result|=Check(noSpecular!=reference,"secondary gradient specular has visible contribution with rotated live View");
            result|=Image(f,scenario,true,oldApi,true,true,false,true,true,false);
            result|=Check(oldApi==reference,"old ordinary state then instanced draw keeps full pixel parity");
        }
        bool varied=false;
        for (size_t i=4;i<reference.size();i+=4)
            varied=varied || memcmp(reference.data(),reference.data()+i,4)!=0;
        result|=Check(varied,"render contains geometry beyond clear color");
        if (scenario>=5 && scenario<=6 && !result) {
            std::vector<unsigned char> noSamples(reference.size());
            result|=Image(f,scenario,false,noSamples,false);
            result|=Check(noSamples!=reference,"sampled texture/shadow combiner changes complete image");
            if (scenario==6 && !result) {
                std::vector<unsigned char> noProjectedShadow(reference.size());
                result|=Image(f,scenario,false,noProjectedShadow,true,false);
                result|=Check(noProjectedShadow!=reference,"ordinary projected shadow makes a visible pixel contribution");
            }
        }
        if (scenario==2 && !result) {
            result|=Check(f.device->recoverDevice()==RENDER_RESULT_OK &&
                f.device->supportsRigidInstancing(),"device recovery recreates instanced resources");
            f.context=f.device->immediateContext();
            std::vector<unsigned char> recovered(reference.size());
            result|=Image(f,scenario,true,recovered);
            result|=Check(recovered==reference,"recovered instanced pipeline pixel parity");
        }
        printf("INSTANCING_GPU path=DrawIndexedInstanced scenario=%u instances=%u batches=%u full_pixel_parity=%u\n",
            scenario,scenario==4?32U:3U,scenario==4?4U:1U,result==0?1U:0U);
        if (scenario>=5 && scenario<=6) printf("INSTANCING_TEXTURE_PARITY case=%s texture_stages=2 sampled_contribution_verified=%u full_pixel_parity=%u\n",
            scenario==5?"two-stage-add-signed":"opaque-shadow-mask-and-ordinary-projected-shadow",
            result==0?1U:0U,result==0?1U:0U);
    }
    f.Select32(true);
    for (unsigned int scenario=0;scenario<8 && !result;++scenario) {
        std::vector<unsigned char> reference(96*96*4), actual(reference.size());
        result|=Image(f,scenario,false,reference);
        result|=Image(f,scenario,true,actual);
        result|=Check(reference==actual,"exact32 all pixels ordinary/instanced parity");
        if (scenario==7 && !result) {
            std::vector<unsigned char> noSpecular(reference.size()), oldApi(reference.size());
            result|=Image(f,scenario,false,noSpecular,true,true,false,true,false);
            result|=Check(noSpecular!=reference,"secondary gradient specular has visible contribution with rotated live View");
            result|=Image(f,scenario,true,oldApi,true,true,false,true,true,false);
            result|=Check(oldApi==reference,"old ordinary state then instanced draw keeps full pixel parity");
        }
        bool varied=false;
        for (size_t i=4;i<reference.size();i+=4)
            varied=varied || memcmp(reference.data(),reference.data()+i,4)!=0;
        result|=Check(varied,"exact32 geometry contributes visible pixels");
        if (!result) {
            std::vector<unsigned char> sentinelsOnly(reference.size());
            result|=Image(f,scenario,false,sentinelsOnly,true,true,false,false);
            result|=Check(sentinelsOnly!=reference,"exact32 batch contributes pixels beyond ordinary sentinels");
        }
        if (scenario>=5 && scenario<=6 && !result) {
            std::vector<unsigned char> noSamples(reference.size());
            result|=Image(f,scenario,false,noSamples,false);
            result|=Check(noSamples!=reference,"exact32 sampled combiner visible contribution");
        }
        if (scenario==2 && !result) {
            std::vector<unsigned char> fallbackOrdinary(reference.size()), fallbackInstanced(reference.size());
            result|=Image(f,scenario,false,fallbackOrdinary,true,true,true);
            result|=Image(f,scenario,true,fallbackInstanced,true,true,true);
            result|=Check(fallbackOrdinary==reference && fallbackInstanced==reference,
                "missing COLOR1 sources preserve exact material/ambient/emissive/specular defaults");
            result|=Check(f.device->recoverDevice()==RENDER_RESULT_OK && f.device->supportsRigidInstancing(),
                "recovery recreates both eagerly admitted layouts");
            f.context=f.device->immediateContext();
            std::vector<unsigned char> recovered(reference.size());
            result|=Image(f,scenario,true,recovered);
            result|=Check(recovered==reference,"exact32 recovered full pixel parity");
            // Recovered colored path remains usable as well, with its own oracle.
            f.Select32(false);
            std::vector<unsigned char> coloredOrdinary(reference.size()), coloredInstanced(reference.size());
            result|=Image(f,scenario,false,coloredOrdinary);
            result|=Image(f,scenario,true,coloredInstanced);
            result|=Check(coloredOrdinary==coloredInstanced,"recovered32/36 pipeline swap full pixel parity");
            f.Select32(true);
        }
        printf("INSTANCING_GPU32 path=DrawIndexedInstanced stride=32 diffuse_present=0 scenario=%u instances=%u batches=%u dynamic_discards=%u full_pixel_parity=%u\n",
            scenario,scenario==4?32U:3U,scenario==4?4U:1U,scenario==4?4U:1U,result==0?1U:0U);
        if (scenario==2) printf("INSTANCING_DEFAULT32 color1_material_fallback=%u ambient_lighting=%u recovery_and_layout_swap=%u\n",
            result==0?1U:0U,result==0?1U:0U,result==0?1U:0U);
    }
    if (!result) result|=RouteImages(f);
    if (!result) result|=ModulationCases(f);
    return result;
}
