# SPDX-License-Identifier: GPL-3.0-or-later
# The far-lights test (task 40, item 9): standing still at the Poem Tree corner (test save 10) with
# DLSS Balanced, the mean brightness of three parts of the picture is logged every frame, and the
# test passes when none of them jumps away by more than one level and comes back more than a few
# times in 20 seconds (tools\light_flips.py). The parts are those the owner saw blink (26/11/2026),
# in 1920x1080 places: the glass front, the roof lamp, and the small lamp he circled beside the
# tree. Before their cures they jumped about 200, 650 and 93 times (docs/dlss.md).
#
#   .\tools\lights_test.ps1                       # the three parts, one run each (about 2.5 minutes)
#   .\tools\lights_test.ps1 -A '--dlss_steady_focus=0'   # extra settings (the proof that it fails)
#   .\tools\lights_test.ps1 -Shared               # beside a remote-screen program (picture test, not speed)
param([string[]]$A = @(), [string]$Exe = "build\RelWithDebInfo\ssn.exe", [int]$Allowed = 4, [switch]$Shared)
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$parts = [ordered]@{
    glass       = @(843, 225, 117, 100)
    roof_lamp   = @(1593, 147, 97, 93)
    circled     = @(760, 292, 20, 20)
}
$failed = 0
foreach ($name in $parts.Keys) {
    $x, $y, $w, $h = $parts[$name]
    $tag = "lights-$name"
    & (Join-Path $PSScriptRoot 'shots.ps1') -Save '10-f7-2026-11-16_00h59m46s' -Seconds 48 -At 44 -Name $tag -Exe $Exe -Shared:$Shared `
        -A (@('--display=2', '--sound=0', '--dlss=balanced', "--gpu_watch_x=$x", "--gpu_watch_y=$y", "--gpu_watch_w=$w",
              "--gpu_watch_h=$h") + $A) *> "out\$tag-run.log"
    if (-not (Test-Path "out\$tag.log")) { "${name}: NOT RUN (see out\$tag-run.log)"; exit 3 }
    $budget = Select-String -LiteralPath "out\$tag-run.log" -Pattern 'DISK BUDGET EXCEEDED' | Select-Object -First 1
    if ($budget) { $budget.Line; exit 9 } # the run's disk budget (tools\disk_budget.ps1)
    $line = python (Join-Path $PSScriptRoot 'light_flips.py') "out\$tag.log" 25 $Allowed
    $code = $LASTEXITCODE
    "${name}: $line"
    if ($code -ne 0) { $failed++ }
}
if ($failed -eq 0) { "PASS: no part blinks"; exit 0 }
"FAIL: $failed part(s) blink"
exit 1
