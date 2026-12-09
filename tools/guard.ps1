# SPDX-License-Identifier: GPL-3.0-or-later
# The guard (05/12/2026): every check that caught a problem before, in one run, before a change
# reaches the owner's play copy (launcher\publish.ps1). The owner: "eu sinto que cada acerto que
# aparece, um 15 passos atrás acontecem" - most problems were found by him after they reached him.
#
#   .\tools\guard.ps1 [-Shared] [-Minutes 3] [-Skip replays,validation,tunnel,fire,city]
#
# Checks (about 17 minutes; windows on monitor 2; the US copy, as the owner plays):
#   replays     tools\replay.ps1 -Name all -Check: the four recordings "same"
#   validation  city save, 75 s, --vk_validation=1, frame generation off: 0 messages
#   tunnel      tunnel with combat, save 06, --gpu_sync_gap=2 (the freeze test of 19/11): reaches the end
#   fire        the forest fire at the game's start (the owner's save of 07/12, the heaviest scene for the
#               card, the first a new player meets), DLSS Quality, camera turning: reaches the end, no
#               long frame after it loaded, picture alive, white stand-ins under -WhiteMost
#   city        city save walking, DLSS Quality + DLSS frame generation, -Minutes long: the card's
#               memory stays under what Windows allows, no long frame after the save loaded, no more
#               textures reading the white stand-in than -WhiteMost, no stall, frame generation kept
# Exit 0 = PASS. The report goes to local\guard\<date time>.txt; its first line names the build
# (tools\build_hash.ps1: ssn.exe and the bridges) and the options; launcher\publish.ps1 takes only a
# full run's PASS for the same build. Note: a run where the sparse copy needed its reserve of card
# memory FAILs too ("the card had no room for ..."): a card that full is a finding, not a pass.
# -Focus (only while the owner is away from the PC: it takes the focus from whatever he has open):
# the city run's window is brought to the front every 5 s, because DLSS frame generation makes no
# frame for a window without the focus (the Julgador, 05/12/2026: every earlier run left it untested).
param([switch]$Shared, [int]$Minutes = 3, [string[]]$Skip = @(), [int]$WhiteMost = 24, [int]$LoadedBy = 40,
      [int]$FireLoadedBy = 35,
      [string[]]$More = @(), [switch]$Focus)

$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)
$stamp = Get-Date -Format 'yyyy-MM-dd HH.mm'
New-Item -ItemType Directory -Force local\guard | Out-Null
$report = "local\guard\$stamp.txt"
$results = New-Object System.Collections.Generic.List[string]
$failed = $false
# Not beside another run of the port (the Julgador, 05/12/2026: a test ended 23:28:23 and the guard
# started at 23.28, sharing the card for a few seconds).
if (Get-Process ssn -ErrorAction SilentlyContinue) { throw "guard not started: an ssn.exe is still running" }
# The bytes the guard runs, taken at the start and again at the end (a rebuild during the run would
# make the report vouch for bytes it never ran: the Julgador, 05/12/2026).
$exeStart = & .\tools\build_hash.ps1 # ssn.exe and the three bridges
$dirty = if (git status --porcelain --untracked-files=no) { ' + uncommitted changes' } else { '' }
$commit = git log --oneline -1

function Note($check, $ok, $text) {
    $line = "{0,-8} {1,-11} {2}" -f ($(if ($ok) { 'PASS' } else { 'FAIL' })), $check, $text
    $script:results.Add($line)
    if (-not $ok) { $script:failed = $true }
    $line
}

# A check the run could not exercise (the Julgador's review of 05/12/2026: frame generation made no
# frame in any guard run, the window on monitor 2 has no focus, and the guard said nothing).
$untested = New-Object System.Collections.Generic.List[string]
function Untested($check, $text) {
    $line = "{0,-8} {1,-11} {2}" -f 'UNTESTED', $check, $text
    $script:results.Add($line)
    $script:untested.Add($text)
    $line
}

$us = '--game_base_dir="C:\PS4 Dumps\CUSA00223-app"', '--game_patch_dir="C:\PS4 Dumps\CUSA00223-patch"',
      '--game_language=17', '--game_voice_language=1', '--dlc_dir="C:\PS4 Dumps\inFAMOUS_Second_DLC"'
$base = @($us) + @('--display=2', '--sound=0') + @($More)
$walk = '--pad_walk=40', '--pad_turn=45', '--pad_turn_every=7'
$city = '10-f7-2026-11-16_00h59m46s'
$tunnel = '06-f7-2026-11-16_00h22m01s'
$fire = 'akomish-fire-us-2026-12-07'

function Run-Game($name, $save, $seconds, $at, $more, [switch]$Front) {
    $shotsArgs = @{ Save = $save; Seconds = $seconds; At = $at; Name = $name; A = ($base + $more) }
    if ($Shared) { $shotsArgs.Shared = $true }
    $job = $null
    if ($Front) { # -Focus: the port's window to the front every 5 s while it runs
        $job = Start-Job -ArgumentList ($seconds + 90) -ScriptBlock {
            param($limit)
            # Windows lets a background program take the focus only right after a key event: an Alt
            # press and release (no character, no menu once released) comes first (06/12/2026: a plain
            # AppActivate left the window without the focus and frame generation off).
            Add-Type -Namespace Guard -Name Win -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(System.IntPtr hwnd);
[DllImport("user32.dll")] public static extern System.IntPtr GetForegroundWindow();
[DllImport("user32.dll")] public static extern void keybd_event(byte key, byte scan, uint flags, System.UIntPtr extra);
[StructLayout(LayoutKind.Sequential)] public struct LastInput { public uint size; public uint time; }
[DllImport("user32.dll")] public static extern bool GetLastInputInfo(ref LastInput info);
'@
            $end = (Get-Date).AddSeconds($limit)
            $nudged = $null
            while ((Get-Date) -lt $end) {
                $p = Get-Process ssn -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
                # The owner back at the PC (a key or the mouse in the last 10 s, other than our own Alt):
                # his focus is left alone (the Julgador, 06/12/2026).
                $last = New-Object Guard.Win+LastInput
                $last.size = 8
                [void][Guard.Win]::GetLastInputInfo([ref]$last)
                $now = [Environment]::TickCount64 -band 0xFFFFFFFF # the same 32-bit clock as GetLastInputInfo
                $idle = ($now - [int64]$last.time + 0x100000000) % 0x100000000
                $ours = $nudged -ne $null -and [Math]::Abs([int64]$last.time - $nudged) -lt 500 # our own Alt
                if ($idle -lt 10000 -and -not $ours) { Start-Sleep -Seconds 5; continue }
                if ($p -and [Guard.Win]::GetForegroundWindow() -ne $p.MainWindowHandle) {
                    $nudged = [Environment]::TickCount64 -band 0xFFFFFFFF
                    [Guard.Win]::keybd_event(0x12, 0, 0, [UIntPtr]::Zero) # Alt down
                    [Guard.Win]::keybd_event(0x12, 0, 2, [UIntPtr]::Zero) # Alt up
                    [void][Guard.Win]::SetForegroundWindow($p.MainWindowHandle)
                }
                Start-Sleep -Seconds 5
            }
        }
    }
    $out = & .\tools\shots.ps1 @shotsArgs 2>&1 | Out-String
    if ($job) { Stop-Job $job; Remove-Job $job -Force }
    if ($out -match 'NOT RUN') { throw "guard stopped: $($out.Trim())" }
    if ($out -match '(DISK BUDGET EXCEEDED[^\r\n]*)') { throw "guard stopped: $($Matches[1])" } # tools\disk_budget.ps1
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

# 4. The forest fire (the owner, 08/12/2026: "Você não consegue colocar o do fogo junto aí pra
# justamente testar se trava, se tem algum BO?")
if ($Skip -notcontains 'fire') {
    $log = Run-Game 'guard-fire' $fire 100 @(90) @('--dlss=quality', '--pad_turn=45', '--pad_turn_every=7')
    Common-Checks 'fire' $log 90
    Picture-Check 'fire' 'out\guard-fire-90.png'
    $hitches = & python tools\hitches.py --from_second $FireLoadedBy $log 2>&1 | Out-String
    $over = [regex]::Match($hitches, '(\d+) frames over 50 ms')
    $long = if ($over.Success) { [int]$over.Groups[1].Value } else { -1 }
    Note 'fire' ($long -ge 0 -and $long -le 1) "frames over 50 ms after second ${FireLoadedBy}: $long (at most 1)"
    $w = Last-Match $log 'reads of the white stand-in by (\d+) textures'
    $white = if ($w) { [int]$w.Groups[1].Value } else { -1 }
    Note 'fire' ($white -ge 0 -and $white -le $WhiteMost) "textures read as the white stand-in: $white (at most $WhiteMost)"
}

# 5. City walk with frame generation
if ($Skip -notcontains 'city') {
    $seconds = [Math]::Max(90, 60 * $Minutes)
    # -Focus also plays the city full screen (1920x1080 on monitor 2, as the owner plays): DLSS's output and
    # frame generation's pictures grow with the size, so the card-memory peak of a 1280x720 window was
    # not his (the Julgador, 06/12/2026).
    $cityMore = $walk + '--dlss=quality', '--frame_generation=dlss'
    if ($Focus) { $cityMore += '--fullscreen=1' }
    $log = Run-Game 'guard-city' $city $seconds @($seconds - 10) $cityMore -Front:$Focus
    Common-Checks 'city' $log ($seconds - 10)
    Picture-Check 'city' "out\guard-city-$($seconds - 10).png"
    # The whole run, not the last line: the owner's failure was a peak (the Julgador, 05/12/2026).
    $lines = Select-String -Path $log -Pattern 'card memory: Windows lets the port use (\d+) MiB, it uses (\d+) MiB'
    if ($lines) {
        $peak = 0; $gap = [int]::MaxValue; $peakBudget = 0
        foreach ($l in $lines) {
            $budget = [int]$l.Matches[0].Groups[1].Value; $use = [int]$l.Matches[0].Groups[2].Value
            if ($use -gt $peak) { $peak = $use; $peakBudget = $budget }
            if ($budget - $use -lt $gap) { $gap = $budget - $use }
        }
        Note 'city' ($gap -gt 256) "card memory: peak use $peak of $peakBudget MiB Windows allows; smallest room left $gap MiB (needs over 256)"
    } else {
        Note 'city' $false 'no card memory line in the log'
    }
    $full = (Select-String -Path $log -Pattern "memory budget is used up" | Measure-Object).Count
    Note 'city' ($full -eq 0) "Streamline's card-memory-used-up warnings: $full"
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
    $made = 0
    foreach ($l in (Select-String -Path $log -Pattern '(\d+) presents with 2 or more')) { $made += [int]$l.Matches[0].Groups[1].Value }
    if ($made -gt 0) {
        Note 'city' $true "frame generation made frames: $made presents with a generated one"
    } else {
        Untested 'city' 'frame generation made no frame (the test window has no focus): its memory and its fixes were not exercised'
    }
    $missed = Last-Match $log '(\d+) writes left on blocks without memory \((\d+) blocks owed\)'
    if ($missed -and ($More -notcontains '--gpu_mirror_sparse_test=1')) {
        Note 'city' ([int]$missed.Groups[1].Value -eq 0) "writes of the game left on blocks without memory: $($missed.Groups[1].Value)"
        Note 'city' ([int]$missed.Groups[2].Value -eq 0) "blocks still owed at the end: $($missed.Groups[2].Value)"
    }
    $noRoom = (Select-String -Path $log -Pattern 'the card had no room for' | Measure-Object).Count
    Note 'city' ($noRoom -eq 0) "the card had no room for the copy's blocks: $noRoom times"
    $lost = Last-Match $log 'pieces written by programs on blocks without'
    if ($lost) {
        $l = Last-Match $log '(\d+) pieces written by programs on blocks without'
        Note 'city' ([int]$l.Groups[1].Value -eq 0) "program writes lost on blocks without memory: $($l.Groups[1].Value)"
    }
}

$verdict = if ($failed) { 'FAIL' } elseif ($untested.Count -gt 0) { 'PASS (with untested items)' } else { 'PASS' }
$exeEnd = & .\tools\build_hash.ps1
if ($exeEnd -ne $exeStart) {
    Note 'guard' $false "the build changed during the run ($exeStart at the start): this report vouches for nothing"
    $verdict = 'FAIL'
}
# What was tested: the program's own bytes (launcher\publish.ps1 compares them), the code and the
# options (publish.ps1 refuses a run with checks skipped or settings added).
$options = "skip=[$($Skip -join ',')] more=[$($More -join ' ')] minutes=$Minutes focus=$([int][bool]$Focus)"
$head = "guard $stamp, commit $commit$dirty, build sha256 ${exeStart}, $options`: $verdict"
Set-Content -Path $report -Value (@($head) + $results)
""
$head
"report: $report"
exit $(if ($failed) { 1 } else { 0 })
