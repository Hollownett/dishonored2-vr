// v1660: anchored grab. Everyday cases (walk, turn, wave, slow/firm pull, 3.5 m/s tug) never topple; only a sustained huge drag or an extreme yank does.
// Offline lab for the living-NPC topple rule (v1658, user: "grabbing an NPC hand ragdolls him way too much").
// Replays what native_grab::living_tick feeds LivingHold: the raw controller, the followed limb point (live pose: lags the hand, capped at the limb's reach)
// and the controller's WORLD velocity (finite difference, noisy). Pass: no topple while walking/turning, waving, or a slow firm pull; topple on a sustained drag
// and on a hard yank. Build the OLD rule with -DLAB_OLD (with a copy of the old header in build/_old) to see it fail.
#ifdef LAB_OLD
#include "../build/_old/living_npc_hold.hpp"
#else
#include "../src/living_npc_hold.hpp"
#endif
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
using namespace d2vr;
namespace {
constexpr double dt=.01,reach=.55,lag_s=.04;
const Vec3 shoulder{0,.2,1.4},rest{.3,.2,1.15};   // the NPC's arm: shoulder and the held hand's animated point (.35 m from the shoulder, inside the .55 m reach)
struct Result {double topple_at=-1;bool yank=false;double attach_max=0;};   // attach_max: the largest distance from the drawn hand's anchor to the limb point, beyond the part's own radius (G5: must stay 0)
// hand(t) -> the controller; npc(t) -> the NPC's translation (he walks); blind(t) -> the hook gave no answer this frame
Result run(double seconds,int bone,bool followed,const std::function<Vec3(double)>& hand,const std::function<Vec3(double)>& npc,const std::function<bool(double)>& blind={},bool follow=true) {
    std::mt19937 rng(7);std::normal_distribution<double> n(0,.0005);
    LivingBone b;b.entity=0x9000;b.entity_id=0x20002;b.bone=bone;b.position=rest;b.radius=.08;
    LivingHold h(b,rest,1,false);Vec3 grip=rest,prev=hand(0);Result r;
    for(double t=0;t<seconds;t+=dt) {
        const Vec3 c=hand(t)+Vec3{n(rng),n(rng),n(rng)},w=npc(t),s=shoulder+w;
        const Vec3 to=c-s;const double d=length(to);const Vec3 want=!follow?rest+w:d>reach?s+to*(reach/d):c;   // the solver stops the limb at its reach
        grip=grip+(want-grip)*std::min(1.,dt/lag_s);                                              // the limb follows with a slew/blend lag
        LivingTick k;k.controller=c;k.hand_velocity=(c-prev)*(1/dt);prev=c;k.grip=.9f;k.dt=dt;k.alive=true;k.epoch=1;
        const bool bl=blind&&blind(t);
        k.bone=bl?rest+w:grip;   // no live pose: the old code falls back to the raw animated bone
#ifndef LAB_OLD
        k.followed=followed;k.posed=!bl;
#else
        (void)followed;
#endif
        const auto step=h.tick(k);
        if(!step.release && !bl) r.attach_max=std::max(r.attach_max,std::max(0.,length(step.anchor-k.bone)-b.radius-1e-9));   // the hand sits on the part (or on the controller when inside it), never off it
        if(step.hard_pull) {r.topple_at=t;r.yank=true;return r;}
        if(step.release) {r.topple_at=-2;return r;}   // a tether release (hand let go, no topple)
    }
    return r;
}
const auto still=[](double){return Vec3{};};
}
int main() {
    int bad=0;
    const auto expect=[&](const char* name,const Result& r,bool topple) {
        const bool got=r.topple_at>=0;const bool ok=got==topple && r.attach_max<=1e-9;bad+=!ok;
        std::printf("%-44s topple=%-3s (t=%.2f) expected=%-3s attach_off=%.1f mm %s\n",name,got?"yes":"no",r.topple_at,topple?"yes":"no",r.attach_max*1000,ok?"ok":"FAIL");
    };
    const double two_pi=6.283185307179586;
    for(const int bone:{7,5,2,11}) {   // hand, upper arm, chest, thigh (11: no live pose, the limb stays put)
        const bool fl=bone!=11;
        std::printf("-- bone %d\n",bone);
        // A: escorting at a run: the NPC and the hand translate together at 2.6 m/s on a circle (turning at 2 rad/s); the hand is just ahead of the lagging limb
        expect("A walk+turn with him (2.6 m/s, 2 rad/s)",run(4,bone,fl,[&](double t){const double a=2*t;return rest+Vec3{1.3*std::sin(a),-1.3*std::cos(a),0};},
            [&](double t){const double a=2*t;return Vec3{1.3*std::sin(a),-1.3*std::cos(a),0};}),false);
        // B: waving the held hand around inside his reach, 2.2 Hz, +-.2 m (peak 2.8 m/s)
        expect("B arm waving inside reach (2.8 m/s peak)",run(4,bone,fl,[&](double t){return rest+Vec3{.0,0,.2*std::sin(two_pi*2.2*t)};},still),false);
        // C: slow firm pull .3 m/s along the arm until `peak` m beyond the limb's reach (reach ends .2 m out), held .5 s, eased back
        const auto pull=[&](double peak){return [=](double t){
            const Vec3 d=rest-shoulder;const Vec3 dir=d*(1/length(d));const double top=.2+peak,up=top/.3;
            const double s=t<1?0:t<1+up?(t-1)*.3:t<1.5+up?top:t<1.5+2*up?top-(t-1.5-up)*.3:0;return rest+dir*s;};};
        expect("C1 slow firm pull, peak .15 m beyond, eased",run(7,bone,fl,pull(.15),still),false);
        expect("C2 slow firm pull, peak .30 m beyond",run(7,bone,fl,pull(.30),still),false);
        expect("C3 firm pull to .5 m beyond, held 1 s, eased",run(8,bone,fl,pull(.50),still),false);
        // F: the hook missed 300 ms while the arm was drawn out (.39 m from its animated point)
        expect("F live pose blind 300 ms, arm drawn out",run(3,bone,fl,[&](double){return Vec3{0,.2,.9};},still,[](double t){return t>1&&t<1.3;}),false);
        // G: quick tug: 3.5 m/s out to .5 m beyond and straight back
        expect("G quick tug 3.5 m/s to .5 m beyond and back",run(3,bone,fl,[&](double t){
            const Vec3 dir=(rest-shoulder)*(1/length(rest-shoulder));const double u=t-1;const double s=u<0?0:u<.2?u*3.5:u<.4?.7-(u-.2)*3.5:0;return rest+dir*s;},still),false);
        // D: sustained drag: the hand walks away at 1 m/s (his reach ends .2 m out, so .7 m beyond it after ~.9 s, then 1.5 s)
        expect("D sustained drag (1 m/s away)",run(5,bone,fl,[&](double t){return t<.5?rest:rest+Vec3{1,0,0}*(t-.5);},still),true);
        // H: huge drag: .9 m beyond the limb for 2 s
        expect("H huge drag .9 m beyond held 2 s",run(5,bone,fl,[&](double t){return t<.5?rest:rest+Vec3{1.15,0,0}*std::min(1.,(t-.5)*2);},still),true);
        // E: extreme yank: 8 m/s away within .1 s
        expect("E extreme yank (8 m/s away)",run(2,bone,fl,[&](double t){return t<.5?rest:rest+Vec3{1,0,0}*(std::min(t-.5,.25)*8.);},still),true);
        // E2: a hard but ordinary yank (5 m/s) does not topple
        expect("E2 hard yank 5 m/s, .4 m",run(2,bone,fl,[&](double t){return t<.5?rest:rest+Vec3{1,0,0}*(std::min(t-.5,.1)*5.);},still),false);
    }
    std::printf(bad?"FAIL: %d scenario(s)\n":"PASS: npc_topple_lab\n",bad);
    return bad?1:0;
}
