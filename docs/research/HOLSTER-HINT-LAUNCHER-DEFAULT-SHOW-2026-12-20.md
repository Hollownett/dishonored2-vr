# Holster hint launcher default: shown in the v1790 test launcher (2026-12-20)

Follow-up to the v1786 hidden-by-default launcher change
([`HOLSTER-HINT-LAUNCHER-DEFAULT-2026-12-20.md`](HOLSTER-HINT-LAUNCHER-DEFAULT-2026-12-20.md)) and
the v1788/v1789 hint fixes
([`HOLSTER-HINT-UNIFIED-GUARD-2026-12-20.md`](HOLSTER-HINT-UNIFIED-GUARD-2026-12-20.md),
[`HOLSTER-HINT-EMPTY-HAND-SETTLE-2026-12-20.md`](HOLSTER-HINT-EMPTY-HAND-SETTLE-2026-12-20.md)).

## Why

v1786 made `Hide holster hint icons` default-on as a workaround for the unfixed white hip icon.
v1788 unified the hip guard with the other hints, and v1789 made the empty-hand loaded-hip hint
wait for the Heart-style Settle. The developer asked for the hint holster icon to be **enabled by
default in this test launcher** so testers can validate the fixed behavior without changing a
setting first.

## Change

- `tools/default_features.json`: `no-holster-hint` (Comfort, enable, `build/no-holster-hint`) now
  defaults to `false`; help text updated to say it is unchecked by default (icons shown). The row
  label and Comfort group stay; checking it still hides the icons.
- `launcher/Features.cs`: added `ShowHintsByDefaultOnce(buildDir, oldDefaultsHidHints, log)`.
  - One-time marker `build/no-holster-hint-default-shown`.
  - When the home previously ran the v1786/v1789 defaults (`launcher-defaults-revision` == `"2"`),
    it retires `build/no-holster-hint` once (`Retire`: empty file deleted, non-empty set aside as
    `no-holster-hint.off-by-launcher`). If the knob was already absent (user had unchecked Hide),
    it only writes the marker.
  - Writes the marker even when no knob was present, so a later explicit Hide choice sticks.
  - A fresh/pre-v1786 home (`oldDefaultsHidHints=false`) does not have the migration applied:
    `RestoreDefaults` applies the new default (icons shown), and a hand-made knob is not retired
    by this migration.
  - D2 only (`prof.IsD2`) in `ModHome.Install`; exceptions are logged and never fail install.
- `launcher/ModHome.cs`: captures whether the prior defaults revision was `"2"` before the
  features block, then calls `Features.ShowHintsByDefaultOnce` after it. Existing homes still on
  revision `"2"` keep their other feature choices (Apply, not RestoreDefaults); the old defaults
  revision is unchanged, so `DefaultsRevision` stays `"2"`.
- D2 DLL unchanged from v1789 (renamed `d2vr_render_probe_arm_v1790.dll`, same sha256).

## Semantics

| Home before v1790 | What happens on first v1790 start | Result |
|---|---|---|
| Fresh home | new default false; no knob created; marker written | icons shown |
| v1786/v1789 home, left Hide on (knob present) | revision `"2"` captured; `Apply` keeps knob; migration retires it once; marker written | icons shown |
| v1786/v1789 home, Hide unchecked (knob absent) | revision `"2"` captured; migration sees no knob, writes marker | icons shown |
| v1786/v1789 home, hand-made knob adopted | revision `"2"` captured; treated as launcher-seeded; retired once | icons shown |
| pre-v1786 home / new home with hand-made knob | no revision `"2"` capture; migration does not retire | knob stays on (icons hidden); hand-made choice respected |
| any home after migration, user checks Hide | `Features.Set` writes knob; marker exists so migration is skipped | icons hidden (kept across launches) |

The one intentional side effect: a v1786/v1789 user who had explicitly checked Hide is shown the
icons once after upgrading to this test launcher; they can re-check Hide and it sticks. This is
the requested "show by default" for the test build.

## Verification

- `tests/launcher_features/FeaturesTests.cs`: the v1790 block covers default-off row, fresh home
  (no knob, state off), check/uncheck, old seeded home migration, explicit Hide after migration
  one-time, old home taking the new default, hand-made adoption/retention; fresh-install off-list
  updated. All non-pre-existing checks pass. The three remaining failures are the pre-existing
  `log_cleanup_*` checks (Windows path separators on Linux; untouched code/tests).
- `tests/launcher_features_source_check.py`: pass (79 features); pins default false/help, the
  migration helper/marker, the `ModHome` call and the pre-upgrade revision capture.
- `launcher/Features.cs` / `ModHome.cs` compile in the launcher .NET build.
- `--check-package` under wine on a fresh home: installs `d2vr_render_probe_arm_v1790.dll` with
  matching sha256; **no `build/no-holster-hint`**, `no-holster-hint` recorded off in
  `launcher-features.json`, and `build/no-holster-hint-default-shown` present.
- Standalone launcher end-to-end (`DishonoredVRLauncher.exe` copied outside the repo, `--home`
  + `--screenshot` + `--exit --no-art`) on a simulated v1786/v1789 home (revision `"2"`, knob
  present, `no-holster-hint` not in `off`, `applied.off=false`):
  - first run: knob deleted, marker written, `off` list byte-identical (other choices kept),
    `seeded` unchanged;
  - second run with a re-created knob (simulating a user checking Hide after migration): knob kept
    (migration marker skips it), so the explicit Hide choice sticks.
- Full tests for the unchanged D2 DLL remain as v1789: host trigger/Settle checks, GameXr sim,
  presenter pins, `/W0` compile; see [`HOLSTER-HINT-EMPTY-HAND-SETTLE-2026-12-20.md`](HOLSTER-HINT-EMPTY-HAND-SETTLE-2026-12-20.md).
- Not headset-tested; not run in the live game.
- Packaged as the v1790 test release: `artifacts/d2vr-v1790-test-release.zip` (launcher v1790
  embeds the unchanged v1789 D2 DLL as `d2vr_render_probe_arm_v1790.dll`; DOTO v145976 unchanged).

## Files

- `tools/default_features.json` — `no-holster-hint` default false; help updated.
- `launcher/Features.cs` — `ShowHintsByDefaultOnce`.
- `launcher/ModHome.cs` — capture old revision, call migration for D2.
- `tests/launcher_features/FeaturesTests.cs`, `tests/launcher_features_source_check.py`.
- `docs/LAUNCHER.md`, `docs/VR-v1790-RELEASE.md`.
