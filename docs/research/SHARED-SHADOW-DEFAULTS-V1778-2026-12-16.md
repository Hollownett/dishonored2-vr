# v1778: enable the engine's sun-shadow cascade time slicing for every launcher user

Follow-up to the v1776/v1777 D2 and DOTO sessions. The mod already applies its own default
`r_shadowParallelPartialSliceUpdate 1` / `r_shadowParallelPartialDynaUpdate 1` when no
`build\engine-cvars` file exists, but the D2 mod home still carried the 2026-11-11 A/B file that set
both to 0. The launcher did not manage `engine-cvars`, so an existing user could keep the off
override after updating. v1778 adds a safe one-time launcher migration.

## Launcher behaviour (`launcher/ShadowDefaults.cs`, called from `ModHome.Install`)

One-time state is stored per home in `build\launcher-shadow-defaults` (revision 1).

- **Fresh home** (no `build\engine-cvars`): writes an explicit default-on file:
  ```
  r_shadowParallelPartialSliceUpdate 1
  r_shadowParallelPartialDynaUpdate 1
  ```
- **Legacy slicing-off file** (only active lines are the two shadow cvars and at least one is 0):
  backs up the original as `engine-cvars.bak-before-shadow-defaults` (unique suffix if one exists)
  and replaces it with the default-on file.
- **Custom file** (any other active cvar, or the two cvars already 1): left byte-for-byte untouched;
  a `kept` log line is written and the legacy shadow-off case is noted when present.
- **After the marker is written**: the migration does not run again, so a later user edit to
  `engine-cvars` is preserved.
- The migration is called by `ModHome.Install`, which both the D2 and DOTO install paths use.

This covers both the D2 and DOTO homes. D2's current home already has slicing on from the manual
restore; DOTO has no `engine-cvars`, so the next launcher start will materialise the explicit default.

## Tests

- `tests/launcher_features/ShadowDefaultsTests.cs` (compiled into `LauncherFeaturesTests.csproj`,
  linked from `FeaturesTests.cs`) — **all 12 PASS**, including fresh default, legacy off backup +
  replace, partial off, custom file untouched, already-on kept, one-time marker, parser edge cases.
- `tests/launcher_shadow_defaults_check.py` — source routing check; PASS.
- `launcher_features_source_check.py` still hits its pre-existing unrelated `hold-y-pause` failure
  before reaching the new assertions; the new standalone check covers the new requirement.
- C# tests need a workspace TEMP (`TEMP`/`TMP` under `build\tmp-launcher-tests`); the system temp path
  was denied in this environment, unrelated to the code.

## Release contents

- **Launcher v1778** with the migration; same DLL behaviour as v1777.
- **D2 v1778** and **DOTO v145973**: rebuilt from the same source (no functional DLL change from
  v1777/v145972) so the package is coherent.
- Default delivery remains **E + Auto** for both games with the single-pass k=2 cap; Spacewarp Auto,
  native stereo and GPU-following AA defaults are unchanged.

Note: “shared shadows” here is the engine's sun-shadow cascade time slicing
(`r_shadowParallelPartial*`), not the separate cross-eye shadow-sharing code. The latest headset
session did not show a measurable engine-gap drop from restoring slicing, so this is a default/safety
fix, not a claimed CPU optimisation.
