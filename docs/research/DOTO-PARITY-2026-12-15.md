# DOTO parity with the D2 v1772 source

`tools/doto/build-doto.cmd` regenerates `build/doto-src` from `src/` through `tools/doto/port.py`, so
the DOTO DLL is built from the same shared XR/framegen source as D2. The v1772 source therefore gives
DOTO v145968:

- the v1769 unpaced-gate placement fix (shared `game_xr.hpp`);
- the v1770/v1772 thread-local sampler LOD-bias cache and its counters (shared `sampler_lod_bias.hpp`);
- the existing free-run G presenter, own-queue gap pass, overlay/UI return, per-eye targets, pass
  meters, ready-first pick and resize gen-frame drop, which the DOTO v145965 candidate already listed.

D2 v1771 differed from the user-tested v1770 only by the DOTO applicability trait below; the D2
compile-time path remained unchanged. D2 v1772 reworks the sampler cache for the hit-rate collapse
seen in the v1771 session (see `SAMPLER-CACHE-2026-12-15.md`).

## Frame-flush skip is D2-only

v1768's frame-flush skip targets the engine's frame-sync call at D2 `0x3591fc` inside the
Present-path function `0x3591b0`. The port's generic address matcher mapped that literal to DOTO
`0x36014d`, but static disassembly shows:

- DOTO's Present-path twin is function `0x360100` (D2 `0x3591b0`).
- At DOTO `0x36014d` the code is `mov rdx,[rcx]; call qword ptr [rdx+0x120]` — not
  `ID3D11DeviceContext::Flush` (`vtable+0x378`).
- DOTO's only `call [reg+0x378]` instructions are in unrelated functions (`0x2c0d67`, `0x37228f`,
  `0x372429`); none is in the Present-path twin.

The generated D2 original bytes also differ from the bytes at `0x36014d`; applying the D2 patch there
would either fail the byte check or, if the bytes were blindly updated, patch the wrong engine call.
`game_traits::frame_flush_skip_supported` is therefore `false` for DOTO and `true` for D2. DOTO's
`install()` records `not_applicable` instead of trying the D2 call site; the status exposes
`"supported":false`.

This is an engine-specific hook, not a shared framegen/performance feature. All shared improvements
are present in DOTO v145968. DOTO v145968 is compile-validated only; it has not been run in a
headset.

## Build tooling

`tools/doto/build-doto.cmd` now uses the 8.3 form of the repository path, so its unquoted compile
line also works from a worktree path containing spaces.
