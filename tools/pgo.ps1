# Profile-guided optimisation of ssn.exe: builds a counting copy (build\pgo-gen), plays the recorded
# frames with it (tools\replay.ps1, no game needed) and merges the counts into
# local\pgo\ssn.profdata. From then on .\build.ps1 compiles with ThinLTO and that profile
# (-NoPgo turns both off). Run it again after big changes of the walker (an old profile only helps
# less; it never changes what the program does).
#   .\tools\pgo.ps1                 # train on every recording (about 2 minutes)
#   .\tools\pgo.ps1 -Names roof-off # train on some
# 05/12/2026: city -0.5 ms a frame, market -0.8 (live A/B, 3 rounds each; CHANGELOG).
param([string[]]$Names = @('market-off', 'pier-off', 'roof-off', 'roof-balanced'))

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
$vcvars = if ($env:SSN_VCVARS) { $env:SSN_VCVARS } else { "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" }
$llvm = if ($env:SSN_LLVM_BIN) { $env:SSN_LLVM_BIN } else { "C:/Program Files/LLVM/bin" }
$runtime = Get-ChildItem (Join-Path (Split-Path $llvm) "lib\clang") -Recurse -Filter "clang_rt.profile-x86_64.lib" |
    Select-Object -First 1
if (-not $runtime) { throw "No clang_rt.profile-x86_64.lib under $llvm\..\lib\clang" }
$rt = $runtime.FullName -replace '\\', '/'

# 1. The counting copy (its own folder; the normal build is not touched).
$gen = Join-Path $root "build\pgo-gen"
$log = Join-Path $root "build\build-pgo-gen.log"
$cmd = "call `"$vcvars`" >nul 2>nul && " +
       "cmake -S `"$root`" -B `"$gen`" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo " +
       "-DCMAKE_CXX_COMPILER=`"$llvm/clang-cl.exe`" -DCMAKE_LINKER=`"$llvm/lld-link.exe`" " +
       "`"-DCMAKE_CXX_FLAGS=-fprofile-instr-generate -DSSN_PGO_GENERATE`" " +
       "`"-DCMAKE_EXE_LINKER_FLAGS=\`"$rt\`"`" && cmake --build `"$gen`" --target ssn"
cmd /c $cmd *> $log
if ($LASTEXITCODE -ne 0) { throw "The counting build failed (log: $log)" }
# The bridges (DLSS, FSR, frame generation) are not counted: take the normal build's.
Get-ChildItem (Join-Path $root "build\RelWithDebInfo") -Filter *.dll | Copy-Item -Destination $gen -Force

# 2. Play the recordings with it; each run writes its counts at the end (Runtime::Shutdown).
$stamp = Get-Date -Format "yyyyMMdd-HHmmss"
$raw = Join-Path $root "out\pgo-$stamp"
New-Item -ItemType Directory -Force $raw | Out-Null
$env:LLVM_PROFILE_FILE = Join-Path $raw "ssn-%p.profraw"
try {
    foreach ($name in $Names) {
        & (Join-Path $root "tools\replay.ps1") -Name $name -Exes (Join-Path $gen "ssn.exe") -Runs 1 | Select-Object -Last 1
    }
}
finally {
    Remove-Item Env:LLVM_PROFILE_FILE
}
$files = @(Get-ChildItem $raw -Filter *.profraw | Where-Object Length -gt 0 | ForEach-Object FullName)
if ($files.Count -eq 0) { throw "No counts were written in $raw" }

# 3. One profile for build.ps1.
$out = Join-Path $root "local\pgo"
New-Item -ItemType Directory -Force $out | Out-Null
& "$llvm/llvm-profdata.exe" merge -o (Join-Path $out "ssn.profdata") $files
if ($LASTEXITCODE -ne 0) { throw "llvm-profdata merge failed" }
Set-Content (Join-Path $out "trained.txt") "trained $(Get-Date -Format 'yyyy-MM-dd HH:mm') on $($Names -join ', ') at commit $(git rev-parse --short HEAD)"
"profile: $out\ssn.profdata ($($files.Count) runs); .\build.ps1 now builds with it"
