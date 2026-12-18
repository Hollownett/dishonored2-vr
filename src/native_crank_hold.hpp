#pragma once
// Hand-driven valves, engine side (crank-re.md "Follow-up"). While player state CRANK is active the mod holds Use (dxgi_probe, state stays);
// the game then advances the wheel at its fixed rate in arkStateCrankable_Up's update. This hooks that update (game thread): when CrankHand
// says "idle this frame" the active crankable's Midnight timeline is paused and the update is skipped (wheel anim + timeline frozen in sync);
// otherwise the original runs (D2 resumes the timeline itself; DOTO's update does not, so PlayMidnight runs on the first frame after a pause).
// Every read is SEH-guarded; any failure runs the original, so the worst case is today's behaviour.
#ifndef D2VR_TESTING
#include <windows.h>
#include <MinHook.h>
#endif
#include "crank_hand.hpp"
#include "game_profile.hpp"
#include "game_rig.hpp"
#include "native_takedown.hpp"
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>

namespace d2vr {
class NativeCrankHold {
public:
    // EXPERIMENTAL, OFF: the hand-driven gate paused the game's crankable update and stopped valves before full travel.
    // A valve is the native held-Use interaction: while CRANK is active the grip keeps Use held and the game turns it.
    inline static std::atomic<bool> enabled{false};
    inline static CrankHand hand;
    inline static std::atomic<std::uint64_t> pauses{},detour_fail{},resumes{};
    static bool installed() noexcept {return target_!=nullptr;}
#ifndef D2VR_TESTING
    static bool install(std::uintptr_t base) noexcept {
        namespace gt=game_traits;
        if(!base || target_) return target_!=nullptr;
        std::uintptr_t slot{};   // the vtable slot still points at the update we pin (a patched or different build refuses)
        if(!guarded_copy(&slot,reinterpret_cast<const void*>(base+gt::crank_up_vtable+0x18),sizeof slot) || slot!=base+gt::crank_hook_update_rva) return false;
        void* t=reinterpret_cast<void*>(base+gt::crank_hook_update_rva);
        if(MH_CreateHook(t,reinterpret_cast<void*>(&detour),reinterpret_cast<void**>(&original_))!=MH_OK) return false;
        base_=base;
        const auto s=MH_EnableHook(t);
        if(s!=MH_OK && s!=MH_ERROR_ENABLED) return false;
        target_=t;return true;
    }
#endif
    // XR thread, once per frame: publish the active crankable and feed the grip hand's pose. cranking = player state CRANK active and the grip held.
    template<class Read> static void frame(Read& read,std::uintptr_t base,std::uintptr_t machine,bool cranking,Vec3 hand_pos,const std::array<Vec3,3>& hand_basis,Vec3 player) {
        namespace gt=game_traits;
        const auto now=std::chrono::steady_clock::now();
        const double dt=last_.time_since_epoch().count()?std::min(.1,std::chrono::duration<double>(now-last_).count()):0.;last_=now;
        if(!enabled.load(std::memory_order_relaxed) || !target_ || !cranking) {clear();return;}
        const auto st=native_player_state_object(read,base,machine,gt::crank_state_id,gt::crank_state_vtable);
        if(!st) {clear();return;}
        const auto id=rig::value<std::uint32_t>(read,st+gt::crank_state_cache-8);const auto cr=rig::value<std::uintptr_t>(read,st+gt::crank_state_cache);
        if(!id || !cr || !rig::pointer(*cr) || rig::value<std::uint32_t>(read,*cr+k_identity)!=id) {clear();return;}
        const auto ent=rig::value<std::uintptr_t>(read,*cr+k_owner);
        float hub[3]{},axes[9]{};
        if(!ent || !rig::pointer(*ent) || !read(*ent+gt::entity_hub_offset,hub,sizeof hub) || !read(*ent+gt::entity_axis_offset,axes,sizeof axes)) {clear();return;}
        CrankHand::Input in;in.hand=hand_pos;in.basis=hand_basis;in.player=player;in.hub={hub[0],hub[1],hub[2]};
        for(unsigned i=0;i<3;++i) in.axes[i]={axes[i*3],axes[i*3+1],axes[i*3+2]};
        if(target_crankable_.load(std::memory_order_relaxed)!=*cr) hand.reset();
        target_crankable_.store(*cr,std::memory_order_relaxed);
        hand.feed(in,dt);
    }
    static void clear() noexcept {if(target_crankable_.exchange(0)) hand.reset();}
private:
    using Fn=std::uintptr_t(*)(void*,void*,void*,void*);
    static constexpr std::uintptr_t k_crankable=0x18,k_owner=0x10,k_identity=0x18;   // state -> crankable; crankable -> entity; crankable identity id
    inline static void* target_{};inline static Fn original_{};inline static std::uintptr_t base_{};
    inline static std::atomic<std::uintptr_t> target_crankable_{};
    inline static std::chrono::steady_clock::time_point last_{};
    inline static bool paused_{};inline static std::uintptr_t paused_for_{};inline static std::chrono::steady_clock::time_point game_last_{};
    static bool guarded_copy(void* dst,const void* src,std::size_t n) noexcept;
    // Reads for the detour. false = a read faulted.
    static bool crank_fields(std::uintptr_t cr,float& pos,unsigned char& reverse,std::uint32_t& handle) noexcept;
    static bool pause_timeline(std::uintptr_t cr,std::uint32_t handle,bool& paused_now) noexcept;
    static void play_midnight(std::uintptr_t cr,bool reverse) noexcept;
    static void resume_timeline(std::uintptr_t cr,std::uint32_t handle,bool reverse) noexcept;
    static std::uintptr_t detour(void* st,void* a,void* b,void* c) noexcept {
        namespace gt=game_traits;
        auto orig=[&]{return original_?original_(st,a,b,c):std::uintptr_t{};};
        std::uintptr_t cr{};
        if(!enabled.load(std::memory_order_relaxed) || !guarded_copy(&cr,static_cast<char*>(st)+k_crankable,sizeof cr) || !cr) return orig();
        if(cr!=target_crankable_.load(std::memory_order_relaxed)) {
            // Released (or left the crank) while our pause stood: the game runs this Up update once more with isCranking 0 and then
            // leaves it, so resume the timeline here or the linked door/gate stays frozen (review 2026-12-05).
            if(paused_ && paused_for_==cr) {paused_=false;float p{};unsigned char r{};std::uint32_t h{};
                if(crank_fields(cr,p,r,h) && h) {resume_timeline(cr,h,r!=0);resumes.fetch_add(1,std::memory_order_relaxed);}}
            return orig();
        }
        const auto now=std::chrono::steady_clock::now();
        const double dt=game_last_.time_since_epoch().count()?std::min(.1,std::chrono::duration<double>(now-game_last_).count()):0.;game_last_=now;
        float pos{};unsigned char reverse{};std::uint32_t handle{};
        if(!crank_fields(cr,pos,reverse,handle)) {detour_fail.fetch_add(1,std::memory_order_relaxed);return orig();}
        if(reverse && pos<=0.f) return orig();   // reversed at the floor: the game bounces to None; do not pause-loop
        if(!hand.run(dt)) {
            bool now_paused=false;
            if(handle && pause_timeline(cr,handle,now_paused)) {if(now_paused) {pauses.fetch_add(1,std::memory_order_relaxed);paused_=true;paused_for_=cr;}return 0;}
            if(!handle) return 0;   // no timeline: skipping the update alone freezes the wheel
            detour_fail.fetch_add(1,std::memory_order_relaxed);return orig();
        }
        if(paused_ && paused_for_==cr) {paused_=false;resumes.fetch_add(1,std::memory_order_relaxed);if(gt::crank_play_midnight_rva) play_midnight(cr,reverse!=0);}  // D2's Up resumes itself
        return orig();
    }
};
#ifndef D2VR_TESTING
inline bool NativeCrankHold::guarded_copy(void* dst,const void* src,std::size_t n) noexcept {
    __try {std::memcpy(dst,src,n);return true;} __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
}
inline bool NativeCrankHold::crank_fields(std::uintptr_t cr,float& pos,unsigned char& reverse,std::uint32_t& handle) noexcept {
    namespace gt=game_traits;
    return guarded_copy(&pos,reinterpret_cast<const void*>(cr+gt::crank_off_pos),sizeof pos) && guarded_copy(&reverse,reinterpret_cast<const void*>(cr+gt::crank_off_reverse),1) &&
        guarded_copy(&handle,reinterpret_cast<const void*>(cr+gt::crank_off_handle),sizeof handle);
}
// IsPaused / Pause on the midnight manager. paused_now: this call paused it (false = it already was).
inline bool NativeCrankHold::pause_timeline(std::uintptr_t cr,std::uint32_t handle,bool& paused_now) noexcept {
    namespace gt=game_traits;
    (void)cr;
    __try {
        std::uintptr_t game{};std::memcpy(&game,reinterpret_cast<const void*>(base_+0x39a5290),sizeof game);
        if(!game) return false;
        void* mgr=reinterpret_cast<void*>(game+gt::crank_midnight_mgr);
        const auto is_paused=reinterpret_cast<bool(*)(void*,std::uint32_t)>(base_+gt::crank_is_paused_rva);
        const auto pause=reinterpret_cast<void(*)(void*,std::uint32_t,std::uint32_t)>(base_+gt::crank_pause_rva);
        if(is_paused(mgr,handle)) {paused_now=false;return true;}
        pause(mgr,handle,0);paused_now=true;return true;
    } __except(EXCEPTION_EXECUTE_HANDLER) {return false;}
}
inline void NativeCrankHold::play_midnight(std::uintptr_t cr,bool reverse) noexcept {
    __try {reinterpret_cast<void(*)(void*,bool)>(base_+game_traits::crank_play_midnight_rva)(reinterpret_cast<void*>(cr),reverse);}
    __except(EXCEPTION_EXECUTE_HANDLER) {}
}
// Unpause a timeline this hook paused: D2 has the manager's Resume (crank-re.md), DOTO restarts it through PlayMidnight.
inline void NativeCrankHold::resume_timeline(std::uintptr_t cr,std::uint32_t handle,bool reverse) noexcept {
    namespace gt=game_traits;
    if(!gt::crank_resume_rva) {if(gt::crank_play_midnight_rva) play_midnight(cr,reverse);return;}
    __try {
        std::uintptr_t game{};std::memcpy(&game,reinterpret_cast<const void*>(base_+0x39a5290),sizeof game);
        if(!game) return;
        void* mgr=reinterpret_cast<void*>(game+gt::crank_midnight_mgr);
        if(reinterpret_cast<bool(*)(void*,std::uint32_t)>(base_+gt::crank_is_paused_rva)(mgr,handle))
            reinterpret_cast<void(*)(void*,std::uint32_t,std::uint32_t)>(base_+gt::crank_resume_rva)(mgr,handle,0);
    } __except(EXCEPTION_EXECUTE_HANDLER) {}
}
#else
inline bool NativeCrankHold::guarded_copy(void* dst,const void* src,std::size_t n) noexcept {std::memcpy(dst,src,n);return true;}
inline bool NativeCrankHold::crank_fields(std::uintptr_t,float&,unsigned char&,std::uint32_t&) noexcept {return false;}
inline bool NativeCrankHold::pause_timeline(std::uintptr_t,std::uint32_t,bool&) noexcept {return false;}
inline void NativeCrankHold::play_midnight(std::uintptr_t,bool) noexcept {}
inline void NativeCrankHold::resume_timeline(std::uintptr_t,std::uint32_t,bool) noexcept {}
#endif
}
