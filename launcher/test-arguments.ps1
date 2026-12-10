# Checks what the launcher hands the port for each kind of copy (Core\GameRunner.cs: F8 marks, the
# replay recording of a mark, the input tape), without opening the launcher or the game. It builds
# the launcher, then loads its assembly in three child processes, each told that it sits in another
# folder (AppContext's base directory, which AppPaths reads):
#   a package unpacked outside the project with edition.txt "testers", one with "release", and the
#   developer's copy inside the project (no edition.txt).
#   .\launcher\test-arguments.ps1 [-NoBuild]
# Ends with "PASS" (exit 0) or "FAIL" and the failed checks (exit 1).
param([switch]$NoBuild, [string]$Base = "")
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$bin = Join-Path $root "launcher\SecondSonLauncher\bin\Release\net8.0-windows"
$dll = Join-Path $bin "SecondSon.dll"

if ($Base -ne "") {
    # A child: say where this copy sits before AppPaths is first touched, then print what it decides.
    [AppContext]::SetData("APP_CONTEXT_BASE_DIRECTORY", $Base.TrimEnd('\') + "\")
    Remove-Item Env:SECONDSON_LAUNCHER_ROOT -ErrorAction SilentlyContinue
    Add-Type -Path $dll
    $settings = [SecondSonLauncher.Core.LauncherSettings]::new()
    $game = [SecondSonLauncher.Core.GameChoice]::new($null, $null, $null, $null, $null)
    "packaged " + [SecondSonLauncher.Core.AppPaths]::Packaged
    "edition " + [SecondSonLauncher.Core.AppPaths]::Edition
    foreach ($a in [SecondSonLauncher.Core.GameRunner]::Arguments($settings, $game)) { "arg " + $a }
    exit 0
}

if (-not $NoBuild) {
    dotnet build (Join-Path $root "launcher\SecondSonLauncher") -c Release -v q -nologo | Out-Host
    if ($LASTEXITCODE -ne 0) { Write-Host "FAIL: the launcher did not build"; exit 1 }
}

# The two packages: folders outside the project, so that no AGENTS.md is above them.
$temp = Join-Path ([IO.Path]::GetTempPath()) ("ssn-launcher-arguments-" + $PID)
if (-not $temp.StartsWith([IO.Path]::GetTempPath(), [StringComparison]::OrdinalIgnoreCase)) { throw "test folder outside the temp folder" }
foreach ($edition in "testers", "release") {
    New-Item -ItemType Directory -Force (Join-Path $temp $edition) | Out-Null
    [IO.File]::WriteAllText((Join-Path $temp "$edition\edition.txt"), "$edition`n")
}

$script:failed = @()
$script:checks = 0
function Test-That([string]$what, [bool]$ok) {
    $script:checks++
    if ($ok) { Write-Host "  ok    $what" } else { Write-Host "  FAIL  $what"; $script:failed += $what }
}
function Get-Copy([string]$folder) {
    $shell = (Get-Process -Id $PID).Path
    $lines = & $shell -NoProfile -File $PSCommandPath -Base $folder
    if ($LASTEXITCODE -ne 0) { throw "the child for $folder ended with $LASTEXITCODE" }
    [pscustomobject]@{
        Packaged = ($lines -contains "packaged True")
        Edition  = (($lines | Where-Object { $_ -like "edition *" }) -replace '^edition ', '')
        Args     = @($lines | Where-Object { $_ -like "arg *" } | ForEach-Object { $_.Substring(4) })
    }
}
function Test-Has($copy, [string]$start) { @($copy.Args | Where-Object { $_.StartsWith($start) }).Count -gt 0 }

try {
    Write-Host "A testers' package (downloaded):"
    $t = Get-Copy (Join-Path $temp "testers")
    Test-That "it is a package of the testers' edition" ($t.Packaged -and $t.Edition -eq "testers")
    Test-That "F8 marks are on (--moment_report=1)" ($t.Args -contains "--moment_report=1")
    Test-That "the replay recording of a mark is off (--moment_replay=0)" ($t.Args -contains "--moment_replay=0")
    Test-That "the input tape is kept (--input_record)" (Test-Has $t "--input_record=")

    Write-Host "A release package (downloaded):"
    $r = Get-Copy (Join-Path $temp "release")
    Test-That "it is a package of the release edition" ($r.Packaged -and $r.Edition -eq "release")
    Test-That "no F8 marks (no --moment_report)" (-not (Test-Has $r "--moment_report"))
    Test-That "nothing about the replay recording (no --moment_replay)" (-not (Test-Has $r "--moment_replay"))
    Test-That "no input tape (no --input_record)" (-not (Test-Has $r "--input_record"))

    Write-Host "The developer's copy (inside the project):"
    $d = Get-Copy $bin
    Test-That "it is inside the project, as testers" ((-not $d.Packaged) -and $d.Edition -eq "testers")
    Test-That "F8 marks are on (--moment_report=1)" ($d.Args -contains "--moment_report=1")
    Test-That "the replay recording stays the port's default, on (no --moment_replay)" (-not (Test-Has $d "--moment_replay"))
    Test-That "the input tape is kept (--input_record)" (Test-Has $d "--input_record=")
}
finally {
    Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
}

if ($script:failed.Count -eq 0) { Write-Host "PASS ($script:checks checks)"; exit 0 }
Write-Host "FAIL: $($script:failed.Count) of $script:checks checks"
$script:failed | ForEach-Object { Write-Host "  - $_" }
exit 1
