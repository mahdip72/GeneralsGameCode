// Actual shared mesh-category Render/Add/Clear and pooled task lifetime code are
// mechanically included below. Geometry/material/renderer interfaces are doubles.
#include <cassert>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <vector>
#include <algorithm>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <new>
#include <type_traits>
#include <utility>
#include "Renderer/MeshProfile.h"
#ifdef RTS_HAS_MESH_PROFILE
#include "../../Libraries/Source/WWVegas/WW3D2/NativeMeshSchedule.h"
#endif
#include "../../Libraries/Source/WWVegas/WW3D2/NativeMeshTaskPage.h"
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__))
#include "../../Libraries/Source/WWVegas/WW3D2/NativeMeshTemplates.h"
#include "../../Libraries/Source/WWVegas/WW3D2/NativeMeshVisit.h"
#if !defined(_M_ARM64EC)
#include "../../Libraries/Source/WWVegas/WW3D2/NativePlayerVisit.h"
#include "../../Libraries/Source/WWVegas/WW3D2/NativeMeshWalk.h"
#endif
#endif

static unsigned failures=0, flushCalls=0, failAt=0, retains=0, releases=0;
static bool stickyFailure=false;
static std::vector<int> rendered;
#define CHECK(x) do { if (!(x)) { ++failures; std::fprintf(stderr,"line %u: %s\n",unsigned(__LINE__),#x); } } while(0)
#define WWASSERT(x) assert(x)
#define SNAPSHOT_SAY(x) do {} while(0)
#define VERTEX_BUFFER_OVERFLOW 0xffffU

static unsigned allocations=0, frees=0;
template<class T,int Count> class AutoPoolClass {
public:
    static void *operator new(std::size_t bytes){++allocations;return ::operator new(bytes);}
    static void operator delete(void *ptr){++frees;::operator delete(ptr);}
};
struct Vector2 { float X=0,Y=0; float operator[](int i)const{return i?Y:X;} };
struct Vector3 { float X=0,Y=0,Z=0; Vector3 operator+(const Vector3&)const{return *this;}
    float operator[](int i)const{return i==0?X:i==1?Y:Z;} };
struct Matrix3D {
    bool unit=false;
    void Make_Identity(){unit=true;} void Get_Translation(Vector3*)const{} void Get_Z_Vector(Vector3*)const{}
    void Obj_Look_At(const Vector3&,const Vector3&,float){}
};
struct CameraClass { Matrix3D transform; const Matrix3D& Get_Transform()const{return transform;} };
struct MeshRendererDouble { CameraClass camera; CameraClass* Peek_Camera(){return &camera;} } TheDX8MeshRenderer;
struct LightEnvironmentClass {};
struct TextureClass {};
struct TextureMapperClass { enum { MAPPER_ID_LINEAR_OFFSET=1 }; int Mapper_ID()const{return 1;} };
struct LinearOffsetTextureMapperClass:TextureMapperClass {
    unsigned Get_LastUsedSyncTime()const{return 0;} void Set_LastUsedSyncTime(unsigned){}
    void Get_Current_UV_Offset(Vector2&)const{} void Set_Current_UV_Offset(const Vector2&){}
};
struct VertexMaterialClass {
    float opacity=1; Vector3 diffuse; mutable unsigned mapperReads=0;
    TextureMapperClass* Peek_Mapper(unsigned=0)const{++mapperReads;return nullptr;}
    float Get_Opacity()const{return opacity;} void Set_Opacity(float v){opacity=v;}
    void Get_Diffuse(Vector3* p)const{*p=diffuse;} void Set_Diffuse(float,float,float){}
};
struct ShaderClass {
    enum { SRCBLEND_ONE=1,SRCBLEND_SRC_ALPHA=2,SRCBLEND_ZERO=0,
        DSTBLEND_ZERO=0,DSTBLEND_ONE_MINUS_SRC_ALPHA=2,DSTBLEND_SRC_COLOR=3,ALPHATEST_DISABLE=0 };
    unsigned Get_Bits()const{return 0;} int Get_Dst_Blend_Func()const{return DSTBLEND_ZERO;}
    int Get_Src_Blend_Func()const{return SRCBLEND_ONE;} int Get_Alpha_Test()const{return ALPHATEST_DISABLE;}
    void Set_Src_Blend_Func(int){} void Set_Dst_Blend_Func(int){}
};
struct MeshMatDescClass { enum {MAX_TEX_STAGES=2}; };
struct MeshGeometryClass { enum {SORT=8}; };
struct DX8PolygonRendererClass;
struct PolygonList {
    std::vector<DX8PolygonRendererClass *> values;
    DX8PolygonRendererClass *Peek_Head(){return values.empty()?nullptr:values.front();}
};
struct DX8PolygonRendererListIterator {
    PolygonList *list;
    unsigned i=0;
    explicit DX8PolygonRendererListIterator(PolygonList *p):list(p){}
    bool Is_Done()const{return i>=list->values.size();}
    DX8PolygonRendererClass *Peek_Obj()const{return list->values[i];}
    void Next(){++i;}
};
struct HTreeClass {
    int bones=4;
    unsigned long long pose=0;
    Matrix3D matrices[4];
    int Num_Pivots()const{return bones;}
    unsigned long long Skin_Pose_Id()const{return pose;}
    const Matrix3D &Get_Transform(int i)const{CHECK(i>=0&&i<4);return matrices[i];}
};
struct MockLinks {
    std::vector<unsigned short> values;
    int Get_Count()const{return static_cast<int>(values.size());}
    unsigned short *Get_Array(){return values.data();}
};
struct MeshModelClass {
    PolygonList PolygonRendererList;
    MockLinks *VertexBoneLink=nullptr;
    int refs=1,deforms=0;
    void Add_Ref(){++refs;}
    void Release_Ref(){CHECK(refs>1);--refs;}
    void get_deformed_vertices(Vector3 *,Vector3 *,const HTreeClass *tree){
        CHECK(tree&&VertexBoneLink&&VertexBoneLink->Get_Count()>=vertices);
        if(tree&&VertexBoneLink&&VertexBoneLink->Get_Count()>=vertices)
            for(int i=0;i<vertices;++i)CHECK(VertexBoneLink->values[i]<tree->Num_Pivots());
        ++deforms;
    }
    int vertices=3;
    int Get_Vertex_Count()const{return vertices;}
    const Vector2 *Get_UV_Array_By_Index(int)const{return nullptr;}
    const unsigned *Get_Color_Array(int,bool)const{return nullptr;}
    bool Peek_Skin_Inputs(const Vector3 *&positions,const Vector3 *&normals,const unsigned short *&links){
        if(vertices!=24||!VertexBoneLink)return false;
        static Vector3 data[24];
        positions=normals=data;
        links=VertexBoneLink->Get_Array();
        return true;
    }
    enum { SKIN=1,ALIGNED=2,ORIENTED=4 };
    unsigned flags=0,passes=1; mutable unsigned passReads=0;
    unsigned Get_Pass_Count()const{++passReads;return passes;}
    bool Get_Flag(unsigned f)const{return (flags&f)!=0;}
};
struct RenderObjClass {
    enum {USER_DATA_MATERIAL_OVERRIDE=1};
    struct Material_Override { int tag=1; Vector2 customUVOffset; };
};
struct MaterialPassClass {
    int refs=1;
    void Add_Ref(){++refs;}
    void Release_Ref(){CHECK(refs>1);--refs;}
    std::function<void()> visit;
};
struct MeshClass {
    MeshClass *nextSkin=nullptr;
    void Set_Base_Vertex_Offset(unsigned value){offset=value;}
    void Set_Next_Visible_Skin(MeshClass *value){nextSkin=value;}
    MeshClass *Peek_Next_Visible_Skin()const{return nextSkin;}
    const HTreeClass *tree=nullptr;
    std::function<void()> onTree;
    const HTreeClass *Get_HTree()const{if(onTree)onTree();return tree;}
    void Get_Deformed_Vertices(Vector3 *,Vector3 *){}
    void Render_Material_Pass(MaterialPassClass *pass,void *){if(pass->visit)pass->visit();}
    MeshModelClass model; Matrix3D transform; unsigned offset=0; int refs=1,id;
    float scale=1,alpha=1; void* user=nullptr;
    explicit MeshClass(int value):id(value){}
    void (*onRelease)(void*)=nullptr;
    void *releaseData=nullptr;
    void Add_Ref(){++refs;++retains;}
    int Num_Refs()const{return onRelease?1:refs;}
    void Release_Ref(){
        CHECK(refs>1);--refs;++releases;
        if(onRelease){auto callback=onRelease;onRelease=nullptr;callback(releaseData);}
    }
    MeshModelClass *replacement=nullptr;
    MeshModelClass* Peek_Model(){return replacement?replacement:&model;} float Get_ObjectScale()const{return scale;}
    float Get_Alpha_Override()const{return alpha;} virtual void* Get_User_Data()const{return user;}
    bool Is_Attached_Plain_Mesh()const{return plain;}
    bool plain=true;
    MeshClass *parent=nullptr;
    bool dirty=false;
    MeshClass *Get_Container()const{return parent;}
    bool Are_Sub_Object_Transforms_Dirty()const{return dirty;}
    unsigned Get_Base_Vertex_Offset()const{return offset;} const char* Get_Name()const{return "fixture";}
    LightEnvironmentClass *lighting=nullptr;
    LightEnvironmentClass* Get_Lighting_Environment()const{return lighting;}
    mutable unsigned prefetched=0;
    void Prefetch_Native_Lighting()const{CHECK(refs>1);++prefetched;}
    void Prefetch_Native_Skin()const{CHECK(refs>1);}
    mutable unsigned transformReads=0;
    bool identityTransform=true;
    const Matrix3D& Get_Transform(bool &identity)const{++transformReads;identity=identityTransform;return transform;}
    const Matrix3D& Get_Transform_No_Validity_Check(bool &identity)const{
        CHECK(plain && parent && !parent->parent && !parent->dirty);
        return Get_Transform(identity);
    }
    const Matrix3D& Get_Transform()const{return transform;} bool Is_Transform_Identity()const{return true;}
    int Get_Bounding_Sphere()const{return 0;} bool Is_Disabled_By_Debugger()const{return false;}
    bool Is_Additive()const{return false;}
};
struct DX8RendererDebugger { static bool Is_Enabled(){return false;} };
namespace WW3D {
    static bool snapshot=false;
    bool Is_Snapshot_Activated(){return snapshot;}
    bool Is_Sorting_Enabled(){return true;} unsigned Get_Sync_Time(){return 0;}
}
class DX8TextureCategoryClass;
struct DX8PolygonRendererClass {
    MeshModelClass *model=nullptr;
    MeshModelClass *Get_Mesh_Model_Class(){return model;}
    int id; explicit DX8PolygonRendererClass(int v):id(v){}
    DX8TextureCategoryClass *category=nullptr;
    DX8TextureCategoryClass *Get_Texture_Category()const{return category;}
    bool rigidCalled=false;
    int laneOverride=-1;
    std::function<void()> onRigid;
    bool strip=false;
    bool Is_Strip()const{return strip;}
    struct Range {unsigned short startIndex,triangles,minVertex,vertices;};
    mutable unsigned rangeReads=0;
#ifdef RTS_HAS_MESH_TASK_PAGE
    rts::render::CategoryRangeRevision revision;
    unsigned long long Get_Category_Range_Revision(){return revision.Get();}
#endif
    unsigned short startIndex=3, triangles=1, minVertex=0, vertices=3;
    Range Get_Rigid_Range()const{++rangeReads;return {startIndex,triangles,minVertex,vertices};}
    template<typename Scope> void Render_Rigid(Scope &,unsigned offset,const void*){
        rigidCalled=true;if(onRigid)onRigid();Render(offset);
    }
    unsigned lastBase=0;
    void Render(unsigned base){lastBase=base;rendered.push_back(id);} void Render_Sorted(unsigned,int){rendered.push_back(id);}
};
struct DX8FVFCategoryContainer;
struct CategoryList;
struct CategoryNode {CategoryList* List=nullptr;};
namespace rts { namespace render {
    enum RenderResult {RENDER_RESULT_OK,RENDER_RESULT_FAILED};
    enum {GAME_RENDER_STATE_SOURCE_BLEND,GAME_RENDER_STATE_NORMALIZE_NORMALS,GAME_RENDER_STATE_ALPHA_REFERENCE,
        RENDER_BLEND_DESTINATION_COLOR,GAME_TRANSFORM_WORLD};
    static std::function<void()> onFlush;
    RenderResult FlushGameRigidDraws(){++flushCalls;if(onFlush)onFlush();if(failAt&&flushCalls==failAt)stickyFailure=true;return stickyFailure?RENDER_RESULT_FAILED:RENDER_RESULT_OK;}
    static std::function<void()> onMaterial;
    void SetGameTexture(unsigned,TextureClass*){}
    void SetGameMaterial(VertexMaterialClass*){if(onMaterial)onMaterial();}
    void SetGameShader(const ShaderClass&){} void ApplyGameRenderStateChanges(){}
    static unsigned worldCalls=0;
    static bool laneIdentity=false;
    void SetGameRenderState(int,unsigned){} void SetGameTransform(int,const Matrix3D&){++worldCalls;}
    static unsigned lightCalls=0,laneCalls=0;
    static int laneMode=0;
    static unsigned activeRuns=0,startedRuns=0;
    void SetGameLightEnvironment(LightEnvironmentClass*){++lightCalls;} void SetGameVertexBuffer(void*){} void SetGameIndexBuffer(void*,int){}
    struct GameRigidDrawHintScope {GameRigidDrawHintScope(bool,const void*,const void*){}};
    static std::function<void()> onWorld;
#ifdef RTS_HAS_MESH_TASK_PAGE
    static std::function<void()> onSkin;
    static unsigned skinAttempts=0;
#endif
    struct GameRigidMeshScope {
        GameRigidMeshScope()=default;
        bool inRun=false;
        ~GameRigidMeshScope(){if(inRun)--activeRuns;}
#ifdef RTS_HAS_MESH_TASK_PAGE
        enum class SkinResult { Bypass, Flushed, World, Submitted, Written };
        static inline SkinResult skinResult=SkinResult::Bypass;
        SkinResult PrepareSkin(LightEnvironmentClass *light,bool &applied){
            if(!inRun){inRun=true;++activeRuns;++startedRuns;}
            ++skinAttempts;
            CHECK(activeRuns==1&&!applied);
            if(skinResult==SkinResult::Bypass)return skinResult;
            ++flushCalls;
            if(light){++lightCalls;applied=true;}
            if(skinResult==SkinResult::Flushed)return skinResult;
            return SkinResult::World;
        }
        SkinResult SubmitSkin(unsigned base,unsigned short start,unsigned short triangles,
            unsigned short minVertex,unsigned short vertices){
            CHECK(inRun&&activeRuns==1&&base==start&&triangles==1&&minVertex==0&&vertices==3);
            if(onSkin)onSkin();
            rendered.push_back(start);
            return skinResult;
        }
#endif
        enum class LaneResult { Declined, World, Appended };
        static inline unsigned pageVisits=0, pageFinishes=0, runWriterAttempts=0;
        static inline std::vector<int> runWriterPolygons;
        static inline std::vector<LaneResult> runWriterResults;
        struct CategoryRun {
            DX8PolygonRendererClass *geometry=nullptr;
            const void *category=nullptr;
            unsigned baseVertex=0;
            unsigned short startIndex=0, triangles=0, minVertex=0, vertices=0;
            bool page=false;
            unsigned FinishPage(GameRigidMeshScope &){CHECK(page&&activeRuns==1);++pageFinishes;return 0;}
        };
        LaneResult TryCategoryDraw(LightEnvironmentClass *light,const Matrix3D &matrix,bool &applied,CategoryRun &run){
            if(run.page)++pageVisits;
            return TryLaneDraw(light,matrix,applied,run.geometry,run.category,run.baseVertex,
                run.startIndex,run.triangles,run.minVertex,run.vertices);
        }
        LaneResult TryRunDraw(LightEnvironmentClass *light,const Matrix3D &matrix,bool &applied,CategoryRun &run){
            CHECK(run.page&&run.geometry);
            ++runWriterAttempts;
            runWriterPolygons.push_back(run.geometry->id);
            const auto result=TryCategoryDraw(light,matrix,applied,run);
            runWriterResults.push_back(result);
            return result;
        }
        LaneResult TryLaneDraw(LightEnvironmentClass *light,const Matrix3D &matrix,bool &applied,
            DX8PolygonRendererClass *polygon,const void *category,unsigned base,
            unsigned short start,unsigned short triangles,unsigned short minVertex,unsigned short vertices){
            if(!inRun){inRun=true;++activeRuns;++startedRuns;}
            CHECK(activeRuns==1&&start==polygon->startIndex&&triangles==polygon->triangles&&
                minVertex==polygon->minVertex&&vertices==polygon->vertices);
            const int mode=polygon->laneOverride>=0?polygon->laneOverride:laneMode;
            if(!TryLane(light,matrix,applied,mode))return LaneResult::Declined;
            if(mode==2)return LaneResult::World;
            polygon->Render_Rigid(*this,base,category);
            return LaneResult::Appended;
        }
        bool TryLane(LightEnvironmentClass *light,const Matrix3D& world,bool &applied,int mode=laneMode){
            ++laneCalls;
            laneIdentity=world.unit;
            if(mode && light){++lightCalls;applied=true;}
            return mode>=2;
        }
        explicit GameRigidMeshScope(const Matrix3D&){if(onWorld)onWorld();}
    };
} }
#include "mesh-task-class.inc"
#ifdef RTS_HAS_MESH_TASK_PAGE
static bool rejectGrowth=false;
static std::function<void()> onTaskGrowth;
static void *ResizeTasks(void *ptr,std::size_t bytes){
    if(onTaskGrowth)std::exchange(onTaskGrowth,nullptr)();
    return rejectGrowth?nullptr:std::realloc(ptr,bytes);
}
#endif
class DX8TextureCategoryClass {
public:
    static bool m_gForceMultiply;
    CategoryNode node;
    CategoryNode *Get_List_Node(){return node.List?&node:nullptr;}
    PolyRenderTaskClass* render_task_head=nullptr;
    unsigned renderListEpoch=0;
    bool renderingList=false, clearingList=false, listCleared=false;
#ifdef RTS_HAS_MESH_TASK_PAGE
    rts::render::MeshTaskPage<DX8PolygonRendererClass,MeshClass,ResizeTasks> taskPage;
    PolyRenderTaskClass *nextSkinTasks=nullptr;
    unsigned long long skinRegistration=1;
#endif
    bool Anything_To_Render() const {
#ifdef RTS_HAS_MESH_TASK_PAGE
        if(taskPage.Any())return true;
#endif
        return render_task_head!=nullptr;
    }
#if defined(_WIN64) && !defined(LEGACY_MESH_TASK_FIXTURE)
    PolyRenderTaskClass* idleRigidTasks=nullptr;
    unsigned int idleRigidCount=0;
#ifdef MESH_TASK_STREAM_FIXTURE
    static unsigned int Rigid_Task_Limit();
    unsigned int idleRigidLimit=Rigid_Task_Limit();
#endif
    void Retire_Rigid_Task(PolyRenderTaskClass*);
    void Clear_Idle_Tasks();
    ~DX8TextureCategoryClass(){
#ifdef RTS_HAS_MESH_TASK_PAGE
        if(taskPage.Any()||(render_task_head&&rts::performance::UseNativeDefaults()))Clear_Render_List();
#endif
        Clear_Idle_Tasks();
    }
#endif
    DX8FVFCategoryContainer* container; unsigned pass=0;
    VertexMaterialClass material; ShaderClass shader;
    explicit DX8TextureCategoryClass(DX8FVFCategoryContainer& c):container(&c){}
    DX8FVFCategoryContainer *Get_Container()const{return container;}
    TextureClass* Peek_Texture(unsigned)const{return nullptr;}
    VertexMaterialClass* Peek_Material()const{return const_cast<VertexMaterialClass*>(&material);}
    ShaderClass Get_Shader()const{return shader;}
    void Render(); void Clear_Render_List(); void Add_Render_Task(DX8PolygonRendererClass*,MeshClass*);
    std::vector<int> Pending()const {
        std::vector<int> ids;
        for(auto* p=render_task_head;p;p=p->Get_Next_Visible())ids.push_back(p->Peek_Mesh()->id);
#ifdef RTS_HAS_MESH_TASK_PAGE
        taskPage.VisitPending([&](const auto &entry){ids.push_back(entry.Peek_Mesh()->id);});
#endif
        return ids;
    }
};
bool DX8TextureCategoryClass::m_gForceMultiply=false;
struct CategoryList {
    std::vector<DX8TextureCategoryClass*> entries;
    unsigned addCalls=0;
    DX8TextureCategoryClass* Peek_Head(){return entries.empty()?nullptr:entries.front();}
    void Add(DX8TextureCategoryClass* p){
        ++addCalls;
        if(std::find(entries.begin(),entries.end(),p)!=entries.end())return;
        entries.insert(entries.begin(),p);p->node.List=this;
    }
    DX8TextureCategoryClass* Remove_Head(){
        auto* p=Peek_Head();if(!p)return nullptr;
        entries.erase(entries.begin());p->node.List=nullptr;return p;
    }
    void Add_Tail(DX8TextureCategoryClass *p){entries.push_back(p);p->node.List=this;}
};
// Remove_Current_Object advances before unlinking, so a callback's new
// head is not part of this traversal, just as in MultiListIterator.
struct TextureCategoryListIterator {
    CategoryList *list;
    DX8TextureCategoryClass *current;
    explicit TextureCategoryListIterator(CategoryList *l):list(l),current(l->Peek_Head()){}
    bool Is_Done()const{return !current;}
    DX8TextureCategoryClass *Peek_Obj()const{return current;}
    void Next(){
        auto &entries=list->entries;
        auto it=std::find(entries.begin(),entries.end(),current);
        current=it!=entries.end()&&++it!=entries.end()?*it:nullptr;
    }
    void Remove_Current_Object(){
        auto &entries=list->entries;
        auto it=std::find(entries.begin(),entries.end(),current);
        CHECK(it!=entries.end());
        current->node.List=nullptr;
        it=entries.erase(it);
        current=it==entries.end()?nullptr:*it;
    }
};
struct PendingSkinSubmission;
using TextureCategoryList=CategoryList;
struct DX8FVFCategoryContainer {
#ifdef MESH_SKIN_CONTAINER_FIXTURE
    PendingSkinSubmission *pendingSkins=nullptr;
    MatPassTaskClass *visible_matpass_head=nullptr,*visible_matpass_tail=nullptr;
    void *index_buffer=nullptr;
    bool Anything_To_Render()const{return AnythingToRender;}
    void Add_Visible_Material_Pass(MaterialPassClass *,MeshClass *);
    void Render_Procedural_Material_Passes();
#endif
    enum {MAX_PASSES=4};
    unsigned passes=1; bool AnythingToRender=false;
    struct Registered {
        bool Contains(DX8TextureCategoryClass* p){return p&&p->container;}
        DX8TextureCategoryClass *Peek_Head(){return nullptr;} // fixture categories live on stack
    } texture_category_list[MAX_PASSES];
    using TextureCategoryList=CategoryList;
    TextureCategoryList visible_texture_category_list[MAX_PASSES];
#include "mesh-task-visibility.inc"
};
struct DX8RigidFVFCategoryContainer:DX8FVFCategoryContainer {
    bool renderingCategories=false;
    void* vertex_buffer=nullptr; void* index_buffer=nullptr;
    bool Anything_To_Render()const{return AnythingToRender;}
    void Render_Procedural_Material_Passes(){} void Render();
};
#ifdef MESH_SKIN_CONTAINER_FIXTURE
#include "SkinContainerDoubles.h"
#endif
#include "mesh-task-methods.inc"

static void Reset(unsigned fail=0){flushCalls=0;failAt=fail;stickyFailure=false;retains=releases=0;rendered.clear();}
static void Queue(DX8TextureCategoryClass& category,MeshClass& mesh,DX8PolygonRendererClass& polygon){category.Add_Render_Task(&polygon,&mesh);}
static void EntryFailureAndRecovery(){
    Reset(1);DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass cat(c);
    MeshClass old1(1),old2(2),fresh(3);DX8PolygonRendererClass p1(1),p2(2),p3(3);
    Queue(cat,old2,p2);Queue(cat,old1,p1);c.Render();
    CHECK(cat.Pending().empty());CHECK(rendered.empty());CHECK(old1.refs==1&&old2.refs==1);CHECK(retains==releases);
    CHECK(c.visible_texture_category_list[0].entries.empty());
    stickyFailure=false;failAt=0;Queue(cat,fresh,p3);c.Render();
    CHECK(rendered==std::vector<int>{3});CHECK(cat.Pending().empty());CHECK(fresh.refs==1);CHECK(retains==releases);
    cat.Clear_Render_List();CHECK(retains==releases);
}
static void MidFailureCancelsOverflowPrefix(){
    Reset(3);DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass cat(c);
    MeshClass overflow(10),ready(11),ordinary(12),later(13);overflow.offset=VERTEX_BUFFER_OVERFLOW;ordinary.model.passes=2;
    DX8PolygonRendererClass p0(10),p1(11),p2(12),p3(13);
    // The failed task belongs between the skipped prefix and unvisited tail.
    ready.onRelease=[](void*){CHECK(releases==1);};
    overflow.onRelease=[](void*){CHECK(releases==2);};
    ordinary.onRelease=[](void*){CHECK(releases==3);};
    later.onRelease=[](void*){CHECK(releases==4);};
    Queue(cat,later,p3);Queue(cat,ordinary,p2);Queue(cat,ready,p1);Queue(cat,overflow,p0);c.Render();
    CHECK(rendered==std::vector<int>{11});CHECK(cat.Pending().empty());CHECK(retains==releases);
    CHECK(overflow.refs==1&&ready.refs==1&&ordinary.refs==1&&later.refs==1);
    stickyFailure=false;failAt=0;c.AnythingToRender=true;c.visible_texture_category_list[0].Add(&cat);c.Render();
    CHECK(rendered==std::vector<int>{11});CHECK(cat.Pending().empty());
}
static void FinalFailureCancelsOverflowAndOtherCategory(){
    Reset(3);DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass first(c),second(c);
    MeshClass overflow(20),ready(21),next(22);overflow.offset=VERTEX_BUFFER_OVERFLOW;
    DX8PolygonRendererClass po(20),pr(21),pn(22);
    Queue(second,next,pn);Queue(first,ready,pr);Queue(first,overflow,po);c.Render();
    CHECK(flushCalls==4);CHECK(rendered==std::vector<int>{21});CHECK(first.Pending().empty()&&second.Pending().empty());
    CHECK(overflow.refs==1&&ready.refs==1&&next.refs==1);CHECK(retains==releases);
    CHECK(c.visible_texture_category_list[0].entries.empty());
}
static void HealthyOverflowPreservesOrder(){
    Reset();DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass cat(c);
    MeshClass a(30),b(31),d(32),e(33);a.offset=d.offset=VERTEX_BUFFER_OVERFLOW;
    DX8PolygonRendererClass pa(30),pb(31),pd(32),pe(33);
    Queue(cat,e,pe);Queue(cat,d,pd);Queue(cat,b,pb);Queue(cat,a,pa);c.Render();
    CHECK(rendered==(std::vector<int>{31,33}));CHECK(cat.Pending()==(std::vector<int>{30,32}));
    CHECK(a.refs==2&&d.refs==2&&b.refs==1&&e.refs==1);CHECK(retains==4&&releases==2);
    a.offset=d.offset=0;c.AnythingToRender=true;c.visible_texture_category_list[0].Add(&cat);c.Render();
    CHECK(rendered==(std::vector<int>{31,33,30,32}));CHECK(cat.Pending().empty());CHECK(retains==releases);
    CHECK(a.refs==1&&d.refs==1);cat.Clear_Render_List();CHECK(retains==releases);
}
static void HealthyAllOverflowAndEmpty(){
    Reset();DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass cat(c);
    MeshClass a(40),b(41);a.offset=b.offset=VERTEX_BUFFER_OVERFLOW;DX8PolygonRendererClass pa(40),pb(41);
    Queue(cat,b,pb);Queue(cat,a,pa);c.Render();CHECK(rendered.empty());CHECK(cat.Pending()==(std::vector<int>{40,41}));
    CHECK(releases==0&&a.refs==2&&b.refs==2);
    a.offset=b.offset=0;c.AnythingToRender=true;c.visible_texture_category_list[0].Add(&cat);c.Render();
    CHECK(rendered==(std::vector<int>{40,41}));CHECK(cat.Pending().empty());CHECK(retains==releases);
    cat.Render();cat.Clear_Render_List();CHECK(retains==releases);
}
#if defined(_WIN64) && !defined(LEGACY_MESH_TASK_FIXTURE)
static void ReuseBoundedAndCleared(unsigned limit){
    Reset();
    DX8RigidFVFCategoryContainer c;
    MeshClass old(50),fresh(51);DX8PolygonRendererClass po(50),pf(51);
    unsigned before=allocations;
    {
        DX8TextureCategoryClass cat(c);
        for(unsigned i=0;i<limit+8;++i)Queue(cat,old,po);
        c.Render();
        CHECK(old.refs==1&&retains==releases&&cat.Pending().empty());
        CHECK(cat.idleRigidCount==limit&&allocations==before+limit+8);
        for(auto *task=cat.idleRigidTasks;task;task=task->Get_Next_Visible())
            CHECK(!task->Peek_Mesh()&&!task->Peek_Polygon_Renderer());
        rendered.clear();
        for(unsigned i=0;i<limit;++i)Queue(cat,fresh,pf);
        CHECK(!cat.idleRigidCount&&fresh.refs==int(limit)+1&&allocations==before+limit+8);
        c.Render();
        CHECK(rendered==std::vector<int>(limit,51));
        CHECK(cat.idleRigidCount==limit&&retains==releases&&fresh.refs==1);
        // Failure clears the queued nodes, leaving all idle nodes detached.
        Reset(1);
        Queue(cat,old,po);Queue(cat,fresh,pf);c.Render();
        CHECK(cat.Pending().empty()&&cat.idleRigidCount==limit-2&&rendered.empty());
        CHECK(old.refs==1&&fresh.refs==1&&retains==releases);
        stickyFailure=false;failAt=0;
        Queue(cat,old,po);Queue(cat,fresh,pf);c.Render();
        CHECK(rendered==(std::vector<int>{51,50})&&retains==releases);
    }
    CHECK(allocations==frees);
}

#if defined(_M_X64) || defined(__x86_64__)
static void TemplateSubmissionParity(){
    using Template=rts::render::MeshPolygonTemplate<DX8PolygonRendererClass>;
    struct List {
        std::vector<DX8PolygonRendererClass*> items;
        bool fail=false;
        bool Is_Empty()const{return items.empty();}
        bool Add_Tail(DX8PolygonRendererClass *item){
            if(fail)return false;
            items.push_back(item);
            return true;
        }
    };
    DX8RigidFVFCategoryContainer c;
    DX8TextureCategoryClass a(c),b(c);
    MeshClass mesh(100);
    std::vector<DX8PolygonRendererClass> polygons;
    for(int i=0;i<8;++i)polygons.emplace_back(i);
    for(int count:{0,1,2,3,4,5,8}){
        List source;
        Template recorded;
        for(int i=0;i<count;++i){
            polygons[i].category=(i&1)?&a:&b;
            recorded.Register(source,&polygons[i]);
        }
        CHECK(recorded.Ready()==(count>0&&count<=4));
        // Move an already recorded polygon to a different category, as
        // texture and vertex material replacement do in the real renderer.
        for(int pass=0;pass<2;++pass){
            if(pass)polygons[0].category=&a;
            auto submit=[&](bool direct){
                Reset();
                const bool submitted=direct&&recorded.Submit(&mesh);
                CHECK(submitted==(direct&&count>0&&count<=4));
                if(!submitted){
                    CHECK(mesh.refs==1&&retains==0);
                    for(auto *p:source.items)Queue(*p->category,mesh,*p);
                }
                CHECK(mesh.refs==count+1);
                if(count)c.Render();
                CHECK(mesh.refs==1&&retains==unsigned(count)&&releases==retains);
                CHECK(a.Pending().empty()&&b.Pending().empty());
                return rendered;
            };
            const auto expected=submit(false);
            CHECK(submit(true)==expected);
        }
    }
    Template recorded;
    List source;
    recorded.Register(source,&polygons[0]);
    recorded.Invalidate();
    CHECK(!recorded.Ready());
    recorded.Register(source,&polygons[1]);
    CHECK(!recorded.Submit(&mesh)&&mesh.refs==1);
    source.items.clear();
    recorded.Register(source,&polygons[2]);
    source.fail=true;
    recorded.Register(source,&polygons[3]);
    CHECK(!recorded.Ready()&&!recorded.Submit(&mesh)&&mesh.refs==1);
    source.items.clear();
    source.fail=false;
    recorded.Register(source,&polygons[4]);
    Reset(1);
    CHECK(recorded.Submit(&mesh)&&mesh.refs==2);
    c.Render();
    CHECK(rendered.empty()&&mesh.refs==1&&retains==releases);
    Reset();
    CHECK(recorded.Submit(&mesh)&&mesh.refs==2);
    c.Render();
    CHECK(rendered==std::vector<int>{4}&&mesh.refs==1&&retains==releases);
}

static void CustomMeshKeepsVirtualUserData(){
    struct CustomMesh:MeshClass {
        mutable int calls=0;
        CustomMesh():MeshClass(101){plain=false;}
        void *Get_User_Data()const override{++calls;return nullptr;}
    } mesh;
    Reset();
    DX8RigidFVFCategoryContainer c;
    DX8TextureCategoryClass cat(c);
    DX8PolygonRendererClass polygon(101);
    Queue(cat,mesh,polygon);
    c.Render();
    CHECK(mesh.calls==2&&rendered==std::vector<int>{101}&&mesh.refs==1);
}

static void SkinTemplateAndLifetime(bool enabled){
    Reset();
    DX8RigidFVFCategoryContainer a,b;
    DX8TextureCategoryClass old(a),current(b);
    MeshClass skin(110);
    skin.model.flags=MeshModelClass::SKIN;
    DX8PolygonRendererClass first(110),last(111);
    first.category=&old;
    last.category=&current;
    struct List {
        int count=0;
        bool Is_Empty()const{return !count;}
        bool Add_Tail(DX8PolygonRendererClass*){++count;return true;}
    } list;
    rts::render::MeshPolygonTemplate<DX8PolygonRendererClass> recorded;
    unsigned publishes=0;
    const auto publish=[&](DX8FVFCategoryContainer *container,MeshClass *mesh){
        CHECK(container==&b&&mesh==&skin&&mesh->refs==3);
        CHECK(old.Pending().empty()&&current.Pending()==(std::vector<int>{110,110}));
        ++publishes;
    };
    CHECK(!recorded.SubmitSkin(&skin,publish)&&!publishes&&skin.refs==1);
    recorded.Register(list,&first);
    recorded.Register(list,&last);
    first.category=&current; // Resolve the current head after replacement.
    for(int frame=0;frame<2;++frame){
        const unsigned before=allocations;
        rendered.clear();
        CHECK(recorded.SubmitSkin(&skin,publish)&&publishes==unsigned(frame+1));
        CHECK(allocations==before+(enabled&&frame?0u:2u));
        b.Render();
        CHECK(rendered==(std::vector<int>{111,110})&&!first.rigidCalled&&!last.rigidCalled);
        CHECK(skin.refs==1&&retains==releases&&current.idleRigidCount==(enabled?2u:0u));
    }
    recorded.Invalidate();
    CHECK(!recorded.SubmitSkin(&skin,publish)&&publishes==2&&skin.refs==1);
    // A skipped skin still owns its task until a later page draws it.
    skin.offset=VERTEX_BUFFER_OVERFLOW;
    Queue(current,skin,first);
    b.Render();
    CHECK(skin.refs==2&&current.Pending()==std::vector<int>{110});
    CHECK(current.idleRigidCount==(enabled?1u:0u));
    skin.offset=0;
    skin.plain=false; // Re-read eligibility when the retained task finally runs.
    b.AnythingToRender=true;
    b.visible_texture_category_list[0].Add(&current);
    b.Render();
    CHECK(skin.refs==1&&current.Pending().empty()&&current.idleRigidCount==(enabled?1u:0u));
    Reset(1);
    skin.plain=true;
    Queue(current,skin,first);
    b.Render();
    CHECK(stickyFailure&&rendered.empty()&&skin.refs==1&&retains==releases);
    CHECK(!current.idleRigidCount&&current.Pending().empty());
    // Re-registration can split categories. Publish the first polygon's
    // container exactly once, after the other category is also visible.
    Reset();
    list.count=0;
    last.category=&old;
    recorded.Register(list,&first);
    recorded.Register(list,&last);
    const auto split=[&](DX8FVFCategoryContainer *container,MeshClass *mesh){
        CHECK(container==&b&&mesh==&skin&&skin.refs==3);
        CHECK(old.Pending()==std::vector<int>{110}&&current.Pending()==std::vector<int>{110});
        ++publishes;
    };
    CHECK(recorded.SubmitSkin(&skin,split)&&publishes==3);
    b.Render();
    CHECK(skin.refs==2&&rendered==std::vector<int>{110});
    a.Render();
    CHECK(skin.refs==1&&retains==releases&&rendered==(std::vector<int>{110,111}));
}

static void WorldCallbackChangesLeafOverride(){
    Reset();
    DX8RigidFVFCategoryContainer c;
    DX8TextureCategoryClass cat(c);
    DX8PolygonRendererClass polygon(102);
    MeshClass mesh(102);
    RenderObjClass::Material_Override material;
    Queue(cat,mesh,polygon);
    rts::render::onWorld=[&]{mesh.user=&material;};
    c.Render();
    rts::render::onWorld=nullptr;
    CHECK(mesh.user==&material&&!polygon.rigidCalled&&mesh.refs==1);
    mesh.user=nullptr;
    Queue(cat,mesh,polygon);
    c.Render();
    CHECK(polygon.rigidCalled&&mesh.refs==1&&rendered==(std::vector<int>{102,102}));
}

static void MeshLaneBoundaries(){
    using namespace rts::render;
    const char *value=std::getenv("RTS_MESH_LANES");
    const bool enabled=value&&std::strcmp(value,"1")==0;
    CHECK(MeshLanesEnabled()==enabled);
    const char *rigid=std::getenv("RTS_RIGID_LANES");
    const bool runs=rigid&&std::strcmp(rigid,"1")==0;
    for(int test=0;test<8;++test){
        Reset();
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass category(c);
        DX8PolygonRendererClass polygon(121);
        MeshClass mesh(121),parent(122),root(123);
        LightEnvironmentClass light;
        mesh.parent=&parent;
        mesh.lighting=&light;
        if(test==3)parent.dirty=true;
        if(test==4)parent.parent=&root;
        if(test==5)mesh.plain=false;
        if(test==6)mesh.lighting=nullptr;
        WW3D::snapshot=test==7;
        laneCalls=lightCalls=0;
        laneMode=test<2?test:2;
        unsigned worlds=0;
        RenderObjClass::Material_Override material;
        onWorld=[&]{
            ++worlds;
            CHECK(lightCalls==(mesh.lighting?1u:0u));
            // A pending completion after light admission changes the draw.
            if(test==1)mesh.user=&material;
        };
        Queue(category,mesh,polygon);
        c.Render();
        onWorld=nullptr;
        WW3D::snapshot=false;
        const bool attempted=(runs||enabled)&&(test<3||test==6);
        CHECK(laneCalls==unsigned(attempted)&&lightCalls==unsigned(test!=6));
        CHECK(worlds==unsigned(!(attempted&&laneMode==2))&&polygon.rigidCalled==(test!=1));
        CHECK(mesh.refs==1&&retains==releases&&rendered==std::vector<int>{121});
    }
    laneMode=0;
}

static void RigidLaneLifetime(){
    using namespace rts::render;
    const char *value=std::getenv("RTS_RIGID_LANES");
    const bool enabled=value&&std::strcmp(value,"1")==0;
    struct Custom:MeshClass {
        Custom():MeshClass(4){plain=false;}
        void *Get_User_Data()const override{CHECK(!activeRuns);return nullptr;}
    } custom;
    Reset();
    DX8RigidFVFCategoryContainer c;
    DX8TextureCategoryClass cat(c);
    MeshClass parent(0),first(1),lastRef(2),third(3),last(5);
    first.parent=lastRef.parent=third.parent=last.parent=&parent;
    bool released=false;
    lastRef.releaseData=&released;
    lastRef.onRelease=[](void *flag){CHECK(!activeRuns);*static_cast<bool*>(flag)=true;};
    DX8PolygonRendererClass a(1),b(2),d(3),e(4),f(5);
    Queue(cat,last,f);Queue(cat,custom,e);Queue(cat,third,d);Queue(cat,lastRef,b);Queue(cat,first,a);
    startedRuns=0;
    laneMode=3;
    c.Render();
    laneMode=0;
    CHECK(released&&!activeRuns&&retains==releases&&rendered==(std::vector<int>{1,2,3,4,5}));
#ifdef RTS_DEBUG
    CHECK(startedRuns==(enabled?4u:0u));
#else
    CHECK(startedRuns==(enabled?3u:0u));
#endif
}

static void PrefetchDoesNotFreezeQueueOrEligibility(){
    Reset();
    DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass cat(c);
    MeshClass old(70),first(71),next(72);DX8PolygonRendererClass po(70),pf(71),pn(72);
    Queue(cat,old,po);
    rts::render::onMaterial=[&]{
        CHECK(old.prefetched==1&&old.refs==2);
        cat.Clear_Render_List();
        Queue(cat,next,pn);Queue(cat,first,pf);
    };
    first.releaseData=&next;
    first.onRelease=[](void *data){
        auto &pending=*static_cast<MeshClass*>(data);
        CHECK(pending.prefetched==1&&pending.refs==2);
        pending.model.passes=2; // Must now hit the non-rigid flush barrier.
    };
    cat.Render();
    rts::render::onMaterial=nullptr;
    CHECK(c.visible_texture_category_list[0].Remove_Head()==&cat);
    CHECK(rendered==(std::vector<int>{71,72})&&cat.Pending().empty());
    CHECK(flushCalls==3&&cat.idleRigidCount==1);
    CHECK(old.refs==1&&first.refs==1&&next.refs==1&&retains==releases);
}
#endif

#ifdef MESH_TASK_STREAM_FIXTURE
static void InterleavedRigidStream(bool stream){
    Reset();
    DX8RigidFVFCategoryContainer c;
    auto &list=c.visible_texture_category_list[0];
    DX8TextureCategoryClass a(c),b(c);
    MeshClass ma(80),mb(81);
    std::vector<DX8PolygonRendererClass> polygons;
    for(int i=0;i<1024;++i)polygons.emplace_back(i);
    // Both the visible-category list and each category's task list prepend.
    std::vector<int> expected;
    for(int last:{1023,1022})for(int i=last;i>=0;i-=2)expected.push_back(i);
    for(int frame=0;frame<2;++frame){
        unsigned before=allocations;
        list.addCalls=0;rendered.clear();
        for(int i=0;i<1024;i+=2){
            Queue(a,ma,polygons[i]);
            Queue(b,mb,polygons[i+1]);
        }
        CHECK(list.entries==(std::vector<DX8TextureCategoryClass*>{&b,&a}));
        CHECK(list.addCalls==(stream?2u:513u));
        CHECK(allocations-before==(frame==0?1024u:(stream?0u:960u)));
        CHECK(ma.refs==513&&mb.refs==513);
        c.Render();
        CHECK(rendered==expected&&list.entries.empty());
        CHECK(ma.refs==1&&mb.refs==1&&retains==releases);
    }
    Reset();
    // A category can be in other lists. A different newest link cannot
    // prove visibility, even if a task survived a previous overflow.
    Queue(a,ma,polygons[0]);
    CHECK(list.Remove_Head()==&a);
    a.node.List=&c.visible_texture_category_list[1];
    Queue(b,mb,polygons[1]);
    Queue(a,ma,polygons[2]);
    CHECK(list.Peek_Head()==&a);
    c.AnythingToRender=false;
    Queue(b,mb,polygons[3]);
    CHECK(c.AnythingToRender);
    c.Render();
    CHECK(rendered==(std::vector<int>{2,0,3,1}));
    CHECK(retains==releases);
}
#endif

static void ReleaseReplacesPendingList(bool recycle, bool overflow, bool replace){
    Reset();
    DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass cat(c);
    MeshClass first(70),tail(71),prefix(72),fresh(73);
    DX8PolygonRendererClass pf(70),pt(71),pp(72),pn(73);
    if(!recycle)first.model.passes=2;
    prefix.offset=VERTEX_BUFFER_OVERFLOW;
    Queue(cat,tail,pt);
    Queue(cat,first,pf);
    if(overflow)Queue(cat,prefix,pp);
    struct Callback {
        DX8TextureCategoryClass &cat; MeshClass &fresh; DX8PolygonRendererClass &pn;
        bool overflow, replace;
    } cb{cat,fresh,pn,overflow,replace};
    first.releaseData=&cb;
    first.onRelease=[](void *data){
        auto &ctx=*static_cast<Callback*>(data);
        CHECK(ctx.cat.Pending()==(ctx.overflow?std::vector<int>{72,71}:std::vector<int>{71}));
        ctx.cat.Clear_Render_List();
        if(ctx.replace)Queue(ctx.cat,ctx.fresh,ctx.pn);
    };
    // A nested clear must not see the task that invoked it.
    tail.releaseData=&cat;
    tail.onRelease=[](void *data){
        auto &list=*static_cast<DX8TextureCategoryClass*>(data);
        CHECK(list.Pending().empty());
        list.Clear_Render_List();
    };
    c.Render();
    CHECK(rendered==(replace?std::vector<int>{70,73}:std::vector<int>{70}));
    CHECK(cat.Pending().empty()&&c.visible_texture_category_list[0].entries.empty());
    CHECK(!first.onRelease&&!tail.onRelease&&retains==releases);
    CHECK(first.refs==1&&tail.refs==1&&prefix.refs==1&&fresh.refs==1);
}
static void WorldChangesPendingList(bool clear,bool overflow){
    Reset();
    DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass cat(c);
    MeshClass first(80),tail(81),prefix(82),fresh(83);
    DX8PolygonRendererClass pf(80),pt(81),pp(82),pn(83);
    prefix.offset=VERTEX_BUFFER_OVERFLOW;
    Queue(cat,tail,pt);
    Queue(cat,first,pf);
    if(overflow)Queue(cat,prefix,pp);
    unsigned calls=0;
    rts::render::onWorld=[&]{
        if(calls++)return;
        CHECK(first.refs==2&&rendered.empty());
        CHECK(cat.Pending()==(overflow?std::vector<int>{82,81}:std::vector<int>{81}));
        if(clear)cat.Clear_Render_List();
        Queue(cat,fresh,pn);
        cat.Render();
        c.Render();
        CHECK(first.refs==2&&fresh.refs==2&&rendered.empty());
    };
    c.Render();
    rts::render::onWorld=nullptr;
    CHECK(rendered==(clear?std::vector<int>{80,83}:std::vector<int>{80,83,81}));
    CHECK(calls==rendered.size()&&c.visible_texture_category_list[0].entries.empty());
    CHECK(cat.Pending()==(overflow&&!clear?std::vector<int>{82}:std::vector<int>{}));
    cat.Clear_Render_List();
    CHECK(first.refs==1&&tail.refs==1&&prefix.refs==1&&fresh.refs==1&&retains==releases);
}
static void ReleasePrependsBeforeTail(bool recycle){
    Reset();
    DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass cat(c),other(c);
    MeshClass first(90),tail(91),fresh(92),last(93);
    DX8PolygonRendererClass pf(90),pt(91),pn(92),pl(93);
    if(!recycle)first.model.passes=2;
    Queue(other,last,pl);
    Queue(cat,tail,pt);
    Queue(cat,first,pf);
    struct Callback {
        DX8TextureCategoryClass &cat;MeshClass &fresh;DX8PolygonRendererClass &pn;bool recycle;
    } cb{cat,fresh,pn,recycle};
    first.releaseData=&cb;
    first.onRelease=[](void *data){
        auto &ctx=*static_cast<Callback*>(data);
        CHECK(ctx.cat.Pending()==std::vector<int>{91});
        auto *node=ctx.cat.idleRigidTasks;
        Queue(ctx.cat,ctx.fresh,ctx.pn);
        if(ctx.recycle)CHECK(node&&ctx.cat.render_task_head==node);
        CHECK(ctx.cat.Pending()==(std::vector<int>{92,91}));
    };
    c.Render();
    CHECK(rendered==(std::vector<int>{90,92,91,93}));
    CHECK(cat.Pending().empty()&&other.Pending().empty()&&c.visible_texture_category_list[0].entries.empty());
    CHECK(first.refs==1&&tail.refs==1&&fresh.refs==1&&last.refs==1&&retains==releases);
}
static void MaterialReplacesHeadOnce(){
    Reset();
    DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass cat(c);
    MeshClass old(100),fresh(101);DX8PolygonRendererClass po(100),pn(101);
    Queue(cat,old,po);
    unsigned calls=0;
    rts::render::onMaterial=[&]{
        if(calls++)return;
        cat.Clear_Render_List();
        Queue(cat,fresh,pn);
    };
    c.Render();
    rts::render::onMaterial=nullptr;
    CHECK(calls==1&&rendered==std::vector<int>{101});
    CHECK(cat.Pending().empty()&&c.visible_texture_category_list[0].entries.empty());
    CHECK(old.refs==1&&fresh.refs==1&&retains==releases);
}
static void BoundedRequeue(){
    Reset();
    DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass cat(c);
    MeshClass mesh(94);DX8PolygonRendererClass polygon(94);
    Queue(cat,mesh,polygon);
    unsigned calls=0;
    rts::render::onWorld=[&]{
        if(++calls<5)Queue(cat,mesh,polygon);
    };
    c.Render();
    rts::render::onWorld=nullptr;
    CHECK(calls==2&&rendered==(std::vector<int>{94,94}));
    CHECK(mesh.refs==2&&cat.Pending()==std::vector<int>{94});
    CHECK(c.AnythingToRender&&c.visible_texture_category_list[0].Peek_Head()==&cat);
    c.Render();
    CHECK(rendered==(std::vector<int>{94,94,94})&&cat.Pending().empty());
    CHECK(mesh.refs==1&&retains==releases);
}
static void RecursiveClearKeepsReleaseOrder(){
    Reset();
    DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass cat(c);
    MeshClass first(95),tail(96);DX8PolygonRendererClass pf(95),pt(96);
    Queue(cat,tail,pt);
    Queue(cat,first,pf);
    first.releaseData=&cat;
    first.onRelease=[](void *data){
        auto &cat=*static_cast<DX8TextureCategoryClass*>(data);
        CHECK(releases==1);
        cat.Clear_Render_List();
        cat.Render();
        CHECK(releases==1&&rendered.empty());
    };
    cat.Clear_Render_List();
    CHECK(first.refs==1&&tail.refs==1&&releases==2&&retains==releases);
    CHECK(rendered.empty()&&cat.Pending().empty());
    c.Render();
}
static void OverflowGetterChangesList(bool clear){
    struct CustomMesh:MeshClass {
        std::function<void()> onRead;
        CustomMesh():MeshClass(97){plain=false;offset=VERTEX_BUFFER_OVERFLOW;}
        void *Get_User_Data()const override{if(onRead)onRead();return nullptr;}
    } prefix;
    Reset();
    DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass cat(c);
    MeshClass tail(98),fresh(99);DX8PolygonRendererClass pp(97),pt(98),pn(99);
    Queue(cat,tail,pt);
    Queue(cat,prefix,pp);
    bool fired=false;
    prefix.onRead=[&]{
        if(fired)return;
        fired=true;
        CHECK(cat.Pending()==std::vector<int>{98});
        if(clear)cat.Clear_Render_List();
        Queue(cat,fresh,pn);
        CHECK(prefix.refs==2);
    };
    c.Render();
    CHECK(fired&&rendered==(clear?std::vector<int>{99}:std::vector<int>{99,98}));
    CHECK(cat.Pending()==(clear?std::vector<int>{}:std::vector<int>{97}));
    cat.Clear_Render_List();
    CHECK(prefix.refs==1&&tail.refs==1&&fresh.refs==1&&retains==releases);
}
static void ReentrantReleaseSeesDetachedTask(bool skin=false){
    Reset();
    DX8RigidFVFCategoryContainer c;DX8TextureCategoryClass cat(c);
    MeshClass first(60),next(61);DX8PolygonRendererClass pf(60),pn(61);
    MeshClass parent(62);
    if(skin){first.model.flags=MeshModelClass::SKIN;first.parent=&parent;}
    Queue(cat,first,pf);
    struct Callback {DX8TextureCategoryClass &cat;MeshClass &next;DX8PolygonRendererClass &pn;};
    Callback callback{cat,next,pn};
    first.releaseData=&callback;
    first.onRelease=[](void *data){
        auto &ctx=*static_cast<Callback*>(data);
        CHECK(ctx.cat.Pending().empty()&&ctx.cat.idleRigidCount==1);
        auto *node=ctx.cat.idleRigidTasks;
        CHECK(node&&!node->Peek_Mesh()&&!node->Peek_Polygon_Renderer());
        Queue(ctx.cat,ctx.next,ctx.pn);
        CHECK(ctx.cat.render_task_head==node&&ctx.next.refs==2);
        ctx.cat.Clear_Render_List();
        CHECK(ctx.next.refs==1&&!ctx.cat.idleRigidCount);
    };
    c.Render();
    CHECK(rendered==std::vector<int>{60}&&cat.Pending().empty());
    CHECK(first.refs==1&&retains==2&&releases==2&&allocations==frees);
}
#if (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
static void CategoryStreamTransitions(bool dense);
static void CategoryStreamBoundaries(){
    using namespace rts::render;
    CHECK(!CategoryStreamEnabled());
    CHECK(!MaterialStreamEnabled());
    CHECK(!CategoryRangesEnabled());
    const bool requested=rts::performance::IsOne(std::getenv("RTS_CATEGORY_STREAM"));
    const bool materialRequested=rts::performance::IsOne(std::getenv("RTS_MATERIAL_STREAM"));
    for(bool title:{false,true}){
        rts::performance::UseNativeDefaults()=title;
        const bool enabled=title&&requested;
        CHECK(CategoryStreamEnabled()==enabled);
        CHECK(MaterialStreamEnabled()==(title&&materialRequested));
        Reset();
        laneCalls=startedRuns=lightCalls=0;
        laneMode=3;
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        MeshClass parent(0),shared(1);
        LightEnvironmentClass lights;
        shared.parent=&parent;shared.lighting=&lights;
        DX8PolygonRendererClass polygon(1);
        PolyRenderTaskClass *nodes[40];
        for(int i=39;i>=0;--i){
            Queue(cat,shared,polygon);
            nodes[i]=cat.render_task_head;
        }
        c.Render();
        CHECK(!activeRuns&&laneCalls==40&&lightCalls==40&&flushCalls==2);
        CHECK(shared.refs==1&&shared.transformReads==40&&shared.prefetched==40);
        CHECK(cat.Pending().empty()&&retains==releases&&cat.idleRigidCount==32);
        // Exactly the first 32 nodes fit. The first task establishes the
        // category proof. Only 31 subsequent mapper pairs can be skipped.
        CHECK(cat.material.mapperReads==(enabled?18u:80u));
        auto *task=cat.idleRigidTasks;
        for(int i=31;i>=0;--i){
            CHECK(task);
            if(!task)break;
            CHECK(task==nodes[i]&&!task->Peek_Mesh()&&!task->Peek_Polygon_Renderer());
            task=task->Get_Next_Visible();
        }
        CHECK(!task&&rendered==std::vector<int>(40,1));
        // Refill from that cache and drain entirely inside a continuation.
        // Final flush can service a completion, so it must see both lists
        // published, a balanced mesh reference and no lingering pin.
        Reset();
        cat.material.mapperReads=0;
        shared.model.passReads=polygon.rangeReads=0;
        laneCalls=startedRuns=lightCalls=0;
        for(int i=0;i<8;++i)Queue(cat,shared,polygon);
        onFlush=[&]{
            if(flushCalls==2){
                CHECK(cat.Pending().empty()&&cat.idleRigidCount==32&&!activeRuns);
                CHECK(shared.refs==1&&retains==releases);
            }
        };
        c.Render();
        onFlush=nullptr;
        CHECK(laneCalls==8&&lightCalls==8&&startedRuns==1&&flushCalls==2);
        CHECK(cat.material.mapperReads==(enabled?2u:16u)&&rendered==std::vector<int>(8,1));
        CHECK(shared.model.passReads==(enabled&&materialRequested?2u:8u));
        CHECK(polygon.rangeReads==(enabled&&materialRequested?2u:8u));
    }
    CategoryStreamTransitions(false);
}
static void CategoryStreamTransitions(bool dense){
    using namespace rts::render;
    laneMode=3;
    if(CategoryStreamEnabled()&&MaterialStreamEnabled()){
        const bool ranges=rts::performance::IsOne(std::getenv("RTS_CATEGORY_RANGES"));
        CHECK(CategoryRangesEnabled()==ranges);
        Reset();
        laneCalls=0;
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        MeshClass parent(0),first(1),a(2),b(3),changed(4);
        first.parent=a.parent=b.parent=changed.parent=&parent;
        changed.model.passes=2;
        DX8PolygonRendererClass start(0);
        // Choose two aliases and one other slot independently of ASLR.
        std::vector<DX8PolygonRendererClass> pool;
        for(int i=1;i<=9;++i)pool.emplace_back(i);
        DX8PolygonRendererClass *slots[8]={},*pa=nullptr,*pb=nullptr,*alias=nullptr;
        for(auto &p:pool){
            auto &slot=slots[CategoryRangeSlot(&p)];
            if(slot){pa=slot;alias=&p;}
            else slot=&p;
        }
        for(auto *slot:slots)if(slot&&slot!=pa)pb=slot;
        CHECK(pa&&pb&&alias);
        if(!pa||!pb||!alias)return;
        pa->startIndex=6;pb->startIndex=9;alias->startIndex=12;
        // A/B/A can reuse A. The alias has the same model as A but
        // another range. A new model on B must still stop the run.
        Queue(cat,a,*pa);Queue(cat,first,start);Queue(cat,changed,*pb);
        Queue(cat,a,*pa);Queue(cat,a,*alias);Queue(cat,a,*pa);
        Queue(cat,b,*pb);Queue(cat,a,*pa);Queue(cat,first,start);
        onFlush=[&]{
            if(flushCalls==2){
                CHECK(!activeRuns&&laneCalls==6);
                pa->startIndex=15; // The next run must reread this.
            }
        };
        c.Render();
        onFlush=nullptr;
        CHECK(rendered==(std::vector<int>{0,pa->id,pb->id,pa->id,alias->id,pa->id,pb->id,0,pa->id}));
        CHECK(pa->rangeReads==(ranges?3u:4u)&&a.model.passReads==(ranges?2u:3u));
        CHECK(alias->rangeReads==1&&changed.model.passReads&&laneCalls==8&&flushCalls==3);
        CHECK(cat.Pending().empty()&&!activeRuns&&retains==releases);
    }
    // Same model, different polygon. Then the same polygon, different
    // model. A completion changes a range and the next mesh's alpha.
    {
        Reset();
        laneCalls=lightCalls=0;
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        MeshClass parent(0),shared(1),miss(2),changed(3),tail(4);
        shared.parent=miss.parent=changed.parent=tail.parent=&parent;
        DX8PolygonRendererClass a(1),b(2),d(3);
        b.startIndex=6;
        d.laneOverride=1;
        unsigned services=0;
        onWorld=[&]{
            CHECK(!activeRuns);
            ++services;
            b.startIndex=9;
            changed.alpha=0.5f;
        };
        Queue(cat,tail,b);Queue(cat,changed,b);Queue(cat,miss,d);
        Queue(cat,miss,b);Queue(cat,shared,b);Queue(cat,shared,a);Queue(cat,shared,a);
        c.Render();
        onWorld=nullptr;
        CHECK(services==1&&laneCalls==6&&changed.transformReads==1);
        CHECK(rendered==(std::vector<int>{1,1,2,2,3,2,2})&&retains==releases);
        CHECK(cat.Pending().empty()&&!activeRuns&&miss.model.passReads>0);
    }
    for(int mode=0;mode<=2;++mode){
        Reset();
        laneCalls=startedRuns=lightCalls=0;
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        MeshClass parent(0),a(1),b(2),miss(3),tail(4),fresh(5);
        LightEnvironmentClass lights;
        a.parent=b.parent=miss.parent=tail.parent=fresh.parent=&parent;
        a.lighting=b.lighting=miss.lighting=tail.lighting=fresh.lighting=&lights;
        DX8PolygonRendererClass pa(1),pb(2),pm(3),pt(4),pf(5);
        pm.laneOverride=mode;
        Queue(cat,tail,pt);Queue(cat,miss,pm);Queue(cat,b,pb);
        auto *second=cat.render_task_head;
        Queue(cat,a,pa);
        RenderObjClass::Material_Override material;
        unsigned services=0;
        auto service=[&]{
            ++services;
            CHECK(activeRuns==unsigned(mode==2)&&laneCalls==3&&lightCalls==3);
            CHECK(cat.Pending()==std::vector<int>{4}&&cat.idleRigidTasks==second);
            CHECK(a.refs==1&&b.refs==1&&miss.refs==2);
            cat.Clear_Render_List();
            Queue(cat,fresh,pf);
            CHECK(tail.refs==1);
            if(dense)CHECK(!second&&cat.render_task_head&&cat.render_task_head->Peek_Mesh()==&fresh);
            else CHECK(cat.render_task_head==second);
            cat.Render();
            if(mode!=2)miss.user=&material;
        };
        if(mode==2)pm.onRigid=service;
        else onWorld=service;
        c.Render();
        onWorld=nullptr;
        CHECK(services==1&&laneCalls==4&&lightCalls==4&&!activeRuns);
        CHECK(miss.transformReads==(mode==2?1u:2u)&&pm.rigidCalled==(mode==2));
        CHECK(rendered==(std::vector<int>{1,2,3,5})&&cat.Pending().empty());
        CHECK(retains==releases&&fresh.refs==1&&miss.refs==1&&flushCalls==4);
    }
    // 65535 is a positive offset. It must not slip through the
    // consecutive rigid path merely because its signed cast is valid.
    {
        Reset();
        laneCalls=lightCalls=0;
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        MeshClass parent(0),first(1),second(2),barrier(3),tail(4);
        first.parent=second.parent=barrier.parent=tail.parent=&parent;
        barrier.offset=65535;
        DX8PolygonRendererClass pa(1),pb(2),pc(3),pd(4);
        Queue(cat,tail,pd);Queue(cat,barrier,pc);Queue(cat,second,pb);Queue(cat,first,pa);
        c.Render();
        CHECK(!stickyFailure&&!activeRuns&&laneCalls>=2);
        CHECK(rendered==(std::vector<int>{1,2,4})&&cat.Pending()==std::vector<int>{3});
        CHECK(barrier.refs==2&&tail.refs==1&&retains==releases+1);
        barrier.offset=0;
        c.AnythingToRender=true;c.visible_texture_category_list[0].Add(&cat);c.Render();
        CHECK(rendered==(std::vector<int>{1,2,4,3})&&cat.Pending().empty());
        CHECK(!stickyFailure&&!activeRuns&&retains==releases);
    }
    // Non-rigid and page boundaries still flush the appended prefix. The
    // failure drain owns the current task and all its remaining neighbors.
    for(bool overflow:{false,true}){
        Reset(2);
        laneCalls=lightCalls=0;
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        MeshClass parent(0),a(1),b(2),barrier(3),tail(4);
        a.parent=b.parent=barrier.parent=tail.parent=&parent;
        if(overflow)barrier.offset=VERTEX_BUFFER_OVERFLOW;
        else barrier.model.flags=MeshModelClass::SKIN;
        DX8PolygonRendererClass pa(1),pb(2),pc(3),pd(4);
        Queue(cat,tail,pd);Queue(cat,barrier,pc);Queue(cat,b,pb);Queue(cat,a,pa);
        c.Render();
        CHECK(stickyFailure&&flushCalls==2&&laneCalls==2&&!activeRuns);
        CHECK(rendered==(std::vector<int>{1,2})&&cat.Pending().empty());
        CHECK(retains==releases&&cat.idleRigidCount==(dense?0u:2u));
    }
    RigidLaneLifetime();
    laneMode=0;
}

static void SkinVisitBoundaries(){
    using namespace rts::render;
    CHECK(!MeshVisitEnabled()); // A shared library consumer before ZH selection.
    rts::performance::UseNativeDefaults()=true;
    const char *option=std::getenv("RTS_MESH_VISIT");
    const bool enabled=option&&std::strcmp(option,"1")==0;
    CHECK(MeshVisitEnabled()==enabled);
    enum Scenario { Decline, LightOnly, Publish, NoLights, Alpha, Override, Dirty, Nested,
        Custom, Aligned, Oriented, Sorted, Scaled, Snapshot, Forced, ChangedAtFlush };
    for(int test=Decline;test<=ChangedAtFlush;++test){
        Reset();
        lightCalls=worldCalls=laneCalls=0;
        laneIdentity=false;
        laneMode=test==Decline?0:test==LightOnly?1:2;
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        DX8PolygonRendererClass polygon(140);
        MeshClass mesh(140),parent(141),root(142);
        LightEnvironmentClass light;
        RenderObjClass::Material_Override material;
        mesh.parent=&parent;
        mesh.lighting=test==NoLights?nullptr:&light;
        mesh.model.flags=MeshModelClass::SKIN;
        if(test==Alpha)mesh.alpha=0.5f;
        if(test==Override)mesh.user=&material;
        if(test==Dirty)parent.dirty=true;
        if(test==Nested)parent.parent=&root;
        if(test==Custom)mesh.plain=false;
        if(test==Aligned)mesh.model.flags|=MeshModelClass::ALIGNED;
        if(test==Oriented)mesh.model.flags|=MeshModelClass::ORIENTED;
        if(test==Sorted)mesh.model.flags|=MeshGeometryClass::SORT;
        if(test==Scaled)mesh.scale=0.5f;
        WW3D::snapshot=test==Snapshot;
        cat.m_gForceMultiply=test==Forced;
        if(test==ChangedAtFlush)onFlush=[&]{if(cat.renderingList&&!cat.render_task_head)parent.dirty=true;};
        unsigned materialCalls=0;
        onMaterial=[&]{++materialCalls;};
        Queue(cat,mesh,polygon);
        c.Render();
        onMaterial=onFlush=nullptr;
        cat.m_gForceMultiply=WW3D::snapshot=false;
        const bool attempt=enabled&&test<=Override;
        const bool success=attempt&&laneMode==2;
        CHECK(laneCalls==unsigned(attempt)&&laneIdentity==attempt);
        CHECK(lightCalls==unsigned(test!=NoLights)&&worldCalls==unsigned(!success));
        CHECK(mesh.transformReads==unsigned(!success)&&!polygon.rigidCalled);
        CHECK(test!=ChangedAtFlush||parent.dirty);
        CHECK((test!=Alpha&&test!=Override)||(materialCalls>=4&&cat.material.opacity==1));
        CHECK(rendered==std::vector<int>{140}&&mesh.refs==1&&retains==releases);
    }
    laneCalls=0;
    ReentrantReleaseSeesDetachedTask(true);
    CHECK(laneCalls==unsigned(enabled));
}
#endif
#endif
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
static void PlayerVisitHints()
{
    using Table = rts::render::PlayerVisitTable;
    using Capture = Table::Capture;
    using Address = std::uintptr_t;
    const char *setting = std::getenv("RTS_VISIT_STREAM");
    CHECK(rts::render::PlayerVisitEnabled() == (setting && std::strcmp(setting, "1") == 0));
    auto table = std::make_unique<Table>();
    std::vector<Address> hints;
    const auto emit = [&](Address line) { hints.push_back(line); };
    // Synthetic addresses deliberately have no backing storage. The fixture
    // intercepts CPU hints, and catches any accidental dereference.
    const auto address = [](Address key) { return reinterpret_cast<const void *>(key); };
    const void *root = address(0x1000), *other = address(0x2000);
    CHECK(!table->gather(root, emit) && hints.size() == 2);
    table->remember(root, address(0x3000), address(0x4000), address(0x5000));
    table->remember(other, address(0x6000), address(0x7000), nullptr);
    hints.clear();
    CHECK(table->gather(root, emit) && hints.size() == 4 && hints[2] == 0x3000 && hints[3] == 0x4000);
    {
        Capture outer(*table, root);
        Capture::leaf(address(0x8000));
        {
            Capture inner(*table, other);
            Capture::leaf(address(0x9000));
        }
        Capture::leaf(address(0xa000));
    }
    Capture::leaf(address(0xb000));
    hints.clear();
    CHECK(table->prepare(root, emit) == 2 && hints.size() == 13 &&
        hints[4] == 0x5060 && hints[5] == 0x8000 && hints[9] == 0xa000);
    hints.clear();
    CHECK(table->prepare(other, emit) == 1 && hints.size() == 8 && hints[4] == 0x9000);
    {
        Capture many(*table, root);
        for (Address i=0; i<8; ++i) Capture::leaf(address(0xc000 + i*512));
    }
    CHECK(table->prepare(root, emit) == 4);
    { Capture empty(*table, root); }
    CHECK(table->prepare(root, emit) == 0);
    // Same low hash input, different object. An outer callback cannot
    // append a leaf into the new owner's record after a collision.
    const void *collision = address((Address(1) << 36) + 0x1000);
    {
        Capture old(*table, root);
        table->remember(collision, address(0x3000), address(0x4000), nullptr);
        Capture::leaf(address(0xe000));
    }
    CHECK(!table->gather(root, emit) && table->prepare(collision, emit) == 0);

    // Exercise the extra line independently of the process launch options.
    table = std::make_unique<Table>(true);
    table->remember(root, address(0x3000), address(0x4000), nullptr, address(0x5100));
    table->remember(other, address(0x6000), address(0x7000), nullptr);
    hints.clear();
    CHECK(table->gather(root, emit) && hints.size() == 5 && hints.back() == 0x5100);
    for (unsigned count : {15u, 4u, 5u, 3u, 11u, 0u}) {
        {
            Capture outer(*table, root);
            for (unsigned i = 0; i < count; ++i) {
                if (i == 4) {
                    Capture inner(*table, other);
                    Capture::leaf(address(0xf000));
                }
                Capture::leaf(address(0x8000 + i * 512));
            }
        }
        hints.clear();
        const unsigned expected = count > 11 ? 11 : count;
        CHECK(table->prepare(root, emit) == expected && hints.size() == 5 + expected * 4);
        if (hints.size() == 5 + expected * 4) {
            // The user data hint separates the four inline leaves from the optional tail.
            const unsigned info = 4 + (expected < 4 ? expected : 4) * 4;
            CHECK(hints[info] == 0x5100);
            for (unsigned i = 0; i < expected; ++i) {
                const unsigned start = 4 + i * 4 + (i >= 4 ? 1 : 0);
                for (unsigned line = 0; line < 4; ++line)
                    CHECK(hints[start + line] == 0x8000 + i * 512 + line * 64);
            }
        }
    }
    {
        Capture displaced(*table, root);
        for (unsigned i = 0; i < 6; ++i) Capture::leaf(address(0x9000 + i * 512));
        table->remember(collision, address(0x3000), address(0x4000), nullptr);
        Capture::leaf(address(0xe000));
    }
    hints.clear();
    CHECK(!table->prepare(root, emit) && !table->prepare(collision, emit) && hints.size() == 4);
}
#endif

#if defined(RTS_HAS_MESH_TASK_PAGE) && !defined(LEGACY_MESH_TASK_FIXTURE) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
static void CategoryPlanBoundaries(){
    using namespace rts::render;
    CHECK(!CategoryPlanEnabled());
    rts::performance::UseNativeDefaults()=true;
    const bool enabled=rts::performance::IsOne(std::getenv("RTS_CATEGORY_PLAN"));
    CHECK(CategoryPlanEnabled()==enabled);
    DX8RigidFVFCategoryContainer container;
    DX8TextureCategoryClass cat(container);
    MeshClass parent(0),lead(1),middle(2),tail(3);
    lead.parent=middle.parent=tail.parent=&parent;
    DX8PolygonRendererClass first(1),second(2);
    std::optional<DX8PolygonRendererClass> last;
    last.emplace(3);
    laneMode=3;
    auto visit=[&]{
        Reset();
        laneCalls=lightCalls=0;
        Queue(cat,tail,*last);Queue(cat,middle,second);Queue(cat,lead,first);
        CHECK(cat.taskPage.Any());
        container.Render();
        CHECK(rendered==(std::vector<int>{1,2,last->id}));
        CHECK(cat.Pending().empty()&&!activeRuns&&retains==releases);
    };
    visit();
    CHECK(first.rangeReads==1&&second.rangeReads==1&&last->rangeReads==1);
    // Change only the live side of a repeated ordered page.
    LightEnvironmentClass light;
    tail.identityTransform=false;tail.offset=23;tail.lighting=&light;
    visit();
    CHECK(first.rangeReads==2&&second.rangeReads==(enabled?1u:2u)&&last->rangeReads==(enabled?1u:2u));
    CHECK(!laneIdentity&&last->lastBase==23&&tail.transformReads==2&&lightCalls==1);
    // A material callback can edit a range after the queue has been built.
    const unsigned before=second.rangeReads;
    onMaterial=[&]{second.vertices=19;second.revision.Reset();};
    visit();
    onMaterial=nullptr;
    CHECK(second.rangeReads==before+1);
    // Equal storage does not imply a live registration, even after a copy.
    auto old=last->Get_Category_Range_Revision();
    last.emplace(4);last->startIndex=18;
    CHECK(last->Get_Category_Range_Revision()!=old);
    auto copied=*last;
    CHECK(copied.Get_Category_Range_Revision()!=last->Get_Category_Range_Revision());
    visit();
    CHECK(last->rangeReads==1);
    tail.model.passes=2;
    visit();
    CHECK(laneCalls==2&&last->rangeReads==1);
    tail.model.passes=1;
    last->revision.Reset();last->strip=true;
    visit();
    CHECK(laneCalls==2&&last->rangeReads==1);

    // Exercise the real extracted category and reverse page cursor. The
    // leading draw establishes the pin and is outside the measured tail.
    namespace ms=rts::mesh_schedule;
    auto probe=std::make_unique<ms::Probe>();
    static long long tick=0;
    probe->clock=[] {return ++tick;};
    ms::Row rows[12]{};
    unsigned sample=0;
    auto measure=[&](unsigned frame=5,unsigned player=2,bool translucent=false){
        auto &row=rows[sample++];
        probe->Begin(row,frame,sample>1);
        {
            ms::Flush flush(probe.get(),player,8,translucent);
            visit();
        }
        probe->Finish();
        CHECK(!ms::Probe::active&&row.valid&&row.emptyPair==1);
        return row;
    };
    last->revision.Reset();last->strip=false;
    auto cold=measure();
    CHECK(cold.categories==1&&cold.cold==1&&cold.complete==1&&cold.draws==2&&!cold.hits);
    tail.lighting=nullptr; // Dynamic data remains live, even on a structural hit.
    auto hot=measure();
    CHECK(hot.hits==1&&hot.hitDraws==2&&hot.hitQpc==1&&hot.completeQpc==1&&hot.compareQpc==1);
    CHECK(hot.envelopes==1&&hot.envelopeQpc==hot.categoriesQpc&&hot.categoriesQpc>hot.hitQpc);
    ++tail.offset;
    CHECK(measure().differentRows==1);
    second.revision.Reset();
    CHECK(measure().differentRows==1);
    CHECK(measure(5,3).cold==1);
    CHECK(measure(6,3).cold==1);
    CHECK(measure(6,3,true).categories==0);
    // Strip topology is immutable in a live polygon. Model registration of
    // a replacement by giving the changed mock a fresh range revision.
    last->revision.Reset();last->strip=true;
    auto split=measure();
    CHECK(split.blocked==1&&split.splitDraws==1&&!split.completeQpc&&!split.hits);
    last->revision.Reset();last->strip=false;last->laneOverride=2;
    CHECK(measure().world==1);
    last->laneOverride=0;
    CHECK(measure().declined==1);
    laneMode=0;
}

static void TaskPageBoundaries(){
    using namespace rts::render;
    using Page=MeshTaskPage<DX8PolygonRendererClass,MeshClass>;
    CHECK(!MeshTaskPageEnabled());
    const bool requested=rts::performance::IsOne(std::getenv("RTS_MESH_TASK_PAGE"));
    for(bool title:{false,true}){
        rts::performance::UseNativeDefaults()=title;
        const bool enabled=title&&requested;
        CHECK(MeshTaskPageEnabled()==enabled);
        const bool stream=enabled&&
            rts::performance::IsOne(rts::performance::Option("RTS_DRAW_STREAM"))&&
            rts::performance::IsOne(rts::performance::Option("RTS_WORLD_STREAM"))&&
            rts::performance::IsOne(rts::performance::Option("RTS_OWNER_VIEW"));
        const bool page=stream&&rts::performance::IsOne(std::getenv("RTS_RIGID_PAGE"));
        const char *writerSetting=std::getenv("RTS_RIGID_RUN_WRITER");
        const bool writer=stream&&(!writerSetting||rts::performance::IsOne(writerSetting));
        CHECK(RigidPageEnabled()==page);
        CHECK(RigidRunWriterEnabled()==writer);
        GameRigidMeshScope::pageVisits=GameRigidMeshScope::pageFinishes=0;
        GameRigidMeshScope::runWriterAttempts=0;
        Reset();
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        MeshClass parent(0),shared(1);
        shared.parent=&parent;
        DX8PolygonRendererClass polygon(1);
        laneMode=3;
        laneCalls=startedRuns=0;
        const auto before=allocations;
        for(int i=0;i<96;++i)Queue(cat,shared,polygon);
        CHECK(cat.taskPage.Any()==enabled&&bool(cat.render_task_head)==!enabled);
        CHECK(allocations==before+(enabled?0u:96u)&&shared.refs==97&&cat.Anything_To_Render());
        c.Render();
        CHECK(!cat.Anything_To_Render()&&shared.refs==1&&retains==releases);
        CHECK(rendered==std::vector<int>(96,1)&&!activeRuns);
        if(enabled&&CategoryStreamEnabled()){
            CHECK(startedRuns==1&&laneCalls==96&&cat.material.mapperReads==2);
            // After the first draw, both page routes finish one 95-draw tail.
            // Only the run writer should invoke TryRunDraw for that tail.
            const bool usesPage=page||writer;
            CHECK(GameRigidMeshScope::pageVisits==(usesPage?95:0)&&GameRigidMeshScope::pageFinishes==(usesPage?1:0));
            CHECK(GameRigidMeshScope::runWriterAttempts==(writer?95:0));
            CHECK(polygon.rangeReads==2&&shared.model.passReads==2);
            CHECK(!cat.idleRigidCount&&!cat.idleRigidTasks);
        }
        laneMode=0;
    }
    if(!requested)return;
    if(CategoryStreamEnabled())CategoryStreamTransitions(true);
    for(bool failFirst:{false,true}){
        Reset();
        DX8RigidFVFCategoryContainer c;
        MeshClass mesh(1);
        DX8PolygonRendererClass polygon(1);
        {
            DX8TextureCategoryClass cat(c);
            rejectGrowth=failFirst;
            Queue(cat,mesh,polygon);
            rejectGrowth=false;
            CHECK(mesh.refs==2&&cat.taskPage.Any()!=failFirst);
            CHECK(c.visible_texture_category_list[0].Remove_Head()==&cat);
        }
        CHECK(mesh.refs==1&&retains==releases);
    }
    // Unwind with a skipped prefix. The active reference releases exactly
    // once and the unvisited tail is still owned by the category.
    {
        Reset();
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        MeshClass early(1),active(2),tail(3);
        DX8PolygonRendererClass p(1);
        early.offset=VERTEX_BUFFER_OVERFLOW;
        Queue(cat,tail,p);Queue(cat,active,p);Queue(cat,early,p);
        onWorld=[] {throw 17;};
        bool caught=false;
        try {c.Render();}catch(int number){caught=number==17;}
        onWorld=nullptr;
        CHECK(caught&&!cat.renderingList&&!c.renderingCategories&&active.refs==1);
        CHECK(cat.Pending()==(std::vector<int>{1,3})&&early.refs==2&&tail.refs==2);
        cat.Clear_Render_List();
        CHECK(retains==releases&&rendered.empty());
    }
    // A refused allocation must leave the previous page usable. A later
    // successful allocator cannot slip a task behind the linked prefix.
    for(int count:{0,8}){
        Reset();
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        MeshClass mesh(1);
        DX8PolygonRendererClass a(1),b(2),d(3);
        for(int i=0;i<count;++i)Queue(cat,mesh,a);
        rejectGrowth=true;
        Queue(cat,mesh,b);
        rejectGrowth=false;
        Queue(cat,mesh,d);
        CHECK(cat.render_task_head&&cat.taskPage.Any()==bool(count)&&mesh.refs==count+3);
        c.Render();
        std::vector<int> expected{3,2};
        expected.insert(expected.end(),count,1);
        CHECK(rendered==expected&&retains==releases&&mesh.refs==1);
        Queue(cat,mesh,a);
        CHECK(!cat.render_task_head&&cat.taskPage.Any());
        cat.Clear_Render_List();
        CHECK(retains==releases&&!cat.Anything_To_Render());
    }
    // Grow through every size, force a linked prefix and preserve LIFO
    // across that boundary when both sides contain skipped skin tasks.
    {
        Reset();
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        MeshClass ready(1),early(2),late(3);
        early.offset=late.offset=VERTEX_BUFFER_OVERFLOW;
        std::vector<DX8PolygonRendererClass> items;
        std::vector<int> expected;
        const int cap=Page::Limit;
        for(int i=0;i<cap+3;++i)items.emplace_back(i);
        const auto before=allocations;
        for(int i=0;i<cap+3;++i)
            Queue(cat,i==cap-2?early:i==cap+1?late:ready,items[i]);
        CHECK(cat.taskPage.Any()&&cat.render_task_head&&allocations==before+3);
        for(int i=cap+2;i>=0;--i)if(i!=cap-2&&i!=cap+1)expected.push_back(i);
        c.Render();
        CHECK(rendered==expected&&cat.Pending()==(std::vector<int>{3,2}));
        CHECK(ready.refs==1&&late.refs==2&&early.refs==2);
        early.offset=late.offset=0;
        Queue(cat,ready,items[0]);
        c.Render();
        expected.insert(expected.end(),{0,cap+1,cap-2});
        CHECK(rendered==expected&&!cat.Anything_To_Render()&&retains==releases);
    }
    // A clear drains the newly prepended linked task before resuming
    // its page. A recursive clear cannot visit an active slot twice.
    {
        Reset();
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        MeshClass first(1),tail(2),fresh(3);
        DX8PolygonRendererClass p(1);
        Queue(cat,tail,p);Queue(cat,first,p);
        struct Callback {DX8TextureCategoryClass &cat;MeshClass &fresh;DX8PolygonRendererClass &p;} cb{cat,fresh,p};
        first.releaseData=&cb;
        first.onRelease=[](void *data){
            auto &cb=*static_cast<Callback*>(data);
            CHECK(releases==1&&cb.cat.Pending()==std::vector<int>{2});
            Queue(cb.cat,cb.fresh,cb.p);
            cb.cat.Clear_Render_List();
            CHECK(cb.cat.Pending()==(std::vector<int>{3,2}));
        };
        fresh.onRelease=[](void*){CHECK(releases==2);};
        tail.onRelease=[](void*){CHECK(releases==3);};
        cat.Clear_Render_List();
        CHECK(retains==releases&&releases==3&&!cat.Anything_To_Render());
        c.Render();
        CHECK(rendered.empty());
    }
    EntryFailureAndRecovery();MidFailureCancelsOverflowPrefix();FinalFailureCancelsOverflowAndOtherCategory();
    HealthyOverflowPreservesOrder();HealthyAllOverflowAndEmpty();
    TemplateSubmissionParity();CustomMeshKeepsVirtualUserData();RigidLaneLifetime();
    RecursiveClearKeepsReleaseOrder();MaterialReplacesHeadOnce();BoundedRequeue();
    ReleasePrependsBeforeTail(false);
    for(bool clear:{false,true}){
        OverflowGetterChangesList(clear);
        for(bool overflow:{false,true})WorldChangesPendingList(clear,overflow);
    }
    for(bool recycle:{false,true})for(bool overflow:{false,true})for(bool replace:{false,true})
        ReleaseReplacesPendingList(recycle,overflow,replace);
    CHECK(allocations==frees);
}

// Exercise the real category traversal. The renderer scope is a scripted
// boundary double: backend range validation is covered by the renderer test.
static void RigidRunWriterBoundaries(const char *title){
    using namespace rts::render;
    using Result=GameRigidMeshScope::LaneResult;
    if(std::strcmp(title,"unset")==0)CHECK(!_putenv_s("RTS_RIGID_RUN_WRITER",""));
    CHECK(!RigidRunWriterEnabled());
    if(std::strcmp(title,"other")!=0)rts::performance::SelectZeroHourDefaults();
    const bool native=rts::performance::UseNativeDefaults();
    CHECK(native==(std::strcmp(title,"other")!=0&&std::strcmp(title,"optout")!=0));
    const bool enabled=MeshTaskPageEnabled()&&
        (std::strcmp(title,"unset")==0||rts::performance::IsOne(std::getenv("RTS_RIGID_RUN_WRITER")))&&
        rts::performance::IsOne(rts::performance::Option("RTS_DRAW_STREAM"))&&
        rts::performance::IsOne(rts::performance::Option("RTS_WORLD_STREAM"))&&
        rts::performance::IsOne(rts::performance::Option("RTS_OWNER_VIEW"));
    CHECK(!RigidPageEnabled()&&RigidRunWriterEnabled()==enabled);

    const auto resetWriter=[] {
        GameRigidMeshScope::runWriterAttempts=0;
        GameRigidMeshScope::runWriterPolygons.clear();
        GameRigidMeshScope::runWriterResults.clear();
    };
    // One initial draw must already have established the lane. A single
    // remaining task is below the pilot's two-task continuation threshold.
    for(int count:{1,2,3,5,9}){
        Reset();resetWriter();
        laneMode=3;laneCalls=startedRuns=0;
        DX8RigidFVFCategoryContainer owner;
        DX8TextureCategoryClass cat(owner);
        MeshClass parent(0),shared(1);
        shared.parent=&parent;
        std::vector<DX8PolygonRendererClass> polygons;
        std::vector<int> expected,continued;
        polygons.reserve(count);
        for(int i=0;i<count;++i){
            polygons.emplace_back(i+1);
            expected.push_back(i+1);
            if(i)continued.push_back(i+1);
        }
        for(int i=count-1;i>=0;--i)Queue(cat,shared,polygons[i]);
        CHECK(cat.taskPage.Any()==MeshTaskPageEnabled());
        owner.Render();
        const bool attempted=enabled&&count>=3;
        CHECK(rendered==expected&&shared.refs==1&&retains==releases);
        CHECK(!cat.Anything_To_Render()&&!activeRuns);
        CHECK(GameRigidMeshScope::runWriterAttempts==(attempted?unsigned(count-1):0u));
        CHECK(GameRigidMeshScope::runWriterPolygons==(attempted?continued:std::vector<int>{}));
        CHECK(GameRigidMeshScope::runWriterResults==
            std::vector<Result>(attempted?count-1:0,Result::Appended));
    }

    if(native&&CategoryStreamEnabled()){
        // An ineligible model or overflow ends the current prefix. A saved
        // tail must not be consumed twice, even after the overflow is drained.
        for(bool overflow:{false,true}){
            Reset();resetWriter();
            laneMode=3;laneCalls=startedRuns=0;
            DX8RigidFVFCategoryContainer owner;
            DX8TextureCategoryClass cat(owner);
            MeshClass parent(0),first(1),second(2),barrier(3),fourth(4),fifth(5);
            first.parent=second.parent=barrier.parent=fourth.parent=fifth.parent=&parent;
            if(overflow)barrier.offset=VERTEX_BUFFER_OVERFLOW;
            else barrier.model.passes=2;
            DX8PolygonRendererClass a(1),b(2),blocked(3),d(4),e(5);
            Queue(cat,fifth,e);Queue(cat,fourth,d);Queue(cat,barrier,blocked);
            Queue(cat,second,b);Queue(cat,first,a);
            owner.Render();
            CHECK(rendered==(overflow?std::vector<int>{1,2,4,5}:std::vector<int>{1,2,3,4,5}));
            CHECK(GameRigidMeshScope::runWriterPolygons==(enabled?std::vector<int>{2}:std::vector<int>{}));
            if(overflow){
                CHECK(cat.Pending()==std::vector<int>{3}&&barrier.refs==2);
                barrier.offset=0;
                owner.AnythingToRender=true;
                owner.visible_texture_category_list[0].Add(&cat);
                owner.Render();
                CHECK(rendered==(std::vector<int>{1,2,4,5,3}));
            }
            CHECK(cat.Pending().empty()&&retains==releases&&!activeRuns);
            CHECK(first.refs==1&&second.refs==1&&barrier.refs==1&&fourth.refs==1&&fifth.refs==1);
        }

        // A failed barrier flush owns the pending tail. Recovery must not
        // replay an already appended prefix or retain the undrawn tasks.
        for(bool overflow:{false,true}){
            Reset(2);resetWriter();
            laneMode=3;laneCalls=startedRuns=0;
            DX8RigidFVFCategoryContainer owner;
            DX8TextureCategoryClass cat(owner);
            MeshClass parent(0),first(1),second(2),barrier(3),tail(4);
            first.parent=second.parent=barrier.parent=tail.parent=&parent;
            if(overflow)barrier.offset=VERTEX_BUFFER_OVERFLOW;
            else barrier.model.flags=MeshModelClass::SKIN;
            DX8PolygonRendererClass a(1),b(2),blocked(3),d(4);
            Queue(cat,tail,d);Queue(cat,barrier,blocked);Queue(cat,second,b);Queue(cat,first,a);
            owner.Render();
            CHECK(stickyFailure&&flushCalls==2&&rendered==(std::vector<int>{1,2}));
            CHECK(GameRigidMeshScope::runWriterPolygons==(enabled?std::vector<int>{2}:std::vector<int>{}));
            CHECK(cat.Pending().empty()&&retains==releases&&!activeRuns);
            stickyFailure=false;failAt=0;
            owner.AnythingToRender=true;
            owner.visible_texture_category_list[0].Add(&cat);
            owner.Render();
            CHECK(rendered==(std::vector<int>{1,2})&&cat.Pending().empty());
            CHECK(first.refs==1&&second.refs==1&&barrier.refs==1&&tail.refs==1);
        }

        // A rejection may happen before writing, after lights, or after
        // publishing the world. Resume the current draw exactly once; the
        // callback clears a pending tail and prepends fresh work. The zero
        // triangle range is passed to a scripted decline, not validated by
        // this double.
        for(int mode:{0,1,2}){
            Reset();resetWriter();
            laneMode=3;laneCalls=startedRuns=lightCalls=0;
            DX8RigidFVFCategoryContainer owner;
            DX8TextureCategoryClass cat(owner);
            MeshClass parent(0),first(1),second(2),miss(3),tail(4),fresh(5);
            first.parent=second.parent=miss.parent=tail.parent=fresh.parent=&parent;
            LightEnvironmentClass lights;
            first.lighting=second.lighting=miss.lighting=tail.lighting=fresh.lighting=&lights;
            DX8PolygonRendererClass a(1),b(2),rejected(3),d(4),e(5);
            rejected.laneOverride=mode;
            if(mode==0)rejected.triangles=0;
            Queue(cat,tail,d);Queue(cat,miss,rejected);Queue(cat,second,b);Queue(cat,first,a);
            unsigned services=0;
            const auto service=[&]{
                ++services;
                CHECK(cat.Pending()==std::vector<int>{4}&&miss.refs==2);
                cat.Clear_Render_List();
                Queue(cat,fresh,e);
                CHECK(tail.refs==1);
                cat.Render(); // Re-entry must not replay the active task.
            };
            if(mode==2)rejected.onRigid=service;
            else onWorld=service;
            owner.Render();
            onWorld=nullptr;
            CHECK(services==1&&rendered==(std::vector<int>{1,2,3,5}));
            CHECK(laneCalls==4&&lightCalls==4);
            CHECK(cat.Pending().empty()&&retains==releases&&!activeRuns);
            CHECK(first.refs==1&&second.refs==1&&miss.refs==1&&tail.refs==1&&fresh.refs==1);
            if(enabled){
                CHECK(GameRigidMeshScope::runWriterPolygons==(std::vector<int>{2,3}));
                CHECK(GameRigidMeshScope::runWriterResults==
                    (std::vector<Result>{Result::Appended,mode==2?Result::World:Result::Declined}));
            }else CHECK(GameRigidMeshScope::runWriterAttempts==0);
        }
    }
    laneMode=0;
    CHECK(allocations==frees);
}
#endif

#if defined(MESH_SKIN_CONTAINER_FIXTURE) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
static void RigidWalkBoundaries(const char *mode){
    using Walk=rts::render::RigidWalk;
    using Light=rts::render::MeshLightEnvironment;
    using Template=rts::render::MeshPolygonTemplate<DX8PolygonRendererClass>;
    const auto is=[&](const char *name){return std::strcmp(mode,name)==0;};
    CHECK(!_putenv_s("RTS_RIGID_WALK",is("default")?"":is("invalid")?"10":is("disable")?"0":"1"));
    CHECK(!_putenv_s("RTS_ZH_OPTIMIZATIONS",is("optout")?"0":"1"));
    CHECK(!_putenv_s("RTS_MESH_TASK_PAGE",is("no_page")?"0":""));
    CHECK(!_putenv_s("RTS_MESH_VISIT",is("no_visit")?"0":""));
    CHECK(!_putenv_s("RTS_MATERIAL_STREAM",is("no_material")?"0":""));
    CHECK(!_putenv_s("RTS_MESH_STREAM",is("no_stream")?"0":""));
    CHECK(!_putenv_s("RTS_MESH_TEMPLATES",is("no_templates")?"0":""));
    CHECK(!_putenv_s("RTS_RIGID_STREAM","1"));
    CHECK(!_putenv_s("RTS_CATEGORY_STREAM","0"));
    CHECK(!_putenv_s("RTS_RIGID_LANES","0"));
    CHECK(!_putenv_s("RTS_MESH_LANES","0"));
    CHECK(!Walk::Enabled()&&!Walk::LayoutEnabled());
    if(!is("other"))rts::performance::SelectZeroHourDefaults();
    CHECK(Walk::Enabled()==(is("native") || is("default")));
    CHECK(Walk::LayoutEnabled()==(Walk::Enabled()&&rts::animation::ShadowCasterEpoch::Enabled()&&
        rts::performance::IsOne(std::getenv("RTS_RIGID_LAYOUT"))));
    if(!Walk::Enabled())return;

    struct Lights {
        int count=2;
        mutable unsigned reads=0;
        bool point=false;
        float value=4;
        int Get_Light_Count()const{++reads;return count;}
        Vector3 Get_Equivalent_Ambient()const{return {value,-0.f,.25f};}
        Vector3 Get_Light_Direction(int i)const{return {float(i),1,-1};}
        Vector3 Get_Light_Diffuse(int i)const{return {value,float(i),.75f};}
        bool isPointLight(int i)const{return point&&i==1;}
        Vector3 getPointCenter(int)const{return {1,2,3};}
        Vector3 getPointAmbient(int)const{return {4,5,6};}
        Vector3 getPointDiffuse(int)const{return {7,8,9};}
        float getPointIrad(int)const{return .5f;}
        float getPointOrad(int)const{return 10;}
    } lights;
    struct Info {
        struct {
            bool valid=true;
            int revision=1;
            const int *Peek_Valid_Frustum()const{return valid?&revision:nullptr;}
        } Camera;
        Lights *light_environment=nullptr;
        float alphaOverride=.75f,materialPassAlphaOverride=.25f,materialPassEmissiveOverride=2.f;
        bool extra=false,overrideFlags=false;
        bool Additional_Pass_Count()const{return extra;}
        bool Current_Override_Flags()const{return overrideFlags;}
    } info;
    struct Owner:MeshClass {
        Owner():MeshClass(0){}
        unsigned long long generation=0;
        unsigned queries=0;
        unsigned long long Shadow_Caster_Generation(){++queries;return generation;}
    } owner;
    MeshClass seed(99);
    struct Leaf:MeshClass {
        explicit Leaf(int number,MeshClass *root):MeshClass(number){parent=root;}
        bool hidden=false,special=false;
        bool Is_Plain_Mesh_Of(const MeshClass *root)const{return plain&&parent==root;}
        mutable unsigned hiddenReads=0;
        bool Is_Not_Hidden_At_All()const{++hiddenReads;return !hidden;}
        Walk::Result result=Walk::Result::Visible;
        Light m_localLightEnv;
        const Light *LightEnvironment=nullptr;
        float m_alphaOverride=0,m_materialPassAlphaOverride=0,m_materialPassEmissiveOverride=0;
        Template polygons;
        void record(std::initializer_list<DX8PolygonRendererClass *> items){
            struct List {
                bool empty=true;
                bool Is_Empty()const{return empty;}
                bool Add_Tail(DX8PolygonRendererClass *){empty=false;return true;}
            } list;
            polygons.Invalidate();
            for(auto *item:items)polygons.Register(list,item);
        }
    } first(1,&owner),second(2,&owner),hidden(3,&owner),outside(4,&owner);
    struct View {
        bool ready=true;
        int active=0;
        std::vector<Leaf*> leaves;
        bool Ready()const{return ready;}
        struct Node {Leaf *Model;};
        int Count()const{return static_cast<int>(leaves.size());}
        Node operator[](int i)const{return {leaves[i]};}
        Leaf *const *BorrowLodZero(unsigned &count)const{
            CHECK(ready&&!active);
            count=static_cast<unsigned>(leaves.size());
            return leaves.data();
        }
        Leaf *Peek(int lod,int i)const{
            CHECK(ready&&lod==active);
            return static_cast<size_t>(i)<leaves.size()?leaves[i]:nullptr;
        }
    } view;
    Walk::Counts stats;
    std::vector<int> seen,planes;
    auto visit=[&](int index=0,rts::render::RigidLayout *layout=nullptr,unsigned frame=0){
        return Walk::Render<Leaf>(&owner,view,view.active,index,info,
            [](Leaf *leaf){return leaf->special?nullptr:&leaf->polygons;},
            [&](Leaf *leaf,int revision){planes.push_back(revision);return leaf->result;},
            [&](Leaf *leaf){seen.push_back(leaf->id);},&stats,layout,frame);
    };
    hidden.hidden=true;
    outside.result=Walk::Result::Outside;
    DX8PolygonRendererClass a(11),b(22),tail(33),warm(99),detached(44);
    first.record({&a});
    second.record({&b});
    outside.record({&detached}); // No category may be followed for a culled renderer.
    view.leaves={&first,&hidden,&outside,&second,&first};
    for(int test:{-2,-1,0,1,2,3,4,5,6,-2}){
        Reset();
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        a.category=b.category=warm.category=&cat;
        Queue(cat,seed,warm);
        c.AnythingToRender=false;
        lights.point=test==6;
        lights.count=lights.point?2:test;
        info.light_environment=test==-2?nullptr:&lights;
        // Different sentinels expose a whole-structure copy of inactive
        // slots. Compare each mesh with its own ordinary capture.
        Light one,two;
        std::memset(&one,0x51,sizeof(one));
        std::memset(&two,0x79,sizeof(two));
        first.m_localLightEnv=one;
        second.m_localLightEnv=two;
        one.Capture(info.light_environment);
        two.Capture(info.light_environment);
        lights.reads=0;stats={};seen.clear();planes.clear();
        CHECK(visit()==-1);
        const bool shared=test>=0&&test<=4;
        CHECK(stats.runs==1&&stats.visible==3&&stats.cold==0&&stats.hidden==1&&stats.outside==1);
        CHECK(stats.packets==unsigned(Walk::PacketEnabled()));
        CHECK(stats.singles==(Walk::PacketEnabled()?3u:0u)&&stats.continued==(Walk::PacketEnabled()?2u:0u));
        CHECK(stats.copies==(shared?2u:0u)&&lights.reads==(test==-2?0u:shared?1u:3u));
        CHECK(seen==(std::vector<int>{1,3,4,2,1})&&planes==std::vector<int>(4,1));
        CHECK(first.LightEnvironment==(test==-2?nullptr:&first.m_localLightEnv));
        CHECK(second.LightEnvironment==(test==-2?nullptr:&second.m_localLightEnv));
        CHECK(!std::memcmp(&first.m_localLightEnv,&one,sizeof(one)));
        CHECK(!std::memcmp(&second.m_localLightEnv,&two,sizeof(two)));
        CHECK(second.m_alphaOverride==.75f&&second.m_materialPassAlphaOverride==.25f&&
            second.m_materialPassEmissiveOverride==2.f&&!hidden.m_alphaOverride&&!outside.m_alphaOverride);
        CHECK(first.refs==3&&second.refs==2&&hidden.refs==1&&outside.refs==1);
        CHECK(c.AnythingToRender&&cat.renderListEpoch==4&&c.visible_texture_category_list[0].addCalls==1);
        CHECK(cat.Pending()==(std::vector<int>{1,2,1,99}));
        c.Render();
        CHECK(rendered==(std::vector<int>{11,22,11,99})&&retains==4&&retains==releases);
    }

    // Every decline leaves this same child for the original render loop.
    Reset();
    stats={};seen.clear();planes.clear();
    view.leaves={&first};
    owner.dirty=true;CHECK(visit()==0);owner.dirty=false;
    owner.parent=&seed;CHECK(visit()==0);owner.parent=nullptr;
    view.ready=false;CHECK(visit()==0);view.ready=true;
    info.extra=true;CHECK(visit()==0);info.extra=false;
    info.overrideFlags=true;CHECK(visit()==0);info.overrideFlags=false;
    info.Camera.valid=false;CHECK(visit()==0);info.Camera.valid=true;
    const unsigned csr=_mm_getcsr();
    _mm_setcsr((csr&~_MM_EXCEPT_MASK)&~_MM_MASK_INVALID);
    const int unmasked=visit();
    _mm_setcsr(csr);
    CHECK(unmasked==0&&stats.runs==0);
    first.special=true;CHECK(visit()==0);first.special=false;
    first.parent=&seed;CHECK(visit()==0);first.parent=&owner;
    first.plain=false;CHECK(visit()==0);first.plain=true;
    first.polygons.Invalidate();CHECK(visit()==0);
    first.record({&a});
    first.result=Walk::Result::Ordinary;CHECK(visit()==0);first.result=Walk::Result::Visible;
    CHECK(stats.declined==5&&seen.empty()&&planes.size()==1&&!retains);

    // A page with free space is insufficient without live list membership
    // and an idle category. Exercise the actual Add_Render_Task fallback,
    // including a closing skin queue and an early flush failure.
    for(int boundary=0;boundary<6;++boundary){
        Reset(boundary==5?1:0);
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        PendingSkinSubmission pending;
        a.category=warm.category=&cat;
        Queue(cat,seed,warm);
        if(boundary==0)CHECK(c.visible_texture_category_list[0].Remove_Head()==&cat);
        if(boundary==1)cat.renderingList=true;
        if(boundary==2)cat.clearingList=true;
        if(boundary==3){pending.closing=true;c.pendingSkins=&pending;}
        if(boundary==4){cat.renderingList=true;Queue(cat,seed,warm);cat.renderingList=false;}
        stats={};seen.clear();planes.clear();
        CHECK(visit()==(boundary==5?-1:1));
        CHECK(stats.visible==1&&stats.cold==unsigned(boundary!=5));
        CHECK(first.refs==(boundary==3?1:2)&&c.visible_texture_category_list[0].Peek_Head()==&cat);
        CHECK(bool(cat.render_task_head)==(boundary==1||boundary==2||boundary==4));
        c.pendingSkins=nullptr;cat.renderingList=cat.clearingList=false;
        c.Render();
        CHECK(retains==releases&&first.refs==1&&seed.refs==1&&stickyFailure==(boundary==5));
        CHECK(rendered.empty()==(boundary==5));
    }

    // A warm prefix followed by growth. The ordinary resize callback
    // replaces the LOD, dirties the camera and moves the remaining polygon.
    // The suffix still follows its live category and the next child must
    // observe the new light source, camera and material overrides.
    for(bool reject:{false,true}){
        Reset();
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass hot(c),full(c);
        a.category=tail.category=&hot;
        b.category=&full;
        Queue(hot,seed,a);
        for(int i=0;i<8;++i)Queue(full,seed,b);
        CHECK(hot.taskPage.CanPushWithoutGrowth()&&!full.taskPage.CanPushWithoutGrowth());
        first.record({&a,&b,&tail});
        second.record({&a});
        view.active=0;view.leaves={&first,&outside};
        lights={};info={};info.light_environment=&lights;
        stats={};seen.clear();planes.clear();
        rejectGrowth=reject;
        onTaskGrowth=[&]{
            CHECK(first.refs==2&&first.LightEnvironment==&first.m_localLightEnv);
            view.active=1;view.leaves={&hidden,&second};
            info.Camera.valid=false;info.Camera.revision=9;
            info.alphaOverride=.5f;lights.value=17;
            tail.category=&full;
        };
        CHECK(visit()==1);
        rejectGrowth=false;
        CHECK(!onTaskGrowth&&first.refs==4&&second.refs==1&&stats.cold==1&&stats.visible==1);
        CHECK(hot.renderListEpoch==2&&full.renderListEpoch==10&&bool(full.render_task_head)==reject);
        CHECK(visit(1)==1&&seen==std::vector<int>(1,1)&&lights.reads==1);
        info.Camera.valid=true;
        CHECK(visit(1)==-1&&seen==(std::vector<int>{1,2})&&planes==(std::vector<int>{1,9}));
        CHECK(first.m_localLightEnv.Get_Equivalent_Ambient().X==4&&first.m_alphaOverride==.75f);
        CHECK(second.m_localLightEnv.Get_Equivalent_Ambient().X==17&&second.m_alphaOverride==.5f);
        CHECK(lights.reads==2&&stats.copies==0&&stats.cold==1);
        CHECK(hot.Pending()==(std::vector<int>{2,1,99})&&full.Pending().size()==10);
        c.Render();
        std::vector<int> expected(10,22);
        expected.front()=33;
        expected.insert(expected.end(),3,11);
        CHECK(rendered==expected&&retains==13&&releases==retains&&first.refs==1&&second.refs==1);
    }

    if(Walk::LayoutEnabled()){
        using Epoch=rts::animation::ShadowCasterEpoch;
        Epoch epoch;
        rts::render::RigidLayout layout;
        auto bind=[&]{
            owner.generation=epoch.Observe(&owner,view,true);
            CHECK(owner.generation);
        };
        view.active=0;view.leaves={&first,&hidden,&outside,&second,&first};
        first.record({&a,&b});second.record({&b,&a});
        first.hiddenReads=second.hiddenReads=hidden.hiddenReads=outside.hiddenReads=0;
        lights={};info={};info.light_environment=&lights;
        stats={};seen.clear();planes.clear();
        bind();
        // No proof is borrowed until every ordinary walk guard has passed.
        info.extra=true;CHECK(visit(0,&layout,17)==0);info.extra=false;
        info.overrideFlags=true;CHECK(visit(0,&layout,17)==0);info.overrideFlags=false;
        owner.dirty=true;CHECK(visit(0,&layout,17)==0);owner.dirty=false;
        owner.parent=&seed;CHECK(visit(0,&layout,17)==0);owner.parent=nullptr;
        info.Camera.valid=false;CHECK(visit(0,&layout,17)==0);info.Camera.valid=true;
        CHECK(!owner.queries&&!layout.generation);
        {
            Reset();
            DX8RigidFVFCategoryContainer c;
            DX8TextureCategoryClass left(c),right(c);
            a.category=warm.category=&left;
            b.category=tail.category=&right;
            Queue(left,seed,warm);Queue(right,seed,tail);
            CHECK(visit(0,&layout,17)==-1);
            CHECK(layout.hidden==2&&layout.count==5&&stats.layout.builds==1&&!stats.layout.hits);
            CHECK(first.hiddenReads==2&&hidden.hiddenReads==1&&outside.hiddenReads==1&&second.hiddenReads==1);
            CHECK(seen==(std::vector<int>{1,3,4,2,1})&&planes==std::vector<int>(4,1));
            CHECK(stats.layout.visible==3&&stats.layout.hidden==1&&stats.layout.outside==1);
            CHECK(stats.layout.pushed==6&&stats.layout.alternating==2&&stats.layout.consecutive==2);
            CHECK(left.Pending()==(std::vector<int>{1,2,1,99})&&right.Pending()==left.Pending());
            CHECK(left.renderListEpoch==4&&right.renderListEpoch==4&&first.refs==5&&second.refs==3);
            c.Render();
            CHECK(rendered==(std::vector<int>{22,22,22,33,11,11,11,99})&&retains==8&&releases==retains);
        }
        // Reuse the visibility layout across a pose update. Both old
        // categories are gone. Templates, camera, cull and light change.
        {
            Reset();
            DX8RigidFVFCategoryContainer c;
            DX8TextureCategoryClass fresh(c);
            b.category=warm.category=&fresh;
            a.category=nullptr;
            first.record({&b});second.record({&a});
            second.result=Walk::Result::Outside;
            Queue(fresh,seed,warm);
            epoch.Invalidate(Epoch::World);bind();
            info.Camera.revision=19;info.alphaOverride=.125f;lights.value=31;
            seen.clear();planes.clear();
            CHECK(visit(0,&layout,18)==-1);
            CHECK(stats.layout.hits==1&&stats.layout.newFrame==1&&stats.layout.newPose==1);
            CHECK(stats.layout.skipped==5&&first.hiddenReads==2&&hidden.hiddenReads==1&&second.hiddenReads==1);
            CHECK(seen==(std::vector<int>{1,3,4,2,1})&&planes==std::vector<int>(4,19));
            CHECK(first.m_alphaOverride==.125f&&first.m_localLightEnv.Get_Equivalent_Ambient().X==31);
            CHECK(fresh.Pending()==(std::vector<int>{1,1,99})&&second.refs==1);
            c.Render();
            CHECK(rendered==(std::vector<int>{22,22,99})&&retains==releases);
            second.result=Walk::Result::Visible;
        }
        // A live eligibility or registration loss must still return this
        // exact child before touching its category, even on a same-frame hit.
        first.special=true;seen.clear();planes.clear();
        CHECK(visit(0,&layout,18)==0);first.special=false;
        first.polygons.Invalidate();
        CHECK(visit(0,&layout,18)==0);first.record({&a});
        first.result=Walk::Result::Ordinary;
        CHECK(visit(0,&layout,18)==0);first.result=Walk::Result::Visible;
        CHECK(stats.layout.hits==4&&stats.layout.newFrame==1&&stats.layout.declined==3);
        CHECK(seen.empty()&&planes==std::vector<int>(1,19));
        hidden.hidden=false;epoch.OnHiddenWrite(true,false);bind();
        CHECK(visit(1,&layout,19)==1&&layout.hidden==0&&stats.layout.builds==2);
        // Index 3's model must decline, not try a stale category.
        hidden.hidden=true;epoch.Invalidate(Epoch::AnimationVisibility);bind();
        second.special=true;
        CHECK(visit(1,&layout,20)==3&&layout.hidden==2&&stats.layout.builds==3);
        second.special=false;
        // A missing proof must also recheck the live parent and plain flag.
        owner.generation=0;first.plain=false;
        CHECK(visit(0,&layout,21)==0&&stats.layout.noProof==1);first.plain=true;

        // Fill a formerly hot category through an alternating template.
        // Growth destroys a future child and moves the final polygon.
        for(bool reject:{false,true}){
            Reset();
            DX8RigidFVFCategoryContainer c;
            DX8TextureCategoryClass full(c),other(c);
            a.category=&full;b.category=tail.category=&other;
            for(int i=0;i<7;++i)Queue(full,seed,a);
            Queue(other,seed,b);
            first.record({&a,&b,&a,&tail});
            auto future=std::make_unique<Leaf>(5,&owner);
            view.active=0;view.leaves={&first,future.get()};
            epoch.Invalidate(Epoch::Binding);bind();
            stats={};seen.clear();planes.clear();info={};
            rejectGrowth=reject;
            onTaskGrowth=[&]{
                CHECK(first.refs==3&&future->refs==1&&seen==std::vector<int>(1,1));
                epoch.Invalidate(Epoch::Binding);owner.generation=0;
                view.active=1;view.leaves={&hidden};future.reset();
                info.Camera.valid=false;tail.category=&full;
            };
            CHECK(visit(0,&layout,22)==1);
            rejectGrowth=false;
            CHECK(!onTaskGrowth&&!future&&stats.layout.cold==1&&stats.layout.pushed==2);
            CHECK(first.refs==5&&full.renderListEpoch==10&&other.renderListEpoch==2);
            CHECK(bool(full.render_task_head)==reject&&visit(1,&layout,22)==1);
            info.Camera.valid=true;
            const auto before=owner.queries;
            CHECK(visit(1,&layout,22)==-1&&owner.queries==before);
            c.Render();
            std::vector<int> expected(12,11);
            expected[0]=expected[1]=22;expected[2]=33;
            CHECK(rendered==expected&&retains==12&&releases==retains&&first.refs==1);
        }
    }

    if(!Walk::PacketEnabled())return;
    // Declining the second cull leaves even an already gathered third
    // leaf untouched. Its renderer has no usable category.
    {
        Reset();
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        a.category=warm.category=&cat;
        Queue(cat,seed,warm);
        first.record({&a});second.record({&b});
        second.result=Walk::Result::Ordinary;
        outside.result=Walk::Result::Visible;
        view.active=0;view.leaves={&first,&second,&outside};
        stats={};seen.clear();planes.clear();info={};
        CHECK(visit()==1&&stats.declined==1&&stats.packets==1&&stats.visible==1);
        CHECK(seen==std::vector<int>{1}&&planes.size()==2&&cat.renderListEpoch==2);
        CHECK(!outside.LightEnvironment&&second.refs==1&&outside.refs==1);
        second.result=Walk::Result::Visible;
        outside.result=Walk::Result::Outside;
        c.Render();
        CHECK(rendered==(std::vector<int>{11,99})&&retains==releases);
    }

    // Eight occurrences of one category, across a packet boundary. Its
    // eighth visible leaf must grow. The callback destroys a later leaf
    // from that very packet and replaces the LOD and camera.
    for(bool reject:{false,true}){
        Reset();
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        a.category=b.category=warm.category=&cat;
        Queue(cat,seed,warm);
        auto retired=std::make_unique<Leaf>(5,&owner);
        first.record({&a});second.record({&b});retired->record({&b});
        view.active=0;view.leaves={&first,&second,&hidden,&outside,&first,&second,
            &first,&second,&first,&second,retired.get(),&first};
        stats={};seen.clear();planes.clear();
        lights={};info={};info.light_environment=&lights;
        rejectGrowth=reject;
        onTaskGrowth=[&]{
            CHECK(seen==(std::vector<int>{1,2,3,4,1,2,1,2,1,2}));
            CHECK(planes==std::vector<int>(9,1)&&first.refs==5&&second.refs==4&&retired->refs==1);
            view.active=1;view.leaves={&hidden};
            retired.reset();
            info.Camera.valid=false;info.Camera.revision=23;
        };
        CHECK(visit()==10);
        rejectGrowth=false;
        CHECK(!retired&&!onTaskGrowth&&stats.packets==2&&stats.singles==8&&stats.continued==6);
        CHECK(stats.cold==1&&cat.renderListEpoch==9&&bool(cat.render_task_head)==reject);
        CHECK(visit(10)==10&&seen.size()==10);
        info.Camera.valid=true;
        CHECK(visit(10)==-1&&planes.size()==9);
        c.Render();
        CHECK(rendered==(std::vector<int>{22,11,22,11,22,11,22,11,99}));
        CHECK(retains==9&&releases==9&&first.refs==1&&second.refs==1);
    }

    // An individual submission outside the walk must handle the cold
    // suffix exactly once, even if growth moves a later category.
    {
        Reset();
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass hot(c),full(c);
        a.category=tail.category=warm.category=&hot;
        b.category=&full;
        Queue(hot,seed,warm);
        for(int i=0;i<8;++i)Queue(full,seed,b);
        stats={};
        first.polygons.Invalidate();
        CHECK(!Walk::SubmitIndividual(&first,first.polygons,&stats));
        first.record({&a});second.record({&a,&b,&tail});
        CHECK(Walk::SubmitIndividual(&first,first.polygons,&stats));
        CHECK(stats.individual==1&&stats.individualHot==1&&first.refs==2);
        onTaskGrowth=[&]{CHECK(second.refs==2);tail.category=&full;};
        CHECK(Walk::SubmitIndividual(&second,second.polygons,&stats));
        CHECK(!onTaskGrowth&&stats.individual==2&&stats.individualHot==1&&second.refs==4);
        CHECK(hot.Pending()==(std::vector<int>{2,1,99})&&full.Pending().size()==10);
        c.Render();
        std::vector<int> expected(10,22);
        expected.front()=33;
        expected.insert(expected.end(),{11,11,99});
        CHECK(rendered==expected&&retains==13&&releases==retains);
    }
}

static void MeshDefaults(const char *mode){
    using namespace rts::render;
    const auto is=[&](const char *name){return std::strcmp(mode,name)==0;};
    const char *value=is("explicit")?"1":is("disable")?"0":is("invalid")?"10":"";
    for(const char *option:{"RTS_SKIN_SUBMIT","RTS_MESH_TASK_PAGE","RTS_MESH_VISIT","RTS_MATERIAL_STREAM","RTS_BOUNDS_STREAM",
            "RTS_RIGID_RUN_WRITER","RTS_RIGID_PAGE","RTS_DRAW_STREAM","RTS_WORLD_STREAM","RTS_OWNER_VIEW",
            "RTS_CATEGORY_STREAM","RTS_MESH_STREAM","RTS_MESH_LANES","RTS_RIGID_LANES","RTS_VISIT_STREAM"})
        CHECK(_putenv_s(option,value)==0);
    CHECK(_putenv_s("RTS_ZH_OPTIMIZATIONS",is("optout")||is("explicit")?"0":"")==0);
    if(!is("other"))rts::performance::SelectZeroHourDefaults();
    const bool native=is("native");
    CHECK(!SkinSubmitEnabled()); // Explicit opt-in only, including with native defaults.
    CHECK(RigidRunWriterEnabled()==native&&!RigidPageEnabled());
    CHECK(MeshTaskPageEnabled()==native&&MeshVisitEnabled()==native&&MaterialStreamEnabled()==native);
    CHECK(MeshBoundsStreamEnabled()==native&&CategoryStreamEnabled()==native);
    // These options already permitted explicit selection outside native ZH.
    const bool enabled=native||is("explicit");
    CHECK(MeshStreamEnabled()==enabled&&MeshLanesEnabled()==enabled);
    CHECK(RigidLanesEnabled()==enabled&&PlayerVisitEnabled()==enabled);
}

static void SkinSubmitBoundaries(){
    using namespace rts::render;
    using Result=GameRigidMeshScope::SkinResult;
    CHECK(!SkinSubmitEnabled());
    rts::performance::SelectZeroHourDefaults();
    const bool enabled=rts::performance::IsOne(std::getenv("RTS_SKIN_SUBMIT"))&&
        rts::performance::IsOne(rts::performance::Option("RTS_OWNER_VIEW"));
    CHECK(SkinSubmitEnabled()==enabled);
    enum Scenario { Adjacent, Strip, Alpha, Custom, FinalRelease, Decline, LightsOnly, Ordinary, Clear, Throw, Overflow };
    for(int test=Adjacent;test<=Overflow;++test){
        Reset();
        lightCalls=worldCalls=laneCalls=startedRuns=skinAttempts=0;
        laneMode=2;
        GameRigidMeshScope::skinResult=test==Decline?Result::Bypass:test==LightsOnly?Result::Flushed:
            test==Ordinary||test==Clear||test==Throw?Result::Submitted:Result::Written;
        PendingSkinSubmission pending;
        DX8SkinFVFCategoryContainer owner;
        DX8TextureCategoryClass cat(owner);
        LightEnvironmentClass lights;
        MeshClass parent(0),first(1),second(2);
        DX8PolygonRendererClass a(1),b(2);
        for(auto *mesh:{&first,&second}){
            mesh->parent=&parent;
            mesh->lighting=&lights;
            mesh->model.flags=MeshModelClass::SKIN;
        }
        first.offset=a.startIndex=1;
        second.offset=b.startIndex=2;
        if(test==Strip)a.strip=true;
        if(test==Alpha)first.alpha=0.5f;
        if(test==Custom)first.plain=false;
        if(test==FinalRelease)first.onRelease=[](void*){CHECK(!activeRuns);};
        if(test==Overflow)second.offset=VERTEX_BUFFER_OVERFLOW;
        Queue(cat,first,a);
        Queue(cat,second,b);
        CHECK(cat.taskPage.Any());
        owner.pendingSkins=&pending;
        if(test==Throw&&enabled){
            onSkin=[&]{
                second.onRelease=[](void*){CHECK(!activeRuns);};
                throw 29;
            };
            bool caught=false;
            try{cat.Render();}catch(int error){caught=error==29;}
            onSkin=nullptr;
            CHECK(caught&&!activeRuns&&rendered.empty()&&skinAttempts==1);
            CHECK(second.refs==1&&first.refs==2&&cat.Pending()==std::vector<int>{1});
            owner.Finish_Skin_Submission();
            CHECK(first.refs==1&&retains==releases&&!cat.Anything_To_Render());
            continue;
        }
        if(test==Clear)onSkin=[&]{
            CHECK(second.refs==2&&cat.taskPage.Any());
            cat.Render(); // Re-entry cannot replay the detached task.
            cat.Clear_Render_List();
            CHECK(first.refs==1&&second.refs==2&&!cat.taskPage.Any());
            Queue(cat,first,a); // This new task belongs to the next skin buffer.
            CHECK(first.refs==2&&cat.nextSkinTasks&&!cat.Anything_To_Render());
        };
        cat.Render();
        onSkin=nullptr;
        const bool cleared=test==Clear&&enabled;
        const bool single=cleared||test==Overflow;
        const bool excluded=test==Alpha||test==Custom||test==FinalRelease;
        const unsigned attempts=!enabled||test==Overflow?0:excluded||cleared?1:2;
        CHECK(skinAttempts==attempts&&!activeRuns);
        CHECK(startedRuns==((test==Adjacent||test==Strip)&&enabled?1:attempts));
        CHECK(flushCalls==(cleared?3u:4u)&&lightCalls==(single?1u:2u));
        if(!enabled||test==Decline||test==LightsOnly)CHECK(!a.rangeReads&&!b.rangeReads);
        if(test==Strip&&enabled)CHECK(!a.rangeReads&&b.rangeReads==1);
        if(test==LightsOnly&&enabled)CHECK(!laneCalls&&worldCalls==2);
        if(test==Adjacent&&enabled)CHECK(!laneCalls&&!worldCalls&&!first.transformReads&&!second.transformReads);
        if(test==Overflow){
            CHECK(rendered==std::vector<int>{1}&&second.refs==2&&cat.taskPage.Any());
        }else if(cleared)CHECK(rendered==std::vector<int>{2});
        else CHECK((rendered==std::vector<int>{2,1}));
        owner.Finish_Skin_Submission();
        if(cleared){
            CHECK(cat.Pending()==std::vector<int>{1}&&!cat.nextSkinTasks);
            owner.Cancel_Skin_Submission();
        }
        CHECK(first.refs==1&&second.refs==1&&retains==releases&&!cat.Anything_To_Render());
    }
}

static void SkinContainerLifetime(){
    rts::performance::SelectZeroHourDefaults();
    CHECK(rts::performance::UseNativeDefaults());
    CHECK(rts::render::MeshTaskPageEnabled()==rts::performance::IsOne(std::getenv("RTS_MESH_TASK_PAGE")));
    MeshClass parent(0),first(1),second(2),fresh(3);
    HTreeClass tree;
    parent.tree=&tree;
    MockLinks links;
    links.values.resize(34000,3);
    for(auto *mesh:{&first,&second,&fresh}){
        mesh->model.VertexBoneLink=&links;
        mesh->model.flags=MeshModelClass::SKIN;
        mesh->parent=&parent;
    }
    DX8PolygonRendererClass a(1),b(2),d(3);
    MaterialPassClass pass;
    int visits=0;
    pass.visit=[&]{++visits;};
    DX8SkinFVFCategoryContainer owner;
    owner.passes=owner.MAX_PASSES;
    DX8TextureCategoryClass category(owner),other(owner);
    a.model=&first.model;b.model=&second.model;d.model=&fresh.model;
    a.category=b.category=&category;d.category=&other;
    first.model.PolygonRendererList.values={&a};
    second.model.PolygonRendererList.values={&b};
    fresh.model.PolygonRendererList.values={&d};
    const auto submit=[&](DX8TextureCategoryClass &cat,MeshClass &mesh,DX8PolygonRendererClass &polygon){
        Queue(cat,mesh,polygon);
        owner.Add_Visible_Material_Pass(&pass,&mesh);
        owner.Add_Visible_Skin(&mesh);
    };
    const auto empty=[&]{
        CHECK(!owner.pendingSkins&&!owner.deferredSkins&&!owner.Anything_To_Render()&&!owner.VisibleSkinHead&&!owner.VisibleSkinTail);
        CHECK(!owner.VisibleVertexCount&&!owner.visible_matpass_head&&!owner.visible_matpass_tail);
        CHECK(!category.Anything_To_Render()&&!other.Anything_To_Render()&&!category.nextSkinTasks&&!other.nextSkinTasks);
        CHECK(!owner.visible_texture_category_list[0].Peek_Head()&&pass.refs==1);
        CHECK(first.refs==1&&second.refs==1&&fresh.refs==1&&retains==releases&&parent.refs==1);
        CHECK(first.model.refs==1&&second.model.refs==1&&fresh.model.refs==1);
        CHECK(!first.nextSkin&&!second.nextSkin&&!fresh.nextSkin);
    };
    // The second page reuses the same VB. Only the valid prefix can draw.
    first.model.vertices=second.model.vertices=34000;
    for(int failPage:{1,2})for(auto fault:{SkinFault::None,SkinFault::Allocation,SkinFault::Lock,
            SkinFault::Array,SkinFault::Commit,SkinFault::Bind}){
        if(fault==SkinFault::Allocation&&failPage==2)continue;
        Reset();
        visits=skinPage=0;
        faultPage=failPage;
        skinFault=fault;
        submit(category,second,b);
        submit(category,first,a);
        owner.Render();
        const int drawn=fault==SkinFault::None?2:failPage-1;
        CHECK(rendered==(drawn==2?std::vector<int>{1,2}:drawn?std::vector<int>{1}:std::vector<int>{}));
        CHECK(visits==drawn);
        empty();
        skinFault=SkinFault::None;
        rendered.clear();
        submit(category,fresh,d);
        owner.Render();
        CHECK(rendered==std::vector<int>{3}&&visits==drawn+1);
        empty();
    }
    // Share validation only for an exact mesh with warm scratch. Recheck
    // mutations of the same link allocation on every fresh submission.
    auto *stream=rts::render::NativeSkinStream::Current();
    fresh.model.vertices=24;
    _TempVertexBuffer.Resize(0);
    for(int attempt=0;attempt<4;++attempt){
        Reset();
        fresh.plain=attempt!=1;
        if(attempt==3)links.values[14]=4;
        submit(other,fresh,d);
        owner.Render();
        CHECK(stream->calls==unsigned(attempt==3?3:attempt+1));
        CHECK(stream->checkedCalls==unsigned(attempt>=2));
        CHECK(rendered==(attempt==3?std::vector<int>{}:std::vector<int>{3}));
        empty();
    }
    fresh.model.vertices=3;
    links.values[14]=3;

#ifdef RTS_SKIN_AHEAD_IMPL
    // Page one hints the first overflow mesh. Retire its entire hierarchy
    // at bind, before the live visit can accept or reject page two.
    first.model.vertices=65535;
    second.model.vertices=24;
    links.values.resize(65535,3);
    _TempVertexBuffer.Resize(65535);
    _TempNormalBuffer.Resize(65535);
    stream->window=true;
    for(bool detach:{false,true}){
        Reset();
        visits=skinPage=0;
        auto retired=std::make_unique<HTreeClass>();
        auto oldParent=std::make_unique<HLodClass>(7);
        retired->pose=41;
        oldParent->tree=retired.get();
        second.parent=oldParent.get();
        HLodClass replacement(8);
        HTreeClass live;
        live.pose=42;
        replacement.tree=&live;
        stream->hints=0;
        stream->observedPose=0;
        onBind=[&]{
            if(skinPage!=1)return;
            CHECK(stream->hints==4&&second.refs>1);
            second.parent=detach?nullptr:&replacement;
            oldParent.reset();
            retired.reset();
        };
        submit(category,second,b);
        submit(category,first,a);
        owner.Render();
        onBind=nullptr;
        CHECK(!oldParent&&!retired&&skinPage==2&&stream->hints==4);
        CHECK(stream->observedPose==(detach?0ull:42ull));
        CHECK(rendered==(detach?std::vector<int>{1}:std::vector<int>{1,2})&&visits==(detach?1:2));
        second.parent=&parent;
        empty();
    }
    stream->window=false;
    links.values.resize(34000);
#endif

    // Reenter at bind failure, during category setup and on the final
    // procedural pass. Even a duplicate of the active mesh needs fresh
    // vertices. Preserve FIFO material passes and LIFO category tasks.
    first.model.vertices=second.model.vertices=3;
    for(int source=0;source<3;++source){
        Reset();
        visits=skinPage=0;
        faultPage=1;
        skinFault=source==0?SkinFault::Bind:SkinFault::None;
        submit(category,first,a);
        bool fired=false;
        const auto again=[&]{
            if(fired)return;
            fired=true;
            submit(category,first,a);
            submit(category,second,b);
            submit(other,fresh,d);
            owner.Render();
            CHECK(skinPage==1);
        };
        if(source==0)onBind=again;
        if(source==1)rts::render::onMaterial=again;
        pass.visit=[&]{++visits;if(source==2)again();};
        owner.Render();
        onBind=rts::render::onMaterial=nullptr;
        pass.visit=[&]{++visits;};
        CHECK(fired&&owner.Anything_To_Render()&&!owner.VisibleVertexCount&&owner.deferredSkins);
        CHECK(rendered==(source?std::vector<int>{1}:std::vector<int>{})&&visits==int(source!=0));
        CHECK(!first.nextSkin&&!second.nextSkin&&!fresh.nextSkin);
        CHECK(category.Pending()==(std::vector<int>{2,1})&&other.Pending()==std::vector<int>{3});
        skinFault=SkinFault::None;
        rendered.clear();
        owner.Render();
        CHECK(rendered==(std::vector<int>{3,2,1})&&visits==3+int(source!=0));
        CHECK(fresh.offset==0&&second.offset==3&&first.offset==6);
        empty();
    }
    // A callback can invalidate a deferred overflow entry while the first
    // page is bound. A valid span behind it still needs its own second page.
    Reset();
    visits=skinPage=0;
    submit(category,first,a);
    pass.visit=[&]{
        fresh.model.vertices=3000;
        second.model.vertices=34000;
        submit(other,fresh,d);
        submit(category,second,b);
    };
    owner.Render();
    CHECK(owner.deferredSkins);
    pass.visit=[&]{++visits;};
    rendered.clear();
    first.model.vertices=34000;
    submit(category,first,a);
    skinPage=0;
    onBind=[&]{if(skinPage==1)second.parent=nullptr;};
    owner.Render();
    onBind=nullptr;
    CHECK(skinPage==2&&rendered==(std::vector<int>{1,3})&&visits==2&&fresh.offset==0);
    second.parent=&parent;
    first.model.vertices=second.model.vertices=fresh.model.vertices=3;
    empty();

    // Two reentrant submissions of the same mesh share exactly one VB span.
    Reset();
    visits=skinPage=0;
    submit(category,second,b);
    pass.visit=[&]{submit(category,first,a);submit(category,first,a);};
    owner.Render();
    pass.visit=[&]{++visits;};
    CHECK(owner.deferredSkins&&!first.nextSkin&&first.model.refs==2);
    rendered.clear();
    const int beforeDuplicate=first.model.deforms;
    owner.Render();
    CHECK(rendered==(std::vector<int>{1,1})&&visits==2);
    CHECK(first.model.deforms==beforeDuplicate+1);
    empty();

    // A virtual hierarchy query can clear the linked tail while the current
    // task is held separately. Do not prefetch or traverse its saved neighbor.
    // Clearing the base queue leaves the independent procedural queue intact.
    for(bool revoke:{false,true}){
        Reset();
        visits=skinPage=0;
        MeshClass queried(9);
        queried.tree=&tree;
        first.parent=&queried;
        submit(other,fresh,d);
        pass.visit=[&]{submit(category,second,b);submit(category,second,b);submit(category,first,a);};
        owner.Render();
        pass.visit=[&]{++visits;};
        CHECK(category.Pending()==(std::vector<int>{1,2,2}));
        rendered.clear();
        bool cleared=false;
        unsigned prefetched=0;
        queried.onTree=[&]{
            if(cleared||!category.renderingList)return;
            cleared=true;
            CHECK(category.Pending()==(std::vector<int>{2,2}));
            category.Clear_Render_List();
            prefetched=second.prefetched;
            if(revoke)queried.tree=nullptr;
        };
        owner.Render();
        CHECK(cleared&&second.prefetched==prefetched);
        CHECK(rendered==(revoke?std::vector<int>{}:std::vector<int>{1}));
        CHECK(visits==(revoke?2:3)&&queried.refs==1);
        first.parent=&parent;
        empty();
    }

    // Revalidate at replay and at draw. A stale callback must never cancel
    // a fresh actor sharing the new page or disturb a foreign queue.
    MeshClass source(11),alternateParent(12),foreign(13);
    HTreeClass accepted,compatible;
    alternateParent.tree=&accepted;
    MockLinks local;
    first.model.vertices=1100;
    MeshModelClass replacement;
    replacement.flags=MeshModelClass::SKIN;
    replacement.vertices=first.model.vertices;
    replacement.VertexBoneLink=&local;
    enum Change {NullTree,ShortTree,ChangedTree,Reparent,EqualModel,ChangedLinks,MissingLinks,
        ShortLinks,RegistrationABA,Unregistered,ForeignCategory,ForeignLink,LateBind,LateMaterial,LateFlush};
    for(int change=NullTree;change<=LateFlush;++change){
        Reset();
        visits=skinPage=0;
        source.tree=&accepted;
        accepted.bones=4;
        local.values.assign(1100,3);
        first.model.VertexBoneLink=&local;
        first.parent=&source;
        submit(category,second,b);
        pass.visit=[&]{
            submit(category,first,a);
            if(change==ForeignLink){
                first.parent=&alternateParent;
                first.offset=77;
                first.nextSkin=&foreign;
            }
        };
        owner.Render();
        pass.visit=[&]{++visits;};
        CHECK(owner.deferredSkins&&!owner.VisibleSkinHead&&!owner.VisibleVertexCount);
        CHECK(source.refs==2&&first.model.refs==2);
        rendered.clear();
        switch(change){
        case NullTree: source.tree=nullptr;break;
        case ShortTree: accepted.bones=3;break;
        case ChangedTree: source.tree=&compatible;break;
        case Reparent: first.parent=&alternateParent;break;
        case EqualModel: first.replacement=&replacement;break;
        case ChangedLinks: local.values.back()=2;break;
        case MissingLinks: first.model.VertexBoneLink=nullptr;break;
        case ShortLinks: local.values.pop_back();break;
        case RegistrationABA: ++category.skinRegistration;break;
        case Unregistered: first.model.PolygonRendererList.values.clear();break;
        case ForeignCategory: a.category=&other;break;
        case LateBind: onBind=[&]{first.parent=nullptr;};break;
        case LateMaterial: rts::render::onMaterial=[&]{first.replacement=&replacement;};break;
        case LateFlush: rts::render::onFlush=[&]{if(category.renderingList)source.tree=nullptr;};break;
        }
        const int before=first.model.deforms;
        submit(other,fresh,d);
        owner.Render();
        onBind=rts::render::onMaterial=rts::render::onFlush=nullptr;
        CHECK(rendered==std::vector<int>{3}&&visits==1);
        CHECK(first.model.deforms==before+int(change>=LateBind));
        if(change==ForeignLink)CHECK(first.nextSkin==&foreign&&first.offset==77);
        first.nextSkin=nullptr;
        first.replacement=nullptr;
        first.model.PolygonRendererList.values={&a};
        a.category=&category;
        CHECK(source.refs==1&&alternateParent.refs==1&&foreign.refs==1);
        empty();
    }
    // Fresh scalar fallback also needs a valid parent tree and every link.
    for(bool missing:{false,true}){
        Reset();
        source.tree=missing?nullptr:&accepted;
        accepted.bones=3;
        const int before=first.model.deforms;
        submit(category,first,a);
        owner.Render();
        CHECK(rendered.empty()&&first.model.deforms==before);
        empty();
    }
    first.parent=&parent;
    first.model.VertexBoneLink=&links;
    Reset();
    first.model.vertices=65536;
    submit(category,first,a);
    owner.Render();
    CHECK(rendered.empty());
    empty();
    // Deferred tasks own the mesh, not a stale hierarchy. A detach or
    // replacement before the next flush must cancel the pending draw.
    for(bool detach:{false,true}){
        Reset();
        submit(category,second,b);
        if(detach)second.parent=nullptr;
        else second.model.flags=0;
        owner.Render();
        second.parent=&parent;
        second.model.flags=MeshModelClass::SKIN;
        CHECK(rendered.empty());
        empty();
    }
    // A thrown procedural callback leaves the active pass on the old
    // list. Retire it exactly once and keep any submitted replacement.
    Reset();
    submit(category,second,b);
    pass.visit=[&]{submit(other,fresh,d);throw 23;};
    bool caught=false;
    try {owner.Render();}catch(int code){caught=code==23;}
    pass.visit=nullptr;
    CHECK(caught&&!owner.pendingSkins&&owner.Anything_To_Render()&&pass.refs==2);
    CHECK(rendered==std::vector<int>{2}&&other.Pending()==std::vector<int>{3});
    owner.Render();
    CHECK(rendered==(std::vector<int>{2,3}));
    empty();
    // Teardown refuses new admissions, even from a final release.
    Reset();
    submit(category,second,b);
    std::function<void()> requeue=[&]{submit(other,fresh,d);owner.Render();};
    second.releaseData=&requeue;
    second.onRelease=[](void *arg){(*static_cast<std::function<void()>*>(arg))();};
    owner.Reset();
    CHECK(rendered.empty()&&!second.onRelease);
    empty();
    Reset();
    submit(category,second,b);
    pass.visit=[&]{submit(other,fresh,d);};
    owner.Render();
    CHECK(owner.deferredSkins&&owner.Anything_To_Render());
    owner.Reset();
    CHECK(!owner.deferredSkins);
    empty();
}
#endif

#if defined(RTS_HAS_MESH_PROFILE) && !defined(LEGACY_MESH_TASK_FIXTURE)
#if !defined(RTS_DEBUG) && !defined(WWDEBUG)
static void TreadWorldBoundaries(const char *mode){
    using namespace rts::render;
    namespace mp=rts::mesh_profile;
    const auto is=[&](const char *value){return std::strcmp(mode,value)==0;};
    CHECK(!_putenv_s("RTS_TREAD_WORLD",is("default")?"":is("invalid")?"10":is("disabled")?"0":"1"));
    CHECK(!_putenv_s("RTS_MESH_VISIT",is("no_visit")?"0":"1"));
    CHECK(!_putenv_s("RTS_ZH_OPTIMIZATIONS",is("optout")?"0":"1"));
    CHECK(!_putenv_s("RTS_MESH_TASK_PAGE",is("linked")?"0":"1"));
    if(!is("other"))rts::performance::SelectZeroHourDefaults();
    const bool enabled=is("enabled")||is("linked");
    enum Scenario { Decline, LightOnly, Publish, Moving, NoLights, Alpha, ClearTail,
        Dirty, Nested, Detached, Custom, Aligned, Oriented, Sorted, Scaled, Snapshot, Forced,
        MultiPass, ChangedAtFlush, FailedFlush };
    static long long tick=0;
    for(int test=Decline;test<=FailedFlush;++test){
        Reset(test==FailedFlush?2:0);
        lightCalls=worldCalls=laneCalls=0;
        laneIdentity=false;
        laneMode=test==Decline?0:test==LightOnly?1:2;
        DX8RigidFVFCategoryContainer c;
        DX8TextureCategoryClass cat(c);
        DX8PolygonRendererClass polygon(150),tailPolygon(151);
        MeshClass mesh(150),tail(151),parent(152),root(153);
        LightEnvironmentClass light;
        RenderObjClass::Material_Override material;
        mesh.user=&material;
        mesh.lighting=test==NoLights?nullptr:&light;
        mesh.parent=test==Detached?nullptr:&parent;
        mesh.identityTransform=test!=Moving;
        if(test==Alpha)mesh.alpha=0.5f;
        if(test==Dirty)parent.dirty=true;
        if(test==Nested)parent.parent=&root;
        if(test==Custom)mesh.plain=false;
        if(test==Aligned)mesh.model.flags=MeshModelClass::ALIGNED;
        if(test==Oriented)mesh.model.flags=MeshModelClass::ORIENTED;
        if(test==Sorted)mesh.model.flags=MeshGeometryClass::SORT;
        if(test==Scaled)mesh.scale=0.5f;
        if(test==MultiPass)mesh.model.passes=2;
        WW3D::snapshot=test==Snapshot;
        cat.m_gForceMultiply=test==Forced;
        if(test==ChangedAtFlush)onFlush=[&]{if(flushCalls==2)parent.dirty=true;};
        if(test==ClearTail)Queue(cat,tail,tailPolygon);
        unsigned materialCalls=0;
        onMaterial=[&]{if(++materialCalls==2&&test==ClearTail)cat.Clear_Render_List();};
        Queue(cat,mesh,polygon);
        mp::Row row;
        row.Start([]{return ++tick;},1,2);
        {mp::Scope rigid(mp::Rigid);c.Render();}
        row.Stop();
        onMaterial=onFlush=nullptr;
        cat.m_gForceMultiply=WW3D::snapshot=false;
        const bool attempt=enabled&&test<=ClearTail;
        const bool success=attempt&&laneMode==2;
        const bool failed=test==FailedFlush;
        CHECK(laneCalls==unsigned(attempt)&&laneIdentity==(attempt&&test!=Moving));
        CHECK(lightCalls==unsigned(!failed&&test!=NoLights)&&worldCalls==unsigned(!failed&&!success));
        CHECK(!polygon.rigidCalled&&!activeRuns&&stickyFailure==failed);
        CHECK(test!=ChangedAtFlush||parent.dirty);
        CHECK(mesh.refs==1&&tail.refs==1&&retains==releases&&cat.Pending().empty());
        CHECK(failed?rendered.empty():rendered==std::vector<int>{150});
        CHECK(row.calls[mp::OrdinaryWorld]==unsigned(!failed));
        CHECK(row.treadAttempts==unsigned(attempt)&&row.treadPublished==unsigned(success));
        CHECK(row.treadLightsOnly==unsigned(attempt&&test==LightOnly));
        const unsigned overrides=!failed&&test!=Sorted;
        CHECK(row.calls[mp::MaterialOverride]==overrides&&row.calls[mp::OverrideDraw]==overrides);
        CHECK(row.ticks[mp::MaterialOverride]==2*overrides&&row.ticks[mp::OverrideDraw]==overrides);
        CHECK(row.alphaOverrides==unsigned(test==Alpha)&&!row.mappedOverrides);
        long long sum=0;
        for(auto elapsed:row.ticks)sum+=elapsed;
        CHECK(row.valid&&sum==row.last-row.begin);
    }
}
#endif
static void MeshProfileChecks(){
    namespace ms=rts::mesh_schedule;
    using History=ms::History<1,4>;
    History a{},b{};
    ms::Row counters{};
    ms::Context key{2,8,1,1,1};
    auto parts=[](unsigned i){return History::Part{1u+i,3};};
    CHECK(!a.Observe(nullptr,counters,key,2,parts));
    CHECK(b.Observe(&a,counters,key,2,parts));
    CHECK(!b.Observe(&a,counters,key,1,parts)&&counters.differentSize==1);
    ++key.stencil;
    CHECK(!b.Observe(&a,counters,key,1,parts)&&counters.collisions==2&&counters.cold==2);
    CHECK(!b.Observe(&a,counters,key,1,parts)&&counters.unavailable==1);
    b.Reset();
    CHECK(!b.Observe(&a,counters,key,1,[](unsigned){return History::Part{0,3};}));
    CHECK(!b.used&&counters.unavailable==2);
    --key.stencil;
    CHECK(!b.Observe(&a,counters,key,2,[&](unsigned i){return parts(1-i);}));
    CHECK(counters.differentRows==1);
    auto probe=std::make_unique<ms::Probe>();
    static long long now=0;
    probe->clock=[] {return ++now;};
    ms::Row nested{},after{};
    probe->Begin(nested,1,false);
    {
        ms::Flush scope(probe.get(),2,8,false);
        ms::Category outer,inner;
        outer.finished=true;
        CHECK(!inner.probe&&!nested.valid);
    }
    probe->Finish();
    probe->Begin(after,1,true);
    CHECK(!probe->previous&&!ms::Probe::active&&after.valid);
    probe->clock=[] {return now-=2;};
    probe->Finish();
    CHECK(!after.valid);

    namespace mp=rts::mesh_profile;
    static long long tick=0;
    mp::Row row;
    row.Start([]{return ++tick;},42,17);
    {
        mp::Scope rigid(mp::Rigid);
        EntryFailureAndRecovery(); // Real category setup on a failed and successful entry.
        mp::Scope run(mp::Continuation);
        { mp::Scope emit(mp::Emission); }
    }
    {
        mp::Scope skin(mp::Skin);
        mp::Scope pack(mp::Packing);
        pack.Finish();
        { mp::Scope commit(mp::Commit); }
        mp::Scope categories(mp::Categories);
        mp::Scope ignored(mp::Setup); // Shared category implementation in the skin pass.
        mp::Scope world(mp::OrdinaryWorld);
        mp::Scope overrides(mp::MaterialOverride);
        mp::Scope draw(mp::OverrideDraw);
    }
    row.Stop();
    long long sum=0;
    for(auto elapsed:row.ticks) sum+=elapsed;
    CHECK(!mp::active&&row.valid&&sum==row.last-row.begin&&row.ordinal==42&&row.frame==17);
    CHECK(row.calls[mp::Setup]==2&&row.ticks[mp::Setup]==2&&row.ticks[mp::Continuation]==2);
    CHECK(row.ticks[mp::Emission]==1&&row.ticks[mp::Packing]==1&&row.ticks[mp::Commit]==1);
    CHECK(row.ticks[mp::Categories]==1&&allocations==frees);
    { mp::Scope disarmed(mp::Emission); }
    CHECK(tick==row.last);
    row.Start([]{return --tick;},43,17);
    row.Stop();
    CHECK(!row.valid&&!mp::active);
    unsigned seed=1, seen=0;
    for(unsigned i=0;i<4096;++i) if(mp::Sample(seed)) seen|=1u<<(i%8);
    CHECK(seen==255); // Repeated groups cannot alias one fixed player.
}
#endif

int main(int argc,char **argv){
    if(argc==3&&std::strcmp(argv[1],"--tread-world")==0){
#if defined(RTS_HAS_MESH_PROFILE) && !defined(LEGACY_MESH_TASK_FIXTURE) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
        TreadWorldBoundaries(argv[2]);
        return failures?1:0;
#else
        return 77;
#endif
    }
    if(argc==2&&std::strcmp(argv[1],"--mesh-profile")==0){
#if defined(RTS_HAS_MESH_PROFILE) && !defined(LEGACY_MESH_TASK_FIXTURE)
        MeshProfileChecks();
        return failures?1:0;
#else
        return 77;
#endif
    }
    if(argc==3&&std::strcmp(argv[1],"--rigid-walk")==0){
#if defined(MESH_SKIN_CONTAINER_FIXTURE) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
        RigidWalkBoundaries(argv[2]);
        CHECK(rts::render::RigidWalk::PacketEnabled()==(rts::render::RigidWalk::Enabled()&&
            rts::performance::IsOne(std::getenv("RTS_RIGID_PACKET"))));
        CHECK(allocations==frees);
        return failures?1:0;
#else
        return 77;
#endif
    }
    if(argc==3&&std::strcmp(argv[1],"--mesh-defaults")==0){
#if defined(MESH_SKIN_CONTAINER_FIXTURE) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
        MeshDefaults(argv[2]);
        return failures?1:0;
#else
        return 77;
#endif
    }
    if(argc==2&&std::strcmp(argv[1],"--skin-submit")==0){
#if defined(MESH_SKIN_CONTAINER_FIXTURE) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
        SkinSubmitBoundaries();
        CHECK(allocations==frees);
        return failures?1:0;
#else
        return 77;
#endif
    }
    if(argc==2&&std::strcmp(argv[1],"--skin-container")==0){
#if defined(MESH_SKIN_CONTAINER_FIXTURE) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
        SkinContainerLifetime();
        CHECK(allocations==frees);
        return failures?1:0;
#else
        return 77;
#endif
    }
    if(argc==2&&std::strcmp(argv[1],"--category-plan")==0){
#if defined(RTS_HAS_MESH_TASK_PAGE) && !defined(LEGACY_MESH_TASK_FIXTURE) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
        CategoryPlanBoundaries();
        CHECK(allocations==frees);
        return failures?1:0;
#else
        return 77;
#endif
    }
    if(argc==2&&std::strcmp(argv[1],"--task-page")==0){
#if defined(RTS_HAS_MESH_TASK_PAGE) && !defined(LEGACY_MESH_TASK_FIXTURE) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
        TaskPageBoundaries();
        return failures?1:0;
#else
        return 77;
#endif
    }
    if(argc==3&&std::strcmp(argv[1],"--rigid-run-writer")==0){
#if defined(RTS_HAS_MESH_TASK_PAGE) && !defined(LEGACY_MESH_TASK_FIXTURE) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
        RigidRunWriterBoundaries(argv[2]);
        return failures?1:0;
#else
        return 77;
#endif
    }
    if(argc==2&&std::strcmp(argv[1],"--category-stream")==0){
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && !defined(LEGACY_MESH_TASK_FIXTURE) && !defined(RTS_DEBUG) && !defined(WWDEBUG)
        CategoryStreamBoundaries();
        return failures?1:0;
#else
        return 77;
#endif
    }
    if(argc==2&&std::strcmp(argv[1],"--mesh-visit")==0){
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC) && !defined(LEGACY_MESH_TASK_FIXTURE)
        SkinVisitBoundaries();
        return failures?1:0;
#else
        return 77;
#endif
    }
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
    PlayerVisitHints();
#endif
    EntryFailureAndRecovery();MidFailureCancelsOverflowPrefix();FinalFailureCancelsOverflowAndOtherCategory();
    HealthyOverflowPreservesOrder();HealthyAllOverflowAndEmpty();
#if defined(_WIN64) && !defined(LEGACY_MESH_TASK_FIXTURE)
#ifdef MESH_TASK_STREAM_FIXTURE
    const bool stream=argc==2&&std::strcmp(argv[1],"--stream")==0;
    CHECK(DX8TextureCategoryClass::Rigid_Task_Limit()==(stream?512u:32u));
    ReuseBoundedAndCleared(stream?512:32);
    InterleavedRigidStream(stream);
#else
    ReuseBoundedAndCleared(32);
#endif
    ReentrantReleaseSeesDetachedTask();
    RecursiveClearKeepsReleaseOrder();
    MaterialReplacesHeadOnce();
    BoundedRequeue();
    for(bool recycle:{false,true})ReleasePrependsBeforeTail(recycle);
    for(bool clear:{false,true}){
        OverflowGetterChangesList(clear);
        for(bool overflow:{false,true})WorldChangesPendingList(clear,overflow);
    }
    for(bool recycle:{false,true}) for(bool overflow:{false,true}) for(bool replace:{false,true})
        ReleaseReplacesPendingList(recycle,overflow,replace);
#if defined(_M_X64) || defined(__x86_64__)
    const char *templates=std::getenv("RTS_MESH_TEMPLATES");
    CHECK(rts::render::MeshTemplatesEnabled()==(templates&&std::strcmp(templates,"1")==0));
    TemplateSubmissionParity();
#if !defined(_M_ARM64EC)
    const char *streamSetting=std::getenv("RTS_MESH_STREAM");
    const bool meshStream=streamSetting&&std::strcmp(streamSetting,"1")==0;
    CHECK(rts::render::MeshStreamEnabled()==meshStream);
    SkinTemplateAndLifetime(meshStream);
    if(meshStream)ReentrantReleaseSeesDetachedTask(true);
#endif
    CustomMeshKeepsVirtualUserData();
    WorldCallbackChangesLeafOverride();
    MeshLaneBoundaries();
    RigidLaneLifetime();
    PrefetchDoesNotFreezeQueueOrEligibility();
#endif
#endif
    CHECK(allocations==frees);
    if(failures){std::fprintf(stderr,"FAIL mesh task lifetime: %u checks\n",failures);return 1;}
    std::puts("PASS actual category failure cleanup, mesh refs, stale visibility recovery, and healthy overflow order");return 0;
}
