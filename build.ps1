# Builds ssn.exe with clang-cl (LLVM) + CMake + Ninja inside the Visual Studio environment.
#   .\build.ps1                  RelWithDebInfo -> build\RelWithDebInfo\ssn.exe
#   .\build.ps1 -Config Debug
#   .\build.ps1 -NoPgo           without the profile below
# With local\pgo\ssn.profdata (made by .\tools\pgo.ps1) a RelWithDebInfo or Release build uses
# ThinLTO and that profile (05/12/2026: city -0.5 ms a frame, market -0.8).
# Paths can be overridden with the environment variables SSN_VCVARS and SSN_LLVM_BIN.
param([ValidateSet("RelWithDebInfo", "Debug", "Release")][string]$Config = "RelWithDebInfo", [switch]$NoPgo)

$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$vcvars = if ($env:SSN_VCVARS) { $env:SSN_VCVARS } else { "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" }
$llvm = if ($env:SSN_LLVM_BIN) { $env:SSN_LLVM_BIN } else { "C:/Program Files/LLVM/bin" }
$build = Join-Path $root "build\$Config"
$log = Join-Path $root "build\build-$Config.log"
New-Item -ItemType Directory -Force (Join-Path $root "build") | Out-Null

$profile = Join-Path $root "local\pgo\ssn.profdata"
$flags = ""
$linkFlags = ""
$note = ""
if (-not $NoPgo -and $Config -ne "Debug" -and (Test-Path $profile)) {
    $p = $profile -replace '\\', '/'
    # The stamp makes a new profile rebuild everything (Ninja does not watch the profile file).
    $stamp = (Get-Item $profile).LastWriteTimeUtc.Ticks
    $flags = "-flto=thin \`"-fprofile-instr-use=$p\`" -DSSN_PGO_STAMP=$stamp -Wno-profile-instr-out-of-date -Wno-profile-instr-unprofiled"
    $linkFlags = "/opt:lldltojobs=8"
    $note = " (ThinLTO + profile)"
}

$cmd = "call `"$vcvars`" >nul 2>nul && " +
       "cmake -S `"$root`" -B `"$build`" -G Ninja -DCMAKE_BUILD_TYPE=$Config " +
       "-DCMAKE_CXX_COMPILER=`"$llvm/clang-cl.exe`" -DCMAKE_LINKER=`"$llvm/lld-link.exe`" " +
       "`"-DCMAKE_CXX_FLAGS=$flags`" `"-DCMAKE_EXE_LINKER_FLAGS=$linkFlags`" && " +
       "cmake --build `"$build`""
$t0 = Get-Date
cmd /c $cmd *> $log
$code = $LASTEXITCODE
$seconds = [math]::Round(((Get-Date) - $t0).TotalSeconds)
if ($code -ne 0) {
    Select-String $log -Pattern 'error|FAILED:' | Select-Object -First 25 | ForEach-Object Line
    throw "Build '$Config' failed after $seconds s (log: $log)"
}
"Build '$Config' OK in $seconds s$note`: $build\ssn.exe"
