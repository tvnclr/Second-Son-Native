# SPDX-License-Identifier: GPL-3.0-or-later
# Fetches the testers' reports waiting at the receiver (tools\report-service\worker.js) and empties
# the waiting room: each report is downloaded, checked, unpacked, and only then deleted there.
#
#   .\tools\reports.ps1            # fetch everything waiting
#   .\tools\reports.ps1 -Keep      # fetch, leave them at the receiver
#   .\tools\reports.ps1 -List      # only say what is waiting
#
# Needs local\report-service.json ({"url": "https://...", "admin_key": "..."}): the address and the
# key that opens the receiver. The key is never printed and never goes into the repository.
# The zips go to local\reports-in\, unpacked into local\logs\friends\<received>_<id>\ (the same
# files as one of the owner's sessions: ssn.log, moment-*, session.txt, what-i-saw.txt, report.txt).
# A report is someone else's file: it is opened as data only, nothing in it is run.
param([switch]$Keep, [switch]$List)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$service = Join-Path $root "local\report-service.json"
if (-not (Test-Path $service)) { throw "No local\report-service.json: the receiver is not set up on this machine." }
$config = Get-Content $service -Raw | ConvertFrom-Json
if (-not $config.url -or -not $config.admin_key) { throw "local\report-service.json needs url and admin_key." }
$url = $config.url.TrimEnd('/')
$headers = @{ Authorization = "Bearer $($config.admin_key)" }

# A launcher older than 0.2.0 has no update check (the owner's order of 11/12/2026, 1.1): such a
# report is the one sign that a friend still plays a copy only a download by hand can update.
function Old-Copy([string]$version) {
    # 0.1.0b (the one version with a letter) has the update check: only plain numbers under 0.2.0 are old.
    if ($version -match '(\d+)\.(\d+)\.(\d+)(?![0-9a-z])') {
        $v = [version]"$($Matches[1]).$($Matches[2]).$($Matches[3])"
        if ($v -lt [version]"0.2.0") { return "  OLD COPY: $($Matches[0]) has no update check; send the tester local\handoff\friends-message-0.1.x.md" }
    }
    ""
}
$waiting = @((Invoke-RestMethod -Uri "$url/admin/list" -Headers $headers -TimeoutSec 60).reports)
if ($waiting.Count -eq 0) { "no reports waiting"; return }
$total = ($waiting | Measure-Object size -Sum).Sum
"{0} report(s) waiting, {1:N1} MB of the 800 MB room" -f $waiting.Count, ($total / 1MB)
if ($List) {
    foreach ($report in $waiting | Sort-Object received) {
        "  {0}  {1:N1} MB  {2}  ({3})" -f ([DateTimeOffset]::FromUnixTimeMilliseconds($report.received).LocalDateTime.ToString('yyyy-MM-dd HH:mm')),
            ($report.size / 1MB), $report.name, $report.version
        Old-Copy $report.version
    }
    return
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
$inbox = Join-Path $root "local\reports-in"
$sessions = Join-Path $root "local\logs\friends"
New-Item -ItemType Directory -Force $inbox, $sessions | Out-Null
foreach ($report in $waiting | Sort-Object received) {
    if ($report.id -notmatch '^[0-9a-f]{32}$') { "  skipped: a strange id"; continue }
    $when = [DateTimeOffset]::FromUnixTimeMilliseconds($report.received).LocalDateTime.ToString('yyyy-MM-dd HH.mm')
    $tag = "${when}_$($report.id.Substring(0, 8))"
    $zip = Join-Path $inbox "$tag.zip"
    $stream = [IO.File]::Create($zip)
    try {
        for ($part = 0; $part -lt $report.parts; $part++) {
            $piece = "$zip.part"
            Invoke-WebRequest -Uri "$url/admin/part/$($report.id)/$part" -Headers $headers -OutFile $piece -TimeoutSec 900
            $bytes = [IO.File]::ReadAllBytes($piece)
            $stream.Write($bytes, 0, $bytes.Length)
            Remove-Item $piece
        }
    }
    finally { $stream.Dispose() }
    if ((Get-Item $zip).Length -ne $report.size) { "  ${tag}: size differs from what was sent; kept at the receiver"; continue }
    # Unpacked as data. ExtractToDirectory refuses an entry that would land outside the folder.
    $folder = Join-Path $sessions $tag
    try {
        if (Test-Path $folder) { Remove-Item $folder -Recurse -Force }
        [IO.Compression.ZipFile]::ExtractToDirectory($zip, $folder)
    }
    catch { "  ${tag}: not a readable zip ($($_.Exception.Message)); the file is in local\reports-in"; $folder = $null }
    $marks = if ($folder) { @(Get-ChildItem $folder -Filter 'moment-*.txt' | Where-Object Name -match '^moment-\d+\.txt$').Count } else { 0 }
    $note = if ($folder -and (Test-Path (Join-Path $folder 'what-i-saw.txt'))) { "with a note" } else { "no note" }
    "  {0}  {1:N1} MB  {2} mark(s), {3}  ({4})" -f $tag, ($report.size / 1MB), $marks, $note, $report.version
    Old-Copy $report.version
    if (-not $Keep) {
        [void](Invoke-RestMethod -Method Delete -Uri "$url/admin/report/$($report.id)" -Headers $headers -TimeoutSec 60)
    }
}
if ($Keep) { "left at the receiver (-Keep)" } else { "the waiting room is empty again" }
"reports unpacked in $sessions"
