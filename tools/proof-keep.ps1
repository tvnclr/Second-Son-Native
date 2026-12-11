# SPDX-License-Identifier: GPL-3.0-or-later
# Puts an approved picture proof on the owner's page (his rule 3.8 of 11/12/2026: before and after
# side by side, in the defect's item): copies the side-by-side picture (and a video) into
# local\progress\proofs\<Name>\ with its caption in Portuguese, then makes the page again
# (tools\owner-page.ps1). Only after the judge's OK on the proof.
#   .\tools\proof-keep.ps1 -Name dup-squares -Image out\proof\dup-squares\before-after.png `
#       -Caption "Quadradinhos no estêncil do D.U.P.","Em cima: antes. Embaixo: depois." [-Video <mp4>]
param([Parameter(Mandatory)][string]$Name, [Parameter(Mandatory)][string]$Image, [Parameter(Mandatory)][string[]]$Caption,
      [string]$Video = "")
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if ($Name -notmatch '^[a-z0-9-]+$') { throw "-Name: small letters, digits and dashes only" }
$to = Join-Path $root "local\progress\proofs\$Name"
New-Item -ItemType Directory -Force $to | Out-Null
Copy-Item -LiteralPath (Resolve-Path $Image) (Join-Path $to "before-after.png") -Force
if ($Video) { Copy-Item -LiteralPath (Resolve-Path $Video) (Join-Path $to "video.mp4") -Force }
[IO.File]::WriteAllLines((Join-Path $to "caption.txt"), $Caption, [Text.UTF8Encoding]::new($false))
& (Join-Path $PSScriptRoot "owner-page.ps1")
"kept: local\progress\proofs\$Name"
