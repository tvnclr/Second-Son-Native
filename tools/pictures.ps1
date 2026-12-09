# SPDX-License-Identifier: GPL-3.0-or-later
# Picture check after a change (task 35): each scene of a fixed save is run once and one picture of
# the port's window is compared with the one kept as good, tile by tile (tools\picture_compare.py).
#
#   .\tools\pictures.ps1 -Accept                 # keep this build's pictures as the good ones
#   .\tools\pictures.ps1                         # compare: "same", "changed a little" or "changed a lot"
#   .\tools\pictures.ps1 -Scenes city,pier       # only some scenes
#   .\tools\pictures.ps1 -More '--gpu_skip_pass=42'   # extra settings for every run (tests)
#
# Kept pictures: local\captures\reference\<scene>.png (never in the repository). Each run: out\pic-<scene>-<s>.png,
# and a sheet out\pic-<scene>-sheet.png (kept, new, difference) when it is not "same". Uses tools\shots.ps1,
# so it refuses to run while a game is open. Tolerances: the largest tile difference seen over five
# runs of the same build, with a margin (measured 27/11/2026; see CHANGELOG).
param([switch]$Accept, [int]$Runs = 1, [string[]]$Scenes = @(), [string[]]$More = @(), [string]$Exe = "build\RelWithDebInfo\ssn.exe")
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
# name = save, seconds to run, second of the picture, tolerance (mean difference of a tile, 0..255)
$all = [ordered]@{
    infirmary = @{ save = '01-enfermaria-akomish'; seconds = 44; at = 38; tol = 3.0 }
    pier      = @{ save = '03-comeco-do-jogo'; seconds = 44; at = 38; tol = 3.0 }
    city      = @{ save = '10-f7-2026-11-16_00h59m46s'; seconds = 40; at = 34; tol = 3.0 }
    tunnel    = @{ save = '06-f7-2026-11-16_00h22m01s'; seconds = 61; at = 55; tol = 3.0 }
    market    = @{ save = '34-f7-2026-11-18_00h08m42s'; seconds = 40; at = 34; tol = 3.0 }
    roof      = @{ save = '32-f7-2026-11-17_21h50m55s'; seconds = 40; at = 34; tol = 3.0 }
}
$names = if ($Scenes.Count -gt 0) { $Scenes } else { @($all.Keys) }
$refs = Join-Path $root 'local\captures\reference'
New-Item -ItemType Directory -Force $refs | Out-Null
$worst = 0
foreach ($name in $names) {
    $s = $all[$name]
    if ($null -eq $s) { "unknown scene: $name"; $worst = 2; continue }
    $tag = "pic-$name"
    $runArgs = @('--display=2', '--sound=0') + $More
    # A refused run (card busy) leaves no new picture: never compare one left by an earlier run.
    Remove-Item "out\$tag-$($s.at).png" -ErrorAction SilentlyContinue
    & (Join-Path $PSScriptRoot 'shots.ps1') -Save $s.save -Seconds $s.seconds -At $s.at -Name $tag -Exe $Exe -A $runArgs *> "out\$tag-run.log"
    $budget = Select-String -LiteralPath "out\$tag-run.log" -Pattern 'DISK BUDGET EXCEEDED' | Select-Object -First 1
    if ($budget) { $budget.Line; exit 9 } # the run's disk budget (tools\disk_budget.ps1)
    $picture = "out\$tag-$($s.at).png"
    if (-not (Test-Path $picture)) { "${name}: NOT RUN (no picture; see out\$tag-run.log)"; $worst = [Math]::Max($worst, 2); continue }
    $kept = Join-Path $refs "$name.png"
    $tiles = Join-Path $refs "$name-tiles.txt"
    if ($Accept) {
        Copy-Item $picture $kept -Force
        $learnRuns = @(); $learned = ''
        for ($r = 2; $r -le $Runs; $r++) {
            & (Join-Path $PSScriptRoot 'shots.ps1') -Save $s.save -Seconds $s.seconds -At $s.at -Name "$tag-l$r" -Exe $Exe -A $runArgs *> "out\$tag-l$r-run.log"
            $budget = Select-String -LiteralPath "out\$tag-l$r-run.log" -Pattern 'DISK BUDGET EXCEEDED' | Select-Object -First 1
            if ($budget) { $budget.Line; exit 9 }
            if (Test-Path "out\$tag-l$r-$($s.at).png") { $learnRuns += "out\$tag-l$r-$($s.at).png" }
        }
        if ($learnRuns.Count -gt 0) { $learned = python (Join-Path $PSScriptRoot 'picture_compare.py') --learn $kept $tiles @learnRuns }
        elseif (Test-Path $tiles) { Remove-Item $tiles }
        "${name}: kept as the good picture $learned"
        continue
    }
    if (-not (Test-Path $kept)) { "${name}: no kept picture (run with -Accept first)"; $worst = [Math]::Max($worst, 2); continue }
    $extra = if (Test-Path $tiles) { @('--tiles', $tiles) } else { @() }
    $line = python (Join-Path $PSScriptRoot 'picture_compare.py') $kept $picture $s.tol "out\$tag-sheet.png" @extra
    $code = $LASTEXITCODE
    if ($code -eq 0) { Remove-Item "out\$tag-sheet.png" -ErrorAction SilentlyContinue }
    "${name}: $line"
    $worst = [Math]::Max($worst, $code)
}
exit $worst
