// 2026-12-06 lab (user, headset v1647: weapon_surface solved 3 times in 20000 frames, "weapon collisions work perfectly" is the bar).
// Offline replay of the REAL pipeline for a held weapon against a loose prop, no game: the weapon's composed surface (base mesh + attached upgrade
// parts, weapon_parts.hpp) is posed like dxgi_probe's contact block (weapon_body_profile + weapon_body_use), published through NativeHandContact::
// publish_weapon at the render rate and solved by NativeHandContact::service on synthetic engine memory (the byte-map scaffold of
// tests/hand_contact_check.cpp), a 0.3 kg bottle in front of it. Per weapon kind (and with every upgrade part attached) the weapon is driven into
// the bottle at 1.5 m/s; the status counters the headset shows (weapon_surface [solves,touches,pushes,swept,...]) must be non-zero and the bottle must
// move away. The compound hand body's frames (dxgi_probe: publish_weapon(side,false) while a compound child is live) are replayed too: solves 0.
// Prints one row per case; asserts solves>0, touches>0, pushes>0 for every case, and solves==0 for the compound-skip emulation.
// Run: cmd //c "build\\check-one.cmd weapon_surface_replay_lab"
#include "../src/native_hand_contact.hpp"
#include "../src/weapon_parts.hpp"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <thread>
#include <vector>
using namespace d2vr;
#define CHECK(x) do{if(!(x)){std::printf("FAIL %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
namespace {
rig::HandGeometry synthetic_geometry() {
    rig::HandGeometry g{};g.palm_in={0,0,-1};
    for(unsigned f=0;f<5;++f) {
        g.finger[f].pivot={.04-.02*f,f?.08:.03,0};g.finger[f].bone={Vec3{0,.03,0},Vec3{0,.02,0},Vec3{0,.02,0}};
        g.finger[f].axis={-1,0,0};g.finger[f].hinge={Vec3{-1,0,0},Vec3{-1,0,0},Vec3{-1,0,0}};
    }
    return g;
}
struct Result {std::uint64_t solves{},touches{},pushes{},swept{};unsigned writes{};float peak{};unsigned points{};double us_mean{},us_max{},us_all{};unsigned us_n{};};   // us: one service() with the weapon within reach of the prop
// kind: weapon_profile_for key; parts: part keys attached at identity (an untagged part); compound: the dxgi compound skip (publish_weapon(side,false))
Result drive(const char* kind,std::vector<const char*> part_keys,bool compound) {
    const std::uintptr_t base=0x140000000,game=0x1000000,world=0x5000000,pool=0x6000000,motions=0x9000000;
    std::map<std::uintptr_t,unsigned char> bytes;
    const auto put=[&](std::uintptr_t at,const auto& value) {const auto* p=reinterpret_cast<const unsigned char*>(&value);for(std::size_t i=0;i<sizeof(value);++i) bytes[at+i]=p[i];};
    const auto read=[&](std::uintptr_t at,void* out,std::size_t size) {
        auto* p=static_cast<unsigned char*>(out);
        for(std::size_t i=0;i<size;++i) {const auto it=bytes.find(at+i);if(it==bytes.end()) return false;p[i]=it->second;}return true;};
    std::array<std::uintptr_t,0x3fff> registry{};registry[0]=0x7000000;
    put(base+0x39a5290,game);put(game,base+0x1c940a8);put(game+0x60410,world);put(world+0x28,pool);put(world+0x30,std::uint32_t{16});put(world+0x120,motions);
    // the bottle (hand_contact_check's Prop {1, x, y, .035,.035,.14, native carryable vtable}) 0.55 m in front of the weapon's origin, along +x
    const double bx=.55,by=0.;
    {
        const unsigned index=1;const double hx=.035,hy=.035,hz=.14;const std::uintptr_t vt=0x1c5de18;
        const std::uintptr_t entity=0x2000000+index*0x100000,component=entity+0x10000,entries=entity+0x20000,model=entity+0x30000,pickable=entity+0x40000;
        const std::uint32_t id=(index<<16)|0x10,handle=0x1000000|index;const auto record=pool+index*0xb0;
        registry[index]=entity;put(game+0x3130b0+index*8ull,entity);
        put(entity+0xa8,id);put(entity,base+vt);put(entity+0x300,std::array<float,3>{float(bx),float(by),float(hz)});
        put(entity+0x268,rig::List{entries,2u,2u<<8});put(entries,component);put(entries+8,pickable);put(pickable,base+0x1c5a3b8);
        put(component,base+0x1b64b68);put(component+0x10,entity);put(component+0x18,rig::Identity{7,10});
        put(component+0xe8,base+0x1b64d38);put(component+0xf8,handle);put(component+0xc8,std::array<unsigned char,12>{});put(component+0x438,std::uint32_t{0x40});
        put(entity+0xf0,model);put(model,base+0x1b0dd88);
        put(model+0x1840,std::array<float,8>{float(bx-hx),float(by-hy),0,0,float(bx+hx),float(by+hy),float(2*hz),0});
        put(model+0x1860,std::array<float,3>{float(bx),float(by),float(hz)});
        put(record,std::array<unsigned char,0xb0>{});
        rig::Transform t{};t.f[0]=t.f[5]=t.f[10]=t.f[15]=1;t.f[12]=float(bx);t.f[13]=float(by);t.f[14]=float(hz);put(record,t);
        put(record+0x44,std::uint32_t{130});put(record+0x40,std::uint32_t{index});put(record+0x70,handle);put(record+0x74,handle);
        put(motions+index*0x80+0x40,std::array<float,3>{0,0,0});put(motions+index*0x80+0x26,std::uint16_t{0x4000});
    }
    put(game+0x3130b0,registry);
    Result out{};
    const auto write=[&](std::uintptr_t,std::uint32_t handle,const std::array<float,3>& linear,const std::array<float,3>&) {
        ++out.writes;out.peak=std::max(out.peak,linear[0]);put(motions+(handle&0xffffff)*0x80+0x40,linear);};
    NativeHandContact contact;contact.set_geometry(1,synthetic_geometry());contact.scan_limit_us=contact.service_limit_us=1<<30;
    const auto profile=weapon_profile_for(kind);CHECK(profile.valid() && profile.surface);
    std::vector<WeaponPartPlace> places;
    for(const char* k:part_keys) {const auto* p=weapon_part_find(k);CHECK(p);places.push_back({p,{{0,0,0},{{{1,0,0},{0,1,0},{0,0,1}}}}});}
    WeaponComposer composer;composer.update(profile,places.data(),static_cast<unsigned>(places.size()));
    out.points=composer.current().surface_n();
    std::array<std::uintptr_t,2> held{};
    for(int i=0;i<80;++i) {
        // the weapon's model frame: +x forward, travelling at 1.5 m/s from 0 toward the bottle (a barrel/blade reaches the bottle's face .55 - .035 m out)
        const double x=1.5*.011*i;
        const WorldTrackedPose grip{{x,0,.14},{{{1,0,0},{0,1,0},{0,0,1}}}};
        auto body=weapon_body_profile(grip,profile,-9.,.012,0.,false,1.);CHECK(body.valid());
        weapon_body_use(body,composer.current());
        if(compound) contact.publish_weapon(1,false,body,kind[0]=='s',true);   // dxgi: publish_weapon(side,false,{}) while the compound hand body carries the weapon
        else contact.publish_weapon(1,true,body,kind[0]=='s' || kind[0]=='g' || kind[0]=='d',true);
        std::this_thread::sleep_for(std::chrono::milliseconds(11));
        const auto t0=std::chrono::steady_clock::now();const auto before=contact.weapon_surface_solves.load();
        contact.service(read,base,world,1000+i*11,held,write);
        const double us=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t0).count();
        out.us_all+=us/80;
        if(contact.weapon_surface_solves.load()>before) {out.us_mean+=us;out.us_max=std::max(out.us_max,us);++out.us_n;}
    }
    if(out.us_n) out.us_mean/=out.us_n;
    out.solves=contact.weapon_surface_solves.load();out.touches=contact.weapon_touches.load();out.pushes=contact.weapon_pushes.load();out.swept=contact.weapon_swept.load();
    return out;
}
}
int main() {
    struct Case {const char* name,*kind;std::vector<const char*> parts;};
    const Case cases[]={
        {"sword","sword",{}},{"pistol","pistol",{}},{"crossbow","crossbow",{}},{"emily_pistol","emily_pistol",{}},{"emily_crossbow","emily_crossbow",{}},
        {"guard_sword","guard_sword",{}},{"doto_assassinsword","doto_assassinsword",{}},{"doto_knife","doto_knife",{}},
        {"pistol+accuracy_1+accuracy_2+mag_up+reload_2","pistol",{"gun_player_accuracy_1","gun_player_accuracy_2","gun_player_mag_regular_up","gun_player_reload_speed_2"}},
        {"pistol+snipe","pistol",{"gun_player_snipe"}},
        {"doto_voltaic","doto_voltaic",{}},
        {"pistol+all upgrades","pistol",{"gun_player_accuracy_1","gun_player_accuracy_2","gun_player_mag_regular_up","gun_player_reload_speed_2","gun_player_snipe","gun_player_shotgun","gun_player_reload_speed_1"}},
        {"crossbow+range+firelock","crossbow",{"crossbow_corvo_range","crossbow_corvo_firelock"}},
        {"emily_pistol+full_auto+mag_03","emily_pistol",{"gun_emily_full_auto","gun_emily_mag_03"}}};
    std::printf("%-46s %7s %8s %7s %7s %6s %7s %6s %8s %8s\n","case","points","solves","touches","pushes","swept","writes","peak","us_cost","us_cost_max");
    for(const auto& c:cases) {
        const auto r=drive(c.kind,c.parts,false);const auto base_run=drive(c.kind,c.parts,true);   // base: same scan, no weapon published
        const double cost=r.us_mean-base_run.us_all,cost_max=r.us_max-base_run.us_all;   // the weapon's own part of a service, in the lab's byte-map memory (slow reads: both runs pay them)
        std::printf("%-46s %7u %8llu %7llu %7llu %6llu %7u %6.2f %8.1f %8.1f\n",c.name,r.points,(unsigned long long)r.solves,(unsigned long long)r.touches,(unsigned long long)r.pushes,(unsigned long long)r.swept,r.writes,r.peak,cost,cost_max);
        CHECK(r.solves>0 && r.touches>0 && r.pushes>0 && r.writes>0);
        // (the service's byte-map memory reads dominate us_cost here; the weapon's own cost per service is weapon_sweep_lab's, which checks 40 us on the upgraded guns)
    }
    const auto skip=drive("pistol",{},true);
    std::printf("%-46s %7u %8llu %7llu %7llu %6llu %7u %6.2f   (v1647: compound hand body carries the weapon)\n","pistol, compound skip",skip.points,(unsigned long long)skip.solves,(unsigned long long)skip.touches,(unsigned long long)skip.pushes,(unsigned long long)skip.swept,skip.writes,skip.peak);
    CHECK(skip.solves==0 && skip.writes==0);
    std::printf("weapon_surface_replay_lab: ok\n");
    return 0;
}
