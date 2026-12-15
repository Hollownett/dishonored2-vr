# Sampler LOD-bias cache (v1770)

## What changed

`src/sampler_lod_bias.hpp` now shortcuts the active PSSetSamplers path with a 64-entry
thread-local direct-mapped cache. A cache hit returns the sampler resolved for the current bias
without taking the shared mutex or touching the unordered_map. The cache key is the sampler
pointer plus the bias value and a bias epoch; `set_bias()` advances the epoch, so clones from an
earlier bias are never reused. The existing map, clone creation, retirement and bias-change
semantics are unchanged.

New counters are in the session status under `mip_bias`:

- `calls`: PSSetSamplers hook entries
- `lookups`: per-sampler resolution calls on the biased path
- `cache_hits` / `cache_misses`: direct-mapped cache outcomes

`tests/sampler_lod_bias_check.cpp` now checks that a repeated resolve is served by the cache and
that a bias change misses the cache and creates a new clone while keeping the old one alive.

## Verification

```text
cl ... tests\sampler_lod_bias_check.cpp build\md\buffer.obj ... /link d3d11.lib
build\sampler_lod_bias_check.exe
PASS: mip-filtered samplers biased (aniso, trilinear +own bias), point/mip-less/comparison untouched, bias change keeps old clones
```

The test was compiled with the worktree's /MD MinHook objects and `/W4 /WX`; the mod DLL v1770
compiled with `tools\build-dll-fast.cmd`.

## v1770 headset session (2026-12-15)

The user played D2 v1770 and reported it "feels good and smooth". The session status
(`%LOCALAPPDATA%\DishonoredVR\artifacts\xr-live-status.json`) shows the thread-local path is
being used:

```text
mip_bias.calls        27,472,625
mip_bias.lookups      97,778,691
mip_bias.cache_hits   94,031,700   (96.17 % of lookups)
mip_bias.cache_misses  3,746,991
```

The final five-minute SteamVR summary (`vrlink_pa_2026-12-15-11-52-36.json`, 24,345 frames)
reported 5.71 % bad outcomes / 2.54 % AppSlow, versus 8.66 % / 5.67 % in the v1769 session
(41,492 frames). The earlier 11:47:56 window was much worse (30.26 % bad / 20.92 % AppSlow,
7,549 frames); it appears to be the launch/loading window and is not evidence for or against the
cache. This was not a controlled A/B: the session had 2,268x2,432 output vs 2,041x2,189 in
v1769, and the status also reports `draw_census` false and a zero-bias sample at the end.

The session's engine gap p50 was 9.70 ms and submit p50 0.974 ms, but pre-XR wait rose to
6.42 ms p50; presenter real fps was 53.6 (v1769 56.8), with 121 ring overwrites (v1769 464)
and 3,949 ms throttled (v1769 144 ms). So the latest SteamVR window and the user's feel
improved, but this session does not isolate a CPU saving from the cache, and the pre-XR wait
and throttling remain open performance items.
