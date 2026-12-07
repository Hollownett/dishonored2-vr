#pragma once
#include "tracked_pose.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
namespace d2vr {
// G6 (plan Task 14, the user's decision 2026-10-25): an awake guard or civilian held by the collar or an arm. Pure policy: the hand seats on the
// grasp bone (a keyframed body: its position is read, it is NEVER written), a hard pull ragdolls him (today's yank), a tether lets go.
// Bonelab §1.2: the held body hangs on the physical hand; here the hand hangs on him (he is animation-driven).
struct LivingBone {std::uintptr_t entity{};std::uint32_t entity_id{};int bone{};Vec3 position{};double radius{};};
// controller: the raw controller (C9); bone: the grasp bone's position this tick; hand_velocity: the controller's (m/s); grip: the squeeze;
// alive: he is still living (!(npc+0xd1 & 0x28)) and the bone read succeeded; epoch: the pose epoch.
// followed: the hold has a live pose (the limb follows the hand, `bone` is where the hook left the held point); posed: that answer is fresh this tick
// (not fresh = the limb is still where it was, but nothing can be measured from it: the topple meter freezes rather than reading the raw animated bone).
struct LivingTick {Vec3 controller{},bone{};Vec3 hand_velocity{};float grip{};double dt{};bool alive{};std::uint64_t epoch{};bool followed{},posed{true};};
// anchor: where the drawn hand seats (the bone's surface toward the controller); pull_step: a horizontal teleport step toward the controller
// (only with pull_enabled); release: the hold ends (the hand eases back to the controller); hard_pull: the hold ends and the yank runs on him.
struct LivingStep {Vec3 anchor{};std::optional<Vec3> pull_step;bool release{},hard_pull{},by_yank{};double stretch{};};
// v1660 (user, headset v1659: "I should have to apply really a lot of force to ragdoll an NPC; by default the NPC stays at one place"): ANCHORED GRAB. While held
// he is never moved, shoved or toppled by an ordinary pull: the limb follows the hand within its reach (live pose), beyond the reach the drawn hand stays on the
// limb (LivingStep::anchor). Ragdoll only on an enormous, deliberate force, same rule for every bone and NPC. All constants live here.
//  - sustained drag: the hand >= living_hard_m beyond the limb (reach) held >= living_hard_s (the timer drains at living_hard_decay x real time once it eases)
//  - extreme jerk: the stretch itself growing >= living_yank_mps (EMA over living_rate_tau_s) AND the stretch >= living_yank_min_m
// The tether (a safety net for a teleported hand) sits above the drag path so the drag topples before the hold lets go.
inline constexpr double living_tether_m=2.5,living_tether_s=1.,living_pull_gap_m=.06,living_pull_mps=.5;
inline constexpr double living_hard_m=.7,living_hard_s=1.5,living_hard_decay=2.,living_yank_mps=6.,living_yank_min_m=.4,living_rate_tau_s=.04,living_jump_m=.4;   // living_jump_m: a one-tick step this big is a snap turn / teleport, not a pull
inline constexpr bool living_start_shove=false;   // the shove_damage stagger at hold start (it also alerted him): off, a stagger moves him; the hold writes nothing to him
inline constexpr float living_release_grip=.35f;
class LivingHold {
    LivingBone grasp_;std::uint64_t epoch_{};bool pull_enabled_{};double beyond_s_{},hard_t_{},rate_{},prev_over_{};bool has_prev_{},ended_{};
public:
    LivingHold(LivingBone grasp,Vec3 controller,std::uint64_t epoch,bool pull_enabled):grasp_(grasp),epoch_(epoch),pull_enabled_(pull_enabled) {(void)controller;}
    const LivingBone& grasp() const noexcept {return grasp_;}
    bool ended() const noexcept {return ended_;}
    double balance() const noexcept {return hard_t_;}
    LivingStep tick(const LivingTick& t) {
        LivingStep out;out.anchor=grasp_.position;
        if(ended_) {out.release=true;return out;}
        // a dead or unreadable target, a new epoch or an open hand: let go, no step (nothing is ever written to him here)
        if(!t.alive || t.epoch!=epoch_ || !std::isfinite(t.grip) || t.grip<living_release_grip || !finite(t.controller) || !finite(t.bone) ||
           !finite(t.hand_velocity) || !std::isfinite(t.dt) || t.dt<0) {ended_=true;out.release=true;return out;}
        const bool blind=t.followed && !t.posed;   // no live answer this tick: keep the last limb point, measure nothing
        if(!blind) grasp_.position=t.bone;
        const Vec3 gap=t.controller-grasp_.position;const double distance=length(gap);
        const Vec3 away=distance>1e-9?gap*(1/distance):Vec3{};
        out.anchor=distance>grasp_.radius && grasp_.radius>0?grasp_.position+away*grasp_.radius:t.controller;   // on his surface, toward the hand
        if(!blind) {
            const double over=std::max(0.,distance-grasp_.radius);out.stretch=over;   // how far the hand is from the limb
            if(has_prev_ && t.dt>0 && t.dt<=.05) {
                if(std::abs(over-prev_over_)<=living_jump_m) rate_+=((over-prev_over_)/t.dt-rate_)*std::min(1.,t.dt/living_rate_tau_s);
                else rate_=0;
            }
            prev_over_=over;has_prev_=true;
            if(over>=living_yank_min_m && rate_>=living_yank_mps) {ended_=true;out.hard_pull=out.release=out.by_yank=true;return out;}
            if(over>=living_hard_m) hard_t_+=t.dt;else hard_t_=std::max(0.,hard_t_-living_hard_decay*t.dt);
            if(hard_t_>=living_hard_s) {ended_=true;out.hard_pull=out.release=true;return out;}
        }
        // the tether: the controller more than .9 m from the grasp point for .3 s (a safety net)
        if(distance>living_tether_m) beyond_s_+=t.dt;else beyond_s_=0;
        if(beyond_s_>=living_tether_s) {ended_=true;out.release=true;return out;}
        // the pull (only when Task 13's verdict allows it): horizontal, at most 5 cm per 100 ms, never closer than the 6 cm gap
        if(pull_enabled_) {
            const Vec3 flat{gap.x,gap.y,0};const double h=length(flat);
            if(h>living_pull_gap_m) {
                const double step=std::min(h-living_pull_gap_m,living_pull_mps*t.dt);
                if(step>0) out.pull_step=flat*(step/h);
            }
        }
        return out;
    }
};
} // namespace d2vr
