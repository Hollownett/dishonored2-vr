#pragma once
// v1768: the engine's frame-sync D3D11 Flush (ID3D11DeviceContext::Flush, vtable +0x378) is the conditional call at
// exe+0x3591FC inside the Present path 0x3591B0. The 16 bytes there are
//   mov rcx, [rip+0x2F7BCF5] (the context pointer at exe+0x32D4EF8) ; mov rdx, [rcx] ; call [rdx+0x378]
// This prototype replaces that call with a call to detour(). v1779: OFF BY DEFAULT. The 2026-12-16 D2 VD test with it on
// showed moving-object ghosting (the presenter was given the previous GPU image for one refresh); the user then ran with
// build/no-frame-flush-skip and reported the ghosting reduced a lot and performance at least as good. Opt in explicitly
// with build/frame-flush-skip (absent: untouched engine code); build/no-frame-flush-skip remains a hard off. The call
// site is patched on the Present thread after the engine's Flush for that frame has run, so no instruction in flight is
// rewritten. Live A/B: `flushskip on|off` (vr-command), re-read about once a second while opted in.
// Status: feedback_status_json() -> "frame_flush_skip" (installed, enabled, live, calls, skipped, state).
#include <windows.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include "game_profile.hpp"

namespace d2vr::frame_flush_skip {
using FlushFn = void (*)(void*);

inline constexpr std::uintptr_t call_rva = 0x3591fc;
inline constexpr std::uintptr_t context_global_rva = 0x32d4ef8;
inline constexpr bool supported = d2vr::game_traits::frame_flush_skip_supported;
inline constexpr std::size_t flush_vtable_byte = 0x378;
inline constexpr std::array<std::uint8_t, 16> original_bytes{
    0x48, 0x8b, 0x0d, 0xf5, 0xbc, 0xf7, 0x02, 0x48, 0x8b, 0x11, 0xff, 0x92, 0x78, 0x03, 0x00, 0x00};

inline std::atomic<bool> enabled{false}, live{false}, installed{false}, attempted{false};
inline std::atomic<unsigned> state{0};  // 0 not attempted, 1 installed, 2 call-site bytes differ, 3 protect failed
inline std::atomic<std::uintptr_t> context_slot{0};
inline std::atomic<std::uint64_t> calls{0}, skipped{0};

// The 16-byte replacement: mov rax, detour ; call rax ; four NOPs.
inline std::array<std::uint8_t, 16> make_call_site(std::uintptr_t detour_target) noexcept {
    std::array<std::uint8_t, 16> out{};
    out[0] = 0x48;
    out[1] = 0xb8;
    std::memcpy(&out[2], &detour_target, sizeof(detour_target));
    out[10] = 0xff;
    out[11] = 0xd0;
    for (std::size_t i = 12; i < out.size(); ++i) out[i] = 0x90;
    return out;
}

inline void call_original(void* context) noexcept {
    if (!context) return;
    auto* vtable = *reinterpret_cast<FlushFn**>(context);
    if (!vtable) return;
    const FlushFn flush = vtable[flush_vtable_byte / sizeof(void*)];
    if (flush) flush(context);
}

inline void detour() noexcept {
    calls.fetch_add(1, std::memory_order_relaxed);
    if (enabled.load(std::memory_order_relaxed) && live.load(std::memory_order_relaxed)) {
        skipped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    const auto slot = context_slot.load(std::memory_order_relaxed);
    if (!slot) return;
    call_original(*reinterpret_cast<void**>(slot));
}

inline bool install(std::uintptr_t base) noexcept {
    if (installed.load(std::memory_order_acquire)) return true;
    if (!supported) {
        state.store(4, std::memory_order_release);   // D2-only engine call site; see game_profile.hpp
        return false;
    }
    if (!base) return false;
    if (attempted.exchange(true, std::memory_order_acq_rel)) return false;
    auto* site = reinterpret_cast<std::uint8_t*>(base + call_rva);
    if (std::memcmp(site, original_bytes.data(), original_bytes.size()) != 0) {
        state.store(2, std::memory_order_release);
        return false;
    }
    const auto replacement = make_call_site(reinterpret_cast<std::uintptr_t>(&detour));
    DWORD old = 0;
    if (!VirtualProtect(site, original_bytes.size(), PAGE_EXECUTE_READWRITE, &old)) {
        state.store(3, std::memory_order_release);
        return false;
    }
    std::memcpy(site, replacement.data(), replacement.size());
    FlushInstructionCache(GetCurrentProcess(), site, original_bytes.size());
    DWORD ignored = 0;
    VirtualProtect(site, original_bytes.size(), old, &ignored);
    context_slot.store(base + context_global_rva, std::memory_order_release);
    installed.store(true, std::memory_order_release);
    state.store(1, std::memory_order_release);
    return true;
}

inline const char* state_name(unsigned value) noexcept {
    switch (value) {
    case 1: return "installed";
    case 2: return "call_site_bytes_differ";
    case 3: return "protect_failed";
    case 4: return "not_applicable";
    default: return "not_installed";
    }
}

inline std::string json() {
    std::ostringstream out;
    out << "{\"installed\":" << (installed.load(std::memory_order_acquire) ? "true" : "false")
        << ",\"supported\":" << (supported ? "true" : "false")
        << ",\"enabled\":" << (enabled.load(std::memory_order_relaxed) ? "true" : "false")
        << ",\"live\":" << (live.load(std::memory_order_relaxed) ? "true" : "false")
        << ",\"calls\":" << calls.load(std::memory_order_relaxed)
        << ",\"skipped\":" << skipped.load(std::memory_order_relaxed)
        << ",\"state\":\"" << state_name(state.load(std::memory_order_acquire)) << "\"}";
    return out.str();
}
}  // namespace d2vr::frame_flush_skip
