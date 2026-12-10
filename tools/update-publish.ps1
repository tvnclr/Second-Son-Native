# SPDX-License-Identifier: GPL-3.0-or-later
# Puts a version made by tools\package.ps1 on the update list, where the launchers of the packages look
# for updates (launcher\SecondSonLauncher\Core\Updates.cs). Since 10/12/2026 (the owner) the zips are
# downloaded from the GitHub release of that version (the repository is public); the receiver
# (tools\report-service\worker.js) keeps only the list. The receiver cut most zip downloads short that
# day (CHANGELOG 10/12/2026), and it is not changed.
#
#   .\tools\update-publish.ps1 -Version 0.2.2                 # the list with GitHub's addresses: checks
#                                                            # that each zip downloads whole from GitHub
#                                                            # and matches its SHA-256, then puts the list
#   .\tools\update-publish.ps1 -Version 0.2.2 -WriteListOnly  # only writes out\release\latest.json with
#                                                            # GitHub's addresses (for an off-the-air test)
#   .\tools\update-publish.ps1 -Version 0.2.2 -VerifyOnly     # only the GitHub download check
#   .\tools\update-publish.ps1 -Version 0.2.2 -RemoveReceiverZips
#                                                            # removes the zips kept on the receiver (from
#                                                            # before 10/12/2026); the list stays
#
# The release (tools\package.ps1's zips, `gh release create v<version> ...`) must be on GitHub first.
# Needs local\report-service.json (the receiver's address and key; the key is never printed).
param([Parameter(Mandatory)][string]$Version, [switch]$WriteListOnly, [switch]$VerifyOnly, [switch]$RemoveReceiverZips)

$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "wait.ps1")
$root = Split-Path -Parent $PSScriptRoot
$out = Join-Path $root "out\release"
$listFile = Join-Path $out "latest.json"
$list = Get-Content $listFile -Raw -Encoding UTF8 | ConvertFrom-Json
if ($list.version -ne $Version) { throw "out\release\latest.json is for $($list.version), not ${Version}: run tools\package.ps1 -Version $Version first" }

# The repository's address from git's origin (https://github.com/<owner>/<name>).
$origin = (git -C $root remote get-url origin).Trim() -replace '\.git$', '' -replace '^git@github\.com:', 'https://github.com/'
if ($origin -notmatch '^https://github\.com/[^/]+/[^/]+$') { throw "origin is not a GitHub repository: $origin" }

# The list's zip addresses become the release's assets; their SHA-256 and sizes stay.
foreach ($edition in "release", "testers") {
    $name = Split-Path $list.$edition.url -Leaf
    $zip = Join-Path $out $name
    if (-not (Test-Path $zip)) { throw "missing $zip" }
    if ((Get-FileHash $zip -Algorithm SHA256).Hash.ToLowerInvariant() -ne $list.$edition.sha256) { throw "$name does not match its SHA-256 in latest.json" }
    $list.$edition.url = "$origin/releases/download/v$Version/$name"
}
$text = $list | ConvertTo-Json -Depth 6
[IO.File]::WriteAllText($listFile, $text, [Text.UTF8Encoding]::new($false))
"out\release\latest.json: the zips from $origin/releases/download/v$Version/"
if ($WriteListOnly) { return }

# Each zip, downloaded from GitHub as a launcher does (redirects followed), must come whole and match.
function Confirm-GitHubZips {
    $temp = Join-Path ([IO.Path]::GetTempPath()) "ssn-update-check.zip"
    foreach ($edition in "release", "testers") {
        $address = $list.$edition.url
        $name = Split-Path $address -Leaf
        Wait-For "GitHub's download of $name to come whole and match its SHA-256 (normally 5-30 s)" {
            try {
                Invoke-WebRequest -Uri $address -OutFile $temp -UseBasicParsing -TimeoutSec 110
                (Get-FileHash $temp -Algorithm SHA256).Hash.ToLowerInvariant() -eq $list.$edition.sha256
            } catch { $false }
        } -Seconds 120 -PollMs 5000 | Out-Null
        Remove-Item -LiteralPath $temp -ErrorAction SilentlyContinue
        "${name}: GitHub's download is whole and matches its SHA-256"
    }
}

$config = Get-Content (Join-Path $root "local\report-service.json") -Raw | ConvertFrom-Json
$url = $config.url.TrimEnd('/')
$headers = @{ Authorization = "Bearer $($config.admin_key)" }

if ($RemoveReceiverZips) {
    $files = (Invoke-RestMethod -Uri "$url/admin/update/files" -Headers $headers -TimeoutSec 60).files
    foreach ($old in $files.PSObject.Properties.Name) {
        Invoke-RestMethod -Method Delete -Uri "$url/admin/update/file/$old" -Headers $headers -TimeoutSec 60 | Out-Null
        "removed $old from the receiver"
    }
    return
}

Confirm-GitHubZips
if ($VerifyOnly) { return }
Invoke-RestMethod -Method Put -Uri "$url/admin/update/list" -Headers $headers -Body ([Text.Encoding]::UTF8.GetBytes($text)) `
    -ContentType "application/json" -TimeoutSec 60 | Out-Null
"update list on the receiver: version $Version, zips from GitHub"
