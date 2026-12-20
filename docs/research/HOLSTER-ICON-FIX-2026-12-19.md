# Holster hip icon: investigation and fix (v1784 candidate, 2026-12-19)

The user's clarification: this is the **mod-only gun-at-the-hip placement icon** (the game has no
such icon), and the symptom can be a **one-frame icon/content in front of the view** that is
corrected on the following frame, possibly a UI leak. This document records the investigation
after that clarification, the implemented fix, and the lab results. The earlier art/hitch analysis
is in `POST-1739-ITEM-FREEZE-AND-HOLSTER-ICON-2026-12-19.md`.

**Reproduction update:** the mod's real icons were extracted from the user's Dishonored 2 install
(`artifacts/game-art`) and the pre-v1784 failure was reproduced with them in the GameXr sim via
`build/legacy-holster` (now the pre-v1739 unguarded layer, including near-eye/close hints); the
fixed build rejects the same inputs, including a v1739-style 0.083 m near-eye hint (51.7 deg quad)
and a 0.26 m close front hint. See
[`HOLSTER-ICON-REPRO-2026-12-19.md`](HOLSTER-ICON-REPRO-2026-12-19.md).

**v1785 follow-up:** the v1784 test build still allowed a gold inside hip hint lifted ~0.36 m above
the hand to draw at chest height (tester: yellow obstruction after ~20 min). The tighter
draw-time bounds and reproduction are in
[`HOLSTER-ICON-YELLOW-2026-12-19.md`](HOLSTER-ICON-YELLOW-2026-12-19.md).

## 1. Scope and path audit

The mod-only gun icon exists in exactly one render path:

- `src/slot_icon.hpp`: composes the slot art (plate, ring, four pieces of imported game art;
  the pistol is cut from `upg_pistol_corvo_accuracy_1_l_is.bimage7`) into a 128 px RGBA image.
- `src/game_xr.hpp::ensure_slot_icons()`: composes the 3 icons x (approach, inside) once per game-art
  generation.
- `src/game_xr.hpp::holster_layer(h)`: builds the 7-8 cm quad at the hint centre in XR local space.
- `src/holster_hint.hpp` / `src/holster_rig.hpp`: pick a body place for the hand holding the gun or
  the empty hand drawing it.
- `src/dxgi_probe.cpp`: `holster_frame_update` (controls, world place), Setup `hint_pel` +
  `hint_stash` (mapping), and `publish_hints` (eye-0 begin, final XR centre).

Nothing else in the game, wheel, HUD, native art, or gizmo draws this gun icon. The audit therefore
confirms the report's premise: if the gun glyph appears, it came through `holster_layer` (or its
content is the composed slot art).

## 2. Why a hip icon can appear in front for one frame

### 2.1 The body frame was not the drawn body frame

`full_body_driver` publishes the solved body at the render camera's anchor root (`root_solved_`),
while the GPU draws the body uploaded at the last arm-upload root (`root_last_`). The v1783 session
had a **359.999 mm** difference on a walking hint frame (`hint_vs_drawn_mm.walking`, n=1); the
standing frames were ~0 mm and the root-gap metric was 0.

The code paths mixed these frames:

- `holster_frame_update` classified places and built `holster_hint_world` on `holster_frames` fed
  from `diag_.pelvis` (solve frame).
- Setup's `hint_pel` used the solve pelvis; its "root follow" computed
  `anchor_root - hip_drawn_root`. Both are the uploaded body-model root, so the step was always 0:
  `hint_root=[2521, 0]` and `hint_root_rejected=0` in the v1783 session. It never saw the real
  solve->upload step.
- `publish_hints` rebuilt hip/pouch hints on the drawn pelvis, but the Setup fallback still showed
  the solve placement, and the controls trigger/approach used solve places.
- The controls place could therefore fire for a hip the drawn body was not at; the published
  centre could disagree with the Setup centre; and a stale hint (up to 150 ms) stayed at its old XR
  position while the head/body moved.

This is enough for a one-frame wrong-place icon: a root/pelvis step of 0.36 m (or more, with a bad
frame) plus a head-height/view change can place the 7-8 cm quad in front of the face while the hand
is at the hip; the next good frame replaces it.

### 2.2 The draw-time guard was distance-only

`holster_layer` only rejected hints outside 0.20-2.0 m from the head. A hint at **0.722 m straight
ahead at eye level** passes that test exactly as a hip at 0.722 m does
(`holster_hint_closest_mm=722.122`, `holster_hint_rejected=0` in the session). The 7-8 cm quad is
~5.8-6.4 deg at that distance, large enough to read as an icon/content in the middle of the view.
There was no check that the hint was near the tracked hand using the place, no body-place zone, no
check that the hand was still using it at draw time, and no mapping-age/root-agreement drop.

### 2.3 Icon content could be foreign or opaque

The gun art is a blueprint cut. `blueprint_mask` kept the largest thick component; there was no
sanity check that it was a cutout rather than the whole image. A wrong/mis-extracted bitmap with an
opaque background or lost alpha would make the mask the full frame and `pistol_from_blueprint`
would paint a pale square instead of a pistol (the "icon content is not" part of the report).
The plate/ring/Heart/gadget art similarly had no expected-size or transparent-background check, and
`compose` did not reject an opaque frame.

### 2.4 Headset / resolution

The placement is in OpenXR local space and the quad is a fixed 7-8 cm at a fixed 128 px texture.
There is no FOV, resolution or panel-size term in the hint geometry or in `slot_icon`. A resolution
difference cannot move the quad; different headsets/runtimes matter through tracking validity,
pose/calibration and frame timing, which the draw-time hand/place guard and the root/body
consistency now cover. The content checks are also resolution-independent.

## 3. Implemented fix

All changes are in the working tree on top of the pre-existing v1783 guard changes.

### 3.1 One body frame for hint placement

- `src/full_body_driver.hpp`: `Diagnostic` now exposes the real solve->upload root step
  (`solve_to_upload_root`, `solve_to_upload_root_valid`, `solve_to_upload_root_gap_m`).
- `src/dxgi_probe.cpp::arm_collision_frame`: `holster_body_frames` is now the **drawn** body (upload
  pelvis/chest in the live frame, or the image pelvis fallback), with independent
  `pelvis_valid`/`chest_valid`. The controls thread therefore picks/classifies the same places the
  player sees.
- `src/dxgi_probe.cpp::holster_frame_update`: copies and preserves those validity flags per frame
  instead of assuming both frames came from one solve.
- `src/dxgi_probe.cpp` Setup: `hint_pel` is rebuilt on the drawn pelvis (upload in the live frame,
  `drawn_body_pelvis`, then image pelvis); `hint_chest` on the uploaded chest. The old zero-step
  root-follow is gone; the real solve->upload step is used only for a solve-frame last-resort
  fallback and the >250 mm guard (`hint_root_shift_rejected`).
- `src/dxgi_probe.cpp::publish_hints`: rebuilds on the drawn pelvis/chest, prefers the current
  upload/image, and **drops the hint** (clears it for this frame) when:
  - the Setup mapping is older than 120 ms (`hint_setup_stale`);
  - the Setup placement and the drawn pelvis disagree by >150 mm, or the live root moved >150 mm
    since the Setup (`hint_unstable_dropped`).
  The next good frame places the icon correctly. `hint_root_real` reports the real root step.

### 3.2 Draw-time place guard (the "only where it belongs" rule)

`src/holster_hint.hpp` adds pure geometry rules in OpenXR local space (+Y up):

- `hint_in_body_zone`: hips/pouches must be below the eyes (drop .12-1.15 m) and within body
  lateral/forward bounds; the Heart pocket uses a chest band (.03-.75 m drop). An eye-level/forward
  point fails.
- `hint_near_hand`: the hint must be within the tracked hand's approach distance (hip .48 m,
  pouch .45 m, Heart .44 m) and vertical close (`.40/.38/.34 m`). A 0.72 m eye-level centre while
  the hand is at the hip fails both distance and vertical checks.

`src/game_xr.hpp::holster_layer` now:

1. rejects stale (>150 ms), missing art/chain/view, epoch-mismatched, out-of-range and untracked-hand
   hints;
2. requires the hand for that side to be tracked and the hint to pass `hint_near_hand` and
   `hint_in_body_zone`;
3. counts each reason (`holster_hint_zone_rejected`, `_hand_rejected`, `_untracked_rejected`,
   `_stale_rejected`, `_epoch_rejected`, `_missing_rejected`) and keeps the existing
   `holster_hint_rejected`;
4. records the last 8 evaluated hints in `holster_hint_trace` (tick, place, icon, inside, strength,
   drawn, dist/drop/horiz/hand mm, why) for the next headset run.

### 3.3 Icon content sanity

- `src/slot_icon.hpp`:
  - `blueprint_mask`/`pistol_from_blueprint` reject a mask covering >60% of the frame or >90% of
    its width/height (an opaque/full-frame bitmap is not a pistol cutout);
  - `art_expected(art, expected_w, expected_h, min_transparent)` verifies the extraction size and a
    transparent background;
  - `compose` rejects a composition with opaque corners (an opaque plate/ring frame) and clears the
    output.
- `src/game_xr.hpp::ensure_slot_icons` checks the known extraction sizes/transparency for
  `slot_plate` (132x132), `slot_ring` (136x136), `slot_heart` (80x100), `slot_gadget` (114x114),
  `slot_gun_blueprint` (256x256). A bad piece gives **no icon at that place** instead of foreign or
  opaque content; counters `slot_art_rejected` / `slot_compose_rejected` report it.

### 3.4 Status / diagnostics added

`holster_hint_zone_rejected`, `holster_hint_hand_rejected`, `holster_hint_untracked_rejected`,
`holster_hint_stale_rejected`, `holster_hint_epoch_rejected`, `holster_hint_missing_rejected`,
`holster_hint_trace`, `slot_art_rejected`, `slot_compose_rejected`, `hint_unstable_dropped`,
`hint_setup_stale`, `hint_root_real`.

No change to the 7-8 cm quad size, 128 px texture, or wheel/HUD/native-art paths. The separate
menu-chain freeze is fixed in the combined candidate (see
[`MENU-CHAIN-FREEZE-FIX-2026-12-19.md`](MENU-CHAIN-FREEZE-FIX-2026-12-19.md)).

## 4. Lab results

| Check | Result |
|---|---|
| `tests/holster_hint_check.cpp` (new place/hand guard cases: hip accepted; 0.722 m eye-level forward rejected by body zone and hand checks; eye-level lift rejected; Heart pocket accepted) | **pass** (Linux harness) |
| `tests/slot_icon_check.cpp` (new cases: opaque full blueprint rejected; expected art size/transparency; opaque ring compose rejected) | **pass** (host g++) |
| `tests/holster_rig_check.cpp` | **pass** (Linux harness) |
| `tests/holster_icon_xr_check.cpp` — **real GameXr + simulated OpenXR runtime with the real game-art icons** (plus `build/legacy-holster` pre-v1739 A/B reproduction; hip drawn, 0.083 m near-eye / 0.26 m close / 0.72 m front / stale / corrupt art rejected; fallback synthetic art only without game-art) | **pass** (harness, clang-cl `/W4 /WX`, wine) |
| `tests/presenter_hitch_check.py` (extended pins for the v1784 guards, drawn-pelvis Setup, content checks and status fields) | **pass** |
| `tools/slot_icon_lab.cpp` with the **real extracted icons** (`artifacts/game-art`) | **6/6 composes**, pistol 128x128 (see `real_fixed.png`) |
| Same lab with bad real art (Heart = real full-screen `key_art`, gun blueprint = opaque 256 crop of `key_art`) | fixed: **2/6** (gadget only; gun/Heart empty, see `real-wrong_fixed.png`); legacy: **6/6** (foreign content, see `real-wrong_legacy.png`) |
| Full `src/dxgi_probe.cpp` compile (clang-cl 23.1.3, xwin/lld, `/W0`) and link | **success**; `build/d2vr_render_probe_holster_fix.dll` (sha256 `1a4b0827dea844c847e61af36ad313963fc05f450fce8f1b0b74c869ec59e4bc`) contains the new status fields |

The repository-wide Linux harness `run_build_cmd.py` still fails on **pre-existing dirty-tree
clang warnings/errors** unrelated to this change (`live_npc_pose.hpp` unused `w` in
`full_body_driver_check`; `-Wshadow`/`-Wmisleading-indentation`/`-Wdangling-else` in earlier
v1783 edits; `hand_weapon_contact.hpp` unused field). The full `dxgi_probe.cpp` compiles cleanly
with warnings disabled and no error is reported in the changed lines. A Windows MSVC build remains
required before release.

The menu-chain freeze fix was added after this report and is combined with the holster fix in
`build/d2vr_render_probe_v1784_candidate.dll`; see
[`MENU-CHAIN-FREEZE-FIX-2026-12-19.md`](MENU-CHAIN-FREEZE-FIX-2026-12-19.md).

### Game simulation (`tests/holster_icon_xr_check.cpp`)

The real `GameXr::present` + `holster_layer` are driven against the simulated OpenXR runtime with
the mod's **real game-art icons** when `artifacts/game-art` is present (the harness run reported
`holster sim art: REAL game-art`), falling back to synthetic art only in a clean checkout. The
harness now also runs the reproduction A/B; full details, exact outputs and reconstruction visuals
are in [`HOLSTER-ICON-REPRO-2026-12-19.md`](HOLSTER-ICON-REPRO-2026-12-19.md). Fixed build trace:

- **Correct hip hint** (hand 0 at `(0.20, 1.00, -0.25)`, head `(0, 1.65, 0)`, hint at the hand):
  `drawn:1`, `dist_mm:724.6`, `drop_mm:650`, `horiz_mm:320.2`, `hand_mm:~0`, `why:"ok"`;
  `holster_hint_layers=1`, `holster_hint_rejected=0`.
- **Stale hint after the head drops to 1.05 m** (the same hip hint, now 50 mm below eye level):
  rejected by the body-place zone, `why:"zone"`; no layer.
- **Very close (0.083 m from the head)**: rejected by the near-field guard (`hint_min_eye_m = 0.20`),
  `why:"range"`; no huge/opaque quad.
- **Close (0.26 m in front, hand at the hip)**: passes range but is rejected by `hint_near_hand`,
  `why:"hand"`; 0.26 m is ~18 deg for a 0.08 m quad, still too close to draw.
- **Eye-level 0.72 m in front** (the point the v1783 distance-only guard accepted, hand still at the
  hip): `drawn:0`, `dist_mm:723.4`, `drop_mm:70`, `horiz_mm:720`, `hand_mm:772.9`, `why:"hand"`;
  `holster_hint_layers` stays 1, `holster_hint_rejected=1`, `holster_hint_hand_rejected=1`.
- **Bad real art** (wrong Heart + opaque 256 crop of real key art as the gun blueprint):
  `slot_art_rejected=2`; the hip hint is not drawn (`why:"missing"`), so no foreign content;
  `holster_hint_layers` stays 2 (only the valid hip frames).
- `chain_ops_in_frame=0`, protocol errors 0; harness build and run pass with `/W4 /WX`.

Legacy A/B (`build/legacy-holster`, pre-v1739 unguarded) reproduces the old behavior with the same
real icons: the 0.72 m eye-level front hint is drawn at `(0, 1.58, -0.72)`, size 0.08 m, for one
frame and the next frame is corrected to the hip; a near-eye hint at `(0, 1.63, -0.08)` (0.083 m,
51.7 deg quad) and a 0.26 m close front hint are drawn huge/opaque; a stale hint after the head
drops is drawn near eye level; and the bad real art is composed and drawn (`slot_art_rejected=0`,
foreign icon content).

## 5. Retest instructions and acceptance

The combined candidate DLL is `build/d2vr_render_probe_v1784_candidate.dll` (clang-cl, local). It
is not headset-validated; no game was launched.

1. Put the candidate in place (or build with MSVC from this source) and approach the hip with a gun
   or empty hand while looking away from the hip, walking, crouching/standing, after a hitch and
   after a Blink.
   Also watch for any very-close/opaque icon frame (the v1739 near-eye class): `holster_hint_trace`
   should show `why:"range"` for < 0.20 m or `"hand"`/`"zone"` for a misplaced close hint, with no
   layer drawn. For a v1739 install, `build/no-holster-hint` is the A/B that proves whether a frame
   belongs to this path.
2. Pass: no gun icon in front of the view; a correct hip icon may appear at the drawn hip
   (lower-left/lower-right when looking down); no other icon path shows it.
3. Status checks:
   - `holster_hint_trace`: for every drawn hint (`drawn:1`), `hand_mm` is small (within the place
     approach), `drop_mm` matches the body place, `why:"ok"`; any wrong frame shows its `why`
     (`range`, `hand`, `zone`, `untracked`, `epoch`, `stale`, `missing`).
   - `hint_vs_drawn_mm.walking` max should now be near 0 (was 359.999); `hint_unstable_dropped` /
     `hint_setup_stale` should be 0 normally; `hint_root_real` reports the real step.
   - `slot_art_rejected` / `slot_compose_rejected`: if non-zero, the imported art is wrong for that
     key (the icon is intentionally hidden rather than shown as foreign content).
4. If the gun image still appears in front and `holster_hint_layers` is 0 / `holster_hint_trace`
   shows no drawn hint on that frame, that is a different source from the mod-only icon path and
   needs a capture plus the status file. `build/no-holster-hint` remains the definitive A/B.

## 6. Caveats

- No headset/gameplay validation was performed (per policy); all headset claims are code +
  lab only.
- "Content inside the icon in front" could be either the quad at a wrong-place frame or bad slot
  content; both are addressed, but without a trace from the offending frame the exact split is
  unproven.
- The `slot_icon` art checks assume the extracted art has a transparent background and the
  documented sizes. If a user's import is valid with a different format, `slot_art_rejected` will
  say so; the thresholds (plate .12, ring .25, Heart/gadget .05, blueprint .15 transparent) are
  deliberately low.
- The menu-chain freeze fix (v1693 pre-emptive menu-chain sleep) is not in this change.
