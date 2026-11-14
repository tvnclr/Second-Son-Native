# SPDX-License-Identifier: GPL-3.0-or-later
# Fetches the third-party files this project builds against. They are official interface
# definitions, not part of the project's own code, and are not versioned here:
#
#   Vulkan-Headers (Khronos Group, Apache-2.0 OR MIT): the C declarations of the Vulkan API.
#
# The Vulkan loader itself (vulkan-1.dll) comes with the graphics driver and is opened at run time.
[CmdletBinding(PositionalBinding = $false)]
param(
    [string]$VulkanHeadersTag = 'vulkan-sdk-1.4.363.0'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dir = Join-Path $root 'third_party'
New-Item -ItemType Directory -Force $dir | Out-Null

$headers = Join-Path $dir 'Vulkan-Headers'
if (Test-Path (Join-Path $headers 'include\vulkan\vulkan_core.h')) {
    Write-Host "Vulkan-Headers already present: $headers"
} else {
    git clone --quiet --depth 1 --branch $VulkanHeadersTag https://github.com/KhronosGroup/Vulkan-Headers.git $headers
    if ($LASTEXITCODE -ne 0) { throw "git clone of Vulkan-Headers failed" }
    Write-Host "Vulkan-Headers $VulkanHeadersTag fetched into $headers"
}
