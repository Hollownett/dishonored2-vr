# VR v1785 test release: yellow holster icon returning after ~20 minutes

> **Superseded by v1786:** a tester confirmed the weapon-switch hang is fixed and no yellow icon
> was seen, but a white hint still appeared in Addemire; the v1786 launcher hides holster hint icons
> by default (COMFORT feature `Hide holster hint icons`, `build/no-holster-hint`). D2 DLL code is
> unchanged. See [`VR-v1786-RELEASE.md`](VR-v1786-RELEASE.md) and
> [`research/HOLSTER-HINT-LAUNCHER-DEFAULT-2026-12-20.md`](research/HOLSTER-HINT-LAUNCHER-DEFAULT-2026-12-20.md).

Dishonored 2 **v1785** test candidate (D2 only) · Death of the Outsider **v145976** unchanged ·
launcher **v1785**

This supersedes the v1784 test build. **Not headset-tested and not a Windows MSVC build.**

## Why v1785

A tester on v1784 reported that the viewport obstruction was not gone permanently: it returned
after ~20 minutes of gameplay and could now be **yellow** ("probably because you had a gun in your
hand or a gun placed in a holster"). Yellow is the **gold "inside" icon** at full strength — the
state used while stowing a held gun or drawing a holstered one, when the hand is inside the hip's
radius.

The v1784 draw guards still had a hole for exactly that state: a gold inside hip hint shifted
~0.36 m upward — the same magnitude as the v1783 359.999 mm root step — with the hand still at the
hip passed every check (hand 360 mm away ≤ 480, vertical 360 ≤ 400, drop 290 mm ≥ 120, range
432 mm ≥ 200) and was drawn as an 8 cm quad at 0.43 m from the eye. The GameXr sim reproduces it
with the real game-art icons:

```
raised trace (v1784): {"place":3,"icon":1,"inside":1,"drawn":1,"dist_mm":431.972,"drop_mm":290,
  "horiz_mm":320.156,"hand_mm":360,"why":"ok"} layers=3 rejected=3
```

## Fix

Tighter draw-time bounds in `src/holster_hint.hpp`:

- minimum eye range **0.30 m** (was 0.20 m);
- hip minimum drop below eye **0.40 m** (was 0.12 m); pouch **0.35 m** (was 0.10 m); Heart 0.12 m
  (was 0.03 m);
- **inside** hand bounds: hip **0.22 m** distance / **0.19 m** vertical; pouch/Heart **0.17 m** /
  **0.15 m** (place radius plus a small re-placement/controller margin);
- approach hand bounds: hip 0.42 / 0.32 m; pouch/Heart 0.32 / 0.28 m.

The raised gold hint now fails at the hand check (`0.36 m > 0.19 m` vertical) and the hip drop
(`0.29 m < 0.40 m`). The correct hip inside icon (hand at the hip; dist 724.6 mm, drop 650 mm,
hand ~0 mm) still draws, as do normal inside pouch and Heart hints.

## Validation

`tests/holster_icon_xr_check.cpp` (real `GameXr` + simulated OpenXR, real extracted game-art):

```
raised trace (v1785): {"place":3,"icon":1,"inside":1,"drawn":0,"dist_mm":431.972,"drop_mm":290,
  "horiz_mm":320.156,"hand_mm":360,"why":"hand"} layers=2 rejected=4
fixed: hip drawn; stale zone rejected; 0.083 m near-eye range rejected; 0.34 m close front hand rejected;
  0.36 m raised yellow inside hint rejected; 0.72 m front hand rejected; bad art slot_art_rejected=2 layers=2 rejected=7
legacy: front icon ...; near-eye 0.083 m ~51.7 deg; close 0.34 m and raised 0.36 m yellow drawn;
  stale crouch drawn; bad art draw layers=9 slot_art_rejected=0; bad icon != good icon
```

- `tests/holster_hint_check.cpp`: adds the raised-inside reproduction (old bands accept, new reject),
  normal inside hip/pouch/Heart acceptance and approach-ring limits.
- Targeted suite: **13 passed / 0 failed**, including menu-chain freeze checks, real-icon
  near-eye/close/stale/corrupt-art cases, and the new raised-inside case.
- `build/legacy-holster` (pre-v1739 unguarded) still reproduces the yellow raised hint for headset A/B.

## What is not established

- The exact **20-minute trigger** is not reproduced. The sim injects the gold inside hint shifted
  +0.36 m above the hand/hip, equivalent to a residual body/pelvis/root mapping error; the full body
  solve and the long-session event that produced it are not simulated. The v1783 root-step
  magnitude is the reason for that test offset, not a captured 20-minute event.
- The new bounds reject an inside hint more than ~0.22 m from the hand (0.19 m vertically) and any
  hip/pouch hint above 0.40/0.35 m below the eyes. Very deep physical crouches can therefore hide
  the hint instead of drawing a close icon.
- The ~790 ms menu-chain stall duration and the exact 359.999 mm root event remain un-simulated;
  the chain cycle, give-way and icon failure modes are.

If the obstruction returns on headset, `holster_hint_trace` records `inside`, `drawn`, `dist_mm`,
`drop_mm`, `horiz_mm`, `hand_mm` and `why`; a yellow rejected frame should show `inside:1`,
`drawn:0`, `why:"hand"|"zone"|"range"`. `build/legacy-holster` reproduces the old behavior;
`build/no-holster-hint` is the hint-off A/B.

## Archive contents

- `DishonoredVRLauncher.exe` — launcher v1785, embedding the D2 v1785 candidate and the unchanged
  DOTO v145976 build.
- `d2vr-v1785-dll.zip` — D2 v1785 DLL, manifest, notices and this release note.
- `d2vr-doto-v145976-dll.zip` — unchanged DOTO v145976 release build.
- `VR-v1785-RELEASE.md`, `release.json`, `SHA256SUMS.txt`.

No Linux package is included. Research notes: `docs/research/HOLSTER-ICON-YELLOW-2026-12-19.md`,
`HOLSTER-ICON-REPRO-2026-12-19.md`, `HOLSTER-ICON-FIX-2026-12-19.md`,
`MENU-CHAIN-FREEZE-FIX-2026-12-19.md`.
