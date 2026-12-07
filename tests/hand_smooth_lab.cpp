// 2026-12-05 lab (user, headset v1639: "the hand jumps from point to point ... when I align hand in hand the finger animation is very choppy and
// jumping ... fingers also quite trembling"). Offline, no game, the player's real rig.
// (A) Fingers, hand in hand: dxgi_probe.cpp's per-frame free-hand finger chain for both hands (HandWeaponContact::update_solid with the solid hand
//     capsules at last frame's drawn turns -> per side add_other_hand_shapes -> finger_contact -> finger_turns_of_angles -> FingerPoseFilter::step_split
//     -> put_out), palms pressed together and slid slowly, at 90 Hz. The finger chain's step is `fdt`: before = GetTickCount64 deltas (15.625 ms quanta:
//     a 90 Hz frame reads 0 or 15/16 ms, measured on this machine with timeBeginPeriod(1)), after = the frame's real interval.
//     Metrics over all 15 joints of both hands: the largest per-frame joint step (deg), the RMS of the per-frame step's change (deg, the chop), the
//     share of frames whose drawn fingers froze while their target moved.
// (B) The drawn hand at a surface with the hand body on (hand_visual_source.hpp, B15): the controller strokes a table top, over its edge and down
//     its side and back (a slow 'stroke of an angle'), at 90 Hz render; the hand body is a 5 cm sphere stepped by the game's dispatcher at ~46 Hz
//     (the user's status: dt_s 0.0216) with +-15% jitter, kept out of the table, chasing the controller with the servo's speed limits. Contact
//     signals as the game has them (the clamp's per-frame contact, the drive's shortfall). Metrics on the DRAWN hand: largest per-frame step (mm),
//     RMS of the per-frame step change (mm, the judder), the source switches.
// (C) The hand clamp alone (the drawn pose when the body is not elected): the same stroke with an open hand, casts answered by an emulated game
//     thread every 1 or 2 render frames; before = the clamp's output, after = ClampDrawEase. Metrics as (B), the largest per-frame step over the
//     controller's own, and the palm sphere's deepest point in the table (must not grow).
// (A) also reports the palms' per-frame step change after the hand pair contact (HandWeaponContact::update_solid, solid_turn_rate).
// Run: build\check-one.cmd hand_smooth_lab
#include "../src/hand_pair_collision.hpp"
#include "../src/full_body_driver.hpp"
#include "../src/hand_bind.hpp"
#include "../src/hand_visual_source.hpp"
#include "../src/hand_clamp_feed.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
namespace r=d2vr::rig;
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
// The rotation taking frame (a0,a1) to (b0,b1) (each pair orthonormalised), applied to a basis.
std::array<Vec3,3> turn_basis(const std::array<Vec3,3>& basis,Vec3 a0,Vec3 a1,Vec3 b0,Vec3 b1) {
    const auto frame=[](Vec3 x,Vec3 y) {x=d2vr::unit(x);y=d2vr::unit(y-x*d2vr::dot(y,x));return std::array<Vec3,3>{x,y,d2vr::cross(x,y)};};
    const auto A=frame(a0,a1),B=frame(b0,b1);
    std::array<Vec3,3> out{};
    for(unsigned i=0;i<3;++i) {const Vec3 v=basis[i];out[i]=B[0]*d2vr::dot(v,A[0])+B[1]*d2vr::dot(v,A[1])+B[2]*d2vr::dot(v,A[2]);}
    return out;
}
struct Chop {double max_step{},rms_change{},frozen_share{},palm_rms_mm{},palm_max_excess_mm{};};
// (A) one run of the hand-in-hand finger chain; quantized: fdt from GetTickCount64-style 15.625 ms ticks.
Chop fingers_hand_in_hand(const Hand& right,const Hand& left,bool quantized,bool capped,double seconds=6) {
    const double frame=1./90;
    // the right palm faces the left palm: left's palm normal turned onto -right's, forward axes together
    const Vec3 nr=r::palm_normal(right.palm,right.geometry),nl=r::palm_normal(left.palm,left.geometry);
    d2vr::WorldTrackedPose rp=right.palm,lp=left.palm;
    lp.basis=turn_basis(left.palm.basis,left.palm.basis[0],nl,right.palm.basis[0],nr*-1.);
    const Hand* hands[2]{&left,&right};
    r::FingerIkState ik[2]{};r::FingerPoseFilter filter[2]{};r::FingerAngles last[2]{};bool last_valid[2]{};
    d2vr::HandWeaponContact hwc;Vec3 prev_palm[2]{};
    const std::array<float,5> wants{.15f,.3f,.3f,.3f,.3f};   // a relaxed open hand (touch_rest .3)
    std::vector<std::array<float,30>> drawn;std::vector<std::array<float,30>> targets;
    std::uint64_t last_tick=0;double last_t=-1;std::vector<Vec3> palms[2],raw_palm[2];
    for(int i=0;i<static_cast<int>(seconds*90);++i) {
        const double t=i*frame;
        // the palms close from 6 cm apart to pressed 1.5 cm in over 1.5 s, then slide 3 cm side to side and 2 cm along at 0.4 Hz, pressing 1-2.5 cm
        const double press=t<1.5?.06-.075*(t/1.5):-.015-.0075*std::sin(t*2.1);
        const Vec3 slide=right.palm.basis[0]*(.02*std::sin(t*2.5))+d2vr::cross(nr,right.palm.basis[0])*(.03*std::sin(t*1.7));
        d2vr::WorldTrackedPose g[2]{lp,rp};
        g[1].position=right.palm.position+slide*.5;
        g[0].position=right.palm.position+nr*(.045+press)-slide*.5;   // .045: the two palm frames' skin to skin distance at rest (palm frames sit inside the hands)
        // (render) the hand pair contact on the uncorrected palms with last frame's drawn fingers
        d2vr::HwcSide hs[2]{};
        for(unsigned s=0;s<2;++s) {
            hs[s].tracked=true;hs[s].part[0]={g[s].position,g[s].position,.045};
            const Vec3 v=i?(g[s].position-prev_palm[s])*(1/frame):Vec3{};prev_palm[s]=g[s].position;hs[s].vel[0]=hs[s].vel[1]=v;
            hs[s].solid_n=r::solid_hand_capsules(hands[s]->geometry,g[s],last_valid[s]?&last[s]:nullptr,hs[s].solid);
        }
        const auto pair=hwc.update_solid(hs,frame,true);
        for(unsigned s=0;s<2;++s) {raw_palm[s].push_back(g[s].position);g[s].position=g[s].position+pair.correction[s];palms[s].push_back(g[s].position);}
        // (finger IK) fdt as dxgi_probe.cpp computes it
        const std::uint64_t tick=static_cast<std::uint64_t>(std::floor((t+1000.)/.015625))*15625/1000;   // ms, 15.625 ms quanta
        double fdt;
        if(quantized) {fdt=last_tick && tick>last_tick?std::min((tick-last_tick)/1000.,.1):0.;last_tick=tick;}
        else {fdt=last_t>=0?std::min(t-last_t,.1):0.;last_t=t;}
        std::array<float,30> row{},trow{};
        for(unsigned s=0;s<2;++s) {
            const unsigned o=s^1u;
            std::array<r::HeldShape,r::max_contact_shapes> shapes{};std::array<const char*,r::max_contact_shapes> kinds{};
            const unsigned count=r::add_other_hand_shapes(hands[o]->geometry,g[o],last_valid[o]?&last[o]:nullptr,nullptr,g[s].position,shapes.data(),kinds.data(),0,r::max_contact_shapes);
            const auto& geo=hands[s]->geometry;
            const auto contact=r::finger_contact(geo,g[s],shapes.data(),count,fdt,ik[s],1.f,r::finger_free_budget(ik[s].speed,5),&wants,true,r::finger_open_lag(geo,.005),true,r::finger_ik_close_tau,true);
            const auto turn=r::finger_turns_of_angles(geo,contact,r::finger_want_angles(contact,wants));
            const auto free_c=r::free_curls();
            const auto own=r::finger_turns_of_angles(geo,free_c,r::finger_want_angles(free_c,wants));
            filter[s].step_split(turn,own,fdt,r::finger_pose_smooth_time,r::finger_pose_close_time,r::finger_pose_max_rate,r::finger_pose_env_time);
            filter[s].put_out(geo,g[s],shapes.data(),count,turn,0x1fu,capped && fdt>0?r::finger_put_out_max_rate*fdt:0.);
            last[s]=filter[s].turn;last_valid[s]=true;
            for(unsigned f=0;f<5;++f) for(unsigned j=0;j<3;++j) {row[s*15+f*3+j]=filter[s].turn[f][j];trow[s*15+f*3+j]=turn[f][j];}
        }
        drawn.push_back(row);targets.push_back(trow);
    }
    Chop c{};double sum=0;unsigned n=0,frozen=0,moving=0;
    const double deg=180/3.14159265358979323846;
    for(std::size_t i=std::size_t(1.6*90);i+1<drawn.size();++i) {
        bool any_move=false,any_target=false;
        for(unsigned k=0;k<30;++k) {
            const double a=drawn[i][k]-drawn[i-1][k],b=drawn[i+1][k]-drawn[i][k];
            c.max_step=std::max(c.max_step,std::abs(b)*deg);
            sum+=(b-a)*(b-a)*deg*deg;++n;
            any_move=any_move || std::abs(b)>1e-5;any_target=any_target || std::abs(drawn[i+1][k]-targets[i+1][k])>.01;
        }
        if(any_target) {++moving;if(!any_move) ++frozen;}
    }
    c.rms_change=n?std::sqrt(sum/n):0;c.frozen_share=moving?static_cast<double>(frozen)/moving:0;
    {double ps=0;unsigned pn=0;for(unsigned s=0;s<2;++s) for(std::size_t i=std::size_t(1.6*90);i+1<palms[s].size();++i) {
        const Vec3 a=palms[s][i]-palms[s][i-1],b=palms[s][i+1]-palms[s][i];ps+=d2vr::dot(b-a,b-a)*1e6;++pn;
        c.palm_max_excess_mm=std::max(c.palm_max_excess_mm,(d2vr::length(b)-d2vr::length(raw_palm[s][i+1]-raw_palm[s][i]))*1000);}
     c.palm_rms_mm=pn?std::sqrt(ps/pn):0;}
    return c;
}

// (B) ---------------------------------------------------------------------------------------------------------------------------------------------
// The table: z <= 1.0, x <= 0.6 (its edge runs along y at x = 0.6). The body sphere (5 cm) is kept out of it; the clamp output is the palm kept out.
struct Table {
    double top=1.0,edge=.6;
    Vec3 out_of(Vec3 p,double r) const {   // the nearest point at distance >= r from the box (x<=edge, z<=top)
        const Vec3 c{std::min(p.x,edge),p.y,std::min(p.z,top)};Vec3 d=p-c;double l=d2vr::length(d);
        if(l>=r) return p;
        if(l<1e-9) {   // inside: out through the nearer face
            if(edge-p.x<top-p.z) return {edge+r,p.y,p.z};
            return {p.x,p.y,top+r};
        }
        return c+d*(r/l);
    }
    double gap(Vec3 p,double r) const {const Vec3 c{std::min(p.x,edge),p.y,std::min(p.z,top)};return d2vr::length(p-c)-r;}
};
// the controller: slides along the table top toward its edge pressing 3 cm in, strokes over the edge and down its side, and back (0.12 m/s)
Vec3 stroke(double t) {
    const double u=std::fmod(t,8.)/8.;const double s=u<.5?u*2:2-u*2;   // 0..1..0
    const double a=s*3.14159265358979323846*.5;   // the angle around the edge: 0 on the top, 90 deg down the side
    const double press=.03,r=.05;
    const Vec3 centre{.6,0,1.0};
    const double reach=r-press;   // the controller's distance from the edge line (inside the rounded edge by `press`)
    const double along=(1-std::min(1.,s*4))*.15;   // first slides 15 cm along the top to the edge
    return centre+Vec3{std::sin(a)*reach-along,.05*std::sin(t*.9),std::cos(a)*reach};
}
struct Smooth {double max_step_mm{},rms_change_mm{};unsigned switches{};};
Smooth hand_at_table(bool legacy,double hz=90,double tick=.0216,double seconds=16) {
    d2vr::HandVisualSource::legacy_physics_rate=legacy;
    d2vr::HandVisualSource src;const Table table;
    const double frame=1/hz;double next_tick=0,tick_jitter=0;std::uint64_t seq=0;
    Vec3 body=stroke(0)+Vec3{0,0,.1};std::optional<d2vr::WorldTrackedPose> published;
    std::uint64_t rng=0x9e3779b97f4a7c15ull;const auto uniform=[&] {rng^=rng<<13;rng^=rng>>7;rng^=rng<<17;return static_cast<double>(rng>>11)*(1./9007199254740992.);};
    bool body_contact=false;unsigned short_ticks=0;Vec3 target_at_tick=stroke(0);
    std::vector<Vec3> drawn;unsigned switches=0;d2vr::VisualSource last_source=d2vr::VisualSource::clamp;
    for(int i=0;i<static_cast<int>(seconds*hz);++i) {
        const double t=i*frame;
        const Vec3 controller=stroke(t)+Vec3{(uniform()-.5)*.0008,(uniform()-.5)*.0008,(uniform()-.5)*.0008};   // tracking noise 0.4 mm
        // the game thread: physics ticks at ~46 Hz (+-15%), each reading the last published target (one render frame old at most)
        while(next_tick<=t) {
            const Vec3 target=target_at_tick;const Vec3 want=target-body;const double dtk=tick*(1+tick_jitter);
            Vec3 v=want*18.;const double sp=d2vr::length(v);if(sp>10) v=v*(10/sp);   // the servo's gain and speed cap
            const Vec3 free_step=body+v*dtk;const Vec3 solved=table.out_of(free_step,.05);
            // the solver's contact: a resting sphere driven into a face settles 0.5-2 mm deep and is pushed back each tick (Havok's slop)
            const Vec3 jitter=table.gap(free_step,.05)<0?Vec3{0,0,0}+(solved-free_step)*(.05*(uniform()-.5)):Vec3{};
            const double achieved=d2vr::length(solved-body),asked=d2vr::length(free_step-body);
            short_ticks=asked>1e-4 && achieved<.75*asked?short_ticks+1:0;body_contact=short_ticks>=2;
            body=solved+jitter;published=d2vr::WorldTrackedPose{body,{{{1,0,0},{0,1,0},{0,0,1}}}};++seq;
            tick_jitter=(uniform()-.5)*.3;next_tick+=tick*(1+tick_jitter);
        }
        target_at_tick=controller;
        const Vec3 clamp=table.out_of(controller,.05);
        d2vr::VisualInput in{};in.now=t;in.body_ready=published.has_value();in.body=published;in.body_seq=seq;
        in.clamp={clamp,{{{1,0,0},{0,1,0},{0,0,1}}}};in.controller={controller,{{{1,0,0},{0,1,0},{0,0,1}}}};
        in.clamp_contact=table.gap(controller,.05)<0;in.body_contact=body_contact;in.world_hit_near=table.gap(body,.05)<.08;
        const auto out=src.update(0,in);
        if(i && out.source!=last_source) ++switches;last_source=out.source;
        drawn.push_back(out.drawn.position);
    }
    d2vr::HandVisualSource::legacy_physics_rate=false;
    Smooth m{};double sum=0;unsigned n=0;
    for(std::size_t i=std::size_t(hz)+1;i+1<drawn.size();++i) {
        const Vec3 a=drawn[i]-drawn[i-1],b=drawn[i+1]-drawn[i];
        m.max_step_mm=std::max(m.max_step_mm,d2vr::length(b)*1000);
        sum+=d2vr::dot(b-a,b-a)*1e6;++n;
    }
    m.rms_change_mm=n?std::sqrt(sum/n):0;m.switches=switches;
    return m;
}
// (C) ---------------------------------------------------------------------------------------------------------------------------------------------
// The hand clamp alone (hand_clamp.hpp: the drawn pose whenever the body is not elected, 2/3 of the user's frames): an open hand, palm down, strokes
// a table's top, over its edge and down its side and back, pressing 3 cm in; its casts answered by an emulated game thread (the render post
// overwrites each slot's request, a scope casts what it finds every `per` render frames, the last completion is read with its id), as dxgi_probe.cpp.
struct Box {Vec3 lo,hi;std::uintptr_t entity;};
Vec3 closest(const Box& b,Vec3 p) {return {std::clamp(p.x,b.lo.x,b.hi.x),std::clamp(p.y,b.lo.y,b.hi.y),std::clamp(p.z,b.lo.z,b.hi.z)};}
std::optional<d2vr::ClampHit> box_cast(const Box& b,Vec3 from,Vec3 to,double r) {   // as tests/weapon_contact_lab.cpp World::cast (one box)
    const Vec3 d=to-from;
    const auto f=[&](double t) {const Vec3 p=from+d*t;return d2vr::length(p-closest(b,p))-r;};
    if(f(0)<=0) {
        const Vec3 c=closest(b,from);Vec3 n=from-c;
        if(d2vr::length(n)<1e-9) {
            const double depth[6]{from.x-b.lo.x,b.hi.x-from.x,from.y-b.lo.y,b.hi.y-from.y,from.z-b.lo.z,b.hi.z-from.z};
            const Vec3 normal[6]{{-1,0,0},{1,0,0},{0,-1,0},{0,1,0},{0,0,-1},{0,0,1}};
            n=normal[std::min_element(depth,depth+6)-depth];
        } else n=n*(1/d2vr::length(n));
        return d2vr::ClampHit{c,n,b.entity,1,true,true,d2vr::BodyClass::world};
    }
    double lo=0,hi=1;const double g=(std::sqrt(5.)-1)/2;
    double x1=hi-g*(hi-lo),x2=lo+g*(hi-lo),f1=f(x1),f2=f(x2);
    for(int i=0;i<90;++i) {if(f1<f2) {hi=x2;x2=x1;f2=f1;x1=hi-g*(hi-lo);f1=f(x1);} else {lo=x1;x1=x2;f1=f2;x2=lo+g*(hi-lo);f2=f(x2);}}
    double tmin=(lo+hi)*.5;if(f(1)<f(tmin)) tmin=1;
    if(f(tmin)>0) return std::nullopt;
    double a=0,c=tmin;for(int i=0;i<64;++i) {const double m=(a+c)*.5;if(f(m)>0) a=m;else c=m;}
    const Vec3 centre=from+d*c,point=closest(b,centre);Vec3 n=centre-point;
    n=d2vr::length(n)>1e-9?n*(1/d2vr::length(n)):d*(-1/d2vr::length(d));
    return d2vr::ClampHit{point,n,b.entity,1,false,true,d2vr::BodyClass::world};
}
struct Clamped {double max_excess_mm{},rms_change_mm{},max_step_mm{},deepest_mm{};unsigned contact{};};
Clamped clamp_at_table(double hz,unsigned per,double speed_scale=1,bool ease_on=false) {
    const Box table{{-1,-1,0},{.6,1,1.0},7};
    d2vr::HandClamp clamp;d2vr::HandMotion motion;d2vr::ClampDrawEase ease;
    std::array<d2vr::ClampProbe,d2vr::ClampInput::hand_capacity> hand{};std::size_t hand_count=0;
    for(const d2vr::ClampProbe p:{d2vr::ClampProbe{{0,0,0},.04},d2vr::ClampProbe{{.05,0,0},.03},d2vr::ClampProbe{{.1,0,0},.02},d2vr::ClampProbe{{.1,.025,0},.02},
                                  d2vr::ClampProbe{{.1,-.025,0},.02},d2vr::ClampProbe{{.04,.045,-.02},.02}}) hand[hand_count++]=p;
    d2vr::ClampProbe tip=d2vr::default_clamp_tip(),wall_tip=d2vr::default_clamp_wall_tip();
    struct Slot {d2vr::ClampSweep req{};std::uint64_t req_id{};std::uint64_t ans_id{};std::optional<d2vr::ClampHit> hit;} slots[4];
    d2vr::ClampOutput last{};bool have=false;std::vector<Vec3> drawn,ctrl;unsigned contact_frames=0;
    const double step=1/hz;
    for(int k=0;k<static_cast<int>(16*hz);++k) {
        const double t=k*step;
        // the controller: palm down, fingers toward +x (over the edge), the stroke of (B) at the palm
        const Vec3 p=stroke(t*speed_scale)+Vec3{0,0,.12*std::max(0.,1-t)};   // lowered onto the table over the first second
        d2vr::WorldTrackedPose target{p,{{{1,0,0},{0,1,0},{0,0,1}}}};
        // the game thread: every `per` frames it casts each slot's latest request
        if(k%per==0) for(auto& s:slots) if(s.req_id) {s.hit=s.req.valid?box_cast(table,s.req.from,s.req.to,s.req.radius):std::nullopt;s.ans_id=s.req_id;}
        d2vr::ClampInput in{};in.now=t;in.epoch=1;in.root=d2vr::level_frame({0,0,1.6},{1,0,0});in.target=target;in.chest={0,0,1.25};in.post=true;in.tip_enabled=true;
        in.strict_answers=true;motion.sample(p,t);
        tip=d2vr::leading_probe(hand,target,motion.velocity(),tip);wall_tip=d2vr::wall_leading_probe(hand,target,motion.velocity(),wall_tip);
        in.hand=hand;in.hand_count=hand_count;in.tip=tip;in.wall_tip=wall_tip;
        if(have) {for(unsigned i=0;i<4;++i) in.answer_ids[i]=slots[i].ans_id;in.palm_hit=slots[0].hit;in.tip_hit=slots[1].hit;in.wall_tip_hit=slots[2].hit;in.exclude_hit=slots[3].hit;}
        last=clamp.update(0,in);have=true;
        const d2vr::ClampSweep* sw[4]{&last.palm_sweep,&last.tip_sweep,&last.wall_tip_sweep,&last.exclude_sweep};
        for(unsigned i=0;i<4;++i) if(sw[i]->valid) {slots[i].req=*sw[i];slots[i].req_id=last.request_ids[i];}
        clamp.note_drawn(0,in.root,last.drawn.position);
        const Vec3 shown=ease_on?ease.step(0,last.valid && last.state!=d2vr::ClampState::released && !last.reacquired,clamp,target,last.drawn.position,step):last.drawn.position;
        drawn.push_back(shown);ctrl.push_back(p);if(last.state==d2vr::ClampState::contact) ++contact_frames;
    }
    Clamped m{};double sum=0;unsigned n=0;
    for(std::size_t i=std::size_t(hz)+1;i+1<drawn.size();++i) {
        const Vec3 a=drawn[i]-drawn[i-1],b=drawn[i+1]-drawn[i];
        m.max_step_mm=std::max(m.max_step_mm,d2vr::length(b)*1000);
        m.max_excess_mm=std::max(m.max_excess_mm,(d2vr::length(b)-d2vr::length(ctrl[i+1]-ctrl[i]))*1000);
        sum+=d2vr::dot(b-a,b-a)*1e6;++n;
    }
    m.rms_change_mm=n?std::sqrt(sum/n):0;m.contact=contact_frames;
    for(std::size_t i=std::size_t(hz);i<drawn.size();++i) {const auto& q=drawn[i];m.deepest_mm=std::max(m.deepest_mm,(.04-d2vr::length(q-closest(table,q)))*1000);}
    return m;
}
}
int main() {
    const Hand right=real_hand(true),left=real_hand(false);
    std::printf("(A) fingers, hand in hand, 90 Hz                          max joint step  RMS step change  frozen frames\n");
    const auto before=fingers_hand_in_hand(right,left,true,false),dt_only=fingers_hand_in_hand(right,left,false,false),
               cap_only=fingers_hand_in_hand(right,left,true,true),after=fingers_hand_in_hand(right,left,false,true);
    std::printf("  before (fdt = GetTickCount64 deltas, put-out at once)  %6.2f deg      %6.3f deg       %5.1f%%\n",before.max_step,before.rms_change,before.frozen_share*100);
    std::printf("  real frame dt only                                     %6.2f deg      %6.3f deg       %5.1f%%\n",dt_only.max_step,dt_only.rms_change,dt_only.frozen_share*100);
    std::printf("  put-out step cap only                                  %6.2f deg      %6.3f deg       %5.1f%%\n",cap_only.max_step,cap_only.rms_change,cap_only.frozen_share*100);
    std::printf("  after  (real frame dt + put-out cap)                   %6.2f deg      %6.3f deg       %5.1f%%\n",after.max_step,after.rms_change,after.frozen_share*100);
    check(after.max_step<=r::finger_put_out_max_rate/90*57.3+4.,"(A) no finger joint moves more than the put-out cap (+ the spring) in a frame");
    std::printf("  palms (the pair contact): RMS step change before %.3f mm after %.3f mm, max step over the controller's %.2f / %.2f mm",before.palm_rms_mm,after.palm_rms_mm,before.palm_max_excess_mm,after.palm_max_excess_mm);std::puts("");
    check(after.frozen_share<.02,"(A) no frozen finger frames with the real frame interval");
    check(after.rms_change<before.rms_change*.7,"(A) the per-frame finger chop falls by 30% or more");
    std::printf("(B) the drawn hand stroking a table edge with the hand body (90 Hz render, ~46 Hz physics)   max step  RMS step change  source switches\n");
    for(const double hz:{72.,90.,120.}) {
        const auto b=hand_at_table(true,hz),a=hand_at_table(false,hz);
        std::printf("  %3.0f Hz before (the body drawn at its tick)                  %6.2f mm   %6.3f mm      %u\n",hz,b.max_step_mm,b.rms_change_mm,b.switches);
        std::printf("  %3.0f Hz after  (the body interpolated at render rate)        %6.2f mm   %6.3f mm      %u\n",hz,a.max_step_mm,a.rms_change_mm,a.switches);
        check(a.rms_change_mm<b.rms_change_mm*.6,"(B) the drawn hand's judder falls by 40% or more");
        check(a.max_step_mm<=b.max_step_mm+.5,"(B) no larger single step");
    }
    std::printf("(C) the clamp alone, an open hand stroking the table edge    max step  max step over the controller's  RMS step change\n");
    for(const unsigned per:{1u,2u}) for(const double sp:{1.,3.}) for(const bool on:{false,true}) {const auto c=clamp_at_table(90,per,sp,on);
        std::printf("  %s casts every %u frame(s), speed x%.0f            %6.2f mm   %6.2f mm                       %6.3f mm   (palm sphere deepest %.1f mm)\n",on?"after ":"before",per,sp,c.max_step_mm,c.max_excess_mm,c.rms_change_mm,c.deepest_mm);
        if(on) {const auto b=clamp_at_table(90,per,sp,false);
            check(c.rms_change_mm<b.rms_change_mm*.75 && c.max_excess_mm<b.max_excess_mm,"(C) the eased clamp draw glides where it stepped");
            check(c.deepest_mm<=b.deepest_mm+.5,"(C) and goes no deeper into the table");}}
    std::printf(failures?"hand_smooth_lab FAILED %d\n":"hand_smooth_lab ok\n",failures);
    return failures?1:0;
}
