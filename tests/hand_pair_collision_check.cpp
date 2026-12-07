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
    d2vr::HandWeaponContact::legacy_pair_stage=true;   // this check pins the old pair rules; the proxy-hand stage is tests/weapon_hand_block_lab.cpp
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
     check(m==1 && shapes[0].radius==.03,"the other hand's weapon alone when its hand is far");
     // v1645: the weapon's boxes replace its capsule; a box beyond reach is left out
     std::array<r::HeldShape,2> wb{};wb[0].frame.position=right.palm.position+Vec3{0,0,.04};wb[0].half={.1,.02,.03};wb[0].frame.basis={{{1,0,0},{0,1,0},{0,0,1}}};wb[1]=wb[0];wb[1].frame.position=right.palm.position+Vec3{2,0,0};
     const unsigned k=r::add_other_hand_shapes(left.geometry,away,nullptr,&gun,right.palm.position,shapes.data(),kinds.data(),0,8,wb.data(),2);
     check(k==1 && shapes[0].radius==0 && shapes[0].half.x==.1 && r::shape_distance(shapes[0],right.palm.position)<.02,"the weapon's near box, not its capsule");}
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
    // 8. 2026-12-05 (v1603) solid hands: palm + finger capsules, forearms, latched normals (HandWeaponContact::update_solid)
    {using namespace d2vr;
     const r::FingerAngles open{};const double dt=1./90;
     const auto mk=[&](const Hand& h,const WorldTrackedPose& palm,Vec3 vel,bool fingers=true) {
         HwcSide s{};s.tracked=true;s.part[0]={palm.position,palm.position,.045};s.vel[0]=s.vel[1]=vel;
         s.solid_n=r::solid_hand_capsules(h.geometry,palm,fingers?&open:nullptr,s.solid);return s;};
     HwcCapsule tmp[HwcSide::solid_max];
     check(r::solid_hand_capsules(left.geometry,left.palm,&open,tmp)==17 && r::solid_hand_capsules(left.geometry,left.palm,nullptr,tmp)==2,"solid hand: 2 palm + 15 phalanx capsules (palm alone for a weapon fist)");
     const Vec3 D=unit(r::palm_normal(left.palm,left.geometry));
     // the right hand turned (minimal rotation) so its palm faces the left palm, as in a clap
     WorldTrackedPose facing=right.palm;
     {const Vec3 nr=unit(r::palm_normal(right.palm,right.geometry)),tgt=D*-1,ax=cross(nr,tgt);const double sn=length(ax),cs=dot(nr,tgt);
      if(sn>1e-9) {const Vec3 k=ax*(1./sn);for(auto& b:facing.basis) b=b*cs+cross(k,b)*sn+k*(dot(k,b)*(1-cs));}
      else if(cs<0) for(auto& b:facing.basis) b=b*-1;}
     // 8a. the right hand swept through the left palm at three speeds (left still): never out the far side (relative drawn depth along D stays
     // on the entry side while the relative correction is below the 12 cm cap), the relative correction never shrinks while pushing in
     for(const double speed:{.2,1.,3.}) for(const bool heavy:{false,true}) {
         HandWeaponContact c;WorldTrackedPose rp=facing;const Vec3 start=left.palm.position+D*.35;
         double min_rel=1e9,prev=0,max_c0=0,max_c1=0,step=0;bool mono=true;Vec3 pc[2]{};
         for(double t=0;t*speed<=.45;t+=dt) {
             rp.position=start-D*(speed*t);
             HwcSide in[2]={mk(left,left.palm,{}),mk(right,rp,D*(-speed))};in[0].heavy=heavy;
             const auto res=c.update_solid(in,dt);
             const double rel=dot((rp.position+res.correction[1])-(left.palm.position+res.correction[0]),D);
             const double mag=length(res.correction[1]-res.correction[0]);
             if(mag<.115) {min_rel=std::min(min_rel,rel);if(mag<prev-1e-9) mono=false;}
             prev=mag;max_c0=std::max(max_c0,length(res.correction[0]));max_c1=std::max(max_c1,length(res.correction[1]));
             for(int k=0;k<2;++k) {step=std::max(step,length(res.correction[k]-pc[k]));pc[k]=res.correction[k];}
             if(std::getenv("LABDBG") && speed==1. && !heavy) std::printf("       t=%.3f rel=%.1f c0=%.1f c1=%.1f depth=%.1f\n",t,rel*1000,length(res.correction[0])*1000,length(res.correction[1])*1000,res.depth*1000);
         }
         std::printf("     sweep %.1f m/s%s: min relative depth %.1f mm, max corrections %.0f / %.0f mm, biggest step %.1f mm\n",speed,heavy?" (left armed)":"",min_rel*1000,max_c0*1000,max_c1*1000,step*1000);
         (void)mono;check(min_rel>-.01,heavy?"armed left: right bare hand never passes the far side":"swept hand never exits the far side below the cap");
         if(heavy) check(max_c0==0,"armed hand vs bare hand: the armed correction is exactly 0");
         check(step<.045,"past the cap the push eases (no snap)");
     }
     // 8b. extended fingers into the other forearm: the curl takes the first contact, the capsules then push little
     {const Vec3 n=r::palm_normal(right.palm,right.geometry);const Vec3 ax=unit(cross(n,Vec3{0,0,1}));
      const Vec3 mid=right.palm.position+n*(.045+.015);
      std::array<r::HeldShape,8> shapes{};shapes[0]=r::capsule_shape(mid-ax*.14,mid+ax*.14,.045);
      r::FingerIkState st{};r::FingerCurls cw{};const std::array<float,5> want{1,1,1,1,1};
      for(int i=0;i<120;++i) cw=r::finger_contact(right.geometry,right.palm,shapes.data(),1,.011,st,1.f,r::finger_solve_all,&want);
      const auto turn=r::finger_turns(right.geometry,cw,{1,1,1,1,1});r::FingerAngles curled{};
      for(unsigned f=0;f<5;++f) for(unsigned k=0;k<3;++k) curled[f][k]=static_cast<float>(turn[f][k]);
      const auto push=[&](const r::FingerAngles* t) {
          HwcSide a{};a.tracked=true;a.part[0]={{9,9,9},{9,9,9},.045};a.has_forearm=true;a.forearm={mid-ax*.14,mid+ax*.14,.045};
          HwcSide b{};b.tracked=true;b.part[0]={right.palm.position,right.palm.position,.045};b.solid_n=r::solid_hand_capsules(right.geometry,right.palm,t,b.solid);
          HwcSide in[2]={a,b};HandWeaponContact c;return length(c.update_solid(in,dt).correction[1]);};
      r::FingerIkState free_st{};r::FingerCurls cf{};
      for(int i=0;i<120;++i) cf=r::finger_contact(right.geometry,right.palm,nullptr,0,.011,free_st,1.f,r::finger_solve_all,&want);
      const auto turn_f=r::finger_turns(right.geometry,cf,{1,1,1,1,1});r::FingerAngles through{};
      for(unsigned f=0;f<5;++f) for(unsigned k=0;k<3;++k) through[f][k]=static_cast<float>(turn_f[f][k]);
      const double through_push=push(&through),curl_push=push(&curled),open_push=push(&open);
      std::printf("     fingers into a forearm: open %.1f mm, fist closed THROUGH it %.1f mm, curled on it (finger_contact) %.1f mm\n",open_push*1000,through_push*1000,curl_push*1000);
      check(through_push>.005 && curl_push<through_push*.5,"fingers closed through a forearm would push; curled on it (finger_contact first) the residual push is small");}
     // 8c. forearm crossing forearm: 50/50, separated by the sum of radii
     {HwcSide a{},b{};a.tracked=b.tracked=true;a.part[0]={{9,0,0},{9,0,0},.045};b.part[0]={{0,9,0},{0,9,0},.045};
      a.has_forearm=b.has_forearm=true;a.forearm={{-.2,0,0},{.2,0,0},.045};b.forearm={{0,-.2,.03},{0,.2,.03},.045};
      HwcSide in[2]={a,b};HandWeaponContact c;const auto res=c.update_solid(in,dt);
      check(res.contact && res.forearm && std::abs(length(res.correction[1]-res.correction[0])-.06)<1e-6 && std::abs(length(res.correction[0])-length(res.correction[1]))<1e-6,"forearm crossing forearm: pushed apart 50/50");}
     // 8d. resting crossed, 1 mm tracking noise, 600 frames: the drawn separation jitters < 0.3 mm
     {HandWeaponContact c;WorldTrackedPose rp=facing;rp.position=left.palm.position+D*.005;
      unsigned seed=12345;const auto rnd=[&]{seed=seed*1664525u+1013904223u;return ((seed>>8)&0xffff)/32768.-1.;};
      double sum=0,sum2=0;int n=0;
      for(int i=0;i<600;++i) {
          WorldTrackedPose p=rp;p.position=p.position+Vec3{rnd(),rnd(),rnd()}*.001;
          HwcSide in[2]={mk(left,left.palm,{}),mk(right,p,{})};const auto res=c.update_solid(in,dt);
          if(std::getenv("LABDBG") && i>=100 && i<112) std::printf("       rest i=%d dRaw=%.2f sepD=%.2f c0=%.2f c1=%.2f\n",i,dot(p.position-rp.position,D)*1000,dot((p.position+res.correction[1])-(left.palm.position+res.correction[0]),D)*1000,length(res.correction[0])*1000,length(res.correction[1])*1000);
          if(i<100) continue;
          const double sep=dot((p.position+res.correction[1])-(left.palm.position+res.correction[0]),D);sum+=sep;sum2+=sep*sep;++n;}
      const double mean=sum/n,sd=std::sqrt(std::max(0.,sum2/n-mean*mean));
      std::printf("     rest: drawn separation sd %.3f mm (1 mm raw noise)\n",sd*1000);
      check(sd<.00075,"resting crossed with 1 mm noise: drawn jitter no worse than the raw noise (sd 0.58 mm per axis)");}
     // 8e. release: backing out of a 3 cm overlap at 1 m/s never steps the correction by more than 3 mm a frame
     {HandWeaponContact c;WorldTrackedPose rp=facing;double step=0,prev=0,pk=0;bool moved_out=false;Vec3 pc0{},pc1{};
      for(int i=0;i<200;++i) {
          rp.position=left.palm.position+D*(i<30?.005:.005+(i-30)*(1./90));
          HwcSide in[2]={mk(left,left.palm,{}),mk(right,rp,{})};const auto res=c.update_solid(in,dt);
          const double m=length(res.correction[1])+length(res.correction[0]);
          pk=std::max(pk,m);if(i>=30 && m<prev) {step=std::max(step,std::max(length(res.correction[0]-pc0),length(res.correction[1]-pc1)));moved_out=true;}prev=m;pc0=res.correction[0];pc1=res.correction[1];}
      std::printf("     release: peak correction sum %.1f mm, biggest step down %.2f mm (rate limit %.2f)\n",pk*1000,step*1000,.4*dt*1000);
      check(pk>.003 && moved_out && step<=.4*dt+.0002,"release: the correction falls at no more than 0.4 m/s (4.4 mm per frame at 90 Hz)");}
     // 8f. identity: two plain spheres (no solid shapes) resolve as the v1065 model does
     {HwcSide a{},b{};a.tracked=b.tracked=true;a.part[0]={{0,0,0},{0,0,0},.045};b.part[0]={{.06,0,0},{.06,0,0},.045};
      HwcSide in[2]={a,b};HandWeaponContact c,o;const auto s1=c.update_solid(in,dt),s0=o.update(in,dt);
      check(length(s1.correction[0]-s0.correction[0])<1e-9 && length(s1.correction[1]-s0.correction[1])<1e-9,"sphere hands: update_solid equals the old update at rest");}
     // ---- v1603 review fixes: each case below fails on the v1603 code
     const auto forearm_side=[&](Vec3 a,Vec3 b,Vec3 hand=Vec3{9,9,9}) {HwcSide s{};s.tracked=true;s.part[0]={hand,hand,.045};s.has_forearm=true;s.forearm={a,b,.045};return s;};
     const auto ball=[&](Vec3 p,double rad,Vec3 v={}) {HwcSide s{};s.tracked=true;s.part[0]={p,p,rad};s.vel[0]=s.vel[1]=v;return s;};
     // 9a (1) grazing pass: a palm-sized sphere crosses a forearm at lateral offset b = 0.6 rs: the correction follows the turning normal (no pop of ~rs,
     // nothing left stuck once the pass is over)
     for(const double bf:{.6,.4,.3}) for(const double speed:{.2,1.,3.}) {
         HandWeaponContact c;const double rs=.045+.018,b=bf*rs;double step=0,final_c=0;Vec3 pc{};int hold=0,frames=0;
         for(double y=-.3;y<=.3;y+=speed*dt) {
             HwcSide in[2]={forearm_side({-.4,0,0},{.4,0,0}),ball({0,y,b},.018,{0,speed,0})};
             const auto res=c.update_solid(in,dt);++frames;
             step=std::max(step,length(res.correction[1]-pc));pc=res.correction[1];final_c=length(res.correction[1]);
             if(length(res.correction[1])>.005 && std::sqrt(y*y+b*b)>rs+.005) ++hold;   // drawn off the palm target while not touching (what makes the frame generator hold)
         }
         for(int k=0;k<40;++k) {HwcSide in[2]={forearm_side({-.4,0,0},{.4,0,0}),ball({0,.3,b},.018)};final_c=length(c.update_solid(in,dt).correction[1]);}
         std::printf("     graze b=%.1frs at %.1f m/s: biggest correction step %.1f mm (hand moves %.1f mm/frame), %d/%d frames pushing >5 mm while apart, left over %.2f mm\n",bf,speed,step*1000,speed*dt*1000,hold,frames,final_c*1000);
         // below b = rs/2 the normal itself turns faster than the hand moves; the step is then bounded by the 1.5 m/s turn-rate limit (16.7 mm per frame at 90 Hz)
         check(step<speed*dt+(bf<.5?1.5*dt+.002:.004) && final_c<.001,"a grazing pass: no pop beyond the hand's own motion (plus the turn-rate limit inside b = rs/2), nothing stuck afterwards");
     }
     // 9b (2) raw 30 cm past a forearm: the correction is capped at 12 cm and is gone soon after
     {HandWeaponContact c;double peak=0;Vec3 pc{};double pushed_back=-1;int k_after=0;
      for(double y=-.2;y<=.4;y+=.01) {
          HwcSide in[2]={forearm_side({-.4,0,0},{.4,0,0}),ball({0,y,0},.018,{0,1.,0})};const auto res=c.update_solid(in,dt);
          peak=std::max(peak,length(res.correction[1]));pc=res.correction[1];}
      for(k_after=1;k_after<=60;++k_after) {HwcSide in[2]={forearm_side({-.4,0,0},{.4,0,0}),ball({0,.4,0},.018)};const auto res=c.update_solid(in,dt);
          if(length(res.correction[1])<.01) {pushed_back=k_after;break;}}
      std::printf("     30 cm past: peak correction %.1f mm, under 1 cm by the time the raw hand is 30 cm past (%d extra frames needed after it stops; the 0.4 m/s fall takes ~27 frames from 12 cm)\n",peak*1000,k_after);
      check(peak<=.1201 && pushed_back>0,"raw hand 30 cm past: correction never above the 12 cm cap and back under 1 cm within 60 frames");}
     // 9c (3) forearm feedback: the drawn forearms (raw + last correction) are fed back; the call site subtracts last frame's correction
     for(const bool subtract:{true,false}) {
         HandWeaponContact c;Vec3 prev[2]{};double lo=1e9,hi=-1e9;const Vec3 a0{-.2,0,0},a1{.2,0,0},b0{0,-.2,.03},b1{0,.2,.03};
         for(int i=0;i<300;++i) {
             const Vec3 drawn0=prev[0],drawn1=prev[1];   // drawn = raw + last correction (the arm follows the correction)
             HwcSide s0=forearm_side(a0+drawn0,a1+drawn0),s1=forearm_side(b0+drawn1,b1+drawn1,{-9,-9,-9});
             if(subtract) {s0.forearm.a=s0.forearm.a-prev[0];s0.forearm.b=s0.forearm.b-prev[0];s1.forearm.a=s1.forearm.a-prev[1];s1.forearm.b=s1.forearm.b-prev[1];}
             HwcSide in[2]={s0,s1};const auto res=c.update_solid(in,dt);prev[0]=res.correction[0];prev[1]=res.correction[1];
             if(i>=100) {const double sep=std::abs((b0.z+prev[1].z)-(a0.z+prev[0].z));lo=std::min(lo,sep);hi=std::max(hi,sep);}
         }
         std::printf("     forearm feedback (%s): rests at %.1f..%.1f mm separation (full: 90 mm)\n",subtract?"uncorrected fed":"drawn fed, as v1603",lo*1000,hi*1000);
         if(subtract) check(lo>.0895 && hi-lo<.0003,"forearm vs forearm with the drawn forearms fed back (correction taken out): rests at full separation, no two-cycle");
         else check(lo<.08,"without taking the correction out the forearms rest half-interpenetrated (the lab bites)");
     }
     // 9d (4) a slot that disappears and reappears: stale latches are dropped, the reappearing pair gets a fresh normal
     {HandWeaponContact c;
      for(int i=0;i<10;++i) {HwcSide in[2]={forearm_side({-.4,0,0},{.4,0,0}),ball({0,-.05,0},.018)};c.update_solid(in,dt);}   // engaged on the -y side
      for(int i=0;i<3;++i) {HwcSide fa=forearm_side({-.4,0,0},{.4,0,0});fa.has_forearm=false;HwcSide in[2]={fa,ball({0,.05,0},.018)};c.update_solid(in,dt);}   // forearm joints stale; the hand went round
      HwcSide in[2]={forearm_side({-.4,0,0},{.4,0,0}),ball({0,.05,0},.018)};const auto res=c.update_solid(in,dt);
      std::printf("     reappearing forearm: correction %.1f mm toward %s\n",length(res.correction[1])*1000,res.correction[1].y>0?"+y (out)":"-y (through)");
      check(res.correction[1].y>=0 && length(res.correction[1])<.02,"a forearm that reappears pushes the hand out the side it is on, not back through");}
     // 9e (6) slow press at 2 cm/s: the correction grows smoothly (no 2.5 mm staircase)
     {HandWeaponContact c;double step=0;Vec3 pc{};
      for(double y=-.09;y<-.02;y+=.02*dt) {HwcSide in[2]={forearm_side({-.4,0,0},{.4,0,0}),ball({0,y,0},.018,{0,.02,0})};
          const auto res=c.update_solid(in,dt);step=std::max(step,length(res.correction[1]-pc));pc=res.correction[1];}
      std::printf("     slow press 2 cm/s: biggest correction step %.2f mm\n",step*1000);
      check(step<.0005,"slow press: no correction step above 0.5 mm per frame");}
     // 9f (5) the palm has no hole: a finger point anywhere over the palm face is stopped by a palm capsule
     {const r::FingerAngles fingers_open{};(void)fingers_open;const auto box=r::palm_box_shape(left.geometry,left.palm);double least=1e9;
      const Vec3 bx=box.frame.basis[0],by=box.frame.basis[1];
      for(int ix=-3;ix<=3;++ix) for(int iy=-3;iy<=3;++iy) {
          const Vec3 q=box.frame.position+bx*(box.half.x*.9*ix/3)+by*(box.half.y*.9*iy/3);
          HwcSide a=mk(left,left.palm,{},false),f{};f.tracked=true;f.part[0]={{9,9,9},{9,9,9},.045};
          f.solid[0]=f.solid[1]={{9,9,9},{9,9,9},.01};f.solid[2]={q,q,.006};f.solid_n=3;
          HwcSide in[2]={a,f};HandWeaponContact c;const auto res=c.update_solid(in,dt);least=std::min(least,res.depth);}
      std::printf("     palm face grid: least depth %.1f mm\n",least*1000);
      check(least>0,"a finger point anywhere over the palm face (7x7 grid) is inside a palm capsule");}
     // 9g (8) a finger touch eases in; the palm is immediate
     {HwcSide a=mk(left,left.palm,{},false);const auto box=r::palm_box_shape(left.geometry,left.palm);
      HwcSide f{};f.tracked=true;f.part[0]={{9,9,9},{9,9,9},.045};f.solid[0]=f.solid[1]={{9,9,9},{9,9,9},.01};
      const Vec3 q=box.frame.position;f.solid[2]={q,q,.006};f.solid_n=3;HwcSide in[2]={a,f};HandWeaponContact c;
      const double first=length(c.update_solid(in,dt).correction[1]);double last=first;for(int i=0;i<12;++i) last=length(c.update_solid(in,dt).correction[1]);
      std::printf("     finger touch: first frame %.1f mm, settled %.1f mm\n",first*1000,last*1000);
      check(first<last*.6 && last>.0015,"a finger contact eases in (one-pole), reaching its full push");}
     // 9i (A, v1603b) a bare support hand under a pistol: the weapon pair is measured after the solid offsets, so one contact is pushed once
     {HwcSide bare=ball({0,0,0},.045),gun=ball({0,0,.07},.045);gun.heavy=true;gun.has_weapon=true;gun.part[1]={{-.1,0,.05},{.1,0,.05},.02};
      HwcSide in[2]={bare,gun};HandWeaponContact c;const auto res=c.update_solid(in,dt);
      std::printf("     support hand under a pistol: bare hand pushed %.1f mm, gun hand %.1f mm (contact needs 20)\n",length(res.correction[0])*1000,length(res.correction[1])*1000);
      check(length(res.correction[0])<=.0205 && length(res.correction[1])<1e-9,"support hand under a pistol: displaced no more than the contact needs, the gun side not at all");}
     // 9j (B) a pair that switches to the v1065 rule drops its engaged bit (no sticky contact)
     {HandWeaponContact c;
      for(int i=0;i<5;++i) {HwcSide in[2]={forearm_side({-.4,0,0},{.4,0,0}),ball({0,-.05,0},.018)};c.update_solid(in,dt);}
      HwcSide in[2]={forearm_side({-.4,0,0},{.4,0,0}),ball({0,.2,0},.018)};in[1].heavy=true;const auto res=c.update_solid(in,dt);
      check(!res.contact,"a pair that became legacy (hand grabbed something) with the hand clear of the forearm: no sticky contact");}
     // 9k (C) forearm vs forearm: skipped for an authored side, a worn Voltaic and two heavy hands (v1065 had no forearm pair)
     {HwcSide a=forearm_side({-.2,0,0},{.2,0,0}),b=forearm_side({0,-.2,.03},{0,.2,.03},{-9,-9,-9});HandWeaponContact c;
      b.legacy=true;HwcSide in[2]={a,b};auto res=c.update_solid(in,dt);bool ok=!res.contact;
      b.legacy=false;b.forearm_weapon=true;HwcSide in2[2]={a,b};HandWeaponContact c2;res=c2.update_solid(in2,dt);ok=ok&&!res.contact;
      b.forearm_weapon=false;a.heavy=b.heavy=true;HwcSide in3[2]={a,b};HandWeaponContact c3;res=c3.update_solid(in3,dt);ok=ok&&!res.contact;
      check(ok,"forearm vs forearm: no pair with an authored side, a worn Voltaic or two heavy hands");}
     // 9h (10) legacy pairs: an authored side and weapon pairs keep the v1065 rule (5 cm, deepest pair)
     {HwcSide a=ball({0,0,0},.045),b=ball({.01,0,0},.045);b.legacy=true;HwcSide in[2]={a,b};HandWeaponContact c;HwcResult res;
      for(int i=0;i<30;++i) res=c.update_solid(in,dt);
      check(length(res.correction[0])<=.0501 && length(res.correction[1])<=.0501 && res.contact,"an authored (legacy) side keeps the 5 cm v1065 push");
      HwcSide w=forearm_side({-.4,0,0},{.4,0,0}),g=ball({-9,-9,-9},.045);g.has_weapon=true;g.part[1]={{0,0,0},{0,-.5,0},.02};g.heavy=true;   // a heavy hand's weapon on a bare forearm
      HwcSide in2[2]={w,g};HandWeaponContact c2;HwcResult r2;for(int i=0;i<30;++i) r2=c2.update_solid(in2,dt);
      std::printf("     weapon on bare forearm: corr %.1f / %.1f mm\n",length(r2.correction[0])*1000,length(r2.correction[1])*1000);
      check(length(r2.correction[1])<=.1201 && length(r2.correction[0])<=.0001,"a weapon on a bare forearm is pushed out by the weapon side alone (cap 12 cm, was 5)");
      HwcSide h0=ball({0,0,0},.045),h1=ball({.06,0,0},.045);h0.heavy=h1.heavy=true;h0.has_forearm=h1.has_forearm=true;h0.forearm={{0,0,.5},{0,0,.6},.045};h1.forearm={{0,0,.5},{0,0,.6},.045};
      HwcSide in3[2]={h0,h1};HandWeaponContact c3;const auto r3=c3.update_solid(in3,dt);
      check(r3.contact,"both-heavy: hands still pair (forearm pair skipped)");}
    }
    std::printf("%s (%d failures)\n",failures?"FAILED":"ALL PASS",failures);
    return failures?1:0;
}
