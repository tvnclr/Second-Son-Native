using System.Diagnostics;
using System.IO;

namespace SecondSonLauncher.Core;

/// The copy of the game to start and its choices, as the launcher checked them. Null or empty: the
/// port's own setting (local\ssn.cfg or its default).
public sealed record GameChoice(string? GameFolder, string? PatchFolder, int? TextLanguage, int? VoiceLanguage, string? DlcFolder);

public static class GameRunner
{
    /// The arguments ssn.exe gets for these choices. Everything else comes from local\ssn.cfg.
    public static List<string> Arguments(LauncherSettings s, GameChoice game)
    {
        var args = new List<string>
        {
            "--window=1",
            "--gpu_view=1",
            "--timeout_seconds=0",
            "--display=" + s.Display,
            "--fullscreen=" + (s.Fullscreen ? 1 : 0),
            "--sound=" + (s.Sound ? 1 : 0),
            "--show_fps=" + (s.ShowFps ? 1 : 0),
            // No limit: the port's own pace of 240 blanks a second.
            "--vblank_hz=" + (s.FrameLimit > 0 ? s.FrameLimit : 240),
            // F8 in the game saves what the port knows about that moment (a "mark" for the report).
            "--moment_report=1",
            // The game's prompt pictures outside the glyph atlas painted for the keyboard and mouse (the hand
            // scanner's first): on for the owner to see in play; a controller keeps the game's own.
            "--prompt_pictures=1", // on again: only the real prompt pictures leave the card's path now
            "--log_file=" + AppPaths.PlayLog,
            // What the player does is kept (controller states and mouse turns), so that a test can walk
            // where the player walked: the file goes into the session's folder with the log.
            "--input_record=" + Path.ChangeExtension(AppPaths.PlayLog, ".tape"),
        };
        if (s.Sharpness > 0)
            args.Add("--sharpness=" + s.Sharpness);
        if (s.Dlss != "off")
            args.Add("--dlss=" + s.Dlss);
        // Both folders as the launcher found them: the port does not look for the update itself, and
        // local\ssn.cfg's update may be of the other copy.
        if (!string.IsNullOrWhiteSpace(game.GameFolder))
            args.Add("--game_base_dir=" + game.GameFolder);
        if (!string.IsNullOrWhiteSpace(game.PatchFolder))
            args.Add("--game_patch_dir=" + game.PatchFolder);
        if (game.TextLanguage is { } text)
            args.Add("--game_language=" + text);
        // Only when the voices differ from the text: the same language is the port's default (0), and
        // a copy of the port older than this setting refuses settings it does not know.
        if (game.VoiceLanguage is { } voice && voice != game.TextLanguage)
            args.Add("--game_voice_language=" + voice);
        if (!string.IsNullOrWhiteSpace(game.DlcFolder) && Directory.Exists(game.DlcFolder))
            args.Add("--dlc_dir=" + game.DlcFolder);
        return args;
    }

    /// Starts the port with these arguments and no console window. Its own window is the game.
    public static Process Start(IEnumerable<string> arguments)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(AppPaths.PlayLog)!);
        var psi = new ProcessStartInfo(AppPaths.PortExe)
        {
            WorkingDirectory = AppPaths.Root,
            UseShellExecute = false,
            CreateNoWindow = true,
        };
        foreach (var arg in arguments)
            psi.ArgumentList.Add(arg);
        var process = Process.Start(psi) ?? throw new InvalidOperationException("ssn.exe did not start.");
        process.EnableRaisingEvents = true;
        return process;
    }

    /// Any copy of the port that is open, the launcher's or a test's: two at once fight for the card.
    public static bool PortIsOpen() => Process.GetProcessesByName("ssn").Length != 0;

    public static void OpenFolder(string path)
    {
        Directory.CreateDirectory(path);
        Process.Start(new ProcessStartInfo("explorer.exe", $"\"{path}\"") { UseShellExecute = true });
    }

    public static void OpenFile(string path)
    {
        if (File.Exists(path))
            Process.Start(new ProcessStartInfo(path) { UseShellExecute = true });
    }

    public static string CreateDesktopShortcut()
    {
        var desktop = Environment.GetFolderPath(Environment.SpecialFolder.DesktopDirectory);
        var link = Path.Combine(desktop, "Second Son.lnk");
        // A fresh link with no IconLocation: Windows takes the icon from the target itself.
        if (File.Exists(link))
            File.Delete(link);
        var shellType = Type.GetTypeFromProgID("WScript.Shell") ?? throw new InvalidOperationException("WScript.Shell is not available.");
        dynamic shell = Activator.CreateInstance(shellType)!;
        dynamic shortcut = shell.CreateShortcut(link);
        shortcut.TargetPath = Environment.ProcessPath;
        shortcut.WorkingDirectory = AppPaths.PlayDir;
        shortcut.Description = "inFAMOUS Second Son";
        shortcut.Save();
        return link;
    }
}
