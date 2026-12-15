# Free-run unpaced cap: sleep placement fix (v1769)

## Bug

`presenter_headroom_pace_()` (v1744) enforced "one real frame per refresh" by sleeping to
`pr_last_pub_ns_ + pacer_.base` **after** `presenter_publish_()` had set `pr_last_pub_ns_` to the current
time. Every published real frame therefore slept nearly a full refresh period, and the engine's work ran
after that sleep. The real frame interval became:

```text
one refresh (sleep) + engine work + mod work
```

The 2026-12-15 09:52–09:55 session (v1768) shows the signature: `submit_cpu_ns` p50 11.130 ms against a
11.111 ms period, engine gap p50 10.45 ms, real fps 42.9 with 92.4 % generated coverage. The cap was
added because unpaced G at 90 Hz once published every 8.5–9.9 ms, two packets competed for a refresh,
and the three-slot presenter ring overwrote due packets (1,141 in the 2026-12-14 session) while SteamVR
throttled for 0.63 s. That reason is valid; the placement made the cap add a full period to every frame.

## Fix

`src/game_xr.hpp`:

- New `presenter_unpaced_gate_()` sleeps only until `last_pub + cadence`, if that time is still in the
  future, using the same period selection as before (`pacer_.base`, then `pr_period_`, then the wait-gap
  p50).
- Called from `present()` immediately before `presenter_frame_state_()` selects the next packet's target,
  for `pr_frame` in unpaced free-run. The engine work counts toward the period; a light frame waits only
  the remainder of the refresh instead of a whole refresh.
- The post-publish sleep is removed from `presenter_headroom_pace_()` for the unpaced case. The other
  G pacing path is unchanged.

The same cap still limits publishing to one real frame per refresh, so the 2026-12-14 ring-overwrite risk
is handled by the gate instead of the post-publish sleep.

## Verification

The XR lab's new mode (`tests/spacewarp_variable_xr_check.cpp`):

```text
build\spacewarp_variable_xr_check.exe unpaced 90 8     (work 8-9 ms, 90 Hz, GPU model)
```

Result with the fix:

```text
unpaced G 90 Hz: real 89.0 fps, ring overwrites 0, pair_check 0, repeat 1.4%
presenter game_interval_ms [11.229, 11.266]
PASS
```

The pre-existing free-run lab (`free 90 18 24`, non-unpaced) still passes. The lab was compiled with the
workspace's pre-existing warnings allowed (`/W3`); the repository `/WX` build has unrelated existing
C4456 warnings.

Not run in the headset. The expected result is a higher real frame rate and higher CPU duty cycle in
unpaced G; the generated-frame coverage should fall. The flag and display latency need a headset session
to confirm.
