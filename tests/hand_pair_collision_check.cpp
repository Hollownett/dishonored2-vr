// Lab for src/hand_pair_collision.hpp and the 2026-11-28 hand_weapon_contact.hpp rules (docs/hand-pair-collision.md), on the player's real rig.
// cl /nologo /std:c++17 /utf-8 /EHsc /W4 /WX /O2 /MT /I. /Isrc tests\hand_pair_collision_check.cpp
#include "../src/hand_pair_collision.hpp"
#include "../src/full_body_driver.hpp"
#include "../src/hand_bind.hpp"
#include <cstdio>
#include <cstdlib>
#include <string>
namespace r=d2vr::rig;
using d2vr::Vec3;
namespace {
int failures=0;
void check(bool ok,const char* what) {std::printf("%s %s\n",ok?"PASS":"FAIL",what);if(!ok) ++failures;}
struct Hand {r::HandGeometry geometry{};d2vr::WorldTrackedPose palm{};};
// as tests/finger_ik_check.cpp real_hand: dxgi_probe's refresh_finger_geometry on the shipped arm data
Hand real_hand(bool right) {
    namespace fb=d2vr::fullbody;
    const auto sk=fb::skeleton(right?fb::data::kRightArm:fb::data::kLeftArm);
    const std::string side=right?"right_":"left_";
    r::ArmHierarchy parents{};parents.fill(0);std::array<r::Transform,69> bind{};r::FingerChains chains{};
    for(unsigned j=0;j<69;++j) {bind[j]=fb::to_transform(sk.bind[j]);parents[j]=static_cast<std::int16_t>(sk.parent[j]);}
    const char* digits[5]={"thumb","index","medium","ring","pinky"};
    for(unsigned f=0;f<5;++f) for(unsigned s=0;s<3;++s) chains[f][s]=static_cast<unsigned>(sk.find(side+digits[f]+"_0"+std::to_string(s+(f?2:1))+"_jnt"));
    const auto wrist=static_cast<unsigned>(sk.find(side+"wrist_jnt"));
    std::array<r::Transform,4> knuckles{};for(unsigned i=0;i<4;++i) knuckles[i]=bind[chains[i+1][0]];
    const auto grip=r::hand_bind_grip(bind[wrist],knuckles);
    const r::HandJoints helpers{static_cast<unsigned>(sk.find(side+"helper_underwrist_jnt")),static_cast<unsigned>(sk.find(side+"helper_upperwrist_jnt"))};
    Hand h{};h.geometry=r::hand_geometry(bind,parents,chains,helpers,wrist,grip);
    h.palm={r::position(grip),{r::column(grip,0),r::column(grip,1),r::column(grip,2)}};
    return h;
}
Vec3 world(const d2vr::WorldTrackedPose& p,Vec3 v) {return p.position+p.basis[0]*v.x+p.basis[1]*v.y+p.basis[2]*v.z;}
double seg_point(Vec3 q,Vec3 a,Vec3 b) {const Vec3 ab=b-a;const double t=std::clamp(d2vr::dot(q-a,ab)/std::max(d2vr::dot(ab,ab),1e-12),0.,1.);return d2vr::length(q-(a+ab*t));}
// the least skin clearance of the long fingers' phalanges (12 samples a bone) from the shapes, as finger_turns draws them
double drawn_clearance(const Hand& h,const r::FingerCurls& c,const r::HeldShape* shapes,unsigned n) {
    const auto turn=r::finger_turns(h.geometry,c,{1,1,1,1,1});double least=1e9;
    for(unsigned f=1;f<5;++f) {
        const auto p=r::finger_points(h.geometry.finger[f],{turn[f][0],turn[f][1],turn[f][2]});
        for(unsigned k=0;k<3;++k) for(unsigned i=1;i<=12;++i) {
            const Vec3 q=world(h.palm,p[k]+(p[k+1]-p[k])*(i/12.));
            for(unsigned s=0;s<n;++s) least=std::min(least,r::shape_distance(shapes[s],q)-h.geometry.thickness[f]);
        }
    }
    return least;
}
}
int main() {
    const Hand right=real_hand(true),left=real_hand(false);
    // 1. capsule_shape is the capsule (shape_distance = segment distance - radius)
    {const Vec3 a{.1,.2,.3},b{.1,.3,.35};const auto s=r::capsule_shape(a,b,.01);double worst=0;
     for(const Vec3 q:{Vec3{0,0,0},Vec3{.12,.25,.3},Vec3{.1,.4,.4},Vec3{.1,.2,.3}}) worst=std::max(worst,std::abs(r::shape_distance(s,q)-(seg_point(q,a,b)-.01)));
     check(worst<1e-9,"capsule_shape measures as its capsule");}
    // 2. the palm box: a point 1 cm under the palm skin is in it, one 3 cm out along the palm normal is not
    {const auto box=r::palm_box_shape(left.geometry,left.palm);const Vec3 n=r::palm_normal(left.palm,left.geometry);
     const Vec3 mid=box.frame.position;
     check(r::shape_distance(box,mid)<0 && r::shape_distance(box,mid+n*(box.half.z+.03))>.02,"palm box: inside under the skin, clear 3 cm out");
     check(box.half.x>.02 && box.half.y>.02 && box.half.z>.01,"palm box has the hand's size");}
    // 3. selection: nothing beyond reach, nearest first, room respected
    {std::array<r::HeldShape,8> shapes{};std::array<const char*,8> kinds{};const r::FingerAngles open{};
     auto away=left.palm;away.position=away.position+Vec3{1,0,0};
     check(r::add_other_hand_shapes(left.geometry,away,&open,nullptr,right.palm.position,shapes.data(),kinds.data(),0,8)==0,"a hand 1 m away adds nothing");
     auto close_by=left.palm;close_by.position=right.palm.position+r::palm_normal(right.palm,right.geometry)*.05;
     const unsigned n=r::add_other_hand_shapes(left.geometry,close_by,&open,nullptr,right.palm.position,shapes.data(),kinds.data(),5,8);
     check(n==8 && kinds[5] && std::string(kinds[5])=="hand","fills only the free slots");
     bool sorted=true;for(unsigned i=6;i<n;++i) sorted=sorted && r::shape_distance(shapes[i-1],right.palm.position)<=r::shape_distance(shapes[i],right.palm.position)+.02;
     check(sorted,"nearest parts first");
     const d2vr::HwcCapsule gun{right.palm.position+Vec3{0,0,.02},right.palm.position+Vec3{0,.3,.02},.03};
     const unsigned m=r::add_other_hand_shapes(left.geometry,away,nullptr,&gun,right.palm.position,shapes.data(),kinds.data(),0,8);
     check(m==1 && shapes[0].radius==.03,"the other hand's weapon alone when its hand is far");}
    // 4. a closing fist stops on the other hand's palm laid across it (the clasp), and goes through without it
    {const Vec3 n=r::palm_normal(right.palm,right.geometry);
     auto other=right.palm;const auto box0=r::palm_box_shape(left.geometry,other);
     other.position=other.position+(right.palm.position+n*(box0.half.z+.025)-box0.frame.position);
     std::array<r::HeldShape,8> shapes{};std::array<const char*,8> kinds{};
     const unsigned n_shapes=r::add_other_hand_shapes(left.geometry,other,nullptr,nullptr,right.palm.position,shapes.data(),kinds.data(),0,8);
     r::FingerIkState with{},without{};r::FingerCurls cw{},co{};const std::array<float,5> want{1,1,1,1,1};
     for(int i=0;i<120;++i) {cw=r::finger_contact(right.geometry,right.palm,shapes.data(),n_shapes,.011,with,1.f,r::finger_solve_all,&want);
                              co=r::finger_contact(right.geometry,right.palm,nullptr,0,.011,without,1.f,r::finger_solve_all,&want);}
     const double on=drawn_clearance(right,cw,shapes.data(),n_shapes),through=drawn_clearance(right,co,shapes.data(),n_shapes);
     std::printf("     clasp: fingers %.1f mm off the other palm (free fist: %.1f mm)\n",on*1000,through*1000);
     bool touching=false;for(unsigned f=1;f<5;++f) touching=touching || cw.touching[f];
     check(through<-.01,"without the other hand the fist closes through it (the lab bites)");
     check(on>=-r::contact_tolerance-.001 && touching,"with it the fingers stop on it");}
    // 5. self: adjacent long fingers of one hand at any two curls (0..1 by .1) never cross (skin to skin)
    {double least=1e9;
     for(unsigned f=1;f<4;++f) for(int i=0;i<=10;++i) for(int j=0;j<=10;++j) {
         const auto a=r::finger_points(right.geometry.finger[f],r::finger_turn_at(right.geometry.finger[f],f,i/10.));
         const auto b=r::finger_points(right.geometry.finger[f+1],r::finger_turn_at(right.geometry.finger[f+1],f+1,j/10.));
         for(unsigned k=0;k<3;++k) for(unsigned s=0;s<=8;++s) {const Vec3 q=a[k]+(a[k+1]-a[k])*(s/8.);
             for(unsigned m=0;m<3;++m) least=std::min(least,seg_point(q,b[m],b[m+1])-right.geometry.thickness[f]-right.geometry.thickness[f+1]);}
     }
     std::printf("     self: adjacent long fingers' least skin gap %.1f mm\n",least*1000);
     check(least>-r::contact_tolerance,"adjacent long fingers never cross (skin within the contact tolerance)");}
    // 6. weapon line: grip-local round trip, and it rides the grip rigidly
    {d2vr::WorldTrackedPose g{{.1,.2,.3},{{{0,1,0},{-1,0,0},{0,0,1}}}};
     const auto l=d2vr::weapon_line_local(g,{.15,.2,.35},{0,0,2},.6,.02,true);const auto c=d2vr::weapon_capsule(g,l);
     check(d2vr::length(c.a-Vec3{.15,.2,.35})<1e-12 && d2vr::length(c.b-Vec3{.15,.2,.95})<1e-12 && l.blade,"weapon line round trip");
     auto moved=g;moved.position=moved.position+Vec3{0,0,1};const auto cm=d2vr::weapon_capsule(moved,l);
     check(d2vr::length(cm.a-c.a-Vec3{0,0,1})<1e-12,"weapon line rides its grip");}
    // 7. contact rules: a sword swung into a pistol clashes; the knob lets two weapons pass; a worn Voltaic is a weapon
    {using namespace d2vr;
     const auto side=[](HwcCapsule weapon,bool blade,Vec3 v,Vec3 hand) {HwcSide s{};s.tracked=true;s.part[0]={hand,hand,.045};s.has_weapon=true;s.weapon_is_blade=blade;s.part[1]=weapon;s.vel[0]=s.vel[1]=v;return s;};
     HwcSide in[2]={side({{0,-.3,0},{0,.3,0}},true,{0,0,3},{0,-5,0}),side({{-.2,0,.03},{.2,0,.03}},false,{},{5,0,0})};
     in[0].part[1].radius=.02;in[1].part[1].radius=.03;
     HandWeaponContact c;auto res=c.update(in,.011);
     check(res.contact && res.event && res.event->clash,"sword on a pistol clashes");
     c.reset();res=c.update(in,.011,false);check(!res.contact,"build/no-weapon-pair-collision: the weapons pass");
     HwcSide v{};v.tracked=true;v.part[0]={{5,5,5},{5,5,5},.045};v.has_forearm=true;v.forearm_weapon=true;v.forearm={{-.2,0,.03},{.2,0,.03},.055};
     HwcSide in2[2]={in[0],v};c.reset();res=c.update(in2,.011);
     check(res.contact && res.forearm && res.event && res.event->clash,"sword on a worn Voltaic clashes, the sword side yields");
     c.reset();res=c.update(in2,.011,false);check(!res.contact,"the knob also lets the sword pass the Voltaic");
     in2[1].forearm_weapon=false;c.reset();res=c.update(in2,.011,false);check(res.contact && res.event && !res.event->clash,"a bare forearm still stops the sword, no clash");}
    std::printf("%s (%d failures)\n",failures?"FAILED":"ALL PASS",failures);
    return failures?1:0;
}
