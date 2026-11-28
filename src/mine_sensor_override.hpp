#pragma once
// Fable 5.2's mine design (2026-11-28, user: "Build fable design"; artifacts/fable-mine-design.md). The Placeable's update (D2 0x4518b0 /
// DOTO 0x49f480) first asks its sensor acquisition (D2 0x451040 / DOTO 0x49ec20, the same 16 entry bytes) whether the spot is valid; true
// skips the range/cone check 0x451430 altogether. With a ghost and a valid spot the update turns the sensor back into world space (D2 0x450c80 /
// DOTO 0x49e860: the hknp body record [[game+0x60410]+0x28] + (handle & 0xffffff)*0xb0, valid when record+0x44 & 3, record+0x70 == handle and
// record+0x78 != -1; rotation columns +0x00/+0x10/+0x20, translation +0x30), arms the mine (0x7e7b10) and sticks it to that body (0x4c6b70;
// DOTO's own stick 0x5158e0): walls, floors, ceilings and a guard's limb alike, the engine's NPC bookkeeping included.
// So while one of the mod's throws is pending, the acquisition answers with the throw's landing: sensor +0 the point and +0xc the normal in
// the hit body's local frame (computed at the prediction, so a walking guard carries the spot with his limb), +0x18 that body's handle.
// sensor +0x20 (an entity handle) is read only when the handle is invalid (the no-body branch), so it is left as the engine wrote it.
// Static RE (Fable 5.2's notes + this file's checks of both exes); the sims decide.
#ifndef D2VR_TESTING
#include <windows.h>
#include <MinHook.h>
#endif
#include "arm_ik.hpp"
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace d2vr {
namespace mine_sensor {
// A body record's frame: rotation columns c0, c1, c2 and the translation t (record +0x00/+0x10/+0x20/+0x30, each 4 floats).
struct BodyFrame {std::array<float,16> m{};};
inline double col(const BodyFrame& b,unsigned c,unsigned r) noexcept {return b.m[c*4+r];}
// world -> body local: R^T (p - t) and R^T n (R orthonormal: hknp transforms are rigid)
inline std::array<float,3> local_point(const BodyFrame& b,Vec3 p) noexcept {
    const double d[3]{p.x-col(b,3,0),p.y-col(b,3,1),p.z-col(b,3,2)};std::array<float,3> o{};
    for(unsigned c=0;c<3;++c) o[c]=static_cast<float>(col(b,c,0)*d[0]+col(b,c,1)*d[1]+col(b,c,2)*d[2]);
    return o;
}
inline std::array<float,3> local_dir(const BodyFrame& b,Vec3 n) noexcept {
    std::array<float,3> o{};for(unsigned c=0;c<3;++c) o[c]=static_cast<float>(col(b,c,0)*n.x+col(b,c,1)*n.y+col(b,c,2)*n.z);return o;
}
// body local -> world (what 0x450c80 does): R l + t
inline Vec3 world_point(const BodyFrame& b,const std::array<float,3>& l) noexcept {
    return {col(b,0,0)*l[0]+col(b,1,0)*l[1]+col(b,2,0)*l[2]+col(b,3,0),col(b,0,1)*l[0]+col(b,1,1)*l[1]+col(b,2,1)*l[2]+col(b,3,1),
            col(b,0,2)*l[0]+col(b,1,2)*l[1]+col(b,2,2)*l[2]+col(b,3,2)};
}
inline bool rigid(const BodyFrame& b) noexcept {   // the columns orthonormal to 1e-3 and every value finite
    for(float v:b.m) if(!std::isfinite(v)) return false;
    for(unsigned i=0;i<3;++i) for(unsigned j=0;j<3;++j) {
        double d=0;for(unsigned r=0;r<3;++r) d+=col(b,i,r)*col(b,j,r);
        if(std::abs(d-(i==j?1.:0.))>1e-3) return false;
    }
    return true;
}
// One throw's answer: the Placeable component it is for, the sensor fields, the eye distance for *dist, until when.
struct Arm {std::uint64_t seq{};std::uintptr_t comp{};std::array<float,3> p{},n{};std::uint32_t handle{0xffffffu};float dist{};std::uint64_t until_ms{};};
inline bool applies(const Arm& a,std::uintptr_t comp,std::uint64_t now_ms) noexcept {
    return a.seq!=0 && a.comp!=0 && a.comp==comp && (a.handle&0xffffffu)!=0xffffffu && now_ms<=a.until_ms;
}
// The 0x1c bytes written at the sensor: point, normal, handle.
struct SensorFields {float p[3];float n[3];std::uint32_t handle;};
static_assert(sizeof(SensorFields)==0x1c,"sensor +0x00..+0x1c");
inline SensorFields fields(const Arm& a) noexcept {SensorFields f{};for(unsigned i=0;i<3;++i) {f.p[i]=a.p[i];f.n[i]=a.n[i];}f.handle=a.handle;return f;}
}

class MineSensorOverride {
public:
    // The pinned entry (identical in both games) of the acquisition (game_traits::placeable_acquire_rva).
    static constexpr unsigned char acquire_code[16]{0x48,0x89,0x74,0x24,0x18,0x48,0x89,0x7c,0x24,0x20,0x55,0x41,0x54,0x41,0x57,0x48};
    inline static std::atomic<bool> enabled{true};   // build/no-mine-sensor-override: off (the v1526 near/natural/restick path)
    inline static std::atomic<std::uint64_t> calls{},overrides{},armed_count{},refused_record{},faults{},took_seq{};
    static void arm(const mine_sensor::Arm& a) noexcept {std::lock_guard<std::mutex> l(m_);arm_=a;++armed_count;}
    static void disarm(std::uint64_t seq) noexcept {std::lock_guard<std::mutex> l(m_);if(arm_.seq==seq) arm_=mine_sensor::Arm{};}
    static bool armed_for(std::uint64_t seq) noexcept {std::lock_guard<std::mutex> l(m_);return seq && arm_.seq==seq;}
    static bool took(std::uint64_t seq) noexcept {return seq && took_seq.load(std::memory_order_relaxed)==seq;}   // the engine read our spot for it
    static bool installed() noexcept {return target_!=nullptr;}
#ifdef D2VR_TESTING
    inline static std::uint64_t test_now_ms{};   // tests: the clock the deadline is read against
    static void set_original_for_test(bool(*fn)(void*,unsigned char*,float*)) noexcept {original_=fn;}
#endif
#ifndef D2VR_TESTING
    static bool install(std::uintptr_t base,std::uintptr_t rva) noexcept {
        if(!base || !rva) return false;
        if(!target_) {
            unsigned char got[16]{};
            if(!guarded_copy(got,reinterpret_cast<const void*>(base+rva),16) || std::memcmp(got,acquire_code,16)) return false;
            void* t=reinterpret_cast<void*>(base+rva);
            if(MH_CreateHook(t,reinterpret_cast<void*>(&detour),reinterpret_cast<void**>(&original_))!=MH_OK) return false;
            target_=t;
        }
        const auto s=MH_EnableHook(target_);return s==MH_OK || s==MH_ERROR_ENABLED;
    }
#endif
    // The game's own call, then (while a throw for this component is pending) our spot: valid, skipping the range/cone check.
    static bool detour(void* comp,unsigned char* sensor,float* dist) noexcept {
        const bool r=original_?original_(comp,sensor,dist):false;
        calls.fetch_add(1,std::memory_order_relaxed);
        if(!enabled.load(std::memory_order_relaxed) || !sensor) return r;
        mine_sensor::Arm a;{std::lock_guard<std::mutex> l(m_);a=arm_;}
        if(!mine_sensor::applies(a,reinterpret_cast<std::uintptr_t>(comp),now_ms())) return r;
        const auto f=mine_sensor::fields(a);
        if(!guarded_write(sensor,&f,sizeof f) || (dist && !guarded_write(dist,&a.dist,sizeof a.dist))) {faults.fetch_add(1,std::memory_order_relaxed);return r;}
        overrides.fetch_add(1,std::memory_order_relaxed);took_seq.store(a.seq,std::memory_order_relaxed);
        return true;
    }
private:
    using Fn=bool(*)(void*,unsigned char*,float*);
    inline static void* target_{};inline static Fn original_{};
    inline static std::mutex m_;inline static mine_sensor::Arm arm_{};
    static std::uint64_t now_ms() noexcept;
    static bool guarded_copy(void* dst,const void* src,std::size_t n) noexcept;
    static bool guarded_write(void* dst,const void* src,std::size_t n) noexcept {return guarded_copy(dst,src,n);}
};
#ifndef D2VR_TESTING
inline std::uint64_t MineSensorOverride::now_ms() noexcept {return GetTickCount64();}
inline bool MineSensorOverride::guarded_copy(void* dst,const void* src,std::size_t n) noexcept {
    __try {std::memcpy(dst,src,n);return true;} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
}
#else
inline std::uint64_t MineSensorOverride::now_ms() noexcept {return test_now_ms;}
inline bool MineSensorOverride::guarded_copy(void* dst,const void* src,std::size_t n) noexcept {std::memcpy(dst,src,n);return true;}
#endif
}
