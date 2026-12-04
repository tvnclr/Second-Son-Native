# Checks Core\SaveProfiles.cs (the saves page: start from zero, stored playthroughs) without opening the
# launcher: builds it, loads its assembly and runs SaveProfiles on fake saves in out\save-profiles-test
# (never local\user). The Recycle Bin is replaced by a move into out\save-profiles-test\deleted.
#   .\launcher\test-save-profiles.ps1 [-NoBuild]
# Ends with "PASS" (exit 0) or "FAIL" and the failed checks (exit 1).
param([switch]$NoBuild)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot

if (-not $NoBuild) {
    dotnet build (Join-Path $root "launcher\SecondSonLauncher") -c Release -v q -nologo | Out-Host
    if ($LASTEXITCODE -ne 0) { Write-Host "FAIL: the launcher did not build"; exit 1 }
}
$dll = Join-Path $root "launcher\SecondSonLauncher\bin\Release\net8.0-windows\SecondSon.dll"
Add-Type -Path $dll

$test = Join-Path $root "out\save-profiles-test"
# Only ever this folder: never the player's saves in local\.
if (-not $test.StartsWith((Join-Path $root "out\"), [StringComparison]::OrdinalIgnoreCase)) { throw "test folder outside out\" }
if (Test-Path -LiteralPath $test) { Remove-Item -LiteralPath $test -Recurse -Force }
$user = Join-Path $test "user"
$script:deleted = Join-Path $test "deleted"
New-Item -ItemType Directory -Force $script:deleted | Out-Null
$id = "CUSA00223"
$P = [SecondSonLauncher.Core.SaveProfiles]
$savedata = $P::SavesDir($user, $id)

$script:failed = @()
$script:checks = 0
function Test-That([string]$what, [bool]$ok) {
    $script:checks++
    if ($ok) { Write-Host "  ok    $what" } else { Write-Host "  FAIL  $what"; $script:failed += $what }
}

# A save's sce_sys\param.sfo in the PS4's PSF format: header (magic, version 1.1, key table, data
# table, count), 16 bytes per value (key offset u16, format u16 0x0204 = text, length used, length
# kept, data offset), the keys, the data.
function New-Psf([string]$path, [System.Collections.Specialized.OrderedDictionary]$values) {
    $keys = [System.IO.MemoryStream]::new(); $data = [System.IO.MemoryStream]::new()
    $entries = [System.IO.MemoryStream]::new(); $e = [System.IO.BinaryWriter]::new($entries)
    foreach ($k in $values.Keys) {
        $kb = [Text.Encoding]::ASCII.GetBytes($k + "`0"); $vb = [Text.Encoding]::UTF8.GetBytes($values[$k] + "`0")
        $kept = [Math]::Max(128, $vb.Length)
        $e.Write([uint16]$keys.Length); $e.Write([uint16]0x0204); $e.Write([uint32]$vb.Length); $e.Write([uint32]$kept)
        $e.Write([uint32]$data.Length)
        $keys.Write($kb, 0, $kb.Length)
        $pad = [byte[]]::new($kept); [Array]::Copy($vb, $pad, $vb.Length); $data.Write($pad, 0, $kept)
    }
    while ($keys.Length % 4) { $keys.WriteByte(0) }
    $out = [System.IO.MemoryStream]::new(); $w = [System.IO.BinaryWriter]::new($out)
    $keyTable = 20 + $entries.Length
    $w.Write([uint32]0x46535000); $w.Write([uint32]0x101); $w.Write([uint32]$keyTable)
    $w.Write([uint32]($keyTable + $keys.Length)); $w.Write([uint32]$values.Count)
    $w.Write($entries.ToArray()); $w.Write($keys.ToArray()); $w.Write($data.ToArray())
    [IO.File]::WriteAllBytes($path, $out.ToArray())
}

# One fake save: sce_sys\param.sfo, sce_sys\icon0.png and dis.dat, every file dated $when.
function New-Save([string]$dir, [string]$name, [string]$subtitle, [datetime]$when) {
    $save = Join-Path $dir $name
    New-Item -ItemType Directory -Force (Join-Path $save "sce_sys") | Out-Null
    $values = [ordered]@{ MAINTITLE = "inFAMOUS Second Son™"; SUBTITLE = $subtitle; DETAIL = ""; SAVEDATA_DIRECTORY = $name }
    New-Psf (Join-Path $save "sce_sys\param.sfo") $values
    [IO.File]::WriteAllBytes((Join-Path $save "sce_sys\icon0.png"), [byte[]](1, 2, 3))
    [IO.File]::WriteAllBytes((Join-Path $save "dis.dat"), [byte[]]::new(4096))
    Get-ChildItem -LiteralPath $save -Recurse -File | ForEach-Object { $_.LastWriteTime = $when }
}

# Every file's date under a folder, by its path inside it.
function Get-Dates([string]$dir) {
    $dates = @{}
    Get-ChildItem -LiteralPath $dir -Recurse -File | ForEach-Object { $dates[$_.FullName.Substring($dir.Length)] = $_.LastWriteTimeUtc }
    return $dates
}
function Test-SameDates([hashtable]$a, [hashtable]$b) {
    if ($a.Count -ne $b.Count) { return $false }
    foreach ($k in $a.Keys) { if (-not $b.ContainsKey($k) -or $b[$k] -ne $a[$k]) { return $false } }
    return $true
}

$recycle = [Action[string]] {
    param($path)
    $to = Join-Path $script:deleted ((Split-Path $path -Leaf) + "-" + [guid]::NewGuid().ToString("N").Substring(0, 6))
    [IO.Directory]::Move($path, $to)
}

function Get-Inner($err) { if ($err.Exception.InnerException) { $err.Exception.InnerException } else { $err.Exception } }

# ---------------------------------------------------------------- the fake saves
$base = Get-Date "2026-11-20 10:00"
$story = @{
    infamousssAuto0 = "Seattle (Hero, Expert) - 15%"; infamousssAuto1 = "Seattle (Hero, Expert) - 14%"
    infamousssUser0 = "The Curdun Cay (Hero) - 2%"; infamousssUser1 = "Salmon Bay - 5%"; infamousssUser2 = "Downtown - 8%"
    infamousssUser3 = "Bad: name / with * stars - 9%"; infamousssUser4 = "The Big Challenge (Hero, Expert) - 16%"
}
$order = "infamousssUser0", "infamousssUser1", "infamousssUser2", "infamousssUser3", "infamousssAuto1", "infamousssAuto0", "infamousssUser4"
for ($i = 0; $i -lt $order.Count; $i++) { New-Save $savedata $order[$i] $story[$order[$i]] $base.AddHours($i) }
$original = Get-Dates $savedata

Write-Host "Reading"
$saves = $P::ListSaves($user, $id)
Test-That "7 saves listed" ($saves.Count -eq 7)
Test-That "newest first: infamousssUser4" ($saves[0].Name -eq "infamousssUser4")
Test-That "oldest last: infamousssUser0" ($saves[6].Name -eq "infamousssUser0")
Test-That "subtitle read from param.sfo" ($saves[0].Subtitle -eq "The Big Challenge (Hero, Expert) - 16%")
Test-That "title read from param.sfo" ($saves[0].Title -eq "inFAMOUS Second Son™")
Test-That "date = newest file date" ($saves[0].Written -eq $base.AddHours(6))
$auto1 = $saves | Where-Object Name -eq "infamousssAuto1"
Test-That "automatic save 2 recognised" ($auto1.Automatic -and $auto1.Slot -eq 2)
Test-That "manual slot 5 recognised" ((-not $saves[0].Automatic) -and $saves[0].Slot -eq 5)
$default = $P::DefaultName($saves, (Get-Date "2026-12-04 15:30"))
Test-That "default name = date + newest subtitle ($default)" ($default -eq "2026-12-04 15.30 - The Big Challenge (Hero, Expert) - 16%")
$badFirst = [System.Collections.Generic.List[SecondSonLauncher.Core.SaveInfo]]::new()
$badFirst.Add(($saves | Where-Object Name -eq "infamousssUser3"))
Test-That "default name drops a subtitle unfit for a folder" ($P::DefaultName($badFirst, (Get-Date "2026-12-04 15:30")) -eq "2026-12-04 15.30")
Test-That "CleanName refuses a colon" ($P::CleanName("bad:name") -eq "")
Test-That "CleanName refuses '..'" ($P::CleanName("..") -eq "")

Write-Host "Store (start a new game)"
$stored = $P::Store($user, $id, "Run A", (Get-Date))
Test-That "stored as 'Run A'" ($stored -eq "Run A")
Test-That "savedata empty afterwards" (@(Get-ChildItem -LiteralPath $savedata -Force).Count -eq 0)
$runA = Join-Path $P::ProfilesDir($user, $id) "Run A"
Test-That "7 saves in the stored playthrough" (@(Get-ChildItem -LiteralPath $runA -Directory).Count -eq 7)
Test-That "file dates kept by the store" (Test-SameDates $original (Get-Dates $runA))
Test-That "storing nothing returns null" ($null -eq $P::Store($user, $id, "Empty", (Get-Date)))
$list = $P::ListStored($user, $id)
Test-That "one stored playthrough listed, its newest save's subtitle" ($list.Count -eq 1 -and $list[0].Newest.Subtitle -eq $story.infamousssUser4)

Write-Host "Switch back"
New-Save $savedata "infamousssAuto0" "Prologue - 0%" $base.AddDays(3)
New-Save $savedata "infamousssUser0" "Prologue - 1%" $base.AddDays(3).AddHours(1)
$newGame = Get-Dates $savedata
$storedCurrent = $P::SwitchTo($user, $id, "Run A", (Get-Date "2026-12-04 16:00"))
Test-That "the current saves were stored first ($storedCurrent)" ($storedCurrent -eq "2026-12-04 16.00 - Prologue - 1%")
Test-That "the 7 saves are back with their dates" (Test-SameDates $original (Get-Dates $savedata))
Test-That "'Run A' folder removed once empty" (-not (Test-Path -LiteralPath $runA))
$newGameDir = Join-Path $P::ProfilesDir($user, $id) $storedCurrent
Test-That "the new game's saves kept with their dates" (Test-SameDates $newGame (Get-Dates $newGameDir))
Test-That "the newest save is again infamousssUser4" ($P::ListSaves($user, $id)[0].Name -eq "infamousssUser4")
try { $P::SwitchTo($user, $id, "No such run", (Get-Date)) | Out-Null; Test-That "switch to a missing playthrough refused" $false }
catch { Test-That "switch to a missing playthrough refused, nothing moved" ((Get-Inner $_) -is [IO.DirectoryNotFoundException] -and (Test-SameDates $original (Get-Dates $savedata))) }

Write-Host "Rename"
$renamed = $P::Rename($user, $id, $storedCurrent, "Second run")
Test-That "renamed to 'Second run'" ($renamed -eq "Second run" -and (Test-Path -LiteralPath (Join-Path $P::ProfilesDir($user, $id) "Second run")))
Test-That "dates kept by the rename" (Test-SameDates $newGame (Get-Dates (Join-Path $P::ProfilesDir($user, $id) "Second run")))
try { $P::Rename($user, $id, "Second run", "bad:name") | Out-Null; Test-That "a bad name refused" $false }
catch { Test-That "a bad name refused" ((Get-Inner $_) -is [ArgumentException]) }
Test-That "only a change of case keeps the folder" ($P::Rename($user, $id, "Second run", "Second Run") -eq "Second Run")

Write-Host "Names taken"
$again1 = $P::Store($user, $id, "Twice", (Get-Date)) # the originals
New-Save $savedata "infamousssUser0" "Again - 1%" $base.AddDays(4)
$again2 = $P::Store($user, $id, "Twice", (Get-Date)) # one new save, under the same name
Test-That "same name twice gives 'Twice (2)'" ($again1 -eq "Twice" -and $again2 -eq "Twice (2)")
$P::SwitchTo($user, $id, "Twice", (Get-Date)) | Out-Null
Test-That "the originals are current again" (Test-SameDates $original (Get-Dates $savedata))

Write-Host "Delete (Recycle Bin stand-in)"
$P::DeleteSave($user, $id, "infamousssUser1", $recycle)
Test-That "one save deleted" (-not (Test-Path -LiteralPath (Join-Path $savedata "infamousssUser1")) -and @(Get-ChildItem -LiteralPath $savedata -Directory).Count -eq 6)
Test-That "it went to the stand-in bin" (@(Get-ChildItem -LiteralPath $script:deleted -Directory -Filter "infamousssUser1-*").Count -eq 1)
try { $P::DeleteSave($user, $id, "..\..\x", $recycle); Test-That "a path as a save name refused" $false }
catch { Test-That "a path as a save name refused" ((Get-Inner $_) -is [ArgumentException]) }
$P::DeleteStored($user, $id, "Second Run", $recycle)
Test-That "stored playthrough deleted" (-not (Test-Path -LiteralPath (Join-Path $P::ProfilesDir($user, $id) "Second Run")))
Test-That "delete all says it deleted" ($P::DeleteAll($user, $id, $recycle))
Test-That "savedata exists and is empty after delete all" ((Test-Path -LiteralPath $savedata) -and @(Get-ChildItem -LiteralPath $savedata -Force).Count -eq 0)
Test-That "delete all on nothing says so" (-not $P::DeleteAll($user, $id, $recycle))
Test-That "the whole savedata folder went to the stand-in bin" (@(Get-ChildItem -LiteralPath $script:deleted -Directory -Filter "$id-*").Count -eq 1)

Write-Host ""
if ($script:failed.Count -eq 0) { Write-Host "$($script:checks) checks: PASS"; exit 0 }
Write-Host "$($script:checks) checks, $($script:failed.Count) failed: FAIL"
$script:failed | ForEach-Object { Write-Host "  - $_" }
exit 1
