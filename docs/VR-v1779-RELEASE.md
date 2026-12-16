# VR v1779: steady E + Auto on both games, clean defaults (release, 2026-12-16)

Dishonored 2 **v1779**, Death of the Outsider **v145974**, launcher **v1779**.
Everything below is new since **v1739**, the previous public release.

## Keep the defaults: E + Auto, on both games

- **Dishonored 2 and Death of the Outsider both default to Frame delivery E with SteamVR cadence Auto.** E starts at one real frame per two refreshes (45 real + 45 generated at 90 Hz) and keeps the generated frame in every gap.
- **Auto now stays at cadence 2 for single-pass E.** In the previous build D2 could step to cadence 3, where E produced only one generated frame for two gaps; roughly half of those gaps became repeats. Capping Auto at 2 removed most of that stutter.
- **Switching from G back to E no longer inherits G's cadence.** E resets its Auto state on a delivery change and starts cleanly at k=2.
- **G and G-cheap are available in the VR Settings Frame delivery row for experiments, but are not recommended.** The free-running presenter (G) was default briefly during development; headset tests on both games showed it stutters: it runs at about 68 real fps but repeats about 23 % of refreshes, so it delivers fewer new images than E. G-cheap is also experimental. The startup default is E on every runtime.

### Measured in the 16 Dec SteamVR tests

| Active gameplay | D2 v1776 E * | DOTO v145971 E | D2 G | DOTO G |
|---|---:|---:|---:|---:|
| Real fps | 44.6 | 46.1 | 68.6 | 68.1 |
| Real interval p95 / p99 | 29.3 / 37.4 ms | **25.0 / 32.3 ms** | 20.3 / 27.3 ms | 19.2 / 24.0 ms |
| Real : generated : repeat | 51.4 : 46.9 : **1.7 %** | 52.0 : 47.6 : **0.4 %** | 76.1 : 0.9 : **23.0 %** | 76.7 : 0.6 : **22.7 %** |
| New images per second | 85.4 | **88.3** | ~69.5 | 68.5 |
| Auto / pin state | `k=2`, 0 Auto changes | `k=2`, 0 Auto changes | presenter owns pacing | presenter owns pacing |

\* D2 v1776 has the same frame-delivery code as v1779. DOTO v145971 was tested with this E path; v145974/v145972 only change which preset is the default. These are two separate game sessions, not a controlled same-scene comparison. Settings: 2268×2432, FSR 4 Native 100 %, native stereo, 90 Hz target.

Before the cadence cap, the D2 v1775 E session ran at 35.3 real fps with **23.4 % repeats** and 67.2 new images/s. v1776 E stayed at k=2 and delivered 44.6 fps, **1.7 % repeats** and 85.4 new images/s. The engine-side frame cost did not fall; E improved because it stopped parking at k=3 with only one generated pass.

## Ghosting fix: the frame-sync Flush skip is off by default

- During testing a D2-only experiment skipped the engine's frame-sync `ID3D11DeviceContext::Flush` (v1768). In the **VDXR** test with it on, moving objects could appear in the wrong place for one frame and be corrected by the next real frame.
- With the skip disabled the user reported the **ghosting reduced a lot**, and performance at least as good. **v1779 makes the skip opt-in only.** Without `build\frame-flush-skip` the game's Flush call site is not patched at all, matching the v1739 engine path.
- The earlier public v1739 release never contained this patch. `build\no-frame-flush-skip` still turns it off explicitly if both files exist. Do not enable it for normal play.

## Sun-shadow time slicing on by default

- The launcher now ensures the engine's sun-shadow cascade time slicing is on for both games: `r_shadowParallelPartialSliceUpdate 1` and `r_shadowParallelPartialDynaUpdate 1`.
- If a user still has an old `engine-cvars` that only switches these two cvars off, the launcher backs it up as `engine-cvars.bak-before-shadow-defaults` and replaces it with the default-on file. A custom `engine-cvars` with other cvars is left untouched, and the migration runs only once so later edits are kept.
- Restoring the engine default is a safety/default change, not a claimed CPU speed-up: the latest tests showed game-side engine cost remained the limiting factor. D2 remains heavier than DOTO there (E engine gap 10.90 ms mean / 19.35 ms p95 vs 10.02 / 14.19 ms in the tested sessions).

## Also in this release

- **Presenter paths drop pending generated frames after a resolution or upscale change.** Experimental F/G presenter frames made for an old view size or upscaler setting are no longer shown misaligned after a change to render resolution, FSR/DLSS quality or render scale; fresh gaps regenerate at the new size.
- **Generated-frame selection prefers a ready frame over a newer not-ready one** in the presenter paths, reducing repeats at the end of a slot.
- **Lower sampler overhead:** the sampler LOD-bias hook now uses a thread-local cache (v1770/v1772), reducing per-draw CPU work for FSR/DLSS play.
- **Status writes are split over six frames** instead of building the full live-status JSON on one frame (v1773), reducing the periodic 1 Hz tail.
- **The launcher applies the Settings page when Launch is pressed.** An unsaved Spacewarp or Performance-mode change can no longer start the game with the opposite of what the page shows.
- **DOTO parity:** Death of the Outsider v145974 uses the same shared frame-generation, sampler-cache and status improvements, with E + Auto as its default. The D2 frame-flush hook is explicitly not installed in DOTO.

## Recommended settings

- **Keep Frame delivery E and SteamVR cadence Auto.** On both games the default is already E + Auto.
- **At 90 Hz, E needs a real frame about every 22 ms (45 fps).** If a level cannot hold that, lower FSR/DLSS quality, render scale or game graphics settings. Auto no longer steps to cadence 3 for single-pass E; do not force cadence 3 expecting two generated gaps from E.
- **Use FSR 4 Native 100 % if your GPU holds 45 fps; otherwise FSR 4 Quality or a lower game setting is the safer choice.** The measured D2/DOTO E tests above used FSR 4 Native 100 %.
- **Keep diagnostic logging off for play.** All launcher logging switches — `diagnostics`, `frame-timing`, `spacewarp-trace`, `native-temporal-census`, `diagnostic-capture` — default off. They add frame time and can cause hitches; enable them only for bug reports. (The measured numbers above were captured with logging on; with logging off the user reported FPS was even better again. Logging-off runs have no timing CSV by design.)
- **Use the v1779 launcher**; an older launcher window must be closed before starting it. It bundles D2 v1779 and DOTO v145974 and installs them into the separate mod homes.

## Known limits and testing status

- **G and G-cheap are experimental.** G runs faster in real-frame rate but stutters with ~23 % repeats on both games in the tested scenes; keep E. The free-running path's further tuning is not part of the recommended configuration.
- **E does not remove the game-side engine cost.** D2's own frame gap is heavier than DOTO's; at 90 Hz the E cadence is a 45 real fps target, not 60 or the game's uncapped rate. E improves how the gaps are filled, not how fast the game renders a frame.
- **VDXR:** the moving-object ghosting was observed on D2 v1778 VDXR with the frame-flush skip on. The skip is off in v1779, but the final v1779 VDXR visual retest was still pending when these notes were written. The timing comparison above is SteamVR.
- **Headset coverage:** D2 v1776 E/G and DOTO v145971 E/G were headset-tested. D2 v1777 keeps that E path with changed help text only; D2 v1778 was the VDXR ghosting test; D2 v1779 had a logging-off SteamVR run where the user reported better FPS, without a timing capture. DOTO v145974 is rebuilt from the same tested E source; it was not separately headset-tested.
- **These are not controlled A/B benchmarks.** One SteamVR session per game, with different scenes and levels. The D2 and DOTO comparisons show the same direction and the same G repeat problem, but the absolute numbers will vary with scene and settings.

## Verification

- D2 v1779 and DOTO v145974 compiled; `e_auto_default_routing_check`, `frame_flush_skip_default_check`, `frame_flush_skip_check` and `launcher_shadow_defaults_check` pass.
- Launcher C# shadow-default tests: 12/12 pass.
- Pre-existing non-green checks remain outside this work: `hand_body_probe_check`, the `vr_settings_check` calibration assertion and `launcher_features_source_check`'s `hold-y-pause` assertion.
- Full test reports and raw captures are in the 2026-12-16 report folders; source commits are in the release build manifest.
