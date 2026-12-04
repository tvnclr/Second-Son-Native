using System.Windows;
using SecondSonLauncher.Core;
using SecondSonLauncher.ViewModels;

namespace SecondSonLauncher;

public partial class App : Application
{
    protected override void OnStartup(StartupEventArgs e)
    {
        base.OnStartup(e);
        DispatcherUnhandledException += (_, args) =>
        {
            // In the launcher's look (ErrorWindow), the text selectable; the launcher keeps running.
            args.Handled = true;
            ErrorWindow.Show(args.Exception);
        };
        Lang.Use(LauncherSettings.Load().Language);
        MainWindow = new MainWindow { DataContext = new MainViewModel() };
        MainWindow.Show();
    }
}
