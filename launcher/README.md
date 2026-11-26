# Second Son launcher

A small Windows launcher (C# / WPF, .NET 8) for the port: a Home page with Play, and a few settings.
It is the way to play without a command line.

## What it does

- **Play** starts `ssn.exe` with no console window, with the choices below as arguments. It never edits `local\ssn.cfg`.
- **Screen and picture:** which monitor, full screen or a window, DLSS (off, Quality, Balanced, Performance), sharpness, a frame limit, the frames-a-second number in the corner, sound on or off.
- **Game and saves:** the game's folder and its update's (checked: `eboot.bin`, the right game, update 1.07, files that are not empty), a zip of the saves before each Play (the last 10), the saves folder.
- **Sessions and reports:** each time the game is played, a folder in `local\logs\sessions\<date time>` gets the port's log, the marks made with F8 in the game (`moment-<frame>.txt`, the game's state; `moment-<frame>-drawn.txt`, what that frame drew and what it could not draw as the game asked; `moment-<frame>-p0.png` to `p7.png`, the pictures of that frame and the seven after it; `moment-<frame>-draws.txt`, every draw of that frame; and what came before the mark: `-before.zip` with the 240 small pictures of the frames before it, `-sound.wav` with the last thirty seconds, `-input.txt` with the controller, `-save.zip` with the saves at that moment), `session.txt` (length, exit code, error lines, the count of health warnings and the last line of health totals, the arguments) and, if the player writes it when the game closes, `what-i-saw.txt`. The last 30 sessions are kept.
- English and Brazilian Portuguese.

## Where things are

| Path | What |
|---|---|
| `local\play\SecondSon.exe` | The launcher. |
| `local\play\ssn.exe`, `ssn_dlss.dll` | The copy of the port it starts: a tested build, refreshed only by `publish.ps1`. A build in progress in `build\` never changes the game under the player. |
| `local\launcher.json` | The player's choices. |
| `local\logs\play\ssn.log` | The log of the session in progress. |
| `local\logs\sessions\` | The kept sessions. |
| `local\user\save-backups\` | The zips of the saves. |

## Build

Needs the .NET 8 SDK. From the repository's root:

```powershell
.\launcher\publish.ps1                 # the launcher and a fresh copy of the port from build\RelWithDebInfo
.\launcher\publish.ps1 -LauncherOnly   # only the launcher
.\launcher\shot.ps1                    # pictures of its screens (its own window, on screen 2), into out\launcher
.\launcher\shot.ps1 -Play              # also presses Play, lets the game run, closes it
```

The exe needs the .NET 8 Desktop Runtime on the PC that runs it. For development,
`SECONDSON_LAUNCHER_ROOT` points the launcher at another project folder and
`SECONDSON_LAUNCHER_AT=left,top` opens its window at that place.
