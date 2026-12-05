# FSR in the port

`ssn_fsr.dll` is an optional MIT bridge for the signed Vulkan runtime from AMD FidelityFX SDK v1.1.4. Only the bridge includes AMD's ffx-api headers. Run `tools\fetch-deps.ps1 -Fsr` and then build the port. The build copies `amd_fidelityfx_vk.dll` beside the bridge. The launcher publish script installs the bridge in the play folder. Copy `amd_fidelityfx_vk.dll` beside the play folder's `ssn.exe` to enable FSR there. Include AMD's MIT license notice if distributing its runtime. The Vulkan device needs `separateDepthStencilLayouts` because FidelityFX transitions the depth aspect of the game's combined depth/stencil image.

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

FSR Balanced ran on the RTX 4060 in the infirmary and at the pier. It reconstructed a 1128×632 scene to 1920×1080. Native AA ran at 1920×1080 at the pier. A forced DLSS startup failure selected Balanced FSR and displayed the fallback notice. The Vulkan validation layer reports an internal format mismatch in the signed SDK. Its `rw_luma_history` shader declares `Rgba8` and the runtime binds a `VK_FORMAT_R16G16B16A16_SFLOAT` view. Vulkan leaves the contents of the image undefined in this case. Both Float16 and full-precision declarations in the supplied binary use `Rgba8`. A validation-clean runtime is still needed.

## Checks still needed

Check longer camera moves and scenes with particles and translucent surfaces for shimmer and trails. Reactive and transparency/composition masks are future inputs for those scenes. Check an AMD or Intel Vulkan device and the remaining render scales.
