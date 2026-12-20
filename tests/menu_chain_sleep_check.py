"""Regression pins for the v1784 menu-chain freeze fix (post-1739 wheel freeze).

Root cause: the v1693 3 s timer slept the menu-only swapchains (settings panel, controls card, menu panel
surface). A wheel open sets gameplay=false -> menus_idle=false in prepare_overlays, waking all three even
though the wheel never acquires them; the first gameplay frame 3 s later destroyed them, stalling ~790 ms
in drain-after-destroy. Default is now: no pre-emptive timer, menu chains stay live, and only a real
XR_ERROR_LIMIT_REACHED create refusal retires ONE idle menu-only chain and retries once. build/menu-sleep
restores the old timer for A/B / pool modes.
"""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
game_xr = (root / 'src' / 'game_xr.hpp').read_text(encoding='utf-8')
probe = (root / 'src' / 'dxgi_probe.cpp').read_text(encoding='utf-8')
policy = (root / 'src' / 'menu_chain_policy.hpp').read_text(encoding='utf-8')
simxr = (root / 'src' / 'simulated_xr.hpp').read_text(encoding='utf-8')
build = (root / 'tools' / 'build-msvc.cmd').read_text(encoding='utf-8')


def between(text, start, end):
    a = text.index(start)
    return text[a:text.index(end, a)]


# Policy header + pure check are wired.
assert 'namespace d2vr::menu_chain' in policy
for name in ('needed(', 'timer_sleep_due(', 'give_way_allowed(', 'wake_on_frame('):
    assert name in policy, name
assert '"menu_chain_policy.hpp"' in game_xr
assert 'tests\\menu_chain_policy_check.cpp' in build
assert 'menu_chain_policy_check.exe' in build
# Real GameXr + simulated OpenXR wheel/limit A/B check.
assert 'menu_chain_xr_check' in build
assert 'live_chain_limit' in simxr and 'chain_limit_refusals' in simxr

# Default is no pre-emptive timer; build/menu-sleep restores the old behavior for A/B only.
assert 'inline static bool menu_chain_sleep=false;' in game_xr
assert 'd2vr::GameXr::menu_chain_sleep=fs::exists(root/L"build"/L"menu-sleep")' in probe

# The timer path is gated by the knob AND the policy; the default path skips sleeping entirely.
sleep = between(game_xr, 'void sleep_menu_chains_(bool menus_idle)', 'bool asleep_(')
assert 'if(!menu_chain_sleep) continue;' in sleep
assert 'timer_sleep_due(menu_chain_sleep,menus_idle,now,d.used,d.woke,chain_in_flight_(*d.chain))' in sleep
assert 'wake_on_frame(menu_chain_sleep,menus_idle,d.kind,need)' in sleep
assert 'menu_chain_need_()' in sleep
assert 'dormant_sleep_failures_' in sleep
assert 'Destroy idle ' in sleep

# A failed destroy must not mark the chain asleep / clear the handle (old bug: the state update sat outside the try).
assert 'try {\n                drain_gpu_for_surface();\n                destroy_overlay_chain(*d.chain,(std::string("Destroy idle ")+d.name).c_str());\n                *d.chain=XR_NULL_HANDLE;d.asleep=true;++dormant_sleeps_;' in sleep
assert sleep.index('destroy_overlay_chain(*d.chain') < sleep.index('*d.chain=XR_NULL_HANDLE;d.asleep=true;++dormant_sleeps_')

# On-demand give-way on a real swapchain-limit refusal: retire one idle menu chain and retry once.
assert 'give_way_idle_menu_chain_(const XrSwapchain& creating,const char* for_name)' in game_xr
assert 'give_way_allowed(d.kind,need' in game_xr
assert 'XR_ERROR_LIMIT_REACHED && present_thread_id_set_ && std::this_thread::get_id()==present_thread_id_ && !frame_open_ && give_way_idle_menu_chain_(chain,name)' in game_xr
create = between(game_xr, 'void create_overlay_chain(', 'void destroy_overlay_chain(')
assert create.count('attempt();') == 2, 'create is attempted once, then retried once after give-way'
assert 'menu_give_way_retry_failures_' in create
assert 'pool_give_way_for_create_(name)' in create
assert 'menu_give_ways_' in game_xr and 'menu_give_way_failures_' in game_xr and 'menu_give_way_ms_max_' in game_xr

# Need/wake uses the frame's actual surfaces (world_scene, settings, guide), not the wheel's logic mask.
assert 'world_scene_live_=world_scene;' in game_xr
assert 'world_scene_live_,legacy_hold_y_settings,settings_enabled_' in game_xr
assert 'prepare_overlays(gameplay && world_scene && !settings_.open() && !settings_.gameplay_panel_open() && !guide_open_.load());' in game_xr

# Always-on status ledger (old menu_sleeps only lived in slot_json_).
assert 'menu_chains_json_()' in game_xr
assert ',\\"menu_chains\\":' in probe
for key in ('timer_sleep', 'sleeps', 'give_ways', 'give_way_retry_failures', 'asleep', 'used_age_ms', 'overlay_chains', 'gen_stores'):
    assert key in game_xr, key

print('menu_chain_sleep_check passed')
