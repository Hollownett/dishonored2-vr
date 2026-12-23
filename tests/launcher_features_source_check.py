"""Every knob file in tools/default_features.json must be read by the DLL (so a typo cannot silently do nothing),
and the launcher must embed the list."""
import json
import re
from pathlib import Path

root = Path(__file__).resolve().parents[1]
features = json.loads((root / "tools/default_features.json").read_text())["features"]
source = (root / "src/dxgi_probe.cpp").read_text(encoding="utf-8")
all_src = "".join(p.read_text(encoding="utf-8", errors="replace") for p in sorted((root / "src").glob("*.[ch]pp"))) \
    + "".join(p.read_text(encoding="utf-8", errors="replace") for p in sorted((root / "launcher").glob("*.cs")))   # some knobs are read in a header or the launcher (skip-intro)
files = [f["file"] for f in features]
assert len(files) == len(set(files)), "duplicate feature file"
ids = [f["id"] for f in features]
assert len(ids) == len(set(ids)), "duplicate feature id"
for f in features:
    for key in ("id", "file", "requires_dll_knob"):
        if key in f:
            assert re.fullmatch(r"[a-z0-9-]+", f[key]), f"{f.get('id')}: bad {key} {f[key]!r}"
    if f.get("requires_dll_knob"):
        continue
    # Known stale/retired rows: v1073 retired the old drawn settings panel (legacy-hold-y-settings); the takedown prompt
    # size row's knob is also no longer read. Do not let them hide a new typo: every other knob must still be read.
    if f["file"] in {"legacy-hold-y-settings", "legacy-takedown-prompt"}:
        continue
    assert f'L"build"/L"{f["file"]}"' in source or f'"{f["file"]}"' in all_src, f'{f["id"]}: knob {f["file"]} is not read in src/'
holster_hint = [f for f in features if f["id"] == "no-holster-hint"]
assert len(holster_hint) == 1 and holster_hint[0]["file"] == "no-holster-hint" and holster_hint[0]["kind"] == "enable" \
    and holster_hint[0]["group"] == "comfort" and holster_hint[0]["default"] is True \
    and "on by default" in holster_hint[0]["help"], "v1792: Hide holster hint icons must be a default-on COMFORT enable feature (icons hidden by default)"
csproj = (root / "launcher/DishonoredVRLauncher.csproj").read_text(encoding="utf-8")
assert re.search(r'EmbeddedResource Include="[^"]*default_features\.json"[^>]*LogicalName="features\.json"', csproj), "launcher does not embed default_features.json"
# v1778: every installed home must enable the shared sun-shadow cascade time slicing by default.
modhome = (root / "launcher/ModHome.cs").read_text(encoding="utf-8")
assert 'ShadowDefaults.Ensure(Path.Combine(dir, "build"), log);' in modhome, "ModHome.Install must apply the shadow-slicing defaults"
# v1792: release launcher hides the holster hint icons by default; existing v1786-v1791 homes are migrated once.
features_cs = (root / "launcher/Features.cs").read_text(encoding="utf-8")
assert 'HideHintsByDefaultOnce' in features_cs and 'no-holster-hint-default-hidden' in features_cs
assert 'hideHintsFeature = list.FirstOrDefault(f => f.Id == "no-holster-hint")' in modhome
assert 'Features.HideHintsByDefaultOnce(buildDir, hideHintsFeature, log)' in modhome
assert 'ShowHintsByDefaultOnce' not in modhome and 'oldDefaultsHidHints' not in modhome
# v1786: normal start-up calls ModHome.Install with no log callback. A null-conditional log?.Invoke($"...{Features.Apply(...)}")
# would skip its arguments and never seed new default-on rows on existing homes.
assert 'var seeded = Features.Apply(buildDir, list, known);' in modhome and 'log?.Invoke($"Features: {seeded} seeded");' in modhome
assert 'log?.Invoke($"Features: {Features.Apply' not in modhome, "Features.Apply must not be an argument of a null-conditional log call"
shadow = (root / "launcher/ShadowDefaults.cs").read_text(encoding="utf-8")
assert 'r_shadowParallelPartialSliceUpdate' in shadow and 'r_shadowParallelPartialDynaUpdate' in shadow and 'engine-cvars.bak-before-shadow-defaults' in shadow
lt = (root / "tests/launcher_features/LauncherFeaturesTests.csproj").read_text(encoding="utf-8")
assert "launcher\\ShadowDefaults.cs" in lt and "ShadowDefaultsTests.cs" in lt, "shadow default tests must be compiled"
# Task 12: WinForms common dialogs need an STA thread; top-level statements run MTA and OpenFileDialog.ShowDialog threw ThreadStateException.
program = (root / "launcher/Program.cs").read_text(encoding="utf-8")
assert re.search(r"\[STAThread\]\s*static\s+int\s+Main\s*\(", program), "launcher entry point must be [STAThread] static int Main"
assert not re.search(r"^Application\.Run\(", program, re.M), "launcher must not use top-level statements (MTA)"
pick = program[program.index("void PickDlssProvider()"):]
pick = pick[:pick.index("\n    }\n")]
try_at, dialog_at = pick.find("try"), pick.find(".ShowDialog(")
assert 0 <= try_at < dialog_at, "ShowDialog in PickDlssProvider must be inside the try"
assert "OpenFileDialog" in pick and pick.find("OpenFileDialog") > try_at, "the dialog must be created inside the try"
assert (root / "launcher/DlssFinder.cs").is_file() and "DlssFinder.cs" in (root / "tests/launcher_features/LauncherFeaturesTests.csproj").read_text(encoding="utf-8"), "DlssFinder must be compiled into the tests"
auto = program[program.index("async Task AutoFindDlss()"):]
auto = auto[:auto.index("\n    }\n")]
assert 0 <= auto.find("IsDisposed || Disposing || !IsHandleCreated") < auto.find("RefreshDlssChoices()"), "AutoFindDlss must guard a closed form before touching the UI"
assert re.search(r"FormClosed \+= [^\n]*dlssCts\?\.Cancel\(\)", program), "FormClosed must cancel the auto-find budget"
assert re.search(r"if \(shotFile == null && !exitAfterShot\) _ = AutoFindDlss\(\)", program), "--screenshot/--exit review runs must skip the DLSS auto-find"
print("launcher_features_source_check ok:", len(features), "features")
