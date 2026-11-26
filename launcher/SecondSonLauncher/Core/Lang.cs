using System.Globalization;
using System.Windows.Markup;

namespace SecondSonLauncher.Core;

/// The launcher's two languages: English and Brazilian Portuguese. Set once at start from the
/// player's choice (auto: Windows' display language).
public static class Lang
{
    public static bool Portuguese { get; private set; }

    public static void Use(string choice) =>
        Portuguese = choice == "pt" ||
                     (choice != "en" && CultureInfo.CurrentUICulture.TwoLetterISOLanguageName == "pt");

    public static string Pick(string en, string pt) => Portuguese && pt.Length > 0 ? pt : en;
}

/// In XAML: Text="{core:T En='Play', Pt='Jogar'}".
public sealed class T : MarkupExtension
{
    public string En { get; set; } = "";
    public string Pt { get; set; } = "";

    public override object ProvideValue(IServiceProvider serviceProvider) => Lang.Pick(En, Pt);
}
