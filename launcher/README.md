# Second Son launcher

A small Windows launcher (C# / WPF, .NET 8) for the port: a Home page with Play, and a few settings.
It is the way to play without a command line.

## What it does

- **Play** starts `ssn.exe` with no console window, with the choices below as arguments. It never edits `local\ssn.cfg`.
- **Home:** under Play, one line with what the game starts with (copy and update, upscaler and mode,
  frame limit, full screen or window, monitor) and small facts with a coloured dot: saves found or none
  for this copy, the game copy checked or not (yellow when checked with a warning), and the graphics card
  of the last session (its log's `graphics card:` line; nothing before the first session). The line at the
  bottom names F1 (controls and speeds), F8 (mark a moment) and Alt+F4.
- **First-start setup:** three steps over the whole window, each skippable (Next, Back, Skip setup):
  the game folder and the update folder (Choose, Open folder, the same check as Settings), the graphics
  card, and the picture basics (full screen, monitor, upscaler and its mode, frame limit). It shows only
  when there was no `local\launcher.json` yet (`SetupDone` false) and no game folder is chosen; a
  `launcher.json` written before the setup existed counts as done (`SetupDone` missing reads as true).
  Finish or Skip writes `SetupDone: true`.
- **Language** button (globe) at the bottom of the left rail, on every page: it opens Settings > Launcher,
  where the language is chosen; it changes the next time the launcher opens.
- **Check for updates** (Settings > Launcher; only in a package that knows where the update list is,
  `update-service.txt`): looks at the list at once and offers the newer version, even one the player
  ignored before (the offer when the launcher opens still skips an ignored version); otherwise it says
  "You have the newest version (x.y.z)" or that the list could not be read. Test off the air:
  `tools\report-service\update-button-test.ps1`.
- **Screen and picture:** the port's settings a player may want, in groups, each with a line of explanation:
  - *Display:* which monitor, the graphics card (`gpu_name`, below), full screen or a window, the window's title bar (`window_theme`: follow Windows, dark, light), brightness (`video_gamma_override`: 0.8, 0.9, 1.1 or 1.2; the game's own by default).
  - *Image quality:* the upscaler (DLSS, FSR or off: `--dlss=<mode>`, `--fsr=<mode>` or `--upscaler=off`; FSR also takes over when DLSS cannot start), its mode (Quality, Balanced, Performance, Ultra performance), its model (`dlss_preset`: automatic, K, J, M, L, E, F), steady far lights (`dlss_steady_bloom=0` when off), the game's FXAA before DLSS (`dlss_skip_fxaa=0` when on), the scene's size without DLSS (`render_scene_height`: 900, 720 or 540), the background blur as on the PS4 (`dof_ps4_step`), sharpness.
  - *Performance:* frame generation (`frame_generation`, Off, AMD FSR or NVIDIA DLSS), the FSR version (`fsr_version`: automatic, FSR 4, FSR 3.1), the game frame limit (`vblank_hz`), waiting for the monitor (`gpu_present_wait`), preparing the graphics before the game starts (`gpu_prepare_at_start`). Frame generation requires DLSS or FSR upscaling and both `ssn_fsr.dll` and `amd_fidelityfx_vk.dll` beside `ssn.exe`. The launcher greys out the choice when either requirement is missing and keeps the saved choice for when the requirements are met again. With frame generation active, a game limit of 72 FPS targets 144 displayed frames per second.
  - *Interface:* the frames-a-second number in the corner, the button pictures (`icon_family`: automatic, keyboard, Xbox, PlayStation).
  - *Mouse:* the camera's up/down and left/right inverted (`mouse_camera_flip_y`, `mouse_camera_flip_x`); speeds and keys are in the game's F1 window.
  - *Sound:* sound on or off, the controller speaker's volume in the PC (`pad_speaker_volume`).

  *Graphics card:* "Automatic (recommended)" and every card Windows lists (asked through DXGI,
  part of Windows; its software adapter left out). A card other than Automatic is passed as
  `--gpu_name=<name>` (one argument, spaces and all); the port takes the first Vulkan card whose name
  holds that text, upper or lower case alike, and when none does it writes a warning in its log and
  chooses as before (a separate card before one built into the processor). A chosen card that is gone
  stays in the list, marked "(not found now)".

  The DLSS-only rows are greyed out with DLSS off, the scene's size with DLSS on (DLSS's mode sets it). The settings added on 28/11/2026 are passed only when they differ from the port's default, so a choice left alone never overrides `local\ssn.cfg`.
- **Game and saves:** the game's folder and its update's, checked: `eboot.bin`, the right game, update 1.07 (an error when it is missing, is another version or is the other copy's), files that are not empty.
  - **The copy:** the launcher works the same with the EU copy (CUSA00004) and the US copy (CUSA00223). It reads the copy from the game's `sce_sys\param.sfo` (title id; the update's version from its own) and shows it, e.g. "inFAMOUS Second Son — US copy (CUSA00223), update 1.07". Choosing another game folder drops an update folder chosen for the other copy; the update is then found next to the game (`<id>-patch` or `-UPDATE`; a game folder named `<id>-app` has its update in `<id>-patch`). Play always hands the port both folders (`--game_base_dir`, `--game_patch_dir`).
  - **Text language and voice language:** two lists with only what the copy carries: a text language for each `art\cache\lang_<name>_text.xpps`, a voice language for each `lang_<name>_audio.xpps` (the US copy: English, French, Brazilian Portuguese, Latin American Spanish; the EU copy: 15 for the text, 10 of them with voices). The game turns the PS4's language number into that name with a table in its program, in the PS4's order (0 japanese, 1 english, 2 french, 3 spanish, 4 german, 5 italian, 6 dutch, 7 portuguese, 8 russian, 9 korean, 10 chinese, 11 chinese_s, 12 finnish, 13 swedish, 14 danish, 15 norwegian, 16 polish, 17 brazilian, 18 british, 19 turkish, 20 latino, 21 arabic, 22 quebecois): the launcher passes that number as `--game_language` and `--game_voice_language` (the voice one only when it differs from the text). Until the player chooses, both start at the player's language when the copy has it (Windows' display language, or Brazilian Portuguese when the launcher itself is in Portuguese: Brazilian Portuguese on the US copy, Portuguese from Portugal on the EU one), else English. Each copy keeps its own choice.
  - **DLC folder** (optional): a folder with the game's add-on `.pkg` files, passed as `--dlc_dir`. The launcher says how many packages in it are this copy's: a package's content id is at byte 0x40 (36 characters, `UP9000-CUSA00223_00-UNLOCKCOLEJACKET`), its title id is characters 7 to 15, and the game's own package and update (the game's own content id) do not count. Only the folder itself is read, not the folders inside it. Kept per copy.
  - **Saves:** each copy has its own (`local\user\savedata\<title id>`, as the port files them). A zip of the copy's saves before each Play (the last 10 of each copy), and **Copy saves from the other version**: after a question on the page, the other copy's saves come into this one; a save here with the same name is replaced whole, the others stay, and a zip of what was here is made first (an EU save loads on the US copy).
  - **Saves of this copy and stored playthroughs** (Settings > Game and saves, under the SAVES group;
    `Core\SaveProfiles.cs`, rows in `ViewModels\SaveRows.cs`). Each save is a folder in
    `local\user\savedata\<title id>\`: `infamousssAuto0` and `infamousssAuto1` (the game's two automatic
    saves) and `infamousssUser0` to `infamousssUser4` (the five manual slots). The list shows each one, newest
    first, with what the game calls it (its `SUBTITLE`: where the story is), automatic or manual and the
    slot, and the date: the texts come from the save's own `sce_sys\param.sfo` (`MAINTITLE`, `SUBTITLE`, as
    the port's `Describe` in `src\libs\savedata.cpp` reads them), the date is the newest file date inside
    it (the port's `NewestWrite`; the game continues from the newest). Per save: **Delete** (asks in the row).
    **Start a new game** asks in the page what to do with ALL the saves of the copy, automatic ones
    included: **Store** (the default; a name is offered: the date and time, plus the newest save's subtitle
    when it is at most 60 characters and fit for a folder name) moves them into
    `local\user\save-profiles\<title id>\<name>\`; **Delete** asks a second time and sends the copy's
    savedata folder to the Recycle Bin. Either way the savedata folder is left empty and the game starts a
    new game. **Stored playthroughs** lists each with its name, when it was stored (the folder's creation
    time), how many saves and the newest one's subtitle: **Switch to this one** (the current saves, if any,
    are first stored as a new playthrough, then the chosen one is moved back; nothing is lost), **Rename**
    (a text box in the row; a name taken gets " (2)"), **Delete** (asks in the row).
    Rules: every change is refused while the game (or any `ssn.exe`) runs; before any change a zip of the
    copy's saves is made (`SaveBackups.Create`, so it counts among the last 10 kept) and nothing changes if
    it fails; saves are moved (a rename: `savedata` and `save-profiles` are on the same drive), never copied
    and deleted, so every file keeps its date; a move cut short puts back what had moved; deleting is only
    ever to the Recycle Bin (`RecycleBin.Send`: the shell with "allow undo"; when Windows cannot use the
    Recycle Bin it asks before deleting for good). `.\launcher\test-save-profiles.ps1` checks all of it on
    fake saves in `out\save-profiles-test` (the Recycle Bin replaced by a move to a folder there).
- **Errors:** an error the launcher did not expect opens a small window in its look (`ErrorWindow`) with
  the text selectable, Copy and Close; the launcher keeps running.
- **Sessions and reports:** each time the game is played, a folder in `local\logs\sessions\<date time>` gets the port's log, the marks made with F8 in the game (`moment-<frame>.txt`, the game's state; `moment-<frame>-drawn.txt`, what that frame drew and what it could not draw as the game asked; `moment-<frame>-p0.png` to `p7.png`, the pictures of that frame and the seven after it; `moment-<frame>-draws.txt`, every draw of that frame; and what came before the mark: `-before.zip` with the 240 small pictures of the frames before it, `-sound.wav` with the last thirty seconds, `-input.txt` with the controller, `-save.zip` with the saves at that moment), `session.txt` (length, exit code, error lines, the count of health warnings and the last line of health totals, the arguments) and, if the player writes it when the game closes, `what-i-saw.txt`. The last 30 sessions are kept.
  **Last session** (Settings > Sessions and reports): the last session's `session.txt` and the last 200
  lines of its `ssn.log`, error lines in red and warning lines in yellow; Copy (both, to the clipboard),
  Read again, Open folder. They are read when the page is shown and after each session.
- **Advanced** (Settings > Advanced): *Extra arguments*, free text of the port's settings as
  `--name=value` separated by spaces (double quotes keep spaces inside one: `"--dlc_dir=D:\My DLC"`),
  handed to the port after every other argument, so they win. A setting the port does not know, or a
  bad value, stops the game from starting (the page says so).
- English and Brazilian Portuguese.

## Where things are

| Path | What |
|---|---|
| `local\play\SecondSon.exe` | The launcher. |
| `local\play\ssn.exe`, `ssn_dlss.dll` | The copy of the port it starts: a tested build, refreshed only by `publish.ps1`. A build in progress in `build\` never changes the game under the player. |
| `local\launcher.json` | The player's choices; those of one copy (languages, DLC folder) under `Copies` by title id. |
| `local\logs\play\ssn.log` | The log of the session in progress. |
| `local\logs\sessions\` | The kept sessions. |
| `local\user\savedata\<title id>\` | The saves of each copy (CUSA00004 EU, CUSA00223 US), written by the port. |
| `local\user\save-profiles\<title id>\<name>\` | The stored playthroughs of each copy: save folders moved out of `savedata`. |
| `local\user\save-backups\` | The zips of the saves: `<title id> <date time>.zip` (those named by the date alone are older, of CUSA00004). |

## Build

Needs the .NET 8 SDK. From the repository's root:

```powershell
.\launcher\publish.ps1                 # the launcher and a fresh copy of the port from build\RelWithDebInfo
.\launcher\publish.ps1 -LauncherOnly   # only the launcher
.\launcher\shot.ps1                    # pictures of its screens (its own window, on screen 2), into out\launcher
.\launcher\shot.ps1 -Play              # also presses Play, lets the game run, closes it
.\launcher\test-save-profiles.ps1      # builds it and checks the saves page's file work on fake saves (no window)
# a build not yet published, on a development root (its own local\launcher.json), every section too,
# the end of the long pages too; a root whose launcher.json is missing or says "SetupDone": false
# (and has no GameFolder) gives the three setup steps instead
.\launcher\shot.ps1 -Exe launcher\SecondSonLauncher\bin\Release\net8.0-windows\SecondSon.exe -DevRoot <folder> -AllPages
```

The port refuses a setting it does not know on the command line (`unknown setting "--x"`, exit 1; in
`local\ssn.cfg` an unknown key is only a warning and is ignored, while a bad value stops the start in
both places), and the launcher passes settings on the command line, so a copy of the port in `local\play` older than
`game_voice_language` and `dlc_dir` does not start when a voice language other than the text's or a
DLC folder is chosen (the same for the settings added on 28/11/2026 and for `gpu_name` of 02/12/2026,
once changed from their default): publish the port together with the launcher.

The launcher always passes `--frame_generation` so its Off choice can override `local\ssn.cfg`. Publish with a port that accepts this setting (05/12/2026 or later). `publish.ps1` copies the bridge and AMD's three FSR DLLs (FSR SDK 2.4.0) from the selected build when present; NVIDIA's own files go into the developer's `local\play` too, but never into a download package: there the launcher offers to fetch them from NVIDIA (`Core\NvidiaFiles.cs`).

The exe needs the .NET 8 Desktop Runtime on the PC that runs it. For development,
`SECONDSON_LAUNCHER_ROOT` points the launcher at another project folder and
`SECONDSON_LAUNCHER_AT=left,top` opens its window at that place.

## Packaged copies (05/12/2026)

A release unpacked anywhere has no project folder above it: the launcher's own folder is then the root, `ssn.exe` sits beside it and `local\` is made there (`AppPaths.Packaged`). `edition.txt` beside the launcher (`release` or `testers`) decides whether F8 marks, the input tape, the question after playing and **Create report** (`Core\Reports.cs`) are on; without the file (the developer's `local\play`) it is a testers' copy. A packaged testers' copy gets `--moment_replay=0`: the mark is kept, the 8 whole frames after it (about 2 GB, played back only on the developer's PC) are not; `.\launcher\test-arguments.ps1` checks what each kind of copy hands the port. The saves folder can be chosen (`SavesFolder`, `--user_dir`). The first-start setup has four steps. Packages: `tools\package.ps1`; everything else in `docs\release.md`.
