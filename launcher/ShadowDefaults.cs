using System.Globalization;
using System.Text;

namespace DishonoredVR;

/// <summary>
/// v1778: make the shared sun-shadow cascade time slicing (r_shadowParallelPartialSliceUpdate /
/// r_shadowParallelPartialDynaUpdate = 1) the default for every user, including installs that still
/// carry the old 2026-11-11 "slicing off" engine-cvars A/B file.
///
/// Fresh homes get an explicit default-on engine-cvars. A legacy file whose ONLY active settings are
/// the two shadow slicing cvars and at least one of them is 0 is backed up and replaced by the
/// default-on file. A file with any other active cvar (or with both slicing cvars already 1) is the
/// user's configuration and is left untouched. This runs once per home: a later user edit is kept.
/// </summary>
public static class ShadowDefaults
{
    public const string Revision = "1";
    public const string MarkerFile = "launcher-shadow-defaults";
    public const string CvarsFile = "engine-cvars";
    const string BackupStem = "engine-cvars.bak-before-shadow-defaults";

    const string Slice = "r_shadowParallelPartialSliceUpdate";
    const string Dyna = "r_shadowParallelPartialDynaUpdate";

    public const string OnText =
        "# Launcher default (v1778): sun-shadow cascade time slicing on.\n" +
        "# Near cascades update every frame; far cascade slices take turns (the engine's shared-shadow default).\n" +
        "# Delete this file to return to the engine defaults. A custom engine-cvars is not replaced.\n" +
        Slice + " 1\n" +
        Dyna + " 1\n";

    /// <summary>Run the one-time migration for a mod home's build directory. Never throws.
    /// Returns "enabled" (fresh default written), "migrated" (legacy off file backed up and replaced),
    /// "kept" (existing custom/on file left as is), or "" (already done / error).</summary>
    public static string Ensure(string buildDir, Action<string>? log = null)
    {
        try
        {
            Directory.CreateDirectory(buildDir);
            var marker = Path.Combine(buildDir, MarkerFile);
            if (File.Exists(marker) && File.ReadAllText(marker).Trim() == Revision) return "";

            var path = Path.Combine(buildDir, CvarsFile);
            string action;
            if (!File.Exists(path))
            {
                File.WriteAllText(path, OnText, new UTF8Encoding(false));
                action = "enabled";
                log?.Invoke("Shadow defaults: enabled sun-shadow cascade time slicing (build/engine-cvars 1/1).");
            }
            else
            {
                var text = File.ReadAllText(path);
                var active = ActiveSettings(text);
                var onlyShadow = active.Count > 0 && active.All(a => a.Name is Slice or Dyna);
                var legacyOff = onlyShadow && active.Any(a => a.Value == 0);
                if (legacyOff)
                {
                    var backup = UniqueBackup(path);
                    File.Copy(path, backup, overwrite: false);
                    File.WriteAllText(path, OnText, new UTF8Encoding(false));
                    action = "migrated";
                    log?.Invoke("Shadow defaults: replaced legacy shadow-slicing-off engine-cvars (backup: " + Path.GetFileName(backup) + ").");
                }
                else
                {
                    action = "kept";
                    if (active.Count > 0 && active.Any(a => (a.Name is Slice or Dyna) && a.Value == 0))
                        log?.Invoke("Shadow defaults: custom engine-cvars kept (shadow slicing left as the user set it).");
                }
            }
            File.WriteAllText(marker, Revision + "\n", new UTF8Encoding(false));
            return action;
        }
        catch (Exception ex)
        {
            log?.Invoke("Shadow defaults not applied: " + ex.Message);
            return "";
        }
    }

    /// <summary>Active "name value" lines (comments, blanks and malformed lines ignored).</summary>
    public static List<(string Name, int Value)> ActiveSettings(string text)
    {
        var list = new List<(string, int)>();
        foreach (var raw in text.Split('\n'))
        {
            var line = raw.Trim();
            if (line.Length == 0 || line.StartsWith('#')) continue;
            var cut = line.IndexOf('#');
            if (cut > 0) line = line[..cut].Trim();
            var sep = line.IndexOfAny(new[] { ' ', '\t', '=' });
            string name;
            string rest;
            if (sep < 0) { name = line; rest = ""; }
            else { name = line[..sep].Trim(); rest = line[(sep + 1)..].TrimStart(' ', '\t', '='); }
            if (name.Length == 0 || !int.TryParse(rest.Split(new[] { ' ', '\t' }, StringSplitOptions.RemoveEmptyEntries).FirstOrDefault() ?? "", NumberStyles.Integer, CultureInfo.InvariantCulture, out var value))
                continue;
            list.Add((name, value));
        }
        return list;
    }

    static string UniqueBackup(string path)
    {
        var dir = Path.GetDirectoryName(path)!;
        var candidate = Path.Combine(dir, BackupStem);
        for (var n = 1; File.Exists(candidate); ++n)
            candidate = Path.Combine(dir, BackupStem + "-" + n);
        return candidate;
    }
}
