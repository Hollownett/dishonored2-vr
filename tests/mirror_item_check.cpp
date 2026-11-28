#include "mirror_item.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
using namespace d2vr;
using body::Xf;
constexpr double kPlane=.05;   // sagittal plane y = kPlane
static Vec3 S(Vec3 v){return {v.x,-v.y,v.z};}
static Vec3 mp(Vec3 p){return {p.x,2*kPlane-p.y,p.z};}
static Xf lq(Vec3 axis,double a,Vec3 p){return {body::axis_angle(axis,a),p};}
// names, parents, world binds -> a finished skeleton (local = parent^-1 * world)
static body::Skeleton make(const char* side,const std::vector<Xf>& w){
    static const char* names[]={"_shoulder","_elbow","_wrist","_hand","_armhelper2_jnt"};
    static const int parent[]={-1,0,1,2,1};
    body::Skeleton s;
    for(int i=0;i<5;++i){
        s.names.push_back(std::string(side)+names[i]);s.parent.push_back(parent[i]);
        s.local.push_back(parent[i]<0?w[i]:body::mul(body::inverse(w[parent[i]]),w[i]));
    }
    s.finish();return s;
}
static std::vector<Xf> left_world(){
    return {lq({0,0,1},.3,{0,.3,1.4}),lq({1,2,3},.5,{.1,.45,1.2}),lq({0,1,0},-.4,{.3,.4,1.1}),
            lq({1,0,1},.9,{.45,.35,1.15}),lq({.3,-1,.2},1.1,{.25,.5,1.25})};   // helper: arbitrary orientation
}
// right = exact mirror; the frame (Sx,-Sy,Sz), then `twist` radians about its own bone axis x
static std::vector<Xf> right_world(const std::vector<Xf>& L,double twist,int perturb=-1){
    std::vector<Xf> R;
    for(size_t i=0;i<L.size();++i){
        const auto& q=L[i].q;
        auto rq=body::from_axes(S(rotated(q,{1,0,0})),S(rotated(q,{0,1,0}))*-1.,S(rotated(q,{0,0,1})));
        if(i==4) rq=body::mul(rq,body::axis_angle({1,0,0},twist));
        Vec3 p=mp(L[i].p);if((int)i==perturb) p.y+=.02;
        R.push_back({rq,p});
    }
    return R;
}
static bool near(Vec3 a,Vec3 b,double e){return length(a-b)<e;}
static void expect_mirror(double twist,const Xf& tag){
    const auto L=left_world();const auto R=right_world(L,twist);
    const auto ls=make("left",L),rs=make("right",R);
    const auto m=fullbody::mirror_item(ls,rs,"left_armhelper2_jnt","right_armhelper2_jnt",tag);
    assert(m && m->pairs==5 && m->residual_mm<1e-3);
    const Xf lw=body::mul(ls.bind[4],tag),rw=body::mul(rs.bind[4],m->tag);
    assert(near(rw.p,mp(lw.p),1e-6));
    assert(near(rotated(rw.q,{1,0,0}),S(rotated(lw.q,{1,0,0})),1e-6));         // barrel
    assert(near(rotated(rw.q,{0,0,1}),S(rotated(lw.q,{0,0,1})),1e-6));         // up
    assert(near(rotated(rw.q,{0,1,0}),S(rotated(lw.q,{0,1,0}))*-1.,1e-6));     // lateral flips
}
int main(){
    const Xf id{},tag=lq({1,1,0},.6,{.05,-.02,.1});
    expect_mirror(0,id);expect_mirror(0,tag);        // (a) pure sign flip
    expect_mirror(1.1,id);expect_mirror(-2.2,tag);   // (b) extra twist about the bone axis
    { // a perturbed joint is a worse mirror
        const auto L=left_world();
        const auto m=fullbody::mirror_item(make("left",L),make("right",right_world(L,0,2)),"left_armhelper2_jnt","right_armhelper2_jnt",id);
        assert(m && m->residual_mm>3);
    }
    { // fewer than 4 pairs, or a missing joint: nothing
        const auto L=left_world();const auto ls=make("left",L),rs=make("right",right_world(L,0));
        assert(!fullbody::mirror_item(ls,rs,"left_nope","right_armhelper2_jnt",id));
        body::Skeleton tiny;tiny.names={"left_a"};tiny.parent={-1};tiny.local={Xf{}};tiny.finish();
        assert(!fullbody::mirror_item(tiny,tiny,"left_a","left_a",id));
    }
    std::puts("mirror_item_check ok");
}
