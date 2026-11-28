#include "../src/arm_state.hpp"
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace d2vr::arm;

namespace {
struct Clock {std::uint64_t t=1000,rev=1;};
// Feed the engine's report until it has settled (settle_ms) so the model applies it.
Fx engine(ArmSet& s,Clock& c,Held slot1,bool sword,bool new_item=true,std::uint64_t settle=ArmSet::settle_ms+5) {
    if(new_item) ++c.rev;
    Fx fx=s.native_changed({slot1,sword,c.rev},c.t);c.t+=settle;
    fx.merge(s.native_changed({slot1,sword,c.rev},c.t));return fx;
}
Fx idle(ArmSet& s,Clock& c,Held slot1,bool sword,std::uint64_t ms) {   // time passes, the engine reports the same thing
    Fx fx;for(std::uint64_t e=0;e<ms;e+=20) {c.t+=20;fx.merge(s.native_changed({slot1,sword,c.rev},c.t));}return fx;
}
unsigned lcg_state=12345;
unsigned rnd(unsigned n) {lcg_state=lcg_state*1664525u+1013904223u;return (lcg_state>>8)%n;}

// ---- v1284 (plan 2026-11-13 section 4.1): the hand rule over every reachable pair of arm contents and every event of either hand, against a model
// of the engine's slot 1 / slot 0 (an equip lands with a new revision; fx.restore_slot1 re-equips what slot 1 held before the event, fx.unequip_slot1
// empties it, fx.sword_left puts the sword away). Invariants after each event and 400 ms of engine reports:
//  I1 the other hand's item is unchanged, except: the acting hand held a power and the other was empty (the power swap moves it there); the same power
//     chosen from the acting hand's wheel moves to it (v1090); the other hand's NON-copyable native slot-1 item is put away when the acting hand's new
//     item takes slot 1 (one slot 1: the engine cannot keep both; nothing appears, nothing moves);
//  I2 no hand gets an item it did not choose/take, except a power by those two moves;
//  I3 ArmSet::valid (one sword, one native slot-1 item, copies only of copyable things; one item per arm by construction);
//  I4 no request left pending once the engine answered (a request the engine never answers expires at pend_ms = 3.5 s, see the last block).
namespace matrix {
struct World {ArmSet s;std::uint64_t t=1000,rev=1;Held e1{};bool sw{};Held prev1{};};
unsigned failures=0,cases=0;
void effects(World& w,const Fx& fx) {
    if(fx.restore_slot1) {const int p=w.s.slot1_holder();w.e1=p>=0?w.s.a[static_cast<unsigned>(p)].what:w.prev1;++w.rev;}   // re-equip the slot-1 holder's item
    if(fx.unequip_slot1) {w.e1=Held::none;++w.rev;}
    if(fx.sword_left) w.sw=false;
}
void settle(World& w,std::uint64_t ms=400) {for(std::uint64_t e=0;e<ms;e+=20) {w.t+=20;effects(w,w.s.native_changed({w.e1,w.sw,w.rev},w.t));}}
void equip(World& w,Held k) {w.prev1=w.e1;w.e1=k;++w.rev;}
const char* name(Held h) {static const char* n[]={"none","pistol","crossbow","guard_sword","guard_pistol","sword","gadget","heart","power","timepiece"};return n[static_cast<unsigned>(h)];}
bool same_arm(const Arm& a,const Arm& b) {return a.what==b.what && a.home==b.home;}
// The events. chosen = what the acting hand asked for (none: a put-away / drop); same = the wheel chose the item slot 1 already held.
enum Ev {wheel,put_away,pickup_native,pickup_copy,sword,hip,catch_gadget,events};
const Held wheel_kinds[]={Held::none,Held::pistol,Held::crossbow,Held::gadget,Held::heart,Held::timepiece,Held::power};
const Held pick_kinds[]={Held::pistol,Held::crossbow,Held::guard_sword,Held::guard_pistol};
void act(World& w,unsigned h,Ev ev,Held k,bool& same,Held& chosen) {
    same=false;chosen=Held::none;
    switch(ev) {
    case wheel: {
        chosen=k;w.s.wheel_open(w.t);effects(w,w.s.wheel_commit(h,w.t,w.rev));
        if(k==Held::none) {w.s.wheel_nothing(h);break;}
        same=k==w.e1;
        if(same) effects(w,w.s.wheel_choice(h,true,w.t));else {effects(w,w.s.wheel_choice(h,false,w.t));equip(w,k);}
        break; }
    case put_away: {
        const Arm a=w.s.a[h];
        if(a.home==Home::slot1) {w.prev1=w.e1;w.e1=Held::none;++w.rev;}   // the game unequips slot 1 (holster / drop of the native item)
        else if(a.home==Home::copy) w.s.release(h);
        else if(a.home==Home::slot0) {w.s.sword_away(h);w.sw=false;}
        break; }
    case pickup_native: case pickup_copy: {
        chosen=k;const Fx fx=w.s.pickup(h,k,ev==pickup_native,w.t,w.rev);effects(w,fx);if(fx.native) equip(w,k);
        break; }
    case sword: {chosen=Held::sword;const Fx fx=w.s.sword_take(h,w.t);effects(w,fx);if(!fx.refused) w.sw=true;break;}
    case hip: {chosen=Held::pistol;const Fx fx=w.s.hip_draw(h,w.t,w.rev);if(!fx.refused) equip(w,Held::pistol);break;}
    case catch_gadget: {chosen=Held::gadget;const Fx fx=w.s.catch_gadget(h,w.t,w.rev);if(!fx.refused) equip(w,Held::gadget);break;}
    default: break;
    }
    settle(w);
}
bool other_ok(const Arm& bo,const Arm& ao,const Arm& bh,const Arm& ah,bool same) {
    return ao.what==bo.what
        || (hops(bh.what) && bo.what==Held::none && ao.what==Held::power)                            // the power swap
        || (same && hops(bo.what) && ao.what==Held::none && ah.what==bo.what)                        // v1090: the same power chosen here moves here
        || (bo.home==Home::slot1 && !copyable(bo.what) && ao.what==Held::none && ah.home==Home::slot1); // slot 1 taken by this hand: put away
}
bool actor_ok(const Arm& bh,const Arm& ah,const Arm& bo,Held chosen,bool same) {
    return ah.what==bh.what || ah.what==Held::none || ah.what==chosen || (same && hops(bo.what) && ah.what==bo.what);
}
void fail(const char* what,const World& before,const World& after,unsigned h,const char* ev,Held k) {
    if(++failures<=12) std::printf("FAIL %s: hand %u %s %s: [%s,%s] -> [%s,%s]\n",what,h,ev,name(k),name(before.s.a[0].what),name(before.s.a[1].what),name(after.s.a[0].what),name(after.s.a[1].what));
}
void check(const World& before,const World& after,unsigned h,Held chosen,bool same,const char* ev,Held k) {
    ++cases;const unsigned o=h^1u;
    if(!after.s.valid()) fail("I3",before,after,h,ev,k);
    if(!other_ok(before.s.a[o],after.s.a[o],before.s.a[h],after.s.a[h],same)) fail("I1",before,after,h,ev,k);
    if(!actor_ok(before.s.a[h],after.s.a[h],before.s.a[o],chosen,same)) fail("I2",before,after,h,ev,k);
    if(after.s.pend[0].on || after.s.pend[1].on) fail("I4",before,after,h,ev,k);
}
std::vector<World> states() {   // every reachable pair: at most one sword (slot 0) and one native slot-1 item; settled against the engine
    const Arm arms[]={{Held::none,Home::none},{Held::sword,Home::slot0},{Held::pistol,Home::slot1},{Held::crossbow,Home::slot1},{Held::gadget,Home::slot1},
        {Held::heart,Home::slot1},{Held::timepiece,Home::slot1},{Held::power,Home::slot1},{Held::pistol,Home::copy},{Held::crossbow,Home::copy},
        {Held::guard_sword,Home::copy},{Held::guard_pistol,Home::copy}};
    std::vector<World> out;
    for(const Arm& a0:arms) for(const Arm& a1:arms) {
        if((a0.home==Home::slot0 && a1.home==Home::slot0) || (a0.home==Home::slot1 && a1.home==Home::slot1)) continue;
        World w;w.s.a={a0,a1};
        const int p=w.s.slot1_holder(),s=w.s.sword_holder();
        w.s.rest_slot1=p>=0?static_cast<unsigned>(p):s>=0?static_cast<unsigned>(s)^1u:0u;
        w.e1=p>=0?w.s.a[static_cast<unsigned>(p)].what:Held::none;w.sw=s>=0;w.prev1=w.e1;
        settle(w);
        if(!same_arm(w.s.a[0],a0) || !same_arm(w.s.a[1],a1) || !w.s.valid()) {std::printf("FAIL matrix state [%s,%s] did not settle\n",name(a0.what),name(a1.what));++failures;continue;}
        out.push_back(w);
    }
    return out;
}
void run() {
    const auto all=states();
    static const char* ev_names[events]={"wheel","put_away","pickup_native","pickup_copy","sword_take","hip_draw","catch_gadget"};
    for(const World& start:all) for(unsigned h=0;h<2;++h) for(unsigned ev=0;ev<events;++ev) {
        const Held* ks=ev==wheel?wheel_kinds:ev==pickup_native || ev==pickup_copy?pick_kinds:nullptr;
        const unsigned nk=ev==wheel?7u:ev==pickup_native || ev==pickup_copy?4u:1u;
        for(unsigned i=0;i<nk;++i) {
            const Held k=ks?ks[i]:Held::none;World w=start;bool same=false;Held chosen{};
            act(w,h,static_cast<Ev>(ev),k,same,chosen);check(start,w,h,chosen,same,ev_names[ev],k);
        }
    }
    const unsigned single=cases;
    // two wheel choices of one hand 50 ms apart (the first still settling), and both hands choosing 20 ms apart: the newest request owns the arrival
    for(const World& start:all) for(unsigned h=0;h<2;++h) for(const Held k1:wheel_kinds) for(const Held k2:wheel_kinds) {
        for(unsigned other=0;other<2;++other) {
            World w=start;const unsigned h2=other?h^1u:h;
            w.s.wheel_open(w.t);effects(w,w.s.wheel_commit(h,w.t,w.rev));
            bool same1=false;if(k1==Held::none) w.s.wheel_nothing(h);else {same1=k1==w.e1;effects(w,w.s.wheel_choice(h,same1,w.t));if(!same1) equip(w,k1);}
            w.t+=other?20:50;effects(w,w.s.native_changed({w.e1,w.sw,w.rev},w.t));
            w.s.wheel_open(w.t);effects(w,w.s.wheel_commit(h2,w.t,w.rev));
            bool same2=false;if(k2==Held::none) w.s.wheel_nothing(h2);else {same2=k2==w.e1;effects(w,w.s.wheel_choice(h2,same2,w.t));if(!same2) equip(w,k2);}
            settle(w);++cases;
            if(!w.s.valid()) fail("I3 double",start,w,h,"double",k2);
            if(w.s.pend[0].on || w.s.pend[1].on) fail("I4 double",start,w,h,"double",k2);
            for(unsigned x=0;x<2;++x) {   // each hand holds what it held, nothing, what it chose, or a power by the two moves
                const Arm b=start.s.a[x],a=w.s.a[x];
                const bool chose=(x==h && a.what==k1) || (x==h2 && a.what==k2);
                if(!(a.what==b.what || a.what==Held::none || chose || a.what==Held::power)) fail("I2 double",start,w,x,other?"both_hands":"twice",k2);
                if(a.what==Held::power && b.what!=Held::power && !chose && start.s.a[x^1u].what!=Held::power && start.s.a[x^1u].what!=Held::none) fail("I2 double power",start,w,x,"double",k2);
            }
        }
    }
    std::printf("v1284 hand-rule matrix: %u reachable pairs, %u single events, %u double/both-hand choices, failures=%u\n",
        static_cast<unsigned>(all.size()),single,cases-single,failures);
    std::fflush(stdout);
}
} // namespace matrix
}

int main() {
    {   // defaults and the packed plan: the game's hands
        ArmSet s;const Plan p=s.derive();
        assert(p.sword_arm==1 && p.slot1_arm==0 && p.cross==0 && p.copy[0]==Held::none && p.copy[1]==Held::none);
        const unsigned pk=pack(p);assert(pk==pack_default);
        assert(hand_bits(pk,1)==1 && hand_bits(pk,2)==2 && hand_bits(pk,3)==3 && hand_bits(pk,0)==0);
        assert(s.valid());
    }
    {   // the left hand takes the sword: roles flip, the pack mirrors; the engine's drawn sword lands in that arm
        ArmSet s;Clock c;const Fx fx=s.sword_take(0,c.t);assert(!fx.refused);
        Plan p=s.derive();assert(p.sword_arm==0 && p.slot1_arm==1 && p.cross==3);
        engine(s,c,Held::none,true);assert(s.a[0].what==Held::sword && s.a[0].home==Home::slot0 && s.valid());
        const unsigned pk=pack(s.derive());assert(hand_bits(pk,2)==1 && hand_bits(pk,1)==2 && hand_bits(pk,3)==3);
        engine(s,c,Held::none,false);assert(s.a[0].what==Held::none && s.derive().sword_arm==0);   // sheathed: the seat is sticky
        s.sword_take(1,c.t);assert(s.derive().sword_arm==1 && s.derive().cross==0);
    }
    {   // the sword hand's gun: a pistol copy in the other arm stays through a sword take and a sheathe (no coupling)
        ArmSet s;Clock c;s.set_copy(0,Held::pistol,c.t);
        assert(s.sword_take(0,c.t).refused);                // an arm with a copy cannot take the sword
        s.sword_take(1,c.t);engine(s,c,Held::none,true);
        assert(s.copy_at(0)==Held::pistol && s.a[1].what==Held::sword);
        engine(s,c,Held::none,false);assert(s.copy_at(0)==Held::pistol);
    }
    {   // POWER SWAP from a sword take: Blink moves to the other (empty) arm; with that arm occupied it is put away
        ArmSet s;Clock c;engine(s,c,Held::power,false);assert(s.a[0].what==Held::power && s.derive().slot1_arm==0);
        Fx fx=s.sword_take(0,c.t);assert(!fx.refused && (fx.power_moved&2u) && !fx.unequip_slot1);
        assert(s.a[1].what==Held::power && s.a[0].what==Held::none && s.derive().slot1_arm==1 && s.derive().sword_arm==0 && s.valid());
        ArmSet t;Clock d;engine(t,d,Held::power,false);t.set_copy(1,Held::pistol,d.t);
        fx=t.sword_take(0,d.t);assert(!fx.refused && fx.unequip_slot1 && !fx.power_moved);
        assert(t.a[0].what==Held::none && t.copy_at(1)==Held::pistol && t.valid());
        engine(t,d,Held::power,false,false);   // the engine has not caught up: not re-adopted
        idle(t,d,Held::power,false,100);assert(t.a[0].what==Held::none && t.a[1].home==Home::copy);
        engine(t,d,Held::none,false);assert(t.slot1_holder()<0);
    }
    {   // ported from hand_loadout_check: an arm showing its native gun never takes the sword (v784); a copy-holding arm neither; Blink in the sword's
        // would-be arm with the other arm holding a copy is put away by the sword take (the swap rule), the copy stays (v773)
        ArmSet s;Clock c;s.hip_draw(0,c.t,c.rev);engine(s,c,Held::pistol,false);assert(s.sword_take(0,c.t).refused && s.a[0].what==Held::pistol);
        ArmSet p;Clock d;p.set_copy(0,Held::pistol,d.t);p.hip_draw(1,d.t,d.rev);engine(p,d,Held::power,false);   // Blink in arm 1, a pistol copy in arm 0
        assert(p.a[1].what==Held::power && p.copy_at(0)==Held::pistol);
        const Fx fx=p.sword_take(1,d.t);assert(!fx.refused && fx.unequip_slot1 && p.a[1].what==Held::none && p.copy_at(0)==Held::pistol && p.derive().sword_arm==1);
    }
    {   // Heart / gadget in the arm: the sword and pickups are refused (held items are things in the hand)
        ArmSet s;Clock c;engine(s,c,Held::heart,false);
        assert(s.sword_take(0,c.t).refused && s.pickup(0,Held::pistol,true,c.t,c.rev).refused);
        ArmSet g;Clock d;engine(g,d,Held::gadget,false);assert(g.sword_take(0,d.t).refused && g.hip_draw(0,d.t,d.rev).refused);
    }
    {   // POWER SWAP from a pickup: the picked gun is the arm's copy, Blink moves; with the other arm occupied it is put away
        ArmSet s;Clock c;engine(s,c,Held::power,false);
        Fx fx=s.pickup(0,Held::pistol,true,c.t,c.rev);assert(!fx.refused && !fx.native && (fx.power_moved&2u));
        assert(s.copy_at(0)==Held::pistol && s.a[1].what==Held::power && s.derive().slot1_arm==1 && s.valid());
        ArmSet t;Clock d;engine(t,d,Held::power,false);engine(t,d,Held::power,true,false);
        assert(t.a[1].what==Held::sword);
        fx=t.pickup(0,Held::crossbow,true,d.t,d.rev);assert(fx.unequip_slot1 && t.copy_at(0)==Held::crossbow && t.a[1].what==Held::sword);
    }
    {   // a gun picked up while the other arm holds a power or gadget is a copy, never an overwrite (K7)
        ArmSet s;Clock c;engine(s,c,Held::power,false);   // Blink on the left arm (slot 1)
        Fx fx=s.pickup(1,Held::pistol,true,c.t,c.rev);assert(!fx.native && !fx.refused);
        assert(s.copy_at(1)==Held::pistol && s.a[0].what==Held::power && s.derive().slot1_arm==0 && s.derive().cross==0);
        ArmSet g;Clock d;engine(g,d,Held::gadget,false);fx=g.pickup(1,Held::pistol,true,d.t,d.rev);
        assert(!fx.native && g.copy_at(1)==Held::pistol && g.a[0].what==Held::gadget);
    }
    {   // native pickup into an empty slot: the arm claims slot 1, the engine's late equip lands there (78 .. 2172 ms)
        const std::uint64_t lands[]={78,600,1500,2172,3000};
        for(const auto ms:lands) {
            ArmSet s;Clock c;const Fx fx=s.pickup(1,Held::pistol,true,c.t,c.rev);assert(fx.native);
            assert(s.derive().slot1_arm==1 && s.derive().sword_arm==0 && s.derive().cross==3);
            if(ms>1) idle(s,c,Held::none,false,ms);
            engine(s,c,Held::pistol,false);assert(s.a[1].what==Held::pistol && s.a[1].home==Home::slot1 && s.valid());
            assert(!s.pend[1].on);
        }
        ArmSet e;Clock c;e.pickup(1,Held::crossbow,true,c.t,c.rev);   // never lands: the pending request expires, the claim is sticky
        const Fx fx=idle(e,c,Held::none,false,ArmSet::pend_ms+200);assert((fx.expired&2u) && !e.pend[1].on && e.derive().slot1_arm==1);
    }
    {   // a native pickup into the arm that has the sword drawn (not gripped): the sword leaves that arm only, the gun lands there
        ArmSet s;Clock c;s.sword_take(1,c.t);engine(s,c,Held::none,true);s.set_copy(0,Held::pistol,c.t);
        const Fx fx=s.pickup(1,Held::crossbow,true,c.t,c.rev);assert(fx.native && (fx.sword_left&2u) && s.a[1].what==Held::none && s.derive().slot1_arm==1);
        engine(s,c,Held::crossbow,true);assert(s.a[1].what==Held::crossbow && s.copy_at(0)==Held::pistol && s.sword_holder()<0 && s.valid());
    }
    {   // hip draw: the hand at the hip claims slot 1, the sword goes to the other arm; refused when the arm holds a sword or a copy
        ArmSet s;Clock c;assert(!s.hip_draw(1,c.t,c.rev).refused);
        assert(s.derive().slot1_arm==1 && s.derive().sword_arm==0);
        engine(s,c,Held::pistol,false);assert(s.a[1].what==Held::pistol);
        engine(s,c,Held::none,false);assert(s.a[1].what==Held::none && s.derive().slot1_arm==1);   // holstered
        ArmSet t;Clock d;t.sword_take(1,d.t);engine(t,d,Held::none,true);assert(t.hip_draw(1,d.t,d.rev).refused && !t.hip_draw(0,d.t,d.rev).refused);
        ArmSet u;Clock e;u.set_copy(0,Held::pistol,e.t);assert(u.hip_draw(0,e.t,e.rev).refused);
    }
    {   // hip draw with the sword drawn in the other arm: no flip, the sword keeps its seat (K1/K2)
        ArmSet s;Clock c;s.sword_take(1,c.t);engine(s,c,Held::none,true);
        assert(!s.hip_draw(0,c.t,c.rev).refused && s.derive().sword_arm==1 && s.derive().slot1_arm==0);
        engine(s,c,Held::pistol,true,true);assert(s.a[1].what==Held::sword && s.a[0].what==Held::pistol);
    }
    {   // WHEEL, a different item: the old holder keeps its seat until the equip lands, then becomes a copy; the arm gets the new item
        ArmSet s;Clock c;s.hip_draw(1,c.t,c.rev);engine(s,c,Held::pistol,false);   // pistol in the right arm
        s.wheel_open(c.t);const Fx e0=engine(s,c,Held::none,false);(void)e0;           // the game empties slot 1 for the wheel: held
        assert(s.a[1].what==Held::pistol && s.a[1].home==Home::slot1);
        s.wheel_commit(0,c.t,c.rev);s.wheel_choice(0,false,c.t);
        assert(s.derive().slot1_arm==1);   // the previous item does not ride the opening arm in the meantime
        const Fx fx=engine(s,c,Held::crossbow,false);assert((fx.arrived&1u));
        assert(s.a[0].what==Held::crossbow && s.a[0].home==Home::slot1 && s.a[1].what==Held::pistol && s.a[1].home==Home::copy && s.valid());
        assert(s.derive().slot1_arm==0 && s.derive().sword_arm==1);
    }
    {   // v145799 pin_slot1 (DOTO's forearm Voltaic Gun stays on the engine's arm): a native gun the right wheel gave arm 1 moves to the empty arm 0;
        // nothing moves while a request is pending, while arm 0 holds something, or when slot 1 is a power; the moved state stays put on later reports
        ArmSet s;Clock c;engine(s,c,Held::none,true);
        s.wheel_commit(1,c.t,c.rev);s.wheel_choice(1,false,c.t);
        assert(!s.pin_slot1(0));   // the request is still pending
        engine(s,c,Held::crossbow,true);assert(s.a[1].what==Held::crossbow && s.a[1].home==Home::slot1 && s.derive().sword_arm==0);
        assert(s.pin_slot1(0) && s.a[0].what==Held::crossbow && s.a[0].home==Home::slot1 && s.a[1].what==Held::none && s.valid());
        assert(s.derive().slot1_arm==0 && s.derive().sword_arm==1 && s.derive().cross==0);
        idle(s,c,Held::crossbow,true,500);assert(s.a[0].what==Held::crossbow && s.derive().slot1_arm==0 && !s.pin_slot1(0));
        ArmSet t;Clock d;engine(t,d,Held::none,false);t.set_copy(0,Held::pistol,d.t);   // arm 0 holds something (a copy)
        t.wheel_commit(1,d.t,d.rev);t.wheel_choice(1,false,d.t);engine(t,d,Held::crossbow,false);
        assert(t.copy_at(0)==Held::pistol && t.a[1].home==Home::slot1 && !t.pin_slot1(0) && t.derive().slot1_arm==1);
        ArmSet u;Clock e;engine(u,e,Held::none,false);u.wheel_commit(1,e.t,e.rev);u.wheel_choice(1,false,e.t);engine(u,e,Held::power,false);
        assert(u.a[1].what==Held::power && !u.pin_slot1(0));   // a power is not a forearm gun
    }
    {   // WHEEL late landings: the opening arm still gets it at 78 .. 3000 ms; a later landing is engine-initiated (holder / sticky arm)
        const std::uint64_t lands[]={78,235,900,2172,3000};
        for(const auto ms:lands) {
            ArmSet s;Clock c;s.hip_draw(1,c.t,c.rev);engine(s,c,Held::pistol,false);
            s.wheel_commit(0,c.t,c.rev);s.wheel_choice(0,false,c.t);idle(s,c,Held::pistol,false,ms);
            engine(s,c,Held::crossbow,false);
            assert(s.a[0].what==Held::crossbow && s.a[1].home==Home::copy && s.a[1].what==Held::pistol);
        }
    }
    {   // WHEEL, the same item (exact): the opening arm gets a copy at once, the holder keeps the native one
        ArmSet s;Clock c;s.hip_draw(1,c.t,c.rev);engine(s,c,Held::pistol,false);
        s.wheel_commit(0,c.t,c.rev);const Fx fx=s.wheel_choice(0,true,c.t);assert(fx.same_copy && !s.pend[0].on);
        assert(s.copy_at(0)==Held::pistol && s.a[1].what==Held::pistol && s.a[1].home==Home::slot1 && s.derive().slot1_arm==1 && s.valid());
        engine(s,c,Held::pistol,false,false);assert(s.copy_at(0)==Held::pistol);   // nothing to withdraw later (no guess)
        // the same item chosen from the holder's own wheel, a power or nothing: no copy
        ArmSet t;Clock d;t.hip_draw(1,d.t,d.rev);engine(t,d,Held::pistol,false);t.wheel_commit(1,d.t,d.rev);assert(!t.wheel_choice(1,true,d.t).same_copy && t.copy_at(1)==Held::none);
        ArmSet u;Clock e;engine(u,e,Held::power,false);u.wheel_commit(1,e.t,e.rev);
        {const Fx m=u.wheel_choice(1,true,e.t);assert(!m.same_copy && u.copy_at(1)==Held::none);
         // v1090: the same power chosen from the other arm's wheel MOVES there; the engine keeps it equipped (v1284: a power only)
         assert((m.power_moved&2u) && u.a[1].what==Held::power && u.a[1].home==Home::slot1 && u.a[0].what==Held::none && u.derive().slot1_arm==1 && u.valid());}
        engine(u,e,Held::power,false,false);assert(u.a[1].what==Held::power && u.a[0].what==Held::none);
        // v1284 (was v1090: the Heart moved right and the right's copy fell): the Heart (Timepiece, gadget) held in the left, the right arm (holding a
        // gun copy) chooses it: nothing moves - the left keeps it, the right keeps its copy, no request is left
        for(const Held k:{Held::heart,Held::timepiece}) {
            ArmSet v;Clock f;engine(v,f,k,false);v.set_copy(1,Held::pistol,f.t);v.wheel_commit(1,f.t,f.rev);
            const Fx m=v.wheel_choice(1,true,f.t);
            assert(!m.copy_displaced && !m.power_moved && v.a[0].what==k && v.a[0].home==Home::slot1 && v.copy_at(1)==Held::pistol && !v.pend[1].on && v.valid());
        }
        {   // v1515 (user, DOTO: "the latest selection always wins"): a gadget chosen again from the other arm's wheel moves to that arm (its copy goes)
            ArmSet v;Clock f;engine(v,f,Held::gadget,false);v.set_copy(1,Held::pistol,f.t);v.wheel_commit(1,f.t,f.rev);
            const Fx m=v.wheel_choice(1,true,f.t);
            assert((m.power_moved&2u) && (m.copy_displaced&2u) && v.a[1].what==Held::gadget && v.a[1].home==Home::slot1 && v.a[0].what==Held::none &&
                   v.derive().slot1_arm==1 && !v.pend[1].on && v.valid());
        }
    }
    {   // a stale request for the other arm does not steal the arrival; a wheel closed on nothing lets the holder go at once
        ArmSet s;Clock c;s.hip_draw(0,c.t,c.rev);s.wheel_commit(1,c.t,c.rev);s.wheel_choice(1,false,c.t);
        assert(!s.pend[0].on && s.pend[1].on);engine(s,c,Held::heart,false);assert(s.a[1].what==Held::heart && s.a[0].what==Held::none);
        ArmSet t;Clock d;t.hip_draw(1,d.t,d.rev);engine(t,d,Held::pistol,false);t.wheel_open(d.t);engine(t,d,Held::none,false);assert(t.a[1].what==Held::pistol);
        t.wheel_commit(1,d.t,d.rev);t.wheel_nothing(1);engine(t,d,Held::none,false,false);idle(t,d,Held::none,false,100);assert(t.a[1].what==Held::none);
    }
    {   // WHEEL fallback (the hook gave no chosen item): no engine change within 700 ms = the same item; a change = an arrival
        ArmSet s;Clock c;s.hip_draw(1,c.t,c.rev);engine(s,c,Held::pistol,false);
        s.wheel_commit(0,c.t,c.rev);idle(s,c,Held::pistol,false,ArmSet::same_fallback_ms+100);
        assert(s.copy_at(0)==Held::pistol && s.a[1].what==Held::pistol);
        ArmSet t;Clock d;t.hip_draw(1,d.t,d.rev);engine(t,d,Held::pistol,false);
        t.wheel_commit(0,d.t,d.rev);idle(t,d,Held::pistol,false,300);engine(t,d,Held::crossbow,false);idle(t,d,Held::crossbow,false,800);
        assert(t.a[0].what==Held::crossbow && t.a[1].home==Home::copy);
    }
    {   // WHEEL: a gun chosen for this arm while the other holds a power or Heart: the gun is this arm's copy and the item is equipped again
        for(const Held pw:{Held::power,Held::gadget,Held::heart}) {
            ArmSet s;Clock c;engine(s,c,pw,false);   // left arm holds it
            s.wheel_commit(1,c.t,c.rev);s.wheel_choice(1,false,c.t);
            const Fx fx=engine(s,c,Held::pistol,false);assert(fx.restore_slot1);
            assert(s.copy_at(1)==Held::pistol && s.a[0].what==pw && s.a[0].home==Home::slot1 && s.derive().slot1_arm==0 && s.valid());
            engine(s,c,pw,false);assert(s.a[0].what==pw && s.copy_at(1)==Held::pistol);   // the engine restored it: nothing moves
        }
    }
    {   // v1041 (headset v1040, journal 26174343): the arm holds a pistol copy, the other a power; a wheel choice makes it a crossbow copy.
        // The pistol copy is displaced (fx.copy_displaced: the caller drops it with gun_drop), the crossbow copy is the arm's at once, the power stays.
        ArmSet s;Clock c;engine(s,c,Held::power,false);s.set_copy(1,Held::pistol,c.t);
        s.wheel_commit(1,c.t,c.rev);s.wheel_choice(1,false,c.t);
        const Fx fx=engine(s,c,Held::crossbow,false);
        assert((fx.copy_displaced&2u) && fx.restore_slot1 && s.copy_at(1)==Held::crossbow && s.a[0].what==Held::power && s.valid());
    }
    {   // WHEEL POWER SWAP: the arm that holds Blink picks a gun: the gun becomes its copy, Blink moves to the other (empty) arm
        ArmSet s;Clock c;engine(s,c,Held::power,false);
        s.wheel_commit(0,c.t,c.rev);s.wheel_choice(0,false,c.t);
        const Fx fx=engine(s,c,Held::pistol,false);assert(fx.restore_slot1 && (fx.power_moved&2u));
        assert(s.copy_at(0)==Held::pistol && s.a[1].what==Held::power && s.derive().slot1_arm==1 && s.valid());
        ArmSet t;Clock d;engine(t,d,Held::power,false);t.set_copy(1,Held::crossbow,d.t);
        t.wheel_commit(0,d.t,d.rev);t.wheel_choice(0,false,d.t);
        const Fx f2=engine(t,d,Held::pistol,false);assert(!f2.restore_slot1 && t.a[0].what==Held::pistol && t.a[0].home==Home::slot1 && t.copy_at(1)==Held::crossbow);   // other arm busy: the power is gone, the gun native
    }
    {   // WHEEL: a non-gun chosen replaces the held item; the other arm's gun becomes a copy; the sword in the opening arm leaves only that arm
        ArmSet s;Clock c;s.sword_take(1,c.t);engine(s,c,Held::none,true);s.hip_draw(0,c.t,c.rev);engine(s,c,Held::pistol,true);
        s.wheel_commit(1,c.t,c.rev);s.wheel_choice(1,false,c.t);
        const Fx fx=engine(s,c,Held::heart,true);assert((fx.sword_left&2u) && s.a[1].what==Held::heart && s.a[0].home==Home::copy && s.a[0].what==Held::pistol && s.valid());
        assert(s.derive().slot1_arm==1 && s.derive().sword_arm==0);
        engine(s,c,Held::heart,true,false);idle(s,c,Held::heart,true,200);   // the engine still has the sword out: not re-placed anywhere
        assert(s.sword_holder()<0 && s.a[0].what==Held::pistol);
        engine(s,c,Held::heart,false);assert(s.sword_holder()<0 && !s.sword_leaving);
    }
    {   // engine truth: ammo out / unequip clears the arm; a kind change updates it in place; the seat stays
        ArmSet s;Clock c;s.hip_draw(0,c.t,c.rev);engine(s,c,Held::gadget,false);assert(s.a[0].what==Held::gadget);
        engine(s,c,Held::none,false);assert(s.a[0].what==Held::none && s.derive().slot1_arm==0);
        engine(s,c,Held::pistol,false);assert(s.a[0].what==Held::pistol);
        engine(s,c,Held::crossbow,false);assert(s.a[0].what==Held::crossbow && s.a[0].home==Home::slot1);
        ArmSet t;Clock d;engine(t,d,Held::pistol,false);assert(t.a[0].what==Held::pistol);   // engine-initiated: the sticky arm
    }
    {   // an intermediate report that does not settle is not applied (flicker through the equip)
        ArmSet s;Clock c;s.hip_draw(1,c.t,c.rev);++c.rev;s.native_changed({Held::none,false,c.rev},c.t);c.t+=20;++c.rev;s.native_changed({Held::pistol,false,c.rev},c.t);
        assert(s.a[1].what==Held::none);c.t+=ArmSet::settle_ms;s.native_changed({Held::pistol,false,c.rev},c.t);assert(s.a[1].what==Held::pistol);
    }
    {   // a gadget catch: the arm claims slot 1 when it is free; refused with a holder
        ArmSet s;Clock c;assert(!s.catch_gadget(1,c.t,c.rev).refused && s.derive().slot1_arm==1);
        engine(s,c,Held::gadget,false);assert(s.a[1].what==Held::gadget);
        // v1046: a free hand catches even when the other arm holds a gun natively: the take lands in the catching arm, the gun stays in the other as its copy
        ArmSet t;Clock d;engine(t,d,Held::pistol,false);assert(t.a[0].what==Held::pistol && t.can_catch_gadget(1));
        assert(!t.catch_gadget(1,d.t,d.rev).refused && t.pend[1].on && t.a[0].what==Held::pistol && t.valid());   // the ticket only: the other arm is untouched until the arrival
        engine(t,d,Held::heart,false);assert(t.a[1].what==Held::heart && t.a[1].home==Home::slot1 && t.copy_at(0)==Held::pistol && t.derive().slot1_arm==1 && t.valid());
        ArmSet u;Clock e;engine(u,e,Held::power,false);assert(u.can_catch_gadget(1) && !u.catch_gadget(1,e.t,e.rev).refused);
        engine(u,e,Held::heart,false);assert(u.a[1].what==Held::heart && u.a[0].what==Held::none && u.valid());   // a power in the other arm is put away
        ArmSet w;Clock f;w.set_copy(1,Held::pistol,f.t);assert(!w.can_catch_gadget(1) && w.catch_gadget(1,f.t,f.rev).refused && w.copy_at(1)==Held::pistol);   // a hand holding a gun copy is not free
        ArmSet x;Clock g;x.hip_draw(0,g.t,g.rev);assert(!x.can_catch_gadget(1) && x.catch_gadget(1,g.t,g.rev).refused);   // the other arm's request is outstanding
    }
    {   // release / test copies; guard weapons are copies only
        ArmSet s;Clock c;s.set_copy(1,Held::guard_sword,c.t);assert(s.copy_at(1)==Held::guard_sword && s.valid());
        const Fx fx=s.pickup(0,Held::guard_pistol,true,c.t,c.rev);assert(!fx.native && s.copy_at(0)==Held::guard_pistol);
        s.release(0);assert(s.copy_at(0)==Held::none && s.copy_at(1)==Held::guard_sword && s.a[0].home==Home::none);
        assert(s.set_copy(0,Held::power,c.t).refused);
    }
    {   // a native item arriving in an arm that holds a copy displaces the copy (it falls); the other arm is untouched
        ArmSet s;Clock c;s.set_copy(0,Held::pistol,c.t);s.set_copy(1,Held::crossbow,c.t);
        s.wheel_commit(0,c.t,c.rev);s.wheel_choice(0,false,c.t);
        const Fx fx=engine(s,c,Held::heart,false);assert((fx.copy_displaced&1u) && s.a[0].what==Held::heart && s.copy_at(1)==Held::crossbow);
    }
    {   // property: random events on one arm never change the other arm's item, except the power swap moving a power into an empty one
        for(unsigned round=0;round<400;++round) {
            ArmSet s;Clock c;Held eng=Held::none;bool sw=false;
            for(unsigned step=0;step<250;++step) {
                const unsigned h=rnd(2),o=h^1u,which=rnd(14);const Arm before=s.a[o];const Plan pb=s.derive();(void)pb;
                Fx fx;bool local=true;
                switch(which) {
                case 0:fx=s.sword_take(h,c.t);break;
                case 1:fx=s.hip_draw(h,c.t,c.rev);break;
                case 2:fx=s.pickup(h,rnd(2)?Held::pistol:Held::crossbow,rnd(2)!=0,c.t,c.rev);break;
                case 3:fx=s.pickup(h,rnd(2)?Held::guard_sword:Held::guard_pistol,true,c.t,c.rev);break;
                case 4:fx=s.catch_gadget(h,c.t,c.rev);break;
                case 5:s.release(h);break;
                case 6:fx=s.set_copy(h,rnd(2)?Held::pistol:Held::none,c.t);break;
                case 7:s.wheel_open(c.t);break;
                case 8:fx=s.wheel_commit(h,c.t,c.rev);break;
                case 9:fx=s.wheel_choice(h,rnd(2)!=0,c.t);break;
                default: { // engine truth: anything, time passes
                    local=false;c.t+=rnd(200);if(rnd(3)==0) {++c.rev;const Held k[]={Held::none,Held::pistol,Held::crossbow,Held::gadget,Held::heart,Held::power};eng=k[rnd(6)];}
                    if(rnd(5)==0) sw=!sw;fx=s.native_changed({eng,sw,c.rev},c.t);break; }
                }
                assert(s.valid());
                const Plan p=s.derive();assert(p.slot1_arm!=p.sword_arm && p.cross==((p.slot1_arm==1?1u:0u)|(p.sword_arm==0?2u:0u)));
                if(local) {
                    const bool moved_in=(fx.power_moved>>o)&1u;
                    // wheel_choice(same) copies a gun into arm h only; nothing here may touch arm o's item except a power moving in
                    // v1090: or a power the other arm held moving to arm h (the same power chosen from h's wheel)
                    const bool moved_out=which==9 && ((fx.power_moved>>h)&1u) && (hops(before.what) || before.what==Held::gadget) && s.a[o].what==Held::none;   // v1284: a power; v1515: or a gadget (the latest choice wins)
                    assert(s.a[o].what==before.what || (moved_in && before.what==Held::none) || moved_out);
                    // the other arm's copy never changes through a local event
                    if(before.home==Home::copy) assert(s.a[o].home==Home::copy && s.a[o].what==before.what);
                }
                c.t+=rnd(40);
            }
        }
    }
    {   // v1284 I5 (user, v1282 headset): the Timepiece in one hand, the crossbow chosen with the SAME hand: that hand gets the crossbow, the Timepiece is
        // put away, the other hand is unchanged (whatever it holds); mirrored. Before v1284 the Timepiece (a "power") went to the other hand (copy_restore,
        // slot1_restore, slot1_handover in the v1282 log).
        const Arm others[]={{Held::none,Home::none},{Held::sword,Home::slot0},{Held::pistol,Home::copy},{Held::crossbow,Home::copy},{Held::guard_sword,Home::copy}};
        for(unsigned h=0;h<2;++h) for(const Arm& other:others) {
            matrix::World w;w.s.a[h]={Held::timepiece,Home::slot1};w.s.a[h^1u]=other;w.s.rest_slot1=h;w.e1=Held::timepiece;w.prev1=w.e1;w.sw=other.what==Held::sword;matrix::settle(w);
            bool same=false;Held chosen{};matrix::act(w,h,matrix::wheel,Held::crossbow,same,chosen);
            assert(w.s.a[h].what==Held::crossbow && w.s.a[h].home==Home::slot1 && w.e1==Held::crossbow);
            assert(w.s.a[h^1u].what==other.what && w.s.a[h^1u].home==other.home && w.s.valid() && !w.s.pend[0].on && !w.s.pend[1].on);
            // and putting it away again: the other hand still unchanged, the Timepiece does not come back anywhere
            matrix::act(w,h,matrix::put_away,Held::none,same,chosen);
            assert(w.s.a[h].what==Held::none && w.s.a[h^1u].what==other.what && w.s.a[h^1u].home==other.home);
        }
        // a crossbow copy in one hand put away while the Timepiece is in the other: the Timepiece's hand is unchanged
        for(unsigned h=0;h<2;++h) {
            matrix::World w;w.s.a[h^1u]={Held::timepiece,Home::slot1};w.s.a[h]={Held::crossbow,Home::copy};w.s.rest_slot1=h^1u;w.e1=Held::timepiece;w.prev1=w.e1;matrix::settle(w);
            bool same=false;Held chosen{};matrix::act(w,h,matrix::put_away,Held::none,same,chosen);
            assert(w.s.a[h].what==Held::none && w.s.a[h^1u].what==Held::timepiece && w.s.a[h^1u].home==Home::slot1 && w.e1==Held::timepiece);
        }
        // a power still swaps (the one exception): Blink in the left, a gun chosen with the left, the right empty -> Blink moves right
        {matrix::World w;w.s.a[0]={Held::power,Home::slot1};w.e1=Held::power;w.prev1=w.e1;matrix::settle(w);
         bool same=false;Held chosen{};matrix::act(w,0,matrix::wheel,Held::crossbow,same,chosen);
         assert(w.s.copy_at(0)==Held::crossbow && w.s.a[1].what==Held::power && w.e1==Held::power);}
        std::puts("v1284 I5: Timepiece hand chooses a crossbow -> crossbow there, Timepiece put away, other hand unchanged (both hands, 5 other contents)");
    }
    {   // v1517: a wheel choice resolved by the same-item fallback keeps a late window (late_ms): the slow equip still goes to the arm that chose
        const auto setup=[](ArmSet& s,Clock& c) {   // arm 1 holds slot 1 (pistol); arm 0 commits a wheel; the engine changes nothing for 800 ms
            s.a[1]={Held::pistol,Home::slot1};s.rest_slot1=1;engine(s,c,Held::pistol,false);assert(s.slot1_holder()==1);
            s.wheel_open(c.t);s.wheel_commit(0,c.t,c.rev);idle(s,c,Held::pistol,false,ArmSet::same_fallback_ms+100);
            assert(!s.pend[0].on && s.late[0].on);};
        {   // ~1.5 s after the commit a new slot-1 item arrives: it is arm 0's, not arm 1's
            ArmSet s;Clock c;setup(s,c);idle(s,c,Held::pistol,false,600);
            const Fx fx=engine(s,c,Held::crossbow,false);
            assert((fx.arrived&1u) && !(fx.arrived&2u) && s.a[0].what==Held::crossbow && s.a[0].home==Home::slot1 && !s.late[0].on && s.valid());
            assert(s.a[1].what==Held::pistol && s.a[1].home==Home::copy);   // the old holder keeps its gun as a copy
        }
        {   // past late_ms the window is gone: the arrival lands where slot 1 was (arm 1), no ticket
            ArmSet s;Clock c;setup(s,c);idle(s,c,Held::pistol,false,ArmSet::late_ms+100);
            assert(!s.late[0].on);const Fx fx=engine(s,c,Held::crossbow,false);
            assert(!(fx.arrived&3u) && s.a[1].what==Held::crossbow && s.a[1].home==Home::slot1 && s.a[0].home!=Home::slot1);
        }
        {   // a newer request (the other arm's wheel) clears the window: the arrival is that request's
            ArmSet s;Clock c;setup(s,c);idle(s,c,Held::pistol,false,300);
            s.wheel_commit(1,c.t,c.rev);assert(!s.late[0].on && !s.late[1].on);
            const Fx fx=engine(s,c,Held::crossbow,false);
            assert((fx.arrived&2u) && !(fx.arrived&1u) && s.a[1].what==Held::crossbow && s.a[1].home==Home::slot1);
        }
        {   // the same revision never counts as an arrival
            ArmSet s;Clock c;setup(s,c);const Fx fx=engine(s,c,Held::pistol,false,false);
            assert(!fx.arrived && s.late[0].on);
        }
        std::puts("v1517: late window: arrival within late_ms -> choosing arm; after it / after a newer request -> not");
    }
    {   // v1518: the late window beats an OLDER pending ticket; same_fallback delays the "same item" guess
        {   // arm 1 chose a DIFFERENT item (hook: chosen 2); arm 0 commits within the settle (arm 1's ticket is held over); arm 0's fallback restores
            // arm 1's ticket; the equip that lands ~1.5 s after arm 0's commit is the newest choice's: arm 0
            ArmSet s;Clock c;engine(s,c,Held::none,false,false);
            s.wheel_open(c.t);s.wheel_commit(1,c.t,c.rev);assert(s.wheel_choice(1,false,c.t).arrived==0 && s.pend[1].chosen==2);
            c.t+=30;s.wheel_commit(0,c.t,c.rev);assert(s.held_over[1].on && !s.pend[1].on && s.pend[0].on);
            idle(s,c,Held::none,false,ArmSet::same_fallback_ms+100);
            assert(s.pend[1].on && s.pend[1].chosen==2 && s.late[0].on && s.pend[1].ticket<s.late[0].ticket);   // the older ticket is back
            idle(s,c,Held::none,false,600);
            const Fx fx=engine(s,c,Held::crossbow,false);
            assert((fx.arrived&1u) && !(fx.arrived&2u) && s.a[0].what==Held::crossbow && s.a[0].home==Home::slot1 && s.valid());
        }
        {   // same_fallback 2000: a choice arriving at 1.5 s goes through its normal ticket, no fallback effects before it
            ArmSet s;Clock c;s.same_fallback=2000;
            s.a[1]={Held::pistol,Home::slot1};s.rest_slot1=1;engine(s,c,Held::pistol,false);
            s.wheel_open(c.t);s.wheel_commit(0,c.t,c.rev);
            const Fx before=idle(s,c,Held::pistol,false,1500);
            assert(!before.same_copy && before.power_moved==0 && s.pend[0].on && !s.late[0].on && s.a[1].home==Home::slot1 && s.a[0].what==Held::none);
            const Fx fx=engine(s,c,Held::crossbow,false);
            assert((fx.arrived&1u) && !(fx.arrived&2u) && !fx.same_copy && fx.power_moved==0 && s.a[0].what==Held::crossbow && s.a[0].home==Home::slot1 && s.valid());
        }
        std::puts("v1518: late window beats an older ticket (held-over restore); same_fallback 2000 -> normal ticket, no fallback effects");
    }
    matrix::run();
    assert(matrix::failures==0);
    {   // I4 note: a ticketed request the engine never answers expires after pend_ms (3.5 s: late wheel landings up to 3 s are real), not 2 s
        ArmSet s;Clock c;s.hip_draw(1,c.t,c.rev);idle(s,c,Held::none,false,2000);assert(s.pend[1].on);
        const Fx fx=idle(s,c,Held::none,false,ArmSet::pend_ms-2000+100);assert((fx.expired&2u) && !s.pend[1].on);
    }
    std::puts("arm_state_check: ok");
    return 0;
}
