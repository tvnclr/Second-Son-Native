# FSR in the port

`ssn_fsr.dll` is an optional MIT bridge for the signed Vulkan runtime of AMD's FSR SDK 2.4.0 (since 05/12/2026; v1.1.4 before). Only the bridge includes AMD's headers. Run `tools\fetch-deps.ps1 -Fsr` and then build the port. The build copies AMD's three DLLs beside the bridge: `amd_fidelityfx_loader_vk.dll` (a small loader), `amd_fidelityfx_upscaler_vk.dll` (FSR Upscaling 4.1.2, 3.1.6 and 2.3.4) and `amd_fidelityfx_framegeneration_vk.dll` (frame generation 4.0.2 and 3.1.6, the swapchain 3.1.7). `launcher\publish.ps1` and `tools\package.ps1` copy them with AMD's notice. The Vulkan device needs `separateDepthStencilLayouts` because the kit transitions the depth aspect of the game's combined depth/stencil image, and the port turns on `VK_KHR_compute_shader_derivatives` when the card offers it (some of the kit's compute programs declare it).

## The kit of 05/12/2026 and the choice of version

The owner, on the README saying "FSR 3.1": "o 3.1 ja ta antigo pra pessoas que tem placa da amd"; then "Deixa ambas as versões, 3 e 4, pra quem quiser usar o 3.1 que é compativel com tudo".

- **`fsr_version`** (the launcher's "FSR version" row): `auto` (default) names no version, so AMD's kit takes the newest it offers for the card, a newer one from AMD's driver included: FSR 4 on the AMD cards that run it (AMD's notes for 2.4.0: Radeon RX 6000 and newer, and some Ryzen AI processors), FSR 3.1.6 on every other card. `3` names FSR 3.1 (runs on every card). `4` names FSR 4; when the kit does not offer it for the card, the log says so and the kit chooses. The same rule holds for FSR frame generation. If the kit's own choice fails to start, the bridge tries FSR 3.1 once.
- The bridge never hard-codes a version id: it asks the kit for its list (`ffxQueryDescGetVersions`, with the device) and takes the first entry of the wanted generation. The log shows the list ("AMD's kit offers upscaler version ...") and what the context turned out to be ("FSR upscaler in use: FSR 3.1.6").
- **`fsr_non_linear`** (default on): the kit is told that the scene's colours are display (sRGB) values, which they are after the game's tone mapping; AMD asks for this with FSR 3.1 and FSR 4 alike. With FSR 3.1.6 the city's picture measured the same with and without it.
- **Licence.** SDK 2.x is under AMD's own licence (`Kits\FidelityFX\docs\license.md`), not MIT: the DLLs may be redistributed in binary form only, with the notice, and may not be reverse engineered. The bridge of the 1.1.4 kit pointed the DLL's Vulkan imports at logging stand-ins; that code is gone.
- `ffx_api_loader.h` of SDK 2.x looks the functions up only when `_WINDOWS` is defined (CMake defines it for the bridge): without it the bridge loaded and did nothing, with no message. The bridge now says when it cannot find the functions.
- A log line every ten seconds while frame generation is on: `frame.gen  120 pictures shown a second, 90 of them the game's own`.

**Checked on the RTX 4060 (05/12/2026):** the kit offers 3.1.6 and 2.3.4 for this card (no FSR 4, as AMD says); the city at FSR Balanced with `auto`, `3` and `4` (the last one logs that FSR 4 is not offered and runs 3.1.6); frame generation with FSR and with DLSS as the upscaler (120 shown, 90 the game's); `replay.ps1 -Name all -Check` all the same. **Not checked: FSR 4 itself**, the upscaler or its frame generation, on any card: there is no AMD card here. The first player with a Radeon RX 6000 or newer is that test; `fsr_version=3` is the way back if it misbehaves.

## Modes

| Setting | Scale per dimension | Default scene for 1920×1080 output |
| --- | ---: | ---: |
| `off` / `0` | | Game's own choice |
| `native` / `dlaa` / `1` | 1.0× | 1920×1080 |
| `quality` / `2` | 1.5× | 1280×720 |
| `balanced` / `3` | 1.7× | 1128×632 |
| `performance` / `4` | 2.0× | 952×536 |
| `ultra_performance` / `5` | 3.0× | 640×360 |

Ratios come from the FSR 3.1 quality modes. The port rounds the height down to a multiple of eight, then aligns the 16:9 width up as in the game's other scene-size options. A compatible explicit `render_scene_height` takes precedence.

## Scene, camera and time

- Lower-resolution modes use the same scene/overlay split as DLSS. FSR receives the tone-mapped scene, the motion picture and the depth kept at the motion pass. Its output replaces the scene input to the game's last draw. Native AA draws the scene at 1080p and copies the reconstructed colour back at the first consumer of the tone-mapped scene so the game can keep drawing the interface at that size.
- The motion pass stores current minus previous position as a fraction of the render dimensions, with Y pointing down. FSR takes current-to-previous motion in render pixels, so `motionVectorScale` is `(-render_width, -render_height)`. The viewport shift is already in render pixels with X right and Y down. The bridge sends the applied values as `jitterOffset` with their original signs. Motion draws run without the viewport shift, so jitter cancellation is disabled in the FSR context.
- The motion-pass call at executable offset `0x193d98` reads the active render camera from `0x807f2d2b8`. The projection builder at `0x581c90` reads the physical near and far distances from camera offsets `+0x584` and `+0x588`. The crop-aware vertical angle in radians is at `+0x598`, written by the field-of-view and crop setters at `0x5810c0` and `0x581c00`. The depth is reversed with a finite far plane. If the camera cannot be read, the bridge uses the game's constructor defaults of 10, 10,000,000 and 1 radian. The view-space conversion is 0.01 m per game unit, the same factor the game's world-to-Havok conversion uses.
- FSR receives elapsed time in milliseconds. The first dispatch after a history reset uses 16.67 ms. History resets on a new context, a frame without upscaling or a gap over 250 ms outside replay. The bridge enables auto-exposure for tone-mapped colour and uses pre-exposure 1.0.
- The viewport shift, FXAA patch and recovery, steady bloom and focus, and depth-of-field filter step are shared. The existing `dlss_skip_fxaa`, `dlss_steady_bloom`, `dlss_steady_focus` and `dof_ps4_step` options also apply to FSR.

## Selection and recovery

Set `--fsr=<mode>` directly or choose FSR in the launcher. When both are set, a successful DLSS start takes priority. If DLSS cannot start, the port can start FSR in the requested FSR mode or, with only DLSS selected, the equivalent FSR mode. The log and the screen announce the switch once. If DLSS stops during play, it can hand off to FSR with the render size the game already allocated. After a handoff, FSR stays selected for that run. FSR failures restore the game's FXAA and can retry after a delay. Context replacement waits for the port's pending GPU work before destruction. The process owns the final context until exit, as the watchdog can terminate while game threads are still rendering.

## Validation status

FSR Balanced ran on the RTX 4060 in the infirmary and at the pier. It reconstructed a 1128×632 scene to 1920×1080. Native AA ran at 1920×1080 at the pier. A forced DLSS startup failure selected Balanced FSR and displayed the fallback notice. With SDK 2.4.0 (05/12/2026) the validation layer reports 10 warnings (the layer's limit for one kind of message), all about the signed runtime's own pictures: its programs declare a storage picture as `Rg32f` or `R32f` (`rw_dilated_motion_vectors`, `rw_farthest_depth`, `rw_current_luma`, `rw_spd_mip*`) and the runtime binds views of `R16G16_SFLOAT` and the like. Only AMD can change that. The two errors at start (compute derivatives declared without the extension) are gone since the port asks for `VK_KHR_compute_shader_derivatives`. With SDK 1.1.4 the same kind of message named `rw_luma_history` (`Rgba8` against an RGBA16F view). Both Float16 and full-precision declarations in the supplied binary use `Rgba8`. A validation-clean runtime is still needed.

## Checks still needed

Check longer camera moves and scenes with particles and translucent surfaces for shimmer and trails. Reactive and transparency/composition masks are future inputs for those scenes. Check an AMD or Intel Vulkan device and the remaining render scales.
