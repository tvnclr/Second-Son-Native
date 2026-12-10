# SPDX-License-Identifier: GPL-3.0-or-later
# The arguments that make a test run use the US copy of the game (CUSA00223: Brazilian Portuguese
# text, English voices, its add-ons). The folders are the ones the launcher has
# (local\launcher.json: GameFolder, PatchFolder, Copies.CUSA00223.DlcFolder) when it is set to a
# US copy, so the tests follow the owner when he moves his copy; else the place it first had.
#   $us = & .\tools\us_copy.ps1      # then: -A ($us + @('--display=2', ...))
$root = Split-Path -Parent $PSScriptRoot
$game = 'C:\PS4 Dumps\CUSA00223-app'
$patch = 'C:\PS4 Dumps\CUSA00223-patch'
$dlc = 'C:\PS4 Dumps\inFAMOUS_Second_DLC'
try {
    $settings = Get-Content -LiteralPath (Join-Path $root 'local\launcher.json') -Raw -ErrorAction Stop | ConvertFrom-Json
    if ("$($settings.GameFolder)" -match 'CUSA00223') {
        $game = $settings.GameFolder
        if ($settings.PatchFolder) { $patch = $settings.PatchFolder }
        $kept = $settings.Copies.CUSA00223.DlcFolder
        if ($kept) { $dlc = $kept }
    }
} catch { }
@("--game_base_dir=`"$game`"", "--game_patch_dir=`"$patch`"", '--game_language=17', '--game_voice_language=1',
  "--dlc_dir=`"$dlc`"")
