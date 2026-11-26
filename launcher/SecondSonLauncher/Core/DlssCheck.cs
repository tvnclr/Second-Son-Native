using System.IO;

namespace SecondSonLauncher.Core;

/// Whether DLSS can run: the port's bridge (ssn_dlss.dll, next to ssn.exe) and NVIDIA's own
/// nvngx_dlss.dll, in the folder local\ssn.cfg names as dlss_dir or next to ssn.exe. The port checks
/// the card and the driver itself when it starts; this only tells the player early.
public static class DlssCheck
{
    public static (bool Ready, string Text) Check()
    {
        if (!File.Exists(AppPaths.DlssBridge))
            return (false, "DLSS is not in this copy of the port (ssn_dlss.dll is missing). The game runs without it.");
        var folder = PortConfig.Read("dlss_dir");
        var found = (folder != null && File.Exists(Path.Combine(folder, "nvngx_dlss.dll"))) ||
                    File.Exists(Path.Combine(AppPaths.PlayDir, "nvngx_dlss.dll"));
        return found
            ? (true, "Ready: NVIDIA's DLSS file is in place.")
            : (false, "NVIDIA's nvngx_dlss.dll was not found. The game runs without DLSS.");
    }
}
