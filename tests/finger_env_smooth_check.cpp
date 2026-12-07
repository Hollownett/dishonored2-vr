// v1626: the world's share of the finger pose (a contact arriving or leaving) moves slowly; the controller's own share stays quick.
#include "../src/finger_ik.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
using d2vr::rig::FingerPoseFilter;
using Pose=std::array<std::array<float,3>,5>;
#define CHECK(x) do{if(!(x)){std::printf("FAIL %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
constexpr double dt=1./90;
static const double smooth=d2vr::rig::finger_pose_smooth_time,closing=d2vr::rig::finger_pose_close_time,rate=d2vr::rig::finger_pose_max_rate,env=d2vr::rig::finger_pose_env_time;
static FingerPoseFilter settled(const Pose& at) {FingerPoseFilter f;for(int i=0;i<30;++i) f.step_split(at,at,dt,smooth,closing,rate,env);return f;}
int main() {
    const Pose open{};
    // (a) a contact arrives: the pose target drops 0.3 rad (the finger stopped by a surface) while the controller still asks for the same
    {Pose target{},own{};target[1][0]=.5f;own[1][0]=.5f;auto f=settled(own);
     target[1][0]=.2f;   // own unchanged: the world took 0.3 rad
     double at33=0,at100=0;
     for(int i=1;i<=30;++i) {f.step_split(target,own,dt,smooth,closing,rate,env);const double done=(.5-f.turn[1][0])/.3;if(i==3) at33=done;if(i==9) at100=done;}
     std::printf("contact arrives: %.0f%% of the step in 33 ms, %.0f%% in 100 ms\n",at33*100,at100*100);
     // v1646 (user: "fingers can go through the gun"): a contact holding a finger open is a hard limit (slack 0.05 rad): at the surface at once
     CHECK(at33>=(.3-d2vr::rig::finger_contact_slack)/.3-1e-6 && f.turn[1][0]<=.2f+d2vr::rig::finger_contact_slack+1e-6);
     for(int i=0;i<90;++i) f.step_split(target,own,dt,smooth,closing,rate,env);
     CHECK(std::abs(f.turn[1][0]-.2f)<1e-3);}   // and it arrives
    // (b) the same fall without the split (plain step) is the reference: v1646, the split is no slower
    {Pose target{};target[1][0]=.5f;auto f=settled(target);auto g=f;target[1][0]=.2f;Pose own{};own[1][0]=.5f;
     for(int i=0;i<3;++i) {f.step_split(target,own,dt,smooth,closing,rate,env);g.step(target,dt,smooth,closing,rate);}
     CHECK(f.turn[1][0]<=g.turn[1][0]+1e-6);}   // v1646: a contact that holds the finger open is met at least as fast as the plain step (never sinks in)
    // (c) the controller's own input stays quick: a trigger squeeze (own and target together) closes most of 0.3 rad within 133 ms (2026-12-05: slower, was 66 ms), at least twice the world's share
    {Pose a{},b{};a[1][0]=.0f;auto f=settled(a);b[1][0]=.3f;
     double own66=0;for(int i=1;i<=12;++i) {f.step_split(b,b,dt,smooth,closing,rate,env);own66=f.turn[1][0]/.3;}
     auto h=settled(a);Pose free{};double env66=0;for(int i=1;i<=12;++i) {h.step_split(b,free,dt,smooth,closing,rate,env);env66=h.turn[1][0]/.3;}   // the same 0.3 rad as the world's share
     std::printf("own squeeze %.0f%% in 133 ms, world share %.0f%% in 133 ms\n",own66*100,env66*100);
     CHECK(own66>=.5 && own66>=2*env66);}
    // (d) an edit of the drawn pose (the put-out) stands: no jump back on the next step
    {Pose own{},target{};target[1][0]=-.3f;auto f=settled(own);
     for(int i=0;i<5;++i) f.step_split(target,own,dt,smooth,closing,rate,env);
     f.turn[1][0]=-.33f;const float before=f.turn[1][0];f.step_split(target,own,dt,smooth,closing,rate,env);
     CHECK(std::abs(f.turn[1][0]-before)<.03);}
    // (e) env_time 0: exactly the plain step
    {Pose t{},own{};t[2][1]=.4f;FingerPoseFilter f=settled(own),g=f;
     for(int i=0;i<20;++i) {f.step_split(t,own,dt,smooth,closing,rate,0);g.step(t,dt,smooth,closing,rate);CHECK(f.turn==g.turn);}}
    // (f) 2026-12-05 (user: "fingers bend too much"): a contact's extra bend is taken at finger_env_bend_share; a contact that opens a finger whole
    {Pose own{},bend{},open_t{};bend[1][0]=.4f;open_t[1][0]=-.4f;auto f=settled(own),g=f;
     for(int i=0;i<300;++i) {f.step_split(bend,own,dt,smooth,closing,rate,env);g.step_split(open_t,own,dt,smooth,closing,rate,env);}
     CHECK(std::abs(f.turn[1][0]-.4f*d2vr::rig::finger_env_bend_share)<1e-3 && std::abs(g.turn[1][0]+.4f)<1e-3);}
    std::printf("finger_env_smooth_check ok\n");
}
