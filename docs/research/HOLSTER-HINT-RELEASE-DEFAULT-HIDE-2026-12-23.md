# v1792 release launcher: holster hint icons hidden by default again

The v1790/v1791 test launchers showed the holster hint icons by default so the fixed v1788/v1789
hip hint could be tested. DOTO v145977 is now confirmed fixed, and the release launcher should ship
with the icons hidden by default again (as v1786 did), while keeping the Comfort option.

## Change

- `tools/default_features.json`: `no-holster-hint` default is **true** again (`Hide holster hint
  icons` checked; help says on by default, uncheck to show the icons).
- `launcher/Features.cs`: replaced the v1790 `ShowHintsByDefaultOnce` with
  **`HideHintsByDefaultOnce`**. On the first v1792 start for a home without
  `build/no-holster-hint-default-hidden`, it:
  - creates `build/no-holster-hint` if absent (or keeps an existing/hand-made one);
  - removes `no-holster-hint` from the state's `off` list and marks it on;
  - writes `build/no-holster-hint-default-hidden` so a later explicit uncheck sticks.
- `launcher/ModHome.cs`: calls `HideHintsByDefaultOnce` for **both D2 and DOTO** homes after the
  normal feature `Apply`/`RestoreDefaults`; the old v1790 D2-only show migration is removed.
- Fresh homes (no defaults-revision marker) take the default-on knob via `RestoreDefaults` and get
  the marker; existing v1786–v1791 homes get the one-time migration.
- The v1790 defaults-revision stays `"2"` so no other feature choice is reset.

## Validation

- `tests/launcher_features/FeaturesTests.cs` (feature cases pass; three pre-existing
  `log_cleanup_*` tests still fail on Linux because they hard-code Windows backslash paths):
  - fresh home hides (`no-holster-hint` present, on);
  - checking/unchecking writes/removes the knob;
  - simulated v1790/v1791 show home (`RestoreDefaults` with default false: no knob, id in `off`)
    → `Apply` → `HideHintsByDefaultOnce` creates the knob, clears `off`, stays hidden after a
    further `Apply`;
  - unchecking after migration removes the knob, stays off on the next `Apply`, and a second
    migration call is a no-op (`no-holster-hint-default-hidden` present);
  - an old home with the hide knob or a hand-made knob keeps it;
  - a v1785-style home without the row takes the new hide default.
- `tests/launcher_features_source_check.py`: **pass** (79 features; pins the default-on row, the
  `HideHintsByDefaultOnce` call outside any D2-only branch, and the marker).
- Wine end-to-end with the real v1792 launcher:
  - fresh D2 `--check-package`: `build/no-holster-hint` present, `no-holster-hint-default-hidden`
    present, feature on, not in `off`;
  - fresh DOTO `--game doto --check-package`: same;
  - simulated v1790/v1791 show home (`no-holster-hint-default-shown`, no knob, id in `off`):
    v1792 run created the knob and hidden marker, cleared `off`, state on;
  - after a simulated uncheck (knob removed, id in `off`) the next v1792 run kept the icons shown
    (knob absent, still in `off`), proving the migration is one-time.
- D2 v1792 DLL is the unchanged v1790 build; DOTO v145977 is the confirmed build from
  [`DOTO-MENU-CHAIN-FREEZE-2026-12-23.md`](DOTO-MENU-CHAIN-FREEZE-2026-12-23.md).

## Release

`docs/VR-v1792-RELEASE.md`: DOTO v145977 freeze fix confirmed; holster hint icons hidden by
default again; D2 v1792 unchanged from v1790; launcher v1792.
