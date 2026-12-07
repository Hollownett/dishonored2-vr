#pragma once
// v1654 (helper P): per-stage CPU timers for the status JSON (perf.stages). A stage adds its elapsed time into a per-frame bucket (relaxed atomics, any
// thread); end_frame() (the render thread, once per submitted frame) folds the buckets into mean / max "us per frame" over a window of 3600 frames.
// Frames where a stage did not run count as 0, so "mean_us" is the stage's cost per frame, the number to compare with perf.mod_cpu_ms_mean.
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>

namespace d2vr::stage {
enum Id : unsigned {
    hwc_total,        // the whole hand/weapon contact block (solids, solver, correction, publication)
    hwc_solid_build,  // weapon solids: contact_weapon_frame, station/grid solid, SDF cache get
    hwc_update_solid, // HandWeaponContact::update_solid / update (field_proxy, react_filter)
    weapon_pair,      // WeaponPairSolver::update
    weapon_sweep,     // the weapon collision sweep block (collision, drawn frames)
    weapon_compose,   // weapon_parts_compose (reads the upgrade parts, recomposes)
    compound_draw,    // the compound hand draw block
    finger_ik,        // finger IK + stiffness block
    grab_focus,       // native_grab.focus_score / living candidate scans in the control path
    gaze_talk,        // native_interaction_aim gaze-preview Talk capture
    choke_policy,     // the choke / Talk offer policy block (living_bone reads)
    status_build,     // building the status JSON (after the XR submit: not part of mod_cpu)
    count
};
inline constexpr const char* names[count]{"hwc_total","hwc_solid_build","hwc_update_solid","weapon_pair","weapon_sweep","weapon_compose","compound_draw",
                                          "finger_ik","grab_focus","gaze_talk","choke_policy","status_build"};
struct Table {
    std::atomic<std::uint64_t> cur[count]{},sum[count]{},mx[count]{},calls[count]{},cur_calls[count]{};
    std::atomic<std::uint64_t> frames{};
};
inline Table& table() {static Table t;return t;}
inline std::uint64_t now_ns() noexcept {return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());}
inline void add_ns(Id id,std::uint64_t ns) noexcept {auto& t=table();t.cur[id].fetch_add(ns,std::memory_order_relaxed);t.cur_calls[id].fetch_add(1,std::memory_order_relaxed);}
inline void add(Id id,std::uint64_t t0) noexcept {const auto n=now_ns();add_ns(id,n>t0?n-t0:0);}
struct Scope {Id id;std::uint64_t t0;explicit Scope(Id i) noexcept : id(i),t0(now_ns()) {} ~Scope() {add(id,t0);}
              Scope(const Scope&)=delete;Scope& operator=(const Scope&)=delete;};
// once per submitted frame (render thread)
inline void end_frame() noexcept {
    auto& t=table();
    if(t.frames.load(std::memory_order_relaxed)>=3600) {   // a rolling-ish window: forget the old
        for(unsigned i=0;i<count;++i) {t.sum[i].store(0,std::memory_order_relaxed);t.mx[i].store(0,std::memory_order_relaxed);t.calls[i].store(0,std::memory_order_relaxed);}
        t.frames.store(0,std::memory_order_relaxed);
    }
    for(unsigned i=0;i<count;++i) {
        const auto v=t.cur[i].exchange(0,std::memory_order_relaxed);const auto c=t.cur_calls[i].exchange(0,std::memory_order_relaxed);
        t.sum[i].fetch_add(v,std::memory_order_relaxed);t.calls[i].fetch_add(c,std::memory_order_relaxed);
        auto m=t.mx[i].load(std::memory_order_relaxed);while(v>m && !t.mx[i].compare_exchange_weak(m,v,std::memory_order_relaxed)) {}
    }
    t.frames.fetch_add(1,std::memory_order_relaxed);
}
// {"frames":N,"name":{"mean_us":..,"max_us":..,"calls_per_frame":..},...}
inline std::string json() {
    auto& t=table();const auto n=t.frames.load(std::memory_order_relaxed);const double d=n?static_cast<double>(n):1.;
    std::string o="{\"frames\":"+std::to_string(n);char b[160];
    for(unsigned i=0;i<count;++i) {
        std::snprintf(b,sizeof b,",\"%s\":{\"mean_us\":%.2f,\"max_us\":%.1f,\"calls_per_frame\":%.2f}",names[i],static_cast<double>(t.sum[i].load(std::memory_order_relaxed))/1000./d,
                      static_cast<double>(t.mx[i].load(std::memory_order_relaxed))/1000.,static_cast<double>(t.calls[i].load(std::memory_order_relaxed))/d);
        o+=b;
    }
    return o+'}';
}
}  // namespace d2vr::stage
