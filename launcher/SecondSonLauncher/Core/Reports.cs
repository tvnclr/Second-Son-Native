using System.IO;
using System.IO.Compression;
using System.Runtime.InteropServices;
using System.Text;

namespace SecondSonLauncher.Core;

/// A tester's report: one zip of a kept session (the port's log, the F8 marks with their pictures,
/// saves and recorded inputs, what the player wrote) plus report.txt, which says which copy of the
/// port and which Windows made it. The player sends this one file to the developer. Nothing of the
/// game itself goes in, and nothing outside the session's folder.
public static class Reports
{
    /// Packs the session into local\reports\SecondSon-report-<session>.zip and returns the file.
    public static string Create(string sessionFolder)
    {
        Directory.CreateDirectory(AppPaths.ReportsDir);
        var name = "SecondSon-report-" + Path.GetFileName(sessionFolder.TrimEnd(Path.DirectorySeparatorChar)).Replace(' ', '_') + ".zip";
        var file = Path.Combine(AppPaths.ReportsDir, name);
        var temp = file + ".tmp";
        File.Delete(temp);
        using (var zip = ZipFile.Open(temp, ZipArchiveMode.Create))
        {
            foreach (var path in Directory.GetFiles(sessionFolder, "*", SearchOption.AllDirectories))
            {
                // Already packed files gain nothing from a second pass.
                var packed = path.EndsWith(".zip", StringComparison.OrdinalIgnoreCase) || path.EndsWith(".png", StringComparison.OrdinalIgnoreCase);
                zip.CreateEntryFromFile(path, Path.GetRelativePath(sessionFolder, path).Replace('\\', '/'),
                                        packed ? CompressionLevel.NoCompression : CompressionLevel.Optimal);
            }
            var entry = zip.CreateEntry("report.txt", CompressionLevel.Optimal);
            using var writer = new StreamWriter(entry.Open(), new UTF8Encoding(false));
            writer.Write(About());
        }
        File.Move(temp, file, true);
        return file;
    }

    /// Which copy of the port and which machine: what the developer needs beside the log (the card
    /// and its driver are in the log itself).
    static string About()
    {
        var text = new StringBuilder();
        text.AppendLine("Second Son Native: tester's report");
        text.AppendLine($"made: {DateTime.Now:yyyy-MM-dd HH:mm:ss}");
        text.AppendLine($"port: {AppPaths.VersionLine}");
        text.AppendLine($"edition: {AppPaths.Edition}{(AppPaths.Packaged ? "" : " (inside the project)")}");
        text.AppendLine($"windows: {RuntimeInformation.OSDescription} ({RuntimeInformation.OSArchitecture})");
        text.AppendLine($"processor threads: {Environment.ProcessorCount}");
        text.AppendLine($"memory: {GC.GetGCMemoryInfo().TotalAvailableMemoryBytes / (1024 * 1024 * 1024.0):0.#} GB");
        text.AppendLine($"launcher language: {(Lang.Portuguese ? "pt" : "en")}");
        return text.ToString();
    }
}
