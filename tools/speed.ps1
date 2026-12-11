# SPDX-License-Identifier: GPL-3.0-or-later
# Speed test runs on the test saves, optionally alternating an option's values (A/B), with a short
# summary of each run: frame, card, walker and game times averaged after a second, and the frames
# over a threshold after it.
#
#   .\tools\speed.ps1 -Scene city                                   # one run, the city standing still
#   .\tools\speed.ps1 -Scene turn -Option gpu_texture_blocks -Rounds 2   # camera turns, off/on in turn
#   .\tools\speed.ps1 -Scene tunnel -More '--gpu_track_census=1'
#   .\tools\speed.ps1 -Scene market -Exes build\ab-old\ssn.exe,build\RelWithDebInfo\ssn.exe -Rounds 2
#                                      # two builds in turn (a change with no option to switch it)
#
# Scenes (warm caches; the intro video ends near second 13 and the save's scene is drawn from about 17):
#   city    save 10, standing still; steady from about second 20, measured from 25.
#   turn    save 10, standing, the camera turning 0.6 s every 4 s from second 24 (the first look at
#           each side is what makes hitches; walking turns the camera slowly all the time, which spreads
#           the first looks over many frames and hides them); measured from 23.
#   tunnel  save 06 with combat (an attack every 3 s); its fight settles later, measured from 50.
#   market  save 34 (59% of the game), the market street at night: the most draws; measured from 27.
#   roof    save 32 (44%), a rooftop at sunset with the city far below; measured from 27.
#
# Uses tools\shots.ps1 (one picture of the port's window per run, at the middle of the measure).
# Every run's numbers go by themselves into local\progress\speed.csv (date, commit, scene, settings,
# ms a frame, FPS, card, walker, game), and the owner's page is made again (tools\owner-page.ps1):
# nobody writes speed numbers by hand (AGENTS.md rule 8). -FromLog <log> reads a run that already
# happened (no game): its row goes into the file the same way.
param([ValidateSet('city', 'turn', 'tunnel', 'market', 'roof', 'fire')][string]$Scene = 'city', [string]$Option = '', [string[]]$Values = @('0', '1'),
      [int]$Rounds = 1, [int]$Seconds = 0, [double]$From = 0, [int]$Hitch = 25, [int]$Display = 2,
      [string]$Name = '', [string[]]$More = @(), [switch]$Shared, [string[]]$Exes = @(), [string]$FromLog = '')
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$scenes = @{
    city   = @{ save = '10-f7-2026-11-16_00h59m46s'; from = 25; seconds = 70; a = @() }
    turn   = @{ save = '10-f7-2026-11-16_00h59m46s'; from = 23; seconds = 85
                a = @('--pad_turn=24', '--pad_turn_every=4', '--pad_turn_ms=600') }
    tunnel = @{ save = '06-f7-2026-11-16_00h22m01s'; from = 50; seconds = 85; a = @('--pad_attack_every=3') }
    # Later in the game (59%): the market street at night, lanterns and wet stones, about 9,800 draws a
    # frame; the heaviest scene for the walker (about 17 ms of its own against 10 of the card).
    market = @{ save = '34-f7-2026-11-18_00h08m42s'; from = 27; seconds = 75; a = @() }
    # A rooftop at sunset over the city (44%): far view, walker-bound as well (17 against 9.6 ms).
    roof   = @{ save = '32-f7-2026-11-17_21h50m55s'; from = 27; seconds = 75; a = @() }
    # The forest fire at the game's start (the US copy, as the owner plays it, DLSS Quality): standing on
    # the road before the burning trees; card-bound (the walker waits about a third of each frame).
    fire   = @{ save = 'akomish-fire-us-2026-12-07'; from = 30; seconds = 75
                a = @(& (Join-Path $PSScriptRoot 'us_copy.ps1')) + @('--dlss=quality') } # the US copy, where the launcher has it
}
$s = $scenes[$Scene]
if ($From -le 0) { $From = $s.from }
if ($Seconds -le 0) { $Seconds = $s.seconds }
if (-not $Name) { $Name = "speed-$Scene" }
if (-not $Option) { $Values = @('') }
if ($Exes.Count -gt 0 -and $Option) { 'Use -Option or -Exes, not both'; return }

# The settings that change the numbers, read from the run's own log (the judge, 10/12/2026: rows with
# different settings must not be drawn as one line): the upscaler and its mode, frame generation.
function Settings-Of([string]$Log) {
    $parts = @()
    $up = Select-String -LiteralPath $Log -Pattern '(DLSS|FSR)\b[^:]*? is ready.*?mode (\w+)' | Select-Object -First 1
    $parts += if ($up) { "$($up.Matches[0].Groups[1].Value) $($up.Matches[0].Groups[2].Value)" } else { "no upscaler" }
    if (Select-String -LiteralPath $Log -Pattern 'frame generation (is )?(on|running|started)' -Quiet) { $parts += "frame generation" }
    $parts -join ', '
}

# One measured run into local\progress\speed.csv (made with its header the first time).
function Add-SpeedRow([string]$Log, [double]$Ms, [double]$Card, [double]$Walker, [double]$Game, [string]$Settings) {
    $csv = Join-Path $root "local\progress\speed.csv"
    New-Item -ItemType Directory -Force (Split-Path $csv) | Out-Null
    if (-not (Test-Path -LiteralPath $csv)) {
        [IO.File]::WriteAllText($csv, "date,commit,scene,settings,frame_ms,fps,card_ms,walker_ms,game_ms,source,change`n", [Text.UTF8Encoding]::new($false))
    }
    $when = (Get-Item -LiteralPath $Log).LastWriteTime
    $Settings = ((Settings-Of $Log) + $(if ($Settings) { "; $Settings" })).Trim()
    # The build measured: the newest commit made before the run (the log does not name it).
    $commit = (git -C $root log -1 --format=%h --before=$($when.ToString('yyyy-MM-ddTHH:mm:ss')) 2>$null)
    $quote = { param($v) '"' + ("$v" -replace '"', '""') + '"' }
    $line = @($when.ToString('yyyy-MM-dd HH:mm'), $commit, $Scene, (& $quote $Settings), ('{0:F2}' -f $Ms), ('{0:F0}' -f (1000 / $Ms)),
              ('{0:F2}' -f $Card), ('{0:F2}' -f $Walker), ('{0:F2}' -f $Game), 'speed.ps1', (& $quote (Split-Path $Log -Leaf))) -join ','
    [IO.File]::AppendAllText($csv, $line + "`n", [Text.UTF8Encoding]::new($false))
    "  -> local\progress\speed.csv: $Scene $('{0:F2}' -f $Ms) ms ($('{0:F0}' -f (1000 / $Ms)) FPS), commit $commit"
}

# One run's summary from its log.
function Show-Run([string]$Log, [string]$Label, [string]$Settings = '') {
    $rows = Select-String -Path $Log -Pattern 'pace: the last 50 frames' | ForEach-Object {
        if ($_.Line -match '^\[\s*([\d.]+)\].*took ([\d.]+) ms each.*?: ([\d.]+) ms of card work.*?submissions spent ([\d.]+) ms.*?so ([\d.-]+) ms were') {
            [pscustomobject]@{ t = [double]$Matches[1]; ms = [double]$Matches[2]; card = [double]$Matches[3]
                               walker = [double]$Matches[4]; game = [double]$Matches[5] }
        }
    } | Where-Object { $_.t -ge $From }
    $n = @($rows).Count
    if ($n -eq 0) { "${Label}: no pace lines after second $From (was --gpu_times=1 taken out?)"; return }
    $slow = Select-String -Path $Log -Pattern '^\[\s*([\d.]+)\].*frame \d+ took (\d+) ms:' | ForEach-Object {
        [pscustomobject]@{ t = [double]$_.Matches[0].Groups[1].Value; ms = [int]$_.Matches[0].Groups[2].Value }
    } | Where-Object { $_.t -ge $From }
    $k = @($slow).Count
    $worst = if ($k) { ($slow | Measure-Object ms -Maximum).Maximum } else { 0 }
    "{0}: {1} reports after second {2}; frame {3:N2} ms (card {4:N2}, walker {5:N2}, game {6:N2}); {7} frames over {8} ms (worst {9})" -f `
        $Label, $n, $From, ($rows | Measure-Object ms -Average).Average, ($rows | Measure-Object card -Average).Average,
        ($rows | Measure-Object walker -Average).Average, ($rows | Measure-Object game -Average).Average, $k, $Hitch, $worst
    Add-SpeedRow $Log ($rows | Measure-Object ms -Average).Average ($rows | Measure-Object card -Average).Average `
        ($rows | Measure-Object walker -Average).Average ($rows | Measure-Object game -Average).Average $Settings
    Select-String -Path $Log -Pattern 'pace, finding written pages: (.*)' | Select-Object -Last 1 |
        ForEach-Object { '  pages: ' + $_.Matches[0].Groups[1].Value }
    # --gpu_overlap_log=1: the game's waits for the GPU and the walker's busy time (the last line).
    # With --gpu_reader_thread=1 the pace line's "walker" is the reader's busy time and "game" its idle time.
    Select-String -Path $Log -Pattern 'overlap, (\d+ frames, reader thread .*)' | Select-Object -Last 1 |
        ForEach-Object { '  overlap: ' + $_.Matches[0].Groups[1].Value }
}

$ownerPage = Join-Path $PSScriptRoot "owner-page.ps1"
if ($FromLog) {
    Show-Run $FromLog (Split-Path $FromLog -Leaf)
    & $ownerPage | Select-Object -Last 1
    return
}
$builds = @(if ($Exes.Count -gt 0) { $Exes } else { 'build\RelWithDebInfo\ssn.exe' })
if ($Exes.Count -gt 0) { $Values = @(0..($Exes.Count - 1) | ForEach-Object { "e$_" }) }
for ($r = 1; $r -le $Rounds; $r++) {
    foreach ($v in $Values) {
        $run = if ($Option -or $Exes.Count -gt 0) { "$Name-$v-$r" } else { "$Name-$r" }
        $exe = if ($Exes.Count -gt 0) { $builds[[int]$v.Substring(1)] } else { $builds[0] }
        $a = @("--display=$Display", '--vblank_hz=240', '--gpu_times=1', "--gpu_hitch_ms=$Hitch") + $s.a + $More
        if ($Option) { $a += "--$Option=$v" }
        $shot = [int]($From + ($Seconds - $From) / 2)
        $out = .\tools\shots.ps1 -Shared:$Shared -Save $s.save -At $shot -Seconds $Seconds -Name $run -A $a -Exe $exe
        if ("$out" -match 'NOT RUN') { $out | Select-Object -First 1; return }
        if ("$out" -match 'DISK BUDGET EXCEEDED') { $out | Where-Object { "$_" -match 'DISK BUDGET EXCEEDED' }; exit 9 }
        $settings = (@($(if ($Option) { "--$Option=$v" }), $(if ($Exes.Count -gt 0) { $exe })) + $More | Where-Object { $_ }) -join ' '
        Show-Run "out\$run.log" $run $settings
    }
}
& $ownerPage | Select-Object -Last 1
