# Opens the launcher from local\play on another screen and saves pictures of its own window (never the
# whole screen): the home page, then each settings section. For checking the screens after a change.
#   .\launcher\shot.ps1 [-Screen 2] [-Out out\launcher]
#   .\launcher\shot.ps1 -Play [-Seconds 45]   # also presses Play, lets the game run, closes it and
#                                               # pictures the question the launcher asks afterwards
param([int]$Screen = 2, [string]$Out = "out\launcher", [switch]$Play, [int]$Seconds = 45)
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
Add-Type -AssemblyName System.Windows.Forms, System.Drawing, UIAutomationClient, UIAutomationTypes
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class LauncherWindow {
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr window, IntPtr dc, uint flags);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr window, out RECT rect);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    public struct RECT { public int Left, Top, Right, Bottom; }
    public delegate bool Each(IntPtr window, IntPtr data);
    [DllImport("user32.dll")] public static extern bool EnumWindows(Each each, IntPtr data);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr window);
    // Every visible top-level window of a process.
    public static System.Collections.Generic.List<IntPtr> Of(uint process) {
        var found = new System.Collections.Generic.List<IntPtr>();
        EnumWindows((window, data) => {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner == process && IsWindowVisible(window)) found.Add(window);
            return true;
        }, IntPtr.Zero);
        return found;
    }
}
"@
[void][LauncherWindow]::SetProcessDPIAware()
$screens = [System.Windows.Forms.Screen]::AllScreens | Sort-Object { $_.Bounds.Left }
$target = $screens[[Math]::Min($Screen, $screens.Count) - 1].Bounds
$env:SECONDSON_LAUNCHER_AT = "$($target.Left + 60),$($target.Top + 60)"
if (-not [IO.Path]::IsPathRooted($Out)) { $Out = Join-Path $root $Out } # .NET saves relative to its own folder
New-Item -ItemType Directory -Force $Out | Out-Null
$launcher = Start-Process -FilePath "local\play\SecondSon.exe" -PassThru
$env:SECONDSON_LAUNCHER_AT = $null
for ($i = 0; $i -lt 50 -and $launcher.MainWindowHandle -eq 0; $i++) { Start-Sleep -Milliseconds 200; $launcher.Refresh() }
Start-Sleep -Seconds 2

function Save-Shot([string]$name) {
    $rect = New-Object LauncherWindow+RECT
    [void][LauncherWindow]::GetWindowRect($launcher.MainWindowHandle, [ref]$rect)
    $bitmap = New-Object Drawing.Bitmap ($rect.Right - $rect.Left), ($rect.Bottom - $rect.Top)
    $graphics = [Drawing.Graphics]::FromImage($bitmap)
    $dc = $graphics.GetHdc()
    [void][LauncherWindow]::PrintWindow($launcher.MainWindowHandle, $dc, 2)
    $graphics.ReleaseHdc($dc)
    $graphics.Dispose()
    $bitmap.Save((Join-Path $Out "$name.png"), [Drawing.Imaging.ImageFormat]::Png)
    $bitmap.Dispose()
    "saved $name.png"
}
function Invoke-Named([string]$name) {
    $window = [Windows.Automation.AutomationElement]::FromHandle($launcher.MainWindowHandle)
    $condition = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::NameProperty), $name
    $element = $window.FindFirst([Windows.Automation.TreeScope]::Descendants, $condition)
    if ($null -eq $element) { "no element named $name"; return $false }
    $pattern = $null
    if ($element.TryGetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern, [ref]$pattern)) { $pattern.Select() }
    elseif ($element.TryGetCurrentPattern([Windows.Automation.InvokePattern]::Pattern, [ref]$pattern)) { $pattern.Invoke() }
    else { "cannot press $name"; return $false }
    Start-Sleep -Milliseconds 700
    return $true
}

Save-Shot "1-home"
if (Invoke-Named "Settings") {
    Save-Shot "2-settings-picture"
}
if ($Play) {
    [void](Invoke-Named "Home")
    if (-not (Invoke-Named "Jogar")) { [void](Invoke-Named "Play") }
    for ($i = 0; $i -lt 50 -and -not (Get-Process ssn -ErrorAction SilentlyContinue); $i++) { Start-Sleep -Milliseconds 200 }
    $game = Get-Process ssn -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($null -eq $game) { "the game did not start"; Save-Shot "3-after-play" }
    else {
        "the game started (pid $($game.Id))"
        Start-Sleep -Seconds $Seconds
        Save-Shot "3-while-playing"
        $game.Refresh()
        [void]$game.CloseMainWindow()
        if (-not $game.WaitForExit(20000)) { "the game did not close by itself: killed"; $game.Kill() }
        Start-Sleep -Seconds 3
        # The question window: another top-level window of the launcher's process.
        $all = [LauncherWindow]::Of([uint32]$launcher.Id)
        "windows of the launcher now: $($all.Count)"
        foreach ($handle in $all) {
            if ($handle -ne $launcher.MainWindowHandle) {
                $w = [Windows.Automation.AutomationElement]::FromHandle($handle)
                $rect = New-Object LauncherWindow+RECT
                [void][LauncherWindow]::GetWindowRect($handle, [ref]$rect)
                $bitmap = New-Object Drawing.Bitmap ($rect.Right - $rect.Left), ($rect.Bottom - $rect.Top)
                $graphics = [Drawing.Graphics]::FromImage($bitmap)
                $dc = $graphics.GetHdc(); [void][LauncherWindow]::PrintWindow($handle, $dc, 2); $graphics.ReleaseHdc($dc); $graphics.Dispose()
                $bitmap.Save((Join-Path $Out "4-question.png"), [Drawing.Imaging.ImageFormat]::Png); $bitmap.Dispose()
                "saved 4-question.png"
                $skip = $w.FindFirst([Windows.Automation.TreeScope]::Descendants, (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::NameProperty), "Nada a relatar"))
                if ($null -ne $skip) { $skip.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke() }
            }
        }
        Start-Sleep -Seconds 1
        Save-Shot "5-home-after"
    }
}
$launcher.CloseMainWindow() | Out-Null
Start-Sleep -Seconds 1
if (-not $launcher.HasExited) { $launcher.Kill() }
