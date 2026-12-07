#pragma once
#include <functional>
// Solid hands, engine side (hand_contact.hpp has the math). The render thread publishes each empty open hand's drawn pose, raw
// tracked pose and finger curls; the physics-command callback (native_grab.hpp, after the dispatcher 0x89fb0) finds the loose
// props near a hand, intersects the hand's sphere proxies with each, and raises the prop's linear velocity along the push
// direction with the velocity setter 0xc85dc0 (the same writer the grab motor and the blade poke use: it wakes a sleeping body).
// Layout read (static, Steam 17576867, c85dc0 decompile): world +0x28 body pool (stride 0xb0, motion index at +0x40), world
// +0x120 motion array (stride 0x80): linear velocity float3 at +0x40, angular at +0x50, first attached body id at +0x28.
// Candidates: the entity registry (game+0x3130b0) is scanned a slice per service for entities within 0.9 m of a palm; only entities
// near a hand get the full native_rigid_body read, with native carryables (bottles, glasses) allowed: a hand may push them though
// it never grabs them. A hand's own grab, the game's HoldObject and a held prop are not pushed.
// Cost (v502 sim: ~75 us a service, 0.5 ms peaks, all of it one read_self per registry entry): a slot's class is cached with its
// entity pointer, so a steady-state slice reads only the position of the few prop-class entities (the three vtables
// native_rigid_body accepts; every other entity can never be a candidate) and a changed pointer is classified once. A slot is
// re-classified every recheck_cycles-th pass (staggered by slot) in case the allocator reused its address for another class,
// and a service reads at most scan_budget entries, resuming mid-slice (the cold first pass over a level takes ~70 services).
// A candidate in reach is read in full (native_rigid_body, ~45 reads) once every full_period_ms (staggered per entity, and at most
// max_full_reads a service, so a table of props arriving together does not cost one tick 400 reads); in between its body is
// refreshed (8 reads: registry slot, pool and motion array pointers, the 0xb0-byte record, component identity and carry fields,
// velocity, render bounds). A refused entity is not read at all until ignore_until.
// Sticky contact: a prop a hand drove stays engaged for engage_ms (hand_contact.hpp). The CSV is written by the render thread.
// The world cast may hold the drawn hand back from a prop the tracked hand is pushing (weapon_collision.hpp: a chest-to-hand sphere sweep
// can cross the prop away from the hand, 4-12 cm in the lab's model of sim v525): publish() takes the entity the cast held the hand at,
// and for that prop the proxies are the tracked hand's (hand_contact.hpp, ContactInput::held).
// A slow service (> 100 us) is told apart as preempted (the thread's CPU time, the caller's `cpu` clock, was under half the wall time) or
// slow in itself (the velocity setter's wake-up, a cache fill), and logged to native-hand-contact-slow.csv with its phases.
// A driven prop gets its velocity and an angular velocity (the uprighting spin, else zero) in one write; PropDrag (per prop) learns the
// friction the engine takes off it between writes, and tells when it is blocked or the hand's ease is stalled.
// The bodies are handled first, the registry scan last (it gets what is left of the service, at most scan_limit_us).
// The drawn hand meets what it pushes (meet(), read by the render thread's world-cast block): the cast's grip hold-off (palm_radius off the first surface a
// chest-to-hand sweep meets) would leave the drawn hand 4-12 cm short of a prop the tracked hand is pushing, so for a light loose prop in reach the cast is not
// applied and the hand is moved out of the prop instead, by the way out of the deepest overlap of the tracked hand (HandContact::outward). A hand more than 12 cm
// into a prop (past its middle: the way out would flip) and a prop that does not give way (PropDrag blocked: pinned) are held off by the cast again, as static geometry is.
// In the game the scan is not in the service at all (inline_discovery false): the physics thread is the one a 150-200 us stall hurts, the scan was
// 85% of its 12 us, and nothing it finds is needed within a frame, so discover() runs it once a frame from the render thread with a reader of
// its own and hands the entities it finds to the service through a small locked list (adopted at the start of a service, try_lock: never waits).
// The registry scan reads through its own reader (`scan`: a direct-mapped cache of validated 64 KB blocks, native_grab.hpp) and stops at
// scan_limit_us: the shared 32-entry, 100 ms region cache thrashed on entities scattered over the heap, a VirtualQuery per read.
// The drawn gun (weapon_body.hpp, publish_weapon): a hand holding a ranged weapon has a solid body of its own — the barrel's sphere proxies,
// posed by the drawn weapon each frame — solved against the same props by the same contact model, with the barrel's own velocity (the
// muzzle travels further than the palm in a swing, so the grip's velocity would under-drive it). It needs none of the hand's cast bookkeeping:
// its world sweep already holds the gun out of walls, so its proxies are simply where it is drawn (no lag, no held entity, no meet).
#include "hand_clamp.hpp"
#include "native_motion.hpp"
#include "hand_contact.hpp"
#include "weapon_body.hpp"
#include "physical_grab.hpp"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace d2vr {
class NativeHandContact {
    friend struct NativeHandContactPublicationFixture;
public:
    static constexpr unsigned registry_size=0x3fff,slice_size=1024,near_capacity=32,max_writes=8,scan_budget=256,recheck_cycles=32;
    static constexpr std::uint64_t full_period_ms=1000;static constexpr unsigned max_full_reads=3;
    static constexpr double scan_reach=.9,keep_reach=1.3,hand_span=.3,fresh_seconds=.1;
    // A dead or unconscious guard (candidate kind 2) is a body 1.8 m long found by its origin (entity+0x300): his limbs lie that much further out.
    static constexpr double npc_extra_reach=.5;
    static constexpr double heavy_kg_ragdoll=40.; // a guard's jointed bodies (a torso is 11-25 kg): pushed, slowly (the F*dt/m cap), where a prop of 12 kg is not
    static constexpr std::uint64_t guard_ignore_ms=250; // a guard refused (awake, carried) is looked at again this soon: a knocked-out one is pushable at once
    static constexpr std::uint64_t rechoose_ms=100; // a hand that left its limb looks for the nearest one again at most this often
    // Counters for the status JSON: services run, entities tested in full, hands touching a prop, velocity writes, faults, and
    // the cost of services past the early-outs (microseconds, total and worst).
    std::atomic<std::uint64_t> publishes{},services{},tested{},touches{},pushes{},faults{},cost_us{},cost_max_us{};
    std::atomic<std::uint64_t> scan_us{},body_us{},math_us{},slow_services{}; // slow_services: services that took over 100 us // the split of cost_us: registry scan, body reads, contact tests + writes
    // preempted: slow services the OS took the thread away from; write_us / write_max_us / slow_writes (> 50 us): time inside the velocity setter;
    // cast_seen: publishes that carried a cast entity, cast_held: hand-prop tests where it was the prop's (the entity pointers agree).
    std::atomic<std::uint64_t> preempted{},write_us{},write_max_us{},slow_writes{},cast_seen{},cast_held{};
    // discoveries: render-thread scans (discover); discover_us / discover_max_us: their cost
    std::atomic<std::uint64_t> discoveries{},discover_us{},discover_max_us{};
    // meets: meet() calls for a pushable prop the cast was holding the hand at; meet_shifts: calls that moved the drawn hand out of a prop; meet_latches: pinned props
    // (held off by the cast again)
    std::atomic<std::uint64_t> meets{},meet_shifts{},meet_latches{};
    // The drawn weapon's own body (weapon_body.hpp, user 2026-11-05): publishes, weapon-prop contacts (a proxy overlapped the prop), and
    // the velocity writes the weapon made. A weapon has no cast hold-off of its own beyond its world sweep, so it has no lag, no heat, no meet.
    // Per kind too (0 the ranged weapon, 1 the blade): a run where the sword shoves and the gun does not has to say so, not average it away.
    std::atomic<std::uint64_t> weapon_publishes{},weapon_touches{},weapon_pushes{};
    std::atomic<std::uint64_t> weapon_surface_solves{};   // weapon contacts solved on the game mesh's surface (weapon_body.hpp), not the beads
    inline static std::atomic<bool> real_weapon_surface{true};   // build/no-weapon-surface: the beads again
    std::array<std::vector<ContactSphere>,2> surface_points{};   // physics thread only (service)
    // 2026-12-05 (user, v1639: "the sword tip and blade go through the objects"): the swept contact (weapon_body.hpp weapon_swept_contact). Per side, the
    // surface at the pose the service last saw (surface_prev) and when it was published; a new pose is swept from it once, in the service that first sees it.
    // build/no-weapon-sweep: the current pose alone (v1639). Physics thread only.
    inline static std::atomic<bool> swept_weapon{true};
    std::array<std::vector<ContactSphere>,2> surface_prev{};std::array<double,2> surface_stamp{-1.,-1.},surface_dt{};
    std::array<const float (*)[3],2> surface_src{};std::array<std::uint64_t,2> surface_new_service{};
    std::vector<ContactSphere> sweep_near_;std::vector<unsigned> sweep_index_;
    // swept solves (a previous pose to sweep from), touches found before the current pose (the sweep caught what the end pose had passed), and the
    // weapon solve's cost (us total, worst)
    std::atomic<std::uint64_t> weapon_swept{},weapon_swept_early{},weapon_solve_us{},weapon_solve_max_us{};
    std::array<std::atomic<std::uint64_t>,2> weapon_publishes_kind{},weapon_touches_kind{},weapon_pushes_kind{};
    std::atomic<std::uint64_t> ragdoll_chooses{}; // 17-body searches for a guard's nearest limb
    // 2026-12-05 (user, v1627: "hand and weapons don't push the bodies"): where a body's limb drops out, per service and hand:
    // [0] limb in the solve, [1] palm within hand_span, [2] lag reject, [3] hand slower than still_speed, [4] touching, [5] write,
    // [6] weapon in reach, [7] weapon touching, [8] no limb (awake/carried/no body), [9] blocked (lockout), [10] keep-out, [11] too heavy
    std::array<std::atomic<std::uint64_t>,12> guard_why{};
    std::atomic<std::uint64_t> guard_min_mm{~0ull};   // nearest palm-to-limb box distance seen (mm)
    std::atomic<std::uint64_t> keepouts{}; // loose props skipped because they touch the player's body or lie under it (set_player)
    std::array<std::atomic<std::uint64_t>,2> capped_writes{}; // per side: velocity writes the mass-aware cap bound for that hand (push_force_n * dt / mass, C5)
    // The engine's time factor for pushes (C13): not read from the engine in phase 1 (its source is unverified, research open item 8), always 1.
    static constexpr double time_factor=1.,write_dt_min=1./240,write_dt_max=1./30,first_write_dt=1./90;
    // ContactInput::dt for a prop: the seconds since its last write, clamped; a first write (a new candidate: PropDrag starts fresh each approach) counts one
    // nominal frame, so no write is ever uncapped (C5). The push lab uses the same rule.
    static double write_dt(const PropDrag& drag,double now) {
        const double since=drag.since_write(now);
        return since>0?std::clamp(since,write_dt_min,write_dt_max):first_write_dt;
    }
    // Task 10 fix round: NativeGrab sets write_blocked so a body under the runaway lockout (or any ragdoll after a ragdoll write fault) is not pushed;
    // last_write_ragdoll says whether the write the callback is running is a guard's, so a faulted one trips the session latch.
    std::function<bool(std::uintptr_t entity,bool guard)> write_blocked;
    bool last_write_ragdoll=false;
    bool inline_discovery=true; // true: the registry scan runs inside service() (the unit tests); false: discover() runs it (native_grab.hpp)
    static constexpr std::uint64_t latch_services=150; // ~2 s of services with no discover() call at all: nobody calls it, the service scans after all
    HandContactConfig config{};
    // The empty hands and the forearms push as kinematic bodies (HandContactConfig::kinematic; user v1639: "it pushes very lightly"); weapons keep
    // `config` as it is. build/soft-hand-contact: false, the soft model and no forearms (dxgi_probe.cpp).
    bool kinematic_hands=true;
    // forearm contacts and writes; kept_away: writes not made because they would have pushed a prop beside the player toward him (keep-away)
    std::atomic<std::uint64_t> forearm_touches{},forearm_pushes{},kept_away{};
    bool hull_contact=true; // a prop with a real hull is touched at that hull, not at the cylinder/box fitted to its render bounds (hull_contact.hpp; build/no-hull-contact)
    std::int64_t scan_limit_us=40,service_limit_us=90; // a service stops scanning after 40 us and handling bodies after 90 us (the next service resumes)
    bool wanted() const {return wanted_.load(std::memory_order_relaxed);} // an open empty hand is published: the callback has work
    struct NoCpu {double operator()() const {return 0;}}; // the thread's CPU time in microseconds (monotonic; 0: not measured)
    // Render thread, every frame: where the player is (the camera origin). No loose prop that touches the player's body (a cylinder of player_radius around the eye, from
    // player_below under it to player_above over it) or lies under the player's feet is pushed: the engine moves a character out of a prop shoved into it or from under
    // its feet, and the player sees a launch (sim v509 s2a: the camera hopped 1.5 m before any push; no write of the contact explains it, but none may shove what the player stands on).
    // Props the game carries or has attached to the player are refused by native_rigid_body already. Without a position (a unit test) nothing is kept out.
    static constexpr double player_radius=.40,player_below=2.2,player_above=.3;
    static constexpr double limb_lag_m=.05;   // a palm this near a corpse limb's box is held there by that limb (lag trusted)
    // Render thread, every frame: the player carries a body natively (shoulder carry, CarryCorpse). While it is fresh no guard is pushed: the carry
    // owns the corpse, velocity writes would fight it.
    void set_carrying_body(bool carrying) {carry_until_.store(carrying?seconds()+.25:0.,std::memory_order_relaxed);} // one atomic: the gate holds until this time
    void set_player(Vec3 eye) {if(!finite(eye)) return;std::lock_guard<std::mutex> l(mutex_);player_eye_=eye;player_stamp_=seconds();}
    static constexpr double meet_latch=.08,meet_unlatch=.055,meet_fresh=.06,meet_stale=.15; // m, m, s, s
    // Render thread, in the hand's world-cast block (dxgi_probe.cpp). cast_entity: what the palm cast holds the hand at (0: nothing). prop: that is a light loose prop
    // this hand pushes, so the cast must not hold the hand off it; entity, shift: the prop the tracked hand overlaps most and how the drawn hand has to move to leave
    // it (zero: none), so tracked + shift touches the prop's surface. Nothing for a hand that is not pushing (closed, armed, holding), for a prop that is heavy or
    // out of reach, for a prop that does not give way (pinned), or for one the hand is more than meet_latch into (until it is back under meet_unlatch).
    // clamp_holding: the hand clamp holds this hand at the prop now. A latched (pinned) prop stays latched while it does, whatever the depth: a hand pushed on
    // through a pinned prop passes its middle, the way out shrinks under meet_unlatch, and an unlatch there would draw the tracked hand through the prop.
    // clamp_depth (hand_clamp.hpp clamp_depth, read while clamp_holding): how far the tracked grip is past the clamp's shell; the latch takes the deeper of it
    // and the contact's way out (a hand under a toppled bottle overlaps it shallowly while it is 20 cm past where the clamp holds it).
    struct Meeting {bool prop{};std::uintptr_t entity{};Vec3 shift{};};
    // The guard body the service chose for a candidate (any of the 17 bones) and re-read this service: what the clamp's exclusion sweep must skip.
    struct MetBody {std::uintptr_t entity{};int bone=-1;std::uint32_t handle{};};
    // Render thread: the body the service met of this guard (nullopt for a prop or an entity it has not chosen a body of).
    std::optional<MetBody> met_body(std::uintptr_t entity) {
        if(!entity) return std::nullopt;
        std::lock_guard<std::mutex> l(meet_mutex_);
        for(unsigned i=0;i<std::min<unsigned>(meet_.body_count,static_cast<unsigned>(meet_.bodies.size()));++i) if(meet_.bodies[i].entity==entity) return meet_.bodies[i];
        return std::nullopt;
    }
    static bool next_meet_latch(bool latched,double depth,bool clamp_holding) noexcept {
        return depth>meet_latch || (latched && (depth>=meet_unlatch || clamp_holding));
    }
    Meeting meet(unsigned side,std::uintptr_t cast_entity,bool clamp_holding=false,double clamp_depth=0) {
        Meeting m{};if(side>1) return m;
        {std::lock_guard<std::mutex> l(mutex_);if(!lanes_[side].active) {meet_latched_[side]=false;return m;}}
        std::lock_guard<std::mutex> l(meet_mutex_);const double now=seconds();
        if(now-meet_.stamp>meet_stale) {meet_latched_[side]=false;return m;}
        const bool fresh=now-meet_.side_stamp[side]<=meet_fresh;
        const double depth=fresh?length(meet_.outward[side]):0.;
        const double latch_depth=clamp_holding && std::isfinite(clamp_depth)?std::max(depth,clamp_depth):depth;
        const bool latched=next_meet_latch(meet_latched_[side],latch_depth,clamp_holding);
        if(latched && !meet_latched_[side]) ++meet_latches;
        meet_latched_[side]=latched;
        if(meet_latched_[side]) return m;
        if(cast_entity) for(unsigned i=0;i<meet_.count;++i) if(meet_.pushable[i]==cast_entity) {m.prop=true;++meets;}
        if(fresh && depth>0) {m.entity=meet_.entity[side];m.shift=meet_.outward[side];++meet_shifts;}
        return m;
    }

    // ---- The meet composed with the hand clamp (physical hands phase 1, Task 3 rulings I1-I3). Render thread, per side, per frame:
    //   fill_clamp_input(side,in,last.exclude) -> HandClamp::update -> meet_clamp(side,clamp,out,target) -> draw `drawn`,
    //   HandClamp::note_drawn(drawn) -> publish(..., held_by=result.held_by). The push lab runs compose_meet with its own (delayed) service data.
    struct MeetPublished {            // what the service told the render thread for this side
        bool fresh{};Vec3 outward{};std::uintptr_t entity{};                  // the way out of the prop the tracked hand overlaps most
        std::array<std::uintptr_t,8> pushable{};unsigned pushable_count{};    // props the contact pushes now (light, loose, not pinned)
        std::array<std::uintptr_t,ClampInput::loose_capacity> loose{};unsigned loose_count{};   // light loose props in reach, pinned or not
        bool pushable_has(std::uintptr_t e) const {for(unsigned i=0;i<std::min<unsigned>(pushable_count,8);++i) if(pushable[i]==e) return true;return false;}
        bool loose_has(std::uintptr_t e) const {
            for(unsigned i=0;i<std::min<unsigned>(loose_count,ClampInput::loose_capacity);++i) if(loose[i]==e) return true;
            return pushable_has(e);
        }
    };
    struct ClampMeet {
        Vec3 drawn{};                               // where the hand is drawn (then HandClamp::note_drawn)
        bool latched{},clamp_holding{},meeting{};   // the meet's latch after this frame; the clamp holds the hand at the prop's freshly hit plane; the meet moves the hand
        std::optional<std::uintptr_t> prop;         // the pushable prop the clamp holds the hand at (its planes are skipped by meet_drawn)
        Vec3 shift{};                               // the meet's way out (zero while latched)
        std::uintptr_t held_by{};                   // publish(held_by) / ContactInput::held: whose hold the drawn hand's lag is (0: none)
        std::optional<std::uintptr_t> exclude;      // next frame's ClampInput::exclude: the met prop, excluded from the extra sweep (I1)
        bool new_latch{};
    };
    struct MeetState {bool latched{};Vec3 offset{};bool has{};};   // per side: the latch; last frame's drawn hand - target (a meeting hand eases out of it)
    // Pure: one frame of the meet. state: this side's (updated). dt: seconds since the last frame. depth_latch=false drops the clamp's depth from the latch
    // (reference runs only). A meeting hand whose offset from the target shrinks eases at the clamp's release_speed, as the clamp's own hold does: a latch
    // that lets go of a 4 m/s swat's bottle does not throw the drawn hand 20 cm forward in a frame.
    // clamp_holding (I3): the clamp's contact is a pushable prop's plane that the last answered cast made or hit directly; only then does the clamp's depth
    // (hand_clamp.hpp clamp_depth) count toward the latch, and only then does the latch hold below meet_unlatch (next_meet_latch).
    static ClampMeet compose_meet(MeetState& state,const MeetPublished& pub,const HandClamp& clamp,unsigned side,const ClampOutput& out,
                                  const WorldTrackedPose& target,double dt,bool depth_latch=true) {
        ClampMeet r{};bool& latched=state.latched;
        const std::optional<std::uintptr_t> cast=out.valid && out.contact?std::optional<std::uintptr_t>{out.contact->entity}:std::nullopt;
        const bool cast_pushable=cast && pub.pushable_has(*cast);
        r.clamp_holding=cast_pushable && out.state==ClampState::contact && out.contact_fresh;
        const double depth=pub.fresh?length(pub.outward):0.;
        const double cd=r.clamp_holding && depth_latch?clamp_depth(out):0.;
        const double latch_depth=std::isfinite(cd)?std::max(depth,cd):depth;
        const bool was=latched;latched=next_meet_latch(latched,latch_depth,r.clamp_holding);r.latched=latched;r.new_latch=latched && !was;
        if(!latched) {
            if(cast_pushable) r.prop=cast;
            if(pub.fresh && depth>0 && std::isfinite(depth)) r.shift=pub.outward;
        }
        r.meeting=r.prop.has_value() || length(r.shift)>0;
        r.drawn=meet_drawn(clamp,side,out,target,r.meeting,r.prop,r.shift);
        if(r.meeting && state.has && std::isfinite(dt) && dt>0) {
            const Vec3 wanted=r.drawn-target.position;
            if(finite(wanted) && length(wanted)<length(state.offset)) {
                const Vec3 eased=state.offset+clamp_detail::clamp_length(wanted-state.offset,clamp.config().release_speed*std::min(dt,.1));
                r.drawn=clamp.keep_out(side,target.basis,target.position+eased,r.prop);
            }
        }
        state.offset=out.valid && finite(r.drawn-target.position)?r.drawn-target.position:Vec3{};state.has=out.valid;
        r.held_by=cast?*cast:(r.prop?*r.prop:(r.meeting?pub.entity:0));
        // The exclusion sweep runs while the hand meets a prop, and while the clamp holds it at a loose one (met or pinned): the wall behind is then
        // already held the frame a meet starts (its result lands a frame late).
        if(r.meeting) r.exclude=r.prop?r.prop:std::optional<std::uintptr_t>{pub.entity};
        else if(cast && pub.loose_has(*cast)) r.exclude=cast;
        if(r.exclude && !*r.exclude) r.exclude.reset();
        return r;
    }
    // Render thread: compose_meet with what the service published (the counters as meet() keeps them).
    ClampMeet meet_clamp(unsigned side,const HandClamp& clamp,const ClampOutput& out,const WorldTrackedPose& target) {
        MeetPublished pub{};
        if(side>1) return compose_meet_none(clamp,side,out,target);
        {std::lock_guard<std::mutex> l(mutex_);if(!lanes_[side].active) {std::lock_guard<std::mutex> m(meet_mutex_);meet_state_[side]={};meet_last_[side]=0;return compose_meet_none(clamp,side,out,target);}}
        std::lock_guard<std::mutex> l(meet_mutex_);const double now=seconds();
        if(now-meet_.stamp>meet_stale) {meet_state_[side]={};meet_last_[side]=0;return compose_meet_none(clamp,side,out,target);}
        pub.fresh=now-meet_.side_stamp[side]<=meet_fresh;pub.outward=meet_.outward[side];pub.entity=meet_.entity[side];
        pub.pushable=meet_.pushable;pub.pushable_count=meet_.count;pub.loose=meet_.loose;pub.loose_count=meet_.loose_count;
        auto& state=meet_state_[side];
        const double dt=meet_last_[side]>0?now-meet_last_[side]:0.;meet_last_[side]=now;
        const auto r=compose_meet(state,pub,clamp,side,out,target,dt);
        if(r.new_latch) ++meet_latches;
        if(r.prop) ++meets;
        if(length(r.shift)>0) ++meet_shifts;
        return r;
    }
    // Render thread, before HandClamp::update: the loose props near the hand (I2) and the met prop to exclude (I1, from last frame's meet_clamp).
    void fill_clamp_input(unsigned side,ClampInput& in,std::optional<std::uintptr_t> exclude) {
        in.loose_count=0;in.kick={};in.exclude.reset();
        if(side>1) return;
        std::lock_guard<std::mutex> l(meet_mutex_);
        if(seconds()-meet_.stamp>meet_stale) return;
        in.loose=meet_.loose;in.loose_count=std::min<std::size_t>(meet_.loose_count,ClampInput::loose_capacity);
        if(seconds()-meet_.side_stamp[side]<=meet_fresh) in.kick=meet_.outward[side];   // the way out the meet will take: the wall tip looks that way at rest
        in.exclude=exclude;
    }

    void install(const std::filesystem::path& file) {
        log_.open(file,std::ios::trunc);log_on_=log_.is_open();
        // gap/error/trim/friction/lag/held: the terms of the control (hand_contact.hpp) behind this write: lag is the size of the cast's shift of the drawn hand (m),
        // held 1 when the cast held the hand at this prop
        if(log_) log_<<"tick_ms,side,entity_id,handle,mass_raw_hex,mass_kg,depth,hand_speed,body_speed_before,body_speed_after,nx,ny,nz,gap,error,trim,friction,lag,held,turn,weapon\n";
        if(!file.empty()) slow_.open(file.parent_path()/L"native-hand-contact-slow.csv",std::ios::trunc);   // v1046: diagnostics off = empty file; parent_path()/name would be relative
        if(slow_) slow_<<"tick_ms,total_us,cpu_us,scan_us,body_us,math_us,write_max_us,query_max_us,fulls,writes,near,tested\n";
        {std::lock_guard<std::mutex> l(log_mutex_);pending_.clear();slow_pending_.clear();}
        slow_logged_=0;latched_=false;{std::lock_guard<std::mutex> l(found_mutex_);found_.clear();gone_.clear();service_game_=service_world_=0;}
        std::lock_guard<std::mutex> l(mutex_);lanes_={};near_.clear();seen_={};cursor_=1;cycle_=0;slot_entity_.clear();slot_prop_.clear();logged_=0;refresh();
    }
    // Render thread. The geometry (open-hand finger chains) is rebuilt when the arm binding changes.
    void set_geometry(unsigned side,const std::optional<rig::HandGeometry>& geometry) {
        if(side>1) return;
        std::lock_guard<std::mutex> l(mutex_);lanes_[side].geometry=geometry;lanes_[side].active=false;refresh();
    }
    // active: an empty open hand in gameplay. drawn: the pose the hand is drawn at (collision may have moved it); raw: the tracked
    // pose (its velocity drives the push). The motion is tracked even while inactive, so a hand opening on a prop already has it.
    // held_by: the entity the world cast last held this hand at (0: none); the drawn hand is back from the tracked one by its shift.
    void publish(unsigned side,bool active,const WorldTrackedPose& drawn,const WorldTrackedPose& raw,const std::array<float,5>& curl,std::uintptr_t held_by=0,Vec3 palm_offset={},const HandJointTurns* turns=nullptr,bool fist=false,
            const std::array<Vec3,2>* forearm=nullptr) {   // forearm: the drawn wrist and elbow (nullptr: no solid forearm this frame)
        if(side>1) return;
        const double now=seconds();++publishes;drain_log(now);
        std::lock_guard<std::mutex> l(mutex_);auto& lane=lanes_[side];
        bool turns_valid=true;
        if(turns)for(const auto& finger:turns->joints)for(const auto turn:finger)turns_valid=turns_valid && std::isfinite(turn);
        if(!turns_valid || !grab_pose_valid(drawn) || !finite(raw.position) || !finite(palm_offset) || length(palm_offset)>.5) {lane.active=false;lane.motion.reset();arms_[side]={};++lane.serial;refresh();return;}
        lane.motion.sample(raw.position,now);
        {   auto& arm=arms_[side];   // the forearm's spheres and its middle's velocity (a 10-50 cm wrist-elbow segment, else none)
            const double span=forearm && finite((*forearm)[0]) && finite((*forearm)[1])?length((*forearm)[1]-(*forearm)[0]):0.;
            arm.active=span>.1 && span<.5;
            // ponytail: one velocity for the whole forearm (its middle's); a forearm swung about the elbow pushes at its middle's speed. Per-sphere velocities if that reads weak.
            if(arm.active) {arm.motion.sample(((*forearm)[0]+(*forearm)[1])*.5,now);arm.proxies=forearm_proxies((*forearm)[0],(*forearm)[1]);arm.velocity=arm.motion.velocity();arm.stamp=now;}
            else arm.motion.reset();
        }
        lane.active=active && lane.geometry;
        if(lane.active) {auto palm=drawn;palm.position=palm.position+palm_offset;lane.proxies=turns?hand_proxies(*lane.geometry,palm,*turns):hand_proxies(*lane.geometry,palm,curl);lane.velocity=lane.motion.velocity();lane.lag=raw.position-drawn.position;lane.held_by=held_by;lane.fist=fist;lane.stamp=now;}
        ++lane.serial;refresh();
    }
    void release(unsigned side) {if(side>1) return;drain_log(seconds());std::lock_guard<std::mutex> l(mutex_);lanes_[side].active=false;lanes_[side].motion.reset();
        lanes_[side].weapon=false;lanes_[side].weapon_motion.reset();arms_[side]={};++lanes_[side].serial;refresh();}
    void clear() {release(0);release(1);}
    // Render thread, per frame: the drawn weapon's body (weapon_body.hpp). `body` is posed at the pose the weapon is drawn at (the hand
    // clamp's and the weapon sweep's grip), and its motion is sampled at WeaponBody::sample. blade: the sword (for the per-kind counters).
    // active false, or a body that is not usable: the lane is cleared (a weapon put away must not keep pushing). The hand's own lane is
    // untouched: an armed hand keeps publishing `active=false`.
    void publish_weapon(unsigned side,bool active,const WeaponBody& body,bool blade=false,bool rigid=true) {
        if(side>1) return;
        const double now=seconds();++weapon_publishes;++weapon_publishes_kind[blade?1:0];
        std::lock_guard<std::mutex> l(mutex_);auto& lane=lanes_[side];
        bool usable=active && body.valid() && body.count<=hand_proxy_count;
        for(unsigned i=0;usable && i<body.count;++i)
            usable=finite(body.proxies[i].centre) && std::isfinite(body.proxies[i].radius) && body.proxies[i].radius>0 && body.proxies[i].radius<.3;
        if(!usable) {const bool was=lane.weapon;lane.weapon=false;lane.weapon_motion.reset();if(was) {++lane.serial;refresh();}return;}
        lane.weapon_motion.sample(body.sample,now);
        lane.weapon_proxies=body.proxies;lane.weapon_count=body.count;lane.weapon_velocity=lane.weapon_motion.velocity();
        lane.surface=real_weapon_surface.load(std::memory_order_relaxed)?body.surface:nullptr;lane.surface_n=body.surface_n;lane.surface_frame=body.frame;lane.surface_scale=body.scale;lane.surface_reversed=body.reversed;lane.surface_owner=body.surface_owner;
        lane.weapon=true;lane.weapon_blade=blade;lane.weapon_rigid=rigid;lane.weapon_stamp=now;
        ++lane.serial;refresh();
    }

    // Render thread: the contact pushes this entity now (light, loose, not pinned: the service's last list, fresh). 2026-12-05 (user, v1639: "the
    // barrel doesn't move anything"): the weapon sweep (WeaponCollision, dxgi_probe.cpp) held the drawn weapon off such a prop by its segment radius
    // plus a 1 cm skin, so the weapon's real surface never met it; the sweep passes through what this says the contact pushes, as the hand clamp
    // does for the hands (meet). A pinned prop is not on the list: it still stops the weapon.
    // H4 2026-12-05 (weapon_heft.hpp): the prop the drawn weapon's body touched deepest in the service's last pass, per side (the weapon branch below):
    // its mass, the way out (HandContact::normal, prop -> weapon) and whether it is blocked. Empty (entity 0): touching nothing, or the list is stale.
    struct WeaponTouch {std::uintptr_t entity{};Vec3 normal{};double mass{},depth{};bool blocked{};};
    // ... and whether an entity is a light loose prop in reach (the service's `loose` list, fresh), pinned or not: the weapon sweep passes into it.
    bool loose_entity(std::uintptr_t entity) {
        if(!entity) return false;
        std::lock_guard<std::mutex> l(meet_mutex_);
        if(seconds()-meet_.stamp>meet_stale) return false;
        for(unsigned i=0;i<std::min<unsigned>(meet_.loose_count,static_cast<unsigned>(meet_.loose.size()));++i) if(meet_.loose[i]==entity) return true;
        return false;
    }
    WeaponTouch weapon_touch(unsigned side) {
        std::lock_guard<std::mutex> l(meet_mutex_);
        if(side>1 || seconds()-meet_.stamp>meet_stale) return {};
        return meet_.weapon_touch[side];
    }
    bool pushes_entity(std::uintptr_t entity) {
        if(!entity) return false;
        std::lock_guard<std::mutex> l(meet_mutex_);
        if(seconds()-meet_.stamp>meet_stale) return false;
        for(unsigned i=0;i<std::min<unsigned>(meet_.count,static_cast<unsigned>(meet_.pushable.size()));++i) if(meet_.pushable[i]==entity) return true;
        return false;
    }

    // Physics thread, from the dispatcher callback. `world` is the dispatcher's own; `held` are the entities a hand holds
    // physically. write(world, handle, linear[3], angular[3]) is the velocity setter.
    // `scan` reads everything (native_grab.hpp's ScanReader: its block cache serves the entity scan and the body reads alike).
    template<class Scan,class Write,class Cpu=NoCpu> void service(Scan& scan,std::uintptr_t base,std::uintptr_t world,std::uint64_t now_ms,
            const std::array<std::uintptr_t,2>& held,Write&& write,Cpu cpu=Cpu{}) {
        std::array<Hand,2> hands{};const double now=seconds();std::optional<Vec3> player;
        snapshot(hands,now,true,&player);
        std::array<Arm,2> arms{};if(kinematic_hands) snapshot_arms(arms,now);
        if(!inline_discovery && !latched_.load(std::memory_order_relaxed) && services.load()>=latch_services && discoveries.load()==0) latched_=true;
        bool starved=false; // latched, but discover() held the slot tables
        bool scan_here=inline_discovery || latched_.load(std::memory_order_relaxed);
        // The slot tables belong to one scanner at a time (discover() on the render thread, or this service once latched). The turn is held to
        // the end of the service; a service that finds discover() mid-scan skips its own scan this time and handles what it was handed.
        ScanTurn scan_turn(scanning_,scan_here);
        if(scan_here && !scan_turn.owned()) {scan_here=false;starved=true;}   // discover() is mid-scan: try again at the very next service (discover() returns for good once latched)
        if(!hands[0].pushing() && !hands[1].pushing() && !arms[0].active && !arms[1].active) {
            near_.clear();seen_={};
            std::unique_lock<std::mutex> lock(meet_mutex_,std::try_to_lock);if(lock.owns_lock()) meet_.stamp=0; // nothing is met any more (meet() also checks the lane)
            return;
        }
        if(hands[0].serial==seen_[0] && hands[1].serial==seen_[1]) return; // nothing new since the last service
        seen_={hands[0].serial,hands[1].serial};
        if(starved) seen_={};   // so the next service runs again and takes its scan
        const auto began=std::chrono::steady_clock::now();const double cpu_began=cpu();++services;
        const auto micros=[](std::chrono::steady_clock::duration d) {return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(d).count());};
        const auto game=rig::value<std::uintptr_t>(scan,base+0x39a5290);
        if(!game || !rig::typed(scan,base,*game,0x1c940a8)) return;
        const auto live=rig::value<std::uintptr_t>(scan,*game+0x60410);
        if(!live || *live!=world) return;
        const auto palm_distance=[&](Vec3 p) { // to the nearest part of the solid bodies (a palm, a gun's breech or muzzle)
            double best=1e9;for(const auto& h:hands) best=std::min(best,h.distance(p));return best;};
        // A new level (or a reload) is a new registry: forget the slot classes and the candidates.
        if(scan_here) {
            if(slot_entity_.size()!=registry_size || game_!=*game || world_!=world) {
                slot_entity_.assign(registry_size,0);slot_prop_.assign(registry_size,0);near_.clear();game_=*game;world_=world;cursor_=1;cycle_=0;
            }
        } else {
            if(service_game_!=*game || service_world_!=world) {near_.clear();service_game_=*game;service_world_=world;}
            std::unique_lock<std::mutex> lock(found_mutex_,std::try_to_lock); // what discover() found since the last service; a busy lock waits for the next one
            if(lock.owns_lock()) {
                for(const auto gone:gone_) near_.erase(std::remove_if(near_.begin(),near_.end(),[&](const Near& n){return n.entity==gone;}),near_.end());
                for(const auto entity:found_) if(near_.size()<near_capacity && std::none_of(near_.begin(),near_.end(),[&](const Near& n){return n.entity==entity;})) near_.push_back({entity});
                found_.clear();gone_.clear();
            }
        }
        std::chrono::steady_clock::duration body_time{},math_time{};
        unsigned writes=0,fulls=0;std::uint64_t write_peak=0;
        std::array<MetBody,8> met_bodies{};unsigned met_count=0;
        std::array<std::uintptr_t,8> pushable{};unsigned pushables=0;std::array<std::uintptr_t,ClampInput::loose_capacity> loose{};unsigned looses=0;std::array<WeaponTouch,2> weapon_touch{};std::array<Vec3,2> outward{};std::array<std::uintptr_t,2> outward_entity{}; // what meet() is told
        std::array<bool,2> lag_owned{}; // the entity the cast holds a hand at (or the hand meets) is a prop of ours: that hand's lag is trusted for every prop
        for(unsigned side=0;side<2;++side) lag_owned[side]=hands[side].active && hands[side].held_by && std::any_of(near_.begin(),near_.end(),[&](const Near& n){return n.entity==hands[side].held_by;});
        for(auto it=near_.begin();it!=near_.end();) {
            auto& n=*it;
            if(std::chrono::steady_clock::now()-began>std::chrono::microseconds(service_limit_us)) break; // the rest next service
            if(n.ignore_until>now_ms) {++it;continue;} // refused as a prop: not read at all until it expires
            const auto t0=std::chrono::steady_clock::now();
            if(!n.kind) { // what the scan found: a prop (1) or a guard's body (2), classified once
                n.kind=prop_class(scan,base,n.entity);
                if(n.kind==class_unread) {n.kind=0;++it;continue;} // the probe failed: ask again next service
                if(!n.kind) {it=near_.erase(it);continue;}
            }
            const bool guard=n.kind==2;
            // Where it is. A body in reach last service is refreshed from its record (which is also its position); the rest cost
            // one position read. A guard has no light refresh: his origin says whether to look, his limb is re-read below.
            bool refreshed=false;Vec3 at{};
            if(n.body && n.in_reach && !guard) {
                refreshed=refresh_body(scan,*game,n);
                if(refreshed) at=n.body->pose.position;else {n.body.reset();n.in_reach=false;}
            }
            if(!refreshed) {
                const auto pos=rig::value<std::array<float,3>>(scan,n.entity+0x300);
                if(!pos) {it=near_.erase(it);continue;}
                at={(*pos)[0],(*pos)[1],(*pos)[2]};
            }
            double d=palm_distance(at);
            if(guard && n.body) d=std::min(d,palm_distance(n.body->pose.position)); // the origin can lie metres from the hand's limb
            if(d>keep_reach+(guard?npc_extra_reach:0.)) {it=near_.erase(it);continue;}
            ++it;
            if(!guard && d>n.reach) {n.in_reach=false;body_time+=std::chrono::steady_clock::now()-t0;continue;}
            const bool want_full=guard || !refreshed || now_ms>=n.next_full; // in reach and not just refreshed, or due: the full read
            const bool tired=fulls>=max_full_reads || (fulls>=1 && std::chrono::steady_clock::now()-began>std::chrono::microseconds(service_limit_us/3)); // a full read is ~45 reads
            if(guard) {
                // C2: a guard's limb is re-read in full every service (his bodies move with him), and the limb nearest a palm is chosen again when
                // due, or when the hand left the limb it had; every choose, failed or not, waits rechoose_ms. Only a dead or unconscious guard that
                // is not carried is ever read.
                if(now<carry_until_.load(std::memory_order_relaxed)) {n.body.reset();n.in_reach=false;body_time+=std::chrono::steady_clock::now()-t0;continue;}
                const auto nearest_palm=[&](Vec3 p) { // the nearest point of the solid bodies: a palm, a gun's breech or its muzzle
                    Vec3 best{};double least=1e18;
                    const auto take=[&](Vec3 c) {const double d=length(c-p);if(d<least) {least=d;best=c;}};
                    for(const auto& h:hands) {
                        if(h.active) take(h.proxies[0].centre);
                        if(h.weapon && h.weapon_count) {take(h.weapon_proxies[0].centre);take(h.weapon_proxies[h.weapon_count-1].centre);}
                    }
                    return best;};
                bool choose=!n.body || now_ms>=n.next_full;
                if(!choose && n.body->bounds) {
                    const Vec3 palm=nearest_palm(n.body->pose.position);
                    if(length(n.body->bounds->closest(palm)-palm)>hand_span) choose=true; // not by this limb any more: look for another, or wait
                }
                if(choose && now_ms<n.rechoose_after) { // searched a moment ago: keep the limb (re-read below), or wait
                    if(!n.body || !n.body->bounds || length(n.body->bounds->closest(nearest_palm(n.body->pose.position))-nearest_palm(n.body->pose.position))>hand_span) {body_time+=std::chrono::steady_clock::now()-t0;continue;}
                    choose=false;
                }
                if(tired) {body_time+=std::chrono::steady_clock::now()-t0;continue;} // waits for the next service
                ++fulls;
                std::optional<NativeRigidBody> body;
                if(ragdoll_pushable_state(scan,n.entity)) {
                    if(!choose) {body=native_ragdoll_body(scan,base,n.entity,n.body->bone);if(body && !ragdoll_pushable_body(scan,*body)) body.reset();}
                    if(!body && now_ms>=n.rechoose_after) {++ragdoll_chooses;body=pushable_ragdoll_body(scan,base,n.entity,nearest_palm(n.body?n.body->pose.position:at));choose=true;}
                }
                if(choose) n.rechoose_after=now_ms+rechoose_ms;
                const auto motion=body?native_motion(scan,*body):std::nullopt;
                if(!body || !body->bounds || body->world!=world) {++guard_why[8];n.ignore_until=now_ms+guard_ignore_ms;n.body.reset();n.in_reach=false;body_time+=std::chrono::steady_clock::now()-t0;continue;} // awake, carried, gone or not a body
                if(!motion) {n.body.reset();n.in_reach=false;body_time+=std::chrono::steady_clock::now()-t0;continue;}
                if(choose) n.next_full=now_ms+full_period_ms+(n.entity>>4)%256;
                if(n.body && n.body->bone!=body->bone) {n.drag=PropDrag{};n.engaged_until=0;} // a new limb: the old one's friction and contact say nothing about it
                n.body=*body;n.velocity=motion->velocity;
                n.inverse_mass=motion->inverse_mass;n.mass=prop_mass(motion->inverse_mass,*body->bounds);
                n.reach=length(body->bounds->maximum-body->bounds->minimum)*.5+hand_span+.05;++tested;
            } else {
            if(want_full && tired && !refreshed) {body_time+=std::chrono::steady_clock::now()-t0;continue;} // waits for the next service
            if(want_full && !tired) {
                ++fulls;
                const auto body=native_rigid_body(scan,base,n.entity,true);
                const auto motion=body?native_motion(scan,*body):std::nullopt;
                if(!body || !body->bounds || body->world!=world) {n.ignore_until=now_ms+1000;n.body.reset();n.in_reach=false;body_time+=std::chrono::steady_clock::now()-t0;continue;} // not a loose prop
                if(!motion) {n.body.reset();n.in_reach=false;body_time+=std::chrono::steady_clock::now()-t0;continue;}
                n.body=*body;n.next_full=now_ms+full_period_ms+(n.entity>>4)%256;n.velocity=motion->velocity;
                n.inverse_mass=motion->inverse_mass;n.mass=prop_mass(motion->inverse_mass,*body->bounds);
                n.reach=length(body->bounds->maximum-body->bounds->minimum)*.5+hand_span+.05;++tested;
            }
            }
            n.in_reach=true;n.drag.observe(n.velocity,now); // the velocity found now, against what the last write left it with
            const auto t1=std::chrono::steady_clock::now();body_time+=t1-t0;
            if(n.body->entity==held[0] || n.body->entity==held[1]) continue;
            // Kinematic hands: a prop beside the player (a table he leans over: the cylinder is round his eye, not his feet) is pushed, only away from him;
            // what lies under him (within guard_feet_radius of his eye, half a metre or more below it) never is.
            bool keep_away=false;
            if(player && near_player(*n.body->bounds,*player,guard)) {
                const auto& b=*n.body->bounds;const double fx=std::max({b.minimum.x-player->x,0.,player->x-b.maximum.x}),fy=std::max({b.minimum.y-player->y,0.,player->y-b.maximum.y});
                const bool under=std::hypot(fx,fy)<guard_feet_radius && b.maximum.z<player->z-.5;
                if(guard || !kinematic_hands || under) {++keepouts;if(guard) ++guard_why[10];continue;}
                keep_away=true;
            } // against the player's body or under his feet: never shoved
            const double heavy=guard?heavy_kg_ragdoll:config.heavy_kg; // per candidate: a guard's bodies are jointed, a prop stands alone
            const bool met=n.mass>0 && n.mass<heavy && !n.drag.blocked(now); // a loose prop in reach the contact pushes and that gives way
            if(guard && met_count<met_bodies.size()) met_bodies[met_count++]={n.entity,n.body->bone,n.body->handle};
            if(met && pushables<pushable.size()) pushable[pushables++]=n.entity;
            if(n.mass>0 && n.mass<heavy && looses<loose.size()) loose[looses++]=n.entity; // light and loose, pinned or not: the clamp never snaps on it
            HandContactConfig contact_config=config;contact_config.heavy_kg=heavy;
            HandContactConfig hand_config=contact_config;hand_config.kinematic=kinematic_hands;   // the hands' and forearms' (the weapons keep contact_config)
            rig::HeldShape shape;
            try {shape=prop_shape(*n.body);} catch(const std::invalid_argument&) {continue;}
            const HullQuery hull_query{n.body->hull,n.body->pose};const HullQuery* const real_hull=hull_contact && n.body->hull && n.body->hull->whole.solid?&hull_query:nullptr; // solid: a capsule hull (a point or a segment) keeps the fitted shape
            if(guard) {++guard_why[0];if(!(n.mass>0 && n.mass<heavy)) ++guard_why[11];}
            if(write_blocked && write_blocked(n.entity,guard)) {if(guard) ++guard_why[9];continue;} // lockout or latch: this body is left alone (it still counted as met above)
            Vec3 velocity=n.velocity,spin{};bool pushed=false;std::array<bool,2> capped{};
            const double dt=write_dt(n.drag,now);
            for(unsigned side=0;side<2;++side) {
                const auto& hand=hands[side];
                if(!hand.pushing() && !arms[side].active) continue;
                ContactInput input;input.hull=real_hull;input.engaged=n.engaged_until>now_ms;input.lag=hand.active?hand.lag:Vec3{};input.held=hand.active && hand.held_by && hand.held_by==n.entity;if(input.held) ++cast_held;input.lag_known=lag_owned[side];input.friction=n.drag.compensation();input.fist=hand.fist&&!guard; // a punch is for props; guards are hit by the fist-hit damage path
                input.trim=n.drag.trim();input.age=input.engaged?now-n.engaged_at:0.;
                input.blocked=n.drag.blocked(now);input.stalled=n.drag.stalled(now);input.basis=n.body->pose.basis;input.dt=dt;input.time_factor=time_factor;
                const auto reach=[&](Vec3 c) {return length(n.body->bounds->closest(c)-c)<=hand_span;};
                if(guard && hand.active) {const auto c=hand.proxies[0].centre;const auto mm=static_cast<std::uint64_t>(length(n.body->bounds->closest(c)-c)*1000);
                    auto low=guard_min_mm.load();while(mm<low && !guard_min_mm.compare_exchange_weak(low,mm)) {}}
                if(hand.active && reach(hand.proxies[0].centre)) {
                    // 2026-12-05 (sim v1632 SLOT37: 908 of 908 in-reach limb frames refused for lag): the clamp holds the palm off a corpse limb but
                    // its cast names another entity than the corpse, so the lag looked foreign. A palm held at this limb's box is held by this limb.
                    if(guard && !input.held && !input.lag_known) {const auto c=hand.proxies[0].centre;if(length(n.body->bounds->closest(c)-c)<=limb_lag_m) input.lag_known=true;}
                    if(guard) {++guard_why[1];if(!input.held && !input.lag_known && length(Vec3{input.lag.x,input.lag.y,0})>contact_config.lag_trust) ++guard_why[2];
                        if(length(hand.velocity)<contact_config.still_speed) ++guard_why[3];}
                    const auto result=hand_contact(hand.proxies,shape,hand.velocity,velocity,n.mass,hand_config,input);
                    if(guard && result.touching) ++guard_why[4];
                    if(met && length(result.outward)>length(outward[side])) {outward[side]=result.outward;outward_entity[side]=n.entity;}
                    if(result.touching) ++touches;
                    if(result.driving) {if(n.engaged_until<=now_ms) n.engaged_at=now;n.engaged_until=now_ms+config.engage_ms;}
                    n.drag.steer(result,now);
                    if(result.push || result.turn) { // a velocity to write, or only the uprighting spin (the velocity stays)
                        log_row(now_ms,side,*n.body,n.inverse_mass,n.mass,result,length(hand.velocity),length(velocity),input,!result.push); // every write, spin-only ones too
                        velocity=result.velocity;spin=result.spin;pushed=true;capped[side]=result.capped;
                    }
                }
                // The forearm (kinematic hands; user v1639: "arms should be physical objects"): its spheres where the arm is drawn (the arm collision holds
                // it out of walls), at the forearm's own velocity. No cast bookkeeping and no meet: nothing moves the drawn arm for a prop.
                if(arms[side].active) {
                    bool arm_reach=false;for(const auto& s:arms[side].proxies) arm_reach=arm_reach || reach(s.centre);
                    if(arm_reach) {
                        ContactInput arm=input;arm.lag={};arm.held=false;arm.lag_known=true;arm.fist=false;
                        const auto result=hand_contact(arms[side].proxies,shape,arms[side].velocity,velocity,n.mass,hand_config,arm);
                        if(result.touching) {++touches;++forearm_touches;}
                        if(result.driving) {if(n.engaged_until<=now_ms) n.engaged_at=now;n.engaged_until=now_ms+config.engage_ms;}
                        n.drag.steer(result,now);
                        if(result.push || result.turn) {
                            log_row(now_ms,side,*n.body,n.inverse_mass,n.mass,result,length(arms[side].velocity),length(velocity),arm,!result.push);
                            velocity=result.velocity;spin=result.spin;pushed=true;capped[side]=capped[side] || result.capped;++forearm_pushes;
                        }
                    }
                }
                // The drawn gun (weapon_body.hpp): the same solve on its own proxies and its barrel's velocity. It carries none of the hand's
                // cast bookkeeping — no lag (the gun is drawn where it is drawn) and no held entity — and it never moves the hand (no meet).
                if(hand.weapon && hand.weapon_count) {
                    bool gun_reach=false;
                    for(unsigned i=0;i<hand.weapon_count && !gun_reach;i+=3) gun_reach=reach(hand.weapon_proxies[i].centre); // every third proxy: the ends cover the barrel's middle
                    if(!gun_reach) gun_reach=reach(hand.weapon_proxies[hand.weapon_count-1].centre);
                    if(gun_reach) {
                        if(guard) ++guard_why[6];
                        ContactInput gun=input;gun.lag={};gun.held=false;gun.lag_known=true;
                        // The gun and the crossbow are rigid bodies in the hand: their contact strikes at the barrel's own speed from the first
                        // frame (ContactInput::rigid), which is what "collides like the sword" needs — the sword only ever felt solid because a
                        // swing clears the swat threshold, while a barrel moved at aiming or walking speed wrote write_step (8 cm/s) a frame.
                        // The blade keeps the ride the user accepted.
                        gun.rigid=hand.weapon_rigid;
                        // 2026-12-05: the weapon's REAL body - the game mesh's surface, posed where the weapon is drawn - against the prop's real hull,
                        // as the hands are (the beads above only cull). Built once per hand per service.
                        // Built once per published pose; the pose before it is kept to sweep from (a new pose is swept in the service that first sees it).
                        if(hand.surface && surface_stamp[side]!=hand.surface_stamp) {
                            std::swap(surface_prev[side],surface_points[side]);
                            weapon_surface_spheres(hand.surface,hand.surface_n,hand.surface_frame,hand.surface_scale,hand.surface_reversed,surface_points[side]);
                            const double gap=hand.surface_stamp-surface_stamp[side];
                            surface_dt[side]=swept_weapon.load(std::memory_order_relaxed) && surface_src[side]==hand.surface && surface_prev[side].size()==surface_points[side].size() &&
                                gap>0 && gap<=weapon_sweep_dt_max?gap:0.;
                            surface_src[side]=hand.surface;surface_stamp[side]=hand.surface_stamp;surface_new_service[side]=services.load(std::memory_order_relaxed);}
                        const bool real=hand.surface && !surface_points[side].empty();if(real) ++weapon_surface_solves;
                        const bool sweep=real && surface_dt[side]>0 && surface_new_service[side]==services.load(std::memory_order_relaxed);
                        static const std::vector<ContactSphere> unswept;
                        const auto w0=std::chrono::steady_clock::now();
                        const auto swept=real?weapon_swept_contact(sweep?surface_prev[side]:unswept,surface_points[side],sweep?surface_dt[side]:0.,shape,hand.weapon_velocity,velocity,n.mass,
                            contact_config,gun,sweep_near_,sweep_index_):WeaponSweepResult{};
                        const auto result=real?swept.contact:hand_contact(hand.weapon_proxies,shape,hand.weapon_velocity,velocity,n.mass,contact_config,gun);
                        const Vec3 weapon_v=real?swept.velocity:hand.weapon_velocity;   // the speed of the weapon's points that met the prop
                        {const auto spent=micros(std::chrono::steady_clock::now()-w0);weapon_solve_us+=spent;auto top=weapon_solve_max_us.load();while(spent>top && !weapon_solve_max_us.compare_exchange_weak(top,spent)) {}}
                        if(sweep) {++weapon_swept;if(result.touching && swept.step<swept.steps) ++weapon_swept_early;}
                        if(result.touching) {if(guard) ++guard_why[7];++weapon_touches;++weapon_touches_kind[hand.weapon_blade?1:0];
                            if(!guard && result.depth>=weapon_touch[side].depth) weapon_touch[side]={n.entity,result.normal,n.mass,result.depth,input.blocked};}   // H4: the heft's prop
                        if(result.driving) {if(n.engaged_until<=now_ms) n.engaged_at=now;n.engaged_until=now_ms+config.engage_ms;}
                        n.drag.steer(result,now);
                        if(result.push || result.turn) {
                            log_row(now_ms,side,*n.body,n.inverse_mass,n.mass,result,length(weapon_v),length(velocity),gun,!result.push,true);
                            velocity=result.velocity;spin=result.spin;pushed=true;capped[side]=result.capped;++weapon_pushes;++weapon_pushes_kind[hand.weapon_blade?1:0];
                        }
                    }
                }
            }
            if(pushed && keep_away) {const Vec3 out=n.body->pose.position-*player;if(velocity.x*out.x+velocity.y*out.y<0) {pushed=false;++kept_away;}}   // toward the player: not written
            if(pushed && writes<max_writes) {
                const std::array<float,3> linear{static_cast<float>(velocity.x),static_cast<float>(velocity.y),static_cast<float>(velocity.z)};
                const std::array<float,3> turn{static_cast<float>(spin.x),static_cast<float>(spin.y),static_cast<float>(spin.z)};
                const auto w0=std::chrono::steady_clock::now();
                if(guard) ++guard_why[5];
                last_write_ragdoll=guard;write(world,n.body->handle,linear,turn);++writes;++pushes;for(unsigned side=0;side<2;++side) if(capped[side]) ++capped_writes[side];n.velocity=velocity;n.drag.wrote(velocity,now);
                const auto spent=micros(std::chrono::steady_clock::now()-w0);write_us+=spent;write_peak=std::max(write_peak,spent);
                if(spent>50) ++slow_writes;
                auto top=write_max_us.load();while(spent>top && !write_max_us.compare_exchange_weak(top,spent)) {}
            }
            math_time+=std::chrono::steady_clock::now()-t1;
        }
        {   // for the render thread: the props the contact pushes and the way out of the one each hand overlaps most (a busy lock waits for the next service)
            std::unique_lock<std::mutex> lock(meet_mutex_,std::try_to_lock);
            if(lock.owns_lock()) {
                meet_.bodies=met_bodies;meet_.body_count=met_count;meet_.pushable=pushable;meet_.count=pushables;meet_.loose=loose;meet_.loose_count=looses;meet_.stamp=now;meet_.weapon_touch=weapon_touch;
                for(unsigned side=0;side<2;++side) if(hands[side].active) {meet_.outward[side]=outward[side];meet_.entity[side]=outward_entity[side];meet_.side_stamp[side]=now;}
            }
        }
        // The registry scan comes last (inline mode; in the game discover() does it elsewhere): the pushes (the time-critical part) are never kept
        // waiting by it, and it gets what is left of the service, at most scan_limit_us.
        const auto scan_t0=std::chrono::steady_clock::now();
        if(scan_here) scan_registry(scan,base,*game,hands,std::min(began+std::chrono::microseconds(service_limit_us),scan_t0+std::chrono::microseconds(scan_limit_us)),
            [&](std::uintptr_t entity) {
                if(std::any_of(near_.begin(),near_.end(),[&](const Near& n){return n.entity==entity;})) return;
                if(near_.size()<near_capacity) near_.push_back({entity});},
            [&](std::uintptr_t gone) { // a slot's entity changed or went: it is no longer a candidate
                if(gone) near_.erase(std::remove_if(near_.begin(),near_.end(),[&](const Near& n){return n.entity==gone;}),near_.end());});
        const auto scan_time=std::chrono::steady_clock::now()-scan_t0;
        const std::uint64_t query=query_peak(scan,0); // the slowest address-space query this service's reader made (ScanReader), 0 for a reader that does not time them
        const auto end=std::chrono::steady_clock::now();
        const auto us=[](std::chrono::steady_clock::duration d) {return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(d).count());};
        scan_us+=us(scan_time);body_us+=us(body_time);math_us+=us(math_time);
        const auto total=us(end-began);
        cost_us+=total;auto peak=cost_max_us.load();while(total>peak && !cost_max_us.compare_exchange_weak(peak,total)) {}
        if(total>100) {
            ++slow_services;
            const double cpu_used=cpu_began>0?cpu()-cpu_began:-1.; // the thread's own time: far under the wall time = the OS ran something else meanwhile
            if(cpu_used>=0 && cpu_used*2<static_cast<double>(total)) ++preempted;
            log_slow(now_ms,total,cpu_used,us(scan_time),us(body_time),us(math_time),write_peak,query,fulls,writes);
        }
    }
    // Render thread, once a frame after the hands are published (native_grab.hpp discover_contacts): one slice of the registry scan, with a
    // reader of its own. The entities near a palm go to the service through found_; slots that changed go to gone_.
    // Cost (user 2026-11-05: "physics should be cheap"): the scan is the expensive half of the contact service, and only a body that moves can
    // meet something it did not already have. Its anchors (a palm, or a weapon's breech) are compared with the last scan's: a moved body scans
    // every call, a still one every still_scan_every-th (a prop rolling into a still hand's reach waits a few frames, ~0.1 s).
    template<class Scan> void discover(Scan& scan,std::uintptr_t base) {
        if(inline_discovery || latched_.load(std::memory_order_relaxed) || !wanted()) return;
        std::array<Hand,2> hands{};snapshot(hands,seconds(),false);
        if(!hands[0].pushing() && !hands[1].pushing()) return;
        const auto anchor=[](const Hand& h) {return h.active?h.proxies[0].centre:h.weapon&&h.weapon_count?h.weapon_proxies[0].centre:Vec3{1e9,1e9,1e9};};
        const Vec3 a0=anchor(hands[0]),a1=anchor(hands[1]);
        const bool moved=!scan_anchors_ || !finite(a0) || !finite(a1) || length(a0-scan_anchor_[0])>still_scan_move || length(a1-scan_anchor_[1])>still_scan_move;
        scan_anchor_[0]=a0;scan_anchor_[1]=a1;scan_anchors_=true;
        if(!moved && ++still_scans_<still_scan_every) return;
        still_scans_=0;
        ScanTurn scan_turn(scanning_,true);
        if(!scan_turn.owned()) return;   // the latched service is scanning: it owns the slot tables
        const auto began=std::chrono::steady_clock::now();
        const auto game=rig::value<std::uintptr_t>(scan,base+0x39a5290);
        if(!game || !rig::typed(scan,base,*game,0x1c940a8)) return;
        const auto live=rig::value<std::uintptr_t>(scan,*game+0x60410);
        if(!live || !*live) return;
        if(slot_entity_.size()!=registry_size || game_!=*game || world_!=*live) { // a new level (or a reload): a new registry
            slot_entity_.assign(registry_size,0);slot_prop_.assign(registry_size,0);game_=*game;world_=*live;cursor_=1;cycle_=0;
            std::lock_guard<std::mutex> lock(found_mutex_);found_.clear();gone_.clear();
        }
        scan_registry(scan,base,*game,hands,began+std::chrono::microseconds(scan_limit_us),
            [&](std::uintptr_t entity) {
                std::lock_guard<std::mutex> lock(found_mutex_);
                if(found_.size()<2*near_capacity && std::find(found_.begin(),found_.end(),entity)==found_.end()) found_.push_back(entity);},
            [&](std::uintptr_t gone) {
                if(!gone) return;
                std::lock_guard<std::mutex> lock(found_mutex_);
                if(gone_.size()<4*near_capacity) gone_.push_back(gone);});
        const auto spent=static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-began).count());
        ++discoveries;discover_us+=spent;   // a discovery is a finished scan: one that returned early above does not disarm the service's latch fallback
  auto top=discover_max_us.load();while(spent>top && !discover_max_us.compare_exchange_weak(top,spent)) {}
    }
private:
    template<class T> static auto query_peak(T& reader,int)->decltype(static_cast<std::uint64_t>(reader.take_slowest())) {return static_cast<std::uint64_t>(reader.take_slowest());}
    template<class T> static std::uint64_t query_peak(T&,long) {return 0;}
    struct Hand {bool active{},fist{};HandProxies proxies{};Vec3 velocity{},lag{};std::uintptr_t held_by{};std::uint64_t serial{};
        bool weapon{};bool weapon_blade{};bool weapon_rigid{};HandProxies weapon_proxies{};unsigned weapon_count{};Vec3 weapon_velocity{};
        const float (*surface)[3]{};unsigned surface_n{};WorldTrackedPose surface_frame{};double surface_scale{1};bool surface_reversed{};double surface_stamp{};std::shared_ptr<const void> surface_owner{};   // v1648: a composed surface (weapon_parts.hpp) stays alive in this snapshot
        // The nearest representative point of this side's solid bodies to p: the palm, and a gun's breech and muzzle (a prop is a candidate
        // by the nearest part of what the hand holds, not by the palm alone: a pistol's barrel reaches .35 m past it).
        double distance(Vec3 p) const {
            double best=1e9;
            if(active) best=length(proxies[0].centre-p);
            if(weapon && weapon_count) {best=std::min(best,length(weapon_proxies[0].centre-p));best=std::min(best,length(weapon_proxies[weapon_count-1].centre-p));}
            return best;
        }
        bool pushing() const {return active || weapon;}
    };
    // 2026-12-05 (user, headset v1627: "hand and weapons don't push the bodies"; sim v1631 SLOT37 kneeling beside a corpse: 1291 of 1291 limb
    // services refused here): a body lying beside or under a kneeling/leaning player is inside the prop cylinder, so it was never pushed. A guard's
    // limb is kept out only while the player stands ON it (at foot level, under the head).
    static constexpr double guard_feet_drop=1.2,guard_feet_radius=.25;
    static bool near_player(const NativeGrabBounds& b,Vec3 eye,bool guard=false) { // the prop's box against the player's keep-out cylinder
        const double dx=std::max({b.minimum.x-eye.x,0.,eye.x-b.maximum.x}),dy=std::max({b.minimum.y-eye.y,0.,eye.y-b.maximum.y});
        if(guard) return std::hypot(dx,dy)<guard_feet_radius && b.maximum.z<eye.z-guard_feet_drop && b.maximum.z>eye.z-player_below;
        return std::hypot(dx,dy)<player_radius && b.maximum.z>eye.z-player_below && b.minimum.z<eye.z+player_above;
    }
    // The published hands as of now (an inactive or stale lane is inactive); count: the service tallies the cast entities it was given.
    void snapshot(std::array<Hand,2>& hands,double now,bool count,std::optional<Vec3>* player=nullptr) {
        std::lock_guard<std::mutex> l(mutex_);
        if(player && now-player_stamp_<=.25) *player=player_eye_;
        for(unsigned side=0;side<2;++side) {
            const auto& lane=lanes_[side];
            hands[side].serial=lane.serial;hands[side].active=lane.active && now-lane.stamp<=fresh_seconds;
            if(hands[side].active) {hands[side].proxies=lane.proxies;hands[side].velocity=lane.velocity;hands[side].lag=lane.lag;hands[side].held_by=lane.held_by;hands[side].fist=lane.fist;if(count && lane.held_by) ++cast_seen;}
            hands[side].weapon=lane.weapon && now-lane.weapon_stamp<=fresh_seconds;
            if(hands[side].weapon) {hands[side].weapon_proxies=lane.weapon_proxies;hands[side].weapon_count=lane.weapon_count;hands[side].weapon_velocity=lane.weapon_velocity;hands[side].weapon_blade=lane.weapon_blade;hands[side].weapon_rigid=lane.weapon_rigid;
                hands[side].surface=lane.surface;hands[side].surface_n=lane.surface_n;hands[side].surface_frame=lane.surface_frame;hands[side].surface_scale=lane.surface_scale;hands[side].surface_reversed=lane.surface_reversed;hands[side].surface_owner=lane.surface_owner;hands[side].surface_stamp=lane.weapon_stamp;}
        }
    }
    // Slices of the registry: entities near a palm are add()ed (the caller dedups and caps), slots whose entity changed are retire()d. One slice a call
    // (the whole registry in ~16 calls, ~32 at rest); four while a hand is fast (>1 m/s), so a prop in the path of a swat is known before the hand arrives.
    template<class Scan,class Add,class Retire> void scan_registry(Scan& scan,std::uintptr_t base,std::uintptr_t game,const std::array<Hand,2>& hands,
            std::chrono::steady_clock::time_point deadline,Add&& add,Retire&& retire) {
        const auto palm_distance=[&](Vec3 p) { // to the nearest part of the solid bodies (a palm, a gun's breech or muzzle)
            double best=1e9;for(const auto& h:hands) best=std::min(best,h.distance(p));return best;};
        const auto faster=[&](double speed) {
            return (hands[0].active && length(hands[0].velocity)>speed) || (hands[0].weapon && length(hands[0].weapon_velocity)>speed) ||
                   (hands[1].active && length(hands[1].velocity)>speed) || (hands[1].weapon && length(hands[1].weapon_velocity)>speed);};
        const bool swinging=faster(1.);
        // A resting hand scans every other call (a prop moving into reach has ~0.5 m to cover): the first pass over a level and
        // any hand faster than 0.4 m/s scan every call.
        const bool scanning=cycle_==0 || faster(.4) || (++scan_tick_&1);
        unsigned budget=scan_budget; // reads left this call: a class read is 1, a position read 1
        for(unsigned pass=0;pass<(scanning?(swinging?4u:1u):0u) && budget>=2;++pass) {
            std::array<std::uintptr_t,slice_size> slice;
            const unsigned count=std::min<unsigned>(slice_size,registry_size-cursor_);
            unsigned done=count; // registry entries finished; fewer when the budget ends the slice
            if(scan(game+0x3130b0+static_cast<std::uintptr_t>(cursor_)*8,slice.data(),count*sizeof(std::uintptr_t))) {
                for(done=0;done<count && budget>=2;++done) {
                    if((done&3)==3 && std::chrono::steady_clock::now()>deadline) {budget=0;break;} // over its time: the rest next call
                    const unsigned slot=cursor_+done;const auto entity=slice[done];
                    if(!rig::pointer(entity)) {retire(slot_entity_[slot]);slot_entity_[slot]=0;slot_prop_[slot]=0;continue;}
                    if(slot_entity_[slot]!=entity || ((cycle_+slot)%recheck_cycles)==0) {
                        if(slot_entity_[slot]!=entity) retire(slot_entity_[slot]);
                        --budget;const auto cls=prop_class(scan,base,entity);
                        if(cls==class_unread) { // a failed probe is not a class: keep what is known (a new address is probed again next pass)
                            if(slot_entity_[slot]!=entity) {slot_entity_[slot]=0;slot_prop_[slot]=0;continue;}
                        } else {
                            if(slot_entity_[slot]==entity && slot_prop_[slot]!=cls) retire(entity); // the address changed class in place: its candidate is classified anew
                            slot_entity_[slot]=entity;slot_prop_[slot]=cls;
                        }
                    }
                    if(!slot_prop_[slot]) continue;
                    --budget;
                    const auto pos=rig::value<std::array<float,3>>(scan,entity+0x300);
                    if(!pos || palm_distance({(*pos)[0],(*pos)[1],(*pos)[2]})>scan_reach+(slot_prop_[slot]==2?npc_extra_reach:0.)) continue;
                    add(entity);
                }
            }
            cursor_+=done;if(cursor_>=registry_size) {cursor_=1;++cycle_;}
        }
    }
    struct Near {
        std::uintptr_t entity{};double reach=.75;std::uint64_t ignore_until{},next_full{},engaged_until{},rechoose_after{};double engaged_at{}; // engaged_at: seconds, when this contact began
        std::uint8_t kind{};                   // 0 not classified yet, 1 prop, 2 guard (prop_class)
        bool in_reach{};                      // within reach at the last service: refreshed from its record, not its position
        std::optional<NativeRigidBody> body;  // the last full read; pose and bounds follow the record
        Vec3 velocity{};double mass{};std::uint16_t inverse_mass{};
        PropDrag drag;                        // the friction the engine takes off it between writes; blocked / stalled
    };
    // The light refresh of a cached body: the same lifetime facts native_rigid_body checks (registry slot, record handle fields and
    // motion type, component identity, no carry parent or lease), 8 reads. False: read it in full.
    template<class Read> static bool refresh_body(Read& read,std::uintptr_t game,Near& n) {
        auto& b=*n.body;
        const auto slot=rig::value<std::uintptr_t>(read,game+0x3130b0+static_cast<std::uintptr_t>(b.entity_id>>16)*8);
        const auto pool=rig::value<std::uintptr_t>(read,b.world+0x28),array=rig::value<std::uintptr_t>(read,b.world+0x120);
        if(!slot || *slot!=b.entity || !pool || !array || !rig::pointer(*pool) || !rig::pointer(*array) || *pool+static_cast<std::uintptr_t>(b.handle&0xffffff)*0xb0!=b.record) return false;
        std::array<unsigned char,0xb0> record;
        if(!read(b.record,record.data(),record.size())) return false;
        rig::Transform t;std::uint32_t motion,flags,first,second;
        std::memcpy(&t,record.data(),sizeof t);std::memcpy(&motion,record.data()+0x40,4);std::memcpy(&flags,record.data()+0x44,4);
        std::memcpy(&first,record.data()+0x70,4);std::memcpy(&second,record.data()+0x74,4);
        if((flags&7)!=2 || !motion || motion>=0x100000 || first!=b.handle || second!=b.handle || !rig::valid(t)) return false;
        const auto identity=rig::value<rig::Identity>(read,b.component+0x18);
        std::array<unsigned char,12> carry; // component +0xc8 native parent, +0xd2 temporary lease
        if(!identity || *identity!=b.identity || !read(b.component+0xc8,carry.data(),carry.size())) return false;
        std::uintptr_t parent;std::memcpy(&parent,carry.data(),8);
        if(parent || carry[10]) return false;
        const auto velocity=rig::value<std::array<float,3>>(read,*array+static_cast<std::uintptr_t>(motion)*0x80+0x40);
        if(!velocity) return false;
        const Vec3 v{(*velocity)[0],(*velocity)[1],(*velocity)[2]};
        if(!finite(v) || length(v)>100) return false;
        const auto& m=t.f;
        const WorldTrackedPose pose{{m[12],m[13],m[14]},{{{m[0],m[1],m[2]},{m[4],m[5],m[6]},{m[8],m[9],m[10]}}}};
        // The drawn bounds (native_rigid_body's checks): refused when stale or not a box, the full read decides what that means.
        const auto box=rig::value<std::array<float,8>>(read,b.model+0x1840);
        if(!box) return false;
        const NativeGrabBounds bounds{{(*box)[0],(*box)[1],(*box)[2]},{(*box)[4],(*box)[5],(*box)[6]}};
        if(!finite(bounds.minimum) || !finite(bounds.maximum) || bounds.minimum.x>bounds.maximum.x || bounds.minimum.y>bounds.maximum.y ||
           bounds.minimum.z>bounds.maximum.z || length(bounds.maximum-bounds.minimum)<=.001 || length(bounds.maximum-bounds.minimum)>3 ||
           length(bounds.closest(pose.position)-pose.position)>.5) return false;
        b.pose=pose;b.flags=flags;b.bounds=bounds;n.velocity=v;
        return true;
    }
    // One CSV row per push (the first 600), queued for the render thread: file I/O costs the physics thread 100+ us.
    // weapon: the row is the drawn gun's push (the last column), not a hand's.
    void log_row(std::uint64_t now_ms,unsigned side,const NativeRigidBody& body,std::uint16_t inverse_mass,double mass,const HandContact& r,double hand_speed,double before,const ContactInput& in,bool turn_only,bool weapon=false) {
        if(!log_on_.load(std::memory_order_relaxed) || logged_>=600) return;
        char row[340];
        const double lag=length(in.lag); // the size of the cast's shift
        const int len=std::snprintf(row,sizeof row,"%llu,%u,%u,%u,%04x,%g,%g,%g,%g,%g,%g,%g,%g,%g,%g,%g,%g,%g,%d,%d,%d\n",static_cast<unsigned long long>(now_ms),side,body.entity_id,body.handle,
            inverse_mass,mass,r.depth,hand_speed,before,length(r.velocity),r.normal.x,r.normal.y,r.normal.z,r.has_gap?r.gap:0.,r.has_gap?r.error:0.,in.trim,in.friction,lag,in.held?1:0,turn_only?1:0,weapon?1:0);
        if(len<=0) return;
        ++logged_;std::lock_guard<std::mutex> l(log_mutex_);pending_.append(row,static_cast<std::size_t>(std::min(len,static_cast<int>(sizeof row)-1)));
    }
    // One CSV row per slow service (the first 200), queued like the others.
    void log_slow(std::uint64_t now_ms,std::uint64_t total,double cpu_used,std::uint64_t scan,std::uint64_t body,std::uint64_t math,std::uint64_t write_peak,std::uint64_t query,unsigned fulls,unsigned writes) {
        if(!log_on_.load(std::memory_order_relaxed) || slow_logged_>=200) return;
        char row[200];
        const int len=std::snprintf(row,sizeof row,"%llu,%llu,%.0f,%llu,%llu,%llu,%llu,%llu,%u,%u,%u,%llu\n",static_cast<unsigned long long>(now_ms),static_cast<unsigned long long>(total),cpu_used,
            static_cast<unsigned long long>(scan),static_cast<unsigned long long>(body),static_cast<unsigned long long>(math),static_cast<unsigned long long>(write_peak),static_cast<unsigned long long>(query),fulls,writes,
            static_cast<unsigned>(near_.size()),static_cast<unsigned long long>(tested.load()));
        if(len<=0) return;
        ++slow_logged_;std::lock_guard<std::mutex> l(log_mutex_);slow_pending_.append(row,static_cast<std::size_t>(std::min(len,static_cast<int>(sizeof row)-1)));
    }
    void drain_log(double now) { // render thread
        if(now-log_drained_<.25) return;
        log_drained_=now;std::string rows,slow;
        {std::lock_guard<std::mutex> l(log_mutex_);if(pending_.empty() && slow_pending_.empty()) return;rows.swap(pending_);slow.swap(slow_pending_);}
        if(log_.is_open() && !rows.empty()) {log_<<rows;log_.flush();}
        if(slow_.is_open() && !slow.empty()) {slow_<<slow;slow_.flush();}
    }
    // class_unread: the vtable could not be read (a transient failure says nothing about the class).
    static constexpr std::uint8_t class_unread=0xff;
    // 1: one of the three entity classes native_rigid_body accepts (arkMovable among them); 2: a guard (arkNPC, pushable when dead or unconscious:
    // native_rigid_body.hpp pushable_ragdoll_body); 0: anything else can never be pushed.
    template<class Read> static std::uint8_t prop_class(Read& read,std::uintptr_t base,std::uintptr_t entity) {
        const auto vtable=rig::value<std::uintptr_t>(read,entity);
        if(!vtable) return class_unread;
        if(*vtable==base+0x1c886a8 || *vtable==base+0x1c87d58 || *vtable==base+0x1c5de18) return 1;
        return *vtable==base+0x1c5e108?2:0;
    }
    struct Lane {std::optional<rig::HandGeometry> geometry;HandMotion motion;HandProxies proxies{};Vec3 velocity{},lag{};std::uintptr_t held_by{};bool active{},fist{};std::uint64_t serial{};double stamp{};
        bool weapon{};bool weapon_blade{};bool weapon_rigid{};HandProxies weapon_proxies{};unsigned weapon_count{};HandMotion weapon_motion;Vec3 weapon_velocity{};double weapon_stamp{};
        const float (*surface)[3]{};unsigned surface_n{};WorldTrackedPose surface_frame{};double surface_scale{1};bool surface_reversed{};std::shared_ptr<const void> surface_owner{};};
    static double seconds() {return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();}
    struct ArmLane {bool active{};ForearmProxies proxies{};HandMotion motion;Vec3 velocity{};double stamp{};};   // a side's forearm (publish), under mutex_
    struct Arm {bool active{};ForearmProxies proxies{};Vec3 velocity{};};
    std::array<ArmLane,2> arms_{};
    void snapshot_arms(std::array<Arm,2>& arms,double now) {
        std::lock_guard<std::mutex> l(mutex_);
        for(unsigned side=0;side<2;++side) {const auto& a=arms_[side];arms[side].active=a.active && now-a.stamp<=fresh_seconds;if(arms[side].active) {arms[side].proxies=a.proxies;arms[side].velocity=a.velocity;}}
    }
    void refresh() {wanted_.store(lanes_[0].active || lanes_[1].active || lanes_[0].weapon || lanes_[1].weapon || arms_[0].active || arms_[1].active,std::memory_order_relaxed);} // under mutex_
    std::mutex mutex_;std::array<Lane,2> lanes_{};std::atomic<bool> wanted_{};
    std::vector<Near> near_;std::array<std::uint64_t,2> seen_{};unsigned cursor_{1},cycle_{},scan_tick_{};
    // discover()'s motion gate (under mutex_ implicitly: render thread only): the last scan's anchors, and how many still calls have passed.
    std::array<Vec3,2> scan_anchor_{};bool scan_anchors_{};unsigned still_scans_{};
    static constexpr double still_scan_move=.02;   // m between scans that counts as a moving body
    static constexpr unsigned still_scan_every=8;  // a still body scans every 8th call instead of every one
    std::vector<std::uintptr_t> slot_entity_;std::vector<std::uint8_t> slot_prop_;std::uintptr_t game_{},world_{}; // slot -> entity pointer and class (the scanner's)
    struct Meet {std::array<MetBody,8> bodies{};unsigned body_count{};std::array<std::uintptr_t,8> pushable{};unsigned count{};std::array<std::uintptr_t,ClampInput::loose_capacity> loose{};unsigned loose_count{};std::array<WeaponTouch,2> weapon_touch{};double stamp{};std::array<std::uintptr_t,2> entity{};std::array<Vec3,2> outward{};std::array<double,2> side_stamp{};};
    std::atomic<double> carry_until_{0.};
    Vec3 player_eye_{};double player_stamp_{-1e9}; // under mutex_
    static ClampMeet compose_meet_none(const HandClamp& clamp,unsigned side,const ClampOutput& out,const WorldTrackedPose& target) {
        MeetState none{};return compose_meet(none,MeetPublished{},clamp,side,out,target,0.);
    }
    std::array<MeetState,2> meet_state_{};std::array<double,2> meet_last_{}; // meet_clamp's per side (under meet_mutex_)
    std::mutex meet_mutex_;Meet meet_;std::array<bool,2> meet_latched_{}; // service -> meet(); latched: pinned, the cast holds the hand off the prop
    // Whoever scans the registry slot tables (slot_entity_, slot_prop_, cursor_, cycle_, scan_tick_) holds this; the other skips its scan.
    std::atomic<bool> scanning_{};
    class ScanTurn {
        std::atomic<bool>& flag_;bool owned_;
    public:
        ScanTurn(std::atomic<bool>& flag,bool wanted) : flag_(flag),owned_(wanted && !flag.exchange(true,std::memory_order_acquire)) {}
        ScanTurn(const ScanTurn&)=delete;ScanTurn& operator=(const ScanTurn&)=delete;
        ~ScanTurn() {if(owned_) flag_.store(false,std::memory_order_release);}
        bool owned() const noexcept {return owned_;}
    };
    std::atomic<bool> latched_{};std::mutex found_mutex_;std::vector<std::uintptr_t> found_,gone_;std::uintptr_t service_game_{},service_world_{}; // discover() -> service(); the service's level
    std::ofstream log_,slow_;std::atomic<bool> log_on_{};unsigned logged_{},slow_logged_{};std::mutex log_mutex_;std::string pending_,slow_pending_;double log_drained_{};
};
} // namespace d2vr
