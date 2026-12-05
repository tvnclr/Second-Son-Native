# SPDX-License-Identifier: GPL-3.0-or-later
# Fetches the third-party files this project builds against. They are official interface
# definitions, not part of the project's own code, and are not versioned here:
#
#   Vulkan-Headers (Khronos Group, Apache-2.0 OR MIT): the C declarations of the Vulkan API.
#   SPIRV-Headers  (Khronos Group, MIT): the numbers of the SPIR-V shader format.
#   DLSS SDK       (NVIDIA, its own license, only with -Dlss): the NGX headers and the import library
#                  the optional DLSS bridge (dlss-bridge\) links against. Only those files are fetched;
#                  nvngx_dlss.dll itself is not (the player puts it next to the program or in dlss_dir).
#   FidelityFX SDK (AMD, MIT, only with -Fsr): the ffx-api headers and signed Vulkan runtime
#                   used by the optional FSR bridge (fsr-bridge\).
#
# The Vulkan loader itself (vulkan-1.dll) comes with the graphics driver and is opened at run time.
[CmdletBinding(PositionalBinding = $false)]
param(
    [string]$VulkanHeadersTag = 'vulkan-sdk-1.4.363.0',
    [string]$SpirvHeadersTag = 'vulkan-sdk-1.4.363.0',
    [switch]$Dlss,
    [switch]$Fsr,
    [switch]$Streamline,
    [string]$DlssSdkCommit = '9981c6350dc58c0ce21f024fd65e31e851c31689' # "DLSS 310.9.16 SDK"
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

if ($Dlss) {
    # A partial clone: only the trees, then the blobs of the files named below (about 5 MB).
    $ngx = Join-Path $dir 'DLSS'
    if (Test-Path (Join-Path $ngx 'include\nvsdk_ngx_vk.h')) {
        Write-Host "DLSS SDK already present: $ngx"
    } else {
        git clone --quiet --depth 1 --filter=blob:none --no-checkout https://github.com/NVIDIA/DLSS.git $ngx
        if ($LASTEXITCODE -ne 0) { throw "git clone of the DLSS SDK failed" }
        if ((git -C $ngx rev-parse HEAD) -ne $DlssSdkCommit) {
            git -C $ngx fetch --quiet --depth 1 --filter=blob:none origin $DlssSdkCommit
            if ($LASTEXITCODE -ne 0) { throw "fetching DLSS SDK commit $DlssSdkCommit failed" }
        }
        git -C $ngx sparse-checkout set --no-cone '/include/' '/lib/Windows_x86_64/x64/nvsdk_ngx_d.lib' '/LICENSE.txt'
        git -C $ngx checkout --quiet $DlssSdkCommit
        if ($LASTEXITCODE -ne 0) { throw "checkout of the DLSS SDK failed" }
        Write-Host "DLSS SDK $DlssSdkCommit (headers, import library, license) fetched into $ngx"
    }
}

if ($Fsr) {
    # FSR SDK 2.4.0 (28/10/2026): FSR Upscaling 4.1 and 3.1.6 and both frame generations on Vulkan.
    # Only the headers, the docs and the signed Vulkan runtime (a small loader, the upscaler and the
    # frame generation DLLs, about 73 MB) are fetched. The kit of before (v1.1.4, FSR 3.1 only, one
    # amd_fidelityfx_vk.dll) had another layout: a folder holding it is moved aside, not deleted.
    $fidelityfx = Join-Path $dir 'FidelityFX'
    $tag = 'v2.4.0'
    $kit = 'Kits\FidelityFX'
    $files = @("$kit\api\include\vk\ffx_api_vk.h", "$kit\upscalers\include\ffx_upscale.h",
               "$kit\framegeneration\include\ffx_framegeneration.h",
               "$kit\signedbin\amd_fidelityfx_loader_vk.dll", "$kit\signedbin\amd_fidelityfx_loader_vk.lib",
               "$kit\signedbin\amd_fidelityfx_upscaler_vk.dll", "$kit\signedbin\amd_fidelityfx_framegeneration_vk.dll")
    $missing = @($files | Where-Object { -not (Test-Path (Join-Path $fidelityfx $_)) })
    if ($missing.Count -eq 0) {
        Write-Host "FSR SDK already present: $fidelityfx"
    } else {
        if ((Test-Path (Join-Path $fidelityfx 'PrebuiltSignedDLL')) -or (Test-Path (Join-Path $fidelityfx 'ffx-api'))) {
            $old = Join-Path $dir 'FidelityFX-1.1.4'
            if (Test-Path $old) { throw "an older FidelityFX kit is in $fidelityfx and $old exists already: move one away by hand" }
            Rename-Item -LiteralPath $fidelityfx -NewName 'FidelityFX-1.1.4'
            Write-Host "the kit of before was moved to $old"
        }
        if (-not (Test-Path (Join-Path $fidelityfx '.git'))) {
            git clone --quiet --depth 1 --branch $tag --filter=blob:none --no-checkout https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK.git $fidelityfx
            if ($LASTEXITCODE -ne 0) { throw "git clone of FSR SDK $tag failed" }
        }
        git -C $fidelityfx sparse-checkout set --no-cone '/LICENSE.txt' '/Kits/FidelityFX/api/include/' '/Kits/FidelityFX/upscalers/include/' '/Kits/FidelityFX/framegeneration/include/' '/Kits/FidelityFX/docs/' '/Kits/FidelityFX/signedbin/amd_fidelityfx_loader_vk.dll' '/Kits/FidelityFX/signedbin/amd_fidelityfx_loader_vk.lib' '/Kits/FidelityFX/signedbin/amd_fidelityfx_upscaler_vk.dll' '/Kits/FidelityFX/signedbin/amd_fidelityfx_framegeneration_vk.dll'
        if ($LASTEXITCODE -ne 0) { throw "sparse checkout setup for FSR SDK $tag failed" }
        git -C $fidelityfx checkout --quiet $tag
        if ($LASTEXITCODE -ne 0) { throw "checkout of FSR SDK $tag failed" }
        foreach ($file in $files) {
            if (-not (Test-Path (Join-Path $fidelityfx $file))) { throw "FSR SDK $tag is missing $file" }
        }
        Write-Host "FSR SDK $tag (headers, docs and the signed Vulkan runtime) fetched into $fidelityfx"
    }
}

# NVIDIA's Streamline kit (its own licence, only with -Streamline): the sl.* headers, the interposer's
# import library and the signed plugins DLSS Frame Generation needs (sl.interposer.dll, sl.common.dll,
# sl.dlss_g.dll, sl.reflex.dll, sl.pcl.dll, nvngx_dlssg.dll, NvLowLatencyVk.dll). The release
# package from NVIDIA's GitHub (about 276 MB to download); nothing of it goes into the repository.
if ($Streamline) {
    $sl = Join-Path $dir 'Streamline-sdk'
    $tag = 'v2.14.16'
    if (Test-Path (Join-Path $sl 'include\sl_dlss_g.h')) {
        Write-Host "Streamline kit already present: $sl"
    } else {
        New-Item -ItemType Directory -Force $sl | Out-Null
        $zip = Join-Path $sl "streamline-sdk-$tag.zip"
        gh release download $tag --repo NVIDIA-RTX/Streamline --pattern "streamline-sdk-$tag.zip" --dir $sl --clobber
        if ($LASTEXITCODE -ne 0) { throw "download of the Streamline kit $tag failed (needs the gh command)" }
        Expand-Archive -LiteralPath $zip -DestinationPath $sl -Force
        Remove-Item -LiteralPath $zip
        foreach ($extra in 'symbols', '_artifacts') {
            $path = Join-Path $sl $extra
            if (Test-Path $path) { Remove-Item -LiteralPath $path -Recurse -Force }
        }
        Write-Host "Streamline kit $tag fetched into $sl"
    }
}
