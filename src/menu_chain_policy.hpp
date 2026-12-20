#pragma once
// v1784: menu-chain lifetime policy for the swapchain limit (src/game_xr.hpp).
//
// The v1693 3 s pre-emptive sleep of menu-only chains (settings panel, controls card, menu panel surface) caused the
// post-1739 freezes: a wheel open sets gameplay=false -> menus_idle=false, which woke and recreated all three chains even
// though the wheel never acquired them; 3 s later the first gameplay frame destroyed them (drain-after-destroy ~790 ms).
// The sleep is now opt-in (`build/menu-sleep`) for A/B/pool modes; the default keeps the chains alive and, only when a
// runtime actually refuses a create with XR_ERROR_LIMIT_REACHED, retires one idle menu-only chain and retries once.
#include <cstdint>

namespace d2vr::menu_chain {
enum class Kind : unsigned {settings=0,controls=1,menu_band=2,count=3};
struct Need {
    bool settings_open{};
    bool gameplay_panel_open{};
    bool guide_open{};
    bool world_scene{};
    bool legacy_hold_y_settings{};
    bool settings_enabled{};
};
// Which of the three menu-only surfaces is actually needed by this frame's state (not by the game logic mask).
inline bool needed(Kind k,const Need& n) noexcept {
    switch(k) {
        case Kind::settings: return n.settings_open || n.gameplay_panel_open || (n.legacy_hold_y_settings && n.settings_enabled);
        case Kind::controls: return n.guide_open;
        case Kind::menu_band: return !n.world_scene;
        default: return false;
    }
}
inline constexpr std::uint64_t idle_sleep_ms=3000;    // the v1693 timer; only with build/menu-sleep
inline constexpr std::uint64_t give_way_idle_ms=500;  // an on-demand give-way never takes a just-used or needed chain

// Timer mode (build/menu-sleep): old behavior. Due 3 s after max(last acquire, wake), even if the wake used nothing.
inline bool timer_sleep_due(bool timer_enabled,bool menus_idle,std::uint64_t now,std::uint64_t used,std::uint64_t woke,bool in_flight) noexcept {
    if(!timer_enabled || !menus_idle || in_flight) return false;
    const auto base=used>woke?used:woke;
    return now>=base && now-base>=idle_sleep_ms;
}
// Default wake policy: timer mode wakes every asleep menu chain whenever not menus_idle (old behavior, including the
// wheel); the default wakes a chain retired on demand only when its own surface is actually needed.
inline bool wake_on_frame(bool timer_enabled,bool menus_idle,Kind k,const Need& n) noexcept {
    return timer_enabled ? !menus_idle : needed(k,n);
}
// On-demand give-way after XR_ERROR_LIMIT_REACHED: retire an idle menu-only chain that this frame does not need, is not in
// flight, is not asleep, is not the chain being created, and was not acquired in the last give_way_idle_ms.
inline bool give_way_allowed(Kind k,const Need& n,bool target_same_chain,std::uint64_t now,std::uint64_t used,bool in_flight,bool asleep) noexcept {
    if(target_same_chain || in_flight || asleep || needed(k,n)) return false;
    if(used && now>=used && now-used<give_way_idle_ms) return false;
    return true;
}
} // namespace d2vr::menu_chain
