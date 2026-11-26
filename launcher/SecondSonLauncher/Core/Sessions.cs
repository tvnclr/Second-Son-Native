using System.IO;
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
        if (File.Exists(AppPaths.PlayLog))
        {
            File.Copy(AppPaths.PlayLog, Path.Combine(folder, "ssn.log"), true);
            // Log lines read "[  seconds] [thread] L channel text", L = the level: E is an error.
            foreach (var line in File.ReadLines(AppPaths.PlayLog))
            {
                var level = line.IndexOf("] ", line.IndexOf("] ", StringComparison.Ordinal) + 1, StringComparison.Ordinal);
                if (level > 0 && level + 3 < line.Length && line[level + 2] == 'E' && line[level + 3] == ' ')
                {
                    ++errors;
                    lastError = line;
                }
            }
        }

        var marks = 0;
        if (Directory.Exists(AppPaths.CapturesDir))
        {
            foreach (var file in Directory.GetFiles(AppPaths.CapturesDir, "moment-*"))
            {
                if (File.GetLastWriteTime(file) < started)
                    continue;
                File.Copy(file, Path.Combine(folder, Path.GetFileName(file)), true);
                ++marks;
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
        text.AppendLine("arguments: " + string.Join(' ', arguments));
        File.WriteAllText(Path.Combine(folder, "session.txt"), text.ToString());

        foreach (var old in Directory.GetDirectories(AppPaths.SessionsDir).OrderByDescending(d => d, StringComparer.Ordinal).Skip(Keep))
            Directory.Delete(old, true);
        return new SessionSummary(folder, length, exitCode, marks, errors, lastError);
    }

    public static void SaveNote(SessionSummary session, string note)
    {
        if (!string.IsNullOrWhiteSpace(note))
            File.WriteAllText(Path.Combine(session.Folder, "what-i-saw.txt"), note.Trim() + Environment.NewLine);
    }
}
