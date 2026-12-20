# Holster gun icon: reproduction with the mod's real icons and validation

Follow-up to [`HOLSTER-ICON-FIX-2026-12-19.md`](HOLSTER-ICON-FIX-2026-12-19.md). The user pointed
out that the earlier lab sheets used synthetic placeholder icons; the mod actually uses the
Dishonored 2 weapon-wheel art. This note reproduces the pre-v1784 failure with the **real icon set**
and validates the fix on the same inputs.

**v1785 follow-up:** a tester on v1784 still saw a yellow (gold inside) obstruction after ~20 min.
That residual guard gap and its fix are in
[`HOLSTER-ICON-YELLOW-2026-12-19.md`](HOLSTER-ICON-YELLOW-2026-12-19.md).

## 1. The real icon set

The user's game install is present at
`/mnt/steamssd/SteamLibrary/steamapps/common/Dishonored2`. `tools/extract_game_art.py` was run
read-only against it into the git-ignored `artifacts/game-art/` cache:

```
python3 tools/extract_game_art.py \
  --game /mnt/steamssd/SteamLibrary/steamapps/common/Dishonored2 \
  --out artifacts/game-art
```

The mod's slot icon inputs (from `tools/extract_game_art.py`):

| key | source | size | transparent fraction |
|---|---|---|---:|
| `slot_plate` | `ui/lib_wheel.iggy` #119 | 132x132 | 0.22 |
| `slot_ring` | `ui/lib_wheel.iggy` #33 | 136x136 | 0.87 |
| `slot_heart` | `ui/lib_wheel.iggy` #55 | 80x100 | 0.48 |
| `slot_gadget` | `ui/lib_wheel.iggy` #49 | 114x114 | 0.57 |
| `slot_gun_blueprint` | `upg_pistol_corvo_accuracy_1_l_is.bimage7` | 256x256 | 0.74 |

`slot_icon_lab` on the real art:

- **fixed:** pistol **128x128**, **6/6** composes;
- **legacy:** identical 6/6; the real art passes all new content checks.

The real contact sheet is `artifacts/holster-icon-lab/real_fixed.png` (gold ring, dark plate, cut
pistol at the hip, Heart at the chest, grenade at the pouch). All thresholds in `art_expected`
plate .12 / ring .25 / Heart .05 / gadget .05 / blueprint .15 are comfortably met by the real art.

## 2. A/B reproduction mechanism

`build/legacy-holster` (`GameXr::legacy_holster_icon`) restores the **pre-v1739 unguarded** hint
behavior for comparison only; default is off:

- `holster_layer` skips the 0.20-2.0 m range, pose/reference-epoch, hand and body-place guards
  (the old v1739 path had none of them; the v1783 build added range/epoch, and v1784 added the rest);
- `ensure_slot_icons` skips `art_expected`, and `slot_icon` skips the blueprint mask/corner guards.

`tests/holster_icon_xr_check.cpp` runs the real `GameXr::present` + `holster_layer` against the
simulated OpenXR runtime using `artifacts/game-art` when present (it says
`holster sim art: REAL game-art`), and reproduces each failure in legacy mode and shows it rejected
in the default build. It falls back to synthetic art only in a clean checkout.

## 3. Reproduced failure 1: real gun icon in front for one frame, then corrected

Inputs matching the reported trigger (hand at the hip, view not at the hip, a bad/stale
body-mapping frame publishing an eye-level centre):

- head `(0, 1.65, 0)`; left hand at the hip `(0.20, 1.00, -0.25)`; hint at
  `(0, 1.58, -0.72)` = **0.723 m from the head, 0.70 m to the right and only 70 mm below eye
  level**.

**Legacy build (old distance-only guard):**

- The old guard passes (distance 723.4 mm is inside 0.20-2.0 m).
- The actual GameXr draws the quad with the real gun icon at `(0, 1.58, -0.72)`, size `0.08 m`
  (`holster_hint_layers=1`, `holster_hint_rejected=0`).
- The next frame publishes the corrected hip hint; the real gun icon is then drawn at
  `(0.20, 1.00, -0.25)` instead (`layers=2`). The icon was in front for **one frame**, exactly the
  reported "renders for one frame in front then code corrects" behavior.
- The icon texture read back from the quad is byte-identical to the good hip icon
  (`legacy_front_icon.rgba` == `good_icon.rgba`): the icon itself was right; only its place was wrong.

**Fixed build:**

- Same hint: rejected with `why:"hand"` because the tracked hand is **772.9 mm** away
  (`hand_mm` in the trace); `holster_hint_layers` stays 1 (the correct hip icon), rejection counter
  increments. No quad is submitted at the eye-level point.

Reconstruction visual: [`repro_front_compare.png`](../../artifacts/holster-icon-lab/repro_front_compare.png)
(left: legacy; right: fixed). It places the actual 128x128 icon texture read from the legacy GameXr
sim at the legacy quad pose over the real session eye capture `xr-final-1-left.png`, using the
simulator's 0.8 rad half-FOV. It is a reconstruction, not a headset capture.

## 4. Reproduced failure 2: stale hip hint after the head drops

No synthetic bad hint is supplied here. The hip hint is published normally; then the head drops from
1.65 m to 1.05 m while the old hint is still current (the 150 ms stale window):

- head at 1.05 m, hint at `(0.20, 1.00, -0.25)` = **0.323 m from the head, only 50 mm below eye
  level**.
- **Legacy:** draws the stale real gun icon near eye level (rejection 0).
- **Fixed:** rejected by the body-place zone (`drop_mm=50 < 120`; trace `why:"zone"`), no layer.

## 5. Reproduced failure 3: very close / opaque icon (v1739-style near-eye frame)

The user supplied a **v1739** screenshot showing a large pale diagonal artifact over the view and
described it as very close and opaque. Checking tag `v1739` source: `holster_layer` then had **no
range, epoch, hand, place or content guards at all** — it drew the fixed 7-8 cm quad at whatever XR
centre it was given; the 0.20-2.0 m band only arrived in v1783. A near-eye mapping therefore
rendered the 128 px slot texture huge on the v1739 build.

The GameXr sim now covers that pass too. The legacy block feeds a hint at `(0, 1.63, -0.08)` =
**0.083 m from the head** (0.08 m quad, 128 px texture) and another at **0.26 m** in front:

- **Legacy (pre-v1739 unguarded):** draws the real gun icon at `(0, 1.63, -0.08)`; the quad spans
  **51.7 deg** (0.08 m at 0.083 m) and magnifies the 128 px texture ~5x; the 0.26 m front hint is
  drawn too (~17.5 deg). Read-back icon bytes match the good real gun icon: the whole icon is
  scaled/opaque, not foreign content.
- **Fixed:** the 0.083 m hint is rejected first by the near-field guard
  (`hint_min_eye_m = 0.20`, trace `why:"range"`); the 0.26 m close front hint passes range but is
  rejected by `hint_near_hand` (`why:"hand"`, hand at the hip). No quad is submitted.

The v1739 screenshot blob is roughly 50-55 deg wide (if the visible blob is the full quad, that is
~8 cm from the eye; if only the pale centre is visible, even closer), consistent with this
near-eye/clipped class. The reconstruction visual is
[`repro_near_eye_compare.png`](../../artifacts/holster-icon-lab/repro_near_eye_compare.png):
left = the actual 128 px icon read back from the near-eye legacy sim placed at the 0.083 m pose over
the session capture; right = the fixed rejection. It is a reconstruction, not the user's v1739
frame. The screenshot alone still cannot rule out a reprojection/spacewarp ghost or prove that the
blob is the full icon, so an on-install `build/no-holster-hint` A/B remains the definitive check.

## 6. Reproduced failure 4: foreign/corrupt real art rendered inside the icon

Bad-art folder (`build/holster_icon_sim_art/real_bad`, built from the real extracted art):

- `slot_heart.rgba` = the real full-screen `key_art.rgba` (1920x1080, opaque) instead of the 80x100
  Heart;
- `slot_gun_blueprint.rgba` = a 256x256 opaque centre crop of the real `key_art.rgba` (same size as
  expected, but no transparent background / no pistol cutout);
- plate, ring and gadget stay valid.

**Legacy build:**

- `slot_art_rejected=0`; the unchecked path composes the foreign artwork into the gun icon.
- The real GameXr draws it; the read-back gun icon (`legacy_bad_icon.rgba`) shows two pale
  key-art panels filling the ring instead of the pistol (bytes differ from the real gun icon).
- Lab sheet: `artifacts/holster-icon-lab/real-wrong_legacy.png` (foreign content in gun and Heart
  columns; gadget normal).

**Fixed build:**

- `slot_art_rejected=2` (Heart dimensions/opacity; blueprint opacity/mask), the gun hint is not drawn
  (`why:"missing"`), and the gadget icon remains valid.
- Lab sheet: `artifacts/holster-icon-lab/real-wrong_fixed.png` (gun/Heart columns empty, no foreign
  content).

Visual: [`repro_content_compare.png`](../../artifacts/holster-icon-lab/repro_content_compare.png)
(real gun icon vs legacy bad content vs fixed not-drawn).

## 7. Harness results

`tests/holster_icon_xr_check.cpp` run through `tools/linux/run_build_cmd.py` (clang-cl `/W4 /WX`,
wine, real game art):

```
holster sim art: REAL game-art
fixed: hip drawn; stale zone rejected; 0.083 m near-eye range rejected; 0.26 m close front hand rejected; 0.72 m front hand rejected; bad art slot_art_rejected=2 layers=2 rejected=6
legacy: front icon at (0,1.58,-0.72) size=0.08 -> next frame hip; near-eye icon at (0,1.63,-0.08) ~51.7327 deg; close 0.26 m drawn; stale crouch drawn; bad art draw layers=8 slot_art_rejected=0; bad icon != good icon
PASS: holster gun icon reproduced (legacy: near-eye/close/front one-frame/stale/bad content) and fixed (hip only; 0.083 m near-eye, 0.26/0.72 m front, stale and corrupt art rejected)
```

`slot_icon_lab` with real art: fixed 6/6, legacy 6/6; with bad real art: fixed 2/6 (only gadget),
legacy 6/6.

## 8. What is still not reproduced

- The specific v1783 **359.999 mm solve-vs-drawn body-root** frame from the session logs is not
  recreated here: the simulation feeds GameXr the resulting wrong hint centre (0.72 m eye level)
  and a stale hint. The drawn-pelvis placement fix that removes that upstream discrepancy is
  source/log-validated, not body-solver-simulated.
- The reconstruction visual uses a session capture as backdrop; it is not a capture of the user's
  actual bad frame.
- The v1739 screenshot blob's identity is not proven from the image alone: a reprojection/spacewarp
  ghost of bright scene content is not excluded; the near-eye pass above covers the "very close and
  opaque hint" explanation.
- The legacy knob reproduces the pre-v1784 guard/content behavior; it is not the historical v1783
  binary.
- No headset/real-game run yet; Windows MSVC build still required.

## 9. Files / commands

- `tests/holster_icon_xr_check.cpp` — reproduction + validation GameXr sim.
- `tools/slot_icon_lab.cpp` — real-art lab; `legacy` argument for A/B; mirrors `ensure_slot_icons`.
- `src/game_xr.hpp` (`legacy_holster_icon`), `src/slot_icon.hpp` (legacy parameters),
  `src/dxgi_probe.cpp` (`build/legacy-holster`).
- Visuals under `artifacts/holster-icon-lab/`: `real_fixed.png`, `real-wrong_legacy.png`,
  `real-wrong_fixed.png`, `legacy_bad_icon.png`, `repro_front_compare.png`,
  `repro_near_eye_compare.png`, `repro_content_compare.png`; generators `make_repro_visuals.py`
  and the near-eye snippet (see commit notes).
