"""v1778: every installed mod home enables the shared sun-shadow cascade time slicing by default.

Independent of launcher_features_source_check.py (which has a pre-existing unrelated
hold-y-pause failure on this branch).
"""
from pathlib import Path

root = Path(__file__).resolve().parents[1]

modhome = (root / "launcher/ModHome.cs").read_text(encoding="utf-8")
assert "ShadowDefaults.Ensure(Path.Combine(dir, \"build\"), log);" in modhome, \
    "ModHome.Install must apply the sun-shadow time-slicing defaults"

shadow = (root / "launcher/ShadowDefaults.cs").read_text(encoding="utf-8")
for needle in (
    "r_shadowParallelPartialSliceUpdate",
    "r_shadowParallelPartialDynaUpdate",
    "engine-cvars.bak-before-shadow-defaults",
    "launcher-shadow-defaults",
    'action = "enabled"', 'action = "migrated"', 'action = "kept"',
):
    assert needle in shadow, f"ShadowDefaults.cs is missing {needle!r}"
assert "File.WriteAllText(path, OnText" in shadow and "legacyOff" in shadow, \
    "fresh homes and the legacy off override must both get the on file"
assert "active.All(a => a.Name is Slice or Dyna)" in shadow and "active.Any(a => a.Value == 0)" in shadow, \
    "only a shadow-only legacy off file may be replaced; custom cvars stay"

project = (root / "tests/launcher_features/LauncherFeaturesTests.csproj").read_text(encoding="utf-8")
assert "launcher\\ShadowDefaults.cs" in project and "ShadowDefaultsTests.cs" in project, \
    "the launcher shadow-default tests must be compiled"
tests = (root / "tests/launcher_features/ShadowDefaultsTests.cs").read_text(encoding="utf-8")
for name in ("shadow_fresh_enables_time_slicing", "shadow_legacy_off_is_migrated",
             "shadow_legacy_off_is_backed_up", "shadow_custom_file_is_kept", "shadow_one_time_per_home"):
    assert name in tests, f"missing launcher test {name}"

print("launcher_shadow_defaults_check ok")
