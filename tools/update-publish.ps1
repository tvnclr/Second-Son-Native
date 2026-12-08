# SPDX-License-Identifier: GPL-3.0-or-later
# Puts a version made by tools\package.ps1 on the receiver (tools\report-service\worker.js), where the
# launchers of the packages look for updates (launcher\SecondSonLauncher\Core\Updates.cs): the two zips
# in parts, then the update list (the list last, so no launcher sees a version whose zip is not there
# yet), then removes the zips of older versions.
#
#   .\tools\update-publish.ps1 -Version 0.2.0
#
# Needs local\report-service.json (the receiver's address and key; the key is never printed) and the
# receiver's code of 08/12/2026 or later (the /update addresses).
param([Parameter(Mandatory)][string]$Version, [int]$PartMiB = 20)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$config = Get-Content (Join-Path $root "local\report-service.json") -Raw | ConvertFrom-Json
$url = $config.url.TrimEnd('/')
$headers = @{ Authorization = "Bearer $($config.admin_key)" }
$out = Join-Path $root "out\release"
$listFile = Join-Path $out "latest.json"
$list = Get-Content $listFile -Raw -Encoding UTF8 | ConvertFrom-Json
if ($list.version -ne $Version) { throw "out\release\latest.json is for $($list.version), not ${Version}: run tools\package.ps1 -Version $Version first" }

$names = @()
foreach ($edition in "release", "testers") {
    $name = Split-Path $list.$edition.url -Leaf
    $zip = Join-Path $out $name
    if (-not (Test-Path $zip)) { throw "missing $zip" }
    $hash = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($hash -ne $list.$edition.sha256) { throw "$name does not match its SHA-256 in latest.json" }
    $bytes = [IO.File]::ReadAllBytes($zip)
    $part = $PartMiB * 1MB
    $parts = [Math]::Ceiling($bytes.Length / $part)
    for ($n = 0; $n -lt $parts; $n++) {
        $length = [Math]::Min($part, $bytes.Length - $n * $part)
        $piece = New-Object byte[] $length
        [Array]::Copy($bytes, $n * $part, $piece, 0, $length)
        for ($try = 1; ; $try++) {
            try {
                Invoke-RestMethod -Method Put -Uri "$url/admin/update/part/$name/$n" -Headers $headers -Body $piece `
                    -ContentType "application/octet-stream" -TimeoutSec 600 | Out-Null
                break
            } catch {
                if ($try -ge 3) { throw }
                Start-Sleep 5
            }
        }
        "{0}: part {1} of {2}" -f $name, ($n + 1), $parts
    }
    $body = @{ parts = $parts; size = $bytes.Length } | ConvertTo-Json -Compress
    for ($try = 1; ; $try++) { # KV may take a moment to show the last part
        try {
            Invoke-RestMethod -Method Post -Uri "$url/admin/update/file/$name" -Headers $headers -Body $body `
                -ContentType "application/json" -TimeoutSec 120 | Out-Null
            break
        } catch {
            if ($try -ge 6) { throw }
            Start-Sleep 10
        }
    }
    "$name complete ({0:N1} MB)" -f ($bytes.Length / 1MB)
    $names += $name
}

$text = [IO.File]::ReadAllText($listFile, [Text.Encoding]::UTF8)
Invoke-RestMethod -Method Put -Uri "$url/admin/update/list" -Headers $headers -Body ([Text.Encoding]::UTF8.GetBytes($text)) `
    -ContentType "application/json" -TimeoutSec 60 | Out-Null
"update list: version $Version"

$files = (Invoke-RestMethod -Uri "$url/admin/update/files" -Headers $headers -TimeoutSec 60).files
foreach ($old in $files.PSObject.Properties.Name) {
    if ($names -notcontains $old) {
        Invoke-RestMethod -Method Delete -Uri "$url/admin/update/file/$old" -Headers $headers -TimeoutSec 120 | Out-Null
        "removed the older $old"
    }
}
