#pragma once
// Vertical smoothing for the engine camera anchor: landings, crouching and stairs move the engine's eye height in
// steps that, rendered 1:1, wobble the player's view. The vertical axis (game z) follows the raw value through a
// first-order filter with a speed limit; horizontal axes pass through unchanged (locomotion latency makes people sick).
// The lag |raw.z - out.z| never exceeds max_lag_m: past that the output rides max_lag_m behind raw and moves at raw's own
// speed, never faster (a fall, a fast crouch or a mantle). When raw slows, the output closes the lag at most catch_up_mps
// faster than raw. A teleport, a new epoch or a bad time step resets to the raw value. Units: metres per second, the caller
// converts game units. Called once per frame; no allocation.
#include "arm_ik.hpp"
#include <cmath>
#include <cstdint>

namespace d2vr {
struct AnchorSmootherConfig {double tau_s=.12,max_rate_mps=1.5,max_lag_m=.20,catch_up_mps=2.0,teleport_m=1.0;};

class AnchorSmoother {
    AnchorSmootherConfig cfg_;
    bool have_{};
    std::uint64_t epoch_{},resets_{};
    Vec3 raw_{};
    double out_z_{};
    Vec3 reset_to(const Vec3& raw,std::uint64_t epoch,bool count) noexcept {
        if(count) ++resets_;
        have_=true;epoch_=epoch;raw_=raw;out_z_=raw.z;
        return raw;
    }
public:
    explicit AnchorSmoother(AnchorSmootherConfig cfg={}) noexcept : cfg_(cfg) {}
    Vec3 update(const Vec3& raw,double dt,std::uint64_t epoch) noexcept {
        if(!finite(raw)) {have_=false;++resets_;return raw;} // nothing sane to follow; the next finite sample starts afresh
        if(!have_) return reset_to(raw,epoch,false);
        if(epoch!=epoch_ || !std::isfinite(dt) || dt<=0 || dt>.25) return reset_to(raw,epoch,true);
        const Vec3 d=raw-raw_;
        if(std::fabs(d.x)>cfg_.teleport_m || std::fabs(d.y)>cfg_.teleport_m || std::fabs(d.z)>cfg_.teleport_m)
            return reset_to(raw,epoch,true);
        raw_=raw;
        // Small motion: first-order filter with a speed limit. Once the lag is past half of max_lag_m the output also closes it
        // at up to catch_up_mps (rising smoothly with the lag), which is what drains a big lag after raw stops or slows.
        const double err=raw.z-out_z_,lag=std::fabs(err);
        const double ease=std::fmax(0.,std::fmin(1.,(lag-.5*cfg_.max_lag_m)/(.75*cfg_.max_lag_m)));
        double speed=std::fmin(cfg_.max_rate_mps*dt,lag*(1-std::exp(-dt/cfg_.tau_s)));
        speed=std::fmin(lag,std::fmax(speed,cfg_.catch_up_mps*ease*dt));
        out_z_+=err<0?-speed:speed;
        // Bounded lag: the output moves with raw, never faster than raw itself.
        if(out_z_-raw.z>cfg_.max_lag_m) out_z_=raw.z+cfg_.max_lag_m;
        else if(raw.z-out_z_>cfg_.max_lag_m) out_z_=raw.z-cfg_.max_lag_m;
        return {raw.x,raw.y,out_z_};
    }
    void reset() noexcept {have_=false;}
    std::uint64_t resets() const {return resets_;}
};
// 2026-11-27 (user, DOTO Foresight: "while flying the camera keeps jittering up and down"): the spirit flies at up to 5 m/s, past what
// AnchorSmoother follows (1.5 m/s, 0.2 m lag), so it rode raw at its lag bound and passed the engine's flight bob (repulsion spring, flutter)
// 1:1. An alpha-beta filter tracks the vertical velocity too: a steady climb or dive has no lag, a bob shorter than ~tau_s is averaged away.
// alpha = 1 - exp(-dt/tau), beta = alpha^2/(2-alpha) (critically damped). A jump over teleport_m or a bad step resets to raw.
class FlightZFilter {
    double tau_s_,teleport_m_;bool have_{};double z_{},v_{};std::uint64_t epoch_{},resets_{};
public:
    explicit FlightZFilter(double tau_s=.18,double teleport_m=1.0) noexcept : tau_s_(tau_s),teleport_m_(teleport_m) {}
    double update(double raw,double dt,std::uint64_t epoch) noexcept {
        if(!std::isfinite(raw)) {have_=false;return raw;}
        if(!have_ || epoch!=epoch_ || !std::isfinite(dt) || dt<=0 || dt>.25 || std::fabs(raw-z_)>teleport_m_) {
            if(have_) ++resets_;have_=true;epoch_=epoch;z_=raw;v_=0;return raw;}
        const double alpha=1-std::exp(-dt/tau_s_),beta=alpha*alpha/(2-alpha);
        const double predicted=z_+v_*dt,r=raw-predicted;
        z_=predicted+alpha*r;v_+=beta*r/dt;
        if(!std::isfinite(z_) || !std::isfinite(v_)) {have_=false;return raw;}
        return z_;
    }
    void reset() noexcept {have_=false;}
    std::uint64_t resets() const noexcept {return resets_;}
};
} // namespace d2vr
