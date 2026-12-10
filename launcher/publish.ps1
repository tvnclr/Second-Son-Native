# Builds the launcher (SecondSon.exe) and refreshes the play copy of the port: local\play gets the
# launcher and a copy of the port as it is in build\RelWithDebInfo right now. The owner plays from
# local\play, so a build in progress or a test never changes the game under them: run this only
# when the port in build\ has been tested.
#
#   .\launcher\publish.ps1                 # the launcher and the port
#   .\launcher\publish.ps1 -LauncherOnly   # only the launcher; the port's copy stays as it is
#   .\launcher\publish.ps1 -GameIcon <ico> # build the given icon in (game art: your own copy only)
# -From <folder>: take the port from another build folder (a clean build of the committed code,
# while the usual build folder holds work in progress).
# -SkipGuard: publish without a guard PASS for this ssn.exe (said in the output; only for a reason
# written in the CHANGELOG).
param([switch]$LauncherOnly, [string]$GameIcon = "", [string]$From = "", [switch]$SkipGuard)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$project = Join-Path $PSScriptRoot "SecondSonLauncher\SecondSonLauncher.csproj"
$play = Join-Path $root "local\play"
$build = if ($From -ne "") { (Resolve-Path $From).Path } else { Join-Path $root "build\RelWithDebInfo" }

if (Get-Process ssn, SecondSon -ErrorAction SilentlyContinue | Where-Object { $_.Path -like "$play\*" }) {
    throw "The game or the launcher is open from local\play. Close them first."
}

# The guard (05/12/2026; the Julgador found a build published on a FAIL): the port goes to the
# owner's play copy only when tools\guard.ps1 said PASS for these very bytes (its report's first
# line names ssn.exe's SHA-256).
if (-not $LauncherOnly) {
    $hash = & (Join-Path $root "tools\build_hash.ps1") -Dir $build # ssn.exe and the three bridges
    $pass = Get-ChildItem (Join-Path $root "local\guard\*.txt") -ErrorAction SilentlyContinue |
        Sort-Object LastWriteTime -Descending |
        Where-Object {
            (Get-Content $_.FullName -TotalCount 1) -match "build sha256 ${hash}, skip=\[\] more=\[\] minutes=(\d+)(?: focus=\d)?: PASS" -and
            [int]$Matches[1] -ge 3
        } |
        Select-Object -First 1
    # (A run with checks skipped or settings added does not count: the Julgador, 05/12/2026.)
    if ($pass) {
        "guard PASS for this ssn.exe: local\guard\$($pass.Name)"
        Get-Content $pass.FullName | Where-Object { $_ -match '^UNTESTED' } | ForEach-Object {
            Write-Host "  not tested by that run: $_" -ForegroundColor Yellow
        }
    } elseif ($SkipGuard) {
        Write-Host "PUBLISHED WITHOUT A GUARD PASS for this ssn.exe (-SkipGuard)" -ForegroundColor Red
    } else {
        throw "No guard PASS of a full run for this build (${hash}: ssn.exe and the bridges). Run .\tools\guard.ps1 first (or -SkipGuard with a reason)."
    }
}

# app.ico (git-ignored) is what the project builds in when it exists; without it, SecondSonPC.ico.
$projectIcon = Join-Path $PSScriptRoot "SecondSonLauncher\app.ico"
if ($GameIcon) {
    Copy-Item $GameIcon $projectIcon -Force
}
elseif (Test-Path $projectIcon) {
    Remove-Item $projectIcon
}

$staging = Join-Path ([IO.Path]::GetTempPath()) "SecondSon-launcher-publish"
# The launcher's number (the corner of its window) is the newest release's (the owner, 08/12/2026: his
# copy said v0.1.1 after 0.2.0 was out): the newest vX.Y.Z tag, fetched first (gh makes the tags on GitHub).
git -C $root fetch -q --tags origin 2>$null
$tag = git -C $root tag --list 'v*' --sort=-v:refname | Select-Object -First 1
# A release may be named X.Y.Z with one letter after it ("v0.1.0b", the owner, 09/12/2026): .NET takes
# only the numbers as the program's version, and the whole name as its informational version, which
# the corner shows.
$versionArgs = if ($tag -match '^v(\d+\.\d+\.\d+)([a-z]?)$') {
    @("-p:Version=$($Matches[1])", "-p:InformationalVersion=$($Matches[1])$($Matches[2])")
} else { @("-p:Version=0.0.0", "-p:InformationalVersion=0.0.0") }
dotnet publish $project -c Release -r win-x64 --self-contained false `
    -p:PublishSingleFile=true -p:DebugType=none @versionArgs -o $staging -nologo -v q
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

New-Item -ItemType Directory -Force $play | Out-Null
Copy-Item (Join-Path $staging "SecondSon.exe") $play -Force
Remove-Item $staging -Recurse -Force
Write-Host "SecondSon.exe -> $play"

# The receiver of reports (tools\report-service), when this machine has one set up: the launcher
# then offers "Send report". Only the address; the key in the same file never leaves local\.
$service = Join-Path $root "local\report-service.json"
$address = if (Test-Path $service) { (Get-Content $service -Raw | ConvertFrom-Json).url } else { "" }
if ($address) { Set-Content (Join-Path $play "report-service.txt") $address -NoNewline }

if (-not $LauncherOnly) {
    # AMD's signed FSR runtime goes with the FSR bridge, with AMD's licence notice (FSR SDK 2.x: AMD's
    # own licence, binary redistribution with the notice; the file of the 1.1.4 kit was MIT).
    Copy-Item (Join-Path $root "third_party\FidelityFX\Kits\FidelityFX\docs\license.md") (Join-Path $play "amd_fidelityfx-LICENSE.txt") -Force -ErrorAction SilentlyContinue
    Remove-Item (Join-Path $play "amd_fidelityfx_vk.dll") -ErrorAction SilentlyContinue   # the 1.1.4 kit's single DLL
    # NVIDIA's frame generation: the port's bridge, Streamline (MIT) and NVIDIA's model and Reflex
    # library, copied from the build folder (CMake target ssn_dlssg); never in the repository.
    foreach ($file in "ssn.exe", "ssn_dlss.dll", "ssn_fsr.dll", "amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll",
                      "amd_fidelityfx_framegeneration_vk.dll",
                      "ssn_dlssg.dll", "sl.interposer.dll", "sl.common.dll", "sl.dlss_g.dll", "sl.reflex.dll",
                      "sl.pcl.dll", "nvngx_dlssg.dll", "NvLowLatencyVk.dll") {
        $from = Join-Path $build $file
        if (Test-Path $from) {
            Copy-Item $from $play -Force
            Write-Host "$file -> $play"
        }
        elseif ($file -eq "ssn.exe") {
            throw "No ssn.exe in ${build}: build the port first (.\build.ps1)."
        }
    }
    $commit = (git -C $root rev-parse --short HEAD 2>$null)
    Set-Content (Join-Path $play "version.txt") "port copied on $(Get-Date -Format 'yyyy-MM-dd HH:mm') from commit $commit"
}
