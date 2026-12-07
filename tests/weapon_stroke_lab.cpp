// 2026-12-05 lab (H5; user, headset v1641: "the sword doesn't have a physical collision body for the hand: when I stroke the sword the sword
// just goes through my hand ... when I stroke a crossbow or gun the hand jumped a lot, up and down"). Offline, the player's real left hand.
// The free (bare) left hand strokes along a weapon the right hand holds, as dxgi_probe.cpp feeds HandWeaponContact::update_solid every frame:
// the uncorrected drawn grips with +-0.5 mm tracking noise on both hands, per-frame velocities from them, 90 Hz +-10%, the free hand as its
// palm + 15 finger capsules (an open hand), the armed hand heavy with its weapon as part[1] (the old capsule: the sword a 2 cm rod .65 m
// along the grip, a gun its barrel tube) and, after, the weapon's measured solid (weapon_solid.hpp). The tracked hand follows the real
// surface pressed 0-3 cm (normal) or 0-5 cm (deep) past it - nothing stops a real hand - and slides back and forth at 0.2 / 0.5 / 1 m/s.
// Truth is the real surface (the profile). Metrics on the DRAWN free hand: penetration (mm, deepest capsule), frames whose palm crossed to
// the weapon's far side, largest per-frame drawn step and its excess over the tracked step (mm), vertical oscillation (sign changes of the
// drawn hand's per-frame height change along the stroked face's normal, steps > 0.3 mm, against the tracked one's), the armed hand's
// largest correction (mm: the old rule pushed the gun too).
// Run: build\check-one.cmd weapon_stroke_lab
#include "../src/hand_pair_collision.hpp"
#include "../src/full_body_driver.hpp"
#include "../src/hand_bind.hpp"
#include "../src/weapon_solid.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <vector>
namespace r=d2vr::rig;
namespace pd=d2vr::weapon_profile_data;
using d2vr::Vec3;
namespace {
int failures=0;
void check(bool ok,const char* what) {std::printf("%s %s\n",ok?"PASS":"FAIL",what);if(!ok) ++failures;}
struct Hand {r::HandGeometry geometry{};d2vr::WorldTrackedPose palm{};};
Hand real_hand(bool right) {   // as tests/hand_pair_collision_check.cpp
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
std::array<Vec3,3> turn_basis(const std::array<Vec3,3>& basis,Vec3 a0,Vec3 a1,Vec3 b0,Vec3 b1) {
    const auto frame=[](Vec3 x,Vec3 y) {x=d2vr::unit(x);y=d2vr::unit(y-x*d2vr::dot(y,x));return std::array<Vec3,3>{x,y,d2vr::cross(x,y)};};
    const auto A=frame(a0,a1),B=frame(b0,b1);
    std::array<Vec3,3> out{};
    for(unsigned i=0;i<3;++i) {const Vec3 v=basis[i];out[i]=B[0]*d2vr::dot(v,A[0])+B[1]*d2vr::dot(v,A[1])+B[2]*d2vr::dot(v,A[2]);}
    return out;
}
struct Weapon {const char* name;const pd::Station* st;std::size_t n;double cap_len,cap_r;bool blade;double xa,xb;};
struct Face {const char* name;Vec3 normal;double xa{},xb{};};   // in the weapon's model frame; xb > xa: this face's own stroke range
struct Metrics {double pen_max{},pen_mean{};unsigned through{};double step_max{},excess_max{},rel_excess_max{};unsigned osc{},osc_tracked{};double h_rms{},h_rms_tracked{};double armed_max{};};
const r::FingerAngles open_turns{};
unsigned count_capsules(const Hand& h,const d2vr::WorldTrackedPose& palm,d2vr::HwcCapsule* out) {return r::solid_hand_capsules(h.geometry,palm,&open_turns,out);}
double hand_gap(const d2vr::WeaponSolid& F,const Hand& h,const d2vr::WorldTrackedPose& palm) {   // the free hand's least (field - radius)
    d2vr::HwcCapsule c[d2vr::HwcSide::solid_max];const unsigned n=count_capsules(h,palm,c);double g=1e9;
    for(unsigned i=0;i<n;++i) for(int k=0;k<=8;++k) g=std::min(g,F.field(c[i].a+(c[i].b-c[i].a)*(k/8.))-c[i].radius);
    return g;
}
bool trace=false;
double g_us_sum=0,g_us_max=0;long g_us_n=0;   // update_solid cost, field build
Metrics stroke(const Hand& left,const Weapon& w,const Face& face,double speed,double press_max,bool field,unsigned seed) {
    d2vr::HandWeaponContact::legacy_weapon_solid=!field;
    std::mt19937 rng(seed);std::uniform_real_distribution<double> noise(-.0005,.0005),jit(-.1,.1);
    d2vr::WorldTrackedPose grip{};grip.position={0,0,1.2};grip.basis={Vec3{1,0,0},Vec3{0,1,0},Vec3{0,0,1}};
    const Vec3 nrm=face.normal;
    // the free hand: palm facing the face (its palm normal along -nrm), fingers along the weapon (+x)
    const Vec3 pn=r::palm_normal(left.palm,left.geometry);
    d2vr::WorldTrackedPose hand0=left.palm;hand0.basis=turn_basis(left.palm.basis,left.palm.basis[0],pn,Vec3{1,0,0},nrm*-1.);
    const auto weapon_solid=[&](const d2vr::WorldTrackedPose& g) {return d2vr::weapon_solid(g,w.st,w.n);};
    const auto truth=weapon_solid(grip);
    // where the free hand just touches the surface at x: palm centre on the line x along +nrm, bisected
    const auto touch=[&](double x) {
        double lo=-.05,hi=.25;
        for(int k=0;k<40;++k) {const double m=(lo+hi)*.5;auto p=hand0;p.position=grip.position+Vec3{x,0,0}+nrm*m;(hand_gap(truth,left,p)>0?hi:lo)=m;}
        return hi;
    };
    d2vr::HandWeaponContact hwc;Metrics m{};
    Vec3 last[2]{};double sum=0;unsigned cnt=0;
    std::vector<double> h_drawn,h_tracked;Vec3 prev_drawn{},prev_tracked{},prev_weapon{};bool have_prev=false;
    // the tracked path is a straight line (a real hand does not follow the virtual surface): the median touch height over the range, pressed in
    const double xa=face.xb>face.xa?face.xa:w.xa,xb=face.xb>face.xa?face.xb:w.xb;const double seconds=6,span=xb-xa;double t=0;
    double line=0;{std::vector<double> h;for(int k=0;k<=8;++k) h.push_back(touch(xa+span*k/8));std::sort(h.begin(),h.end());line=h[4];}
    for(int i=0;t<seconds;++i) {
        const double dt=(1/90.)*(1+jit(rng));t+=dt;
        const double ph=std::fmod(t*speed,2*span);const double x=xa+(ph<span?ph:2*span-ph);
        const double press=press_max*.5*(1-std::cos(t*2*3.14159265358979/2.3));
        d2vr::WorldTrackedPose g[2]{hand0,grip};
        g[0].position=grip.position+Vec3{x,0,0}+nrm*(line-press)+Vec3{noise(rng),noise(rng),noise(rng)};
        g[1].position=grip.position+Vec3{noise(rng),noise(rng),noise(rng)};
        const auto F=weapon_solid(g[1]);
        d2vr::HwcSide hs[2]{};
        for(unsigned s=0;s<2;++s) {
            hs[s].tracked=true;hs[s].part[0]={g[s].position,g[s].position,.045};
            const Vec3 v=i?(g[s].position-last[s])*(1/dt):Vec3{};last[s]=g[s].position;hs[s].vel[0]=hs[s].vel[1]=v;
        }
        hs[0].solid_n=count_capsules(left,g[0],hs[0].solid);
        hs[1].heavy=true;hs[1].has_weapon=true;hs[1].weapon_is_blade=w.blade;
        hs[1].part[0]={g[1].position-Vec3{0,0,.05},g[1].position-Vec3{0,0,.05},.045};   // the fist round the grip, under the barrel/blade
        hs[1].part[1]={g[1].position,g[1].position+Vec3{w.cap_len,0,0},w.cap_r};
        hs[1].weapon_solid=&F;
        const auto t0=std::chrono::steady_clock::now();const auto res=hwc.update_solid(hs,dt,true);
        {const double us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t0).count();if(field) {g_us_sum+=us;g_us_max=std::max(g_us_max,us);++g_us_n;}}
        d2vr::WorldTrackedPose drawn=g[0];drawn.position=drawn.position+res.correction[0];
        d2vr::WorldTrackedPose drawn_w=g[1];drawn_w.position=drawn_w.position+res.correction[1];
        m.armed_max=std::max(m.armed_max,d2vr::length(res.correction[1])*1000);
        if(trace) {const auto Fd=weapon_solid(drawn_w);std::printf("t %.3f x %.3f press %.1f gap_tracked %.1f corr %.1f %.1f %.1f gap_drawn %.1f\n",t,x,press*1000,hand_gap(F,left,g[0])*1000,
            res.correction[0].x*1000,res.correction[0].y*1000,res.correction[0].z*1000,hand_gap(Fd,left,drawn)*1000);}
        if(t<.3) {have_prev=false;continue;}   // settle
        const auto Fd=weapon_solid(drawn_w);
        const double pen=std::max(0.,-hand_gap(Fd,left,drawn))*1000;m.pen_max=std::max(m.pen_max,pen);sum+=pen;++cnt;
        {   // the palm box centre's side of the section (along the face normal), relative to the section centre
            const auto box=r::palm_box_shape(left.geometry,drawn);const Vec3 q=Fd.local(box.frame.position);
            double cy=0,cz=0;for(std::size_t k=1;k<w.n;++k) if(w.st[k].x>=q.x || k==w.n-1) {cy=w.st[k].y;cz=w.st[k].z;break;}
            if(d2vr::dot(Vec3{0,q.y-cy,q.z-cz},nrm)<0) ++m.through;
        }
        if(have_prev) {
            const Vec3 sd=drawn.position-prev_drawn,st=g[0].position-prev_tracked;
            m.step_max=std::max(m.step_max,d2vr::length(sd)*1000);m.excess_max=std::max(m.excess_max,(d2vr::length(sd)-d2vr::length(st))*1000);
            const Vec3 sw=drawn_w.position-prev_weapon;   // against the weapon (the hand resting on it moves with it)
            m.rel_excess_max=std::max(m.rel_excess_max,(d2vr::length(sd-sw)-d2vr::length(st-sw))*1000);
            h_drawn.push_back(d2vr::dot(sd,nrm));h_tracked.push_back(d2vr::dot(st,nrm));
        }
        prev_drawn=drawn.position;prev_tracked=g[0].position;prev_weapon=drawn_w.position;have_prev=true;
    }
    const auto flips=[](const std::vector<double>& v) {unsigned n=0;int last=0;for(double d:v) {if(std::abs(d)<.0003) continue;const int s=d>0?1:-1;if(last && s!=last) ++n;last=s;}return n;};
    m.osc=flips(h_drawn);m.osc_tracked=flips(h_tracked);
    const auto rms=[](const std::vector<double>& v) {double q=0;for(double d:v) q+=d*d;return v.empty()?0.:std::sqrt(q/v.size())*1000;};
    m.h_rms=rms(h_drawn);m.h_rms_tracked=rms(h_tracked);m.pen_mean=cnt?sum/cnt:0;
    d2vr::HandWeaponContact::legacy_weapon_solid=false;
    return m;
}
// v1642 events (user, headset: "my arms still can go through a weapon", "arms still jump quite a lot"): per event, before = the v1642 build
// knobs (no forearm in the field, no pace) and after. The right hand holds the weapon at the origin pose; the left side is driven per frame.
struct EventFrame {Vec3 hand;Vec3 elbow;bool armed{};bool solid{true};Vec3 frame_shift{};Vec3 weapon{};Vec3 upper_a{},upper_b{};};   // weapon: the armed hand's tracked offset; upper arm (from the grip origin)
struct EventMetrics {double pen_max{},fore_pen_max{},upper_pen_max{},rel_excess_max{},corr_max{},weapon_corr_max{},weapon_excess_max{};};
EventMetrics run_event(const Hand& left,const Weapon& w,Vec3 face,double seconds,const std::function<EventFrame(double)>& at,bool after) {
    d2vr::HandWeaponContact::legacy_weapon_solid=false;
    d2vr::HandWeaponContact::field_forearm=after;d2vr::HandWeaponContact::field_upper_arm=after;d2vr::HandWeaponContact::field_budget=after?.12:0.;
    std::mt19937 rng(5);std::uniform_real_distribution<double> noise(-.0003,.0003);
    d2vr::WorldTrackedPose grip{};grip.position={0,0,1.2};grip.basis={Vec3{1,0,0},Vec3{0,1,0},Vec3{0,0,1}};
    const Vec3 pn=r::palm_normal(left.palm,left.geometry);
    d2vr::WorldTrackedPose hand0=left.palm;hand0.basis=turn_basis(left.palm.basis,left.palm.basis[0],pn,Vec3{1,0,0},face*-1.);
    d2vr::HandWeaponContact hwc;EventMetrics m{};Vec3 prev_drawn{},prev_tracked{},prev_wd{},prev_wt{};bool have=false;
    for(double t=0;t<seconds;) {
        const double dt=1/90.;t+=dt;const EventFrame e=at(t);
        d2vr::WorldTrackedPose g[2]{hand0,grip};g[0].position=grip.position+e.hand+Vec3{noise(rng),noise(rng),noise(rng)};g[1].position=grip.position+e.weapon;
        d2vr::WorldTrackedPose frame=g[1];frame.position=frame.position+e.frame_shift;
        const auto F=d2vr::weapon_solid(frame,w.st,w.n);
        d2vr::HwcSide hs[2]{};
        for(unsigned s=0;s<2;++s) {hs[s].tracked=true;hs[s].part[0]={g[s].position,g[s].position,.045};}
        hs[0].solid_n=e.armed?r::solid_hand_capsules(left.geometry,g[0],nullptr,hs[0].solid):count_capsules(left,g[0],hs[0].solid);hs[0].heavy=e.armed;
        if(d2vr::length(e.elbow)>0) {hs[0].has_forearm=true;hs[0].forearm={g[0].position,grip.position+e.elbow,.045};}
        if(d2vr::length(e.upper_a-e.upper_b)>0) {hs[0].has_upper_arm=true;hs[0].upper_arm={grip.position+e.upper_a,grip.position+e.upper_b,.045};}
        hs[1].heavy=true;hs[1].has_weapon=true;hs[1].weapon_is_blade=w.blade;
        hs[1].part[0]={g[1].position-Vec3{0,0,.05},g[1].position-Vec3{0,0,.05},.045};
        hs[1].part[1]={g[1].position,g[1].position+Vec3{w.cap_len,0,0},w.cap_r};
        if(e.solid) hs[1].weapon_solid=&F;
        const auto res=hwc.update_solid(hs,dt,true);
        d2vr::WorldTrackedPose drawn=g[0];drawn.position=drawn.position+res.correction[0];
        d2vr::WorldTrackedPose wd=g[1];wd.position=wd.position+res.correction[1];
        const auto truth=d2vr::weapon_solid(wd,w.st,w.n);   // the weapon as drawn (the frame shift is a frame-source error, the model stays)
        d2vr::HwcCapsule c[d2vr::HwcSide::solid_max];const unsigned n=e.armed?r::solid_hand_capsules(left.geometry,drawn,nullptr,c):count_capsules(left,drawn,c);
        if(t>.3) for(unsigned i=0;i<n;++i) for(int k=0;k<=8;++k) m.pen_max=std::max(m.pen_max,-(truth.field(c[i].a+(c[i].b-c[i].a)*(k/8.))-c[i].radius)*1000);
        if(t>.3 && hs[0].has_forearm) {const Vec3 a=hs[0].forearm.a+res.correction[0],b=hs[0].forearm.b+res.correction[0];   // drawn as moved with the hand
            for(int k=0;k<=24;++k) m.fore_pen_max=std::max(m.fore_pen_max,-(truth.field(a+(b-a)*(k/24.))-.035)*1000);}
        if(t>.3 && hs[0].has_upper_arm) {const Vec3 a=hs[0].upper_arm.a,b=hs[0].upper_arm.b;for(int k=0;k<=24;++k) m.upper_pen_max=std::max(m.upper_pen_max,-(truth.field(a+(b-a)*(k/24.))-.045)*1000);}
        m.weapon_corr_max=std::max(m.weapon_corr_max,d2vr::length(res.correction[1])*1000);
        if(t>.3 && have) m.weapon_excess_max=std::max(m.weapon_excess_max,(d2vr::length(wd.position-prev_wd)-d2vr::length(g[1].position-prev_wt))*1000);
        prev_wd=wd.position;prev_wt=g[1].position;
        m.corr_max=std::max(m.corr_max,d2vr::length(res.correction[0])*1000);
        if(t>.3 && have) m.rel_excess_max=std::max(m.rel_excess_max,(d2vr::length(drawn.position-prev_drawn)-d2vr::length(g[0].position-prev_tracked))*1000);
        prev_drawn=drawn.position;prev_tracked=g[0].position;have=true;
    }
    d2vr::HandWeaponContact::field_forearm=true;d2vr::HandWeaponContact::field_upper_arm=true;d2vr::HandWeaponContact::field_budget=.12;
    return m;
}
}  // namespace

int main(int argc,char** argv) {
    const Hand left=real_hand(false);
    trace=argc>1;
    // the old capsules as dxgi_probe.cpp builds them: the sword .65 m x 2 cm from the grip; the pistol .36 x .035, the crossbow .28 x .06 (gun_shape)
    const Weapon weapons[]={{"sword",pd::sword,sizeof pd::sword/sizeof *pd::sword,.65,.02,true,.15,.58},
                            {"pistol",pd::pistol,sizeof pd::pistol/sizeof *pd::pistol,.36,.035,false,.06,.34},
                            {"crossbow",pd::crossbow,sizeof pd::crossbow/sizeof *pd::crossbow,.28,.06,false,.0,.30}};
    const Face sword_faces[]={{"flat",{0,1,0}},{"edge",{0,0,1}}};
    const Face gun_faces[]={{"top",{0,0,1}},{"side",{0,1,0}}},crossbow_faces[]={{"top",{0,0,1},-.14,-.06},{"side",{0,1,0},-.08,.07}};   // the crossbow: its stock behind the bow (34 cm wide, 3 cm tall: a straight stroke meets it as a wall)
    std::printf("%-9s %-5s %-5s %5s | %-6s | pen max/mean mm | through | step max / excess (vs weapon) mm | osc drawn (tracked) | height step rms mm drawn (tracked) | armed corr mm\n","weapon","face","press","m/s","build");
    double after_pen=0,after_excess=0,after_rel=0,after_pen_mean=0;unsigned after_through=0,after_osc_excess=0,before_through=0;double before_armed=0,after_armed=0;
    unsigned seed=1;
    if(trace) {const int wi=std::atoi(argv[1]),fi=std::atoi(argv[2]);const auto& w=weapons[wi];stroke(left,w,w.blade?sword_faces[fi]:w.st==pd::crossbow?crossbow_faces[fi]:gun_faces[fi],std::atof(argv[4]),std::atof(argv[3]),argc<6,1);return 0;}
    for(const auto& w:weapons) for(int fi=0;fi<2;++fi) {
        const Face& f=w.blade?sword_faces[fi]:w.st==pd::crossbow?crossbow_faces[fi]:gun_faces[fi];
        for(double press:{.03,.05}) for(double v:{.2,.5,1.}) {
            Metrics mm[2];
            for(int b=0;b<2;++b) mm[b]=stroke(left,w,f,v,press,b==1,seed);
            ++seed;
            for(int b=0;b<2;++b) std::printf("%-9s %-5s %4.0fcm %5.1f | %-6s | %6.1f / %5.1f | %7u | %6.1f / %4.1f (%4.1f) | %4u (%u) | %4.2f (%4.2f) | %6.1f\n",w.name,f.name,press*100,v,b?"after":"before",
                mm[b].pen_max,mm[b].pen_mean,mm[b].through,mm[b].step_max,mm[b].excess_max,mm[b].rel_excess_max,mm[b].osc,mm[b].osc_tracked,mm[b].h_rms,mm[b].h_rms_tracked,mm[b].armed_max);
            after_pen=std::max(after_pen,mm[1].pen_max);after_rel=std::max(after_rel,mm[1].rel_excess_max);after_pen_mean=std::max(after_pen_mean,mm[1].pen_mean);after_excess=std::max(after_excess,mm[1].excess_max);after_through+=mm[1].through;before_through+=mm[0].through;
            after_osc_excess=std::max(after_osc_excess,mm[1].osc>mm[1].osc_tracked?mm[1].osc-mm[1].osc_tracked:0u);
            before_armed=std::max(before_armed,mm[0].armed_max);after_armed=std::max(after_armed,mm[1].armed_max);
        }
    }
    double ev_pen=0,ev_fore=0,ev_step=0;
    {   // v1642 events
        const auto& sword=weapons[0];const auto& pistol=weapons[1];
        const auto touch=[&](const Weapon& w,Vec3 face,double x,bool armed) {   // the hand offset (along face) where it just touches at x
            d2vr::WorldTrackedPose grip{};grip.position={0,0,1.2};grip.basis={Vec3{1,0,0},Vec3{0,1,0},Vec3{0,0,1}};const auto F=d2vr::weapon_solid(grip,w.st,w.n);
            const Vec3 pn=r::palm_normal(left.palm,left.geometry);d2vr::WorldTrackedPose h=left.palm;h.basis=turn_basis(left.palm.basis,left.palm.basis[0],pn,Vec3{1,0,0},face*-1.);
            double lo=-.05,hi=.3;for(int k=0;k<40;++k) {const double m=(lo+hi)*.5;h.position=grip.position+Vec3{x,0,0}+face*m;
                d2vr::HwcCapsule c[d2vr::HwcSide::solid_max];const unsigned n=armed?r::solid_hand_capsules(left.geometry,h,nullptr,c):count_capsules(left,h,c);double g=1e9;
                for(unsigned i=0;i<n;++i) for(int j=0;j<=8;++j) g=std::min(g,F.field(c[i].a+(c[i].b-c[i].a)*(j/8.))-c[i].radius);(g>0?hi:lo)=m;}
            return hi;};
        const Vec3 Y{0,1,0},Z{0,0,1};
        const double ys=touch(sword,Y,.35,false),ya=touch(sword,Y,.35,true),yp=touch(pistol,Y,.15,false);
        struct Ev {const char* name;double seconds;const Weapon* w;Vec3 face;std::function<EventFrame(double)> at;bool legacy_before;};
        const double pi=3.14159265358979;
        const Ev evs[]={
            {"forearm pressed down on the blade edge",3.,&sword,Z,[&](double t) {const double z=.03-.05*(.5-.5*std::cos(2*pi*t/1.5));return EventFrame{{.35,.16,z},{.35,-.12,z},false};},false},
            {"armed (gun) hand strokes the sword",4.,&sword,Y,[&](double t) {const double x=.2+.3*(.5-.5*std::cos(2*pi*t/2.)),p=.03*(.5-.5*std::cos(2*pi*t/1.3));return EventFrame{{x,ya-p,0},{},true};},true},
            {"pistol side: the solid drops out 3 frames every 0.5 s",4.,&pistol,Y,[&](double t) {const double x=.1+.1*(.5-.5*std::cos(2*pi*t/2.));EventFrame e{{x,yp-.03,0},{},false};e.solid=t<.3 || std::fmod(t,.5)>.034;return e;},false},
            {"sword flat: the weapon frame jumps 2 cm for 10 frames",4.,&sword,Y,[&](double t) {const double x=.25+.15*(.5-.5*std::cos(2*pi*t/2.));EventFrame e{{x,ys-.03,0},{},false};if(std::fmod(t,.7)<.11) e.frame_shift={0,.02,.01};return e;},false},
            {"the sword swung down (0.6 m/s) onto the still forearm",3.,&sword,Z,[&](double t) {const double u=.5-.5*std::cos(2*pi*t/1.);return EventFrame{{.35,.16,0},{.35,-.12,0},false,true,{},{0,0,.10-.15*u}};},false},
            {"the sword pushed up into the upper arm by the elbow",3.,&sword,Z,[&](double t) {const double u=.5-.5*std::cos(2*pi*t/1.5);EventFrame e{{.1,.45,.3},{},false};e.weapon={0,0,-.03+.09*u};e.upper_a={.45,-.15,.08};e.upper_b={.45,.15,.08};return e;},false},
            {"sword flat: pushed 20 cm through and back",4.,&sword,Y,[&](double t) {const double p=.2*(.5-.5*std::cos(2*pi*t/2.));return EventFrame{{.35,ys-p,0},{},false};},false},
        };
        std::printf("\n%-55s | build  | hand pen mm | forearm pen mm | upper arm pen mm | step beyond tracked mm | corr max mm | weapon moved max mm | weapon step beyond tracked mm\n","event");
        for(const auto& e:evs) for(int b=0;b<2;++b) {
            if(b==0 && e.legacy_before) d2vr::HandWeaponContact::legacy_weapon_solid=true;
            EventMetrics m;
            if(b==0 && e.legacy_before) {   // the v1642 rule for an armed hand: the capsule (no field)
                d2vr::HandWeaponContact::field_forearm=false;d2vr::HandWeaponContact::field_budget=0;
                std::function<EventFrame(double)> f=e.at;   // run_event resets legacy_weapon_solid; emulate by passing no solid
                m=run_event(left,*e.w,e.face,e.seconds,[&](double t) {auto x=f(t);x.solid=false;return x;},false);
            } else m=run_event(left,*e.w,e.face,e.seconds,e.at,b==1);
            std::printf("%-55s | %-6s | %11.1f | %14.1f | %16.1f | %22.1f | %11.1f | %19.1f | %29.1f\n",e.name,b?"after":"before",m.pen_max,m.fore_pen_max,m.upper_pen_max,m.rel_excess_max,m.corr_max,m.weapon_corr_max,m.weapon_excess_max);
            if(b==1) {if(!std::strstr(e.name,"through")) ev_pen=std::max(ev_pen,m.pen_max);ev_fore=std::max({ev_fore,m.fore_pen_max,m.upper_pen_max});if(!std::strstr(e.name,"swung")) ev_step=std::max({ev_step,m.rel_excess_max,m.weapon_excess_max});}
        }
    }
    std::printf("update_solid cost with the field: mean %.1f us, max %.1f us\n",g_us_n?g_us_sum/g_us_n:0.,g_us_max);
    std::printf("after: penetration max %.1f mm, through %u (before %u), drawn step excess max %.1f mm, osc excess max %u, armed hand moved max %.1f mm (before %.1f)\n",
        after_pen,after_through,before_through,after_excess,after_osc_excess,after_armed,before_armed);
    check(after_through==0,"the free hand never crosses to the weapon's far side");
    std::printf("after: per-frame step beyond the tracked hand's, against the weapon: max %.1f mm; penetration mean max %.2f mm\n",after_rel,after_pen_mean);
    check(after_rel<=2.,"the drawn hand never steps more than 2 mm a frame beyond the tracked hand (against the weapon)");
    check(after_pen<8. && after_pen_mean<1.,"the drawn free hand stays out of the weapon (transient < 8 mm while the pace holds it, mean < 1 mm)");
    check(after_armed<.5,"the armed hand (the weapon) is never pushed by the bare hand");
    check(ev_fore<8.,"events: the forearm and upper arm stay out of the weapon (transient < 8 mm)");
    check(ev_pen<8.,"events: the hand stays out of the weapon (an armed hand, a solid that drops out, a frame jump; < 8 mm transient)");
    check(ev_step<=2.,"events: no event steps the drawn hand more than 2 mm a frame beyond the tracked hand");
    return failures?1:0;
}
