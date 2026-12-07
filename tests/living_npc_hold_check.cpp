#include "../src/living_npc_hold.hpp"
#include <cassert>
#include <iostream>
using namespace d2vr;
namespace {
// A guard's collar (bone 2, radius 0.16) at (0,0,1.5); the controller 0.2 m in front of it (+x).
LivingBone collar() {LivingBone b;b.entity=0x9000;b.entity_id=0x20002;b.bone=2;b.position={0,0,1.5};b.radius=.16;return b;}
LivingTick at(Vec3 controller,Vec3 velocity={},float grip=.9f,double dt=.01,bool alive=true,std::uint64_t epoch=1) {
    LivingTick t;t.controller=controller;t.bone={0,0,1.5};t.hand_velocity=velocity;t.grip=grip;t.dt=dt;t.alive=alive;t.epoch=epoch;return t;
}
}
int main() {
    {   // tether (safety net, v1658; only reachable while the limb is unmeasurable): 2.5 m away for 1 s lets go, no topple
        LivingHold h(collar(),{.2,0,1.5},1,false);bool released=false;
        for(int i=0;i<120;++i) {auto k=at({3.0,0,1.5});k.followed=true;k.posed=false;const auto s=h.tick(k);assert(!s.hard_pull);released|=s.release;if(i<99) assert(!s.release);}
        assert(released);
    }
    {   // v1658: a hand sitting on the limb moving fast is no pull (walking, turning, waving: velocity never topples)
        LivingHold h(collar(),{.2,0,1.5},1,false);
        for(int i=0;i<200;++i) {const auto s=h.tick(at({.16,0,1.5},{9,0,0}));assert(!s.hard_pull && !s.release);}
    }
    {   // v1660 anchored: .8 m of stretch (radius .16, hand at .96) topples only after living_hard_s (1.5 s); .5 m held 5 s never does; the timer drains
        LivingHold h(collar(),{.2,0,1.5},1,false);bool fell=false;int n=0;
        for(;n<400 && !fell;++n) fell=h.tick(at({.96,0,1.5})).hard_pull;
        assert(fell && n*.01>1.45 && n*.01<1.6);
        LivingHold g(collar(),{.2,0,1.5},1,false);for(int i=0;i<500;++i) assert(!g.tick(at({.66,0,1.5})).hard_pull);
        LivingHold q(collar(),{.2,0,1.5},1,false);for(int i=0;i<20;++i) {for(int k=0;k<100;++k) assert(!q.tick(at({.96,0,1.5})).hard_pull);for(int k=0;k<100;++k) q.tick(at({.3,0,1.5}));}   // 1 s drag, 1 s eased: drains faster than it fills
    }
    {   // grip_release_frees
        LivingHold h(collar(),{.2,0,1.5},1,true);assert(!h.tick(at({.2,0,1.5})).release);
        const auto s=h.tick(at({.2,0,1.5},{},.34f));assert(s.release && !s.hard_pull && !s.pull_step);
    }
    {   // yank = the stretch growing >= 6 m/s with >= .4 m out, not the world speed of the hand
        LivingHold h(collar(),{.2,0,1.5},1,false);bool fell=false,by_yank=false;double x=.16;
        for(int i=0;i<60 && !fell;++i) {x+=i<10?0:.09;const auto s=h.tick(at({x,0,1.5}));fell=s.hard_pull;by_yank=s.by_yank;}   // 9 m/s away from t=.1 s
        assert(fell && by_yank);
        LivingHold f(collar(),{.2,0,1.5},1,false);x=.16;bool five=false;for(int i=0;i<40;++i) {x+=i<10?0:.05;five|=f.tick(at({x,0,1.5})).hard_pull;}   // 5 m/s: no yank
        assert(!five);
        LivingHold b(collar(),{.2,0,1.5},1,false);x=.16;bool slow=false;
        for(int i=0;i<30;++i) {x+=i<10?0:.015;slow|=b.tick(at({x,0,1.5})).hard_pull;}   // 1.5 m/s away for .2 s: only .3 m, balance not yet
        assert(!slow);
        LivingHold d(collar(),{.2,0,1.5},1,false);assert(!d.tick(at({.16,0,1.5},{2.3,0,0})).hard_pull);   // velocity field alone: nothing
    }
    {   // blind live pose: the meter freezes (no raw animated bone read), a snap-turn jump (> .4 m in one tick) is no yank
        LivingHold h(collar(),{.2,0,1.5},1,false);
        for(int i=0;i<100;++i) {auto k=at({.9,0,1.5});k.followed=true;k.posed=false;assert(!h.tick(k).hard_pull);}
        LivingHold j(collar(),{.2,0,1.5},1,false);assert(!j.tick(at({.16,0,1.5})).hard_pull);auto k=at({.7,0,1.5});assert(!j.tick(k).hard_pull);
    }
    {   // pull_step_bounded_horizontal: a 0.2 m gap with a vertical part -> a step of at most 5 cm per 100 ms, no z, toward the controller
        LivingHold h(collar(),{.2,0,1.5},1,true);
        const auto s=h.tick(at({.16,.12,1.3},{},.9f,.1));
        assert(s.pull_step && s.pull_step->z==0 && length(*s.pull_step)<=.05+1e-12 && length(*s.pull_step)>.049);
        assert(s.pull_step->x>0 && s.pull_step->y>0 && std::abs(s.pull_step->x/s.pull_step->y-.16/.12)<1e-9);
        const auto small=h.tick(at({.16,.12,1.3},{},.9f,.02));assert(small.pull_step && length(*small.pull_step)<=.01+1e-12);   // 20 ms: 1 cm
        assert(length(s.anchor-Vec3{0,0,1.5})>.159 && length(s.anchor-Vec3{0,0,1.5})<.161);   // the hand seats on his surface toward the controller
    }
    {   // no_pull_when_disabled
        LivingHold h(collar(),{.2,0,1.5},1,false);assert(!h.tick(at({.3,0,1.5},{},.9f,.1)).pull_step);
    }
    {   // no_pull_inside_6cm: a 5 cm horizontal gap (and a large vertical one) gives no step; a 7 cm one only closes to 6 cm
        LivingHold h(collar(),{.2,0,1.5},1,true);assert(!h.tick(at({.05,0,1.2},{},.9f,.1)).pull_step);
        const auto s=h.tick(at({.07,0,1.5},{},.9f,.1));assert(s.pull_step && std::abs(length(*s.pull_step)-.01)<1e-9);
    }
    {   // epoch_change_releases_living_hold
        LivingHold h(collar(),{.2,0,1.5},1,true);const auto s=h.tick(at({.3,0,1.5},{},.9f,.1,true,2));assert(s.release && !s.pull_step && !s.hard_pull);
    }
    {   // living_target_dies_releases_without_write: alive=false -> release, no step (and no hard pull, even with a fast hand)
        LivingHold h(collar(),{.2,0,1.5},1,true);const auto s=h.tick(at({.3,0,1.5},{5,0,0},.9f,.1,false));
        assert(s.release && !s.pull_step && !s.hard_pull);
        LivingHold n(collar(),{.2,0,1.5},1,true);auto bad=at({.3,0,1.5});bad.bone={std::nan(""),0,0};assert(n.tick(bad).release);
    }
    std::cout<<"PASS: living hold balance meter + stretch-rate yank (velocity-free), safety tether, grip release, bounded horizontal pull, epoch and death release\n";
}
