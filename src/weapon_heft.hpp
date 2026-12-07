#pragma once
// 2026-12-05 (user, headset v1641: "weapons now can push things, which is good, but it seems like they don't have weight ... I want to feel the
// weight in my hand"). The drawn weapon's heft, Bonelab-style: the drawn weapon is a body of `mass_kg` pulled toward the controller by a spring
// (stiffness_n_m, critically damped for what it moves), and while its body touches a light loose prop (NativeHandContact::weapon_touch: the
// contact service's weapon solve) it moves that prop's mass too, against the prop's friction (friction_n_kg per kg) - along the touch normal
// only; along the surface it follows the controller exactly. Steady pushes lag the controller by friction / stiffness (0.1 kg ~1 mm, 0.5 kg
// ~5 mm, 2 kg ~2 cm, 10 kg ~10 cm) plus the inertia of a start; a prop that does not follow its pushes (blocked) is not moved at all (the drawn
// weapon stays where it met it). The controller backing out takes the lag off first (the weapon never trails INTO the prop). Contact over (no
// touch for `hold`): the spring, now with the weapon's own mass only, brings it back. The offset shown is a critically damped follower of the
// lag (tau): nothing in it is a step. Pure policy; the caller adds step()'s offset to the drawn grip (hand, arm and weapon, one pose for both
// eyes) and the contact body is published from it, so the prop is pushed at the drawn weapon's speed. build/no-weapon-heft: off;
// build/weapon-heft (a number): the friction scale (2: twice the lag). Lab: tests/weapon_heft_lab.cpp.
#include "arm_ik.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace d2vr {

struct HeftConfig {
    double mass_kg=.25;          // the drawn weapon (and the arm behind it) as the spring moves it
    double stiffness_n_m=400.;   // N/m: the spring from the drawn weapon to the controller's
    double friction_n_kg=3.9;    // N per kg of the touched prop: its friction on the floor (mu 0.4)
    double max_lag=.2;           // m: the drawn weapon never lags the controller by more (deeper, it goes in)
    double deep=.025;            // m: the drawn weapon this deep in the prop: it does not keep ahead of the weapon (pinned, or pressed slowly into
                                 // a wall: PropDrag::blocked only tells a strong push): blocked
    double hold=.1;              // s: a contact lasts this long after its last touch (the service answers at 60 Hz)
    double normal_tau=.03;       // s: the touch normal's smoothing (a box's faces at its edge)
    double tau=.015;             // s: the shown offset's critically damped follower
    double jump=.35;             // m: a controller step past this in one frame is a teleport: start over
    double max_dt=1./30;         // s: a hitch never integrates more
};
struct HeftContact {Vec3 normal{};double mass{},depth{};bool blocked{};};   // normal: out of the prop, toward the weapon; depth: the weapon's in it
struct HeftStats {std::uint64_t frames{},blocked_frames{};double seconds{},max_lag_m{},max_step_m{};};
class WeaponHeft {
    struct Side {Vec3 shown{},rate{},last{},normal{};double lag{},pv{},since=1e9,mass{};bool has_last{},blocked{},has_normal{};};
    HeftConfig cfg_;std::array<Side,2> s_{};std::array<HeftStats,2> st_{};
public:
    explicit WeaponHeft(HeftConfig c={}) : cfg_(c) {}
    const HeftConfig& config() const {return cfg_;}
    void reset(unsigned side) {if(side<2) s_[side]=Side{};}
    const HeftStats& stats(unsigned side) const {return st_[side&1u];}
    double lag(unsigned side) const {return s_[side&1u].lag;}
    // point: the controller's weapon grip this frame (the drawn grip before the heft). contact: the touch the service published (none: touching
    // nothing a heft weighs). Returns the offset to add to the drawn grip.
    Vec3 step(unsigned side,double dt,Vec3 point,const std::optional<HeftContact>& contact) {
        if(side>1 || !finite(point) || !(dt>0) || !std::isfinite(dt)) return {};
        auto& s=s_[side];auto& st=st_[side];
        if(s.has_last && !(length(point-s.last)<=cfg_.jump)) s=Side{};
        const Vec3 move=s.has_last?point-s.last:Vec3{};
        s.last=point;s.has_last=true;
        const double h=std::min(dt,cfg_.max_dt);
        if(contact && finite(contact->normal) && length(contact->normal)>.5 && std::isfinite(contact->mass)) {
            const Vec3 n=unit(contact->normal);
            if(!s.has_normal || s.lag<=0) s.normal=n;   // a new contact takes its normal; a held one turns smoothly
            else {const Vec3 m=s.normal+(n-s.normal)*(1-std::exp(-h/cfg_.normal_tau));if(length(m)>1e-6) s.normal=unit(m);}
            s.has_normal=true;s.since=0;s.mass=std::max(0.,contact->mass);s.blocked=contact->blocked || contact->depth>cfg_.deep;
        } else s.since+=dt;
        const bool touching=s.since<=cfg_.hold;
        if(!s.has_normal) return s.shown;
        // 1-D along the normal: lag = how far the controller is past the drawn weapon into the prop (>= 0); pv = the drawn weapon's speed into
        // it, qv = the controller's.
        const double qv=-dot(move,s.normal)/h;
        const bool stop=touching && s.blocked;   // blocked: the prop gives no way (backing out is free)
        const double prop=touching?s.mass:0.,total=cfg_.mass_kg+prop,k=cfg_.stiffness_n_m,c=2*std::sqrt(k*total),friction=stop?1e18:cfg_.friction_n_kg*prop;
        const int n_sub=std::max(1,static_cast<int>(std::ceil(h*240)));const double sh=h/n_sub;
        for(int i=0;i<n_sub;++i) {
            double pv=s.pv;
            {   const double drive=k*s.lag+c*(qv-pv);
                if(pv>1e-9) pv=std::max(0.,pv+(drive-friction)/total*sh);   // dragging the prop: friction slows it, never reverses it
                else if(pv<-1e-9) pv=std::min(0.,pv+drive/cfg_.mass_kg*sh); // drawn out of it: the weapon alone (back at rest on the prop at most)
                else pv=drive>friction?(drive-friction)/total*sh:drive<0?drive/cfg_.mass_kg*sh:0.;   // at rest on it: static friction holds
            }
            const double lag=s.lag+(qv-pv)*sh;
            if(lag<=0) {s.lag=0;s.pv=qv;}                     // the controller is back at the weapon: it tracks it
            else if(lag>=cfg_.max_lag) {s.lag=cfg_.max_lag;s.pv=qv;}
            else {s.lag=lag;s.pv=pv;}
        }
        if(touching) {++st.frames;st.seconds+=dt;if(s.blocked) ++st.blocked_frames;}
        // shown -> normal * lag (out of the prop), critically damped, exact for this step
        const Vec3 goal=s.normal*s.lag,before=s.shown;
        const double w=1/std::max(cfg_.tau,1e-4),e=std::exp(-w*h);
        const Vec3 c1=s.shown-goal,c2=s.rate+c1*w;
        s.shown=goal+(c1+c2*h)*e;s.rate=(s.rate-c2*(w*h))*e;
        if(s.lag==0 && !touching && length(s.shown)<1e-4) {s.shown={};s.rate={};}
        st.max_lag_m=std::max(st.max_lag_m,length(s.shown));st.max_step_m=std::max(st.max_step_m,length(s.shown-before));
        return s.shown;
    }
};

}  // namespace d2vr
