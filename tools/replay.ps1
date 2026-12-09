# SPDX-License-Identifier: GPL-3.0-or-later
# Plays a recording of the live game back without the game (src/core/replay.h), for repeatable
# speed and picture checks: seconds per run, the same frames every time.
#
#   Record (a normal run of the game; the run goes on afterwards):
#     .\tools\shots.ps1 -Save 32-f7-2026-11-17_21h50m55s -Seconds 50 -At 49 -Name rec `
#         -A '--display=2','--sound=0','--replay_record=roof-off','--replay_at=30','--replay_frames=60'
#     (the game's picture of the last recorded frame: local\captures\gpu-<frame>.png; copy it to
#     local\captures\replay\<name>\live.png as the reference)
#   Play:
#     .\tools\replay.ps1 -Name roof-off -Picture            # one run, its picture compared with live.png
#     .\tools\replay.ps1 -Name roof-off -Option gpu_fast_registers -Values 0,1 -Runs 5
#     .\tools\replay.ps1 -Name roof-off -Exes build\ab-old\ssn.exe,build\RelWithDebInfo\ssn.exe -Runs 5
#
# Each run prints the frame time and the walker's time inside the game's calls (frames after the
# warm-up), and the picture's comparison when -Picture is given. Runs of the values alternate.
#
# Picture check on the recordings (a replay gives the same picture every time, so any change is a
# change of the port): -Accept keeps this build's picture as the recording's ref.png; -Check
# compares with ref.png at a tolerance of 0.1 (two replays differ by 0.01-0.03; turning the depth-of-field step off moves 0.18). -Name all: every recording in local\captures\replay.
#     .\tools\replay.ps1 -Name all -Accept      (after a change of the picture that was looked at)
#     .\tools\replay.ps1 -Name all -Check
param([Parameter(Mandatory = $true)][string]$Name, [int]$Runs = 1, [string]$Option = '', [string[]]$Values = @(''),
      [string[]]$Exes = @(), [string[]]$More = @(), [switch]$Picture, [double]$Tolerance = 3.0, [switch]$Shared,
      [switch]$Accept, [switch]$Check)
function Test-ReplayComparison {
    param([int]$ReplayCode, [string]$Timing, [string]$Reference, [string]$PicturePath, [string]$Sheet)
    if ($ReplayCode -ne 0 -or $Timing -notmatch 'frame [\d.]+ ms, walker [\d.]+ ms' -or
        -not (Test-Path -LiteralPath $PicturePath -PathType Leaf)) {
        return @{Code = 3; Note = "NO RESULT (exit $ReplayCode; a successful replay with timing and a picture is required)"}
    }
    if (-not (Test-Path -LiteralPath $Reference -PathType Leaf)) {
        return @{Code = 2; Note = 'NO ref.png (run with -Accept first)'}
    }
    $ErrorActionPreference = 'Stop'
    try {
        $compare = & python tools\picture_compare.py $Reference $PicturePath 0.1 $Sheet 2>&1
        $checkCode = $LASTEXITCODE
    } catch {
        return @{Code = 3; Note = "comparison failed ($_)"}
    }
    if (-not $compare -or ($compare | Where-Object { $_ -is [System.Management.Automation.ErrorRecord] })) {
        return @{Code = 3; Note = "comparison failed ($compare)"}
    }
    return @{Code = $checkCode; Note = "$compare (against ref.png, tolerance 0.1) | $Timing"}
}
if ($Check -and $Accept) {
    'NOT RUN: choose either -Check or -Accept'
    exit 3
}
if ($Name -eq 'all') {
    $worst = 0
    $recordings = @(Get-ChildItem -LiteralPath (Join-Path (Split-Path -Parent $PSScriptRoot) 'local\captures\replay') -Directory -ErrorAction SilentlyContinue)
    if ($Check -and $recordings.Count -eq 0) {
        'NOT RUN: no replay recordings to compare'
        exit 3
    }
    foreach ($dir in $recordings) {
        if ($Check) { $global:LASTEXITCODE = 3 } # global: a local of that name would hide the real one from the child
        & $PSCommandPath -Name $dir.Name -Accept:$Accept -Check:$Check -More $More -Shared:$Shared
        $worst = [Math]::Max($worst, $LASTEXITCODE)
    }
    exit $worst
}
if ($Accept -or $Check) { $Picture = $true; $Runs = 1; $Option = ''; $Values = @(''); $Exes = @() }
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$open = Get-Process ssn, ssn_a, ssn_b, ssn_c, shadPS4 -ErrorAction SilentlyContinue
if ($open) {
    "NOT RUN: a game is open (" + (($open | ForEach-Object ProcessName) -join ", ") + ")"
    exit 3
}
$folder = Join-Path $root "local\captures\replay\$Name"
# A recording an F8 mark took (moment_replay) is in replay-moments, by the same kind of name.
$from = $Name
if (-not (Test-Path $folder) -and (Test-Path (Join-Path $root "local\captures\replay-moments\$Name"))) {
    $folder = Join-Path $root "local\captures\replay-moments\$Name"; $from = $folder
}
# Marks copied to keep them (local\captures\replay-kept) play by name too.
if (-not (Test-Path $folder) -and (Test-Path (Join-Path $root "local\captures\replay-kept\$Name"))) {
    $folder = Join-Path $root "local\captures\replay-kept\$Name"; $from = $folder
}
$header = Join-Path $folder 'header.txt'
if (-not (Test-Path $header)) { "NOT RUN: no recording $folder"; exit 3 }
$text = Get-Content $header -Raw
$first = [int64]([regex]::Match($text, '(?m)^frame: (\d+)').Groups[1].Value)
$frames = [int64]([regex]::Match($text, '(?m)^frames: (\d+)').Groups[1].Value)
$last = $first + $frames - 1
$shot = Join-Path $root "local\captures\gpu-$last.png"
if ($Exes.Count -gt 0) { $Values = @(0..($Exes.Count - 1) | ForEach-Object { "e$_" }) }
$results = @{}
for ($r = 1; $r -le $Runs; $r++) {
    foreach ($v in $Values) {
        # Another program using the graphics card: wait for it (up to 6 minutes), never measure beside it.
        for ($try = 0; -not $Shared; $try++) {
            $busy = (Get-Counter '\GPU Engine(*engtype_3D)\Utilization Percentage' -ErrorAction SilentlyContinue).CounterSamples |
                Where-Object { $_.CookedValue -gt 25 } | Select-Object -First 1
            if (-not $busy) { break }
            if ($try -ge 6) { "NOT RUN: the graphics card stays in use"; exit 3 }
            Start-Sleep 60
        }
        $exe = if ($Exes.Count -gt 0) { $Exes[[int]$v.Substring(1)] } else { 'build\RelWithDebInfo\ssn.exe' }
        $tag = if ($Option) { "$Option=$v" } elseif ($Exes.Count -gt 0) { $exe } else { 'run' }
        # A replay writes no cache (--gpu_cache_write=0, always: a build from before 09/12/2026 does not
        # know the setting and stops; such builds wrote the caches whole in every run). Each run keeps
        # its own log (date and time in the name: one run's log used to replace the last one's).
        $log = "out\replay-$Name-$r-$($v -replace '[^\w]', '')-$(Get-Date -Format 'yyyyMMdd-HHmmss').log"
        $runArgs = @("--replay=$from", '--window=1', '--display=2', '--sound=0', '--timeout_seconds=120',
                     '--gpu_cache_write=0', "--log_file=$log") + $More
        if ($Option) { $runArgs += "--$Option=$v" }
        if ($Picture) {
            $runArgs += '--replay_picture=1'
            if ($Check -and (Test-Path -LiteralPath $shot)) {
                try { Remove-Item -LiteralPath $shot -ErrorAction Stop }
                catch { "NOT RUN: could not remove the previous picture ($_)"; exit 3 }
            } else {
                Remove-Item -LiteralPath $shot -ErrorAction SilentlyContinue
            }
        }
        # The whole output first: cutting the pipeline short (Select-Object -First) stops the program.
        $output = & $exe @runArgs 2>&1
        $code = $LASTEXITCODE
        # The run's disk budget (tools\disk_budget.ps1): a replay that wrote the caches is an error.
        $budget = & (Join-Path $PSScriptRoot 'disk_budget.ps1') -Log $log
        if ($LASTEXITCODE -eq 9) { $budget; exit 9 }
        $line = $output | Where-Object { "$_" -like 'replay: frame*' } | Select-Object -First 1
        if ($Check) {
            $verdict = Test-ReplayComparison $code $line (Join-Path $folder 'ref.png') $shot "out\replay-$Name-check-sheet.png"
            if (Test-Path -LiteralPath $shot -PathType Leaf) {
                $kept = Join-Path $root "out\replay-$Name-$r-$($v -replace '[^\w]', '').png"
                try { Move-Item -LiteralPath $shot -Destination $kept -Force -ErrorAction Stop }
                catch { "Could not keep the comparison picture ($_)"; exit 3 }
            }
            "$($Name): $($verdict.Note)"
            exit $verdict.Code
        }
        if (-not $line) { "${tag} run ${r}: NO RESULT (exit $code; see $log)"; continue }
        $m = [regex]::Match("$line", 'frame ([\d.]+) ms, walker ([\d.]+) ms')
        $frame = [double]$m.Groups[1].Value; $walker = [double]$m.Groups[2].Value
        if (-not $results.ContainsKey($tag)) { $results[$tag] = @() }
        $results[$tag] += , @($frame, $walker)
        $note = "${tag} run ${r}: $line"
        if ($code -ne 0) { $note += " (exit $code)" }
        if ($Picture) {
            if (Test-Path $shot) {
                $kept = Join-Path $root "out\replay-$Name-$r-$($v -replace '[^\w]', '').png"
                Move-Item $shot $kept -Force
                $live = Join-Path $folder 'live.png'
                $ref = Join-Path $folder 'ref.png'
                if ($Accept) {
                    Copy-Item $kept $ref -Force
                    $note += " | kept as ref.png"
                } elseif (Test-Path $live) {
                    $compare = python tools\picture_compare.py $live $kept $Tolerance "out\replay-$Name-$r-sheet.png"
                    $note += " | against live: $compare"
                } else { $note += " | picture $kept" }
            } else { $note += ' | NO PICTURE' }
        }
        $note
    }
}
foreach ($tag in $results.Keys) {
    $list = $results[$tag]
    $f = ($list | ForEach-Object { $_[0] } | Measure-Object -Average).Average
    $w = ($list | ForEach-Object { $_[1] } | Measure-Object -Average).Average
    "{0}: {1} runs, frame {2:N3} ms, walker {3:N3} ms" -f $tag, $list.Count, $f, $w
}
