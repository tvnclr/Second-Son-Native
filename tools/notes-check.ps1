# SPDX-License-Identifier: GPL-3.0-or-later
# The notes checker (AGENTS.md rule 8): what a session used to have to remember, checked by a program.
# build.ps1 runs it before its last line. One line per finding; it never fails the build (exit 0).
#   (a) NOTES: a recent commit changed code with no CHANGELOG entry in it
#   (b) NOTES: "Open now" of docs\DEVELOPMENT.md promises a day (a weekday) or a date already past
#   (c) NOTES: a known stale fact: the repository called private, or a version named as the current
#       release that is not the newest v* tag
#   (d) NOTES: a notes file outside the map (repository root, the memory folder)
#   (e) NOTES: a "Second Son*" file on the Desktop besides the two shortcuts
#   (f) WAIT: a script of tools\ that can wait over 120 s without tools\wait.ps1 (moved from build.ps1)
#   .\tools\notes-check.ps1 [-Root <folder>] [-UserHome <folder>] [-Commits 20]   (-Root/-UserHome: tests)
param([string]$Root = "", [string]$UserHome = "", [int]$Commits = 20)

$ErrorActionPreference = "Stop"
if (-not $Root) { $Root = Split-Path -Parent $PSScriptRoot }
if (-not $UserHome) { $UserHome = $env:USERPROFILE }
$today = (Get-Date).Date

function Lines-Of([string]$path) { if (Test-Path -LiteralPath $path) { [IO.File]::ReadAllLines($path) } else { @() } }

# (a) code changed without a CHANGELOG entry, in the last -Commits commits. A commit counts as covered
# when a CHANGELOG change follows it before the next code commit (the CHANGELOG is often its own commit).
try {
    $log = @(git -C $Root log -n $Commits --reverse --format=">%h %s" --name-only 2>$null)
    $list = [Collections.Generic.List[object]]::new()
    $cur = $null
    foreach ($l in $log) {
        if ($l.StartsWith(">")) { $cur = [pscustomobject]@{ Name = $l.Substring(1).Trim(); Code = $false; Changelog = $false }; $list.Add($cur) }
        elseif ($l -eq 'CHANGELOG.md') { $cur.Changelog = $true }
        elseif ($l -match '^(src|launcher|tools|dlss-bridge|dlssg-bridge|fsr-bridge|assets)/|^build\.ps1$|^CMakeLists\.txt$') { $cur.Code = $true }
    }
    $waiting = [Collections.Generic.List[string]]::new()
    foreach ($c in $list) {
        if ($c.Changelog) { $waiting.Clear(); continue }
        if ($c.Code) {
            foreach ($w in $waiting) { "NOTES: commit $w changes code with no CHANGELOG entry" }
            $waiting.Clear(); $waiting.Add($c.Name)
        }
    }
    foreach ($w in $waiting) { "NOTES: commit $w changes code with no CHANGELOG entry (none yet)" }
} catch { "WARNING: notes-check (a) failed: $($_.Exception.Message)" }

# (b) "Open now": a weekday, or a date that has passed after "by/until/before/on/até/antes de"
try {
    $inside = $false
    # Portuguese weekdays only with "-feira" or after a word of time ("Segunda fila" is not a day).
    $days = 'Monday|Tuesday|Wednesday|Thursday|Friday|Saturday|Sunday|tomorrow|tonight|s[aá]bado|domingo|amanh[aã]|' +
            '(segunda|ter[cç]a|quarta|quinta|sexta)-feira|(na|at[eé]|para|antes de|depois de)\s+(segunda|ter[cç]a|quarta|quinta|sexta)'
    foreach ($l in Lines-Of (Join-Path $Root "docs\DEVELOPMENT.md")) {
        if ($l -match '^## Open now') { $inside = $true; continue }
        if ($inside -and $l -match '^## ') { break }
        if (-not $inside -or $l -notmatch '^\|' -or $l -match '^\|\s*(Item|---)') { continue }
        $item = ($l.Trim().Trim('|').Split('|')[0]).Trim()
        if ($l -match "(?i)\b($days)\b") { "NOTES: Open now promises a day ('$($Matches[1])'): $item" }
        foreach ($m in [regex]::Matches($l, '(?i)\b(by|until|before|on|até|antes de|para)\s+(\d{1,2})/(\d{1,2})(/(\d{4}))?')) {
            $year = if ($m.Groups[5].Success) { [int]$m.Groups[5].Value } else { $today.Year }
            try { $when = [datetime]::new($year, [int]$m.Groups[3].Value, [int]$m.Groups[2].Value) } catch { continue }
            if ($when -lt $today) { "NOTES: Open now has a date already past ('$($m.Value)'): $item" }
        }
    }
} catch { "WARNING: notes-check (b) failed: $($_.Exception.Message)" }

# (c) known stale facts, in the notes that say what is true now (history files are left out)
try {
    $current = @(git -C $Root tag --list "v*" --sort=-v:refname 2>$null) | Select-Object -First 1
    $places = @(Get-ChildItem -LiteralPath $Root -Filter *.md -File) + @(Get-ChildItem -LiteralPath (Join-Path $Root "docs") -Filter *.md -File)
    $skills = Join-Path $UserHome ".claude\skills"
    if (Test-Path -LiteralPath $skills) { $places += @(Get-ChildItem -LiteralPath $skills -Directory -Filter "secondson-*" | ForEach-Object { Get-ChildItem -LiteralPath $_.FullName -Recurse -Filter *.md -File }) }
    $memory = Join-Path $UserHome (".claude\projects\" + ((Split-Path -Parent $Root) -replace '[:\\ ]', '-') + "\memory")
    if (Test-Path -LiteralPath $memory) { $places += @(Get-ChildItem -LiteralPath $memory -Filter *.md -File) }
    foreach ($f in $places) {
        if ($f.Name -match '^(CHANGELOG\.md|rules-timeline\.md|mistakes-log\.md|history\.md|dlss-history\.md)$') { continue }
        $n = 0
        foreach ($l in [IO.File]::ReadAllLines($f.FullName)) {
            $n++
            if ($l -match '(?i)(reposit\w*|repo)\b[^.|]{0,60}\b(private|privado)\b|\b(private|privado)\b[^.|]{0,40}\b(reposit\w*|repo)\b' -and
                $l -notmatch '(?i)\b(was|were|until|no longer|era|até)\b[^.|]{0,30}\b(private|privad)|now public|public now|agora (é )?p[uú]blico|Second-Son-PC') {
                "NOTES: $($f.FullName.Replace($UserHome, '~').Replace($Root + '\', '')):$n calls the repository private"
            }
            if ($current -and $l -match '(?i)(only release|current (version|release)|latest release|is the latest|única release|versão atual)[^.|]{0,40}\bv?(\d+\.\d+\.\d+[a-z]?)\b') {
                if ("v$($Matches[3])" -ne $current) { "NOTES: $($f.FullName.Replace($UserHome, '~').Replace($Root + '\', '')):$n names $($Matches[3]) as the current release ($current is)" }
            }
        }
    }
} catch { "WARNING: notes-check (c) failed: $($_.Exception.Message)" }

# (d) notes files outside the map
try {
    $rootNotes = @('README.md', 'README.pt-BR.md', 'CHANGELOG.md', 'AGENTS.md', 'AGENTS.local.md', 'CLAUDE.md', 'CLAUDE.local.md')
    foreach ($f in Get-ChildItem -LiteralPath $Root -File | Where-Object { $_.Extension -in '.md', '.html' }) {
        if ($rootNotes -notcontains $f.Name) { "NOTES: $($f.Name) is a notes file outside the map (AGENTS.md 'Where things live')" }
    }
    if ($memory -and (Test-Path -LiteralPath $memory)) {
        foreach ($f in Get-ChildItem -LiteralPath $memory -File | Where-Object Name -ne 'MEMORY.md') { "NOTES: memory\$($f.Name) is outside the map (the memory holds only MEMORY.md)" }
    }
} catch { "WARNING: notes-check (d) failed: $($_.Exception.Message)" }

# (e) the Desktop: only the game's shortcut and the owner's page
try {
    $desk = Join-Path $UserHome "Desktop"
    if (Test-Path -LiteralPath $desk) {
        foreach ($f in Get-ChildItem -LiteralPath $desk -Filter "Second Son*") {
            if ($f.Name -notin 'Second Son.lnk', 'Second Son - painel.lnk') { "NOTES: Desktop\$($f.Name): only the two shortcuts belong there (the owner's page is local\progress\painel.html)" }
        }
    }
} catch { "WARNING: notes-check (e) failed: $($_.Exception.Message)" }

# (f) long waits (the owner, 10/12/2026): a script of tools\ that can wait over 120 s without tools\wait.ps1
# (a ceiling, a line every 15 s, TIMEOUT and an error) gets one line. Read from the script's text.
try {
    foreach ($script in Get-ChildItem -LiteralPath (Join-Path $Root "tools") -Recurse -Filter *.ps1) {
        if ($script.Name -eq "wait.ps1") { continue }
        $text = [IO.File]::ReadAllText($script.FullName)
        if ($text -match 'wait\.ps1') { continue }
        $found = $null
        $n = 0
        foreach ($line in $text -split "`n") {
            $n++
            $long = $false
            if ($line -match 'WaitForExit\(\s*\)') { $long = $true }
            elseif ($line -match 'WaitForExit\((\d+)\)' -and [long]$Matches[1] -gt 120000) { $long = $true }
            elseif ($line -match 'Start-Sleep\s+(-Seconds\s+|-s\s+)?(\d+)\b(?!\s*\*)' -and $line -notmatch 'Milliseconds' -and [long]$Matches[2] -gt 120) { $long = $true }
            elseif ($line -match 'Start-Sleep\s+-Milliseconds\s+(\d+)' -and [long]$Matches[1] -gt 120000) { $long = $true }
            elseif ($line -match 'AddMinutes\(([\d.]+)\)' -and [double]$Matches[1] * 60 -gt 120) { $long = $true }
            elseif ($line -match 'AddSeconds\(([\d.]+)\)' -and [double]$Matches[1] -gt 120) { $long = $true }
            elseif ($line -match '-Timeout(Sec)?\s+(\d+)' -and [long]$Matches[2] -gt 120) { $long = $true }
            elseif ($line -match '-lt\s+(\d+).*Start-Sleep\s+-Milliseconds\s+(\d+)' -and [long]$Matches[1] * [long]$Matches[2] -gt 120000) { $long = $true }
            if ($long) { $found = $n; break }
        }
        if ($found) { "WAIT: $($script.FullName.Substring($Root.Length + 1)) can wait over 120 s (line $found) without tools\wait.ps1" }
    }
} catch { "WARNING: the long-wait check failed: $($_.Exception.Message)" }

# (g) recordings a proof leans on (the judge, 11/12/2026: the D.U.P. mark's recording aged out of
# local\captures\replay-moments, which keeps only the eight newest): a mark's recording the CHANGELOG
# names that is in replay-moments but not in replay-kept gets one line, while it can still be copied.
# Only whole folder names are matched: "the 08/12 14:15 marks" in a sentence is not seen.
try {
    $moments = Join-Path $Root "local\captures\replay-moments"
    $kept = Join-Path $Root "local\captures\replay-kept"
    $log = Join-Path $Root "CHANGELOG.md"
    if ((Test-Path -LiteralPath $moments) -and (Test-Path -LiteralPath $log)) {
        $text = [IO.File]::ReadAllText($log)
        foreach ($d in Get-ChildItem -LiteralPath $moments -Directory) {
            if ($text.Contains($d.Name) -and -not (Test-Path -LiteralPath (Join-Path $kept $d.Name))) {
                "KEEP: local\captures\replay-moments\$($d.Name) is named in the CHANGELOG but not in replay-kept (it ages out after the eight newest marks): copy it there"
            }
        }
    }
} catch { "WARNING: the recordings check failed: $($_.Exception.Message)" }

# (h) the housekeeping report (the judge, 11/12/2026: it stopped for a day and nothing said so):
# local\housekeeping-last.txt is written at its end; over a day old gets one line.
try {
    $last = Join-Path $Root "local\housekeeping-last.txt"
    if (Test-Path -LiteralPath $last) {
        $age = (Get-Date) - (Get-Item -LiteralPath $last).LastWriteTime
        if ($age.TotalHours -gt 24) { "HOUSEKEEPING: tools\housekeeping.ps1 last ran to its end $([int]$age.TotalHours) hours ago: run it (report only)" }
    } else { "HOUSEKEEPING: local\housekeeping-last.txt not found: run tools\housekeeping.ps1 (report only)" }
} catch { "WARNING: the housekeeping check failed: $($_.Exception.Message)" }
exit 0
