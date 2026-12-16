using DishonoredVR;

/// <summary>launcher/ShadowDefaults.cs: shared sun-shadow cascade time slicing is the default for every
/// user, including the legacy D2 engine-cvars that switched it off in the 2026-11-11 A/B.</summary>
public static class ShadowDefaultsTests
{
    public static void Run(Action<string, bool> check)
    {
        string NewBuild() { var d = Path.Combine(Path.GetTempPath(), "d2vrshadow-" + Guid.NewGuid().ToString("N"), "build"); Directory.CreateDirectory(d); return d; }
        string Cv(string d) => Path.Combine(d, ShadowDefaults.CvarsFile);
        string Marker(string d) => Path.Combine(d, ShadowDefaults.MarkerFile);
        bool On(string text) => ShadowDefaults.ActiveSettings(text).Any(a => a.Name == "r_shadowParallelPartialSliceUpdate" && a.Value == 1)
            && ShadowDefaults.ActiveSettings(text).Any(a => a.Name == "r_shadowParallelPartialDynaUpdate" && a.Value == 1);

        // Fresh home: explicit default-on file, both cvars 1, marker written; second run is a no-op.
        var d = NewBuild();
        var first = ShadowDefaults.Ensure(d);
        check("shadow_fresh_enables_time_slicing", first == "enabled" && File.Exists(Cv(d)) && On(File.ReadAllText(Cv(d))) && File.ReadAllText(Marker(d)).Trim() == ShadowDefaults.Revision);
        var before = File.ReadAllText(Cv(d)); var second = ShadowDefaults.Ensure(d);
        check("shadow_second_run_is_noop", second == "" && File.ReadAllText(Cv(d)) == before);

        // The exact legacy D2 A/B file: comments and both known slicing cvars at 0 -> backup + replace.
        d = NewBuild();
        const string legacy = "# 2026-11-11 A/B: sun-shadow cascade time slicing OFF (was 1; backup: engine-cvars.bak-slicing-on-20261111)\n" +
                              "r_shadowParallelPartialSliceUpdate 0\nr_shadowParallelPartialDynaUpdate 0\n";
        File.WriteAllText(Cv(d), legacy);
        var logs = new List<string>();
        var migrated = ShadowDefaults.Ensure(d, logs.Add);
        check("shadow_legacy_off_is_migrated", migrated == "migrated" && On(File.ReadAllText(Cv(d))) && logs.Any(l => l.Contains("replaced legacy")));
        var bak = Path.Combine(d, "engine-cvars.bak-before-shadow-defaults");
        check("shadow_legacy_off_is_backed_up", File.Exists(bak) && File.ReadAllText(bak) == legacy);
        check("shadow_legacy_marker_written", File.ReadAllText(Marker(d)).Trim() == ShadowDefaults.Revision);

        // A second legacy file later is not a second migration once the marker exists (one-time per home).
        File.WriteAllText(Cv(d), legacy);
        check("shadow_one_time_per_home", ShadowDefaults.Ensure(d) == "" && File.ReadAllText(Cv(d)) == legacy);

        // Partial old override (only one shadow cvar set, to 0) is also a legacy slicing-off file.
        d = NewBuild(); File.WriteAllText(Cv(d), "# old test\nr_shadowParallelPartialSliceUpdate 0\n");
        check("shadow_partial_off_is_migrated", ShadowDefaults.Ensure(d) == "migrated" && On(File.ReadAllText(Cv(d))) && Directory.GetFiles(d, "engine-cvars.bak-before-shadow-defaults*").Length == 1);

        // Custom file with another cvar: the user's file is left untouched (and no backup is made).
        d = NewBuild();
        const string custom = "r_shadowParallelPartialSliceUpdate 0\nr_shadowParallelPartialDynaUpdate 0\nr_myCustomThing 3\n";
        File.WriteAllText(Cv(d), custom);
        var customLogs = new List<string>();
        check("shadow_custom_file_is_kept", ShadowDefaults.Ensure(d, customLogs.Add) == "kept" && File.ReadAllText(Cv(d)) == custom && Directory.GetFiles(d, "engine-cvars.bak*").Length == 0);
        check("shadow_custom_kept_is_logged", customLogs.Any(l => l.Contains("custom engine-cvars kept")));

        // An already-on file (the user's current D2 state) is kept exactly, comments included.
        d = NewBuild(); File.WriteAllText(Cv(d), "# my comment\nr_shadowParallelPartialSliceUpdate 1\nr_shadowParallelPartialDynaUpdate 1\n");
        check("shadow_on_file_is_kept", ShadowDefaults.Ensure(d) == "kept" && File.ReadAllText(Cv(d)).Contains("# my comment"));

        // A file with only other cvars has no slicing override (the engine defaults 1/1 apply); untouched.
        d = NewBuild(); File.WriteAllText(Cv(d), "r_skipBloom 1\n");
        check("shadow_unrelated_cvars_untouched", ShadowDefaults.Ensure(d) == "kept" && File.ReadAllText(Cv(d)) == "r_skipBloom 1\n");

        // Unreadable/invalid content is parsed like the mod's engine-cvars reader: inactive lines are ignored.
        check("shadow_parser_reads_spaces_equals_comments",
            ShadowDefaults.ActiveSettings("# c\n r_shadowParallelPartialSliceUpdate = 0  # old\nfoo 2\nbadline\n") is var got
            && got.Count == 2 && got[0].Name == "r_shadowParallelPartialSliceUpdate" && got[0].Value == 0 && got[1].Name == "foo" && got[1].Value == 2);
    }
}
