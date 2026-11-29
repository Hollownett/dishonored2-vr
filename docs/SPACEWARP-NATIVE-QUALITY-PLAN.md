# Spacewarp: near-native quality plan (2026-11-29)

Status: plan only. Nothing here is built, launched or measured, except the read-only numbers in section 1 (the user's last session
logs) and the code reading in section 2. Follows `docs/SPACEWARP-PLAN-2026-11-19.md` (sections 10-30 are the built state, v1416-v1460)
and v1534 (drawn-grip step, shell rule).

Goal (user): "a complete artifact free (as close as possible) spacewarp auto mode ... near not distinguishable from the native true
stereo render quality."

Constraints kept: headset-agnostic (every size below is in metres, texels or periods, none from one headset), 90 Hz on a CPU-bound PC
(no new main-thread work beyond a few D3D calls), D3D11, one code base for D2 and DOTO (`tools/doto/port.py`), general mechanisms only
(no per-item rules).

## 0. The short version

The generated frames' remaining artifacts have one dominant root: **in true stereo the pass does not know which pixel belongs to
which thing.** There is no rig mask there (`game_xr.hpp:3444` passes `rig = nullptr`; `RigMask` runs only for the performance-mode
one-view, `dxgi_probe.cpp:9049`, `:16668`), so ownership is guessed from proxy volumes: a 22 cm palm sphere, a weapon capsule widened by
4-14 cm, a body cylinder, leg capsules, "everything nearer than 0.5 m" (`spacewarp_pass.hpp:315-384`). Every headset report since
v1418 (sword tips, the bubble, the pouch, the weapon) was a case where a proxy volume and the real silhouette disagree, and each fix
added one more previous-frame depth test. That family cannot converge: a hand touching the coat, a gun in a hip holster and a blade
beside a wall have no depth gap and no distinguishable history.

The plan replaces the guess with facts the mod already owns at draw time, then removes the three secondary causes:

1. **Per-pixel object IDs** from the draws themselves (the rig-mask replay, extended to paired stereo and to the placed weapon / body
   item draws) and **per-object rigid steps** instead of two hand volumes.
2. **Backward gather in Resolve** (the forward splat keeps deciding visibility; colour positions become sub-texel exact, so moved
   silhouettes are as anti-aliased as the real frame's instead of quantised to render cells).
3. **Real pixels for disocclusions**: the other eye of the same real frame, then a per-eye background plate, then today's blend.
4. **A per-frame quality number** that drives a graded fallback (shorten one object's step, skip one frame, bias the pacer), and a
   **same-slot ground truth mode** to measure all of it, which does not exist today.

What will not become native: view-dependent shading one slot old, particles and glass (no own depth), anything whose motion reverses
within one slot. Section 2 ranks them; they are small next to the ownership errors.

## 1. What the last headset sessions say (read-only, 2026-11-28 20:25 / 20:31)

From `%LOCALAPPDATA%\DishonoredVR\artifacts` and `...\DishonoredVR-DOTO\artifacts` (`xr-live-status.json` `pacer.spacewarp`,
`xr-frame-timing.csv`). Virtual Desktop, 90 Hz (base 11.11 ms), eye 2688x2880, render 2150x2304, spacewarp Auto.

| | D2 | DOTO |
|---|---|---|
| generated / submitted / late | 8812 / 8806 / 6 | 6428 / 6425 / 3 |
| unusable (skipped) | 61 | 86 |
| cuts | 18 | 62 |
| gameplay intervals at half rate (> 1.5 periods) | **63 %** | **92 %** |
| engine CPU gap between hooks, p50 / p90 / p99 | 5.8 / 9.4 / 14.2 ms | 7.4 / 9.8 / 12.2 ms |
| engine gap during half-rate intervals, p50 / p90 | 6.6 / 10.5 ms | 7.5 / 9.9 ms |
| pacer locks / unlocks | 30 / 29 | 18 / 17 |
| weapon_eyes / held_far_eyes | 2586 / 17556 | 3592 / 12818 |

Consequences:

- **Delivery is solved** on this runtime: 0.07 % late. Timing is not the artifact source (SteamVR's inline path was not in these
  sessions; its late-slot runs, plan section 29, stay a separate issue).
- **Auto shows generated frames most of the time** (every second frame for 63-92 % of play). "Do not generate when quality is bad"
  cannot be the main lever: the alternative on this PC is a missed slot. Quality of the generated frame itself is the lever; the policy
  (section 4) handles the exceptions.
- The PC is borderline, not far under: p90 work sits at 0.85-0.95 of a period, and the lock rule reads the 80th percentile with unlock
  under 0.8 (`game_xr.hpp:3979-3984`). **Unsure:** these logs carry no GPU times (no diagnostics), so I cannot tell how many of the
  half-rate frames a GPU limit forced.

## 2. Remaining artifact sources, ranked by visibility

Ranking is my judgement from the code and the headset reports; only a truth run (section 5) can confirm the order. "Seen as" is what
it looks like at 45 Hz alternation: any difference between a generated frame and its real neighbours flickers at 45 Hz, so small
errors read as shimmer and large ones as a double image.

### A. Ownership by proxy volumes (hands / held items / body / near scenery) — the dominant class

| # | Mechanism | Code | Seen as |
|---|---|---|---|
| A1 | The inner 12 cm of a palm sphere is the hand's unconditionally; the shell to 22 cm is tested only against the previous frame's depth (`PrevShows`, 0.5 % + 3 mm). A hand at the belt touches the coat: no depth gap, and coat and hand moved together last frame, so the coat within 12 cm takes the hand's step. The feather rule then spreads the hand's displacement 4 texels into the body classes (they are all "own"). | `spacewarp_pass.hpp:327-329`, `:373-378`, feather `:452-470`; reach `stale_eye_warp.hpp:211` | Rubber coat / pouch around the hand; **the pouch report** |
| A2 | A belt item is a body texel until taken, then the hand's. The held capsule arrives through `spacewarp_held_bodies` (written by `publish_held_object`, valid 250 ms) only while `native_grab.holding(side)`; a weapon's only for a sword or "a real gun". During the take there are frames where the item is drawn in the hand and no volume covers its far part; a belt item with no capsule that sticks out of the body cylinder (0.35 m radius, `body_floor` 0.25 m) is still world. | `dxgi_probe.cpp:13507-13537`, `:8197-8208`; cylinder `spacewarp_pass.hpp:340-365` | Item doubles or tears for a few frames at the grab; holstered guns shimmer while walking |
| A3 | A weapon is one segment plus a radius widened by 4 cm + up to 10 cm when walking. Parts outside it (crossbow limbs, upgrades, a pistol's grip below the barrel line, bolts) fall to `FarHand` (needs the previous frame to show them carried and not still, within 0.8 m ahead of the grip) or stay still. Scenery inside the capsule moves with the weapon unless the previous frame proves it still **and** not carried; a flat surface sliding along itself passes both tests and is taken. | `spacewarp_pass.hpp:260-279`, `:285-289`, `:318-322`; margin `game_xr.hpp:3306-3316` | Doubled weapon parts; a warped patch of wall, table or thigh beside the blade or barrel; **the weapon report** |
| A4 | The weapon moves by the hand's rigid step. Anything the weapon does relative to the grip between real frames (attack and reload clips, the steadying filter, recoil, draw-time placement `weapon_draw_place`) is unknown to the pass; v1534 covers only hands flagged `drawn_bits`, and replaces the controller's future step with the drawn grip's **past** step. | `game_xr.hpp:3262-3272` | Weapon jitter against the hand during swings, reloads, recoil |
| A5 | One arm mesh, two classes: within the palm's reach it moves with the controller, beyond it with the play space; the feather blends 4 texels. The elbow of a two-bone IK arm does neither. | `spacewarp_pass.hpp:376-381`, `:452-470` | Forearm stretches or kinks near the wrist on fast hand moves |
| A6 | Without a rig mask everything nearer than 0.5 m is "the rest of the rig" and takes the play space's step: a door frame, a wall the player brushes, a choked NPC, a shelf. No scenery test on this path. | `spacewarp_pass.hpp:374-381` (`C.w`), `game_xr.hpp:3291` | Near scenery slides with the player while walking past it |
| A7 | Body: a cylinder plus leg capsules plus a torso lean model. The coat's hem, the arms' upper part, a carried body on the shoulder are covered by rule order, each with its own previous-frame test. | `spacewarp_pass.hpp:330-370`, `game_xr.hpp:3328-3427` | Residual leg/coat ghosting at the capsule borders |

### B. Silhouettes and thin geometry

| # | Mechanism | Code | Seen as |
|---|---|---|---|
| B1 | The splat lands each render texel in one integer cell (`floor`), and Resolve gives every output pixel its own cell's surface only. A moved silhouette is therefore stepped at render-cell size (render 2150 for a 2688 display here) while the real frame's is anti-aliased. `FGEDGE` reads colour 1.5 texels inward, which hides the halo but keeps the step. | `spacewarp_pass.hpp:484`, `:621-657` | Edges of moving hands, weapons, NPCs crawl at 45 Hz |
| B2 | Rim rule: a farther texel within 2 texels of a nearer, differently moving one is not drawn. A thing 1-3 texels wide in front of a mover or behind a hand (fingers' gaps, a bolt, wire, railings, the blade edge-on) is rim on both sides or loses its texels. | `spacewarp_pass.hpp:431-445` | Thin things thin out or vanish every other frame |
| B3 | **Depth jitter is not compensated.** The depth copy is the engine's jittered raster; the colour is the upscaler's dejittered output. `SourcePoint` puts depth texel t at (t + 0.5) / size. Depth and colour edges are therefore up to half a render texel apart, differently every frame. The jitter per eye exists (`fsr_taa.hpp:147-155`). **Unsure** how visible: plan section 18 names it as one cause of soft edges but nothing corrects it; a lab case decides. | `spacewarp_pass.hpp:242`, `:551-555` | Part of the rim / halo budget the Edge pass now absorbs |
| B4 | Magnification cracks: bridged up to 4 cells between source neighbours of one class. | `spacewarp_pass.hpp:500-522` | Rare thin lines on very close surfaces |

### C. Disocclusion

| # | Mechanism | Code | Seen as |
|---|---|---|---|
| C1 | A hole takes the farthest of the first surfaces in 8 directions, then an 8-direction 1/distance blend and a 7-tap blur. It is invented colour: flat where the background has structure. | `spacewarp_pass.hpp:526-544`, `:585-620` | A smooth smear trailing a fast hand, weapon or NPC |
| C2 | Where foreground and background touch (hand on coat, weapon on thigh, hand on table) "farthest" does not separate them: the hole can be seeded from the thing that just left. | `spacewarp_pass.hpp:537` | A trail of hand colour on the coat |
| C3 | Holes over 144 texels (3 passes x 48) or cells nothing reached fall back to a rotation-only look-up of the source: the thing again at its old place. | `spacewarp_pass.hpp:149`, `:630-638` | Ghost of a very fast near hand |
| C4 | Image border after a turn or strafe: no source. The runtime's own reprojection shows the same band on real frames, so this one matches native. | — | (not an artifact relative to native) |

### D. Motion data

| # | Mechanism | Code | Seen as |
|---|---|---|---|
| D1 | Movers extrapolate linearly from the last two real frames, capped at 3 cm. Reversal and acceleration overshoot or lag. | `spacewarp_pass.hpp:407-411`, cap `:89` | NPC limbs wobble in melee |
| D2 | A mover needs 3 px of object motion (hard-coded). Slower ones stand still in generated frames and step in real ones. The 3 px came from a jitter error fixed for performance mode in v1178; **unsure** whether the paired receipt (`dxgi_probe.cpp:2990-3010`) has the same fix, so the threshold may be lowered only after the still-prop residual is measured in paired mode. | `spacewarp_pass.hpp:731` (`terms.w = 3.0`), `:383` | Slow movers' edges shimmer |
| D3 | Motion is zero within 0.5 m of the eye and on the player's body (the engine draws it without vectors). | `eye_motion_pass.hpp:5`, `:46` | Covered by section A's rules; nothing else |
| D4 | Things that animate without vectors: water, cloth and foliage vertex animation, scrolling textures, light flicker. They stay at the source state. | — | Half-rate animation (mild) |
| D5 | Shadows and reflections of movers and of the hands stay with the surface they fall on. | — | A hand's shadow lags one slot (mild) |

### E. Transparency, particles, specular

| # | Mechanism | Seen as |
|---|---|---|
| E1 | Alpha-blended draws write no depth: smoke, fire, sparks, glass, water take the depth and class of what is behind. | Particles slide on the background under head translation |
| E2 | Effects attached to the rig (power glows on the hand, muzzle flash, blade trails, the Voltaic gun's arcs) are background-class pixels over or beside a hand-class object: the hand moves, its glow does not. **Unsure** how many such draws there are per power; needs the draw census. | Glow tears off the hand for one frame |
| E3 | Specular and view-dependent shading move with the surface. One slot of head motion is sub-degree. | Not noticeable except on wet or metal surfaces at grazing angles |

### F. Pose prediction

| # | Mechanism | Code | Seen as |
|---|---|---|---|
| F1 | The generated frame's head and grips are located right after the real frame's `xrEndFrame`, one period further ahead than the real frame's own prediction. The runtime's rotation reprojection corrects the head at display; nothing corrects the hands. The real frame's hands have the same class of error, so this is parity, not a deficit. | `game_xr.hpp:3186-3204` | — |
| F2 | The drawn hand is not the controller: clamp, hand-body choice, weapon filter, finger springs (`HandStages`, six stages). The generated step is the controller's (or, for `drawn_bits`, the drawn grip's past step). Finger curl during a grab is not rigid. | `game_xr.hpp:3261-3272`, `dxgi_probe.cpp:3022-3026` | Hand wobble against the next real frame during grabs |
| F3 | Locomotion: three-frame average of the play space's step; the game's own steps are uneven (plan section 10: 0.19-0.68 of the next step where 0.5 is right). | `game_xr.hpp:3234-3250` | World judder while accelerating |

### G. Overlays, HUD, cuts

| # | Mechanism | Code | Seen as |
|---|---|---|---|
| G1 | Eye overlays are redrawn at the generated pose; quads and cylinders go out again, anchored ones moved (v1432). Their content is one real frame old. | `game_xr.hpp:3490-3520` | Fine; animated HUD at 45 Hz |
| G2 | Cuts: a play-space step over 0.5 m or 25 deg resets locomotion, but the frame is still generated and the previous-frame tests then compare across the cut (they fail closed). Authored cameras and scenes are not kept at all. | `game_xr.hpp:3243-3246`, `:4270-4271` | One odd frame after Blink or a snap turn at most |
| G3 | Pacer switches (30 locks in the D2 session) change cadence; each is a visible step whatever the frame quality. | `frame_pacer.hpp:109-116` | Brief judder at each switch |

**Not sources (checked):** late or dropped generated frames on Virtual Desktop (section 1); the two eyes' play spaces agree to 0.003 mm
(`play_mismatch_mm`); sRGB handling (linear-light sampling through `_SRGB` views).

## 3. Design

Principle: **colour only ever comes from real, post-processed, anti-aliased pixels** (this eye's real frame, the other eye's, or this
eye's earlier real frames). Geometry and ownership come from the draws. The pass invents colour only as the last fallback, and counts
how often it does.

Considered and rejected for now: rendering the first-person rig a second time, lit, at the predicted pose into its own layer. It would
give true shading, but that layer would have no TAA/FSR/DLSS history and no post-processing (tone map, bloom, fog, grading), so it
would differ from the real frames more than a good warp does. Kept as research (phase 6).

### 3.1 Inputs per real frame

| Input | Have today | Source | New work |
|---|---|---|---|
| Colour, display size, before overlays | yes | `keep_spacewarp_eye_` (`game_xr.hpp:3107`) | — |
| Depth, render size | yes | `fsr_taa.eye_depth` -> `stale_eye_depth` (`dxgi_probe.cpp:16555`) | pass the raster jitter with it (`fsr_taa.hpp:147-155`) |
| Motion texture | yes (when spacewarp ran within 1 s) | `EyeMotionPass`, paired receipt (`dxgi_probe.cpp:2990`) | verify the still-prop residual in paired mode before lowering 3 px |
| Previous real frame's depth and cameras | yes | `keep_spacewarp_prev_` (`game_xr.hpp:3133`) | keep the previous ID mask beside it |
| **Object ID mask**, render size, R8_UINT | **no** (performance mode only) | `RigMask` replay (`src/rig_mask.hpp`): each rig draw replayed depth-EQUAL into a UAV key texture, no render-target switch since v1286 | run it for both paired views; write an object index instead of the 255/254/253 classes; include the draws `weapon_draw_place` already identifies (sides 0, 1 and `body` = 2, `weapon_draw_place.hpp:680`) |
| **Object table**, up to 16 rows | partly (`WarpCamera::hands`, weapon bodies, `SpacewarpImageBody`) | Setup / Present | per object: kind, owning hand, its rigid frame in the world now and at the previous real frame |
| Arm joints (shoulder, elbow, wrist) per arm | yes in the solver | `full_body_driver.hpp:198-199` | hand them over like `image_joints` (`:560`) |
| Other eye's colour, depth, ID | yes (same Present) | `sw_colour_[1-eye]`, `stale_depth_[1-eye]` | bind them as extra SRVs |
| **Background plate** per eye (colour RGBA8 + depth R16F, render size) | no | built by the pass itself | one extra pass per real frame (3.5) |

Object IDs (one byte): 0 world; 1 / 2 left / right arm (the skinned arm model: sleeve, hand, fingers); 3 body avatar; 4 / 5 what
the left / right hand holds (every placed draw of that side: weapon, its parts, a held prop, a severed limb, the Heart); 6-13 body
items (holstered and belt items, one index per placed item so each has its own row); 14 carried by the player (the engine's own carry,
found as today by the previous-frame test, kept as the only proxy rule); 15 reserved for rig-attached effects (E2).

Why IDs fix section A in one mechanism: a belt item is ID 6+ until its draws are placed on a hand's side, then it is ID 4/5 on that
same frame, because the ID is taken from the same decision that places the draw. The coat under a hand is ID 3, the hand ID 1/2, with
the real silhouette between them. A wall at 30 cm is ID 0. A crossbow's limbs are ID 4/5 whatever their shape. No distance, no
capsule, no history.

**Unsure / to verify before building:**
- `RigMask` is written around one alternate view (`RigMask::view`, `rig_mask.hpp:119-120`). Paired stereo needs each replay tagged with
  its eye; v950's rule (a draw's eye = its VS b1 == that eye's TAA b1) exists for placed weapons, and I have not checked that every rig
  draw passes through it.
- CPU: one replayed draw per rig / held / body-item draw, about 25-50 a frame for both eyes. v1286-v1288 measured the performance-mode
  replay neutral after removing the target switches (8.4 ms frames with weapons). On a CPU-bound PC it must be re-measured in paired
  mode: budget 0.15 ms of main/render-thread time per frame, else fall back to the cheaper variant below.
- DOTO: `RigMask` uses render-model offsets (+0x2008 / +0x2040 skin buffers, +0x18bc). I did not find them named in `tools/doto/port.py`
  or `offsets.json`, and `tools/doto/reviews/feature-parity.md:221-223` lists "alternate eye / AFW / rig mask" as **not exercised in
  DOTO (default off), risk high**, with the alternate TAA ABI dead in v145721. So the rig replay is unproven in DOTO: its skin-buffer
  offsets and draw link must be verified against live DOTO memory (AGENTS.md) before phase 2 can ship there. This is the plan's largest
  two-game risk; the depth-snapshot variant below needs no model offsets and is the DOTO fallback.
- Cheaper variant if the replay costs too much: a binary "first-person" bit from two depth snapshots around the player's draws (Metro's
  method, `docs/AER-REFERENCE-RESEARCH-2026-11-11.md`), with the object chosen among the table's rows by the nearest drawn frame. It
  loses the exact hand/coat boundary but still removes A3, A6 and most of A1.

### 3.2 Motion per object

Each table row gets one rigid step `T_k` in source camera coordinates (16 x 3x4 in the constant buffer instead of H0, H1, RR):

- **Arm, hand part**: as today: `L (V^-1 dG V)` with `dG` the controller's located change, or the drawn grip's step for `drawn_bits`.
- **Arm, forearm and upper arm (A5)**: the solver's shoulder, elbow, wrist now; the wrist at the slot = hand step applied to it; the
  shoulder at the slot = the torso step (v1460). Re-solve the elbow with the same swivel (two-bone, closed form, on the CPU). Per
  texel: the segment by the nearest of the two bone lines, a rigid step per segment, blended over 3 cm at the elbow. This is the leg
  rule (v1439 / v1460) applied to the arms, and replaces the screen-space feather between the hand and rest classes.
- **Held (A4)**: `T_hand x R_k`, with `R_k` the object's change relative to its grip between the last two real frames, scaled by the
  mover share and applied only while it is steady (two consecutive spans agree within 20 %), else identity. A swing clip or a reload
  therefore continues; a recoil kick or a grab snap (one-frame jump) does not. The data is the placed draw's own target frame, already
  computed per draw by `weapon_draw_place`.
- **Body item**: the body step at its anchor (pelvis: torso rule with `rho`; thigh: the leg capsule's step).
- **Body avatar**: today's leg and torso rules, selected by ID 3 instead of the cylinder; the cylinder stays as the fallback when
  the mask is not live.
- **World, movers, sky**: unchanged (D1's cap becomes confidence-gated as `docs/research/FRAMEGEN-OTHER-MODS.md` item 3 proposes).

Classify becomes a table look-up for ID != 0. The seven `PrevShows` tests per near texel remain only in the fallback path and for
ID 14, so Classify gets cheaper.

### 3.3 Edge, splat, fill bookkeeping

- Depth texel t sits at (t + 0.5 - jitter) / size in `SourcePoint`, `Seen` and `PrevShows` (B3), if the lab case shows the offset.
- Rim and `FGEDGE` stay, but a rim needs different **IDs or classes**, not only different displacements, when both texels have an ID.
- Splat, Crack unchanged. Each cell's winner keeps its ID (already reachable through its source index).
- Fill: a hole's seed must not have the ID of the object that vacated it (C2). The vacating ID is known: project the hole cell back
  with the inverse of each object step that is not identity; the object whose source texel that hits is the one that left.

### 3.4 Resolve by backward gather (B1, B2)

Today: output pixel -> its cell -> that one surface -> source point. New, only for output pixels whose 3x3 cells hold more than one
ID / class or a depth step over 5 % (a flag written by Fill's last pass; typically 3-8 % of pixels):

1. Candidates: the distinct (ID, depth) pairs among the 3x3 cells, at most 3, nearest first.
2. For each: back-project the pixel's ray at the candidate's depth through that object's inverse step (closed form for rigid rows; one
   fixed-point refinement of the depth from the source depth at the hit), giving a source position at sub-texel precision.
3. Accept the first candidate whose source texel (nearest of 2x2, jitter-corrected) has the same ID and a depth within 2 %.
4. Sample the colour there with the existing `SharpSample`. No inward shift is needed: the position is exact, so the source's own
   anti-aliased edge is reproduced where it belongs.

A thin thing is found as a candidate from a neighbouring cell even when its own cell lost the splat. Interior pixels keep today's
path, so the cost is paid only on edges.

### 3.5 Disocclusion from real pixels (C1-C3)

For each filled cell, in order; the first that passes wins; each source is counted (the quality number, 3.6):

1. **Other eye, same real frame.** The cell has a depth (its background seed's). Take that point in the world, project it into the
   other eye's source image; accept if the other eye's depth there agrees within 2 % + 1 cm and its ID is not the vacating one. Colour:
   the other eye's, times a gain = this eye / other eye mean over the nearest valid cells of the same surface where both see it,
   clamped to 0.8-1.25 (v805 measured 10-25 % shading difference between eyes; `docs/PERFORMANCE-MODE-AFW-COMPARISON.md` item 6).
   Geometry of why it helps: a hand 0.4 m away in front of a wall at 2 m is displaced between the eyes by about 7 degrees
   (IPD x (1/0.4 - 1/2)), more than twice what a 2 m/s hand moves in a slot (about 3 degrees), so on the side facing the other eye the
   uncovered strip is always visible there. On the far side it is not: that half needs source 2.
2. **Background plate, this eye.** A world-anchored history: after each real frame, one compute pass reprojects the plate to the new
   camera (still-world motion only) and overwrites it wherever the new frame shows ID 0 that is not a mover; texels now hidden by the
   rig keep their old colour and get an age. A cell takes the plate's colour if its depth agrees and its age is under 0.5 s. This
   covers a hand waving in place and anything uncovered that was seen in the last half second. Reset on a cut.
3. **Pyramid inpainting** (`FRAMEGEN-OTHER-MODS.md` item 1) or today's blend, class-gated.

### 3.6 The quality number

One 1x1 reduce after Resolve (an R32_UINT counter UAV with `InterlockedAdd`, read back one frame late: no stall), per eye:

- `invented`: cells filled by source 3, weighted by a foveal weight (1 inside 20 deg of the image centre, falling to 0.25 at the edge);
- `unreached`: cells with no seed at all (the rotation-only fallback, C3);
- `gather_miss`: edge pixels where no candidate was accepted;
- `mask_live`: whether the ID mask of this frame was valid;
- per object: its step in render texels and the hole area it left.

All are in fractions of the image, so no number depends on a headset's resolution. They go to `xr-live-status.json` in every build
(not only diagnostics), so a headset session reports what failed without captures.

### 3.7 GPU cost per eye (estimates, to be measured with the pass's bench)

Baseline measured: 1.07-1.13 ms per eye (RTX 5070, 1672x1800 render, 2496x2688 output; plan sections 18, 20).

| Stage | Change | ms per eye |
|---|---|---|
| ID mask replay + decode (per real frame, inside the render) | new | +0.05 to 0.10 |
| Classify | table look-up replaces most `PrevShows` | -0.10 |
| Edge, Splat, Crack, Fill | Fill writes the edge flag and vacating ID | +0.03 |
| Other-eye fill | hole cells only | +0.05 to 0.15 |
| Plate update (per real frame) and look-up | new | +0.25, +0.03 |
| Resolve gather | 3-8 % of output pixels x up to 3 candidates | +0.15 to 0.30 |
| Reduce | new | +0.02 |
| **Total** | | **about 1.6 to 1.9** |

Both eyes: 3.2-3.8 ms per generated frame, about 15-17 % of a 22 ms real-frame interval. At half rate the GPU idles for most of that
interval, and the frame is generated right after the real one is submitted with about 12.5 ms of lead in the user's sessions
(`thread_lead_us`). Extra VRAM: ID masks 2 x 5 MB, plates 2 x 30 MB, at this eye size. Main-thread cost: a few dozen more D3D calls
inside `present()` in the pacing idle time, plus the replay draws (to verify, 3.1).

## 4. Auto policy

Auto keeps its meaning: generate only while the game cannot hold the full rate (`FramePacer`, `game_xr.hpp:3979-3984`). On top:

| Level | Trigger (from 3.6, fractions of the image) | Action | Cost to the user |
|---|---|---|---|
| 0 | all counts under the floor | submit the generated frame | none |
| 1, per object | one object's uncovered area that sources 1-2 could not fill > 0.05 % | scale **that object's** step toward zero until the area fits (it then steps at 45 Hz for that frame; everything else stays generated) | a fast hand judders for a frame instead of smearing |
| 2, per frame | `unreached` > 0.2 %, or `invented` > 1 %, or a cut on this or the previous real frame, or the ID mask not live while a hand is within 0.3 m of the body or of scenery, or resize settle, or tracking lost | do not submit; the runtime shows the real frame again with its own reprojection (today's `skip`) | one slot of rotation-only reprojection |
| 3, sustained | level 2 on more than 10 % of slots over 0.5 s | pacer: unlock at 0.95 of a period instead of 0.8 while it lasts (try the full rate sooner), minimum hold unchanged | none if the PC holds; otherwise as today |

Notes:
- Level 2's counts come back one frame late. The decision for frame N uses N-1's counts plus this frame's CPU-known triggers (cut,
  mask validity, object speeds). That is enough: bad conditions last several frames.
- Level 1 is the graceful version of "do not generate where it would look worse": the step is shortened per object, not per frame.
- The thresholds are starting points for the truth runs (section 5); the final values are a headset decision.
- Separate from quality: 30 lock/unlock pairs in a short D2 session (G3). A longer unlock hold while work p80 sits within 10 % of a
  period would cut switches; that is pacer tuning, to be judged in the headset, not part of this plan's acceptance.

## 5. Acceptance test

### 5.1 What exists

- Lab on WARP: `tests/spacewarp_pass_check.cpp` (23 synthetic cases), `spacewarp_math_check`, `spacewarp_body_check`,
  `spacewarp_image_legs_check` (`build/checks-1534.cmd`).
- The sim **can** run spacewarp: knob `build/spacewarp` or the script command `d2vr spacewarp always`, and `d2vr spacewarp capture N`
  saves triples of eye 0 (real R, generated G, next real X, and an A/B variant) scored by `tools/spacewarp_capture_ab.py`
  (`|G-X|`, flicker, progress) and `tools/spacewarp_capture_shift.py`. Scenarios: `tools/linux/scenarios/look_down_walk*.py`,
  `holster_walk.py`, `watch_walk.py`; DOTO through `tools/doto/doto_sim.py`.

### 5.2 What is missing

1. **No same-slot truth.** X is one slot after G, so `|G-X|` mixes warp error with real motion; `flicker` and `progress` are
   proxies. Nothing renders the generated slot for real.
2. **The simulated runtime ignores the requested time**: `locate_views` and `locate_space` return `control.head` / `control.grips`
   whatever `time` is (`simulated_xr.hpp:164`, `:301-305`). In the sim the head and controller steps of a generated frame are therefore
   zero: **no sim has ever moved a hand in a generated frame by its controller**; the hand rules are tested only in the WARP lab and
   in the headset. (v1534's drawn-grip step does move in the sim, since it comes from drawn history.)
3. No per-layer scoring (there is no ID mask to cut layers with), no structural-defect metric (the project's own lesson: mean levels
   miss structural artifacts; `d2vr-perf-mode-motion` notes).
4. Captures are eye 0 only and 8-bit after the overlays' base image; fine for this purpose.

### 5.3 Truth mode (`build/spacewarp-truth`, diagnostics)

Runs at the full rate (pacer k = 1), submits only real frames, and generates in shadow:

- At real frame N, generate from real frame N-1's kept inputs to frame N's slot, with history from N-3 (the production spacing: source
  and history two slots apart). One extra kept set per eye (colour, depth, motion, ID).
- Two variants into an off-screen target: **oracle** (target camera, grips and play space = frame N's actual ones: pure warp quality)
  and **predicted** (the poses located at N-1 for N's time, as production does: adds prediction error; meaningful on a real runtime).
- `spacewarp capture N` saves per eye: truth T (frame N before overlays), G-oracle, G-predicted, source R, T's and R's ID masks and
  depth, the pass's cell source codes (splat / crack / other eye / plate / invented), and the 3.6 counts.
- Difference from production: the motion texture spans one slot (share 1.0, not two slots x 0.5), so mover noise is doubled: truth
  mode is slightly pessimistic for movers. The animation tick is 11 ms instead of 22 ms.
- Works in the headset too whenever the PC holds the full rate (lower render scale), which gives the first captures with real
  controller prediction during a pouch grab.

Sim side: `simulated_xr` answers a located time by extrapolating from the last two script samples (velocity x (time - sample time)),
so generated frames get real head and grip steps and the **predicted** variant is exercised.

### 5.4 Scorer (`tools/spacewarp_truth_score.py`, numpy + PIL as the existing tools)

Per layer, cut by T's ID mask dilated 8 px: hands, held, body, body items, near world (< 2 m), far world, movers (motion w >= 1 px),
disoccluded (cells the pass filled), edges (a 3 px band at depth or ID steps):

- PSNR and SSIM of G vs T on linear-light luminance; FLIP if the `flip-evaluator` package is installed (optional, not required);
- **silhouette IoU** of each object: G's cell IDs vs T's ID mask, and the edge displacement in display pixels (p50, p95);
- **defect area**: connected regions where |G - T| > 24 levels after the best match within +-1 px, as a share of the layer; the largest
  region in pixels (this is what the eye sees as "an artifact");
- flicker as in `spacewarp_capture_ab.py`, with T in X's place;
- **noise floor**: the same metrics for two real frames of a still scene with still poses (TAA jitter, particles): what "native vs
  native" scores. Every threshold below is relative to it.

### 5.5 Scenario set (both games; each a script with fixed poses over time)

pouch take left and right (hand to belt, take, lift); holster draw and return; sword swing across a near wall; gun aim along a table
edge; open hand hovering 5 cm over a table and sliding; look-down walk and run (`look_down_walk`); strafing past a fence or railing
(thin geometry); walking through a doorway within 0.4 m; NPC walking past at 2 m and a melee swing; fire or smoke in view; a window;
Blink and a snap turn (cuts); a held prop thrown.

### 5.6 Acceptance (oracle variant; predicted reported beside it)

| Metric | Bar |
|---|---|
| Hands / held / body / body items: silhouette IoU | >= 0.98 on p5 of frames |
| Same layers: edge displacement p95 | <= 0.5 display px |
| Every layer: defect area | <= noise floor + 0.02 % of the layer; largest region <= 64 display px, p99 of frames |
| Every layer: PSNR | within 1.5 dB of the noise floor's PSNR on p10 of frames |
| Flicker | <= noise floor + 1 level |
| `invented` + `unreached` | <= 0.1 % of the image on p95 of frames in the hand scenarios |
| Level 2 skips | <= 2 % of slots outside the cut scenarios |
| GPU | <= 2.0 ms per eye p95 at the bench size; generated frames late <= 1 % |
| CPU | present-to-present work p50 not above the baseline + 0.15 ms |

Passing the sim establishes the warp's correctness, not headset quality or comfort (AGENTS.md): each phase ends with a headset check
by the user, with the status counts of 3.6 as evidence.

## 6. Phases

Each phase ships on its own behind a knob (default off until the headset check, then default on with a revert knob), for both games.

| # | Phase | Contents | Test | Size |
|---|---|---|---|---|
| 0 | **Truth and counts** | Truth mode (5.3), simulated poses at the located time, the scorer (5.4), the scenario set, the 3.6 counters in the live status (the ones that need no mask). Baseline numbers for v1535 in both games. | Scorer self-test (identical images: no defects; a 1 px shift: the known displacement); the lab; a baseline table committed to this document | S-M |
| 1 | **Fixes that need no new input** | Depth jitter in `SourcePoint` / `Seen` / `PrevShows` (if a lab case shows the offset); no fill seed from the vacating class (C2); no generated frame on a cut frame and the one after (G2); mover threshold from the measured paired residual (D2); policy level 2 with the counters available. | New lab cases (jittered depth edge, hand on a touching surface, cut); truth: defect area in "hand over table" and "pouch" not worse anywhere, better in the touching cases | S |
| 2 | **Object IDs** (the main step) | ID mask in paired stereo (3.1), the object table, Classify by ID with today's rules as the fallback when the mask is not live, per-object steps for hands, held (rigid with the hand), body items, body. Removes A1, A2, A3, A6, most of A7. | Lab: ID cases (hand on coat, item changing owner between frames, wall at 0.3 m, weapon part outside its old capsule); truth: silhouette IoU bar on pouch, holster, sword-by-wall, doorway; CPU bar; `mask_live` share >= 99 % of generated eyes in a sim session, both games | M-L |
| 3 | **Exact silhouettes and arms** | Backward gather (3.4); arms as three solver segments (3.2, A5); held objects' own relative motion (A4). | Lab: a 1-texel wire in front of a mover survives; a stepped edge comes back anti-aliased (edge displacement bar); truth: edges layer, swing and reload scenarios | M |
| 4 | **Real pixels in holes** | Other-eye fill with gain, background plate, then pyramid inpainting for the rest (3.5). | Lab test 14 (striped wall behind a hand) against the hidden truth; truth: disoccluded layer PSNR and `invented` bar | M |
| 5 | **Quality-aware Auto** | Policy levels 1 and 3 (section 4), thresholds from phases 0-4's data, status rows. | `tests/frame_pacer_check.cpp` cases for the biased unlock; sim: level 2 share bar; headset decision on thresholds | S |
| 6 | Research, each separate | Rig-attached effects (ID 15, E2) after a draw census; confidence-gated mover cap and motion dilation (`FRAMEGEN-OTHER-MODS.md` items 3-4); a lit second render of the rig; generating later with re-located poses | A headset check per item | — |

Order: phase 0 is first because no phase can be judged without it (the hand rules have never been exercised by a sim, 5.2). Phase 1 is
the smallest user-visible step. Phase 2 is where the reported artifacts (pouch, weapons) should go; if only one phase is built, it is
phase 2 with phase 0's harness.

## 7. Where I am unsure

- The ranking in section 2 is from code and reports, not from measurement. In particular whether B1 (stepped edges) or C1 (invented
  fills) is the larger residual once IDs exist.
- B3 (depth jitter): the mechanism is in the code; its size in the image is not measured.
- D2: whether the paired-mode motion receipt carries the v1178 jitter correction.
- 3.1: the paired-stereo cost and eye tagging of the rig replay, and its DOTO offsets.
- E2: how many rig-attached transparent draws exist and whether they can be identified by owner.
- Section 1: how much of the half-rate time is GPU-forced (no GPU timings in those logs).
- All GPU costs in 3.7 are estimates from the per-stage numbers of the existing pass and AFW v2.

## 8. Measured (2026-11-29 night, phase 0 harness, DOTO sim)

### 8.1 The harness had to be fixed first

Every number before run `ab2` is invalid. Five harness bugs made the generated frame look far worse than it is:

| Bug | Effect | Fix |
|---|---|---|
| captures written synchronously (44-66 MB a frame) | 55-77 ms stalls: the truth frame's game step was 8-10 normal ones ("walk 11.5 % defect") | staging copies from a pool, one mapped a frame (`DO_NOT_WAIT`), written by a thread (`afw_capture_pump_`) |
| `simxr::configure()` does `control={}` after StartProbe read the knobs | `sim-paced` and `sim-pose-time` were never on: the sim ran 7 ms frames and no generated frame ever got a runtime-predicted head or controller step | knobs applied after `configure()` |
| the script clock was `GetTickCount64` (15.6 ms steps) | scripted hands moved 0 or 1.4 frames of their path per frame | the script sampled at each frame's display time (`poses_at`, sub-ms) |
| script hands are piecewise linear | every capture sat on an instant reversal | eased scripts (`gen_truth2.py`, `gen_truth_ab.py`) |
| a capture frame did extra work | the next game step grew with it | the truth is saved only when the next real frame has the generated slot's display time and both frame intervals agree within 15 %; else the same index is captured again |

Repeating a scenario per variant (A/B by repetition) also drifted between repetitions, so the final comparisons are **paired**: the truth
frame of each capture is compared with the production pass and with a second pass of the same source with one option flipped
(`spacewarp alt <option>`, saved as `-alt`; `tools/spacewarp_truth_score.py` scores both; scratchpad `ab_score.py` prints the pairs).

### 8.2 Where the generated frames stand (defect = share of pixels > 24 levels off after the best +-1 px shift)

| Phase | Defect % | Notes |
|---|---|---|
| still (noise floor) | 0.02-0.05 | TAA shimmer between real frames |
| hand held / slow reach | 0.02-0.035 | at the floor |
| fast reach (~1.1 m/s) | 0.2-0.3 | layer attribution: sleeve beyond the palm's reach (class 3) ~50 %, hand ~10-25 %, world ~25 %, holes ~12 % |
| steady walking | ~0 world shift (G->T 0 px) | |
| walk start (0.1-0.3 s), collisions | 0.4-4 | acceleration and stops: the step history cannot know (inherent to extrapolation) |

### 8.3 Decisions from paired and repeated A/B (pr2 / pr2g paired, ab2 / ab3 / ab3g repeated)

| Option | Result | Decision |
|---|---|---|
| edge gather (3.4, refined after Fable 5.2's review: sky/hole neighbours count, own-rig classes one surface, also from sky cells) | paired: equal or better on every captured frame, worse on none (slow reach 0.036 -> 0.026 %, hold 0.035 -> 0.025 %, walking hand layer 0.69 -> 0.50 %); GPU +0.06 ms per eye (`tests/spacewarp_pass_bench.cpp`, 2.15 -> 2.22 ms) | **default on**; `spacewarp-no-edge-gather` |
| drawn grip step for every hand (vs the runtime-predicted controller step) | controller step worse in most phases of three sessions | default kept |
| newest locomotion step (vs the 3-frame average) | average worse at walk start in two sessions | default kept |
| depth jitter correction (B3) | no gain | knob `spacewarp-depth-jitter` only |
| arm segments (ArmDisp) | doubled the hand error (it moved the hand's own texels by the elbow; Fable: lever arm of the wrist turn) | opt-in only |
| carry fix (the carry rule leaves palm-reach texels to the hand) | neutral standing, worse while walking with a swinging hand | opt-in `spacewarp-carry-fix` |
| forearm capsules (palm-to-elbow, ArmStep) | 7 % better on fast reach, worse at walk start / walking | opt-in `spacewarp-forearm` |

Open (next): while walking, the drawn hand's and elbow's own steps are worse than the play space's step for the hand's texels (the carry
fix and the capsules lose there): the drawn rig's step between real frames is not consistent with the cameras' while the play space
moves. Fixing that is the condition for the capsules (the largest remaining share of fast-reach error). Then holes (other-eye fill).
