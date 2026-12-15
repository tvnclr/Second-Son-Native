# SPDX-License-Identifier: GPL-3.0-or-later
#Requires -Version 7
# Report on what is kept on disk in local\ and out\ (disk clean-up, task 3, 10/12/2026), by the
# registry docs\local-folders.md: per row its class, files, GB and newest file; what SCRATCH would
# send to the quarantine (14 days without a change); items no row names (UNREGISTERED); the owner's
# F8 marks; the quarantine's batches; the git worktrees; and tools\cache-retire.ps1's report.
#
#   .\tools\housekeeping.ps1                       # report only
#   .\tools\housekeeping.ps1 -Apply                # task 4: moves what the report shows as leaving
#   .\tools\housekeeping.ps1 -Quick                # task 5: only the UNREGISTERED items' paths, one per
#                                                   line; measures nothing, writes nothing
#   .\tools\housekeeping.ps1 -EmptyBatch <date>    # task 5: shows one quarantine batch's files and GB
#   .\tools\housekeeping.ps1 -EmptyBatch <date> -Files <n>
#                                                   # deletes it, on the owner's order naming it, when <n>
#                                                   is the file count just shown; the only mode that deletes
#
# -EmptyBatch's locks (one failed: nothing is deleted): the name is exactly a date yyyy-mm-dd; the
# folder is directly inside local\quarantine (checked by its full path) and is not a link or junction;
# the batch is at least 7 days old (by its name); and -Files repeats the exact count of its files
# (without -Files it only shows the count: a mistaken command deletes nothing; the judge, 10/12/2026).
# The record local\quarantine\emptied-<date>.txt (the date, the batch's manifest.txt) is written
# before the delete, and says at the end whether the delete ended or stopped and what is left.
#
# The report also has a "Backup" line: the newest log of local\logs\backup (its date and last line)
# and whether the scheduled task "SSN Local Backup" exists, with a warning when the log is 48 hours old
# or older, does not end in OK, or the task is missing.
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
# local\handoff\work (the owner's rule, task 4 item 3.3): one of its first-level items leaves only when
# nothing in it changed in 14 days AND no file names it. The search for names reads every text file
# (a NUL in the first 4 KiB = binary, not read) of: the project outside local\, out\, build\,
# third_party\ and the .git, bin, obj and node_modules folders; local\handoff outside work\; the places
# outside the project listed in local\housekeeping.json (not versioned: { "cite_places": [ { "path":
# "<folder>", "filter": "<name pattern, default *>", "recurse": true } ] }); and the items of work\ that
# stay, again and again until the list stops changing (a .log file inside work\ does not count as one
# that names). A name of letters only (review, skills) counts only as a path, work\<name>. If any place is missing or a file cannot be read, nothing of
# local\handoff\work leaves in that run and the report says so.
#
# Either way it writes its report to local\logs\housekeeping\<date_time>.txt and the date to
# local\housekeeping-last.txt.
param([switch]$Apply, [switch]$Quick, [string]$EmptyBatch, [long]$Files = -1, [switch]$OwnerSaidNow)
# -OwnerSaidNow (with -EmptyBatch): the owner said in chat to empty this batch before its 7 days (the
# first time: 15/12/2026, "Apaga aquelas pastas da quarentena, preciso de espaço", then "Apagar agora");
# only the age lock is skipped, every other lock stays. Never used without his word for that batch.
# (PowerShell's names ignore case: no other variable of this script outside a function may be called
# $files, or it takes this [long] and the report stops: it did from 10/12 to 11/12/2026.)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (([int]$Apply.IsPresent + [int]$Quick.IsPresent + [int]$PSBoundParameters.ContainsKey('EmptyBatch')) -gt 1) {
    "ERROR: -Apply, -Quick and -EmptyBatch go alone"; exit 1
}

# ---- -EmptyBatch <date>: delete one quarantine batch (task 5; the only mode that deletes) ----
if ($PSBoundParameters.ContainsKey('EmptyBatch')) {
    $quarantine = [IO.Path]::GetFullPath((Join-Path $root "local\quarantine"))
    $made = [datetime]::MinValue
    $refuse = $null
    if ($EmptyBatch -notmatch '^\d{4}-\d{2}-\d{2}$' -or -not [datetime]::TryParseExact($EmptyBatch, 'yyyy-MM-dd', [Globalization.CultureInfo]::InvariantCulture, 'None', [ref]$made)) {
        $refuse = "the name must be exactly a date yyyy-mm-dd"
    } else {
        $batch = [IO.Path]::GetFullPath((Join-Path $quarantine $EmptyBatch))
        $info = [IO.DirectoryInfo]::new($batch)
        if ([IO.Path]::GetDirectoryName($batch) -ne $quarantine -or $info.Name -ne $EmptyBatch) { $refuse = "the folder is not directly inside local\quarantine" }
        elseif (-not $info.Exists) { $refuse = "local\quarantine\$EmptyBatch does not exist" }
        elseif (($info.Attributes -band [IO.FileAttributes]::ReparsePoint) -or ([IO.DirectoryInfo]::new($quarantine).Attributes -band [IO.FileAttributes]::ReparsePoint)) { $refuse = "the folder is a link or junction" }
        elseif (((Get-Date).Date - $made).TotalDays -lt 7 -and -not $OwnerSaidNow) { $refuse = "the batch is less than 7 days old" }
    }
    if ($refuse) { "NOT EMPTIED: $refuse; nothing was deleted"; exit 1 }
    $walkAll = [IO.EnumerationOptions]::new()
    $walkAll.RecurseSubdirectories = $true
    $walkAll.AttributesToSkip = [IO.FileAttributes]::ReparsePoint
    $fileCount = 0L; $bytes = 0L
    foreach ($f in $info.EnumerateFiles('*', $walkAll)) { $fileCount++; $bytes += $f.Length }
    "local\quarantine\${EmptyBatch}: {0:N0} files, {1:N2} GB" -f $fileCount, ($bytes / 1GB)
    if ($Files -ne $fileCount) {
        if ($Files -lt 0) { "NOT EMPTIED: nothing was deleted; to delete it, on the owner's order naming it: .\tools\housekeeping.ps1 -EmptyBatch $EmptyBatch -Files $fileCount" }
        else { "NOT EMPTIED: -Files $Files is not the batch's $fileCount files; nothing was deleted" }
        exit 1
    }
    $manifest = Join-Path $batch "manifest.txt"
    $kept = if (Test-Path -LiteralPath $manifest -PathType Leaf) { [IO.File]::ReadAllText($manifest) } else { "(the batch had no manifest.txt)`n" }
    $record = Join-Path $quarantine "emptied-$EmptyBatch.txt"
    $utf8 = [Text.UTF8Encoding]::new($false)
    # The record first: a delete that stops halfway still leaves what it was deleting.
    $head = "Batch local\quarantine\${EmptyBatch}: emptying started by tools\housekeeping.ps1 -EmptyBatch at $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'): {0:N0} files, {1:N2} GB. Its manifest.txt follows.`n`n" -f $fileCount, ($bytes / 1GB)
    [IO.File]::AppendAllText($record, $head + $kept + "`n", $utf8)
    try {
        [IO.Directory]::Delete($batch, $true)
        [IO.File]::AppendAllText($record, "emptied at $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss')`n", $utf8)
        "emptied; record: local\quarantine\emptied-$EmptyBatch.txt"
        exit 0
    } catch {
        $left = if ([IO.Directory]::Exists($batch)) { @($info.EnumerateFiles('*', $walkAll)).Count } else { 0 }
        [IO.File]::AppendAllText($record, "STOPPED at $(Get-Date -Format 'yyyy-MM-dd HH:mm:ss'): $($_.Exception.Message); $left files left`n", $utf8)
        "EMPTYING STOPPED: $($_.Exception.Message); $left files left; record: local\quarantine\emptied-$EmptyBatch.txt"
        exit 1
    }
}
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

# ---- -Quick: only the UNREGISTERED items' paths (task 5; for build.ps1): no measuring, no writing ----
if ($Quick) {
    foreach ($parent in @("local", "local\captures", "local\cache", "local\handoff")) {
        $dir = Join-Path $root $parent
        if (-not (Test-Path -LiteralPath $dir)) { continue }
        foreach ($entry in [IO.DirectoryInfo]::new($dir).EnumerateFileSystemInfos()) {
            $rel = $entry.FullName.Substring($root.Length + 1)
            if ($null -eq (Find-Row $rel ($entry -is [IO.DirectoryInfo]))) { $rel }
        }
    }
    if ((Test-Path -LiteralPath (Join-Path $root "out")) -and $null -eq (Find-Row "out" $true)) { "out" }
    exit 0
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
# An item that is a worktree, or holds one anywhere inside it (the judge, 10/12/2026), never leaves.
$isWorktree = { param($full)
    $f = $full.TrimEnd('\')
    foreach ($w in $worktrees) {
        if ($w -eq $root) { continue }
        if ($w -eq $f -or $w.StartsWith($f + '\', [StringComparison]::OrdinalIgnoreCase)) { return $true }
    }
    $false
}

# ---- local\handoff\work: which items other files name (the owner's rule of 10/12/2026, task 4 item 3.3) ----
$work = [pscustomobject]@{ Ok = $true; Problems = [Collections.Generic.List[string]]::new()
                           Keep = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
                           Texts = 0L; Items = 0 }
$workDir = Join-Path $root "local\handoff\work"
function Read-Text([string]$path) {
    # The text of a file, or $null when it is binary (a NUL in its first 4 KiB; UTF-16 with its mark is text).
    $fs = [IO.File]::Open($path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete)
    try {
        $head = [byte[]]::new(4096)
        $n = $fs.Read($head, 0, $head.Length)
        $utf16 = $n -ge 2 -and (($head[0] -eq 0xFF -and $head[1] -eq 0xFE) -or ($head[0] -eq 0xFE -and $head[1] -eq 0xFF))
        if (-not $utf16 -and [Array]::IndexOf($head, [byte]0, 0, $n) -ge 0) { return $null }
        $fs.Position = 0
        $reader = [IO.StreamReader]::new($fs, [Text.UTF8Encoding]::new($false), $true)
        return $reader.ReadToEnd()
    } finally { $fs.Dispose() }
}
if (Test-Path -LiteralPath $workDir -PathType Container) {
    $names = [Collections.Generic.Dictionary[string, string]]::new([StringComparer]::OrdinalIgnoreCase)
    $workEntries = @([IO.DirectoryInfo]::new($workDir).GetFileSystemInfos())
    foreach ($e in $workEntries) { $names[$e.Name] = $e.Name }
    $work.Items = $workEntries.Count
    # Longest first, so that a name inside a longer one does not take its place.
    $plain = @($names.Keys | Where-Object { $_ -notmatch '^[A-Za-z]+$' } | Sort-Object Length -Descending | ForEach-Object { [regex]::Escape($_) })
    $words = @($names.Keys | Where-Object { $_ -match '^[A-Za-z]+$' } | Sort-Object Length -Descending | ForEach-Object { [regex]::Escape($_) })
    $parts = @()
    if ($plain.Count) { $parts += '(?<![\w.-])(?<n>' + ($plain -join '|') + ')(?![\w-])' }
    if ($words.Count) { $parts += 'work[\\/]+(?<p>' + ($words -join '|') + ')(?![\w-])' }
    $citeRegex = [regex]::new(($parts -join '|'), [Text.RegularExpressions.RegexOptions]'IgnoreCase, CultureInvariant')
    $walk = [IO.EnumerationOptions]::new()
    $walk.RecurseSubdirectories = $true
    $walk.IgnoreInaccessible = $false
    $walk.AttributesToSkip = [IO.FileAttributes]::ReparsePoint
    $walkTop = [IO.EnumerationOptions]::new()
    $walkTop.IgnoreInaccessible = $false
    $walkTop.AttributesToSkip = [IO.FileAttributes]::ReparsePoint
    # The names one set of files cites, into $into; a file that cannot be read makes the search incomplete.
    function Add-Cites($files, $into, [string]$self = "") {
        foreach ($f in $files) {
            $text = $null
            try { $text = Read-Text $f.FullName } catch { $script:work.Ok = $false; $script:work.Problems.Add("cannot read $($f.FullName): $($_.Exception.Message)"); continue }
            if ($null -eq $text) { continue }
            $script:work.Texts++
            foreach ($m in $script:citeRegex.Matches($text)) {
                $hit = if ($m.Groups['p'].Success) { $m.Groups['p'].Value } else { $m.Groups['n'].Value }
                $name = $script:names[$hit]
                if ($name -ne $self) { [void]$into.Add($name) }
            }
        }
    }
    function Get-Files([string]$dir, [string]$filter = '*', [bool]$recurse = $true) {
        if (-not (Test-Path -LiteralPath $dir -PathType Container)) { $script:work.Ok = $false; $script:work.Problems.Add("place not found: $dir"); return @() }
        try { @([IO.DirectoryInfo]::new($dir).EnumerateFiles($filter, $(if ($recurse) { $script:walk } else { $script:walkTop }))) }
        catch { $script:work.Ok = $false; $script:work.Problems.Add("cannot list ${dir}: $($_.Exception.Message)"); @() }
    }
    $outside = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    # The project outside local\, out\, build\, third_party\ and the .git, bin, obj, node_modules folders.
    $skipTop = @('local', 'out', 'build', 'third_party')
    Add-Cites (Get-Files $root '*' $false) $outside
    foreach ($d in [IO.DirectoryInfo]::new($root).GetDirectories()) {
        if ($skipTop -contains $d.Name -or $d.Name -like '.git*' -or ($d.Attributes -band [IO.FileAttributes]::ReparsePoint)) { continue }
        $found = Get-Files $d.FullName | Where-Object { $_.FullName.Substring($root.Length) -notmatch '\\(\.git[^\\]*|bin|obj|node_modules)\\' }
        Add-Cites $found $outside
    }
    # local\handoff outside work\.
    $handoff = Join-Path $root "local\handoff"
    Add-Cites (Get-Files $handoff '*' $false) $outside
    foreach ($d in [IO.DirectoryInfo]::new($handoff).GetDirectories()) {
        if ($d.FullName -eq $workDir -or ($d.Attributes -band [IO.FileAttributes]::ReparsePoint)) { continue }
        Add-Cites (Get-Files $d.FullName) $outside
    }
    # The places outside the project: local\housekeeping.json.
    $placesFile = Join-Path $root "local\housekeeping.json"
    $places = $null
    try { $places = @((Get-Content -LiteralPath $placesFile -Raw -ErrorAction Stop | ConvertFrom-Json).cite_places) } catch { $places = $null }
    if ($null -eq $places -or $places.Count -eq 0) { $work.Ok = $false; $work.Problems.Add("local\housekeeping.json is missing or names no cite_places") }
    else {
        foreach ($p in $places) {
            $filter = if ($p.filter) { [string]$p.filter } else { '*' }
            $recurse = if ($null -ne $p.recurse) { [bool]$p.recurse } else { $true }
            Add-Cites (Get-Files ([string]$p.path) $filter $recurse) $outside
        }
    }
    # What each item of work\ cites, then the items that stay cite too, until the list stops changing.
    # A .log file inside work\ does not cite (the owner's correction of 10/12/2026: Codex's run logs list
    # the whole folder).
    $citesOf = @{}
    $fileCites = [Collections.Generic.List[object]]::new()
    foreach ($e in $workEntries) {
        $set = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
        $items = if ($e -is [IO.DirectoryInfo]) { Get-Files $e.FullName } else { @($e) }
        foreach ($f in $items) {
            if ($f.Extension -eq '.log') { continue }
            $one = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
            Add-Cites @($f) $one $e.Name
            if ($one.Count -eq 0) { continue }
            $set.UnionWith($one)
            $fileCites.Add([pscustomobject]@{ Item = $e.Name; File = $f.FullName; Names = $one })
        }
        $citesOf[$e.Name] = $set
    }
    foreach ($n in $outside) { [void]$work.Keep.Add($n) }
    foreach ($e in $workEntries) { if ((Measure-Item $e.FullName).Newest -ge $since) { [void]$work.Keep.Add($e.Name) } }
    do {
        $grew = $false
        foreach ($k in @($work.Keep)) { foreach ($c in $citesOf[$k]) { if ($work.Keep.Add($c)) { $grew = $true } } }
    } while ($grew)
    # Items that stay only because an item of work\ names them, and the files that name most of them.
    $insideOnly = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($e in $workEntries) {
        if ($work.Keep.Contains($e.Name) -and -not $outside.Contains($e.Name) -and (Measure-Item $e.FullName).Newest -lt $since) { [void]$insideOnly.Add($e.Name) }
    }
    $work | Add-Member InsideOnly $insideOnly
    $work | Add-Member TopCiters @($fileCites | Where-Object { $work.Keep.Contains($_.Item) } | ForEach-Object {
        $n = 0; foreach ($x in $_.Names) { if ($insideOnly.Contains($x)) { $n++ } }
        [pscustomobject]@{ File = $_.File; Count = $n } } | Where-Object Count -gt 0 | Sort-Object Count -Descending | Select-Object -First 10)
}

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
$workCited = 0; $workCitedBytes = 0L; $workHeld = 0; $workHeldBytes = 0L
foreach ($row in ($rows | Where-Object Class -eq 'SCRATCH')) {
    foreach ($item in $row.Items) {
        if ($row.Leaves -eq 'item') { Test-Unit $item.Full $item.Rel $row; continue }
        foreach ($child in [IO.DirectoryInfo]::new($item.Full).EnumerateFileSystemInfos()) {
            $rel = Rel $child.FullName
            $own = Find-Row $rel ($child -is [IO.DirectoryInfo]) $row
            if ($null -ne $own -and $own.Class -ne 'SCRATCH') { $staying.Add("$rel ($($own.Class), its own row)"); continue }
            if ($null -ne $own -and $own.Path -notmatch '\*') { continue } # a SCRATCH row of its own (out\release) decides for it
            if ($row.Path -eq 'local\handoff\work') {
                $m = Measure-Item $child.FullName
                if ($m.Newest -lt $since) {
                    if (-not $work.Ok) { $workHeld++; $workHeldBytes += $m.Bytes; continue }
                    if ($work.Keep.Contains($child.Name)) { $workCited++; $workCitedBytes += $m.Bytes; continue }
                }
            }
            Test-Unit $child.FullName $rel $row
        }
    }
}

# ---- the report ----
$out = [Collections.Generic.List[string]]::new()
$out.Add("housekeeping: report of $($started.ToString('yyyy-MM-dd HH:mm')) (registry docs\local-folders.md; SCRATCH leaves after $days days: older than $($since.ToString('yyyy-MM-dd HH:mm')))")
$out.Add($(if ($Apply) { "Run with -Apply: what leaves is MOVED to the quarantine (section at the end); nothing is deleted." } else { "This report moves and deletes nothing." }))
$out.Add("")
# The backup (task 5): the newest log of local\logs\backup and the scheduled task.
$backupNote = [Collections.Generic.List[string]]::new()
$backupDir = Join-Path $root "local\logs\backup"
$newestLog = if (Test-Path -LiteralPath $backupDir) { [IO.DirectoryInfo]::new($backupDir).GetFiles('*.log') | Sort-Object LastWriteTime | Select-Object -Last 1 }
$backupText = "no log in local\logs\backup"
if ($null -eq $newestLog) { $backupNote.Add("no backup log") }
else {
    $lastLine = "$(@([IO.File]::ReadAllLines($newestLog.FullName) | Where-Object { $_.Trim() -ne '' }) | Select-Object -Last 1)".Trim()
    $hours = ((Get-Date) - $newestLog.LastWriteTime).TotalHours
    $backupText = "newest log $($newestLog.Name) ($($newestLog.LastWriteTime.ToString('yyyy-MM-dd HH:mm')), {0:N0} hours ago), last line: $lastLine" -f $hours
    if ($hours -ge 48) { $backupNote.Add("the newest log is 48 hours old or older") }
    if ($lastLine -ne 'OK') { $backupNote.Add("the newest log does not end in OK") }
}
$task = Get-ScheduledTask -TaskName 'SSN Local Backup' -ErrorAction SilentlyContinue
$backupText += $(if ($task) { "; scheduled task 'SSN Local Backup': there" } else { "; scheduled task 'SSN Local Backup': MISSING" })
if (-not $task) { $backupNote.Add("the scheduled task 'SSN Local Backup' does not exist") }
$out.Add("== Backup: $backupText")
if ($backupNote.Count) { $out.Add("!!! BACKUP WARNING: " + ($backupNote -join "; ") + " !!!") }
$out.Add("")
$out.Add("== By row")
$out.Add(("{0,-36} {1,-9} {2,6} {3,11} {4,9} {5,-10}" -f "path", "class", "items", "files", "GB", "newest"))
foreach ($row in $rows) {
    if ($parentRows.ContainsKey($row.Path)) { $out.Add(("{0,-36} {1,-9} {2,6} {3,11} {4,9} {5,-10}" -f $row.Path, $row.Class, 1, "", "", "(its items' rows)")); continue }
    $fileCount = 0L; $bytes = 0L; $newest = [datetime]::MinValue
    foreach ($item in $row.Items) {
        $m = Measure-Item $item.Full
        $fileCount += $m.Files; $bytes += $m.Bytes; if ($m.Newest -gt $newest) { $newest = $m.Newest }
    }
    $out.Add(("{0,-36} {1,-9} {2,6:N0} {3,11:N0} {4,9} {5,-10}" -f $row.Path, $row.Class, $row.Items.Count, $fileCount, (GB $bytes), (Day $newest)))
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
$out.Add("== local\handoff\work: an item another file names stays ($($work.Items) items; $($work.Texts) text files read)")
if (-not $work.Ok) {
    $out.Add(("SEARCH INCOMPLETE: nothing of local\handoff\work leaves in this run ({0:N0} items, {1} GB with no change in {2} days held): {3}" -f $workHeld, (GB $workHeldBytes), $days, ($work.Problems -join "; ")))
} else {
    $out.Add(("stayed because a file names them: {0:N0} items, {1} GB (with no change in {2} days)" -f $workCited, (GB $workCitedBytes), $days))
}
if ($work.Ok -and $work.InsideOnly) {
    $out.Add(("of them, named only by items of work\ that stay: {0:N0}; the files that name most of them:" -f $work.InsideOnly.Count))
    foreach ($t in $work.TopCiters) { $out.Add(("  {0,5:N0}  {1}" -f $t.Count, (Rel $t.File))) }
}
$workLeaving = @($leaving | Where-Object Row -eq 'local\handoff\work')
$out.Add(("would leave: {0:N0} items, {1} GB{2}" -f $workLeaving.Count, (GB (($workLeaving | Measure-Object Bytes -Sum).Sum)), $(if ($workLeaving.Count) { ": " + (($workLeaving | Sort-Object Rel | ForEach-Object { Split-Path -Leaf $_.Rel }) -join ", ") } else { "" })))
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
