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

## Not yet measured

No headset session ran with v1770. The next session's `mip_bias.calls`, `lookups`, `cache_hits`
and `cache_misses` should show whether the thread-local path is being hit. The latest v1769
session had `draw_census` false and a zero-bias status sample at the end, so the hook still has a
cheap atomic filter check and a passthrough when the bias is zero. No CPU comparison is claimed
until a session with the counters is collected.
