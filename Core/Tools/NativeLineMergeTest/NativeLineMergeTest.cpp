#include "Utility/CppMacros.h"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include "WWMath/vector3.h"
#include "WWMath/Vector3i.h"
#include "WWMath/vector4.h"
#include "WW3D2/NativeStreakGeometry.h"
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
#include <memory>
#include "WWMath/matrix3d.h"
#include "WW3D2/NativeStreakAhead.h"
#endif

// Minimal CPU fixture for the names consumed by the extracted production blocks.
struct Intersection {
    unsigned PointCount;
    Vector3 Point;
    float TexV;
    Vector4 RGBA;
    Vector3 Direction;
    bool Parallel;
};
struct Segment { Vector3 EdgePlane[1]; };
struct MergeResult {
    unsigned count;
    Vector3 point;
    float texV;
    Vector4 rgba;
    Vector3 direction;
    bool parallel;
};
struct StreakPoint {
    Vector3 start,planes[2],directions[2];
    bool fold[2],parallel[2];
};
struct StreakVertex { float x,y,z,u1,v1; };
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
// The extracted plane block uses the same opt-in and subdivision guards.
static rts::streak::PlaneCoverage *planeCoverage;
static unsigned SubdivisionLevel;
static bool shortLanes;
#endif
#include "segline.inc"
#include "streak.inc"
using Producer=MergeResult(*)(const Intersection&,const Intersection&,const Segment&,const Segment&,const Segment&,const Vector3&);

static void Require(bool value,const char* message) {
    if(!value) throw std::runtime_error(message);
}
static void Near(float actual,float expected,const char* message) {
    Require(std::isfinite(actual) && std::fabs(actual-expected)<0.00002f,message);
}
static void Near3(const Vector3& actual,const Vector3& expected,const char* message) {
    for(int i=0;i<3;++i) Near(actual[i],expected[i],message);
}
static Vector3 Poison() {
    const std::uint32_t bits=0xffffffffu;
    float component;
    std::memcpy(&component,&bits,sizeof(component));
    return Vector3(component,component,component);
}
static void CheckProducer(Producer merge,bool hasRGBA) {
    const Segment previous{{Vector3(0,0,1)}};
    const Segment skipped{{Vector3(1,0,0)}};
    const Segment following{{Vector3(0,0,1)}};
    Intersection a{1,Vector3(2,4,6),0.2f,Vector4(0.1f,0.2f,0.3f,0.4f),Vector3(3,4,2),true};
    Intersection b{3,Vector3(10,12,14),0.8f,Vector4(0.9f,0.6f,0.7f,0.8f),Vector3(1,0,0),true};
    for(unsigned nextCount : {3u,1u}) {
        b.PointCount=nextCount;
        const auto result=merge(a,b,previous,skipped,following,Poison());
        Require(result.count==1+nextCount,"merged count");
        const Vector3 expected=nextCount==3 ? Vector3(8,10,12) : Vector3(6,8,10);
        Near3(result.point,expected,"weighted point");
        Near(result.texV,nextCount==3 ? 0.65f : 0.5f,"weighted texture V");
        if(hasRGBA) {
            const Vector4 expectedRGBA=nextCount==3 ? Vector4(0.7f,0.5f,0.6f,0.7f) : Vector4(0.5f,0.4f,0.5f,0.6f);
            for(int i=0;i<4;++i) Near(result.rgba[i],expectedRGBA[i],"weighted RGBA");
        }
    }
    a.PointCount=3;
    b.PointCount=1;
    const auto reversed=merge(a,b,previous,skipped,following,Poison());
    Require(reversed.count==4,"reversed merged count");
    Near3(reversed.point,Vector3(4,6,8),"reversed weighted point");
    Near(reversed.texV,0.35f,"reversed weighted texture V");
    if(hasRGBA) {
        const Vector4 expectedRGBA(0.3f,0.3f,0.4f,0.5f);
        for(int i=0;i<4;++i) Near(reversed.rgba[i],expectedRGBA[i],"reversed weighted RGBA");
    }
    a.PointCount=1;
    // Aligned and opposed outer planes select the same stable average normal.
    // Both seed patterns must be overwritten before projection/normalization.
    for(float sign : {1.0f,-1.0f}) {
        const Segment outer{{Vector3(0,0,sign)}};
        for(const Vector3 seed : {Poison(),Vector3(-9,17,23)}) {
            const auto result=merge(a,b,previous,skipped,outer,seed);
            Require(result.parallel,"parallel branch");
            Near3(result.direction,Vector3(0.6f,0.8f,0),"projection direction");
            Near(Vector3::Dot_Product(previous.EdgePlane[0],result.direction),0,"tangent projection");
            Near(result.direction.Length2(),1,"normalized projection");
            a.Direction=Vector3(0,0,2);
            const auto zero=merge(a,b,previous,skipped,outer,seed);
            Near3(zero.direction,Vector3(0,0,0),"zero projection stays finite zero");
            a.Direction=Vector3(3,4,2);
        }
    }
    // Dot 0.95 falls within the production near-parallel branch (threshold 0.9).
    // A substituted 0.999 threshold would instead select the cross-product path.
    const Segment nearParallel{{Vector3(std::sqrt(1.0f-0.95f*0.95f),0,0.95f)}};
    const auto nearResult=merge(a,b,previous,skipped,nearParallel,Poison());
    Require(nearResult.parallel,"production near-parallel threshold");
    Near(nearResult.direction.Length2(),1,"near-parallel normalized projection");
    Near(Vector3::Dot_Product(previous.EdgePlane[0]+nearParallel.EdgePlane[0],nearResult.direction),0,"near-parallel tangent projection");
    // Retain the neighboring current-nonparallel and outer-nonparallel branches.
    a.Parallel=false;
    const auto crossed=merge(a,b,previous,skipped,following,Poison());
    Near3(crossed.direction,Vector3(0,-1,0),"skipped-plane cross product");
    const Segment perpendicular{{Vector3(1,0,0)}};
    const auto nonparallel=merge(a,b,previous,skipped,perpendicular,Poison());
    Require(!nonparallel.parallel,"outer nonparallel branch");
    Near3(nonparallel.direction,Vector3(0,1,0),"outer-plane cross product orientation");
}

// Scalar reference for the original per-edge order. Compare every component,
// including signed zero, before the merge pass can hide a small deviation.
static void Exact3(const Vector3& actual,const Vector3& expected,const char* message) {
    for(int i=0;i<3;++i) Require(!std::memcmp(&actual[i],&expected[i],sizeof(float)),message);
}
static Vector3 ScalarEdge(const Vector3& a,const Vector3& b,const Vector3& point,bool& parallel) {
    const float dot=Vector3::Dot_Product(a,b);
    Vector3 result;
    if(std::fabs(dot)<0.9f) {
        Vector3::Cross_Product(a,b,&result);
        result.Normalize();
        if(Vector3::Dot_Product(result,point)<0.0f) result=-result;
        parallel=false;
    } else {
        Vector3 plane=dot>0.0f ? a+b : a-b;
        plane.Normalize();
        result=point-plane*Vector3::Dot_Product(plane,point);
        result.Normalize();
        parallel=true;
    }
    return result;
}
static void CheckStreak(const Vector3* source,unsigned count) {
    Vector3 points[129],scratch[129],planes[130][2];
    float widths[129],texture[129];
    unsigned personalities[129];
    StreakPoint actual[130];
    for(unsigned i=0;i<count;++i) {
        scratch[i]=points[i]=source[i];
        widths[i]=float(i%11)*0.375f;
        texture[i]=float(i)*0.25f;
        personalities[i]=i;
    }
    BuildStreak(scratch,count,widths,texture,personalities,actual);
    bool swapped=false;
    for(unsigned i=1;i<count;++i) {
        const Vector3& curr=points[i-1];
        Vector3& next=points[i];
        if(Equal_Within_Epsilon(curr,next,0.0001f)) next.X+=0.001f;
        Exact3(scratch[i],next,"coincident point adjustment");
        Vector3 dir=next-curr;
        dir.Normalize();
        const Vector3 nearest=curr+dir*-Vector3::Dot_Product(dir,curr);
        Vector3 offset,upper,lower;
        Vector3::Cross_Product(dir,nearest,&offset);
        offset.Normalize();
        Vector3::Cross_Product(curr+offset*widths[i],dir,&upper);
        upper.Normalize();
        Vector3::Cross_Product(dir,curr+offset*-widths[i],&lower);
        lower.Normalize();
        if(i>1) {
            Vector3 prevPlane,currPlane;
            Vector3::Cross_Product(points[i-2],curr,&prevPlane);
            prevPlane.Normalize();
            Vector3::Cross_Product(curr,next,&currPlane);
            currPlane.Normalize();
            const bool fold=Vector3::Dot_Product(prevPlane,currPlane)<0.0f;
            Require(actual[i].fold[0]==fold && actual[i].fold[1]==fold,"fold classification");
            if(fold) swapped=!swapped;
        }
        planes[i][0]=swapped ? -lower : upper;
        planes[i][1]=swapped ? -upper : lower;
        for(int e=0;e<2;++e) Exact3(actual[i].planes[e],planes[i][e],"silhouette plane");
    }
    for(unsigned i=1;i<=count;++i) {
        const Vector3& point=points[i-1];
        const unsigned segment=i==count ? count-1 : i;
        Vector3 directions[2];
        for(int e=0;e<2;++e) {
            bool parallel=false;
            if(i==1 || i==count) {
                const Vector3& plane=planes[segment][e];
                directions[e]=point-plane*Vector3::Dot_Product(plane,point);
                directions[e].Normalize();
            } else {
                directions[e]=ScalarEdge(planes[i-1][e],planes[i][e],point,parallel);
            }
            Require(actual[i].parallel[e]==parallel,"edge classification");
            Exact3(actual[i].directions[e],directions[e],"intersection direction");
        }
        Vector3 dir=points[segment]-points[segment-1],start;
        dir.Normalize();
        Vector3::Cross_Product(directions[0],directions[1],&start);
        start.Normalize();
        Exact3(actual[i].start,Vector3::Dot_Product(dir,start)>0.0f ? start : -start,"start plane");
    }
}
static void CheckStreakGeometry() {
    const Vector3 bends[]={{2,3,4},{9,7,1},{9,7,1},{2,3,4},{0,-0.0f,0},{0,0,0},{5,0,0},{7,0,0}};
    CheckStreak(bends,2);
    CheckStreak(bends+1,2);
    CheckStreak(bends,8);
    Vector3 path[129];
    std::uint32_t seed=0x4bb5f0d1u;
    auto component=[&]() {
        seed=1664525u*seed+1013904223u;
        return float(int(seed>>16)-32768)*0.03125f;
    };
    for(unsigned count=2;count<=129;++count) {
        for(unsigned i=0;i<count;++i) path[i]=Vector3{component(),component(),component()};
        CheckStreak(path,count);
    }

    // Force both mixed cases at the exact production threshold. The two
    // lanes can independently take the projection or the cross-product path.
    const Vector3 axis(1,0,0),point(0.1f,-31.0f,12.5f);
    for(float a : {0.8999999f,0.9f,-0.9f,-1.0f}) {
        for(float b : {0.8999999f,0.9f,-0.9f,-1.0f}) {
            const Vector3 upper(a,0.3f,0.2f),lower(b,0.1f,-0.4f);
            Vector3 top,bottom;
            bool tp,bp,expected;
            rts::streak::IntersectEdges(axis,upper,axis,lower,point,0.9f,top,tp,bottom,bp);
            Exact3(top,ScalarEdge(axis,upper,point,expected),"threshold top");
            Require(tp==expected,"top classification");
            Exact3(bottom,ScalarEdge(axis,lower,point,expected),"threshold bottom");
            Require(bp==expected,"bottom classification");
        }
    }
}
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
template<class T>
struct WarmArray {
    int capacity=10, count=1;
    T data[10];
    int Length() const { return capacity; }
    void Delete_All(bool shrink) { Require(!shrink,"unexpected shrink"); count=0; }
    T *Add_Multiple(int n) {
        Require(!count && n<capacity,"unexpected grow");
        count=n;
        return data;
    }
};

static void CheckWarmPoints() {
    WarmArray<Vector3> p;
    WarmArray<Vector4> c;
    WarmArray<float> w;
    Vector3 xyz[9];
    Vector4 rgba[9];
    float sizes[9];
    for(unsigned i=0;i<9;++i) {
        xyz[i].Set(float(i),-0.0f,float(i+5));
        rgba[i].Set(float(i),1,2,3);
        sizes[i]=0.25f*float(i);
    }
    unsigned invalidations=0;
    const auto fill=[&](unsigned n) {
        return rts::streak::FillWarm(p,w,c,n,p.Length(),w.Length(),c.Length(),xyz,sizes,rgba,[&]{ ++invalidations; });
    };
    c.capacity=9;
    Require(!fill(9) && !fill(1) && !fill(513),"accepted cold or malformed arrays");
    Require(!invalidations && p.count==1 && c.count==1 && w.count==1,"partial array replacement");
    c.capacity=10;
    for(int n=9;n>=2;--n) {
        Require(fill(n) && p.count==n && c.count==n && w.count==n,"warm array count");
        Require(!std::memcmp(p.data,xyz,n*sizeof(*xyz)) &&
            !std::memcmp(c.data,rgba,n*sizeof(*rgba)) &&
            !std::memcmp(w.data,sizes,n*sizeof(*sizes)),"warm array bytes");
    }
    Require(invalidations==16,"bounds invalidation count");
}

static void CheckAheadPage() {
    using namespace rts::streak;
    static_assert(sizeof(StreakVertex)==sizeof(VertexFormatXYZUV1));
    auto packet=std::make_unique<AheadPage>();
    ParticleRenderPage live;
    live.initialize(256);
    live.enableStreakIndex(4);
    const float view[16]={1,0,0,5, 0,1,0,-7, 0,0,1,13, 0,0,0,1};
    const unsigned control=_mm_getcsr() & ~_MM_EXCEPT_MASK;
    const auto model=Matrix3D(1,0,0,5, 0,1,0,-7, 0,0,1,13);
    uint64_t phase=17;
    unsigned long long hits=0;
    for (unsigned n=2; n<=129; ++n) {
        live.beginTick();
        Require(live.streakCount()==0,"streak index carried across ticks");
        ParticleRenderPage::Span pending, span;
        Require(live.reserve(5,pending),"prefix reservation");
        live.publish(span,pending,1,2); // hole from an incomplete publication
        live.indexStreak(span);
        Require(!live.streakCount() && live.reserve(n,pending),"invalid span indexed");
        ParticleRenderInput *input=live.write(pending,0);
        Vector3 world[129], xyz[129], scratch[129];
        float widths[129];
        unsigned personalities[129];
        for(unsigned i=0;i<n;++i) {
            world[i]=Vector3(float(i),float(i%3),-21.5f);
            if(i==3 && n%3==0) world[i]=world[2];
            widths[i]=0.75f+float(i%7)*0.125f;
            personalities[i]=(i/3)&1;
            input[i]={world[i].X,world[i].Y,world[i].Z,widths[i],1,1,1,1,0,personalities[i]};
        }
        live.publish(span,pending,n,n);
        live.indexStreak(span);
        Require(live.streakCount()==1 && live.offsetOf(live.read(span,n))==5,"streak index");
        packet->begin(live.epoch(),phase,control);
        packet->packed=(n%2)==0;
        packet->shortLanes=packet->packed && (n%4)==0;
        std::memcpy(packet->camera,view,sizeof(view));
        live.copyStreaks(*packet);
        Require(packet->ranges==1 && !packet->find(5,n),"unbuilt streak accepted");
        input[0].x+=1.f; // must not mutate the submitted copy
        packet->build(0);
        const auto *range=packet->find(5,n);
        Require(range && !packet->find(0,n) && !packet->find(5,n-1),"range admission");
        AheadCandidate candidate{*packet,*range,live,phase,hits};
        model.mulVector3Array(world,xyz,n);
        const auto matches=[&] { return candidate.matches(view,xyz,widths,personalities,n,
            packet->packed,packet->shortLanes); };
        Require(matches(),"matching geometry refused");
        for (unsigned i = 0; i < n; ++i) scratch[i] = xyz[i];
        unsigned nv,nt;
        StreakVertex expected[258];
        VertexFormatXYZUV1 actual[258];
        Vector3i before[256],after[256];
        BuildStreakStrip(scratch,n,widths,personalities,true,1.5f,expected,nv,before,nt);
        candidate.copy(actual,after);
        Require(nv==range->vertices && nt+2==nv &&
            !std::memcmp(actual,expected,nv*sizeof(*actual)) &&
            !std::memcmp(before,after,nt*sizeof(*before)),"ahead geometry differs");
        ++phase; Require(!matches(),"stale phase"); --phase;
        packet->fp^=_MM_FLUSH_ZERO_MASK; Require(!matches(),"different FP mode");
        packet->fp=control;
        packet->camera[1]=-0.0f; Require(!matches(),"different camera"); packet->camera[1]=0;
        xyz[0].X+=1.f; Require(!matches(),"changed point"); xyz[0].X-=1.f;
        widths[1]+=1.f; Require(!matches(),"changed width"); widths[1]-=1.f;
        personalities[1]^=1; Require(!matches(),"changed personality"); personalities[1]^=1;
        Require(matches(),"restored inputs refused");
        // Repeat on the same immutable inputs, this time checking the key
        // before model-view transformation. Include a signed camera zero.
        input[0].x=world[0].X;
        packet->begin(live.epoch(),phase,control,true);
        live.copyStreaks(*packet);
        packet->camera[2]=-0.0f;
        float camera[16];
        std::memcpy(camera,packet->camera,sizeof(camera));
        packet->build(0);
        Require(packet->find(5,n)==range,"source range admission");
        Matrix3D object(true);
        const auto sourceMatches=[&] {
            return candidate.matches(camera,world,widths,personalities,n,
                packet->packed,packet->shortLanes,&object);
        };
        Vector3 center;
        float radius;
        const auto sphere=[&](float width=0.0f,unsigned sub=0) {
            return candidate.sphere(world,n,width,sub,center,radius);
        };
        Require(!matches() && sourceMatches() && sphere(),"source key or sphere rejected");
        Require(!sphere(-0.0f) && !sphere(1.0f) && !sphere(0.0f,1),"changed line bounds");
        Vector3 low=world[0], high=world[0];
        for(unsigned i=1;i<n;++i) { high.Update_Max(world[i]); low.Update_Min(world[i]); }
        const Vector3 zero(0,0,0);
        high+=zero; low-=zero;
        const Vector3 expectedCenter=(high+low)*0.5f;
        const float expectedRadius=((high-low)*0.5f).Length();
        Require(!std::memcmp(&center,&expectedCenter,sizeof(center)) &&
            !std::memcmp(&radius,&expectedRadius,sizeof(radius)),"object sphere differs");
        const Matrix3D camera3(1,0,-0.0f,5, 0,1,0,-7, 0,0,1,13);
#ifdef ALLOW_TEMPORARIES
        Matrix3D effective=camera3*object;
#else
        Matrix3D effective;
        effective.mul(camera3,object);
#endif
        effective.mulVector3Array(world,scratch,n);
        BuildStreakStrip(scratch,n,widths,personalities,true,1.5f,expected,nv,before,nt);
        candidate.copy(actual,nullptr);
        Require(nv==range->vertices && nt+2==nv &&
            !std::memcmp(actual,expected,nv*sizeof(*actual)) &&
            !std::memcmp(before,packet->faces+2*range->first,nt*sizeof(*before)),
            "source-space vertex or index bytes differ");
        object=Matrix3D(1,-0.0f,0,0, 0,1,0,0, 0,0,1,0);
        Require(!sourceMatches(),"admitted signed-zero object change");
        object.Make_Identity();
        camera[2]=0.0f; Require(!sourceMatches(),"admitted changed camera"); camera[2]=-0.0f;
        world[0].X=-0.0f; Require(!sourceMatches() && !sphere(),"admitted changed source"); world[0].X=0;
        widths[1]+=1.f; Require(!sourceMatches(),"admitted changed size"); widths[1]-=1.f;
        personalities[1]^=1; Require(!sourceMatches(),"admitted changed ID"); personalities[1]^=1;
        ++phase; Require(!sourceMatches() && !sphere(),"stale source phase"); --phase;
        packet->fp^=_MM_FLUSH_ZERO_MASK;
        Require(!sourceMatches() && !sphere(),"stale source FP"); packet->fp=control;
        Require(sourceMatches() && sphere(),"restored source inputs refused");
        live.beginTick(); Require(!sourceMatches() && !sphere(),"old epoch");
    }
    Require(hits==256,"unexpected prepared copies");
}

static void CheckSegmentBlocks() {
    Vector3 a[129],b[129];
    float widths[129];
    unsigned personalities[129];
    StreakVertex expected[258],actual[258];
    Vector3i before[256],after[256];
    rts::streak::PlaneCoverage stats;
    unsigned seed=0x27acb541U;
    auto component=[&] {
        seed=1664525U*seed+1013904223U;
        return float(int(seed>>16)-32768)*0.03125f;
    };
    const auto compare=[&](unsigned n,bool merge) {
        std::memcpy(b,a,n*sizeof(*a));
        unsigned nv,nt,avn,atn;
        planeCoverage=nullptr;
        BuildStreakStrip(a,n,widths,personalities,merge,1.5f,expected,nv,before,nt);
        planeCoverage=&stats;
        BuildStreakStrip(b,n,widths,personalities,merge,1.5f,actual,avn,after,atn);
        planeCoverage=nullptr;
        Require(!std::memcmp(a,b,n*sizeof(*a)),"endpoint nudge");
        Require(avn==nv && atn==nt && !std::memcmp(actual,expected,nv*sizeof(*actual)) &&
            !std::memcmp(before,after,nt*sizeof(*before)),"packed streak geometry differs");
    };
    for(bool merge : {false,true}) {
        for(unsigned n=2;n<=129;++n) {
            for(unsigned i=0;i<n;++i) {
                a[i]=Vector3(component(),component(),component());
                widths[i]=float(i%7)*0.125f;
                personalities[i]=seed;
            }
            if(n>=12 && n%3==0) a[4]=a[3]; // scalar block followed by a new block
            compare(n,merge);
        }
    }
    Require(stats.packed && stats.attempted>stats.packed,"packed and scalar coverage");
    shortLanes=true;
    for(unsigned i=0;i<129;++i) {
        a[i]=Vector3(float(i),float(i%3),-10.0f);
        widths[i]=0.25f+float(i%5)*0.125f;
        personalities[i]=seed;
    }
    const auto shortStart=stats.packed;
    compare(4,false);
    Require(stats.packed==shortStart+3,"three segment tail");
    for(unsigned n=4;n<=128;n+=4) {
        compare(n,true);
        compare(n,false);
    }
    a[2]=a[1];
    const auto coincident=stats.packed;
    compare(4,false);
    Require(stats.packed==coincident,"coincident short tail must stay scalar");
    shortLanes=false;
    const auto attempted=stats.attempted;
    SubdivisionLevel=1;
    compare(9,false);
    SubdivisionLevel=0;
    Require(stats.attempted==attempted,"subdivision fallback");
    const auto packed=stats.packed;
    for(unsigned i=0;i<9;++i) a[i]=Vector3(float(i),0,0);
    compare(9,false);
    Require(stats.packed==packed,"zero plane fallback");
}
static void CheckStreakReuse() {
    using Entry = rts::streak::ShortStreak<StreakVertex,Vector3i>;
    constexpr unsigned limit=Entry::MaxPoints;
    Entry entry;
    Vector3 points[limit];
    float widths[limit];
    unsigned personality[limit];
    for(unsigned i=0;i<limit;++i) {
        points[i]=Vector3(float(i),float(i%3),-10.0f);
        widths[i]=0.25f+float(i%5)*0.125f;
        personality[i]=i;
    }
    points[1]=points[0]; // The builder adjusts this in place.
    StreakVertex expected[2*limit],actual[2*limit];
    Vector3i triangles[2*limit],reused[2*limit];
    unsigned nv,nt;
    auto build=[&](unsigned n,bool merge,StreakVertex *vertices,Vector3i *faces) {
        Vector3 scratch[limit];
        for(unsigned i=0;i<n;++i) scratch[i]=points[i];
        BuildStreakStrip(scratch,n,widths,personality,merge,1.5f,vertices,nv,faces,nt);
        Require(nv<=2*n && nt+2==nv,"strip extent");
    };
    for(bool merge : {false,true}) {
        for(unsigned n=2;n<=limit;++n) {
            const unsigned *uv=n>2 ? personality : nullptr;
            Require(!entry.Probe(points,widths,uv,n,merge,1.5f,0),"stale shape");
            build(n,merge,expected,triangles);
            entry.Store(expected,nv,triangles,nt);
            std::memset(expected,0,sizeof(expected));
            triangles[0]=Vector3i(-1,-1,-1);
            Require(entry.Probe(points,widths,uv,n,merge,1.5f,0),"unchanged shape");
            entry.Copy(actual,reused);
            build(n,merge,expected,triangles);
            Require(entry.vertexCount==nv && !std::memcmp(expected,actual,nv*sizeof(*actual)) &&
                !std::memcmp(triangles,reused,nt*sizeof(*reused)),"cached strip differs");
        }
    }

    // Every change below keeps the same direct-map slot.
    const auto slot=Entry::Slot(points,limit);
    auto miss=[&](bool merge=true,float factor=1.5f,unsigned fp=0) {
        Require(slot==Entry::Slot(points,limit),"expected slot collision");
        Require(!entry.Probe(points,widths,personality,limit,merge,factor,fp),"false geometry hit");
        entry.Store(expected,nv,triangles,nt);
    };
    points[0].Y=-0.0f;
    miss();
    points[limit-1].Z+=1;
    miss();
    widths[limit-1]+=1;
    miss();
    personality[limit-1]^=1;
    miss();
    miss(false);
    miss(false,2.0f);
    miss(false,2.0f,_MM_FLUSH_ZERO_ON);
    entry.Store(expected,nv,triangles,nt+1);
    Require(!entry.vertexCount,"invalid triangle count");
    Require(!entry.Probe(points,widths,personality,limit+1,false,1,0),"oversized streak");
    entry.Store(expected,nv,triangles,nt);
    Require(!entry.vertexCount,"invalid key admitted");
}
#endif
int main() {
    try {
        CheckProducer(Merge_segline,true);
        CheckProducer(Merge_streak,false);
        CheckStreakGeometry();
#if defined(_WIN64) && (defined(_M_X64) || defined(__x86_64__)) && !defined(_M_ARM64EC)
        CheckStreakReuse();
        CheckSegmentBlocks();
        CheckWarmPoints();
        CheckAheadPage();
#endif
        std::cout << "Production SegLine/Streak weighted means and direction branches passed\n";
        return 0;
    } catch(const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
