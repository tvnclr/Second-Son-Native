using System.IO;
namespace SecondSonLauncher.Core;

/// Every file the launcher reads or writes. The launcher sits in <root>\local\play next to the copy
/// of the port it starts (ssn.exe); <root> is the project folder, the first one going up that holds
/// AGENTS.md and src\ (the same rule ssn.exe uses). For development SECONDSON_LAUNCHER_ROOT names it.
/// A packaged copy (a release unpacked anywhere) has no project above it: the launcher's own folder
/// is the root, ssn.exe sits beside the launcher, and saves, logs and caches go into local\ there.
public static class AppPaths
{
    /// The title id the port uses when it cannot read the copy's own (Runtime::TitleId).
    public const string DefaultTitleId = "CUSA00004";

    static readonly string BaseDir = AppContext.BaseDirectory.TrimEnd(Path.DirectorySeparatorChar);
    /// No project folder above the launcher: a release unpacked somewhere.
    public static bool Packaged { get; private set; }
    public static string Root { get; } = ResolveRoot();
    public static string Local => Path.Combine(Root, "local");

    public static string PlayDir => Packaged ? BaseDir : Path.Combine(Local, "play");
    public static string PortExe => Path.Combine(PlayDir, "ssn.exe");
    public static string DlssBridge => Path.Combine(PlayDir, "ssn_dlss.dll");
    /// AMD's FSR (SDK 2.4.0): the port's bridge, AMD's loader and its upscaler DLL beside ssn.exe.
    public static bool FsrFilesPresent => File.Exists(Path.Combine(PlayDir, "ssn_fsr.dll")) &&
                                          File.Exists(Path.Combine(PlayDir, "amd_fidelityfx_loader_vk.dll")) &&
                                          File.Exists(Path.Combine(PlayDir, "amd_fidelityfx_upscaler_vk.dll"));
    /// AMD's frame generation: the same bridge and loader, and the frame generation DLL.
    public static bool FsrFrameGenerationFilesPresent => File.Exists(Path.Combine(PlayDir, "ssn_fsr.dll")) &&
                                          File.Exists(Path.Combine(PlayDir, "amd_fidelityfx_loader_vk.dll")) &&
                                          File.Exists(Path.Combine(PlayDir, "amd_fidelityfx_framegeneration_vk.dll"));
    /// NVIDIA's frame generation: the port's bridge, Streamline's loader and NVIDIA's model beside ssn.exe.
    public static bool DlssgFilesPresent => File.Exists(Path.Combine(PlayDir, "ssn_dlssg.dll")) &&
                                            File.Exists(Path.Combine(PlayDir, "sl.interposer.dll")) &&
                                            File.Exists(Path.Combine(PlayDir, "nvngx_dlssg.dll"));
    public static string PortConfig => Path.Combine(Local, "ssn.cfg");

    /// What this copy is for, from edition.txt beside the launcher: "testers" keeps what a report
    /// needs (F8 marks, the recorded inputs, the question after playing, the report file); "release"
    /// only plays. A copy with no such file (the developer's, inside the project) is a testers' copy.
    public static string Edition { get; } = ReadEdition();
    public static bool Testers => Edition != "release";

    /// The port's version line of this copy (version.txt beside ssn.exe), or "".
    public static string VersionLine
    {
        get
        {
            try
            {
                var file = Path.Combine(PlayDir, "version.txt");
                return File.Exists(file) ? File.ReadAllText(file).Trim() : "";
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
                return "";
            }
        }
    }

    public static string PlayLog => Path.Combine(Local, "logs", "play", "ssn.log");
    public static string SessionsDir => Path.Combine(Local, "logs", "sessions");
    public static string CapturesDir => Path.Combine(Local, "captures");
    /// The report files a tester makes (Reports.Create), one zip each.
    public static string ReportsDir => Path.Combine(Local, "reports");

    /// Each copy of the game keeps its own saves: the port files them under its title id
    /// (src/libs/savedata.cpp), CUSA00004 for the EU copy and CUSA00223 for the US one. They live in
    /// local\user, or in the folder the player chose (LauncherSettings.SavesFolder, handed to the
    /// port as --user_dir).
    public static string? UserDirOverride { get; set; }
    public static string DefaultUserDir => Path.Combine(Local, "user");
    public static string UserDir => string.IsNullOrWhiteSpace(UserDirOverride) ? DefaultUserDir : UserDirOverride!;
    public static string SavesDir(string titleId) => Path.Combine(UserDir, "savedata", titleId);
    /// The stored playthroughs of a copy (SaveProfiles), one folder each.
    public static string ProfilesDir(string titleId) => Path.Combine(UserDir, "save-profiles", titleId);
    public static string BackupDir => Path.Combine(UserDir, "save-backups");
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
        Packaged = true;
        return folder;
    }

    static string ReadEdition()
    {
        try
        {
            var file = Path.Combine(AppContext.BaseDirectory, "edition.txt");
            if (File.Exists(file) && File.ReadAllText(file).Trim().Equals("release", StringComparison.OrdinalIgnoreCase))
                return "release";
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
        }
        return "testers";
    }
}
