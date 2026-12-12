// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <string_view>

#include "base/types.h"
#include "core/modules.h"

// Start-up, shutdown and the pieces that glue the game's code to ours.

namespace Config {

struct Settings {
    std::wstring root_dir;       // project folder (holds local\); found from the executable's place
    bool packaged = false;       // not a setting: the root is the program's own folder because no project
                                 // folder (AGENTS.md and src\) is above it, i.e. a player's copy
                                 // (docs\release.md "It runs from any folder"); false with --root_dir
    std::wstring game_base_dir;  // dump of the base game: the folder holding eboot.bin, art and sce_module
    std::wstring game_patch_dir; // dump of the update, laid over the base game; may be empty
    std::wstring user_dir;       // the only folder the game may write to (saves, settings)
    std::wstring log_file;
    std::wstring names_file;     // optional "NID<TAB>name" dictionary for logs
    std::string log_level = "info";
    bool fs_timeline = false;    // log opens and read totals for /app0 files
    bool stream_log = false;     // trace changes to the 1.07 tile slots
    bool texture_timeline = false; // trace texture conversion, submission and draws
    std::wstring hero_put;       // test runs: world "x,y,z" from a mark's hero_position
    std::wstring hero_put_more;  // more placements after the first: "second:x,y,z[:yaw]" separated by ';'
    std::wstring hero_face;      // with hero_put: yaw in degrees around world +Z
    u32 hero_put_at = 30;        // with hero_put: start trying at this second of the run
    bool moment_replay = true;   // with moment_report: F8 also records the next 8 frames whole (about 2 GB, a
                                 // pause of a second or two), playable without the game (tools\replay.ps1)
                                 // in local\captures\replay-moments; never deleted while this run lasts or for 3 days
                                 // unless copied to replay-kept, else the 8 newest stay; not made with under 12 GB free
    u32 moment_replay_test_free_gb = 0; // test: moment_replay acts as if the disk had this many GB free (0: real)
    bool moment_texture_slots = false; // sampled descriptor bindings in a mark, malformed descriptors in the log
    bool moment_report = false;  // F8 saves the current guest state, what the frame drew and its pictures
    u32 sharpness = 0;           // percent: the final picture's pixels are pushed away from the mean of their
                                 // neighbours by this much, kept within the neighbours' range (0: off)
    bool moment_ring = true;     // with moment_report: the last frames are kept at a small size all the time, so
                                 // that F8 also has the two seconds before it (0: only what comes after)
    bool moment_keys = false;    // with moment_report: the draw list of the reported frame also has each texture's
                                 // content key (k0: not asked for, or not readable); it costs about a second
    std::wstring input_record;   // what the game is handed (controller and mouse turns) is kept in this file
    std::wstring input_replay;   // a run is handed that file again instead of the hands (host/input_tape.h)
    bool input_replay_then_live = false; // tests: once the replay reaches its end, the hands (and the test
                                         // inputs pad_*) are handed to the game again instead of a resting controller
    u32 pad_spray_aim = 0;       // tests: from this second, while the spray can's painting is on the screen,
                                 // the mouse is moved in a slow circle (as counts the real mouse would give)
    u32 notice_at = 0;           // test runs: the port's notice is shown at this second (to see where it sits)
    u32 moment_again = 0;        // test runs, with moment_at: a second mark that many seconds after the first
    u32 moment_at = 0;           // test runs, with moment_report: as if F8 were pressed at this second
    u32 proof_at = 0;            // test runs (picture proofs, the owner's rule of 11/12/2026): from the first frame
    u32 proof_frames = 0;        // shown after second proof_at, the next proof_frames frames' final pictures
    bool proof_after_tape = false; // proof_at counts from the moment the input tape's times count from (the
                                 // game's camera first running), so two runs of one tape take the same moment
                                 // (as the window gets them: gamma and sharpness in, the FPS counter out),
                                 // 1920x1080, are saved as local\captures\proof-<first>-<n>.png, read back
                                 // in the normal frame-ahead path, so the run keeps its pace (gpu_save does not)
    u32 cloth_step_log_at = 0;   // tests: start five seconds of cloth step logging at this second
    u32 cloth_step_probe_dt_us = 0; // tests, with cloth_step_log_at: use a steady delta for the comparison
    u32 timeout_seconds = 0;     // watchdog: 0 = none
    bool load_only = false;      // stop after LoadGame and print what was mapped and bound
    bool stop_at_first_gpu_submit = false;
    bool trace_imports = false;  // log every call to a missing import, not only the first of each
    u32 frame_census = 0;        // write a census of what this frame sends to the GPU (0 = off)
    bool window = false;         // open the window and present with Vulkan
    bool fullscreen = false;     // the window without a border, covering its whole screen
    std::wstring window_theme = L"system"; // the window's title bar: "system" follows Windows' app theme,
                                           // "dark" or "light" (owner, 28/11/2026)
    std::wstring gpu_name;       // the graphics card to use: the first one whose name holds this text, upper or
                                 // lower case alike ("4060" picks "NVIDIA GeForce RTX 4060"); empty, or no card
                                 // with that name: a separate card before one built into the processor
    bool upscaler_status_notice = true; // a small notice at the top right each time DLSS (or FSR) starts or stops
                                        // completing the frames ("DLSS on", "DLSS off")
    bool frame_generation_notice = true; // with frame_generation: the same small notice, "DLSS Frame Gen on" or "off"
                                         // (FSR too) as the kit starts or stops adding pictures (owner, 08/12/2026)
    bool show_fps = false;       // the game's frames a second, drawn in the top right corner of the window's
                                 // picture (the same number as in the window's title)
    u32 display = 0;             // which screen the window opens on: 0 = primary, n = n-th from the left
    u32 geometry_view = 0;       // draw the scene's geometry on the CPU every N-th frame (0 = off)
    u32 geometry_save = 0;       // save that many of those pictures as PNG under local/captures
    bool gpu_view = false;       // draw the game's frame on the graphics card, every frame
    u32 gpu_save = 0;            // save the GPU view's picture of this frame as PNG (0 = none)
    u32 gpu_target = 99;         // show this colour target of the material passes (0..7) instead
                                 // of the frame's last picture
    u64 gpu_show = 0;            // show the picture drawn at this address instead (hexadecimal)
    u32 gpu_show_pass = 0;       // show the first colour picture of this pass as the pass left it
                                 // (passes are numbered as gpu_trace lists them)
    u64 gpu_save_picture = 0;    // with gpu_save_all: also the picture at this address (hex), drawn in that frame or not
    bool gpu_save_all = false;   // with gpu_save: also save every picture that frame drew into
    bool gpu_save_alpha = false; // the saved pictures hold the fourth channel (as grey) instead of the colours
    bool gpu_save_motion = false; // with gpu_save or an F8 mark: each saved frame's motion picture as it is
                                  // (renderer.cpp, local\captures\gpu-<frame>-motion-*.bin)
    bool gpu_save_window = false; // the saved picture of the frame is made as small as the window's copy,
                                  // into its top left corner (the rest keeps what it had)
    u32 gpu_save_burst = 1;      // with gpu_save: save that many frames in a row from that one on
                                 // (flicker shows as a difference between neighbours)
    u32 gpu_watch_x = 0, gpu_watch_y = 0; // every frame, log the mean colour of this part of the final
    u32 gpu_watch_w = 0, gpu_watch_h = 0; // picture (1920x1080 places; w = 0: off): flicker over time
    bool gpu_watch_textures = false; // log every texture sent again because the game changed its bytes
    bool gpu_clock_as_ps4 = true;      // the clocks the GPU stamps into the game's memory tick as the
                                       // PS4's (nanoseconds; 800 MHz), not as this processor's counter
    bool gpu_barrier_every_dispatch = false; // test: every dispatch waits for the writes of the ones before it
    bool gpu_dma_census = false;       // log the large memory-to-memory copies the GPU is asked for
    u64 gpu_watch_word = 0;            // log this 32-bit word of the game's memory whenever it changes
    u64 gpu_watch_word2 = 0;           // (seen once a frame), and every 600 frames: two of them
    bool gpu_honor_waits = false; // test: a WAIT_REG_MEM on a memory word not met yet makes the
                                  // walker wait for it (up to 200 ms), then look at the game's
                                  // memory again (off: the word is written after the call returns)
    bool gpu_sync_whole_always = false; // test: look at all of the game's memory before every batch
                                        // (slow, exact: rules out pages reaching the card late)
    u32 gpu_dump_textures = 0;   // read back that many new textures of three or more levels from the
                                 // card: every level side by side as local/captures/tex-*.png, and
                                 // how far each level is from the one before it made smaller
    u32 gpu_save_every = 0;      // save the GPU view's picture every that many seconds of the run,
                                 // named by the second (0 = off): runs are compared by time
    u32 gpu_frame_at = 0;        // gpu_save and gpu_trace look at the first whole frame after this
                                 // second of the run instead of a frame number (give them any value)
    u32 gpu_probe_x = ~0u;       // with gpu_trace: log what every pass left at this pixel of the
    u32 gpu_probe_y = ~0u;       // pictures it drew into (given for a 1920x1080 picture; scaled)
    u32 gpu_probe_frames = 1;    // with gpu_probe: that many frames in a row (to compare a frame
                                 // that flickered with its neighbours, pass by pass)
    u64 gpu_probe_ps = 0;        // with gpu_probe_frames: after every draw with this pixel program,
                                 // log the first words of its buffers as the game's memory has them
                                 // and as the card's copy had them when the draw ran
    u32 gpu_probe_table = ~0u;   // with gpu_probe_ps: also one record of the buffer whose words start
                                 // at this word of the pixel program's table of extended user data;
    u32 gpu_probe_index = 0;     // the record's number is this word of the first per-instance record
                                 // (the buffer in the vertex program's user data registers 4..7)
    bool gpu_probe_card = true;  // with gpu_probe_ps: also the card's side (0: only the game's)
    u32 gpu_skip_pass = 0;       // leave out the draws of this pass (numbered as gpu_trace lists them)
    u32 gpu_skip_pass_to = 0;    // with gpu_skip_pass: leave out every pass from that one to this one
    u64 gpu_skip_ps = 0;         // leave out every draw with the pixel program at this address (hexadecimal)
    u64 gpu_zero_texture = 0;    // every program reads the texture at this address (hexadecimal) as zero
    u32 gpu_dump_gain = 1;       // the level pictures of gpu_dump_textures / gpu_dump_texture: values times this
    u32 gpu_dump_layer = 0;      // with gpu_dump_texture: the first of the six layers whose levels are read back
                                 // from the card (local\captures\textures\tex-...-l<layer>.png, as gpu_dump_textures)
    u64 gpu_dump_texture = 0;    // the bytes of the texture at this address (hexadecimal) go to
                                 // local\captures\tex-<address>-<frame>.bin each time it is sent
    u64 gpu_debug_ps = 0;        // the pixel program at this address (hexadecimal) writes, unblended, the
    u32 gpu_debug_attr = 0;      // values of this attribute instead of its colours (as log2(1 + |x|)),
    bool gpu_debug_int = false;  // with gpu_debug_cs: the caught registers hold whole numbers (written as such)
    u32 gpu_debug_end = 999;     // with gpu_debug_ps and gpu_debug_at: the third value is this register as the
                                 // program ends (to pick pixels by a final value, such as the alpha)
    u32 gpu_debug_reg = 999;     // or, below 254, those of three registers from this one on at its end
    u64 gpu_debug_cs = 0;        // the compute program at this address (hexadecimal) writes, in its
    u32 gpu_debug_at = 0;        // pictures, registers gpu_debug_reg.. as the instruction at this byte
                                 // offset (hexadecimal) left them; with gpu_debug_ps too (0: as the
                                 // pixel program ends)
    u32 gpu_trace = 0;           // log what the GPU view does with each pass of this frame
    bool dlss_steady_focus = true;  // with dlss_steady_bloom: the depth of field's half-size copy of the scene reads
                                    // the running mean too (a light smaller than a pixel no longer blinks)
    bool dlss_test_unready = false; // test runs: DLSS is never ready although its files are there
    // The console's language the game reads (sceSystemServiceParamGetInt, the PS4's numbers): 1
    // English (US, the default), 2 French, 3 Spanish, 4 German, 5 Italian, 6 Dutch, 7 Portuguese
    // (Portugal), 8 Russian, 16 Polish, 17 Portuguese (Brazil), 18 English (UK), 20 Spanish (Latin
    // America). The game shows a language only when its copy carries it (the EU copy has no
    // Brazilian Portuguese; the US disc has it: local\handoff\work\us-copy-compare.md).
    u32 game_language = 1;
    // The voices' language, a PS4 number as for game_language (0: the voices follow the text). The
    // game's voice files are taken in that language when the copy has them (kernel/vfs.cpp, "The
    // voice language"): on the US copy English, French, Brazilian Portuguese or Latin American
    // Spanish voices under any of its texts.
    u32 game_voice_language = 0;
    // A folder with the game's add-ons as package files (*.pkg, as the PlayStation Store gives them):
    // those whose content id names this copy's title id are the player's (libs/appcontent.cpp).
    // Empty: the game has no add-ons.
    std::wstring dlc_dir;
    u32 dlss_test_start_fails = 0;  // test runs: the first N starts of DLSS fail (it must start on a later try)
    u32 dlss_test_fail_at = 0;      // test runs: from this second of the run DLSS's frames fail ...
    u32 dlss_test_fail_for = 0;     // ... for this many seconds (it must come back afterwards)
    bool dlss_jitter_small = true; // DLSS: flat objects of two triangles are shifted with the scene (false: as
                                   // before 26/11/2026, taken for full-screen passes)
    bool dlss_motion_depth_bias = true; // DLSS: the motion pass's object draws pass their depth test against the
                                        // shifted scene (renderer.cpp, DrawOne): without it the motion picture had
                                        // holes on the clothes that moved every frame (28/11/2026); false: as before
    bool gpu_trace_brief = false; // with gpu_trace_pass: one line a draw, in every frame gpu_probe_frames covers
    u32 gpu_trace_pass = 0;      // with gpu_trace: also log every draw of this pass (the registers
                                 // that decide what it does, and where its vertices end up)
    u32 gpu_trace_pass_to = 0;   // with gpu_trace_pass: every pass from that one to this one
    u64 gpu_trace_target = 0;    // with gpu_trace: also log every draw into the colour picture at this
                                 // address (hexadecimal), whatever its pass number in that frame; without
                                 // gpu_trace: those draws in every frame
    u64 gpu_trace_target_to = 0; // with gpu_trace_target: every draw into a colour picture from that address
                                 // up to this one (hexadecimal, not included): the layers and levels after it
    bool gpu_trace_buffers = false; // with gpu_trace_pass: also the buffers each vertex program is
                                    // handed, with their first words
    bool gpu_mirror = true;      // programs read a copy of the game's memory kept inside the card
                                 // (off: they read the game's pages over the bus, which is slow)
    bool gpu_vertex_formats = true; // translate vertex programs for the formats their buffers have
    bool gpu_async = true;          // let the card work on a batch while the game prepares the next
                                    // one, where nothing has to be read back right after it
    bool gpu_frame_ahead = true;    // the walker does not wait for the card at a frame's end, only for the
                                    // frame before it: the card finishes a frame while the next is recorded
    bool gpu_card_copies = true;    // the copies and fills the command stream asks the GPU for are made
                                    // by the card, in order, instead of here after a wait for the card
    bool gpu_late_writes = true;    // batches that write the game's memory go ahead too; the
                                    // command stream's writes then wait until that memory is back
    bool gpu_quiet_textures = true; // a texture whose bytes no write reached lately is not read again to
                                    // see whether it changed (0: every texture every frame, as before 19/11/2026)
    bool gpu_card_fills = true;     // small fills and copies of the game's memory (up to 4 KiB) are made by the
                                    // card, in order, instead of here after cutting the batch (0: as before
                                    // 19/11/2026)
    bool gpu_hold_marks = true;     // an end-of-pipe or end-of-shader write of the command stream
                                    // (a fence the game reads) waits for the next batch sent instead
                                    // of cutting the batch there (0: each cuts it, as before 19/11/2026)
    bool gpu_card_textures = true;  // textures put in row order by the card, from its copy of the game's memory
                                    // (0: by the processor, on helpers, as before 20/11/2026; walking through
                                    // the city, draws waiting for a texture: 1581 then, 89 with this)
    bool gpu_ask_hot = true;        // the hot parts the programs point at are asked about too (0: only looked
                                    // at once per call of the game, as before 19/11/2026: particle data written
                                    // between two batches of one call reached the card late and froze it)
    u32 gpu_touch_table_words = 64; // words of each table the user-data registers point at that are read for
                                    // buffer descriptors (what the programs can reach)
    bool gpu_touch_analysed = true;  // what a draw's programs read is taken from their analysis (the loads and
                                     // buffers they read: Gcn::ReadPlaces), not guessed from what looks like an
                                     // address in their user data; a program read_unknown is still guessed for
                                     // (0: all guessed, as before 21/11/2026)
    bool gpu_touch_thread = true;    // with gpu_touch_analysed: what draws and dispatches read is worked out by a
                                     // helper thread; the walker only leaves notes, all worked out before each
                                     // look at the memory (0: on the walker, as before 21/11/2026)
    bool gpu_record_thread = true;   // a draw's own commands (state, constants, pipeline, the draw) are recorded
                                     // into the batch by a helper thread from notes the walker leaves; 0: the
                                     // walker replays its notes itself, at once (one thread, as before 21/11/2026)
    u32 render_height = 0;           // test: the game draws everything (scene, buffers, HUD) at this height instead of
                                     // 1080, the width following 16:9 (720: 1280x720); 0: the game's own size. Only
                                     // with the executable of update 1.07 (docs/dlss.md)
    u32 render_scene_height = 0;     // test: only the 3D scene draws at this height (16:9); the game's own last pass
                                     // scales it to the 1920x1080 picture and the HUD stays at 1080 (the path the
                                     // PS4 Pro takes, and where DLSS goes, docs/dlss.md). 0: off; a render_height other than 0 or 1080 wins
    u32 dlss = 0;                    // DLSS through the optional bridge ssn_dlss.dll (docs/dlss.md): 0 or off, 1 or dlaa,
                                     // 2 or quality, 3 or balanced, 4 or performance, 5 or ultra_performance. The scene is
                                     // drawn smaller and DLSS completes it at the game's last pass. DLAA (the scene at
                                     // full size) is not done yet: it leaves DLSS off
    u32 fsr = 0;                    // 0/off, 1/native, 2/quality, 3/balanced, 4/performance, 5/ultra_performance
    bool fsr_files = false;         // ssn_fsr.dll and AMD's loader and upscaler DLLs beside the executable
    u32 fsr_version = 0;            // which FSR the kit runs (FSR SDK 2.4.0, 05/12/2026): 0 or auto = the newest
                                    // the kit offers for this card (FSR 4 on the AMD cards that run it, FSR 3.1
                                    // on every other card), 3 = FSR 3.1 always, 4 = FSR 4 asked for (the kit
                                    // chooses when the card cannot). It holds for FSR frame generation too
    bool fsr_non_linear = true;     // tell AMD's kit that the scene's colours are display (sRGB) values, which they
                                    // are after the game's tone mapping (AMD's rule for FSR 3.1 and FSR 4 alike).
                                    // On since 05/12/2026: with FSR 3.1.6 the city's picture measured the same
                                    // with and without it; with FSR 4 it could not be tried (no such card here).
                                    // 0: as from 29/11 to 05/12, the kit takes the colours for linear
    u32 frame_generation = 0;       // 0/off, 1/fsr: AMD's FSR 3 frame generation (through ssn_fsr.dll) shows a
                                    // picture it makes between two of the game's. It takes the upscaler's
                                    // inputs, so it needs dlss or fsr on, and it owns the window's swapchain
                                    // (docs/dlss.md "Frame generation"). When it cannot start, a notice says
                                    // so and the window works as with it off. 2/dlss: NVIDIA's DLSS Frame
                                    // Generation through Streamline (ssn_dlssg.dll and NVIDIA's sl.*.dll,
                                    // nvngx_dlssg.dll, NvLowLatencyVk.dll beside the program; GeForce RTX 40
                                    // or newer), the same way
    u32 frame_generation_reflex = 0; // frame_generation=dlss: NVIDIA Reflex is always on with it (the kit stops
                                     // without it, card test of 05/12/2026); 2/boost adds its boost (0/off and 1/on: on)
    u32 dlss_preset = 0;             // DLSS's model ("render preset"): 0 the kit's own choice for the mode (K for
                                     // Quality and Balanced in kit 310); else the kit's letter as a number (E 5, F 6,
                                     // J 10, K 11, L 12, M 13), given as a letter: dlss_preset=E
    bool dlss_files = false;         // set at the start: ssn_dlss.dll and nvngx_dlss.dll were found (else, as with
                                     // dlss off, the scene stays at its size and the game keeps its own jitter)
    std::wstring dlss_dir;           // a folder with nvngx_dlss.dll, searched before the program's own (may be empty)
    u32 dlss_steady_bloom = 16;      // with DLSS: the game's bloom reads a running mean of the lit scene over about
                                     // this many frames, where the picture stands still, so that a light smaller
                                     // than a pixel keeps its glow in every frame (gpu/steady_blend.h; 0: off, the
                                     // bloom reads each frame as it is, as before 26/11/2026: far lights blink)
    // Start DLSS's, FSR's and frame generation's history over at a camera cut (the game's cut-scene
    // shot changes, its own camera history reset, a jump of the camera, the return from a menu or a
    // film; Codex task 81). On since 05/12/2026: Betty's cut-scene, the PS4 video's cut found on its
    // frame, none during a continuous pan; one visible cut missed (it stays as before). 0: off.
    bool upscaler_camera_cuts = true;
    bool fsr_fg_camera_info = false;  // pass the world-space camera to FSR frame generation
    bool dlss_motion_flip = false;   // test: the game's motion values taken with the other sign
    bool dlss_skip_fxaa = true;      // with DLSS the game's anti-aliasing pass only tone-maps, so DLSS gets the scene
                                     // before the FXAA softens it (linker.cpp, PatchGameFxaa; 0: the FXAA runs first,
                                     // as before 26/11/2026, about a quarter less sharp on far detail)
    bool dlss_verbose = false;       // NVIDIA's NGX logs everything it does (into the log and local\logs\ngx)
    bool gpu_foresee_always = false; // walk every command buffer ahead for new compute programs even when the game's
                                     // files gave them all (gpu_pack_programs): then it finds nothing new and cost
                                     // ~0.3 ms a frame in the market (1: as before 21/11/2026)
    bool gpu_present_wait = false;   // the flip waits for a free window image (as before 25/11/2026). Off: it does
                                     // not wait (gpu_present_wait_us); that frame is not shown and the game goes on,
                                     // so a 100 Hz monitor no longer holds the game at 100 frames a second
    u32 gpu_present_wait_us = 0;     // how long the flip may wait for a window image when gpu_present_wait is off.
                                     // 0 (not at all) and 500 measured the same on 25/11/2026: no frame of the scene
                                     // skipped at 88 frames a second, same frame time at 115
    bool gpu_submit_thread = true;   // the batches that go ahead are handed to the driver (vkQueueSubmit) by a thread
                                     // of their own ("batch sender"), in order, while the walker goes on (0: by the
                                     // walker itself, as before 21/11/2026)
    bool gpu_pixel_memo_textures = true; // gpu_pixel_memo, second chance: a draw whose pixel program reads the same
                                         // textures and samplers as the draw before (other user data) takes its
                                         // answer too, after reading them (0: as before 21/11/2026)
    bool gpu_texture_steady = true;  // a texture a program reads that is on the card and unchanged takes its slot
                                     // with one look into the texture cache, not three (Cache::SteadySlot; 0: as
                                     // before 27/11/2026)
    u32 gpu_wide_memo = 1;           // PixelFor's answers kept by what they were worked out from (any earlier draw,
                                     // any frame) while nothing they depend on changed (renderer.cpp, "gpu_wide_memo"):
                                     // 0 off; 1 on; 2 check (the long way is still taken and compared)
    bool pixel_stores = true;        // attachmentless fragment stores for cinematic bokeh
    bool dof_ps4_step = true;        // with a scene drawn smaller than 1920x1080 (DLSS, render_scene_height): the
                                     // depth of field's blur steps as far across the screen as on the PS4 (the step
                                     // the game writes is one texel of its smaller half-size picture; renderer.cpp,
                                     // "Ps4DofStep")
    u32 gpu_fast_registers = 1;      // the graphics stream's runs of register packets (SET_*_REG, NOP context
                                     // writes, INDEX_TYPE, NUM_INSTANCES) applied in one tight loop
                                     // (Renderer::TakeRegisterPackets): 0 off; 1 on; 2 check (applied, then
                                     // replayed through OnPacket and compared)
    bool gpu_target_memo = true;     // a draw whose registers name the same pictures to draw into as the draw before
                                     // (and no picture added or grown since) takes that draw's pictures without
                                     // looking them up (0: always looked up, as before 21/11/2026)
    bool gpu_pixel_memo = true;      // a draw that asks PixelFor what the draw before it asked (same program, user
                                     // data, registers, pictures drawn into; same frame, call and pass) gets the
                                     // same answer without looking anything up (0: always looked up, as before
                                     // 21/11/2026)
    bool gpu_look_audit = false;     // test: the pages the once-a-frame whole look finds, classed by what reads
                                     // their parts in the next frame (programs, only textures, nothing)
    bool gpu_look_read_only = false; // the once-a-frame look at all of the memory only reads the marks of written
                                     // pages (heat, quiet stamps for textures) and nothing waits for it; the
                                     // batches' own looks take the pages to the card
    bool gpu_touch_audit = false;    // test: both ways for every draw and dispatch, one of them only counted; the
                                     // pace line says how many parts only one of them would ask about
    u32 gpu_stage_copy_helper = 512; // a look that found this many KiB of written pages or more copies them
                                     // into the staging buffer on two threads (0: always one, as before)
    bool gpu_look_counts = false;    // test, with gpu_times: the questions about written pages by kind, the
                                     // bytes staged per look and the pages staged twice a frame (pace lines;
                                     // costs the walker about 0.1 ms a frame)
    bool gpu_upload_census = false;  // test: a line a frame on the pages taken to the card: how many unchanged since
                                     // last taken, how many 64-byte lines changed in the others (keeps a copy of
                                     // every page taken; slow)
    bool gpu_test_no_exec_select = false; // test only, pictures may go WRONG: no keeping of old register values for
                                     // lanes that are off (gcn_spirv SetV); the most a smarter translation gains
    bool dlss_effect_mask = false;   // (off again since 11/12/2026 evening: dlss_steady_ceiling takes the fire's streaks out without it, 0.24 ms cheaper; DLSS's current models ignore the buffer, NVIDIA's guide 3.15) DLSS's effect mask: where particles and other blended effects drew in this frame or the last few
                                     // fainter, not gone) DLSS trusts this frame where the game's see-through draws (fire, embers, smoke)
                                     // added light before the motion pass: they draw no motion, and DLSS left
                                     // trails behind them (owner, 07/12/2026). 0: no mask, as before
    u32 dlss_effect_mask_low = 4;   // percent of a pixel's brightness an effect added from which the mask starts,
    u32 dlss_effect_mask_high = 25;  // and from which it is whole
    u32 dlss_effect_mask_fade = 90;  // percent of the mask kept into the next frame: DLSS's trail lies where the
                                     // effect was, so those places are trusted for a few frames more (0: none)
    u32 dlss_effect_mask_hold = 35;  // DLSS gets 1 where the faded mask is at least this percent, else 0 (partial
                                     // values made longer arcs than none): with fade 90 about ten frames
    u32 dlss_effect_mask_runs = 6;   // which runs feed the mask: 1 blended draws before the motion pass, 2 blended draws
                                     // after it, 4 the scene's copies (dlss_effect_mask_copies). 6 since 11/12/2026: with 1
                                     // the mask lay over most of a rainy night street (DLSS kept no history there)
    bool dlss_effect_mask_view = false; // test: the mask drawn over DLSS's picture (red where DLSS trusts the frame)
    bool dlss_steady_sky = true;     // with dlss_steady_bloom: where the scene's depth is the sky's, the running means
                                     // take the frame as it is (false: as before 07/12/2026, when smoke and sparks seen
                                     // against the sky left a trail of their last places)
    u32 gpu_feedback_barrier = 1;     // a draw that reads, in place, a picture an earlier draw of the frame drew into
                                      // waits for that draw's writes (0: as before 11/12/2026, when the D.U.P.
                                      // stencil art's decals raced each other: random tiles of wall through the paint;
                                      // 2, test: only when the game's stream flushed the colour cache since that write;
                                      // 3, test of its cost: the scope ends and starts again there, with no wait;
                                      // 4, test: the wait only from the drawing's writes to the fragment stage's reads)
    bool gpu_feedback_place = false;  // test, a count only (12/12/2026): how many of those waits a rule by place would
                                      // leave out (the reading draw's pixels, from its vertices on the interpreter, do
                                      // not meet what was drawn into the picture since the last wait it would keep)
    bool dlss_effect_mask_copies = true; // the effect mask also follows a draw that copies into the scene another
                                     // picture of the scene's size drawn this frame (the fire's embers come in that
                                     // way); false: as before 11/12/2026
    bool dlss_steady_focus_effects = false; // (0.5.2's rule, off with the mask since 11/12/2026 evening; was on from 11/12 midday, third rule: under the effect mask the depth of field's mean is held within this frame's darkest and brightest around the pixel; the rooftop cyan neon 0 jumps in three runs, the fire's dots gone on its recording; the two earlier rules made the neon blink, 35 and 15 jumps; needs dlss_effect_mask=1) with dlss_steady_focus and the effect mask: the depth of field's running mean
                                           // takes the frame as it is where embers and sparks passed (false: as before
                                           // 11/12/2026, when it turned them into red dots and streaks over the fire's trees)
    u32 dlss_steady_ceiling = 1;     // (on since 11/12/2026 evening, the judge's word on 971a4b2): the running mean's history held under the brightest this
                                     // pixel was in two rounds of the jitter, this one and the last three (steady_ceiling.h): far
                                     // lamps keep their mean, what passed does not. 1 the depth of field's chain, 2
                                     // the bloom's too; 0 off
    u32 dlss_steady_lit_frames = 100; // (on since 12/12/2026; needs dlss_steady_ceiling) percent of a jitter round: where a pixel was lit
                                     // in at least that share of this round or the last and is now darker than half its
                                     // history around it, the thing has gone and its history is held to this frame's
                                     // neighbours (a shot's burst, a dash's ribbons, a neon-lit antenna that passed); a far
                                     // lamp the jitter shows is lit one or two frames a round. 0 off
    u32 dlss_steady_phases = 1;      // (on since 12/12/2026; with the ceiling and the lit frames) the ceiling's rounds count
                                     // with each other only where their brightest squares fell at the same frame of the
                                     // round, give or take one: a far lamp the jitter shows has a phase, the neon's ribbons
                                     // and a burst's swirl do not. 0 off
    u32 dlss_steady_taps = 0;        // test (12/12/2026): 1 = the ceiling's rounds (and lit frames) are read from the one texel the
                                     // place a frame ago falls in, never the larger of two (which spreads a bright value a
                                     // texel a frame whenever the scenery moves at all)
    u32 dlss_steady_depth = 0;       // (12/12/2026, being proven) the running means' alpha carries the depth of what they hold; a
                                     // history nearer or farther than anything around the pixel now is held to this
                                     // frame's neighbours (the owner's "carimbos": an antenna or roof edge passing in front
                                     // of a far hillside left copies on it). 1 the depth of field's chain, 2 the bloom's too; 0 off
    u32 dlss_trail_meter = 0;        // (12/12/2026; tests only: it cost 0.37 ms a frame on the roof-balanced replay, 5 plays a side) the running means count, each frame, the pixels whose history after every
                                     // rule is over a tenth brighter or darker than anything around them now: 1 the log gets
                                     // each second's most (a line a second), 2 every frame (tests); 0 off
    bool dlss_trail_view = false;    // test: the window shows the depth of field's mean as a trail picture (a fifth of the
                                     // frame plus eight times how far the mean is from it) instead of the game's picture
    bool dlss_steady_ghosts = true;  // with dlss_steady_bloom: where the picture moves, the running means are held
                                     // within this frame's darkest and brightest at the pixel and beside it, so a light
                                     // that moved on (neon, lamps, the hero's smoke) leaves no trail; standing still
                                     // nothing changes, so far lamps stay steady (owner, 08/12/2026: "ficava nas arvores")
    u32 dlss_test_bias_mask = 0;     // DLSS's bias toward this frame's colour over the whole picture (0..255; 0 = none,
                                     // the default again since 11/12/2026, when the effect mask took over; 128 was the
                                     // default from 07/12/2026, the stopgap;
                                     // as before 07/12/2026): the game's embers and sparks draw no motion, and with
                                     // none DLSS left long red streaks behind them (the owner, 07/12/2026). 128: no
                                     // streaks in the fire, far lights still steady (lights_test PASS); 255 left
                                     // short ones. Key also dlss_history_bias
    u32 gpu_test_uploads = 0;        // test only, the pictures go WRONG: 1 = the game's written pages are not
                                     // copied to the card (one page a batch is), 2 = and the barriers around that
                                     // copy left out too; for what the copies cost the card (replay A/B)
    u32 gpu_ask_once = 0;           // test: 1 cuts repeated asks, 2 audits with the original questions (04/12:
                                    // the audit found written pages in what it would skip: stays off)
    bool gpu_late_met_skip = false; // test only, pictures not to be trusted (11/12/2026): the full wait in a look
                                    // for a page a batch on its way writes is skipped always: the most a fix of that
                                    // wait could win, and a test that must show the stale pieces
    u32 gpu_late_done = 0;          // test: 1 drops completed flag ranges, 2 peeks and keeps them
    u32 gpu_late_memo = 1;          // a range a batch sent ahead writes is asked about once per call of the
                                    // game's, not at every look (0: every look, as before; 2: peeks and still asks)
    bool gpu_sync_gap_audit = false; // test, with gpu_sync_gap under 16: log the pages written in the gaps only
                                     // a gap of 16 would span
    u32 gpu_sync_gap = 16;          // quiet parts of 256 KiB one question about written pages may span
                                    // between two parts asked about (fewer questions, more pages each)
    u32 gpu_sync_heat = 60;         // frames a part of the memory stays "hot" after a write was found
                                    // there (looked at on every call of the game)
    u32 gpu_piece_draws = 512;      // a batch that reaches this many draws and dispatches goes to the
                                    // card at once, so the card starts on long passes early (0 = off;
                                    // 256 until 27/11/2026: 512 measured faster on replays, task 44)
    bool gpu_wave_votes = true;     // compute programs decide branches per subgroup, as the GPU does
                                    // per wave (off: every thread alone)
    bool gpu_feedback_loop = true;  // a draw that reads a picture it draws into reads it in place
                                    // (off: from a copy made when its pass starts)
    bool gpu_copy_back_on_card = true; // what compute programs write goes back to the game's pages by
                                       // a program of the batch itself (off: a copy after it)
    bool gpu_pipeline_stats = false; // measuring aid: log what the driver's compiled version of each compute
                                     // program uses (registers, shared memory...)
    bool gpu_pipeline_memo = true; // a draw with the same pipeline key as the draw before takes its pipeline
                                   // without searching (0: every draw searches, as before)
    bool gpu_track_census = false; // test: count how often memory that tracking by protection would have locked
                                   // is written again (docs/tracing-by-protection.md, step M2; with gpu_times)
    bool gpu_translation_preload = true; // the kept translations this translator used before are read into
                                         // memory at the start (0: each read from its file when a draw asks)
    bool gpu_texture_blocks = true; // texture images take their card memory from large blocks kept for them
                                    // (0: one allocation each, as before 20/11/2026)
    bool gpu_tiny_textures_here = true; // a new texture of 64x64 texels or fewer is put in order at once, never
                                        // queued for the helpers (0: queued past the first 32 a frame, as before 20/11/2026)
    bool gpu_spirv_override = false; // test runs: a compute program's SPIR-V is read from
                                     // local\captures\spirv-override\cs_<address>.spv when that file exists
    bool gpu_cache_by_build = false; // translations kept between runs belong to this build of the program
                                     // (as before 20/11/2026: any new build translates everything again)
                                     // instead of to the translator's source files
    bool gpu_structured_flow = true; // programs with loops become structured SPIR-V loops (off: one
                                     // switch in a loop that picks the next block, the older form)
    bool gpu_shader_cache = true;   // compute programs the game ran before are kept in local\cache and
                                    // made ready by helper threads at start (renderer.cpp, Prepared)
    u32 scan_dump_a = 0, scan_dump_b = 0; // with scan_translate: the SPIR-V of the programs of these names
                                    // (hashes) goes to local\captures\spirv-packs, for spirv-val
    bool scan_translate = false;    // with scan_packs: every program of the packs goes through the
                                    // translator, and what it refuses is logged (renderer.cpp, CheckPackProgramsNow)
    bool scan_packs = false;        // only read the game's shader packs and say what is in them
                                    // (Gpu::ShaderPacks), then end: no window, the game is not started
    std::wstring gpu_cache_name = L"compute"; // the folder under local\cache that keeps the compute
                                              // programs (test runs: another name starts empty)
    bool gpu_pack_programs = true;  // the compute programs of the game's files are put into the cache
                                    // once (gpu/shader_packs.h), so that the start prepares them all
    bool gpu_prepare_at_start = true; // before the game's first frame, every compute program of the cache and
                                      // every pipeline of the lists (gpu/pipeline_list.h) is translated and made
                                      // on all processors, with a progress window (0: by the helper threads while
                                      // the game runs, as before 21/11/2026; for quick test runs)
    u32 gpu_cache_retire = 1;         // a player's copy (packaged) deletes the kept translations of other
                                      // translator versions at the start, only in its own translations folder
                                      // (gpu/translation_retire.h; the owner's order of 11/12/2026); 0 off,
                                      // 2 only logs what would go. Never in a project copy (tools\cache-retire.ps1)
    bool gpu_cache_write = true;      // 0: the run writes neither the driver's pipeline cache base
                                      // (<user_dir>\gpu\driver_cache.bin and .meta) nor the start's bundle of
                                      // translations (prepared_<stamp>.bin); it still reads them. For test
                                      // runs: tools\replay.ps1 always passes it
    std::wstring pipeline_list_out; // a tool: the player's list of pipelines (<user_dir>\gpu\pipelines.bin) is
                                    // merged into this file (assets\pipelines.bin, shipped), then the program ends
    bool gpu_draw_hold = true;      // a frame with many draws left out (their pipelines are being made:
                                    // a scene's first frames) is not shown, and the game waits until
                                    // they are made (renderer.cpp, HoldForDraws)
    bool gpu_scan_hold = true;      // ... and the game waits at the end of a frame until they are made
                                    // (the title says how far it is; 0: they are made in the background)
    bool gpu_scan_programs = true;  // when the game's files could not be read for them: compute programs
                                    // are found in the game's memory when a scene loads (the records the
                                    // game keeps of them) and made by the helper threads before their
                                    // first use (renderer.cpp, ProgramScanner)
    bool gpu_translate_ahead = true; // vertex and pixel programs are translated by the helper threads
                                     // while the game goes on (their draws wait, as for pipelines)
    bool gpu_textures_ahead = true;  // a new texture's pixels are put in row order by the helper
                                     // threads (its draws wait; compute programs never do)
    u32 gpu_spirv_salt = 0;         // test runs: every translated program differs by an unused number, so
                                    // the driver makes every pipeline from scratch (Gcn::SetSalt)
    u64 gpu_trace_dispatch = 0;     // with gpu_trace: list the textures this compute program reads
    u32 gpu_copy_trace = 0;         // from this second on: the next 60 copies of the command streams that
                                    // make the walker wait for the card, one log line each
    float video_gamma_override = 0.0f; // 0 uses the game's VideoOut gamma
    u32 video_flip_rate_override = ~0u; // ~0u uses the game's VideoOut flip rate
    bool camera_filter_time_window = false; // keep the camera input filters' 30 Hz window in seconds
    // Above 60 game frames a second the game's blur shutter shrinks with the frame (at 144 about 42%
    // of its streak at 30 or 60; Codex task 79): the two blur uploads are scaled back to the PS4's
    // look. No change at 60 or below. On since 05/12/2026 (fast turn at the pier: 60, uncapped off,
    // uncapped on; 0: the game's own shrinking blur).
    bool motion_blur_time_scale = true;
    bool cloth_time_scale = true; // use a time-scaled cloth link correction above 60 FPS
    u32 particle_size = 0;        // 0: the game picks the particles' drawing size (in the port it stays full);
                                  // 1 half, 2 quarter of the screen's size, the game's own smaller paths (07/12/2026)
    bool forget_freed_pictures = false; // diagnose reuse of guest graphics blocks previously drawn into
    bool particle_timeline = false;  // test (06/12/2026), with particle_wait_log: the steps of the compute rings'
                                     // work around the game's particle wait A (doorbell, walk, batch handed,
                                     // sent, deliverer, label written), channel gpu.ring, gnm_gpu.cpp
    bool particle_wait_log = false;  // test: every ~5 s, channel game.particles, the ms per frame the game's
                                     // thread spends in its particle read (0x3edef0, "A") and join (0x3ee470,
                                     // "B") calls, whole call and the compute wait 0x1695e0 inside (linker.cpp)
    bool particle_late_read = false; // test: the game reads its particle results at the start of the next
                                     // frame instead of waiting for them mid-frame (other ports' fact;
                                     // linker.cpp PatchParticleWaits; particles one frame late)
    bool picture_reuse_check = true; // a block-compressed texture is not the picture once drawn at its address (0, tests: any texture of a drawn picture's address and size reads that picture, as before 03/12/2026)
    bool overlay_scene_depth = true; // with DLSS or FSR: draws the game makes over the finished scene (world icons) test the scene's depth, copied to full size (0, tests: a cleared depth, as before 03/12/2026: the icons show through walls)
    bool snorm_no_zero = true; // buffer number format 6 read as (2x + 1) / (2^bits - 1), as the PS4 does (0, tests: as plain signed normalised, the reading before 02/12/2026)
    u32 cloth_step_hz = 30;       // with cloth_fixed_step: the cloth's steps a second (the frame rate at which the clothes look right)
    bool cloth_fixed_step = true; // above cloth_step_hz, solve at that rate and interpolate the output
    bool cloth_output_collision = true; // project blended cloth output against the current pose's collision volumes
    u32 vblank_hz = 240;            // vertical blanks a second (60 is the PS4's 59.94); 240 lets the game
                                    // show more frames a second (libs/videoout.cpp), as the legacy build
                                    // runs it. At 60 the game's motion blur came out far stronger than
                                    // the legacy build's, lights turning into long streaks when the
                                    // camera turned (owner, 21/11/2026; outlur-vb60/240 shots)
    u32 pad_attack_every = 0;       // test runs: from this second on, every that many seconds one of the
                                    // attack buttons is held for 0.4 s, in turn: R2, square, circle,
                                    // triangle, R1, L1 + R2, d-pad down (powers and their effects)
    u32 pad_r2_every = 0;           // test runs: from this second on, every that many seconds R2 is held
    u32 pad_r2_ms = 3000;           // for this long (a charged shot: its effect stays on the screen)
    u32 pad_cross_every = 0;        // test runs: from this second on, cross is pressed for a quarter of a
                                    // second every that many seconds (0 = never)
    bool texture_views_old = false; // test runs: a picture's view only takes a slot never used and never asks
                                    // again, as before 26/11/2026 (to show what that fault looked like)
    u32 texture_slots = 0;          // test runs: the texture cache gives out only this many flat slots (0: all
                                    // 8,191), so that they run out within a short run
    u32 gpu_texture_budget_mb = 0;  // card memory the textures may keep, in MiB: 0 follows the card (what
                                    // Windows lets the port use, less everything else and the headroom);
                                    // 2048 = the fixed limit used before 05/12/2026
    u32 gpu_memory_headroom_mb = 0; // card memory kept free for the driver, DLSS, frame generation and other
                                    // programs, in MiB (0: 512; what the card already holds for DLSS and
                                    // frame generation is in the use Windows reports)
    u32 gpu_memory_test_budget_mb = 0; // test runs: act as if Windows let the port use only this many MiB of
                                       // the card (0: what it really allows), to make the texture
                                       // allowance work in a short run
    bool gpu_mirror_sparse = true;  // the card's copy of the game's memory has card memory only under the 64 KiB
                                    // blocks that ever held data (a sparse buffer; the others read zero, as
                                    // their bytes are, until something writes them; 05/12/2026;
                                    // 0: the whole copy, as before)
    bool vk_sync_validation = false; // with vk_validation: also the layer's synchronisation checks (hazards
                                     // between commands and queues: buffer, offset and kind; slow; 06/12/2026)
    bool gpu_compute_queue_ceiling = false; // TEST ONLY, pictures not trusted: with gpu_compute_queue, a compute
                                            // batch does not wait for the drawing queue (the second queue's ceiling:
                                            // does the card run both at once, and what does the frame gain)
    bool gpu_queue_census = false; // test runs (needs gpu_touch_thread=0): every 10 s, how often the compute
                                   // rings' work would touch memory that drawing still on the card reads or
                                   // writes, by 4 KiB page and by 256 KiB part (the second card queue's step 0)
    u32 gpu_mirror_sparse_reserve = 2; // 64 MiB pieces of card memory kept for the sparse copy when the card is
                                       // full (0: none, to test the owed blocks)
    u32 gpu_mirror_sparse_full_at = 0; // test runs: from this second, for 10 s, the sparse copy finds no card memory
                                       // for new blocks (as on a full card): writes there are owed and must be
                                       // filled once the 10 s are over (0: never)
    bool gpu_mirror_sparse_test = false; // test runs: with gpu_mirror_sparse, a block written later gets no
                                         // memory (what is written there is lost on the card: the proof
                                         // that the test sees it must fail)
    u32 pad_speaker_volume = 35;    // percent: how loud the sounds the game plays on the controller's speaker
                                    // come out in the PC's speakers (100: as loud as the game's own sound)
    bool sound = true;              // the game's sound goes to the PC's speakers (0: silent test runs)
    u32 save_backups = 10;          // copies kept of each save from before the game changed it, in
                                    // <user_dir>\savedata-backup (0: none)
    bool mouse_camera = true;        // the mouse turns the game's camera directly (host/mouse_camera.h), as in
                                     // the legacy build; 0: it tilts the right stick (mouse_sensitivity)
    float mouse_camera_speed = 5.12f; // degrees per 100 mouse counts (- and = change it while playing)
    bool mouse_camera_bound = true;  // the mouse's tilt stays within the game's own limits
    bool mouse_camera_flip_x = false, mouse_camera_flip_y = false; // the mouse's directions reversed
    float mouse_sensitivity = 32.0f; // right-stick units per mouse count per controller read, when the mouse
                                     // tilts the stick: menus, scenes, mouse_camera=0 (16 until 20/11/2026;
                                     // there - and = change it while playing, from 1 to 256)
    bool button_icons = true;        // the PS4 button glyphs the game draws go to the card at 4x and, while the
                                     // keyboard and mouse were used last, show the icons of the keys and mouse
                                     // buttons bound to them, from assets\button-icons (gpu/textures.cpp)
    bool button_icons_find = false;  // every texture of 512x512, one level, one layer and 32 bits a pixel is
                                     // logged once with its key and saved as local\captures\button-icons\<key>.png
    bool button_icons_find_all = false; // with button_icons_find: every single-level 32-bit 2D texture of 16 to 1024
                                        // pixels a side, not only 512x512 (other prompt pictures: touch pad, d-pad)
    bool save_dialog_window = true; // the system's save dialogs ask the player in a window (0: they end at once
                                    // with the usual answer, for test runs without hands)
    bool spray_hint = false;        // the line at the bottom left that names the spray can's keys on the keyboard (off:
                                    // the game's own pictures show them since the sprayed key blocks)
    u32 pad_rebind_at = 0;          // tests: at this second Circle's first binding becomes the B key (as a change in F1)
    bool xinput_log = false;        // tests: every read of an Xbox-style controller goes to the log (raw sticks, packet number, what the game gets)
    std::wstring pad_script;        // test runs: buttons pressed at given moments, "second:button[:ms]" separated
                                    // by commas ("40:options,41.5:down,42:cross:500"; 250 ms when not given)
    u32 pad_walk_until = 0;         // test runs: the pad_walk walk stops at this second (0: it never stops)
    // Prompt pictures outside the glyph atlas painted for the hands used last (textures.cpp,
    // kPromptPictures). The port's own default is still off, but the launcher always passes
    // --prompt_pictures=1 (the look was chosen; see the CHANGELOG of 26/11 to 28/11).
    bool prompt_pictures = false;
    std::wstring icon_family;            // tests: "keyboard", "xbox" or "sony" forces the prompt pictures' family;
                                         // empty: the hands used last
    u32 pad_walk = 0;               // test runs: from this second on, the left stick is pushed forward
                                    // and the right one turns the camera slowly (0 = never)
    u32 pad_drift_at = 0;           // test runs: from this second on the camera pans by pad_drift thousandths of a
    u32 pad_drift = 0;              // degree a second, through the mouse camera (a slow drift: far lamps while the
                                    // scenery moves a few thousandths of a pixel a frame; the judge on 12ebe59)
    u32 pad_strafe = 0;             // test runs: at this second the left stick is pushed fully right (or left,
    u32 pad_strafe_ms = 2000;       // pad_strafe_left=1) for this long, once: the hero runs sideways past the
    bool pad_strafe_left = false;   // scenery (the trails bench of 12/12/2026)
    u32 pad_strafe_every = 0;       // test runs: the strafe of pad_strafe again every this many seconds, the other way each time
    u32 pad_turn = 0;               // test runs: at this second the right stick is pushed fully right
    u32 pad_turn_ms = 1000;         // for this long, once: the camera turns and then stays still
    u32 pad_tilt = 0;               // test runs: at this second the right stick is pushed fully down (or up,
    u32 pad_tilt_ms = 500;          // pad_tilt_down=0) for this long, once: the camera tilts and stays
    bool pad_tilt_down = true;
    bool pad_turn_left = false;     // pad_turn pushes the stick fully left instead
    u32 pad_turn_every = 0;         // test runs: the turn of pad_turn again every this many seconds (0: once)
    bool gpu_early_whole_look = true; // the look at all of the game's memory for the next frame is
                                      // taken at the frame's end, while the card finishes it
    bool gpu_deliver_late = true;  // the end of the game's call does not wait for the card: a helper
                                   // thread delivers the held-back writes once the card is done
    // Test (05/12/2026, src/libs/gnm_gpu.cpp "gpu_reader_thread"): the game's submissions and compute
    // doorbells only leave notes in one queue, in their order, and a "command reader" thread walks
    // them with the walker, so the game goes on meanwhile. The compute ring's read pointer is written
    // by the reader after it walked the words; sceGnmSubmitDone waits until the reader passed the
    // previous sceGnmSubmitDone and the writes asked for before it were made. Not with replays (a
    // recording is refused, a replay plays with the reader off).
    bool gpu_reader_thread = false;
    // Test, with gpu_reader_thread (05/12/2026, gnm_gpu.cpp "compute first"): a compute doorbell's
    // notes go ahead of graphics notes still waiting in the reader's queue (as the PS4 runs its
    // compute queues beside the graphics ring), unless its words wait (WAIT_REG_MEM) for a word not
    // written yet; never past a sceGnmSubmitDone. The gpu deliverer then makes the held writes of
    // each batch as soon as the card reached it, and the reader lets it take the lock between notes.
    bool gpu_reader_compute_first = false;
    // Test (06/12/2026): with one card queue the gpu deliverer waits for the batch of the oldest label
    // still to write, not for everything sent (particle_timeline: wait A is the deliverer waiting for the
    // card; the ring's batch had been sent before the wait began). As with gpu_compute_queue.
    bool gpu_deliver_by_batch = false;
    bool gpu_compute_queue = false; // send buffer-only DingDong batches to a dedicated Vulkan family
    // Test: one line every ~5 s on channel gpu.overlap: the game's frame, the time its main thread
    // stood blocked at each place it waits for the GPU (particle waits A and B, the frame label at
    // eboot+0x1f2716, flip pending at +0x1f27f5, sceGnmSubmitDone), the time in the Gnm calls, and
    // the walker's busy time (on the reader thread or inside the calls). Patches the game's sleep
    // calls at +0x1f2705 and +0x1f27f5 and the particle waits (linker.cpp PatchOverlapWaits).
    bool gpu_overlap_log = false;
    bool gpu_flush_submits = false; // send the recorded commands to the card at the end of every
                                    // submission of the game, not only where the game can see it
    bool gpu_times = false;      // measure the card's time per pass and log the costliest ones
    bool gpu_quad_strips = true; // indirect draws of one quad an instance (the particles) drawn as a strip with the
                                 // game's own arguments, no expansion dispatch (07/12/2026; 0: expanded as before)
    bool gpu_scope_end_census = false; // test: count where the rendering scopes end (ssn.exe offsets, frame lines)
    // Replay (src/core/replay.h): record a few frames of the live game, or play a recording back
    // without the game. Recordings are in local\captures\replay\<name> (or a full path).
    std::wstring replay_record;     // record into this name (the run goes on afterwards)
    u32 replay_at = 30;             // from the first frame after this second of the run
    u32 replay_frames = 60;         // that many frames
    bool replay_live_picture = true; // the recorded run saves the picture of the last recorded frame
    std::wstring replay;            // play this recording (the game is not loaded)
    bool replay_picture = false;    // the replay saves the picture of the last frame (as gpu_save)
    bool replay_gaps = true;        // the replay waits between calls as long as the game took live
    u32 replay_warmup = 10;         // frames left out of the replay's timing at its start
    bool replay_skip_pages = false; // a test: the replay leaves the submissions' pages out (its proof must fail)
    bool gpu_part_times = true;  // with gpu_times: also time the walker's parts per draw (about fifteen readings
                                 // of the processor's clock per draw; 0 to measure speed without that cost)
    u32 gpu_hitch_ms = 50;       // a frame longer than this is logged with what took its time (a hitch)
    bool gpu_program_times = false; // with gpu_times: the card's time of every compute program, each one run
                                    // alone (the clock read before and after it), logged with the passes
                                 // with the frame line that comes every ten seconds
    u32 cpu_samples = 0;         // test runs: look this many times a second at where the walker's
                                 // thread is and, at the end, log the functions it was found in
                                 // most (core/sampler.cpp; 0 = off)
    u32 cpu_samples_at = 0;      // the looks start at this second of the run (0: at the first frame)
    bool full_speed = true;      // Windows is told not to slow this process down to save power. It did when the
                                 // window was not in front and no sound played: the city walk took 10.9 ms a
                                 // frame instead of 9.6 (26/11/2026; 0: as before, Windows decides)
    bool gpu_stand_in = false;   // draw with the stand-in pixel program instead of the game's
    bool gpu_compute = true;     // run the game's compute programs on the card
    bool translator_check = false; // compare each translated vertex program with the interpreter
    bool translator_check_stale_once = false; // test the retry with one stale word in the check's copy
    bool compute_check = false;    // compare compute programs with the interpreter at their first
                                   // dispatches (docs/compute-check.md)
    u32 compute_check_threads = 16384; // the most threads interpreted per compute check
    u64 compute_check_program = 0;     // only the compute program with this hash, as the log prints
                                       // it (0: all)
    bool shader_dump = false;    // write every translated shader to local/captures/spirv
    bool vk_validation = false;  // run Vulkan's validation layer and log what it reports
    std::wstring vulkan_sdk_dir; // where the Vulkan SDK is, for the validation layer (may be empty)
};

// Reads <root>\local\ssn.cfg ("key = value" lines, # comments) and then "--key=value" arguments,
// which win. Keys are the field names above.
bool Load(int argc, wchar_t** argv, std::string* error);
// Applies the automatic scene size after choosing an upscaler and before loading the game.
void ChooseUpscalerSize(u32 fsr_mode);
u32 FsrSceneHeight(u32 mode);
const Settings& Get();
// One setting changed after Load, as "--key=value" would set it (the replay, src/core/replay.cpp).
// Only for settings read after the change.
bool Apply(const std::wstring& key, const std::wstring& value);

} // namespace Config

namespace Linker {

// Loads eboot.bin and the libraries it needs that the game ships (sce_module\*.prx; the update's
// files win over the base game's), maps them, binds every import (another game module, a
// registered Hle export, or a stub that reports the call), applies the relocations, rewrites the
// thread-pointer loads and sets the page protections.
bool LoadGame(std::string* error);

// Runs the libraries' start routines, then the executable's entry point, on the calling thread
// (which must be a guest thread). Returns only if the game's entry returns.
void RunGame();

// Calls a library's start routine with the PS4's (args, argp) pair; returns what it returned.
s32 StartModule(Modules::Module* m, u64 args, const void* argp);

// With DLSS the game's FXAA is left out (dlss_skip_fxaa). When DLSS cannot run after all (the
// bridge is not ready, or it turned itself off during the run), the game's own anti-aliasing is
// put back, at its next frame; once, any thread (fifth review, B1).
void RestoreGameFxaa();
// DLSS runs again after it had stopped (the renderer tries it again): the FXAA is left out again.
// Nothing when it was never left out. Any thread.
void ReapplyGameFxaa();

} // namespace Linker

namespace Thunks {

bool Init(std::string* error);
// Address of a stub for an imported function nothing provides. A call through it is counted, the
// first one is logged with its arguments, and 0 goes back to the game.
u64 MissingFunction(std::string_view library, std::string_view nid);
// Zero-filled placeholder for an imported object nothing provides.
u64 MissingObject(std::string_view library, std::string_view nid, u64 size);
void LogSummary(); // every missing import the game actually called, with counts

} // namespace Thunks

namespace Crash {

void Install();          // reports access violations and the like with game-relative addresses
void DumpGuestThreads(); // where every guest thread is right now

} // namespace Crash

namespace Runtime {

// The title id of the game copy in use (CUSA00004 the EU copy, CUSA00223 the US one), from its
// sce_sys\param.sfo (the update's, else the base's); CUSA00004 when neither can be read. The port
// runs either copy (owner, 28/11/2026): saves and the like follow it. Read once.
const std::string& TitleId();

// Ends the process in an orderly way: logs the reason and the summary of missing imports.
[[noreturn]] void Shutdown(int exit_code, const char* reason_fmt, ...) __attribute__((format(printf, 2, 3)));
// Registers a function that logs a subsystem's end-of-run report; Shutdown calls them in order.
// Meant for static initialisers (at most 16).
void AddShutdownReport(void (*report)());
// Called from WatchProgress's thread, after where every game thread is, when the game seems frozen:
// what a layer can tell about why (it runs beside the game's threads: read only, no locks).
void AddStallReport(void (*report)());
// The graphics layer calls this the first time the game submits GPU commands.
void OnFirstGpuSubmit(const char* function_name);
// After `seconds`, logs where every guest thread is and shuts down. 0 = no watchdog.
void StartWatchdog(u32 seconds);
// Watches a counter of the game's progress (pictures sent to the screen, for one): when it stays
// the same `seconds` long, where every game thread is goes to the log, once per stop. For a game
// that seems frozen, or slow to start.
void WatchProgress(u64 (*read)(), u32 seconds, const char* what);

} // namespace Runtime
