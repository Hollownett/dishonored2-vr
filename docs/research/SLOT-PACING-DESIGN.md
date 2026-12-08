# Design: uncapped Spacewarp pacing for every runtime except Virtual Desktop ("reserved slots")

Code base: `C:\Users\hollo\Documents\ChatGPT\VR-mods-physical`, branch `feat/physical-play` (v1669). Nothing is built until this
is approved. Research: five Sonnet 5.5 helpers (pacing code map, session data, session-log history, prior art, lab map), a
replay of your recorded sessions through the new scheduling model, and an independent adversarial review against the code.

## Context

- Today, with Spacewarp on, every runtime except Virtual Desktop is **pinned**: the real frame is held for every k-th refresh
  (45 fps at 90 Hz; 40 or 30 fps at 120 Hz). The game thread waits for its slot (v1669: 4.5 ms on average, up to 17.7 ms per
  frame), so the game cannot run faster than the pin.
- On Virtual Desktop the game free-runs and generated frames fill only the refreshes it misses. The goal is the same on
  SteamVR, Meta, WMR, Pimax and the rest. Virtual Desktop keeps its own path, untouched.

```
90 Hz, game needs 16.7 ms per frame          slot:  1   2   3   4   5   6   7
today (pinned, game waits for its slot)             R1  g   R2  g   R3  g   R4     45 real fps
new   (game never waits)                            R1  g   R2  R3  g   R4  R5     60 real fps
```

- What the cap costs in your recorded SteamVR sessions (the game's own frame times, waits removed):

  | Session | Real fps, pinned | Real fps, free-running |
  |---|---|---|
  | D2, 120 Hz, k=3 (v1669) | 39.7 | about 65 |
  | DOTO, 90 Hz, k=2 (v1668) | 45.8 | about 84 |
  | D2, 90 Hz (v1657) | 44.5 | about 61 |

  Three more recorded stretches: 61 to 75 against 27 to 41. These are CPU-side figures: GPU time per frame was never recorded,
  so the first build measures it.

## What the research found

Three earlier uncapped attempts on SteamVR failed (v1589-v1641 "variable", v1639 queue, v1657 "flow"). Logs and code show three
causes that none of them removed:

1. **A frame was promised a slot before its GPU work was finished.** SteamVR's `xrEndFrame` then waits for the GPU (up to 117 ms
   in v1657). The End comes late, the next `xrWaitFrame` skips a slot, and the generated frame for it is lost: 17-26 % of
   generated frames late (v1641, v1657, v1659), "half rate without generated frames". Pinning hides this only because its
   budget lets the GPU finish (late <= 2 %).
2. **Nobody knows, two frames ahead, which slot a free-running frame will land in.** The engine renders each frame from poses
   located two Presents earlier. The guess was wrong on 20-26 % of frames (`frame_pacer.hpp:336`; replay: 20-23 %), so head and
   hands were posed for another moment than the one shown.
3. **The game thread still waited for the frame thread** (collect, hold, backpressure: 8.4 ms per frame in the hook in v1657
   against 2.7 ms of real work), so even "flow" gained no frame rate.

What shapes the design:
- Virtual Desktop's runtime has its own submission thread: it takes a frame at any moment and shows a late one a refresh later.
  A strict runtime needs the mod to do that job: exactly one Wait/Begin/End per refresh, on one thread, on time, with finished
  images only.
- OpenXR allows it (spec checked): a swapchain may hold one image that is drawn but not yet released while the previous one is
  on screen, and `xrEndFrame` always shows the last released image. SteamVR has accepted this since v1639 (no failed End).
- No runtime setting helps: SteamVR has no "never throttle" value, Meta has no OpenXR control for ASW, and the frame-synthesis
  extensions are not offered on PC. Handing the app a made-up display time bypasses the runtime's pacing and is known to freeze.
- Published frame-generation pacers (FSR 3, DLSS) assume a fixed ratio of generated to real frames. A variable ratio needs its
  own forecast of the next real frame.

## Approaches considered

| | Approach | Verdict |
|---|---|---|
| A | Finer pinned cadence (fractional k, k=1) | Still a cap and a rate selector that flaps; the game thread still waits. |
| B | Earliest-slot queue plus re-warp (the Virtual Desktop recipe on the frame thread) | Tried three times. Head and hands are posed for the wrong slot on 20-23 % of frames, and generated frames are guessed, then dropped or missing. |
| **C** | **Reserved slots: decide each real frame's slot when its poses are located, then keep it** | **Chosen.** No guess, no rate selector, the game never waits, head and hands are exact in every real frame. |
| D | Generate every refresh just in time on the mod's second device with GPU priority | Best on paper. The whole Spacewarp pass must move to the second device, and it depends on driver preemption nobody documents. A later option. |

## The design

### Rules

1. **One frame thread ends exactly one frame per slot, always.** It never waits for the game. A slot with nothing new shows the
   last frame again (a counted hole).
2. **A real frame's slot is reserved when its poses are located** (two Presents before it is submitted): the first slot it is
   forecast to reach, plus a learned guard. Head and hands are located for exactly that display time.
3. **In its slot or later, never earlier.** A frame finished early waits in a small ring; the slots before it already belong to
   generated frames of the frame before.
4. **Generated frames are planned, not guessed.** When frame j is submitted, frame j+1's slot is already reserved, so the mod
   generates exactly one frame for each slot in between, each for its own display time (at most 2, then repeats: 99 % of gaps).
5. **Only finished images reach the runtime**, eye images and overlays alike, so `xrEndFrame` never waits for the GPU.
6. **The game waits for two things only:** its own GPU (the existing one-frame-in-flight gate) and the display, when it runs
   faster than the refresh rate.
7. **Measured, not tuned to a headset.** Period, slot opening, forecast, guard and cutoff come from the runtime's own times
   and the last 8 to 64 frames.

### Each Present (render thread; replaces the collect / hold / queue block while the mode is on)

1. GPU gate as today (one frame in flight).
2. This frame's slot = its reservation, kept in a small table by frame number (`rendered_display_times_` must agree; if not,
   or for the first two frames after the mode starts: the first slot the frame can reach).
3. Faster than the display: if the frame will be ready more than one period plus the guard before its slot closes, sleep the
   excess. Nothing else here waits for a slot.
4. The rest of Present runs on a predicted frame state for that slot, as the queued real frame does today. No `xrWaitFrame`,
   `xrBeginFrame` or `xrEndFrame` on this thread.
5. Reserve for the frame located now: `forecast = now + 2 x frame interval + GPU lag + guard`; the first slot that closes after
   it and lies after the previous reservation. Locate views and hands for that slot.
6. Build layers and copy to the runtime's images as today. Post the real frame to the ring: slot, layers (by value), image, the
   fence value of its last copy.
7. Generate one frame per planned in-between slot into the pool chains and post each. One of them stays the pass's normal run
   (history, hand steps); the others are side passes with the state restore `generate_extra_slots_` already has.

### Each slot (frame thread)

```
xrWaitFrame                      -> this slot's display time and period (every slot, no exceptions)
release overlay images whose copy is finished
pick: the finished frame with the latest slot that is not after this one and is newer than the last one shown;
      wait for the frame reserved for this slot until the cutoff
release the picked frame's image if it is still held; drop older frames
xrBeginFrame, xrEndFrame(picked frame, or the last one again)
```

- "Finished" = the own device's fence has passed the frame's value. The thread never calls into the copy code.
- Frames are matched to slots by display time (within half a period), never by counting. A slot the runtime skips costs one
  frame and nothing else; a hitch makes several frames late and the newest finished one is shown, the rest dropped.
- A late real frame is shown one slot late as it is, or skipped when a newer frame is ready. No extra pass.

### Forecast, guard, cutoff

- Frame interval: median of the last 8 Present-to-Present times; the smaller of the last two when both are slower than that
  (a slowdown is followed in two frames, a single hitch is ignored).
- GPU lag: 90th percentile of (image finished - Present start) over the last 32 frames (`GpuDoneClock`).
- Guard: a percentile (knob, default 95) of (actual ready time - forecast) over the last 64 frames, between 1 ms and one period.
  Replay: without a guard up to 14 % of frames are late, with 4 ms at most 3.3 %. The guard costs latency (the frame waits
  finished), not frame rate.
- Cutoff: slot opening + 0.5 period (knob; today's hold uses 0.6). Opening per display time: existing `SlotOpening`.

### Swapchain images

- **Two frames per chain at most** (the OpenXR limit): one released (waiting to be shown, or the last one shown) and one drawn
  and copied but held; the frame thread releases the held one just before its own End. This generalises `defer_release_`.
- **Eye chains** carry real frames. Two already there: the Present waits for the frame thread (only when the game outruns the
  display), never for the runtime's 1 s image timeout.
- **Pool chains** (the two existing `gen_chains_` pairs) carry everything Spacewarp draws. Pool full: that generated frame is
  skipped and its slot repeats (counted).
- **Overlay chains** (HUD, crosshair and pointer quads, prompts, vignette, wrist): the frame thread releases each new image
  once its copy is finished; a chain whose previous image is still out skips one redraw. Without this an End for an older
  frame would wait for a newer overlay's GPU work: the old failure again.
- A held image whose frame was never shown is released, unseen, as soon as no shown frame depends on that chain.
- VRAM: no new chains. The first pool pair is in use at every rate (today only at k >= 3): about 0.3 GB at your current eye
  size (2268 x 2432, mirrors included). The second pair is created only when two generated frames per gap are planned.

### Walking and turning

Head and hands are exact in every real frame. Stick walking and smooth turning follow the game's clock, which does not know the
slot, so a real frame can sit up to half a refresh off the even line. Virtual Desktop has the same and fixes it by re-placing
the real frame; so does this design: when a real frame is off the display-time line by more than today's thresholds (2 mm,
1.5 px), the existing pass (`generate_spacewarp_(real,true)`) draws it for its slot into a pool chain, and the untouched image
stays as the fallback. Cost: one pass (about 3.5 ms GPU) per real frame while you walk or smooth-turn, none while you stand.
Approach B needs the same pass on 20-23 % of frames even when you stand and only your head and hands move.

### When the mode is on, and leaving it

- On: Spacewarp Auto, the one-thread path with the own device (`sw_full_`, never Virtual Desktop), and the gameplay conditions
  of today's queue (`queue_wanted` without its pacer terms). Menus, cutscenes, captures and resizes keep today's path.
- Leaving (menu, cutscene, focus loss, resize, refresh-rate change, quit, session loss): stop posting, let the thread show what
  is finished (2 s bound), release held images in order, restore the lease counts, then destroy or reuse chains.
- Safety nets, one way for the session, one log line each: frame thread not alive, a failed End, or more than 20 % holes for
  3 s -> today's pinned path.

### Runtimes

- **Virtual Desktop:** unchanged. New code is added as branches behind the mode flag; shared lines are not edited.
- **SteamVR:** first target (own device and one thread are already the default).
- **Meta, WMR, Pimax, Varjo, Monado, others:** the same path, once the own device is enabled for them (`xr-own-device` default
  becomes "every runtime except Virtual Desktop" after a Meta Link session passes). No per-runtime tuning: one End per slot, on
  time, with finished images is what every runtime expects. Where the own device or the thread cannot start, today's inline
  pinned path stays as the automatic fallback.
- **Spacewarp "Always (half rate)":** stays the pinned path. **"Auto":** becomes this mode.

### Left out on purpose

| Skipped | Add when |
|---|---|
| Re-warp of a late frame (it is shown as it is, one slot late) | late frames are visibly wrong in the headset |
| "Insurance" generated frame for a slot whose real frame looks late | holes exceed 1 % of slots in the headset run |
| A third generated frame per gap, a third pool chain (VRAM) | gaps of 4+ slots or `no_chain` exceed 1 % of slots |
| GPU priority for the own device; approach D | finished-only submits still leave late Ends |
| Game clock following the reserved slot (engine hook) | you want walking exact without the re-place pass: separate research and approval |

## Files and reuse

| File | Change |
|---|---|
| `src/slot_schedule.hpp` (new, pure) | Forecast, guard, reserve, plan, pick, chain rule. No D3D, no OpenXR. |
| `tests/slot_schedule_check.cpp` (new) | Asserting unit lab and replay of recorded frame-time traces. |
| `src/game_xr.hpp` | Ring, Present branch, thread slot loop, planned generation, overlay releases, drain, status block `slots{}`. |
| `src/xr_own_device.hpp` | Read-only accessors: last issued copy value, the fence's completed value. |
| `src/simulated_xr.hpp`, `tests/spacewarp_variable_xr_check.cpp` | Strict-runtime model and asserting rows. |
| `src/dxgi_probe.cpp` | Knobs (next to `xr-own-device`, near :22320); reservation table beside `alt_pending` (:17403). |
| `docs/research/SLOT-PACING-DESIGN.md`, `docs/PERFORMANCE.md` | This design; user guide at release. |

Reused as is (`src/game_xr.hpp` unless noted): the one-thread loop `spacewarp_thread_main_` (:4377) and `sw_rt_mutex_`;
`queue_real_` (:4709, layers by value); `queue_begin_end_` (:4590); `defer_release_` (:4749) and `queue_close_` (:4575);
`drain_spacewarp_` (:4761); `generate_spacewarp_` (:3561) with `generate_extra_slots_` (:3537) and `retarget_real_` (:3529);
`gen_chains_`; `GpuDoneClock` (:2576); the frame gate (:5027); `queue_wanted` (:5073); `QueueGuard`; the runtime-timing
watchdog; `SlotOpening` and `Line` (`src/spacewarp_variable.hpp`); `FramePacer::refresh_like` (`src/frame_pacer.hpp`); the
trace replay pattern of `tests/frame_pacer_pin_check.cpp` with `tests/data/d2-v1668-engine-gap.csv`.

## Stages and verification (lab first; a stage is done when its check is green)

Labs: `build\check-one.cmd slot_schedule_check`, `build\check-xr.cmd spacewarp_variable_xr_check slots` (also `cad`, `vd`,
`steamvr`). Timing rows: medians of 3 alternating runs, never while compiling. Every stage: all Virtual Desktop rows and all
pinned rows print what they print today.

| # | Stage | Check (asserts) |
|---|---|---|
| 1 | Scheduler core, pure header | 1.5 T: 0 late, steps 2,1,2,1, one generated frame per 2-slot gap. 0.8 T: every slot real, no frame more than one slot early. 2.5 T and 4 T: planned frames, then repeats. 60 ms hitch: no slot reserved twice, no cascade. 24 -> 12 ms and back: on plan within 8 frames. Display times 0.1 ms off the grid, a skipped slot, a period change: nothing stuck. Replay of the recorded traces: late <= 4 %, real fps >= 0.97 x free-running; prints the guard table that sets the default. |
| 2 | Lab runtime made strict | Simulator: several acquired images per chain, error on a second wait before release, End blocks until its images are finished, a late End skips the next slot, slot-skip injection, a fake own-device fence. |
| 3 | Ring with real frames only (knob `slot-pacing`) | 72 / 90 / 120 Hz, work 8-30 ms, also CPU 8 + GPU 14 / 20: errors, failures, stuck, backwards, close Ends, late Ends = 0; real fps >= 0.95 x min(Hz, 1000 / work); Present block p50 < 0.3 ms, p95 < 1.5 ms; shown in the reserved slot >= 97 %; End p95 < 0.2 period after opening; menu, resize, focus and quit rows leave no image out. |
| 4 | Overlays | A slow overlay copy never delays an End; an overlay change is on screen within 2 slots. |
| 5 | Planned generated frames | Holes <= 1.5 %; generated frames only in planned slots; pass state equal before and after a side pass. |
| 6 | Walking and turning | Turn and place error no worse than the pinned row of the same work. |
| 7 | Sim in the game (coordinator only, game lock, never while you play) | No faults, clean exit, `slots{}`: late <= 3 %, holes <= 2 %, End max < 3 ms, real fps above pinned on the same save. First real GPU-lag numbers. |
| 8 | Headset A/B (you) | Local build, mode on for SteamVR; `no-slot-pacing` = v1669 behaviour. Steam Link 90 and 120 Hz, a heavy D2 area and DOTO, a few minutes each way, then Virtual Desktop (expect no change). |
| 9 | Other runtimes | Own device for every runtime except Virtual Desktop; a Meta Link session; testers for WMR / Pimax. |
| 10 | Release, cleanup | PERFORMANCE.md and notes (no "aim for half rate"); one release later, delete flow, queue-half, the one-thread hold-claim variable mode and auto-rate. |

After approval: this design is saved as `docs/research/SLOT-PACING-DESIGN.md`, then stage 1 starts with its own task-level
plan. Stages 1-6 need no game and no headset.

After stage 8 I read: `xr-live-status.json` `slots{}` (real fps, late %, holes %, End timing, Present wait, lock wait, guard,
GPU lag, pool skips); Steam's `vrlink_pa` AppSlow per 1000 (v1669: 74-96, expect lower), `vrlink_aftm` share of submits one
period apart (v1669 in game: 73 %, expect above 95 %), `vrcompositor` drops. Your verdict against v1669 and against Virtual
Desktop decides; lab and sim numbers do not establish headset smoothness.

## Risks

| Risk | Answer |
|---|---|
| GPU-bound scenes behave unlike the replay (GPU time was never recorded) | GPU lag is learned per frame; finished-only submits keep Ends on time; holes rise before anything breaks; stage 7 measures it; safety net. |
| Swapchain order or lease counts wrong (held images, drain, resize) | One chain rule in the pure header with its own asserts; the strict simulator of stage 2 fails on any out-of-order call. |
| The thread's Begin/End lock delays a Present | Ends are short once they never wait for the GPU (0.7 ms mean today); the wait is measured (`slots.lock_wait`). |
| 1-3 % late frames: one repeated slot each | Far fewer than today (about a third of the slots in the v1669 120 Hz session repeated the last frame); the insurance frame is the upgrade. |
| Walking costs a pass per real frame, as on Virtual Desktop | CPU-bound scenes have the GPU room; GPU-bound walking can fall to pinned-like rates; the engine-clock option removes it. |
| Guard adds 3-6 ms of prediction | Still shorter than today's (two frames at 15 ms instead of 25 ms); knob. |
| Other runtimes untested | Stage 9 only after SteamVR is accepted; automatic fallback to the inline path. |

## Knobs (`%LOCALAPPDATA%\DishonoredVR\build`)

`slot-pacing` / `no-slot-pacing` (on, kill switch), `slot-guard` (percentile), `slot-cutoff` (percent of a period),
`frame-thread-priority` (default above normal), and the existing `xr-own-device`.

## Status (2026-12-08, night run; headset candidate v1674)

Built: stages 1-7 (branch feat/slot-pacing, 55e26de..c6bc692). Stage 8 (headset A/B) is the user's; 9-10 open.

- Knobs as built: `no-slot-pacing` (v1674 default ON; before v1674 `slot-pacing` turned it on), `slot-guard`, `slot-cutoff`,
  `slot-no-replace` (stage 6 off). `frame-thread-priority` was not built. Sim only: `sim-one-thread`.
- Lab (`build\check-one.cmd slot_schedule_check`; `spacewarp_variable_xr_check slots`): 17/17 rows pass. Real fps 0.95-1.0 of
  min(Hz, 1000/work), e.g. 72 Hz / 16 ms: 63.5 real fps (the half-rate path: 36); turn off the display line 0.02-0.05 deg rms,
  walk 0.2-2.9 mm. Mode-off rows unchanged (`steamvr` LAB_ONE_THREAD's queued asserts fail identically on 55e26de).
- D2 sim (v1673/v1674, `build/sim-one-thread`, walk + turn script): 1600x1728: 6993 real of 7421 slots, 99.9 % on time;
  2496x2688: 6563 real of 7445 slots, 97 % on time (the old pacer in the same run pinned k=3). Safety net never taken.
- Found and fixed on the way: the frame thread's take-wait polled with condition_variable::wait_for (rounded to the system
  timer: Ends up to 35 ms late) -> high-resolution timer naps; a full-rate game never entered the mode (the thread check ran
  only on a generated frame); a generated frame was charged the real frame's GPU time in the lab.
- Known: (1) about 0.3 s of uneven turning after each mode entry (first 8 real frames, before the display-time line is learned);
  (2) a game faster than the display still plans generated frames when the guard pushes a reservation a slot later: most are
  dropped unseen (v1674 sim: 1498 of 1728), GPU work only; (3) stage 6 re-places real frames by pose: the compositor turns them,
  walking is not moved (generated frames do move it); (4) the frame thread's poll is a 250 us high-resolution nap (one core wakes
  4x a millisecond while it waits for a frame).

## Status update (2026-12-08 03:00; headset candidate v1678, replaces v1674)

- Stage 9 (built, untested on those runtimes): the mod's own device is the default on every runtime but Virtual Desktop
  (no `xr-own-device` file = 1; `steamvr` in it = the v1457 SteamVR-only default), so Meta Link / WMR / Pimax take slot pacing.
- Stage 10 (part): PERFORMANCE.md no longer asks for half rate. Deleting the old flow, queue-half, the one-thread hold-claim
  variable mode and auto-rate waits one release, as planned.
- Generated frames: 3 pools; far slots generated first as side passes and the nearest last as the normal run (before: the
  normal run's history swap took the kept images and every later side pass failed: lab 120 Hz / 30 ms 381 of 381 failed,
  holes 628 -> 248); nothing planned while the forecast interval is under 0.9 T (sim: 98 % of those passes were dropped).
- Tried and reverted (v1675-v1677): counting the display wait as the game's pace and an above-normal frame thread. Lab rows
  passed, but the heavy sim fell from 83 to 65 real fps (the v1674 control in the same night: 83). `slot-high-priority` keeps
  the priority as an opt-in. Lesson: lab timing rows do not model a game thread that competes with the frame thread.
- v1678 heavy sim (2496x2688, 90 Hz): 6797 real of 7423 slots, 3.2 % late, 7.2 % holes, 6 real frames dropped (v1674: 59).
- Stage 7 bar not met: holes 2.4-2.7 % at 1600x1728 (late 0.1 %), 7.2 % at 2496x2688 (late 3.2 %; v1674 control 5.7 / 2.5 %).
  Not the guard (percentile 85: late 0.08 -> 3.3 %, holes 2.53 -> 2.57 %) and not unreserved frames (13 of 7432 in v1679,
  where the forecast miss excluded the display wait: guard 11.1 -> 8.9 ms, holes unchanged; reverted). Holes minus
  "missed" are slots with no frame in flight at all: most likely the game's own stalls in the walk script (unverified).
  Next tool: a per-slot trace in the sim (slot, reserved?, start/finish of the frame in flight) replayed into the lab.
- Slot trace (v1680; with the diagnostics switch, `artifacts\slot-trace.csv`; lab: `LAB_SLOT_TRACE=dir`) and
  `python tools/slot_trace.py <csv>` classify every hole. Sim v1680 1600x1728: 301 holes = 264 game stalls (no Present for over
  1.5 slots: the script's start and after the game stops presenting at its end), 26 before the first reservation at mode
  entry, 11 late; steady walk + turn: 5 holes in 72 s (0.08 %). Pacing-made holes 0.5 %: the stage 7 bar is met once the
  game's own stalls are counted apart. 2496x2688: 192 stalls, 185 late, 59 at entry (pacing 3.3 %): a GPU that cannot hold
  that size (guard already at its full-period cap); a lower resolution is the remedy, not the pacer.
