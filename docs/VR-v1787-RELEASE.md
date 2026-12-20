# VR v1787: holster hip hint inside-only fix

> **Superseded by v1788:** per developer feedback the hip hint now uses the same general
> approach/inside guard as the other hints; the hip inside-only special case was removed. See
> [`VR-v1788-RELEASE.md`](VR-v1788-RELEASE.md).

Dishonored 2 **v1787** test release (D2 only) · Death of the Outsider **v145976** unchanged ·
launcher **v1787**

**Not headset-tested; not a Windows MSVC build.**

## Changes

- **Hip-place hint icons are now inside-only.** The pale approach ("white") hip hint is gone (the
  reported icon is the gun hip; a gadget stowed at a hip uses the same place):
  the hint is only selected when the hand is inside the 0.17 m hip place and only drawn as the
  full-strength gold 8 cm icon at the hip. A mapped body/pelvis shift can no longer float a white
  hip icon up or forward in the view. `holster_layer` also rejects any hip hint with
  `inside=false` (`holster_hint_approach_rejected`, trace `why:"approach"`), and the hip draw band
  is tightened to 0.20 m hand / 0.18 m vertical / 0.55 m horizontal.
- **Pouch and Heart hints are unchanged.** Grenade/mine belt-pouch and Heart/chest-pocket hints
  keep their approach and inside behaviour; the hip places (the reported gun hip, and a gadget
  stowed at a hip) lost their approach ring.
- **Mechanics are unchanged.** Drawing, holstering and stowing do not use the hint; the mod's
  holster rig and native gun paths are untouched.
- **Launcher v1787 keeps the v1786 feature set.** `Comfort → Hide holster hint icons`
  (`build/no-holster-hint`) is still on by default, and the existing-home seeding fix is included.
  **To see the fixed hip icon, uncheck that option and remove any
  `build/legacy-holster` / `build/legacy-hint-*` A/B file, then restart VR.**
- **DOTO v145976 is unchanged.**

## Verification

- `tests/holster_icon_xr_check.cpp` (real `GameXr` + simulated OpenXR, real extracted game art,
  clang-cl `/W4 /WX`, wine): **pass**. The correct inside hip is drawn; a white approach hip is
  rejected (`inside:0, why:"approach"`); a +0.21 m forward inside hip is rejected at the 0.20 m
  hand margin; pouch and Heart approach hints still draw; near-eye, close-front, raised-inside,
  front-hand, stale and corrupt-art cases remain rejected. Legacy A/B still draws the old
  white/raised/near-eye/front/stale/bad-content cases.
- `tests/holster_hint_check.cpp`, `tests/holster_rig_check.cpp`, `tests/slot_icon_check.cpp`,
  `tests/presenter_hitch_check.py`, `tests/menu_chain_xr_check.cpp`: **pass**.
- Launcher v1787 built with .NET 8.0.426, embedding `d2vr_render_probe_arm_v1787.dll`; wine
  `--check-package` installs the DLL and reports its sha256.
- Full `src/dxgi_probe.cpp` compile + link with clang-cl/xwin/lld `/W0`: success. The repository
  `/W4 /WX` harness still stops on pre-existing dirty-tree clang diagnostics unrelated to this
  change.

## Known issues / limits

- **Not headset-tested.** The fix is validated in the GameXr sim and host checks only.
- The pale approach hip cue is intentionally removed; the hip icon appears (gold) once the hand is
  at the holster. Deep crouch/lean frames can still hide it via the unchanged 0.40 m minimum drop.
- The launcher's new Comfort row was verified by feature tests and package checks, not a Windows
  screenshot (Wine `PrintWindow` does not paint the custom child controls).
- Pre-release test build: D2 is clang-cl `/W0`, not Windows MSVC. `build/legacy-holster` and
  `build/legacy-hint-*` remain A/B-only debug knobs and bypass the fix.

## Archive contents

- `DishonoredVRLauncher.exe` — launcher v1787, embedding D2 v1787 and DOTO v145976.
- `d2vr-v1787-dll.zip` — D2 v1787 DLL, manifest, notices and this note.
- `d2vr-doto-v145976-dll.zip` — unchanged DOTO v145976 build.
- `VR-v1787-RELEASE.md`, `release.json`, `SHA256SUMS.txt`.

Research note: `docs/research/HOLSTER-HINT-INSIDE-ONLY-FIX-2026-12-20.md`; prior analysis:
`docs/research/HOLSTER-HINT-WHITE-CULPRIT-AND-PLAN-2026-12-20.md`.
