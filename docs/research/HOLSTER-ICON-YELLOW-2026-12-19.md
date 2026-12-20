# Tester report: yellow viewport obstruction returns after ~20 minutes (v1784) — reproduction and fix (v1785)

Follow-up to [`HOLSTER-ICON-REPRO-2026-12-19.md`](HOLSTER-ICON-REPRO-2026-12-19.md) after the v1784
test build reached a tester. Tester report:

> "This viewport obstruction is not eliminated permanently, it started to show up after 20 minutes
> of gameplay, now it can be yellow sometimes. From start I was using pistol to be sure that it's
> icon will shows on my holster ... so it's not like I didn't use it earlier."

Developer hypothesis: the yellow variant is the **gold "inside" gun icon** seen with a gun in hand
(stowing) or a gun holstered (drawing), because both put the hand inside the hip's approach radius.

## 1. What yellow means in the code

`slot_icon::compose(..., inside=true)` gives the **gold ring and warm icon at full strength**; the
approach variant is pale and semi-transparent (`with_strength(0.35..0.7)`). `hint.inside` is set
when the hand is inside the place's radius (hip 0.17 m, pouch/Heart 0.13 m) in the controls tick —
exactly the gun-in-hand stow and gun-holstered draw cases.

The v1784 draw guards at the draw layer were:

- range 0.20–2.0 m from the eye;
- `hint_near_hand`: hand within **0.48 m** of the hint and **0.40 m** vertically (hip/pouch);
- `hint_in_body_zone`: hip drop from eye **≥ 0.12 m**;
- epoch/freshness/content checks.

Those bounds were too loose for a **gold inside hint**: when the hand is at the hip, an inside
hint can be shifted up by a body/root/pelvis error of ~0.36 m — the same magnitude as the v1783
359.999 mm root step — and still pass every guard:

| measurement for a +0.36 m raised inside hip hint | old v1784 guard | passes? |
|---|---:|---|
| hint centre `(0.20, 1.36, -0.25)` vs head `(0, 1.65, 0)`, hand at hip `(0.20, 1.00, -0.25)` | | |
| distance from eye | 431.97 mm | ≥ 200 mm | **yes** |
| drop below eye | 290 mm | ≥ 120 mm | **yes** |
| horizontal offset | 320.16 mm | ≤ 950 mm | **yes** |
| distance from hand | 360 mm | ≤ 480 mm | **yes** |
| vertical distance from hand | 360 mm | ≤ 400 mm | **yes** |
| `inside` | true (gold) | | **drawn** |

The resulting icon is a **gold 8 cm quad at 0.432 m (≈10.6° / ~200 px wide at 2198 px and 92° FOV)**,
0.29 m below eye level and 0.32 m to the side — large enough to be an obstruction in view, and
exactly the "yellow sometimes" report.

## 2. Reproduction in the GameXr sim (v1784 guard, before the fix)

`tests/holster_icon_xr_check.cpp` now feeds a `raised` hint: the real gold inside gun hint at
`(0.20, 1.36, -0.25)` with the hand at the hip `(0.20, 1.00, -0.25)` and head `(0, 1.65, 0)`. It is
the equivalent of a +0.36 m upward body/pelvis/root displacement with the hand still at the hip.

Against the v1784 source the test failed before fixing, with this trace (from the real `GameXr`
+ simulated OpenXR run, real game-art icons):

```
raised trace: [..., {"place":3,"icon":1,"inside":1,"strength":1,"drawn":1,"dist_mm":431.972,
  "drop_mm":290,"horiz_mm":320.156,"hand_mm":360,"why":"ok"}] layers=3 rejected=3
Assertion failed: xr.holster_hint_layers==layers_raised && xr.holster_hint_rejected==rej_raised+1
```

So **v1784 still drew the yellow inside hint** in this state (`drawn:1`, `why:"ok"`, layers 2→3).

## 3. Fix: tighter draw-time bounds for the gold inside/approach cases

`src/holster_hint.hpp`:

| place | min drop | approach hand dist / vertical | **inside** hand dist / vertical |
|---|---:|---|---|
| hip | **0.40 m** (was 0.12) | 0.42 / 0.32 m (was 0.48 / 0.40) | **0.22 / 0.19 m** |
| pouch | **0.35 m** (was 0.10) | 0.32 / 0.28 m (was 0.45 / 0.38) | **0.17 / 0.15 m** |
| Heart | 0.12 m (was 0.03) | 0.32 / 0.28 m (was 0.44 / 0.34) | **0.17 / 0.15 m** |

Also `hint_min_eye_m` is now **0.30 m** (was 0.20 m). The inside bounds are the place radius
(hip 0.17 m, pouch/Heart 0.13 m) plus a small hand/controller and one-frame re-placement margin;
the approach bounds are the 2.2× approach ring (hip 0.374 m, pouch/Heart 0.286 m) plus margin.
A raised inside hip hint at +0.36 m now fails both the hand check (0.36 m > 0.19 m inside vertical /
0.22 m inside radius) and the hip drop (0.29 m < 0.40 m).

Normal hints still pass: the real inside hip hint at the hand is `dist 724.6 mm, drop 650 mm,
horiz 320.2 mm, hand ~0 mm`; the real inside pouch and Heart hints pass the new bands (pure check).
The 0.26 m front case from the previous pass is now rejected by range (`<0.30 m`) as well.

## 4. Validation after the fix

Same real-GameXr/sim run with real icons:

```
raised trace: [..., {"place":3,"icon":1,"inside":1,"strength":1,"drawn":0,"dist_mm":431.972,
  "drop_mm":290,"horiz_mm":320.156,"hand_mm":360,"why":"hand"}] layers=2 rejected=4
fixed: hip drawn; stale zone rejected; 0.083 m near-eye range rejected; 0.34 m close front hand rejected;
  0.36 m raised yellow inside hint rejected; 0.72 m front hand rejected; bad art slot_art_rejected=2 layers=2 rejected=7
legacy: front icon at (0,1.58,-0.72) size=0.08 -> next frame hip; near-eye icon at (0,1.63,-0.08) ~51.7327 deg;
  close 0.34 m and raised 0.36 m yellow drawn; stale crouch drawn; bad art draw layers=9 slot_art_rejected=0; bad icon != good icon
PASS: holster gun icon reproduced (legacy: near-eye/close/raised/front one-frame/stale/bad content) and fixed
  (hip only; 0.083 m near-eye, 0.34/0.72 m front, raised inside, stale and corrupt art rejected)
```

- **Fixed:** the raised yellow inside hint is rejected `why:"hand"` (0.36 m from the hand; inside
  vertical bound 0.19 m); no layer is submitted. The correct hip inside icon is still drawn.
- **Legacy (`build/legacy-holster`, pre-v1739):** draws the raised yellow hint; the reproduction
  remains available for A/B on headset.
- **Pure guard check (`tests/holster_hint_check.cpp`):** adds the raised inside hip reproduction
  (old bands would accept; new bands reject), normal inside hip/pouch/Heart acceptance, and approach
  ring limits; passes.
- The full targeted suite passes: **13 passed / 0 failed**, including the menu-chain freeze checks
  and earlier near-eye/close/stale/corrupt-art cases.

## 5. What is and is not established

- **Established:** a **gold inside hip hint shifted ~0.36 m upward** (hand still at the hip) passed
  every v1784 guard and was drawn at chest height (0.43 m from the eye); after the fix it is
  rejected. This matches the tester's "yellow sometimes" and the gun-in-hand / gun-holstered
  hypothesis (both produce `inside=true`).
- **Not established:** the exact **20-minute trigger**. The sim injects the shifted hint position;
  it does not reproduce a full-body solve/root event or prove which long-session event produced the
  offset. The v1784 root/setup guards drop measured gaps > 150 mm, but an intermittent residual
  body/pelvis/root or model-frame error (translation or rotation) can still present a shifted hint
  to the draw layer; the new draw-time bounds reject an inside shift beyond ~0.19–0.22 m and a hip
  hint above 0.40 m below the eyes.
- **Not established:** the v1783 359.999 mm event itself; the raised amount is chosen at that
  magnitude because it is the known root-step size, not because a new 20-minute root event was
  captured.
- **If it recurs on headset:** `holster_hint_trace` records `inside`, `drawn`, `dist_mm`, `drop_mm`,
  `horiz_mm`, `hand_mm` and `why` for the last 8 attempts; a gold rejected frame should show
  `inside:1`, `drawn:0`, `why:"hand"|"zone"|"range"`. `build/legacy-holster` reproduces the old
  behavior; `build/no-holster-hint` remains the hint-off A/B.

## 6. Files

- `src/holster_hint.hpp` — tightened range/drop/inside/approach bounds and comments.
- `tests/holster_hint_check.cpp` — raised inside reproduction and normal place/approach checks.
- `tests/holster_icon_xr_check.cpp` — GameXr `raised` scenario; before/after trace; legacy A/B.
- `tests/presenter_hitch_check.py` — pins the 0.30 m range and inside bounds.
- `docs/VR-v1785-RELEASE.md` — v1785 test candidate notes.
