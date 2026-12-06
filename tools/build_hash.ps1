# SPDX-License-Identifier: GPL-3.0-or-later
# One SHA-256 for the parts of the port this project builds and the owner's play copy receives:
# ssn.exe and the three bridges (DLSS, FSR, DLSS frame generation). tools\guard.ps1 writes it into its
# report and launcher\publish.ps1 compares it, so a change to a bridge alone cannot reach the owner
# without a guard run (the Julgador's review of 05/12/2026: b8ae9e1 was a bridge-only change).
#   .\tools\build_hash.ps1 [-Dir build\RelWithDebInfo]
param([string]$Dir = (Join-Path (Split-Path $PSScriptRoot -Parent) 'build\RelWithDebInfo'))

$parts = foreach ($name in 'ssn.exe', 'ssn_dlss.dll', 'ssn_fsr.dll', 'ssn_dlssg.dll') {
    $file = Join-Path $Dir $name
    if (Test-Path $file) { "${name}:" + (Get-FileHash $file -Algorithm SHA256).Hash } else { "${name}:none" }
}
$bytes = [Text.Encoding]::ASCII.GetBytes(($parts -join ';'))
$sha = [Security.Cryptography.SHA256]::Create()
([BitConverter]::ToString($sha.ComputeHash($bytes)) -replace '-', '')
