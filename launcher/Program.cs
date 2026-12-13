using System.Diagnostics;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Globalization;
using System.Runtime.InteropServices;
using DishonoredVR;

static class Program
{
    /// <summary>The single-instance mutex while this launcher owns it; an update releases it before starting the new exe (which may be an older build without --updated).</summary>
    public static Mutex? Single;
    // [STAThread]: WinForms common dialogs (OpenFileDialog etc.), Clipboard and drag-drop need a single-threaded apartment; top-level statements run MTA and ShowDialog threw ThreadStateException.
    [STAThread]
    static int Main(string[] args)
    {
        // ApplicationConfiguration.Initialize() minus EnableVisualStyles (app.manifest enables Common Controls 6 instead; see there).
        Application.SetHighDpiMode(HighDpiMode.PerMonitorV2);
        Application.SetCompatibleTextRenderingDefault(false);
        // Review flags: --page play|settings|features|logs|tools|controls, --size <w>x<h> (client size, logical px), --tab <settings tab>, --find <search text>, --screenshot <png> (PrintWindow of the client area, window shown without activation), --exit, --no-art.
        string? Flag(string name) { int i = Array.IndexOf(args, name); return i >= 0 && i + 1 < args.Length ? args[i + 1] : null; }
        // --game d2|doto: the game the headless/CLI paths act on (default Dishonored 2). --game doto starts on the Outsider page; --launch presses
        // Launch VR on that game's page once the window is up (automation).
        var profile = GameProfile.ById(Flag("--game")) ?? GameProfile.D2;
        if (Flag("--game") != null && GameProfile.ById(Flag("--game")) == null) { Console.Error.WriteLine("Unknown --game " + Flag("--game") + " (use d2 or doto)."); return 2; }
        // Release payload verification uses the actual single-file executable in
        // an empty home, without opening a window or starting the game.
        if (Flag("--check-package") is string packageHome)
        {
            packageHome = Path.GetFullPath(packageHome);
            if (Directory.Exists(packageHome) && Directory.EnumerateFileSystemEntries(packageHome).Any())
                throw new InvalidOperationException("Package check requires a new or empty directory.");
            if (!profile.IsD2)
            {   // another game's payload: install it and report; of the D2 art/hand checks below only its note-hand art applies
                var other = ModHome.Install(packageHome, Console.Error.WriteLine, profile);
                bool otherHands = false;
                if (Env.FindGameDir(profile) is string otherGame) {
                    var art = Path.Combine(packageHome, "artifacts", "game-art");
                    PoseRender.ExportNoteHandMeshes(otherGame, art, profile);
                    otherHands = !PoseRender.NoteHandMeshesMissing(art, profile);
                }
                File.WriteAllText(Path.Combine(packageHome, "package-check.json"), System.Text.Json.JsonSerializer.Serialize(new {
                    game = profile.Id, dll = other.Dll, sha256 = ModHome.Sha256(other.DllPath), native_hand_meshes_ready = otherHands, game_launched = false
                }, new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));
                return 0;
            }
            var packaged = ModHome.Install(packageHome, Console.Error.WriteLine);
            ControlsDocument.CheckParser();
            using var controller = typeof(GuideFigures).Assembly.GetManifestResourceStream("guide/touch-plus-left.png")
                ?? throw new InvalidDataException("Missing controller artwork");
            using var bitmap = new Bitmap(controller);
            if (bitmap.Height < 600 || !File.Exists(Path.Combine(packageHome, "build", "note-tablet")))
                throw new InvalidDataException("Guide artwork or default note feature missing");
            bool nativeHands = false;
            if (Env.FindGameDir() is string handGame) {
                var art = Path.Combine(packageHome, "artifacts", "game-art");
                PoseRender.ExportNoteHandMeshes(handGame, art);
                nativeHands = !PoseRender.NoteHandMeshesMissing(art);
            }
            File.WriteAllText(Path.Combine(packageHome, "package-check.json"), System.Text.Json.JsonSerializer.Serialize(new {
                dll = packaged.Dll, sha256 = ModHome.Sha256(packaged.DllPath), controller_width = bitmap.Width,
                note_holding_enabled = true, native_document_ui = true, native_hand_meshes_ready = nativeHands, game_launched = false
            }, new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));
            return 0;
        }
        // Headless art check: extract into a temp folder (or --out <dir>) and compare with a tools/extract_game_art.py output folder (exit code 0 = match).
        if (Flag("--check-art") is string reference) return ArtImport.Check(reference, Flag("--out"), Console.Out);
        // Headless calibration-pose render (PoseRender) into <dir>, plus poses_sheet.png for review.
        if (Flag("--render-poses") is string poseDir) return PoseRender.Check(poseDir, Console.Out);
        if (Flag("--guide-figures") is string figuresDir) { ControlsDocument.CheckParser(); return GuideFigures.Check(figuresDir, Console.Out); }
        // Headless probe check (no game access): probe configuration and launch record against an inject_probe.py headset record, DLL exports.
        if (Flag("--check-probe") is string record) return Probe.Check(record, Flag("--dll"), Console.Out);
        // Headless self-update to the latest release (the Updates page's Update now, without the window).
        if (args.Contains("--update"))
        {
            var rel = Updates.Latest().GetAwaiter().GetResult();
            if (Updates.OwnSha256() != rel.ExeSha256) Updates.Install(rel, new Progress<int>()).GetAwaiter().GetResult();
            return 0;
        }
        // Developer mode uses the repo the exe was built in; a copy anywhere else is standalone and works in %LOCALAPPDATA%\DishonoredVR
        // (or --home <dir>).
        var root = Env.FindRoot(args);
        var env = root != null ? new Env(root) : new Env(Path.GetFullPath(Flag("--home") ?? ModHome.Dir)) { Standalone = true };
        var dotoEnv = new Env(Path.GetFullPath(Flag("--doto-home") ?? ModHome.DotoDir)) { Standalone = true, Profile = GameProfile.Doto };
        int startPage = Math.Max(0, Array.IndexOf(new[] { "play", "outsider", "settings", "tools", "controls", "updates", "logs", "features" }, (Flag("--page") ?? (profile.IsD2 ? "play" : "outsider")).ToLowerInvariant()));
        // Two launcher windows would each press Launch VR and start the game twice. Review runs (--screenshot/--exit) may coexist.
        using var single = new Mutex(true, @"Local\DishonoredVR-Launcher", out var firstLauncher);
        // A launcher restarted by its own update waits for the old one to exit.
        if (!firstLauncher && args.Contains("--updated"))
            try { firstLauncher = single.WaitOne(TimeSpan.FromSeconds(30)); } catch (AbandonedMutexException) { firstLauncher = true; }
        if (firstLauncher) Single = single;
        if (firstLauncher) try { File.Delete(Environment.ProcessPath + ".old"); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        if (!firstLauncher && Flag("--screenshot") == null && !args.Contains("--exit"))
        {
            MessageBox.Show("The Dishonored VR launcher is already open.", "Dishonored VR");
            return 0;
        }
        Application.Run(new MainForm(env, startPage, Flag("--screenshot"), args.Contains("--exit"), args.Contains("--no-art"), Flag("--guide-page"), Flag("--guide-character"))
        { DotoEnv = dotoEnv, DotoHomeGiven = Flag("--doto-home") != null, AutoLaunch = args.Contains("--launch") ? profile : null,
          ReviewSize = Flag("--size"), ReviewTab = Flag("--tab"), ReviewFind = Flag("--find") });
        return 0;
    }
}

sealed class MainForm : Form
{
    readonly Env env;
    readonly string? shotFile; readonly bool exitAfterShot, noArt;
    // Page indexes (--page names: play, outsider, settings, tools, controls, updates, logs, features).
    const int PPlay = 0, POutsider = 1, PSettings = 2, PTools = 3, PControls = 4, PUpdates = 5, PLogs = 6, PFeatures = 7;
    readonly ArtPanel[] pages = { new(), new(), new(), new(), new(), new(), new(), new() };
    // The left menu has no Outsider entry: Play shows one game at a time (POutsider is Play's page for Death of the Outsider, picked with the switcher above the content).
    static readonly int[] NavPages = { PPlay, PSettings, PFeatures, PLogs, PTools, PControls, PUpdates };
    const int NavUpdates = 6;
    readonly ArtButton[] nav = { new("Play", Look.Nav), new("Settings", Look.Nav), new("Features", Look.Nav), new("Logs", Look.Nav), new("Tools", Look.Nav), new("Controls", Look.Nav), new("Updates", Look.Nav) };
    readonly ArtButton gameD2 = new("Dishonored 2", Look.Tab), gameDoto = new("Death of the Outsider", Look.Tab);
    bool playDoto;  // the game Play currently shows

    // Death of the Outsider page (GameProfile.Doto; its own mod home, DotoEnv)
    public Env DotoEnv { get; init; } = null!;
    public bool DotoHomeGiven { get; init; }       // --doto-home: review runs may then write into that folder
    public GameProfile? AutoLaunch { get; init; }  // --launch with --game: press that game's Launch VR once the window is up
    public string? ReviewSize { get; init; }  // --size 1280x720
    public string? ReviewTab { get; init; }   // --tab hands
    public string? ReviewFind { get; init; }  // --find spacewarp
    readonly ArtButton dLaunch = new("Launch VR", Look.Primary), dStop = new("Stop VR", Look.Secondary), dRecheck = new("Re-check", Look.Secondary),
        dUninstall = new("Uninstall proxy (DOTO)", Look.Tab), dTabSetup = new("Setup checks", Look.Tab), dTabLog = new("Launch log", Look.Tab);
    readonly ArtCheck dShare = new("Use my Dishonored 2 VR settings", "Copies your Dishonored 2 VR settings and menu art before each launch.");
    readonly RichTextBox dLog = new();
    Candidate? dCandidate; List<Check> dChecks = new(); bool dReady, dLaunching, dChecking, dStopping, dShowLog;
    string dStatusText = "", dStatusDetail = ""; Color dStatusColor = Ui.Dim;
    bool AnyLaunching => launching || dLaunching;
    int dTop = 254;  // y of the Outsider page content below the tab row (set by LayoutOutsider)
    readonly ControlsGuide guide;
    readonly ArtButton importArt = new("Import game art", Look.Secondary);
    int page;
    readonly RichTextBox log = new(), toolOut = new();
    readonly ArtButton launch = new("Launch VR", Look.Primary), stop = new("Stop VR", Look.Secondary), recheck = new("Re-check", Look.Secondary),
        tabSetup = new("Setup checks", Look.Tab), tabLog = new("Launch log", Look.Tab);
    readonly System.Windows.Forms.Timer poll = new() { Interval = 1000 };
    Candidate? candidate; List<Check> checks = new(); bool ready;
    string? artState = "checking";  // null = art present; otherwise importing progress or why it is missing
    bool launching; bool checking; bool stopping; bool importing; bool showLog;
    string statusText = "", statusDetail = ""; Color statusColor = Ui.Dim;

    // settings
    readonly OptionList options = new();
    readonly Option res, aa, dlssModel, perf, spacewarp, hud, turn, snap, smooth, mirror, sharp, hint, crosshair, recenter, cutscenes;
    string loadedDlssModel = "K";  // build\dlss-preset as last loaded: Save writes it only when the user changed the row
    int loadedPerf, loadedSpacewarp;  // the Performance mode / Spacewarp values shown after the last load: on Save the one the user changed wins
    readonly ArtButton save = new("Save", Look.Primary), reload = new("Reload", Look.Secondary);
    string settingsMsg = ""; Color settingsMsgColor = Ui.Dim;
    // features page: the feature switches (changes are written at once), one tab per group
    readonly CheckList featList = new(), logList = new();
    readonly ArtButton restore = new("Restore defaults", Look.Secondary);
    static readonly (string Id, string Name)[] Tabs = { ("hands", "Hands"), ("combat", "Combat"), ("interaction", "Interaction"), ("comfort", "Comfort"), ("interface", "Cutscenes & UI"), ("rendering", "Rendering"), ("experimental", "Experimental") };
    readonly ArtButton[] tabs = Tabs.Select(t => new ArtButton(t.Name, Look.Tab)).ToArray();
    int tab;  // index into Tabs
    readonly TextBox find = new();           // the search box: lists the matching switches of every tab
    readonly RichTextBox detail = new(), featDetail = new();  // the whole help of the selected option (Settings) / the pointed-at switch (Features)
    Feature? featDetailOf; int detailDpi;
    string featMsg = ""; Color featMsgColor = Ui.Dim; Rectangle featMsgRect;
    readonly List<(Feature F, ArtCheck Row)> featRows = new();  // every switch row: the Features tabs and the Logs page
    Rectangle settingsMsgRect;
    // logs page
    readonly ArtButton openLogs = new("Open folder", Look.Secondary), zipLogs = new("Zip for a bug report", Look.Secondary), deleteLogs = new("Delete all logs", Look.Secondary);
    string logMsg = ""; Color logMsgColor = Ui.Dim;
    string logSizeLine = "Measuring...", logSizeParts = ""; Rectangle logInfoRect;
    readonly ArtButton dlssButton = new("DLSS file", Look.Secondary);  // full sentence (DlssProvider.Prompt) did not fit; it titles the file picker
    static readonly (string text, object val)[] AaBase = { ("Off", 0), ("Game TAA (ghosting, not recommended)", 1), ("FSR 3 - native", 2), ("FSR 3 - quality (77%)", 3), ("FSR 3 - balanced (67%)", 4), ("FSR 4 - native", 5), ("FSR 4 - quality (77%)", 6) };
    static readonly (string text, object val)[] AaDlss = { ("DLAA (NVIDIA DLSS)", 7), ("DLSS - quality (NVIDIA DLSS)", 8) };
    static readonly (string text, object val) AaSmaa = ("SMAA - edge anti-aliasing", 9);
    static readonly (string text, object val) AaSmaaSsaa = ("SSAA 125% - MSAA-equivalent clarity", 10);
    static readonly (string text, object val) AaSmaaSsaa150 = ("SSAA 200% + SMAA - maximum clarity", 11);
    const string SpacewarpHelp = "Smoother motion when the game can't hold the headset's frame rate: the mod extrapolates the missing frames from the last real frame (no added latency). Auto (default): only when needed (on SteamVR it holds a steady half rate). Always: fixed half rate, e.g. 45 fps at 90 Hz. Needs an FSR or DLSS anti-aliasing mode, and turns performance mode off. Switch off other frame generation (Virtual Desktop SSW, Meta ASW); the launcher turns SteamVR Motion Smoothing off for you.";
    const string PerfHelp = "More frames per second: draws one eye per frame and rebuilds the other. Slightly softer image, with some artifacts around moving hands. Turns Spacewarp off.";
    const string AaHelp = "Default follows your GPU: DLSS Quality on NVIDIA RTX, FSR 4 native where supported, otherwise FSR 3 native. Quality and Balanced trade sharpness for speed. SMAA and SSAA have no ghosting but cost more; pick SSAA before starting VR. Game TAA leaves ghost trails in VR.";
    IReadOnlyList<Feature> features = Array.Empty<Feature>();
    string? featuresError; bool loadingFeatures;
    Prefs prefs = new();

    // tools
    readonly TextBox custom = new();
    readonly ArtButton[] cmdButtons, toolButtons;
    readonly ArtButton uninstallProxy = new("Uninstall proxy", Look.Secondary);
    // updates
    readonly RichTextBox notes = new();
    readonly ArtButton updateNow = new("Update now", Look.Primary), openRelease = new("Open release page", Look.Secondary), checkUpdates = new("Check again", Look.Secondary);
    Release? latest; bool updateAvailable, updBusy;
    string updTitle = "Updates", updDetail = ""; Color updColor = Ui.Dim;

    readonly ArtButton send = new("Send", Look.Secondary), result = new("Show result", Look.Secondary), selftest = new("Run self-test", Look.Secondary);

    public MainForm(Env e, int startPage, string? shot, bool exitAfter, bool plainStyle, string? guidePage = null, string? guideCharacter = null)
    {
        env = e; page = startPage; shotFile = shot; exitAfterShot = exitAfter; noArt = plainStyle;
        Text = $"Dishonored 2 VR Launcher  (launcher {Updates.LauncherVersion}, mod v{Updates.LocalVersion})"; BackColor = Ui.Ink; ForeColor = Ui.Text;
        AutoScaleMode = AutoScaleMode.None;  // layout and fonts scale by DeviceDpi in DoLayout / Ui.Font
        DoubleBuffered = true; StartPosition = FormStartPosition.Manual;
        try { Icon = Icon.ExtractAssociatedIcon(Environment.ProcessPath!); } catch (Exception) { }  // the exe icon (launcher.ico) in the title bar and taskbar
        LoadArt();

        for (int i = 0; i < nav.Length; i++) { int idx = i; nav[i].Click += (_, _) => ShowPage(NavPages[idx] == PPlay && playDoto ? POutsider : NavPages[idx]); Controls.Add(nav[i]); }
        importArt.Click += async (_, _) => await ImportArt(); Controls.Add(importArt);
        gameD2.Click += (_, _) => { playDoto = false; ShowPage(PPlay); };
        gameDoto.Click += (_, _) => { playDoto = true; ShowPage(POutsider); };
        Controls.Add(gameD2); Controls.Add(gameDoto);
        playDoto = startPage == POutsider;
        foreach (var p in pages) { p.Visible = false; Controls.Add(p); }

        // ---- Play page
        var pp = pages[0];
        launch.Click += async (_, _) => await LaunchVr();
        stop.Click += async (_, _) => await StopVr(); stop.Enabled = false;
        recheck.Click += async (_, _) => await RefreshChecks();
        tabSetup.Click += (_, _) => ShowLog(false); tabLog.Click += (_, _) => ShowLog(true);
        StyleText(log); log.Visible = false;
        pp.Controls.AddRange(new Control[] { launch, stop, recheck, tabSetup, tabLog, log });
        pp.Painter = PaintPlay;
        tabSetup.Selected = true;

        // ---- Outsider page (Dishonored: Death of the Outsider; proxy-only launch, own mod home)
        var op = pages[POutsider];
        dLaunch.Click += async (_, _) => await LaunchDoto();
        dStop.Click += async (_, _) => await StopDoto(); dStop.Enabled = false;
        dRecheck.Click += async (_, _) => await RefreshDotoChecks();
        dUninstall.Click += (_, _) => UninstallDotoProxy();
        dTabSetup.Click += (_, _) => ShowDotoLog(false); dTabLog.Click += (_, _) => ShowDotoLog(true);
        dShare.Toggled += (_, _) => SetShareSettings(dShare.Checked);
        StyleText(dLog); dLog.Visible = false;
        op.Controls.AddRange(new Control[] { dLaunch, dStop, dRecheck, dShare, dTabSetup, dTabLog, dUninstall, dLog });
        op.Painter = PaintOutsider;
        dTabSetup.Selected = true;

        // ---- Settings page
        res = new Option("Resolution", "Render scale per eye, 0.50 to 2.00. Higher is sharper but heavier on the GPU.")
        { IsSlider = true, Min = 50, Max = 200, Step = 5, Page = 25, Format = v => (v / 100.0).ToString("0.00", CultureInfo.InvariantCulture) + "x" };
        aa = new Option("Anti-aliasing", AaHelp, AaBase);
        RefreshDlssChoices();
        // build\dlss-preset (src/dlss_eye_upscaler.hpp): the NGX model for DLAA and DLSS Quality, used only while a DLSS mode is selected
        dlssModel = new Option("DLSS model", "Transformer (preset K) is NVIDIA's newer model: sharper, most of all in the distance. CNN (preset E) is the older one: about 0.8 ms per eye faster, softer and with more shimmer far away. Applies the next time VR starts.",
            ("Transformer (default)", "K"), ("CNN (faster)", "E")) { Active = () => Val<int>(aa) is 7 or 8 };
        perf = new Option("Performance mode", PerfHelp, ("Off", 0), ("On (AFW)", 2));  // v1575 (user: "remove the built-in warp from the launcher, AFW the option"): the saved renderer is 2 = AFW (PR #7); alternate-eye through the Features path, written on Save
        spacewarp = new Option("Spacewarp", SpacewarpHelp, ("Off", 0), ("Auto", 1), ("Always (half rate)", 2));  // build\spacewarp: none / empty / "always", written on Save
        sharp = new Option("Sharpening", "Contrast-adaptive sharpening after upscaling.", ("Off", 0.0), ("Low", .25), ("Medium", .5), ("High", .75), ("Max", 1.0));
        hud = new Option("HUD size", "How large the game HUD is drawn around the centre of your view.", ("55% (centre)", 55), ("65% (default)", 65), ("75%", 75), ("85%", 85), ("100% (game layout)", 100), ("125%", 125), ("150%", 150), ("200%", 200));
        mirror = new Option("Monitor view", "What the desktop window mirrors while you play in VR.", ("Right eye", 0), ("Left eye", 1), ("Both eyes", 2), ("Off (fastest)", 3));
        hint = new Option("Controls hint", "Shows the controller guide image in VR.", ("Off", 0), ("On", 1));
        crosshair = new Option("Crosshair", "Shows the game's crosshair where your gun or power aims. Off hides it.", ("On (default)", 1), ("Off", 0));
        recenter = new Option("Recenter on scripted moments", "When the game turns or moves you in a scripted moment, re-aim the view so you keep facing the action. Off leaves the view where you were.", ("On (default)", 1), ("Off", 0));
        cutscenes = new Option("Cutscenes", "VR comfort plays cutscenes around you with comfort limits on camera motion. VR full follows the camera exactly. Theater shows them on a flat screen in front of you.", ("VR comfort (default)", "vr_comfort"), ("VR full", "vr_full"), ("Theater", "theater"));
        turn = new Option("Turning", "Right stick turning style. Snap is the comfort-friendly choice.", ("Native (game default)", 0), ("Snap turn", 1), ("Smooth turn", 2));
        snap = new Option("Snap angle", "Degrees per snap step (used by Snap turn).", ("30 degrees", 30.0), ("45 degrees", 45.0), ("90 degrees", 90.0)) { Active = () => Equals(Val<int>(turn), 1) };
        smooth = new Option("Smooth speed", "Turn speed for Smooth turn.", ("45 deg/s (slow)", 45.0), ("90 deg/s", 90.0), ("120 deg/s (fast)", 120.0)) { Active = () => Equals(Val<int>(turn), 2) };
        options.Rows.AddRange(new object[] { "DISPLAY", res, aa, dlssModel, perf, spacewarp, sharp, hud, mirror, hint, crosshair, "TURNING", turn, snap, smooth, "CUTSCENES", recenter, cutscenes });
        options.Selected = 1;
        options.SelectionChanged += () => { if (options.Current is { } cur) ShowDetail(cur); };
        options.ValueChanged += OnOptionValueChanged;  // v1440: Spacewarp vs performance mode, Spacewarp's anti-aliasing
        save.Click += (_, _) => SaveSettings(); reload.Click += (_, _) => LoadSettings();
        try
        {
            using var fs = typeof(Features).Assembly.GetManifestResourceStream("features.json")!;
            features = Features.Load(fs);
        }
        catch (Exception ex) { featuresError = "Features list unavailable: " + ex.Message; }
        foreach (var f in features.Where(f => !f.MainSettings))
        {
            bool isLog = f.Group == "logs";  // the Logs page: few rows, each with its whole help in the row
            var row = new ArtCheck(f.Label, f.Help) { Compact = !isLog }; var feat = f; featRows.Add((f, row));
            row.Toggled += (_, _) => { if (!loadingFeatures) SetFeature(feat, row); };
            if (isLog) { logList.Add(row); continue; }
            row.MouseEnter += (_, _) => ShowDetail(feat); row.GotFocus += (_, _) => ShowDetail(feat); row.Toggled += (_, _) => ShowDetail(feat, true);
            featList.Add(row);
        }
        restore.Enabled = featuresError == null;
        restore.Click += (_, _) => RestoreFeatureDefaults();
        dlssButton.Click += (_, _) => PickDlssProvider();
        for (int i = 0; i < tabs.Length; i++) { int idx = i; tabs[i].Click += (_, _) => ShowTab(idx); }
        find.BorderStyle = BorderStyle.None; find.BackColor = Ui.PaneFill; find.ForeColor = Ui.Text; find.PlaceholderText = "Search all features";
        find.AccessibleName = "Search all features"; find.TextChanged += (_, _) => ApplyView();
        foreach (var (box, pg, lay) in new[] { (detail, PSettings, (Action)LayoutSettings), (featDetail, PFeatures, LayoutFeatures) })
        {   // the plate behind a description is as high as its text
            StyleText(box); box.TabStop = false; box.AccessibleName = "Description";
            box.ContentsResized += (_, e) => { if (box.Tag is int h && h == e.NewRectangle.Height) return; box.Tag = e.NewRectangle.Height; lay(); pages[pg].Invalidate(true); };
        }
        pages[PSettings].Controls.AddRange(new Control[] { options, detail, save, reload, dlssButton });
        pages[PSettings].Painter = PaintSettings;
        pages[PFeatures].Controls.AddRange(tabs);
        pages[PFeatures].Controls.AddRange(new Control[] { find, featList, featDetail, restore });
        pages[PFeatures].Painter = g => TextRenderer.DrawText(g, featMsg, Ui.Font(pages[PFeatures], 9.5f, FontStyle.Regular, Ui.Sans), featMsgRect, featMsgColor, MsgFlags | TextFormatFlags.VerticalCenter | TextFormatFlags.EndEllipsis);
        if (options.Current is { } first) ShowDetail(first);
        ApplyView();

        // ---- Logs page: every logging switch, where the logs are and how big, and the buttons to open, zip and delete them
        openLogs.Click += (_, _) => Open(env.Art);
        zipLogs.Click += async (_, _) => await ZipLogs();
        deleteLogs.Click += (_, _) => DeleteLogs();
        logList.AccessibleName = "Logging switches";
        pages[PLogs].Controls.AddRange(new Control[] { logList, openLogs, zipLogs, deleteLogs });
        pages[PLogs].Painter = PaintLogs;

        // ---- Tools page
        ArtButton Cmd(string label, string text) { var b = new ArtButton(label, Look.Secondary); b.Click += (_, _) => SendCommand(text); return b; }
        cmdButtons = new[] { Cmd("Unlock (runes, coins, items)", "unlock"), Cmd("God mode on", "cvar ark_god_player 1"), Cmd("God mode off", "cvar ark_god_player 0"),
            Cmd("UI dump on", "uidump on"), Cmd("UI dump off", "uidump off") };
        custom.BorderStyle = BorderStyle.None; custom.BackColor = Ui.PaneFill; custom.ForeColor = Ui.Text; custom.PlaceholderText = "cvar <name> <int>";
        send.Click += (_, _) => { if (custom.Text.Trim() != "") SendCommand(custom.Text.Trim()); };
        result.Click += (_, _) => ShowResult();
        selftest.Click += async (_, _) => await SelfTest(selftest);
        var openRoot = new ArtButton("Open mod folder", Look.Secondary); openRoot.Click += (_, _) => Open(env.Root);
        // The self-test is a repo Python tool: developer mode only.
        uninstallProxy.Click += (_, _) => UninstallProxy();
        toolButtons = env.Standalone ? new[] { uninstallProxy, openRoot } : new[] { uninstallProxy, selftest, openRoot };  // logs: the Logs page
        StyleText(toolOut);
        pages[PTools].Controls.AddRange(cmdButtons); pages[PTools].Controls.AddRange(new Control[] { custom, send, result }); pages[PTools].Controls.AddRange(toolButtons); pages[PTools].Controls.Add(toolOut);
        pages[PTools].Painter = PaintTools;
        using (var s = typeof(MainForm).Assembly.GetManifestResourceStream("home/VR-CONTROLS.md"))
            guide = new ControlsGuide(s == null ? "# VR controls and gestures\n\nThe guide is missing from this build." : new StreamReader(s).ReadToEnd(), env.P("artifacts", "game-art"), noArt);
        if (guidePage != null) guide.SelectPage(guidePage);
        if (guideCharacter != null) guide.SelectCharacter(guideCharacter);
        pages[PControls].Controls.Add(guide);

        // ---- Updates page
        StyleText(notes); notes.Text = "Release notes appear here after the check.";
        updateNow.Click += async (_, _) => await UpdateNow();
        openRelease.Click += (_, _) => Process.Start(new ProcessStartInfo(latest?.Url ?? Updates.LatestPage) { UseShellExecute = true });
        checkUpdates.Click += async (_, _) => await CheckForUpdates();
        pages[PUpdates].Controls.AddRange(new Control[] { updateNow, openRelease, checkUpdates, notes });
        pages[PUpdates].Painter = PaintUpdates;
        RefreshUpdButtons();

        poll.Tick += (_, _) => Tick(); poll.Start();
        Shown += async (_, _) =>
        {
            ShowPage(page);
            if (ReviewTab != null && Array.FindIndex(Tabs, t => t.Id.Equals(ReviewTab, StringComparison.OrdinalIgnoreCase)) is >= 0 and var rt) ShowTab(rt);
            if (ReviewFind != null) find.Text = ReviewFind;
            if (env.Standalone)
                try { env.Pinned = await Task.Run(() => ModHome.Install(env.Root)); }
                catch (Exception ex) { env.InstallError = ex.Message; Append(log, "Mod install failed: " + ex.Message, Ui.Bad); }
            else if (Environment.GetCommandLineArgs().Contains("--seed-features"))  // developer mode only on request: repo knob files are hand-kept
                try
                {
                    using var fs = typeof(Features).Assembly.GetManifestResourceStream("features.json")!;
                    Append(log, $"Features: {Features.Apply(env.P("build"), Features.Load(fs))} seeded", Ui.Text);
                }
                catch (Exception ex) { Append(log, "Features not applied: " + ex.Message, Ui.Bad); }
            if (shotFile == null && PoseRender.NoteHandMeshesMissing(env.P("artifacts", "game-art")) && Env.FindGameDir() is string handGame)
                try { await Task.Run(() => PoseRender.ExportNoteHandMeshes(handGame, env.P("artifacts", "game-art"))); }
                catch (Exception ex) { Append(log, "Note hand mesh import failed: " + ex.Message, Ui.Gold); }
            if (shotFile == null && Env.FindGameDir() is string propGame)  // prop hull -> render mesh database; never blocks the UI or the launch
                _ = Task.Run(() => { try { if (PropShapes.EnsureCurrent(propGame, PropShapes.DefaultPath) is string line) BeginInvoke(() => Append(log, line, Ui.Text)); } catch (Exception ex) { BeginInvoke(() => Append(log, "Prop shapes not built: " + ex.Message, Ui.Gold)); } });
            artState = Ui.Art.Present || noArt ? null : Env.FindGameDir() == null ? "needs Dishonored 2 installed" : "not imported yet";
            await RefreshChecks(); LoadSettings();
            // Review screenshots of the real home must not write a second one (DOTO's) unless --doto-home names a folder for it.
            await RefreshDotoChecks();
            dShare.SetSilently(ModHome.ShareSettingsOn(DotoEnv.Root));
            if (AutoLaunch != null) _ = AutoLaunch.IsD2 ? LaunchVr() : LaunchDoto();
            featList.Prewarm();
            try   // v1439: once per home, when Spacewarp is on (the default since then): what to switch off, and the anti-aliasing it needs
            {
                var marker = env.P("build", FrameGen.NoticeMarker);
                if (shotFile == null && File.Exists(env.P("build", "spacewarp")) && !File.Exists(marker))
                {
                    MessageBox.Show(this, FrameGen.NoticeText, "Spacewarp", MessageBoxButtons.OK, MessageBoxIcon.Information);
                    File.WriteAllText(marker, "");
                }
            }
            catch (Exception ex) { Append(log, "Spacewarp notice: " + ex.Message, Ui.Gold); }
            if (shotFile == null && !exitAfterShot) _ = AutoFindDlss();
            var updCheck = (shotFile == null && !exitAfterShot) || page == PUpdates ? CheckForUpdates() : Task.CompletedTask;  // review runs must not write a knob into a real mod home
            // First start (or art missing): import it from the user's own install; the calibration poses follow, and are
            // rendered alone when only they are missing. Review screenshots wait for it.
            // An install imported before the game crosshair (v671) or the holster slot icons (v1530) gets the whole import once more.
            var crosshairMissing = !noArt && Ui.Art.Present && Env.FindGameDir() != null && (!File.Exists(env.P("artifacts", "game-art", "crosshair_dot.rgba")) ||
                !File.Exists(env.P("artifacts", "game-art", "slot_gun_blueprint.rgba")));
            var import = artState == "not imported yet" || crosshairMissing ? ImportArt(false)
                : !noArt && Ui.Art.Present && Env.FindGameDir() != null && (PoseRender.Missing(env.P("artifacts", "game-art")) || GuideFigures.Missing(env.P("artifacts", "game-art"))) ? ImportArt(false, posesOnly: true)
                : Task.CompletedTask;
            if (shotFile == null) return;
            await import; await updCheck;
            await Task.Delay(600);
            try { SaveShot(shotFile); } catch (Exception ex) { Console.Error.WriteLine("Screenshot failed: " + ex.Message); }
            if (exitAfterShot) Close();
        };
        FormClosing += (_, ev) =>
        {
            if (AnyLaunching && MessageBox.Show("VR is running from this launcher. Closing it leaves VR running (reopen the launcher to stop it), " +
                "but this session's launch record and run archive will not be written.\nClose anyway?", Text, MessageBoxButtons.YesNo) != DialogResult.Yes) ev.Cancel = true;
        };
        FormClosed += (_, _) => { dlssCts?.Cancel(); dotoHero?.Dispose(); dotoLogo?.Dispose(); poll.Dispose(); Ui.Art.Dispose(); Ui.Backdrop?.Dispose(); Ui.Backdrop = null; };
    }

    // ---------- window, DPI, art
    int S(float v) => Ui.S(this, v);
    protected override bool ShowWithoutActivation => shotFile != null;  // review screenshots never take focus

    [DllImport("dwmapi.dll")] static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int value, int size);
    [DllImport("uxtheme.dll", CharSet = CharSet.Unicode)] static extern int SetWindowTheme(IntPtr hwnd, string app, string? idList);
    [DllImport("user32.dll")] static extern bool PrintWindow(IntPtr hwnd, IntPtr hdc, uint flags);

    protected override void OnHandleCreated(EventArgs e)
    {
        base.OnHandleCreated(e);
        int dark = 1, caption = Ui.Ink.B << 16 | Ui.Ink.G << 8 | Ui.Ink.R;
        DwmSetWindowAttribute(Handle, 20, ref dark, 4);     // DWMWA_USE_IMMERSIVE_DARK_MODE
        DwmSetWindowAttribute(Handle, 35, ref caption, 4);  // DWMWA_CAPTION_COLOR (Windows 11; ignored elsewhere)
    }

    protected override void OnLoad(EventArgs e)
    {
        base.OnLoad(e);
        var wa = Screen.FromPoint(Cursor.Position).WorkingArea;
        MinimumSize = SizeFromClientSize(new Size(Math.Min(S(980), wa.Width - S(40)), Math.Min(S(600), wa.Height - S(60))));
        var rs = ReviewSize?.Split('x') is { Length: 2 } xy && int.TryParse(xy[0], out var rw) && int.TryParse(xy[1], out var rh) ? new Size(rw, rh) : new Size(1280, 760);
        var want = SizeFromClientSize(new Size(S(rs.Width), S(rs.Height)));
        Size = new Size(Math.Min(want.Width, wa.Width), Math.Min(want.Height, wa.Height));
        Location = new Point(wa.X + (wa.Width - Width) / 2, wa.Y + (wa.Height - Height) / 2);
        DoLayout();
    }
    protected override void OnResize(EventArgs e) { base.OnResize(e); DoLayout(); }
    protected override void OnDpiChanged(DpiChangedEventArgs e) { base.OnDpiChanged(e); DoLayout(); }

    void LoadArt()
    {
        var old = Ui.Art;
        Ui.Art = noArt ? new GameArt() : new GameArt(env.P("artifacts", "game-art"));
        DropBackdrops();  // they were drawn from the old art
        ApplyArtIcon();
        old.Dispose();
        importArt.Visible = true;
        importArt.Text = Ui.Art.Present ? "Re-import game art" : "Import game art";
    }

    /// <summary>Imports the game's UI art from the user's install into artifacts\game-art (ArtImport, the port of tools\extract_game_art.py),
    /// then renders the calibration avatar poses next to it (PoseRender, the port of tools\render_calibration_poses.py).</summary>
    async Task ImportArt(bool openLog = true, bool posesOnly = false)
    {
        if (importing) return;
        var game = Env.FindGameDir();
        if (game == null) { artState = "needs Dishonored 2 installed"; await RefreshChecks(); return; }
        importing = true; importArt.Enabled = false;
        if (openLog) { ShowPage(0); ShowLog(true); }
        var dir = env.P("artifacts", "game-art");
        void Progress(string what, int done, int total) => BeginInvoke(() => { artState = $"{what} {done} of {total}..."; checks = env.RunChecks(artState); pages[0].Invalidate(); Invalidate(); });
        bool artOk = posesOnly;
        if (!posesOnly)
            try
            {
                Append(log, "Importing game art from " + game, Ui.Teal);
                int n = await Task.Run(() => ArtImport.Run(game, dir, l => Append(log, l), (d, t) => Progress("importing", d, t)));
                Append(log, $"Art import finished: {n} of {ArtImport.Count} images.", n == ArtImport.Count ? Ui.Good : Ui.Gold);
                artState = null; artOk = true;
            }
            catch (Exception ex) { Append(log, "Art import failed: " + ex.Message, Ui.Bad); artState = "import failed (see Launch log)"; }
        if (artOk)
        {
            try
            {
                Append(log, "Rendering the calibration poses from " + game, Ui.Teal);
                await Task.Run(() => PoseRender.Run(game, dir, l => Append(log, l), (d, t) => Progress("rendering poses", d, t)));
            }
            catch (Exception ex) { Append(log, "Calibration poses failed: " + ex.Message + " (VR shows the painted portrait instead)", Ui.Gold); }
            try
            {
                Append(log, "Rendering the illustrated controls from " + game, Ui.Teal);
                await Task.Run(() => PoseRender.RunGuideFigures(game, dir, l => Append(log, l), (d, t) => Progress("rendering guide", d, t)));
            }
            catch (Exception ex) { Append(log, "Guide figures failed: " + ex.Message + " (the guide shows alternative text)", Ui.Gold); }
            artState = null;
        }
        importing = false; importArt.Enabled = true;
        LoadArt(); guide.ReloadArt(); DoLayout();
        if (Ui.Art.Present) artState = null;
        await RefreshChecks();
    }

    void SaveShot(string file)
    {
        using var bmp = new Bitmap(ClientSize.Width, ClientSize.Height, PixelFormat.Format32bppRgb);
        using (var g = Graphics.FromImage(bmp))
        {
            var hdc = g.GetHdc();
            try { PrintWindow(Handle, hdc, 3); }  // PW_CLIENTONLY | PW_RENDERFULLCONTENT, as tools/session_recorder.py grab()
            finally { g.ReleaseHdc(hdc); }
        }
        var path = Path.GetFullPath(file);
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        bmp.Save(path, ImageFormat.Png);
    }

    // ---------- layout and backdrop (logical 96-dpi units through S())
    Rectangle LogoRect()
    {
        int w = Math.Min(S(400), ClientSize.Width * 34 / 100);
        return new Rectangle(S(40), S(30), w, w * 240 / 1472);
    }

    Rectangle PageRect(int p)
    {
        float wl = ClientSize.Width * 96f / DeviceDpi;
        float cw = p switch { PControls => Math.Min(1040, wl - 324), PPlay or POutsider => Math.Clamp(wl * .40f, 470, 520), PSettings or PLogs or PFeatures => Math.Clamp(wl - 300 - 40, 520, 980), _ => Math.Clamp(wl - 300 - 360, 520, 640) };
        return new Rectangle(S(300), S(176), S(cw), ClientSize.Height - S(176) - S(26));
    }

    void DoLayout()
    {
        if (!IsHandleCreated || ClientSize.Width < 50 || ClientSize.Height < 50) return;
        SuspendLayout();
        int pitch = Math.Min(S(50), (ClientSize.Height - S(176) - S(170)) / nav.Length);  // six entries clear the art-import block at the minimum height
        for (int i = 0; i < nav.Length; i++) { nav[i].Bounds = new Rectangle(S(40), S(176) + i * pitch, S(224), pitch - S(4)); nav[i].TabIndex = i; }
        gameD2.Bounds = new Rectangle(S(300), S(134), Math.Max(S(150), gameD2.Natural), S(32));
        gameDoto.Bounds = new Rectangle(gameD2.Right + S(10), S(134), Math.Max(S(190), gameDoto.Natural), S(32));
        importArt.Bounds = new Rectangle(S(44), ClientSize.Height - S(120), Math.Max(S(200), importArt.Natural), S(38)); importArt.TabIndex = 20;
        for (int i = 0; i < pages.Length; i++) { pages[i].Bounds = PageRect(i); pages[i].TabIndex = nav.Length + i; }
        var mono = Ui.Font(this, 9.5f, FontStyle.Regular, Ui.Mono);
        foreach (var t in new[] { log, toolOut, dLog }) if (!ReferenceEquals(t.Font, mono)) t.Font = mono;
        var sans = Ui.Font(this, 10.5f, FontStyle.Regular, Ui.Sans);
        if (!ReferenceEquals(custom.Font, sans)) custom.Font = sans;
        if (!ReferenceEquals(find.Font, sans)) find.Font = sans;
        if (!ReferenceEquals(notes.Font, sans)) notes.Font = sans;
        LayoutPlay(); LayoutOutsider(); LayoutSettings(); LayoutFeatures(); LayoutLogs(); LayoutTools(); LayoutGuide(); LayoutUpdates();
        ResumeLayout(false);
        RebuildBackdrop();
        Invalidate(true);
    }

    /// <summary>Places buttons left to right at their natural width, wrapping inside the page. Returns the y below the last row.</summary>
    int Flow(int x, int y, int width, int h, params ArtButton[] bs)
    {
        int cx = x;
        foreach (var b in bs)
        {
            int w = b.Natural;
            if (cx > x && cx + w > x + width) { cx = x; y += h + S(8); }
            b.Bounds = new Rectangle(cx, y, w, h); cx += w + S(10);
        }
        return y + h;
    }

    void LayoutPlay()
    {
        var p = pages[0]; int w = p.Width;
        launch.Bounds = new Rectangle(-S(6), S(92), Math.Max(S(212), launch.Natural), S(58));
        Flow(launch.Right + S(8), S(101), w - launch.Right - S(8), S(40), stop, recheck);
        Flow(0, S(176), w, S(30), tabSetup, tabLog);
        int tx = tabLog.Right + S(12);
        p.Sections.Clear(); p.Sections.Add(("", new Rectangle(tx, S(176), w - tx, S(30))));
        int top = S(216);
        p.Panes.Clear();
        if (showLog) p.Panes.Add(new Rectangle(0, top, w, p.Height - top));
        log.Bounds = new Rectangle(S(10), top + S(8), w - S(20), p.Height - top - S(16));
    }

    /// <summary>The rows on the left and a side column for their description on the right; in a narrow window the description is a strip under the rows.</summary>
    (Rectangle List, Rectangle Side, bool Wide) Split(int w, int top, int bottom)
    {
        bool wide = w >= S(620);
        if (!wide) return (Rectangle.FromLTRB(0, top, w, bottom - S(122)), Rectangle.FromLTRB(0, bottom - S(110), w, bottom), false);
        int listW = Math.Min(S(560), Math.Max(w * 58 / 100, Math.Min(S(400), w - S(236))));
        return (Rectangle.FromLTRB(0, top, listW, bottom), Rectangle.FromLTRB(listW + S(24), top, Math.Min(w, listW + S(24) + S(400)), bottom), true);
    }

    /// <summary>Places a description box in its column: the plate is as high as the text (the whole column when the text is longer; the box then scrolls).</summary>
    void PlaceDetail(ArtPanel p, RichTextBox box, Rectangle side, bool wide)
    {
        int need = (box.Tag is int h ? h : S(60)) + S(24);
        var pane = wide ? side with { Height = Math.Clamp(need, S(60), Math.Max(S(60), side.Height)) } : side;
        p.Panes.Add(pane); box.Bounds = Rectangle.Inflate(pane, -S(14), -S(11));
    }

    /// <summary>Settings: the main options with the selected one's whole description beside them, the message, then Save.</summary>
    void LayoutSettings()
    {
        var p = pages[PSettings]; int w = p.Width;
        if (!IsHandleCreated || w < 50) return;
        int sx = Math.Max(S(150), save.Natural) + S(2);
        int by = p.Height - S(54);
        save.Bounds = new Rectangle(-S(6), by, sx - S(2), S(54));
        Flow(sx, by + S(7), w - sx, S(40), reload, dlssButton);
        int mx = dlssButton.Right + S(18), top = by - S(12);
        if (w - mx >= S(300)) settingsMsgRect = new Rectangle(mx, by, Math.Min(w - mx, S(560)), S(54));  // beside the buttons, at a readable line length
        else
        {   // a narrow window: above the buttons, as high as its text
            int mh = settingsMsg == "" ? 0 : Math.Min(S(68), TextRenderer.MeasureText(settingsMsg, Ui.Font(p, 9.5f, FontStyle.Regular, Ui.Sans), new Size(w - S(4), 0), MsgFlags).Height);
            settingsMsgRect = new Rectangle(S(1), by - S(6) - mh, w - S(4), mh); top = settingsMsgRect.Top - S(10);
        }
        var (list, side, wide) = Split(w, 0, top);
        options.Bounds = list with { Height = Math.Min(options.IdealHeight, list.Height) };
        p.Panes.Clear(); PlaceDetail(p, detail, side with { Y = side.Y + (wide ? S(8) : 0) }, wide);
        if (detailDpi != DeviceDpi) { detailDpi = DeviceDpi; if (options.Current is { } cur) ShowDetail(cur, true); ShowDetail(featDetailOf, true); }  // the boxes' fonts are per DPI
    }

    /// <summary>Features: the group tabs, the group's switches with the pointed-at one's description (and the search box) beside them, then Restore defaults.</summary>
    void LayoutFeatures()
    {
        var p = pages[PFeatures]; int w = p.Width;
        if (!IsHandleCreated || w < 50) return;
        int top = Flow(0, 0, w, S(30), tabs) + S(10);
        int by = p.Height - S(40);
        restore.Bounds = new Rectangle(0, by, restore.Natural, S(40));
        featMsgRect = Rectangle.FromLTRB(restore.Right + S(16), by, Math.Min(w, restore.Right + S(16) + S(520)), p.Height);
        var (list, side, wide) = Split(w, top, by - S(12));
        p.Panes.Clear();
        var findBox = wide ? side with { Height = S(32) } : new Rectangle(0, top, w, S(32));
        p.Panes.Add(findBox);
        find.Bounds = new Rectangle(findBox.X + S(10), findBox.Y + (findBox.Height - find.PreferredHeight) / 2, findBox.Width - S(20), find.PreferredHeight);
        featList.Bounds = wide ? list : Rectangle.FromLTRB(0, findBox.Bottom + S(8), w, list.Bottom);
        featList.Relayout();
        PlaceDetail(p, featDetail, wide ? Rectangle.FromLTRB(side.X, findBox.Bottom + S(10), side.Right, side.Bottom) : side, wide);
    }

    const TextFormatFlags MsgFlags = TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix | TextFormatFlags.WordBreak;

    /// <summary>A row without a known group is listed under the last tab.</summary>
    string GroupOf(Feature f) => Tabs.Any(t => t.Id == f.Group) ? f.Group : Tabs[^1].Id;

    void ShowTab(int i) { tab = i; if (find.Text != "") find.Text = ""; else ApplyView(); featList.Shown.FirstOrDefault()?.Focus(); }

    /// <summary>Shows the switches of the current tab, or with a search typed the switches of every tab that match it.</summary>
    void ApplyView()
    {
        var q = find.Text.Trim(); bool searching = q != "";
        var group = featRows.ToDictionary(r => r.Row, r => GroupOf(r.F));
        featList.SetFilter(r => searching ? r.Label.Contains(q, StringComparison.OrdinalIgnoreCase) || r.Help.Contains(q, StringComparison.OrdinalIgnoreCase) : group[r] == Tabs[tab].Id);
        for (int i = 0; i < tabs.Length; i++) { tabs[i].Selected = !searching && i == tab; tabs[i].Invalidate(); }
        ShowDetail(featList.Shown.FirstOrDefault() is { } first ? featRows.First(r => r.Row == first).F : null);
        LayoutFeatures(); pages[PFeatures].Invalidate(true);
    }

    /// <summary>Fills a description box (Settings for an option, Features for a switch): the name, the whole help, and when the value applies.</summary>
    void ShowDetail(object? what, bool force = false)
    {
        var box = what is Option ? detail : featDetail;
        string name = "", help = "No switch matches the search. Options such as resolution and turning are on the Settings page.", foot = "";
        if (what is Option o)
        {
            name = o.Name; help = o == aa ? AaHelpNow() : o.Help;
            foot = o.Active() ? "Press Save to apply. It takes effect the next time VR starts." : "Not used with the choices above it.";
        }
        else
        {
            featDetailOf = what as Feature;
            if (featDetailOf is { } f)
            {
                name = f.Label; help = f.Help;
                foot = $"Now {(featRows.First(r => r.F == f).Row.Checked ? "on" : "off")}, {(f.Default ? "on" : "off")} by default. Saved at once; it takes effect the next time VR starts.";
            }
        }
        var text = name + "\n" + help + "\n" + foot;
        if (!force && text == (box.AccessibleDescription ?? "")) return;
        box.AccessibleDescription = text;
        void Part(string s, Color c, Font font) { box.SelectionStart = box.TextLength; box.SelectionColor = c; box.SelectionFont = font; box.AppendText(s); }
        box.Clear();
        var space = Ui.Font(this, 4.5f, FontStyle.Regular, Ui.Sans);  // a thin line between the three parts
        if (name != "") { Part(name + "\n", Ui.Text, Ui.Font(this, 15f)); Part("\n", Ui.Soft, space); }
        Part(help, Ui.Soft, Ui.Font(this, 10.5f, FontStyle.Regular, Ui.Sans));
        if (foot != "") { Part("\n", Ui.Soft, space); Part("\n" + foot, Ui.Dim, Ui.Font(this, 9.5f, FontStyle.Regular, Ui.Sans)); }
        box.Select(0, 0); box.ScrollToCaret();
    }

    // ---------- logs page
    IEnumerable<string> LogDirs => DotoEnv != null && Directory.Exists(DotoEnv.Art) ? new[] { env.Art, DotoEnv.Art } : new[] { env.Art };
    IEnumerable<(Feature F, ArtCheck Row)> LogRows => featRows.Where(r => r.F.Group == "logs");
    const string LogNote = "Your last 8 sessions' status files are always kept in artifacts\\sessions (small). Everything else is written only while a switch here is on. " +
        "Image captures are the large part: 8 MB or more each. Logs stay on this PC unless you send them.";

    /// <summary>The storage box: where the logs are, how much is there now, and what to expect. Draws when g is given; returns its height.</summary>
    int LogInfo(Graphics? g, Rectangle r)
    {
        var p = pages[PLogs]; int y = r.Y, w = r.Width;
        void Line(string s, Font f, Color c, int after)
        {
            int h = TextRenderer.MeasureText(s, f, new Size(w, 0), MsgFlags).Height;
            if (g != null) TextRenderer.DrawText(g, s, f, new Rectangle(r.X, y, w, h), c, MsgFlags);
            y += h + S(after);
        }
        var mono = Ui.Font(p, 9f, FontStyle.Regular, Ui.Mono); var sans = Ui.Font(p, 9.5f, FontStyle.Regular, Ui.Sans);
        foreach (var d in LogDirs) Line(Ui.Fit(d, mono, w), mono, Ui.Teal, 2);
        y += S(8);
        Line(logSizeLine, Ui.Font(p, 13f), Ui.Text, 2);
        if (logSizeParts != "") Line(logSizeParts, sans, Ui.Dim, 0);
        y += S(10);
        // a very low window leaves the note out rather than cut it mid-sentence
        if (g == null || y + TextRenderer.MeasureText(LogNote, sans, new Size(w, 0), MsgFlags).Height <= r.Bottom) Line(LogNote, sans, Ui.Soft, 0);
        return y - r.Y;
    }

    /// <summary>Headline and message, the buttons (as on the Updates page), then the switches with the storage box beside them
    /// (under them in a very narrow window).</summary>
    void LayoutLogs()
    {
        var p = pages[PLogs]; int w = p.Width;
        if (!IsHandleCreated || w < 50) return;
        int top = Flow(0, S(100), w, S(38), openLogs, zipLogs, deleteLogs) + S(16);
        bool wide = w >= S(620);
        int listW = wide ? Math.Min(S(600), w * 60 / 100) : w, dx = wide ? listW + S(16) : 0, dw = w - dx;
        int infoH = LogInfo(null, new Rectangle(0, 0, dw - S(24), 0)) + S(20);
        int sy = wide ? top : Math.Max(top + S(36) + S(110), p.Height - S(36) - infoH);
        p.Sections.Clear(); p.Panes.Clear();
        p.Sections.Add(("WHAT TO RECORD", new Rectangle(0, top, listW, S(28))));
        logList.Bounds = Rectangle.FromLTRB(0, top + S(36), listW, wide ? p.Height : sy - S(10));
        logList.Relayout();
        p.Sections.Add(("WHERE LOGS ARE KEPT", new Rectangle(dx, sy, dw, S(28))));
        var pane = new Rectangle(dx, sy + S(36), dw, Math.Max(S(40), Math.Min(infoH, p.Height - sy - S(36))));
        p.Panes.Add(pane); logInfoRect = Rectangle.Inflate(pane, -S(12), -S(10));
    }

    void PaintLogs(Graphics g)
    {
        var p = pages[PLogs];
        const TextFormatFlags np = TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix;
        bool on = LogRows.Any(r => r.Row.Checked);
        TextRenderer.DrawText(g, on ? "Logging is on" : "Logging is off", Ui.Font(p, 25f), new Point(0, -S(2)), on ? Ui.Gold : Ui.Good, np);
        var note = on ? "Recording costs frame time and disk space: switch it off again once the problem is recorded."
            : "Nothing is recorded while you play. To report a problem: switch on what to record, play until it happens, then zip the logs. A switch takes effect the next time VR starts.";
        TextRenderer.DrawText(g, logMsg != "" ? logMsg : note, Ui.Font(p, 10f, FontStyle.Regular, Ui.Sans), new Rectangle(S(1), S(44), Math.Min(p.Width - S(4), S(700)), S(52)),
            logMsg != "" ? logMsgColor : Ui.Dim, np | TextFormatFlags.WordBreak | TextFormatFlags.EndEllipsis);
        var clip = g.Clip; g.SetClip(logInfoRect);  // a very low window cuts the box's last lines rather than draw past it
        LogInfo(g, logInfoRect);
        g.Clip = clip;
    }

    void SetLogMsg(string text, Color c) { logMsg = text; logMsgColor = c; pages[PLogs].Invalidate(); }

    /// <summary>Measures what Delete all logs would remove (LogCleanup.Plan of each home), off the UI thread: a recorded home holds thousands of files.</summary>
    async Task RefreshLogSize()
    {
        var dirs = LogDirs.ToArray();
        try
        {
            var kinds = await Task.Run(() => dirs.SelectMany(d => LogCleanup.Plan(d).Select(i => (Kind: LogCleanup.Kind(d, i.Path), i.Bytes)))
                .GroupBy(i => i.Kind).Select(k => (Kind: k.Key, Bytes: k.Sum(i => i.Bytes), Files: k.Count())).OrderByDescending(k => k.Bytes).ToList());
            logSizeLine = kinds.Count == 0 ? "No logs on disk" : $"{LogCleanup.Size(kinds.Sum(k => k.Bytes))} on disk in {kinds.Sum(k => k.Files):N0} files";
            logSizeParts = string.Join(", ", kinds.Select(k => $"{k.Kind} {LogCleanup.Size(k.Bytes)}"));
        }
        catch (Exception ex) when (ex is IOException or UnauthorizedAccessException) { logSizeLine = "Size unknown"; logSizeParts = ex.Message; }
        if (IsDisposed) return;
        LayoutLogs(); pages[PLogs].Invalidate(true);
    }

    /// <summary>The DLAA/DLSS Quality rows exist only while an NVIDIA driver and the user's nvngx_dlss.dll are present; the option keeps the user's value.</summary>
    void RefreshDlssChoices()
    {
        var current = aa.Items.Count > 0 ? aa.Items[aa.Index].Val : 2;
        var offered = DlssProvider.Available(env.Root);
        // v1440 (user: "spacewarp should block non FSR and DLSS antialiasing"): while Spacewarp is on, only the modes it can use
        var swOnly = spacewarp != null && spacewarp.Items.Count > 0 && Val<int>(spacewarp) >= 1;
        aa.Items.Clear();
        foreach (var (t, v) in AaBase) if (!swOnly || FrameGen.SpacewarpAa((int)v)) aa.Items.Add(new Item(t, v));
        if (offered) foreach (var (t, v) in AaDlss) aa.Items.Add(new Item(t, v));
        if (!swOnly)
        {
            aa.Items.Add(new Item(AaSmaa.text, AaSmaa.val)); // v963: SMAA is a listed AA mode, not only an edge toggle
            aa.Items.Add(new Item(AaSmaaSsaa.text, AaSmaaSsaa.val)); // v973: one-click MSAA-equivalent supersample + SMAA
            aa.Items.Add(new Item(AaSmaaSsaa150.text, AaSmaaSsaa150.val)); // v975: more samples for thin distant geometry
        }
        if (swOnly && !(current is int c && FrameGen.SpacewarpAa(c)))
            current = FrameGen.SpacewarpDefaultAa(offered, Prefs.Fsr4Supported(env.P("artifacts", "aa-gpu-caps.txt")));
        aaHelpBase = offered ? AaHelp + " " + DlssProvider.Attribution : AaHelp; // the attribution the DLSS licence asks for, where the modes are offered
        RefreshAaNote();
        Select(aa, current, $"Mode {current}");
        options.Invalidate();
    }

    /// <summary>At start, only when no nvngx_dlss.dll resolves and an NVIDIA driver is present: look through the user's own Steam games (off the UI thread, 5 s budget) and record the best one. Manual picking still wins.</summary>
    CancellationTokenSource? dlssCts;
    async Task AutoFindDlss()
    {
        try
        {
            if (DlssProvider.Resolve(env.Root) != null || !DlssProvider.NvidiaDriverPresent()) return;
            var cts = dlssCts = new CancellationTokenSource(TimeSpan.FromSeconds(5));
            var found = await Task.Run(() => DlssFinder.FindAndConfigure(env.Root, DlssFinder.SteamRoot(), cts.Token));
            if (found == null || IsDisposed || Disposing || !IsHandleCreated) return;
            RefreshDlssChoices();
            if (prefs.AaChosen == 0) { var d = LoadWithDefaultAa(); ApplyToForm(d, prefs); prefs = d; } // the found DLSS makes DLSS Quality the default (v1398; DLAA before)
            SetSettingsMsg($"DLSS found in {found.Source["auto: ".Length..]}: {found.Path}. {DlssProvider.Attribution} Applies the next time VR starts.", Ui.Good);
        }
        catch (Exception) { }  // best effort: manual picking stays available
    }


    void PickDlssProvider()
    {
        try
        {
            using var dialog = new OpenFileDialog { Title = DlssProvider.Prompt, Filter = DlssProvider.DllName + "|" + DlssProvider.DllName, FileName = DlssProvider.DllName, CheckFileExists = true };
            if (dialog.ShowDialog(this) != DialogResult.OK) return;
            var found = DlssProvider.Configure(env.Root, dialog.FileName);
            RefreshDlssChoices();
            if (prefs.AaChosen == 0) { var d = LoadWithDefaultAa(); ApplyToForm(d, prefs); prefs = d; }
            SetSettingsMsg($"DLSS provider recorded: {found.Path}. {DlssProvider.Attribution} Applies the next time VR starts.", Ui.Good);
        }
        catch (Exception ex) { SetSettingsMsg("DLSS provider not changed: " + ex.Message, Ui.Bad); }
    }

    void LayoutTools()
    {
        var p = pages[PTools]; int w = p.Width, y = 0;
        p.Sections.Clear(); p.Panes.Clear();
        p.Sections.Add(("TEST COMMANDS", new Rectangle(0, y, w, S(28)))); y += S(56);
        y = Flow(0, y, w, S(38), cmdButtons) + S(10);
        var box = new Rectangle(0, y, Math.Min(S(260), w / 2), S(38));
        p.Panes.Add(box);
        custom.Bounds = new Rectangle(box.X + S(10), box.Y + (box.Height - custom.PreferredHeight) / 2, box.Width - S(20), custom.PreferredHeight);
        y = Flow(box.Right + S(10), y, w - box.Right - S(10), S(38), send, result) + S(18);
        p.Sections.Add(("MAINTENANCE", new Rectangle(0, y, w, S(28)))); y += S(36);
        y = Flow(0, y, w, S(38), toolButtons) + S(18);
        p.Sections.Add(("OUTPUT", new Rectangle(0, y, w, S(28)))); y += S(36);
        var pane = new Rectangle(0, y, w, Math.Max(S(60), p.Height - y));
        p.Panes.Add(pane);
        toolOut.Bounds = Rectangle.Inflate(pane, -S(10), -S(8));
    }

    /// <summary>Renders the static window background for the current page: hero art, ink veil, paper grain, vignette, logo.</summary>
    // The backdrop depends only on the page's hero art, the window size, DPI and the content edge; rendering it costs
    // 110-140 ms (high-quality scaling + full-window texture), so page switches reuse a cached copy.
    readonly Dictionary<(int hero, int w, int h, int dpi, int cr), Bitmap> backdrops = new();

    /// <summary>Drops the cached backdrops (new art, or too many sizes); the one on screen stays alive until replaced.</summary>
    void DropBackdrops()
    {
        foreach (var b in backdrops.Values) if (b != Ui.Backdrop) b.Dispose();
        backdrops.Clear();
    }

    [DllImport("user32.dll")] static extern bool DestroyIcon(IntPtr h);
    IntPtr artIcon;

    /// <summary>Window and taskbar icon: a round badge cut from the split mask/face key art imported from the player's own install
    /// (the exe carries only an original fallback icon, it never ships game art). No key art = the exe icon stays.</summary>
    void ApplyArtIcon()
    {
        if (Ui.Art["key_art"] is not Bitmap art) return;
        try
        {
            const int N = 256, rim = 13, face = 17;
            using var bmp = new Bitmap(N, N, PixelFormat.Format32bppArgb);
            using (var g = Graphics.FromImage(bmp))
            {
                Ui.Quality(g);
                using (var ring = new LinearGradientBrush(new Rectangle(0, 0, N, N), Color.FromArgb(200, 204, 208), Color.FromArgb(46, 50, 54), 90f))
                    g.FillEllipse(ring, 2, 2, N - 4, N - 4);
                using (var inner = new SolidBrush(Color.FromArgb(20, 22, 24))) g.FillEllipse(inner, rim, rim, N - 2 * rim, N - 2 * rim);
                using (var clip = new GraphicsPath())
                {
                    clip.AddEllipse(face, face, N - 2 * face, N - 2 * face); g.SetClip(clip);
                    float k = art.Width / 1920f;  // the split sits at x 960; mask and face span y ~210-690 of the 1920x1080 loading screen
                    var src = new RectangleF(720 * k, 210 * k, 480 * k, 480 * k);
                    const float b = 1.35f;  // the art is very dark at icon size
                    using var ia = new ImageAttributes();
                    ia.SetColorMatrix(new ColorMatrix(new[] { new[] { b, 0f, 0, 0, 0 }, new[] { 0f, b, 0, 0, 0 }, new[] { 0f, 0, b, 0, 0 }, new[] { 0f, 0, 0, 1, 0 }, new[] { 0f, 0, 0, 0, 1 } }));
                    g.DrawImage(art, new Rectangle(face, face, N - 2 * face, N - 2 * face), src.X, src.Y, src.Width, src.Height, GraphicsUnit.Pixel, ia);
                    g.ResetClip();
                }
                using var teal = new Pen(Color.FromArgb(110, 200, 210), 2f);
                g.DrawEllipse(teal, face - 2, face - 2, N - 2 * face + 4, N - 2 * face + 4);
            }
            var h = bmp.GetHicon();
            Icon = Icon.FromHandle(h);
            if (artIcon != IntPtr.Zero) DestroyIcon(artIcon);
            artIcon = h;
        }
        catch (Exception) { }  // a bad art file leaves the exe icon
    }

    void RebuildBackdrop()
    {
        var key = (page switch { PPlay => 0, POutsider => 1, PSettings => 2, _ => 3 }, ClientSize.Width, ClientSize.Height, DeviceDpi, pages[page].Right);
        if (!backdrops.TryGetValue(key, out var bmp))
        {
            if (backdrops.Count >= 6) DropBackdrops();  // a resize drag makes a new size per step
            bmp = RenderBackdrop();
            backdrops[key] = bmp;
        }
        var old = Ui.Backdrop; Ui.Backdrop = bmp; Ui.BackdropOwner = this;
        if (old != null && old != bmp && !backdrops.ContainsValue(old)) old.Dispose();
    }

    /// <summary>Death of the Outsider art from Steam's library cache (appcache\librarycache\&lt;appid&gt;\library_hero.jpg, logo.png; the older flat layout
    /// &lt;appid&gt;_library_hero.jpg too). Null when Steam or the file is missing: the page then falls back to the plain dark background and the D2 logo.</summary>
    Bitmap? dotoHero, dotoLogo; bool dotoArtLoaded;
    Bitmap? DotoHero { get { LoadDotoArt(); return dotoHero; } }
    Bitmap? DotoLogo { get { LoadDotoArt(); return dotoLogo; } }
    void LoadDotoArt()
    {
        if (dotoArtLoaded) return;
        dotoArtLoaded = true;
        if (noArt) return;
        Bitmap? Load(params string[] names)
        {
            try
            {
                var steam = DlssFinder.SteamRoot(); if (steam == null) return null;
                var cache = Path.Combine(steam, "appcache", "librarycache"); var id = Doto.SteamAppId.ToString();
                foreach (var n in names)
                    foreach (var f in new[] { Path.Combine(cache, id, n), Path.Combine(cache, id + "_" + n) })
                        if (File.Exists(f))
                        {
                            using var src = new Bitmap(f);
                            var b = new Bitmap(src.Width, src.Height, PixelFormat.Format32bppPArgb);
                            using var g = Graphics.FromImage(b); g.CompositingMode = CompositingMode.SourceCopy; g.DrawImage(src, 0, 0, src.Width, src.Height);
                            return b;
                        }
            }
            catch (Exception) { }
            return null;
        }
        dotoHero = Load("library_hero.jpg", "header.jpg");
        dotoLogo = Load("logo.png");
    }

    Bitmap RenderBackdrop()
    {
        int W = ClientSize.Width, H = ClientSize.Height;
        var bmp = new Bitmap(W, H, PixelFormat.Format32bppPArgb);
        using (var g = Graphics.FromImage(bmp))
        {
            Ui.Quality(g); g.Clear(Ui.Ink);
            var art = Ui.Art; float k = DeviceDpi / 96f; int cr = pages[page].Right;
            var hero = page == POutsider ? DotoHero : art[page switch { PPlay => "key_art", PSettings => "portrait_emily", _ => "portrait_corvo" }];
            if (page == POutsider && hero != null)
            {   // Steam's wide library hero: cover the window height, centred right of the content, the ink veil below fades it into the menu
                float s = H * 1.0f / hero.Height, w = hero.Width * s;
                float fx = Math.Max(W * .7f, cr + 40 * k);
                g.DrawImage(hero, new RectangleF(fx - w / 2, 0, w, H));
            }
            else if (hero != null)
            {
                if (page is PPlay)
                {   // split mask/face key art: keep the whole head right of the content, clipped to the window
                    float s = H * 1.08f / hero.Height, w = hero.Width * s, half = 250 * s;
                    float fx = Math.Min(Math.Max(W * .74f, cr + half + 20 * k), W - half - 10 * k);
                    Ui.Image(g, hero, new RectangleF(fx - w / 2, (H - hero.Height * s) * .35f, w, hero.Height * s));
                }
                else
                {   // painted pause-menu portrait, anchored bottom right as in the game's pause menu
                    float h = H * .92f, w = h * hero.Width / hero.Height;
                    Ui.Image(g, hero, new RectangleF(Math.Max(W - w * .88f, cr - w * .03f), H - h, w, h), .92f);
                }
            }
            else
            {
                using var glow = new LinearGradientBrush(new Rectangle(0, 0, W, H), Ui.Ink, Color.FromArgb(28, 23, 28), 20f);
                g.FillRectangle(glow, 0, 0, W, H);
            }
            // ink veil: solid behind the menu, fading into the art
            float x0 = cr - 50 * k, x1 = cr + 190 * k;
            using (var solid = new SolidBrush(Ui.Ink)) g.FillRectangle(solid, 0, 0, x0, H);
            using (var veil = new LinearGradientBrush(new PointF(x0 - 1, 0), new PointF(x1, 0), Ui.Ink, Color.FromArgb(0, Ui.Ink)))
            {
                veil.Blend = new Blend { Factors = new[] { 0f, .45f, .82f, 1f }, Positions = new[] { 0f, .3f, .65f, 1f } };
                g.FillRectangle(veil, x0 - 1, 0, x1 - x0 + 1, H);
            }
            using (var low = new LinearGradientBrush(new PointF(0, H - 170 * k), new PointF(0, H + 1), Color.FromArgb(0, Ui.Ink), Color.FromArgb(215, Ui.Ink)))
                g.FillRectangle(low, 0, H - 170 * k, W, 170 * k + 1);
            if (art["paper_texture"] is Bitmap paper)
            {
                using var ia = Ui.Attr(.6f, Color.FromArgb(84, 74, 68));  // neutral warm grain
                using var tb = new TextureBrush(paper, new Rectangle(0, 0, paper.Width, paper.Height), ia);
                tb.ScaleTransform(k, k);
                g.FillRectangle(tb, 0, 0, W, H);
            }
            Ui.Image(g, art["menu_vignette"], new RectangleF(0, 0, W, H));
            if (page == POutsider && DotoLogo is Bitmap dl)
            {   // Steam's logo, fitted into the logo slot with its own aspect ratio
                var lr = LogoRect(); float f = Math.Min((float)lr.Width / dl.Width, (float)lr.Height * 1.6f / dl.Height);
                Ui.Image(g, dl, new RectangleF(lr.X, lr.Y, dl.Width * f, dl.Height * f));
            }
            else Ui.Image(g, art["logo"], LogoRect());
        }
        return bmp;
    }

    protected override void OnPaintBackground(PaintEventArgs e) => Ui.PaintBackdrop(this, e.Graphics);
    protected override void OnPaint(PaintEventArgs e)
    {
        var g = e.Graphics; var logo = LogoRect(); float k = DeviceDpi / 96f;
        if (Ui.Art["logo"] == null) Ui.Spaced(g, "DISHONORED 2", Ui.Font(this, 25f), Ui.Text, logo.X, logo.Y + S(4), 5 * k);
        Ui.Spaced(g, "VIRTUAL  REALITY", Ui.Font(this, 9.5f), Ui.Soft, logo.X + S(8), logo.Bottom + S(10), 5.5f * k);
        var small = Ui.Font(this, 8.5f, FontStyle.Regular, Ui.Sans);
        const TextFormatFlags wrap = TextFormatFlags.WordBreak | TextFormatFlags.NoPadding;
        TextRenderer.DrawText(g, "Never sends global input.\nThe game keeps focus.", small, new Rectangle(S(46), ClientSize.Height - S(58), S(230), S(40)), Ui.Faint, wrap);
        if (importArt.Visible)
            TextRenderer.DrawText(g, importing ? "Importing art from your Dishonored 2 install: " + artState : Ui.Art.Present ? "Game art and illustrated controls are ready." : "Import art from your Dishonored 2 install for the full look.", small, new Rectangle(S(46), importArt.Top - S(40), S(220), S(36)), Ui.Dim, wrap);
    }

    // ---------- helpers
    static void StyleText(TextBoxBase r)
    {
        r.BackColor = Ui.PaneFill; r.ForeColor = Ui.Text; r.BorderStyle = BorderStyle.None; r.ReadOnly = true; r.HideSelection = false;
        if (r is RichTextBox rt) rt.DetectUrls = false;
        r.HandleCreated += (_, _) => SetWindowTheme(r.Handle, "DarkMode_Explorer", null);  // dark scrollbars
    }

    /// <summary>Native, scrollable illustrated lessons from the embedded controls document.</summary>
    void LayoutGuide()
    {
        var p = pages[PControls]; p.Panes.Clear();
        p.Panes.Add(new Rectangle(0, 0, p.Width, p.Height));
        guide.Bounds = new Rectangle(0, 0, p.Width, p.Height);
    }

    void ShowPage(int i)
    {
        page = i;
        bool play = i is PPlay or POutsider; if (play) playDoto = i == POutsider;
        for (int k = 0; k < pages.Length; k++) pages[k].Visible = k == i;
        for (int k = 0; k < nav.Length; k++) { nav[k].Selected = NavPages[k] == i || (play && NavPages[k] == PPlay); nav[k].Invalidate(); }
        gameD2.Visible = gameDoto.Visible = play; gameD2.Selected = play && !playDoto; gameDoto.Selected = play && playDoto;
        gameD2.Invalidate(); gameDoto.Invalidate();
        RebuildBackdrop(); Invalidate(true);
        if (i == PSettings) LoadSettings();
        if (i == PFeatures) LoadFeatures(keepPerf: true);
        if (i == PLogs) { logMsg = ""; LoadFeatures(keepPerf: true); _ = RefreshLogSize(); }
    }

    // ---------- updates
    void LayoutUpdates()
    {
        var p = pages[PUpdates]; int w = p.Width;
        int top = Flow(0, S(96), w, S(40), updateNow, openRelease, checkUpdates) + S(20);
        p.Panes.Clear(); p.Panes.Add(new Rectangle(0, top, w, p.Height - top));
        notes.Bounds = new Rectangle(S(10), top + S(8), w - S(20), p.Height - top - S(16));
    }

    void PaintUpdates(Graphics g)
    {
        var p = pages[PUpdates];
        const TextFormatFlags np = TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix;
        TextRenderer.DrawText(g, updTitle, Ui.Font(p, 25f), new Point(0, -S(2)), updColor, np);
        TextRenderer.DrawText(g, updDetail, Ui.Font(p, 10f, FontStyle.Regular, Ui.Sans), new Rectangle(S(1), S(44), p.Width - S(4), S(46)), Ui.Dim, np | TextFormatFlags.WordBreak);
    }

    void SetUpd(string title, Color c, string detail) { updTitle = title; updColor = c; updDetail = detail; pages[PUpdates].Invalidate(); }

    void RefreshUpdButtons()
    {
        updateNow.Enabled = updateAvailable && !updBusy && env.Standalone && !AnyLaunching;
        checkUpdates.Enabled = !updBusy;
        nav[NavUpdates].Text = updateAvailable ? "New update" : "Updates"; nav[NavUpdates].Invalidate();
    }

    async Task CheckForUpdates()
    {
        if (updBusy) return;
        updBusy = true; RefreshUpdButtons(); SetUpd("Checking", Ui.Gold, "Asking GitHub for the latest release...");
        try
        {
            var (r, own) = await Task.Run(async () => (await Updates.Latest(), Updates.OwnSha256()));
            latest = r; notes.Text = r.Name + "\n\n" + r.Notes;
            int local = Updates.LocalVersion;
            updateAvailable = own != r.ExeSha256 && local <= r.Version;
            if (own == r.ExeSha256) SetUpd("Up to date", Ui.Good, $"This launcher is {r.Tag}, the latest release.");
            else if (!updateAvailable) SetUpd("Newer than the release", Ui.Teal, $"This launcher carries mod v{local}; the latest release is {r.Tag}.");
            else SetUpd("Update available", Ui.Gold, env.Standalone
                ? $"{r.Tag} is out (this launcher carries mod v{local}). Update now downloads it, checks its sha256 and restarts the launcher. Your settings and imported art are kept."
                : $"{r.Tag} is out. Developer mode runs from the repo: update with git, not here.");
        }
        catch (Exception ex) { SetUpd("Cannot check for updates", Ui.Bad, ex.Message); }
        finally { updBusy = false; RefreshUpdButtons(); }
    }

    async Task UpdateNow()
    {
        if (latest == null || updBusy) return;
        if (AnyLaunching) { SetUpd("Update waits", Ui.Gold, "VR is running from this launcher. Stop VR first, then update."); return; }
        updBusy = true; RefreshUpdButtons();
        try
        {
            var r = latest;
            await Updates.Install(r, new Progress<int>(pct => SetUpd("Updating", Ui.Gold, $"Downloading {r.Tag}: {pct}%")));
            SetUpd("Restarting", Ui.Good, $"{r.Tag} installed. Starting the new launcher...");
            Program.Single?.ReleaseMutex(); Program.Single?.Dispose(); Program.Single = null;  // older launchers check that the mutex exists, so close it too
            Process.Start(new ProcessStartInfo(Environment.ProcessPath!, "--updated --page updates") { UseShellExecute = false });
            Close();
        }
        catch (Exception ex) { SetUpd("Update failed", Ui.Bad, ex.Message + " The current launcher was kept."); updBusy = false; RefreshUpdButtons(); }
    }

    void ShowLog(bool on)
    {
        showLog = on; tabSetup.Selected = !on; tabLog.Selected = on; log.Visible = on;
        LayoutPlay(); pages[0].Invalidate(true);
    }

    void Append(RichTextBox box, string line, Color? c = null)
    {
        if (InvokeRequired) { BeginInvoke(() => Append(box, line, c)); return; }
        var col = c ?? (line.StartsWith("PASS") ? Ui.Good : line.StartsWith("FAIL") || line.Contains("Error", StringComparison.OrdinalIgnoreCase) || line.Contains("throw") ? Ui.Bad : Ui.Text);
        box.SelectionStart = box.TextLength; box.SelectionColor = col; box.AppendText(line + "\n"); box.ScrollToCaret();
    }

    void SetStatus(string s, Color c, string detail = "")
    {
        if (s == statusText && c == statusColor && detail == statusDetail) return;
        statusText = s; statusColor = c; statusDetail = detail;
        pages[0].Invalidate(new Rectangle(0, 0, pages[0].Width, S(92)));
    }

    void PaintPlay(Graphics g)
    {
        var p = pages[0];
        const TextFormatFlags np = TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix;
        TextRenderer.DrawText(g, statusText, Ui.Font(p, 25f), new Point(0, -S(2)), statusColor, np);
        TextRenderer.DrawText(g, statusDetail, Ui.Font(p, 10f, FontStyle.Regular, Ui.Sans), new Rectangle(S(1), S(44), p.Width - S(4), S(42)), Ui.Dim, np | TextFormatFlags.WordBreak);
        if (showLog) return;
        PaintCheckRows(g, p, checks, S(230));
    }

    /// <summary>The Setup checks list (diamond, name, detail, fix hint), shared by the Play and Outsider pages.</summary>
    void PaintCheckRows(Graphics g, ArtPanel p, List<Check> list, int y, float pad = 10)
    {
        const TextFormatFlags np = TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix;
        var name = Ui.Font(p, 12.5f); var det = Ui.Font(p, 9.5f, FontStyle.Regular, Ui.Sans); var fix = Ui.Font(p, 9f, FontStyle.Regular, Ui.Sans);
        int col = S(170), dw = p.Width - col;
        if (list.Count == 0) { TextRenderer.DrawText(g, "Checking your setup...", det, new Point(S(26), y), Ui.Dim, np); return; }
        foreach (var c in list)
        {
            bool usable = c.Fix.StartsWith("Usable");
            var mark = c.Ok ? (usable ? Ui.Gold : Ui.Good) : Ui.Bad;
            Ui.Diamond(g, S(8), y + name.Height / 2f, S(5.5f), mark, c.Ok);
            TextRenderer.DrawText(g, c.Name, name, new Rectangle(S(26), y, col - S(30), name.Height), Ui.Text, np | TextFormatFlags.EndEllipsis);
            TextRenderer.DrawText(g, Ui.Fit(c.Detail, det, dw), det, new Point(col, y + (name.Height - det.Height) / 2 + S(1)), c.Ok ? Ui.Soft : Ui.Bad, np);
            y += name.Height + S(6);
            if (!c.Ok || usable)
            {
                var r = new Rectangle(col, y - S(2), dw, 0);
                int h = TextRenderer.MeasureText(g, "Fix: " + c.Fix, fix, new Size(dw, 0), np | TextFormatFlags.WordBreak).Height;
                TextRenderer.DrawText(g, "Fix: " + c.Fix, fix, r with { Height = h }, Ui.Mix(mark, Ui.Dim, .45f), np | TextFormatFlags.WordBreak);
                y += h + S(4);
            }
            y += S(pad);
        }
    }

    // ---------- checks
    async Task RefreshChecks()
    {
        candidate = env.LatestCandidate(out _);
        checks = await Task.Run(() => env.RunChecks(artState));
        ready = env.Ready(candidate);
        pages[0].Invalidate();
        Tick();
    }

    bool Ready => ready;

    // ---------- launch / stop (Probe: the C# port of run_demo.ps1 -Launch -SkipPreflightWait, inject_probe.py and game_keys.py)
    async Task LaunchVr()
    {
        if (AnyLaunching || checking) return;
        checking = true; launch.Enabled = false; // a second click during the re-check must not start a second launch
        try { await RefreshChecks(); } // never trust a cached ready: the game may have been updated while the launcher sat open
        finally { checking = false; }
        if (!ready) { launch.Enabled = Ready; SetStatus("Cannot launch", Ui.Bad, "Fix the red items under Setup checks first."); return; }
        // v1741: the Settings rows only reach the knob files on Save, but Launch reads those files (build\spacewarp, alternate-eye,
        // performance mode). A row changed and not saved therefore started a different frame generation than the one on screen
        // (user 2026-12-13: Spacewarp selected, performance mode still on, so neither the spacewarp knob nor its exclusivity applied).
        SaveSettings();
        launching = true; stopping = false; launch.Enabled = false; stop.Enabled = true;
        log.Clear(); ShowLog(true);
        Append(log, $"Launching {candidate!.Dll} from {env.Root}", Ui.Teal);
        if (Features.DiagnosticsOn(FeatureBuild))  // plan 1.5: the logging costs frame time and causes hitches
            Append(log, Features.DiagnosticsWarning, Ui.Gold);
        {   // one frame generation at a time (launcher/FrameGen.cs): with Spacewarp on, the runtime's and the driver's stay off
            var swOn = File.Exists(env.P("build", "spacewarp"));
            var (changed, manual) = await Task.Run(() => FrameGen.Prepare(swOn, env.P("build", FrameGen.StateFileName), Env.OpenXrRuntime(), Env.FindGameDir()));
            foreach (var line in changed) Append(log, line, Ui.Text);
            var swAlways = swOn && File.ReadAllText(env.P("build", "spacewarp")).Trim() == "always";   // v1588: Auto (adaptive) works at any refresh rate
            if (swAlways && FrameGen.LastRefreshHz(env.P("artifacts", "xr-live-status.json")) is double hz && Math.Abs(hz - 90) > 2)  // v1439: 90 Hz for Spacewarp
                Append(log, $"Your last VR session ran at {hz:0} Hz. " + FrameGen.RefreshAdvice, Ui.Gold);
            if (manual.Count > 0) Append(log, "Spacewarp is on, so no other frame generation may run. Switch these off yourself:", Ui.Gold);
            foreach (var line in manual) Append(log, "  " + line, Ui.Gold);
        }
        try
        {
            if (await Probe.Launch(candidate, env.Root, l => Append(log, l), () => env.LiveStatus().gameplay))
                Append(log, "VR session ended and the game was restored.", Ui.Good);
            else Append(log, "Launch done; the in-game proxy runs VR. Stop VR ends it.", Ui.Good);
        }
        catch (Exception ex) { Append(log, "Launch failed: " + ex.Message, Ui.Bad); }
        launching = false; launch.Enabled = true; Tick();
    }

    // ---------- Death of the Outsider (GameProfile.Doto): proxy-only launch through its own mod home, same flow as Play
    static readonly GameProfile Doto = GameProfile.Doto;
    bool DotoWriteOk => shotFile == null || DotoHomeGiven;  // review screenshots must not write a real home

    void LayoutOutsider()
    {
        var p = pages[POutsider]; int w = p.Width;
        dLaunch.Bounds = new Rectangle(-S(6), S(92), Math.Max(S(212), dLaunch.Natural), S(58));
        Flow(dLaunch.Right + S(8), S(101), w - dLaunch.Right - S(8), S(40), dStop, dRecheck);
        dShare.Bounds = new Rectangle(0, S(152), w, dShare.HeightFor(w));
        int tabsBottom = Flow(0, Math.Max(S(212), dShare.Bottom + S(4)), w, S(30), dTabSetup, dTabLog, dUninstall);  // the uninstall button wraps below the tabs in a narrow window
        p.Sections.Clear(); p.Panes.Clear();
        int top = dTop = tabsBottom + S(10);
        if (dShowLog) p.Panes.Add(new Rectangle(0, top, w, p.Height - top));
        dLog.Bounds = new Rectangle(S(10), top + S(8), w - S(20), p.Height - top - S(16));
    }

    void PaintOutsider(Graphics g)
    {
        var p = pages[POutsider];
        const TextFormatFlags np = TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix;
        TextRenderer.DrawText(g, dStatusText, Ui.Font(p, 25f), new Point(0, -S(2)), dStatusColor, np);
        TextRenderer.DrawText(g, dStatusDetail, Ui.Font(p, 10f, FontStyle.Regular, Ui.Sans), new Rectangle(S(1), S(44), p.Width - S(4), S(42)), Ui.Dim, np | TextFormatFlags.WordBreak);
        if (dShowLog) return;
        PaintCheckRows(g, p, dChecks, dTop, 4);
    }

    void ShowDotoLog(bool on)
    {
        dShowLog = on; dTabSetup.Selected = !on; dTabLog.Selected = on; dLog.Visible = on;
        LayoutOutsider(); pages[POutsider].Invalidate(true);
    }

    void SetDotoStatus(string s, Color c, string detail = "")
    {
        if (s == dStatusText && c == dStatusColor && detail == dStatusDetail) return;
        dStatusText = s; dStatusColor = c; dStatusDetail = detail;
        pages[POutsider].Invalidate(new Rectangle(0, 0, pages[POutsider].Width, S(92)));
    }

    /// <summary>Writes the Outsider mod into its own home (%LOCALAPPDATA%\DishonoredVR-DOTO) once the game is found; records why not otherwise.</summary>
    async Task InstallDoto()
    {
        if (!ModHome.HasPayload(Doto)) { DotoEnv.InstallError = Doto.NotIncludedMessage; return; }
        if (!DotoWriteOk) { DotoEnv.InstallError = "not installed yet (review run)"; return; }
        if (Env.FindGameDir(Doto) == null) { DotoEnv.InstallError = "installed once Dishonored: Death of the Outsider is found"; return; }
        try { DotoEnv.Pinned = await Task.Run(() => ModHome.Install(DotoEnv.Root, null, Doto)); }
        catch (Exception ex) { DotoEnv.InstallError = ex.Message; Append(dLog, "Mod install failed: " + ex.Message, Ui.Bad); }
    }

    async Task RefreshDotoChecks()
    {
        if (DotoEnv.Pinned == null) await InstallDoto();
        if (DotoEnv.Pinned != null && DotoWriteOk)  // DLSS must be offered in DOTO whenever D2 offers it (its build\dlss-dll-path was never created)
            await Task.Run(() => { if (DlssFinder.EnsureSameAsOtherHome(env.Root, DotoEnv.Root, DlssFinder.SteamRoot(), new CancellationTokenSource(TimeSpan.FromSeconds(5)).Token) is string l) Append(dLog, l, Ui.Good); });
        // Billie's note-hand art (the note held in her hands, as Corvo/Emily's in D2): made from the DOTO install into the DOTO home when missing.
        if (DotoEnv.Pinned != null && DotoWriteOk && PoseRender.NoteHandMeshesMissing(DotoEnv.P("artifacts", "game-art"), Doto) && Env.FindGameDir(Doto) is string handGame)
            try { await Task.Run(() => PoseRender.ExportNoteHandMeshes(handGame, DotoEnv.P("artifacts", "game-art"), Doto)); }
            catch (Exception ex) { Append(dLog, "Note hand mesh import failed: " + ex.Message, Ui.Gold); }
        dCandidate = DotoEnv.LatestCandidate(out _);
        dChecks = await Task.Run(() => DotoEnv.RunProfileChecks());
        dReady = DotoEnv.Ready(dCandidate);
        pages[POutsider].Invalidate();
        TickDoto();
    }

    void SetShareSettings(bool on)
    {
        try { ModHome.SetShareSettings(DotoEnv.Root, on); }
        catch (Exception ex) { Append(dLog, "Could not save the option: " + ex.Message, Ui.Bad); }
    }

    async Task LaunchDoto()
    {
        if (AnyLaunching || dChecking) return;
        dChecking = true; dLaunch.Enabled = false;
        try { await RefreshDotoChecks(); }
        finally { dChecking = false; }
        if (!dReady) { dLaunch.Enabled = dReady; SetDotoStatus("Cannot launch", Ui.Bad, "Fix the red items under Setup checks first."); return; }
        dLaunching = true; dStopping = false; dLaunch.Enabled = false; dStop.Enabled = true;
        dLog.Clear(); ShowDotoLog(true);
        Append(dLog, $"Launching {dCandidate!.Dll} from {DotoEnv.Root}", Ui.Teal);
        try
        {
            if (ModHome.ShareSettingsOn(DotoEnv.Root))
                try { await Task.Run(() => ModHome.ShareD2Settings(env.Root, DotoEnv.Root, l => Append(dLog, l))); }
                catch (Exception ex) { Append(dLog, "Could not copy the Dishonored 2 settings: " + ex.Message, Ui.Gold); }
            else Append(dLog, "Using the Death of the Outsider settings (the Dishonored 2 settings option is off).", Ui.Text);
            if (DotoWriteOk) await Task.Run(() => ModHome.SyncFeatures(env.Root, DotoEnv.Root, features, l => Append(dLog, l, Ui.Text)));  // spacewarp etc. as set in the launcher
            if (Features.DiagnosticsOn(DotoEnv.P("build"))) Append(dLog, Features.DiagnosticsWarning, Ui.Gold);
            {   // one frame generation at a time (launcher/FrameGen.cs), keyed by this game's Steam app id
                var swOn = File.Exists(DotoEnv.P("build", "spacewarp"));
                var (changed, manual) = await Task.Run(() => FrameGen.Prepare(swOn, DotoEnv.P("build", FrameGen.StateFileName), Env.OpenXrRuntime(), Env.FindGameDir(Doto), Doto.SteamVrSection, Doto.ExeName, Doto.DisplayName));
                foreach (var line in changed) Append(dLog, line, Ui.Text);
                if (manual.Count > 0) Append(dLog, "Spacewarp is on, so no other frame generation may run. Switch these off yourself:", Ui.Gold);
                foreach (var line in manual) Append(dLog, "  " + line, Ui.Gold);
            }
            if (await Probe.Launch(dCandidate, DotoEnv.Root, l => Append(dLog, l), () => DotoEnv.LiveStatus().gameplay, Doto))
                Append(dLog, "VR session ended and the game was restored.", Ui.Good);
            else Append(dLog, "Launch done; the in-game proxy runs VR. Stop VR ends it.", Ui.Good);
        }
        catch (Exception ex) { Append(dLog, "Launch failed: " + ex.Message, Ui.Bad); }
        dLaunching = false; dLaunch.Enabled = true; Tick();
    }

    Task StopDoto()
    {
        var g = Env.Game(Doto);
        if (g == null) { Append(dLog, "Nothing to stop (game not running).", Ui.Dim); ShowDotoLog(true); return Task.CompletedTask; }
        ShowDotoLog(true);
        if (!ProxyInstall.StopViaProxy(Probe.ProxyLoadedIn(g), Probe.SessionPath))
        { Append(dLog, $"{Doto.DisplayName} is running without the launcher's proxy, so there is no VR session to stop. Close the game.", Ui.Gold); return Task.CompletedTask; }
        dStopping = true; dStop.Enabled = false;
        Append(dLog, $"Stopping VR through the proxy in {Doto.ProcessName} (pid {g.Id})", Ui.Teal);
        try { Probe.RequestProxyStop(DotoEnv.Root); Append(dLog, "Stop requested. If VR has not started yet the request is held until it has, then stops it at once; otherwise the mod is restoring the game.", Ui.Good); }
        catch (Exception ex) { Append(dLog, "Stop failed: " + ex.Message, Ui.Bad); }
        dStopping = false;
        return Task.CompletedTask;
    }

    /// <summary>Removes our dinput8 proxy and d2vr-linux.ini from the Death of the Outsider folder (a foreign dinput8.dll is left alone).</summary>
    void UninstallDotoProxy()
    {
        ShowDotoLog(true);
        var gameDir = Env.FindGameDir(Doto);
        if (gameDir == null) { Append(dLog, "Death of the Outsider folder not found.", Ui.Bad); return; }
        try
        {
            var removed = ProxyInstall.Uninstall(gameDir);
            Append(dLog, removed.Count == 0 ? "No d2vr proxy in the Death of the Outsider folder." : "Removed from the game folder: " + string.Join(", ", removed), Ui.Good);
        }
        catch (Exception ex) { Append(dLog, "Uninstall failed (close the game first): " + ex.Message, Ui.Bad); }
        _ = RefreshDotoChecks();
    }

    void TickDoto()
    {
        var g = Env.Game(Doto);
        var (fresh, gp, logic) = DotoEnv.LiveStatus();
        dLaunch.Enabled = !AnyLaunching && !dChecking && dReady;
        dStop.Enabled = g != null && (fresh || dLaunching) && !dStopping;
        if (dStopping) SetDotoStatus("Stopping VR", Ui.Gold, "Waiting for the mod to restore the game.");
        else if (g != null && fresh && gp) SetDotoStatus("VR running", Ui.Good, $"Gameplay active (logic mask {logic}). Put on your headset.");
        else if (g != null && fresh) SetDotoStatus("Load your save", Ui.Teal, $"VR is attached; waiting for gameplay (logic mask {logic}). Load a save or continue from the menu.");
        else if (g != null && dLaunching) SetDotoStatus("Starting", Ui.Gold, "Game is up; waiting for the proxy to attach the mod (can take a minute).");
        else if (g != null) SetDotoStatus("Running without VR", Ui.Teal, "Close the game and press Launch VR so the proxy loads with it.");
        else if (dLaunching) SetDotoStatus("Starting", Ui.Gold, "Starting Death of the Outsider through Steam. The proxy starts VR at the game's first frame.");
        else SetDotoStatus("Stopped", Ui.Dim, dReady ? "Ready. Press Launch VR." : "Fix the red items under Setup checks, then Re-check.");
    }

    /// <summary>v1047 (user: "don't waste any disk space ... to collect VR logs"): deletes the mod's logs in artifacts\ (LogCleanup keeps the launcher's
    /// and the mod's own files). Asks first, and never while the game runs: the mod may be writing them.</summary>
    void DeleteLogs()
    {
        if (Env.Game() != null || Env.Game(Doto) != null) { SetLogMsg("Close the game first: the mod may still be writing its logs.", Ui.Bad); return; }
        var plans = LogDirs.Select(d => (Dir: d, Plan: LogCleanup.Plan(d))).ToList();
        int count = plans.Sum(p => p.Plan.Count);
        if (count == 0) { SetLogMsg("No logs to delete.", Ui.Dim); return; }
        if (MessageBox.Show(this, $"Delete {count:N0} log files ({LogCleanup.Size(plans.Sum(p => p.Plan.Sum(i => i.Bytes)))})?\n\n" + string.Join("\n", plans.Select(p => p.Dir)) +
                "\n\nThis includes the last sessions' records and the run archives. Your settings, the game art you imported and the launcher's own files are kept.",
                "Delete all logs", MessageBoxButtons.YesNo, MessageBoxIcon.Question, MessageBoxDefaultButton.Button2) != DialogResult.Yes) return;
        int deleted = 0, failed = 0; long bytes = 0;
        foreach (var (dir, plan) in plans) { var r = LogCleanup.Run(dir, plan); deleted += r.Deleted; bytes += r.Bytes; failed += r.Failed; }
        SetLogMsg($"Deleted {deleted:N0} log files ({LogCleanup.Size(bytes)} freed)." + (failed > 0 ? $" {failed} could not be deleted (in use)." : ""), failed > 0 ? Ui.Gold : Ui.Good);
        _ = RefreshLogSize();
    }

    /// <summary>Zips the mod's logs (no game art) onto the Desktop and shows the file, ready to attach to a bug report. One zip per game's home.</summary>
    async Task ZipLogs()
    {
        var stamp = DateTime.Now.ToString("yyyyMMdd-HHmmss"); var desktop = Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory);
        var jobs = LogDirs.Select((d, i) => (Dir: d, Dest: Path.Combine(desktop, $"DishonoredVR-{(i == 0 ? "" : "DOTO-")}logs-{stamp}.zip"))).Where(j => Directory.Exists(j.Dir)).ToList();
        zipLogs.Enabled = false; SetLogMsg("Zipping the logs...", Ui.Gold);
        try
        {
            int n = await Task.Run(() => jobs.Sum(j => LogCleanup.Zip(j.Dir, j.Dest)));
            SetLogMsg($"Zipped {n:N0} log files to {string.Join(" and ", jobs.Select(j => j.Dest))}. Attach it to your bug report.", Ui.Good);
            if (jobs.Count > 0) Process.Start("explorer.exe", $"/select,\"{jobs[0].Dest}\"");
        }
        catch (Exception ex) { SetLogMsg("Zip failed: " + ex.Message, Ui.Bad); }
        zipLogs.Enabled = true;
    }

    /// <summary>Removes our dinput8 proxy and d2vr-linux.ini from the game folder (a foreign dinput8.dll is left alone).</summary>
    void UninstallProxy()
    {
        var gameDir = Env.FindGameDir();
        if (gameDir == null) { Append(toolOut, "Dishonored 2 folder not found.", Ui.Bad); return; }
        try
        {
            var removed = ProxyInstall.Uninstall(gameDir);
            Append(toolOut, removed.Count == 0 ? "No d2vr proxy in the game folder." : "Removed from the game folder: " + string.Join(", ", removed), Ui.Good);
        }
        catch (Exception ex) { Append(toolOut, "Uninstall failed (close the game first): " + ex.Message, Ui.Bad); }
    }

    async Task StopVr()
    {
        var g = Env.Game();
        if (g == null) { Append(log, "Nothing to stop (game not running).", Ui.Dim); return; }
        if (ProxyInstall.StopViaProxy(Probe.ProxyLoadedIn(g), Probe.SessionPath))
        {
            stopping = true; stop.Enabled = false; ShowLog(true);
            Append(log, $"Stopping VR through the proxy in Dishonored2 (pid {g.Id})", Ui.Teal);
            try { Probe.RequestProxyStop(env.Root); Append(log, "Stop requested. If VR has not started yet the request is held until it has, then stops it at once; otherwise the mod is restoring the game.", Ui.Good); }
            catch (Exception ex) { Append(log, "Stop failed: " + ex.Message, Ui.Bad); }
            stopping = false; return;
        }
        var c = candidate ?? env.LatestCandidate(out _);
        if (c == null) { Append(log, "Nothing to stop (no mod candidate).", Ui.Dim); return; }
        stopping = true; stop.Enabled = false; ShowLog(true);
        Append(log, $"Stopping {c.Dll} in Dishonored2 (pid {g.Id})", Ui.Teal);
        try { await Task.Run(() => Probe.Stop(env.Root, c.Dll, g.Id, l => Append(log, l))); Append(log, "Stop accepted; the mod is restoring the game.", Ui.Good); }
        catch (Exception ex) { Append(log, "Stop failed: " + ex.Message, Ui.Bad); }
        stopping = false;
    }

    void Tick()
    {
        var g = Env.Game();
        var (fresh, gp, logic) = env.LiveStatus();
        launch.Enabled = !AnyLaunching && !checking && Ready;
        stop.Enabled = g != null && (fresh || launching) && !stopping;
        if (stopping) SetStatus("Stopping VR", Ui.Gold, "Waiting for the mod to restore the game.");
        else if (g != null && fresh && gp) SetStatus("VR running", Ui.Good, $"Gameplay active (logic mask {logic}). Put on your headset.");
        else if (g != null && fresh) SetStatus("Load your save", Ui.Teal, $"VR is attached; waiting for gameplay (logic mask {logic}). Load a save or continue from the menu.");
        else if (g != null && launching) SetStatus("Starting", Ui.Gold, "Game is up; waiting for the mod to attach (can take a minute).");
        else if (g != null) SetStatus("Load your save", Ui.Teal, "Game is running without VR. Press Launch VR to attach the mod.");
        else if (launching) SetStatus("Starting", Ui.Gold, "Starting Dishonored 2 through Steam. At the title screen the launcher attaches VR and continues your last save.");
        else SetStatus("Stopped", Ui.Dim, Ready ? "Ready. Press Launch VR." : "Fix the red items under Setup checks, then Re-check.");
        if (DotoEnv != null) TickDoto();
    }

    // ---------- settings
    static void Select(Option o, object v, string custom)
    {
        int i = o.Items.FindIndex(it => Equals(it.Val, v) || (v is double a && it.Val is double b && Math.Abs(a - b) < 1e-9));
        if (i < 0) { o.Items.Add(new Item(custom, v)); i = o.Items.Count - 1; }
        o.Index = i;
    }
    static T Val<T>(Option o) => (T)o.Items[o.Index].Val;

    void PaintSettings(Graphics g)
    {
        TextRenderer.DrawText(g, settingsMsg, Ui.Font(pages[PSettings], 9.5f, FontStyle.Regular, Ui.Sans), settingsMsgRect, settingsMsgColor, MsgFlags | TextFormatFlags.EndEllipsis | (settingsMsgRect.Height == S(54) ? TextFormatFlags.VerticalCenter : 0));
    }

    string FeatureBuild => env.P("build");

    string aaHelpBase = AaHelp;

    /// <summary>The Anti-aliasing help carries the performance-mode note while that feature row is on (performance mode retains the selected AA),
    /// and v1440 the Spacewarp note while Spacewarp is on (only FSR and DLSS offered).</summary>
    void RefreshAaNote()
    {
        aa.Help = AaHelpNow();
        options.Invalidate();
        if (options.Current == aa) ShowDetail(aa);
    }
    string AaHelpNow() => Prefs.AaHelpFor(aaHelpBase, perf != null && perf.Items.Count > 0 && Val<int>(perf) >= 1) +
        (spacewarp != null && spacewarp.Items.Count > 0 && Val<int>(spacewarp) >= 1 ? " Spacewarp is on: only FSR and DLSS are offered." : "");

    /// <summary>v1440: a row the user changed. Spacewarp and performance mode: the one changed wins and the other goes Off; the
    /// anti-aliasing list follows Spacewarp.</summary>
    void OnOptionValueChanged(Option o)
    {
        if (o != spacewarp && o != perf) return;
        var note = EnforceSpacewarpRules(o == perf);
        if (note != "") SetSettingsMsg(note + " Save to apply.", Ui.Gold);
    }

    /// <summary>v1440: performance mode Off while Spacewarp is on (or the reverse when perfChanged), and the anti-aliasing modes Spacewarp can
    /// use. Returns what changed in the form ("" nothing).</summary>
    string EnforceSpacewarpRules(bool perfChanged)
    {
        var (p, s, note) = FrameGen.Exclusive(Val<int>(perf), Val<int>(spacewarp), perfChanged);
        if (p != Val<int>(perf)) Select(perf, p, "");
        if (s != Val<int>(spacewarp)) Select(spacewarp, s, "");
        var before = Val<int>(aa);
        RefreshDlssChoices();
        if (Val<int>(aa) != before) note = (note + $" Anti-aliasing set to {aa.Items[aa.Index].Text}: Spacewarp works only with FSR or DLSS.").Trim();
        RefreshAaNote();
        return note;
    }

    /// <summary>Reads the knob files into the check rows (no writes).</summary>
    void LoadFeatures(bool keepPerf = false)
    {
        if (featuresError != null) { SetSettingsMsg(featuresError, Ui.Bad); return; }
        loadingFeatures = true;
        try
        {
            var st = Features.State(FeatureBuild, features);
            foreach (var (f, row) in featRows) row.SetSilently(st[f.Id].On);
            pages[PLogs].Invalidate();  // its headline says whether anything records
            if (featDetailOf != null) ShowDetail(featDetailOf);
            if (!keepPerf && features.FirstOrDefault(f => f.Id == "performance-mode") is { } pf)
            {   // performance mode (build\alternate-eye) with the renderer the VR menu saved (2 = AFW, else the built-in warp), else that saved renderer
                // also starts performance mode (dxgi_probe.cpp), so the row shows what the game will run.
                Select(perf, st[pf.Id].On || prefs.Renderer >= 1 ? 2 : 0, "");   // v1575: a saved built-in warp (1) shows, and is saved, as AFW
                loadedPerf = Val<int>(perf);
            }
            if (!keepPerf)
            {   // build\spacewarp: absent = Off, the text "always" = Always, anything else = Auto
                var file = env.P("build", "spacewarp");
                string text = ""; try { if (File.Exists(file)) text = File.ReadAllText(file).Trim(); } catch (IOException) { }
                Select(spacewarp, !File.Exists(file) ? 0 : text == "always" ? 2 : 1, "");
                loadedSpacewarp = Val<int>(spacewarp);
                // build\dlss-preset: absent = Transformer (K, the mod's default since v1599), else its first letter; another preset shows as itself
                var dp = env.P("build", "dlss-preset"); string preset = "K";
                try { if (File.Exists(dp) && File.ReadAllText(dp).Trim() is { Length: > 0 } t) preset = char.ToUpperInvariant(t[0]).ToString(); } catch (IOException) { }
                Select(dlssModel, preset, "Preset " + preset);
                loadedDlssModel = preset;
                // v1440: the saved state with both on (hand-made knobs, an older launcher) or a mode Spacewarp cannot use: Spacewarp wins in
                // the form (as the mod does since v1437); Save writes it
                if (EnforceSpacewarpRules(false) is { Length: > 0 } fixedNote) SetSettingsMsg((settingsMsg + " " + fixedNote + " Save to keep it.").Trim(), Ui.Gold);
            }
            RefreshAaNote();
        }
        catch (Exception ex) { SetSettingsMsg("Cannot read feature state: " + ex.Message, Ui.Bad); }
        finally { loadingFeatures = false; }
    }

    /// <summary>The Settings page's switches also go to the Death of the Outsider home (once installed), so both games run what the launcher shows.</summary>
    void SyncDotoFeatures()
    {
        if (DotoEnv != null && DotoWriteOk && Directory.Exists(DotoEnv.P("build"))) ModHome.SyncFeatures(env.Root, DotoEnv.Root, features);
    }

    void SetFeature(Feature f, ArtCheck row)
    {
        void Say(string text, Color c) { if (f.Group == "logs") SetLogMsg(text, c); else SetFeatMsg(text, c); }  // on the row's own page
        try
        {
            Features.Set(FeatureBuild, f, row.Checked);
            SyncDotoFeatures();
            Say($"{f.Label}: {(row.Checked ? "on" : "off")}. Applies the next time VR starts.", Ui.Good);
        }
        catch (Exception ex)
        {
            LoadFeatures();  // the boxes always show what is really on disk
            Say("Not changed: " + ex.Message, Ui.Bad);
        }
    }

    void RestoreFeatureDefaults()
    {
        if (MessageBox.Show(this, "Set every switch back to its default?\n\nThat is every check box on the Features and Logs pages, plus Spacewarp and Performance mode on the Settings page. " +
                "The other settings (resolution, anti-aliasing, turning, cutscenes) keep their values.", "Restore defaults", MessageBoxButtons.YesNo,
                MessageBoxIcon.Question, MessageBoxDefaultButton.Button2) != DialogResult.Yes) return;
        try
        {
            Features.RestoreDefaults(FeatureBuild, features);
            SyncDotoFeatures();
            LoadFeatures();
            SetFeatMsg("Defaults restored. Your saved tuning files were kept. Applies the next time VR starts.", Ui.Good);
        }
        catch (Exception ex) { LoadFeatures(); SetFeatMsg("Not restored: " + ex.Message, Ui.Bad); }
    }

    void SetFeatMsg(string text, Color c) { featMsg = text; featMsgColor = c; pages[PFeatures].Invalidate(); }

    /// <summary>The Settings message line; it is as high as its text.</summary>
    void SetSettingsMsg(string text, Color c)
    {
        if (text == settingsMsg && c == settingsMsgColor) return;
        settingsMsg = text; settingsMsgColor = c; LayoutSettings(); pages[PSettings].Invalidate(true);
    }

    void ApplyToForm(Prefs d, Prefs? onlyIfSameAs)
    {
        // onlyIfSameAs != null: a form field the user edited (differs from that baseline) is kept.
        var b = onlyIfSameAs ?? d;
        bool Take<T>(T form, T baseline) => onlyIfSameAs == null || Equals(form, baseline);
        if (Take((int)res.Value, (int)Math.Clamp(Math.Round(b.Resolution * 100), 50, 200))) res.Value = (int)Math.Clamp(Math.Round(d.Resolution * 100), 50, 200);
        if (Take(Val<int>(aa), Prefs.DisplayAa(b))) Select(aa, Prefs.DisplayAa(d), $"Mode {d.TemporalAa}");
        if (Take(Val<int>(hud), b.Hud)) Select(hud, d.Hud, $"{d.Hud}%");
        if (Take(Val<int>(turn), b.Mode)) Select(turn, d.Mode, $"Mode {d.Mode}");
        if (Take(Val<double>(snap), b.SnapDeg)) Select(snap, d.SnapDeg, $"{d.SnapDeg} degrees");
        if (Take(Val<double>(smooth), b.SmoothDps)) Select(smooth, d.SmoothDps, $"{d.SmoothDps} deg/s");
        if (Take(Val<int>(mirror), b.Mirror)) Select(mirror, d.Mirror, $"Mode {d.Mirror}");
        if (Take(Val<double>(sharp), b.Sharpness)) Select(sharp, d.Sharpness, $"{d.Sharpness:0.##}");
        if (Take(Val<int>(hint), b.Hint != 0 ? 1 : 0)) Select(hint, d.Hint != 0 ? 1 : 0, "");
        if (Take(Val<int>(crosshair), b.Crosshair != 0 ? 1 : 0)) Select(crosshair, d.Crosshair != 0 ? 1 : 0, "");
        if (Take(Val<int>(recenter), b.ScriptedRecenter != 0 ? 1 : 0)) Select(recenter, d.ScriptedRecenter != 0 ? 1 : 0, "");
        if (Take(Val<string>(cutscenes), b.CutsceneMode)) Select(cutscenes, d.CutsceneMode, "");
        RefreshDlssChoices();
        options.Invalidate();
    }

    void LoadSettings()
    {
        try
        {
            var d = LoadWithDefaultAa();
            prefs = d;
            ApplyToForm(d, null);
            SetSettingsMsg((File.Exists(env.SettingsFile) ? "Loaded build\\vr-settings.cfg. " : "No saved file yet; showing defaults. ") + DlssProvider.Status(env.Root), Ui.Dim);
        }
        catch (Exception ex) { SetSettingsMsg(ex.Message, Ui.Bad); }
        LoadFeatures();
    }

    /// <summary>The game saves settings from its VR menu while the launcher is open: on focus, take those values for every field the user has not edited here.</summary>
    protected override void OnActivated(EventArgs e)
    {
        base.OnActivated(e);
        if (options == null || res == null || crosshair == null || recenter == null || cutscenes == null) return;
        try
        {
            var d = LoadWithDefaultAa(); ApplyToForm(d, prefs); prefs = d;
            // Performance mode (the saved renderer and its knobs) and Spacewarp follow too, unless edited here and not yet saved
            if (perf != null && spacewarp != null && Val<int>(perf) == loadedPerf && Val<int>(spacewarp) == loadedSpacewarp && Val<string>(dlssModel) == loadedDlssModel) LoadFeatures();
            if (page == PLogs) _ = RefreshLogSize();  // logs deleted in Explorer meanwhile
        }
        catch (Exception ex) { SetSettingsMsg(ex.Message, Ui.Bad); }
    }

    /// <summary>v613: the saved settings, with the GPU's default AA preselected while no AA mode was chosen (Prefs.DefaultAa mirrors the DLL).</summary>
    Prefs LoadWithDefaultAa() => Prefs.WithDefaultAa(Prefs.Load(env.SettingsFile), File.Exists(env.SettingsFile), DlssProvider.Available(env.Root), Prefs.Fsr4Supported(env.P("artifacts", "aa-gpu-caps.txt")));

    Prefs ReadForm()
    {
        var e = new Prefs { Measurements = prefs.Measurements, Aa = prefs.Aa, AaChosen = prefs.AaChosen };
        e.Resolution = res.Value / 100.0; e.TemporalAa = Val<int>(aa);
        if (e.TemporalAa == Prefs.SmaaMode) e.Aa = 1;      // SMAA is mode 0 with Edge AA on
        else if (e.TemporalAa == Prefs.SmaaSsaaMode) { e.Aa = 0; e.Resolution = 1.25; } // SSAA: supersampling only
        else if (e.TemporalAa == Prefs.SmaaSsaa150Mode) { e.Aa = 1; e.Resolution = 2.0; } // SSAA 200% + SMAA
        else if (e.TemporalAa == 0) { e.Aa = 0; if (Math.Abs(e.Resolution - 1.25) < .001) e.Resolution = 1.0; } // Off leaves the SSAA preset's resolution
        e.Hud = Val<int>(hud); e.Mode = Val<int>(turn);
        e.SnapDeg = Val<double>(snap); e.SmoothDps = Val<double>(smooth); e.Mirror = Val<int>(mirror); e.Sharpness = Val<double>(sharp);
        e.Hint = Val<int>(hint); e.Crosshair = Val<int>(crosshair);
        e.ScriptedRecenter = Val<int>(recenter); e.CutsceneMode = Val<string>(cutscenes);
        e.Renderer = Val<int>(perf);  // the saved renderer follows Performance mode (it starts performance mode on its own)
        return e;
    }

    void SaveSettings()
    {
        try
        {
            // Spacewarp needs both eyes every frame; performance mode draws one. If both are on, the row changed since the last load wins
            // (Spacewarp when both or neither changed).
            int perfChoice = Val<int>(perf), swChoice = Val<int>(spacewarp); string note = "";
            if (perfChoice >= 1 && swChoice >= 1)
            {
                if (swChoice != loadedSpacewarp || perfChoice == loadedPerf) { Select(perf, 0, ""); perfChoice = 0; note = " Performance mode turned off: spacewarp needs both eyes drawn every frame."; }
                else { Select(spacewarp, 0, ""); swChoice = 0; note = " Spacewarp turned off: it does not run in performance mode."; }
            }
            var merged = Prefs.Merge(prefs, ReadForm(), Prefs.Load(env.SettingsFile));
            merged.Save(env.SettingsFile);
            prefs = merged;
            ApplyToForm(merged, null);
            if (features.FirstOrDefault(f => f.Id == "spacewarp") is { } sw)
            {
                if (Features.State(FeatureBuild, features)[sw.Id].On != (swChoice >= 1)) Features.Set(FeatureBuild, sw, swChoice >= 1);
                if (swChoice >= 1) File.WriteAllText(env.P("build", "spacewarp"), swChoice == 2 ? "always" : "");
            }
            if (swChoice >= 1 && merged.TemporalAa is < 2 or > 8) note += " Spacewarp needs an FSR or DLSS anti-aliasing mode; with the current one it does nothing.";
            {   // one frame generation at a time (launcher/FrameGen.cs)
                var (changed, manual) = FrameGen.Prepare(swChoice >= 1, env.P("build", FrameGen.StateFileName), Env.OpenXrRuntime(), Env.FindGameDir());
                foreach (var line in changed) note += " " + line;
                if (swChoice == 2) note += " Set the headset to 90 Hz: Spacewarp Always renders every second frame, so the game needs 45 fps.";  // v1439 (v1588: Always only)
                if (manual.Count > 0) note += " Only one frame generation may run; switch these off yourself: " + string.Join(" ", manual);
            }
            if (Val<string>(dlssModel) is var model && model != loadedDlssModel) { File.WriteAllText(env.P("build", "dlss-preset"), model); loadedDlssModel = model; }
            loadedPerf = perfChoice; loadedSpacewarp = swChoice;
            if (features.FirstOrDefault(f => f.Id == "performance-mode") is { } pf && Features.State(FeatureBuild, features)[pf.Id].On != (perfChoice >= 1))
                Features.Set(FeatureBuild, pf, perfChoice >= 1);
            SyncDotoFeatures();
            SetSettingsMsg("Saved." + note + " " + (Env.Game() != null ? "Restart VR (Stop, then Launch) to apply." : "Applies on next launch."), Ui.Good);
        }
        catch (Exception ex) { SetSettingsMsg("Not saved: " + ex.Message, Ui.Bad); }
    }

    // ---------- tools
    void PaintTools(Graphics g)
    {
        TextRenderer.DrawText(g, "The running mod polls artifacts\\vr-command.txt twice a second.", Ui.Font(pages[PTools], 9.5f, FontStyle.Regular, Ui.Sans),
            new Point(0, S(32)), Ui.Dim, TextFormatFlags.NoPadding | TextFormatFlags.NoPrefix);
    }

    void Open(string path) { Directory.CreateDirectory(path); Process.Start(new ProcessStartInfo("explorer.exe", $"\"{path}\"") { UseShellExecute = true }); }

    void SendCommand(string cmd)
    {
        try
        {
            var file = env.P("artifacts", "vr-command.txt");
            Directory.CreateDirectory(env.Art);
            File.WriteAllText(file, cmd + "\n");
            Append(toolOut, "Sent: " + cmd, Ui.Teal);
            Task.Delay(1500).ContinueWith(_ => BeginInvoke(ShowResult));
        }
        catch (Exception ex) { Append(toolOut, "Could not write command: " + ex.Message, Ui.Bad); }
    }

    void ShowResult()
    {
        var f = env.P("artifacts", "vr-command-result.txt");
        if (!File.Exists(f)) { Append(toolOut, "No vr-command-result.txt yet (VR must be running in gameplay).", Ui.Dim); return; }
        try
        {
            using var s = new FileStream(f, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            var lines = new StreamReader(s).ReadToEnd().Split('\n', StringSplitOptions.RemoveEmptyEntries);
            Append(toolOut, "--- vr-command-result.txt (last lines) ---", Ui.Gold);
            foreach (var l in lines.TakeLast(8)) Append(toolOut, l.TrimEnd());
        }
        catch (Exception ex) { Append(toolOut, "Could not read result: " + ex.Message, Ui.Bad); }
    }

    async Task SelfTest(Button b)
    {
        var c = candidate ?? env.LatestCandidate(out _);
        if (c == null) { Append(toolOut, "Self-test needs a mod build (see Play page).", Ui.Bad); return; }
        if (Env.Game() == null) { Append(toolOut, "Start VR and load a save first; the self-test drives the running game.", Ui.Bad); return; }
        b.Enabled = false; toolOut.Clear();
        Append(toolOut, $"> python tools\\vr_selftest.py --dll {c.Dll} --scenario all", Ui.Teal);
        int pass = 0, fail = 0;
        try
        {
            var code = await Proc.Run("python", $"tools\\vr_selftest.py --dll {c.Dll} --scenario all", env.Root, l => { if (l.StartsWith("PASS")) pass++; else if (l.StartsWith("FAIL")) fail++; Append(toolOut, l); });
            Append(toolOut, $"Self-test finished: {pass} passed, {fail} failed (exit {code}).", fail == 0 && code == 0 ? Ui.Good : Ui.Bad);
        }
        catch (Exception ex) { Append(toolOut, "Self-test failed to run: " + ex.Message, Ui.Bad); }
        b.Enabled = true;
    }
}

