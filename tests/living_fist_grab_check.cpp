// v1655 policy lab: the living NPC grab is the fist AND the grip alone; the choke keeps neck, head and the offered chest.
#include "../src/grip_decision.hpp"
#include "../src/living_npc_hold.hpp"
#include "../src/npc_talk_choke_policy.hpp"
#include <cassert>
#include <iostream>
using namespace d2vr;
namespace {
const GrabTuning tuning;
GripAloneChoice grip_alone(int bone,bool offered,double dist=.15,bool neck=false) {
    GripAloneInput in;in.native_fresh=true;in.since_ms=1000;in.now_ms=1000;in.probe=hand_sphere_probe({});
    in.physical=FocusScore{7,PalmKind::living,.1,0.,dist,0x1234,bone};in.takedown_offered=offered;in.hand_at_neck=neck;return decide_grip_alone(in,tuning,.25);
}
bool fist_grabs(int bone,bool reserved,double dist=.15) {return living_verdict(dist,grab_acquire_distance,reserved,bone)==LivingVerdict::offer;}
LivingBone bone_at(int bone) {LivingBone b;b.entity=0x9000;b.entity_id=0x20002;b.bone=bone;b.position={0,0,1.5};b.radius=.1;return b;}
LivingTick tick(Vec3 hand,Vec3 vel,float grip=.9f) {LivingTick t;t.controller=hand;t.bone={0,0,1.5};t.hand_velocity=vel;t.grip=grip;t.dt=.01;t.alive=true;t.epoch=1;return t;}
}
int main() {
    for(const int arm:{5,6,7,8,9,10}) {
        assert(fist_grabs(arm,false) && fist_grabs(arm,true));            // fist on an arm: grab, even with his choke offered
        assert(grip_alone(arm,false)==GripAloneChoice::grab);              // grip alone on an arm / hand, no offer: grab
        assert(grip_alone(arm,true)==GripAloneChoice::grab);               // ... with his choke offered: still a grab, never a choke
        assert(grip_alone(arm,false,.15,true)!=GripAloneChoice::grab);     // ... but with the palm at his neck: the choke's
    }
    assert(fist_grabs(2,false) && fist_grabs(3,false));                    // fist on torso / collar: grab
    assert(!fist_grabs(2,true) && !fist_grabs(3,true));                    // his choke offered: chest and collar stay the choke
    assert(living_verdict(.3,grab_acquire_distance,false,6)==LivingVerdict::too_far && living_verdict(std::nan(""),grab_acquire_distance,false,6)==LivingVerdict::too_far);
    assert(grip_alone(2,false)==GripAloneChoice::grab && grip_alone(2,true)==GripAloneChoice::use);   // torso: grab; with his choke offered: the choke
    for(const int leg:{11,12,14,15}) {assert(grip_alone(leg,false)==GripAloneChoice::grab && grip_alone(leg,true)==GripAloneChoice::grab && fist_grabs(leg,true));}   // thigh, calf: grab
    for(const int b:{3,4}) {assert(grip_alone(b,false)!=GripAloneChoice::grab);assert(grip_alone(b,true)==GripAloneChoice::use);}   // neck, head: the choke (Use path)
    {   // the choke policy: HUD offer chokes unless a Talk offer is up; palm at the neck chokes; a Talk offer with a fist on his arm is no choke
        ChokeOfferIn in;in.hud_offer=true;assert(choke_offers_allowed(in).hud);
        in.talk_offer=true;assert(!choke_offers_allowed(in).hud);in.hand_at_neck=true;assert(choke_offers_allowed(in).hud);
        assert(hand_at_npc_neck(.1,.05,-1,0) && !hand_at_npc_neck(.4,.05,.5,.1) && !grip_talks() && y_talks(true,false,false));
    }
    {   // v1658 hold -> topple: world hand speed topples nothing; a sustained stretch (balance meter) or a fast-growing stretch (yank) does; let go releases
        LivingHold h(bone_at(6),{.2,0,1.5},1,false);
        assert(!h.tick(tick({.2,0,1.5},{.5,0,0})).release);
        auto s=h.tick(tick({.2,0,1.5},{9,0,0}));assert(!s.hard_pull && !s.release);   // 9 m/s of controller speed with the limb under the hand: no pull
        LivingHold g(bone_at(6),{.2,0,1.5},1,false);s=g.tick(tick({.2,0,1.5},{},.2f));assert(s.release && !s.hard_pull);
        // bone radius .1 at z 1.5; forearm = light class (slack .15, topple .45 -> balance .12 m*s): .30 m of stretch (hand at x .40) topples after .8 s, .2 m never within 3 s of 0.1 s decays
        LivingHold p(bone_at(6),{.2,0,1.5},1,false);int n=0;s={};
        for(;n<300 && !s.release;++n) s=p.tick(tick({1.1,0,1.5},{}));assert(s.hard_pull && n*.01>1.45 && n*.01<1.6);   // v1660: .8 m of stretch held 1.5 s
        LivingHold q(bone_at(6),{.2,0,1.5},1,false);for(int i=0;i<20;++i) {for(int k=0;k<40;++k) q.tick(tick({.2+.2*std::sin(k*3.14159265/40),0,1.5},{}));for(int k=0;k<40;++k) q.tick(tick({.2,0,1.5},{}));}   // a .4 s sine pull up to .30 m, .4 s eased between: the meter drains
        assert(!q.ended());
    }
    std::cout<<"PASS: living grab policy (fist and grip alone grab arm/hand/torso/leg; neck, head, hand-at-neck and the offered chest stay the choke; ragdoll only on a >= .7 m stretch held 1.5 s or an extreme yank)\n";
}
