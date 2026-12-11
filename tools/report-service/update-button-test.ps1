# SPDX-License-Identifier: GPL-3.0-or-later
# The launcher's "Check for updates" button (the owner's order of 11/12/2026, 1.3c), off the air:
# builds the launcher as a packaged copy that says it is -Have, in a new test folder outside the
# project (default: a new folder in the temp folder, removed at the end; its path is in the log),
# and runs four cases with an update list on disk (SECONDSON_UPDATE_URL):
#   1. the list names -Newer and launcher.json has IgnoredUpdate = -Newer: no offer when the launcher
#      opens (an ignored version is not offered again by itself), then Settings > Launcher > Check for
#      updates opens the offer of -Newer anyway; Ignore closes it;
#   2. the list names -Have: the button says this copy has the newest version;
#   3. no list (a path that does not exist): the button says the list could not be read;
#   4. the list names -Newer and nothing is ignored: the offer comes by itself when the launcher opens.
# PASS only when all four do. Pictures are the windows' own (PrintWindow); a white one stays white. Pictures of the launcher's windows and a log go to -Out. Windows go to
# monitor 2; the launcher never starts the game here.
#   .\tools\report-service\update-button-test.ps1 [-Folder <a new folder outside the project>] [-Screen 1]
param([string]$Folder = "", [string]$Have = "0.2.2", [string]$Newer = "0.2.3",
      [string]$Out = "out\update-button-test", [int]$Screen = 2)
$removeFolder = $Folder -eq ""
if ($removeFolder) { $Folder = Join-Path ([IO.Path]::GetTempPath()) ("ssn-button-test-" + [Guid]::NewGuid().ToString("N").Substring(0, 8)) }
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "..\wait.ps1")
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Set-Location $root
Add-Type -AssemblyName System.Windows.Forms, System.Drawing, UIAutomationClient, UIAutomationTypes
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class ButtonTestWindows {
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr window, IntPtr dc, uint flags);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr window, out RECT rect);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    public struct RECT { public int Left, Top, Right, Bottom; }
    public delegate bool Each(IntPtr window, IntPtr data);
    [DllImport("user32.dll")] public static extern bool EnumWindows(Each each, IntPtr data);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr window);
    public static System.Collections.Generic.List<IntPtr> Of(uint process) {
        var found = new System.Collections.Generic.List<IntPtr>();
        EnumWindows((window, data) => {
            uint owner; GetWindowThreadProcessId(window, out owner);
            if (owner == process && IsWindowVisible(window)) found.Add(window);
            return true;
        }, IntPtr.Zero);
        return found;
    }
}
"@
[void][ButtonTestWindows]::SetProcessDPIAware()
if (-not [IO.Path]::IsPathRooted($Out)) { $Out = Join-Path $root $Out }
New-Item -ItemType Directory -Force $Out | Out-Null
$Folder = [IO.Path]::GetFullPath($Folder)
if ($Folder.StartsWith($root, [StringComparison]::OrdinalIgnoreCase)) { throw "-Folder must be outside the project (a copy inside it is not packaged)" }
if (Test-Path -LiteralPath $Folder) { throw "-Folder must not exist yet: $Folder" }
$logFile = Join-Path $Out "test.log"
Set-Content -LiteralPath $logFile -Value "test folder: $Folder" -Encoding utf8
function Say([string]$text) { $line = "{0:HH:mm:ss} {1}" -f (Get-Date), $text; Add-Content -LiteralPath $logFile -Value $line; $line }
function Shot([int]$processId, [string]$name) {
    Start-Sleep -Milliseconds 800
    $n = 0
    foreach ($window in [ButtonTestWindows]::Of([uint32]$processId)) {
        $rect = New-Object ButtonTestWindows+RECT
        [void][ButtonTestWindows]::GetWindowRect($window, [ref]$rect)
        if ($rect.Right -le $rect.Left) { continue }
        $bitmap = New-Object Drawing.Bitmap ($rect.Right - $rect.Left), ($rect.Bottom - $rect.Top)
        $graphics = [Drawing.Graphics]::FromImage($bitmap); $dc = $graphics.GetHdc()
        [void][ButtonTestWindows]::PrintWindow($window, $dc, 2); $graphics.ReleaseHdc($dc); $graphics.Dispose()
        # Never a copy of the screen (AGENTS.md "Safe running"): a white picture stays white and is said.
        $middle = $bitmap.GetPixel([int]($bitmap.Width / 2), [int]($bitmap.Height / 2))
        if ($middle.R -eq 255 -and $middle.G -eq 255 -and $middle.B -eq 255) { Say "picture $name-${n}: the window's inside is white" | Out-Null }
        $bitmap.Save((Join-Path $Out "$name-$n.png"), [Drawing.Imaging.ImageFormat]::Png); $bitmap.Dispose(); $n++
    }
}
# Every element of the process's windows whose name is one of $names (buttons, list items, texts).
function Find-Named([int]$processId, [string[]]$names) {
    foreach ($window in [ButtonTestWindows]::Of([uint32]$processId)) {
        try {
            $element = [Windows.Automation.AutomationElement]::FromHandle($window)
            foreach ($name in $names) {
                $condition = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::NameProperty), $name
                foreach ($found in $element.FindAll([Windows.Automation.TreeScope]::Descendants, $condition)) { $found }
            }
        } catch [Windows.Automation.ElementNotAvailableException] { } # a window closing meanwhile
    }
}
function Press([int]$processId, [string[]]$names) {
    foreach ($element in @(Find-Named $processId $names)) {
        $pattern = $null
        if ($element.TryGetCurrentPattern([Windows.Automation.SelectionItemPattern]::Pattern, [ref]$pattern)) { $pattern.Select(); return $true }
        if ($element.TryGetCurrentPattern([Windows.Automation.InvokePattern]::Pattern, [ref]$pattern)) { $pattern.Invoke(); return $true }
    }
    $false
}
# A text of the main window that starts with one of $starts, or "".
function Text-Starting([int]$processId, [string[]]$starts) {
    foreach ($window in [ButtonTestWindows]::Of([uint32]$processId)) {
        try {
            $element = [Windows.Automation.AutomationElement]::FromHandle($window)
            $condition = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ControlTypeProperty), ([Windows.Automation.ControlType]::Text)
            foreach ($found in $element.FindAll([Windows.Automation.TreeScope]::Descendants, $condition)) {
                $name = $found.Current.Name
                foreach ($start in $starts) { if ($name.StartsWith($start)) { return $name } }
            }
        } catch [Windows.Automation.ElementNotAvailableException] { }
    }
    ""
}

# The packaged copy: the launcher as package.ps1 builds it, and what makes a copy "packaged".
$copy = Join-Path $Folder "Second Son"
New-Item -ItemType Directory -Force (Join-Path $copy "local") | Out-Null
$numbers = ($Have -replace '[^0-9.]', '')
dotnet publish (Join-Path $root "launcher\SecondSonLauncher") -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true `
    -p:IncludeNativeLibrariesForSelfExtract=true -p:EnableCompressionInSingleFile=true -p:DebugType=none `
    "-p:Version=$numbers" "-p:InformationalVersion=$Have" -o $copy -nologo -v q
if ($LASTEXITCODE -ne 0) { throw "dotnet publish failed ($LASTEXITCODE)" }
Copy-Item (Join-Path $root "build\RelWithDebInfo\ssn.exe") $copy
Set-Content -LiteralPath (Join-Path $copy "version.txt") -Value "Second Son Native $Have (testers), commit test" -Encoding utf8
Set-Content -LiteralPath (Join-Path $copy "edition.txt") -Value "testers" -Encoding utf8
$launcherJson = Join-Path $copy "local\launcher.json"
$lists = Join-Path $Folder "lists"
New-Item -ItemType Directory -Force $lists | Out-Null
function Write-List([string]$version, [string]$path) {
    $zip = Join-Path $lists "SecondSon-$version-win64-testers.zip"
    Set-Content -LiteralPath $zip -Value "not a real zip" -Encoding ascii
    $sha = (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLowerInvariant()
    $item = @{ url = $zip; sha256 = $sha; size = (Get-Item $zip).Length }
    @{ version = $version; date = "2026-12-11"; notes_en = "Test list $version."; notes_pt = "Lista de teste $version."
       release = $item; testers = $item } | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $path -Encoding utf8
}
Write-List $Newer (Join-Path $lists "newer.json")
Write-List $Have (Join-Path $lists "same.json")

function Start-Copy([string]$listPath, [string]$ignored) {
    @{ SetupDone = $true; Display = $Screen; Language = "pt"; IgnoredUpdate = $ignored } | ConvertTo-Json | Set-Content -LiteralPath $launcherJson -Encoding utf8
    $env:SECONDSON_UPDATE_URL = $listPath
    try { $process = Start-Process -FilePath (Join-Path $copy "SecondSon.exe") -WorkingDirectory $copy -PassThru }
    finally { Remove-Item Env:SECONDSON_UPDATE_URL }
    Wait-For "the launcher's window" { ([ButtonTestWindows]::Of([uint32]$process.Id)).Count -gt 0 } -Seconds 30 | Out-Null
    Start-Sleep -Milliseconds 1500
    $process
}
function Stop-Copy($process) {
    if (-not $process.HasExited) { $process.CloseMainWindow() | Out-Null; if (-not $process.WaitForExit(5000)) { $process.Kill() } }
}
function Open-Button([int]$processId) {
    if (-not (Press $processId @("Configurações", "Settings"))) { return $false }
    Start-Sleep -Milliseconds 600
    if (-not (Press $processId @("Launcher"))) { return $false }
    Start-Sleep -Milliseconds 600
    Press $processId @("Verificar atualizações", "Check for updates")
}
$offerTitles = @("Ignorar", "Ignore")
$results = @()

# 1. An ignored version: not offered at start, offered by the button.
Say "case 1: list $Newer, IgnoredUpdate $Newer"
$p = Start-Copy (Join-Path $lists "newer.json") $Newer
$offeredAtStart = $false
try { Wait-For "no offer at start (should time out)" { @(Find-Named $p.Id $offerTitles).Count -gt 0 } -Seconds 12 | Out-Null; $offeredAtStart = $true } catch { }
Shot $p.Id "1a-start"
$pressed = Open-Button $p.Id
$offered = $false
try { Wait-For "the offer after the button" { @(Find-Named $p.Id $offerTitles).Count -gt 0 } -Seconds 20 | Out-Null; $offered = $true } catch { }
Start-Sleep -Milliseconds 500
Shot $p.Id "1b-after-button"
$named = @(Find-Named $p.Id @("Saiu a versão $Newer", "Version $Newer is out")).Count -gt 0 -or
         (Text-Starting $p.Id @("Saiu a versão $Newer", "Version $Newer")) -ne ""
if ($offered) { [void](Press $p.Id $offerTitles); Start-Sleep -Milliseconds 800 }
$stillIgnored = (Get-Content -Raw $launcherJson) -match ('"IgnoredUpdate"\s*:\s*"' + [regex]::Escape($Newer) + '"')
Stop-Copy $p
$ok1 = -not $offeredAtStart -and $pressed -and $offered -and $named -and $stillIgnored
Say ("case 1: offer at start {0}; button pressed {1}; offer after the button {2} (version named: {3}); still ignored after Ignore {4}: {5}" -f `
     $offeredAtStart, $pressed, $offered, $named, $stillIgnored, $(if ($ok1) { "OK" } else { "FAIL" }))
$results += $ok1

# 2. The newest already.
Say "case 2: list $Have"
$p = Start-Copy (Join-Path $lists "same.json") ""
$pressed = Open-Button $p.Id
$said = ""
try { Wait-For "the newest-version line" { ($script:said = Text-Starting $p.Id @("Você já tem", "You have the newest")) -ne "" } -Seconds 20 | Out-Null } catch { }
Shot $p.Id "2-newest"
$offered = @(Find-Named $p.Id $offerTitles).Count -gt 0
Stop-Copy $p
$ok2 = $pressed -and $said -ne "" -and $said.Contains($Have) -and -not $offered
Say ("case 2: button pressed {0}; said '{1}'; an offer {2}: {3}" -f $pressed, $said, $offered, $(if ($ok2) { "OK" } else { "FAIL" }))
$results += $ok2

# 3. No list.
Say "case 3: no list"
$p = Start-Copy (Join-Path $lists "missing.json") ""
$pressed = Open-Button $p.Id
$said = ""
try { Wait-For "the could-not-read line" { ($script:said = Text-Starting $p.Id @("Não deu para ler", "Could not reach")) -ne "" } -Seconds 25 | Out-Null } catch { }
Shot $p.Id "3-no-list"
Stop-Copy $p
$ok3 = $pressed -and $said -ne ""
Say ("case 3: button pressed {0}; said '{1}': {2}" -f $pressed, $said, $(if ($ok3) { "OK" } else { "FAIL" }))
$results += $ok3

# 4. A newer version nobody ignored: the offer when the launcher opens (the path every player takes).
Say "case 4: list $Newer, nothing ignored"
$p = Start-Copy (Join-Path $lists "newer.json") ""
$offered = $false
try { Wait-For "the offer at start" { @(Find-Named $p.Id $offerTitles).Count -gt 0 } -Seconds 20 | Out-Null; $offered = $true } catch { }
Start-Sleep -Milliseconds 500
Shot $p.Id "4-offer-at-start"
$named = (Text-Starting $p.Id @("Saiu a versão $Newer", "Version $Newer")) -ne "" -or @(Find-Named $p.Id @("Saiu a versão $Newer", "Version $Newer is out")).Count -gt 0
if ($offered) { [void](Press $p.Id $offerTitles); Start-Sleep -Milliseconds 800 }
Stop-Copy $p
$ok4 = $offered -and $named
Say ("case 4: offer at start {0} (version named: {1}): {2}" -f $offered, $named, $(if ($ok4) { "OK" } else { "FAIL" }))
$results += $ok4

if ($removeFolder) { Remove-Item -LiteralPath $Folder -Recurse -Force -ErrorAction SilentlyContinue; Say "test folder removed" }
if (@($results | Where-Object { -not $_ }).Count -eq 0) { Say "PASS (4 of 4)"; exit 0 }
Say ("FAIL ({0} of 4)" -f @($results | Where-Object { $_ }).Count); exit 1
