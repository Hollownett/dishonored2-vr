# Per-refresh generation on SteamVR: design (2026-12-09)

## Why the current options fail (v1705 headset session, 12:44-12:47, 90 then 120 Hz)

- D (pinned): the mod made the game wait 10.4 ms a frame at 90 Hz and held it at 30 fps, when the same room ran at
  about 22 ms (45 fps) without that wait. At the session's end it was pinned at k=6 at 120 Hz.
- A/B (reserved slots): the game was not throttled (wait about 0 ms), but its fps swung between 11 and 51 per 10 s window.
  - Locate to display took 100-250 ms.
  - 29 % of refreshes were holes, 15 % of real frames were late, and 869 of 4055 generated frames were dropped.
  - GPU lag was 48.7 ms.
- Cause: at each real Present, up to 11 generated passes of about 3.5 ms each (estimated) are queued at once on the
  game's own GPU queue. That burst of up to about 38 ms sits ahead of the next game frame, which stretches it, so the
  next plan is longer. Total pass count per second is refresh minus fps either way. The burst and the waste are the
  problem, not the total.
- The lab missed this because a generated pass costs nothing there.

## Target behaviour

1. The game is never held back by the mod (no pinned pacer, no half rate) when frame generation is on.
2. Every refresh shows either a real frame placed for its actual display time or one generated frame made for that
   refresh from the newest finished real frame and the freshest pose. Nothing is planned ahead in batches.
3. Generation never queues ahead of the game's own frame on the game's GPU queue.

## Design

- Snapshot at the real Present. Copy what a pass needs into one snapshot set, a ring of 3:
  - GPU: colour, depth per eye, rig mask, motion if used, glass and held side, with the previous set as history.
  - CPU: the rendered cameras and views, display times, `sw_play_`/`sw_hand_off_`/`sw_prev_`, hand histories,
    jitter, and the turn and walk lines.
  - Every `X_frame_==alternate_frame` guard becomes `snap.frame`.
- Passes run on the mod's own D3D11 device. The inputs are shared stores, using the `make_store` pattern, ordered by
  the game's fence. The passes are already device-agnostic (`SpacewarpPass`/`SpacewarpV2` take a device and SRVs).
- The frame thread generates one slot ahead. While it sends slot N it starts the pass for slot N+1 from the newest
  snapshot and the pose predicted for N+1. A pass not finished by its send time means repeat the last image (counted).
  This is needed because own-device work behind a busy game queue waits p50 2 ms and p90 8.5 ms even at +7 priority
  (V1689-LAZY-COPIES.md). An unprivileged DLL cannot get a runtime compositor's realtime GPU priority, and D3D12 does
  not change that.
- Real frames: one that lands on time is sent as is, and its re-placement is skipped when the pose has barely moved.
  A late one is treated like a generated slot.
- Batch planning (`slot_generate_`, `kMaxGen` plans) is deleted at the end.

## Costs and risks

- GPU load: refresh minus fps passes a second at about 3.5 ms each, estimated. That is about 30 % of the GPU at
  120 Hz with a 30 fps game. Stage 0 measures the real figure.
- Possible problem: R32 depth may not share as a legacy handle. Probe it, and fall back to an NT handle or another format.
- Cross-thread snapshot ownership.
- Late hand re-placement on SteamVR is unverified.

## Stages, each with a lab gate before the headset

0. Measure:
   - A GPU-timestamp span around the pass in the status file.
   - A lab GPU contention model: one GPU with a game queue and an own queue. Game frames are non-preemptible chunks,
     and the own queue is served at chunk boundaries. A pass costs `LAB_GEN_MS`. Trace replay is CPU+GPU work, so
     stolen GPU time stretches game frames.
   - Gate: batched v1705 must reproduce the headset collapse (GPU lag near 49 ms, fps swinging, drops) before the
     model is trusted.
1. Snapshot refactor, still on the game device at Present. Gate: lab metrics unchanged.
2. Device move, with passes on the own device and still batch-planned. Gate: lab with `LAB_OWN_DEVICE=1` unchanged,
   and the game no longer slowed by the contention model.
3. Per-refresh generation, one slot ahead. Gate: frozen share, jump p99 and real fps against v1705 and D under the
   contention model.
4. Headset A/B against D. Then delete batch planning and the pinned pacer.

## Stage 0 result: lab contention model (LAB_GEN_MS, opt-in)

Each queued pass adds LAB_GEN_MS of GPU time ahead of the next real frame. The game is modelled with a fixed 22 ms of
work and LAB_GPU_TAIL 12 or 18 ms, 1 run each:

| | real fps unset / 3.5 ms | gpu_lag unset / 3.5 ms |
|---|---|---|
| 90 Hz, tail 12 | 43.2 / 37.8 | 2.3 / 3.7 |
| 120 Hz, tail 12 | 38.7 / 35.8 | 5.4 / 4.1 |
| 120 Hz, tail 18 | 39.0 / 35.4 | 4.1 / 4.9 |

- A pass cost removes 7-12 % of real fps.
- The model does not reproduce the headset collapse: GPU lag stays under 5 ms against the headset's 49 ms, and fps
  does not swing. The lab's one-frame-in-flight gate bounds it.
- The batched-generation hypothesis is therefore not confirmed. The headset swings (11-51 fps) may have another cause:
  the GPU queue depth, the room, or the own-device copies.
- The design's stage order stands, but stage 0 now needs the real figure from the headset: a GPU timestamp span around
  the generated passes and the game's own GPU frame time in the status file.

## v1706 headset result (2026-12-09 13:12): the cause, measured

Slot-trace R rows from 50 s of slot-mode gameplay, medians per 10 s window:

| window | real-frame interval | passes per real frame | generated GPU per real frame | game GPU |
|---|---|---|---|---|
| 10-20 s | 58 ms | 8 | 46 ms | 15 ms |
| 20-30 s | 66 ms | 9 | 61 ms | 15 ms |
| 30-40 s | 66 ms | 9 | 64 ms | 16 ms |

The generated time is an upper bound (it holds the mod's other tail work too). Status: `gen_per_pass_ms` 6.8 and
`gen_ms` p50 53 ms. The bench gives about 2 ms per eye alone (`SPACEWARP-NATIVE-QUALITY-PLAN.md` 9.5).

- The GPU is one queue, so interval ~= game GPU + passes x pass cost, and passes ~= interval / T - 1.
  Solving: interval ~= (game - c) / (1 - c / T). With game 15, c 6.8 and T 8.33 that is about 45 ms, and
  overheads push it to the measured 60.
- When c approaches T the interval has no bound. That is the 11-51 fps swing and the 100-250 ms input delay.
- D does the same more slowly: the pin's cost includes the passes, so k climbs (k=6 at 120 Hz).
- **Filling every refresh is unaffordable on this GPU.** At 120 Hz one pass per refresh costs 6.8 / 8.33 = 82 % of
  the GPU. The per-refresh design above does not fix this; it only removes the burst.

## Revised design: generation spends only GPU time the game is not using

The rule, the same on every runtime:
- Generation may not lower the game's own frame rate by more than a small margin (5 %).
- Every slot that gets no real frame and no affordable generated frame repeats the last image. The runtime's own
  rotational reprojection covers head rotation for a repeat.

1. Measure live per real frame, which v1706 already does: the game's GPU time, the cost of one pass, and the game's
   own interval (CPU start to CPU start, excluding the mod's waits).
2. Budget per real frame: B = max(0, interval_game - game_gpu - margin). Passes allowed n = floor(B / pass_cost).
   With nothing measured yet (start, level change), n = 1.
3. Spread the n passes over the gap's slots, and repeat in the rest.
4. Pacing: the game is never held. D's pin is chosen from the game-alone cost, never from a cost that includes
   passes, so the k climb goes.
5. The pass cost itself is a separate lever (half-resolution output, skipping passes while the head is nearly
   still). It is measured, not assumed.

Gate:
- The lab's serial GPU model must first reproduce the headset collapse (game 15 ms, passes 6.8 ms, 120 Hz).
- With the budget, real fps must then stay at least 95 % of real fps with generation off, at 90 and 120 Hz. Frozen
  share and jump p99 are reported.
- Then a headset A/B against D.

## Budget result (lab, serial GPU model: game GPU 15 ms, pass 6.8 ms)

| 120 Hz unless noted | real fps | passes per real frame | frozen |
|---|---|---|---|
| no generation | 40.4 | - | (34 %: one-pass rule, no cost measured) |
| 6.8 ms, budget off (v1705 behaviour) | 9.8 | 11 | 7 % |
| 6.8 ms, budget | 32.4 | 1.0 | 71 % |
| 6.8 ms, budget, 90 Hz | 33.8 | 0.9 | 60 % |
| 3 ms, budget | 32.9 | 2.0 | 45 % |

- The budget removes the collapse.
- Only about 7-10 ms of GPU is idle per game frame, so it can afford less than one generated pass per real frame,
  and most refreshes become repeats.
- Real fps stays at 0.83 x because of the per-real-frame retarget pass, which costs a full pass and sits outside
  the budget.

**Conclusion.** On this GPU at these settings, the game plus one pass per gap fits only when
game_gpu + (k-1) x pass <= k x T:
- 90 Hz, k=2: 15 + 6.8 = 21.8 <= 22.2. Fits: 45 fps real plus 45 generated, the same 2:1 cadence the Virtual
  Desktop path uses.
- 120 Hz: no k fills every slot at 6.8 ms per pass.

The levers, in order:
1. The pass cost. 6.8 ms measured in game is an upper bound against about 4 ms in the bench for both eyes, so measure
   the breakdown and cut it.
2. Skip the retarget pass for a real frame that is on time.
3. Choose the cadence by the fill rule above. That is D with a correct cost model, instead of a k that climbs.

## v1707: the Virtual Desktop path's rule on SteamVR

Why Virtual Desktop is smooth (code study, Dec 6 sessions at 90 Hz k=2, Virtual Desktop log Dec 8):
- There the mod makes at most 1 generated pass per real frame, inline after the real Present.
- It runs no retarget pass except in variable mode, and makes no cross-device copies.
- The runtime's reprojection covers every other refresh.
- SteamVR slot mode made up to 11 passes plus a retarget pass per real frame.

v1707:
- At most 1 generated pass per real frame (`gen_max_per_real`), in the middle of the gap, on slot mode and on D.
- The retarget pass is opt-in (`build/slot-retarget`).
- The GPU budget is off by default.

Lab, serial GPU, game CPU 22 ms + GPU 15 ms:

| | real frames, no pass cost | pass 6.8 ms | pass 4 ms | v1705 rule, 6.8 ms |
|---|---|---|---|---|
| 120 Hz | 412 | 323 (78 %), frozen 45 % | 355 (86 %), frozen 41 % | about 100 |
| 90 Hz | 436 | 333 (76 %), frozen 26 % | 368 (84 %), frozen 18 % | |

"Frozen" counts repeats; SteamVR still reprojects head rotation on them.

## v1708: held frames (headset v1707: "a frame not aligned with my head about every second or two")

Data from the v1707 trace (324 s, mostly 90 Hz):
- Generated frames always showed in their own slot.
- Holds: 2.4 late reals a second, 83 % of them after a missed slot.
- Repeat runs of 2 or more: 1.35 a second.
- In about 4 slots a second a finished real waited for its own reserved slot (freezes[1]).
- Repeats carry their drawn pose. SteamVR corrects head rotation, but not the game's stick turn, its walk, or head translation.

The two fixes, as Fable 5.2 recommended:
1. `slot_early_real`: a slot that would repeat a second time shows a finished pending real.
2. `slot_hold_move`: late reals and repeats are moved by the game's turn and walk lines since drawn. The SlotLate lines are recorded without slot_replace, the move is clamped by slot_late_reach, and `slot_hold_move_from` is 1. A first repeat left unmoved made a jump into the second.

Lab: 90 Hz, v1707 game trace, serial GPU (15 + 8.4 ms), 4 runs each.

| | v1707 | v1708 (both, every repeat) | both, from the 2nd repeat |
|---|---|---|---|
| repeat error by position 1st / 2nd / 3rd+ (deg) | 0.78 / 1.00 / 1.86 | 0.41 / 0.34 / 0.27 | 0.89 / 0.30 / 0.31 |
| repeat mean (deg) | -1.00 | -0.15 | -0.89 |
| all frames az err p99 (deg) | 4.30 | 3.87 | 3.87 |
| jump p99 (deg) | 2.57 | 3.12 | 3.07 |
| real fps | 33.9 | 33.9 | 33.9 |

- The higher jump p99 comes from real-to-repeat and repeat-to-generated pairs. The repeats are now correct, so the real and generated frames' own spread (the game's turn latency, p99 about 3.6 deg) shows as a step that a lagging repeat used to hide.
- The layer move carries the hands with the world. The lab cannot see that, because its truth targets are world markers only.
