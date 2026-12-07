// 2026-12-05 lab (H4; user, headset v1641: "weapons now can push things, which is good, but it seems like they don't have weight, and they
// also kind of jump a lot when I push something with them"; his status: gun side 1950 contact frames / 40.9 s, 12.1 plane changes/s, 6.9
// reversals/s, 112.7 mm max jump; hits world 687, NPC 440, dynamic 64, held 413). Offline, no game: one armed hand's weapon chain of
// dxgi_probe.cpp's weapon block - the strict blade query (posted every render frame at 90 Hz, cast by an emulated game thread at 60 Hz +-20%,
// the last completion read back while <= 100 ms old) classified as the game's lambda does -> WeaponCollision::update -> the drawn weapon ->
// (after) WeaponHeft - against boxes: the world (a table, two walls), an NPC (a transient plane) and one light loose prop the contact service
// pushes (60 Hz: the DRAWN weapon's segment overlapping the prop drives it at min(1, 6 kg / m) of the weapon's speed into it plus a depth
// spring, at most 400 N dt / m a write; table friction 3 m/s^2; a wall behind it stops it; PropDrag tells blocked as the service does).
// The hand clamp (hand_clamp.hpp, another helper's) is left out: the controller's grip is the grip the weapon sweep gets.
//   before  v1641: a prop the contact pushes (pushable: not blocked) passes (BladeHit::held), a blocked one is a transient plane (dynamic); any
//           answer with news drops transient planes (the slid cast's too); no heft
//   fix     before + transient planes replaced only by controller answers, the damped return (8 mm a 90 Hz frame at most), the held tilt
//   after   fix + every light loose prop passes, blocked or not, and the drawn weapon is weighed by the prop its body touches (WeaponHeft fed
//           what NativeHandContact::weapon_touch publishes: normal, mass, depth, blocked; blocked or deeper than 2.5 cm = it stops)
// Metrics on the drawn weapon's tip (its offset from the controller's tip): the largest per-frame jump (mm), reversals per second (two
// consecutive drawn-tip steps over 5 mm more than 90 degrees apart, over the run), WeaponCollision's plane changes per second of contact; for
// the prop pushes: the heft lag at the end of the push (controller tip minus drawn tip along the push, mm), its largest, and the prop's travel.
// Run: cmd //c "build\\check-one.cmd weapon_heft_lab".
#include "../src/weapon_collision.hpp"
#include "../src/weapon_heft.hpp"
#include "../src/hand_contact.hpp"
#include <cstdio>
#include <functional>
#include <cstdlib>
#include <string>
#include <vector>
using namespace d2vr;
#define CHECK(x) do{if(!(x)){std::printf("FAIL %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)

namespace {
constexpr double pi=3.14159265358979323846;
enum : std::uintptr_t {world_entity=1,npc_entity=60,prop_entity=70};
struct Box {Vec3 lo,hi;std::uintptr_t entity;};
Vec3 closest(const Box& b,Vec3 p) {return {std::clamp(p.x,b.lo.x,b.hi.x),std::clamp(p.y,b.lo.y,b.hi.y),std::clamp(p.z,b.lo.z,b.hi.z)};}
double signed_distance(const Box& b,Vec3 p) {
    const Vec3 c=closest(b,p);
    if(length(p-c)>0) return length(p-c);
    return -std::min({p.x-b.lo.x,b.hi.x-p.x,p.y-b.lo.y,b.hi.y-p.y,p.z-b.lo.z,b.hi.z-p.z});
}
Vec3 face_normal(const Box& b,Vec3 p) {   // p inside: the face of least depth
    const double depth[6]{p.x-b.lo.x,b.hi.x-p.x,p.y-b.lo.y,b.hi.y-p.y,p.z-b.lo.z,b.hi.z-p.z};
    const Vec3 normal[6]{{-1,0,0},{1,0,0},{0,-1,0},{0,1,0},{0,0,-1},{0,0,1}};
    return normal[std::min_element(depth,depth+6)-depth];
}
// The engine's closest-hit sphere sweep (weapon_contact_lab.cpp's): a box edge reports the rounded normal.
std::optional<CollisionHit> cast(const std::vector<Box>& boxes,Vec3 from,Vec3 to,double r) {
    std::optional<CollisionHit> best;double best_t=2;const Vec3 d=to-from;
    for(const auto& b:boxes) {
        const auto f=[&](double t) {const Vec3 p=from+d*t;return length(p-closest(b,p))-r;};
        if(f(0)<=0) {
            const Vec3 c=closest(b,from);Vec3 n=from-c;
            n=length(n)<1e-9?face_normal(b,from):n*(1/length(n));
            if(best_t>0) {best_t=0;best=CollisionHit{c,n,0,b.entity};}
            continue;
        }
        double lo=0,hi=1;const double g=(std::sqrt(5.)-1)/2;double x1=hi-g*(hi-lo),x2=lo+g*(hi-lo),f1=f(x1),f2=f(x2);
        for(int i=0;i<60;++i) {if(f1<f2) {hi=x2;x2=x1;f2=f1;x1=hi-g*(hi-lo);f1=f(x1);} else {lo=x1;x1=x2;f1=f2;x2=lo+g*(hi-lo);f2=f(x2);}}
        double tmin=(lo+hi)*.5;if(f(1)<f(tmin)) tmin=1;
        if(f(tmin)>0) continue;
        double a=0,c=tmin;for(int i=0;i<50;++i) {const double m=(a+c)*.5;if(f(m)>0) a=m;else c=m;}
        if(c>=best_t) continue;
        const Vec3 centre=from+d*c,point=closest(b,centre);Vec3 n=centre-point;
        n=length(n)>1e-9?n*(1/length(n)):d*(-1/length(d));
        best_t=c;best=CollisionHit{point,n,c,b.entity};
    }
    return best;
}
struct Rng {std::uint64_t s;double uniform() {s^=s<<13;s^=s>>7;s^=s<<17;return static_cast<double>(s>>11)*(1./9007199254740992.);}
    double normal() {double a=0;for(int i=0;i<4;++i) a+=uniform();return (a-2)*std::sqrt(3.);}};
Vec3 rotate_about(Vec3 v,Vec3 axis,double angle) {return v*std::cos(angle)+cross(axis,v)*std::sin(angle)+axis*(dot(axis,v)*(1-std::cos(angle)));}

struct Weapon {const char* name;double length,radius;};
const Weapon pistol{"pistol",.36,.035},sword{"sword",.65,0};
struct Prop {double mass{};Vec3 lo{},hi{};Vec3 v{};PropDrag drag;double wall=1e9;};   // wall: the prop's +x face never passes it
struct Scenario {
    std::string name;const Weapon* w;std::vector<Box> world;std::optional<Prop> prop;
    Vec3 grip,dir;std::function<Vec3(double)> path;double seconds;bool jitter;double push_end=0;   // push_end: the heft lag is read here
};
struct Result {double jump_mm{},rev_s{},planes_s{},lag_end_mm{},lag_max_mm{},travel_mm{},contact_s{},heft_step_mm{},return_mm{};};   // return_mm: the largest frame step while the offset shrinks after a clear answer (the release)

enum class Mode {before,fix,after};
const char* mode_name(Mode m) {return m==Mode::before?"before":m==Mode::fix?"fix":"after";}
Result run(const Scenario& sc,Mode mode,double hz=90) {
    const bool after=mode==Mode::after;
    const Weapon& w=*sc.w;const double dt=1/hz,service=1./60;
    CollisionConfig cc;if(mode==Mode::before) {cc.slid_drops_transient=true;cc.linear_return=true;cc.tilt_hold=0;}   // v1641
    WeaponCollision wc{cc};WeaponHeft heft;
    std::optional<Prop> prop=sc.prop;
    Rng rng{0x9e3779b97f4a7c15ull};
    // the game thread (slot 1): the last post is cast every 1/60 s +-20%; the last completion is read back while <= 100 ms old
    struct Req {Vec3 a,b;std::uint64_t id;bool valid;} req{};struct Ans {Vec3 a,b;std::uint64_t id;std::optional<CollisionHit> hit;double tick;bool valid;} ans{};
    double next_cast=.5*dt,next_service=service,t=0;
    // the loose-prop list the service publishes (mass, blocked)
    bool prop_blocked=false;std::optional<HeftContact> touch;double touch_at=-1;   // NativeHandContact::weapon_touch
    Vec3 drawn_from{},drawn_to{},drawn_v{},last_drawn_to{};bool has_drawn=false;
    Result out{};Vec3 last_off{},last_step{},last_tip{};bool has_off=false,has_step=false;int reversals=0;
    const auto boxes=[&] {auto b=sc.world;if(prop) b.push_back({prop->lo,prop->hi,prop_entity});return b;};
    const int frames=static_cast<int>(sc.seconds*hz);
    for(int k=0;k<frames;++k) {
        t+=dt;
        // the game thread and the contact service up to now
        while(next_cast<=t || next_service<=t) {
            if(next_cast<=next_service) {
                if(req.valid) {ans={req.a,req.b,req.id,cast(boxes(),req.a,req.b,WeaponCollision::cast_radius(w.radius)),next_cast,true};req.valid=false;}
                next_cast+=service*(1+.2*(2*rng.uniform()-1));
            } else {
                if(prop && has_drawn) {
                    auto& p=*prop;
                    p.drag.observe(p.v,next_service);
                    prop_blocked=p.drag.blocked(next_service);
                    // the drawn weapon's segment against the prop: deepest point
                    const Box pb{p.lo,p.hi,prop_entity};double depth=-1;Vec3 n{};
                    for(int i=0;i<=24;++i) {const Vec3 q=drawn_from+(drawn_to-drawn_from)*(i/24.);const double d=signed_distance(pb,q);
                        if(w.radius+.005-d>depth) {depth=w.radius+.005-d;const Vec3 c=closest(pb,q);n=length(q-c)>1e-9?(q-c)*(1/length(q-c)):face_normal(pb,q);}}
                    if(depth>0) {touch=HeftContact{n,p.mass,std::max(0.,depth-.005),prop_blocked};touch_at=next_service;} else touch.reset();
                    if(depth>0 && !prop_blocked) {
                        const double into=std::max(0.,-dot(drawn_v,n)),follow=std::min(1.,6./p.mass);
                        double along=follow*into+std::min(.3,10*std::max(0.,depth-.003))+p.drag.compensation();
                        const double now_along=dot(p.v,n*-1.);
                        along=std::min(along,now_along+400.*service/p.mass);
                        if(along>now_along+.02) {p.v=p.v+n*-1.*(along-now_along);p.v.z=0;p.drag.wrote(p.v,next_service);}
                    }
                }
                if(prop) {   // physics: friction, the wall
                    auto& p=*prop;const double sp=length(p.v);
                    p.v=sp>3*service?p.v*((sp-3*service)/sp):Vec3{};
                    Vec3 step=p.v*service;
                    if(p.hi.x+step.x>p.wall) {step.x=std::max(0.,p.wall-p.hi.x);p.v.x=0;}
                    p.lo=p.lo+step;p.hi=p.hi+step;
                }
                next_service+=service;
            }
        }
        // the controller
        Vec3 grip=sc.grip+sc.path(t),dir=sc.dir;
        if(sc.jitter) {grip=grip+Vec3{rng.normal(),rng.normal(),rng.normal()}*.0005;
            const Vec3 axis=unit(Vec3{rng.normal(),rng.normal(),rng.normal()+1e-9});dir=rotate_about(dir,axis,rng.normal()*.2*pi/180);}
        const std::optional<HeftContact> contact=touch && t-touch_at<=.15?touch:std::nullopt;
        const auto query=[&](Vec3 a,Vec3 b,std::uint64_t id)->std::optional<BladeAnswer> {
            req={a,b,id,true};
            if(!ans.valid || t-ans.tick>.1) return std::nullopt;
            BladeAnswer r{ans.id,ans.a,ans.b,ans.hit};
            if(r.hit) {
                if(r.hit->entity==npc_entity) r.hit->kind=BladeHit::npc;
                else if(r.hit->entity==prop_entity) {
                    r.hit->kind=!after && prop_blocked?BladeHit::dynamic:BladeHit::held;
                }
            }
            return r;
        };
        const auto r=wc.update(0,dt,grip,dir,w.length,query,{},w.radius);
        Vec3 g=r.grip;const Vec3 d=r.blade_dir?unit(*r.blade_dir):unit(dir);
        if(after) {const Vec3 o=heft.step(0,dt,g,contact);g=g+o;}
        const Vec3 tip=g+d*w.length,raw_tip=grip+unit(dir)*w.length;
        // the drawn weapon the contact service reads next
        if(has_drawn) drawn_v=(tip-last_drawn_to)*(1/dt);
        last_drawn_to=tip;drawn_from=g;drawn_to=tip;has_drawn=true;
        // metrics
        const Vec3 off=tip-raw_tip;
        if(has_off) out.jump_mm=std::max(out.jump_mm,length(off-last_off)*1000);
        if(has_off && length(off)<length(last_off) && ans.valid && !ans.hit) out.return_mm=std::max(out.return_mm,length(off-last_off)*1000);
        if(const char* tr=std::getenv("HEFT_TRACE");tr && sc.name==tr && hz==(std::getenv("HEFT_HZ")?std::atof(std::getenv("HEFT_HZ")):90.) && mode==Mode::after)
            std::printf("  t=%.3f ans=%llu%s %s shift=%.1f turn=%.1fdeg off=(%.1f %.1f %.1f) jump=%.1f\n",t,static_cast<unsigned long long>(ans.id>>1),ans.id&1?"s":"c",
                ans.valid?(ans.hit?"hit":"clear"):"none",length(r.shift)*1000,r.blade_dir?std::acos(std::clamp(dot(unit(*r.blade_dir),unit(dir)),-1.,1.))*57.3:0.,off.x*1000,off.y*1000,off.z*1000,has_off?length(off-last_off)*1000:0.);
        last_off=off;has_off=true;
        if(k>0) {const Vec3 st=tip-last_tip;
            if(length(st)>.005 && has_step && length(last_step)>.005 && dot(st,last_step)<0) ++reversals;
            last_step=st;has_step=true;}
        last_tip=tip;
        const double lag=dot(raw_tip-tip,sc.dir)*1000;
        out.lag_max_mm=std::max(out.lag_max_mm,lag);
        if(sc.push_end>0 && t<=sc.push_end) out.lag_end_mm=lag;
    }
    const auto& st=wc.stats(0);
    out.contact_s=st.seconds;out.planes_s=st.seconds>0?st.plane_changes/st.seconds:0;out.rev_s=reversals/sc.seconds;
    out.heft_step_mm=heft.stats(0).max_step_m*1000;
    if(prop && sc.prop) out.travel_mm=(prop->lo.x-sc.prop->lo.x)*1000;
    return out;
}
}  // namespace

int main() {
    std::vector<Scenario> cases;
    const Box floor{{-5,-5,-1},{5,5,0},world_entity};
    // pushes: a 20 cm box on the floor, its near face at x = .5; the pistol (barrel +x, 0.1 m up) from 5 cm short, 0.3 m/s for 1 s, held 0.4 s, back
    const auto push_path=[](double t) {const double x=t<1?.3*t:t<1.4?.3:.3-.3*(t-1.4);return Vec3{x,0,0};};
    for(const double m:{.1,.5,2.,10.}) {
        Prop p;p.mass=m;p.lo={.5,-.1,0};p.hi={.7,.1,.2};
        char name[32];std::snprintf(name,sizeof name,"push %.1f kg",m);
        cases.push_back({name,&pistol,{floor},p,{.5-.05-pistol.length,0,.1},{1,0,0},push_path,2.2,true,1.});
    }
    {   // blocked: the 2 kg box 1 cm off a wall; pressed 8 cm past the face, then slid sideways 5 cm/s while pressing
        Prop p;p.mass=2;p.lo={.5,-.1,0};p.hi={.7,.1,.2};p.wall=.71;
        cases.push_back({"blocked 2 kg",&pistol,{floor,{{.71,-2,0},{1,2,2},world_entity}},p,{.5-.05-pistol.length,0,.1},{1,0,0},
            [](double t) {return Vec3{std::min(.13,.3*t),t>1?.05*(t-1):0.,0};},3.,true,1.});
    }
    {   // an NPC (a transient plane): the pistol pressed 4 cm into a standing guard's box (the hold-off it needs, 8.5 cm, is within max_push), held
        // with jitter, slid sideways; "npc deep": 6 cm (10.5 cm needed: the bound holds, the blade stays partly inside)
        cases.push_back({"npc press",&pistol,{floor,{{.5,-.25,0},{.8,.25,1.8},npc_entity}},std::nullopt,{.5-.05-pistol.length,0,1.2},{1,0,0},
            [](double t) {return Vec3{std::min(.09,.3*t),t>1?.05*(t-1):0.,0};},3.,true});
        cases.push_back({"npc deep",&pistol,{floor,{{.5,-.25,0},{.8,.25,1.8},npc_entity}},std::nullopt,{.5-.05-pistol.length,0,1.2},{1,0,0},
            [](double t) {return Vec3{std::min(.11,.3*t),t>1?.05*(t-1):0.,0};},3.,true});
        cases.push_back({"npc press sword",&sword,{floor,{{.5,-.25,0},{.8,.25,1.8},npc_entity}},std::nullopt,{.5-.05-sword.length,0,1.2},{1,0,0},
            [](double t) {return Vec3{std::min(.11,.3*t),t>1?.05*(t-1):0.,0};},3.,true});
    }
    {   // a table (top z .75, x .4-1.2, y -.6-.6): the pistol pointing down 45 deg onto the top near its edge, pressed 4 cm, slid along y past
        // the corner (y .6) and back
        const Box table{{.4,-.6,0},{1.2,.6,.75},world_entity};
        const Vec3 dir=unit(Vec3{1,0,-1});
        cases.push_back({"table edge slide",&pistol,{floor,table},std::nullopt,Vec3{.45,0,.75}-dir*(pistol.length-.04),dir,
            [](double t) {return Vec3{0,t<2?.4*t:.8-.4*(t-2),0};},4.,true});
        cases.push_back({"table edge sword",&sword,{floor,table},std::nullopt,Vec3{.45,0,.75}-dir*(sword.length-.04),dir,
            [](double t) {return Vec3{0,t<2?.4*t:.8-.4*(t-2),0};},4.,true});
    }
    {   // a concave corner of two walls (x > 1, y > .5): the sword pressed into it, stirred in a small circle
        const Vec3 dir=unit(Vec3{1,1,0});
        cases.push_back({"wall corner sword",&sword,{floor,{{1,-2,0},{2,2,2},world_entity},{{-2,.5,0},{2,2,2},world_entity}},std::nullopt,
            Vec3{1,.5,1}-dir*(sword.length-.05),dir,[](double t) {return Vec3{.03*std::cos(2*t),.03*std::sin(2*t),.02*std::sin(3*t)};},4.,true});
    }
    std::printf("%-20s %-6s %9s %8s %9s %9s %9s %10s %9s %9s %9s\n","case","mode","jump_mm","rev/s","planes/s","lag_end","lag_max","travel_mm","contact_s","heft_step","return_mm");
    std::vector<Result> before,after;
    for(const auto& c:cases) for(const Mode m:{Mode::before,Mode::fix,Mode::after}) {
        const auto r=run(c,m);if(m==Mode::before) before.push_back(r);if(m==Mode::after) after.push_back(r);
        std::printf("%-20s %-6s %9.1f %8.2f %9.2f %9.1f %9.1f %10.1f %9.2f %9.2f %9.1f\n",c.name.c_str(),mode_name(m),r.jump_mm,r.rev_s,r.planes_s,r.lag_end_mm,r.lag_max_mm,r.travel_mm,r.contact_s,r.heft_step_mm,r.return_mm);
    }
    // heft: lag grows with mass; light props barely slow the weapon; a blocked prop stops it at the surface; never a jump
    // cases: 0-3 pushes (.1 .5 2 10 kg), 4 blocked, 5 npc press, 6 npc deep, 7 npc sword, 8-10 world (table edge, table sword, wall corner)
    CHECK(after[0].lag_end_mm<after[1].lag_end_mm && after[1].lag_end_mm<after[2].lag_end_mm && after[2].lag_end_mm<after[3].lag_end_mm);
    CHECK(after[0].lag_end_mm<3 && after[1].lag_end_mm<10 && after[3].lag_end_mm>50);
    for(std::size_t i=0;i<after.size();++i) CHECK(after[i].heft_step_mm<15);   // the heft itself never jumps
    // blocked: the drawn weapon stops at the prop, no plane toggling (v1641: 17 reversals/s, 33 plane changes/s, 33 mm jumps)
    CHECK(before[4].rev_s>5 && after[4].rev_s==0 && after[4].planes_s==0 && after[4].jump_mm<10 && after[4].lag_end_mm>60);
    // a pistol pressed into an NPC: the transient plane no longer flips with the slid cast (v1641: 25 reversals/s, 35 plane changes/s)
    CHECK(before[5].rev_s>5 && after[5].rev_s==0 && after[5].planes_s==0 && after[5].jump_mm<10);
    // a pistol pressed past max_push into an NPC: the tilt no longer follows the jitter (v1641: 32 reversals/s)
    CHECK(before[6].rev_s>5 && after[6].rev_s==0);
    // the release off a surface: an ease of at most 8 mm a 90 Hz frame (v1641: a 3 m/s glide, 33 mm)
    for(std::size_t i=0;i<after.size();++i) CHECK(after[i].return_mm<=8.5);
    for(std::size_t i=8;i<after.size();++i) CHECK(after[i].jump_mm<=before[i].jump_mm && after[i].rev_s<=before[i].rev_s);   // the world: no worse
    // SteamVR at half rate (45 Hz, the user's v1604 slot hand-over): the same chain, every render step twice as long
    std::printf("\n45 Hz render\n");
    for(const auto& c:cases) for(const Mode m:{Mode::before,Mode::after}) {
        const auto r=run(c,m,45);
        std::printf("%-20s %-6s %9.1f %8.2f %9.2f %9.1f %9.1f %10.1f %9.2f %9.2f %9.1f\n",c.name.c_str(),mode_name(m),r.jump_mm,r.rev_s,r.planes_s,r.lag_end_mm,r.lag_max_mm,r.travel_mm,r.contact_s,r.heft_step_mm,r.return_mm);
    }
    std::printf("weapon_heft_lab OK\n");
}
