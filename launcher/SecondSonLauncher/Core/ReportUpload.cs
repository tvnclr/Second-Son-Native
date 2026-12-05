using System.IO;
using System.Net.Http;
using System.Text;
using System.Text.Json;

namespace SecondSonLauncher.Core;

/// Sends a tester's report zip (Reports.Create) to the developer's receiver, when this copy names
/// one: the address in report-service.txt beside the launcher (a testers' package has it; a release
/// package and a copy without the file do not, and then the report stays a file to send by hand).
/// The receiver (tools\report-service\worker.js) takes the zip in parts of 20 MiB and holds it until
/// the developer's PC fetches it. There is no key here: anyone can send, nobody but the developer
/// can read.
public static class ReportUpload
{
    const int PartBytes = 20 * 1024 * 1024;
    const int MostParts = 8;

    /// The receiver's address ("https://..."), or "" when this copy has none.
    public static string ServiceUrl { get; } = ReadServiceUrl();
    public static bool Available => ServiceUrl.Length > 0;

    static string ReadServiceUrl()
    {
        try
        {
            var file = Path.Combine(AppContext.BaseDirectory, "report-service.txt");
            if (!File.Exists(file))
                return "";
            var url = File.ReadAllText(file).Trim().TrimEnd('/');
            return Uri.TryCreate(url, UriKind.Absolute, out var parsed) && parsed.Scheme == Uri.UriSchemeHttps ? url : "";
        }
        catch (Exception e) when (e is IOException or UnauthorizedAccessException)
        {
            return "";
        }
    }

    /// Sends the file. Returns null when the receiver has it, else why not, in the player's language.
    /// `progress` gets (part, parts) before each part goes.
    public static async Task<string?> Send(string zip, Action<int, int>? progress, CancellationToken cancel = default)
    {
        if (!Available)
            return Lang.Pick("this copy has no address to send to", "esta cópia não tem para onde enviar");
        var size = new FileInfo(zip).Length;
        var parts = (int)((size + PartBytes - 1) / PartBytes);
        if (size == 0 || parts > MostParts)
            return Lang.Pick($"the report is too large to send ({size / (1024 * 1024)} MB)",
                             $"o relatório é grande demais para enviar ({size / (1024 * 1024)} MB)");
        var id = Guid.NewGuid().ToString("N");
        try
        {
            using var http = new HttpClient { Timeout = TimeSpan.FromMinutes(15) };
            http.DefaultRequestHeaders.Add("X-SSN-Report", "1");
            await using var file = new FileStream(zip, FileMode.Open, FileAccess.Read, FileShare.Read);
            var buffer = new byte[PartBytes];
            for (var part = 0; part < parts; part++)
            {
                progress?.Invoke(part + 1, parts);
                var read = 0;
                while (read < buffer.Length)
                {
                    var got = await file.ReadAsync(buffer.AsMemory(read, buffer.Length - read), cancel);
                    if (got == 0)
                        break;
                    read += got;
                }
                using var body = new ByteArrayContent(buffer, 0, read);
                using var answer = await http.PutAsync($"{ServiceUrl}/report/{id}/{part}", body, cancel);
                if (!answer.IsSuccessStatusCode)
                    return Refusal((int)answer.StatusCode);
            }
            var said = JsonSerializer.Serialize(new
            {
                parts,
                size,
                name = Path.GetFileName(zip),
                version = AppPaths.VersionLine,
            });
            // The receiver's storage may show the last part a little after it took it: a refusal of
            // "done" is asked again for up to a minute before it counts.
            for (var attempt = 0; ; attempt++)
            {
                using var done = await http.PostAsync($"{ServiceUrl}/report/{id}/done",
                                                      new StringContent(said, Encoding.UTF8, "application/json"), cancel);
                if (done.IsSuccessStatusCode)
                    return null;
                if ((int)done.StatusCode != 400 || attempt >= 11)
                    return Refusal((int)done.StatusCode);
                await Task.Delay(TimeSpan.FromSeconds(5), cancel);
            }
        }
        catch (Exception e) when (e is HttpRequestException or TaskCanceledException or IOException)
        {
            return Lang.Pick("no connection to the receiver (" + e.Message + ")", "sem conexão com o destino (" + e.Message + ")");
        }
    }

    static string Refusal(int status) => status switch
    {
        429 => Lang.Pick("too many reports sent from here today", "muitos relatórios enviados daqui hoje"),
        507 => Lang.Pick("the developer's inbox is full for now", "a caixa de entrada do desenvolvedor está cheia por enquanto"),
        413 => Lang.Pick("the report is too large", "o relatório é grande demais"),
        _ => Lang.Pick($"the receiver answered {status}", $"o destino respondeu {status}"),
    };
}
