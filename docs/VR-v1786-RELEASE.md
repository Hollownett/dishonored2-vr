# VR v1786: weapon wheel freeze fix and holster hint icons hidden by default

> **Superseded by v1787:** the gun hip holster hint is now inside-only, so the white approach
> icon can no longer appear when icons are enabled; see [`VR-v1787-RELEASE.md`](VR-v1787-RELEASE.md).
> Launcher v1787 keeps v1786's feature set (`Hide holster hint icons` still defaults on).

Dishonored 2 **v1786** · Death of the Outsider **v145976** · launcher **v1786**

## Changes

- **Weapon wheel freeze fixed.** The 3 s timer that slept the menu-only swapchains caused the
  post-1739 weapon-wheel/weapon-switching freeze. It is off by default: menu chains stay live, and
  on a real swapchain-limit refusal one idle menu chain retires and the create retries once.
  `build/menu-sleep` restores the old timer for A/B. The weapon-switching hang is gone in testing.
- **Holster hint icons hidden by default.** New **Comfort → Hide holster hint icons** option
  (`build/no-holster-hint`) is on by default. Existing homes get it on the next launcher start;
  uncheck it to show the small gun, gadget and Heart hint icons again. Holstering, drawing and
  stowing still work.
- **DOTO v145976 is unchanged.** Launcher v1786 installs both mods; D2 DLL code is unchanged from
  the v1785 test build.

## Known issues

- **Holster hint icons:** when shown, they can still appear in front of the view on some maps (seen
  on Addemire). The yellow/gold variant is fixed; the white variant remains. Keep the option on to
  hide the icons.
- **DOTO v145976 is unchanged:** it does not include the weapon wheel freeze fix or the
  holster-hint default; DOTO will be updated in the next release.
- Diagnostic logging can still cause hitches; keep it off for play.

## Verification

D2 holster/menu sims pass (13/13). Launcher feature tests pass; package and v1785 → v1786 upgrade
checks pass under Wine. The weapon-switching freeze is gone in testing; the launcher option itself
is not headset-tested.
