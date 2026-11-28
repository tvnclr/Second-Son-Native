using System.IO;
namespace SecondSonLauncher.Core;

public enum IssueLevel { Ok, Warning, Error }

public sealed record Issue(IssueLevel Level, string Text);

public sealed record GameReport(
    bool Found,
    string Folder,
    string Title,
    string TitleId,
    string ContentId,
    string Version,
    string? UpdateFolder,
    string? UpdateVersion,
    string? Background,
    IReadOnlyList<GameLanguage> TextLanguages,
    IReadOnlyList<GameLanguage> VoiceLanguages,
    IReadOnlyList<Issue> Issues)
{
    public bool HasErrors => Issues.Any(i => i.Level == IssueLevel.Error);
    public bool HasWarnings => Issues.Any(i => i.Level == IssueLevel.Warning);
    public bool Ready => Found && !HasErrors;

    /// "US copy (CUSA00223), update 1.07", in the launcher's language; empty when no game was found.
    public string CopyName
    {
        get
        {
            if (!Found)
                return "";
            var copy = GameInspector.CopyLabel(TitleId) + (TitleId.Length > 0 ? $" ({TitleId})" : "");
            return copy + ", " + (UpdateVersion == null
                ? Lang.Pick("no update", "sem atualização")
                : Lang.Pick("update ", "atualização ") + GameInspector.ShortVersion(UpdateVersion));
        }
    }
}

/// Checks a game folder the way this build needs it: eboot.bin, the right game (the EU copy CUSA00004
/// or the US copy CUSA00223), its update 1.07 (in a -patch / -UPDATE folder next to it, or the one
/// chosen), and files that are not empty.
public static class GameInspector
{
    public const string EuTitleId = "CUSA00004";
    public const string UsTitleId = "CUSA00223";
    public static readonly string[] SupportedSerials = { EuTitleId, UsTitleId };

    /// PKG Extractor 1.0 wrote zeros instead of data for parts of packages over 2 GB (fixed in 1.1);
    /// the game then crashed right after loading its language files. These files show it fastest.
    static readonly string[] SampleFiles =
    {
        @"art\cache\all_shaders.xpps",
        @"art\cache\lang_english_text.xpps",
        @"art\cache\lang_portuguese_text.xpps",
        @"art\cache\lang_brazilian_text.xpps",
        @"art\cache\a1.xpps",
    };

    /// "EU copy" / "US copy" in the launcher's language.
    public static string CopyLabel(string titleId) => titleId switch
    {
        EuTitleId => Lang.Pick("EU copy", "cópia europeia"),
        UsTitleId => Lang.Pick("US copy", "cópia estadunidense"),
        _ => Lang.Pick("copy", "cópia"),
    };

    /// The other copy of the same game: the EU one for the US one and the other way round.
    public static string? OtherCopy(string titleId) => titleId switch
    {
        EuTitleId => UsTitleId,
        UsTitleId => EuTitleId,
        _ => null,
    };

    /// "01.07" -> "1.07".
    public static string ShortVersion(string version) =>
        version.Length > 1 && version[0] == '0' && char.IsDigit(version[1]) ? version[1..] : version;

    /// The title id in a game or update folder's param.sfo, or "" when it has none.
    public static string TitleIdOf(string? folder) =>
        string.IsNullOrWhiteSpace(folder) ? "" : SfoReader.Read(Path.Combine(folder, "sce_sys", "param.sfo")).GetValueOrDefault("TITLE_ID", "");

    public static GameReport Inspect(string? folder, string? updateFolder = null)
    {
        var issues = new List<Issue>();
        var none = Array.Empty<GameLanguage>();
        if (string.IsNullOrWhiteSpace(folder) || !Directory.Exists(folder))
        {
            issues.Add(new(IssueLevel.Error, Lang.Pick("Choose the game folder: the one that holds eboot.bin and sce_sys.",
                                                       "Escolha a pasta do jogo: a que tem o eboot.bin e a sce_sys.")));
            return new GameReport(false, folder ?? "", "inFAMOUS Second Son", "", "", "", null, null, null, none, none, issues);
        }
        if (!File.Exists(Path.Combine(folder, "eboot.bin")))
        {
            issues.Add(new(IssueLevel.Error, Lang.Pick("This folder has no eboot.bin. Choose the game's own folder.",
                                                       "Esta pasta não tem o eboot.bin. Escolha a pasta do próprio jogo.")));
            return new GameReport(false, folder, "inFAMOUS Second Son", "", "", "", null, null, null, none, none, issues);
        }

        var sfo = SfoReader.Read(Path.Combine(folder, "sce_sys", "param.sfo"));
        var title = sfo.GetValueOrDefault("TITLE", "inFAMOUS Second Son").Replace("™", "");
        var titleId = sfo.GetValueOrDefault("TITLE_ID", "");
        var contentId = sfo.GetValueOrDefault("CONTENT_ID", "");
        var version = sfo.GetValueOrDefault("APP_VER") ?? sfo.GetValueOrDefault("VERSION", "");

        if (sfo.GetValueOrDefault("CATEGORY") == "gp")
        {
            issues.Add(new(IssueLevel.Error, Lang.Pick(
                "This is the update's folder, not the game's. Choose the game's own folder as the game folder, and this one as the update's.",
                "Esta é a pasta da atualização, não a do jogo. Escolha a pasta do próprio jogo como pasta do jogo, e esta como a da atualização.")));
            return new GameReport(false, folder, title, titleId, contentId, version, null, null, null, none, none, issues);
        }
        if (sfo.GetValueOrDefault("CATEGORY") == "ac" || contentId.Contains("UNLOCK", StringComparison.Ordinal))
            issues.Add(new(IssueLevel.Error, Lang.Pick(
                "The game's sce_sys folder was overwritten by a DLC package. Extract the base game again " +
                "into an empty folder (DLCs go to their own folder).",
                "A pasta sce_sys do jogo foi substituída pela de uma DLC. Extraia o jogo de novo numa pasta " +
                "vazia (as DLCs vão para uma pasta só delas).")));
        else if (titleId.Length > 0 && !SupportedSerials.Contains(titleId))
            issues.Add(new(IssueLevel.Warning, Lang.Pick(
                $"{titleId} is not inFAMOUS Second Son (CUSA00004 / CUSA00223); this build is made for that game only.",
                $"{titleId} não é o inFAMOUS Second Son (CUSA00004 / CUSA00223); este port é feito só para ele.")));

        var update = !string.IsNullOrWhiteSpace(updateFolder) && Directory.Exists(Path.Combine(updateFolder, "sce_sys"))
            ? updateFolder
            : FindUpdateFolder(folder);
        string? updateVersion = null;
        if (update == null)
        {
            var stem = Path.GetFileName(folder.TrimEnd(Path.DirectorySeparatorChar));
            if (stem.EndsWith("-app", StringComparison.OrdinalIgnoreCase))
                stem = stem[..^4];
            issues.Add(new(IssueLevel.Error, Lang.Pick(
                $"Update 1.07 is missing, and the game needs it. Put the update's folder next to the game's, " +
                $"named \"{stem}-patch\", or choose it in Game and saves.",
                $"Falta a atualização 1.07, e o jogo precisa dela. Coloque a pasta da atualização ao lado da do jogo, " +
                $"com o nome \"{stem}-patch\", ou escolha-a em Jogo e saves.")));
        }
        else
        {
            var usfo = SfoReader.Read(Path.Combine(update, "sce_sys", "param.sfo"));
            updateVersion = usfo.GetValueOrDefault("APP_VER") ?? "";
            version = updateVersion.Length > 0 ? updateVersion : version;
            var updateId = usfo.GetValueOrDefault("TITLE_ID", "");
            if (titleId.Length == 0)
                titleId = updateId; // the port takes the update's when the game's has none (Runtime::TitleId)
            if (updateId.Length > 0 && updateId != titleId)
                issues.Add(new(IssueLevel.Error, Lang.Pick(
                    $"The update is of another copy ({CopyLabel(updateId)}, {updateId}); this game is the {CopyLabel(titleId)} " +
                    $"({titleId}). Choose the update of {titleId}.",
                    $"A atualização é de outra cópia ({CopyLabel(updateId)}, {updateId}); este jogo é a {CopyLabel(titleId)} " +
                    $"({titleId}). Escolha a atualização da {titleId}.")));
            else if (updateVersion != "01.07")
                issues.Add(new(IssueLevel.Error, Lang.Pick(
                    $"The update is version {ShortVersion(updateVersion)}; the game needs update 1.07.",
                    $"A atualização é a versão {ShortVersion(updateVersion)}; o jogo precisa da atualização 1.07.")));
        }

        var empty = SampleFiles
            .SelectMany(f => new[] { Path.Combine(folder, f), update == null ? null : Path.Combine(update, f) })
            .Where(p => p != null && File.Exists(p) && IsZeroFilled(p!, sample: true))
            .Select(p => Path.GetFileName(p!))
            .Distinct()
            .ToList();
        if (empty.Count > 0)
            issues.Add(new(IssueLevel.Error, Lang.Pick(
                $"Some game files are empty ({string.Join(", ", empty)}). PKG Extractor 1.0 does this with " +
                "packages over 2 GB: extract the PKGs again with version 1.1 or newer.",
                $"Alguns arquivos do jogo estão vazios ({string.Join(", ", empty)}). O PKG Extractor 1.0 faz isso com " +
                "pacotes de mais de 2 GB: extraia os PKGs de novo com a versão 1.1 ou mais nova.")));

        var (text, voice) = GameLanguages.Find(folder);
        if (text.Count == 0)
            issues.Add(new(IssueLevel.Warning, Lang.Pick(
                "No language files in art\\cache (lang_..._text.xpps): the game may not start.",
                "Nenhum arquivo de idioma em art\\cache (lang_..._text.xpps): o jogo pode não abrir.")));

        if (issues.Count == 0)
            issues.Add(new(IssueLevel.Ok, Lang.Pick("Game files look good.", "Os arquivos do jogo estão certos.")));

        var background = new[] { update, folder }
            .Where(d => d != null)
            .SelectMany(d => new[] { Path.Combine(d!, "sce_sys", "pic1.png"), Path.Combine(d!, "sce_sys", "pic0.png") })
            .FirstOrDefault(File.Exists);

        return new GameReport(true, folder, title, titleId, contentId, version, update, updateVersion, background,
                              text, voice, issues);
    }

    public static string? FindUpdateFolder(string folder)
    {
        var trimmed = folder.TrimEnd(Path.DirectorySeparatorChar);
        // "CUSA00223-app" (as PS4 dumping tools name the game) has its update as "CUSA00223-patch".
        var stems = new List<string> { trimmed };
        if (trimmed.EndsWith("-app", StringComparison.OrdinalIgnoreCase))
            stems.Add(trimmed[..^4]);
        foreach (var stem in stems)
        {
            foreach (var suffix in new[] { "-UPDATE", "-patch" })
            {
                var candidate = stem + suffix;
                if (File.Exists(Path.Combine(candidate, "eboot.bin")) || Directory.Exists(Path.Combine(candidate, "sce_sys")))
                    return candidate;
            }
        }
        return null;
    }

    /// Reads every file of the game and its update and lists the ones that hold only zeros.
    public static Task<List<string>> FindEmptyFilesAsync(string folder, IProgress<string> progress,
                                                         CancellationToken cancel) => Task.Run(() =>
    {
        var roots = new[] { folder, FindUpdateFolder(folder) }.Where(r => r != null).Select(r => r!).ToList();
        var files = roots.SelectMany(r => Directory.EnumerateFiles(r, "*", SearchOption.AllDirectories)).ToList();
        var empty = new List<string>();
        for (var i = 0; i < files.Count; i++)
        {
            cancel.ThrowIfCancellationRequested();
            var f = files[i];
            // psreserved.dat is all zeros in every game.
            if (!f.EndsWith("psreserved.dat", StringComparison.OrdinalIgnoreCase) && IsZeroFilled(f, sample: false))
                empty.Add(Path.GetRelativePath(Path.GetDirectoryName(folder)!, f));
            if (i % 25 == 0)
                progress.Report($"Checking {i + 1} of {files.Count} files...");
        }
        return empty;
    }, cancel);

    /// sample = only the first and last 256 KB (fast); otherwise the whole file.
    static bool IsZeroFilled(string path, bool sample)
    {
        const int block = 256 * 1024;
        try
        {
            using var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, block);
            if (fs.Length == 0)
                return false;
            var buf = new byte[block];
            if (sample)
            {
                if (!ZeroBlock(fs, buf))
                    return false;
                if (fs.Length > block)
                {
                    fs.Seek(Math.Max(block, fs.Length - block), SeekOrigin.Begin);
                    return ZeroBlock(fs, buf);
                }
                return true;
            }
            int n;
            while ((n = fs.Read(buf, 0, buf.Length)) > 0)
                if (buf.AsSpan(0, n).IndexOfAnyExcept((byte)0) >= 0)
                    return false;
            return true;
        }
        catch (IOException)
        {
            return false;
        }
        catch (UnauthorizedAccessException)
        {
            return false;
        }
    }

    static bool ZeroBlock(FileStream fs, byte[] buf)
    {
        var n = fs.Read(buf, 0, buf.Length);
        return buf.AsSpan(0, n).IndexOfAnyExcept((byte)0) < 0;
    }
}
