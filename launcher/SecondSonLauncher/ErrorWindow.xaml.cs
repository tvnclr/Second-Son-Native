using System.Runtime.InteropServices;
using System.Windows;

namespace SecondSonLauncher;

/// The launcher's notice of an error nobody caught (App.DispatcherUnhandledException), in the
/// launcher's look instead of a Windows message box: the text can be selected and copied.
public partial class ErrorWindow : Window
{
    public ErrorWindow(Exception error)
    {
        InitializeComponent();
        DetailBox.Text = error.ToString();
        SourceInitialized += (_, _) => MainWindow.UseDarkTitleBar(this);
    }

    static bool _showing;

    /// Shows the notice over the launcher's window (or alone when it is not open yet). One at a time:
    /// an error while it is open is not shown again on top. Never throws; only when the themed window
    /// itself cannot open (its resources broken) does a plain Windows box say it instead.
    public static void Show(Exception error)
    {
        if (_showing)
            return;
        _showing = true;
        try
        {
            var window = new ErrorWindow(error);
            if (Application.Current?.MainWindow is { IsLoaded: true } owner)
                window.Owner = owner;
            else
                window.WindowStartupLocation = WindowStartupLocation.CenterScreen;
            window.ShowDialog();
        }
        catch (Exception)
        {
            MessageBox.Show(error.ToString(), "Launcher error", MessageBoxButton.OK, MessageBoxImage.Error);
        }
        finally
        {
            _showing = false;
        }
    }

    void CopyText(object sender, RoutedEventArgs e)
    {
        try
        {
            Clipboard.SetText(DetailBox.Text);
        }
        catch (COMException)
        {
        }
    }

    void CloseWindow(object sender, RoutedEventArgs e) => Close();
}
