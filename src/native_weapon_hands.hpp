#pragma once
// Full-grip sword on the game thread (user 2026-10-13: hold the grip to hold a weapon; release at its holster to holster it,
// anywhere else to drop it). Static ABI, Steam 17576867 (docs/native-weapon-equip-research.md):
// - every equip goes through the player FSM's EquipChange state (53 right hand, 64 left): params 835590(out, item, code,
//   requester), request 8024d0(fsm, state, params). Codes: 0 holster, 4 draw the remembered item, 0x20 instant, 0x40 fast clip;
//   requester 0x5b = none. The FSM queue has no lock: game thread only.
// - no lock while the sword lies in the world (an anonymous lock may be saved with the game and leave the hand stuck): a
//   native redraw simply calls the dropped copy back (SwordGrip).
// - the dropped sword is the game's sword prop: FindDecl 1e030(entityDef type 0x2434170, name, 0, 0), SpawnEntityDefAt
//   8ae9b0(game, decl, origin, axis, owner, hidden, scale, linVel, angVel), removal 883f60(entity, remove event 0x39a6f30, 0).
//   Spawned this way its components never start (sim v407: identity flags 0x20000002) and Havok never moves it, not even with
//   the grab motor's velocity (sim v413: three writes, no motion). So the mod flies it: gravity, spin, the native world
//   sphere-cast for what it meets, and idEntity::Teleport 87d1e0(entity, origin, axis rows, 0) every game frame.
#include "seh_copy.hpp"
#include <windows.h>
#include "game_profile.hpp"
#include "game_rig.hpp"
#include "native_rigid_body.hpp"
#include "native_melee.hpp"
#include "native_slash_speed.hpp"
#include "native_block_eligibility.hpp"
#include "native_world_trace.hpp"
#include "native_grab.hpp"
#include "ragdoll_safety.hpp"
#include "corpse_diagnostics.hpp"
#include "guard_probe.hpp"
#include "native_weapon_visibility.hpp"
#include "native_manual_equip_runtime.hpp"
#include "crash_observer.hpp"
#include "held_copy.hpp"
#include "gun_catch.hpp"
#include "native_ranged_fire.hpp"
#include "diagnostics.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>
#include <set>
#include <vector>
#include <string>
#include <string_view>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <cstring>

namespace d2vr {
// One step of a thrown or dropped rigid sword the mod moves itself (pure: the world is a callback). Game world, Z up.
struct SwordFlight {
    Vec3 pos{},vel{},spin_axis{};std::array<Vec3,3> axis{};double spin{};unsigned bounces{};bool flying{};
    double age{}; // seconds since launch
    static constexpr double gravity=9.81,radius=.04,max_flight_s=6.0; // a sword that never meets the world (off the map) stops here
    static bool finite(const SwordFlight& f) noexcept {
        const auto ok=[](const Vec3& v){return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);};
        return ok(f.pos) && ok(f.vel) && ok(f.spin_axis) && ok(f.axis[0]) && ok(f.axis[1]) && ok(f.axis[2]) && std::isfinite(f.spin);
    }
    // cast(from, to) -> the world hit, if any. Returns true while still flying.
    template<class Cast> bool step(double dt,Cast&& cast) {
        if(!flying) return false;
        age+=dt;
        if(age>=max_flight_s || !finite(*this)) {flying=false;vel={};return false;} // pos stays the last finite position
        vel.z-=gravity*dt;const auto next=pos+vel*dt;
        if(const std::optional<WorldTraceHit> hit=cast(pos,next)) {
            const auto n=hit->normal;
            if(!hit->static_support) {pos=next;return true;}
            if(hit->initial_overlap) {
                if(hit->normal_valid && n.z>=.7) {pos=hit->point+n*(radius+.01);land(n);return false;}
                pos=next;return true;
            }
            pos=hit->centre+n*.01;
            if(length(vel)>3 && bounces<2 && n.z<.7) {vel=(vel-n*(2*dot(vel,n)))*.3;spin*=.5;++bounces;} // glances off a wall
            else if(n.z>=.7) land(n);
            else if(const double into=dot(vel,n);into<0) vel=vel-n*into;
            return flying;
        }
        pos=next;
        if(spin!=0) {const double a=spin*dt,c=std::cos(a),s=std::sin(a);const auto u=spin_axis;
            for(auto& v:axis) v=v*c+cross(u,v)*s+u*(dot(u,v)*(1-c));}
        return true;
    }
    void land(Vec3 n) { // it lies on the surface: the blade in the surface plane, flat side down
        flying=false;vel={};
        auto blade=axis[0]-n*dot(axis[0],n);if(length(blade)<1e-3) blade=axis[1]-n*dot(axis[1],n);
        if(length(blade)<1e-3) blade=std::abs(n.x)<.9?Vec3{1,0,0}:Vec3{0,1,0};
        blade=blade*(1/length(blade));blade=blade-n*dot(blade,n);blade=blade*(1/length(blade));
        axis={blade,cross(n,blade),n};
    }
};
// A settled corpse a wake posted for (see NativeWeaponHands::wake_pending_).
struct WakeEntry {bool used{},retried{};std::uintptr_t entity{};std::uint32_t id{};unsigned side{};std::uint64_t at_ms{};};
// Dual wield visuals (NativeWeaponHands::service_mirror): the drawn pose each hand was last fed, one record per engine slot while the hands are
// mirrored (slot 0 = the sword, slot 1 = pistol/crossbow/...), and the copy entities (by def index).
struct HeldFeed {held_copy::Pose pose{};bool have{};std::chrono::steady_clock::time_point at{};held_copy::Motion speed{1,10};Vec3 root{};bool have_root{};}; // root: the player's model origin when the hand was drawn
struct HeldCopy {std::uintptr_t ent{};std::uint32_t id{};bool shown{};std::string model{};};   // model: the one match_player_model set (v145835)
struct HeldSlot {
    static constexpr unsigned none=~0u;
    std::uintptr_t native{},cand{},owed{};std::uint32_t native_id{},cand_id{},owed_id{},fail_id{};unsigned def{none},cand_def{none};
    held_copy::OffsetFilter offset;bool locked{},we_hid{},cand_ok{},have_cmd{};held_copy::Pose cmd{};std::uint64_t looked{},owed_looked{};
    unsigned side{}; // the hand the offset was measured at (dual wield: the native weapon may ride the other hand)
    void drop() {native=0;native_id=0;def=none;offset.reset();locked=we_hid=have_cmd=false;} // looked/cand/owed/fail_id outlive the item
};
// Dual wield, row A (docs/dual-wield-two-hands-plan.md): entities the mod spawns from *_midnight.def / guard defs are pooled (hidden and shown
// again, removed only on session stop: the sword copy's rule), a gun thrown into the world is one of two LyingGun, and a copy a hand holds is a HeldSide.
struct PoolEnt {const char* def{};std::uintptr_t ent{};std::uint32_t id{};bool in_use{},shown{};};
struct LyingGun {
    bool present{},native{};int pe{-1};const char* def{};unsigned kind{};SwordFlight flight{};LARGE_INTEGER qpc{};std::uint64_t since{},stow_ms{},checked_ms{};
    std::vector<std::uintptr_t> struck; // v783: the guards this throw stunned (thrown_stun)
    // native only: what brings it back (the inventory record is found again by decl and entity id; the record pointer moves when the list grows)
    std::uintptr_t item_decl{},ammo_decl{},entity{};std::uint32_t item_spawn{};
    gun_catch::Lying c{}; // v1224: native only: the unequip since the drop and a catch made before it finished
    int park{-1}; // 2026-11-27: a copy holstered on a hip (0 left, 1 right): held there (park_place), never flies or goes back by itself
};
struct HeldSide {int pe{-1};bool shown{},have_cmd{};const char* failed{};unsigned tries{};std::uint64_t retry_at{};held_copy::Pose cmd{};}; // failed: the def that did not spawn; retried every 250 ms, 12 times
struct Adopt {int pe{-1};const char* def{};std::uint64_t tick{};}; // v1113: a lying gun picked up as a copy, still shown, waiting for held_copy() to want it (no hide-and-reshow flicker)
struct HeldPub {bool valid{};held_copy::Pose pose{};std::uint64_t tick{};std::uintptr_t ent{};std::uint32_t id{};};
// v1101: the copy a hand draws (the mirror copy of a natively equipped weapon, or a mod-owned held copy), as the render thread's weapon
// publisher needs it for draw-time placement (src/dxgi_probe.cpp publish_weapon_draw -> weapon_draw_place.hpp). `read` is the hand
// pose the copy was last placed from (the same 15-float model-frame layout: origin, three axis rows, scales), `serial` counts those
// placements: exactly the native weapon's (tick frame, hand read, read serial) pair, so the same pair-validity rules apply. The draw's
// model frame itself is read live from entity+0xf0 -> model+0x1860 by the publisher, like the native weapon's.
struct CopyDraw {bool valid{};std::uintptr_t entity{};std::uint32_t id{};std::array<float,15> read{};std::array<float,15> offset{};bool offset_valid{};std::uint64_t serial{};std::uint64_t write_serial{};unsigned kind{};};
// A lying gun as the input thread sees it (NativeWeaponHands::gun_copy).
// v1224: unequipping = slot 1 still shows this native gun since its drop; claimed = a catch already took it (gun_catch::Lying)
struct GunCopyInfo {bool present{},flying{},native{},unequipping{},claimed{};unsigned kind{};std::array<float,3> pos{};std::array<float,9> axis{1,0,0,0,1,0,0,0,1};const char* def{};std::uint64_t since{};int park{-1};std::uintptr_t entity{};std::uint32_t id{};};
// v1102: a copy placement's report to the draw-time weapon publisher (src/weapon_draw_place.hpp WriteLog): the physical hand
// that draws the copy, its entity, the exact hand pose it was placed from and the writer kind (2 mirror, 3 mod-held). v1104: returns
// the WriteLog serial that identifies that note (0 when the note was dropped), so a fallback candidate built from CopyDraw is ordered
// in the same serial space as the ring instead of the CopyDraw's own serial.
using CopyDrawWrite=std::uint64_t (*)(unsigned side,std::uintptr_t entity,std::uint32_t id,const float* read15,unsigned kind) noexcept;
// One placement of the holstered hip copy (NativeWeaponHands::hip_placed): where it was put and the root the player was expected at after that
// frame's physics. At namespace scope: a nested struct with member initializers cannot size a static member inside the incomplete class.
struct NativeHipPlaced {Vec3 position{};Vec3 root{};std::uint64_t serial{};bool root_valid{};};
class NativeWeaponHands {
    friend struct NativeHipVisibilityFixture;
    friend struct NativeWeaponExchangeFixture;
    friend struct WakeBudgetCheck;
    friend struct GunCopiesFixture;
public:
    enum class Op : unsigned {draw,sheathe,drop,pickup,recall,stow,gun_draw,gun_holster,shove,ragdoll,yank,wake,living_start,living_pull,
        gun_drop,gun_pickup,slot1_restore,test_equip,slot1_unequip,carry_left_redraw,real_copy,test_give,test_give_item,gun_unpark}; // dual wield (row A): see gun_drop / gun_pickup / slot1_restore below; test_equip: the "equip" test command; slot1_unequip: the Heart let go (v771); gun_unpark: v1533 hip swap
    // G6 (plan Task 14): the hold of a living NPC pulls him (the existing teleport 0x87d1e0, horizontal steps toward the hand) only when the guard_probe
    // experiments (plan Task 13, docs/BONELAB-FEEL-GUARD-PULL-RE.md) showed no snap-back and no yaw pop. Set from that verdict.
    static constexpr bool living_pull_enabled=false;
    // shove: the game's TakeDamage on target (an arkNPC) with damage decl `decl` (a name under the damage type), from pos
    // along vel (the push direction), amount 0 = the decl's own.
    struct Request {Op op{};std::array<float,3> pos{},vel{},spin{};std::array<float,9> axis{1,0,0,0,1,0,0,0,1};std::uintptr_t target{};const char* decl{};float amount{};unsigned side{};bool free_look{},as_copy{};std::uint64_t manual_generation{},manual_xr_epoch{};NativePlayerStateLease manual_owner;bool park{};};   // park: gun_drop of a copy onto the hand's own hip (2026-11-27)
    // The exact sword the hand holds (the cinematic copy of sword_player.md6: refframe + animation, no physics, no audio). The
    // howler sword prop used before carried an audio component; spawned and removed 47 times in a headset session, the audio
    // update crashed on a freed emitter (2026-10-13, rva 0xc3e00 from 0x709de7). One copy per level, hidden and shown again.
    static constexpr const char* sword_copy_decl=game_traits::sword_copy_def;   // D2: dunwall/midnightassets/sword_player_midnight.def (src/game_profile.hpp)
    // Any thread: queued for the next game-thread service.
    static bool request(const Request& r) {
        const auto ok=[](const auto& a){return std::all_of(a.begin(),a.end(),[](float v){return std::isfinite(v);});};
        if(!ok(r.pos) || !ok(r.vel) || !ok(r.axis) || !ok(r.spin)) return false; // NaN into Teleport/spawn reaches every physics body (REA Q4)
        Request q=r;if((q.op==Op::gun_drop || q.op==Op::test_give_item) && q.decl) q.decl=intern(q.decl); // a def name from the caller's stack or a game string must outlive the queue
        std::lock_guard<std::mutex> lock(m_);
        if(queue_.size()<8) {queue_.push_back(q);if(r.op==Op::gun_holster)++holster_enqueued_;return true;}
        if(r.op==Op::gun_holster)++holster_dropped_;
        return false;
    }
    static NativeWeaponVisibility::Snapshot visibility() {
        std::lock_guard<std::mutex> lock(m_);auto snapshot=visibility_;
        snapshot.holster_enqueued=holster_enqueued_;snapshot.holster_dropped=holster_dropped_;
        snapshot.holster_serviced=holster_serviced_;snapshot.holster_request_returned=holster_returned_;snapshot.holster_failed=holster_failed_;
        return snapshot;
    }
    // The dropped copy, published by the game thread for the input thread (pickup reach, recall).
    struct Copy {bool present{},flying{};std::array<float,3> pos{},blade{};std::uint64_t since{};std::string trace;};
    static Copy copy() {std::lock_guard<std::mutex> l(m_);return published_;}
    inline static std::atomic<std::uint64_t> ops{},failures{},spawned{},removed{},thrown_hits{},flight_frames{},services{},props_marked{},prop_hits{};
    inline static std::atomic<float> thrown_peak{}; // launch speed of the last drop, m/s
    inline static std::atomic<bool> phys_decl_ok{};inline static std::atomic<std::uint64_t> ragdolls{},yanks{},wakes{},holds_down{},squeezes{},guard_grabs{};
    // START_RAGDOLL budget (Bonelab feel Task 11). Every wake of a settled corpse asks post_budget first: one post per wake, one retry after 1 s
    // if the primary body still does not read dynamic, then a refusal (take_wake_refusal: the input thread pulses the hand), global ceiling 2/s.
    // build/no-ragdoll-posts disables it (dxgi_probe), which also stops the legacy living-guard yank's posts (no ceiling for those, deviation 4).
    // wake_diag / wake_lockout are set by dxgi_probe (the NativeGrab's diagnostics and runaway lockout); null in a bare process.
    inline static EventPostBudget post_budget;
    inline static CorpseDiagnostics* wake_diag=nullptr;
    inline static EntityLockout* wake_lockout=nullptr;
    static bool take_wake_refusal(unsigned side) noexcept {return wake_refused_[side&1u].exchange(false);}
    inline static std::atomic<float> last_guard_d{},last_guard_up{}; // diagnostics: the nearest living guard to the hand at the last search
    inline static std::atomic<int> last_ragdoll{};inline static std::atomic<int> last_shove{-2}; // -2 none, -1 no decl, 0 applied, 1 rejected, 2 fault
    template<class Read> static bool verify(std::uintptr_t base,Read& read) {
        static const std::array<std::pair<std::uintptr_t,std::array<unsigned char,16>>,6> pins{{
            {0x835590,{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xec,0x20,0x8b}},
            {0x8024d0,{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xec,0x30,0x48}},
            {0x1e030,{0x44,0x88,0x44,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57}},
            {0x8ae9b0,{0x40,0x57,0x41,0x56,0x41,0x57,0x48,0x83,0xec,0x40,0x48,0xc7,0x44,0x24,0x20,0xfe}},
            {0x883f60,{0x48,0x83,0xec,0x28,0x45,0x33,0xc9,0xe8,0xc4,0x00,0x00,0x00,0x48,0x83,0xc4,0x28}},
            {0x87d1e0,{0x48,0x83,0xec,0x38,0xc7,0x44,0x24,0x20,0x00,0x00,0x00,0x00,0xe8,0x0f,0x00,0x00}}}};
        for(const auto& [rva,code]:pins) {std::array<unsigned char,16> got{};if(!read(base+rva,got.data(),got.size()) || got!=code) return false;}
        return true;
    }
    // Game thread (NativeInteractionAim stage-0 scope), gameplay only.
    template<class Read> static void service(std::uintptr_t base,Read& read) {
        std::vector<Request> work;{std::lock_guard<std::mutex> l(m_);work.swap(queue_);}
        ++services;static const bool verified=verify(base,read);
        static const bool decl_probe=[&]{phys_decl_ok=phys_damage(base,read)!=0;return true;}();(void)decl_probe; // live check of the damage-type FindDecl
        if(!verified) {failures+=work.size();return;}
        auto& manual_equip=NativeManualEquipRuntime::process_owner();
        const auto manual_status=manual_equip.status();
        if(manual_status.installed)manual_equip.service_game_callback(player_fsm(base,read));
        for(const auto& r:work) {
            ++ops;CrashOperation operation("native weapon hands");
            bool ok=true;
            switch(r.op) {
            case Op::draw: ok=equip(base,read,0x04);break;
            case Op::sheathe: ok=equip(base,read,0x00);break;
            case Op::drop: // out of the hand at once; its damage identity is taken first, while the sword is still in the hand
                sword_=NativeMelee::sword(base,read);
                // user 2026-10-14: a thrown sword kills an unaware guard outright. 1000 = generic_fatality's m_maxDamage, the game's
                // own fatality amount; the health component (0x718fe0) clamps it to his hp, so he dies the game's own death.
                if(sword_) sword_->unaware_amount=1000.f;
                ok=equip(base,read,0x20);
                if(ok) {if(alive(base,read)) {visible(base,read,copy_,true);shown_=true;} else ok=spawn(base,read,r);}
                if(ok && sword_) match_player_model(base,read,copy_,sword_->entity,copy_model_);   // v145835: the blade in the hand, not the def's
                if(ok) launch(r);
                break;
            case Op::pickup: stash(base,read);ok=equip(base,read,0x44);break;
            case Op::recall: stash(base,read);break;
            case Op::stow: ok=equip(base,read,0x20);break; // a drop met a running equip clip, which cancels an instant unequip
            case Op::gun_draw:
                ok=service_gun_draw(base,read,r,manual_equip);
                break;
            case Op::gun_holster:
                ++holster_serviced_;ok=equip_holster(base,read,r);
                if(ok)++holster_returned_;else ++holster_failed_;
                break;
            case Op::shove: ok=shove(base,read,r);break;
            case Op::ragdoll: ok=ragdoll(base,read,r.target,r.vel);break;
            case Op::yank: ok=yank(base,read,r);break;
            case Op::wake: ok=wake(base,read,r);break;
            case Op::living_start: ok=living_start(base,read,r);break;
            case Op::living_pull: ok=living_pull(base,read,r);break;
            case Op::gun_drop: try {ok=gun_drop(base,read,r);} catch(...) {ok=false;} if(!ok) ++gun_failed;break;
            case Op::gun_unpark: unpark(base,read,r.side&1u);break;   // v1533: the native gun was holstered onto a hip that carried a parked copy
            case Op::gun_pickup: try {ok=gun_pickup(base,read,r,manual_equip);} catch(...) {ok=false;} if(!ok) ++gun_failed;break;
            case Op::slot1_restore: try {ok=slot1_restore(base,read);} catch(...) {ok=false;} if(ok) ++slot1_restores;else ++gun_failed;break;
            case Op::test_equip: try {ok=test_equip(base,read,r.decl);} catch(...) {ok=false;} break;
            case Op::test_give: try {ok=test_give(base,read,static_cast<int>(r.target));} catch(...) {ok=false;give_result_.store(-9,std::memory_order_relaxed);} break;
            case Op::test_give_item: try {ok=test_give_item(base,read,r.decl,static_cast<int>(r.target));} catch(...) {ok=false;give_result_.store(-9,std::memory_order_relaxed);} break;
            case Op::real_copy: {CrashOperation copy_operation("real copy experiment");try {ok=real_copy(base,read,r.decl,r.pos);} catch(...) {ok=false;}} break;
            case Op::carry_left_redraw: try {ok=carry_redraw(base,read,r.target);} catch(...) {ok=false;} break; // v1041/v1044: the left item CarryCorpse put away, equipped again
            case Op::slot1_unequip: try {ok=dual_wield_.load(std::memory_order_relaxed) && equip(base,read,0x20,64);} catch(...) {ok=false;} break; // the engine's own instant unequip (as a native gun_drop)
            }
            if(!ok) ++failures;
        }
        if(copy_ && shown_ && flight_.flying) {CrashOperation operation("native weapon flight");try {fly(base,read);} catch(...) {flight_.flying=false;}}
        {CrashOperation operation("native body carry");try {body_carry_tick(base,read);} catch(...) {body_carry_=BodyCarry{};}}
        {CrashOperation operation("native hip holster");try {service_hip(base,read);} catch(...) {}}
        {CrashOperation operation("native mirrored hands");try {service_mirror(base,read);} catch(...) {}}
        {CrashOperation operation("native gun copies");try {service_guns(base,read);} catch(...) {}}
        {CrashOperation operation("native belt gadget");try {service_belt(base,read);} catch(...) {++belt_faults;}}
        {CrashOperation operation("native thrown gadget hide");try {service_gadget_hide(base,read);} catch(...) {}}
        if constexpr(game_traits::ranged_player_weapon_is_voltaic) {CrashOperation operation("native forearm gun hide");try {service_forearm_native(base,read);} catch(...) {}}
        {CrashOperation operation("native copy upgrades");try {service_upgrades(base,read);} catch(...) {}}
        hold_down(base,read);
        service_wake_retries(base,read,clock_ms());
        service_guard_probe(base,read);
        if(const auto t=NativeGrab::take_thrown()) {CrashOperation operation("native thrown prop");try {thrown_prop(base,read,*t);} catch(...) {}}
        if(prop_.until && GetTickCount64()<prop_.until) {CrashOperation operation("native thrown prop flight");try {fly_prop(base,read);} catch(...) {prop_.until=0;}}
        publish(base,read);
        const auto visibility_now=GetTickCount64();
        if(visibility_now-visibility_tick_>=100) {
            visibility_tick_=visibility_now;
            NativeWeaponVisibility::Snapshot snapshot{};
            try {snapshot=NativeWeaponVisibility::capture(base,read,hip_id_,visibility_now);} catch(...) {snapshot.tick=visibility_now;}
            std::lock_guard<std::mutex> lock(m_);
            snapshot.holster_enqueued=holster_enqueued_;snapshot.holster_dropped=holster_dropped_;
            snapshot.holster_serviced=holster_serviced_;snapshot.holster_request_returned=holster_returned_;snapshot.holster_failed=holster_failed_;
            visibility_=snapshot;
        }
    }
private:
    inline static std::mutex m_;inline static std::vector<Request> queue_;static Copy published_; // defined after the class: clang-cl needs Copy's member initializers complete
    inline static NativeWeaponVisibility::Snapshot visibility_{};
    inline static std::uint64_t holster_enqueued_{},holster_dropped_{},visibility_tick_{};
    inline static std::atomic<std::uint64_t> holster_serviced_{},holster_returned_{},holster_failed_{};
    inline static std::uintptr_t copy_{};inline static std::uint32_t copy_id_{};inline static std::uint64_t copy_since_{};inline static bool shown_{};
    inline static std::string copy_model_{};   // v145835: the model match_player_model gave the thrown copy ("" = the def's own)
    inline static SwordFlight flight_{};inline static LARGE_INTEGER flight_qpc_{};
    // A thrown sword striking a guard is a sword hit: the engine's TakeDamage with the player's own sword decl (NativeMelee),
    // once per guard per throw. Its path this frame and its blade (+-0.6 m around the prop's origin, which is not known to be
    // the hilt) are swept against a body capsule at the guard's drawn model origin (feet to head, 0.28 m): a living guard has
    // no ragdoll bodies to test (sim v418: its handle list is garbage until he dies or is knocked out).
    inline static std::optional<NativeMelee::Sword> sword_{};inline static std::vector<std::uintptr_t> struck_{};
    inline static std::string trace_{}; // diagnostics: the last throw's launch and what it met
    static std::string text(Vec3 v) {char b[64];std::snprintf(b,sizeof(b),"(%.2f %.2f %.2f)",v.x,v.y,v.z);return b;}
    static void launch(const Request& r) {
        flight_={};flight_.pos={r.pos[0],r.pos[1],r.pos[2]};flight_.vel={r.vel[0],r.vel[1],r.vel[2]};
        for(unsigned i=0;i<3;++i) flight_.axis[i]={r.axis[i*3],r.axis[i*3+1],r.axis[i*3+2]};
        const auto side=cross(flight_.vel,Vec3{0,0,1});const double speed=length(flight_.vel);
        if(speed>4 && length(side)>1e-3) {flight_.spin_axis=side*(1/length(side));flight_.spin=-std::min(speed*1.6,16.);} // tumbles end over end
        trace_="launch "+text(flight_.pos)+" v"+text(flight_.vel);
        copy_since_=GetTickCount64();flight_.flying=true;QueryPerformanceCounter(&flight_qpc_);struck_.clear();thrown_peak=static_cast<float>(speed);
    }
    template<class Read> static void fly(std::uintptr_t base,Read& read) {
        static const bool trace_ok=NativeWorldTrace::verify(base,read),melee_ok=NativeMelee::verify(base,read);
        LARGE_INTEGER qpc{},freq{};QueryPerformanceCounter(&qpc);QueryPerformanceFrequency(&freq);
        const double dt=std::min(static_cast<double>(qpc.QuadPart-flight_qpc_.QuadPart)/static_cast<double>(freq.QuadPart),.05);
        if(dt<.001) return;
        flight_qpc_=qpc;
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
        const auto world=game?rig::value<std::uintptr_t>(read,*game+NativeWorldTrace::world_offset):std::nullopt;
        if(!trace_ok || !world || !*world || !alive(base,read)) return;
        const auto from=flight_.pos;
        flight_.step(dt,[&](Vec3 a,Vec3 b) {
            auto hit=NativeWorldTrace::sphere_cast(base,read,reinterpret_cast<NativeWorldTrace::Cast>(base+NativeWorldTrace::cast_rva),
                reinterpret_cast<NativeWorldTrace::Construct>(base+NativeWorldTrace::sphere_ctor_rva),*world,a,b,SwordFlight::radius);
            if(hit && trace_.size()<600) trace_+=" hit "+text(hit->centre)+" n"+text(hit->normal)+(hit->initial_overlap?" overlap":"")+
                " e"+std::to_string(hit->entity?(rig::value<std::uintptr_t>(read,hit->entity).value_or(base)-base):0);
            if(hit && hit->entity && rig::typed(read,base,hit->entity,NativeMelee::npc_vtable_rva)) hit->static_support=false;
            return hit;
        });
        ++flight_frames;
        const double speed=length(flight_.pos-from)/dt;
        if(speed>=3 && melee_ok && sword_) {int fault{};
            if(strike(base,read,*game,from,flight_.pos,flight_.axis[0],.6,*sword_,struck_,fault)) {++thrown_hits;flight_.vel=flight_.vel*-.15;flight_.spin*=.3;} // the blade stops in the body and drops
            if(fault==2) sword_.reset();}
        if(!SwordFlight::finite(flight_)) {flight_.flying=false;return;} // never hand the engine a non-finite transform: stay at the last one
        alignas(16) std::array<float,3> origin{float(flight_.pos.x),float(flight_.pos.y),float(flight_.pos.z)};
        alignas(16) std::array<float,9> axis{};
        for(unsigned i=0;i<3;++i) {axis[i*3]=float(flight_.axis[i].x);axis[i*3+1]=float(flight_.axis[i].y);axis[i*3+2]=float(flight_.axis[i].z);}
        reinterpret_cast<void (__fastcall*)(std::uintptr_t,const float*,const float*,int)>(base+0x87d1e0)(copy_,origin.data(),axis.data(),0);
    }
    // The first damageable guard whose body capsule (drawn model origin = feet, 0.1-1.75 m, r 0.34) the path from->p or the
    // segment p +- axis*half touches gets the hit; 0 if none. One hit per guard per throw (struck).
    template<class Read> static std::uintptr_t strike(std::uintptr_t base,Read& read,std::uintptr_t game,Vec3 from,Vec3 p,Vec3 axis,double half,
            const NativeMelee::Sword& s,std::vector<std::uintptr_t>& struck,int& fault) {
        std::array<std::uintptr_t,0x3fff> registry{};if(!read(game+0x3130b0,registry.data(),sizeof(registry))) return 0;
        for(unsigned i=1;i<registry.size();++i) {
            const auto npc=registry[i];
            if(!rig::pointer(npc) || !rig::typed(read,base,npc,NativeMelee::npc_vtable_rva) || std::find(struck.begin(),struck.end(),npc)!=struck.end()) continue;
            const auto model=rig::value<std::uintptr_t>(read,npc+0xf0);
            const auto at=model && rig::pointer(*model)?rig::value<std::array<float,3>>(read,*model+0x1860):std::nullopt;
            if(!at) continue;
            const Vec3 feet{(*at)[0],(*at)[1],(*at)[2]};
            if(std::hypot(feet.x-p.x,feet.y-p.y)>3 || !NativeMelee::damageable(base,read,npc)) continue;
            Vec3 q{};bool touched=false;
            for(const auto& [a,b]:{std::pair{from,p},std::pair{p-axis*half,p+axis*half}}) // the path, then the blade
                for(unsigned k=0;k<=8 && !touched;++k) {
                    const auto c=a+(b-a)*(k/8.);const Vec3 spine{feet.x,feet.y,std::clamp(c.z,feet.z+.1,feet.z+1.75)};
                    if(length(c-spine)<=.34) {touched=true;q=c;}
                }
            if(!touched) continue;
            const auto d=p-from;const auto dir=d*(1/std::max(length(d),1e-6));const auto f=[](double v){return static_cast<float>(v);};
            const MeleeHitRequest hit{npc,{f(q.x),f(q.y),f(q.z)},{f(-dir.x),f(-dir.y),f(-dir.z)},{f(dir.x),f(dir.y),f(dir.z)},GetTickCount64()};
            fault=NativeMelee::apply(base,read,s,hit);struck.push_back(npc);
            return fault==0?npc:0;
        }
        return 0;
    }
    // A prop the hands threw (NativeGrab::take_thrown). A native throwable (arkCpntRigidBodyThrowable 0x1b64b68: bottles, cups)
    // gets the game's own thrown state 4c94e0(component): thrower = player, +0x438 |= 0x48, so its contact damage
    // (phys_damage above m_velocityDamageThreshold 2 m/s, instead of 15 m/s for a drop) and AI reactions are the game's.
    // Other dynamic props have no thrown damage at all: the mod sweeps them for 2.5 s against the guards and applies the
    // game's phys_damage (NPC_HITREACT_BIG) with an amount from the speed.
    struct PropFlight {std::uintptr_t entity{};std::uint32_t id{};Vec3 last{};LARGE_INTEGER qpc{};std::uint64_t until{};std::vector<std::uintptr_t> struck;};
    static PropFlight prop_; // defined after the class: clang-cl needs PropFlight's member initializers complete
    template<class Read> static void thrown_prop(std::uintptr_t base,Read& read,const NativeGrab::Thrown& t) {
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
        if(!game || !t.entity_id || (t.entity_id>>16)>=0x3fff || rig::value<std::uintptr_t>(read,*game+0x3130b0+(t.entity_id>>16)*8)!=t.entity ||
           rig::value<std::uint32_t>(read,t.entity+0xa8)!=t.entity_id || GetTickCount64()-t.tick>500) return;
        if(rig::typed(read,base,t.component,0x1b64b68) && rig::value<std::uintptr_t>(read,t.component+0x10)==t.entity) {
            static const bool pinned=[&]{std::array<unsigned char,16> got{};const std::array<unsigned char,16> want{0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83,0xec,0x20,0x48,0x8b,0xd9,0x48,0x8b,0x0d};
                return read(base+0x4c94e0,got.data(),got.size()) && got==want;}();
            if(pinned) {reinterpret_cast<void (__fastcall*)(std::uintptr_t)>(base+0x4c94e0)(t.component);++props_marked;}
            return;
        }
        prop_={t.entity,t.entity_id,{},{},GetTickCount64()+2500,{}};
        if(const auto body=native_rigid_body(read,base,t.entity)) prop_.last=body->pose.position;else prop_.until=0;
        QueryPerformanceCounter(&prop_.qpc);
    }
    template<class Read> static void fly_prop(std::uintptr_t base,Read& read) {
        const auto body=native_rigid_body(read,base,prop_.entity);
        if(!body || body->entity_id!=prop_.id) {prop_.until=0;return;}
        LARGE_INTEGER qpc{},freq{};QueryPerformanceCounter(&qpc);QueryPerformanceFrequency(&freq);
        const double dt=static_cast<double>(qpc.QuadPart-prop_.qpc.QuadPart)/static_cast<double>(freq.QuadPart);if(dt<.002) return;
        const auto from=prop_.last,p=body->pose.position;prop_.last=p;prop_.qpc=qpc;
        const double speed=length(p-from)/dt;
        int fault{};const Vec3 half=body->bounds?(body->bounds->maximum-body->bounds->minimum)*.5:Vec3{};
        if(thrown_stun(base,read,from,p,{0,0,1},std::min(length(half),.5),speed,prop_.entity,prop_.id,prop_.struck,fault)) ++prop_hits;
        if(fault==2) prop_.until=0;
    }
public:
    // A thrown thing that is no native throwable (a prop, a gun, a gadget) striking a guard: the game's phys_damage (NPC_HITREACT_BIG,
    // the stagger a bottle gives), at 3 m/s or more, once per guard per throw. v783 (user, headset v791: "any weapon but the sword, thrown
    // or swung into a guard, stuns him for a moment, as a bottle does"). true = a guard was struck.
    template<class Read> static bool thrown_stun(std::uintptr_t base,Read& read,Vec3 from,Vec3 p,Vec3 axis,double half,double speed,
            std::uintptr_t inflictor,std::uint32_t inflictor_id,std::vector<std::uintptr_t>& struck,int& fault) {
        if(speed<3) return false; // every held gun runs this each service: a slow hand costs nothing
        static const bool melee_ok=NativeMelee::verify(base,read);if(!melee_ok) return false;
        const auto decl=phys_damage(base,read);const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
        const auto player=game?rig::value<std::uintptr_t>(read,*game+0x3130b0):std::nullopt;if(!decl || !player) return false;
        NativeMelee::Sword s{*player,inflictor,0,decl,rig::value<std::uint32_t>(read,*player+0xa8).value_or(0),inflictor_id,
            static_cast<float>(std::clamp(speed*.6,2.,8.))}; // ponytail: 2-8 hp by speed (a guard has 30-40); tune in headset
        return strike(base,read,*game,from,p,axis,half,s,struck,fault)!=0;
    }
private:
    // Entity events (ARK_MSG_*): payload = 8112c0(eventManager 810240() = game+0x1e8968, +0xc8e8, msg, size, target id), filled
    // by the caller, delivered by the game. START_RAGDOLL 0xb9 {u64 0, u64 0} is what DropCorpse/Far Reach post (829a10, 43fe94);
    // VELOCITY_IMPULSE 0x149 {v[3], w[3], u16 flags} the generic set-velocity event (docs/native-hold-object.md).
#ifdef D2VR_TESTING
    inline static void* (*post_hook)(unsigned msg,unsigned size,std::uint32_t target)=nullptr;   // tests: replaces the engine event manager
    inline static std::uint64_t (*clock_hook)()=nullptr;
#endif
    static std::uint64_t clock_ms() {
#ifdef D2VR_TESTING
        if(clock_hook) return clock_hook();
#endif
        return GetTickCount64();
    }
    template<class Read> static void* post(std::uintptr_t base,Read& read,unsigned msg,unsigned size,std::uint32_t target) {
#ifdef D2VR_TESTING
        if(post_hook) return post_hook(msg,size,target);
#endif
        static const bool pinned=[&]{std::array<unsigned char,14> a{},b{};
            const std::array<unsigned char,14> want_a{0x48,0x8b,0x05,0x49,0x50,0x19,0x03,0x48,0x05,0x68,0x89,0x1e,0x00,0xc3};
            const std::array<unsigned char,14> want_b{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x44,0x89,0x4c,0x24};
            return read(base+0x810240,a.data(),a.size()) && a==want_a && read(base+0x8112c0,b.data(),b.size()) && b==want_b;}();
        if(!pinned) return nullptr;
        const auto manager=reinterpret_cast<std::uintptr_t (__fastcall*)()>(base+0x810240)();
        return manager?reinterpret_cast<void* (__fastcall*)(std::uintptr_t,unsigned,unsigned,std::uint32_t)>(base+0x8112c0)(manager+0xc8e8,msg,size,target):nullptr;
    }
    template<class Read> static bool ragdoll(std::uintptr_t base,Read& read,std::uintptr_t npc,std::array<float,3> velocity) {
        if(post_budget.disabled()) {last_ragdoll=-3;return false;} // build/no-ragdoll-posts
        const auto id=rig::value<std::uint32_t>(read,npc+0xa8);
        if(!id || !rig::typed(read,base,npc,NativeMelee::npc_vtable_rva) || !living(read,npc)) {last_ragdoll=-1;return false;}
        auto* p=post(base,read,0xb9,0x10,*id);if(!p) {last_ragdoll=-2;return false;}
        std::memset(p,0,0x10);++ragdolls;last_ragdoll=1;
        if(velocity[0]!=0 || velocity[1]!=0 || velocity[2]!=0) if(auto* v=static_cast<unsigned char*>(post(base,read,0x149,0x1c,*id))) {
            std::memset(v,0,0x1c);std::memcpy(v,velocity.data(),12);last_ragdoll=2;}
        return true;
    }
    // The hand pulling at a living guard's upper body (capsule at his drawn model origin: 0.8-1.85 m up, 0.5 m; pos = where the
    // hand squeezed): the game's
    // shove reaction (DAMAGETYPE_SHOVED, no damage: he knows who did it) and START_RAGDOLL with the hand's pull (max 6 m/s).
    // Sim v424: the bodies go dynamic within 1 s, he is on the floor at 2 s and stands up by himself at 4-6 s.
    // Alive and conscious (+0xd1: 0x08 dead, 0x20 unconscious). Not NativeMelee::damageable: some guards carry no health
    // flag (+0xd7 = 0, sim v435) yet ragdoll and recover like any other.
    template<class Read> static bool living(Read& read,std::uintptr_t npc) {
        const auto state=rig::value<unsigned char>(read,npc+0xd1);return state && !(*state&0x28);
    }
    // The living guard whose upper body (0.8-1.85 m up, within `reach`) is at the hand, or 0.
    template<class Read> static std::uintptr_t guard_at(std::uintptr_t base,Read& read,Vec3 hand,double reach) {
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);if(!game) return 0;
        std::array<std::uintptr_t,0x3fff> registry{};if(!read(*game+0x3130b0,registry.data(),sizeof(registry))) return 0;
        std::uintptr_t best{};double best_d=reach,nearest_d=99,nearest_up=0;
        for(unsigned i=1;i<registry.size();++i) {
            const auto npc=registry[i];
            if(!rig::pointer(npc) || !rig::typed(read,base,npc,NativeMelee::npc_vtable_rva)) continue;
            const auto model=rig::value<std::uintptr_t>(read,npc+0xf0);
            const auto at=model && rig::pointer(*model)?rig::value<std::array<float,3>>(read,*model+0x1860):std::nullopt;
            if(!at) continue;
            const double up=hand.z-(*at)[2],d=std::hypot(hand.x-(*at)[0],hand.y-(*at)[1]);
            if(d<nearest_d && living(read,npc)) {nearest_d=d;nearest_up=up;}
            if(up<.8 || up>1.85 || d>=best_d || !living(read,npc)) continue;
            best=npc;best_d=d;
        }
        last_guard_d=static_cast<float>(nearest_d);last_guard_up=static_cast<float>(nearest_up);
        return best;
    }
    // The guard a squeeze took hold of (wake runs on every fresh squeeze): a yank in the same squeeze pulls him even after he
    // stepped back (his personal-space reaction moved him 2.5 m in a second, sim v433), while he is still within arm's length.
    inline static std::array<std::uintptr_t,2> grabbed_{};inline static std::array<std::uint64_t,2> grabbed_at_{};
    template<class Read> static bool yank(std::uintptr_t base,Read& read,const Request& r) {
        const Vec3 hand{r.pos[0],r.pos[1],r.pos[2]};const auto side=r.side&1u;
        std::uintptr_t best{};
        // G6 (Task 14): a hard pull out of a living hold names him: the hold's NPC ragdolls, wherever the hand now is.
        if(r.target && rig::pointer(r.target) && rig::typed(read,base,r.target,NativeMelee::npc_vtable_rva) && living(read,r.target)) best=r.target;
        else if(grabbed_[side] && GetTickCount64()-grabbed_at_[side]<=2000 && living(read,grabbed_[side])) {
            const auto model=rig::value<std::uintptr_t>(read,grabbed_[side]+0xf0);
            const auto at=model && rig::pointer(*model)?rig::value<std::array<float,3>>(read,*model+0x1860):std::nullopt;
            if(at && std::hypot(hand.x-(*at)[0],hand.y-(*at)[1])<1.6) best=grabbed_[side];
        }
        if(!best) best=guard_at(base,read,hand,.5);
        grabbed_[side]=0;
        if(!best) return true; // nobody there: the hand just moved fast
        if(guard_probe_fire(base,read,best,hand,r)) return true; // dev knob build/guard-probe: one lever experiment instead of the pull
        Vec3 pull{r.vel[0],r.vel[1],r.vel[2]};if(length(pull)>6) pull=pull*(6/length(pull));
        Request s=r;s.op=Op::shove;s.target=best;s.decl="components/base/damage/shove_damage.damage";
        s.vel={float(-pull.x/std::max(length(pull),1e-6)),float(-pull.y/std::max(length(pull),1e-6)),0}; // hit from the side he is pulled to
        shove(base,read,s);
        const bool ok=ragdoll(base,read,best,{float(pull.x),float(pull.y),float(pull.z)});
        if(ok) {++yanks;NativeGrab::yanked(r.side,best,GetTickCount64()+1500);} // the squeezing hand keeps hold of him
        return ok;
    }
    // G6 (Task 14): a living hold starts with today's shove (shove_damage, no damage): the stagger and, as measured, the alert. Never START_RAGDOLL
    // and never a velocity: his bodies are keyframed. r.target is the held NPC, r.vel the direction he is shoved from (the hand's side).
    template<class Read> static bool living_start(std::uintptr_t base,Read& read,const Request& r) {
        if(!r.target || !rig::pointer(r.target) || !rig::typed(read,base,r.target,NativeMelee::npc_vtable_rva) || !living(read,r.target)) return false;
        Request s=r;s.op=Op::shove;s.decl="components/base/damage/shove_damage.damage";s.amount=0;
        const bool ok=shove(base,read,s);if(ok) ++living_shoves;return ok;
    }
    // A pull step (r.pos: his new feet position, at most 5 cm per 100 ms and horizontal, LivingHold) through the existing teleport; only with
    // living_pull_enabled (the Task 13 verdict), never on a dead or recycled NPC. The orientation is kept as read (the probe's yaw-pop check).
    template<class Read> static bool living_pull(std::uintptr_t base,Read& read,const Request& r) {
        if constexpr(!living_pull_enabled) return false; // the Task 13 verdict: the branch is compiled out (C4127 under /WX otherwise)
        if(!r.target || !rig::pointer(r.target) || !rig::typed(read,base,r.target,NativeMelee::npc_vtable_rva) || !living(read,r.target)) return false;
        const auto axis=rig::value<std::array<float,9>>(read,r.target+0x30c);
        if(!axis) return false;
        teleport<Read>(base,r.target,r.pos,*axis);return true;
    }
public:
    inline static std::atomic<unsigned> living_shoves{};
private:
    // Task 14 dev probe (build/guard-probe, off by default, read once at start by arm_guard_probe): the next full-fist squeeze at a living guard runs ONE
    // lever experiment instead of the pull (shove alone, a named damage decl, or horizontal teleport steps toward the hand; never START_RAGDOLL or a
    // velocity), samples him every 50 ms for 6 s into artifacts/guard-probe.csv, and deletes the knob file. The engine calls are the existing ones.
    // The teleport keeps no orientation (identity axis): the experiment measures displacement and what the AI does, not facing.
    inline static GuardProbePlan guard_probe_plan_{};inline static std::filesystem::path guard_probe_knob_,guard_probe_csv_;inline static GuardProbeRun guard_probe_run_{};
public:
    inline static std::atomic<unsigned> guard_probes{};
    static void arm_guard_probe(const std::filesystem::path& knob,const std::filesystem::path& csv) {
        guard_probe_plan_={};guard_probe_run_=GuardProbeRun{};guard_probe_knob_=knob;guard_probe_csv_=csv;
        std::error_code ec;if(csv.empty() || !std::filesystem::exists(knob,ec)) return; // v1046: diagnostics off = empty csv: never armed (it would skip the pull and eat its knob)
        std::ifstream in(knob);std::string text((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());
        if(const auto plan=parse_guard_probe(text)) guard_probe_plan_=*plan;
    }
    static bool guard_probe_armed() {return guard_probe_plan_.experiment!=GuardExperiment::none;}
private:
    static bool guard_probe_ask_unaware(std::uintptr_t base,std::uintptr_t npc,bool& answer) {
        __try {answer=reinterpret_cast<bool (__fastcall*)(std::uintptr_t)>(base+NativeMelee::unaware_rva)(npc);return true;} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
    template<class Read> static GuardSample guard_probe_sample(std::uintptr_t base,Read& read,std::uintptr_t npc) {
        return sample_guard(read,base,npc,clock_ms(),[&](std::uintptr_t n)->std::optional<bool> {
            std::array<unsigned char,32> got{};
            if(!read(base+NativeMelee::unaware_rva,got.data(),got.size()) || got!=NativeMelee::unaware_code) return std::nullopt; // the engine function is not the pinned one
            bool answer{};if(!guard_probe_ask_unaware(base,n,answer)) return std::nullopt; // a fault inside the engine test is "did not run", never "alerted"
            return answer;});
    }
    template<class Read> static bool guard_probe_fire(std::uintptr_t base,Read& read,std::uintptr_t npc,Vec3 hand,const Request& r) {
        if(!guard_probe_armed() || guard_probe_run_.active) return false;
        const auto plan=guard_probe_plan_;
        auto& run=guard_probe_run_;GuardProbeRun next;
        next.out.open(guard_probe_csv_,std::ios::trunc);if(!next.out) return true; // the plan and the knob stay (nothing was consumed), and the pull is skipped rather than falling back to the ragdoll
        guard_probe_plan_={};++guard_probes;
        std::error_code ec;std::filesystem::remove(guard_probe_knob_,ec); // one experiment per run
        run=std::move(next);
        run.id=rig::value<std::uint32_t>(read,npc+0xa8).value_or(0);
        run.out<<guard_sample_csv_header()<<'\n'<<guard_sample_csv_row(guard_probe_sample(base,read,npc))<<'\n'; // the state before anything happens
        const auto now=clock_ms();run.active=true;run.npc=npc;run.hand=hand;run.until=now+6000;run.next_sample=now+50;
        if(plan.experiment==GuardExperiment::teleport_step) {run.steps_left=plan.steps;run.step_m=plan.step_m;run.next_step=now+100;return true;}
        Vec3 pull{r.vel[0],r.vel[1],r.vel[2]};if(length(pull)>6) pull=pull*(6/length(pull));
        const double l=std::max(length(pull),1e-6);
        Request s=r;s.op=Op::shove;s.target=npc;s.amount=0;
        const std::string decl=plan.experiment==GuardExperiment::shove_decl?"components/base/damage/"+plan.decl+".damage":"components/base/damage/shove_damage.damage";
        s.decl=decl.c_str();s.vel={float(-pull.x/l),float(-pull.y/l),0}; // as the pull does: hit from the side he is pulled to
        const bool applied=shove(base,read,s);                              // the probe posts no START_RAGDOLL and no velocity itself; the shove's own reaction is what is measured
        std::ofstream note(guard_probe_csv_.parent_path()/"guard-probe-result.txt",std::ios::trunc);
        note<<"experiment="<<(plan.experiment==GuardExperiment::shove_decl?"shove_decl":"shove")<<" decl="<<decl<<" applied="<<(applied?1:0)<<" last_shove="<<last_shove.load()<<'\n';
        return true;
    }
    template<class Read> static void service_guard_probe(std::uintptr_t base,Read& read) {
        auto& run=guard_probe_run_;if(!run.active) return;
        const auto now=clock_ms();
        if(run.steps_left && now>=run.next_step) {
            const auto at=rig::value<std::array<float,3>>(read,run.npc+0x300);
            const auto id_now=rig::value<std::uint32_t>(read,run.npc+0xa8);
            if(!id_now || *id_now!=run.id || !rig::typed(read,base,run.npc,NativeMelee::npc_vtable_rva)) run.steps_left=1; // the guard is gone or the slot was reused: stop stepping
            else if(at && living(read,run.npc)) {
                const double dx=run.hand.x-(*at)[0],dy=run.hand.y-(*at)[1],d=std::hypot(dx,dy);
                if(d>1e-3 && std::isfinite(d)) {
                    const double m=std::min(run.step_m,d);
                    teleport<Read>(base,run.npc,{static_cast<float>((*at)[0]+dx/d*m),static_cast<float>((*at)[1]+dy/d*m),(*at)[2]},{1,0,0,0,1,0,0,0,1});
                }
            }
            --run.steps_left;run.next_step=now+100;
        }
        if(now>=run.next_sample) {run.out<<guard_sample_csv_row(guard_probe_sample(base,read,run.npc))<<'\n';run.next_sample+=50;}
        if(now>=run.until) {run.out.flush();run.out.close();run.active=false;}
    }
    // A free hand squeezing at a body (dead or unconscious) whose ragdoll is not live: corpses settle into a static or
    // un-instanced ragdoll some minutes after a load (sim v419), so a limb could not be dragged. The game's DropCorpse wakes a
    // body with START_RAGDOLL (832980): the same here, then the squeezing hand takes the nearest limb (NativeGrab::yanked).
    // A full-fist squeeze (grip + trigger) of a free hand (input thread) at a body drags it by its nearest limb, woken if its
    // ragdoll settled; the grip alone is the game's Use (carry, talk, doors) in dxgi_probe (user, headset 2026-10-14: "full
    // hand = grab, grip = what the game proposes").
public:
    inline static std::atomic<std::uint64_t> carries{};
private:
    template<class Read> static bool wake(std::uintptr_t base,Read& read,const Request& r) {
        const Vec3 hand{r.pos[0],r.pos[1],r.pos[2]};
        grabbed_[r.side&1u]=guard_at(base,read,hand,.5);grabbed_at_[r.side&1u]=GetTickCount64(); // a living guard taken by this squeeze
        ++squeezes;if(grabbed_[r.side&1u]) ++guard_grabs;
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);if(!game) return false;
        std::array<std::uintptr_t,0x3fff> registry{};if(!read(*game+0x3130b0,registry.data(),sizeof(registry))) return false;
        std::uintptr_t best{};double best_d=1.3;
        for(unsigned i=1;i<registry.size();++i) {
            const auto npc=registry[i];
            if(!rig::pointer(npc) || !rig::typed(read,base,npc,NativeMelee::npc_vtable_rva)) continue;
            const auto state=rig::value<unsigned char>(read,npc+0xd1);if(!state || !(*state&0x28)) continue; // dead or unconscious
            const auto model=rig::value<std::uintptr_t>(read,npc+0xf0);
            const auto at=model && rig::pointer(*model)?rig::value<std::array<float,3>>(read,*model+0x1860):std::nullopt;
            if(!at) continue;
            const double up=hand.z-(*at)[2],d=std::hypot(hand.x-(*at)[0],hand.y-(*at)[1]);
            if(up<-.4 || up>1.2 || d>=best_d) continue;
            best=npc;best_d=d;
        }
        // Chest or limb: the nearest live body part, else the distance to the body's origin (it follows the pelvis). The hand
        // must be AT the body (0.45 m of a part, 1 m of the pelvis): a squeeze at a door beside a corpse is not a grab.
        double limb=1e9,torso=1e9;bool live=false,at_body=false;
        if(best) {
            for(int bone=0;bone<17;++bone) if(const auto b=native_ragdoll_body(read,base,best,bone)) {
                live=true;const double d=length(b->pose.position-hand);auto& slot=ragdoll_grab_bone(bone)?limb:torso;slot=std::min(slot,d);}
            if(live) at_body=std::min(limb,torso)<=.45;
            else {const auto model=rig::value<std::uintptr_t>(read,best+0xf0);
                const auto at=model && rig::pointer(*model)?rig::value<std::array<float,3>>(read,*model+0x1860):std::nullopt;
                torso=at?length(Vec3{(*at)[0],(*at)[1],(*at)[2]}-hand):1e9;at_body=torso<=1.;}
        }
        if(!at_body) return true;
        if(live) return true; // a live limb: the hand's own grab takes it
        const auto id=rig::value<std::uint32_t>(read,best+0xa8);if(!id) return false;
        const auto now=clock_ms();
        if(wake_diag) wake_diag->note_wake_attempt();
        static const EntityLockout none;
        switch(post_budget.request(*id,false,seconds_from_ms(now),wake_lockout?*wake_lockout:none)) {
        case PostDecision::allow: {
            auto* p=post(base,read,0xb9,0x10,*id);if(!p) return false;
            std::memset(p,0,0x10);++wakes;if(wake_diag) wake_diag->note_post(true);
            remember_wake(best,*id,r.side,now);NativeGrab::yanked(r.side,best,now+1500);
            return true;
        }
        case PostDecision::refused: refuse_wake(r.side);return true;
        default: if(wake_diag) wake_diag->note_post(false);return true;   // waiting for the retry, ceiling, locked, disabled: no post
        }
    }
    // The settled corpse a wake posted for, until its primary body reads dynamic (or it is refused).
    inline static std::array<WakeEntry,4> wake_pending_{};
    inline static std::array<std::atomic<bool>,2> wake_refused_{};
    static void refuse_wake(unsigned side) {if(wake_diag) wake_diag->note_wake_refused();wake_refused_[side&1u]=true;}
    static void remember_wake(std::uintptr_t entity,std::uint32_t id,unsigned side,std::uint64_t now) {
        WakeEntry* slot=nullptr;
        for(auto& e:wake_pending_) if(e.used && e.id==id) slot=&e;
        for(auto& e:wake_pending_) if(!slot && !e.used) slot=&e;
        if(!slot) {slot=&wake_pending_[0];for(auto& e:wake_pending_) if(e.at_ms<slot->at_ms) slot=&e;}
        *slot=WakeEntry{true,false,entity,id,side&1u,now};
    }
public:
    // Game thread, beside hold_down. A remembered corpse whose primary body still does not read dynamic one second after its post gets the one retry;
    // one more second without it and the budget refuses: the side is flagged for the refusal haptic and the entry is dropped. A corpse that wakes,
    // changes state or leaves the registry is forgotten (and the budget's entry with it).
    template<class Read> static void service_wake_retries(std::uintptr_t base,Read& read,std::uint64_t now_ms) {
        static const EntityLockout none;
        for(auto& e:wake_pending_) {
            if(!e.used) continue;
            const auto id=rig::value<std::uint32_t>(read,e.entity+0xa8);const auto state=rig::value<unsigned char>(read,e.entity+0xd1);
            // The entity must still be the one the first post targeted: same registry slot and id (alive_entity), still dead/unconscious, and the primary body
            // still not dynamic. Anything else (level load, recycled slot or id) drops the entry without a post.
            if(!alive_entity(base,read,e.entity,e.id) || !id || *id!=e.id || !state || !(*state&0x28) || native_ragdoll_body(read,base,e.entity,0)) {post_budget.forget(e.id);e.used=false;continue;}
            if(now_ms<e.at_ms || now_ms-e.at_ms<1000) continue;
            switch(post_budget.request(e.id,false,seconds_from_ms(now_ms),wake_lockout?*wake_lockout:none)) {
            case PostDecision::allow: { // the one retry
                auto* p=post(base,read,0xb9,0x10,e.id);if(!p) {e.used=false;break;}
                std::memset(p,0,0x10);++wakes;if(wake_diag) wake_diag->note_post(true);
                e.retried=true;e.at_ms=now_ms;break;
            }
            case PostDecision::refused: refuse_wake(e.side);e.used=false;break;
            default: if(wake_diag) wake_diag->note_post(false);break;   // ceiling or lockout: try again next service
            }
        }
    }
private:
public:
    static bool block_keeps_gun() noexcept {return NativeBlockEligibility::process_owner().enabled();}
private:
    // A living guard held by a limb stays in his ragdoll while held, up to 3 s (then he breaks free and gets up): his
    // conscious ragdoll recovers after 0.5-2 s by itself (sim v432), faster than a hand can drag him.
    inline static std::array<std::uintptr_t,2> held_guard_{};inline static std::array<std::uint64_t,2> held_since_{},held_post_{};
    template<class Read> static void hold_down(std::uintptr_t base,Read& read) {
        if(post_budget.disabled()) return; // build/no-ragdoll-posts
        auto* grab=NativeGrab::instance();if(!grab) return;
        const auto now=GetTickCount64();
        for(unsigned side=0;side<2;++side) {
            const auto e=grab->held_ragdoll(side);
            if(e!=held_guard_[side]) {held_guard_[side]=e;held_since_[side]=now;held_post_[side]=0;}
            if(!e || now-held_since_[side]>3000 || now-held_post_[side]<400) continue;
            const auto state=rig::value<unsigned char>(read,e+0xd1);if(!state || (*state&0x28)) continue; // corpses stay down anyway
            const auto id=rig::value<std::uint32_t>(read,e+0xa8);if(!id) continue;
            if(auto* p=post(base,read,0xb9,0x10,*id)) {std::memset(p,0,0x10);held_post_[side]=now;++holds_down;}
        }
    }
    template<class Read> static std::uintptr_t damage_decl(std::uintptr_t base,Read& read,const char* name) {
        if(!name || rig::value<std::uintptr_t>(read,base+0x3990b60)!=base+0x1c6f1e8) return 0;
        return reinterpret_cast<std::uintptr_t>(reinterpret_cast<void* (__fastcall*)(std::uintptr_t,const char*,bool,bool)>(base+0x1e030)(base+0x3990b60,name,false,false));
    }
    template<class Read> static bool shove(std::uintptr_t base,Read& read,const Request& r) {
        static const bool melee_ok=NativeMelee::verify(base,read);
        const auto decl=damage_decl(base,read,r.decl);const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
        const auto player=game?rig::value<std::uintptr_t>(read,*game+0x3130b0):std::nullopt;
        const auto pid=player?rig::value<std::uint32_t>(read,*player+0xa8):std::nullopt;
        if(!melee_ok || !decl || !pid) {last_shove=-1;return false;}
        const NativeMelee::Sword s{*player,*player,0,decl,*pid,*pid,r.amount};
        const auto& d=r.vel;
        const MeleeHitRequest hit{r.target,r.pos,{-d[0],-d[1],-d[2]},d,GetTickCount64()};
        last_shove=NativeMelee::apply(base,read,s,hit);return last_shove==0;
    }
    template<class Read> static std::uintptr_t phys_damage(std::uintptr_t base,Read& read) {
        static const std::uintptr_t decl=[&]()->std::uintptr_t { // FindDecl on the "damage" decl type (arkDeclDamage, registered at 138c810)
            if(rig::value<std::uintptr_t>(read,base+0x3990b60)!=base+0x1c6f1e8) return 0;
            return reinterpret_cast<std::uintptr_t>(reinterpret_cast<void* (__fastcall*)(std::uintptr_t,const char*,bool,bool)>(base+0x1e030)(
                base+0x3990b60,"components/base/damage/phys_damage.damage",false,false));
        }();
        return decl;
    }
    template<class Read> static std::uintptr_t player(std::uintptr_t base,Read& read) {
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);if(!game || !rig::typed(read,base,*game,0x1c940a8)) return 0;
        const auto p=rig::value<std::uintptr_t>(read,*game+0x3130b0);return p && rig::typed(read,base,*p,0x1c5e428)?*p:0;
    }
    template<class Read> static std::uintptr_t player_fsm(std::uintptr_t base,Read& read) {
        const auto p=player(base,read);const auto entries=p?rig::list(read,p+0x268,4096):std::nullopt;if(!entries) return 0;
        for(unsigned i=0;i<entries->packed_count;++i) {
            const auto c=rig::value<std::uintptr_t>(read,entries->data+i*8);
            if(c && rig::typed(read,base,*c,0x1c73d58) && rig::value<std::uintptr_t>(read,*c+0x10)==p && rig::started(read,*c)) return *c;
        }
        return 0;
    }
    template<class Read> static bool equip(std::uintptr_t base,Read& read,int code,int state=53) {
        const auto fsm=player_fsm(base,read);if(!fsm) return false;
        alignas(16) std::array<unsigned char,0x30> params{};
        reinterpret_cast<void (__fastcall*)(void*,void*,int,int)>(base+0x835590)(params.data(),nullptr,code,0x5b);
        if(state==53 && (code&0x0c)) {std::uint32_t id{};std::memcpy(&id,params.data(),4);NativeManualEquipRuntime::authorize_right_draw(id);} // v692: only these right draws pass
        reinterpret_cast<void (__fastcall*)(std::uintptr_t,int,void*)>(base+0x8024d0)(fsm,state,params.data()); // its al is no success flag (sim v406)
        return true;
    }
    static void submit_holster(void* context,std::uintptr_t machine,const NativeManualEquip::Params* params) {
        const auto base=reinterpret_cast<std::uintptr_t>(context);
        reinterpret_cast<void (__fastcall*)(std::uintptr_t,int,const void*)>(base+0x8024d0)(machine,64,params);
    }
    template<class Read> static bool equip_holster(std::uintptr_t base,Read& read,const Request& request) {
        const auto machine=player_fsm(base,read);if(!machine)return false;
        NativeManualEquip::Params params{};
        reinterpret_cast<void (__fastcall*)(void*,void*,int,int)>(base+0x835590)(params.bytes.data(),nullptr,0,0x5b);
        return NativeManualEquipRuntime::process_owner().execute_holster(request.manual_generation,request.manual_owner,
            request.manual_xr_epoch,machine,params,&submit_holster,reinterpret_cast<void*>(base));
    }
    template<class Read> static bool spawn(std::uintptr_t base,Read& read,const Request& r) {
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);const auto owner=player(base,read);if(!game || !owner) return false;
        void* decl=reinterpret_cast<void* (__fastcall*)(std::uintptr_t,const char*,bool,bool)>(base+0x1e030)(base+0x2434170,sword_copy_decl,false,false);
        if(!decl) return false;
        const auto entity=reinterpret_cast<std::uintptr_t (__fastcall*)(std::uintptr_t,void*,const float*,const float*,std::uintptr_t,bool,const float*,const float*,const float*)>(
            base+0x8ae9b0)(*game,decl,r.pos.data(),r.axis.data(),owner,false,nullptr,r.vel.data(),r.spin.data());
        if(!entity) return false;
        copy_=entity;copy_id_=rig::value<std::uint32_t>(read,entity+0xa8).value_or(0);copy_since_=GetTickCount64();++spawned;shown_=true;copy_model_.clear();
        // v145733 (user, DOTO headset: "I cannot drop or throw the sword"): DOTO's blade copy def is declared hidden; show it as it lands.
        if constexpr(game_traits::sword_copy_spawns_hidden) visible(base,read,entity,true);
        return true;
    }
    template<class Read> static bool alive(std::uintptr_t base,Read& read) {
        if(!copy_ || !copy_id_ || (copy_id_>>16)>=0x3fff) return false;
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
        return game && rig::value<std::uintptr_t>(read,*game+0x3130b0+(copy_id_>>16)*8)==copy_ && rig::value<std::uint32_t>(read,copy_+0xa8)==copy_id_;
    }
    // The copy goes out of sight (picked up, called back): hidden, kept for the next drop.
    template<class Read> static void stash(std::uintptr_t base,Read& read) {
        if(alive(base,read) && shown_) {visible(base,read,copy_,false);++removed;}
        shown_=false;flight_.flying=false;
    }
    // idEntity Hide (vtable +0x80, 8784b0) / Show (+0x88, 87c590), only when the entity uses the base functions directly or
    // through a one-jump thunk (idDynamicEntity: 882060 jmp 8784b0, 8820e0 jmp 87c590; the exact-address test skipped them,
    // so the picked-up sword stayed in the world, headset v436).
    template<class Read> static bool visible(std::uintptr_t base,Read& read,std::uintptr_t e,bool on) {
        const std::uintptr_t want=base+(on?0x87c590:0x8784b0);
        const auto vt=rig::value<std::uintptr_t>(read,e);const auto fn=vt?rig::value<std::uintptr_t>(read,*vt+(on?0x88:0x80)):std::nullopt;
        if(!fn) return false;
        bool ok=*fn==want;
        if(!ok) {std::array<unsigned char,5> jmp{};
            if(read(*fn,jmp.data(),jmp.size()) && jmp[0]==0xe9) {std::int32_t rel{};std::memcpy(&rel,jmp.data()+1,4);ok=*fn+5+rel==want;}}
        if(ok) reinterpret_cast<void (__fastcall*)(std::uintptr_t)>(want)(e);
        else ++visibility_skips;
        return ok;
    }
    // v145835 (Fable 5.2, both vtables read 2026-11-28): idEntity SetModel by name (vtable +0x68, game_traits::entity_set_model_by_name: the game's
    // own FindModel, then the model swap). Only through the base function itself (a class that overrides it is left alone). Game thread.
    inline static std::atomic<std::uint64_t> model_sets{},model_refused{};
    template<class Read> static bool set_model(std::uintptr_t base,Read& read,std::uintptr_t e,const char* name) {
        if(!e || !name || !*name) return false;
        const auto vt=rig::value<std::uintptr_t>(read,e);const auto fn=vt?rig::value<std::uintptr_t>(read,*vt+0x68):std::nullopt;
        if(!fn || *fn!=base+game_traits::entity_set_model_by_name) {++model_refused;return false;}
        reinterpret_cast<void (__fastcall*)(std::uintptr_t,const char*)>(*fn)(e,name);
        ++model_sets;return true;
    }
    // A blade copy shows the model of the player's own sword (DOTO: the copy def is always the Twin-bladed Knife; user: "the thrown sword shows a
    // void blade; it should be the steel blade of the current player sword"). applied: what this copy was given last ("" = its def's own).
    template<class Read> static void match_player_model(std::uintptr_t base,Read& read,std::uintptr_t copy,std::uintptr_t player_sword,std::string& applied) {
        if constexpr(!game_traits::sword_copy_takes_player_model) {(void)base;(void)read;(void)copy;(void)player_sword;(void)applied;return;}
        else {
            if(!copy || !player_sword || !sword_model_match.load(std::memory_order_relaxed)) return;
            // v145838 (user, DOTO headset v145837: "I have the beginning steel sword but the copy renders a late-game blade, like the void dagger";
            // Fable 5.2): the name at +0x48 is the parent's (.../ply_sword/ply_sword, no .def): no model was ever set, the copy kept knife_midnight's
            // Twin-bladed Knife. The decl's own name (+0x8) names the sword in the hand (ply_billie_assassinsword01 at the start).
            const auto m=held_copy::player_weapon_model(entity_decl_name(read,player_sword,0x8));
            if(m.empty() || m==applied) return;
            if(set_model(base,read,copy,m.c_str())) applied=m;
        }
    }
    template<class Read> static bool alive_entity(std::uintptr_t base,Read& read,std::uintptr_t e,std::uint32_t id) {
        if(!e || !id || (id>>16)>=0x3fff) return false;
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
        return game && rig::value<std::uintptr_t>(read,*game+0x3130b0+(id>>16)*8)==e && rig::value<std::uint32_t>(read,e+0xa8)==id;
    }
    // v1096 (user, headset v1094: "copied weapons should carry all original weapon features - upgrades, animations ... a correct display of
    // the ammo type"; live sim v1095 realcopy): a copy of the player's pistol or crossbow is a second instance of the player's own weapon
    // entity (its decl at weapon+0x2e8) with the player as owner. The game starts its components by itself within ~2 s: its weapon component
    // points at the player's attributes, bag, camera, inventory (+0x30..+0x70) as the native one does, it selects ammo (+0x98), keeps its own
    // magazine (+0xa0/+0xa4) and spawns its own loaded bolt (crossbow +0x160). It only lacks the upgrades (set below through vslot 0xd8).
    // Every other def (the sword copy, guard weapons, a kind the player has never equipped) is spawned by name as before.
    template<class Read> static std::uintptr_t real_weapon_decl(std::uintptr_t base,Read& read,const char* name) {
        // v145739 (user, DOTO headset v145738: the game crashed right after every save load: a Voltaic Gun component whose entity has no owner
        // reached GetComponent(null) in its reference setup 0x68eee0 <- 0x3c2530, dumps Dishonored_DO.exe.27236/11376): in DOTO the only player
        // gun is the forearm Voltaic Gun, which D2's hand-held gun copies (mirror / hip / dropped) must never instance. No real weapon copies.
        if constexpr(game_traits::ranged_player_weapon_is_voltaic) {(void)base;(void)read;(void)name;return 0;}
        if(!name || !real_copies_.load(std::memory_order_relaxed)) return 0;
        bool player_gun=false;for(unsigned d=1;d<mirror_def_names.size();++d) player_gun=player_gun || !std::strcmp(name,mirror_def_names[d]);
        if(!player_gun) return 0;
        const auto comp=native_equipment(base,read,held_copy::kind_of(name));
        const auto weapon_ent=comp?rig::value<std::uintptr_t>(read,comp+0x10):std::nullopt; // (named apart from the checks' globals: /WX C4459)
        const auto decl=weapon_ent && *weapon_ent?rig::value<std::uintptr_t>(read,*weapon_ent+0x2e8):std::nullopt;
        return decl && rig::pointer(*decl)?*decl:0;
    }
    // v1122: everything spawned here (the real weapon copies in the hands and on the floor, the model-only mirror copies, the hip gun and
    // the copies' hidden anchors) is a mod-managed runtime prop: the mod's state for it is not saved, so the entity must not be either. It
    // gets the engine's transient mark (+0xd4 |= 0x10, as the engine marks the runtime parts it rebuilds itself: bolt 0x62b2ed, upgrade
    // parts 0x61a4c8 / 0x61a53d). In the exe the bit is only ever read by serializers (the handle writer 0x3da950, an entity's bound-children save 0x785800,
    // the save-set filters 0x5ace32 / 0x63f39b / 0x656770 / 0x656f50 / 0x65db80 / 0x65f7d0 / 0x7affa0): nothing at run time treats such an
    // entity differently.
    template<class Read> static std::uintptr_t spawn_def(std::uintptr_t base,Read& read,const char* name,const float* pos,const float* axis,bool allow_real=true) {
        for(unsigned i=0;i<12;++i) if(!std::isfinite(i<3?pos[i]:axis[i-3])) {++failures;return 0;} // REA Q4: the engine does not check; pos[3], axis[9]
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);if(!game) return 0;
        if(const auto real=allow_real?real_weapon_decl(base,read,name):0) {
            const auto owner=player(base,read);
            if(owner) {
                static const std::array<float,3> zero{};++real_spawned;
                return transient_or_none(base,reinterpret_cast<std::uintptr_t (__fastcall*)(std::uintptr_t,std::uintptr_t,const float*,const float*,std::uintptr_t,bool,const float*,const float*,const float*)>(
                    base+0x8ae9b0)(*game,real,pos,axis,owner,false,nullptr,zero.data(),zero.data()));
            }
        }
        void* decl=reinterpret_cast<void* (__fastcall*)(std::uintptr_t,const char*,bool,bool)>(base+0x1e030)(base+0x2434170,name,false,false);
        if(!decl) return 0;
        static const std::array<float,3> zero{};
        // v145740: a weapon entity def (DOTO's Voltaic copy, the gun's own def with its Gauss component) gets the player as owner, as the real
        // copies above always did: its reference setup (0x68eee0) looks the owner up by id and crashes on none (v145738 dumps).
        std::uintptr_t owner_for=0;
        if constexpr(game_traits::ranged_player_weapon_is_voltaic) if(game_traits::voltaic_copy_def && !std::strcmp(name,game_traits::voltaic_copy_def)) {
            const auto p=player(base,read);if(!p) return 0;owner_for=p;}
        return transient_or_none(base,reinterpret_cast<std::uintptr_t (__fastcall*)(std::uintptr_t,void*,const float*,const float*,std::uintptr_t,bool,const float*,const float*,const float*)>(
            base+0x8ae9b0)(*game,decl,pos,axis,owner_for,false,nullptr,zero.data(),zero.data()));
    }
    // A failed mark (only possible on memory that is not a live entity: a fresh spawn is always writable) is counted and the entity kept as
    // before v1122: removing it would turn into a spawn failure and change the copy's lifecycle (the manual-equip fixture's hip draw retries
    // with the real weapon decl). The stand-in arm, which nothing else depends on, is removed instead (arm_actor).
    static std::uintptr_t transient_or_none(std::uintptr_t,std::uintptr_t e) {
        if(!e) return 0;
        if(mark_transient(e)) ++transient_marks;else ++transient_faults;
        return e;
    }
    inline static std::atomic<std::uint64_t> transient_marks{},transient_faults{};
    struct SehRead {   // v1593: a guarded own-process read for rig::value where no reader is passed in
        bool operator()(std::uintptr_t at,void* out,std::size_t n) const noexcept {__try {std::memcpy(out,reinterpret_cast<const void*>(at),n);return true;} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}}
    };
    template<class Read> static void teleport(std::uintptr_t base,std::uintptr_t e,const std::array<float,3>& pos,const std::array<float,9>& axis) {
        const auto ok=[](const auto& v){return std::all_of(v.begin(),v.end(),[](float x){return std::isfinite(x);});};
        if(!ok(pos) || !ok(axis)) return; // REA Q4: Teleport 87d1e0 has no finite check
        alignas(16) std::array<float,3> o=pos;alignas(16) std::array<float,9> a=axis;
        using Teleport=void (__fastcall*)(std::uintptr_t,const float*,const float*,int);
        for(auto& an:anchors_) if(an.copy==e && an.anchor) { // v1099: a real weapon copy rides its anchor (it is bound to it)
            {SehRead read;if(!alive_entity(base,read,an.anchor,an.anchor_id)) {an={};break;}}   // v1593 review: a removed anchor gets no engine call (the copy is placed alone below)
            if(an.player_bound) player_unbind(base,an);   // placed in the world (park, throw, pool, knob off): on its anchor again, as before
            reinterpret_cast<Teleport>(base+0x87d1e0)(an.anchor,o.data(),a.data(),0);
            // v1100 (sim v1099: the copy's entity followed its anchor, its model stayed at the player): the copy at the same pose (its
            // offset to the anchor stays identity), then its model from it: 0x87dd30 (entity +0xa0 / +0xb8 -> model +0x1860), which presents
            // the model only when +0xd0 bits 0 and 1 are clear; a weapon that is not equipped keeps bit 1 (live 0x8a), so the model's own
            // present (vtable +0x28, 1) is called here unless the copy is hidden (bit 0).
            reinterpret_cast<Teleport>(base+0x87d1e0)(e,o.data(),a.data(),0);
            present_model(base,e);
            return;
        }
        reinterpret_cast<Teleport>(base+0x87d1e0)(e,o.data(),a.data(),0);
    }
    static void present_model(std::uintptr_t base,std::uintptr_t e) {
        __try {
            present_one(base,e);
            // v1111 (user, headset v1100/v1110: the second-hand copy and the dropped weapon showed the base model; sim v1111: the copy's upgrade
            // parts and loaded bolt existed, were bound to the copy's joints, visible-flagged and 11 cm from it, yet never drawn): the parts are
            // bound children of the copy and carry the weapon's own 'not presented' bit (+0xd0 bit1, live 0x8a) as the copy does, so the game
            // never submits their models either; only the copy was presented here. Its bound children (+0xb0 list, count +0xb8) are presented with it.
            const auto data=*reinterpret_cast<const std::uintptr_t*>(e+0xb0);const auto n=*reinterpret_cast<const std::uint32_t*>(e+0xb8)&0xffffffu;
            if(data && n<64) for(unsigned i=0;i<n;++i) {const auto c=*reinterpret_cast<const std::uintptr_t*>(data+i*8ull);if(c) {present_one(base,c);++children_presented;}}
        } __except(EXCEPTION_EXECUTE_HANDLER) {}
    }
    static void present_one(std::uintptr_t base,std::uintptr_t e) {
        reinterpret_cast<void (__fastcall*)(std::uintptr_t)>(base+0x87dd30)(e);
        const auto flags=*reinterpret_cast<const volatile std::uint8_t*>(e+0xd0);const auto model=*reinterpret_cast<const std::uintptr_t*>(e+0xf0);
        if(!model || (flags&1)) return;
        const auto vt=*reinterpret_cast<const std::uintptr_t*>(model);
        if(flags&2) reinterpret_cast<void (__fastcall*)(std::uintptr_t,int)>(*reinterpret_cast<const std::uintptr_t*>(vt+0x28))(model,1);
        // v1111 (sim: the crossbow copy was never drawn although presented and placed, the pistol copy was): an animated-class model (vtable
        // 0x1b0d628) publishes its render-world bounds sphere and cull byte only from model vslot 0x78 (0x25f3c0), which the game runs from the
        // animation component's pose upload (0x25efe0 <- 0x541270). A weapon copy without a running animation component (the crossbow) keeps the
        // sphere it last published, or none at all (cull byte 9 = never drawn). Republished here after every move; with no pose it takes the
        // rest-bounds path from the current origin and axis.
        if(vt==base+0x1b0d628) {reinterpret_cast<void (__fastcall*)(std::uintptr_t)>(*reinterpret_cast<const std::uintptr_t*>(vt+0x78))(model);++bounds_published;}
    }
    inline static std::atomic<std::uint64_t> bounds_published{};
    inline static std::atomic<std::uint64_t> children_presented{},tree_presents{},tree_present_blocked{};
    // +0xd0 bit1 = 'not presented' (set by entity vslot 0x90 = 0x8784d0 from the Hide recursion). Cleared raw on the hidden anchor only: its own
    // model stays out of the render world (bit0), while what is bound to it may be presented.
    static bool clear_not_presented(std::uintptr_t e) {
        __try {auto& f=*reinterpret_cast<volatile std::uint8_t*>(e+0xd0);if(f&2) f=static_cast<std::uint8_t>(f&~2u);return true;} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
public:
    // The holstered gun at the left hip (published by the render thread every frame): the player's own pistol or crossbow
    // model (Corvo's or Emily's cinematic copy), shown and moved with the body while the hip holds it.
    struct Hip {bool show{};unsigned kind{};int owner{-1};std::array<float,3> pos{};std::array<float,9> axis{};std::uint64_t tick{};
        std::optional<NativeManualEquipRuntime::HipContext> context; // owner: 1 Emily, 0 Corvo
        // 2026-11-26 (user: "the weapon in the holster steady in movement"): the player's root when this pose was computed (render thread). The
        // game thread places the copy at Stage0, before the frame's physics moves the player: it carries the pose by the root's motion since and by
        // the step and turn the physics is about to add (held_copy::root_step / yaw_step / carry, as the held copies since v776/v816).
        std::array<float,3> root{};bool root_valid{};};
    static void hip(const Hip& value,NativeManualEquipRuntime& runtime=NativeManualEquipRuntime::process_owner()) {
        auto request=value;request.context=runtime.hip_context();
        std::lock_guard<std::mutex> lock(m_);hip_req_=request;
    }
    inline static std::atomic<std::uint64_t> hip_frames{},visibility_skips{};
    // 2026-11-26 (user: "the weapon in the holster steady in movement"): the hip copy is carried as the held copies are (v776/v816); its root
    // history; where it was last placed (game thread) for the render thread's measure against the hip the body is drawn with (hip_offset_mm).
    inline static std::optional<Vec3> hip_root_seen_{};inline static std::chrono::steady_clock::time_point hip_root_seen_at_{};inline static double hip_yaw_seen_{},hip_dt_seen_{};
    inline static std::atomic<bool> hip_carry_on_{true};inline static std::atomic<std::uint64_t> hip_carried{};   // knob build/legacy-hip-place: the world pose as before
    // The last placements, each with the root the player is expected at after that frame's physics (the root the body of the same game frame is
    // drawn at): the render thread pairs a body upload with its placement by that root, not by time (the game thread runs a frame ahead of it).
    using HipPlaced=NativeHipPlaced;
    inline static std::array<HipPlaced,8> hip_ring_{};inline static std::uint64_t hip_ring_serial_{};   // under m_
    static std::array<HipPlaced,8> hip_placed() {std::lock_guard<std::mutex> l(m_);return hip_ring_;}
    // 2026-11-27 (user: "holster on the left and the right hip, any weapon"): each body place's pose (world) and the player root it was built at,
    // fed every render frame: 0 left hip, 1 right hip (the hip copy's frame: a parked gun), 2 left pouch, 3 right pouch (upright: the belt gadget).
    // Everything placed there by teleport is moved as the player is since (body_place: the root's motion plus this tick's predicted step and turn).
    struct Park {std::array<float,3> pos{},root{};std::array<float,9> axis{};bool root_valid{};std::uint64_t tick{};};
    static std::array<Park,4> park_pose_;inline static std::atomic<std::uint64_t> parks_placed{},parks{};   // under m_
    static void park_pose(unsigned s,const std::array<float,3>& p,const std::array<float,9>& a,const std::array<float,3>& root,bool rv) {
        std::lock_guard<std::mutex> l(m_);park_pose_[s&3u]={p,root,a,rv,GetTickCount64()};}
    // 2026-11-27 (user: "holstered weapons, mines and grenades follow the body smoothly while walking and running, never falling back and
    // snapping"): the player's root before this tick's physics and the step and turn to expect, once per game tick, for everything placed on
    // the body by teleport (parked copies, the belt gadget): service_hip's own prediction (held_copy::root_step / yaw_step / carry, v776-v816).
    // A parked copy placed without it sat one physics step behind the drawn body while moving (~10 cm running) and caught up at each stop.
    struct BodyCarry {std::optional<Vec3> root{};Vec3 step{};double turn{};};
    static BodyCarry body_carry_;inline static std::optional<Vec3> body_root_seen_{};inline static std::chrono::steady_clock::time_point body_root_seen_at_{};
    inline static double body_yaw_seen_{},body_dt_seen_{};
    template<class Read> static void body_carry_tick(std::uintptr_t base,Read& read) {
        double yaw{};const auto now_root=player_root(base,read,&yaw);const auto at=std::chrono::steady_clock::now();const double dt=step_dt(base,read);
        body_carry_=BodyCarry{now_root,{},0.};
        if(now_root) {
            if(body_root_seen_) {const double gap=std::chrono::duration<double>(at-body_root_seen_at_).count();
                body_carry_.step=held_copy::root_step(*body_root_seen_,*now_root,gap,body_dt_seen_,dt);body_carry_.turn=held_copy::yaw_step(body_yaw_seen_,yaw,gap,body_dt_seen_,dt);}
            body_root_seen_=now_root;body_yaw_seen_=yaw;body_root_seen_at_=at;body_dt_seen_=dt;
        } else body_root_seen_.reset();
    }
    // A body place's pose moved as the player is since it was built: where the body will be drawn after this tick's physics.
    static std::optional<held_copy::Pose> body_place(const Park& p) {
        held_copy::Pose pose{};pose.position=Vec3{p.pos[0],p.pos[1],p.pos[2]};
        for(unsigned i=0;i<3;++i) pose.basis[i]=Vec3{p.axis[i*3],p.axis[i*3+1],p.axis[i*3+2]};
        if(p.root_valid && body_carry_.root) {
            const auto moved=*body_carry_.root-Vec3{p.root[0],p.root[1],p.root[2]};
            if(length(moved)<1.) {pose.position=pose.position+moved;pose=held_copy::carry(pose,*body_carry_.root,body_carry_.step,body_carry_.turn);}
        }
        return held_copy::valid(pose)?std::optional<held_copy::Pose>{pose}:std::nullopt;
    }
    static void pose_arrays(const held_copy::Pose& pose,std::array<float,3>& pos,std::array<float,9>& axis) {
        pos={static_cast<float>(pose.position.x),static_cast<float>(pose.position.y),static_cast<float>(pose.position.z)};
        for(unsigned i=0;i<3;++i) {axis[i*3]=static_cast<float>(pose.basis[i].x);axis[i*3+1]=static_cast<float>(pose.basis[i].y);axis[i*3+2]=static_cast<float>(pose.basis[i].z);}
    }
    // 2026-11-27 (user: "a mine or grenade I put on a holster stays there, like the guns, so I can grab it quickly from my body"): one belt
    // gadget, the kind the pouch gives (the last stowed), shown at the pouch it was stowed on and moved with the body every tick. A purely visual
    // stand-in: the def is the caller's (dxgi_probe belt table); hidden when not wanted, removed only when the kind changes or the level ends.
    // v1516 (user, headset v1515: "a grenade in one slot and a mine in the other at the same time ... I pick up a mine and the grenade just
    // disappeared from my holster"): one stand-in PER POUCH (0 left = park pose 2, 1 right = park pose 3), each wanted on its own.
    // v1530: def = the kind's belt model (gadget_drop::KindInfo::belt_model), shown on belt_stand_in_def; bounds = that model's (KindInfo::belt_bounds):
    // it rests on the body (held_copy::rest_on_body: thin axis out of the body, face on the pouch point; the pouch pose's rows are out / along / up)
    struct Belt {const char* def{};int place{-1};std::uintptr_t ent{};std::uint32_t id{};bool shown{};std::uintptr_t game{};};
    static constexpr const char* belt_stand_in_def="models/weapons/gadgets/regular_grenade_attachment.def";   // class idEntity, both games
    static std::array<Belt,2> belts_;inline static std::array<const char*,2> belt_want_def_{};inline static std::array<std::uint64_t,2> belt_want_tick_{};   // want: under m_
    inline static std::array<const std::array<float,6>*,2> belt_want_bounds_{};   // under m_
    inline static std::array<std::atomic<std::uint64_t>,4> belt_svc_why{};   // v1515: service ticks (both pouches): 0 wanted, 1 no want, 2 want stale, 3 pouch pose stale
    inline static std::atomic<std::uint64_t> belt_spawns{},belt_places{},belt_faults{},belt_model_refused{};inline static std::atomic<bool> clear_belt_req_{false};
    static void belt_want(unsigned side,const char* def,const std::array<float,6>* bounds=nullptr) {
        std::lock_guard<std::mutex> l(m_);belt_want_def_[side&1u]=def;belt_want_bounds_[side&1u]=bounds;belt_want_tick_[side&1u]=GetTickCount64();}
    // Each belt item as the render thread places it at its draws (entity, id, place 2/3; 0 = none) and whether it vanished on its own (looted).
    struct BeltDraw {std::uintptr_t entity{};std::uint32_t id{};int place{-1};const std::array<float,6>* bounds{};};   // bounds: v1530, as service_belt rests it
    static std::array<BeltDraw,2> belt_draw_;   // under m_
    inline static std::array<std::atomic<bool>,2> belt_lost{};
    // v1514: each pouch's stand-in while it exists (any thread): never the game's Use target nor a claim on a draw (it never left the inventory)
    inline static std::array<std::atomic<std::uintptr_t>,2> belt_entity{};
    inline static std::atomic<bool> sword_model_match{true};   // v145835 build/no-sword-copy-model: a blade copy keeps its def's model (v145834)
    static bool is_belt_entity(std::uintptr_t e) noexcept {return e && (e==belt_entity[0].load(std::memory_order_relaxed) || e==belt_entity[1].load(std::memory_order_relaxed));}
    // v1515 (user, headset v1514: "the thrown mine flies, hits the wall, disappears, renders in my hand again, then sits on the wall"): from the throw
    // until the engine has set the mine down, the mine model in the hand (the slot-1 gadget entity) is hidden: the flying stand-in is the mine
    // meanwhile. hide_gadget each control tick while it should stay hidden (it lapses 250 ms after the last call); show_gadget once at the end,
    // only while it is still the equipped gadget (an unequipped one is the engine's).
    static void hide_gadget(std::uintptr_t entity) noexcept {std::lock_guard<std::mutex> l(m_);gadget_hide_={entity,GetTickCount64()};}
    static void show_gadget(std::uintptr_t entity) noexcept {std::lock_guard<std::mutex> l(m_);gadget_show_=entity;gadget_hide_={};}
    inline static std::atomic<std::uint64_t> gadget_hides{},gadget_shows{};
    struct GadgetHide {std::uintptr_t entity{};std::uint64_t tick{};};static GadgetHide gadget_hide_;inline static std::uintptr_t gadget_show_{};   // under m_
    inline static std::uintptr_t gadget_hidden_{};inline static std::uint32_t gadget_hidden_id_{};   // game thread
    template<class Read> static void service_gadget_hide(std::uintptr_t base,Read& read) {
        GadgetHide h{};std::uintptr_t show{};{std::lock_guard<std::mutex> l(m_);h=gadget_hide_;show=gadget_show_;gadget_show_=0;}
        if(show && show==gadget_hidden_ && alive_entity(base,read,show,gadget_hidden_id_)) {visible(base,read,show,true);++gadget_shows;}
        if(!h.entity || GetTickCount64()-h.tick>250) {gadget_hidden_=0;return;}
        const std::uintptr_t e=h.entity;   // (e: the port's idEntity base)
        if(gadget_hidden_!=e) {gadget_hidden_=e;gadget_hidden_id_=rig::value<std::uint32_t>(read,e+0xa8).value_or(0);}
        if(!(rig::value<std::uint8_t>(read,e+0xd0).value_or(1)&1u) && visible(base,read,e,false)) ++gadget_hides;   // the engine may show it again mid-throw
    }
    static std::array<BeltDraw,2> belt_draw() {std::lock_guard<std::mutex> l(m_);return belt_draw_;}
    static std::string belt_json() {
        return std::string("{\"spawns\":")+std::to_string(belt_spawns.load())+",\"places\":"+std::to_string(belt_places.load())+",\"faults\":"+std::to_string(belt_faults.load())+
            ",\"model_refused\":"+std::to_string(belt_model_refused.load())+",\"model_sets\":"+std::to_string(model_sets.load())+",\"model_refused_all\":"+std::to_string(model_refused.load())+
            ",\"hip_swaps\":"+std::to_string(hip_swaps.load())+
            ",\"shown\":["+(belts_[0].shown?"true":"false")+","+(belts_[1].shown?"true":"false")+"],\"parks\":"+std::to_string(parks.load())+",\"parks_placed\":"+std::to_string(parks_placed.load())+"}";
    }
    // 2026-11-27: the player's own pistol / crossbow weapon component (the inventory's equipment entry), public for the gun-model fallback
    template<class Read> static std::uintptr_t player_weapon(std::uintptr_t base,Read& read,bool crossbow) {
        return native_equipment(base,read,crossbow?held_copy::Kind::crossbow:held_copy::Kind::pistol);
    }
    // 2026-11-27: the hip copy the render thread re-places at its draws (dxgi_probe publish_weapon_draw): entity, its +0xa8 id, the last teleport tick
    struct HipDraw {std::uintptr_t entity{};std::uint32_t id{};std::uint64_t tick{};};
    static HipDraw hip_draw_;   // under m_
    static HipDraw hip_draw() {std::lock_guard<std::mutex> l(m_);return hip_draw_;}
private:
    static Hip hip_req_; // defined after the class: clang-cl needs Hip's member initializers complete
    inline static std::array<std::uintptr_t,2> hip_ent_{};inline static std::array<std::uint32_t,2> hip_id_{};
    inline static std::array<bool,2> hip_shown_{};inline static int emily_=-1;inline static std::array<int,2> hip_owner_{-1,-1};
    inline static std::array<std::optional<NativePlayerStateLease>,2> hip_owner_lease_{};
    struct HipExchange {bool blocked{};NativeManualEquipRuntime::HipContext draw;std::uint64_t publication_fence{};};
    static HipExchange hip_exchange_; // defined after the class: clang-cl needs HipExchange's member initializers complete
    template<class Read> static std::optional<bool> hip_entity_current(std::uintptr_t base,Read& read,unsigned kind) {
        const auto entity=hip_ent_[kind];const auto spawn=hip_id_[kind];
        if(!entity)return false;
        if(!spawn || (spawn>>16)>=0x3fff || !hip_owner_lease_[kind] || !hip_owner_lease_[kind]->game)return {};
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
        if(!game || !rig::typed(read,base,*game,0x1c940a8))return {};
        if(*game!=hip_owner_lease_[kind]->game)return false;
        const auto registered=game?rig::value<std::uintptr_t>(read,*game+0x3130b0+(spawn>>16)*8ull):std::nullopt;
        const auto current_spawn=rig::value<std::uint32_t>(read,entity+0xa8);
        if(!game || !registered || !current_spawn)return {};
        return *registered==entity && *current_spawn==spawn;
    }
    template<class Read> static bool service_gun_draw(std::uintptr_t base,Read& read,const Request& request,NativeManualEquipRuntime& runtime) {
        const auto submit=[&] {
        if(!request.manual_generation || !runtime.grant_hip(request.manual_generation,player_fsm(base,read)))return false;
        const auto context=runtime.hip_context();
        if(!context || context->generation!=request.manual_generation)return false;
        hip_exchange_.blocked=true;hip_exchange_.draw=*context;
        {std::lock_guard<std::mutex> lock(m_);hip_req_.show=false;hip_req_.tick=0;}
        for(unsigned kind=0;kind<hip_ent_.size();++kind)if(hip_ent_[kind] && hip_shown_[kind]) {
            const auto current=hip_entity_current(base,read,kind);
            if(!current)return false;
            if(!*current){hip_ent_[kind]=0;hip_id_[kind]=0;hip_shown_[kind]=false;hip_owner_lease_[kind].reset();continue;}
            if(!visible(base,read,hip_ent_[kind],false))return false;
            hip_shown_[kind]=false;
        }
        return runtime.hip_draw_current(request.manual_generation) && equip(base,read,0x04,64);
        };
        const bool accepted=submit();if(!accepted)runtime.cancel(request.manual_generation);return accepted;
    }
    template<class Read> static void service_hip(std::uintptr_t base,Read& read,NativeManualEquipRuntime& runtime=NativeManualEquipRuntime::process_owner()) {
        Hip h{};{std::lock_guard<std::mutex> l(m_);h=hip_req_;}
        std::optional<Vec3> hip_now_root;Vec3 hip_step{};double hip_turn{};
        if(h.show && h.root_valid) {   // 2026-11-26: the player's root now (before this frame's physics) and the step and turn to expect (held_copy, v776/v779/v816)
            double yaw{};hip_now_root=player_root(base,read,&yaw);const auto at=std::chrono::steady_clock::now();const double dt=step_dt(base,read);
            if(hip_now_root) {if(hip_root_seen_) {const double gap=std::chrono::duration<double>(at-hip_root_seen_at_).count();
                hip_step=held_copy::root_step(*hip_root_seen_,*hip_now_root,gap,hip_dt_seen_,dt);hip_turn=held_copy::yaw_step(hip_yaw_seen_,yaw,gap,hip_dt_seen_,dt);}
                hip_root_seen_=hip_now_root;hip_yaw_seen_=yaw;hip_root_seen_at_=at;hip_dt_seen_=dt;}
            else hip_root_seen_.reset();
        } else hip_root_seen_.reset();
        if(hip_exchange_.blocked && h.context) {
            const bool same_lifetime=h.context->owner==hip_exchange_.draw.owner && h.context->xr_epoch==hip_exchange_.draw.xr_epoch;
            if(runtime.hip_empty_current(*h.context,same_lifetime?hip_exchange_.draw.generation:0)) {
                hip_exchange_.blocked=false;hip_exchange_.publication_fence=GetTickCount64();
                std::lock_guard<std::mutex> lock(m_);hip_req_.show=false;hip_req_.tick=0;h.show=false;
            }
        }
        const auto current_show=[&] {
            if(hip_exchange_.blocked || gun_native_lying_ || !h.show || !h.context || !runtime.hip_empty_current(*h.context))return false; // gun_native_lying_: the gun lies in the world (dual wield), the hip holds nothing
            const auto now=GetTickCount64();
            return h.tick>hip_exchange_.publication_fence && now>=h.tick && now-h.tick<=250;
        };
        const bool show=current_show();const unsigned kind=h.kind&1u;
        if(h.owner>=0) emily_=h.owner; // the drawn gun's own decl (both avatars); the player's decl is only the first guess
        if(emily_<0) { // which character: the player entity's decl name
            const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);const auto p=game?rig::value<std::uintptr_t>(read,*game+0x3130b0):std::nullopt;
            const auto decl=p?rig::value<std::uintptr_t>(read,*p+0x2e8):std::nullopt;const auto name=decl?rig::value<std::uintptr_t>(read,*decl+0x48):std::nullopt;
            std::array<char,96> text{};
            if(name && read(*name,text.data(),text.size()-1)) {std::string n(text.data());emily_=n.find("emily")!=std::string::npos?1:0;}
        }
        bool unwanted_hidden=true;
        for(unsigned clone_kind=0;clone_kind<hip_ent_.size();++clone_kind)if(hip_ent_[clone_kind]) {
            const auto current=hip_entity_current(base,read,clone_kind);
            if(!current){unwanted_hidden=false;continue;}
            if(!*current){hip_ent_[clone_kind]=0;hip_id_[clone_kind]=0;hip_shown_[clone_kind]=false;hip_owner_lease_[clone_kind].reset();continue;}
            const bool wanted=show && clone_kind==kind && hip_owner_[clone_kind]==(emily_==1?1:0) &&
                hip_owner_lease_[clone_kind] && h.context && *hip_owner_lease_[clone_kind]==h.context->owner;
            if(!wanted && hip_shown_[clone_kind]) {
                if(visible(base,read,hip_ent_[clone_kind],false))hip_shown_[clone_kind]=false;
                else unwanted_hidden=false;
            }
        }
        if(!unwanted_hidden)return;
        if(show && !current_show())return;
        for(unsigned k=0;k<2;++k) {
            const bool mine=show && k==kind;
            if(hip_ent_[k]) {
                const auto current=hip_entity_current(base,read,k);if(!current)continue;
                if(!*current){hip_ent_[k]=0;hip_id_[k]=0;hip_shown_[k]=false;hip_owner_lease_[k].reset();}
            }
            if(hip_ent_[k] && (hip_owner_[k]!=(emily_==1?1:0) ||
               (h.context && hip_owner_lease_[k] && !(*hip_owner_lease_[k]==h.context->owner)))) { // the other character's gun: put it away, spawn the right one
                if(hip_shown_[k] && !visible(base,read,hip_ent_[k],false))continue;
                hip_ent_[k]=0;hip_id_[k]=0;hip_shown_[k]=false;hip_owner_lease_[k].reset();}
            if(mine && !hip_ent_[k]) {
                static const char* names[2][2]={{"models/campaign/dunwall/midnightassets/gun_corvo_midnight.def","models/campaign/dunwall/midnightassets/crossbow_corvo_midnight.def"},
                                                {"models/campaign/dunwall/midnightassets/gun_emily_midnight.def","models/campaign/dunwall/midnightassets/crossbow_emily_midnight.def"}};
                hip_ent_[k]=spawn_def(base,read,names[emily_==1?1:0][k],h.pos.data(),h.axis.data());
                hip_id_[k]=hip_ent_[k]?rig::value<std::uint32_t>(read,hip_ent_[k]+0xa8).value_or(0):0;hip_shown_[k]=hip_ent_[k]!=0;hip_owner_[k]=emily_==1?1:0;
                hip_owner_lease_[k]=h.context?std::optional<NativePlayerStateLease>{h.context->owner}:std::nullopt;
                if(hip_ent_[k]){const auto current=hip_entity_current(base,read,k);if(!current || !*current)continue;}
                if(hip_ent_[k] && !current_show()) {
                    const auto current=hip_entity_current(base,read,k);
                    if(current && *current && hip_shown_[k] && visible(base,read,hip_ent_[k],false))hip_shown_[k]=false;
                    return;
                }
            }
            if(!hip_ent_[k]) continue;
            if(mine) {
                if(!hip_shown_[k]) {if(!visible(base,read,hip_ent_[k],true))continue;hip_shown_[k]=true;}
                if(!current_show()) {
                    const auto current=hip_entity_current(base,read,k);
                    if(current && *current && visible(base,read,hip_ent_[k],false))hip_shown_[k]=false;
                    continue;
                }
                const auto current=hip_entity_current(base,read,k);if(!current || !*current)continue;
                auto place_pos=h.pos;auto place_axis=h.axis;
                if(h.root_valid && hip_carry_on_.load(std::memory_order_relaxed) && hip_now_root) {   // where the hip will be drawn after this frame's physics
                    const Vec3 drawn_root{h.root[0],h.root[1],h.root[2]};const auto moved=*hip_now_root-drawn_root;
                    if(length(moved)<1.) {
                        held_copy::Pose p{};p.position=Vec3{h.pos[0],h.pos[1],h.pos[2]}+moved;
                        for(unsigned i=0;i<3;++i) p.basis[i]={h.axis[i*3],h.axis[i*3+1],h.axis[i*3+2]};
                        p=held_copy::carry(p,*hip_now_root,hip_step,hip_turn);
                        if(finite(p.position)) {place_pos={static_cast<float>(p.position.x),static_cast<float>(p.position.y),static_cast<float>(p.position.z)};
                            for(unsigned i=0;i<3;++i) {place_axis[i*3]=static_cast<float>(p.basis[i].x);place_axis[i*3+1]=static_cast<float>(p.basis[i].y);place_axis[i*3+2]=static_cast<float>(p.basis[i].z);}
                            ++hip_carried;}
                    }
                }
                teleport<Read>(base,hip_ent_[k],place_pos,place_axis);++hip_frames;
                {std::lock_guard<std::mutex> l(m_);hip_draw_={hip_ent_[k],hip_id_[k],GetTickCount64()};auto& e=hip_ring_[hip_ring_serial_%hip_ring_.size()];   // the render thread compares it with the hip drawn in its frame
                    e.position={place_pos[0],place_pos[1],place_pos[2]};e.root_valid=hip_now_root.has_value();if(hip_now_root) e.root=*hip_now_root+hip_step;e.serial=++hip_ring_serial_;}
            }
            else if(hip_shown_[k] && visible(base,read,hip_ent_[k],false))hip_shown_[k]=false;
        }
    }
public:
    // Dual wield visuals (docs/research-dual-wield.md; off unless mirror_hands(true), then nothing below runs). The engine keeps the sword in slot 0
    // on the RIGHT arm and the pistol/crossbow in slot 1 on the LEFT arm; when the controllers swap roles the lead mirrors the hands, the arms stay
    // with their own controllers, and these weapons would be drawn in the wrong hands. So the native weapon entity is hidden and a copy
    // (the cinematic *_midnight.def models of the dropped sword and the hip gun: no physics, no audio) is teleported to the OTHER hand at
    // hand_pose[other] * mirror(offset), offset = inv(hand_pose[native side]) * the native weapon's world frame, measured live while the native
    // weapon rides its own arm, then held. Grenades, mines, razors and powers have no pure-visual copy def (their *_equipment.def carry the
    // real throwable/placeable component and audio): they stay native.
    // hand_pose: any thread (render), every frame, the DRAWN hand in game world; side 0 left, 1 right. mirror_hands: any thread, every control
    // frame. clear_copies: remove the copies on the next game-thread service (session stop); a level change needs no call (every pointer is checked).
    // root: the player's body model origin read on the render thread with this hand (render_player_root). A copy placed on the game thread
    // is carried by the player's motion since then (v771, headset v770: running, the right hand's copy jerked a frame behind the hand).
    static void head_follow(double rad) noexcept {follow_rad_.store(rad,std::memory_order_relaxed);} // render thread: NativeTurning::head_follow_total() (v816, service_held)
    static void hand_pose(unsigned side,const WorldTrackedPose& drawn,const std::optional<Vec3>& root=std::nullopt) noexcept {
        if(side>1 || !held_copy::valid(drawn)) return;
        const auto now=std::chrono::steady_clock::now();
        std::lock_guard<std::mutex> l(feed_m_);auto& f=feed_[side];
        const double dt=f.have?std::chrono::duration<double>(now-f.at).count():1e9;
        if(dt>.0005 && dt<.25) {const auto m=held_copy::motion(f.pose,drawn,dt);f.speed={f.speed.linear*.7+m.linear*.3,f.speed.angular*.7+m.angular*.3};}
        else if(dt>=.25) f.speed={1,10}; // unknown after a gap: calm only after a few frames
        f.pose=drawn;f.at=now;f.have=true;f.have_root=root.has_value();if(root) f.root=*root;
    }
    // Death of the Outsider (game_traits::ranged_player_weapon_is_voltaic), dual wield: the held copy of `side` rides that arm's FOREARM
    // instead of its hand. forearm_pose: render thread, every frame, the drawn forearm helper joint (lower_armhelper2) in game world, with the
    // player's root as hand_pose. forearm_copy(side, offset): the copy is placed at forearm * offset (the engine's left-arm bind tag mirrored),
    // never from the hand's grip, so the wrist does not move it; nullptr = the ordinary hand copy. The copy is not reported to the draw-time
    // weapon placement (that hand keeps drawing its own weapon, the sword); its frame is the game-thread teleport and the render thread's
    // model-frame write (dxgi_probe).
    static void forearm_pose(unsigned side,const WorldTrackedPose& drawn,const std::optional<Vec3>& root=std::nullopt) noexcept {
        if constexpr(game_traits::ranged_player_weapon_is_voltaic) {
            if(side>1 || !held_copy::valid(drawn)) return;
            const auto now=std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> l(feed_m_);auto& f=forearm_feed_[side];
            const double dt=f.have?std::chrono::duration<double>(now-f.at).count():1e9;
            if(dt>.0005 && dt<.25) {const auto m=held_copy::motion(f.pose,drawn,dt);f.speed={f.speed.linear*.7+m.linear*.3,f.speed.angular*.7+m.angular*.3};}
            else if(dt>=.25) f.speed={1,10};
            f.pose=drawn;f.at=now;f.have=true;f.have_root=root.has_value();if(root) f.root=*root;
        } else {(void)side;(void)drawn;(void)root;}
    }
    static void forearm_copy(unsigned side,const held_copy::Pose* offset) noexcept {
        if(side>1) return;
        std::lock_guard<std::mutex> l(feed_m_);forearm_on_[side]=offset!=nullptr;if(offset) forearm_offset_[side]=*offset;
    }
    inline static std::atomic<std::uint64_t> forearm_spawned{},forearm_placed{},forearm_hidden{},forearm_presented{};
    // v145744 (DOTO dual wield, dxgi_probe voltaic arms): the engine's own forearm gun (left arm) is hidden while only the right forearm
    // carries the Voltaic Gun. Control thread: the entity to keep hidden, 0 for none. Game thread (service): hidden, again whenever the game
    // shows it, and shown again once no longer wanted (only an entity this hid, still alive).
    static void forearm_native_hide(std::uintptr_t entity) noexcept {fn_want_.store(entity,std::memory_order_relaxed);}
    // Sim 2026-11-24 (DOTO arm captures, A/B identical on 7ef5612): the engine keeps the equipped Voltaic Gun entity hidden (flags bit 0) in
    // its default state, so a forearm that carries it showed nothing; only the mod's own hide->show cycle (voltaic right -> both) ever drew it.
    // forearm_native_show(entity): the control thread names the engine gun while its forearm carries it in gameplay; the game thread shows
    // it when the engine has it hidden (at most every 250 ms).
    static void forearm_native_show(std::uintptr_t entity) noexcept {fn_show_.store(entity,std::memory_order_relaxed);}
    inline static std::atomic<std::uint64_t> forearm_native_hides{},forearm_native_shows{},forearm_native_failed{},forearm_native_forced{},forearm_native_unforced{};
    inline static std::atomic<std::uint64_t> pool_shown_hidden{},pool_show_failed{};   // v145747: copies spawned hidden, shown / Show refused
    inline static std::atomic<std::uint64_t> forearm_anchors{},forearm_rebinds{},forearm_anchor_failed{};   // v145747: forearm copy anchors spawned, binds, spawn failures
    static void mirror_hands(bool mirrored) noexcept {mirrored_.store(mirrored,std::memory_order_relaxed);}
    static void held_root_step(bool on) noexcept {held_step_on_.store(on,std::memory_order_relaxed);} // v776 test switch (see service_held)
    static void clear_copies() noexcept {clear_req_.store(true,std::memory_order_relaxed);clear_guns_req_.store(true,std::memory_order_relaxed);clear_belt_req_.store(true,std::memory_order_relaxed);}
    // Status: samples taken, copies spawned, teleports, native hides (re-hides included) and restores, failures; err = the copy's drawn model
    // origin vs the pose it was told (mm, hand still; -1 unknown: a constant error is a model/entity frame offset to add); bits: 1<<slot offset
    // locked, 4<<slot copy shown; offset = per slot the held offset position in the hand frame (m).
    inline static std::atomic<std::uint64_t> mirror_fast{},mirror_measured{},mirror_spawned{},mirror_teleports{},mirror_hides{},mirror_restores{},mirror_failed{};
    inline static std::atomic<float> mirror_err_mm{-1.f};inline static std::atomic<unsigned> mirror_bits{};
    inline static std::array<std::atomic<float>,6> mirror_offset{};
    static std::string mirror_status() {
        char b[448];
        std::snprintf(b,sizeof(b),"{\"mirrored\":%d,\"bits\":%u,\"measured\":%llu,\"spawned\":%llu,\"teleports\":%llu,\"hides\":%llu,\"restores\":%llu,\"failed\":%llu,\"err_mm\":%.1f,"
            "\"offset\":[%.3f,%.3f,%.3f,%.3f,%.3f,%.3f]}",mirrored_.load()?1:0,mirror_bits.load(),static_cast<unsigned long long>(mirror_measured.load()),
            static_cast<unsigned long long>(mirror_spawned.load()),static_cast<unsigned long long>(mirror_teleports.load()),static_cast<unsigned long long>(mirror_hides.load()),
            static_cast<unsigned long long>(mirror_restores.load()),static_cast<unsigned long long>(mirror_failed.load()),mirror_err_mm.load(),
            mirror_offset[0].load(),mirror_offset[1].load(),mirror_offset[2].load(),mirror_offset[3].load(),mirror_offset[4].load(),mirror_offset[5].load());
        return b;
    }
private:
    inline static std::atomic<bool> mirrored_{},clear_req_{};inline static std::mutex feed_m_;inline static std::array<HeldFeed,2> feed_{};
    inline static std::array<CopyDraw,2> copy_draw_{};inline static std::array<std::uint64_t,2> copy_serial_{};inline static std::atomic<CopyDrawWrite> draw_write_{};
    // The copy's read hand in the native model-frame layout (weapon_draw::model_of): origin, three axis rows, scales.
    static std::array<float,15> draw_frame(const held_copy::Pose& p) noexcept {
        std::array<float,15> f{};
        f[0]=static_cast<float>(p.position.x);f[1]=static_cast<float>(p.position.y);f[2]=static_cast<float>(p.position.z);
        for(unsigned c=0;c<3;++c) {f[3+c*3]=static_cast<float>(p.basis[c].x);f[3+c*3+1]=static_cast<float>(p.basis[c].y);f[3+c*3+2]=static_cast<float>(p.basis[c].z);}
        f[12]=f[13]=f[14]=1;
        return f;
    }
    // Called by the copy services after the copy is placed/shown. A new serial is the new (copy frame, hand read) pair. v1102: also
    // reports the placement (and its physical hand) to the draw-time publisher; kind: 2 mirror copy, 3 mod-held copy. v1104: the read is
    // the controller GRIP frame and the note says so (WriteLog read_grip); the returned WriteLog serial is kept for the publisher's fallback.
    // v1106: also report the EXACT local offset the copy service applied (`applied`; already mirrored for the other hand). The binding
    // learns G from it directly, so a copy is never re-derived from a propagated entity frame and cannot inherit the hand feed's world.
    static void note_copy_draw(unsigned side,std::uintptr_t entity,std::uint32_t id,const held_copy::Pose& read,
            const held_copy::Pose& applied,unsigned kind) noexcept {
        if(side>1 || !entity || !held_copy::valid(read)) return;
        const auto frame=draw_frame(read);
        std::lock_guard<std::mutex> l(feed_m_);
        CopyDraw& d=copy_draw_[side&1u];
        d.valid=true;d.entity=entity;d.id=id;d.read=frame;d.serial=++copy_serial_[side&1u];d.kind=kind;d.write_serial=0;
        if(held_copy::valid(applied)) {d.offset=draw_frame(applied);d.offset_valid=true;}
        else {d.offset={};d.offset_valid=false;}
        if(const auto sink=draw_write_.load(std::memory_order_acquire)) d.write_serial=sink(side,entity,id,frame.data(),kind);
    }
    // The copy is hidden, released, or replaced: no source (the publisher also rejects a pair whose model frame moved without a serial).
    static void clear_copy_draw(std::uintptr_t entity=0) noexcept {
        std::lock_guard<std::mutex> l(feed_m_);
        for(auto& d:copy_draw_) if(d.valid && (!entity || d.entity==entity)) d=CopyDraw{};
    }
    inline static std::array<HeldSlot,2> mirror_slots_{};inline static std::array<HeldCopy,5> copies_{};inline static std::uintptr_t mirror_game_{};inline static bool mirror_live_{};
    // Copy defs by index: 0 the sword, then gun/crossbow of Corvo, gun/crossbow of Emily (the hip clones' defs; 1+2*emily+crossbow).
    static constexpr std::array<const char*,5> mirror_def_names{{sword_copy_decl,"models/campaign/dunwall/midnightassets/gun_corvo_midnight.def",
        "models/campaign/dunwall/midnightassets/crossbow_corvo_midnight.def","models/campaign/dunwall/midnightassets/gun_emily_midnight.def",
        "models/campaign/dunwall/midnightassets/crossbow_emily_midnight.def"}};
    static bool feed(unsigned side,held_copy::Pose& pose,held_copy::Motion& speed,double max_age_s,std::optional<Vec3>* root=nullptr) {
        std::lock_guard<std::mutex> l(feed_m_);const auto& f=feed_[side&1u];
        if(!f.have || std::chrono::duration<double>(std::chrono::steady_clock::now()-f.at).count()>max_age_s) return false;
        pose=f.pose;speed=f.speed;if(root) *root=f.have_root?std::optional<Vec3>{f.root}:std::nullopt;return true;
    }
    // v145747 (user, DOTO headset v145746: "the crossbow on the right forearm fires but is not rendered"; live lab19: the copy's entity sat at the
    // native gun's origin through 3570 teleports): since v145740 the forearm copy is spawned with the player as owner (its Gauss reference setup
    // needs one), and an owned weapon is bound to the player by its own components, so the mod's teleports never moved it: it was drawn on the
    // engine's gun. As Dishonored 2's real copies (v1099 service_anchors): each forearm copy is bound (0x875e80, empty tag, zero offset, identity)
    // to a hidden anchor of its own, spawned raw from an inert def (game_traits::sword_copy_def, the blade prop), which teleport() moves; bound
    // again whenever its master is not the anchor. An anchor goes with its copy.
    template<class Read> static void service_forearm_anchors(std::uintptr_t base,Read& read) {
        if constexpr(!game_traits::ranged_player_weapon_is_voltaic || game_traits::voltaic_copy_def==nullptr) {(void)base;(void)read;return;}
        else {
            for(auto& an:anchors_) if(an.copy && !alive_entity(base,read,an.copy,an.copy_id)) {
                if(alive_entity(base,read,an.anchor,an.anchor_id)) remove_entity(base,an.anchor);
                an={};
            }
            static const char empty_tag[1]{};const std::uintptr_t tag=reinterpret_cast<std::uintptr_t>(empty_tag);
            alignas(16) static const std::array<float,3> zero{};alignas(16) static const std::array<float,9> identity{1,0,0,0,1,0,0,0,1};
            for(unsigned side=0;side<2;++side) {
                bool on{};{std::lock_guard<std::mutex> l(feed_m_);on=forearm_on_[side];}
                const auto& h=held_[side];
                if(!on || h.pe<0 || !h.have_cmd || h.pe>=static_cast<int>(pool_.size())) continue;
                const auto& pe=pool_[h.pe];
                if(!pe.ent || !pe.def || std::strcmp(pe.def,game_traits::voltaic_copy_def) || !alive_entity(base,read,pe.ent,pe.id)) continue;
                Anchor* an=nullptr;for(auto& a:anchors_) if(a.copy==pe.ent && a.copy_id==pe.id) an=&a;
                if(an && !alive_entity(base,read,an->anchor,an->anchor_id)) {*an={};an=nullptr;}
                if(!an) {
                    for(auto& a:anchors_) if(!a.copy) {an=&a;break;}
                    if(!an) continue;
                    std::array<float,3> pos{float(h.cmd.position.x),float(h.cmd.position.y),float(h.cmd.position.z)};std::array<float,9> axis{};
                    for(unsigned i=0;i<3;++i) {axis[i*3]=float(h.cmd.basis[i].x);axis[i*3+1]=float(h.cmd.basis[i].y);axis[i*3+2]=float(h.cmd.basis[i].z);}
                    const auto anchor=spawn_def(base,read,game_traits::sword_copy_def,pos.data(),axis.data(),false);if(!anchor) {++forearm_anchor_failed;continue;}
                    visible(base,read,anchor,false);clear_not_presented(anchor);
                    *an={pe.ent,anchor,pe.id,rig::value<std::uint32_t>(read,anchor+game_traits::entity_id_offset).value_or(0)};++forearm_anchors;
                }
                clear_not_presented(an->anchor);   // a Show over the copy inherits the master's bit1 (see service_anchors)
                const auto bind=rig::value<std::uintptr_t>(read,pe.ent+game_traits::entity_bind_offset).value_or(0);
                const auto master=bind && rig::pointer(bind)?rig::value<std::uintptr_t>(read,bind+0x3c8).value_or(0):0;
                if(master!=an->anchor && !an->player_bound) {   // v1593: a held copy hangs on the player (player_bind_place)
                    reinterpret_cast<void (__fastcall*)(std::uintptr_t,std::uintptr_t,const std::uintptr_t*,const float*,const float*,bool)>(base+0x875e80)(an->anchor,pe.ent,&tag,zero.data(),identity.data(),true);
                    ++forearm_rebinds;
                }
            }
        }
    }
public:
    // v1594: the held pool copies that had no anchor (the model-only *_midnight gun copy of a weapon the player does not own, a guard's
    // weapon, any other def a hand holds) were teleported directly, so player_bind_place had no way back for them and left them where a
    // crouch-slide began. With the player bind on, each gets a hidden anchor as the forearm copies do; real copies (service_anchors) and the
    // forearm copies (service_forearm_anchors) keep their own. Knob off: none is made (the direct teleport, as before).
    // v1594: only the model-only *_midnight copies (the cinematic models: no physics, no audio): a guard's weapon is a full entity (its own
    // components, possibly a physics body) and the engine-driven bind of such an entity is what the slide crashes in Havok looked like.
    static constexpr bool held_anchor_wanted(bool held,bool real_copy,bool forearm_copy,bool bind_on,bool model_only) noexcept {
        return held && bind_on && model_only && !real_copy && !forearm_copy;}
    // v1595: a mirror copy (mirror_hands: copies_[], the *_midnight models) the other hand shows is the same class; `mirrored` = the mode is on.
    static constexpr bool mirror_anchor_wanted(bool shown,bool mirrored,bool real_copy,bool bind_on,bool model_only) noexcept {
        return mirrored && held_anchor_wanted(shown,real_copy,false,bind_on,model_only);}
    inline static std::atomic<std::uint64_t> held_anchors{},held_rebinds{},held_anchor_failed{},mirror_anchors{};
private:
    inline static std::uint64_t held_anchor_retry_ms_{};
    // The copy `ent` on a hidden anchor of its own (made at `at`, where the copy was just placed), bound to it unless it hangs on the player.
    template<class Read> static void anchor_keep(std::uintptr_t base,Read& read,std::uintptr_t ent,std::uint32_t id,const held_copy::Pose& at,bool mirror) {
        static const char empty_tag[1]{};const std::uintptr_t tag=reinterpret_cast<std::uintptr_t>(empty_tag);
        alignas(16) static const std::array<float,3> zero{};alignas(16) static const std::array<float,9> identity{1,0,0,0,1,0,0,0,1};
        Anchor* an=nullptr;for(auto& a:anchors_) if(a.copy==ent && a.copy_id==id) an=&a;
        if(an && !alive_entity(base,read,an->anchor,an->anchor_id)) {*an={};an=nullptr;}
        if(!an) {
            const auto now=GetTickCount64();if(now<held_anchor_retry_ms_) return;
            for(auto& a:anchors_) if(!a.copy) {an=&a;break;}
            if(!an) return;
            std::array<float,3> pos{};std::array<float,9> axis{};pose_arrays(at,pos,axis);
            const auto anchor=spawn_def(base,read,game_traits::sword_copy_def,pos.data(),axis.data(),false);
            if(!anchor) {++held_anchor_failed;held_anchor_retry_ms_=now+1000;return;}
            visible(base,read,anchor,false);clear_not_presented(anchor);
            *an={ent,anchor,id,rig::value<std::uint32_t>(read,anchor+game_traits::entity_id_offset).value_or(0)};an->mirror=mirror;
            if(mirror) ++mirror_anchors;else ++held_anchors;
        }
        clear_not_presented(an->anchor);   // a Show over the copy inherits the master's bit1 (see service_anchors)
        const auto bind=rig::value<std::uintptr_t>(read,ent+game_traits::entity_bind_offset).value_or(0);
        const auto master=bind && rig::pointer(bind)?rig::value<std::uintptr_t>(read,bind+0x3c8).value_or(0):0;
        if(master!=an->anchor && !an->player_bound) {
            reinterpret_cast<BindFn>(base+0x875e80)(an->anchor,ent,&tag,zero.data(),identity.data(),true);
            ++held_rebinds;
        }
    }
    // v1595: a copy that goes out of sight or away is never left on the player: back on its anchor first.
    template<class Read> static void player_unbind_copy(std::uintptr_t base,Read& read,std::uintptr_t ent) {
        if(ent) for(auto& an:anchors_) if(an.copy==ent && an.player_bound) {
            if(alive_entity(base,read,an.copy,an.copy_id) && alive_entity(base,read,an.anchor,an.anchor_id)) player_unbind(base,an);else an.player_bound=false;}
    }
    // A mirror copy is about to be removed: off the player, then its own anchor goes (guns_teardown's order: the anchor, then the copy).
    template<class Read> static void mirror_anchor_remove(std::uintptr_t base,Read& read,std::uintptr_t ent,std::uint32_t id) {
        player_unbind_copy(base,read,ent);
        if(ent) for(auto& an:anchors_) if(an.mirror && an.copy==ent && an.copy_id==id) {
            if(alive_entity(base,read,an.anchor,an.anchor_id)) remove_entity(base,an.anchor);
            an={};}
    }
    // The mirror copy `ent` is the one a slot placed in a hand (player_bind_sweep: it stays on the player).
    static bool mirror_shown(std::uintptr_t ent) noexcept {
        if(!mirrored_.load(std::memory_order_relaxed)) return false;
        for(const auto& s:mirror_slots_) if(s.native && s.have_cmd && s.def<copies_.size() && copies_[s.def].ent==ent && copies_[s.def].shown) return true;
        return false;
    }
    // The end of every mirror pass: a mirror copy that died takes its anchor along; one no hand shows any more leaves the player this tick.
    template<class Read> static void mirror_anchor_sweep(std::uintptr_t base,Read& read) {
        if(player_bind_.load(std::memory_order_relaxed)) for(auto& an:anchors_) if(an.mirror && an.copy && !alive_entity(base,read,an.copy,an.copy_id)) {
            if(alive_entity(base,read,an.anchor,an.anchor_id)) remove_entity(base,an.anchor);
            an={};
        }
        player_bind_sweep(base,read);
    }
    // After service_held: the copy was placed this tick (h.cmd), the anchor spawns there and the copy is bound to it (0x875e80, empty tag, zero
    // offset, identity); from the next tick player_bind_place hangs it on the player while the hand holds it, and teleport() / the sweep bind it
    // back to this anchor the moment it is thrown, dropped, parked, hidden or pooled. The anchor goes with its copy (a dead copy: here; teardown).
    template<class Read> static void service_held_anchors(std::uintptr_t base,Read& read) {
        if(!player_bind_.load(std::memory_order_relaxed)) return;
        for(auto& an:anchors_) if(an.copy && !alive_entity(base,read,an.copy,an.copy_id)) {
            if(alive_entity(base,read,an.anchor,an.anchor_id)) remove_entity(base,an.anchor);
            an={};
        }
        for(unsigned side=0;side<2;++side) {
            const auto& h=held_[side];
            if(h.pe<0 || !h.shown || !h.have_cmd || h.pe>=static_cast<int>(pool_.size())) continue;
            const auto& pe=pool_[h.pe];
            if(!pe.ent || !pe.def || !alive_entity(base,read,pe.ent,pe.id)) continue;
            const auto kind=held_copy::kind_of(pe.def);
            const bool real=(kind==held_copy::Kind::pistol || kind==held_copy::Kind::crossbow) && own_weapon(base,read,pe.ent,kind)!=0;
            bool forearm=false;
            if constexpr(game_traits::ranged_player_weapon_is_voltaic) forearm=game_traits::voltaic_copy_def && !std::strcmp(pe.def,game_traits::voltaic_copy_def);
            if(!held_anchor_wanted(true,real,forearm,true,std::strstr(pe.def,"midnight")!=nullptr)) continue;
            anchor_keep(base,read,pe.ent,pe.id,h.cmd,false);
        }
    }
    inline static std::atomic<std::uintptr_t> fn_want_{};inline static std::atomic<std::uintptr_t> fn_show_{};inline static std::uint64_t fn_show_at_{};inline static std::uintptr_t fn_forced_{};inline static std::uint32_t fn_forced_id_{};inline static std::uintptr_t fn_hidden_{};inline static std::uint32_t fn_hidden_id_{};
    inline static std::uint64_t fn_failed_until_{};
public:
    // Out of gameplay (cutscene, menu, load): the forearm gun the mod un-hid is hidden again; the engine keeps it hidden by default.
    template<class Read> static void restore_forced(std::uintptr_t base,Read& read) {
        if constexpr(!game_traits::ranged_player_weapon_is_voltaic) {(void)base;(void)read;return;}
        else {
            if(!fn_forced_) return;
            CrashOperation operation("native forearm gun restore");
            if(alive_entity(base,read,fn_forced_,fn_forced_id_) && !(rig::value<std::uint8_t>(read,fn_forced_+game_traits::entity_flags_offset).value_or(1)&1u) &&
               visible(base,read,fn_forced_,false)) ++forearm_native_unforced;
            fn_forced_=0;fn_forced_id_=0;fn_show_at_=0;
        }
    }
private:
    template<class Read> static void service_forearm_native(std::uintptr_t base,Read& read) {
        if constexpr(!game_traits::ranged_player_weapon_is_voltaic) {(void)base;(void)read;return;}
        else {
            const std::uintptr_t want=fn_want_.load(std::memory_order_relaxed);
            // v1553 (user, DOTO headset v145860: "after taking a mine a second copy of the weapon appeared on the right hand"): no longer wanted hidden
            // is NOT a show. The engine keeps this gun hidden by default; un-hiding it here left the UNEQUIPPED engine gun visible (never tracked as
            // forced), and with slot 1 crossed to the right arm it was drawn on the right forearm beside the copy. forearm_native_show (below) shows it
            // while its forearm carries it and hides it again when it leaves.
            if(fn_hidden_ && fn_hidden_!=want) {fn_hidden_=0;fn_hidden_id_=0;}
            const auto show=fn_show_.load(std::memory_order_relaxed);
            if(fn_forced_ && fn_forced_!=show) {   // review 2026-11-24: no longer named (cutscene, menu, the arm gave it up): the engine's hidden state back
                if(alive_entity(base,read,fn_forced_,fn_forced_id_) && !(rig::value<std::uint8_t>(read,fn_forced_+game_traits::entity_flags_offset).value_or(1)&1u) &&
                   visible(base,read,fn_forced_,false)) ++forearm_native_unforced;
                fn_forced_=0;fn_forced_id_=0;
            }
            if(show && show!=want && GetTickCount64()>=fn_show_at_) {
                fn_show_at_=GetTickCount64()+250;
                const auto sid=rig::value<std::uint32_t>(read,show+game_traits::entity_id_offset);
                if(sid && *sid && alive_entity(base,read,show,*sid) && (rig::value<std::uint8_t>(read,show+game_traits::entity_flags_offset).value_or(0)&1u)) {
                    if(visible(base,read,show,true)) {++forearm_native_forced;fn_forced_=show;fn_forced_id_=*sid;} else ++forearm_native_failed;
                }
            }
            if(!want) return;
            const auto id=rig::value<std::uint32_t>(read,want+game_traits::entity_id_offset);
            if(!id || !alive_entity(base,read,want,*id)) return;
            const auto flags=rig::value<std::uint8_t>(read,want+game_traits::entity_flags_offset);if(!flags) return;
            if(!(*flags&1u)) {   // shown (first time, or the game showed it again)
                if(GetTickCount64()<fn_failed_until_) return;
                if(!visible(base,read,want,false)) {++forearm_native_failed;fn_failed_until_=GetTickCount64()+1000;return;}
                ++forearm_native_hides;
            }
            fn_hidden_=want;fn_hidden_id_=*id;
        }
    }
    // DOTO forearm copies (forearm_copy): whether `side`'s held copy rides the forearm, its offset, and that forearm's feed (as feed()).
    inline static std::array<HeldFeed,2> forearm_feed_{};inline static std::array<bool,2> forearm_on_{};inline static std::array<held_copy::Pose,2> forearm_offset_{};
    static bool forearm_mode(unsigned side,held_copy::Pose& offset) {
        if constexpr(!game_traits::ranged_player_weapon_is_voltaic) {(void)side;(void)offset;return false;}
        else {std::lock_guard<std::mutex> l(feed_m_);if(!forearm_on_[side&1u]) return false;offset=forearm_offset_[side&1u];return true;}
    }
    static bool forearm_feed(unsigned side,held_copy::Pose& pose,held_copy::Motion& speed,double max_age_s,std::optional<Vec3>* root=nullptr) {
        std::lock_guard<std::mutex> l(feed_m_);const auto& f=forearm_feed_[side&1u];
        if(!f.have || std::chrono::duration<double>(std::chrono::steady_clock::now()-f.at).count()>max_age_s) return false;
        pose=f.pose;speed=f.speed;if(root) *root=f.have_root?std::optional<Vec3>{f.root}:std::nullopt;return true;
    }
    // A copy whose entity is not presented (+0xd0 bit1) is presented alone (the engine's present + the model's own, no bound children). Game thread.
    static bool present_alone(std::uintptr_t base,std::uintptr_t ent) {
        __try {
            if((*reinterpret_cast<const volatile std::uint8_t*>(ent+0xd0)&3u)!=2u) return false;   // presented already, or hidden on purpose
            present_one(base,ent);return true;
        } __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
    // The player's body model origin (model+0x1860, as render_player_root reads it on the render thread).
    // yaw (optional): the frame's yaw (+0x186c rows) minus NativeTurning's head-follow total: the heading the camera is placed with (BodyAnchor).
    template<class Read> static std::optional<Vec3> player_root(std::uintptr_t base,Read& read,double* yaw=nullptr) {
        const auto p=player(base,read);const auto model=p?rig::value<std::uintptr_t>(read,p+0xf0):std::nullopt;std::array<float,12> o{};
        if(!model || !rig::pointer(*model) || !read(*model+0x1860,o.data(),yaw?sizeof(o):12)) return std::nullopt;
        if(yaw) *yaw=held_copy::frame_yaw(held_copy::from_rows(o.data(),o.data()+3))-follow_rad_.load(std::memory_order_relaxed);
        return Vec3{o[0],o[1],o[2]};
    }
    static void remove_entity(std::uintptr_t base,std::uintptr_t e) { // the removal pinned in verify(): killEntity's remove event
        reinterpret_cast<void (__fastcall*)(std::uintptr_t,std::uintptr_t,int)>(base+0x883f60)(e,base+0x39a6f30,0);
    }
    // name_at: +0x48 (what every caller so far reads: Fable 5.2 found it is the INHERIT parent's name, e.g. ".../ply_sword/ply_sword" for both of
    // Billie's blades) or +0x8, the decl's own name (the decl manager's lookup compares it there: D2 0x1dfbe / DOTO 0x1eafe, then stricmp)
    template<class Read> static std::string entity_decl_name(Read& read,std::uintptr_t e,std::uintptr_t name_at=0x48) {
        const auto decl=rig::value<std::uintptr_t>(read,e+0x2e8);const auto name=decl?rig::value<std::uintptr_t>(read,*decl+name_at):std::nullopt;
        std::array<char,96> text{};
        if(!name || !rig::pointer(*name) || !read(*name,text.data(),text.size()-1)) return {};
        std::string n(text.data());for(auto& c:n) c=static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return n;
    }
    // A weapon entity's kind by its components (entity+0x268, as the player's): 0 pistol, 1 crossbow, -1 neither or unreadable.
    template<class Read> static int weapon_kind(std::uintptr_t base,Read& read,std::uintptr_t entity) {
        const auto comps=rig::list(read,entity+0x268,4096);if(!comps) return -1;
        for(unsigned i=0;i<comps->packed_count && i<64;++i) {
            const auto c=rig::value<std::uintptr_t>(read,comps->data+i*8ull);if(!c || !*c) continue;
            if(rig::typed(read,base,*c,0x1b53f58)) return 0;  // arkCpntWeaponGun
            if(rig::typed(read,base,*c,0x1b9cbf8)) return 1;  // arkCpntWeaponCrossbow
        }
        return -1;
    }
    // v1105: the kind of the EQUIPPED component of an inventory item record, through the path the left-weapon socket receipts use
    // (src/native_left_weapon_socket.hpp:104-107): the record names its component (+0x10) and declaration (+0x18), and the component
    // matches the exe's arkCpntWeaponGun / arkCpntWeaponCrossbow vtable together with that class's declaration vtable. The vtable RVAs
    // are the ones proved against Dishonored2.exe on disk (artifacts/round5/weapon-rtti.txt: the gun's CompleteObjectLocator at RVA
    // 0x1f9ac38 names vtable RVA 0x1b53f58, the crossbow's 0x1fbfe28 names 0x1b9cbf8, both from RTTI TypeDescriptor .?AVarkCpnt...).
    // This is the item's own component, not a scan of the entity's list: the list may hold several components and the scan skipped the
    // declaration check the game's own equip path uses. -1 = not a gun/crossbow (or unreadable).
    template<class Read> static int item_kind(std::uintptr_t base,Read& read,std::uintptr_t item) {
        if(!item) return -1;
        const auto component=rig::value<std::uintptr_t>(read,item+0x10);
        const auto declaration=rig::value<std::uintptr_t>(read,item+0x18);
        if(!component || !declaration || !rig::pointer(*component) || !rig::pointer(*declaration)) return -1;
        if(rig::typed(read,base,*component,0x1b53f58) && rig::typed(read,base,*declaration,0x1b53e18)) return 0;  // arkCpntWeaponGun + its decl
        if(rig::typed(read,base,*component,0x1b9cbf8) && rig::typed(read,base,*declaration,0x1b9cab8)) return 1;  // arkCpntWeaponCrossbow + its decl
        return -1;
    }
    // The item in an inventory slot (+0x68 sword, +0x70 the other hand; item+8 = its weapon entity's id) and the copy def it gets. false = unreadable
    // this time (keep the state); true with cand 0 = the slot is empty.
    template<class Read> static bool mirror_lookup(std::uintptr_t base,Read& read,unsigned slot,HeldSlot& s) {
        s.cand=0;s.cand_id=0;s.cand_def=HeldSlot::none;
        const auto arms=rig::player_arms(read,base);if(!arms) return false;
        const auto inventory=rig::value<std::uintptr_t>(read,(*arms)[0].body+0x60);
        if(!inventory || !rig::typed(read,base,*inventory,0x1b9a878) || rig::value<std::uintptr_t>(read,*inventory+0x10)!=(*arms)[0].player) return false;
        const auto item=rig::value<std::uintptr_t>(read,*inventory+0x68+slot*8ull);if(!item) return false;
        if(!*item) return true;
        const auto id=rig::pointer(*item)?rig::value<std::uint32_t>(read,*item+8):std::nullopt;
        if(!id || *id==0x3fff0010 || (*id>>16)>=0x3fff) return false;
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
        const auto entity=game?rig::value<std::uintptr_t>(read,*game+0x3130b0+(*id>>16)*8ull):std::nullopt;
        if(!entity || !alive_entity(base,read,*entity,*id)) return false;
        s.cand=*entity;s.cand_id=*id;
        if(slot==0) {s.cand_def=0;return true;}
        const auto name=entity_decl_name(read,*entity);
        // v762: the kind by the weapon's own component (RTTI arkCpntWeaponGun / arkCpntWeaponCrossbow). The decl-name read never matched live
        // (headset v761: gun_item_frames 0, all 20 native gun drops refused, copies never measured), so the name is only a fallback.
        const int by_component=weapon_kind(base,read,*entity);
        const bool crossbow=by_component==1 || (by_component<0 && name.find("crossbow")!=std::string::npos),
            gun=by_component==0 || (by_component<0 && (name.find("gun")!=std::string::npos || name.find("pistol")!=std::string::npos));
        if(!crossbow && !gun) return true; // grenades, mines, razors, powers, the Heart: no copy def, they stay native
        const bool emily=name.find("emily")!=std::string::npos || (name.find("corvo")==std::string::npos && emily_==1);
        s.cand_def=1+(emily?2u:0u)+(crossbow?1u:0u);return true;
    }
    // The slot's copy goes out of sight (or is removed) and the native weapon is shown again, but only if it is the equipped item: a holstered
    // weapon is the engine's to show (owed: shown the moment it is equipped again, in case the engine never hid it itself).
    template<class Read> static void mirror_release(std::uintptr_t base,Read& read,unsigned slot,bool remove=false) {
        auto& s=mirror_slots_[slot];
        if(s.def<copies_.size()) {auto& c=copies_[s.def];
            if(c.ent) {const bool live=alive_entity(base,read,c.ent,c.id);
                clear_copy_draw(c.ent);   // v1101: no copy is drawn by this hand any more
                if(remove) mirror_anchor_remove(base,read,c.ent,c.id);else player_unbind_copy(base,read,c.ent);   // v1595
                if(live && remove) remove_entity(base,c.ent);
                else if(live && c.shown) visible(base,read,c.ent,false);
                if(!live || remove) c={};else c.shown=false;}}
        if(s.we_hid && s.native && alive_entity(base,read,s.native,s.native_id)) {
            HeldSlot probe;
            if(mirror_lookup(base,read,slot,probe) && probe.cand==s.native) {if(visible(base,read,s.native,true)) ++mirror_restores;}
            else {s.owed=s.native;s.owed_id=s.native_id;}
        }
        s.drop();
    }
    template<class Read> static void mirror_owed(std::uintptr_t base,Read& read,unsigned slot,std::uint64_t now) {
        auto& s=mirror_slots_[slot];if(!s.owed || now-s.owed_looked<20) return;
        s.owed_looked=now;
        if(!alive_entity(base,read,s.owed,s.owed_id)) {s.owed=0;return;}
        HeldSlot probe;if(!mirror_lookup(base,read,slot,probe) || probe.cand!=s.owed) return; // not equipped yet
        const auto flags=rig::value<std::uint8_t>(read,s.owed+0xd0);
        if(flags && (*flags&1) && visible(base,read,s.owed,true)) ++mirror_restores;
        s.owed=0;
    }
    template<class Read> static void service_mirror(std::uintptr_t base,Read& read) {
        const bool want=mirrored_.load(std::memory_order_relaxed),clear=clear_req_.exchange(false,std::memory_order_relaxed);
        if(!want && !mirror_live_ && !clear) return; // knob off: nothing below runs and nothing is touched
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
        if(!game || *game!=mirror_game_) { // a new level or session: every pointer is dead, call nothing
            for(auto& s:mirror_slots_) s={};
            for(const auto& c:copies_) if(c.ent) for(auto& an:anchors_) if(an.copy==c.ent && an.copy_id==c.id) an={};   // v1595: dead with their copies
            copies_={};clear_copy_draw();mirror_game_=game?*game:0;mirror_live_=false;mirror_bits=0;
            if(!game) return;
        }
        const auto now=GetTickCount64();
        if(clear) {
            for(unsigned slot=0;slot<2;++slot) mirror_release(base,read,slot,true);
            for(auto& c:copies_) {mirror_anchor_remove(base,read,c.ent,c.id);if(c.ent && alive_entity(base,read,c.ent,c.id)) remove_entity(base,c.ent);c={};}
        } else for(unsigned slot=0;slot<2;++slot) {mirror_owed(base,read,slot,now);mirror_slot(base,read,slot,want,now);}
        bool live=false;unsigned bits=0;
        for(unsigned slot=0;slot<2;++slot) {const auto& s=mirror_slots_[slot];
            live=live || s.native || s.owed;if(s.locked) bits|=1u<<slot;if(s.def<copies_.size() && copies_[s.def].shown) bits|=4u<<slot;}
        mirror_live_=live;mirror_bits=bits;
        mirror_anchor_sweep(base,read);   // v1595
    }
    template<class Read> static void mirror_slot(std::uintptr_t base,Read& read,unsigned slot,bool want,std::uint64_t now) {
        auto& s=mirror_slots_[slot];
        if(!want) {if(s.native) mirror_release(base,read,slot);return;}
        if(now-s.looked>=20) {s.looked=now;s.cand_ok=mirror_lookup(base,read,slot,s);}
        if(s.cand_ok) {
            const bool dropped=slot==0 && copy_ && shown_; // the dropped sword lies in the world (a different entity): no held sword copy meanwhile
            const bool usable=!dropped && s.cand && s.cand_def!=HeldSlot::none && s.cand_id!=s.fail_id;
            if(s.native && (!usable || s.cand_id!=s.native_id)) mirror_release(base,read,slot);
            if(!usable) return;
            if(!s.native) {s.native=s.cand;s.native_id=s.cand_id;s.def=s.cand_def;if(s.owed==s.cand) s.owed=0;}
        }
        if(!s.native) return;
        if(!alive_entity(base,read,s.native,s.native_id)) {s.drop();return;}
        const unsigned native_side=slot==0?1u:0u,other_side=1u-native_side;
        const auto flags=rig::value<std::uint8_t>(read,s.native+0xd0);if(!flags) return;
        bool native_hidden=(*flags&1)!=0;
        held_copy::Pose hand{};held_copy::Motion speed{};
        // v816 (user, headset v815: "a pistol picked up into the hand appears with a noticeable delay"): a gun's grip is the kind's last measured one at once; the 12 still samples
        // below (a hand nearly still for 0.25 s, the native gun meanwhile on the wrong arm) are only the first time. The sword keeps measuring (v775).
        if(!s.locked && s.def!=0 && s.def<mirror_def_names.size())
            if(const auto& k=kind_offset_[static_cast<unsigned>(held_copy::kind_of(mirror_def_names[s.def]))&3u];k.have) {
                s.side=native_side;s.offset.value=held_copy::offset_for(k.offset,k.side,native_side);s.offset.have=true;s.offset.stable=12;s.locked=true;++mirror_fast;}
        if(!s.locked) { // measure: the native weapon rides its own arm at its own controller; sample only while that hand is nearly still
            if(native_hidden || !feed(native_side,hand,speed,.1) || speed.linear>.3 || speed.angular>2) return;
            const auto model=rig::value<std::uintptr_t>(read,s.native+0xf0);
            std::array<float,12> frame{}; // model+0x1860 origin[3], +0x186c rows forward/left/up (the frame the barrel aim reads)
            if(!model || !rig::pointer(*model) || !rig::typed(read,base,*model,0x1b0d628) || !read(*model+0x1860,frame.data(),sizeof(frame))) return;
            s.side=native_side;if(s.offset.add(held_copy::to_local(hand,held_copy::from_rows(frame.data(),frame.data()+3)))) ++mirror_measured;
            if(s.offset.ready()) {
                s.locked=true;const auto& p=s.offset.value.position;
                mirror_offset[slot*3]=static_cast<float>(p.x);mirror_offset[slot*3+1]=static_cast<float>(p.y);mirror_offset[slot*3+2]=static_cast<float>(p.z);
            }
            return;
        }
        auto& c=copies_[s.def];
        if(c.ent && !alive_entity(base,read,c.ent,c.id)) c={};
        if(!native_hidden) { // hidden before the copy shows; and again whenever the game shows it
            if(!visible(base,read,s.native,false)) {s.fail_id=s.native_id;++mirror_failed;mirror_release(base,read,slot);return;}
            s.we_hid=true;++mirror_hides;
        }
        held_copy::Pose out{};
        const bool placed=s.we_hid && feed(other_side,hand,speed,.25) && held_copy::target(hand,s.offset.value,out); // hidden by the engine alone: no stand-in
        if(!placed) {player_unbind_copy(base,read,c.ent);if(c.ent && c.shown && visible(base,read,c.ent,false)) c.shown=false;clear_copy_draw(c.ent);return;}
        std::array<float,3> pos{float(out.position.x),float(out.position.y),float(out.position.z)};std::array<float,9> axis{};
        for(unsigned i=0;i<3;++i) {axis[i*3]=float(out.basis[i].x);axis[i*3+1]=float(out.basis[i].y);axis[i*3+2]=float(out.basis[i].z);}
        if(!c.ent) {
            c.ent=spawn_def(base,read,mirror_def_names[s.def],pos.data(),axis.data());
            c.id=c.ent?rig::value<std::uint32_t>(read,c.ent+0xa8).value_or(0):0;c.shown=c.ent!=0;
            if(!c.ent || !alive_entity(base,read,c.ent,c.id)) {c={};s.fail_id=s.native_id;++mirror_failed;mirror_release(base,read,slot);return;} // no copy: the weapon stays native
            ++mirror_spawned;
        } else {
            if(!player_bind_place(base,read,c.ent,out,pos,axis)) teleport<Read>(base,c.ent,pos,axis);   // v1595: on the player when it has an anchor (knob off / none: the teleport)
            ++mirror_teleports;
            if(!c.shown && visible(base,read,c.ent,true)) c.shown=true; // moved first, then shown: no frame at the old place
        }
        if(s.def==0) match_player_model(base,read,c.ent,s.native,c.model);   // v145835: the mirrored blade is the player's own
        if(s.have_cmd && speed.linear<.05) { // diagnostics: where the engine drew the copy's model vs where it was told (constant = frame offset)
            std::array<float,3> at{};const auto model=rig::value<std::uintptr_t>(read,c.ent+0xf0);
            if(model && rig::pointer(*model) && read(*model+0x1860,at.data(),sizeof(at)))
                mirror_err_mm=static_cast<float>(length(Vec3{at[0],at[1],at[2]}-s.cmd.position)*1000);
        }
        s.cmd=out;s.have_cmd=true;
        {   // v1595: a shown model-only mirror copy gets its anchor (a real one has service_anchors'); from the next pass it rides the player
            const char* def=mirror_def_names[s.def];const auto kind=held_copy::kind_of(def);
            const bool real=(kind==held_copy::Kind::pistol || kind==held_copy::Kind::crossbow) && own_weapon(base,read,c.ent,kind)!=0;
            if(mirror_anchor_wanted(c.shown,true,real,player_bind_.load(std::memory_order_relaxed),std::strstr(def,"midnight")!=nullptr)) anchor_keep(base,read,c.ent,c.id,out,true);
        }
        note_copy_draw(other_side,c.ent,c.id,hand,held_copy::mirror(s.offset.value),2);   // v1101/v1106: the read and the exact mirrored offset
    }
public:
    // ---- Dual wield, row A (docs/dual-wield-two-hands-plan.md; artifacts/claude/dual-wield/fleet/A-gun-copies.md) ----
    // dual_wield(bool): any thread, every control frame (the lead). Off = nothing below runs and nothing is touched; turning it off removes what it made.
    // gun_drop / gun_pickup (Request ops, game thread): a gun in the left slot leaves the hand at once (EquipChange 64, code 0x20, as the sword's drop on 53)
    //   and a flown copy of its *_midnight.def (the hip clone's def) takes its place in the world; the mod flies it like the dropped sword (SwordFlight).
    //   Op::gun_drop with decl == nullptr drops the native slot-1 gun (pos/axis only a fallback: the pose is taken from where the gun is drawn);
    //   with decl == a def name (a mod-owned copy, e.g. a guard pistol) nothing native changes: that def's copy is thrown from the pose of this side's held copy.
    //   Op::gun_pickup takes the lying copy nearest r.pos: a native one comes back into slot 1 (through the hip lease when r.manual_generation was reserved with
    //   reserve_hip, else/after a refusal as the wheel equips it), a mod-owned one just disappears (the caller held_copy()s it next).
    //   A copy lying > 30 s or > 12 m from the player returns to the hip by itself; a native gun drawn again meanwhile (wheel) calls its copy back.
    // held_copy(side, def): any thread, every frame the caller wants it: a copy of that entity def is shown at that hand (pose = hand_pose(side) * grip offset),
    //   nullptr = none. A def that fails to spawn shows nothing and counts in held_failed (it is not retried until the def changes).
    using GunCopy=GunCopyInfo;
    static void dual_wield(bool on) noexcept {dual_wield_.store(on,std::memory_order_relaxed);if(!on) NativeRangedFire::ungate_copy_fire();}   // v1117: the stop path removes the copy WEAPON_FIRE gate
    // The native weapons ride the other hands (the lead's attachment cross while mirrored): grip offsets are measured at the hand they ride.
    static void native_rides_other(bool on) noexcept {ride_other_.store(on,std::memory_order_relaxed);}
    inline static std::atomic<std::uint64_t> slot1_restores{};
    static std::int32_t slot1_count() noexcept {return slot1_count_.load(std::memory_order_relaxed);}   // Task 7: the slot-1 item's inventory count (50 ms look), -1 none/unknown
    static bool dual_wield() noexcept {return dual_wield_.load(std::memory_order_relaxed);}
    static GunCopy gun_copy(unsigned index=0) {std::lock_guard<std::mutex> l(m_);return published_guns_[index&1u];}
    static std::array<GunCopy,2> gun_copies() {std::lock_guard<std::mutex> l(m_);return published_guns_;}
    // The first present lying native gun (the one a GunGrip pickup is for), else an empty GunCopy.
    static GunCopy gun_copy_native() {std::lock_guard<std::mutex> l(m_);for(const auto& g:published_guns_) if(g.present && g.native) return g;return {};}
    static void held_copy(unsigned side,const char* def_name) {held_want_[side&1u].store(def_name && *def_name?intern(def_name):nullptr,std::memory_order_relaxed);}
    // The held copy's current world frame (its model's row 0 is the barrel/blade forward; position = the model origin), nothing while it is not shown.
    static std::optional<WorldTrackedPose> held_copy_pose(unsigned side) {
        std::lock_guard<std::mutex> l(feed_m_);const auto& p=held_pub_[side&1u];
        if(!p.valid || steady_ms()-p.tick>250) return std::nullopt;
        return p.pose;
    }
    // v1101: the copy this hand draws (mirror copy or mod-owned held copy), for the weapon placement's publisher. Any thread.
    static CopyDraw copy_draw(unsigned side) noexcept {
        if(side>1) return {};
        std::lock_guard<std::mutex> l(feed_m_);
        return copy_draw_[side];
    }
    // v1645: a weapon entity's decl's own name (lower case; DOTO's blades: .../ply_billie_assassinsword01.def, .../ply_billie_knife01.def)
    template<class Read> static std::string decl_own_name(Read& read,std::uintptr_t entity) {return entity_decl_name(read,entity,0x8);}
    // v1104: the slot-1 item's component type as the grip-clip table keys it (1 pistol, 2 crossbow, 0 other/unknown). The decl names
    // do not carry the kind (the dual-wield notes), so this is the same arkCpntWeaponGun / arkCpntWeaponCrossbow test the copy code uses.
    template<class Read> static int weapon_type(std::uintptr_t base,Read& read,std::uintptr_t entity) {
        const int kind=weapon_kind(base,read,entity);
        return kind==0?1:kind==1?2:0;
    }
    // v1105: the type of the item record itself (grip_clips::Type: 1 pistol, 2 crossbow, 0 other/unknown), from the same verified
    // component+declaration pair as the game's equip path. This is what dxgi_probe reads from the hand-state snapshot, so the type
    // cannot go to 0 just because a second player-graph walk on another thread failed (the v1012 status stayed [0,0]).
    template<class Read> static int item_type(std::uintptr_t base,Read& read,std::uintptr_t item) {
        const int kind=item_kind(base,read,item);
        if(kind>=0) return kind==0?1:2;
        // v1106: the item record's pair is the primary path (the game's own equip path). If it does not type this frame (a stale record
        // during an equip/load, or an item whose declaration is not the class vtable), fall back to the weapon ENTITY's component list,
        // the round-4 path that the barrel aim already uses live. It is a union test (a component of the right class anywhere in the
        // entity), so it is only a fallback; a record that types is never overridden by it.
        try {
            const auto id=rig::value<std::uint32_t>(read,item+8);
            if(!id || *id==0x3fff0010 || (*id>>16)>=0x3fff) return 0;
            const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
            if(!game || !*game) return 0;
            const auto entity=rig::value<std::uintptr_t>(read,*game+0x3130b0+(*id>>16)*8ull);
            if(!entity || !rig::pointer(*entity)) return 0;
            const int by_entity=weapon_kind(base,read,*entity);
            return by_entity==0?1:by_entity==1?2:0;
        } catch(...) {return 0;}
    }
    template<class Read> static int slot1_type(std::uintptr_t base,Read& read) {
        const auto arms=rig::player_arms(read,base);if(!arms) return 0;
        const auto inventory=rig::value<std::uintptr_t>(read,(*arms)[0].body+0x60);if(!inventory || !*inventory) return 0;
        const auto item=rig::value<std::uintptr_t>(read,*inventory+0x70);if(!item || !*item) return 0;
        return item_type(base,read,*item);
    }
    // v1102: every copy placement (service_mirror, service_held) also reports the exact hand pose it placed from, so the draw-time
    // publisher can correct the copy to the hand its render draws (src/weapon_draw_place.hpp WriteLog).
    using DrawWrite=CopyDrawWrite;
    static void draw_write(DrawWrite sink) noexcept {draw_write_.store(sink,std::memory_order_release);}
    // The held copy's entity and id (the gun that fires from that hand; the game thread re-checks both), {0,0} while it is not shown.
    static std::pair<std::uintptr_t,std::uint32_t> held_copy_entity(unsigned side) {
        std::lock_guard<std::mutex> l(feed_m_);const auto& p=held_pub_[side&1u];
        return p.valid && steady_ms()-p.tick<=250?std::make_pair(p.ent,p.id):std::make_pair<std::uintptr_t,std::uint32_t>(0,0);
    }
    inline static std::atomic<std::uint64_t> gun_catch_claims{},gun_catches_native{},gun_catch_giveups{}; // v1224: native catches claimed during the unequip, completed natively, given up
    inline static std::atomic<std::uint64_t> gun_drops{},gun_drops_native{},gun_pickups{},gun_pickups_explicit{},gun_returns{},gun_redraws{},gun_failed{},gun_spawned{},
        gun_teleports{},gun_flight_frames{},gun_stows{},held_spawned{},held_teleports{},held_failed{},held_hides{},held_measured{},held_carried{},held_rejected{},gun_hits{},bash_hits{},gadget_hits{};
    inline static std::atomic<unsigned> held_bits{}; // 1<<side: a copy is shown there; 4<<side: its offset is measured from the native twin (else the per-kind constant)
    inline static std::atomic<float> last_return_dz{},last_return_age_s{}; // v781: the last lying gun sent back to the hip: its height over the player (m), its age (s)
    static std::string gun_status() {
        const auto lying=gun_copies();std::string l;
        for(unsigned i=0;i<2;++i) {
            const auto& g=lying[i];char b[200];
            if(!g.present) {l+=i?",null":"null";continue;}
            std::snprintf(b,sizeof(b),"%s{\"native\":%d,\"flying\":%d,\"kind\":%u,\"pos\":[%.2f,%.2f,%.2f],\"since\":%llu}",i?",":"",g.native?1:0,g.flying?1:0,g.kind,
                g.pos[0],g.pos[1],g.pos[2],static_cast<unsigned long long>(g.since));
            l+=b;
        }
        std::string failed;{std::lock_guard<std::mutex> lock(feed_m_);failed=held_last_failed_.data();}
        for(auto& c:failed) if(c=='"' || c=='\\' || static_cast<unsigned char>(c)<32) c='?';
        std::string kinds; // the last measured grip per kind (pistol, crossbow, sword): have, side, position, basis rows (sim: the copies' constants)
        for(unsigned i=1;i<4;++i) {const auto& o=kind_offset_[i];const auto& q=o.offset;char kb[300];
            std::snprintf(kb,sizeof(kb),"%s[%d,%u,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f]",i>1?",":"",o.have?1:0,o.side,q.position.x,q.position.y,q.position.z,
                q.basis[0].x,q.basis[0].y,q.basis[0].z,q.basis[1].x,q.basis[1].y,q.basis[1].z,q.basis[2].x,q.basis[2].y,q.basis[2].z);kinds+=kb;}
        std::string events="{\"recv\":[";   // v1118: [native, copy, other] x [200, 201, 202, 203, 204, 205, 242]; hooks: 9 receivers + the key sender (MH_STATUS, -100 bytes)
        for(const auto* what:{"recv","keys"}) {
            if(what[0]=='k') events+="],\"keys\":[";
            for(unsigned c=0;c<3;++c) {events+=c?",[":"[";for(unsigned e=0;e<7;++e) {events+=e?",":"";events+=std::to_string(what[0]=='r'?NativeRangedFire::received(c,e):NativeRangedFire::keys_sent(c,e));}events+="]";}
        }
        events+="],\"sfx\":["+std::to_string(NativeRangedFire::sfx_sent(0))+','+std::to_string(NativeRangedFire::sfx_sent(1))+','+std::to_string(NativeRangedFire::sfx_sent(2));
        events+="],\"hooks\":[";for(unsigned i=0;i<12;++i) {events+=i?",":"";events+=std::to_string(NativeRangedFire::hook_status(i));}
        events+="],\"sounds\":["+std::to_string(NativeRangedFire::sounds(0))+','+std::to_string(NativeRangedFire::sounds(1))+','+std::to_string(NativeRangedFire::sounds(2))+','+std::to_string(NativeRangedFire::sounds(3));
        events+="],\"reg\":["+std::to_string(events_pin_.load())+','+std::to_string(event_adds.load())+','+std::to_string(event_removes.load())+','+std::to_string(event_skips.load())+','+std::to_string(event_faults.load())
            +','+std::to_string(copy_events_[0].added)+','+std::to_string(copy_events_[1].added)+"],\"census\":[";
        for(unsigned i=0;i<6;++i) {events+=i?",":"";events+=std::to_string(handler_census_[i].load());}events+="]}";
        std::string pin;   // v1114: the copy scenes' pinned prologues (scene_pin_rvas order), once read
        if(scene_pin_.load()>=0) for(const auto& p:scene_pin_bytes_) {if(!pin.empty()) pin+=' ';for(const auto c:p) {char h[4];std::snprintf(h,sizeof(h),"%02x",static_cast<unsigned>(c));pin+=h;}}
        char b[4096];
        std::snprintf(b,sizeof(b),"{\"on\":%d,\"catch\":[%llu,%llu,%llu],\"drops\":%llu,\"native_drops\":%llu,\"pickups\":%llu,\"explicit_pickups\":%llu,\"returns\":%llu,\"redraws\":%llu,\"failed\":%llu,"
            "\"spawned\":%llu,\"teleports\":%llu,\"flight_frames\":%llu,\"stows\":%llu,\"lying\":[%s],\"held\":{\"spawned\":%llu,\"teleports\":%llu,\"failed\":%llu,\"hides\":%llu,"
            "\"measured\":%llu,\"rejected\":%llu,\"carried\":%llu,\"step_mm\":%.1f,\"turn_mdeg\":%.0f,\"bits\":%u,\"want\":[%d,%d],\"last_failed\":\"%s\",\"kinds\":[%s]},\"restores\":%llu,\"rides_other\":%d,"
            "\"last_return\":[%.2f,%.1f],\"stuns\":[%llu,%llu,%llu],\"upgrade_parts\":[%llu,%llu,%llu,%llu,%llu,%llu],\"real\":[%llu,%llu,%llu,%llu,%llu],\"parts\":[%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu],"
            "\"scenes\":{\"knob_off\":%d,\"pin\":%d,\"faults\":%llu,\"conds\":%llu,\"late_conds\":%llu,\"stops\":%llu,\"dry\":%llu,\"arm\":[%d,%llu,%llu,%llu,%llu],\"transient\":[%llu,%llu],"
            "\"anim\":[%d,%d,%llu,%llu,%llu,%d,%d],\"events\":%s,\"bytes\":\"%s\"}}",dual_wield()?1:0,static_cast<unsigned long long>(gun_catch_claims.load()),static_cast<unsigned long long>(gun_catches_native.load()),static_cast<unsigned long long>(gun_catch_giveups.load()),
            static_cast<unsigned long long>(gun_drops.load()),static_cast<unsigned long long>(gun_drops_native.load()),static_cast<unsigned long long>(gun_pickups.load()),
            static_cast<unsigned long long>(gun_pickups_explicit.load()),static_cast<unsigned long long>(gun_returns.load()),static_cast<unsigned long long>(gun_redraws.load()),
            static_cast<unsigned long long>(gun_failed.load()),static_cast<unsigned long long>(gun_spawned.load()),static_cast<unsigned long long>(gun_teleports.load()),
            static_cast<unsigned long long>(gun_flight_frames.load()),static_cast<unsigned long long>(gun_stows.load()),l.c_str(),
            static_cast<unsigned long long>(held_spawned.load()),static_cast<unsigned long long>(held_teleports.load()),static_cast<unsigned long long>(held_failed.load()),
            static_cast<unsigned long long>(held_hides.load()),static_cast<unsigned long long>(held_measured.load()),static_cast<unsigned long long>(held_rejected.load()),static_cast<unsigned long long>(held_carried.load()),static_cast<double>(held_step_mm.load()),static_cast<double>(held_turn_mdeg.load()),held_bits.load(),
            held_want_[0].load()?1:0,held_want_[1].load()?1:0,failed.c_str(),kinds.c_str(),static_cast<unsigned long long>(slot1_restores.load()),ride_other_.load()?1:0,
            static_cast<double>(last_return_dz.load()),static_cast<double>(last_return_age_s.load()),
            static_cast<unsigned long long>(gun_hits.load()),static_cast<unsigned long long>(bash_hits.load()),static_cast<unsigned long long>(gadget_hits.load()),
            static_cast<unsigned long long>(upgrade_parts.load()),static_cast<unsigned long long>(upgrade_faults.load()),static_cast<unsigned long long>(upgrade_skips.load()),static_cast<unsigned long long>(upgrade_rebinds.load()),
            static_cast<unsigned long long>(upgrade_anims.load()),static_cast<unsigned long long>(copy_bolts.load()),
            static_cast<unsigned long long>(real_spawned.load()),static_cast<unsigned long long>(real_upgrade_sets.load()),static_cast<unsigned long long>(real_reshows.load()),
            static_cast<unsigned long long>(real_anchors.load()),static_cast<unsigned long long>(real_rebinds.load()),
            static_cast<unsigned long long>(real_parts_near.load()),static_cast<unsigned long long>(real_parts_far.load()),static_cast<unsigned long long>(real_parts_unhid.load()),
            static_cast<unsigned long long>(real_parts_rebound.load()),static_cast<unsigned long long>(real_bolt_far.load()),static_cast<unsigned long long>(children_presented.load()),
            static_cast<unsigned long long>(tree_presents.load()),static_cast<unsigned long long>(tree_present_blocked.load()),static_cast<unsigned long long>(handovers.load()),
            static_cast<unsigned long long>(scene_fire.load()),static_cast<unsigned long long>(scene_reload.load()),static_cast<unsigned long long>(scene_fail.load()),static_cast<unsigned long long>(scene_running.load()),
            scene_knob_.load(),scene_pin_.load(),static_cast<unsigned long long>(scene_faults.load()),static_cast<unsigned long long>(scene_conds.load()),
            static_cast<unsigned long long>(scene_late.load()),static_cast<unsigned long long>(scene_stops.load()),static_cast<unsigned long long>(scene_dry.load()),
            arm_knob_.load(),static_cast<unsigned long long>(arm_spawned.load()),static_cast<unsigned long long>(arm_bound.load()),static_cast<unsigned long long>(arm_failed.load()),static_cast<unsigned long long>(arm_rehides.load()),static_cast<unsigned long long>(transient_marks.load()),static_cast<unsigned long long>(transient_faults.load()),
            anim_knob_.load(),anim_pin_.load(),static_cast<unsigned long long>(anim_resumes.load()),static_cast<unsigned long long>(anim_suspends.load()),static_cast<unsigned long long>(anim_faults.load()),
            anim_seen_[0].load(),anim_seen_[1].load(),events.c_str(),pin.c_str());
        return b;
    }
private:
    inline static std::atomic<bool> dual_wield_{},clear_guns_req_{};
    inline static std::atomic<std::int32_t> slot1_count_{-1};
    inline static std::mutex slot1_name_m_;inline static std::array<char,96> slot1_item_name_{};inline static std::uintptr_t slot1_name_decl_{};   // game thread
public:
    static std::string slot1_item_name() {std::lock_guard<std::mutex> l(slot1_name_m_);return std::string(slot1_item_name_.data());}   // the equipped slot-1 item's inventory decl name ("" none)
private:
    inline static std::atomic<bool> ride_other_{};inline static std::uintptr_t slot1_cur_{},slot1_prev_{};inline static std::uint64_t slot1_looked_{};
    inline static std::array<LyingGun,2> lying_{};inline static bool gun_native_lying_{},guns_live_{};inline static std::uintptr_t guns_game_{};
    inline static std::array<PoolEnt,8> pool_{};inline static std::array<HeldSide,2> held_{};inline static std::array<Adopt,2> adopt_{};inline static std::atomic<std::uint64_t> handovers{};inline static std::array<HeldSlot,2> meas_{};
    inline static std::array<std::atomic<const char*>,2> held_want_{};inline static std::array<HeldPub,2> held_pub_{};inline static std::array<char,96> held_last_failed_{};
    inline static std::array<GunCopy,2> published_guns_{};inline static std::uint64_t guns_player_check_{};inline static float guns_player_[3]{};
    static std::uint64_t steady_ms() {return static_cast<std::uint64_t>(std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count()*1000);}
    static const char* intern(const char* name) { // std::set nodes keep their address: a stable const char* for the life of the process
        static std::mutex mutex;static std::set<std::string,std::less<>> names;
        std::lock_guard<std::mutex> l(mutex);
        const auto found=names.find(std::string_view(name)); // held_copy() is called every frame: no allocation for a name already known
        return (found!=names.end()?found:names.emplace(name).first)->c_str();
    }
    static held_copy::Pose request_pose(const Request& r) {return held_copy::from_rows(r.pos.data(),r.axis.data());}
    template<class Read> static bool pool_alive(std::uintptr_t base,Read& read,int pe) {
        return pe>=0 && pe<static_cast<int>(pool_.size()) && pool_[pe].ent && alive_entity(base,read,pool_[pe].ent,pool_[pe].id);
    }
    // A copy of `def` at (pos, axis), visible: a pooled hidden one is moved there and shown, else a new one is spawned (a full pool removes an idle entry). -1 = failed.
    template<class Read> static int pool_acquire(std::uintptr_t base,Read& read,const char* def,const std::array<float,3>& pos,const std::array<float,9>& axis) {
        if(!def) return -1;
        for(int i=0;i<static_cast<int>(pool_.size());++i) {auto& e=pool_[i];
            if(!e.ent || e.in_use) continue;
            if(!alive_entity(base,read,e.ent,e.id)) {e={};continue;}
            if(std::strcmp(e.def,def)) continue;
            teleport<Read>(base,e.ent,pos,axis);
            if(!e.shown && !visible(base,read,e.ent,true)) return -1;
            e.shown=true;e.in_use=true;return i;
        }
        int slot=-1;
        for(int i=0;i<static_cast<int>(pool_.size());++i) if(!pool_[i].ent) {slot=i;break;}
        if(slot<0) for(int i=0;i<static_cast<int>(pool_.size());++i) if(!pool_[i].in_use) {
            if(alive_entity(base,read,pool_[i].ent,pool_[i].id)) remove_entity(base,pool_[i].ent);
            pool_[i]={};slot=i;break;
        }
        if(slot<0) return -1;
        const auto ent=spawn_def(base,read,def,pos.data(),axis.data());
        const std::uint32_t id=ent?rig::value<std::uint32_t>(read,ent+0xa8).value_or(0):0u;
        if(!ent || !alive_entity(base,read,ent,id)) return -1;
        // v145747 (user, DOTO headset v145746: "the crossbow on the right forearm fires but is not rendered"): DOTO's Voltaic Gun def spawns
        // hidden (flags bit 0, as its blade copy def): shown here, or the copy is placed and fires while never drawn. D2's defs spawn shown.
        if(rig::value<std::uint8_t>(read,ent+game_traits::entity_flags_offset).value_or(0)&1u) {if(!visible(base,read,ent,true)) ++pool_show_failed;else ++pool_shown_hidden;}
        pool_[slot]=PoolEnt{def,ent,id,true,true};++gun_spawned;return slot;
    }
    template<class Read> static void pool_release(std::uintptr_t base,Read& read,int pe) {
        if(pe<0 || pe>=static_cast<int>(pool_.size())) return;
        auto& e=pool_[pe];if(!e.ent) return;
        if(!alive_entity(base,read,e.ent,e.id)) {e={};return;}
        if(e.shown && visible(base,read,e.ent,false)) e.shown=false;
        e.in_use=false;
    }
    template<class Read> static void gun_release(std::uintptr_t base,Read& read,LyingGun& g) {
        pool_release(base,read,g.pe);g=LyingGun{};
        gun_native_lying_=false;for(const auto& o:lying_) gun_native_lying_=gun_native_lying_ || (o.present && o.native);
    }
    // v1533 (user, headset v1532: "putting a new gun on a hip that already carries one should replace the old one, as the belt pouches do"):
    // one gun per hip, the newest wins. The copy parked on that hip goes back (it never left the inventory: a copy is the mod's picture of it).
    inline static std::atomic<std::uint64_t> hip_swaps{};
    template<class Read> static void unpark(std::uintptr_t base,Read& read,unsigned hip) {
        for(auto& o:lying_) if(o.present && !o.native && o.park==static_cast<int>(hip&1u)) {gun_release(base,read,o);++hip_swaps;}
    }
    // The native slot-1 gun (inv+0x70) with its controller memory: entity and def index from the mirror lookup, the item record and the ammo record selected with it.
    struct Slot1 {std::uintptr_t fsm{},inventory{},item{},ammo{},item_decl{},ammo_decl{},entity{};std::uint32_t id{},spawn{};unsigned def{HeldSlot::none};};
    template<class Read> static bool read_slot1(std::uintptr_t base,Read& read,Slot1& s) {
        HeldSlot probe;if(!mirror_lookup(base,read,1,probe) || !probe.cand || probe.cand_def==HeldSlot::none) return false;
        s.entity=probe.cand;s.id=probe.cand_id;s.def=probe.cand_def;
        s.fsm=player_fsm(base,read);if(!s.fsm) return false;
        const auto inventory=rig::value<std::uintptr_t>(read,s.fsm+0x328),controller=rig::value<std::uintptr_t>(read,s.fsm+0x2f8);
        if(!inventory || !*inventory || !rig::typed(read,base,*inventory,0x1b9a878)) return false;
        s.inventory=*inventory;
        const auto item=rig::value<std::uintptr_t>(read,*inventory+0x70);if(!item || !*item) return false;
        s.item=*item;const auto decl=rig::value<std::uintptr_t>(read,*item);const auto spawn=rig::value<std::uint32_t>(read,*item+8);
        if(!decl || !*decl || !spawn || *spawn!=s.id) return false;
        s.item_decl=*decl;s.spawn=*spawn;
        if(controller && *controller && rig::value<std::uintptr_t>(read,*controller+0x190)==s.item) { // the ammo selected with this gun
            const auto ammo=rig::value<std::uintptr_t>(read,*controller+0x198);
            if(ammo && *ammo) {s.ammo=*ammo;s.ammo_decl=rig::value<std::uintptr_t>(read,*ammo).value_or(0);}
        }
        return true;
    }
    // The inventory record (stride 0x38 from +0x38; +0 decl, +8 the weapon entity's id) of a decl: the pointer moves when the list grows.
    template<class Read> static std::uintptr_t find_record(Read& read,std::uintptr_t inventory,std::uintptr_t decl,std::uint32_t spawn) {
        const auto entries=decl?rig::list(read,inventory+0x38,4096):std::nullopt;if(!entries) return 0;
        for(unsigned i=0;i<entries->packed_count;++i) {
            const auto record=entries->data+i*0x38ull;
            if(rig::value<std::uintptr_t>(read,record)==decl && (!spawn || rig::value<std::uint32_t>(read,record+8)==spawn)) return record;
        }
        return 0;
    }
    // The wheel's own equip (7fb350 builds exactly this and requests 64): 835520(params, item record, ammo record, code 0x20 for a gun, requester 0x5b).
    template<class Read> static bool equip_item(std::uintptr_t base,Read& read,std::uintptr_t item,std::uintptr_t ammo,int code=0x20) {
        static const bool pinned=[&]{std::array<unsigned char,16> got{};
            const std::array<unsigned char,16> want{0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83,0xec,0x20,0x8b,0x05,0x00,0xf5,0x15,0x03};
            return read(base+0x835520,got.data(),got.size()) && got==want;}();
        const std::uintptr_t fsm=pinned && item?player_fsm(base,read):0;if(!fsm) return false;
        alignas(16) std::array<unsigned char,0x30> params{};
        reinterpret_cast<void (__fastcall*)(void*,std::uintptr_t,std::uintptr_t,int,int)>(base+0x835520)(params.data(),item,ammo,code,0x5b);
        reinterpret_cast<void (__fastcall*)(std::uintptr_t,int,void*)>(base+0x8024d0)(fsm,64,params.data());
        return true;
    }
    template<class Read> static bool native_frame(std::uintptr_t base,Read& read,std::uintptr_t entity,held_copy::Pose& out) {
        const auto flags=rig::value<std::uint8_t>(read,entity+0xd0);if(!flags || (*flags&1)) return false; // hidden: it is not drawn there
        const auto model=rig::value<std::uintptr_t>(read,entity+0xf0);
        std::array<float,12> frame{};
        if(!model || !rig::pointer(*model) || !rig::typed(read,base,*model,0x1b0d628) || !read(*model+0x1860,frame.data(),sizeof(frame))) return false;
        out=held_copy::from_rows(frame.data(),frame.data()+3);return held_copy::valid(out);
    }
    template<class Read> static bool gun_drop(std::uintptr_t base,Read& read,const Request& r) {
        if(!dual_wield_.load(std::memory_order_relaxed)) return false;
        const char* def=r.decl;const bool native=!def;const unsigned side=r.side&1u;
        held_copy::Pose at=request_pose(r);Slot1 s1{};
        if(native) {
            if(!read_slot1(base,read,s1)) return false; // not a gun/crossbow in the hand
            def=mirror_def_names[s1.def];
            const auto& m=mirror_slots_[1];
            if(m.native==s1.entity && m.have_cmd && m.def<copies_.size() && copies_[m.def].shown) at=m.cmd; // mirrored: the copy is what the player sees in the hand
            else {held_copy::Pose drawn{};if(native_frame(base,read,s1.entity,drawn)) at=drawn;}
        } else if(const auto& h=held_[side];h.pe>=0 && h.have_cmd && pool_alive(base,read,h.pe) && !std::strcmp(pool_[h.pe].def,def)) at=h.cmd; // the held copy leaves from where it is
        if(!held_copy::valid(at)) return false;
        std::array<float,3> pos{float(at.position.x),float(at.position.y),float(at.position.z)};std::array<float,9> axis{};
        for(unsigned i=0;i<3;++i) {axis[i*3]=float(at.basis[i].x);axis[i*3+1]=float(at.basis[i].y);axis[i*3+2]=float(at.basis[i].z);}
        // 2026-11-28 (review): the new copy is secured before the hip's old one is put back, so a failed acquire changes nothing (before, the hip
        // was left empty); the put-back still precedes the choice of a lying slot, which the old copy frees
        const bool reuse=!native && held_[side].pe>=0 && pool_alive(base,read,held_[side].pe) && !std::strcmp(pool_[held_[side].pe].def,def); // v1113: the held entity becomes the lying gun (already at the held pose)
        const int pe=reuse?held_[side].pe:pool_acquire(base,read,def,pos,axis);if(pe<0) return false;
        if(r.park && !native) unpark(base,read,side);   // v1533: this copy takes that hip's place
        int li=-1;for(int i=0;i<2;++i) if(!lying_[i].present) {li=i;break;}
        if(li<0) {li=lying_[0].since<=lying_[1].since?0:1;   // two lie already: the older goes back (a gun parked on a hip only when both are)
            if(lying_[li].park>=0 && lying_[li^1].park<0) li^=1;
            gun_release(base,read,lying_[li]);}
        if(native) {
            if(!equip(base,read,0x20,64)) {pool_release(base,read,pe);return false;}
            auto& c=copies_[s1.def]; // a mirrored copy of this gun in the other hand goes now, not at the mirror's next look
            if(mirror_slots_[1].native==s1.entity && c.ent && c.shown && alive_entity(base,read,c.ent,c.id)) {player_unbind_copy(base,read,c.ent);if(visible(base,read,c.ent,false)) c.shown=false;}   // v1595: off the player first
        } else if(reuse) { // v1214 (headset v1209: a pistol thrown hand to hand stayed drawn in the left hand over every later weapon): the entity leaves this
            // hand without held_hide, so its bookkeeping goes here: a draw note left naming it made the draw-time placement keep drawing the lying gun in this hand
            clear_copy_draw(pool_[pe].ent);held_bits&=~(1u<<side);{std::lock_guard<std::mutex> l(feed_m_);held_pub_[side].valid=false;}
            held_[side]=HeldSide{};++handovers;}
        // v1041: held_want_ is the caller's alone. The drop used to null it, which erased the copy the caller had just asked for in the same hand
        // (a wheel choice or same-item copy that displaced this one: "selected, not shown until I release and squeeze again"); a drop of the
        // copy the hand released has its want cleared by the caller already.
        auto& g=lying_[li];g=LyingGun{};
        g.present=true;g.native=native;g.pe=pe;g.def=pool_[pe].def;g.kind=static_cast<unsigned>(held_copy::kind_of(def));
        g.since=GetTickCount64();g.stow_ms=g.since;g.checked_ms=g.since;g.c.dropped=g.since;
        if(native) {g.item_decl=s1.item_decl;g.ammo_decl=s1.ammo_decl;g.entity=s1.entity;g.item_spawn=s1.spawn;gun_native_lying_=true;++gun_drops_native;}
        auto& f=g.flight;f.pos=at.position;f.vel={r.vel[0],r.vel[1],r.vel[2]};f.axis={at.basis[0],at.basis[1],at.basis[2]};
        const auto sidev=cross(f.vel,Vec3{0,0,1});const double speed=length(f.vel);
        if(speed>4 && length(sidev)>1e-3) {f.spin_axis=sidev*(1/length(sidev));f.spin=-std::min(speed*1.6,16.);} // tumbles end over end, as the sword
        f.flying=true;QueryPerformanceCounter(&g.qpc);
        if(r.park && !native) {g.park=static_cast<int>(side);f.flying=false;f.vel={};f.spin=0;++parks;}   // onto this hand's hip: held there by park_place
        ++gun_drops;return true;
    }
    template<class Read> static void service_belt(std::uintptr_t base,Read& read) {
        const bool clear=clear_belt_req_.exchange(false,std::memory_order_relaxed);   // session stop: both go
        for(unsigned s=0;s<2;++s) service_belt_side(base,read,s,clear);
    }
    template<class Read> static void service_belt_side(std::uintptr_t base,Read& read,unsigned s,bool clear) {
        const char* def{};std::uint64_t tick{};Park p{};const int place=static_cast<int>(2+s);const std::array<float,6>* bounds{};
        {std::lock_guard<std::mutex> l(m_);def=belt_want_def_[s];bounds=belt_want_bounds_[s];tick=belt_want_tick_[s];p=park_pose_[2+s];}
        const auto now=GetTickCount64();
        const bool want_fresh=tick && now>=tick && now-tick<=250,pose_fresh=p.tick && now>=p.tick && now-p.tick<=250;
        const bool want=def && want_fresh && pose_fresh;
        belt_svc_why[!def?1:!want_fresh?2:!pose_fresh?3:0].fetch_add(1,std::memory_order_relaxed);   // v1515
        auto& b=belts_[s];
        struct Publish {const Belt& b;unsigned s;~Publish() {belt_entity[s].store(b.ent,std::memory_order_relaxed);}} publish{b,s};
        if(clear) {if(b.ent && alive_entity(base,read,b.ent,b.id)) remove_entity(base,b.ent);b=Belt{};std::lock_guard<std::mutex> l(m_);belt_draw_[s]=BeltDraw{};return;}
        if(b.ent && !alive_entity(base,read,b.ent,b.id)) {   // gone without us: a new level, or the game looted it (the caller checks the count)
            const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);if(game && *game==b.game) belt_lost[s].store(true);
            b=Belt{};}
        if(b.ent && want && b.def!=def) {remove_entity(base,b.ent);b=Belt{};}   // another kind: a new stand-in
        {std::lock_guard<std::mutex> l(m_);belt_draw_[s]=want && b.ent && b.shown?BeltDraw{b.ent,b.id,b.place,bounds}:BeltDraw{};}
        if(!want) {if(b.ent && b.shown && visible(base,read,b.ent,false)) b.shown=false;return;}
        const auto pose=body_place(p);if(!pose) return;
        std::array<float,3> pos{};std::array<float,9> axis{};pose_arrays(bounds?held_copy::rest_on_body(*pose,*bounds):*pose,pos,axis);
        if(!b.ent) {
            // v1530 (user: "white outline on belt items"; Fable 5.2): the kind's pickup def drew the game's passive pickup outline (its custom
            // pickup material: outlineable + passiveoutline, drawn whatever the entity's focus). The stand-in is now the inert grenade attachment
            // (a plain idEntity, no components, no custom material) given the kind's own model by name (def = the belt table's model)
            const std::uintptr_t ent=spawn_def(base,read,belt_stand_in_def,pos.data(),axis.data(),false);if(!ent) {++belt_faults;return;}
            b=Belt{def,place,ent,rig::value<std::uint32_t>(read,ent+0xa8).value_or(0),true,rig::value<std::uintptr_t>(read,base+0x39a5290).value_or(0)};++belt_spawns;
            if(!set_model(base,read,ent,def)) ++belt_model_refused;   // the attachment's own grenade shows instead
        }
        if(!b.shown) {if(!visible(base,read,b.ent,true)) return;b.shown=true;}
        teleport<Read>(base,b.ent,pos,axis);b.place=place;++belt_places;
    }
    // The parked copy at its hip's latest pose, shifted by the player's root motion since that pose was built (< 1 m: no teleport carry).
    template<class Read> static void park_place(std::uintptr_t base,Read& read,LyingGun& g) {
        (void)read;   // the body carry was read once this tick (body_carry_tick)
        Park p{};{std::lock_guard<std::mutex> l(m_);p=park_pose_[static_cast<unsigned>(g.park)&1u];}
        if(!p.tick || GetTickCount64()-p.tick>250 || g.pe<0 || g.pe>=static_cast<int>(pool_.size()) || !pool_[g.pe].ent) return;
        const auto pose=body_place(p);if(!pose) return;   // 2026-11-27: with this tick's predicted step and turn (was the root shift only: a step behind)
        std::array<float,3> pos{};std::array<float,9> axis{};pose_arrays(*pose,pos,axis);
        teleport<Read>(base,pool_[g.pe].ent,pos,axis);++parks_placed;
        g.flight.pos=pose->position;
        for(unsigned i=0;i<3;++i) g.flight.axis[i]=pose->basis[i];
    }
    template<class Read> static bool gun_take_native(std::uintptr_t base,Read& read,const LyingGun& g,const Request& r,NativeManualEquipRuntime& manual) {
        Slot1 now{};
        if(read_slot1(base,read,now) && now.entity==g.entity) return true; // already back in the hand (the wheel drew it; gun_pickup claims a gun whose unequip never finished)
        if(r.manual_generation && service_gun_draw(base,read,r,manual)) return true; // the hip draw's lease: the remembered item is this gun
        return equip_lying(base,read,g);
    }
    template<class Read> static bool equip_lying(std::uintptr_t base,Read& read,const LyingGun& g) { // the lying native gun's inventory record, equipped as the wheel does
        const auto fsm=player_fsm(base,read);if(!fsm) return false;
        const auto inventory=rig::value<std::uintptr_t>(read,fsm+0x328);if(!inventory || !*inventory) return false;
        const auto item=find_record(read,*inventory,g.item_decl,g.item_spawn);if(!item) return false;
        const auto ammo=g.ammo_decl?find_record(read,*inventory,g.ammo_decl,0):0;
        if(!equip_item(base,read,item,ammo)) return false;
        ++gun_pickups_explicit;return true;
    }
    template<class Read> static bool gun_pickup(std::uintptr_t base,Read& read,const Request& r,NativeManualEquipRuntime& manual) {
        if(!dual_wield_.load(std::memory_order_relaxed)) return false;
        Vec3 pos[2]{};bool present[2]{};
        // r.decl set = a mod-owned copy's pickup, else the native gun's; either within reach of the hand (review: no cross-picking, no 1e9 reach).
        // as_copy: whichever lies nearest, taken as the hand's mod-owned copy (a native one stays in the inventory, unequipped).
        for(unsigned i=0;i<2;++i) {present[i]=lying_[i].present && lying_[i].c.claim<0 && (r.as_copy || lying_[i].native==(r.decl==nullptr));pos[i]=lying_[i].flight.pos;}
        const int i=held_copy::nearest(pos,present,2,Vec3{r.pos[0],r.pos[1],r.pos[2]},.6);if(i<0) return false;
        auto& g=lying_[i];
        if(g.native && !r.as_copy) {
            // v1224: caught while the engine still unequips it (slot 1 shows this very gun): claimed, finished by service_lying (gun_catch::Lying)
            Slot1 s1{};const bool in_slot=read_slot1(base,read,s1) && s1.entity==g.entity;
            if(!in_slot) g.c.left_slot=true;
            if(!g.c.left_slot) {g.c.claim_for(r.side,GetTickCount64());g.flight.flying=false;++gun_catch_claims;++gun_pickups;return true;}
            if(!gun_take_native(base,read,g,r,manual)) return false;
        }
        if((r.as_copy || r.decl) && pool_alive(base,read,g.pe)) { // v1113: the entity stays shown and in_use; service_held hands it to the hand's copy
            auto& a=adopt_[r.side&1u];if(a.pe>=0) pool_release(base,read,a.pe);
            a=Adopt{g.pe,pool_[g.pe].def,GetTickCount64()};g=LyingGun{};
            gun_native_lying_=false;for(const auto& o:lying_) gun_native_lying_=gun_native_lying_ || (o.present && o.native);
        } else gun_release(base,read,g);
        ++gun_pickups;return true;
    }
    // One lying gun per game tick: flight, then the stow / redraw / return rules.
    template<class Read> static void gun_fly(std::uintptr_t base,Read& read,LyingGun& g) {
        static const bool trace_ok=NativeWorldTrace::verify(base,read);
        LARGE_INTEGER qpc{},freq{};QueryPerformanceCounter(&qpc);QueryPerformanceFrequency(&freq);
        const double dt=std::min(static_cast<double>(qpc.QuadPart-g.qpc.QuadPart)/static_cast<double>(freq.QuadPart),.05);
        if(dt<.001) return;
        g.qpc=qpc;
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
        const auto world=game?rig::value<std::uintptr_t>(read,*game+NativeWorldTrace::world_offset):std::nullopt;
        if(!trace_ok || !world || !*world) return;
        const Vec3 from=g.flight.pos;const double speed=length(g.flight.vel);
        g.flight.step(dt,[&](Vec3 a,Vec3 b) {
            auto hit=NativeWorldTrace::sphere_cast(base,read,reinterpret_cast<NativeWorldTrace::Cast>(base+NativeWorldTrace::cast_rva),
                reinterpret_cast<NativeWorldTrace::Construct>(base+NativeWorldTrace::sphere_ctor_rva),*world,a,b,SwordFlight::radius);
            if(hit && hit->entity && rig::typed(read,base,hit->entity,NativeMelee::npc_vtable_rva)) hit->static_support=false; // a guard is not a floor
            return hit;
        });
        ++gun_flight_frames;
        if(!SwordFlight::finite(g.flight)) {g.flight.flying=false;return;} // never hand the engine a non-finite transform
        if(int fault{};thrown_stun(base,read,from,g.flight.pos,g.flight.axis[0],.15,speed,pool_[g.pe].ent,
               rig::value<std::uint32_t>(read,pool_[g.pe].ent+0xa8).value_or(0),g.struck,fault)) {++gun_hits;g.flight.vel=g.flight.vel*-.2;g.flight.spin*=.3;} // it bounces off the guard
        auto& e=pool_[g.pe];
        std::array<float,3> origin{float(g.flight.pos.x),float(g.flight.pos.y),float(g.flight.pos.z)};
        std::array<float,9> axis{};
        for(unsigned i=0;i<3;++i) {axis[i*3]=float(g.flight.axis[i].x);axis[i*3+1]=float(g.flight.axis[i].y);axis[i*3+2]=float(g.flight.axis[i].z);}
        teleport<Read>(base,e.ent,origin,axis);++gun_teleports;
    }
    // v1224: a claimed native catch is shown in the catching hand (the copy service's grip) while the engine finishes its unequip and re-equip.
    template<class Read> static void hold_at_hand(std::uintptr_t base,Read&,LyingGun& g,unsigned side) {
        held_copy::Pose hand{},offset{},out{};held_copy::Motion speed{};bool mirrored{};
        if(!g.def || g.pe<0 || !feed(side,hand,speed,.25)) return;
        grip_offset(g.def,side,offset,mirrored);
        if(!held_copy::place(hand,offset,mirrored,out)) return;
        std::array<float,3> pos{float(out.position.x),float(out.position.y),float(out.position.z)};std::array<float,9> axis{};
        for(unsigned i=0;i<3;++i) {axis[i*3]=float(out.basis[i].x);axis[i*3+1]=float(out.basis[i].y);axis[i*3+2]=float(out.basis[i].z);}
        teleport<Read>(base,pool_[g.pe].ent,pos,axis);g.flight.pos=out.position;g.flight.axis={out.basis[0],out.basis[1],out.basis[2]};
    }
    template<class Read> static void service_lying(std::uintptr_t base,Read& read,LyingGun& g,std::uint64_t now) {
        if(!pool_alive(base,read,g.pe)) {if(g.pe>=0 && g.pe<static_cast<int>(pool_.size())) pool_[g.pe]={};gun_release(base,read,g);return;} // the engine took it (level change, save): the native gun is still the hip's
        if(g.park>=0) {park_place(base,read,g);return;}   // 2026-11-27: a copy holstered on a hip stays there
        if(g.native && (g.c.claim>=0 || !g.c.left_slot)) { // v1224: each tick while slot 1 may still show it, or a catch waits for it (gun_catch::Lying)
            Slot1 s1{};const bool in_slot=read_slot1(base,read,s1) && s1.entity==g.entity;
            const unsigned side=static_cast<unsigned>(g.c.claim)&1u;using D=gun_catch::Lying::Do;
            switch(g.c.step(in_slot,now)) {
                case D::arrived: ++gun_catches_native;gun_release(base,read,g);return;   // the same native gun is in the catching hand
                case D::give_up: ++gun_catch_giveups;g.flight.flying=true;g.flight.vel=Vec3{};QueryPerformanceCounter(&g.qpc);break;   // it falls from the hand
                case D::equip: if(equip_lying(base,read,g)) {g.c.equipped(now);++gun_pickups_explicit;}
                    hold_at_hand(base,read,g,side);return;
                case D::wait: hold_at_hand(base,read,g,side);return;   // shown in the catching hand until the equip lands
                default: break;
            }
        }
        if(g.flight.flying) gun_fly(base,read,g);
        if(now-g.checked_ms<100) return;
        g.checked_ms=now;
        if(g.native) { // the gun in the slot again: within 1.5 s of the drop it is the unequip a running clip cancelled (stow again), later a native redraw (call the copy back)
            Slot1 s1{};
            if(read_slot1(base,read,s1) && s1.entity==g.entity) {
                if(now-g.since<1500) {if(now-g.stow_ms>=300) {g.stow_ms=now;if(equip(base,read,0x20,64)) ++gun_stows;}}
                else {++gun_redraws;gun_release(base,read,g);return;}
            }
        }
        if(now-guns_player_check_>=250) {
            guns_player_check_=now;
            const auto p=player(base,read);const auto at=p?rig::value<std::array<float,3>>(read,p+0x300):std::nullopt;
            if(at) std::copy(at->begin(),at->end(),guns_player_);else guns_player_[0]=guns_player_[1]=guns_player_[2]=1e9f;
        }
        const Vec3 you{guns_player_[0],guns_player_[1],guns_player_[2]};
        if(guns_player_[0]<1e8f && held_copy::should_return(static_cast<double>(now-g.since)/1000.,length(g.flight.pos-you))) {
            last_return_dz=static_cast<float>(g.flight.pos.z-you.z);last_return_age_s=static_cast<float>((now-g.since)/1000.); // v781: below the floor? (a gun fallen through it)
            ++gun_returns;gun_release(base,read,g);}
    }
    // The native weapons' grip offsets, measured live while the native weapon rides its own hand: the copy of the same def in a hand looks like it.
    template<class Read> static void service_measure(std::uintptr_t base,Read& read,std::uint64_t now) {
        for(unsigned slot=0;slot<2;++slot) {
            auto& s=meas_[slot];
            if(now-s.looked<(s.locked?250u:20u)) continue;
            s.looked=now;
            if(!mirror_lookup(base,read,slot,s)) continue;
            if(s.native && (s.cand!=s.native || s.cand_id!=s.native_id)) s.drop();
            if(!s.cand || s.cand_def==HeldSlot::none) {if(s.native) s.drop();continue;}
            if(!s.native) {s.native=s.cand;s.native_id=s.cand_id;s.def=s.cand_def;}
            if(s.locked) continue;
            held_copy::Pose hand{},frame{};held_copy::Motion speed{};
            const unsigned side=(slot==0?1u:0u)^(ride_other_.load(std::memory_order_relaxed)?1u:0u);
            if(side!=s.side) {s.offset.reset();s.side=side;} // the weapon changed hands mid-measure
            if(!feed(side,hand,speed,.1) || speed.linear>.3 || speed.angular>2 || !native_frame(base,read,s.native,frame)) continue;
            if(s.offset.add(held_copy::to_local(hand,frame))) ++held_measured;
            if(s.offset.ready()) {
                const auto kind=s.def<mirror_def_names.size()?held_copy::kind_of(mirror_def_names[s.def]):held_copy::Kind::other;
                // v773 (headset v772: a left pistol copy pointed the wrong way): a hold read mid-clip (holster, reload, a hand change) is no grip.
                // A gun's barrel must lie within 45 degrees of the game's own hold of that kind (grip_constant, measured live), else measure again.
                if(!held_copy::plausible_grip(kind,s.offset.value,s.side)) {s.offset.reset();++held_rejected;continue;}
                s.locked=true;if(s.def<mirror_def_names.size()) kind_offset_[static_cast<unsigned>(kind)&3u]={s.offset.value,s.side,true};}
        }
    }
    // The last measured grip per kind (other, pistol, crossbow, sword): it outlives the native item (v762, headset v761: a pistol copy beside
    // the native crossbow lost the pistol's measurement and sat on the constant, muzzle up), and serves the same kind's other defs (guard weapons).
    struct KindOffset {held_copy::Pose offset{};unsigned side{};bool have{};};
    static std::array<KindOffset,4> kind_offset_;
    // The grip offset of `def` for a copy at `side`: from a native weapon of the same def (measured here, or by the mirror), mirrored across the hand when it
    // was measured on the other one; else the per-kind constant. true = it came from a native twin.
    static bool grip_offset(const char* def,unsigned side,held_copy::Pose& offset,bool& mirrored) {
        for(unsigned slot=0;slot<2;++slot)
            for(const HeldSlot* src:{&meas_[slot],&mirror_slots_[slot]})
                if(src->locked && src->def<mirror_def_names.size() && !std::strcmp(mirror_def_names[src->def],def)) {
                    offset=src->offset.value;mirrored=side!=src->side;return true;
                }
        if(const auto& k=kind_offset_[static_cast<unsigned>(held_copy::kind_of(def))&3u];k.have) {offset=k.offset;mirrored=side!=k.side;return true;}
        offset=held_copy::unmeasured_grip(held_copy::kind_of(def),side,mirrored);return false;
    }
    template<class Read> static void held_hide(std::uintptr_t base,Read& read,unsigned side) {
        auto& h=held_[side];
        if(h.pe>=0 && pool_alive(base,read,h.pe) && pool_[h.pe].shown && visible(base,read,pool_[h.pe].ent,false)) {pool_[h.pe].shown=false;++held_hides;}
        clear_copy_draw(h.pe>=0?pool_[h.pe].ent:0);   // v1101: this hand draws no copy now
        h.shown=false;held_bits&=~(1u<<side);
        std::lock_guard<std::mutex> l(feed_m_);held_pub_[side].valid=false;
    }
    // v776: the player's root as the last two services saw it (a copy is placed before the physics step moves the player; held_copy::root_step).
    inline static std::optional<Vec3> root_seen_{};inline static std::chrono::steady_clock::time_point root_seen_at_{};inline static std::atomic<float> held_step_mm{};
    inline static double yaw_seen_{};inline static std::atomic<double> follow_rad_{};inline static std::atomic<float> held_turn_mdeg{}; // v816: the camera heading root_seen_ came with (player_root)
    inline static double dt_seen_{}; // v779: the GAME clock dt of the step root_seen_ was read in (held_copy::root_step scales the step by this step's over it)
    inline static std::atomic<bool> held_step_on_{true}; // test command "copystep on|off": the sim compares the copies with and without the step
    // This sim step's GAME clock dt: idGameTimeManager at game+0x2e7428, clock 2 (GAME) dt float at +0xc8, written by AdvanceFrame 0x59990 before the stages run.
    template<class Read> static double step_dt(std::uintptr_t base,Read& read) {
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
        const auto dt=game && *game?rig::value<float>(read,*game+0x2e7428+0xc8):std::nullopt;
        return dt && std::isfinite(*dt)?*dt:0.;
    }
    template<class Read> static void service_held(std::uintptr_t base,Read& read) {
        std::optional<Vec3> now_root;Vec3 step{};double turn{},yaw{};
        if(held_want_[0].load(std::memory_order_relaxed) || held_want_[1].load(std::memory_order_relaxed)) { // no copy wanted: no read, and the history goes stale on its own (100 ms)
            now_root=player_root(base,read,&yaw);const auto at=std::chrono::steady_clock::now();const double dt=step_dt(base,read);
            if(now_root) {if(root_seen_) {const double gap=std::chrono::duration<double>(at-root_seen_at_).count();
                step=held_copy::root_step(*root_seen_,*now_root,gap,dt_seen_,dt);turn=held_copy::yaw_step(yaw_seen_,yaw,gap,dt_seen_,dt);}
                root_seen_=now_root;yaw_seen_=yaw;root_seen_at_=at;dt_seen_=dt;}
            else root_seen_.reset();
            if(!held_step_on_.load(std::memory_order_relaxed)) {step=Vec3{};turn=0;}
            held_step_mm.store(static_cast<float>(length(step)*1000),std::memory_order_relaxed);held_turn_mdeg.store(static_cast<float>(turn*180000/3.14159265358979323846),std::memory_order_relaxed);
        }
        for(unsigned side=0;side<2;++side) {
            auto& h=held_[side];const char* want=held_want_[side].load(std::memory_order_relaxed);
            if(auto& a=adopt_[side];a.pe>=0 && (GetTickCount64()-a.tick>500 || !pool_alive(base,read,a.pe))) {pool_release(base,read,a.pe);a=Adopt{};} // nobody wanted it
            if(h.pe>=0 && !pool_alive(base,read,h.pe)) {if(h.pe<static_cast<int>(pool_.size())) pool_[h.pe]={};h=HeldSide{};held_bits&=~(5u<<side);}
            if(h.failed && h.failed!=want) {h.failed=nullptr;h.tries=0;} // another def: try again
            if(!want) {if(h.pe>=0) {held_hide(base,read,side);pool_release(base,read,h.pe);h=HeldSide{};}continue;}
            if(h.pe>=0 && std::strcmp(pool_[h.pe].def,want)) {const auto failed=h.failed;const auto tries=h.tries;held_hide(base,read,side);pool_release(base,read,h.pe);h=HeldSide{};h.failed=failed;h.tries=tries;}
            held_copy::Pose hand{},offset{},out{};held_copy::Motion speed{};bool mirrored{};std::optional<Vec3> drawn_root;
            const bool forearm=forearm_mode(side,offset);   // DOTO: a forearm copy, its fixed offset on the forearm helper
            const bool measured=forearm || grip_offset(want,side,offset,mirrored);
            if(measured) held_bits|=4u<<side;else held_bits&=~(4u<<side);
            if(!(forearm?forearm_feed(side,hand,speed,.25,&drawn_root):feed(side,hand,speed,.25,&drawn_root))) {if(forearm && h.shown) ++forearm_hidden;held_hide(base,read,side);continue;} // no fresh hand: no stand-in
            // v1106: a feed whose recorded root is in another world (a load/teleport between the render publication and this service) still
            // describes the OLD world. It used to be teleported with the stale hand after the load, which is the v1014 16 m gate rejection
            // (the read was 16.3-17.5 m from the image hand while the weapon's own origin gap was 30.8 mm). Drop that frame instead.
            if(drawn_root && now_root && length(*now_root-*drawn_root)>=1.) {++held_rejected;held_hide(base,read,side);continue;}
            held_copy::Pose still_hand=hand;   // v1593: the hand before the predicted step and turn (a copy bound to the player gets the real ones from the bind)
            if(drawn_root && now_root) {const auto moved=*now_root-*drawn_root;
                if(length(moved)<1.) {hand.position=hand.position+moved;still_hand=hand;hand=held_copy::carry(hand,*now_root,step,turn);++held_carried;}} // the player's motion since the hand was drawn, and the step and turn the physics is about to add (v776, v816)
            if(!held_copy::place(hand,offset,mirrored,out)) {held_hide(base,read,side);continue;}
            std::array<float,3> pos{float(out.position.x),float(out.position.y),float(out.position.z)};std::array<float,9> axis{};
            for(unsigned i=0;i<3;++i) {axis[i*3]=float(out.basis[i].x);axis[i*3+1]=float(out.basis[i].y);axis[i*3+2]=float(out.basis[i].z);}
            if(h.pe<0 && want) if(auto& a=adopt_[side];a.pe>=0 && !std::strcmp(a.def,want)) {h.pe=a.pe;a=Adopt{};++handovers;} // v1113: take the picked-up gun's entity as is
            if(h.pe<0) {
                if(h.failed==want && (h.tries>=12 || GetTickCount64()<h.retry_at)) continue; // v1041: a transient failure (def not loaded yet, a hidden-state call refused) is retried, not latched
                h.pe=pool_acquire(base,read,want,pos,axis);
                if(h.pe<0) {
                    h.failed=want;++held_failed;++h.tries;h.retry_at=GetTickCount64()+250;
                    std::lock_guard<std::mutex> l(feed_m_);std::snprintf(held_last_failed_.data(),held_last_failed_.size(),"%s",want);
                    continue;
                }
                ++held_spawned;if(forearm) ++forearm_spawned;
            } else {
                auto& e=pool_[h.pe];held_gap_note(read,side,e.ent,out.position);
                held_copy::Pose still{};
                if(!held_copy::place(still_hand,offset,mirrored,still) || !player_bind_place(base,read,e.ent,still,pos,axis)) teleport<Read>(base,e.ent,pos,axis);
                ++held_teleports;
                if(!e.shown && visible(base,read,e.ent,true)) e.shown=true;
            }
            h.shown=true;h.cmd=out;h.have_cmd=true;held_bits|=1u<<side;
            if(forearm) {   // DOTO: not the hand's drawn weapon (the draw-time placement keeps that hand's own); a model never presented is presented once
                ++forearm_placed;if(present_alone(base,pool_[h.pe].ent)) ++forearm_presented;
                clear_copy_draw(pool_[h.pe].ent);
            } else
            note_copy_draw(side,pool_[h.pe].ent,pool_[h.pe].id,hand,mirrored?held_copy::mirror(offset):offset,3);   // v1101/v1106: read + exact applied offset
            std::lock_guard<std::mutex> l(feed_m_);
            held_pub_[side]=HeldPub{true,out,steady_ms(),pool_[h.pe].ent,pool_[h.pe].id};
        }
        player_bind_sweep(base,read);
    }
    // v783: a gun (native or copy) swung into a guard stuns him as a thrown one does (thrown_stun: the hand at 3 m/s or more, the path of the
    // gun's frame since the last service plus its barrel). A struck guard can be struck again 600 ms after the hand's last hit.
    inline static std::array<std::optional<Vec3>,2> bash_last_{};inline static std::array<std::vector<std::uintptr_t>,2> bash_struck_{};
    inline static std::array<std::uint64_t,2> bash_ms_{};
    template<class Read> static void service_bash(std::uintptr_t base,Read& read,std::uint64_t now) {
        for(unsigned side=0;side<2;++side) {
            held_copy::Pose gun{};std::uintptr_t ent{};bool have=false;
            if(const auto& h=held_[side];h.shown && h.have_cmd && h.pe>=0 && pool_[h.pe].def && held_copy::kind_of(pool_[h.pe].def)!=held_copy::Kind::sword) {gun=h.cmd;ent=pool_[h.pe].ent;have=true;}
            for(unsigned slot=1;slot<2 && !have;++slot) { // the native slot-1 gun, in the hand it rides (service_measure's side)
                const auto& m=meas_[slot];
                if(m.native && m.def<mirror_def_names.size() && held_copy::kind_of(mirror_def_names[m.def])!=held_copy::Kind::sword &&
                   (0u^(ride_other_.load(std::memory_order_relaxed)?1u:0u))==side && native_frame(base,read,m.native,gun)) {ent=m.native;have=true;}
            }
            held_copy::Pose hand{};held_copy::Motion speed{};
            if(!have || !feed(side,hand,speed,.1)) {bash_last_[side].reset();continue;}
            const Vec3 from=bash_last_[side].value_or(gun.position);bash_last_[side]=gun.position;
            if(now-bash_ms_[side]>600) bash_struck_[side].clear();
            if(int fault{};thrown_stun(base,read,from,gun.position,gun.basis[0],.12,speed.linear,ent,rig::value<std::uint32_t>(read,ent+0xa8).value_or(0),bash_struck_[side],fault)) {
                ++bash_hits;bash_ms_[side]=now;}
        }
    }
    template<class Read> static void guns_teardown(std::uintptr_t base,Read& read) {
        for(auto& u:ups_) upgrades_drop(base,read,u);
        for(auto& b:bolts_) bolt_drop(base,read,b);
        for(auto& an:anchors_) if(an.player_bound && an.copy && alive_entity(base,read,an.anchor,an.anchor_id)) player_unbind(base,an);   // v1593 review: never a removed child of the player
        const auto mirror_kept=anchors_;   // v1595: a mirror copy's anchor is the mirror service's (removed with its copy: mirror_anchor_remove)
        for(auto& an:anchors_) {if(an.mirror) continue;if(alive_entity(base,read,an.anchor,an.anchor_id)) remove_entity(base,an.anchor);an={};}
        for(auto& ar:arm_actors_) {if(alive_entity(base,read,ar.ent,ar.id)) remove_entity(base,ar.ent);ar={};}   // v1117 stand-in arms
        NativeRangedFire::note_arm(0,0);NativeRangedFire::note_arm(1,0);
        try {copy_events_drop(base,read);} catch(...) {++event_faults;}   // v1119: the copies' handler pairs go before the copies
        for(auto& e:pool_) {if(e.ent && alive_entity(base,read,e.ent,e.id)) remove_entity(base,e.ent);e={};}
        guns_forget();
        for(std::size_t i=0;i<anchors_.size();++i) if(mirror_kept[i].mirror) anchors_[i]=mirror_kept[i];
    }
    // v1091 (user, headset v1090: "if the player has upgrades, the copied weapon should also have them"). The copies are the *_midnight.def
    // models, which carry no upgrades. The player's weapon keeps them in arkCpntEquipment::m_upgrades (+0x50, idList<upgrade_t>, 0x28 each:
    // m_item, m_originalModel, m_staticAttachment, m_animatedAttachment, m_anim; the exe's generated type records). The game builds an
    // upgrade_t with the equipment vtable's slot 0xf0 (0x61a2b0, shared by the gun, crossbow and every other equipment class), which reads
    // only this+0x10 (the owner entity): it spawns the upgrade decl's static model / attachment def at the owner and binds it to the decl's
    // joint tag (0x875e80), and applies the decl's model and material overrides. The same call with the copy as owner gives the copy the same
    // parts. A hidden or removed copy loses its parts (removed); a shown one gets them again. ponytail: a model override is not undone when an
    // upgrade leaves the list (the game only adds upgrades); the copy entity would need a respawn.
    // v1111 (sim: the player's crossbow carries 9 upgrades, the copy got 8): the lists were capped at 8 items.
    static constexpr unsigned max_upgrades=16;
    struct CopyUpgrades {std::uintptr_t ent{};std::uint32_t id{};unsigned n{};std::array<std::uintptr_t,max_upgrades> item{};
        std::array<std::array<std::uintptr_t,2>,max_upgrades> att{};std::array<std::array<std::uint32_t,2>,max_upgrades> att_id{};
        std::array<std::array<std::uintptr_t,5>,max_upgrades> rec{};   // v1094: the copy's own upgrade_t array (m_item = the real item), what 0x61a650 walks
        std::uint64_t shot_seen{},reload_seen{};int side{-1};};
    static std::array<CopyUpgrades,10> ups_;inline static std::uint64_t ups_looked_{};
    inline static std::atomic<std::uint64_t> upgrade_parts{},upgrade_faults{},upgrade_skips{},upgrade_rebinds{};
    inline static std::atomic<std::uint64_t> upgrade_rollbacks{};inline static std::array<std::uintptr_t,8> upgrade_failed_{};inline static unsigned upgrade_failed_next_{};   // v1145
public:
    static std::uint64_t rollbacks() noexcept {return upgrade_rollbacks.load();}
private:
    template<class Read> static void upgrades_drop(std::uintptr_t base,Read& read,CopyUpgrades& u) {
        for(unsigned i=0;i<u.n;++i) for(unsigned k=0;k<2;++k) if(alive_entity(base,read,u.att[i][k],u.att_id[i][k])) remove_entity(base,u.att[i][k]);
        u={};
    }
    // The player's own weapon component of a kind (the inventory record's component, as test_equip finds it): 0 none.
    template<class Read> static std::uintptr_t native_equipment(std::uintptr_t base,Read& read,held_copy::Kind kind) {
        const auto fsm=player_fsm(base,read);const auto inv=fsm?rig::value<std::uintptr_t>(read,fsm+0x328):std::nullopt;
        const auto entries=inv && *inv?rig::list(read,*inv+0x38,4096):std::nullopt;if(!entries) return 0;
        for(unsigned i=0;i<entries->packed_count;++i) {
            const auto comp=rig::value<std::uintptr_t>(read,entries->data+i*0x38ull+0x10);
            if constexpr(game_traits::ranged_player_weapon_is_voltaic) {   // DOTO: the crossbow kind is the Voltaic Gun; no player pistol
                if(kind==held_copy::Kind::crossbow && comp && *comp && rig::typed(read,base,*comp,game_traits::voltaic_comp_vtable)) return *comp;
            } else
            if(comp && *comp && rig::typed(read,base,*comp,kind==held_copy::Kind::crossbow?0x1b9cbf8:0x1b53f58)) return *comp;
        }
        return 0;
    }
    // v1093 (user, headset v1092: "simple rule: the player always sees weapons with the latest upgrades", also a dropped weapon). A copy with
    // no animation component (the crossbow copies) cannot take a joint-tagged part (v1092 crash: the bind update reads the owner's animation
    // component at bind+0x400 when the joint index is set). Such a part is attached from a copy of its decl with an empty tag (bound at the
    // owner's origin, joint index -1, never read) and then bound again where it sits on the player's own weapon: the bind 0x875e80(owner,
    // child, tag*, offset*, axis*, 1) with no tag places the child at offset/axis in the owner's frame (the game passes vec3_origin
    // 0x31af668 and mat3_identity 0x228a780 there). That place is measured live on the player's weapon: the part's entity frame (+0x300 /
    // +0x30c) in the weapon's model frame (model+0x1860, the frame a copy is placed with), cached per upgrade decl and part.
    // The player's weapon may clear m_upgrades while it is put away or dropped: the last non-empty list of each kind is kept and used then.
    struct PartPlace {std::uintptr_t decl{};unsigned part{};held_copy::Pose local{};};
    static std::array<PartPlace,32> places_;static std::array<std::array<std::uintptr_t,max_upgrades>,4> last_items_;inline static std::array<unsigned,4> last_n_{};
    static const PartPlace* place_of(std::uintptr_t decl,unsigned part) {
        for(const auto& p:places_) if(p.decl==decl && p.part==part) return &p;
        return nullptr;
    }
    template<class Read> static std::optional<held_copy::Pose> entity_frame(Read& read,std::uintptr_t e) {
        std::array<float,12> f{};if(!read(e+0x300,f.data(),sizeof(f))) return std::nullopt;
        const auto pose=held_copy::from_rows(f.data(),f.data()+3);return held_copy::valid(pose)?std::optional<held_copy::Pose>{pose}:std::nullopt;
    }
    // The player's weapon of `comp`: its upgrade items (and, while its parts live, where each part sits on it).
    template<class Read> static unsigned native_upgrades(std::uintptr_t base,Read& read,std::uintptr_t comp,held_copy::Kind kind,std::array<std::uintptr_t,max_upgrades>& items) {
        const auto list=rig::list(read,comp+0x50,64);unsigned n=0;
        const auto weapon=rig::value<std::uintptr_t>(read,comp+0x10);
        const auto model=weapon && *weapon?rig::value<std::uintptr_t>(read,*weapon+0xf0):std::nullopt;
        std::optional<held_copy::Pose> frame;std::array<float,12> mf{};
        if(model && rig::pointer(*model) && rig::typed(read,base,*model,0x1b0d628) && read(*model+0x1860,mf.data(),sizeof(mf))) {
            const auto f=held_copy::from_rows(mf.data(),mf.data()+3);if(held_copy::valid(f)) frame=f;}
        for(unsigned i=0;list && i<list->packed_count && n<items.size();++i) {
            const auto at=list->data+i*0x28ull;const auto item=rig::value<std::uintptr_t>(read,at);
            if(!item || !rig::pointer(*item)) continue;
            items[n++]=*item;
            const auto decl=rig::value<std::uintptr_t>(read,*item);if(!frame || !decl || !*decl) continue;
            for(unsigned k=0;k<2;++k) {
                const auto part=rig::value<std::uintptr_t>(read,at+0x10+8ull*k);if(!part || !*part) continue;
                const auto pid=rig::value<std::uint32_t>(read,*part+0xa8);if(!pid || !alive_entity(base,read,*part,*pid)) continue;
                const auto pf=entity_frame(read,*part);if(!pf) continue;
                PartPlace* slot=nullptr;for(auto& p:places_) if(p.decl==*decl && p.part==k) slot=&p;
                if(!slot) for(auto& p:places_) if(!p.decl) {slot=&p;break;}
                if(slot) *slot={*decl,k,held_copy::to_local(*frame,*pf)};
            }
        }
        auto& last=last_items_[static_cast<unsigned>(kind)&3u];auto& ln=last_n_[static_cast<unsigned>(kind)&3u];
        if(n) {last=items;ln=n;return n;}
        items=last;return ln;
    }
    template<class Read> static void upgrades_sync(std::uintptr_t base,Read& read,std::uintptr_t ent,std::uint32_t id,const std::array<std::uintptr_t,max_upgrades>& want,unsigned wn) {
        CopyUpgrades* u=nullptr;
        for(auto& c:ups_) if(c.ent==ent && c.id==id) u=&c;
        if(!u) for(auto& c:ups_) if(!c.ent) {u=&c;break;}
        if(!u) return;
        u->ent=ent;u->id=id;
        for(unsigned i=0;i<u->n;) { // an upgrade that left the list (a parent replaced by its child): its parts go
            if(std::find(want.begin(),want.begin()+wn,u->item[i])!=want.begin()+wn) {++i;continue;}
            for(unsigned k=0;k<2;++k) if(alive_entity(base,read,u->att[i][k],u->att_id[i][k])) remove_entity(base,u->att[i][k]);
            --u->n;u->item[i]=u->item[u->n];u->att[i]=u->att[u->n];u->att_id[i]=u->att_id[u->n];u->rec[i]=u->rec[u->n];
        }
        const bool animated=reinterpret_cast<std::uintptr_t (__fastcall*)(std::uintptr_t,std::uintptr_t,int)>(base+0x877720)(ent,base+0x39dc9d0,0)!=0;
        static const char empty_tag[1]{};
        for(unsigned w=0;w<wn && u->n<u->item.size();++w) {
            if(std::find(u->item.begin(),u->item.begin()+u->n,want[w])!=u->item.begin()+u->n) continue;
            alignas(16) std::array<std::uintptr_t,4> self{0,0,ent,0};alignas(16) std::array<std::uintptr_t,5> out{};
            const auto decl=rig::value<std::uintptr_t>(read,want[w]);const auto tag=decl && *decl?rig::value<std::uintptr_t>(read,*decl+0x240):std::nullopt;
            const auto first=tag && *tag?rig::value<char>(read,*tag):std::optional<char>{};
            if(!decl || !*decl || !tag || (*tag && !first)) continue;   // unreadable: try again later
            const bool tagged=first && *first;
            if(!tagged || animated) reinterpret_cast<void (__fastcall*)(void*,void*,std::uintptr_t)>(base+0x61a2b0)(self.data(),out.data(),want[w]);
            else {
                const auto has=[&](std::uintptr_t at){return rig::value<std::uintptr_t>(read,*decl+at).value_or(0)!=0;};
                const bool need[2]{has(0x230),has(0x238)};
                if((need[0] && !place_of(*decl,0)) || (need[1] && !place_of(*decl,1))) {++upgrade_skips;continue;}   // not measured yet: next pass
                alignas(16) std::array<unsigned char,0x280> fake{};if(!read(*decl,fake.data(),fake.size())) continue;
                const auto empty=reinterpret_cast<std::uintptr_t>(empty_tag);std::memcpy(fake.data()+0x240,&empty,8);
                const std::uintptr_t fake_decl=reinterpret_cast<std::uintptr_t>(fake.data());const std::uintptr_t fake_item=reinterpret_cast<std::uintptr_t>(&fake_decl);
                reinterpret_cast<void (__fastcall*)(void*,void*,std::uintptr_t)>(base+0x61a2b0)(self.data(),out.data(),fake_item);
                for(unsigned k=0;k<2;++k) if(out[2+k]) if(const auto pl=place_of(*decl,k)) {
                    alignas(16) std::array<float,3> o{float(pl->local.position.x),float(pl->local.position.y),float(pl->local.position.z)};alignas(16) std::array<float,9> m{};
                    for(unsigned r=0;r<3;++r) {m[r*3]=float(pl->local.basis[r].x);m[r*3+1]=float(pl->local.basis[r].y);m[r*3+2]=float(pl->local.basis[r].z);}
                    const std::uintptr_t tag_field=empty;
                    reinterpret_cast<void (__fastcall*)(std::uintptr_t,std::uintptr_t,const std::uintptr_t*,const float*,const float*,bool)>(base+0x875e80)(ent,out[2+k],&tag_field,o.data(),m.data(),true);
                    ++upgrade_rebinds;
                }
            }
            const unsigned i=u->n++;u->item[i]=want[w];u->rec[i]={want[w],out[1],out[2],out[3],out[4]};
            for(unsigned k=0;k<2;++k) {u->att[i][k]=out[2+k];u->att_id[i][k]=out[2+k]?rig::value<std::uint32_t>(read,out[2+k]+0xa8).value_or(0):0u;if(out[2+k]) ++upgrade_parts;}
        }
    }
    // v1094: the copy's upgrade parts animate as the player's weapon's do. The weapon plays them from its own fire / reload clips (anim events
    // 0xcc / 0xcd -> 0x61a650(comp, 3 ANIMATE_ON_FIRE / 4 ANIMATE_ON_RELOAD); per frame 0x61a650(comp, 1 LOOPING)); 0x61a650 reads only
    // comp+0x50 / +0x58 (the upgrade_t list) and each part's m_anim, so the copy's own list in a stand-in buffer plays its parts.
    static bool play_upgrades(std::uintptr_t base,void* stand_in,int type) {
        __try {reinterpret_cast<void (__fastcall*)(void*,int)>(base+0x61a650)(stand_in,type);return true;} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
    static void copy_anim(std::uintptr_t base,CopyUpgrades& u,int type) {
        if(!u.n) return;
        alignas(16) std::array<unsigned char,0x60> stand_in{};const auto list=reinterpret_cast<std::uintptr_t>(u.rec.data());const std::uint32_t n=u.n;
        std::memcpy(stand_in.data()+0x50,&list,8);std::memcpy(stand_in.data()+0x58,&n,4);
        if(play_upgrades(base,stand_in.data(),type)) ++upgrade_anims;else ++upgrade_faults;
    }
    // v1094: the crossbow copy shows its hand's loaded bolt. The weapon's own (vslot 0x100, 0x62b240) is the ammo entry's +8 def spawned at the
    // weapon and bound to the decl's bolt tag, kept at comp+0x160; the copy has no animation component, so the copy's bolt is bound with no tag
    // at the place the player's bolt has on the player's crossbow (measured live, kept).
    struct CopyBolt {std::uintptr_t copy{},bolt{},def{};std::uint32_t copy_id{},bolt_id{};};
    struct RealSeen {std::uintptr_t comp{};std::uint64_t shot{},reload{},dry{};};static std::array<RealSeen,2> real_seen_;
    static void stand_in_type(std::uintptr_t base,std::uintptr_t comp,int type) {if(type>=0 && !play_upgrades(base,reinterpret_cast<void*>(comp),type)) ++upgrade_faults;}
    static std::array<CopyBolt,2> bolts_;inline static std::optional<held_copy::Pose> bolt_place_{};
    inline static std::atomic<std::uint64_t> upgrade_anims{},copy_bolts{};
    // (2026-11-27: the parameter is named entity so tools/doto/port.py's idEntity rule moves +0xf0 -> +0xf8 for DOTO; as `weapon` it stayed D2's)
    template<class Read> static std::optional<held_copy::Pose> weapon_frame(std::uintptr_t base,Read& read,std::uintptr_t entity) {
        const auto model=entity?rig::value<std::uintptr_t>(read,entity+0xf0):std::nullopt;std::array<float,12> mf{};
        if(!model || !rig::pointer(*model) || !rig::typed(read,base,*model,0x1b0d628) || !read(*model+0x1860,mf.data(),sizeof(mf))) return std::nullopt;
        const auto f=held_copy::from_rows(mf.data(),mf.data()+3);return held_copy::valid(f)?std::optional<held_copy::Pose>{f}:std::nullopt;
    }
    template<class Read> static void bolt_drop(std::uintptr_t base,Read& read,CopyBolt& b) {
        if(alive_entity(base,read,b.bolt,b.bolt_id)) remove_entity(base,b.bolt);
        b={};
    }
    template<class Read> static void service_bolt(std::uintptr_t base,Read& read,unsigned side,std::uintptr_t copy,std::uint32_t copy_id,std::uintptr_t comp) {
        auto& b=bolts_[side];
        if(comp) { // where the player's bolt sits on the player's crossbow
            const auto native_bolt=rig::value<std::uintptr_t>(read,comp+0x160);const auto weapon=rig::value<std::uintptr_t>(read,comp+0x10);
            if(native_bolt && *native_bolt && weapon && *weapon) {
                const auto id=rig::value<std::uint32_t>(read,*native_bolt+0xa8);
                if(id && alive_entity(base,read,*native_bolt,*id)) if(const auto frame=weapon_frame(base,read,*weapon)) if(const auto bf=entity_frame(read,*native_bolt)) bolt_place_=held_copy::to_local(*frame,*bf);
            }
        }
        std::uintptr_t def=0;
        if(copy && comp && NativeRangedFire::loaded(side)) {
            auto entry=NativeRangedFire::copy_ammo(side,1);if(!entry) entry=rig::value<std::uintptr_t>(read,comp+0x98).value_or(0);
            if(entry) def=rig::value<std::uintptr_t>(read,entry+8).value_or(0);
        }
        if(b.bolt && (b.copy!=copy || b.copy_id!=copy_id || b.def!=def || !alive_entity(base,read,b.bolt,b.bolt_id))) bolt_drop(base,read,b);
        if(b.bolt || !def || !bolt_place_ || !rig::pointer(def)) return;
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);const auto at=entity_frame(read,copy);if(!game || !at) return;
        alignas(16) std::array<float,3> pos{float(at->position.x),float(at->position.y),float(at->position.z)};alignas(16) std::array<float,9> axis{};
        for(unsigned r=0;r<3;++r) {axis[r*3]=float(at->basis[r].x);axis[r*3+1]=float(at->basis[r].y);axis[r*3+2]=float(at->basis[r].z);}
        static const std::array<float,3> zero{};
        const auto bolt=reinterpret_cast<std::uintptr_t (__fastcall*)(std::uintptr_t,std::uintptr_t,const float*,const float*,std::uintptr_t,bool,const float*,const float*,const float*)>(
            base+0x8ae9b0)(*game,def,pos.data(),axis.data(),0,false,nullptr,zero.data(),zero.data());
        if(!bolt) return;
        *reinterpret_cast<volatile std::uint8_t*>(bolt+0xd4)|=0x10;   // as 0x62b240 marks its bolt
        static const char empty_tag[1]{};const std::uintptr_t tag=reinterpret_cast<std::uintptr_t>(empty_tag);
        const auto& pl=*bolt_place_;
        alignas(16) std::array<float,3> o{float(pl.position.x),float(pl.position.y),float(pl.position.z)};alignas(16) std::array<float,9> m{};
        for(unsigned r=0;r<3;++r) {m[r*3]=float(pl.basis[r].x);m[r*3+1]=float(pl.basis[r].y);m[r*3+2]=float(pl.basis[r].z);}
        reinterpret_cast<void (__fastcall*)(std::uintptr_t,std::uintptr_t,const std::uintptr_t*,const float*,const float*,bool)>(base+0x875e80)(copy,bolt,&tag,o.data(),m.data(),true);
        b={copy,bolt,def,copy_id,rig::value<std::uint32_t>(read,bolt+0xa8).value_or(0)};++copy_bolts;
    }
    // 2026-11-27 (user, DOTO: "it is very important for players to see the bolt type on a hand"). v145809 crashed choosing fire bolts for the right
    // forearm: the game's own ammo refresh (Gauss vslot 0x100) bound the new ammo entity at the weapon decl's JOINT tag, and the copy's bind update
    // then queried a joint the copy cannot answer (Dishonored_DO+0x58d055 in the refframe update). A forearm copy now shows its hand's ammo the way
    // D2's copies show their bolt (service_bolt, v1094): the ammo entry's +8 def spawned (0x8ae9b0) and bound to the copy with an EMPTY tag (0x875e80:
    // no joint query) at the place the engine gun's own loaded ammo has on the engine gun (measured live, kept; else the copy's own default's place).
    // The copy's own loaded ammo (its spawn default) is hidden while ours shows. Shown = what the hand fires: its own choice (NativeRangedFire::
    // copy_ammo), else the engine gun's current ammo. The render thread keeps it on the drawn gun (voltaic_ammo_draw). build/no-voltaic-ammo-show.
    struct VoltaicAmmo {std::uintptr_t copy{},ammo{},def{};std::uint32_t copy_id{},ammo_id{};held_copy::Pose place{};};   // place: where it was bound
    struct VoltaicAmmoDraw {std::uintptr_t ammo{};std::uint32_t id{};held_copy::Pose place{};bool valid{};};
    static std::array<VoltaicAmmo,2> voltaic_ammo_;
    // v1549 (user, DOTO headset v145853: "when I chose the incendiary bolt for the right hand it did not appear"): a copy showed no bolt until the
    // engine gun had been seen and measured. The engine binds every bolt at one joint of the gun: sim m5 and the headset session measured the same
    // place to 0.01 mm (gun model frame), so it is the start value; a live measurement still replaces it
    inline static std::optional<held_copy::Pose> voltaic_ammo_place_=game_traits::ranged_player_weapon_is_voltaic?std::optional<held_copy::Pose>(held_copy::Pose{
        {.0541108,-.0402974,-.0320103},{Vec3{-.0800051,.996082,.0376864},Vec3{.953428,.0875001,-.288649},Vec3{-.290816,.0128378,-.956693}}}):std::nullopt;
    static std::array<VoltaicAmmoDraw,2> voltaic_ammo_draw_;   // under m_
    inline static std::atomic<std::uint64_t> voltaic_ammo_spawns{},voltaic_ammo_hides{},voltaic_ammo_measures{},voltaic_ammo_drops{},voltaic_ammo_faults{};
    inline static std::atomic<int> voltaic_ammo_source{};   // 0 none, 1 the engine gun, 2 the copy's own default
    struct VoltaicVote {held_copy::Pose place{};unsigned n{};int source{};};static std::array<VoltaicVote,4> voltaic_votes_;   // game thread
    // v1519 diagnostics (status voltaic_ammo.steady; sim e4: 1764 engine samples, not one vote): how steady the engine gun's bolt place is from one
    // game tick to the next, measured three ways: [0] ammo entity frame on the gun's entity frame (the place used), [1] ammo entity frame on the gun's
    // render model frame (+0x1860), [2] ammo render model frame on the gun's render model frame. Per way: pairs, pairs within 3 mm / 2 deg, mean and
    // max step (mm), max step (deg); plus the last six [0] positions (mm) to tell noise from a flip between two places.
    struct PlaceSteady {std::optional<held_copy::Pose> prev{};std::uint64_t n{},steady{};double sum_mm{},max_mm{},max_deg{};
        void add(const held_copy::Pose& p) {
            if(prev) {
                const double mm=length(p.position-prev->position)*1000.;
                const double c=std::min(dot(p.basis[0],prev->basis[0]),dot(p.basis[2],prev->basis[2]));
                const double deg=std::acos(std::max(-1.,std::min(1.,c)))*57.2957795;
                ++n;sum_mm+=mm;max_mm=std::max(max_mm,mm);max_deg=std::max(max_deg,deg);if(mm<3. && deg<2.) ++steady;
            }
            prev=p;}};
    static std::array<PlaceSteady,3> voltaic_place_steady_;inline static std::array<Vec3,6> voltaic_place_last_{};inline static unsigned voltaic_place_last_n_{};
    inline static std::array<std::atomic<int>,2> voltaic_ammo_src_{};inline static std::atomic<std::uint64_t> voltaic_ammo_rebinds{};
public:
    inline static std::atomic<bool> voltaic_ammo_on{true};
    // v145814 (user, DOTO v145813: "the Voltaic shows bolts I did not select"): a forearm copy with no choice of its own showed (and fired) the engine
    // gun's CURRENT ammo, so it changed whenever the other hand chose. It now takes that ammo as its own when it first shows (NativeRangedFire::
    // adopt_copy_ammo) and keeps it until its hand chooses. build/voltaic-copy-follows-engine = the old behaviour.
    inline static std::atomic<bool> voltaic_copy_own_ammo{true};
    inline static std::atomic<bool> voltaic_bolt_copy_default{false};   // v145817: build/voltaic-bolt-copy-default
    inline static std::atomic<bool> voltaic_bind_place_rot{false};   // v145838: build/voltaic-bolt-place-rot binds with the measured axes too (dxgi_probe)
    inline static std::atomic<bool> voltaic_ammo_axes{false};   // v1519: build/voltaic-ammo-axes (engine bolt samples must also agree on their axes)
    static VoltaicAmmoDraw voltaic_ammo_draw(unsigned side) {std::lock_guard<std::mutex> l(m_);return voltaic_ammo_draw_[side&1u];}
    // v1560 (user, DOTO headset v145867: "the bolt leaves the rail when I pick up a glass or a bottle" on the LEFT hand; bolt-probe: the left forearm
    // carried the ENGINE's own gun, the hand's lead was the glass, the gun's loaded bolt drew 225-248 mm from the gun and turned): the engine gun's
    // loaded bolt, read once a game tick, so the render thread stages it on the gun as drawn (dxgi_probe voltaic_native_bolt_kid)
    static VoltaicAmmoDraw voltaic_native_ammo_;   // under m_
    static VoltaicAmmoDraw voltaic_native_ammo() {std::lock_guard<std::mutex> l(m_);return voltaic_native_ammo_;}
    template<class Read> static void publish_native_voltaic_ammo(std::uintptr_t base,Read& read) {
        VoltaicAmmoDraw d{};
        if constexpr(game_traits::ranged_player_weapon_is_voltaic) {
            const auto engine=native_equipment(base,read,held_copy::Kind::crossbow);
            const auto la=engine?rig::value<std::uintptr_t>(read,engine+game_traits::voltaic_loaded_ammo):std::nullopt;
            if(la && *la && voltaic_ammo_place_) {const std::uintptr_t ent=*la;   // ent: the port's idEntity base
                d.ammo=ent;d.id=rig::value<std::uint32_t>(read,ent+0xa8).value_or(0);d.place=*voltaic_ammo_place_;d.valid=d.id!=0;}
        } else {(void)base;(void)read;}
        std::lock_guard<std::mutex> l(m_);voltaic_native_ammo_=d;
    }
    inline static std::atomic<std::uint64_t> voltaic_bolt_models{};   // v1549: copy bolts given the Gauss's own special-ammo model
    static std::string voltaic_ammo_json() {
        std::ostringstream o;
        o<<"{\"on\":"<<(voltaic_ammo_on.load()?"true":"false")<<",\"source\":"<<voltaic_ammo_source.load()<<",\"measures\":"<<voltaic_ammo_measures.load()
         <<",\"spawns\":"<<voltaic_ammo_spawns.load()<<",\"hides\":"<<voltaic_ammo_hides.load()<<",\"drops\":"<<voltaic_ammo_drops.load()<<",\"faults\":"<<voltaic_ammo_faults.load()
         <<",\"shown\":["<<(voltaic_ammo_[0].ammo?1:0)<<","<<(voltaic_ammo_[1].ammo?1:0)<<"],\"def_src\":["<<voltaic_ammo_src_[0].load()<<","<<voltaic_ammo_src_[1].load()
         <<"],\"rebinds\":"<<voltaic_ammo_rebinds.load()<<",\"bolt_models\":"<<voltaic_bolt_models.load()<<",\"votes\":["<<voltaic_votes_[0].n<<","<<voltaic_votes_[1].n<<","<<voltaic_votes_[2].n<<","<<voltaic_votes_[3].n<<"]";
        o<<",\"steady\":[";   // v1519 diagnostics (game thread writes, a torn read here is harmless)
        for(unsigned k=0;k<3;++k) {const auto& s=voltaic_place_steady_[k];
            o<<(k?",":"")<<"["<<s.n<<","<<s.steady<<","<<(s.n?s.sum_mm/static_cast<double>(s.n):0.)<<","<<s.max_mm<<","<<s.max_deg<<"]";}
        // v1549: the place the copies' bolts are bound at (the gun's model frame; mm, then the basis rows): a sim measures it for the default
        if(const auto pl=voltaic_ammo_place_) {o<<"],\"place\":["<<pl->position.x*1000.<<","<<pl->position.y*1000.<<","<<pl->position.z*1000.;
            for(const auto& r:pl->basis) o<<","<<r.x<<","<<r.y<<","<<r.z;}
        else o<<"],\"place\":[";
        o<<"],\"last_mm\":[";
        for(unsigned k=0;k<6;++k) {const auto& v=voltaic_place_last_[(voltaic_place_last_n_+k)%6];o<<(k?",":"")<<"["<<v.x*1000.<<","<<v.y*1000.<<","<<v.z*1000.<<"]";}
        o<<"]}";
        return o.str();
    }
private:
    static std::uintptr_t voltaic_ammo_spawn(std::uintptr_t base,std::uintptr_t game,std::uintptr_t def,const float* pos,const float* axis) {
        static const float zero[3]{};
        __try {return reinterpret_cast<std::uintptr_t (__fastcall*)(std::uintptr_t,std::uintptr_t,const float*,const float*,std::uintptr_t,bool,const float*,const float*,const float*)>(
            base+0x8ae9b0)(game,def,pos,axis,0,false,nullptr,zero,zero);}
        __except(EXCEPTION_EXECUTE_HANDLER) {return 0;}
    }
    static bool voltaic_ammo_bind(std::uintptr_t base,std::uintptr_t copy,std::uintptr_t ammo,const float* o,const float* m) {
        static const char empty_tag[1]{};const std::uintptr_t tag=reinterpret_cast<std::uintptr_t>(empty_tag);
        __try {reinterpret_cast<void (__fastcall*)(std::uintptr_t,std::uintptr_t,const std::uintptr_t*,const float*,const float*,bool)>(base+0x875e80)(copy,ammo,&tag,o,m,true);return true;}
        __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
    template<class Read> static std::uintptr_t voltaic_comp_of(std::uintptr_t base,Read& read,std::uintptr_t ent) {
        const auto comps=ent?rig::list(read,ent+0x268,4096):std::nullopt;if(!comps) return 0;
        for(unsigned i=0;i<comps->packed_count && i<48;++i) {
            const auto c=rig::value<std::uintptr_t>(read,comps->data+i*8ull);
            if(c && *c && rig::typed(read,base,*c,game_traits::voltaic_comp_vtable) && rig::value<std::uintptr_t>(read,*c+0x10)==ent) return *c;
        }
        return 0;
    }
    template<class Read> static std::optional<held_copy::Pose> voltaic_ammo_place_of(std::uintptr_t base,Read& read,std::uintptr_t comp) {   // comp's loaded ammo on comp's gun
        if(!comp) return std::nullopt;
        const auto la=rig::value<std::uintptr_t>(read,comp+game_traits::voltaic_loaded_ammo);const auto weapon=rig::value<std::uintptr_t>(read,comp+0x10);
        if(!la || !*la || !weapon || !*weapon) return std::nullopt;
        const std::uintptr_t e=*la;   // the loaded-ammo entity (named e: the port's idEntity base)
        const auto id=rig::value<std::uint32_t>(read,e+0xa8);if(!id || !alive_entity(base,read,e,*id)) return std::nullopt;
        // v145814: never from a hidden gun or ammo: their frames are left behind (flags bit 0). v145817 (DOTO v145815 / v145816: the engine gun
        // never gave one vote, source 2 every time): bit 1 is no "hidden" (no other reader in the mod treats it so), the shown forearm gun carries it
        if((rig::value<std::uint8_t>(read,*weapon+game_traits::entity_flags_offset).value_or(1)&1u) || (rig::value<std::uint8_t>(read,*la+game_traits::entity_flags_offset).value_or(1)&1u)) return std::nullopt;
        // 2026-11-27 (user: the bolt sometimes sat off the rail): measured on the gun's ENTITY frame, the frame the copy's bolt is bound to.
        // v145838 (user, DOTO headset v145837: "the bolt's end is placed right but its pointing vector is wrong, all the time"; Fable 5.2, status
        // voltaic_ammo.steady: the forearm gun's entity frame sits metres from where it is drawn, step 611 mm mean, while gun model -> ammo model
        // holds to 0.007 mm): measured between the MODEL frames (+0x1860), the frames the gun and its bolt are drawn with
        // 2026-11-29 (DOTO sims since v145838: measures 0, no copy ever showed a bolt): the bolt's model is no skinned render model (its typed read
        // fails, voltaic_ammo.steady row 2 never sampled); its ENTITY frame holds still on the gun's model frame (row 1: 0.0003 mm mean). Only the
        // place's position is used (bound along the gun's axes), so the entity frame stands in when the bolt has no model frame.
        const auto frame=weapon_frame(base,read,*weapon);if(!frame) return std::nullopt;
        auto bf=weapon_frame(base,read,e);if(!bf) bf=entity_frame(read,e);if(!bf) return std::nullopt;
        const auto l=held_copy::to_local(*frame,*bf);
        return held_copy::valid(l) && length(l.position)<.5?std::optional<held_copy::Pose>{l}:std::nullopt;
    }
    template<class Read> static void voltaic_ammo_drop(std::uintptr_t base,Read& read,VoltaicAmmo& a) {
        if(a.ammo) {if(alive_entity(base,read,a.ammo,a.ammo_id)) remove_entity(base,a.ammo);++voltaic_ammo_drops;}
        a={};
    }
    static void publish_voltaic_ammo(unsigned side,const VoltaicAmmo& a) {
        std::lock_guard<std::mutex> l(m_);auto& d=voltaic_ammo_draw_[side&1u];
        d=VoltaicAmmoDraw{};if(a.ammo && voltaic_ammo_place_) {d.ammo=a.ammo;d.id=a.ammo_id;d.place=*voltaic_ammo_place_;d.valid=true;}
    }
    template<class Read> static void service_voltaic_ammo(std::uintptr_t base,Read& read,unsigned side,std::uintptr_t copy,std::uint32_t copy_id) {
        if constexpr(!game_traits::ranged_player_weapon_is_voltaic) {(void)base;(void)read;(void)side;(void)copy;(void)copy_id;}
        else {
            auto& a=voltaic_ammo_[side&1u];
            if(!voltaic_ammo_on.load(std::memory_order_relaxed)) copy=0;
            const auto engine=copy?native_equipment(base,read,held_copy::Kind::crossbow):0;   // the engine's Gauss component
            const auto own_comp=copy?voltaic_comp_of(base,read,copy):0;
            // accepted after 10 agreeing samples (1 mm, ~0.6 deg): a sample taken while the engine gun plays its fire animation is not kept.
            // v145814 (user, DOTO v145813: "the bolt can point a completely different way from the rail"): each settled run is a VOTE, and the place
            // shown is the one seen settled most (the gun rests with its bolt on the rail; a reload, a fold or a stale frame settles far less often);
            // the engine gun's votes count double. A bolt bound at another place is bound again (below).
            // v145816 (user, DOTO headset v145815: the bolts, the fire bolt most, "point a different way from the rail", on the copy and the original):
            // the session's only settled vote was source 2, the COPY's own default ammo, and it won. That ammo is not on the rail: the copy has no
            // skeleton, so the engine's bind at the weapon decl's joint tag cannot place it. The engine gun's samples almost never agreed to 1 mm /
            // 0.6 deg (its idle animation moves the rail joint a little), so its votes never came. Now: each source settles on its own, the engine's
            // at 3 mm / ~2 deg over 5 samples; any engine vote beats every copy vote; the copy's place is only a stand-in until the engine's exists.
            // v1518 (review): per arm (this runs once per arm with a copy, each sampling the same engine gun: one shared counter ran twice per tick)
            static std::array<std::array<std::optional<held_copy::Pose>,2>,2> tries{};static std::array<std::array<unsigned,2>,2> agrees_by_arm{};
            const auto settle=[&](const std::optional<held_copy::Pose>& m,int source) {
                if(!m) return;++voltaic_ammo_measures;
                const unsigned si=source==1?0u:1u;const double pos_tol=si?.001:.003,dot_tol=si?.99995:.9994;const unsigned need=si?10u:5u;
                // v1519 (sim e5: 7323 engine samples, the place steady to 0.008 mm but its axes turning up to 6 deg a tick: the Voltaic's loaded ammo
                // SPINS on the rail, so 5 samples never agreed on the axes, no vote ever came, and the copies kept their own default bolt off the rail):
                // an engine sample agrees by its position alone (the spin's phase is no place); the place shown keeps its vote's first axes.
                // build/voltaic-ammo-axes = the axes test as before.
                const bool axes=si!=0 || voltaic_ammo_axes.load(std::memory_order_relaxed);
                auto& tr=tries[side&1u][si];auto& agrees=agrees_by_arm[side&1u];
                if(tr && length(m->position-tr->position)<pos_tol && (!axes || (dot(m->basis[0],tr->basis[0])>dot_tol && dot(m->basis[2],tr->basis[2])>dot_tol))) {if(++agrees[si]%need!=0) return;}
                else {tr=m;agrees[si]=0;return;}
                const auto same=[axes](const held_copy::Pose& a,const held_copy::Pose& b) {
                    return length(a.position-b.position)<.003 && (!axes || (dot(a.basis[0],b.basis[0])>.9994 && dot(a.basis[2],b.basis[2])>.9994));};
                VoltaicVote* v=nullptr;for(auto& c:voltaic_votes_) if(c.n && c.source==source && same(c.place,*m)) {v=&c;break;}
                if(!v) {   // a new place: it replaces the weakest vote, never an engine vote while a copy vote is left to replace
                    v=&voltaic_votes_[0];
                    const auto worse=[](const VoltaicVote& a,const VoltaicVote& b) {return (a.source==1)!=(b.source==1)?a.source!=1:a.n<b.n;};   // a below b
                    for(auto& c:voltaic_votes_) if(!c.n || worse(c,*v)) v=&c;
                    if(v->n && v->source==1 && source!=1) return;   // all four are engine votes: a copy sample changes nothing
                    *v=VoltaicVote{*m,0,source};}
                v->n=std::min(v->n+1u,1000000u);
                const auto better=[](const VoltaicVote& a,const VoltaicVote& b) {return (a.source==1)!=(b.source==1)?a.source==1:a.n>b.n;};   // a above b
                const VoltaicVote* best=nullptr;
                for(const auto& c:voltaic_votes_) if(c.n && (!best || better(c,*best))) best=&c;
                if(best) {voltaic_ammo_place_=best->place;voltaic_ammo_source=best->source;}
            };
            if(engine) {   // v1519 diagnostics: once per game tick (this runs once per arm with a copy)
                static std::uint64_t last_ms{};const auto now_ms=GetTickCount64();
                const auto la=rig::value<std::uintptr_t>(read,engine+game_traits::voltaic_loaded_ammo);const auto weapon=rig::value<std::uintptr_t>(read,engine+0x10);
                if(now_ms-last_ms>=4 && la && *la && weapon && *weapon) {
                    last_ms=now_ms;const std::uintptr_t e=*la;   // e: the port's idEntity base
                    const auto gf=entity_frame(read,*weapon),af=entity_frame(read,e),gm=weapon_frame(base,read,*weapon),am=weapon_frame(base,read,e);
                    if(gf && af) {const auto l=held_copy::to_local(*gf,*af);voltaic_place_steady_[0].add(l);voltaic_place_last_[voltaic_place_last_n_++%6]=l.position;}
                    if(gm && af) voltaic_place_steady_[1].add(held_copy::to_local(*gm,*af));
                    if(gm && am) voltaic_place_steady_[2].add(held_copy::to_local(*gm,*am));
                }
            }
            if(const auto p=voltaic_ammo_place_of(base,read,engine)) settle(p,1);
            // v145817 (user, DOTO headset v145816: "with a mine or a second Voltaic in the other hand the bolt is displaced almost always"): the copy's own
            // default ammo is never on the rail (no skeleton for the bind's joint tag) and was the only place ever settled; a copy shows its bolt only at a
            // place measured on the engine gun (build/voltaic-bolt-copy-default = the old stand-in)
            else if(own_comp && voltaic_bolt_copy_default.load(std::memory_order_relaxed)) settle(voltaic_ammo_place_of(base,read,own_comp),2);
            std::uintptr_t def=0,shown_entry=0;
            if(copy) {
                std::uintptr_t entry=NativeRangedFire::copy_ammo(side,1);int src=1;   // 1 its hand's choice, 2 the engine gun's current, 3 that taken as its own
                if(!entry && engine) {
                    entry=rig::value<std::uintptr_t>(read,engine+game_traits::voltaic_ammo_entry).value_or(0);src=2;
                    if(entry && rig::pointer(entry) && voltaic_copy_own_ammo.load(std::memory_order_relaxed) && NativeRangedFire::adopt_copy_ammo(side,entry)) src=3;
                }
                if(entry && rig::pointer(entry)) {def=rig::value<std::uintptr_t>(read,entry+8).value_or(0);shown_entry=entry;}
                voltaic_ammo_src_[side&1u].store(def?src:0,std::memory_order_relaxed);
            } else voltaic_ammo_src_[side&1u].store(0,std::memory_order_relaxed);
            // 2026-11-29 (sim t7: spawns 13488 = one per game tick): since v145838 the bolt is bound along the gun's own axes (identity, below) while
            // the voted place keeps one phase of the engine bolt's spin, so comparing the axes said "moved" every tick and the bolt was removed and
            // spawned again each tick. The axes count only when they are bound (build/voltaic-bolt-place-rot).
            const bool bind_rot=voltaic_bind_place_rot.load(std::memory_order_relaxed);
            // v145838 / v1547: along the gun's barrel (the measured place's nearest axis snapped onto +Y) unless build/voltaic-bolt-place-rot. On the
            // copy's own frame (v1549, sim m7: on the right gun's drawn rail; the e52 mirrored place put it beside the gun)
            std::optional<held_copy::Pose> bind_pl=voltaic_ammo_place_;
            if(bind_pl && !bind_rot) bind_pl=held_copy::with_axis_on(*bind_pl,Vec3{0,1,0});
            const bool moved=a.ammo && bind_pl && (length(a.place.position-bind_pl->position)>.003 || (bind_rot &&
                (dot(a.place.basis[0],bind_pl->basis[0])<.9994 || dot(a.place.basis[2],bind_pl->basis[2])<.9994)));   // v145814: bound again at the place now shown
            if(moved) ++voltaic_ammo_rebinds;
            if(a.ammo && (a.copy!=copy || a.copy_id!=copy_id || a.def!=def || moved || !alive_entity(base,read,a.ammo,a.ammo_id))) voltaic_ammo_drop(base,read,a);
            if(copy && !a.ammo && def && rig::pointer(def) && bind_pl) {
                const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);const auto at=entity_frame(read,copy);
                if(game && *game && at) {
                    alignas(16) std::array<float,3> pos{float(at->position.x),float(at->position.y),float(at->position.z)};alignas(16) std::array<float,9> axis{};
                    for(unsigned r=0;r<3;++r) {axis[r*3]=float(at->basis[r].x);axis[r*3+1]=float(at->basis[r].y);axis[r*3+2]=float(at->basis[r].z);}
                    const std::uintptr_t ent=voltaic_ammo_spawn(base,*game,def,pos.data(),axis.data());   // the new ammo entity (ent: the port's idEntity base)
                    if(!ent) ++voltaic_ammo_faults;
                    else {
                        *reinterpret_cast<volatile std::uint8_t*>(ent+0xd4)|=0x10;   // not saved, as the game marks its own
                        // v145838 / v1547 / v1549: bind_pl above (the vote's axes are one phase of the engine bolt's spin; the barrel is the gun's +Y)
                        const auto pl=*bind_pl;
                        alignas(16) std::array<float,3> o{float(pl.position.x),float(pl.position.y),float(pl.position.z)};alignas(16) std::array<float,9> m{};
                        for(unsigned r=0;r<3;++r) {m[r*3]=float(pl.basis[r].x);m[r*3+1]=float(pl.basis[r].y);m[r*3+2]=float(pl.basis[r].z);}
                        const auto ammo_id=rig::value<std::uint32_t>(read,ent+0xa8).value_or(0);
                        if(voltaic_ammo_bind(base,copy,ent,o.data(),m.data())) {a={copy,ent,def,copy_id,ammo_id,pl};++voltaic_ammo_spawns;
                            // v1549 (sim m5: the right copy showed the plain bolt where the engine gun shows the Voltaic's own): the special ammo's model
                            if(const auto model=NativeRangedFire::voltaic_bolt_model(read,engine,shown_entry);!model.empty() && set_model(base,read,ent,model.c_str())) ++voltaic_bolt_models;}
                        else {++voltaic_ammo_faults;if(alive_entity(base,read,ent,ammo_id)) remove_entity(base,ent);}
                    }
                }
            }
            // the copy's own loaded ammo (its spawn default) stays hidden while ours shows (the magazine refresh, vslot 0x108, may show it again)
            if(a.ammo && own_comp) if(const auto own=rig::value<std::uintptr_t>(read,own_comp+game_traits::voltaic_loaded_ammo);own && *own && *own!=a.ammo) {
                const std::uintptr_t e=*own;   // the copy's default loaded ammo (e: the port's idEntity base)
                const auto oid=rig::value<std::uint32_t>(read,e+0xa8);
                if(oid && alive_entity(base,read,e,*oid) && !(rig::value<std::uint8_t>(read,e+0xd0).value_or(1)&1u) && visible(base,read,e,false)) ++voltaic_ammo_hides;
            }
            publish_voltaic_ammo(side,a);
        }
    }
    // v1114 (user: the copy plays the original's weapon BODY animation on fire and reload, upgrades included). The weapon component has no body
    // clips: the player's fire / reload states play the weapon's midnight scene through 0x854be0(state, &handle, scene, flags, 0) with the
    // equipped weapon bound as actor PlayerLeftEquipment (0x8542b0 flag 8: entity id [[[state+0x10]+0x328]+0x70]+8, needs a model at +0xf0).
    // The copy gets the same call: a fake state per side whose fake player's slot-1 record names the copy's entity. The driver calls the state's
    // vslot 0x88 between create and play (the game's 0x845ad0): here scene_conditions, the copy component's 0x63a7c0 (its upgrades' conditions,
    // Burst / BurstLoop); every other fake slot is the game's own 3-byte no-op 0x998b0. Scene and rate come from the copy's own getters
    // (vslot 0x120 fire, 0x128 reload with dl=1), the rate is applied by 0x7d8fe0, a fire is followed by the copy's vslot 0x108 (bolt / bullets).
    // build/no-copy-scenes turns it off (read once). Rows scene / scene_fail / scene_after / pin in artifacts/real-parts.csv:
    // tick,what,side,kind,handle,rate (fail: why 1 getter 2 no scene 3 driver fault 4 no handle; after: 1 still running),rate_ok,scene,decl+0x11c,
    // native mag,native bolt +0xd0,native hidden parts (hex, bit 2i+k),copy mag,copy bolt,copy hidden,cond source (1 state+0x24, 2 out, 3 after play,
    // -1 no handle when asked),cond rdx (low 32 bits, decimal like the handle). Marks are read before the scene starts; scene_after 1 s later.
    // v1116 (sim run4: only the first fire + reload moved the copy's skin): 0x7d63f0 'finished' is 0x7cf250(inst,0) = time >= length-1-blendOut
    // (0x195dd0) while the instance still plays its tail; v1114 then forgot the handle, so the tail was never stopped and ended on its own later
    // (manager 0x7d9740: state 8 -> 0x7d17d0(inst,0x102) -> 0x7de2c0 -> anim track Stop 0x7e24d0), whose 0x700f80(anim+0x2728, no clip) clears
    // the actor's one Midnight node whoever's clip it holds: the newer scene's clip (set by its track Start 0x7e2710) was wiped. The game's own
    // tails are ended at the next play by the actor's midnight proxy (0x7cbc20 -> 0x7db850 -> 0x7662f0 conflicts -> 0x7d6ab0 -> 0x7d17d0(0x202));
    // the copy evidently gets no such preemption. Now a finished scene stays tracked (done) and every replacement stops it first (0x7d9590 on a
    // gone handle returns 0). Rows scene / scene_fail / scene_after add: prev handle, its 0x7d63f0 (-2 none), its manager state (inst+0x27c, -1 gone),
    // the stop's result (-2 none, -1 fault, 0 refused / gone, 1 stopped), copy anim +0x2720 (midnight tracks started), Midnight node owner handle,
    // node active (+0x1bc). Row scene_node 150 ms after each play: handle, its state, groups, proxy (group+0xe8), group anim (+0xf8) == comp+0x28,
    // needed / held lock bits (+0x1a0 / +0x1a4), then count, owner, active of the group's anim: owner == handle = this scene drives the copy.
    // v1117 (user, headset v1116: the copy "does not use the same sound, animations and potentially upgrades"; static RE of the scene decls
    // midnight/gameplay/player/base/guns/*.midnightscene and the player's animsets): every one of these scenes has two groups, PlayerLeftEquipment
    // (UID 2: the weapon's own clip where there is one, crossbow_fire / crossbow_fire_rapid / crossbow_fire_rapid_reload, and ALL weapon events:
    // WEAPON_FIRE, CONSUME_AMMO_FROM_MAGAZINE, RELOAD(_MAGAZINE), UPGRADE_ANIMATE_FOR_FIRE / _RELOAD, BREAK, the out-of-ammo Sfx) and the MANDATORY
    // PlayerLeftArm (UID 1: ply_leftarm_crossbow_fire / _reload_in.. / ply_leftarm_gun_fire / _reload_in..). The weapon's own fire and reload
    // SOUNDS are ae_postSoundEvent anim events of those ARM clips (emily/animsets/left_arm.animset: ply_leftarm_crossbow_fire ->
    // bsp_weapon_crossbow_emily_fire, _reload_in -> ..._reload, ply_leftarm_gun_fire -> bsp_weapon_gun_player_prefire, gun _reload_in ->
    // ..._gun_emily_reload; only the rapid weapon clips carry their own). With only flag 8 the arm group has no actor, so a copy played the
    // weapon clip and events but none of the arm-clip sounds. Pistol scenes have no weapon clip at all: its body motion is the event-driven part
    // anims (0xca magazine 0x44df30, 0xcb, 0xcc / 0xcd upgrades 0x61a650), which reach the copy through the scene (see NativeRangedFire::
    // gate_copy_fire for the one event that must not). Changes: the scene's own UPGRADE_ANIMATE events replace the mod's stand-in calls while
    // a scene plays; a dry pull plays the out-of-ammo scene; v1121: by default (kill switch build/no-copy-arm-actor) a hidden stand-in arm spawned from the
    // player's own left-arm def (body+0x370 entity's +0x2e8 decl, owner 0) as PlayerLeftArm (flag 2 through the fake player's body +0x300), so
    // the arm clip's anim events post their sounds at the copy. Scene rows: what 'scene_fail' x 5 = the gate could not be installed.
    struct CopyScene {std::uintptr_t comp{},game{};std::uint32_t handle{};char kind{};bool cond{};std::uint64_t at{};bool done{};};
    struct SceneAfter {std::uint64_t due{};std::uint32_t handle{};char kind{};held_copy::Kind wk{};};
    struct SceneFake {   // fake fire state, its player, the player's inventory and the slot-1 record (sizes generous, all zero but the links)
        std::array<std::uintptr_t,0x80> state{},player{};std::array<std::uintptr_t,0x20> equip{};std::array<std::uintptr_t,4> rec{};
        std::array<std::uint32_t,0x100> body{};};   // v1117: the fake player's body (+0x300): +0x370 = the PlayerLeftArm actor's entity id (flag 2)
    struct ArmActor {std::uintptr_t ent{};std::uint32_t id{};std::uint64_t born{};};static std::array<ArmActor,2> arm_actors_;
    inline static std::uint64_t natives_noted_{};inline static std::atomic<int> arm_knob_{-1};inline static std::atomic<std::uint64_t> arm_spawned{},arm_bound{},arm_failed{},arm_rehides{},scene_dry{};
    struct Marks {int mag{-1},bolt{-1};unsigned hidden{};};
    struct SceneMarks {Marks native,copy;int d11c{-1};};
    struct SceneNode {int count{-1};std::uint32_t owner{};int active{-1};};
    struct SceneDiag {std::uint32_t prev{};int fin{-2},state{-1},halt{-2};SceneNode node{};};
    static std::array<CopyScene,2> scenes_;static std::array<SceneAfter,2> scene_after_,scene_probe_;
    static std::array<SceneFake,2> scene_fakes_;inline static std::array<std::uintptr_t,64> scene_vt_{};inline static std::uintptr_t scene_base_{};
    inline static std::array<int,2> scene_cond_src_{};inline static std::array<std::uint32_t,2> scene_cond_arg_{};inline static unsigned scene_rows_{};
    inline static std::atomic<int> scene_knob_{-1},scene_pin_{-1};   // -1 not read yet; knob 1 = build/no-copy-scenes; pin 1 = verified
    static constexpr std::array<std::uintptr_t,9> scene_pin_rvas{0x854be0,0x7d6040,0x7d9270,0x7d8fe0,0x7d63f0,0x7d9590,0x63a7c0,0x63bd40,0x998b0};   // v1117: + the out-of-ammo getter
    inline static std::array<std::array<unsigned char,16>,9> scene_pin_bytes_{};
    inline static std::atomic<std::uint64_t> scene_fire{},scene_reload{},scene_fail{},scene_running{},scene_faults{},scene_conds{},scene_late{},scene_stops{};
    static bool scenes_on() {   // build/no-copy-scenes, read once (the knob folder is the artifacts folder's sibling, as dxgi_probe's root/build)
        if(scene_knob_.load()<0) {if(report_dir_.empty()) return false;std::error_code ec;scene_knob_=std::filesystem::exists(report_dir_.parent_path()/"build"/"no-copy-scenes",ec)?1:0;}
        return scene_knob_.load()==0;
    }
    static bool arm_actor_on() {   // v1121: on by default (sim v1120b: 20 arm-bound scenes, 10 arm-clip sounds, no fault); build/no-copy-arm-actor turns it off (read once)
        if(arm_knob_.load()<0) {if(report_dir_.empty()) return false;std::error_code ec;arm_knob_=std::filesystem::exists(report_dir_.parent_path()/"build"/"no-copy-arm-actor",ec)?0:1;}
        return arm_knob_.load()==1;
    }
    static bool ooa_of(std::uintptr_t base,std::uintptr_t comp,std::uintptr_t* scene) {   // vslot 0x130 = 0x63bd40(comp): decl +0x148, under condition 7 +0x160
        __try {*scene=reinterpret_cast<std::uintptr_t (__fastcall*)(std::uintptr_t)>(base+0x63bd40)(comp);return true;} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
    static bool scene_of(std::uintptr_t fn,std::uintptr_t comp,bool reload,float* rate,std::uintptr_t* scene) {
        __try {*scene=reload?reinterpret_cast<std::uintptr_t (__fastcall*)(std::uintptr_t,bool,float*)>(fn)(comp,true,rate)
                            :reinterpret_cast<std::uintptr_t (__fastcall*)(std::uintptr_t,float*)>(fn)(comp,rate);return true;}
        __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
    static bool scene_drive(std::uintptr_t base,std::uintptr_t state,std::uint32_t* out,std::uintptr_t scene,std::uint32_t flags) {   // flags 8 = PlayerLeftEquipment, | 2 = PlayerLeftArm
        __try {reinterpret_cast<std::uint32_t* (__fastcall*)(std::uintptr_t,std::uint32_t*,std::uintptr_t,std::uint32_t,float)>(base+0x854be0)(state,out,scene,flags,0.f);return true;}
        __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
    static bool comp_call(std::uintptr_t fn,std::uintptr_t comp,std::uint32_t handle) {   // vslot 0x108 (handle unused) / 0x63a7c0 conditions
        __try {reinterpret_cast<void (__fastcall*)(std::uintptr_t,std::uint32_t)>(fn)(comp,handle);return true;}
        __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
    static int scene_rate(std::uintptr_t base,std::uintptr_t mgr,std::uint32_t h,float rate) {   // 1 set, 0 refused (no such scene / ended), -1 fault
        __try {return reinterpret_cast<bool (__fastcall*)(std::uintptr_t,std::uint32_t,float)>(base+0x7d8fe0)(mgr,h,rate)?1:0;}
        __except(EXCEPTION_EXECUTE_HANDLER) {return -1;}
    }
    static int scene_finished(std::uintptr_t base,std::uintptr_t mgr,std::uint32_t h) {
        __try {return reinterpret_cast<bool (__fastcall*)(std::uintptr_t,std::uint32_t)>(base+0x7d63f0)(mgr,h)?1:0;}
        __except(EXCEPTION_EXECUTE_HANDLER) {return -1;}
    }
    static int scene_halt(std::uintptr_t base,std::uintptr_t mgr,std::uint32_t h) {   // 0x7d9590(mgr,h) = 0x7d9460(mgr,h,0x600,0,1): 1 stopped / already ended, 0 gone / refused (state 4), -1 fault
        __try {return reinterpret_cast<bool (__fastcall*)(std::uintptr_t,std::uint32_t)>(base+0x7d9590)(mgr,h)?1:0;}
        __except(EXCEPTION_EXECUTE_HANDLER) {return -1;}
    }
    // v1116 diagnostics, reads only: an instance by handle in the manager's two lists (as 0x7d5860: +0/+8 and +0x610/+0x618, inst+0x158 handle),
    // and an anim component's midnight count (+0x2720, 0x54a890 / 0x54ebe0) and Midnight node (0x700f80 -> 0x6e2190: **[+0x2728+0x338] +
    // [[+0x2728+0x4b8]+4]; clip +0x198 = &track+0xc0, owner [[[track+0x10]+0xc8]+0x158], active +0x1bc).
    template<class Read> static std::uintptr_t scene_inst(Read& read,std::uintptr_t mgr,std::uint32_t h) {
        if(!h) return 0;
        for(const std::uintptr_t at:{mgr,mgr+0x610}) if(const auto l=rig::list(read,at,4096)) for(unsigned i=0;i<l->packed_count;++i)
            if(const auto p=rig::value<std::uintptr_t>(read,l->data+i*8ull);p && rig::pointer(*p) && rig::value<std::uint32_t>(read,*p+0x158)==h) return *p;
        return 0;
    }
    template<class Read> static int scene_state(Read& read,std::uintptr_t mgr,std::uint32_t h) {const auto i=scene_inst(read,mgr,h);return i?rig::value<std::int32_t>(read,i+0x27c).value_or(-2):-1;}
    template<class Read> static std::uintptr_t comp_anim(Read& read,std::uintptr_t comp) {   // the weapon's anim handle comp+0x20 (generation, pointer +0x28) as 0x3da910 checks it
        const auto g=comp?rig::value<std::int32_t>(read,comp+0x20):std::nullopt;const auto a=comp?rig::value<std::uintptr_t>(read,comp+0x28).value_or(0):0;
        return g && *g!=-1 && a && rig::pointer(a) && rig::value<std::int32_t>(read,a+0x18)==*g?a:0;
    }
    template<class Read> static SceneNode scene_node(Read& read,std::uintptr_t anim) {
        SceneNode n{};if(!anim || !rig::pointer(anim)) return n;
        n.count=rig::value<std::int32_t>(read,anim+0x2720).value_or(-1);
        const auto desc=rig::value<std::uintptr_t>(read,anim+0x2728+0x4b8).value_or(0),tree=rig::value<std::uintptr_t>(read,anim+0x2728+0x338).value_or(0);
        const auto t0=tree?rig::value<std::uintptr_t>(read,tree).value_or(0):0;const auto t1=t0?rig::value<std::uintptr_t>(read,t0).value_or(0):0;
        const auto off=desc?rig::value<std::int32_t>(read,desc+4):std::nullopt;if(!t1 || !off) return n;
        const auto node=t1+static_cast<std::uintptr_t>(static_cast<std::intptr_t>(*off));
        n.active=rig::value<std::uint8_t>(read,node+0x1bc).value_or(0xff);
        if(const auto clip=rig::value<std::uintptr_t>(read,node+0x198).value_or(0);clip>0xc0 && rig::pointer(clip-0xc0))
            if(const auto g=rig::value<std::uintptr_t>(read,clip-0xc0+0x10);g && rig::pointer(*g)) if(const auto i=rig::value<std::uintptr_t>(read,*g+0xc8);i && rig::pointer(*i))
                n.owner=rig::value<std::uint32_t>(read,*i+0x158).value_or(0);
        return n;
    }
    // The fake state's vslot 0x88, called by the driver between create and play: the copy's own conditions on the new scene.
    static void __fastcall scene_conditions(std::uintptr_t state,std::uintptr_t arg) {
        for(unsigned side=0;side<2;++side) {
            auto& f=scene_fakes_[side];if(state!=reinterpret_cast<std::uintptr_t>(f.state.data())) continue;
            auto& s=scenes_[side];std::uint32_t h{};std::memcpy(&h,reinterpret_cast<const unsigned char*>(f.state.data())+0x24,4);
            scene_cond_arg_[side]=static_cast<std::uint32_t>(arg);scene_cond_src_[side]=h?1:s.handle?2:-1;if(!h) h=s.handle;
            if(!h || !s.comp) return;
            if(comp_call(scene_base_+0x63a7c0,s.comp,h)) {s.cond=true;++scene_conds;} else ++scene_faults;
            return;
        }
    }
    // One-time pin: plausible prologues (REX / push) for the driver, the manager's create / play / finished / stop and the conditions, the rate
    // setter's exact bytes (NativeSlashSceneRate::setter_code), the no-op's 3 bytes, and the getters / refresh / conditions in both weapon vtables.
    template<class Read> static bool scene_pinned(std::uintptr_t base,Read& read) {
        if(const int p=scene_pin_.load();p>=0) return p==1;
        static constexpr std::array<unsigned char,16> rate_code{0x40,0x53,0x48,0x83,0xec,0x50,0x48,0xc7,0x44,0x24,0x20,0xfe,0xff,0xff,0xff,0x0f};
        static constexpr std::array<unsigned char,16> cond_code{0x89,0x54,0x24,0x10,0x57,0x48,0x83,0xec,0x30,0x48,0xc7,0x44,0x24,0x20,0xfe,0xff};   // v1115: 0x63a7c0 homes edx first (headset v1114 pin,0)
        static constexpr std::array<unsigned char,16> ooa_code{0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83,0xec,0x20,0x48,0x8b,0x79,0x08,0x48,0x8b};    // v1117: 0x63bd40 (exe bytes)
        struct Slot {std::uintptr_t vt,slot,fn;};
        static constexpr std::array<Slot,10> slots{{{0x1b53f58,0x120,0x44f1e0},{0x1b53f58,0x128,0x63bd90},{0x1b53f58,0x108,0x44e180},{0x1b53f58,0xe0,0x63a7c0},
            {0x1b9cbf8,0x120,0x63bc00},{0x1b9cbf8,0x128,0x63bd90},{0x1b9cbf8,0x108,0x62b990},{0x1b9cbf8,0xe0,0x63a7c0},{0x1b53f58,0x130,0x63bd40},{0x1b9cbf8,0x130,0x63bd40}}};
        bool good=true;
        for(unsigned i=0;i<scene_pin_rvas.size();++i) {
            auto& b=scene_pin_bytes_[i];if(!read(base+scene_pin_rvas[i],b.data(),b.size())) {good=false;continue;}
            if(i+1==scene_pin_rvas.size()) good=good && ((b[0]==0xc2 && b[1]==0 && b[2]==0) || ((b[0]==0x32 || b[0]==0x33) && b[1]==0xc0 && b[2]==0xc3));   // ret 0 / xor; ret
            else if(i!=6 && i!=7) good=good && (b[0]==0x40 || b[0]==0x48 || b[0]==0x4c || b[0]==0x53 || b[0]==0x55 || b[0]==0x56 || b[0]==0x57);
        }
        static constexpr std::array<unsigned char,16> stop_code{0x48,0x83,0xec,0x38,0x45,0x33,0xc9,0x41,0xb8,0x00,0x06,0x00,0x00,0xc6,0x44,0x24};   // v1116: 0x7d9590 = 0x7d9460(mgr,h,0x600,0,1), stopping tails too
        good=good && scene_pin_bytes_[3]==rate_code;   good=good && scene_pin_bytes_[6]==cond_code;   good=good && scene_pin_bytes_[5]==stop_code;   good=good && scene_pin_bytes_[7]==ooa_code;
        for(const auto& s:slots) good=good && rig::value<std::uintptr_t>(read,base+s.vt+s.slot)==base+s.fn;
        if(good) {
            scene_base_=base;for(auto& v:scene_vt_) v=base+0x998b0;scene_vt_[0x88/8]=reinterpret_cast<std::uintptr_t>(&scene_conditions);
            for(auto& f:scene_fakes_) {f.state[0]=reinterpret_cast<std::uintptr_t>(scene_vt_.data());f.state[0x10/8]=reinterpret_cast<std::uintptr_t>(f.player.data());
                f.player[0x328/8]=reinterpret_cast<std::uintptr_t>(f.equip.data());f.equip[0x70/8]=reinterpret_cast<std::uintptr_t>(f.rec.data());
                f.player[0x300/8]=reinterpret_cast<std::uintptr_t>(f.body.data());}   // 0x8542b0 reads body+0x370 only for flag 2
        }
        scene_pin_=good?1:0;
        if(diag::on() && !report_dir_.empty()) if(std::ofstream o(report_dir_/"real-parts.csv",std::ios::app);o) {   // v1117: diagnostics only
            o<<GetTickCount64()<<",pin,"<<(good?1:0);
            for(unsigned i=0;i<scene_pin_rvas.size();++i) {char h[40];o<<','<<std::hex<<scene_pin_rvas[i]<<std::dec<<':';for(const auto c:scene_pin_bytes_[i]) {std::snprintf(h,sizeof(h),"%02x",static_cast<unsigned>(c));o<<h;}}
            for(const auto& s:slots) o<<','<<std::hex<<s.vt<<'+'<<s.slot<<'='<<(rig::value<std::uintptr_t>(read,base+s.vt+s.slot).value_or(0)-base)<<std::dec;
            o<<'\n';
        }
        return good;
    }
    template<class Read> static Marks weapon_marks(std::uintptr_t base,Read& read,std::uintptr_t comp) {
        Marks m{};if(!comp || !rig::pointer(comp)) return m;
        m.mag=rig::value<std::int32_t>(read,comp+0xa0).value_or(-1);
        if(rig::typed(read,base,comp,0x1b9cbf8)) if(const auto b=rig::value<std::uintptr_t>(read,comp+0x160);b && rig::pointer(*b)) m.bolt=rig::value<std::uint8_t>(read,*b+0xd0).value_or(0);
        if(const auto list=rig::list(read,comp+0x50,64)) for(unsigned i=0;i<list->packed_count && i<16;++i) for(unsigned k=0;k<2;++k)
            if(const auto p=rig::value<std::uintptr_t>(read,list->data+i*0x28ull+0x10+8ull*k);p && rig::pointer(*p) && (rig::value<std::uint8_t>(read,*p+0xd0).value_or(0)&1)) m.hidden|=1u<<(i*2+k);
        return m;
    }
    template<class Read> static SceneMarks scene_marks(std::uintptr_t base,Read& read,std::uintptr_t own,held_copy::Kind kind) {
        SceneMarks m{weapon_marks(base,read,native_equipment(base,read,kind)),weapon_marks(base,read,own)};
        const auto decl=own?rig::value<std::uintptr_t>(read,own+8).value_or(0):0;
        if(decl && rig::pointer(decl)) m.d11c=rig::value<std::int32_t>(read,decl+0x11c).value_or(-1);
        return m;
    }
    static void scene_row(const char* what,unsigned side,char kind,std::uint32_t h,double x,int rate_ok,std::uintptr_t scene,const SceneMarks& m,const SceneDiag& d) {
        if(!diag::on() || report_dir_.empty() || scene_rows_>=400) return;   // diagnostics (build/diagnostics): the first 400 rows of a session
        ++scene_rows_;std::ofstream o(report_dir_/"real-parts.csv",std::ios::app);if(!o) return;
        o<<GetTickCount64()<<','<<what<<','<<side<<','<<(kind=='R'?"reload":kind=='D'?"dry":"fire")<<','<<h<<','<<x<<','<<rate_ok<<','<<std::hex<<scene<<std::dec<<','<<m.d11c<<','
         <<m.native.mag<<','<<m.native.bolt<<','<<std::hex<<m.native.hidden<<std::dec<<','<<m.copy.mag<<','<<m.copy.bolt<<','<<std::hex<<m.copy.hidden<<std::dec
         <<','<<scene_cond_src_[side&1u]<<','<<scene_cond_arg_[side&1u]<<','<<d.prev<<','<<d.fin<<','<<d.state<<','<<d.halt<<','<<d.node.count<<','<<d.node.owner<<','<<d.node.active<<'\n';
    }
    template<class Read> static void scene_probe_row(Read& read,unsigned side,std::uintptr_t own,const SceneAfter& p,std::uintptr_t game) {   // v1116 row scene_node
        if(!diag::on() || report_dir_.empty() || scene_rows_>=400) return;
        const auto mgr=game+0x1f5338;const auto inst=game?scene_inst(read,mgr,p.handle):0;const auto groups=inst?rig::list(read,inst+0xe0,256):std::nullopt;
        const auto g=groups && groups->packed_count?rig::value<std::uintptr_t>(read,groups->data).value_or(0):0;const bool gp=g && rig::pointer(g);
        const auto ga=gp?rig::value<std::uintptr_t>(read,g+0xf8).value_or(0):0;const auto ca=comp_anim(read,own);const auto n=scene_node(read,ga?ga:ca);
        ++scene_rows_;std::ofstream o(report_dir_/"real-parts.csv",std::ios::app);if(!o) return;
        o<<GetTickCount64()<<",scene_node,"<<side<<','<<(p.kind=='R'?"reload":p.kind=='D'?"dry":"fire")<<','<<p.handle<<','<<(inst?rig::value<std::int32_t>(read,inst+0x27c).value_or(-2):-1)<<','
         <<(groups?static_cast<int>(groups->packed_count):-1)<<','<<(gp?(rig::value<std::uintptr_t>(read,g+0xe8).value_or(0)?1:0):-1)<<','<<(ga?(ga==ca?1:0):-1)<<','
         <<(gp?rig::value<std::int32_t>(read,g+0x1a0).value_or(-1):-1)<<','<<(gp?rig::value<std::int32_t>(read,g+0x1a4).value_or(-1):-1)<<','<<n.count<<','<<n.owner<<','<<n.active<<'\n';
    }
    static int scene_stop(std::uintptr_t base,unsigned side,std::uintptr_t game) {   // calls the manager only in the game that made the handle; v1116: a finished tail too
        auto& s=scenes_[side];int r=-2;
        if(s.handle && game && s.game==game) {r=scene_halt(base,game+0x1f5338,s.handle);if(r>0) ++scene_stops;else if(r<0) ++scene_faults;}
        s={};return r;
    }
    // k: 'F' fire, 'R' reload, 'D' dry pull (out of ammo). True when the scene runs.
    template<class Read> static bool scene_play(std::uintptr_t base,Read& read,unsigned side,std::uintptr_t own,held_copy::Kind kind,char k,std::uintptr_t game) {
        auto& s=scenes_[side];const bool reload=k=='R',dry=k=='D',crossbow=kind==held_copy::Kind::crossbow;
        const auto ent=rig::value<std::uintptr_t>(read,own+0x10).value_or(0);const auto id=ent && rig::pointer(ent)?rig::value<std::uint32_t>(read,ent+0xa8).value_or(0):0u;
        const auto before=diag::on()?scene_marks(base,read,own,kind):SceneMarks{};
        // v1117: no copy scene unless its WEAPON_FIRE can be swallowed (it would fire the copy a second time, from the camera)
        if(!NativeRangedFire::gate_copy_fire(base,read)) {++scene_fail;scene_row("scene_fail",side,k,0,5,0,0,before,SceneDiag{});return false;}
        float rate=1.f;std::uintptr_t scene=0;
        const bool got=id && (dry?ooa_of(base,own,&scene):scene_of(base+(reload?0x63bd90:crossbow?0x63bc00:0x44f1e0),own,reload,&rate,&scene));
        if(!got || !scene) {++scene_fail;if(id && !got) ++scene_faults;scene_row("scene_fail",side,k,0,got?2:1,0,scene,before,SceneDiag{});return false;}
        SceneDiag d{};   // a new shot or the reload replaces the scene, running or in its tail: as the engine sees it, then stopped before the new one starts
        if(s.handle) {d.prev=s.handle;if(game && s.game==game) {d.fin=scene_finished(base,game+0x1f5338,s.handle);d.state=scene_state(read,game+0x1f5338,s.handle);}d.halt=scene_stop(base,side,game);}
        auto& f=scene_fakes_[side];f.rec[1]=id;std::memset(reinterpret_cast<unsigned char*>(f.state.data())+0x24,0,4);
        std::uint32_t flags=8;f.body[0x370/4]=0;
        if(arm_actor_on()) if(const auto arm=arm_actor(base,read,side,ent)) {f.body[0x370/4]=arm;flags|=2;++arm_bound;}   // v1121: both groups, as the native scene (the arm clip's sounds)
        scene_cond_src_[side]=0;scene_cond_arg_[side]=0;
        s={own,game,0,k,false,GetTickCount64()};
        const bool ran=scene_drive(base,reinterpret_cast<std::uintptr_t>(f.state.data()),&s.handle,scene,flags);
        if(!ran || !s.handle) {++scene_fail;if(!ran) ++scene_faults;const auto h=s.handle;if(!ran) scene_stop(base,side,game);s={};scene_row("scene_fail",side,k,h,ran?4:3,0,scene,before,d);return false;}
        if(!s.cond) {if(comp_call(base+0x63a7c0,own,s.handle)) {s.cond=true;++scene_late;scene_cond_src_[side]=3;} else ++scene_faults;}   // the driver never asked: set them after play
        const int rated=!dry && std::isfinite(rate) && rate>0.f?scene_rate(base,game+0x1f5338,s.handle,rate):-2;if(rated<0 && rated!=-2) ++scene_faults;
        // v1120: no extra vslot 0x108 after a fire: the shot's own consume (vslot 0x140 = 0x639360) already ends in it, as on the native weapon
        ++(reload?scene_reload:dry?scene_dry:scene_fire);
        if(diag::on()) {   // rows only: the node read and the follow-up rows 150 ms / 1 s later
            d.node=scene_node(read,comp_anim(read,own));scene_row("scene",side,k,s.handle,rate,rated,scene,before,d);
            scene_after_[side]={GetTickCount64()+1000,s.handle,k,kind};scene_probe_[side]={GetTickCount64()+150,s.handle,k,kind};
        }
        return true;
    }
    // v1117, default since v1121 (kill switch build/no-copy-arm-actor): a hidden stand-in for PlayerLeftArm per hand, spawned raw (owner 0) from
    // the def of the player's own left arm entity (the FSM's body [fsm+0x300] +0x370 id, entity +0x2e8 decl: models/characters/player/<avatar>/
    // left_arm.def, class arkPlayer like the two arms the body spawns, with only animevolved_left_arm, midnight_proxy and audio components: no
    // physics / collision, no AI attention or target, no camera or HUD), kept at the copy so the arm clip's ae_postSoundEvent sounds (0x8cf620
    // case 170 -> 0x875ba0 -> message 169 -> its audio component 0x70a030) come from the copy. Safety: Hide 0x8784b0 (+0xd0 bit0 and the
    // 'not presented' bit1: the model leaves the render world, so no eye and no shadow; the def also sets noShadows / m_castShadows false),
    // re-hidden if anything shows it; +0xd4 |= 0x10, the transient mark the engine puts on the runtime parts it rebuilds itself (bolt 0x62b2ed,
    // upgrade parts 0x61a4c8 / 0x61a53d), which the handle serializer 0x3da950 and the entity filters 0x5ace32, 0x63f39b, 0x656a00,
    // 0x65e012, 0x65fa9c, 0x785874, 0x7b000b skip (+0xd2 bit0 / +0xd4 0x10; the save loop itself is not pinned down); removed at teardown,
    // gone with the level on a level change or load. It is never in the body's arm slots (+0x370 / +0x680) nor the player's entity slot.
    template<class Read> static std::uint32_t arm_actor(std::uintptr_t base,Read& read,unsigned side,std::uintptr_t copy) {
        auto& a=arm_actors_[side&1u];
        if(a.ent && !alive_entity(base,read,a.ent,a.id)) a={};
        std::array<float,12> at{};if(!copy || !read(copy+0x300,at.data(),sizeof(at))) return 0u;
        if(!a.ent) {
            const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290).value_or(0);const auto p=player_fsm(base,read);   // v1119: [[state+0x10]+0x300] = the FSM's body
            const auto body=p?rig::value<std::uintptr_t>(read,p+0x300).value_or(0):0;
            const auto aid=body && rig::pointer(body)?rig::value<std::uint32_t>(read,body+0x370).value_or(0):0u;
            const auto arm=game && aid && (aid>>16)<0x3fff?rig::value<std::uintptr_t>(read,game+0x3130b0+(aid>>16)*8ull).value_or(0):0;
            const auto decl=arm && alive_entity(base,read,arm,aid)?rig::value<std::uintptr_t>(read,arm+0x2e8).value_or(0):0;
            const auto e=decl && rig::pointer(decl)?spawn_raw(base,game,decl,at.data(),at.data()+3):0;
            if(!e) {++arm_failed;return 0;}
            if(!visible(base,read,e,false)) {remove_entity(base,e);++arm_failed;return 0u;}   // never a visible spare arm (an overridden Hide is skipped by visible())
            if(!mark_transient(e)) {remove_entity(base,e);++arm_failed;++transient_faults;return 0u;}   // never saved
            ++transient_marks;
            NativeRangedFire::note_arm(side&1u,e);
            a={e,rig::value<std::uint32_t>(read,e+0xa8).value_or(0),GetTickCount64()};++arm_spawned;
        }
        std::array<float,3> pos{at[0],at[1],at[2]};std::array<float,9> axis{};std::copy(at.begin()+3,at.end(),axis.begin());
        teleport<Read>(base,a.ent,pos,axis);
        if(!(rig::value<std::uint8_t>(read,a.ent+0xd0).value_or(1)&1) && visible(base,read,a.ent,false)) ++arm_rehides;   // something showed it: hidden again
        return GetTickCount64()-a.born>=2500?a.id:0u;   // bound once its components had time to start (a spawned weapon takes ~2 s)
    }
    static bool mark_transient(std::uintptr_t e) {
        __try {*reinterpret_cast<volatile std::uint8_t*>(e+0xd4)|=0x10;return true;} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
    static std::uintptr_t spawn_raw(std::uintptr_t base,std::uintptr_t game,std::uintptr_t decl,const float* pos,const float* axis) {
        static const std::array<float,3> zero{};
        __try {return reinterpret_cast<std::uintptr_t (__fastcall*)(std::uintptr_t,std::uintptr_t,const float*,const float*,std::uintptr_t,bool,const float*,const float*,const float*)>(
            base+0x8ae9b0)(game,decl,pos,axis,0,false,nullptr,zero.data(),zero.data());} __except(EXCEPTION_EXECUTE_HANDLER) {return 0;}
    }
    // Per side, per tick: ends a scene that finished, or whose copy is gone, hidden, dropped or replaced (or another game's); a new shot plays
    // the fire scene (not on a burst's follow-up shots while the burst's scene runs), a new reload the reload scene, a dry pull (v1117) the
    // out-of-ammo scene when nothing else plays on that hand.
    template<class Read> static void service_copy_scene(std::uintptr_t base,Read& read,unsigned side,std::uintptr_t own,held_copy::Kind kind,bool fired,bool reloading,bool dry) {
        auto& s=scenes_[side];auto& a=scene_after_[side];auto& p=scene_probe_[side];
        if(!s.handle && !a.due && !p.due && !(own && (fired || reloading || dry))) return;
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290).value_or(0);const auto now=GetTickCount64();
        if(s.handle && (s.comp!=own || s.game!=game || now-s.at>10000)) scene_stop(base,side,game);
        else if(s.handle && !s.done) {const int done=scene_finished(base,game+0x1f5338,s.handle);if(done<0) {++scene_faults;s={};} else if(done) s.done=true;}   // v1116: its tail stays ours to stop
        if(p.due && now>=p.due) {if(game) scene_probe_row(read,side,own,p,game);p={};}
        if(a.due && now>=a.due) {   // x: 1 tracked and running, 2 tracked in its tail, 0 not tracked; prev columns = this handle now
            SceneDiag d{a.handle};if(game) {d.fin=scene_finished(base,game+0x1f5338,a.handle);d.state=scene_state(read,game+0x1f5338,a.handle);}d.node=scene_node(read,comp_anim(read,own));
            scene_row("scene_after",side,a.kind,a.handle,s.handle==a.handle?(s.done?2:1):0,-9,0,scene_marks(base,read,own,a.wk),d);a={};}
        if(fired && !reloading && s.handle && !s.done && s.kind=='F' && NativeRangedFire::burst_follow_up(side)) fired=false;
        if(dry && (fired || reloading || (s.handle && !s.done))) dry=false;
        if(own && game && (fired || reloading || dry) && scenes_on() && scene_pinned(base,read)) scene_play(base,read,side,own,kind,reloading?'R':fired?'F':'D',game);
        else if(own && s.handle && !s.done && arm_actors_[side].ent && arm_actor_on()) arm_actor(base,read,side,rig::value<std::uintptr_t>(read,own+0x10).value_or(0));   // the stand-in follows the copy
        scene_running=(scenes_[0].handle && !scenes_[0].done?1u:0u)+(scenes_[1].handle && !scenes_[1].done?1u:0u);
    }
    // v1119 (sim v1118: the copy scenes fired their event keys at the copy actor, events.keys[1] = 200 x7, 201 x6, 202, 203, 204 x7, 205,
    // 242 x12, and the copy's handlers received none, recv[1] all 0). A weapon component registers its scene-event handlers only in its EQUIP
    // (component vslot 0x28: crossbow 0x62bc50, gun 0x44e390, each 0x810810 -> 0x810820(eventSys, entity id, event, {component, handler}))
    // and removes them in its unequip (vslot 0x30: 0x62bd20 / 0x44e570, 0x811160 -> 0x811170); the dispatcher 0x810000 finds handlers per
    // event in hash tables keyed by entity id (eventSys + event*0x18 + 0x1d20 table / +0x1d30 mask; node +0 id, +8 entries {obj, fn} 0x10 each,
    // +0x10 count, +0x18 next, sorted by id). A copy is never equipped (the equip also binds it to the player's arm and shows it), so nothing
    // listened at its entity id. Each hand's copy gets exactly the pairs its class's equip registers, on its own entity and with its own
    // component, while it is the hand's started copy (removed when it leaves the hand, before teardown removes it). The 200 pair stays
    // swallowed by NativeRangedFire's gate (the hand-aimed shot already left). eventSys = 0x810240() = [game]+0x1e8968.
    struct EventPair {std::uint32_t ev;std::uintptr_t fn,lea,mov;};   // the equip's own 'lea rax,[handler]' and 'mov r8d,event' (pinned)
    static constexpr std::array<EventPair,7> gun_pairs{{{0xc8,0x44f430,0x44e3b8,0x44e3d0},{0xc9,0x44f440,0x44e3eb,0x44e403},{0xca,0x44f3d0,0x44e41e,0x44e436},
        {0xcb,0x44f470,0x44e451,0x44e469},{0xcc,0x44f4b0,0x44e484,0x44e49c},{0xcd,0x44f4c0,0x44e4b7,0x44e4cf},{0xf2,0x44f3b0,0x44e4ea,0x44e502}}};
    static constexpr std::array<EventPair,3> crossbow_pairs{{{0xc8,0x62bfd0,0x62bc72,0x62bc8d},{0xc9,0x62bfe0,0x62bcaa,0x62bcc5},{0xcc,0x44f4b0,0x62bce2,0x62bcfd}}};
    struct CopyEvents {std::uintptr_t comp{},game{};std::uint32_t id{};bool crossbow{};unsigned added{};};
    static std::array<CopyEvents,2> copy_events_;inline static std::atomic<int> events_pin_{-1};
    inline static std::atomic<std::uint64_t> event_adds{},event_removes{},event_skips{},event_faults{};
    inline static std::array<std::atomic<int>,6> handler_census_{{{-1},{-1},{-1},{-1},{-1},{-1}}};   // [copy0 200, copy0 169, copy1 200, copy1 169, native 200, native 169]
    template<class Read> static bool events_pinned(std::uintptr_t base,Read& read) {
        if(const int p=events_pin_.load();p>=0) return p==1;
        bool ok=true;
        for(const auto* list:{static_cast<const EventPair*>(gun_pairs.data()),static_cast<const EventPair*>(crossbow_pairs.data())})
            for(unsigned i=0;i<(list==gun_pairs.data()?gun_pairs.size():crossbow_pairs.size());++i) {
                const auto& e=list[i];std::array<unsigned char,7> l{};std::array<unsigned char,6> m{};std::int32_t d{};std::uint32_t v{};
                if(!read(base+e.lea,l.data(),l.size()) || l[0]!=0x48 || l[1]!=0x8d || l[2]!=0x05 || !read(base+e.mov,m.data(),m.size()) || m[0]!=0x41 || m[1]!=0xb8) {ok=false;continue;}
                std::memcpy(&d,l.data()+3,4);std::memcpy(&v,m.data()+2,4);ok=ok && base+e.lea+7+d==base+e.fn && v==e.ev;
            }
        static constexpr std::array<unsigned char,16> reg{0x48,0x8b,0xc4,0x57,0x41,0x56,0x41,0x57,0x48,0x83,0xec,0x50,0x48,0xc7,0x40,0xb8};   // 0x810820 = 0x811170
        static constexpr std::array<unsigned char,14> sys{0x48,0x8b,0x05,0x49,0x50,0x19,0x03,0x48,0x05,0x68,0x89,0x1e,0x00,0xc3};
        std::array<unsigned char,16> a{},r{};std::array<unsigned char,14> g{};std::array<unsigned char,4> fa{},fr{};
        ok=ok && read(base+0x810820,a.data(),a.size()) && a==reg && read(base+0x811170,r.data(),r.size()) && r==reg && read(base+0x810240,g.data(),g.size()) && g==sys
            && read(base+0x810848,fa.data(),4) && fa==std::array<unsigned char,4>{0xc6,0x40,0xc4,0x01} && read(base+0x811198,fr.data(),4) && fr==std::array<unsigned char,4>{0xc6,0x40,0xc4,0x00};
        events_pin_=ok?1:0;return ok;
    }
    static bool event_register(std::uintptr_t base,bool add,std::uint32_t id,std::uint32_t ev,std::uintptr_t comp,std::uintptr_t fn) {
        struct Pair {std::uintptr_t obj,fn;};const Pair pair{comp,fn};
        __try {const auto sys=reinterpret_cast<std::uintptr_t (__fastcall*)()>(base+0x810240)();if(!sys) return false;
            reinterpret_cast<void (__fastcall*)(std::uintptr_t,std::uint32_t,std::uint32_t,const Pair*)>(base+(add?0x810820:0x811170))(sys,id,ev,&pair);return true;}
        __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
    // Handlers registered for (event, entity id) in the dispatcher's table, as 0x810000 looks them up: -1 unreadable. With comp/fn, only that pair.
    template<class Read> static int handlers(std::uintptr_t base,Read& read,std::uint32_t ev,std::uint32_t id,std::uintptr_t comp=0,std::uintptr_t fn=0) {
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290).value_or(0);if(!game || !id) return -1;
        const auto at=game+0x1e8968+ev*0x18ull;const auto table=rig::value<std::uintptr_t>(read,at+0x1d20).value_or(0);const auto mask=rig::value<std::int32_t>(read,at+0x1d30);
        if(!table || !mask) return -1;
        auto node=rig::value<std::uintptr_t>(read,table+static_cast<std::uintptr_t>(static_cast<std::int64_t>(*mask)&id)*8ull).value_or(0);
        for(unsigned hop=0;node && hop<64;++hop) {
            const auto key=rig::value<std::int32_t>(read,node);if(!key) return -1;
            if(*key<static_cast<std::int32_t>(id)) {node=rig::value<std::uintptr_t>(read,node+0x18).value_or(0);continue;}
            if(*key>static_cast<std::int32_t>(id)) return 0;
            const auto data=rig::value<std::uintptr_t>(read,node+8).value_or(0);const auto n=rig::value<std::uint32_t>(read,node+0x10).value_or(0)&0xffffffu;
            if(!comp) return static_cast<int>(n);
            int found=0;for(unsigned i=0;data && i<n && i<64;++i) found+=rig::value<std::uintptr_t>(read,data+i*0x10ull)==comp && rig::value<std::uintptr_t>(read,data+i*0x10ull+8)==fn?1:0;
            return found;
        }
        return 0;
    }
    template<class Read> static void copy_events(std::uintptr_t base,Read& read,unsigned side,std::uintptr_t own,std::uintptr_t ent,held_copy::Kind kind) {
        auto& c=copy_events_[side];const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290).value_or(0);
        if(c.comp && (c.comp!=own || c.game!=game)) {   // left the hand: the pairs go (by id: the entity is never read)
            if(c.game==game) {const auto* list=c.crossbow?crossbow_pairs.data():gun_pairs.data();const unsigned n=c.crossbow?3u:7u;
                for(unsigned i=0;i<n;++i) if(event_register(base,false,c.id,list[i].ev,c.comp,base+list[i].fn)) ++event_removes;else ++event_faults;}
            c={};
        }
        if(!own || c.comp || !game || !events_pinned(base,read)) return;
        const auto id=rig::value<std::uint32_t>(read,ent+0xa8).value_or(0);if(!id) return;
        const bool crossbow=kind==held_copy::Kind::crossbow;const auto* list=crossbow?crossbow_pairs.data():gun_pairs.data();const unsigned n=crossbow?3u:7u;
        c={own,game,id,crossbow,0};
        for(unsigned i=0;i<n;++i) {
            if(list[i].ev==0xc8 && NativeRangedFire::gate_state()!=1) continue;   // WEAPON_FIRE only behind the gate (else a second, camera-aimed shot)
            if(handlers(base,read,list[i].ev,id,own,base+list[i].fn)>0) {++event_skips;continue;}   // already there (never twice)
            if(event_register(base,true,id,list[i].ev,own,base+list[i].fn)) {++event_adds;++c.added;} else ++event_faults;
        }
    }
    template<class Read> static void copy_events_drop(std::uintptr_t base,Read& read) {   // teardown, before the copies are removed
        for(unsigned side=0;side<2;++side) {copy_events(base,read,side,0,0,held_copy::Kind::other);equip_anim(base,read,side,0);}
    }
    // v1123 (user, headset v1122: the copy sounds right but its body does not play the original's animations; static RE + live reads of the
    // v1122c sim game): a weapon's start 0x61ac10 marks its animation component start-suspended (0x61adb6: 0x7e7ab0(anim, 1); suspend count
    // = component flags +0x1c bits 6-26, state bits 4-5), and the arkCpntAnimEvolvedFactory ([mgr+0x158]) walks only its active index list
    // (+0x10) in its stage jobs: graph evaluation and the palette upload 0x952ee0 -> 0x550a00 -> 0x541270 -> 0x25efe0. Only the EQUIP
    // 0x61aed0 resumes it (0x61af85..0x61afa5: unless the weapon component's flag bit 30, Resume 0x7e79a0 on the handle at comp+0x20); the
    // holster 0x61b010 suspends it again (0x61b0b7..0x61b0cd: 0x7e77e0). A copy is never equipped: in the hand its component stayed suspended
    // (v1122c: HELD_LEFT anim flags a800006a = count 1, state 2, absent from the factory list, which holds the arms' a000000a), so the scenes
    // set its clips and nothing evaluated them. The hand's started copy now gets the equip's Resume once and, when it leaves the hand, the
    // holster's Suspend (Resume leaves a running component as it is; the handle goes through the engine's 0x3da910, so a removed copy is
    // never touched). build/no-copy-anim turns it off (read once).
    struct CopyAnim {std::array<unsigned char,16> handle{};std::uintptr_t comp{},game{};};
    static std::array<CopyAnim,2> copy_anim_;inline static std::atomic<int> anim_pin_{-1},anim_knob_{-1};
    inline static std::array<std::atomic<int>,2> anim_seen_{{{-1},{-1}}};   // the hand copy's animation component: state*100 + suspend count (0 = running), -1 none
    inline static std::atomic<std::uint64_t> anim_resumes{},anim_suspends{},anim_faults{};
    static bool anim_on() {
        if(anim_knob_.load()<0) {if(report_dir_.empty()) return false;std::error_code ec;anim_knob_=std::filesystem::exists(report_dir_.parent_path()/"build"/"no-copy-anim",ec)?1:0;}
        return anim_knob_.load()==0;
    }
    template<class Read> static bool anim_pinned(std::uintptr_t base,Read& read) {
        if(const int p=anim_pin_.load();p>=0) return p==1;
        const auto calls=[&](std::uintptr_t at,std::uintptr_t to) {std::array<unsigned char,5> c{};std::int32_t d{};
            return read(base+at,c.data(),c.size()) && (c[0]==0xe8 || c[0]==0xe9) && (std::memcpy(&d,c.data()+1,4),at+5+static_cast<std::intptr_t>(d)==to);};
        bool ok=true;
        static constexpr std::array<std::array<std::uintptr_t,2>,2> thunks{{{0x7e79a0,0x7e79c0},{0x7e77e0,0x7e7800}}};
        for(const auto& [at,to]:thunks) {   // Resume / Suspend: mov rdx,[game]; mov rdx,[rdx+0x1e8960]; jmp
            std::array<unsigned char,14> b{};std::int32_t d{};ok=ok && read(base+at,b.data(),b.size()) && b[0]==0x48 && b[1]==0x8b && b[2]==0x15
                && (std::memcpy(&d,b.data()+3,4),at+7+static_cast<std::intptr_t>(d)==0x39a5290) && b[7]==0x48 && b[8]==0x8b && b[9]==0x92 && b[10]==0x60 && b[11]==0x89 && b[12]==0x1e && b[13]==0
                && calls(at+14,to);
        }
        static constexpr std::array<unsigned char,16> resolve{0x40,0x53,0x48,0x83,0xec,0x20,0x8b,0x01,0x83,0xf8,0xff,0x74,0x1e,0x48,0x8b,0x59};
        static constexpr std::array<unsigned char,19> equip{0x8b,0x43,0x1c,0xc1,0xe8,0x1e,0xa8,0x01,0x75,0x1b,0x48,0x8d,0x4b,0x20,0xba,0x01,0,0,0};
        std::array<unsigned char,16> r{};std::array<unsigned char,19> e{};
        ok=ok && read(base+0x3da910,r.data(),r.size()) && r==resolve && read(base+0x61af85,e.data(),e.size()) && e==equip
            && calls(0x61af98,0x3da910) && calls(0x61afa5,0x7e79a0) && calls(0x61b0c0,0x3da910) && calls(0x61b0cd,0x7e77e0);
        anim_pin_=ok?1:0;return ok;
    }
    static int anim_call(std::uintptr_t base,std::uintptr_t fn,const unsigned char* handle) {   // 1 called, 0 the handle no longer resolves, -1 fault
        __try {const auto a=reinterpret_cast<std::uintptr_t (__fastcall*)(const void*,int)>(base+0x3da910)(handle,1);
            if(!a) return 0;reinterpret_cast<void (__fastcall*)(std::uintptr_t)>(base+fn)(a);return 1;} __except(EXCEPTION_EXECUTE_HANDLER) {return -1;}
    }
    // own = the hand's started copy component (0: none). Per game tick, beside copy_events.
    template<class Read> static void equip_anim(std::uintptr_t base,Read& read,unsigned side,std::uintptr_t own) {
        auto& c=copy_anim_[side];const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290).value_or(0);
        if(c.comp && (c.comp!=own || c.game!=game)) {   // left the hand: the holster's Suspend, in the game the handle belongs to
            if(c.game==game) {const int r=anim_call(base,0x7e77e0,c.handle.data());if(r>0) ++anim_suspends;else if(r<0) ++anim_faults;}
            c={};
        }
        const auto anim=own?comp_anim(read,own):0;const auto af=anim?rig::value<std::uint32_t>(read,anim+0x1c):std::nullopt;
        anim_seen_[side]=af?static_cast<int>((*af>>4&3u)*100u+(*af>>6&0x1fffffu)):-1;
        if(!own || c.comp || !game || !af || !anim_on() || !anim_pinned(base,read)) return;
        if(rig::value<std::uint32_t>(read,own+0x1c).value_or(1u<<30)>>30&1u) return;   // the equip's own test
        if((*af&0xcu)<8u) return;   // not started yet: Resume would only log 'tried to resume while being stopped'
        CopyAnim n{{},own,game};if(!read(own+0x20,n.handle.data(),n.handle.size())) return;
        const int r=anim_call(base,0x7e79a0,n.handle.data());
        if(r>0) {c=n;++anim_resumes;} else if(r<0) ++anim_faults;
    }
    // Per game tick, before the 250 ms gate: each hand's held copy plays its parts on its shots and reloads (and the looping ones), and the
    // crossbow copy keeps its loaded bolt.
    template<class Read> static void service_copy_state(std::uintptr_t base,Read& read) {
        static const bool pinned=[&]{static constexpr std::array<unsigned char,16> code{0x48,0x89,0x5c,0x24,0x20,0x56,0x48,0x83,0xec,0x50,0x48,0x8b,0x41,0x50,0x8b,0x49};
            std::array<unsigned char,16> got{};return read(base+0x61a650,got.data(),got.size()) && got==code;}();
        // v1118: the weapon-event receivers / senders are counted from the start of play (not only from the first copy scene), against the
        // player's own pistol and crossbow (looked up twice a second)
        if(scenes_on() && scene_pinned(base,read)) NativeRangedFire::gate_copy_fire(base,read);
        bool now_census=false;
        if(const auto now=GetTickCount64();now-natives_noted_>=500) {natives_noted_=now;now_census=diag::on();
            std::uint32_t nid=0;
            for(const auto k:{held_copy::Kind::pistol,held_copy::Kind::crossbow}) {const auto c=native_equipment(base,read,k);const auto e=c?rig::value<std::uintptr_t>(read,c+0x10).value_or(0):0;
                NativeRangedFire::note_native(static_cast<unsigned>(k),c,e);if(e && !nid && c && started_weapon(read,c)) nid=rig::value<std::uint32_t>(read,e+0xa8).value_or(0);}
            if(now_census) {handler_census_[4]=nid?handlers(base,read,0xc8,nid):-1;handler_census_[5]=nid?handlers(base,read,0xa9,nid):-1;}}
        if constexpr(game_traits::ranged_player_weapon_is_voltaic) {CrashOperation operation("voltaic native ammo");try {publish_native_voltaic_ammo(base,read);} catch(...) {++voltaic_ammo_faults;}}   // v1560
        for(unsigned side=0;side<2;++side) {
            const auto& h=held_[side];std::uintptr_t ent=0;std::uint32_t id=0;held_copy::Kind kind=held_copy::Kind::other;
            if(h.pe>=0 && h.pe<static_cast<int>(pool_.size()) && h.shown && pool_[h.pe].ent && pool_[h.pe].def) {ent=pool_[h.pe].ent;id=pool_[h.pe].id;kind=held_copy::kind_of(pool_[h.pe].def);}
            if(ent && !alive_entity(base,read,ent,id)) ent=0;
            const auto own=ent && kind!=held_copy::Kind::other && kind!=held_copy::Kind::sword?own_weapon(base,read,ent,kind):0;
            NativeRangedFire::set_copy_comp(side,own && started_weapon(read,own)?own:0,ent);
            if(scenes_on()) {CrashOperation operation("native copy events");try {copy_events(base,read,side,own && started_weapon(read,own)?own:0,ent,kind);} catch(...) {++event_faults;}}
            {CrashOperation operation("native copy anim");try {equip_anim(base,read,side,own && started_weapon(read,own)?own:0);} catch(...) {++anim_faults;}}   // v1123
            if(now_census) {   // v1119 diagnostics: handlers at the copy's id for 200 and 169 (the audio component's sound message)
                const auto cid=ent?rig::value<std::uint32_t>(read,ent+0xa8).value_or(0):0u;
                if(own && cid) {handler_census_[side*2]=handlers(base,read,0xc8,cid);handler_census_[side*2+1]=handlers(base,read,0xa9,cid);}   // v1121: kept after the copy goes
            }
            if(own) {
                auto& seen=real_seen_[side];
                const auto shot=NativeRangedFire::shot_serial(side),reload=NativeRangedFire::reload_serial(side),dry=NativeRangedFire::dry_serial(side);
                if(seen.comp!=own) seen={own,shot,reload,dry};
                const bool fired=seen.shot!=shot,reloading=seen.reload!=reload,dry_pull=seen.dry!=dry;
                seen.shot=shot;seen.reload=reload;seen.dry=dry;
                // v1120 (sim v1119: recv[1] = 200 x7, 201 x7, 202, 203, 204 x7, 205, 242 x2: the scene events reach the copy's own component):
                // with its handlers registered (copy_events) the copy plays its upgrade animations as the native does, from the scene's
                // UPGRADE_ANIMATE_FOR_FIRE / _RELOAD (0x44f4b0 / 0x44f4c0 -> 0x61a650 3 / 4), and the LOOPING ones (1) only where the native weapon's
                // own per-tick think calls them (gun 0x44f240; the crossbow think 0x62bf40 never does). The stand-in calls stay the fallback.
                const bool engine=copy_events_[side].comp==own && copy_events_[side].added>0;
                if(!engine) {stand_in_type(base,own,fired?3:-1);stand_in_type(base,own,reloading?4:-1);}
                if(!engine || kind!=held_copy::Kind::crossbow) stand_in_type(base,own,1);
                if(arm_actor_on()) arm_actor(base,read,side,ent);   // the stand-in arm exists (and follows the copy) before the first scene needs it
                {CrashOperation operation("native copy scene");try {service_copy_scene(base,read,side,own,kind,fired,reloading,dry_pull);} catch(...) {++scene_faults;}}
                if(kind==held_copy::Kind::crossbow && !engine) { // its own bolt: hidden while the hand's magazine is empty or reloading
                    // (v1120: with the engine's handlers the bolt follows the copy's own magazine as on the native weapon: consume 0x639360 and
                    // reload 0x63a2b0 both end in vslot 0x108 = 0x62b990, which shows or hides the bolt; the reload at the scene's RELOAD key)
                    const auto bolt=rig::value<std::uintptr_t>(read,own+0x160).value_or(0);const auto bid=bolt?rig::value<std::uint32_t>(read,bolt+0xa8).value_or(0):0u;
                    if(bolt && alive_entity(base,read,bolt,bid)) {
                        const bool want=NativeRangedFire::loaded(side);const auto f=rig::value<std::uint8_t>(read,bolt+0xd0).value_or(0);
                        if(want==((f&1)!=0)) visible(base,read,bolt,want);   // +0xd0 bit 0 = hidden (what NativeWeaponHands' mirror reads)
                    }
                }
                try {service_bolt(base,read,side,0,0,0);} catch(...) {}
                continue;
            }
            {CrashOperation operation("native copy scene");try {service_copy_scene(base,read,side,0,kind,false,false,false);} catch(...) {++scene_faults;}}   // no real copy in the hand: its scene ends
            if(pinned && ent) for(auto& u:ups_) if(u.ent==ent && u.id==id) {
                const auto shot=NativeRangedFire::shot_serial(side),reload=NativeRangedFire::reload_serial(side);
                if(u.side!=static_cast<int>(side)) {u.side=static_cast<int>(side);u.shot_seen=shot;u.reload_seen=reload;}
                if(shot!=u.shot_seen) {u.shot_seen=shot;copy_anim(base,u,3);}
                if(reload!=u.reload_seen) {u.reload_seen=reload;copy_anim(base,u,4);}
                copy_anim(base,u,1);
            }
            // 2026-11-27: the forearm copy shows the hand's ammo (service_voltaic_ammo; DOTO only)
            if constexpr(game_traits::ranged_player_weapon_is_voltaic) {CrashOperation operation("voltaic copy ammo");
                try {service_voltaic_ammo(base,read,side,ent && kind==held_copy::Kind::crossbow?ent:0,id);} catch(...) {++voltaic_ammo_faults;}}
            // DOTO: the crossbow kind is the Voltaic Gun, which has no loaded bolt to show on a copy (its comp+0x160 is no bolt entity)
            const bool bolt_kind=kind==held_copy::Kind::crossbow && !game_traits::ranged_player_weapon_is_voltaic;
            const auto comp=ent && bolt_kind?native_equipment(base,read,held_copy::Kind::crossbow):0;
            try {service_bolt(base,read,side,bolt_kind?ent:0,id,comp);} catch(...) {++upgrade_faults;}
        }
    }
    // The copy's own weapon component (a real weapon copy, v1096): 0 for a model-only copy.
    template<class Read> static std::uintptr_t own_weapon(std::uintptr_t base,Read& read,std::uintptr_t ent,held_copy::Kind kind) {
        const auto comps=ent?rig::list(read,ent+0x268,4096):std::nullopt;if(!comps) return 0;
        for(unsigned i=0;i<comps->packed_count && i<48;++i) {
            const auto c=rig::value<std::uintptr_t>(read,comps->data+i*8ull);
            if(c && *c && rig::typed(read,base,*c,kind==held_copy::Kind::crossbow?0x1b9cbf8:0x1b53f58) && rig::value<std::uintptr_t>(read,*c+0x10)==ent) return *c;
        }
        return 0;
    }
    template<class Read> static bool started_weapon(Read& read,std::uintptr_t comp) {
        const auto id=comp?rig::value<rig::Identity>(read,comp+0x18):std::nullopt;
        return id && id->generation!=-1 && (id->flags&3u)==2u;
    }
    struct ItemList {const std::uintptr_t* data;std::uint32_t count,capacity;}; // an idList<const arkInventoryItem*> as 0x61a750 reads it (+0 data, +8 count)
    // v1145 (headset v1144 fatal crash at a load: game 0x884a48 via the equipment component's upgrade loop 0x61ae10 -> 0x61b317 on the COPY's component):
    // 0x61a750 grows m_upgrades (+0x58 count, low 24 bits) BEFORE it calls AttachUpgrade for the new entry, so an attach that faults leaves a counted,
    // half-built entry; every later pass re-faulted on it (124 caught) and the game's own load teardown walked it and died. A fault while the list grew
    // now takes that last entry back out (count - 1, the 0x28-byte entry zeroed) - the entries before it were complete when it was counted.
    static bool set_upgrades(std::uintptr_t comp,const ItemList* add,const ItemList* remove) {
        std::uint32_t before=0;
        __try {before=*reinterpret_cast<const std::uint32_t*>(comp+0x58);} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
        __try {const auto vt=*reinterpret_cast<const std::uintptr_t*>(comp);
            reinterpret_cast<void (__fastcall*)(std::uintptr_t,const ItemList*,const ItemList*)>(*reinterpret_cast<const std::uintptr_t*>(vt+0xd8))(comp,add,remove);return true;}
        __except(EXCEPTION_EXECUTE_HANDLER) {}
        __try {
            auto* count=reinterpret_cast<std::uint32_t*>(comp+0x58);const std::uint32_t now=*count,n=now&0xffffffu,was=before&0xffffffu;
            if(n>was && n<=64) {
                const auto data=*reinterpret_cast<const std::uintptr_t*>(comp+0x50);
                if(data) d2vr::seh_memset(reinterpret_cast<void*>(data+(n-1)*0x28ull),0,0x28);
                *count=(now&~0xffffffu)|(n-1);++upgrade_rollbacks;
            }
        } __except(EXCEPTION_EXECUTE_HANDLER) {}
        return false;
    }
    // The game's own upgrade change on the copy's component (vslot 0xd8 = 0x638020: unload, 0x61a750 detach the removed / grow m_upgrades
    // and AttachUpgrade each added item, vslot 0x100 refresh (modifiers, bolt), vslot 0x148 reload): the player weapon's items, shared.
    template<class Read> static void real_upgrades(std::uintptr_t base,Read& read,std::uintptr_t comp,const std::array<std::uintptr_t,max_upgrades>& want,unsigned wn) {
        if(!wn || !started_weapon(read,comp)) return;
        std::array<std::uintptr_t,max_upgrades> have{};unsigned hn=0;
        if(const auto list=rig::list(read,comp+0x50,64)) for(unsigned i=0;i<list->packed_count && hn<have.size();++i)
            if(const auto item=rig::value<std::uintptr_t>(read,list->data+i*0x28ull);item && *item) have[hn++]=*item;
        std::array<std::uintptr_t,max_upgrades> add{},remove{};unsigned an=0,rn=0;
        for(unsigned i=0;i<wn;++i) if(std::find(have.begin(),have.begin()+hn,want[i])==have.begin()+hn) add[an++]=want[i];
        for(unsigned i=0;i<hn;++i) if(std::find(want.begin(),want.begin()+wn,have[i])==want.begin()+wn) remove[rn++]=have[i];
        if(!an && !rn) {try {real_parts_audit(base,read,comp);} catch(...) {++upgrade_faults;}return;}   // v1111: wired already: prove the parts, repair the far ones
        // v1145: a component whose upgrade change faulted is never asked again (v1144: 124 retries, each re-faulting); a rebuilt copy is a new component.
        for(const auto f:upgrade_failed_) if(f==comp) return;
        for(unsigned i=0;i<an;++i) {   // every added item must be readable: its vtable and the vtable's first slot (the attach faulted on an unreadable item)
            const auto vt=rig::value<std::uintptr_t>(read,add[i]);if(!vt || !rig::pointer(*vt) || !rig::value<std::uintptr_t>(read,*vt)) {++upgrade_faults;return;}
        }
        const ItemList a{add.data(),an,an<<8},r{remove.data(),rn,rn<<8};
        if(set_upgrades(comp,&a,&r)) ++real_upgrade_sets;else {++upgrade_faults;upgrade_failed_[upgrade_failed_next_++%upgrade_failed_.size()]=comp;}
    }
    // v1111 (user, headset v1100/v1110: the second-hand copy and the dropped weapon showed the BASE model although set_upgrades had run once per
    // copy and the copy's list matched the player's; nothing ever looked at the parts): every part in the copy's m_upgrades (+0x50, stride 0x28,
    // static part +0x10, animated part +0x18) and the loaded bolt (+0x160) is audited each pass: hidden (+0xd0 bit0) -> shown; farther than 0.3 m
    // from the copy -> bound again at the place measured on the player's own weapon (place_of, as the model-only path binds), untagged, in the
    // copy's frame. Gauges in status guns.parts = [near, far, unhidden, rebound, bolt_far]; rows in artifacts/real-parts.csv (one per part per second).
    template<class Read> static void real_parts_audit(std::uintptr_t base,Read& read,std::uintptr_t comp) {
        const auto copy=rig::value<std::uintptr_t>(read,comp+0x10).value_or(0);const auto cf=copy?entity_frame(read,copy):std::nullopt;
        const auto list=rig::list(read,comp+0x50,64);if(!cf || !list) return;
        const auto now=GetTickCount64();auto& stamp=parts_logged_[(comp>>4)&7u];const bool log=diag::on() && now-stamp>=1000;if(log) stamp=now;   // v1117: rows only with build/diagnostics
        std::ofstream o;if(log) o.open(report_dir_/"real-parts.csv",std::ios::app);
        static const char empty_tag[1]{};const std::uintptr_t tag=reinterpret_cast<std::uintptr_t>(empty_tag);
        unsigned near_n=0,far_n=0;
        const auto row=[&](const char* what,unsigned i,unsigned k,std::uintptr_t e,std::uint8_t fl,double dist,std::uintptr_t master,int joint,const std::string& name) {
            if(!log || !o) return;
            o<<now<<','<<what<<','<<std::hex<<copy<<','<<comp<<std::dec<<','<<i<<','<<k<<','<<std::hex<<e<<std::dec<<','<<unsigned(fl)<<','<<dist<<','<<(master==copy?"copy":master?"other":"none")<<','<<joint<<','<<name<<'\n';};
        const auto audit=[&](const char* what,unsigned i,unsigned k,std::uintptr_t e,std::uintptr_t decl,const std::string& name)->void {
            const auto pid=rig::value<std::uint32_t>(read,e+0xa8);if(!pid || !alive_entity(base,read,e,*pid)) return;
            const auto fl=rig::value<std::uint8_t>(read,e+0xd0).value_or(0);
            const auto bind=rig::value<std::uintptr_t>(read,e+0x358).value_or(0);
            const auto master=bind && rig::pointer(bind)?rig::value<std::uintptr_t>(read,bind+0x3c8).value_or(0):0;const int joint=bind && rig::pointer(bind)?rig::value<std::int16_t>(read,bind+0x3d0).value_or(-9):-9;
            const auto pf=entity_frame(read,e);const double dist=pf?length(pf->position-cf->position):-1.0;
            row(what,i,k,e,fl,dist,master,joint,name);
            if(fl&1) {if(k<2 && visible(base,read,e,true)) ++real_parts_unhid;}   // v1113: the bolt's visibility belongs to service_copy_state (hidden while the hand reloads)
            if(!pf || dist<0) return;
            if(dist<.3) {++near_n;return;}
            ++far_n;if(k>1) {++real_bolt_far;return;}   // the bolt: the game's own refresh (0x62b240) places it; only counted
            const auto pl=decl?place_of(decl,k):nullptr;if(!pl) return;
            alignas(16) std::array<float,3> pos{float(pl->local.position.x),float(pl->local.position.y),float(pl->local.position.z)};alignas(16) std::array<float,9> m{};
            for(unsigned r=0;r<3;++r) {m[r*3]=float(pl->local.basis[r].x);m[r*3+1]=float(pl->local.basis[r].y);m[r*3+2]=float(pl->local.basis[r].z);}
            reinterpret_cast<void (__fastcall*)(std::uintptr_t,std::uintptr_t,const std::uintptr_t*,const float*,const float*,bool)>(base+0x875e80)(copy,e,&tag,pos.data(),m.data(),true);
            ++real_parts_rebound;};
        for(unsigned i=0;i<list->packed_count && i<max_upgrades;++i) {
            const auto at=list->data+i*0x28ull;const auto item=rig::value<std::uintptr_t>(read,at);
            const auto decl=item && rig::pointer(*item)?rig::value<std::uintptr_t>(read,*item).value_or(0):0;
            std::string name;if(log && decl) {const auto n=rig::value<std::uintptr_t>(read,decl+0x8);std::array<char,96> t{};if(n && rig::pointer(*n) && read(*n,t.data(),t.size()-1)) {name=t.data();for(auto& c:name) if(c==',' || c<32) c='_';}}
            for(unsigned k=0;k<2;++k) if(const auto part=rig::value<std::uintptr_t>(read,at+0x10+8ull*k);part && *part) audit("part",i,k,*part,decl,name);
        }
        if(rig::typed(read,base,comp,0x1b9cbf8)) if(const auto bolt=rig::value<std::uintptr_t>(read,comp+0x160);bolt && *bolt && rig::pointer(*bolt)) audit("bolt",99,2,*bolt,0,log?entity_decl_name(read,*bolt):std::string{});
        if(log && o) {const auto anim=rig::value<std::uintptr_t>(read,comp+0x20).value_or(0);   // v1112: whether the copy's body can animate at all
            o<<now<<",anim,"<<std::hex<<copy<<','<<comp<<std::dec<<",0,0,"<<std::hex<<anim<<std::dec<<','<<(anim && rig::pointer(anim)?(rig::value<std::uint32_t>(read,anim+0x1c).value_or(0)&3u):9u)<<",-1,"
             <<(anim?"comp":"none")<<','<<int(rig::value<std::uint8_t>(read,copy+0x288).value_or(0))<<",anim_component\n";}
        real_parts_near=near_n;real_parts_far=far_n;
    }
    inline static std::atomic<std::uint64_t> real_parts_near{},real_parts_far{},real_parts_unhid{},real_parts_rebound{},real_bolt_far{};inline static std::array<std::uint64_t,8> parts_logged_{};
    // v1099 (sim v1098: the real copies sat at the player's origin, ent_pos = model_pos = the player, bind master = the player at joint 2): a
    // weapon owned by the player is bound to the player by its own components, so the mod's teleports never moved it. Each real copy is bound
    // instead (0x875e80, no tag, zero offset, identity: joint index -1) to a hidden anchor of its own (the kind's *_midnight.def, spawned raw)
    // that teleport() moves wherever the copy is placed; re-bound whenever its master is not the anchor. An anchor goes with its copy.
    struct Anchor {std::uintptr_t copy{},anchor{};std::uint32_t copy_id{},anchor_id{};bool player_bound{};std::uint64_t bind_retry_ms{};bool mirror{};};   // mirror: made for a mirror copy (v1595)
    static std::array<Anchor,16> anchors_;
    // v1593 (user, headset v1589-v1591: "the copy weapon leaves the hand in a slide"; binding.sanity gap 5.4-7.4 m): service() runs only while
    // the camera is the player's own; in the crouch-slide (native camera mode 14, authored, 0.5-0.8 s) nothing teleports the copy, it stays where
    // the slide began, behind the camera, culled, so the draw-time placement has no draw to place. Both attempts to move it DURING the slide
    // crashed the game in Havok narrow-phase tasks: nothing may be called in that window. So a copy a hand HOLDS is bound to the PLAYER entity
    // instead of its anchor (0x875e80, empty tag: joint -1, as the engine itself binds an owned weapon to the player), and each scoped frame only
    // refreshes the bind's local frame in place (the copy's reference frame +0x3d4 offset, +0x3e0 quat x,y,z,w: NativeHeldObject::anchor's write,
    // origin = master+0x300 + offset x master axis rows, axis = ToMat3(quat) x master axis). The engine's own bind update then carries the copy
    // with the player through frames the mod does not run in. The local frame is the hand target WITHOUT the predicted step and turn
    // (held_copy::carry): the bind adds the real ones after this tick's physics. Whatever places the copy in the world again (teleport():
    // park, throw, pool, hip) or stops holding it (service_held's sweep) binds it back to its anchor first: from there on, the state before.
    // Only copies that have an anchor (real copies, service_anchors; DOTO's forearm copies; v1594 every other held copy, service_held_anchors)
    // are bound: the anchor is the way back.
    // Knob build/no-copy-player-bind (player_bind(false)): nothing here runs.
    inline static std::atomic<bool> player_bind_{true};
    inline static std::atomic<std::uint64_t> player_binds{},player_refreshes{},player_unbinds{},player_bind_failures{};
public:
    struct BindLocal {std::array<float,3> off{};std::array<float,9> rows{};std::array<float,4> xyzw{};bool ok{};};
    // `world` in the master's frame, as the bind takes it: offset, axis rows (L x M = T) and the same rotation as a unit quat (x,y,z,w).
    static BindLocal bind_local(const held_copy::Pose& master,const held_copy::Pose& world) noexcept {
        BindLocal b{};if(!held_copy::valid(master) || !held_copy::valid(world)) return b;
        const auto l=held_copy::to_local(master,world);
        b.off={static_cast<float>(l.position.x),static_cast<float>(l.position.y),static_cast<float>(l.position.z)};
        for(unsigned i=0;i<3;++i) {b.rows[i*3]=static_cast<float>(l.basis[i].x);b.rows[i*3+1]=static_cast<float>(l.basis[i].y);b.rows[i*3+2]=static_cast<float>(l.basis[i].z);}
        for(const float c:b.off) if(!(std::abs(c)<4.f)) return b;   // a hand is never 4 m from the player (NativeHeldObject::anchor's limit)
        const auto q=dvr::grab::quat_from_rot(b.rows.data());b.xyzw={q.x,q.y,q.z,q.w};
        const float norm=std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z+q.w*q.w);
        if(!std::isfinite(norm) || !(std::abs(norm-1.f)<1e-3f)) return b;
        for(float& c:b.xyzw) c/=norm;
        b.ok=true;return b;
    }
private:
    static bool write_bind_local(std::uintptr_t rf,const float* off,const float* xyzw) noexcept {
        __try {
            if(std::memcmp(reinterpret_cast<const void*>(rf+0x3d4),off,12)==0 && std::memcmp(reinterpret_cast<const void*>(rf+0x3e0),xyzw,16)==0) return true;   // v1593 review: unchanged
            std::memcpy(reinterpret_cast<void*>(rf+0x3d4),off,12);std::memcpy(reinterpret_cast<void*>(rf+0x3e0),xyzw,16);return true;}
        __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
    using BindFn=void (__fastcall*)(std::uintptr_t,std::uintptr_t,const std::uintptr_t*,const float*,const float*,bool);
    static void player_unbind(std::uintptr_t base,Anchor& an) {   // the copy on its anchor again (service_anchors' own bind)
        static const char empty_tag[1]{};const std::uintptr_t tag=reinterpret_cast<std::uintptr_t>(empty_tag);
        alignas(16) static const std::array<float,3> zero{};alignas(16) static const std::array<float,9> identity{1,0,0,0,1,0,0,0,1};
        reinterpret_cast<BindFn>(base+0x875e80)(an.anchor,an.copy,&tag,zero.data(),identity.data(),true);
        an.player_bound=false;++player_unbinds;
    }
    // The held copy `e` at `still` (its hand target before the predicted step and turn) through a bind to the player. false = not bound: the
    // caller teleports as before (teleport() takes a bound copy back to its anchor). pos/axis: the predicted target, where the anchor waits.
    template<class Read> static bool player_bind_place(std::uintptr_t base,Read& read,std::uintptr_t e,const held_copy::Pose& still,
            const std::array<float,3>& pos,const std::array<float,9>& axis) {
        if(!player_bind_.load(std::memory_order_relaxed)) return false;
        Anchor* an=nullptr;for(auto& a:anchors_) if(a.copy==e && a.anchor) an=&a;
        if(!an) return false;   // no anchor (yet, or a copy that has none): the world teleport
        const auto now=GetTickCount64();if(now<an->bind_retry_ms) return false;
        const auto fail=[&] {++player_bind_failures;an->bind_retry_ms=now+1000;return false;};
        const auto p=player(base,read);const auto pf=p?entity_frame(read,p):std::nullopt;
        if(!pf || !alive_entity(base,read,an->anchor,an->anchor_id)) return fail();
        // a Show over the copy inherits its master's 'not presented' bit (RE 0x87e040): never under a player that carries it
        if(rig::value<std::uint8_t>(read,p+game_traits::entity_flags_offset).value_or(2)&2u) return fail();
        const auto local=bind_local(*pf,still);if(!local.ok) return fail();
        const auto frame=[&]()->std::uintptr_t {   // the copy's reference frame while it hangs on the player itself (no joint)
            const auto bind=rig::value<std::uintptr_t>(read,e+game_traits::entity_bind_offset).value_or(0);
            if(!bind || !rig::pointer(bind)) return 0;
            return rig::value<std::uintptr_t>(read,bind+0x3c8).value_or(0)==p && rig::value<std::int16_t>(read,bind+0x3d0).value_or(0)==-1?bind:0;};
        alignas(16) std::array<float,3> off=local.off;alignas(16) std::array<float,9> rows=local.rows;
        auto rf=frame();
        if(!rf) {
            static const char empty_tag[1]{};const std::uintptr_t tag=reinterpret_cast<std::uintptr_t>(empty_tag);
            reinterpret_cast<BindFn>(base+0x875e80)(p,e,&tag,off.data(),rows.data(),true);
            an->player_bound=true;++player_binds;   // whatever the call did, the way back is the anchor
            rf=frame();if(!rf) return fail();
        }
        an->player_bound=true;
        // This tick as before v1593: the anchor and the copy at the predicted target (a bound entity's Teleport holds until the next bind
        // update, as it did under the anchor), the model presented from it. The local frame is written LAST: it is what the bind update uses.
        alignas(16) std::array<float,3> o=pos;alignas(16) std::array<float,9> a=axis;
        using Teleport=void (__fastcall*)(std::uintptr_t,const float*,const float*,int);
        reinterpret_cast<Teleport>(base+0x87d1e0)(an->anchor,o.data(),a.data(),0);
        reinterpret_cast<Teleport>(base+0x87d1e0)(e,o.data(),a.data(),0);
        if(!write_bind_local(rf,off.data(),local.xyzw.data())) return fail();
        ++player_refreshes;
        present_model(base,e);
        return true;
    }
    // A bound copy no hand holds any more (hidden, pooled, another item, the knob): back on its anchor, in the tick it stops being held.
    template<class Read> static void player_bind_sweep(std::uintptr_t base,Read& read) {
        const bool on=player_bind_.load(std::memory_order_relaxed);
        for(auto& an:anchors_) if(an.player_bound) {
            bool held=false;
            if(on) for(const auto& h:held_) held=held || (h.shown && h.pe>=0 && h.pe<static_cast<int>(pool_.size()) && pool_[h.pe].ent==an.copy);
            held=held || (on && mirror_shown(an.copy));   // v1595: a mirror copy a slot shows
            if(held) continue;
            if(alive_entity(base,read,an.copy,an.copy_id) && alive_entity(base,read,an.anchor,an.anchor_id)) player_unbind(base,an);else an.player_bound=false;
        }
    }
    // What the engine did with the held copy since the last placement: the distance from its entity origin (and its model's) to this tick's
    // target, every placement (follow) and at the first one after a pause of the service (an authored window, the slide: 5-7 m before v1593).
    struct HeldGap {std::uintptr_t ent{};std::uint64_t ms{};};
    static std::array<HeldGap,2> held_gap_;
    inline static std::array<std::atomic<float>,2> held_follow_mm{},window_entity_mm{},window_model_mm{},window_entity_max_mm{};
    inline static std::array<std::atomic<std::uint32_t>,2> window_ms{},windows{};
    template<class Read> static void held_gap_note(Read& read,unsigned side,std::uintptr_t ent,const Vec3& target) {
        const auto now=GetTickCount64();auto& g=held_gap_[side&1u];std::array<float,3> o{},m{};
        if(read(ent+0x300,o.data(),12)) {
            const float mm=static_cast<float>(length(Vec3{o[0],o[1],o[2]}-target)*1000);
            held_follow_mm[side&1u].store(mm,std::memory_order_relaxed);
            if(g.ent==ent && g.ms && now-g.ms>150) {
                const auto model=rig::value<std::uintptr_t>(read,ent+game_traits::entity_model_offset).value_or(0);
                window_model_mm[side&1u].store(model && rig::pointer(model) && read(model+0x1860,m.data(),12)?static_cast<float>(length(Vec3{m[0],m[1],m[2]}-target)*1000):-1.f,std::memory_order_relaxed);
                window_entity_mm[side&1u].store(mm,std::memory_order_relaxed);
                if(mm>window_entity_max_mm[side&1u].load(std::memory_order_relaxed)) window_entity_max_mm[side&1u].store(mm,std::memory_order_relaxed);
                window_ms[side&1u].store(static_cast<std::uint32_t>(std::min<std::uint64_t>(now-g.ms,0xffffffffu)),std::memory_order_relaxed);++windows[side&1u];
            }
        }
        g={ent,now};
    }
public:
    static void player_bind(bool on) noexcept {player_bind_.store(on,std::memory_order_relaxed);}   // knob build/no-copy-player-bind = off
    // status "player_bind": on, counts [binds (engine calls), refreshes (one per bound copy per scoped frame), unbinds, failures], and per hand
    // the gaps in mm: follow = every placement, window = the first placement after the service paused (the slide end).
    static std::string player_bind_status() {
        const auto mm=[](const std::atomic<float>& v) {return std::to_string(static_cast<int>(v.load(std::memory_order_relaxed)));};
        std::string s="{\"on\":"+std::to_string(player_bind_.load(std::memory_order_relaxed)?1:0)+",\"counts\":["+std::to_string(player_binds.load())+','+
            std::to_string(player_refreshes.load())+','+std::to_string(player_unbinds.load())+','+std::to_string(player_bind_failures.load())+"]"+
            ",\"held_anchors\":["+std::to_string(held_anchors.load())+','+std::to_string(held_rebinds.load())+','+std::to_string(held_anchor_failed.load())+','+std::to_string(mirror_anchors.load())+"]";   // v1594: made, binds, spawn failures; v1595: made for mirror copies
        for(unsigned i=0;i<2;++i) s+=std::string(i?",\"right\":":",\"left\":")+"{\"follow_mm\":"+mm(held_follow_mm[i])+",\"windows\":"+std::to_string(windows[i].load())+
            ",\"window_ms\":"+std::to_string(window_ms[i].load())+",\"window_entity_mm\":"+mm(window_entity_mm[i])+",\"window_model_mm\":"+mm(window_model_mm[i])+
            ",\"window_entity_max_mm\":"+mm(window_entity_max_mm[i])+"}";
        return s+"}";
    }
private:
    struct ShownRef {std::uintptr_t ent;std::uint32_t id;held_copy::Kind kind;};
    template<class Read> static void service_anchors(std::uintptr_t base,Read& read,const void* shown_v,unsigned ns) {
        struct S {std::uintptr_t ent;std::uint32_t id;held_copy::Kind kind;};const auto* shown=static_cast<const S*>(shown_v);
        for(auto& an:anchors_) if(an.copy && !alive_entity(base,read,an.copy,an.copy_id)) {   // the copy is gone: so is its anchor
            if(alive_entity(base,read,an.anchor,an.anchor_id)) remove_entity(base,an.anchor);
            an={};
        }
        static const char empty_tag[1]{};const std::uintptr_t tag=reinterpret_cast<std::uintptr_t>(empty_tag);
        alignas(16) static const std::array<float,3> zero{};alignas(16) static const std::array<float,9> identity{1,0,0,0,1,0,0,0,1};
        for(unsigned i=0;i<ns;++i) {
            const auto e=shown[i].ent;
            if(!own_weapon(base,read,e,shown[i].kind)) continue;
            Anchor* an=nullptr;for(auto& a:anchors_) if(a.copy==e && a.copy_id==shown[i].id) an=&a;
            if(an && !alive_entity(base,read,an->anchor,an->anchor_id)) {*an={};an=nullptr;}
            if(!an) {
                for(auto& a:anchors_) if(!a.copy) {an=&a;break;}
                if(!an) continue;
                std::array<float,12> f{};if(!read(e+0x300,f.data(),sizeof(f))) continue;
                const char* def=mirror_def_names[shown[i].kind==held_copy::Kind::crossbow?2:1];
                const auto anchor=spawn_def(base,read,def,f.data(),f.data()+3,false);if(!anchor) continue;
                visible(base,read,anchor,false);clear_not_presented(anchor);
                *an={e,anchor,shown[i].id,rig::value<std::uint32_t>(read,anchor+0xa8).value_or(0)};++real_anchors;
            }
            clear_not_presented(an->anchor);   // v1111: the Hide above set the anchor's +0xd0 bit1 as well (0x87e0a0 unpresents what it hides); every Show over the copy inherits
                                               // the MASTER's bit1 (RE 0x87e040) and unpresented the copy and its parts. Bit0 keeps the anchor itself unseen.
            const auto bind=rig::value<std::uintptr_t>(read,e+0x358).value_or(0);
            const auto master=bind && rig::pointer(bind)?rig::value<std::uintptr_t>(read,bind+0x3c8).value_or(0):0;
            if(master!=an->anchor && !an->player_bound) {   // v1593: a held copy hangs on the player (player_bind_place)
                reinterpret_cast<void (__fastcall*)(std::uintptr_t,std::uintptr_t,const std::uintptr_t*,const float*,const float*,bool)>(base+0x875e80)(an->anchor,e,&tag,zero.data(),identity.data(),true);
                ++real_rebinds;
            }
        }
    }
    template<class Read> static void service_upgrades(std::uintptr_t base,Read& read) {
        static const bool pinned=[&]{static constexpr std::array<unsigned char,16> code{0x48,0x8b,0xc4,0x57,0x41,0x56,0x41,0x57,0x48,0x83,0xec,0x60,0x48,0xc7,0x40,0xd8};
            static constexpr std::array<unsigned char,12> get_component{0x48,0x89,0x5c,0x24,0x10,0x44,0x89,0x44,0x24,0x18,0x55,0x56};
            std::array<unsigned char,16> got{};std::array<unsigned char,12> gc{};
            static constexpr std::array<unsigned char,16> bind{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x6c,0x24,0x10,0x48,0x89,0x74,0x24,0x18,0x57};std::array<unsigned char,16> bd{};
            return read(base+0x61a2b0,got.data(),got.size()) && got==code && read(base+0x877720,gc.data(),gc.size()) && gc==get_component
                && read(base+0x875e80,bd.data(),bd.size()) && bd==bind;}();
        if(!pinned) return;
        struct Shown {std::uintptr_t ent;std::uint32_t id;held_copy::Kind kind;};std::array<Shown,16> shown{};unsigned ns=0;
        const auto player_kind=[](const char* def) {
            for(unsigned d=1;d<mirror_def_names.size();++d) if(def && !std::strcmp(def,mirror_def_names[d])) return held_copy::kind_of(def);
            return held_copy::Kind::other;}; // guard weapons and the sword copy carry no player upgrades
        for(const auto& e:pool_) if(e.ent && e.in_use && e.shown) if(const auto k=player_kind(e.def);k!=held_copy::Kind::other) shown[ns++]={e.ent,e.id,k};
        for(unsigned d=1;d<copies_.size();++d) if(const auto& c=copies_[d];c.ent && c.shown) shown[ns++]={c.ent,c.id,player_kind(mirror_def_names[d])};
        for(unsigned k=0;k<2;++k) if(hip_ent_[k] && hip_shown_[k] && ns<shown.size()) shown[ns++]={hip_ent_[k],hip_id_[k],k?held_copy::Kind::crossbow:held_copy::Kind::pistol}; // v1096: the hip gun too
        for(auto& u:ups_) if(u.ent && std::none_of(shown.begin(),shown.begin()+ns,[&](const Shown& s){return s.ent==u.ent && s.id==u.id;})) upgrades_drop(base,read,u);
        service_copy_state(base,read);
        try {service_anchors(base,read,shown.data(),ns);} catch(...) {++upgrade_faults;}
        for(unsigned i=0;i<ns;++i) { // v1096: a real weapon copy that is not equipped hides itself (+0xd0 bit 0, live 0x8b): a shown copy stays shown
            const auto f=rig::value<std::uint8_t>(read,shown[i].ent+0xd0);
            if(f && (*f&1) && alive_entity(base,read,shown[i].ent,shown[i].id) && own_weapon(base,read,shown[i].ent,shown[i].kind) && visible(base,read,shown[i].ent,true)) ++real_reshows;
        }
        for(unsigned i=0;i<ns;++i) { // v1111 (sim: the copy's parts and bolt had +0xd0 bit1 'not presented', live 0x8a, so the render world never held their models;
            // a bound child is presented only by its master's Show recursion, 0x87e0a0 -> entity vslot 0x98 = 0x87c5d0): when the copy or any bound child
            // still carries bit1 and the copy's master does not, one Hide/Show cycle on the copy presents the whole tree in the same tick.
            const auto e=shown[i].ent;if(!alive_entity(base,read,e,shown[i].id) || !own_weapon(base,read,e,shown[i].kind)) continue;
            bool need=(rig::value<std::uint8_t>(read,e+0xd0).value_or(0)&3)==2;
            if(const auto ch=rig::list(read,e+0xb0,64)) for(unsigned c=0;c<ch->packed_count && c<16 && !need;++c)   // v1113: a child hidden on purpose (the bolt while reloading) is left alone (headset v1112: 354 cycles)
                if(const auto p=rig::value<std::uintptr_t>(read,ch->data+c*8ull);p && *p && rig::pointer(*p)) need=(rig::value<std::uint8_t>(read,*p+0xd0).value_or(0)&3)==2;
            if(!need) continue;
            const auto bind=rig::value<std::uintptr_t>(read,e+0x358).value_or(0);
            const auto master=bind && rig::pointer(bind)?rig::value<std::uintptr_t>(read,bind+0x3c8).value_or(0):0;
            if(master && (rig::value<std::uint8_t>(read,master+0xd0).value_or(0)&2)) {++tree_present_blocked;continue;}   // the master would unpresent it again
            if(visible(base,read,e,false) && visible(base,read,e,true)) ++tree_presents;else ++upgrade_faults;
        }
        const auto now=GetTickCount64();
        bool fresh=std::any_of(shown.begin(),shown.begin()+ns,[&](const Shown& s){
            return !own_weapon(base,read,s.ent,s.kind) && std::none_of(ups_.begin(),ups_.end(),[&](const CopyUpgrades& u){return u.ent==s.ent && u.id==s.id;});}); // v1111: a real copy has no ups_ entry
        if(!fresh && now-ups_looked_<250) return;   // a newly shown copy at once, the rest (a bought upgrade) four times a second
        ups_looked_=now;
        std::array<std::array<std::uintptr_t,max_upgrades>,4> items{};std::array<unsigned,4> n{};
        for(const auto kind:{held_copy::Kind::pistol,held_copy::Kind::crossbow}) // measured even with no copy out: a later copy (or drop) needs the places
            if(const auto comp=native_equipment(base,read,kind)) {const auto k=static_cast<unsigned>(kind);try {n[k]=native_upgrades(base,read,comp,kind,items[k]);} catch(...) {++upgrade_faults;}}
        for(unsigned i=0;i<ns;++i) {
            if(!alive_entity(base,read,shown[i].ent,shown[i].id)) continue;
            const auto k=static_cast<unsigned>(shown[i].kind)&3u;
            if(const auto own=own_weapon(base,read,shown[i].ent,shown[i].kind)) {try {real_upgrades(base,read,own,items[k],n[k]);} catch(...) {++upgrade_faults;}continue;}
            try {upgrades_sync(base,read,shown[i].ent,shown[i].id,items[k],n[k]);} catch(...) {++upgrade_faults;}
        }
    }
    static void guns_forget() { // every pointer is dead or already removed: call nothing
        lying_={};held_={};adopt_={};meas_={};pool_={};ups_={};places_={};bolts_={};bolt_place_.reset();real_seen_={};scenes_={};scene_after_={};scene_probe_={};anchors_={};arm_actors_={};copy_events_={};NativeRangedFire::note_arm(0,0);NativeRangedFire::note_arm(1,0);NativeRangedFire::set_copy_comp(0,0);NativeRangedFire::set_copy_comp(1,0);bash_last_={};bash_struck_={};gun_native_lying_=guns_live_=false;held_bits=0;slot1_cur_=slot1_prev_=0;
        std::lock_guard<std::mutex> l(feed_m_);held_pub_={};copy_draw_={};
    }
    template<class Read> static void service_guns(std::uintptr_t base,Read& read) {
        const bool on=dual_wield_.load(std::memory_order_relaxed),clear=clear_guns_req_.exchange(false,std::memory_order_relaxed);
        if(!on && !clear && !guns_live_) return; // flag off: nothing below runs and nothing is touched
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
        if(!game || *game!=guns_game_) {guns_forget();guns_game_=game?*game:0;if(!game) return;} // a new level or session
        if(clear || !on) {guns_teardown(base,read);return;}
        const auto now=GetTickCount64();
        for(auto& g:lying_) if(g.present) service_lying(base,read,g,now);
        if(now-slot1_looked_>=50) {slot1_looked_=now; // what slot 1 held before its last change (slot1_restore)
            const auto fsm=player_fsm(base,read);const auto inv=fsm?rig::value<std::uintptr_t>(read,fsm+0x328):std::nullopt;
            const auto item=inv && *inv?rig::value<std::uintptr_t>(read,*inv+0x70):std::nullopt;
            const auto decl=item && *item?rig::value<std::uintptr_t>(read,*item):std::nullopt;
            if(item) {const std::uintptr_t d=decl?*decl:0;if(d!=slot1_cur_) {if(slot1_cur_) slot1_prev_=slot1_cur_;slot1_cur_=d;}}
            {   // 2026-11-27: the slot-1 inventory item's decl name ("regular_grenade.inventoryitem"): the belt pouch's key (D2's grenade entity decl
                // is a shared grenade_base.def); re-read when the item changes, cleared when it cannot be read (menus, loads) so it never goes stale
                const std::uintptr_t d=item && decl?*decl:0;
                if(d!=slot1_name_decl_) {std::array<char,96> text{};bool ok=!d;
                    if(d) if(const auto name=rig::value<std::uintptr_t>(read,d+0x8);name && rig::pointer(*name)) ok=read(*name,text.data(),text.size()-1);
                    if(ok) slot1_name_decl_=d;   // a failed read is retried next frame
                    std::lock_guard<std::mutex> l(slot1_name_m_);slot1_item_name_=text;}}
            slot1_count_.store(item && *item?rig::value<std::int32_t>(read,*item+0x20).value_or(-1):-1,std::memory_order_relaxed);}   // Task 7: the equipped gadget's count (record +0x20, as test_equip), -1 none
        service_measure(base,read,now);
        service_held(base,read);
        if constexpr(game_traits::ranged_player_weapon_is_voltaic) service_forearm_anchors(base,read);   // v145747
        service_held_anchors(base,read);   // v1594: every other held copy, while the player bind is on
        service_bash(base,read,now);
        bool live=false;for(const auto& g:lying_) live=live || g.present;for(const auto& e:pool_) live=live || e.ent!=0;for(const auto& m:meas_) live=live || m.native!=0;
        guns_live_=live;
    }
    // Op::carry_left_redraw (v1044): the left item CarryCorpse put away (its item decl, remembered before the carry), equipped again as the
    // wheel does (code 0x30) once the carry holds. v1041's EquipChange draw of the "selected" item (0x24) was refused three times in a row
    // during a carry (sim v1044: queued, left slot stayed empty); this is slot1_restore's path with an explicit item.
    template<class Read> static bool carry_redraw(std::uintptr_t base,Read& read,std::uintptr_t decl) {
        if(!decl) return false;
        const auto fsm=player_fsm(base,read);if(!fsm) return false;
        const auto inventory=rig::value<std::uintptr_t>(read,fsm+0x328);if(!inventory || !*inventory) return false;
        const auto item=find_record(read,*inventory,decl,0);if(!item) return false;
        return equip_item(base,read,item,0,0x30);
    }
    // Op::slot1_restore: the item slot 1 held before its last change is equipped again, as the wheel does (code 0x30), e.g. the power a wheel
    // swapped out for a gun that went to the other hand as its copy.
    template<class Read> static bool slot1_restore(std::uintptr_t base,Read& read) {
        if(!dual_wield_.load(std::memory_order_relaxed) || !slot1_prev_ || slot1_prev_==slot1_cur_) return false;
        const auto fsm=player_fsm(base,read);if(!fsm) return false;
        const auto inventory=rig::value<std::uintptr_t>(read,fsm+0x328);if(!inventory || !*inventory) return false;
        const auto item=find_record(read,*inventory,slot1_prev_,0);if(!item) return false;
        return equip_item(base,read,item,0,0x30);
    }
    // Test command "equip pistol|crossbow" (sim, v765): the wheel's own equip of that weapon with its selected ammo. The native wheel ignored
    // the sim's stick in the chapter-4 save, so scenarios equip through this.
    // v769: also "regular_grenade|sticky_grenade|stun_mine|springrazor": the gadget record whose item decl names it (code 0x30, as slot1_restore).
    // EXPERIMENT (v1095 live RE, "realcopy pistol|crossbow|report|remove"): a second instance of the player's own weapon entity (its decl at
    // entity+0x2e8) spawned with the player as owner, and a dump of its components next to the player's weapon's, to learn whether the game
    // wires a second weapon by itself. Writes realcopy-report.txt in the artifacts folder.
public:
    inline static std::atomic<bool> real_copies_{true};inline static std::atomic<std::uint64_t> real_spawned{},real_upgrade_sets{},real_ammo_sets{},real_reshows{},real_anchors{},real_rebinds{};
    inline static std::filesystem::path report_dir_{};inline static std::uintptr_t rc_ent_{};inline static std::uint32_t rc_id_{};inline static int rc_kind_{-1};
    static void set_report_dir(const std::filesystem::path& d) {report_dir_=d;}
    // v1111: the render model's state words (RE: +0x18bc flags, bit1 = first-person list; +0x1c30 bit0 = freed / not in the render world; +0x1bd0;
    // +0x1bf8 render world; +0x1c18 def index) and 16 floats after the transform block as bounds candidates.
    template<class Read> static std::string model_fields(Read& read,std::uintptr_t m) {
        std::ostringstream s;s<<std::hex<<" m18bc="<<rig::value<std::uint32_t>(read,m+0x18bc).value_or(0)<<" m1c30="<<unsigned(rig::value<std::uint8_t>(read,m+0x1c30).value_or(0))<<" m1bd0="<<rig::value<std::uint64_t>(read,m+0x1bd0).value_or(0)
         <<" world="<<rig::value<std::uintptr_t>(read,m+0x1bf8).value_or(0)<<" defidx="<<rig::value<std::uint32_t>(read,m+0x1c18).value_or(0)<<" m1c31="<<unsigned(rig::value<std::uint8_t>(read,m+0x1c31).value_or(0))<<std::dec
         <<" surfaces="<<rig::value<std::uint32_t>(read,m+0xd38).value_or(0)<<" m1fb0="<<std::hex<<rig::value<std::uint32_t>(read,m+0x1fb0).value_or(0)<<" pose="<<rig::value<std::uintptr_t>(read,m+0x1f48).value_or(0)<<std::dec;
        {std::array<float,6> bb{};if(read(m+0x1840,bb.data(),12) && read(m+0x1850,bb.data()+3,12)) s<<" aabb=["<<bb[0]<<","<<bb[1]<<","<<bb[2]<<" / "<<bb[3]<<","<<bb[4]<<","<<bb[5]<<"]";}
        const auto world=rig::value<std::uintptr_t>(read,m+0x1bf8);const auto idx=rig::value<std::uint32_t>(read,m+0x1c18);
        if(world && rig::pointer(*world) && idx && *idx<0x10000) { // RE: sphere at world+0x3e550+idx*16, cull byte at world+0x7a560+idx (9 never drawn, 0xb/0xf drawn)
            std::array<float,4> sp{};if(read(*world+0x3e550+static_cast<std::uintptr_t>(*idx)*16,sp.data(),16)) s<<" sphere=["<<sp[0]<<","<<sp[1]<<","<<sp[2]<<" r"<<sp[3]<<"]";
            s<<" cull="<<std::hex<<unsigned(rig::value<std::uint8_t>(read,*world+0x7a560+*idx).value_or(0))<<std::dec;
        }
        return s.str();
    }
    template<class Read> static void dump_entity(std::uintptr_t base,Read& read,std::ostream& o,const char* label,std::uintptr_t e) {
        o<<label<<" entity="<<std::hex<<e<<std::dec;if(!e) {o<<"\n";return;}
        o<<" id="<<std::hex<<rig::value<std::uint32_t>(read,e+0xa8).value_or(0)<<" owner="<<rig::value<std::uint32_t>(read,e+0xac).value_or(0)
         <<" vt="<<(rig::value<std::uintptr_t>(read,e).value_or(base)-base)<<" decl="<<entity_decl_name(read,e)<<" flags_d0="<<unsigned(rig::value<std::uint8_t>(read,e+0xd0).value_or(0))
         <<" model="<<rig::value<std::uintptr_t>(read,e+0xf0).value_or(0)<<std::dec;
        const auto text=[&](std::uintptr_t p){std::array<char,96> t{};if(p && rig::pointer(p) && read(p,t.data(),t.size()-1)) return std::string(t.data());return std::string{};};
        if(const auto m=rig::value<std::uintptr_t>(read,e+0xf0);m && rig::pointer(*m)) // v1111: which model object the entity draws (an upgrade may have replaced it)
            o<<std::hex<<" model_vt="<<(rig::value<std::uintptr_t>(read,*m).value_or(base)-base)<<" asset_static="<<rig::value<std::uintptr_t>(read,*m+0x1c50).value_or(0)<<" asset_anim="<<rig::value<std::uintptr_t>(read,*m+0x1fe8).value_or(0)<<std::dec
             <<" children="<<(rig::value<std::uint32_t>(read,e+0xb8).value_or(0)&0xffffff)<<std::hex<<" d4="<<unsigned(rig::value<std::uint8_t>(read,e+0xd4).value_or(0))<<std::dec<<" c8="<<rig::value<float>(read,e+0xc8).value_or(-1.f)
             <<model_fields(read,*m);
        if(const auto ch=rig::list(read,e+0xb0,64)) for(unsigned c=0;c<ch->packed_count && c<max_upgrades;++c) if(const auto p=rig::value<std::uintptr_t>(read,ch->data+c*8ull);p && *p && rig::pointer(*p)) {
            std::array<float,3> pp{};read(*p+0x300,pp.data(),12);const auto pm=rig::value<std::uintptr_t>(read,*p+0xf0).value_or(0);
            o<<"\n  child"<<c<<std::hex<<" ent="<<*p<<" d0="<<unsigned(rig::value<std::uint8_t>(read,*p+0xd0).value_or(0))<<std::dec<<" pos=["<<pp[0]<<","<<pp[1]<<","<<pp[2]<<"]"<<(pm && rig::pointer(pm)?model_fields(read,pm):std::string{});
        }
        {std::array<float,3> ep{},mp{};read(e+0x300,ep.data(),12);const auto m=rig::value<std::uintptr_t>(read,e+0xf0);if(m && rig::pointer(*m)) read(*m+0x1860,mp.data(),12);
         o<<" ent_pos=["<<ep[0]<<","<<ep[1]<<","<<ep[2]<<"] model_pos=["<<mp[0]<<","<<mp[1]<<","<<mp[2]<<"]";
         const auto bind=rig::value<std::uintptr_t>(read,e+0x358).value_or(0);o<<" bind="<<std::hex<<bind<<std::dec;
         if(bind && rig::pointer(bind)) o<<" bind_master="<<std::hex<<rig::value<std::uintptr_t>(read,bind+0x3c8).value_or(0)<<" joint="<<std::dec<<rig::value<std::int16_t>(read,bind+0x3d0).value_or(-9);}
        o<<"\n";
        const auto comps=rig::list(read,e+0x268,4096);if(!comps) {o<<"  no component list\n";return;}
        for(unsigned i=0;i<comps->packed_count && i<48;++i) {
            const auto c=rig::value<std::uintptr_t>(read,comps->data+i*8ull);if(!c || !*c) continue;
            const auto vt=rig::value<std::uintptr_t>(read,*c).value_or(0);const auto id=rig::value<rig::Identity>(read,*c+0x18);
            o<<"  comp "<<i<<" @"<<std::hex<<*c<<" vt="<<(vt?vt-base:0)<<" owner="<<rig::value<std::uintptr_t>(read,*c+0x10).value_or(0)<<" gen="<<std::dec<<(id?id->generation:-9)<<" flags="<<std::hex<<(id?id->flags:0);
            if(rig::typed(read,base,*c,0x1b53f58) || rig::typed(read,base,*c,0x1b9cbf8)) {
                o<<" WEAPON +30="<<rig::value<std::uintptr_t>(read,*c+0x30).value_or(0)<<" +40="<<rig::value<std::uintptr_t>(read,*c+0x40).value_or(0)<<" +48="<<rig::value<std::uintptr_t>(read,*c+0x48).value_or(0)
                 <<" +68="<<rig::value<std::uintptr_t>(read,*c+0x68).value_or(0)<<" +70="<<rig::value<std::uintptr_t>(read,*c+0x70).value_or(0)<<" +98="<<rig::value<std::uintptr_t>(read,*c+0x98).value_or(0)
                 <<std::dec<<" mag="<<rig::value<std::int32_t>(read,*c+0xa0).value_or(-9)<<"/"<<rig::value<std::int32_t>(read,*c+0xa4).value_or(-9)
                 <<" ups="<<(rig::value<std::uint32_t>(read,*c+0x58).value_or(0)&0xffffff)<<" mods="<<(rig::value<std::uint32_t>(read,*c+0xb0).value_or(0)&0xffffff)
                 <<std::hex<<" b8="<<unsigned(rig::value<std::uint8_t>(read,*c+0xb8).value_or(0))<<" +160="<<rig::value<std::uintptr_t>(read,*c+0x160).value_or(0)<<std::dec
                 <<" started="<<(rig::value<std::uint32_t>(read,*c+0x1c).value_or(0)&3u);
                {const auto anim=rig::value<std::uintptr_t>(read,*c+0x20).value_or(0);   // v1112: the weapon body's own animation component (plays decl+0xd0 loaded / +0x228 empty clips)
                 o<<std::hex<<" anim="<<anim<<std::dec;
                 if(anim && rig::pointer(anim)) o<<" anim_vt="<<std::hex<<(rig::value<std::uintptr_t>(read,anim).value_or(base)-base)<<std::dec<<" anim_started="<<(rig::value<std::uint32_t>(read,anim+0x1c).value_or(0)&3u)<<" anim_model="<<std::hex<<rig::value<std::uintptr_t>(read,anim+0x38).value_or(0)<<std::dec;
                 o<<" ctx="<<unsigned(rig::value<std::uint8_t>(read,e+0x288).value_or(0));}
                if(const auto ups=rig::list(read,*c+0x50,64)) for(unsigned u=0;u<ups->packed_count && u<max_upgrades;++u) { // v1111: every upgrade_t and its parts (RE: udecl +0x200/+0x208 model override, +0x230 static part, +0x238 part def, +0x240 joint tag)
                    const auto at=ups->data+u*0x28ull;const auto item=rig::value<std::uintptr_t>(read,at).value_or(0);
                    const auto udecl=item && rig::pointer(item)?rig::value<std::uintptr_t>(read,item).value_or(0):0;
                    o<<"\n    up"<<u<<std::hex<<" item="<<item<<" decl="<<udecl<<" orig_model="<<rig::value<std::uintptr_t>(read,at+8).value_or(0)<<" anim="<<rig::value<std::uintptr_t>(read,at+0x20).value_or(0);
                    if(udecl && rig::pointer(udecl)) o<<" name="<<text(rig::value<std::uintptr_t>(read,udecl+0x8).value_or(0))<<" m200="<<rig::value<std::uintptr_t>(read,udecl+0x200).value_or(0)<<" m208="<<rig::value<std::uintptr_t>(read,udecl+0x208).value_or(0)
                        <<" p230="<<rig::value<std::uintptr_t>(read,udecl+0x230).value_or(0)<<" d238="<<rig::value<std::uintptr_t>(read,udecl+0x238).value_or(0)<<" tag="<<text(rig::value<std::uintptr_t>(read,udecl+0x240).value_or(0));
                    o<<std::dec;
                    for(unsigned k=0;k<2;++k) if(const auto part=rig::value<std::uintptr_t>(read,at+0x10+8ull*k).value_or(0);part && rig::pointer(part)) {
                        std::array<float,3> pp{},mp{};read(part+0x300,pp.data(),12);const auto pm=rig::value<std::uintptr_t>(read,part+0xf0).value_or(0);if(pm && rig::pointer(pm)) read(pm+0x1860,mp.data(),12);
                        const auto bind=rig::value<std::uintptr_t>(read,part+0x358).value_or(0);const bool bp=bind && rig::pointer(bind);
                        o<<"\n      part"<<k<<std::hex<<" ent="<<part<<" id="<<rig::value<std::uint32_t>(read,part+0xa8).value_or(0)<<" d0="<<unsigned(rig::value<std::uint8_t>(read,part+0xd0).value_or(0))<<" d4="<<unsigned(rig::value<std::uint8_t>(read,part+0xd4).value_or(0))
                         <<" model="<<pm<<" master="<<(bp?rig::value<std::uintptr_t>(read,bind+0x3c8).value_or(0):0)<<std::dec<<" joint="<<(bp?rig::value<std::int16_t>(read,bind+0x3d0).value_or(-9):-9)
                         <<" pos=["<<pp[0]<<","<<pp[1]<<","<<pp[2]<<"] model_pos=["<<mp[0]<<","<<mp[1]<<","<<mp[2]<<"] def="<<entity_decl_name(read,part);
                    }
                }
                if(const auto bolt=rig::value<std::uintptr_t>(read,*c+0x160).value_or(0);bolt && rig::pointer(bolt)) {
                    std::array<float,3> pp{};read(bolt+0x300,pp.data(),12);const auto bind=rig::value<std::uintptr_t>(read,bolt+0x358).value_or(0);const bool bp=bind && rig::pointer(bind);
                    o<<"\n    bolt"<<std::hex<<" ent="<<bolt<<" d0="<<unsigned(rig::value<std::uint8_t>(read,bolt+0xd0).value_or(0))<<" master="<<(bp?rig::value<std::uintptr_t>(read,bind+0x3c8).value_or(0):0)<<std::dec<<" joint="<<(bp?rig::value<std::int16_t>(read,bind+0x3d0).value_or(-9):-9)
                     <<" pos=["<<pp[0]<<","<<pp[1]<<","<<pp[2]<<"] def="<<entity_decl_name(read,bolt);
                }
            }
            o<<"\n";
        }
    }
    template<class Read> static bool real_copy(std::uintptr_t base,Read& read,const char* what,const std::array<float,3>& at) {
        if(!what) return false;
        std::ofstream o(report_dir_/"realcopy-report.txt",std::ios::app);
        o<<"=== "<<what<<" t="<<GetTickCount64()<<"\n";
        const bool spawn=!std::strcmp(what,"pistol") || !std::strcmp(what,"crossbow");
        if(spawn) rc_kind_=!std::strcmp(what,"crossbow")?1:0;
        const auto kind=rc_kind_==1?held_copy::Kind::crossbow:held_copy::Kind::pistol;
        const auto comp=native_equipment(base,read,kind);
        const auto native=comp?rig::value<std::uintptr_t>(read,comp+0x10).value_or(0):0;
        dump_entity(base,read,o,"NATIVE",native);
        if(const auto other=native_equipment(base,read,rc_kind_==1?held_copy::Kind::pistol:held_copy::Kind::crossbow)) dump_entity(base,read,o,"NATIVE_OTHER",rig::value<std::uintptr_t>(read,other+0x10).value_or(0)); // v1111: both player weapons
        if(!std::strcmp(what,"remove")) {if(alive_entity(base,read,rc_ent_,rc_id_)) remove_entity(base,rc_ent_);rc_ent_=0;rc_id_=0;o<<"removed\n";return true;}
        if(spawn) {
            if(alive_entity(base,read,rc_ent_,rc_id_)) remove_entity(base,rc_ent_);
            const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);const auto owner=player(base,read);
            const auto decl=native?rig::value<std::uintptr_t>(read,native+0x2e8).value_or(0):0;
            o<<"spawn decl="<<std::hex<<decl<<" owner="<<owner<<std::dec<<"\n";
            if(!game || !owner || !decl) return false;
            alignas(16) std::array<float,3> pos=at;alignas(16) std::array<float,9> axis{1,0,0,0,1,0,0,0,1};static const std::array<float,3> zero{};
            const auto e=reinterpret_cast<std::uintptr_t (__fastcall*)(std::uintptr_t,std::uintptr_t,const float*,const float*,std::uintptr_t,bool,const float*,const float*,const float*)>(
                base+0x8ae9b0)(*game,decl,pos.data(),axis.data(),owner,false,nullptr,zero.data(),zero.data());
            rc_ent_=e;rc_id_=e?rig::value<std::uint32_t>(read,e+0xa8).value_or(0):0;
        }
        dump_entity(base,read,o,"COPY",alive_entity(base,read,rc_ent_,rc_id_)?rc_ent_:0);
        for(unsigned side=0;side<2;++side) if(const auto& h=held_[side];h.pe>=0 && h.pe<static_cast<int>(pool_.size()) && pool_[h.pe].ent && alive_entity(base,read,pool_[h.pe].ent,pool_[h.pe].id))
            {dump_entity(base,read,o,side?"HELD_RIGHT":"HELD_LEFT",pool_[h.pe].ent);const auto& c=held_[side].cmd.position;o<<"  target=["<<c.x<<","<<c.y<<","<<c.z<<"] player="<<std::hex<<player(base,read)<<std::dec<<"\n";}
        return true;
    }
public:
    // Test (sim, 2026-11-25; docs/doto-research/2026-11-25-R8-d2-add-power.md): "d2vr give power possession|far_reach": the power menu's own purchase,
    // arkCpntPlayerPowerSystem::AddPower (0x455850; arkPlayerPower_t Far Reach 6, Possession 7), so a lab save without the power can test it (the sim
    // runner restores the saves afterwards). Dishonored 2 only (the RVAs are D2's). give_result_: 1 given, 0 AddPower refused (owned already),
    // -1 not D2 / code bytes differ, -2 no game or player, -3 no power system, -4 no item record for that power in this save, -9 fault.
    inline static std::atomic<int> give_result_{-10};inline static std::array<char,96> give_item_{};
private:
    template<class Read> static bool test_give(std::uintptr_t base,Read& read,int power) {
        give_result_.store(-1,std::memory_order_relaxed);
        if constexpr(game_traits::power_mimic_vtable!=0) {(void)base;(void)read;(void)power;return false;}
        else {
            static constexpr std::array<unsigned char,16> add_code{0x48,0x8b,0xc4,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,0x48,0x83,0xec,0x50};
            static constexpr std::array<unsigned char,16> item_code{0x40,0x57,0x48,0x83,0xec,0x50,0x48,0xc7,0x44,0x24,0x30,0xfe,0xff,0xff,0xff,0x48};
            static constexpr std::array<unsigned char,16> find_code{0x48,0x89,0x5c,0x24,0x10,0x44,0x89,0x44,0x24,0x18,0x55,0x56,0x57,0x41,0x54,0x41};
            const auto code=[&](std::uintptr_t rva,const std::array<unsigned char,16>& want) {std::array<unsigned char,16> got{};return read(base+rva,got.data(),got.size()) && got==want;};
            if(power<1 || power>20 || !code(0x455850,add_code) || !code(0x456b70,item_code) || !code(0x877720,find_code)) return false;
            give_result_.store(-2,std::memory_order_relaxed);
            const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);if(!game || !*game) return false;
            const auto player=rig::value<std::uintptr_t>(read,*game+0x3130b0);if(!player || !rig::pointer(*player)) return false;
            give_result_.store(-3,std::memory_order_relaxed);
            using FindCpntFn=void*(__fastcall*)(void*,void*,int);using ItemFn=void*(__fastcall*)(void*,int);using AddPowerFn=bool(__fastcall*)(void*,int);
            void* const ps=reinterpret_cast<FindCpntFn>(base+0x877720)(reinterpret_cast<void*>(*player),reinterpret_cast<void*>(base+0x39e2bb0),0);
            if(!ps || !rig::typed(read,base,reinterpret_cast<std::uintptr_t>(ps),0x1b550e8)) return false;   // arkCpntPlayerPowerSystem
            give_result_.store(-4,std::memory_order_relaxed);
            void* const item=reinterpret_cast<ItemFn>(base+0x456b70)(ps,power);if(!item) return false;
            give_item_={};if(const auto name=rig::value<std::uintptr_t>(read,reinterpret_cast<std::uintptr_t>(item)+0x8);name && rig::pointer(*name)) read(*name,give_item_.data(),give_item_.size()-1);
            const bool added=reinterpret_cast<AddPowerFn>(base+0x455850)(ps,power);
            give_result_.store(added?1:0,std::memory_order_relaxed);return added;
        }
    }
    // Test (sim, 2026-11-26; R8: arkCpntInventory::AddItem 0x6156e0, the generic pickup add, int(inv, itemDecl*, count) -> the amount added):
    // "d2vr give item <name> [count]" raises the count of the inventory record whose item decl's name contains <name> (a grenade, a mine), so a
    // lab save without one can test the gadget put-back. AddItem only raises an EXISTING record (a save that never held the item has none:
    // give_result_ -4). Dishonored 2 only. give_result_: >0 the amount added, 0 refused, -1 not D2 / code bytes differ, -2 no inventory, -4 no record.
    template<class Read> static bool test_give_item(std::uintptr_t base,Read& read,const char* what,int count) {
        give_result_.store(-1,std::memory_order_relaxed);
        {   // v1519: both games (DOTO's AddItem has the same prologue: the pin below still guards the call)
            static constexpr std::array<unsigned char,16> add_item_code{0x48,0x89,0x5c,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xec,0x50,0x8b};
            std::array<unsigned char,16> got{};
            if(!what || !*what || count<1 || count>9 || !read(base+0x6156e0,got.data(),got.size()) || got!=add_item_code) return false;
            give_result_.store(-2,std::memory_order_relaxed);
            const auto fsm=player_fsm(base,read);const auto inventory=fsm?rig::value<std::uintptr_t>(read,fsm+0x328):std::nullopt;
            const auto entries=inventory && *inventory?rig::list(read,*inventory+0x38,4096):std::nullopt;if(!entries) return false;
            give_result_.store(-4,std::memory_order_relaxed);
            for(unsigned i=0;i<entries->packed_count;++i) {
                const auto record=entries->data+i*0x38ull;
                const auto decl=rig::value<std::uintptr_t>(read,record);const auto name=decl && *decl?rig::value<std::uintptr_t>(read,*decl+0x8):std::nullopt;
                std::array<char,128> text{};
                if(!name || !rig::pointer(*name) || !read(*name,text.data(),text.size()-1) || !std::strstr(text.data(),what)) continue;
                give_item_={};std::memcpy(give_item_.data(),text.data(),std::min(give_item_.size()-1,std::strlen(text.data())));
                using AddItemFn=int(__fastcall*)(void*,void*,int);
                const int added=reinterpret_cast<AddItemFn>(base+0x6156e0)(reinterpret_cast<void*>(*inventory),reinterpret_cast<void*>(*decl),count);
                give_result_.store(added,std::memory_order_relaxed);return added>0;
            }
            return false;
        }
    }
    template<class Read> static bool test_equip(std::uintptr_t base,Read& read,const char* what) {
        if(!what) return false;
        const bool crossbow=!std::strcmp(what,"crossbow"),gun=crossbow || !std::strcmp(what,"pistol");
        const auto game=rig::value<std::uintptr_t>(read,base+0x39a5290);
        const auto fsm=player_fsm(base,read);const auto inventory=fsm?rig::value<std::uintptr_t>(read,fsm+0x328):std::nullopt;
        const auto entries=inventory && *inventory?rig::list(read,*inventory+0x38,4096):std::nullopt;if(!entries || !game) return false;
        for(unsigned i=0;i<entries->packed_count;++i) {
            const auto record=entries->data+i*0x38ull;const auto comp=rig::value<std::uintptr_t>(read,record+0x10);
            if(!comp || !*comp) continue;
            if(!std::strncmp(what,"power:",6) || !std::strncmp(what,"gadget:",7)) {   // test (sim, 2026-11-24): an item by its component's vtable
                // RVA in hex: "power:1c44a18" = Displace; "gadget:1c43928" = DOTO's Hook Mine (arkCpntHookMineEquipment derives from the
                // Placeable class the name match below tests by exact vtable, so it never matched); gadgets equip with code 0x30 as below
                const bool gadget=what[0]=='g';
                const auto vtable=static_cast<std::uintptr_t>(std::strtoull(what+(gadget?7:6),nullptr,16));
                if(vtable && rig::typed(read,base,*comp,vtable) && (!gadget || rig::value<std::int32_t>(read,record+0x20).value_or(0)>0))
                    return gadget?equip_item(base,read,record,0,0x30):equip_item(base,read,record,0);
                continue;
            }
            if(!std::strcmp(what,"voltaic")) {   // v1519 test (sim, DOTO): the Voltaic Gun with its current ammo, as the crossbow below
                if constexpr(game_traits::voltaic_comp_vtable!=0) if(rig::typed(read,base,*comp,game_traits::voltaic_comp_vtable)) {
                    const auto entry=rig::value<std::uintptr_t>(read,*comp+game_traits::voltaic_ammo_entry);
                    const auto ammo_decl=entry && *entry?rig::value<std::uintptr_t>(read,*entry):std::nullopt;
                    return equip_item(base,read,record,ammo_decl && *ammo_decl?find_record(read,*inventory,*ammo_decl,0):0);}
                continue;
            }
            if(gun) {
                if(!rig::typed(read,base,*comp,crossbow?0x1b9cbf8:0x1b53f58)) continue;
                const auto entry=rig::value<std::uintptr_t>(read,*comp+0x98);const auto ammo_decl=entry && *entry?rig::value<std::uintptr_t>(read,*entry):std::nullopt;
                return equip_item(base,read,record,ammo_decl && *ammo_decl?find_record(read,*inventory,*ammo_decl,0):0);
            }
            if(!rig::typed(read,base,*comp,0x1b9d8b8) && !rig::typed(read,base,*comp,0x1b54538) && !rig::typed(read,base,*comp,0x1b99c68)) continue; // throwable, placeable, the Heart
            if(rig::value<std::int32_t>(read,record+0x20).value_or(0)<=0) continue;
            const auto decl=rig::value<std::uintptr_t>(read,record);const auto name=decl && *decl?rig::value<std::uintptr_t>(read,*decl+0x8):std::nullopt; // the item's own name (live v769)
            std::array<char,128> text{};
            if(name && rig::pointer(*name) && read(*name,text.data(),text.size()-1) && std::strstr(text.data(),what)) return equip_item(base,read,record,0,0x30);
        }
        return false;
    }
    static void publish_guns() {
        std::array<GunCopy,2> out{};
        for(unsigned i=0;i<2;++i) {const auto& g=lying_[i];
            if(!g.present) continue;
            auto& c=out[i];c.present=true;c.flying=g.flight.flying;c.native=g.native;c.kind=g.kind;c.def=g.def;c.since=g.since;c.park=g.park;
            if(g.pe>=0 && g.pe<static_cast<int>(pool_.size())) {c.entity=pool_[g.pe].ent;c.id=pool_[g.pe].id;}   // the render thread places a parked one at its draws
            c.unequipping=g.native && g.c.unequipping();c.claimed=g.native && g.c.claim>=0;
            c.pos={float(g.flight.pos.x),float(g.flight.pos.y),float(g.flight.pos.z)};
            for(unsigned k=0;k<3;++k) {c.axis[k*3]=float(g.flight.axis[k].x);c.axis[k*3+1]=float(g.flight.axis[k].y);c.axis[k*3+2]=float(g.flight.axis[k].z);}
        }
        std::lock_guard<std::mutex> l(m_);published_guns_=out;
    }
private:
    template<class Read> static void publish(std::uintptr_t base,Read& read) {
        publish_guns();Copy c{};
        if(alive(base,read) && shown_) { // the mod owns the copy's pose (it never simulates by itself)
            const auto& p=flight_.pos;const auto& b=flight_.axis[0];
            c={true,flight_.flying,{float(p.x),float(p.y),float(p.z)},{float(b.x),float(b.y),float(b.z)},copy_since_,trace_};
        } else {if(!alive(base,read)) {copy_=0;copy_id_=0;}flight_.flying=false;}
        std::lock_guard<std::mutex> l(m_);published_=c;
    }
};
inline std::array<NativeWeaponHands::KindOffset,4> NativeWeaponHands::kind_offset_{};
inline std::array<NativeWeaponHands::CopyUpgrades,10> NativeWeaponHands::ups_{};
inline std::array<NativeWeaponHands::PartPlace,32> NativeWeaponHands::places_{};
inline std::array<std::array<std::uintptr_t,NativeWeaponHands::max_upgrades>,4> NativeWeaponHands::last_items_{};
inline std::array<NativeWeaponHands::RealSeen,2> NativeWeaponHands::real_seen_{};
inline std::array<NativeWeaponHands::CopyBolt,2> NativeWeaponHands::bolts_{};
inline std::array<NativeWeaponHands::ArmActor,2> NativeWeaponHands::arm_actors_{};
inline std::array<NativeWeaponHands::CopyScene,2> NativeWeaponHands::scenes_{};
inline std::array<NativeWeaponHands::SceneAfter,2> NativeWeaponHands::scene_after_{};
inline std::array<NativeWeaponHands::SceneAfter,2> NativeWeaponHands::scene_probe_{};
inline std::array<NativeWeaponHands::SceneFake,2> NativeWeaponHands::scene_fakes_{};
inline std::array<NativeWeaponHands::CopyEvents,2> NativeWeaponHands::copy_events_{};
inline std::array<NativeWeaponHands::CopyAnim,2> NativeWeaponHands::copy_anim_{};
inline std::array<NativeWeaponHands::Anchor,16> NativeWeaponHands::anchors_{};
inline NativeWeaponHands::Copy NativeWeaponHands::published_{};
inline NativeWeaponHands::PropFlight NativeWeaponHands::prop_{};
inline NativeWeaponHands::Hip NativeWeaponHands::hip_req_{};
inline NativeWeaponHands::HipExchange NativeWeaponHands::hip_exchange_{};
inline std::array<NativeWeaponHands::Park,4> NativeWeaponHands::park_pose_{};
inline NativeWeaponHands::BodyCarry NativeWeaponHands::body_carry_{};
inline std::array<NativeWeaponHands::Belt,2> NativeWeaponHands::belts_{};
inline std::array<NativeWeaponHands::BeltDraw,2> NativeWeaponHands::belt_draw_{};
inline NativeWeaponHands::GadgetHide NativeWeaponHands::gadget_hide_{};
inline NativeWeaponHands::HipDraw NativeWeaponHands::hip_draw_{};
inline std::array<NativeWeaponHands::VoltaicAmmo,2> NativeWeaponHands::voltaic_ammo_{};
inline std::array<NativeWeaponHands::VoltaicAmmoDraw,2> NativeWeaponHands::voltaic_ammo_draw_{};
inline std::array<NativeWeaponHands::VoltaicVote,4> NativeWeaponHands::voltaic_votes_{};
inline std::array<NativeWeaponHands::PlaceSteady,3> NativeWeaponHands::voltaic_place_steady_{};
inline NativeWeaponHands::VoltaicAmmoDraw NativeWeaponHands::voltaic_native_ammo_{};
inline std::array<NativeWeaponHands::HeldGap,2> NativeWeaponHands::held_gap_{};
} // namespace d2vr
