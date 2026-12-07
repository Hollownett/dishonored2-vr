// Fist pushes (punch impulse on first contact), mass-scaled heavy props, downward press; open-hand numbers unchanged.
#include "../src/hand_contact.hpp"
#include <cassert>
#include <iostream>
using namespace d2vr;
namespace {
HandProxies lone(Vec3 centre,double radius) {HandProxies p{};for(auto& s:p) s={{0,0,50},.01};p[0]={centre,radius};return p;}
NativeRigidBody bottle(double x) {
    NativeRigidBody b{};b.pose={{x,0,.14},{{{1,0,0},{0,1,0},{0,0,1}}}};b.bounds=NativeGrabBounds{{x-.035,-.035,0},{x+.035,.035,.28}};return b;
}
HandContact go(const HandProxies& p,const rig::HeldShape& s,Vec3 hv,Vec3 bv,double kg,bool fist,bool engaged=false,double age=0) {
    ContactInput in;in.fist=fist;in.engaged=engaged;in.age=age;in.dt=1./90;return hand_contact(p,s,hv,bv,kg,{},in);
}
}
int main() {std::cout<<std::unitbuf;
    const auto shape=prop_shape(bottle(0));const auto hand=lone({-.08,0,.1},.06);
    // open hand, 0.5 kg, 3 m/s swat: as before (swat cap 6, launch margin: hand + .3, force cap 200 N / 90 Hz / .5 kg = 4.4 m/s a write)
    const auto open=go(hand,shape,{3,0,0},{},.5,false,false,1);
    std::cout<<"open hand 3 m/s: "<<open.velocity.x<<" m/s\n";assert(open.push && std::abs(open.velocity.x-3.12)<1e-6);
    // fist, first contact, bottle: full hand speed (+ nothing beyond margin), then the ordinary ride (engaged)
    const auto punch=go(hand,shape,{3,0,0},{},.5,true);
    std::cout<<"fist 3 m/s on 0.5 kg: "<<punch.velocity.x<<"\n";assert(punch.push && std::abs(punch.velocity.x-3.)<1e-6);
    // capped at the poke cap (6 m/s) however fast the hand
    const auto wild=go(hand,shape,{12,0,0},{},.5,true);assert(wild.push && wild.velocity.x<=6.+1e-9 && wild.velocity.x>5.9);
    // a 5 kg prop moves at full speed; 40 kg crate slowly but not zero; 200 kg never
    const auto five=go(hand,shape,{3,0,0},{},5.,true);assert(std::abs(five.velocity.x-3.)<1e-6);
    const auto crate=go(hand,shape,{3,0,0},{},40.,true);
    std::cout<<"fist 3 m/s on 40 kg: "<<crate.velocity.x<<"\n";assert(crate.push && std::abs(crate.velocity.x-3*5./40)<1e-6 && crate.velocity.x>0);
    const auto tonne=go(hand,shape,{3,0,0},{},200.,true);assert(tonne.touching && !tonne.push);
    // an open hand and a fist already engaged get no impulse: the fist's second frame is the ordinary ride
    const auto second=go(hand,shape,{3,0,0},{},.5,true,true,.01);
    std::cout<<"fist second frame: "<<second.velocity.x<<"\n";assert(second.velocity.x<=3.3+1e-9); // >1.2 m/s it is the ordinary swat
    const auto open_fresh=go(hand,shape,{.5,0,0},{},.5,false,false,0);assert(open_fresh.velocity.x<.2); // unchanged: a fresh open-hand ride is slow
    // a slow fist (leaning) is no punch
    const auto lean=go(hand,shape,{.5,0,0},{},.5,true);assert(lean.velocity.x<.2);
    // downward press on a resting bottle: pushed down at <= press_speed; a falling one, and a hand moving up, not
    const auto top=lone({0,0,.30},.06);
    const auto press=go(top,shape,{0,0,-2},{},.5,false,false,1);assert(press.push && std::abs(press.velocity.z+1.)<1e-9);
    assert(!go(top,shape,{0,0,-2},{0,0,-2},.5,false,false,1).push);
    // a fist punching the top of the bottle: a downward impulse, still never past the hand's own speed
    const auto fist_down=go(top,shape,{0,0,-4},{},.5,true);assert(fist_down.push && fist_down.velocity.z<0 && -fist_down.velocity.z<=4.+1e-9);
    // time factor scales the punch
    ContactInput slow;slow.fist=true;slow.time_factor=.25;slow.dt=1./90;
    const auto slowmo=hand_contact(hand,shape,{3,0,0},{},.5,{},slow);assert(slowmo.push && slowmo.velocity.x<=.75+1e-9);
    std::cout<<"hand_contact_fist_check ok\n";
}
