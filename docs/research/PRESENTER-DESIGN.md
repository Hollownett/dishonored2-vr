# Presenter: free-running game, per-refresh retarget, generation only where needed (design, 2026-12-10)

Status: step b is built as delivery F (`delivery_variant 5`, experimental, off by default); everything else here is design only.
Baseline and fallback: the fixed cadence pacer (`src/frame_pacer.hpp`, k=1/2/3), which at 90 Hz k=2 is user-confirmed as
smooth as the Virtual Desktop path.

## 1. Goal and the lesson it starts from

- The game runs as fast as it can. It never waits for the runtime.
- Every refresh shows the newest finished real frame, retargeted to that refresh's display pose.
- A full generated frame is made only for a refresh that would otherwise show stale content, and only when the GPU can pay.
- The generator knows nothing about Dishonored 2; it is proven here first.

Why this and not reserved slots: delivery A decided in advance which refresh a real frame would take, and the game drew for
that refresh. With an uneven game (CPU interval p50 24.3 / p90 26.4 / p99 31 ms, hitches to 470 ms, `s19_outb.txt`) the guess
was often wrong, and a wrong guess was a wrong frame. The presenter makes no promise in advance about real frames. It decides
at each refresh, from what is actually finished. The only advance decision is a speculative generation pass, and when that
guess is wrong the cost is wasted GPU time, never a wrong image.

Why it can match the Virtual Desktop path: there the game runs free with off-grid display times and the runtime re-places
the newest frame every refresh; 41 fps looks smooth. SteamVR / Steam Link does not do that for us (no positional reproject of
stale frames, strict per-refresh deadline). The presenter is that missing piece, done by the mod.

## 2. Architecture

```
game thread                presenter thread (owns xrWaitFrame/BeginFrame/EndFrame, locate, swapchains)
-----------                ----------------------------------------------------------------------
render frame F             Wait(N) returns (refresh N opens)
post packet F  ---------->  locate views for D_N
(never blocks)              pick newest COMPLETE packet
                            fresh  -> late warp (<= 1 ms GPU, both eyes) -> End
                            stale  -> finished speculative generated frame for N, else late warp of the stale packet
                            nothing ready by the cutoff -> End with the staged previous image (never a skip)
                            decide: start a speculative full pass for N+1?
```

### 2.1 Frame packet (the only thing the game thread hands over)

Colour, depth and (optional) motion vectors per eye; view pose, fov and projection per eye; the head pose and time the frame
was drawn for; sim time (game clock ticks, 1/120 s); frame id; a GPU fence; optional rigid groups (mask + transform, used for
hands). The packet lives in the mod's own shared textures (`make_store` pattern, `src/xr_own_device.hpp`), a ring of 3, not in
runtime swapchains. A packet is complete only when the fence for both eyes has passed. The game thread posts and returns; if
the ring is full the oldest unshown packet is overwritten (counted).

### 2.2 Presenter cycle on a strict runtime

Times relative to the Wait return t0 of refresh N, period T:

1. t0: locate, pick the packet, issue the late warp on the own device (GPU thread priority 7, `xr_own_device.hpp:66`).
2. Warp cutoff t0 + 0.5 T: if the warp's fence has not passed, send the staged image instead (the last shown image, already
   in `gen_out_`; the runtime's rotation correction covers it). Counted as `warp_miss`.
3. End no earlier than previous End + 0.75 T and no later than t0 + 0.8 T. Measured at 90 Hz (`s20_outi.txt`): an End
   up to 9.5 ms after the release is safe (about 1 % followed by a skip), 9.5-11 ms 4 %, 11 ms or more 98 %.
4. After End: the speculation decision for N+1 (2.3).

One End per Wait, always, on this thread only. The game thread's `frame_call_`/`gt_frame_call_` paths are not used in
presenter mode.

### 2.3 When a full pass runs, and how it meets the deadline

A full pass (`src/spacewarp_v2.hpp`: splat, crack, holes, pull-push, resolve) costs 5.4 ms GPU at 2268x2432 per eye and has
measured 7-8.5 ms under load. It cannot start after Wait(N) and still make End(N). So it starts during cycle N-1:

- Prediction. Real-frame arrival is forecast from the packet fences (reuse `slot_schedule::Forecast` and its rings): the
  next packet's completion time as p50 and p90 of recent intervals.
- Start rule. After End(N-1): if the p90 arrival of the next packet is later than the warp cutoff of N, and the budget
  admits it (section 4), start a pass from the newest packet for D_N, with views predicted one period further ahead.
- Stages. The five stages are flushed one at a time. Between stages the presenter checks for a new complete packet.
- Cancel. A fresh packet completes before the cutoff of N: remaining stages are not issued, the result is discarded, the
  real frame is shown (`gen_discard`). Issued GPU work cannot be recalled, so the waste is at most the issued stages.
- Late. The pass is not done by the cutoff: late warp of the stale packet instead (`gen_miss`). Never wait past the cutoff.
- Order. Shown content time never goes backwards. A generated frame extrapolates by at most one forecast game interval,
  so the next real frame is never older than what was shown.
- Residual pose. The pass was made for a pose predicted T earlier than the warp would use. The layer names that pose and
  the runtime's rotation correction covers the difference. No second pass on top.

### 2.4 The degradation ladder

Per refresh, best first: fresh real, submitted as-is (the runtime reprojects orientation); generated; stale real, submitted
as-is (world correct, animation held); staged repeat. Each is a counter in the status file, next to the existing ones (`slots`,
`slot_src`, `sl_pc_` pair check, `steamvr_meter`).

## 3. Seams

| Part | Owns | Must not know |
|---|---|---|
| Generator (`spacewarp_v2.hpp`, new cheap warp pass, `spacewarp_math.hpp`) | `warp(packet, target views, out)`; `generate(prev, cur, target time, target views, out)` in stages; D3D11 device + SRVs in, one render target out | the game, the runtime, threads, pacing |
| Game adapter, D2 (`game_xr.hpp` capture side, `native_*`) | depth and motion capture, jitter, eye ordering (eye record at Setup entry, draw eye tag), hands and body as rigid groups with masks, glass, sim clock, the game's turn and walk lines, HUD and overlay quads | runtime calls |
| Runtime adapter | Wait/Begin/End, locate, swapchains, deadline and spacing rules, the per-runtime policy below | the game |

A seam is a header boundary (no game or OpenXR includes in the generator), not a plugin system. Today's
`SpacewarpV2Params` carries D2 terms (body, legs, torso, held glass); they become generic rigid groups and optional hints when
the generator is lifted out (step e), not before.

Runtime differences, explicit:

| | Virtual Desktop runtime | SteamVR / Steam Link | Generic OpenXR |
|---|---|---|---|
| Display times | off-grid accepted | on the refresh grid | assume grid |
| Stale frame | runtime re-places the newest each refresh | rotation only | assume rotation only |
| Late End | tolerated | a skipped refresh | measure at start |
| Frame calls | may overlap | serialized; End about 1 ms with one chain set, 4 ms on a chain switch | assume serialized |
| Presenter policy | pass-through: submit reals as they arrive, at most one generated frame per real (today's path, unchanged) | full presenter | full presenter, thresholds from a start-up measurement of Wait blocking, End cost and late-End behaviour |

## 4. GPU budget

One GPU serves the game and the presenter. Per second, with real fps f, refresh R, game GPU cost g, warp W = 1 ms, pass G:

`f*g + f*W + (R-f)*G <= 1000 ms`  gives  `f = (1000 - R*G) / (g + W - G)` (full fill, GPU-bound game)

Warp only (no generation): `f = (1000 - R*W) / g`.

| Refresh | g | warp only: real fps | full fill, G=5.4: real + generated | full fill, G=8 |
|---|---|---|---|---|
| 72 Hz | 10 | 72 (all real) | 72 + 0 | 72 + 0 |
| 72 Hz | 15 | 62 | 58 + 14 | 53 + 19 |
| 72 Hz | 20 | 46 | 39 + 33 | 33 + 39 |
| 90 Hz | 10 | 90 (99 % of the GPU) | 90 + 0, no headroom | 90 + 0, no headroom |
| 90 Hz | 15 | 61 | 48 + 42 | 35 + 55 |
| 90 Hz | 20 | 45 | 33 + 57 | 21 + 69 |
| 120 Hz | 10 | 88 | 63 + 57 | 13 + 107 (collapse) |
| 120 Hz | 15 | 59 | 33 + 87 | 5 (collapse) |
| 120 Hz | 20 | 44 | 23 + 97 | 3 (collapse) |

Reading it:

- These are GPU-bound ceilings at 100 % load; plan for 90 %. A CPU-bound game (D2 is often 22 ms CPU with 15 ms GPU) leaves
  spare GPU: 45 fps at g=15 uses 675 ms, and 45 warps + 45 passes at 90 Hz use 288 ms. That fits, and it is the proven k=2.
- Full fill pays for itself only where the generated share is small. Each pass taken costs `(G-W)/g` real frames.
- So generation is admitted by a budget, not by the cadence: a token bucket refilled from measured spare GPU time
  (`gm_game_us_`, `gm_pass_us_`, `gm_queue_us_`). No token: that refresh takes the warp rung. The game is never starved by
  design, because the presenter's load is bounded by `R*W + tokens*(G-W)`.
- A real-fps floor: tokens stop when real fps would fall below R/3 (the user-visible animation rate matters more than fill).
- 120 Hz with G near 8 ms: full fill is impossible at any game cost (consistent with v1706). Warp only, or partial fill.

Fall back to the fixed cadence pacer when any of these holds for 2 s (the pacer's own hold):

- forecast real fps is within 10 % of R/k and interval p90 - p50 is under 0.15 T: a fixed k is then perfectly regular and
  needs no speculation (this is today's 90 Hz k=2);
- `gen_miss` over 2 % or `gen_discard` over 20 % of started passes: prediction is not working in this scene;
- `warp_miss` over 1 %: the own device is not getting the GPU in time;
- any frame-call error run (order, AlreadySubmitted).

The fallback is the current k=1/2/3 pacer unchanged, and it stays the A/B baseline for every step below.

## 5. Risks from our history and how the design avoids each

| Risk | Where seen | Avoided by |
|---|---|---|
| Stereo pairing: eyes from two game frames | v1711 pair check | a packet is atomic and consumed only when both eyes' fences passed; warp and pass write both eyes into one double-wide image in one job; `sl_pc_` counters stay and gate every step |
| Chain switches costing End time | v1712: 4 ms vs 1 ms | every End names the one `gen_out_` chain (v1713 rule made total); HUD and overlay quads keep a fixed layer list and are re-acquired only when their content changes, off the End path |
| End spacing under 3/4 period | v1698-v1700 | one thread, one End per cycle at a fixed phase; End = max(ready, previous End + 0.75 T), and past the deadline the staged image goes at once |
| AlreadySubmitted | deliveries D/E with two threads | only the presenter makes frame calls; the game thread has no runtime handle in this mode; an error skips the cycle and counts toward fallback |
| 16-19 swapchain image limit | SteamVR sessions | packets live in mod-owned shared textures; the runtime sees one 3-image output chain plus the existing small quad chains; the game's per-eye chains are not created in presenter mode |
| Latency (pose age) | `rendered_disp - locate` p50 97 ms on SteamVR (`s19_outb.txt`) | head pose is located inside the cycle it is shown in, so head pose age is about T plus the runtime's pipeline whatever the game's fps; hands are re-placed as rigid groups from the newest controller pose; content age (sim time) is reported separately as `content_age` |
| Ghosting from the hold-move | v1708: late frames moved as a flat layer | no layer-pose tricks: the submitted layer pose is always the pose the image was made for; motion goes through the depth-aware warp with hands segmented by the rig mask; every refresh gets a freshly made image, so moved and unmoved copies never alternate |
| Bursts ahead of the game on its GPU queue | v1705: up to 11 passes queued | at most one pass in flight, on the own device, admitted by the token bucket |
| Lock-in at low fps | v1576, v1657 | no cadence state in presenter mode; the ladder is chosen per refresh |

Open risk, stated plainly: D3D11 gives no hard preemption. A 1 ms warp behind a long game draw batch may wait several ms.
Step 0 measures this before anything is built; if p99 wait exceeds 0.3 T the whole design falls back to staging one cycle
early (v1698 staged store), which costs one period of head-pose age.

## 6. Plan in D2, smallest first

### Decision 2026-12-10: step a is dropped

Step a (late warp on real frames) is dropped. The runtimes already reproject a held frame to the head pose; on the headset the
mod's late warp corrected only 0.1-0.3 deg and added visible artefacts. The late-warp code stays in the tree, off by default
and unused; the frame packet still carries the depth reference it would have needed. Step b's presenter therefore submits the
fresh real frame as-is and lets the runtime's rotation correction cover orientation.

Each step: knob-gated, default off, fixed k=2 on SteamVR at 90 Hz as the baseline. A lab gate comes before any headset run.

| Step | What | Lab gate | Headset check | We learn | Kill criterion |
|---|---|---|---|---|---|
| 0 | Measure only: cheap warp cost in the bench (`tests/spacewarp_v2_bench.cpp`, `swcost_bench.inc`); own-device queue wait under the game's load from existing rings | warp <= 1 ms both eyes at 2268x2432 | none (read status from a normal session) | whether W = 1 ms and in-cycle warp are real | warp over 2 ms, or queue wait p99 over 0.3 T: switch to staging one cycle early before step a |
| a | Late warp on real frames at k=2 only; generated frames as today | truth score no worse than baseline; pair check 0; End after open p99 under 0.8 T | head turns and strafes next to near geometry; hands | whether depth-aware warp is clean on D2 depth (hands, glass, HUD) | visible edge artefacts worse than baseline, or skips over baseline + 0.5 % |
| b | Presenter thread owns all frame calls; game hands packets; cadence still fixed k=2 (game sleeps to the pacer grid) | zero order errors and AlreadySubmitted in 10 min of replayed trace; skips equal to baseline | 10 min play, menus, load screens, session loss and recovery | whether decoupling is stable on real runtimes | any frame-call error run, or recovery regressions |
| c | Free-running game, warp every refresh, no generation (Virtual Desktop behaviour on SteamVR) | replayed traces: skips under 1 %, real fps within 5 % of the warp-only row in section 4 | uneven areas at 35-60 fps; compare with the Virtual Desktop path | whether free-run + warp alone is already "as smooth as VD"; real GPU contention | judder the user rates worse than k=2, or real fps below k=2's |
| d | Conditional full pass: forecast, speculative start, staged cancel, token bucket | `gen_miss` under 2 %, `gen_discard` under 20 %, real fps loss matches `(G-W)/g` per pass | same areas as c, A/B against c | whether generation adds anything over c, and where | no visible gain over c, or the game loses more fps than the model says |
| e | Lift generator + presenter core behind the section 3 seams; generic OpenXR policy from start-up measurement | generator tests build with no game or OpenXR headers | regression pass on both runtimes | reuse cost for a second game | (none: refactor only, skipped if d was killed) |

If c already satisfies the user, d becomes optional and the fixed cadence remains only as the fallback.

### Step 0 results (bench)

`tests/late_warp_bench.cpp` on the real adapter the benches pick (AMD Radeon RX 9070 XT, 16191 MB), D3D11, 2268 x 2432
per eye, 8x8 groups, one dispatch per eye, 200 timed runs after 20 warm-up runs. Variant A is rotation only; variant B is the
depth-aware backward warp with 2 fixed-point iterations and one bilinear colour sample. The pose delta is 0.35 deg and
2.8 / 1.2 / 1.8 cm. Warp rows are both eyes together. The full pass row is `tests/swcost_v1603.cpp`'s production scene, which
times one eye per run.

| Case | Eyes | median (ms) | p90 (ms) | p99 (ms) |
|---|---|---|---|---|
| A: rotation only | both | 0.143 | 0.144 | 0.169 |
| B: depth-aware, 2 fixed-point iterations | both | 0.212 | 0.212 | 0.251 |
| Full pass, production scene (`swcost_v1603`) | one | 1.957 | 1.974 | 2.072 |

Warp values are the worst p99 of three runs; median and p90 did not move across them (A 0.143 / 0.144 ms, B 0.212 / 0.212 ms).
The full pass was timed on one eye because that bench runs one eye; 2x for both eyes would be 3.91 / 3.95 / 4.14 ms. It is lower
than the 5.4 ms production-scene figure in section 2.3, so treat it as a same-machine lower bound, not a replacement for that
number.

Verdict: PASS for the step 0 GPU-cost gate. The depth-aware late warp is 0.21 ms median and 0.25 ms p99 for both eyes, well
under the 1 ms pass line; variant A is 0.14 ms. The 2 ms kill line is not close.

The queue-wait part of step 0 (the warp waiting behind the game's D3D11 queue, p99 against 0.3 T) needs a headset session and
is not covered here.

## 7. What the lab must gain (`tests/spacewarp_variable_xr_check.cpp`)

The lab's past misses came from costs it did not model (a pass cost nothing; it ran the wrong path in v1704). It needs:

1. GPU contention model. Today: a serial queue (`LAB_GPU_TAIL`, `LAB_GEN_MS`, `LAB_END_GPU`). Add: the game's GPU work as
   chunks with a quantum (1-3 ms), a high-priority job that waits at most one quantum, per-stage pass costs, the cheap warp's
   cost, and the feedback that presenter work delays the game's own completion (so real fps falls as in section 4). The gate
   for step d is that the lab's real fps matches the formula within 5 %.
2. Steam Link deadline, on by default for presenter runs. `LAB_DEADLINE` / `LAB_SUBMIT_RULE` exist; calibrate to
   `s20_outi.txt` (skip probability by End time after the release: about 1 % to 0.85 T, 4 % to 1.0 T, 98 % beyond), keep the
   3/4-period spacing count, `LAB_END_SWITCH_MS`, the random End stalls (`LAB_STEAM_COST`), and add: a second End in one
   cycle returns the AlreadySubmitted error, and a cap on live swapchain images.
3. Real-frame arrival from replayed traces. Drive the fake game from recorded CPU intervals and GPU costs in
   `xr-frame-timing.csv` (via `tools/trace_to_script.py`, `tools/slot_trace.py`), including hitches, instead of a constant.
   The same trace must replay under the baseline pacer for the A/B.
4. A model of the Virtual Desktop runtime: off-grid display times, newest frame re-placed every refresh, so the pass-through
   policy is checked by the same harness.
5. Truth targets that move. Markers are world-fixed today, so held animation and hand errors are invisible. Add one
   moving marker and one hand-attached marker, and three metrics: content-time order (never backwards), `content_age`, and
   head-pose age at display.
6. Honesty guard: every run prints which path ended each refresh (the ladder rung counts) and fails if the presenter path
   was not the one exercised.

Automated checks do not establish headset comfort; every step's headset check stands.
