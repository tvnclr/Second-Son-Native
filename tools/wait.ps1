# SPDX-License-Identifier: GPL-3.0-or-later
# The one way a script of tools\ waits for something (the owner, 10/12/2026: twice that day a session
# sat about 10 minutes waiting for something that was not going to happen). Dot-source it:
#   . (Join-Path $PSScriptRoot "wait.ps1")          (from tools\; from a subfolder: "..\wait.ps1")
#   $window = Wait-For "the update offer" { Find-Button $id "Update" } -Seconds 30
# - The ceiling is required in practice: 60 seconds unless -Seconds says otherwise. Set it to the step's
#   normal time plus a short margin; a really long wait (the guard, a build) says its expected time in
#   -What ("the guard, about 17 minutes").
# - Every 15 seconds it prints what it is waiting for and for how long.
# - Past the ceiling it prints "TIMEOUT waiting for <what>", runs -OnTimeout (to show a log, say) and
#   throws: the script ends with an error. It never goes on silently.
# - $Done is called every -PollMs; the first result that is not $null, $false, 0 or "" ends the wait
#   and is returned.

function Wait-For {
    param([Parameter(Mandatory)][string]$What, [Parameter(Mandatory)][scriptblock]$Done, [int]$Seconds = 60,
          [int]$PollMs = 500, [scriptblock]$OnTimeout = $null)
    $start = Get-Date
    $next = 15
    while ($true) {
        $result = & $Done
        if ($result) { return $result }
        $spent = ((Get-Date) - $start).TotalSeconds
        if ($spent -ge $Seconds) {
            Write-Host ("TIMEOUT waiting for {0} ({1} s)" -f $What, $Seconds)
            if ($OnTimeout) { & $OnTimeout }
            throw "TIMEOUT waiting for $What ($Seconds s)"
        }
        if ($spent -ge $next) {
            Write-Host ("waiting for {0}: {1:N0} s of {2} s" -f $What, $spent, $Seconds)
            $next += 15
        }
        Start-Sleep -Milliseconds $PollMs
    }
}
