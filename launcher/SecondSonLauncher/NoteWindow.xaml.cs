using System.Windows;
using SecondSonLauncher.Core;

namespace SecondSonLauncher;

/// Asked when the game closes: what the player saw go wrong, in their own words. Kept with the
/// session (Sessions.SaveNote).
public partial class NoteWindow : Window
{
    public NoteWindow(SessionSummary session)
    {
        InitializeComponent();
        var minutes = Math.Max(1, (int)Math.Round(session.Length.TotalMinutes));
        SummaryText.Text = Lang.Pick($"You played for {minutes} min and made {session.Marks} mark(s) with F8.",
                                     $"Você jogou por {minutes} min e fez {session.Marks} marca(s) com F8.");
        if (!session.ClosedCleanly)
            SummaryText.Text += Lang.Pick(" The game closed with a problem.", " O jogo fechou com problema.");
        SourceInitialized += (_, _) => MainWindow.UseDarkTitleBar(this);
        Loaded += (_, _) => NoteBox.Focus();
    }

    public string Note => NoteBox.Text;

    void Save(object sender, RoutedEventArgs e) => DialogResult = true;

    void Skip(object sender, RoutedEventArgs e) => DialogResult = false;
}
