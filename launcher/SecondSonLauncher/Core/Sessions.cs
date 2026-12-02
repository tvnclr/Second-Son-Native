using System.IO;
using System.IO.Compression;
using System.Text;

namespace SecondSonLauncher.Core;

public sealed record SessionSummary(string Folder, TimeSpan Length, int ExitCode, int Marks, int Errors, string? LastError)
{
    public bool ClosedCleanly => ExitCode == 0;
}

/// What is kept of each time the game was played, one folder per session in local\logs\sessions:
/// the port's log, the marks made with F8, the choices it ran with, and what the player wrote
/// afterwards. The developer reads these to find what went wrong.
public static class Sessions
{
    public const int Keep = 30;

    public static int Count() =>
        Directory.Exists(AppPaths.SessionsDir) ? Directory.GetDirectories(AppPaths.SessionsDir).Length : 0;

    public static string? Latest() =>
        Directory.Exists(AppPaths.SessionsDir)
            ? Directory.GetDirectories(AppPaths.SessionsDir).OrderByDescending(d => d, StringComparer.Ordinal).FirstOrDefault()
            : null;

    public static SessionSummary Close(DateTime started, int exitCode, IEnumerable<string> arguments)
    {
        var length = DateTime.Now - started;
        var folder = Path.Combine(AppPaths.SessionsDir, started.ToString("yyyy-MM-dd HH.mm.ss"));
        Directory.CreateDirectory(folder);

        var errors = 0;
        string? lastError = null;
        // "health": what the port could not draw as the game asked (a warning each time a new thing
        // shows up, and a line of totals every ten seconds; the last one is the session's).
        var healthWarnings = 0;
        string? healthTotals = null;
        if (File.Exists(AppPaths.PlayLog))
        {
            File.Copy(AppPaths.PlayLog, Path.Combine(folder, "ssn.log"), true);
            // Log lines read "[  seconds] [thread] L channel text", L = the level: E is an error.
            foreach (var line in File.ReadLines(AppPaths.PlayLog))
            {
                var level = line.IndexOf("] ", line.IndexOf("] ", StringComparison.Ordinal) + 1, StringComparison.Ordinal);
                if (LevelOf(line) == 'E')
                {
                    ++errors;
                    lastError = line;
                }
                if (level > 0 && line.IndexOf(" health ", level, StringComparison.Ordinal) == level + 3)
                {
                    if (line[level + 2] == 'W')
                        ++healthWarnings;
                    var totals = line.IndexOf("totals at frame", StringComparison.Ordinal);
                    if (totals > 0)
                        healthTotals = line[totals..];
                }
            }
        }

        var tape = Path.ChangeExtension(AppPaths.PlayLog, ".tape");
        if (File.Exists(tape))
        {
            try
            {
                File.Move(tape, Path.Combine(folder, "input.tape"), true);
            }
            catch (Exception e) when (e is IOException or UnauthorizedAccessException)
            {
            }
        }

        var marks = 0;
        if (Directory.Exists(AppPaths.CapturesDir))
        {
            // One F8 leaves several files: the game's state (moment-<frame>.txt, the one counted), what
            // the frame drew, its pictures, the sound and the controller before it, and two things that
            // are packed here: the small pictures of the frames before it (240 files) and the saves.
            var before = new Dictionary<string, List<string>>();
            foreach (var file in Directory.GetFiles(AppPaths.CapturesDir, "moment-*"))
            {
                if (File.GetLastWriteTime(file) < started)
                    continue;
                var name = Path.GetFileName(file);
                var cut = name.IndexOf("-b", StringComparison.Ordinal);
                if (cut > 0 && cut + 2 < name.Length && char.IsDigit(name[cut + 2]) && name.EndsWith(".png", StringComparison.OrdinalIgnoreCase))
                {
                    if (!before.TryGetValue(name[..cut], out var list))
                        before[name[..cut]] = list = new List<string>();
                    list.Add(file);
                    continue;
                }
                try
                {
                    File.Move(file, Path.Combine(folder, name), true);
                }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException)
                {
                    continue; // still being written: it stays where it is
                }
                if (name.EndsWith(".txt", StringComparison.OrdinalIgnoreCase) && name.IndexOf('-', "moment-".Length) < 0)
                    ++marks;
            }
            foreach (var (mark, files) in before)
            {
                try
                {
                    using (var zip = ZipFile.Open(Path.Combine(folder, mark + "-before.zip"), ZipArchiveMode.Create))
                        foreach (var file in files.OrderByDescending(f => f, StringComparer.Ordinal)) // the oldest first
                            zip.CreateEntryFromFile(file, Path.GetFileName(file), CompressionLevel.Fastest);
                    foreach (var file in files)
                        File.Delete(file);
                }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException)
                {
                }
            }
            foreach (var saves in Directory.GetDirectories(AppPaths.CapturesDir, "moment-*-save"))
            {
                if (Directory.GetLastWriteTime(saves) < started)
                    continue;
                try
                {
                    var packed = Path.Combine(folder, Path.GetFileName(saves) + ".zip");
                    File.Delete(packed);
                    ZipFile.CreateFromDirectory(saves, packed);
                    Directory.Delete(saves, true);
                }
                catch (Exception e) when (e is IOException or UnauthorizedAccessException)
                {
                }
            }
        }

        var text = new StringBuilder();
        text.AppendLine($"started: {started:yyyy-MM-dd HH:mm:ss}");
        text.AppendLine($"length: {(int)length.TotalMinutes} min {length.Seconds} s");
        text.AppendLine($"exit code: {exitCode}");
        text.AppendLine($"marks (F8): {marks}");
        text.AppendLine($"error lines in the log: {errors}");
        if (lastError != null)
            text.AppendLine($"last error: {lastError}");
        text.AppendLine($"health warnings in the log: {healthWarnings}");
        if (healthTotals != null)
            text.AppendLine($"health {healthTotals}");
        text.AppendLine("arguments: " + string.Join(' ', arguments));
        File.WriteAllText(Path.Combine(folder, "session.txt"), text.ToString());

        foreach (var old in Directory.GetDirectories(AppPaths.SessionsDir).OrderByDescending(d => d, StringComparer.Ordinal).Skip(Keep))
            Directory.Delete(old, true);
        return new SessionSummary(folder, length, exitCode, marks, errors, lastError);
    }

    /// The level letter of a log line "[  seconds] [thread] L channel text" (E error, W warning, I
    /// information...), or a space when the line has none.
    public static char LevelOf(string line)
    {
        var level = line.IndexOf("] ", line.IndexOf("] ", StringComparison.Ordinal) + 1, StringComparison.Ordinal);
        return level > 0 && level + 3 < line.Length && line[level + 3] == ' ' ? line[level + 2] : ' ';
    }

    /// The graphics card the port used in the last kept session, from its log's "graphics card: <name>
    /// (Vulkan x.y.z)" line (the last such line: older ports wrote one for each better card found);
    /// null when there is no session or no such line.
    public static string? LastGraphicsCard()
    {
        var latest = Latest();
        if (latest == null)
            return null;
        string? card = null;
        try
        {
            var log = Path.Combine(latest, "ssn.log");
            if (!File.Exists(log))
                return null;
            const string key = "graphics card: ";
            var read = 0;
            // The line comes while the window opens, near the start: the first lines are enough.
            foreach (var line in ReadShared(log))
            {
                if (++read > 5000)
                    break;
                var at = line.IndexOf(key, StringComparison.Ordinal);
                if (at < 0)
                    continue;
                var name = line[(at + key.Length)..];
                var vulkan = name.LastIndexOf(" (Vulkan", StringComparison.Ordinal);
                card = (vulkan > 0 ? name[..vulkan] : name).Trim();
            }
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
        }
        return string.IsNullOrEmpty(card) ? null : card;
    }

    /// The last session's session.txt, or "" when there is none.
    public static string LastSummary()
    {
        var latest = Latest();
        var file = latest == null ? null : Path.Combine(latest, "session.txt");
        try
        {
            return file != null && File.Exists(file) ? string.Join(Environment.NewLine, ReadShared(file)).TrimEnd() : "";
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return "";
        }
    }

    /// The last lines of the last session's log (at most count), oldest first; empty when there is none.
    public static IReadOnlyList<string> LastLogTail(int count)
    {
        var latest = Latest();
        var file = latest == null ? null : Path.Combine(latest, "ssn.log");
        var tail = new Queue<string>(count);
        try
        {
            if (file == null || !File.Exists(file))
                return tail.ToList();
            foreach (var line in ReadShared(file))
            {
                if (tail.Count == count)
                    tail.Dequeue();
                tail.Enqueue(line);
            }
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
        }
        return tail.ToList();
    }

    /// The lines of a file another program may still be writing (the port holds its log open).
    static IEnumerable<string> ReadShared(string path)
    {
        using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
        using var reader = new StreamReader(stream);
        while (reader.ReadLine() is { } line)
            yield return line;
    }

    public static void SaveNote(SessionSummary session, string note)
    {
        if (!string.IsNullOrWhiteSpace(note))
            File.WriteAllText(Path.Combine(session.Folder, "what-i-saw.txt"), note.Trim() + Environment.NewLine);
    }
}
