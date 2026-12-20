# VR v1788: unified holster hip hint guard (no hip special case)

> **v1789 follow-up:** the guard is unchanged; the remaining empty-hand loaded-hip trigger now
> uses the Heart-style `Settle` gate. See [`VR-v1789-RELEASE.md`](VR-v1789-RELEASE.md).

Dishonored 2 **v1788** test release (D2 only) · Death of the Outsider **v145976** unchanged ·
launcher **v1788**

**Not headset-tested; not a Windows MSVC build.**

This supersedes the v1787 inside-only experiment. Per developer feedback, the hip hint now uses
the **same general approach/inside guard as the other hint places** — no hip-specific inside-only
pick, band, rejection or counter.

## Changes

- **Hip hint uses the general guard.** Removed the v1787 hip special cases:
  `approach_scale_for`/`hip_place`, the draw-layer `inside=false` hip rejection, and
  `holster_hint_approach_rejected`. `holster_hint::pick` uses the normal 2.2× approach ring for
  every place again (hip 0.374 m, pouch/Heart 0.286 m).
- **Hip and pouch share the same pelvis band:** 0.32 m / 0.28 m approach hand/vertical, 0.17 m /
  0.15 m inside hand/vertical, 0.95 m horizontal, 0.35 m minimum drop. The Heart keeps its chest
  height band (0.12–0.75 m drop, 0.75 m horizontal, same hand bounds). The generic
  `hint_near_hand` and `hint_in_body_zone` guards reject a 0.36 m root-step/shift class (the v1784
  raised case and a +0.36 m forward shift fail the 0.32 m approach hand margin).
- **Pouch, Heart and hip approach hints all draw normally.** A hip approach hint with the hand
  0.20 m from the hip draws the 7 cm pale icon at the hip; the gold 8 cm icon draws inside 0.17 m.
- **Mechanics are unchanged.** Drawing, holstering and stowing do not use the hint; the holster
  rig and native gun paths are untouched.
- **Launcher v1788 keeps the v1786 feature set** (`Comfort → Hide holster hint icons` /
  `build/no-holster-hint` still on by default; uncheck and remove any `build/legacy-holster` /
  `build/legacy-hint-*` A/B file to see the hint icons). DOTO v145976 is unchanged.

## Verification

- `tests/holster_icon_xr_check.cpp` (real `GameXr` + simulated OpenXR, real extracted game art,
  clang-cl `/W4 /WX`, wine): **pass**. Correct inside hip drawn; pale approach hip with the hand
  0.20 m from the hip drawn at the hip (0.07 m); +0.36 m forward hip rejected by the general
  0.32 m hand guard; pouch/Heart approach hints drawn; 0.083 m near-eye, 0.34 m close front,
  0.36 m raised inside, 0.72 m front hand, stale zone and corrupt-art cases rejected. Legacy A/B
  still draws the old white/raised/near-eye/front/stale/bad-content cases.
- `tests/holster_hint_check.cpp` (host g++ and Windows harness): hip approach picked at 0.25 m
  and inside at 0.16 m; hip and pouch bands identical; hip/pouch approach margins 0.32/0.28 m;
  inside 0.17/0.15 m; +0.36 m forward rejected; pouch/Heart/gadget-at-hip approach still picked.
- `tests/holster_rig_check.cpp`, `tests/slot_icon_check.cpp`, `tests/presenter_hitch_check.py`,
  `tests/menu_chain_xr_check.cpp`: **pass**. Harness run: **9 passed / 0 failed**.
- Full `src/dxgi_probe.cpp` compile + link with clang-cl 23.1.3/xwin/lld `/W0`: success. The
  repository `/W4 /WX` full-DLL harness still stops on pre-existing dirty-tree clang diagnostics
  unrelated to this change.
- Launcher v1788 built with .NET 8.0.426, embedding `d2vr_render_probe_arm_v1788.dll`; wine
  `--check-package` installs it with the matching sha256.

## Known issues / limits

- **Not headset-tested.**
- By design the hip now has the same approach tolerance as the other icons: a body/pelvis error
  within 0.32 m hand / 0.28 m vertical (and 0.95 m horizontal, 0.35 m drop) can still draw a pale
  approach hip icon at the shifted place, just as it can for a pouch. A 0.36 m root-step class is
  rejected; no separate hip hardening remains.
- Launcher v1788 still defaults to hiding hint icons (v1786 tester request); uncheck to show them.
- Pre-release test build: D2 is clang-cl `/W0`, not Windows MSVC. `build/legacy-holster` and
  `build/legacy-hint-*` remain A/B-only debug knobs.

## Archive contents

- `DishonoredVRLauncher.exe` — launcher v1788, embedding D2 v1788 and DOTO v145976.
- `d2vr-v1788-dll.zip` — D2 v1788 DLL, manifest, notices and this note.
- `d2vr-doto-v145976-dll.zip` — unchanged DOTO v145976 build.
- `VR-v1788-RELEASE.md`, `release.json`, `SHA256SUMS.txt`.

Research note: `docs/research/HOLSTER-HINT-UNIFIED-GUARD-2026-12-20.md`.
