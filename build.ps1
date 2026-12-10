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
# Disk clean-up, task 5 (10/12/2026): reminders that never fail the build; an error of a check is a
# warning line. The "Build ... OK" line stays the last one.
try {
    $pwsh = Get-Command pwsh -ErrorAction SilentlyContinue
    if (-not $pwsh) { "WARNING: PowerShell 7 (pwsh) not found: the UNREGISTERED check did not run" }
    else {
        $quick = @(& $pwsh.Source -NoProfile -File (Join-Path $root "tools\housekeeping.ps1") -Quick 2>&1)
        if ($LASTEXITCODE -ne 0) { "WARNING: tools\housekeeping.ps1 -Quick ended with $LASTEXITCODE" + $(if ($quick) { ": $($quick -join ' ')" }) }
        else { foreach ($item in $quick) { if ("$item".Trim()) { "UNREGISTERED: $item" } } }
    }
} catch { "WARNING: the UNREGISTERED check failed: $($_.Exception.Message)" }
try {
    $last = Join-Path $root "local\housekeeping-last.txt"
    if (-not (Test-Path -LiteralPath $last)) { "WARNING: local\housekeeping-last.txt is missing: run .\tools\housekeeping.ps1 (report only)" }
    elseif (((Get-Date) - (Get-Item -LiteralPath $last).LastWriteTime).TotalDays -gt 7) {
        "WARNING: the last housekeeping report is older than 7 days ($((Get-Item -LiteralPath $last).LastWriteTime.ToString('yyyy-MM-dd'))): run .\tools\housekeeping.ps1 (report only)"
    }
} catch { "WARNING: the housekeeping date check failed: $($_.Exception.Message)" }
try {
    $judge = Join-Path $root "local\handoff\judge"
    $verdict = if (Test-Path -LiteralPath $judge) { Get-ChildItem -LiteralPath $judge -File -Recurse | Where-Object Name -ne 'BRIEF.md' | Sort-Object LastWriteTime | Select-Object -Last 1 }
    if ($verdict) {
        $since = $verdict.LastWriteTime.ToString('yyyy-MM-ddTHH:mm:ssK')
        # Commits on dev after the newest verdict that change something besides .md files.
        $lines = @(git -C $root log dev "--since=$since" --format=">%H" --name-only 2>$null)
        if ($LASTEXITCODE -ne 0) { throw "git log ended with $LASTEXITCODE" }
        $count = 0; $other = $false; $open = $false
        foreach ($l in $lines + @(">")) {
            if ($l.StartsWith(">")) { if ($open -and $other) { $count++ }; $open = $true; $other = $false }
            elseif ($l.Trim() -and -not $l.Trim().EndsWith(".md", [StringComparison]::OrdinalIgnoreCase)) { $other = $true }
        }
        if ($count -gt 0) { "JUDGE: $count commits since the last verdict ($($verdict.LastWriteTime.ToString('yyyy-MM-dd HH:mm')))" }
    }
} catch { "WARNING: the judge check failed: $($_.Exception.Message)" }
# The notes checker (AGENTS.md rule 8; the long-wait lines are its part f) and the owner's page.
try {
    $pwshNotes = Get-Command pwsh -ErrorAction SilentlyContinue
    if ($pwshNotes) {
        & $pwshNotes.Source -NoProfile -File (Join-Path $root "tools\notes-check.ps1")
        $page = @(& $pwshNotes.Source -NoProfile -File (Join-Path $root "tools\owner-page.ps1") 2>&1)
        if ($LASTEXITCODE -ne 0) { "WARNING: tools\owner-page.ps1 ended with ${LASTEXITCODE}: $($page -join ' ')" }
    } else { "WARNING: PowerShell 7 (pwsh) not found: the notes check and the owner's page did not run" }
} catch { "WARNING: the notes check failed: $($_.Exception.Message)" }
"Build '$Config' OK in $seconds s$note`: $build\ssn.exe"
