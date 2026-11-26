using System.IO;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Interop;
using System.Windows.Media.Imaging;

namespace SecondSonLauncher;

public partial class MainWindow : Window
{
    public MainWindow()
    {
        InitializeComponent();
        // For test runs: SECONDSON_LAUNCHER_AT=left,top opens the window there (another screen).
        var at = Environment.GetEnvironmentVariable("SECONDSON_LAUNCHER_AT")?.Split(',');
        if (at is { Length: 2 } && double.TryParse(at[0], out var left) && double.TryParse(at[1], out var top))
        {
            WindowStartupLocation = WindowStartupLocation.Manual;
            Left = left;
            Top = top;
        }
        SourceInitialized += (_, _) => UseDarkTitleBar(this);
        UseGameIcon();
    }

    /// The title bar and taskbar icon: app.ico = the game's icon when publish.ps1 built it in (game art,
    /// not in the repo), otherwise the project's own SecondSonPC.ico under that name.
    void UseGameIcon()
    {
        try
        {
            Icon = BitmapFrame.Create(new Uri("pack://application:,,,/app.ico"));
        }
        catch (IOException)
        {
            // Built without the icon: Windows' default.
        }
    }

    /// Windows 10 20H1+ / 11: a dark title bar to match the window.
    public static void UseDarkTitleBar(Window window)
    {
        const int DwmwaUseImmersiveDarkMode = 20;
        var on = 1;
        DwmSetWindowAttribute(new WindowInteropHelper(window).Handle, DwmwaUseImmersiveDarkMode, ref on, sizeof(int));
    }

    [DllImport("dwmapi.dll")]
    static extern int DwmSetWindowAttribute(IntPtr hwnd, int attribute, ref int value, int size);
}
