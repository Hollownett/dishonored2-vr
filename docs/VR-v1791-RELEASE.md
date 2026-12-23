# VR v1791: DOTO weapon wheel freeze fix

> **Superseded by v1792 (release):** DOTO v145977 is confirmed fixed; the release launcher hides
> holster hint icons by default again and migrates existing homes once. D2 v1792 DLL is unchanged.
> See [`VR-v1792-RELEASE.md`](VR-v1792-RELEASE.md).

Dishonored 2 **v1791** · Death of the Outsider **v145977** · launcher **v1791**

## Changes

- **DOTO updated to v145977.** Ported from the current D2 v1790 source: includes the weapon
  wheel/weapon-switching freeze fix (menu chains stay live; on-demand give-way on a real
  swapchain-limit refusal; `build/menu-sleep` A/B) and the current holster hint fixes (unified
  hip/pouch guard; empty-hand loaded-hip Settle).
- **D2 v1791 is unchanged from v1790** (same DLL; unified hip/pouch guard + Settle).
- **Launcher v1791** installs both updated mods; holster hint icons are shown by default
  (Comfort → Hide holster hint icons hides them).

## Known issues

- Holster hint icons: when shown, they can still appear in front of the view on some maps (seen on
  Addemire). Keep Comfort → Hide holster hint icons on to hide them.
- **DOTO v145977 was not run in the DOTO game or a headset yet.** It is validated by the DOTO
  port/build/static checks and the shared D2 GameXr sims.
- Diagnostic logging can still cause hitches; keep it off for play.

## Verification

D2 targeted checks 14/14. DOTO v145977 build exit 0; DOTO and D2 FNV pins 19/19; DOTO
render-pass callbacks 0 mismatches; port: 1587 addresses translated, menu-chain and holster code
unpoisoned. Launcher feature tests and `--check-package` pass.
