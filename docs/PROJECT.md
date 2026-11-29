# Technical design — Second Son Native

Version of 14/11/2026. This document says what the port is, how the parts fit together, why each decision was made and in what order the work happens.

## 1. What it is

A port of **inFAMOUS Second Son** (PS4, update 1.07) to Windows, **written from scratch**.

The game's original code runs directly on the PC's processor, with no translation: the PS4 uses the same processor family. This project provides everything the console provided around it:

1. **Loader:** opens the game's executable, puts it in memory and links each call of the game to the right function.
2. **System:** memory, files, parallel tasks, clock and the PS4's other services, written for Windows.
3. **Graphics card:** the PS4's commands and shaders become Vulkan.
4. **Sound, controller, saves and videos.**

Project rules:

1. All the code in this repository is written here. Other projects serve to understand facts (formats, the meaning of functions, addresses), never as a source of code.
2. The game is not included. Whoever uses it brings their own copy.
3. Understand before measuring. Measuring only confirms a specific change.
4. Each milestone ends with a result that can be checked.

## 2. How the parts fit together

```
game files (untouched)                  this project
┌──────────────────────────┐   ┌─────────────────────────────────────────────┐
│ eboot.bin   (the game)   │──▶│ loader:     maps, links the calls           │
│ libc.prx    (library)    │   │ system:     memory, files, tasks...         │
│ libSceFios2 (files)      │   │ card:       commands and shaders → Vulkan   │
│ art\, movies\ (data)     │──▶│ sound, controller, saves, videos            │
└──────────────────────────┘   └─────────────────────────────────────────────┘
```

The game calls about 460 PS4 functions, plus the ones its two libraries call. The project implements **only those**, not the whole PS4. It is the same principle as the Bloodborne and God of War 3 ports, which started from a loader of ~5 thousand lines.

## 3. Decisions and where they came from

| Decision | Reason | Where it came from |
|---|---|---|
| The game is mapped at the same base address the other projects use (`0x800000000`) | Every address already found in the executable holds here with no arithmetic | Frame map (41 passes), documents from iss_pc and Castlesea; the European 1.07 executable is identical to the American one |
| Only the functions the game uses | Less code, fewer mistakes, faster to write | Census of the game's files; the Bloodborne loader |
| Memory handed over little by little | The old build reserves 8.25 GB at once and fails when Windows is short of memory | Failure measured on 14/11 |
| Thread pointer read through a Windows path (one byte swapped per instruction) | Windows does not allow using the register the PS4 uses | How every PS4 port to Windows solves it |
| Nothing depends on a "resuming exception" | The PS4 code uses an area of the stack that Windows ruins in that case | shadPS4 needed special protection for this game |
| Game memory copied to the graphics card | Reading over the link between processor and card kills performance on NVIDIA | Castlesea: 22 → 117 FPS on an RTX 5070 Ti |
| All shaders translated before playing | No stutter when an effect appears for the first time | Castlesea, axylpup |
| One wait per drawing pass, never in the middle of it | The old build stops the card ~1000 times per frame | Measurement of 14/11; shadPS4 #5047 |
| A stopwatch per pass from the first frame | Knowing the cost of each pass without guessing | Method mistake of 14/11 |
| Heavy passes drawn directly in Vulkan, hooking into the game's engine | It is what separates a port from an emulator; nobody has done it yet | Pass table in the executable; kam0n4ik (18 engine functions redone) |
| DLSS in place of the game's anti-aliasing, HUD at 1080p, cutscenes with DLSS | Already proven in the old build | Earlier work of this project, rewritten |
| Graphics options as in a PC game | The game has the controls ready inside | 13 patches from shadPS4's official archive, frame map, iss_pc |

Gains others measured, which go in once the video part exists:

- particle sorting rewritten: from 8.5 ms to 1.5 ms (kam0n4ik);
- an early exit in a lighting calculation, with a large gain only on NVIDIA (Dee0n);
- the game's own quality ladder with a time-per-frame target: +57% on an RTX 2060 (iss_pc);
- depth test before the shader, which the game asks for and shadPS4 ignores.

## 4. Milestones

1. **Start-up.** Load the executable and the two libraries, link the calls, run the game's initialization until it sends the first command to the graphics card. Result: a log. No picture.
2. **Main loop.** Memory, files, parallel tasks and clock complete enough for the game to run frame after frame with a "fake" card. Result: the game loads its data and keeps running without freezing.
3. **First picture.** Our own command reader and shader translator, with Vulkan. Result: the title screen.
4. **Game on screen.** Textures, shadows, particles and water, each pass checked against the old build.
5. **Playable.** Sound, controller, saves and cutscene videos.
6. **Port.** Heavy passes directly in Vulkan, DLSS, HUD at 1080p, graphics options and launcher.

The old build remains the version to play until milestone 5.

## 5. Milestone 1 in detail

Pieces (folder `src\`):

| Piece | Folder | What it does |
|---|---|---|
| File reader | `loader\` | Reads the PS4's format (SELF container, ELF, Sony's tables) |
| Linker | `core\` | Maps into memory, links each call, adjusts the addresses |
| Thread pointer | `core\` | Rewrites the reads of the pointer and builds each thread's block |
| Function registry | `hle\` | List of the PS4 functions the project implements |
| Stand-ins | `core\` | A function nobody implemented becomes a warning in the log and returns zero |
| System | `kernel\` | Memory, tasks, locks, files, clock, modules |
| Other libraries | `libs\` | User, controller, sound, video, trophies etc., at least for the start-up |
| Diagnostics | `core\` | Error report with the address relative to the game; time watchdog |

Done when: `ssn.exe` runs the game's initialization and records in the log the first call that sends commands to the card.

How it is tested: `ssn.exe --timeout_seconds=60 --stop_at_first_gpu_submit=1`. It is a console program, with no window. It only writes to `local\`.

## 6. Risks

1. **Size.** The video part from scratch is the bulk of the work (milestones 3 and 4).
2. **Functions with subtle behaviour.** An almost-right system function can freeze the game much later. That is why each one is born with logging, and the real game is the test.
3. **Regions of the game with no owner yet.** Some passes of the frame have not been identified; they will be once the picture exists.
4. **Time.** It is months. Each milestone is delivered separately so that progress is visible.

## 7. Projects studied

None of their code is here. What each one taught:

- **shadPS4** and **axylpup**'s build: how the PS4 works inside; this game's behaviour; DLSS in place of the anti-aliasing.
- **bloodborne_pc** (deadinside28) and descendants: a lean, specific loader is enough.
- **Castlesea/infamous-second-son-pc-port**: hooks in the game's engine, shaders translated ahead of time, memory policy on NVIDIA.
- **HayatoG/iss_pc**: the game's quality ladder, shader fixes, address documents.
- **kam0n4ik (PC Edition)**: our own command reader and translator are feasible; particles.
- **Dee0n (Conduit)**: a lighting fix for NVIDIA; HUD at the screen's size.
- **shadps4-emu/ps4_cheats**, **illusion0001**, **GoldHEN**: known patches for version 1.07.

## 8. X-ray of a frame (14/11/2026)

*(Note of 29/11: sections 8 to 14 are a snapshot of 14/11 taken in the opening scene, for example "Pixel shaders translated 124, none refused" and "241 draws per frame at 59.9 fps". The game has since run to the night market; read these numbers as history.)*

Taken with `ssn.exe --frame_census=1200` (frame 1,200, about 20 s after start, a new game without touching the controller). The full report is in `local\captures\`; here are only the numbers that guide milestone 3.

| What | How much |
|---|---|
| Command words in the frame | 208,308 |
| Draws | 1,996, in 125 passes |
| Compute jobs | 38 |
| Packet types used | 19 |
| Different shader programs seen up to then | 314 (100 vertex, 190 pixel, 24 compute) |
| Shader size | from 24 bytes to 10.5 KB; half are up to 152 bytes |
| Different registers written | 184 context, 73 shader, 2 user |

**Where the draws go**

| Target size | Passes | Draws | Reading |
|---|---|---|---|
| 2048x2048 | 16 | 1,508 | shadow maps (three quarters of the frame's draws) |
| 1920x1080 | 48 | 356 | scene: G-buffer with 5 to 6 targets, light, composition |
| 1024x1024 | 2 | 16 | local shadow |
| 960x540 down to 30x16 | 59 | 116 | effects at reduced resolution (reduction chains) |

**Picture formats:** 16-bit floating-point RGBA (the most used), 8-bit RGBA, 16-bit integer RGBA, one 8-bit channel, one 16-bit and one 32-bit floating-point channel, two 16-bit floating-point channels; 32-bit floating-point depth.

**What this changes in the plan**

1. The game only uses vertex, pixel and compute shaders in this frame: no geometry or tessellation. The shader translator starts with these three.
2. There are 19 packet types and about 260 registers: the command reader has a closed, small target.
3. The scene already runs at 1920x1080 inside; the 2048x2048 shadow targets match what the analysis of the executable had found.
4. Three quarters of the draws are shadows: it is the first pass to handle with care when the time for performance comes.

Limit of this measurement: it is a single frame, of a single scene. Other scenes may use shaders and packets this frame does not use.

## 9. X-ray of the shaders (14/11/2026)

Taken with `python tools\gcndis.py --census local\captures\shaders` over the 314 programs captured up to frame 1,200.

| What | How much |
|---|---|
| Programs | 100 vertex, 190 pixel, 24 compute |
| Instructions in total | 84,098 |
| Instruction types | about 170 (248 counting the two ways of encoding the same operation) |
| The ten most used | multiply-add, multiply, interpolate, add, subtract, move: simple floating-point operations |
| Branches and loops | 772 conditional branches on a mask, 80 jumps |
| Texture reads | 1,119 plain samplings and about 300 of other kinds |

The vertex shaders use about 90 instruction types. 79 of the 100 call a vertex-fetch subroutine generated by the game; the other 21 build full-screen triangles from the vertex number.

**Decision that comes out of this:** before the translator to Vulkan, an interpreter that runs these shaders on the processor. It is much simpler than the translator, reads the game's memory directly, gives the first picture of the real geometry and later serves as the answer key: the translator's result is compared with its own, instruction by instruction.

## 10. How the graphics card runs the game's shaders (14/11/2026)

**The memory.** On the PS4 the processor and the GPU share the same memory: a shader reads vertices and constants through addresses it computes itself, from pointers the game leaves in the registers. The port keeps that. The part of memory the game marks as visible to the GPU (two mappings side by side, 3,647 MiB) is handed to the graphics card as a single buffer, with no copy (`VK_EXT_external_memory_host`): the card reads the same pages the game writes to. An address becomes a position in the buffer by a subtraction. An address still becomes a position in the buffer by a subtraction.

**Update of 15/11/2026.** Reading the PC's pages over the bus cost too much: the passes that only draw geometry became 5 to 12 times slower. The shaders now read a copy of this memory kept inside the card, of the same size and with the same addresses. Windows notes the pages the game writes ("write watch", with no exception on the game's threads) and the port copies only those pages before each batch; the whole memory is checked once per frame, and in between only the hot regions and the ones pointed to by the batch's draws. What a compute shader writes goes to the copy and to the game's pages.

**The translator** (`src\gpu\gcn_spirv.cpp`) translates instruction by instruction, with the same meaning as the interpreter (`src\gpu\gcn_interp.cpp`):

1. Finds the code from the entry point, following both sides of each branch. The call to the vertex-fetch subroutine is followed as a jump, and the subroutine goes into the translation.
2. Cuts into blocks at the branch targets and joins the blocks that have only one way in.
3. Generates a function in which each register is a local variable; inside a block the current value is remembered, so it is loaded and stored only once. A single block becomes straight code. When the branches only go forward, the blocks come out in sequence, each inside an `if`. Only a program with a loop uses the general form: the blocks in a `switch` inside a loop, with a variable saying which one runs next.
4. Reading a formatted buffer element (the vertex attributes) is a helper function that decides the format at run time, reading the buffer's descriptor as the original program does.

**The check.** With `translator_check=1`, the first vertices of each program go through the card (vertex capture) and through the interpreter, and the positions are compared. The generated modules pass `spirv-val` and the run goes with the Vulkan validation layer.

| Measurement (opening scene) | Value |
|---|---|
| Vertex programs translated | 120 (34 with one block, 74 with forward-only branches, 12 with a loop) |
| Check against the interpreter | 120 match, over 25,740 vertices; largest difference 0.0002% |
| Translation | 0.1 s in total |
| Driver time, first run | 39 s of processor, spread over 8 helper threads: 5.2 s of clock time, with the game running at 59.8 frames per second |
| Driver time, following runs | 0.06 s in total (driver cache) |
| Draws per frame on the card | 241, at 59.9 frames per second |

**What the measurement taught.** The driver takes about 0.45 ms per instruction of the original program, and twice that in the "loop + `switch`" form. Shrinking the generated code by 37% did not change this time. So the solution was twofold: a simpler form for the branches and preparation in the background, with the draws coming in as the pipelines become ready.

## 11. Pixel shaders and textures (14/11/2026)

**What changes from a vertex shader to a pixel one.**

- *Inputs.* The pixel shader interpolates the parameters the vertex one wrote. On the GPU that is two instructions per component (one per weight); the translation hands over the ready value at the second one, reading an input interpolated by the card. Which parameter feeds which attribute comes from GPU registers, which go into the translation's key.
- *Outputs.* One color per render target. When the shader sends the color packed in 16 bits, the packing format also comes from a register.
- *Discard.* A discarded pixel does not stop: it keeps computing, because its neighbours need its values to choose the texture's level of detail, and it just does not write at the end.
- *Branches.* On the GPU a branch applies to the whole wave. For a pixel, the "wave" that matters is the little 2x2 square it belongs to. The translator answers "does any of the four have this bit?" with the screen derivatives. So the four follow the same path.

**Textures.** A shader names a texture by an eight-word descriptor it loads into registers. The translator finds where each descriptor comes from; the drawer reads the descriptors before the draw; the texture module reads the pixels from the game's memory, undoes the PS4's arrangement and sends them to the card the first time it sees each descriptor. The textures are in a list all the shaders can see, and each draw gives the positions.

| Measurement (opening scene) | Value |
|---|---|
| Pixel shaders translated | 124, none refused |
| Textures seen | 481; 471 on the card (131 MiB) |
| Formats | BC4 (one component) 223, BC5 (two) 108, BC1 107, BC3 27, others 16 |
| Arrangement in memory | 8x8 blocks in 467; plain rows in 2; large blocks in 4; the rest are cubes and layers |
| Time to read and send the textures | 0.4 s in total |
| Render targets of the main pass | five: three with 8 bits per component, one with 16 bits, one with 10+11+11 floating-point bits |

## 12. Frame map (14/11/2026)

What the game tells the GPU to do in a frame of the opening scene (frame 1200: 125 passes, 1,996 draws, 38 compute dispatches), in order. A "pass" is a sequence of draws into the same targets. Taken from the census (`--frame_census=N`), which now follows each texture read back to the pass that drew it.

| Passes | What it is | Reads from earlier passes |
|---|---|---|
| (before 1) | 26 compute dispatches that write to memory (data the draws read later) | nothing |
| 1 to 5 | clearing, depth pre-pass (1920x1080) and a 1024x1024 shadow map | nothing |
| 6 and 7 | material colors: 236 draws into 5 targets (the 6th, in pass 7, is the self-lighting) | nothing |
| 8 to 15 | decals: draw into the material targets while reading the same targets | material colors |
| (before 16) | 10 compute dispatches: a 512x512 picture and its smaller levels | the picture itself |
| 16 | full screen into the material targets | depth, stencil, material, 1024 shadow, the 512 picture |
| 17 to 21 | ambient occlusion at half resolution, applied to target 2 | depth, normals |
| 23 to 30 | sun shadow: 3 slices of 2048x2048 in a layered texture, and the shadow mask on screen | depth, normals |
| 31 to 46 | 3 lights with shadow: a 2048x2048 map for each one and the sum in the lights' mask | depth, normals |
| (before 47) | 1 compute dispatch of 120x68 groups (one per 16x16-pixel block of the screen): the light lists | not followed yet |
| 47 to 53 | reduced pictures of the previous frame | previous frame, depth |
| 54 | the light: 41 draws into the floating-point color target | material, depth, stencil, shadow masks, previous frame |
| 55 to 67 | a small scene (480x270) with its own depth and blurs | depth |
| 68 and 69 | the water (same mesh as the pre-pass) | lit color, depth, 512 picture, small scene |
| 70 to 95 | fog, depth of field and motion, at full and reduced resolution | lit color, depth |
| 96 to 115 | glow: successive reductions from 480x270 down to 30x16 and the sum back up | lit color |
| 116 and dispatch | exposure measurement (compute) | lit color |
| 117 | final color in 8 bits | (shader not followed yet) |
| 118 to 122 | anti-aliasing with the previous frame's picture | final color, velocities |
| 123 and 124 | interface | nothing |
| 125 | copy to the screen | (shader not followed yet) |

What this asks of the drawer, beyond what already exists:

- targets of any size, depth and layered ones included, recognized by address and size (the game reuses the same address for targets of different sizes);
- a target used as a texture in the next pass, depth and stencil included, and the case of reading the target being drawn into (decals);
- each draw's state: depth test and write, stencil, color blending, culled faces, depth offset (shadows), depth clear requested by register;
- texture reads missing in the translator: comparison (shadows), four neighbours, layered textures, integer textures (stencil), writing to a texture;
- compute shaders, which write to textures and to the game's memory.

## 13. The whole frame on the card (14/11/2026)

How the drawer handles what the frame map (section 12) asks for.

- **A target is an address, a size and a format.** The game draws into memory it reserved itself and reuses the same address for different pictures during the frame (for example, 1920x1080 in 16 bits and later 960x540). Each combination becomes a picture of ours on the card. The size comes from the screen scissor the game sets for each pass.
- **A texture that points to a target is the target.** Before looking for the pixels in the game's memory, the drawer asks whether there is a target at that address with that size; if there is, the shader reads the target's picture (the most recent one). Depth and stencil are two "views" of the same picture.
- **Component order.** The game keeps four-component colors in an order different from the one the shader writes; the texture descriptor undoes this when reading. Our pictures are in the shader's order, and the reading view combines the two swaps.
- **Reading what is being drawn.** On the PS4's GPU a decal reads the target it draws into. In Vulkan that is not allowed; the drawer takes a copy of the target when the pass starts using it this way, and the shader reads the copy. Decals that overlap in the same pass see the copy, not each other.
- **Clears.** The game clears the depth with a draw marked in a register; that becomes a direct clear. The full-screen draws that only "decompress" the depth for reading do nothing here.
- **Dynamic state.** Almost all of a draw's state is set on the fly, with no need for another pipeline; only the color blending, the targets' formats and the primitive type go into the pipeline's key. There are about 500 pipelines in the opening scene.

| Measurement (opening scene) | Value |
|---|---|
| Draws per frame | 1,963, plus 10 clears; 14 draws with no effect skipped; 2 left out (primitive not covered) |
| Shaders translated | 394 vertex, 413 pixel, none refused |
| Pipelines | about 500 |
| Target pictures | 1,191 (1,140 are small texture levels the game draws once, at loading) |
| Textures on the card | 589 of 599 (177 MiB) |
| Speed | about 20 frames per second (no optimization) |

## 14. Compute shaders (14/11/2026)

A compute shader does not draw: it runs a number of times given by the dispatch (groups) times the size of the group (threads), and what it produces stays in memory or in textures.

- **One per thread.** As in the other stages, the translation models one GPU lane. Here a lane is one thread of a group. The GPU gives the thread its place in the group and, if the shader asked for it, the group's number; the translation reads the same values from Vulkan.
- **Memory.** The writes go to the game's memory through the same array of words the shaders already read. The game sees the result when the card finishes, and so do the following draws (lists, constants, vertices).
- **Written textures.** The texture a shader writes becomes a picture of ours with all its levels of detail; each dispatch gets the view of the level it will write. This is how the game builds, every frame, a 512x512 picture with ten levels (one dispatch per level).
- **Group memory and barrier.** The threads of a group share a block of memory and wait for each other at a barrier. Vulkan has both things with the same meaning.
- **Conditional effects.** On the GPU, an instruction only applies to the lanes that are on. For registers that is a choice between the new value and the old one; for writes it is a real branch around the write.

| Shader (address in the opening scene) | Instructions | Per frame | What it does, by what it reads and writes |
|---|---|---|---|
| 0x10edad6300, 0x10edadee00, 0x10edaa5000, 0x10edaaa000, 0x10edad4e00 | 55 to 223 | 26 dispatches, before the first draw | memory only: they prepare data the draws read |
| 0x10edacfd00 and 0x10edaa2f00 | 328 and 135 | 1 + 9 | the 512x512 picture and its smaller levels |
| 0x10edafa400 | 1,423 | 1 (120x68 groups of 16x16) | reads 19 textures (material, depth, shadows) and writes 2: the lighting |
| 0x10edad7200 | 209 | 1 | reads the lit color and writes to memory: the exposure (uses double precision) |

There is no numeric check for them: the interpreter runs one lane alone, and these shaders depend on the group (shared memory, barrier). They are checked by `spirv-val`, by the validation layer and by the result in the picture.

