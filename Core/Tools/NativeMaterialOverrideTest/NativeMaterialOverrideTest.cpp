// CPU-only mock environment. Product methods are included mechanically from
// tracked source; this file does not reimplement the override algorithm.
#include "Renderer/RendererDevice.h"
#include "Renderer/GameDirectionalLights.h"
#include "Renderer/MeshLightEnvironment.h"
#include "Renderer/MeshProfile.h"
#include <cstring>
#include "Renderer/LegacyColorPacking.h"
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include "../../Libraries/Source/WWVegas/WW3D2/NativeMeshTemplates.h"
#include "../../Libraries/Source/WWVegas/WW3D2/NativeMeshVisit.h"
#endif
#include <assert.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include <functional>
#include <memory>
#include <optional>
#include "contracts.inc"
#if !defined(FIXTURE_GENERALS) && defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && \
    !defined(_M_ARM64EC) && (defined(_CPPRTTI) || defined(__cpp_rtti))
#include "Lib/NativePerformance.h"
#include <typeinfo>
#define RTS_HAS_MAPPER_STREAM 1
#if !defined(RTS_DEBUG) && !defined(WWDEBUG)
#define RTS_HAS_TREAD_MATERIAL 1
#endif
#endif

struct Vector2 {
    union { float X; float U; }; union { float Y; float V; };
    Vector2(float x=0,float y=0):X(x),Y(y){}
};
struct Vector3 {
    float X,Y,Z; Vector3(float x=0,float y=0,float z=0):X(x),Y(y),Z(z){}
    Vector3 operator+(const Vector3 &v)const{return Vector3(X+v.X,Y+v.Y,Z+v.Z);}
};
struct Row4 {
    float X,Y,Z,W;
    float operator[](unsigned i) const {return i==0 ? X : i==1 ? Y : i==2 ? Z : W;}
};
class Matrix4x4 {
    Row4 rows[4];
public:
    Matrix4x4(){Make_Identity();}
    Row4 &operator[](int i){return rows[i];}
    const Row4 &operator[](int i)const{return rows[i];}
    void Make_Identity(){memset(rows,0,sizeof(rows));rows[0].X=rows[1].Y=rows[2].Z=rows[3].W=1;}
};
class Matrix3D : public Matrix4x4 {
public:
    explicit Matrix3D(bool = false){}
    void Get_Z_Vector(Vector3 *v)const{*v=Vector3(0,0,1);}
    void Get_Translation(Vector3 *v)const{*v=Vector3();}
    void Obj_Look_At(const Vector3 &,const Vector3 &,float){Make_Identity();}
};
namespace WWMath {
    float Floor(float x){return floorf(x);}
    float Clamp(float x,float low,float high){return x<low?low:(x>high?high:x);}
}
namespace WW3D {
    bool Is_Snapshot_Activated(){return false;}
    unsigned int syncTime=1000; bool sorting=true;
    unsigned int Get_Sync_Time(){return syncTime;}
    bool coloring=false;
    bool Is_Coloring_Enabled(){return coloring;}
    bool Is_Sorting_Enabled(){return sorting;}
}
class TextureClass {};
struct LightEnvironmentClass {
    int count = 0;
    unsigned point = 0;
    Vector3 ambient, diffuse[4], direction[4], center[4], pointAmbient[4], pointDiffuse[4];
    float inner[4] = {}, outer[4] = {};
    int Get_Light_Count() const {return count;}
    const Vector3 &Get_Equivalent_Ambient() const {return ambient;}
    const Vector3 &Get_Light_Diffuse(int i) const {return diffuse[i];}
    const Vector3 &Get_Light_Direction(int i) const {return direction[i];}
    bool isPointLight(int i) const {return (point & (1U << i)) != 0;}
    const Vector3 &getPointCenter(int i) const {return center[i];}
    const Vector3 &getPointAmbient(int i) const {return pointAmbient[i];}
    const Vector3 &getPointDiffuse(int i) const {return pointDiffuse[i];}
    float getPointIrad(int i) const {return inner[i];}
    float getPointOrad(int i) const {return outer[i];}
};
class TextureMapperClass {
public:
    enum { MAPPER_ID_LINEAR_OFFSET=1 };
    virtual ~TextureMapperClass(){}
    virtual int Mapper_ID()const=0;
    virtual void Apply(int)=0;
    unsigned int Stage=0;
    int Get_Stage()const{return Stage;}
};
class ScaleTextureMapperClass : public TextureMapperClass {
public:
    Vector2 Scale;
    ScaleTextureMapperClass():Scale(1,1){}
    void Apply(int);
#ifndef FIXTURE_GENERALS
    virtual void Calculate_Texture_Matrix(Matrix4x4 &)=0;
#endif
};
class LinearOffsetTextureMapperClass : public ScaleTextureMapperClass {
public:
    Vector2 CurrentUVOffset,UVOffsetDeltaPerMS;
    unsigned int LastUsedSyncTime; bool ClampFix; int mapperID;
    LinearOffsetTextureMapperClass():CurrentUVOffset(.1f,.2f),
        UVOffsetDeltaPerMS(.001f,.002f),LastUsedSyncTime(900),ClampFix(false),mapperID(MAPPER_ID_LINEAR_OFFSET){}
    int Mapper_ID()const{return mapperID;}
    void Set_LastUsedSyncTime(unsigned int t){LastUsedSyncTime=t;}
    unsigned int Get_LastUsedSyncTime(){return LastUsedSyncTime;}
    void Get_Current_UV_Offset(Vector2 &v){v=CurrentUVOffset;}
    void Set_Current_UV_Offset(const Vector2 &v){CurrentUVOffset=v;}
#ifdef FIXTURE_GENERALS
    void Apply(int);
#else
    void Calculate_Texture_Matrix(Matrix4x4 &);
#endif
};
#ifdef FIXTURE_GENERALS
class MeshBuilderClass { public: enum {MAX_STAGES=2}; };
#else
class MeshBuilderClass { public: enum {MAX_STAGES=8}; };
#endif
class MeshMatDescClass { public: enum {MAX_TEX_STAGES=2}; };
class VertexMaterialClass {
public:
    rts::render::LegacyMaterialState Material; bool CRCDirty;
    TextureMapperClass *Mapper[8]={}; unsigned int UVSource[8]={1,1,2,3,4,5,6,7};
    bool UseLighting=true;
    rts::render::RenderMaterialSource AmbientColorSource=rts::render::RENDER_MATERIAL_SOURCE_MATERIAL;
    rts::render::RenderMaterialSource DiffuseColorSource=rts::render::RENDER_MATERIAL_SOURCE_COLOR1;
    rts::render::RenderMaterialSource EmissiveColorSource=rts::render::RENDER_MATERIAL_SOURCE_MATERIAL;
    VertexMaterialClass():CRCDirty(false){
        Material.diffuse=rts::render::RenderFloat4(.2f,.4f,.6f,.8f);}
    const rts::render::LegacyMaterialState &Get_Renderer_Material_State()const{return Material;}
    bool Get_Lighting(){return UseLighting;}
    unsigned int Get_Ambient_Color_Source(){return AmbientColorSource;}
    unsigned int Get_Diffuse_Color_Source(){return DiffuseColorSource;}
    unsigned int Get_Emissive_Color_Source(){return EmissiveColorSource;}
    unsigned int Get_UV_Source(unsigned int i){return UVSource[i];}
    TextureMapperClass *Peek_Mapper(unsigned int i=0){return Mapper[i];}
    float Get_Opacity()const; void Set_Opacity(float);
    void Get_Diffuse(Vector3 *)const; void Set_Diffuse(float,float,float);
};
class ShaderClass {
public:
    // Values mirror both title ShaderClass contracts; the default is opaque ONE/ZERO.
    enum {SRCBLEND_ZERO=0,SRCBLEND_ONE=1,SRCBLEND_SRC_ALPHA=2,DSTBLEND_ZERO=0,DSTBLEND_SRC_COLOR=2,DSTBLEND_ONE_MINUS_SRC_ALPHA=5,ALPHATEST_DISABLE=0,ALPHATEST_ENABLE=1};
    int source,dest,alphaTest; ShaderClass():source(SRCBLEND_ONE),dest(DSTBLEND_ZERO),alphaTest(ALPHATEST_DISABLE){}
    void Set_Src_Blend_Func(int v){source=v;}
    void Set_Dst_Blend_Func(int v){dest=v;}
    int Get_Dst_Blend_Func()const{return dest;}
    int Get_Src_Blend_Func()const{return source;}
    int Get_Alpha_Test()const{return alphaTest;}
};
class RenderObjClass {
public:
    enum {USER_DATA_MATERIAL_OVERRIDE=7};
    struct Material_Override {int type;Vector2 customUVOffset;
        Material_Override():type(USER_DATA_MATERIAL_OVERRIDE),customUVOffset(.3f,.7f){}};
};
class MeshGeometryClass {public:enum {SORT=1};};
class MeshModelClass : public MeshGeometryClass {
public:
    enum {ALIGNED=2,ORIENTED=4,SKIN=8};unsigned int flags,passCount;
    MeshModelClass():flags(0),passCount(1){} unsigned int Get_Flag(unsigned int f)const{return flags&f;}
    unsigned int Get_Pass_Count()const{return passCount;}
};
struct Sphere {};
class MeshClass {
public:
    MeshModelClass model; float alpha,scale; bool additive,disabled;
    unsigned int base;void *user;Matrix3D transform;Sphere sphere;
    MeshClass():alpha(1),scale(1),additive(false),disabled(false),base(17),user(0){}
    unsigned int Get_Base_Vertex_Offset()const{return base;}
    MeshModelClass *Peek_Model(){return &model;}
    bool Is_Attached_Plain_Mesh() const { return true; }
    int Num_Refs() const {return 1;}
    void Release_Ref();
    MeshClass *parent=nullptr;
    MeshClass *Get_Container() const {return parent;}
    bool Are_Sub_Object_Transforms_Dirty() const {return false;}
    void *Get_User_Data(){return user;}
    float Get_Alpha_Override()const{return alpha;}
    bool Is_Additive()const{return additive;}
    float Get_ObjectScale()const{return scale;}
    bool identityTransform=true;
    const Matrix3D &Get_Transform(bool &identity)const{identity=identityTransform;return transform;}
    const Matrix3D &Get_Transform_No_Validity_Check(bool &identity)const{return Get_Transform(identity);}
    const Matrix3D &Get_Transform()const{return transform;}
    const Sphere &Get_Bounding_Sphere()const{return sphere;}
#ifdef _WIN64
    rts::render::MeshLightEnvironment inputs;
    const rts::render::MeshLightEnvironment *lighting = nullptr;
    const auto *Get_Lighting_Environment() const {return lighting;}
#else
    LightEnvironmentClass *Get_Lighting_Environment(){return 0;}
#endif
    void Prefetch_Native_Lighting()const{}
    bool Is_Disabled_By_Debugger()const{return disabled;}
};
class Camera {Matrix3D transform;public:const Matrix3D &Get_Transform()const{return transform;}};
class MeshRenderer {Camera camera;public:Camera *Peek_Camera(){return &camera;}} TheDX8MeshRenderer;
class DX8RendererDebugger {public:static bool enabled;static bool Is_Enabled(){return enabled;}};
bool DX8RendererDebugger::enabled=false;
const unsigned int VERTEX_BUFFER_OVERFLOW=~0U;
bool m_gForceMultiply=false;
unsigned int failures=0,scopeDepth=0,scopeAdmissions=0;
#define CHECK(c) do{if(!(c)){++failures;fprintf(stderr,"line %u: %s\n",unsigned(__LINE__),#c);}}while(0)
#define WWASSERT(c) CHECK(c)
#define SNAPSHOT_SAY(x) ((void)0)
void MeshClass::Release_Ref(){CHECK(false);}

namespace rts {namespace render {
// Minimal command carrier and owner pin model, not an ABI/lifecycle test.
struct GameRenderCommand {
    GameRenderCommandType type;const void *input;size_t inputBytes;
#ifdef RTS_HAS_MAPPER_STREAM
    unsigned value0,value1,value2;
#endif
};
#ifdef RTS_HAS_MAPPER_STREAM
// Record both sides of the production continuation boundary. A callback
// consumes the current setter and invalidates the borrowed view.
struct MapperProbe {
    enum Op { Matrix, Coordinate, Mode };
    struct Event {Op op;unsigned stage;bool streamed;};
    std::vector<Event> events;
    void (*callback)(ScaleTextureMapperClass &)=nullptr;
    ScaleTextureMapperClass *mapper=nullptr;
    unsigned service=0;
    bool Submitted(Op op,unsigned stage,bool streamed){
        if(!mapper)return true;
        CHECK(scopeDepth>0);
        events.push_back({op,stage,streamed});
        if(events.size()!=service)return true;
        callback(*mapper);
        return false;
    }
} mapperProbe;
class ThreadedRenderOwnerView {};
#endif
class IGameRenderClientNativeOwner {
public:
    std::function<void(const LegacyVertexMaterialState &)> materialPoll;
    bool operational,refuseCommand;unsigned int commands,failureCount;
#ifdef _WIN64
    bool IsReadyForRendering() const {return operational;}
    unsigned lightCalls = 0;
    RenderFloat4 ambient;
    LegacyLightState lights[LEGACY_LIGHT_COUNT];
    void (*nestedLight)() = nullptr;
    RenderResult SetGameLightEnvironmentSnapshot(const RenderFloat4 &color,
            const LegacyLightState (&values)[LEGACY_LIGHT_COUNT]){
        CHECK(scopeDepth > 0);
        ++lightCalls;
        if(nestedLight){
            auto callback = nestedLight;
            nestedLight = nullptr;
            callback();
        }
        ambient = color;
        for(unsigned i = 0; i < LEGACY_LIGHT_COUNT; ++i) lights[i] = values[i];
        return refuseCommand ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
    }
#endif
    unsigned int rigidFlushCalls=0,rigidFailCall=0,rigidBegins=0,rigidEnds=0;
    bool rigidHint=false;const void *rigidGeometry=0,*rigidCategory=0;
    IGameRenderClientNativeOwner():operational(true),refuseCommand(false),commands(0),failureCount(0){}
    RenderResult FlushGameRigidDraws(){
        ++rigidFlushCalls;
        if(rigidFailCall==rigidFlushCalls){RecordGameFailure(RENDER_RESULT_FAILED);return RENDER_RESULT_FAILED;}
        return RENDER_RESULT_OK;
    }
    RenderResult BeginGameRigidDrawScope(const void *geometry,const void *category){
        CHECK(!rigidHint && geometry!=0 && category!=0);++rigidBegins;
        rigidHint=true;rigidGeometry=geometry;rigidCategory=category;return RENDER_RESULT_OK;
    }
    void EndGameRigidDrawScope(){CHECK(rigidHint);++rigidEnds;rigidHint=false;rigidGeometry=rigidCategory=0;}
    bool IsInitialized()const{return operational;} bool IsOperational()const{return operational;}
    void RecordGameFailure(RenderResult){++failureCount;}
    // Extracted production cases pass diagnostic provenance without changing failure semantics.
    void RecordGameFailure(RenderResult r,const char *,unsigned int){RecordGameFailure(r);}
    RenderResult ExecuteGameRenderCommand(const GameRenderCommand &);
#ifdef RTS_HAS_MAPPER_STREAM
    enum class MapperEdit {Material, Matrix, Coordinate, Mode};
    bool m_measureMeshState=true;
    unsigned m_mapperMaterials=0,m_mapperStarts=0,m_mapperComplete=0;
    unsigned m_treadContinuations=0, treadSetters=0;
    mutable unsigned viewChecks=0;
    ThreadedRenderOwnerView view;
    const ThreadedRenderOwnerView *PreparePinnedView() const {
        ++viewChecks;
        return scopeDepth && operational ? &view : nullptr;
    }
    template<MapperEdit Edit>
    RenderResult ExecuteMapperEdit(const ThreadedRenderOwnerView &,const GameRenderCommand &command,bool &clean){
        static_assert(Edit==MapperEdit::Material);
        clean=!materialPoll;
        return ExecuteGameRenderCommand(command);
    }
    template<MapperEdit Edit> bool SubmitMapperEdit(const ThreadedRenderOwnerView &borrow,
            const GameRenderCommand &command,bool tread){
        CHECK(&borrow==&view);
        if(tread)++treadSetters;
        if constexpr(Edit==MapperEdit::Matrix){
            CHECK(command.type==GAME_RENDER_COMMAND_SET_TRANSFORM && command.inputBytes==sizeof(RenderMatrix4));
            CHECK(TrackLegacyTransform(static_cast<LegacyTransformSlot>(command.value0),
                static_cast<const RenderMatrix4 *>(command.input)->values));
            return mapperProbe.Submitted(MapperProbe::Matrix,command.value0-GAME_TRANSFORM_TEXTURE0,true);
        }else{
            CHECK(command.type==GAME_RENDER_COMMAND_SET_TEXTURE_STAGE_STATE);
            if constexpr(Edit==MapperEdit::Coordinate){
                CHECK(command.value1==GAME_TEXTURE_STAGE_COORDINATE_INDEX);
                CHECK(TryTrackTextureCoordinate(command.value0,command.value2,false,false,false));
                return mapperProbe.Submitted(MapperProbe::Coordinate,command.value0,true);
            }else{
                CHECK(command.value1==GAME_TEXTURE_STAGE_TRANSFORM_FLAGS);
                CHECK(TryTrackTextureTransformMode(command.value0,command.value2,false));
                return mapperProbe.Submitted(MapperProbe::Mode,command.value0,true);
            }
        }
    }
#endif
} owner;
class NativeGameRenderOwnerScope {
public:
    NativeGameRenderOwnerScope(){++scopeDepth;++scopeAdmissions;}
    ~NativeGameRenderOwnerScope(){--scopeDepth;}
    IGameRenderClientNativeOwner *Get() const {return &owner;}
};
#ifdef RTS_HAS_MAPPER_STREAM
// The native owner fixture covers real device admission. Here the real
// stream hands each typed command to a synchronous, controllable mock.
using NativeW3D2=IGameRenderClientNativeOwner;
class GameRigidDrawBatch {
public:
    struct AdmissionDiagnostics {static void Increment(unsigned &v){++v;}};
};
static thread_local NativeW3D2 *mapperOwner=nullptr;
class GameMapperStream {
    NativeW3D2 *previous=nullptr;
    bool active=false;
public:
    ~GameMapperStream();
    static bool TreadStreamEnabled();
    bool TryPublish(const NativeGameRenderOwnerScope &,const LegacyVertexMaterialState &,RenderResult &,
                    const ThreadedRenderOwnerView ** = nullptr);
    static unsigned TryApply(unsigned,unsigned,const Matrix4x4 &);
    static unsigned ApplyMapper(unsigned,unsigned,const Matrix4x4 &,const ThreadedRenderOwnerView *);
};
// Select the native branch only inside this extracted CPU-only fragment.
#ifndef RTS_RENDERER_HAS_D3D11
#define RTS_RENDERER_HAS_D3D11 1
#define FIXTURE_UNDEFINE_D3D11 1
#endif
#include "mapper-stream.inc"
#ifdef FIXTURE_UNDEFINE_D3D11
#undef FIXTURE_UNDEFINE_D3D11
#undef RTS_RENDERER_HAS_D3D11
#endif
#endif
// Instrument the category's owner barrier and synchronous hint contract. The
// fixture never batches draws; the included product category decides eligibility.
RenderResult FlushGameRigidDraws(){NativeGameRenderOwnerScope scope;return scope.Get()->FlushGameRigidDraws();}
RenderResult BeginGameRigidDrawScope(const void *geometry,const void *category){return owner.BeginGameRigidDrawScope(geometry,category);}
void EndGameRigidDrawScope(){owner.EndGameRigidDrawScope();}
class GameRigidDrawHintScope {
    bool enabled;
public:
    GameRigidDrawHintScope(bool value,const void *geometry,const void *category):enabled(value){
        if(enabled)(void)BeginGameRigidDrawScope(geometry,category);
    }
    ~GameRigidDrawHintScope(){if(enabled)EndGameRigidDrawScope();}
private:
    GameRigidDrawHintScope(const GameRigidDrawHintScope &);
    GameRigidDrawHintScope &operator=(const GameRigidDrawHintScope &);
};
void SetGameMaterial(const VertexMaterialClass *);
void SetGameTexture(unsigned int,TextureClass *){}
#ifndef _WIN64
void SetGameLightEnvironment(LightEnvironmentClass *){}
#endif
void SetGameShader(const ShaderClass &){} // Pipeline-only; never refresh material.
void ApplyGameRenderStateChanges(){}     // Pipeline-only; never refresh material.
void SetGameRenderState(GameRenderState state,unsigned int value){
    LegacyPipelineState p;GetTrackedLegacyPipelineState(&p);
    if(state==GAME_RENDER_STATE_ALPHA_REFERENCE)p.alphaReference=value;
    if(state==GAME_RENDER_STATE_NORMALIZE_NORMALS)p.normalizeNormals=value!=0;
    TrackLegacyPipelineState(p);
}
void SetGameTextureStageState(unsigned int i,GameTextureStageState state,unsigned int value){
    LegacyPipelineState p;GetTrackedLegacyPipelineState(&p);
    if(state==GAME_TEXTURE_STAGE_COORDINATE_INDEX)p.textureStages[i].textureCoordinateIndex=value&255;
    if(state==GAME_TEXTURE_STAGE_TRANSFORM_FLAGS){p.textureStages[i].textureTransformEnable=value!=0;p.textureStages[i].textureTransformCount=value;}
    TrackLegacyPipelineState(p);
#ifdef RTS_HAS_MAPPER_STREAM
    mapperProbe.Submitted(state==GAME_TEXTURE_STAGE_COORDINATE_INDEX ? MapperProbe::Coordinate : MapperProbe::Mode,i,false);
#endif
}
void SetGameTransform(GameRenderTransformSlot slot,const Matrix4x4 &m){
    float v[16];for(unsigned int r=0;r<4;++r){v[r]=m[r].X;v[4+r]=m[r].Y;v[8+r]=m[r].Z;v[12+r]=m[r].W;}
    CHECK(TrackLegacyTransform(static_cast<LegacyTransformSlot>(slot),v));
#ifdef RTS_HAS_MAPPER_STREAM
    if(slot>=GAME_TRANSFORM_TEXTURE0)mapperProbe.Submitted(MapperProbe::Matrix,slot-GAME_TRANSFORM_TEXTURE0,false);
#endif
}
#ifdef _WIN64
class GameRigidMeshScope {
    NativeGameRenderOwnerScope pin;
public:
    GameRigidMeshScope() = default;
    enum class LaneResult { Declined, World, Appended };
    struct CategoryRun {
        const void *geometry=nullptr, *category=nullptr;
        unsigned baseVertex=0;
        unsigned short startIndex=0, triangles=0, minVertex=0, vertices=0;
    };
    template<class... Args> LaneResult TryCategoryDraw(Args...){CHECK(false);return LaneResult::Declined;}
    template<class... Args> LaneResult TryLaneDraw(Args...){CHECK(false);return LaneResult::Declined;}
    static inline bool publishWorld=false;
    bool TryLane(const MeshLightEnvironment *lights, const Matrix3D &world, bool &applied) {
        if(!publishWorld)return false;
        CHECK(!lights&&!applied&&scopeDepth==1);
        SetGameTransform(GAME_TRANSFORM_WORLD,world);
        return true;
    }
    explicit GameRigidMeshScope(const Matrix3D &world){SetGameTransform(GAME_TRANSFORM_WORLD,world);}
};
#endif
}}
#include "owner-material.inc"
#include "material-values.inc"
#include "mapper.inc"
#include "material-facade.inc"

struct CapturedDraw {rts::render::LegacyLogicalState state;bool sorted,rigid;const void *geometry,*category;};
std::vector<CapturedDraw> captured;
class DX8PolygonRendererClass {
public:
    void Capture(bool sorted){CapturedDraw draw;CHECK(rts::render::GetTrackedLegacyLogicalState(&draw.state));draw.sorted=sorted;draw.rigid=rts::render::owner.rigidHint;draw.geometry=rts::render::owner.rigidGeometry;draw.category=rts::render::owner.rigidCategory;captured.push_back(draw);}
#ifdef _WIN64
    bool strip=false;
    unsigned int pinnedDraws=0;
    bool Is_Strip() const{return strip;}
    struct Range {unsigned short startIndex,triangles,minVertex,vertices;};
    Range Get_Rigid_Range()const{return {};}
    void Render_Rigid(rts::render::GameRigidMeshScope &,int base,const void *category){
        CHECK(!strip && base>=0 && scopeDepth==1);++pinnedDraws;
        rts::render::GameRigidDrawHintScope hint(true,this,category);
        Capture(false);
    }
#endif
    void Render(unsigned int){
#ifdef _WIN64
        if(rts::render::GameRigidMeshScope::publishWorld)CHECK(!scopeDepth);
#endif
        Capture(false);
    }
    void Render_Sorted(unsigned int,const Sphere &){Capture(true);}
};
class PolyRenderTaskClass {
public:
    DX8PolygonRendererClass *renderer;MeshClass *mesh;PolyRenderTaskClass *next;
    PolyRenderTaskClass(DX8PolygonRendererClass *r,MeshClass *m):renderer(r),mesh(m),next(0){}
    DX8PolygonRendererClass *Peek_Polygon_Renderer(){return renderer;}
    MeshClass *Peek_Mesh(){return mesh;}
    PolyRenderTaskClass *Get_Next_Visible(){return next;}
    MeshClass *Detach(){CHECK(false);return mesh;}
    void Set_Next_Visible(PolyRenderTaskClass *v){next=v;}
};
class DX8TextureCategoryClass {
public:
    VertexMaterialClass *material;ShaderClass shader;unsigned int pass,clears;PolyRenderTaskClass *render_task_head;
    unsigned idleRigidCount=0,idleRigidLimit=0,renderListEpoch=0;
    PolyRenderTaskClass *idleRigidTasks=nullptr;
    bool renderingList=false,clearingList=false,listCleared=false;
    explicit DX8TextureCategoryClass(VertexMaterialClass *m):material(m),pass(0),clears(0),render_task_head(0){}
    ~DX8TextureCategoryClass(){Clear_Render_List();}
    void Retire_Rigid_Task(PolyRenderTaskClass *task){delete task;}
    TextureClass *Peek_Texture(unsigned int){return 0;}
    const VertexMaterialClass *Peek_Material(){return material;}
    const ShaderClass &Get_Shader(){return shader;}
    void Add(DX8PolygonRendererClass *r,MeshClass *m){PolyRenderTaskClass **p=&render_task_head;while(*p)p=&(*p)->next;*p=new PolyRenderTaskClass(r,m);}
    void Clear_Render_List(){listCleared=true;++renderListEpoch;++clears;while(render_task_head){PolyRenderTaskClass *p=render_task_head;render_task_head=p->next;delete p;}}
    void Render();
};
#include "category.inc"

bool Near(float a,float b){return fabsf(a-b)<.00001f;}
void CheckMaterial(const CapturedDraw &d,float opacity,float x,float y,float z){
    CHECK(Near(d.state.constants.material.diffuse.w,opacity));
    CHECK(Near(d.state.constants.material.diffuse.x,x));
    CHECK(Near(d.state.constants.material.diffuse.y,y));
    CHECK(Near(d.state.constants.material.diffuse.z,z));
}
void CheckUV(const CapturedDraw &d,float u,float v){
    CHECK(Near(d.state.constants.textureTransforms[0].values[8],u));
    CHECK(Near(d.state.constants.textureTransforms[0].values[9],v));
    CHECK(d.state.pipeline.textureStages[0].textureTransformEnable);
    CHECK(d.state.pipeline.textureStages[0].textureTransformCount==2);
    CHECK(d.state.pipeline.textureStages[0].textureCoordinateIndex==1);
}
void TestInstances(bool additive,bool customUV,float alpha,bool sorting,bool checkWorld=false){
    using namespace rts::render;
    captured.clear();ResetTrackedLegacyState();WW3D::syncTime=1000;
    VertexMaterialClass material;LinearOffsetTextureMapperClass mapper;
    material.Mapper[0]=&mapper;
    MeshClass changed,ordinary,sorted;RenderObjClass::Material_Override overrideValue;
    changed.alpha=alpha;changed.additive=additive;
    MeshClass parent;
    if(checkWorld){
        changed.parent=ordinary.parent=sorted.parent=&parent;
        changed.identityTransform=false;
        changed.transform[0].W=12.25f;
        ordinary.transform[0].W=-11; // Identity must win over stale transform storage.
    }
    if(customUV)changed.user=&overrideValue;
    sorted.model.flags=MeshGeometryClass::SORT;WW3D::sorting=sorting;
    DX8PolygonRendererClass renderer;DX8TextureCategoryClass category(&material);
    category.Add(&renderer,&changed);category.Add(&renderer,&ordinary);category.Add(&renderer,&sorted);
    category.Render();CHECK(captured.size()==3);CHECK(category.render_task_head==0);
    if(captured.size()==3){
        CheckMaterial(captured[0],alpha==1?.8f:alpha,additive&&alpha!=1?alpha:.2f,additive&&alpha!=1?alpha:.4f,additive&&alpha!=1?alpha:.6f);
        CheckUV(captured[0],customUV?.3f:.2f,customUV?.7f:.4f);
        CheckMaterial(captured[1],.8f,.2f,.4f,.6f);CheckUV(captured[1],.2f,.4f);
        CheckMaterial(captured[2],.8f,.2f,.4f,.6f);CheckUV(captured[2],.2f,.4f);
        CHECK(captured[2].sorted==sorting);CHECK(!captured[0].sorted && !captured[1].sorted);
        if(checkWorld){
            CHECK(captured[0].state.constants.world.values[12]==12.25f);
            CHECK(captured[1].state.constants.world.values[12]==0.0f);
            CHECK(!captured[0].rigid&&!captured[1].rigid);
        }
        // Simulate later material/mapper/tracked-state changes: accepted draw
        // snapshots must remain immutable for both immediate and sorted lanes.
        material.Set_Opacity(.11f);material.Set_Diffuse(.9f,.8f,.7f);
        mapper.Set_Current_UV_Offset(Vector2(.88f,.99f));SetGameMaterial(&material);
        CheckMaterial(captured[0],alpha==1?.8f:alpha,additive&&alpha!=1?alpha:.2f,additive&&alpha!=1?alpha:.4f,additive&&alpha!=1?alpha:.6f);
        CheckUV(captured[0],customUV?.3f:.2f,customUV?.7f:.4f);
        CheckMaterial(captured[2],.8f,.2f,.4f,.6f);CheckUV(captured[2],.2f,.4f);
    }
    // Restoration before the deliberate later mutation above is also observed
    // by both following meshes; mapper sync must not accumulate custom delta.
    CHECK(mapper.Get_LastUsedSyncTime()==1000);CHECK(scopeDepth==0);
}
void TestNonLinearAndRefusal(){
    using namespace rts::render;
    captured.clear();ResetTrackedLegacyState();VertexMaterialClass material;
    LinearOffsetTextureMapperClass mapper;mapper.mapperID=99;material.Mapper[0]=&mapper;
    MeshClass mesh;RenderObjClass::Material_Override data;mesh.user=&data;
    DX8PolygonRendererClass renderer;DX8TextureCategoryClass category(&material);
    category.Add(&renderer,&mesh);category.Render();CHECK(captured.size()==1);
    if(!captured.empty()){CheckMaterial(captured[0],.8f,.2f,.4f,.6f);CheckUV(captured[0],.2f,.4f);}
    const unsigned int commands=owner.commands;owner.operational=false;SetGameMaterial(&material);
    CHECK(owner.commands==commands);CHECK(scopeDepth==0);owner.operational=true;
    mapper.Set_LastUsedSyncTime(123);owner.refuseCommand=true;SetGameMaterial(&material);
    CHECK(mapper.Get_LastUsedSyncTime()==123);CHECK(owner.failureCount>0);CHECK(scopeDepth==0);owner.refuseCommand=false;
}
void TestPendingAndDisabled(){
    captured.clear();VertexMaterialClass material;MeshClass mesh;mesh.alpha=.2f;
    DX8PolygonRendererClass renderer;
    {DX8TextureCategoryClass category(&material);mesh.base=VERTEX_BUFFER_OVERFLOW;
        category.Add(&renderer,&mesh);category.Render();CHECK(captured.empty());CHECK(category.render_task_head!=0);CHECK(category.clears==0);}
    {DX8TextureCategoryClass category(&material);mesh.base=17;mesh.disabled=true;DX8RendererDebugger::enabled=true;
        category.Add(&renderer,&mesh);category.Render();CHECK(captured.empty());CHECK(category.render_task_head==0);DX8RendererDebugger::enabled=false;}
    CHECK(Near(material.Get_Opacity(),.8f));CHECK(scopeDepth==0);
}
void TestRigidCategoryContract(){
    using namespace rts::render;
    // Every exclusion is evaluated by the mechanically included category body.
    for(unsigned int exclusion=0;exclusion<16;++exclusion){
        captured.clear();ResetTrackedLegacyState();VertexMaterialClass material;
        LinearOffsetTextureMapperClass mapper;MeshClass mesh;RenderObjClass::Material_Override data;
        DX8PolygonRendererClass renderer;DX8TextureCategoryClass category(&material);
        WW3D::sorting=true;
        if(exclusion==1)material.Mapper[0]=&mapper;
        if(exclusion==2)material.Mapper[1]=&mapper;
        if(exclusion==3)mesh.model.passCount=2;
        if(exclusion==4)category.pass=1;
        if(exclusion==5)mesh.model.flags=MeshModelClass::SKIN;
        if(exclusion==6)mesh.model.flags=MeshModelClass::ALIGNED;
        if(exclusion==7)mesh.model.flags=MeshModelClass::ORIENTED;
        if(exclusion==8)mesh.model.flags=MeshGeometryClass::SORT;
        if(exclusion==9)mesh.scale=2;
        if(exclusion==10)mesh.alpha=.5f;
        if(exclusion==11)mesh.user=&data;
        if(exclusion==12)category.shader.alphaTest=ShaderClass::ALPHATEST_ENABLE;
        if(exclusion==13)category.shader.source=ShaderClass::SRCBLEND_SRC_ALPHA;
        if(exclusion==14)category.shader.dest=ShaderClass::DSTBLEND_ONE_MINUS_SRC_ALPHA;
        DX8RendererDebugger::enabled=exclusion==15;
        const unsigned int begins=owner.rigidBegins,ends=owner.rigidEnds,flushes=owner.rigidFlushCalls;
        category.Add(&renderer,&mesh);category.Render();
        CHECK(captured.size()==1);CHECK(category.render_task_head==0);
        const bool eligible=exclusion==0;
#ifdef _WIN64
        CHECK(renderer.pinnedDraws==(eligible?1U:0U));
#endif
        CHECK(owner.rigidBegins-begins==(eligible?1U:0U));CHECK(owner.rigidEnds-ends==(eligible?1U:0U));
        CHECK(owner.rigidFlushCalls-flushes==(eligible?2U:3U));
        if(captured.size()==1){CHECK(captured[0].rigid==eligible);
            CHECK(captured[0].geometry==(eligible?static_cast<const void *>(&renderer):0));
            CHECK(captured[0].category==(eligible?static_cast<const void *>(&category):0));}
        CHECK(!owner.rigidHint && owner.rigidGeometry==0 && owner.rigidCategory==0 && scopeDepth==0);
    }
    DX8RendererDebugger::enabled=false;
#ifdef _WIN64
    {
        captured.clear();ResetTrackedLegacyState();VertexMaterialClass material;MeshClass mesh;
        DX8PolygonRendererClass renderer;DX8TextureCategoryClass category(&material);
        renderer.strip=true;category.Add(&renderer,&mesh);category.Render();
        CHECK(renderer.pinnedDraws==0 && captured.size()==1 && captured[0].rigid);
        CHECK(!owner.rigidHint && scopeDepth==0);
    }
#endif
    // Start/end barrier failures must clear tasks and must not replay a callback.
    for(unsigned int barrier=1;barrier<=2;++barrier){
        captured.clear();ResetTrackedLegacyState();VertexMaterialClass material;MeshClass mesh;
        DX8PolygonRendererClass renderer;DX8TextureCategoryClass category(&material);
        const unsigned int failureCount=owner.failureCount;
        owner.rigidFailCall=owner.rigidFlushCalls+barrier;
        category.Add(&renderer,&mesh);category.Render();owner.rigidFailCall=0;
        CHECK(captured.size()==barrier-1);CHECK(category.render_task_head==0 && category.clears==1);
        CHECK(owner.failureCount==failureCount+1);CHECK(!owner.rigidHint && scopeDepth==0);
    }
}
void TestDirectionalSnapshots(){
    using namespace rts::render;
    struct Environment {
        Vector3 diffuse[LEGACY_LIGHT_COUNT], direction[LEGACY_LIGHT_COUNT];
        int point = -1;
        const Vector3 &Get_Light_Diffuse(int i)const{return diffuse[i];}
        const Vector3 &Get_Light_Direction(int i)const{return direction[i];}
        bool isPointLight(int i)const{return point==i;}
    } env;
    struct LightOwner {
        Environment &environment;
        GameDirectionalLights &cache;
        int calls = 0;
        int count = 0;
        RenderFloat4 expectedAmbient;
        RenderResult SetGameLightEnvironmentSnapshot(const RenderFloat4 &ambient,
            const LegacyLightState (&lights)[LEGACY_LIGHT_COUNT]){
            ++calls;
            CHECK(!memcmp(&ambient,&expectedAmbient,sizeof(ambient)));
            RenderResult nested = RENDER_RESULT_OK;
            CHECK(!cache.TryPublish(environment,0,ambient,*this,nested));
            for(int i=0;i<int(LEGACY_LIGHT_COUNT);++i){
                LegacyLightState expected;
                if(i<count){
                    expected.enabled=true;
                    expected.type=RENDER_LIGHT_DIRECTIONAL;
                    const Vector3 &d=environment.diffuse[i], &v=environment.direction[i];
                    expected.diffuse=RenderFloat4(d.X,d.Y,d.Z,0);
                    expected.direction=RenderFloat4(-v.X,-v.Y,-v.Z,0);
                    if(i==0)expected.specular=RenderFloat4(1,1,1,0);
                }
                const LegacyLightState &actual=lights[i];
                CHECK(actual.enabled==expected.enabled && actual.type==expected.type);
                CHECK(!memcmp(&actual.diffuse,&expected.diffuse,sizeof(RenderFloat4)));
                CHECK(!memcmp(&actual.direction,&expected.direction,sizeof(RenderFloat4)));
                CHECK(!memcmp(&actual.specular,&expected.specular,sizeof(RenderFloat4)));
                CHECK(!memcmp(&actual.ambient,&expected.ambient,sizeof(RenderFloat4)));
                CHECK(!memcmp(&actual.position,&expected.position,sizeof(RenderFloat4)));
                CHECK(actual.range==0 && actual.falloff==1 && actual.attenuation0==1 &&
                    actual.attenuation1==0 && actual.attenuation2==0 && actual.theta==0 && actual.phi==0);
            }
            return calls==3 ? RENDER_RESULT_FAILED : RENDER_RESULT_OK;
        }
    };
    GameDirectionalLights cache;
    LightOwner receiver{env,cache};
    RenderResult result=RENDER_RESULT_OK;
    for(int count : {4,4,3,0,1,2,4,0}){
        receiver.count=count;
        receiver.expectedAmbient=RenderFloat4(.125f*receiver.calls,0,.5f,1);
        for(int i=0;i<count;++i){
            env.diffuse[i]=Vector3(.5f,float(receiver.calls),float(i));
            env.direction[i]=Vector3(-0.f,float(-i),float(i+receiver.calls));
        }
        const int before=receiver.calls;
        CHECK(cache.TryPublish(env,count,receiver.expectedAmbient,receiver,result));
        CHECK(receiver.calls==before+1);
        CHECK(result==(receiver.calls==3 ? RENDER_RESULT_FAILED : RENDER_RESULT_OK));
        env.point=count-1;
        if(count)CHECK(!cache.TryPublish(env,count,receiver.expectedAmbient,receiver,result));
        env.point=-1;
        CHECK(receiver.calls==before+1);
    }
    CHECK(!cache.TryPublish(env,-1,receiver.expectedAmbient,receiver,result));
    CHECK(!cache.TryPublish(env,LEGACY_LIGHT_COUNT+1,receiver.expectedAmbient,receiver,result));
}
#ifdef _WIN64
void TestAmbientConversion(){
    using namespace rts::render;
    GameDirectionalLights scratch;
    const auto compare = [&](float x, float y, float z){
        const RenderFloat4 expected=DecodeLegacyAmbientColor(PackLegacyARGB(x,y,z,0.f));
        for(int i=0;i<2;++i){
            const RenderFloat4 actual=scratch.QuantizeAmbient(x,y,z);
            CHECK(memcmp(&expected,&actual,sizeof(actual))==0);
        }
    };
    compare(0.f,-0.f,0.f);
    compare(-0.f,0.f,-0.f);
    compare(1.2f,-.1f,.498f);
    compare(NAN,INFINITY,-INFINITY);
    for(int i=0;i<=255;++i)compare(i/255.f,.3f,.25f);
#if defined(_M_X64) || defined(__x86_64__)
    const unsigned saved=_mm_getcsr();
    _MM_SET_ROUNDING_MODE(_MM_ROUND_DOWN);
    compare(.5f,.25f,.125f);
    _MM_SET_ROUNDING_MODE(_MM_ROUND_UP);
    compare(.5f,.25f,.125f);
    _mm_setcsr(saved);
#endif
}
void TestMeshLightInputs(){
    using namespace rts::render;
    static_assert(sizeof(MeshLightEnvironment) == 292, "compact active lights and point data");
    MeshClass mesh;
    LightEnvironmentClass source;
    source.ambient = Vector3(-.1f,.498f,1.2f);
    for(int i=0;i<4;++i){
        source.diffuse[i]=Vector3(.25f*i,-0.f,1.f);
        source.direction[i]=Vector3(-0.f,float(i),-float(i+1));
        source.center[i]=Vector3(float(i),3.f,4.f);
        source.pointAmbient[i]=Vector3(.125f,.25f,.75f);
        source.pointDiffuse[i]=Vector3(.9f,float(i),.3f);
        source.inner[i]=float(i+1);
        source.outer[i]=i==0 ? source.inner[i] : float(i+5);
    }
    const auto same=[](const auto &a,const auto &b){return memcmp(&a,&b,sizeof(a))==0;};
    // Compare both extracted adapters on every mask, including shortening a
    // previously mixed list. Ignore only the padding between state members.
    for(int count : {4,3,2,1,0,4}){
        source.count=count;
        for(unsigned mask=0;mask<(1u<<count);++mask){
            source.point=mask;
            const unsigned before=owner.lightCalls;
            SetGameLightEnvironment(&source);
            const RenderFloat4 ambient=owner.ambient;
            LegacyLightState expected[LEGACY_LIGHT_COUNT];
            for(unsigned i=0;i<LEGACY_LIGHT_COUNT;++i)expected[i]=owner.lights[i];
            LightEnvironmentClass temporary=source;
            mesh.lighting=mesh.inputs.Capture(&temporary);
            temporary=LightEnvironmentClass();
            SetGameLightEnvironment(mesh.Get_Lighting_Environment());
            CHECK(owner.lightCalls==before+2 && same(owner.ambient,ambient));
            for(unsigned i=0;i<LEGACY_LIGHT_COUNT;++i){
                const auto &a=expected[i], &b=owner.lights[i];
                CHECK(a.enabled==b.enabled && a.type==b.type &&
                    same(a.diffuse,b.diffuse) && same(a.specular,b.specular) &&
                    same(a.ambient,b.ambient) && same(a.position,b.position) &&
                    same(a.direction,b.direction) && same(a.range,b.range) &&
                    same(a.falloff,b.falloff) && same(a.attenuation0,b.attenuation0) &&
                    same(a.attenuation1,b.attenuation1) && same(a.attenuation2,b.attenuation2) &&
                    same(a.theta,b.theta) && same(a.phi,b.phi));
            }
        }
    }
    // Reuse the same input object and mask, then switch each slot back
    // to directional without shrinking. A nested call must use its own
    // values and leave the outer mixed snapshot and ambient untouched.
    source.count=4;source.point=15;
    source.center[0]=Vector3(17,18,19);
    source.inner[0]=2.f;source.outer[0]=8.f;
    const unsigned beforeMixed=owner.lightCalls;
    owner.nestedLight=[](){
        LightEnvironmentClass nested;
        nested.count=1;nested.ambient=Vector3(1,0,1);
        MeshLightEnvironment inputs;
        SetGameLightEnvironment(inputs.Capture(&nested));
    };
    SetGameLightEnvironment(mesh.inputs.Capture(&source));
    CHECK(owner.lightCalls==beforeMixed+2 && owner.lights[0].type==RENDER_LIGHT_POINT &&
        owner.lights[0].position.x==17 && owner.lights[0].range==8 &&
        owner.lights[0].attenuation1==.05f && owner.lights[0].attenuation2==.125f &&
        owner.ambient.x==0 && owner.ambient.y>0);
    source.point=0;
    SetGameLightEnvironment(&source);
    const LegacyLightState defaults;
    for(const auto &slot:owner.lights)
        CHECK(slot.enabled && slot.type==RENDER_LIGHT_DIRECTIONAL &&
            same(slot.ambient,defaults.ambient) && same(slot.position,defaults.position) &&
            same(slot.range,defaults.range) && same(slot.attenuation1,defaults.attenuation1) &&
            same(slot.attenuation2,defaults.attenuation2));
    // Enqueue while the previous point environment is installed, then
    // replace it before the category resolves its mesh's live state.
    VertexMaterialClass material;
    DX8TextureCategoryClass category(&material);
    DX8PolygonRendererClass renderer;
    captured.clear();ResetTrackedLegacyState();
    category.Add(&renderer,&mesh);
    source.count=1;source.point=0;
    mesh.lighting=mesh.inputs.Capture(&source);
    const unsigned calls=owner.lightCalls;
    owner.nestedLight=[](){
        LightEnvironmentClass nested;
        nested.count=2;
        SetGameLightEnvironment(&nested);
    };
    category.Render();
    CHECK(owner.lightCalls==calls+2 && owner.lights[0].enabled && !owner.lights[1].enabled &&
          owner.lights[0].direction.z==1.f && scopeDepth==0);
    category.Add(&renderer,&mesh);
    mesh.lighting=mesh.inputs.Capture<LightEnvironmentClass>(nullptr);
    category.Render();
    CHECK(!mesh.Get_Lighting_Environment() && owner.lightCalls==calls+2);
    const unsigned failuresBefore=owner.failureCount;
    for(int count : {-1,5}){
        source.count=count;
        SetGameLightEnvironment(mesh.inputs.Capture(&source));
    }
    CHECK(owner.failureCount==failuresBefore+2 && owner.lightCalls==calls+2);
    owner.operational=false;
    SetGameLightEnvironment(mesh.inputs.Capture(&source));
    owner.operational=true;
    CHECK(owner.failureCount==failuresBefore+2);
    source.count=1;
    owner.refuseCommand=true;
    SetGameLightEnvironment(mesh.inputs.Capture(&source));
    owner.refuseCommand=false;
    CHECK(owner.failureCount==failuresBefore+3 && owner.lightCalls==calls+3 && scopeDepth==0);
}
#endif

#ifdef RTS_HAS_MAPPER_STREAM
void TestMapperCallback(bool enabled,unsigned service,bool tread=false){
    using namespace rts::render;
    ResetTrackedLegacyState();
    WW3D::syncTime=1000;
    VertexMaterialClass material;
    LinearOffsetTextureMapperClass mapper;
    material.Mapper[0]=&mapper;
    material.UVSource[0]=3;
    mapperProbe={};
    mapperProbe.mapper=&mapper;
    mapperProbe.service=service;
    mapperProbe.callback=[](ScaleTextureMapperClass &live){live.Stage=1;};
    const auto starts=owner.m_mapperStarts, completed=owner.m_mapperComplete;
    const auto publications=owner.m_mapperMaterials, commands=owner.commands;
#ifdef RTS_HAS_TREAD_MATERIAL
    if(tread){
        const auto checks=owner.viewChecks, continuations=owner.m_treadContinuations, writes=owner.treadSetters;
        LegacyVertexMaterialState base;
        CHECK(SetGameTreadMaterial(&material,base));
        CHECK(owner.viewChecks==checks+1 && owner.m_treadContinuations==continuations+1);
        CHECK(owner.treadSetters==writes+(service?service:3));
    }else
#endif
        SetGameMaterial(&material);
    mapperProbe.mapper=nullptr;
    CHECK(!scopeDepth && !mapperOwner && owner.commands==commands+1);
    CHECK(owner.m_mapperMaterials==publications+enabled && owner.m_mapperStarts==starts+enabled);
    CHECK(owner.m_mapperComplete==completed+(enabled && !service));
    CHECK(mapper.Stage==(service ? 1U : 0U) && mapper.Get_LastUsedSyncTime()==1000);
    const auto &events=mapperProbe.events;
    CHECK(events.size()==3);
    if(events.size()!=3)return;
    const unsigned uvStage=service==1 ? 1U : 0U;
    const unsigned modeStage=service && service<3 ? 1U : 0U;
    CHECK(events[0].op==MapperProbe::Matrix && events[0].stage==0 && events[0].streamed==enabled);
    CHECK(events[1].op==MapperProbe::Coordinate && events[1].stage==uvStage &&
          events[1].streamed==(enabled && service!=1));
    CHECK(events[2].op==MapperProbe::Mode && events[2].stage==modeStage &&
          events[2].streamed==(enabled && (!service || service==3)));
    LegacyLogicalState state;
    CHECK(GetTrackedLegacyLogicalState(&state));
    CHECK(Near(state.constants.textureTransforms[0].values[8],.2f));
    CHECK(Near(state.constants.textureTransforms[0].values[9],.4f));
    CHECK(state.constants.textureTransforms[1].values[8]==0);
    const auto *stages=state.pipeline.textureStages;
    CHECK(stages[uvStage].textureCoordinateIndex==3);
    CHECK(stages[1-uvStage].textureCoordinateIndex==1-uvStage);
    CHECK(stages[modeStage].textureTransformCount==2 && stages[modeStage].textureTransformEnable);
    CHECK(!stages[1-modeStage].textureTransformCount && !stages[1-modeStage].textureTransformEnable);
}
#endif

#ifdef RTS_HAS_TREAD_MATERIAL
void TestTreadMaterial(bool enabled){
    using namespace rts::render;
    namespace mp=rts::mesh_profile;
    captured.clear();ResetTrackedLegacyState();WW3D::syncTime=1000;
    VertexMaterialClass material;
    LinearOffsetTextureMapperClass mapper,replacement,extra;
    material.Mapper[0]=&mapper;
    extra.Stage=7;
    MeshClass first,second,ordinary;
    RenderObjClass::Material_Override a,b;
    first.user=&a;second.user=&b;b.customUVOffset=Vector2(.63f,.31f);
    DX8PolygonRendererClass renderer;
    DX8TextureCategoryClass category(&material);
    category.Add(&renderer,&first);category.Add(&renderer,&second);category.Add(&renderer,&ordinary);
    unsigned polls=0;
    owner.materialPoll=[&](const LegacyVertexMaterialState &state){
        ++polls;
        CHECK(scopeDepth==1);
        if(polls==2 || polls==5){
            CHECK(captured.size()==(polls==2?0U:1U));
            CHECK(mapper.LastUsedSyncTime==1000);
            CHECK(Near(mapper.CurrentUVOffset.X,polls==2?.3f:.63f));
            CHECK(Near(mapper.CurrentUVOffset.Y,polls==2?.7f:.31f));
            CHECK(state.textureStageResetMask==0xfe);
        }
        if(polls==3 || polls==6){
            CHECK(captured.size()==(polls==3?1U:2U));
            CHECK(!state.textureStageResetMask && !state.lightingEnable);
            for(unsigned i=0;i<8;++i)CHECK(state.textureCoordinateIndex[i]==i);
            CHECK(Near(mapper.CurrentUVOffset.X,.2f)&&Near(mapper.CurrentUVOffset.Y,.4f));
            CHECK(mapper.LastUsedSyncTime==1000);
        }
        if(polls==3){
            // The reset must complete before the next base is sampled.
            material.Set_Diffuse(.91f,.82f,.73f);
            material.Material.specularPower=11;
            material.AmbientColorSource=RENDER_MATERIAL_SOURCE_COLOR2;
            material.UVSource[7]=5;
            WW3D::coloring=true;
        }
        if(polls==4 || polls==5){
            CHECK(state.material.specularPower==11 && !state.lightingEnable);
            CHECK(state.ambientMaterialSource==RENDER_MATERIAL_SOURCE_COLOR2);
            CHECK(state.textureCoordinateIndex[7]==5 && state.textureStageResetMask==0xfe);
        }
        if(polls==5){
            // Publication retains the pre-poll base. Both mapper lookups
            // and the UV source used for Apply must see these changes.
            material.Mapper[0]=&replacement;
            material.Mapper[7]=&extra;
            material.UVSource[0]=3;
            material.UVSource[7]=4;
            WW3D::coloring=false;
        }
        if(polls==7){
            CHECK(state.textureStageResetMask==0x7e && state.lightingEnable);
            CHECK(state.textureCoordinateIndex[0]==3 && state.textureCoordinateIndex[7]==4);
        }
    };
    static long long tick=0;
    mp::Row row;
    row.Start([]{return ++tick;},1,1);
    {
        mp::Scope rigid(mp::Rigid);
        category.Render();
    }
    row.Stop();owner.materialPoll={};
    CHECK(polls==7 && !scopeDepth && !mapperOwner);
    CHECK(row.treadBases==(enabled?2U:0U) && row.treadResets==(enabled?2U:0U));
    CHECK(row.treadRestores==(enabled?1U:0U)); // Last restore falls back at stage seven.
    CHECK(captured.size()==3);
    if(captured.size()==3){
        CheckUV(captured[0],.3f,.7f);CheckMaterial(captured[0],.8f,.2f,.4f,.6f);
        CheckMaterial(captured[1],.8f,.91f,.82f,.73f);
        for(unsigned i=1;i<3;++i){
            CHECK(captured[i].state.pipeline.textureStages[0].textureCoordinateIndex==3);
            CHECK(captured[i].state.pipeline.textureStages[7].textureCoordinateIndex==4);
            CHECK(captured[i].state.pipeline.textureStages[7].textureTransformEnable);
            CHECK(Near(captured[i].state.constants.textureTransforms[0].values[8],.2f));
        }
    }
    struct DerivedMapper : LinearOffsetTextureMapperClass {} derived;
    row.Start([]{return ++tick;},2,2);
    {
        mp::Scope rigid(mp::Rigid);
        for(int exclusion=0;exclusion<8;++exclusion){
            VertexMaterialClass candidate;MeshClass mesh;mesh.user=&a;
            DX8TextureCategoryClass excluded(&candidate);candidate.Mapper[0]=&mapper;
            mapper.Stage=0;
            if(exclusion==0)candidate.Mapper[0]=&derived;
            if(exclusion==1)candidate.Mapper[7]=&extra;
            if(exclusion==2)mesh.scale=2;
            if(exclusion==3)mesh.additive=true;
            if(exclusion==4)mesh.alpha=.6f;
            if(exclusion==5)excluded.shader.alphaTest=ShaderClass::ALPHATEST_ENABLE;
            if(exclusion==6)excluded.shader.source=ShaderClass::SRCBLEND_SRC_ALPHA;
            if(exclusion==7)mapper.Stage=1;
            excluded.Add(&renderer,&mesh);excluded.Render();
        }
    }
    row.Stop();
    CHECK(row.mappedOverrides==8 && !row.treadBases && !row.treadResets && !row.treadRestores);
    CHECK(!scopeDepth && !mapperOwner);

    // Reject the override, then accept its reset and restoration. No retry
    // and no mapper Apply are allowed for the refused material command.
    VertexMaterialClass refused;
    LinearOffsetTextureMapperClass stopped;
    refused.Mapper[0]=&stopped;
    DX8TextureCategoryClass retry(&refused);
    retry.Add(&renderer,&first);
    const auto failuresBefore=owner.failureCount;
    const auto acceptedBefore=owner.commands;
    polls=0;
    owner.materialPoll=[&](const LegacyVertexMaterialState &){
        owner.refuseCommand=++polls==2;
        if(owner.refuseCommand)stopped.Stage=1;
        if(polls==3){
            LegacyLogicalState current;
            CHECK(GetTrackedLegacyLogicalState(&current));
            CHECK(!current.pipeline.textureStages[1].textureTransformEnable);
            stopped.Stage=0;
        }
    };
    retry.Render();owner.materialPoll={};owner.refuseCommand=false;
    CHECK(polls==4 && owner.commands==acceptedBefore+3 && owner.failureCount>failuresBefore);
    CHECK(!scopeDepth && !mapperOwner);
}
#endif

int main(int argc,char **argv){
    if(argc==3 && !strcmp(argv[1],"--tread-stream")){
#ifdef RTS_HAS_TREAD_MATERIAL
        using namespace rts::render;
        rts::performance::SelectZeroHourDefaults();
        const bool enabled=!strcmp(argv[2],"enabled");
        CHECK(GameMapperStream::TreadStreamEnabled()==enabled);
        if(enabled){
            for(unsigned service=0;service<=3;++service)TestMapperCallback(true,service,true);
            const auto clean=owner.m_treadContinuations;
            GameRigidMeshScope::publishWorld=true;
            TestInstances(false,true,1,true,true);
            GameRigidMeshScope::publishWorld=false;
            CHECK(owner.m_treadContinuations==clean+2); // Override and restoration only.
            // The material callbacks mutate UV sources and mapper layout.
            // Every such service must revoke the concrete view.
            const auto before=owner.m_treadContinuations;
            TestTreadMaterial(true);
            CHECK(owner.m_treadContinuations==before);
        }
        return failures?1:0;
#else
        return 77;
#endif
    }
    if(argc==3 && !strcmp(argv[1],"--tread-material")){
#ifdef RTS_HAS_TREAD_MATERIAL
        if(!strcmp(argv[2],"default"))CHECK(_putenv_s("RTS_TREAD_MATERIAL","")==0);
        rts::performance::SelectZeroHourDefaults();
        const bool unstreamed=!strcmp(argv[2],"unstreamed");
        CHECK(rts::render::MapperStreamEnabled()!=unstreamed);
        TestTreadMaterial(!strcmp(argv[2],"enabled") || unstreamed);
        return failures?1:0;
#else
        return 77;
#endif
    }
    if(argc==2&&!strcmp(argv[1],"--tread-world")){
#if defined(RTS_HAS_MAPPER_STREAM) && defined(RTS_HAS_MESH_PROFILE) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
        namespace mp=rts::mesh_profile;
        rts::performance::SelectZeroHourDefaults();
        rts::render::GameRigidMeshScope::publishWorld=true;
        static long long tick=0;
        mp::Row row;
        row.Start([]{return ++tick;},1,1);
        {
            mp::Scope rigid(mp::Rigid);
            TestInstances(false,true,1,true,true);
            TestInstances(true,true,.6f,true,true);
        }
        row.Stop();
        CHECK(row.treadAttempts==4&&row.treadPublished==4&&!row.treadLightsOnly);
        CHECK(row.mappedOverrides==2&&row.alphaOverrides==1);
        CHECK(row.calls[mp::MaterialOverride]==2&&row.calls[mp::OverrideDraw]==2);
        return failures?1:0;
#else
        return 77;
#endif
    }
    if(argc==3 && !strcmp(argv[1],"--mapper-callback")){
#ifdef RTS_HAS_MAPPER_STREAM
        const bool useDefault=!strcmp(argv[2],"default");
        if(useDefault)CHECK(_putenv_s("RTS_MAPPER_STREAM","")==0);
        const bool enabled=useDefault || !strcmp(argv[2],"enabled");
        rts::performance::SelectZeroHourDefaults();
        CHECK(rts::render::MapperStreamEnabled()==enabled);
        TestMapperCallback(enabled,0);
        TestMapperCallback(enabled,1);
        TestMapperCallback(enabled,2);
        return failures?1:0;
#else
        return 77;
#endif
    }
    TestDirectionalSnapshots();
    TestInstances(false,false,.25f,true);TestInstances(true,false,.4f,true);
    TestInstances(false,true,1,true);TestInstances(false,true,.5f,true);
    TestInstances(true,true,.6f,true);TestInstances(false,true,1,false);
    TestNonLinearAndRefusal();TestPendingAndDisabled();TestRigidCategoryContract();
#ifdef _WIN64
    TestAmbientConversion();
    TestMeshLightInputs();
#endif
    printf("failures=%u captured_owner_scopes=%u balanced=%u\n",failures,scopeAdmissions,scopeDepth);
    return failures?1:0;
}
