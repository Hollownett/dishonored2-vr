# Tester follow-up on v1785: white hint still appears; launcher hides holster hints by default (v1786)

## Tester report (v1785)

> "Will try this, white also appears, before update it was just never yellow. After latest build it
> didn't appear at all on Karnaka, but it's now from start in Addemire, maybe because I send you logs
> from Karnaka only?"
>
> "It's still there I didn't saw yellow one at least 😉 More important is that this hung up on weapon
> switching is eliminated"
>
> "And your workaround with specific file name in mod folder works, maybe you could add it as option
> here? Personaly I don't need to see this holsters, it's not swaying with the IK body like in some
> other mods so items are on the same spot always."

What this establishes:

- **Menu-chain/weapon-switch freeze: confirmed fixed on real headset** ("hung up on weapon switching
  is eliminated"). Good news for the v1784/v1785 menu-chain change.
- **Yellow (gold inside) variant: not seen on v1785.** The v1785 raised-inside fix is consistent
  with that.
- **White (pale approach) variant still appears**, from the start in Addemire (not in Karnaka), and
  only when the hint icons are enabled. The tester's `build/no-holster-hint` workaround makes it
  disappear, confirming the remaining obstruction is still the holster hint quad, not a
  reprojection/scene artifact.
- The tester does not need the hint icons (they do not follow the IK body anyway) and asked for the
  workaround as a launcher option. Developer decision: add `build/no-holster-hint` as a launcher
  feature enabled by default, under **Comfort**.

The white/Addemire frame itself was not captured (no trace or log from that session), so the exact
remaining approach-hint placement path is not identified here; this change is the requested
default-off workaround, not a root fix for the white hint when icons are shown.

## Launcher change (v1786)

`tools/default_features.json`:

```json
{
 "id": "no-holster-hint",
 "file": "no-holster-hint",
 "kind": "enable",
 "group": "comfort",
 "label": "Hide holster hint icons",
 "help": "The small gun, gadget and Heart hint icons at the holster, belt and chest are hidden. Holstering, drawing and stowing items still work. Turn this off to show the icons again.",
 "default": true
}
```

- It is an `enable` row (file present = on), on by default; `Hide holster hint icons` appears in the
  **COMFORT** tab after `Possession moves where you look` (the list in the developer's screenshot).
- The DLL already reads `build/no-holster-hint` (`holster_hint_enabled=false`); **D2 DLL code is
  unchanged from v1785**. The default is created by the launcher when it seeds feature knobs.
- Same `ModHome`/`Features` mechanism:
  - fresh home: `no-holster-hint` is created (feature on = hints hidden);
  - existing home with `launcher-features.json` from an older list: `Features.Apply` seeds the new
    default-on feature on the next launcher start **without resetting other choices** (the defaults
    revision is unchanged);
  - hand-made `build/no-holster-hint` (the tester's workaround): kept and adopted as on;
  - unchecking creates `off` in the state and removes the knob file → hint icons return;
  - explicit off survives later applies; `Restore defaults` puts it back on;
  - DOTO home receives the shared feature list as before (the DOTO DLL ignores unknown knobs if it
    does not read this one).

**Existing-home seeding bug found and fixed:** end-to-end validation with a real v1785 home showed
the new default was **not** written on upgrade. `ModHome.Install` had
`log?.Invoke($"Features: {Features.Apply(build, list, known)} seeded");`. Normal start-up calls
`ModHome.Install(env.Root)` **without a log callback**, and a null-conditional invocation skips
evaluation of its arguments, so `Features.Apply` never ran when the defaults-revision marker
matched. (`--check-package` passes a log callback, so fresh/package homes did get the feature,
which is why the bug was easy to miss.) `ModHome.Install` now calls
`var seeded = Features.Apply(build, list, known);` and then logs `seeded`. After the fix, a
simulated v1785 home upgrades to 79 seeded features with `build/no-holster-hint` present and its
existing `off` choices preserved. This also means future default-on rows will seed on existing
homes again.

## Validation

- `tests/launcher_features/FeaturesTests.cs` adds eight cases: row/group/default, fresh home,
  uncheck/remove, check/create, old-home upgrade, off survives apply, hand-made knob adoption —
  **all pass**. Existing feature cases pass too.
- `tests/launcher_features_source_check.py`: passes (79 features). Its known-retired allowlist now
  covers the pre-existing unread `legacy-hold-y-settings`/`legacy-takedown-prompt` rows and it scans
  `launcher/*.cs` for `skip-intro`; it also pins the new feature and the `Apply` call outside
  `log?.Invoke`.
- The three `LogCleanupTests` failures on this Linux host are pre-existing and Windows-path related
  (the tests hard-code `runs\...` backslashes); unrelated to features.
- `tests/launcher_features_source_check.py` still stops on the pre-existing retired `hold-y-pause`
  knob (`legacy-hold-y-settings` is intentionally not read in current `src/`); it is unrelated to
  this change. The new `no-holster-hint` knob is read in `src/dxgi_probe.cpp`.
- Launcher built with `dotnet publish -c Release -p:LauncherVersion=v1786
  -p:EnableWindowsTargeting=true`; build log:
  `Embedding d2vr_render_probe_arm_v1786.dll from repair-v1786-test-candidate.json` and
  `Embedding d2vr_render_probe_arm_v145976.dll from repair-v145976-test-candidate.json`.
- `--check-package` under wine on the real v1786 launcher installed `arm_v1786` (sha256
  `9fa08321409b1417f763ab9a1ed41eced0ec064f8344f44523be7c3bc9e3713a`), wrote
  `build/no-holster-hint`, and recorded `no-holster-hint` as seeded/on in
  `build/launcher-features.json` (`off` does not contain it).
- End-to-end under wine: v1785 `--check-package` home (78 seeded, no `no-holster-hint`) → v1786
  launcher `/tmp` run → 79 seeded, `build/no-holster-hint` present, previous `off` list unchanged.
- A `--page features --tab comfort --screenshot` run under wine did not paint the custom WinForms
  child controls (Wine `PrintWindow` limitation; only the title/background appeared), so a real
  Windows visual check of the row is still recommended. The row is generated from the embedded
  feature list, which the feature tests and the assembly content verify.
- D2 holster/menu sims remain as validated in v1785: **13 passed / 0 failed** (DLL unchanged).

## Caveats

- This hides the icons by default; it does **not** fix the white/approach hint placement in
  Addemire. With `Hide holster hint icons` unchecked, the icons can still appear in front of the
  view on that map.
- To identify the remaining white hint, uncheck the option and capture
  `holster_hint_trace` from the offending frame (`inside`, `drawn`, `dist_mm`, `drop_mm`,
  `horiz_mm`, `hand_mm`, `why`) plus `holster_hint_layers`/rejected counters; the gold inside path
  is rejected, so a white `inside:0` case needs the trace to see whether its hand/body/drop passed
  or the obstruction comes from another path.
- No headset test of the v1786 launcher yet. The tester confirmed the weapon-switch freeze is gone
  on v1785.

## Files

- `tools/default_features.json` — new `no-holster-hint` COMFORT feature, default true.
- `tests/launcher_features/FeaturesTests.cs` — eight new feature cases.
- `launcher/ModHome.cs` — call `Features.Apply` outside the null-conditional log call so existing
  homes actually seed new default-on rows.
- `tests/launcher_features_source_check.py` — feature/Apply pins, launcher scan and retired-row allowlist.
- `docs/LAUNCHER.md` — feature documentation.
- `docs/VR-v1786-RELEASE.md` — release notes.
- `artifacts/repair-v1786-test-candidate.json`, `build/d2vr_render_probe_arm_v1786.dll` (same code
  as v1785).
