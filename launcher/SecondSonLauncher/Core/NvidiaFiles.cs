using System.IO;
using System.Net.Http;
using System.Security.Cryptography;

namespace SecondSonLauncher.Core;

/// NVIDIA's own files for DLSS and its frame generation. Their licence does not suit a package of an
/// open-source port (docs\release.md), so the packages do not carry them: on the player's click the
/// launcher fetches them from NVIDIA's own GitHub repositories, at the exact versions the port was
/// built and tested with, checks each against its known SHA-256, and puts them beside ssn.exe.
/// The player accepts NVIDIA's licence with that click (the page links to it).
public static class NvidiaFiles
{
    public sealed record Item(string Name, string Url, string Sha256, long Size, string What);

    public static readonly Item[] Items =
    {
        new("nvngx_dlss.dll",
            "https://raw.githubusercontent.com/NVIDIA/DLSS/v310.9.16/lib/Windows_x86_64/rel/nvngx_dlss.dll",
            "d00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e", 58956912, "DLSS"),
        new("nvngx_dlssg.dll",
            "https://raw.githubusercontent.com/NVIDIA/DLSS/v310.9.16/lib/Windows_x86_64/rel/nvngx_dlssg.dll",
            "8d59d49b36410dd6b62fef2503a5871d347415bd85d943fa0848563a95dd50c7", 7506544, "DLSS Frame Generation"),
        new("NvLowLatencyVk.dll",
            "https://media.githubusercontent.com/media/NVIDIA-RTX/Streamline/v2.14.16/external/reflex-sdk-vk/lib/NvLowLatencyVk.dll",
            "2a77dc3e1c724b7eea5755be0ae7423752e79a2459fae72181a9f00e3507e5d6", 57840, "Reflex"),
    };

    public const string LicenseUrl = "https://github.com/NVIDIA/DLSS/blob/v310.9.16/LICENSE.txt";

    static string PathOf(Item item) => Path.Combine(AppPaths.PlayDir, item.Name);

    public static IReadOnlyList<Item> Missing() => Items.Where(i => !File.Exists(PathOf(i))).ToList();

    public static long MissingBytes => Missing().Sum(i => i.Size);

    /// Whether this PC has an NVIDIA card (by the names Windows gives its cards).
    public static bool NvidiaCard() => GpuList.Names().Any(n => n.Contains("NVIDIA", StringComparison.OrdinalIgnoreCase));

    /// Fetches what is missing. Null when every file is in place, else why not, in the player's
    /// language. `progress` gets the file's name and the share of all the bytes done (0 to 1).
    public static async Task<string?> Download(Action<string, double>? progress, CancellationToken cancel = default)
    {
        var missing = Missing();
        var total = Math.Max(1, missing.Sum(i => i.Size));
        long done = 0;
        try
        {
            using var http = new HttpClient { Timeout = TimeSpan.FromMinutes(20) };
            http.DefaultRequestHeaders.UserAgent.ParseAdd("SecondSonLauncher");
            foreach (var item in missing)
            {
                var target = PathOf(item);
                var part = target + ".part";
                using (var answer = await http.GetAsync(item.Url, HttpCompletionOption.ResponseHeadersRead, cancel))
                {
                    if (!answer.IsSuccessStatusCode)
                        return Lang.Pick($"NVIDIA's server answered {(int)answer.StatusCode} for {item.Name}",
                                         $"o servidor da NVIDIA respondeu {(int)answer.StatusCode} para {item.Name}");
                    await using var from = await answer.Content.ReadAsStreamAsync(cancel);
                    await using var to = new FileStream(part, FileMode.Create, FileAccess.Write, FileShare.None);
                    var buffer = new byte[1 << 20];
                    long got = 0;
                    int read;
                    while ((read = await from.ReadAsync(buffer, cancel)) > 0)
                    {
                        await to.WriteAsync(buffer.AsMemory(0, read), cancel);
                        got += read;
                        if (got > item.Size)
                            break;
                        progress?.Invoke(item.Name, (double)(done + got) / total);
                    }
                }
                // Only the exact file the port was tested with is kept.
                string hash;
                await using (var check = File.OpenRead(part))
                    hash = Convert.ToHexString(await SHA256.HashDataAsync(check, cancel)).ToLowerInvariant();
                if (hash != item.Sha256)
                {
                    File.Delete(part);
                    return Lang.Pick($"{item.Name} did not arrive whole (try again)", $"{item.Name} não chegou inteiro (tente de novo)");
                }
                File.Move(part, target, true);
                done += item.Size;
            }
            return null;
        }
        catch (Exception e) when (e is HttpRequestException or TaskCanceledException or IOException or UnauthorizedAccessException)
        {
            foreach (var item in missing)
            {
                try { File.Delete(PathOf(item) + ".part"); } catch (IOException) { }
            }
            return Lang.Pick("the download failed (" + e.Message + ")", "o download falhou (" + e.Message + ")");
        }
    }
}
