#pragma once
// v1572 (user 2026-11-30: "animations like executions are just frames"). Bent time (kill cam, power wheel, scripted slow motion) makes
// AdvanceFrame (0x59990) step the world 120 x max(WORLD, UNBENT) times a second, each step one whole 1/120 s of world time: at 0.1 the
// world moves 12 times a second while the headset shows 90 fresh frames. Bend Time (player unbent at 1.0) already runs the other way, a step
// every frame with world dt = scale x frame time, and v778 did the same for the wheel's decl. Here the step count always uses 1.0:
// the loop `movaps xmm7,xmm13; lea rax,[rbx+0x110]; mov ecx,2; { maxss xmm7,[rax]; rax+=0x50 }` at +0x454 reads the game's own 1.0f
// (the constant `movss xmm12,[rip+d]` at +0x41c loads) once: lea rax,[rip+d']; mov ecx,1. Average speeds are unchanged (GAME dt = n/120,
// WORLD dt = WORLD scale x n/120 - exactly Bend Time's arithmetic). Written from a detour of AdvanceFrame itself, on the thread that
// runs it, before its body: never torn while it runs. Knob build/slow-motion-ticks: the game's whole-tick slow motion.
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <windows.h>
#include "MinHook.h"

namespace d2vr {
class SlowMotionSteps {
public:
    static constexpr std::uintptr_t advance_rva=0x59990;
    static constexpr std::array<unsigned char,12> original{0x48,0x8d,0x83,0x10,0x01,0x00,0x00, 0xb9,0x02,0x00,0x00,0x00};
    static void install(std::uintptr_t image_base) noexcept {
        if(state_.load()!=0 || !image_base) return;
        base_=image_base;
        void* target=reinterpret_cast<void*>(image_base+advance_rva);
        if(!patch_site_ok() || MH_CreateHook(target,reinterpret_cast<void*>(&detour),reinterpret_cast<void**>(&original_))!=MH_OK) {state_.store(-1);return;}
        if(MH_EnableHook(target)!=MH_OK) {state_.store(-1);return;}
        state_.store(2);   // hooked, patch pending (first AdvanceFrame)
    }
    static void disable() noexcept {state_.store(-1);}
    static int state() noexcept {return state_.load();}   // 0 untouched, 2 hooked, 1 patched, -1 refused/disabled
private:
    using Advance=char(__fastcall*)(void*);
    static unsigned char* site() noexcept {return reinterpret_cast<unsigned char*>(base_+advance_rva+0x454);}
    // The loop's 12 bytes as shipped, and the 1.0f the function already loads at +0x41c (f3 44 0f 10 25 disp32).
    static bool patch_site_ok() noexcept {
        std::array<unsigned char,12> now{};std::array<unsigned char,9> one{};SIZE_T n{};const HANDLE p=GetCurrentProcess();
        if(!ReadProcessMemory(p,site(),now.data(),now.size(),&n) || n!=now.size() || now!=original) return false;
        if(!ReadProcessMemory(p,site()-0x38,one.data(),one.size(),&n) || n!=one.size()) return false;
        static constexpr unsigned char movss_xmm12[5]{0xf3,0x44,0x0f,0x10,0x25};
        if(std::memcmp(one.data(),movss_xmm12,5)!=0) return false;
        std::int32_t d;std::memcpy(&d,one.data()+5,4);one_=site()-0x38+9+d;
        float f{};return ReadProcessMemory(p,one_,&f,4,&n) && n==4 && f==1.f;
    }
    static void apply() noexcept {
        const std::int64_t d=one_-(site()+7);
        if(d<INT32_MIN || d>INT32_MAX) {state_.store(-1);return;}
        std::array<unsigned char,12> b{0x48,0x8d,0x05,0,0,0,0, 0xb9,0x01,0x00,0x00,0x00};   // lea rax,[rip+d]; mov ecx,1
        const auto d32=static_cast<std::int32_t>(d);std::memcpy(b.data()+3,&d32,4);
        SIZE_T n{};
        if(!WriteProcessMemory(GetCurrentProcess(),site(),b.data(),b.size(),&n) || n!=b.size()) {state_.store(-1);return;}
        FlushInstructionCache(GetCurrentProcess(),site(),b.size());state_.store(1);
    }
    static char __fastcall detour(void* manager) {
        if(state_.load(std::memory_order_relaxed)==2) apply();
        return original_(manager);
    }
    inline static std::atomic<int> state_{0};
    inline static std::uintptr_t base_{};
    inline static unsigned char* one_{};
    inline static Advance original_{};
};
}
