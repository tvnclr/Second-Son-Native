using System.IO;
using System.Net.Http;
using System.Windows;
using SecondSonLauncher.Core;

namespace SecondSonLauncher;

/// Offers a newer version (Core\Updates): Ignore (this version is not offered again), See what
/// changed (the notes, in place; then only Ignore and Update are left) and Update (downloads, then
/// the launcher closes, the new files go over the old ones and the new launcher opens).
public partial class UpdateWindow : Window
{
    readonly UpdateInfo _update;
    CancellationTokenSource? _download;

    /// The player chose Ignore.
    public bool Ignored { get; private set; }

    public UpdateWindow(UpdateInfo update)
    {
        InitializeComponent();
        _update = update;
        TitleText.Text = Lang.Pick($"Version {update.Version} is out", $"Saiu a versão {update.Version}");
        var size = update.Size > 0 ? $" ({update.Size / (1024 * 1024)} MB)" : "";
        SummaryText.Text = Lang.Pick(
            $"You have {Updates.CurrentVersionText}. Updating downloads the new version{size} and replaces the launcher and the port; your saves and settings stay.",
            $"Você tem a {Updates.CurrentVersionText}. Atualizar baixa a versão nova{size} e troca o launcher e o port; os seus saves e ajustes ficam.");
        NotesText.Text = update.Notes.Length > 0
            ? update.Notes
            : Lang.Pick("No notes came with this version.", "Esta versão veio sem notas.");
        SourceInitialized += (_, _) => MainWindow.UseDarkTitleBar(this);
    }

    void ShowNotes(object sender, RoutedEventArgs e)
    {
        NotesBox.Visibility = Visibility.Visible;
        NotesButton.Visibility = Visibility.Collapsed;
    }

    void Ignore(object sender, RoutedEventArgs e)
    {
        if (_download != null) // while downloading the grey button cancels
        {
            _download.Cancel();
            return;
        }
        Ignored = true;
        DialogResult = false;
    }

    async void Update(object sender, RoutedEventArgs e)
    {
        if (Core.GameRunner.PortIsOpen())
        {
            ProgressPanel.Visibility = Visibility.Visible;
            ProgressText.Text = Lang.Pick("Close the game first.", "Feche o jogo antes.");
            return;
        }
        _download = new CancellationTokenSource();
        UpdateButton.IsEnabled = false;
        NotesButton.IsEnabled = false;
        IgnoreButton.Content = Lang.Pick("Cancel", "Cancelar");
        ProgressPanel.Visibility = Visibility.Visible;
        ProgressText.Text = Lang.Pick("Downloading...", "Baixando...");
        var progress = new Progress<double>(done =>
        {
            Bar.Value = done;
            ProgressText.Text = Lang.Pick($"Downloading... {done * 100:0}%", $"Baixando... {done * 100:0}%");
        });
        try
        {
            var folder = await Updates.DownloadAsync(_update, progress, _download.Token);
            ProgressText.Text = Lang.Pick("Installing: the launcher closes and opens again by itself.",
                                          "Instalando: o launcher fecha e abre de novo sozinho.");
            Updates.ApplyAfterExit(folder);
            await Task.Delay(600);
            Application.Current.Shutdown();
        }
        catch (Exception error) when (error is IOException or HttpRequestException or OperationCanceledException
                                          or UnauthorizedAccessException or InvalidDataException)
        {
            ProgressText.Text = error is OperationCanceledException
                ? Lang.Pick("Download cancelled.", "Download cancelado.")
                : Lang.Pick("The update failed: ", "A atualização falhou: ") + error.Message;
            Bar.Value = 0;
            UpdateButton.IsEnabled = true;
            NotesButton.IsEnabled = true;
            IgnoreButton.Content = Lang.Pick("Ignore", "Ignorar");
        }
        finally
        {
            _download?.Dispose();
            _download = null;
        }
    }
}
