using System.IO;
namespace SecondSonLauncher.Core;

/// Every file the launcher reads or writes. The launcher sits in <root>\local\play next to the copy
/// of the port it starts (ssn.exe); <root> is the project folder, the first one going up that holds
/// AGENTS.md and src\ (the same rule ssn.exe uses). For development SECONDSON_LAUNCHER_ROOT names it.
public static class AppPaths
{
    public const string Serial = "CUSA00004";

    public static string Root { get; } = ResolveRoot();
    public static string Local => Path.Combine(Root, "local");

    public static string PlayDir => Path.Combine(Local, "play");
    public static string PortExe => Path.Combine(PlayDir, "ssn.exe");
    public static string DlssBridge => Path.Combine(PlayDir, "ssn_dlss.dll");
    public static string PortConfig => Path.Combine(Local, "ssn.cfg");

    public static string PlayLog => Path.Combine(Local, "logs", "play", "ssn.log");
    public static string SessionsDir => Path.Combine(Local, "logs", "sessions");
    public static string CapturesDir => Path.Combine(Local, "captures");

    public static string SavesDir => Path.Combine(Local, "user", "savedata", Serial);
    public static string BackupDir => Path.Combine(Local, "user", "save-backups");
    public static string LauncherSettings => Path.Combine(Local, "launcher.json");

    static string ResolveRoot()
    {
        var env = Environment.GetEnvironmentVariable("SECONDSON_LAUNCHER_ROOT");
        if (!string.IsNullOrWhiteSpace(env) && Directory.Exists(env))
            return Path.GetFullPath(env);
        var folder = AppContext.BaseDirectory.TrimEnd(Path.DirectorySeparatorChar);
        for (var at = folder; !string.IsNullOrEmpty(at); at = Path.GetDirectoryName(at))
        {
            if (File.Exists(Path.Combine(at, "AGENTS.md")) && Directory.Exists(Path.Combine(at, "src")))
                return at;
        }
        return folder;
    }
}
