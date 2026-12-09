# AGENTS.md — Second Son Native

Instructions for any agent working in this repository. Read first: `docs/DEVELOPMENT.md` (the state and the next step; `README.md` and `README.pt-BR.md` are the short pages for players), `CHANGELOG.md`, `docs/PROJECT.md` and `docs/m1-contract.md`. Notes about the machine and from the owner, if they exist, are in `AGENTS.local.md` (not versioned).

## Project rules

1. **Authorship.** All code here is written in this project. Other projects (shadPS4, community ports) may be read to learn facts: file formats, the meaning of a PS4 function, the layout of a structure, addresses in the executable. Never copy or transliterate their code. A layout dictated by the PS4 is a fact; write it from the fact. Official system interfaces are not covered by this rule: the Windows SDK and the Vulkan and SPIR-V (Khronos) headers are dependencies, live in `third_party\` outside the repository and are downloaded by `tools\fetch-deps.ps1`. NVIDIA's DLSS kit (under its own license) also lives in `third_party\` (`tools\fetch-deps.ps1 -Dlss`), but only the optional bridge `dlss-bridge\` (MIT license, loaded by the port at run time) uses it: the port's code includes nothing from NVIDIA, and no NVIDIA file (not even `nvngx_dlss.dll`) goes into the repository. NVIDIA's Streamline kit (MIT; `tools\fetch-deps.ps1 -Streamline`, in `third_party\Streamline-sdk`) is used the same way, only by the optional bridge `dlssg-bridge\` (MIT) for DLSS Frame Generation; its DLLs, `nvngx_dlssg.dll` and `NvLowLatencyVk.dll` are copied into the build folder only. AMD's FSR SDK (2.4.0 since 05/12/2026; AMD's own licence, `Kits\FidelityFX\docs\license.md`: the signed DLLs may be redistributed in binary form only, with the notice, and may not be reverse engineered, so the bridge does not patch or hook them) is in `third_party\` as well (`tools\fetch-deps.ps1 -Fsr`), used only by the optional bridge `fsr-bridge\` (MIT); AMD's signed runtime (`amd_fidelityfx_loader_vk.dll`, `amd_fidelityfx_upscaler_vk.dll`, `amd_fidelityfx_framegeneration_vk.dll`) may be shipped next to the program with that notice, and never goes into the repository.
2. **Nothing from the game in the repository.** Executables, disassemblies, data, saves and analyses that contain the game's code stay in `local\`. The one exception, at the owner's request (05/12/2026): screenshots of the port running, in `docs/images`, for the player pages; never a file taken out of the game (textures, art, sound, video).
3. **Understand before measuring.** First what the game does and asks for (its files, the import census, the run log); measuring only confirms a specific change.
4. **Documentation is part of the step.** Each step updates `docs/DEVELOPMENT.md` (state and "Next step") and `CHANGELOG.md` (a dated entry); a change a player sees also updates `README.md` and `README.pt-BR.md`, which say the same in English and Portuguese.
5. **Disk writes are measured.** No file larger than 1 MiB is rewritten whole more than once per run. Code that writes to disk during play states MiB per hour of play in its CHANGELOG entry, read from the `disk:` line.

## Conventions

- **Language:** everything in English: code, comments, commits, docs and the port's on-screen text. Two exceptions, both translations of an English original: the launcher's Portuguese texts and the player pages `README.pt-BR.md` and `docs/package/LEIAME.txt`.
- **Code:** C++20, clang-cl. Types and functions in `PascalCase`, variables in `snake_case`, constants `kPascalCase`. Headers with `#pragma once` and the line `// SPDX-License-Identifier: GPL-3.0-or-later` (in `dlss-bridge\`, `MIT`).
- **Functions called by the game** take `PS4_ABI` and are registered with `HLE_FUNCTION("library", "name", function)` (`src/hle/hle.h`). A short comment saying what the PS4 function does and what this implementation does not cover yet.
- **Log** with `LOG_INFO("channel", ...)` (`src/base/log.h`); one channel per area: `loader`, `linker`, `kernel.mem`, `kernel.thread`, `kernel.fs`...
- **No C++ exceptions crossing the game's code.** Functions called by the game return an error code.
- **No resuming hardware exceptions** on the game's threads (no tracking memory by page faults): the PS4 code uses the area below the stack pointer.

## Commands

```powershell
.\tools\fetch-deps.ps1                        # once: official Vulkan and SPIR-V headers in third_party\
.\build.ps1                                   # builds everything: build\RelWithDebInfo\ssn.exe
.\tools\check.ps1 src\kernel\memory.cpp       # checks one file on its own, without touching build\
.\tools\check.ps1 -Exe out\t\t.exe a.cpp b.cpp # builds a small test program
python tools\selfdump.py local\game-bin\eboot.bin --report out.md   # census of a PS4 file
```

## Safe running

- `ssn.exe` is a console program; it only opens a window with `--window=1` (screen chosen by `--display=N`). Always run it with `--timeout_seconds=N`.
- Changed the shader translator? Run with `--gpu_view=1 --translator_check=1 --compute_check=1 --shader_dump=1 --vk_validation=1` and run the Vulkan SDK's `spirv-val` on the files in `local\captures\spirv\`. The log must end with every vertex program matching the interpreter (the `translator check:` line), with zero programs never compared, zero still waiting for another try and zero times that the inputs on the card differed on that line (a number there is a finding about the copy of the game's memory to the card, not a pass), every compute program that differs being among those that differ only in values that depend on rounding (the `compute check:` line: "N differ (N only in values that depend on rounding)"; on save 06 there were 37 to 48 on 19/11, particles with random numbers in float), no warning of an absurd number written to memory (the `compute check: program ... wrote ... the interpreter has ...` lines; the check does not flag it as a difference when the interpreter gets it wrong the same way) and zero validation messages.
- Changed the interpreter (`src\gpu\gcn_interp.cpp`)? Also run the unit test: `.\tools\check.ps1 -Exe out\t\gcn_interp_test.exe src\tests\gcn_interp_test.cpp src\gpu\gcn_interp.cpp` and then `out\t\gcn_interp_test.exe` (it must give 0 failures).
- The flicker test (`.\tools\flicker_test.ps1`: three still runs in front of the box on the pier, it must end in `PASS`) stopped being routine on 21/11/2026, at the owner's request: every run has passed since the fix of 18/11. Run it only if flicker shows up in a picture or in a report from the owner. Changed the translator, the memory sync or the order of the batches? Keep running the validation, the pictures and the tunnel with combat and `--gpu_sync_gap=2`.
- Every test run that touches what shows on screen keeps pictures: `.\tools\shots.ps1` (it asks the port's window for its picture; never capture the whole screen, which may have other windows of the owner's).
- Recorded frames played back without the game (`.\tools\replay.ps1`, recordings in `local\captures\replay\`): the same frames every time, in seconds. After a change of the renderer: `.\tools\replay.ps1 -Name all -Check` (a picture that changed must be looked at; if it is right, `-Accept`). Speed A/B: `-Option <setting> -Values 0,1 -Runs 5` (plays alternate; timing plays take no picture, which would change the walker's path). The game's own time, sound and input are not in a replay: the final number comes from a live run (`tools\speed.ps1`).
- The game may only write to `local\user\`. The game's folders are read-only.
- Every run ends with a `disk:` line in the log (what the process wrote, and the driver's pipeline cache and the bundle of translations each). The scripts of `tools\` that start the game read it (`tools\disk_budget.ps1`) and end with `DISK BUDGET EXCEEDED` when the caches wrote over 64 MiB that the log does not explain; `tools\replay.ps1` always passes `--gpu_cache_write=0`. The cache write rules (one write of the driver cache's base, at the end of the start's preparation; the bundle only appended to; no write by frame count, time or pipelines made) are in the comments before `DriverCachePath` and `TranslationBundle` in `src\gpu\renderer.cpp`: the numbers there (256, 64 MiB) change only at the owner's word.
- There is a ceiling on the memory handed to the game (`AddrSpace::SetCommitLimit`); do not remove it in tests.

## Git

- Work on the `dev` branch. Other branches only with the maintainer's approval.
- Commits in the maintainer's name, with no co-author lines, sent with the command-line `git`.

## Do not touch

- `local\game-bin\` and the folders of the game copy: read-only.
- `LICENSE`.
