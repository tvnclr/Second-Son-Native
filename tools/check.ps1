# Compile-checks single source files with the project's compiler and flags, without CMake and
# without touching the shared build folder (several people can run it at the same time).
#   .\tools\check.ps1 src\kernel\memory.cpp src\kernel\time.cpp        syntax and type check only
#   .\tools\check.ps1 -Exe out\mytest\t.exe src\a.cpp src\tests\a_test.cpp   build a small program
[CmdletBinding(PositionalBinding = $false)]
param(
    [string]$Exe = "",
    [Parameter(ValueFromRemainingArguments)][string[]]$Files
)
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$vcvars = if ($env:SSN_VCVARS) { $env:SSN_VCVARS } else { "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" }
$llvm = if ($env:SSN_LLVM_BIN) { $env:SSN_LLVM_BIN } else { "C:\Program Files\LLVM\bin" }
if (-not $Files) { throw "No files given." }
$quoted = ($Files | ForEach-Object { "`"$_`"" }) -join " "
$flags = "/nologo /std:c++20 /EHsc /W3 /utf-8 /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_CRT_SECURE_NO_WARNINGS /I `"$root\src`" /I `"$root\dlss-bridge`" /I `"$root\fsr-bridge`" " +
         "/imsvc `"$root\third_party\Vulkan-Headers\include`" /imsvc `"$root\third_party\SPIRV-Headers\include`""
if ($Exe) {
    $outDir = Split-Path $Exe -Parent
    if ($outDir) { New-Item -ItemType Directory -Force $outDir | Out-Null }
    $compile = "`"$llvm\clang-cl.exe`" $flags /Zi /Fo`"$outDir\\`" /Fe`"$Exe`" $quoted /link /HIGHENTROPYVA:NO bcrypt.lib synchronization.lib"
} else {
    $compile = "`"$llvm\clang-cl.exe`" $flags /Zs $quoted"
}
Push-Location $root
try {
    cmd /c "call `"$vcvars`" >nul 2>nul && $compile"
    if ($LASTEXITCODE -ne 0) { throw "check failed ($LASTEXITCODE)" }
    if ($Exe) { "built $Exe" } else { "ok: $($Files.Count) file(s)" }
} finally { Pop-Location }
