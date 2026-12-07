// 2026-12-05 lab (user, headset v1639: "Gun, crossbow, and pistol collision don't work at all. The barrel doesn't move anything... the sword tip
// and blade go through the objects. It should not go through, it should push the object instead"). Offline, no game: one held weapon's real
// surface (weapon_surface_data.hpp, posed by weapon_body_profile like the service) published at the render rate (90 Hz, HandMotion velocity
// at the body's sample point, as NativeHandContact::publish_weapon) and solved by the contact service at 60 Hz against one loose prop that
// moves at the velocity the solve writes (table friction 3 m/s^2). Props: a 0.3 kg bottle (24-gon hull, r 3.5 cm, 24 cm tall) and a 0.3 kg
// slab 2 cm thick (a standing book). Modes:
//   v1639   the shipped chain: the weapon sweep holds the drawn weapon off a dynamic prop (its segment radius + 1 cm skin: pistol .035,
//           crossbow .06, the blade's cast .02), the service solves the current pose only, every point, at the smoothed velocity
//   static  the same solve without the hold-off (the pushable prop is not a surface for the weapon sweep)
//   swept   no hold-off, weapon_swept_contact (the current pose first; when it pushes nothing, every point moved from the previous published
//           pose in 1 cm steps, the first pushing step, at its points' own speed; the deepest 16 points solved)
// Metrics: services that touched, velocity writes, how far the prop moved, the deepest the weapon surface got into the prop, whether the
// DRAWN weapon is wholly past the prop's far face when its move ends (PAST: the blade's back face at .5 m, a gun's muzzle beyond the bottle),
// and the solve's CPU per service (us_mean over every service of the run, us_max). SWEEP_STATS=1: candidates and solved points per service;
// SWEEP_TRACE=<case>: the swept mode per service. The hold-off is an emulation (immediate, per frame, along the move: WeaponCollision's real
// one answers a frame late and eases with tau 30 ms).
// Run: cmd //c "build\\check-one.cmd weapon_sweep_lab"; `weapon_sweep_lab fitted` solves against the fitted box instead of the hull.
// Asserts: the swept mode pushes the prop in every case (no pass without contact).
#include "../src/weapon_profile.hpp"
#include "../src/weapon_parts.hpp"
#include "../src/hull_contact.hpp"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
using namespace d2vr;
#define CHECK(x) do{if(!(x)){std::printf("FAIL %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)

namespace {
enum class Mode {v1639,fixed_static,swept};
const char* mode_name(Mode m) {return m==Mode::v1639?"v1639":m==Mode::fixed_static?"static":"swept";}
struct Prop {rig::HeldShape shape;PropShape hull;double mass{};};
Prop bottle(Vec3 at) {
    Prop p;p.mass=.3;p.shape.frame={at,{{{1,0,0},{0,1,0},{0,0,1}}}};p.shape.half={.035,.035,.12};
    std::vector<Vec3> v;for(int i=0;i<24;++i) {const double a=i*6.283185307179586/24;for(int s=-1;s<=1;s+=2) v.push_back({.035*std::cos(a),.035*std::sin(a),.12*s});}
    p.hull.whole=*build_hull(v,0);return p;
}
Prop slab(Vec3 at) {   // thin along y
    Prop p;p.mass=.3;p.shape.frame={at,{{{1,0,0},{0,1,0},{0,0,1}}}};p.shape.half={.1,.01,.1};
    std::vector<Vec3> v;for(int i=0;i<8;++i) v.push_back({i&1?.1:-.1,i&2?.01:-.01,i&4?.1:-.1});
    p.hull.whole=*build_hull(v,0);return p;
}
struct Case {std::string name;const char* kind;double speed;bool swing;std::vector<const char*> parts{};};   // parts: upgrade part keys attached (composed surface)
struct Out {unsigned touches{},pushes{},services{};std::size_t solved{},cands{},near{};double moved{},depth{},us{},us_max{};bool through{};};

// the weapon's pose at time t: guns and the sword's slide translate along `dir`; the swing turns about the grip (z axis) with the tip at `speed`
WorldTrackedPose pose_at(const Case& c,double t,Vec3 start,Vec3 dir,double travel) {
    const double s=std::min(c.speed*t,travel);
    if(!c.swing) return {start+dir*s,{{{1,0,0},{0,1,0},{0,0,1}}}};
    const double a=-.5+s/.6;   // radians: the tip (.6 m) moves `s`
    return {start,{{{std::cos(a),std::sin(a),0},{-std::sin(a),std::cos(a),0},{0,0,1}}}};
}

Out run(const Case& c,Mode mode,bool hull) {
    static std::vector<std::unique_ptr<Prop>> keep;   // every prop's hull at its own address (hull_contact's face cache is keyed by it)
    const auto profile=weapon_profile_for(c.kind);
    const bool sword=std::string(c.kind)=="sword";
    WeaponComposer composer;{std::vector<WeaponPartPlace> pl;for(const char* k:c.parts) pl.push_back({weapon_part_find(k),{{0,0,0},{{{1,0,0},{0,1,0},{0,0,1}}}}});composer.update(profile,pl.data(),static_cast<unsigned>(pl.size()));}
    const double x_from=sword?.01:-9.;
    Vec3 start{},dir{};double travel=.30;keep.push_back(std::make_unique<Prop>());Prop& prop=*keep.back();
    if(sword) {
        prop=slab({.5,0,0});
        if(c.swing) {start={0,0,0};travel=.6;}   // the point at .5 m crosses y=0 at angle 0
        else {start={0,-.15,0};dir={0,1,0};}
    } else {
        const double front=profile.st[profile.n-1].x;   // the muzzle / the stock's tip
        const double z=-(profile.st[profile.n-1].z);    // the muzzle at the bottle's centre height
        prop=bottle({0,0,.12});
        start={-.035-.10-front,0,.12+z};dir={1,0,0};
    }
    const double holdoff=std::string(c.kind)=="pistol"?.035:std::string(c.kind)=="crossbow"?.06:.02;   // the weapon sweep's segment radius
    HandContactConfig cfg{};
    HandMotion motion;std::vector<ContactSphere> cur,near,seen,seen_prev;std::vector<unsigned> index;
    double cur_stamp=-1,seen_stamp=-1;Vec3 weapon_v{};
    Vec3 pos=prop.shape.frame.position,vel{};double last_write=-1,engaged_until=-1;
    Out o{};bool checked=false;const double end=travel/c.speed+.25;const double render=1./90,service=1./60;
    double next_render=0,next_service=.004;const double tick=1./1440;
    for(double t=0;t<end;t+=tick) {
        // the prop moves (table friction on the horizontal speed)
        {const double sp=std::hypot(vel.x,vel.y);if(sp>0) {const double k=std::max(0.,sp-3.*tick)/sp;vel.x*=k;vel.y*=k;}pos=pos+vel*tick;}
        prop.shape.frame.position=pos;
        if(t>=next_render) {
            next_render+=render;
            auto pose=pose_at(c,t,start,dir,travel);
            const auto body=weapon_body_profile(pose,profile,x_from,.012,0.,false,1.);CHECK(body.valid());
            if(mode==Mode::v1639) {   // the weapon sweep: the drawn weapon backs off until its segment (breech-tip line) is radius + 1 cm skin off the prop
                const Vec3 back=c.swing?Vec3{std::sin(-.5+std::min(c.speed*t,travel)/.6),-std::cos(-.5+std::min(c.speed*t,travel)/.6),0}:dir*-1;
                for(int i=0;i<300;++i) {
                    const auto b=weapon_body_profile(pose,profile,x_from,.012,0.,false,1.);
                    double least=1e9;for(int k=0;k<=20;++k) least=std::min(least,rig::shape_distance(prop.shape,b.breech+(b.tip-b.breech)*(k/20.)));
                    if(least>=holdoff+.01) break;
                    pose.position=pose.position+back*.001;
                }
            }
            auto b=weapon_body_profile(pose,profile,x_from,.012,0.,false,1.);if(!c.parts.empty()) weapon_body_use(b,composer.current());
            if(!checked && t>=travel/c.speed) {   // the end of the move: is the DRAWN weapon wholly past the prop (beyond its far face)?
                checked=true;
                if(sword) {const Vec3 at=b.breech+(b.tip-b.breech)*((.5-.01)/(.65-.01));o.through=at.y-.0045>pos.y+.01;}   // the blade's back face beyond the slab's far face
                else o.through=b.tip.x>pos.x+.035;
            }
            motion.sample(b.sample,t);weapon_v=motion.velocity();
            weapon_surface_spheres(b.surface,b.surface_n,b.frame,b.scale,b.reversed,cur);cur_stamp=t;
        }
        if(t>=next_service) {
            next_service+=service;
            if(cur.empty()) continue;
            ContactInput in;in.lag_known=true;in.rigid=true;in.engaged=engaged_until>t;
            in.dt=last_write<0?1./90:std::clamp(t-last_write,1./240,1./30);
            const HullQuery q{&prop.hull,prop.shape.frame};if(hull) in.hull=&q;
            double dt=0;   // the service sweeps from the pose it last saw to the current one, once per new pose (as NativeHandContact::service)
            if(mode==Mode::swept && seen_stamp!=cur_stamp) {seen_prev.swap(seen);seen=cur;dt=seen_stamp>=0?cur_stamp-seen_stamp:0.;seen_stamp=cur_stamp;}
            const auto t0=std::chrono::steady_clock::now();
            HandContact r;
            if(mode==Mode::swept) {
                static const std::vector<ContactSphere> none;
                const auto w=weapon_swept_contact(dt>0?seen_prev:none,seen,dt,prop.shape,weapon_v,vel,prop.mass,cfg,in,near,index);r=w.contact;
                o.solved+=w.solved;o.cands+=w.candidates;o.near+=near.size();
            } else r=hand_contact(cur,prop.shape,weapon_v,vel,prop.mass,cfg,in);
            const double us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t0).count();
            ++o.services;o.us+=us;o.us_max=std::max(o.us_max,us);
            if(r.touching) ++o.touches;
            if(r.driving) engaged_until=t+cfg.engage_ms/1000.;
            if(r.push) {vel=r.velocity;last_write=t;++o.pushes;}
            for(const auto& p:cur) o.depth=std::max(o.depth,-rig::shape_distance(prop.shape,p.centre));
            if(std::getenv("SWEEP_TRACE") && c.name==std::getenv("SWEEP_TRACE") && mode==Mode::swept)
                std::printf("  t %.3f prop %.3f,%.3f v %.2f,%.2f | touch %d drive %d push %d n %.2f,%.2f,%.2f depth %.4f gap %.4f out %.2f,%.2f wv %.2f,%.2f\n",t,pos.x,pos.y,vel.x,vel.y,
                    r.touching,r.driving,r.push,r.normal.x,r.normal.y,r.normal.z,r.depth,r.gap,r.velocity.x,r.velocity.y,weapon_v.x,weapon_v.y);
        }
    }
    const Vec3 moved=pos-Vec3{sword?.5:0.,0,sword?0.:.12};o.moved=length(moved);
    return o;
}
}  // namespace

int main(int argc,char** argv) {
    const bool hull=!(argc>1 && std::string(argv[1])=="fitted");
    const std::vector<Case> cases{{"pistol .3",  "pistol",.3,false},{"pistol 1",  "pistol",1.,false},
                                  {"crossbow .3","crossbow",.3,false},{"crossbow 1","crossbow",1.,false},
                                  {"pistol full .3","pistol",.3,false,{"gun_player_accuracy_1","gun_player_accuracy_2","gun_player_mag_regular_up","gun_player_reload_speed_2","gun_player_snipe","gun_player_shotgun","gun_player_reload_speed_1"}},
                                  {"pistol full 1","pistol",1.,false,{"gun_player_accuracy_1","gun_player_accuracy_2","gun_player_mag_regular_up","gun_player_reload_speed_2","gun_player_snipe","gun_player_shotgun","gun_player_reload_speed_1"}},
                                  {"crossbow full .3","crossbow",.3,false,{"crossbow_corvo_range","crossbow_corvo_firelock","crossbow_corvo_nailgun","crossbow_corvo_accuracy"}},
                                  {"voltaic .3","doto_voltaic",.3,false},
                                  {"sword slide 1","sword",1.,false},{"sword slide 3","sword",3.,false},{"sword slide 6","sword",6.,false},
                                  {"sword swing 1","sword",1.,true},{"sword swing 3","sword",3.,true},{"sword swing 6","sword",6.,true}};
    std::printf("weapon_sweep_lab (%s prop): 90 Hz publish, 60 Hz service\n%-14s %-7s %7s %7s %8s %9s %8s %8s %8s\n",hull?"hull":"fitted",
        "case","mode","touch","push","moved_cm","depth_mm","past","us_mean","us_max");
    bool ok=true;
    for(const auto& c:cases) for(const Mode m:{Mode::v1639,Mode::fixed_static,Mode::swept}) {
        const auto o=run(c,m,hull);
        std::printf("%-14s %-7s %7u %7u %8.1f %9.1f %8s %8.2f %8.1f\n",c.name.c_str(),mode_name(m),o.touches,o.pushes,o.moved*100,o.depth*1000,o.through?"PAST":"-",
            o.services?o.us/o.services:0.,o.us_max);
        if(std::getenv("SWEEP_STATS")) std::printf("    solves/service %.2f candidates %.1f near %.1f\n",o.solved*1./o.services,o.cands*1./o.services,o.near*1./o.services);
        if(m==Mode::swept && o.pushes==0) ok=false;
        if(m==Mode::swept && !c.parts.empty() && o.services && o.us/o.services>40.) {std::printf("    COST over 40 us\n");ok=false;}   // a fully upgraded gun's service
    }
    CHECK(ok);
    std::printf("weapon_sweep_lab: ok\n");
    return 0;
}
