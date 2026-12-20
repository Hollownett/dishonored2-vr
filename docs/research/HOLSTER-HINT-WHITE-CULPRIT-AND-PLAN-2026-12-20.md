# White gun-hip holster icon on v1785: culprit, feature flags and plan (2026-12-20)

Follow-up to [`HOLSTER-HINT-LAUNCHER-DEFAULT-2026-12-20.md`](HOLSTER-HINT-LAUNCHER-DEFAULT-2026-12-20.md)
and [`HOLSTER-ICON-YELLOW-2026-12-19.md`](HOLSTER-ICON-YELLOW-2026-12-19.md), after the tester's
v1785 report:

> "It's still there I didn't saw yellow one at least 😉 ... And your workaround with specific file
> name in mod folder works ... Personaly I don't need to see this holsters ..."

The user's clarification: **this is only the gun hip holster icon, not a grenade or a Heart icon.**

**Status:** analysis and plan. The v1786 launcher change hides the icons by default
(`build/no-holster-hint`) and its D2 DLL was unchanged from v1785; the white/Addemire frame itself
was not captured, so the exact placement path is still split between the code-consistent hypotheses
below (H1/H2/H3); the trace needed to decide is specified in §6, and §9 covers why a clean PC may
not reproduce it. The v1787 candidate then makes the gun hip hint inside-only (see the Update
below).

**Update (fix implemented):** hip-place hints are now **inside-only** — `holster_hint::pick` only
selects a hip when the hand is inside the 0.17 m place, `holster_layer` rejects any hip hint with
`inside=false` (`why:"approach"`), and the hip draw band is tightened to 0.20 m hand / 0.18 m
vertical / 0.55 m horizontal. The pale approach hip icon (reported on the gun hip; a gadget
stowed at a hip uses the same place) can no longer render in the normal build; belt-pouch and
Heart approach hints are unchanged. Implementation, tests and sim output are in
[`HOLSTER-HINT-INSIDE-ONLY-FIX-2026-12-20.md`](HOLSTER-HINT-INSIDE-ONLY-FIX-2026-12-20.md).

## 0. Bottom line

1. **The remaining icon is the mod's own gun-hip holster hint in its pale `approach` state**, not
   the game's HUD/native art. `slot_icon::compose` maps `inside=false` to the cream ring + pale gun
   (looks **white**); `inside=true` maps to the gold ring + warm gun (looks **yellow**). v1785
   tightened both bands, but the white/approach band is still much looser than the gold/inside one
   and has no draw-time sim coverage; the white path is still drawn.
2. **Only the gun hip appears** because D2's pistol lives in the left hand and holsters on the left
   hip. An empty left hand near that loaded hip gets a draw hint; the hip draw hint has **no
   settle/motion gate** (unlike the Heart pocket, which waits for `Settle`), and a pouch hint needs
   a stowed gadget. A hand resting by the left hip therefore triggers the white gun icon by itself;
   the other two icons have no passive trigger here.
3. **"From start in Addemire" is state, not map code.** The hint is eligible whenever the hip is
   loaded (`hip_full` → `hip_loaded` or a parked gun copy) and the hand is in the hip's 0.374 m
   approach ring (or a gun is in hand near its hip). `hip_loaded` is set when the pistol is
   drawn/holstered and is **not reset on load** (`holster_forget_epoch` resets the rig/pouches, not
   `hip_loaded`); a continuous Karnaka→Addemire session can therefore have a loaded hip and a
   resting left hand at Addemire's start. On Karnaka the gun/hand state was different, so the hint
   was not eligible. The logs were from Karnaka, so the Addemire frame is not in them.
4. **v1785 closed the 0.36 m raised class for both states, but left the approach/white band much
   looser than the inside/gold one.** v1785 moved inside to 0.22 m hand / 0.19 m vertical, approach
   from 0.48/0.40 to 0.42/0.32, and hip minimum drop from 0.12 m to 0.40 m. The v1784 raised gold
   (+0.36 m) now fails at hand and zone, and a +0.36 m approach also fails. But the approach band
   still accepts a white hint raised **~0.25–0.29 m** above a hand 0.20 m from the hip, or shifted
   **up to ~0.22 m forward** (or forward+up combinations up to the 0.42 m hand radius). In the
   real bind-pose frame a pure +0.294 m lift lands 0.453 m from the eye, 62° below the horizon
   (45° below a -17° gaze, just inside the 46° half-FOV) and ~8.9° wide; a +0.10 m forward /
   +0.29 m up combination lands 0.467 m from the eye, 43° below that gaze. The v1785 unit test
   explicitly accepts an approach hint **0.30 m above** the hip (`tests/holster_hint_check.cpp:101`);
   the GameXr sim only added a raised **`inside=true`** (gold) case; there is no draw-time
   raised/forward approach/white case.
5. **Feature flags:** the only clean switch is `no-holster-hint` (the tester's file). There is **no
   "legacy icons" option** and no native-icon setting. `legacy-holster` and the `legacy-hint-*`
   knobs are A/B placement/guard knobs and do not hide the icon (and `legacy-holster` makes
   misplacement possible again). v1786 exposes `no-holster-hint` as **Comfort → Hide holster hint
   icons**, default on, and fixes the existing-home seeding bug in `ModHome.Install`. Check the
   tester's `%LOCALAPPDATA%\DishonoredVR\build` for a stray `legacy-holster`/`legacy-hint-*` file
   and remove it; those are debug A/B knobs, not icon settings. **If `legacy-holster` was present
   during the v1785 test, the v1784/v1785 guards were bypassed entirely** — remove it and retest
   before judging the fix.

## 1. What is drawing the icon (established)

The mod-only gun-at-the-hip image exists in exactly one render path:

- `src/slot_icon.hpp`: composes the 128 px slot image from the imported game art.
- `src/game_xr.hpp::ensure_slot_icons` (`:1499`) composes 3 icons × (approach, inside).
- `src/holster_hint.hpp` / `src/holster_rig.hpp`: choose the body place and `inside` state from the
  tracked hand.
- `src/game_xr.hpp::holster_layer` (`:1461`) draws the 7 cm (approach) or 8 cm (inside) quad.
- `src/dxgi_probe.cpp::holster_frame_update` (`:7861`) picks the hint; `publish_hints` (`:7690`)
  places it on the drawn pelvis/chest and maps it to XR.

Nothing else draws the gun icon: no native HUD, wheel, gizmo or native art path consumes
`slot_icon`/`HintIcon`. The tester's `build/no-holster-hint` workaround making the icon disappear
confirms it is this path.

The pale/white vs gold/yellow states are not a rendering accident:

| state | `inside` | ring tint (`slot_icon.hpp:159,176`) | gun tint (`:180`) | alpha | quad (`game_xr.hpp:1497`) | looks |
|---|---:|---|---|---:|---:|---|
| approach | `false` | `ring_cream` (237,227,209) | neutral pale | 0.35–0.70 (`holster_hint.hpp:110`) | 0.07 m | **white/pale** |
| inside | `true` | `ring_gold` (255,204,92) | warm `{1,.86,.5}` | 1.0 | 0.08 m | **yellow/gold** |

`hint.inside` is `d < radius` in world space (`holster_hint.hpp:109`; hip radius 0.17 m). The
approach state is the 2.2×/0.374 m ring around the place (`approach_scale=2.2`, `:17`). A hand that
is near the hip but not inside the 17 cm place radius therefore shows a **white** icon; a hand
inside shows **gold**.

## 2. Why only the gun hip (established by the eligibility code)

`holster_frame_update` picks the nearest place for each hand (`src/dxgi_probe.cpp:7925-7938`):

- **Gun in hand**: `usable(HeldKind::gun, ...)` returns only that hand's hip (`src/holster_hint.hpp:89`).
- **Empty hand**: `usable(empty, ...)` allows a pouch only when a gadget is stowed there
  (`pouch_key_at(p)!=nullptr`), and the Heart pocket only after `pocket_settle` (`dxgi_probe.cpp:7929-7934`).
  In addition, `dxgi_probe.cpp:7936` directly allows the **own hip when `hip_full(own)`** — a gun
  holstered on the engine hip or a parked copy (`hip_full`, `:7654-7655`) — **without any settle gate**.

D2's pistol is the slot-1/left-hand item (`src/dxgi_probe.cpp:12630`: "Powers, pistol and crossbow
live in the left hand"; gun holster is the left hip, `:19282`). So:

- An **empty left hand resting near the left hip** while the pistol is holstered shows the gun icon
  by itself. This is the same failure class as v1548's "the Heart icon sometimes appears by itself"
  — the Heart got a `Settle` gate (inside, <0.6 m/s, 150 ms); the hip draw hint did not.
- A hand holding the gun near its own hip (stow) also shows the gun icon.
- A grenade icon needs a stowed gadget plus the hand near the belt; the Heart icon needs the hand
  settled inside the chest pocket. Neither is a resting-hand position, so neither appears.

That is why the report is specifically a **gun hip** icon and not a grenade or Heart icon.

## 3. Why white, and why "from start in Addemire"

There is no mission-specific code in the hint path. Eligibility depends on game state:

1. `hip_loaded` is set true while the slot-1 gun is in hand (`dxgi_probe.cpp:19561`) and stays true
   when the gun is holstered/not in hand; it is cleared only by another slot-1 item or a hip swap
   (`:19561`, `:19769`). It is not cleared by the load/death reset (`holster_forget_epoch` at
   `:11902` resets `holster_rig`/pouches at `:7863`, not `hip_loaded`).
2. A continuous Karnaka→Addemire session that has used and holstered the pistol therefore reaches
   Addemire with `hip_loaded` true and the pistol at the left hip. If the left hand rests within
   0.374 m of the left hip at mission start, `pick` returns the approach (white) hip hint from the
   first gameplay frames. If the game starts Addemire with the gun already in the left hand, the
   `HeldKind::gun` branch is likewise eligible as soon as the hand is near the hip.
3. On Karnaka, a fresh session starts with `hip_loaded=false` until the gun is drawn/holstered; if
   the gun was not yet holstered or the hand was not near the hip, no hint became eligible. The
   tester's Karnaka-only logs therefore cannot contain the Addemire frame.

This is a **hypothesis until a trace is captured**; `sword_grip.gun[3]` in the status is `hip_loaded`, and
`holster_hint_trace` records `inside`, `drawn`, `drop_mm`, `hand_mm` and `why`. A white trace with
`drop_mm ≈ 650`, `hand_mm ≈ 200–300`, `dist_mm ≈ 700` means a correctly placed resting-hand
approach hint. A white trace with `drop_mm ≈ 400–450`, `hand_mm ≈ 300–360`, `dist_mm ≈ 500–560`
means a raised/misplaced approach hint (§4).

## 4. Why the v1785 sim passed while white remains

### 4.1 v1785 tightened both bands, asymmetrically

v1785 changed `src/holster_hint.hpp:45-54`:

| hip band | v1784 | v1785 approach (`inside=false`) | v1785 inside (`inside=true`) |
|---|---:|---:|---:|
| hand distance / vertical | 0.48 m / 0.40 m | **0.42 m / 0.32 m** | **0.22 m / 0.19 m** |
| minimum drop below eye | 0.12 m | **0.40 m** | 0.40 m |
| range | 0.20–2.0 m | 0.30–2.0 m | 0.30–2.0 m |

So v1785 did tighten the approach case (0.48/0.40 -> 0.42/0.32, min drop 0.40): the v1784 +0.36 m
class is now rejected for white as well as gold. What remains is a large **asymmetry**: the
approach band is still 0.42 m hand radius and 0.32 m vertical (vs 0.22/0.19 inside, and vs the
0.374 m approach ring itself), and `min_drop=0.40` leaves ~0.25–0.29 m of upward slack.

The v1785 test suite only exercises the raised **gold** hint: `tests/holster_hint_check.cpp:93-102`
expects a +0.36 m inside hint to be rejected and **explicitly expects an approach hint 0.30 m above
the hip to pass** (line 101). `tests/holster_icon_xr_check.cpp` has only `raised` with
`inside=true`; there is no draw-time raised/forward approach case in either test.

### 4.2 What still passes (probe with the real guard functions)

A probe compiled against `src/holster_hint.hpp` called the same `hint_in_view_range` /
`hint_near_hand` / `hint_in_body_zone` functions `holster_layer` uses. Geometric frames:

- **test/sim frame** (v1784/v1785 docs): eye `(0,1.65,0)`, hip `(0.20,1.00,-0.25)`, hand 0.20 m
  toward the eye `(0.20,1.00,-0.05)` (approach, `inside=false`, strength 0.6485).
- **real bind-pose frame**: eye `(0,1.70,0)`, hip `(0.21,1.005,0)`, hand 0.20 m toward the eye
  `(0.21,1.005,0.20)`.
- View angle below horizon is `atan2(eye.y-hint.y, horizontal)`; the headset vertical half-FOV is
  ~46° and typical head pitch is ~-17°, so `below_horizon - 17°` within 46° is in view.

| hint state / shift | binding guard | where it lands |
|---|---|---|
| **true hip** (test/sim frame) | - | 0.725 m from eye, drop 650 mm, **63.8° below horizon** (46.8° below -17° gaze: at/outside edge) |
| **white approach, pure up +0.249 m** (test frame) | `min_drop=0.40` | 0.513 m from eye, drop 401 mm, **51.4° below horizon** (34.4° below gaze: in lower view), ~7.8° wide |
| **white approach, forward +0.219 m at hip height** (test frame) | hand distance 0.42 | 0.827 m from eye, drop 650 mm, **51.8° below horizon** (34.8° below gaze: in lower view), hand_mm 419 |
| **white approach, forward +0.14 / up +0.245 m** (test frame) | hand distance 0.419 | 0.597 m from eye, drop 405 mm, **42.7° below horizon** (25.7° below gaze: well inside lower view), ~6.7° wide |
| **true hip** (real bind frame) | - | 0.726 m from eye, drop 695 mm, **73.2° below horizon** (56.2° below gaze: outside) |
| **white approach, pure up +0.294 m** (real bind frame) | `min_drop=0.40` | 0.453 m from eye, drop 401 mm, **62.3° below horizon** (45.3° below gaze: just inside), ~8.9° wide |
| **white approach, forward +0.10 / up +0.29 m** (real bind frame) | hand distance 0.417 | 0.467 m from eye, drop 405 mm, **60.1° below horizon** (43.1° below gaze: inside lower view), ~8.6° wide |
| **gold inside, pure up ~+0.19 m** (hand at hip) | `max_vertical_inside=0.19` | ~0.55–0.56 m from eye, ~8.2–8.4° wide; >0.19 m rejected |

The +0.36 m v1784 class is rejected by v1785 for both states (approach: hand vertical 360 > 320 and
drop 290 < 400; inside: vertical 360 > 190 and drop 290 < 400). The remaining **white** slack is
not just vertical: the 0.42 m hand radius allows a forward/lateral shift of the hint relative to a
near hand (e.g. +0.22 m forward at hip height in the test frame, or forward+up combinations),
which moves the icon from 64–73° below the horizon into the **lower view at normal/slightly-down
gaze**. That is the same visual obstruction class as the v1784 raised gold hint (0.43 m from the
eye); the inside/gold guard rejects the same upward displacement at >~0.19 m and a forward shift
at >~0.22 m, which is why the tester can see **white now, not yellow**.

Trace values for the discriminating white cases:

| case | `inside` | `dist_mm` | `drop_mm` | `horiz_mm` | `hand_mm` | `strength` |
|---|---:|---:|---:|---:|---:|---:|
| correct hip approach (test frame) | 0 | 724.6 | 650 | 320 | 200 | 0.6485 |
| forward +0.219 m at hip height (test frame) | 0 | 826.7 | 650 | 511 | 419 | 0.6485 |
| raised +0.249 m (test frame) | 0 | 513.1 | 401 | 320 | 319 | 0.6485 |
| forward+0.14 / up+0.245 (test frame) | 0 | 597.0 | 405 | 438 | 419 | 0.6485 |
| pure up +0.294 m (real bind frame) | 0 | 452.7 | 401 | 210 | 356 | 0.6485 |
| correct gold inside (test frame) | 1 | 724.6 | 650 | 320 | 0 | 1.0 |

A **large `hand_mm` with normal `drop_mm`** points to a forward/lateral shift; a **small `drop_mm`
with moderate `hand_mm`** points to a raised hint; **normal `drop_mm` + moderate `hand_mm`** is the
correct resting-hand approach hint.

### 4.3 What the upstream consistency checks do and do not catch

`publish_hints` (`dxgi_probe.cpp:7690-7750`) drops the hint if the Setup mapping is >120 ms stale,
the Setup pelvis and the drawn pelvis disagree by >150 mm, or the live root moved >150 mm since
Setup. It rebuilds hip hints on the drawn pelvis (`:7738-7747`). That catches the large **inconsistent**
root step from v1783, but not:

- a **consistent** body/pelvis/solve error (Setup and drawn share it) of ~0.2–0.3 m;
- an error below the 150 mm gap thresholds;
- a hint taken through the Setup fallback or the head fallback (`holster_rig.hpp:91-101`; the hip
  fallback is `head - 0.62 m up + 0.20 m side`), when the body frames are unavailable;
- the first frames after a load (`holster_forget_epoch` / stale body) before the drawn body settles;
  `holster_body_frames` is not cleared on load, so a pre-load pelvis can persist for up to 250 ms.

In those cases the draw-time `hint_near_hand` is the last line, and its approach branch is the
loose one quantified above.

### 4.4 Simplest alternative: the hint is at the true hip

For brevity: **H1** = correctly placed approach hint at the true hip with the resting hand;
**H2** = raised and/or forward-shifted approach hint still passing the loose approach guard;
**H3** = other placement/load paths (head fallback, pre-load stale pelvis, stale `hip_loaded`).

A correctly placed approach hint at the left hip is **still drawn by design** whenever a loaded
left hip and an empty left hand within 0.374 m coincide (no settle gate). That icon is white
(`inside=false`), 7 cm, alpha ~0.65. It is normally outside a forward view (a hip is ~64–73° below
horizontal at head pitch ~-17° and the FOV half-angle is ~46°), so it is visible when the player
looks down at the hip — expected placement. If the tester saw white while looking forward, this
case is unlikely, and the raised/forward/mapping hypothesis (§4.2–4.3) is the better fit. The trace
distinguishes them (§6). Note also that the `no-holster-hint` A/B and the user's "only gun hip"
observation fit H1 best; H1 is the leading explanation, H2 is the leading explanation for a white
icon that is clearly displaced into a forward view.

### 4.5 Confound to rule out first: `build/legacy-holster`

The v1785 release notes offered `build/legacy-holster` as the headset A/B knob that restores the
pre-v1739 unguarded layer. It is a manual file in `%LOCALAPPDATA%\DishonoredVR\build` and nothing
removes it automatically. If it is present:

- `GameXr::legacy_holster_icon=true`; `holster_layer` skips the range, epoch, hand and body-zone
  guards (`game_xr.hpp:1481-1490`) and `ensure_slot_icons` skips the art checks (`:1507-1525`).
- Every white raised/forward/near-eye hint that v1785 is supposed to reject is drawn again; the
  v1785 fix is effectively not running. With bad art it can also render a pale foreign square.
- Therefore, if the tester created `legacy-holster` for the v1785 A/B and left it there, that alone
  explains white (and yellow) hints and invalidates the guard result. **Remove it and retest**
  before concluding v1785 still has a white-hint bug.

`legacy-hint-place`, `legacy-hint-root`, `legacy-hint-live`, `legacy-body-pelvis` and `left-hip-only`
also alter placement and should be removed for a clean test. `no-holster-hint` hides the hints
regardless, which is why the tester's workaround worked even if a legacy file was present.

## 5. Feature flags: what can help, what does not

No "legacy icons" feature exists (the launcher has 79 features; only `no-holster-hint` and
`no-vr-glyphs` touch icons/glyphs at all). The launcher's legacy-named rows and the build-only
`legacy-*` knobs are for other behaviours; the only clean switch for the hint quad is
`no-holster-hint`. The row lives on the **Features** page under **Comfort** (not the main Settings
list); it is read once at DLL start, so a change takes effect on the next VR start.

| flag | where | what it actually changes (code) | hides the white gun-hip icon? |
|---|---|---|---|
| `no-holster-hint` (`Hide holster hint icons`, Comfort) | launcher v1786 default **on**; hand-made `build/no-holster-hint`; read `dxgi_probe.cpp:23247`, checked `:7925` | `holster_hint_enabled=false` → `holster_frame_update` publishes no hint; gun/gadget/Heart hint quads hidden; holstering/drawing/stowing unaffected | **Yes — the definitive switch.** Tester's workaround; now a launcher row; off removes the file and shows icons again |
| `no-holster-draw` (`Take items from the belt`) | launcher Interaction | `holster_draw_enabled=false`; gates the empty-hand pouch/Heart branches only. The own-hip `full` clause (`dxgi_probe.cpp:7936`) and the gun-in-hand branch (`holster_hint.hpp:89`) ignore it | **No**; also changes drawing |
| `no-gadget-stow`, `no-heart-pocket` | launcher Interaction | only their own hint/gameplay branches | No (gun hint unaffected) |
| `build/holster-places` (manual file) | **build-only**, not launcher-exposed; e.g. `hip 0 0.21 -0.05 0` | sets a place's radius to 0 → `HolsterRig::centre` returns nullopt and `pick` skips it (`holster_rig.hpp:81-85`, `holster_hint.hpp:106`). Hip radius 0 removes hip hints while keeping pouch/Heart hints | **Partial, experimental, not tested**: hip hints (gun and loaded-hip draw) go away; hip gadget stow and pouch-vs-hip priority also change because `classify` no longer sees the hip. Gun draw/holster uses a separate hip path (`dxgi_probe.cpp:12825`, `:19283`, `:19509`). Only for a developer who wants to hide just the hip hint without code changes |
| `legacy-hip-place` (`Holstered gun moves with the body`) | launcher Interaction | `hip_carry_on_` (`native_weapon_hands.hpp:934`); moves the physical holstered gun, not the hint quad | No |
| `legacy-shoulder-zone` (`Shoulder holster follows the body`) | launcher Interaction | shoulder zone only | No |
| `legacy-holster` | **build-only** A/B (`dxgi_probe.cpp:22492`, `game_xr.hpp:3676`) | disables the v1784/v1785 range/epoch/hand/zone/content guards (pre-v1739 unguarded layer); with bad/opaque art it can also compose a pale foreign square | **No; makes it worse** (near-eye/close/raised/front cases reproduce). A/B only; check the tester's build folder for a stray file |
| `legacy-hint-place`, `legacy-hint-root`, `legacy-hint-live` | **build-only** A/B (`dxgi_probe.cpp:23247`) | old hint placement sources (Setup fallback, solve-frame root, render-begin frame) | No; placement-only A/B, default v1784 placement is the consistent one |
| `legacy-body-pelvis`, `legacy-tick-skin`, `left-hip-only` | **build-only** A/B | body/pelvis source, draw-time hint publication, or forced left hip; hints are still selected and drawn | No; placement/body A/B only |
| `no-vr-glyphs` (`Quest button labels`) | launcher Interface | controller button glyph textures | No; unrelated |
| `dual-wield` | launcher Experimental | changes which arm carries slot 1 / which hip a gun may use | No hide; can change which hand/hip shows it |
| `full-body` off (`Full body and tracked arms`) | launcher Hands | `full_body_requested=false`; `arm_collision_frame` (which alone publishes `holster_frames`/head at `dxgi_probe.cpp:11774-11805`, called only under `full_body_requested && tracked_arms_requested` at `:14643`) does not run → `fresh` is false → no hint is picked | **Incidentally yes, but not a workaround**: it disables the core full-body/tracked-arms feature. The tester seeing icons confirms full body/tracked arms is on. Do not recommend |
| `diagnostics` (`Save diagnostic logs`) | launcher Logs | **full** `xr-live-status.json` (motion slice 5) includes `holster_hint_trace`, `holster_hint_*` counters, `hint_*`, `sword_grip.gun[3]` (`hip_loaded`), `holsters`, `slot_art_rejected`; with diagnostics off the brief status has **none** of these | No; required to capture the white frame |

The tester's `build/no-holster-hint` file is exactly what v1786 now creates through the launcher;
existing homes are seeded because `ModHome.Install` now calls `Features.Apply` outside the
null-conditional log call (v1786 fix, verified with a v1785→v1786 home upgrade). Other unrelated
flags (`no-overlay-skip`, `no-hand-body`, `no-physical-crouch`, `no-weapon-*`, `no-vr-glyphs`, HUD
size, crosshair) do not gate hint selection or the holster layer. `slot-*` build knobs are
frame-pacing reservation slots, not icon slots. Check for stray
`%LOCALAPPDATA%\DishonoredVR\build\{legacy-holster,legacy-hint-*,legacy-body-pelvis,left-hip-only,holster-places}`
files; none are launcher-created.

## 6. Plan

### P0 — immediate (done in v1786)

- Keep the default-hidden launcher option (`Comfort → Hide holster hint icons`, default on).
  This matches the tester's request and removes the obstruction without touching gameplay.
- Check the tester's `%LOCALAPPDATA%\DishonoredVR\build` for `legacy-holster`, `legacy-hint-*`,
  `legacy-body-pelvis`, or `left-hip-only`; remove any found. `legacy-holster` disables the
  v1784/v1785 guards and slot-art checks, so its presence invalidates any guard test.
- Headset verification: with default on, no icon in Addemire/Karnaka; draw/holster/stow still work;
  unchecking restores the icon; existing home gets the new default on next launcher start.
- Record that D2 DLL code is unchanged from v1785; the white/approach path is hidden, not root-fixed.

### P1 — identify the exact white placement (if the tester can re-enable icons)

1. With `Hide holster hint icons` **off** and **diagnostics on**, reproduce the Addemire start and
   capture `%LOCALAPPDATA%\DishonoredVR\artifacts\xr-live-status.json` (turn on **Save diagnostic
   logs** under Features; the diagnostics-off brief status has none of the hint fields). Make sure
   no stray `legacy-holster`/`legacy-hint-*` file is in `build`. The 8-entry `holster_hint_trace`
   keeps the last evaluated hints, and status is written about once per second; if the icon is a
   brief start-of-mission flash it may be overwritten before the snapshot, so capture promptly or
   add a persistent last-drawn record (P2.4).
2. Read:
   - `holster_hint_trace`: white = `inside:0`; expect `place:3` (hip_left), `icon:1` (gun),
     `drawn:1`, `why:"ok"`, with `dist_mm`, `drop_mm`, `horiz_mm`, `hand_mm`, `strength` (0.35–0.7
     for approach). `place:4` would be hip_right; `icon:2` the grenade; `icon:0` the Heart.
   - `sword_grip.gun[3]` = `hip_loaded`; `holsters.place` / `holsters.dist_mm` (note: `classify`
     ignores the hip for empty hands, so `holsters.place` can read `"none"` even while the hip hint
     fires — use `holster_hint_trace.place`); `left_equip`, `hand_weapon_bits`;
     `holster_hint_layers`/`_rejected` and the per-reason counters; `holster_hint_closest_mm`
     (session-cumulative: <~650 mm would indicate a raised white hint was drawn; ~725 mm means only
     correct hip hints). `hint_unstable_dropped`, `hint_setup_stale`, `hint_root_real`,
     `hint_vs_drawn_mm`, `pose_epoch`, `reference_epoch`; `full_body` / body-frame freshness fields
     for the same frames.
3. Discriminate:
   - `drop_mm ≈ 650`, `hand_mm ≈ 200`, `dist_mm ≈ 725`, `horiz_mm ≈ 320` (test frame) or the real
     bind equivalents (`drop_mm ≈ 695`, `hand_mm ≈ 200`, `dist_mm ≈ 726`, `horiz_mm ≈ 210`) → the
     hint is at the true hip; the white icon is the resting-hand approach hint (H1: missing
     settle/intent gate). Check whether it is visible only when looking down at the hip; move the
     left hand away — it should disappear.
   - `drop_mm ≈ 400–450`, `dist_mm ≈ 450–560`, `hand_mm ≈ 315–360` → raised approach hint (H2:
     body/pelvis/mapping shift within the loose approach guard).
   - `drop_mm ≈ 650`, `hand_mm ≈ 400–420`, `dist_mm/horiz_mm` larger than the true hip (e.g.
     `dist_mm ≈ 827`, `horiz_mm ≈ 511` in the forward+0.22 m example) → **forward-shifted** approach
     hint; this can put a hip-height white icon into the lower view at normal gaze. Check
     `hint_*`/fallback counters and whether it happens at load, after walking/leaning, or with a
     fallback.
   - If the trace has `drawn:0` with a `why` on the frame the icon is visible, the quad did not come
     from `holster_layer` then; re-check the native paths. (The `no-holster-hint` A/B already says
     the obstruction follows this path.)
4. Ask the tester (if willing) for: whether the gun is in hand or holstered at Addemire start;
   whether the icon is at the hip or higher (waist/chest); whether it disappears when the left hand
   moves away; whether it only appears while looking down; and a screenshot/capture of the frame.

### P2 — root fixes for the next DLL (if the icons are to remain usable when re-enabled)

1. **Empty-hand loaded-hip intent gate.** Apply the existing `Settle` pattern (v1548 Heart) to the
   empty-hand hip draw branch, or show the empty-hand hip hint only once the hand is inside the hip
   radius / moving toward it. This removes the white icon from a resting hand at Addemire start
   while keeping the gold inside cue when actually reaching for the gun.
2. **Tighten the approach/white draw guard, including forward/lateral slack.** Lower the hip
   approach vertical bound from 0.32 m to ~0.18–0.20 m, and tighten the hand radius / expected
   place (e.g. require the hint to be within ~0.10–0.12 m of the place predicted from the current
   drawn pelvis, not merely within 0.42 m of the hand). Consider raising the standing hip minimum
   drop from 0.40 m to ~0.50 m after checking crouch cases. Update
   `tests/holster_hint_check.cpp:101`, which currently accepts a 0.30 m vertical offset. Add
   `raised_approach` (`inside=false`, +0.25/+0.30 m) and `forward_approach` (+0.20 m forward) cases
   to `tests/holster_icon_xr_check.cpp` (and the host guard test) so the white variant gets the
   same regression coverage as the gold one.
3. **Placement/frame consistency and load state.** Prefer the drawn body for hip hints (do not pick
   from the head fallback when the body frame is not ready); clear `holster_body_frames` on
   `holster_forget_epoch`; require an explicit `expected_centre` on the hint and reject a draw that
   differs by more than ~0.10–0.12 m. In parallel, validate/clear `hip_loaded` (and `hip_side` /
   `hip_kind`) on load or re-derive eligibility from observed game state, so a carried-over hip
   latch cannot make the hint eligible from the first frames of a new mission (watch for regression
   to the mod's parked-gun display; reset only after validating the game state).
4. **Always-on diagnostic / persistent last-drawn record.** Add a compact `holster_hint` block to
   the **brief** (diagnostics-off) status: `layers`, `approach_drawn`, `inside_drawn`, `rejected`,
   `closest_mm`, `hip_loaded`, and the last 2–4 `holster_hint_trace` entries (plus a persistent
   last-drawn entry so a start-of-mission transient is not overwritten before the 1 Hz snapshot).
   The current trace is only in the full diagnostics status and holds only the last 8 evaluated
   hints; a tester should not have to run heavy diagnostics to prove a one-icon bug.
5. **Optional design:** approach hints only while the hand is moving toward the place (intent),
   gold inside hints when the hand is inside; this keeps reach/draw feedback without a resting-hand
   icon. Decide after P1 shows whether H1 or H2 (or both) is real. If only the white gun-hip icon
   should go while keeping pouch/Heart hints, the manual `build/holster-places` hip-radius-0 trick
   (or a small gun/approach-only switch at `dxgi_probe.cpp:7925`) is the only no-code/partial
   option today; it is untested and changes hip gadget stow.

### P3 — validation

- Host: `tests/holster_hint_check.cpp` + new raised-approach/rest-hand cases; `tests/slot_icon_check.cpp`.
- GameXr sim: existing 13/13, plus raised/forward `inside=false`, rest-hand gate, and corrected hip
  cases; `build/legacy-holster` remains A/B reproduction only.
- Headset: icons off (default) on Addemire/Karnaka; icons on with diagnostics for the trace; reach
  to draw/holster (gold/white should follow the hand); rest hand near holstered gun (no white if
  the settle gate lands); walk/crouch/lean/Blink/load; gadget and Heart hints unaffected.
- Acceptance: with the fix, a white gun icon while the hand is resting away from the hip, raised
  above the hip, or shifted forward is gone; a correct inside/approach hint still appears when
  reaching; the default option hides all hint icons and leaves holstering/drawing unchanged.

## 7. Proven vs unproven

- **Proven by code:** the icon can only be the mod's `holster_layer` path; white = `inside=false`
  approach; the gun hip is the unique passive empty-hand trigger (no settle gate); v1785 rejects
  the v1784 +0.36 m raised class for both states; approach hints can still be raised ~0.25–0.29 m
  or shifted forward/up up to the 0.42 m hand radius and drawn at ~0.45–0.60 m from the eye (actual
  guard functions); `no-holster-hint` is the only clean switch; no legacy-icon feature exists.
- **Not proven without the Addemire frame:** whether the tester's white icon is at the true hip
  (resting-hand approach), raised, or shifted forward (body/mapping shift), whether `hip_loaded`
  carried over from Karnaka, and the exact game state at mission start. The trace in §6/§P1
  resolves this. Confidence from code review: the icon path is the mod's approach gun hint (the
  `no-holster-hint` A/B and code audit make it near-certain); among placement explanations, ~60–70%
  H1 (correct hip placement + passive empty-hand eligibility) alone explains Addemire, ~20–25% H2
  (raised/forward shift within the remaining approach slack), ~10–15% H3 (other placement/load
  paths).
- **Not headset-tested:** v1786 launcher option, the default-on behavior, and any P2 fix.

## 8. Files / references

- `src/holster_hint.hpp` (`:31`, `:45-54`, `:72-80`, `:98-114`) — approach scale, bands, `pick`.
- `src/slot_icon.hpp` (`:159-180`, `:197-200`) — cream/gold states and strength.
- `src/game_xr.hpp` (`:1461-1497`, `:1499-1528`, `:3674-3715`) — `holster_layer`, icon composition,
  trace.
- `src/dxgi_probe.cpp` (`:7653-7655`, `:7690-7750`, `:7835-7939`, `:11774-11805`, `:14643`,
  `:19561`, `:11902`, `:23247`) — eligibility, hip state, consistency guards, load epoch.
- `tests/holster_hint_check.cpp:93-102` — current gold-only raised case and the accepted 0.30 m
  approach vertical.
- `tests/holster_icon_xr_check.cpp` — GameXr sim (raised case is `inside=true` only).
- `launcher/ModHome.cs:82-95`, `tools/default_features.json:669-676`,
  `tests/launcher_features/FeaturesTests.cs:68-86` — v1786 launcher row, existing-home seeding
  fix, and feature tests.
- `src/holster_rig.hpp:81-101` — hip fallback (`head - 0.62 m up + 0.20 m side`), place lookup.
- `src/native_weapon_hands.hpp:3505` — parked copies cleared on level change.
- `docs/research/HOLSTER-HINT-LAUNCHER-DEFAULT-2026-12-20.md` — v1786 launcher option, seeding fix,
  current validation.
- `docs/research/HOLSTER-ICON-YELLOW-2026-12-19.md` — v1785 inside/approach tightening and gold reproduction.
- `docs/VR-v1786-RELEASE.md` — v1786 archive/limitations.

## 9. Why a clean PC may not reproduce it (added after "could feature flags explain it?")

Short answer: the normal launcher feature rows are unlikely to be the difference. Only a few gates
can suppress the hint, and the larger differences are game/load state and hand pose. If you tested
the **v1786 launcher**, the first thing to check is that it now enables `no-holster-hint` by default
(`build/no-holster-hint`), so the icons are hidden until you turn it off and restart VR.

### 9.1 Flags and build knobs that can suppress or change it

| check in `%LOCALAPPDATA%\DishonoredVR\build` (and `launcher-features.json`) | effect | what to do to reproduce |
|---|---|---|
| `no-holster-hint` present / v1786 default on / `no-holster-hint` not in `off` | `holster_hint_enabled=false`: **no hint at all** | v1786: uncheck **Comfort → Hide holster hint icons**; v1785: delete the file; restart VR (read once at startup) |
| `full-body` knob absent or `full-body` in `launcher-features.json` `off` | `arm_collision_frame` does not run → `holster_frames`/head never publish → no hint is picked (also no full body) | keep **Full body and tracked arms** on (default) |
| `holster-places` with hip radius 0 (e.g. `hip 0 0.21 -0.05 0`) | `HolsterRig::centre` returns nullopt → hip hints never selected | remove `holster-places` for a clean run |
| Launched without `--tracked-arms` (only possible with a custom/dev launch; launcher and `run_demo` pass it) | `tracked_arms_requested=false` → no hint publication | use the normal launcher/probe launch |
| `legacy-holster` | **opposite**: disables the v1784/v1785 guards and art checks; makes white/yellow/near-eye hints draw | remove it for a clean run; check whether the tester had it from the A/B |
| `legacy-hint-place`, `legacy-hint-root`, `legacy-hint-live`, `legacy-body-pelvis`, `legacy-tick-skin`, `left-hip-only` | old placement/body A/B modes; hints still selected | remove for a clean run |
| `dual-wield` / mirrored arm pack | can change which hand carries slot 1 and which hip is used; default is left hand / left hip | match the tester (default left); an empty left hand only matches a left-side loaded hip |
| `legacy-hip-place` (`hip-body-place`), `legacy-shoulder-zone` | physical holstered gun / shoulder only; **do not gate the hint** | not a factor |
| `no-holster-draw`, `gadget-stow`, `heart-pocket` | other hint branches/gameplay; the own-hip `full` clause and gun-in-hand branch ignore them | not a factor for the gun hip hint |
| comfort, camera, hand-clamp, arm-collision, finger, weapon, overlay, HUD, spacewarp, performance rows | do not gate hint selection or the holster layer; they can change body/head pose or tracking indirectly | matching them is not necessary for the hint, but a different crouch/lean/head pose can change guards |

`launcher-features.json` lists `seeded`, `off`, and `applied`; `off` is authoritative. In developer mode
(repo root) the launcher does not seed knobs unless `--seed-features` is passed — so a missing
`no-holster-hint` there is expected. If you tested the **v1786 launcher**, existing homes now get
`no-holster-hint` on next start (the `ModHome.Install` fix), which is exactly the requested
default-off behavior.

### 9.2 State and pose differences (more likely than flags)

1. **`hip_loaded` latch / load order.** This is the most likely reason a clean PC cannot reproduce
   the empty-hand hip draw hint. `hip_loaded` is a process-global bool: it becomes true when the
   slot-1 pistol is **in hand** (or is holstered after being in hand) and is cleared when another
   slot-1 item is drawn. It is **not initialised from a save** and not reset on load. So:
   - Launching the game fresh and **loading directly into Addemire with the pistol already
     holstered** leaves `hip_loaded=false` (`left_gun_model=0`, `hand_weapon_bits` empty) →
     `hip_full` is false → no empty-hand hip draw hint, even though the engine's holstered gun is
     on the hip.
   - The tester's likely path: play **Karnaka**, use/draw the pistol (setting `hip_loaded=true`),
     holster it, then load **Addemire in the same process** → `hip_loaded` stays true across the
     load → the empty-hand hip hint is eligible from the first frames in Addemire. That matches
     "didn't appear on Karnaka, from start in Addemire". It also matches the earlier quote: "From
     start I was using pistol to be sure that it's icon will shows on my holster."
   - Switching to a power/gadget after holstering (`other`) clears `hip_loaded`; keeping the pistol
     as slot 1 (in hand or holstered) keeps it.
   - Verify with `sword_grip.gun[3]` in the full diagnostics status (`1` = `hip_loaded`).
2. **Gun in hand vs holstered.** If Addemire starts with the pistol **in the left hand**, the
   `HeldKind::gun` branch makes the stow hint eligible whenever that hand is near its own hip (no
   `hip_loaded` needed). If the pistol is holstered and the hand is empty, the `hip_full` latch
   above is required. A developer holding the gun in front, or with the pistol holstered and
   `hip_loaded=0`, will see nothing.
3. **Hand position.** `pick` only considers a place when the **raw tracked hand** is within the
   approach ring: hip radius 0.17 m × 2.2 = **0.374 m** of the left hip (and the draw guard allows
   up to 0.42 m). The hint is not shown just because a gun is holstered; the hand has to be near
   it. A controller held in front/away gives no hint; a hand resting by the side/thigh can be
   inside the ring. The tester likely rested the left hand near the left hip.
4. **Look direction.** A correctly placed hip hint is **64–73° below the horizon** (test/bind
   frames), i.e. mostly visible when looking down at the hip; at a typical -17° gaze it is at/outside
   the 46° half-FOV. If you looked forward while the tester looked down (or their hint was
   raised/forward, H2), you would not see the same thing. Check both looking down and looking
   forward with the hand near the hip.
5. **Mission and save state.** There is no mission-specific code, but "Addemire start" combines a
   particular save/loadout and the Karnaka→Addemire transition above. Test **Addemire**, not only
   Karnaka. The tester's logs were from Karnaka, where the state was different; a clean launch into
   Addemire may not reproduce without first drawing and holstering the pistol.
6. **Height, calibration, arm length, playspace and hand rest.** These move the raw hand relative to
   the hip and the eye relative to the hip, changing whether the 0.374 m ring and the 0.40 m
   `min_drop` guard pass. A taller/shorter player, different controller rest pose, or a different
   full-body anchor can move a borderline case in or out.
7. **Tracking/body-solve hitches (for H2).** A raised or forward-shifted white hint needs a
   residual body/pelvis/root mapping error within the remaining approach slack (or a fallback).
   A smoother PC/frame timing can make that much rarer; the tester's session may have had a root
   step, a load frame, a walk/Blink transition or a hitch. If your white icon was at the true hip
   (H1), this is not needed.
8. **Which binary and files.** v1785 vs v1786 (same DLL code; v1786 launcher adds the default
   `no-holster-hint`); stray `legacy-holster`/`holster-places`; and the tester's workaround file.
   The tester used `build/no-holster-hint` as the workaround; make sure it is absent for the
   reproduction run, and remove `legacy-holster` if it was created for the v1785 A/B.

### 9.3 Deliberate reproduction recipe

1. Start with a clean `build` folder for these knobs: no `no-holster-hint`, no `legacy-holster`, no
   `legacy-hint-*`/`legacy-body-pelvis`/`left-hip-only`/`holster-places`. Keep `full-body` on;
   leave other launcher features at their defaults (dual-wield on/left-hand gun). Turn on **Save
   diagnostic logs**.
2. Enter **Karnaka** (or any mission) with the pistol, **draw the pistol and holster it at the left
   hip** so `hip_loaded=1` and `hip_side=0`; keep the pistol as the slot-1 item. Then reach
   **Addemire without restarting the process** (or, if loading an Addemire save directly, draw and
   holster the pistol once there).
3. At Addemire start, keep the **empty left hand** resting ~20–30 cm from the left hip; look down
   at the left hip. Also try the hand slightly forward/up and look forward/slightly down to catch
   H2 (raised/forward).
4. Capture `%LOCALAPPDATA%\DishonoredVR\artifacts\xr-live-status.json` promptly after the icon
   appears. The trace is an 8-entry ring and the status is written ~1/s; a start-of-mission flash
   can be overwritten, so capture immediately or use a persistent record (P2.4).
5. Verify in the status:
   - `holster_hint_layers` > 0, `holster_hint_trace` has `place:3, icon:1, inside:0, drawn:1,
     why:"ok"`;
   - `sword_grip.gun[3]` = 1 (`hip_loaded`); `hand_weapon_bits` bit 0 is 1 when the gun is in hand
     and 0 when it is holstered (with the `hip_loaded` latch on); `left_equip` = the pistol/empty as
     expected.
6. If no icon and `holster_hint_layers=0`, check the table in §9.1 and the latch/position in §9.2:
   usually either `no-holster-hint` is present, `full-body` is off, `hip_loaded=0` and the hand is
   empty, or the hand is outside 0.374 m of the hip.

### 9.4 Quick decision tree from `xr-live-status.json`

| status | meaning |
|---|---|
| no hints; `holster_hint_layers=0`; trace empty | hint never selected: check `no-holster-hint`, `full-body`, `holster-places` hip radius, hand distance, `hip_loaded` (empty hand), or slot-1 item |
| `inside:0, drawn:1, drop_mm≈650, hand_mm≈200, dist_mm≈725` (or bind: `drop≈695, dist≈726, horiz≈210`) | H1: correctly placed resting-hand approach hint; hand is near the hip and the tester probably looked down at it |
| `inside:0, drawn:1, drop_mm≈400–450` or `hand_mm≈400–420` / larger `dist_mm`/`horiz_mm` | H2: raised or forward-shifted approach hint; compare with tester's run and mapping/tracking |
| `inside:1` drawn | gold/inside hint; tester saw no yellow, so not their white frame (or mapping state differed) |
| `drawn:0, why:"hand"/"zone"/"range"` | draw guard rejected it; if the tester still saw it, they may have had `legacy-holster` (guards off) or a different frame/state |

### 9.5 What to ask the tester / compare

- A listing of `%LOCALAPPDATA%\DishonoredVR\build` and `launcher-features.json` — especially
  `no-holster-hint`, `legacy-holster`, `holster-places`, `full-body`, and any `legacy-hint-*` file.
  (If `legacy-holster` was present for the A/B, their v1785 run had the guards disabled; that is
  the one "legacy" flag that could explain why they saw it and a clean build did not.)
- Whether they entered Addemire from Karnaka in the same session or loaded straight in; whether the
  pistol was in hand or holstered at the start; whether they had drawn/holstered it.
- Which hand/hip (default left) and whether they use dual-wield/right-hand gun; where the left hand
  was when the icon appeared; whether they were looking down at the hip or straight ahead.
- A full-diagnostics `xr-live-status.json` captured right at the Addemire start with icons enabled.
