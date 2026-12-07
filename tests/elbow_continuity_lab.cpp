// 2026-12-05 (H5; user, headset v1641: "my forearm can jump from one point to another ... block my arm from jumping in such different
// directions"): the drawn right elbow (BodySolver on the real player rig) through hand paths that swing the elbow's swivel - a corner stroke,
// a fast reversal, a cross-body sweep, an overhead reach - at 90 Hz with +-10% frame jitter and +-0.5 mm hand noise. Per path: the largest
// per-frame elbow step, its excess over the hand's own step, and direction flips (consecutive elbow steps > 1 mm pointing apart) next to the
// hand's own flips. Before = body::legacy_elbow_continuity (no swivel block); after = the block (body_ik.hpp elbow_block).
#include "../src/body_ik.hpp"
#include "player_rig_fixture.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
#include <vector>

using namespace d2vr;
using namespace d2vr::body;

static Skeleton load(const std::vector<FixtureJoint>& joints) {
    Skeleton s;
    for(const auto& j:joints) {
        s.names.push_back(j.name);s.parent.push_back(j.parent);
        s.local.push_back({normalized({j.q[0],j.q[1],j.q[2],j.q[3]}),{j.t[0],j.t[1],j.t[2]}});
    }
    s.finish();return s;
}
struct Path {const char* name;double seconds;std::function<Vec3(double)> at;std::function<double(double)> roll{};};   // roll: palm turn about the fingers (rad)   // the right hand, eye-relative (x forward, y left, z up)
struct Metrics {double elbow_max{},excess_max{};unsigned flips{},hand_flips{};};

static Metrics run(const Skeleton& body,const Skeleton& left,const Skeleton& right,const Path& p,bool legacy,unsigned seed) {
    legacy_elbow_continuity=legacy;
    const double eye_height=1.75;BodySolver solver(body,left,right,{eye_height,1.55});
    const auto s3=body.find("center_spine03_jnt");
    const Quaternion bind_r=mul(body.bind[s3],right.bind[right.find("right_hand_attachment_jnt")]).q;
    const auto hand_rot=[&](Vec3 fingers,Vec3 palm) {return mul(frame_map({0,-1.,0},{0,0,-1},fingers,palm),bind_r);};
    const auto elbow=right.find("right_elbow_jnt");
    std::mt19937 rng(seed);std::uniform_real_distribution<double> noise(-.0005,.0005),jit(-.1,.1);
    Metrics m;Vec3 prev_e{},prev_h{},step_e{},step_h{};bool have=false,have_step=false;
    for(double t=0;t<p.seconds;) {
        const double dt=(1./90)*(1+jit(rng));t+=dt;
        Inputs in;in.eye={{0,0,0,1},{0,0,eye_height}};in.dt=dt;in.hand_valid[0]=false;
        const Vec3 h=in.eye.p+p.at(t)+Vec3{noise(rng),noise(rng),noise(rng)};
        const Vec3 fw=unit({1,0,-.35});const double ro=p.roll?p.roll(t):0.;const Vec3 palm=rotated(axis_angle(fw,ro),Vec3{0,1,0});
        in.hand[1]={hand_rot(fw,palm),h};in.grip[1]=.45;in.trigger[1]=.25;
        const auto out=solver.solve(in);const Vec3 e=out.arm[1][elbow].p;
        if(t<.3) {prev_e=e;prev_h=h;have=true;continue;}   // settle
        if(have) {
            const Vec3 se=e-prev_e,sh=h-prev_h;
            m.elbow_max=std::max(m.elbow_max,length(se)*1000);m.excess_max=std::max(m.excess_max,(length(se)-length(sh))*1000);
            if(have_step && length(se)>.001 && length(step_e)>.001 && dot(se,step_e)<0) ++m.flips;
            if(have_step && length(sh)>.001 && length(step_h)>.001 && dot(sh,step_h)<0) ++m.hand_flips;
            step_e=se;step_h=sh;have_step=true;
        }
        prev_e=e;prev_h=h;have=true;
    }
    legacy_elbow_continuity=false;
    return m;
}

int main() {
    const auto body=load(kFixtureBody),left=load(kFixtureLeftArm),right=load(kFixtureRightArm);
    const double pi=3.14159265358979;
    const auto lerp=[](Vec3 a,Vec3 b,double u) {return a+(b-a)*std::clamp(u,0.,1.);};
    const auto smooth=[](double u) {u=std::clamp(u,0.,1.);return u*u*(3-2*u);};
    const Path paths[]={
        // out to the right, then a sharp corner straight down (1 m/s legs)
        {"corner stroke",2.4,[&](double t) {const Vec3 a{.40,-.05,-.30},b{.40,-.45,-.30},c{.40,-.45,-.70};
            const double u=std::fmod(t,1.2);return u<.4?lerp(a,b,u/.4):u<.8?lerp(b,c,(u-.4)/.4):lerp(c,a,smooth((u-.8)/.4));}},
        // a fast reversal: side to side, 2.5 Hz, 20 cm (peak ~1.6 m/s)
        {"fast reversal",2.4,[&](double t) {return Vec3{.42,-.20+.10*std::sin(2*pi*2.5*t),-.35};}},
        // across the body to the left shoulder and back (the elbow swings over)
        {"cross-body sweep",3.0,[&](double t) {const double u=.5-.5*std::cos(2*pi*t/1.5);return Vec3{.35+.05*u,-.35+.65*u,-.35+.15*u};}},
        // from the hip up over the head and back
        {"overhead reach",3.0,[&](double t) {const double u=.5-.5*std::cos(2*pi*t/1.5);return Vec3{.20+.15*u,-.25,-.70+.95*u};}},
        // the wrist turned palm-in to palm-up and back in 0.15 s (a fast turn of the hand: the pole reads the palm)
        {"wrist flip",3.0,[&](double) {return Vec3{.40,-.22,-.35};},[&](double t) {const double u=std::fmod(t,1.);return pi*.5*(u<.15?smooth(u/.15):u<.5?1.:u<.65?1-smooth((u-.5)/.15):0.);}},
    };
    std::printf("%-18s | build  | elbow step max mm | excess over hand mm | elbow flips (hand flips)\n","path");
    double after_excess=0,before_excess=0;unsigned after_flips=0,before_flips=0;unsigned seed=7;
    for(const auto& p:paths) {
        const Metrics b=run(body,left,right,p,true,seed),a=run(body,left,right,p,false,seed);++seed;
        std::printf("%-18s | before | %17.1f | %19.1f | %4u (%u)\n",p.name,b.elbow_max,b.excess_max,b.flips,b.hand_flips);
        std::printf("%-18s | after  | %17.1f | %19.1f | %4u (%u)\n",p.name,a.elbow_max,a.excess_max,a.flips,a.hand_flips);
        after_excess=std::max(after_excess,a.excess_max);before_excess=std::max(before_excess,b.excess_max);after_flips+=a.flips;before_flips+=b.flips;
    }
    bool ok=true;
    const auto check=[&](bool c,const char* what) {std::printf("%s %s\n",c?"PASS":"FAIL",what);ok=ok&&c;};
    check(after_excess<=before_excess+.5,"the elbow never steps further past the hand than before");
    check(after_flips<=before_flips,"no more elbow direction flips than before");
    return ok?0:1;
}
