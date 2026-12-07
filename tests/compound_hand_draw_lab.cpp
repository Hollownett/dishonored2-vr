// Phase 2 lab (Bonelab feel: the drawn hand IS the compound hand body). Offline, no game. A body driven by the production compound law
// (hand_compound::drive_step with the target's velocity and spin fed forward, as HandBody::drive does for a compound) is stepped at the game's
// ~46 Hz dispatcher rate with +-15% jitter; the render thread draws it at 90 Hz through CompoundHandDraw (hand_visual_source.hpp).
// Checks:
//  (1) free air: a 1 Hz swing (1.6 m/s peak) with a wrist turn: the drawn hand stays on the controller and never steps more than 2 mm past the
//      controller's own step in a frame; orientation follows.
//  (2) contact: the controller pushes 5 cm into a table and strokes along it: the drawn hand stays at the surface (shallow), no pops.
//  (3) separation: the controller goes 40 cm through the table: separated within 0.15-0.25 s, the drawn hand glides to the controller in ~0.2 s with
//      no frame step over 30 mm, and rejoins once the body is back.
//  (4) fallback switching: the body vanishes for 0.5 s (a fault, a recreate) while the old layers draw 5 cm off: no pop either way.
//  (5) TrackedBlend: a one-frame 1.25 m tracked jump is absorbed; a 0.5 s tracking loss with the controller moved 0.3 m regains smoothly; a new
//      epoch resets at once.
// Run: build\check-one.cmd compound_hand_draw_lab
#include "../src/hand_visual_source.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <random>
namespace hc=d2vr::hand_compound;
using d2vr::Vec3;using d2vr::WorldTrackedPose;
namespace {
int failures=0;
void check(bool ok,const char* what,double v=0) {std::printf("%s %s (%.3f)\n",ok?"PASS":"FAIL",what,v);if(!ok) ++failures;}
WorldTrackedPose pose(Vec3 p,double yaw=0,double roll=0) {
    const hc::Quat qy{0,0,std::sin(yaw/2),std::cos(yaw/2)},qr{std::sin(roll/2),0,0,std::cos(roll/2)};
    WorldTrackedPose w;w.position=p;w.basis=hc::basis_of(hc::mul(qy,qr));return w;
}
double angle_between(const WorldTrackedPose& a,const WorldTrackedPose& b) {return hc::angle_of(hc::mul(hc::quat_from_basis(a.basis),hc::conj(hc::quat_from_basis(b.basis))));}

struct Body {Vec3 p{},v{},w{};hc::Quat q{};};
struct Result {double max_lag{},max_step_beyond{},max_angle{},deepest{},max_step{},glide_done_s{-1},separation_at{-1},rejoin_at{-1};unsigned separations{};bool sep_seen{};};

// One run: target(t), an optional floor at z=0 (the table), body vanishing between [gone0, gone1), fallback = target + fallback_off.
bool g_body_always=false;   // v1646: build/compound-body-always (the body + lead in free air too)
Result run(const std::function<WorldTrackedPose(double)>& target,double seconds,bool floor,bool lead=true,double gone0=1e9,double gone1=-1,Vec3 fallback_off={},
           double measure_from=.5,double yield0=1e9,double yield1=-1,int stale=0) {
    Result r;d2vr::CompoundHandDraw draw;std::mt19937 rng(7);std::uniform_real_distribution<double> jit(-.15,.15);
    const double frame=1./90,tick0=.0216;
    Body b;{const auto t0=target(0);b.p=t0.position;b.q=hc::quat_from_basis(t0.basis);}
    d2vr::CompoundTargetMotion motion;double next_tick=0,last_tick=0;
    WorldTrackedPose pub_target=target(0);double pub_time=0;d2vr::CompoundTargetMotion::Out pub_m{};   // the render publication the dispatcher reads
    std::optional<WorldTrackedPose> body_pose;std::uint64_t seq=0;double body_time=0;WorldTrackedPose prev_bp{};bool have_prev=false;Vec3 prev_bv{},body_vel{};
    WorldTrackedPose last_drawn{};Vec3 last_t{};bool have_last=false;
    const hc::DriveConfig cfg{};
    for(double t=0;t<seconds;t+=frame) {
        // the dispatcher ticks that fall before this render frame
        while(next_tick<=t) {
            const double dt=next_tick-last_tick;
            if(dt>0) {   // physics: integrate the body over the last interval with its written velocity; the table stops it
                b.p=b.p+b.v*dt;
                const double ang=d2vr::length(b.w)*dt;
                if(ang>1e-12) {const Vec3 ax=b.w*(1/d2vr::length(b.w));const hc::Quat dq{ax.x*std::sin(ang/2),ax.y*std::sin(ang/2),ax.z*std::sin(ang/2),std::cos(ang/2)};b.q=hc::mul(dq,b.q);}
                if(floor && b.p.z<0) {b.p.z=0;if(b.v.z<0) b.v.z=0;}
            }
            // read-back published at the tick
            WorldTrackedPose bp;bp.position=b.p;bp.basis=hc::basis_of(b.q);
            // v1645 (user: hands lag when walking/turning): stale=1 publishes the previous tick's physics pose stamped now (the game reads a pose
            // older than its read time)
            body_pose=stale && have_prev?prev_bp:bp;body_vel=stale && have_prev?prev_bv:b.v;prev_bp=bp;prev_bv=b.v;have_prev=true;++seq;body_time=next_tick;
            // HandBody::drive's compound law: the target carried to now by its age, its velocity and spin at the middle of the next interval fed forward
            WorldTrackedPose aim=pub_target;const double age=std::clamp(next_tick-pub_time,0.,.05),ahead=std::min(age+.5/90+.5*std::min(dt,1./30),.06);
            aim.position=aim.position+pub_m.velocity*age+pub_m.accel*(.5*age*age);
            const auto o=hc::drive_step(aim,pub_m.velocity+pub_m.accel*ahead,bp,b.p,b.v,b.w,std::max(dt,1e-3),cfg,0,pub_m.spin+pub_m.spin_accel*ahead);
            if(next_tick>=yield0 && next_tick<yield1) {b.v={};b.w={};}   // a yield: the drive holds the body where it is
            else if(o.valid) {b.v=o.linear;b.w=o.angular;}
            last_tick=next_tick;next_tick+=tick0*(1+jit(rng));
        }
        const auto T=target(t);pub_target=T;pub_time=t;pub_m=motion.step(1,t,T,1);
        d2vr::CompoundDrawInput in{};in.now=t;in.epoch=1;in.target=T;in.fallback=T;in.fallback.position=T.position+fallback_off;in.lead=lead;in.body_always=g_body_always;
        const bool gone=t>=gone0 && t<gone1;in.yield=t>=yield0 && t<yield1;
        in.body_ok=body_pose.has_value() && !gone;if(in.body_ok) {in.body=*body_pose;in.body_seq=seq;in.body_time=body_time;in.body_velocity=body_vel;}
        const auto out=draw.update(1,in);if(std::getenv("LAGDBG") && seq%40==0 && in.body_ok) std::printf("t %.2f lag %.4f\n",t,draw.read_lag(1));
        if(out.separation_began) {++r.separations;if(r.separation_at<0) r.separation_at=t;}
        if(out.separated) r.sep_seen=true;
        if(r.sep_seen && !out.separated && r.rejoin_at<0 && r.separation_at>=0) r.rejoin_at=t;
        if(r.separation_at>=0 && r.glide_done_s<0 && out.separated && d2vr::length(out.drawn.position-T.position)<.005) r.glide_done_s=t-r.separation_at;
        if(t>=measure_from) {
            r.max_lag=std::max(r.max_lag,d2vr::length(out.drawn.position-T.position));
            r.max_angle=std::max(r.max_angle,angle_between(out.drawn,T));
            if(floor) r.deepest=std::max(r.deepest,-out.drawn.position.z);
            if(have_last) {const double step=d2vr::length(out.drawn.position-last_drawn.position);
                r.max_step=std::max(r.max_step,step);r.max_step_beyond=std::max(r.max_step_beyond,step-d2vr::length(T.position-last_t));}
        }
        last_drawn=out.drawn;last_t=T.position;have_last=true;
    }
    return r;
}
}

int main() {
    const double pi=3.14159265358979323846;
    // (1) free air: 1 Hz, 0.25 m amplitude (1.57 m/s peak), the wrist rolling +-1 rad at 1 Hz
    const auto swing=[&](double t) {return pose({.4+.25*std::sin(2*pi*t),.2,1.2+.1*std::sin(2*pi*t*.5)},.3*std::sin(2*pi*t),std::sin(2*pi*t));};
    const auto f=run(swing,4,false);
    g_body_always=true;const auto fb=run(swing,4,false);const auto f0=run(swing,4,false,false);g_body_always=false;
    std::printf("free air: lag max %.1f mm (no lead %.1f mm), angle max %.2f deg (no lead %.2f), step beyond tracked max %.2f mm (no lead %.2f)\n",
        f.max_lag*1000,f0.max_lag*1000,f.max_angle*180/pi,f0.max_angle*180/pi,f.max_step_beyond*1000,f0.max_step_beyond*1000);
    check(f.max_lag<.015,"free air: the drawn hand within 15 mm of the controller at 1.6 m/s",f.max_lag*1000);
    check(f.max_angle<4*pi/180,"free air: the drawn orientation within 4 deg of the controller's (1 rad, 1 Hz wrist roll)",f.max_angle*180/pi);
    check(f.max_step_beyond<.002,"free air: no frame step more than 2 mm past the controller's own",f.max_step_beyond*1000);
    check(f.separations==0,"free air: no separation",f.separations);
    check(fb.max_lag<.015 && fb.max_lag<f0.max_lag,"body-always: the lead removes the tick of lag the plain interpolation has",f0.max_lag*1000);
    // (1b) v1645: walking 3 m/s with the swing, the read-back one physics tick older than its stamp: no lag (the draw measures the delay)
    const auto walk3=[&](double t) {auto p=swing(t);p.position.x+=3*t;return p;};
    const auto w3=run(walk3,4,false,true,1e9,-1,{},1.,1e9,-1,1);
    const auto w0=run(walk3,4,false,true,1e9,-1,{},1.,1e9,-1,0);
    std::printf("walking 3 m/s: lag max %.1f mm (stale read-back), %.1f mm (exact stamp), separations %u\n",w3.max_lag*1000,w0.max_lag*1000,w3.separations);
    check(w3.max_lag<.02,"walking 3 m/s with a one-tick-old read-back: the drawn hand within 20 mm of the controller",w3.max_lag*1000);
    check(w0.max_lag<.02,"walking 3 m/s, exact stamp: within 20 mm",w0.max_lag*1000);
    check(w3.separations==0,"walking: no separation",w3.separations);
    // v1645: back from a yield while walking 3 m/s with a one-tick-old read-back: the body rejoins (collision returns) within 1 s
    {const auto wy=run(walk3,5,false,true,1e9,-1,{},1.,1.5,1.8,1);
     std::printf("walking yield return: separations %u, rejoined at %.3f s, lag max %.1f mm\n",wy.separations,wy.rejoin_at,wy.max_lag*1000);
     check(wy.separations==0 || (wy.rejoin_at>0 && wy.rejoin_at<2.8),"walking: a hand back from a yield is collidable again within 1 s",wy.rejoin_at);}
    // (2) contact: down to 5 cm into the table at 0.3 m/s, then a stroke along it at 0.5 m/s, then up
    const auto press=[&](double t) {
        double z=.1;if(t>.5) z=.1-.3*(t-.5);if(z<-.05) z=-.05;
        double x=.4;if(t>1.5) x=.4+.5*std::min(t-1.5,1.);if(t>2.8) z=-.05+.3*(t-2.8);
        return pose({x,.2,std::min(z,.1)});};
    const auto c=run(press,3.5,true);
    std::printf("contact: deepest drawn %.1f mm, step beyond tracked max %.2f mm, step max %.2f mm\n",c.deepest*1000,c.max_step_beyond*1000,c.max_step*1000);
    check(c.deepest<.006,"contact: the drawn hand at most 6 mm into the table (the body at its surface, w -> 0 blocked)",c.deepest*1000);
    check(c.max_step<.012,"contact: no frame step over 12 mm (no pop entering, sliding or leaving)",c.max_step*1000);
    check(c.separations==0,"contact: 5 cm deep is no separation",c.separations);
    // (3) separation: 40 cm through the table at 1 m/s, held 1 s, back up
    const auto through=[&](double t) {double z=.1;if(t>.5) z=.1-1.*(t-.5);if(z<-.4) z=-.4;if(t>1.8) z=-.4+1.*(t-1.8);return pose({.4,.2,std::min(z,.1)});};
    const auto s=run(through,3.5,true);
    std::printf("separation: began %.3f s, glide %.3f s, rejoin %.3f s, step max %.1f mm\n",s.separation_at,s.glide_done_s,s.rejoin_at,s.max_step*1000);
    // the gap passes 0.30 m at z = -0.30 (t = 0.9 s, the body held at the table top z = 0)
    check(s.separations==1 && s.separation_at>=.9+.149 && s.separation_at<=.9+.25,"separation: one, 0.15 s after the gap passes 0.30 m",s.separation_at);
    check(s.glide_done_s>0 && s.glide_done_s<=.25,"separation: the drawn hand on the controller within 0.25 s",s.glide_done_s);
    check(s.max_step<.036,"separation: no frame step over 36 mm (a 0.4 m glide in 0.2 s, smoothstep: 3 m/s peak)",s.max_step*1000);
    check(s.rejoin_at>0,"separation: the body rejoins after the controller comes back",s.rejoin_at);
    // (4) fallback switching: body gone for 0.5 s while the old layers draw 5 cm off; the hand held still
    const auto still=[&](double) {return pose({.4,.2,1.});};
    const auto g=run(still,3,false,true,1.,1.5,{.05,0,0});
    std::printf("fallback: step max %.2f mm\n",g.max_step*1000);
    check(g.max_step<.008,"fallback switching: a 5 cm source change blends (no frame step over 8 mm)",g.max_step*1000);
    // (4b) a yield (an authored arm) while the controller moves 0.4 m: the body held behind; back from the yield the hand stays on the controller
    const auto walk=[&](double t) {return pose({.4+.4*std::clamp(t-1.,0.,1.),.2,1.});};
    const auto y=run(walk,4,false,true,1e9,-1,{},.5,.8,2.3);
    std::printf("yield return: off the controller max %.1f mm, step max %.2f mm, separations %u\n",y.max_lag*1000,y.max_step*1000,y.separations);
    check(y.max_lag<.02,"yield return: the hand is never drawn out to the body it left behind (max mm off the controller)",y.max_lag*1000);
    check(y.max_step<.008,"yield return: no frame step over 8 mm",y.max_step*1000);
    // (5) TrackedBlend
    {
        d2vr::TrackedBlend tb;const double dt=1./90;double max_step=0,first_step=0;d2vr::TrackedPose last{};bool have=false;
        for(int i=0;i<180;++i) {
            const double t=i*dt;d2vr::TrackedPose in{{.3+.2*t,1.,-.3},{0,0,0,1}};
            if(i==90) in.position.y+=1.25;   // one glitched frame
            const auto o=tb.step(1,true,in,t,1);
            if(have) {const double st=d2vr::length(o.pose.position-last.position);max_step=std::max(max_step,st);}
            last=o.pose;have=true;
        }
        check(max_step<.006,"TrackedBlend: a one-frame 1.25 m tracked jump never reaches the drawn pose (max step mm)",max_step*1000);
        d2vr::TrackedBlend lost;have=false;max_step=0;double end_gap=0;
        for(int i=0;i<200;++i) {
            const double t=i*dt;const bool tracked=!(i>=60 && i<105);
            const d2vr::TrackedPose in{{.3+(i>=60?.3:0.),1.,-.3},{0,0,0,1}};
            const auto o=lost.step(1,tracked,in,t,1);
            if(!tracked) continue;
            if(have) {const double st=d2vr::length(o.pose.position-last.position);if(i==105) first_step=st;max_step=std::max(max_step,st);}
            last=o.pose;have=true;end_gap=d2vr::length(o.pose.position-in.position);
        }
        std::printf("tracked regain: first step %.2f mm, max step %.2f mm, end gap %.3f mm\n",first_step*1000,max_step*1000,end_gap*1000);
        check(first_step<.005,"TrackedBlend: regain after a 0.5 s loss starts where the hand was (first step mm)",first_step*1000);
        check(max_step<.025,"TrackedBlend: the 0.3 m catch-up is a glide (max step mm)",max_step*1000);
        check(end_gap<.001,"TrackedBlend: back on the controller within ~1 s",end_gap*1000);
        d2vr::TrackedBlend ep;ep.step(0,true,{{0,0,0},{0,0,0,1}},0,1);
        const auto o=ep.step(0,true,{{1.5,0,0},{0,0,0,1}},dt,2);
        check(d2vr::length(o.pose.position-Vec3{1.5,0,0})<1e-9,"TrackedBlend: a new epoch (re-centre) resets at once",0);
    }
    std::printf("%s\n",failures?"FAILED":"ALL PASS");
    return failures?1:0;
}
