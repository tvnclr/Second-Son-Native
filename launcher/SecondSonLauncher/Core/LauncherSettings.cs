using System.IO;
using System.Text.Json;
using System.Text.Json.Serialization;

namespace SecondSonLauncher.Core;

/// The player's choices (local\launcher.json). The launcher hands them to ssn.exe as arguments at
/// every start; it never edits the port's own settings file.
public sealed class LauncherSettings
{
    static readonly JsonSerializerOptions Options = new() { WriteIndented = true };

    // The port accepts --frame_generation=dlss since 05/12/2026 (commit 6901c52).
    internal const bool SupportsDlssFrameGeneration = true;

    /// The game's folder and its update's; null: the ones in local\ssn.cfg.
    public string? GameFolder { get; set; }
    public string? PatchFolder { get; set; }

    /// 0: Windows' main screen; n: the n-th screen from the left.
    public int Display { get; set; }
    public bool Fullscreen { get; set; } = true;
    /// null in settings saved before the upscaler selector. The old Dlss field also stored Off.
    public string? Upscaler { get; set; }
    [JsonIgnore(Condition = JsonIgnoreCondition.WhenWritingNull)]
    public string? Dlss { get; set; }
    public string? UpscalerMode { get; set; }

    [JsonIgnore]
    public string SelectedUpscaler => Upscaler is "dlss" or "fsr" or "off"
        ? Upscaler : Dlss == "off" ? "off" : "dlss";

    [JsonIgnore]
    public string SelectedMode => (UpscalerMode ?? Dlss) switch
    {
        "native" when SelectedUpscaler == "fsr" => "native",
        "balanced" => "balanced",
        "performance" => "performance",
        "ultra_performance" => "ultra_performance",
        _ => "quality",
    };

    /// The saved preference, even when the selected upscaler or installed files prevent using it.
    public string FrameGeneration { get; set; } = "off";

    internal static bool CanSelectFrameGeneration(string? mode) => mode switch
    {
        "off" => true,
        "fsr" => AppPaths.FsrFrameGenerationFilesPresent,
        "dlss" => SupportsDlssFrameGeneration && AppPaths.DlssgFilesPresent,
        _ => false,
    };

    [JsonIgnore]
    public string SelectedFrameGeneration => SelectedUpscaler != "off" && CanSelectFrameGeneration(FrameGeneration)
        ? FrameGeneration : "off";

    /// The game's own frames a second at most; 0: no limit.
    public int FrameLimit { get; set; }

    /// Percent: how much the final picture is sharpened (0: as the game draws it).
    public int Sharpness { get; set; } = 50;
    public bool Sound { get; set; } = true;
    /// The frames-a-second number in the top right corner of the game's picture.
    public bool ShowFps { get; set; } = true;
    /// The small "DLSS on" / "DLSS off" (or FSR) notice at the top right (--upscaler_status_notice).
    public bool UpscalerNotice { get; set; } = true;
    /// The same small notice for frame generation, "DLSS Frame Gen on" / "off" (--frame_generation_notice).
    public bool FrameGenerationNotice { get; set; } = true;

    // The settings below go to the port only when they differ from its own default (GameRunner),
    // so that each starts at the port's default.

    /// The final picture's gamma (--video_gamma_override, 0.1 to 2.0; above 1 darker); 0: the game's own.
    public double Gamma { get; set; }
    /// DLSS's model (--dlss_preset): a letter of the kit (E, F, J, K, L, M); empty: the kit's choice for the mode.
    public string DlssPreset { get; set; } = "";
    /// Which FSR AMD's kit runs (--fsr_version): "3" FSR 3.1 always, "4" FSR 4 asked for; empty: the newest
    /// the kit offers for the card (FSR 4 on the AMD cards that run it, FSR 3.1 on every other card).
    public string FsrVersion { get; set; } = "";
    /// Without DLSS, the height the 3D scene is drawn at (--render_scene_height); 0: the game's own 1080.
    public int SceneHeight { get; set; }
    /// With a scene smaller than 1080 lines, the depth of field's blur reaches as far as on the PS4 (--dof_ps4_step).
    public bool DofPs4Step { get; set; } = true;
    /// With DLSS, the game's own anti-aliasing (FXAA) still runs before it (--dlss_skip_fxaa=0).
    public bool DlssKeepFxaa { get; set; }
    /// With DLSS, small far lights keep their glow in every frame (--dlss_steady_bloom; off: 0).
    public bool SteadyLights { get; set; } = true;
    /// The game waits for the monitor to take each frame (--gpu_present_wait).
    public bool WaitForMonitor { get; set; }
    /// Every graphics program is made before the game's first frame (--gpu_prepare_at_start).
    public bool PrepareAtStart { get; set; } = true;
    /// The family of the button pictures (--icon_family: keyboard, xbox or sony); empty: the hands used last.
    public string ButtonPictures { get; set; } = "";
    /// The game window's title bar (--window_theme: system, dark or light).
    public string WindowTheme { get; set; } = "system";
    /// The mouse turns the camera the other way (--mouse_camera_flip_y, --mouse_camera_flip_x).
    public bool InvertMouseY { get; set; }
    public bool InvertMouseX { get; set; }
    /// Percent: the sounds of the controller's own speaker, in the PC's speakers (--pad_speaker_volume).
    public int ControllerSpeakerVolume { get; set; } = 35;
    /// The graphics card the game uses (--gpu_name: a card whose name holds this text); empty: the port's
    /// own choice (a separate card before one built into the processor).
    public string GpuName { get; set; } = "";
    /// More of the port's settings for tests, "--name=value" separated by spaces (quotes keep spaces
    /// inside one), handed to the port after all the others, so they win.
    public string ExtraArguments { get; set; } = "";

    /// The folder the saves live in (the port's --user_dir), or null: local/user beside the port.
    public string? SavesFolder { get; set; }

    public bool BackupBeforePlay { get; set; } = true;
    public bool AskAfterPlay { get; set; } = true;
    /// auto (Windows' display language), en or pt.
    public string Language { get; set; } = "auto";
    /// The first-start setup was finished or skipped. True for a launcher.json written before the
    /// setup existed (a player who already has the launcher does not see it); false only for a new
    /// file (Load).
    public bool SetupDone { get; set; } = true;
    /// The newer version the player chose to ignore (Updates): not offered again; a later one is.
    public string? IgnoredUpdate { get; set; }

    /// The choices that belong to one copy of the game, by its title id (CUSA00004 EU, CUSA00223 US):
    /// each copy carries its own languages and add-ons, and a player may switch between them.
    public Dictionary<string, CopySettings> Copies { get; set; } = new();

    /// The saved choices of a copy, or null when nothing was chosen for it yet.
    public CopySettings? Of(string titleId) => Copies.GetValueOrDefault(titleId);

    /// The saved choices of a copy, made when missing (to change them).
    public CopySettings For(string titleId)
    {
        if (!Copies.TryGetValue(titleId, out var copy))
            Copies[titleId] = copy = new CopySettings();
        return copy;
    }

    public static LauncherSettings Load()
    {
        try
        {
            if (File.Exists(AppPaths.LauncherSettings))
            {
                var loaded = JsonSerializer.Deserialize<LauncherSettings>(File.ReadAllText(AppPaths.LauncherSettings), Options)
                             ?? new LauncherSettings();
                loaded.Copies ??= new();
                loaded.Upscaler = loaded.SelectedUpscaler;
                loaded.UpscalerMode = loaded.SelectedMode;
                loaded.Dlss = null;
                AppPaths.UserDirOverride = loaded.SavesFolder;
                return loaded;
            }
        }
        catch (JsonException)
        {
            return new LauncherSettings();
        }
        // No file yet: the launcher was never opened here, so the first-start setup is offered.
        return new LauncherSettings { SetupDone = false };
    }

    public void Save()
    {
        AppPaths.UserDirOverride = SavesFolder;
        AtomicFile.WriteAllText(AppPaths.LauncherSettings, JsonSerializer.Serialize(this, Options));
    }
}

/// The choices of one copy of the game. Null: not chosen (the launcher's default for that copy).
public sealed class CopySettings
{
    /// The PS4's language number of the menus and subtitles (--game_language).
    public int? TextLanguage { get; set; }
    /// The PS4's language number of the voices (--game_voice_language).
    public int? VoiceLanguage { get; set; }
    /// A folder with the copy's add-on packages (--dlc_dir).
    public string? DlcFolder { get; set; }
}

/// Reads "key = value" lines of the port's settings file (local\ssn.cfg). Never writes it.
public static class PortConfig
{
    public static string? Read(string key)
    {
        try
        {
            if (!File.Exists(AppPaths.PortConfig))
                return null;
            foreach (var raw in File.ReadLines(AppPaths.PortConfig))
            {
                var line = raw.Trim();
                if (line.Length == 0 || line[0] == '#')
                    continue;
                var eq = line.IndexOf('=');
                if (eq > 0 && line[..eq].Trim() == key)
                    return line[(eq + 1)..].Trim();
            }
        }
        catch (IOException)
        {
        }
        return null;
    }
}
