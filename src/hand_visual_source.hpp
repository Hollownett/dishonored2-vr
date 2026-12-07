#pragma once
// Bonelab feel B15 (research Phase 3): which pose the VISIBLE hand is drawn at. Three candidates per side: the controller (palm pose, before
// the clamp), the clamp output (phase 1: the controller kept out of walls) and the hand body (the physics sphere pulled toward the controller).
// Intent never comes through here: aim, gestures and grabs read the raw controller poses (C9); this only picks the drawn pose.
//
// The body lags the controller (about 0.11 m at 2 m/s, 0.65 m at 6 m/s), so "the body wins whenever it is sane" would make the visible hand
// trail in free air. The body is therefore drawn only while it is in contact (the drive's shortfall signal or the clamp's own contact) or
// when it already sits within 0.02 m of the clamp pose; otherwise the clamp output is drawn, i.e. exactly the phase-1 pose. Every source
// change blends over 0.15 s (a body that disappears while drawn too). Walking and sprinting use the same source policy.
// While a grasp anchor is active the body is drawn only in contact. The
// body is distrusted (the clamp wins) when it is farther than 0.35 m from the controller for 0.25 s, when it lies behind a surface the clamp
// holds, or when its pose stopped updating for more than two displayed frames.
// Pure: no engine access, one render-thread caller. Counters are atomics for the status thread.
#include "hand_clamp.hpp"
#include "hand_compound.hpp"
#include "drawn_anchor.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <optional>
#include <sstream>
#include <string>

namespace d2vr {
enum class VisualSource {controller,clamp,body,anchor};
struct VisualInput {
    double now{};                         // seconds, monotonic
    bool body_ready{};
    std::optional<WorldTrackedPose> body; // the body's published pose (a sphere: only the position is used; the orientation is the clamp's)
    std::uint64_t body_seq{};             // the pose's publication serial: unchanged for more than two frame intervals (floor 25 ms) is stale
    WorldTrackedPose clamp{};             // the phase-1 drawn pose
    WorldTrackedPose controller{};        // the palm pose before the clamp (what a yielding hand draws)
    bool clamp_contact{};
    bool body_contact{};                  // the drive's contact signal: achieved < 75% of an uncapped command for two ticks
    bool world_hit_near{};                // a fresh world hit (a plane the clamp holds) within 0.08 m of the body: confirms body_contact
    bool yield{};
    bool body_behind_surface{};           // the clamp's tunnelling guard: the body is behind a plane the clamp holds
    double player_speed{};                // Fix C: the player's horizontal speed (m/s); 0 with build/no-moving-controller-visual
    std::optional<Vec3> anchor;           // the plan A DrawnAnchor's drawn position while its weight is above zero (already eased by its own 0.25 s)
    Vec3 player_velocity{};               // 2026-12-05: the player's velocity (m/s): the interpolated body is one physics tick behind, carried that far with the player
};
// body_weight (B16): how much of the drawn hand is the body, 0..1, ramped linearly over blend_seconds with the source (1 while the body is the
// settled source, 0 in free air or with no body): held things follow the drawn hand, so they follow the body only as far as it is drawn.
struct VisualOutput {WorldTrackedPose drawn{};VisualSource source{VisualSource::clamp};bool snapped{};double gap_m{};bool changed{};bool blending{};double body_weight{};};

// True when the body centre is behind any held plane by more than `margin` (the planes' normals point toward free space).
inline bool behind_held_planes(Vec3 body,const ClampHit* planes,std::size_t count,double margin=.02) {
    if(!finite(body)) return false;
    for(std::size_t i=0;i<count;++i) if(finite(planes[i].point) && finite(planes[i].normal) && dot(body-planes[i].point,planes[i].normal)<-margin) return true;
    return false;
}
// True when any held plane (a world hit the clamp made or re-hit lately) lies within `reach` of the body centre, on either side.
inline bool world_hit_near_body(Vec3 body,const ClampHit* planes,std::size_t count,double reach=.08) {
    if(!finite(body)) return false;
    for(std::size_t i=0;i<count;++i) if(finite(planes[i].point) && finite(planes[i].normal) && std::fabs(dot(body-planes[i].point,planes[i].normal))<=reach) return true;
    return false;
}

class HandVisualSource {
public:
    static constexpr double blend_seconds=.15,snap_gap=.35,snap_seconds=.25,regain_gap=.30;
    inline static bool agreement_draws_clamp=true; // v1195: build/legacy-body-agreement draws the body itself on agreement
    // 2026-12-05 (user, headset v1639: "the hand jumps from point to point when I stroke a corner"; tests/hand_smooth_lab.cpp (B)): the body's pose
    // changes at the game's physics tick (~46 Hz, status dt_s .0216) while the hand is drawn at 90 Hz, so a body drawn as published stood still for
    // one frame and moved two the next. It is now drawn interpolated: each new pose is reached over the measured tick interval from where the hand
    // was drawn (continuous, one tick behind), carried with the player's own motion for that tick. build/legacy-body-tick-draw: as published.
    inline static bool legacy_physics_rate=false;
    static constexpr double agree_gap=.02,agree_leave=.03;          // within this of the clamp pose the body is drawn without contact
    static constexpr double contact_gap=.10,contact_leave=.12;      // contact elects the body only while it is this close to the clamp pose (hysteresis)
    static constexpr double moving_speed=1.0,moving_leave=.6;      // Fix C: moving from 1.0 m/s, until it falls under 0.6 (hysteresis); free air then draws the clamp output
    static constexpr double stale_floor_s=.025;                     // a pose unchanged for more than max(this, 2 measured pose intervals) is stale
    // X-4, the single precedence: yield = controller; else the hand body (when elected) > the grasp anchor > the clamp output.
    static VisualSource pick(bool yield,bool body_elected,bool anchor_active) {
        if(yield) return VisualSource::controller;
        if(body_elected) return VisualSource::body;
        return anchor_active?VisualSource::anchor:VisualSource::clamp;
    }
    VisualOutput update(unsigned side,const VisualInput& in) {
        VisualOutput out;out.drawn=in.clamp;
        if(side>=2) return out;
        State& s=state_[side];
        if(!std::isfinite(in.now) || !clamp_detail::finite_pose(in.clamp)) {s=State{};return out;}
        double dt=s.has_time?in.now-s.time:0;
        if(!(dt>=0) || dt>.5) dt=0;   // a clock that went backwards or a long hitch starts the timers over rather than counting as dwell
        s.time=in.now;s.has_time=true;
        const bool present=in.body_ready && in.body && finite(in.body->position);
        const bool anchor_active=in.anchor && finite(*in.anchor);
        bool latched=false,stale=false;
        if(present) {
            if(!s.has_seq || in.body_seq!=s.seq) {
                if(s.has_seq) {const double delta=std::min(in.now-s.seq_time,.1);s.interval=s.interval>0?.7*s.interval+.3*delta:delta;}
                s.seq=in.body_seq;s.has_seq=true;s.seq_time=in.now;
                const double dur=s.interval>0?std::clamp(s.interval,.004,.05):0.;
                const Vec3 carry=in.player_velocity*dur;
                s.ifrom=(s.ihave?smooth_body(s,in):in.body->position)-carry;s.ito=in.body->position;s.ifrom_time=in.now;s.idur=dur;s.ihave=true;
            }
            stale=in.now-s.seq_time>std::max(stale_floor_s,2*s.interval)+1e-4;
            const double lead_gap=length(in.body->position-in.controller.position);
            if(std::isfinite(lead_gap) && lead_gap>snap_gap) s.far_s+=dt;else s.far_s=0;
            if(!s.distrusted && s.far_s>=snap_seconds-1e-9) {s.distrusted=true;latched=true;}
            else if(s.distrusted && std::isfinite(lead_gap) && lead_gap<=regain_gap) {s.distrusted=false;s.far_s=0;}
        } else {s.has_seq=false;s.interval=0;s.far_s=0;s.distrusted=false;s.ihave=false;}
        const Vec3 body_drawn=present?(legacy_physics_rate || !s.ihave?in.body->position:smooth_body(s,in)):Vec3{};
        const bool sane=present && !stale && !s.distrusted && !in.body_behind_surface;
        const double gap=present?length(body_drawn-in.clamp.position):0;   // the body as it would be DRAWN: the bands below bound the drawn hand
        out.gap_m=std::isfinite(gap)?gap:0;
        const bool was_body=s.has_source && s.source==VisualSource::body;
        const bool contact=(in.body_contact && in.world_hit_near) || in.clamp_contact;
        // contact never elects a body farther than 10 cm (leaves at 12 cm) from the clamp pose: a lagging body must not drag the hand back.
        // Final review P2-2 (X-4 amended): while a grasp anchor is active (a motor or corpse hold, Task 12's seated grip) the body outranks it only
        // on contact; the 0.02 m agreement rule is for bare hands (it would draw the controller and let the limb hang off the hand in free air).
        // Fix C: while the player moves, the body is drawn only in contact. Its small gap to the clamp pose in free air is the lag of a body that
        // follows the controller (about 0.11 m at 2 m/s): agreement there is a coincidence that ends the moment the hand speeds up, and each flip is a blend.
        const double speed=std::isfinite(in.player_speed)?in.player_speed:0;
        s.moving=s.moving?speed>=moving_leave:speed>=moving_speed;
        const bool agrees=!anchor_active && !s.moving && out.gap_m<=(was_body?agree_leave:agree_gap);
        const bool by_contact=contact && out.gap_m<=(was_body?contact_leave:contact_gap);
        const bool elected=sane && (by_contact || agrees);
        out.snapped=latched || (present && in.body_behind_surface);
        const VisualSource want=pick(present && in.yield,elected,anchor_active);
        WorldTrackedPose target=in.clamp;
        if(want==VisualSource::controller) target=clamp_detail::finite_pose(in.controller)?in.controller:in.clamp;
        // v1195 (sim-pose-hold truth dumps: the drawn hand moved 5-21 mm on the frame after a head step at this stage): a body elected only by
        // agreement (free air, within 2-3 cm) is drawn at the clamp pose. The physics body is a tick behind every move of the tracking -> world
        // mapping (the head moving the body), so drawing it in free air drew last frame's hand; in contact it is drawn as before (the point).
        // The source stays `body` (blends, the B16 coupling weight and the counters are unchanged); settled, the two agree within the gap.
        else if(want==VisualSource::body) target.position=by_contact || !agreement_draws_clamp?body_drawn:in.clamp.position;   // the orientation stays the clamp's (a sphere has none)
        else if(want==VisualSource::anchor) target.position=*in.anchor;
        // Final review P3-3: a body that was the source and disappears (a menu press, a fault latch, a destroy, a snap) is blended away from
        // where the hand was drawn, like any source change, and that blend runs to its end; otherwise no body in play is phase 1 exactly.
        const bool body_left=!present && s.has_source && s.source==VisualSource::body;
        const bool leaving=!present && s.has_source && want==s.source && s.elapsed<blend_seconds-1e-9;
        if(!s.has_source || (!present && !body_left && !leaving)) {   // no body in play: phase 1 exactly (the clamp, or the anchor override), nothing to blend
            s.has_source=true;s.source=want;s.elapsed=blend_seconds;s.offset={};
        } else if(want!=s.source) {   // the hand is carried along by the offset it had at the change, which decays over the blend
            // measured against where the new source was LAST frame, so the offset is the gap between the sources and never a frame of travel
            const auto idx=static_cast<std::size_t>(want);
            s.offset=s.last.position-(s.have[idx]?s.cand[idx]:target.position);s.source=want;s.elapsed=0;out.changed=true;
        } else s.elapsed+=dt;
        double w=s.elapsed>=blend_seconds-1e-9?1.:s.elapsed/blend_seconds;
        out.drawn=target;
        if(w<1) {out.drawn.position=target.position+s.offset*(1-w);out.blending=true;}
        out.source=want;s.last=out.drawn;
        if(!present) s.body_w=0;   // no body in play: phase 1 exactly
        else {const double goal=want==VisualSource::body?1.:0.,step=dt/blend_seconds;s.body_w=s.body_w<goal?std::min(goal,s.body_w+step):std::max(goal,s.body_w-step);}
        out.body_weight=s.body_w;
        s.cand[static_cast<std::size_t>(VisualSource::clamp)]=in.clamp.position;s.have[static_cast<std::size_t>(VisualSource::clamp)]=true;
        s.cand[static_cast<std::size_t>(VisualSource::controller)]=target_of_controller(in);s.have[static_cast<std::size_t>(VisualSource::controller)]=true;
        s.have[static_cast<std::size_t>(VisualSource::body)]=present;if(present) s.cand[static_cast<std::size_t>(VisualSource::body)]=body_drawn;
        s.have[static_cast<std::size_t>(VisualSource::anchor)]=anchor_active;if(anchor_active) s.cand[static_cast<std::size_t>(VisualSource::anchor)]=*in.anchor;
        return out;
    }
    void reset(unsigned side) {if(side<2) state_[side]=State{};}
private:
    static Vec3 target_of_controller(const VisualInput& in) {return clamp_detail::finite_pose(in.controller)?in.controller.position:in.clamp.position;}
    struct State {bool has_time{},has_source{},has_seq{},distrusted{},moving{};double time{},far_s{},elapsed{},seq_time{},interval{};VisualSource source{VisualSource::clamp};
                  Vec3 offset{};WorldTrackedPose last{};std::array<Vec3,4> cand{};std::array<bool,4> have{};std::uint64_t seq{};double body_w{};
                  Vec3 ifrom{},ito{};double ifrom_time{},idur{};bool ihave{};};   // the body's render-rate path: from -> to over idur seconds
    // The body where it is drawn this frame: on the path from the last drawn place to the newest pose, plus one tick of the player's motion.
    static Vec3 smooth_body(const State& s,const VisualInput& in) {
        const double w=s.idur>0?std::clamp((in.now-s.ifrom_time)/s.idur,0.,1.):1.;
        const Vec3 p=s.ifrom+(s.ito-s.ifrom)*w+in.player_velocity*s.idur;
        return finite(p)?p:in.body->position;
    }
    std::array<State,2> state_{};
};

// The knob-off (and no-body-in-play) path of the same precedence: the visual output is the clamp pose and the anchor, when it has weight, is
// applied here exactly as plan A did. When the source already chose (body, controller, anchor) the drawn pose is final.
struct DrawnGrip {WorldTrackedPose pose{};const char* owner{"clamp"};bool anchored{};};
inline DrawnGrip resolve_drawn_grip(const VisualOutput& visual,const DrawnAnchor::Result& anchor) {
    DrawnGrip g;g.pose=visual.drawn;
    if(visual.source!=VisualSource::clamp) {g.owner=visual.source==VisualSource::body?"body":visual.source==VisualSource::anchor?"anchor":"controller";g.anchored=visual.source==VisualSource::anchor;return g;}
    if(anchor.weight>0) {g.pose.position=anchor.position;g.owner="anchor";g.anchored=true;}
    return g;
}

// ---- Phase 2 (Bonelab feel): the drawn hand IS the compound hand body (hand_compound.hpp, build/hand-body-compound, default with build/hand-body).
// The body is read back once per game tick (~46 Hz) and drawn at 90 Hz: each new sample (B_k, read at t_k) is paired with the palm target the
// render thread had at t_k (T_k, from a short history), and both are interpolated over the measured tick interval from where they were drawn. The
// drawn pose is the interpolated body carried forward by the controller's own motion since that sample (the lead L = T_now - T):
//     drawn = B + L - c n min(0, L.n),   orientation = slerp(I, T_now T^-1, 1 - c_rot) B.
// In free air the body sits on its target (the drive feeds the target's velocity and spin forward): the hand is the controller plus the body's small
// residual, with no tick of delay. Blocked (the residual e = B - T past a speed-scaled free gap, n = e/|e| pointing out of the obstacle) the lead's part
// that goes INTO the obstacle is dropped by c (0..1), so the hand stops at the surface while it still slides along it at render rate; a turn blocked
// past 0.1 rad likewise drops the rotation lead. c moves at most 30/s (3 frames), so a contact never pops.
// Separation (Bonelab's hand that cannot follow): the body farther than 0.30 m from the controller, or beyond arm reach, for 0.15 s: the hand is drawn at
// the controller (a 0.2 s glide) and `separated` asks the dispatcher for the least-colliding allowed word and the stiffer glide drive; it ends when the
// body is back within 3 cm and clear of the other hand. Every source change (body, controller, the old layers' pose) blends position and orientation over
// 0.15 s (0.2 s into a separation); an epoch change (a teleport, a load, a re-centre) resets without a blend. Pure: no engine access, render thread.
enum class CompoundFallback:unsigned {none,knob,no_body,stale,yield};
struct CompoundDrawInput {
    double now{};std::uint64_t epoch{};
    WorldTrackedPose target{};          // the palm target now (the drive's target)
    WorldTrackedPose fallback{};        // what the old layers draw this frame (the B15 selector, the clamp, the anchor)
    bool body_ok{};WorldTrackedPose body{};std::uint64_t body_seq{};double body_time{};   // a ready compound with its own orientation; read-back second
    std::optional<Vec3> body_velocity;   // v1645: the engine's own origin velocity at that read-back (else differenced from the samples)
    bool yield{};bool knob_off{};       // the old layers own the hand: an authored arm, a cutscene, a carry, a corpse hold; or build/compound-legacy-draw
    bool beyond_reach{};                // the body is farther than arm reach from the shoulder
    std::optional<Vec3> other_body;     // the other hand's body origin (collision returns only once the two are apart)
    bool lead=true;                     // build/no-compound-lead: no lead (the body as interpolated, one tick behind)
    bool body_always=false;             // build/compound-body-always: the body + lead even in free air (v1646)
};
struct CompoundDrawOutput {WorldTrackedPose drawn{};bool live{},separated{},separation_began{},blending{},left_live{};CompoundFallback why{CompoundFallback::no_body};
    double body_gap{},step_beyond{},lead{},read_lag{};};   // read_lag: v1645, the measured read-back age (s)
class CompoundHandDraw {
public:
    static constexpr double blend_s=.15,glide_s=.2,separate_gap=.30,separate_s=.15,rejoin_gap=.03,rejoin_clear=.12,enter_gap=.10,block_rate=30,stale_floor_s=.025;
    using Q=hand_compound::Quat;
    CompoundDrawOutput update(unsigned side,const CompoundDrawInput& in) {
        CompoundDrawOutput out;out.drawn=in.fallback;
        if(side>=2) return out;
        State& s=state_[side];
        if(!std::isfinite(in.now) || !hand_servo_detail::finite_pose(in.target) || !hand_servo_detail::finite_pose(in.fallback)) {s=State{};out.why=CompoundFallback::no_body;return out;}
        if(!s.has_epoch || s.epoch!=in.epoch) {s=State{};s.has_epoch=true;s.epoch=in.epoch;}
        double dt=s.has_time?in.now-s.time:0;if(!(dt>=0) || dt>.25) dt=0;
        s.time=in.now;s.has_time=true;
        const Q tq=hand_compound::quat_from_basis(in.target.basis);
        remember(s,in.now,in.target.position,tq);
        bool stale=true;
        if(in.body_ok && hand_servo_detail::finite_pose(in.body)) {
            if(!s.has_b || in.body_seq!=s.seq) {
                if(s.has_b) {const double d=std::min(in.now-s.seq_time,.1);s.interval=s.interval>0?.7*s.interval+.3*d:d;}
                // v1645 (user, headset v1645: "hands lag behind when turning or moving"; lab (1b): a read-back one physics tick older than its
                // stamp drew the hand 254 mm behind at 3 m/s, the headset's drawn_body_gap_max 255 mm): the body's real time is measured. A
                // moving sample is matched to the target history (-30..+80 ms); a free-air match (within a few mm) moves the estimate.
                const double bt=std::isfinite(in.body_time)?in.body_time:in.now;
                const double bdt=bt-s.lag_prev_t;const bool vb_ok=in.body_velocity.has_value() || (s.lag_have_prev && bdt>.004 && bdt<.1);
                const Vec3 vb=in.body_velocity?*in.body_velocity:vb_ok?(in.body.position-s.lag_prev_p)*(1/bdt):Vec3{};
                s.lag_prev_p=in.body.position;s.lag_prev_t=bt;s.lag_have_prev=true;
                {Vec3 a_p=in.target.position,b_p=in.target.position;Q a_q=tq,b_q=tq;at(s,bt-.03,a_p,a_q);at(s,bt,b_p,b_q);
                 const double sp=length(b_p-a_p)/.03;
                 // only a body moving as its target does (no start, stop or contact transient: those would teach a false age)
                 const Vec3 vt=(b_p-a_p)*(1/.03);
                 Vec3 c_p=a_p;Q c_q=a_q;at(s,bt-.06,c_p,c_q);const double acc=length((b_p-a_p)-(a_p-c_p))/(.03*.03);   // steady motion: walking, turning
                 if(sp>.4 && acc<4 && !s.separated && s.hist_n>=8 && vb_ok && length(vb-vt)<.15+.1*sp) {
                     double best=1e9,best_d=s.lag;
                     for(double d=-.03;d<=.0801;d+=.002) {Vec3 p=in.target.position;Q q=tq;at(s,bt-d,p,q);const double r=length(in.body.position-p);if(r<best) {best=r;best_d=d;}}
                     if(best<.006+.004*std::min(sp,10.)) {s.lag+=std::clamp(.3*(best_d-s.lag),-.004,.004);++s.lag_updates;}
                 }}
                Vec3 tk_p=in.target.position;Q tk_q=tq;at(s,bt-s.lag,tk_p,tk_q);
                const Q bk_q=hand_compound::quat_from_basis(in.body.basis);
                if(s.has_b) {Vec3 bp,tp;Q bq,tq2;path(s,in.now,bp,bq,tp,tq2);s.bf_p=bp;s.bf_q=bq;s.tf_p=tp;s.tf_q=tq2;}
                else {s.bf_p=in.body.position;s.bf_q=bk_q;s.tf_p=tk_p;s.tf_q=tk_q;}
                s.bt_p=in.body.position;s.bt_q=bk_q;s.tt_p=tk_p;s.tt_q=tk_q;s.ifrom=in.now;s.idur=s.has_b && s.interval>0?std::clamp(s.interval,.004,.05):0.;
                // the free gap grows with the target's speed (the residual of a moving body is a few mm per m/s); past it by 3 cm: blocked
                Vec3 back_p=tk_p;Q back_q=tk_q;at(s,bt-s.lag-.03,back_p,back_q);
                const double speed=length(tk_p-back_p)/.03,free=.002+.002*std::min(speed,10.);   // v1646: tighter (off_path already forgives a late body)   // twice the lab's free-air residual (4.2 mm at 1.6 m/s)
                const Vec3 e=in.body.position-tk_p;const double el=length(e);
                // v1645: blocked only if the body is off the target's recent path at ANY age (-30..+80 ms): a late body is not a blocked one (before
                // the age estimate settles, a 3 m/s walk read one tick old looked 6 cm "into" an obstacle and the hand was drawn 0.25 m behind)
                // ... and moving as the target did then (a body stopped on a surface sits where the target passed earlier too, but stands still)
                double off_path=el;
                if(vb_ok) for(double d=-.03;d<=.0801 && off_path>free;d+=.002) {
                    Vec3 p=in.target.position,p0=p;Q q=tq,q0=tq;at(s,bt-d,p,q);at(s,bt-d-.03,p0,q0);const Vec3 vd=(p-p0)*(1/.03);
                    if(length(vb-vd)<.15+.1*length(vd)) off_path=std::min(off_path,length(in.body.position-p));}
                // v1646: settled = the body moves as its target did then (a separated hand rejoins only settled: a body still gliding home was
                // drawn as 'blocked' right after the rejoin)
                Vec3 tkb_p=tk_p;Q tkb_q=tk_q;at(s,bt-s.lag-.03,tkb_p,tkb_q);const Vec3 vtk=(tk_p-tkb_p)*(1/.03);
                s.settled=vb_ok && length(vb-vtk)<.15+.1*length(vtk);
                s.n=el>1e-6?e*(1/el):Vec3{};s.c_goal=std::clamp((off_path-free)/.003,0.,1.);
                s.cr_goal=std::clamp((hand_compound::angle_of(hand_compound::mul(bk_q,hand_compound::conj(tk_q)))-.1)/.1,0.,1.);
                s.has_b=true;s.seq=in.body_seq;s.seq_time=in.now;
            }
            stale=in.now-s.seq_time>std::max(stale_floor_s,2*s.interval)+1e-4;
        } else {s.has_b=false;s.interval=0;}
        const bool live=s.has_b && !stale && !in.yield && !in.knob_off;
        out.why=in.knob_off?CompoundFallback::knob:!s.has_b?CompoundFallback::no_body:stale?CompoundFallback::stale:in.yield?CompoundFallback::yield:CompoundFallback::none;
        Vec3 want_p=in.fallback.position;Q want_q=hand_compound::quat_from_basis(in.fallback.basis);unsigned source=0;
        if(live) {
            Vec3 bp,tp;Q bq,tq2;path(s,in.now,bp,bq,tp,tq2);
            // v1646: into a block twice as fast as out (the free hand is drawn at the controller now: entering late is a visible dip into the surface)
            const auto toward=[&](double v,double goal) {return v<goal?std::min(goal,v+2*block_rate*dt):std::max(goal,v-block_rate*dt);};
            if(!s.has_c) {s.c=s.c_goal;s.cr=s.cr_goal;s.has_c=true;} else {s.c=toward(s.c,s.c_goal);s.cr=toward(s.cr,s.cr_goal);}
            Vec3 lead=in.lead?in.target.position-tp:Vec3{};
            const double along=dot(lead,s.n);if(along<0) lead=lead-s.n*(along*s.c);
            const Vec3 p=bp+lead;
            const Q q=hand_compound::mul(hand_compound::slerp(Q{},hand_compound::mul(tq,hand_compound::conj(tq2)),in.lead?1-s.cr:0.),bq);
            // separation, judged on the newest sample against the controller now
            // v1645: against the target at the body's own (measured) time: a body that is only late is not far (it kept walking hands separated,
            // drawn at the controller without collision, user: "I can push sword and gun through my hand")
            const double gap=length(s.bt_p-s.tt_p);
            const bool too_far=gap>separate_gap || in.beyond_reach;
            s.far_s=too_far?s.far_s+dt:0;
            // a body found far from the controller when it becomes the source (after a yield it held where the arm was handed over) is never
            // glided TO: the hand stays drawn at the controller until the body is back (the dispatcher drives it home with the glide drive)
            if(!s.separated && s.source==0 && gap>enter_gap) {s.separated=true;out.separation_began=true;}
            else if(!s.separated && s.far_s>=separate_s-1e-9) {s.separated=true;out.separation_began=true;}
            // back: the newest sample AND the one before it within 3 cm (a body still sweeping home is not drawn from where it was a tick ago)
            else if(s.separated && s.settled && gap<rejoin_gap && length(s.bf_p-s.tf_p)<rejoin_gap && (!in.other_body || length(*in.other_body-s.bt_p)>rejoin_clear)) s.separated=false;
            // v1646 (user, headset v1646: "hands still lag behind when I'm turning or moving"; "the previous solution had much better aligned hands"):
            // a free hand is the old layers' pose (fallback: the tracked hand v1643 drew), the body only as far as it is blocked (c, cr: off the
            // target's path and not moving with it). Free air has no physics delay at all; a hand stopped by a surface, the other hand or a weapon is
            // the body. build/compound-body-always: v1646's body + lead everywhere.
            const Q fq=hand_compound::quat_from_basis(in.fallback.basis);
            if(s.separated) {want_p=in.fallback.position;want_q=fq;source=2;}
            else if(in.body_always) {want_p=p;want_q=q;source=1;}
            else {const double w=std::max(s.c,s.cr);want_p=in.fallback.position+(p-in.fallback.position)*w;want_q=hand_compound::slerp(fq,q,w);source=1;}
            out.lead=1-s.c;
        } else {s.separated=false;s.far_s=0;s.has_c=false;}
        out.live=source==1;out.separated=source==2;out.left_live=s.has_last && s.source!=0 && source==0;
        if(!s.has_last) {s.source=source;s.elapsed=1e9;}
        else if(source!=s.source) {   // carried by the offset the hand had at the change, decaying over the blend
            s.off_p=s.last_p-want_p;s.off_q=hand_compound::mul(s.last_q,hand_compound::conj(want_q));s.elapsed=0;s.dur=source==2?glide_s:blend_s;s.source=source;
        } else s.elapsed+=dt;
        Vec3 dp=want_p;Q dq=want_q;
        if(s.elapsed<s.dur) {
            const double u=std::clamp(s.elapsed/s.dur,0.,1.),k=1-u*u*(3-2*u);   // smoothstep: no velocity step at either end
            dp=want_p+s.off_p*k;dq=hand_compound::mul(hand_compound::slerp(Q{},s.off_q,k),want_q);out.blending=true;
        }
        out.drawn.position=dp;out.drawn.basis=hand_compound::basis_of(dq);
        if(s.has_last) out.step_beyond=std::max(0.,length(dp-s.last_p)-length(in.target.position-s.last_t));
        if(s.has_b) out.body_gap=length(dp-s.bt_p);
        s.last_p=dp;s.last_q=dq;s.last_t=in.target.position;s.has_last=true;
        out.separated=s.separated && live;out.read_lag=s.lag;
        return out;
    }
    void reset(unsigned side) {if(side<2) state_[side]=State{};}
    bool separated(unsigned side) const {return side<2 && state_[side].separated;}
    double read_lag(unsigned side) const {return side<2?state_[side].lag:0.;}   // v1645: the measured read-back age (s; + = older than its stamp)
private:
    struct Sample {double t{};Vec3 p{};Q q{};};
    struct State {bool has_epoch{},has_time{},has_b{},has_c{},separated{},has_last{};std::uint64_t epoch{},seq{},lag_updates{};double time{},seq_time{},interval{},ifrom{},idur{},c{},c_goal{},cr{},cr_goal{},far_s{},elapsed{},dur{blend_s},lag{},lag_prev_t{};bool lag_have_prev{},settled{};Vec3 n{},lag_prev_p{};
        Vec3 bf_p{},bt_p{},tf_p{},tt_p{};Q bf_q{},bt_q{},tf_q{},tt_q{};unsigned source{};Vec3 off_p{},last_p{},last_t{};Q off_q{},last_q{};
        std::array<Sample,32> hist{};unsigned hist_n{},hist_head{};};
    static void remember(State& s,double t,Vec3 p,Q q) {s.hist[s.hist_head]={t,p,q};s.hist_head=(s.hist_head+1)%s.hist.size();s.hist_n=std::min<unsigned>(s.hist_n+1,static_cast<unsigned>(s.hist.size()));}
    // The target at time t: interpolated between the two samples around it; before the oldest: the oldest; after the newest: the newest.
    static void at(const State& s,double t,Vec3& p,Q& q) {
        if(!s.hist_n) return;
        const auto idx=[&](unsigned k) {return (s.hist_head+static_cast<unsigned>(s.hist.size())-1-k)%static_cast<unsigned>(s.hist.size());};   // k=0: newest
        const Sample* newer=&s.hist[idx(0)];
        if(t>=newer->t) {p=newer->p;q=newer->q;return;}
        for(unsigned k=1;k<s.hist_n;++k) {const Sample& older=s.hist[idx(k)];
            if(t>=older.t) {const double span=newer->t-older.t,u=span>1e-9?(t-older.t)/span:1.;p=older.p+(newer->p-older.p)*u;q=hand_compound::slerp(older.q,newer->q,u);return;}
            newer=&older;}
        p=newer->p;q=newer->q;
    }
    static void path(const State& s,double now,Vec3& bp,Q& bq,Vec3& tp,Q& tq) {
        const double u=s.idur>0?std::clamp((now-s.ifrom)/s.idur,0.,1.):1.;
        bp=s.bf_p+(s.bt_p-s.bf_p)*u;bq=hand_compound::slerp(s.bf_q,s.bt_q,u);tp=s.tf_p+(s.tt_p-s.tf_p)*u;tq=hand_compound::slerp(s.tf_q,s.tt_q,u);
    }
    std::array<State,2> state_{};
};

// Phase 2: the compound drive's feed-forward, the palm target's own world velocity and spin over the last render frame (the dispatcher's 46 Hz view of
// the target would lag it by half a tick) and their rates of change (the velocity a tick needs is the one at its middle, ~20 ms after the last frame:
// tests/compound_hand_draw_lab.cpp, a 1 Hz 1.6 m/s swing: the drawn hand 18.7 mm off the controller without them, 4.2 mm with them). A jump (over 0.25 m or 1.2 rad in a frame), a gap over 0.1 s or a new
// epoch is no motion. Render thread.
class CompoundTargetMotion {
public:
    struct Out {Vec3 velocity{},spin{},accel{},spin_accel{};};
    Out step(unsigned side,double now,const WorldTrackedPose& target,std::uint64_t epoch) {
        Out out;if(side>=2) return out;
        S& s=s_[side];
        if(!std::isfinite(now) || !hand_servo_detail::finite_pose(target)) {s=S{};return out;}
        if(s.has && s.epoch==epoch) {
            const double dt=now-s.t;
            if(dt>1e-3 && dt<.1) {
                const Vec3 v=(target.position-s.last.position)*(1/dt),w=hand_servo_detail::rotation_error(s.last,target)*(1/dt);
                if(length(v)*dt<.25 && length(w)*dt<1.2) {
                    out.velocity=v;out.spin=w;
                    if(s.has_v) {   // smoothed (a frame's pose noise over a frame squared is large); bounded: a hand's acceleration, not a glitch's
                        const Vec3 a=(v-s.v)*(1/dt),aw=(w-s.w)*(1/dt);
                        s.a=length(a)<80?s.a*.5+a*.5:Vec3{};s.aw=length(aw)<400?s.aw*.5+aw*.5:Vec3{};
                    }
                    out.accel=s.a;out.spin_accel=s.aw;s.v=v;s.w=w;s.has_v=true;
                } else {s.has_v=false;s.a={};s.aw={};}
            } else {s.has_v=false;s.a={};s.aw={};}
        } else {s.has_v=false;s.a={};s.aw={};}
        s.has=true;s.epoch=epoch;s.t=now;s.last=target;
        return out;
    }
private:
    struct S {bool has{},has_v{};std::uint64_t epoch{};double t{};WorldTrackedPose last{};Vec3 v{},w{},a{},aw{};};
    std::array<S,2> s_{};
};

// Phase 2 (f): Bonelab's OpenControllerRig ProcessTrackedBlend. A controller that regains tracking, or whose tracked pose jumps further in one frame
// than a hand can move (more than max(0.25 m, 12 m/s x dt), or turns more than max(1.2 rad, 25 rad/s x dt)), is not drawn at the new pose at once:
// the pose keeps the offset it had from the last output and SmoothDamps it away over 0.12 s. A one-frame glitch (the v1643 1254 mm hand jump: a
// tracked palm that leapt while the clamp held the hand) is absorbed; a real move arrives 0.12 s later. Tracking space (stable under locomotion and
// turns); an epoch change (a re-centre) resets. build/legacy-tracked-jump: off.
class TrackedBlend {
public:
    static constexpr double smooth_time=.12,jump_m=.25,jump_speed=12,turn_rad=1.2,turn_speed=25;
    struct Out {TrackedPose pose{};bool began{};bool blending{};double jump{};};
    Out step(unsigned side,bool tracked,const TrackedPose& in,double now,std::uint64_t epoch) {
        Out out;out.pose=in;
        if(side>=2) return out;
        S& s=s_[side];
        if(!tracked) {if(s.has) s.lost=true;return out;}
        const auto q_of=[](const Quaternion& v) {return hand_compound::Quat{v.x,v.y,v.z,v.w};};
        const double n=in.orientation.x*in.orientation.x+in.orientation.y*in.orientation.y+in.orientation.z*in.orientation.z+in.orientation.w*in.orientation.w;
        if(!finite(in.position) || !std::isfinite(now) || !(n>.5 && n<1.5)) return out;
        if(!s.has || s.epoch!=epoch) {s=S{};s.has=true;s.epoch=epoch;s.in=in;s.out=in;s.t=now;return out;}
        double dt=now-s.t;if(!(dt>=0)) dt=0;
        if(dt>.1) s.lost=true;   // a gap in the stream (a pause, a hitch): whatever moved meanwhile arrives blended
        dt=std::min(dt,.1);s.t=now;
        out.jump=length(in.position-s.in.position);
        const double turn=hand_compound::angle_of(hand_compound::mul(q_of(in.orientation),hand_compound::conj(q_of(s.in.orientation))));
        if(s.lost || out.jump>std::max(jump_m,jump_speed*dt) || turn>std::max(turn_rad,turn_speed*dt)) {
            s.off=s.out.position-in.position;s.qoff=hand_compound::mul(q_of(s.out.orientation),hand_compound::conj(q_of(in.orientation)));s.k=1;s.kv=0;out.began=true;s.lost=false;
        } else if(s.k>0) {   // Unity's SmoothDamp of the blend toward 0
            const double omega=2/smooth_time,x=omega*dt,e=1/(1+x+.48*x*x+.235*x*x*x),change=s.k,temp=(s.kv+omega*change)*dt;
            s.kv=(s.kv-omega*temp)*e;s.k=(change+temp)*e;if(s.k<1e-3) {s.k=0;s.kv=0;}
        }
        s.in=in;
        if(s.k>0) {
            out.pose.position=in.position+s.off*s.k;
            const auto q=hand_compound::mul(hand_compound::slerp(hand_compound::Quat{},s.qoff,s.k),q_of(in.orientation));
            out.pose.orientation={q.x,q.y,q.z,q.w};out.blending=true;
        }
        s.out=out.pose;
        return out;
    }
    void reset(unsigned side) {if(side<2) s_[side]=S{};}
private:
    struct S {bool has{},lost{};std::uint64_t epoch{};TrackedPose in{},out{};double t{},k{},kv{};Vec3 off{};hand_compound::Quat qoff{};};
    std::array<S,2> s_{};
};

// Phase 2 status (render thread writes, status thread reads): `compound_draw` in xr-live-status.json.
class CompoundDrawStats {
public:
    void note(unsigned side,const CompoundDrawOutput& o) {
        if(side>=2) return;auto& c=c_[side];
        if(o.live || o.separated) c.live.fetch_add(1,std::memory_order_relaxed);
        else c.why[static_cast<unsigned>(o.why)].fetch_add(1,std::memory_order_relaxed);
        if(o.left_live) c.fallbacks[static_cast<unsigned>(o.why)].fetch_add(1,std::memory_order_relaxed);
        if(o.separated) c.separated_frames.fetch_add(1,std::memory_order_relaxed);
        if(o.separation_began) c.separations.fetch_add(1,std::memory_order_relaxed);
        if(o.live) max(c.gap_um,o.body_gap);
        max(c.step_um,o.step_beyond);
        c.lead_milli.store(static_cast<std::uint64_t>(std::clamp(o.lead,0.,1.)*1000),std::memory_order_relaxed);
        if(o.live) c.read_lag_us.store(static_cast<std::int64_t>(o.read_lag*1e6),std::memory_order_relaxed);
    }
    void note_held(unsigned side,bool sent,unsigned children) {if(side>=2) return;(sent?c_[side].held_sets:c_[side].held_waits).fetch_add(1,std::memory_order_relaxed);c_[side].held_children.store(children,std::memory_order_relaxed);}
    void note_tracked(unsigned side,const TrackedBlend::Out& o) {if(side>=2) return;if(o.began) c_[side].tracked_blends.fetch_add(1,std::memory_order_relaxed);max(c_[side].tracked_jump_um,o.jump);}
    std::string json(bool enabled) const {
        std::ostringstream o;o<<"{\"enabled\":"<<(enabled?"true":"false")<<",\"sides\":[";
        for(unsigned i=0;i<2;++i) {const auto& c=c_[i];
            o<<(i?",":"")<<"{\"live_frames\":"<<c.live.load()<<",\"fallback_frames\":{\"knob\":"<<c.why[1].load()<<",\"no_body\":"<<c.why[2].load()<<",\"stale\":"<<c.why[3].load()<<",\"yield\":"<<c.why[4].load()
             <<"},\"fallbacks\":{\"knob\":"<<c.fallbacks[1].load()<<",\"no_body\":"<<c.fallbacks[2].load()<<",\"stale\":"<<c.fallbacks[3].load()<<",\"yield\":"<<c.fallbacks[4].load()
             <<"},\"separations\":"<<c.separations.load()<<",\"separated_frames\":"<<c.separated_frames.load()<<",\"drawn_body_gap_max_mm\":"<<c.gap_um.load()/1000.
             <<",\"drawn_step_beyond_tracked_max_mm\":"<<c.step_um.load()/1000.<<",\"lead\":"<<c.lead_milli.load()/1000.
             <<",\"held_shape_sets\":"<<c.held_sets.load()<<",\"held_shape_waits\":"<<c.held_waits.load()<<",\"held_children\":"<<c.held_children.load()
             <<",\"tracked_blends\":"<<c.tracked_blends.load()<<",\"tracked_jump_max_mm\":"<<c.tracked_jump_um.load()/1000.<<",\"read_lag_ms\":"<<c.read_lag_us.load()/1000.<<'}';}
        o<<"]}";return o.str();
    }
private:
    struct C {std::atomic<std::uint64_t> live{},separations{},separated_frames{},gap_um{},step_um{},lead_milli{},held_sets{},held_waits{},tracked_blends{},tracked_jump_um{};std::atomic<std::int64_t> read_lag_us{};
              std::array<std::atomic<std::uint64_t>,5> why{},fallbacks{};std::atomic<unsigned> held_children{};};
    static void max(std::atomic<std::uint64_t>& a,double m) {if(!(m>=0) || !std::isfinite(m)) return;const auto v=static_cast<std::uint64_t>(std::min(m,1e6)*1e6);auto cur=a.load(std::memory_order_relaxed);while(v>cur && !a.compare_exchange_weak(cur,v)) {}}
    std::array<C,2> c_{};
};

// Source counters for the status (render thread writes, status thread reads).
class HandVisualStats {
public:
    void note(unsigned side,const VisualOutput& v) {
        if(side>=2) return;
        auto& c=c_[side];
        (v.source==VisualSource::body?c.body:v.source==VisualSource::controller?c.controller:v.source==VisualSource::anchor?c.anchor:c.clamp).fetch_add(1,std::memory_order_relaxed);
        if(v.changed) c.blends.fetch_add(1,std::memory_order_relaxed);
        if(v.snapped) c.snaps.fetch_add(1,std::memory_order_relaxed);
        c.gap_m.store(v.gap_m,std::memory_order_relaxed);
    }
    std::uint64_t blends(unsigned side) const {return side<2?c_[side].blends.load(std::memory_order_relaxed):0;}
    std::string json() const {
        std::ostringstream o;o<<"{\"sides\":[";
        for(unsigned i=0;i<2;++i) {const auto& c=c_[i];
            o<<(i?",":"")<<"{\"body_frames\":"<<c.body.load()<<",\"clamp_frames\":"<<c.clamp.load()<<",\"controller_frames\":"<<c.controller.load()<<",\"anchor_frames\":"<<c.anchor.load()
             <<",\"blends\":"<<c.blends.load()<<",\"snaps\":"<<c.snaps.load()<<",\"gap_m\":"<<c.gap_m.load()<<'}';}
        o<<"]}";return o.str();
    }
private:
    struct C {std::atomic<std::uint64_t> body{},clamp{},controller{},anchor{},blends{},snaps{};std::atomic<double> gap_m{};};
    std::array<C,2> c_{};
};
}
