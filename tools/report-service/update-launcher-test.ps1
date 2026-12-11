# SPDX-License-Identifier: GPL-3.0-or-later
# A real old package taking an update from an update list: unpacks the zip into a new test folder,
# gives it a launcher.json (copied from -Settings, with the test's own choices), opens its launcher
# with SECONDSON_UPDATE_URL = -ListUrl, presses Update in the offer, waits for the copy and the new
# launcher, reads version.txt, presses Play once (the game ends by itself after -Seconds), then opens
# the launcher again and checks that nothing is offered. Pictures and a log go to -Out.
# -Expect <version>: version.txt must name it after the update (else FAIL). -NoOffer: a copy that is
# already the newest: it checks only that nothing is offered (25 s).
#   node tools\report-service\update-test.mjs serve 8787      (in another window: the Worker off the air)
#   .\tools\report-service\update-launcher-test.ps1 -Zip out\release\SecondSon-0.2.1-win64-testers.zip `
#       -Folder <a new folder outside the project> -ListUrl http://127.0.0.1:8787/update/list `
#       -Settings local\launcher.json -SavesFolder local\user-test -Expect 0.2.2
# -SavesFolder: the port's user folder (its saves and driver cache); a test home, never the owner's.
# -CacheFolder: the copy's local\cache becomes a junction to this folder (the project's local\cache,
# whose translations the same build already made), so that the test's first start does not make a
# 1 GB bundle again; remove the junction with `cmd /c rmdir` before deleting the test folder.
# Windows go to monitor 2. Nothing in the project is written but -Out.
param([Parameter(Mandatory)][string]$Zip, [Parameter(Mandatory)][string]$Folder, [Parameter(Mandatory)][string]$ListUrl,
      [Parameter(Mandatory)][string]$Settings, [Parameter(Mandatory)][string]$SavesFolder, [int]$Seconds = 90,
      [string]$Out = "out\update-test", [int]$Screen = 2, [string]$Expect = "", [switch]$NoOffer, [string]$CacheFolder = "",
      [string]$Hook = "")
# -Hook <script>: run as `& <script> -Dir <the copy's folder> -Out <Out> -Step <name>` at the steps
# "before-update" (the copy unpacked, before its launcher opens), "after-first-play" and
# "after-second-play" (the 4.2c test of a version that deletes files on the player's disk lists the
# copy's files there).
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "..\wait.ps1")
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Set-Location $root
Add-Type -AssemblyName System.Windows.Forms, System.Drawing, UIAutomationClient, UIAutomationTypes
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class BridgeWindows {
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
[void][BridgeWindows]::SetProcessDPIAware()
if (-not [IO.Path]::IsPathRooted($Out)) { $Out = Join-Path $root $Out }
New-Item -ItemType Directory -Force $Out | Out-Null
$logFile = Join-Path $Out "test.log"
function Say([string]$text) { $line = "{0:HH:mm:ss} {1}" -f (Get-Date), $text; Add-Content -LiteralPath $logFile -Value $line; $line }
function Shot($window, [string]$name) {
    $rect = New-Object BridgeWindows+RECT
    [void][BridgeWindows]::GetWindowRect($window, [ref]$rect)
    if ($rect.Right -le $rect.Left) { return }
    $bitmap = New-Object Drawing.Bitmap ($rect.Right - $rect.Left), ($rect.Bottom - $rect.Top)
    $graphics = [Drawing.Graphics]::FromImage($bitmap); $dc = $graphics.GetHdc()
    [void][BridgeWindows]::PrintWindow($window, $dc, 2); $graphics.ReleaseHdc($dc); $graphics.Dispose()
    $bitmap.Save((Join-Path $Out "$name.png"), [Drawing.Imaging.ImageFormat]::Png); $bitmap.Dispose()
}
# The first of $names found as a button on any window of the process: @{Window; Element}, or $null.
function Find-Button([int]$processId, [string[]]$names) {
    foreach ($window in [BridgeWindows]::Of([uint32]$processId)) {
        $element = [Windows.Automation.AutomationElement]::FromHandle($window)
        foreach ($name in $names) {
            $condition = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::NameProperty), $name
            foreach ($found in $element.FindAll([Windows.Automation.TreeScope]::Descendants, $condition)) {
                if ($found.GetSupportedPatterns() -contains [Windows.Automation.InvokePattern]::Pattern) { return @{ Window = $window; Element = $found } }
            }
        }
    }
    $null
}
function Press($button) { $button.Element.GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke() }
function Launcher-Of([string]$dir) {
    Get-Process SecondSon -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($dir, [StringComparison]::OrdinalIgnoreCase) } | Select-Object -First 1
}

$Folder = [IO.Path]::GetFullPath($Folder)
if (Test-Path -LiteralPath $Folder) { throw "the test folder must not exist yet: $Folder" }
if (($Folder + '\').StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) { throw "the test folder must be outside the project" }
Set-Content -LiteralPath $logFile -Value "update launcher test: $Zip, list $ListUrl"
Expand-Archive -LiteralPath $Zip -DestinationPath $Folder
$exe = Get-ChildItem -LiteralPath $Folder -Recurse -Filter SecondSon.exe | Select-Object -First 1
$dir = $exe.DirectoryName
Say ("unpacked; version.txt: " + (Get-Content -LiteralPath (Join-Path $dir "version.txt") -TotalCount 1))

# The test copy's settings: the game folders and languages of -Settings; the test's own window, saves
# and length; no question after playing, no saves backup, no DLSS (no NVIDIA download).
$s = Get-Content -LiteralPath $Settings -Raw | ConvertFrom-Json
$s.Display = $Screen; $s.Fullscreen = $false; $s.Upscaler = "off"; $s.ExtraArguments = "--timeout_seconds=$Seconds"
$s.SavesFolder = (Resolve-Path $SavesFolder).Path; $s.AskAfterPlay = $false; $s.BackupBeforePlay = $false
$s.IgnoredUpdate = $null; $s.SetupDone = $true
New-Item -ItemType Directory -Force (Join-Path $dir "local") | Out-Null
$s | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $dir "local\launcher.json") -Encoding utf8
if ($CacheFolder) {
    New-Item -ItemType Junction -Path (Join-Path $dir "local\cache") -Target (Resolve-Path $CacheFolder).Path | Out-Null
    Say "local\cache is a junction to $((Resolve-Path $CacheFolder).Path)"
}

if ($Hook) { & $Hook -Dir $dir -Out $Out -Step "before-update" | ForEach-Object { Say "hook: $_" } }
$env:SECONDSON_UPDATE_URL = $ListUrl
$first = Start-Process -FilePath $exe.FullName -WorkingDirectory $dir -PassThru
Say "launcher started (pid $($first.Id))"
if ($NoOffer) {
    Start-Sleep -Seconds 25
    $none = -not (Find-Button $first.Id @("Atualizar", "Update"))
    foreach ($w in [BridgeWindows]::Of([uint32]$first.Id)) { Shot $w "1-no-offer" }
    Stop-Process -Id $first.Id -ErrorAction SilentlyContinue
    $env:SECONDSON_UPDATE_URL = $null
    Say ("offer: " + $(if ($none) { "none (right)" } else { "SHOWN (wrong)" }))
    exit $(if ($none) { 0 } else { 1 })
}
# Every wait has a ceiling of its step's normal time plus a short margin (tools\wait.ps1).
$cleanup = { Get-Process SecondSon, ssn -ErrorAction SilentlyContinue |
             Where-Object { $_.Path -and $_.Path.StartsWith($dir, [StringComparison]::OrdinalIgnoreCase) } | Stop-Process -ErrorAction SilentlyContinue }
$gameOf = { Get-Process ssn -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($dir, [StringComparison]::OrdinalIgnoreCase) } | Select-Object -First 1 }
$offer = Wait-For "the update offer (normally 2-3 s)" { Find-Button $first.Id @("Atualizar", "Update") } -Seconds 30 -OnTimeout $cleanup
Start-Sleep -Seconds 1
Shot $offer.Window "1-offer"
$title = [Windows.Automation.AutomationElement]::FromHandle($offer.Window).Current.Name
Say "offer shown (window '$title'); pressing Update"
Press $offer
# The download of about 120 MB: seconds from 127.0.0.1, up to about 2 minutes from the receiver. The
# offer's window shows a failure ("update failed" / "a atualização falhou") without closing: that ends
# the wait at once.
$failure = $null
Wait-For "the old launcher to close after the download (about 120 MB)" {
    if ($first.HasExited) { return $true }
    foreach ($window in [BridgeWindows]::Of([uint32]$first.Id)) {
        try { # a window that closes while it is read throws: read it again next time
            $root = [Windows.Automation.AutomationElement]::FromHandle($window)
            foreach ($text in $root.FindAll([Windows.Automation.TreeScope]::Descendants, [Windows.Automation.Condition]::TrueCondition)) {
                if ($text.Current.Name -match 'update failed|atualiza\S* falhou') { $script:failure = $text.Current.Name; return $true }
            }
        } catch { }
    }
    $false
} -Seconds 240 -PollMs 1000 -OnTimeout $cleanup | Out-Null
if ($failure) { Say "FAIL: the launcher says: $failure"; foreach ($w in [BridgeWindows]::Of([uint32]$first.Id)) { Shot $w "1-failed" }; & $cleanup; exit 1 }
Say "the old launcher closed (download done)"
$applyLog = Join-Path $dir "local\updates\apply.log"
$second = Wait-For "the new launcher, opened by apply.ps1 (normally under 10 s)" { Launcher-Of $dir } -Seconds 60 -OnTimeout {
    if (Test-Path -LiteralPath $applyLog) { Get-Content -LiteralPath $applyLog | ForEach-Object { Say "apply.log: $_" } } else { Say "no apply.log" }
    & $cleanup }
Start-Sleep -Seconds 4
Get-Content -LiteralPath $applyLog | ForEach-Object { Say "apply.log: $_" }
$version = Get-Content -LiteralPath (Join-Path $dir "version.txt") -TotalCount 1
Say "version.txt now: $version"
if ($Expect -and $version -notmatch ('\s' + [regex]::Escape($Expect) + '\s')) { Say "FAIL: version.txt does not name $Expect" }
Start-Sleep -Seconds 15
$again = Find-Button $second.Id @("Atualizar", "Update")
Say ("offer after the update: " + $(if ($again) { "SHOWN (wrong)" } else { "none" }))
foreach ($w in [BridgeWindows]::Of([uint32]$second.Id)) { Shot $w "2-after-update" }

$play = Wait-For "the Play button" { Find-Button $second.Id @("Jogar", "Play") } -Seconds 20 -OnTimeout $cleanup
Say "pressing Play"
Press $play
$game = Wait-For "the game to start (normally 1-2 s)" $gameOf -Seconds 30 -OnTimeout $cleanup
Say "the game started (pid $($game.Id)); it ends by itself after $Seconds s"
# The game's own time limit plus its start (under 30 s with a warm cache) and its shutdown.
Wait-For "the game to end by its $Seconds s limit" { $game.HasExited } -Seconds ($Seconds + 60) -PollMs 1000 -OnTimeout $cleanup | Out-Null
Say "the game ended"
Start-Sleep -Seconds 5
$session = Get-ChildItem -LiteralPath (Join-Path $dir "local\logs\sessions") -Directory | Sort-Object LastWriteTime | Select-Object -Last 1
$gameLog = Join-Path $session.FullName "ssn.log"
Copy-Item -LiteralPath $gameLog (Join-Path $Out "ssn.log")
Select-String -LiteralPath $gameLog -Pattern 'translations of the last preparation|start: prepared|bundle|driver cache|disk:' |
    ForEach-Object { Say ("game log: " + $_.Line.Substring(0, [Math]::Min(260, $_.Line.Length))) }
Stop-Process -Id $second.Id -ErrorAction SilentlyContinue
Start-Sleep -Seconds 2
if ($Hook) { & $Hook -Dir $dir -Out $Out -Step "after-first-play" | ForEach-Object { Say "hook: $_" } }

# A second start (the disk line of a start after the first one).
$again2 = Start-Process -FilePath (Join-Path $dir "SecondSon.exe") -WorkingDirectory $dir -PassThru
$play2 = Wait-For "the Play button (second start)" { Find-Button $again2.Id @("Jogar", "Play") } -Seconds 20 -OnTimeout $cleanup
Press $play2
$game2 = Wait-For "the second start's game to start" $gameOf -Seconds 30 -OnTimeout $cleanup
Wait-For "the second start's game to end by its $Seconds s limit" { $game2.HasExited } -Seconds ($Seconds + 60) -PollMs 1000 -OnTimeout $cleanup | Out-Null
Start-Sleep -Seconds 5
$session2 = Get-ChildItem -LiteralPath (Join-Path $dir "local\logs\sessions") -Directory | Sort-Object LastWriteTime | Select-Object -Last 1
Copy-Item -LiteralPath (Join-Path $session2.FullName "ssn.log") (Join-Path $Out "ssn-second-start.log")
Select-String -LiteralPath (Join-Path $session2.FullName "ssn.log") -Pattern 'disk:' | ForEach-Object { Say ("second start: " + $_.Line.Substring(0, [Math]::Min(260, $_.Line.Length))) }
Stop-Process -Id $again2.Id -ErrorAction SilentlyContinue
Start-Sleep -Seconds 2
if ($Hook) { & $Hook -Dir $dir -Out $Out -Step "after-second-play" | ForEach-Object { Say "hook: $_" } }

$third = Start-Process -FilePath (Join-Path $dir "SecondSon.exe") -WorkingDirectory $dir -PassThru
Start-Sleep -Seconds 25
$offer3 = Find-Button $third.Id @("Atualizar", "Update")
Say ("opened again: offer " + $(if ($offer3) { "SHOWN (wrong)" } else { "none" }))
foreach ($w in [BridgeWindows]::Of([uint32]$third.Id)) { Shot $w "3-opened-again" }
Stop-Process -Id $third.Id -ErrorAction SilentlyContinue
$env:SECONDSON_UPDATE_URL = $null
Say "done"
