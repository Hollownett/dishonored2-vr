# SteamVR frame generation at Virtual Desktop quality: design (2026-12-09)

Goal (user): on SteamVR the mod's frame generation runs as well as it already runs on Virtual Desktop's runtime (VDXR).
Inputs: the code (feat/slot-pacing, v1703), the headset sessions of 2026-12-09 (V1698-RESULTS.md), and an independent
read-only review by Fable 5.2. This replaces patching one symptom per session with one model of the problem.

## 1. Why VDXR works and SteamVR does not

| | VDXR path (works) | SteamVR reserved slots (v1698-v1702) |
|---|---|---|
| Frame calls | A waiting thread only calls xrWaitFrame; the game's render thread calls Begin/End at its next safe point (game_xr.hpp:395-401, 4607-4623). | One frame thread makes every call, on the mod's own D3D11 device (4621); the game's images are copied across. |
| When a real frame gets its display slot | When it is finished: the Present takes the slot the waiting thread has open, or the next one. The display time is the runtime's real answer. | When its poses are located, about two frames (~40 ms) before it exists: `reserve()` forecasts the finish time plus a guard (slot_schedule.hpp:106). |
| Placement | Every real frame is redrawn for the moment it is actually shown (`retarget_real_`, 6666). | Redrawn for the reserved slot (a forecast), or shown as drawn (default since v1692). |
| Game rate | Free. | Free. |

Real frames land on uneven refreshes in both. VDXR hides the uneven rhythm because each frame is redrawn for its true
display time. SteamVR's slots cannot hide it: the time they redraw for is a guess made 40 ms early, and the guess misses
by whole refreshes. Too pessimistic, and a finished frame waits (lag). Too optimistic, and it is shown late, then the
next on-time frame jumps ahead (snap). Headset v1702, 70 s at 90 Hz: 13 % of real frames late, 16 % holes, real frames
1-6+ refreshes apart. Tuning the guard only trades lag for lateness (guard 85 vs 97: late 0.08 -> 3.3 %, holes the same).
**The fault is binding the slot early. It is design, not tuning.**

## 2. What SteamVR really forbids (fixed constraints)

- All frame calls from one thread for the session's life (two threads broke the session in v1453). So: one frame
  thread, the own device, copies and fences, and a budget of about 16-19 swapchains.
- An End later than about one refresh after the slot opens skips a refresh. End itself costs 2.5-4.7 ms, and 2 % of Ends
  stall 10-60 ms (SteamVR's, not ours).
- predictedDisplayPeriod is a throttle value, not the refresh (use RefreshClock / pacer_.base).

Not forbidden: deciding a frame's slot late. The frame thread always knows the slot it has open (it returned from
xrWaitFrame and has not yet ended it) and the grid after it. So at the moment a frame finishes, its display time can be
known to within one refresh, from facts rather than a forecast. That is what VDXR does with two threads, and it does not
need two threads.

## 3. The design: late-bound slots (VDXR semantics on one thread)

1. **Bind at finish, not at locate.** When the game's Present has a finished frame, the frame takes the earliest slot
   whose deadline it can still make. That is the open slot if the copy and End fit before about one refresh after its
   opening, else the next slot on the grid. The forecast shrinks from ~40 ms (two frame intervals plus GPU lag plus
   guard) to a few ms (copy and End cost, measured per session). No reservation, no guard.
2. **Redraw every real frame for its bound slot** with `retarget_real_`, as VDXR does. Poses located earlier are an
   estimate; the redraw moves the world along the turn/walk lines and the hands by their own step to the bound display
   time. This is the step that makes uneven rhythm invisible on VDXR.
3. **A finished frame is never held back** (drop v1690's "in its slot or later, never earlier").
4. **Generated frames fill every slot no real frame took.** They are planned from the last real frame. If a real frame
   binds to a slot that had a generated frame planned, the real frame wins and the generated one is dropped (VDXR's
   claim rule).
5. **The frame thread's job each slot:** wait, then send the newest bound real frame for this slot, else the generated
   frame for it, else the last image again (a hole). Rules that stay: End spacing of at least 3/4 refresh (v1700), lazy
   copies (v1689), generated frames in own textures (v1694), RefreshClock (v1683).

What it removes: the reservation forecast, the guard, the missed-slot accounting and its safety net, and the sleep that
held the game when it ran ahead. Those were all workarounds for binding early.

Risks:
- The redraw costs about 3.5 ms of GPU per real frame.
- Hands: v1695 showed that moving the layer moved the hands. The redraw moves hands by their own step, as on VDXR, but
  this is unverified on SteamVR at its ~118 ms prediction horizon.
- A wrong bind still costs one refresh. It should be rare, since the bind is made at finish time.

## 4. Order of work, each step gated in the lab before the next

**Step 0: make the lab honest (no product code).** Every slot change passed the lab and failed the headset, because
the lab's game finishes frames exactly on time. Two changes:
- Drive the lab game's frame times from recorded headset traces (xr-frame-timing.csv of v1700/v1702), with GPU-lag
  jitter.
- Add the missing metric: content age at display (display time minus the content's time). Report p50, p99, and the
  frame-to-frame age step p99, which is the lag-then-snap measured directly.

Gate: on the replayed traces, v1702 slots must reproduce the headset (about 13 % late, large age steps) and pinned must
stay flat. If it does not, the lab is not fit to judge this and the work stops there.

**Step 1: late binding (rules 1, 3, 4)** behind a delivery option (menu A). Gate on the replayed traces:
- age step p99 under half a refresh;
- under 2 % of real frames late;
- turn p99 (truth marker) no worse than pinned;
- real fps at least 0.95 of free-running;
- no new failures in the lab's protocol checks.

**Step 2: redraw every bound real frame (rule 2).** Same gate plus hands (hand marker).

**Step 3: headset A/B** against pinned (menu D, the default until A beats it).

**Model split:** Opus writes the specs and reviews. Sonnet implements each step from a written spec. Haiku runs the
labs and collects numbers. Only the main session touches the game, SteamVR, sims and build knobs.

## 5. Alternatives, ranked below the design

- **Pinned with uneven fixed patterns** (2,3,2,3 for 36 fps at 90 Hz; 1,2 for 60 fps). Lowest risk, but still a cap on
  the game. The fallback if step 1 fails its gate. It fixes v1700's 45 -> 30 fps cliff.
- **Generating at the deadline on the own device.** Needs a full snapshot of the inputs and relies on undocumented GPU
  preemption. Only if late binding leaves holes.
- **A D3D12 session with a high-priority queue** to cut SteamVR's End cost. Side research; needs the headset.

## 6. Open facts to settle

- VDXR's handling of a late frame is assumed (shown one refresh later), not measured.
- Whether SteamVR shows the last released or the last acquired image is unverified.
- Generated frames: VDXR has no per-frame logs to compare. "Perfect" is the user's verdict, which is the bar.

## 7. Step 0 findings (2026-12-09, lab on the replayed v1702 trace, 90 Hz)

- **The lab had not tested the shipped slot path since v1692.** It turned on `slot_replace` (layer-pose shifts) unless
  `LAB_SLOT_NO_REPLACE` was set. The product has it off unless build/slot-replace exists, and redraws real frames instead.
  Every slot run since then measured a path the headset did not run. All slot labs must now set `LAB_SLOT_NO_REPLACE=1`.
- **The lab never runs the own device**, so its generated frames live in 4 chain pools (1 shown + 3 planned) instead of
  the product's 8 stores (`gen_stores_on_()` needs `own_device_active_`). Its frozen-frame share is an overestimate.
- **The lag-then-snap mechanism is frozen frames, not only real-frame timing.**
  - Frames repeated (the previous image shown again while the head turns): 36-45 % of refreshes in the lab.
  - On the v1702 headset session, slot codes hole 551 + missed 433 = 16.5 % of 5,968 refreshes, plus 250 late real frames.
  - The image stands still, falls behind the head, and the next real frame snaps it forward.
  - The status "holes" figure does not count repeats of a generated frame.
- **Late binding (rules 1+3, `slot_late_bind`)** cut content age p50 from 148 to 127-138 ms and raised shown real fps
  from 18 to 21. It did not fix the frozen frames or the jump.
- **Planning generated frames through the p90 interval (`slot_gen_cover`)** changed frozen refreshes only from 356 to 333.
  In the lab the limit is the pools; on the headset it is unmeasured.

Revised order:
1. The lab runs the own-device store path.
2. Frozen frames are counted as such: status and lab, per kind, including runs.
3. Generation covers every slot until the next real frame arrives (on demand, as on VDXR).
4. Late binding.

Both switches stay off by default.

## 8. On the product path (LAB_OWN_DEVICE=1, same trace)

| | age p50 | age step p99 | jump p99 | frozen refreshes | runs of 3+ |
|---|---|---|---|---|---|
| v1702 as shipped | 147 ms | 313 ms | 2.43 deg | 20.1 % | 22 |
| plan through p90 (`slot_gen_cover`) | 152 | 59 | 2.38 | 17.2 % | 16 |
| late bind only | 135 | 80 | 3.23 | 40.8 % | 61 |
| both | 129 | 60 | 2.43 | 15.1 % | 14 |

- Late binding alone is worse. Real frames shown early leave the planned generated frames on the wrong slots.
- Both together are the best so far, and still 15 % frozen.
- The cause is no longer how many generated frames are planned: 749 posted for about 700 needed. 182 of them were
  dropped because their slot passed before they finished. All passes for a real frame are made in one batch at its
  Present, and the earliest slots come due before the batch is done.
- Raising kMaxGen to 7 overflows an array sized for 8 pools (lab crash). Reverted; a resize is needed first.

Next: generation timing. Make each generated frame finish before its own slot, nearest first, as close to its slot as
possible: per-slot generation (VDXR's on-demand model) instead of one batch per real frame.

## 9. v1704, verified (corrects section 8 and the v1704 commit message)

My first v1704 lab checks were partly wrong: a baseline build overwrote the new lab exe with the old code. Redone on a
verified exe, 3 runs each, v1702 trace, product path:

| | old (v1703 + counters) frozen / jump p99 | v1704 |
|---|---|---|
| 90 Hz | 20.1 % / 2.32 deg | **9.4 %** / 2.40 deg |
| 120 Hz | 35.7 % / 2.37 deg | **19.5 %** / 2.21 deg |

- Frozen refreshes are halved: this is real.
- The jump p99 is unchanged within run-to-run spread. The earlier 2.43 -> 2.00 deg was a single run.
- Default suite (two full runs of v1704 and one of the old build): each run fails a different one or two rows. The
  light row failed once and passed alone and in the second full run. No consistent regression.
- Remaining freezes are mostly slots past the plan: 181 of 220 at 120 Hz, where a 90 ms game frame spans 11 refreshes.

Next: top-up generation, as Fable section 4 step 3. When the frame thread sees a slot coming with no generated frame,
the render thread makes one pass at a safe point. This needs the last real frame's inputs kept until then. A written
spec comes first, then Sonnet implements it. The real-frame jump (about 2.3 deg p99) is a separate problem: real frames
shown after the slot they were redrawn for.

## 10. v1705: 12 stores instead of a mid-frame top-up

The inventory of the generation pass (about 600 lines, keyed to the current frame number) showed a top-up made in the
middle of the game's next frame would need all of these:
- a GPU copy of the game's depth: the pass borrows the live texture today;
- snapshots of the cameras, views, history and turn lines;
- mid-frame work on the game's context, with its state saved and restored. This class of work caused the v1421 and
  v1444 hangs.

Generated frames live in the mod's own textures, not in SteamVR swapchains, so the plan can simply reach further:
- kPools 8 -> 12 and kMaxGen 7 -> 11. The chain pools stay at 4, so SteamVR's swapchain budget is unchanged.
- Lab, 3 alternating runs each, v1702 trace:

| | 8 stores, frozen / jump p99 | 12 stores |
|---|---|---|
| 120 Hz | 20.4 % / 2.14 deg | 8.2 % / 1.76 deg |
| 90 Hz | 9.3 % / 2.14 deg | 6.9 % / 2.49 deg (within noise) |

Costs:
- About 36 MB of VRAM per store at headset eye size.
- The GPU time of the extra passes, which the lab does not model. The headset's real fps in heavy rooms will show it.

Remaining freezes (about 60-90 per 10 s) are still "none planned". Their cause is next on the list: gaps longer than
the p90-of-8 forecast, or the plan's start slot. The mid-frame top-up stays the fallback if the headset shows them.

## 11. Coverage forecast: p90 vs max of the last 8 (lab, 3 alternating runs each, 12 stores)

| | p90 frozen / jump p99 / posted | max of 8 |
|---|---|---|
| 120 Hz | 7.5 % / 1.78 deg / 1177 | 6.3 % / 1.78 deg / 1292 |
| 90 Hz | 7.4 % / 2.31 deg / 895 | 6.3 % / 2.57 deg / 1026 |

Max-of-8 saves about 1 point of freezes for 10-15 % more generated passes, which costs GPU time the lab does not
model. The default stays p90 (`slot_gen_cover_pct`, lab `LAB_COVER_PCT`). About 6-7 % frozen is this approach's floor
on the v1702 trace. Further gains need the next real frame sooner, or a mid-frame top-up (section 10). The headset
session decides whether that is needed.

## 12. Strict vs lenient runtime (plan section "General for every runtime"), v1705, 2 runs each

| | frozen strict / lenient | jump p99 strict / lenient | skipped per 1000 strict / lenient |
|---|---|---|---|
| 72 Hz | 6.3 / 6.1 % | 2.15 / 2.35 deg | 13.5 / 13 |
| 90 Hz | 7.2 / 6.8 % | 2.38 / 2.13 deg | 18.5 / 18.5 |
| 120 Hz | 8.0 / 8.4 % | 1.67 / 1.90 deg | 25 / 20.5 |

- Behaviour is the same within noise. The design does not depend on SteamVR's late-submit rule.
- Strict costs late Ends (up to about 147 per run at 120 Hz, none on lenient) and some real frames at 120 Hz (138-150
  vs 165).

Plan items still open:
- Paths are still chosen by runtime name: the VDXR versus one-thread split in `spacewarp_thread_ready_`. This is
  untouched because the plan keeps the Virtual Desktop path as it is.
- No runtime other than SteamVR has been measured.

Correction to section 12: the own-device choice is already a capability check by default. With no knob file,
`dxgi_probe.cpp:22331` sets 1: every runtime but Virtual Desktop. Creation failures and a refused binding fall back to
the game's device. The "SteamVR only" branch applies only to the explicit `steamvr` knob value. What still uses the
runtime's name is the Virtual Desktop path itself, which the plan keeps unchanged.
