# VR v1779: steadier E + Auto on both games

Dishonored 2 **v1779** · Death of the Outsider **v145974** · launcher **v1779**

Changes since the public **v1739** release:

- **E + Auto stays at cadence 2 on both games.** Auto no longer steps single-pass E to cadence 3, where only one of the two gaps was generated and many frames repeated. This is the main frame-generation improvement.
- **New experimental Frame delivery choices** (F, G and G-cheap) are selectable in VR Settings. They are not recommended: G ran at ~68 real fps on both games but repeated **~23 %** of refreshes in testing, so it delivered fewer new images than E. The default remains **E + Auto** everywhere.
- **Auto state is reset when switching from G to E**, so E starts cleanly at k=2 instead of inheriting G’s cadence.
- **Launcher now enables sun-shadow time slicing by default** for both games (`r_shadowParallelPartialSliceUpdate 1` / `r_shadowParallelPartialDynaUpdate 1`). A legacy slicing-off `engine-cvars` is backed up as `engine-cvars.bak-before-shadow-defaults` and replaced; custom files with other cvars are untouched.
- **Launcher applies the Settings page when Launch is pressed** — unsaved Spacewarp or Performance-mode changes can no longer contradict what the page shows.
- **Reduced frame overhead:** a thread-local cache for the FSR/DLSS sampler LOD-bias hook, and the full status JSON is now built over six frames instead of one frame once a second.
- **DOTO gets the same changes** as D2 in v145974 (frame generation, sampler cache, status), with the same E + Auto default.

### Measured on v1779’s frame-generation code

| SteamVR, FSR 4 Native 100 %, 2268×2432 | D2 | DOTO |
|---|---:|---:|
| Real fps | 44.6 | 46.1 |
| Real interval p95 / p99 | 29.3 / 37.4 ms | 25.0 / 32.3 ms |
| Repeat share | 1.7 % | 0.4 % |
| New images per second | 85.4 | 88.3 |

Same E frame-generation code as the tested builds. One SteamVR session per game; not a controlled same-scene comparison.

## Keep these settings

- **Frame delivery E, SteamVR cadence Auto** — the defaults on both games.
- At 90 Hz E targets **45 real fps** (22 ms per real frame). If a level cannot hold it, lower FSR/DLSS quality, render scale or game graphics settings. Auto no longer moves single-pass E to cadence 3.
- **Leave diagnostic logging off for play.** It adds frame time and can cause hitches; turn it on only for bug reports.
- Close any old launcher window before starting the v1779 launcher.

## Still open

- The final v1779 VDXR visual retest was still pending when these notes were written; the timings above are SteamVR.
