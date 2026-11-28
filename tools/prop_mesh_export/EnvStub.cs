namespace DishonoredVR; static class Env { public static string? FindGameDir() => null; }
static class ModHome { public static readonly string Dir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "DishonoredVR"); }
static class Probe { internal const string GameHash = "b671f8249422862bf557d00aab2f4bb671ed4515cc10ad8a8a9decad84516180"; }   // launcher/Probe.cs: GameProfile.D2 reads it
