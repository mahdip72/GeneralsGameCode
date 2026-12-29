/*
** Command & Conquer Generals Zero Hour(tm)
** Copyright 2026 TheSuperHackers
** SPDX-License-Identifier: GPL-3.0-or-later
*/
#pragma once

#include "../../Libraries/Source/WWVegas/WW3D2/NativeSkinLinks.h"

#define RTS_HAS_SKIN_STREAM 1
#if (defined(_CPPRTTI) || defined(__cpp_rtti)) && !defined(_M_ARM64EC)
#define RTS_SKIN_AHEAD_IMPL
struct Animatable3DObjClass:MeshClass {
    using MeshClass::MeshClass;
    const HTreeClass *Get_HTree()const{return tree;}
};
struct HLodClass:Animatable3DObjClass {using Animatable3DObjClass::Animatable3DObjClass;};
#endif
// Only the interfaces below are doubles. Render, submission, procedural
// dispatch and queue retirement are extracted from the shipping source.
#define DX8_RECORD_SKIN_RENDER(a,b) do {} while(0)
#define DEBUG_CRASH(message) CHECK(false)
#define REF_PTR_RELEASE(ptr) do {CHECK(!(ptr));} while(0)
struct VertexBufferClass {};
struct VertexFormatXYZNDUV2 {
    float x,y,z,nx,ny,nz;
    unsigned diffuse;
    float u1,v1,u2,v2;
};
struct DeformationBuffer {
    std::vector<Vector3> values;
    int Length()const{return static_cast<int>(values.size());}
    void Resize(int n){values.resize(n);}
    Vector3 &operator[](int i){return values[i];}
};
static DeformationBuffer _TempVertexBuffer,_TempNormalBuffer;
enum {BUFFER_TYPE_DYNAMIC_SORTING,BUFFER_TYPE_DYNAMIC_DX8,dynamic_fvf_type};
enum class SkinFault {None,Allocation,Lock,Array,Commit,Bind};
static SkinFault skinFault=SkinFault::None;
static int skinPage=0,faultPage=1;
static std::function<void()> onBind;
static bool Fault(SkinFault fault){return skinFault==fault&&skinPage==faultPage;}
struct DynamicVBAccessClass {
    std::vector<VertexFormatXYZNDUV2> entries;
    DynamicVBAccessClass(int,int,unsigned count):entries(count){}
    bool Is_Valid()const{return skinFault!=SkinFault::Allocation;}
    unsigned Get_Vertex_Buffer_Offset()const{return 0;}
    unsigned Get_Vertex_Count()const{return static_cast<unsigned>(entries.size());}
    unsigned Get_Vertex_Stride()const{return sizeof(VertexFormatXYZNDUV2);}
    struct WriteLockClass {
        DynamicVBAccessClass *owner;
        WriteLockClass(DynamicVBAccessClass *vb,bool):owner(vb){++skinPage;}
        VertexFormatXYZNDUV2 *Get_Formatted_Vertex_Array(){return Fault(SkinFault::Array)?nullptr:owner->entries.data();}
        bool Is_Locked()const{return !Fault(SkinFault::Lock);}
        VertexFormatXYZNDUV2 *Try_Begin_Skin_Page(){return nullptr;}
        bool Commit(){return !Fault(SkinFault::Commit);}
    };
};
namespace rts::frame_timing {
    enum Phase {RendererSkinRender,RendererSkinDeformation,RendererSkinPacking,
        RendererSkinCommit,RendererSkinDrawCategories};
    struct Scope {explicit Scope(Phase){}};
}
namespace rts::render {
    inline void SetGameVertexBuffer(const VertexBufferClass *){}
    inline bool SetGameVertexBuffer(const DynamicVBAccessClass &){
        if(onBind)onBind();
        return !Fault(SkinFault::Bind);
    }
    struct SkinDiscardTail {
        SkinDiscardTail(VertexFormatXYZNDUV2 *,unsigned,unsigned&){}
        void Finish(){}
    };
    struct SkinInputs {
        const Vector3 *Positions,*Normals;
        const unsigned short *Links;
        const Vector2 *UV0,*UV1;
        const unsigned *Diffuse;
    };
    struct NativeSkinBatch {
        NativeSkinBatch(bool,VertexFormatXYZNDUV2 *,unsigned){}
        void Finish(){}
        template<class... Args> bool Queue(Args&&...){return false;}
    };
    // Exercise the actual lookahead call in Render, with async work disabled.
    struct NativeSkinAhead {
        static NativeSkinAhead *Current(){return nullptr;}
        template<class... Args> void Gather(Args&&...){}
        template<class... Args> bool Copy(Args&&...){return false;}
    };
    struct NativeSkinStream {
        static NativeSkinStream *Current(){static NativeSkinStream stream;return &stream;}
        unsigned calls=0,checkedCalls=0;
        bool window=false;
        unsigned hints=0;
        unsigned long long observedPose=0;
        bool HasWindow()const{return window;}
        template<class Hierarchy> void WarmFollowing(MeshClass *current,MeshClass *tail){
            hints+=WarmNextSkin<Hierarchy>(current,tail,[](const Matrix3D &){});
        }
        void BeginPage(){}
        template<class Decision> void Observe(Decision){}
        bool TryPackLive(const HTreeClass &tree,const SkinInputs &src,int count,VertexFormatXYZNDUV2 *,
                         const unsigned short *checked){
            ++calls;
            observedPose=tree.Skin_Pose_Id();
            if(checked)++checkedCalls;
            CHECK((!checked||checked==src.Links)&&ValidSkinLinks(src.Links,count,tree.Num_Pivots()));
            return false; // retain scalar fallback coverage
        }
    };
    template<int=0> struct NativeSkinReuse {
        enum Decision {Bypass,Restored,Capture};
        template<class... Args> Decision Probe(Args&&...){return Bypass;}
        template<class... Args> void Store(Args&&...){}
    };
    template<class... Args> bool TryPackSerialSkin(Args&&...){return false;}
}
static rts::render::NativeSkinReuse<> skinReuse;
struct DeferredSkinBatch;
struct DX8SkinFVFCategoryContainer:DX8FVFCategoryContainer {
    ~DX8SkinFVFCategoryContainer();
    void Reset();
    unsigned used_indices=0;
    DeferredSkinBatch *deferredSkins=nullptr;
    bool Registered_Skin(MeshModelClass *,const void *,const void *)const;
    static const unsigned short *Skin_Links(MeshModelClass *);
    bool sorting=false;
    unsigned VisibleVertexCount=0;
    MeshClass *VisibleSkinHead=nullptr,*VisibleSkinTail=nullptr;
    void Release_Skins_Until(MeshClass *);
    void Finish_Skin_Submission();
    void Cancel_Skin_Submission();
    void clearVisibleSkinList();
    void Add_Visible_Skin(MeshClass *);
    void Render();
};
