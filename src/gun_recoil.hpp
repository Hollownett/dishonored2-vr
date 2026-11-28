#pragma once
// 2026-11-28 (user: "add a recoil for the guns, so it slightly pushes up when the player shoots"; Fable 5.2 design): each shot kicks its hand's
// target (dxgi_probe, right after the palm offset: the clamp, the arm IK, the drawn hand and the gun bound to it move together; raw_grips, the
// controller itself, are untouched, so swing, reach and grab gates never see it). The muzzle rises about the grip and the gun pushes back, a
// linear rise then a critically damped return; a shot during a kick builds on it (capped at 1.5x). The kick starts after the shot left (its
// direction was taken from the gun as drawn), so a fast follow-up shot rides the kick, as with a real gun, and the crosshair shows it.
// Sizes: Fable 5.2's table with the games' own recoil weights folded in (the Voltaic's m_recoilWeight .1 / .25 / .7 ladder).
#include "tracked_pose.hpp"
#include <algorithm>
#include <cmath>

namespace d2vr::gun_recoil {
struct Kick {double pitch_deg{},back_m{},up_m{},rise_s{},return_s{};float haptic_amp{},haptic_s{};};
inline constexpr Kick pistol{9,.020,.006,.045,.22,.9f,.09f},crossbow{2.5,.025,0,.035,.18,.6f,.06f};
// DOTO's forearm Voltaic is bound to the forearm, not the hand: mostly a push back, which the arm solve carries up the forearm
inline constexpr Kick voltaic{1.5,.008,0,.04,.2,.6f,.06f},voltaic_charged{3,.015,0,.04,.2,.9f,.12f},voltaic_overcharged{7,.03,0,.04,.2,.9f,.12f};
inline constexpr double cap=1.5;
// critically damped return (1 + w t) e^(-w t): below 1% at return_s when w = 6.64 / return_s
inline double settle(double t,double return_s) noexcept {const double w=6.64/std::max(return_s,1e-3),x=w*std::max(t,0.);return (1+x)*std::exp(-x);}

class Recoil {
public:
    // A shot at time now (seconds, one steady clock): the kick restarts from where the last one is
    void fire(double now,const Kick& k) noexcept {
        const double e=value(now);kick_=k;start_=now;from_=e;peak_=std::min(e+1.,cap);live_=true;
    }
    // The kick's share of its full size at time now: 0 at rest, 1 at a single shot's peak
    double value(double now) const noexcept {
        if(!live_) return 0;
        const double t=now-start_;if(t<0) return from_;
        if(t<kick_.rise_s) return from_+(peak_-from_)*t/std::max(kick_.rise_s,1e-6);
        const double e=peak_*settle(t-kick_.rise_s,kick_.return_s);
        return e<1e-3?0:e;
    }
    // The grip kicked at time now: pitched up about its own left axis at the grip, pushed back along its forward and up along its up
    WorldTrackedPose apply(const WorldTrackedPose& grip,double now) const noexcept {
        const double e=value(now);if(e<=0) return grip;
        const double a=kick_.pitch_deg*e*3.14159265358979323846/180,c=std::cos(a),s=std::sin(a);
        WorldTrackedPose out=grip;
        out.basis[0]=grip.basis[0]*c+grip.basis[2]*s;out.basis[2]=grip.basis[2]*c-grip.basis[0]*s;
        out.position=grip.position-grip.basis[0]*(kick_.back_m*e)+grip.basis[2]*(kick_.up_m*e);
        return out;
    }
private:
    Kick kick_{};double start_{},from_{},peak_{};bool live_{};
};
} // namespace d2vr::gun_recoil
