#pragma once
// Track T item B (docs/native-gadget-hand-aim.md): mines / spring razors are placed where the LEFT hand aims. MinHook on the two
// player-sensor job bodies (each carries its own profile string, so the RVAs are identified by the exe itself):
//   exe+0x3C1E40 arkCpntPlayerSensorPlacement::UpdateQueryPhysics (string at exe+0x1B41768): one ray, start = *( [s+0x40]+0xd8 ) float3
//        (0x417820 returns rcx+0xd8), direction = float3 at [s+0x48]+0x2c, length [s+0x58] (call to the ray 0x95130: r8 start, r9 direction).
//   exe+0x3CEC30 arkCpntPlayerSensorThrowHit::UpdateQueryPhysics (string at exe+0x1B42C48): origin = entity+0x300, horizontal direction
//        from entity+0x30c (x,y normalised, z forced 0), entity = [s+0x10]; its ray start is the same *([s+0x40]+0xd8).
// While the hand pose is fresh the hook writes the hand's origin / forward into those fields, runs the native sensor and puts the
// fields back (game thread, same call). No fresh pose, a bad pointer or a prologue mismatch leaves the native sensor untouched.
#include "seh_copy.hpp"
#include <windows.h>
#if __has_include(<MinHook.h>)
#include <MinHook.h>
#else
typedef enum MH_STATUS {MH_UNKNOWN=-1,MH_OK=0,MH_ERROR_ALREADY_INITIALIZED,MH_ERROR_NOT_INITIALIZED,MH_ERROR_ALREADY_CREATED,MH_ERROR_NOT_CREATED,
    MH_ERROR_ENABLED,MH_ERROR_DISABLED,MH_ERROR_NOT_EXECUTABLE,MH_ERROR_UNSUPPORTED_FUNCTION,MH_ERROR_MEMORY_ALLOC,MH_ERROR_MEMORY_PROTECT,
    MH_ERROR_MODULE_NOT_FOUND,MH_ERROR_FUNCTION_NOT_FOUND} MH_STATUS;
extern "C" MH_STATUS WINAPI MH_CreateHook(LPVOID,LPVOID,LPVOID*);
extern "C" MH_STATUS WINAPI MH_EnableHook(LPVOID);
extern "C" MH_STATUS WINAPI MH_DisableHook(LPVOID);
#endif
#include "gadget_aim.hpp"
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <optional>

namespace d2vr {
class NativeGadgetAim {
public:
    static constexpr std::uintptr_t placement_rva=0x3c1e40,throw_hit_rva=0x3cec30;
    // v1516 (docs/doto-research/2026-11-27-R10-mine-placement.md): the Placement sensor's RESULT is processed in a later job, exe+0x3C1760 (DOTO
    // +0x400360; same entry bytes; rcx = the sensor, enable byte +0x38, it clears and sets the valid byte +0x60), which reads the ray start
    // *([s+0x40]+0xd8), direction [s+0x48]+0x2c and length [s+0x58] AGAIN: after the issue hook had put them back, its clearance sweep ran from
    // the landing toward the player's real head (D2: and a second world ray from it). Every refused thrown mine in the v1515 / v145815 logs was a
    // short throw (flight 120-200 ms; every accepted one 280 ms or more): the stand-in in flight and the throwing arm sit on that line then. While
    // a throw override is active the processor gets the same ray as the issue. build/no-mine-check-swap = the processor untouched.
    static constexpr std::uintptr_t placement_result_rva=0x3c1760;
    inline static std::atomic<std::uint64_t> placement_calls{},placement_swapped{},throw_calls{},throw_swapped{},stale{},bad_pointer{},restore_skipped{},palm_placements{};
    inline static std::atomic<std::uint64_t> override_placements{},override_throw_hits{},result_calls{},result_swapped{},thrown_skips{};   // thrown_skips: a throw's swapped field the engine rewrote during the call
    inline static std::atomic<bool> result_swap_on{true};
    // The Placement sensor's verdict as last processed (read live, game memory): valid byte +0x60, hit +0x64, normal +0x70 (v1516 diagnostics and the
    // thrown mine's press: a press while the result is invalid is consumed with nothing placed).
    struct SensorState {bool have{},valid{};std::array<float,3> hit{},normal{};};
    static SensorState placement_state() noexcept {
        SensorState s{};const auto p=last_placement_sensor_.load(std::memory_order_relaxed);if(!p) return s;
        unsigned char v{};std::array<float,3> h{},n{};
        if(rd(p+0x60,v) && rd(p+0x64,h) && rd(p+0x70,n)) {s.have=true;s.valid=v!=0;s.hit=h;s.normal=n;}
        return s;
    }
    static void publish(const GadgetAimPose& pose) noexcept {std::lock_guard<std::mutex> l(mutex_);pose_=pose;}
    // Task 7: a thrown mine: for throw_override_ms both sensors use this ray instead of the hand's own pose (kept apart from pose_, which the probe
    // republishes every frame).
    static void set_throw_override(const ThrowAimOverride& o) noexcept {std::lock_guard<std::mutex> l(mutex_);override_=o;}
    // v1523: the engine's eye as the Placement sensor began its ray (the start field before our swap), fresh 500 ms (the near spot's cone)
    static std::optional<std::array<float,3>> engine_eye() noexcept {std::lock_guard<std::mutex> l(mutex_);
        if(!eye_tick_ || GetTickCount64()-eye_tick_>500) return std::nullopt;return eye_;}
    inline static std::array<float,3> eye_{};inline static std::uint64_t eye_tick_{};
    static bool installed() noexcept {return targets_[0]!=nullptr;}
    static bool install(std::uintptr_t base) noexcept {
        if(!base) return false;
        if(!targets_[0]) {
            static const unsigned char want[2][16]{
                {0x40,0x57,0x48,0x83,0xec,0x40,0x80,0x79,0x38,0x00,0x48,0x8b,0xf9,0x74,0x65,0x48},
                {0x48,0x8b,0xc4,0x55,0x48,0x81,0xec,0x50,0x01,0x00,0x00,0x80,0x79,0x38,0x00,0x48}};
            const std::uintptr_t rvas[2]{placement_rva,throw_hit_rva};
            for(unsigned i=0;i<2;++i) {
                unsigned char got[16]{};
                __try {d2vr::seh_memcpy(got,reinterpret_cast<const void*>(base+rvas[i]),16);} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
                if(std::memcmp(got,want[i],16)) return false;
            }
            void* t[2]{reinterpret_cast<void*>(base+placement_rva),reinterpret_cast<void*>(base+throw_hit_rva)};
            if(MH_CreateHook(t[0],reinterpret_cast<void*>(&placement_hook),reinterpret_cast<void**>(&original_[0]))!=MH_OK) return false;
            if(MH_CreateHook(t[1],reinterpret_cast<void*>(&throw_hook),reinterpret_cast<void**>(&original_[1]))!=MH_OK) return false;
            targets_[0]=t[0];targets_[1]=t[1];
            {   // v1516: the result processor, only with its own entry bytes (identical in both games); without it the two sensor hooks still run
                static const unsigned char want_result[16]{0x48,0x8b,0xc4,0x55,0x53,0x56,0x57,0x41,0x54,0x41,0x55,0x41,0x56,0x41,0x57,0x48};
                unsigned char got[16]{};bool readable=true;
                __try {d2vr::seh_memcpy(got,reinterpret_cast<const void*>(base+placement_result_rva),16);} __except(EXCEPTION_EXECUTE_HANDLER) {readable=false;}
                void* r=reinterpret_cast<void*>(base+placement_result_rva);
                if(readable && !std::memcmp(got,want_result,16) && MH_CreateHook(r,reinterpret_cast<void*>(&result_hook),reinterpret_cast<void**>(&result_original_))==MH_OK) result_target_=r;
            }
        }
        bool ok=true;
        for(void* t:targets_) {const auto s=MH_EnableHook(t);ok=ok && (s==MH_OK || s==MH_ERROR_ENABLED);}
        if(result_target_) MH_EnableHook(result_target_);
        return ok;
    }
    static void disable() noexcept {for(void* t:targets_) if(t) MH_DisableHook(t);if(result_target_) MH_DisableHook(result_target_);}
    static bool result_hooked() noexcept {return result_target_!=nullptr;}
private:
    using Fn=std::uintptr_t (__fastcall *)(void*);
    inline static void* targets_[2]{};inline static Fn original_[2]{};
    inline static void* result_target_{};inline static Fn result_original_{};inline static std::atomic<std::uintptr_t> last_placement_sensor_{};
    inline static std::mutex mutex_;inline static GadgetAimPose pose_{};inline static ThrowAimOverride override_{};
    template<class T> static bool rd(std::uintptr_t at,T& out) noexcept {
        __try {d2vr::seh_memcpy(&out,reinterpret_cast<const void*>(at),sizeof(T));return true;} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
    }
    static float* f3(std::uintptr_t at) noexcept {float probe[3];return at>0x10000 && rd(at,probe)?reinterpret_cast<float*>(at):nullptr;}
    static bool pointer_field(std::uintptr_t object,std::uintptr_t offset,std::uintptr_t& out) noexcept {return rd(object+offset,out) && out>0x10000;}
    // Resolves the fields the sensor reads; null = not resolvable (the sensor then runs untouched).
    static void resolve(std::uintptr_t sensor,bool placement,float*& start,float*& dir,float*& origin) noexcept {
        std::uintptr_t s40{},p{};
        start=dir=origin=nullptr;
        if(pointer_field(sensor,0x40,s40)) start=f3(s40+0xd8);
        if(placement) {if(pointer_field(sensor,0x48,p)) dir=f3(p+0x2c);}
        else if(pointer_field(sensor,0x10,p)) {origin=f3(p+0x300);dir=f3(p+0x30c);}
    }
    static std::uintptr_t run(unsigned which,void* sensor) {
        const bool placement=which==0;
        ++(placement?placement_calls:throw_calls);
        unsigned char enabled{};   // the sensor's own enable byte (+0x38, tested first by both bodies): idle sensors run every frame and are left alone
        if(!rd(reinterpret_cast<std::uintptr_t>(sensor)+0x38,enabled) || !enabled) return original_[which](sensor);
        if(placement) last_placement_sensor_.store(reinterpret_cast<std::uintptr_t>(sensor),std::memory_order_relaxed);   // v1516: placement_state()
        GadgetAimPose pose{};bool thrown=false;
        {std::lock_guard<std::mutex> l(mutex_);pose=pose_;const auto now=GetTickCount64();if(override_.active(now)) {pose=throw_override_pose(override_,now);thrown=true;}}
        if(!gadget_aim_fresh(pose,GetTickCount64()) || !gadget_aim_wanted(pose,placement)) {++stale;return original_[which](sensor);}
        float *start{},*dir{},*origin{};
        resolve(reinterpret_cast<std::uintptr_t>(sensor),placement,start,dir,origin);
        if(!start || !dir || (!placement && !origin)) {++bad_pointer;return original_[which](sensor);}
        if(placement) {std::lock_guard<std::mutex> l(mutex_);eye_={start[0],start[1],start[2]};eye_tick_=GetTickCount64();}   // v1523: engine_eye()
        if(placement && thrown) throw_eye_line(pose,{start[0],start[1],start[2]});   // 2026-11-28: the field holds the engine's eye here
        // A mine's palm ray (place_length > 0) also shortens the ray: the length is the float at sensor+0x58 (movss xmm0,[rdi+0x58] at
        // 0x3C1E68, the ray call's distance argument), swapped and put back like the float3 fields.
        const bool palm=placement && pose.place_length>0;
        float* length=palm?reinterpret_cast<float*>(reinterpret_cast<std::uintptr_t>(sensor)+0x58):nullptr;
        float saved_length{};if(length && !rd(reinterpret_cast<std::uintptr_t>(length),saved_length)) length=nullptr;
        FieldSwap swap;
        swap.put(start,palm?pose.place_origin:pose.origin);
        swap.put(dir,palm?pose.place_dir:pose.forward,!placement && !pose.throw_free_z);   // ThrowHit keeps its own z unless a throw override (Task 7) supplies one
        if(origin) swap.put(origin,pose.origin);
        if(length) *length=pose.place_length;
        ++(placement?placement_swapped:throw_swapped);
        if(palm) ++palm_placements;
        if(thrown) ++(placement?override_placements:override_throw_hits);
        const auto result=original_[which](sensor);
        if(length && *length==pose.place_length) *length=saved_length;
        swap.restore();   // a field the engine rewrote during the call keeps its value
        if(const auto skipped=swap.skipped()) {restore_skipped+=skipped;if(placement && thrown) thrown_skips+=skipped;}
        return result;
    }
    // v1516: the result processor with the throw override's ray (start, direction, length), put back after it as the issue hook does.
    static std::uintptr_t run_result(void* sensor) {
        ++result_calls;
        unsigned char enabled{};
        if(!result_swap_on.load(std::memory_order_relaxed) || !rd(reinterpret_cast<std::uintptr_t>(sensor)+0x38,enabled) || !enabled) return result_original_(sensor);
        GadgetAimPose pose{};bool thrown=false;
        {std::lock_guard<std::mutex> l(mutex_);const auto now=GetTickCount64();if(override_.active(now)) {pose=throw_override_pose(override_,now);thrown=true;}}
        if(!thrown || !(pose.place_length>0)) return result_original_(sensor);
        float *start{},*dir{},*origin{};
        resolve(reinterpret_cast<std::uintptr_t>(sensor),true,start,dir,origin);
        if(!start || !dir) return result_original_(sensor);
        throw_eye_line(pose,{start[0],start[1],start[2]});   // 2026-11-28: the engine's start (its eye) as the issue hook restored it
        float* length=reinterpret_cast<float*>(reinterpret_cast<std::uintptr_t>(sensor)+0x58);
        float saved_length{};if(!rd(reinterpret_cast<std::uintptr_t>(length),saved_length)) length=nullptr;
        FieldSwap swap;swap.put(start,pose.place_origin);swap.put(dir,pose.place_dir);
        if(length) *length=pose.place_length;
        ++result_swapped;
        const auto result=result_original_(sensor);
        if(length && *length==pose.place_length) *length=saved_length;
        swap.restore();
        if(const auto skipped=swap.skipped()) {restore_skipped+=skipped;thrown_skips+=skipped;}
        return result;
    }
    static std::uintptr_t __fastcall placement_hook(void* sensor) {return run(0,sensor);}
    static std::uintptr_t __fastcall throw_hook(void* sensor) {return run(1,sensor);}
    static std::uintptr_t __fastcall result_hook(void* sensor) {return run_result(sensor);}
};
} // namespace d2vr
