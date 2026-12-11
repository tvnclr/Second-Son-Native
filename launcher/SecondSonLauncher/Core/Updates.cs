using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Net.Http;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace SecondSonLauncher.Core;

/// A newer version of the port, as the update list says (the owner, 08/12/2026: "Deixa ele avisar ...
/// ele pode pedir permissão pra atualizar pro usuário, com botões de ignorar, atualizar e ver o
/// changelog").
public sealed record UpdateInfo(string Version, string Notes, string Url, string Sha256, long Size);

/// Looks for a newer version and puts it in place. Only a packaged copy whose folder has
/// update-service.txt (the address of the update list, written by tools\package.ps1) looks; the
/// developer's copy in local\play never does.
///
/// The update list is a small JSON file (tools\package.ps1 makes it as out\release\latest.json):
///   { "version": "0.1.3", "notes_en": "...", "notes_pt": "...",
///     "release": { "url": "...", "sha256": "...", "size": 123 }, "testers": { ... } }
/// Updating: the zip of this copy's edition is downloaded into local\updates, checked against its
/// SHA-256, unpacked there, and a small script copies it over this folder once the launcher has
/// closed, then opens the new launcher. local\ (saves, settings, logs) is never touched.
public static class Updates
{
    /// The update list's address, or "" when this copy has none. SECONDSON_UPDATE_URL overrides it
    /// (tests). A local path is also taken (tests).
    public static string ServiceUrl { get; } = ReadServiceUrl();
    public static bool Available => AppPaths.Packaged && ServiceUrl.Length > 0 && CurrentVersion != null;

    public static string UpdatesDir => Path.Combine(AppPaths.Local, "updates");

    static string ReadServiceUrl()
    {
        var forced = Environment.GetEnvironmentVariable("SECONDSON_UPDATE_URL");
        if (!string.IsNullOrWhiteSpace(forced))
            return forced.Trim();
        try
        {
            var file = Path.Combine(AppContext.BaseDirectory, "update-service.txt");
            if (!File.Exists(file))
                return "";
            var url = File.ReadAllText(file).Trim();
            return Uri.TryCreate(url, UriKind.Absolute, out var parsed) && parsed.Scheme == Uri.UriSchemeHttps ? url : "";
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return "";
        }
    }

    /// This copy's version, from version.txt ("Second Son Native 0.1.2 (testers), commit ..."), or null.
    public static Version? CurrentVersion => ParseVersion(AppPaths.VersionLine);

    public static string CurrentVersionText => CurrentVersion is { } v ? Text(v) : "?";

    static Version? ParseVersion(string text)
    {
        var m = Regex.Match(text, @"(\d+)\.(\d+)\.(\d+)");
        return m.Success && Version.TryParse(m.Value, out var v) ? v : null;
    }

    static string Text(Version v) => $"{v.Major}.{v.Minor}.{v.Build}";

    static bool IsLocal(string address) =>
        !address.StartsWith("http://", StringComparison.OrdinalIgnoreCase) &&
        !address.StartsWith("https://", StringComparison.OrdinalIgnoreCase);

    /// True when the last CheckAsync could not read the list (no network, a refusal, a broken list):
    /// the "Check for updates" button says so instead of "you have the newest version".
    public static bool LastCheckFailed { get; private set; }

    /// The newer version for this copy's edition, or null (none, no address, no network: silent).
    public static async Task<UpdateInfo?> CheckAsync(CancellationToken cancel = default)
    {
        LastCheckFailed = false;
        if (!Available)
            return null;
        try
        {
            string json;
            if (IsLocal(ServiceUrl))
            {
                json = await File.ReadAllTextAsync(ServiceUrl, cancel);
            }
            else
            {
                using var http = new HttpClient { Timeout = TimeSpan.FromSeconds(15) };
                json = await http.GetStringAsync(ServiceUrl + (ServiceUrl.Contains('?') ? "&" : "?") + "v=" + CurrentVersionText,
                                                 cancel);
            }
            using var doc = JsonDocument.Parse(json);
            var root = doc.RootElement;
            var latest = ParseVersion(root.GetProperty("version").GetString() ?? "");
            if (latest == null || CurrentVersion is not { } current)
            {
                LastCheckFailed = true;
                return null;
            }
            if (latest <= current)
                return null;
            // A newer version that this copy cannot take (no entry for its edition, no address, a bad
            // hash) is a list that could not be read, not "the newest version" (the judge, 11/12/2026).
            if (!root.TryGetProperty(AppPaths.Edition == "release" ? "release" : "testers", out var edition))
            {
                LastCheckFailed = true;
                return null;
            }
            var url = edition.GetProperty("url").GetString() ?? "";
            var sha = edition.GetProperty("sha256").GetString() ?? "";
            var size = edition.TryGetProperty("size", out var s) && s.TryGetInt64(out var n) ? n : 0;
            var notes = Lang.Pick(Get(root, "notes_en"), Get(root, "notes_pt"));
            if (notes.Length == 0)
                notes = Get(root, "notes_en");
            if (url.Length == 0 || sha.Length != 64)
            {
                LastCheckFailed = true;
                return null;
            }
            return new UpdateInfo(Text(latest), notes, url, sha.ToLowerInvariant(), size);
        }
        catch (Exception e) when (e is HttpRequestException or TaskCanceledException or IOException or JsonException
                                      or KeyNotFoundException or InvalidOperationException or UnauthorizedAccessException)
        {
            LastCheckFailed = true;
            return null;
        }
    }

    static string Get(JsonElement root, string name) =>
        root.TryGetProperty(name, out var value) && value.ValueKind == JsonValueKind.String ? value.GetString() ?? "" : "";

    /// Downloads, checks and unpacks the new version; returns the folder holding its SecondSon.exe.
    /// `progress` gets 0..1 while downloading. Throws with a message for the player when it fails.
    public static async Task<string> DownloadAsync(UpdateInfo update, IProgress<double>? progress, CancellationToken cancel)
    {
        Directory.CreateDirectory(UpdatesDir);
        var zip = Path.Combine(UpdatesDir, $"SecondSon-{update.Version}.zip");
        var part = zip + ".part";
        // The receiver sometimes ends a download early (10/12/2026: a zip cut short with an answer of
        // 200, several times in a row): a download that does not match the list's SHA-256 is fetched
        // again, three tries in all, before the update fails.
        for (var attempt = 1; ; attempt++)
        {
            if (IsLocal(update.Url))
            {
                File.Copy(update.Url, part, true);
                progress?.Report(1);
            }
            else
            {
                using var http = new HttpClient { Timeout = TimeSpan.FromMinutes(30) };
                HttpResponseMessage? response = null;
                try
                {
                    response = await http.GetAsync(update.Url, HttpCompletionOption.ResponseHeadersRead, cancel);
                    response.EnsureSuccessStatusCode();
                }
                catch (HttpRequestException) when (attempt < 3)
                {
                    response?.Dispose();
                    // no answer, or an error answer, before the body: the next try (the judge, 10/12/2026)
                    await Task.Delay(TimeSpan.FromSeconds(2 * attempt), cancel);
                    continue;
                }
                using var answer = response!;
                var total = response.Content.Headers.ContentLength ?? update.Size;
                await using (var from = await response.Content.ReadAsStreamAsync(cancel))
                await using (var to = new FileStream(part, FileMode.Create, FileAccess.Write, FileShare.None))
                {
                    var buffer = new byte[1 << 20];
                    long done = 0;
                    int read;
                    try
                    {
                        while ((read = await from.ReadAsync(buffer, cancel)) > 0)
                        {
                            await to.WriteAsync(buffer.AsMemory(0, read), cancel);
                            done += read;
                            if (total > 0)
                                progress?.Report(Math.Min(1.0, (double)done / total));
                        }
                    }
                    catch (Exception e) when (e is IOException or HttpRequestException && attempt < 3)
                    {
                        // a connection cut halfway: the check below fails and the next try starts
                    }
                }
            }
            string hash;
            await using (var file = File.OpenRead(part))
                hash = Convert.ToHexString(await SHA256.HashDataAsync(file, cancel)).ToLowerInvariant();
            if (hash == update.Sha256)
                break;
            File.Delete(part);
            if (attempt >= 3)
                throw new IOException(Lang.Pick("the download came out different from the published file (checksum)",
                                                "o download veio diferente do arquivo publicado (verificação)"));
            progress?.Report(0);
            await Task.Delay(TimeSpan.FromSeconds(2 * attempt), cancel);
        }
        File.Move(part, zip, true);
        var unpacked = Path.Combine(UpdatesDir, update.Version);
        if (Directory.Exists(unpacked))
            Directory.Delete(unpacked, true);
        ZipFile.ExtractToDirectory(zip, unpacked);
        var launcher = Directory.GetFiles(unpacked, "SecondSon.exe", SearchOption.AllDirectories).FirstOrDefault();
        if (launcher == null || !File.Exists(Path.Combine(Path.GetDirectoryName(launcher)!, "ssn.exe")))
            throw new IOException(Lang.Pick("the downloaded package has no SecondSon.exe and ssn.exe",
                                            "o pacote baixado não tem SecondSon.exe e ssn.exe"));
        return Path.GetDirectoryName(launcher)!;
    }

    /// Starts the script that copies `from` over this folder once the launcher has closed and opens
    /// the new launcher; the caller then closes the launcher.
    public static void ApplyAfterExit(string from)
    {
        var script = Path.Combine(UpdatesDir, "apply.ps1");
        File.WriteAllText(script, ApplyScript, new UTF8Encoding(true));
        var log = Path.Combine(UpdatesDir, "apply.log");
        var to = AppPaths.PlayDir;
        // What was unpacked: the folder right under local\updates that holds `from`.
        var top = Path.GetFullPath(UpdatesDir).TrimEnd(Path.DirectorySeparatorChar);
        var unpacked = Path.GetFullPath(from).TrimEnd(Path.DirectorySeparatorChar);
        while (Path.GetDirectoryName(unpacked) is { } parent &&
               !string.Equals(parent.TrimEnd(Path.DirectorySeparatorChar), top, StringComparison.OrdinalIgnoreCase))
            unpacked = parent;
        var info = new ProcessStartInfo("powershell.exe")
        {
            UseShellExecute = false,
            CreateNoWindow = true,
            WindowStyle = ProcessWindowStyle.Hidden,
        };
        foreach (var arg in new[] { "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", script,
                                    "-WaitFor", Environment.ProcessId.ToString(), "-From", from, "-To", to,
                                    "-Unpacked", unpacked, "-Log", log })
            info.ArgumentList.Add(arg);
        Process.Start(info);
    }

    // Waits for the launcher (and any port of this folder) to close, copies the new files over the
    // folder (robocopy: retries a file still held for a moment; never deletes anything), opens the
    // launcher again (the new one, or the old one if the copy failed) and removes what it downloaded.
    const string ApplyScript = """
        param([int]$WaitFor, [string]$From, [string]$To, [string]$Unpacked, [string]$Log)
        function Note($text) { Add-Content -Path $Log -Value ("{0:yyyy-MM-dd HH:mm:ss} {1}" -f (Get-Date), $text) }
        Note "update: from $From to $To, waiting for the launcher ($WaitFor) to close"
        Wait-Process -Id $WaitFor -Timeout 60 -ErrorAction SilentlyContinue
        $end = (Get-Date).AddSeconds(60)
        while ((Get-Date) -lt $end) {
            $open = Get-Process ssn, SecondSon -ErrorAction SilentlyContinue | Where-Object {
                $_.Path -and $_.Path.StartsWith($To, [StringComparison]::OrdinalIgnoreCase) }
            if (-not $open) { break }
            Start-Sleep -Milliseconds 500
        }
        & robocopy $From $To /E /R:10 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Null
        $code = $LASTEXITCODE
        Note "robocopy exit $code"
        if ($code -lt 8) {
            Note "update done"
            if ($Unpacked -and ((Split-Path $Unpacked -Parent) -eq (Split-Path $Log -Parent))) {
                Remove-Item -LiteralPath $Unpacked -Recurse -Force -ErrorAction SilentlyContinue
            }
            Get-ChildItem -Path (Split-Path $Log -Parent) -Filter 'SecondSon-*.zip' | Remove-Item -Force -ErrorAction SilentlyContinue
        } else {
            Note "UPDATE FAILED (robocopy exit $code): some files may already be the new version's; download the update again or unpack the zip over this folder"
        }
        Start-Process -FilePath (Join-Path $To 'SecondSon.exe') -WorkingDirectory $To
        """;
}
