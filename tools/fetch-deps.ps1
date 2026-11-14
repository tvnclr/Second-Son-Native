# SPDX-License-Identifier: GPL-3.0-or-later
# Fetches the third-party files this project builds against. They are official interface
# definitions, not part of the project's own code, and are not versioned here:
#
#   Vulkan-Headers (Khronos Group, Apache-2.0 OR MIT): the C declarations of the Vulkan API.
#   SPIRV-Headers  (Khronos Group, MIT): the numbers of the SPIR-V shader format.
#
# The Vulkan loader itself (vulkan-1.dll) comes with the graphics driver and is opened at run time.
[CmdletBinding(PositionalBinding = $false)]
param(
    [string]$VulkanHeadersTag = 'vulkan-sdk-1.4.363.0',
    [string]$SpirvHeadersTag = 'vulkan-sdk-1.4.363.0'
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

$spirv = Join-Path $dir 'SPIRV-Headers'
if (Test-Path (Join-Path $spirv 'include\spirv\unified1\spirv.hpp')) {
    Write-Host "SPIRV-Headers already present: $spirv"
} else {
    git clone --quiet --depth 1 --branch $SpirvHeadersTag https://github.com/KhronosGroup/SPIRV-Headers.git $spirv
    if ($LASTEXITCODE -ne 0) { throw "git clone of SPIRV-Headers failed" }
    Write-Host "SPIRV-Headers $SpirvHeadersTag fetched into $spirv"
}
