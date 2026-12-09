# SPDX-License-Identifier: GPL-3.0-or-later
# The disk budget of a test run (AGENTS.md rule 5). Reads the "disk:" line the port writes at
# shutdown (src\gpu\renderer.cpp, LogReport) and ends with exit code 9 and "DISK BUDGET EXCEEDED"
# when the caches wrote more than 64 MiB in the run without the log saying that the driver
# cache's base was written, or the bundle of translations made, in that same run. Those two are
# the only large cache writes there are (a first start, a new translator, 256 more programs
# prepared than the base's); anything else that large is a defect: until 09/12/2026 one
# 100-second test wrote 7.9 GB of caches (CHANGELOG).
# Every script of tools\ that starts ssn.exe calls this on the run's log.
# 64 MiB is the owner's number (09/12/2026): not to be changed without his word.
#   .\tools\disk_budget.ps1 -Log out\city.log
param([Parameter(Mandatory = $true)][string]$Log)
$most = 64
if (-not (Test-Path -LiteralPath $Log)) { "disk: no log $Log"; exit 0 }
$pattern = 'disk: (\d+) MiB written by the process since it started; driver cache: ([\d.]+) MiB in (\d+) write\(s\), ' +
           'base written in this run: (yes|no); bundle: ([\d.]+) MiB in (\d+) write\(s\), created in this run: (yes|no)'
$line = Select-String -LiteralPath $Log -Pattern $pattern | Select-Object -Last 1
if (-not $line) {
    "disk: no disk: line in $Log (the run did not end by itself, or the build is older than 09/12/2026)"
    exit 0
}
$g = $line.Matches[0].Groups
$driver = [double]$g[2].Value
$bundle = [double]$g[5].Value
$unexplained = 0.0
if ($g[4].Value -eq 'no') { $unexplained += $driver }
if ($g[7].Value -eq 'no') { $unexplained += $bundle }
$text = "disk: process $($g[1].Value) MiB; driver cache $driver MiB in $($g[3].Value) write(s), base written: $($g[4].Value); " +
        "bundle $bundle MiB in $($g[6].Value) write(s), created: $($g[7].Value)"
if ($unexplained -gt $most) {
    "DISK BUDGET EXCEEDED: the caches wrote $unexplained MiB (the most is $most) with no base written and no bundle made in this run | $text | $Log"
    exit 9
}
$text
exit 0
