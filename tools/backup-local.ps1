# SPDX-License-Identifier: GPL-3.0-or-later
# Backs up the parts of local\ that cannot be made again (kept recordings, F8 marks, saves, analyses,
# plans, the play copy, the loose files) to the folder named in local\backup.json (not versioned):
#   { "destination": "<a folder on another disk>" }
#
#   .\tools\backup-local.ps1          exit code 0 (OK) or 1 (FALHOU)
#
# It ONLY COPIES. Each file keeps its path under the project's root. Only files that are new or that
# changed (size or time) are copied. Nothing is ever moved or deleted, in the project or in the
# backup: a file that leaves the project stays in the backup. NEVER add /MIR, /PURGE, /MOV, /MOVE or
# anything else that deletes or moves (the owner's rule, 10/12/2026). The list of what is copied
# changes only at the owner's word.
#
# When the destination's disk or folder cannot be reached the run ends with an error and writes
# nowhere else.
#
# Log of each run: local\logs\backup\<date_time>.log, a table with the files and MB copied per
# folder; the last line is OK or FALHOU. No file is opened or shown by this script (the loose files
# of local\ include keys): only counts, and the path of a file that could not be copied.

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$local = Join-Path $root "local"
$started = Get-Date
$logDir = Join-Path $local "logs\backup"
New-Item -ItemType Directory -Force $logDir | Out-Null
$logFile = Join-Path $logDir ($started.ToString("yyyy-MM-dd_HH-mm-ss") + ".log")
$utf8 = New-Object System.Text.UTF8Encoding $false

# Each line goes to the log at once, so that a run cut short still leaves what it did.
function Say([string]$text) {
    [System.IO.File]::AppendAllText($script:logFile, $text + "`r`n", $script:utf8)
    Write-Host $text
}
function Finish([bool]$ok) {
    $took = (Get-Date) - $script:started
    Say ("ended: {0}, took {1:00}:{2:00}:{3:00}" -f (Get-Date).ToString("yyyy-MM-dd HH:mm:ss"), [int][Math]::Floor($took.TotalHours), $took.Minutes, $took.Seconds)
    if ($ok) { Say "OK"; exit 0 }
    Say "FALHOU"
    exit 1
}

Say "Second Son Native: backup of local\ (tools\backup-local.ps1)"
Say ("started: " + $started.ToString("yyyy-MM-dd HH:mm:ss"))

# One run at a time: two would write the same files.
$alone = New-Object System.Threading.Mutex($false, "SecondSonNativeLocalBackup")
$mine = $false
try { $mine = $alone.WaitOne(0) } catch [System.Threading.AbandonedMutexException] { $mine = $true }
if (-not $mine) {
    Say "ERROR: another backup run is still going; this one copied nothing"
    Finish $false
}

# Where to: only from local\backup.json.
$settingsFile = Join-Path $local "backup.json"
$destination = ""
if (Test-Path -LiteralPath $settingsFile) {
    try { $destination = [string](Get-Content -LiteralPath $settingsFile -Raw | ConvertFrom-Json).destination } catch { $destination = "" }
}
if ([string]::IsNullOrWhiteSpace($destination) -or -not [System.IO.Path]::IsPathRooted($destination)) {
    Say 'ERROR: local\backup.json must name the destination: { "destination": "<a folder on another disk>" }; nothing was copied'
    Finish $false
}
$destination = [System.IO.Path]::GetFullPath($destination).TrimEnd('\')
Say ("destination: " + $destination)
if (($destination + '\').StartsWith($root + '\', [StringComparison]::OrdinalIgnoreCase)) {
    Say "ERROR: the destination is inside the project; nothing was copied"
    Finish $false
}
$disk = [System.IO.Path]::GetPathRoot($destination)
if ([string]::IsNullOrEmpty($disk) -or -not (Test-Path -LiteralPath $disk)) {
    Say ("ERROR: the disk " + $disk + " cannot be reached; nothing was copied and nothing was written anywhere else")
    Finish $false
}
if (-not (Test-Path -LiteralPath $destination)) {
    try { New-Item -ItemType Directory -Path $destination -Force | Out-Null }
    catch {
        Say ("ERROR: the destination cannot be reached or made (" + $_.Exception.Message + "); nothing was copied and nothing was written anywhere else")
        Finish $false
    }
}

# Robocopy, copying only: one try more for a busy file, links to other folders not followed, no
# list of files (only the summary, read below by position so that Windows' language does not matter).
$common = @("/R:1", "/W:1", "/XJ", "/NP", "/NFL", "/NDL", "/NJH", "/BYTES", "/COPY:DAT", "/DCOPY:DAT")
function New-Count { [pscustomobject]@{ Seen = [long]0; Copied = [long]0; Bytes = [long]0; Failed = [long]0; Notes = @() } }
function Add-Count($sum, $part) {
    $sum.Seen += $part.Seen; $sum.Copied += $part.Copied; $sum.Bytes += $part.Bytes; $sum.Failed += $part.Failed
    $sum.Notes = @($sum.Notes) + @($part.Notes)
}
# Copies from one folder to another; $more = file names first (none: every file), then options.
# A source that is not there counts as nothing to copy: what left the project stays in the backup.
function Copy-Part([string]$source, [string]$target, [string[]]$more = @()) {
    $count = New-Count
    if (-not (Test-Path -LiteralPath $source)) { return $count }
    $output = @(& robocopy.exe $source $target @more @script:common | ForEach-Object { "$_" })
    $code = $LASTEXITCODE
    # The summary's rows of six whole numbers, in robocopy's fixed order: folders, files, bytes;
    # the columns: total, copied, skipped, mismatch, failed, extras.
    $rows = @()
    foreach ($line in $output) {
        if ($line -match '^\s*[^:]+:\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s+(\d+)\s*$') {
            $rows += , @([long]$Matches[1], [long]$Matches[2], [long]$Matches[3], [long]$Matches[4], [long]$Matches[5], [long]$Matches[6])
        }
    }
    if ($rows.Count -ge 3) {
        $count.Seen = $rows[1][0]; $count.Copied = $rows[1][1]; $count.Bytes = $rows[2][1]
        $count.Failed = $rows[0][4] + $rows[1][4]
    }
    if ($rows.Count -lt 3 -or ($code -band 24) -ne 0) {
        if ($count.Failed -eq 0) { $count.Failed = 1 }
        $errors = @($output | Where-Object { $_ -match '\(0x[0-9A-Fa-f]{8}\)' } | Select-Object -First 10)
        $count.Notes = @("robocopy ended with $code for $source") + $errors
    }
    $count
}
function Copy-Tree([string]$relative, [string[]]$more = @()) {
    Copy-Part (Join-Path $script:root $relative) (Join-Path $script:destination $relative) (@("/E") + $more)
}

# What is copied, one row of the log each.
$work = @(
    @{ Name = 'local\captures\replay-kept';  Do = { Copy-Tree 'local\captures\replay-kept' } },
    @{ Name = 'local\captures\replay';       Do = { Copy-Tree 'local\captures\replay' } },
    @{ Name = 'local\captures\owner-videos'; Do = { Copy-Tree 'local\captures\owner-videos' } },
    # Added at the owner's word, task 4 (10/12/2026): the new PERMANENT and OWNER rows of docs\local-folders.md.
    @{ Name = 'local\captures\reference';      Do = { Copy-Tree 'local\captures\reference' } },
    @{ Name = 'local\captures\spirv-override'; Do = { Copy-Tree 'local\captures\spirv-override' } },
    @{ Name = 'local\captures\ps4-compare';    Do = { Copy-Tree 'local\captures\ps4-compare' } },
    @{ Name = 'local\logs\sessions';           Do = { Copy-Tree 'local\logs\sessions' } },
    # The F8 marks: the files named moment-* at the top of captures, and the folders named so.
    @{ Name = 'local\captures\moment-*'; Do = {
        $captures = Join-Path $local 'captures'
        $sum = Copy-Part $captures (Join-Path $destination 'local\captures') @('moment-*')
        if (Test-Path -LiteralPath $captures) {
            foreach ($folder in @(Get-ChildItem -LiteralPath $captures -Directory -Filter 'moment-*' -Force |
                                  Where-Object { -not ($_.Attributes -band [System.IO.FileAttributes]::ReparsePoint) })) {
                Add-Count $sum (Copy-Tree ('local\captures\' + $folder.Name))
            }
        }
        $sum
    } },
    # The marks' files that the launcher moved into the sessions: named moment-*, in any subfolder.
    @{ Name = 'local\logs\**\moment-*'; Do = { Copy-Part (Join-Path $local 'logs') (Join-Path $destination 'local\logs') @('moment-*', '/S') } },
    # The saves and the player's files, without the driver's pipeline cache (made again by a start).
    @{ Name = 'local\user'; Do = {
        $gpu = Join-Path $local 'user\gpu'
        Copy-Tree 'local\user' @('/XF', (Join-Path $gpu 'driver_cache.bin'), (Join-Path $gpu 'driver_cache.meta'), '*.part')
    } },
    @{ Name = 'local\save-backups'; Do = { Copy-Tree 'local\save-backups' } },
    @{ Name = 'local\test-saves';   Do = { Copy-Tree 'local\test-saves' } },
    @{ Name = 'local\analysis';     Do = { Copy-Tree 'local\analysis' } },
    @{ Name = 'local\names';        Do = { Copy-Tree 'local\names' } },
    @{ Name = 'local\game-bin';     Do = { Copy-Tree 'local\game-bin' } },
    @{ Name = 'local\play';         Do = { Copy-Tree 'local\play' } },
    @{ Name = 'local\pgo';          Do = { Copy-Tree 'local\pgo' } },
    @{ Name = 'local\guard';        Do = { Copy-Tree 'local\guard' } },
    @{ Name = 'local\progress';     Do = { Copy-Tree 'local\progress' } },  # the speed numbers and the owner's page (10/12/2026)
    @{ Name = 'local\refs';         Do = { Copy-Tree 'local\refs' } },
    @{ Name = 'local\tools';        Do = { Copy-Tree 'local\tools' } },
    @{ Name = 'local\dlss';         Do = { Copy-Tree 'local\dlss' } },
    @{ Name = 'local\button-icons'; Do = { Copy-Tree 'local\button-icons' } },
    @{ Name = 'local\legacy-tools'; Do = { Copy-Tree 'local\legacy-tools' } },
    @{ Name = 'local\docs-antigos'; Do = { Copy-Tree 'local\docs-antigos' } },
    @{ Name = 'local\m1-reports';   Do = { Copy-Tree 'local\m1-reports' } },
    # Plans, tasks, answers and maps, without the work folder.
    @{ Name = 'local\handoff (no work)'; Do = { Copy-Tree 'local\handoff' @('/XD', (Join-Path $local 'handoff\work')) } },
    # The work folder whole, at the owner's word after task 4's clean-up (10/12/2026): drafts and the evidence that
    # answers, maps, task sheets and skills cite.
    @{ Name = 'local\handoff\work'; Do = { Copy-Tree 'local\handoff\work' } },
    @{ Name = 'local\ (loose files)'; Do = { Copy-Part $local (Join-Path $destination 'local') } },
    @{ Name = 'AGENTS.local.md, CLAUDE.local.md'; Do = { Copy-Part $root $destination @('AGENTS.local.md', 'CLAUDE.local.md') } }
)

Say ""
# "examined" is every file robocopy looked at there, the left-out ones (the driver's cache) included.
Say ("{0,-34} {1,10} {2,8} {3,12} {4,7}" -f "folder", "examined", "copied", "MB copied", "failed")
$all = New-Count
foreach ($row in $work) {
    $count = New-Count
    try { $count = & $row.Do }
    catch { $count.Failed = 1; $count.Notes = @("" + $_.Exception.Message) }
    Say ("{0,-34} {1,10} {2,8} {3,12:N1} {4,7}" -f $row.Name, $count.Seen, $count.Copied, ($count.Bytes / 1MB), $count.Failed)
    foreach ($note in @($count.Notes)) { Say ("    " + $note) }
    Add-Count $all $count
}
Say ("{0,-34} {1,10} {2,8} {3,12:N1} {4,7}" -f "total", $all.Seen, $all.Copied, ($all.Bytes / 1MB), $all.Failed)
Say ""
Finish ($all.Failed -eq 0)
