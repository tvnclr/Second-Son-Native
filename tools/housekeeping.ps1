# SPDX-License-Identifier: GPL-3.0-or-later
#Requires -Version 7
# Report on what is kept on disk in local\ and out\ (disk clean-up, task 3, 10/12/2026), by the
# registry docs\local-folders.md: per row its class, files, GB and newest file; what SCRATCH would
# send to the quarantine (14 days without a change); items no row names (UNREGISTERED); the owner's
# F8 marks; the quarantine's batches; the git worktrees; and tools\cache-retire.ps1's report.
#
#   .\tools\housekeeping.ps1           # report only
#   .\tools\housekeeping.ps1 -Apply    # task 4: moves what the report shows as leaving
#
# Without -Apply it only reads and reports. With -Apply it MOVES (never copies, never deletes) exactly
# what the report shows as leaving: SCRATCH items with no change in 14 days and UNREGISTERED items with
# no change in 7 days, into local\quarantine\<yyyy-mm-dd>\ + the item's path from the project's root,
# after writing the batch's manifest.txt (path, files, MB, why, how to put it back). It never touches
# OWNER, PERMANENT, MANAGED, TEST-HOME or UNKNOWN rows, nor a git worktree, nor an item already in the
# batch. Its locks (one failed: nothing is moved): no ssn.exe, ssn_a, ssn_b, ssn_c or shadPS4 open; the
# newest log of local\logs\backup is under 48 hours old and ends in "OK"; no UNKNOWN row in the
# registry. It does not call tools\cache-retire.ps1 -Apply. Emptying the quarantine: only on the
# owner's order naming the batch. The numbers (14 and 7 days, 48 hours) change only at the owner's word.
#
# Either way it writes its report to local\logs\housekeeping\<date_time>.txt and the date to
# local\housekeeping-last.txt.
param([switch]$Apply)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$days = 14
$since = (Get-Date).AddDays(-$days)
$unregisteredDays = 7
$unregisteredSince = (Get-Date).AddDays(-$unregisteredDays)
$started = Get-Date

# ---- the registry ----
$registry = Join-Path $root "docs\local-folders.md"
$rows = [Collections.Generic.List[object]]::new()
$inside = $false
foreach ($line in [IO.File]::ReadAllLines($registry)) {
    if ($line -match 'registry:start') { $inside = $true; continue }
    if ($line -match 'registry:end') { break }
    if (-not $inside -or $line -notmatch '^\|\s*`') { continue }
    $cells = $line.Trim().Trim('|').Split('|') | ForEach-Object { $_.Trim() }
    $path = $cells[0].Trim('`')
    # A "*" matches any characters but a backslash: a row names items of one level only.
    $regex = '^' + ([regex]::Escape($path) -replace '\\\*', '[^\\]*') + '$'
    $rows.Add([pscustomobject]@{ Path = $path; Regex = [regex]::new($regex, 'IgnoreCase'); Kind = $cells[1]; Class = $cells[2]
                                 Leaves = $cells[3]; Items = [Collections.Generic.List[object]]::new() })
}
function Find-Row([string]$relative, [bool]$isDir, $except = $null) {
    foreach ($row in $script:rows) {
        if ($row -eq $except) { continue }
        if ($row.Kind -eq 'dir' -and -not $isDir) { continue }
        if ($row.Kind -eq 'file' -and $isDir) { continue }
        if ($row.Regex.IsMatch($relative)) { return $row }
    }
    $null
}

# ---- measuring, once per path ----
$options = [IO.EnumerationOptions]::new()
$options.RecurseSubdirectories = $true
$options.IgnoreInaccessible = $true
$options.AttributesToSkip = [IO.FileAttributes]::ReparsePoint
$measured = @{}
function Measure-Item([string]$full) {
    if ($script:measured.ContainsKey($full)) { return $script:measured[$full] }
    $m = [pscustomobject]@{ Files = 0L; Bytes = 0L; Newest = [datetime]::MinValue; HasMark = $false }
    if ([IO.Directory]::Exists($full)) {
        foreach ($f in [IO.DirectoryInfo]::new($full).EnumerateFiles('*', $script:options)) {
            $m.Files++; $m.Bytes += $f.Length
            if ($f.LastWriteTime -gt $m.Newest) { $m.Newest = $f.LastWriteTime }
            if (-not $m.HasMark -and $f.FullName.Substring($full.Length) -match '\\moment-') { $m.HasMark = $true }
        }
    } elseif ([IO.File]::Exists($full)) {
        $f = [IO.FileInfo]::new($full)
        $m.Files = 1; $m.Bytes = $f.Length; $m.Newest = $f.LastWriteTime
        $m.HasMark = $f.Name -like 'moment-*'
    }
    $script:measured[$full] = $m
    $m
}
function Rel([string]$full) { $full.Substring($root.Length + 1) }
function GB($bytes) { "{0:N2}" -f ($bytes / 1GB) }
function Day($date) { if ($date -eq [datetime]::MinValue) { "-" } else { $date.ToString('yyyy-MM-dd') } }

# ---- the git worktrees (never leave) ----
$worktrees = @()
foreach ($line in (git -C $root worktree list --porcelain 2>$null)) {
    if ($line -like 'worktree *') { $worktrees += [IO.Path]::GetFullPath($line.Substring(9).Replace('/', '\')) }
}
$isWorktree = { param($full) $worktrees -contains $full.TrimEnd('\') -and $full.TrimEnd('\') -ne $root }

# ---- the items: first level of local\, local\captures, local\cache, local\handoff, and out ----
$items = [Collections.Generic.List[object]]::new()
$parents = @("local", "local\captures", "local\cache", "local\handoff")
foreach ($parent in $parents) {
    $dir = Join-Path $root $parent
    if (-not (Test-Path -LiteralPath $dir)) { continue }
    foreach ($entry in [IO.DirectoryInfo]::new($dir).EnumerateFileSystemInfos()) {
        $items.Add([pscustomobject]@{ Full = $entry.FullName; Rel = (Rel $entry.FullName); IsDir = $entry -is [IO.DirectoryInfo] })
    }
}
if (Test-Path -LiteralPath (Join-Path $root "out")) { $items.Add([pscustomobject]@{ Full = (Join-Path $root "out"); Rel = "out"; IsDir = $true }) }
$parentRows = @{} # rows of the parents themselves: their content is counted by the rows of their items
$unregistered = [Collections.Generic.List[object]]::new()
foreach ($item in $items) {
    $row = Find-Row $item.Rel $item.IsDir
    if ($null -eq $row) { $unregistered.Add($item); continue }
    $row.Items.Add($item)
    if ($parents -contains $item.Rel) { $parentRows[$row.Path] = $true }
}

# Rows that name one path deeper than the items (local\logs\sessions, out\release): measured as they are.
foreach ($row in $rows) {
    if ($row.Items.Count -eq 0 -and $row.Path -notmatch '\*') {
        $full = Join-Path $root $row.Path
        if (Test-Path -LiteralPath $full) { $row.Items.Add([pscustomobject]@{ Full = $full; Rel = $row.Path; IsDir = (Test-Path -LiteralPath $full -PathType Container) }) }
    }
}

# ---- what SCRATCH would send to the quarantine ----
$leaving = [Collections.Generic.List[object]]::new()
$staying = [Collections.Generic.List[string]]::new() # SCRATCH items kept, and why
function Test-Unit($full, [string]$rel, $row) {
    if (& $isWorktree $full) { $script:staying.Add("$rel (a git worktree)"); return }
    $m = Measure-Item $full
    # The owner's F8 marks are OWNER in local\captures and local\logs only (marks of test runs in out\ are not).
    if ($m.HasMark -and $rel -match '^local\\(captures|logs)\\') { $script:staying.Add("$rel (holds F8 marks)"); return }
    if ($m.Newest -lt $script:since) {
        $script:leaving.Add([pscustomobject]@{ Rel = $rel; Row = $row.Path; Files = $m.Files; Bytes = $m.Bytes; Newest = $m.Newest })
    }
}
foreach ($row in ($rows | Where-Object Class -eq 'SCRATCH')) {
    foreach ($item in $row.Items) {
        if ($row.Leaves -eq 'item') { Test-Unit $item.Full $item.Rel $row; continue }
        foreach ($child in [IO.DirectoryInfo]::new($item.Full).EnumerateFileSystemInfos()) {
            $rel = Rel $child.FullName
            $own = Find-Row $rel ($child -is [IO.DirectoryInfo]) $row
            if ($null -ne $own -and $own.Class -ne 'SCRATCH') { $staying.Add("$rel ($($own.Class), its own row)"); continue }
            if ($null -ne $own -and $own.Path -notmatch '\*') { continue } # a SCRATCH row of its own (out\release) decides for it
            Test-Unit $child.FullName $rel $row
        }
    }
}

# ---- the report ----
$out = [Collections.Generic.List[string]]::new()
$out.Add("housekeeping: report of $($started.ToString('yyyy-MM-dd HH:mm')) (registry docs\local-folders.md; SCRATCH leaves after $days days: older than $($since.ToString('yyyy-MM-dd HH:mm')))")
$out.Add($(if ($Apply) { "Run with -Apply: what leaves is MOVED to the quarantine (section at the end); nothing is deleted." } else { "This report moves and deletes nothing." }))
$out.Add("")
$out.Add("== By row")
$out.Add(("{0,-36} {1,-9} {2,6} {3,11} {4,9} {5,-10}" -f "path", "class", "items", "files", "GB", "newest"))
foreach ($row in $rows) {
    if ($parentRows.ContainsKey($row.Path)) { $out.Add(("{0,-36} {1,-9} {2,6} {3,11} {4,9} {5,-10}" -f $row.Path, $row.Class, 1, "", "", "(its items' rows)")); continue }
    $files = 0L; $bytes = 0L; $newest = [datetime]::MinValue
    foreach ($item in $row.Items) {
        $m = Measure-Item $item.Full
        $files += $m.Files; $bytes += $m.Bytes; if ($m.Newest -gt $newest) { $newest = $m.Newest }
    }
    $out.Add(("{0,-36} {1,-9} {2,6:N0} {3,11:N0} {4,9} {5,-10}" -f $row.Path, $row.Class, $row.Items.Count, $files, (GB $bytes), (Day $newest)))
}
$out.Add("")
$out.Add("== SCRATCH: what would leave (no change in $days days)")
$byRow = $leaving | Group-Object Row
foreach ($g in $byRow) {
    $out.Add(("{0,-36} {1,6:N0} items {2,11:N0} files {3,9} GB" -f $g.Name, $g.Count, ($g.Group | Measure-Object Files -Sum).Sum, (GB ($g.Group | Measure-Object Bytes -Sum).Sum)))
}
$out.Add(("{0,-36} {1,6:N0} items {2,11:N0} files {3,9} GB" -f "total", $leaving.Count, ($leaving | Measure-Object Files -Sum).Sum, (GB ($leaving | Measure-Object Bytes -Sum).Sum)))
if ($staying.Count -gt 0) { $out.Add("kept although under a SCRATCH row: " + ($staying -join "; ")) }
$out.Add("")
$out.Add("== UNREGISTERED (no row in docs\local-folders.md): $($unregistered.Count); one with no change in $unregisteredDays days would leave")
foreach ($item in $unregistered) {
    $m = Measure-Item $item.Full
    $age = if ($m.Newest -eq [datetime]::MinValue) { "empty" } else { "{0:N0} days old" -f ((Get-Date) - $m.Newest).TotalDays }
    $goes = ""
    if (& $isWorktree $item.Full) { $goes = ", a git worktree: stays" }
    elseif ($m.Newest -lt $unregisteredSince) {
        $goes = ", would leave"
        $leaving.Add([pscustomobject]@{ Rel = $item.Rel; Row = "(UNREGISTERED)"; Files = $m.Files; Bytes = $m.Bytes; Newest = $m.Newest })
    }
    $out.Add(("  {0}  ({1:N0} files, {2} GB, {3}{4})" -f $item.Rel, $m.Files, (GB $m.Bytes), $age, $goes))
}
$out.Add("")
$out.Add("== UNKNOWN (never leave; questions for the owner)")
foreach ($row in ($rows | Where-Object Class -eq 'UNKNOWN')) {
    $m = $row.Items | ForEach-Object { Measure-Item $_.Full }
    $out.Add(("  {0}  ({1:N0} files, {2} GB)" -f $row.Path, ($m | Measure-Object Files -Sum).Sum, (GB ($m | Measure-Object Bytes -Sum).Sum)))
}
$out.Add("")
# The owner's F8 marks: moment-* in local\captures (first level) and anywhere in local\logs.
$marks = 0; $markBytes = 0L; $oldest = [datetime]::MaxValue
$places = @()
$cap = Join-Path $root "local\captures"
if (Test-Path -LiteralPath $cap) { $places += [IO.DirectoryInfo]::new($cap).EnumerateFileSystemInfos('moment-*') }
$logs = Join-Path $root "local\logs"
if (Test-Path -LiteralPath $logs) { $places += [IO.DirectoryInfo]::new($logs).EnumerateFileSystemInfos('moment-*', $options) }
foreach ($p in $places) {
    $m = Measure-Item $p.FullName
    $markBytes += $m.Bytes
    if ($p -is [IO.FileInfo] -and $p.Name -match '^moment-\d+\.txt$') { $marks++; if ($p.LastWriteTime -lt $oldest) { $oldest = $p.LastWriteTime } }
}
$out.Add(("== OWNER: F8 marks in local\captures and local\logs: {0:N0} marks (moment-<frame>.txt), {1} GB with their files, the oldest {2}" -f $marks, (GB $markBytes), $(if ($marks) { Day $oldest } else { "-" })))
$out.Add("")
$out.Add("== Quarantine (local\quarantine): emptied only on the owner's order naming the batch")
$q = Join-Path $root "local\quarantine"
if (Test-Path -LiteralPath $q) {
    foreach ($batch in [IO.DirectoryInfo]::new($q).EnumerateDirectories()) {
        $m = Measure-Item $batch.FullName
        $made = [datetime]::MinValue
        $age = if ([datetime]::TryParseExact($batch.Name, 'yyyy-MM-dd', $null, 'None', [ref]$made)) { "{0:N0} days" -f ((Get-Date).Date - $made).TotalDays } else { "?" }
        $out.Add(("  {0}  {1:N0} files, {2} GB, age {3}" -f $batch.Name, $m.Files, (GB $m.Bytes), $age))
    }
} else { $out.Add("  none") }
$out.Add("")
$out.Add("== Git worktrees (never leave)")
foreach ($w in $worktrees) {
    $m = Measure-Item $w
    $last = git -C $w log -1 --format=%ci 2>$null
    $out.Add(("  {0}  {1} GB, last commit {2}" -f $w, (GB $m.Bytes), $last))
}
$out.Add("")
$out.Add("== tools\cache-retire.ps1 (report)")
foreach ($line in (& (Join-Path $PSScriptRoot "cache-retire.ps1"))) { $out.Add("  $line") }
$out.Add("")

# ---- -Apply: the locks, the manifest, then the moves ----
if ($Apply) {
    $out.Add("== -Apply")
    $locks = [Collections.Generic.List[string]]::new()
    $open = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -in @('ssn', 'ssn_a', 'ssn_b', 'ssn_c', 'shadPS4') })
    if ($open.Count -gt 0) { $locks.Add("open now: $(($open | ForEach-Object ProcessName | Sort-Object -Unique) -join ', ')") }
    $backupLogs = Join-Path $root "local\logs\backup"
    $lastLog = if (Test-Path -LiteralPath $backupLogs) { [IO.DirectoryInfo]::new($backupLogs).GetFiles('*.log') | Sort-Object LastWriteTime | Select-Object -Last 1 }
    if ($null -eq $lastLog) { $locks.Add("no backup log in local\logs\backup") }
    else {
        $lastLine = @([IO.File]::ReadAllLines($lastLog.FullName) | Where-Object { $_.Trim() -ne '' }) | Select-Object -Last 1
        if (((Get-Date) - $lastLog.LastWriteTime).TotalHours -ge 48) { $locks.Add("the last backup log ($($lastLog.Name)) is 48 hours old or older") }
        if ("$lastLine".Trim() -ne 'OK') { $locks.Add("the last backup log ($($lastLog.Name)) does not end in OK") }
    }
    $unknown = @($rows | Where-Object Class -eq 'UNKNOWN')
    if ($unknown.Count -gt 0) { $locks.Add("UNKNOWN rows in the registry: $(($unknown | ForEach-Object Path) -join ', ')") }
    if ($locks.Count -gt 0) {
        $out.Add("NOT APPLIED: " + ($locks -join "; ") + "; nothing was moved")
    } elseif ($leaving.Count -eq 0) {
        $out.Add("applied: nothing to move (0 items)")
    } else {
        $batch = Join-Path $root ("local\quarantine\" + (Get-Date -Format 'yyyy-MM-dd'))
        New-Item -ItemType Directory -Force $batch | Out-Null
        $manifest = Join-Path $batch "manifest.txt"
        $text = [Text.StringBuilder]::new()
        [void]$text.AppendLine("Batch moved by tools\housekeeping.ps1 -Apply at $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss') (registry docs\local-folders.md)")
        [void]$text.AppendLine("Each item keeps its path from the project's root under $(Rel $batch)\.")
        [void]$text.AppendLine("Why: a SCRATCH row's item with no change in $days days, or an UNREGISTERED item with no change in $unregisteredDays days (the date of its newest file).")
        [void]$text.AppendLine("To put one back (no game open), in PowerShell from the project's root: Move-Item -LiteralPath '$(Rel $batch)\<path>' -Destination '<path>'")
        [void]$text.AppendLine("Emptying this batch: only on the owner's order naming it.")
        [void]$text.AppendLine("")
        [void]$text.AppendLine(("{0,-70} {1,9} {2,11}  {3}" -f "path", "files", "MB", "why"))
        foreach ($l in ($leaving | Sort-Object Rel)) {
            $why = if ($l.Row -eq '(UNREGISTERED)') { "UNREGISTERED" } else { "SCRATCH row $($l.Row)" }
            [void]$text.AppendLine(("{0,-70} {1,9:N0} {2,11:N1}  {3}, newest file {4}" -f $l.Rel, $l.Files, ($l.Bytes / 1MB), $why, (Day $l.Newest)))
        }
        [void]$text.AppendLine("")
        [IO.File]::AppendAllText($manifest, $text.ToString(), [Text.UTF8Encoding]::new($false))
        $moved = 0; $movedFiles = 0L; $movedBytes = 0L
        $notMoved = [Collections.Generic.List[string]]::new()
        foreach ($l in $leaving) {
            $from = Join-Path $root $l.Rel
            $to = Join-Path $batch $l.Rel
            # Checked again just before the move: a worktree, a non-SCRATCH row, an item already in the batch.
            if (& $isWorktree $from) { $notMoved.Add("$($l.Rel): a git worktree"); continue }
            $isDir = [IO.Directory]::Exists($from)
            $own = Find-Row $l.Rel $isDir
            if ($null -ne $own -and $own.Class -ne 'SCRATCH' -and $l.Row -eq '(UNREGISTERED)') { $notMoved.Add("$($l.Rel): row $($own.Path) is $($own.Class)"); continue }
            if ((Test-Path -LiteralPath $to)) { $notMoved.Add("$($l.Rel): already in the batch"); continue }
            try {
                New-Item -ItemType Directory -Force (Split-Path -Parent $to) | Out-Null
                if ($isDir) { [IO.Directory]::Move($from, $to) } else { [IO.File]::Move($from, $to) }
                $moved++; $movedFiles += $l.Files; $movedBytes += $l.Bytes
            } catch { $notMoved.Add("$($l.Rel): $($_.Exception.Message)") }
        }
        $line = "moved: {0:N0} items, {1:N0} files, {2} GB into {3}" -f $moved, $movedFiles, (GB $movedBytes), (Rel $batch)
        if ($notMoved.Count -gt 0) { $line += "; not moved ($($notMoved.Count)): " + ($notMoved -join "; ") }
        [IO.File]::AppendAllText($manifest, $line + [Environment]::NewLine + [Environment]::NewLine, [Text.UTF8Encoding]::new($false))
        $out.Add($line)
        $out.Add("manifest: $(Rel $manifest)")
    }
    $out.Add("")
}
$out.Add(("took {0:N0} s" -f ((Get-Date) - $started).TotalSeconds))

$folder = Join-Path $root "local\logs\housekeeping"
New-Item -ItemType Directory -Force $folder | Out-Null
$file = Join-Path $folder ((Get-Date -Format 'yyyy-MM-dd_HH-mm-ss') + ".txt")
[IO.File]::WriteAllLines($file, $out, [Text.UTF8Encoding]::new($false))
[IO.File]::WriteAllText((Join-Path $root "local\housekeeping-last.txt"), (Get-Date -Format 'yyyy-MM-dd HH:mm:ss') + "`n", [Text.UTF8Encoding]::new($false))
$out
"report: $(Rel $file)"
