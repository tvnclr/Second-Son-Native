using System.IO;
namespace SecondSonLauncher.Core;

/// Every file the launcher reads or writes. The launcher sits in <root>\local\play next to the copy
/// of the port it starts (ssn.exe); <root> is the project folder, the first one going up that holds
/// AGENTS.md and src\ (the same rule ssn.exe uses). For development SECONDSON_LAUNCHER_ROOT names it.
public static class AppPaths
{
    /// The title id the port uses when it cannot read the copy's own (Runtime::TitleId).
    public const string DefaultTitleId = "CUSA00004";

    public static string Root { get; } = ResolveRoot();
    public static string Local => Path.Combine(Root, "local");

    public static string PlayDir => Path.Combine(Local, "play");
    public static string PortExe => Path.Combine(PlayDir, "ssn.exe");
    public static string DlssBridge => Path.Combine(PlayDir, "ssn_dlss.dll");
    public static bool FsrFilesPresent => File.Exists(Path.Combine(PlayDir, "ssn_fsr.dll")) &&
                                          File.Exists(Path.Combine(PlayDir, "amd_fidelityfx_vk.dll"));
    /// NVIDIA's frame generation: the port's bridge, Streamline's loader and NVIDIA's model beside ssn.exe.
    public static bool DlssgFilesPresent => File.Exists(Path.Combine(PlayDir, "ssn_dlssg.dll")) &&
                                            File.Exists(Path.Combine(PlayDir, "sl.interposer.dll")) &&
                                            File.Exists(Path.Combine(PlayDir, "nvngx_dlssg.dll"));
    public static string PortConfig => Path.Combine(Local, "ssn.cfg");

    public static string PlayLog => Path.Combine(Local, "logs", "play", "ssn.log");
    public static string SessionsDir => Path.Combine(Local, "logs", "sessions");
    public static string CapturesDir => Path.Combine(Local, "captures");

    /// Each copy of the game keeps its own saves: the port files them under its title id
    /// (src/libs/savedata.cpp), CUSA00004 for the EU copy and CUSA00223 for the US one.
    public static string UserDir => Path.Combine(Local, "user");
    public static string SavesDir(string titleId) => Path.Combine(UserDir, "savedata", titleId);
    /// The stored playthroughs of a copy (SaveProfiles), one folder each.
    public static string ProfilesDir(string titleId) => Path.Combine(UserDir, "save-profiles", titleId);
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
