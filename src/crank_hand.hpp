#pragma once
// Hand-driven valves (crank wheels). The game's crank state runs the wheel at a fixed rate while Use is held (native_crank_hold.hpp
// keeps Use held). CrankHand decides, per game frame, whether the wheel may run: the grip hand turning the wheel earns run time
// ("budget"), a hand that is held still gets a slow 1/3-rate turn (accessibility). Direction is the game's own business: any turning
// counts as forward. Pure logic, no engine calls; metres (game units = metres), the XR thread feeds, the game thread asks.
#include "arm_ik.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>

namespace d2vr {
class CrankHand {
public:
    struct Input {Vec3 hand{},hub{},player{};std::array<Vec3,3> basis{},axes{};};   // hand pose, wheel hub, entity axis rows, player position
    static constexpr double min_radius=.06,pop_rad=60.*3.14159265358979323846/180.,deadband_rad=.006,max_budget=.3,still_s=.5,run_s=.25,idle_s=.5;
    double seconds_per_rad=.35;   // build/crank-rate
    std::atomic<std::uint64_t> runs{},idles{},fallback{},pops{};

    void reset() {std::lock_guard<std::mutex> l(m_);latched_=false;budget_=0;still_=0;fb_clock_=0;}
    // One XR frame: the grip hand's pose against the hub; dt in seconds.
    void feed(const Input& in,double dt) {
        std::lock_guard<std::mutex> l(m_);
        if(!latch(in)) return;
        const auto a=axis_;const double pa=pos_angle(in,a),ra=roll_angle(in);
        double turn=0;
        if(!std::isnan(pa) && !std::isnan(prev_pos_)) turn=std::max(turn,std::abs(wrap(pa-prev_pos_)));
        if(!std::isnan(ra) && !std::isnan(prev_roll_)) turn=std::max(turn,std::abs(wrap(ra-prev_roll_)));
        prev_pos_=pa;prev_roll_=ra;
        if(turn>pop_rad) {++pops;turn=0;}   // a tracking pop is not a turn
        if(turn>=deadband_rad) {budget_=std::min(max_budget,budget_+turn*seconds_per_rad);still_=0;}
        else still_+=std::max(dt,0.);
    }
    // One game frame (any thread): true = let the wheel advance this frame.
    bool run(double dt) {
        std::lock_guard<std::mutex> l(m_);
        dt=std::max(dt,0.);
        if(budget_>=dt && budget_>0) {budget_-=dt;fb_clock_=0;++runs;return true;}
        if(still_>=still_s) {
            const bool go=std::fmod(fb_clock_,run_s+idle_s)<run_s;fb_clock_+=dt;
            if(go) {++fallback;++runs;return true;}
        } else fb_clock_=0;
        ++idles;return false;
    }
private:
    static double wrap(double a) {const double pi=3.14159265358979323846;while(a>pi) a-=2*pi;while(a<-pi) a+=2*pi;return a;}
    static Vec3 norm(Vec3 v) {const double n=length(v);return n>1e-9?v*(1/n):Vec3{0,0,1};}
    static Vec3 cross3(Vec3 a,Vec3 b) {return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
    bool latch(const Input& in) {
        if(latched_) return true;
        if(!finite(in.hand) || !finite(in.hub) || !finite(in.player)) return false;
        const Vec3 to=norm(in.hub-in.player);double best=-1;
        for(const auto& r:in.axes) if(finite(r) && length(r)>.5 && std::abs(dot(norm(r),to))>best) {best=std::abs(dot(norm(r),to));axis_=norm(r);}
        if(best<0) return false;
        Vec3 h=std::abs(axis_.x)<.7?Vec3{1,0,0}:Vec3{0,1,0};
        u_=norm(cross3(axis_,h));v_=cross3(axis_,u_);
        double least=2;roll_i_=0;
        for(unsigned i=0;i<3;++i) if(std::abs(dot(norm(in.basis[i]),axis_))<least) {least=std::abs(dot(norm(in.basis[i]),axis_));roll_i_=i;}
        prev_pos_=prev_roll_=std::nan("");latched_=true;return true;
    }
    double ang(Vec3 d) const {return std::atan2(dot(d,v_),dot(d,u_));}
    double pos_angle(const Input& in,Vec3 a) const {
        const Vec3 d=in.hand-in.hub,p=d-a*dot(d,a);
        return length(p)>=min_radius?ang(p):std::nan("");
    }
    double roll_angle(const Input& in) const {
        const Vec3 b=in.basis[roll_i_],p=b-axis_*dot(b,axis_);
        return length(p)>=.3?ang(p):std::nan("");
    }
    std::mutex m_;bool latched_{};Vec3 axis_{},u_{},v_{};unsigned roll_i_{};
    double prev_pos_{std::nan("")},prev_roll_{std::nan("")},budget_{},still_{},fb_clock_{};
};
}
