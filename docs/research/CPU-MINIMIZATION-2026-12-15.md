# CPU minimization research — after the v1768 session

Inputs: `xr-live-status.json`, `xr-frame-timing.csv`, `object-motion.json`, `presenter-trace.csv`
(2026-12-15 09:52–09:55, v1768, 11 541 XR frames / 9 230 gameplay frames), the earlier engine
measurements in `docs/` and a source read of the current free-run branch.

## 1. What the session actually says

- Gameplay engine CPU gap: **p50 10.45 ms, p90 14.70 ms, p99 19.34 ms**; **41.0 %** of frames exceed
  the 11.11 ms 90 Hz period. `performance_mode_advice` is `cpu_bound` in 10 of 10 windows.
- The mod's Present hook looks like 12.17 ms p50, but **11.13 ms of that is not CPU**. The timing CSV's
  `submit_cpu_ns` is p50 11.130 / p90 11.142 / p99 11.191 ms, almost exactly one refresh period. That
  is the `free_run_unpaced` branch of `presenter_headroom_pace_()`: after `presenter_publish_` it calls
  `sleep_until_(pr_last_pub_ns_ + pacer_.base)`. The engine then runs its 10.45 ms after the sleep.
  The observed 42.9 real fps / 89.6 Hz shown is consistent with that.
- Consequence: `mod_cpu_ms_mean` (12.48 ms) is not a CPU number in this configuration; it includes the
  sleep. The actual mod work inside the hook is about 1.0 ms p50 (the other XR stages). This must not be
  confused with the engine gap or used to decide where CPU is spent.
- The pacing sleep is a performance limitation, but it is **not part of CPU minimization**: removing it
  would raise the real frame rate and therefore the CPU duty cycle. It should be reviewed separately.

## 2. CPU already spent inside the engine's frame (mod-owned work)

These run on the recording/render threads during the engine frame, so their cost extends the engine gap
the main thread waits on. They are the real CPU targets.

| Item | Current measurement | Notes |
|---|---|---|
| Object-motion per-draw hook | `object-motion.json us_per_present` **383.2 µs** | 12.53 M layout draws, 9.77 M (78 %) end in `no_rows`. The v1040 early-out is already there; this is what remains of the whole per-draw prepare path, not just the no-row draws. |
| Weapon / held placement per-draw work | `weapon_us_per_present` **263.9 µs** | 13.7 k placed weapon draws, 4.68 M near draws in the session. |
| Sampler LOD-bias hook | **12.08 M changed `PSSetSamplers` calls** in 11.49 k Presents (**~1 051 per Present**) | Only counted as a swap while the bias is non-zero; the current gameplay frames have FSR upscaling (render fraction 850), so the hook is active. The active path does shared-lock + unordered-map lookups for every sampler and still calls the census filter when the census is off. No timing counter exists yet. Earlier estimate 0.1–0.3 ms; the current call count is higher than that estimate's 751/frame. |
| Other per-draw hook chain | not timed | Every draw goes through `ctx_probe::note`, `GpuCallbackDepth` (two atomic RMWs), `async_present_guard`, `visibility_stamp_before`, `note_draw_phase`, `trace_draw`, `RigMask::Scope`, `CrossEyeHistory::Scope`, `NativeNoteDraw`, `RenderPassMap::cache_probe_draw`, etc. Several are disabled-feature checks, but they are per draw (~1 090 draws/Present). Needs a timer before changing. |
| Status JSON | `status_write_us` mean **2 416 µs**, max 4 190 µs; `status_build` max **4 824 µs** | 270 writes in the session, roughly 1 Hz. v1740 sliced the build but it still runs on the Present thread. This is mostly a tail-latency/hitch cost, not the average frame CPU. |
| Diagnostics | on (`build/diagnostics`, `spacewarp-trace`) | Earlier release-config comparison: diagnostics ~0.2 ms p50 and 1–2 ms p95/p99. The current session also writes the presenter trace. |
| Main-thread XR spans | `eye_release` p50 **0.415 ms** / p90 0.718 ms; `transfer` p50 **0.677 ms** / p90 1.05 ms; `overlay_layers` 0.118 ms | Some of these may be waits rather than CPU. The first two are the largest non-sleep spans after the 11.13 ms submit stage and are worth splitting. |
| Frame-generation main-thread recording | not separately timed in this session | In the earlier v1739 profile generated-pass recording was ~0.6 ms; current G posts passes every real frame. |

## 3. Engine-owned CPU and what has already been ruled out

- The main thread runs game side and render side serially; job waits and the D3D11 deferred-list replay
  are part of its critical path. In this session the main thread was blocked in engine waits for
  44.8 s / 11 542 frames (**3.88 ms/frame**), and the AMD deferred-list replay (`ecl_replay`) was
  **2.72 ms p50 / 4.58 ms p90**.
- The whole second view measured only ~0.25 ms of engine frame time in the earlier like-for-like
  research (Ryzen 5 5600X); removing it through AER is not a large CPU lever and costs motion quality.
- Job-worker increases: the earlier profile showed the waits are dependency chains. The current build
  has `build/job-workers = 10`; the engine default is clamped below that. The earlier worker-count A/B
  was disputed and more workers did not show a clear win.
- Redundant-state elision, shadow-quality cvars, LOD cvars, scheduler cvars and the deferred-context
  mode have already been tested or bounded at well under 1 ms; see `docs/ENGINE-PERF-PLAN.md` and
  `docs/research/PERF-ULTRA-RESEARCH-2026-12-11.md`. They are not good next bets.
- Job-wake spinning: main-thread wake latency is ~0.16 ms/frame in total; not a priority.
- Core isolation is implemented but off; the 2026-11-20 measurement showed no gain.

The remaining engine CPU is the game's own serial work. Cutting it further requires engine-structural
changes (lower simulation rate, game/render overlap, or a different engine path), not another small
mod hook. Those are not justified by the current evidence.

## 4. Ranked next work

1. **Sampler LOD-bias hot path** — replace the per-call `shared_mutex` + `unordered_map` with a
   thread-local direct-mapped cache keyed by sampler and bias epoch; skip the census filter when the
   census is off; keep the exact clone semantics. Also add a hook-time counter so the saving is
   measured. Low risk, no image change.
2. **Object-motion and weapon per-draw paths** — add a timer split between the early-out path and the
   full path, then remove redundant work from the measured 383 µs + 264 µs paths. The current early-out
   is cheap-looking, so the 383 µs must be measured before cutting blindly.
3. **Per-draw hook chain** — gate or remove always-on observers (`GpuCallbackDepth` atomics,
   `trace_draw`, filter calls, disabled scopes) when their feature is off. Measure the chain first;
   this affects every draw on every recording thread.
4. **Move the full status build/write off the Present thread** (or build at 5 s and keep the heavy
   blocks opt-in). It should retain the same logs but remove the 2–5 ms periodic spikes.
5. **Split eye_release/transfer into CPU vs wait** with the existing span clocks, then optimize only
   the CPU portion.
6. **Separate review of the free-run-unpaced sleep** — not CPU; decide whether the real-frame cap is
   intended. The current 42.9 real fps is dominated by it, not by the 10.45 ms engine CPU.

No source changes are made by this note.
