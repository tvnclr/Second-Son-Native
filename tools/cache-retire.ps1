# SPDX-License-Identifier: GPL-3.0-or-later
# Retires the kept translations of translator versions no longer in use (disk clean-up, task 2,
# 10/12/2026; the developer's PC: a player's copy retires them in the port itself since 11/12/2026). Only local\cache\compute\translations; never local\cache\compute\graphics or the
# loose .bin files of local\cache\compute. Nothing is deleted: what leaves is MOVED (same drive,
# nothing written again) to local\quarantine\<yyyy-mm-dd>\local\cache\compute\translations, with a
# manifest.txt that says what left, why and how to put it back. Emptying the quarantine is the
# owner's call, batch by batch.
#
#   .\tools\cache-retire.ps1           # report only: per translator stamp, its date, files, MB, stays or leaves
#   .\tools\cache-retire.ps1 -Apply    # writes the manifest, then moves
#
# The rules (the owner's numbers: 14 days):
# - A stamp is IN USE when its used_<stamp>.txt or last_used_<stamp>.txt changed in the last 14 days
#   (the port writes last_used_<stamp>.txt at most once a day when it starts with that translator).
# - Stay: every vs_/ps_ file named in the list of at least one stamp in use ("v <key>" = vs_<key>.bin,
#   "p <key>" = ps_<key>.bin); the lists and last_used files of the stamps in use; every prepared_*.bin.
# - Leave: every other vs_/ps_ file (those named in no list at all are counted as "no list"); the
#   used_ and last_used_ files of the stamps out of use.
# -Apply moves nothing when: ssn.exe, ssn_a, ssn_b, ssn_c or shadPS4 is open; the stamp of the newest
# prepared_*.bin is not in use; no stamp would stay.
param([switch]$Apply)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$relative = "local\cache\compute\translations"
$folder = Join-Path $root $relative
$days = 14
if (-not (Test-Path -LiteralPath $folder)) { "cache-retire: no folder ${relative}: nothing to do"; exit 0 }
$since = (Get-Date).AddDays(-$days)

# Every file of the folder, by name.
$files = @{}
foreach ($info in ([IO.DirectoryInfo]::new($folder)).EnumerateFiles()) { $files[$info.Name] = $info }

# The stamps: from used_ and last_used_ files.
$stamps = @{}
function Get-Stamp([string]$stamp) {
    if (-not $script:stamps.ContainsKey($stamp)) {
        $script:stamps[$stamp] = [pscustomobject]@{ Stamp = $stamp; Used = $null; LastUsed = $null; Date = [datetime]::MinValue
                                                    InUse = $false; Named = 0; NamedBytes = 0L; Leaving = 0; LeavingBytes = 0L }
    }
    $script:stamps[$stamp]
}
foreach ($name in $files.Keys) {
    if ($name -match '^used_([0-9a-f]{16})\.txt$') { (Get-Stamp $Matches[1]).Used = $files[$name] }
    elseif ($name -match '^last_used_([0-9a-f]{16})\.txt$') { (Get-Stamp $Matches[1]).LastUsed = $files[$name] }
}
foreach ($s in $stamps.Values) {
    foreach ($f in @($s.Used, $s.LastUsed)) { if ($f -and $f.LastWriteTime -gt $s.Date) { $s.Date = $f.LastWriteTime } }
    $s.InUse = $s.Date -gt $since
}

# What each list names (only files that exist count).
$keep = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
$namedBy = @{} # file name -> newest stamp out of use that names it (to say whose a leaving file was)
foreach ($s in ($stamps.Values | Sort-Object Date)) {
    if (-not $s.Used) { continue }
    foreach ($line in [IO.File]::ReadLines($s.Used.FullName)) {
        if ($line -notmatch '^([vp]) ([0-9a-f]{16})') { continue }
        $name = ($(if ($Matches[1] -eq 'v') { 'vs_' } else { 'ps_' })) + $Matches[2] + '.bin'
        if (-not $files.ContainsKey($name)) { continue }
        $s.Named++
        $s.NamedBytes += $files[$name].Length
        if ($s.InUse) { [void]$keep.Add($name) } else { $namedBy[$name] = $s.Stamp }
    }
}

# What leaves.
$leaving = [Collections.Generic.List[IO.FileInfo]]::new()
$noList = 0; $noListBytes = 0L
$why = @{} # file name -> stamp it is counted under, or "no list"
foreach ($name in $files.Keys) {
    $info = $files[$name]
    if ($name -match '^(vs|ps)_[0-9a-f]{16}\.bin$') {
        if ($keep.Contains($name)) { continue }
        $leaving.Add($info)
        if ($namedBy.ContainsKey($name)) {
            $s = $stamps[$namedBy[$name]]; $s.Leaving++; $s.LeavingBytes += $info.Length; $why[$name] = $s.Stamp
        } else { $noList++; $noListBytes += $info.Length; $why[$name] = "no list" }
    } elseif ($name -match '^(used|last_used)_([0-9a-f]{16})\.txt$') {
        $s = $stamps[$Matches[2]]
        if (-not $s.InUse) { $leaving.Add($info); $s.Leaving++; $s.LeavingBytes += $info.Length; $why[$name] = $s.Stamp }
    }
}

# The report.
$MB = { param($b) "{0:N1}" -f ($b / 1MB) }
$totalBytes = ($files.Values | Measure-Object Length -Sum).Sum
$leavingBytes = ($leaving | Measure-Object Length -Sum).Sum
$prepared = @($files.Values | Where-Object { $_.Name -match '^prepared_([0-9a-f]{16})(-[0-9a-f]{16})?\.bin$' } | Sort-Object LastWriteTime)
$report = [Collections.Generic.List[string]]::new()
$report.Add("cache-retire: $relative, $(Get-Date -Format 'yyyy-MM-dd HH:mm'); a stamp is in use when its list or last_used mark changed in the last $days days (since $($since.ToString('yyyy-MM-dd HH:mm')))")
$report.Add("")
$report.Add(("{0,-16}  {1,-16}  {2,-6}  {3,13}  {4,10}  {5,13}  {6,10}" -f "stamp", "last used", "", "files named", "MB", "files leaving", "MB leaving"))
foreach ($s in ($stamps.Values | Sort-Object Date -Descending)) {
    $report.Add(("{0,-16}  {1,-16}  {2,-6}  {3,13:N0}  {4,10}  {5,13:N0}  {6,10}" -f $s.Stamp, $s.Date.ToString('yyyy-MM-dd HH:mm'),
        $(if ($s.InUse) { "stays" } else { "leaves" }), $s.Named, (& $MB $s.NamedBytes), $s.Leaving, (& $MB $s.LeavingBytes)))
}
$report.Add(("{0,-16}  {1,-16}  {2,-6}  {3,13}  {4,10}  {5,13:N0}  {6,10}" -f "no list", "", "leaves", "", "", $noList, (& $MB $noListBytes)))
$report.Add("")
$report.Add("(a file named by several lists is counted under each list's 'files named', and once under 'leaving': with the newest stamp out of use that names it)")
$report.Add(("prepared bundles (all stay): {0}" -f (($prepared | ForEach-Object { "$($_.Name) $(& $MB $_.Length) MB" }) -join "; ")))
$report.Add(("in the folder: {0:N0} files, {1:N2} GB; stamps: {2} in use, {3} out of use" -f $files.Count, ($totalBytes / 1GB),
    @($stamps.Values | Where-Object InUse).Count, @($stamps.Values | Where-Object { -not $_.InUse }).Count))
$report.Add(("would stay: {0:N0} files, {1:N2} GB; would leave: {2:N0} files, {3:N2} GB" -f ($files.Count - $leaving.Count),
    (($totalBytes - $leavingBytes) / 1GB), $leaving.Count, ($leavingBytes / 1GB)))
$report
if (-not $Apply) { exit 0 }

# -Apply: the locks first; one failed moves nothing.
$open = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -in @('ssn', 'ssn_a', 'ssn_b', 'ssn_c', 'shadPS4') })
if ($open.Count -gt 0) { "NOT APPLIED: open now: $(($open | ForEach-Object ProcessName | Sort-Object -Unique) -join ', '); nothing was moved"; exit 1 }
if ($prepared.Count -gt 0) {
    $newest = $prepared[-1].Name.Substring(9, 16)
    if (-not ($stamps.ContainsKey($newest) -and $stamps[$newest].InUse)) {
        "NOT APPLIED: the stamp of the newest bundle ($($prepared[-1].Name)) is not in use; nothing was moved"; exit 1
    }
}
if (@($stamps.Values | Where-Object InUse).Count -lt 1) { "NOT APPLIED: no stamp would stay; nothing was moved"; exit 1 }
if ($leaving.Count -eq 0) { "applied: nothing to move"; exit 0 }

$batch = Join-Path $root ("local\quarantine\" + (Get-Date -Format 'yyyy-MM-dd'))
$into = Join-Path $batch $relative
New-Item -ItemType Directory -Force $into | Out-Null
$manifest = Join-Path $batch "manifest.txt"
$text = [Text.StringBuilder]::new()
[void]$text.AppendLine("Batch moved by tools\cache-retire.ps1 -Apply at $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')")
[void]$text.AppendLine("From: $relative (under the project's root)")
[void]$text.AppendLine("To:   $($into.Substring($root.Length + 1))")
[void]$text.AppendLine("Why:  translations of translator versions (stamps) whose list and last_used mark did not change in the last $days days, and files named in no list; a file named by a stamp in use stayed, and so did every prepared_*.bin")
[void]$text.AppendLine("")
[void]$text.AppendLine("By stamp (files, MB):")
foreach ($s in ($stamps.Values | Where-Object { $_.Leaving -gt 0 } | Sort-Object Date -Descending)) {
    [void]$text.AppendLine(("  {0}  last used {1}  {2,8:N0} files  {3,10} MB" -f $s.Stamp, $s.Date.ToString('yyyy-MM-dd'), $s.Leaving, (& $MB $s.LeavingBytes)))
}
[void]$text.AppendLine(("  no list                                {0,8:N0} files  {1,10} MB" -f $noList, (& $MB $noListBytes)))
[void]$text.AppendLine(("  total                                  {0,8:N0} files  {1,10} MB" -f $leaving.Count, (& $MB $leavingBytes)))
[void]$text.AppendLine("")
[void]$text.AppendLine("To put it all back (no game open), in PowerShell from the project's root:")
[void]$text.AppendLine("  Get-ChildItem -File '$($into.Substring($root.Length + 1))' | Move-Item -Destination '$relative'")
[void]$text.AppendLine("Emptying this batch: only on the owner's order naming it.")
[void]$text.AppendLine("")
[IO.File]::AppendAllText($manifest, $text.ToString(), [Text.UTF8Encoding]::new($false))

$moved = 0; $movedBytes = 0L; $skipped = 0
foreach ($info in $leaving) {
    $target = Join-Path $into $info.Name
    if (Test-Path -LiteralPath $target) { $skipped++; continue } # never written over
    [IO.File]::Move($info.FullName, $target)
    $moved++; $movedBytes += $info.Length
}
$line = "moved: {0:N0} files, {1:N2} GB into {2}; {3} already in the batch, left where they were" -f $moved, ($movedBytes / 1GB), $batch.Substring($root.Length + 1), $skipped
[IO.File]::AppendAllText($manifest, $line + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))
$line
"manifest: $($manifest.Substring($root.Length + 1))"
