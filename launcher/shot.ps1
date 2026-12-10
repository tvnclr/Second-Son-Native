# Opens the launcher from local\play on another screen and saves pictures of its own window (never the
# whole screen): the home page, then each settings section. For checking the screens after a change.
#   .\launcher\shot.ps1 [-Screen 2] [-Out out\launcher]
#   .\launcher\shot.ps1 -Play [-Seconds 45]   # also presses Play, lets the game run, closes it and
#                                               # pictures the question the launcher asks afterwards
#   .\launcher\shot.ps1 -Exe launcher\SecondSonLauncher\bin\Release\net8.0-windows\SecondSon.exe -DevRoot <folder> -AllPages
#       # a build not yet published, on a development root (SECONDSON_LAUNCHER_ROOT: its own
#       # local\launcher.json, so the player's choices are not touched), every settings section too;
#       # a root with no local\launcher.json (or one with "SetupDone": false and no GameFolder) opens on
#       # the first-start setup, pictured step by step.
#   .\launcher\shot.ps1 -Exe "<unpacked release>\SecondSon.exe" -Packaged [-Finish] [-Play] [-Report]
#       # a release unpacked outside the project (its own local\ beside it): the first-start setup step
#       # by step; -Finish presses Finish and goes on to the home page; -Report presses "Create report"
#       # on the Sessions page after the rest.
#   ... -DevRoot <folder> -Press 'Start a new game','Store'   # presses buttons on the Game and saves page
#       # of a development root only (never the player's saves) and pictures the page after each
param([int]$Screen = 2, [string]$Out = "out\launcher", [switch]$Play, [int]$Seconds = 45,
      [string]$Exe = "local\play\SecondSon.exe", [string]$DevRoot = "", [switch]$AllPages, [string[]]$Press = @(),
      [switch]$Packaged, [switch]$Finish, [switch]$Report, [switch]$Send, [int]$SendSeconds = 60)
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
if ($DevRoot -ne "") { $env:SECONDSON_LAUNCHER_ROOT = (Resolve-Path $DevRoot).Path }
$settings = if ($DevRoot -ne "") { Join-Path $DevRoot "local\launcher.json" }
            elseif ($Packaged) { Join-Path (Split-Path -Parent (Resolve-Path $Exe).Path) "local\launcher.json" } else { "" }
# The setup shows on a root with no launcher.json, or one saying "SetupDone": false (to choose its language).
$setup = $settings -ne "" -and (-not (Test-Path $settings) -or (Get-Content -Raw $settings) -match '"SetupDone"\s*:\s*false')
$launcher = Start-Process -FilePath $Exe -PassThru -WorkingDirectory (Split-Path -Parent (Resolve-Path $Exe).Path)
$env:SECONDSON_LAUNCHER_AT = $null
$env:SECONDSON_LAUNCHER_ROOT = $null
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
    if ($null -eq $element -and $name -match '^(.*)#(last|\d+)$') { # "Delete#last", "Delete#2": which of several
        $condition = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::NameProperty), $Matches[1]
        $all = @($window.FindAll([Windows.Automation.TreeScope]::Descendants, $condition) |
                 Where-Object { $_.GetSupportedPatterns() -contains [Windows.Automation.InvokePattern]::Pattern }) # the buttons, not their texts
        if ($all.Count -gt 0) { $element = if ($Matches[2] -eq 'last') { $all[$all.Count - 1] } else { $all[[Math]::Min([int]$Matches[2], $all.Count) - 1] } }
    }
    if ($null -eq $element) { "no element named $name"; return $false }
    $pattern = $null
    if ($element.TryGetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern, [ref]$pattern)) { $pattern.Select() }
    elseif ($element.TryGetCurrentPattern([Windows.Automation.InvokePattern]::Pattern, [ref]$pattern)) { $pattern.Invoke() }
    else { "cannot press $name"; return $false }
    Start-Sleep -Milliseconds 700
    return $true
}

# The first name of a list that is on the window (the launcher may be in English or Portuguese).
function Invoke-Any([string[]]$names) {
    foreach ($name in $names) {
        $window = [Windows.Automation.AutomationElement]::FromHandle($launcher.MainWindowHandle)
        $condition = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::NameProperty), $name
        if ($null -ne $window.FindFirst([Windows.Automation.TreeScope]::Descendants, $condition)) { return (Invoke-Named $name) }
    }
    "none of $($names -join ', ') is on the window"
    return $false
}

# A page taller than the window: the widest part that scrolls up and down is moved to its end,
# pictured, and moved back.
function Save-Bottom([string]$name) {
    $window = [Windows.Automation.AutomationElement]::FromHandle($launcher.MainWindowHandle)
    $condition = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::IsScrollPatternAvailableProperty), $true
    $widest = $null
    foreach ($element in $window.FindAll([Windows.Automation.TreeScope]::Descendants, $condition)) {
        $pattern = $element.GetCurrentPattern([Windows.Automation.ScrollPattern]::Pattern)
        if (-not $pattern.Current.VerticallyScrollable) { continue }
        if ($null -eq $widest -or $element.Current.BoundingRectangle.Width -gt $widest.Current.BoundingRectangle.Width) { $widest = $element }
    }
    if ($null -eq $widest) { return }
    $pattern = $widest.GetCurrentPattern([Windows.Automation.ScrollPattern]::Pattern)
    $pattern.SetScrollPercent([Windows.Automation.ScrollPattern]::NoScroll, 100)
    Start-Sleep -Milliseconds 500
    Save-Shot $name
    $pattern.SetScrollPercent([Windows.Automation.ScrollPattern]::NoScroll, 0)
    Start-Sleep -Milliseconds 300
}

if ($setup) {
    Save-Shot "0-setup-1"
    foreach ($step in 2..4) {
        if (Invoke-Any @("Next", "Pr$([char]0xF3)ximo")) { Save-Shot "0-setup-$step" }
    }
    if ($Finish) { [void](Invoke-Any @("Finish", "Concluir")); Start-Sleep -Seconds 1 }
}
if (-not $setup -or $Finish) {
    Save-Shot "1-home"
    if (Invoke-Named "Settings") {
        Save-Shot "2-settings-picture"
        if ($AllPages) { Save-Bottom "2-settings-picture-end" }
    }
    if ($AllPages) {
        $sections = @(@("Game and saves", "Jogo e saves"), @("Sessions and reports", "Sess$([char]0xF5)es e relatos"),
                      @("Advanced", "Avan$([char]0xE7)ado"), @("Launcher"))
        $n = 3
        foreach ($names in $sections) {
            $page = "2-settings-$n-$($names[0].Split(' ')[0].ToLower())"
            if (Invoke-Any $names) { Save-Shot $page; Save-Bottom "$page-end" }
            $n++
        }
    }
}
if ($Play) {
    [void](Invoke-Named "Home")
    [void](Invoke-Any @("Jogar", "Play")) # either language (Invoke-Named also writes a line when it finds none, which an "if" took for true: an English launcher was never started)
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
if ($Report) {
    [void](Invoke-Named "Settings")
    [void](Invoke-Any @("Sessions and reports", "Sess$([char]0xF5)es e relatos"))
    $pressed = Invoke-Any @("Create report", "Criar relat$([char]0xF3)rio")
    "create report: $pressed"
    Start-Sleep -Seconds 4
    Save-Bottom "7-report"
}
# -Send: presses "Send report" on the Sessions page (a copy with report-service.txt beside it) and
# pictures the page once the upload had time to end.
if ($Send) {
    [void](Invoke-Named "Settings")
    [void](Invoke-Any @("Sessions and reports", "Sess$([char]0xF5)es e relatos"))
    $pressed = Invoke-Any @("Send report", "Enviar relat$([char]0xF3)rio")
    "send report: $pressed"
    Start-Sleep -Seconds $SendSeconds
    Save-Bottom "8-send"
}
# -Press: on the Game and saves page of a development root, press these buttons in order (by their
# names on screen) and picture the end of the page after each: the saves rows and their questions.
if ($Press.Count -gt 0 -and $DevRoot -ne "") {
    [void](Invoke-Named "Settings")
    [void](Invoke-Any @("Game and saves", "Jogo e saves"))
    $step = 1
    foreach ($name in $Press) {
        $pressed = Invoke-Named $name
        "press '$name': $pressed"
        Save-Bottom "6-press-$step"
        $step++
    }
}
$launcher.CloseMainWindow() | Out-Null
Start-Sleep -Seconds 1
if (-not $launcher.HasExited) { $launcher.Kill() }
