# Second Son Native: development notes

Port of **inFAMOUS Second Son** (PS4, update 1.07) to Windows, written from scratch.

The game's original code runs directly on the PC's processor. This project provides what the console provided: loader, system, graphics card (Vulkan), sound, controller and saves. The game is not included: you use your own copy.

- **Origin:** a new project, started on 14/11/2026. No code from another project is here; the projects studied are listed in [docs/PROJECT.md](PROJECT.md).
- **Branches:** `dev` (work in progress).
- **License:** GPL-3.0 (file `LICENSE`).

## Current state

**05/12 (night, later).** NVIDIA's DLSS files are not in the packages any more (their licence); the launcher fetches them from NVIDIA's GitHub on a click. Releases v0.1.0 to v0.3.0 were deleted for carrying them; the numbering starts again at 0.1.0. See [release.md](release.md).

**05/12 (night).** A testers' package sends its report with one button (**Send report**) to a receiver of the owner's (a Cloudflare Worker, free plan); `tools\reports.ps1` fetches the reports into `local\logs\friends`. Details in [release.md](release.md).

**05/12 (evening).** AMD's kit is FSR SDK 2.4.0 now: FSR 4.1 on the AMD cards that run it and FSR 3.1.6 on every card, chosen by `fsr_version` (auto, 3, 4; the launcher's "FSR version" row), for the upscaler and for frame generation. FSR 4 itself has not run anywhere yet (no AMD card here). Details in [fsr.md](fsr.md).

**05/12 (afternoon).** The port can be downloaded and played: `tools\package.ps1` makes two zips that run from any folder (a "release" edition that only plays and a "testers" edition with F8 marks and a Create report button), the launcher's first-start setup has four steps (game, saves folder and languages, card, picture), and `README.md` / `README.pt-BR.md` are the pages for players. Details in [release.md](release.md). This file is the developer's page (it was the README until 05/12).

**05/12.** AMD's frame generation (FSR 3) runs: `--frame_generation=fsr` with DLSS or FSR on shows a picture of AMD's kit between two of the game's (city: 120 shown with the game at 90); NVIDIA's (DLSS-G) too: `--frame_generation=dlss` (city: 148 shown with the game at 72; it generates only while the window has the keyboard focus). Off by default, no launcher choice yet; details and what is still unchecked in `docs\dlss.md` "Frame generation".

**03/12.** With DLSS or FSR, the icons the game draws in the world (mission plates, stencil markers) are tested against the scene's depth again: they no longer show through walls (`--overlay_scene_depth=0` for the old way). An F8 mark lists every map icon with its position. The white ground of long sessions is still open.

**Since 21/11 (details in the CHANGELOG):** the owner plays the game in the port (sessions of 9 to 28 minutes on 26/11, up to the market at night, about 59% of the story). DLSS is in (Quality, Balanced by default, Performance; DLAA is not done: `dlss=dlaa` logs a warning and runs without DLSS; NVIDIA's transformer model, the owner's choice), with steady pictures for the glow and the background blur and the game's anti-aliasing restored if DLSS fails; the frame no longer waits for the monitor; the depth of field keeps the PS4's size on the screen with DLSS. Fixed reports of the owner: the white minimap, the fighting leaves in the X-ray view, far lights blinking with DLSS, the small lamp of the Poem Tree, the sound of the fingerprint reader (a limiter). New: the launcher, F8 captures, sensitivity sliders in F1, button pictures in the game's graffiti style (keyboard and Xbox, coloured as on the PS4), `tools\pictures.ps1` (six scenes against kept pictures) and `tools\lights_test.ps1`.

**Speed on 27/11 (DLSS Balanced, sound on, no frame limit; the speed tool's own measuring included):** the city about 9.25 ms (about 108 frames per second; the card holds it, about 7.0 ms of which about 1.2 ms is DLSS), the tunnel with combat about 8.45 ms (about 118), the market at night 11.73 ms (about 85; the processor holds it: the walker about 8.9 ms and the game about 2.5 ms, one after the other). On the evening of 27/11 the walker got cheaper again (the clock read per draw only while measuring, and the compiler free to inline the small helpers: about 0.8 ms less of the walker in the market, measured while another program shared the card). Several cores for the walker were tried in four forms and all lost (closed on 27/11). Later that night, measured on replays: the register fast path and batches cut every 512 draws instead of 256 (up to 0.45 ms on the rooftop with DLSS); the market is expected near 10.5 ms (about 95 frames per second), not measured live yet.

**02/12.** Above 60 frames a second the cloth is solved in steps of 1/60 s (`cloth_fixed_step`; its look at 144 is for the owner to confirm). V and the down arrow both press the D-pad's down.

**29/11.** FSR 3.1 is a second upscaler for players without DLSS (`fsr`, the optional bridge `fsr-bridge\`; the launcher's "Upscaler" choice; it takes over when DLSS cannot start; `docs\fsr.md`). Above 60 frames a second the game's cloth moved too much: `cloth_time_scale` (its look at high frame rates is not confirmed by the owner yet).

**28/11.** The port runs either copy of the game, EU (CUSA00004) or US (CUSA00223, with Brazilian Portuguese voices and text), both with update 1.07: the title id, the saves' folder, the languages and the add-ons come from the copy in use; the voice language can differ from the text's (`game_voice_language`), and the seven US add-on unlocks are answered from a DLC folder (`dlc_dir`). The launcher shows which copy it has, offers only that copy's languages, copies saves between the two, and now has every setting a player may want (CHANGELOG). The game's window has the game's name and icon, resizes freely (the picture keeps 16:9 with black bars), has a dark title bar (or follows Windows: `window_theme`), shows the first-start preparation inside itself instead of a pop-up, and has a new frame-rate pill; the F1 keys window was restyled in the launcher's look. An audit of the whole code (28/11, 20 findings): the four that could lose saves or the sound are fixed (a save's param.sfo and the launcher's backup zips are written whole and then put in place, an unreadable save folder is no longer a good copy, the sound opens again when its device comes back); the other 16 are listed in the CHANGELOG.

**Replay (27/11).** `tools\replay.ps1` plays recorded frames of the live game without the game (`src/core/replay.cpp`): the same frames every time, in seconds, matching the live picture within 0.01-0.04 of 255 (2.5 with DLSS). Four recordings in `local\captures\replay\` (rooftop, market, pier, rooftop with DLSS) and a picture check on them (`-Name all -Check`).

The paragraphs below are the state of 21/11, kept for the history.

**Milestones 1, 2 and 3 done; milestones 4 and 5 in progress. The port gets through the opening (with the video), starts a new game or continues a save, and shows the game: the pier, the infirmary, the tunnel, the city and places further on (the market at night, a rooftop at sunset). It runs at 60 frames per second (the game's own limit) most of the time, in the city too; in 10-minute runs (walking in the city, the tunnel with combat; redone on 19/11 with that day's build), video memory stays between 6.4 and 6.7 GB and steady, with no hitches. It already has sound, videos, and controllers (DualSense, Xbox controller, or keyboard and mouse). The "first time" hitches of the effects (smoke, particles, powers) ended on 18/11: the port prepares all the compute programs from the game's files before the game starts (about 2 minutes only on the first run, 1 second on the next ones).**

Graphics startup now finds the shipped recipes' vertex fetch code in the game's packs. Draws share translations and prepared pipelines across guest placements when the programs can move. A fresh install finds all 4,856 recipes' code. On the automatic city walk, draws left out while a pipeline was made fell from 15,894 to 126 on a fresh install and from 225 to 5 on a second start.

The streaming debug options record pack selections, file reads and texture uploads. F8 can capture the current game state for diagnosis. The first city-walk trace showed that the port puts a hi-res texture on the card about 12 ms after its first draw request; the comparison of frame time with the options off is still owed.

Flip completion uses the same process clock as `sceKernelGetProcessTime`. Timed kernel waits use a per-thread high-resolution Windows timer where available and fall back to a state-word wait if the Windows event wait fails. Destroying an initialized condition variable invalidates its handle without waking its waiters. The port logs a warning if waiters are active and keeps the old record until the final waiter is done with it. DLSS falls back after at least 30 consecutive failed evaluations spanning about 0.967 seconds. The texture cache's retry, idle and pending-sweep intervals also use elapsed time.

Incomplete frames can be hidden for up to eight seconds while draws become ready. The window report includes the total and longest run of frames skipped for lack of a free image. The vertex translator check compares the input words used by the interpreter with the card's copy before recording a position difference; a program whose inputs differed is tried again later, and the check's last line counts the programs never compared and the ones still waiting for another try.

The game's Brightness slider adjusts the final SDR picture and its captures. The game's 30fps limit uses every second blank of a 59.94 Hz clock, independently of the window's refresh rate and the `vblank_hz` setting.

When it starts, the game:

- is loaded into memory with every count matching the census (95,231 relocations, 3,616 reads of the thread pointer rewritten);
- starts the two libraries it brings (`libSceFios2.prx`, `libc.prx`) and enters its own entry point;
- opens the data files, asks for 4.8 GB of memory, creates 19 threads (files, jobs, sound, video, trophies, game state);
- initializes the user, controller, saves, sound output and video output, and sends the first frame at 0.3 s;
- creates the two automatic saves of a new game;
- builds and sends the frames at the screen's pace; in the game, each one has 6,000 to 9,800 draws and about 630 compute jobs.

Each frame's commands go to the PC's graphics card (Vulkan): it draws the frame as the PS4 would, and the port does at once what the game can observe (memory writes, interrupts, screen flips).

Of the 417 system functions the game asks for, 329 exist (AppContent was added on 28/11; the count was 327 before); the others answer zero and are recorded in the log (`python tools\coverage.py` lists the missing ones).

With `--gpu_view=1` (the way to play), the graphics card replays every frame all the draws the game sends (about 1,960 in the opening scene, in 119 passes): depth pre-pass, material colors, decals, occlusion, shadows, light, water, fog, glow and interface. It uses the game's own vertex and pixel shaders, translated to Vulkan's format, the game's textures, and pictures of its own in place of the game's render targets. The card reads a copy of the game's memory kept inside it, updated page by page with what the game writes.

The compute shaders also run on the card (38 dispatches per frame in the opening scene): they read and write the game's memory and write textures, as on the PS4.

What already comes out right: the geometry, the characters, the depth, the material colors, the shadows, the light, the sky, the water (with the reflection cut at the waterline), the background blur, the glow and the final color grading. The opening video shows (decoded by Windows' H.264); then comes the game's logo while the world loads, and then the game. The TVs in the world show their videos. In the pier and infirmary scenes there is no known picture defect; in the city, the owner found reflections, raindrops and mist "almost perfect" (21/11).

**Speed.** The game limits the pace to 60 frames per second. Without the limit (`--vblank_hz=240`), on the morning of 21/11: about 88 frames per second in the city standing still (11.4 ms per frame), 80 on the rooftop at sunset (12.4 ms), 86 in the tunnel with combat (11.7 ms) and 77 in the market at night, the heaviest place measured so far (13.1 ms). In all four places the graphics card already works more than the command reader: from here on, what pays off most is the card (DLSS, or drawing fewer pixels). Optimization is in progress (see "Next step").

Without a save the game starts a new game: title screen (press X), opening text and the introduction. With a save in `local\user\savedata\CUSA00004` it continues where it left off. Controller: DualSense or DualShock 4 (cable or Bluetooth, with the motion sensor), Xbox controller, or keyboard and mouse with the window in front, in the same layout as the old build: W A S D walks (two keys together give the 45 degrees), the mouse turns the camera (click the window to capture the mouse, Alt releases it (in fullscreen Alt does not release it: use Alt+Tab); `-` and `=` make it slower or faster; in menus it only moves sideways, and the wheel zooms the map: forward zooms in, back zooms out), left button = R2, right = L2, I J K L also turns the camera, Space = X, left Shift = circle, C = square, F = triangle, Q / E = L1 / R1, U / O = L3 / R3, Enter, Esc or M = Options, arrows = d-pad, numpad 8 / 6 / 2 / 4 = triangle / circle / X / square, R / G / Tab = a finger on the touchpad (left half, right, middle), T held = a finger resting on the touchpad that the mouse moves. For the spray can: Z held = controller sideways, X held = shake (both together: shake sideways), and the mouse aims while Z or X is held. The keys and mouse buttons can be changed inside the game: F1 opens the "Controls" window over the game, also in fullscreen (the game goes on behind it, and the mouse stays free until it closes). Choose a PS4 button with Enter or a click and press the new key or mouse button (Esc cancels); with the controller, up and down, X chooses, circle closes. A key that already belonged to another button swaps places with that button's key, and "Restore defaults" goes back to the layout above. The change works at once (the button icons change with it) and is kept in `local\user\controls.ini`, a file of the port only (no need to edit it). The keys the port uses cannot be chosen: `-` and `=`, Z, X and T, F9, F1, Alt and Windows.

The translation is checked four ways: the vertex shaders against an interpreter that runs the same shaders on the processor (`--translator_check=1`; 698 of 698 match on save 06, on 21/11); the compute shaders the interpreter already knows how to run, word by word of what the card writes (`--compute_check=1`; on save 06, on 21/11, only differences in values that depend on rounding); all the shaders in the official validator (`spirv-val`, 1,727 of 1,727 modules on 21/11); and running with the Vulkan validation layer (no message at all on 21/11). On the first run the passes appear little by little, while the card's driver prepares the shaders in the background; the game does not wait. If a program is refused, with `--shader_dump=1` its code is kept in `local\captures\refused\` (read by `python tools\gcndis.py`).

The compute programs the game has used are kept in `local\cache\compute\` (each one's code and the state the translation depends on). At the next start, helper threads prepare them all while the game loads, and the game finds them ready. The translations of the vertex and pixel programs and the pipelines are also kept between runs: from the second time on, a scene appears whole at once.

**Helper threads (21/11).** The thread that reads the game's commands (the "reader") is what holds the frame back most. Part of its work already goes to other threads: translating the programs and preparing the new textures; the look at the whole memory, once per frame; working out what each draw reads in memory ("memory asker", `--gpu_touch_thread`); recording each draw's commands in Vulkan ("draw recorder", `--gpu_record_thread`); and handing the batches to the card's driver ("batch sender", `--gpu_submit_thread`). Since 21/11 the reader and these helpers no longer fight over the same piece of memory for their counters (about 0.6 ms less in the market).

## Folders

| Folder | What it is |
|---|---|
| `src\base\` | Types and log |
| `src\loader\` | Reader of the PS4's program files |
| `src\core\` | Linker, game memory, threads, configuration, diagnostics |
| `src\hle\` | Registry of the PS4 functions the project implements |
| `src\kernel\` | The PS4's system: memory, tasks, files, clock |
| `src\libs\` | The other PS4 libraries the game uses (includes the reader of the card's commands) |
| `src\host\` | The PC side: window and Vulkan, controller (DualSense, Xbox, keyboard and mouse, camera by mouse), sound, videos (Windows' H.264) and the save windows |
| `src\gpu\` | The game's shaders (interpreter and translator to Vulkan), textures and the graphics card's drawer |
| `src\tests\` | Small test programs (built with `tools\check.ps1 -Exe`) |
| `tools\` | Analysis, test and build tools |
| `docs\` | Technical design, plans and contracts between the parts |
| `dlss-bridge\` | The optional DLSS bridge (`ssn_dlss.dll`, MIT license): the only part that talks to NVIDIA's code; the port loads it at run time |
| `third_party\` | Only on the machine: the official Vulkan and SPIR-V headers, downloaded by `tools\fetch-deps.ps1`, and NVIDIA's DLSS kit (`-Dlss`) |
| `local\` | Only on the machine, never versioned: game files, analyses, test saves, logs, configuration |

## How to build

Needs Visual Studio 2022 (C++ tools) and LLVM (clang-cl).

```powershell
.\tools\fetch-deps.ps1   # once: downloads the official Vulkan and SPIR-V headers to third_party\
.\tools\fetch-deps.ps1 -Dlss   # optional: NVIDIA's DLSS kit, for the ssn_dlss.dll bridge
.\build.ps1
```

The result goes to `build\RelWithDebInfo\ssn.exe`.

## How to play (the launcher)

`local\play\SecondSon.exe` is a small launcher: a Play button, and settings for the screen, DLSS, the frame limit, sound and the game's folders. It starts the port with no console window, keeps a zip of the saves before each session, and keeps each session's log with the marks made with F8 in the game and what the player writes when the game closes (`local\logs\sessions\`). Build it and the copy of the port it runs with `.\launcher\publish.ps1` (needs the .NET 8 SDK); details in `launcher\README.md`.

## How to run

Create `local\ssn.cfg` with the location of your copy of the game:

```
game_base_dir = D:\games\CUSA00004
game_patch_dir = D:\games\CUSA00004-patch
```

```powershell
.\build\RelWithDebInfo\ssn.exe --timeout_seconds=60 --stop_at_first_gpu_submit=1
```

It is a console program. The log goes to `local\logs\ssn.log` (the 5 previous runs are kept in `ssn.1.log` to `ssn.5.log`). Every option can go on the command line (`--name=value`) or in `ssn.cfg` (`name = value`); the command line wins.

### Useful options

**For diagnosing streaming**

- `--fs_timeline=1` logs successful `/app0` file opens, positive read completions and close totals on `fs.timeline`. The open ID survives descriptor reuse.
- `--stream_log=1` logs changes to the base and hi-res slots after the game's streaming update, plus pack selection and file queue events, on `stream.log`.
- `--texture_timeline=1` logs texture ownership, first requests and draws, conversion, submission, GPU completion and draws omitted while waiting on `tex.timeline`. GPU completion is timed when the host observes the fence.
- `--moment_report=1` enables F8 in the game window. It saves the screen-state fields, streaming slots, pending graphics pipelines and textures, and recent streaming events to `local\captures\moment-<frame>.txt`.

All four options default to off. Guest-state and pack-ownership readings require the verified update 1.07 executable.

**For playing**

- `--window=1` opens a window; with `--gpu_view=1` it shows the game (the window shows the last picture the frame drew). The title shows the game's frames per second (0 when it freezes).
- `--display=2` picks the second screen from the left (0 = the main one).
- `--show_fps=1` draws the game's frames a second in the top right corner (the launcher turns it on).
- `--vblank_hz=N` sets the blank rate when the game's Frame Rate option is Unlimited. The default is 240, as in the old build: the game draws as many frames as it can and the motion blur looks as it does there. With 60 (the PS4's pace), the game is held at about 60 frames per second and the blur comes out much stronger.
- `--cloth_time_scale=0` restores update 1.07's original cloth link stiffness at high frame rates. By default the port scales the link correction to the elapsed time for steps shorter than 1/60 s. The launcher limits at 60 and below and the game's own frame-rate limit use the original correction.
- `--video_gamma_override=G` forces a VideoOut gamma from 0.1 to 2.0. `--video_flip_rate_override=N` forces VideoOut rate 0, 1 or 2. Omit these to use the game's settings.
- `--dlss=quality` (or `dlaa`, `balanced`, `performance`, `ultra_performance`) turns on DLSS through the `ssn_dlss.dll` bridge (NVIDIA RTX card; `nvngx_dlss.dll` in `--dlss_dir=` or next to the program): the 3D scene is drawn smaller (Quality 1280x720, Balanced 1112x624, Performance 952x536, Ultra performance 640x360) and DLSS completes it to 1920x1080; the interface stays sharp. With DLSS, the game's own camera jitter (SMAA T2x) is turned off and the port uses its own (Halton), and the game's FXAA is left out so that DLSS gets the scene before it is softened (`--dlss_skip_fxaa=0` puts the FXAA back). The game's bloom reads a steady picture of the lit scene, so the glow of far lights does not blink (`--dlss_steady_bloom=0` turns that off). Its depth of field reads one too, so a light smaller than a pixel does not blink through it (`--dlss_steady_focus=0` turns that off).
- `--timeout_seconds=N` closes the port after N seconds (always use it in tests).
- `--full_speed=0` lets Windows slow the port down to save power when its window is not in front and no sound plays (on by default: the port opts out, which was worth 1.3 ms a frame in test runs without sound).
- `--save_backups=10` how many copies of each save the port keeps before the game changes it, in `local\user\savedata-backup` (0 turns it off).
- `--sound=0` makes the port silent (test runs).

**Mouse and controller**

- `--mouse_camera=0` makes the mouse tilt the right stick instead of turning the camera directly.
- `--mouse_camera_speed=5.12` (degrees per 100 mouse points, the old build's default); `--mouse_camera_flip_x=1` / `--mouse_camera_flip_y=1` invert; `--mouse_camera_bound=0` removes the tilt limit.
- `--mouse_sensitivity=32` (from 1 to 256) applies when the mouse tilts the stick (menus, cutscenes, or with `--mouse_camera=0`).

Keyboard and mouse icons: while the keyboard and mouse are the last controller used (a key, or a click with the mouse captured; moving the mouse does not count), the PS4 buttons the game draws (prompts, menus, tutorials) become the icons of the keys and mouse buttons bound to each PS4 button (Space on X, left Shift on circle, WASD on the left stick, the mouse on the right...); a controller button, or a stick or trigger past halfway, brings back the game's own. The icons are the project's own, in `assets\button-icons` (also looked for in `assets\button-icons` next to the program). The buttons' texture goes to the graphics card at 4 times the size (2048x2048), so the icons and the game's drawings stay sharp on 1080p screens or larger; the game still sees 512x512. `--button_icons=0` turns all this off. `--button_icons_find=1` shows in the log, and saves in `local\captures\button-icons\<key>.png`, the candidate textures, to find the buttons' texture again if it changes.

Prompt pictures (--prompt_pictures=1; the launcher always passes it, only the port's own default is still off; replaced on 29/11: this line said "off until it is checked in game"): 17 pictures (the hand scanner's plates, the Heal and Execute circles, the R2 and L2 blocks, the Z and X badges) are painted in the game's spray-paint look for the hands used last, in three families (keyboard, xbox, sony) (--icon_family=keyboard|xbox|sony forces one in tests).

**Simulated buttons (hands-free tests)**

- `--pad_turn=22 --pad_turn_ms=1650` turns the camera at second 22 for 1.65 s and stops (a fixed view for tests); `--pad_turn_every=4` repeats the turn every 4 s.
- `--pad_tilt=25 --pad_tilt_ms=700` tilts the camera at second 25 (`--pad_tilt_down=0` upward).
- `--pad_walk=N` from second N pushes the left stick forward and turns the camera slowly.
- `--pad_cross_every=10` presses X for a quarter of a second every 10 s.
- `--pad_attack_every=3` presses the attack buttons by itself, one at a time, every 3 s.
- `--pad_r2_every=10 --pad_r2_ms=4000` holds R2 (the charged shot) for 4 s every 10 s.
- `--pad_script=40:options,43:triangle,46:down,49:cross` presses buttons at set seconds (250 ms each, or `second:button:ms`); `touch2` is two fingers pressing the touch pad.
- `--cloth_step_log_at=N`: starting at second N, log five seconds of the 1.07 animation cloth step arguments, guest clocks and constraint counts. Default 0.
- `--cloth_step_probe_dt_us=N` with `--cloth_step_log_at` supplies a fixed positive cloth delta in microseconds for timing comparisons. Default 0 uses the guest delta.
- `--moment_report=1`: F8 keeps, in `local\captures\moment-*`, the game's state, what the next frame drew and could not draw as asked, every draw of that frame, the pictures of eight frames, and what came before the mark: 240 small pictures, five seconds of sound, the controller and a copy of the saves (`--moment_ring=0`: without the small pictures, which cost a copy of every frame; `--moment_at=N` presses F8 at second N, for test runs).
- `--texture_views_old=1` (test runs) gives the view-slot rule from before 26/11/2026.
- The controls window (F1) also holds four speeds (mouse, mouse while aiming, right stick when spraying, W A S D on the map), kept in `local\user\speeds.ini`.
- `--sharpness=50` sharpens the final picture (percent; 0 = as the game draws it; the launcher sets it).
- `--pad_turn_left=1` makes the camera turn of `--pad_turn` go left.
- `--dlss_jitter_small=0` gives DLSS's old rule for small draws (flat objects of two triangles not shifted with the scene).
- `--gpu_trace_brief=1`, with `--gpu_trace_pass`, logs one line a draw in every frame `--gpu_probe_frames` covers.
- `--texture_slots=1400` (test runs) makes the texture cache give out only that many slots, so that they run out within a short run.
- `--pad_speaker_volume=35` is how loud, in percent, the sounds the game plays on the controller's speaker come in.
- `--save_dialog_window=0` makes the save windows answer at once, without asking.

**Speed tests**

- `.\tools\speed.ps1 -Scene city` (city standing still, save 10), `-Scene turn` (city with the camera turning 0.6 s every 4 s, standing in place), `-Scene tunnel` (tunnel with combat, save 06), `-Scene market` (the market at night, save 34, 59% of the game) or `-Scene roof` (a rooftop at sunset, save 32, 44%). With `-Option name -Rounds 2` it alternates the option off and on. At the end of each run it shows the average of the frame, the card, the reader and the game, and the frames over 25 ms. With the caches ready, the opening video ends near second 13 and the scene is steady near 20; the city is measured from 23 to 25, the market and the rooftop from 27, the tunnel from 50, and a run takes 70 to 85 s.
- `--gpu_times=1` records in the log how much the card worked in each pass and the pace of the frames (the "pace" lines every 50 frames); `--gpu_program_times=1` (with `--gpu_times=1`) lists every 10 s the compute programs that cost most on the card, each measured alone; `--gpu_pipeline_stats=1` shows what the driver uses in each compute program (registers, group memory).
- `--gpu_hitch_ms=50` records in detail every frame longer than that; `python tools\hitches.py <log>` adds up the hitches by cause.
- `--cpu_samples=1000 --cpu_samples_at=50` looks, from second 50, a thousand times a second at where the port's thread is, and at the end lists in the log the functions where it spent most time (in ms per frame) and the places in the game's code where it stopped most; the stacks go to `local\captures\cpu-samples.txt`.
- `--gpu_dma_census=1` lists the large memory copies the game asks of the card; `--gpu_copy_trace=35` lists the copies of the commands that make the reader wait for the card, from second 35.
- `--gpu_track_census=1` (with `--gpu_times=1`) counts how often a part of memory that has been still for a long time is written again (the count for the "alarm on the drawers", `docs/tracing-by-protection.md`).
- `--gpu_look_audit=1` sorts the pages the look at the whole memory finds by what read their parts in the next frame (programs, only textures, nothing).
- `--gpu_touch_audit=1` does, for each draw, both ways of knowing what it reads in memory (by analysing the programs and by the old guess) and counts the parts only one of them would ask for.
- `--gpu_sync_whole_always=1` (test, slow) looks at all of the game's memory before each batch and counts the pages the normal looks would miss.
- `--gpu_sync_gap=2` makes the questions to Windows about written memory narrower (the default is 16 parts of 256 KB); it is the regression test for the freeze of 19/11, together with the tunnel with combat. `--gpu_sync_gap_audit=1` (with a value below 16) records the pages written in the gaps that only a wide question would cover.

**Pictures and recordings**

- `--gpu_save=600` saves frame 600 in `local\captures\`; with `--gpu_save_all=1` it also saves all the intermediate pictures; `--gpu_save_burst=8` saves 8 frames in a row from it (flicker shows as a difference between neighbours).
- `--gpu_frame_at=30` makes `--gpu_save=1` and `--gpu_trace=1` look at the first frame after second 30.
- `--gpu_save_every=5` saves a picture every 5 seconds, with the second in the name; `--gpu_save_alpha=1` saves in these pictures the fourth channel (transparency) in gray, in place of the colors; `--gpu_save_window=1` saves the picture shrunk to the window's size, in the top left corner (the same copy that goes to the window, without asking the window for the picture).
- `.\tools\shots.ps1` asks the port's window for its picture (never capture the whole screen).
- `.\tools\pictures.ps1` compares six still scenes with pictures kept as good (`-Accept -Runs 5` keeps them and learns how much each part moves by itself): run it after a change that touches the picture.
- `--frame_census=1200` saves the X-ray of frame 1,200 in `local\captures\`.
- `--geometry_view=300` draws the scene's geometry on the processor every 300 frames (needs `--window=1`); `--geometry_save=3` saves the first three in `local\captures\`.
- `--gpu_dump_textures=200` reads back from the card the first 200 new textures with three levels or more (cubes and stacks included, by the last layer) and saves each one, with the levels side by side, in `local\captures\textures\`.
- `--gpu_dump_texture=0x<address>` saves this texture's bytes, as the game keeps them, in `local\captures\tex-<address>-<frame>.bin` each time it goes to the card, and also reads its levels back from the card, for six layers from `--gpu_dump_layer=N` (the six faces of a cube), with the brightness multiplied by `--gpu_dump_gain=N`; the log gives each level's distance from the previous one shrunk (a level read from the right place gives a small distance).

**Looking inside the frame**

- `--gpu_trace=600` lists in the log the passes of frame 600; `--gpu_trace_pass=59` (with `--gpu_trace`) lists each draw of pass 59 with the registers and the position of the vertices, and `--gpu_trace_pass_to=62` extends it to pass 62; `--gpu_trace_buffers=1` adds the buffers, the textures and the data each vertex shader hands over, and the address table of each compute program.
- `--gpu_trace_target=1104f30000` (with `--gpu_trace`) lists each draw that paints the picture at this address, whatever the pass number in that frame; without `--gpu_trace`, it lists these draws in every frame; `--gpu_trace_target_to=1104f70000` extends it to that address (the other layers and sizes).
- `--gpu_trace_dispatch=<address>` (with `--gpu_trace`) lists the textures this compute program reads; with `--gpu_probe_x/y`, the probe shows what it left at the point right after it runs (it appears as "after draw 9999").
- `--gpu_show_pass=52` shows the picture of pass 52 as it ended up (in a depth-only pass, it saves the depth picture); `--gpu_target=0` shows a target of the material passes (0 = color); `--gpu_show=10fcdf0000` shows the target drawn at that address.
- `--gpu_skip_pass=35` leaves out the draws of pass 35 (`--gpu_skip_pass_to=40` up to 40); `--gpu_skip_ps=10edad2700` leaves out the draws of this pixel program (to find which draw causes a defect).
- `--gpu_probe_x=600 --gpu_probe_y=950` (with `--gpu_trace`) records the value each pass left at that point; together with `--gpu_trace_pass`, it shows which draws changed that point. `--gpu_probe_frames=400` repeats the probe for 400 frames in a row, to compare a bad frame with its neighbours, pass by pass.
- `--gpu_probe_ps=0x10dfb70600` records, at each draw with this pixel program, the buffers it uses as they are in the game's memory and as the card received them (`--gpu_probe_card=0` only the game's side; `--gpu_probe_table=64 --gpu_probe_index=45` follows a table to the row the draw reads).
- `--gpu_watch_x=250 --gpu_watch_y=640 --gpu_watch_w=160 --gpu_watch_h=90` records every frame the average color of this piece of the final picture, and `python tools\watch_dips.py <log>` counts the drops in brightness (it must give zero).
- `--gpu_watch_word=0x807d3f7b0` (and `--gpu_watch_word2`) records a word of the game's memory whenever it changes (this address is the particles' resolution level: 0 full, 1 half, 2 a quarter).
- `--gpu_watch_textures=1` records each texture sent again because the game changed its bytes.
- `--gpu_zero_texture=1073279100` makes all programs read this texture as zero (to know how much it weighs in the picture).
- `--gpu_debug_ps=10edad2700` makes this pixel program write, without blending, in place of the color, the values it receives (`--gpu_debug_attr=3`: attribute 3) or the ones it computes (`--gpu_debug_reg=14`: registers v14 to v16 at the end of the program), on a logarithmic scale, so that any size fits. With `--gpu_debug_at=134`, the registers as the instruction at this byte of the program left them, instead of the end; with `--gpu_debug_end=7` as well, the third value becomes register v7 at the end of the program (to separate the points by the final opacity). Note: a program that writes at more than one point only shows the capture in the writes that come after it, and the picture may be changed by later passes of the frame: read the value with `--gpu_trace=1 --gpu_probe_x/y`, right after the program, and not in the file saved at the end of the frame. While this option is on, this program's particles appear as black or colored opaque shapes: that is the test, not a defect. With `--gpu_save_all=1`, the raw picture (`.bin`) keeps these values.
- `--gpu_debug_cs=10edafa400 --gpu_debug_at=13a0 --gpu_debug_reg=15` makes this compute program write, in the pictures it writes, registers v15 to v17 as the instruction at that point of the program left them (same logarithmic scale); `--gpu_debug_int=1` writes the registers as integers.
- `--gpu_stand_in=1` replaces the pixel shaders of the material passes with a gray that shows the relief; `--gpu_compute=0` turns off the compute shaders.

**Checking the translator** (the full run is in `AGENTS.md`)

- `--translator_check=1` compares each translated vertex shader with the interpreter; `--shader_dump=1` saves the translated shaders in `local\captures\spirv\`.
- With `--translator_check=1`, `--translator_check_stale_once=1` changes one word in the check's copy of a vertex input and logs the first mismatch and the later comparison of that variant.
- `--compute_check=1` compares with the interpreter the compute shaders it already knows how to run, at the first dispatch of each one: what the card read and what it wrote. Differences go to `local\captures\compute-check\`; the end of the log gives the totals and the instructions that still hold back the other programs. It also warns when a program writes an absurd number (above 10^15). `--compute_check_threads=16384` limits the threads interpreted per program; `--compute_check_program=929B8015` checks only one. How it works: `docs/compute-check.md`.
- `--vk_validation=1` turns on the Vulkan validation layer; it needs the Vulkan SDK installed and `vulkan_sdk_dir` in `ssn.cfg`.
- `--scan_packs=1` only reads the game's shader packs and writes the compute programs' records to the cache, with no window and without starting the game; with `--scan_translate=1` as well, it passes all the programs in the packs through the translator and lists the refused ones (a census of the whole game, about 30 s); `--scan_dump_a=<name>` and `--scan_dump_b=<name>` save the translation of these programs in `local\captures\spirv-packs` for `spirv-val`.
- `--gpu_spirv_override=1` (test) replaces the translation of a compute program with the file `local\captures\spirv-override\cs_<address>_<words>.spv` (or `cs_<address>.spv`), when it exists.

**Programs and caches**

- `--gpu_shader_cache=0` turns off the compute programs' cache; `--gpu_spirv_salt=N` (tests only) makes the card's driver compile all the shaders from scratch, as after a change in the translator; `--gpu_cache_name=cold1` uses another (empty) folder in `local\cache` and, with a new `--gpu_spirv_salt`, gives a "cold" run without deleting anything.
- `--gpu_cache_by_build=1` goes back to redoing the translations at every new build (as before 20/11); `--gpu_translation_preload=0` reads each kept translation from the file only when a draw asks for it (normally they are read at start).
- `--gpu_pack_programs=0` turns off reading the compute programs from the game's files (then the search in the game's memory applies, which `--gpu_scan_programs=0` turns off); `--gpu_scan_hold=0` turns off the wait for the preparation; `--gpu_draw_hold=0` goes back to showing the incomplete loading frames (without hiding or waiting).
- `--gpu_translate_ahead=0` translates the vertex and pixel programs on the game's thread, as before (normally the helper threads translate); `--gpu_textures_ahead=0` unscrambles the new textures on the game's thread, as before.
- `--gpu_card_textures=0` goes back to unscrambling the new textures on the processor, with the draw waiting (since 20/11 the card does this by default, in the same batch as the draw that asks for them); `--gpu_tiny_textures_here=0` goes back to sending the tiny textures (up to 64x64) to the helpers; `--gpu_texture_blocks=0` gives each new texture its own memory on the card (normally it comes out of large blocks).
- `--gpu_prepare_at_start=0` turns off the preparation before the first frame (for quick tests): the programs and the pipelines go back to being made by the helper threads with the game running, and some draws are left out in the first frames of each new place. On (the default), the port stops at the game's first draw and, with all the cores, translates the compute programs from the cache and the vertex and pixel programs from the pipeline lists and builds all the pipelines, showing the progress in a small window over the game (the window's title is hidden in fullscreen) and in the log (`start:` lines). From the second run on this takes a few seconds. Runs with a short `--timeout_seconds` right after a change in the translator should use `--gpu_prepare_at_start=0`.
- **Pipeline lists.** Each pipeline is kept as a "recipe": the code hashes of the two programs, the card state the translation depends on and the pipeline's fixed state, without the translation. So the recipe stays valid when the translator changes: on the next run, the programs are translated again and the pipelines built with the new translation. The player's list is in `<user_dir>\gpu\pipelines.bin` (each newly seen recipe identity goes in once, with an `is in no list` line in the log) and the programs' code in `<user_dir>\gpu\code`; the list shipped with the port is `assets\pipelines.bin`. The translations of the last preparation are in a single file, `local\cache\<name>\translations\prepared_<translator version>.bin`, and the driver's pipeline cache in `<user_dir>\gpu\driver_cache.bin` (redone when it is from another card or another driver).
- **Making the shipped list** with the fixed test saves: run the scenes of `tools\speed.ps1` (`-Scene city`, `turn`, `tunnel`, `market` and `roof`; they use `local\user-test` as the user folder, so the runs' list ends up in `local\user-test\gpu\pipelines.bin`) and then `build\RelWithDebInfo\ssn.exe --user_dir=local\user-test --pipeline_list_out=assets\pipelines.bin`, which joins that list to the repository's (without repeats and in a fixed order, so that the diff shows only what came in) and exits. The list holds only numbers (hashes, addresses and registers), nothing of the game's code. Run the scenes again until the log has no more `is in no list` lines.

**Switches that turn off picture fixes** (to see the defect again)

- The switches that only brought a fixed picture defect back (`gpu_clip_plane`, `gpu_whole_attributes`, `gpu_flat_parameters`, `gpu_cube_arrays`, `gpu_vertex_textures`, `gpu_cube_pad_first`, `gpu_stack_pad`, `gpu_linear_attributes`, `gpu_layers_by_address`, `gpu_dual_source`, `gpu_targets_by_format`, `gpu_window_scissor`) were removed on 24/11; they are in the git history (commit `0c981f2` and before).
- `--gpu_clock_as_ps4=0`: goes back to the card's old clock.

**Switches that turn off speed gains** (to compare)

- `--gpu_pixel_memo=0`: every draw looks up the pixel program, the textures and the samplers again, even when they are the same as the previous one's.
- `--gpu_present_wait=1` makes the flip wait for a free window image, as before 25/11/2026. A monitor slower than the game then holds the game at the monitor's rate. `--gpu_present_wait_us=N` lets the flip wait up to N microseconds. The log warns once when a run of frames goes three seconds without a free window image.
- `--gpu_target_memo=0`: every draw looks up the pictures it draws into again, even when they are the same as the previous one's.
- `--gpu_pixel_memo_textures=0`: a draw with different data from the previous one but the same textures goes back to redoing the whole choice of the pixel program.
- `--dlss_preset=E` (or `F`, `J`, `K`, `L`, `M`; empty: the kit's own choice): the model DLSS uses, by the letter NVIDIA's kit gives it. The kit's default is K (the transformer) for Quality and Balanced, M for Performance and L for Ultra performance; E and F are its older, cheaper models (marked deprecated in the kit). The kit's own log (`out\*.out`, "Using ... Preset") says which one it took. A test setting: the default stays the kit's.
- `--gpu_texture_steady=0`: a texture already on the card and unchanged is looked up three times in the texture cache for each program that reads it, as before 27/11/2026, instead of once.
- `--gpu_foresee_always=1`: the look ahead in the commands, for new compute programs, runs at each submission of the game even with all of them already prepared from the game's files (as before 21/11).
- `--gpu_touch_analysed=0`: what each draw reads goes back to being guessed from the programs' data (the way before 21/11).
- `--gpu_touch_thread=0`: working out what each draw reads goes back to the main thread.
- `--gpu_record_thread=0`: the main thread records each draw's commands itself.
- `--gpu_submit_thread=0`: the main thread hands the batches to the card's driver itself.
- `--gpu_pipeline_memo=0`: every draw looks up the pipeline, even when it is the same as the previous draw's.
- `--gpu_frame_ahead=0` goes back to waiting for the card at the end of each frame; `--gpu_async=0` waits for the card to finish each batch; `--gpu_flush_submits=1` sends a batch to the card at each command submission of the game.
- `--gpu_card_copies=0` goes back to doing on the processor the small copies the game asks of the card; `--gpu_mirror=0` makes the card read the game's pages directly (slow); `--gpu_vertex_formats=0` translates the vertex shaders without fixing the data format.
- `--gpu_look_read_only=1` (off by default): the look at the whole memory only reads the marks of the written pages and nothing waits for it. Alone it costs about 0.3 to 0.6 ms in the market, and together with the reader on its own thread both also lose (16.1 and 15.4 against 15.2 and 14.8 ms, 21/11).
- `--render_scene_height=N` (test, 21/11): only the 3D scene draws with N lines; the final picture and the interface stay at 1080p and the game's last pass enlarges the scene (as on the PS4 Pro). At 720p: the tunnel with combat goes from about 86 to about 122 frames per second, the market from 75 to 81, with the scene a little softer. It is where DLSS will go in.
- `--render_height=N` (test, 21/11): the whole game, interface included, draws with N lines instead of 1080 (720: 1280x720). Only with the executable of update 1.07. To measure how much the card gains with fewer pixels (`docs/dlss.md`).
- Tests: `--gpu_barrier_every_dispatch=1` makes each compute program wait for the previous ones; `--gpu_honor_waits=1` (freezes) makes the reader wait at the points where the game tells the card to wait.

## New saves with the F7 key (old build)

To collect saves from any point of the game (cutscenes, sprays, powers), playing on the old build:

1. Open the game with the desktop shortcut **"inFAMOUS Dev (F7 guarda save)"** ("F7 keeps a save"). It opens the usual "inFAMOUS Dev" shortcut and waits, with no window.
2. With the game in front, press **F7**. If it worked: the sound `local\tools\sounds\f7-salvo.mp3` plays (without the file, Windows' notification sound). If something failed: Windows' error sound (the reason is in `local\test-saves\save-capture.log`). The sounds go through Windows' normal path, on the same speaker and volume as the game.
3. Each F7 creates a new folder in `local\test-saves\`, for example `04-f7-2026-11-16_20h15m32s`, with:
   - `foto.png`: the screen at the moment of the key press;
   - `CUSA00004\`: a copy of the game's three save slots (the game goes back to the last save point before the picture, not to the exact moment);
   - `LEIA.txt`: when it was kept.
4. The little program closes by itself when the game closes. It changes nothing in the old build and only reads its saves.

The program is `tools\save-capture\save_capture.cpp`, built together with the port (`build\RelWithDebInfo\save-capture.exe`); the shortcut uses a copy in `local\tools\`, so that a rebuild does not bump into it while the game is open.

## Next step

**The plan of 05/12/2026 (late night), with milestones.** The owner: "eu sinto que cada acerto que aparece, um 15 passos atrás acontecem. Quero que faça um novo plano, adaptando seus marcos." Why it felt that way: most problems were found by him after a change reached his play copy (frame generation stopping, the card filling up). So the first milestone is a guard that runs before anything reaches him. Everything below this list is older and kept for the history.

1. **Milestone 1: the guard.** One command (`tools\guard.ps1`, about 15 minutes, monitor 2) runs every check that caught a problem before: the four replays, a city walk with frame generation (the card's memory must stay under what Windows allows, no long frame after loading, no new white textures), the tunnel with combat and `--gpu_sync_gap=2` (the freeze test), and a validation run (0 messages from the port). Nothing goes to his play copy without a PASS. Done when: it exists and passes on today's build.
2. **Milestone 2: stable for 30 minutes.** The guard's long mode walks the city for 30 minutes with frame generation: memory flat, no stall, no hitch after loading. Then his own long session past the car cut-scene. Done when both pass.
3. **Milestone 3: speed in steps, 144 without frame generation.** Step a: city 120 FPS (8.3 ms); step b: city 144 (6.9 ms); step c: market 144. Today about 112 in the city (8.9 ms) and 99 in the market (10.05 ms), DLSS Balanced, measured 05/12 late night. Each idea: read how the other ports did it (skill `secondson-other-ports`), two independent opinions when it is big, A/B on replays and live, then the guard. First candidates: the reader off the game's thread together with the particle late read (their largest win; report part 6 has the smallest experiment), then handing a batch to an idle card sooner, then the card-side programs (the copy shader, the particle sort).
4. **Milestone 4: the rest of the story.** Codex task 86 (the rest of the game's index) when Codex is back (10/12); the owner's playthrough past the night market; his F8 marks (white ground, obelisk effects, burnt car smoke, prompts).
5. **Milestone 5: other PCs, then public.** Friends with v0.1.x (one AMD card: FSR 4, and the 2 GiB buffer limit of AMD on Windows), their reports through Send report; then the owner decides about going public.

**The priority line of 07/12/2026** (the owner: "Então defina uma linha de prioridades com seus amigos", after fearing "medindo pra sempre e o jogo fica paralisado"; merged from the Julgador's and Pesquisa's independent lines: `local\handoff\judge\2026-12-07 priority line opinion.md`, `local\handoff\research\priority-line.md`). Days are the owner's (milestones 2 and 4); nights are speed, inside these boxes only.

- **Rules for every speed idea.** A measurement runs only if it first names the decision it changes; at most one measurement night per idea; a build is kept only with its gain measured (A/B); two lost A/Bs and the idea is parked (off, code kept, the CHANGELOG says why).
- **Days, from now: milestone 4 does not wait for speed.** The owner plays on past the night market with F8 marks; his long session is also milestone 2's other half (if it fails, fixing it comes first). His reports drive the fixes; Codex's task 86 (the rest of the game's index) when Codex is back (~10/12).
- **Nights, in order:**
  0. **The forest fire at the start of the game first** (added 07/12 01:30): the owner, playing, saw **62 real frames a second** there (no limit, no frame generation, DLSS Quality): "é uma boa cena pra testes e justamente é logo no começo do jogo, obvio pra qualquer transeunte que baixar nosso porte". His F8 recording: `local\captures\replay-moments\moment-20261207-012752-f19426` (complete, 8 frames, his command line; copy to `local\captures\replay-kept\`); his save before it: `local\user\save-backups\CUSA00223 2026-12-07 01.22.55.zip`. **What is known already** (his live log, `local\logs\sessions\2026-12-07 01.22.55\ssn.log`, 276-306 s; the Julgador): frames of 15.1-15.8 ms with 34 batches and **5 ms of each frame spent waiting for the card** (7.5 of 19.5 ms at 306 s; the city waits ~0), and ~9 MB of the game's pages copied a frame (city ~5.5): **the card is the limit there**, not the walker. Pesquisa: axylpup's port uses this very scene as a test ("the forest fire, 119 FPS" on a 13600K + 4070 Ti SUPER, city ~140 there); the fire is a scene of ~1,000 particle dispatches a frame, their uploads and read-backs (their largest win there: read-backs off the main path, +23 %); known card costs elsewhere: the particle sort (8.5 -> 1.5 ms in kam0n4ik's), the copy shader (2.1 -> 0.6 in iss_pc's), tiled lighting 1.6-1.8. **Night 1**: (a) the replay of his recording first, no game: `tools\replay.ps1` with `gpu_times=1`, 5 plays, for the card's time per pass, the card time of the uploads and DLSS's own cost; (b) a test save (his backup zip, dates kept; check which slot `sceSaveDataMount2` loads; his own folder is never written) and a `tools\speed.ps1` scene `fire`; (c) one live run at DLSS Quality (his setting) to confirm the frame time and the particle wait A, one at Performance as a size check. Then: the costliest card passes of the fire first (item 2's rules: a pass of at least 1 ms there, at most 2 nights, kept only with at least 0.3 ms gain in the fire and no loss in the city or the market). From then on every speed A/B runs in the city, the market **and the fire**, and the guard gets a short fire run.
  1. **The second card queue (a): 1 night, the A/B only** (3 alternating rounds, city and market, ceiling on/off, no frame generation, batches a frame logged; the tunnel with combat once). Go on to the shared pictures (kam0n4ik's image rule, at most 2 nights) only if the city gains at least 0.3 ms and the market and the tunnel do not lose; else park it.
  2. **Card work (b): first read the per-pass card times already logged (no run)**; build only a pass that costs at least 1 ms here (the copy shader, the particle sort, the drawing in front of the particles' batch), at most 2 nights each; keep only a frame gain of at least 0.3 ms.
  3. **Translate once and reuse (d), for the walker-bound market: 1 measurement night** (how much of the market's translating repeats from frame to frame); build (at most 4 nights) only if the repeats are at least 30 % of the translating time; keep only with the market's walker 1 ms faster on a replay A/B.
  4. **Small walker cuts (f): fillers only**, each kept with a replay A/B of at least 0.15 ms.
  5. **The walker on several cores (c): not before milestone 4 has ended** and the city is at 120 (it is the road to 144, needs Codex's task 39 first). **An engine-level drawing path (e): no** (two other ports' rebuilds gave 0 FPS).
- **Hard stop:** if the city is not at 8.3 ms (120 FPS) and the fire at 90 FPS or more (DLSS Quality) when items 0-3 have used their boxes (about Sunday 13/12), speed is frozen, and the owner is told the fire's number first (the game's first scene must not be left at 62 without his word): the number is recorded and the nights go to the bugs of his playthrough until the story is done; 144 comes back after milestones 4 and 5.
- **Usage:** the weekly limit was at 81 % on 07/12 (the stop is 90 %, reset Wednesday 09/12): before the reset, only item 1 and the reading of item 2; building after the reset.
- Where the others stand (Pesquisa, 07/12): axylpup's shadPS4 build ~140 in the city on a 13600K + 4070 Ti SUPER (~95 on 6 cores); issn_pc 90-105; Castlesea 67-71; kam0n4ik 48-50; iss_pc ~30 (benchmark, RTX 2060); no port publishes a night-market number. Ours: ~108-111 in the city, ~99 in the market.
6. **Last: trophies.** The game asks for them and the port answers yes with nothing behind it; nothing depends on them.

State on 06/12 morning: milestone 1 is done (the guard, with frame generation really running under `-Focus`, passed a full run; publishing takes only its PASS; the Julgador reviews every step). Milestone 2: the 30-minute guard passed full screen at 1920x1080 with frame generation (card memory peak 5.0 of 7.2 GB, flat); the owner's own long session is the other half. Milestone 3 step a: the cheap batch cut lost; the second card queue's step 0: the particle work runs 0.55 ms a frame on the card against a 1.4-1.8 ms wait, so at most about 1 ms is waiting (only the part behind the drawing is a second queue's to win); its conflict census found that the game never orders its particles and drawing by card waits, so the next night runs a ceiling; plan with the Julgador's must-haves: `local\handoff\work\second-queue-ceiling-plan.md`; see the CHANGELOG.

Card-memory leftovers (only if Milestone 2 shows the card still fills): texture pixels read from the game's pages instead of the card's copy (~0.9 GiB), residency when a program reads instead of when the game writes, a miss bitmap for reads the port cannot follow, texture blocks given back.

**State on 04/12/2026 (evening).** The owner is replaying from a new game (saves are handled in the launcher now: Settings > Game and saves) and marks with F8. Done today: the cloth solved 30 times a second with its output collided with the body (`cloth_fixed_step`, `cloth_step_hz`, `cloth_output_collision`), the port's question window in the standard look, the Heal / Execute letters centred and sprayed, a sprayed block for every key. Waiting on him: an F8 at the push-the-car prompt (before pressing), the white ground if it ever shows again, another shot of the Space Needle cut-scene if the smoke over the blur was not the game's own movie (mark 291636 is). **Speed** (his decision of 04/12: the approach is the main session's to choose, the goal is 144 FPS; runs only while he sleeps): 1. memory tracking by page protection (`local\handoff\work\71-tracking-by-protection.diff`, `gpu_track_protect`, audit mode first), 2. the hot sweep narrowed (task 68), 3. the walker on several cores (plan and census of task 72), 4. the card. Numbers: market about 10.7 ms, city 9.2, tunnel 8.5, rooftop 10.0 (DLSS Balanced).

**Speed, 04/12/2026 (dawn).** Speed work restarted. Night market live 10.85 -> 10.76 ms with `gpu_stage_copy_helper` (the staging copy of written pages on two threads). The memory look is counted by kind (`gpu_look_counts=1` with `gpu_times`): of about 1 ms a frame of write-watch questions in the market, 0.43 ms finds every written page and 0.57 ms finds nothing; cutting those is the next speed step (Codex task 65: `gpu_ask_once`, `gpu_late_done`, each with an audit mode), then the gates and a live A/B. Dropped as no gain: task 45 F6 and F9, task 44 L2 and T1 (CHANGELOG 04/12 dawn).

**State on 03/12/2026 (night).** The owner plays the US copy through the launcher and reports with F8. Of his reports of 29/11: fixed are the finished stencil missing on a wall (number format 6), mission icons seen through walls and the doubled mission marker (both: world icons now test the scene's depth with DLSS/FSR), the clothes above 60 FPS (fixed-step cloth, his eye still to confirm at 144), the keyboard key for the ultimate and for the touch pad prompt, and the Xbox View button now holding the touch pad (drain; not tried with a controller).

Open, in this order:

1. **White ground in long sessions** (alley, ferry terminal planters and plaza: a ground surface showing a bright blurred picture or a mirror image). Not reproduced, cause unknown. Ruled out with his save at the terminal: number format 6, texture slots running out, a short session, 20 minutes standing, a walk, wetness, puddles and the rain preset forced. A guard is in (block-compressed textures are never read as an old picture) but Codex's check of his marks (answer 59) does not support that reading. His next F8 on it carries the place, the weather values and eight whole frames to replay; `--moment_texture_slots=1` adds what every draw's textures hold; `--forget_freed_pictures=1` logs the game freeing picture memory.
2. **The obelisk cut-scene** (his mark 290585). Its missing bokeh highlights are in since 03/12 (`pixel_stores`, checked in the stencil mini-game's close-up). The cut-scene itself has not been seen with it: not reachable by a test; his next F8 there records eight whole frames.
3. **Prompt pictures:** the push-the-car prompt near the start (fixtures `push-car-us-2026-11-29-a/b` load at the fallen trees just before it; task 37 says its finger art is not bound to a painted picture), T+arrow prompts on the keyboard.
4. **The burnt car's smoke** (fixtures `car-smoke-us-2026-11-29-a/b`): a PS4 or legacy picture of the same car is needed to say what is wrong.
5. Codex: tasks 55 (code audit of 28/11, part 2) and 56 (two failing unit tests) queued; task 34 (input recording driven by the game's clock) answered and not brought in.
6. Then speed again (goal 144 FPS; table in skill `secondson-speed`).

The clothes: solved 30 times a second at any frame rate since 04/12 (`cloth_fixed_step`, `cloth_step_hz`); the owner confirmed Betty's dress at 60 and Reggie's jacket with no limit. Left: his look at Betty with no limit.

**From 28/11/2026 ~14:00 (the owner's decision): the main session's own work waits until Wednesday 02/12.** Until then only Codex works, through its queue (`local\handoff\night-queue.txt`: the studies of the game first, then tasks 42, 37, 40, 38); the main session checks each answer when it arrives (is it whole, are its main claims true), records it and tells Codex to go on. Left for Wednesday: the review of 28/11's items 2 and 3 and its nits (item 5 closed on 28/11) (`local\handoff\review-2026-11-28.md`), then speed. Meanwhile the owner plays from a new game. **Earlier on 28/11: speed stays as it is until at least Wednesday 02/12; the rest of the game comes first.** The plan of 28/11 is `local\handoff\PLAN-2026-11-28.md`. In order: the owner plays from a new game (the play saves were set aside in `local\user\savedata-before-fresh-start-2026-11-28`) and reports what breaks past the night market (done on 28/11: both copies, EU and US, run through the launcher; the window and launcher restyle); Codex's studies of the game, then task 42 (the pictures the lighting reads as white); milestone 6 (language and DLC with the US copy, particle sorting, graphics options, interface at 1080p). Settled on 28/11: the five refused programs (four are PS4 Pro versions the game never runs here; the fifth, round blur highlights in cinematics, waits for a scene that uses it); the "dark tones too bright" item was void (a measuring error of 25/11); DLSS is now tried again after it stops (cd383e8). After a change of the renderer: `.\tools\replay.ps1 -Name all -Check` (AGENTS.md).

Older notes below.

Use the vertex and compute input reports to investigate any recurrence of the 720-line tunnel discrepancy. If the new three-second window-image warning appears during play, trace acquisition and presentation around the reported frame. Establish the PS4 pad timestamp origin with a console trace if the need to align that clock arises.

If a condition-variable destruction warning appears during play, trace the guest caller and its active waiters. A console trace would establish how Sony's libkernel handles that case.

Capture the 150-second city walk with the three timeline options enabled and measure pack lead times. Compare the same walk with all four options off against the pipeline build before the debug layer.

Run the before-and-after 150-second city walk (save 10, `--pad_walk=40`) with the GPU free. Compare draws skipped for pipeline preparation, keep window pictures and check the Vulkan and interpreter reports.

Use the PS4 recordings to compare the durations of fades, effects and scene transitions at different frame rates.

Compare the left, middle and right Brightness settings on the PS4 with port captures to confirm the VideoOut gamma exponent.

**The owner's goal (21/11): the game smooth at 144 frames per second at least (6.9 ms per frame).** Where it stands on 27/11: see "Current state"; the next cuts of the walker are listed in `local\handoff\answers\45-walker-draw-cost.md` (the register-packet fast path, inline compares, a pipeline cache) and `44-stop-points.md` (fewer batch cuts). The text below is of 21/11. Today (21/11, morning): about 77 in the market at night (13.1 ms), 88 in the city standing still (11.4 ms), 80 on the rooftop (12.4 ms) and 86 in the tunnel with combat (11.7 ms). In all four, the card (9.2 to 10.2 ms) already works more than the reader (6.6 to 9.5 ms). It is not a limit of the PC (Ryzen 7 9800X3D, RTX 4060): the weight comes from translating. In the market (21/11, morning), the reader takes about 9.8 ms per frame inside the game's calls, the game's own work about 3.4 ms and the card 10.2 ms, at the same time; the look at the whole memory takes 2.15 ms on a helper.

### ~~Before step 1: two fixes found in the review of 21/11~~ (done on 21/11)

- In a frame with no batch at all, the next frame's look at the whole memory starts on top of the previous one, which has not been used yet: the pages the previous one found are lost and the main thread waits for it to finish. Fixed: while there is an unused look, another one does not start (in both modes).
- The analysis of the programs (what each draw reads) does not forget the registers written by some of the card's instructions (`v_readlane_b32` and others that write to scalar registers): a read through such a register can be followed to the wrong place. No defect seen because of this. Fixed: the analysis forgets the register written by `v_readlane_b32` and by `v_readfirstlane_b32`, also in the long form (VOP3).

### The order agreed with the owner

1. **The game and the port working at the same time**, instead of one waiting for the other (the old build does it this way: 107 to 113 frames per second in the city). Plan in [docs/game-and-port-together.md](game-and-port-together.md).
   - Done on 21/11: the measurement (the whole look, 2.15 ms in the market, finds nothing the batches do not find: `--gpu_look_audit=1`) and the look that only reads the marks (`--gpu_look_read_only`, ready and off).
   - Done and measured on 21/11: the command reader on its own thread (`--gpu_reader_thread`, off; removed on 24/11, it is in the git history up to commit `0c981f2`; it was tried again in a worktree on 27/11 and lost again, so it is still not in `dev`). The ceiling of this step is about 1.2 ms, not 3 ms: after waiting for the card to finish the compute work, the game runs a stretch that depends on that result and does not run alongside. In the market, turned on, it still loses (15.5 against 14.7 ms). **This step steps aside**; it comes back when the rest is cheap enough for that 1 ms to count.
   - Measured again on the morning of 21/11, after the other improvements: it still loses (14.49 and 14.24 against 13.49 and 13.93 ms), because the first batch of the next frame now waits for the look at the whole memory (1.6 ms).
   - If that is not enough: the "alarm on the drawers" (`docs/tracing-by-protection.md`, shelved on 20/11), which removes the whole look for good, but needs a change of rule in `AGENTS.md`.
2. **More work on helper threads.** Done on 21/11: working out what each draw reads (`--gpu_touch_thread`), recording each draw's commands (`--gpu_record_thread`) and handing the batches to the card's driver (`--gpu_submit_thread`); what is left on the main thread also got cheaper (only the memory the programs read, `--gpu_touch_analysed`; the same answer as the previous draw, `--gpu_pixel_memo` and `--gpu_target_memo`; the helpers' counters each in its own piece of memory). What still weighs on the reader, by the market measurements from late in the night of 21/11 (draws 5.6 ms in total): choosing the pixel programs (2.2 ms per frame), the recording notes (1.1 ms) and the vertex programs (0.9 ms); outside the draws, finding and carrying the written pages (about 1.8 ms) and the compute work (0.7 ms). Of the game's roughly 3 ms, 0.86 ms are the game waiting for the card to finish the compute work it has just sent: at the start of each frame the card is still at the end of the previous frame (`docs/game-and-port-together.md`). A faster card at the end of the frame (DLSS) also cuts this wait. A next candidate: the helper that already works out what each draw reads could also ask Windows about those parts right away, instead of the reader asking at the end of the batch.
3. **DLSS** (the owner's request on 21/11). Still missing in the port. It helps the card's speed, and the old build's did not turn out well. Plan and facts in [docs/dlss.md](dlss.md): what the old build already knew about the game (the SMAA T2x, the jitter, the eight values of the render size) and the research of 21/11 in the community (the emulated Bloodborne, which the owner considers the most advanced project of the scene, and another port of Second Son itself). In the market, the heaviest place, the reader still holds the frame back and DLSS would give little; but in the lighter places the card already holds it back: in the tunnel with combat, drawing at 720p (`--render_height=720`), it goes from 86 to 122 frames per second (21/11). Decided on 21/11: NVIDIA's code goes in through a separate bridge DLL (`dlss-bridge\`, MIT license), loaded at run time.
   - Done on 21/11, with no NVIDIA code: the test `--render_scene_height=N` draws only the scene with fewer pixels and the game's last pass enlarges it to 1080p, with the interface sharp (the PS4 Pro's path, where DLSS goes in); at 720p, the tunnel with combat goes from about 86 to about 122 frames per second and the market from 75 to 81. The end of the frame is already mapped in `docs/dlss.md` (the motion vectors, the SMAA T2x resolve, the last pass). Next, DLSS in place of the resolve and the last pass, and the port's own jitter.
   - Done on 21/11: the `ssn_dlss.dll` bridge starts NVIDIA's NGX on the port's Vulkan device (`--dlss=quality`); the CUDA memory trap does not show up here. The sizes for 1920x1080: Quality 1280x720, Balanced 1114x626, Performance 960x540. The facts from NVIDIA's guide are in `docs/dlss.md`. Missing: the port's own jitter, the motion vectors, DLSS in place of the resolve and the last pass, the modes and the final picture at the screen's size.
   - Done on 21/11: **DLSS in the game** (`--dlss=quality`). The scene's depth is kept when the vectors pass ends; in the last pass, DLSS completes the scene to 1920x1080 in a picture of its own and the game's pass reads it in place of the scene. Validation with no messages, the right picture in the tunnel with combat; DLSS costs about 1.5 ms of the card in Quality. Missing: the history reset in menus and loads, the other modes and the final picture at the screen's size.
   - Done on 21/11: the texture bias in the shifted draws (log2(render/output) − 1, the value from NVIDIA's guide: −1.58 in Quality).
   - Done on 21/11: the port's own jitter. The game's SMAA T2x jitter goes (one instruction of `CameraJitter`, found by kam0n4ik's port) and the port shifts the scene's draws (Halton, 18 positions in Quality), passing the same value to DLSS. About 4,170 shifted draws per frame in the tunnel; validation with no messages.
4. **Measure what is left.** Then, in this order:
   - translate the card's programs better: the lighting one takes 2.76 ms of the 4.17 ms of compute in combat and the driver compiles it with 80 registers per thread (`--gpu_pipeline_stats=1`); cleaning up the translated code in a generic way did not help (20/11). Each of its instructions carries a choice that keeps the old value in the lanes that are off; removing them all at once is no use for measuring (21/11: its loops end by turning lanes off and it became 5 times slower). The next step is an analysis per stretch of the code, or the card's profiler (Nsight) on this program;
   - cut the card's waits between passes: it stands still about 29 to 32% of the frame at barriers (Nsight, 20/11); joining format changes into a single barrier changed nothing;
   - last, if still short: build the PC's commands directly where the game decides what to draw, at the level of the game's engine, without going through the PS4's lists. It is the largest gain possible, but it is specific to this game and a project of its own.

Recompiling the game's code is not worth it: it already runs directly on the PC's processor (about 3 ms per frame).

### Also open (outside the speed order)

- **Concrete picture defects** (they come before color, the owner's request on 21/11). No open report from the owner. Only leads remain, with no visible defect tied to them: the smaller levels of the 64×64 particle atlas are not used (joining them changed nothing in the rain, 19/11); a stack of 4 shadow masks at `0x1108420000` and a depth one at `0x1100510000` that no pass draws and that are zeroed; 4 textures read as zero ("2D in blocks" stacks that no pass draws).
- **Indirect drawing with the number of draws coming from memory** (DRAW_INDEX_INDIRECT_COUNT_MULTI): not seen yet in the scenes; counted in the log if it shows up. Check particles and explosions in a fight (the city save). (Milestone 4.)
- **Instructions the translator still refuses**, in the whole game (census `--scan_packs=1 --scan_translate=1`): 4 programs remain, all compute, written in the encoding of the next generation of cards (an operand numbered 249, which the regular PS4 does not run). The fifth, the bokeh highlight pixel program, is translated since 03/12 (`pixel_stores`). (Milestone 4.)
- **Automatic comparison with the interpreter** (`docs/compute-check.md`): compute done; missing are the programs that read textures (7 on save 06), the lockstep one (1) and, in other scenes, barriers and atomics of the group memory; pixel programs: not started yet; vertex programs: 7 of save 06 are left out because the interpreter does not know one of their instructions. (Milestone 4.)
- **Preparation for the first run.** With `--gpu_prepare_at_start`, startup prepares the shipped graphics recipes before the first frame. The code store falls back to the game's packs for vertex, pixel and fetch code. Programs that use their PC as data keep that address in the recipe. Still to measure are cold startup time and skipped draws on the timed city walk.
- **Controller:** the motion sensor exists since 21/11 (DualSense and DualShock 4, wired or Bluetooth: their gyroscope and accelerometer; with no sensor: on the Xbox controller, a sensor mode turned on with L3+R3, A held = sideways, X held = shake, right stick aims, left stick = a finger on the touchpad; outside the mode, d-pad up also presses the touchpad on the left, to drain; Back/View (changed on 26/11: it used to press the right half) is a finger resting on the touchpad that the right stick moves while View is held, a tap under 250 ms is a press of the right half, and d-pad up with View is two fingers; on the keyboard, fixed keys with no mode, Z held = sideways, X held = shake, the mouse aims while Z or X is held, M = Options; T held puts a finger on the touchpad that the mouse moves), not yet checked by the owner in the graffiti tutorial. The DualSense and DualShock 4 touchpad passes on the real fingers (up to two, sliding and holding) since 21/11. The sound of the controller's speaker plays along with the main sound since 21/11. The vibration also goes to the Xbox controller, and the color of the controller's light goes to the DualSense and DualShock 4, since 21/11. (Milestone 5.)
- **Sound:** always plays (checked by the logs); the PS4's audio decoding library (Ajm) is not asked for in the tested scenes. Still to check the quality by listening. (Milestone 5.)
- **Overall color** (left for later at the owner's request on 21/11): the port comes out a little more contrasted and saturated than the old build, with steps in smooth gradients. The light picture (16 bits) arrives smooth at the final tone mapping and the difference is born there; the exposure and the contrast and saturation parameters have not been checked yet. The old build replaces the game's temporal anti-aliasing with DLAA, which smooths gradients. A real reference since 21/11: a 4K photo by the owner on a PS5, at the start of the tunnel fight, very close to the old build. (Milestone 4.)
- **Code audit of 24/11** (all findings handled on 24/11, see `docs/audit-2026-11-24.md`). Still open: (a) render pictures are never freed; the shutdown report now gives their card memory (`pictures drawn into, N MiB`): measure it in a long session (an hour, several places) before deciding to free unused ones; (b) an idea kept for later at the owner's request: moving the caches kept between runs (about 2,700 lines) out of `renderer.cpp` into a file of their own, which needs the renderer's internal state in a shared header first.
- **Code audit of 28/11:** done (part 2 on 03/12, CHANGELOG). Left from it: a forced failure of a texture's re-send has not been tried on the card.
- **Two unit tests that already fail** (found on 28/11, their files untouched that day): `memory_addrspace_test` 13 of 194 (commit and protect on 4 KiB pages) and `misc_test` 3 of 1144 (`%#o` of zero and two lengths). Look at whether the code or the test is out of date.
- **Milestone 6:** particle sorting, a pace above 60 frames per second by default, language and DLC, interface at 1080p, graphics options and launcher (`docs/PROJECT.md`).
- **FPS counter** (the owner's request on 20/11): done. `--show_fps=1` draws the frames a second in the top right corner (since 28/11 a pill in the launcher's card colour, with the digits and "FPS" in Bahnschrift SemiBold; it was white digits on a dark plate; `src/gpu/fps_counter.cpp`); the launcher turns it on by default ("Show FPS"). Not done from the request: choosing its position.

The flicker test (`.\tools\flicker_test.ps1`) stopped being routine on 21/11: only if flicker shows up in a picture or in a report from the owner (`AGENTS.md`).

### Already done (details in the CHANGELOG)

- **Picture:** the flicker of the box on the pier (18/11); the semi-transparent stripes and the "half transparent" Delsin (18/11); the wet asphalt with no reflection, the black distant windows, the washed-out sky, the too-dark shadows and the light boxes of the infirmary (18 to 20/11); the dark stripes on the sea (the reflection's clip plane, 20/11); the owner's reports of 18 and 19/11 (white cars, wrong smoke, drops as white discs, a red screen at start, a yellow flash at the end of loading).
- **Hitches and late objects:** compute programs ready before the game; scene loading that only shows the whole frame; kept translations that belong to the translator, not to the build; vertex and pixel pipelines and translations kept between runs; the card unscrambles the new textures in the same batch as the draw (walking 150 s through the city, from 1,581 draws waiting for a texture down to 1). The hitch when turning the camera dropped from 60 to 88 ms to 25 to 33 ms (20/11). The owner said the late objects are "probably" solved (21/11).
- **Speed:** fewer waits for the card (18/11); fewer batches per frame and fewer state commands (19/11); the look at the whole memory off the frame's path (19/11); the freeze with narrow questions (`--gpu_sync_gap=2`) fixed (19/11); the card unscrambles the textures (20/11); cheaper draws (20/11); on 21/11, only the memory the programs read, working that out on a helper thread, recording the draws on a helper thread, the same answer (also with the same textures) and the same pictures as the previous draw, the helpers' counters each in its own piece of memory, and the look ahead in the commands only when some program is missing (in the market, from about 19 ms to 13.2 ms per frame). Dropped after measuring: pipelines shared by color blending, the whole look on several cores, waiting only for the batch that writes the page, skipping the memory lookup of repeated draws, the texture lookup remembering the last one, copying only the table words used, binding the game's memory once per batch as an index buffer, asking about a quiet part only once per game call, the look ahead copying only the registers it needs, and remembering the previous draw's vertex program.
- **Checks and tools:** the automatic comparison of the compute programs (16/11); `--cpu_samples`, `--gpu_program_times`, `--gpu_pipeline_stats` and `tools\speed.ps1`.
- **Saves and game:** backup copies of the saves; the system's save windows in a window of the port's own (the load menu works, 19/11); the 34 s delay before the first frame (16/11); the keyboard the same as the old build's and the mouse directly on the camera (20/11); keys changed inside the game, in the F1 window (21/11).

History: [CHANGELOG.md](../CHANGELOG.md). Instructions for agents: [AGENTS.md](../AGENTS.md).
