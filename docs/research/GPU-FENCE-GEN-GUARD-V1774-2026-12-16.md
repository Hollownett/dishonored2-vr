# v1774: stop generated frames when the GPU fence is already late

The latest D2 v1773 breakdown shows the problem with speculative generated frames on a
GPU-bound run (`docs/research/PERF-SESSION-D2-V1773-2026-12-16-LATEST.md`):

- FSR 4 Native at 100 %: real gameplay averaged 36.2 fps (27.66 ms).
- The one-frame-in-flight GPU fence gate averaged 8.58 ms per presented frame and the
  gameplay pre-XR window averaged 13.95 ms.
- Frame generation covered 92.21 % of slots; generated passes measured 5.70 ms each
  (`pacer.pin.cost_parts.gen_pass_gpu`) and the measured mod GPU tail 11.40 ms per real
  frame. Only 246 passes were skipped by the existing budget.

The existing presenter budget uses a rolling GPU-usage model. It saw low `gpu_busy_pct`
and admitted generation even while the main thread was actually blocked on the previous
frame's GPU fence. That lets generation compete with the real game on an already late
GPU, which can reduce the real frame rate and increase latency.

## Change

In `GameXr::present`, the frame-fence gate now feeds an EWMA (8-frame weight):

```
ema = (ema * 7 + fence_gate_ns) / 8
```

The gate is the wait for the previous frame's GPU completion inside `present()`, before
`timing.start_ns`. The measured wait already existed as `spacewarp_fence_us_*`; the new
state is separate presenter status.

- When `ema > 1.0 ms` the guard latches on.
- When `ema < 0.4 ms` it latches off.
- While on, `presenter_generate_` returns before admitting any generated pass and counts
  `gen_fence_skip`; `presenter_note_play_` still runs so the play-history bookkeeping is
  unchanged.
- The latch resets on presenter stop. It does not alter the no-generation delivery mode,
  the FSR 4 path, the frame-flush skip, the sampler cache or the visible game settings.

This is the practical "maximum performance" policy: a GPU that has to make the main
thread wait for a frame fence must finish the real frame first; generated fills resume
once the fence wait falls below the low threshold. The guard is a default policy, not a
knob, and fresh status fields let the next session prove whether it acted:

```
spacewarp_brief.one_thread.presenter.gen_fence_skip
spacewarp_brief.one_thread.presenter.gen_fence_ema_ms
```

The 1.0 / 0.4 ms thresholds mirror the existing GPU-bound definition (1 ms) and use
hysteresis to avoid turning generation on and off every frame. This is a compile-validated
prototype only: no headset session has run v1774 yet, so the actual real-fps and latency
benefit is unmeasured. DOTO v145970 carries the same shared change.
