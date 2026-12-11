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
# -Save <test save> -Watch "name=x,y,w,h;name=x,y,w,h": other places (the judge, 11/12/2026: far neon
# edges under DLSS's effect mask, standing still). -Prefix names the runs' files.
param([string[]]$A = @(), [string]$Exe = "build\RelWithDebInfo\ssn.exe", [int]$Allowed = 4, [switch]$Shared,
      [string]$Save = '10-f7-2026-11-16_00h59m46s', [string]$Watch = "", [string]$Prefix = "lights")
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$parts = [ordered]@{
    # x, y, w, h, and the least mean brightness of the part over the run, so a light that vanished
    # fails (it does not jump, and the jumps alone passed it). Each floor is half way between the part's
    # mean with its light steady (11/12/2026: 126.8, 89.0, 146.0, the same to 0.1 in three runs) and
    # its mean with the light there in only some places of the jitter (--dlss_steady_bloom=0: 123.8,
    # 83.2, 141.6; out\lightsNB-*.log); a light wholly gone is below that.
    # A change that moves this corner's brightness on purpose fails here: then the floors are measured
    # again the same way (both runs), never just lowered.
    glass       = @(843, 225, 117, 100, 125)
    roof_lamp   = @(1593, 147, 97, 93, 86)
    circled     = @(760, 292, 20, 20, 143.5)
}
if ($Watch) { # (not $Parts: PowerShell's names ignore case, and $parts is the table)
    $parts = [ordered]@{}
    foreach ($p in $Watch.Split(';')) { $n, $v = $p.Split('='); $parts[$n] = @($v.Split(',') | ForEach-Object { [int]$_ }) }
}
$failed = 0
foreach ($name in $parts.Keys) {
    $x, $y, $w, $h, $least = $parts[$name]
    $tag = "$Prefix-$name"
    & (Join-Path $PSScriptRoot 'shots.ps1') -Save $Save -Seconds 48 -At 44 -Name $tag -Exe $Exe -Shared:$Shared `
        -A (@('--display=2', '--sound=0', '--dlss=balanced', "--gpu_watch_x=$x", "--gpu_watch_y=$y", "--gpu_watch_w=$w",
              "--gpu_watch_h=$h") + $A) *> "out\$tag-run.log"
    if (-not (Test-Path "out\$tag.log")) { "${name}: NOT RUN (see out\$tag-run.log)"; exit 3 }
    $budget = Select-String -LiteralPath "out\$tag-run.log" -Pattern 'DISK BUDGET EXCEEDED' | Select-Object -First 1
    if ($budget) { $budget.Line; exit 9 } # the run's disk budget (tools\disk_budget.ps1)
    $line = if ($least) { python (Join-Path $PSScriptRoot 'light_flips.py') "out\$tag.log" 25 $Allowed $least }
            else { python (Join-Path $PSScriptRoot 'light_flips.py') "out\$tag.log" 25 $Allowed }
    $code = $LASTEXITCODE
    "${name}: $line"
    if ($code -ne 0) { $failed++ }
}
if ($failed -eq 0) { "PASS: no part blinks"; exit 0 }
"FAIL: $failed part(s) blink"
exit 1
