"""Regression pins for the holster-hint guard and the remaining native-stereo hitch fixes.

The user identified the one-frame world artifact as the hip weapon placement icon (the holster
hint quad, not a spacewarp/AFW frame or the fog history). The hint is a 7-8 cm quad on a body
place; a bad pelvis/root frame or a stale recenter/calibration mapping can put it in the near
field, where the 128 px icon covers the view. holster_layer now drops that frame and counts it.

v1784: the hip icon is a mod-only slot icon (the game has no gun-at-hip icon), so it can only come
from holster_layer. The controls thread's place, the Setup's place and publish_hints now all use
the pelvis/chest the body is DRAWN with (the solve-frame pelvis could differ by a body-root step,
360 mm on a walking frame); a Setup/publish disagreement over 150 mm or a mapping older than 120 ms
is dropped, and holster_layer requires the icon to be near the tracked hand using the place and
inside its body-place band (not eye-level/in front). Slot icons also reject wrong/opaque game art
or a full-frame blueprint instead of showing foreign content. The old root-follow pair compared
the live root with itself (always 0); the real solve->upload step is now reported.

v1788: the hip hint uses the same general approach/inside guard as the other hint places; there
is no hip-specific inside-only pick, band, rejection or counter. Hip and pouch share the same
pelvis band (0.32 m / 0.28 m approach, 0.17 m / 0.15 m inside, 0.95 m horizontal, min drop 0.35 m);
the Heart keeps its chest height band. The same near-hand/body-zone guards reject a 0.36 m
root-step/misplacement frame.

v1789: the remaining hip-specific trigger is addressed: the empty-hand loaded-hip draw hint no
longer fires from the un-settled v1533 direct clause. It now uses the same Settle discipline as
the Heart pocket (hand inside the hip radius, slow, 150 ms), resets on a load/death with the rig,
and is gated by empty_hip_draw_ready(own_full,hip_settled). The gun-in-hand stow hint is not
settle-gated.

The wheel-close hitch had two mod-side candidates: the prompt/hand-wheel art shaders were first
compiled on the render thread in gameplay, and the own-device GPU priority put the mod's copies
and runtime End work ahead of the game in native stereo, where a missed refresh lets SteamVR
synthesise a frame. The menu thread now warms both UI-art shaders, and the priority is limited
to frame generation.
"""
from pathlib import Path

root = Path(__file__).resolve().parents[1]
probe = (root / 'src' / 'dxgi_probe.cpp').read_text(encoding='utf-8')
game_xr = (root / 'src' / 'game_xr.hpp').read_text(encoding='utf-8')
hint = (root / 'src' / 'holster_hint.hpp').read_text(encoding='utf-8')
native_art = (root / 'src' / 'native_eye_art.hpp').read_text(encoding='utf-8')
note_art = (root / 'src' / 'note_eye_art.hpp').read_text(encoding='utf-8')
build = (root / 'tools' / 'build-msvc.cmd').read_text(encoding='utf-8')


def between(text, start, end):
    a = text.index(start)
    return text[a:text.index(end, a)]


# Holster hint guard: pure geometry rule + rendered-layer wiring + session status.
assert 'inline bool hint_in_view_range(' in hint
assert 'hint_min_eye_m=0.30,hint_max_eye_m=2.0' in hint
assert 'max_hand_inside' in hint and 'h.inside?band.max_hand_inside:band.max_hand' in hint
layer = between(game_xr, 'std::optional<XrCompositionLayerQuad> holster_layer(', 'void ensure_slot_icons()')
assert 'holster_hint::hint_in_view_range(hint_centre,head)' in layer
assert '++holster_hint_rejected' in layer
assert 'hint_root_shift_rejected' in probe and 'hint_root_rejected' in probe
assert 'holster_hint_pose_epoch_!=pose_epoch()' in layer
assert 'holster_hint_reference_epoch_!=reference_epoch()' in layer
assert 'holster_hint_pose_epoch_=pose_epoch()' in game_xr and 'holster_hint_reference_epoch_=reference_epoch()' in game_xr
assert 'holster_hint_rejected' in probe and 'holster_hint_closest_mm' in probe
assert 'hint_in_body_zone' in hint and 'hint_near_hand' in hint
assert 'hip_place' not in hint and 'approach_scale_for' not in hint and 'r*approach_scale;' in hint
assert 'case HolsterPlace::hip_left: case HolsterPlace::hip_right:' in hint
assert 'case HolsterPlace::pouch_left: case HolsterPlace::pouch_right: return {.35,1.15,0.,.95,.32,.28,.17,.15};' in hint
assert 'empty_hip_draw_ready(' in hint
assert 'holster_hint::hint_near_hand(*hint,hand)' in layer
assert 'holster_hint::hint_in_body_zone(*hint,head)' in layer
assert 'holster_hint_zone_rejected' in game_xr and 'holster_hint_hand_rejected' in game_xr
assert 'holster_hint_approach_rejected' not in layer and 'holster_hint_approach_rejected' not in game_xr
assert 'holster_hint_approach_rejected' not in probe
assert 'holster_hint_untracked_rejected' in game_xr and 'holster_hint_trace_json' in game_xr
assert 'slot_icon::art_expected(' in game_xr and 'slot_compose_rejected' in game_xr
assert 'hint_pel=full_body.upload_pelvis_in(hint_live)' in probe
assert 'hint_unstable_dropped' in probe and 'hint_setup_stale' in probe
assert 'pocket_settle[h].update' in probe and 'hip_settle[h].update' in probe
assert 'empty_hip_draw_ready(own_full,hip_settled)' in probe
assert 'pocket_settle={};hip_settle={};' in probe
assert 'kind==K::empty && full && p==' not in probe   # v1789: no un-settled empty-hand hip direct clause

# v1784 GameXr + simulated-OpenXR check for the holster layer's draw-time guard and slot content validation.
assert 'holster_icon_xr_check' in build
assert 'inline static bool legacy_holster_icon=false;' in game_xr
assert 'if(!legacy_holster_icon && !holster_hint::hint_in_view_range' in game_xr
assert 'if(!legacy_holster_icon && (holster_hint_pose_epoch_' in game_xr
assert 'd2vr::GameXr::legacy_holster_icon=fs::exists(root/L"build"/L"legacy-holster")' in probe

# Prompt/reticle and hand-wheel ring shaders: device-free warm entries called by the menu thread.
for name, art in (('NativeEyeArt', native_art), ('NoteEyeArt', note_art)):
    assert 'static const char* shader_source() noexcept' in art
    assert 'static void warm_cache() noexcept' in art
    assert f'd2vr::{name}::warm_cache()' in probe

# Own-device GPU priority is for frame generation only; native stereo must not preempt the game's GPU queue.
assert 'const bool frame_generation=spacewarp_knob || fs::exists(root/L"build"/L"alternate-eye")' in probe
assert 'd2vr::XrOwnDevice::gpu_priority=!fs::exists(root/L"build"/L"no-own-gpu-priority")' in probe
assert 'fs::exists(root/L"build"/L"own-gpu-priority")' in probe

assert 'python tests\\presenter_hitch_check.py' in build

print('presenter_hitch_check passed')
