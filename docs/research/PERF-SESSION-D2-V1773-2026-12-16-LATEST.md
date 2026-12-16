# Latest D2 v1773 session performance breakdown — 2026-12-16

## Session and configuration

Latest completed Dishonored 2 run, ending 11:28:57. The XR timing file covers **162.2 s**
and 6,409 XR frames: **4,010 gameplay frames** (110.88 s) and 2,399 non-gameplay frames.
The final live-status snapshot was taken in the pause/menu (`gameplay:false`,
`logic_mask:12`).

- D2 v1773; AMD Radeon RX 9070 XT, 16 GB.
- Per-eye render and display size **2268 × 2432**.
- **FSR 4 Native** (`temporal_aa` 5), render fraction **1.000** for all 6,409 rows.
- FSR 4 dispatched 7,866 times (3,933 per eye), no failure/fallback.
- `resolution:1`, `edge_aa:true`, 90 Hz nominal (11.111 ms period).
- Frame-flush skip active (6,360 / 6,360 engine Flush calls skipped).
- Sampler LOD cache: 30,457,558 hits / 30,457,702 lookups, **144 misses**, no failures.
- Visibility stamp active: 18.25 % of each eye viewport stamped, 0.91 % fallback,
  no failures.
- Foveated FSR 4 half-angle 30°, but **dispatches [0, 0]** in this run.
- `perf_governor.active:false`; no dynamic resolution step.

An earlier (10:58–11:05) D2 run and the other runs are separate sessions; this report is
only the latest active run (ending 11:28:57).

## Verdict

**The primary bottleneck was GPU throughput and GPU back-pressure, not CPU threads and
not the mod's own CPU work.**

`performance_mode_advice` was `gpu_bound` with **over_share 1.0** and
**gpu_share 0.9911** in the final window (4/4 GPU windows). Its own rolling log recorded
“gpu_bound (over budget 85 % of frames, 81 % of those GPU-bound)” earlier in the run.
The frame-fence wait is visible directly in the Present hook, and the CPU threads are
only partly busy.

There is a **secondary CPU/engine ceiling**: even if the GPU wait vanished, the remaining
measured work totals about **13.8 ms/frame (~72 fps)** at the same mod cost. The current
36 fps is not caused by that ceiling; reaching 90 Hz would require reducing that too.

## 1. Gameplay frame budget (full 4,010 gameplay frames)

| Stage | Mean | p50 | p95 | p99 |
|---|---:|---:|---:|---:|
| Real frame interval (present-to-present) | **27.66 ms** | 28.08 | 31.68 | 35.27 |
| Engine outside Present hook (`engine_cpu_gap`) | **10.46 ms** | 9.56 | 18.46 | 28.12 |
| Present hook, full (`present_total_cpu`) | **17.34 ms** | 18.80 | 22.60 | 29.85 |
| — pre-XR window (`pre_xr`, contains the GPU fence gate) | **13.95 ms** | 15.98 | 19.15 | 20.33 |
| — XR wait / locate / transfer / submit (means) | 0.17 / 0.20 / 0.96 / 1.11 ms | | | |
| — post-XR handling (mean) | 0.64 ms | | | |

`engine_cpu_gap` + Present hook = **27.80 ms**, matching the measured 27.66 ms interval.

The gameplay mean real rate was therefore **36.2 fps** (1 / 27.66 ms). The final
presenter snapshot reported `real_fps 45.66` and `refresh_fps 72.07`; that is a window
snapshot at the paused/end state, not the gameplay average.

Missed budgets:

- **99.8 %** of gameplay intervals exceeded 11.111 ms (90 Hz); **94.0 %** exceeded
  16.667 ms (one 60 Hz-length slot); **89.9 %** exceeded 22.222 ms.
- `perf.missed_fraction` in the final 900-frame window: **98.44 %**.
- The game's `display_time` advanced 3 periods on 1,960 transitions, 2 periods on
  1,560 and 1 period on only 327 of 4,009 transitions.

The first 10 s of gameplay were still warming up (mean interval 21.5 ms, pre-XR 2.4 ms).
From 10 s onward the fence wait appeared: 27.1–30.5 ms intervals and 14.4–16.8 ms mean
pre-XR. See `artifacts/sessions-20261216/D2-v1773-latest-1128/gameplay-buckets-10s.csv`.

## 2. GPU back-pressure: direct evidence

The one-frame-in-flight gate in `GameXr::present` waits for the previous frame's GPU
fence before the new frame can enter the XR-present path. Its status counter
`spacewarp_brief.one_thread.fence_us` reported:

- mean **8.583 ms**, max **22.450 ms** across the session.
- In gameplay, the containing pre-XR window was **13.95 ms mean / 15.98 ms median**.
  92.0 % of gameplay frames had pre-XR >1 ms; 81.4 % had pre-XR >10 ms.
- The rest of the full hook, after removing pre-XR, is only about **3.39 ms mean**
  (runtime submit/transfer, locate, post-XR cleanup and desktop Present).

The main threads are not saturated:

- `render_thread_busy` **32.19 %**, `game_thread_busy` **13.68 %**.
- `frame_split` (last 900): eye0 3.74 ms + eye1 4.74 ms = **8.48 ms** of game render
  work; hook p50 **19.85 ms**; interval p50 **28.50 ms**.
- The measured mod stages are small: `hwc_total` 26 µs, `weapon_sweep` 79 µs,
  `finger_ik` 170 µs and `status_build` 68 µs per frame on average.
- `status_write_us` mean **47 µs** (max 389 µs); `status_write_us.writes` 160.
- The four XR timing spans are sub-millisecond to ~1.1 ms on average; `eye_release`
  0.41 ms mean.

`perf.mod_cpu_ms_mean` is **18.92 ms** but this is not CPU time: it is the hook's wall
clock up to XR submit and includes the GPU fence wait (`pre_xr`). The same is true of
the pacer's `cost_parts.game_cpu 24.36 ms`; it equals the engine gap plus the pre-XR
window, not a CPU utilization number.

This is therefore **not a CPU-bound, cache-bound or diagnostics-bound run**. The large
fence wait is why the GPU-bound advisor reported what it did; the earlier `v1773` status
slicing port, the sampler-cache rework and frame-flush skip are not implicated.

## 3. What is loading the GPU

The mod's GPU-clock measurements (not a full external GPU profile) reported:

- `pacer.pin.cost_parts.game_gpu`: **3.81 ms** median.
- `pacer.pin.cost_parts.gen_gpu`: **11.402 ms** per real frame; the generated-pass
  portion was **5.701 ms** per pass.
- Presenter mode G generated frames heavily: `gen_coverage_pct` **92.21 %**,
  shown real **4,007**, generated **3,587**, repeats **303**.
- Generation churn was high: 7,072 generated passes posted, 3,485 dropped
  (2,207 because a real frame was ready, 1,275 because the slot ended), only 3,587 shown.
  `gen_budget_skip` was only 246, so the GPU budget did not admit much less work.

The generated/FSR GPU costs lead to the same conclusion as the fence wait: the mod is
adding a large GPU tail on top of the game, and the GPU cannot finish the previous frame
before the next Present. The exact split between game shading, FSR 4 and generated passes
cannot be finalized because **native GPU timing was off** (`native_gpu.enabled:false`,
`render_perf.enabled:false`), so `game_gpu`/`gen_gpu` are the only available meters and
their definitions overlap; they are not a clean additive profile.

Hardware memory pressure is also present:

- Gameplay VRAM usage: mean **10,531.7 MB**, p50 10,712 MB, p95 **11,575 MB**, max
  **11,676 MB**.
- Budget: median **11,330 MB**, minimum 11,320 MB.
- **570 / 4,010 gameplay frames (14.2 %)** were above the reported budget.
- The final 900-frame `frame_split` summary reports 19 over-budget frames; peak usage
  11,676 MB.

This is not proof of paging or texture eviction, but it is close enough to the budget to
be a plausible contributor to GPU time and stutters.

FSR 4 Native renders both eyes at full 2268 × 2432 and still pays the FSR 4 dispatch
cost. The foveated-FSR 4 path was configured at 30° but did not dispatch; the only
pixel-saving path active was the visibility stamp (18.25 % of the viewport). There was no
render-scale/quality reduction and no performance governor.

## 4. CPU / game-engine assessment

- The game's own eye-render phases are substantial: eye0 3.74 ms + eye1 4.74 ms =
  **8.48 ms** median in the last 900 frames.
- Engine time outside the hook is **10.46 ms mean** (p95 18.46 ms). This includes game
  CPU work and waits for the game's job/GPU dependencies.
- Taking the full gameplay interval minus the pre-XR window gives
  **27.66 − 13.95 = 13.71 ms**, or about **73 fps**, as a rough no-fence-wait ceiling at
  the current mod cost. That is a secondary issue, not the current 36 fps cause.
- The game-engine's own drawing is also part of the GPU load; this is not a CPU thread
  saturation or a mod-only problem.

## 5. Headset / Virtual Desktop view

SteamVR summary `vrlink_pa_2026-12-16-11-29-03.json` (15,407 frames):

- **22.95 % bad outcomes**, **16.59 % AppSlow**, **15.50 % DegateSkipped**,
  3.34 % Mispredicted, 1.10 % DisplayedLate, 1.80 % NotReceived.
- `AppSlow` is the dominant cause (15.08 % of all frames, 2,324 frames). Network/time
  causes are small: NetworkSlow 1.02 %, PingSpike 1.48 %, ClientRxLoss 1.63 %,
  HostRxLoss 0.74 %, StreamReset 0.04 %.
- The presenter's own throttle was low (111.7 ms total; headroom 80 %; headroom sleep
  0 ms). The app is missing its own deadlines because its real frames are late, not because
  Virtual Desktop is throttling or losing the link.

## 6. What can be done to improve it

Ranked by likelihood of helping this exact GPU-bound symptom:

1. **Reduce the render scale / FSR 4 mode first.** FSR 4 Native at 100 % is the most
   expensive setting in the log. Test **FSR 4 Quality (77 %)** or an 85 % / 70 % scale in
   the same spot. A short 85 %-scale episode in the earlier 10:58 D2 run measured
   48.6 fps versus 41.1 fps at 100 % (different time and scene, not a controlled A/B),
   so this is the cheapest first experiment. Scaled FSR 4 may also make the foveated-FSR
   path dispatch; watch `fovea.dispatches`.
2. **A/B generation off or a lower generation cadence.** The measured mod GPU tail is
   larger than the game's measured GPU portion, and frame generation covered 92.2 % of
   slots while the game managed only 36 fps of real frames. On a saturated GPU, extra
   generated passes can make the real-frame pump worse. Try disabling frame generation
   for one run (or lowering its budget) and compare real fps and the fence wait. If real
   fps rises materially, restrict generation further when the GPU fence wait is high.
3. **Try a lower overall resolution** (VR resolution multiplier below 1.0, or in-game
   resolution), which cuts both GPU fill and VRAM usage. Keep an eye on VRAM; the run
   spent 14.2 % of gameplay frames above the reported budget.
4. **Try the GPU-bound performance mode (alternate-eye rendering)** if the image quality
   is acceptable to you. It is the intended lever for GPU-bound stereo, but it changes
   reconstruction quality and must not be enabled automatically without your go-ahead.
5. **Enable native GPU timestamps for the next diagnostic run** (`build/native-gpu-timing`)
   and repeat the same spot with the chosen FSR scale. That will show whether the
   remaining time is game passes, FSR 4, or generation, instead of relying on the
   overlapping mod GPU meters.
6. **CPU-side is the next ceiling, not the current one.** Even with no GPU wait, the
   remaining ~13.7 ms would cap near 73 fps. To reach 90 Hz after fixing the GPU, reduce
   the game's eye/engine CPU (~8.48 ms eye + ~10.46 ms engine window) or accept a lower
   headset refresh target. Do not spend effort on the sampler cache, status writer or
   frame-flush skip for this run: they are not the bottleneck.
7. **Quad Views is not a practical current fix**: today's Virtual Desktop/OpenXR extension
   list does not advertise `XR_VARJO_quad_views`; foveated FSR 4 is the foveal lever
   already in the codebase.

## 7. Evidence limits

- Latest session was short (162 s active, 110.9 s gameplay) and is one scene, not a
  controlled preset comparison. The earlier D2 runs are separate sessions.
- Native GPU timers and render-perf capture were off; the only GPU-time numbers are the
  mod's GPU clock meters and the fence wait. The exact per-pass cost (game pass vs FSR 4
  vs generated pass) still needs an instrumented run.
- `perf.mod_cpu_ms_mean` and `pacer.pin.cost_parts.game_cpu` include GPU wait and must
  not be read as CPU utilization.
- `frame_split` and `perf` are last-900-frame windows; the full-session frame timing above
  was calculated from all 4,010 gameplay rows.

## Source files

- Installed live data: `%LOCALAPPDATA%\DishonoredVR\artifacts\xr-live-status.json`,
  `xr-frame-timing.csv`, `present-boundaries.csv`, `presenter-trace.csv`,
  `xr-recoveries.log`, `exit-record.txt`.
- SteamVR summary: [vrlink_pa_2026-12-16-11-29-03.json](</C:/Program Files (x86)/Steam/logs/vrlink_pa_2026-12-16-11-29-03.json>).
- Archived copy of this run: `artifacts/sessions-20261216/D2-v1773-latest-1128/`.
