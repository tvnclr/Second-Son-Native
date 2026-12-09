# SPDX-License-Identifier: GPL-3.0-or-later
# The flicker test: the port stands still in front of the cardboard box at the dock (test save 03,
# the camera turned at second 22) and logs the mean colour of the box every frame; the test passes
# when no frame's brightness leaves and comes back (tools\watch_dips.py), in every run.
#
#   .\tools\flicker_test.ps1                # three runs of 75 s
#
# Uses its own user folder (local\user-test) and logs (local\logs\tests, out\flicker-N.log).
param([int]$Runs = 3, [int]$Seconds = 75, [string]$Save = "03-comeco-do-jogo", [string[]]$A = @(),
      [string]$Exe = "build\RelWithDebInfo\ssn.exe", [switch]$Shared) # -Shared: as in shots.ps1
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$open = Get-Process ssn, ssn_a, ssn_b, ssn_c, shadPS4 -ErrorAction SilentlyContinue
if ($open) {
    "NOT RUN: a game is open (" + (($open | ForEach-Object ProcessName) -join ", ") + ")"
    exit 3
}
# Another program using the graphics card (a game the owner is playing) makes every time measured
# here wrong, and this run would make that game stutter: not run then.
$busy = (Get-Counter '\GPU Engine(*engtype_3D)\Utilization Percentage' -ErrorAction SilentlyContinue).CounterSamples |
    Where-Object { $_.CookedValue -gt 25 } | Sort-Object CookedValue -Descending | Select-Object -First 1
if ($busy -and -not $Shared) {
    $id = [int]($busy.InstanceName -replace '^pid_(\d+)_.*', '$1')
    $name = (Get-Process -Id $id -ErrorAction SilentlyContinue).ProcessName
    "NOT RUN: the graphics card is in use ({0:N0}% by {1})" -f $busy.CookedValue, $name
    exit 3
}
New-Item -ItemType Directory -Force out, local\logs\tests | Out-Null
$failed = 0
for ($run = 1; $run -le $Runs; $run++) {
    $user = "local\user-test\savedata\CUSA00004"
    Get-ChildItem $user -Force -ErrorAction SilentlyContinue | Remove-Item -Recurse -Force
    New-Item -ItemType Directory -Force $user | Out-Null
    Copy-Item "local\test-saves\$Save\CUSA00004\*" $user -Recurse -Force
    & $Exe --window=1 --gpu_view=1 --sound=0 --timeout_seconds=$Seconds --user_dir=local\user-test `
        --log_file=local\logs\tests\ssn.log --pad_turn=22 --pad_turn_ms=1650 `
        --gpu_watch_x=250 --gpu_watch_y=640 --gpu_watch_w=160 --gpu_watch_h=90 @A > "out\flicker-$run.out" 2>&1
    Copy-Item local\logs\tests\ssn.log "out\flicker-$run.log" -Force
    & (Join-Path $PSScriptRoot 'disk_budget.ps1') -Log "out\flicker-$run.log" # the run's disk budget
    if ($LASTEXITCODE -eq 9) { exit 9 }
    $lines = python tools\watch_dips.py "out\flicker-$run.log"
    $code = $LASTEXITCODE
    "run ${run}: " + ($lines | Select-Object -First 1)
    $gamma = (Select-String -LiteralPath "out\flicker-$run.log" -Pattern 'VideoOut gamma applied: ([0-9]+\.[0-9]+)').Matches |
        ForEach-Object { $_.Groups[1].Value } | Select-Object -Unique
    if ($gamma) { "run ${run} VideoOut gamma used: $($gamma -join ', ')" }
    else { "run ${run} VideoOut gamma unavailable in the run log" }
    if ($code -ne 0) {
        $failed++
        $lines | Select-Object -Skip 1 -First 5
    }
}
if ($failed -eq 0) { "PASS: no flicker in $Runs run(s)"; exit 0 }
"FAIL: $failed of $Runs run(s) flickered"
exit 1
