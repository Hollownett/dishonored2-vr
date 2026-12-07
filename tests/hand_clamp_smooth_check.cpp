// The drawn hand never jumps in a concave corner: its per-frame displacement stays within the controller's own plus a small epsilon.
// (The Rig/World below are the hand_clamp_check fake: closest-hit sphere casts answered one frame late.)
#define D2VR_HAND_CLAMP_CONTRACT(ok) do{if(!(ok)){std::printf("contract break\n");std::exit(1);}}while(0)
#include "hand_reach.hpp"
#include "hand_clamp.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
using namespace d2vr;
constexpr double dt=1./90;static const int TM=atoi(getenv("TM")?getenv("TM"):"0"),TP=atoi(getenv("TP")?getenv("TP"):"2");static const double TS=atof(getenv("TS")?getenv("TS"):"0.5");
static WorldTrackedPose pose_at(Vec3 p) {return {p,{{{1,0,0},{0,1,0},{0,0,1}}}};}
// Walls x=1 (normal -x) and y=1 (normal -y); no floor.
static std::optional<ClampHit> cast(const ClampSweep& s) {
    if(!s.valid) return std::nullopt;
    std::optional<ClampHit> best;double best_t=2,deepest=1e9;
    const Vec3 pts[2]{{1,0,0},{0,1,0}},ns[2]{{-1,0,0},{0,-1,0}};
    for(int i=0;i<2;++i) {
        const double s0=dot(s.from-pts[i],ns[i]),s1=dot(s.to-pts[i],ns[i]);
        if(s0<s.radius) {if(s0<deepest) {deepest=s0;best_t=-1;best=ClampHit{s.from-ns[i]*s0,ns[i],std::uintptr_t(7+i),3,true};}continue;}
        if(s1>=s.radius || best_t<0) continue;
        const double t=(s0-s.radius)/(s0-s1);
        if(t<best_t) {best_t=t;best=ClampHit{s.from+(s.to-s.from)*t-ns[i]*s.radius,ns[i],std::uintptr_t(7+i),3,false};}
    }
    return best;
}
int main() {
    int fails=0;
    for(int mode=0;mode<3;++mode) for(const double speed:{.5,1.5,3.}) for(int path=0;path<3;++path) {
        HandClamp clamp;const auto root=level_frame({0,0,0},{1,0,0});
        ClampOutput last{};bool have=false;unsigned frame=0;Vec3 prev_t{},prev_d{};double worst=0;
        // path 0: into the corner, across it along the diagonal normal, and out; 1: slide x then y inside the walls; 2: oscillate between the two walls
        const auto target_at=[&](double t)->Vec3 {
            const double u=t*speed;
            if(path==0) return {std::min(.5+u,1.15),std::min(.5+u,1.15),.5};   // into the corner, then pressed (15 cm deep: inside the snap-back gap)
            if(path==1) return {1.15,std::min(.3+u,1.15),.5};
            {const double s=.5-.5*std::cos(u*6);return {.7+.45*s,.7+.45*(1-s),.5};}
        };
        for(int i=0;i<150;++i) {
            const Vec3 target=target_at(i*dt);
            ClampInput in{};in.now=i*dt;in.epoch=1;in.root=root;in.target=pose_at(target);in.chest={0,0,1};in.post=mode==0||((frame&1u)==unsigned(mode-1));
            if(have) {const auto h=cast(last.palm_sweep);if(last.state==ClampState::released) in.chest_hit=h;else in.palm_hit=h;}
            last=clamp.update(0,in);have=true;++frame;clamp.note_drawn(0,root,last.drawn.position);
            if(i>12) {
                const double d=length(last.drawn.position-prev_d)-length(target-prev_t);
                // the controller moved d_c; the hand may not move more than that plus the catch-up rate (plane normals are static: the projection is 1-Lipschitz)
                worst=std::max(worst,d);
                if(getenv("TRACE")&&false&&mode==TM&&speed==TS&&path==TP) std::printf("%3d t(%.3f %.3f) d(%.3f %.3f) held%d st%d snap%d\n",i,target.x,target.y,last.drawn.position.x,last.drawn.position.y,(int)last.held,(int)last.state,(int)last.snapped);
            }
            prev_t=target;prev_d=last.drawn.position;
        }
        std::printf("mode %d speed %.1f path %d: worst excess %.1f mm\n",mode,speed,path,worst*1000);
        if(worst>HandClampConfig{}.catchup_speed*dt+.002) ++fails;   // at most the catch-up rate of a hold's lag
    }
    std::printf(fails?"FAIL %d\n":"hand_clamp_smooth_check ok\n",fails);
    return fails?1:0;
}
