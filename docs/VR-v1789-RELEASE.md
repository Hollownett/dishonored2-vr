# VR v1789: empty-hand loaded-hip hint waits for Settle

> **v1790 follow-up:** the D2 DLL is unchanged; the v1790 test launcher shows the hint icons by
> default again (the `Hide holster hint icons` row is now off by default, with a one-time
> migration for v1786/v1789 homes). See [`VR-v1790-RELEASE.md`](VR-v1790-RELEASE.md).

Dishonored 2 **v1789** test release (D2 only) · Death of the Outsider **v145976** unchanged ·
launcher **v1789**

**Not headset-tested; not a Windows MSVC build.**

The v1788 guard unification stays. This release addresses the remaining **hip-specific trigger**:
the empty-hand loaded-hip draw hint no longer fires from a resting/approaching hand.

## Changes

- **Empty-hand loaded-hip hint now uses the Heart's `Settle` discipline.** The v1533 direct clause
  (`kind==empty && full && own hip`) is gone. In `dxgi_probe.cpp::holster_frame_update` the own hip
  now runs a per-hand `Settle`: the hand must be **inside the 0.17 m hip radius, slower than
  0.6 m/s, for 150 ms**, exactly like the Heart chest pocket (`pocket_settle`).
  - Resting or passing empty hand near the holstered gun → **no hip hint**.
  - Hand settles in the holster → the gold 8 cm hip icon appears at the hip.
  - **Gun-in-hand stow hint is unchanged** (intentional action, like holding a gadget at the belt).
  - Belt-pouch and Heart behaviour is unchanged (Heart already settled; pouches still require a
    stowed item).
- **Settle state resets on load/death** with the holster rig (`holster_forget_epoch` resets
  `pocket_settle`/`hip_settle`), so a mission load cannot inherit a settled hip.
- **Guard unchanged from v1788:** normal 2.2× ring for all places; hip and pouch share the pelvis
  band (0.32/0.28 approach, 0.17/0.15 inside, 0.95 horizontal, 0.35 min drop); no hip-specific
  inside-only band or rejection.
- **Launcher v1789 keeps the v1786 feature set** (`Comfort → Hide holster hint icons` remains on
  by default; uncheck and remove `build/legacy-holster` / `build/legacy-hint-*` to see hint icons).
  DOTO v145976 is unchanged.

## Verification

- `tests/holster_hint_check.cpp` (host g++ and Windows harness, `/W4 /WX`): **pass**. New checks:
  hip `Settle` does not fire early (<150 ms) and fires after the dwell; `empty_hip_draw_ready` is
  false when the hip is not loaded or the hand has not settled; an empty-hand hip `pick` only
  returns the inside hint when settled; the gun-in-hand approach (stow) hint still returns.
- `tests/holster_icon_xr_check.cpp` (real `GameXr` + simulated OpenXR, real game art, `/W4 /WX`,
  wine): **pass** — guard/draw behaviour unchanged from v1788 (approach hip drawn at hip within the
  shared 0.32/0.28 band; +0.36 m forward rejected; pouch/Heart approach drawn; near-eye, close,
  raised, front, stale and bad-art rejected; legacy A/B still draws old cases).
- `tests/holster_rig_check.cpp`, `tests/slot_icon_check.cpp`, `tests/presenter_hitch_check.py`
  (pins the hip settle wiring and reset), `tests/menu_chain_xr_check.cpp`: **pass**. Harness
  targeted run: **9 passed / 0 failed**.
- Full `src/dxgi_probe.cpp` compile + link with clang-cl 23.1.3/xwin/lld `/W0`: success. The
  repository `/W4 /WX` full-DLL harness still stops on pre-existing dirty-tree clang diagnostics
  unrelated to this change.
- Launcher v1789 built with .NET 8.0.426, embedding `d2vr_render_probe_arm_v1789.dll`; wine
  `--check-package` installs it with the matching sha256.

## Known issues / limits

- **Not headset-tested and not run in the live game.** The trigger change is covered by pure
  `Settle`/readiness host checks and source pins; the GameXr sim exercises the draw layer (which is
  unchanged), not the full controls→publish path.
- Empty-hand hip draw hints now require a deliberate 150 ms settle; a quick pass through the hip
  shows nothing. A gun in hand still shows the normal approach/inside stow hint.
- Launcher v1789 still defaults to hiding hint icons (v1786 tester request); uncheck to show them.
- Pre-release test build: D2 is clang-cl `/W0`, not Windows MSVC. `build/legacy-holster` and
  `build/legacy-hint-*` remain A/B-only debug knobs.

## Archive contents

- `DishonoredVRLauncher.exe` — launcher v1789, embedding D2 v1789 and DOTO v145976.
- `d2vr-v1789-dll.zip` — D2 v1789 DLL, manifest, notices and this note.
- `d2vr-doto-v145976-dll.zip` — unchanged DOTO v145976 build.
- `VR-v1789-RELEASE.md`, `release.json`, `SHA256SUMS.txt`.

Research note: `docs/research/HOLSTER-HINT-EMPTY-HAND-SETTLE-2026-12-20.md`.
