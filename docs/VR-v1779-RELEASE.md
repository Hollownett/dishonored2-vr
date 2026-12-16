# VR v1779: smoother SteamVR Spacewarp on both games

Dishonored 2 **v1779** · Death of the Outsider **v145974** · launcher **v1779**

Changes since the public **v1739** release:

- **Spacewarp feels smoother on SteamVR** — fewer repeated frames in heavy scenes. The SteamVR default remains **E + Auto** on both games. On Virtual Desktop, the mod uses its own E delivery path for the mod's Spacewarp — this is not Virtual Desktop's Synchronous Spacewarp (SSW). Keep VD's SSW disabled.
- **New experimental Frame delivery choices** (F, G and G-cheap) are available in VR Settings. They are not recommended: G stuttered on both games in testing.
- **Launcher now enables sun-shadow time slicing by default** for both games (`r_shadowParallelPartialSliceUpdate 1` / `r_shadowParallelPartialDynaUpdate 1`). A legacy slicing-off `engine-cvars` is backed up as `engine-cvars.bak-before-shadow-defaults` and replaced; custom files with other cvars are untouched.
- **Launcher applies the Settings page when Launch is pressed** — unsaved Spacewarp or Performance-mode changes can no longer contradict what the page shows.
- **Reduced frame overhead** from a thread-local cache for the FSR/DLSS sampler LOD-bias hook, and the full status JSON is built over six frames instead of one frame once a second.
- **DOTO v145974 gets the same changes** as D2 v1779 (frame generation, sampler cache, status).

## Still open

- The final v1779 VDXR visual retest was still pending when these notes were written.
