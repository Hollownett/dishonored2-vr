# Empty-hand loaded-hip hint: Heart-style Settle (v1789, 2026-12-20)

Follow-up to [`HOLSTER-HINT-UNIFIED-GUARD-2026-12-20.md`](HOLSTER-HINT-UNIFIED-GUARD-2026-12-20.md).
The v1788 change fixed the hip **guard**; this change addresses the remaining hip-specific
**trigger**.

## Remaining hip-specific trigger

The empty-hand loaded-hip draw hint was added in v1533 (2026-11-29, `423ebfb`) as a direct clause
in `holster_frame_update`:

```cpp
(kind==K::empty && full && p==(own?P::hip_right:P::hip_left))   // an empty hand at its loaded hip: draw it
```

It bypassed `holster_hint::usable` and had **no settle gate**. The Heart chest pocket got a
`Settle` gate in v1548 (same day) after the "Heart icon sometimes appears by itself" report; the
loaded-hip branch did not. Consequence: an empty hand resting or passing near the holstered gun
selected the hip hint immediately (radius 0.17 m, approach ring 0.374 m), which is why the gun hip
hint — and only the gun hip hint — could appear passively from mission start.

## Fix

- `src/holster_hint.hpp`: added `empty_hip_draw_ready(own_full, hip_settled)` (true only when the
  own hip is loaded and the hand has settled).
- `src/dxgi_probe.cpp::holster_frame_update`:
  - added a per-hand `hip_settle` `Settle` alongside `pocket_settle`, updated with the own hip
    centre and its 0.17 m radius;
  - the empty-hand own-hip branch now returns `empty_hip_draw_ready(own_full, hip_settled)` instead
    of the un-settled `full` clause;
  - `pocket_settle`/`hip_settle` moved to function scope and are reset on `holster_forget_epoch`
    (load/death) with the holster rig, so a mission load cannot inherit a settled hip.
- The `Settle` rule is the existing v1548 one: hand inside the radius, speed < 0.6 m/s, for 150 ms.
  A fast pass through the hip shows nothing; a settled empty hand at the loaded hip shows the gold
  8 cm icon (inside=true); the gun-in-hand stow hint is unchanged (approach/inside as before, no
  settle).
- Pouch and Heart behaviour is unchanged: Heart empty-hand already settles; pouches still require a
  stowed item.
- The guard from v1788 is unchanged: normal 2.2× ring for all places, hip and pouch share the
  pelvis band, no hip-specific guard/rejection/counter.

## Verification

- `tests/holster_hint_check.cpp` (host g++ and Windows harness, `/W4 /WX`): **pass**.
  - `Settle` at the hip: early (<150 ms) false, after the dwell true;
  - `empty_hip_draw_ready`: false when `own_full=false` or `hip_settled=false`, true only when both;
  - empty-hand hip `pick` returns the inside hint only with the settled gate; returns nothing with
    the gate false;
  - gun-in-hand approach `pick` still returns the pale approach hip hint (stow cue not settle-gated);
  - v1788 band/margin and pouch/Heart approach checks still pass.
- `tests/presenter_hitch_check.py`: **pass**; pins `empty_hip_draw_ready`, both `Settle` updates,
  the epoch reset, and that the old un-settled direct clause is gone.
- `tests/holster_icon_xr_check.cpp` (real `GameXr` + simulated OpenXR, real game art, `/W4 /WX`,
  wine): **pass**; draw-layer behaviour is unchanged from v1788.
- `tests/holster_rig_check.cpp`, `tests/slot_icon_check.cpp`, `tests/menu_chain_xr_check.cpp`:
  **pass**. Harness targeted run: **9 passed / 0 failed**.
- Full `src/dxgi_probe.cpp` compile + link with clang-cl 23.1.3/xwin/lld `/W0`: success
  (`build/d2vr_render_probe_arm_v1789.dll`, sha256
  `b22a82147015cc6f2faa5936769da431946e1b257972f8db89f66431eea64f88`). Repository `/W4 /WX` full-DLL harness still stops on
  pre-existing dirty-tree diagnostics unrelated to these lines.
- Launcher v1789 built with .NET 8.0.426; wine `--check-package` installs the DLL with matching
  sha256. Not headset-tested; not run in the live game.
- Packaged as the v1789 test release: `artifacts/d2vr-v1789-test-release.zip` (launcher v1789
  embeds the fixed DLL; at v1789 `no-holster-hint` still defaulted on; the v1790 test launcher
  shows icons by default again).

## Limits / what was not verified

- The trigger wiring is in `dxgi_probe.cpp`, which the GameXr sim does not execute. Verification
  here is: pure `Settle`/readiness host tests + source pins (`presenter_hitch_check.py`) + full
  compile. The GameXr sim covers the unchanged draw guard, not the controls→publish path.
- A quick pass through the hip no longer shows the hint; a deliberate settle does. The gun-in-hand
  stow hint is still approach-based and can appear while bringing the gun to the hip, as with a
  held gadget at the belt.
- At v1789 the launcher still defaulted `no-holster-hint` on; the v1790 test launcher shows the
  icons by default again (see [`HOLSTER-HINT-LAUNCHER-DEFAULT-SHOW-2026-12-20.md`](HOLSTER-HINT-LAUNCHER-DEFAULT-SHOW-2026-12-20.md)).

## Files

- `src/holster_hint.hpp` — `empty_hip_draw_ready`.
- `src/dxgi_probe.cpp` — per-hand `hip_settle`, settle-gated empty-hand hip branch, epoch reset.
- `tests/holster_hint_check.cpp`, `tests/presenter_hitch_check.py`.
- `docs/VR-v1789-RELEASE.md`.
