# CHANGELOG

One step per entry, with the date.

## 05/12/2026 (morning): the launcher's "Frame generation" choice

- Settings > Screen and picture > Performance: **Frame generation** / **Geração de quadros**: Off, AMD FSR 3, NVIDIA DLSS (each offered only when its files are beside `ssn.exe`: `ssn_fsr.dll` + `amd_fidelityfx_vk.dll`; `ssn_dlssg.dll` + `sl.interposer.dll` + `nvngx_dlssg.dll`), greyed with a reason when the upscaler is Off; passes `--frame_generation=off|fsr|dlss`; the Frame limit row says that 72 game frames make 144 on screen. NVIDIA's line adds that it makes pictures only while the game window is in front. Written by Codex (task 80, `launcher\SecondSonLauncher`: `AppPaths.cs`, `GameRunner.cs`, `LauncherSettings.cs`, `MainViewModel.cs`, `SettingsView.xaml`); the NVIDIA choice and its files added here (commit 89edc85).
- `launcher\publish.ps1` copies NVIDIA's frame generation files from the build folder (`ssn_dlssg.dll`, Streamline's `sl.*.dll`, `nvngx_dlssg.dll`, `NvLowLatencyVk.dll`).
**Checked:** `dotnet build` 0 errors; Codex's offline check (`local\handoff\work\80-launcher-check`, both languages, the real settings view): 26 checks pass, NVIDIA with and without its files included. **Not checked:** the row's look in a picture (`shot.ps1` pictures the top and the end of the page, not the middle); a play session started from the launcher with each choice.
## 05/12/2026 (morning): NVIDIA's frame generation (DLSS-G) runs in the port

**The owner (04/12):** "E um frame gen das suas respectivas placas de video? AMD e NVIDIA".
- `--frame_generation=dlss` (off by default; `fsr` unchanged): NVIDIA's Streamline in its manual-hooking mode makes the window's swapchain and presents one picture of its own between two of the game's. Written by an Opus helper and reviewed here: the new optional bridge `dlssg-bridge\ssn_dlssg.cpp/.h` (MIT; checks NVIDIA's signature on `sl.interposer.dll`, loads it at run time, no updates over the net), `src\host\dlssg.cpp/.h` (Streamline before the instance; the extensions, features and queues it asks for, only when the card offers them), `presenter.cpp` (queues, NVIDIA's own surface for the window), `renderer.cpp` (image views and usage handed over), CMake target `ssn_dlssg` (copies Streamline's DLLs, `nvngx_dlssg.dll`, `NvLowLatencyVk.dll` into the build folder only). Same inputs as the FSR path (depth, motion, picture without the HUD).
- Reflex is always on with it (NVIDIA refuses to generate otherwise: `eDLSSGStatusFailReflexNotDetectedAtRuntime`); `frame_generation_reflex=boost` adds boost.
- **DLSS-G makes pictures only while the game window has the keyboard focus** ("DLSS-G disabled: window not focused" in Streamline's log; not in NVIDIA's documents). Test runs on monitor 2 have no focus: a test must give the window the focus (`SetForegroundWindow` after an Alt press, from a job started before `shots.ps1`).
- A `dlss.fg` report every 5 s: presents, pictures, frames generated, status, whether the window has the focus.
- The NVIDIA App's model override (`SL_DLSS_OVERRIDE=1`) loads NVIDIA's own copies of the Streamline plugins from `C:\ProgramData\NVIDIA\NGX\models` in place of the ones beside the program.
**Checked:** city (save 10), DLSS Balanced, `vblank_hz=240`, window given the focus: from 22.8 s every 5 s "360 presents, 720 pictures (360 with 2 or more)"; pills 148 shown / 72 game; picture right (`out\dg4-60.png`). `--vk_validation=1`: 11 messages, all Streamline's own (its pacer command buffers and fake swapchain buffers, its pacer semaphore); the port's two (`VK_NV_low_latency2` without `VK_KHR_present_id`, `privateData` not enabled) fixed. `frame_generation=fsr` still starts. `replay.ps1 -Name all -Check`: same. Why the game holds at exactly 72 with it: the owner's NVIDIA App limits every program to 144 FPS (he confirmed 05/12), and that limit counts the shown pictures (72 + 72 made). **Not checked:** window resize, fullscreen, films, cut-scene cuts; no launcher choice yet; not in his play copy; shipping `nvngx_dlssg.dll` is allowed only inside the program (RTX SDK licence), `NvLowLatencyVk.dll` is not named in the Reflex licence's list.
## 05/12/2026: AMD's frame generation (FSR 3) runs in the port

**The owner (04/12):** "E um frame gen das suas respectivas placas de video? AMD e NVIDIA"; "Ele é um paleativo, mas ajuda".
- `--frame_generation=fsr` (off by default): AMD's kit makes the window's swapchain and presents one picture of its own between two of the game's, from the upscaler's depth and motion (after DLSS or after FSR). Written by an Opus helper on 04/12 and reviewed here (`fsr-bridge\ssn_fsr.cpp/.h`: a second export `SsnFsrGetFrameGenerationApi`; `src\host\presenter.cpp/.h`: the kit's swapchain, resize, the shown-pictures pill; `src\host\upscaler.cpp/.h`, `src\gpu\renderer.cpp`: prepare and the picture without the HUD; `src\gpu\fps_counter.*`: two pills; `src\core\runtime.h`, `config.cpp`: the setting).
- Why it did not start on 04/12 (code 3, `FFX_API_RETURN_ERROR_RUNTIME_ERROR`, before any swapchain, in every present mode): the kit was given one queue for its three jobs. The device now gets three more queues of the port's family when the setting is on, one per job; with fewer than four the setting says why it cannot start and the game runs without it.
- The bridge logs every command buffer the kit allocates, so the kit's validation messages can be told from the port's.
**Checked:** city (save 10), DLSS Balanced, `vblank_hz=240`: starts on the first try; FPS pills 120 shown / 90 game (about 108 without it); pictures right (`out\fg6-55.png`). `--vk_validation=1`: 16 messages, all from the kit's own objects (its command buffers, pipelines, pool, present queue), none from the port. `replay.ps1 -Name all -Check`: same. **Not checked:** the HUD with the kit's debug view, window resize and fullscreen, films and camera cuts, the pacing on the 240 Hz monitor, a card whose family has fewer than four queues, AMD cards; no launcher choice yet; not in his play copy.
## 04/12/2026 (night): the direction choice keeps the game's d-pad; a rebound direction shows its key; no spray hint on the keyboard

**The owner (04/12, the stencil art choice, F8 mark 25286):** "a estética desses botões n ta legal, ta ficando pra fora o antigo desenho. Refaz essas setas pra ficar parecido com o antigo ou ficar mais a par com o original"; "troquei a seta pra baixo na ult e n ta marcando la"; "Não acho que é necessario o popup de aviso pro spray, ja ta mostrando no jogo".
- The direction pictures (core_common 2906, 2907, 2910, 2919) no longer get key caps pasted over the arms: the game's painted arms stay and each gets only the key's symbol in a light sprayed look (`Prompts::PaintArmSymbol`): an arrow drawn in code for an arrow key, the key's stencil glyph otherwise; dark on a grey arm, white on a coloured one.
- `Gamepad::IconName` of a d-pad direction now takes the key the controls window shows on that row (the d-pad's four keys) before the direction's extra keys: his down, bound to V, showed the arrow that had become its extra key.
- The keyboard's spray can line at the bottom left is off (`spray_hint=1` brings it back); the Xbox line (L3 + R3 for the motion sensor) stays: nothing in the game says it.
**Checked:** his mark replayed without the game (`replay.ps1 -Name moment-20261204-210051-f25286 -Picture`, his own bindings): before / after / the game's own in `out\radial-before-after.png`: arrows on up, left, right, V on down. **Not checked:** in a run; the small "up" pictures (2910, 2919).

## 04/12/2026 (evening): the vest no longer sinks into the hero's torso above 30 FPS (cloth output collided with the body)

**The owner (04/12, a 60 FPS limit, save at 59%):** "A roupa ta ignorando a fisica ... do torso do Delsin, entrando pra dentro do peito intermitentemente, especialmente quando eu pulo"; three F8 marks in mid-jump (session `2026-12-04 19.02.13`: the vest is eaten by the hoodie under it).

**Cause (Codex's task 70, from the disassembly):** this morning's fixed cloth step. The game collides the cloth with 18 ellipsoids attached to the hero's bones inside its solver; above 30 FPS the port returns, on every frame, an array blended from the last two solves, which never went through that collision (and the solve itself gets targets of an earlier moment with the current frame's ellipsoids).

**Fix:** `cloth_output_collision` (on by default; 0 = as this morning). After the blend, each movable point that lies inside an ellipsoid of the current frame is pushed out along the ellipsoid's normal, as the game's own pass does (`src\core\linker.cpp`, up to four sweeps; pinned points stay). The 30 solves a second and the smooth dress are unchanged.

**Proof (EU save 34 at a 60 FPS limit, the hero running and jumping by script, `--cloth_step_log_at=42`, the new line "cloth.probe collision" counts the returned points inside the body):** without the fix, over 226 calls: 34.8 movable points of 240 inside on average, up to 84, up to 16.3 units deep. With it, 299 calls: 0.0 on average, at most 1, 0.03 deep. The game's own path (its warm-up solves) gives 0.005.
**Not checked:** his eye on it; Betty's dress and Reggie's jacket again with the collision on.

## 04/12/2026 (evening): button pictures keep the sprayed look: the circles' letters, and any key in the touch pad prompts

**The owner (04/12):** of the Heal / Execute letters: "deixa eles meio tortinhos e pichados igual ao quadrado, pra manter a estéticas. O f e y não tortos, mas pixados"; of the DRAIN prompt after he bound the touch pad to H (a clean key cap showed where the sprayed R block had been): "só ta na estética errada, deveria estar pixado".
- `RepaintSymbol` gives a circle's letter a sprayed look (uneven edges, thin patches, pinholes, uneven colour; the same every run) and turns the one standing for the square 5 degrees, as the game's square is drawn.
- Every key has a white sprayed block now (`assets\button-icons\spray\white\key_*.png`, `tools\draw_spray_badges.ps1 -Only all-keys`; one block a process, a second block in one run came out as noise). The touch pad plate, the scanner's finger key and the spray can's badges take the block of whatever key is bound (`SprayKeyOr`), no longer only R, Tab, T, Z and X.
**Checked offline:** `symbol_repaint_test` PASS ×4, sheet `out\execute-circle-sprayed.png`. **Not checked:** in a run.

## 04/12/2026 (evening): the letter of the Execute circle sits in the middle of the circle

**The owner (04/12, three screenshots of the Heal / Execute prompt with keyboard, Xbox and Sony pictures):** "o C fora de dentro, o X também, talvez pela forma que o Quadrado ta desenhado". He is right about the cause: in the game's picture (core_common 2207) the red square sits about 6 pixels of 128 to the right of and below the middle of the dark circle; a fat square hides that, a thin C or X painted on the square's place shows it. `RepaintSymbol` now puts a circle's new symbol (kind `kSaturated`: the Heal and Execute circles) on the middle of the opaque shape instead of the old symbol's box; the stencil blocks keep the old place.
**Checked offline:** `symbol_repaint_test` on both circles with key_C, xbox_x, key_F, xbox_y: PASS ×4 (0 pixels with the shape changed), sheet `out\execute-circle-centred.png`. New helper `local\handoff\work\extract-prompt-blocks.py` (a pack texture's level 0 by pack key; `out\rec1904\detile.py` puts 8x8-tile order into rows).
**Not checked:** in a run (the owner was playing; his next Heal / Execute prompt shows it).

**Also reported by him the same evening (open):** at a 60 FPS limit the hero's vest sinks into his torso now and then, mostly on jumps (his recording, sheets in `out\rec1904\`). Likely the fixed cloth step of this morning (blended offsets between the 30 solves a second are not collided with the body); Codex task 70 studies the collision volumes and writes the fix with a penetration count.

## 04/12/2026 (evening): saves from the launcher (start from zero, stored playthroughs); the port's question window in the standard look

**The owner (04/12):** "me faz um plano de como trocar o save pra começar do zero direto pelo launcher ... existe a janela de se criar um save dentro do jogo, tem auto saves vinculados ... mover e/ou excluir ... com a interface em ingles e portugues"; and of the save windows inside the game: "elas estavam no modo antigo, modo branco, sem nenhuma estética ... A ideia é ser um padrão". Plan approved by him (PLAU).

**Launcher** (Settings > Game and saves; `Core\SaveProfiles.cs`, `ViewModels\SaveRows.cs`, `launcher\README.md`):
- **Saves of this copy:** one row per save, newest first: the game's own line for it (the subtitle of its `sce_sys\param.sfo`), "Automatic save N" or "Manual slot N", date; **Delete** asks in the row and sends the save to the Recycle Bin.
- **Start a new game** ("Começar do zero"): asks in the page what to do with the current saves of the copy, the automatic ones included: **Store** (they become a stored playthrough in `local\user\save-profiles\<title id>\<name>`, name editable) or **Delete** (Recycle Bin, asked twice). The game then starts a new game.
- **Stored playthroughs:** **Switch to this one** (the current saves are stored first, nothing is lost), **Rename**, **Delete** (Recycle Bin).
- Every action is refused while the game runs, makes the usual zip first (`SaveBackups.Create`) and stops if that fails; saves are moved, so their dates stay (the game continues from the newest).
- The launcher's error notice is a window in its own look (`ErrorWindow.xaml`) instead of a Windows message box.

**Port:** the question window (`src\host\choice_dialog.cpp`: where to save, which save to load or delete, "save over this save?", the system's save messages) is drawn in the launcher's colours and type, as the controls window (F1): dark title bar, a small title line, the question, rows with a card and accent edge for the chosen one, the first button in the accent colour. Keys, mouse and controller as before. Its words follow the game's text language: Portuguese when the game shows Portuguese (`game_language` 16 or 17), English otherwise. The game's message dialogs (`src\libs\msgdialog.cpp`) are shown in the same window instead of only logged (this game opens one: its fatal read-error text, which now can be read; the dialog stays running as before).

**Checked:** `launcher\test-save-profiles.ps1` (38 checks on a temporary folder: store, switch back, rename, deletes, dates kept): PASS. In the launcher's window on a development root (`launcher\shot.ps1 -DevRoot ... -Press`, a copy of the saves, never `local\user`): the rows, "Começar do zero" > "Guardar" (savedata empty, a stored playthrough of 7 saves, a zip made), "Voltar para esta" (7 saves back), "Apagar" > "Sim, apagar" (one save to the real Recycle Bin); pictures in `out\launcher-saves\`. The question window without the game: `src\tests\choice_dialog_test.cpp` (list, yes/no, a long message; `out\dlg-*.png`).
**Not checked:** the question window inside a run of the game (the owner's next save or load shows it); the controller in it after the redraw (the code that reads it is unchanged); the error window's look; deleting a whole copy's saves and a stored playthrough to the real Recycle Bin (the same call as the one save).

Also 04/12: Codex's task 69: the owner's "smoke over the blur" shot (mark 291636) is a frame of the game's own movie file `v_ctn_liberation.bsf` (offline decode matches the mark): the same on the PS4, nothing to fix in the port.

## 04/12/2026 (dawn): a key changed while playing changes the button picture at once (checked)

**The owner (04/12):** "Só lembra de ver se troca quando vc muda a tecla la no f1". New test setting `pad_rebind_at=S`: at second S the Circle control gets the B key as its first binding, through the same `SetBindings` the F1 window calls. Run on the push-car save with the dash hint on screen: at 134 s the hint reads "Pressione [SHIFT] para passar...", the change comes at 137.005 s, the log says "the bindings changed: 1 glyph atlas texture(s) to be sent again" at 137.016 and the atlas is sent at 137.055; the pictures at 139 and 145 s read "Pressione [B]" (`out\rebind-134.png`, `-145.png`).
**Not checked:** the stand-alone prompt pictures (stencil and spray blocks) after a change; they follow the same bindings version in the code (`entry.icons_bindings`).

## 04/12/2026 (dawn): speed restarts: where the memory look's millisecond goes, one small cut kept, four tried and dropped

**The owner (04/12):** "a velocidade vc resolve comigo dormindo". Goal 6.9 ms a frame; the night market is at 10.8 to 11.1 ms live (card 7.4, walker 8.2 to 8.5, game 2.6; DLSS Balanced).

**A new profile of the market** (`--cpu_samples=2000`, ms a frame on the game's thread): draws 3.58 (DrawOne itself 0.91, VertexFor 0.56, PixelFor 0.27), the walker's other work 1.29, `NtGetWriteWatch` **1.05**, the copy of the written pages into the staging buffer **0.44** (the sampler names it `_NLG_Return2 <- SyncMemory`), the game's clock-reading wait for the card 0.57, the game's own code 0.75.

**Counters of the memory look by kind** (Codex's task 64; new test setting `gpu_look_counts=1`, with `gpu_times`; pace lines "written-page questions, ..."). Market, per frame: the hot parts 105 questions over 111,000 pages, **2,456 pages found**, 0.43 ms; the parts the programs point at 181 questions over 122,000 pages (39,000 of them gaps bridged), **0 found**, 0.39 ms; the ranges of batches sent ahead 111 questions over 37,000 pages, **0 found**, 0.12 ms; others 0.06 ms. 33 looks a frame; 10.2 MB staged a frame, most of it in one copy over 2 MiB and one of 512 KiB to 2 MiB. So in a standing market the hot sweeps find every written page and 0.57 ms a frame goes to questions that find nothing. Fit: a question costs about 0.55 µs plus 2.4 ns a page spanned. Task 65 (Codex) splits the questions that find nothing and writes the cuts with audit modes.

**Kept: `gpu_stage_copy_helper`** (512 by default: KiB; 0 = one thread as before). A look that found that much or more copies its pages into the staging buffer on two threads (a helper takes the second half of the regions; it is woken when a sweep of the hot parts begins and stays near for half a millisecond). Market live, alternating runs: 10.85, 10.87, 10.82, 10.90, 10.84, 10.81 ms without against 10.75, 10.84, 10.75, 10.78, 10.76, 10.75, 10.76 with: **about -0.09 ms** (walker 8.24 -> 8.13). Replays (5 plays a side): market walker 9.868 -> 9.750, rooftop 8.733 -> 8.741 (no big copies there). 2 looks a frame are helped.

**Kept: `gpu_late_memo`** (Codex's task 65; 1 by default, 0 = as before, 2 = audit). The ranges that batches sent ahead write were asked about at every look (111 questions a frame in the market, finding nothing); now once per call of the game's for each pending entry. The audit mode (the old questions kept, the skipped ones peeked) found **0 written pages** in 538,000 eligible ranges in the market, 1.31 million in the tunnel with combat at `gpu_sync_gap=2` and 1.20 million in the city walking. Market live, 4 alternating pairs: 10.81, 10.93, 10.85, 10.97 ms without against 10.72, 10.95, 10.82, 10.75 with (**about -0.08 ms**; questions 410 -> 337 a frame; walker 8.26 -> 8.15); replay market walker 9.896 -> 9.810. Checked as below, twice in the tunnel. Tunnel with combat today: 8.52 ms (card 7.11, walker 5.16, game 3.36).

**Task 65's other two settings stay off.** `gpu_ask_once` (asking a chunk once a frame or call): its audit found 90, 127 and 532 written pages in what it would skip (market, tunnel, city), for 3.5% fewer questions: not safe, no gain. `gpu_late_done` (dropping the ranges of finished batches): 1, 1 and 0 pages; replay 9.839 -> 9.803; not turned on. The split of the asked chunks (pace lines "asked chunks, ..." with `gpu_look_counts=1`): in the market most are quiet chunks the compute programs point at, asked once in the frame and once more in a later call (about 290 chunks each, a frame), never found written while standing.

**Tried and dropped (replays `market-off`/`roof-off`, 5 to 7 plays a side, resolution about 0.1 ms):**
- task 45 F6, a table by hash in front of the pipeline tree: market walker 9.751 -> 9.747, pier 11.541 -> 11.539. Nothing.
- task 45 F9, Dispatch's three vectors kept between dispatches: 9.743 -> 9.709. Inside the noise.
- task 44 L2, not asking twice about a part inside one look: market 9.680 -> 9.709, rooftop 8.703 -> 8.786. Nothing.
- task 44 T1, `gpu_sync_gap` 4 or 2 instead of 16: replays market 9.748 -> 9.643 (4) and 9.665 (2), rooftop 8.733 -> 8.686 (2); live market three pairs 10.83, 10.75, 10.71 (16) against 10.67, 11.02, 10.61 (4): not shown. The default stays 16 (the wide questions are also a net for data reached through pointers).

**Also measured (07:40):** Codex's task 66 (`gpu_hot_narrow`: the hot sweep of a compute call narrowed to a proved address set): its audit found 0 eligible looks in the market, the tunnel and the city; not kept (task 67 asks which condition fails). The market by DLSS mode, one run each: Balanced frame 10.71 ms with the card at 7.40, Performance 10.80 / 7.30, Ultra Performance 10.62 / 6.14: the frame does not follow the card there, the processor side holds it. City at Performance: 9.08 ms (card 6.80).

**Checked:** `replay.ps1 -Name all -Check`: the four recordings "same" (worst tile 0.03). Tunnel with combat, `--vk_validation=1 --translator_check=1 --compute_check=1 --gpu_sync_gap=2`, to the end: 0 validation messages; 684 of 684 vertex programs agree, 0 times the inputs differed; compute 150 agree, 30 differ only in rounding. One compute program "had different inputs on the card" in one of three runs with the helper and in one of three without it (the old build 0 of 1): it comes and goes between runs and does not follow the helper.
**Not checked:** the city and the rooftop live with the helper; a long session.

## 04/12/2026: the clothes are right at any frame rate: the cloth is solved 30 times a second (the owner's eye; 60 was the wrong reference)

**What the owner saw (04/12, the infirmary scene with Betty, three windows in a row):** with the fixed step of 02/12 on and no frame limit (about 93 FPS): "Igual, mexendo do mesmo jeito. A física, então, não está resolvida". At a limit of 60: "com certeza ta flicando, se movimentando mais do que deveria". At 30: smooth. His description of the fault: the dress, from the waist down, moves like a stiff heavy thing hung on a rope, with too much inertia and abrupt stops, where a cloth should barely move.

**So the reference was wrong.** The fixes of 29/11 (`cloth_time_scale`) and 02/12 (`cloth_fixed_step`) took 60 frames a second as the rate at which the cloth is right (his words of 28/11: natural at 60 and 30). It is right at 30: the solver does a fixed number of constraint passes per update, tuned for the PS4's pace.

**Change:** `cloth_fixed_step` now solves the cloth `cloth_step_hz` times a second (new setting, 30 by default) and interpolates its output, whenever the frame limit is above that rate (it used to start above 60 and step at 60). The cadence test that turns the fixed step on follows the same rate.

**His verdict:** Betty at a limit of 60 with the change: "perfeito porra, agora sim". Then he played from the car scene to the crashed bus with no frame limit and pressed F8 there: "a roupa do reggie ta perfeitamente funcional". Fixture from that mark: `local/test-saves/cloth-reggie-bus-eu-2026-12-04`.

**Not a defect (checked the same day):** the mark's full-size picture of that dark scene looked banded to the main session (flat steps in the dark greens, as in his obelisk mark of 29/11). The owner: "é o jeito que vc tira a foto, pra mim tava perfeito"; and the file is not banded either: its dark region uses every green level from 0 to 97. The steps come from how the session's own picture viewer shows a dark picture. So the "posterised" obelisk mark was never a defect of the port or of the mark (task 57 had already counted 252 to 256 levels there).

## 03/12/2026 (noon): the bokeh highlights of the cinematic depth of field (Codex, task 60): the last pixel program the translator refused

**The owner's report (29/11):** "Bugs de efeitos na cutscene de liberação do obelisco". Task 57 had found the one confirmed missing effect of his marked frame: pixel program `A55DAC75`, which takes the bright points out of the small blurred picture, appends one record per point to a list (`ds_append`), stores the records in a buffer and the rest back into the picture, in a draw with no colour or depth target; a later indirect draw paints each record as a round highlight. The port skipped the first draw ("draws nothing"), so the highlights were missing and the bright points stayed in the blur.

**Now done (`--pixel_stores`, on by default; 0 = as before):** the translator makes a fragment program with the list counter as an atomic add, the buffer and picture stores as storage writes, and no early tests; the renderer runs it in a pass with no attachments, snapshots the picture it both reads and writes, copies the records and the count back to where the game's own copy and the indirect draw read them; the interpreter runs the same instructions (unit tests with the real program's bytes from `all_shaders.xpps`; the generated module passes `spirv-val`).

**Two faults of the delivery fixed by the main session before it ran:** the format query used the device handle before it was set (the loader ended the program), and the buffer descriptor was read with null lists (access violation).

**Checked on the card:** the same effect runs in the stencil mini-game's close-up of the spray can, which a test script now reaches (pad_script `sideways` and `shake`): recording `moment-20261203-111229-f17409` played with the setting 0 and 1: 17 tiles differ, all on the blurred lit sign behind the can, where the letters gain soft round highlights (`out/bokeh2-zoom.png`); three more recordings of the mini-game run it with 0 validation messages. With the setting on: the four reference replays the same; tunnel with combat, 100 s, all checks: 702 of 702 vertex programs agree, 38 compute programs differ only by rounding, 0 validation messages; the mini-game live with validation: 0 messages. **Not checked:** the obelisk cut-scene itself (not reachable by a test; his next F8 there records it) and the look against a PS4 picture.

**Test tools of the morning:** `pad_script` names `sideways` and `shake` (the spray can's motions, as Z and X held); the spray aim test (`pad_spray_aim`, needs `--prompt_pictures=1 --icon_family=keyboard`) moves in rows. A script gets into the stencil mini-game and paints, but no sweep tried covers the cut-out fully: the stencil is not finished by script yet.

## 03/12/2026 (morning, 3): the "reused picture" reading of the white ground checked against the marks (Codex, task 59): not supported; an opt-in diagnostic

- **What the game's code allows:** render targets the game owns and streamed pack pages share the large graphics arena, and a freed target block can go to a later pack request (allocator at `0x80005A360`, whole-block release at `0x80005A790`, drained once per update at `0x80029CD71`). So an ordinary texture can land where a picture was.
- **What his marks show:** none of the ground candidates' texture descriptors in the three white frames (the four big terrain index buffers, the planter's mesh, the decals; 493 to 1,156 distinct G-buffer descriptors per frame) sits at an address an earlier mark of the session shows as a picture, also by address range. The alley has three such bindings, in forward lighting (the shadow masks at `0x11033C0000`, `0x11034B0000` and the depth array at `0x10FCFF0000`), and a normal mark has the same three. **So the marks argue against the reading of "night, 5"; the guard of that entry stays (it never fires in normal play) but is not expected to be the fix.** The old marks cannot say what the white surface's draw read; the cause is still open.
- **Opt-in diagnostic `--forget_freed_pictures=1`:** a byte-checked hook on the game's whole-block release tells the renderer, between submissions, to stop matching the pictures in the freed range (their images stay). The log names each freed range and picture. Off by default. Checked: built, the four replays the same, the hook installs and a 150 s walk at the ferry terminal with validation gives 0 messages and no release.

## 03/12/2026 (morning, 2): the code audit of 28/11, part 2 (Codex, task 55)

- **Programs at a reused address.** The analysis and the translated variants of vertex, pixel and compute programs were kept by code address only. Each now keeps the bytes it was made from and is made again when the game's code there differs; the helper threads translate their own copy of the bytes. The compare runs once per program every 16th frame: at every draw it cost the walker 0.4 ms a frame, once a frame 0.14 ms (replays `market-off` and `roof-off`, 5 plays a side). As shipped: +0.06 (market) and +0.16 ms (roof) on the walker over 7 plays a side, at the edge of what the replay can tell.
- A depth picture's stencil address is indexed once (it was added again on every A, B, A change). One refused vertex variant no longer disables the whole program. A cut-short replay snapshot is refused. `replay.ps1 -Check` fails when a run gave nothing to compare (its first version failed every time: a local `$LASTEXITCODE` hid the real one from the child script; fixed by the main session).
- Removed: the test switch `gpu_ask_every_batch`, `Linker::LoadLibrary` and the unread `Module::exports`. Shared: the compute cache's record writing, the rebuild of a picture's views, the three wide-to-UTF-8 conversions (`base/utf8.h`).

**Checked by the main session:** the four replays the same; tunnel with combat, 110 s, `--translator_check=1 --compute_check=1 --vk_validation=1 --gpu_sync_gap=2`: 653 of 653 vertex programs agree, 34 compute programs differ only by rounding, 0 validation messages.

## 03/12/2026 (morning): the obelisk cut-scene: what is known (Codex, task 57); a scripted touch pad press now carries a finger

- **A scene that uses the one pixel program the translator refuses.** The owner's mark 290585 (the descent inside the Space Needle) runs a cinematic depth-of-field chain (passes 85 to 95 of that frame) that his normal marks do not have. Its pass 91 is the bokeh highlight program `A55DAC75`, the fifth refused program of the 19/11 census: it appends to a list (`ds_append`), writes records into a buffer and stores into a picture from a pixel program, none of which the translator does in pixel programs; the draw is listed as "draws nothing". So the round highlights of that depth of field are missing in the port. Whether this is what he called "bugs de efeitos" there is not proven; it is the one confirmed missing effect of the frame.
- **Not the colour table.** The final pass's 4x4 picture is a 4x4x4 volume colour table, bound twice (base and requested); in the retained frames both are the identity and the sampler is linear on all three axes in the port. The saved picture has 252/256/255 distinct levels per channel: it is not posterised to a few steps, whatever the eye says at first.
- **`pad_script`'s `touchpad` press now also reports one finger on the left half**, as a real press does (the game tells a click from a contact; the owner's own presses there had one). F8 marks print the class of a map icon's attached object under `SSN_TEST_OBELISK=1`.
- **Still not reached by a test:** the drain of the core relay on top of the Needle (taps and holds with the finger, at the icon and on both sides of its authored axis, after the scripted melee that destroys the anchor: no prompt). The cut-scene's passes cannot be looked at until then or until the owner marks it again (a mark now keeps eight whole frames).

## 03/12/2026 (night, 5): a block-compressed texture is never read as a picture once drawn at its address (a guard for the white ground of long sessions; not proven to be its cause)

**The reading of his marks changed.** Looked at whole, the "white ground" of his mark 74271 is one long flat quad showing a blurred bright PICTURE (pink and orange blotches), not a mirror; the plaza of 75538 shows a picture of the terminal's sign; the alley floor a pale streaked picture. A ground texture showing some other picture the port holds.

**A way the port can do that.** A texture descriptor whose address and size equal those of a picture the game once drew is read from that picture (`FindTarget`, `src/gpu/renderer.cpp`), whatever its format, and drawn pictures are kept for the whole run (430-444 in his sessions). When the game frees a picture's memory (the stencil mini-game's, a cut-scene's) and later loads an ordinary texture of the same size there, the port goes on showing the old picture. That needs a long session, and his white marks come after a stencil painting or far into a session.

**Change.** A block-compressed texture (BC1..BC7: every ground texture) is never taken for a drawn picture; a log line says when that happened (`... sits where a picture was drawn ...: read as the texture`, first 16). `--picture_reuse_check=0` gives the old reading. A second sign was tried and dropped: "several levels and nothing drawn for 600 frames" fires in normal play (the game draws a 64x64 picture with 6 levels once and reads it for minutes); for textures of 128 pixels and more it now only writes a line (`... reads the picture drawn there last in frame N`), for the next long session's log.

**Checked:** the four replays the same; live at the ferry terminal with a walk (validation 0 messages), the rainy city, the night market and the tunnel: the guard never fires, so it changes nothing there. **Not proven:** that this is what he saw (no short test makes the game reuse a picture's memory). His next long session's log answers it: with the line present and the ground right, it was this.

**Also tonight for the same report, all without the white ground:** the weather forced to rain at the terminal (`SSN_TEST_WEATHER=8136092ea1a1ce51`, blustery), a two minute walk around it, and the usual speed runs (city 9.4 to 9.6 ms, tunnel 9.0, market 11.4, roof 10.5 at DLSS Balanced: as on 27/11).

## 03/12/2026 (night, 4): test tools: several hero placements in one run, a direct move for near places; where the open reports stand

- `--hero_put_more="second:x,y,z[:yaw];..."`: more placements after `hero_put`, taken in order.
- A placement within 60 m of the hero moves him at once, without the tile preload. On top of the Space Needle the game holds a tile context of its own and the preload could never begin (`hero_put: placement expired`); the near move works there.
- `out/fixture_from_mark.ps1` makes test saves from a mark's save zip whose slot dates were lost (one variant per Auto slot, that slot given the newest date). Made from the owner's marks of 29/11: `obelisk-us-2026-11-29-a/b`, `car-smoke-us-2026-11-29-a/b`, `push-car-us-2026-11-29-a/b`, `marker-double-us-2026-11-29-a/b`.

**The obelisk cut-scene (his mark 290585, the picture in colour steps): not reached.** On top of the Needle a scripted melee destroys the anchor (objective "DRENE O NÚCLEO DE TRANSMISSÃO", icons of kinds 73/74 at -63417 -47517 12009), but standing at the icon and holding the touch pad starts nothing. Codex task 57 studies the final pass's 4x4 picture (bound twice; the port ignores a sampler's Z filter) and what the drain needs.

**White ground, more ruled out:** rain forced for 20 minutes at the ferry plaza (wetness, puddles and streaks 1.0, ripple rate 6, weather kind 1; `out/soak2-*.png`): normal.

## 03/12/2026 (night, 3): Xbox controller: View held = the touch pad held (drain)

**The owner's report (29/11):** "O simbolo de sugar do xbox também está completamente errado."

Seen with his save at the burnt car (fixtures `car-smoke-us-2026-11-29-a/b`, `out/dr-zoom.png`): with Xbox pictures the "Drenar fumaça" prompt shows the View button, and View did not drain: a short tap pressed the pad for 120 ms and a held View was only a finger resting on it; draining wants the pad pressed and held, which only d-pad up did. The keyboard shows R (which works) and a Sony controller the touch pad.

**Change (`src/host/gamepad.cpp`):** View held still for a quarter of a second now presses and holds the pad on its left half, as d-pad up does. Moving the right stick while View is held is still a finger for swipes (the press ends), and a short tap is still a short press of the right half.

**Not tested with a controller** (none on the test machine's hands at night): built, and the keyboard and Sony paths are untouched. For the owner to try at the next smoke source.

Also looked at from his report of that session: the smoke of the burnt car (a soft dark column with sparks in the port, `out/cs3-smoke.png`; nothing proves it wrong without a PS4 picture of the same car) and the pink dots on the car (the checkpoint's pink DUP lights are around it; no defect shown).

## 03/12/2026 (night, 2): frame limits: the wait for the flip no longer holds the reader's lock (Codex, task 38)

With a frame limit (the game's own 30 FPS option, or `vblank_hz`), the last batch of the frame is sent before the wait for the flip, and the reader's lock is released during that wait, so compute submissions and late deliveries go on meanwhile. A flip slot that woke more than half a period late is skipped instead of shown late. A vertex program the check gave up on counts once per program. `shots.ps1` and `flicker_test.ps1` print the gamma the renderer applied.

**Checked by the main session:** the flip clock unit test passes (`src/tests/flip_clock_test.cpp`); at the ferry terminal with DLSS off the pace is the same as before with limits of 120, 60 and 30 (94.8, 59.9, 30.0 frames a second against 94.7 and 59.9 before); validation 0 messages at a limit of 60; the four replays the same. **Not measured:** the case the change was written for, a scene slower than the game's own 30 FPS option (it cannot be chosen from a test script yet); the PS4's rule for the phase after a missed flip is still unknown (R2 of the task).

**A trap for measuring:** with the validation layer on, this scene runs at about 30 frames a second whatever the limit; never read a frame rate from a validation run.

## 03/12/2026 (night): world icons no longer show through walls with DLSS or FSR; the cache fixes of Codex's task 53; two test switches

**The owner's report (29/11):** "Simbolos de missão aparecendo à kilometros de distancia atrás da parede".

**Cause (Codex, task 52; confirmed live).** With DLSS or FSR the draws the game makes over the finished scene are sent to the full-size picture. Their depth attachment there was a cleared one, so the world icons (mission plates, their chevrons, the stencil markers), which the game draws with a depth test before it clears the scene's depth for the HUD, passed everywhere: through walls, through the hero, through anything.

**Fix.** `OverlayDepth` (`src/gpu/renderer.cpp`) copies the depth and stencil the game has bound (nearest, to full size) into the overlay's attachment, once per frame and again when the game writes that depth (its clear before the HUD included). Off switch for tests: `--overlay_scene_depth=0`.

**Proof.** Fixture `graffiti-done-legacy-2026-12-02`, hero put at `-54945,-70640,620` facing 180 (behind the ferry terminal, a skip between the camera and the stencil marker of the other wall): with `--overlay_scene_depth=0` the yellow plate and its chevron are drawn over the skip (`out/k3-wall-old-118.png`); with the fix they are hidden (`out/k3-wall-new-118.png`), the same picture as without DLSS (`out/k3-wall-native-118.png`). In front of the wall the stencil prompt and the HUD are unchanged (`out/k4-compare.jpg`). Validation: 0 messages. Replays: three the same; `roof-balanced` changed in one tile, where an icon plate used to show through a roof structure and is now hidden (looked at, accepted).

**The doubled mission marker is the same defect (owner, 29/11: "um dentro do chão e outro no local correto"); settled 03/12 ~03:00.** The game keeps two icon rows of kind 60 for that mission start at the same place, one 5.45 m lower, under the ground (his save: ids 459 and 460 at -65322 -46320, z 1365 and 820). On the PS4 the ground hides the lower one. Reproduced with his save (fixture `marker-double-us-2026-11-29-a`, hero put at `-66522,-46320,1380` facing 0): two stars with `--overlay_scene_depth=0`, one with the fix (`out/md2-sheet.jpg`). F8 marks now list every map icon (`map_icon[set,row]`: id, kind, flags, attached object, position), which is how the place was found.

**Also in (Codex, task 53, from reading; no picture depends on them yet):** the pixel memo is dropped when the texture cache's structure changes and does not keep a stand-in answer for a usable texture; a texture still being prepared counts as asked for (it could lose its place after ten seconds while a draw waited for it); a texture whose first upload failed is tried again after ten seconds; a failed re-send keeps the old image instead of forgetting it. Diagnostics: `--moment_texture_slots=1` adds to a mark, for every draw, each texture's slot, cache entry and what the slot holds (`binding:` lines) and a `texture_slot_details` line.

**White ground (owner, 29/11: alley, ferry terminal): NOT fixed, cause unknown.** Ruled out tonight at the ferry terminal with his save: the number format 6 fix (`--snorm_no_zero=0`, the old reading: ground normal), texture slots running out (`--texture_slots=3000`: 1,070 slots given back, 240 textures without a slot, ground normal), a short session (normal). His three white marks all come after the slots ran out once in a long session; the old marks do not say what the floor's draw read. Also ruled out (03/12 ~02:40): the game's wet ground. The preset there is already wet (wetness 0.8, puddles 0.7); forcing wetness, puddles, streaks, ripples and the weather kind to their maximum (`SSN_TEST_ENVIRONMENT=348=1.0,350=1.0,354=1.0,358=6,3d8=i1`, Codex task 54 plus the poke list) leaves the ground normal, and so does standing there for 20 minutes. A mark now records the weather and wetness values. The next F8 of his on a white ground carries the place, eight whole frames for replay and these values.

**Lessons of the night:** `robocopy /MOVE` follows junctions: moving Codex's copy to `E:\ssn-codex` took the main checkout's `local\captures\replay` with it (the copy had a junction to it); moved back whole, junction made again. `sed -i` in Git Bash rewrites a CRLF file's line ends.

## 02/12/2026 (night, 6): the finished graffiti shows (number format 6 decoded as the PS4 does); the graffiti test save was wrong; a mark's copy of the saves keeps their dates; stencil sites in a mark

- **Correction of the entry below.** The fixture `graffiti-after-us-2026-11-29` was not an "after" state: a mark's copy of the saves gave every slot the mark's date, so the game loaded `User4` (a manual save of 13:13, before the spray is unlocked; the owner saw it: the "Salve Seattle da ocupação" screen was still to come) instead of his newest autosave. "The game never asks for a graffiti pack" described a save where no graffiti was available yet. It proves nothing about the defect.
- The mark's copy of the saves now keeps each file's own date (`src\gpu\renderer.cpp`), so a fixture made from a mark loads the slot the player had.
- The real reproduction: `local\test-saves\graffiti-real-after-us-2026-11-29` (his slots with their dates; newest `Auto0`, 29/11 14:02). Same save, same build: the rooftop box (`Graffiti_B8_Robox_Good`, `hero_put=-48477,-65866,3050`) shows its finished art; the ferry terminal wall shows nothing and no prompt (`out\g3-real-box-133.png`, `out\g3-real-ferry-133.png`; recordings `local\captures\replay-kept\moment-20261202-202953-f15191` and `...203218-f19277`). In neither run does the game open a `graffiti_*.xpps`, so the art shown on the box does not come from such a pack opened in that run.
- **The cause and the fix.** The game does draw the ferry art (pass 9, a decal lying flush on the wall; art and mesh come from the tile packs `b7.xpps` / `b7.hires.xpps`, the `graffiti_*` packs hold only the minigame's sheets); the port lost it in the depth test by 2e-7 (`local\handoff\work\graffiti-art-draws-2026-12-02.md`). The decal's positions use buffer number format 6, signed normalised WITHOUT a zero: (2x + 1) / (2^bits - 1). The port decoded it as plain signed normalised (x / 32767), so those vertices were off by up to 1/65535 of the mesh's range, enough to put a flush decal behind its wall. Fixed in the translator and the interpreter, load and store (`src\gpu\gcn_spirv.cpp`, `src\gpu\gcn_interp.cpp`). The recorded blank frame and a live run at the wall now show "Flor de bolo"; the box art is unchanged. Checks: interpreter unit test 0 failures; live run with `translator_check`, `compute_check`, `vk_validation`: 349 of 349 vertex programs agree, 12 compute programs differ only by rounding, 0 validation messages. The four replay references changed by sub-pixel edges (meshes with format 6 moved by that fraction) and were accepted. Other flush decals with this format may have been hidden the same way.
- F8 marks print `graffiti_head=none` for an empty minigame registry and list the loaded stencil sites (`graffiti_proxy[n]`: key, pack name, flags, the object's raw words); `stream_log=1` logs queued opens of every pack kind (Codex's task 51, `local\handoff\answers\51-finished-graffiti.md`; its study found no cause).

## 02/12/2026 (night, 5): the finished graffiti: the game never asks for its art in the port; every pack request is logged

- Reproduced without the owner: his save from after finishing the ferry terminal stencil (`local\test-saves\graffiti-after-us-2026-11-29`) with `hero_put` at the wall: blank wall, no prompt (recording `local\captures\replay-kept\moment-20261202-195009-f7473`). A helper's study of the recording (`local\handoff\work\graffiti-ferry-2026-12-02.md`): the renderer draws everything the game asks for at that wall; the art's own pack (`graffiti_b7_ferrie_good.xpps`) is not in the game's memory.
- `src\kernel\fs.cpp` now logs every `.xpps` the game opens (`pack asked for:`), always. Two live runs at the wall (`out\p-after.log`, `out\p-before.log`): the game asks for no `graffiti_*.xpps` at all, in either state; nothing is NOT FOUND. The legacy build's log shows the game opening it when the player is near. So this is the game's logic getting a different answer from the port somewhere, not drawing: Codex's task 51 (the life of a stencil graffiti in the game's code) has these facts.
- The texture `0x11034b0000` is unrelated (the same in every city frame; a light-shadow mask nobody draws into: Codex's answer 42).

## 02/12/2026 (night, 4): hero_put works (Codex's task 50); a mark records the camera, the time of day and the mission

- `hero_put=x,y,z` (`hero_put_at`, `hero_face=<degrees>`) now moves the hero the way the game's own warp does: it asks for the tiles around the place, waits until they are loaded and a floor is found, calls the game's position and orientation setters on the update thread and brings the camera along (`src\core\debug_moment.cpp`; the game's functions are in `local\handoff\answers\50-put-the-hero-somewhere.md`). An F8 mark also writes the hero's yaw, the camera's position, forward, up, near, far and field of view, the time of day and the mission's key and state.
- Checked by the main session: the owner's save `graffiti-ferry-us-2026-11-29` (US copy): at second 40 the hero moved 232 m to the ferry terminal (the place of his graffiti report, found by Codex from the pack's `Graffiti_B7_Ferrie` records), stood there, two marks with recordings were taken (`local\captures\replay-moments\moment-20261202-184223-f5065` and `...184235-f5806`; pictures `out\g-put-*.png`). Replays the same.
- Seen in those marks, in every draw list of the city: the texture at `0x11034b0000` (1280x720, type 13, formats 1/0) gives no pixels to some forty draws of the lit pass ("its format or arrangement cannot be read here"), and `0x10fcff0000` (2048x2048, type 13, formats 4/7) to one. A lead for the white mirror-like ground and the missing decals; not yet looked into.

## 02/12/2026 (night, 3): an F8 mark records the following frames whole, playable without the game

- The owner: "Eu quero, justamente, que eu tope com um bug e vc ja saiba exatamente como resolver pq vc ja se precaveu antes". With `moment_report` (the launcher always passes it) and the new `moment_replay` (on by default), F8 also asks the recorder (`Replay::Request`, `src\core\replay.cpp`) for the next 8 frames: the card-visible memory, the renderer's state and every call, in `local\captures\replay-moments\moment-<date>-<time>-f<frame>` (about 1.7 GB each, a pause of about a second; the eight newest are kept). `.\tools\replay.ps1 -Name <that name> -Picture` plays it without the game, with every tool (trace, probe, skip a pass, another build). A run can take many recordings, one after the other.
- Checked: city save 10, marks at 30 s and 50 s of one run: both recordings complete (0.9 s each); the second played without the game gives the live picture (1 tile of 3.12 against a tolerance of 3.0); `hero_position` in both marks; the probe lines of the screen's middle in the log; `replay.ps1 -Name all -Check` the same.
- `hero_put` does NOT hold: the position at hero+0x120 reads back as written for the 30 updates and the hero is at the old place 12 s later. The game moves the hero some other way: task 50 for Codex (`local\handoff\tasks\50-put-the-hero-somewhere.md`).
- What a mark still does not give: a way back into the LIVE game at that place (task 50), the camera's direction, the mission's step; a defect he does not mark; a crash (`src\core\crash.cpp` writes its own log).

## 02/12/2026 (night, 2): an F8 mark records where the hero stands; hero_put for tests

- The owner, when asked to walk to each defect again: "Toda a porra do ponto de vc colocar um watcher em background gravando todos os meus comandos, apertar o f8 pra saber exatamente o ponto onde tava, não serve pra nada?" He is right: a mark kept the saves (which load at the last checkpoint), the input and the pictures, but not the place, and a replayed tape leaves the recorded path after about 20 s (task 34's measurement). Now `moment-<n>.txt` has `hero_position` (the actor's position at +0x120, read as Codex's task 34 found it), and test runs have `hero_put=x,y,z` with `hero_put_at=<second>` (`src\core\debug_moment.cpp`): the position is written for 30 updates. Built; NOT run yet: whether the game keeps a position written this way is the first thing to try.

## 02/12/2026 (night): the touch pad plate shows R; an F8 mark probes the middle of the screen

- The owner: "e o R, que era o botão que eu tava usando?" The HUD's touch pad plate now shows the key of the pad's left half (R by default, sprayed: `spray\white\key_R.png`), Tab only when that half has no key (`src\gpu\textures.cpp`).
- F8 (`moment_report`): the reported frame also logs what each pass left at the middle of the screen (`probe` lines in the log; `ProbePass` in `src\gpu\renderer.cpp`; `gpu_probe_x`/`y` move the point). For the owner to aim at a defect and mark it. Checked: build, replays the same. Not run live yet.
- The 30 frames a second seen in two test runs of the afternoon were the owner's driver limit for background programs (he removed it).

## 02/12/2026 (evening): launcher features (the owner: another port's launcher as inspiration for features, not design)

- The owner showed the God of War III recomp's launcher: "usa as features apresentadas pra inspiração do que colocar no seu. NÃO O DESIGN, só as features". Study: `local\handoff\work\launcher-features-2026-12-02.md`.
- **Home:** a summary line under Play (copy and version, upscaler and mode, frame limit, window mode, screen), dots for saves of this copy, the copy checked, and the graphics card of the last session; the key hint names F1, F8 and Alt+F4.
- **Graphics card choice:** new port setting `gpu_name` (`src\core\runtime.h`, `config.cpp`, `PickDevice` in `src\host\presenter.cpp`: a card whose name holds the text comes first; none found = a warning and the choice as before). The launcher lists the cards (DXGI), "Automatic (recommended)" first, and passes `--gpu_name=` only when one is chosen.
- **Last session's log** on the Sessions page (`session.txt`, the last 200 lines of `ssn.log`, errors and warnings coloured, Copy). **Advanced:** extra arguments, with a warning. A globe button on every page leads to the language choice.
- **First-start setup** in three skippable steps (folders, graphics card, video basics): only when there is no `launcher.json` and no game folder.
- Left out, with the reason: trophies (the port has no sceNpTrophy), mods (no loader), update check (private repository), aspect ratio (no path in the port), a controls page (the F1 window does it).
- Checked: both builds clean; pictures of every changed page in English and pt-BR (`out\launcher\`); replays the same. NOT checked: a real start with a card chosen by name; whether the DLSS and FSR bridges follow that card.
## 02/12/2026 (later): the HUD's touch pad plate shows the key that presses the touch pad; left-out draws say why

- The owner, 29/11: "simbolo do t+seta indicando apenas uma direçao em todos os simbolos que ela deveria aparecer, incluindo quando é só encostar no touchpad"; "O simbolo de sugar do xbox também está completamente errado". Cause (his marks, `local\handoff\work\marks-2026-11-29.md`): the HUD's touch pad plate (`52dc738ea742fd7a`) was painted like the scanner's swipe hint, the finger key T beside a mouse with an up arrow (View beside the right stick on an Xbox-style controller), but the game shows that plate wherever the touch pad is PRESSED (drain, start the scanner, a vent, back to the beach). It is now `PromptPaint::kTouchPlate`: the block of the key bound to the touch pad's press alone (Tab by default, sprayed: `assets\button-icons\spray\white\key_Tab.png`, `tools\draw_spray_badges.ps1 -Only touch-press`; View on Xbox), centred on the plate (`ComposeScannerPlate` with no bare symbol). The scene's swipe hint (`67c9f21d339deb12`) keeps the pair.
  - Checked: `out\t\prompt_pictures_test.exe <the game's plate> assets\button-icons\spray out\plate-press.png press` (PASS, looked at). Not seen in the game yet. Open: whether the game uses the same HUD plate for a swipe anywhere (the push-the-car prompt of the prologue).
- `PixelFor` (`src\gpu\renderer.cpp`) left draws out through two paths that logged nothing (the user data's resources not readable; the vertex program not writing what the pixel program reads): both now warn once a program. His mark 74271 (the ferry terminal's graffiti) had two decal quads left out that way with no reason in the log. The "reads the texture ... as zero" warning ends after 256 addresses (24,945 lines in one of his sessions: programs handed words that are no texture, not missing textures).
- Not reproduced: his saves at the marks load at their checkpoints, not at the marks (`local\test-saves\graffiti-ferry-us-2026-11-29`, `alley-floor-...`, `marker-double-...`; pictures `out\r-*.png`). The white mirror-like strip on the ground beside the graffiti (his mark's picture) and the missing graffiti need a session of his at that place with this build: the log now names the reason.
## 02/12/2026: the cloth is solved at 60 steps a second at any frame rate; V and the down arrow both press the D-pad's down; Codex's tasks 41 and 40

- **The cloth (Codex's task 49, `cloth_fixed_step`, on by default).** The owner, 29/11, with `cloth_time_scale` active: "continua igual em 144 fps"; at a steady 30 and 60 the dress was right. Above 60 frames a second the cloth solver's call is now wrapped (byte-checked, `src\core\linker.cpp`): the scaled time is accumulated and the solver runs only in whole steps of 1/60 s (0, 1 or 2 a frame), with the animated targets interpolated to the step; the output stage gets the current targets plus the interpolated solved offsets every frame. Not above the launcher's limit of 60 or less. `cloth_fixed_step=0` gives the game's own step back (`cloth_time_scale` then applies as before). The solver's terms that depend on the update rate are listed in `local\handoff\answers\49-cloth-fixed-step.md`.
  - Checked (main session, RTX 4060): Betty's cut-scene, the city (save 10) and the tunnel with combat (save 06) at about 100 frames a second with it on: no crash, pictures right, 0 validation messages in city and tunnel; `tools\replay.ps1 -Name all -Check` the same.
  - NOT proven: that the dress now looks at 144 as it does at 60. Two tries to measure it failed (the input tape does not reach the same moment of the cut-scene twice, so the traces of the three runs could not be aligned; `out\cloth\`). The owner's eye is the test.
- **Keys (owner, 29/11: "seta pra baixo tem que ter dois bindings ... 'seta pra baixo ou v'").** The D-pad's down, which is also the strongest power, has V as a default second key (`DefaultBindings`). A saved `controls.ini` of version 1 gets the second key once: V, or the down arrow when V already stands in the arrow's place (the owner's file); the file is written as version 2 from then on. Checked: the log line with his file.
- **Task 41 (prompt pictures by controller):** keyboard labels on the D-pad pictures and rebound keys, Xbox A/X on the sideways and shake pictures (`src\gpu\textures.cpp`). Not checked on screen yet (needs the prompts in a live scene).
- **Task 40 (fifth review's fixes):** the steady bloom's full-weight root, a timed wait fix and its test (`src\gpu\steady_blend.*`, `src\kernel\pthread.cpp`, `src\tests\timed_wait_test.cpp`). Checked: replays the same, city and tunnel with validation.
- Not brought in: 38 (flip rate under load at the 30 cap: changes the submit path's locking), 34 (changes what `--input_record` means), 28 (undoes the window title decision). Digest of the fourteen answers: `local\handoff\work\answers-digest-2026-12-02.md`.
- The legacy build and the EU copy moved to `D:\Games\PS4 games\inFAMOUS-Dev-legado` (the owner's reorganisation): `local\ssn.cfg` and the notes follow.
## 29/11/2026: FSR 3.1 as a second upscaler, for players without DLSS (from Codex's task 46)

- The owner (28/11): the upscaler should also work on AMD cards and for whoever has no DLSS; on 29/11, seeing the launcher: "cadê o fsr?". Codex built it (`local\handoff\answers\46-fsr-upscaler.md`); the main session brought its change into `dev` today (its diff was made on `d2a3183`; applied with line ends ignored and each file's own line ends restored, one include added by hand in `src/core/linker.cpp`).
- `fsr-bridge\` (MIT, like `dlss-bridge\`): `ssn_fsr.dll`, the only code that includes AMD's FidelityFX SDK v1.1.4 (MIT; `third_party\FidelityFX`, `tools\fetch-deps.ps1 -Fsr`). It loads AMD's signed runtime `amd_fidelityfx_vk.dll` from next to the program. AGENTS.md rule 1 says so now.
- New setting `fsr` with the values of `dlss` (off, native, quality, balanced, performance, ultra_performance; render sizes at 1080p: 1280x720, 1128x632, 952x536, 640x360). `src/host/upscaler.cpp` chooses: DLSS when it runs; when DLSS is asked and cannot start, FSR in the same mode, with a notice. Everything around the upscale is shared (smaller scene, jitter, motion pass, the FXAA patch and its retry, steady bloom and focus, the HUD at full size). FSR also gets the camera's near and far planes and field of view, read from the game's camera (`docs\fsr.md`).
- The launcher: "Upscaler" (DLSS / FSR / Off) above the mode; the DLSS-only rows are greyed with FSR. `launcher\publish.ps1` copies `ssn_fsr.dll` and AMD's runtime into the play copy.
- Checked by the main session on the RTX 4060: `--fsr=balanced` in the infirmary (`out\fsr1-45.png`: whole picture, 144 FPS there); `--dlss=balanced --dlss_test_start_fails=9`: DLSS fails, FSR takes over, the notice shows (`out\fsr2.log`); `tools\replay.ps1 -Name all -Check`: the four recordings the same (DLSS unchanged).
- Known and open: with the Vulkan validation layer AMD's runtime gives messages about one of its own pictures (`rw_luma_history`: an RGBA16F view where its program says Rgba8); the file is AMD's and signed, so only a newer runtime can change it; it does not show in the picture. Not tried on an AMD or Intel card (none here). DLSS stays sharper on fine detail (Codex's pier comparison). The clothes above 60 FPS are the same question as with DLSS (`cloth_time_scale`).

## 29/11/2026: scale the cloth link correction to the elapsed time

- With frame-ahead, the US infirmary replay sampled about 82 cloth updates a second. The 1.07 solver uses nine or ten constraint passes per update for the sampled records. Above 60 FPS the byte-checked linker patch scales the link correction exponent by the step relative to 1/60 s. The game's force step, collisions and pass count are unchanged. The original correction applies at longer steps, at launcher limits of 60 or lower and while the game's frame-rate limit is active. `cloth_time_scale=0` restores the original correction.
- The isolated link check matches the 60 Hz correction over the same elapsed time at 120 Hz. The cut-scene's raw motion readback slowed the captured bursts to roughly 60 FPS or lower. High-frame-rate visual confirmation is still open.

## 29/11/2026: trace the cloth step in the infirmary

- The US replay reached the animation cloth step with the same delta as the game clock at 60 and 240 Hz blank settings. At the 240 Hz setting with frame-ahead, 479 of 482 sampled updates received less than 1/60 s. The solver applies a fixed number of constraint passes per eligible update. Betty's sleeve still needs to be matched to its cloth record before changing those passes.
- `cloth_step_log_at` (default 0) logs the step arguments, clock values and constraint counts for five seconds. Both call sites must match update 1.07. The game still runs its original solver.

## 28/11/2026: the audit of 28/11, part 1: sound slot, touch points, no-window delete, in-game TVs, unmap, tests, dead code

- Part 1 of the plan for the audit's 16 open findings (the owner's PLAU); part 2 (the renderer, textures, replay and the linker) waits until Codex's tasks 40 and 42 are in `dev`, since they touch the same files.
- `src/libs/audioout.cpp`: a "wait until played" call (no data) no longer takes the speakers' slot, and closing the port that holds it lets it go, so a main port closed and opened again plays (before: silent from then on).
- `src/libs/pad.cpp`, `src/host/input_tape.cpp`: at most two touch points are copied into the game's `PadData` whatever the source says, and a tape entry asking for more is cut to two (a damaged tape could write about 2 KB past it).
- `src/libs/savedatadialog.cpp`: with no window (`save_dialog_window=0`), a delete asked as a YES/NO or OK/CANCEL question is answered NO (before: YES; only a delete from the list was refused). The log says which answer was given.
- `src/host/h264_decoder.cpp`: the Windows decoder runs in its low-latency mode: before, it held a whole picture store (about 15 pictures at 544x304) before handing the first one out, so an in-game TV started about half a second late and a stream deleted midway lost its last 15 pictures. Pictures already filled are dropped on a reset and on a failed read instead of being handed back to the decoder (which refuses them, so the next picture failed and the decoder gave up). Checked offline: `src\tests\h264_selftest.cpp` can now write a hash of every picture; all 19 TV movies and the opening logo decoded with the old and the new code give the same pictures in the same order and the same count, the first one after 2 access units instead of 17-22.
- `src/kernel/memory.cpp` `Unmap`: each mapping inside the range is given back on its own. Before, a range with a hole (a piece unmapped earlier) or running past the last mapping was refused whole by `AddrSpace::Release` while its records were erased: success was returned and the memory stayed committed and counted against the limit, with the addresses never handed out again. New `src\tests\memory_map_test.cpp` (24 checks; 6 fail with the old code).
- New tests: `src\tests\fs_test.cpp` (the directory listings the game reads, `sceKernelGetdirentries`: every name once, "." and ".." first, 512-byte blocks filled exactly in writable folders, whole records per read in the game folder; 50 checks), the voice pairs in `vfs_test` (5), the save search patterns (`%`, `_`, either case) in `savedata_test` (5).
- Removed, no caller anywhere: `Modules::ByHandle`, `Modules::FindExport`, `Vfs::UserDir`, `Vfs::ReadWhole`, `Fs::OpenCount` and the file table's `Count`, `SelfPriority`, `Queue::sleepers`, the launcher's `SaveBackups.Restore` (which would also have deleted the oldest backup before restoring it). The three `IsPowerOfTwo` became `std::has_single_bit`.
- Checked: `build.ps1` OK, the launcher builds; `savedata_test`, `vfs_test`, `fs_test`, `memory_map_test` and `loader_test` 0 failures. Two tests whose files this step did not touch fail already: `memory_addrspace_test` 13 of 194 (commit and protect on 4 KiB pages) and `misc_test` 3 of 1144 (`%#o` of zero and two lengths) — left as they are, recorded under "Also open". One run of 120 s on test save 35 (Seattle, window on screen 2, sound on, `.\tools\shots.ps1 -Name audit-tv`): the city as before (`out\audit-tv-60.png`, `-110.png`), sound with 0 frames dropped, no kind of warning that earlier city logs did not have (the textures read as white are task 42's); no TV was in view, so the TV start is checked by the offline comparison only.

## 28/11/2026: the audit of 28/11, items 1-4: saves and backups never cut short, the sound comes back

- A read-only audit of the whole repository (ponytail audit, 28/11, four helper agents reading by area; the main findings checked in the code) gave 20 findings. The owner approved the fixes of the four that can lose saves or the sound:
- Item 1, `src/libs/savedata.cpp` `WritePsf`: a save's `sce_sys\param.sfo` was emptied and then written in place, so a crash halfway left it empty or cut (its title, account and title id lost for good), and a write while the save dialog read it failed with a sharing violation (the game was told the save failed). It is now written whole to `param.sfo.tmp`, flushed, and put in place by a POSIX-style rename (`FileRenameInfoEx`, which works while a reader holds the old file with `FILE_SHARE_DELETE`; `MoveFileExW` refuses that with "access denied", tried here, so it is only the fallback); `ReadPsf` opens with `FILE_SHARE_DELETE`. A failed write removes the temporary file.
- Item 2, `CopyTree` and `RemoveTree`: a save folder Windows refused to list (access denied) was copied as an empty folder and counted as a good copy (it could push a good one out). That is now a failed copy, removed by the existing path; a folder that is not there still copies as empty.
- Item 3, `src/host/sound.cpp`: the sound device was opened once; when it went away (a headset switched off) or was missing at the start, the game stayed silent until restarted. A failed call now closes it and it is opened again at most once a second (the warning said once). Not covered: a change of Windows' default device while the old one stays on.
- Item 4, the launcher (`SaveBackups.Create`, `MainViewModel`): a backup zip was written straight under its final name, so a copy cut short (a full disk, a save file held by the running game) stayed and counted as one of the 10 kept. It is now written as `.zip.tmp` and renamed when whole (removed on failure, leftovers cleaned on the next backup); "Back up now" is off while the game runs, refuses while `ssn.exe` is open, and shows the error instead of closing the launcher.
- Tests: `src\tests\savedata_test.cpp` gains the write of param.sfo while it is read (it failed with the old code, 2 failures; now 12 of 12, 20 runs in a row). Both `savedata_test` and `vfs_test` no longer linked since the title id and the notices came in (28/11): their stand-ins gain `Runtime::TitleId`, `Runtime::AddShutdownReport`, `Host::Window::Handle`/`Focused` and `Host::Notice::Show`; `vfs_test` 0 failures.
- Checked: `build.ps1` OK, the launcher builds (0 warnings); one run of 90 s on test save 03 (`local\user-test`, no window, sound on): the sound opened and played with 0 frames dropped, the game wrote `infamousssAuto1`'s param.sfo (no `.tmp` left), no kind of warning that the last log did not have. `launcher\publish.ps1` not run: the copy the owner plays (`local\play`) does not have these fixes yet.
- Still open from the audit (not changed): shader caches keyed by code address only (a program loaded where another was would keep the old translation); `munmap` over a range with a hole returns success and frees nothing; the main audio port's slot is never let go on close; small in-game videos start about 15 pictures late (`MF_LOW_LATENCY` not set); a video decoder reset can reuse filled samples; a replay snapshot cut short is read past its end; `replay.ps1 -Check` can pass with nothing compared; a depth picture's stencil entry is added again at each change; one refused vertex variant disables the whole program; a texture whose re-send fails leaks; no-window mode answers YES to a delete confirmation; the touch count from an input tape is not limited; no tests for the voice pairs, `Getdirentries`, `MatchPattern` and memory map/unmap; about 350 lines of dead code, duplicate helpers and test-only switches (`texture_views_old`, `gpu_touch_audit`, `gpu_ask_every_batch`, `gpu_sync_gap_audit`).

## 28/11/2026 (night): the clothes: what is ruled out, what is left

- The owner after the fix below: "não mudou nada"; then, more precisely: "a roupa tá bugando a física: se ela se mexe, a roupa se mexe mais do que deveria, de um jeito travado e não natural". His mark of 23:19 was taken with the game paused (seven frames, the dress the same in all: no flicker of the picture itself).
- Ruled out: a wrong scale of the motion DLSS gets. Betty's hand followed from frame to frame in the saved pictures moved as far as the motion picture says, at 30 frames a second (`--vblank_hz=30`: 14.9-22.2 pixels of a 960-wide picture moved, 12.2-21.0 read) and unlimited (11.2-12.4 moved, 10.6-12.3 read). The holes of the entry below were real (and stay fixed), but they were not what he sees.
- Left: the cloth's own simulation at 90-140 frames a second (the PS4 never went past 60; a step of a fixed or a smallest length per frame would make it move more than the body, in jerks, and more so at the lighter DLSS modes, which give more frames). Not measured: the same moment of a cut-scene at two frame rates is hard to match from run to run. Asked the owner to look at the dress with the launcher's frame limit at 60 and at 30.

## 28/11/2026 (later): the clothes no longer flicker with DLSS: the motion picture had holes (this fixed real holes, but not what the owner saw: see the entry above)

- The owner: "faça, eu disse pra você resolver" (the entry below stopped at an unproven lead). `gpu_save_motion` (new test setting) saves, in each frame of `gpu_save` or of an F8 mark, the motion picture DLSS reads as it is (`local\captures\gpu-<frame>-motion-<address>-<w>x<h>.bin`, two 16-bit floats a pixel; with `--gpu_frame_ahead=0` the mark's frames pass where it is saved). On the owner's cut-scene (Betty, DLSS Balanced, 8 frames in a row) it showed the cause: without the fix whole sleeves, the arm with the camera and parts of the shirt were missing from the motion picture (only their outlines passed the test), in other places every frame, so DLSS got "no motion of its own" for the clothes where they moved; with `dlss_motion_depth_bias` the motion picture is whole and the same from frame to frame (`out\motion-A-vs-B.png`: four frames each). The window pictures 33 ms apart of the entry below could not show it (the cut-scene's own motion hid it). `dlss_motion_depth_bias` is now **on** by default.
- Checked: the cut-scene with the validation layer: 0 messages; `tools\replay.ps1 -Name all -Check`: three recordings the same, the rooftop with DLSS (roof-balanced) changed only on the moving Delsin (11 tiles, at most 1.71 of 255; the edges of his jacket a little sharper) and its reference was taken again (`-Accept`).

## 28/11/2026: the clothes that flicker with DLSS (open); a test save for it; shots.ps1 put no test save in place

- The owner's session of 28/11 22:43 (US copy, DLSS Balanced, sharpness 50; F8 mark at 37.5 s): "física das roupas extremamente flicante", best seen on Betty's dress in the infirmary's cut-scene, worse at the lower DLSS modes, he thinks. Test save `local\test-saves\cloth-betty-us-2026-11-28`: his saves from right before that session, its input tape (the replay reaches the cut-scene at about 36 s) and his mark.
- Lead followed (not confirmed): the game's motion pass draws the moving people again without DLSS's shift but tests them against the shifted scene's depth (depth control `0x62`: greater or equal, no write; 46 such draws of 15,000 to 64,000 indices in the mark's frame), so on slanted surfaces part of their pixels could fail with each place of the shift and leave holes in the motion picture. An experiment moves those draws toward the camera by one pixel's depth step (`dlss_motion_depth_bias`, `renderer.cpp` DrawOne/SetDrawState). Measured on the replay (30 pictures 33 ms apart, the dress, pixels that jump by more than 12 levels and come back): 8.9% without, 10.1% with: no gain, within what the cut-scene's own motion gives. It stays in the code, **off**. Not yet done: the motion picture itself (two 16-bit floats) is saved by `gpu_save_all` only as an 8-bit picture, where its small values read 0; saving it raw would show whether it has holes. Other leads: the cloth's own simulation at 90-140 frames a second (the PS4 ran 30), DLSS's handling of thin moving cloth, the sharpness of 50.
- `tools\shots.ps1` (since the morning's change for the US copy): its `$from` was PowerShell's `-From` parameter (names ignore case), so the test save was never copied and every run began without saves (a US-copy run then starts a new game). Now `$saveDir`, and a failed copy stops the script. The spray-can tests below began from a new game for that reason, which is what the owner's session did too.
- `sceSaveDataDirNameSearch`'s log line names the save folder searched (the game gives none: the running copy's).

## 28/11/2026: the spray can on the keyboard: the mouse aims it, a hint names the keys, the R2 block shows the mouse button

- The owner's session of 28/11 22:00 (US copy, keyboard and mouse, the prologue's first painting; `local\logs\sessions\2026-11-28 22.00.13\what-i-saw.txt`): "o mouse não mexia o bico do spray e o símbolo do spray tava como R2"; then "se tem que avisar na tela". The keyboard's layout of 21/11 (Z held = the controller sideways, X held = shaking it, the mouse aims only while one of them is held) was right, but nothing on the screen said so, and with neither held the mouse went to a camera the painting does not use.
- **When the painting is on** (`src/host/gamepad.cpp`, `SprayOn`): the renderer tells when it draws one of the spray can's prompt pictures (`Host::Gamepad::NoteSprayPrompt`, from `Cache::PlainSlot` in `src/gpu/textures.cpp`, as the OPTIONS page's note; such entries are kept out of `SteadySlot`'s short way). The sideways hand or the shake strip starts it (they show only there); an R2 block keeps it going but never starts it (the R2 stencils may show elsewhere, e.g. the karma choices); it ends 3 s after the last of these pictures once the game's own camera runs again, or after 30 s whatever the camera does. The log says when it starts and ends.
- **While it is on**, with the keyboard and mouse family in use: the mouse aims the can with no key held (`MakePose` keeps the pose as aimed; Z and X work as before), and a hint at the bottom left of the game's window names the keys from the bindings (F1 can change them): "Spray can: hold Z = sideways • hold X = shake • mouse = aim • Left button = spray". With an Xbox-style controller not in its sensor mode the hint says "press L3 + R3 together for the motion sensor"; a Sony controller has its own sensor and gets none. The hint shares its place with the OPTIONS page's F1 hint and shows only while the game's window is in front, as the notices do.
- **The R2 block of the painting** ("R2 Spray") is the large version of the red R2 stencil (`a8.hires.xpps` entry 1, port key `25a6f0f5582207dd`, 128x256): `kPromptPictures` had only the small one (`a8` 573, 64x128). Added with its L2 sibling (`a8.hires` 199, `4c78efd41b8e9847`); keys and unique probes from the packs by `local\handoff\work\secundario\r2spray-find.py` (the same method as `hcan-keys.py`). On the keyboard it now shows the mouse's left button, on an Xbox-style controller RT, both in the game's sprayed look.
- Tests: `local\test-saves\spray-prologue-us-2026-11-28` holds the owner's saves from right before that session (`save-backups`) and its input tape. `tools\shots.ps1` now puts a test save into the folder of the copy the run uses (CUSA00223 when the US copy is passed; until now always CUSA00004, so a US-copy test started at the title screen) and takes its pictures from the game's own window by its class (a notice window of the port's could be taken instead). New test settings: `input_replay_then_live` (the hands, and the `pad_*` test inputs, once a replay ends, instead of a resting controller) and `pad_spray_aim=S` (from second S, while the painting is on and the mouse aims it, the mouse moves in a slow circle).
- Checked, US copy, the owner's tape replayed from his saves: the painting turned on at the sideways prompt and the hint was shown (log, and the hint's own window: one line, `out\spray4-186.png`); the R2 block painted for the keyboard (`out\spray5-184.png`); after the tape's end, with `pad_spray_aim`, the nozzle's circle moves around the board in the frames before an F8 mark (`out\spray4-ring.png`), where before it stayed in the middle; one run with the validation layer: 0 messages; `tools\replay.ps1 -Name all -Check`: the same. Not checked: painting with a real mouse in hand, and the hint's look in fullscreen.

## 28/11/2026: a voice file and its update's file always come from the same language

- The review of 28/11, item 5 (the owner asked to close it): with `game_voice_language`, each voice file fell back to the game's own language on its own when the voice language lacked it, so a base file could come in one language and its update's file (`_p`) in another. `src/kernel/vfs.cpp`: the six voice files are three pairs (`lang_<x>_audio.xpps` with `_audio_p`, `<x>_a.psarc` with `_a_p`, `<x>_b.psarc` with `_b_p`); a pair changes language only when the voice language has every file of the pair the game's language has, else both stay in the game's language (one warning per pair).
- Both real copies have every voice file in every language (EU: ten languages, US: four), so on them nothing changes: all six files are still read in the voice language.
- Checked, US copy, text Brazilian Portuguese (17), voices English (1), no window: with the real update all six read in English, as before; with a test update folder made of links to the real one minus `lang_english_audio_p.xpps`: the `audio` pair stays Brazilian (one warning) and the four psarc files are read in English. The code before this change, on the same folder, read the English `lang_english_audio.xpps` with the Brazilian `_audio_p` (the mix the review described). The test folder was links only, removed afterwards; the game's folders were not touched.

## 28/11/2026: the preparation screen's bar is blue

- The owner (28/11): the bar in blue, green or another positive colour; the launcher's red accent reads as an error there. `src/host/progress_window.cpp`: `kAccent` is 0x3D9BE9, a blue like the game's good karma (the launcher keeps its own accent). Checked: a first start with an empty shader cache (`out\blue-16.png`).

## 28/11/2026: two fixes from the review of the day's commits

- The review (inFAMOUS Secundário, `local\handoff\review-2026-11-28.md`, reading only) found one real bug and four risks in the day's commits.
- Fixed, item 1 (`src/host/presenter.cpp`): a window minimised between `Rebuild`'s size read and `MakeSwapchain`'s left the old swapchain out of Vulkan's hands (the create was never called) but queued to be destroyed, so the next one would be made beside it with no `oldSwapchain`. `MakeSwapchain` now says whether it reached the create; when it did not, `Rebuild` puts the old swapchain, its images, views and semaphores back as the window's, as when the window is minimised before the first read.
- Fixed, item 4 (`src/libs/appcontent.cpp`): `UNLOCKAPPLICATIO` (it reads as the full-game unlock of a trial; what the game does with it was not traced) is answered owned again, with or without `dlc_dir`, as the import stub did through days of play; the seven costume unlocks still come from `dlc_dir` only.
- Checked: the US copy with `--game_language=17 --dlc_dir=...` and the validation layer (`out\mn.log`): the eight labels answered (the full game and the seven costumes owned); the window minimised and restored five times (once 0.2 s apart, once 0.1 s after a resize), resized and maximised, the swapchain made again only when the size changed, the picture right after (`out\mn-64.png`, the title screen in Portuguese with the counter), 0 validation messages; `.\tools\replay.ps1 -Name all -Check`: the same.
- Left from the review: item 2 (assert that the renderer never submits while the preparation screen shows; close the screen from a scope guard), item 3 (retired swapchains destroyed by the finished-frame number instead of a count), item 5 (a voice language a copy has only in part: redirect each base file and its `_p` file together) and the nits 6-11.

## 28/11/2026: ssn.exe carries its icon; no false "frozen" report during the first-start preparation

- `CMakeLists.txt`: `assets\ssn.ico` is resource 1 of `ssn.exe` (a generated `ssn.rc`, Windows' resource compiler from the Visual Studio environment), so Explorer shows the spray can; `LoadPortIcon` (`src/host/window.cpp`) reads it from the program first, the loose file stays a fallback.
- `src/main.cpp`: the watch on pictures sent to the screen (10 s without one logs where every game thread is) counts the preparation screen as progress; on a first start it fired 10 s in, while the screen showed the preparation. The number logged on a real stop is still the plain count of pictures.
- Checked: the icon read back from `build\RelWithDebInfo\ssn.exe` (32x32, the spray can); a first start with an empty shader cache (`out\prog2.log`): the preparation screen up 25.7 s, no report, no warning about the icon, pictures after it.

## 28/11/2026: the game's window: the game's name and an icon, free size, a dark title bar, the preparation inside it, a new frame-rate counter

- The owner (28/11): a clean title, an icon, a window that can be resized and maximised, the preparation before the game inside the game's window instead of a pop-up, and the frame-rate counter in his company's standard (the launcher's look: `launcher\SecondSonLauncher\Themes\Theme.xaml`).
- Title and icon (`src/host/window.cpp`): the title is "inFAMOUS Second Son" ("... checking run (slow on purpose)" with `vk_validation`). The frame rate is in the counter (`show_fps`); what used to follow it in the title (what the window shows, the files being read, the effects being prepared) now goes to the log (`Window::SetTitle` logs when the words change, else at most every 5 s; `Presenter::SetStatus` logs a change). The icon is `assets\ssn.ico`, the launcher's spray can (`SecondSonPC.ico`), read at run time from the project folder or from next to the program, for the title bar, the taskbar and Alt+Tab.
- Free size: a normal window (`WS_OVERLAPPEDWINDOW`): its borders resize it, it can be maximised, not below 480x270. The game still draws 1920x1080; the copy into the window keeps the 16:9 with black bars (`gpu/present_blit.cpp`: `FitRect`, and `MarkWindowImage`, which says which image is the window's, so the pictures the tools read back and the raw target dumps are copied as before). `src/host/presenter.cpp` makes the swapchain again at the new size before the next picture (the window's `WM_SIZE`, or the surface's "out of date"/"suboptimal"), with the old one passed to Vulkan as `oldSwapchain` and destroyed four pictures later, when the card is done with it; on the renderer's side (`AcquireTarget`) and on the presenter's (`PresentOne`).
- The preparation (`src/host/progress_window.cpp`): no pop-up of its own any more. The presenter's thread draws it in the game's window while it is open, even after the renderer took the window over (the renderer only prepares then, on the CPU; `ProgressWindow::Close` waits for the presenter's last picture, `Presenter::StopProgress`): the game's name, a card with what is being done and its percentage, an orange bar (indeterminate: a moving piece), the counts under it, and "Only on a first start or after an update of the port." Drawn with Windows' text on the CPU at the window's size (fonts Bahnschrift and Segoe UI Variable, as the launcher), 15 pictures a second; its last picture says "Starting the game" until the game's first frame replaces it.
- The frame-rate counter (`src/gpu/fps_counter.cpp`): a pill in the launcher's card colour, a little see-through, with its outline, the number in Bahnschrift SemiBold and a small "FPS" beside it, in the top right corner of the game's picture; the glyphs drawn once by Windows for each size the window asks for. Still only over the window's image.
- The title bar (owner, 28/11: "janela em modo escuro ou com opção de seguir o sistema"): new setting `window_theme` = `system` (the default: Windows' app colour mode, `AppsUseLightTheme`, followed live on `WM_SETTINGCHANGE` "ImmersiveColorSet"), `dark` or `light`. Dark is the launcher's colours (caption, border and text through `DwmSetWindowAttribute`, set before the window shows). The launcher has the choice under DISPLAY ("Window title bar": Follow Windows, Dark, Light). The F1 controls window stays dark.
- Checked: `.\build.ps1`; the progress screen and the counter's pill drawn on the CPU alone with the same code and math (1280x720, 1920x1080, 1600x700, 480x270; on light and dark ground). In the game: a run with an empty shader cache (`out\prog-*.png`: the card "Reading the game's files" then "Preparing the visual effects (1 of 3)" inside the game's window; the owner saw it live); a run with the validation layer on save 01 (`out\rs-*.png`): resized to 1600x700 (black side bars), dragged by hand along the bottom edge (about 40 sizes in 3 s, the swapchain made again each time), maximised (1920x1009) and restored, the pill in the picture's top right corner each time, the title bar dark with the icon (Windows in dark mode), 0 validation messages; `.\tools\replay.ps1 -Name all -Check`: the four recordings the same.
- Not done: the icon of `ssn.exe` itself in Explorer needs a resource in the build (done in the entry above); the geometry view (`gpu_view=0`, a CPU picture of 1280x720) shows black when the window has another size.

## 28/11/2026: the launcher offers every setting a player may want

- The owner (28/11): "tudo que seja alterável e alguém possa querer alterar". The launcher's settings page has groups (display, image quality, performance, interface, mouse, sound), each row with a line of explanation; the new rows: brightness (`video_gamma_override`), DLSS Ultra performance and its model (`dlss_preset`), steady far lights (`dlss_steady_bloom`), the game's FXAA before DLSS (`dlss_skip_fxaa`), the scene's size without DLSS (`render_scene_height`), the background blur as on the PS4 (`dof_ps4_step`), waiting for the monitor (`gpu_present_wait`), preparing the graphics before the game (`gpu_prepare_at_start`), the button pictures (`icon_family`), the mouse camera inverted (`mouse_camera_flip_y`, `_x`), the controller speaker's volume (`pad_speaker_volume`), the window's title bar (`window_theme`). Each is passed only when it differs from the port's default (`launcher\SecondSonLauncher\Core\GameRunner.cs`), so a choice left alone never overrides `local\ssn.cfg`; DLSS-only rows are greyed out with DLSS off. The US copy is called "cópia estadunidense" in Portuguese.
- Checked: the launcher builds; the port accepts each setting: a 3-second run with all of them at a value other than the default ran to its time limit (exit 2), while `--window_theme=blue` is refused at once (exit 1). Not clicked through row by row in the launcher.

## 28/11/2026: the launcher runs either copy of the game (EU or US)

- It shows which copy its game folder holds (title id, update 1.07) and blocks Play with a plain message when the update is missing, is another copy's, or is not 1.07 (`launcher\SecondSonLauncher\Core\GameInspector.cs`; a folder named `<id>-app` finds `<id>-patch`).
- Text language and voice language, chosen apart, list only what the copy carries (`lang_<name>_text.xpps` / `_audio.xpps`; `Core\GameLanguages.cs`, the PS4 numbers from the game's own table), passed as `--game_language` / `--game_voice_language`; a DLC folder (`Core\AddOns.cs`, counts the copy's add-on packages) passed as `--dlc_dir`; all saved per copy.
- Saves and backups per copy (`savedata\<title id>`), and "Copy saves from the other version" (EU <-> US, with a backup first).
- Checked together with the port's side (entry below) by two runs with the launcher's arguments: US copy, Brazilian Portuguese, `--dlc_dir`: the seven add-ons found and answered owned; EU copy, Portuguese (Portugal): its saves under `savedata\CUSA00004`, no add-ons. Not clicked through with the game started from the launcher itself.

## 28/11/2026: voices in another language than the text, the add-ons (DLC), a plain message for a copy without update 1.07

- `game_voice_language` (`src/core/runtime.h`, `src/kernel/vfs.cpp`): the voices' language, a PS4 number as for `game_language` (0, the default: the voices follow the text). The files that carry the voice, from a run with `--log_level=debug` on the US copy (`--game_language=17`): `art\cache\lang_<name>_audio.xpps` and `lang_<name>_audio_p.xpps` (voice lines and the scenes' lip-sync records), and the dialogue archives `art\cache\psarc\<name>_a.psarc`, `_b.psarc`, `_a_p.psarc`, `_b_p.psarc` (Wwise `.wem` files under `/dialogue`: `brazilian_a/_b.psarc` are the Brazilian dialogue). The cut-scene films (`art\movies\*.bsf`) are H.264 pictures only, the same in both copies; `music_*.psarc` has no language. The file layer reads each voice file the game opens in the voice language when the copy has it, under the name the game asked for (one log line per file). The names come from the game's own table (the number is the place: 1 english, 2 french, 7 portuguese, 17 brazilian, 18 british, 20 latino...). A language the copy has no voices in is left out with one warning at the start.
- Add-ons: `src/libs/appcontent.cpp` implements `sceAppContentInitialize`, `sceAppContentGetAddcontInfo` and `sceAppContentGetAddcontInfoList` (layouts and error codes: facts from shadPS4's source). New setting `dlc_dir`: a folder of add-on packages (`*.pkg`); each package's content id (header, 0x40) gives its label, and only those of this copy's title id count. The game asks for eight labels (`UNLOCKAPPLICATIO` and the seven costume unlocks) and counts one as owned when the call returns 0 with status 0 or 4 (its code at `eboot.bin+0x571a96`, EU 1.07); the seven US packages are licences without data (content type 27), answered with status 0 ("no extra data"). Until now the import stub's 0 (the game zeroes the answer first) made the game count all eight as owned on either copy; without `dlc_dir` it now sees none.
- A copy without update 1.07: both discs' own program (1.00) is linked at a fixed address (ELF type 0xFE00) and the port cannot load it, so such a copy cannot start at all. The log now says it plainly ("update 1.07 of the game was not found: ... the port needs update 1.07"); the run ends in `Linker::LoadGame`, before the file layer starts, so that line comes at the end, after the loader's reason. An update of another version (APP_VER other than 01.07) runs, with a warning in the log and a notice over the game ("Update 1.07 of the game was not found: the game runs as version ...").
- Checked: US copy with `--game_language=17 --dlc_dir="C:\PS4 Dumps\inFAMOUS_Second_DLC"`: seven add-ons found, the game asks for the eight labels twice, seven owned and `UNLOCKAPPLICATIO` not; infirmary at 94 FPS. With `--game_voice_language=1`: the six Brazilian voice files read from the English ones (the size the game read is the English pack's), Brazilian text, the game runs on (45 s; sound off, so the voices were not heard). EU copy with `--game_language=7 --game_voice_language=17`: the warning, Portuguese as before, no add-ons. US copy with `--game_patch_dir=` empty: the plain line. An update folder whose param.sfo says 01.05 (linked to the real 1.07 files): the warning, the notice shown, the game runs. `tools\replay.ps1 -Name all -Check`: the same.
- Next: hear the voices with sound on; what the game shows for the add-ons (the costume menu); a call of `Vfs::Init()` in `src/main.cpp` before `Linker::LoadGame` would put the update line first.

## 28/11/2026: the title id comes from the copy in use (EU CUSA00004 or US CUSA00223)

- The owner (28/11): the port runs either copy of the game, whichever the player has. `Runtime::TitleId()` (`src/core/runtime.cpp`) reads `TITLE_ID` from the copy's `sce_sys/param.sfo` (the update's, else the base's), CUSA00004 when it cannot. The saves' folder and backups (`src/libs/savedata.cpp`, no longer a fixed "CUSA00004") and F8's copy of the saves (`renderer.cpp`) follow it: each copy keeps its own saves.
- Checked: the EU copy (infirmary, save 01) still files its saves under `savedata\CUSA00004` and loads them. The US copy (`C:\PS4 Dumps\CUSA00223-app` + `-patch`, unpacked by the owner) ran earlier the same day with every linker patch applied (both 1.07 programs have the same bytes there), Brazilian Portuguese with `--game_language=17`, and the EU save loading (`out\us2.log`); with this change its saves go to `savedata\CUSA00223`.
- Next (`local/handoff/PLAN-2026-11-28.md`): carrying saves between the copies in the launcher, the languages each copy carries in the launcher, voice and text languages chosen apart, the US add-ons (seven unlocks), a clear message for a copy without update 1.07.

## 28/11/2026: small items of Secundario's review of e570801 and 345590f

- A DLSS try's thread cannot throw into the game's call (`BeginTry`: a failed `std::thread` is a failed try). It stays detached: the port ends with TerminateProcess, no destructor runs under it.
- A restart (which releases NGX's feature) waits until the last frame DLSS ran in is at least four frames back, besides the seconds of the try's delay. Checked: frames failing from 30 to 33 s, DLSS back at 34.97 s with NGX started anew.
- `game_language` with a language the copy does not carry: on the EU copy, 17 (Brazilian Portuguese) makes the game open the English files and run as usual (infirmary, 40 s, `--log_level=debug`). The launcher will offer only what the copy carries.

## 28/11/2026: the game's language is a setting (`game_language`)

- `sceSystemServiceParamGetInt` answered the language parameter with English (US) always (`src/libs/systemservice.cpp`). It now answers the setting `game_language` (the PS4's numbers, English US by default: 1; the list is in `src/core/runtime.h`; 7 Portuguese (Portugal), 17 Portuguese (Brazil), 20 Spanish (Latin America)). The game shows a language only when its copy carries it: the EU copy in use has no Brazilian Portuguese, the owner's US disc has it (`local\handoff\work\us-copy-compare.md`, `local\handoff\work\m6-survey.md`); the move to the US copy waits for its 1.07 update.
- Checked: infirmary (save 01) with `--game_language=7 --log_level=debug`: the game asks once (`ParamGetInt(id=1) -> 7`) and opens `lang_portuguese_text` and `lang_portuguese_audio` and no other language's files. Without the setting nothing changes.
- Not yet: a language choice in the launcher (with the US copy), and the DLC calls (`sceAppContentInitialize`, `sceAppContentGetAddcontInfo` still reach import stubs answering 0: left as they are until the owner says which DLC he has).

## 28/11/2026: DLSS's tries on a thread of their own, a real restart after failed frames (Secundario's review of cd383e8)

- `src/gpu/renderer.cpp` is back to Windows line ends: cd383e8 had turned all 16,010 lines into Unix ones (a `sed -i` used to add an include), so that commit shows 16k lines for a 62+/9- change. The other files touched since 27/11 were checked: only this one.
- Starting NVIDIA's NGX takes about two seconds: a try at the walker's last pass stopped the game that long (measured: due at 32.97 s, done at 34.74 s). Tries now run on a thread of their own (`Host::Dlss::BeginTry`, `TryResult`), and the game goes on with its own anti-aliasing until DLSS is ready: the same test (frames failing from 30 to 33 s) brings DLSS back at 34.97 s with no frame over 50 ms.
- After a run of failed frames a try stops NGX and starts it anew (`Host::Dlss::Restart`, the bridge's `stop` then `start`), not the same DLSS again (which could stop and come back up to five times).
- When the bridge did not come up at all (an old driver, a missing `nvngx_dlss.dll`: causes that last), three tries in the first 17 seconds instead of five: with `--dlss_test_start_fails=9`, tries at 7, 12 and 22 s fail and the game keeps its own anti-aliasing, with one notice.
- `tools\replay.ps1 -Name all -Check`: the same.

## 28/11/2026: DLSS is tried again after it stops, with a notice on the screen

The owner asked (28/11): "E se for uma pequena falha e ele conseguir ligar depois, ele tenta pelo menos?". Until now NGX was started once (`Host::Dlss::Start`, at the presenter's start) and a run of failed frames turned DLSS off for the rest of the run.
- `DlssStop` / `DlssTryAgain` (`src/gpu/renderer.cpp`): when the bridge did not come up, or about one second of frames failed, the game's own last pass and FXAA take over at once (as before), and DLSS is tried again after 2, 5, 10, 20 and 30 s (five tries in a run). A try starts NGX again if it was not up (`Host::Dlss::StartAgain`, with what `Start` was given; the bridge cleans up after a failed start), then, when DLSS can run, leaves the FXAA out again (`Linker::ReapplyGameFxaa`) and the next frame uses DLSS (its history starts again). A picture format DLSS cannot write stops it for good, as before.
- Notices in the corner (`Host::Notice`): "DLSS did not start" or "DLSS stopped working" with "the game's own anti-aliasing for now", "DLSS is back", and after five failed tries "DLSS could not start again".
- Test settings: `dlss_test_start_fails=N` (the first N starts fail), `dlss_test_fail_at=S --dlss_test_fail_for=D` (frames fail from second S for D seconds).
- Proof, rooftop (save 32), DLSS Balanced: with `--dlss_test_start_fails=2` the first start fails at 1.9 s, the game's FXAA comes back at the first frame (6.2 s), try 1 at 8.2 s fails, try 2 at 14.9 s starts NGX, the FXAA goes out again and DLSS runs; with `--dlss_test_fail_at=30 --dlss_test_fail_for=3` DLSS stops at 30.97 s and runs again at 32.98 s (try 1), and with `--notice_at` both notices are shown (`out\dlssNotice.log`). `tools\replay.ps1 -Name all -Check`: the same.

## 28/11/2026: fixes from Secundario's review of 998cacc and b99baf6

The first code review done by the Secundario session (the cloud credit is spent until 15/12); report: `local/handoff/work/secundario/review-998cacc-b99baf6.md`. No real bug; two risks fixed:
- The spray-can badges follow the bindings: the block of the key bound to the pose (`IconName(Control::kSideways / kShake)`, Z and X by default; F1 can change them), and the game's picture when there is no sprayed block for that key.
- When the DLSS bridge never comes up, the game's last pass gives the FXAA back (as before) and the scene's draws are no longer shifted for a DLSS that will not run (`s.dlss_off`).
- Nit: `Ps4DofStep`'s memory of what it wrote is emptied past 64 places.
- Checked: `tools/replay.ps1 -Name all -Check` the same on the four recordings.
- Left as nits: a protection change re-records a whole mapping while recording; the badge's alpha takes the larger of the two.

## 28/11/2026: the spray can's motion prompts show their key; small replay items of the twelfth review

- **Key badges** (owner, 28/11: "faz a plaquinha"): the game's prompts to hold the controller sideways (a hand holding it on an orange block, a8 391) and to shake the can (a strip of three pictures of Delsin, a8 388) are drawings of the motion, with no button symbol. On the keyboard and mouse a sprayed key block now goes over their orange: Z on the sideways hand (lower right), X on each picture of the shake strip (lower left, Delsin kept whole); on a controller the game's pictures stay. `PromptPaint::kBadgeSideways` / `kBadgeShake` in `src/gpu/textures.cpp`, `Prompts::PaintBadge` in `src/gpu/prompt_pictures.cpp`; the blocks `assets\button-icons\spray\white\key_Z.png` and `key_X.png` drawn by `tools\draw_spray_badges.ps1 -Key Z|X -Only keyboard` (the same look as the approved T block). Each picture is listed in both sizes the packs hold (128x128 and 256x256; 512x128 and 1024x256): keys and probes computed from the packs (`local\handoff\work\secundario\hcan-keys.py`, `hcan-probe.py`; the method gives exactly the keys Secundario had for the small ones; each probe unique among every texture of its shape). Preview: `local\handoff\work\secundario\badge-preview.png`. Not seen in the game yet (no test save reaches the graffiti tutorial): the owner's new game of 28/11 will.
- Twelfth review, small items: the recorded command line in UTF-8 (N1); running out of memory while recording ends the recording as failed instead of an exception into the game's call (N5); `gpu_fast_registers`' check mode read once (N6); the DLSS pause rule off while a replay plays (N9). Left: N7 (a call's gap includes waiting for the reader's lock), N8.
- Checked: `tools\replay.ps1 -Name all -Check` the same on the four recordings (worst tile 0.01-0.03); live rooftop the same, city 2 tiles over 3.0 at the tile 6,8 that varies between live runs.
- The owner's play saves were set aside for a new game: `local\user\savedata-before-fresh-start-2026-11-28`.

## 27/11/2026: fixes from the twelfth review (90b62ce..73a0b70); replays now match the live picture

The cloud review (`cloud-research\relatorios\2026-11-27_2120-review-90b62ce-to-73a0b70\relatorio.md`, 3.42 dollars, the last one the cloud credit allows until 15/12) found four bugs and six risks, nearly all in the replay, and two points of normal play.

- **Normal play.** R5: the game's FXAA is patched out only when the scene size is taken (`linker.cpp`, `PatchRenderSize`): with a `render_scene_height` the game does not take, DLSS never runs and the picture had no anti-aliasing. R6 (`Ps4DofStep`): a step it wrote is not rewritten again (at DLSS Quality the 2/3 scale made a rewritten step of 3k texels a whole number again), non-finite steps are left alone, and a program known not to be the blur is not looked up again on the next draws (the lookup ran on every draw).
- **Replay.** B1: mapping changes recorded right before a wait are made inside the walker's wait (`TakeMappings`). B3/R2: a new or changed card-visible mapping carries all its pages in its event (the replay makes it zero-filled), `sceKernelMprotect` counts as a change of the list, and the recorder forgets what it recorded of pages when the list changes. B4: every read of `events.bin` is bounds-checked, and a recording is complete only with `complete: 1` in its header (written at the end; a recording cut short is refused). B2/R4: the renderer's state (format 2) keeps the whole list of where each picture is found (its stencil's address, its layers') and each picture's `written`, and `draw_counter`. R1: pages the port itself writes (`Renderer::NoteWrite` → `Replay::NotePortWrite`) are recorded at the next event whatever their bytes (a first try that forgot every page waiting to be taken made the recordings 1.3 GB and too slow). R3: `ForgetWrittenPages` takes the pages while a recording runs. N2: a recording starts by deleting an older one's files. N3: the clock no longer overflows after days. N4: the replay's thread is checked.
- **The four recordings made again** (format 2; `local\handoff\work\record-all.ps1`): roof-off, market-off, pier-off, roof-balanced, 455-582 MB of events each; their replays against the live picture: worst tile 0.01, 0.04, 0.01 and 2.46 (DLSS) of 255 (before: 7.1, 8.6, 8.1, 7.3 with 5-16 tiles over 3.0); `tools\replay.ps1 -Name all -Check`: all the same.
- Not done: N1 (non-ASCII characters in the recorded command line), N5 (allocation failures while recording), N6, N7 (a call's gap includes waiting for the reader's lock), N8, N9 (the 250 ms DLSS rule while playing with long gaps).

## 27/11/2026: the walker's speed settings measured again on the replays (no change)

Measured live these were inside the noise; on the market replay (`local\handoff\work\sweep-27-11.ps1`, 5 alternating plays a side, the walker's time) the current values hold: `gpu_touch_thread` on 10.04 against off 10.88 ms; `gpu_record_thread` on 10.79 against off 10.91; `gpu_touch_table_words` 64 10.11 against 32 10.54; `gpu_sync_gap` 16 against 8 and 32, `gpu_submit_thread` on against off: within 0.1 ms. `gpu_sync_heat` 30 and 120 both looked better than 60 on the market (the market's plays drifted 0.3-0.6 ms between batches that hour); on the rooftop replay, which varies less, 60 / 30 / 120 gave 8.538 / 8.516 / 8.559 ms: no change. Lesson: A/B on the market replay needs both values in the same batch and a second scene before a change.

## 27/11/2026: batches cut into pieces of 512 draws instead of 256 (task 44, measured with the replay)

- `gpu_piece_draws` 256 → 512 (`src/core/runtime.h`): a long batch goes to the card every 512 draws and dispatches instead of every 256. Live it had looked like no change (noise of ±0.4 ms); on the replays (`tools\replay.ps1 -Option gpu_piece_draws -Values 256,512 -Runs 5`, plays alternating): market walker 9.430 → 9.319 and 9.736 → 9.566 ms (frame 14.94 → 14.83, 15.36 → 15.17); rooftop with DLSS Balanced walker 8.427 → 7.981 ms, frame 12.85 → 12.39. The picture check on the four recordings at 512: all the same (worst tile 0.01-0.03).
- Also measured on the replay and left out (no gain beyond its resolution of about 0.1 ms with 5 plays a side): `Config::Get` inline (rooftop walker 8.487 → 8.483 ms) and the written-out compares of task 45 F4 (8.702 → 8.605, then 8.520 → 8.628).

## 27/11/2026: four recordings, the picture check on them, DLSS history while recording

- Recordings in `local\captures\replay\` (each with the game's picture of its last frame, `live.png`): `roof-off` (save 32), `market-off` (save 34), `pier-off` (save 03), `roof-balanced` (save 32 with DLSS Balanced), 60 frames each from second 32 (the rooftop without DLSS from 30). Two plays of each give the same picture (worst tile 0.01-0.03 of 255); against the live picture: market 6 tiles over 3.0 (worst 8.6, at the tile 7,5 that also varies between live runs), pier 5 (worst 8.1), rooftop 14 (worst 7.1), rooftop with DLSS 16 (worst 7.3).
- DLSS while a replay is recorded: the recorder slows the game to a few frames a second, and DLSS started its history again after every pause over 250 ms, so the live picture had no history and the replay's had (52 tiles different). While recording, only a frame without DLSS starts it again now (`renderer.cpp`, the DLSS frame): 16 tiles, as without DLSS.
- `tools\replay.ps1 -Name all -Accept` keeps each recording's picture from this build as `ref.png`; `-Check` compares with it at a tolerance of 0.1 (two plays differ by 0.01-0.03). The four recordings pass; turning the depth-of-field step off (`--dof_ps4_step=0`) makes `roof-balanced` fail (5 tiles, worst 0.18), so the check sees a change that small. The whole check takes about a minute; `tools\pictures.ps1` (live, 6 scenes, ~6 minutes, tolerance 3.0) stays for what the replays do not cover.
- Market timing: three plays without pictures gave the walker 10.39, 10.97 and 10.29 ms, so A/B on the market needs more plays than on the rooftop (12.392 and 12.377).

## 27/11/2026: replay, a few frames of the live game played back without the game; the register fast path on

The owner asked for faster, steadier tests (PLAU 27/11 ~22:30, "pensa bem no que vai fazer pra gravar"). Design and an independent review before any code: `local\handoff\work\replay-design.md` (the review found 13 problems in the first design; the second one answers them).

- **Recording** (`--replay_record=<name> --replay_at=<s> --replay_frames=<N>`, `src/core/replay.cpp`): at the first call of the game into the command reader after a flip past that second, the reader brings everything to a quiet point (the batch sent, held writes released, the card settled) and the recorder keeps the card-visible memory and the runtime area's pieces (`snapshot.bin`), the mappings, the pages written but not yet taken, and the renderer's own state (`Renderer::SaveReplayState`: the registers carried between submissions, each compute queue's, the memory look's heat, the global store, and every picture drawn on the card, read back). Then, for N frames, each call (call start, graphics submission, compute submission, submissions done) and each WAIT_REG_MEM of the stream, with the time the game spent before it and, for submissions and waits, the pages written since whose bytes changed (`events.bin`). Pages the renderer takes are reported by a hook of `AddrSpace::TakeWrittenPages`/`ForgetWrittenPages`. The recorded run saves the picture of the last recorded frame (`gpu_save`).
- **Playing** (`--replay=<name>`, `tools\replay.ps1`): the port starts without the game, takes the recorded run's settings (its command line, then its own), makes the mappings again at their addresses (`Kernel::Memory::Restore`), writes the memory back, puts the renderer's state and pictures back, and makes the same calls in the same order with the same pages written before each and the same pauses; a wait gets its pages inside the walker where it got them live (met at once: before the first test; after waiting: after about as long). The walker's time per frame after 10 warm-up frames is printed.
- **Proof, rooftop, save 32, DLSS off, 60 frames from second 30** (`local\captures\replay\roof-off`: snapshot 1.6 GB, events 463 MB, pictures 231 MB): 1698 waits, all met the way they were live; two plays give the same picture (worst tile 0.01) and walker times 12.392 and 12.377 ms; against the live picture 14 tiles over 3.0, worst 7.1 (two live runs of the rooftop differ by up to 5.8); a play that leaves the submissions' pages out (`--replay_skip_pages=1`) fails loudly (46 draws given up by the card, then a crash). A play takes 9 s instead of 50.
- Found on the way: taking a picture (`gpu_save`) turns presenting ahead off, so timing plays are made without one (12.4 ms with a picture, 8.9 ms without); the first recorder recorded every waiting page again at every call (5.4 GB in 20 frames): now only pages whose bytes changed.
- **The register fast path is on** (`gpu_fast_registers=1`, task 45 F1, written by a helper session on 27/11: runs of SET_*_REG, NOP context writes, INDEX_TYPE and NUM_INSTANCES applied in one loop, `Renderer::TakeRegisterPackets`). Live it could not be judged (six market pairs, mean −0.08 ms in noise of ±0.4). With the replay of the rooftop, 2 x 5 alternating plays: the walker 8.870 → 8.766 ms and 9.269 → 9.037 ms; its picture equals the one without it (worst tile 0.01). Its check mode (`=2`) had found 0 differences in city, market and tunnel. Live pictures of roof, market and pier after it: within the usual variation.
- Not yet: recordings of the market and the pier, a recording with DLSS, the picture check (`tools\pictures.ps1`) on recordings.

## 27/11/2026: the build lets the compiler inline the walker's small helpers (task 45, second cut)

- CMake's RelWithDebInfo flags are `/O2 /Ob1`: only functions marked `inline` are inlined, so the walker's many small helpers stayed calls on every draw. `CMakeLists.txt` now replaces `/Ob1` with `/Ob2` (the compiler chooses).
- Measured on the market (`tools\speed.ps1 -Scene market -Exes build\ab-old\ssn.exe,build\RelWithDebInfo\ssn.exe -More --gpu_part_times=0`, old = the same code with `/Ob1`): the walker 9.54→8.78 and 9.98→9.19 ms in two pairs (a third was refused: a remote-screen program used the card, which also made the whole machine slower than usual, card ~10.8 ms). Frame 13.80→13.27 and 14.20→13.98 ms.
- Pictures (`tools\pictures.ps1`): infirmary, pier, market and roof the same as the kept pictures; city changed a little once (2 tiles, worst at tile 6,8) and was the same on the next run, with the old build the same tile is the worst (7.63); the tunnel with combat changed a little with both builds (2 and 4 tiles).

## 27/11/2026: the picture check no longer compares a picture left by an earlier run

- `tools\pictures.ps1` compared `out\pic-<scene>-<second>.png` after each run; when `tools\shots.ps1` refused to run (another program used the graphics card), the picture of an earlier run was still there and was compared as if new, so three checks on 27/11 gave the same numbers without running anything. The picture is now deleted before each run, and a refused run reads `NOT RUN`.

## 27/11/2026: the walker reads the processor's clock per draw only while measuring (task 45, first cut)

- The walker timed its parts (targets, memory, programs, pipelines, recording, dispatches, and the parts inside the pixel program's choice) with about fifteen readings of the processor's clock per draw, also when nobody measured. Now `Tick` (`src/gpu/renderer.cpp`) reads it only when `gpu_times` is on, set once per frame; otherwise the sums stay 0 and the draw pays one predictable branch per reading.
- `gpu_part_times` (default on, only matters with `gpu_times`): 0 keeps the pace lines but leaves those per-draw readings out, so `tools\speed.ps1` can measure the speed the player gets.
- Measured on the market (`tools\speed.ps1 -Scene market -Option gpu_part_times`, 3 pairs): readings off was faster in every pair (frame 14.01→13.34, 16.59→13.46, 14.17→14.05 ms; walker 9.84→9.30, 10.85→9.56, 10.05→9.86 ms). The whole machine was slower than usual in that hour (card ~10.8 ms against ~7, a remote-screen program used the card), so the size is not a clean number; a clean pair is pending.

## 27/11/2026: the depth of field's blur has the PS4's size on the screen with DLSS (task 43)

Found and built by a helper session (`local/handoff/answers/43-far-blur-vs-ps4.md`), applied by the main session with the setting turned on by default.

- The owner found the distance too blurred. It is the game's own depth of field, strong by design (on the rooftop, save 32, leaving it out makes the far skyline 28% sharper). But its blur steps one texel of its half-size picture: with DLSS that picture is smaller (556x312 at Balanced against the PS4's 960x540), so the blur reached 1.5-1.7 times further on the screen than on the PS4.
- `dof_ps4_step` (on by default; `src/gpu/renderer.cpp`, `Ps4DofStep`): for the blur's pixel program (known by its code, FNV-64 `0xade36c1fdb4dabd2`), the two step words in that draw's own constants are rewritten to the same number of texels of a 960x540 picture before the draw reads its memory. Applies only when the scene is drawn smaller than 1920x1080; a value already rewritten is not touched again.
- Checked by the helper: the far skyline at Balanced loses 2.8% of its sharpness against native 1080 instead of 4.6% (Quality 2.3% instead of 2.8%); lights test PASS; tunnel with combat with Vulkan's checker, translator 698/698, 0 messages; pictures off/on differ no more than two runs of the same setting. The owner cannot record a PS4 clip of that place, so the reference is native 1080 lines, where the step is the PS4's. Built here; not run here (another program held the graphics card).

## 27/11/2026: the walker's pixel-program memory made cheaper to look up

Built and measured by a helper session (`local/handoff/work/mt/memo-report.md`, "Round 2"), applied by the main session as delivered (`memo2.diff`).

- `gpu_wide_memo` (`src/gpu/renderer.cpp`): a dense array of tags is checked before an entry, entries are packed, the key is hashed with CRC32, and only the attribute inputs the program really reads are part of the key (more draws now find their answer: market 2,773 a frame, from 2,264).
- Checked by the helper: check mode 180 s each on the city, the market and the tunnel with combat, 0 differences; pictures (only moving people, Delsin's pose, rain, smoke differ), lights test PASS, tunnel with combat with Vulkan's checker (translator 697/697, 0 messages), flicker test PASS. Market, 3 alternating 5-minute pairs against the build before: 11.93 -> 11.73 ms, frames over 25 ms 7 -> 3, the card equal at 7.63 ms. Not built and run here (the helper holds the card); the diff is the one it built and tested on `86f9496`.
- Tried and left out: the same kind of memory for vertex programs (0.06 ms, kept in `work/mt/vertex-memo.diff`) and a cheaper state lookup (no gain).
- Also on 27/11, read-only research (task 44, `local/handoff/answers/44-stop-points.md`, 47 agents with two skeptics per finding): of the ~150 stop packets a frame only ~15 end a batch, 2 of the 16 "the game was about to see a write" cuts are really needed; all the safe cuts together are worth 0.15-0.4 ms a frame; the walker's big cost is drawing (5 of its 9 ms).

## 27/11/2026: the walker remembers its pixel-program answers across draws and frames; the multi-core work closed

Built and measured by a helper session (`local/handoff/work/mt/`), read and applied by the main session.

- **`gpu_wide_memo` (on by default; 0 off, 2 check mode):** `PixelFor`'s answer (the variant, the texture and sampler slots, the pictures read) is kept by everything it was worked out from (the program, its descriptor words, the registers, the pictures drawn into, the vertex outputs, the bias), compared in full, not by hash alone. An answer holds while no picture was added (`target_changes`), no texture-cache entry was erased (`Textures::Cache::Structure()`), and each texture it reads is still unchanged this frame. It answers 87% of the market's long-way asks.
- Checked by the helper: check mode (the long way worked out too and compared) 180 s each on the city, the market and the tunnel with combat, 0 differences, loading included; pictures 6 scenes same; lights test PASS; tunnel with combat with Vulkan's checker: translator 698/698, compute differences within the baseline, 0 messages; flicker test PASS; 5 minutes in the market: 11.78 ms and 0 frames over 25 ms (off: 12.01 ms, 5 frames over 25 ms). Gain: market about 0.3 ms a frame (6 paired rounds), city 0.1 (bound by the card). Checked here: build, market 11.72 ms.
- **The multi-core attempts are closed** (`work/mt/step1-report.md`, `phaseA-design.md`, `B1-report.md`, `B2-report.md`): helper threads that decide draws ahead were always right (0 disagreements in check mode, 91-96% of the draws covered) but the frame got slower in every variant (market 12.3-13.4 -> 14.0-15.3 ms): about 150 stop points a frame make the walker wait for the helpers, and a helper's draw costs twice as much beside the busy walker. Code kept in `work/mt/B2.diff`.

## 27/11/2026: the game's FXAA comes back when DLSS cannot run (task 40, item 1)

- With DLSS the game's FXAA is left out (`dlss_skip_fxaa`, a two-byte change in the game's code at load). It was left out also when DLSS's files were there but DLSS could not run on the card or turned itself off during the run: the picture then had no anti-aliasing at all. Now `Linker::RestoreGameFxaa` (`src/core/linker.cpp`) writes the game's two bytes back (the page made writable for them, the processor's instruction cache flushed) wherever the renderer turns DLSS off, and at the game's last pass when DLSS was never ready; it takes effect at the next frame, once.
- New test setting `dlss_test_unready` (DLSS never ready although its files are there).
- Checked: city with DLSS as usual: the FXAA stays out as before; with `--dlss_test_unready=1`: the log says the FXAA is back at second 6.6, and the picture matches a run with `--dlss_skip_fxaa=0` (7 tiles differ, rain and cars only).

## 27/11/2026: the condition-wait test accepts a wake on its own

- `src/tests/timed_wait_test.cpp`: after one condition signal it asked for exactly one waiter awake, and failed about once in 60 runs, because a condition wait may wake without a signal (POSIX allows it; the port's does when its Windows wait returns early). It now accepts one or two, with the reason in a comment (task 40, item 10, first half). Checked: 30 runs, 0 failures.

## 27/11/2026: steady picture safe from invalid numbers; small fixes from the fifth review (task 40)

- The steady picture (`src/gpu/steady_blend.cpp`): a history value that is not a number or infinite is no longer kept (it would have stayed in the mean for good), and motion that is not a number counts as large motion (the frame as it is). Item R3 of the fifth review.
- `dlss_steady_bloom` takes 0 to 128 frames (N4). `full_speed` (`src/main.cpp`): when Windows refuses the call, the processor-speed part alone is asked for, and both results are logged (R6).
- The picture check (`tools/picture_compare.py`): four tiles or fewer over their tolerance are at most "changed a little", however strong: a person who came or went (they appear at random) changed 2 tiles of the market by 23 levels.
- Checked: build; `tools/lights_test.ps1` PASS (glass 0, roof lamp 0, circled lamp 2); city with Vulkan's checker: 0 messages; picture check: city same, market changed a little (that pedestrian).

## 27/11/2026: a test for the far lights with DLSS (task 40, item 9)

- `tools/lights_test.ps1` (with `tools/light_flips.py`): standing still at the Poem Tree corner (save 10), DLSS Balanced, the brightness of the three parts of the picture the owner saw blink (the glass front, the roof lamp, the small lamp he circled) is logged every frame for 20 seconds; it passes when none jumps away by more than a level and comes back more than 4 times. About 2.5 minutes.
- Proved on `ffc3916`: as it is, PASS (glass 0, roof lamp 0, circled lamp 2); with `--dlss_steady_bloom=0` (which also turns off the depth of field's steady copy), FAIL (glass 1, roof lamp 570, circled lamp 110).

## 27/11/2026: a picture check after each change (task 35)

- `tools/pictures.ps1` runs six still scenes of the fixed saves (infirmary, pier, city, tunnel before the fight, market, rooftop), keeps one picture of each through `tools/shots.ps1`, and compares it with the one kept as good (`local/captures/reference`, never in the repository): `tools/picture_compare.py` cuts both into 16 by 9 tiles and gives "same", "changed a little" or "changed a lot", with a sheet (kept, new, difference) in `out/` when not the same. `-Accept -Runs 5` keeps the pictures of this build and learns from four more runs how much each tile moves by itself (Delsin breathing, rain, traffic: up to 20 levels in a tile of the tunnel), so only a change beyond that counts.
- Proved on 27/11 on `8f0f3b3`: a clean run gives "same" in all six scenes; leaving out pass 6 of the city gives "changed a little" (14 tiles: the buildings at the back); leaving out passes 6 to 28 (the scene's geometry) gives "changed a lot" (142 of 144 tiles). Leaving out pass 42 (the forward draws) was not caught in the city and the market: at those moments that pass changes too little of the picture.
- Use: `.\tools\pictures.ps1` after a change that touches the picture; `-Scenes city,market` for some; `-More` adds settings to every run.

## 27/11/2026: fix from the eleventh outside review (commits `4dc00c5` to `90b62ce`)

The review (cloud, 0.94 dollars) found no bug: `SteadySlot` keeps every side effect that matters (a texture used every frame cannot be evicted, a changed one is never answered the short way), `MakeSigned`'s tables give the old bytes for every input, `dlss_preset` and the View gesture's state are sound. One risk fixed (`src/gpu/textures.cpp`): a texture found changed was read and compared up to three times in the frame (`SteadySlot`, `Replaces`, `PlainSlot`), and the fingerprint counts in the log were inflated; the entry now remembers the frame it was found changed. Checked: city, DLSS Balanced, 9.28 ms; the hand scanner's prompt as before.

## 27/11/2026: the View gesture starts clean when an Xbox-style controller comes back; the steady depth of field checked for trails

- The View touch pad gesture's state (`src/host/gamepad.cpp`) lives with the controller now and is made new when the controller goes away; before, a controller coming back with View still held could carry a half-made hold (no finger until View was let go, or a jump of the finger). From the tenth review (N1). Checked: build only; no Xbox-style controller here.
- The steady depth of field (`dlss_steady_focus`) checked by the second session for trails behind moving things (`docs/dlss.md`): none with the camera turning in the city or enemies running in the tunnel; the circled far light, 0 jumps in 2,578 frames.

## 27/11/2026: where the card's time goes, and a setting for DLSS's model

Measured by the second session (`local/handoff/work/secundario/a3w-report.md`, sections "Card side", "Sprite pass", "A3-P").

- The card's 7.0 ms in the city at DLSS Balanced, by pass: the first compute pass (530 to 760 dispatches) 1.31 ms, the G-buffer 0.98, DLSS itself about 1.2 (booked on the HUD's first draw, where the port runs it), the lighting compute 0.69, forward draws 0.42. DLSS's cost follows the 1920x1080 output, which is why Performance barely lowered the card (7.0 to 6.8 ms). Without DLSS at 624 lines the card needs 5.72 ms and the frame is 8.26 ms of processor work alone (walker 6.07, game 2.19). The walker's savings reach the frame only when the card is under 6.9 ms.
- New setting `dlss_preset` (empty: the kit's own choice, as before; `E`, `F`, `J`, `K`, `L`, `M`): the model DLSS is asked to use, set as the kit's render-preset hint for every mode before DLSS is made (`dlss-bridge/ssn_dlss.cpp`; bridge interface 3). **On this machine it has no effect yet:** the kit reports that a global model override of NVIDIA's driver (the NVIDIA App's DLSS setting) picks the model for every program, and it wins over the hint. Every DLSS number in the project so far, sharpness included, was taken under that override. Checked: the default runs as before (city, Balanced: frame 9.19 ms, card 6.93).

## 27/11/2026: one look into the texture cache for a texture that has not changed (speed job A3-W)

Found and measured by the second session (`local/handoff/work/secundario/a3w-report.md`), read and applied by the first.

- The city records about 4,700 draws a frame (not 1,300), so the walker's `DrawOne` costs about 0.54 microseconds a draw. A texture a program reads that is already on the card, with nothing pending and unchanged, now takes its slot with one look into the cache instead of three (`Cache::SteadySlot`, `src/gpu/textures.cpp`; `TextureSlot` in `src/gpu/renderer.cpp`; setting `gpu_texture_steady`, on by default, README line). The other cases (pending, no room, changed, the OPTIONS page's pictures, tracing) go the long way as before.
- `MakeSigned` uses tables made once with the same formula (the bytes are identical): a biased texture sent again every frame cost 0.1 ms a frame in `lround` calls.
- Measured, DLSS Balanced, with sound, two rounds each (frame, walker): city 9.38/9.34 ms (6.57/6.66) before, 9.34/9.31 (6.50/6.44) after; tunnel with combat 8.50/8.47 (5.64/5.74) before, 8.45/8.46 (5.63/5.58) after. The walker is 0.1 to 0.15 ms faster, but the frame gains only 0.03 to 0.04 ms: the game waits that much longer for its particle results behind the card (7.0 ms). Checked here: build, and the hand scanner's painted prompt as before.

## 27/11/2026: fixes from the tenth outside review (commits `f286aa9` to `f05c15d`)

The review (cloud, 1.55 dollars) found no crash or memory bug. Fixed here:

- **Depth of field with DLSS** (`src/gpu/renderer.cpp`): the draw that reads the steady scene must now also read the scene's depth (a picture of the scene's size that is neither float colour nor the motion picture), draw into a float picture, and the scene must be smaller than 1920 wide, as for the bloom; before, another half-size pass reading the lit scene could have been taken. The log names the setting of each chain. Checked: the circled light still does not blink (2 jumps in 20 s), and the log shows the same program, `0x10ece11400`.
- **Coloured prompt pictures** (`src/gpu/prompt_pictures.cpp`): a pixel of the old symbol with nothing of the shape within reach (a stroke wider than about 16 pixels) takes the shape's own middle colour instead of keeping the old symbol's; the new glyph is laid with the shape's own alpha, so it can never reach past the shape.
- **Icon families** (`src/host/gamepad.cpp`): the 300 ms hold-off between the Sony and Xbox families restarts only on a real change, and a press held while the hold-off rejected it takes over once it is over (before, it was not looked at again until let go). A line that could never run removed.
- README: `dlss_steady_focus`.

- Stencil glyphs for the rest of the keys and mouse buttons a binding can show (arrows, punctuation, NumPlus/NumMinus, mouse 4 and 5, the wheel): `tools/draw_stencil_glyphs.ps1` draws 105 now (21 more; the named keys and mouse pictures were drawn again, with other random roughness). Before, such a binding kept the game's PlayStation symbol for a keyboard player.

Left open: what the depth of field does with the steady scene behind moving objects (not measured with traffic or people walking past; the depth of field reads only the colour channels, so alpha is not involved); the controller's View statics are not reset when the controller is lost.

## 26/11/2026: the game's coloured prompt pictures follow the controls, in the game's colours (interface job, stage 6)

Written by the second session (`local/handoff/work/secundario/stage6-report.md`), read and applied by the first. The owner: "qualquer coisa que seja vermelho, azul ou laranja no original tem que ficar na cor do original".

- Seven of the game's coloured prompt pictures are listed in `kPromptPictures` (`src/gpu/textures.cpp`): the blue triangle (Heal) and the red square (Execute) in their dark brush circles, the orange and grey R2 blocks of the spray can, and the red stencil R2 and L2 blocks. For an Xbox-style controller and for the keyboard and mouse, `RepaintSymbol` (`src/gpu/prompt_pictures.cpp`) paints the game's own symbol out with the shape's colour around it and lays the family's glyph in its place, as tall as the old symbol and in its own colour: Y and F, X and C, RT and the left mouse button, LT and the right mouse button (the keyboard's glyph follows the binding; a key with no glyph keeps the game's picture). The shape and its colour stay the game's; a Sony controller keeps the game's pictures.
- The glyphs are drawn by `tools/draw_stencil_glyphs.ps1` into `assets/button-icons/stencil` (84 pictures: the Xbox buttons, A to Z, digits, F keys, named keys, three mouse pictures).
- Checked offline by the second session: `symbol_repaint_test` passes for the 7 pictures with both families (the shape unchanged to the pixel), the probes match their own copies and nothing else in every pack. Checked here: build, and the hand scanner as before. **Not seen on the screen yet**: no test save is at one of these prompts. Not done: the d-pad pictures (a d-pad stays a d-pad), and the "hand with a can on orange" the owner showed (not found yet).

## 26/11/2026: the far light the owner circled no longer blinks with DLSS

- The owner circled a light beside the Poem Tree that blinked with DLSS. Measured on the final picture (20 s, standing still, DLSS Balanced): a 20x20 spot around it jumped by more than a level and came back 93 times, exactly once per round of the jitter's 24 places; without DLSS, 0 times. Found with the F8 ring's 240 small pictures and the per-pass probe: a light smaller than a pixel, drawn in one place of the round only, is picked up by the game's depth of field. Its first draw (pass 64 here, pixel program `0x10ece11400`) makes a half-size copy of the lit scene, each pixel the depth-weighed mean of four; the two blurs after it (pixel program `0x10ece0fa00`, weighed by alpha) spread that one bright pixel into a patch, and pass 67 adds it to the scene, in that one frame.
- The cure (`src/gpu/renderer.cpp`, setting `dlss_steady_focus`, on by default; off with `--dlss_steady_focus=0`): that first draw of the depth of field reads the running mean of the lit scene, the same steady picture the bloom reads since 26/11 (`dlss_steady_bloom`), made a second time at that point of the frame, after the scene got its see-through draws. The steady pass keeps two chains now (`SteadyChain`), with eight descriptor sets.
- Measured, same place and method: 93 jumps before, 2 after; the spot is a little brighter (141.6 to 145.9: the light is now there in every frame, faintly, instead of fully in one). The whole picture, the sky, the far street, the ground and the tree within one level of before. Camera turning (`speed.ps1 -Scene turn`): frame 8.62 and 8.67 ms, card 6.66 and 6.71 ms, no frame over 25 ms. With Vulkan's checker and the camera turning: 0 messages.

## 26/11/2026: fixes from the ninth outside review (commits `262eb32` to `f286aa9`)

The review (cloud, 0.98 dollars) found nothing that harms the game's memory, saves or Vulkan's memory. Fixed here (`src/host/gamepad.cpp`, `src/gpu/textures.cpp`):

- **View on an Xbox-style controller:** after d-pad up + View (two fingers), letting go of d-pad up first no longer makes a stray tap of the pad. The right stick now moves the finger as a speed, not a place: letting the stick go leaves the finger where it got to (before, it went back to the middle and the game could see no swipe, or one the other way). With a Sony controller also connected, View no longer replaces the Sony controller's own fingers, and an Xbox-style controller at rest no longer centres the Sony controller's sticks or releases its triggers.
- **Families:** one controller seen twice (a Sony controller through DS4Windows or Steam Input is also an XInput one) could flip the pictures between Sony and Xbox on each press; the other controller family now takes over only 300 ms after a change.
- **Kept prompt levels:** the format is part of the key (an 8-bit and a 16-bit copy can no longer be mixed). They are about 2.8 MB each (16-bit), at most about 67 MB.

Checked: build, and the hand scanner at save 36 still starts with a swipe. Not checked: any of it with a real Xbox-style controller. Left open: the stick's "used" thresholds have no hysteresis; the soft rim of the painted symbols is steeper than the comment says (kept: the owner wants them solid).

## 26/11/2026: the painted prompt symbols are white on the screen

- The owner saw the scanner's T block grey ("deixa no tom branco, cinza fica dificil de enxergar"). Two causes. The sprayed pictures were light grey (222) with the symbol cut out as a hole: `tools/draw_spray_badges.ps1` now paints them white (255) and solid, with a solid dark symbol, and all 19 pictures are redrawn. And the game draws the scanner's plate dimmed (its pixel program multiplies the picture by a constant and the vertex colour): its own white dots reach about 60%, and a white block came out 138 of 255. The listed prompt pictures now go to the card as 16-bit float colour, and the painted symbols' colour is multiplied by 1.7 (`ToHalfLevels`, `kSymbolGain`, `src/gpu/textures.cpp`; the symbols' coverage comes from `ComposeScannerPlate`). Measured at the hand scanner (save 36): the block went from 138 to 233, the prompt's own text is 225; the plate and its dots are unchanged.
- The right stick of the Xbox pair is as tall as its arrow, with a larger R (owner: too small).
- Tried and set aside tonight, no gain (diff in `local/handoff/work/a3-steady-lights-and-timer-tried.diff`): a steady copy of lone lights for the tone mapping, against the far light the owner saw blinking near the Poem Tree corner (frames that jump in 20 s: 113 before, 104 after, within run-to-run noise); and a setting asking Windows for its 1 ms timer (not measured).

## 26/11/2026: painted prompt pictures are kept per family

- The 8-bit levels of a listed prompt picture are kept per picture, family and (for the keyboard) bindings (`PromptLevelsKept`, `src/gpu/textures.cpp`, from the second session's stage 4): going back to hands seen before is a copy, not a decode and a paint of 5 to 9 ms. At most 24 kept, about 1.4 MB each. Checked: the scanner run paints as before. Not checked in a run: the kept copy itself (it needs a change of hands, and no controller was at hand).

## 26/11/2026: the painted prompt symbols are solid

- The key block and the bare symbol of a painted prompt plate let the scene show through: the sprayed pictures are part see-through and so is the middle of the game's plate (the owner saw it in a test window: "tem que estar por cima de tudo"). A symbol's pixel with alpha 90 or more is now painted solid before it is laid over the plate (`ComposeScannerPlate`, `src/gpu/prompt_pictures.cpp`); only the soft rim stays soft. Checked on save 36 at the hand scanner: the block hides the fence behind it.

## 26/11/2026: the pictures of the controls follow three families; the touch pad on an Xbox-style controller (interface job, stage 4)

Written by the second session, read line by line, applied and tested by the first (`local\handoff\work\secundario\stage4-report.md`).

- **Three families** (`Host::Gamepad::Family`, `IconFamily()`): keyboard and mouse, Sony, Xbox-style. Which one is decided by the device a press started on (a Sony controller's own reading, the raw XInput state, the keys). A Sony controller keeps the game's own pictures. A Switch-mode controller counts as Sony; nothing more is done for it.
- **Xbox-style icons** in the approved sprayed look (`assets\button-icons\xbox`, 17 pictures drawn by `tools\draw_spray_badges.ps1 -Only xbox-icons`): they go into the glyph atlas while such a controller was used last.
- **The touch pad on an Xbox-style controller** (owner's gesture): View held is a finger resting on the pad, and the right stick moves it while View is held (the stick is kept from the game meanwhile), so a swipe is View held and the stick pushed; a tap of View under 250 ms is a press of the pad's right half; d-pad up and View are two fingers; d-pad up alone is still a press of the left half. A held press of the right half is no longer reachable.
- **Prompt pictures**: the hand scanner's plate shows the View block and the right stick with its arrow for the Xbox family. The same plate in the scene (`core_seaport` 1065, the sign beside the turnstile) is painted the same way and its arrow (1070) is drawn as nothing, for keyboard and Xbox.
- From the eighth review: a listed prompt picture always goes to the card as 8-bit colour, also the game's own for Sony, so a change of hands sends new pixels into the same image and never makes it anew; the format is sRGB when the game's is (these four are not: the log says so).
- `icon_family=keyboard|xbox|sony` forces the family in a test run, for the glyph atlas too.

Checked: `bc_decode_test` passes; save 36 at the hand scanner with `--icon_family=xbox`: the HUD plate and the scene's sign show the View block and the stick, the atlas is sent "with the Xbox-style icons", a scripted swipe starts the scan; the same run with nothing forced and no controller paints for the keyboard and mouse as before. **Not checked: any of it with a real Xbox-style controller** (the gesture, the change of family during play).

## 26/11/2026: fixes from the eighth outside review (commits `9d211bc` to `1726eaf`)

The review (cloud, 1.91 dollars) found nothing that harms the game's memory, saves or picture. Fixed here:

- **Input recording** (`src\host\input_tape.cpp`): the bytes between the state's fields went to the file as whatever was on the stack, and made equal states compare different; an entry is now zeroed and filled field by field. A controller with a motion sensor changed the state on every read, so every read was an entry and a write on the game's thread: a change of the hands is still written at once, the sensor alone at most 20 times a second. Header `SSNTAPE2`; `SSNTAPE1` recordings (same layout) are still read. During a replay the real mouse no longer turns the camera (`src\host\gamepad.cpp`).
- **Controllers** (`src\host\dualsense.cpp`): a Sony controller is chosen before one in Switch mode whatever the order Windows lists them in (the Switch-mode reader holds a device that never reports). The Switch-mode gyroscope step is Nintendo's 936 / 13371 degrees a second (it read 13% low). Nothing else goes into Switch mode: dropped by the owner.
- **Notices** (`src\host\notice.cpp`): one asked for just before another program came in front is no longer shown over it for a moment.
- A scripted swipe has its own finger number (`src\host\gamepad.cpp`).

Checked: a 40-second recording has the new header, one entry a second at rest and zero in every filler byte; the same file replayed to its end. Not fixed here, passed to stage 4 of the interface job: the prompt picture's image is recreated on a change of hands (a short stall), and it is always sent as plain RGBA (wrong if the game's is sRGB). Left open: the recording's format check is its entry size only.

## 26/11/2026: a checking run's title does not show an FPS count

- With `--vk_validation=1` the window's title says "checking run (slow on purpose)" where the FPS count sits (`src\host\presenter.cpp`). Vulkan's validation layer makes the game two to three times slower, and the owner, who watches the test windows, took 34 FPS for the port's speed. Checked: a 45-second run with the layer on showed the new text in every title.
- Switch-mode controllers: the owner no longer has one and dropped them (26/11/2026). The reader in `src\host\dualsense.cpp` stays, untested; no more work goes into it.

## Unreleased (branch `dev`)

### 26/11/2026 — Cross-check of the prompt pictures (stage 3 of the interface job)

- The entry below this one came from the second session as a diff; read line by line here, applied clean on `c1506db`, built. `bc_decode_test` passes here. The composition test needs the game's plate data, which was not at hand here: not run here.
- One in-game run (save 36, the scripted walk, `--prompt_pictures=1 --icon_family=keyboard`, validation layer on): the log has both lines ("prompt pictures: 52dc738ea742fd7a ... painted for the keyboard and mouse in 7.1 ms" and the fingerprint's in 0.1 ms) and 0 validation messages, but the walk did not end at the scanner, so **the picture was not seen on the screen**. Not repeated (owner's rule on blind walks): the launcher turns `prompt_pictures` on, and the owner sees it at the scanner himself.
- Known and open: with the setting on, every texture of the two shapes in the list (512x512 and 256x256, BC3) is put in row order by the processor instead of the card, whether it is a prompt or not; that was the slow path before 20/11 and may cost time when many such textures come at once. A cheaper first test (a few bytes of the texture) is the fix. The picture does not follow a finger key other than T (the game's own picture stays then), nor a change of hands in the middle of a session.

### 26/11/2026 — The hand scanner's prompt shows the keyboard and mouse (prompt_pictures, off by default)

- The game's prompt pictures outside the glyph atlas can now be repainted for the hands used last. A picture is known by its content key (the one the F8 draw list prints with moment_keys); only textures of a listed shape are looked at, and those are put in order on the processor, decoded (BC1/BC3, new src\\gpu\\bc_decode.cpp with its unit test), painted and sent as 8-bit colour in the same slot, so the game's own draw, place and fade stay.
- First use, the hand scanner (USE SCANNING STATION): it wants a finger moving across the touch pad, any direction, a press does nothing (runs of 26/11). With the keyboard and mouse the fingerprint is not drawn and the HUD plate gets a sprayed key block with the finger key (T) and a sprayed mouse with an arrow, in the look the owner chose (src\\gpu\\prompt_pictures.cpp, pictures from tools\\draw_spray_badges.ps1). A controller keeps the game's pictures. Only T has a block so far: with the finger key bound elsewhere the game's picture stays.
- Test settings: icon_family=keyboard|sony forces the family; pad_walk_until=N stops the pad_walk walk; pad_script takes swipes (swipeleft/right/up/down, swipe=x0/y0/x1/y1).
- Only the real prompt pictures leave the card's path: besides its shape, a texture must have 16 bytes the listed picture has at a chosen offset (about 3,000 textures in the 1.07 packs share the two shapes; none shares those bytes; the first 16 bytes would not do, a transparent corner shared by dozens).
- A prompt picture follows the hands during play: when the keyboard and mouse give way to a controller or the other way round, or the finger key is rebound in the F1 window, it is sent again for what is in use now (as the glyph atlas is); with the finger key on anything but T the game's own picture comes back.

### 26/11/2026 — Third review: condition-variable destruction

- `scePthreadCondDestroy` invalidates the handle without notifying its waiters, following FreeBSD 9's behavior. The port logs one warning for an initialized condition variable destroyed with active waiters. The last waiter to finish with the old record frees it, and timed waiters can still expire and reacquire their mutex. The standalone test checks the timeout, immediate handle reuse and the warning count.
- The worker measured 0.018 ms per frame waiting for the condition-variable lock during the city walk and 0.019 ms during tunnel combat. Both runs logged zero destroys with active waiters. The port keeps one lock and the measurement code was removed.

### 26/11/2026 — The player's input is recorded and can be played again; the F1 hint only on the OPTIONS page

- Asked for by the owner ("grave eu jogando ... grava meus inputs e repita"): scripted walks in test runs end against walls. `--input_record=FILE` keeps every change of what the game is handed (the controller's state as the game's read gets it, and the mouse's turns of the camera) with its time; `--input_replay=FILE` hands a run that again instead of the hands (`src\host\input_tape.cpp`). Times count from the moment the game's camera first runs, so a longer or shorter loading does not shift what follows. The launcher records every session; the file goes into the session's folder as `input.tape`.
- Test: a scripted walk recorded (62 changes in 61 seconds) and replayed with no script: the replay walks the same route and plays to its end, but is not at the same place at the same second (the game is not deterministic and the two loadings differed by 3 seconds): it ends near, not at, where the recording did. Not yet tried with a recording of the owner's own play.
- The "F1 Keyboard controls" hint showed in the middle of play at the D.U.P. checkpoint (owner, in a test window): the old test by the addresses of the OPTIONS page's pictures also matched other textures there. Only the game's menu id decides now.

### 26/11/2026 — A hint no longer stays over other programs

- Found by the owner: with the game's OPTIONS page open, the "F1 Keyboard controls" hint stayed on top of his browser after he changed to it (the notice window is topmost, and a hint has no time limit). The notice window now looks every 150 ms whether the game's window is in front: it is put away while it is not, and comes back, placed again, when the game is.
- Built, and a notice still shows in a test run. The hiding itself was not seen in a test: a test run's window is never in front. For the owner to confirm.

### 26/11/2026 — The port's notices sit at the top left

- Asked for by the owner: a notice of the port's own (today only "Controller motion sensor: ON / OFF") no longer shows in the middle of the picture near the top, but at the left, a quarter of the way down, under the game's own meter. The "F1 Keyboard controls" hint stays at the bottom left.
- Checked with `--notice_at=N` (test runs: the notice is shown at that second, also when the window is not in front): the log says "notice shown at 88,189 (587x115) of the game's window, which is 1296x759". Not seen by the owner yet.

### 26/11/2026 — The F8 draw list can name each texture by its content key

- First piece of the interface job (the prompts follow the controller and the keys), done by the second session in a copy of its own and cross-checked here: with `--moment_keys=1` each texture in `moment-<frame>-draws.txt` reads `<address>:<w>x<h>/f<format>/l<levels>/k<key>`, the key being the one `button_icons_find` logs (`Textures::ContentKey`). Without the setting the key is 0: computing it reads every byte of every texture of the frame (the marked frame took 690 ms with it), which a player's F8 must not cost.
- What it was for: the prompt pictures outside the glyph atlas are compressed and have several levels, so `button_icons_find` never saw them. At the hand scanner the prompt is the touch pad's plate (`core_seaport` entry 1065, key `67c9f21d339deb12`) and its swipe arrow (entry 1070, key `36571df893abb648`), each drawn twice, and nothing else: no finger, key or pad is drawn, which is why the owner saw a bare arrow.
- Cross-check: five rows of the second session's inventory confirmed against the code, the run's draw list and the game's 1.07 pack; its run repeated here with the same keys; a run without the setting has no key computed.

### 26/11/2026 — Fixes from the seventh review (the F8 record, the limiter, the speeds)

Cloud review of `fdffdd1`, `9144ce9`, `3330157` and `d82366e` (2.24 dollars; report in `cloud-research
elatorios6-11-26_1448-review-fdffdd1-d82366e`): nothing that corrupts a frame, the game's memory or its saves. Fixed:

- **The limiter went silent for good after one infinite sample** (the reviewer reproduced it): a sample that is no number now counts as silence. Two cases added to its test (an infinite and a not-a-number sample; the same sound in pieces of 256 frames), and the check that could not fail now compares the peak with the ceiling.
- **The frame just before an F8 mark was never among its "before" pictures** (`b001` missing): the ring is handed over at the end of the marked frame, when that frame is in it. Checked: 240 pictures from `b001` on.
- **The draw list could print the textures of the draw before**: they are cleared before every draw of the reported frame and taken from the memo when it answers.
- F8's copy of the sound holds the sound lock only for two copies into room made beforehand (the game's sound threads wait on that lock).
- F8's copy of the saves opens each file so that the game may write, replace or delete it meanwhile (a plain copy could have made the game's own save fail), and says how many files it could not read.
- The ring of pictures takes its 124 MiB inside a `try` (no memory: the ring is given up, nothing is thrown across the game's code), and its spare is made at the first mark, not at the start.
- W A S D on the pause panel is the full push for the first fifth of a second of a press, then the map speed: a tap still moves through the other pages.
- What the controller read keeps between calls is atomic (three threads call it); the launcher's session closing also survives a file it may not touch; `moment-<frame>-drawn.txt` says the sharpness the pictures were taken with.
- Open: the launcher's players all pay the ring (about 124 MiB and a copy a frame); the detached encoder threads; `ForegroundMenuId` is not tied to the executable's identity (harmless: on another executable it reads nothing).

### 26/11/2026 — Controllers in "Switch mode" are read, with their motion sensor (not tried on one yet)

- The owner's controller is a GuliKit in Xbox mode over Bluetooth (Windows shows an Xbox One S controller): it has a gyroscope, but the Xbox protocol has no place for motion, so nothing reaches the PC. In its Switch mode (the Nintendo Switch Pro Controller's protocol) the motion is sent.
- `src/host/dualsense.cpp` now also takes a HID device that says it is a Pro Controller (`057E:2009`): it turns the sensor and the full reports on (subcommands `0x40` and `0x03` in output report `0x01`), and reads report `0x30`: the buttons by where they are (the bottom one is cross), the triggers as fully pressed or not, Minus and Capture as the touch pad's click, Plus as Options, the two 12-bit sticks with nominal centre and reach, and the mean of the three sensor samples turned into the PS4's axes. The same motion fusion as the Sony controllers. Protocol facts from its public descriptions; no code of theirs.
- **Not tried on a real controller**: none was in Switch mode here. Unknown until the owner tries: whether his controller announces itself as `057E:2009`, the stick reach without calibration, and the sensor's axes (the log says once what the sensor reads two seconds in: lying flat it should be about +9.8 on y). Its motors are not driven. A run without such a controller is unchanged (checked: starts and plays as before).

### 26/11/2026 — A sharpness setting

- For the soft far view the owner reported (the entry below: it is the game's haze, the same with and without DLSS). `--sharpness=N` (percent, 0 by default; the launcher has a "Sharpness" choice, Medium = 50 by default): in the pass that copies the finished picture to the window, each pixel is pushed away from the mean of its four neighbours and kept between the darkest and the lightest of the five, so edges get steeper without a line beside them. The same pass as the Brightness gamma (`src\gpu\present_blit.cpp`); the F8 pictures show it too.
- Seattle street on the owner's save, window pictures: the far banner's edges 8 percent steeper at 50 and 13 percent at 100, the near road 8 and 10; no halo seen; validation layer 0 messages at 0, 50 and 100. It does not remove the fog.
- Not seen by the owner yet.

### 26/11/2026 — Sound no longer blown out in loud moments; speeds in the controls window; the F1 hint is back

Found by the owner in a 28-minute session, with the F8 record of the entry below (three marks; every file was written, and the white-minimap fix held through three rounds of the texture slots running out).

- **Sound.** The game's main port has eight channels; folded into two they add up to more than full scale in loud moments (the session's log: the loudest sample at 0.999, 0.992 and 0.998 in three 10-second windows near the hand scanner, 0.26 in a normal one). The curve of this morning held that under full scale by bending every sample, which distorts. In its place a limiter (`src\host\limiter.h`): the volume is turned down for as long as the sound is too loud, looking 5 ms ahead, and comes back in about a fifth of a second. Its own test (`src\tests\limiter_test.cpp`): a tone at 2.2 times full scale comes out at 0.89 with 0.01 percent of distortion (the old curve: 24 percent), a quiet tone is unchanged, a sudden loud start is never cut flat. A log line every 10 seconds in which the sound came near full scale says how loud the game's mix and the controller's speaker were and how far the volume was turned down. F8 now keeps 30 seconds of sound, not 5 (the marks of the session had missed the loud moments).
- **Speeds** (asked for by the owner: everything was too fast). The controls window (F1) starts with four bars, changed with left and right (keyboard, d-pad or left stick) or a click on either half, working at once and kept in `<user_dir>\speeds.ini`: the mouse on the camera (75 percent of the port's own speed by default), the mouse while aiming with L2 or spraying (50), the right stick aiming the spray can (40), and W A S D on the pause menu's map (35: a key was the stick pushed all the way, and the map flew). "Restore defaults" restores them too.
- **The F1 hint on the OPTIONS page** had stopped showing: the page was recognised by the addresses of its pictures, which change from session to session. The game's own menu state is read now (the id of the menu in front, `DebugMoment::ForegroundMenuId`; the mark the owner made on that page gave the id `0xAFD29C6E627DF6F4`, the "alternate OPTIONS" of the interface sheet). A scripted press of Options: recognised 0.3 seconds later, and its closing too.
- **The blurry distance** the owner reported: measured on his save (a Seattle street with a checkpoint far down it), the far part is as soft without DLSS and with DLAA as with DLSS Quality, and no pass of a gameplay frame blurs by distance (the four 640x360 passes are the ambient shadowing). It is the game's haze. Not changed; a sharpening option is the next step for it.
- Not heard or tried by the owner yet. Open from his session: the hand scanner's arrows seen through the scanner, a prompt icon at the scanner, the coloured prompt pictures, icons by controller type, and his controller's gyroscope (a GuliKit in Xbox mode, which sends no motion).

### 26/11/2026 — F8 also keeps what came before it, and the whole frame; fixes from the sixth review

- The owner, about the F8 record of the entry below: "do what gives you the advantage against the bugs, not the minimum". A player presses F8 half a second after seeing a fault, the list of improvised things does not explain a draw in the wrong place or order, and sound was not kept at all. F8 now also leaves, in `local\captures` (the launcher moves them into the session's folder):
  - `moment-<frame>-b<n>.png`: the picture n frames before the reported one, 480x270, for the 240 frames before the mark (two seconds at 120 frames a second). With `--moment_report=1` every frame leaves a small copy of its finished picture in a ring in memory (`--moment_ring=0` turns that off); at F8 the ring changes places with a spare one and a helper thread writes the files.
  - `moment-<frame>-sound.wav`: the last five seconds handed to the speakers (`Host::Sound::SaveRecent`).
  - `moment-<frame>-input.txt`: the last 600 changes of what the controller gave the game, each with its time.
  - `moment-<frame>-save`: a copy of the saves as they were at that moment (the game's last checkpoint), to start a test near what the player saw.
  - `moment-<frame>-draws.txt`: every pass and every draw of the reported frame, one line each: what became of it, its indices, programs, depth and polygon registers, depth offset, blend, whether DLSS shifted it, and the textures its pixel program read.
- The launcher packs the 240 small pictures of each mark into one zip and the saves into another when the session closes, and moves the F8 files instead of copying them.
- Cost of the ring, infirmary at DLSS Quality without the frame limit, two runs each way: 114, 114, 114 and 112, 114, 100 frames a second without it; 114, 112, 112 and 108, 110, 110 with it. About two frames a second, inside the spread of the runs.
- Test (infirmary, `--moment_at=37`, with sound): 240 small pictures written in half a second on the helper, the WAV holds five seconds, the save copy has its 9 files, the draw list has 4,930 lines; no hitch line in the log at the mark. The launcher's closing code, run on a copy of those files: one zip of 3.6 MB for the 240 pictures, one for the saves, nothing left in `local\captures`.
- Sixth cloud review (commits `6cf82c0` to `7e058bf`, 2.16 dollars; report in `cloud-research\relatorios\2026-11-26_1322-review-6cf82c0-7e058bf`): no finding that corrupts a frame or crashes. Fixed here:
  - the FPS counter's pass started on the window's image right after the gamma pass had drawn into it, with no barrier in between (only when the game's Brightness is not in the middle): a barrier is now always recorded;
  - a view of a picture that found no texture slot asked again every frame, at the price of a batch sent and waited for: now at once only when a slot is free, else once a second, and never for a stencil view once its 32 slots are taken;
  - the reported frame no longer runs with the per-draw memo off (it could draw differently from the frames around it): the memo keeps the notes of the draw it remembers and tells them again;
  - a white vertex texture is noted also when another texture of the same draw is still being prepared; a dispatch's note names no pass or picture; an F8 that comes while the pictures of the one before are still being kept is said in the log; a thread that cannot be made no longer throws across the game's code; `pad_speaker_volume` stops at 200.
- Open from that review: a view never gives its slot back, so over a very long session views could take most of the slots (the health totals now say how many they hold, to see whether it happens); the rule for which small draws DLSS shifts looks at the index buffer, not at the draw's shape (the vertex programs it lists in the log have to be looked at in more places); the F8 pictures are encoded on detached threads and are lost if the game closes in the second after the mark.
- With `--texture_slots=300` and the validation layer: 0 messages; the list of the reported frame has the same counts with the memo on as it had with it off.

### 26/11/2026 — F8 keeps what the player saw and what the frame could not draw

- Asked for by the owner after a day of faults that took long to find: the F8 mark only held the game's streaming state, so each fault had to be reproduced by hand.
- F8 (with `--moment_report=1`, which the launcher passes) now also writes, in `local\captures` and from there into the session's folder:
  - `moment-<frame>-p0.png` to `p7.png`: the picture of the next frame and of the seven after it, as the game finished them (the first at 1920x1080, the others at half that), to see where on the screen the fault is and whether it changes from frame to frame. They are read back with the frame, without leaving the path that does not wait for the card.
  - `moment-<frame>-drawn.txt`: that frame's counts (draws, dispatches, what was left out and why, texture slots, DLSS) and a list of everything not drawn as the game asked, one line a kind with a count: a texture that gave no pixels to a program and why (still being prepared, a picture whose view found no slot, a format that cannot be read, no slot), a draw or a dispatch left out.
- The log says by itself when such a thing starts (`health` warnings: each texture that reads as the white stand-in, once, with its program and the reason) and writes a line of totals every ten seconds; the launcher copies the count of warnings and the last totals into `session.txt`, and counts one mark per F8.
- Tests (infirmary save, `--moment_at=37` presses F8 by itself): a healthy frame gives "nothing" and the right pictures; with `--texture_slots=300` the list names the textures left without a slot (600 kinds, the cap) and the log warns of each as it happens; validation layer: 0 messages; no hitch line in the log at the F8.
- For test runs: `--texture_views_old=1` gives the view-slot rule from before the fix of the white minimap.

### 26/11/2026 — With DLSS, flat sheets lying on each other no longer fight

- Found by the owner playing: in the infirmary, the X-ray sheets at the left end of the table kept changing which one was on top.
- Cause: DLSS's shift of the scene by part of a pixel (`DlssJitter`) leaves full-screen passes alone, and took every draw of 6 indices or fewer with one instance for one. A flat object of two triangles (a sheet of paper, a poster, a decal) is such a draw: it stayed in place while everything around it moved. Two sheets half a millimetre apart, seen at a low angle, then changed order with every place of the shift (a pixel followed through 222 frames: the sheet on top alternated in the 16-frame round of the shift).
- Now only a draw without an index buffer, or a rectangle list, counts as a full-screen pass (`dlss_jitter_small`, on by default; off gives the old rule). Each vertex program that comes with such a small indexed draw is logged once.
- Test (infirmary save, camera turned left and down by the test options, 24 pictures 40 ms apart, the table's left end): old rule, up to 20.11% of the samples differ by more than 24 levels between two pictures; new rule 0.00%, the same as without DLSS. City at DLSS Quality with the validation layer: 0 messages, the picture and its edges look right.
- The far lights of 26/11, measured again by the second reviewer (job 16, DLSS Balanced, the same save, places and count as for `777427c`): the roof lamp jumps 0 times in about 20 seconds with the new rule (22 at `777427c`, 12 with `--dlss_jitter_small=0`, 653 before that day's cure), the glass front 0 either way; the mean brightness is the same within 0.3 levels. The lamp's own small quad moving with the scene is what removed the rest of its twinkle.
- The depth offset was a lead and is not the cause: the game sets the float format with -23 bits (`0x2DE` = `0x1E9`), which is what Vulkan does for a float depth picture; the sets of depth offset registers the game uses are now logged once each.
- For test runs: `--pad_turn_left=1` (the turn of `pad_turn` goes left), `--gpu_trace_brief=1` (with `gpu_trace_pass`: one line a draw in every frame `gpu_probe_frames` covers, to follow a pixel through the draws over many frames), and `tools\shots.ps1 -Burst N -BurstMs M` (N more pictures in quick succession after the last one).

### 26/11/2026 — Pictures first read late in a long session are no longer white

- Found by the owner playing: 31 minutes into a session the minimap came up white when the game first showed it (the GPS line on the walk to Seattle), and stayed so until the game was restarted; the first smoke shot, three minutes later, had white polygons.
- Cause: a picture the game draws and then reads as a texture gets a slot in the same array as the textures (`Textures::Cache::AddView`), and that only ever took a slot never used before. The textures give slots back and take them again, so once all 8,191 had been handed out for the first time (9 minutes 20 seconds into that session, by its log) every picture read for the first time got slot 0, the white stand-in, for the rest of the run. The renderer also kept that answer for good.
- Now such a view takes a slot a texture gave back, makes the cache let idle textures go when none is free, and, if there is still none, asks again once a frame. A view without a slot is no longer written over the stand-in when its picture is made again.
- Test (`--texture_slots=N` makes the cache give out only N flat slots, so they run out within a short run): the car save walked into the smoke tutorial with 1,250 slots, before the fix: 4 views refused, never asked for again. With the fix and 1,400 slots: the slots ran out at second 150, 4 views took slots given back, 0 refused, the pictures look right; another run with the validation layer: 0 messages.
- For test runs: `--pad_script` takes `touch2` (two fingers pressing the touch pad).
- Not confirmed yet by the owner in a long session; the smoke shot's white polygons and the bright columns seen in the same session are expected to be the same fault, not proven.

### 26/11/2026 — The controller-speaker sounds are no longer far too loud

- Found by the owner playing: draining a core relay or a drone got very loud, above all at the end. Those sounds are the ones the game plays on the controller's speaker; the port mixed them into the main sound at full level on both sides and cut the sum hard at full scale (his sessions' logs show the loudest sample at 1.0 in those moments). They now come in at `pad_speaker_volume` percent (35 by default), and the cut at full scale is a limiter with a soft knee from 0.8 up.
- Not heard by anyone yet: built, and a run with sound plays as before (0 frames dropped).

### 26/11/2026 — A frame-rate counter in the corner

- Asked for by the owner: with `--show_fps=1` the game's frames a second are drawn in the top right corner of the window's picture, white digits on a dark plate, the same number as in the window's title (`src\gpu\fps_counter.cpp`: one small program of the port's own, no texture). It is drawn over the window's image only; the pictures the tools read back stay as the game drew them. The launcher has a switch for it, on by default.
- City at DLSS Quality with the validation layer: the number shows, 0 validation messages.

### 26/11/2026 — The steady bloom takes only the bloom's own draw

- Fifth review, R1: the draw whose source the steady bloom replaces was found by a rule wider than the draw it means. It now has to draw into the bloom's first picture (480x270 at every scene size), and a second draw of the same frame that reads another picture keeps what it reads. The matched pixel program is logged once. Roof lamp at Balanced as before (mean 87.5, 0 validation messages).

### 26/11/2026 — A launcher for the port

- `launcher\` (C# / WPF, .NET 8), adapted from the old build's launcher: a Home page with Play and settings for the monitor, full screen, DLSS, the frame limit, sound and the game's folders, in English and Brazilian Portuguese. Play starts `ssn.exe` with no console window, from a copy of the port in `local\play` that only `launcher\publish.ps1` refreshes.
- Each session leaves a folder in `local\logs\sessions`: the port's log, the marks made with F8 in the game, a summary, and what the player writes when the game closes. The saves are zipped before each session (the last 10 are kept).
- `launcher\shot.ps1` takes pictures of the launcher's own window for checking its screens.

### 26/11/2026 — Far lights no longer blink with DLSS

- Found by the owner: with DLSS, the glow of distant lamps went on and off from frame to frame. A lamp smaller than a pixel of the small scene is drawn only in the frames where the jitter puts it on a pixel centre, and the game makes its bloom from that one frame.
- New pass (`src\gpu\steady_blend.cpp`, setting `dlss_steady_bloom`, 16 frames by default, 0 turns it off): the bloom's first draw reads a running mean of the lit scene where the picture stands still (the root of the mean of the squares, each pixel followed back by the game's motion values) and the frame as it is where it moves.
- Standing still at the Poem Tree corner with DLSS Balanced, frames in 20 s that jump and come back by more than half a level: the roof lamp from 650 to 22, the glass front from 200 to 0. The whole picture's brightness and contrast, the picture with the camera turning and the speed are unchanged. Tunnel with combat and every check: 690 of 690 agree, 0 validation messages.
- Not cured: the lamp's own pixel still shows once per round of the jitter (one frame in 18 at Quality, in 24 at Balanced), and its bright core is fainter than without DLSS. Tried and dropped: DLSS before the bloom and the tone mapping (it removes such lights with their glow). Details in `docs/dlss.md`.

### 26/11/2026 — Windows no longer slows the port down to save power

- Windows 11 throttles a process whose window is not in front and that plays no sound (lower processor speed, coarse timers). Every test run with `--sound=0` on the second monitor was measured that way: the city walk took 10.8 to 11.1 ms a frame, against 9.5 to 9.8 ms with sound. The port now opts out at the start (`SetProcessInformation`, power throttling off; setting `full_speed`, on by default, 0 leaves it to Windows). With it, the same run without sound takes 9.5 to 9.8 ms.
- Asking for a finer timer resolution alone (1 ms, 0.5 ms) changed nothing and is not done.
- Speed numbers in the docs taken before this with `--sound=0` (the tunnel's, mostly) are about a tenth too slow. Where the card is the limit it does not show in the frame: the tunnel at 1080 lines takes 11.64 ms with the opt-out and 11.63 without, though the walker's part drops from 7.70 to 6.93 ms. New baseline without sound: city 11.25 ms at 1080 lines, 8.51 at 720, 9.71 with DLSS Quality; tunnel with combat 11.64 at 1080 lines, 9.01 with DLSS Quality. A player with the window in front and sound on was never slowed.

### 26/11/2026 — DLSS gets the scene before the game's FXAA

- With DLSS the game's anti-aliasing pass ran its FXAA on the small scene and DLSS completed the softened picture: far detail was 27% less sharp than at 1080 lines (the owner's "far things blurry"). The game has its own path with no anti-aliasing (a byte it sets every frame at executable + `0xe86e3d`); one instruction of the function that sets it is changed (+ `0x1901ce`), so with DLSS the pass only tone-maps. Setting `dlss_skip_fxaa`, on by default; 0 puts the FXAA back. Details in `docs/dlss.md`.
- City standing still at Quality, against 1080 lines: the far tree -1% (was -27%), the far sign +1% (was -14%), the near ground -5% (was -18%). Speed unchanged (9.66 against 9.68 ms). Tunnel with combat and every check: 689 of 689 agree, 0 validation messages.
- Not checked: shimmer on thin things in motion.

### 26/11/2026 — Third review: the vertex check's pending and gave-up states, the disk-read touch

- A vertex program still waiting for another try of the translator check when the run ended (or never drawn again) was not reported: the last line could read "0 never compared" for a program that was not compared (third review, bug 1). It now counts as waiting from its first failed try until it is compared or its tries run out, and the last line gives that number too. `AGENTS.md` asks for zero there as well.
- A variant whose tries ran out could start a new round through another program address with the same content and be counted twice (bug 2). It now has an end state of its own and is left alone.
- The mismatch that the test setting `translator_check_stale_once` injects is no longer counted in "times the inputs on the card differed".
- `NoteWritten` (the touch of each page after a read from disk) goes back to reading the byte and compare-exchanging it with itself, a store that succeeds. The compare-exchange against zero of f5a5068 failed on every page whose first byte is not zero, and nothing showed that a failed one counts as a write for the write watch on every processor (risk 5). `write_watch_read_test` prints how many touched pages had a first byte that is not zero: 12 of 12 reads lost without the touch, 0 of 12 with it, 3,024 of 3,072 touched pages not zero.
- Tunnel at 1080 and at 720 lines: 699 and 700 programs compared, all agree, 0 times the inputs differed, 0 never compared, 0 still waiting, 0 validation messages. With the test setting the injected program was compared on its second try and the line ends the same. City: 11.21 ms at 1080 lines and 8.61 and 8.72 ms at 720 (one frame of 32 ms in the first 720 run, none in the second).
- Left for a later step: `scePthreadCondDestroy` waking its waiters (FreeBSD leaves them asleep) and the cost of the one lock for all condition variables (risks 3 and 4).

### 26/11/2026 — Second review follow-up

- Condition-variable destruction succeeds with waiters. It invalidates the handle and wakes the waiters, and the last waiter releases the old record.
- Warn once per run of consecutive frames that go three seconds without a free window image.
- Add an opt-in stale-input test for the vertex check retry. Shared variants now respect the same retry delay when another program address first uses them. Align the file read test counts and correct the file's path below.

### 26/11/2026 — The vertex check tries again when its inputs differed

- A vertex program whose inputs on the card differed from the game's pages was skipped by the check for good, and the last line still read "N of N agree" (second review, R1). It is now tried again on a later draw, three times at most and half a second of frames apart, and the last line gives how many times the inputs differed and how many programs were never compared. `AGENTS.md` asks for zero in both.
- Tunnel at 720 and at 1080 lines: 699 of 699 agree, 0 times the inputs differed, 0 never compared, 0 validation messages. City at 720 lines 8.74 ms, no slow frames.

### 26/11/2026 — Brightness and Frame Rate options

- VideoOut gamma adjusts the final SDR window image and its captures. At gamma 1 the renderer uses the existing transfer blit. Added debug overrides for gamma and flip rate.
- Flip rates 1 and 2 use every second or third blank of a 59.94 Hz clock. Rate 0 retains the configured blank rate. Window image acquisition keeps its own timeout.

### 26/11/2026 — From the second review: DLSS failures counted once a frame; the read fix kept simple

- DLSS is asked for twice in a frame, and the second failure started the count of failures again, so a DLSS that failed in every frame was never turned off (a fault of the 25/11 fix). A second failure in the same frame now counts as the first, and DLSS is not evaluated again in a frame where it already failed. `gpu_timing_test` has the case.
- The touch after a file read (`NoteWritten`, `src\kernel\fs.cpp`) now stores with a compare-exchange against zero, which needs no load first.
- Tried and dropped, so nobody repeats it: (1) asking Windows for each page's state before touching it (`VirtualQuery`), to be safe against a buffer the game protects while reading into it: city at 720 lines went from 8.7 ms with no slow frame to 10.6 ms with 120 frames over 25 ms a minute; (2) keeping the noted pages in a list of the port's own instead of touching memory: it worked and passed its test, but pages nobody asks about would stay in the list for good. The small risk of the touch is written at the function.
- Checked: tunnel at 720 lines 700 of 700 vertex programs agree, 0 with different inputs, 0 validation messages; city 11.3 ms at 1080 lines and 8.7 ms at 720, no slow frames. The read test loses 12 of 12 reads without the touch and none with it.

### 26/11/2026 — Bytes read from disk could be missing on the card for good

- What was seen: in the tunnel at 720 lines, for a few seconds after a loading burst, six vertex programs had inputs on the card that differed from the game's memory: a block of about 160 KiB was all zeros on the card. Real draws read that block.
- The cause: the block is filled once by a 1 MiB read of a game file. Windows notes the pages as written (the write watch the port uses to find what the game changed) when the read takes hold of them, before the bytes are there. A look at the written pages made in that window takes the note and copies the old bytes, and nothing notes the pages again when the read completes. It only happens when the bytes come from the disk and not from Windows' cache, so it showed on first runs and with unlucky timing, and never repeated on demand.
- The cure: after each completed piece of a file read, every page of it is written to once more (`NoteWritten` in `src\kernel\fs.cpp`), with a compare-exchange that stores the byte it has just read.
- Proof: `src\tests\write_watch_read_test.cpp` reads from disk the way the port does while another thread looks at the written pages: without the cure 12 of 12 reads lost their bytes (3,072 pages), with it none of 12. Tunnel check at 720 and at 1080 lines: 699 of 699 vertex programs agree, 0 with different inputs, 0 validation messages.
- This may be what was behind textures or pieces of ground that stayed wrong after loading and could not be shown again. Not proven for those cases.

### 25/11/2026 — Review fixes for rendering and waits

- Require at least 30 consecutive failed evaluations over at least 0.967 seconds before disabling DLSS for the session.
- Use an eight-second deadline for hiding incomplete frames and log the longest run of frames skipped while no window image was free.
- Return busy when destroying a condition variable with a waiter. Fall back to an address wait if the Windows event wait fails, and make wait signals explicitly noncopyable and nonmovable.
- Check the vertex interpreter's input words, including indexed draw inputs, against the card's memory. Report different inputs separately from position differences.

### 25/11/2026 — The flip no longer waits for the monitor

- With the card drawing fewer pixels, every setting stopped at exactly 10.0 ms a frame on the 100 Hz monitor: the flip waited for a free window image (`Presenter::AcquireTarget`), 0.6 to 1.2 ms a frame.
- Now it does not wait (`--gpu_present_wait_us`, 0 by default; a first version waited half a millisecond, and both measured the same). A frame the monitor has no room for is not shown, and the game goes on. `--gpu_present_wait=1` brings the old wait back. The window gets one more spare image, and the log gives the present mode and, every ten seconds and at the end, how many frames were not shown.
- Measured, city standing still (save 10): at 720 lines 10.00 ms with the wait against 8.70 ms without (115 frames a second, card 6.3 ms); at 1080 lines no change (11.3 ms). In the scene itself, at 88 frames a second, no frame is skipped: the skipped ones are in the intro movie and the loading, which run faster than the monitor.
- Tunnel with combat, checks on: translator check 700 of 700, compute differences only in rounding, 0 validation messages.
- Seen in passing and not explained: with the test option `--render_height=720` and the old wait, one tunnel run gave 8 vertex programs that differ in the translator check; the same run at 1080 lines is clean.

### 25/11/2026 — Process timing, timed waits and cache ages

- Stamp completed flips with the process clock reported by `sceKernelGetProcessTime`. The flip event uses the same timestamp sample as the status.
- Use a high-resolution deadline for timed semaphore, event flag, event queue and condition variable waits. A per-thread event wakes the waiter when its object is signalled. Older Windows versions can use the existing millisecond-scale fallback.
- Give DLSS about 0.967 seconds of consecutive evaluation failures before falling back for the session, matching the span from the first failure to the thirtieth at 30 FPS. A successful evaluation or a frame without an evaluation starts a new interval.
- Use ten seconds for texture slot retry and idle age and about 2.13 seconds between sweeps for stale pending textures. Frame IDs still identify per-frame texture checks.

- Checked on the main checkout (25/11): city walk 150 s, 6,573 frames against 5,944 before, 36 draws left out in 25 frames against 97 in 65; tunnel 90 s, 3,617 frames against 3,138; translator check all agree, 0 validation messages. A timed wait of 250 microseconds now takes about 0.5 ms (it took 15.5 ms). Note: the texture cache's limits are now 10 seconds of real time, about twice the old 300 frames at 60 FPS, so more card memory is held for longer (the 2 GiB budget still rules).

### 24/11/2026 — The rest of the code audit
- Save copies: a copy that fails halfway is removed instead of counting as the newest; a delete always copies the save first (before, a delete within 5 minutes of the last copy lost what the game wrote since); two copies in the same clock step get `_2`, `_3`... instead of landing in one folder.
- New tests: `src\tests\savedata_test.cpp` covers the save copies too (8 of 8; the copy cases failed on the old code; 40 runs in a row pass) and `src\tests\vfs_test.cpp` the path checks that keep the game inside `user_dir` and `/app0` read-only (12 of 12).
- Removed the 12 switches whose only effect was to bring a fixed picture defect back, and the `gpu_reader_thread` mode (off, slower in every measurement). The code takes the values that were already the default, so the kept translations and pipelines stay valid.
- `config.cpp` reads hexadecimal settings one way (`ParseHex`) and refuses numbers over 64 bits.
- `tools\check.ps1` checks the graphics files on their own (it passes the Vulkan, SPIR-V and `dlss-bridge` folders).
- The renderer's shutdown report gives the card memory of the pictures drawn into (never freed): 286 MiB in 418 pictures on the run below.
- `.gitignore` ignores `ucode.elf` and `imgui.ini`, left in the folder by other programs.
- What changed and why, for the next person: `docs/audit-2026-11-24.md`.
- City save 10, 180 s with `--vk_validation=1 --translator_check=1`: 0 validation messages, 905 of 905 vertex programs agree with the interpreter, pictures as before, no new warning.

### 24/11/2026 — Two fixes from the code audit
- A save whose `sce_sys\param.sfo` is damaged no longer closes the game. The reader added offsets in 32 bits, so an offset near 4 GB wrapped back into the file and the read threw a C++ exception through the game's code; a value with an absurd size could also make writing the file back reserve 4 GB. Offsets are now added in 64 bits and a value larger than the file is ignored. New test `src\tests\savedata_test.cpp`: the old code closes on it, the new one passes 3 of 3.
- A picture that grows (more layers) no longer leaves compute programs writing into its old image: the views they write through are made again for the new image, like the other views.
- City save 10, 180 s with `--vk_validation=1`: 0 validation messages, pictures as before. The case of the second fix was not forced on screen.
- The other findings of the audit are listed in the README under "Also open".

### 22/11/2026 — Streaming diagnostics

- Added opt-in file, streaming slot and texture event timelines with a common host clock.
- Added F8 moment reports with game screen state, streaming state and renderer pending counts.
- Measured on the automatic city walk (save 10, 200 s, all three timelines on): 0 validation messages, translator check 2051 of 2051. For a hi-res pack the middle time from the game choosing it to its first draw request is 2.3 s, and the port then has the texture on the card about 12 ms later: the wait for sharp textures is the game streaming, not the port. The frame time with the options off was not compared yet.

### 22/11/2026 — Reuse graphics pipelines by content
- Startup finds vertex fetch routines through KCAP material passes and checks the word count and code hash. An offline check with an empty code store found code for all 4,856 shipped recipes. The earlier lookup found code for 75.
- Draws with identical shader code, translation inputs and fixed state share the prepared pipeline. The recipe keeps a guest PC when the program can use it as data. New entries in the player's list use the same recipe identity.
- The offline graphics translations passed SPIR-V validation. Automatic city walk, save 10, 200 s: on a fresh install 15,894 draws left out in 1,095 frames and the game held 5 times became 126 in 97 with none held; on a second start 225 in 88 frames became 5 in 3. Translator check 2051 of 2051, 0 validation messages.

### 21/11/2026 — The F1 hint follows the OPTIONS page; review fixes; everything in English
- In the pause menu's OPTIONS page, with the keyboard and mouse, a hint at the bottom left reads "F1   Keyboard controls". The port tells the page is on the screen by two of the pictures only that page draws with (found by comparing a frame of the pause map with one of the OPTIONS page: `button_icons_find_all` with F9 writes `local\captures\frame-sig-*.txt`). A first try by the page's drawing programs failed: those programs are shared with the rest of the game.
- A real "Keyboard Controls" row inside the game's own OPTIONS > CONTROLS is noted for later.
- Fixed after a code review: a pipeline list with a record cut short is cut back before more are appended; the notice box no longer holds the controller read up to 2 s, lets clicks through and shows only over the game; F9 no longer starts the slow texture dump (now F10).
- Correction: 4781 of the 4856 shipped pipeline recipes need a fetch routine that is not in the game's packs, so on a fresh install most of them are only made from the second start.
- Everything outside the owner's chat is now in English: the port's on-screen text (Controls window, notices, window title, save dialog) and the docs (README, AGENTS, docs/, this CHANGELOG). Three docs were renamed: `docs/PROJECT.md`, `docs/game-and-port-together.md`, `docs/tracing-by-protection.md`.

### 21/11/2026 — On-screen notice for the sensor mode on the Xbox controller
- When the motion sensor mode is turned on or off on an Xbox controller (L3 + R3 together), a notice appears over the game, in fullscreen too, saying whether it is on and which buttons do what (A sideways, X shake, right stick aims). It goes away by itself after a few seconds and does not take focus away from the game.

### 21/11/2026 — Changing the keys inside the game (F1)
- F1 opens the "Controles" (Controls) window over the game, in fullscreen too. The game keeps running behind it, as with the save windows. While it is open the mouse is free; when it closes, the mouse is captured again (if it was captured before). F1 or Esc close the window.
- One row per PS4 button that the keyboard and mouse control: X (jump), circle (dodge/drop), square (melee), triangle (interact), L1, R1, L2 (aim), R2 (shoot), L3, R3, Options, the touchpad (middle, left half, right half) and the four directions of the d-pad, of the left stick (walk) and of the right stick (look). Each row shows the key as it is written on the keyboard ("Espaço", "Shift esq.", "Botão esq. do mouse": Space, Left Shift, Left mouse button) and the extra keys for the same button ("também Num 2": also Num 2).
- To change one: pick the row and press Enter, or click it, then press the new key or mouse button. Esc cancels. With the controller: up and down, X picks, circle cancels or closes.
- A key that already belonged to another button swaps places with that button's key, and the window says so ("Shift esq. era de Bolinha, que ficou com Espaço": Left Shift was Circle's, which now has Space). "Restaurar padrão" (Restore defaults) goes back to the old build's layout.
- The window refuses, with a short notice, the keys the port uses: `-` and `=` (mouse speed), Z, X and T (sensor and finger on the touchpad), F9 (picture search), F1 (the window itself), Alt and Windows. The d-pad and the sticks only take keys, not mouse buttons.
- Each change works right away: the button icons in the game change with it. The keys are kept in `<user_dir>\controls.ini` (by default `local\user\controls.ini`) and are read when the port starts. The player does not need to touch this file: it is just the port's memory. If it is missing or broken, the default keys apply.
- The middle button and the two side buttons of the mouse now also reach the port (with the mouse captured), so they can be picked.
- Only the build was checked (clang, with MinGW's Windows headers). Not yet checked with the game running.

### 21/11/2026 — Effects ready before playing
- Now everything the graphics card needs is prepared before the game's first frame, using all the processor's cores: the compute programs, the vertex and pixel programs, and the pipelines they make up. A small window over the game shows the progress (the window title disappears in fullscreen), and so does the log. Whoever downloads the port should no longer see missing ground and objects on the first visit to a place, nor stutters while an effect is built.
- Each pipeline is kept as a "recipe": which programs (by the hash of their code), the state the translation depends on and the pipeline's fixed state, without the translation. So a change in the translator no longer throws the list away: the next start translates everything again before beginning, and only that start takes long.
- Two lists: the player's, in `<user_dir>\gpu\pipelines.bin`, which gets each new pipeline right away (with a line in the log, so we know what was missing), and the one shipped with the port, `assets\pipelines.bin`, made from our test runs with `--pipeline_list_out` (the step-by-step is in the README). The shipped list has not been made yet.
- The translations from the last preparation are kept in a single file per translator version, and the driver's pipeline cache is kept in `<user_dir>\gpu\driver_cache.bin` (rebuilt when it is from another card or driver): from the second start on, the preparation takes a few seconds.
- If a pipeline that no list had still shows up, it is still built without stopping the game (its draws are left out for a few frames, as before) and it goes into the player's list.
- `--gpu_prepare_at_start=0` goes back to the old way, for quick tests.
- Not yet run with the game: the time of the first start still has to be measured and the Vulkan validation checked. The vertex-reading routines the game builds while it runs do not go into the repository; on a new computer, the recipes that depend on them are only ready from the second start on.

### 21/11/2026 — Our own key icons, sharp (4x), following each button's key
- The pictures borrowed from `local\button-icons` are no longer used, nor the `replacements.txt` list and the `--button_icons_dir` option. In their place come the icons drawn from scratch in the project, in `assets\button-icons` (or in `assets\button-icons` next to the program). Each icon is read once, when it first appears.
- The icon for each PS4 button is the one for the key or mouse button bound to it today: Space on X, left Shift on circle, C on square, F on triangle, Q and E on L1 and R1, right and left mouse buttons on L2 and R2, U and O on L3 and R3, Enter on Options, the arrows on the d-pad, WASD on the left stick and the mouse on the right one. The keys now live in a table the rest of the port reads; it is still fixed, but the window to change keys inside the game will use this table, and the icons will change with it.
- The button texture goes to the graphics card at 4 times the size (2048x2048 instead of 512x512): the game's own drawings are enlarged with smoothing and the icons come from the @4x versions, so everything is sharp at 1080p or higher. An icon wider than its space (Space and Shift, 58x50, in place of X and circle, 50x50) is shrunk without distortion and centered.
- The game still sees the texture as 512x512: when a graphics card program asks for the size, reads a pixel by position or shifts the read by pixels, the port does the math at the game's size. Since this changes the translator, the saved translations are redone once.
- The button texture's key is now fixed in the code. `--button_icons_find=1` still shows the candidates. Not yet checked with the game running.

### 21/11/2026 — Keyboard and mouse icons in place of the PS4 buttons
- As in the owner's old build: while the keyboard and mouse are the last controls used, the PS4 buttons the game draws (prompts, menus, tutorials) appear as pictures of keys and of the mouse. A controller button, or a stick or trigger pushed past halfway, brings back the game's drawings, and the switch works both ways at any time.
- Any key the port uses counts as keyboard, or a click with the mouse captured in the window. Just moving the mouse switches nothing, so a resting mouse does not fight with the controller. The simulated buttons of the tests (`pad_*`) do not count. The port starts by showing the game's drawings.
- All the PS4 buttons are in a single texture of the game (the interface symbols one, 512x512, the same in all languages). Only the rectangles in the list are replaced; the rest stays the game's. At each controller switch, this texture goes to the graphics card again, with the pictures or with the game's own bytes. The log gets a line when the list is read and one at each switch.
- The pictures are PNGs in a folder, by default `local\button-icons` (`--button_icons_dir=` changes it; `--button_icons=0` turns it off), with the list `replacements.txt`. One picture per line: `<chave> <largura> <altura> <x> <y> <arquivo.png> [noflip]`, and `#` starts a comment. The key has 16 hexadecimal digits; width and height are the texture's; x and y are the top-left corner of the picture in the upright texture. The game keeps this texture upside down, and the port flips the picture by itself; `noflip` leaves the rows as they are. The file name cannot have spaces.
- To find the key, run with `--button_icons_find=1`: each candidate texture (512x512, one level, one layer, 32 bits) goes to the log once, with the key, the address and the size, and is saved in `local\captures\button-icons\<chave>.png` with the rows in the order the game keeps them (the button texture appears upside down; transparency is not saved). The key is now the 64-bit FNV-1a of the texture's bytes, not the old build's XXH3: the old list has to be rewritten with the port's keys.
- The PNGs are read by Windows (Windows Imaging Component), in `src\base\png_read.cpp`. Not yet checked with the game running.

### 21/11/2026 — Alt in fullscreen no longer takes the player out of the game
- In fullscreen, pressing Alt released the mouse and took the owner out of the game. Now, in fullscreen, Alt does nothing; Alt+Tab and the Windows key still leave. In the normal window, Alt still releases the mouse.

### 21/11/2026 — Motion blur as in the old build
- The owner saw the lights turn into long trails when turning the camera, much more than in the old build. The cause: the port set the screen rate at 60 per second, and the old build runs this game at 240. The game uses this rate in the blur math.
- Compared in the market at night, with the camera turning: at 60, the lanterns and shop windows turn into long smears; at 240, they stay sharp, with a light blur.
- The default of `vblank_hz` went from 60 to 240. This also removes the 60 frames per second cap for whoever opens the game without the option.
- The automatic exposure was checked along the way and is right: the game measures the dark scene of the market and raises the exposure as it should.

### 21/11/2026 — Mouse: the wheel zooms the map
- At the owner's request, the mouse wheel zooms the map in the pause menu, as in PC games: forward zooms in, backward zooms out (each wheel click pushes the right stick up or down for 120 ms). It works with the window in front, with the mouse captured or not. During play the wheel does nothing.
- In menus, moving the mouse up and down no longer moves the right stick (that was what zoomed by accident); sideways is as before. Not yet checked with the mouse in hand.

### 21/11/2026 — Fixes from the owner's first test
- White map in the pause menu with DLSS: the menu was treated as a frame without a 3D scene and the map's drawing went to the wrong image. Now only a film actually playing (a frame from the video decoder in the last 250 ms) counts as a frame without a 3D scene. Checked by the owner.
- Xbox controller: the stick cuts the controller's own dead zone and starts right after the game's dead zone (the two added together made the camera slow); the vibration got a curve that strengthens light vibrations.
- `--fullscreen=1`: the borderless window, covering the whole screen (the image is stretched to it).
- Every 10 s the log records how many draws DLSS shifted (in the city, from 400 to 4,000 per frame).
- Tested and undone: turning off the game's FXAA with DLSS (the "no anti-aliasing" path of the tone mapping pass) made the whole image yellow.
- The frame drops when running through the city were the first visit to a new district (the Lantern District): the port prepares its draws once (2.4 s in one frame) and keeps them for the next times.

### 21/11/2026 — Xbox controller: d-pad up drains
- As in the old build, at the owner's request: on the Xbox controller, d-pad up also puts a finger on the left side of the touchpad and presses it (draining smoke, neon, data at any time), while still being d-pad up; Back does the same on the right side (before, the middle). The two together are two fingers, one on each side (the car scene with Reggie asks for both); on the keyboard, R and G together too.

### 21/11/2026 — Controller: fixed keys for the spray can
- At the owner's request, the keyboard no longer has the F6 sensor mode. Z held = controller sideways, X held = shake (both together: shake sideways), and the mouse aims the can while Z or X is held; letting go of both, it turns the camera again. Space and C are still X and square all the time.
- M is also the Options button, like Enter and Esc. The Xbox controller's sensor mode (L3+R3) and T's finger on the touchpad did not change.

### 21/11/2026 — Controller: separate buttons for sideways and shake; finger on the touchpad
- At the owner's request, sideways and shake have their own buttons (in the tutorial both have to be done together). Xbox controller, in sensor mode (L3+R3): A held = sideways, X held = shake, right stick aims, and the left stick becomes a finger on the touchpad where it is pushed. Keyboard, in sensor mode (F6): Space = sideways, C = shake, the mouse aims. Z is gone.
- Keyboard: T held puts a finger on the touchpad (without pressing), in the middle, and the mouse moves it while T is held (draining smoke, neon, data). R, G and Tab still press the touchpad on the left, on the right and in the middle; on the Xbox controller, Back presses in the middle.

### 21/11/2026 — Controller: the light, and two sensor fixes
- The color the game asks for the controller's light goes to the DualSense and the DualShock 4 (wired or Bluetooth). On the DualSense over Bluetooth, the controller's own light animation is ended first, as Linux does.
- Fix: the PS4 hands the acceleration to the game in g, not in m/s² (shadPS4 does the same; the game's shake test is 2.5 g). In m/s², the controller turned sideways would count as shaking all the time.
- Fix: the gyroscope's nominal scale is 16 units per degree per second (it was 16.4).
- Cloud research on the DualSense and DualShock 4 formats (US\$ 2.82): addresses of the sensors, fingers, vibration and light checked against Linux and SDL.

### 21/11/2026 — Controller: vibration on the Xbox controller
- The game's vibration request goes to the controller in use: the Sony one (as before) and now also the Xbox controller, through XInput (left motor the strong one, right the light one). Not yet checked with the controller in hand.

### 21/11/2026 — Sound: the controller's speaker
- The game opens a sound port just for the controller's speaker (mono) and plays some sounds there, as on the PS4. Before, this sound was thrown away. Now it is mixed into the main sound, on both sides, as PC games do (at most two blocks wait, so it does not lag), and this port never takes the main one's place.
- Checked: the main sound is still without loss (0 frames lost in 30 s).

### 21/11/2026 — Controller: the real touchpad
- On the DualSense and the DualShock 4, the game gets the fingers that are on the touchpad, up to two, where they are and with each touch's number: swiping, holding and two fingers arrive as on the PS4 (before, just one fixed finger in the middle, on the left or on the right). The DualSense touchpad, which is taller, is mapped to the DualShock 4 grid the game expects (1920x943). Keyboard and Xbox controller still have the fixed finger.
- Not yet checked by the owner with the controller in hand.

### 21/11/2026 — Controller: the motion sensor and the DualShock 4
- The game reads from the controller where it points (a quaternion), the acceleration and the turning speed: that is how it aims the spray can and asks for the controller "sideways" (the graffiti tutorial). Before, the port always handed over a still controller, and a new game got stuck there.
- DualSense and DualShock 4, wired or Bluetooth: the port reads the gyroscope and accelerometer from the controller's report and works out where it points (the gyroscope turns the estimate; gravity, measured by the accelerometer, slowly pulls it back to level; the gyroscope's drift is learned while the controller is still).
- The DualShock 4 is now recognized (before, only the DualSense): buttons, sticks, triggers, sensor and vibration, over USB and Bluetooth.
- Without a sensor, a pose made with keys (facts from the study of the game done in the old build): Z held on the keyboard puts the controller sideways (after a quarter of a second, a quarter turn in 0.4 s), a quick tap shakes, and the mouse aims while Z is held; on the Xbox controller, L3+R3 together turn on the sensor mode, in which A does the same and the right stick aims.
- When still, the controller is now handed over lying flat (gravity on the y axis), like a real controller on a table; before, the acceleration was zero.
- Not yet checked in the graffiti tutorial: it needs the owner with the controller in hand.

### 21/11/2026 — DLSS: films, subtitles and draws over the scene at 1920x1080
- With the smaller scene, the game drew the cut-scene films (1920x1080) and their subtitles inside the scene image (1280x720), and they came out soft. Now, with DLSS, what the game draws on the scene image after the anti-aliasing goes straight to the DLSS image at 1920x1080, and in frames without a 3D scene (film, menu) all these draws go there. Checked in the 1:1 crop of the subtitle in save 04: the same as the game's at the normal size.
- Checked in the tunnel with combat: right image, validation without messages.

### 21/11/2026 — DLSS in cut-scenes
- Tested in cut-scenes. In the ones drawn by the game (save 17, Fetch's drawings) DLSS runs the whole scene. In the ones that are pre-recorded video (save 04, the car with Reggie) the game only draws the video and there is no motion pass: there DLSS does not run, and it comes back by itself when the game comes back.
- With DLSS, the loader also makes the game's motion pass run every frame (executable + `0x193d58`: `jne` becomes `jmp`). Without SMAA T2x, the game only ran this pass with motion blur on (fact from kam0n4ik's port).
- DLSS no longer turns off for good on a failure: the frame keeps the game's last pass and it tries again on the next one (it only gives up after 30 failures in a row). The bridge no longer has a limit on re-creations: the oldest of the replaced ones is released. The log counts when DLSS comes back after frames without it.
- Found: the game draws the pre-recorded videos (1920x1080) inside the scene image; with the smaller scene they go through 1280x720 and are softer than at the normal size (1920x1080, checked with the trace). To be fixed.

### 21/11/2026 — DLSS: fixes from the cloud review
- Review of the DLSS commits (US\$ 2.51). Fixed: `dlss=dlaa` turned off the game's jitter without running DLSS (now it warns and leaves everything as without DLSS); without `ssn_dlss.dll` or `nvngx_dlss.dll` the scene got smaller (now the port checks the files at the start and, without them, nothing changes); a barrier was missing if the scene or the vectors came from a compute program; DLSS could run twice in the same frame; the texture swap in the last pass now uses the same-format view of each one; the image barriers include shader writes; indirect draws recognized by the address of the arguments; old texts.
- The real sizes (multiples of 8): Balanced 1112x624, Performance 952x536.
- Noted: the vectors pass tests the shifted depth ("greater or equal") without being shifted, as in kam0n4ik's port; first suspect if there is a defect in motion.
- Checked in the tunnel with combat: validation without messages; without NVIDIA's DLL the game stays at its own size and jitter.

### 21/11/2026 — DLSS: history starts again after a pause
- The DLSS history also starts again when more than a quarter of a second passes without it running (a menu, a load), as in kam0n4ik's port; before, only when a frame went without DLSS. Checked in the tunnel with combat.

### 21/11/2026 — DLSS: sharper textures in the scene draws
- The draws DLSS shifts read the textures log2(draw/output) − 1 levels of detail up (the value from NVIDIA's guide; −1.58 in Quality), so the smaller scene does not come out with blurry textures. Each sampler with this bias is its own sampler (in the tunnel, from 36 to 57; the limit is 128); the saved answer of the previous draw (`gpu_pixel_memo`) takes the bias into account.
- Checked in the tunnel with combat: validation without messages, right picture.

### 21/11/2026 — DLSS: our own camera jitter
- With `--dlss`, the loader changes one instruction in the game's function that jitters the camera for SMAA T2x (`CameraJitter`, executable + `0x472905`: `and al, dl` becomes `xor al, al`; the bytes are checked first). The game's camera no longer jitters and the anti-aliasing pass runs FXAA (fact from kam0n4ik's port).
- The port shifts the viewport of the scene draws by a different fraction of a pixel each frame (Halton 2,3 minus a half; 8·(output/draw)² positions, at least 8: 18 in Quality) and passes the same value to DLSS. Only the draws on the scene's depth, with depth test, before the frame's vectors pass, and that are not fullscreen.
- Checked in the tunnel with combat: the vectors pass still runs; about 4,170 draws shifted per frame; validation without messages; right picture; the card unchanged (7.93 ms).

### 21/11/2026 — DLSS in the game
- With `--dlss=quality` (or `balanced`, `performance`, `ultra_performance`) the 3D scene is drawn smaller (720, 626, 540 or 360 lines, unless `render_scene_height` is set) and DLSS completes it to 1920x1080; the interface stays sharp, at 1080p.
- How: when the motion vectors pass ends, the port keeps a copy of the scene's depth (the game clears it before the last pass). In the last pass, DLSS gets the scene, this depth and the vectors (scale −width, −height; inverted depth) and writes its own 1920x1080 image, which the game's last pass reads in place of the scene. The bridge creates DLSS again when the size, the mode or the options change.
- Checked in the tunnel with combat: Vulkan validation without messages, right image. On the card, 6.49 ms per frame with the game's own upscale at 720 lines against 7.98 ms with DLSS (about 1.5 ms of DLSS in Quality).
- Since the morning of 21/11 the pace is stuck at 100 frames per second on monitor 2 (10.00 ms in every test; in the morning the city at 720 lines gave 8.77 ms): some cap from outside the port. For now the comparisons use the card's time.
- Cloud research on kam0n4ik's port (US\$ 2.36): how it turns off the game's SMAA T2x jitter, its own jitter, the texture bias and when it resets the history (`docs/dlss.md`). All of this is still missing here.

### 21/11/2026 — DLSS, first step: the bridge and the memory test
- The owner's decision: NVIDIA's code comes in through a separate bridge DLL. `dlss-bridge\ssn_dlss.dll` (MIT license) is the only part that talks to NVIDIA's NGX; the port (GPL-3) loads it at runtime with `--dlss=<modo>` and runs as before without it. NVIDIA's kit (headers, import library and license, 4.5 MB) is in `third_party\DLSS`, downloaded by `tools\fetch-deps.ps1 -Dlss`; `nvngx_dlss.dll` (310.9.16, the same as the old build) goes in `local\dlss\` (`dlss_dir`).
- The memory test: with the game's memory already reserved, the device was created with NVIDIA's extensions (which turn on CUDA) and NGX started on it; the game ran normally (2,023 frames in 40 s). The other port's memory trap does not show up here. Sizes for 1920x1080, read from DLSS: DLAA 1920x1080, Quality 1280x720, Balanced 1114x626, Performance 960x540, Ultra performance 640x360.
- Cloud research on NVIDIA's guide (US\$ 3.72): the facts (jitter, vectors, depth, color, texture bias, order of creating and shutting down) in `docs/dlss.md`.
- The image does not change yet.

### 21/11/2026 — The night's final cloud review
- Review of the commits from `ea6907a` to `b81060d` (US\$ 2.47). No race or deadlock in the thread that hands over the batches; the hash tables are right. Fixed:
  - if a submission to the card failed (a rare case), the batches already on the card were released without waiting, and they could still be reading data the port reuses. Now the card's queue is waited on first;
  - the recognition of the last pass did not find the 960-line scene (1712x960 is not exactly 16:9: the size is rounded to a multiple of 8). Now it uses the same size math, and only searches with `--render_scene_height`;
  - the scene-only size also checks the instruction bytes before the values; clearer messages; a wrong comment; a hang diagnostic that looked at fences the helper could be using.
- Checked in the tunnel with combat: the scene at 720 and at 960 lines (8.20 and 10.34 ms per frame), the last pass found at both sizes.

### 21/11/2026 — The port recognizes the game's last pass (the place for DLSS)
- With the smaller scene (`--render_scene_height`), the port finds the game's last pass by itself: one triangle over a 1920x1080 image that reads a single smaller image, with a 16:9 shape, the scene. For now it only notes it in the log, once per size; nothing changes in the image. It is the hook where DLSS will go in. Found the same in the city, on the rooftop, in the market and in the tunnel.
- As a bonus, the scene at 720p in the other places: still city 8.77 ms (about 114 frames per second, against 88), rooftop 10.93 ms (91, against 80), market 12.21 ms (82, against 77).
- The card runs at full speed during play (tunnel: 2,685 MHz, P0 state, 93 to 94% busy): for 144 frames per second its work has to drop by a third.

### 21/11/2026 — The smaller-scene test at other sizes; the lighting program
- `--render_scene_height` at other sizes (frames per second, tunnel with combat / market): 1080 (normal) 86 / 77; 960 lines 97 / 82; 864 lines 107 / 82; 720 lines 122 / 81. In the market, below 960 it gains nothing more: there the reader holds the frame. Noted in `docs/dlss.md` and for the owner.
- The lighting program (CE1675E0) disassembled: of its roughly 418 vector instructions, only about 136 (a third) run with all lanes on; the rest are inside stretches with lanes off, where the loops are. A per-stretch analysis in the translator would gain little on this program; set aside.

### 21/11/2026 — The four test places with all of the night's work: the card already holds the frame
- Measured without the 60 cap, with all of the night's work on (one run each): still city (save 10) 11.41 ms per frame (about 88 per second; it was 13.3 on 20/11); rooftop at sunset (save 32) 12.43 ms (80); tunnel with combat (save 06) 11.65 ms (86); market at night (save 34) 13.06 ms (77).
- In all four, the card (9.2 to 10.2 ms) already works more than the command reader (6.6 to 9.5 ms), and a good part of the game's work in the way is it waiting for the card. From here on, what pays off most is the card: DLSS or drawing with fewer pixels (`--render_scene_height`), and then the card's programs (`docs/dlss.md`, README "Próximo passo" (Next step)).

### 21/11/2026 — The program tables as hash tables (−0.2 ms)
- The tables that find the vertex, pixel and compute programs by address, and the variants of each, were search trees (`std::map`): each draw did 2 to 4 searches of about 10 steps. Now they are hash tables (`std::unordered_map`) with a short hash calculation (one multiplication). The elements do not move in memory, so the pointers the port keeps to programs and variants are still valid.
- Measured in the market (the previous build against the new one, twice each): 13.26 and 13.17 ms against 13.05 and 12.99 ms per frame; the reader from 9.77 to 9.37 ms. The game's work went up a little (3.47 to 3.64 ms): with the faster reader, the game waits more for the card, which is close to holding the frame in the market too. Validation without messages in the tunnel with combat.
- Also checked after the second review: tunnel with combat and `--gpu_sync_gap=2` to the end (11.58 ms, no frame above 25 ms) and the market with no change in speed (13.28 ms).

### 21/11/2026 — Second cloud review of the morning; 10 minutes walking through the city
- **Cloud review** of the commits from `130d14e` to `f88aea4` (US\$ 2.83). Two real defects in the thread that hands over the batches ("batch sender"), checked and fixed:
  - `FinishAll` and `ReleasePrevious` waited on the fence of a batch the helper could be handing over at that very moment, and Vulkan does not let two threads use the same fence at the same time. Now both first wait for the helper to hand over everything (they already wait for the card anyway);
  - if a submission failed in the helper, some waits would be stuck forever (on fences and marks that never arrive) and the game would hang instead of just stopping the image. Now these waits notice the failure and give up, and the window image is no longer requested after a submission that failed.
- Smaller fixes from the same review: the analysis of what the programs read also forgets the pair written by `v_mad_u64_u32` and `v_mad_i64_i32` and the VCC register written by the short forms of add-with-carry and by the comparisons (the analysis is part of the translator: the saved translations are redone on the first run); the remembered answer of the pixel program choice now checks whether any image changed (and not just how many there are); the draw size test also checks the instruction bytes before the values, rounds the height to a multiple of 8 and treats 1080 as off; the submit helper's time shows up separately in the pace line; comments and the README.
- **10 minutes walking through the city** (save 10, `--pad_walk=40`, without the 60 cap) with the three helper threads: to the end; card memory steady at 6.77 GB from minute 1.5 to 10 (not growing); no frame above 50 ms during the walk (the 4 there were happened during the scene load, between 13 and 17 s, translating the programs); at the end, 10.2 ms per frame (about 98 per second) walking through the city. Right pictures.

### 21/11/2026 — Only the scene with fewer pixels, the interface at 1080p (test, the path to DLSS)
- New test option `--render_scene_height=N` (off by default): only the 3D scene draws with N lines (720: 1280x720). The final image and the interface stay at 1920x1080, and the game's own last pass enlarges the scene, as the PS4 Pro does (it draws 3200x1800 for a 3840x2160 output). That pass is where DLSS will go in.
- How: besides the draw size in the function that sets up the sizes, the game's mode switch function copies, in the regular PS4 mode, the same 1920/1080 pair into the draw size and the output size. These two copies become instructions that do nothing, and the Pro mode's draw size, which they would replace, becomes the scene's. The bytes of the six places are checked before any change (update 1.07; another executable stays as it is). Facts from the disassembly of the executable, in `local\`.
- Measured: tunnel with combat, 8.23 ms per frame (about 122 per second, against about 86), the same gain as drawing everything at 720p, but with the subtitles, the map and the interface sharp; market, from 13.35 to 12.42 ms (from about 75 to 81 per second), the card from 10.24 to 6.66 ms. Validation without messages in the tunnel with combat; right pictures, the scene just a little softer.
- It stays off: fewer pixels is a trade of quality for speed, the owner's decision; with DLSS in the last pass the sharpness comes back.
- **Tried, no gain:** bigger batch pieces (`--gpu_piece_draws` 512 and 1024) in the tunnel with combat, where the card holds the frame: 11.65 to 11.87 ms against 11.62 and 11.69 with 256.
- **Measurement that did not work:** translating the lighting program (CE1675E0) without the choice that keeps the old value in the lanes that are off, to measure how much it costs. It became 5 times slower (13 against 2.5 ms): its loops depend on the lanes turning off to end. Measuring this cost needs a per-stretch analysis of the code; noted.

### 21/11/2026 — In the tunnel, the card already holds the frame: at 720p, 122 frames per second
- 5-minute run in the tunnel with combat with the three helper threads on: to the end, 11.64 ms per frame, no frame above 25 ms.
- In it, the reader takes only 6.9 ms, and the game 4.7 ms: most of it is the game waiting for the card (10.0 ms per frame) to finish the compute work.
- The same tunnel at 720p (`--render_height=720`): the frame drops from 11.62 to **8.22 ms (from 86 to 122 frames per second)**. The card goes from 10.15 to 6.73 ms, the game's work from 4.74 to 2.51 ms and the reader from 6.89 to 5.71 ms. In places lighter than the market, the card is already what holds the frame, and drawing fewer pixels (DLSS) gives a lot right now. Noted in `docs/dlss.md`.

### 21/11/2026 — The batches handed to the card by a helper thread (−0.5 ms)
- New option `gpu_submit_thread` (on by default). Handing each batch to the card's driver (`vkQueueSubmit`) cost the reader about 0.5 ms per frame, over about 53 batches. Now a third helper thread, the "batch sender", hands over the batches in the order the reader leaves them, and the reader goes on reading the commands. The bytes of the game's pages are still taken by the reader itself before the game can see that the card has passed that point.
- Every other submission to the card's queue (a batch that is waited on, the textures, the window image) first waits for the helper to hand over everything it had already received. That way the queue keeps the reader's order and only one thread uses it at a time.
- Measured in the market (off and on, twice each): 13.42 and 14.02 ms against 13.17 and 13.25 ms per frame; the reader's part from 10.1 to 10.8 down to 9.7 to 9.9 ms. Validation without messages in the tunnel with combat (the validation layer also flags two threads using the queue at the same time); right picture; tunnel with combat and `--gpu_sync_gap=2` to the end, with no frame above 25 ms.

### 21/11/2026 — Pixel program choice: the same textures as the previous draw (−0.15 ms)
- New option `gpu_pixel_memo_textures` (on by default), a second chance for the saved answer of the previous draw (`gpu_pixel_memo`). When the draw's data changes (often just the address of each object's constants), the port reads the textures and samplers as before. If they are the same as the previous draw's, with the same registers, images and pass, the rest of the choice (finding the images read, the texture slots, the variant) is the same and is skipped. In the market, about 1,200 draws per frame (28% of the ones that did not repeat the previous one).
- Measured in the market (off and on, twice each): 13.75 and 13.60 ms against 13.53 and 13.52 ms per frame; the reader from 10.55 to 10.34 ms. Validation without messages in the tunnel with combat; pictures of the market and the tunnel right.

### 21/11/2026 — Morning measurements: 720p, the reader on its own thread again
- **The game at 720p** (`--render_height=720`), market, twice each: the card drops from 10.16 to 6.72 ms per frame; the game's work in the way, from 3.13 to 2.79 ms; the frame, from 13.81 and 13.65 to 13.21 and 13.34 ms (the reader still holds the frame). Noted in `docs/dlss.md` (step 2).
- **The reader on its own thread, measured again** after the night's improvements: it still loses (14.49 and 14.24 against 13.49 and 13.93 ms). The cause became clear: without the game's work between one frame and the next, the first batch of the next frame waits for the look at the whole memory (1.6 to 1.7 ms against 0.1 to 0.2). It stays off.
- **Tried and undone:** keeping the answers of 16 draws for the pixel program choice, instead of just the previous one's. Only 9 draws per frame found an answer from a few draws back: the ones that do not repeat the previous one really have new data.
- The Stream Deck program was using about 1.4 processor cores all the time. In one run the game had frames of 40 to 118 ms that the port's counters do not explain (the thread lost the processor). Noted for the owner.

### 21/11/2026 — Morning cloud review and the game drawing with fewer pixels (test)
- **Cloud review** of the commits from `058efd4` to `a7541fd` (US\$ 2.74). Nothing found in the helpers' counters nor in the images remembered from the previous draw. Checked and fixed:
  - with `--gpu_reader_thread=1` (off by default), the game could turn a compute queue on or off while the reader still had tickets from it (the ring and the read pointer). Now both functions wait for the reader to finish the tickets left (`Gpu::DrainReader`);
  - the look ahead, skipped since today when the game's files give all the programs, trusted a mark that did not notice a record that could not be written. Now a write failure leaves the mark as "partial". And if a compute program without textures shows up that the files did not give, the port warns in the log once and the look ahead runs again until the end of the session (it covers programs that are outside the shader files);
  - the analysis of what the programs read now also forgets the pair of scalar registers written by the long forms of `v_add_i32` and similar ones and of `v_div_scale` (low risk). Since the analysis is part of the translator, the saved translations are redone on the first run;
  - outdated comments and documents (`renderer.h`, `gnm_gpu.h`, `docs/game-and-port-together.md`, `README.md`), and a comment about a helper that sometimes sleeps with a ticket in the queue (nothing hangs: whoever waits for it wakes it up).
- **Test `--render_height=N`:** the whole game, interface included, draws with N lines instead of 1080 (720: 1280x720), changing at load time the eight 1920 and 1080 values in the game's code that give the sizes (facts from the old build, checked in the disassembly; all eight are checked before any change, and another executable stays as it is). First run in the market at 720p: the card dropped from 10.15 to 6.63 ms per frame, the "gpu deliverer" wait from 4.4 to 2.1 ms (with 2 batches left to run instead of 7) and the frame from about 13.7 to 13.17 ms (the reader still holds the frame). The image comes out right, only smaller. It is step 2 of `docs/dlss.md`: the ceiling of what DLSS can give on the card.

### 21/11/2026 — Measurement: the game waits for the card 0.86 ms per frame
- A processor profile in the market showed 0.86 ms per frame on a single instruction of the game: a loop that waits on a counter in memory, every 50 microseconds. It is the game waiting for the result of the compute work it just sent (`sceGnmDingDong`), before sending the draws. The one that writes the counter is the "gpu deliverer" helper, after the card runs the batch.
- New pace line, "the gpu deliverer's waits": the helper waits for the card about 4.4 ms per frame, in 2 to 3 waits, with about 7 batches still left to run when each one starts. At the start of each frame the card is still finishing the previous frame, and the game's compute work sits in the queue behind it. A faster card at the end of the frame (DLSS, fewer pixels) shortens this wait. Details in `docs/game-and-port-together.md`.
- Also measured and left as it was: narrower questions to Windows about written memory (`--gpu_sync_gap` 4 or 2 instead of 16). The questions go over 25% fewer pages, but the gain stayed within the noise (13.33 and 13.50 ms with 4, 13.61 and 13.71 with 2, against 13.81 and 13.56 with 16).

### 21/11/2026 — The look ahead at the commands only when some program is missing (−0.3 ms)
- At each submission from the game, the port went through the whole command list before reading, looking for new compute programs to prepare earlier (the "look ahead", from 16/11). Since 18/11 the port prepares, from the game's files, all the compute programs this look could find (the ones that read textures it already skipped). In the 709 runs kept in `out\` since then, it did not find any new program, and it cost 0.29 ms per frame in the market.
- Now it only runs when the game's files could not be read. New option `gpu_foresee_always=1` to always run it, as before.
- Measured in the market (skipping and running, twice each): 13.92 and 13.63 ms against 13.99 and 14.37 ms per frame. Tunnel with combat: 11.70 ms, with no frame above 25 ms (no effect stutters the first time).

### 21/11/2026 — Each draw's images, remembered from the previous draw (−0.2 ms); DLSS plan
- New option `gpu_target_memo` (on by default). Each draw looked up again the images it draws into (up to 8 color ones and the depth one) in a table by address. Now, when the registers that give these images are the same as the previous draw's and no image was created, changed address or grew since then, the draw uses the same images without looking. In the market, 98.7% of the draws (about 9,800 of 9,900 per frame) hit.
- Measured in the market, off and on twice: 14.04 and 14.07 ms against 13.87 and 13.84 ms. The reader's "images" part dropped from 0.5 to 0.3 ms per frame. Validation without messages and right picture in the tunnel with combat; tunnel with combat and `--gpu_sync_gap=2` to the end, with no frame above 25 ms.
- **Tried and undone:** the same idea for the vertex programs (`gpu_vertex_memo`). No draw hit (0 of 9,900): each draw's data always changes (the object's position, for example). The check cost about 0.1 ms. Removed.
- **DLSS plan** in `docs/dlss.md`, with the facts from the old build and the cloud research of 21/11 (US\$ 4.05): eFMann's shadPS4 fork for Bloodborne (the most complete), bbport and another port of Second Son itself. The most useful finding: the game has a draw size separate from the screen size, its own motion vectors and a final draw that scales the scene, and that draw is where DLSS goes in. Today DLSS would not give more frames: what holds the frame is the reader, not the card. A decision from the owner on how NVIDIA's code comes in is still missing.

### 21/11/2026 — The reader and the two helper threads stop fighting over the same memory (−0.6 ms)
- The reader's profile showed about 0.45 ms per frame just passing tickets to the two helper threads ("memory asker" and "draw recorder"). The ticket counters of the reader and of the helper were in the same 64-byte piece of memory (the "line" the processor moves whole from one core to another). Each ticket made this line go back and forth between the two cores, and the reader waited for it. This happens about 20 thousand times per frame in the "memory asker" and about 10 thousand in the "draw recorder" (each draw closes its own ticket).
- Now each counter and each ticket sits on a line of its own. The reader keeps its own copy of how far the helper got and only rereads the helper's counter when the queue looks full.
- Measured in the market, the previous build against the new one, twice each: 14.98 and 14.94 ms against 14.50 and 14.24 ms per frame. The reader's part dropped from 12.0 to 11.2 to 11.4 ms. Validation without messages and right picture in the tunnel with combat.
- `tools\speed.ps1` got `-Exes`: it alternates between two built programs (to measure a change that has no option to turn on and off).
- **Tried and undone:**
  - asking Windows about a quiet part of memory only once per game call, and not at each batch: 14.79 against 14.75 ms, and the same ~505 questions per frame. It saved nothing. The missed pages did not go up (40 against 43 per batch). Removed;
  - the look ahead at the compute programs copying only the registers it needs: nothing changed (0.28 ms per frame both ways). Undone.

### 21/11/2026 — Reading on its own thread has a low ceiling (about 1 ms)
- Measured in the market, `gpu_reader_thread` alone against the default, twice each: 14.7 and 14.8 ms (off) against 15.5 and 15.5 ms (on). The wait for the look at the whole memory goes up from 0.2 to 0.4 to 1.6 ms, as expected.
- The main finding: with its own thread, the game's work in the way drops only from 3.0 to 1.8 ms. After waiting for the card to finish the compute work, the game does one more stretch of its work that depends on that result, and this stretch cannot run alongside the reader. The most this step can gain is about 1.2 ms, minus what its own thread costs, and not the 3 ms estimated.
- Decision: the option stays off and step 1 of the 144 plan moves out of the way. The next focus is what still weighs in reading the commands (11.7 ms in the market: the draws 6.2, the search for written pages 1.8, the compute work 0.7 and reading the packets) and the card's work (10.2 ms).

### 21/11/2026 — Reading the commands on its own thread (ready, off)
- New option `gpu_reader_thread` (off by default). The game's calls only leave tickets in a queue, and a thread of its own ("command reader") runs the commands in the same order. The read pointer of the compute ring is written by the reader after the stretch (`Gpu::ReadPointerAfter`).
- Measured in the market, on together with `gpu_look_read_only`, against the default, twice each: 15.2 and 14.8 ms (off) against 16.1 and 15.4 ms (on). The game's own work in the way dropped from 3.0 to 1.8 ms (it now runs at the same time), but the reader became about 2 ms slower:
  - the hot parts went from 0.4 to 2.0 ms per frame: with the whole look only reading the marks, more parts stay hot and are looked at on every call;
  - the draws, from 6.3 to 7.7 ms: the game and the reader fight over the processor at the same time.
- It stays off. Next: measure its own thread without `gpu_look_read_only`; make the hot parts cheaper; put the reader and the game's thread on different cores.

### 21/11/2026 — Cloud review of the night's commits and a new README
- At the owner's request, each batch review in the cloud now also asks for new versions of the documents. I check them lightly (only the defects pointed out and what changed in the documents), keep the old versions in `local\docs-antigos\<data>\` and swap them. This time (US\$ 8.20, the US\$ 8 ceiling) the session spent the budget reading the code and writing the README: the report on the commits and the other documents never came out.
- **New README:** the useful options organized in groups and the "Próximo passo" (Next step) rewritten in the order agreed with the owner (the game and the port at the same time, more helper threads, DLSS, measuring; then the card's programs, waits and drawing at the engine level), with what is open outside the speed order and what has already been done. Previous version in `local\docs-antigos\2026-11-21\`.
- **Two defects the review found, checked and fixed:**
  - in a frame with no batch at all, the look at the whole memory of the next frame started on top of the previous one, not yet used: the pages the previous one found were lost and the main thread waited for it to finish. Now, while there is an unused look, another one does not start;
  - the analysis of the programs did not forget the scalar register written by `v_readlane_b32` (nor by the long forms of `v_readlane_b32` and `v_readfirstlane_b32`), and could follow a read to the wrong place. No defect seen because of this.

### 21/11/2026 — The look at the whole memory only reading the marks (ready, off)
- New option `gpu_look_read_only` (off by default). The look at the whole memory, once per frame, now only reads the written-page marks, without clearing any, and nothing waits for it. The "hot" and "quiet" marks are updated when it arrives. The only ones that take the pages to the card are the looks of each batch (the parts the programs ask for and the hot parts). New function `AddrSpace::PeekWrittenPages` (asks Windows without clearing the marks).
- Checked on: validation without messages (tunnel with combat), right picture of the market, tunnel with combat and `--gpu_sync_gap=2` to the end, with no frame above 25 ms.
- Measured in the market (off and on, twice): 15.8 and 15.5 ms against 16.7 and 15.8 ms. With a single thread it costs about 0.3 to 0.6 ms: the pages the whole look no longer picks up are picked up by the look at the hot parts, on the main thread (0.4 to 0.5 up to 0.6 to 0.7 ms). It is only worth it with reading the commands on its own thread, when it takes the whole look's 2.15 ms wait out of the way. It stays off until then (step 3 of `docs/game-and-port-together.md`).

### 21/11/2026 — Audit: the look at the whole memory finds nothing the batches do not find
- New test option `--gpu_look_audit=1`. The pages the look at the whole memory finds in each frame (2.15 ms per frame in the market) are sorted by what read their parts in the next frame: parts the programs asked for (the batch finds them by itself), texture-only parts, or nothing.
- Result in the market, in the tunnel with combat and in the city, still and turning the camera: from 9 to 24 pages per frame, all in parts the programs asked for in the next frame (in the tunnel, 0 to 1 in a part nothing read). No texture-only page in these places.
- Conclusion in `docs/game-and-port-together.md`: the whole look can leave the frame's path. Before that, each texture used will ask for its parts once per frame, to cover textures the game rewrites in the same place, such as videos.

### 21/11/2026 — Plan for the game and the port at the same time; the look at the whole memory measured
- The pace line now shows how long the look at the whole memory (once per frame, in a helper) takes on its own: 2.15 ms per frame in the market at night. Today it is hidden behind the game's own work (3.2 ms).
- Plan in `docs/game-and-port-together.md`. Just putting the reading of the commands on its own thread would gain about 1 ms (the look would then be waited on); with the look out of the way, up to about 3 ms. The new idea for this is that the textures ask for their parts at each batch, like the buffers, so that the whole look is no longer required before each frame. Before that, an audit will count what only the whole look finds.

### 21/11/2026 — A draw the same as the previous one gets the same pixel program answer
- **What it was:** for each draw, the port reread from the game's memory the pixel program's texture and sampler tables, built the state the translation depends on, and looked for the drawn images it reads and the slot of each texture and sampler. In the market this cost 3.1 ms per frame of the main thread. More than half the draws repeat exactly what the previous draw asked for (the same material on several objects).
- **Now** (`gpu_pixel_memo`, on by default): the port keeps the previous draw's answer and everything it came from (the program, the 16 data words, the 38 registers the choice reads, the images the draw paints into and the vertex program's outputs). If the next draw asks for the same thing, in the same frame, in the same game call and in the same stage, with no new image created in between, it gets the same answer: the same translated program, the same texture and sampler slots and the same images read. Nothing is kept when some texture of the draw was still being prepared.
- **Measured in the market** (off and on twice, in the same session): 16.1 and 16.0 ms per frame against 15.6 and 15.6 ms. 57% of the draws reused it (5,698 of 9,965 per frame), and the pixel program choice dropped from 3.1 to 2.5 ms. In the tunnel with combat, 73% reuse it.
- **Checked with the reuse on:** validation layer without messages in the tunnel with combat and in the market. Flicker test: in a first series, 1 of 3 runs had a small jump (−4 levels in a single frame, at 37.7 s); the next series of 6 runs passed entirely. The owner thought it will not come back and asked to move on. `--gpu_pixel_memo=0` turns it off.

### 21/11/2026 — Goal of 144 frames per second in the plan
- The owner wants the game smooth at at least 144 frames per second. It went into the README's "Próximo passo" (Next step), with the agreed order: the game and the port working at the same time, more helper threads, DLSS and, after measuring what is left, translating the card's programs better and studying changing the way of drawing at the level of the game's engine. Recompiling the game's code is not part of it: it already runs directly on the PC's processor.

### 21/11/2026 — Recording each draw's commands moves to a helper thread
- **What it was:** in the market at night, the thread that reads the game's commands is what holds the frame (about 14.5 ms of the 17.4; the card does its 10 ms at the same time, without waiting). Of this thread, 2.5 to 3 ms per frame went to recording in Vulkan the commands of each draw, almost 9,900 per frame, and a good part of this time was the card's driver.
- **Now** (`gpu_record_thread`, on by default): recording each draw becomes tickets in a ring of 1 KB slots, with the state (depth, stencil, cull, bias, blend constants), viewport and scissor, the constants, the pipeline, the index buffer, the draw and the occlusion query. A helper thread ("draw recorder") records the tickets into the batch, in the same order. Everything else that goes into the batch (stage change, barriers, copies, compute programs, the start and end of the batch) goes through `Direct()`, which first waits for the helper to record all the tickets left. Each slot says which command list it is for. With the helper off, the main thread itself records the tickets as soon as the draw ends (the same tickets, the same recording code).
- **Own pool:** Vulkan only accepts one thread at a time on a command pool, and the main thread keeps recording into other lists while the helper works (texture copies, memory copies). That is why the batches' lists moved to a pool of their own.
- **Measured in the market** (off and on twice, in the same session): 17.9 and 17.5 ms per frame against 16.4 and 16.1 ms. Recording on the main thread dropped from 3.0 to 1.3 ms (just the tickets). Off, the helper costs about 0.4 ms more than the old code, which recorded directly. In the tunnel with combat, the main thread dropped from 9.3 to 8.2 ms per frame, and the frame from 13.2 to 12.1 ms.
- **Checked with the helper on:** the Vulkan validation layer, which also flags two threads on the same list or the same pool, had no message at all in the tunnel with combat and in the market; right pictures in both; flicker test 3 of 3; tunnel with combat and `--gpu_sync_gap=2` to the end, with 1 frame of 25 ms. `--gpu_record_thread=0` makes the main thread record the tickets.
- **In the market, tonight:** from about 19 ms per frame to about 16.2 ms (about 62 frames per second without the 60 cap).

### 21/11/2026 — Checking each draw's memory moves to a helper thread
- **What it was:** the new check (what each draw reads, from the analysis of the programs) cost 1.9 ms per frame of the thread that reads the commands, and in the market this thread is what holds the frame (15.7 ms of the 18.7; the card does its 10 ms at the same time).
- **Now** (`gpu_touch_thread`, on by default): the thread that reads the commands just leaves a ticket with the program and its 16 data words, or with the index memory range, and moves on. A helper thread ("memory asker") does the same math as before, in the same order, and marks the parts to ask Windows about. Before each look at memory (`SyncMemory`) and before the pace line that reads the counters, the main thread waits for the helper to finish the tickets. If the helper is asleep at that moment, it is woken up, so nobody waits forever. Between one frame and the next the helper sleeps.
- **Measured in the market** (off and on twice, in the same session): 18.8 and 18.6 ms per frame against 17.5 and 17.3 ms. The "ask about memory" part of the main thread dropped from 1.9 to 0.6 ms (just the ticket), and the frames above 25 ms from 15 and 4 to 2 and 2.
- **Checked with the helper on:** validation layer without messages (tunnel with combat); flicker test 3 of 3; tunnel with combat and `--gpu_sync_gap=2` (the test that hung on 19/11) to the end, with 1 frame above 25 ms (26 ms). `--gpu_touch_thread=0` goes back to the previous way.

### 21/11/2026 — Notes revised with the owner's answers
- **Tunnel car:** the owner said it does not look different from the PS5; taken off the list.
- **Overall color:** left for later. The owner prefers that I focus on concrete image defects.
- **Rain, smoke and sparks from afar, late objects:** "probably" solved. In the city save, reflections, raindrops and fog are "almost perfect".
- **Occasional flicker (20/11):** the owner has not seen it again, and the pier test passed in the 6 runs in a row on 21/11. It is closed; the test keeps running at each risky change.
- The README ("Próximo passo", the Next step section) and the list on the owner's desktop (now in English) were cleaned of the solved items and of the requests he has already answered.
- **Texture search remembering the last one:** tested and undone. In the market, 18.0 and 18.4 ms per frame, against 17.9 and 18.0 before; the pixel programs stayed at 3.3 to 3.4 ms. The second search was already cheap.
- **Copying only the table words used** (the idea: the data loads that do not lead to a descriptor would keep only the address): tested and undone. "Ask about memory" stayed at 1.9 to 2.0 ms per frame in the market, the same as before.
- **Binding the game's memory once per batch as an index buffer** (each draw would say where its indices start, instead of one binding per draw, about 9,900 per frame in the market): tested and undone. The validation layer had no messages and the flicker test passed, but, alternating off and on in the market, recording the commands dropped only from 2.5 to 2.6 down to 2.4 ms, and the frame got worse: 18.9, 18.1 and 17.9 ms off against 18.5, 19.3 and 18.6 ms on, with more frames above 25 ms. Most likely the card's driver has extra work with an index buffer the size of the whole memory.

### 21/11/2026 — DLSS goes into the plan; tunnel smoke set aside
- **DLSS** (the owner's request): still missing from the port and it went into the README's "Próximo passo" (Next step), before the FPS counter. It helps with speed, and the one in the old build did not turn out well. The reference will be the community's work with emulated Bloodborne (only facts and the way of doing it, never code). Fact noted from the old build: it also passes through DLSS the 720p frames of the engine's video scenes (`SHADPS4_DLSS_CUTSCENES`), mixing frames.
- **Smoke with Delsin lying in the tunnel** (save 06, the scene right after the opening): the owner found it too strong and asked for all the frames of both builds. The port recorded the scene's 1,400 frames (`--gpu_frame_at=33 --gpu_save=1 --gpu_save_burst=1400`). The pictures recorded by the port have the same colors as the window (average measured the same). The old build can only handle about 1 s of per-frame pictures per run: after that the card's memory runs out and it closes. With DLSS on, its "game only" picture comes out black; the one that works is the screen one. The owner looked and said the difference is small: the work was stopped and the pictures deleted.
- **PS5 reference** (the owner's 4K picture, start of the fight in the tunnel): the old build is very close to it. I found the side of the car darker in the port; the owner looked and said it is not.

### 21/11/2026 — Each draw asks Windows only for the memory its programs read
- **Before:** before each batch went to the card, the port asks Windows which parts of memory the game wrote, to bring to the card's copy what the batch's programs will read. To know what they read, the port looked at the 16 data words of each program and treated as a read place everything that looked like an address, plus 64 words of each table pointed to. This gave many parts that no program reads.
- **Now** (`gpu_touch_analysed`, idea 1 of the cloud research on per-draw cost; shadPS4 does it this way): the analysis of each program already knew which tables it loads and through which descriptors it reads buffers. It now also records the constant loads (`s_buffer_load`), the data loads that do not lead to a descriptor and whether the program reads some place that cannot be followed (a computed pointer, an offset in a register). For each draw, the port asks only for the words of these loads and the buffers read or written. A program with a read that cannot be followed keeps the old way (in the market, 28 of 20,500 per frame).
- **Check before turning it on** (`--gpu_touch_audit=1`, both ways on each draw, only one counted): in the market at night, the old way asked for about 3,430 parts of 256 KB per frame, and the new one asks for 1,170. The new one also finds about 8 parts per frame the old one did not see (tables reached through two pointers in a row).
- **Measured in the market** (`tools\speed.ps1 -Scene market`, off and on twice): frame from 19.2 and 18.7 ms to 17.9 and 18.0 ms (about 1 ms less); frames above 25 ms from 27 and 16 to 7 and 7. The questions to Windows dropped from about 455 thousand to 311 thousand pages per frame.
- **Checked:** same pictures both ways (market and tunnel); flicker test with the new way, 3 of 3 runs without a jump; tunnel with combat and `--gpu_sync_gap=2` (the test that hung on 19/11) to the end, with no frame above 25 ms. The count of pages the normal looks would miss (`--gpu_sync_whole_always=1`) stayed similar: in the market, 40.0 against 39.6 per batch; in the tunnel, 8.3 against 9.7, a value that varies a lot from one window to another during the fight. This count includes pages no program reads, so it naturally goes up when less is asked.
- **Translator:** since the analysis is part of it, the saved translations are redone on the first run.
- **Translator checked** (save 06, tunnel with combat, ``--translator_check --compute_check --vk_validation``): 698 of 698 vertex programs match the interpreter; compute programs with only rounding differences; validation without any message; ``spirv-val`` 1,727 of 1,727. The first run gave 5 different vertex programs: the check runs the program on the card right away, before the new way asks for the draw's memory. Now this check asks for the vertex program's memory before running. In normal play the draw only goes into the batch after the request.
- **On by default;** ``--gpu_touch_analysed=0`` goes back to the old way.

### 21/11/2026 — Fixes from the cloud review of the 20/11 commits
- The owner asked that a cloud session review the commits of each work session, in a batch, at the end. The first review (US$ 2.83) read the 9 commits of 20/11 and found no serious defect in the risky code: the hand-written bytes for the mouse camera match the comments, the draw constants match the translator (the clip plane at 232 bytes), the pipeline shortcut does not leave a dangling pointer and the sampler behaves as before.
- **Fixed:**
  - **window title:** it only changed when a new frame arrived, so a hung game kept showing the last frames-per-second number. Now it changes every half second and shows 0 when the game hangs;
  - **mouse camera:** checked in the game's disassembly what the review could not see. After the detour, the game does not read the processor's comparison flags before the next call, and the pointer used for the tilt limit is read by the game itself right after, on both paths. The routine is now also refused, with a warning, if one day the short jump does not reach, and the detour is only installed when there is a window (not with `--load_only`);
  - **clip plane:** on a card without the clip distance feature, the translator no longer asks for it (before, the card would refuse the programs); a warning stays in the log;
  - **sampler:** looking up an already known sampler does a single calculation (before there were two: one to know whether it existed and another to get the slot);
  - `mouse_sensitivity` in `ssn.cfg` accepts 1 to 256, like the `-` and `=` keys.
- **Leftovers removed:** the "MILESTONE 1" banner in the log (now a simple line, "first GPU submit"); the summary at the end of the log said "draws skipped" even when the port draws (now it says "seen"); comments from before the new keyboard, the mouse camera and the window; three comments that had ended up separated from the code they describe.
- **README:** the key list (it was the old one), the current state (it spoke of the "fake card", of "milestone 3 of 6" and of 45 frames per second), the `--window=1` option (it spoke of the "spinning color") and the options for the mouse, the clip plane and the test tilt.
- **Not changed:** the review said the W A S D commit changed the line endings of `gamepad.cpp`; the file was already like that before. The repository mixes both kinds of line endings in 17 files; normalizing would touch all of them at once and is left for when the owner wants it.

### 20/11/2026 — Two test scenes further into the game
- The owner added saves from later points (11 to 34). All of them opened in the port and the pictures showed no new defect.
- `tools\speed.ps1` got `-Scene market` (the market at night, save 34, 59% of the game) and `-Scene roof` (a rooftop at sunset with the city down below, save 32, 44%). Both are measured from second 27, in 75 s runs.
- First measurements: market 20.1 ms per frame (card 9.8, reading the commands 16.9, almost 9,800 draws); rooftop 19.8 ms (card 9.6, reading 16.8). The city gives 13.3 ms. In the market, asking about each draw's memory costs 2.1 ms per frame, the pixel programs 3.4 and recording the commands 2.6.
- Saves 11 (a video) and 17 (a loading screen) are no good for measuring speed.

### 20/11/2026 — Mouse straight on the camera and W A S D in eight directions (the owner's request)
- **Mouse on the camera:** imitating the stick, the mouse had the same top speed as it: even with the sensitivity at 256, the camera did not turn faster. Now, as in the old build, the mouse moves the game camera's angle directly. The last instruction of the camera update (the write of pan and tilt at `câmera + 0x330`, in `eboot.bin` at 0x14ebce, update 1.07) becomes a detour to a short routine of the port, in a page reserved right after the executable. The routine adds the mouse movement since the last update, keeps the tilt within the game's own limits and does the original write. The stick keeps the game's behavior.
- The port checks the game's bytes at that point before changing anything; if they do not match, the mouse goes back to moving the stick. It also tells the game that the player is steering the camera (without this the camera swings back behind the character by itself) and respects the game's "Vertical" and "Horizontal" options. In menus and scenes, the mouse stays on the stick.
- Options: `mouse_camera=0` turns it off; `mouse_camera_speed` (5.12 degrees per 100 mouse points, the old build's default); `-` and `=` adjust it during play; `mouse_camera_flip_x` / `_flip_y` invert; `mouse_camera_bound=0` removes the tilt limit. The addresses and the way of doing it come from the camera study done for the old build; the code is this project's.
- **W A S D:** two keys together pushed the stick to the corner of the square (a longer push and at another angle: "W+D fica bugando", W+D keeps glitching). Now each key goes at full speed in its direction and two together give the 45 degrees between them, on the edge of the circle.
- Tested by the owner on the pier (save 03): "ta perfeito" (it's perfect). The vertical direction came out inverted in the first test and was fixed.

### 20/11/2026 — Dark stripes on the sea fixed (the reflection's clip plane); keyboard the same as the old build's
- **The defect (the owner's report and video, compared with the old build on the same pier):** on top of the water tank, the sea showed long dark stripes that came out of the piles and changed with any camera movement, "como se a fonte de luz fosse eu" (as if I were the light source).
- **The cause:** to reflect the pier in the sea, the game draws a small mirrored scene (480×270) and turns on a clip plane on the card, the waterline (`PA_CL_CLIP_CNTL` bit 0, plane in `PA_CL_UCP_0`), so that what is below the water does not go into the reflection. The port ignored this plane, so the whole piles, down to the sea floor, went into the reflection as huge black bars.
- **The fix:** every translated vertex program works out the distance from the point to the plane (at the position the game exports) and hands it to the card as a clip distance. The plane goes in four new words at the end of the draw constants (from 232 to 248 bytes); with the plane off they are zeroed and nothing is clipped. Planes 1 to 5 are not carried over (noted in the log if they show up). `--gpu_clip_plane=0` brings the defect back.
- **Checked:** pictures of the sea at the same angle, with and without the fix (the pink sky and the trees reflected, without the bars); the owner tested on top of the water tank: "funcionando bonitinho" (working nicely). Vulkan validation layer: 0 messages. Flicker test: 1 of 3 runs with small jumps (±3 levels), the same occasional defect already noted before this change.
- **How to reach the angle in the tests:** `--pad_turn=22 --pad_turn_ms=2700 --pad_tilt=25 --pad_tilt_ms=700` in save 03. The draw trace (`--gpu_trace_pass`) now shows the vertex output control and the first two clip planes.
- **Keyboard:** the same layout as the old build (the owner's `default.ini`): W A S D walk, I J K L camera, Space X, left Shift circle, C square, F triangle, Q / E L1 / R1, U / O L3 / R3, Enter (or Esc) options, arrows d-pad, numpad 8 / 6 / 2 / 4 buttons. The touchpad now sends a finger resting on it, besides the click: R on the left half, G on the right, Tab in the middle (and the Xbox controller's Back). Without the finger, the game did not accept "back to the shore" in the water.
- **Mouse:** default sensitivity from 16 to 32; `-` and `=` make it slower or faster during play (a quarter per press, as in the old build), and the value appears in the log so it can be fixed in `mouse_sensitivity`. The mouse still tilts the right stick; in the old build it moved the game camera's angle directly.

### 20/11/2026 — Sea reflection (the owner's report): first measurements
- Report: dark stripes on the sea, on top of the pier's water tank, that change with any camera movement. One millimeter of camera makes the sky's reflection appear or disappear almost entirely.
- New test aid `--pad_tilt=N --pad_tilt_ms=M` (and `--pad_tilt_down=0` for up): tilts the camera at second N. With `--pad_turn=22 --pad_turn_ms=2700 --pad_tilt=25 --pad_tilt_ms=700`, save 03 shows the sea with the stripes.
- What the frame does: the game draws a second small mirrored scene (480×270, at `0x1107980000`), seen from below the water. The piles and beams of the pier appear in it as black bars, which become the stripes on the sea. Before that, a compute program builds a 512×512 image with 10 levels (`0x10f9522000`): the port reads and writes the right levels (checked in the disassembly, `image_load_mip` on the read and `image_store` with the descriptor's level on the write).
- With the camera still, looking at the sea, the water's shine does not flicker (1,224 frames, no jump). The reflection only changes when the camera moves. It remains to be seen whether the real game shows the reflection like this: the comparison is with the old build in the same place.

### 20/11/2026 — Slightly cheaper draws, from the ideas of the cloud research
- Cloud research (US$ 2.64): how shadPS4 and RPCS3 keep each draw cheap. shadPS4 is not cheaper per draw than the port (the port's way of binding textures is better than its). The waste pointed out is in the port itself: each texture looked up twice, the sampler doing the same math three times, the pipeline looked up in a tree even when it is the same as the previous draw's (about 3 in every 4 draws), a tree per draw just to count draws per stage, a new list created at each draw and repeated reads of the options inside loops.
- Done now (the low-risk ones):
  - the pipeline that is the same as the previous draw's is used without looking it up (`--gpu_pipeline_memo=0` turns it off);
  - the count per stage became a list by stage number;
  - the draw's texture list is reused;
  - the sampler does the math only once;
  - the short memory of textures grew from 1,024 to 8,192 slots (the city uses about 1,650 textures per frame) and that of samplers from 256 to 1,024;
  - the options are read once, outside the loops.
- Measured with samples of the port's thread (city, 40 s, before and after): looking up the pipeline dropped from 0.20 to 0.07 ms per frame, the count per stage from 0.09 to zero, the samplers from 0.12 to 0.07 and the texture search from 0.29 to 0.23. That is about 0.3 ms per frame in total. The whole frame showed no difference (13.65 and 13.76 ms): the PC was in use at the same time and the variation between runs is bigger than that.
- Checked: flicker test on the pier. It passed in 6 runs with the changes. In two earlier series, the same build had 1 to 2 runs with flash jumps (+2 to +21 levels, at 30-31 s and at 55 s), which did not repeat with the same settings. Noted as an occasional defect, to investigate.

### 20/11/2026 — FPS in the window title; partial wait for the card checked and dropped
- **FPS in the title:** the window title now shows the game's frames per second right after the name ("Second Son Native — 78 FPS — ..."), counted by the game's image swaps and updated every half second. The owner's request: he wants to see the FPS while playing. A counter drawn in a corner of the image, in the style of Steam's, is left for the end of the project.
- **Sampling the port's thread in the city** (`--cpu_samples=1000`, 40 s): the biggest parts of its own were the game's code (2.5 ms per frame), the card's driver (1.5 ms), the questions to Windows about written memory (1.1 ms), the search for the memory parts each draw uses (`TouchFrom`, 1.0 ms) and the pixel program choice (0.6 ms). By stack: 0.4 ms per frame waiting for the card to finish everything, when a page the game wrote falls in a buffer that a batch on its way also writes (7 to 13 times every 50 frames), and 0.3 ms waiting for the look at the whole memory that runs in the helper.
- **Skipping the memory search of a draw with the same 16 registers as another in the same batch:** tested (city, 2 runs of each, with the owner using the PC at the same time). It skips 29% of the searches (2,850 of 9,900 per frame), but they are precisely the cheapest: each piece was already skipped by a memory that existed. The "ask about memory" time stayed at 1.1 ms with and without the change, and the frame varied from 13.6 to 15.7 ms between identical runs. Undone.
- `tools\speed.ps1` opens the window on monitor 2 by default (`-Display`), at the owner's request.
- **Waiting only for the batch that writes that page, not all of them:** tested (city, 2 runs of each). In every wait the batch that writes the page was the last one sent (for example, 205 of 205 batches), so there is nothing left to skip: frame of 13.62 and 13.70 ms with the change, against 13.64 and 13.76 without. Undone.

### 20/11/2026 — Alarm on the memory drawers: shelved; stutter when turning the camera checked
- The count got a second measurement (with `--gpu_track_census=1`): of the questions to Windows about the parts each batch's programs point to, how many are only about drawers idle for 300 frames or more (the alarm would not make them) and how much they cost.
- Measured: city turning the camera, 0.56 ms per frame in these questions, of which 0.22 ms only about idle drawers and 0.34 ms in mixed questions (83% of the drawers asked about were idle); tunnel with combat, 0.38 ms, 0.15 and 0.23. The alarm would take 0.3 to 0.45 ms per frame off in the city (about 3%) and nothing that shortens the frame in the tunnel, where the limit is the card (9.9 ms against the reader's 9.3).
- Decision: the count passed, but the measured gain is too small for the riskiest change in the plan. It is shelved (`docs/tracing-by-protection.md`, results section); the measurements stay in the port.
- Stutter when turning the camera: 5 runs of the turning scene, 0 to 2 frames above 25 ms per run (the worst 28 ms, apart from one of 54 ms with nothing new, already described). Average frame of 12.2 to 12.7 ms.

### 20/11/2026 — Shorter speed tests (`tools\speed.ps1`)
- Where the ~40 s before each test started measuring went (caches ready): 3 s opening, 10 s of the game's opening video (308 images, always whole: pressing buttons does not skip it), 4 s in the menu and the save load, and the scene steady around second 20 (in the city, 13.3 ms per frame already at second 20). The rest was idle waiting.
- New tool `tools\speed.ps1`, which brings together the speed test scripts that lived outside the project. It has three ready scenes (still city, city turning the camera, tunnel with combat), alternates an option (A/B) and summarizes each run. The city is now measured from second 23 to 25, and a run takes 70 to 85 s instead of 90 to 120.
- Found along the way: walking (`--pad_walk`) already turns the camera slowly all the time, and this hides the stutter of the first look, which spreads over many frames. The turning scene stands still and only turns.
- First runs of the turning scene (two): average frame of 12.3 to 12.7 ms. One run had no frame above 25 ms and the other had one of 54 ms. That frame had nothing new (no program, no texture): everything in it became about 4 times slower evenly, which looks like the port's thread losing the processor for a moment, not the work of the first look.

### 20/11/2026 — Count for the alarm on the memory drawers: passed
- New measurement option `--gpu_track_census=1`: at each pace report, it counts per frame how many 256 KB drawers of the game's memory reach 300 (and 60) frames without being written, and how many of those get written again. It is the first step (M2) of the plan in `docs/tracing-by-protection.md`: replacing the questions to Windows about written memory with an alarm on the idle drawers is only worth it if they wake up rarely.
- Measured (240 Hz, after second 40): city walking and turning the camera, 0.42 drawers per frame reach 300 frames and 0.35 wake up (total 0.77; peak 4.6); tunnel with combat, 0.05 and 0.02. The plan's rule was to go on with about 5 or fewer and to stop with 25 or more: it goes on. With 60 frames the count barely changes.
- Still to do, before building: measure how much of the time of each batch's questions falls on idle drawers (the real gain) and check the stacks the game itself sets up.

### 20/11/2026 — Stutter when turning the camera: the saved translations read earlier, at startup
- What weighed: each vertex or pixel program the camera sees for the first time had its translation read from disk at draw time, one file per program, in a folder with the translations of every translator version (152,548 files, 9.6 GB). Measured with the files out of Windows' memory (the first start after turning on the PC): 30 to 96 reads in one frame, about 0.3 ms each, up to 29 ms of a 53 ms frame.
- Now each translator version has a list of the translations it used (`translations\used_<versão>.txt`, written by a helper at the end of each frame, never in the middle). At startup, a helper reads the translations in the list into memory while the game loads (2,450 translations, 158 MB, in 170 ms with the files already in Windows' memory). The draw that needs one takes it from memory; one that has not been read yet comes from disk as before. Each one is handed over once and leaves memory (the program keeps it). `--gpu_translation_preload=0` goes back to the old way.
- Measured turning the camera (city, save 10, alternating runs, files already in Windows' memory because of the earlier runs): reading translations in the slow frames, added up, 33 and 35 ms with the early read against 99 to 126 ms without; in the slow frames of the turns, 1.4 to 3.4 ms per frame against 5.2 to 6.9 ms. The stutters of the turns are now 25 to 33 ms (they were 60 to 88 ms at the start of the night, before the texture memory blocks). Pictures with and without the change differ as much as two identical runs.
- What is left in these frames is the work of the new draws themselves: choosing the pixel programs (7 to 9 ms, with variants and texture slots) and the vertex programs (2 to 5 ms).

### 20/11/2026 — Less stutter when turning the camera: memory for new textures taken from big blocks
- What weighed: the first time the camera looks one way, 24 to 64 new textures arrive in one frame. For each one the port asked the driver for its own piece of card memory (a call that goes to the Windows kernel), at about 0.1 ms each: up to 5.6 ms of a 34 ms frame.
- Now the texture images take their memory from 256 MB blocks kept for them. Each block is cut at the alignment the image asks for, and a piece given back (when the texture goes away for not being used) joins the neighboring free space. An image above 64 MB, or one that does not find room, gets its own memory as before (at most 16 blocks, 4 GB). Only optimal-layout images go in the blocks. `--gpu_texture_blocks=0` goes back to the old way.
- New per-frame measurements in the stutter lines (with `--gpu_times=1`): the port's parts and the game's own time, and the textures by path (new on the card and how much making the images cost, new on the processor, sent again, finished by the helpers, and the cleanups of idle textures, which were not counted before).
- Measured turning the camera (city, save 10, 0.6 s every 4 s, 120 s, alternating runs): making the texture images cost 286 and 271 ms over the whole run without the blocks, 9.8 and 8.6 ms with them (about 30 times less); frames above 25 ms after second 39: 10 and 12 without, 10 and 3 with. The stutters that are left, of about 29 ms, come almost all from the vertex programs and pixel variants taken from the saved translations: that is the next step.
- Checked: Vulkan validation layer with the camera turning, 0 messages (3 blocks made, 768 MB); pictures at second 60 with and without the blocks differ as much as two identical runs (the camera is moving), with no wrong texture in sight; flicker test on the pier: PASS in all 3 runs (0 brightness drops).

### 20/11/2026 — Test with the camera turning: the stutters appear the first time the camera sees a new side
- The owner's report: when turning the camera, even a little, the game stutters and then recovers.
- Two new test aids: `--pad_turn_every=N` repeats the `--pad_turn` turn every N seconds (for `--pad_turn_ms`), and `--gpu_hitch_ms=N` picks from how many ms a frame goes into the log with what took the time (before, fixed at 50). The line now also gives the time spent finding written pages, the batches and the draws.
- Measured in the city (save 10, 240 Hz, turning 0.6 s every 4 s from second 40, warm caches): the frame time varies from 11.7 to 15 ms depending on which side the camera looks at, and no frame goes over 25 ms once each side has been seen once. The stutters are from the first time: 3 frames of 38, 60 and 43 ms at second 48.5. In the 60 ms one: 16 ms sending new textures and 130 programs taken from the saved cache; in the 50 frames around it, the pixel program choice went up from 1.4 to 4.3 ms (texture slots from 0.5 to 2.2 ms) and the process had 214 page faults per frame, against 5.

### 20/11/2026 — Two ideas for the processor side, checked and dropped
- **Pipelines shared through dynamic color blending:** in the city there are about 1,120 pipeline switches per frame. The port's log already gives the reason for each one: 962 because both programs changed (another material), 115 only the pixel one, 13 only the vertex one, 4 the formats, 25 others, and **none** only because of color blending or write mask. Making blending dynamic would not remove a single switch; it was not done.
- **The look at the whole memory in pieces, on several cores:** it is what made the 19/11 attempt with its own thread lose (reading the commands started waiting for it). Split into 8 pieces asked for at the same time, it took 2.3 ms in the helper, against 2.1 ms in a single piece (city, two runs of each; the time was measured in the helper itself). Windows answers these questions one at a time, even coming from several cores. Undone. The own-thread idea still has no way forward here.
- **The port's own compute programs between the draws:** the trace counted about 1,300 compute runs and 213 switches between drawing and compute per frame in the city, against about 600 runs asked for by the game. A temporary count in the port showed that its own are few: 24 quad expansions and 19 to 22 memory give-backs per frame (no texture preparation with the city loaded), and 60 switches between drawing and compute in what the port records. The rest comes from inside the driver. Nothing to cut here; the count was removed.

### 20/11/2026 — What the driver does with each compute program (new measurement option)
- New option `--gpu_pipeline_stats=1` (off by default): the port asks the driver, through the `VK_KHR_pipeline_executable_properties` extension, what the compiled version of each compute program uses, and writes it in the log (line "compute program ..., compiled part 0: Register Count ...; Shared Memory Size ..."). It is the number that decides how many thread groups the card runs at the same time. With the option off nothing changes.
- Time of each program in the tunnel with combat (save 06, `--gpu_program_times=1`, each one measured alone): the lighting (CE1675E0) takes 2.76 ms of the 4.17 ms of compute per frame. The "640 small runs" at the start of the frame are almost all a single program (5B1E2375): 493 per frame, 0.4 microseconds each, about 0.22 ms in total; they are not the problem.
- What the driver says about the lighting: 80 registers per thread and 20 to 22 KB of shared memory, in groups of 256 threads. On the RTX 4060 that fits 3 groups at a time in each unit (half the maximum of threads). To fit a fourth group it would need at most 64 registers, and Vulkan has no way of asking that of NVIDIA's driver. The translation itself does not have the common slow pattern (registers in lists that go to slow memory): they are simple variables, 8 loops and 3 barriers.
- In the rest of the compute programs, most use 40 to 72 registers; 27 compilations reach 255.

### 20/11/2026 — Card profiler (Nsight GPU Trace) in the city, and an attempt with no gain
- First trace of the card with Nsight Graphics 2026.4 from the command line (save 10, starts at 150 s, half a second, 28 frames; the card's clock is held at base during the trace, which is why the frame gives 17.5 ms there, against 9.0 ms of card in normal use). Precautions that paid off: do not pass `--platform` (Nsight's Qt takes it as its own option and opens an error window), and wait about 5 minutes of black screen on the first preparation of the effects, because Nsight turns off the driver cache.
- What the card does in a city frame, on average: draws 6.4 ms, compute programs 5.4 ms, copies 0.7 ms (base clock). The shader units are 33% busy and the memory 13%: the card is not at its power limit. What shows up is waiting: 29% of the frame with the card stopped on "wait for everything to finish" orders, about 377 of these stops per frame and 213 switches between drawing mode and compute mode.
- The port's log counts 175 image layout changes per frame (from "drawn" to "read" and back), each one with its full barrier. I tried sending consecutive changes in a single barrier (at the start of each set of drawn images, in a draw's textures and in a compute program's): the barriers dropped from 175 to 150 per frame, and the time stayed the same (13.28 and 13.23 ms without, 13.32 and 13.27 ms with; card 9.0 ms in both). The change was undone. Most changes do not come in sequence.
- The math that explains it: in the city the card works 9.0 ms per frame and reading the game's commands takes 10.3 ms. What holds back the city is the processor side; fewer stops on the card only help where the card is the limit, which is the tunnel with combat (save 06: card 10.0 ms, reading 8.7 ms).
- Trace of the tunnel with combat (save 06, attacks every 3 s, start at 150 s): there the card is busy 88% of the time, the shader units 44%, and 32% of the frame with the card stopped at barriers (about 334 stops and 177 switches between drawing and compute per frame). Draws 7.1 ms, about 680 compute runs 6.3 ms, copies 0.7 ms (base clock).
- The same merging of layout changes, redone and measured in the tunnel in alternating runs: barriers from 173 to 146 per frame; frame 12.39 and 12.37 ms without, 12.31 and 12.34 ms with (card 10.39 and 10.35 against 10.31 and 10.32 ms; the first run without the change came out at 13.30 ms, warm-up, and was left out). A difference of 0.05 ms, within the variation between identical runs. Undone again: removing 27 of 334 stops does not shorten the card's work.
- The profiler's per-program time (`--architecture Ada --real-time-shader-profiler`) did not come in the tables the local server reads, in two attempts. For that, the port's own measurement (`--gpu_program_times=1`) still applies.
- The tables exported from the trace (`out\nsight\city\BASE\*.xls`) only have the summary; the per-pass rows come from the local server that comes with Nsight (`ngfx-mcp.exe`, which only listens on the PC itself), which opens the `.ngfx-gputrace` file and answers questions about it. The per-shader-program time needs the profiler's sampling mode (`--real-time-shader-profiler`), which this trace did not use.

### 20/11/2026 — Long run with the late-night changes: stable
- With the textures prepared by the card and the tiny ones on the spot (now the default) and the new translation key, 10 minutes walking through the city (save 10, `--pad_walk=40`), one picture per minute and the card memory read by `nvidia-smi` every 30 s:
  - 2,996 to 2,998 frames per minute from minute 1 to 9 (60 per second all the time), no slow frame;
  - card memory (total, with the rest of the system): 0.8 GB before opening, 6.0 to 6.8 GB while new parts of the city loaded, steady at 6.8 to 6.86 GB from minute 2 to 10, and 0.8 GB again on closing (the long runs of 19/11 settled at 6.7 GB);
  - 4,810 texture slots in use out of 8,191 at the end; no new warning (only the known ones from startup and from 4 textures the port reads as zero);
  - the pictures show the city right.
- The same in the tunnel with combat (save 06, attacks every 3 s, 10 minutes): 2,997 to 2,998 frames per minute from minute 1 to 9, no slow frame, card memory steady at 6.76 GB from minute 2 to the end (on 19/11 it was 6.44 to 6.49 GB; the difference must come from the textures the card prepares now, and it does not grow over time). Vulkan validation in the tunnel with combat (90 s): 0 messages. The pictures show the combat right.

### 20/11/2026 — Speed measurements: tunnel with combat and the lighting program optimized from outside
- Tunnel with combat (save 06, attacks every 3 s, without the 60 cap): 12.2 ms per frame (82 per second); here the card is the limit (10.0 ms, against 8.7 ms for reading the commands). What weighs most on the card is the lighting program (2.45 ms in a single dispatch), then the roughly 640 small dispatches at the start of the frame (1.7 ms) and the materials (1.5 ms). In the city it is the opposite: 13.3 ms, reading the commands (10.3) above the card (9.0).
- Test: the city's lighting program passed through the official SPIR-V optimizer (`spirv-opt -O`, the code drops from 282 to 191 KB and passes `spirv-val`), used in place of the translation with the new test option `--gpu_spirv_override=1`. Time on the card: 1.97 ms with and without (two runs of each). The driver's compiler already does these optimizations; cleaning up the translated code in a generic way is not the way to go. To go further, we need to see in the card profiler (Nsight) what holds this program back.

### 20/11/2026 — Tiny textures prepared on the spot (the last texture waits while walking)
- After the card started preparing the new textures, there were still about 90 to 110 texture waits in a 150 s walk through the city. A temporary record showed which they were: 78 of 85 were 1x1 pixel textures (the game's fillers, almost all of the one-dimensional type, which the card path does not accept), sent to the helpers' queue; the draw waited one frame for them.
- Now a new texture of up to 64x64 elements is put in order on the spot, by the same path that already served the first 32 new textures of each frame.
- Measured on the same walk (save 10, `--pad_walk=40`, 150 s): texture waits 111 without the change and 1 with it; adding up programs, textures and pipelines, 14 draws waited over the whole walk. The slow frames are the same in both runs (4, during the scene load); the image comes out the same.
- `--gpu_tiny_textures_here=0` goes back to how it was.
- Tried and undone the same night, with no measured gain: skipping the scan of a draw's 16 registers when the same block already went through in the batch (29% of the draws, but the frame time did not change).
- Also tried and undone (morning of 20/11): sending to the card only the part of each draw's constants that changed since the previous one. The bytes sent dropped from 1.16 MB to 0.35 MB per frame, and the frame time stayed the same (13.56 and 13.50 ms against 13.58 and 13.51 ms). The driver's cost of recording the draws is not in the size of the constants.

### 20/11/2026 — A new build no longer throws away the saved translations (fewer objects vanishing after an update)
- What happened: the vertex and pixel program translations kept between starts had the size and date of `ssn.exe` in their name. Any new build, even without touching the translator, redid all of them. On the first start after each update, the draws waited for the programs and objects vanished and appeared while walking.
- Measured walking through the city (save 10, `--pad_walk=40`, 150 s), right after a build with no change in the translator: 9,229 draws waited for a program (5,782 vertex, 3,447 pixel); on the second start of the same build, 5.
- The change: the build computes a digest (SHA-256) of the translator's files (`gcn_spirv.cpp`, `gcn_spirv.h`, `gcn_opcodes.h`, `spirv.cpp`, `spirv.h`; `tools\translator_stamp.cmake`), and it is this digest that goes into the name of the saved translations, along with the structured flow key. The log says which it is, in the line "translations kept between runs belong to the translator's source ...".
- Proven: (1) with one extra comment in the translator the digest changed, and it went back to the same value when the comment was removed; (2) after a build with a change outside the translator, the same walk had 11 draws waiting for a program (9 vertex, 2 pixel), against 9,229 before this change. The pipelines were already kept by content and stay the same (2 waits on the first start).
- If the translator changes, the translations are redone once, as they should be. `--gpu_cache_by_build=1` goes back to the old way.
- Also measured this night and noted so as not to repeat it: a shortcut that reuses the pixel program choice when the draw repeats the previous one's state (52% of the draws) did not change the frame time (13.66 against 13.63 ms) and was undone; reading the commands on its own thread had already been tried on 19/11 with no gain.

### 20/11/2026 — Rainy street corner compared with the PS4 picture: the tone matches
- Picture 2 the owner sent on 18/11 (`local\refs\feedback-2026-11-18\2.webp`) is from a PS4 video at the same corner, with the camera a little further up the street. It is a better yardstick than the old build's pictures, since that build is not the PS4 and its pictures of this corner are from another camera.
- Average color per region (red/green/blue), PS4 / today's port (save 10, at 235 s, with the week's fixes):
  - beige wall of the corner building: 88/85/72, 86/81/72 (the exposure is the same);
  - sky above the buildings: 178/181/180, 195/196/201 (about 10% lighter in the port);
  - asphalt near the camera: 48/51/52, 40/40/42 (about 20% darker and less bluish in the port);
  - asphalt further away: 54/55/57, 70/68/70.
- By eye, both have the same look: gray fog, washed-out buildings in the background, dark asphalt with a wet shine. The differences that are left are small and may come from the camera, the moment of the rain and the video compression. Nothing changed in the port.

### 20/11/2026 — New textures unscrambled by the card, now on by default (fewer late objects)
- What it is: when walking into a new area, some objects appeared 1 to 3 frames late, because the draw waited for the processor to put into row order the textures the game had just loaded. The 19/11 option that does this on the card itself, in the same batch as the draw, without waiting, now comes on.
- Measured walking through the city (save 10, `--pad_walk=40`, 150 s, with the cache already ready, the two runs one after the other): draws that waited for a texture, 1,581 without the option and 89 with it (94% fewer); the waits for programs and pipelines also stayed close to zero (2, 1 and 21, against 50, 7 and 140). An earlier run with the cache still cold was left out of the comparison.
- Checked with the option on: Vulkan validation with 0 messages (city, walking, 90 s); flicker test `PASS` in all 3 runs (0 brightness drops); in the pictures of the walk the textures come out right; in the infirmary, standing still, with and without the option at the same second, only the character differs (the pose changes from run to run, as between two runs without the option).
- `--gpu_card_textures=0` goes back to the old path.

### 20/11/2026 — Census of the whole game's programs: what the translator still refuses
- Ran `--scan_packs=1 --scan_translate=1` (the game's 1,621 shader packs, 30 s): of 8,049 compute programs, 1,986 pixel and 339 vertex, only 5 are refused.
- The 4 compute ones (`AA2BB7C0`, `3CB121FC`, `5C5DF01A`, `0F8A8FED`) use an instruction form from newer AMD cards (operand `0xF9`, the control word comes right after and the translator reads it as a nonexistent instruction). The regular PS4 does not have this form; most likely they are versions for the PS4 Pro, which the port does not run. Nothing to do.
- The pixel one (`A55DAC75`) is real: it measures the luminance of each pixel, and the very bright ones go into a list (a counter in the card's global memory, `ds_append`, and two writes into a buffer), the classic way of making the round highlights of the blur in cinematic scenes. To accept it, the port has to handle a draw that writes into the game's memory (today only compute programs write). No run has recorded this program in use so far (only the censuses), so the change waits until there is a test scene where it shows up; tested and undone: allowing just the counter is not enough, the translation stops at the buffer write.
- At the rainy street corner (save 10): 912 vertex and 957 pixel programs translated, none refused, no draw or dispatch left out.

### 20/11/2026 — Infirmary: the boxes that were too bright were the particle defect, already fixed
- On 19/11 the cardboard boxes on the right of the infirmary came out almost white in the port and orange in the old build (2.5 to 9 times more light per channel), with no cause found.
- Checked today in save 01, at 95 s, against the no-DLSS picture the old build's test took at the same moment (`WIP\scripts\bench-shots\20261118-170202-01-enfermaria-akomish-semdlss-r1-jogo.png` in the old build's folder), average color per region (red/green/blue), old build / port:
  - middle boxes: 172/96/45, 185/106/49;
  - bottom boxes: 137/88/50, 153/99/56;
  - bed sheet: 83/63/71, 84/64/72; X-ray panel: 225/226/228, 225/226/228; floor: 32/17/8, 33/17/8;
  - whole image: 53/39/32, 53/39/31.
- In a grid of differences, only 4.6% of the pixels differ by more than 24 (out of 255), almost all on the character, who is in another pose. On the right edge the port comes out 8% to 17% brighter.
- The proof of what fixed it: with `--gpu_flat_parameters=0` (the 19/11 particle fix turned off) the boxes come out almost white again (middle boxes 218/173/126) and 11.3% of the pixels differ. It was a particle reading another one's record and picture (the same defect as the white discs of the rain), drawn over the boxes.
- Also looked at today: the sky and the asphalt of the rainy street corner have no picture from the old build with the same camera (the picture kept with save 10 is from another place, because the game goes back to the last save point). Measured in the lighting program: the smoothness of the wet ground comes out right (puddles and walls with running water very smooth) and the light ratio that adjusts the reflection of each reflection box is 0.71 on the asphalt; the format of the reflection maps is the same as the old build's. The comparison of the sky and the asphalt waits until there is an old build picture from the same spot.

### 20/11/2026 — The little white dots on the clothes, in the rain, came from the picture tool, not the game
- In the test pictures of the rainy street corner (save 10) dozens of little white dots appeared on Delsin's hood, shoulders and arms, always in the same places. They are not in the old build.
- The hunt: removing the frame's stages one by one pointed to the second-to-last stage (the pixel program `0x10edadfe00`, which applies a distortion to the final image), but no image the port saves internally had the dots: not the final image, not the reduced copy that goes to the window (new option `--gpu_save_window=1`), not the transparency channel (new option `--gpu_save_alpha=1`, all 255). With 120 consecutive frames saved internally and a picture of the window in the middle of them, the frame that matches the picture (average difference 0.01) has color 13/11/12 exactly where the picture has the dots.
- Cause: `tools\shots.ps1` asked the window for the picture in a GDI+ image (`Graphics.GetHdc`), which uses one color as a mark for "nobody drew here"; every window pixel that came out exactly with that color (an almost black gray, common on the dark clothes) came back as transparent black, and the viewer shows transparency as white. Removing the distortion stage changed the colors a little, and that is why the dots went away.
- Fix: the tool now asks for the picture in a plain Windows image (32-bit DIB) and saves the PNG without transparency. Proof: at the same corner, at 50 and 60 s, 0 transparent pixels and 0 black pixels around the character (before: 30 to 66 transparent per picture).
- Consequence: the old test pictures of the rain and the tunnel have these false dots; what the owner sees while playing never had them. His complaint about raindrops that are too bright is still open and needs his eye.

### 20/11/2026 — Pier checked against the old build after the level fixes: the floor in the shade matches
- The pier floor in the shade had been noted since 18/11 at 67% of the old build's brightness, with no cause. It was the same defect fixed on 19/11: the wood is rough, reads the reflection map at a blurred level, and that level came out black.
- Measured in save 03, at 95 s, against the old build's no-DLSS picture (`local\captures\legacy-semdlss-03.png`), average color per region (red/green/blue, 0 to 255), old build / port before / port after:
  - floor on the left: 29/26/22, 18/19/15, 29/27/23;
  - floor on the right: 33/30/27, 24/23/21, 34/30/27;
  - large tank: 75/36/30, 74/35/29, 75/36/30;
  - crane: 96/60/27, 94/58/24, 97/61/28;
  - whole image: 88/74/63, 84/71/61, 88/74/64.
- What still differs a little is the sky (198/171/157 in the old build, 191/169/155 in the port), with the clouds in another position in the two pictures.

### 20/11/2026 — Audit of the levels of all textures at the rainy street corner (no other layout error)
- So as not to depend on finding them case by case, the `--gpu_dump_textures=N` audit now also reads back the cubes and the layer stacks (the last layer, the one that shifts the most when the number of stored layers is wrong), and the log line now gives the texture's type.
- Result in save 10, with both 19/11 fixes on: 1,292 textures read back. In the BC1 (305), BC4 (540), BC5 (249), BC6H (46 regular and 2 cubes) and 8-bit RGBA (2) formats, none has a level far from the previous one reduced. High distances only show up in BC3 textures (19 of 143 regular and 2 of 3 stacks), the format with transparency: in them the drawing is usually in the transparency, which the tool does not compare (the color of the biggest level is flat and that of the smaller ones already comes cut out), so it is not a sign of bytes out of place.
- Leads dropped on the same day, so as not to repeat them: the draws the port counts as "draw nothing" are just the preparation of the depth for reading (control 0x60), with no hidden clear or copy; in the rain the sun is off (the sun's shadow masks are not drawn, and the 1024x1024 depth of that frame is another map); the small ambient light cube reads the three colors separately (in the infirmary it comes almost gray because of the game's data); the pictures of the infirmary and the pier do not change visibly with the level fixes (the bright boxes in the infirmary remain open).

### 19/11/2026 — The same fix for layer stacks (particle textures)
- What it is: the cube map fix (entry below) applies to every "rounded" texture with layers. Layer stacks with smaller levels and a number of layers that is not a power of two also keep, in all levels, the number rounded up (16 for a stack of 10), and the port counted the plain number: all the levels after the first were read from the wrong place.
- Which ones: in save 10 there are four stacks in the particle format (BC3), of 128x128 (two), 256x256 and 512x512. The port now warns in the log when it finds a texture of this kind (line "padded texture with levels...", only in the test runs where the textures go through the CPU).
- The proof, reading back the levels of the 512x512 stack (10 layers, 7 levels): before, the second level came out with garbage (distance of 37 to 255 from the first one reduced) and all the following ones black; after, in the layers with drawing in the color, distance of 2 to 10 in all levels (in the others the shape is in the transparency, which the tool does not compare).
- In the test pictures (rainy street corner and tunnel, same second, with and without the fix) there is no difference above the noise between two identical runs: these textures appear in effects seen from afar, which were not on screen. The visible gain remains to be checked while playing (smoke, sparks and rain in the distance).
- `--gpu_stack_pad=0` goes back to how it was.
- Checks: save 06, 685 of 685 vertex programs match the interpreter; 162 compute ones compared, 32 differ only in values that depend on rounding and 1 inconclusive; save 10, 904 of 904 and 101 compared with 21 only from rounding; no absurd number; Vulkan validation with 0 messages; 3,009 modules approved by `spirv-val`; flicker test `PASS` in all 3 runs (run alongside the remote desktop).

### 19/11/2026 — Smaller levels of the cube maps read from the wrong place (blown-out sky, washed-out fog, gray veil on the clothes)
- What the owner pointed out: white sky without the old build's clouds, washed-out fog and buildings, raindrops too bright. During the tests he himself noticed, in the tunnel, the character's pants and arms light gray before and right after ("bem melhor no teste de agora": much better in this test).
- The path to the cause (all measured in save 10, the rainy street corner):
  - the sky program is right: the raw sky has clouds with contrast (from 0.15 to 1.0);
  - the color of the materials is right (the buffer stores sRGB and the lighting program undoes the curve only once);
  - the ambient light is right: it comes from light probes read by the vertex programs, and the interpreter's math on the CPU matches what the card writes;
  - what was wrong was the reflection of rough surfaces: the wet asphalt reflected about 0.4% of the sky's light. With the ground (almost half the screen) too dark, the game's automatic exposure went up and blew out the sky, the fog and the raindrops.
- The cause: the game reads the reflection cube maps at a blurrier level the rougher the surface (level = 5 x (1 - gloss)). In "rounded" cube textures, the PS4 stores a number of faces rounded up to a power of two in ALL levels, the first one too (8 faces for one cube, 2,048 for the city's set of 256 reflection cubes). The port only counted this extra from the second level on: all the levels after the first were read from the wrong place (the second came out black, the others with garbage). Sharp reflections (puddle, level 0) came out right; blurred reflections (asphalt, fabric, skin) came out black or gray. The fact came from the old build's code (how it works out the number of layers and the size of each level).
- The proof, with the new tool that reads the levels back from the card and measures the distance of each one to the previous one reduced (0 to 255, brightness x8): in the cube the ground uses (number 228 of the set), distances of 30 to 229 before and 1 to 20 after; in a single cube (the general reflection), 3 to 255 before and 0.2 to 20 after. In the images, each level now becomes the reduced copy of the previous one.
- Result in the pictures (average color, 0 to 255), rainy street corner: sky from 227 to 217, beige wall from 120 to 101, background building from 115 to 100, asphalt from 25 to 40. In the old build (another camera): sky from 172 to 243, the same building 85, asphalt 74. It went in the right direction and did not get there: the sky still comes out brighter. In the tunnel: the pants from 75/56/47 to 65/39/27 (the gray veil is gone).
- `--gpu_cube_pad_first=0` goes back to the old layout.
- Tool: `--gpu_dump_texture=0x<endereço>` now reads back the levels of the chosen texture, of any type, at each upload (a texture the game fills little by little is uploaded several times), for six layers starting from `--gpu_dump_layer`, with `--gpu_dump_gain` to brighten dark high-range images.
- Checks: save 06, 662 of 662 vertex programs match the interpreter; 152 compute ones compared, 28 differ only in values that depend on rounding and 1 inconclusive; save 10, 895 of 895 and 106 compared with 19 only from rounding; Vulkan validation with 0 messages; 2,951 modules approved by `spirv-val`; flicker test `PASS` in all 3 runs (run alongside the remote desktop).
- Still open at the same corner: the sky brighter than in the old build and the asphalt less shiny; the raindrops are waiting for the owner's eye.

### 19/11/2026 — Black distant windows: the vertex programs now read textures (the fog on glass and effects)
- What the owner pointed out: "janelas, e névoa" (windows, and fog). At the rainy street corner, the windows of the most distant buildings appeared as black panels in the middle of the fog.
- How the game does it: the fog of opaque surfaces is a fullscreen stage (read in full today: a blend from 8% near to 90% far of the color of a sky map; nothing wrong in it). What is drawn afterwards (glass, signs, effects, particles: 263 draws in this frame) works out its own fog in the vertex program, reading two textures: the fog's sky map and a small mask image.
- The cause: the port handed over zero for every texture read done by a vertex program (23 of the saved vertex programs read textures; 241 of the 264 draws of this stage use one of them). The fog color of these draws came out black: the farther the glass, the blacker.
- The fix: the translator now translates the texture reads of the vertex programs (up to 4 textures and 8 samplers per program; the type of each texture goes into the translation, as in the pixel programs), and the draw now finds these textures, gives them a slot on the card and waits when they have not arrived yet.
- Result in the pictures from the same spot (save 10): with the fix, the windows of the building on the left and of the background building fade into the fog like the walls around them; with `--gpu_vertex_textures=0` the black panels come back.
- Speed: no measured difference (3,343 game frames in 60 s with the fix, 3,362 without). The first start after this change redoes the preparation of the compute programs once (about 2 and a half minutes), because the description of the textures for the card changed.
- Checks: save 06, 492 of 492 vertex programs match the interpreter (the check compares the positions, which do not depend on these reads); 124 compute ones compared, 28 differ only in values that depend on rounding; save 10, 896 of 896 and 84 compared with 17 only from rounding; no absurd number; Vulkan validation with 0 messages; 2,604 modules approved by `spirv-val`; flicker test `PASS` in all 3 runs.
- Still open at the same corner: the sky without the cloud contrast the old build shows.

### 19/11/2026 — Wet asphalt without reflection: the reflection map texture has several cubes and the port only saw the first
- What the owner showed: at the rainy street corner the ground came out almost black and matte; in the picture of the same spot on a PS4 (a video, which he sent today) the puddles reflect the bright sky.
- The cause: the game keeps the city's reflection maps (256×256 cubes) in a single texture, with several cubes one after another, and the lighting program picks the cube of each reflection box by number. The port treated every cube texture as a single cube (six faces): any box that did not use the first cube always read the same face of the first one. Measured at a point on the asphalt: the color read from the map was 0.002, against 0.06 for the sky.
- The fix, in two parts: (1) the texture's description now counts the cubes (the descriptor's depth field is the number of cubes minus one; six layers for each); (2) the game's program counts eight layers per cube (layer = 8 × cube + face) and the image has six, so the translator converts. Both facts were checked in the old build's shadPS4 code.
- Result measured on the ground at the corner (save 10, same frames in both runs): the average brightness went up from 9.3 to 15.9 (frames 3100 to 3400) and from 12.3 to 23.4 (frames 2200 to 2500). In the pictures, the asphalt shows the sky in the puddles and the wet shine; in the tunnel (save 06) the red car got the reflection on its bodywork.
- The conclusion of the entry below ("the parts that read the reflection maps never run") was wrong. The box loop always ran (2 boxes per piece of ground). The zeros came from the measuring tool: the lighting program writes at three points (the diffuse light at `0x10fdde0000`, the complete result at `0x10fcdf0000`, zeros in a shortcut), the capture only shows up in the writes that come after it, and I was reading the first image; one of the reads even came from a file from an earlier run.
- Regression test: the layer conversion is a small function (`Gcn::CubeArrayLayer`) checked during the build itself; `--gpu_cube_arrays=0` shows the defect again.
- Checks: save 06, 674 of 674 vertex programs match the interpreter; 154 compute ones compared, 27 differ only in values that depend on rounding, 1 inconclusive; save 10, 887 of 887 and 87 compared with 12 only from rounding; no absurd number; Vulkan validation with 0 messages in both runs; 2,942 modules approved by `spirv-val`; flicker test `PASS` in all 3 runs.
- Tools: `tools\shots.ps1` and `tools\flicker_test.ps1` got the `-Shared` switch, for the runs the owner allows with the card in use by something else (remote desktop, browser); an open game still blocks the run.
- Still open at the same corner: sky and fog too white, the building on the left washed out, windows.

### 19/11/2026 — Wet ground without reflection: the lighting program never reaches the reflection maps
- Turning off one stage of the frame at a time (36 runs): stage 30 is the one that wets the surfaces (without it the ground is dry and matte); no separate stage puts in the reflection. What has to put the reflection of the sky and the buildings on the wet asphalt is the compute program that lights the scene, from the game's reflection maps.
- Measured inside this program: the parts that read the three reflection maps never run in the port, at any point on the screen. The loop that goes through the reflection boxes is skipped entirely. The program's general guard passes; it remains to find why the box count (or the group's shared memory value the loop checks) arrives as zero. Nothing fixed yet.
- Tool: `--gpu_debug_int=1` (with `--gpu_debug_cs`) saves the captured registers as integers.

### 19/11/2026 — Rain splashes still bright: what is wrong is the dark ground
- The owner checked the rain in the old build, in the same save: it appears very faintly. In the port, after the particle fix, the streaks match, but small white dots still appear on the ground (the splashes), about ten every 12 frames.
- Measured in the rain program: the splashes read the right picture (pictures 123 to 126 of an album of 200, with a drawing, not white) and are worth 0.005 to 0.035 in the scene image. The ground around is worth 0.0027 and the sky 0.06. In other words: the splash is not strong; it is the asphalt that is too dark. In the old build the wet asphalt reflects the sky and the puddles are bright, and the splash disappears among them.
- Conclusion: the next defect to tackle is the reflection of the sky on the wet ground (the "black asphalt"), which is also what differs most from the old build's pictures, along with the sky and fog that are too white.
- Noted for this search: in the traced frame no stage draws the sun's shadow maps (2048×2048 stack) or the fullscreen shadow masks, and the compute programs only write two images (the scene's and a 512×512 one).
- Tool: `--gpu_debug_end=N` (with `--gpu_debug_ps` and `--gpu_debug_at`) saves, as a third value, register N at the end of the program.

### 19/11/2026 — Rain as white discs and smoke in bands: every particle read record 0 and picture 0
- What the owner showed: in the city, when the rain starts, drops like white discs on the ground and streaks that are too bright; in the tunnel, bright bands over Delsin's body.
- The cause: the particles' vertex program hands the pixel program, for each particle, two integers: which record it uses (transparency, cutout, which picture album) and which picture of the album. This data comes marked as "flat" (the same value over the whole quad, without interpolation). The PS4 register that describes this data (`SPI_PS_INPUT_CNTL`, value `0x427`) has a bit the port read as "use a fixed value instead"; this bit only means that when the data is not flat. Result: all of the game's particles that use this path read record 0 and picture 0, instead of their own.
- This morning's conclusion ("the discs are what the game asks for") was wrong: it correctly described what the port drew, but the port drew with the wrong particle's data.
- How it was found: measuring, inside the rain's pixel program, where each point checks the depth; the program's translation showed that the particle number was always zero; the draw trace showed the register's `0x427` value. The fact (with the "flat" bit, the parameter is read anyway) was checked in the old build's shadPS4 code.
- Result measured in the city (save 10, same frame): the particle points with opacity above 5% dropped from 12,146 to 577; the pictures read went from "always 0" to their own (78 to 80 and 122 to 126 in the measured frame). In the pictures, the white discs and the bright streaks are gone. In the tunnel (save 06), the wide orange bands over Delsin's face and body in the cut-scene are gone (thin embers remain on the jacket), and the wide gray swirl of the charged shot became small sparks in the hand.
- The fine rain now barely shows in a still picture (as in the old build). The owner still has to check while playing whether this is really how it should be.
- Regression test: the rule became a small function (`Gcn::PixelInputControl`) checked during the build itself (`0x427` has to give "parameter 7, flat"); with the old rule the build fails. `--gpu_flat_parameters=0` shows the defect again.
- Checks: 567 of 567 vertex programs match the interpreter; 239 compute ones compared, 47 differ only in values that depend on rounding; no absurd number; Vulkan validation with 0 messages; 1,424 modules approved by `spirv-val`; flicker test `PASS` in all 3 runs.
- Tools: the draw trace (`--gpu_trace_target`) shows the "pixel inputs" line (what feeds each attribute of the pixel program); `--gpu_debug_at` now also works with `--gpu_debug_ps`. Warning: while `--gpu_debug_ps` is on, the particles appear as opaque black shapes in the window (the "spheres" the owner photographed during the tests); it is the measurement, not a defect.

### 19/11/2026 — New textures unscrambled by the card (option, off) and the new order of work
- New option `--gpu_card_textures=1`: a new texture, instead of being put into row order by the processor (or by a helper, with the draw waiting), is unscrambled by the card itself, from the copy of the game's memory it keeps, in the same batch as the draw that asks for it. Nothing waits. The texture's pages are checked before the batch goes to the card, so the copy has what the game wrote.
- It applies to flat textures (also layered) of 4, 8 or 16 bytes per element, in rows or in 8×8 blocks; the others follow the earlier path.
- Checked in the city (save 10): 1,685 to 1,712 of the roughly 1,900 textures went through the card; Vulkan validation with 0 messages; the pictures with and without the option at the same second show the same textures; the textures re-sent because the game changed them stay at the same number (21,645 without the option, 21,846 with, in 105 s).
- It stays off by default. Still to do: measure whether it removes the late objects while walking, and run the flicker test with it on.
- The owner's request on 19/11, with screenshots of the rain before and after it starts: first get the whole image right, then optimize. The order of work becomes: the rain (the drops on the ground and the shine of the streaks), the fog and sky that are too white in the city, the windows, and the other open image defects.

### 19/11/2026 — Objects that appear late while walking: now it is the new textures
- Walking through the city (save 10, `--pad_walk=40`), new objects sometimes appear 1 to 3 frames late. Measured twice, with the same build:
  - in the first run after the build, hundreds of draws wait for the pipeline (the shadow maps of the new objects), because each new build redoes the cache;
  - in the second run, the same walk: only 5 draws waited for a pipeline in 2 minutes. The rest waited for new textures the game had just loaded and that a helper of the port was still unscrambling (the PS4 keeps textures in blocks): 85, 20, 11, 6 and 5 draws at different moments.
- The next step to remove this delay is to unscramble the textures faster (for example, on the card itself). The README was updated with this.

### 19/11/2026 — Long runs with the day's build: stable
- After the day's changes (per-draw state, the image table, the window scissor, the save windows, the controller held during them), two 10-minute runs, with one picture per minute and the card memory noted every 30 s:
  - city (save 10), Delsin walking and looking around all the time: 60 frames per second from start to end (3,575 to 3,605 frames per minute), the card memory going up from 6.0 to 6.7 GB while new parts of the city loaded and steady at 6,743 MB from minute 7 to 10;
  - tunnel with combat (save 06, the attacks pressed every 3 s): 60 frames per second, the card memory between 6,438 and 6,493 MB all the time.
- No error, no hang, no warning besides the known ones from startup (trophies, SSL). The pictures show the right scenes.

### 19/11/2026 — Why the pipeline changes: almost always it is another material
- In the city the card switches pipeline about 1,100 times per frame, and each switch costs the driver something. The idea was to merge pipelines that only differ in color blending or the write mask, leaving those parts to each draw (the "extended dynamic state 3" feature of newer cards).
- Measured before touching anything: the log's `pace, recording:` line now says what changed in each switch. In the city, of 1,107 switches per frame: 950 change both programs (another material), 115 only the pixel program, 13 only the vertex one, 4 only the formats, 0 only the blend or the mask, 25 others (the start of each batch). In the tunnel with combat: 572 switches, 543 because of programs, 1 only because of the blend.
- Conclusion: leaving the blend to each draw would not remove a single switch; the idea was dropped without writing the code. The switches come from the order of the game's own draws (one material after another), which the port cannot change.

### 19/11/2026 — Sweep of the game's menus with simulated buttons
- With `--pad_script` and pictures of the window (`tools\shots.ps1`), in save 10: the map (opened with OPTIONS) and the tabs switched with R2 (powers, Delsin's profile, map), the details of the map (big map with the satellite view) and of the powers (the power's demo video playing, the description, "LOCKED"), the options menu scrolled to the end, Save Game, Load Game and New Game.
- Everything drawn right after the day's fixes (the scissor of the lists). No new defect.
- New Game asks "save before starting a new game?". With No, the game starts the new game, and the automatic saves become its own: that is the game's own behavior, the same on the PS4. The port's backup copy (`local\user\savedata-backup`) keeps the earlier saves.

### 19/11/2026 — Review of the day's code: a held key no longer answers the save windows
- The day's new code went through an independent read-only review: four reviewers, one per area (save windows, controller, drawing and tools), and each finding checked by another one who tried to knock it down. The drawing (per-draw state, the image table, the window scissor) passed without findings.
- Serious finding, confirmed and fixed: holding Enter, the keyboard's automatic repeat answered the following windows without you seeing. The game opens the next question a few milliseconds after the previous one. So an Enter held after "save before loading?" picked the save in focus and confirmed "overwrite": you could lose a save's content. The controller was already protected (the button has to be pressed with the window open). Now the keyboard too: only a key pressed with the window open counts, and the arrows still repeat to move through the list. Proven with the key sent straight to the window: in the earlier code, an Enter from a held key answered "Yes" immediately; now it is ignored, and a new Enter answers.
- In the tests' no-window mode (`--save_dialog_window=0`), a list for deleting is now canceled (before it would delete the save in focus) and, for saving, the game goes to a new save when the list offers one.
- `tools\shots.ps1`: if the question window closes between the search and the picture, the script says so instead of announcing a picture it did not save.

### 19/11/2026 — Menus: the list no longer spills out of the panel, and the controller does not pass through the save window
- The options menu list (Options and Saves), when it scrolls, appeared over the "OPTIONS" title and below the panel's edge. Tracing the menu frame (now the trace shows all the scissors of each draw), the list's draws use the PS4's window scissor (from y 225 to 987 on the 1920x1080 screen, the list's area). The port only used the screen, generic and first-viewport scissors. Now it also uses the window one, with the window offset as the PS4 applies it (fact checked in the old build's code). The list stays inside the panel. `--gpu_window_scissor=0` goes back to the old way.
- While the port's save window was open, the buttons also reached the game: the "up" that picked the row in the window also moved the game's menu cursor up. Now, as on the PS4, the game sees the controller idle while the window is open, and only gets it back after all buttons are released (the X that confirmed does not reach the game).
- Tested: the menu scrolled to the end stays clipped in the panel; saving through the menu (Save Game, new save) keeps the game's cursor in place; city and tunnel with the same image as before; Vulkan validation with zero messages in the tunnel with combat; box test (`tools\flicker_test.ps1`) with PASS in all three runs.

### 19/11/2026 — Milestone 5: the load menu works, and the save windows ask you
- Before: choosing Load Game in the game's menu loaded nothing. The game asks through the system's save window (on the PS4, drawn by the console over the game), and the port answered OK right away without saying which save was chosen. The game stayed stuck in the menu.
- Now the port opens its own window over the game's:
  - the list of saves to load, to overwrite (with the "new save" row) or to delete, with the date and the text the game stored in each one (where the story is and the percentage), and the focus where the game asks (the newest save, for example);
  - the game's and the system's questions ("save before loading?", "overwrite this save?"), with Yes and No. Before it was always Yes, without you seeing.
- The window responds to the controller (up and down, X confirms, circle goes back), to the keyboard (arrows, Enter, Esc) and to the mouse. While it is open the game waits, as on the PS4. It only takes the keyboard if the game's window had it, so hands-free tests do not take the keyboard away from whatever you are using.
- Tested in save 10 with simulated buttons: Load Game, "save first?" Yes, choose where to save, "overwrite?" Yes, choose the save to load: the game loads the chosen save and goes back to the scene. Also with No (goes straight to the list) and Back (loads nothing).
- For hands-free tests: `--save_dialog_window=0` goes back to the immediate answers (now choosing the save the game puts the focus on); `--pad_script=40:options,43:triangle,46:down,49:cross` presses buttons at set seconds (250 ms, or the time given in `segundo:botão:ms`); and `tools\shots.ps1` also photographs the port's question window when it is open (`out\<nome>-<segundo>-question.png`).

### 19/11/2026 — Attempt: the card's commands on their own thread (undone)
- The idea: the port processes the card's commands inside the game's call (about 10 ms of the 13.3 ms frame in the city). On its own thread, the game would go on with its work meanwhile, as in the old build.
- What the game does each frame (read in the sampling stacks): it sends the compute work, waits for the card to finish everything and only then sends the drawing frame and the screen swap. Its own work on this thread is small (about 1.5 ms per frame), so that is all that could run alongside.
- Measured (city, save 10): 13.57 ms per frame, against 13.25 ms without its own thread. The look at the whole memory (once per frame, 2.1 to 2.8 ms, done by a helper while the game works) becomes something the new thread waits for, since it already has the next submission in the queue: from 0.2 to 1.7 ms per frame on the main path.
- Undone (the code was kept outside the repository). It is only worth it again if the look at the whole memory gets cheaper or moves somewhere else.

### 19/11/2026 — Finding the already drawn images faster
- For each texture of each draw (about 23 thousand per frame in the city), the port asks whether that address is an image the card itself drew. That list was in a sorted tree, and the order was never used. Now it is in a direct-access table, with the images of each address in the same order as before (the search result does not change).
- Still city (save 10, three runs): from 13.3 to 13.6 ms per frame (average 13.44) to 13.2 to 13.3 ms (average 13.25; 75 frames per second). The "images" part of the draw time dropped from 0.4 to 0.2 ms per frame, and the port's time inside the frame, from 10.3 to 10.0 ms.
- Checked: Vulkan validation with zero messages in the tunnel with combat (85 s) and the box test with PASS in all three runs.

### 19/11/2026 — Fewer state commands per draw
- In the city, each frame the port records about 4,700 draws. When a draw changes anything in the state (depth test, stencil mask, reference and operations, hidden faces, depth bias, blend colors), the port sent the 20 commands of this state to the driver again, even if only one had changed. This happened about 560 times per frame: about 11,300 commands.
- Now it keeps what it has already sent and only sends what changed: about 1,600 commands per frame.
- Still city (save 10, three runs of each): from 13.7 to 13.9 ms per frame to 13.3 to 13.6 ms (average from 13.8 to 13.4 ms; from 72 to 74 frames per second). The time to record the commands dropped from 1.4 to 1.2 ms per frame. The tunnel with combat does not change (12.44 ms), because there the limit is the card.
- The log's pace report got a new line (`pace, recording:`) with the draws recorded per frame, how many times the state changed, how many commands that cost and how many pipeline switches there were (1,100 per frame in the city).
- Checked: Vulkan validation with zero messages in the city, the box test (`tools\flicker_test.ps1`) with PASS in all three runs and the tunnel image normal.

### 19/11/2026 — The raindrops as white discs: it is what the game asks for (and a new trace)
- In the city (save 10), the round little white dots on the wet ground and the streaks of the falling rain come from the same particle program. Following what it reads:
  - while it runs, the game builds an album of 180 pictures of 64×64 (with the smaller sizes of each one), copying each picture from an effect image, and redoes about 120 pictures per second;
  - the whole rain (streaks and splashes) uses picture 1 of this album, copied from an image that has a single point, white;
  - the particle's own program cuts each one into a soft circle. A white point cut into a circle is exactly what the game asks for the splashes; stretched, it becomes the rain streak.
- How it was proven: reading only this one-point image as zero (`--gpu_zero_texture=10dfd25f00`), the discs and the streaks disappear; reading the other three textures the program uses as zero, nothing changes. The discs change place from one second to the next (the drop simulation is running).
- The old build, at the same corner, shows neither the discs nor the streaks: there the rain does not appear. Most likely it is a defect of the old build (the one-point image is of a rare type, one-dimensional and compressed), but without a PS4 image with rain in this place it cannot be proven. The port stays as it is.
- Attempts that changed nothing and were undone: letting the album also be read through the smaller sizes the game draws (it worked, but the image stayed the same) and accepting more than 64 layers per image.
- Tools:
  - `--gpu_trace_target=<endereço>` without `--gpu_trace` records the draws into that image in every frame (before, only in one chosen frame, and the album's building falls in a different frame on each run);
  - `--gpu_trace_target_to=<endereço>` extends the record up to that address (the other layers and sizes of the image);
  - each recorded draw shows the target image (address, format, layer, the program's output format);
  - `tools\gcndis.py` shows the constant of the `v_madak_f32`/`v_madmk_f32` instructions and the target of the comparisons.

### 19/11/2026 — Correction: the city measurements vary by half a millisecond from one run to another
- The same version of the port, run three times in the city (save 10, standing still), gave 13.41, 13.85 and 13.91 ms per frame. The traffic, the people and the rain never repeat the same way, so the work of each run changes a little.
- So the gain noted for the small copies by the card in the city (from 13.87 to 13.41 ms) is not proven: it may largely be this variation. What repeated in every run was the end of the full waits for copies and the card working a little less (from 9.22 to 8.96–9.12 ms per frame). In the tunnel with combat the variation is smaller (12.40 and 12.38 ms in two runs).
- Also tested and undone: waiting only for the batch that writes the buffer, instead of everything on its way, when the game writes one of its pages. The city gave 13.81 ms, within the same range, and the tunnel had a 42 ms frame. With no proven gain, and since it touches a delicate part, the change did not go in.
- From here on, each comparison in the city uses at least three runs of each version.

### 19/11/2026 — The waits for the card inside the look at memory, counted
- Every 50 frames, the log now counts the full waits for the card that happen inside the look at memory. They are of two kinds: a page the game wrote falls inside a buffer that a batch on its way writes; or there is no room to prepare the pages.
- In the city (save 10) there were 6 to 12 waits every 50 frames, all of the first kind, and none for lack of room. Each one waits for everything the card still has, about 2 ms, and on average that comes to about 0.46 ms per frame.
- This wait exists because, if the port took the page right away, its old bytes would overwrite, in the card's copy, what the batch itself wrote. The next step is to wait only for the batch that writes that buffer, and not for all of them.

### 19/11/2026 — Small copies by the card, with the barriers grouped
- In the city, the game asks for about 150 copies of 4 bytes per frame: the counts of each particle system, copied into a table. The port did these copies on the processor, and sometimes had to wait for the card to finish everything first.
- First attempt: moving the small copies (up to 4 KiB) between parts of the game's memory to the card itself, as already happened with the small zero-fills. The waits disappeared, but the frame did not change (city 13.87 to 13.82 ms), because each copy done by the card came surrounded by two full barriers, which make the card stop everything. This attempt was undone.
- Now consecutive copies share the barriers: one at the start of the sequence and another before the next draw, the next compute program, the particle expansion or the end of the batch. In the middle of the sequence a barrier only goes in when a copy reads or writes bytes that an earlier one wrote.
- With both things together (`--gpu_card_fills=0` puts everything back the old way):
  - city (save 10, standing still): the frame went from 13.87 to 13.41 ms (from 72 to 75 frames per second). The card also got faster (9.22 to 8.96 ms), because it stopped halting at each copy, and the slowest frame dropped from 20 to 18 ms;
  - tunnel with combat: the frame went from 12.60 to 12.40 ms (81 frames per second).
- Checked:
  - box test (`tools\flicker_test.ps1`) with PASS in all three runs;
  - Vulkan validation with zero messages in the tunnel with combat (85 s) and in the city (60 s);
  - no freeze.

### 19/11/2026 — The cause of the freeze found and fixed: "hot" memory written in the middle of a call
- **The defect:** the "hot" parts of memory (written in the last frames) were looked at only once, at the start of each game call, and never went into the list of what each batch asks for. If another game thread wrote into one of them between two batches of the same call, the card read the old version until the next call. That is what happened with the particle data of an attack effect: with narrower questions (`--gpu_sync_gap=2`), the effect's new programs read old data and the card hung. With the default (16), the wide questions went over these parts by chance.
- **The fix:** the hot parts that a batch's programs point to now also go into the batch's list. `--gpu_ask_hot=0` goes back to the old way.
- **Regression test:** tunnel with combat (save 06, `--pad_attack_every=3`) with `--gpu_sync_gap=2`. Before the fix, the game froze in all 4 runs, around second 37. After it, the runs went to the end.
- **What was dropped along the way:** reading more of each table and asking at each batch only about the cold parts. With that alone the game still froze.
- **Cost:** none in the tunnel (12.60 ms per frame, against 12.58). In the city, 0.17 ms per frame (13.87 against 13.70).
- With the fix, narrow or wide questions give the same result. The default stays 16.
- **Checked:**
  - box test (`tools\flicker_test.ps1`) with PASS in all three runs;
  - Vulkan validation with zero messages in 85 s of tunnel with combat, without the card being reset.

### 19/11/2026 — Hang report, and the freeze with narrow questions investigated
- When the image stops for 10 s, the log already said where each game thread was. Now it also says:
  - whether the card finished everything it received;
  - how many batches are on their way and how many "the card got here" writes are waiting for it;
  - what is in the first batch the card did not finish: the compute programs, with the groups or with the counts read from memory, and the first draws.
- This report explained the freeze found earlier with `--gpu_sync_gap=2` (tunnel with combat, around second 37). The card got stuck: after 10 s it still had not finished the 15 batches it received. In one of the runs, Windows reset the card (`VK_ERROR_DEVICE_LOST` at second 38.9). The hang starts together with 16 new particle programs, from an attack effect.
- A new audit, `--gpu_sync_gap_audit=1`, used together with a `--gpu_sync_gap` smaller than 16, records the pages written in the gaps that only a question of 16 would cover (without clearing their mark). Right before the hang it found 2 pages in `0x1070040000..0x1070140000` and, before that, in `0x106e2c0000..0x106e440000`. The programs of this effect get buffer descriptors exactly there (`0x106e2f9300`, `0x10700b4b00`), in tables the port already reads.
- Two hypotheses tested and dropped (in both, the game froze the same way):
  - reading more of each table (`--gpu_touch_table_words=256`, against 64);
  - asking about the memory parts at each batch, and not once per game call (`--gpu_ask_every_batch=1`).
- The exact cause is still open. With the default values (16) the game does not freeze; a check run in the tunnel with combat went to the end at 12.1 ms per frame.

### 19/11/2026 — The questions about written memory, measured (and a warning)
- The log line about finding the written pages now says how many questions to Windows the port's thread made per frame and how many pages they covered. In the city (save 10): 441 questions per frame, covering about 375 thousand pages (1.5 GB of addresses).
- Two new test options, with the usual values as default:
  - `--gpu_sync_heat=N` (default 60): for how many frames a written piece of memory stays "hot" and is looked at on every game call;
  - `--gpu_sync_gap=N` (default 16): how many 256 KiB pieces with nothing asked for a question can cross to join two parts that were asked for.
- Measured in the city: with `--gpu_sync_heat=4` or `12`, nothing changed in the frame. With `--gpu_sync_gap=2` there were 585 questions over 273 thousand pages, and the frame got 0.14 ms shorter.
- **Warning:** in the tunnel with combat, with `--gpu_sync_gap=2`, the game froze twice at the same point (frame ~2,849, second ~37), stuck in the loop where it waits for the card to finish. With 16 the same run goes to the end. So there is data the game writes and the card reads in the same frame, reached through an address inside other data, that today only arrives in time because the wide questions also go over it. The default stays 16. Finding out which data this is was left for later: the audit (`--gpu_sync_whole_always=1`) makes the game too slow to reach that point in 50 s.
- Also measured: bigger batch pieces (`--gpu_piece_draws=512` or `1024`) did not help in the city (13.81 and 14.21 ms, against 13.70 with 256): the card starts later and the game waits more at the end of the frame.

### 19/11/2026 — The time of each compute program on the card
- New test option: `--gpu_program_times=1`, together with `--gpu_times=1`. The port reads the card's clock right before and right after each compute program, and every 10 s the log lists the 20 programs that cost the most: time per frame, how many times they ran and how much each run costs. Since reading the clock makes each program wait for the earlier ones, the time is that of each program alone.
- Measured in the tunnel with combat (4.0 ms of compute per frame, 675 programs run per frame):
  - the lighting (`CE1675E0`): 2.56 ms in a single run;
  - `C73C37C1`: 0.52 ms (2.7 runs of 195 µs);
  - `64AD2129`: 0.32 ms in one run (a fullscreen filter);
  - the 509 small programs (`5B1E2375`) add up to only 0.23 ms (0.5 µs each).
  - So the cost at the start of the frame does not come from the hundreds of small programs, but from three heavy programs.
- The translated code of the lighting was looked at: 1,423 PS4 instructions become about 70 thousand SPIR-V numbers. Each instruction becomes the math plus a choice that keeps the old value in the lanes that are off. There are no indexed variables or anything out of the ordinary. Finding where the card loses time there needs NVIDIA's shader profiler (Nsight Graphics, which is installed). It was tried from the command line and stood still without any message, even with a trivial program: it must be waiting for some confirmation on screen (license, Windows firewall).

### 19/11/2026 — Textures: only check for changes in the ones that are in written memory
- To know whether the game changed a texture, the port read 64 points of its bytes once per frame, for each texture used. In the city that was about 1,650 reads per frame (0.7 ms), and only about 8 found a change.
- Now the port notes, for each 256 KiB piece of the game's memory, the frame of the last known write there. This includes the pages the looks at memory find written and what the card writes back into the game's memory; the latter count as written two frames ahead, because the bytes arrive by the end of the next frame. A texture whose memory nobody has written since the last check is not read again.
- The difference: a first write into a quiet part, done in the middle of a frame, is only seen by the look at memory at the end of that frame. In that case the texture is sent again one frame later. Textures the game changes all the time (videos, some small animated textures) are still checked every frame.
- `--gpu_quiet_textures=0` goes back to the old way.
- Every 600 frames the log says how many checks were made, how many found a change and how many were saved. In the city:
  - checks: from 1,650 to 16 per frame;
  - changes found: the same (from 4,604 to 4,620 every 600 frames, against 4,616 to 4,640 before).
- Measured:
  - still city (save 10, 4,600 to 4,800 draws): the frame went from 14.4 to 13.7 ms (from 70 to 73 frames per second), and the port's time from 11.3 to 10.4 ms;
  - tunnel with combat: the frame went from 12.85 to 12.55 ms (80 frames per second). There the limit is now the card (10.2 ms per frame).
- Also measured and dropped: keeping the blocks of 16 registers already scanned for addresses, and skipping the memory of small buffers in this scan (the scan costs 1.2 ms per frame in the city). Neither of them gained anything.
- Checked: box test (`tools\flicker_test.ps1`) with PASS in all three runs.

### 19/11/2026 — The small zero-fills the game asks of the card: done by the card, without cutting batches
- After the previous change, what cut batches the most in combat were 36 requests per frame for the card to zero 256 bytes of the game's memory, one before each particle system. The port did these zero-fills on the processor, and before each one it sent the batch, so that the earlier draws would still see the old bytes.
- Now a small zero-fill (up to 4 KiB) goes to the card, in the order of the commands, as was already done with the particle counter copies. The card writes the zeros into its copy and into the game's pages when it reaches that point, as on the PS4.
- This brought a new wait: when the game writes something else on the same page, the port waited for the card to finish the zero-fill before taking the page (1.3 ms per frame). Now it takes the page without the bytes the card is still going to write. The end result is the same as before with the wait, without the wait.
- `--gpu_card_fills=0` goes back to the old way in both parts.
- Measured in the tunnel with combat:
  - batches per frame: from 67 to 31;
  - frame: from 13.6 to 12.85 ms (from 73 to 78 frames per second);
  - port's time: from 10.9 to 10.0 ms per frame;
  - card's work: 10.0–10.1 ms per frame (no change).
  - The port and the card now take almost the same time per frame: from here on the gains have to come from both sides.
- Adding up today's steps, in the same stretch of combat the frame went from 14.2–15.7 ms to 12.85 ms.
- Checked:
  - box test (`tools\flicker_test.ps1`) with PASS in all three runs;
  - Vulkan validation with zero messages in 85 s of tunnel with combat;
  - images of the charged shot (sparks and fire) and of the smoke with no defect in sight.

### 19/11/2026 — Fewer batches per frame: the "end of stage" marks wait for the next batch
- The game puts marks in the commands that say "the card got this far": a value written to memory when the card finishes a stage (end of drawing, end of the programs), and sometimes a notice to the system. Until now, each such mark cut the batch on the spot: the port sent the card what it had recorded, along with the memory those draws read, and only then wrote the mark. In the tunnel combat this gave 27 extra batches per frame, many with a single draw.
- Now the mark waits for the next batch that goes to the card for any reason, the end of the game's submission or the frame swap. Only after that batch carries the memory the draws read does the game see the mark, so it still cannot reuse a buffer too early. On the PS4 the card itself can only read back such a mark after a wait; that is why the draws that come after it see no difference.
- These still cut the batch, as before:
  - the small data writes (WRITE_DATA), which a following draw may read;
  - the copies;
  - the marks that write the card's clock, because their value is the moment of the write.
- `--gpu_hold_marks=0` goes back to the old way.
- Measured in the tunnel with combat, in the same build, turning the option on and off:
  - batches per frame: from 89 to 67;
  - frame: from 14.2 to 13.6 ms (from 70 to 73 frames per second);
  - port's time: from 11.5 to 10.9 ms per frame.
  - What still cuts batches: 36 memory copies (DMA_DATA) per frame.
- The log's batch list (`--gpu_times=1`) now says which command cut each batch ("by DMA_DATA" and so on).
- Fix to the previous change (the look at the whole memory running alongside the game): the Vulkan validation, in a run with combat, found copies to the card with the same page twice in the same command. It was a page found by the whole look and again by the batch's look, because the game wrote it again in between, and that gave 10 messages. Now the copy list is always sorted and merged. The next run gave zero messages.
- Checked:
  - box test (`tools\flicker_test.ps1`) with PASS in all three runs;
  - Vulkan validation with zero messages in 85 s of tunnel with combat;
  - images of the combat with no defect in sight.

### 19/11/2026 — The readable-memory check of each resource became almost free
- Before reading a resource (texture, buffer, table), the port checks whether that address belongs to a part of the game's memory that really exists. This happens about 12 thousand times per frame, and each time it locked the list of the game's memory parts and searched in it.
- Now each thread remembers the last parts it found. They stay valid until the game maps, cuts or releases some part; then everything is searched again.
- Measured in the tunnel with combat (`--cpu_samples`): reading the resources dropped from 0.60 to 0.29 ms per frame, and the port's time handling the commands from 11.7 to 11.3 ms. The frame barely changed (14.27 to 14.20 ms), because the game waits for the card to finish everything each frame.
- What the same measurement showed for the next step: the frame goes out in 87 batches to the card, many with a single draw. At each mark the game puts in the commands ("the card got this far"), the port sends what it recorded, with the memory those draws read. Sending the batches and looking at memory together cost about 3.4 ms per frame.
- Checked:
  - run with the translator check and the Vulkan validation in save 06: the 692 vertex programs match the interpreter;
  - of the 205 compute programs, 38 differ only in rounding, and there was no warning of an absurd number;
  - zero validation messages;
  - `spirv-val` with no error on the 1,650 programs generated.

### 19/11/2026 — A tool that shows where the port spends its time, and the look at memory out of the frame's path
- First, a comparison with the build from before today (`61df2bb`), in the same tunnel-with-combat run: at the same point of the game (about 3,600 images drawn per frame), the port's thread used 9.6–10.1 ms of processor per frame in the old build and 9.4–9.6 ms in the current one. Today's changes did not make the port slower. The 10.7 ms seen before were from a heavier stretch (4,800 draws per frame), which the current build reaches earlier because it starts faster. The cost grows with the number of draws: about 2 microseconds of processor per draw (640 draws: 3.3 ms; 3,600: 9.5 ms; 4,800: 10.7 ms).
- New test tool: `--cpu_samples=1000 --cpu_samples_at=50`. From second 50, it looks a thousand times per second at where the thread that reads the game's commands is. At the end of the run, it writes in the log the functions where the thread was most often (its own time and the time counting everything it called, in ms per frame) and the places in the game's code where it was most often, with who called them. The full stacks go to `local\captures\cpu-samples.txt`. Windows' own profiler needs administrator rights; this tool does not.
- What the tool found: the "look at the whole memory" (asking Windows which pages, of the game's 3.6 GB of memory, were written since the previous frame; it takes 2.1 to 2.8 ms) was supposed to run on a helper thread while the game prepares the next frame. But since 18/11, when the end of the frame stopped waiting for the card, it started right before the frame's last batch, and that batch waited for it right away: 1.9 ms stopped every frame. A separate test showed that splitting this question across several threads does not help, because Windows answers one at a time (with 1, 2, 4 or 8 threads, always 2.1 to 2.8 ms).
- Now it starts after the last batch and runs while the image goes to the window and the game prepares the next frame. Measured in the tunnel with combat (save 06, `--vblank_hz=240`): the wait for it dropped from 1.8–2.0 to 0.4–0.6 ms per frame, the port's time per frame dropped by 1.2 to 1.4 ms, and the frame got 0.3 to 1.0 ms shorter (in the heaviest stretch, from 14.9–15.7 to 14.0–14.5 ms). In the city (save 10, standing still, about 4,700 draws per frame), against the old build: the frame went from 15.3–16.1 to 14.8–15.1 ms.
- Why the frame did not drop by all that the port saved: after handing over the frame, the game waits for the card to finish everything that was sent. It is a loop that rereads a counter written by the card, with 50-microsecond pauses; the tool found this loop in the game's code. Since the port now gives control back earlier, part of the gain became waiting for the card. From here on, each millisecond less in the port becomes almost a millisecond less in the frame, as long as the card keeps up.
- Where the time goes today in combat (14.3 ms per frame):
  - 11.7 ms with the port handling the game's commands:
    - draws: 6.2 ms, of which 3.0 choosing the pixel programs;
    - looking at memory: 2.4 ms, half of it inside Windows itself;
    - compute programs: 1.9 ms;
    - card driver: about 3 ms.
  - 1.3 ms with the game waiting for the card.
  - 1 ms with the game working.
- Checked: box test (`tools\flicker_test.ps1`) with PASS in all three runs.

### 19/11/2026 — Vertex program translations kept too: the scene appears whole at once
- The vertex program translations were missing, and they still made about 4,300 draws wait during the city load. Now they are also kept in `local\cache\<nome>\translations`, with a name that combines the program's code, the code of the routine it calls to read the vertices (up to its return), the formats of the data it reads and the mark of the port's executable.
- Measured in the city (save 10), two runs in a row: in the second, during the load window, 1 draw waited for a vertex program (there were 4,347), none for a pixel program (there were 3,090), none for a texture and none for a pipeline; 893 vertex translations, 948 pixel ones and 976 pipelines came from what the earlier run kept. From the second time on, the scene appears whole at once.
- With `--translator_check=1` or `--shader_dump=1` the vertex programs are always translated again (the check needs the translation done on the spot).
- Checked: run in save 06 with the Vulkan validation layer using the kept translations (zero messages); box test (`tools\flicker_test.ps1`) with PASS.

### 19/11/2026 — Pixel program translations kept between runs
- Even with the pipelines kept, the first time in each run the draws still waited for the translation of their programs (in the city load, about 3 thousand draws waiting for pixel programs). Now each translated pixel program is kept in `local\cache\<nome>\translations`, with a name that combines the program's code, all the state the translation depends on and a mark of the port's own executable (size and date): any new version of the port translates everything again once, and never uses a translation from another version.
- Measured in the city (save 10), two runs in a row: in the second, 952 of the 953 pixel translations came from what was kept and no draw waited for a pixel program (there were 3,061); the pipelines also came out almost all ready (974 kept ones used, 3 made on the spot). What still waits, the first time in each run, are the vertex program translations and the textures: the vertex ones are the next step.
- The final record of each run (the `GPU view:` line) now also says how many pixel translations and how many pipelines came from what the earlier runs kept.
- Checked: run in save 06 with the Vulkan validation layer (zero messages) and the vertex programs matching the interpreter, already using the kept translations; box test (`tools\flicker_test.ps1`) with PASS.

### 19/11/2026 — Graphics pipelines kept from one run to the next
- Until now, each graphics pipeline (the combination of a draw's two programs with its state) was built by the driver the first time it appeared in each run; meanwhile, the draw was left out for one or more frames. In a 50 s run in the city, 3,294 draws waited for a pipeline (more than 3 thousand of them on an image the game does not draw again in the next frame, that is, something that shows up late), and the load stood still for 0.7 s building pipelines.
- Now each built pipeline is kept in `local\cache\<nome>\graphics`: a small record with the state and the names of the two already translated programs, and each program only once (several pipelines use the same one). On the next start, the helpers build all these pipelines while the game loads, without jumping ahead of any more urgent work, and the draw that asks for one of them finds it ready. The names come from the content itself: if the translator changes, the content changes and the old record simply stops being used.
- Measured in the city (save 10), two runs in a row: in the second, 975 of the 977 kept pipelines came out ready at startup, the draws that waited for a pipeline dropped from 3,294 to 11, and the load no longer stood still waiting for pipelines. What still makes draws wait the first time in each run is the translation of the programs (about 4,400 vertex and 3,700 pixel during the load) and the textures: keeping the translations too is the next step.
- Checked: run with the Vulkan validation layer in save 06 (zero messages) with the vertex programs matching the interpreter; box test (`tools\flicker_test.ps1`) with PASS.

### 19/11/2026 — New instructions in the translator, and what is still refused
- Group shared memory: `ds_write2_b64` and `ds_read2_b64` (two 64-bit values at once, each at the address plus its own offset, counted in 8 bytes) and the `st64` forms (offset 64 times bigger), also for 32-bit values.
- Exact division on the graphics processor, in three steps: `v_div_scale_f32` (prepares the scale), `v_div_fmas_f32` (multiply-add that would undo the scale) and `v_div_fixup_f32` (checks the special cases and hands over the quotient). For numbers in the normal range the scale is not used, so the port passes the value straight through, does the plain multiply-add and hands over the division of the numerator by the denominator, which already handles zero, infinity and "not a number".
- What is still refused in the census of the whole game (5 programs, none in the tested scenes): four compute programs were written in the encoding of the next generation of cards (an operand that takes an extra word, and that word showed up as an unknown instruction); the port emulates the regular PS4, which does not run these programs. And one pixel program builds a list with a global counter and writes the data into a buffer, which the translator does not do in pixel programs yet; allowing just the counter would leave whoever reads the list reading data that does not exist, so it is left out on purpose.
- Checked: two new tests in the interpreter's unit test (they fail without the change and pass with it; 0 failures in total); census with 4 compute programs refused instead of 6, all because of the next-generation encoding; standard run in save 06 with the vertex programs matching the interpreter, zero messages from the validation layer and the new modules approved by `spirv-val`; box test (`tools\flicker_test.ps1`) with PASS.

### 19/11/2026 — Infirmary: where the light on the boxes comes from, and new test tools
- Following the tone measurement (the cardboard boxes on the right of the infirmary come out brighter and whiter than in the old build): all the light that reaches them comes from a small ambient light cube (8x8 points per face, in 16-bit numbers) that the game itself works out and writes to memory once after loading. Read as zero, the box's light drops to almost nothing; the other light textures change nothing there.
- What was checked and is right in the port: the cube reaches the card whole (the 3,072 bytes, re-sent when the game writes it); the six faces the game writes are all a neutral gray (averages of 0.03 to 0.21); at the box's point, the light program uses the direction of the box's side face, picks the right face of the cube and reads 0.079 there (gray). The cube read (face and position) follows the PS4 convention, and the old build's shadPS4 reads it the same way.
- In other words: the difference from the old build does not come from the cube, and the cause is still open. Since the old build is not the PS4, a reliable reference is missing: the infirmary picture the owner sent agrees with the old build, but it is not known whether it came from a PS4 video or from the old build itself. Until then, nothing was changed in the light.
- New test tools (off by default, in the README): `--gpu_zero_texture`, `--gpu_dump_texture` and `--gpu_debug_cs` with `--gpu_debug_at` and `--gpu_debug_reg` (the same way of seeing internal values as `--gpu_debug_ps`, now also for compute programs).
- Checked (they are changes in the translator, even if they only act with the options on): standard run in save 06 with the vertex programs matching the interpreter, zero messages from the validation layer and the new modules approved by `spirv-val`; box test (`tools\flicker_test.ps1`) with PASS.

### 19/11/2026 — Measurements: yellow flash of the load and the image tone against the old build
- Yellow flash at the end of the load (report of 19/11): it did not happen again in today's build. The average color of each frame shown, recorded from the start to the end of the load (`--gpu_watch` on the whole screen): in the city (save 10) the first frames of the scene are neutral gray, only with the brightness adjusting; most likely the flash was the same particle defect fixed today (a particle with an absurd brightness becomes a flash for an instant). In the tunnel (save 06) something else appears: when the scene shows up, a strong red light on the left pillar goes out by itself in about 20 frames (a third of a second). It is not yet known whether it is the game's or the port's; it is left to compare with the old build.
- Image tone: pictures of the port in the infirmary (save 01) and on the pier (save 03) 95 s after opening, compared with the no-DLSS pictures the old build's own test took at the same moment. The overall tone is the same: the X-ray panel, the bed sheet and the infirmary floor come out with almost the same color in the port, in the old build and in the owner's reference picture (the bed sheet, for example, 69/51/56 in the port and 70/51/56 in the old one). The difference is local: the cardboard boxes on the right, lit by the lamp, come out almost white in the port (241/211/165) and orange in the old build (196/123/64) and in the owner's picture (192/110/51); the top box comes out 2.5 to 9 times brighter per channel, and the extra light is whiter. On the pier, the port comes out a little darker in the darkest parts and the same in the rest. Next step: find, in the game's light calculation, what light reaches the boxes.

### 19/11/2026 — Black screen, not red, while the game opens
- What the owner saw (report of 19/11, with a capture): every time the port opened, the window was entirely red for 1 to 2 s, with the title "tela de teste" (test screen), and only then did the opening go on. It looked like an error.
- The cause: before the game handed over the first frame, the window showed a test color that cycled with the game's frame counter (a leftover from the first milestones, to see if the game was alive); at frame 0 this color is exactly the red of the capture.
- Now the window stays black until the game's first frame, and the title says "carregando" (loading) (the frame counter stays in the title, which is enough to see whether the game is alive).
- Checked with `tools\shots.ps1 -From 1 -Every 1` in save 06: the images of seconds 1 to 3 are black (average 0, 0, 0) and the title at second 1 is "carregando"; then come the game's own screens.

### 19/11/2026 — The flash of the charged shot and the orange bands of the smoke: one instruction read wrong
- What the owner saw (reports of 18/11 and 19/11): the charged smoke shot (R2) became a white flash that took over the middle of the screen, with black spots inside; and in the tunnel cut-scene the smoke Delsin gives off came out as wide, bright orange bands, where the reference shows dark, subtle smoke.
- The cause: on the PS4's graphics processor, the instruction that reads constants (`s_load` and `s_buffer_load`, SMRD family) can carry, right after it, a 32-bit number that says where to read from. The shader translator, the interpreter that checks the translator and the `tools\gcndis.py` tool did not know this form: they took the number as if it were a register, read the constant from the wrong place and even ran the number itself as if it were an instruction. The game's particle programs use this form to read the intensity curves; with the wrong curve, the brightness math (2 raised to a value from the curve) gave up to 10^17. Some smoke particles came out with this color, the game's blur spread the points and the glow (bloom) became the flash. In the whole game, about 850 places in compute programs use this form.
- Why the check did not catch it: the interpreter got it wrong the same way as the translator, so the two agreed. Now the compute program check also warns when a program writes an absurd number, even if the two agree.
- How it was found, step by step: removing draws until the flash disappeared (it was a single draw, the smoke particles'); measuring, with a new tool, the values the smoke's pixel program receives (the emission color reached 5 x 10^17); following this value to the simulation program that writes it; reading that program. The shadPS4 code (old build) confirmed the fact: in this form the number is the offset, counted in 4-byte words.
- Result in the tunnel (save 06) with R2 held: the scene image, which had more than 13 thousand points above 1,000, now has none above 100; in place of the flash the fire and smoke effect around Delsin appears. In the cut-scene, the wide bands are gone: the jacket and the face show up, with a flame and sparks.
- New test tools (off by default, in the README): `--gpu_trace_target`, `--gpu_skip_ps`, `--gpu_debug_ps` with `--gpu_debug_attr` or `--gpu_debug_reg`, and the compute programs' address table in `--gpu_trace_buffers`.
- Checked: new test in the interpreter's unit test (fails without the fix, passes with it; 0 failures in total); census of the whole game with no new refusal (the same 6); standard run in save 06 with 685 of 685 vertex programs matching the interpreter, 210 compute ones compared (162 match, 48 differ only in values that depend on rounding), no absurd number, zero messages from the validation layer and 1,641 modules approved by `spirv-val`; box test (`tools\flicker_test.ps1`) with PASS in all three runs.

### 19/11/2026 — Reading the neighboring pixel in the translator, and the charged shot in the tests
- The shader translator now understands `ds_swizzle_b32` in pixel programs. On the PS4's card, pixels are painted in 2x2 groups, and this instruction lets a pixel read a value from its neighbor in the group (that is how smooth effects, like smoke and blur, measure how much a value changes from one pixel to the next). In Vulkan there is no direct read of the neighbor inside a pixel program; the neighbor's value is built from the card's derivatives (the difference between the pixels of the group), which gives the same number down to the last or second-to-last bit. With this, 10 of the 11 pixel programs the census showed as refused are now translated; in the whole game 6 refused ones are left (1 pixel, 5 compute).
- New test options, for the owner's report about the charged shot: `--pad_r2_every=10` holds R2 by itself every 10 s, for `--pad_r2_ms=4000` milliseconds (default 3000). In the tunnel (save 06) the defect appears in every run: during each held R2 the middle of the image goes entirely white (average 255 of 255 in the observed area, against about 88 outside it).
- What is already known about the flash (cause not proven yet): at the end of the frame, the scene image (before the glow and the final tone) has about 9,200 pixels above 1,000, many at the highest value the format holds (65,504); the game's glow (bloom) spreads these pixels across the screen. They are in the top-left corner, inside a 1024x1024 square, and every frame has square stages of this size (shadow maps, which should only write depth) that the port records with the scene image as the color target. The suspicion is that the port is painting color from stages that on the PS4 do not write color. That is the next step.
- In the tunnel cut-scene (around 38-40 s of save 06), a single smoke particle draw brightens the scene more than ten times at the measured point. Its vertex program reads two textures, and the translator today gives zero for texture reads in vertex programs; left for after the flash.
- Checked: the new program passes `spirv-val`; standard run in save 06 with 700 of 700 vertex programs matching the interpreter, 223 compute ones compared (186 match, 37 differ only in values that depend on rounding), zero messages from the validation layer and 1,689 modules approved by `spirv-val`; box test (`tools\flicker_test.ps1`) with PASS in all three runs.

### 19/11/2026 — Captures in the test runs, and the city street corner checked
- New tool, `tools\shots.ps1`: it runs a test save and keeps images of what the port's window shows, at chosen seconds (`-At 30,50,66`) or every so many seconds (`-From 20 -Every 5`), in `out\<nome>-<segundo>.png`. Reason (the owner's remark): the combat runs only measured stutters and did not keep images, so an image defect went unseen. The image is requested from the port's window itself; nothing else on the screen gets into it.
- The owner's report (18/11): in the city, windows "without a background" (black) and white cars. Checked in test save 10, which loads at the same corner ("Poem Tree" shop): in today's build the windows of the stone building appear lit and the cars have color, both with everything kept (at 30, 50 and 66 s) and on a very first start (new cache: the first image of the scene, after the "preparando os desenhos da cena" (preparing the scene's draws) notice, already comes whole). The image in the report was from before the 18/11 fix that only shows the scene when it is whole, or from an earlier version.
- Still open at this corner, waiting for a comparison with the old build at the same spot: dark glass on the white building on the left and on the background buildings, very white sky and fog, raindrops as opaque white discs, very black asphalt.

### 19/11/2026 — Three new instructions in the translator
- The shader translator now understands `v_bfrev_b32` (reverses the order of a number's bits) and the add and subtract "with carry" `s_addc_u32` and `s_subb_u32` (the upper half of a 64-bit calculation). With this, two of the programs the 18/11 census showed as refused are now translated: one pixel and one compute. In the whole game 16 refused ones are left (11 pixel, 5 compute), against 18.
- New options for the census: `--scan_dump_a=N` and `--scan_dump_b=N` (the program's name, in decimal) save the translation of these programs in `local\captures\spirv-packs`, to run through `spirv-val`.
- Checked: the two new programs pass `spirv-val`; standard run in save 06 with 693 of 693 vertex programs matching the interpreter, 205 compute ones compared (165 match, 40 differ only in values that depend on rounding), zero messages from the validation layer and 1,657 modules approved by `spirv-val`; box test (`tools\flicker_test.ps1`) with PASS in all three runs.

### 18/11/2026 — Census of the translator over the whole game
- Until now we only knew what the shader translator refuses in the scenes that had already been run. Now `--scan_packs=1 --scan_translate=1` runs all the programs of the game's 1,621 packs through the translator, without a graphics card and without starting the game (32 s on this machine), and lists what is refused, program by program and totaled by reason. The code of the refused ones is kept in `local\captures\refused-packs` for study with `tools\gcndis.py`.
- Result on version 1.07 (10,374 programs, the same total counted on 16/11): of 8,049 compute programs, 6 refused; of 1,986 pixel ones, 12 refused; of the 339 vertex ones, 30 translate whole and 309 stop at the call of the routine that fetches the vertices (it comes from the game's memory, it is not a refusal; only the part before the call is checked).
- What is missing, in the whole game: in pixel programs, `ds_swizzle_b32` (10 programs: reading the neighboring pixel's value, used for derivatives), `ds_append` (1) and `v_bfrev_b32` (1); in compute ones, `v_div_scale_f32` (2), `ds_write2_b64` (1), `s_addc_u32` (1) and an operand number 249 that takes a second word and that no table read so far names (2). They are the next items for the translator (README).
- Size of the translations: 229.6 million SPIR-V words for the compute programs (28.5 thousand per program, on average), which explains a good part of the 118 s of preparation on the first start.

### 18/11/2026 — The port no longer waits for the card at the end of each frame
- Until now, at the end of each frame the port stopped until the graphics card finished everything, and only then started the next frame. In the tunnel the card works about 11 ms per frame and the port 3 ms: the two took turns instead of working together, and the frame took 14.5 ms.
- Now the copy of the image to the window is recorded along with the frame's last commands and goes to the card without waiting; the window shows the image when the card gets there. The port goes straight on to the next frame and only waits for the frame before this one, that is, the card is never more than one frame behind.
- What had to change for this: the work buffers (pages on their way to the card, indices and arguments of the quads) became two halves, one per frame in progress; the lists of what each batch writes into the game's memory are released per frame; the writes that tell the game "the card got this far" are now done when the batches before them have finished (before, only when everything finished); the window got a rotation of semaphores (the Vulkan validation flagged the reuse of the same semaphore before the card used it).
- Measurements with `--vblank_hz=240`, same stretch of the scene in both modes. Tunnel: from 14.1–14.9 to 12.6–13.4 ms per frame (from 69 to 77 frames per second); the limit now is only the card's work (11.5 ms). City walking: from 65–68 to 74–76 frames per second.
- When something needs to read the finished frame (saving an image, probes, traces, comparisons with the interpreter), the old end of frame still applies by itself. The flicker test now works in the new mode: the observed part of the image is read along with the frame and checked one frame later.
- Checks: flicker test `PASS` in both modes (in the new one, 4,348 of 4,348 frames through the new path); Vulkan validation with 0 messages in the tunnel with combat; combat and city without any frame above 50 ms; the window image matches the old mode's. `--gpu_frame_ahead=0` goes back to the old end of frame.
- The default pace stays 60 per second (the PS4's): to go beyond that, `--vblank_hz=240` (or `vblank_hz=240` in the `local\ssn.cfg` file).

### 18/11/2026 — Speed above 60: a pace option and the end of four waits per frame
- The port set the frame pace at a fixed 59.94 per second (the PS4's). New option `--vblank_hz=N` (default 60, which is still the PS4's): with 240, as the owner uses in the old build, the game draws as many frames as it can. The game takes the time between frames from its own clock, so it does not speed up.
- Measured with 240 in the tunnel: the loading screen goes at 144 frames per second, but the scene stayed between 59 and 65. The limit is the port's own time: from 14.6 to 16.4 ms per frame, of which 1 ms is the game's, about 11 ms are the card's work and 7.8 ms were the port standing still waiting for the card four times per frame.
- These four waits came from copies the game asks of the card in the middle of the commands, all of particle counters: zeroing the counter of the card's "global store", copying it to memory (4 bytes) and copying the count of each particle system from its buffer into a table (about 40 copies of 4 bytes). The port did these copies on the processor, and for that it waited for the card to finish everything that had been sent.
- Now the card itself does these copies, in the order they appear in the commands, without anyone waiting. The target in the game's memory is written in both places (in the card's copy and in the game's pages), and a game page that touches one of these targets is not taken to the card before the copy has run. `--gpu_card_copies=0` goes back to the old behavior.
- The rule for who does each copy (settled the same day, after a first cut by size): the card does the ones that touch the global store and the ones that come from a part of memory it is still going to write itself (the bytes do not exist in the game's pages yet). The processor does the others on the spot, without waiting for the card, as long as nothing pending touches the bytes read or written (neither a card write nor a command write still held back); it is enough to send to the card first what was already recorded. That is the case for 4 copies of 320 to 1,408 bytes per frame (data the game fills in and the particle programs read) and for the copies that build textures during loading. Only when there is something pending on the bytes does the old wait apply.
- Result in the tunnel: the waits in the middle of the frame are gone (zero waits for copies) and the frame went to 14.0 ms (71 per second). The gain is still small because the time ended up in the wait at the end of the frame: the card takes about 11 ms per frame and the port only starts the next frame when it finishes. Removing this wait is the next step (README). An experiment without this wait (and without showing the image) gave 12 ms per frame in the same stretch of the scene (83 per second), with the same processor use (3.1 ms per frame inside the port).
- Careful when measuring: comparing "the last stretch" of two runs is misleading, because the faster run reaches the heavy parts of the scene earlier. The time log now also says how much processor the port's thread used per frame and the size of the internal lists.
- Checks: Vulkan validation with 0 messages (tunnel with combat, 90 s); flicker test `PASS`; images of the pier at the same second with and without the change differ on average by 0.4 levels out of 255 (the same run, 20 s later, differs by 2.8: the fog and the water move).
- Tool: `--gpu_copy_trace=35` lists, from second 35, the next 60 copies in the commands (from where, to where, how many bytes, who did it).

### 18/11/2026 — The scene only appears when it is whole (objects popping in one by one during loading)
- The owner's report: when a save loads, the scene appears while still being built, with objects popping in one by one ("não carrega como um jogo deveria": it does not load the way a game should).
- Cause, measured before touching anything: a draw whose program or pipeline is still being made by the helper threads is left out (the game does not wait, so as not to hang). When a scene loads there are thousands at once. Tunnel, with everything already kept by the driver: the first 4 frames of the scene came out with 4,963, 3,046, 1,478 and 249 of the roughly 5,350 draws left out. On the very first time (driver compiling everything), the scene took about 6.5 s to complete, with the game already running.
- Change: a frame with many draws left out (an eighth or more, and at least 48, waiting for a program or pipeline) is not shown; the game stays stopped at the end of that frame while all the cores finish what is missing, and this goes on until a frame comes practically whole (fewer than 16 left out). The screen keeps the previous image (the loading one) and the window title says "preparando os desenhos da cena: N de M" (preparing the scene's draws: N of M) when it takes a while.
- Measurements, tunnel: with everything kept, the 4 incomplete frames are no longer shown and there is no noticeable wait; on the very first time, the wait adds up to 6.0 s and the scene appears whole, and after that there were 100 s of combat without any frame above 50 ms. City walking, with everything kept: 5 frames hidden during loading and 50 s without any frame above 50 ms.
- What does not change: a few draws left out in the middle of the game (a new object in the distance, an effect seen for the first time) still appear late, without stopping the game: 3 frames with everything kept; a fraction of a second on the very first time. To end this, we still need to keep between starts what each drawing pipeline needs and prepare everything at startup (next step in the README).
- Checked that nothing is lost for good: the images that stay more than one frame without their draws are two shadow ones the game draws in alternate frames and a chain of small images drawn every 8 frames; no image drawn only once showed up.
- The log now says, every 10 s and at the end, how many draws were left out and why (vertex program, pixel program, texture pixels, pipeline), and lists the frames with 16 or more left out. `--gpu_draw_hold=0` goes back to the old behavior.
- Checks: Vulkan validation with 0 messages (city); flicker test `PASS`.

### 18/11/2026 — Stutter the first time of each effect: everything ready before the game starts (second part)
- The owner's request: "se um jogo roda, ele deve rodar sem travar; a ideia é esses programas já estarem feitos previamente" (if a game runs, it should run without stuttering; the idea is for these programs to be made beforehand). The first part (entry below) found the programs in the game's memory when the level loaded. Now the port reads the programs straight from the game's files, before the game starts.
- What the files contain: the 1,621 shader packs (`*.xpps`, 21.7 GB) hold the code of each compute program and, in a separate table, the registers of each of its dispatches (thread group size and the like). Nothing in the table says where the code is, but the two lists are in the same order and the sizes match pair by pair; this was checked in every pair of the 326 packs that have compute programs (no pack refused). There are 37,069 programs, 8,049 distinct.
- On the first start the port reads the packs (21 s) and prepares the 8,049 programs (118 s on this machine), with the window title showing the progress ("lendo os arquivos do jogo" (reading the game's files), then "preparando os efeitos: N de M" (preparing the effects: N of M)). This happens only once; on the following starts the preparation takes 1 second.
- Check that the prepared programs are the ones the game asks for: the cache records made from the files have exactly the same name as the ones the game generated while running (tunnel and pier, four runs): of the programs without textures, none was left out.
- Programs that read textures (97 of the 8,049): the texture type is only known at dispatch time. The port prepares them with the guess "all two-dimensional", which is right for 13 of the 15 the tested scenes use. The two left over (the lighting one, which has variants, and one that reads a one-dimensional table) are made on first use, in the first seconds of the first scene, and stay kept from then on.
- Cold measurement (nothing kept, driver forced to compile everything), tunnel, combat with all attacks pressed automatically: after the scene opens, 240 s in a row without any frame above 50 ms. In the first 4 s of the scene, 2 frames waited for the lighting program (0.4 s each), only this first time. Before any change there were 59 frames and 26.5 s of waiting in 150 s.
- Second start (everything kept): preparation of 1.0 s and no frame above 50 ms in 80 s of combat.
- The search in the game's memory (first part) now only turns on if the game's files cannot be read: the scan it did every 10 s left a 55 to 60 ms frame every 10 s exactly (measured: with it, 13 slow frames in 130 s; without it, zero).
- Checks: Vulkan validation with 0 messages; flicker test `PASS`. Note about the flicker test: the first time with a new cache it lands on top of the one-time preparation and reports missing frames; just run it again.
- Tools: `--scan_packs=1` reads the packs and writes the records without opening a window or starting the game (it says how many programs it found); `--gpu_pack_programs=0` turns off reading the files.
- Still to do: the drawing pipelines (objects popping in one by one during loading) and shortening the 118 s of the first time.

### 18/11/2026 — Stutter the first time of each effect: programs ready before use (first part)
- The owner's report: in the tunnel, almost every time a new smoke effect appeared, the game stuttered hard; with a new ult, the same thing; after the first time it no longer stuttered. Checked before touching anything: he was playing the old build, and that build's cache gained 636 new programs during the 17/11 session, in bursts (181 in a single minute). It is work done on first use and kept afterwards.
- The port had the same defect. Cold measurement (nothing kept: empty cache folder and driver forced to compile everything), tunnel, 150 s, with the attack buttons pressed automatically: 59 frames above 50 ms, 28.6 s stopped, of which 26.5 s waiting for compute pipelines, spread over the whole run (worst frame: 2 s).
- What the game knows and the port was not using: when loading a level, the game fills in its memory a record for each compute program, with the seven registers of a dispatch (code address, thread group size and the like). That is everything the translation depends on when the program does not read textures.
- Change: a background thread finds these records (it looks for new compute code in the pages the game wrote and, right after, scans the game's own memory, about 0.2 s per scan) and sends each new program to the helper threads. At the end of the frame the game waits until all are ready, with the window title saying "preparando os efeitos: N de M" (preparing the effects: N of M); while it waits, more cores help.
- Measurements with the change, same cold run extended to 300 s: one 75 s wait during loading (4,546 programs; the scene has 4,681 without textures and the game used 355), three waits of about 1 s, and then 2.4 s of waiting for pipelines in 5 frames over the next 200 s; from 130 s on, none. With the driver's cache already full, the loading wait is 1.1 s.
- What is left (the 5 stutters): programs that read a texture and programs from packs the game loads and uses at the same instant. And the 75 s wait the first time is long. Both have a way forward: the game's files carry the code and configuration of all compute programs, so everything can be prepared before any level loads (next step in the README).
- Without the wait (only in the background) the result gets worse while the queue is full (42 s of waiting), because what the game needs right away competes with the queue; that is why the wait stays on.
- Tools: `tools\hitches.py` (totals a log's stutters by cause; exits with an error if any frame waited more than 30 ms for a compute pipeline), `--pad_attack_every`, `--gpu_cache_name`, `--gpu_scan_programs`, `--gpu_scan_hold`. The test scripts now refuse to run when another program is using the graphics card (an open game spoils the measurements and would be disturbed by them).
- The Vulkan validation run and the flicker test, which were left pending here (the card was busy), were done together with the second part (entry above): 0 messages and `PASS`.

### 18/11/2026 — The light calculated by the card went into an 8-bit image
- The game uses the same memory block for several images over the frame. At address `0x10fdde0000` there are, with the same size, the 16-bit floating-point light image (written by the compute program that lights the scene) and, later, the final 8-bit image. The port picked the image only by address and size, keeping the last one drawn: the lighting program wrote the light into the 8-bit image. Every small value (shadow, interior) became zero or a step of 1/255.
- Now, among the images with the same address and size, the texture gets the one with its format; and a compute program that writes into a texture of another format gets an image of its own. Without an image of the same format, the old rule applies (that is how depth is read as a number).
- How it was found: a new probe shows what a compute program left at a point right after running; it showed the light going out into an 8-bit format image.
- Measured: on the pier, the large tank in the shade went from 83% to 95% of the old build's brightness, and the crane went up in the dark tones; in the infirmary, details that used to be black appear (ceiling beams, hoodie, curtains). Translator check in save 06 without any validation message (685 vertex programs match, 1,648 modules approved); flicker test `PASS`.
- Still open: the pier floor in the shade (67% of the old build) and, in the infirmary, boxes and table brighter and more washed out than in the old build. Ruled out by measurement: the wait between compute programs and the two compute translation shortcuts do not change the result. The 32×32×32 3D color table the infirmary uses is in the game's memory and is smooth (it does not explain the difference).
- The scene saves also open in the port: the notebook scene (save 11) appears with subtitles, and Fetch's drawn videos (saves 17 and 31) play.

### 18/11/2026 — Sky and shadows: what was measured
- "Blotchy sky" (noted on 16/11 from captures): it is not a defect of the port. Measured on the final image: equal stretches are 2.8 pixels long on average and more than 80% of the steps change direction, that is, the fine noise the game applies is there; enlarged twice, the sky is smooth. The blotches only appeared in the viewer used to look at the captures, which reduces the image's colors. The same goes for the old build's F7 pictures.
- Comparison by regions of the same view of the pier (old build × port, median brightness from 0 to 255): small tank in the sun 130 × 128, trees 109 × 110, sky 201 × 207; floor in the shade 27 × 18, large tank 43 × 36, crane 52 × 45. The bright areas match; the shadows come out darker in the port. Cause not found yet (item in the README).
- Tools: the stage trace shows the layer when it is not the first (`/layer N`); `--gpu_dma_census=1` lists the memory copies of 1 MiB or more asked of the card (on the pier there are none; the smaller copies build the particle atlases from the files).

### 18/11/2026 — The card clock the game reads
- The game stamps the start and end of the particle stage and of the whole frame with the card's "performance counter" and, when the stage seems slow, starts drawing the particles into an image at half or a quarter of the size. It does the math with 800 MHz, the core clock of the PS4's card, a number that is fixed in its code. The port handed over the PC processor's counter (4.7 GHz on this machine), and every interval looked 5.9 times bigger.
- Now the "performance counter" runs at 800 MHz and the "card clock" counts nanoseconds (the facts come from the old build's code and the analysis of the executable; the conversion is written here).
- Measurement, with the new option `--gpu_watch_word` on the address of the particles' resolution level (still city, save 10, 60 s): with the old clock the level left zero in 2 of 3,600 frames; with the new one, in none. The game's general quality level stayed at zero in both cases. The effect should be bigger in scenes with many particles; it still has to be measured in a fight.

### 18/11/2026 — Bands over the scene and "transparent" Delsin: fixed
- Symptom: in some views of the pier a bright, semi-transparent panel appeared over Delsin and the blue box, with horizontal streaks that crossed the screen; Delsin looked half transparent.
- How it was found: the per-stage probe showed that the band starts in the particle draw (the mist over the water), not in the water or the reflection. Three defects added up:
  1. **Particle atlas read only through the first layer.** During loading the game draws the particles' 189 pictures of 64×64 (and the smaller levels), each layer as its own image, at the layer's address; then it reads everything as a single texture, in layers. The port kept 189 loose images and the read only saw the first one: every particle came out with the wrong picture. Now images of the same size and type, drawn one after another in memory, are layers of a single image (which grows, keeping what has already been drawn), and reading a layer by its address also works.
  2. **"Straight line on the screen" interpolation.** The particles' pixel program asks for two kinds of interpolation weights: the usual one (straight in 3D) and the screen-linear one, which it uses for the screen position and the depth already divided in the vertex program. The translator treated both as the usual one. On small quads it changes nothing; on a large, tilted sheet of mist, the mist's own depth test read the wrong point on the screen, and it appeared in front of what should hide it. Now the translator recognizes the linear weights (bits 4 to 6 of `SPI_PS_INPUT_ENA`) and declares the attribute without perspective correction.
  3. **Two-color blending.** The pier uses the blending in which the pixel program hands over a second color (factors 15 to 18 of `CB_BLEND0_CONTROL`: what is behind is multiplied by this color). The port counted the second color as zero, and these draws covered the background instead of darkening it. Now the second color comes from the program (what it exports to target 1) and the graphics card does the blending.
- Proof: the same view recorded with each fix off and on (`--gpu_linear_attributes=0`, `--gpu_layers_by_address=0`, `--gpu_dual_source=0`): the panel disappears, Delsin becomes opaque and the mist stays only over the water. Translator check in save 06: 692 vertex programs match the interpreter, the compute differences are all of the rounding kind, zero messages from the validation layer and 1,644 modules approved by `spirv-val`. Flicker test: 3 runs, `PASS`.
- The three new city saves (32, 33 and 34 from F7) open in the port and show the scene (rooftop at dusk, red rooftop, night market).
- The draw trace (`--gpu_trace_pass`) now also shows target 0's blend register.

### 18/11/2026 — Flicker of the box on the pier: fixed
- Symptom (the owner's report on 16/11): with the camera still, the cardboard box on the cart on the pier went dark for two frames and came back, in bursts.
- How it was found, by measurement and not by guessing: a probe recorded, for 400 frames in a row, the value each stage of the frame leaves at a point on the box. In the bad frames the first stage that differs is the one that draws the scene's objects, and only in the ambient light image. The box gets this light from a table with one row per object; the data of the box and of the table were right, the same in the game's memory and in the card's copy, in every frame. What changed in the bad frames was only the row number: the game renumbers the objects every now and then, and the box landed next to an object with different light.
- Cause: the row number goes from the vertex program to the pixel program as a floating-point value interpolated over the triangle. The PS4 interpolates as P0 + (P1 − P0)·i + (P2 − P0)·j, so a value that is the same in the three corners arrives exact. The PC card interpolates another way and can hand over 123.99999 instead of 124; cut to an integer, it becomes 123, the neighboring object's row. When the neighbor has similar light nobody sees it; when it does not, the box flickers.
- Fix in the shader translator: in a pixel program, when an interpolated attribute is converted straight to an integer, a value that is less than 1/4096 away from a whole number becomes that whole number before the conversion. It only applies to this case (the attribute as it arrived, converted to an integer).
- Proof: the new test `tools\flicker_test.ps1` (camera still in front of the box, 75 s per run) gave zero brightness drops in three runs in a row; with `--gpu_whole_attributes=0` the defect comes back (208 drops in 2,720 frames). Translator check in save 06: 669 vertex programs match the interpreter, 201 compute programs compared (38 differ, all only in values that depend on rounding), zero messages from the validation layer and 1,602 modules approved by `spirv-val`.
- Hypotheses ruled out along the way, each one by measurement: re-sent textures, occlusion, tuning numbers that would arrive late at the card (the same in the game and on the card over 600 frames) and the wait points of the command queue.
- New diagnostic tools: `--gpu_probe_frames`, `--gpu_probe_ps`, `--gpu_probe_card`, `--gpu_probe_table`, `--gpu_probe_index`; `--shader_dump=1` now also keeps the machine code of the vertex and pixel programs in `local\captures\gcn\` (for `tools\gcndis.py`).
- Also read on this date: the research into the old build's history and the PS4 images (done on 16/11). Three concrete causes for the other image defects were noted in the README (two-color blending, card clock, reflection bands). On the PS4 Delsin is always opaque, the sky has no bands and there is no flicker on the pier.

### 18/11/2026 — Flicker: a deciding test and measuring tools
- New test, which runs from a command: `--gpu_watch_x/y/w/h` records every frame the average color of a piece of the final image, and `tools\watch_dips.py` counts the frames in which the brightness goes off by more than 2 levels and comes back (the flicker the owner saw on the cardboard box on the pier). Proven both ways: in the current state it reports 256 drops in 2,686 frames (9.5%), almost always of 2 frames in a row, of 3 to 10 levels; in a run with all of the game's memory looked at before each batch (`--gpu_sync_whole_always=1`) it gives zero. Slow changes in the scene (cloud, exposure) do not count.
- Other tools published, all off by default: `--gpu_watch_textures=1` (re-sent textures), the `--gpu_sync_whole_always=1` audit (pages the normal looks would miss), the count of the waits the game puts in the command queue (`WAIT_REG_MEM`: about 15 per frame on the pier, almost all still unmet when the reader gets to them) and `--gpu_honor_waits=1` (test: waiting on them hangs the frame, because the awaited mark is written by the queue itself, later).
- Already ruled out as the cause of the box flicker: textures (only 4 noise ones are re-sent) and occlusion (no query on the pier).

### 17/11/2026 — F7: a sound you can hear
- F7 kept saving the saves (folders 11 to 23 today), but the notice was the old Windows beep (`Beep`), which did not play on the owner's PC. Hearing nothing, he pressed again, and each press became one more save.
- Now the success notice is the sound chosen by the owner, `local\tools\sounds\f7-salvo.mp3` (taken from the Downloads folder), played through Windows' normal sound path. Without the file, the Windows notification sound plays; on failure, the Windows error sound.
- Checked: the file plays through this path (1.2 s, no error). The copy used by the shortcut, in `local\tools\save-capture.exe`, was updated.

### 16/11/2026 — The game sometimes did not open: fixed
- Symptom: in some starts the window stayed on the waiting screen and the game did not begin; once it took 34 s, another time it stayed stuck until it was closed by hand. The frozen-screen report of one of these starts showed the game's main thread stuck inside `sceGnmDingDong`, the function that receives the first compute work.
- Cause: at that moment the card is prepared and the window switches from the waiting screen to the game's image (`Host::Presenter::TakeOver`). The switch first took the lock of the card's queue and only then told the waiting screen. But the waiting screen drew in a loop without pause (in the presentation mode that does not wait for the screen), released the lock and took it again within nanoseconds. Windows locks are not fair, so the game's thread waited from milliseconds to tens of seconds, or forever.
- Fix: the notice comes before the lock (the waiting screen checks the notice on each pass and stops after at most one more draw); the waiting screen draws about once per screen refresh, sleeping outside the lock; the wait for its last draw has a 5 s limit and a warning in the log.
- A new line in the log measures the switch on every start. In 8 starts in a row: 0.0 ms of waiting (before, the median was 188 ms), the game's image in about 0.65 s, no hang.
- The cause was found by reading the code, from the report of the hung start (the exact point of the wait in Windows indicated a lock, not a wait for the card), without running the game again.

### 16/11/2026 — Image of the pier compared with the old build; diagnostic tools
- The owner reported texture and light flicker (a cardboard box on a cart at the back of the pier) and strange lighting in general. Comparison made with the old build, first through its code, then by measurement:
  - Old build without DLSS (run with its test script, which keeps and restores the owner's saves; checked file by file): it is still softer and less contrasted than the port. So DLAA does not explain everything.
  - But the old build draws the game internally at 1280×720 and enlarges it to 1080p, even without DLSS: the game's own light measurement in it has 10×10 blocks, and in the port 15×15, as on the PS4 at 1080p. Its reference is softer by nature.
  - Average scene light measured by the game (the exposure function `0x171610` adds up the luminance of each block; read from the memory of both programs while they run save 03): 0.026 in the old build and from 0.028 to 0.031 in the port. The scene arrives with the same light, and the exposure gets the same value.
  - The same as the old build, checked in its code and in the trace of a pier frame: the sampler fields (filters, levels, bias, anisotropy), the "force degamma" conversion (the port already applies it), the depth bias, the stencil reference value (the frame's 996 draws with stencil use the case where both do the same), no drawn image read in another format (new warning in the log, zero cases) and no image in sRGB.
  - The smaller levels of the textures reach the card right: read back and compared with the previous level reduced (BC1, BC3, BC5 and BC6H; the high distances were from textures with transparency, checked by eye).
  - The flicker did not appear in recordings of 12 to 30 frames in a row with the camera still, including facing the cart (the box's color stays stable). It still has to be seen with the camera moving.
  - Seen in the recordings and still without a cause: semi-transparent bands and rectangles floating in some views, Delsin half transparent, and the blotchy sky.
- New tools:
  - `--gpu_dump_textures=N`: reads back from the card the first N new textures with three or more levels; saves each one with all levels side by side in `local\captures\textures\` and records in the log the distance of each level to the previous one reduced.
  - `--pad_turn=S --pad_turn_ms=M`: at second S, turns the camera for M ms and stops (to record a fixed view hands-free).
  - Warning in the log when a texture reads an image drawn in a format different from the draw's format.

### 16/11/2026 — Barriers around the copies of the game's memory to the card
- The card draws from a copy of the game's memory kept on it. Before each batch, the port copies over the pages the game wrote. This copy had no barrier at all: neither before (an earlier batch still reading or writing those pages, or an earlier batch's copy still writing), nor after (the batch's draws and programs, the indices and the arguments of indirect draws). By Vulkan's rules, the card could draw with bytes from another moment, and an old copy could land on top of a new one and leave old data until the game rewrote the page. It is the kind of defect that causes position, light or texture flicker. Now there is a barrier before and another after each copy.
- The validation layer's synchronization check (save 10, 90 s) went from 20 warnings to 1, and after fixing that last one, to zero (pier, 75 s). That last one was also real: at startup, the dark gray waiting image was cleared and right after cleared again, to black.
- Cost: nothing measurable (still city, 17.1 to 18.0 ms per frame; the card at the same 9.0 ms).
- The flicker did not appear in the recordings of consecutive frames, neither with nor without the fix (pier, 12 frames). In one of the 3 runs without the barriers, the ground near the camera came out covered by a wrong band, hiding Delsin's legs in the 12 frames; in the 3 runs with them, this did not appear. It is a hint, not proof.
- New option `--gpu_save_burst=N`: with `--gpu_save`, saves N frames in a row. A flicker shows up as a difference between neighbors.

### 16/11/2026 — A texture changed by the game no longer makes the game's thread wait for the card
- Where the still city's time went (save 10, start, 18.4 ms per frame). The `gpu_times` option showed that only 2.6 ms are the game's own; the rest is the port's. A measurement of each thread's CPU time confirmed it: the game's main thread, which also sends the work to the card, uses 73% of a core, and the others stay below 10%. The biggest item was the textures: 4.0 ms per frame, of which 2.5 ms stopped waiting for the card.
- The cause: when the game changes the pixels of a texture the card already has (2 to 3 times per frame in this scene), the port sent the already recorded draws and waited for the card to finish them before sending the new pixels. The wait was not needed: the copy of the new pixels goes in the same queue, after those draws, with a barrier that already makes the card wait for all earlier reads. Now the batch goes without waiting, as at the other points where this was already safe. On a card without the per-slot texture list, the wait remains for new textures.
- Still city: textures from 4.0 to 1.3 ms per frame, no wait for textures; the average frame from 18.4 to 17.6 ms. Part of the gain became waiting at the end of the frame (from 1.4 to 3.2 ms): now the CPU gets there earlier and waits for the card to finish the frame. That is the next big gain: not waiting for the card at the end of each frame.
- Checked with the validation layer and its synchronization check on (save 10, 90 s): no warning about textures. It flags three old warnings (the previous version gives the same ones): copies of the game's memory to the card without a barrier between batches, indirect draws reading copied data without the right barrier, and an image clear at the start. They are the first point of the flicker investigation.

### 16/11/2026 — Independent review of the day's changes
- Four reviewers (read-only), one per area: the work moved to the helper threads, the interpreter, the check in the renderer, and the translator with the options. The 5 most serious findings went through a verifier tasked with knocking them down: 4 confirmed, 1 knocked down. Another 23, smaller and not verified, stayed on the list.
- Fixed in the interpreter:
  - Formatted write at a place given by the order of the threads: the whole word keeps the rounding of the value itself and goes into the comparison as a set (before it was left out). The word parts are still left out, because the pair of halves depends on the order.
  - A branch on EXEC (`s_cbranch_execz`) no longer marks the rest of the thread as "depends on rounding". Before, an exact translation error after an `if` on a float would pass as rounding.
- Save 06: 163 programs compared, 134 match, the 29 that differ only in values that depend on rounding; the 688 vertex ones match. Unit test: 62 of 62.
- Fixed in the pending textures:
  - a texture sent after waiting a long time could be evicted right after, with an already recorded draw still using its slot; now it stays marked as used in the frame it was sent;
  - a pending texture that is never asked for again kept its slot and the copy of the pixels forever; now both are released after 300 frames;
  - the first 32 new textures of each frame are again sent on the spot, and only the peak of a scene load goes to the helpers. A texture with a new descriptor at each use (written again every frame) would never be drawn.
  - Pier: the load still takes two frames, of 143 and 131 ms, and after it no draw is left out.
- Fixed in the comparison:
  - an infinite value only matches the same infinity (the relative tolerance let any value through);
  - a check in which all the words were left out counts as inconclusive, not as "match";
  - a set that mixes floats and integers is sorted and compared by the bits, on both sides;
  - `compute_check_program` reads the number as the log prints it (hexadecimal, with or without `0x`); the README example was refused.
  - Save 06: 162 compared, 129 match, the 33 that differ only in values that depend on rounding, 1 inconclusive (before counted as "match").
- Fixed in the translator: every float multiplication is now forbidden from fusing with an addition. On the PS4, a `v_mul` followed by a `v_add` rounds twice; NVIDIA's driver fused the two into a single operation (before, only the one-instruction multiply-add was protected). Save 06: 132 match (it was 129), the 28 that differ only in rounding. Translator check: 495 vertex ones match, `spirv-val` with no failure in 1,116 modules, zero validation messages. Frame time in the city, alternating runs with and without the change: 19.68 and 19.59 ms without, 19.58 and 19.95 ms with, within the noise.

### 16/11/2026 — Scene load: new textures unscrambled by the helper threads
- Sending a new texture had two parts on the game's thread: putting the pixels into row order (unscrambling the PS4's block layout) and handing it to the card. Now the first part goes to the helper threads. The draw that uses the texture waits, as it waits for a pipeline, and the hand-over to the card happens when the pixels are ready.
- The compute programs skip nothing: when one of them asks for a pending texture, the game's thread finishes the work right there. Re-sending the textures the game changed stays as before.
- Pier (save 03): the scene load became two frames of 144 and 126 ms, against one of 255 ms before. Adding the translation on the helpers, the worst frame of the pier load went from 849 to 144 ms. Tunnel (save 06): no frame went over 108 ms. The 1,582 textures were sent as before, and after the load no draw is left out.
- With the validation layer on, handing over to the card gets much slower and the load gets worse; the measurement that counts is without it.
- The `gpu_textures_ahead=0` option goes back to the old way, for comparison.
- Long stability run, 8 minutes walking by itself through the city (save 10): 4,538 textures seen, without any failure. The card's memory reached 6,092 MiB and stayed stable until the end, as in the earlier long runs; the frames, 16.7 to 17 ms after the load.

### 16/11/2026 — Scene load: the translation of the graphics programs left the game's thread
- Before, each new vertex and pixel program was translated on the spot, on the game's thread. In the pier load there were 1,780 programs in a single frame: 481 ms of translation in an 849 ms frame.
- Now the helper threads translate, as they already did for the pipelines. While a program is not ready, its draws are left out (as while the pipeline is being made), and the game does not wait.
- Pier (save 03): the worst frame of the load dropped from **849 ms to 255 ms**; what is left is almost all texture uploads (222 ms). The translation added up to 800 ms across the 8 helpers. All 980 vertex programs and 1,005 pixel ones were translated, and after the load no draw is left out.
- Tunnel (save 06), with the validation layer: zero messages.
- With `translator_check` or `shader_dump` the translation stays on the spot (they need the result at that moment). The `gpu_translate_ahead=0` option goes back to the old way, for comparison.

### 16/11/2026 — Interpreter: the group memory; no compute program left out in save 06
- The interpreter now reads and writes the group memory (`ds_write_b32`/`b64`, `ds_write2_b32`, `ds_read_b32`/`b64`, `ds_read2_b32`), like the translator. The threads of a group run one after another over the same memory, which starts over for each group. A thread that reads or overwrites what another wrote there counts as a conflict, because the barriers are not followed yet.
- The 5 programs that were missing use this memory without a barrier: each lane keeps there values that do not fit in the registers, in its own place.
- Save 06, 70 s: **no program that passes the filter is left out because of a missing instruction**. 161 programs compared, 127 match, the 34 that differ only in values that depend on rounding, none inconclusive. Two of the new programs write 850 thousand words each and match. The 687 vertex programs match, and the validation gave no message. Unit test: 60 of 60.
- Still outside the comparison: the 7 programs that read textures, the lockstep one (A16FA93A), and, in other scenes, the ones that use barriers and the group memory atomics.
- Checked in two more scenes, 80 s each, with the same result (no program missing an instruction, every difference of the rounding kind, none inconclusive): city (save 10), 106 compared, 96 match; pier (save 03), 77 compared, 66 match.

### 16/11/2026 — Interpreter: writes through the buffer format
- The interpreter now runs `buffer_store_format_x` to `_xyzw` like the translator: each component is converted by the buffer's format (normalized integer, signed, scaled, 16-bit float) and the 8- and 16-bit parts are merged into the word, keeping the other bytes.
- Two threads writing different parts of the same word (16-bit elements side by side) no longer count as a conflict: the result does not depend on the order.
- Save 06, 70 s: the program that uses this write (5B1E2375) matches the interpreter; 163 programs compared, 130 match, the 33 that differ only in values that depend on rounding, none inconclusive. Only the 5 that use the group memory are missing. The 717 vertex programs match, and the validation gave no message. Unit test: 58 of 58.

### 16/11/2026 — Compute comparison: writes out of place
- When the interpreter runs all the groups of a dispatch, the check now copies whole the buffers the program writes (up to 8 MiB). That way any word the card changed and the interpreter did not write shows up: a write that the translation sends to the wrong place.
- When which threads write depends on rounding or on the order, the card may legitimately write other places; these cases stay in the "rounding" class.
- Save 06, 70 s: 78 programs checked with the whole buffers, without any write out of place; only one particle emitter of the rounding class changed extra words. 162 programs compared, 130 match, the 32 that differ only in values that depend on rounding; zero validation messages.
- Mutation test: in a temporary build, `buffer_store_dword` wrote one word further on. The check flagged the program that uses this write in all 141 words, and several others with words changed out of place. Reverted.

### 16/11/2026 — Compute comparison: `ds_append` and the global memory counters
- The interpreter now runs `ds_append` and `ds_consume` on the card's global memory (where the game keeps the counters of the buffers the programs append things to), like the translator: the counter at the address M0 points to counts the thread and returns the previous value, which depends on the order of the threads.
- The check copies the global memory to the interpreter after the first wait, and after the second it compares the final value of each counter used, when all groups have run. A counter that some threads counted under a condition that depends on rounding stays in the "rounding" class.
- Save 06, 70 s: **181 programs compared**, 134 match; the 47 that differ differ only in values that depend on rounding (particles with random numbers in float). Only 6 programs still stop at a missing instruction: `ds_write_b32` (5, group memory) and `buffer_store_format_x` (1). The 720 vertex programs match, and the validation layer gave no message. Unit test: 55 of 55.

### 16/11/2026 — Interpreter: `v_cmp_class_f32`, `v_mad_u64_u32`, `v_readlane` and `v_writelane`
- Four more instructions in the interpreter, the same way as the translator:
  - `v_cmp_class_f32`: tests a float's type (infinity, zero, very small number, normal, "not a number") against a mask;
  - `v_mad_u64_u32`: multiplies two 32-bit numbers and adds a 64-bit one, with the carry in a scalar register;
  - `v_readlane_b32` and `v_writelane_b32`: scalar registers kept in the lanes of a vector register.
- Unit test: 54 of 54.
- Save 06, 70 s: 124 programs compared. 102 match, and the 22 that differ differ only in values that depend on rounding. What is still missing is from the group memory: `ds_append` (28 programs) and `ds_write_b32` (5); and `buffer_store_format_x` (1). The 707 vertex programs match, and the validation layer gave no message.

### 16/11/2026 — Compute comparison: what still differs is only rounding
- The programs that still differed were all particle emitters. The group decides who emits, and what is emitted, with float math that goes through random number generators. The precision of `v_rsq_f32` and similar functions is not the same on the PS4, the card and the processor. A one-bit difference, amplified by the generator, changes which thread emits or the emitted value, and that cannot match bit for bit outside the PS4 itself.
- The comparison now marks the write whose decision (lane mask or branch) depends on rounding. These differences, and those of float values compared as a set, count as "rounding" ones.
- Save 06, two 70 s runs: 112 programs compared; 88 to 98 match, depending on the frame. All the ones that differ differ only in values that depend on rounding; no exact difference.
- AGENTS: the rule for whoever changes the translator becomes: in the `compute check:` line, every program that differs has to be among the "only in values that depend on rounding".

### 16/11/2026 — Atomics in the comparison, and multiply-add like the PS4's
- The interpreter now runs the buffer atomics the same way as the translator: `buffer_atomic_add`, `sub`, `umin`, `umax`, `smin`, `smax`, `and`, `or`, `xor` and `swap`. On the card the threads arrive in any order. The final value of the counter (or of the box that encloses the particles) does not depend on that, but the place each thread gets does. So:
  - the final value of an atomic word is compared exactly, when the interpreter ran all the groups;
  - the writes into a place that came from the order of the threads are compared as a set (the same values, in any order), per instruction and per component;
  - what has no single answer is left out: the write that only some threads do depending on the order (limited places, because of a test of the place received or because the buffer filled up), and the value calculated from the place itself.
- The interpreter also now follows branches. After a branch decided by a value that depends on rounding or on the order, everything that comes after inherits that.
- **Finding from the comparison:** on the PS4, `v_mad_f32` and `v_mac_f32` (and `v_madak`/`v_madmk`) round the product before adding. The translator let NVIDIA's driver fuse the two operations into one (FMA, a single rounding), and the result changed in the last bit. In the particles' random number generators, which repeat `fract(c × (x + 3)²)`, this difference grows at each pass, and the particles' random values came out different from the PS4's.
  - Now the translator forbids the fusion (`NoContraction`).
  - `v_fma_f32`, which on the PS4 is fused, became a real FMA.
  - The interpreter does both operations the same way.
- Save 06, 70 s: 112 programs compared (there were 7), 92 match. Before the multiply-add fix there were 68. The 20 that still differ are all writes into places given by the order; the analysis continues. No different input, nothing lost in the copy back.
- Translator check: 495 vertex programs match (in the run with `shader_dump`), `spirv-val` with no failure on the 1,107 new modules, and the validation layer gave no message. Unit test: 51 of 51.

### 16/11/2026 — Interpreter: `v_readfirstlane_b32` and `v_mbcnt`
- First growth step for the compute comparison (`docs/compute-check.md`, section 15). The interpreter now runs two wave instructions, the same way as the translator:
  - `v_readfirstlane_b32`: the lane's own value goes into a scalar register;
  - `v_mbcnt_lo/hi_u32_b32`: with a constant mask, counts the lanes below the thread (its index in the group, modulo 64); with a mask in a register, returns the second value.
- Unit test: 37 of 37.
- Save 06: the 7 earlier programs still match, and 21 already run group 0 in the interpreter (there were 14). The block now is almost all atomics: `buffer_atomic_add` in 78 programs and `buffer_atomic_umin` in 66. The 719 vertex programs still match.

### 16/11/2026 — Comparison of the compute programs, step 9: documentation
- Last step of the plan in `docs/compute-check.md`.
  - README: the `--compute_check`, `--compute_check_threads` and `--compute_check_program` options in the list, the check in the state summary, and the "Próximo passo" (Next step) with the instructions the interpreter lacks most, in census order.
  - AGENTS: whoever changes the translator now also runs `--compute_check=1`, and whoever changes the interpreter runs the unit test.
  - `docs/compute-check.md`: the state of the plan and what changed along the way.
- Final check with the full AGENTS run (`--translator_check=1 --compute_check=1 --shader_dump=1 --vk_validation=1`, save 06, 70 s): 714 vertex programs and the 7 compute ones match the interpreter, and the validation layer gave no message.

### 16/11/2026 — Comparison of the compute programs, step 8: the comparison
- Eighth step of the plan in `docs/compute-check.md`. After the dispatch, the card copies what it wrote in the words the interpreter wrote (the "after"). Each word is compared by the design's rules:
  - an exact word has to match bit for bit;
  - a float can differ by up to 0.1% of the value;
  - an integer that came from a float, if it differs, counts as a difference marked "rounding".
- The check also sees whether what the card wrote reached the game's memory after the copy back, and warns if the program writes outside what goes back to the game.
- When there is a difference: a warning with the first 9 words (buffer, element and word; the interpreter's and the card's value; thread and group; the place of the write instruction in the program) and a file with all of them in `local\captures\compute-check\`, together with the program's code for `tools\gcndis.py`.
- Save 06, 70 s: **the 7 candidates match the interpreter**. That is 200,102 words written by 24,704 threads, no difference, largest float difference 4.7e-07. Nothing was lost on the way back to the game's memory, and the validation layer gave no message. The check took 154 ms over the whole run.
- Mutation test: in a temporary build, the translator swapped the first two words of `buffer_store_dwordx3`. The check flagged exactly the 4 programs that use this instruction (the other 3 kept matching), showed the swapped words and pointed to the right place of the instruction in all 4, checked in the disassembled code. Mutation reverted; back to normal, all 7 match.

### 16/11/2026 — Comparison of the compute programs, step 7: the card read the same as the interpreter
- Seventh step of the plan in `docs/compute-check.md`. In the dispatch's batch, right before it, the card copies to the check's area what its copy of memory has in the pages the interpreter read and in the words it wrote (the "before"). After the dispatch comes a second wait, and each word read by the interpreter is compared with the card's.
- If any differs, the card ran on other data and the comparison would prove nothing. The warning says where, and that is already a finding about how the card's copy keeps up to date. The check tries again, up to 4 times.
- Save 06: in the 7 candidates, the card read exactly what the interpreter read (from 65 to 139,703 words). Zero messages from the Vulkan validation layer. Without the memory mirror (`gpu_mirror=0`), the same result.
- Total time of the check: 177 ms in 70 s.

### 16/11/2026 — Comparison of the compute programs, step 6: preparing the comparison
- Sixth step of the plan in `docs/compute-check.md`. When a program passes the filter and the probe, the dispatch now:
  1. waits for the card to finish everything that came before, and for what it wrote to come back to the game's memory;
  2. runs the chosen groups in the interpreter;
  3. builds the lists of what to copy from the card: the pages read and the words written.
- For now it only records the sizes; the copies and the comparison come in steps 7 and 8.
- The groups: all of them, when the threads fit under the ceiling (`compute_check_threads`, 16,384); otherwise group 0, the last one (where the threads meet the end of the buffers) and the following ones up to the ceiling. At most 50 million steps per check.
- Save 06, 70 s: the 7 candidates were ready to compare. The sizes, which the study had not been able to confirm: all are direct dispatches of 64-thread groups; 4F62C46C, CFE61C5C and BDB8B51B with 1 group, D7FE6238 with 3, 046E8C53 with 14, 929B8015 and 2BCE4AEE with 183. The biggest wrote 105,075 words (410 KiB) and took 83 ms of interpreter, only once per program. No written word falls outside what goes back to the game.
- With memory already updated by the wait, 6 programs the probe had run took another path and reached a missing instruction (`buffer_atomic_umin`/`umax`, `v_readfirstlane_b32`, `v_cmp_class_f32`). They stay marked and are not tried again.
- Total time of the check in the run: 150 ms.

### 16/11/2026 — Comparison of the compute programs, step 5: the filter, the probe and the census
- Fifth step of the plan in `docs/compute-check.md`. With `compute_check=1`, each compute program goes through a filter the first time it appears: it has to write memory into buffers at a known place, not read textures and not run in lockstep (A16FA93A). Whoever passes goes to the probe: group 0 runs in the interpreter over the game's pages as they are, only reading, without waiting for the card.
- Save 06, 70 s, 181 programs seen:
  - 14 run whole in the interpreter, among them the design's 7 candidates (4F62C46C, 929B8015, D7FE6238, 046E8C53, CFE61C5C, BDB8B51B, 2BCE4AEE); the other 7 wrote nothing in group 0;
  - 156 stop at an instruction the interpreter does not have yet;
  - 11 are left out by the filter: 8 read textures, 2 do not write memory, 1 runs in lockstep.
- The census at the end of the run says what is missing, by the first unknown instruction of each program: `v_readfirstlane_b32` in 69 programs, `buffer_atomic_add` in 65, `buffer_atomic_umin` and `v_mad_u64_u32` in 10 each, `buffer_atomic_umax` and `buffer_store_format_x` in 1. The study expected `buffer_atomic_add` at the top; it came second, almost tied.
- Cost: the probes added up to 4 ms over the whole run. The number of frames every 10 s stayed the same as in the run without the check.

### 16/11/2026 — Comparison of the compute programs, step 4: the options
- Fourth step of the plan in `docs/compute-check.md`. Three new options:
  - `compute_check`: turns on the comparison;
  - `compute_check_threads`: how many threads, at most, the interpreter runs per program (16,384);
  - `compute_check_program`: only the program with this number, as the log shows it (0 = all).
- With the option on, the renderer reserves 64 MiB of memory the CPU reads, for the copies of the card's words, and at the end of the run writes the totals line. It does not compare anything yet: that comes in steps 5 to 8.
- The comparison needs the compute programs on the card (`gpu_compute`); without them, just a warning.
- Checked in save 06: off, the log has no new line and nothing is reserved; on, "compute check on" appears at the start and the totals (zeroed) at the end.

### 16/11/2026 — Comparison of the compute programs, step 3: writes and rounding
- Third step of the plan in `docs/compute-check.md`. The interpreter now writes to buffers (whole words, 1 to 4 per instruction) with the translator's rules: the same address as a read, and nothing written beyond the buffer's size or by a lane that is off. The writes go to an area set apart for the run, never to the game's memory.
- Each value carries how it depends on float rounding:
  - **exact:** it has to match the card bit for bit;
  - **integer that came from a float:** a difference still counts, but marked as rounding;
  - **float:** it can differ in the last bits, so it is compared with a tolerance.
- The original design had a single mark ("derived"). With it, an index or a sort key calculated from a float would always pass the comparison, even when wrong.
- The run notices when threads talk through memory: one reads what another wrote, writes what another read, or writes another value over another's. On the card they run together, here one after the other, so in that case the comparison does not hold.
- Two small fixes in the interpreter, which also apply to the vertex program check: a lane that is off no longer reads memory (the card does not read), and a formatted read reads only the element's bytes, not 16.
- Unit test: 34 of 34 right. Three defects planted on purpose in a copy of the interpreter (ignoring the buffer's size, not marking a float, not recording the second reader) were caught by the right tests.
- Vertex programs: in save 06, 719 compared with the interpreter, all equal.

### 16/11/2026 — Comparison of the compute programs, step 2: the interpreter runs a compute thread
- Second step of the plan in `docs/compute-check.md` (section 14). The interpreter got `RunComputeThread`: it runs one thread of a compute program with the registers the card hands over (the user data, the group number on the requested axes, the thread's place in the group).
- The run reads from its own copy of the game's memory, made page by page (4 KiB) on the first read, and marks each word read and the thread that read it first. Nothing it does reaches the game. Reading outside the range the card sees fails; going over 16 MiB of pages too (program too big to check).
- A thread alone does not know how to wait for the others (barrier), read textures or export: in these cases the run stops and says the instruction is not covered.
- First unit test of the interpreter, `src/tests/gcn_interp_test.cpp`, with hand-assembled programs: 8 of 8 right.
- Nothing changes for the vertex programs: in save 06, 720 compared with the interpreter, all equal.

### 16/11/2026 — Comparison of the compute programs, step 1: a read-only path
- First step of the plan in `docs/compute-check.md` (section 14). Every memory read of the interpreter (scalar loads, reads of words, of bytes and of formatted elements) now goes through a single function, `ReadData`. It is the point where, in step 2, a compute run will get its own memory, without touching the game's. The formatted element read gets the bytes already read, no longer an address.
- No change in behavior: in save 06, 718 vertex programs compared with the interpreter, all equal.

### 16/11/2026 — Sine and cosine fixed (particles)
- On the PS4's GPU, `v_sin_f32` and `v_cos_f32` take the angle in turns: they calculate the sine and cosine of 2π times the value. The translator and the interpreter calculated the sine of the value itself. Since both got it wrong the same way, the vertex program comparison did not see it. The old build does the math right.
- These instructions appear in 501 compute programs of the census, almost all for particles (directions, spins, spirals). Until now the smoke, the sparks and the power effects moved and spun differently from the original game.
- Found by the study for the automatic comparison of the compute programs (next step).
- Check in the tunnel: 564 vertex programs match the interpreter, `spirv-val` with no failure in 1,330 modules, zero messages from the validation layer.

### 16/11/2026 — Independent review of the day's changes: three fixes
- Four reviewers (read-only) examined the changes since the stutter report, each in one area: cache and helper threads, records and look-ahead scan, texture uploads, translator and saves. Each problem pointed out went through a second reviewer tasked with knocking it down. Result: 3 confirmed, all of low severity; 1 dropped.
- Fixed:
  - **New texture on a card without "descriptor indexing".** Skipping the batch submission for a new texture is only valid when the set of textures can change while in use, which the RTX 4060 allows. On a card without this feature, the batch again goes before any new texture, as it used to.
  - **Texture whose bytes the card has just written.** Without the batch submission, the copy may read the old bytes, and the "fingerprint" taken afterwards may hide the difference forever. Now the fingerprint is taken before the read: at worst, the texture stays one frame old and is re-sent by itself.
  - **Compute program that reads its own address, running at two addresses.** The cache kept a single record per program and it changed address on every run, which could double the wait. Now this kind of program has one record per address. It was latent: none of the 841 captured programs reads its own address.
- Check in the tunnel with validation on: the 428 old records are still valid and zero messages from the validation layer.

### 16/11/2026 — Long run in the city; test pictures without stalling the game
- A 10-minute run in save 10 (city, walking by itself) with all of the day's changes: video memory peaking at 6.08 GB and stable until the end (the same as before), frames almost always between 16.7 and 18 ms.
- The real stutters were the initial load (764 ms) and three of 120 to 190 ms around 100 s, from compute programs that had never appeared before (next time they already come from the cache).
- The run showed a stutter of ~615 ms every 60 s. It was the test tool itself: the picture every minute (`--gpu_save_every`) was read from memory without processor cache, pixel by pixel, which takes half a second for a full image.
  - Now the buffers the processor reads back (pictures, probes, depth copy, translator check, write marks) ask for cached memory.
  - The PNG is saved on a separate thread.
  - The pictures no longer stall any frame. Zero messages from the validation layer.

### 16/11/2026 — A single staging buffer for the textures
- Measuring the parts of the texture upload in the tunnel (60 s): of 1,518 ms, 478 went just into creating each texture's staging buffer (asking the system for memory and mapping it), more than unscrambling (312 ms) and copying the pixels (87 ms).
- Now there is a single 256 MB staging buffer, mapped once, used as a ring: each copy takes the next piece, and only waits if the ring comes around to a piece the card is still reading. Textures above 64 MB (none so far) still create their own.
- Result, same save and duration, without validation:
  - texture upload: 1,518 → 731 ms (creating buffers: 478 → 1 ms; and creating the images also got faster);
  - the frame of the tunnel scene load: 882 → 577 ms (it was 1,870 ms at the start of the day).
- The report at the end of the run now splits the texture time: unscrambling, creating images and buffers, copying.
- Zero messages from the validation layer; a close-up scene (Delsin) appears with all the right textures.

### 16/11/2026 — Textures unscrambled twice as fast
- Most of the game's textures are kept in memory in blocks of 8×8 elements, in a scrambled order; the port puts them into row order before uploading. This was done element by element, with a small copy and the position calculation each time.
- Now each block is walked in the order it is in memory, with a table of the 64 positions and fixed-size copies (1, 2, 4, 8 or 16 bytes), which the compiler does in a single instruction. A test compared the two versions in 150 cases (all element sizes and dimensions that are not multiples of 8): identical result.
- Measurement in save 06 (tunnel), 2 minutes, with a warm cache:
  - the frame of the scene load dropped from 1,578 to 882 ms (textures: 1,028 → 468 ms);
  - frames above 50 ms: from 17 to 6, adding up to 3.3 s → 2.1 s.
- The textures appear right in the tunnel picture.

### 16/11/2026 — Textures uploaded without waiting for the card
- Each new texture made the port send the card the batch of draws being recorded, send the texture's copy and wait for the card to finish everything before going on. In a scene load with a thousand textures, that was a thousand full waits.
- Now the copy goes in the card's queue and nobody waits: the queue order and the copy's barriers already put it between the draws before and the ones after. The staging buffer of each copy is released when the card says it is done (up to 32 copies and 256 MB in flight).
- A new texture gets its own image, so it no longer needs to send the batch first. That remains only for an already uploaded texture the game changed (the earlier draws have to see the old pixels).
- Measurement in save 06 (tunnel), 2 minutes, with a warm cache:
  - frames above 50 ms adding up to 4.4 s → 3.3 s;
  - wait for the card in these frames: 144 → 57 ms;
  - worst frame (the scene load): 1.87 → 1.58 s.
  - What is left is processor work: unscrambling about a thousand textures (about 1 s in that frame).
- Zero messages from the validation layer.
- Effect of the UBNORM texture change: the game rewrites 6 of them every frame, and now they are re-sent (about 50 per second). They are small (16 KB).

### 16/11/2026 — Backup copy of the saves
- Before the game changes a save (when it mounts it for writing, or when it deletes it), the port copies the save as it is to `local\user\savedata-backup\CUSA00004\<save>\<data e hora>`.
  - At most one copy every 5 minutes per save; the 10 newest of each are kept (`--save_backups=N` changes the amount; 0 turns it off).
  - The game never sees these copies. If the port damages a save, the copy can be put back by hand.
- Checked in a run on the pier: the game mounted the two automatic saves for writing, each one was copied first, and the copy is identical to the original save (same files, same content).

### 16/11/2026 — New compute programs: seen earlier, made in parallel
- When the game hands over a batch of commands, the port now goes through it once before running it. There it finds the compute program dispatches nobody has made yet and sends all of them to the helper threads at once. Before, they were made one after the other, on the game's thread, when execution reached each one. Now the wait becomes roughly that of the slowest program, not the sum of all.
  - It applies to the programs without textures (the particle ones, most of them), whose translation only depends on the registers. The others are still made on the spot.
  - The helpers take these programs before anything else, because the game's thread is going to stop for them; the drawing pipelines come afterwards (a draw is only left out for a few frames).
- Measurement in save 06 (tunnel), 2 minutes, with an empty cache and the driver forced to compile everything from scratch (the worst case, as in a new installation):
  - before: 37.5 s waiting for compute pipelines; worst frames of 5.9, 5.5, 4.5 and 4.3 s;
  - now: 17.3 s; worst frames of 2.8, 2.0, 1.2 and 1.1 s.
  - With the cache already full, the wait stays close to zero.
- Cost: going through the batches first takes 0.2 ms per frame on the pier. Zero messages from the validation layer.
- The end of the run says how many programs were seen early and how long that took.

### 16/11/2026 — "UBNORM" textures and the list of textures read as zero
- The log now says, once per texture, which one cannot be read (read as zero) and which pixel program reads it. On the pier there were 10:
  - 6 noise textures of 64×64 with two 16-bit channels in the "UBNORM" format, read by two material programs. The game rewrites them every frame;
  - 4 in the "2D tiled" memory layout (or in layout 0), which the port does not read yet: two image stacks (one of 2048×2048 with 32-bit float, another of 1920×1080 with 8 bits) and two images drawn by the game read before they exist (in the first frame).
- UBNORM is an unsigned number read as -1 to 1 (twice the 0-to-1 reading, minus one; the old build converts the same way). The PC card does not have this format. Now the port converts the values when uploading the texture and keeps it in the equivalent signed format (SNORM), for 8 and 16 bits per channel. The 6 noise textures are now read, and 4 unusable ones are left. Zero messages from the validation layer; the pier looks the same.
- Tool: with `--gpu_save_all=1`, the 16-bit float images are also saved raw (`.bin`, 8 bytes per pixel), because PNG cuts off everything above 1. That is how we saw that the light image arrives smooth at the final tone adjustment: in the sky, 80 different values in 90 rows.

### 16/11/2026 — Compute programs 26% faster to compile (aligned read)
- Each program now records in the log how long the driver took to create the pipeline. In a run with everything new to the driver, the time grows faster than the program's size: 10 thousand SPIR-V words take about 50 to 80 ms; 30 thousand, 330 ms; 60 thousand, 880 ms; 84 thousand, 1.3 s.
- What weighed most: every whole-word read through buffers (`buffer_load_dword`) used a routine that accepts a misaligned address (two reads, shifts and a choice), and the driver copies this routine into every place that calls it, up to about 460 times in a big program.
- According to AMD's manuals for this GPU generation, in a whole-word read the two lowest bits of the address are ignored: the read is always aligned. The old build reads this way, and our interpreter already did this in the scalar reads. Now word reads through buffers are a single aligned read, in the translator and in the interpreter. Bytes and half-words are still read at any address.
- Result (the same 254 tasks prepared from scratch by the driver, save 06): average from 247 to 183 ms per program, and from 1,332 to 829 ms for the biggest. Total time of the helpers: 76.6 s to 53.5 s.
- Check:
  - 502 vertex programs match the interpreter;
  - `spirv-val` with no failure on 1,048 new modules;
  - zero messages from the validation layer;
  - the pier looks the same as before.
- Found in the pictures, already there before this change: compared with the old build's picture, the port's image has strong color bands (sky and surfaces "posterized").
  - In a column of the pier's sky, the port has 10 shades of red (218 to 227), and the old build 32 (196 to 227): the port's gradient is 3 times flatter.
  - The light image (16 bits) arrives smooth at the final tone adjustment stage (number 113 on the pier), and the bands are born there.
  - Checked and right in this stage: the 4×4×4 3D color table (read with interpolation), the 64×64 noise that hides bands (±0.5/255) and the color write in half precision.
  - Main suspicion, not confirmed yet: exposure too high (9.85 on the pier), coming from the automatic brightness measurement. That would push the sky into the flat part of the tone curve. What measures it is the compute program `0x10edad7200`, which weights the center of the screen with 64-bit math and adds up the group through shared memory; reading the code showed no translation error.

### 16/11/2026 — Cache of compute programs (shaders before playing)
- The port keeps each compute program the game uses in `local\cache\compute\` (outside git, because it is the game's code). Each file has a copy of the code and of the state the translation depends on, and the name comes from a digest (hash) of all that.
- On the next start, as soon as the card receives the game's memory, the helper threads translate these copies and create the pipelines while the game loads. They are the same threads as for the drawing pipelines, and the drawing ones still go first.
- When the game asks for one of these programs, the pipeline is already ready. If no helper has started yet, the game's thread does it on the spot; if one is doing it, it waits for it. It never takes longer than before.
- A compute dispatch is never skipped while the pipeline is not ready, unlike the draws. What it writes may be needed forever (for example, a particle list built only once). The old build and the other emulators also wait.
- The name of each translated program carried the address where the game loaded it. But the game loads the same program in several places (a particle program appeared at 6 addresses in one run), and each copy became a new program for the driver, compiled from scratch.
  - Now the name is the program's own identifier (for example "cs_5B1E2375").
  - A copy in another place uses the same pipeline already made, without calling the driver: 49 copies in a 2-minute run.
  - Only the programs that read their own address (`s_getpc`) still apply only to that place.
- Measurement in save 06 (tunnel), 2 minutes each. In the first two runs the driver was forced to compile everything from scratch (test option `gpu_spirv_salt`), as after a change in the translator:
  - without the cache: 37.5 s with the game stopped waiting for compute pipelines, and the scene load stalled for 2 to 5 s several times;
  - with the cache: 12.8 s, all from 41 programs that had never appeared. The scene load had no pipeline wait at all (246 programs ready from the cache, no wait for a helper);
  - with the cache and the driver already knowing everything (normal use): 0.6 s, from 7 new programs.
- Check:
  - 457 vertex programs match the interpreter;
  - `spirv-val` with no failure on 957 new modules;
  - zero messages from the validation layer, also in the run with the cache.
- Options:
  - `--gpu_shader_cache=0` turns off the cache;
  - `--gpu_spirv_salt=N` (tests) makes the driver compile everything again;
  - with `--shader_dump=1` the cache prepares nothing, so that every program is translated (and saved) where the game asks for it.
- Still missing:
  - the programs that appear for the first time still stall, from 150 ms to 1 s each;
  - the drawing pipelines, which are already made off the game's thread, do not go into the cache. The first time, the draws are left out for a few frames.

### 16/11/2026 — Stutter report: the cause is the creation of compute pipelines
- Every frame above 50 ms now appears in the log with what took it: translation of new programs, creation of compute pipelines (done on the spot, on the game's thread), texture uploads and waiting for the card.
- A 4.5-minute run in save 06 (tunnel, walking by itself): almost all of the stutter time is the creation of compute pipelines. Examples: 5,097 ms of 5,136 ms (14 new programs), 4,916 of 4,955, 3,381 of 3,412, and dozens of 150 to 1,100 ms. Translation (1 to 36 ms), textures and waiting for the card add up to little.
- NVIDIA's driver keeps on disk what it has already compiled (after that, ~1 ms per pipeline), but the change in the size of the texture array made everything new to it. On a new installation, that is what happens the first time of each effect. Next step: create the compute pipelines off the game's thread, and create before playing the ones already seen (the "shaders before playing" decision in `docs/PROJECT.md`).

### 16/11/2026 — Sound check (no change in the code)
- In the long runs (10 saves, 10 minutes each), the sound played the whole time, without a single audio frame lost. The loudest volume every 10 s follows the scene:
  - peaks of 0.78 and 0.93 in the car scene with Reggie (siren and speech);
  - up to 0.73 in the tunnel;
  - from 0.05 to 0.3 in the calm scenes.
- The PS4's audio decoding library (Ajm), which in the port does not decode anything yet, is not missed in these scenes: in all the runs the game only starts it and registers the module, without ever asking for a decode. It decodes its own audio.
- Not verified: the quality (only by listening) and whether some scene further on asks Ajm for decoding. If it does, the log shows the call.

### 16/11/2026 — Save texts kept (param.sfo)
- The game writes, at each save, the texts the save list shows: title ("inFAMOUS™ Second Son"), subtitle (for example "(Autosave) Aftermath (Protector) - 4%"), detail and a number of its own. The port accepted them and threw them away.
- Now they go into each save's `sce_sys\param.sfo`, in the PS4 format (PSF), the same file the old build writes. The other fields that already exist in the file (account, size, game title) are kept. And the game's save search (`sceSaveDataDirNameSearch`) returns these texts, which is where the "Load" menu reads from. The F7 saves, which come from the old build, already carry their own.
- Checked: the automatic saves of a run got a `param.sfo` with title, subtitle, detail and folder; the old manual save kept the old build's file, intact.
- System save window (`sceSaveDataDialog*`): the game imports five functions (Initialize, Open, UpdateStatus, GetResult, Terminate), and the port had none (the old build's loading stopped at "save first?"). Now they exist. Since there is no window on screen yet, opening ends right away with the most common answer (OK, or YES to a question), and the log records the text the game asked. That way, when it shows up in the load menu, we can see what was asked. Not exercised yet: the test runs do not go through this menu.
- Still missing: the size of the saves in the search and the backup copy.

### 16/11/2026 — Frozen screen report
- A watchdog checks every second how many frames the game has sent to the screen. If the number stays still for 10 s, including before the first frame, the log gets "no picture to the screen for 10 s" and where each game thread is at that moment (the same snapshot as the end by timeout), once per stop. When the frames come back, the log says after how long.
- It serves to find the 34 s delay that sometimes happens before the first frame: next time, the log shows where the game was waiting.
- Checked: in a normal run it stays quiet; with the limit lowered to 1 s (only in the test), it fired at 1.37 s with the 18 threads and reported the return 1 s later.

### 16/11/2026 — Indirect draws of "quads" (particle squares)
- The ~24 indirect draws per frame that were still left out in the city were all of "quads" (4 vertices per square, the typical particle format), with and without an index list. The PC card does not have "quads", and only the card knows how many there are.
- Now, right before such a draw, a small compute program of the port itself runs on the card and rewrites the arguments as a triangle draw (6 indices per square):
  - without an index list, the draw uses a fixed list (0,1,2, 0,2,3, 4,5,6...);
  - with a list, the small program also expands the game's indices into triangles, in a 32 MB scratch buffer.
- Result: in the city, 150 indirect draws and dispatches per frame and none left out; in save 05, 284. Zero messages from the validation layer (city, 120 s).

### 16/11/2026 — Pixel programs that keep values in the group memory
- The two pixel programs refused in the long runs (saves 04, 05, 06) do the same as the city's particle programs. They keep values that do not fit in the registers in the group memory, each thread in its own slot, chosen by the thread number (`v_mbcnt` with mask -1, addresses 0, 0x100, 0x200 and 0x300 further on), and read them back later.
- In a vertex or pixel program, the port models one thread per invocation. So this slot becomes private memory of the invocation itself (1,024 words). The group memory of the compute programs is still the group's. Atomic operations and global storage (GDS) outside the compute programs are still refused: they have not appeared yet.
- Check in save 06: the program is translated, the module passes `spirv-val` (1,224 in total), zero messages from the validation layer, 507 vertex programs match the interpreter.

### 16/11/2026 — Indirect draws and dispatches; texture slots; long runs
- **Long runs (step 5 of the plan).** Saves 01 to 10 ran for 10 minutes each, with the character walking by itself from 40 s (`pad_walk`), one picture per minute and the video memory measured every 10 s (`out\long_run.ps1`, results in `out\long\`). In all of them:
  - 16.7 ms per frame most of the time (the game's 60 cap), with peaks when something new appears (up to 151 ms in the tunnel and 274 ms in the city, program compilation);
  - video memory of 5.6 to 6.0 GB in total (the port uses about 4.8 to 5.2), not growing after the start;
  - pipelines up to about 2,200 in the city, without the variant explosion iss_pc had.
- **What the runs found:**
  - The texture slots (2,047) ran out: at 52 s on the pier walking, at 55 s and 41 s in the city. In the end, up to 3,764 textures appeared white or black (newspaper boxes with black squares, for example).
  - The game makes **120 to 310 indirect draws and dispatches per frame** (save 05 and city), and the port made none. It only drew DRAW_INDEX_2 and DRAW_INDEX_AUTO. The indirect draws (the count comes from memory, written by a compute program), DRAW_INDEX_OFFSET_2 and the indirect dispatches were counted and thrown away. It is the typical way of drawing particles and effects generated on the card. Found by the independent code review.
  - Two pixel programs are refused because they use the group memory (`ds_write`, saves 04, 05, 06).
  - The infirmary and almost all scenes use occlusion queries (82 thousand in 10 minutes in the infirmary). This corrects the earlier record, which said only save 05 used them: the earlier short runs did not get there.
- **Indirect draws and dispatches**, the shadPS4 way: the card reads the numbers straight from the copy of the game's memory it already keeps, without waiting for anything, and draws with `vkCmdDrawIndirect`/`vkCmdDrawIndexedIndirect` and dispatches with `vkCmdDispatchIndirect`. The argument table comes from the SET_BASE packet; the index buffer comes from INDEX_BASE, INDEX_BUFFER_SIZE or from the last DRAW_INDEX_2. The simple and "multi" forms (several in one call) apply, as do DRAW_INDEX_OFFSET_2 and the indirect dispatch of both queues (graphics, by offset; compute, by address). Still left out, counted in the log ("not drawn"): the indirect draw with its own draw count in memory (DRAW_INDEX_INDIRECT_COUNT_MULTI) and the indirect ones of "quads"; they are about 24 per frame in the city.
- **Texture slots:**
  - the programs' texture array went from 2,048 to 8,192 slots. In the city about 4,500 are in use and only 11 textures refused (unreadable), against 3,764 before;
  - the port now keeps the memory and view of each image. When the slots run out, or when the textures go over 2 GB on the card, it first gives back the ones no draw has asked for in the last 5 s: it deletes the image and gives the slot to another one. The refused ones are tried again every 5 s;
  - with 2,048 slots the city kept swapping nonstop (640 swaps in 3 minutes). With 8,192 there was no swap at all;
  - since the array size goes into the translated programs, the driver recompiles everything once (first ~100 s heavy on the first run).
- **Fixes confirmed by the independent review** (23 agents, read-only, each finding checked by two skeptics):
  - occlusion: the counts now reach the game in the order they were made. Before, an old count could overwrite a new one, because of the order in which the command batches are reused. The results are read as soon as the batch ends, and each query keeps the number of the run that gave its count;
  - occlusion: a query whose slots had already been read before the closing flush lost its count;
  - the indices of the "quads" were treated as free in a window in which the batch that still read them had not been sent.
- A one-time warning in the log when a compute program writes into a "per thread" buffer (ADD_TID/SWIZZLE bits of the descriptor, the PS4's way of keeping scratch memory), which the port does not place that way. It did not appear in the runs.
- Periodic log line: slots given back, indirect draws and dispatches per frame, and the ones left out.
- Check: zero messages from the validation layer (save 05, 110 s; save 10, 120 s), 574 vertex programs match the interpreter, 1,335 modules pass `spirv-val`.

### 16/11/2026 — Particle sorting without the group's halves running over each other
- Program A16FA93A (it runs in all the tested saves, from ~13 s on) sorts the particles of each group of 64. It is a "merge sort": each pass reads the items all 64 threads wrote in the previous pass, alternating between two buffers, without any barrier. On the PS4 the 64 threads of a group move in lockstep, and this works. On an NVIDIA card the group moves in two halves of 32, and one half can read before the other writes: the order comes out wrong and the particles flicker. It is the same program as shadPS4's PR #5310 ("particles flickering on cards that are not AMD").
- Fix, only for this program (recognized by name, with a group of 64):
  - a barrier after each buffer write;
  - for all threads to reach these barriers together, each branch of the program is now decided by the whole group, as the PS4's 64-wide "wave" decides, and not by half. Each thread puts its answer in a word of the group memory, all wait and all read; there are three words in rotation, one barrier per decision.
- Check: the module passes `spirv-val` (17 group decisions, 3 write barriers, 1 at the start), the validation layer gives no message, 971 vertex programs match the interpreter, and the game keeps running without hanging. Speed on the pier: 17.1 ms per frame with and without the fix.

### 16/11/2026 — Check: what the game's CPU reads back from the card
- Exposure (function 0x171610 of the executable): each frame it adds up the luminance measured by the card, block by block of the screen (625 blocks, in a buffer described by a card descriptor), from the previous frame and without waiting, and calculates the exposure. Measured in the port, on the pier: the buffer arrives with 225 values other than zero, which change from one frame to the next. The compute programs' writes come back right to the game's memory.
- Particle control blocks (0x3f3ed0) and mesh "fitting" for collisions (0x3fed00): they read the particle area, written by the compute programs, through the same path.
- Producer → consumer pair without a wait packet (Castlesea's finding): the port only put a barrier between two compute programs when the game asked.
  - Measured with the PC free, on the pier, in alternating runs: a barrier after every program that writes memory costs about 5 ms per frame (17–20 → 22.6–24.5 ms; 600 barriers per frame).
  - I tried a finer rule: a barrier only when the next program reads or writes a range the earlier ones wrote. It did not help (536 barriers). The particle programs all write the same big buffer, each in its own part, and the descriptor's range cannot tell them apart. That is why Castlesea needed a hand-checked list.
  - Decision: the barrier goes in before the known consumer, program 03E4B72E (which reads what E902349D wrote), at practically zero cost. Programs are now recognized by the name they have in the game's shader files (the first hash of the "OrbShdr" description after the code), the same name the other ports use, and this name appears in the log of each compute program.
- Periodic summary of the port (every 10 s): a new line with the texture slots in use (flat and volume), textures seen, MiB uploaded, textures without a slot, pipelines made, drawing images and compute programs. It is for the long runs of the next step.

### 16/11/2026 — Occlusion: the glow of lights according to what is in view
- How the game asks (facts from the old build, checked in the port): it zeroes a memory block and sends the EVENT_WRITE "dump counters" packet (type 57, ZPASS_DONE index) at the start of the block. Then it draws a small shape in the place of a light, writing neither color nor depth, and sends another dump 8 bytes further on. The PS4's card writes 8 64-bit counters, 16 bytes apart, with bit 63 marking "written". Later the CPU reads `fim − início` (end − start).
- In save 05 (the D.U.P. checkpoint at night) there are 8 blocks per frame, in pairs. The even block measures the part of the shape the depth lets through (0 to 8 samples); the odd one, with the depth test off, measures the whole shape. The glow of each light comes from the visible ÷ total ratio. In the other tested scenes (infirmary, pier, city by day, bridge, Reggie's car), the game asks nothing.
- Before, the port ignored the packet: the blocks never became "written". Besides, it discarded the test draws, because they write nothing.
- Now:
  - each dump is answered with the counters marked as written;
  - the draws between the two dumps are really drawn, each inside a Vulkan occlusion query (counting samples, `occlusionQueryPrecise`);
  - the result is not waited for: the closing dump gets the last value the card already gave for the same query (one frame earlier), as in the old build;
  - a query is identified by the block and by its first draw, because the old build found that mixing queries of the same block makes the headlights flicker.
- There are 32 query slots per command batch, zeroed at the start of the batch and read when the batch is used again (it has already finished on the card).
- Result in save 05: the lamps in view get a halo, and so does the tower's red light. At the end of the run the log shows how many queries, counted draws and visible results there were. With validation on: 5,998 queries and zero messages.

### 16/11/2026 — Thread number in the compute programs (city particles)
- Survey of the 763 compute programs the game used in saves 01, 01b, 03 and 05 to 10 (45 s each). With `--shader_dump=1`, the code of each translated program is now kept in `local\captures\gcn\`, with the group size and the group memory size in the name.
- On the PS4, 64 threads move together, in lockstep. On an NVIDIA card they move in two groups of 32. The worry was the game exchanging data between threads counting on this lockstep (shadPS4's particle flicker, PR #5310). What the programs actually do:
  - the 625 `readlane` read values kept earlier with `writelane` in a fixed slot, and the port already got this case right;
  - of the 8 programs that use the group memory, 2 have the game's own barriers. The other 6 (city particles, simplex noise) keep there values that do not fit in the registers, each thread in its own slot, chosen by the thread number (`v_mbcnt` with mask -1).
- The port answered 0 as the number of every thread. The 64 threads of a group wrote to the same slot and erased each other's values. Now, when the mask is a constant, `v_mbcnt` gives the real thread number (0 to 63, by its position in the group), as on the PS4 and in shadPS4. With a mask from a register (the case of the particle counter, DS_APPEND), it stays the same.
- These programs appear in saves 06 to 10 (city). Check in save 10: 608 vertex programs match the interpreter, 1,286 modules pass `spirv-val`, zero messages from the validation layer.
- Not verified yet: buffer writes that another thread of the same group reads right after (the PR #5310 case). A simple filter flags 137 programs, most by mistake (the same register holds different descriptors over the program). Left for the comparison with the old build (step 4), if a flickering particle shows up.

### 16/11/2026 — Writes through the buffer format; refused programs kept
- The list of "programs without translation" in the 16/11 check was out of date. DS_APPEND, V_WRITELANE and operation 374 had already been translated since 15/11 01:36. The "strange" instructions (0xff800000, 0xdc833c89 and others) only appeared in the runs with corrupted memory, which has already been fixed. In today's tests only one was left: `buffer_store_format_xyz` (0xe0182000).
- It is in a compute program of the infirmary (the October manual save): it reads the color of each item of a list, multiplies it by the color of a texture and writes it back as three floats. Now it is translated.
- Writing through the buffer format (`buffer_store_format_x/xy/xyz/xyzw`) now converts to the format the buffer declares: 32 bits copied straight; 8 and 16 bits converted (normalized, scaled, integer, 16-bit float) and written only into the part of the word that is theirs. Before, the `_x` form always wrote a 32-bit word. Two infirmary programs write 16-bit numbers this way: half the items landed in the wrong place and erased the neighbor. Checked: now each word comes out with both numbers (`023e023e`).
- 8- and 16-bit writes (`buffer_store_byte/short` and the converted ones) now use two atomic operations: two threads writing parts of the same word at the same time no longer erase each other.
- The packed formats (10-11-11, 10-10-10-2...) are not converted: if a program writes into a buffer like that, the log warns.
- With `--shader_dump=1`, the code of every program the translator refuses (or that writes in a format that is not converted) is kept in `local\captures\refused\`, ready for `tools\gcndis.py`.
- `gpu_trace_dispatch` also shows the written words in hexadecimal.
- New test save: `01b-enfermaria-outubro` (only the October manual save, where this program appears).
- Check: 187 vertex programs match the interpreter, 419 modules pass `spirv-val`, zero messages from the validation layer.

### 16/11/2026 — Fix: "Continue" opened an old save
- The game asks for the save list from newest to oldest and continues from the first. The port dated each save by its folder, but Windows only changes a folder's date when a file is created or deleted, not when the game rewrites the save; and a copied folder gets the time of the copy. So the port could make the game continue from an old save.
- Now a save's date is that of the newest file inside it (the save itself changes with each write; a copy keeps the files' dates).
- Found with the new test save `04-carro-com-reggie` (the owner's save in the old build, before the car scene with Reggie): the port opened the October manual save, in the infirmary; with the fix, it opens the most recent automatic save, like the old build.
- The game copy and the old build moved to `D:\Games\inFAMOUS-Dev-legado` (done by another session); `local\ssn.cfg` already points there.

### 15/11/2026 — F7 key in the old build: picture + save for the port's tests
- New small program `save-capture` (`tools\save-capture\`): it opens the old build through the usual shortcut and, with the game in front, the **F7** key saves a picture of the screen and a copy of the three save slots in `local\test-saves\NN-f7-<data>_<hora>\`, with a `LEIA.txt`. Two high beeps = it worked; a low one = it failed (reason in `local\test-saves\save-capture.log`).
- The picture comes from Windows' screen duplication (what the monitor shows), cropped to the game's area; if that fails, from the regular screen copy. If the game is writing a save at that moment, the copy is redone until it comes out the same.
- F7 was chosen because it is free in both builds (the old build uses F1–F5 and F8–F12).
- New shortcut on the desktop: "inFAMOUS Dev (F7 guarda save)". The old build was not changed.
- Test: with a fake window in place of the game, the picture, the save copy and the LEIA came out right. The key path itself (F7 with the game in front) has not been tested with the real game yet.

### 15/11/2026 — Memory corruption fix; look at memory on a helper thread (pier 17–19 ms, infirmary at the 60 cap)
- **Memory corruption (important).** In a test walk the image got completely garbled, the card started taking 400 ms per frame and the game began drawing with "garbage" programs: the game's memory had been corrupted. Likely cause: when a compute program writes to memory, the card gave back to the game the whole 16 KB piece around it, including bytes it did not write, erasing what the game had written there in the meantime. With the previous change (the end of the call no longer waits for the card) this became much more likely. **The version published before (`11b7278`) has this risk.**
- **Fix:** each write of a compute program also marks the 64-byte line it touched (one byte per line, in an area of its own), and the card gives back only the marked lines. Two attempts along the way, dropped: marking with bits and an atomic operation made the compute work at the start of the frame 6 times slower; the first version with bytes made the screen black (the new area was missing from the binding description, and the Vulkan validation flagged it). In the final version the copy is done in contiguous stretches, and the cost went back to what it was.
- **Look at the whole memory on a helper thread.** The search for the pages the game wrote in the whole memory (2.2 ms) is now requested as soon as the frame goes to the window, while the game prepares the next one; the first batch of the next frame waits for it to finish (so no batch misses a page it found). Option `--gpu_early_whole_look` (on).
- **The frame's last batch no longer waits for the card:** the interface quads' indices are only reused when nothing else in flight reads them.
- **Check:** translator 959/959 programs equal to the interpreter; Vulkan validation 0 messages; spirv-val on 2017 programs, all valid; six 95 s walks without corruption.
- **Measurements:** pier (save 03) 17–19 ms per frame depending on the compute work of the moment; infirmary (save 01) 16.7 ms, the game's own 60 cap.
- **Stutters found in the tests (the owner did not use the PC):** (1) ~1.6 s on the first frame after loading; (2) ~0.4–0.5 s when a new effect appears: the port builds the compute program on the spot, on the game's thread; (3) the PNG pictures of the test tools (0.6 s, only in the tests). (2) is the next one to solve.
- **Tests separated from the owner's sessions:** the tests now use the `local\user-test` folder and write logs to `local\logs\tests`, and do not run if the port or the old build is open.

### 15/11/2026 — Speed: the end of each game call no longer waits for the card (pier 22.8 → 19 ms)
- **Where the time went.** The game waits for the card to finish everything before showing each frame. The first ~8 ms of the frame were the game's compute calls, and at the end of each one the port stopped until the card was done. The graphics part only started at 8.3 ms and, from there on, the card is what limits. That is why cutting the port's work in the graphics part did not change the frame.
- **What changed.** At the end of a call, the port gives control back to the game right away. A helper line waits for the card and only then does the writes that tell the game "the card got here", in order, as the PS4's card does by itself. Only whoever needs the result waits. Option `--gpu_deliver_late` (on by default). A test with no delivery at all made the game hang while loading: the game really does wait for these results.
- **Compute memory barriers.** What a compute program writes only holds for the next command after a barrier. Before, the wait at the end of each call hid its absence. Now the port puts the barrier where the PS4 puts it: between compute programs when the game asks (wait and cache flush packets) and always before a draw. There are 12 or 13 per frame.
- **Cheaper search for written pages.** Windows prepares the whole answer list at each question; the port now offers only the size the asked range can have (5.1 → 3.9 ms per frame).
- **Measurements:** pier (save 03) 22.8 → 18–19.5 ms in four runs, about 53 frames per second; infirmary (save 01) 18.2 → 17.8 ms. Same images; Vulkan validation with 0 messages.
- **Finding:** in one run the game took 34 s to the first frame, with nothing in the log (it may be the "sometimes it does not open"). Cause not found yet.

### 15/11/2026 — Check walking around the pier
- New test option `--pad_walk=N`: from second N the port pushes the left stick forward and turns the camera slowly, to see the world from several angles hands-free.
- Walking 100 s around the pier (save 03): sheds, nets, barrels, the crane, the water with the posts and the lighthouse appear with no obvious defect, with "Press ✗ to jump" and "GO TO LONGHOUSE" on screen. Reference pictures from these angles are missing for a point-by-point comparison.

### 15/11/2026 — Check: the video intro scene plays whole
- New game without a save, pressing X automatically every 10 s (`--pad_cross_every=10`): the video intro (1920x1080) plays from start to end, with 1,690 decoded images and none black: forest, "A Sucker Punch Production", landscapes, the army truck. Then the game starts at the poster with Delsin.
- **Finding:** right after that the game asks "Hold Wireless Controller Sideways", the graffiti tutorial, which uses the controller's motion sensor. The port always sends the controller as still, so a new game stops there. Noted with the controller (still, for now).
- **False alarm, corrected later:** the 0.6 s frames every 15 s were from the test tool itself (`--gpu_save_every=15` saves a PNG picture of the screen, which takes 0.6 s). Without it there are no such stutters.

### 15/11/2026 — Milestone 5: vibration on the DualSense
- When the game asks for vibration, the port turns on the DualSense's two motors (the strong one, on the left, and the light one, on the right), by cable or Bluetooth, in the controller's public format (over Bluetooth with the checksum the controller requires).
- The motor command uses its own connection to the controller, so as not to wait for the button reading.
- **Not yet tested with the controller connected.**

### 15/11/2026 — Fixes from the first hands-on test (Alt closed the game, slow mouse)
- **Gabriel's test:** sticks and mouse work. Alt closed the game (three times), the mouse was not sensitive enough and sometimes the game did not open from the command.
- **Alt.** The routine that handles the window, when dealing with Alt (and the click and the loss of focus), ended without giving an answer back to Windows and fell into a stop point: the port closed. Now every message not handled goes to Windows' default handling, and Alt alone does not open the window menu.
- **Mouse.** Almost 3 times more sensitive, and adjustable: `--mouse_sensitivity=N` (default 16).
- **"Sometimes it does not open".** Cause not found yet; the log of each run was erased by the next one. Now the port keeps the logs of the last 5 (`local\logs\ssn.log`, `ssn.1.log` ... `ssn.5.log`), to find the cause next time.

### 15/11/2026 — Milestone 5: DualSense read directly
- The port looks for a DualSense (or DualSense Edge) connected by cable or Bluetooth and reads the buttons, sticks and triggers straight from the controller (as a Windows HID device, without a program in between). It is looked for every few seconds, so it can be connected with the game open. The buttons of an Xbox controller, the keyboard and the mouse still work alongside.
- The DualSense data format is public (the same one Linux uses); over Bluetooth, the port asks once for the calibration report, which makes the controller send the full data.
- **Not yet tested with the controller connected** (in today's runs the DualSense was off). Vibration, light, gyroscope and touchpad (only the click) not yet.

### 15/11/2026 — Milestone 5: mouse to look around
- A click inside the game's window captures the mouse (it disappears and stays inside the window); Alt, or switching windows, releases it. With the mouse captured, moving the mouse tilts the right stick (the camera turns), the left button is R2 (shoot) and the right one is L2 (aim). The movement is read straight from the mouse (Windows "raw" input), without the cursor's acceleration.
- **Not yet tested by hand** (the test runs do not move the mouse); the sensitivity is a fixed value for now.

### 15/11/2026 — Milestone 5: the game's sound comes out of the PC's speakers
- **Before.** The port kept the pace of the game's sound (which makes the game run at the right speed), but threw away the samples.
- **Change.** The game mixes everything into a main 8-channel stream at 48 kHz. The port merges the 8 channels into stereo (front, center and the surrounds added with weights; the separate bass is left out), applies the volume the game asked for and sends it to Windows' default sound device (WASAPI, which comes with Windows; Windows converts to the device's format). The pace is still that of the port's clock; what does not fit in the device's buffer is discarded instead of holding up the game. The controller's speaker (a second stream, mono) does not play yet.
- **Result.** The opening music plays: 481,280 samples in 10 s (48 kHz), none discarded.
- `--sound=0` makes the port silent (for test runs); every 10 s the log says how much played and the loudest volume.

### 15/11/2026 — Milestone 5 begins: controller (Xbox and keyboard); the new game works
- **The "new game" was not broken.** Without a save, the game shows the title screen with "✗ Continue" and waits for someone to press X. The port handed over an idle controller (no button, ever), so it waited forever.
- **Change.** The PS4 controller the game sees now receives what the player does with an Xbox controller (the Windows standard, XInput, which comes with Windows) and with the keyboard, while the game's window is in front. Both work at the same time. Keyboard: W A S D = left stick, arrows = right stick, Enter or Space = X, Backspace = circle, R = square, F = triangle, Q / E = L1 / R1, Z / C = L2 / R2, Shift = L3, Ctrl = R3, I J K L = d-pad, Esc = Options, Tab = touchpad. Motion and touch are still idle.
- **Result.** Without a save, pressing X: title screen, opening text ("Seven years ago..."), and the intro starts (the truck in the forest).
- For hands-free tests: `--pad_cross_every=N` presses X for a quarter of a second every N seconds.
- **Not yet:** PlayStation controller (DualShock 4 / DualSense) directly, vibration, light, motion and touch.

### 15/11/2026 — Milestone 4: the game's videos appear (real H.264 decoding)
- **First, to understand.** A three-part read: the game's video player (in the disassembly), the old build and the H.264 decoder Windows already has. The game's videos are pure H.264 (`movies/<pasta>/<nome>.bsf`). The game hands over one piece at a time and reads back only three fields: whether an image came, the width and the height. It builds two textures with each image (brightness and color), waits for the images in display order, without missing any, and at the end asks for the ones stuck in the decoder. It keeps the time itself (29.97 images per second). Kinds of video: opening and scenes at 1920x1080, TVs in the world at 256x144 and 640x360, interface at 544x304.
- **Change.** The port passes each piece to Windows' H.264 decoder (Media Foundation, in software, nothing to download) and copies the finished image into the format the game expects. If Windows does not have the decoder ("N" editions without the media features), the port goes back to the black images from before, with the video keeping its length, and warns once in the log.
- **A detail that cost a test:** Windows' decoder refuses an output sample it has already used once; each image gets a new one.
- **Result.** The opening video appears (the 308 images decoded, none black): "Sony Computer Entertainment presents", the Sucker Punch logo. The infirmary TV shows the news. The frame time does not change (the video is decoded on the game's own video thread).
- Test outside the game: `src\tests\h264_selftest.cpp` reads a game video and counts the images (the opening: 309 images).

### 15/11/2026 — Milestone 4: the infirmary scene (and other indoor ones) no longer comes out white
- **Symptom.** In test scenes 01 and 02 (the Akomish infirmary, at night) the image came out entirely white, with only the logo and the subtitles. Before, this looked like a news video; it was not.
- **How it was found.** The 3D scene was drawn in full (the port showed the right image without the final stage). What made everything white was the stage that adjusts brightness and colors at the end of the frame. Comparing this stage's constants on the pier and in the infirmary, the difference was a second color table (a 32x32x32 3D texture) the game only uses in indoor scenes. The port had only 16 slots for 3D textures, the game uses 22, and the one left over was replaced by the fallback texture, which is white. The white color table made the whole image white.
- **Change.** 256 slots for 3D textures, and a warning in the log if any kind of slot runs out.
- **Result.** The infirmary appears as in the reference picture (lamp lighting, curtains, the bed). In scene 01 the frame takes about 17 ms (58 frames per second).
- **Checked:** 971 of 971 vertex programs match the interpreter; 2,089 translated shaders pass the official validator; zero messages from the Vulkan validation layer.
- **New tools:** `--gpu_trace_dispatch=0x<endereço>` lists the textures a compute program reads and the beginning of what it writes; the draw trace shows the first bytes of each texture and the numbers of the constant tables.

### 15/11/2026 — Milestone 4: speed, 13th round (programs with loops translated as real loops)
- **First, to understand.** A three-part read: our translator, a survey of the game's 568 programs already captured, and how the old build and other translators organize the flow. Of the 568, 91 have loops (172 loops in all), and all have the simple form: one entry, one back edge, at most two levels one inside the other, no irregular flow. Until now the port translated any program with a loop as a repeated block choice (a "switch" inside a loop), in which any block can come after any other. That way the card has to keep all of the program's values alive all the time, and does not know where the pixel groups come back together.
- **Change.** Each loop of the game becomes a real loop in the card's program, and what is inside and outside it follows the program's own order, each stretch guarded by a "reached" mark, the way the programs without loops were already done. The idea of using marks instead of jumps comes from Erosa and Hendren's goto-elimination technique, used in similar translators. Each pixel goes through the same stretches in the same order as before, so the result is the same. The safety limit against infinite loops now counts loop iterations (65,536 in the program), not stretches (the old one could cut off the lighting with many lights). `--gpu_structured_flow=0` goes back to the old form.
- **Result.** The lighting dropped from 3.6 to 1.85 ms and the card's work per frame from 15.4 to 12.3 ms. The frame on the pier dropped from 25 to 22 ms (45 frames per second); in scene 01, from 19.8 to 17.1 ms.
- **Checked:** 971 of 971 vertex programs match the interpreter; 2,087 translated shaders pass the official validator; zero messages from the Vulkan validation layer; no program fell back to the old form; image of the pier the same as with the old form.

### 15/11/2026 — Milestone 4: speed, 12th round (the card gives back by itself what the compute work writes)
- **Measured.** At the start of each frame the game makes 8 or 9 compute calls in a row (the particles), and each one waits for the answer before the next: the game reads the result right after. In each call the port went to the card twice: once for the batch and once to copy back to the game's memory the pieces the programs wrote (1.1 ms per frame just in these second trips).
- **Change.** A small program of the port itself, at the end of the same batch, copies back the marked pieces and clears the marks. One trip to the card per call is left. `--gpu_copy_back_on_card=0` goes back to the previous way.
- **Result.** The frame on the pier dropped from 27 to 25.3 ms (39.5 frames per second).
- **Checked:** pier image the same; zero messages from the Vulkan validation layer on the pier and in scene 02. The "game and compute wrote the same piece" warning is no longer counted in this mode (the copy happens on the card); the case is still handled as before (the port looks at these pieces before each batch).
- **Tested and dropped:** asking Windows for the written pages in 4 parts at the same time (Windows answers one at a time: no gain) and reading the first active pixel of the group in the lighting (no gain).

### 15/11/2026 — Milestone 4: speed, 11th round (decals read the frame without a copy)
- **Measured.** Per frame, 44 whole copies of 1920x1080 images and 344 image layout changes on the card. The decal stages (17 small stages, of 1 to 11 draws each) read the material images they themselves draw into (color and normal); the port copied these images at the start of each stage, which cost about 0.2 ms per stage even with a single draw.
- **How the old build does it.** shadPS4 uses the card mode made for this (VK_EXT_attachment_feedback_loop_layout, with the dynamic state): the image stays in place and is read and written at the same time. The RTX 4060 has both.
- **Change.** The port does the same when the card offers it: no copy, the image goes into this mode before the stage. `--gpu_feedback_loop=0` goes back to the copies.
- **Result.** Card work per frame from 17.6 to 14.9 ms; layout changes from 344 to 177; copies from 44 to 1. The frame on the pier dropped from 29.1 to 26.6 ms (from 34 to 37.5 frames per second).
- **Fix along with it.** With the per-call question of the previous round, the warning that the game and a compute program wrote the same piece of memory between two questions appeared once, during loading. Now, before each batch, the port also looks at the pieces that batches sent ahead will still give back and at the buffers the batch is going to write; the warning is gone (it costs 0.5 ms per frame).
- **Checked:** pier image the same (the ground, where the decals are, with an average difference of 0.24 out of 255); zero messages from the Vulkan validation layer on the pier and in scene 01.

### 15/11/2026 — Milestone 4: speed, tenth round (one question per game call about the written pages)
- **Why.** The port asked Windows for the pages the game wrote before each batch sent to the card, about 30 times per frame. The data a game call hands over was already written before the call; what changes in the middle of it are only the writes of the command stream itself (markers, data and copies), which the port does itself.
- **Change.** The port asks about the parts the game writes every frame once per game call, and notes itself each write of the command stream, which goes to the card's copy in the next batch.
- **Result.** The time spent finding written pages dropped from 7.7 to 4.6 ms per frame. The frame on the pier dropped from 29.9 to 29 ms; the rest became waiting for the card at the end of the frame.
- **Checked:** pier image the same; zero messages from the Vulkan validation layer in scene 02; no page written at the same time by the game and by the card.

### 15/11/2026 — Milestone 4: speed, ninth round (the lighting dropped from 9 to 3.4 ms)
- **First, to understand.** A four-part read (the game's lighting program, our translation of it and the reference projects, with a cross-review). The game's program divides the screen into blocks of 16x16 pixels: each block builds the list of lights that touch it and then each pixel adds up those lights. There is nothing wrong with it, and a reference project (kam0n4ik) runs this same program in 1.6 to 1.8 ms on a weaker card, without changing anything in it. The difference was in our translation: on the PS4, what decides to skip a stretch is the group of 64 pixels that runs together; in our translation each pixel decided on its own. Inside the light loops, the lit and unlit pixels followed different paths, fell out of step, and the card ended up running the loop several times for the same group. Dee0n's fix does not apply here (it is about another kind of program).
- **Change.** In the compute programs, the branches are now decided as a group, by the pixels the card runs together (32 on NVIDIA), as the PS4 decides by the group of 64. A pixel from outside still goes through the stretch without writing anything, so the result is the same.
- **Result.** The lighting dropped from 9.1 to 3.4 ms on the card, and the other compute tasks at the start of the frame from 2.5 to 1.9 ms. The frame on the pier dropped from 36.4 to 29.9 ms (from 27 to 33 frames per second). `--gpu_wave_votes=0` goes back to the old way.
- **Checked:** 971 of 971 vertex programs match the interpreter; 2,089 translated shaders pass the official validator; zero messages from the Vulkan validation layer; pier image the same (the only differences are the tree leaves, which sway in the wind, and Delsin's pose).
- **Found while reading, not fixed yet:** some texture reads of the lighting program are not recognized by the translation and come back as zero (one of them is each light's shadow mask). Noted for the check.

### 15/11/2026 — Milestone 4: speed, eighth round (choosing the pixel program of each draw got cheaper)
- **Measured.** Choosing the pixel program and the textures of each draw cost the port 7 ms per frame: 3.3 ms looking up the textures in the table of already uploaded ones (two lookups per texture), 2 ms reading the descriptors (the port reserved new memory at each draw), 0.9 ms building the rest and 0.5 ms on the samplers.
- **Change.** A small memo table in front of the texture table and the sampler table (the same few hundred appear draw after draw), a single lookup per texture, and reading the descriptors reuses the same memory from one draw to the next.
- **Result.** From 7 ms to 3.2 ms per frame. The frame on the pier went from 38.7 to 37.2 ms: the card gets the work earlier, and the rest of the gain became waiting for the lighting, which is still the bottleneck.
- With `--gpu_times=1` the log shows the parts of this choice.
- **Checked:** pier image the same as before (differences only from animation); no new warning.

### 15/11/2026 — Milestone 4: speed, seventh round (draws sent to the card in pieces)
- **First, to understand.** A four-part read (the port's code, the game's disassembly and the old build's code, with a cross-review) showed how the game closes a frame. It keeps one frame on the card at a time: before handing over the next frame, it waits for a marker that the end of the previous frame writes. It does not wait for the screen's vertical sync, and in the same frame it only reads back the particle data (with a wait) and the camera exposure (without a wait). Since the port prepares the commands inside the hand-over itself, the card can only get ahead on work within the same frame.
- **What the measurement showed.** With a new stopwatch per wait reason: of the 16 ms of waiting per frame, 13 ms were in the frame's last batch. The card got the biggest stage (2,076 draws) only at 21 ms into the frame, and the lighting stage at 25 ms: until then it stood idle while the port recorded.
- **Change, the way FixBuild does it (sending the draws in pieces).** A batch that reaches 256 draws or compute tasks goes to the card right away, without waiting for the next marker. Within the same game call, these pieces do not ask Windows again for the pages the game writes every frame (the data the call uses was written before it); any write of the command stream itself makes the next batch ask again.
- **Result.** Pier: from 40.5 to 38 ms per frame. Scene 02: from 34.7 to 33.2 ms. Scene 01: from 35.3 to 34.1 ms. The wait at the end of the frame dropped from 13 to 9 ms. Now the card gets the lighting at 21.5 ms and it alone takes 9.3 ms: it is the next target.
- `--gpu_piece_draws=N` changes the piece size (0 turns it off; 128 and 1024 were worse). With `--gpu_times=1` the log shows the wait by reason and, for each batch, the moment it went out.
- **Checked:** pier image the same as before; zero messages from the Vulkan validation layer; no new warning. **Found in scenes 01 and 02:** at 75 s both show a TV news broadcast with the image all white and only the subtitle, with and without the change; it must be a video the port does not decode yet (left for the video step).

### 15/11/2026 — Milestone 4: speed, sixth round (the port does not repeat the same state at every draw)
- **What was measured.** Stopwatches per part of each draw's work. Of the 15 ms the port spent on the draws of a frame: 6.8 ms choosing the pixel program and the textures, 5 ms recording the commands, 1.3 ms asking for updated memory and the rest in small parts.
- **Change.** Each draw sent the card about 25 settings (depth and stencil tests, scissor, viewport, pipeline), even when they were the same as the previous draw's. Now the port keeps what it has already sent in the batch and only sends what changed.
- **Result.** Recording dropped from 5 ms to 2 ms per frame. The whole frame dropped little (from 40 ms to 39 ms), because now what holds the frame is the card: it works 22 ms, and the compute lighting (9 ms) only starts when the port gets to it. The time the port saves earlier becomes waiting later.
- **Also measured: finding the written pages (8 ms per frame).** One question to Windows about the whole memory takes 2.2 ms. The questions asked at each batch add up to more: 2.9 ms about the parts the game writes every frame and 2.7 ms about the parts the batch's programs point to. Joining in a single question the parts separated by up to 4 MiB, the total dropped from 8.1 ms to 7.0 ms. It is still expensive: the next step here is to ask fewer times (once per command hand-over from the game, not per batch).
- With `--gpu_times=1` the log shows the port's time per part of the draw and per part of the written-page search.
- **Checked:** pier image the same as before; zero messages from the Vulkan validation layer (it would flag a missing state); no new warning in the log.

### 15/11/2026 — Milestone 4: speed, fifth round (batches that write into the game's memory also go without waiting)
- **What was measured first.** A new stopwatch separates, within the frame, the game's time from the port's time. On the pier, of 48 ms per frame, only 2 ms are the game's. The other 46 ms are spent inside the command hand-overs: 20 waiting for the card, 8 finding written pages and about 18 preparing commands.
- **What the reference projects do.** In shadPS4 (checked in the old build's code) reading the commands runs on a separate thread, behind the game, and the game only gets the "the card got this far" notice when the card gets there. The separate thread would give no gain here, from the measurement above: the game has nothing to do while it waits. The second half of the idea is the one that helps.
- **Change.** A batch with compute programs that write into the game's memory went to the card and the port waited right there, to give back to the game's pages what was written. There were 19 waits per frame. Now this batch also goes without waiting, and what it wrote comes back all at once at the next wait. Until it comes back, the notices the game gets (markers and interrupts) stay in a queue, in order, and are only delivered after the memory has come back. Everything is delivered before the game call that sent the commands returns.
- **Safeguards.** A packet that copies memory through the command reader itself, or that writes more than a marker, still waits for everything first. If the game writes to a page that is inside a buffer that a batch sent ahead also writes, the port waits and gives it back before copying the page (it did not happen in the two scenes tested).
- **Result.** On the pier the frame dropped from 48 ms to 40 ms (from about 21 to 25 frames per second) and the waits, from 20 ms to 12 ms. In scene 02 (near the cut-scenes) the frame takes 36.5 ms.
- `--gpu_late_writes=0` goes back to the previous behavior. With `--gpu_times=1` the pace line shows the game's time and the port's, and the log counts the batches sent ahead and the full waits.
- **Checked:** pier image the same as before; zero messages from the Vulkan validation layer; no new warning in the log, in both scenes. The shader translator did not change, so its check was not repeated. In scene 02 there is a warning that already existed: a compute program with an instruction not yet translated (0xe0182000).

### 15/11/2026 — Milestone 4: speed, fourth round (vertex programs translated for the format of their data)
- **Change.** The translator now finds out where the descriptor of each buffer a vertex program reads comes from. At draw time the port reads the stride and the format of these descriptors and asks for a translation with these values fixed; the card then does only the conversion that format needs, instead of testing all formats at each vertex. A translation is valid for one fetch subroutine and one set of formats; if another draw uses the same program with different formats, it gets its own.
- **Result.** The materials stage dropped from 9.3 ms to 3.3 ms on the card, and the characters' stage from 1.35 ms to 0.4 ms. The card's work per frame dropped from 29 ms to about 23 ms. The whole frame dropped little (from 55 ms to about 54 ms), because now what limits it is what happens outside the card: the game, the preparation of the commands and the required waits. What is left on the card is the compute lighting (about 10 ms in a single task).
- `--gpu_vertex_formats=0` goes back to the generic translation.
- **Checked:** 972 of 972 vertex shader translations match the interpreter, already with the fixed formats (5 programs without comparison); 2,095 translated shaders pass the official validator; zero messages from the Vulkan validation layer; pier image the same as the reference.

### 15/11/2026 — Milestone 4: speed, investigation of the materials stage (no gain yet)
- **What was measured.** The materials stage spends about 9 ms on the card. Tests, one at a time: with a trivial pixel program it drops to 1 ms; reading zeros instead of the constants, no change; with textures three levels coarser, no change; with the draws limited to 1 pixel, no change. Conclusion: the cost is not per pixel. It is per draw, about 7 microseconds, and it only shows up with the real pixel programs.
- **Cause confirmed.** With the trivial pixel program, the driver drops from the vertex program everything that is not position; with the real one, the vertex program runs in full. Test: a trivial pixel program that reads the data the vertex hands over made the stage cost 7.9 ms again. The weight is in the vertex programs (fetching and converting each attribute in a generic way, at each vertex). The fix, translating each vertex program already knowing the format of its attributes, is left for the next step.
- **Two changes that stay (correct, with no measured effect on speed).** When the game declares that a draw's pixel program neither discards pixels nor changes depth, the depth test is now done before the program, as on the PS4. And the texture tables are now bound as slots looked up at the time the program runs.
- With `--gpu_times=1` the log also shows how many times each stage restarted drawing into its targets.
- **Checked:** 958 of 958 vertex shaders match the interpreter (5 without comparison); 2,081 translated shaders pass the official validator; zero messages from the Vulkan validation layer.

### 15/11/2026 — Milestone 4: speed, third round (the card works while the game prepares the next batch)
- **Change.** When the game reaches a point where it would see the result (a marker write), and the recorded batch leaves nothing for the game or the port to read back, the batch goes to the card without waiting, and the port goes on recording the next one. Up to 47 batches can be ahead; any read-back waits for all of them.
- **Why it is safe.** The shaders read the copy of memory that is on the card. The pages the game wrote are snapshotted on the spot, in an intermediate buffer, and the card copies from this buffer in batch order. What the game writes afterwards only reaches the copy after the batch that has already gone.
- **What still waits.** Batches with simulations or other compute programs that write into the game's memory (the start of the frame, the lighting, the exposure measurement), batches with the interface quads, the texture swap and the end of the frame. On the pier, 12 of the frame's 32 batches go without waiting.
- **Result.** The frame on the pier dropped from 61 ms to about 55 ms (from 16 to 18 frames per second). The gain is small because the two heaviest blocks on the card (materials and lighting) sit right before batches that need to wait.
- **Tidying up.** The file `src\gpu\renderer.cpp` had gone into the repository with Windows line endings in commit `917c4fe` (that is why that commit's diff is huge); it went back to the project's standard.
- `--gpu_async=0` goes back to waiting for each batch. With `--gpu_times=1` the log lists a frame's batches and why each one waited.
- **Checked:** 958 of 958 vertex shaders match the interpreter (5 without comparison); 2,077 translated shaders pass the official validator; zero messages from the Vulkan validation layer; pier image the same as the reference.

### 15/11/2026 — Milestone 4: speed, second round (the simulations' writes)
- **Cause.** The simulations at the start of the frame are hundreds of small compute tasks (600 to 860 per frame, almost all of a single group). Each word they wrote also went, one by one, to the game's pages, over the bus. In a test without these writes the block dropped from 26 ms to 1 ms.
- **Change.** The compute programs now write only to the copy of memory that is on the card and mark, in a table also on the card, each 16 KiB piece they wrote to. At the end of the batch the port reads the marks of the buffers these programs write (the translator finds out which ones by following where the descriptors come from) and copies back to the game's pages only the marked pieces, all at once. A program that writes through a descriptor the translator cannot follow still writes word by word in both places (6 of 115 programs on the pier).
- **Known limit.** If the game and a compute program write to the same 16 KiB piece between two checks, the copy back erases what the game wrote there. The port detects it and warns in the log; on the pier it did not happen even once.
- **Result.** The frame on the pier dropped from 84 ms to about 61 ms (from 12 to 16 frames per second). The card's work dropped from 53 ms to 29 ms: simulations from 26 ms to 2.3 ms; the copy back stayed at about 8 MB per frame. What is left is the compute lighting (8.7 ms in a single task) and the materials (8.5 ms); outside the card, 7.5 ms finding written pages and about 20 ms of the game and the preparation of the commands.
- **Checked:** 958 of 958 vertex shaders match the interpreter (5 without comparison); 2,075 translated shaders pass the official validator; zero messages from the Vulkan validation layer; the pier image is still the same as the reference, with the seagulls (which are simulated) flying.

### 15/11/2026 — Milestone 4: speed, first round (the card reads a copy of the game's memory)
- **Measurement.** `--gpu_times=1` reads the graphics card's clock at the start and end of each command batch and at each stage change, and records in the log how long the card worked on each stage, plus a pace line every 50 frames. Result on the pier: of the 76 ms of waiting, 63 ms were real work by the card.
- **Main cause.** The card read the game's memory straight from the PC's pages, over the bus. Each vertex and each constant read by a shader went that way. In a test, with the same data inside the card's own memory, the stages that only draw geometry became 5 to 12 times faster.
- **Change.** The shaders now read a copy of the game's memory kept inside the card (3,647 MiB). Windows notes which pages the game writes (the memory manager's own "write watch" feature, with no exception in the game's threads), and before each batch the port copies only those pages to the card. What the compute shaders write goes to both places, so the game keeps seeing it.
- **Cost of finding the pages.** Asking Windows about the whole memory takes 2 to 3 ms, and the game makes dozens of batches per frame. That is why the whole memory is checked once per frame; in between, only the regions written in the last frames and the regions the batch's draws point to (vertex and index buffers, tables and constants reachable from the registers). Known limit: data reached only through an address kept inside another buffer, written and used in the same frame, arrives one frame late.
- **Fewer batches.** The port sent a batch to the card at the end of each command submission from the game (about 107 per frame). Now it only sends one when the game is going to see the result (a marker write or a memory copy) and at the end of the frame: about 34 per frame. `--gpu_flush_submits=1` goes back to the old behavior; `--gpu_mirror=0` goes back to reading the game's pages directly.
- **Result.** The frame on the pier dropped from 95 ms to about 84 ms (from 10 to 12 frames per second). The card's work dropped from 63 ms to 53 ms: the biggest shadow band went from 5.9 ms to 0.5 ms and the materials stage from 17.8 ms to 8.5 ms. The total gain is still small because three blocks are left: the simulations at the start of the frame (26 ms in 600 to 860 small compute tasks), the compute lighting (9 ms in a single task) and the materials (8.5 ms).
- **Checked:** 958 of 958 vertex shaders match the interpreter reading the copy (5 without comparison); 2,077 translated shaders pass the official validator; zero messages from the Vulkan validation layer. The pier image is still the same as the reference.

### 15/11/2026 — Milestone 4: Delsin fixed, textures that change and layered one-dimensional textures
- **Blotchy Delsin.** The characters' bump vectors arrive packed in 10+10+10+2 bits. The PS4 has two formats like this, and the name of each one lists the fields from the high bits to the low ones; the port read both with the fields reversed. Checked with real data from the game: in the right order the vector has length 1.0003; in the old order, 0.87. Fixed in the translator and in the interpreter. Delsin's vest, beanie and skin now match the reference image.
- **Layered one-dimensional textures.** The game uses this type (512x1 strips in 32 layers) as color ramps for fabrics. The port did not read it and put a placeholder white in its place; now it reads it.
- **Textures that change.** The port keeps a fingerprint of each texture (samples of the bytes in the game's memory) and compares it once per frame, the first time the texture is asked for. If it changed, it sends the pixels again to the same image on the card. In the pier scene one texture was re-sent. Not yet tested with video, because video is still a black screen. A change that touches none of the samples goes unnoticed.
- **Tools.** `--gpu_trace_buffers=1` (with `--gpu_trace_pass`) shows the buffers handed to the vertex program, the descriptor of each texture of the pixel program and what the vertex program hands to the pixel one, calculated by the interpreter (which before only returned the position).
- **Record correction.** The previous entry mentioned color steps in the sky. They do not exist: at real size the sky comes out smooth, the same as the reference; the effect came from the thumbnail used to look at the image.
- **Checked:** 958 of 958 vertex shaders match the interpreter (5 were left without comparison: they use an instruction the interpreter does not have yet); 2,081 translated shaders pass the official validator; zero messages from the Vulkan validation layer. The comparison still looks only at the position: the other data the vertex shader hands over are not compared yet, and that is where this defect stayed hidden.

### 15/11/2026 — Milestone 4: light color fixed (the sun's shadows were right)
- **Change of course.** The previous entry said the sun's direct light was missing near the camera because of a broken simulated mesh. That was wrong. Comparing point by point with the old build's image, the pier really is in the shade (the sun is low). The 96 triangles drawn before the objects in each shadow band are 7 closed volumes the game itself sends (boxes, some cut), and they block the light on purpose.
- **The real defect.** The painted surfaces (tanks, crane) came out purple instead of orange and yellow. The image of the lit scene is written by a compute program. On the PS4 this write respects the color order of the texture descriptor: what is written comes back the same when read through the same descriptor. The port wrote in one order and read in another, so red and blue came out swapped in every read of this image (the reflections and the final composition of the scene).
- **Fix.** The image created by a compute program now keeps the color order of the descriptor it was written through. If a program writes through an order different from the one the image already has, the log warns (this case is not handled yet).
- **New tools.** `--gpu_trace_pass=N` (together with `--gpu_trace`) lists each draw of stage N: the registers that decide what it does, where the vertices go and, in fullscreen draws, the data handed to the pixel program. With `--gpu_probe_x` and `--gpu_probe_y`, it records the point after each draw that changed it and also in the images the draw reads. `--gpu_trace_pass_to=M` and `--gpu_skip_pass_to=M` extend both options to a range of stages.
- **Result.** The colors of the pier match the reference image. Differences that are left: the sky comes out with color steps and Delsin comes out with a dark face and beanie.
- **Checked:** zero messages from the Vulkan validation layer, with the new tools on; no change in the translator.

### 15/11/2026 — Milestone 4: first speed measurement in the game
- The log now says, every 10 seconds, how long the frame took, how many command batches were sent to the graphics card and how much time was spent sending and waiting for it.
- Measured on the pier (6,200 draws per frame): the frame takes about 95 ms (10 frames per second). Of these, 76 ms are the card working, in 110 batches; the other 19 ms are the game and the preparation of the commands. Turning off the compute programs, the card's time drops only 3 ms, so the weight is in the draws.
- Nothing has been optimized yet. The next speed step is to measure the time of each stage inside the card to find where it goes.

### 15/11/2026 — Milestone 4: interface texts
- The game sends the texts and other interface elements as lists of quads, a kind of draw the PC's graphics card does not have. The port now turns each quad into two triangles, with an index list of its own (it works with or without the game's index list).
- Result: the game's guidance text appears on screen ("Move along the beach to the Longhouse") and no draw is left out of the frame.
- Checked: zero messages from the Vulkan validation layer; no change in the translator.

### 15/11/2026 — Milestone 4: probe tools and the cause of the nearby shadows
- **New tools.** `--gpu_probe_x=X --gpu_probe_y=Y` (together with `--gpu_trace`) records in the log the value each stage left at that point of each image it drew into, including the depth one. `--gpu_show_pass=N` on a stage that only draws depth saves its depth image (`gpu-depth-N.png`, white = highest value). The stage list also shows the vertex program of the last draw of each stage.
- **The sun's shadows near the camera.** With the tools it was possible to follow the problem to its origin. The math of the program that applies the shadow is right (replacing the map read with fixed values, the result comes out right). What is wrong is the content of the shadow map of the two nearby bands: a mesh of 190 triangles, which comes from the same package as the compute queue simulations, comes out with broken geometry and covers almost the whole map with the value "closest possible to the light". Everything under it is marked as shadow. The distant band is not affected.
- **Not fixed yet.** It remains to find which simulation feeds this mesh and what goes wrong in it. The suspects are the instructions added today to the translator (the card's global counters and the 64-bit multiplication), which have no automatic check, because the interpreter only runs vertex programs.
- Checked: the tools run with zero messages from the Vulkan validation layer; no change in the translator in this entry.

### 15/11/2026 — Milestone 4: white outlines and an image that was too bright, solved
- **Cause.** On the PS4, a texture's filter can ask the card to convert the color from sRGB to linear light at read time. The game uses this in two places at the end of the frame: the edge smoother reads the image this way and converts back on its own, and the final copy to the screen does the same. The port ignored the request, so the conversion back was applied to a color that had never been converted: at the edges white outlines came out, and in the final copy the whole image got brighter.
- **Fix.** The translator now honors this request in pixel shaders (the conversion is done on the already filtered color). The material textures that use the same request are now also read the right way.
- **Shadows.** The translator now does the shadow read that compares four points at once (it was not used in this scene, but it was missing).
- **Tool:** the stage list (`--gpu_trace`) shows the range of the depth bounds test when it is on.
- **Result.** The pier image comes out sharp, without outlines and with contrast. It still comes out too dark: the two sun shadow bands closest to the camera mark almost everything as shadow, so the sun's direct light is missing on the ground and the tanks. The distant band works.
- **Checked:** 952 of 952 vertex shaders match the interpreter (5 programs use an instruction the interpreter does not have yet and were left without comparison); 2,067 translated shaders pass the official validator; zero messages from the Vulkan validation layer.

### 15/11/2026 — Milestone 4 begins: the port reaches the game and shows the pier
- **Video (first version).** `src\libs\videodec.cpp` implements the PS4's video decoder (`libSceVideodec`, 6 functions). It does not decode yet: each piece of the video gets a black frame. The game keeps the video's time on its own, so the opening video lasts its 10 s (black screen) and the game goes on. Before, the game stood still waiting for the video.
- **Compute queue.** In the game, part of the compute tasks arrives through a queue separate from the drawing queue (particle and cloth simulations, with programs of more than a thousand instructions). The card now runs these tasks too. With them, a game frame has about 630 compute tasks.
- **The card's global counters.** The PS4 has a small memory on the card itself, where the game keeps the counters of the lists the programs append items to. The port now has this memory; the instructions that append and remove items work, and so do the game's packets that zero it and copy from it.
- **New instructions in the translator:** count of active neighbors, 64-bit multiply-add, and storing/reading a value in a fixed position of a register (the game's compiler uses this to park values). All the compute programs seen in the game are now translated (113).
- **Reading past the end of a list.** On the PS4 the card checks each read and write of a program against the list's size: outside it, the read returns zero and the write does not happen. The port read whatever was in memory after the list. That was the cause of the huge black triangles coming out of Delsin: his skeleton mixes bones with zero weight that point outside the list, and the garbage read there spoiled the math. The rule applies in the translator and in the interpreter.
- **Order.** The card now finishes the pending draws before any packet that changes memory ("I got this far" marks, copies). The game uses these marks to know when it can reuse memory.
- **New tool:** `--gpu_frame_at=N` makes `--gpu_save` and `--gpu_trace` look at the first whole frame after second N, instead of a frame number.
- **Result.** With a save from the start of the game in `local\user\savedata\CUSA00004`, the port goes through the opening video, loads the world and shows the Salmon Bay pier with Delsin, by itself, in about 25 s. It runs at about 8 frames per second (6,200 draws per frame), without optimization.
- **What is still wrong in the image:** everything comes out too bright and with white outlines at the edges; the interface texts do not appear; while the world loads, pieces appear little by little. With a new game (no save), the game prepares the intro video and never gets to play it.
- **Checked:** 819 of 819 vertex shaders match the interpreter; 2,061 translated shaders (956 vertex, 996 pixel, 109 compute) pass the official validator; zero messages from the Vulkan validation layer.

### 15/11/2026 — Milestone 3: the washed-out image was the game's waiting screen
- **What was measured.** The final adjustment stage multiplies the image by the exposure, removes color, applies contrast, darkens the edges, applies the tone curve and mixes two color tables (a neutral 4x4x4 one and a 32x32x32 one). The numbers the game hands to this stage were printed over the run. Before the scene loads: 0% color removal and only the neutral table. With the scene behind the logo: 65% of the color removed and only the 32x32x32 table used, which lightens the blacks and pulls toward pink. Both tables reach the card right (the neutral one is an exact ramp; the other varies smoothly on the three axes). The exposure meter returns consistent values (average light 0.011; exposure around 9.5).
- **Conclusion.** The washed-out image was not a drawing error. It is the look the game itself asks for the scene while the logo screen is in front. What was wrong was that the port never left this screen.
- **Why it did not leave.** (1) The opening video (`splash_europe.bsf`, pure H.264, 308 frames) never ended: the PS4's video decoder does not exist in the port yet, and the game only starts the initial sequence when the video ends. (2) The saves the port used were from a new game, stopped before the intro video (`v_vor_opening_no_text.bsf`), which the game prepares and never gets to play.
- **Test that confirmed it** (test code, outside the repository): with a decoder that returns black frames and with the test save from the start of the game (`local\test-saves\03-comeco-do-jogo`), the opening video goes by in 10 s, the game's initial sequence goes through its 28 stages and, at 25 s, the port shows the game: the Salmon Bay pier with vivid colors, the same place as the old build's reference picture. At 60 s the sky and the color tone match the reference.
- **Defects seen in the game**, for the next steps: Delsin's body comes out black and then becomes huge black triangles that cover the screen; there are white outlines at the edges of objects; the sky takes a while to appear; the interface texts do not appear.
- **New tool:** `--gpu_save_every=N` saves an image every N seconds (`gpu-t<segundo>.png`). The game runs by the clock, so runs are compared by the second and not by the frame number.

### 14/11/2026 — Milestone 3: reading layout 14 undone; a lead on the colors
- **Correcting a mistake.** An earlier entry on this date (commit `a751a1c`) said the opening logo appeared because the code started reading memory layout 14. That was not true: the logo is a regular texture (512x256, layout 13) and already appeared before. This was checked by running the old code. The "white rectangle" seen in the previous step did not happen again, and its cause was not found (suspicion, not checked: the texture was sent to the card before the game finished loading it; there is no texture change detection yet).
- **The step was undone.** `src\gpu\textures.cpp` is again identical to the one in commit `6fdf72f`. In this game, every texture with layout 14 is an image the game itself draws. The game's memory does not have their content, because the card does not write the images back yet. Reading from there gave zeros, and the scene behind the logo was black (checked at frame 450, at the same moment the old code shows the scene). Commit `a751a1c` went out with this defect; this one fixes it.
- **A lead on the color problem.** Three images are read as textures before the game draws into them for the first time: `0x10fb600000`, `0x10fbe00000` and `0x11080a0000` (the latter is the history of a stage at a quarter of the resolution, which blends the current frame with the previous one). At that moment the code hands over white. With zeros instead, the whole scene is still black 13 seconds later. In other words: what is read in this first frame seems to get stuck in the chain that passes data from one frame to the next (stages 45 to 48 and the lit image of the previous frame). It is the first place to look for the cause of the washed-out colors.
- Also checked: the GPU's "legacy" math that the translator treats as regular math (multiplication, inverse and root with their own rules for zero) does not appear in any of the game's shaders, so it is not the cause.
- **Where the color is lost.** Looking at the stages one by one at the same moment: the material color comes out right and very colorful (red wall, blue window) before stage 14. Stage 14 applies the rain on the surfaces and converts this color to sRGB encoding, which makes it light and pastel; this is expected, and the lighting shader undoes the conversion on its own. The lit image (after stage 52) is dark but has color: the sky comes out orange. The final image comes out pinkish gray. So the color is lost after the lighting. The glow image was also looked at and is right (black, with the lamp's warm flare). What is left is the final adjustment stage (number 115 in this stretch): the exposure value, the tone curve or the read of the color table.
- Ruled out: the color table (32x32x32) and the other five volume textures do not change in the game's memory after being sent to the card (checked over 18 s), so it is not an outdated table.
- Checked after undoing: frame 450 shows the logo; with `--gpu_skip_pass=118` it shows the lit scene as before; zero messages from the validation layer.
- Careful for the next comparisons: the opening is a scene with camera cuts that runs by the clock, not by the frame number. The same frame 450 falls at different seconds depending on the speed (15 s without the validation layer, 22 s with it) and shows different things. Compare images taken at the same second.

### 14/11/2026 — Milestone 3: the light reaches the surfaces
- **Cause of the unlit scene.** The shaders use the comparison mask register (VCC) also as a regular register: they keep in it the light count of a screen block, constants, whatever they need. The translator and the interpreter kept only one bit of it (that of the modeled lane), and the lighting shader read "zero or one light". Now VCC is kept whole; only the mask operations that write to it stay in one lane. The active lanes register (EXEC) still has one bit.
- `src\gpu\gcn_spirv.cpp`: the analysis that finds where the texture descriptors come from now follows the program's paths, block by block, instead of the order of the addresses. Where two paths arrive with different origins for a register, the origin becomes unknown from there on. The lighting shader reuses the table pointer's registers on one path, and the old analysis spoiled the read on the other path.
- Tool: `gpu_skip_pass=N` leaves out the draws of a stage.
- Checked: 394 vertex shaders match the interpreter (the two changed together), 808 modules pass `spirv-val`, zero messages from the validation layer in 80 s.
- How the image is: the final image shows the lit scene (the character on the pier, the planks, the building, the background blur, the lamp's glow). Missing: the colors come out washed out, pulling toward pinkish gray, and there are white dots on shiny surfaces; the interface stage covers the scene in black with a white rectangle in the middle during the opening (its texture uses a memory layout not read yet), so the capture was made without this stage.

### 14/11/2026 — Milestone 3: compute shaders and the first final image
- `src\gpu\gcn_spirv.cpp`: the translator now covers compute shaders (`TranslateComputeProgram`). Each invocation is a thread of a group: it gets its place in the group and the group number. New: writes to the game's memory and atomic operations on it, writes to textures, the memory the threads of a group share (read, write, atomic add, min and max), the barrier that waits for the whole group, double-precision math (one shader uses it), number type test, min and max of three integers. An instruction that only applies to lanes that are on and has an effect outside the registers (writing) goes inside a branch of its own.
- `src\gpu\renderer.cpp`: the compute dispatches of the command stream are run in order, between the draws (38 per frame in the opening scene). The texture a compute shader writes becomes an image of ours with all levels, which the following draws read like any target. The card now writes to the game's memory (the same one it already read without a copy).
- Volume textures (`src\gpu\textures.cpp` and the translator): the game uses one to adjust the colors at the end of the frame; without it the final image came out black.
- A descriptor pointer that leads nowhere no longer makes the whole shader be refused: that texture reads zero. That was what kept the biggest compute shader (1,423 instructions, the lighting) from running.
- Checked: 10 compute shaders translated, none refused; 808 modules pass `spirv-val`; zero messages from the validation layer in 70 s; 394 vertex shaders match the interpreter; the game keeps running with the card writing to its memory.
- How the image is: the game's final image appears for the first time, with the sky, the glow around it and the color adjustment, but all the surfaces come out a uniform purplish gray: the light does not reach them yet. The compute shaders have no numerical check (there is no interpreter for them); the cause may be in them or in reading what they write.

### 14/11/2026 — Milestone 3: the card draws all the stages of the frame
- `src\gpu\renderer.cpp`: the drawer no longer picks only the material stages and now repeats all the frame's draws (1,963 per frame in the opening scene, plus 10 clears).
  - **Targets.** Each target of the game becomes an image of ours, recognized by address, size and format (the game uses the same address for different targets over the frame). Depth targets with stencil, layered targets (the sun shadow slices), targets of any size.
  - **Target as texture.** When a shader reads a texture whose address is a target's, it gets the target's image: color, depth or stencil. If the draw reads the target it is drawing into (decals), it reads a copy taken at the start of the stage. If it reads the depth it is testing, the depth stays read-only in that draw.
  - **State of each draw**, taken from the registers: depth test and write, stencil, color blending per target, discarded faces, scissor, depth bias and bounds, primitive type. The depth clear the game asks for through a register becomes a real clear; the draws that only prepare the depth for reading on the PS4's GPU are skipped.
  - **What goes to the window** is the last image the frame drew (the one the game would show). `gpu_show_pass=N` shows the image of stage N as it ended up; `gpu_trace=N` lists the stages of frame N and what was done with each draw; `gpu_save_all=1` saves all the images of the frame.
- `src\gpu\gcn_spirv.cpp`: texture reads that were missing: comparison with a reference (shadows), the four neighbors, offset in pixels, texture size, layered textures, cube maps and integer textures (stencil); depth written by the pixel shader. Every texture is now a stack of layers on the card (a cube is six). Programs with loops got an iteration cap, so wrong data does not hang the card. Instructions that only talk to the GPU's scheduler and debugger are accepted.
- `src\gpu\textures.cpp`: cube maps and layered textures go to the card; comparison samplers.
- Checked: 394 vertex shaders and 413 pixel ones translated, none refused; 392 vertex ones compared with the interpreter, all match (largest difference 3.4e-06); 800 modules pass `spirv-val`; zero messages from the validation layer in 75 s.
- How the image is: the geometry, the depth, the shadows and the sky come out right in the intermediate stages, but the final image is still black. The light, the exposure and the sky map depend on data the compute shaders write, and they do not run yet. The speed dropped to about 20 frames per second with the whole frame; it has not been optimized yet.

### 14/11/2026 — Milestone 3: map of the whole frame (who feeds whom)
- `src\libs\gnm_census.cpp`: the census of a frame (`--frame_census=N`) now says, for each stage, which images it reads and where each one comes from: "color 2 of stage 14", "depth of stage 5", "written by a compute shader", "from the previous frame". It also lists the state of each stage (depth test, color blending, discarded faces, clear) and the compute shader dispatches in the order they happen, with what they read and write.
- `src\gpu\gcn_spirv.cpp`: the analysis that finds where a shader's textures come from now works for any stage (`AnalyzeProgram`, `ReadResources`) and says what the shader does with each texture: filtered read, comparison (shadow), direct read, read of the four neighbors, write. The shared memory instructions of the compute shaders are recognized (not translated yet).
- Result, at frame 1200 of the opening scene (125 stages, 1,996 draws, 38 compute dispatches): the path to the final image is described in `docs\PROJECT.md`, section 12. It serves as a roadmap for the card's drawer.

### 14/11/2026 — Milestone 3: first image with the game's textures
- `src\gpu\gcn_spirv.cpp`: the translator now covers pixel programs. Interpolated attributes (read from the parameters the vertex program writes), texture reads (with and without level choice, and direct pixel read), output colors for several targets (including those packed in 16 bits), pixel discard, cube face math, packing in half precision and in normalized integers.
- **Lanes and neighbors.** On the PS4's GPU a branch applies to the whole wave. What matters of this in a pixel program are the four pixels of a 2x2 square, because the texture read takes the slope from them. The translator asks "does any of the four have this bit?" through the screen derivatives, and so the four follow the same path, as on the GPU. A discarded pixel keeps calculating for its neighbors and just does not write.
- **Where the textures come from.** The translator follows the registers and finds out, for each texture read, where the program loads the descriptor from (from the user data registers or from a table they point to). Before each draw the drawer reads these descriptors in the game's memory.
- `src\gpu\textures.cpp`: the game's textures and samplers on the card. It reads the pixels from the game's memory, undoes the PS4's layout (blocks of 8x8 elements in interleaved order), sends them to the card with all levels of detail and keeps them by descriptor. Formats: BC1 to BC7 and the most common uncompressed ones. The textures go into a list of 2,048 slots the programs index; each draw says in which slot each of its textures is.
- `src\gpu\renderer.cpp`: the draws of the main stage use the game's own pixel program and write to the game's render targets (five per draw, recognized by address, each in its own format). One pipeline per pair of programs. `gpu_target=N` picks which target goes to the window (0 = material color); `gpu_stand_in=1` goes back to the stand-in pixel program.
- Checked: 120 vertex programs and 124 pixel ones translated, none refused; the 244 modules pass `spirv-val`; zero messages from the validation layer in 110 s; the 120 vertex ones still match the interpreter; 471 of the scene's 481 textures on the card (131 MiB, 0.4 s in total); 241 draws per frame at 60 frames per second. The image shows the pier with the right textures: red wall, planks, window, crates, buoys, net, the character's clothes.
- Known limits: it is the material color, without light, shadow or sky (that comes from the other stages of the frame); the character's head, hands and beanie come out black in this target: their programs read a cube map, which does not go to the card yet (reads zero), and it was not checked whether their color goes through this target or straight to the light stage; layered, volume and "2D in large blocks" textures are also missing (10 of the 481); a texture the game changes after its first use keeps the old content; the pixel programs have no numerical check like the vertex ones (only visual, validation and `spirv-val`).

### 14/11/2026 — Milestone 3: shaders prepared in the background
- Measured before touching anything: the driver's time to prepare a translated program grows with the program's number of instructions (about 0.45 ms per game instruction) and doubles in the "loop + `switch`" form.
- `src\gpu\gcn_spirv.cpp`: a program whose branches only go forward (108 of the 120) comes out as blocks in sequence, each one inside an `if` on a "a branch got here" mark; the general form was kept only for the 12 that have a loop. Driver time on these programs: from 0.59 s to 0.28 s each.
- Within a block, the current value of each register is remembered: it loads once and stores once at the end. The generated code got 37% smaller. The driver's time did not change with this, which shows the cost is the driver's compiler, not the size of what we send.
- `src\gpu\renderer.cpp`: the pipelines are made by 8 helper threads. While one is not ready, the draws that depend on it are left out and the game does not wait. On the first run the full scene appears 5.2 s after the first draw, with the game at 59.8 frames per second in that interval (before: game stopped for 50 s). On the following runs the driver's cache takes care of it in 0.06 s.
- The functions of the SPIR-V modules carry the program's address in their name (`vs_<endereço>`), for tools and debuggers.
- Checked: 120 of 120 programs match the interpreter on 25,740 vertices (largest difference 0.0002%); the 120 modules pass `spirv-val`; zero messages from the validation layer in 100 s.
- Known limits: with `translator_check=1` the first frame of the scene waits, because each program is prepared again with vertex capture on the spot; the 12 programs with loops take 0.5 to 0.8 s of driver time each.

### 14/11/2026 — Milestone 3: the graphics card draws the scene
- `src\gpu\gcn_spirv.cpp`: translator of the game's vertex programs to SPIR-V (Vulkan's format). It finds the code by following the branches, inlines the vertex fetch subroutine the program calls, cuts it into blocks and generates a function in which each register is a variable. A one-block program becomes straight-line code; with branches, the blocks go into a `switch` inside a loop.
- `src\gpu\spirv.cpp`: SPIR-V module writer (sections, types and constants without repetition, local variables in the right place).
- **The card reads the game's memory directly.** The part of memory the game marked as visible to the GPU (3,647 MiB) is handed to the card as a single buffer, without a copy (`VK_EXT_external_memory_host`). The translated programs read vertices, indices and constants through the addresses they calculate themselves, as on the PS4, where the two processors share memory.
- `src\gpu\renderer.cpp` and the `gpu_view=1` option: it follows the game's commands and draws on the card, every frame, the draws of the scene's main stage, at 1920x1080, with a stand-in pixel program (how much the surface faces the camera, with distance fog). `gpu_save=N` saves frame N in `local\captures\gpu-N.png`.
- `translator_check=1`: for each translated program, the first vertices go through the card (vertex capture) and through the interpreter, and the positions are compared. `shader_dump=1` saves the modules in `local\captures\spirv\`.
- `vk_validation=1` turns on the Vulkan validation layer (`vulkan_sdk_dir` says where the kit is). `src\host\presenter.cpp`: new extensions and functions, one semaphore per window image (an error pointed out by the validation), and the drawer takes over the window when `gpu_view` is on.
- `tools\fetch-deps.ps1` also downloads the official SPIR-V headers (Khronos). LunarG Vulkan SDK 1.4.363.1 installed on the machine by copying files only, outside the repository.
- The interpreter now keeps a single bit in the lane masks (EXEC, VCC), the same rule as the translator.
- Checked: 67 programs compared with the interpreter on 14,658 vertices, 67 match (largest difference 0.0002% of the position's size); the 68 modules pass `spirv-val`; the validation layer pointed out nothing in a 30 s run; 241 draws per frame at 59.9 frames per second; the image shows the whole opening scene, without the cut triangles of the image made on the processor.
- Known limits: only the scene's main stage; no textures, no game pixel programs, no game render targets; a texture read in a vertex program returns zero; on the first run the driver takes 50 s to prepare the 120 programs (0.6 s each for the ones with branches; the translation itself takes 0.1 s in total) and the game waits; on the following ones the driver uses its cache and takes 0.06 s (solved in the entry above).

### 14/11/2026 — Milestone 3: first image of the game's scene
- `src\gpu\gcn_interp.cpp`: interpreter of the game's shader programs (the PS4 card's machine code), one vertex at a time, on the processor. It covers the instructions the vertex shaders use, the buffer reads with all the vertex formats seen and the call to the vertex fetch subroutine. It will serve as the translator's answer key.
- `src\gpu\geometry_view.cpp` and the `geometry_view=N` and `geometry_save=N` options: every N frames, it follows the draws of the scene's main stage, runs the game's own vertex shaders for each vertex and fills the triangles with a simple drawer on the processor (flat shading, no textures). The image goes to the window and to `local\captures\geometry-<quadro>.png`.
- `src\host\presenter.cpp`: the window shows an image built on the processor, copied straight into the window image. `src\base\png.cpp`: PNG writing.
- `tools\gen_gcn_opcodes.py` generates `src\gpu\gcn_opcodes.h` (instruction numbers) from the disassembler's table.
- Checked by looking at the image: the opening scene (the character on the wooden pier, the building with a window, crates, buoys, railing) appears whole and in the right perspective. Frame numbers: 244 draws, 331,819 vertices calculated, 307,530 triangles, 1.7 s per image.
- Known limits: it is a check image, not the final drawing (no textures, no game lighting, made on the processor at 1.7 s per image); triangles that cross the camera plane are discarded (66 thousand in the frame); foliage and debris appear as shards because their shape comes from the texture; 3 draws were left out because they are not triangle lists.

### 14/11/2026 — Milestone 3, step 4 (start): disassembler and an X-ray of the shaders
- `tools\gcndis.py` and `tools\gcn_tables.py`: they disassemble the captured shader programs (the PS4 card's machine code) and count what they all use.
- Result: 314 programs, 84,098 instructions of about 170 kinds; the vertex ones use about 90. Summary in `docs\PROJECT.md`, section 9.
- Decision: first write a shader interpreter on the processor (first image of the geometry and answer key for the translator), then the translator to Vulkan.
- Not checked: a few words appear as an unknown instruction (data in the middle of the code or an instruction not yet named in the table).

### 14/11/2026 — Milestone 3, step 2: first window, with Vulkan
- `src\host\window.cpp`: its own window on a thread of its own, opened without stealing keyboard focus, on the screen chosen by the `display` option (0 = main, n = the n-th from the left).
- `src\host\vk.cpp`: the Vulkan functions are found at runtime in the driver's `vulkan-1.dll`; no SDK needs to be installed to run.
- `src\host\presenter.cpp`: picks the graphics card, creates the window's image chain and presents a test screen: a color that cycles with the game's frame counter. The window title shows the frame number.
- New options: `window=1` opens the window (default: no window, for automated tests) and `display=N`.
- Third-party dependency, outside the repository: the official Vulkan headers (Khronos, Apache-2.0/MIT), downloaded by `tools\fetch-deps.ps1` into `third_party\`.
- Checked by running: 1280x720 window on the second screen, RTX 4060 with Vulkan 1.4, title advancing with the game's frames, three samples of the color at the center of the window in 6 s, all different (the screen changes) and equal to the corner (flat color).
- Not checked: resizing the window and device loss (the window has a fixed size for now); no Vulkan validation layers, which only come with the full SDK.

### 14/11/2026 — Milestone 3, step 1: an X-ray of a frame
- `src\libs\gnm_census.cpp` and the `frame_census=N` option: it follows the commands with a model of the card's registers and, at frame N, writes a report to `local\captures\frame-N.txt` (packets by type, stages in order with targets and formats, registers written) and saves each distinct shader program in `local\captures\shaders\`.
- Result at frame 1,200: 1,996 draws in 125 stages, 38 compute tasks, 19 packet types, 314 distinct shaders (only vertex, pixel and compute). Three quarters of the draws go to 2048x2048 shadow maps; the scene is built at 1920x1080. Summary in `docs\PROJECT.md`, section 8.
- Not checked: other frames and other scenes.

### 14/11/2026 — Milestone 2 complete: main loop stable at 60 frames per second
- `src\libs\savedata.cpp`: mounting saves goes through the file layer (`/savedata0` leads to the save's folder in `local\user\savedata`). The game creates the two automatic saves of a new game, writes the icon and unmounts.
- `Runtime::AddShutdownReport`: each part can register an end-of-run report. The "fake" card registers its counters.
- Checked by running for 60 s: 3,586 screen flips (59.8 per second), 190,520 command submissions, 6,759,940 draws and 130,916 compute tasks counted, 14,850 interrupts, no unknown packet, no failure. Memory handed to the game: 4,930 MiB.
- Checked by running for 5 minutes: 17,973 screen flips (59.9 per second), 35,476,392 draws counted, no unknown packet, no failure, memory steady at 4,930 MiB from start to end.
- Not checked: what the game is showing (there is no image; from the volume of draws it is a complete 3D scene); controller input; the opening film (video decoding still answers zero).

### 14/11/2026 — Milestone 1 complete: first frame sent to the graphics card
- `src\libs\gnm.cpp`: the 85 video driver functions the game uses. The ones that write commands check the size reserved by the game and write the packets word by word; command submission, compute queues and interrupts go to the "fake" card.
- `src\libs\gnm_gpu.cpp`: "fake" card. It reads the commands sent and runs on the spot what the game can observe without an image: memory writes, end-of-frame and compute interrupts, the screen flip point. Draws are only counted.
- `src\libs\videoout.cpp`: video output without a window. It keeps the registered screens and the flip counters, with flips at a 59.94 Hz pace.
- `src\libs\gnm_init_state.h`: default register values the driver writes, packet by packet.
- The driver's built-in shaders: instead of Sony's binary, a marker block per shader, so the shader translator can provide its own equivalent.
- Checked by running: `MILESTONE 1: first GPU submit (sceGnmSubmitAndFlipCommandBuffers)` at 0.297 s, with 4 pairs of buffers. Without stopping there, the main loop spins at about 60 turns per second during the 20 s of the test, without failure.
- Where it stops now: at 7 s the game's state thread tries to mount the save `infamousssAuto1`; the mount answers an internal error (not yet connected to the file layer) and the game opens a save dialog that does not exist.
- Not checked: packet content against a real console (only the sizes match what the game reserves); `sceGnmDrawOpaqueAuto` uses the natural encoding, without comparison; two rare kinds of draw refuse the call.

### 14/11/2026 — The game runs for the first time (no image)
- Reader of the program files (`src\loader`): reads PS4 SELF/ELF with Sony's tables. Its own test against the three real files and against damaged copies: 1,257 checks, no failure.
- Core (`src\core`): game memory in three fixed areas, linker (relocations, imports by NID and library, page protection), thread pointer rewritten to a Windows slot, threads with a fully committed stack, stubs that log calls to functions that do not exist yet, crash report and watchdog.
- System (`src\kernel`): threads, mutexes, condition variables, semaphores, event flags and event queues; direct and flexible memory; files with the update over the base game; clocks (the processor counter is measured on the machine); module information and process parameters.
- Libraries (`src\libs`): C functions for the game's file library, user, system, controller (idle, connected), sound output (discards the audio, keeps the pace), PlayGo (everything installed), saves, dialogs, disc map.
- `tools\coverage.py`: lists the census functions that do not exist yet.
- Checked by running: loading with the census numbers (95,231 relative, 448 absolute, 460 PLT, 3,616 thread pointer reads); the game starts `libSceFios2.prx` and `libc.prx`, enters the entry point, allocates 4.8 GB, creates 18 threads and gets as far as building draw commands. It stops waiting for an answer from the graphics card (`sceGnmDingDong` / `sceGnmSubmitDone`), which are still stubs.
- Not checked: the fine behavior of mutexes and queues under contention (the separate tests for these parts were not written); the ten network, PSN, trophy, AJM and video decoding libraries do not exist yet.

### 14/11/2026 — Census of the game's files
- `tools\selfdump.py`: reads the PS4's program files (SELF/ELF) and lists what the loader needs: segments, dynamic tables, modules and libraries, symbols, relocations, TLS model and the byte patterns of the thread pointer. The reports go to `local\analysis\` and do not go into the repository.
- Result on game 1.07: the executable and the two libraries it carries (`libc.prx`, `libSceFios2.prx`) ask for **417 system symbols in 27 libraries**; another 153 are resolved among the three files. The executable exports nothing, has 95,231 relative relocations and 3,616 thread pointer reads, all in the same form.
- A fact that changes the loader: the executable's entry point calls its own initialization routine; the loader must not call it again.

### 14/11/2026 — Project created
- The owner's decision: rewrite the port from scratch, only with code written in this project. The previous build (axylpup's shadPS4 fork) was set apart and stays as a playable version and a comparison model.
- Repository structure, GPL-3.0 license, build with clang-cl + CMake + Ninja (`build.ps1`), single-file check (`tools\check.ps1`). Checked: a call in the PS4 convention (`PS4_ABI`) compiles and runs.
- Technical project in `docs\PROJECT.md` (decisions, the origin of each one, six milestones) and the milestone 1 contract in `docs\m1-contract.md`.
- Milestone 1 code contracts: types and log (`src\base`), PS4 function registry (`src\hle\hle.h`), read program file (`src\loader\module_image.h`), game memory, threads, thread pointer, modules and execution (`src\core\*.h`), PS4 error numbers (`src\kernel\errors.h`).
