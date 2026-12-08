# v1686: bad frames found by a truth lab (2026-12-08)

## Why v1685 did not fix the double image

The user's v1685 session (SteamVR, 120 Hz, game at about 78 fps) still showed frames "delivered off place". Every pacing lab metric passed, because those metrics read the poses the mod *claims* for each frame. They cannot see a frame whose image and pose disagree, or a correction the mod never applied.

## The truth lab (`LAB_TRUTH=1`)

`tests/spacewarp_variable_xr_check.cpp` now checks frames the way a headset shows them:

- **Scene:** a world-fixed scene is drawn into every eye image the lab game renders. It is a sphere of radius 30 m around the middle of the walk, with 24 markers on it. Each pixel gets the sphere's true depth, so the mod's spacewarp warps it like real geometry.
- **Capture:** at each `xrEndFrame` the simulated runtime copies the left-eye image it would show (the last released image of the submitted swapchain) and keeps the submitted pose and fov.
- **Measure:** after the run, the marker nearest the image centre is found (weighted centroid) and turned back into a play-space direction through the submitted pose and fov, as a compositor does. That direction is compared with where the marker truly is at the frame's display time.
- **Frame kinds:** each End is tagged with what it showed (`GameXr::lab_slot_kind`):

  | Kind | What the End showed |
  |---|---|
  | 1 | the real frame |
  | 20 + 10·m + pool | a generated frame |
  | 3 | a repeated real frame |
  | 5 | a repeated generated frame |

**Output.** One line per run: frames, frames with a marker found, gross (marker more than 7° from any true marker), az error p99, frame-to-frame jump p99, and mean and p99 by kind.

**Knobs:**
- `LAB_TRUTH_LIST`: frames over 1.5° and every gross frame;
- `LAB_TRUTH_ALL`: every frame;
- `LAB_TRUTH_DUMP=dir`: the first 6 gross images as PGM;
- `LAB_REACH`: the late-move reach.

In truth runs the simulator shows the last *released* image, as OpenXR requires (`keep_last_released`).

## What it found and what changed

Rows at 120 Hz, turning 120°/s:

| Row | Before | After |
|---|---|---|
| Late real frames (`LAB_LATE_EVERY=5 LAB_LATE_PERIODS=2.5`, 12 ms) | 103 gross of 1205; repeats about 7.6° behind | 5 gross, p99 0.33° |
| SteamVR End cost (`LAB_STEAM_COST`, 1-2 ms and 2 % 10-60 ms stalls), 22 ms | 55 gross, p99 0.66° | 5 gross, p99 0.38° |
| SteamVR End cost, 12 ms (the user's rate) | 31 gross, p99 2.3° | 5 gross; 13 of 1128 frames over 0.7°, all within a few frames of a stall |

1. **Repeated generated frames stood still.** In a run of holes (the real frame late, no new generation), the last generated frame was repeated with its own poses. The world fell about 1° behind per slot (up to 7-8°), then snapped forward: the "offset frame". Each generated frame now carries its real frame's walk and turn lines (`SlotGen::late`, `base`). A repeat moves it on from its own slot to the slot it shows in (`slot_rel_pose_`: O⁻¹ L(to)⁻¹ L(from) O · pose). Status `slots.hole_moved`.
2. **The display-delay line failed at SteamVR stalls** (`spacewarp_variable::Line`). An `xrEndFrame` stall makes the next frames several periods older than usual, and the line did two wrong things then:
   - it capped their correction at 1.5 periods;
   - a jump over 3 periods reset it, with no correction for the next 8 frames.

   Those frames were shown 8-13° behind. Now the usual delay is kept through such frames and their whole deviation is applied, up to 8 periods. The line starts again only after 6 such frames in a row (a delay that stays) or on a clock break of a second or more. Check: `tests/spacewarp_line_check.cpp`.
3. **The late-move reach went from 2 to 4 spans** (`GameXr::slot_late_reach`). After stalls of up to 60 ms, 2 spans of the frame step stopped the move short.
4. **Tried and removed:** showing the newer, already-finished real frame early in a hole. Truth A/B made it worse: 33 vs 11 and 7 vs 5 gross.

## What the lab still shows

- A few frames right after the longest stalls (about 60 ms) are still 7-9° behind. SteamVR itself has nothing newer to show there, so this reads as one stutter, not a steady double image.
- The lab models a constant head and the play-space turn and walk. Head-motion reprojection is the runtime's job and is not modelled.
- The truth check uses the left eye only.
