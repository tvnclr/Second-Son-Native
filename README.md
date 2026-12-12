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
  <img alt="Status: 100% completed" src="https://img.shields.io/badge/status-100%25%20completed-2E8B57"/>
  <img alt="Languages: English and Português" src="https://img.shields.io/badge/languages-English%20%7C%20Portugu%C3%AAs-4C9A2A"/>
  <a href="LICENSE"><img alt="License: GPL 3.0" src="https://img.shields.io/badge/license-GPL--3.0-blue"/></a>
</p>

<h3 align="center"><a href="https://github.com/tvnclr/Second-Son-Native/releases/latest">Download the latest version</a></h3>

<p align="center">
  About 110 MB · nothing to install · <strong>the game is not included: you need your own copy</strong>
</p>

<p align="center">
  <a href="#features">Features</a> ·
  <a href="#what-you-need">What you need</a> ·
  <a href="#install">Install</a> ·
  <a href="#controls">Controls</a> ·
  <a href="#known-problems">Known problems</a> ·
  <a href="#found-a-problem">Found a problem?</a>
</p>

<p align="center">
  <img src="docs/images/game-market.jpg" width="100%" alt="The night market in Seattle, running in the port"/>
  <sub>The port running at 1080p with DLSS Quality on an RTX 4060 and a Ryzen 7 9800X3D.</sub>
</p>

---

Second Son Native runs the original game code of **inFAMOUS Second Son** (PS4, update 1.07) directly on a Windows PC. It is not an emulator you have to set up: it is one program made for this one game. It gives the game what the console gave it (system, graphics through Vulkan, sound, controllers, saves) and adds what a PC player expects.

> [!IMPORTANT]
> The game is not included and is never downloaded. You need your own copy of inFAMOUS Second Son, extracted from your own PS4. This is an unofficial project, not affiliated with Sony Interactive Entertainment or Sucker Punch Productions.

| | |
|---|---|
| ![Delsin in a cut-scene](docs/images/game-delsin.jpg) | ![A rooftop at sunset](docs/images/game-rooftop.jpg) |
| *Cut-scenes play as on the PS4* | *Seattle at sunset* |
| ![The city in the rain](docs/images/game-city.jpg) | ![The tunnel at the start of the game](docs/images/game-tunnel.jpg) |
| *The city, with the game's own HUD* | *Keyboard and mouse, or a controller* |

## Features

- **A launcher that sets everything up.** The first start asks, one step at a time, where the game is, where to keep your saves, the language, the graphics card and the picture basics. It checks your copy and says in plain words what is missing.
- **Above 60 frames a second.** The PS4 game is limited to 30 or 60. Here it runs with no limit, or with the limit you choose. On the tested PC (below): about 109 in the city and 99 in the night market, at 1080p with DLSS Balanced and no frame generation.
- **DLSS and FSR.** NVIDIA DLSS (the current 310.9 kit) on RTX cards (the launcher downloads NVIDIA's files from NVIDIA with one click), AMD FSR on every other card (FSR 4 on the Radeon cards that run it, FSR 3.1 on all the rest, or the one you choose), and frame generation from both.
- **Keyboard and mouse made for the game.** A real mouse camera, button prompts repainted in the game's own graffiti style, and every key can be changed in the game with F1.
- **Controllers.** Xbox-style controllers, DualSense and DualShock 4 (touch pad, motion sensor, light bar and vibration included).
- **Both copies of the game.** European (CUSA00004) and American (CUSA00223), each with its own languages, voices, add-ons and saves.
- **Saves you can manage.** A backup before every play, several playthroughs kept side by side, and a folder of your choice.
- **English and Brazilian Portuguese** in the launcher.

<p align="center">
  <img src="docs/images/setup-en.png" width="49%" alt="First start: the launcher asks where the game is"/>
  <img src="docs/images/game-en.png" width="49%" alt="The launcher checks the copy and offers its languages"/>
</p>

## What you need

| | |
|---|---|
| **Game** | Your own copy of inFAMOUS Second Son with update 1.07 (see below) |
| **System** | Windows 10 or 11, 64-bit |
| **Processor** | 64-bit with AVX (any gaming processor of the last ten years) |
| **Graphics card** | Vulkan 1.3 with up-to-date drivers; 8 GB of video memory tested (the game uses about 6.5 GB at 1080p) |
| **Memory** | 16 GB |

**The one PC it was tested on:** NVIDIA RTX 4060 (8 GB), Ryzen 7 9800X3D, 32 GB, Windows 11. Slower machines have not been measured yet. **AMD and Intel cards are untested:** they are expected to work with FSR, and reports are welcome.

### Your game files

The launcher asks for two folders and checks them for you:

- **The game folder**: the one that holds `eboot.bin` and `sce_sys`. Either the European copy (CUSA00004) or the American one (CUSA00223).
- **The folder of update 1.07**: found by itself when it sits next to the game folder.
- Add-ons are optional: a folder with the copy's `.pkg` files.

## Install

1. Download the newest zip from [Releases](https://github.com/tvnclr/Second-Son-Native/releases/latest).
2. Unzip it anywhere, for example `C:\Games\Second Son`. Do not run it from inside the zip.
3. Open `SecondSon.exe` and follow the first-start steps. Windows may show "Windows protected your PC" because the program is not signed: choose **More info**, then **Run anyway**.
4. Press **Play**. The first start prepares the game for your graphics card (under a minute on the tested PC); later starts are fast.

With an NVIDIA card, the launcher offers to download NVIDIA's DLSS files from NVIDIA's own GitHub (63 MB; they are not in the zip because of NVIDIA's licence). Without them the game uses FSR.

Nothing is installed on Windows. Everything the port writes stays in the `local` folder next to `SecondSon.exe`; your copy of the game is never changed.

**Updating:** from version 0.2.0 on, the launcher offers each new version by itself (from 0.5.0 on, Settings > Launcher > **Check for updates** also looks at once). Versions 0.1.1 and 0.1.2 have no update check: download the newest zip by hand and unzip it over the old folder. Your saves and settings (the `local` folder) stay.

### Which download?

| File | For whom |
|---|---|
| `SecondSon-<version>-win64.zip` | Players. It only plays. |
| `SecondSon-<version>-win64-testers.zip` | Testers. The same game, plus the tools to report a problem (below). |

## Controls

Controllers work as they are. With the keyboard and mouse, the prompts on screen show your keys, and **F1** in the game changes any of them and the mouse speeds.

| PS4 control | Keyboard and mouse |
|---|---|
| Left stick (move) | W A S D |
| Right stick (camera) | Mouse |
| Cross / Circle / Square / Triangle | Space / Left Shift / C / F |
| L1 / R1 | Q / E |
| L2 (aim) / R2 (shoot) | Right mouse button / Left mouse button |
| L3 / R3 | U / O |
| D-pad | Arrow keys |
| Options | Enter or Esc |
| Touch pad: press / left / right | Tab / R / G |
| Touch pad: a finger sliding | Hold T and move the mouse |
| Spray can: turn sideways / shake | Hold Z / hold X, the mouse aims |

On an Xbox-style controller the touch pad is the View button (hold it and move the right stick to slide a finger; tap it to press), and pressing both sticks together turns the motion sensor on for the spray can.

| Key | What it does |
|---|---|
| **F1** | Controls and mouse speeds |
| **Alt+F4** | Closes the game |
| **F8** | Testers' edition: marks the moment for a report |

## Known problems

- At night, lights (neon signs, street lamps, the neon powers, shell casings) can leave a glowing trail or still copies over dark scenery, mostly a far hillside, for about a fifth of a second. Smaller since 0.2.1; the red streaks behind the forest fire's embers are gone since 0.5.2; since 0.5.3 (with DLSS or FSR at Quality or Balanced) the neon shots' bursts and swirls leave far fewer copies on far scenery, while copies left by fast things passing a far hillside (the neon dash's ribbons) can still be seen. Since 0.5.3 a far light that switches on may flash once before it stays. If you see a trail, press F8 at that moment.
- No trophies yet. The game asks for them and the port only answers yes: nothing shows when you earn one, and nothing is kept. They are planned, but last on the list: nothing else in the port depends on them.
- FSR 4 is in but could not be tried: there is no AMD card on the development PC. If it misbehaves on yours, choose FSR 3.1 in the launcher (Settings → Screen and picture → FSR version) and tell us.
- NVIDIA's frame generation only generates while the game window has the keyboard focus.
- Above 60 frames a second, cloth (jackets, flags) may move slightly differently from the PS4.

## Found a problem?

Tell us in [Issues](https://github.com/tvnclr/Second-Son-Native/issues): what you were doing, your graphics card, and the session's log (launcher: **Settings → Sessions and reports → Open last session**).

<details>
<summary><b>Testers' edition: one file with everything</b></summary>

1. Saw something wrong? Press **F8** right then. The port keeps that moment: pictures of the game, the two seconds before, the save and your button presses.
2. Close the game. The launcher asks what you saw: write it in your own words.
3. In the launcher: **Settings → Sessions and reports → Send report**. It makes one zip file and sends it to the developer of the port, and to nobody else.
4. No internet, or it could not be sent? The launcher keeps the file and says where: send it to the person who gave you the testers' edition. **Create report** only makes the file.

The file holds the port's record of that session, your F8 marks, what you wrote, and your Windows version and graphics card. Nothing of the game itself and no other file of your computer.

</details>

## Status

- [x] The whole game at 100%: every main and side mission and everything else in the game, the add-ons (DLC) included, to the end credits
- [x] New game, saves, sound, films
- [x] Launcher with first-start setup, both copies of the game, languages and add-ons
- [x] Keyboard and mouse, Xbox-style and PlayStation controllers
- [x] DLSS, FSR 4 and 3.1, frame generation, no frame limit
- [x] Download packages that run from any folder
- [ ] 144 frames a second without frame generation
- [ ] FSR 4 confirmed on a real AMD card
- [ ] Trophies (planned, last on the list): a notice when you earn one, the list, kept between sessions

<details>
<summary><b>Build from source</b></summary>

Requirements: Visual Studio 2022 (C++), LLVM (clang-cl), CMake, Ninja and the .NET 8 SDK.

```powershell
.\tools\fetch-deps.ps1               # once: the Vulkan and SPIR-V headers
.\build.ps1                          # the port: build\RelWithDebInfo\ssn.exe
.\tools\package.ps1 -Version 0.1.0   # the two download packages in out\release
```

How the port works, its current state and the next steps are in [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md); the history of every change is in [CHANGELOG.md](CHANGELOG.md).

</details>

## How it was made

All the code here was written for this project. Other projects were read only to learn facts about the PS4 (file formats, what a system function does); they are listed in [docs/PROJECT.md](docs/PROJECT.md). No file of the game is in this repository; the pictures on this page are screenshots of the port running.

## License

[GPL-3.0](LICENSE). Copyright (C) 2026 tvnclr.

inFAMOUS Second Son is a trademark of Sony Interactive Entertainment, developed by Sucker Punch Productions. This project is not affiliated with or endorsed by them. DLSS is a trademark of NVIDIA; FSR is a trademark of AMD.
