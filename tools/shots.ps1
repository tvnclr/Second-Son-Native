# SPDX-License-Identifier: GPL-3.0-or-later
# Runs a test save and keeps pictures of what the port's own window shows, so that a test run can
# be looked at afterwards (a run that only measures times lets picture defects pass unseen).
#
#   .\tools\shots.ps1 -Save 10-f7-2026-11-16_00h59m46s -At 30,50,66 -Seconds 72 -Name city
#   .\tools\shots.ps1 -Save 06-f7-2026-11-16_00h22m01s -From 20 -Every 5 -Seconds 90 -Name tunnel
#   .\tools\shots.ps1 -Save 01-enfermaria-akomish -At 30 -Burst 24 -BurstMs 60 -Seconds 40 -Name burst
#
# The pictures go to out\<Name>-<second>.png and the log to out\<Name>.log. The window is asked
# for its own content (PrintWindow): nothing else on the screen gets into the picture, whatever
# lies in front of the window. Never replace this by a capture of the screen.
#
# Uses its own user folder (local\user-test) and logs (local\logs\tests).
param([string]$Save = "03-comeco-do-jogo", [int]$Seconds = 60, [int[]]$At = @(), [int]$From = 0, [int]$Every = 0,
      [string]$Name = "shots", [string[]]$A = @(), [string]$Exe = "build\RelWithDebInfo\ssn.exe",
      [switch]$Shared, [int]$Burst = 0, [int]$BurstMs = 100, [int]$ControlsAt = 0, [string[]]$ControlsKeys = @(),
      [switch]$Focus)
# -Focus: the port's window is brought to the front as soon as it opens and again every 2 s while the
# run lasts (the owner's play conditions for picture proofs, 11/12/2026: the window has the focus;
# DLSS frame generation, for one, makes pictures only for a window with the focus).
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
    [StructLayout(LayoutKind.Sequential)] struct BITMAPINFOHEADER {
        public uint Size; public int Width, Height; public ushort Planes, BitCount; public uint Compression, SizeImage;
        public int XPelsPerMeter, YPelsPerMeter; public uint ClrUsed, ClrImportant;
    }
    [DllImport("gdi32.dll")] static extern IntPtr CreateCompatibleDC(IntPtr dc);
    [DllImport("gdi32.dll")] static extern IntPtr CreateDIBSection(IntPtr dc, ref BITMAPINFOHEADER info, uint usage,
                                                                   out IntPtr bits, IntPtr section, uint offset);
    [DllImport("gdi32.dll")] static extern IntPtr SelectObject(IntPtr dc, IntPtr thing);
    [DllImport("gdi32.dll")] static extern bool DeleteObject(IntPtr thing);
    [DllImport("gdi32.dll")] static extern bool DeleteDC(IntPtr dc);
    [DllImport("gdi32.dll")] static extern bool GdiFlush();
    // The window's own picture: rows from the top, each pixel as blue, green, red and a byte without
    // meaning; null when the window gave none. Into a plain GDI picture: a GDI+ one (Graphics.GetHdc)
    // tells the pixels nobody drew by a colour of its own, 13/11/12, and so hands back every pixel
    // of the window that has exactly that colour as transparent black (white dots on dark clothes,
    // in a viewer that shows transparency as white).
    public static byte[] Picture(IntPtr window, int width, int height, uint flags) {
        var info = new BITMAPINFOHEADER();
        info.Size = 40; info.Width = width; info.Height = -height; info.Planes = 1; info.BitCount = 32;
        IntPtr bits;
        IntPtr dc = CreateCompatibleDC(IntPtr.Zero);
        IntPtr section = CreateDIBSection(dc, ref info, 0, out bits, IntPtr.Zero, 0);
        if (section == IntPtr.Zero) { DeleteDC(dc); return null; }
        IntPtr before = SelectObject(dc, section);
        byte[] pixels = null;
        if (PrintWindow(window, dc, flags)) {
            GdiFlush();
            pixels = new byte[width * height * 4];
            Marshal.Copy(bits, pixels, 0, pixels.Length);
        }
        SelectObject(dc, before); DeleteObject(section); DeleteDC(dc);
        return pixels;
    }
    public delegate bool EachWindow(IntPtr window, IntPtr data);
    [DllImport("user32.dll")] public static extern bool EnumWindows(EachWindow each, IntPtr data);
    [DllImport("user32.dll")] public static extern bool PostMessageW(IntPtr window, uint message, IntPtr w, IntPtr l);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern void keybd_event(byte key, byte scan, uint flags, UIntPtr extra);
    // Windows lets a background program take the front only right after a key press of its own: a
    // tap of Alt (the port eats Alt alone, window.cpp) and then the window to the front.
    public static bool Front(IntPtr window) {
        if (window == IntPtr.Zero) return false;
        if (GetForegroundWindow() == window) return true;
        keybd_event(0x12, 0, 0, UIntPtr.Zero); keybd_event(0x12, 0, 2, UIntPtr.Zero);
        return SetForegroundWindow(window);
    }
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
# Saves what PortWindow.Picture gave as a PNG without transparency. False when there was no picture.
function Save-WindowPicture([byte[]]$Pixels, [int]$Width, [int]$Height, [string]$Path) {
    if ($null -eq $Pixels) { return $false }
    $bitmap = New-Object System.Drawing.Bitmap $Width, $Height, ([System.Drawing.Imaging.PixelFormat]::Format32bppRgb)
    $whole = New-Object System.Drawing.Rectangle 0, 0, $Width, $Height
    $data = $bitmap.LockBits($whole, [System.Drawing.Imaging.ImageLockMode]::WriteOnly, [System.Drawing.Imaging.PixelFormat]::Format32bppRgb)
    [System.Runtime.InteropServices.Marshal]::Copy($Pixels, 0, $data.Scan0, $Pixels.Length)
    $bitmap.UnlockBits($data)
    $bitmap.Save($Path, [System.Drawing.Imaging.ImageFormat]::Png)
    $bitmap.Dispose()
    return $true
}
New-Item -ItemType Directory -Force out, local\logs\tests | Out-Null
# The saves go to the folder of the copy the run uses (the port names it by the copy's title id:
# CUSA00004 for the EU copy, CUSA00223 for the US one, passed with --game_base_dir). A test save
# kept for the other copy loads too (an EU save loads on the US copy, 28/11/2026).
$title = if (($A -join ' ') -match 'CUSA00223') { "CUSA00223" } else { "CUSA00004" }
foreach ($t in "CUSA00004", "CUSA00223") {
    Get-ChildItem "local\user-test\savedata\$t" -Force -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force
}
$user = "local\user-test\savedata\$title"
New-Item -ItemType Directory -Force $user | Out-Null
# (not $from: PowerShell's names ignore case, and -From is this script's number parameter)
$saveDir = if (Test-Path "local\test-saves\$Save\$title") { "local\test-saves\$Save\$title" } else { "local\test-saves\$Save\CUSA00004" }
Copy-Item "$saveDir\*" $user -Recurse -Force -ErrorAction Stop
$arguments = @("--window=1", "--gpu_view=1", "--timeout_seconds=$Seconds", "--user_dir=local\user-test",
               "--log_file=local\logs\tests\ssn.log") + $A
# Which build made this run (the judge, 11/12/2026: evidence must be tied to the build it is cited for).
$exeDir = Split-Path -Parent (Resolve-Path $Exe)
"build $(& (Join-Path $PSScriptRoot 'build_hash.ps1') -Dir $exeDir) (ssn.exe of $((Get-Item $Exe).LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss'))), commit $(git -C $root rev-parse --short HEAD) $(if (git -C $root status --porcelain -- src) { '+ local changes' })" |
    Set-Content -LiteralPath "out\$Name.build" -Encoding utf8
$game = Start-Process -FilePath $Exe -ArgumentList $arguments -PassThru -NoNewWindow `
    -RedirectStandardOutput "out\$Name.out" -RedirectStandardError "out\$Name.err"
$started = Get-Date
if ($Focus) {
    # A job of its own keeps the window in front while this script waits for its picture seconds.
    $focusJob = Start-Job -ArgumentList $game.Id, $Seconds -ScriptBlock {
        param($id, $seconds)
        Add-Type @'
using System; using System.Runtime.InteropServices;
public static class FocusKeeper {
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr w);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern void keybd_event(byte k, byte s, uint f, UIntPtr e);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr w, out uint p);
    public delegate bool Each(IntPtr w, IntPtr d);
    [DllImport("user32.dll")] public static extern bool EnumWindows(Each e, IntPtr d);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassNameW(IntPtr w, System.Text.StringBuilder n, int r);
    public static IntPtr Find(uint process) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((w, d) => { uint o; GetWindowThreadProcessId(w, out o); var n = new System.Text.StringBuilder(256);
            GetClassNameW(w, n, n.Capacity); if (o == process && n.ToString() == "SecondSonNativeWindow") { found = w; return false; } return true; }, IntPtr.Zero);
        return found;
    }
}
'@
        $end = (Get-Date).AddSeconds($seconds + 5); $fronted = 0
        while ((Get-Date) -lt $end -and (Get-Process -Id $id -ErrorAction SilentlyContinue)) {
            $w = [FocusKeeper]::Find([uint32]$id)
            if ($w -ne [IntPtr]::Zero -and [FocusKeeper]::GetForegroundWindow() -ne $w) {
                [FocusKeeper]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero); [FocusKeeper]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero)
                if ([FocusKeeper]::SetForegroundWindow($w)) { $fronted++ }
            }
            Start-Sleep -Milliseconds 2000
        }
        "focus: the window was brought to the front $fronted time(s)"
    }
}
# -ControlsAt N: at second N, F1 is sent to the port's window (the controls window opens over it), then the
# keys of -ControlsKeys one by one (LEFT, RIGHT, UP, DOWN), and its picture is kept as out\<Name>-controls.png.
if ($ControlsAt -gt 0) {
    $wait = $ControlsAt - ((Get-Date) - $started).TotalSeconds
    if ($wait -gt 0) { Start-Sleep -Milliseconds ([int]($wait * 1000)) }
    $game.Refresh()
    [void][PortWindow]::PostMessageW([PortWindow]::Find([uint32]$game.Id, 'SecondSonNativeWindow'), 0x100, [IntPtr]0x70, [IntPtr]1) # WM_KEYDOWN, VK_F1
    Start-Sleep -Milliseconds 1200
    $controls = [PortWindow]::Find([uint32]$game.Id, "SecondSonNativeControls")
    if ($controls -eq [IntPtr]::Zero) { "the controls window did not open" } else {
        [void][PortWindow]::SetForegroundWindow($controls); Start-Sleep -Milliseconds 300
        $codes = @{ LEFT = 0x25; UP = 0x26; RIGHT = 0x27; DOWN = 0x28 }
        foreach ($key in $ControlsKeys) {
            [void][PortWindow]::PostMessageW($controls, 0x100, [IntPtr]$codes[$key], [IntPtr]1)
            Start-Sleep -Milliseconds 120
        }
        Start-Sleep -Milliseconds 400
        $rect = New-Object PortWindow+RECT
        [void][PortWindow]::GetWindowRect($controls, [ref]$rect)
        $w = $rect.Right - $rect.Left; $h = $rect.Bottom - $rect.Top
        [void][PortWindow]::SetForegroundWindow($controls); Start-Sleep -Milliseconds 300
        $pixels = [PortWindow]::Picture($controls, $w, $h, 2)
        $ok = Save-WindowPicture $pixels $w $h (Join-Path $root "out\$Name-controls.png")
        "controls window: " + $(if ($ok) { "out\$Name-controls.png" } else { "no picture" })
        [void][PortWindow]::PostMessageW($controls, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) # WM_CLOSE
    }
}
foreach ($second in $At) {
    $wait = $second - ((Get-Date) - $started).TotalSeconds
    if ($wait -gt 0) { Start-Sleep -Milliseconds ([int]($wait * 1000)) }
    if ($game.HasExited) { "the game had ended by second $second"; break }
    $game.Refresh()
    $window = [PortWindow]::Find([uint32]$game.Id, 'SecondSonNativeWindow')
    if ($window -eq [IntPtr]::Zero) { "second ${second}: no window"; continue }
    $rect = New-Object PortWindow+RECT
    [void][PortWindow]::GetClientRect($window, [ref]$rect)
    $width = $rect.Right - $rect.Left; $height = $rect.Bottom - $rect.Top
    if ($width -le 0 -or $height -le 0) { "second ${second}: empty window"; continue }
    $path = Join-Path $root "out\$Name-$second.png"
    $pixels = [PortWindow]::Picture($window, $width, $height, 3) # the client area, as the compositor has it
    $ok = Save-WindowPicture $pixels $width $height $path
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
            $asked_width = $rect.Right - $rect.Left; $asked_height = $rect.Bottom - $rect.Top
            $pixels = [PortWindow]::Picture($question, $asked_width, $asked_height, 2) # the whole window, frame included
            $ok = Save-WindowPicture $pixels $asked_width $asked_height (Join-Path $root "out\$Name-$second-question.png")
            "second ${second}: " + $(if ($ok) { "the port's question window: out\$Name-$second-question.png" } else {
                "the port's question window gave no picture" })
        }
    }
}
# -Burst N: after the last picture, N more as fast as -BurstMs allows (out\<Name>-b<n>.png), to
# see something that changes from frame to frame.
for ($n = 1; $n -le $Burst -and -not $game.HasExited; $n++) {
    $game.Refresh()
    $window = [PortWindow]::Find([uint32]$game.Id, 'SecondSonNativeWindow')
    $rect = New-Object PortWindow+RECT
    [void][PortWindow]::GetClientRect($window, [ref]$rect)
    $width = $rect.Right - $rect.Left; $height = $rect.Bottom - $rect.Top
    if ($window -eq [IntPtr]::Zero -or $width -le 0 -or $height -le 0) { break }
    $pixels = [PortWindow]::Picture($window, $width, $height, 3)
    [void](Save-WindowPicture $pixels $width $height (Join-Path $root ("out\{0}-b{1:D2}.png" -f $Name, $n)))
    Start-Sleep -Milliseconds $BurstMs
}
$game.WaitForExit()
if ($Focus) { Receive-Job $focusJob -Wait -AutoRemoveJob }
Copy-Item local\logs\tests\ssn.log "out\$Name.log" -Force
$gamma = (Select-String -LiteralPath "out\$Name.log" -Pattern 'VideoOut gamma applied: ([0-9]+\.[0-9]+)').Matches |
    ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique
if ($gamma) { "VideoOut gamma used: $($gamma -join ', ')" }
else { "VideoOut gamma unavailable in the run log" }
"exit $($game.ExitCode) (2 is the normal end by the time limit)"
# The run's disk budget (tools\disk_budget.ps1): cache writes over 64 MiB that the log does not
# explain end the script with an error.
& (Join-Path $PSScriptRoot 'disk_budget.ps1') -Log "out\$Name.log"
if ($LASTEXITCODE -eq 9) { exit 9 }
