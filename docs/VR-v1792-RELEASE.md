# VR v1792: DOTO weapon wheel freeze fix and holster hints hidden by default

Dishonored 2 **v1792** · Death of the Outsider **v145977** · launcher **v1792**

## Changes

- **DOTO v145977 fixed and confirmed.** DOTO is now built from the current D2 v1790 source: it
  includes the weapon wheel/weapon-switching freeze fix (menu chains stay live; on-demand give-way
  on a real swapchain-limit refusal; `build/menu-sleep` A/B) and the current holster hint fixes
  (unified hip/pouch guard; empty-hand loaded-hip Settle). The reported DOTO freezes are confirmed
  fixed in testing.
- **Holster hint icons hidden by default.** Comfort → Hide holster hint icons
  (`build/no-holster-hint`) is on by default again in the release launcher. Existing homes are
  switched to hidden once on the next launcher start; a later uncheck sticks. Uncheck to show the
  icons.
- **D2 v1792 is unchanged from v1790** (same DLL).
- **Launcher v1792** installs both updated mods.

## Known issues

- Holster hint icons: when shown, the white approach icon can still appear in front of the view on
  some maps (seen on Addemire). They are hidden by default.
- Diagnostic logging can still cause hitches; keep it off for play.

## Verification

D2 targeted checks 14/14. DOTO v145977 build/FNV/render-pass checks pass; the DOTO freeze fix is
confirmed in testing. Launcher feature/migration tests and package checks pass.
