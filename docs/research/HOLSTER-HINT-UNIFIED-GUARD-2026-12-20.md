# Holster hip hint: unified guard, no hip special case (v1788, 2026-12-20)

> **v1789 follow-up:** the guard described here is unchanged; the remaining empty-hand loaded-hip
> *trigger* was moved to the Heart-style `Settle` gate in
> [`HOLSTER-HINT-EMPTY-HAND-SETTLE-2026-12-20.md`](HOLSTER-HINT-EMPTY-HAND-SETTLE-2026-12-20.md).

Supersedes the v1787 hip inside-only experiment ([`HOLSTER-HINT-INSIDE-ONLY-FIX-2026-12-20.md`](HOLSTER-HINT-INSIDE-ONLY-FIX-2026-12-20.md)).
Developer feedback: guard the hip hint the same way as the other hint icons; no hip special case.

## What changed from v1787

Removed all hip-specific guard paths:

- `holster_hint.hpp`: removed `hip_place` and `approach_scale_for`; `pick` uses the normal
  `approach_scale = 2.2` for every place again (hip 0.374 m ring, pouch/Heart 0.286 m).
- `holster_hint.hpp`: hip and pouch now share the same pelvis band
  `{.35,1.15,0.,.95,.32,.28,.17,.15}` — 0.32 m / 0.28 m approach hand/vertical, 0.17 m / 0.15 m
  inside hand/vertical, 0.95 m horizontal, 0.35 m minimum drop. The Heart keeps its chest height
  band (0.12–0.75 m drop, 0.75 m horizontal, same hand bounds).
- `game_xr.hpp`: removed the draw-layer hip `inside=false` rejection and the
  `holster_hint_approach_rejected` counter; `holster_layer` uses only the generic range, hand and
  body-zone guards.
- `dxgi_probe.cpp`: removed the `holster_hint_approach_rejected` status field.
- Tests/docs updated to pin that hip and pouch share the same band and that no hip special helpers
  or counter exist (`presenter_hitch_check.py`).

There is no separate hip rule left in the guard: hip and pouch use the same hand/approach/inside/
horizontal/drop bounds; the Heart differs only by its chest height band, as before v1787.

## Why

The v1785 bug was caused by the hip approach band being wider than the other icons (0.42 / 0.32 m
vs 0.32 / 0.28 m) and by the empty-hand hip draw hint having no settle gate. v1787 tried to fix it
by removing the hip approach state entirely (inside-only), which made the hip icon behave
differently from the other icons and removed the approach cue. The unified guard addresses the
outlier directly:

- the v1784/v1785 +0.36 m raised class fails the 0.28 m approach vertical bound and 0.35 m drop;
- a +0.36 m forward shift fails the 0.32 m approach hand bound;
- the bounds are the same as the pouch/Heart hints that were already behaving near their places.

The remaining behaviour is intentionally the same as the other icons: when the hand is in the
approach ring, a pale 7 cm icon draws at the place; inside the 0.17 m place it is the gold 8 cm
icon. The earlier analysis of why only the gun hip was reported still applies: D2's pistol is the
left-hand/left-hip item, its empty-hand draw hint has no settle gate, and the pistol was the item
in active use during the tester's session.

## Verification

- `tests/holster_hint_check.cpp` (host g++ and Windows harness, `/W4 /WX`): **pass**.
  - gun hip: pick inside at 0.16 m (inside), approach at 0.25 m (inside=false, strength 0.35–0.7),
    none at 0.50 m;
  - hip and pouch `hint_place_band` identical (0.32/0.28 approach, 0.17/0.15 inside, 0.95
    horizontal, 0.35 min drop);
  - hip approach margins: 0.30 m sideways / 0.27 m above pass, 0.33 m / 0.29 m reject (same as
    pouch); hip inside margins: 0.16 m / 0.15 m pass, 0.18 m / 0.16 m reject;
  - +0.36 m forward hip fails `hint_near_hand` (0.36 > 0.32) while still in the body zone;
  - pouch, Heart and gadget-at-hip approach hints are picked again.
- `tests/holster_icon_xr_check.cpp` (real `GameXr` + simulated OpenXR, real extracted game art,
  `/W4 /WX`, wine): **pass**:

  ```
  fixed: hip drawn; stale zone rejected; 0.083 m near-eye range rejected; 0.34 m close front hand
    rejected; 0.36 m raised yellow inside hint rejected; 0.72 m front hand rejected;
    approach hip (hand 0.20 m) drawn at hip; +0.36 m forward hip rejected by the general 0.32 m
    hand guard; pouch/Heart approach hints drawn; bad art slot_art_rejected=2 layers=5 rejected=8
  legacy: front icon -> hip; near-eye 0.083 m ~51.7 deg; close 0.34 m and raised 0.36 m yellow drawn;
    stale crouch drawn; white approach hip drawn; bad art draw layers=10 slot_art_rejected=0
  PASS
  ```

  The approach hip hint (inside=false, hand 0.20 m from the hip) now draws the 7 cm quad at the
  hip with trace `place:3, icon:1, inside:0, drawn:1, why:"ok"`; the +0.36 m forward inside hip is
  rejected with `why:"hand"`.
- `tests/holster_rig_check.cpp`, `tests/slot_icon_check.cpp`, `tests/presenter_hitch_check.py`,
  `tests/menu_chain_xr_check.cpp`: **pass**. Harness targeted run: **9 passed / 0 failed**.
- Full `src/dxgi_probe.cpp` compile + link with clang-cl 23.1.3/xwin/lld `/W0`: success
  (`build/d2vr_render_probe_arm_v1788.dll`, sha256
  `f3b3968b3e38882911119417df71a69ae23dd86eb9ec3f856b479b35f8140bba`). The repository `/W4 /WX` full-DLL harness still stops
  on pre-existing dirty-tree clang diagnostics unrelated to the changed lines.
- Launcher v1788 built with .NET 8.0.426, embedding the v1788 DLL; wine `--check-package` installs
  it with the matching sha256.
- Not headset-tested.
- Packaged as the v1788 test release: `artifacts/d2vr-v1788-test-release.zip` (launcher v1788
  embeds the fixed DLL; at v1788 `no-holster-hint` still defaulted on).

## Limits

- The hip now has the same approach tolerance as the other icons: a body/pelvis error within the
  0.32 m hand / 0.28 m vertical / 0.95 m horizontal / 0.35 m drop guard can still draw a pale
  approach hint at the shifted place, as it can for a pouch. No hip-specific hardening remains.
- Deep crouch/bend can hide the hint via the 0.35 m minimum drop; the Heart's 0.12 m drop band is
  unchanged.
- At v1788 the launcher still defaulted `no-holster-hint` on (v1786 tester request; the v1790
  test launcher shows icons by default again); uncheck it and remove
  `build/legacy-holster` / `build/legacy-hint-*` to see the hint icons.

## Files

- `src/holster_hint.hpp` — normal 2.2 approach ring; hip/pouch shared band.
- `src/game_xr.hpp` — generic guard only; removed hip inside-only rejection/counter.
- `src/dxgi_probe.cpp` — removed the hip approach counter status field.
- `tests/holster_hint_check.cpp`, `tests/holster_icon_xr_check.cpp`, `tests/presenter_hitch_check.py`.
- `docs/VR-v1788-RELEASE.md`.
