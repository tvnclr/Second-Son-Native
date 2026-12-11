# SPDX-License-Identifier: GPL-3.0-or-later
# A picture proof (the owner's rule of 11/12/2026, local\handoff\night-2026-12-11.md part 3): one run
# of a test save in the owner's play conditions (his play copy's settings, read from his newest play
# session; 1920x1080 borderless fullscreen; the window kept in front), with -Frames consecutive final
# pictures saved from second -At on (the port's proof_at / proof_frames: read back in the normal
# frame-ahead path, so the run keeps its pace), then a video and, with -Crop, a strip of the same
# part of every frame. Everything goes to out\proof\<Name>\.
#   .\tools\proof.ps1 -Save akomish-fire-us-2026-12-07 -Name fire-before -At 40 -Frames 90 -Seconds 55
#   .\tools\proof.ps1 ... -A '--pad_turn=38','--pad_turn_ms=3000'      (a camera path: the same in before and after)
#   .\tools\proof.ps1 ... -Crop 860,80,480,270                          (x,y,w,h in the 1920x1080 picture)
# -Settings "<arguments>": instead of his newest session's. Exit code as tools\shots.ps1.
param([Parameter(Mandatory)][string]$Save, [Parameter(Mandatory)][string]$Name, [int]$At = 30, [int]$Frames = 90,
      [int]$Seconds = 0, [string[]]$A = @(), [string]$Settings = "", [string]$Crop = "", [int]$Display = 0,
      [string]$Exe = "build\RelWithDebInfo\ssn.exe", [switch]$Shared, [int]$VideoFps = 30, [switch]$KeepAll)
# -Display 0 is the main screen: tonight's only one (11/12/2026); with the owner at the PC use 2, and
# know that -Focus brings the window to the front every 2 s. After the video and the strip only a few
# frames stay (the first, every 15th, the last) unless -KeepAll: 90 PNG frames are about 500 MB.
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
if ($Seconds -le 0) { $Seconds = $At + [int][Math]::Ceiling($Frames / 30.0) + 10 }
$ffmpeg = "C:\Program Files\ShareX\ffmpeg.exe"

# His play settings: the arguments of his newest play session, without what only the launcher's own
# session needs (log, tape, marks, screen, time limit): the picture, the upscaler, the frame limit,
# the game folders and languages stay.
if ($Settings -eq "") {
    $session = Get-ChildItem "local\logs\sessions" -Directory | Sort-Object Name -Descending |
        Where-Object { Test-Path (Join-Path $_.FullName "session.txt") } | Select-Object -First 1
    $line = (Select-String -LiteralPath (Join-Path $session.FullName "session.txt") -Pattern '^arguments: (.*)$').Matches[0].Groups[1].Value
    $Settings = $line
    $from = "his play session $($session.Name)"
} else { $from = "-Settings" }
$keep = @()
foreach ($m in [regex]::Matches($Settings, '--([a-z0-9_]+)=("[^"]*"|.*?)(?= --|$)')) {
    $key = $m.Groups[1].Value; $value = $m.Groups[2].Value.Trim().Trim('"')
    if ($key -in @("window", "gpu_view", "timeout_seconds", "display", "fullscreen", "log_file", "moment_report",
                   "input_record", "user_dir", "sound", "game_base_dir", "game_patch_dir", "dlc_dir")) { continue }
    $keep += if ($value -match ' ') { "--$key=`"$value`"" } else { "--$key=$value" }
}
# The game's folders as the launcher has them now (the copy moved on 09/12/2026): tools\us_copy.ps1
# for the US copy, else the EU copy of local\ssn.cfg.
if ($Settings -match 'CUSA00223') { $keep += & (Join-Path $PSScriptRoot "us_copy.ps1") | Where-Object { $_ -match '^--(game_base_dir|game_patch_dir|dlc_dir)=' } }
$arguments = $keep + @("--fullscreen=1", "--display=$Display", "--sound=0", "--proof_at=$At", "--proof_frames=$Frames") + $A
$out = Join-Path $root "out\proof\$Name"
if (Test-Path $out) { throw "out\proof\$Name exists already: give another -Name" }
New-Item -ItemType Directory -Force $out | Out-Null
$note = @("proof $Name, $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')", "save: $Save", "settings from: $from",
          "arguments: $($arguments -join ' ')", "frames: $Frames from second $At, run $Seconds s")
$before = @{}
Get-ChildItem "local\captures" -Filter "proof-*.png" -ErrorAction SilentlyContinue | ForEach-Object { $before[$_.Name] = $true }
$shots = @{ Save = $Save; Seconds = $Seconds; Name = "proof-$Name"; A = $arguments; Exe = $Exe; Focus = $true }
if ($Shared) { $shots.Shared = $true }
& (Join-Path $PSScriptRoot "shots.ps1") @shots | ForEach-Object { $_; $note += $_ }
$code = $LASTEXITCODE
# The proof pictures of this run (the port writes them on threads of their own: wait until their
# number stops growing, at most 3 minutes).
. (Join-Path $PSScriptRoot "wait.ps1")
$last = -1
Wait-For "the proof pictures to be written" {
    $now = @(Get-ChildItem "local\captures" -Filter "proof-*.png" | Where-Object { -not $before.ContainsKey($_.Name) }).Count
    $stable = $now -eq $script:last -and $now -gt 0
    $script:last = $now
    $stable -or $now -ge $Frames
} -Seconds 180 -PollMs 3000 | Out-Null
$made = @(Get-ChildItem "local\captures" -Filter "proof-*.png" | Where-Object { -not $before.ContainsKey($_.Name) })
$ordered = $made | Sort-Object { [int]($_.BaseName -replace '^proof-\d+-', '') }
$n = 0
foreach ($file in $ordered) { Move-Item $file.FullName (Join-Path $out ("f{0:D4}.png" -f $n)); $n++ }
$note += "pictures: $n of $Frames (out\proof\$Name\f0000.png ...)"
Copy-Item "out\proof-$Name.log" (Join-Path $out "ssn.log")
if (Test-Path "out\proof-$Name.build") { $note += Get-Content "out\proof-$Name.build" }
$focus = Select-String -LiteralPath (Join-Path $out "ssn.log") -Pattern 'proof: frames' | Select-Object -First 1
if ($focus) { $note += $focus.Line.Trim() }
if ($n -gt 0) {
    & $ffmpeg -hide_banner -loglevel error -y -framerate $VideoFps -i (Join-Path $out "f%04d.png") -c:v libx264 -crf 14 `
        -pix_fmt yuv420p (Join-Path $out "video.mp4")
    $note += "video: out\proof\$Name\video.mp4 ($VideoFps pictures a second)"
    # Frames far darker or brighter than the frames around them: the mean brightness of every frame of
    # the video, and the frames under 0.8 or over 1.25 times the middle value of the 41 around (the
    # judge, 11/12/2026: comparing with the frames two away missed a blackout longer than four frames).
    # A place to look at, not a finding: on 11/12 such frames were a passer-by in front of the camera.
    # A stretch longer than twenty frames becomes the middle value itself and is not flagged: "none"
    # means no short odd stretch, not that the brightness never changed.
    Push-Location $out
    & $ffmpeg -hide_banner -loglevel error -i video.mp4 -vf "scale=320:180,signalstats,metadata=print:key=lavfi.signalstats.YAVG:file=brightness.txt" -f null - 2>$null
    Pop-Location
    $levels = @([regex]::Matches((Get-Content -LiteralPath (Join-Path $out "brightness.txt") -Raw -ErrorAction SilentlyContinue) + "", 'YAVG=([0-9.]+)') |
                ForEach-Object { [double]$_.Groups[1].Value })
    $odd = @(for ($i = 0; $i -lt $levels.Count; $i++) {
        $from = [Math]::Max(0, $i - 20); $to = [Math]::Min($levels.Count - 1, $i + 20)
        $around = @($levels[$from..$to] | Sort-Object)
        $middle = $around[[int]($around.Count / 2)]
        if ($levels[$i] -lt 0.8 * $middle -or $levels[$i] -gt 1.25 * $middle) { "{0} ({1:N1})" -f $i, $levels[$i] }
    })
    $note += "frames far from the brightness around them (to look at, not a finding): " + $(if ($odd.Count) { $odd -join ', ' } else { "none" }) + " (of $($levels.Count))"
    if ($odd.Count) { "proof: frames far from the brightness around them (to look at): $($odd -join ', ')" }
    if ($Crop -ne "") {
        $c = $Crop.Split(',') | ForEach-Object { [int]$_ }
        $cols = [Math]::Min(8, $n); $rows = [Math]::Min(6, [int][Math]::Ceiling($n / [double]$cols))
        & $ffmpeg -hide_banner -loglevel error -y -framerate $VideoFps -i (Join-Path $out "f%04d.png") `
            -vf "crop=$($c[2]):$($c[3]):$($c[0]):$($c[1]),tile=${cols}x${rows}" -frames:v 1 (Join-Path $out "strip.png")
        & $ffmpeg -hide_banner -loglevel error -y -framerate $VideoFps -i (Join-Path $out "f%04d.png") `
            -vf "crop=$($c[2]):$($c[3]):$($c[0]):$($c[1]),scale=iw*2:ih*2:flags=neighbor" -c:v libx264 -crf 12 -pix_fmt yuv420p `
            (Join-Path $out "crop.mp4")
        $note += "crop ${Crop}: out\proof\$Name\strip.png (the first $($cols * $rows) frames), crop.mp4 (2x)"
    }
}
if (-not $KeepAll -and $n -gt 2) {
    # This script's own frames (AGENTS.md rule 6a): the video and the strip hold them all.
    $dropped = 0
    for ($i = 1; $i -lt $n - 1; $i++) {
        if ($i % 15 -ne 0) { Remove-Item -LiteralPath (Join-Path $out ("f{0:D4}.png" -f $i)); $dropped++ }
    }
    $note += "frames kept: f0000, every 15th, the last ($dropped others removed after the video; -KeepAll keeps them)"
}
$note | Set-Content -LiteralPath (Join-Path $out "README.txt") -Encoding utf8
"proof: $n picture(s) in out\proof\$Name"
exit $code
