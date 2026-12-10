using System.Diagnostics;
using System.Globalization;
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
            // No limit: the port's own pace of 240 blanks a second. With frame generation the limit
            // counts the pictures on screen and the game runs at half (GamePace).
            "--vblank_hz=" + GamePace(s),
            // The game's prompt pictures outside the glyph atlas painted for the keyboard and mouse (the hand
            // scanner's first): on for the owner to see in play; a controller keeps the game's own.
            "--prompt_pictures=1", // on again: only the real prompt pictures leave the card's path now
            "--log_file=" + AppPaths.PlayLog,
        };
        if (AppPaths.Testers)
        {
            // F8 in the game saves what the port knows about that moment (a "mark" for the report).
            args.Add("--moment_report=1");
            // A downloaded copy keeps the mark itself (about 110 MB) and not the 8 whole frames after it
            // (the port's moment_replay, on by default: 1.7 to 2.5 GB a mark). That recording is played
            // back only on the developer's PC and is never part of a report (Reports packs the session's
            // folder alone), so on a tester's disk it was weight for nothing. The developer's own copy,
            // inside the project, keeps the port's default (owner, 10/12/2026).
            if (AppPaths.Packaged)
                args.Add("--moment_replay=0");
            // What the player does is kept (controller states and mouse turns), so that a test can walk
            // where the player walked: the file goes into the session's folder with the log.
            args.Add("--input_record=" + Path.ChangeExtension(AppPaths.PlayLog, ".tape"));
        }
        // The saves in a folder of the player's own choice.
        if (!string.IsNullOrWhiteSpace(AppPaths.UserDirOverride))
            args.Add("--user_dir=" + AppPaths.UserDirOverride);
        if (s.Sharpness > 0)
            args.Add("--sharpness=" + s.Sharpness);
        switch (s.SelectedUpscaler)
        {
            case "dlss":
                args.Add("--dlss=" + s.SelectedMode);
                break;
            case "fsr":
                args.Add("--dlss=off");
                args.Add("--fsr=" + s.SelectedMode);
                break;
            default:
                args.Add("--upscaler=off");
                break;
        }
        args.Add("--frame_generation=" + s.SelectedFrameGeneration);
        // The notices only when turned off: on is the port's default.
        if (!s.UpscalerNotice)
            args.Add("--upscaler_status_notice=0");
        if (!s.FrameGenerationNotice)
            args.Add("--frame_generation_notice=0");
        args.AddRange(PictureArguments(s));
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
        // The player's own extra settings come last: the port keeps the last value of a setting, so
        // these win over the launcher's.
        args.AddRange(SplitArguments(s.ExtraArguments));
        return args;
    }

    /// The game's frames a second the port is paced at (--vblank_hz). Without frame generation: the
    /// frame limit, or 240 (no limit). With it (the owner, 05/12/2026: the same behaviour as NVIDIA's,
    /// whose driver holds the game at half its cap): the limit counts the pictures on screen, never more
    /// than the screen's refresh, and the game runs at half of it; no limit = the screen's refresh. AMD's
    /// kit then makes one picture between each two of the game's (measured: game 60 -> 120 shown).
    public static int GamePace(LauncherSettings s)
    {
        if (s.SelectedFrameGeneration == "off")
            return s.FrameLimit > 0 ? s.FrameLimit : 240;
        var refresh = DisplayRate.Of(s.Display);
        var shown = s.FrameLimit > 0 ? s.FrameLimit : refresh;
        if (refresh > 0)
            shown = Math.Min(shown, refresh);
        return shown > 0 ? Math.Max(30, shown / 2) : 240;
    }

    /// "--a=1 --b="two words"" -> ["--a=1", "--b=two words"]: split at spaces, except inside double
    /// quotes, which are taken away. Each piece is handed to the port as one argument.
    public static List<string> SplitArguments(string? text)
    {
        var pieces = new List<string>();
        if (string.IsNullOrWhiteSpace(text))
            return pieces;
        var piece = new System.Text.StringBuilder();
        var quoted = false;
        var any = false;
        foreach (var ch in text)
        {
            if (ch == '"')
            {
                quoted = !quoted;
                any = true;
            }
            else if (char.IsWhiteSpace(ch) && !quoted)
            {
                if (any)
                    pieces.Add(piece.ToString());
                piece.Clear();
                any = false;
            }
            else
            {
                piece.Append(ch);
                any = true;
            }
        }
        if (any)
            pieces.Add(piece.ToString());
        return pieces;
    }

    /// The other picture, speed, control and sound choices: each only when it differs from the port's
    /// default (src/core/runtime.h), so a choice left alone never overrides local\ssn.cfg, and a copy
    /// of the port older than a setting still starts while that setting is left alone.
    static IEnumerable<string> PictureArguments(LauncherSettings s)
    {
        var dlss = s.SelectedUpscaler == "dlss";
        var upscaling = s.SelectedUpscaler != "off";
        if (s.Gamma is >= 0.1 and <= 2.0)
            yield return "--video_gamma_override=" + s.Gamma.ToString("0.0#", CultureInfo.InvariantCulture);
        if (dlss && s.DlssPreset is "E" or "F" or "J" or "K" or "L" or "M")
            yield return "--dlss_preset=" + s.DlssPreset;
        // AMD's kit is in use for the picture, for the generated frames, or for both.
        if ((s.SelectedUpscaler == "fsr" || s.SelectedFrameGeneration == "fsr") && s.FsrVersion is "3" or "4")
            yield return "--fsr_version=" + s.FsrVersion;
        // With an upscaler the scene size follows its mode.
        if (!upscaling && s.SceneHeight is >= 360 and < 1080)
            yield return "--render_scene_height=" + s.SceneHeight;
        if (!s.DofPs4Step)
            yield return "--dof_ps4_step=0";
        if (upscaling && s.DlssKeepFxaa)
            yield return "--dlss_skip_fxaa=0";
        if (upscaling && !s.SteadyLights)
            yield return "--dlss_steady_bloom=0";
        if (s.WaitForMonitor)
            yield return "--gpu_present_wait=1";
        if (!s.PrepareAtStart)
            yield return "--gpu_prepare_at_start=0";
        if (s.ButtonPictures is "keyboard" or "xbox" or "sony")
            yield return "--icon_family=" + s.ButtonPictures;
        if (s.WindowTheme is "dark" or "light")
            yield return "--window_theme=" + s.WindowTheme;
        if (s.InvertMouseY)
            yield return "--mouse_camera_flip_y=1";
        if (s.InvertMouseX)
            yield return "--mouse_camera_flip_x=1";
        if (s.ControllerSpeakerVolume != 35 && s.ControllerSpeakerVolume is >= 0 and <= 200)
            yield return "--pad_speaker_volume=" + s.ControllerSpeakerVolume;
        // The card's name may hold spaces: it stays one argument (Start hands each one apart, and
        // Windows puts quotes around it), like the game folders.
        if (!string.IsNullOrWhiteSpace(s.GpuName))
            yield return "--gpu_name=" + s.GpuName.Trim();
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
