# Hip-place holster hint: inside-only fix (v1786b, 2026-12-20)

> **Superseded by v1788:** per developer feedback the hip hint was returned to the general
> approach/inside guard shared with the other hint places; the inside-only special case was
> removed. See [`HOLSTER-HINT-UNIFIED-GUARD-2026-12-20.md`](HOLSTER-HINT-UNIFIED-GUARD-2026-12-20.md).

Follow-up to [`HOLSTER-HINT-WHITE-CULPRIT-AND-PLAN-2026-12-20.md`](HOLSTER-HINT-WHITE-CULPRIT-AND-PLAN-2026-12-20.md).
The v1786 launcher hid the hint icons by default; this change fixes the icon itself so that when the
hint is enabled, a hip-place icon (reported on the gun hip; a gadget stowed at a hip uses the same
place) can only render at the hip and never as a floating white approach icon.

## Problem

The remaining white icon was the mod's gun hip hint in the **approach** state (`inside=false`): cream
ring, pale gun, 7 cm quad, alpha 0.35-0.70. The hip approach ring was 2.2 x 0.17 m = 0.374 m, its
draw-time band was 0.42 m hand / 0.32 m vertical / 0.95 m horizontal / min drop 0.40 m, and the hip
draw hint had no settle gate. A resting hand near a loaded hip, or a body/pelvis frame shifted by up
to 0.36 m, could therefore draw a white hip icon away from the hip (including forward of it, in the
lower view). v1785 tightened the bands and rejected the +0.36 m raised case, but the approach band
remained much looser than pouch/Heart, and the sim only had a raised **inside** case.

Pouch/Heart were reliable because their approach rings/bands are tighter (0.32 m / 0.28 m) and the
Heart wait for the hand to settle inside the pocket; the gun hip was the only hint that could be
drawn passively in a loose approach ring.

## Fix (simple, enforced twice)

All hip-place hints are now **inside-only**; belt-pouch (grenade/mine) and Heart/chest-pocket hints
are unchanged. The reported icon was the gun hip; a gadget stowed at a hip uses the same place and
gets the same inside-only rule.

1. `src/holster_hint.hpp`
   - Added `hip_place(p)` and `approach_scale_for(p)`: hips use scale **1.0** (inside the 0.17 m hip
     place only), pouch/Heart keep 2.2. `pick` now uses `r*approach_scale_for(p)`, so a hip hint is
     only selected when the hand is inside the hip radius (`inside=true`, full-strength gold icon).
   - Tightened the hip band from `{.40,1.15,0.,.95,.42,.32,.22,.19}` to
     `{.40,1.15,0.,.55,.20,.18,.20,.18}`: 0.20 m hand radius, 0.18 m vertical, 0.55 m horizontal
     body zone. The approach values mirror the inside values because a hip approach hint is not
     valid.
2. `src/game_xr.hpp::holster_layer`
   - Last-line protection: any hip hint with `inside=false` is rejected with trace reason
     `"approach"` and counted as `holster_hint_approach_rejected`, even if a stale/foreign hint is
     supplied. `build/legacy-holster` still bypasses it for A/B reproduction.
3. `src/dxgi_probe.cpp`
   - Reports `holster_hint_approach_rejected` in the full diagnostics status.

What this guarantees:

- `pick` cannot produce a pale approach hip hint: a hip hint is only created inside the 0.17 m place.
- `holster_layer` cannot draw a hip hint with `inside=false`.
- A drawn hip hint must pass `hint_near_hand` with **0.20 m / 0.18 m** and the **0.55 m** horizontal
  body zone, while `pick` only selected it with the hand inside 0.17 m.
- **Hand at the true hip:** a place shift >0.17 m no longer produces an inside pick, and the draw
  guard caps the icon at 0.20 m from the tracked hand / 0.18 m vertical. The reported white
  approach-at-rest / shifted-approach path is gone.
- **Absolute bound / residual:** the only absolute anchors are now the tracked hand and the body
  zone (drop 0.40-1.15 m, horizontal <=0.55 m, range 0.30-2.0 m). If a consistent body-solve error
  shifts the place and the player's hand follows the shifted place, the icon follows the hand and is
  bounded only by that body zone; the physical hip cannot be independently measured without a
  trusted hip anchor. A stale hint (<=150 ms) is still capped at 0.20 m from the hand; the hip
  fallback (`head - 0.62 m up + 0.20 m side`) is good to ~3-8 cm standing and can be worse in a
  deep crouch/bend.
- The hip icon appears (8 cm gold) once the hand is inside the hip place, for both the empty-hand
  loaded-hip draw and the gun-in-hand stow. Draw/holster/stow mechanics do not use the hint; they
  are unchanged.
- Belt-pouch and Heart approach hints still draw at their own places; hip places lost their
  approach ring.

## Verification

Targeted checks run on Linux:

- `tests/holster_hint_check.cpp` (host g++ and Windows harness, clang-cl `/W4 /WX`): **pass**. New
  cases: hip pick at 0.18-0.36 m returns nothing; hip inside at 0.16 m returns full strength;
  pouch/Heart approach still selected; gadget-at-hip approach returns nothing and gadget-at-hip
  inside works; raised/forward hip rejects; 0.20 m / 0.18 m / 0.55 m hip margins.
- `tests/holster_rig_check.cpp`: **pass**.
- `tests/slot_icon_check.cpp` (host g++): **pass** (icon composition untouched).
- `tests/presenter_hitch_check.py`: **pass**; updated pins for `hip_place`, `approach_scale_for`,
  the `approach` draw rejection and `holster_hint_approach_rejected`.
- `tests/holster_icon_xr_check.cpp` (real `GameXr` + simulated OpenXR, real extracted game art,
  clang-cl `/W4 /WX`, wine): **pass**:

  ```
  fixed: hip drawn; stale zone rejected; 0.083 m near-eye range rejected; 0.34 m close front hand
    rejected; 0.36 m raised yellow inside hint rejected; 0.72 m front hand rejected;
    white approach hip and +0.21 m forward inside hip rejected;
    pouch/Heart approach hints drawn; bad art slot_art_rejected=2 layers=4 rejected=9
  legacy: front icon -> hip; near-eye 0.083 m ~51.7 deg; close 0.34 m and raised 0.36 m yellow drawn;
    stale crouch drawn; white approach hip drawn; bad art draw layers=10 slot_art_rejected=0
  PASS
  ```

  The white approach hip hint (inside=false at the hip, hand at the hip) is now rejected with trace
  `inside:0, why:"approach"`; a +0.21 m forward inside hip is rejected at the 0.20 m hand margin.
  Pouch and Heart approach hints (0.07 m quads, hand 0.20 m from the hint) still draw and trace
  `inside:0, drawn:1, why:"ok"`.
- `tests/menu_chain_xr_check.cpp` (GameXr regression): **pass**.
- Full `src/dxgi_probe.cpp` compile + link with clang-cl 23.1.3/xwin/lld at `/W0`:
  **success** (`build/d2vr_render_probe_arm_v1787.dll`, sha256
  `166b99260f707cc49093bbd1e3f6790a6f6d2ad350c0a44defd348889a991acf`). The repository harness at `/W4 /WX`
  still stops on the same pre-existing dirty-tree clang diagnostics as before (unrelated files:
  getenv deprecation, shadow declarations, `hand_weapon_contact.hpp` unused field, etc.); the
  changed GameXr/holster code compiles and runs under `/W4 /WX` in the GameXr sims.
- Not headset-tested.
- Packaged as the v1787 test release: `artifacts/d2vr-v1787-test-release.zip` (launcher v1787
  embeds the fixed DLL; wine `--check-package` installs `arm_v1787` and its sha256 matches). The
  launcher feature set is v1786's (`no-holster-hint` still defaults on; uncheck to test icons).

## UX note / how to see it

The v1786 launcher default **Hide holster hint icons** (`no-holster-hint`) still hides all hint
icons. To see the fixed hip icon, uncheck it (or ensure `build/no-holster-hint` is absent) and
restart VR; with icons enabled:

- empty left hand at a loaded left hip, or the gun in hand at the hip, inside the 0.17 m hip place
  -> gold 8 cm gun icon at the hip;
- approaching from farther away -> no white approach hip icon (by design);
- grenade/mine belt-pouch and Heart/chest-pocket hints keep their existing approach and inside
  behaviour; a gadget stowed at a hip is inside-only like the hip gun.

Do not leave `build/legacy-holster` or `build/legacy-hint-*` in the test home; `legacy-holster`
bypasses the draw-layer rejection (the GameXr A/B injects the old white hint and still draws it;
the real-pipeline `pick` remains inside-only for hips).

## Files

- `src/holster_hint.hpp` — inside-only hip pick, tightened hip band, `hip_place`/`approach_scale_for`.
- `src/game_xr.hpp` — draw-time hip approach rejection, counter, comments.
- `src/dxgi_probe.cpp` — `holster_hint_approach_rejected` status field.
- `tests/holster_hint_check.cpp`, `tests/holster_icon_xr_check.cpp`, `tests/presenter_hitch_check.py`.
