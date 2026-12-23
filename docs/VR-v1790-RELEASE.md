# VR v1790: holster hint icons shown by default in the test launcher

> **Superseded by v1792 (release):** the release launcher embeds the updated **DOTO v145977**
> (menu-chain freeze fix + current holster hint fixes) with the unchanged D2 v1790 DLL and hides
> holster hint icons by default again. See [`VR-v1792-RELEASE.md`](VR-v1792-RELEASE.md).

Dishonored 2 **v1790** test release (launcher-only change; D2 DLL is the v1789 build) ·
Death of the Outsider **v145976** unchanged · launcher **v1790**

**Not headset-tested; not a Windows MSVC build.**

This test launcher shows the holster hint icons **by default** again, so the fixed v1788/v1789
hip hint can be tested without first changing a setting.

## Changes

- **`Hide holster hint icons` is now off by default** (`tools/default_features.json`,
  `no-holster-hint` default `false`). A fresh home has no `build/no-holster-hint`, so the hint
  icons are enabled. The Comfort row remains: check it to hide the icons; uncheck to show them.
- **Existing v1786/v1789 homes are migrated once.** Those launchers defaulted the row on and
  seeded `build/no-holster-hint`. On the first v1790 start (old defaults revision `"2"`),
  `Features.ShowHintsByDefaultOnce` retires that launcher-seeded knob once and writes
  `build/no-holster-hint-default-shown`; the icons are then shown by default. A later check of
  **Hide holster hint icons** is kept (the marker makes the migration one-time). The migration is
  D2-only.
  - Empty `build/no-holster-hint` is deleted; a non-empty file is set aside as
    `no-holster-hint.off-by-launcher` (normal `Retire` behaviour).
  - A hand-made `build/no-holster-hint` on a home that never ran the v1786/v1789 defaults is not
    touched; a hand-made knob is still adopted as on.
- **D2 v1790 DLL is the v1789 build** (unified hip/pouch guard + Heart-style Settle on the
  empty-hand loaded-hip trigger); no DLL source change in this release. The DLL is renamed
  `d2vr_render_probe_arm_v1790.dll` with the same sha256 as v1789.
- **Launcher v1790** keeps DOTO v145976 unchanged.

## Verification

- **Launcher feature tests** (`tests/launcher_features/FeaturesTests.cs`): all holster and
  migration checks **pass**:
  - `holster_hint_shown_by_default` (default false, Comfort group, help says leave unchecked);
  - `fresh_home_shows_holster_hint` (no knob, state off = icons shown);
  - check writes the knob / uncheck removes it;
  - `v1786_home_had_holster_hint_hidden` (old default seeded on);
  - `show_hints_migration_retires_old_seeded_knob` and survives a following `Apply`;
  - checking Hide after migration writes the knob and is not undone (one-time);
  - old v1785-style home takes the new show default;
  - hand-made knob on a new home is adopted and kept by the migration;
  - fresh-install off-list test updated to include `no-holster-hint`.
  - Remaining three failures are the pre-existing `log_cleanup_*` checks, which use Windows
    path separators and fail on Linux; `LogCleanup` and its tests are untouched by this change.
- **`tests/launcher_features_source_check.py`**: **pass** (79 features); pins the default-off
  holster row, the `ShowHintsByDefaultOnce` migration call in `ModHome.Install`, and the old
  defaults-revision capture.
- **`--check-package`** on a fresh home under wine: installs `d2vr_render_probe_arm_v1790.dll`
  with the expected sha256; no `no-holster-hint` knob; feature recorded off; migration marker
  present.
- **Standalone launcher end-to-end under wine** on a simulated v1786/v1789 home (revision `"2"`,
  launcher-seeded knob present): first run deletes the knob and writes the marker, leaving the
  other feature choices unchanged; a second run with a re-created knob keeps it (the one-time
  migration does not undo an explicit Hide choice).
- D2 DLL behavior/tests are unchanged from v1789 (host trigger checks, GameXr sim, presenter pins,
  full `/W0` compile).

## Known issues / limits

- **Not headset-tested and not run in the live game.**
- The one-time migration shows icons on existing v1786/v1789 homes even if a tester had
  explicitly checked Hide before this release (their choice is respected from then on). This is
  intended for the test launcher; re-check **Comfort → Hide holster hint icons** to hide them.
- Icons are shown only when the v1789 trigger/guard conditions hold: empty hand must settle in
  the loaded hip for 150 ms; gun-in-hand shows the normal stow approach hint.
- Pre-release test build: D2 is clang-cl `/W0`, not Windows MSVC. `build/legacy-holster` and
  `build/legacy-hint-*` remain A/B-only debug knobs.

## Archive contents

- `DishonoredVRLauncher.exe` — launcher v1790, embedding D2 v1790 (v1789 code) and DOTO v145976.
- `d2vr-v1790-dll.zip` — D2 v1790 DLL, manifest, notices and this note.
- `d2vr-doto-v145976-dll.zip` — unchanged DOTO v145976 build.
- `VR-v1790-RELEASE.md`, `release.json`, `SHA256SUMS.txt`.

Research note: `docs/research/HOLSTER-HINT-LAUNCHER-DEFAULT-SHOW-2026-12-20.md`.
