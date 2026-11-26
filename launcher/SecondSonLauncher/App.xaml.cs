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
            MessageBox.Show(args.Exception.ToString(), "Launcher error", MessageBoxButton.OK, MessageBoxImage.Error);
            args.Handled = true;
        };
        Lang.Use(LauncherSettings.Load().Language);
        MainWindow = new MainWindow { DataContext = new MainViewModel() };
        MainWindow.Show();
    }
}
