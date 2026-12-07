# Shared sun shadows (a shared-cascade idea from other VR ports) - finding: already shipped

Date 2026-12-04. Research only (docs, src and exe strings read; game not touched). "Inferred" marks inference.

## Verdict
Our mod already renders the sun cascades once per stereo frame. Shadow share (v1005-v1012) is ON by default and covers the cascade
slices. There is nothing left to port for performance. The one open item is cascade fit quality (fit to eye 0, not a centred view).

## Q1. Once per eye or once per frame today?
Once per frame in paired stereo, with a per-frame fallback.
- Default on: `src/dxgi_probe.cpp:20982` `shadow_share_requested=true`; `:20986` `shadow_share.configure(!exists(build/no-shadow-share), ...)`.
  Hooks installed every session (comment `:20978`).
- Mechanism (`src/shadow_share.hpp:1-40`, `src/shadow_share_model.hpp:1-60`): the second view's five writers are suppressed:
  SHADOWS_PREPARE(11), COLLECT_DYNAMIC_CASTERS(12), GATHER_CASTERS(13), SHADOWS_WORLD(20), SHADOWS_DYNAMIC(21)
  (`shadow_share_model.hpp:57-61`). Its readers (FORWARD_WORLD/DYNAMIC, FOG, SCREENSHADOWS, RENDER_WATER) get the first view's
  `shadowMapsInfos`; TLFLIGHTCULL gets the first view's per-light links and counts (v1009/v1011).
- Cascades are inside this: PREPARE slice 0 (0x332900) fits the cascades and WORLD slices below the count at RVA 0x397a2f8 take the
  directional path 0x32ee50 (`docs/ENGINE-PERF-PLAN.md:1043-1065`, `:1180-1196`). One `_parallelSplitShadowMap` and one atlas per
  render system, shared by both views (`:1120-1127`).
- Measured (headset v1004, `ENGINE-PERF-PLAN.md:1398`): right-eye SHADOWS_WORLD/DYNAMIC 0.00 ms, eye1 GPU 2.60 vs eye0 5.29 ms, ~88 fps,
  frames_shared 5644, fallbacks 0. Before sharing (v999, `:1025`): WORLD 1.61/1.75 + DYNAMIC 0.87/0.86 ms per eye, ~2.5 ms/frame saved.
  `docs/PERF-PLAN-90HZ-2026-11-19.md:26` (E9): 36 second-view shadow jobs skipped per frame, no fallbacks.
- Status counter: `shadow_share {frames_shared, second_view_skipped_jobs, fallbacks, reason, mode}` (`ENGINE-PERF-PLAN.md:1301`).
- Not shared (correct): one-view frames (performance mode, `dxgi_probe.cpp:2392-2400`; v1160 forces slicing cvars to 0 there, `:8450-8482`),
  Timepiece lens passes (own PREPARE with isolate mode, `shadow_share_model.hpp:140-155,258-263`; slicing forced 0 for lens, `:9553-9585`;
  tighten off for lens, `:9597-9615`).

## Q2. Existing knobs / cvars
Mod knobs (files in `build/`): `no-shadow-share` (off), `shadow-share-atlas-only` (v1005 behaviour), `shadow-share-probe`,
`alt-shadow-share`, `lens-shared-shadows`, `lens-shadow-slicing`, `lens-coarse-tighten`, `engine-cvars` (name value lines applied on
the first gameplay frame; default file-less = the two slicing cvars = 1, `dxgi_probe.cpp:8436-8490`).
Engine cvar strings found in Dishonored2.exe `.rdata` (read-only scan): `r_shadowParallelPartialSliceUpdate`,
`r_shadowParallelPartialDynaUpdate`, `r_tightenParallelShadows`, `r_shadowCascadeFars`, `r_shadowParallelSliceCnt`,
`r_shadowParallelSliceSize`, `r_shadowParallelResolutionDividerLevel`, `r_shadowQualityPreset`, `r_shadowCullDistance`,
`r_skipShadows`, `r_skipShadowModelSort`, `r_shadows32Bits`, `r_shadowAtlasSlice{Cnt,Width,Height}`, `r_shadowCacheSlice{Cnt,Width,Height}`,
`r_shadowSpotAndOmniPartialUpdateDyna{SqrDistanceThreshold,Threshold}`, `r_shadowSpotAndOmniLowResolutionDividerEnabled`,
`r_{min,max}ShadowMapResolution`, `r_maxShadowMapExtraResolution`, `r_areaLights_Shadow{Min,Max}`, `r_sortShadowsCCW`.
None is a "reuse for second view" switch (inferred from names; the engine is mono-view); sharing is the mod's hook, not a cvar.
Cvars `r_shadowCullDistance`, `r_shadowParallelSliceCnt 2`, `r_skipShadowModelSort` were A/B'd live: no frame-time effect
(`PERF-NIGHT-2026-11-19.md:150-157`, `VR-PERF-LAPTOP.md:221-235`).

## Q3. What another VR port does (for the comparison)
A reference port with a D3D12 placed/aliased atlas, so skipping the second eye's draws lost contents. Fix: the
canonical camera (VRCAM) produces the cascade layers, they are copied to a committed depth array before the alias release, and MAIN's
clear is replaced by copies and its cascade nodes skipped; fit-record and sampling matrices synchronised
(matrix count 2-4 layouts, whole zero tail; an atlas-reuse candidate was withdrawn). Gain 72.2 -> 74.3
fps (+2.89 %, High). Their cascades are fitted to one canonical camera for both eyes. Our D3D11 atlas is not aliased, so no copy
is needed: skipping writers leaves the contents in place (`ENGINE-PERF-PLAN.md:1204-1240`).

## Residual risks in our implementation (inferred unless cited)
- Fit is eye 0's (PREPARE per-view fields `view+0x73b0..0x740c`, matrices `+0x7390/+0x7450`, `ENGINE-PERF-PLAN.md:1189-1196`): the right
  eye's frustum edge may fall outside a cascade; only far/near edges differ for 6.5 cm. Static analysis says "nearly identical in the middle".
  Caster set is eye 0's: 2.3 % of faces differ (`:1195`, `:1237`). Neither is measured per cascade in the headset.
- Slicing (`PartialSliceUpdate 1`) is per frame, unaffected by sharing; second eye just samples resident slices (`:1267`).
- Lens/spyglass: lens borrows the last (second-eye) view and runs its own PREPARE, with slicing and tightening forced off for the pass.

## Recommendation: not worth doing as performance work; it is done
Optional quality follow-up only, if the user reports right-edge shadow popping: fit the cascades to a centred or union frustum by
overriding PREPARE's view fields for eye 0 (cost: eye 0 fit gets slightly looser; cheap). Do this only after a headset/sim image
check with `shadow_share` status (`frames_shared` high, `fallbacks` ~0) vs `build/no-shadow-share` (cheapest A/B: that one file; the
per-eye `gpu_passes` SHADOWS_WORLD/DYNAMIC rows in eye1 should go 0.8-1.8 ms -> 0.00).
