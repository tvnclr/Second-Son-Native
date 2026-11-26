# DLSS in the port (plan)

Step 3 of the order agreed with the owner to reach 144 frames per second (6.9 ms per frame). Here are the facts already known and the order of the steps. Rule of `AGENTS.md`: from other projects, only facts and the way of doing things, never code.

## Why and when

- DLSS draws the scene with fewer pixels and completes the final picture. It cuts the work of the **graphics card** (in the market at night, about 10.2 ms per frame on 21/11).
- In the market (the heaviest place) the frame is held back by the command **reader** (about 9.8 ms) plus the game's own work (about 3 ms), one after the other, while the card works at the same time. There DLSS gives little for now (at 720p, about 0.45 ms).
- But in the lighter places the card already holds the frame back: in the tunnel with combat, at 720p, from 86 to 122 frames per second (21/11). There the game waits for the card to finish the compute work it has just sent (`docs/game-and-port-together.md`, "The game waiting for the card").
- For the 144: the reader and the game together below 6.9 ms, and the card too. DLSS is the card's part.

## Facts from the old build (earlier work of this project)

- The game's anti-aliasing is **SMAA T2x**. Its final draw (the "resolve", pixel program `a6d23116`) reads exactly what DLSS asks for: the color after tone mapping (RGBA8), the scene's depth and the motion vectors (RG16F). The interface is drawn over its result.
- The game moves the camera between two positions a quarter of a pixel apart, every other frame (the T2x "jitter"). The position's index is in the constant of the SMAA weights draw, two draws before the resolve.
- The size the game draws at comes from eight values 1920 and 1080 written in the code itself, in the function that sets up the renderer's sizes. The old build swapped these values at load time (720p, 480p, or above 1080p) and everything the game creates follows the new size: the pictures, the interface and the camera.
- In the engine's cutscenes the game turns SMAA off and draws at 720p; the old build passed these frames through DLSS too.
- The old build's DLSS went in through NVIDIA's Streamline, with the player's own DLLs in a folder next to the program. The owner found the result weak.

## Facts from the community (cloud research of 21/11, US$ 4.05)

Full report in `C:\Claude folder\cloud-research\relatorios\2026-11-21_0428-dlss-no-bloodborne-emulado\relatorio.md`.

- **Bloodborne, eFMann's shadPS4 fork** (the most complete, DLSS in a released version):
  - lowers the resolution by swapping bytes of the executable at load time (the community's "Resolution" and "Decoupled UI"); in "Decoupled" mode only the 3D scene shrinks, the post-processing and the interface stay at the screen's size;
  - DLSS goes in at the first draw of the interface (found by the program's code) or in place of the pass that enlarges the scene;
  - they turn off the game's anti-aliasing, chromatic aberration and depth of field; the motion blur becomes a plain copy (it left trails);
  - the jitter is theirs (Halton sequence, 8 positions or more), only on the scene's draws: full screens, draws of up to 6 indices, the interface and stencil masks go without;
  - textures: a level-of-detail bias of log2(render/output) − 1, or else they come out blurry;
  - DLSS is called through NVIDIA's NGX, by a small bridge DLL loaded at run time; `nvngx_dlss.dll` goes next to the program.
- **bbport** (a native Bloodborne port that owns its pictures, like us): tried smaller pictures "underneath" with the game thinking it drew at 1080p; it got expensive (copies every frame) and went back to swapping the game's size at load time.
- **kam0n4ik's Second Son port** (the same game, the same update 1.07):
  - the engine keeps two sizes, the screen's and the render size (the PS4 Pro path), both written in the code; they write a smaller render size before starting, and the engine derives by itself the half and quarter buffers and the light grid. The game's own final draw scales the scene to the screen's picture;
  - the `CFxVelocityBuffer` pass writes RG16F motion vectors at the render size (camera and objects); the depth is **inverted** D32F; the tone mapping plus SMAA T2x write RGBA8 at the render size;
  - the interface overwrites the scene's depth: they copy the depth and the vectors when the velocity pass ends;
  - DLSS goes in at the first draw into the screen's picture that reads the RGBA8 scene of the render size; DLSS's output takes the place of that texture and the game draws the interface at 1080p over it. Videos and menus do not pass the test and stay as they are;
  - their own jitter (Halton) on the scene's draws before the velocity pass, and **the SMAA T2x jitter turned off** (with both together the picture blurred);
  - an NVIDIA trap: the `VK_NVX_binary_import` extension starts CUDA, which wants about 48 GiB of addresses below 1 TiB. The game's memory had already taken that area and creating the device failed; the way out was to start CUDA before reserving the game's memory;
  - the cost of DLSS on an RTX 2060: 2.6 ms (Quality), 4.2 ms (Performance).

## How it fits in this port

- **Smaller pictures with no trick:** the port creates each picture with the size the draw's registers give (`ColourTarget`, `DepthTarget`, `CreateTargetImage`). If the game draws at a smaller size, the port's pictures shrink by themselves.
- **Stuck at 1920x1080 today:** `IsScenePass` and `kWidth`/`kHeight` in `src/gpu/renderer.cpp`, and `geometry_view.cpp`. They need to follow the render size.
- **Base mode:** `sceKernelIsNeoMode` answers 0 (regular PS4). Still to check whether the two-size path works in this mode.
- **Addresses below 1 TiB:** the game's memory is also below 1 TiB (`src/core/addrspace.h`), but the port only reserves what it uses and leaves free from `0x50'0000'0000` up to 1 TiB. **Checked on 21/11:** with the game's memory already reserved, the device is created with NVIDIA's extensions (which start CUDA) and NGX starts; the other port's trap does not show up here.
- **NVIDIA's code (decided on 21/11):** it goes in through a separate bridge DLL, `dlss-bridge\ssn_dlss.dll`, under the MIT license, the only part that talks to NGX. The port (GPL-3) loads it at run time and runs as before without it. NVIDIA's kit (headers, import library and license, 4.5 MB) lives in `third_party\DLSS`, downloaded by `tools\fetch-deps.ps1 -Dlss`; `nvngx_dlss.dll` lives in `local\dlss\` (`dlss_dir`) or next to the program. Nothing from NVIDIA goes into the repository.

## The bridge (21/11)

- `--dlss=quality` (or `dlaa`, `balanced`, `performance`, `ultra_performance`; `off` is the default) loads `ssn_dlss.dll`, asks NGX for the Vulkan extensions DLSS wants, creates the device with them and starts NGX. `--dlss_dir=` says where `nvngx_dlss.dll` is; `--dlss_verbose=1` puts NGX's lines in the log (it always writes its own in `local\logs\ngx\`).
- On the RTX 4060 (21/11): instance `VK_KHR_get_physical_device_properties2`; device `VK_NVX_binary_import`, `VK_NVX_image_view_handle`, `VK_KHR_buffer_device_address`, `VK_KHR_push_descriptor`, and the `bufferDeviceAddress` feature turned on.
- The sizes DLSS asks for at 1920x1080, read from it: DLAA 1920x1080, Quality 1280x720, Balanced 1114x626, Performance 960x540, Ultra performance 640x360.
- The identifier: a GUID of the project's own with the "custom" engine type (with no number given by NVIDIA, it is the path the guide prescribes).
- It does not change the picture yet.

## DLSS in the game (21/11)

- **How it goes in:** when the motion vectors pass ends (an RG16F picture of the scene's size, drawn with the scene's depth), the port keeps a copy of that depth in a picture of its own: the game clears it before the last pass. In the last pass, DLSS receives the scene (the picture the last pass would read, already with the game's anti-aliasing and the draws that come after it), the kept depth and the vectors, and writes a picture of its own of the final picture's size (1920x1080). The game's last pass runs as normal, but reading DLSS's picture in place of the scene (the way of kam0n4ik's port: whatever else this pass does still happens). The interface comes on top, at 1080p.
- **Values:** vectors with a scale of (−width, −height) of the scene (the game writes "current − previous" as a fraction of the picture, y downward; DLSS wants pixels pointing to the previous frame); inverted depth; `MVLowRes`; color after tone mapping (`IsHDR` off); the port's own jitter (below). The history starts over when a frame goes without DLSS. `--dlss_motion_flip=1` flips the vectors' sign, for testing.
- **Scene size:** with `--dlss=<mode>` and without `render_scene_height`, the scene follows the mode, in multiples of 8 as the loader requires: Quality 1280x720, Balanced 1112x624 (DLSS suggests 1114x626), Performance 952x536 (it suggests 960x540), Ultra performance 640x360. Only when `ssn_dlss.dll` and `nvngx_dlss.dll` are there; without them the game stays at its own size and with its own jitter. DLAA (the whole scene) does not exist here yet: `dlss=dlaa` leaves DLSS off. If DLSS fails with the game already running (a card without DLSS, for example), the scene stays smaller and with FXAA, without DLSS.
- **Checked (tunnel with combat, Quality):** Vulkan validation with no message at all; the right picture (scene, character, car, lights, subtitle). Cost on the card: 6.49 ms per frame with the game's own upscale at 720 lines, 7.98 ms with DLSS (about 1.5 ms for DLSS, model K, the transformer). The whole frame came to 10.00 ms in both: since the morning of 21/11 the pace sits at 100 frames per second on monitor 2 (the city at 720 lines also gives 10.00 ms, against 8.77 in the morning): monitor 2 is now plugged into the processor's integrated graphics (AMD, 100 Hz), and each picture is copied from the RTX to it. For now only the card's times and the port's work times are good for comparing.
- **Jitter (21/11, done):** with DLSS on, the loader swaps one instruction of `CameraJitter` (at + `0x472905`, `and al, dl` becomes `xor al, al`): the SMAA T2x byte is always 0, the game's camera no longer jitters and the anti-aliasing pass runs FXAA. The port shifts the viewport of the scene's draws (Halton 2,3 minus a half, 18 positions in Quality) and passes the same value to DLSS. Shifted: the draws into the scene's depth, with depth test, before this frame's vectors pass, and with more than 6 indices, or indirect, or with more than one instance. Checked in the tunnel: the vectors pass keeps running without T2x; about 4,170 shifted draws per frame; validation with no messages; the right picture; the card the same (7.93 ms).
- **Texture bias (21/11, done):** the shifted draws read the textures log2(render/output) − 1 levels sharper (NVIDIA's guide; −1.58 in Quality), with samplers of their own (from 36 to 57 in the tunnel, the limit is 128). Validation with no messages.
- **No FXAA before DLSS (26/11, done, on by default; `--dlss_skip_fxaa=0` undoes it):** until then DLSS got the scene after the game's FXAA at the scene's size, which softened edges and thin detail before DLSS could rebuild them. The game has a path of its own with no anti-aliasing: the small function at executable + `0x1901a0` sets a byte (+ `0xe86e3d`, the one the other Second Son port sets for its "off" setting) every frame to "a flag at `0x801D0CBD5` is set and the T2x byte is 0", and with that byte set the pass at + `0x1929c0` leaves the T2x resolve and the FXAA out and the tone mapping writes straight to the scene's picture. The loader changes `and cl, al` at + `0x1901ce` into `mov cl, al`: with the T2x byte held at 0 the byte is always 1. The byte's two other readers (around + `0x195880`) are in code that runs only with that flag set, which it is not here. Measured in the city standing still, full screen at 1920x1080, same moment, sharpness of the same crops against 1080 lines (mean difference of brightness between neighbouring pixels): the far tree -27% with the FXAA and -1% without; the far sign -14% and +1%; the near ground and the character -18% and -5%. Speed the same (city 9.68 ms with and 9.66 without; the card 7.40 and 7.35 ms). Tunnel with combat and every check: 689 of 689 programs agree, 0 validation messages, the right picture. Not checked: shimmer on thin things in motion (the measure rewards any edge, aliasing included); the owner's eye decides. Pictures: `local\captures\dlss-sharpness\`.
- **Known defect, found by the owner on 26/11: far lights blink.** Standing still at the Poem Tree corner (save 10), the glow of some distant lamps goes on and off from frame to frame. Measured on a 97x93 part of the final picture around one of them (`--gpu_watch_*`, 20 s, brightness of the part per frame): without DLSS the largest step between two frames is 1.3 levels and no frame jumps and comes back; with Quality the mean step is 0.54 levels and about 105 frames jump by more than a level and come back; with Balanced the mean step is 3.7 levels, the largest 15, and a third of all frames jump. The same with and without the game's FXAA, so the change above did not cause it. Cause, read with `--gpu_trace` and `--gpu_probe_x/y` over six frames in a row: the lamp itself is smaller than one pixel of the small scene and very bright (about 85 in the lit scene's float picture, against 0.002 around it). With the port's jitter the lamp falls on a pixel centre in some frames (two of six here) and between centres in the others, where it is not drawn at all. The game's bloom is computed from that one frame, before DLSS, so the whole glow is there or not. DLSS gets the picture after tone mapping and bloom and cannot put it back together. The occlusion queries of the game are not involved (shifting their draws with the scene changed nothing). The proper cure is NVIDIA's own advice (below, "Color"): DLSS on the lit scene before bloom and tone mapping, with everything after it at the final size. Until then Quality blinks far less than Balanced. Pictures: `local\captures\dlss-lights\`.
- **The modes (21/11, tunnel with combat, card time per frame):** Quality 7.93 ms, Balanced 7.22 ms, Performance 6.97 ms (normal, at 1080 lines: about 10.2 ms). With DLSS the card is already below the command reader (about 8.2 ms, a number inflated by the 100-frames-per-second cap): from here on what holds the frame back is the port, and the step "the game and the port at the same time" matters again.
- **History (21/11):** starts over when a frame goes without DLSS or when more than a quarter of a second goes by without it (menu, loading).
- **Cloud review (21/11, US$ 2.51), fixed:** DLAA turned off the game's jitter without running DLSS; without the DLSS files the scene became smaller; a barrier was missing for the case where the scene or the vectors were written by compute; DLSS could run twice in the same frame; the texture swap used a single view of the picture. Left standing, on purpose: the vectors pass tests depth (control `0x62`: test on, function "greater or equal") against the shifted depth, without being shifted. This may leave tiny gaps in the vectors on slanted surfaces, but kam0n4ik's port leaves this pass unshifted on purpose (the vectors come out right this way): it is the first suspect if there is a defect in motion. The bridge does not release the swapped resources yet (only at the end of the program).
- **Cutscenes (21/11):** in the ones drawn by the game (save 17) DLSS runs; in the pre-recorded video ones (save 04) there is no motion pass and it does not run, coming back by itself afterwards. With DLSS the motion pass runs every frame (`PatchMotionPass`, executable + `0x193d58`, `jne` becomes `jmp`: without T2x the game only ran it with motion blur). DLSS does not turn itself off for good on one failure (only after 30 in a row).
- **Videos (21/11, fixed the same day; before):** the game draws the pre-recorded video (1920x1080) into the scene's picture (15 draws, pixel program `0x10ecfc4700`, the same as the pass that draws over the scene after the anti-aliasing) and the last pass stretches it. With the scene smaller the video goes through 1280x720: softer than at the normal size.
- **Draws over the scene at full size (21/11):** with DLSS, what the game draws into the scene's picture after the anti-aliasing goes straight to DLSS's picture, at 1920x1080 (viewport and scissor enlarged, a depth of its own cleared every frame); DLSS runs before the first of these draws. In a frame with no 3D scene (no motion pass in it or in the previous one, and no depth written before: a movie, a menu), all the draws into the scene's picture go there, and the movie and the subtitles stay at 1920x1080 as in the normal game (checked on the 1:1 crop of the subtitle, save 04). The last pass reads this picture. If the motion pass shows up in the middle of a frame taken to have no scene (the first one after a movie), the decision is undone.
- **Missing:** DLAA; the final picture at the screen's size (the owner's two monitors are 1920x1080).

## Facts from kam0n4ik's port (cloud research of 21/11, US$ 2.36)

Full report in `C:\Claude folder\cloud-research\relatorios\2026-11-21_1209-dlss-kam0n4ik-second-son\relatorio.md` (the same game, the same update 1.07).

- **The game's jitter:** the `CameraJitter` function (executable + `0x472810`) chooses each frame between SMAA T2x (a byte at + `0xda07f9`), while the card stays below a frame of 30 per second, and FXAA; with T2x it shifts the camera's window by ±0.5/width and ∓0.5/height (`SetFrustumWindow`, + `0x581a50`). They call the original function and then zero the byte and set the window back to normal (`ResetFrustumWindow`, + `0x581a10`). Without the byte, the anti-aliasing pass runs FXAA (+ `0x1a71f0`) in place of the T2x resolve (+ `0x472010`). With T2x on together with their jitter, the effective jitter dropped to a quarter and the picture blurred.
- **Their jitter:** Halton(2,3) minus 0.5, `max(8, 8·(output/render)²)` positions (18 in Quality), advances at each screen flip; a shift of the viewport in render pixels; only on the draws with depth test into the scene's depth, before the copy of the vectors, and with more than 6 indices, or indirect, or with more than one instance; the vectors pass goes without. DLSS gets the same value with sign (+, +).
- **Texture bias:** log2(render/output), without the guide's −1, only on the draws with jitter.
- **History reset:** at the start, when the size or the mode changes, when more than 250 ms go by without DLSS (pause, loading, menu) and in a frame without the vectors pass.
- **Output:** a picture of its own (RGBA8, storage usage) that the game's last pass reads; the game's pass is not skipped.

## Facts from NVIDIA's guide (cloud research of 21/11, US$ 3.72)

Full report in `C:\Claude folder\cloud-research\relatorios\2026-11-21_1156-dlss-vulkan-fatos\relatorio.md` (guide `DLSS_Programming_Guide_Release.pdf` and headers of kit 310.9.16).

- **Creating:** the input size must be exactly what the query gave; the output, at least 64x32; changing the output size requires creating it again. Creation records into an open command batch (Streamline creates and uses it in the same frame, without waiting).
- **Models (presets):** K (transformer) is the default for DLAA, Quality and Balanced; M the one for Performance; L the one for Ultra performance. Each resource keeps its own model. The extra sharpening no longer exists.
- **Pictures:** the inputs with SAMPLED usage (Streamline leaves them in `SHADER_READ_ONLY_OPTIMAL`); the output with STORAGE usage, in `GENERAL`. Vectors RG16F or RG32F; depth in any one-channel format.
- **Jitter:** in pixels of the render size, between −0.5 and 0.5, Halton sequence; positions = 8·(output/render)²: Quality 18, Balanced 24, Performance 32, Ultra 72, DLAA 8 (the guide recommends at least 16). Added to the projection of all the draws that feed DLSS and passed to it every frame. The sign follows the vectors' sign (no explicit formula; the development DLL flips the sign with Ctrl+Alt+F9/F10, for testing).
- **Vectors:** in pixels of the render size, from the current frame to the previous one (a scale of one's own is allowed). Set `MVLowRes`; `MVJittered` only if they include the jitter.
- **Depth:** the hardware one; if inverted, set `DepthInverted` (the game's is inverted D32F, per the other Second Son port).
- **Color:** the guide prefers before tone mapping (HDR, with exposure); after tone mapping (RGBA8 between 0 and 1, as the game hands it to SMAA) also works, with `IsHDR` off.
- **Reset:** on the first frame after a camera cut.
- **Texture bias:** log2(render/output) − 1: Quality −1.58, Balanced −1.79, Performance −2, DLAA −1. Not on high-frequency textures (LED screens).
- **After the call:** the port must bind again the pipeline, descriptor sets, constants and dynamic state (the guide does not list what NGX changes).
- **Shutting down:** wait for the card, release the resource, the parameters, and `Shutdown1` before destroying the device. NGX cannot be called from two threads at the same time.
- **If the port is distributed:** NVIDIA's marks at the opening, in the "about" and in the credits; only for NVIDIA cards; show only the available modes, with DLAA as a separate option.

## The end of the frame, as seen in the port (21/11, tunnel with combat, `--render_scene_height=720`)

Trace of one frame (`--gpu_trace`, `--gpu_trace_pass`). Addresses and pass numbers vary from scene to scene; the roles do not.

| Pass | What it does | Reads | Writes |
|---|---|---|---|
| 8 | the materials (G-buffer) | | 5 color pictures + depth `106b200000` (1280x720) |
| 61 | the **motion vectors** | | `1101e90000`, RG16F, 1280x720 |
| 97 | the tone mapping | the lit scene (`10fa9b0000`, RGBA16F) and the glow (480x270) | `10f9330000`, RGBA8 |
| 99 | SMAA T2x preparation | the color, the vectors, `1102288000` | `10fb130000` (RGBA8) and `1103890000` (R16F) |
| 100 | the **SMAA T2x resolve** (temporal anti-aliasing) | the vectors, the color, the two pictures of the previous frame | `106b6c8000`, RGBA8, 1280x720 |
| 101, 102 | keeps the history for the next frame | | `1102648000`, `1102a08000` |
| 107 | 25 draws over the scene, at the render size | small textures | `106b6c8000` |
| 108 | the **last pass**: enlarges the scene to the final picture | `106b6c8000` | `106c280000`, 1920x1080 |

For DLSS: the color before the anti-aliasing (the output of the tone mapping, RGBA8, no exposure), the motion vectors of pass 61 and the G-buffer's depth. It takes the place of passes 100 and 108 (the resolve and the enlargement); the draws of pass 107 need to go to the final picture, at its size. It matches what the old build already knew (the T2x resolve reads exactly what DLSS asks for).

Since 21/11 the port recognizes the last pass by itself (one triangle into a 1920x1080 picture that reads a single smaller picture, of 16:9 proportion) and writes in the log once: "the game's last pass (pixel program ...) scales the scene at ... up to the picture at ...: where DLSS goes". Found the same in the city, on the rooftop, in the market and in the tunnel (program `0x10ecfcc000`). It is where DLSS will go in.

## Order of the steps

1. ~~**Read, without changing anything:**~~ done on 21/11: the eight size values, the two-size path and the end of the frame (table above). Still to check whether the depth is inverted.
2. **Smaller render size, without DLSS:** swap the values at load time (for example 1280x720) and let the game's final draw scale. Measure how much the card gains: it is the ceiling of what DLSS can give. Check pictures (interface, particles, rain, reflections).
   - **Measured on 21/11** with the test `--render_height=720` (the whole game at 1280x720, interface included, the old build's way; the eight values checked before the swap). Market, twice each: the card drops from 10.16 to 6.72 ms per frame (34% less); the game's work on the path, from 3.13 to 2.79 ms (it waits less for the compute work on the card); the frame, from 13.81 and 13.65 to 13.21 and 13.34 ms, because the reader (about 10.5 ms) still holds the frame back. The picture of the market comes out right, just smaller.
   - **In the tunnel with combat (21/11)** the math is different: at 720p the frame drops from 11.62 to 8.22 ms (from 86 to 122 frames per second); the card from 10.15 to 6.73 ms and the game's work from 4.74 to 2.51 ms (it was waiting for the card). In places lighter than the market, the card already holds the frame back: DLSS gives extra frames already now.
   - **Done on 21/11: only the scene smaller** (`--render_scene_height=N`, off by default). The final picture and the interface stay at 1920x1080 and the game's last pass enlarges the scene. In the regular PS4 mode, the mode-switch function copies the same 1920/1080 pair to both sizes with two `cmove` instructions; they become empty instructions, and the Pro mode's render size (3200x1800) becomes the scene's. Tunnel with combat at 720p: 8.23 ms (about 122 frames per second), with the interface sharp; market from 13.35 to 12.42 ms. Validation with no messages.
   - Other sizes (21/11, frames per second; tunnel with combat / market): 1080 (normal) 86 / 77; 960 lines 97 / 82; 864 lines 107 / 82; 720 lines 122 / 81. In the market, below 960 it gains nothing more (the reader holds the frame back there).
   - This was the open item: the smaller render size only for the scene, with the interface and the final picture at 1080p (the other Second Son port's path). In the regular PS4 mode the same pair of values serves both sizes in the mode-switch function, so there two instructions must be swapped, not just values.
3. **DLSS** in the draw that scales the scene (or in the T2x resolve), with the depth and the vectors copied before the interface; the interface at 1080p on top.
   - Done on 21/11: the bridge, the memory test and the sizes (section "The bridge").
   - Done on 21/11: DLSS in place of the last pass's enlargement (section "DLSS in the game").
4. **The port's own jitter** only on the scene's draws, the T2x jitter off, the textures' level-of-detail bias; history reset in menus, loading and camera cuts; the engine's cutscenes.
5. Measure the cost of DLSS on the RTX 4060 and the whole frame; pictures side by side with the old build and with the owner's PS5 photo.
