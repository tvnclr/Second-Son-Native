using System.Runtime.InteropServices;

namespace SecondSonLauncher.Core;

/// The refresh rate of the screen the game opens on, as the port picks it (--display: 0 = Windows'
/// main screen, N = the N-th from the left). Frame generation needs it: AMD's kit shows at most the
/// screen's rate, so the game is held at half of it (docs\fsr.md "Frame generation and the limit").
public static class DisplayRate
{
    public static int Of(int display)
    {
        try
        {
            var monitors = new List<(int Left, bool Primary, string Device)>();
            EnumDisplayMonitors(IntPtr.Zero, IntPtr.Zero, (monitor, _, _, _) =>
            {
                var info = new MONITORINFOEX { cbSize = Marshal.SizeOf<MONITORINFOEX>() };
                if (GetMonitorInfo(monitor, ref info))
                    monitors.Add((info.rcMonitor.Left, (info.dwFlags & 1) != 0, info.szDevice));
                return true;
            }, IntPtr.Zero);
            if (monitors.Count == 0)
                return 0;
            var ordered = monitors.OrderBy(m => m.Left).ToList();
            var chosen = display >= 1 && display <= ordered.Count ? ordered[display - 1]
                                                                   : monitors.FirstOrDefault(m => m.Primary);
            var mode = new DEVMODE { dmSize = (short)Marshal.SizeOf<DEVMODE>() };
            return chosen.Device != null && EnumDisplaySettings(chosen.Device, -1, ref mode) ? mode.dmDisplayFrequency : 0;
        }
        catch (Exception e) when (e is DllNotFoundException or EntryPointNotFoundException)
        {
            return 0;
        }
    }

    delegate bool MonitorEnumProc(IntPtr monitor, IntPtr dc, IntPtr rect, IntPtr data);

    [StructLayout(LayoutKind.Sequential)]
    struct RECT { public int Left, Top, Right, Bottom; }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct MONITORINFOEX
    {
        public int cbSize;
        public RECT rcMonitor, rcWork;
        public int dwFlags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string szDevice;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct DEVMODE
    {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmDeviceName;
        public short dmSpecVersion, dmDriverVersion, dmSize, dmDriverExtra;
        public int dmFields, dmPositionX, dmPositionY, dmDisplayOrientation, dmDisplayFixedOutput;
        public short dmColor, dmDuplex, dmYResolution, dmTTOption, dmCollate;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string dmFormName;
        public short dmLogPixels;
        public int dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFlags, dmDisplayFrequency;
    }

    [DllImport("user32.dll")]
    static extern bool EnumDisplayMonitors(IntPtr dc, IntPtr clip, MonitorEnumProc callback, IntPtr data);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern bool GetMonitorInfo(IntPtr monitor, ref MONITORINFOEX info);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    static extern bool EnumDisplaySettings(string device, int mode, ref DEVMODE devmode);
}
