# Second Son Native: development notes

Port of **inFAMOUS Second Son** (PS4, update 1.07) to Windows, written from scratch.

The game's original code runs directly on the PC's processor. This project provides what the console provided: loader, system, graphics card (Vulkan), sound, controller and saves. The game is not included: you use your own copy.

- **Origin:** a new project, started on 14/11/2026. No code from another project is here; the projects studied are listed in [docs/PROJECT.md](PROJECT.md).
- **Branches:** `dev` (work in progress).
- **License:** GPL-3.0 (file `LICENSE`).

## Open now

The one list of what is open (rule 8 of `AGENTS.md`): defects, speed, the owner's pending things. History is in `CHANGELOG.md`; an item that closes leaves this table and its entry there says so. "Who" says whose move it is: **você** = the owner's (to test or decide), **eu** = the main session's. No dates are promised here. `tools\owner-page.ps1` builds the owner's page (`local\progress\painel.html`) from the last two columns.

| Item | State | Evidence | Para o dono | Who |
|---|---|---|---|---|
| Light trails at night with DLSS | the fire's ember streaks: fixed in 0.5.2 (DLSS and FSR); in `dev` the ceiling does it cheaper (its own row) | CHANGELOG 11/12 "the night run, three ways" | Os rastros vermelhos das brasas no incêndio sumiram na 0.5.2, com DLSS ou FSR. | você |
| Stamps on the far hillside (D1, his video of 11/12 17:18) | open, being worked (12/12): bright things passing in front of a far hillside (a neon-lit antenna; the neon dash's ribbons and particles) leave still copies on it for about 0.2 s, cut at the hill's outline; the judge sees the antenna and roof cases. New: a trail meter in the running means (`dlss_trail_meter`, the log's "trail meter" lines), a trail picture (`dlss_trail_view`), the hero's place in the log every 5 s, and F8 recordings that keep the means. A rooftop bench with neon shots raised the meter from about 1,400 to 6,000-16,000 for about 50 frames; `dlss_steady_lit_frames` (on in `dev` and his play copy, not released) cuts what was lit through a whole round and is gone: a third as many frames over the base, lights test PASS; but the trail picture shows the shot's burst and its swirling ribbons over the far city kept just as long with it as without (`out\proof\d1-compare-strip.png`): the counted frames it removes are near things the neon lit, which the depth of field mostly does not blur. `dlss_steady_phases` (on in `dev`, 9653fda): rounds count together only where their brightest frames line up; the burst's copies mostly gone in the trail pictures (`out\proof\d1-compare4.png`), the circled lamp one jump more (4, the limit). Not shown: the video's own case (copies along the path of things moving over a still far hillside); no bench reproduces it yet. The depth tag (`dlss_steady_depth`, off) is for the antenna and was never run on such a case | `local\handoff\work\d1-notes.md`; `local\handoff\judge\2026-12-12 d1 before check.md`; CHANGELOG 12/12 | Carimbos no morro do fundo (o seu vídeo da antena): vi e o Julgador viu também. Duas regras novas, já na versão 0.5.3 (publicada hoje, seus amigos recebem o aviso): a explosão do tiro de neon e as fitas girando quase não deixam mais cópia no fundo, com DLSS ou FSR em Qualidade ou Equilibrado (antes e depois no painel, no teste do telhado). O caso exato do seu vídeo (a antena) eu não consegui reproduzir. Se vir de novo, aperte F8 na hora. | eu |
| Light widths change while turning (D2) | the judge's reading of frames 47, 51 and 54: everything is smeared sideways by the same amount (windows, stone, the lamp's globes), the game's own motion blur on a fast turn; not reproduced on the bench | `local\handoff\judge\2026-12-12 d1 before check.md` | As luzes que engrossam quando você vira (D2): parece o borrão de movimento do próprio jogo numa virada rápida. Se o jogo tiver a opção de borrão de movimento, desligue e veja se some. | você |
| Small squares on the D.U.P. stencil figure | fixed in 0.5.0 (11/12): decals that read the picture they draw into now wait for the draws before them; the judge's OK; a wait only at the game's own flushes brings the race back (shown 11/12) | `out\proof\dup-squares\before-after.png`, on his page | Quadradinhos no estêncil do D.U.P.: consertado na 0.5.0; antes e depois no painel. Se você ainda vir, me avise. | você |
| The feedback-loop barrier's cost | about 196 waits a frame in the market, about 0.2 ms live (11/12); on the market recording 12/12 its cost did not show above the noise (0/1/scope-only/narrow within 0.23 ms). Tried: a wait only at the game's flushes (race back); 12/12 a rule by place would leave out at least a third as counted (65 of 196), at most about half, and a narrower barrier draws the same but was not faster. Left only if the cost shows in a clean live pair (needs the card to itself): the narrower barrier (`gpu_feedback_barrier=4`) first | CHANGELOG 12/12 "the feedback barrier by place" | O conserto dos quadradinhos custa pouco (cerca de 0,2 ms); duas formas de baratear não deram um ganho que eu consiga medir. | eu |
| A wall that flickers in the Market district | fixed in 0.5.0 (11/12) by the same barrier as the D.U.P. squares: his mark's recording gave a different picture at every play before and the same every play after (five of five on 11/12 too) | `out\proof\market-wall\before-after.png`, on his page | Parede que pisca no Mercado: consertada na 0.5.0. Se você ainda vir, me avise. | você |
| Smoke seen behind a roof | his two marks of 07/12 02:53 and 02:54 (the smoke drain on a roof in the fire) played from their recordings (11/12): the smoke column stops at the roof box's edge, as it should; the same with the new barrier; nothing wrong found that I can name | `out\proof\smoke-roof\two.png`, `m1-dlss-vs-off.png` | Fumaça atrás do telhado: revi as duas marcas e não achei o erro. O que estava errado nelas (fumaça passando por onde)? | você |
| Fire sharp over the dazed blur | compared 12/12 with his PS4 video of the opening (23/11, `Video Clips`, the first video, 552-566 s): on the PS4 too the near fires on the road stay sharp while the trees and cars behind are blurred, with big glowing discs when the camera shakes; his mark of 07/12 (`moment-105879`) looks the same way. Most likely the game's own look; the two pictures are not the same moment (`local\handoff\work\ps4-opening\fire-blur-port-left-ps4-right.png`, port left) | his session of 07/12; his PS4 video | Fogo nítido por cima do borrão no começo: no vídeo do seu PS4 o fogo perto também fica nítido com o fundo borrado. Parece ser o jeito do jogo. Se você achar que no PS4 era diferente, me diga onde. | você |
| Smoke of the burnt cars | open: not looked at; a PS4 picture of the same car is needed | fixtures `car-smoke-us-2026-11-29-a/b` | Fumaça dos carros queimados: preciso de uma foto do PS4 do mesmo carro para comparar. | você |
| Overall colour | parked at the owner's request (21/11): a little more contrast and saturation than the old build | `docs\PROJECT.md`; CHANGELOG 21/11 | Cor geral: deixada para depois, como você pediu. | eu |
| Speed measured without Parsec | live speed numbers (`tools\speed.ps1`) and A/B tests need the card to itself: Parsec was open all night (idle, encoder 0 %), and the rule is not to measure speed beside it without his word; waiting: the fire's `gpu_piece_draws` A/B (the judge's cheap test, CHANGELOG 12/12 "the fire's idle card gaps") | CHANGELOG 12/12 | Posso medir velocidade de noite com o Parsec aberto, quando ninguém estiver conectado? | você |
| Speed: city, market, fire | city about 9.15 ms (109 FPS) and market about 10.07 ms (99 FPS) at DLSS Balanced (05/12); the fire 62 FPS as the owner played (07/12, DLSS Quality); goal 144 FPS (6.9 ms) | `local\progress\speed.csv` (written by `tools\speed.ps1`) | Velocidade: cidade cerca de 109 FPS, mercado 99, incêndio 62; a meta é 144. | eu |
| The card waiting about 1.8 ms a frame in the fire | 12/12 reading (CHANGELOG "the fire's frame is a chain"): of the 14 ms, the walker's real work ~7.8, the walker waiting for the card ~2.4, the game's real work ~1.3, the game waiting for its ring results ~2.5 (in one frame of ten the ring batch waits ~5 ms behind drawing on the one queue); the card's 2.5 ms of gaps wait for the processor. The upload ideas below would not move the frame; next: how much drawing sits ahead of the ring batch in the slow frames. Before: open. Found 11/12 with the sampler (`out\firesamples.log`, `local\captures\cpu-samples.txt`): the walker itself waits about 2.4 ms a frame in `FinishAll` inside `SyncMemory`, after the game's compute submits (`sceGnmDingDong`), about once a frame ("pace, full waits inside the looks: ~50 in 50 frames for a page in a buffer a batch on its way writes"): a page the game's processor wrote lies in a buffer a batch sent ahead also writes; the page is staged whole, so the batch's pieces must be back in it first, or its old bytes would go over them in the card's copy. Step 0 of the judge's order (`gpu_late_done`) gains nothing, and the met batch is the newest one in about 80 % of the waits (the rest finished): a narrower wait wins nothing. Its ceiling, measured with the test switch `gpu_late_met_skip`: about 0.2 ms a frame (the walker saves 2.6 ms and the game's own wait for its compute results takes 2.4 of them back): the memory work (no wait with the staged bytes laid after the batches in flight, or iss_pc's byte-range merge) is not worth it in the fire (the fire is held by how soon the card hands the game its compute results; a walker saving that does not move the card goes the same way, so measure the game's own time with it). `--gpu_late_met_skip=1 --compute_check=1` in the fire (11/12, `out\skipcheck.log`): compute_check reports nothing with the wait skipped (157 programs, 34 differ only in rounding, 0 inputs differed); whether any stale piece was laid in that run was not measured, so either the check does not see them or there were none: a fix of this wait would need a test of its own (a hash of the card's copy of the met pages against the game's, after the batch); opinions in `local\handoff\judge\2026-12-11 opinion fire wait.md` and `local\handoff\research\2026-12-11 fire wait.md`. Before that: each batch reaches the card only after the walker staged its pages and handed it over (0.7-1.6 ms) plus the hand-over (~0.6 ms); next: stage the next batch while the card runs, or copy on the transfer queue; not built | CHANGELOG 07/12 "the fire's idle card time split" (`out\fire-gaps4-1.log`) | A placa fica parada cerca de 1,8 ms por quadro no incêndio esperando o port: conserto planejado, não feito. | eu |
| Hand the open batch to the card when it is idle | the weekly research (16/12, `local\handoff\research\ports-weekly\2026-12-16.md`): another Second Son port sends its open batch as soon as every earlier one is done on the card (combat +10.8 %, city +6.8 %); the port hands over only at stop points or every 512 draws, and in the fire the card waited about 0.66 ms for the walker to hand a batch over. Next: measure that gap in the fire, city and market, then a live A/B (a night with the card free) | research report above | Ideia de velocidade vinda de outro porte: mandar o trabalho para a placa assim que ela fica parada. Vou medir numa noite. | eu |
| The second card queue | parked: build 2 is safe for copies and fills and gains nothing (06/12) | CHANGELOG 06/12 "the second queue, build 2 done" | Segunda fila da placa: testada, não deu ganho; parada. | eu |
| FPS drops when looking back while the place loads | read from his session of 08/12 02:22 (two marks, the log; no run): no hitch apart from the two marks themselves (1.4 s each); a steady lower rate in that direction: about 98 frames a second while the save loaded (9,000-9,600 draws), about 74 after he turned (7,600 draws). Run at his first mark (12/12, `hero_put` -70809,-53827,2733 facing 28, another save of his at night, DLSS Quality, card times on, a 180-degree turn at 50 s; `out\lookback.log`): before the turn 9.4-9.9 ms (card 7.6-7.9, about 7,600 draws), after it 9.1-9.3 ms (card 7.5, about 3,600 draws): no drop; the frame follows the card. His drop came while the place was still loading, which a placed hero on a loaded city does not repeat | `local\logs\sessions\2026-12-08 02.22.53\ssn.log` (`python tools\hitches.py`); `out\lookback.log` | Queda de FPS ao olhar para trás: no mesmo lugar, com a cidade já carregada, não caiu (de 103 para 108 FPS ao virar). A sua queda foi enquanto o lugar carregava. Se acontecer de novo depois de carregar, me avise com F8. | você |
| Old pipeline records in `local\cache\compute\graphics\` | since 0.5.0 no longer written while the start prepares the lists (every player's case: they were never read then); what is already there stays: it is outside the translations folder you named, so deleting it is your call (on this PC 5.3 GB; a player's size not measured, likely far smaller) | the judge's opinion of 11/12 on old translations | Arquivos velhos de efeitos em outra pasta (`graphics`): o jogo não cria mais; os que já existem ficam. Quer que o jogo apague esses também? | você |
| 0.1.1 and 0.1.2 have no update check | no technical channel reaches them; a message is the one way. Ready to paste now that 0.5.0 is out: `local\handoff\friends-message-0.1.x.md` (the update by hand from a real 0.1.2 was tested); `tools\reports.ps1` says OLD COPY for a report from such a copy | CHANGELOG 11/12 | Amigos na 0.1.1 ou 0.1.2: a mensagem para você colar está pronta em local\handoff\friends-message-0.1.x.md; já pode mandar (a 0.5.0 saiu). | você |
| The reports receiver's address is public | open: with the repository and the testers' zip public, anyone can send reports (limits: 10 a day per sender, 800 MB waiting, 30 days) | judge report on f365c5c (note 2) | O endereço de relatórios agora é público: qualquer pessoa pode mandar relatório (há limites). | você |
| Textures glitching or flickering | not found in his material (11/12): his 47 F8 marks show no texture that flickers with the camera still; the logs show two leads, not confirmed as what he saw: in city marks 20-51 draws a frame read a screen-size 8-bit picture the port cannot read (white stand-in), and objects left out for one frame (waiting for a texture) or 14-51 frames (waiting for a pipeline) | `local\handoff\work\textures-1.8-survey.md` | Texturas bugando ou piscando: não achei nas suas marcas; o conserto dos quadradinhos do D.U.P. pode ter resolvido parte. Se acontecer de novo, F8 na hora. Onde foi (cidade, missão, lugar)? | você |
| A long session past the car cut-scene with frame generation | to check by the owner | CHANGELOG 06/12 | Uma sessão longa depois da cena do carro, com geração de quadros ligada. | você |
| Pictures never freed | measured 11/12 on his longest recent session (08/12 04:01, 53 min 45 s, US copy, DLSS Quality): the pictures drawn into grew in steps 295 → 522 → 653 MiB (new places), the port's card use 4767 → 5257 MiB of the 6677 to 7188 MiB Windows allowed on the 8 GB card (1.4 GB of room at the worst); flat between the steps. Not a problem on this card in an hour; a smaller card or a whole playthrough not measured. Freeing them waits for a case that runs short | his session log `local\logs\sessions\2026-12-08 04.01.16\ssn.log`, the 10-second "card memory:" lines | Imagens desenhadas nunca são liberadas: numa sessão sua de quase uma hora chegaram a 653 MB, sobrando memória na placa. | eu |
| Trophies | last: the port answers yes with nothing behind it; nothing depends on them | `docs\PROJECT.md` | Troféus: por último, como você decidiu. | eu |

## What the port is now

The whole game was completed at 100% in the port on 08/12/2026 (the owner, US copy, DLSS Quality). It runs either copy (EU CUSA00004 or US CUSA00223) with update 1.07, through the launcher, with DLSS or FSR and frame generation, sound, videos, controllers and keyboard and mouse. The released version is 0.2.2 (`docs\release.md`). The disk writes of its caches are measured and small (`AGENTS.md` rule 5). Speed numbers: `local\progress\speed.csv`. Everything before is in `CHANGELOG.md`.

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

### Backup of local\ (10/12/2026)

`local\` is not versioned and holds things that cannot be made again (the owner's kept recordings and F8 marks, saves, analyses, plans). `.\tools\backup-local.ps1` copies them to the folder named in `local\backup.json` (`{ "destination": "..." }`; on the owner's PC `F:\Backup\Second-Son-Native`), keeping each file's path under the project's root. It only copies new or changed files and never moves or deletes anything, in the project or in the backup. The scheduled task **SSN Local Backup** runs it every day at 06:30 (as soon as possible after a missed start; current user; no window). Each run's log is in `local\logs\backup\`, the last line `OK` or `FALHOU`. The list of what is copied is in the script and changes only at the owner's word. The first copy was 75.3 GB (CHANGELOG 10/12).

### What is kept on disk (10/12/2026)

Every first-level item of `local\`, `local\captures`, `local\cache`, `local\handoff`, and `out\`, has a row in [local-folders.md](local-folders.md): who writes it, what for, its class (OWNER, PERMANENT, MANAGED, TEST-HOME, SCRATCH, UNKNOWN). `.\tools\housekeeping.ps1` reports on it (what SCRATCH would send to the quarantine after 14 days, UNREGISTERED items after 7 days, the F8 marks, the quarantine's batches, the worktrees, the cache of translations) and keeps its report in `local\logs\housekeeping\`; `-Apply` moves what the report shows as leaving, only when no game is open, the last backup log is under 48 hours old and ends in OK, and no row is UNKNOWN (task 4). An item of `local\handoff\work` leaves only when no file names it (the search and its places: [local-folders.md](local-folders.md); the places outside the project are in `local\housekeeping.json`). The report starts with a Backup line (the newest log of `local\logs\backup` and the scheduled task, with a warning). `-Quick` lists only the UNREGISTERED items; `-EmptyBatch <date>` shows a quarantine batch's files, and with `-Files <that count>` deletes it (at least 7 days old, on the owner's order naming it), keeping its manifest as `local\quarantine\emptied-<date>.txt`, written before the delete. `build.ps1` prints, before its last line, one `UNREGISTERED:` line per item without a row, a warning when the last housekeeping report is missing or older than 7 days, and `JUDGE: <n> commits since the last verdict` (commits on `dev` that change more than `.md` files, newer than the newest report in `local\handoff\judge`); none of these fails the build. It also names each script of `tools\` that can wait over 120 s without `tools\wait.ps1` (`Wait-For`: a ceiling, a line every 15 s, TIMEOUT and an error), the one way a script waits since 10/12/2026. The rules: `AGENTS.md` rules 6 and 7, "Housekeeping" and "Review checklist". Old translations: `.\tools\cache-retire.ps1`. Nothing is deleted; the quarantine (`local\quarantine\<date>\`, with `manifest.txt`) is emptied only on the owner's order.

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
- The cloth (dresses, jackets) is right at any frame rate since 04/12/2026 (the owner's eye on Betty's dress and Reggie's jacket): above `cloth_step_hz` (30) frames a second `cloth_fixed_step` solves it 30 times a second and blends between the solves, and `cloth_output_collision` keeps the blended cloth out of the body. `--cloth_fixed_step=0`, `--cloth_output_collision=0` and `--cloth_time_scale=0` turn the parts off (tests).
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
- **Retiring old translations** (10/12/2026). The port writes `translations\last_used_<stamp>.txt` (the date, at most once a day) when it starts with that translator. `.\tools\cache-retire.ps1` reports, per stamp, its last use and its files; with `-Apply` it moves the translations of stamps not used in 14 days (and those in no list) to `local\quarantine\<date>\` with a `manifest.txt`. Nothing is deleted; the quarantine is emptied only at the owner's order. In a project copy the port itself never moves or deletes a translation of an older version (it only removes the older `prepared_*.bin` bundles when it makes a new one). **A player's copy** (a package: no project folder above `ssn.exe`) deletes them by itself since 11/12/2026 (the owner's order): at the start, before the run writes anything of its own translator version, when another version's marks (`used_`, `last_used_`, `prepared_` of another stamp) are there, or `vs_`/`ps_` files with no mark of this version, it deletes every `vs_`/`ps_` file, this version's `used_` list and the other versions' marks, only the files directly in its own `translations\` folder, never this version's bundle, never through a link; one log line `kept translations of other versions: ...`. Rule and test: `src\gpu\translation_retire.h`, `src\tests\translation_retire_test.cpp`; `--gpu_cache_retire=0` turns it off, `=2` only logs. The pipeline records of `graphics\` are no longer written while the start prepares the lists (every player's case: they were never read then).
- **Pipeline lists.** Each pipeline is kept as a "recipe": the code hashes of the two programs, the card state the translation depends on and the pipeline's fixed state, without the translation. So the recipe stays valid when the translator changes: on the next run, the programs are translated again and the pipelines built with the new translation. The player's list is in `<user_dir>\gpu\pipelines.bin` (each newly seen recipe identity goes in once, with an `is in no list` line in the log) and the programs' code in `<user_dir>\gpu\code`; the list shipped with the port is `assets\pipelines.bin`. The translations of the last preparation are in a single file, `local\cache\<name>\translations\prepared_<translator version>.bin` (since 11/12/2026 another copy of the game keeps its own beside it, `prepared_<translator version>-<folders mark>.bin`), and the driver's pipeline cache in `<user_dir>\gpu\driver_cache.bin` (redone when it is from another card or another driver).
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

History: [CHANGELOG.md](../CHANGELOG.md). Instructions for agents: [AGENTS.md](../AGENTS.md).
