# SPDX-License-Identifier: GPL-3.0-or-later
# Runs a test save and keeps pictures of what the port's own window shows, so that a test run can
# be looked at afterwards (a run that only measures times lets picture defects pass unseen).
#
#   .\tools\shots.ps1 -Save 10-f7-2026-11-16_00h59m46s -At 30,50,66 -Seconds 72 -Name city
#   .\tools\shots.ps1 -Save 06-f7-2026-11-16_00h22m01s -From 20 -Every 5 -Seconds 90 -Name tunnel
#
# The pictures go to out\<Name>-<second>.png and the log to out\<Name>.log. The window is asked
# for its own content (PrintWindow): nothing else on the screen gets into the picture, whatever
# lies in front of the window. Never replace this by a capture of the screen.
#
# Uses its own user folder (local\user-test) and logs (local\logs\tests).
param([string]$Save = "03-comeco-do-jogo", [int]$Seconds = 60, [int[]]$At = @(), [int]$From = 0, [int]$Every = 0,
      [string]$Name = "shots", [string[]]$A = @(), [string]$Exe = "build\RelWithDebInfo\ssn.exe",
      [switch]$Shared)
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$open = Get-Process ssn, ssn_a, ssn_b, ssn_c, shadPS4 -ErrorAction SilentlyContinue
if ($open) {
    "NOT RUN: a game is open (" + (($open | ForEach-Object ProcessName) -join ", ") + ")"
    exit 3
}
# Another program using the graphics card (a game the owner is playing): not run then.
# -Shared skips this check, for when the owner said the test may run beside what uses the card
# (a remote desktop, a browser); an open game still stops the run.
$busy = (Get-Counter '\GPU Engine(*engtype_3D)\Utilization Percentage' -ErrorAction SilentlyContinue).CounterSamples |
    Where-Object { $_.CookedValue -gt 25 } | Sort-Object CookedValue -Descending | Select-Object -First 1
if ($busy -and -not $Shared) {
    $id = [int]($busy.InstanceName -replace '^pid_(\d+)_.*', '$1')
    $name = (Get-Process -Id $id -ErrorAction SilentlyContinue).ProcessName
    "NOT RUN: the graphics card is in use ({0:N0}% by {1})" -f $busy.CookedValue, $name
    exit 3
}
if ($Every -gt 0) {
    for ($second = [Math]::Max($From, 1); $second -lt $Seconds - 1; $second += $Every) { $At += $second }
}
$At = $At | Sort-Object -Unique
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class PortWindow {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr window, out RECT rect);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr window, IntPtr dc, uint flags);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr window, out RECT rect);
    public delegate bool EachWindow(IntPtr window, IntPtr data);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EachWindow each, IntPtr data);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern int GetClassNameW(IntPtr window, System.Text.StringBuilder name, int room);
    // The window of this kind (class) that the process opened, or zero.
    public static IntPtr Find(uint process, string kind) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((window, data) => {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            var name = new System.Text.StringBuilder(256);
            GetClassNameW(window, name, name.Capacity);
            if (owner == process && name.ToString() == kind) { found = window; return false; }
            return true;
        }, IntPtr.Zero);
        return found;
    }
}
'@
[void][PortWindow]::SetProcessDPIAware()
New-Item -ItemType Directory -Force out, local\logs\tests | Out-Null
$user = "local\user-test\savedata\CUSA00004"
Get-ChildItem $user -Force -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force
New-Item -ItemType Directory -Force $user | Out-Null
Copy-Item "local\test-saves\$Save\CUSA00004\*" $user -Recurse -Force
$arguments = @("--window=1", "--gpu_view=1", "--timeout_seconds=$Seconds", "--user_dir=local\user-test",
               "--log_file=local\logs\tests\ssn.log") + $A
$game = Start-Process -FilePath $Exe -ArgumentList $arguments -PassThru -NoNewWindow `
    -RedirectStandardOutput "out\$Name.out" -RedirectStandardError "out\$Name.err"
$started = Get-Date
foreach ($second in $At) {
    $wait = $second - ((Get-Date) - $started).TotalSeconds
    if ($wait -gt 0) { Start-Sleep -Milliseconds ([int]($wait * 1000)) }
    if ($game.HasExited) { "the game had ended by second $second"; break }
    $game.Refresh()
    $window = $game.MainWindowHandle
    if ($window -eq [IntPtr]::Zero) { "second ${second}: no window"; continue }
    $rect = New-Object PortWindow+RECT
    [void][PortWindow]::GetClientRect($window, [ref]$rect)
    $width = $rect.Right - $rect.Left; $height = $rect.Bottom - $rect.Top
    if ($width -le 0 -or $height -le 0) { "second ${second}: empty window"; continue }
    $bitmap = New-Object System.Drawing.Bitmap $width, $height
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $dc = $graphics.GetHdc()
    $ok = [PortWindow]::PrintWindow($window, $dc, 3) # the client area, as the compositor has it
    $graphics.ReleaseHdc($dc)
    $path = Join-Path $root "out\$Name-$second.png"
    if ($ok) { $bitmap.Save($path, [System.Drawing.Imaging.ImageFormat]::Png) }
    $graphics.Dispose(); $bitmap.Dispose()
    "second ${second}: " + $(if ($ok) { "out\$Name-$second.png" } else { "the window gave no picture" }) + " | $($game.MainWindowTitle)"
    # A question the port asks in a window of its own (host\choice_dialog.cpp): its picture too.
    $question = [PortWindow]::Find([uint32]$game.Id, "SecondSonNativeQuestion")
    if ($question -ne [IntPtr]::Zero) {
        $rect = New-Object PortWindow+RECT
        # The window may be closed between the search and here (the question was answered).
        if (-not [PortWindow]::GetWindowRect($question, [ref]$rect) -or $rect.Right -le $rect.Left -or
            $rect.Bottom -le $rect.Top) {
            "second ${second}: the port's question window closed before its picture"
        } else {
            $bitmap = New-Object System.Drawing.Bitmap ($rect.Right - $rect.Left), ($rect.Bottom - $rect.Top)
            $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
            $dc = $graphics.GetHdc()
            $ok = [PortWindow]::PrintWindow($question, $dc, 2) # the whole window, frame included
            $graphics.ReleaseHdc($dc)
            if ($ok) { $bitmap.Save((Join-Path $root "out\$Name-$second-question.png"), [System.Drawing.Imaging.ImageFormat]::Png) }
            $graphics.Dispose(); $bitmap.Dispose()
            "second ${second}: " + $(if ($ok) { "the port's question window: out\$Name-$second-question.png" } else {
                "the port's question window gave no picture" })
        }
    }
}
$game.WaitForExit()
Copy-Item local\logs\tests\ssn.log "out\$Name.log" -Force
"exit $($game.ExitCode) (2 is the normal end by the time limit)"
