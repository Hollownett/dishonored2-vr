#pragma once
// Put down or throw an UNARMED grenade (also sticky grenade, stun mine, spring razor) and take it back with the game's own loot
// (docs: artifacts/claude/dual-wield/fleet/D-grenade-drop.md). Static ABI, Steam 17576867, image base 0x140000000. Never run in the game.
// - World pickup defs (arkPickup, native Use = loot, adds m_inventoryItem x m_quantity 1):
//   models/interactive/pickups_entities/ammo_grenade_regular.def | ammo_grenade_sticky.def | ammo_stun_mine.def | ammo_springrazor.def.
//   FindDecl 1e030(entityDef type 0x2434170, name, 0, 0), SpawnEntityDefAt 8ae9b0 (as NativeWeaponHands::spawn_def), Teleport 87d1e0.
// - One grenade out of the inventory: RemoveItem 614750(inventory, itemDecl, 1) (what the native throw consumes through 639360), then
//   63a2b0(weaponComponent) re-reads the count into comp+0xa0 (the "loaded" number the HUD and 638290 use). Posts the game's own 0x9c/0x16b events.
// - Put back (only when the native Use does not find the entity): AddItem 6156e0(inventory, itemDecl, 1) (the call the loot state makes at
//   0x841289), then 883f60 removes the entity. The inventory is *(playerFsm+0x328), the equipped gadget record *(inventory+0x70).
// - Runtime spawns have never simulated (sim v407/v413: components stay at identity flags 0x20000002), so the mod flies the pickup like the
//   dropped sword (gravity, native sphere cast, Teleport each game frame) and leaves it resting. If the entity moves by itself after a
//   Teleport (physics started), the mod stops steering it and counts physics_seen.
// - Mines and razors: the ammo_* defs embed the live cpntstunmine / cpntmine component. Sim v767 (user's chapter-4 save): on a runtime spawn it
//   starts, as on the level's own loot mines; whether it can strike while lying is unverified (status stun_probe/razor_probe.state = comp+0x108).
//   On since v768 (user: toss and catch every held item); mines_enabled=false turns them off.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "game_profile.hpp"
#include "game_rig.hpp"
#include "native_world_trace.hpp"
#include "mine_sensor_override.hpp"
#include "tracked_pose.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace d2vr {
namespace gadget_drop {
// hook_mine / concussion_grenade: Death of the Outsider's gadgets (Billie). DOTO ships both decls
// (models/weapons/gadgets/hook_mine_equipment.def, models/weapons/dlc01/gadgets/concussion_grenade_equipment.def, their
// inventory items and ammo_* pickups, read from the game's resource index 2026-11-22); in D2 no item matches them. DOTO has
// no ammo_stun_mine pickup and no Heart, so those two rows simply never match there.
enum class Kind : unsigned {any,regular_grenade,sticky_grenade,stun_mine,spring_razor,heart,hook_mine,concussion_grenade};
struct KindInfo {Kind kind;const char* label;const char* equipment;const char* pickup_def;bool mine;const char* item;bool keep;const char* belt_model;
    std::array<float,6> belt_bounds;}; // item: the inventory item decl (live name);
// keep: the item never leaves the inventory (the Heart, v773: its pickup is only seen in the world; a take or a re-equip removes it)
// belt_model (v1530, user: "white outline on belt items"): the kind's own model whose built-in material has no pickup outline (the pickups'
// custom materials are outlineable + passiveoutline). The pickup .lwo where its material is plain (grenade, stun_mine, spring_razor,
// hookmine01_world); the md6 where the pickup mesh's own material is the outlined one (sticky: squealer_pickup override; concussion: _world
// materials outlined). Resource decls read 2026-11-28 (Fable 5.2 table, full-detail meshes instead of its LODs: same plain materials).
// belt_bounds: that model's bounds (min xyz, max xyz, model space, metres: the md6 decls' "bounds", the .lwo render meshes measured), for
// held_copy::rest_on_body (v1530: on the body, not half inside it). The mines are flat discs (thin along z, origin on the bottom face).
inline constexpr std::array<KindInfo,7> kinds{{
    {Kind::regular_grenade,"regular_grenade","regular_grenade_equipment","models/interactive/pickups_entities/ammo_grenade_regular.def",false,"regular_grenade.inventoryitem",false,
     "models/weapons/grenade/grenade.lwo",{-.058f,-.052f,-.006f,.052f,.052f,.173f}},
    {Kind::sticky_grenade,"sticky_grenade","sticky_grenade_equipment","models/interactive/pickups_entities/ammo_grenade_sticky.def",false,"sticky_grenade.inventoryitem",false,
     "models/weapons/grenade/sticky_grenade.md6",{-.098f,-.114f,.001f,.079f,.09f,.09f}},
    {Kind::stun_mine,"stun_mine","stun_mine_equipment","models/interactive/pickups_entities/ammo_stun_mine.def",true,"stun_mine.inventoryitem",false,
     "models/weapons/grenade/stun_mine.lwo",{-.098f,-.114f,.001f,.079f,.09f,.089f}},
    {Kind::spring_razor,"spring_razor","springrazor_equipment","models/interactive/pickups_entities/ammo_springrazor.def",true,"springrazor.inventoryitem",false,
     "models/weapons/grenade/spring_razor.lwo",{-.093f,-.083f,-.024f,.077f,.083f,.083f}},
    {Kind::heart,"heart","heart_equipment","models/weapons/heart/heart_pickup.def",false,"heart.inventoryitem",true,nullptr,{}},
    {Kind::hook_mine,"hook_mine","hook_mine_equipment","models/interactive/pickups_entities/ammo_hook_mine.def",true,"hook_mine.inventoryitem",false,
     "models/weapons/dlc01/player/billie/hookmine01/asset/mesh/ply_billie_hookmine01_pickup.lwo",{-.087f,-.088f,0.f,.087f,.079f,.073f}},
    {Kind::concussion_grenade,"concussion_grenade","concussion_grenade_equipment","models/interactive/pickups_entities/ammo_concussion_grenade.def",false,"concussion_grenade.inventoryitem",false,
     "models/weapons/dlc01/player/billie/concussiongrenade01/ply_billie_concussiongrenade01.md6",{-.04f,-.047f,-.035f,.046f,.064f,.211f}}}};
inline const KindInfo* info(Kind k) noexcept {for(const auto& i:kinds) if(i.kind==k) return &i;return nullptr;}
// v781: the name NativeWeaponHands::test_equip finds the kind's inventory item by (the "equip" test command's, live since sim v769).
inline const char* equip_key(Kind k) noexcept {
    switch(k) {
    case Kind::regular_grenade: return "regular_grenade";case Kind::sticky_grenade: return "sticky_grenade";case Kind::stun_mine: return "stun_mine";
    case Kind::spring_razor: return "springrazor";case Kind::heart: return "heart";
    case Kind::hook_mine: return "hook_mine";case Kind::concussion_grenade: return "concussion_grenade";default: return nullptr;
    }
}
// The equipped weapon entity's decl name (".../regular_grenade_equipment.def", any case) -> its kind; Kind::any = not a gadget.
inline Kind classify(std::string_view name) noexcept {
    std::string lower(name);for(auto& c:lower) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for(const auto& i:kinds) if(lower.find(i.equipment)!=std::string::npos || lower.find(i.item)!=std::string::npos) return i.kind;
    return Kind::any;
}
// v145821 (user, DOTO headset v145820: "I put the mine in a pouch and it still doesn't work"): the game's own kind. DOTO has one mine (the Hook
// Mine) and one grenade (concussion), but a slot-1 name read with D2's inventory offsets named the Hook Mine "springrazor" (status pouch_keys
// ["","springrazor"], every draw pouch_empty: no springrazor in DOTO's inventory). There a mine is the Hook Mine and a grenade the concussion one.
// v1547 / DOTO v145852 (user, DOTO headset v145851: "I put a shrapnel mine on the belt and it turned into a hook mine"): DOTO has BOTH the Hook
// Mine and the Springrazor (placed decl springrazor_throwable_*), so the mines are no longer merged; the slot-1 classification tells the Hook
// Mine by its component's exact vtable (dxgi_probe.cpp, the left_gadget block) instead of trusting the name read.
inline Kind game_kind(Kind k) noexcept {
    if constexpr(game_traits::hook_mine_equipment_vtable!=0) {
        if(k==Kind::regular_grenade || k==Kind::sticky_grenade) return Kind::concussion_grenade;
    }
    return k;
}

// A request after validation: finite, speed clamped, a proper right-handed frame (rows: forward, left, up, as entity+0x30c).
struct Launch {std::array<float,3> pos{},vel{};std::array<float,9> axis{1,0,0,0,1,0,0,0,1};};
inline constexpr float max_speed=25.f,min_reach=.05f,max_reach=1.f;
inline bool axis_valid(const std::array<float,9>& a) noexcept {
    for(float v:a) if(!std::isfinite(v)) return false;
    const Vec3 r[3]{{a[0],a[1],a[2]},{a[3],a[4],a[5]},{a[6],a[7],a[8]}};
    for(unsigned i=0;i<3;++i) {
        if(std::abs(length(r[i])-1)>.05) return false;
        for(unsigned j=0;j<i;++j) if(std::abs(dot(r[i],r[j]))>.1) return false;
    }
    return dot(cross(r[0],r[1]),r[2])>.9;
}
inline std::optional<Launch> sanitize(const std::array<float,3>& pos,const std::array<float,3>& vel,const std::array<float,9>& axis) noexcept {
    for(float v:pos) if(!std::isfinite(v) || std::abs(v)>1e7f) return {};
    for(float v:vel) if(!std::isfinite(v)) return {};
    if(!axis_valid(axis)) return {};
    Launch l{pos,vel,axis};
    const double speed=std::hypot(vel[0],std::hypot(vel[1],vel[2]));
    if(speed>max_speed) for(float& v:l.vel) v=static_cast<float>(v*(max_speed/speed));
    return l;
}

// A gadget the mod flies (pure: the world is a callback). Game world, Z up. Same model as SwordFlight, with a few damped bounces
// (a grenade is not a blade) and a landing that lies flat on the surface it met.
struct GadgetFlight {
    Vec3 pos{},vel{},spin_axis{0,0,1};std::array<Vec3,3> axis{Vec3{1,0,0},Vec3{0,1,0},Vec3{0,0,1}};double spin{},age{};unsigned bounces{};bool flying{};
    bool stick{};   // v1514: a thrown mine's stand-in: it stays where it first meets a surface (no bounce, no slide), up = that surface's normal
    // v1522 (user, D2 headset v1520: "a mine thrown at a guard must stick to him"): what a stuck flight met (world or an NPC body) and how fast it
    // came in; on_npc = the caller's NPC test took a moving body (the stand-in no longer flies through guards when stick is set)
    std::optional<WorldTraceHit> stuck_hit;bool on_npc{};Vec3 impact_vel{};
    static constexpr double gravity=9.81,radius=.06,max_flight_s=6.,restitution=.35,friction=.7,rest_normal_speed=.9,stick_lift=.015;
    static constexpr unsigned max_bounces=3;
    static bool finite(const GadgetFlight& f) noexcept {
        const auto ok=[](const Vec3& v){return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);};
        return ok(f.pos) && ok(f.vel) && ok(f.spin_axis) && ok(f.axis[0]) && ok(f.axis[1]) && ok(f.axis[2]) && std::isfinite(f.spin);
    }
    void launch(const Launch& l) noexcept {
        *this=GadgetFlight{};
        pos={l.pos[0],l.pos[1],l.pos[2]};vel={l.vel[0],l.vel[1],l.vel[2]};
        for(unsigned i=0;i<3;++i) axis[i]={l.axis[i*3],l.axis[i*3+1],l.axis[i*3+2]};
        const double speed=length(vel);const Vec3 side=cross(vel,Vec3{0,0,1});
        if(speed>2 && length(side)>1e-3) {spin_axis=side*(1/length(side));spin=-std::min(speed*1.2,12.);} // tumbles end over end
        flying=true;
    }
    // cast(from, to) -> the world hit, if any. Returns true while still flying.
    template<class Cast> bool step(double dt,Cast&& cast) {return step(dt,cast,[](const WorldTraceHit&){return false;});}
    // npc(hit) -> true: a moving body the stuck flight lands on (an NPC); any other moving body is flown through.
    template<class Cast,class Npc> bool step(double dt,Cast&& cast,Npc&& npc) {
        if(!flying) return false;
        age+=dt;
        if(age>=max_flight_s || !finite(*this)) {flying=false;vel={};return false;} // off the map: stays at the last finite position
        vel.z-=gravity*dt;const auto next=pos+vel*dt;
        const std::optional<WorldTraceHit> hit=cast(pos,next);
        const bool npc_hit=hit && !hit->static_support && stick && npc(*hit);
        if(!hit || (!hit->static_support && !npc_hit)) {pos=next;tumble(dt);return true;} // free air, or a moving body (a guard) that does not stop it
        const Vec3 n=hit->normal_valid?hit->normal:Vec3{0,0,1};
        if(stick) {if(!hit->initial_overlap) pos=hit->point+n*stick_lift;stuck_hit=*hit;on_npc=npc_hit;impact_vel=vel;land(n);return false;}
        if(hit->initial_overlap) {
            if(hit->normal_valid && n.z>=.7) {pos=hit->point+n*(radius+.01);land(n);return false;}
            pos=next;return true;
        }
        pos=hit->centre+n*.01;
        const double into=dot(vel,n);
        if(into<0) {
            if(bounces<max_bounces && -into>rest_normal_speed) {vel=(vel-n*into)*friction+n*(-into*restitution);++bounces;spin*=.6;}
            else {vel=vel-n*into;if(n.z>=.7) {land(n);return false;}} // slides down a wall until the floor
        }
        return true;
    }
    void tumble(double dt) noexcept {
        if(spin==0) return;
        const double a=spin*dt,c=std::cos(a),s=std::sin(a);const auto u=spin_axis;
        for(auto& v:axis) v=v*c+cross(u,v)*s+u*(dot(u,v)*(1-c));
    }
    void land(Vec3 n) noexcept { // it lies on the surface: heading kept, up = the surface normal
        flying=false;vel={};spin=0;
        auto fwd=axis[0]-n*dot(axis[0],n);if(length(fwd)<1e-3) fwd=axis[1]-n*dot(axis[1],n);
        if(length(fwd)<1e-3) fwd=std::abs(n.x)<.9?Vec3{1,0,0}:Vec3{0,1,0};
        fwd=fwd*(1/length(fwd));fwd=fwd-n*dot(fwd,n);fwd=fwd*(1/length(fwd));
        axis={fwd,cross(n,fwd),n};
    }
    std::array<float,9> rows() const noexcept {
        std::array<float,9> a{};
        for(unsigned i=0;i<3;++i) {a[i*3]=static_cast<float>(axis[i].x);a[i*3+1]=static_cast<float>(axis[i].y);a[i*3+2]=static_cast<float>(axis[i].z);}
        return a;
    }
};

// The probe: what the engine started on the spawned pickup (read ~1 s after the spawn).
struct Probe {
    bool have{};unsigned components{};bool pickable{},pickable_started{},loot{},loot_started{},body{},body_started{},mine{},mine_started{};std::uint32_t entity_flags{};
    std::int32_t mine_state{-1};   // the mine logic's state (component +0x108, D-grenade-drop.md), -1 unread
    std::array<float,3> at{};
};
} // namespace gadget_drop

class NativeGadgetDrop {
public:
    using Kind=gadget_drop::Kind;using Probe=gadget_drop::Probe;using Launch=gadget_drop::Launch;
    enum class Op : unsigned {drop,take,spawn,remove_one,visual,convert,restick};
    struct Request {Op op{};Kind kind{};Launch launch{};float reach{};std::uint64_t id{};std::array<float,3> eye{};bool have_eye{};};   // v1523: eye (the near spot's cone)
    // v1046 (user, headset v1045: the Heart "jumps back" into the wrong hand): what a take did, so the caller equips only after it really removed the pickup. result 1 taken (kind = what), 2 nothing in reach, 3 failed.
    struct TakeResult {std::uint64_t id{};int result{};Kind kind{};};
    // A tracked drop, published for the control thread (position, whether it lies still).
    struct Published {std::array<float,3> pos{};Kind kind{};bool resting{};std::uintptr_t entity{};bool keep{};};
    static constexpr std::size_t max_tracked=8,max_queue=4;
    // v784 (user, headset v793: "I drop a grenade and the hand stays blocked"; 82 drops met "no gadget in the left slot"): the left slot still
    // holds the gadget item with a count of 0 after its last one left. Game thread writes, any thread reads; false when unknown.
    inline static std::atomic<bool> left_spent{};
    inline static std::atomic<bool> mines_enabled{true};    // see the header: the mine defs embed a live mine component
    inline static std::atomic<std::uint64_t> requested{},rejected{},queue_full{},services{},dropped{},not_verified{},no_item{},kind_mismatch{},mines_blocked{},
        spawn_failed{},remove_failed{},rolled_back{},infinite_ammo{},landed{},physics_seen{},deviated{},untracked{},taken{},take_failed{},take_none{},faults{},self_hits{};
    // Any thread. kind Kind::any = whatever gadget the left slot holds. pos/vel in game world metres and m/s, axis rows forward,left,up.
    static bool drop(Kind kind,const std::array<float,3>& pos,const std::array<float,3>& vel,const std::array<float,9>& axis) {
        ++requested;
        const auto l=gadget_drop::sanitize(pos,vel,axis);
        if(!l || (kind!=Kind::any && !gadget_drop::info(kind))) {++rejected;return false;}
        return push({Op::drop,kind,*l,0});
    }
    // Any thread, sim probes only: the same pickup flown from `pos`, with NOTHING taken from the inventory (the test saves hold no grenades).
    // The native Use then shows whether the game's loot works on a mod-spawned pickup. It cannot be put back by take().
    static bool spawn_free(Kind kind,const std::array<float,3>& pos,const std::array<float,3>& vel,const std::array<float,9>& axis) {
        ++requested;
        const auto l=gadget_drop::sanitize(pos,vel,axis);
        if(!l || kind==Kind::any || !gadget_drop::info(kind)) {++rejected;return false;}
        return push({Op::spawn,kind,*l,0});
    }
    // 2026-11-27 (the belt item's loot guard): one item of `kind` out of the inventory, as a drop removes it (RemoveItem, then the ammo re-read).
    static bool remove_one(Kind kind) {++requested;if(kind==Kind::any || !gadget_drop::info(kind)) {++rejected;return false;}Request r{};r.op=Op::remove_one;r.kind=kind;return push(r);}
    inline static std::atomic<std::uint64_t> loot_undone{};
    // 2026-11-27 (user, headset v1512: "the thrown mine is not rendered; it just appears on the wall"): a THROWN mine is placed by the engine where
    // the throw comes down (D2 has no flying mine); this flies the held gadget's own pickup model along the throw meanwhile, with NOTHING taken from
    // the inventory and nothing to take back (no item: take() skips it), removed by end_visuals() once the real mine is placed, or after 2.5 s.
    // v1514 (user, headset v1513: "the thrown mine does not stick to the first wall, it bounces"): the game thread flies the whole throw first
    // (sweeps every 20 ms, sticking at the first surface: GadgetFlight::stick), publishes where and when it lands (throw_prediction, by `seq`) and
    // the stand-in replays that flight; arrived and not yet replaced by the real mine, it waits behind the surface (out of the placement ray).
    static bool throw_visual(const std::array<float,3>& pos,const std::array<float,3>& vel,const std::array<float,9>& axis,std::uint64_t seq=0,
                             const std::array<float,3>* eye=nullptr) {
        ++requested;const auto l=gadget_drop::sanitize(pos,vel,axis);if(!l) {++rejected;return false;}
        Request r{};r.op=Op::visual;r.kind=Kind::any;r.launch=*l;r.id=seq;if(eye) {r.eye=*eye;r.have_eye=true;}return push(r);
    }
    // v1522: npc = the flight stuck to a living NPC (npc_id its entity id, body_handle the body it met). v1523: near_at = a floor spot inside the
    // Placeable's range and cone (0x451430), for a landing the engine will not take (far, or on an NPC)
    struct ThrowPrediction {std::uint64_t seq{};bool landed{};std::array<float,3> at{},normal{};double flight_s{};bool npc{};std::uint32_t npc_id{},body_handle{0xffffffu};
        bool near_ok{};std::array<float,3> near_at{};bool sensor{};};   // sensor: v1528 MineSensorOverride armed with this landing
    inline static std::atomic<std::uint64_t> near_found{};inline static std::atomic<float> decl_reach{-1.f},decl_cone{-1.f};
    static ThrowPrediction throw_prediction() {std::lock_guard<std::mutex> l(m_);return prediction_;}
    // v1514: the engine refused to place the mine: the stand-in of throw `seq` becomes the mine's pickup where it landed (one mine out of the stack,
    // taken back like any drop). Never a second mine.
    static bool convert_visual(std::uint64_t seq) {++requested;Request r{};r.op=Op::convert;r.id=seq;return push(r);}
    // v1517 (headset v1516: refused throws all pressed after the stand-in had landed, the engine's own check then invalid at the landing it sat
    // on; presses made while it still flew were placed): the arrived stand-in of throw `seq` waits path_hide_m behind the surface while the
    // caller's press waits for a valid placement (and a few frames after it); 0 = none. Back at the landing as soon as it is cleared.
    static void visual_aside(std::uint64_t seq) noexcept {aside_seq_.store(seq,std::memory_order_relaxed);}
    inline static std::atomic<std::uint64_t> aside_seq_{0},visuals_aside{};
    inline static std::atomic<std::uint64_t> visuals_converted{},predicted_landed{},predicted_open{};
    static std::string throw_json() {
        return "{\"flown\":"+std::to_string(visuals_flown.load())+",\"ended\":"+std::to_string(visuals_ended.load())+",\"converted\":"+std::to_string(visuals_converted.load())+
            ",\"aside\":"+std::to_string(visuals_aside.load())+
            ",\"predicted\":["+std::to_string(predicted_landed.load())+","+std::to_string(predicted_open.load())+"]}";
    }
    static void end_visuals() noexcept {end_visuals_.store(true,std::memory_order_relaxed);}
    // v1522 (user, D2 headset v1520: 4 of 18 throws ended as unarmed pickups, long lobs the engine refused; "a mine thrown at a guard must stick to
    // him"): the engine always places the armed mine (the caller aims it at a spot it accepts), then the mod moves that placed mine to where the
    // stand-in landed. The placed mine IS the Placeable's ghost entity (Placeable update 0x4518b0: arms it 0x7e7b10, sticks it 0x4c6b70 or binds it
    // 0x875e80, then clears the ghost handle comp+0x1a0 and spawns a new ghost later), so the game thread latches the held gadget's ghost while
    // throw `seq` is pending (0: none) and takes the one the engine let go of as the placed mine.
    static void latch_ghost(std::uint64_t seq) noexcept {ghost_seq_.store(seq,std::memory_order_relaxed);}
    struct GhostLatch {std::uint64_t seq{};std::uintptr_t comp{},entity{};std::uint32_t id{};bool released{};};
    static GhostLatch ghost() {std::lock_guard<std::mutex> l(m_);return ghost_;}
    // Queued when the throw's mine was used (count drop): the latched ghost to the landing of `seq`. engine_normal: the placement sensor's normal at
    // the press (the engine's orientation is carried from it onto the landing's surface; zero = the landing's own frame).
    // v1523: engine_hit = the sensor's hit at the press (where the engine set the mine down: the registry scan looks there)
    static bool restick(std::uint64_t seq,const std::array<float,3>& engine_normal,const std::array<float,3>& engine_hit) {
        ++requested;Request r{};r.op=Op::restick;r.id=seq;r.launch.vel=engine_normal;r.launch.pos=engine_hit;return push(r);}
    // result: 1 stuck to the NPC, 2 moved on the world, 3 the NPC was gone: on the floor under the landing, 4 the engine already placed it there;
    // <0 not done: -1 pins, -2 no released ghost, -3 the ghost is gone, -4 no landing, -5 engine fault, -6 no world, -7 no floor
    struct RestickResult {std::uint64_t seq{};int result{};bool npc{};std::uint32_t npc_id{};double engine_off_m{-1},after_m{-1};bool stuck{},measured{};
        std::uintptr_t master{},master_before{};};
    static RestickResult restick_result() {std::lock_guard<std::mutex> l(m_);return restick_result_;}
    inline static std::atomic<bool> npc_stick_enabled{true};   // build/no-mine-npc-stick: the stand-in flies through NPCs again (v1521)
    inline static std::atomic<std::uint64_t> ghosts_latched{},resticks_npc{},resticks_world{},resticks_floor{},resticks_already{},restick_failed{},restick_faults{},resticks_sensor{},sensor_diverged{};
    inline static std::atomic<bool> restick_scan{true};   // v1523 build/no-mine-restick-scan: the one-update ghost latch only (v1522)
    inline static std::uint64_t retry_seq_{};inline static unsigned retries_{};static constexpr unsigned restick_retry_max=15;inline static std::atomic<std::uint64_t> restick_retried{};   // game thread
    inline static std::atomic<std::uint64_t> restick_scanned{},restick_scan_miss{},restick_named{};inline static std::string last_found_decl_;   // under m_
    static std::string last_found_decl() {std::lock_guard<std::mutex> l(m_);return last_found_decl_;}
    static std::string restick_json() {
        const auto r=restick_result();
        return "{\"ghosts\":"+std::to_string(ghosts_latched.load())+",\"npc\":"+std::to_string(resticks_npc.load())+",\"world\":"+std::to_string(resticks_world.load())+
            ",\"floor\":"+std::to_string(resticks_floor.load())+",\"already\":"+std::to_string(resticks_already.load())+",\"failed\":"+std::to_string(restick_failed.load())+
            ",\"faults\":"+std::to_string(restick_faults.load())+",\"last\":"+std::to_string(r.result)+",\"scanned\":"+std::to_string(restick_scanned.load())+
            ",\"scan_miss\":"+std::to_string(restick_scan_miss.load())+",\"named\":"+std::to_string(restick_named.load())+",\"retried\":"+std::to_string(restick_retried.load())+",\"near_found\":"+std::to_string(near_found.load())+
            ",\"decl\":["+std::to_string(decl_reach.load())+","+std::to_string(decl_cone.load())+"]"+
            ",\"sensor\":{\"on\":"+(MineSensorOverride::enabled.load()?"true":"false")+",\"hooked\":"+(MineSensorOverride::installed()?"true":"false")+
            ",\"armed\":"+std::to_string(MineSensorOverride::armed_count.load())+",\"calls\":"+std::to_string(MineSensorOverride::calls.load())+
            ",\"overrides\":"+std::to_string(MineSensorOverride::overrides.load())+",\"placed\":"+std::to_string(resticks_sensor.load())+",\"diverged\":"+std::to_string(sensor_diverged.load())+
            ",\"refused_record\":"+std::to_string(MineSensorOverride::refused_record.load())+",\"faults\":"+std::to_string(MineSensorOverride::faults.load())+"}}";
    }
    inline static std::atomic<bool> end_visuals_{false};inline static std::atomic<std::uint64_t> visuals_flown{},visuals_ended{};
    // Any thread: the hand at `pos` takes the nearest tracked drop within `reach` metres back into the inventory (when the native Use does not).
    static bool take(const std::array<float,3>& pos,float reach) {return take_ticket(pos,reach)!=0;}
    // The same with a ticket (0: not queued); take_result() carries it back once the game thread ran the request.
    static std::uint64_t take_ticket(const std::array<float,3>& pos,float reach) {
        ++requested;
        Launch l;l.pos=pos;
        if(!std::all_of(pos.begin(),pos.end(),[](float v){return std::isfinite(v);}) || !std::isfinite(reach)) {++rejected;return 0;}
        const std::uint64_t id=++take_seq_;
        return push({Op::take,Kind::any,l,std::clamp(reach,gadget_drop::min_reach,gadget_drop::max_reach),id})?id:0;
    }
    static TakeResult take_result() {std::lock_guard<std::mutex> l(m_);return take_result_;}
    static std::vector<Published> published() {std::lock_guard<std::mutex> l(m_);return published_;}
    static Probe probe() {std::lock_guard<std::mutex> l(m_);return probe_;}
    static const char* last_error() {std::lock_guard<std::mutex> l(m_);return last_error_;}
    static std::string status_json() {
        char b[1900];
        const auto p=probe();const auto t=published();
        std::snprintf(b,sizeof(b),"{\"requested\":%llu,\"rejected\":%llu,\"queue_full\":%llu,\"services\":%llu,\"dropped\":%llu,\"not_verified\":%llu,\"no_item\":%llu,"
            "\"kind_mismatch\":%llu,\"mines_blocked\":%llu,\"mines_enabled\":%s,\"spawn_failed\":%llu,\"remove_failed\":%llu,\"rolled_back\":%llu,\"infinite_ammo\":%llu,"
            "\"landed\":%llu,\"physics_seen\":%llu,\"deviated\":%llu,\"untracked\":%llu,\"taken\":%llu,\"take_failed\":%llu,\"take_none\":%llu,\"faults\":%llu,\"tracked\":%zu,"
            "\"last_error\":\"%s\",\"probe\":{\"have\":%s,\"components\":%u,\"pickable\":%s,\"pickable_started\":%s,\"loot\":%s,\"loot_started\":%s,\"body\":%s,"
            "\"body_started\":%s,\"mine\":%s,\"mine_started\":%s,\"entity_flags\":%u,\"at\":[%.2f,%.2f,%.2f]}}",
            (unsigned long long)requested.load(),(unsigned long long)rejected.load(),(unsigned long long)queue_full.load(),(unsigned long long)services.load(),
            (unsigned long long)dropped.load(),(unsigned long long)not_verified.load(),(unsigned long long)no_item.load(),(unsigned long long)kind_mismatch.load(),
            (unsigned long long)mines_blocked.load(),mines_enabled.load()?"true":"false",(unsigned long long)spawn_failed.load(),(unsigned long long)remove_failed.load(),
            (unsigned long long)rolled_back.load(),(unsigned long long)infinite_ammo.load(),(unsigned long long)landed.load(),(unsigned long long)physics_seen.load(),
            (unsigned long long)deviated.load(),(unsigned long long)untracked.load(),(unsigned long long)taken.load(),(unsigned long long)take_failed.load(),
            (unsigned long long)take_none.load(),(unsigned long long)faults.load(),t.size(),last_error(),
            p.have?"true":"false",p.components,p.pickable?"true":"false",p.pickable_started?"true":"false",p.loot?"true":"false",p.loot_started?"true":"false",
            p.body?"true":"false",p.body_started?"true":"false",p.mine?"true":"false",p.mine_started?"true":"false",p.entity_flags,p.at[0],p.at[1],p.at[2]);
        std::string out(b);std::array<Probe,2> mp;{std::lock_guard<std::mutex> l(m_);mp=mine_probes_;}
        for(unsigned i=0;i<2;++i) if(mp[i].have) { // the mine probes (sim): did the pickup's own mine component start?
            char m[180];std::snprintf(m,sizeof(m),",\"%s\":{\"mine\":%s,\"mine_started\":%s,\"state\":%d,\"components\":%u,\"flags\":%u}",i?"razor_probe":"stun_probe",
                mp[i].mine?"true":"false",mp[i].mine_started?"true":"false",mp[i].mine_state,mp[i].components,mp[i].entity_flags);
            out.insert(out.size()-1,m);}
        out.insert(out.size()-1,",\"self_hits\":"+std::to_string(self_hits.load()));
        return out;
    }

    // Game thread (NativeInteractionAim stage-0 scope, gameplay only; wrap in a CrashOperation like the other services).
    // v783: this service's flight steps (game thread), for the thrown stun the caller applies right after (NativeWeaponHands::thrown_stun).
    // `struck` points into tracked_, valid until the next service or request runs.
    struct Flying {std::uintptr_t entity{};std::uint32_t id{};Vec3 from{},to{},axis{};double speed{};std::vector<std::uintptr_t>* struck{};};
    static const std::vector<Flying>& flights() noexcept {return flights_;}
    template<class Read> static void service(std::uintptr_t base,Read& read) {
        flights_.clear();
        std::vector<Request> work;{std::lock_guard<std::mutex> l(m_);work.swap(queue_);}
        ++services;
        if(!verified(base,read)) {not_verified+=work.size();fail("pinned bytes differ");return;}
        for(const auto& r:work) {
            try {if(r.op==Op::take) do_take(base,read,r);else if(r.op==Op::remove_one) do_remove_one(base,read,r.kind);else if(r.op==Op::convert) do_convert(base,read,r.id);
                 else if(r.op==Op::restick) do_restick(base,read,r.id,r.launch.vel,r.launch.pos);else do_drop(base,read,r);} catch(...) {++faults;if(r.op==Op::restick) ++restick_faults;}
        }
        try {latch_service(base,read);measure_restick(base,read);} catch(...) {++faults;}
        try {fly_all(base,read);} catch(...) {++faults;}
        try {   // the thrown mines' stand-ins: gone once the real mine is placed (end_visuals) or after their time
            const bool end=end_visuals_.exchange(false,std::memory_order_relaxed);const double now=now_s();
            for(auto it=tracked_.begin();it!=tracked_.end();) {
                if(it->visual_until>0 && (end || now>=it->visual_until)) {engine_remove_entity(base,it->entity);it=tracked_.erase(it);++visuals_ended;}
                else ++it;
            }
        } catch(...) {++faults;}
        try {drop_kept_twin(base,read);} catch(...) {++faults;}
        try {const auto c=context(base,read);const auto eq=c?equipped(base,read,*c):std::nullopt;left_spent=eq && eq->count<=0;} catch(...) {left_spent=false;}
        publish();
    }
    // A keep item (the Heart) back in the hand by any way (the wheel) while its pickup still lies in the world: the pickup goes, one Heart
    // only. The first second after a drop is left alone (the hand's unequip follows the drop request).
    template<class Read> static void drop_kept_twin(std::uintptr_t base,Read& read) {
        if(std::none_of(tracked_.begin(),tracked_.end(),[](const Tracked& t){return t.keep;})) return;
        const auto c=context(base,read);if(!c) return;const auto eq=equipped(base,read,*c);if(!eq) return;
        const auto* k=gadget_drop::info(eq->kind);if(!k || !k->keep) return;
        const double now=now_s();
        for(auto it=tracked_.begin();it!=tracked_.end();) {
            if(it->keep && it->kind==eq->kind && now-it->spawn_s>=1.) {engine_remove_entity(base,it->entity);it=tracked_.erase(it);++taken;}
            else ++it;
        }
    }

private:
    struct Tracked {
        std::uintptr_t entity{},item_decl{};std::uint32_t id{};Kind kind{};gadget_drop::GadgetFlight flight;
        std::array<float,3> commanded{},rest_pos{};std::array<float,9> rest_axis{};bool have_command{},physics{},rested{},probed{};
        std::array<float,3> live{};bool have_live{};   // v1046: the engine's own position (entity+0x300), read each service: a pickup the engine simulates (physics) no longer follows commanded/rest_pos
        bool keep{};                                // KindInfo::keep: the item stayed in the inventory
        int count{1};                               // v790: the stack this pickup carries (0: the game consumed nothing)
        std::optional<NativeCastExclusion> self;   // its own body, once the engine started it (sim v767: else the sweep met only the item and it fell through the deck)
        double last_s{},rest_s{},spawn_s{},probe_s{};
        std::vector<std::uintptr_t> struck;        // v783: the guards this throw stunned (NativeWeaponHands::thrown_stun)
        double visual_until{};                     // 2026-11-27: a thrown mine's flying stand-in: removed at this time or by end_visuals()
        std::uint64_t seq{};std::vector<std::array<float,12>> path;bool path_landed{},path_hidden{};std::array<float,3> land_n{};   // v1514: its predicted flight
        bool aside_now{};                          // v1517: waiting behind the surface (visual_aside)
    };
    inline static std::mutex m_;inline static std::vector<Request> queue_;inline static std::vector<Published> published_;inline static std::atomic<std::uint64_t> take_seq_{};static TakeResult take_result_;
    inline static Probe probe_{};inline static std::array<Probe,2> mine_probes_{};inline static const char* last_error_=""; // stun mine, spring razor
    inline static std::vector<Tracked> tracked_;   // game thread only
    inline static std::vector<Flying> flights_;    // game thread only (flights())
    static constexpr double settle_watch_s=3.,probe_after_s=1.,path_dt=.02,path_hide_m=.5;static constexpr unsigned path_steps=100;   // v1514: the throw's prediction
    static ThrowPrediction prediction_;   // under m_
    // v1522: the predicted landing of the last throw (game thread only): where, the frame, what it met (an NPC: its entity, id and origin then)
    struct Landing {std::uint64_t seq{};bool landed{},npc{};std::array<float,3> at{};std::array<float,9> rows{};Vec3 dir{};std::optional<WorldTraceHit> hit;
        std::uintptr_t entity{};std::uint32_t id{};std::array<float,3> origin{};std::array<float,3> launch{};};   // launch: the hand at the release (find_placed)
    static Landing landing_;
    inline static std::atomic<std::uint64_t> ghost_seq_{0};static GhostLatch ghost_;static RestickResult restick_result_;   // ghost_, restick_result_ under m_
    struct RestickCheck {std::uint64_t seq{};std::uintptr_t entity{},comp{};std::uint32_t id{};std::array<float,3> at{};unsigned frames{};};
    static RestickCheck restick_check_;   // game thread: after_m two services later
    static constexpr std::uintptr_t game_rva=0x39a5290,game_vtable=0x1c940a8,player_vtable=0x1c5e428,fsm_vtable=0x1c73d58,inventory_vtable=0x1b9a878,
        throwable_vtable=0x1b9d8b8,placeable_vtable=0x1b54538,pickable_vtable=0x1c5a3b8,loot_vtable=0x1c55bb8,body_vtable=0x1c745c8,throwable_body_vtable=0x1b64b68,
        mine_vtable=0x1b50df8,stun_mine_vtable=0x1b537e8,heart_vtable=0x1b99c68, // arkCpntMine (spring razor), arkCpntStunMine, arkCpntHeart (rtti.pkl)
        npc_vtable=0x1c5e108,   // arkNPC (NativeMelee::npc_vtable_rva)
        stick_rva=0x4c6b70,ghost_handle_rva=0x3da910,bind_rva=0x875e80;   // v1522: the throwable's stick (sticky grenades, placed mines), handle -> live component, Bind
    static void fail(const char* why) {std::lock_guard<std::mutex> l(m_);last_error_=why;}
    static bool push(const Request& r) {
        std::lock_guard<std::mutex> l(m_);
        if(queue_.size()>=max_queue) {++queue_full;return false;}
        queue_.push_back(r);return true;
    }
#ifdef D2VR_TESTING
public:
    struct Calls {   // tests replace the engine
        std::uintptr_t (*spawn)(std::uintptr_t,const char*,const float*,const float*){};
        int (*remove_item)(std::uintptr_t,std::uintptr_t,std::uintptr_t,int){};
        int (*add_item)(std::uintptr_t,std::uintptr_t,std::uintptr_t,int){};
        void (*sync_ammo)(std::uintptr_t,std::uintptr_t){};
        void (*teleport)(std::uintptr_t,std::uintptr_t,const float*,const float*){};
        void (*remove_entity)(std::uintptr_t,std::uintptr_t){};
    };
    inline static Calls calls{};
    inline static std::optional<WorldTraceHit> (*cast_hook)(Vec3,Vec3){};
    inline static double (*clock_hook)(){};
    static void reset_for_tests() {std::lock_guard<std::mutex> l(m_);queue_.clear();published_.clear();probe_={};mine_probes_={};tracked_.clear();last_error_="";}
private:
#endif
    static double now_s() {
#ifdef D2VR_TESTING
        if(clock_hook) return clock_hook();
#endif
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    // ---- the engine (each call guarded; a fault is a failure, never a crash) ----
    static std::uintptr_t engine_spawn(std::uintptr_t base,const char* def,const float* pos,const float* axis) noexcept {
#ifdef D2VR_TESTING
        if(calls.spawn) return calls.spawn(base,def,pos,axis);
#endif
        __try {
            void* decl=reinterpret_cast<void* (__fastcall*)(std::uintptr_t,const char*,bool,bool)>(base+0x1e030)(base+0x2434170,def,false,false);
            const auto game=*reinterpret_cast<const std::uintptr_t*>(base+game_rva);
            if(!decl || !game) return 0;
            static const float zero[3]{};
            return reinterpret_cast<std::uintptr_t (__fastcall*)(std::uintptr_t,void*,const float*,const float*,std::uintptr_t,bool,const float*,const float*,const float*)>(
                base+0x8ae9b0)(game,decl,pos,axis,0,false,nullptr,zero,zero);
        } __except(EXCEPTION_EXECUTE_HANDLER) {return 0;}
    }
    static int engine_remove_item(std::uintptr_t base,std::uintptr_t inventory,std::uintptr_t decl,int n) noexcept {
#ifdef D2VR_TESTING
        if(calls.remove_item) return calls.remove_item(base,inventory,decl,n);
#endif
        __try {return static_cast<int>(reinterpret_cast<std::uint64_t (__fastcall*)(std::uintptr_t,std::uintptr_t,int)>(base+0x614750)(inventory,decl,n));}
        __except(EXCEPTION_EXECUTE_HANDLER) {return -1;}
    }
    static int engine_add_item(std::uintptr_t base,std::uintptr_t inventory,std::uintptr_t decl,int n) noexcept {
#ifdef D2VR_TESTING
        if(calls.add_item) return calls.add_item(base,inventory,decl,n);
#endif
        __try {return static_cast<int>(reinterpret_cast<std::uint64_t (__fastcall*)(std::uintptr_t,std::uintptr_t,int)>(base+0x6156e0)(inventory,decl,n));}
        __except(EXCEPTION_EXECUTE_HANDLER) {return -1;}
    }
    static void engine_sync_ammo(std::uintptr_t base,std::uintptr_t comp) noexcept {
#ifdef D2VR_TESTING
        if(calls.sync_ammo) {calls.sync_ammo(base,comp);return;}
#endif
        __try {reinterpret_cast<void (__fastcall*)(std::uintptr_t)>(base+0x63a2b0)(comp);} __except(EXCEPTION_EXECUTE_HANDLER) {}
    }
    static void engine_teleport(std::uintptr_t base,std::uintptr_t e,const std::array<float,3>& pos,const std::array<float,9>& axis,int mode=0) noexcept {
        if(!std::all_of(pos.begin(),pos.end(),[](float v){return std::isfinite(v);}) || !std::all_of(axis.begin(),axis.end(),[](float v){return std::isfinite(v);})) return; // Teleport 87d1e0 has no finite check
        alignas(16) std::array<float,3> o=pos;alignas(16) std::array<float,9> a=axis;
#ifdef D2VR_TESTING
        if(calls.teleport) {calls.teleport(base,e,o.data(),a.data());return;}
#endif
        __try {reinterpret_cast<void (__fastcall*)(std::uintptr_t,const float*,const float*,int)>(base+0x87d1e0)(e,o.data(),a.data(),mode);} __except(EXCEPTION_EXECUTE_HANDLER) {}
    }
    static void engine_remove_entity(std::uintptr_t base,std::uintptr_t e) noexcept {
#ifdef D2VR_TESTING
        if(calls.remove_entity) {calls.remove_entity(base,e);return;}
#endif
        __try {reinterpret_cast<void (__fastcall*)(std::uintptr_t,std::uintptr_t,int)>(base+0x883f60)(e,base+0x39a6f30,0);} __except(EXCEPTION_EXECUTE_HANDLER) {}
    }

    // v1522: the ghost handle {u32 serial, ptr} -> the live component (0x3da910: serial == comp+0x18 and its state check 0x7e7390), else 0.
    // v1533 (headset v1532 log: 14 handled access violations at 0x7e73cc under this call): 0x3da910 also takes the state index (edx) that
    // 0x7e7390 indexes its table with; every game caller sets it, the Placeable's own lookups pass 0 (D2 0x451786 / 0x451a10, DOTO 0x49f346 /
    // 0x49f5e4 on comp+0x178). The mod left edx unset: a garbage index (a wild read, or a random answer when it happened to land in memory).
    static std::uintptr_t engine_ghost(std::uintptr_t base,std::uintptr_t handle) noexcept {
#ifdef D2VR_TESTING
        (void)base;(void)handle;return 0;
#else
        __try {return reinterpret_cast<std::uintptr_t (__fastcall*)(std::uintptr_t,int)>(base+ghost_handle_rva)(handle,0);} __except(EXCEPTION_EXECUTE_HANDLER) {return 0;}
#endif
    }
    // v1522: the engine's stick 0x4c6b70(throwable comp, pos, axis rows, body record): an actor's body -> bound to the body's joint (moves with it),
    // else Teleport + Bind to the body's owner; posts 0x184 and sets the stuck bit (comp+0x438 |= 0x80)
    static bool engine_stick(std::uintptr_t base,std::uintptr_t comp,const std::array<float,3>& pos,const std::array<float,9>& axis,std::uintptr_t record) noexcept {
#ifdef D2VR_TESTING
        (void)base;(void)comp;(void)pos;(void)axis;(void)record;return false;
#else
        alignas(16) std::array<float,3> o=pos;alignas(16) std::array<float,9> a=axis;
        __try {reinterpret_cast<void (__fastcall*)(std::uintptr_t,const float*,const float*,std::uintptr_t)>(base+stick_rva)(comp,o.data(),a.data(),record);return true;}
        __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
#endif
    }
    // v1522: Bind(master, child, empty tag, no offset, no axis, true): the child keeps its place relative to the master (the stick's own non-actor bind)
    static bool engine_bind(std::uintptr_t base,std::uintptr_t master,std::uintptr_t child) noexcept {
#ifdef D2VR_TESTING
        (void)base;(void)master;(void)child;return false;
#else
        static const char empty_tag[1]{};const std::uintptr_t tag=reinterpret_cast<std::uintptr_t>(empty_tag);
        __try {reinterpret_cast<void (__fastcall*)(std::uintptr_t,std::uintptr_t,const std::uintptr_t*,const float*,const float*,bool)>(base+bind_rva)(master,child,&tag,nullptr,nullptr,true);return true;}
        __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
#endif
    }
    template<class Read> static bool restick_verified(std::uintptr_t base,Read& read) {
        static const bool ok=[&]{
            static const std::array<std::pair<std::uintptr_t,std::array<unsigned char,16>>,4> pins{{
                {stick_rva,{0x48,0x89,0x54,0x24,0x10,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57}},
                {stick_rva+0x10,{0x48,0x8d,0x6c,0x24,0xc0,0x48,0x81,0xec,0x40,0x01,0x00,0x00,0x48,0xc7,0x44,0x24}},
                {ghost_handle_rva,{0x40,0x53,0x48,0x83,0xec,0x20,0x8b,0x01,0x83,0xf8,0xff,0x74,0x1e,0x48,0x8b,0x59}},
                {bind_rva,{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x57}}}};
            for(const auto& [rva,code]:pins) {std::array<unsigned char,16> got{};if(!read(base+rva,got.data(),got.size()) || got!=code) return false;}
            return true;
        }();
        return ok;
    }
    template<class Read> static bool verified(std::uintptr_t base,Read& read) {
        static const bool ok=[&]{
            static const std::array<std::pair<std::uintptr_t,std::array<unsigned char,16>>,7> pins{{
                {0x1e030,{0x44,0x88,0x44,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57}},
                {0x8ae9b0,{0x40,0x57,0x41,0x56,0x41,0x57,0x48,0x83,0xec,0x40,0x48,0xc7,0x44,0x24,0x20,0xfe}},
                {0x883f60,{0x48,0x83,0xec,0x28,0x45,0x33,0xc9,0xe8,0xc4,0x00,0x00,0x00,0x48,0x83,0xc4,0x28}},
                {0x87d1e0,{0x48,0x83,0xec,0x38,0xc7,0x44,0x24,0x20,0x00,0x00,0x00,0x00,0xe8,0x0f,0x00,0x00}},
                {0x614750,{0x4c,0x8b,0xdc,0x57,0x48,0x83,0xec,0x60,0x49,0xc7,0x43,0xb8,0xfe,0xff,0xff,0xff}},
                {0x6156e0,{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xec,0x50,0x8b}},
                {0x63a2b0,{0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83,0xec,0x20,0x48,0x8b,0x81,0x98,0x00,0x00}}}};
            for(const auto& [rva,code]:pins) {std::array<unsigned char,16> got{};if(!read(base+rva,got.data(),got.size()) || got!=code) return false;}
            return true;
        }();
        return ok;
    }

    // ---- the world ----
    struct Context {std::uintptr_t game{},player{},inventory{};};
    template<class Read> static std::optional<Context> context(std::uintptr_t base,Read& read) {
        Context c;
        const auto game=rig::value<std::uintptr_t>(read,base+game_rva);if(!game || !rig::typed(read,base,*game,game_vtable)) return {};
        const auto player=rig::value<std::uintptr_t>(read,*game+0x3130b0);if(!player || !rig::typed(read,base,*player,player_vtable)) return {};
        const auto entries=rig::list(read,*player+0x268,4096);if(!entries) return {};
        std::uintptr_t fsm=0;
        for(unsigned i=0;i<entries->packed_count && !fsm;++i) {
            const auto comp=rig::value<std::uintptr_t>(read,entries->data+i*8ull);
            if(comp && rig::typed(read,base,*comp,fsm_vtable) && rig::value<std::uintptr_t>(read,*comp+0x10)==*player && rig::started(read,*comp)) fsm=*comp;
        }
        if(!fsm) return {};
        const auto inventory=rig::value<std::uintptr_t>(read,fsm+0x328);
        if(!inventory || !rig::typed(read,base,*inventory,inventory_vtable) || rig::value<std::uintptr_t>(read,*inventory+0x10)!=*player) return {};
        c.game=*game;c.player=*player;c.inventory=*inventory;return c;
    }
    template<class Read> static bool alive_entity(std::uintptr_t game,Read& read,std::uintptr_t e,std::uint32_t id) {
        if(!e || !id || (id>>16)>=0x3fff) return false;
        return rig::value<std::uintptr_t>(read,game+0x3130b0+(id>>16)*8ull)==e && rig::value<std::uint32_t>(read,e+0xa8)==id;
    }
    // The entity's spawn name (game_traits::entity_spawn_name). v1523 sim: decl_name (the decl's +0x48, its MODEL path: tools/entities.py) is
    // empty on an engine-placed mine, so the name tier matched nothing; it looks at this too now.
    template<class Read> static std::string spawn_name(Read& read,std::uintptr_t e) {
        const auto name=rig::value<std::uintptr_t>(read,e+game_traits::entity_spawn_name);std::array<char,128> text{};
        if(!name || !rig::pointer(*name) || !read(*name,text.data(),text.size()-1)) return {};
        return std::string(text.data());
    }
    template<class Read> static std::string decl_name(Read& read,std::uintptr_t e) {
        const auto decl=rig::value<std::uintptr_t>(read,e+0x2e8);const auto name=decl?rig::value<std::uintptr_t>(read,*decl+0x48):std::nullopt;
        std::array<char,128> text{};
        if(!name || !rig::pointer(*name) || !read(*name,text.data(),text.size()-1)) return {};
        return std::string(text.data());
    }
    // An arkDeclInventoryItem's name (+0x8, live v769: "components/equipment/gadgets/stun_mine.inventoryitem").
    template<class Read> static std::string item_name(Read& read,std::uintptr_t decl) {
        const auto name=rig::value<std::uintptr_t>(read,decl+0x8);std::array<char,128> text{};
        if(!name || !rig::pointer(*name) || !read(*name,text.data(),text.size()-1)) return {};
        return std::string(text.data());
    }
    // The gadget in the left slot (inventory+0x70): its record, item decl, weapon component, count and kind. The kind is the item's (live v769: every
    // grenade weapon entity is the generic grenade_base.def, so the entity name refused every real put-down); the entity name stays a fallback.
    struct Equipped {std::uintptr_t record{},item_decl{},comp{};int count{};Kind kind{};};
    template<class Read> static std::optional<Equipped> equipped(std::uintptr_t base,Read& read,const Context& c) {
        const auto rec=rig::value<std::uintptr_t>(read,c.inventory+0x70);
        if(!rec || !rig::pointer(*rec)) return {};
        const auto decl=rig::value<std::uintptr_t>(read,*rec);const auto id=rig::value<std::uint32_t>(read,*rec+8);const auto comp=rig::value<std::uintptr_t>(read,*rec+0x10);
        const auto count=rig::value<std::int32_t>(read,*rec+0x20);
        if(!decl || !rig::pointer(*decl) || !id || !comp || !count || (*id>>16)>=0x3fff) return {};
        const auto entity=rig::value<std::uintptr_t>(read,c.game+0x3130b0+(*id>>16)*8ull);
        if(!entity || !alive_entity(c.game,read,*entity,*id)) return {};
        Kind kind=gadget_drop::classify(item_name(read,*decl));if(kind==Kind::any) kind=gadget_drop::classify(decl_name(read,*entity));
        Equipped e{*rec,*decl,*comp,*count,kind};
        // v1519 (sim e4/e6, DOTO: every Hook Mine drop and throw ended "no gadget in the left slot", so no throw ever flew): DOTO's Hook Mine is its own
        // class (arkCpntHookMineEquipment, derived from the placeable one), which the exact vtable tests below never matched
        bool hook_mine=false;
        if constexpr(game_traits::hook_mine_equipment_vtable!=0) hook_mine=rig::typed(read,base,*comp,game_traits::hook_mine_equipment_vtable);
        if(!hook_mine && !rig::typed(read,base,*comp,throwable_vtable) && !rig::typed(read,base,*comp,placeable_vtable) && !rig::typed(read,base,*comp,heart_vtable)) e.kind=Kind::any;
        return e;
    }
    template<class Read> static int item_count(Read& read,std::uintptr_t record) {return rig::value<std::int32_t>(read,record+0x20).value_or(-1);}
public:
    // 2026-11-27 (the belt gadget): how many of `kind` the player's inventory holds (the records at inventory+0x38, stride 0x38, count +0x20;
    // a record stays listed at 0, v784), -1 unknown. Any thread (guarded reads).
    // v145830 (sim, DOTO v145829: "gadget count" read 0 Hook Mines after a give that added 3): every record's name tail, its kind and the ints at
    // +0x18..+0x2c, the slot record (inventory+0x70) marked, so the count field can be read off a live inventory.
    // v145830 (DOTO sim r1: the inventory lists 395 records, and the Hook Mine record was read past 256 in other loads: kind_count gave 0, so every
    // DOTO pouch draw was refused as empty): the inventory loops read the whole list (a sanity bound only)
    static constexpr unsigned inventory_records_max=4096;
    template<class Read> static std::string records_report(std::uintptr_t base,Read& read) {
        const auto c=context(base,read);if(!c) return "records: no context";
        const auto records=rig::list(read,c->inventory+0x38,4096);if(!records) return "records: no list";
        const auto slot=rig::value<std::uintptr_t>(read,c->inventory+0x70).value_or(0);
        std::string out="records n="+std::to_string(records->packed_count);
        for(unsigned i=0;i<records->packed_count && i<inventory_records_max;++i) {
            const std::uintptr_t rec=records->data+i*0x38ull;const auto decl=rig::value<std::uintptr_t>(read,rec);
            std::string name=decl && rig::pointer(*decl)?item_name(read,*decl):std::string("?");if(name.size()>40) name=name.substr(name.size()-40);
            if(name.find("gadget")==std::string::npos && name.find("mine")==std::string::npos && name.find("grenade")==std::string::npos) continue;
            out+=" | "+std::to_string(i)+(rec==slot?"*":"")+" "+name+" k"+std::to_string(static_cast<unsigned>(gadget_drop::classify(name)))+" [";
            for(unsigned o=0x18;o<=0x2c;o+=4) out+=(o>0x18?",":"")+std::to_string(rig::value<std::int32_t>(read,rec+o).value_or(-999));
            out+="]";
        }
        return out;
    }
    template<class Read> static int kind_count(std::uintptr_t base,Read& read,Kind kind) {
        const auto c=context(base,read);if(!c || kind==Kind::any) return -1;
        const auto records=rig::list(read,c->inventory+0x38,4096);if(!records) return -1;
        int total=0;
        for(unsigned i=0;i<records->packed_count && i<inventory_records_max;++i) {
            const std::uintptr_t rec=records->data+i*0x38ull;const auto decl=rig::value<std::uintptr_t>(read,rec);
            if(!decl || !rig::pointer(*decl) || gadget_drop::game_kind(gadget_drop::classify(item_name(read,*decl)))!=gadget_drop::game_kind(kind)) continue;
            const int n=item_count(read,rec);if(n>0) total+=n;
        }
        return total;
    }
private:

    // v1528 (Fable 5.2 design): arm MineSensorOverride with the hit body's local frame. The body record must pass the checks the engine's own
    // sensor-to-world makes (0x450c80: index in range, record+0x70 == handle, record+0x44 & 3, record+0x78 != -1) and be rigid; else the throw
    // keeps the v1526 path (near spot, natural, restick).
    template<class Read> static bool arm_sensor(std::uintptr_t base,Read& read,const Request& r,std::uintptr_t comp,const WorldTraceHit& hit,
            const std::array<float,3>& land_n,double flight_s) {
        if(!MineSensorOverride::enabled.load(std::memory_order_relaxed) || !MineSensorOverride::installed()) return false;
        const std::uintptr_t world=cast_world(base,read);if(!world || (hit.body_handle&0xffffffu)==0xffffffu) return false;
        const auto rec=NativeWorldTrace::body_exclusion(read,world,hit.body_handle);
        const auto flags=rec?rig::value<std::uint8_t>(read,rec->record+0x44):std::nullopt;
        const auto motion=rec?rig::value<std::uint32_t>(read,rec->record+0x78):std::nullopt;
        const auto frame=rec?rig::value<std::array<float,16>>(read,rec->record):std::nullopt;
        mine_sensor::BodyFrame b{};if(frame) b.m=*frame;
        if(!rec || !flags || !(*flags&3u) || !motion || *motion==0xffffffffu || !frame || !mine_sensor::rigid(b)) {++MineSensorOverride::refused_record;return false;}
        const Vec3 n=hit.normal_valid?hit.normal:Vec3{land_n[0],land_n[1],land_n[2]};
        mine_sensor::Arm a{};a.seq=r.id;a.comp=comp;a.p=mine_sensor::local_point(b,hit.point);a.n=mine_sensor::local_dir(b,n);a.handle=hit.body_handle;
        if(r.have_eye) a.dist=static_cast<float>(length(hit.point-Vec3{r.eye[0],r.eye[1],r.eye[2]}));
        a.until_ms=GetTickCount64()+static_cast<std::uint64_t>(std::max(0.,flight_s)*1000.)+2500;
        MineSensorOverride::arm(a);return true;
    }
    template<class Read> static void do_drop(std::uintptr_t base,Read& read,const Request& r) {
        const bool visual=r.op==Op::visual;const bool free=r.op==Op::spawn || visual;
        const auto c=context(base,read);if(!c) {++no_item;fail("no player or inventory");return;}
        std::optional<Equipped> eq;Kind kind=r.kind;std::uintptr_t visual_comp=0;
        if(visual) {   // the held gadget's kind, nothing taken
            const auto held=equipped(base,read,*c);if(!held || held->kind==Kind::any) {++no_item;return;}
            kind=held->kind;visual_comp=held->comp;
        }
        if(!free) {
            eq=equipped(base,read,*c);
            if(!eq || eq->kind==Kind::any || eq->count<=0) {++no_item;fail("no gadget in the left slot");return;}
            if(r.kind!=Kind::any && r.kind!=eq->kind) {++kind_mismatch;fail("the left slot holds another gadget");return;}
            kind=eq->kind;
        }
        const auto* k=gadget_drop::info(kind);
        if(k->mine && !mines_enabled.load() && !free) {++mines_blocked;fail("mines are off (unverified)");return;} // the free spawn is the probe that decides
        if(tracked_.size()>=max_tracked) {tracked_.erase(tracked_.begin());++untracked;} // the oldest stays in the world, the game's Use still takes it
        std::vector<std::array<float,12>> path;bool path_landed=false;std::array<float,3> land_n{0,0,1};
        if(visual) {   // v1514: the whole throw, flown before the stand-in exists (nothing of its own to hit)
            gadget_drop::GadgetFlight sim;sim.launch(r.launch);sim.stick=true;
            const auto sample=[&] {std::array<float,12> s{};s[0]=float(sim.pos.x);s[1]=float(sim.pos.y);s[2]=float(sim.pos.z);const auto rows=sim.rows();
                std::copy(rows.begin(),rows.end(),s.begin()+3);return s;};
            path.push_back(sample());
            const auto npc_test=[&](const WorldTraceHit& h) {return npc_stick_enabled.load(std::memory_order_relaxed) && living_npc(base,read,h.entity);};   // v1522
            if(const std::uintptr_t world=cast_world(base,read)) for(unsigned i=0;i<path_steps && sim.flying;++i) {
                // v1523 (D2 headset v1522: no throw ever registered an NPC): the cast reports every body as static_support (no source), so a guard
                // was stuck to like a wall; a living NPC's hit is a moving body here, as the thrown sword does (native_weapon_hands.hpp)
                sim.step(path_dt,[&](Vec3 a,Vec3 b) {auto h=sweep_world(base,read,world,a,b);
                    if(h && h->entity && npc_stick_enabled.load(std::memory_order_relaxed) && living_npc(base,read,h->entity)) h->static_support=false;
                    return h;},npc_test);
                if(!gadget_drop::GadgetFlight::finite(sim)) break;
                path.push_back(sample());
            }
            path_landed=!sim.flying && sim.age<gadget_drop::GadgetFlight::max_flight_s && path.size()>1;
            land_n={float(sim.axis[2].x),float(sim.axis[2].y),float(sim.axis[2].z)};
            ThrowPrediction p{};p.seq=r.id;p.landed=path_landed;p.flight_s=static_cast<double>(path.size()-1)*path_dt;p.normal=land_n;
            {const auto& e=path.back();p.at={e[0],e[1],e[2]};}
            {   // v1522: the landing for the restick (what it met; an NPC with its id and where it stood)
                Landing L;L.seq=r.id;L.landed=path_landed;L.at=p.at;L.rows=sim.rows();L.hit=sim.stuck_hit;L.launch=r.launch.pos;
                const double v=length(sim.impact_vel);L.dir=v>1e-3?sim.impact_vel*(1/v):Vec3{0,0,-1};
                if(const std::uintptr_t entity=sim.stuck_hit?sim.stuck_hit->entity:0) {
                    L.entity=entity;L.id=rig::value<std::uint32_t>(read,entity+0xa8).value_or(0);
                    L.origin=rig::value<std::array<float,3>>(read,entity+0x300).value_or(p.at);
                }
                L.npc=path_landed && sim.on_npc && L.id;
                p.npc=L.npc;if(L.npc) {p.npc_id=L.id;p.body_handle=sim.stuck_hit->body_handle;}
                landing_=L;
                // v1528 (Fable 5.2 design, mine_sensor_override.hpp): the landing in the hit body's own frame, read now (a walking guard carries it
                // with his limb), for the Placeable's acquisition to answer while this throw is pending; the engine then arms and sticks the mine there
                p.sensor=path_landed && visual_comp && sim.stuck_hit && arm_sensor(base,read,r,visual_comp,*sim.stuck_hit,land_n,p.flight_s);
            }
            // v1523 (D2 headset v1522: near presses refused: a spot 0.6 m before the feet is ~70 deg below a level gaze, outside the engine's cone): a
            // floor spot inside the Placeable's range and cone, along the eye -> landing direction tilted down by 0.4 / 0.6 / 0.8 of the cone
            if constexpr(game_traits::placeable_reach_decl!=0) if(path_landed && r.have_eye && visual_comp) if(const std::uintptr_t world=cast_world(base,read)) {
                const auto decl=rig::value<std::uintptr_t>(read,visual_comp+8);
                const auto lim=decl && *decl && rig::pointer(*decl)?rig::value<std::array<float,3>>(read,*decl+game_traits::placeable_reach_decl):std::nullopt;
                const double R=lim?double((*lim)[0])+(*lim)[1]:0,cone=lim?double((*lim)[2])*3.14159265358979323846/180.:0;
                if(lim) {decl_reach.store(float(R),std::memory_order_relaxed);decl_cone.store((*lim)[2],std::memory_order_relaxed);}
                const Vec3 eye{r.eye[0],r.eye[1],r.eye[2]},to=Vec3{p.at[0],p.at[1],p.at[2]}-eye;const double tl=length(to),hl=std::hypot(to.x,to.y);
                // ponytail: the cone is around the engine's view forward; this assumes the user looks where they throw (read 0x8067c0 if presses still fail)
                if(R>1 && R<50 && cone>.03 && cone<3.2 && tl>.1 && hl>.05) for(const double tilt:{.4,.6,.8}) {
                    const double pitch=std::max(std::atan2(to.z,hl)-tilt*cone,-1.4);const Vec3 d=Vec3{to.x/hl,to.y/hl,0}*std::cos(pitch)+Vec3{0,0,std::sin(pitch)};
                    const auto f=first_hit(base,read,world,eye,eye+d*(.8*R),[&](const WorldTraceHit& w){return w.normal_valid && w.normal.z>=.7 && !living_npc(base,read,w.entity);});
                    if(!f) continue;
                    const Vec3 q=f->point-eye;const double ql=length(q);
                    if(!(ql>1e-3) || ql>.9*R || std::acos(std::clamp(dot(q*(1/ql),to*(1/tl)),-1.,1.))>.85*cone) continue;
                    p.near_ok=true;p.near_at={float(f->point.x),float(f->point.y),float(f->point.z)};near_found.fetch_add(1,std::memory_order_relaxed);break;
                }
            }
            {std::lock_guard<std::mutex> l(m_);prediction_=p;}
            if(path_landed) ++predicted_landed;else ++predicted_open;
        }
        const auto entity=engine_spawn(base,k->pickup_def,r.launch.pos.data(),r.launch.axis.data());
        if(!entity) {++spawn_failed;fail("spawn failed");return;}
        const auto id=rig::value<std::uint32_t>(read,entity+0xa8).value_or(0);
        int stack=1;
        if(eq && !k->keep) {
            // v790 (user, headset v799: "dropping a grenade I cannot pick up the second one; drop them as one pack, as loot in games"): the
            // whole stack leaves as this one pickup, and taking it back returns the whole stack (Tracked::count)
            const int before=eq->count;
            engine_remove_item(base,c->inventory,eq->item_decl,before);
            const int after=item_count(read,eq->record);
            if(after<0 || after>before) {engine_remove_entity(base,entity);++rolled_back;++remove_failed;fail("inventory not readable after the removal");return;}
            if(after==before) ++infinite_ammo;   // the game's own rule: nothing is consumed (inventory+0x168 > 0)
            stack=before-after;
            engine_sync_ammo(base,eq->comp);
        }
        Tracked t;t.entity=entity;t.id=id;t.item_decl=eq?eq->item_decl:0;t.kind=kind;t.keep=k->keep;t.count=stack;t.spawn_s=t.last_s=now_s();
        // v1518 (review): 10 s, not 4: a refusal takes two presses (each up to 450 ms late) and two waits of up to 2.6 s; a stand-in gone before its
        // conversion left the mine in the stack and it "snapped back" to the hand. end_visuals() still ends it as soon as the real mine is placed.
        if(visual) {t.visual_until=t.spawn_s+static_cast<double>(path.size())*path_dt+10.;t.count=0;t.seq=r.id;t.path=std::move(path);t.path_landed=path_landed;t.land_n=land_n;++visuals_flown;}
        t.flight.launch(r.launch);t.rest_pos=r.launch.pos;t.rest_axis=r.launch.axis;
        tracked_.push_back(t);++dropped;
    }
    // v1514: the world to sweep in (0: none) and one sweep of the flight's sphere, as fly_all's (without a body of its own to skip)
    template<class Read> static std::uintptr_t cast_world(std::uintptr_t base,Read& read) {
#ifdef D2VR_TESTING
        (void)base;(void)read;return cast_hook?std::uintptr_t{1}:std::uintptr_t{0};
#else
        const auto game=rig::value<std::uintptr_t>(read,base+game_rva);if(!game) return 0;
        const auto world=rig::value<std::uintptr_t>(read,*game+NativeWorldTrace::world_offset);
        static const bool trace_ok=NativeWorldTrace::verify(base,read);
        return trace_ok && world && *world?*world:0;
#endif
    }
    template<class Read> static std::optional<WorldTraceHit> sweep_world(std::uintptr_t base,Read& read,std::uintptr_t world,Vec3 a,Vec3 b) {
#ifdef D2VR_TESTING
        (void)base;(void)read;(void)world;if(cast_hook) return cast_hook(a,b);return std::nullopt;
#else
        return NativeWorldTrace::sphere_cast(base,read,reinterpret_cast<NativeWorldTrace::Cast>(base+NativeWorldTrace::cast_rva),
            reinterpret_cast<NativeWorldTrace::Construct>(base+NativeWorldTrace::sphere_ctor_rva),world,a,b,gadget_drop::GadgetFlight::radius,
            kWorldOccluderLayers,kWorldOccluderRequired,nullptr);
#endif
    }
    template<class Read> static void do_convert(std::uintptr_t base,Read& read,std::uint64_t seq) {   // v1514: a refused throw's stand-in becomes the mine's pickup
        auto it=tracked_.begin();for(;it!=tracked_.end();++it) if(it->seq==seq && it->visual_until>0) break;
        if(it==tracked_.end()) return;
        auto& t=*it;const auto c=context(base,read);std::optional<Equipped> eq;if(c) eq=equipped(base,read,*c);
        if(!c || !eq || eq->kind!=t.kind || eq->count<=0 || t.path.empty()) {engine_remove_entity(base,t.entity);tracked_.erase(it);++visuals_ended;return;}   // none left: it just goes
        const int before=eq->count;engine_remove_item(base,c->inventory,eq->item_decl,1);const int after=item_count(read,eq->record);
        if(after<0 || after>before) {engine_remove_entity(base,t.entity);tracked_.erase(it);++remove_failed;fail("inventory not readable after the removal");return;}
        if(after==before) ++infinite_ammo;
        const auto s=t.path.back();std::array<float,3> p{s[0],s[1],s[2]};std::array<float,9> ax{};std::copy(s.begin()+3,s.end(),ax.begin());
        t.count=before-after;t.item_decl=eq->item_decl;t.visual_until=0;t.seq=0;t.path.clear();t.path_hidden=false;t.flight.flying=false;
        engine_teleport(base,t.entity,p,ax);t.commanded=t.rest_pos=p;t.rest_axis=ax;t.have_command=true;t.rested=true;t.rest_s=now_s();
        engine_sync_ammo(base,eq->comp);++visuals_converted;
    }
    template<class Read> static void do_remove_one(std::uintptr_t base,Read& read,Kind kind) {
        const auto c=context(base,read);if(!c) return;
        const auto records=rig::list(read,c->inventory+0x38,4096);if(!records) return;
        for(unsigned i=0;i<records->packed_count && i<inventory_records_max;++i) {
            const std::uintptr_t rec=records->data+i*0x38ull;const auto decl=rig::value<std::uintptr_t>(read,rec);
            if(!decl || !rig::pointer(*decl) || gadget_drop::classify(item_name(read,*decl))!=kind || item_count(read,rec)<=0) continue;
            engine_remove_item(base,c->inventory,*decl,1);++loot_undone;
            if(const auto eq=equipped(base,read,*c);eq && eq->kind==kind) engine_sync_ammo(base,eq->comp);
            return;
        }
    }
    template<class Read> static void do_take(std::uintptr_t base,Read& read,const Request& r) {
        const auto c=context(base,read);if(!c) {++take_failed;fail("no player or inventory");set_take_result(r.id,3,Kind::any);return;}
        std::size_t best=tracked_.size();double best_d=r.reach;
        for(std::size_t i=0;i<tracked_.size();++i) {
            auto& t=tracked_[i];
            if(!t.item_decl || !alive_entity(c->game,read,t.entity,t.id)) continue;   // a free probe spawn has no item to give back
            const auto p=rig::value<std::array<float,3>>(read,t.entity+0x300);if(!p) continue;
            const double d=length(Vec3{(*p)[0]-r.launch.pos[0],(*p)[1]-r.launch.pos[1],(*p)[2]-r.launch.pos[2]});
            if(d<=best_d) {best_d=d;best=i;}
        }
        if(best==tracked_.size()) {++take_none;set_take_result(r.id,2,Kind::any);return;}
        auto& t=tracked_[best];
        if(!t.keep && t.count>0 && engine_add_item(base,c->inventory,t.item_decl,t.count)<=0) {++take_failed;fail("inventory refused the item (full)");set_take_result(r.id,3,Kind::any);return;} // the entity stays
        engine_remove_entity(base,t.entity);
        if(const auto eq=equipped(base,read,*c); !t.keep && eq && eq->kind==t.kind) engine_sync_ammo(base,eq->comp); // v779: the Heart has no ammo count (63a2b0 tail-calls vtable+0x108, past arkCpntHeart's 32 slots); a catch within a frame of the unequip meets it still in the slot
        set_take_result(r.id,1,t.kind);tracked_.erase(tracked_.begin()+static_cast<std::ptrdiff_t>(best));++taken;
    }
    static void set_take_result(std::uint64_t id,int result,Kind kind) {if(!id) return;std::lock_guard<std::mutex> l(m_);take_result_={id,result,kind};}

    template<class Read> static Probe read_probe(std::uintptr_t base,Read& read,const Tracked& t) {
        Probe p;p.have=true;
        p.entity_flags=rig::value<std::uint32_t>(read,t.entity+0xd0).value_or(0);
        p.at=rig::value<std::array<float,3>>(read,t.entity+0x300).value_or(std::array<float,3>{});
        const auto list=rig::list(read,t.entity+0x268,4096);if(!list) return p;
        p.components=list->packed_count;
        for(unsigned i=0;i<list->packed_count;++i) {
            const auto comp=rig::value<std::uintptr_t>(read,list->data+i*8ull);if(!comp) continue;
            const bool st=rig::started(read,*comp).has_value();
            if(rig::typed(read,base,*comp,pickable_vtable)) {p.pickable=true;p.pickable_started=st;}
            else if(rig::typed(read,base,*comp,loot_vtable)) {p.loot=true;p.loot_started=st;}
            else if(rig::typed(read,base,*comp,body_vtable) || rig::typed(read,base,*comp,throwable_body_vtable)) {p.body=true;p.body_started=st;}
            else if(rig::typed(read,base,*comp,mine_vtable) || rig::typed(read,base,*comp,stun_mine_vtable)) {p.mine=true;p.mine_started=st;p.mine_state=rig::value<std::int32_t>(read,*comp+0x108).value_or(-1);}
        }
        return p;
    }

    template<class Read> static void fly_all(std::uintptr_t base,Read& read) {
        if(tracked_.empty()) return;
        const auto game=rig::value<std::uintptr_t>(read,base+game_rva);
        if(!game) return;
        const auto world=rig::value<std::uintptr_t>(read,*game+NativeWorldTrace::world_offset);
        bool can_cast=false;
#ifdef D2VR_TESTING
        can_cast=cast_hook!=nullptr;
#else
        static const bool trace_ok=NativeWorldTrace::verify(base,read);
        can_cast=trace_ok && world && *world;
#endif
        const double now=now_s();
        for(std::size_t i=0;i<tracked_.size();) {
            auto& t=tracked_[i];
            if(!alive_entity(*game,read,t.entity,t.id)) {tracked_.erase(tracked_.begin()+static_cast<std::ptrdiff_t>(i));continue;}   // taken by the native Use, removed or unloaded
            ++i;
            const bool mine=t.kind==Kind::stun_mine || t.kind==Kind::spring_razor || t.kind==Kind::hook_mine;
            if((!t.probed && now-t.spawn_s>=probe_after_s) || (mine && t.probed && now-t.probe_s>=1)) { // a lying mine: its state every second (does it arm?)
                const bool first=!t.probed;t.probed=true;t.probe_s=now;const auto p=read_probe(base,read,t);
                std::lock_guard<std::mutex> l(m_);if(first) probe_=p;if(mine) mine_probes_[t.kind==Kind::spring_razor?1:0]=p;
            }
            if(const auto at=rig::value<std::array<float,3>>(read,t.entity+0x300)) {t.live=*at;t.have_live=true;}
            if(!t.path.empty()) {   // v1514: a thrown stand-in follows its predicted flight by time (what the placement aims at), no live physics
                const std::size_t last=t.path.size()-1;const double fi=(now-t.spawn_s)/path_dt;
                std::array<float,3> p{};std::array<float,9> ax{};
                if(fi>=static_cast<double>(last)) {   // arrived: it stays stuck there, shown, until the real mine replaces it (the caller ends it then)
                    // v1515 (user, headset v1514: "it hits the wall, disappears, shows in my hand again, then sits on the wall"): no wait behind the surface
                    // v1517: except while the caller asks for it (visual_aside): its body made the engine's placement check fail at the landing
                    const auto& s=t.path[last];
                    if(t.seq && aside_seq_.load(std::memory_order_relaxed)==t.seq) {
                        for(unsigned k=0;k<3;++k) p[k]=s[k]-t.land_n[k]*static_cast<float>(path_hide_m);
                        std::copy(s.begin()+3,s.end(),ax.begin());t.path_hidden=false;   // re-placed at the landing once it is cleared
                        if(!t.aside_now) {t.aside_now=true;visuals_aside.fetch_add(1,std::memory_order_relaxed);}
                    } else {
                        if(t.path_hidden) continue;
                        for(unsigned k=0;k<3;++k) p[k]=s[k];
                        std::copy(s.begin()+3,s.end(),ax.begin());t.path_hidden=true;t.aside_now=false;
                    }
                } else {
                    const std::size_t at=static_cast<std::size_t>(fi);const float u=static_cast<float>(fi-static_cast<double>(at));
                    const auto& a=t.path[at];const auto& b=t.path[at+1];const auto& nearer=u<.5f?a:b;
                    for(unsigned k=0;k<3;++k) p[k]=a[k]+(b[k]-a[k])*u;
                    std::copy(nearer.begin()+3,nearer.end(),ax.begin());
                }
                engine_teleport(base,t.entity,p,ax);t.commanded=p;t.have_command=true;
                continue;
            }
            if(t.physics) continue;
            if(t.have_command) {   // it moved by itself since our last Teleport: the engine simulates it now
                const auto at=rig::value<std::array<float,3>>(read,t.entity+0x300);
                if(at && length(Vec3{(*at)[0]-t.commanded[0],(*at)[1]-t.commanded[1],(*at)[2]-t.commanded[2]})>.08) {
                    if(t.flight.flying || now-t.rest_s>settle_watch_s) {t.physics=true;t.flight.flying=false;++physics_seen;continue;}
                    ++deviated;engine_teleport(base,t.entity,t.rest_pos,t.rest_axis);t.commanded=t.rest_pos;continue; // settling: put it back
                }
            }
            if(!t.flight.flying || !can_cast) continue;   // blind: it stays at its last pose
            const double dt=std::min(now-t.last_s,.05);
            if(dt<.001) continue;
            t.last_s=now;
            const Vec3 from=t.flight.pos;const double speed=length(t.flight.vel);
            t.flight.step(dt,[&](Vec3 a,Vec3 b)->std::optional<WorldTraceHit> {
                std::optional<WorldTraceHit> hit;
#ifdef D2VR_TESTING
                if(cast_hook) hit=cast_hook(a,b);else
#endif
                {
                    const auto sweep=[&] {return NativeWorldTrace::sphere_cast(base,read,reinterpret_cast<NativeWorldTrace::Cast>(base+NativeWorldTrace::cast_rva),
                        reinterpret_cast<NativeWorldTrace::Construct>(base+NativeWorldTrace::sphere_ctor_rva),*world,a,b,gadget_drop::GadgetFlight::radius,
                        kWorldOccluderLayers,kWorldOccluderRequired,t.self?&*t.self:nullptr);};
                    hit=sweep();
                    if(hit && hit->entity==t.entity && !t.self) { // its own body (a pickup: native_cast_exclusion takes props only), from the hit's handle as
                        // native_rigid_body maps one (pool world+0x28, count +0x30, record +index*0xb0, full id +0x70, filter word +0x6c); this sweep again
                        const auto pool=rig::value<std::uintptr_t>(read,*world+NativeWorldTrace::body_pool_offset);
                        const auto count=rig::value<std::uint32_t>(read,*world+NativeWorldTrace::body_pool_offset+8);const auto index=hit->body_handle&0xffffffu;
                        if(pool && rig::pointer(*pool) && count && index<*count) {
                            const auto record=*pool+index*0xb0ull;
                            if(rig::value<std::uint32_t>(read,record+0x70)==hit->body_handle) {
                                t.self=NativeCastExclusion{record,hit->body_handle,rig::value<std::uint32_t>(read,record+0x6c).value_or(0)};hit=sweep();}
                        }
                    }
                }
                if(hit && hit->entity==t.entity) {++self_hits;hit->static_support=false;} // its own body is never its floor
                return hit;
            });
            if(!gadget_drop::GadgetFlight::finite(t.flight)) {t.flight.flying=false;continue;}   // never hand the engine a non-finite transform
            if(t.visual_until<=0) flights_.push_back({t.entity,t.id,from,t.flight.pos,t.flight.axis[0],speed,&t.struck});   // a thrown mine's stand-in stuns no one
            t.commanded={float(t.flight.pos.x),float(t.flight.pos.y),float(t.flight.pos.z)};t.have_command=true;
            const auto rows=t.flight.rows();
            engine_teleport(base,t.entity,t.commanded,rows);
            if(!t.flight.flying) {t.rest_pos=t.commanded;t.rest_axis=rows;t.rested=true;t.rest_s=now;++landed;}
        }
    }
    // ---- v1522: the thrown mine's restick ----
    template<class Read> static bool living_npc(std::uintptr_t base,Read& read,std::uintptr_t npc) {   // arkNPC, not dead (+0xd1 bit 0x08, as NativeMelee)
        if(!npc || !rig::typed(read,base,npc,npc_vtable)) return false;
        const auto flags=rig::value<std::uint8_t>(read,npc+0xd1);return flags && !(*flags&8);
    }
    // The first hit on a->b that `accept` takes; up to three rejected hits (the stand-in, another body) are looked past.
    template<class Read,class Accept> static std::optional<WorldTraceHit> first_hit(std::uintptr_t base,Read& read,std::uintptr_t world,Vec3 a,Vec3 b,Accept&& accept) {
        const double total=length(b-a);if(!(total>1e-3)) return {};
        const Vec3 dir=(b-a)*(1/total);
        for(unsigned i=0;i<4;++i) {
            const auto hit=sweep_world(base,read,world,a,b);if(!hit) return {};
            if(accept(*hit)) return hit;
            const Vec3 next=hit->centre+dir*.05;if(dot(b-next,dir)<=0) return {};
            a=next;
        }
        return {};
    }
    // The engine's orientation of the placed mine carried by the rotation that takes the engine's surface normal onto the landing's (its own model
    // axes stay as the engine set them); no usable engine normal: the landing's own frame.
    static std::array<float,9> carried_axis(const std::array<float,9>& engine,Vec3 from_n,Vec3 to_n,const std::array<float,9>& fallback) {
        const double fl=length(from_n),tl=length(to_n);
        if(!(fl>.5) || !(tl>.5) || !gadget_drop::axis_valid(engine)) return fallback;
        from_n=from_n*(1/fl);to_n=to_n*(1/tl);
        Vec3 k=cross(from_n,to_n);const double s=length(k),c=dot(from_n,to_n);
        if(s<1e-6) {
            if(c>0) return engine;
            k=std::abs(from_n.x)<.9?cross(from_n,Vec3{1,0,0}):cross(from_n,Vec3{0,1,0});k=k*(1/length(k));   // opposite: half a turn about any perpendicular
        } else k=k*(1/s);
        const double angle=std::atan2(s,c),cs=std::cos(angle),sn=std::sin(angle);
        std::array<float,9> out{};
        for(unsigned i=0;i<3;++i) {
            const Vec3 v{engine[i*3],engine[i*3+1],engine[i*3+2]};const Vec3 r=v*cs+cross(k,v)*sn+k*(dot(k,v)*(1-cs));
            out[i*3]=static_cast<float>(r.x);out[i*3+1]=static_cast<float>(r.y);out[i*3+2]=static_cast<float>(r.z);
        }
        return gadget_drop::axis_valid(out)?out:fallback;
    }
    template<class Read> static std::uintptr_t master_of(Read& read,std::uintptr_t entity) {   // the entity's bind master (refframe +0x3c8, as NativeWeaponHands)
        const auto bind=rig::value<std::uintptr_t>(read,entity+game_traits::entity_bind_offset).value_or(0);
        return bind && rig::pointer(bind)?rig::value<std::uintptr_t>(read,bind+0x3c8).value_or(0):0;
    }
    template<class Read> static bool stuck_bit(Read& read,std::uintptr_t comp) {
        return (rig::value<std::uint8_t>(read,comp+game_traits::mine_stuck_offset).value_or(0)&game_traits::mine_stuck_bit)!=0;
    }
    // Game thread, each service: while throw ghost_seq_ is pending, the held gadget's ghost (Equipped.comp + mine_ghost_handle); once the engine
    // lets go of the latched one (handle cleared or another ghost), that one is the placed mine (released) and the latch stops.
    // v1523 (D2 headset v1522: 13 of 13 resticks -2, no ghost ever latched; a helper's disassembly): the ghost exists for ONE engine update (the
    // press's event 0xc8 -> 0x451350 sets comp+0x1a0; the next Placeable update 0x4518b0 places it and clears +0x1a0 at 0x451d29), so this
    // service never sees it. The placed mine = the entity absent when the throw began, with a RigidBodyThrowable, nearest the press's hit.
    inline static std::vector<std::uint32_t> before_ids_;inline static std::uint64_t before_seq_{};   // game thread
    static constexpr unsigned registry_slots=0x3fff;static constexpr double placed_any_m=5.;
    template<class Read> static void snapshot_ids(std::uintptr_t base,Read& read,std::uint64_t seq) {   // ponytail: one 16k-slot pass per throw
        const auto game=rig::value<std::uintptr_t>(read,base+game_rva);if(!game) return;
        before_ids_.assign(registry_slots,0);before_seq_=seq;
        for(unsigned s=1;s<registry_slots;++s) if(const auto e=rig::value<std::uintptr_t>(read,*game+0x3130b0+s*8ull);e && *e && rig::pointer(*e))
            before_ids_[s]=rig::value<std::uint32_t>(read,*e+0xa8).value_or(0);
    }
    template<class Read> static bool find_placed(std::uintptr_t base,Read& read,std::uint64_t seq,const std::array<float,3>& at,GhostLatch& g,const std::array<float,3>* hand=nullptr) {
        const auto game=rig::value<std::uintptr_t>(read,base+game_rva);
        if(!game || before_seq_!=seq || before_ids_.size()!=registry_slots) return false;
        // v1523 sim (d2-i: 1 of 3 found): the engine spawns the mine at the hand and its bind moves it to the placement point a later update, so
        // the new mine may still be at the hand: the nearest new one within placed_any_m (it is the only new mine since the throw began)
        // v1523 sim (d2-i run 3: 2 of 3 missed, both with the engine's check invalid at the spawn: the engine took another path than the placed
        // ghost): a new entity named as a mine (decl "mine" / "razor") is the fallback, moved as a world mine (no engine stick without its component)
        double best=placed_any_m,best_named=placed_any_m;bool found=false;GhostLatch named{};std::string named_decl;
        for(unsigned s=1;s<registry_slots;++s) {
            const auto e=rig::value<std::uintptr_t>(read,*game+0x3130b0+s*8ull);if(!e || !*e || !rig::pointer(*e)) continue;
            const auto id=rig::value<std::uint32_t>(read,*e+0xa8).value_or(0);if(!id || id==before_ids_[s]) continue;
            if(std::any_of(tracked_.begin(),tracked_.end(),[&](const Tracked& t){return t.entity==*e;})) continue;   // a stand-in of ours
            const auto p=rig::value<std::array<float,3>>(read,*e+0x300);if(!p) continue;
            // v145825 (DOTO sim h1: a direct press 5.5 m away missed): the new mine starts at the hand, so the nearer of the press point and the hand
            double d=length(Vec3{(*p)[0]-at[0],(*p)[1]-at[1],(*p)[2]-at[2]});
            if(hand) d=std::min(d,length(Vec3{(*p)[0]-(*hand)[0],(*p)[1]-(*hand)[1],(*p)[2]-(*hand)[2]}));
            if(!(d<best) && !(d<best_named)) continue;
            bool typed=false;
            if(d<best) if(const auto list=rig::list(read,*e+0x268,4096)) for(unsigned i=0;i<list->packed_count && i<64;++i) {
                const auto c=rig::value<std::uintptr_t>(read,list->data+i*8ull);
                if(c && *c && rig::typed(read,base,*c,throwable_body_vtable) && rig::value<std::uintptr_t>(read,*c+0x10)==*e) {best=d;found=typed=true;g.entity=*e;g.comp=*c;g.id=id;break;}
            }
            if(!typed && d<best_named) {
                std::string n=spawn_name(read,*e)+"|"+decl_name(read,*e);for(auto& ch:n) ch=static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
                // v145834 (DOTO sim k2: the name tier took "hook_mine_sphere_NNNNN", the Hook Mine's trigger sphere, 4.8 cm from its mine): the mine
                // body, not a part named after it
                if((n.find("mine")!=std::string::npos || n.find("razor")!=std::string::npos) && n.find("sphere")==std::string::npos) {best_named=d;named.entity=*e;named.comp=0;named.id=id;named_decl=n;}
            }
        }
        if(!found && named.entity) {g.entity=named.entity;g.comp=0;g.id=named.id;found=true;++restick_named;}
        {std::string n=found?spawn_name(read,g.entity)+"|"+decl_name(read,g.entity):std::string{};std::lock_guard<std::mutex> l(m_);last_found_decl_=n.substr(0,95);}   // "spawn|model" for the event
        return found;
    }
    template<class Read> static void latch_service(std::uintptr_t base,Read& read) {
        const auto seq=ghost_seq_.load(std::memory_order_relaxed);if(!seq) return;
        if(restick_scan.load(std::memory_order_relaxed) && before_seq_!=seq) snapshot_ids(base,read,seq);   // v1523: before the press spawns the mine
        GhostLatch g;{std::lock_guard<std::mutex> l(m_);g=ghost_;}
        if(g.seq!=seq) g=GhostLatch{seq};
        if(g.released || !restick_verified(base,read)) return;
        const auto c=context(base,read);if(!c) return;
        const auto eq=equipped(base,read,*c);
        std::uintptr_t comp=eq && eq->comp?engine_ghost(base,eq->comp+game_traits::mine_ghost_handle):0;
        std::uintptr_t entity=0;std::uint32_t id=0;
        if(comp && rig::typed(read,base,comp,throwable_body_vtable)) {
            entity=rig::value<std::uintptr_t>(read,comp+0x10).value_or(0);id=entity?rig::value<std::uint32_t>(read,entity+0xa8).value_or(0):0;
            if(!alive_entity(c->game,read,entity,id)) entity=0;
        }
        if(g.entity && entity!=g.entity) g.released=true;   // placed (the engine cleared or replaced its ghost)
        else if(entity && !g.entity) {g.comp=comp;g.entity=entity;g.id=id;++ghosts_latched;}
        std::lock_guard<std::mutex> l(m_);ghost_=g;
    }
    template<class Read> static void measure_restick(std::uintptr_t base,Read& read) {
        auto& k=restick_check_;if(!k.frames || --k.frames) return;
        const auto game=rig::value<std::uintptr_t>(read,base+game_rva);
        const std::uintptr_t entity=k.entity;
        RestickResult r;{std::lock_guard<std::mutex> l(m_);r=restick_result_;}
        if(r.seq!=k.seq) return;
        if(game && alive_entity(*game,read,entity,k.id)) {
            if(const auto p=rig::value<std::array<float,3>>(read,entity+0x300)) r.after_m=length(Vec3{(*p)[0]-k.at[0],(*p)[1]-k.at[1],(*p)[2]-k.at[2]});
            r.stuck=stuck_bit(read,k.comp);r.master=master_of(read,entity);
        }
        r.measured=true;std::lock_guard<std::mutex> l(m_);restick_result_=r;
    }
    template<class Read> static void do_restick(std::uintptr_t base,Read& read,std::uint64_t seq,const std::array<float,3>& engine_n,const std::array<float,3>& engine_hit) {
        RestickResult res{};res.seq=seq;
        const auto finish=[&](int code,const std::array<float,3>& at,std::uintptr_t entity,std::uintptr_t comp,std::uint32_t id) {
            res.result=code;res.measured=!entity;   // nothing moved: reported now, else after_m two services later
            if(code==1) ++resticks_npc;else if(code==2) ++resticks_world;else if(code==3) ++resticks_floor;else if(code==4) ++resticks_already;else if(code==6) ++resticks_sensor;else ++restick_failed;
            {std::lock_guard<std::mutex> l(m_);restick_result_=res;}
            restick_check_=entity?RestickCheck{seq,entity,comp,id,at,3}:RestickCheck{};
            end_visuals();   // the stand-in goes either way (placed by the engine; moved to the landing when code > 0)
        };
        if(!restick_verified(base,read)) {finish(-1,{},0,0,0);return;}
        GhostLatch g;{std::lock_guard<std::mutex> l(m_);g=ghost_;}
        if(g.seq!=seq || !g.entity || !g.released) {   // v1523: the latch missed the one-update ghost: the placed mine by the registry scan
            g=GhostLatch{seq};
            if(!restick_scan.load(std::memory_order_relaxed) || !find_placed(base,read,seq,engine_hit,g,landing_.seq==seq?&landing_.launch:nullptr)) {
                // v1526 (D2 sim v1525 d2-i: the third restick ran in the update the engine used the mine, before its entity existed): look again for up
                // to restick_retry_max services (~0.25 s) before giving up
                if(restick_scan.load(std::memory_order_relaxed)) {
                    if(retry_seq_!=seq) {retry_seq_=seq;retries_=0;}
                    if(retries_<restick_retry_max) {++retries_;++restick_retried;Request again{};again.op=Op::restick;again.id=seq;again.launch.vel=engine_n;again.launch.pos=engine_hit;if(push(again)) return;}
                }
                ++restick_scan_miss;finish(-2,{},0,0,0);return;}
            g.released=true;++restick_scanned;
        }
        const auto game=rig::value<std::uintptr_t>(read,base+game_rva);
        const std::uintptr_t entity=g.entity;
        if(!game || !alive_entity(*game,read,entity,g.id) ||
           (g.comp && (!rig::typed(read,base,g.comp,throwable_body_vtable) || rig::value<std::uintptr_t>(read,g.comp+0x10)!=entity))) {finish(-3,{},0,0,0);return;}   // v1523: comp 0 = found by name
        if(landing_.seq!=seq || !landing_.landed) {finish(-4,{},0,0,0);return;}
        const auto& L=landing_;
        const Vec3 at{L.at[0],L.at[1],L.at[2]};const Vec3 land_n{L.rows[6],L.rows[7],L.rows[8]};
        const auto now_at=rig::value<std::array<float,3>>(read,entity+0x300);
        if(now_at) res.engine_off_m=length(Vec3{(*now_at)[0],(*now_at)[1],(*now_at)[2]}-at);
        res.master_before=master_of(read,entity);
        // v1528: the engine placed it from our sensor answer (MineSensorOverride): measured only, never moved or stuck again (a second stick on a guard)
        // v1529 (DOTO sim k1: a throw at a slope while looking up was placed 2.08 m off, unbound): a world landing more than 10 cm off falls
        // through to the restick below (moved, as v1526); a guard keeps the engine's stick (a walking guard reads "off" against the landing)
        if(MineSensorOverride::took(seq) && (L.npc || !(res.engine_off_m>=.10))) {finish(6,L.at,entity,g.comp,g.id);return;}
        if(MineSensorOverride::took(seq)) ++sensor_diverged;
        const auto engine_axis=rig::value<std::array<float,9>>(read,entity+0x30c).value_or(L.rows);
        const Vec3 en{engine_n[0],engine_n[1],engine_n[2]};
        const std::uintptr_t world=cast_world(base,read);
        Vec3 target=at,target_n=land_n;std::uintptr_t master=0;int code=2;
        if(L.npc) {
            const std::uintptr_t npc=L.entity;
            if(world && alive_entity(*game,read,npc,L.id) && living_npc(base,read,npc)) {
                // it may have moved since the prediction: the landing carried by its origin's motion, swept again along the throw's last direction
                const auto o=rig::value<std::array<float,3>>(read,npc+0x300).value_or(L.origin);
                const Vec3 moved=at+Vec3{o[0]-L.origin[0],o[1]-L.origin[1],o[2]-L.origin[2]};
                const auto hit=first_hit(base,read,world,moved-L.dir*.6,moved+L.dir*.6,[&](const WorldTraceHit& h){return h.entity==npc;});
                const auto record=hit?NativeWorldTrace::body_exclusion(read,world,hit->body_handle):std::nullopt;   // re-resolved by its full id (v1384: never a stale one)
                if(hit && record && g.comp) {   // v1523: the engine stick needs the mine's RigidBodyThrowable (a mine found by name goes to the floor below)
                    const Vec3 n=hit->normal_valid?hit->normal:land_n;const Vec3 p=hit->point+n*gadget_drop::GadgetFlight::stick_lift;
                    const std::array<float,3> pos{float(p.x),float(p.y),float(p.z)};
                    gadget_drop::GadgetFlight f;f.axis={Vec3{L.rows[0],L.rows[1],L.rows[2]},Vec3{L.rows[3],L.rows[4],L.rows[5]},n};f.land(n);
                    const auto axis=carried_axis(engine_axis,en,n,f.rows());
                    if(!engine_stick(base,g.comp,pos,axis,record->record)) {finish(-5,pos,entity,g.comp,g.id);return;}
                    res.npc=true;res.npc_id=L.id;finish(1,pos,entity,g.comp,g.id);return;
                }
            }
            // the guard is gone (dead, unloaded) or off the line: the floor under the landing
            if(!world) {finish(-6,{},0,0,0);return;}
            const auto floor=first_hit(base,read,world,at+Vec3{0,0,.3},at-Vec3{0,0,3.},[](const WorldTraceHit& h){return h.static_support && h.normal_valid && h.normal.z>=.7;});
            if(!floor) {finish(-7,{},0,0,0);return;}
            target=floor->point+floor->normal*gadget_drop::GadgetFlight::stick_lift;target_n=floor->normal;master=floor->entity;code=3;
        } else {
            if(res.engine_off_m>=0 && res.engine_off_m<.10) {finish(4,L.at,entity,g.comp,g.id);return;}   // the engine set it down at the landing
            if(L.hit && L.entity && alive_entity(*game,read,L.entity,L.id)) master=L.entity;
        }
        if(!master) master=res.master_before;   // no entity of the landing: the master the engine gave it
        const std::array<float,3> pos{float(target.x),float(target.y),float(target.z)};
        gadget_drop::GadgetFlight f;f.axis={Vec3{L.rows[0],L.rows[1],L.rows[2]},Vec3{L.rows[3],L.rows[4],L.rows[5]},target_n};f.land(target_n);
        const auto axis=carried_axis(engine_axis,en,target_n,f.rows());
        engine_teleport(base,entity,pos,axis,1);   // as the stick's non-actor branch: Teleport(mine, pos, axis, 1), then Bind(master, mine, empty tag)
        if(master && master!=entity && !engine_bind(base,master,entity)) {finish(-5,pos,entity,g.comp,g.id);return;}
        finish(code,pos,entity,g.comp,g.id);
    }
    static void publish() {
        std::vector<Published> out;
        for(const auto& t:tracked_) out.push_back({t.have_live?t.live:t.have_command?t.commanded:t.rest_pos,t.kind,t.rested || t.physics,t.entity,t.keep});
        std::lock_guard<std::mutex> l(m_);published_=std::move(out);
    }
};
inline NativeGadgetDrop::TakeResult NativeGadgetDrop::take_result_{};
inline NativeGadgetDrop::ThrowPrediction NativeGadgetDrop::prediction_{};
inline NativeGadgetDrop::Landing NativeGadgetDrop::landing_{};
inline NativeGadgetDrop::GhostLatch NativeGadgetDrop::ghost_{};
inline NativeGadgetDrop::RestickResult NativeGadgetDrop::restick_result_{};
inline NativeGadgetDrop::RestickCheck NativeGadgetDrop::restick_check_{};
} // namespace d2vr
