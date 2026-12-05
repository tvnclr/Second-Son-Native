# Download packages and releases

How the port reaches a player who is not the developer. Written on 05/12/2026.

## The two packages

`.\tools\package.ps1 -Version <x.y.z>` makes, from the tested build in `build\RelWithDebInfo`:

| File (in `out\release`) | Edition | What differs |
|---|---|---|
| `SecondSon-<version>-win64.zip` | `release` | Only plays: no F8 marks, no recorded inputs, no question after playing, no report button. |
| `SecondSon-<version>-win64-testers.zip` | `testers` | Everything the developer's own copy has: F8 marks (`--moment_report=1`), the input tape (`--input_record`), the "what did you see" box, and **Create report**. |

The programs in the two are the same. `edition.txt` beside the launcher tells them apart (`AppPaths.Edition`; no such file, as in the developer's `local\play`, means testers).

A package holds: `SecondSon.exe` (the launcher, with .NET inside it: nothing to install), `ssn.exe`, the optional bridges (`ssn_dlss.dll`, `ssn_fsr.dll`, `ssn_dlssg.dll`), AMD's signed FSR runtime (three DLLs of FSR SDK 2.4.0, about 70 MB, under AMD's own licence: binary form only, with the notice in `licenses\AMD-FSR-SDK-license.md`), Streamline (MIT), Microsoft's C++ runtime DLLs (app-local), `assets\`, `licenses\`, `README.txt` and `LEIAME.txt` (`docs\package\`), `edition.txt`, `version.txt`. Nothing of the game.

## It runs from any folder

A copy inside the project finds the project folder by going up to `AGENTS.md` and `src\`. A package has no project above it, so:

- `ssn.exe` (`FindRoot` in `src\core\config.cpp`) takes its own folder as the root;
- the launcher (`AppPaths.Packaged`) takes its own folder as the root and expects `ssn.exe` beside it;
- both keep everything they write in `local\` there (`local\user` saves, `local\logs`, `local\cache`, `local\launcher.json`, `local\reports`).

The player may keep the saves elsewhere (first-start step 2 or Settings > Game and saves): `LauncherSettings.SavesFolder`, handed to the port as `--user_dir`. Saves already in the old folder are left there, never moved or deleted.

## NVIDIA's files

`-Nvidia` adds `nvngx_dlss.dll` (from `local\dlss`), `nvngx_dlssg.dll` and `NvLowLatencyVk.dll`, which are under NVIDIA's own licences. Used on 05/12/2026 for a private release among the owner's friends. **Before the repository or a release becomes public, read NVIDIA's redistribution terms for these three files** and either meet them (notices, attribution) or build without `-Nvidia`: the port then runs with FSR, and a player with an RTX card can add the files by hand.

## A tester's report

**Create report** (Settings > Sessions and reports; `Core\Reports.cs`) packs the last kept session into `local\reports\SecondSon-report-<date_time>.zip`: the port's log, the F8 marks (pictures, the two seconds before, the save, the inputs, the sound), the input tape, `what-i-saw.txt`, and `report.txt` (the port's version line, the edition, Windows, processor threads, memory). About 21 MB with one mark. The tester sends that one file; the developer unpacks it next to the owner's sessions and reads it the same way.

Planned: an upload from the launcher to a receive-only address of the owner's (no key inside the package), so the tester presses one button instead of sending a file.

## The check before a release

1. `.\build.ps1`, the usual tests of the change.
2. `.\tools\package.ps1 -Version <x.y.z>`.
3. Unpack the testers' zip into an empty folder outside the project and run `.\launcher\shot.ps1 -Exe "<folder>\Second Son\SecondSon.exe" -Packaged` (the first-start steps, pictured), then with a `local\launcher.json` there holding `"SetupDone": false`, a game folder and `"Display": 2`: `-Packaged -Finish -Play -Seconds 420`, and once more with `-Play -Seconds 110 -Report` and `"ExtraArguments": "--moment_at=75"` for a mark and a report.
4. The session's `session.txt` must say exit code 0 and 0 error lines, and the log must name the package's own `assets\` and `local\`.

Done on 05/12/2026 with version 0.1.0: the EU copy for 7 minutes (first start: prepared in 24 s) and the US copy with one mark and a report, both exit code 0, 0 error lines.
