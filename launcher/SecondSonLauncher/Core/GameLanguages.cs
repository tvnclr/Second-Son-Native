using System.Globalization;
using System.IO;

namespace SecondSonLauncher.Core;

/// One language of the game: the PS4's number (what --game_language and --game_voice_language take),
/// the name in the game's file names, and how the language calls itself (as the PS4's own list does).
public sealed record GameLanguage(int Number, string Name, string Label);

/// The languages a copy of the game carries. The game turns the console's language number into a
/// name with a table in its program (in the PS4's order: the number is the place in the table) and
/// opens art\cache\lang_<name>_text.xpps for the menus and subtitles and lang_<name>_audio.xpps for
/// the voices. A copy carries only some: the US disc English, French, Brazilian Portuguese and Latin
/// American Spanish; the EU copy 15, five of them with text only (no voices).
public static class GameLanguages
{
    public const int English = 1;

    static readonly (string Name, string Label)[] Table =
    {
        ("japanese", "日本語"),                     // 0
        ("english", "English (US)"),               // 1
        ("french", "Français"),                    // 2
        ("spanish", "Español (España)"),           // 3
        ("german", "Deutsch"),                     // 4
        ("italian", "Italiano"),                   // 5
        ("dutch", "Nederlands"),                   // 6
        ("portuguese", "Português (Portugal)"),    // 7
        ("russian", "Русский"),                    // 8
        ("korean", "한국어"),                       // 9
        ("chinese", "中文 (繁體)"),                 // 10
        ("chinese_s", "中文 (简体)"),               // 11
        ("finnish", "Suomi"),                      // 12
        ("swedish", "Svenska"),                    // 13
        ("danish", "Dansk"),                       // 14
        ("norwegian", "Norsk"),                    // 15
        ("polish", "Polski"),                      // 16
        ("brazilian", "Português (Brasil)"),       // 17
        ("british", "English (UK)"),               // 18
        ("turkish", "Türkçe"),                     // 19
        ("latino", "Español (Latinoamérica)"),     // 20
        ("arabic", "العربية"),                     // 21
        ("quebecois", "Français (Canada)"),        // 22
    };

    /// The text languages (a lang_<name>_text.xpps file) and the voice languages (lang_<name>_audio.xpps)
    /// of the game in this folder, each sorted by name. Empty lists when the folder has no art\cache.
    public static (IReadOnlyList<GameLanguage> Text, IReadOnlyList<GameLanguage> Voice) Find(string? gameFolder)
    {
        var text = new List<GameLanguage>();
        var voice = new List<GameLanguage>();
        if (string.IsNullOrWhiteSpace(gameFolder))
            return (text, voice);
        var cache = Path.Combine(gameFolder, "art", "cache");
        if (!Directory.Exists(cache))
            return (text, voice);
        for (var n = 0; n < Table.Length; n++)
        {
            var language = new GameLanguage(n, Table[n].Name, Table[n].Label);
            if (Carries(cache, language.Name, "text"))
                text.Add(language);
            // The voice setting's 0 means "the same as the text", so Japanese voices (0) cannot be
            // chosen apart; no copy known here has them.
            if (n != 0 && Carries(cache, language.Name, "audio"))
                voice.Add(language);
        }
        var byLabel = StringComparer.Create(CultureInfo.InvariantCulture, ignoreCase: true);
        text.Sort((a, b) => byLabel.Compare(a.Label, b.Label));
        voice.Sort((a, b) => byLabel.Compare(a.Label, b.Label));
        return (text, voice);
    }

    static bool Carries(string cache, string name, string kind)
    {
        var file = new FileInfo(Path.Combine(cache, $"lang_{name}_{kind}.xpps"));
        return file.Exists && file.Length > 0;
    }

    /// The language to start with: Windows' own when the copy carries it (pt-BR: Brazilian Portuguese,
    /// else Portuguese from Portugal), else English, else the first the copy has.
    public static int Default(IReadOnlyList<GameLanguage> carried, CultureInfo windows)
    {
        foreach (var n in Candidates(windows))
            if (carried.Any(l => l.Number == n))
                return n;
        if (carried.Any(l => l.Number == English))
            return English;
        return carried.Count > 0 ? carried[0].Number : English;
    }

    /// The game's languages closest to a Windows language, best first.
    static int[] Candidates(CultureInfo windows)
    {
        var region = windows.Name.Length > 3 ? windows.Name[3..] : "";
        return windows.TwoLetterISOLanguageName switch
        {
            "pt" => region == "BR" ? new[] { 17, 7 } : new[] { 7, 17 },
            "en" => region is "US" or "" ? new[] { 1, 18 } : new[] { 18, 1 },
            "es" => region == "ES" || region == "" ? new[] { 3, 20 } : new[] { 20, 3 },
            "fr" => region == "CA" ? new[] { 22, 2 } : new[] { 2, 22 },
            "zh" => windows.Name.Contains("Hant", StringComparison.Ordinal) || region is "TW" or "HK" or "MO"
                ? new[] { 10, 11 }
                : new[] { 11, 10 },
            "ja" => new[] { 0 },
            "de" => new[] { 4 },
            "it" => new[] { 5 },
            "nl" => new[] { 6 },
            "ru" => new[] { 8 },
            "ko" => new[] { 9 },
            "fi" => new[] { 12 },
            "sv" => new[] { 13 },
            "da" => new[] { 14 },
            "nb" or "nn" or "no" => new[] { 15 },
            "pl" => new[] { 16 },
            "tr" => new[] { 19 },
            "ar" => new[] { 21 },
            _ => Array.Empty<int>(),
        };
    }
}
