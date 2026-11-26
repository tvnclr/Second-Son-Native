using System.IO;
using System.Text.Json;

namespace SecondSonLauncher.Core;

/// The player's choices (local\launcher.json). The launcher hands them to ssn.exe as arguments at
/// every start; it never edits the port's own settings file.
public sealed class LauncherSettings
{
    static readonly JsonSerializerOptions Options = new() { WriteIndented = true };

    /// The game's folder and its update's; null: the ones in local\ssn.cfg.
    public string? GameFolder { get; set; }
    public string? PatchFolder { get; set; }

    /// 0: Windows' main screen; n: the n-th screen from the left.
    public int Display { get; set; }
    public bool Fullscreen { get; set; } = true;
    /// off, quality, balanced or performance.
    public string Dlss { get; set; } = "quality";
    /// Frames a second at most; 0: no limit.
    public int FrameLimit { get; set; }

    /// Percent: how much the final picture is sharpened (0: as the game draws it).
    public int Sharpness { get; set; } = 50;
    public bool Sound { get; set; } = true;
    /// The frames-a-second number in the top right corner of the game's picture.
    public bool ShowFps { get; set; } = true;

    public bool BackupBeforePlay { get; set; } = true;
    public bool AskAfterPlay { get; set; } = true;
    /// auto (Windows' display language), en or pt.
    public string Language { get; set; } = "auto";

    public static LauncherSettings Load()
    {
        try
        {
            if (File.Exists(AppPaths.LauncherSettings))
                return JsonSerializer.Deserialize<LauncherSettings>(File.ReadAllText(AppPaths.LauncherSettings), Options)
                       ?? new LauncherSettings();
        }
        catch (JsonException)
        {
        }
        return new LauncherSettings();
    }

    public void Save() => AtomicFile.WriteAllText(AppPaths.LauncherSettings, JsonSerializer.Serialize(this, Options));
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
