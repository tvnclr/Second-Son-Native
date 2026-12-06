# SPDX-License-Identifier: GPL-3.0-or-later
# The guard (05/12/2026): every check that caught a problem before, in one run, before a change
# reaches the owner's play copy (launcher\publish.ps1). The owner: "eu sinto que cada acerto que
# aparece, um 15 passos atrás acontecem" - most problems were found by him after they reached him.
#
#   .\tools\guard.ps1 [-Shared] [-Minutes 3] [-Skip replays,validation,tunnel,city]
#
# Checks (about 15 minutes; windows on monitor 2; the US copy, as the owner plays):
#   replays     tools\replay.ps1 -Name all -Check: the four recordings "same"
#   validation  city save, 75 s, --vk_validation=1, frame generation off: 0 messages
#   tunnel      tunnel with combat, save 06, --gpu_sync_gap=2 (the freeze test of 19/11): reaches the end
#   city        city save walking, DLSS Quality + DLSS frame generation, -Minutes long: the card's
#               memory stays under what Windows allows, no long frame after the save loaded, no more
#               textures reading the white stand-in than -WhiteMost, no stall, frame generation kept
# Exit 0 = PASS. The report goes to local\guard\<date time>.txt.
param([switch]$Shared, [int]$Minutes = 3, [string[]]$Skip = @(), [int]$WhiteMost = 24, [int]$LoadedBy = 40,
      [string[]]$More = @())

$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)
$stamp = Get-Date -Format 'yyyy-MM-dd HH.mm'
New-Item -ItemType Directory -Force local\guard | Out-Null
$report = "local\guard\$stamp.txt"
$results = New-Object System.Collections.Generic.List[string]
$failed = $false

function Note($check, $ok, $text) {
    $line = "{0,-5} {1,-11} {2}" -f ($(if ($ok) { 'PASS' } else { 'FAIL' })), $check, $text
    $script:results.Add($line)
    if (-not $ok) { $script:failed = $true }
    $line
}

$us = '--game_base_dir="C:\PS4 Dumps\CUSA00223-app"', '--game_patch_dir="C:\PS4 Dumps\CUSA00223-patch"',
      '--game_language=17', '--game_voice_language=1', '--dlc_dir="C:\PS4 Dumps\inFAMOUS_Second_DLC"'
$base = @($us) + @('--display=2', '--sound=0') + @($More)
$walk = '--pad_walk=40', '--pad_turn=45', '--pad_turn_every=7'
$city = '10-f7-2026-11-16_00h59m46s'
$tunnel = '06-f7-2026-11-16_00h22m01s'

function Run-Game($name, $save, $seconds, $at, $more) {
    $shotsArgs = @{ Save = $save; Seconds = $seconds; At = $at; Name = $name; A = ($base + $more) }
    if ($Shared) { $shotsArgs.Shared = $true }
    $out = & .\tools\shots.ps1 @shotsArgs 2>&1 | Out-String
    if ($out -match 'NOT RUN') { throw "guard stopped: $($out.Trim())" }
    return "out\$name.log"
}

function Last-Match($log, $pattern) {
    $m = Select-String -Path $log -Pattern $pattern | Select-Object -Last 1
    if ($m) { return $m.Matches[0] } else { return $null }
}

function Picture-Check($check, $picture) {
    if (-not (Test-Path $picture)) { Note $check $false "no picture $picture"; return }
    $out = & python tools\picture_alive.py $picture 2>&1 | Out-String
    Note $check ($LASTEXITCODE -eq 0) ("picture: " + $out.Trim())
}

function Common-Checks($check, $log, $endSecond) {
    # (The "watchdog:" line is how every timed run ends: not a stall.)
    $stalls = (Select-String -Path $log -Pattern ' stall: ' | Measure-Object).Count
    Note $check ($stalls -eq 0) "stalls: $stalls"
    $last = Select-String -Path $log -Pattern '\[\s*([0-9.]+)\].* gpu\.render +frame \d+: \d+ draws' | Select-Object -Last 1
    $second = if ($last) { [double]$last.Matches[0].Groups[1].Value } else { 0 }
    Note $check ($second -ge $endSecond) ("last frame line at {0:N0} s (needs {1})" -f $second, $endSecond)
}

# 1. Replays
if ($Skip -notcontains 'replays') {
    $out = & .\tools\replay.ps1 -Name all -Check 2>&1 | Out-String
    $same = ([regex]::Matches($out, ': same \(')).Count
    Note 'replays' ($same -eq 4) "$same of 4 recordings the same"
}

# 2. Validation
if ($Skip -notcontains 'validation') {
    $log = Run-Game 'guard-validation' $city 75 @(70) ($walk + '--vk_validation=1', '--dlss=quality', '--frame_generation=off')
    $m = Last-Match $log 'validation layer: (\d+) message'
    $count = if ($m) { [int]$m.Groups[1].Value } else { -1 }
    Note 'validation' ($count -eq 0) "validation messages: $count"
    Common-Checks 'validation' $log 60
}

# 3. Tunnel with combat, the freeze test
if ($Skip -notcontains 'tunnel') {
    $log = Run-Game 'guard-tunnel' $tunnel 95 @(85) @('--dlss=quality', '--pad_attack_every=3', '--gpu_sync_gap=2')
    Common-Checks 'tunnel' $log 85
    Picture-Check 'tunnel' 'out\guard-tunnel-85.png'
}

# 4. City walk with frame generation
if ($Skip -notcontains 'city') {
    $seconds = [Math]::Max(90, 60 * $Minutes)
    $log = Run-Game 'guard-city' $city $seconds @($seconds - 10) ($walk + '--dlss=quality', '--frame_generation=dlss')
    Common-Checks 'city' $log ($seconds - 10)
    Picture-Check 'city' "out\guard-city-$($seconds - 10).png"
    $m = Last-Match $log 'card memory: Windows lets the port use (\d+) MiB, it uses (\d+) MiB'
    if ($m) {
        $budget = [int]$m.Groups[1].Value; $use = [int]$m.Groups[2].Value
        Note 'city' ($use -lt $budget) "card memory: uses $use of $budget MiB Windows allows"
    } else {
        Note 'city' $false 'no card memory line in the log'
    }
    $hitches = & python tools\hitches.py --from_second $LoadedBy $log 2>&1 | Out-String
    $over = [regex]::Match($hitches, '(\d+) frames over 50 ms')
    $long = if ($over.Success) { [int]$over.Groups[1].Value } else { -1 }
    # One unexplained long frame now and then shows in runs before and after any change (05/12/2026:
    # 69 ms with no translation, texture, card wait or memory binding in it; Windows or another
    # program): at most one every 3 minutes passes. More means look at tools\hitches.py's list.
    $allowed = [Math]::Max(1, [Math]::Floor($Minutes / 3))
    Note 'city' ($long -ge 0 -and $long -le $allowed) "frames over 50 ms after second ${LoadedBy}: $long (at most $allowed)"
    $w = Last-Match $log 'reads of the white stand-in by (\d+) textures'
    $white = if ($w) { [int]$w.Groups[1].Value } else { -1 }
    Note 'city' ($white -ge 0 -and $white -le $WhiteMost) "textures read as the white stand-in: $white (at most $WhiteMost)"
    $refused = (Select-String -Path $log -Pattern 'Frame Generation did not take its options' | Measure-Object).Count
    Note 'city' ($refused -eq 0) "frame generation refusals: $refused"
    $lost = Last-Match $log 'pieces written by programs on blocks without'
    if ($lost) {
        $l = Last-Match $log '(\d+) pieces written by programs on blocks without'
        Note 'city' ([int]$l.Groups[1].Value -eq 0) "program writes lost on blocks without memory: $($l.Groups[1].Value)"
    }
}

$verdict = if ($failed) { 'FAIL' } else { 'PASS' }
$head = "guard $stamp, build $(git log --oneline -1): $verdict"
Set-Content -Path $report -Value (@($head) + $results)
""
$head
"report: $report"
exit $(if ($failed) { 1 } else { 0 })
