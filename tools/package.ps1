# Makes the two download packages of the port from what is built and tested in build\RelWithDebInfo:
#   out\release\SecondSon-<version>-win64.zip           "release": only plays
#   out\release\SecondSon-<version>-win64-testers.zip   "testers": F8 marks, recorded inputs, the
#                                                       question after playing and "Create report"
# The two hold the same programs; edition.txt beside the launcher tells them apart (AppPaths.Edition).
# A package runs from any folder: the launcher and ssn.exe sit side by side and keep saves, logs and
# caches in local\ next to them. Nothing of the game goes in: the player points at their own copy.
#
#   .\tools\package.ps1 -Version 0.1.0
#   .\tools\package.ps1 -Version 0.1.0 -Nvidia   # also NVIDIA's own files (DLSS, frame generation):
#                                                # only for a private share, never for a public release
#                                                # (their licence: docs\release.md). Without them the
#                                                # launcher offers to fetch them from NVIDIA.
#   -From <folder>   take the port from another build folder
#   -Notes <file>    the notes the launcher's update offer shows ("See what changed"): a text file
#                    with an English part, a line "---", and the Portuguese part
#
# Updates (08/12/2026): when local\update-service.json exists ({"list": "<https address of the
# update list>", "downloads": "<https address the zips will be found under>"}), both packages carry
# update-service.txt (the list's address) and out\release\latest.json is the update list to put at
# that address once the zips are uploaded (launcher\SecondSonLauncher\Core\Updates.cs).
param([Parameter(Mandatory)][string]$Version, [switch]$Nvidia, [string]$From = "", [string]$Notes = "")

$ErrorActionPreference = "Stop"
# A version is X.Y.Z, or X.Y.Z with one letter after it ("0.1.0b", the owner, 09/12/2026). .NET takes
# only the numbers as the launcher's version; the whole name is its informational version (the corner
# of its window), and goes into version.txt, the zips' names and the update list. The launcher's
# update check compares the numbers only: a letter alone never makes a version newer.
if ($Version -notmatch '^(\d+\.\d+\.\d+)([a-z]?)$') { throw "The version must be X.Y.Z or X.Y.Z and one letter, not '$Version'." }
$numbers = $Matches[1]
$root = Split-Path -Parent $PSScriptRoot
$build = if ($From -ne "") { (Resolve-Path $From).Path } else { Join-Path $root "build\RelWithDebInfo" }
$out = Join-Path $root "out\release"
$stage = Join-Path $out "stage"
$project = Join-Path $root "launcher\SecondSonLauncher\SecondSonLauncher.csproj"
if (-not (Test-Path (Join-Path $build "ssn.exe"))) { throw "No ssn.exe in ${build}: build the port first (.\build.ps1)." }

if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
$app = Join-Path $stage "Second Son"
New-Item -ItemType Directory -Force $app | Out-Null

# The launcher with .NET inside it: the player installs nothing.
$launcherOut = Join-Path $stage "launcher"
$icon = Join-Path $root "launcher\SecondSonLauncher\app.ico"
if (Test-Path $icon) { Remove-Item $icon }   # game art never goes into a package
dotnet publish $project -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true `
    -p:IncludeNativeLibrariesForSelfExtract=true -p:EnableCompressionInSingleFile=true -p:DebugType=none `
    "-p:Version=$numbers" "-p:InformationalVersion=$Version" `
    -o $launcherOut -nologo -v q
if ($LASTEXITCODE -ne 0) { throw "The launcher did not build." }
Copy-Item (Join-Path $launcherOut "SecondSon.exe") $app
Remove-Item $launcherOut -Recurse -Force

# The port, its optional bridges, AMD's signed FSR runtime (AMD's licence: binary form, with its notice)
# and Streamline (MIT).
$files = "ssn.exe", "ssn_dlss.dll", "ssn_fsr.dll", "amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll",
         "amd_fidelityfx_framegeneration_vk.dll", "ssn_dlssg.dll",
         "sl.interposer.dll", "sl.common.dll", "sl.dlss_g.dll", "sl.reflex.dll", "sl.pcl.dll"
# NVIDIA's own files, under NVIDIA's licences.
$nvidiaFiles = "nvngx_dlssg.dll", "NvLowLatencyVk.dll"
if ($Nvidia) { $files += $nvidiaFiles }
foreach ($file in $files) {
    $from = Join-Path $build $file
    if (Test-Path $from) { Copy-Item $from $app } else { Write-Host "not in the build, left out: $file" }
}
if ($Nvidia) {
    $dlss = Join-Path $root "local\dlss\nvngx_dlss.dll"
    if (Test-Path $dlss) { Copy-Item $dlss $app } else { Write-Host "not found, left out: nvngx_dlss.dll (local\dlss)" }
}

# Microsoft's C++ runtime beside the program (app-local, as its licence allows): ssn.exe needs it and
# a fresh Windows may not have it.
$redist = Get-ChildItem "C:\Program Files\Microsoft Visual Studio\2022\*\VC\Redist\MSVC\*\x64\Microsoft.VC143.CRT" -Directory -ErrorAction SilentlyContinue |
    Sort-Object FullName | Select-Object -Last 1
if (-not $redist) { throw "Microsoft's C++ runtime folder (VC\Redist\MSVC\<version>\x64\Microsoft.VC143.CRT) was not found." }
foreach ($file in "msvcp140.dll", "msvcp140_atomic_wait.dll", "vcruntime140.dll", "vcruntime140_1.dll") {
    Copy-Item (Join-Path $redist.FullName $file) $app
}

# The port's own pictures and lists (button icons, window icon, pipeline list).
Copy-Item (Join-Path $root "assets") (Join-Path $app "assets") -Recurse

# Licences and the two short guides.
$licences = Join-Path $app "licenses"
New-Item -ItemType Directory -Force $licences | Out-Null
Copy-Item (Join-Path $root "LICENSE") (Join-Path $licences "SecondSonNative-GPL-3.0.txt")
$amd = Join-Path $root "third_party\FidelityFX\Kits\FidelityFX\docs\license.md"
if (Test-Path $amd) { Copy-Item $amd (Join-Path $licences "AMD-FSR-SDK-license.md") }
$streamline = Get-ChildItem (Join-Path $root "third_party\Streamline-sdk") -Filter "LICENSE*" -File -ErrorAction SilentlyContinue | Select-Object -First 1
if ($streamline) { Copy-Item $streamline.FullName (Join-Path $licences "NVIDIA-Streamline-MIT.txt") }
Copy-Item (Join-Path $root "docs\package\README.txt") $app
Copy-Item (Join-Path $root "docs\package\LEIAME.txt") $app

$commit = (git -C $root rev-parse --short HEAD)
$dirty = if (git -C $root status --porcelain -- src launcher assets dlss-bridge dlssg-bridge fsr-bridge CMakeLists.txt) { "+changes" } else { "" }
New-Item -ItemType Directory -Force $out | Out-Null
$made = @()
# The receiver of testers' reports (tools\report-service), when this machine has one set up: only its
# address, and only in the testers' package. The key in the same file never leaves local\.
$service = Join-Path $root "local\report-service.json"
$address = if (Test-Path $service) { (Get-Content $service -Raw | ConvertFrom-Json).url } else { "" }
$updateService = Join-Path $root "local\update-service.json"
$update = if (Test-Path $updateService) { Get-Content $updateService -Raw | ConvertFrom-Json } else { $null }
$updateFile = Join-Path $app "update-service.txt"
if (Test-Path $updateFile) { Remove-Item $updateFile }
if ($update -and $update.list) { Set-Content $updateFile $update.list -NoNewline }
foreach ($edition in "release", "testers") {
    Set-Content (Join-Path $app "edition.txt") $edition -NoNewline
    $serviceFile = Join-Path $app "report-service.txt"
    if (Test-Path $serviceFile) { Remove-Item $serviceFile }
    if ($edition -eq "testers" -and $address) { Set-Content $serviceFile $address -NoNewline }
    Set-Content (Join-Path $app "version.txt") "Second Son Native $Version ($edition), commit $commit$dirty, $(Get-Date -Format 'yyyy-MM-dd')"
    $suffix = if ($edition -eq "testers") { "-testers" } else { "" }
    $zip = Join-Path $out "SecondSon-$Version-win64$suffix.zip"
    if (Test-Path $zip) { Remove-Item $zip }
    Compress-Archive -Path $app -DestinationPath $zip -CompressionLevel Optimal
    $made += $zip
}
Remove-Item $stage -Recurse -Force
foreach ($zip in $made) { "{0}  {1:N1} MB" -f $zip, ((Get-Item $zip).Length / 1MB) }

# The update list for this version (the launcher compares its version with "version").
$notesEn = ""; $notesPt = ""
if ($Notes -ne "") {
    $text = Get-Content $Notes -Raw -Encoding UTF8
    $parts = $text -split "(?m)^---\s*$", 2
    $notesEn = $parts[0].Trim()
    $notesPt = if ($parts.Count -gt 1) { $parts[1].Trim() } else { "" }
}
$base = if ($update -and $update.downloads) { ([string]$update.downloads).TrimEnd('/') } else { "<downloads>" }
$entry = {
    param($zip)
    [ordered]@{ url = "$base/$((Split-Path $zip -Leaf))"; sha256 = (Get-FileHash $zip -Algorithm SHA256).Hash.ToLowerInvariant()
                size = (Get-Item $zip).Length }
}
$list = [ordered]@{
    version = $Version; date = (Get-Date -Format 'yyyy-MM-dd'); notes_en = $notesEn; notes_pt = $notesPt
    release = & $entry $made[0]; testers = & $entry $made[1]
}
$listFile = Join-Path $out "latest.json"
[IO.File]::WriteAllText($listFile, ($list | ConvertTo-Json -Depth 4), (New-Object Text.UTF8Encoding $false))
"$listFile (the update list; " + $(if ($update) { "put it at $($update.list))" } else { "no local\update-service.json: the packages do not look for updates)" })
