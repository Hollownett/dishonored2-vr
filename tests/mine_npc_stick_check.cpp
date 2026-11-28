// v1522 lab: a thrown mine's stuck flight (GadgetFlight, stick) lands on a living NPC's moving body and keeps the hit; any other moving
// body is flown through; without stick (or without the NPC test) a guard never stops it.
#define D2VR_TESTING 1
#include "../src/native_gadget_drop.hpp"
#include <cstdio>
using namespace d2vr;
using namespace d2vr::gadget_drop;

static int failures=0;
static void check(bool ok,const char* what) {std::printf("%s %s\n",ok?"PASS":"FAIL",what);if(!ok) ++failures;}

static constexpr std::uintptr_t guard=0x1000,crate=0x2000,floor_entity=0x3000;
static std::uintptr_t body_on_line=guard;   // the moving body standing at x = 2 (0.5 <= z <= 2)
// The world: that moving body (static_support false) and a static floor at z = 0.
static std::optional<WorldTraceHit> cast(Vec3 a,Vec3 b) {
    if(a.x<2 && b.x>=2) {
        const double t=(2-a.x)/(b.x-a.x);const Vec3 p=a+(b-a)*t;
        if(p.z>=.5 && p.z<=2) {WorldTraceHit h;h.point=h.centre=p;h.normal={-1,0,0};h.fraction=t;h.entity=body_on_line;h.static_support=false;h.body_handle=0x0100002a;return h;}
    }
    if(a.z>0 && b.z<=0) {
        const double t=a.z/(a.z-b.z);const Vec3 p=a+(b-a)*t;
        WorldTraceHit h;h.point=h.centre=p;h.normal={0,0,1};h.fraction=t;h.entity=floor_entity;return h;
    }
    return std::nullopt;
}
static GadgetFlight thrown(bool stick) {
    Launch l;l.pos={0,0,1.5f};l.vel={6,0,1};GadgetFlight f;f.launch(l);f.stick=stick;return f;
}
template<class Npc> static void fly(GadgetFlight& f,Npc&& npc) {for(unsigned i=0;i<300 && f.flying;++i) f.step(.02,cast,npc);}
static const auto is_guard=[](const WorldTraceHit& h){return h.entity==guard;};

int main() {
    {   // a living NPC on the line: the stuck flight lands on it, at its surface, and keeps the hit
        body_on_line=guard;auto f=thrown(true);fly(f,is_guard);
        check(!f.flying && f.on_npc,"a stuck flight lands on the NPC");
        check(f.stuck_hit && f.stuck_hit->entity==guard && f.stuck_hit->body_handle==0x0100002a,"the NPC hit is kept (entity, body handle)");
        check(std::abs(f.pos.x-(2-GadgetFlight::stick_lift))<1e-6 && f.pos.z>.5,"it sits on the NPC's surface, lifted off it");
        check(std::abs(dot(f.axis[2],Vec3{-1,0,0})-1)<1e-6,"its up is the NPC surface's normal");
        check(f.impact_vel.x>5,"the impact velocity is kept (the restick's re-sweep direction)");
    }
    {   // another moving body (a crate, a corpse the test refuses) on the line: flown through, lands on the floor
        body_on_line=crate;auto f=thrown(true);fly(f,is_guard);
        check(!f.flying && !f.on_npc && f.pos.x>2,"another moving body is flown through");
        check(f.stuck_hit && f.stuck_hit->entity==floor_entity && std::abs(f.axis[2].z-1)<1e-6,"it sticks to the floor behind it");
    }
    {   // the knob off (no NPC test, the v1521 two-argument step): the guard never stops it
        body_on_line=guard;auto f=thrown(true);for(unsigned i=0;i<300 && f.flying;++i) f.step(.02,cast);
        check(!f.on_npc && f.pos.x>2 && f.stuck_hit && f.stuck_hit->entity==floor_entity,"without the NPC test the guard is flown through");
    }
    {   // a dropped grenade (no stick): a guard never stops it either
        body_on_line=guard;auto f=thrown(false);fly(f,is_guard);
        check(!f.on_npc && f.pos.x>2 && !f.stuck_hit,"without stick the NPC test is not asked");
    }
    {   // a relaunch forgets the last landing
        body_on_line=guard;auto f=thrown(true);fly(f,is_guard);Launch l;l.pos={0,0,1.5f};l.vel={0,0,1};f.launch(l);
        check(!f.stuck_hit && !f.on_npc,"launch() clears the stuck hit");
    }
    std::printf(failures?"mine npc stick FAILED (%d)\n":"mine npc stick ALL PASS (%d failures)\n",failures);
    return failures?1:0;
}
