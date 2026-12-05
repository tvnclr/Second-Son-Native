<h1 align="center">Second Son Native</h1>

<p align="center">
  <strong>English</strong> · <a href="README.pt-BR.md">Português</a>
</p>

<p align="center">
  <strong>inFAMOUS Second Son on PC, as a native port written from scratch.</strong><br/>
  Your own copy of the PS4 game, a launcher, and Play.
</p>

<p align="center">
  <img alt="Platform: Windows 10 and 11" src="https://img.shields.io/badge/platform-Windows%2010%20%7C%2011-0078D4"/>
  <img alt="Graphics: Vulkan 1.3" src="https://img.shields.io/badge/graphics-Vulkan%201.3-AC162C"/>
  <img alt="Status: playable, in development" src="https://img.shields.io/badge/status-playable%2C%20in%20development-E0452B"/>
  <img alt="Languages: English and Português" src="https://img.shields.io/badge/languages-English%20%7C%20Portugu%C3%AAs-4C9A2A"/>
  <a href="LICENSE"><img alt="License: GPL 3.0" src="https://img.shields.io/badge/license-GPL--3.0-blue"/></a>
</p>

---

Second Son Native runs the original game code of **inFAMOUS Second Son** (PS4, update 1.07) directly on a Windows PC. It is not an emulator you have to set up: it is one program made for this one game. It gives the game what the console gave it (system, graphics through Vulkan, sound, controllers, saves) and adds what a PC player expects.

**The game is not included.** You need your own copy, extracted from your own PS4.

<p align="center">
  <img src="docs/images/setup-en.png" width="49%" alt="First start: the launcher asks where the game is"/>
  <img src="docs/images/game-en.png" width="49%" alt="The launcher checks the copy and offers its languages"/>
</p>

## Features

- **A launcher that sets everything up.** The first start asks, one step at a time, where the game is, where to keep your saves, the language, the graphics card and the picture basics. It checks your copy and says in plain words what is missing.
- **Above 60 frames a second.** The PS4 game is limited to 30 or 60. Here it runs with no limit, or with the limit you choose.
- **DLSS and FSR.** NVIDIA DLSS on RTX cards, AMD FSR 3.1 on the others, and frame generation from both.
- **Keyboard and mouse made for the game.** A real mouse camera, button prompts repainted in the game's own graffiti style, and every key can be changed in the game with F1.
- **Controllers.** Xbox-style controllers, DualSense and DualShock 4 (touch pad, motion sensor, light bar and vibration included).
- **Both copies of the game.** European (CUSA00004) and American (CUSA00223), each with its own languages, voices, add-ons and saves.
- **Saves you can manage.** A backup before every play, several playthroughs kept side by side, and a folder of your choice.
- **English and Brazilian Portuguese** in the launcher.

## Requirements

| | |
|---|---|
| **Game** | Your own copy of inFAMOUS Second Son, extracted from your PS4 to a folder, with update 1.07 |
| **System** | Windows 10 or 11, 64-bit |
| **Graphics card** | Vulkan 1.3 with up-to-date drivers. Developed and tested on an NVIDIA RTX 4060 (8 GB) |
| **Memory** | 16 GB |

AMD and Intel cards are expected to work but have not been tested yet: reports are welcome.

## Install

1. Download the newest zip from [Releases](https://github.com/tvnclr/Second-Son-Native/releases).
2. Unzip it anywhere, for example `C:\Games\Second Son`.
3. Open `SecondSon.exe` and follow the first-start steps.
4. Press **Play**. The first start prepares the game for your graphics card and takes a little longer.

Nothing is installed on Windows. Everything the port writes stays in the `local` folder next to `SecondSon.exe`; your copy of the game is never changed.

### Which download?

| File | For whom |
|---|---|
| `SecondSon-<version>-win64.zip` | Players. It only plays. |
| `SecondSon-<version>-win64-testers.zip` | Testers. The same game, plus the tools to report a problem (below). |

## In the game

| Key | What it does |
|---|---|
| **F1** | Keyboard and mouse controls, and the mouse speeds |
| **Alt+F4** | Closes the game |
| **F8** | Testers' edition: marks the moment for a report |

## Reporting a problem (testers' edition)

1. Saw something wrong? Press **F8** right then. The port keeps that moment: pictures of the game, the two seconds before, the save and your button presses.
2. Close the game. The launcher asks what you saw: write it in your own words.
3. In the launcher: **Settings → Sessions and reports → Create report**. It makes one zip file.
4. Send that file to the person who gave you the testers' edition.

The file holds the port's record of that session, your F8 marks, what you wrote, and your Windows version and graphics card. Nothing of the game itself and no other file of your computer.

## Status

The game is playable from the start; the story has been played through to about 60% in the port and the rest is being checked. Expect bugs: this is why the testers' edition exists.

- [x] The whole opening, new game, saves, sound, films
- [x] Launcher with first-start setup, both copies of the game, languages and add-ons
- [x] Keyboard and mouse, Xbox-style and PlayStation controllers
- [x] DLSS, FSR, frame generation, no frame limit
- [x] Download packages that run from any folder
- [ ] The second half of the story checked from start to end
- [ ] 144 frames a second without frame generation
- [ ] Trophies kept between sessions

## Build from source

Requirements: Visual Studio 2022 (C++), LLVM (clang-cl), CMake, Ninja and the .NET 8 SDK.

```powershell
.\tools\fetch-deps.ps1           # once: the Vulkan and SPIR-V headers
.\build.ps1                      # the port: build\RelWithDebInfo\ssn.exe
.\tools\package.ps1 -Version 0.1.0   # the two download packages in out\release
```

How the port works, its current state and the next steps are in [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md); the history of every change is in [CHANGELOG.md](CHANGELOG.md).

## How it was made

All the code here was written for this project. Other projects were read only to learn facts about the PS4 (file formats, what a system function does); they are listed in [docs/PROJECT.md](docs/PROJECT.md). Nothing of the game is in this repository.

## License

[GPL-3.0](LICENSE). Copyright (C) 2026 tvnclr.

inFAMOUS Second Son is a trademark of Sony Interactive Entertainment, developed by Sucker Punch Productions. This project is not affiliated with or endorsed by them. DLSS is a trademark of NVIDIA; FSR is a trademark of AMD.
