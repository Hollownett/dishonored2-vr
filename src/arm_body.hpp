#pragma once
#include "arm_palette.hpp"
// Boneworks/VRIK-style body policy for the rendered first-person arms. Pure,
// deterministic, time-based. World is Z-up; yaw is about +Z from +X toward +Y.
namespace d2vr::rig {
constexpr double kPi=3.14159265358979323846;
inline double wrap_pi(double a) {a=std::fmod(a+kPi,2*kPi);if(a<0) a+=2*kPi;return a-kPi;}
inline double smooth01(double t) {t=std::clamp(t,0.,1.);return t*t*(3-2*t);}
inline double yaw_of(Vec3 forward) {return std::atan2(forward.y,forward.x);}
inline Vec3 yaw_forward(double yaw) {return {std::cos(yaw),std::sin(yaw),0};}
inline Vec3 yaw_left(double yaw) {return {-std::sin(yaw),std::cos(yaw),0};}
// Chest yaw: stays put while the head is within the dead zone, is dragged along
// at its edge, and drifts toward the average hand direction when both hands are
// forward (VRIK chest-follows-head with hand weighting). Exponential smoothing
// keeps it frame-rate independent.
struct ChestYaw {
    double yaw{};bool valid{};
    static constexpr double dead_zone=40*kPi/180,hand_weight=.5,tau=.3,max_dt=.1,max_offset=75*kPi/180;
    double step(double head_yaw,const double* hand_yaw,double dt) {
        if(!valid) {yaw=head_yaw;valid=true;return yaw;}
        dt=std::clamp(dt,0.,max_dt);
        double target=yaw;
        const double off=wrap_pi(head_yaw-yaw);
        if(std::abs(off)>dead_zone) target=head_yaw-(off>0?dead_zone:-dead_zone);
        else if(hand_yaw) {
            // Hands pull the chest but never farther than the dead zone from the head.
            target=yaw+hand_weight*wrap_pi(*hand_yaw-yaw);
            target=head_yaw+std::clamp(wrap_pi(target-head_yaw),-dead_zone,dead_zone);
        }
        yaw=wrap_pi(yaw+wrap_pi(target-yaw)*(1-std::exp(-dt/tau)));
        const double rel=wrap_pi(yaw-head_yaw); // hard bound for large dt jumps
        yaw=wrap_pi(head_yaw+std::clamp(rel,-max_offset,max_offset));
        return yaw;
    }
};
// Hand direction for the chest: only when both hands are comfortably in front.
inline bool both_hands_yaw(Vec3 head,Vec3 left,Vec3 right,Vec3 head_forward,double units,double& out) {
    const auto l=left-head,r=right-head;
    if(dot(l,head_forward)<.15*units || dot(r,head_forward)<.15*units) return false;
    const auto mid=(l+r)*.5;if(std::hypot(mid.x,mid.y)<.25*units) return false;
    out=std::atan2(mid.y,mid.x);return true;
}
// Clavicle elevation/protraction: past a comfortable reach the shoulder point
// travels toward the hand, never more than cap.
inline Vec3 shoulder_reach_offset(Vec3 reach,double arm_length,double cap) {
    const double d=length(reach);
    if(!finite(reach) || d<1e-9 || arm_length<1e-6) return {};
    return reach*(cap*smooth01((d/arm_length-.72)/.28)/d);
}
// Rotation of the clavicle about its own origin toward the new shoulder,
// bounded; the residual is translated by the caller.
inline Quaternion clavicle_swing(Vec3 clavicle,Vec3 native_upper,Vec3 posed_upper,double max_angle=35*kPi/180) {
    const auto a=native_upper-clavicle,b=posed_upper-clavicle;
    if(length(a)<1e-6 || length(b)<1e-6) return {0,0,0,1};
    const auto q=align_direction(a,b);
    const double angle=2*std::acos(std::clamp(q.w,-1.,1.));
    if(angle<1e-9) return {0,0,0,1};
    const double use=std::min(angle,max_angle),s=std::sin(use*.5)/std::sin(angle*.5);
    return normalized({q.x*s,q.y*s,q.z*s,std::cos(use*.5)});
}
// The default elbow (2026-11-28, user: "like the Cyberpunk VR mod, close to native VR games"): CyberpunkVRPort's VRArmIK swivel
// (github.com/dariulone/cyberpunk-vr-port, rust/crates/.../vrik/arm.rs, MIT; method only). A rest arm (down, 0.15 forward, 0.10 out) bent
// BACK and out (-0.90 fwd, +0.35 out, -0.25 up) is swung onto the reach, then turned about the reach by the zone model: -60*ny, a
// raised hand +70*gate*ny, a low one -100*gate*|ny| (gate = 0.6 - forward reach), across the body -50*(inward+0.1), clamped [-60,25] deg.
// The elbow never points forward; near full reach (0.88..0.98) it hangs down and a little back. Returns a direction off the reach.
inline Vec3 vrarmik_elbow_hint(Vec3 reach,Vec3 forward,Vec3 outward,Vec3 up,double arm_length) {
    const Vec3 dir=unit(reach);
    const auto perp=[&](Vec3 v) {return v-dir*dot(v,dir);};
    const bool left=dot(outward,cross(forward,up))<0;   // cross(forward,up) is the body's right in a right-handed Z-up frame
    const Vec3 rest=unit(up*-1+forward*.15+outward*.10),bend=unit(forward*-.90+outward*.35-up*.25);
    Vec3 y=perp(outward);
    const Vec3 ref=perp(rotated(align_direction(rest,dir),bend));
    if(length(ref)>.2) {
        const Vec3 r=unit(ref),x=dir*-1;   // x: hand -> shoulder, as in the reference
        const double ny=dot(reach,up)/arm_length,nz=dot(reach,forward)/arm_length,inward=-dot(reach,outward)/arm_length;
        const double gate=std::max(0.,.6-nz);
        double dev=-60*ny+(ny>0?70*gate*ny:-100*gate*-ny)-50*std::max(0.,inward+.1);
        dev=std::clamp(dev,-60.,25.);
        const double a=dev*kPi/180*(left?1:-1);
        y=r*std::cos(a)+cross(x,r)*std::sin(a);
    }
    const auto strip_forward=[&](Vec3 v) {const double f=dot(v,forward);if(f>0) v=v-forward*f;return perp(v);};
    y=strip_forward(y);
    if(length(y)<.3) y=perp(outward);
    y=unit(y);
    const double relax=std::clamp((length(reach)/arm_length-.88)/.10,0.,1.);
    if(relax>0) {const Vec3 down=perp(up*-1-forward*.3);if(length(down)>1e-3) {const Vec3 b=y*(1-relax)+unit(down)*relax;if(length(b)>1e-3) y=unit(b);}}
    return y;
}
// ponytail: one process-wide switch, set from build/legacy-elbow-pole by dxgi_probe; a per-player setting if anyone needs both.
inline bool legacy_elbow_pole=false;
// The elbow pole: the reference rule above by default; the v1505 Boneworks rule (down and slightly out; rises for high/behind hands;
// palm-up roll turns the elbow inward) with build/legacy-elbow-pole. Per-step change about the reach axis is rate limited
// (continuity); dt<=0 disables the limit.
inline Vec3 boneworks_elbow_pole(Vec3 reach,Vec3 forward,Vec3 outward,Vec3 up,double arm_length,double palm_up,
                                 const Vec3* previous=nullptr,double dt=0) {
    if(!finite(reach) || length(reach)<1e-6 || arm_length<1e-6) throw std::invalid_argument("Invalid anatomical elbow frame");
    const double raise=std::max(smooth01((dot(reach,up)/arm_length-.25)/.6),smooth01(-dot(reach,forward)/arm_length/.4));
    palm_up=std::clamp(palm_up,-1.,1.);
    const auto hint=legacy_elbow_pole?outward*(.45+.5*raise-.6*palm_up)-up*(1-1.3*raise)-forward*.15
                                     :vrarmik_elbow_hint(reach,forward,outward,up,arm_length);
    // Anatomical target without the hemisphere lock: carrying the previous side
    // kept a once-flipped elbow inverted indefinitely. Continuity comes from turning
    // the carried bend toward the target about the reach axis (rate limited; held
    // while the hint is degenerate along the reach).
    auto pole=elbow_pole_from_hint(reach,hint,forward,outward);
    if(previous && finite(*previous)) {
        const auto dir=unit(reach);const auto p=*previous-dir*dot(*previous,dir);
        if(length(p)>1e-6) {
            const auto a=unit(p),h=unit(hint);
            double ang=std::atan2(dot(cross(a,pole),dir),dot(a,pole))*smooth01(length(h-dir*dot(h,dir))/.25);
            if(dt>0) ang=std::clamp(ang,-6.*std::min(dt,.1),6.*std::min(dt,.1));
            pole=unit(a*std::cos(ang)+cross(dir,a)*std::sin(ang));
        }
    }
    return pole;
}
} // namespace d2vr::rig
